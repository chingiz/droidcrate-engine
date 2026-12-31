// ptrace: how debuggers and Android's own crash reports look into another program.
//
// Nobody reaches into a process from outside here. A traced thread stops in our code, either where a signal interrupted
// Android's code or at the end of a system call, so it never holds a lock of the engine. It leaves its registers in the
// memory that all processes share, and answers the tracer's questions about its memory until it may go on. That needs no
// rights from macOS, and it is the process itself that knows which of its code was rewritten (patch.c): the tracer gets
// to see the original.
//
// Single steps don't use the CPU's own, which macOS only gives to debuggers. Branches, and what depends on its address,
// are worked out here. Everything else runs in a page of its own, with a breakpoint behind it (step_out).
#include <errno.h>
#include <libproc.h>
#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <os/os_sync_wait_on_address.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>
#include "world.h"

enum { TRACEME = 0, PEEKTEXT, PEEKDATA, POKETEXT = 4, POKEDATA, CONT = 7, KILL, SINGLESTEP, ATTACH = 16, DETACH, SYSCALL = 24, SETOPTIONS = 0x4200, GETEVENTMSG,
       GETSIGINFO, SETSIGINFO, GETREGSET, SETREGSET, SEIZE, INTERRUPT, LISTEN, GETSIGMASK = 0x420a, SETSIGMASK };
enum { O_SYSGOOD = 1, O_EXITKILL = 0x100000, O_KNOWN = 0x3000ff };
enum { E_FORK = 1, E_VFORK, E_CLONE, E_EXEC, E_VFORK_DONE, E_EXIT, E_STOP = 128 };  // the option for an event is 1 << its number
enum { RUNS, STOPPED, ENDED };             // traced.state
enum { IDLE, ASKED, ANSWERED };            // traced.turn
enum { GO = 1, LEAVE, READ, WRITE };       // traced.op
#define SIGNAL_STOP(sig) ((uint32_t)(sig) << 8 | 0x7f)
#define EVENT(e) ((uint32_t)(e) << 16 | SIGNAL_STOP(5))
#define SVC 0xd4000001u
#define KICK SIGEMT                        // see signal.c

static bool gone(int pid) {                // also if only its parent doesn't know yet
    struct proc_bsdinfo i;
    return proc_pidinfo(pid, PROC_PIDTBSDINFO, 0, &i, sizeof i) != sizeof i || i.pbi_status == 5;
}
static bool halted(int pid) {              // by a SIGSTOP from before it was traced, so macOS has to wake it
    struct proc_bsdinfo i;
    return proc_pidinfo(pid, PROC_PIDTBSDINFO, 0, &i, sizeof i) == sizeof i && i.pbi_status == 4;
}
#define EACH(w) for (struct traced *w = world->traced; world->traced_n && w < world->traced + MAX_TRACED; w++) if (w->tid)
static struct traced *find(int tid) { EACH(w) if (w->tid == tid) return w; return NULL; }

static struct traced *add(int tid, int pid, int tracer, uint32_t options, bool seized) {
    shared_lock(&world->trace_lock);
    struct traced *w = find(tid);
    if (w && !(gone(w->pid) && (w->tracer == tracer || gone(w->tracer)))) { atomic_store(&world->trace_lock, 0); return NULL; }
    if (!w) for (struct traced *s = world->traced; s < world->traced + MAX_TRACED && !w; s++) if (!s->tid || (gone(s->pid) && gone(s->tracer))) w = s;
    if (w) {
        if (!w->tid) world->traced_n++;
        memset(w, 0, offsetof(struct traced, data));
        w->pid = pid; w->tracer = tracer; w->options = options; w->seized = seized;
        w->tid = tid;
        struct proc *p = proc_find(pid);
        if (p) p->tracer = tracer;
    }
    atomic_store(&world->trace_lock, 0);
    return w;
}
static void drop(struct traced *w) {
    int pid = w->pid;
    w->state = RUNS;
    w->tid = 0;
    world->traced_n--;
    bool more = false;
    EACH(o) more |= o->pid == pid;
    struct proc *p = more ? NULL : proc_find(pid);
    if (p) p->tracer = 0;
    os_sync_wake_by_address_all(&w->turn, 4, OS_SYNC_WAKE_BY_ADDRESS_SHARED);
}

// ---- the traced side ---------------------------------------------------------------------------

