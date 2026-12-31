// An Android program that debugs its own children, in the ways lldb and Android's crash reports do. The output must
// match tests/expected/trace.txt, which is what a real Linux kernel said ("young", "killed" and "timed" came later and
// follow Linux's manual pages).
#define _GNU_SOURCE
#include <dirent.h>
#include <dlfcn.h>
#include <elf.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/futex.h>
#include <poll.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/mman.h>
#include <sys/ptrace.h>
#include <sys/select.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <sys/user.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define SAY(...) do { printf(__VA_ARGS__); fflush(stdout); } while (0)
static void ok(const char *what, int good) { SAY("%-60s %s\n", what, good ? "ok" : "FAILED"); }

extern long walk(long, void *), stop_here(long);
extern const char walk_end[], walk_word[];

static struct shared { _Atomic int a, b, go, stop; _Atomic long n; long number; int tid; } *sh;
static volatile long word = 0x1234;
static volatile char room[64];

static long pt(int op, int pid, long a, long d) { errno = 0; return ptrace(op, pid, (void *)a, (void *)d); }
static struct user_regs_struct regs(int pid) {
    struct user_regs_struct r = {0};
    struct iovec v = {&r, sizeof r};
    if (pt(PTRACE_GETREGSET, pid, NT_PRSTATUS, (long)&v)) SAY("registers of %s: %s\n", "the child", strerror(errno));
    return r;
}
static long set(int pid, struct user_regs_struct *r) { struct iovec v = {r, sizeof *r}; return pt(PTRACE_SETREGSET, pid, NT_PRSTATUS, (long)&v); }
static siginfo_t info(int pid) { siginfo_t i = {0}; pt(PTRACE_GETSIGINFO, pid, 0, (long)&i); return i; }
static int await(int pid) {
    int s = -1, r;
    alarm(10);
    do r = waitpid(pid, &s, __WALL); while (r < 0 && errno == EINTR);
    alarm(0);
    return r == pid || (pid == -1 && r > 0) ? s : -1;
}
static const char *say(int s) {
    static char b[4][64]; static int i;
    char *p = b[i++ % 4];
    if (s == -1) sprintf(p, "nothing: %s", strerror(errno));
    else if (WIFEXITED(s)) sprintf(p, "exit %d", WEXITSTATUS(s));
    else if (WIFSIGNALED(s)) sprintf(p, "killed by %d", WTERMSIG(s));
    else sprintf(p, "stop %d%s, event %d", WSTOPSIG(s) & 0x7f, WSTOPSIG(s) & 0x80 ? " in a call" : "", s >> 16);
    return p;
}
static void nap(int ms) { struct timespec t = {ms / 1000, ms % 1000 * 1000000}; nanosleep(&t, NULL); }
static void up_to(_Atomic int *what, int value) { for (int i = 0; i < 3000 && *what != value; i++) nap(1); }
static int start(void (*child)(void), int traced) {
    fflush(stdout);
    int pid = fork();
    if (pid) return pid;
    if (traced) { ptrace(PTRACE_TRACEME, 0, 0, 0); raise(SIGSTOP); }
    child();
    _exit(0);
}
static int start_stopped(void (*child)(void), long options) {
    int pid = start(child, 1), s = await(pid);
    if (!WIFSTOPPED(s) || WSTOPSIG(s) != SIGSTOP) SAY("it didn't stop at first: %s\n", say(s));
    if (options) pt(PTRACE_SETOPTIONS, pid, 0, options);
    return pid;
}
static void finish(int pid) { kill(pid, SIGKILL); while (waitpid(pid, NULL, __WALL) > 0 || errno == EINTR) if (errno == EINTR) errno = 0; }

// ---- 1: look and change
static void c_word(void) { _exit(word == 0x5678 ? 42 : 1); }
static void look(void) {
    int pid = start(c_word, 1), s = await(pid);
    SAY("a child that wants to be traced: %s\n", say(s));
    struct user_regs_struct r = regs(pid);
    ok("its registers", r.pc && r.sp && !(r.pc & 3));
    ok("its memory", pt(PTRACE_PEEKDATA, pid, (long)&word, 0) == 0x1234 && !errno);
    ok("change it", !pt(PTRACE_POKEDATA, pid, (long)&word, 0x5678) && pt(PTRACE_PEEKDATA, pid, (long)&word, 0) == 0x5678 && word == 0x1234);
    pt(PTRACE_PEEKDATA, pid, 8, 0);
    SAY("memory that isn't there: %s\n", strerror(errno));
    struct iovec v = {(void *)room, 4096};
    char big[4096]; v.iov_base = big;
    pt(PTRACE_GETREGSET, pid, NT_PRSTATUS, (long)&v); SAY("sizes: %zu", v.iov_len);
    v.iov_len = 4096; pt(PTRACE_GETREGSET, pid, NT_PRFPREG, (long)&v); SAY(" %zu", v.iov_len);
    v.iov_len = 8; long e = pt(PTRACE_GETREGSET, pid, 0x401, (long)&v);
    ok(" and the thread's pointer", !e && v.iov_len == 8 && *(long *)big == (long)__builtin_thread_pointer());
    v.iov_len = 4096; e = pt(PTRACE_GETREGSET, pid, 0x999, (long)&v); SAY("registers that don't exist: %s\n", strerror(errno));
    SAY("go on: %ld, and it ends: ", pt(PTRACE_CONT, pid, 0, 0));
    SAY("%s\n", say(await(pid)));
    e = pt(PTRACE_CONT, pid, 0, 0); SAY("then it is gone: %s\n", strerror(errno));
}

