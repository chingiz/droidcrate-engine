// Linux signals on top of macOS signals.
//
// Blocking and ignoring use the Mac kernel directly, so they survive fork and exec by themselves.
// A signal that arrives while Android code runs is delivered on the spot by rewriting the
// interrupted registers. One that arrives inside a system call waits until the call is done.
#include <errno.h>
#include <libproc.h>
#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <poll.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/ucontext.h>
#include <time.h>
#include <unistd.h>
#include "world.h"

#define L_NOCLDSTOP 1
#define L_NOCLDWAIT 2
#define L_SIGINFO 4
#define L_ONSTACK 0x08000000
#define L_RESTART 0x10000000
#define L_NODEFER 0x40000000
#define L_RESETHAND 0x80000000u
#define L_SIGCHLD 17
#define BIT(sig) (1ull << ((sig) - 1))
#define KICK SIGEMT  // Linux has no such signal, so it is free to wake a thread for the ones macOS lacks

struct action { uint64_t handler, flags, restorer, mask; };
static struct action actions[65];

static const uint8_t to_mac[32] = {0, SIGHUP, SIGINT, SIGQUIT, SIGILL, SIGTRAP, SIGABRT, SIGBUS, SIGFPE, SIGKILL, SIGUSR1, SIGSEGV,
    SIGUSR2, SIGPIPE, SIGALRM, SIGTERM, 0, SIGCHLD, SIGCONT, SIGSTOP, SIGTSTP, SIGTTIN, SIGTTOU, SIGURG, SIGXCPU, SIGXFSZ,
    SIGVTALRM, SIGPROF, SIGWINCH, SIGIO, 0, SIGSYS};
int sig_to_mac(int sig) { return sig > 0 && sig < 32 ? to_mac[sig] : 0; }
int sig_to_linux(int sig) {
    for (int i = 1; i < 32; i++) if (to_mac[i] == sig) return i;
    return 0;
}
static bool is_fault(int mac) { return mac == SIGSEGV || mac == SIGBUS || mac == SIGILL || mac == SIGTRAP || mac == SIGFPE; }

static _Atomic uint64_t signal_files;  // signals that some signalfd waits for
static sigset_t mask_to_mac(uint64_t mask) {
    sigset_t s;
    sigemptyset(&s);
    for (int i = 1; i < 32; i++)
        if (mask & ~signal_files & BIT(i) && to_mac[i] && !is_fault(to_mac[i])) sigaddset(&s, to_mac[i]);  // we need faults ourselves
    return s;
}

// ---- the frame Linux puts on the stack for a handler ---------------------------------------

struct frame {
    struct linux_siginfo info;
    struct {
        uint64_t flags, link, stack_sp; int32_t stack_flags, pad0; uint64_t stack_size, mask;
        uint8_t unused[120], pad1[8];
        struct {
            uint64_t fault, x[31], sp, pc, pstate, pad;
            struct { uint32_t magic, size, fpsr, fpcr; __uint128_t v[32]; } fp;
            uint32_t end[2];
            uint8_t rest[4096 - 528 - 8];
        } mc;
    } uc;
    uint64_t fp_link, lr;  // a frame record, so stack traces work through the handler
};
_Static_assert(offsetof(struct frame, uc) == 128 && offsetof(struct frame, uc.mc) == 128 + 176, "frame");
_Static_assert(offsetof(struct frame, uc.mc.fp) == 128 + 176 + 288, "frame");

static uint64_t return_code;  // mov x8, #139 (rt_sigreturn); svc #0
uint64_t signal_svc;          // svc #0, behind it: single steps use it (trace.c)

static void push_frame(struct thread *t, struct regs *r, int sig, const struct linux_siginfo *info, uint64_t old_mask) {
    struct action act = actions[sig];
    uint64_t sp = r->sp;
    bool on_alt = t->alt_size && sp > t->alt_sp && sp <= t->alt_sp + t->alt_size;
    if (act.flags & L_ONSTACK && t->alt_size && !on_alt) sp = t->alt_sp + t->alt_size;
    struct frame *f = (struct frame *)((sp - sizeof(struct frame)) & ~15ull);
    f->info = *info;
    memset(&f->uc, 0, offsetof(struct frame, uc.mc.fp.v) - offsetof(struct frame, uc));
    f->uc.stack_sp = t->alt_sp;
    f->uc.stack_size = t->alt_size;
    f->uc.stack_flags = !t->alt_size ? 2 : on_alt ? 1 : 0;
    f->uc.mask = old_mask;
    f->uc.mc.fault = is_fault(sig_to_mac(sig)) ? info->addr : 0;
    memcpy(f->uc.mc.x, r->x, sizeof r->x);
    f->uc.mc.sp = r->sp;
    f->uc.mc.pc = patch_original(r->pc);
    f->uc.mc.pstate = r->nzcv;
    f->uc.mc.fp.magic = 0x46508001;
    f->uc.mc.fp.size = 528;
    f->uc.mc.fp.fpsr = r->fpsr;
    f->uc.mc.fp.fpcr = r->fpcr;
    memcpy(f->uc.mc.fp.v, r->v, sizeof r->v);
    f->uc.mc.end[0] = f->uc.mc.end[1] = 0;
    f->fp_link = r->x[29];
    f->lr = r->x[30];
    r->x[0] = (uint64_t)sig;
    r->x[1] = (uint64_t)&f->info;
    r->x[2] = (uint64_t)&f->uc;
    r->x[29] = (uint64_t)&f->fp_link;
    r->x[30] = return_code;
    r->sp = (uint64_t)f;
    r->pc = act.handler;
    t->mask |= act.mask | (act.flags & L_NODEFER ? 0 : BIT(sig));
    if (act.flags & L_RESETHAND) actions[sig].handler = 0;
}

