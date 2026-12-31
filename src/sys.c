// The system call table, threads, processes, time and futexes.
#include <errno.h>
#include <fcntl.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <mach/mach_vm.h>
#include <mach/thread_state.h>
#include <os/os_sync_wait_on_address.h>
#include <sched.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/sysctl.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "world.h"

// ---- messages and errors -----------------------------------------------------------------

static void say(const char *fmt, va_list ap) {
    char s[1024];
    int n = vsnprintf(s, sizeof s - 1, fmt, ap);
    if (n > (int)sizeof s - 2) n = sizeof s - 2;
    s[n++] = '\n';
    // Android's services have no terminal, so what we say about them goes to a file.
    if (world && world->booted) {
        char path[1100], line[1200];
        snprintf(path, sizeof path, "%s/engine.log", opt.run);
        int fd = open(path, O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, 0600);
        uint64_t ms = (clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW) - world->started) / 1000000;
        n = snprintf(line, sizeof line, "%4llu.%03llu %d %s: %.*s", ms / 1000, ms % 1000, getpid(), me ? me->name : "", n, s);
        write(fd, line, (size_t)n);
        close(fd);
        return;
    }
    write(2, "droidcrate-engine: ", 19);
    write(2, s, (size_t)n);
}
void note(const char *fmt, ...) { va_list ap; va_start(ap, fmt); say(fmt, ap); va_end(ap); }
void die(const char *fmt, ...) { va_list ap; va_start(ap, fmt); say(fmt, ap); va_end(ap); _exit(125); }

int errno_to_linux(int e) {
    static const uint8_t map[] = {[EDEADLK] = 35, [EAGAIN] = 11, [EINPROGRESS] = 115, [EALREADY] = 114, [ENOTSOCK] = 88,
        [EDESTADDRREQ] = 89, [EMSGSIZE] = 90, [EPROTOTYPE] = 91, [ENOPROTOOPT] = 92, [EPROTONOSUPPORT] = 93, [ESOCKTNOSUPPORT] = 94,
        [ENOTSUP] = 95, [EPFNOSUPPORT] = 96, [EAFNOSUPPORT] = 97, [EADDRINUSE] = 98, [EADDRNOTAVAIL] = 99, [ENETDOWN] = 100,
        [ENETUNREACH] = 101, [ENETRESET] = 102, [ECONNABORTED] = 103, [ECONNRESET] = 104, [ENOBUFS] = 105, [EISCONN] = 106,
        [ENOTCONN] = 107, [ESHUTDOWN] = 108, [ETOOMANYREFS] = 109, [ETIMEDOUT] = 110, [ECONNREFUSED] = 111, [ELOOP] = 40,
        [ENAMETOOLONG] = 36, [EHOSTDOWN] = 112, [EHOSTUNREACH] = 113, [ENOTEMPTY] = 39, [EDQUOT] = 122, [ESTALE] = 116,
        [ENOLCK] = 37, [ENOSYS] = 38, [EOVERFLOW] = 75, [ECANCELED] = 125, [EIDRM] = 43, [ENOMSG] = 42, [EILSEQ] = 84,
        [ENOATTR] = 61, [EBADMSG] = 74, [ENODATA] = 61, [EPROTO] = 71, [EOPNOTSUPP] = 95};
    if (e >= 0 && e < (int)sizeof map && map[e]) return map[e];
    return e < 35 ? e : 22;
}
long err(long r) { return r == -1 ? -errno_to_linux(errno) : r; }

// ---- threads -----------------------------------------------------------------------------

static struct thread *threads;
static pthread_mutex_t threads_lock = PTHREAD_MUTEX_INITIALIZER;

struct thread *thread_self(void) { return pthread_getspecific(KEY_THREAD); }

// A process's first thread has its process id, as on Linux. Mac process ids stay below 100,000,
// so other threads take numbers above that.
int linux_tid(void) {
    uint64_t id;
    pthread_threadid_np(NULL, &id);
    return pthread_main_np() ? pid_in(getpid()) : (int)(100000 + id % 4000000);
}