// ---- 2: attach
static void c_busy(void) { sh->a = 1; while (!sh->stop) sh->n++; _exit(5); }
static int fds[2];
static void c_read(void) { char c = 0; sh->a = 1; long n = read(fds[0], &c, 1); _exit(n == 1 ? c : 100 + errno); }
static void c_pause(void) { sh->a = 1; pause(); _exit(6); }
static void c_sleep(void) { sh->a = 1; struct timespec t = {0, 300000000}, left = {0}; int r = nanosleep(&t, &left); _exit(r ? 90 : 7); }
static void c_poll(void) {
    sh->a = 1;
    struct timespec a, b; clock_gettime(CLOCK_MONOTONIC, &a);
    int r = usleep(200000); clock_gettime(CLOCK_MONOTONIC, &b);
    _exit(r ? 91 : (b.tv_sec - a.tv_sec) * 1000 + (b.tv_nsec - a.tv_nsec) / 1000000 >= 199 ? 8 : 92);
}
static void attach(void) {
    memset(sh, 0, sizeof *sh);
    int pid = start(c_busy, 0);
    up_to(&sh->a, 1);
    long r = pt(PTRACE_PEEKDATA, pid, (long)&word, 0);
    SAY("a stranger may not look: %ld %s\n", r, strerror(errno));
    SAY("attach to a busy child: %ld ", pt(PTRACE_ATTACH, pid, 0, 0));
    SAY("%s\n", say(await(pid)));
    long n = sh->n; nap(20);
    ok("it stands still", n == sh->n);
    char line[256], path[64], state[64] = ""; int tracer = 0;
    sprintf(path, "/proc/%d/status", pid);
    FILE *f = fopen(path, "r");
    while (f && fgets(line, sizeof line, f)) { sscanf(line, "TracerPid: %d", &tracer); if (!strncmp(line, "State:", 6)) strcpy(state, line + 7); }
    if (f) fclose(f);
    ok("/proc names the tracer", tracer == getpid());
    SAY("/proc about its state: %s", state);
    r = pt(PTRACE_ATTACH, pid, 0, 0); SAY("attach once more: %s\n", strerror(errno));
    SAY("go on: %ld\n", pt(PTRACE_CONT, pid, 0, 0));
    r = pt(PTRACE_PEEKDATA, pid, (long)&word, 0); SAY("look while it runs: %s\n", strerror(errno));
    n = sh->n; nap(20); ok("it runs", n != sh->n);
    SAY("nothing to wait for: %d\n", waitpid(pid, NULL, WNOHANG));
    kill(pid, SIGSTOP); SAY("a signal stops it, too: %s\n", say(await(pid)));
    SAY("leave it: %ld\n", pt(PTRACE_DETACH, pid, 0, 0));
    n = sh->n; nap(20); ok("it runs", n != sh->n);
    sh->stop = 1; SAY("and ends: %s\n", say(await(pid)));

    static const struct { const char *name; void (*child)(void); int nr; } calls[] = {{"read", c_read, SYS_read}, {"pause", c_pause, SYS_ppoll},
        {"nanosleep", c_sleep, SYS_nanosleep}, {"usleep", c_poll, SYS_nanosleep}};
    for (int i = 0; i < 4; i++) {
        sh->a = 0;
        if (pipe(fds)) return;
        pid = start(calls[i].child, 0);
        up_to(&sh->a, 1); nap(50);
        r = pt(PTRACE_ATTACH, pid, 0, 0);
        int s = await(pid);
        SAY("attach during %s: %ld %s", calls[i].name, r, say(s));
        for (int j = 0; j < 3; j++) { pt(PTRACE_CONT, pid, 0, 0); nap(10); kill(pid, SIGSTOP); s = await(pid); }
        SAY(", three times more: %s", say(s));
        pt(PTRACE_DETACH, pid, 0, 0);
        nap(20);
        if (i == 0) write(fds[1], "\x21", 1);
        if (i == 1) kill(pid, SIGTERM);
        SAY(", then: %s\n", say(await(pid)));
        close(fds[0]); close(fds[1]);
    }
    r = pt(PTRACE_ATTACH, getpid(), 0, 0); SAY("attach to itself: %s\n", strerror(errno));
    r = pt(PTRACE_ATTACH, 4194303, 0, 0); SAY("to nobody: %s\n", strerror(errno));
}