static void tell(struct traced *w) {       // the tracer has something to wait for
    w->news = true;
    atomic_fetch_add(&world->trace_bell, 1);
    os_sync_wake_by_address_all(&world->trace_bell, 4, OS_SYNC_WAKE_BY_ADDRESS_SHARED);
    kill(w->tracer, SIGCHLD);
    kill(w->tracer, KICK);
}

// Up to `n` bytes as the debugger should see them; how many there are
static long look(uint64_t at, uint8_t *to, uint64_t n) {
    uint64_t done = 0;
    while (done < n) {
        mach_vm_size_t some = PAGE_DOWN(at + done) + PAGE - (at + done), got;
        if (some > n - done) some = n - done;
        if (mach_vm_read_overwrite(mach_task_self(), at + done, some, (mach_vm_address_t)to + done, &got)) break;
        done += some;
    }
    if (done) patch_show(at, to, done);
    return done ? (long)done : -5;
}
static uint32_t word_at(uint64_t pc) { uint32_t w = 0; look(pc, (uint8_t *)&w, 4); return w; }

static long change(uint64_t at, const uint8_t *from, uint64_t n) {
    for (uint64_t done = 0; done < n;) {
        uint64_t here = at + done, some = PAGE_DOWN(here) + PAGE - here;
        if (some > n - done) some = n - done;
        long r;
        if (patched_already(here & ~3ull, 4)) {   // code that we have rewritten: word by word
            uint32_t w = word_at(here & ~3ull);
            some = 4 - here % 4 < some ? 4 - here % 4 : some;
            memcpy((char *)&w + here % 4, from + done, some);
            r = patch_put(here & ~3ull, w);
        } else r = mem_poke(here, from + done, some);
        if (r) return -5;
        done += some;
    }
    return 0;
}

// Stop until the tracer says how to go on. Returns the signal to deliver.
static int hold(struct thread *t, struct regs *r, uint32_t status, const struct linux_siginfo *info, uint64_t message) {
    struct traced *w = t->traced;
    uint64_t pc = patch_original(r->pc), tp = (uint64_t)pthread_getspecific(KEY_TP);
    int sig = status >> 8 & 0xff, act = 0;
    w->r = *r;
    w->r.pc = pc;
    w->tp = tp;
    w->mask = t->mask;
    w->info = info ? *info : (struct linux_siginfo){.signo = sig, .code = (int)(status >> 8), .from = {.pid = pid_in(getpid()), .uid = me->uid[0]}};
    w->message = message;
    w->status = status;
    w->how = w->signal = 0;
    w->turn = IDLE;
    w->state = STOPPED;
    tell(w);
    for (;;) {
        uint32_t turn = w->turn;
        if (turn != ASKED) {
            if (os_sync_wait_on_address_with_timeout(&w->turn, turn, 4, OS_SYNC_WAIT_ON_ADDRESS_SHARED, OS_CLOCK_MACH_ABSOLUTE_TIME, 100000000) >= 0 || errno != ETIMEDOUT) continue;
            if (gone(w->tracer)) {
                if (w->options & O_EXITKILL) kill(getpid(), SIGKILL);
                act = status >> 16 || sig == 19 ? 0 : sig;
                t->traced = NULL;
                drop(w);
                return act;
            }
            if (w->news) tell(w);          // it may have looked away at the wrong moment
            continue;
        }
        if (w->op == READ) w->result = look(w->at, w->data, w->len);
        else if (w->op == WRITE) w->result = change(w->at, w->data, w->len);
        else break;
        w->turn = ANSWERED;
        os_sync_wake_by_address_all(&w->turn, 4, OS_SYNC_WAKE_BY_ADDRESS_SHARED);
    }
    uint64_t was = r->pc, to = w->r.pc;
    *r = w->r;
    r->pc = to == pc ? was : to;           // it may stand in a copy of the code
    t->mask = w->mask;
    if (w->tp != tp) pthread_setspecific(KEY_TP, (void *)w->tp);
    act = w->signal;
    if (w->op == LEAVE) { t->traced = NULL; drop(w); }
    else w->turn = IDLE;
    return act;
}