struct thread *thread_new(void) {
    struct thread *t = mmap((void *)place, PAGE_UP(sizeof *t), PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (t == MAP_FAILED) return NULL;
    t->in_host = 1;                    // until dce_enter
    return t;
}

static void thread_attach(struct thread *t, uint64_t tp) {
    t->host = pthread_self();
    pthread_setspecific(KEY_TP, (void *)tp);
    pthread_setspecific(KEY_THREAD, t);
    pthread_setspecific(KEY_ENTRY, dce_entry);
    signals_thread_start(t);
    pthread_mutex_lock(&threads_lock);
    t->next = threads;
    threads = t;
    pthread_mutex_unlock(&threads_lock);
}

struct thread *thread_find(int tid) {
    pthread_mutex_lock(&threads_lock);
    struct thread *t = threads;
    while (t && t->tid != tid) t = t->next;
    pthread_mutex_unlock(&threads_lock);
    return t;
}

void thread_kick(int tid) {
    if (pthread_mutex_trylock(&threads_lock)) return;  // maybe it is the interrupted thread that has it: next time
    for (struct thread *t = threads; t; t = t->next) if (tid < 0 ? t->waiting : t->tid == tid) pthread_kill(t->host, SIGEMT);  // KICK, see signal.c
    pthread_mutex_unlock(&threads_lock);
}

// Stop all threads but this one, or let them go on
void threads_hold(bool stop) {
    if (stop) pthread_mutex_lock(&threads_lock);
    for (struct thread *t = threads; t; t = t->next) {
        if (pthread_equal(t->host, pthread_self())) continue;
        if (stop) thread_suspend(pthread_mach_thread_np(t->host)); else thread_resume(pthread_mach_thread_np(t->host));
    }
    if (!stop) pthread_mutex_unlock(&threads_lock);
}

void thread_only_me(void) {
    struct thread *t = thread_self();
    pthread_mutex_init(&threads_lock, NULL);
    threads = t;
    t->next = NULL;
    t->host = pthread_self();
    t->tid = getpid();
    t->pending = 0;
    task_add(t->tid, getpid(), t->name);
}

void thread_exit(struct thread *t, int code) {
    trace_thread_ends(t, code, threads == t && !t->next);
    own_files_free(t);
    pthread_mutex_lock(&threads_lock);
    struct thread **p = &threads;
    while (*p != t) p = &(*p)->next;
    *p = t->next;
    bool last = !threads;
    pthread_mutex_unlock(&threads_lock);
    if (last) { trace_process_ends((uint32_t)code << 8); _exit(code); }
    task_remove(t->tid);
    if (t->clear_tid) {
        atomic_store((_Atomic uint32_t *)t->clear_tid, 0);
        os_sync_wake_by_address_all(t->clear_tid, 4, OS_SYNC_WAKE_BY_ADDRESS_SHARED);
        os_sync_wake_by_address_all(t->clear_tid, 4, OS_SYNC_WAKE_BY_ADDRESS_NONE);
    }
    if (t->reply_port) mach_port_destruct(mach_task_self(), t->reply_port, 0, 0);
    if (t->unmap_len) munmap((void *)t->unmap_at, t->unmap_len);
    stack_t old, off = {.ss_flags = SS_DISABLE};
    sigset_t all;
    sigfillset(&all);
    pthread_sigmask(SIG_SETMASK, &all, NULL);
    if (!sigaltstack(&off, &old) && old.ss_size) munmap(old.ss_sp, old.ss_size);
    pthread_setspecific(KEY_THREAD, NULL);
    munmap(t, PAGE_UP(sizeof *t));
    pthread_exit(NULL);
}

struct start { struct thread *t; uint64_t tp; _Atomic uint32_t tid; uint32_t *parent_tid, *child_tid; const struct traced *traced; uint64_t flags; };

static void *thread_start(void *arg) {
    struct start *s = arg;
    struct thread *t = s->t;
    thread_attach(t, s->tp);
    t->tid = linux_tid();
    task_add(t->tid, getpid(), t->name);
    if (s->parent_tid) *s->parent_tid = (uint32_t)t->tid;
    if (s->child_tid) *s->child_tid = (uint32_t)t->tid;
    if (s->traced) trace_new_thread(t, s->traced, s->flags);
    atomic_store(&s->tid, (uint32_t)t->tid);  // the parent frees s after this
    os_sync_wake_by_address_any(&s->tid, 4, OS_SYNC_WAKE_BY_ADDRESS_NONE);
    if (t->traced) trace_begin(t, false);
    dce_enter(t);
}

#define CLONE_VM 0x100
#define CLONE_THREAD 0x10000
#define CLONE_FILES 0x400
#define CLONE_SETTLS 0x80000
#define CLONE_PARENT_SETTID 0x100000
#define CLONE_CHILD_CLEARTID 0x200000
#define CLONE_CHILD_SETTID 0x1000000

// What a new process does first. Its memory is a copy of its parent's.
static void child_begin(struct thread *t, int parent, uint64_t a, uint64_t stack, uint64_t tp, uint32_t *child_tid) {
    proc_after_fork(parent);
    thread_only_me();
    signals_after_fork();
    binder_after_fork(t);
    dirs_after_fork();
    folders_after_fork();
    timers_after_fork();
    files_after_fork();
    own_files_settle(t);
    if (stack) t->r.sp = stack;
    if (a & CLONE_SETTLS) pthread_setspecific(KEY_TP, (void *)tp);
    if (a & CLONE_CHILD_SETTID) *child_tid = (uint32_t)pid_in(getpid());
    t->clear_tid = a & CLONE_CHILD_CLEARTID ? child_tid : NULL;
    trace_forked(t, 0, a);
}
// The same for a child that was made by fork_clone()
_Noreturn void fork_continue(struct thread *t, uint64_t own_tp, int parent, uint64_t a, uint64_t b, uint64_t d, uint64_t e) {
    pthread_setspecific(KEY_TP, (void *)own_tp);
    pthread_setspecific(KEY_THREAD, t);
    pthread_setspecific(KEY_ENTRY, dce_entry);
    dirs_after_clone();
    child_begin(t, parent, a, b, d, (uint32_t *)e);
    signals_after_clone();
    signals_thread_start(t);
    t->r.x[0] = 0;
    if (t->traced) trace_begin(t, false);
    dce_enter(t);
}

SYS(clone) {
    UNUSED;
    uint32_t *parent_tid = (uint32_t *)c, *child_tid = (uint32_t *)e;
    if (a & CLONE_THREAD) {
        if (a & CLONE_PARENT_SETTID) atomic_fetch_add((_Atomic uint32_t *)parent_tid, 0);  // a bad address ends this call, not the new thread
        if (a & CLONE_CHILD_SETTID) atomic_fetch_add((_Atomic uint32_t *)child_tid, 0);
        struct thread *n = thread_new();
        if (!n) return -12;
        n->r = t->r;
        n->r.x[0] = 0;
        n->r.sp = b;
        n->stub = t->stub;
        n->mask = t->mask;
        memcpy(n->name, t->name, sizeof n->name);
        if (a & CLONE_CHILD_CLEARTID) n->clear_tid = child_tid;
        if (!(a & CLONE_FILES)) own_files_new(n);
        struct start s = {.t = n, .tp = a & CLONE_SETTLS ? d : (uint64_t)pthread_getspecific(KEY_TP),
            .traced = t->traced, .flags = a, .parent_tid = a & CLONE_PARENT_SETTID ? parent_tid : NULL, .child_tid = a & CLONE_CHILD_SETTID ? child_tid : NULL};
        pthread_attr_t at;
        pthread_attr_init(&at);
        pthread_attr_setstacksize(&at, 256 << 10);
        pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
        pthread_t h;
        int r = pthread_create(&h, &at, thread_start, &s);
        pthread_attr_destroy(&at);
        if (r) { munmap(n, PAGE_UP(sizeof *n)); return -errno_to_linux(r); }
        while (!atomic_load(&s.tid)) os_sync_wait_on_address(&s.tid, 0, 4, OS_SYNC_WAIT_ON_ADDRESS_NONE);
        if (t->traced) trace_thread_event(t, (int)s.tid, a);
        return s.tid;
    }
    // A new process. vfork-style sharing isn't needed for correctness, only for speed.
    if (a & 0x1000) return -22;  // CLONE_PIDFD
    int parent = getpid();
    dirs_lock_all();
    mem_lock();
    pid_t pid = place ? fork_clone(t, a, b, d, e) : fork();
    mem_unlock();
    dirs_unlock_all();
    if (pid < 0) return err(-1);
    if (pid) proc_forked(pid);
    if (pid && t->traced) trace_forked(t, pid, a);
    if (pid == 0) {
        child_begin(t, parent, a, b, d, child_tid);
        return 0;
    }
    if (a & CLONE_PARENT_SETTID) *parent_tid = (uint32_t)pid;
    return pid;
}

SYS(exit) { UNUSED; thread_exit(t, (int)a & 0xff); }
SYS(exit_group) { UNUSED; trace_thread_ends(t, (int)a & 0xff, true); trace_process_ends(((uint32_t)a & 0xff) << 8); _exit((int)a & 0xff); }
SYS(set_tid_address) { UNUSED; t->clear_tid = (uint32_t *)a; return t->tid; }
SYS(gettid) { UNUSED; return t->tid; }
SYS(getpid) { UNUSED; return pid_in(getpid()); }
SYS(getppid) { UNUSED; int p = getppid(); return getpid() == world->init ? 0 : pid_in(p); }
static long group(long r) { return r < 0 ? err(-1) : pid_in((int)r); }
SYS(getpgid) { UNUSED; return a && !proc_find(pid_out((int)a)) ? -3 : group(getpgid(pid_out((int)a))); }
SYS(setpgid) {
    UNUSED;
    if (a && !proc_find(pid_out((int)a))) return -3;
    int pid = a ? pid_out((int)a) : getpid(), to = b ? pid_out((int)b) : pid;
    // When a parent and its child do this at the same time, macOS refuses one of them, maybe before the other is done.
    for (int tries = 0; setpgid(pid, to); tries++) {
        if (errno != EPERM || tries == 40) return err(-1);
        if (getpgid(pid) == to) break;
        usleep(25);
    }
    return 0;
}
SYS(getsid) { UNUSED; return a && !proc_find(pid_out((int)a)) ? -3 : group(getsid(pid_out((int)a))); }
SYS(missing) { UNUSED; return -38; }  // known not to exist, and Android can do without
SYS(setsid) { UNUSED; return err(setsid()); }
SYS(zero) { UNUSED; return 0; }  // root's ids, and calls we can accept without doing anything
SYS(sched_yield) { UNUSED; sched_yield(); return 0; }

SYS(execve) {
    UNUSED;
    const char *path = (const char *)a;
    // The rules are for a filter that isn't there. Android 7 to 9 start these a hundred times, and apps wait for it.
    // Newer ones keep one running and send it a line that begins with # to get it back, which says that it is done.
    // They also ask for lists of counters ("-nvx -L NAME"), which are empty.
    if (!strncmp(path, "/system/bin/iptables", 20) || !strncmp(path, "/system/bin/ip6tables", 21)) {
        char rest[4096], line[200];
        size_t n = 0;
        for (ssize_t got; strstr(path, "-restore") && (got = read(0, rest, sizeof rest)) > 0;) {
            for (ssize_t i = 0; i < got; i++) {
                if (n < sizeof line - 1) line[n++] = rest[i];
                if (rest[i] != '\n') continue;
                line[n] = 0;
                const char *list = strstr(line, "-L ");
                if (line[0] == '#') write(1, line, n);
                else if (list) dprintf(1, "Chain %.*s (0 references)\n    pkts      bytes target     prot opt in     out     source               destination\n", (int)strcspn(list + 3, " \n"), list + 3);
                n = 0;
            }
        }
        sys_exit_group(t, 0, 0, 0, 0, 0, 0);
    }
    return program_exec(path, (char **)b, (char **)c);
}

static void rusage_out(const struct rusage *m, uint64_t *o) {
    if (!o) return;
    const long *rest = &m->ru_maxrss;
    o[0] = (uint64_t)m->ru_utime.tv_sec; o[1] = (uint64_t)m->ru_utime.tv_usec;
    o[2] = (uint64_t)m->ru_stime.tv_sec; o[3] = (uint64_t)m->ru_stime.tv_usec;
    for (int i = 0; i < 14; i++) o[4 + i] = (uint64_t)rest[i];
    o[4] /= 1024;
}
SYS(getrusage) {
    UNUSED;
    struct rusage u;
    if (getrusage((int)a == -1 ? RUSAGE_CHILDREN : RUSAGE_SELF, &u) < 0) return err(-1);
    rusage_out(&u, (uint64_t *)b);
    return 0;
}
SYS(wait4) {
    UNUSED;
    t->waiting = true;   // before it looks: from now on, a child that is traced can interrupt it
    long r = trace_any() ? trace_wait(t, (int)a, (int *)b, (int)c, (void *)d) : wait_child(t, (int)a, (int *)b, (int)c, (void *)d);
    t->waiting = false;
    return r;
}
long wait_child(struct thread *t, int a, int *b, int c, void *d) {
    int st = 0;
    struct rusage u;
    pid_t p = wait4(a < -1 ? -pid_out(-a) : pid_out(a), &st, (c & 1 ? WNOHANG : 0) | (c & 2 ? WUNTRACED : 0) | (c & 8 ? WCONTINUED : 0), &u);
    if (p <= 0) return err(p);
    if (WIFCONTINUED(st)) st = 0xffff;
    else if (WIFSTOPPED(st)) st = sig_to_linux(WSTOPSIG(st)) << 8 | 0x7f;
    else if (WIFSIGNALED(st)) st = sig_to_linux(WTERMSIG(st)) | (st & 0x80);
    if (b) *b = st;
    rusage_out(&u, d);
    if ((st & 0x7f) != 0x7f) proc_gone(p);
    return p;
}
SYS(waitid) {
    UNUSED;
    siginfo_t i = {0};
    struct linux_siginfo *o = (void *)c;
    if (a > 2) return -22;
    int how = (d & 1 ? WNOHANG : 0) | (d & 2 ? WSTOPPED : 0) | (d & 4 ? WEXITED : 0) | (d & 8 ? WCONTINUED : 0) | (d & 0x1000000 ? WNOWAIT : 0);
    if (waitid((idtype_t)a, (id_t)pid_out((int)b), &i, how) < 0) return err(-1);
    if (o) {
        memset(o, 0, sizeof *o);
        if (i.si_pid) {
            o->signo = 17;
            o->code = i.si_code;
            o->from.pid = i.si_pid;
            o->from.status = i.si_code == CLD_EXITED ? i.si_status : sig_to_linux(i.si_status);
        }
    }
    if (i.si_pid && !(d & 0x1000000) && (i.si_code == CLD_EXITED || i.si_code == CLD_KILLED || i.si_code == CLD_DUMPED)) proc_gone(i.si_pid);
    if (e) memset((void *)e, 0, 144);
    return 0;
}
SYS(times) {
    UNUSED;
    struct rusage u;
    getrusage(RUSAGE_SELF, &u);
    if (a) {
        int64_t *o = (void *)a;
        o[0] = u.ru_utime.tv_sec * 100 + u.ru_utime.tv_usec / 10000;
        o[1] = u.ru_stime.tv_sec * 100 + u.ru_stime.tv_usec / 10000;
        o[2] = o[3] = 0;
    }
    return (long)(clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW) / 10000000);
}