SYS(rt_sigreturn) {
    UNUSED;
    struct frame *fr = (struct frame *)t->r.sp;
    memcpy(t->r.x, fr->uc.mc.x, sizeof t->r.x);
    t->r.sp = fr->uc.mc.sp;
    t->r.pc = fr->uc.mc.pc;
    t->r.nzcv = fr->uc.mc.pstate & 0xf0000000;
    t->r.fpsr = fr->uc.mc.fp.fpsr;
    t->r.fpcr = fr->uc.mc.fp.fpcr;
    memcpy(t->r.v, fr->uc.mc.fp.v, sizeof t->r.v);
    t->mask = fr->uc.mask;
    t->stub = 0;
    t->full = 1;
    return (long)t->r.x[0];
}

// ---- arriving signals --------------------------------------------------------------------

static void info_out(struct linux_siginfo *o, int sig, const siginfo_t *i) {
    memset(o, 0, sizeof *o);
    o->signo = sig;
    o->code = i->si_code == SI_USER || (sig != L_SIGCHLD && !is_fault(i->si_signo)) ? 0 : i->si_code;
    if (is_fault(i->si_signo)) {
        o->addr = (uint64_t)i->si_addr;
    } else {
        struct proc *p = proc_find(i->si_pid);
        o->from.pid = pid_in(i->si_pid);
        o->from.uid = p ? p->uid[0] : 0;
        if (sig == L_SIGCHLD) o->from.status = i->si_code == CLD_EXITED ? i->si_status : sig_to_linux(i->si_status);
    }
}

static void regs_in(struct regs *r, const ucontext_t *u) {
    const struct __darwin_arm_thread_state64 *s = &u->uc_mcontext->__ss;
    memcpy(r->x, s->__x, sizeof s->__x);
    r->x[29] = s->__fp; r->x[30] = s->__lr; r->sp = s->__sp; r->pc = s->__pc; r->nzcv = s->__cpsr & 0xf0000000;
    r->fpsr = u->uc_mcontext->__ns.__fpsr; r->fpcr = u->uc_mcontext->__ns.__fpcr;
    memcpy(r->v, u->uc_mcontext->__ns.__v, sizeof r->v);
}
static void regs_out(const struct regs *r, ucontext_t *u) {
    struct __darwin_arm_thread_state64 *s = &u->uc_mcontext->__ss;
    memcpy(s->__x, r->x, sizeof s->__x);
    s->__fp = r->x[29]; s->__lr = r->x[30]; s->__sp = r->sp; s->__pc = r->pc;
    s->__cpsr = (s->__cpsr & ~0xf0000000u) | (uint32_t)r->nzcv;
    u->uc_mcontext->__ns.__fpsr = r->fpsr; u->uc_mcontext->__ns.__fpcr = r->fpcr;
    memcpy(u->uc_mcontext->__ns.__v, r->v, sizeof r->v);
}

static void crash_report(struct thread *t, int sig, const ucontext_t *u, uint64_t addr) {
    const struct __darwin_arm_thread_state64 *s = &u->uc_mcontext->__ss;
    note("%s (%d): signal %d at pc %#llx, address %#llx, lr %#llx, sp %#llx%s", opt.exe, t ? t->tid : 0, sig, s->__pc, addr,
         s->__lr, s->__sp, t && t->in_host ? " (inside the engine)" : "");
    if (opt.trace) for (int i = 0; i < 28; i += 4) note("  x%-2d %#18llx %#18llx %#18llx %#18llx", i, s->__x[i], s->__x[i + 1], s->__x[i + 2], s->__x[i + 3]);
}

static void end_with(int mac) {
    trace_process_ends((uint32_t)sig_to_linux(mac));
    sigset_t s;
    signal(mac, SIG_DFL);
    raise(mac);
    sigemptyset(&s);
    sigaddset(&s, mac);
    pthread_sigmask(SIG_UNBLOCK, &s, NULL);
    _exit(128 + mac);
}