// ---- 3: breakpoints and steps
static void c_break(void) { long s = 0; for (int i = 0; i < 3; i++) s += stop_here(20 + i); _exit((int)s); }
static void breakpoints(void) {
    int pid = start_stopped(c_break, 0);
    long was = pt(PTRACE_PEEKTEXT, pid, (long)stop_here, 0), brk = (was & ~0xffffffffl) | 0xd4200000;
    SAY("breakpoint: %ld\n", pt(PTRACE_POKETEXT, pid, (long)stop_here, brk));
    ok("it is there", pt(PTRACE_PEEKTEXT, pid, (long)stop_here, 0) == brk);
    for (int i = 0; i < 3; i++) {
        pt(PTRACE_CONT, pid, 0, 0);
        int s = await(pid);
        struct user_regs_struct r = regs(pid);
        siginfo_t in = info(pid);
        SAY("%s, at the function: %d, code %d, address: %d, x0 = %ld\n", say(s), r.pc == (long)stop_here, in.si_code, in.si_addr == (void *)stop_here, r.regs[0]);
        pt(PTRACE_POKETEXT, pid, (long)stop_here, was);
        pt(PTRACE_SINGLESTEP, pid, 0, 0);
        s = await(pid); r = regs(pid); in = info(pid);
        SAY("  step: %s, code %d, %ld on, x0 = %ld\n", say(s), in.si_code, r.pc - (long)stop_here, r.regs[0]);
        pt(PTRACE_POKETEXT, pid, (long)stop_here, brk);
    }
    pt(PTRACE_POKETEXT, pid, (long)stop_here, was);
    pt(PTRACE_CONT, pid, 0, 0);
    SAY("then: %s\n", say(await(pid)));

    // The same in the C library's code, right at a system call
    void *at = dlsym(RTLD_DEFAULT, "getppid");
    pid = start_stopped((void (*)(void))at, 0);
    int n = 0;
    while (n < 64 && ((uint32_t)pt(PTRACE_PEEKTEXT, pid, (long)at + n * 4, 0) != 0xd4000001)) n++;
    ok("the C library's system calls look like that", n < 64);
    Dl_info d; dladdr(at, &d);
    int fd = open(d.dli_fname, O_RDONLY);
    char *file = mmap(NULL, 2 << 20, PROT_READ, MAP_PRIVATE, fd, 0);
    // libc's code starts at an offset of its own: look for the function
    int same = 0;
    long here[4]; for (int i = 0; i < 4; i++) here[i] = pt(PTRACE_PEEKTEXT, pid, (long)at + i * 8, 0);
    for (long o = 0; file != MAP_FAILED && o + 32 < 2 << 20 && !same; o += 4) same = !memcmp(file + o, here, 32);
    ok("and its code is what the file says", same);
    was = pt(PTRACE_PEEKTEXT, pid, (long)at + n * 4, 0); brk = (was & ~0xffffffffl) | 0xd4200000;
    pt(PTRACE_POKETEXT, pid, (long)at + n * 4, brk);
    pt(PTRACE_CONT, pid, 0, 0);
    int s = await(pid);
    struct user_regs_struct r = regs(pid);
    SAY("breakpoint at a system call: %s, there: %d, x8 = %ld\n", say(s), r.pc == (long)at + n * 4, r.regs[8]);
    pt(PTRACE_POKETEXT, pid, (long)at + n * 4, was);
    pt(PTRACE_SINGLESTEP, pid, 0, 0);
    s = await(pid); r = regs(pid);
    SAY("  step: %s, %ld on, result right: %d\n", say(s), r.pc - (long)at - n * 4, r.regs[0] == getpid());
    pt(PTRACE_CONT, pid, 0, 0);
    SAY("then: %s\n", say(await(pid)));
}
static void c_walk(void) { _exit((int)walk(5, (void *)room)); }
static void steps(void) {
    int pid = start_stopped(c_walk, 0);
    long was = pt(PTRACE_PEEKTEXT, pid, (long)walk, 0);
    pt(PTRACE_POKETEXT, pid, (long)walk, (was & ~0xffffffffl) | 0xd4200000);
    pt(PTRACE_CONT, pid, 0, 0);
    int s = await(pid), n = 0;
    pt(PTRACE_POKETEXT, pid, (long)walk, was);
    struct user_regs_struct r = regs(pid), b;
    r.pstate &= 0xfffffff;
    set(pid, &r);
    SAY("walk: %s\n", say(s));
    while (r.pc >= (long)walk && r.pc < (long)walk_end && n++ < 200) {
        pt(PTRACE_SINGLESTEP, pid, 0, 0);
        s = await(pid);
        if (!WIFSTOPPED(s) || s >> 8 != SIGTRAP) { SAY("%s\n", say(s)); break; }
        b = r; r = regs(pid);
        if (r.pc == b.pc && !memcmp(r.regs, b.regs, sizeof r.regs)) { n--; continue; }  // Linux stops twice after a system call
        long to = r.pc - (long)walk;
        if (to < 0 || to > walk_end - (char *)walk) SAY("  out"); else SAY("  %02lx", to);
        for (int i = 0; i < 31; i++) {
            if (r.regs[i] == b.regs[i]) continue;
            unsigned long v = r.regs[i];
            if (v >= (long)walk && v < (long)walk_word + 16) SAY(" x%d=walk+%lx", i, v - (long)walk);
            else if (v >= (long)room && v <= (long)room + 64) SAY(" x%d=room+%lx", i, v - (long)room);
            else if (i == 29) SAY(" x29=%s", v == r.sp ? "sp" : "?"); else if (i == 30) SAY(" x30=?");
            else if (v == (long)__builtin_thread_pointer()) SAY(" x%d=tp", i);
            else if (v == pid) SAY(" x%d=pid", i);
            else if ((v & ~0xfffl) == ((long)walk_word & ~0xfffl)) SAY(" x%d=page", i);
            else SAY(" x%d=%lx", i, v);
        }
        if (r.sp != b.sp) SAY(" sp%+ld", (long)(r.sp - b.sp));
        if (r.pstate >> 28 != b.pstate >> 28) SAY(" flags=%lx", r.pstate >> 28);
        SAY("\n");
    }
    struct iovec v; struct user_fpsimd_struct fp; v.iov_base = &fp; v.iov_len = sizeof fp;
    pt(PTRACE_GETREGSET, pid, NT_PRFPREG, (long)&v);
    SAY("%d steps, v0 = %lx, v1 = %lx\n", n, (unsigned long)fp.vregs[0], (unsigned long)(fp.vregs[1] >> 64));
    pt(PTRACE_CONT, pid, 0, 0);
    SAY("then: %s\n", say(await(pid)));

    // 3000 steps of ordinary code
    pid = start_stopped(c_break, 0);
    for (n = 0; n < 3000; n++) { pt(PTRACE_SINGLESTEP, pid, 0, 0); s = await(pid); if (!WIFSTOPPED(s) || WSTOPSIG(s) != SIGTRAP) break; }
    if (WIFSTOPPED(s)) { pt(PTRACE_CONT, pid, 0, 0); s = await(pid); }
    SAY("many steps, then: %s\n", say(s));
}