static bool condition(uint32_t c, uint64_t nzcv) {
    bool n = nzcv >> 31 & 1, z = nzcv >> 30 & 1, cc = nzcv >> 29 & 1, v = nzcv >> 28 & 1, yes = true;
    switch (c >> 1) {
    case 0: yes = z; break;
    case 1: yes = cc; break;
    case 2: yes = n; break;
    case 3: yes = v; break;
    case 4: yes = cc && !z; break;
    case 5: yes = n == v; break;
    case 6: yes = n == v && !z; break;
    }
    return c & 1 && c != 15 ? !yes : yes;
}
#define SIGNED(w, low, bits) ((int64_t)((uint64_t)(w) << (64 - (low) - (bits))) >> (64 - (bits)))

// Run one instruction. True: that is done. False: `r` leads there now, and t->stepping is set if a stop will follow.
static bool step(struct thread *t, struct regs *r) {
    uint64_t pc = patch_original(r->pc), next = pc + 4, to;
    uint32_t w = word_at(pc), n = w & 31, base = w >> 5 & 31;
    #define X(i) ((i) == 31 ? 0 : r->x[i])
    if ((w & 0x7c000000) == 0x14000000) {                        // b, bl
        if (w >> 31) r->x[30] = next;
        next = pc + (uint64_t)SIGNED(w, 0, 26) * 4;
    } else if ((w & 0xff000000) == 0x54000000) {                 // b.cond
        if (condition(w & 15, r->nzcv)) next = pc + (uint64_t)SIGNED(w, 5, 19) * 4;
    } else if ((w & 0x7e000000) == 0x34000000) {                 // cbz, cbnz
        uint64_t v = w >> 31 ? X(n) : (uint32_t)X(n);
        if (!v == !(w >> 24 & 1)) next = pc + (uint64_t)SIGNED(w, 5, 19) * 4;
    } else if ((w & 0x7e000000) == 0x36000000) {                 // tbz, tbnz
        if ((X(n) >> ((w >> 31) << 5 | (w >> 19 & 31)) & 1) == (w >> 24 & 1)) next = pc + (uint64_t)SIGNED(w, 5, 14) * 4;
    } else if ((w & 0xfe000000) == 0xd6000000) {                 // br, blr, ret, also those with a signature, which mean nothing here
        next = base == 31 ? r->x[30] : r->x[base];
        if ((w >> 21 & 7) == 1) r->x[30] = pc + 4;
    } else if ((w & 0x1f000000) == 0x10000000) {                 // adr, adrp
        uint64_t far = (uint64_t)(SIGNED(w, 5, 19) * 4) | (w >> 29 & 3);
        if (n != 31) r->x[n] = w >> 31 ? (pc & ~4095ull) + (far << 12) : pc + far;
    } else if ((w & 0x3b000000) == 0x18000000) {                 // ldr from an address near the code
        uint32_t kind = w >> 30;
        bool vector = w >> 26 & 1;
        uint8_t v[16] = {0};
        long size = vector ? 4 << kind : kind == 1 ? 8 : 4;
        if (vector || kind != 3) {                               // else prfm
            if (look(pc + (uint64_t)SIGNED(w, 5, 19) * 4, v, (uint64_t)size) != size) return false;  // it will crash where it is
            if (vector) memcpy(&r->v[n], v, 16);
            else if (n != 31) r->x[n] = kind == 2 ? (uint64_t)(int64_t)*(int32_t *)v : *(uint64_t *)v;
        }
    } else if ((w & ~0x1fu) == 0xd53bd040) { if (n != 31) r->x[n] = (uint64_t)pthread_getspecific(KEY_TP);
    } else if ((w & ~0x1fu) == 0xd51bd040) { pthread_setspecific(KEY_TP, (void *)X(n));
    } else if ((w & ~0x1fu) == 0xd53b0020) { if (n != 31) r->x[n] = 0x84448004;   // as in patch.c
    } else if ((w & 0xffe0001f) == SVC) {
        r->pc = signal_svc;                                      // our own `svc`, because the debugger may have written this one
        t->svc_at = pc;
        t->stepping = true;
        return false;
    } else if (!w || (w & 0xffe0001f) == 0xd4200000 || !step_out(t, pc, base == 31 ? r->sp : r->x[base], &to)) return false;
    else {
        r->pc = to;
        t->stepping = true;
        return false;
    }
    r->pc = next;
    return true;
}

// What the instruction needed is there now
void trace_step_again(struct thread *t, struct regs *r) {
    t->stepping = false;
    if (!step(t, r)) return;
    t->stepped = true;
    trace_run(t, r, 0, 0, NULL);
}