// Which file is this address in, and where in the file? Code is a copy, in part (patch.c) or as a whole, hence the detours.
static uint64_t place_of(uint64_t pc, char *guest) {
    mach_vm_address_t at = pc, base = 0;
    mach_vm_size_t len;
    natural_t depth = 9;
    struct vm_region_submap_info_64 r;
    mach_msg_type_number_t n = VM_REGION_SUBMAP_INFO_COUNT_64;
    char host[MAXPATHLEN] = "";
    struct code k;
    at = pc = patch_original(pc);
    strcpy(guest, "?");
    if (!mach_vm_region_recurse(mach_task_self(), &at, &len, &depth, (vm_region_recurse_info_t)&r, &n) && at <= pc && r.external_pager
        && proc_regionfilename(getpid(), at, host, sizeof host) > 0) {
        if (cache_source(host, &k) && r.offset < PAGE + k.len) { path_guest(k.path, guest); return r.offset - PAGE + k.off + pc - at; }
        if (!strstr(host, "/dce.")) { path_guest(host, guest); return r.offset + pc - at; }
    }
    depth = 9;
    for (at = 0; at <= pc; at += len) {
        n = VM_REGION_SUBMAP_INFO_COUNT_64;
        if (mach_vm_region_recurse(mach_task_self(), &at, &len, &depth, (vm_region_recurse_info_t)&r, &n) || at > pc) break;
        if (r.external_pager && !r.offset) base = at;
    }
    if (base && proc_regionfilename(getpid(), base, host, sizeof host) > 0) path_guest(host, guest);
    return pc - base;
}

// Where a program was when it gave up: the callers, as file and offset. Android's own crash reports need ptrace.
static void backtrace(struct thread *t, int sig, uint64_t pc, uint64_t lr, uint64_t fp, uint64_t addr) {
    note("%s (%d) ends with signal %d, address %#llx, at %#llx from %#llx", opt.exe, t->tid, sig, addr, pc, lr);
    for (int i = 0; i < 40 && pc; i++) {
        char file[1024];
        uint64_t in = place_of(pc, file);
        note("  #%02d %s+%#llx", i, file, in);
        uint64_t two[2];
        mach_vm_size_t got;
        if (i == 0 && lr) { pc = lr - 4; continue; }
        if (!fp || fp & 7 || mach_vm_read_overwrite(mach_task_self(), fp, 16, (mach_vm_address_t)two, &got) || two[0] <= fp) break;
        pc = two[1] & 0x7fffffffffff;
        fp = two[0];
        if (pc) pc -= 4;
        if (pc + 4 == lr) i--;
    }
}

// ---- signalfd: a FIFO that the signal handler writes to ------------------------------------------

// Like Linux, it keeps one message per signal until somebody reads it. So the handler never has to wait for room:
// nobody reads init's while it shuts Android down.
static struct { int fd; uint64_t mask; _Atomic uint64_t unread; } signal_file[8];
static void signal_file_write(int sig, const struct linux_siginfo *i) {
    struct { uint32_t signo; int32_t err, code; uint32_t pid, uid; int32_t fd; uint32_t tid, band, overrun, trap; int32_t status, value; uint64_t more[10]; } o = {
        .signo = (uint32_t)sig, .code = i->code, .pid = (uint32_t)i->from.pid, .uid = i->from.uid, .status = i->from.status};
    _Static_assert(sizeof o == 128, "signalfd_siginfo");
    for (int k = 0; k < 8; k++) {
        if (!(signal_file[k].mask & BIT(sig))) continue;
        // If there is nothing in it after all, a child process has read it. (FIONREAD always says 0 for such a FIFO.)
        if (!(atomic_fetch_or(&signal_file[k].unread, BIT(sig)) & BIT(sig)) || poll(&(struct pollfd){signal_file[k].fd, POLLIN, 0}, 1, 0) != 1)
            write(signal_file[k].fd, &o, sizeof o);
        return;
    }
}
long signal_file_read(int fd, void *buf, uint64_t len) {
    if (len < 128) return -22;
    long r = err(read(fd, buf, len / 128 * 128));
    for (long i = 0; i + 128 <= r; i += 128)
        for (int k = 0; k < 8; k++) if (signal_file[k].mask && signal_file[k].fd == fd) atomic_fetch_and(&signal_file[k].unread, ~BIT(*(uint32_t *)((char *)buf + i)));
    return r;
}