SYS(prctl) {
    UNUSED;
    switch (a) {
    case 1: return 0;             // PR_SET_PDEATHSIG
    case 3: return me->dumpable;  // PR_GET_DUMPABLE
    case 4: me->dumpable = b == 1; return 0;
    case 7: return 0;             // PR_GET_KEEPCAPS
    case 8: case 22: case 24: case 28: case 29: case 35: case 36: case 41: case 47: case 57: case 0x59616d61: return 0;
        // KEEPCAPS, SECCOMP, CAPBSET_DROP, SECUREBITS, TIMERSLACK, MM, CHILD_SUBREAPER, THP_DISABLE, CAP_AMBIENT, IO_FLUSHER, PTRACER
    case 23: return b <= 40 ? 1 : -22;      // PR_CAPBSET_READ
    case 21: case 27: case 37: case 39: return 0;
    case 30: return 50000;
    case 15:                      // PR_SET_NAME
        strlcpy(t->name, (const char *)b, sizeof t->name);
        pthread_setname_np(t->name);
        task_name(t->tid, t->name);
        if (t->tid == pid_in(getpid())) memcpy(me->name, t->name, sizeof me->name);
        return 0;
    case 16: memcpy((void *)b, t->name, sizeof t->name); return 0;
    case 38: return 0;            // PR_SET_NO_NEW_PRIVS
    case 0x53564d41: return 0;    // PR_SET_VMA: names for memory, only used in listings
    }
    return -22;
}