bool trace_waiting(struct thread *t) { struct traced *w = t->traced; return w && (w->want || w->sent); }

// Everything that a traced thread has to stop for, one after the other; `sig` is a crash that just happened. `call`: it is at
// a system call that was interrupted and starts again, 2: also after a handler that wants that.
// The stop at the end of a system call, if the tracer wants to see those
static void call_ends(struct thread *t, struct regs *r) {
    struct traced *w = t->traced;
    if (w && w->how == SYSCALL) hold(t, r, SIGNAL_STOP(w->options & O_SYSGOOD ? 0x85 : 5), NULL, 0);
}
void trace_run(struct thread *t, struct regs *r, int call, int sig, struct linux_siginfo *info) {
    bool crash = sig;
    struct linux_siginfo i;
    if (sig) i = *info;
    while (t->traced) {
        struct traced *w = t->traced;
        uint32_t status;
        uint64_t message = 0, pc = r->pc;
        bool has = true;
        if (t->event) { status = EVENT(t->event); message = t->event_message; has = false; if (t->event == E_VFORK && w->options & 1 << E_VFORK_DONE) t->event = E_VFORK_DONE; else t->event = 0; }
        else if (t->stepped) { t->stepped = false; status = SIGNAL_STOP(5); i = (struct linux_siginfo){.signo = 5, .code = 2, .addr = patch_original(pc)}; }
        else if (sig) status = SIGNAL_STOP(sig);
        else if (w->want) { w->want = 0; status = w->seized ? EVENT(E_STOP) : SIGNAL_STOP(19); if (!w->seized) i = (struct linux_siginfo){.signo = 19}; has = !w->seized; }
        else if (w->sent) {
            sig = __builtin_ctzll(w->sent) + 1;
            atomic_fetch_and(&w->sent, ~(1ull << (sig - 1)));
            i = w->sender.signo == sig ? w->sender : (struct linux_siginfo){.signo = sig, .code = -6};
            status = SIGNAL_STOP(sig);
        } else if ((sig = signal_next(t, &i))) status = SIGNAL_STOP(sig);
        else break;
        int act = hold(t, r, status, has ? &i : NULL, message);
        if (status == EVENT(E_EXEC)) call_ends(t, r);             // execve ends in the new program
        sig = 0;
        if (r->pc != pc) call = 0;
        bool handler = false;
        if (act && !(status >> 16)) {
            if (has && t->traced) i = t->traced->info;           // the tracer may have changed it
            i.signo = act;
            handler = signal_act(t, r, act, &i, call, crash);
            if (handler) call = 0;
        }
        crash = false;
        if (!(w = t->traced) || w->how != SINGLESTEP || t->event) continue;
        if (handler) t->stepped = true;                          // into it
        else if (!signals_waiting(t)) {
            if (!step(t, r)) return;
            t->stepped = true;
        }
    }
}

// A system call begins, or has ended with this result, and the thread stands there now.
static void at_call(struct thread *t, uint64_t pc) {
    t->r.pc = pc;
    t->svc_at = t->stub = 0;
    t->full = 1;
}
static uint64_t behind(struct thread *t) { return t->svc_at ? t->svc_at + 4 : (uint64_t)stub_return_address(t->stub); }

bool trace_before_call(struct thread *t) {  // true: it stopped before the call, which starts again later
    if (trace_waiting(t)) {
        t->stepping = false;
        at_call(t, behind(t) - 4);
        trace_run(t, &t->r, 0, 0, NULL);
        signals_mask(t);
        return true;
    }
    if (t->traced->how == SYSCALL) {
        struct regs r = t->r;
        r.pc = behind(t);
        hold(t, &r, SIGNAL_STOP(t->traced->options & O_SYSGOOD ? 0x85 : 5), NULL, 0);
    }
    return false;
}
// `restart`: whether a handler may ask for that, or -1: it is over, whatever the result, or -2: maybe its end was seen already.
// True: it dealt with the end of the call
bool trace_after_call(struct thread *t, long ret, uint64_t first, int restart) {
    struct traced *w = t->traced;
    if (!t->svc_at && (!w || !(t->stepping || t->event || t->pending || w->want || w->sent || w->how == SYSCALL))) return false;
    int call = 0;
    bool stepped = t->stepping, ends = restart > -2 || t->stub || t->svc_at;
    t->stepping = false;
    if (t->stub) {
        uint64_t pc = behind(t);
        if (ret == -4 && restart >= 0) {
            struct regs r = t->r;
            r.x[0] = restart ? (uint64_t)-512 : (uint64_t)-514;  // ERESTARTSYS, ERESTARTNOHAND: only tracers get to see these
            r.pc = pc;
            call_ends(t, &r);
            call = restart ? 2 : 1;
            pc -= 4;
            ret = (long)first;
            stepped = false;
        }
        t->r.x[0] = (uint64_t)ret;
        at_call(t, pc);
    } else t->svc_at = 0;
    if (!call && ends) call_ends(t, &t->r);
    t->stepped = stepped && t->traced;
    uint64_t at = t->r.pc;
    trace_run(t, &t->r, call, 0, NULL);
    t->resumes = call && t->r.pc == at ? t->r.sp : 0;
    signals_mask(t);
    return true;
}