void signals_mask(struct thread *t) {
    sigset_t s = mask_to_mac(t->mask);
    pthread_sigmask(SIG_SETMASK, &s, NULL);
}
static bool ignored(int sig) { return actions[sig].handler == 1 || (!actions[sig].handler && (sig == L_SIGCHLD || (sig >= 18 && sig <= 23) || sig == 28)); }
// For a traced thread: which signal is next, and what follows from it. True: its handler will run
int signal_next(struct thread *t, struct linux_siginfo *i) {
    for (int s = 1; t->pending && s <= 64; s++) {
        if (!(t->pending & BIT(s)) || (t->mask & BIT(s) && s >= 32)) continue;
        atomic_fetch_and(&t->pending, ~BIT(s));
        if (actions[s].handler <= 1) continue;
        *i = t->info[s];
        i->signo = s;
        return s;
    }
    return 0;
}
bool signal_act(struct thread *t, struct regs *r, int sig, const struct linux_siginfo *i, int call, bool crash) {
    if (actions[sig].handler > 1 && !(crash && t->mask & BIT(sig))) {
        if (call && !(call == 2 && actions[sig].flags & L_RESTART)) { r->pc += 4; r->x[0] = (uint64_t)-4l; }  // it doesn't start again
        push_frame(t, r, sig, i, t->mask);
        return true;
    }
    if (!crash && ignored(sig)) return false;
    trace_process_ends((uint32_t)sig);
    if (sig_to_mac(sig)) end_with(sig_to_mac(sig));
    _exit(128 + sig);
}
static void traced_here(struct thread *t, ucontext_t *u, int sig, struct linux_siginfo *info) {
    struct regs r;
    regs_in(&r, u);
    trace_run(t, &r, 0, sig, info);
    regs_out(&r, u);
    u->uc_sigmask = mask_to_mac(t->mask);
}

// 1: there is nothing at that address, 2: it may not be used like this. The first 4 GB, null included, are always empty.
static int fault_code(int mac, const siginfo_t *si) {
    return (mac == SIGBUS || mac == SIGSEGV) && (uint64_t)si->si_addr < 1ull << 32 ? 1 : mac == SIGBUS ? 2 : si->si_code;
}
static void on_signal(int mac, siginfo_t *si, void *uc) {
    ucontext_t *u = uc;
    struct thread *t = pthread_getspecific(KEY_THREAD);
    uint64_t pc = u->uc_mcontext->__ss.__pc;
    int saved = errno, sig = sig_to_linux(mac);
    #define IN(from, to) (pc >= (uint64_t)from && pc < (uint64_t)to)
    if (mac == SIGTRAP && pc == (uint64_t)dce_full) {  // returning from a handler: put every register back
        t->full = 0;
        regs_out(&t->r, u);
        u->uc_sigmask = mask_to_mac(t->mask);
        errno = saved;
        return;
    }
    if (mac == KICK) trace_kicked(t, si->si_pid && si->si_pid != getpid());
    if (mac == SIGTRAP && t && t->step && step_back(t, u)) {
        if (!t->step && t->traced && (t->stepping || signals_waiting(t))) {
            t->stepped = t->stepping;
            t->stepping = false;
            traced_here(t, u, 0, NULL);
        }
        errno = saved;
        return;
    }
    bool step = t && t->stepping && !t->svc_at;
    if (step && t->step && is_fault(mac)) { step_undo(t, u); pc = u->uc_mcontext->__ss.__pc; }
    // macOS describes a SIGSEGV that somebody sent like one from a bad pointer, so the sender leaves a note.
    bool sent = is_fault(mac) && me && me->sent & BIT(sig) && atomic_fetch_and(&me->sent, ~BIT(sig)) & BIT(sig);
    if (sent && !actions[sig].handler) end_with(mac);
    // If another signal came in the same moment, macOS gives that one first, and by now it has forgotten where the fault was:
    // this is what it knows of the last system call. So the instruction runs again, and if it fails again, we get to know why.
    // (The same for the breakpoint at dce_full: by then we may be on our way back once more.)
    bool lost = is_fault(mac) && u->uc_mcontext->__es.__esr >> 26 == 0x15;
    if (!sent && (lost || ((mac == SIGSEGV || mac == SIGBUS) && mixed_fault(t, u)))) {
        if (step && !t->step) {
            struct regs r;
            regs_in(&r, u);
            trace_step_again(t, &r);
            regs_out(&r, u);
            u->uc_sigmask = mask_to_mac(t->mask);
        }
        errno = saved;
        return;
    }
    if (is_fault(mac) && !sent) {
        uint64_t addr = (uint64_t)si->si_addr;
        if (t && t->in_host && t->host_sp && (mac == SIGSEGV || mac == SIGBUS)) {
            if (opt.trace) crash_report(t, sig, u, addr);
            u->uc_mcontext->__ss.__x[19] = (uint64_t)t;
            u->uc_mcontext->__ss.__sp = t->host_sp;
            u->uc_mcontext->__ss.__pc = (uint64_t)dce_fault;
            return;
        }
        if (mac == SIGBUS) sig = 11;  // macOS says SIGBUS for a protection fault, Linux SIGSEGV
        if (opt.trace) crash_report(t, sig, u, addr);
        if (t && t->traced && !t->in_host) {
            struct linux_siginfo info;
            info_out(&info, sig, si);
            info.code = mac == SIGTRAP ? 1 : fault_code(mac, si);
            if (mac == SIGTRAP || mac == SIGILL) info.addr = patch_original(pc);
            t->stepping = false;
            traced_here(t, u, sig, &info);
            errno = saved;
            return;
        }
        if (!t || t->in_host || actions[sig].handler <= 1 || t->mask & BIT(sig)) {
            if (!opt.trace) crash_report(t, sig, u, addr);
            end_with(sig_to_mac(sig));
        }
        const struct __darwin_arm_thread_state64 *at = &u->uc_mcontext->__ss;
        memcpy(t->fault, (uint64_t[]){at->__pc, at->__lr, at->__fp, addr}, sizeof t->fault);
        static uint64_t known;  // ART has its own handler and expects crashes; with the linker's, or a trap, it's a real one
        if (known != actions[sig].handler) {
            char file[1024];
            known = actions[sig].handler;
            place_of(known, file);
            if (sig == 5 || strstr(file, "/linker64")) {
                backtrace(t, sig, at->__pc, at->__lr, at->__fp, addr);
                for (int i = 0; i < 28; i += 4) note("  x%-2d %#18llx %#18llx %#18llx %#18llx", i, at->__x[i], at->__x[i + 1], at->__x[i + 2], at->__x[i + 3]);
                uint32_t code[32];
                mach_vm_size_t got;
                if (!mach_vm_read_overwrite(mach_task_self(), at->__pc - 96, sizeof code, (mach_vm_address_t)code, &got))
                    for (int i = 0; i < 32; i += 8) note("  code %08x %08x %08x %08x %08x %08x %08x %08x", code[i], code[i + 1], code[i + 2], code[i + 3], code[i + 4], code[i + 5], code[i + 6], code[i + 7]);
            }
        }
        struct linux_siginfo info;
        info_out(&info, sig, si);
        info.code = fault_code(mac, si);
        struct regs r;
        regs_in(&r, u);
        push_frame(t, &r, sig, &info, t->mask);
        regs_out(&r, u);
        u->uc_sigmask = mask_to_mac(t->mask);
        errno = saved;
        return;
    }
    if (!t) return;
    if (mac != KICK && signal_files & t->mask & BIT(sig)) {
        struct linux_siginfo i;
        info_out(&i, sig, si);
        signal_file_write(sig, &i);
        errno = saved;
        return;
    }
    if (mac != KICK) {
        info_out(&t->info[sig], sig, si);
        if (sent) t->info[sig] = (struct linux_siginfo){.signo = sig};
        atomic_fetch_or(&t->pending, BIT(sig));
    }
    if (t->in_host || IN(dce_entry, dce_entry_end)) {
        // the system call looks at pending signals before it returns
        if (t->binder_wait) binder_interrupt(t);
    } else if (IN(dce_resume, dce_resume_end)) {
        u->uc_mcontext->__ss.__x[19] = (uint64_t)t;
        u->uc_mcontext->__ss.__sp = t->host_sp;
        u->uc_mcontext->__ss.__pc = (uint64_t)dce_recheck;
    } else if (t->traced) {
        // Not in the middle of what we made of an instruction. It is through with that in a moment, and whoever wants it to
        // stop tries again.
        if (!t->step && signals_waiting(t) && (!patch_in_stub(pc) || !trace_waiting(t))) traced_here(t, u, 0, NULL);
    } else {
        struct regs r;
        regs_in(&r, u);
        for (int s = 1; s <= 64; s++) {
            if (!(t->pending & BIT(s)) || (t->mask & BIT(s) && s >= 32)) continue;
            atomic_fetch_and(&t->pending, ~BIT(s));
            if (actions[s].handler > 1) push_frame(t, &r, s, &t->info[s], t->mask);
        }
        regs_out(&r, u);
        u->uc_sigmask = mask_to_mac(t->mask);
    }
    errno = saved;
}