// ---- 4: registers: run a function in the child
static long sum(long a, long b, long c) { return a * 100 + b * 10 + c; }
static void call(void) {
    memset(sh, 0, sizeof *sh);
    int pid = start(c_busy, 0);
    up_to(&sh->a, 1);
    pt(PTRACE_ATTACH, pid, 0, 0); await(pid);
    struct user_regs_struct was = regs(pid), r = was;
    long at = (long)stop_here, code = pt(PTRACE_PEEKTEXT, pid, at, 0);
    pt(PTRACE_POKETEXT, pid, at, (code & ~0xffffffffl) | 0xd4200000);
    r.pc = (long)sum; r.regs[30] = at; r.regs[0] = 4; r.regs[1] = 5; r.regs[2] = 6; r.sp = (r.sp - 512) & ~15ull;
    long e = set(pid, &r);
    pt(PTRACE_CONT, pid, 0, 0);
    int s = await(pid);
    r = regs(pid);
    SAY("run a function there: %ld %s, result %ld\n", e, say(s), r.regs[0]);
    pt(PTRACE_POKETEXT, pid, at, code);
    set(pid, &was);
    long n = sh->n;
    pt(PTRACE_DETACH, pid, 0, 0);
    nap(20); ok("it goes on where it was", n != sh->n);
    sh->stop = 1; SAY("then: %s\n", say(await(pid)));
}