// Another process has sent KICK, or one of our threads passes it on. In the signal handler, so only what is safe there.
void trace_kicked(struct thread *t, bool outside) {
    if (!world || !world->traced_n) return;
    int pid = getpid();
    EACH(w) {
        if (w->pid != pid || w->state == ENDED || (w->adopted && !w->want && !w->sent)) continue;
        if (t && w->tid == t->tid) { t->traced = w; w->adopted = true; }
        else if (outside) thread_kick(w->tid);
    }
    if (outside) thread_kick(-1);          // whoever waits for a child
}

static int event_of(uint64_t flags) { return flags & 0x4000 ? E_VFORK : (flags & 0xff) == 17 && !(flags & 0x10000) ? E_FORK : E_CLONE; }
static bool traces(const struct traced *w, uint64_t flags) { return w && !(flags & 0x800000) && w->options & 1u << event_of(flags); }
// The new thread `t` of the thread that `from` traces
void trace_new_thread(struct thread *t, const struct traced *from, uint64_t flags) {
    if (!traces(from, flags) || !(t->traced = add(t->tid, getpid(), from->tracer, from->options, from->seized))) return;
    t->traced->adopted = true;
    t->traced->want = 1;
}
// After a fork: the parent puts its child in, before it says so, and the child looks for that.
void trace_forked(struct thread *t, int child, uint64_t flags) {
    struct traced *from = t->traced;
    if (child) {
        if (!traces(from, flags) || !proc_find(child)) return;
        struct traced *w = add(child, child, from->tracer, from->options, from->seized);
        if (w) w->want = 1;
        t->event = event_of(flags);
        t->event_message = (uint64_t)child;
        return;
    }
    t->traced = NULL;
    t->event = 0;
    t->stepping = false;
    t->svc_at = 0;
    if (!traces(from, flags)) return;
    for (int tries = 0; tries < 20000 && !(t->traced = find(getpid())); tries++) usleep(50);
    if (t->traced) { t->traced->adopted = true; me->tracer = t->traced->tracer; }
}
void trace_thread_event(struct thread *t, int tid, uint64_t flags) {
    if (!traces(t->traced, flags)) return;
    t->event = event_of(flags);
    t->event_message = (uint64_t)tid;
}
// A thread that starts at t->r, or a new program
void trace_begin(struct thread *t, bool program) {
    if (program) {
        if (!world->traced_n) return;
        int pid = getpid();
        EACH(w) if (w->pid == pid && w->tid != t->tid) drop(w);
        if (!(t->traced = find(t->tid))) return;
        t->traced->adopted = true;
        if (t->traced->options & 1 << E_EXEC) { t->event = E_EXEC; t->event_message = (uint64_t)t->tid; }
        else {
            call_ends(t, &t->r);
            if (t->traced && !t->traced->seized) { atomic_fetch_or(&t->traced->sent, 1 << 4); t->traced->sender = (struct linux_siginfo){.signo = 5, .from.pid = t->tid}; }
        }
    } else if (t->stub) at_call(t, behind(t));
    t->full = 1;
    trace_run(t, &t->r, 0, 0, NULL);
    signals_mask(t);
}