// Did a signal arrive that Android will notice? Forgets the ignored ones, which never interrupt anything on Linux.
bool signals_waiting(struct thread *t) {
    if (t->traced && trace_waiting(t)) return true;
    for (int s = 1; t->pending && s <= 64; s++) {
        if (!(t->pending & BIT(s))) continue;
        if (actions[s].handler <= 1) atomic_fetch_and(&t->pending, ~BIT(s));
        else if (s < 32 || !(t->mask & BIT(s))) return true;
    }
    return false;
}

// At the end of a system call. Returns true if a handler will run first.
bool signals_deliver(struct thread *t, long *ret, uint64_t x0, bool restartable) {
    bool ran = false;
    while (t->pending) {
        int sig = 0;
        for (int s = 1; s <= 64 && !sig; s++)
            if (t->pending & BIT(s) && !(s >= 32 && t->mask & BIT(s))) sig = s;
        if (!sig) break;
        atomic_fetch_and(&t->pending, ~BIT(sig));
        if (actions[sig].handler <= 1) continue;
        if (t->stub) {
            uint32_t *back = stub_return_address(t->stub);
            t->r.pc = (uint64_t)back;
            t->r.x[0] = (uint64_t)*ret;
            if (*ret == -4 && restartable && actions[sig].flags & L_RESTART) {
                t->r.pc = (uint64_t)(back - 1);  // run the call again after the handler
                t->r.x[0] = x0;
            }
            t->stub = 0;
        }
        t->full = 0;
        push_frame(t, &t->r, sig, &t->info[sig], t->mask);
        *ret = (long)t->r.x[0];
        ran = true;
    }
    if (ran) {
        sigset_t s = mask_to_mac(t->mask);
        pthread_sigmask(SIG_SETMASK, &s, NULL);
    }
    return ran;
}