// ---- 5: signals
static void on(int sig) { sh->a = sig; sh->b++; }
static void send(int sig) { syscall(SYS_tgkill, getpid(), gettid(), sig); }
static void c_signals(void) {
    signal(SIGUSR1, on); signal(SIGUSR2, on); signal(SIGSEGV, SIG_DFL);
    send(SIGUSR1); if (sh->b != 0) _exit(1);                 // the tracer drops it
    send(SIGUSR1); if (sh->b != 1 || sh->a != SIGUSR1) _exit(2);  // lets it through
    send(SIGUSR1); if (sh->b != 2 || sh->a != SIGUSR2) _exit(3);  // makes another one of it
    *(volatile int *)16 = 1;
    _exit(4);
}
static void signals(void) {
    memset(sh, 0, sizeof *sh);
    int pid = start_stopped(c_signals, 0), give[] = {0, SIGUSR1, SIGUSR2};
    pt(PTRACE_CONT, pid, 0, 0);
    for (int i = 0; i < 3; i++) {
        int s = await(pid);
        siginfo_t in = info(pid);
        SAY("a signal: %s, signal %d code %d from itself: %d\n", say(s), in.si_signo, in.si_code, in.si_pid == pid);
        pt(PTRACE_CONT, pid, 0, give[i]);
    }
    int s = await(pid);
    siginfo_t in = info(pid);
    SAY("a crash: %s, code %d, address %ld\n", say(s), in.si_code, (long)in.si_addr);
    pt(PTRACE_CONT, pid, 0, 0);
    SAY("without the signal it happens again: %s\n", say(await(pid)));
    pt(PTRACE_CONT, pid, 0, SIGSEGV);
    SAY("with it: %s\n", say(await(pid)));
    // A step into a handler
    memset(sh, 0, sizeof *sh);
    pid = start_stopped(c_signals, 0);
    pt(PTRACE_CONT, pid, 0, 0); await(pid);
    pt(PTRACE_SINGLESTEP, pid, 0, SIGUSR1);
    s = await(pid);
    struct user_regs_struct r = regs(pid);
    SAY("a step into the handler: %s, there: %d, x0 = %ld\n", say(s), r.pc == (long)on, r.regs[0]);
    finish(pid);
}

// ---- 6: system calls
static void c_calls(void) { long p = syscall(SYS_getpid); syscall(SYS_close, -1); _exit(p == getpid() ? 3 : 4); }
static void calls(void) {
    int pid = start_stopped(c_calls, PTRACE_O_TRACESYSGOOD);
    int seen = 0;
    for (int i = 0; i < 40; i++) {
        pt(PTRACE_SYSCALL, pid, 0, 0);
        int s = await(pid);
        if (!WIFSTOPPED(s)) { SAY("then: %s\n", say(s)); return; }
        struct user_regs_struct r = regs(pid);
        if (r.regs[8] == SYS_getpid && r.regs[8] < 1000) seen = 1;
        if (!seen || (r.regs[8] != SYS_getpid && r.regs[8] != SYS_close && r.regs[8] != SYS_exit_group)) continue;
        SAY("call %ld: %s, x0 is pid: %d, -1: %d, EBADF: %d\n", r.regs[8], say(s), r.regs[0] == pid, (int)r.regs[0] == -1, (long)r.regs[0] == -EBADF);
    }
    finish(pid);
}

// ---- 7: seize, interrupt, events
static void *thread(void *a) { sh->tid = gettid(); sh->b = 1; while (!sh->stop) nap(1); return a; }
static void c_clone(void) { pthread_t t; pthread_create(&t, NULL, thread, NULL); pthread_join(t, NULL); nap(20); _exit(9); }
static void c_fork(void) { int p = fork(); if (!p) _exit(11); int s; waitpid(p, &s, 0); _exit(WEXITSTATUS(s)); }
static void c_vfork(void) { int p = vfork(); if (!p) _exit(12); int s; waitpid(p, &s, 0); _exit(WEXITSTATUS(s)); }
static char self[256];
static void c_exec(void) { execl(self, self, "end", NULL); _exit(1); }
static void events(void) {
    memset(sh, 0, sizeof *sh);
    int pid = start(c_busy, 0);
    up_to(&sh->a, 1);
    SAY("seize: %ld", pt(PTRACE_SEIZE, pid, 0, 0));
    long n = sh->n; nap(100); SAY(", it runs on: %d", n != sh->n);
    SAY(", interrupt: %ld", pt(PTRACE_INTERRUPT, pid, 0, 0));
    SAY(", %s\n", say(await(pid)));
    pt(PTRACE_CONT, pid, 0, 0);
    n = sh->n; nap(20); SAY("go on: %d", n != sh->n);
    pt(PTRACE_INTERRUPT, pid, 0, 0); SAY(", again: %s", say(await(pid)));
    pt(PTRACE_DETACH, pid, 0, 0); sh->stop = 1;
    SAY(", leave: %s\n", say(await(pid)));

    // A program that has stopped itself before anybody traced it, which is how strace starts one
    pid = fork();
    if (!pid) { kill(getpid(), SIGSTOP); _exit(5); }
    int st = 0;
    waitpid(pid, &st, WUNTRACED);
    SAY("a stopped program: %d, seize: %ld", WIFSTOPPED(st) && WSTOPSIG(st) == SIGSTOP, pt(PTRACE_SEIZE, pid, 0, 0));
    kill(pid, SIGCONT);
    alarm(10);
    while (waitpid(pid, &st, __WALL) == pid && WIFSTOPPED(st)) pt(PTRACE_CONT, pid, 0, st >> 16 ? 0 : WSTOPSIG(st));
    alarm(0);
    SAY(", woken it goes on to its end: %d\n", WIFEXITED(st) && WEXITSTATUS(st) == 5);

    static const struct { const char *name; void (*child)(void); long options; } kinds[] = {
        {"a thread", c_clone, PTRACE_O_TRACECLONE}, {"a fork", c_fork, PTRACE_O_TRACEFORK}, {"a vfork", c_vfork, PTRACE_O_TRACEVFORK | PTRACE_O_TRACEVFORKDONE},
        {"another program", c_exec, PTRACE_O_TRACEEXEC}, {"another program, without the option", c_exec, 0}, {"the end", c_word, PTRACE_O_TRACEEXIT}};
    for (int i = 0; i < 6; i++) {
        memset(sh, 0, sizeof *sh);
        pid = start_stopped(kinds[i].child, kinds[i].options);
        SAY("%s:\n", kinds[i].name);
        int kid = 0, first = 0;
        unsigned long m = 0;
        sh->stop = 1;
        pt(PTRACE_CONT, pid, 0, 0);
        char main_[512] = "", other[512] = "";
        for (;;) {
            int s, who;
            alarm(10);
            do who = waitpid(-1, &s, __WALL); while (who < 0 && errno == EINTR);
            alarm(0);
            if (who < 0) break;
            if (WIFSTOPPED(s) && s >> 8 == SIGCHLD) { pt(PTRACE_CONT, who, 0, SIGCHLD); continue; }  // it doesn't matter to anybody here
            char *log = who == pid ? main_ : other;
            sprintf(log + strlen(log), "%s; ", say(s));
            if (who == pid && s >> 16 && WIFSTOPPED(s)) {
                pt(PTRACE_GETEVENTMSG, pid, 0, (long)&m);
                if (s >> 16 == 1 || s >> 16 == 2 || s >> 16 == 3) kid = (int)m;
                if (s >> 16 == PTRACE_EVENT_EXIT) sprintf(log + strlen(log), "(code %lx); ", m);
                if (s >> 16 == PTRACE_EVENT_EXEC) sprintf(log + strlen(log), "(%s); ", m == (unsigned long)pid ? "itself" : "?");
            }
            if (who != pid) first = who;
            if (WIFSTOPPED(s)) pt(PTRACE_CONT, who, 0, 0);
            if (who == pid && !WIFSTOPPED(s) && !(first && kid && !*other)) { if (!kid || strstr(other, "exit")) break; }
        }
        SAY("  it: %s\n", main_);
        if (*other) SAY("  the new one: %swas named: %d\n", other, kid == first);
    }
}