SYS(prlimit64) {
    UNUSED;
    static const int8_t map[16] = {RLIMIT_CPU, RLIMIT_FSIZE, RLIMIT_DATA, RLIMIT_STACK, RLIMIT_CORE, RLIMIT_RSS, RLIMIT_NPROC,
        RLIMIT_NOFILE, RLIMIT_MEMLOCK, RLIMIT_AS, -1, -1, -1, -1, -1, -1};
    if (b > 15) return -22;
    if (d && !part_writable(d)) return -14;  // Chromium finds out this way whether its memory is protected
    if (b == 7) {  // open files: macOS's limit has to stay high enough for ours
        if (d) ((uint64_t *)d)[0] = ((uint64_t *)d)[1] = 32768;
        return 0;
    }
    struct rlimit m = {RLIM_INFINITY, RLIM_INFINITY};
    if (map[b] >= 0 && getrlimit(map[b], &m) < 0) return err(-1);
    if (d) {
        ((uint64_t *)d)[0] = m.rlim_cur == RLIM_INFINITY ? ~0ull : m.rlim_cur;
        ((uint64_t *)d)[1] = m.rlim_max == RLIM_INFINITY ? ~0ull : m.rlim_max;
    }
    if (c && map[b] >= 0) {
        uint64_t *n = (uint64_t *)c;
        struct rlimit w = {n[0] > RLIM_INFINITY ? RLIM_INFINITY : n[0], n[1] > RLIM_INFINITY ? RLIM_INFINITY : n[1]};
        setrlimit(map[b], &w);  // macOS may not want to go that high; Android may believe it did
    }
    return 0;
}