void signals_queue(struct thread *t, int sig, const struct linux_siginfo *info) {
    t->info[sig] = *info;
    atomic_fetch_or(&t->pending, BIT(sig));
    pthread_kill(t->host, KICK);
}

static void install(int mac, uint64_t handler, uint64_t flags) {
    struct sigaction s = {.sa_flags = SA_SIGINFO | SA_ONSTACK};
    sigfillset(&s.sa_mask);
    if (handler <= 1 && !is_fault(mac)) {
        s.sa_flags = 0;
        s.sa_handler = handler ? SIG_IGN : SIG_DFL;
    } else {
        s.sa_sigaction = on_signal;
    }
    if (mac == SIGCHLD) s.sa_flags |= (flags & L_NOCLDSTOP ? SA_NOCLDSTOP : 0) | (flags & L_NOCLDWAIT ? SA_NOCLDWAIT : 0);
    sigaction(mac, &s, NULL);
}

// Linux keeps an ignored signal while it is blocked, because someone may wait for it. macOS drops it,
// unless there is a handler. Ours finds nothing to do once the signal is unblocked.
static _Atomic uint64_t kept;
static void keep_while_blocked(uint64_t mask) {
    for (int sig = 1; sig < 32; sig++) {
        bool ignored = actions[sig].handler == 1 || (!actions[sig].handler && (sig == L_SIGCHLD || sig == 18 || sig == 23 || sig == 28));
        if (!(mask & BIT(sig)) || !ignored || !to_mac[sig] || is_fault(to_mac[sig]) || atomic_fetch_or(&kept, BIT(sig)) & BIT(sig)) continue;
        install(to_mac[sig], 2, actions[sig].handler == 1 ? L_NOCLDWAIT : 0);
    }
}

SYS(signalfd4) {
    UNUSED;
    if (d & ~(uint64_t)(02000000 | 04000)) return -22;
    int fd = (int)a, k = 0;
    uint64_t mask = *(uint64_t *)b & ~(BIT(9) | BIT(19));
    if (fd == -1) {
        while (k < 8 && signal_file[k].mask) k++;
        if (k == 8 || (fd = fifo_new(d & 04000)) < 0) return -24;
        if (!file_add(fd, FILE_SIGNAL, d, NULL)) return -24;
        signal_file[k].fd = fd;
    } else {
        while (k < 8 && !(signal_file[k].mask && signal_file[k].fd == fd)) k++;
        if (k == 8) return -22;
    }
    signal_file[k].mask = mask;
    uint64_t all = 0;
    for (int i = 0; i < 8; i++) all |= signal_file[i].mask;
    for (int sig = 1; sig < 32; sig++)
        if (mask & BIT(sig) && to_mac[sig] && !is_fault(to_mac[sig]) && actions[sig].handler <= 1) install(to_mac[sig], 2, 0);
    signal_files = all;
    sigset_t s = mask_to_mac(t->mask);
    pthread_sigmask(SIG_SETMASK, &s, NULL);
    return fd;
}
// The child reads its parent's descriptor, but its own signals don't belong in there.
void signals_after_fork(void) {
    if (!signal_files) return;
    signal_files = 0;
    memset(signal_file, 0, sizeof signal_file);
    sigset_t s = mask_to_mac(thread_self()->mask);
    pthread_sigmask(SIG_SETMASK, &s, NULL);
}

// A cloned child is a new program for macOS, which has forgotten the handlers.
void signals_after_clone(void) {
    for (int sig = 1; sig < 32; sig++) {
        if (!to_mac[sig]) continue;
        bool waited = signal_files & BIT(sig) || kept & BIT(sig);
        if (is_fault(to_mac[sig]) || waited || actions[sig].handler) install(to_mac[sig], waited && actions[sig].handler <= 1 ? 2 : actions[sig].handler, actions[sig].flags);
    }
    install(KICK, 2, 0);
}

// Ignored signals stay ignored in the next program.
void signals_before_exec(void) {
    for (int sig = 1; sig < 32; sig++) if (actions[sig].handler == 1 && to_mac[sig]) signal(to_mac[sig], SIG_IGN);
}

void signals_init(void) {
    uint32_t *code = mmap((void *)place, PAGE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (code == MAP_FAILED) die("no memory for signal returns");
    code[0] = 0xd2801168;  // mov x8, #139
    code[1] = 0xd4000001;  // svc #0
    code[2] = 0xd4000001;
    signal_svc = (uint64_t)(code + 2);
    if (patch_code((uint64_t)code, 12, 0, 0, 0, 0) < 0 || mprotect(code, PAGE, PROT_READ | PROT_EXEC)) die("can't set up signal returns");
    return_code = (uint64_t)code;
    for (int i = 1; i < 32; i++) {
        struct sigaction old;
        if (to_mac[i] && !sigaction(to_mac[i], NULL, &old) && old.sa_handler == SIG_IGN) actions[i].handler = 1;  // kept across exec
        if (is_fault(to_mac[i])) install(to_mac[i], 0, 0);
    }
    install(KICK, 2, 0);
}

void signals_thread_start(struct thread *t) {
    size_t size = 4 * PAGE;
    stack_t s = {.ss_sp = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0), .ss_size = size};
    sigaltstack(&s, NULL);
    sigset_t m = mask_to_mac(t->mask);
    pthread_sigmask(SIG_SETMASK, &m, NULL);
}