// ---- 8: many threads, some busy, some waiting
static void *busy(void *a) { while (!sh->stop) sh->n++; return a; }
static void *waits(void *a) { char c; read(fds[0], &c, 1); return a; }
static void c_many(void) {
    pthread_t t[8];
    for (int i = 0; i < 8; i++) pthread_create(&t[i], NULL, i & 1 ? waits : busy, NULL);
    sh->a = 1;
    for (int i = 0; i < 8; i++) pthread_join(t[i], NULL);
    _exit(13);
}
static void many(void) {
    memset(sh, 0, sizeof *sh);
    if (pipe(fds)) return;
    int pid = start(c_many, 0), stops = 0, good = 1;
    up_to(&sh->a, 1); nap(20);
    for (int round = 0; round < 20; round++) {
        int tids[16], n = 0;
        char path[64]; sprintf(path, "/proc/%d/task", pid);
        DIR *d = opendir(path);
        for (struct dirent *e; d && n < 16 && (e = readdir(d));) if (atoi(e->d_name)) tids[n++] = atoi(e->d_name);
        closedir(d);
        for (int i = 0; i < n; i++) good &= !pt(PTRACE_SEIZE, tids[i], 0, 0);
        for (int i = 0; i < n; i++) good &= !pt(PTRACE_INTERRUPT, tids[i], 0, 0);
        for (int i = 0; i < n; i++) { int s = await(tids[i]); stops += s >> 8 == (SIGTRAP | PTRACE_EVENT_STOP << 8); }
        long c = sh->n; if (n > 0) nap(2); good &= c == sh->n;
        for (int i = 0; i < n; i++) { struct user_regs_struct r = regs(tids[i]); good &= r.pc != 0; }
        for (int i = 0; i < n; i++) good &= !pt(PTRACE_DETACH, tids[i], 0, 0);
    }
    SAY("9 threads, stopped and left 20 times: %d stops, %s\n", stops, good ? "ok" : "FAILED");
    sh->stop = 1; write(fds[1], "abcd", 4);
    SAY("then: %s\n", say(await(pid)));
}