static void ended(struct traced *w, uint32_t status) {
    w->status = status;
    w->state = ENDED;
    tell(w);
}
void trace_thread_ends(struct thread *t, int code, bool last) {
    if (t->traced && t->traced->options & 1 << E_EXIT) {
        if (t->stub) t->r.pc = behind(t);
        hold(t, &t->r, EVENT(E_EXIT), NULL, (uint64_t)code << 8);
    }
    struct traced *w = t->traced;
    // The first thread stands for the process, so its end is only told with that of the last one.
    if (w && !last && w->tid != pid_in(getpid())) ended(w, (uint32_t)code << 8);
}
void trace_process_ends(uint32_t status) {
    if (!world || !world->traced_n || !me) return;
    int pid = getpid();
    EACH(w) {
        if (w->pid != pid || w->state == ENDED) continue;
        if (w->tid == pid_in(pid) && w->tracer == me->parent) drop(w);  // the parent hears it from macOS
        else ended(w, status);
    }
}

// A signal from inside or outside for a traced thread: the tracer has to see it first. False: it isn't traced
bool trace_send(int tid, const struct linux_siginfo *i) {
    int sig = i->signo;
    if (!world->traced_n || sig == 9) return false;
    struct traced *w = find(tid);
    if (!w || w->state == ENDED) return false;
    w->sender = *i;
    uint64_t bit = 1ull << (sig - 1);
    atomic_fetch_or(&w->sent, bit);
    bool here = w->pid == getpid();
    if (here && tid == thread_self()->tid) return true;    // it looks before it leaves the system call
    if (sig == 18 && !here && halted(w->pid)) { kill(w->pid, KICK); kill(w->pid, SIGCONT); }
    for (int i = 0; i < 400 && w->tid == tid && w->state == RUNS && w->sent & bit; i++) {
        if (here) thread_kick(tid); else kill(w->pid, KICK);
        usleep(i < 20 ? 50 : 500);
    }
    return true;
}
// After SIGKILL no code of ours runs in that process any more. So whoever sends it tells the tracer, which sleeps until then.
void trace_killed(int pid) {
    if (!world->traced_n) return;
    int tracer = 0;
    EACH(w) if (w->pid == pid) tracer = w->tracer;
    if (!tracer) return;
    for (int i = 0; i < 5000 && !gone(pid); i++) usleep(i < 100 ? 50 : 500);
    atomic_fetch_add(&world->trace_bell, 1);
    os_sync_wake_by_address_all(&world->trace_bell, 4, OS_SYNC_WAKE_BY_ADDRESS_SHARED);
    kill(tracer, SIGCHLD);
    kill(tracer, KICK);
}
bool trace_stopped(int tid) { struct traced *w = find(tid); return w && w->state == STOPPED; }

// ---- the tracer's side -------------------------------------------------------------------------

// Ask a stopped thread for something and wait for the answer
static long ask(struct traced *w, int op, uint64_t at, uint64_t len) {
    w->op = op;
    w->at = at;
    w->len = len;
    w->turn = ASKED;
    os_sync_wake_by_address_all(&w->turn, 4, OS_SYNC_WAKE_BY_ADDRESS_SHARED);
    while (w->turn == ASKED) {
        os_sync_wait_on_address_with_timeout(&w->turn, ASKED, 4, OS_SYNC_WAIT_ON_ADDRESS_SHARED, OS_CLOCK_MACH_ABSOLUTE_TIME, 50000000);
        if (w->turn == ASKED && gone(w->pid)) return -3;
    }
    w->turn = IDLE;
    return w->result;
}
static long release(struct traced *w, int how, uint64_t sig, bool leave) {
    if (sig > 64) return -5;
    int tid = w->tid;
    w->how = how;
    w->signal = (int)sig;
    w->op = leave ? LEAVE : GO;
    w->news = false;
    w->state = RUNS;
    w->turn = ASKED;
    os_sync_wake_by_address_all(&w->turn, 4, OS_SYNC_WAKE_BY_ADDRESS_SHARED);
    for (int i = 0; leave && i < 200 && w->tid == tid && !gone(w->pid); i++)
        os_sync_wait_on_address_with_timeout(&w->turn, ASKED, 4, OS_SYNC_WAIT_ON_ADDRESS_SHARED, OS_CLOCK_MACH_ABSOLUTE_TIME, 5000000);
    return 0;
}
// Kick it until it has noticed: a signal that arrives right before a call that waits doesn't end that call.
static void press(struct traced *w, bool stop) {
    if (halted(w->pid)) {
        kill(w->pid, KICK);                // waits there until somebody wakes it
        if (!stop && w->seized) return;
        kill(w->pid, SIGCONT);
    }
    for (int i = 0; i < 1500 && w->tid && w->state != ENDED && (stop ? w->state != STOPPED : !w->adopted); i++) {
        if (i % 100 == 99 && gone(w->pid)) return;
        kill(w->pid, KICK);
        usleep(i < 20 ? 50 : 500);
    }
}