SYS(getrlimit) { UNUSED; return sys_prlimit64(t, 0, a, 0, b, 0, 0); }
SYS(setrlimit) { UNUSED; return sys_prlimit64(t, 0, a, b, 0, 0, 0); }

SYS(uname) {
    UNUSED;
    static const char *text[6] = {"Linux", "localhost", "6.6.0-droidcrate-engine", "#1 SMP PREEMPT", "aarch64", "localdomain"};
    for (int i = 0; i < 6; i++) strlcpy((char *)a + i * 65, text[i], 65);
    return 0;
}
// macOS has no such call, but looking at a thread's registers makes its core synchronize.
SYS(membarrier) {
    UNUSED;
    if (a == 0) return 1 | 8 | 16 | 32 | 64;  // which commands there are
    if (a == 16 || a == 64) return 0;         // registering
    if (a != 1 && a != 8 && a != 32) return -22;
    atomic_thread_fence(memory_order_seq_cst);
    thread_act_array_t all;
    mach_msg_type_number_t n;
    if (task_threads(mach_task_self(), &all, &n)) return -12;
    for (mach_msg_type_number_t i = 0; i < n; i++) {
        uintptr_t sp, values[128];
        size_t count = 128;
        if (all[i] != pthread_mach_thread_np(t->host)) thread_get_register_pointer_values(all[i], &sp, &count, values);
        mach_port_deallocate(mach_task_self(), all[i]);
    }
    mach_vm_deallocate(mach_task_self(), (mach_vm_address_t)all, n * sizeof *all);
    return 0;
}
SYS(getpriority) { UNUSED; return 20; }  // Linux's own form of "nice 0"
SYS(sched_get_priority_max) { UNUSED; return a == 1 || a == 2 ? 99 : 0; }
SYS(sched_get_priority_min) { UNUSED; return a == 1 || a == 2 ? 1 : 0; }
SYS(getcpu) { UNUSED; if (a) *(uint32_t *)a = 0; if (b) *(uint32_t *)b = 0; return 0; }
SYS(syslog) { UNUSED; return a == 10 ? 1 << 16 : 0; }  // the kernel's log is empty
SYS(getitimer) {
    UNUSED;
    struct itimerval v;
    if (getitimer((int)a, &v) < 0) return err(-1);
    int64_t *o = (void *)b;
    o[0] = v.it_interval.tv_sec; o[1] = v.it_interval.tv_usec; o[2] = v.it_value.tv_sec; o[3] = v.it_value.tv_usec;
    return 0;
}
SYS(openat);
SYS(openat2) { UNUSED; const uint64_t *how = (void *)c; return sys_openat(t, a, b, how[0], how[1], 0, 0); }
SYS(sched_getparam) { UNUSED; if (!b) return -22; *(int *)b = 0; return 0; }
SYS(getrandom) { UNUSED; if (c & ~7ull) return -22; arc4random_buf((void *)a, b); return (long)b; }
SYS(sched_getaffinity) {
    UNUSED;
    if (b < 8) return -22;
    *(uint64_t *)c = (1ull << sysconf(_SC_NPROCESSORS_ONLN)) - 1;
    return 8;
}
SYS(sysinfo) {
    UNUSED;
    struct { int64_t uptime; uint64_t loads[3], total, avail, shared, buffer, swap, free_swap; uint16_t procs, pad; uint64_t high, free_high; uint32_t unit; } *o = (void *)a;
    uint64_t mem = 0;
    size_t n = sizeof mem;
    sysctlbyname("hw.memsize", &mem, &n, NULL, 0);
    memset(o, 0, sizeof *o);
    o->uptime = (int64_t)(clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW) / 1000000000);
    o->total = mem;
    o->avail = mem / 2;
    o->procs = 1;
    o->unit = 1;
    return 0;
}

// ---- time --------------------------------------------------------------------------------

static const int clocks[] = {CLOCK_REALTIME, CLOCK_UPTIME_RAW, CLOCK_PROCESS_CPUTIME_ID, CLOCK_THREAD_CPUTIME_ID, CLOCK_UPTIME_RAW,
    CLOCK_REALTIME, CLOCK_UPTIME_RAW, CLOCK_MONOTONIC_RAW};