// A thread that has only just been made stops before it has run any code. More signals mustn't stop it a second time there.
static void c_young(void) {
    signal(SIGUSR1, on); signal(SIGURG, SIG_DFL);
    pthread_t t;
    pthread_create(&t, NULL, thread, NULL);
    pthread_join(t, NULL);
    _exit(sh->a == SIGUSR1 ? 14 : 15);
}
static void young(void) {
    int same = 1, next = 1, end = 1;
    for (int round = 0; round < 10; round++) {
        memset(sh, 0, sizeof *sh);
        int pid = start_stopped(c_young, PTRACE_O_TRACECLONE), s;
        unsigned long kid = 0;
        pt(PTRACE_CONT, pid, 0, 0);
        await(pid);
        pt(PTRACE_GETEVENTMSG, pid, 0, (long)&kid);
        s = await((int)kid);
        struct user_regs_struct first = regs((int)kid);
        pt(PTRACE_CONT, pid, 0, 0);
        syscall(SYS_tgkill, pid, (int)kid, SIGUSR1);
        for (int i = 0; i < 3; i++) {          // these reach the process, and it looks who they are for
            syscall(SYS_tgkill, pid, pid, SIGURG);
            s = await(pid);
            if (WIFSTOPPED(s)) pt(PTRACE_CONT, pid, 0, WSTOPSIG(s));
        }
        struct user_regs_struct now = regs((int)kid);
        same &= !memcmp(&first, &now, sizeof now);
        pt(PTRACE_CONT, (int)kid, 0, 0);
        s = await((int)kid);
        now = regs((int)kid);
        next &= WIFSTOPPED(s) && WSTOPSIG(s) == SIGUSR1 && now.pc == first.pc;
        sh->stop = 1;
        pt(PTRACE_CONT, (int)kid, 0, SIGUSR1);
        await((int)kid);
        s = await(pid);
        end &= WIFEXITED(s) && WEXITSTATUS(s) == 14;
        if (!same || !next || !end) { SAY("round %d: pc %lx, then %lx, %s\n", round, first.pc, now.pc, say(s)); finish(pid); break; }
    }
    ok("signals while a new thread hasn't begun: it stands still", same);
    ok(" the signal is its next stop, at the same place", next);
    ok(" and its handler runs", end);
}

// A program that somebody kills can't say so itself. Its tracer sleeps until SIGCHLD comes.
static _Atomic int ends;
static void on_end(int sig) { (void)sig; ends++; }
static void killed(void) {
    signal(SIGCHLD, on_end);
    for (int by_us = 0; by_us < 2; by_us++) {
        memset(sh, 0, sizeof *sh);
        fflush(stdout);
        int up = fork();
        if (!up) {                             // not our child, so that only the tracer's side says something
            int kid = fork();
            if (!kid) { sh->tid = getpid(); c_pause(); }
            up_to(&sh->go, 1);
            if (!by_us) kill(kid, SIGKILL);
            waitpid(kid, NULL, 0);
            up_to(&sh->stop, 1);
            _exit(0);
        }
        up_to(&sh->a, 1);
        int pid = sh->tid, s = 0;
        pt(PTRACE_SEIZE, pid, 0, 0); pt(PTRACE_INTERRUPT, pid, 0, 0); await(pid); pt(PTRACE_CONT, pid, 0, 0);
        ends = 0;
        sh->go = 1;
        if (by_us) kill(pid, SIGKILL);
        for (int i = 0; i < 1000 && !ends; i++) nap(1);
        int r = waitpid(pid, &s, __WALL | WNOHANG);
        SAY("killed by %s: SIGCHLD %d, %s\n", by_us ? "its tracer" : "another", ends > 0, r == pid ? say(s) : "not told");
        sh->stop = 1;
        while (waitpid(up, NULL, 0) != up) {}
    }
    signal(SIGCHLD, SIG_DFL);
}

// A wait with a time limit ends in time, however often it is stopped meanwhile
static void c_timed(int *ms) {
    struct timespec t = {0, 300000000}, a, b;
    int ep = epoll_create1(0), word = 0;
    struct epoll_event e;
    for (int i = 0; i < 5; i++) {
        up_to(&sh->go, i + 1);
        clock_gettime(CLOCK_MONOTONIC, &a);
        errno = 0;
        #define PAST() (clock_gettime(CLOCK_MONOTONIC, &b), (int)((b.tv_sec - a.tv_sec) * 1000 + (b.tv_nsec - a.tv_nsec) / 1000000))
        if (i == 0) nanosleep(&t, NULL);
        else if (i == 1) syscall(SYS_futex, &word, FUTEX_WAIT_PRIVATE, 0, &t, NULL, 0);
        else if (i == 2) ppoll(NULL, 0, &t, NULL);
        else if (i == 3) { struct timeval v = {0, 300000}; select(0, NULL, NULL, NULL, &v); }
        else for (int left; (left = 300 - PAST()) > 0 && epoll_wait(ep, &e, 1, left) < 0;) {}  // Linux ends this one with EINTR
        ms[i] = PAST();
        sh->a = i + 1;
    }
    _exit(0);
}
static void timed(void) {
    static const char *const what[] = {"nanosleep", "futex", "ppoll", "select", "epoll"};
    memset(sh, 0, sizeof *sh);
    int *ms = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0), s = 0, stops = 0;
    fflush(stdout);
    int pid = fork();
    if (!pid) c_timed(ms);
    pt(PTRACE_SEIZE, pid, 0, 0);
    for (int i = 0; i < 5; i++) {
        sh->go = i + 1;
        for (int k = 0; k < 90 && sh->a <= i; k++) {  // at most about a second
            pt(PTRACE_INTERRUPT, pid, 0, 0);
            s = await(pid);
            stops++;
            pt(PTRACE_CONT, pid, 0, 0);
            nap(10);
        }
        up_to(&sh->a, i + 1);
    }
    await(pid);
    for (int i = 0; i < 5; i++) SAY("%s: %s\n", what[i], ms[i] < 299 ? "too early" : ms[i] < 900 ? "in time" : "too late");
    SAY("stopped often: %d\n", stops > 20);
    munmap(ms, 4096);
}