static long attach(int tid, uint32_t options, bool seize) {
    struct task *k = task_find(tid);
    if (!k && proc_find(tid)) for (int i = 0; i < 2000 && !(k = task_find(tid)); i++) usleep(50);  // a child that was just made
    struct proc *p = k ? proc_find(k->pid) : NULL;
    if (!p) return -3;
    if (p == me || !(me->caps >> 19 & 1 || (p->dumpable && p->uid[0] == me->uid[1] && p->uid[1] == me->uid[1] && p->uid[2] == me->uid[1]))) return -1;
    if (options & ~O_KNOWN) return -22;
    struct traced *w = add(tid, p->pid, getpid(), options, seize);
    if (!w) return -1;
    if (!seize) w->want = 1;
    press(w, false);
    if (!seize) press(w, true);
    return 0;
}

// The registers of the kinds that debuggers ask for; how many bytes, or an error
static long registers(struct traced *w, uint64_t kind, uint8_t *buf, uint64_t len, bool set) {
    uint8_t b[528] = {0};
    long size;
    uint64_t *x = (uint64_t *)b;
    switch (kind) {
    case 1: size = 272; memcpy(b, w->r.x, 248); x[31] = w->r.sp; x[32] = w->r.pc; x[33] = w->r.nzcv; break;
    case 2: size = 528; memcpy(b, w->r.v, 512); ((uint32_t *)b)[128] = w->r.fpsr; ((uint32_t *)b)[129] = w->r.fpcr; break;
    case 0x401: size = 8; x[0] = w->tp; break;
    case 0x402: case 0x403: size = 8; ((uint32_t *)b)[0] = 0x600; break;    // breakpoints and watchpoints of the CPU: there are none
    case 0x404: size = 4; ((uint32_t *)b)[0] = (uint32_t)w->r.x[8]; break;
    default: return -22;
    }
    if (len > (uint64_t)size) len = (uint64_t)size;
    if (!set) { memcpy(buf, b, len); return (long)len; }
    memcpy(b, buf, len);
    switch (kind) {
    case 1: memcpy(w->r.x, b, 248); w->r.sp = x[31]; w->r.pc = x[32]; w->r.nzcv = x[33] & 0xf0000000; break;
    case 2: memcpy(w->r.v, b, 512); w->r.fpsr = ((uint32_t *)b)[128]; w->r.fpcr = ((uint32_t *)b)[129]; break;
    case 0x401: w->tp = x[0]; break;
    case 0x402: case 0x403: return len > 8 && x[1] ? -28 : (long)len;
    }
    return (long)len;
}