// ---- system calls ------------------------------------------------------------------------

SYS(rt_sigaction) {
    UNUSED;
    int sig = (int)a;
    if (sig < 1 || sig > 64 || (b && (sig == 9 || sig == 19))) return -22;
    struct action old = actions[sig], new;
    if (b) new = *(struct action *)b;
    if (c) *(struct action *)c = old;
    if (b) {
        actions[sig] = new;
        if (sig_to_mac(sig)) install(sig_to_mac(sig), new.handler, new.flags);
        atomic_fetch_and(&kept, ~BIT(sig));
        keep_while_blocked(t->mask & BIT(sig));
    }
    return 0;
}

SYS(rt_sigprocmask) {
    UNUSED;
    uint64_t old = t->mask, set = b ? *(uint64_t *)b : 0;
    if (b) {
        if (a > 2) return -22;
        uint64_t m = a == 0 ? old | set : a == 1 ? old & ~set : set;
        t->mask = m & ~(BIT(9) | BIT(19));
        keep_while_blocked(t->mask & ~old);
        sigset_t s = mask_to_mac(t->mask);
        pthread_sigmask(SIG_SETMASK, &s, NULL);
    }
    if (c) *(uint64_t *)c = old;
    return 0;
}

SYS(rt_sigsuspend) {
    UNUSED;
    uint64_t old = t->mask;
    t->mask = *(uint64_t *)a & ~(BIT(9) | BIT(19));
    sigset_t s = mask_to_mac(t->mask), all, before;
    sigfillset(&all);
    pthread_sigmask(SIG_SETMASK, &all, &before);  // so a signal can't slip in between the check and the wait
    while (!signals_waiting(t)) sigsuspend(&s);
    // The handler returns to the mask from before the call.
    long ret = -4;
    t->mask = old;
    if (t->traced) { signals_mask(t); return ret; }  // the tracer first
    bool ran = signals_deliver(t, &ret, 0, false);
    if (!ran) { s = mask_to_mac(old); pthread_sigmask(SIG_SETMASK, &s, NULL); }
    return ret;
}

// Waits for blocked signals. macOS's sigwait has no time limit, so a wait with one looks every millisecond.
SYS(rt_sigtimedwait) {
    UNUSED;
    uint64_t want = *(uint64_t *)a;
    struct linux_siginfo *info = (void *)b;
    struct timespec *ts = (void *)c;
    uint64_t end = ts ? (uint64_t)wait_until(t, ts->tv_sec * 1000000000 + ts->tv_nsec) : 0;
    sigset_t mac = mask_to_mac(want), kick, before, now;
    sigemptyset(&kick);
    sigaddset(&kick, KICK);
    pthread_sigmask(SIG_BLOCK, &kick, &before);
    sigaddset(&mac, KICK);
    long r = 0;
    int got = 0;
    while (!r) {
        for (int s = 32; s <= 64 && !r; s++)
            if (t->pending & want & BIT(s)) { atomic_fetch_and(&t->pending, ~BIT(s)); if (info) *info = t->info[s]; r = s; }
        if (r) break;
        if (signals_waiting(t)) { r = -4; break; }
        if (ts) {
            sigpending(&now);
            bool any = false;
            for (int s = 1; s < 32; s++) any |= sigismember(&mac, s) && sigismember(&now, s);
            if (!any) {
                if (clock_gettime_nsec_np(CLOCK_UPTIME_RAW) >= end) r = -11;
                else usleep(1000);
                continue;
            }
        }
        if (sigwait(&mac, &got) || got == KICK) { if (got == KICK) trace_kicked(t, true); continue; }
        r = sig_to_linux(got);
        if (info) *info = (struct linux_siginfo){.signo = (int)r, .from = {.pid = pid_in(getpid())}};
    }
    pthread_sigmask(SIG_SETMASK, &before, NULL);
    return r;
}

SYS(rt_sigpending) { UNUSED; sigset_t s; sigpending(&s); uint64_t m = 0; for (int i = 1; i < 32; i++) if (to_mac[i] && sigismember(&s, to_mac[i])) m |= BIT(i); *(uint64_t *)a = m; return 0; }

SYS(sigaltstack) {
    UNUSED;
    struct { uint64_t sp; int32_t flags, pad; uint64_t size; } *n = (void *)a, *o = (void *)b, old = {t->alt_sp, t->alt_size ? 0 : 2, 0, t->alt_size};
    if (n) {
        if (n->flags & 2) t->alt_sp = t->alt_size = 0;
        else if (n->size < 2048) return -12;
        else { t->alt_sp = n->sp; t->alt_size = n->size; }
    }
    if (o) memcpy(o, &old, sizeof old);
    return 0;
}