SYS(clock_gettime) { UNUSED; return a > 7 ? -22 : err(clock_gettime(clocks[a], (struct timespec *)b)); }
SYS(clock_getres) { UNUSED; if (a > 7) return -22; if (b) *(struct timespec *)b = (struct timespec){0, 1}; return 0; }
SYS(gettimeofday) {
    UNUSED;
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    if (a) { ((int64_t *)a)[0] = ts.tv_sec; ((int64_t *)a)[1] = ts.tv_nsec / 1000; }
    return 0;
}
// When a wait of `ns` from now ends. A debugger's stops interrupt it, and it goes on afterwards, but not from the beginning.
int64_t wait_until(struct thread *t, int64_t ns) {
    if (!t->until) t->until = (int64_t)clock_gettime_nsec_np(CLOCK_UPTIME_RAW) + ns;
    return t->until;
}
static int64_t ns_of(const struct timespec *ts) { return (ts->tv_sec > 4000000000 ? 4000000000 : ts->tv_sec) * 1000000000 + ts->tv_nsec; }
static long sleep_for(struct thread *t, struct timespec left, struct timespec *rest) {
    if (left.tv_sec < 0 || left.tv_nsec < 0 || left.tv_nsec > 999999999) return -22;
    for (int64_t end = wait_until(t, ns_of(&left)), ns;;) {
        ns = end - (int64_t)clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
        if (ns <= 0) return 0;
        left = (struct timespec){ns / 1000000000, ns % 1000000000};
        if (!nanosleep(&left, &left)) return 0;
        if (errno == EINTR && !signals_waiting(t)) continue;
        if (rest) *rest = left;
        return err(-1);
    }
}
SYS(nanosleep) { UNUSED; return sleep_for(t, *(struct timespec *)a, (void *)b); }
SYS(clock_nanosleep) {
    UNUSED;
    if (a > 7) return -22;
    struct timespec want = *(struct timespec *)c, now;
    if (!(b & 1)) return sleep_for(t, want, (void *)d);
    clock_gettime(clocks[a], &now);
    int64_t ns = (want.tv_sec - now.tv_sec) * 1000000000 + want.tv_nsec - now.tv_nsec;
    if (ns <= 0) return 0;
    return sleep_for(t, (struct timespec){ns / 1000000000, ns % 1000000000}, NULL);
}
SYS(setitimer) { UNUSED; struct itimerval n = {0}, o; int64_t *i = (void *)b, *q = (void *)c;
    if (i) n = (struct itimerval){{i[0], (int)i[1]}, {i[2], (int)i[3]}};
    if (setitimer((int)a, &n, &o) < 0) return err(-1);
    if (q) { q[0] = o.it_interval.tv_sec; q[1] = o.it_interval.tv_usec; q[2] = o.it_value.tv_sec; q[3] = o.it_value.tv_usec; }
    return 0;
}

// ---- futexes -----------------------------------------------------------------------------

// macOS finds a shared futex by its page. A private page gets a new identity after fork, so waiters and wakers would
// miss each other: memory that nobody else can see needs the other kind, whatever Android asked for.
static int memory_shared(uint64_t at) {
    mach_vm_address_t p = at;
    mach_vm_size_t len;
    vm_region_basic_info_data_64_t i;
    mach_msg_type_number_t n = VM_REGION_BASIC_INFO_COUNT_64;
    mach_port_t object;
    return !mach_vm_region(mach_task_self(), &p, &len, VM_REGION_BASIC_INFO_64, (vm_region_info_t)&i, &n, &object)
        && p <= at && i.inheritance == VM_INHERIT_SHARE;
}

#define WAITERS 0x80000000u
SYS(futex) {
    UNUSED;
    _Atomic uint32_t *p = (_Atomic uint32_t *)a;
    int op = b & 0x7f, shared = b & 128 ? 0 : 1;  // the flag values match for waiting and waking
    uint32_t val = (uint32_t)c;
    if (a & 3) return -22;
    if (shared) shared = memory_shared(a);
    switch (op) {
    case 0: case 9: {  // WAIT, WAIT_BITSET
        const struct timespec *ts = (void *)d;
        if (atomic_load(p) != val) return -11;
        int r;
        if (ts) {
            int64_t ns = op == 9 ? ns_of(ts) : wait_until(t, ns_of(ts));
            ns -= (int64_t)clock_gettime_nsec_np(op == 9 && b & 256 ? CLOCK_REALTIME : CLOCK_UPTIME_RAW);
            t->no_restart = true;
            if (ns <= 0) return -110;
            r = os_sync_wait_on_address_with_timeout(p, val, 4, (uint32_t)shared, OS_CLOCK_MACH_ABSOLUTE_TIME, (uint64_t)ns);
        } else {
            r = os_sync_wait_on_address(p, val, 4, (uint32_t)shared);
        }
        return r < 0 ? err(-1) : 0;
    }
    case 3: case 4:  // REQUEUE, CMP_REQUEUE: waking everyone is allowed, they check again
        if (op == 4 && atomic_load(p) != (uint32_t)f) return -11;
        val = INT32_MAX;
        // falls through
    case 1: case 10: {  // WAKE, WAKE_BITSET
        long n = 0;
        if (val >= INT32_MAX) return os_sync_wake_by_address_all(p, 4, (uint32_t)shared) < 0 ? 0 : 1;
        while (n < (long)val && os_sync_wake_by_address_any(p, 4, (uint32_t)shared) >= 0) n++;
        return n;
    }
    case 6: case 13: case 8: {  // LOCK_PI, LOCK_PI2, TRYLOCK_PI: the word holds the owner's thread id
        const struct timespec *ts = (void *)d;
        for (uint32_t mine = (uint32_t)t->tid;;) {
            uint32_t v = atomic_load(p);
            if (!(v & 0x3fffffff)) {
                if (atomic_compare_exchange_strong(p, &v, mine | WAITERS)) return 0;  // there may be others; unlocking will look
                continue;
            }
            if ((v & 0x3fffffff) == mine) return -35;
            if (op == 8) return -11;
            if (!(v & WAITERS) && !atomic_compare_exchange_strong(p, &v, v | WAITERS)) continue;
            int r;
            if (ts) {
                int64_t ns = (ts->tv_sec > 4000000000 ? 4000000000 : ts->tv_sec) * 1000000000 + ts->tv_nsec
                    - (int64_t)clock_gettime_nsec_np(op == 6 || b & 256 ? CLOCK_REALTIME : CLOCK_UPTIME_RAW);
                if (ns <= 0) return -110;
                r = os_sync_wait_on_address_with_timeout(p, v | WAITERS, 4, (uint32_t)shared, OS_CLOCK_MACH_ABSOLUTE_TIME, (uint64_t)ns);
            } else r = os_sync_wait_on_address(p, v | WAITERS, 4, (uint32_t)shared);
            if (r < 0 && errno == ETIMEDOUT) return -110;
            if (r < 0 && signals_waiting(t)) return -4;
        }
    }
    case 7: {  // UNLOCK_PI
        uint32_t v = atomic_load(p);
        if ((v & 0x3fffffff) != (uint32_t)t->tid) return -1;
        atomic_store(p, 0);
        os_sync_wake_by_address_any(p, 4, (uint32_t)shared);
        return 0;
    }
    }
    return -38;
}