// ---- 9: other ways to its memory
static void memory(void) {
    int pid = start_stopped(c_word, 0);
    long v = 0;
    struct iovec to = {&v, 8}, from = {(void *)&word, 8};
    long n = process_vm_readv(pid, &to, 1, &from, 1, 0);
    SAY("process_vm_readv: %ld %lx\n", n, v);
    char path[64]; sprintf(path, "/proc/%d/mem", pid);
    int fd = open(path, O_RDWR);
    v = 0; n = pread(fd, &v, 8, (long)&word); SAY("/proc/PID/mem: %ld %lx\n", n, v);
    v = 0x5678; n = pwrite(fd, &v, 8, (long)&word); SAY("write to it: %ld, now %lx\n", n, pt(PTRACE_PEEKDATA, pid, (long)&word, 0));
    n = pread(fd, &v, 8, 8); SAY("where nothing is: %ld %s\n", n, strerror(errno));
    close(fd);
    sprintf(path, "/proc/%d/maps", pid);
    char line[512]; int found = 0;
    FILE *f = fopen(path, "r");
    while (f && fgets(line, sizeof line, f)) {
        unsigned long a, b; char perm[8] = "";
        if (sscanf(line, "%lx-%lx %7s", &a, &b, perm) == 3 && (unsigned long)walk >= a && (unsigned long)walk < b) found = perm[0] == 'r' && perm[2] == 'x' && strstr(line, self);
    }
    if (f) fclose(f);
    ok("/proc/PID/maps shows its code", found);
    sprintf(path, "/proc/%d/auxv", pid);
    unsigned long aux[2] = {0}; fd = open(path, O_RDONLY); int entry = 0;
    while (read(fd, aux, 16) == 16 && aux[0]) entry |= aux[0] == AT_PHDR && aux[1];
    close(fd); ok("/proc/PID/auxv shows where the program is", entry);
    pt(PTRACE_CONT, pid, 0, 0);
    SAY("then: %s\n", say(await(pid)));
}

// ---- 10: the tracer dies
static void orphans(void) {
    for (int kill_ = 0; kill_ < 2; kill_++) {
        memset(sh, 0, sizeof *sh);
        int pid = start(c_busy, 0);
        up_to(&sh->a, 1);
        fflush(stdout);
        int tracer = fork();
        if (!tracer) { long r = pt(PTRACE_SEIZE, pid, 0, kill_ ? PTRACE_O_EXITKILL : 0); pt(PTRACE_INTERRUPT, pid, 0, 0); int s = await(pid); sh->b = !r && s >> 16 == PTRACE_EVENT_STOP; _exit(0); }
        waitpid(tracer, NULL, 0);
        SAY("another process stops it: %d", sh->b);
        nap(400);
        long n = sh->n; nap(20);
        SAY(", and dies%s: runs on: %d", kill_ ? " with it" : "", n != sh->n);
        sh->stop = 1; SAY(", %s\n", say(await(pid)));
    }
}

static void too_long(int s) { (void)s; const char m[] = "TOO LONG\n"; write(1, m, sizeof m - 1); _exit(99); }
int main(int argc, char **argv) {
    if (argc > 1 && !strcmp(argv[1], "end")) return 21;
    struct sigaction sa = {.sa_handler = too_long}; sigaction(SIGALRM, &sa, NULL);
    readlink("/proc/self/exe", self, sizeof self - 1);
    sh = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    static const struct { const char *name; void (*run)(void); } parts[] = {{"look", look}, {"attach", attach}, {"breakpoints", breakpoints}, {"steps", steps},
        {"call", call}, {"signals", signals}, {"calls", calls}, {"events", events}, {"many", many}, {"young", young}, {"killed", killed}, {"timed", timed}, {"memory", memory}, {"orphans", orphans}};
    for (int i = 0; i < (int)(sizeof parts / sizeof *parts); i++) if (argc < 2 || !strcmp(argv[1], parts[i].name)) { SAY("-- %s\n", parts[i].name); parts[i].run(); }
    return 0;
}