// What the receiver hears about the sender
static struct linux_siginfo from_us(int sig, int code) { return (struct linux_siginfo){.signo = sig, .code = code, .from = {.pid = pid_in(getpid()), .uid = me->uid[0]}}; }
static long signal_send(struct thread *to, int sig, int code) {
    int mac = sig_to_mac(sig);
    if (sig == 0) return 0;
    struct linux_siginfo i = from_us(sig, code);
    if (to->traced && trace_send(to->tid, &i)) return 0;
    if (mac && !is_fault(mac)) return -errno_to_linux(pthread_kill(to->host, mac));
    if (actions[sig].handler == 1) return 0;
    if (actions[sig].handler == 0) {
        if (mac) end_with(mac);
        _exit(128 + sig);
    }
    signals_queue(to, sig, &i);
    return 0;
}
int raise_in(struct thread *t, int sig) { return (int)signal_send(t, sig, 0); }

// Only Android's processes can be reached. The rest of the Mac isn't there.
static long send_to(struct proc *p, int tid, int sig) {
    if (!p) return -3;
    if (me->uid[1] && me->uid[0] != p->uid[0] && me->uid[1] != p->uid[0] && !(me->caps >> 5 & 1)) return -1;
    if (sig && trace_send(tid ? tid : pid_in(p->pid), &(struct linux_siginfo[]){from_us(sig, tid ? -6 : 0)}[0])) return 0;
    if (sig >= 32) return 0;
    int mac = sig_to_mac(sig);
    if (is_fault(mac)) atomic_fetch_or(&p->sent, BIT(sig));
    if (sig && !mac) return 0;
    int pid = p->pid;
    long r = err(kill(pid, mac));
    if (sig == 9 && !r && pid != getpid()) trace_killed(pid);
    return r;
}
SYS(tgkill) {
    UNUSED;
    if (c > 64) return -22;
    if (pid_out((int)a) != getpid()) {
        struct task *k = task_find((int)b);
        return send_to(k || a == b ? proc_find(pid_out((int)a)) : NULL, (int)b, (int)c);
    }
    struct thread *to = thread_find((int)b);
    if (c == 6 && to == t && !(t->mask & BIT(6))) backtrace(t, 6, t->r.pc, t->r.x[30], t->r.x[29], 0);
    return to ? signal_send(to, (int)c, -6) : -3;
}
SYS(rt_tgsigqueueinfo) {
    UNUSED;
    if (c > 64) return -22;
    if (pid_out((int)a) != getpid()) return -3;
    struct thread *to = thread_find((int)b);
    if (!to) return -3;
    static bool told;
    if (c == 6 && to == t && !told) { told = true; backtrace(t, 6, t->r.pc, t->r.x[30], t->r.x[29], 0); }
    if (c == 11 && to == t) backtrace(t, 11, t->fault[0], t->fault[1], t->fault[2], t->fault[3]);
    if (c && to->traced) {
        struct linux_siginfo i = *(const struct linux_siginfo *)d;
        i.signo = (int)c;
        if (trace_send(to->tid, &i)) return 0;
    }
    if (sig_to_mac((int)c)) return signal_send(to, (int)c, 0);
    if (actions[c].handler > 1) signals_queue(to, (int)c, (const struct linux_siginfo *)d);
    return 0;
}
SYS(tkill) {
    UNUSED;
    if (thread_find((int)a)) return sys_tgkill(t, (uint64_t)getpid(), a, b, 0, 0, 0);
    struct task *k = task_find((int)a);
    return k ? send_to(proc_find(k->pid), (int)a, (int)b) : -3;
}
SYS(kill) {
    UNUSED;
    if (b > 64) return -22;
    int to = (int)a, sig = (int)b;
    if (to > 0) {
        if (pid_out(to) == getpid() && sig) return signal_send(t, sig, 0);
        struct proc *p = proc_find(pid_out(to));
        if (!p) { struct task *k = task_find(to); if (k) p = proc_find(k->pid); }
        return send_to(p, 0, sig);
    }
    // A group, or everybody. Never handed to macOS as it is: "everybody" there would be the whole Mac.
    int pids[MAX_PROCS], n = proc_list(pids, MAX_PROCS), group = to == 0 ? getpgrp() : pid_out(-to);
    long r = -3;
    bool self = false;
    for (int i = 0; i < n; i++) {
        if (to == -1 ? pids[i] == getpid() || pids[i] == world->init : getpgid(pids[i]) != group) continue;
        if (pids[i] == getpid()) { self = true; continue; }
        long k = send_to(proc_find(pids[i]), 0, sig);
        if (r) r = k;
    }
    if (self) { if (sig) signal_send(t, sig, 0); r = 0; }
    return r;
}
SYS(rt_sigqueueinfo) { return sys_kill(t, a, b, 0, 0, 0, 0); }  // what comes with the signal is lost