// ---- the table ---------------------------------------------------------------------------

static const char *const names[] = {
#include "syscall_names.h"
};
const char *syscall_name(unsigned nr) { return nr < sizeof names / sizeof *names && names[nr] ? names[nr] : "?"; }

// restart: Linux runs the call again after a signal handler that asked for it
#define CALLS(X, R) \
    X(17, getcwd) X(23, dup) X(24, dup3) R(25, fcntl) R(29, ioctl) X(34, mkdirat) X(35, unlinkat) X(36, symlinkat) X(37, linkat) \
    X(38, renameat) X(43, statfs) X(44, fstatfs) X(45, truncate) X(46, ftruncate) X(48, faccessat) X(49, chdir) X(50, fchdir) \
    X(52, fchmod) X(53, fchmodat) R(56, openat) X(57, close) X(59, pipe2) X(61, getdents64) X(62, lseek) R(63, read) R(64, write) \
    R(65, readv) R(66, writev) R(67, pread64) R(68, pwrite64) R(71, sendfile) X(72, pselect6) X(73, ppoll) X(78, readlinkat) X(79, newfstatat) \
    X(80, fstat) X(82, fsync) X(83, fsync) X(88, utimensat) X(93, exit) X(94, exit_group) X(96, set_tid_address) R(98, futex) \
    X(101, nanosleep) X(103, setitimer) X(113, clock_gettime) X(114, clock_getres) X(115, clock_nanosleep) X(123, sched_getaffinity) \
    X(121, sched_getparam) X(124, sched_yield) X(129, kill) X(130, tkill) X(131, tgkill) X(132, sigaltstack) X(133, rt_sigsuspend) X(134, rt_sigaction) \
    X(135, rt_sigprocmask) X(136, rt_sigpending) X(137, rt_sigtimedwait) X(139, rt_sigreturn) X(141, getpriority) X(154, setpgid) X(155, getpgid) X(156, getsid) X(157, setsid) \
    X(160, uname) X(163, getrlimit) X(164, setrlimit) X(165, getrusage) X(166, umask) X(167, prctl) X(169, gettimeofday) X(172, getpid) X(173, getppid) X(178, gettid) \
    X(179, sysinfo) X(214, brk) X(215, munmap) X(216, mremap) X(220, clone) X(221, execve) X(222, mmap) X(226, mprotect) X(227, msync) \
    X(233, madvise) X(138, rt_sigqueueinfo) X(240, rt_tgsigqueueinfo) R(260, wait4) X(261, prlimit64) X(270, process_vm_readv) X(271, process_vm_writev) X(276, renameat2) X(278, getrandom) X(279, memfd_create) X(283, membarrier) R(32, flock) X(285, copy_file_range) \
    X(5, setxattr) X(6, lsetxattr) X(7, fsetxattr) X(8, getxattr) X(9, lgetxattr) X(10, fgetxattr) X(11, listxattr) X(12, llistxattr) X(13, flistxattr) X(14, removexattr) \
    X(15, lremovexattr) X(16, fremovexattr) X(26, inotify_init1) X(27, inotify_add_watch) X(28, inotify_rm_watch) X(33, mknodat) X(39, umount2) X(40, mount) X(41, pivot_root) \
    X(47, fallocate) X(51, chroot) X(54, fchownat) X(55, fchown) X(69, preadv) X(70, pwritev) X(74, signalfd4) R(76, splice) X(81, sync) X(267, sync) X(90, capget) X(91, capset) \
    R(95, waitid) X(97, unshare) X(268, setns) X(102, getitimer) X(116, syslog) X(117, ptrace) X(125, sched_get_priority_max) X(126, sched_get_priority_min) X(142, reboot) X(151, setfsuid) X(152, setfsgid) \
    X(153, times) X(168, getcpu) X(198, socket) X(199, socketpair) X(200, bind) X(201, listen) R(202, accept) X(203, connect) X(204, getsockname) X(205, getpeername) \
    R(206, sendto) R(207, recvfrom) X(208, setsockopt) X(209, getsockopt) X(210, shutdown) R(211, sendmsg) R(212, recvmsg) X(232, mincore) R(242, accept4) R(243, recvmmsg) R(269, sendmmsg) \
    X(291, statx) X(436, close_range) X(437, openat2) X(439, faccessat2) X(280, bpf) X(107, timer_create) X(108, timer_gettime) X(109, timer_getoverrun) X(110, timer_settime) X(111, timer_delete) \
    X(60, missing) X(105, missing) X(217, missing) X(218, missing) X(219, missing) X(241, missing) X(273, missing) X(282, missing) X(293, missing) X(425, missing) X(434, missing) X(440, missing) X(0, missing) \
    /* accepted, nothing to do: owners, ids, scheduling, robust futex lists, file hints */ \
    Z(30) Z(31) Z(84) Z(92) Z(99) Z(106) Z(112) Z(118) Z(119) Z(120) Z(122) Z(140) Z(161) Z(162) Z(170) Z(223) Z(224) Z(225) Z(228) Z(229) Z(230) Z(231) Z(274) Z(277) Z(448) \
    X(143, setregid) X(144, setgid) X(145, setreuid) X(146, setuid) X(147, setresuid) X(148, getresuid) X(149, setresgid) X(150, getresgid) \
    X(158, getgroups) X(159, setgroups) X(174, getuid) X(175, geteuid) X(176, getgid) X(177, getegid) \
    X(19, eventfd2) X(20, epoll_create1) X(21, epoll_ctl) X(22, epoll_pwait) X(85, timerfd_create) X(86, timerfd_settime) X(87, timerfd_gettime)