SYS(ptrace) {
    UNUSED;
    int tid = (int)b;
    if (a == TRACEME) {
        if (t->traced || me->tracer) return -1;
        struct proc *up = proc_find(me->parent);
        // An app that wants to keep debuggers away by this: its parent is Android's zygote, which never looks.
        if (up && strstr(up->exe, "/app_process")) { me->tracer = me->parent; return 0; }
        t->traced = add(t->tid, getpid(), me->parent, 0, false);
        if (t->traced) t->traced->adopted = true; else me->tracer = me->parent;
        return 0;
    }
    if (a == ATTACH || a == SEIZE) return attach(tid, a == SEIZE ? (uint32_t)d : 0, a == SEIZE);
    struct traced *w = find(tid);
    if (!w || w->tracer != getpid() || w->state == ENDED) return -3;
    if (a == KILL) { int pid = w->pid; long r = err(kill(pid, SIGKILL)); trace_killed(pid); return r; }
    if (a == INTERRUPT) {
        if (!w->seized) return -5;
        w->want = 1;
        if (w->state != STOPPED) press(w, true);
        return 0;
    }
    if (w->state != STOPPED) return -3;
    struct { uint64_t at, len; } *v = (void *)d;
    long r;
    switch (a) {
    case PEEKTEXT: case PEEKDATA:
        if ((r = ask(w, READ, c, 8)) != 8) return r < 0 ? r : -5;
        memcpy((void *)d, w->data, 8);
        return 0;
    case POKETEXT: case POKEDATA:
        memcpy(w->data, &d, 8);
        return ask(w, WRITE, c, 8);
    case CONT: case SINGLESTEP: case SYSCALL: return release(w, (int)a, d, false);
    case DETACH: return release(w, 0, d, true);
    case LISTEN: return w->seized ? release(w, 0, 0, false) : -5;
    case SETOPTIONS: if (d & ~(uint64_t)O_KNOWN) return -22; w->options = (uint32_t)d; return 0;
    case GETEVENTMSG: *(uint64_t *)d = w->message; return 0;
    case GETSIGINFO: memcpy((void *)d, &w->info, sizeof w->info); return 0;
    case SETSIGINFO: memcpy(&w->info, (void *)d, sizeof w->info); return 0;
    case GETSIGMASK: if (c != 8) return -22; *(uint64_t *)d = w->mask; return 0;
    case SETSIGMASK: if (c != 8) return -22; w->mask = *(uint64_t *)d & ~(1ull << 8 | 1ull << 18); return 0;
    case GETREGSET: case SETREGSET:
        r = registers(w, c, (void *)v->at, v->len, a == SETREGSET);
        if (r < 0) return r;
        v->len = (uint64_t)r;
        return 0;
    }
    return -5;
}

// Our own memory, or that of another process, if we trace it and it stands still; how much was done, or an error
long trace_memory(int pid, uint64_t at, uint8_t *buf, uint64_t n, bool write) {
    int self = getpid();
    if (pid == self) { long r = write ? change(at, buf, n) : look(at, buf, n); return r < 0 ? -14 : write ? (long)n : r; }
    struct traced *w = NULL;
    EACH(o) if (o->pid == pid && o->tracer == self && o->state == STOPPED) { w = o; break; }
    if (!w) return -1;
    uint64_t done = 0;
    while (done < n) {
        uint64_t some = n - done < sizeof w->data ? n - done : sizeof w->data;
        if (write) memcpy(w->data, buf + done, some);
        long r = ask(w, write ? WRITE : READ, at + done, some);
        if (r < 0) return done ? (long)done : -14;
        if (!write) memcpy(buf + done, w->data, (size_t)r);
        done += write ? some : (uint64_t)r;
        if (!write && (uint64_t)r < some) break;
    }
    return (long)done;
}

bool trace_any(void) {                     // does this process trace something?
    if (!world->traced_n) return false;
    int self = getpid();
    EACH(w) if (w->tracer == self) return true;
    return false;
}
// wait4 for somebody who traces: their threads, and real children besides
long trace_wait(struct thread *t, int which, int *status, int options, void *usage) {
    int self = getpid();
    for (;;) {
        uint32_t bell = world->trace_bell;
        bool any = false;
        int dead = 0;                      // look only once for each process
        EACH(w) {
            if (w->tracer != self || (which > 0 && w->tid != which)) continue;
            any = true;
            if (!w->news && w->pid != dead && gone(w->pid)) dead = w->pid;
            if (!w->news && w->pid != dead) continue;
            int tid = w->tid;
            struct proc *p = proc_find(w->pid);
            if (!w->news && tid == pid_in(w->pid) && p && p->parent == self) { drop(w); continue; }  // macOS knows how it ended
            uint32_t s = w->news ? w->status : w->state == ENDED ? w->status : 9;
            if (w->state == STOPPED && w->pid != dead) w->news = false; else drop(w);
            if (status) *status = (int)s;
            if (usage) memset(usage, 0, 144);
            return tid;
        }
        long r = -10;
        if (which <= 0 || task_find(which) == NULL || task_find(which)->pid == pid_out(which)) r = wait_child(t, which, status, options | 1, usage);
        if (r > 0 || (r < 0 && r != -10)) return r;
        if (r == -10 && !any) return r;
        if (options & 1) return 0;
        if (signals_waiting(t)) return -4;
        os_sync_wait_on_address_with_timeout(&world->trace_bell, bell, 4, OS_SYNC_WAIT_ON_ADDRESS_SHARED, OS_CLOCK_MACH_ABSOLUTE_TIME, 20000000);
    }
}