SYS(sync); SYS(missing);
#define DECLARE(nr, name) SYS(name);
#define Z(nr)
CALLS(DECLARE, DECLARE)
#undef Z
#define ENTRY(nr, name) [nr] = {sys_##name, false},
#define RESTART(nr, name) [nr] = {sys_##name, true},
#define Z(nr) [nr] = {sys_zero, false},
static const struct { syscall_fn fn; bool restart; } table[] = {CALLS(ENTRY, RESTART)};

static void trace(struct thread *t, unsigned nr, const uint64_t *x) {
    char path[600] = "";
    int p = nr == 27 || nr == 33 || nr == 54 || nr == 53 || nr == 291 || nr == 56 || nr == 79 || nr == 48 || nr == 78 || nr == 35 || nr == 34 ? 1 : nr == 221 || nr == 43 || nr == 49 ? 0 : -1;
    if (p >= 0 && x[p]) snprintf(path, sizeof path, " \"%s\"", (const char *)x[p]);
    note("[%d] %s(%#llx, %#llx, %#llx, %#llx, %#llx, %#llx)%s", t->tid, syscall_name(nr), x[0], x[1], x[2], x[3], x[4], x[5], path);
}

void dce_syscall(struct thread *t) {
    uint64_t *x = t->r.x, first = x[0];
    unsigned nr = (unsigned)x[8];
    bool known = nr < sizeof table / sizeof *table && table[nr].fn;
    if (t->traced && trace_before_call(t)) return;
    if (t->resumes != t->r.sp) t->until = 0;
    t->resumes = 0;
    if (me->trace) trace(t, nr, x);
    if (!known) {
        static _Atomic uint8_t said[512];
        if (nr >= 512 || !atomic_exchange(&said[nr], 1)) note("system call %u (%s) isn't supported yet", nr, syscall_name(nr));
        x[0] = (uint64_t)-38l;
        if (trace_after_call(t, -38, first, -1)) return;
        signals_deliver(t, (long *)&x[0], first, false);
        return;
    }
    long ret;
    t->no_restart = false;
    do {
        for (int again = 0; again < 2; again++) {
            ret = t->own ? own_files_call(t, nr, x, table[nr].fn) : table[nr].fn(t, x[0], x[1], x[2], x[3], x[4], x[5]);
            if (ret != -14 || again || !mixed_writable()) break;
        }
        if (t->traced && signals_waiting(t)) break;
        if (signals_waiting(t)) { signals_deliver(t, &ret, first, table[nr].restart && !t->no_restart); break; }
    } while (ret == -4 && table[nr].restart);  // woken by a signal Android never sees
    x[0] = (uint64_t)ret;
    if (me->trace) note("[%d]   %s = %ld%s", t->tid, syscall_name(nr), ret, ret < 0 && ret > -200 ? " (error)" : "");
    if (t->traced || t->svc_at) trace_after_call(t, ret, first, table[nr].restart && !t->no_restart);
}

void dce_check_signals(struct thread *t) {
    long ret = (long)t->r.x[0];
    if ((t->traced || t->svc_at) && trace_after_call(t, ret, 0, -2)) return;
    if (t->pending) signals_deliver(t, &ret, t->r.x[0], false);
    t->r.x[0] = (uint64_t)ret;
}

void dce_syscall_fault(struct thread *t) {
    if (me->trace) note("[%d]   %s = EFAULT", t->tid, syscall_name((unsigned)t->r.x[8]));
    t->r.x[0] = (uint64_t)-14l;
    dce_check_signals(t);
}

// The process's first thread
_Noreturn void thread_first(const struct regs *r) {
    struct thread *t = thread_new();
    if (!t) die("out of memory");
    t->r = *r;
    sigset_t s;
    pthread_sigmask(SIG_SETMASK, NULL, &s);  // a blocked signal stays blocked across exec
    for (int i = 1; i < 32; i++) if (sig_to_mac(i) && sigismember(&s, sig_to_mac(i))) t->mask |= 1ull << (i - 1);
    t->tid = pid_in(getpid());
    thread_attach(t, 0);
    strlcpy(t->name, strrchr(opt.exe, '/') ? strrchr(opt.exe, '/') + 1 : opt.exe, sizeof t->name);
    strlcpy(me->name, t->name, sizeof me->name);
    for (int i = 0; i < MAX_THREADS; i++) if (world->tasks[i].tid && world->tasks[i].pid == getpid()) world->tasks[i].tid = 0;  // before execve
    task_add(t->tid, getpid(), t->name);
    trace_begin(t, true);
    dce_enter(t);
}
