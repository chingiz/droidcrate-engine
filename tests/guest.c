// An Android program that exercises what the engine has to get right. Built with the NDK for
// development only. The output must match tests/expected/guest.txt, which is what a real Linux kernel said.
#define _GNU_SOURCE
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <setjmp.h>
#include <signal.h>
#include <spawn.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <poll.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <sys/timerfd.h>
#include <sys/uio.h>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>

extern char **environ;
static void ok(const char *what, int good) { printf("%-52s %s\n", what, good ? "ok" : "FAILED"); fflush(stdout); }

// ---- threads
static __thread int tls = 7;
static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cv = PTHREAD_COND_INITIALIZER;
static int counter, turn;
static void *count(void *a) { tls = (int)(long)a; for (int i = 0; i < 20000; i++) { pthread_mutex_lock(&mu); counter++; pthread_mutex_unlock(&mu); } return (void *)(long)tls; }
static void *pong(void *a) { for (int i = 0; i < 2000; i++) { pthread_mutex_lock(&mu); while (turn != 1) pthread_cond_wait(&cv, &mu); turn = 0; pthread_cond_broadcast(&cv); pthread_mutex_unlock(&mu); } return a; }
static void *deep(void *a) { volatile char big[600 << 10]; memset((void *)big, 1, sizeof big); return big[sizeof big - 1] ? a : NULL; }

static void threads(void) {
    pthread_t t[16];
    int good = 1;
    for (long i = 0; i < 16; i++) good &= !pthread_create(&t[i], NULL, count, (void *)(i + 100));
    for (long i = 0; i < 16; i++) { void *r; pthread_join(t[i], &r); good &= (long)r == i + 100; }
    ok("16 threads, a mutex and thread-local data", good && counter == 320000 && tls == 7);
    pthread_create(&t[0], NULL, pong, NULL);
    for (int i = 0; i < 2000; i++) { pthread_mutex_lock(&mu); turn = 1; pthread_cond_broadcast(&cv); while (turn != 0) pthread_cond_wait(&cv, &mu); pthread_mutex_unlock(&mu); }
    pthread_join(t[0], NULL);
    ok("2000 condition variable handovers", turn == 0);
    struct timespec at, now;
    clock_gettime(CLOCK_REALTIME, &at);
    at.tv_nsec += 50000000; if (at.tv_nsec >= 1000000000) { at.tv_sec++; at.tv_nsec -= 1000000000; }
    pthread_mutex_lock(&mu);
    int r = pthread_cond_timedwait(&cv, &mu, &at);
    pthread_mutex_unlock(&mu);
    clock_gettime(CLOCK_REALTIME, &now);
    ok("a timed wait gives up on time", r == ETIMEDOUT && (now.tv_sec > at.tv_sec || now.tv_nsec >= at.tv_nsec));
    good = 1;
    for (int i = 0; i < 300; i++) { good &= !pthread_create(&t[0], NULL, count, (void *)1l) && !pthread_detach(t[0]); if (i % 20 == 19) usleep(20000); }
    void *p = NULL;
    pthread_create(&t[0], NULL, deep, &good); pthread_join(t[0], &p);
    ok("300 detached threads, then a deep stack", good && p == &good);
}

// ---- signals
static volatile sig_atomic_t hits, last;
static volatile uint64_t fault_at;
static sigjmp_buf jump;
static void hit(int s) { hits++; last = s; }
static void on_info(int s, siginfo_t *i, void *u) { hits++; last = i->si_pid == getpid() && ((ucontext_t *)u)->uc_mcontext.pc ? s : -1; }
static void on_sent(int s, siginfo_t *i, void *u) { last = s; }
static void on_fault(int s, siginfo_t *i, void *u) { last = s; fault_at = (uint64_t)i->si_addr; siglongjmp(jump, 1); }
static void on_skip(int s, siginfo_t *i, void *u) { hits++; ((ucontext_t *)u)->uc_mcontext.pc += 4; ((ucontext_t *)u)->uc_mcontext.regs[0] = 1234; }
static void alarm_us(int us) { struct itimerval v = {{0, 0}, {0, us}}; setitimer(ITIMER_REAL, &v, NULL); }
static volatile int spinning;
static uint64_t mix(uint64_t n) {  // many live registers, so a bad restore shows
    uint64_t a = 1, b = 2, c = 3, d = 4, e = 5, f = 6, g = 7, h = 8; double x = 1.5, y = 2.5, z = 3.5;
    for (uint64_t i = 0; i < n; i++) { a += b ^ i; b = b * 3 + c; c ^= d >> 3; d += e * 5; e = (e << 7) | (e >> 57); f += a & g; g ^= h + i; h += f; x = x * 1.0000001 + y; y = y * 0.9999999 + z; z = z + 1e-9; }
    return a ^ b ^ c ^ d ^ e ^ f ^ g ^ h ^ (uint64_t)(x * 1000) ^ (uint64_t)(y * 1000) ^ (uint64_t)(z * 1000);
}
static int poke_with = SIGUSR1;
static void *poke(void *main) { while (spinning) { pthread_kill(*(pthread_t *)main, poke_with); usleep(50); } return NULL; }

// A page that opens when somebody writes to it: does the handler get to know the right place, whatever else arrives?
static char *closed;
static volatile uint64_t expected;
static volatile int wrong;
static void on_closed(int sig, siginfo_t *i, void *u) {
    if ((uint64_t)i->si_addr != expected) wrong++;
    mprotect(closed, 65536, PROT_READ | PROT_WRITE);
}

static void signals(void) {
    struct sigaction s = {.sa_handler = hit}, i = {.sa_sigaction = on_info, .sa_flags = SA_SIGINFO}, old;
    sigaction(SIGUSR1, &s, &old);
    ok("the default action is reported", old.sa_handler == SIG_DFL);
    raise(SIGUSR1);
    ok("raise runs a handler", hits == 1 && last == SIGUSR1);
    sigaction(SIGUSR2, &i, NULL);
    kill(getpid(), SIGUSR2);
    ok("a handler sees who sent it", hits == 2 && last == SIGUSR2);
    sigset_t m, o;
    sigemptyset(&m); sigaddset(&m, SIGUSR1);
    sigprocmask(SIG_BLOCK, &m, &o);
    raise(SIGUSR1);
    int held = hits;
    sigprocmask(SIG_SETMASK, &o, NULL);
    ok("a blocked signal waits", held == 2 && hits == 3);
    sigaction(SIGRTMIN + 3, &i, NULL);
    pthread_kill(pthread_self(), SIGRTMIN + 3);
    ok("real-time signals", hits == 4);

    uint64_t want = mix(3000000), got = 0;
    int bad = 0;
    pthread_t me = pthread_self(), t;
    spinning = 1; hits = 0;
    pthread_create(&t, NULL, poke, &me);
    for (int k = 0; k < 30; k++) { got = mix(3000000); bad += got != want; getppid(); }
    spinning = 0;
    pthread_join(t, NULL);
    ok("registers survive a storm of signals", !bad && hits > 100);

    struct sigaction f = {.sa_sigaction = on_fault, .sa_flags = SA_SIGINFO};
    sigaction(SIGSEGV, &f, NULL);
    if (!sigsetjmp(jump, 1)) *(volatile int *)0x10 = 1;
    ok("a null pointer write is SIGSEGV at that address", last == SIGSEGV && fault_at == 0x10);
    char *ro = mmap(NULL, 65536, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    last = 0;
    if (!sigsetjmp(jump, 1)) ro[5] = 1;
    ok("a write to read-only memory is SIGSEGV", last == SIGSEGV && fault_at == (uint64_t)ro + 5);
    f.sa_sigaction = on_closed;
    sigaction(SIGSEGV, &f, NULL);
    closed = ro;
    sigaction(SIGHUP, &s, NULL);
    poke_with = SIGHUP;                    // macOS gives this one before that of a fault, if both are there
    spinning = 1; hits = 0;
    pthread_t more[2];
    for (int k = 0; k < 2; k++) pthread_create(&more[k], NULL, poke, &me);
    for (int k = 0; k < 20000; k++) {
        mprotect(ro, 65536, PROT_READ);
        expected = (uint64_t)ro + (uint64_t)k * 13 % 65536;
        *(volatile char *)expected = 1;
    }
    spinning = 0;
    for (int k = 0; k < 2; k++) pthread_join(more[k], NULL);
    ok("the place of a fault survives it, too", !wrong && hits > 100);
    f.sa_sigaction = on_skip;
    sigaction(SIGSEGV, &f, NULL);
    register uint64_t x0 __asm__("x0") = 0;
    __asm__ volatile("ldr x0, [x0]" : "+r"(x0));
    ok("a handler can change registers and continue", x0 == 1234);
    int in[2], status = 0;
    pipe(in);
    f.sa_sigaction = on_sent; f.sa_flags = SA_SIGINFO;
    sigaction(SIGSEGV, &f, NULL);
    last = 0;
    pid_t child = fork();
    if (!child) { usleep(100000); kill(getppid(), SIGSEGV); _exit(0); }
    ok("a SIGSEGV that somebody sends interrupts a call", read(in[0], &status, 1) == -1 && errno == EINTR && last == SIGSEGV);
    waitpid(child, NULL, 0);
    signal(SIGSEGV, SIG_DFL);
    child = fork();
    if (!child) { read(in[0], &status, 1); _exit(0); }
    usleep(100000); kill(child, SIGSEGV); waitpid(child, &status, 0);
    ok("and ends a program that doesn't expect it", WIFSIGNALED(status) && WTERMSIG(status) == SIGSEGV);
    errno = 0;
    ok("a bad pointer to a system call is EFAULT", syscall(SYS_uname, 8) == -1 && errno == EFAULT);
    int p[2];
    pipe(p);
    s.sa_flags = 0; sigaction(SIGALRM, &s, NULL);
    char c;
    alarm_us(30000);
    ok("a signal interrupts a read", read(p[0], &c, 1) == -1 && errno == EINTR);
    s.sa_flags = SA_RESTART; sigaction(SIGALRM, &s, NULL);
    if (!fork()) { usleep(100000); write(p[1], "x", 1); _exit(0); }
    alarm_us(30000);
    ok("... unless it asked to restart", read(p[0], &c, 1) == 1 && c == 'x' && last == SIGALRM);
    wait(NULL);
}

// ---- processes
static int run(char *const argv[]) { pid_t p; int st = -1; if (posix_spawn(&p, argv[0], NULL, NULL, argv, environ)) return -1; waitpid(p, &st, 0); return st; }
static void processes(const char *self) {
    int st;
    static _Atomic int *shared;
    shared = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    int private = 1;
    pid_t p = fork();
    if (!p) { private = 2; *shared = 5; _exit(private == 2 ? 42 : 1); }
    waitpid(p, &st, 0);
    ok("fork: private and shared memory, exit code", WIFEXITED(st) && WEXITSTATUS(st) == 42 && private == 1 && *shared == 5);
    p = fork();
    if (!p) { signal(SIGTERM, SIG_DFL); for (;;) pause(); }
    usleep(20000); kill(p, SIGTERM); waitpid(p, &st, 0);
    ok("a killed child reports the signal", WIFSIGNALED(st) && WTERMSIG(st) == SIGTERM);
    p = fork();
    if (!p) { pthread_t t[4]; counter = 0; for (long i = 0; i < 4; i++) pthread_create(&t[i], NULL, count, (void *)i); for (int i = 0; i < 4; i++) pthread_join(t[i], NULL); _exit(counter == 80000 ? 0 : 1); }
    waitpid(p, &st, 0);
    ok("threads in a forked child", st == 0);
    pthread_mutexattr_t a;
    pthread_mutexattr_init(&a); pthread_mutexattr_setpshared(&a, PTHREAD_PROCESS_SHARED);
    struct { pthread_mutex_t m; int n; } *s = mmap(NULL, sizeof *s, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    pthread_mutex_init(&s->m, &a);
    for (int i = 0; i < 4; i++) if (!fork()) { for (int k = 0; k < 10000; k++) { pthread_mutex_lock(&s->m); s->n++; pthread_mutex_unlock(&s->m); } _exit(0); }
    for (int i = 0; i < 4; i++) wait(NULL);
    ok("a mutex shared by 4 processes", s->n == 40000);
    char *again[] = {(char *)self, "child", "a b", "", NULL};
    st = run(again);
    ok("exec keeps arguments and environment", WIFEXITED(st) && WEXITSTATUS(st) == 9);
}

// ---- memory and files
static void memory(void) {
    char *m = mmap(NULL, 1 << 20, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    memset(m, 1, 1 << 20);
    madvise(m, 1 << 20, MADV_DONTNEED);
    int zero = 1;
    for (int i = 0; i < 1 << 20; i++) zero &= !m[i];
    ok("dropped memory reads as zero", zero);
    memset(m, 2, 1 << 20);
    munmap(m + 4096, 4096);
    ok("a 4 KB hole leaves its neighbours alone", m[0] == 2 && m[4095] == 2 && m[8192] == 2);
    char *h = mmap(m + 4096, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    ok("... and can be filled again, with zeroes", h == m + 4096 && h[0] == 0 && h[4095] == 0 && m[4095] == 2 && m[8192] == 2);
    int fd = open("/system/bin/toybox", O_RDONLY);
    char buf[100];
    pread(fd, buf, 100, 4096 * 3 + 50);
    char *f = mmap(NULL, 5000, PROT_READ, MAP_PRIVATE, fd, 4096 * 3);
    ok("a file mapped from a 4 KB offset", f != MAP_FAILED && !memcmp(f + 50, buf, 100) && !munmap(f, 5000));
    char *r = mmap(NULL, 8192, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    memset(r, 3, 8192);
    r = mremap(r, 8192, 1 << 20, MREMAP_MAYMOVE);
    ok("growing a mapping keeps its content", r != MAP_FAILED && r[8191] == 3 && r[8192] == 0);
    // Like SQLite: a file that is mapped, gets longer, and is mapped again
    int g = memfd_create("growing", 0), right = 1;
    ftruncate(g, 4096);
    char *w = mmap(NULL, 4096, PROT_READ, MAP_SHARED, g, 0);
    for (int size = 8192; size <= 1 << 16; size += 8192) {
        for (int i = size / 2; i < size; i += 1024) { char c[1024]; memset(c, i / 1024 + 1, 1024); pwrite(g, c, 1024, i); }
        w = mremap(w, (size_t)(size == 8192 ? 4096 : size - 8192), (size_t)size, MREMAP_MAYMOVE);
        for (int i = size / 2; w != MAP_FAILED && i < size; i += 1024) right &= w[i] == i / 1024 + 1 && w[i + 1023] == i / 1024 + 1;
    }
    ok("growing a file's mapping shows the file", w != MAP_FAILED && right);
    close(g);
    ok("... and can be freed", !munmap(w, 1 << 16));
    void *many[3000];
    int good = 1;
    for (int i = 0; i < 3000; i++) { size_t n = (size_t)(i * 37 % 9000 + 1); many[i] = malloc(n); memset(many[i], i, n); }
    for (int i = 0; i < 3000; i++) { good &= *(unsigned char *)many[i] == (unsigned char)i; free(many[i]); }
    ok("malloc and free", good);
}

static void files(const char *dir) {
    char p[300], q[300], b[64] = {0}, link[300];
    snprintf(p, 300, "%s/dce-test", dir); snprintf(q, 300, "%s/dce-link", dir);
    unlink(p); unlink(q);
    int fd = open(p, O_CREAT | O_RDWR | O_EXCL | O_CLOEXEC, 0640);
    write(fd, "hello world", 11); lseek(fd, 6, SEEK_SET); read(fd, b, 5);
    struct stat s;
    fstat(fd, &s);
    ok("create, write, seek, read, stat", !strcmp(b, "world") && s.st_size == 11 && (s.st_mode & 0777) == 0640 && S_ISREG(s.st_mode) && s.st_uid == getuid());
    ok("creating it again fails", open(p, O_CREAT | O_EXCL | O_WRONLY, 0600) == -1 && errno == EEXIST);
    symlink(p, q);
    long n = readlink(q, link, 299);
    ok("symbolic links", n == (long)strlen(p) && !strncmp(link, p, n) && !lstat(q, &s) && S_ISLNK(s.st_mode) && !stat(q, &s) && S_ISREG(s.st_mode));
    snprintf(b, 64, "/proc/self/fd/%d", fd);
    n = readlink(b, link, 299); link[n > 0 ? n : 0] = 0;
    ok("/proc/self/fd names the file", !strcmp(link, p));
    ok("flags read back", (fcntl(fd, F_GETFL) & O_ACCMODE) == O_RDWR && fcntl(fd, F_GETFD) == FD_CLOEXEC);
    rename(p, q);
    ok("rename replaces, unlink removes", access(p, F_OK) == -1 && errno == ENOENT && !unlink(q) && access(q, F_OK) == -1);
    chdir("/system/bin");
    char cwd[300];
    ok("the working directory", getcwd(cwd, 300) && !strcmp(cwd, "/system/bin") && !access("toybox", X_OK) && !chdir("../..") && getcwd(cwd, 300) && !strcmp(cwd, "/"));
    DIR *d = opendir("/system/bin");
    int count = 0, dots = 0;
    for (struct dirent *e; (e = readdir(d));) { count++; dots += e->d_name[0] == '.' && e->d_type == DT_DIR; }
    rewinddir(d);
    int again = 0;
    while (readdir(d)) again++;
    ok("reading a directory twice", count > 300 && dots == 2 && again == count);
}

// ---- what Android's runtime needs on top
static void *late_kill(void *a) { usleep(20000); pthread_kill(*(pthread_t *)a, SIGQUIT); return NULL; }
static void *barriers(void *a) { while (!atomic_load((atomic_int *)a)) syscall(__NR_membarrier, 8, 0); return NULL; }

static void runtime(const char *dir) {
    sigset_t s, old;
    siginfo_t info;
    struct timespec soon = {0, 20000000};
    sigemptyset(&s);
    sigaddset(&s, SIGQUIT);
    sigaddset(&s, SIGCHLD);
    signal(SIGQUIT, SIG_IGN);
    pthread_sigmask(SIG_BLOCK, &s, &old);
    raise(SIGQUIT);
    ok("wait for a signal that was ignored but blocked", sigtimedwait(&s, &info, &soon) == SIGQUIT && info.si_signo == SIGQUIT);
    ok("waiting for a signal times out", sigtimedwait(&s, NULL, &soon) == -1 && errno == EAGAIN);
    pthread_t me = pthread_self(), k;
    pthread_create(&k, NULL, late_kill, &me);
    int got = 0;
    ok("another thread sends the signal", !sigwait(&s, &got) && got == SIGQUIT);
    pthread_join(k, NULL);
    pid_t pid = fork();
    if (!pid) _exit(5);
    int st = 0;
    ok("wait for a child's signal", !sigwait(&s, &got) && got == SIGCHLD && waitpid(pid, &st, 0) == pid && WEXITSTATUS(st) == 5);
    raise(SIGQUIT);
    pthread_sigmask(SIG_SETMASK, &old, NULL);
    ok("an ignored signal does nothing once unblocked", 1);
    signal(SIGQUIT, SIG_DFL);

    // SIGCHLD does nothing by default, so it must not cut a sleep short, even after it was blocked.
    struct timespec t0, t1, nap = {0, 60000000};
    if (!(pid = fork())) { usleep(20000); _exit(0); }
    clock_gettime(CLOCK_MONOTONIC, &t0);
    int slept = nanosleep(&nap, NULL);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    ok("a finished child doesn't cut a sleep short", !slept && (t1.tv_sec - t0.tv_sec) * 1000000000 + t1.tv_nsec - t0.tv_nsec >= 60000000 && waitpid(pid, NULL, 0) == pid);

    // A compiler's memory: one view to write, one to run, made the way ART makes them
    size_t n = 1 << 20;
    int fd = (int)syscall(__NR_memfd_create, "code", 0);
    ok("memory file", fd >= 0 && !ftruncate(fd, (off_t)n * 2) && !fcntl(fd, F_GETFD));
    uint32_t *w = mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_SHARED, fd, (off_t)n);
    char *data = mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0), *all = mmap(NULL, 2 * n, PROT_READ, MAP_SHARED, fd, 0);
    data[5] = 55;
    w[1] = 0xd65f03c0;  // ret
    uint32_t *x = mmap(all + n, n, PROT_READ | PROT_EXEC, MAP_SHARED | MAP_FIXED, fd, (off_t)n);
    int good = x == (uint32_t *)(all + n) && all[5] == 55;
    for (int i = 0; i < 1000 && good; i++) {
        w[0] = 0x52800000 | (uint32_t)i << 5;  // mov w0, #i
        __builtin___clear_cache((char *)w, (char *)(w + 2));
        __builtin___clear_cache((char *)x, (char *)(x + 2));
        good = ((int (*)(void))x)() == i;
    }
    ok("run code written through another view", good);
    if (!(pid = fork())) { w[0] = 0x52800000 | 77 << 5; _exit(0); }
    waitpid(pid, &st, 0);
    struct rlimit *here = mmap(NULL, 16384, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    mprotect((char *)here + 4096, 4096, PROT_READ);
    ok("a call doesn't write to 4 KB that are protected", !getrlimit(RLIMIT_NPROC, here) && getrlimit(RLIMIT_NPROC, (struct rlimit *)((char *)here + 4096)) == -1
       && errno == EFAULT && !getrlimit(RLIMIT_NPROC, (struct rlimit *)((char *)here + 8192)));
    int report = open("/data/local/tmp/report.tmp", O_RDWR | O_CREAT | O_TRUNC, 0600);
    char name[40], back[8] = "";
    snprintf(name, sizeof name, "/proc/self/fd/%d", report);
    unlink("/data/local/tmp/report");
    ok("an open file gets another name", write(report, "text", 4) == 4 && !linkat(AT_FDCWD, name, AT_FDCWD, "/data/local/tmp/report", AT_SYMLINK_FOLLOW)
       && !unlink("/data/local/tmp/report.tmp") && read(open("/data/local/tmp/report", O_RDONLY), back, 8) == 4 && !strcmp(back, "text") && !unlink("/data/local/tmp/report"));
    ok("a child process shares that memory", x[0] == (0x52800000 | 77 << 5));
    fd = (int)syscall(__NR_memfd_create, "old", 2);
    ok("a memory file answers the questions for ashmem", !ftruncate(fd, 5000) && ioctl(fd, 0x7704, 0) == 5000 && ioctl(fd, 0x7706, 0) == 7 && ioctl(fd, 0x40087703, 9) < 0
       && !ioctl(fd, 0x40087705, 1) && ioctl(fd, 0x7706, 0) == 5 && mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0) == MAP_FAILED && ioctl(1, 0x7704, 0) < 0);

    int commands = (int)syscall(__NR_membarrier, 0, 0);
    atomic_int stop = 0;
    ok("memory barriers are there", commands >= 0 && commands & 8 && !syscall(__NR_membarrier, 16, 0));
    pthread_create(&k, NULL, barriers, &stop);
    counter = turn = 0;
    threads();
    atomic_store(&stop, 1);
    pthread_join(k, NULL);
    char copy[8] = "";
    struct iovec to = {copy, 5}, from = {"abcdef", 5}, bad = {(void *)16, 5};
    ok("read memory by address", process_vm_readv(getpid(), &to, 1, &from, 1, 0) == 5 && !strcmp(copy, "abcde"));
    ok("bad addresses are refused", process_vm_readv(getpid(), &to, 1, &bad, 1, 0) == -1 && errno == EFAULT);
    char p[300];
    snprintf(p, sizeof p, "%s/dce-dir", dir);
    mkdir(p, 0755);
    ok("unlink refuses a folder", unlink(p) == -1 && errno == EISDIR && !rmdir(p));
    struct stat self;
    ok("/proc/self is a link", !lstat("/proc/self", &self) && S_ISLNK(self.st_mode));
    pthread_attr_t at;
    void *base;
    size_t size;
    pthread_getattr_np(pthread_self(), &at);
    ok("the first thread's stack", !pthread_attr_getstack(&at, &base, &size) && (char *)&at > (char *)base && (char *)&at < (char *)base + size && size >= 8000 << 10);
}

// ---- waiting for events
static int64_t ms(void) { struct timespec s; clock_gettime(CLOCK_MONOTONIC, &s); return s.tv_sec * 1000 + s.tv_nsec / 1000000; }
static int ready(int fd) { struct pollfd p = {fd, POLLIN | POLLOUT, 0}; poll(&p, 1, 0); return p.revents; }
static void *late_event(void *a) { usleep(20000); eventfd_write(*(int *)a, 5); return NULL; }
static int waited(int ep, struct epoll_event *e, int timeout) { memset(e, 0, sizeof *e); return epoll_wait(ep, e, 1, timeout); }
static int ctl(int ep, int op, int fd, uint32_t events, uint64_t data) { struct epoll_event e = {events, {.u64 = data}}; return epoll_ctl(ep, op, fd, &e) ? errno : 0; }

static void events(const char *dir) {
    uint64_t v = 0;
    int e = eventfd(3, EFD_NONBLOCK | EFD_CLOEXEC), st;
    ok("an event counter starts with its value", read(e, &v, 8) == 8 && v == 3);
    ok("an empty one has nothing to read", read(e, &v, 8) == -1 && errno == EAGAIN && ready(e) == POLLOUT);
    eventfd_write(e, 2); eventfd_write(e, 40);
    ok("it adds up", ready(e) == (POLLIN | POLLOUT) && read(e, &v, 8) == 8 && v == 42 && ready(e) == POLLOUT);
    v = ~0ull;
    ok("bad sizes and values", write(e, &v, 8) == -1 && errno == EINVAL && read(e, &v, 4) == -1 && errno == EINVAL && write(e, &v, 4) == -1 && errno == EINVAL);
    int good = 1;
    for (int i = 0; i < 30000; i++) good &= !eventfd_write(e, 3);
    uint64_t sum = 0;
    while (read(e, &v, 8) == 8) sum += v;
    ok("30,000 writes before anyone reads", good && sum == 90000);
    if (!fork()) { eventfd_write(e, 9); _exit(0); }
    wait(&st);
    ok("a forked child has the same counter", read(e, &v, 8) == 8 && v == 9);
    int d = dup(e);
    eventfd_write(d, 1);
    close(d);
    ok("so has a copy", read(e, &v, 8) == 8 && v == 1);
    int b = eventfd(0, 0);
    pthread_t t;
    pthread_create(&t, NULL, late_event, &b);
    ok("reading waits for a write", read(b, &v, 8) == 8 && v == 5);
    pthread_join(t, NULL);
    ok("and its flags are right", fcntl(b, F_GETFL) == O_RDWR && fcntl(e, F_GETFL) == (O_RDWR | O_NONBLOCK) && fcntl(e, F_GETFD) == FD_CLOEXEC && fcntl(b, F_GETFD) == 0);
    int s = eventfd(2, EFD_SEMAPHORE | EFD_NONBLOCK);
    good = read(s, &v, 8) == 8 && v == 1 && read(s, &v, 8) == 8 && v == 1 && read(s, &v, 8) == -1;
    ok("a semaphore counts down", good);

    int f = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
    struct itimerspec i = {{0, 0}, {0, 30000000}}, o;
    int64_t t0 = ms();
    ok("a timer that hasn't gone off", !timerfd_settime(f, 0, &i, NULL) && read(f, &v, 8) == -1 && errno == EAGAIN && !(ready(f) & POLLIN));
    ok("knows how long is left", !timerfd_gettime(f, &o) && o.it_value.tv_sec == 0 && o.it_value.tv_nsec > 0 && o.it_value.tv_nsec <= 30000000 && !o.it_interval.tv_nsec);
    struct pollfd pf = {f, POLLIN, 0};
    ok("goes off on time", poll(&pf, 1, 1000) == 1 && ms() - t0 >= 29 && ms() - t0 < 60 && read(f, &v, 8) == 8 && v == 1);
    ok("once", poll(&pf, 1, 50) == 0 && !timerfd_gettime(f, &o) && !o.it_value.tv_nsec);
    i = (struct itimerspec){{0, 10000000}, {0, 10000000}};
    timerfd_settime(f, 0, &i, NULL);
    usleep(105000);
    ok("a repeating timer counts", read(f, &v, 8) == 8 && v >= 9 && v <= 13);
    ok("and goes on", poll(&pf, 1, 1000) == 1 && read(f, &v, 8) == 8 && v >= 1);
    ok("until it is stopped", !timerfd_settime(f, 0, &(struct itimerspec){0}, &o) && o.it_interval.tv_nsec == 10000000 && poll(&pf, 1, 40) == 0);
    int g = timerfd_create(CLOCK_REALTIME, 0);
    clock_gettime(CLOCK_REALTIME, &i.it_value);
    i.it_interval = (struct timespec){0, 0};
    i.it_value.tv_nsec += 20000000; if (i.it_value.tv_nsec >= 1000000000) { i.it_value.tv_sec++; i.it_value.tv_nsec -= 1000000000; }
    t0 = ms();
    ok("a time of day, and waiting for it", !timerfd_settime(g, TFD_TIMER_ABSTIME, &i, NULL) && read(g, &v, 8) == 8 && v == 1 && ms() - t0 >= 18 && ms() - t0 < 60);

    int ep = epoll_create1(EPOLL_CLOEXEC), p[2];
    struct epoll_event got;
    pipe(p);
    ok("epoll on a pipe", !ctl(ep, EPOLL_CTL_ADD, p[0], EPOLLIN, 77) && waited(ep, &got, 0) == 0);
    write(p[1], "ab", 2);
    ok("tells every time while there is data", waited(ep, &got, 100) == 1 && got.events == EPOLLIN && got.data.u64 == 77 && waited(ep, &got, 0) == 1);
    ok("or once, if asked", !ctl(ep, EPOLL_CTL_MOD, p[0], EPOLLIN | EPOLLET, 78) && waited(ep, &got, 100) == 1 && got.data.u64 == 78 && waited(ep, &got, 0) == 0);
    write(p[1], "c", 1);
    ok("until there is more", waited(ep, &got, 100) == 1 && waited(ep, &got, 0) == 0);
    ok("one shot", !ctl(ep, EPOLL_CTL_MOD, p[0], EPOLLIN | EPOLLONESHOT, 79) && waited(ep, &got, 100) == 1 && waited(ep, &got, 0) == 0);
    ok("again after a change", !ctl(ep, EPOLL_CTL_MOD, p[0], EPOLLIN, 80) && waited(ep, &got, 100) == 1 && got.data.u64 == 80);
    char buf[8];
    read(p[0], buf, 8);
    ok("quiet when it is empty", waited(ep, &got, 0) == 0);
    ok("room to write", !ctl(ep, EPOLL_CTL_ADD, p[1], EPOLLOUT, 81) && waited(ep, &got, 100) == 1 && got.events == EPOLLOUT && got.data.u64 == 81 && !ctl(ep, EPOLL_CTL_DEL, p[1], 0, 0));
    printf("errors: %d %d %d %d %d", ctl(ep, EPOLL_CTL_ADD, p[0], EPOLLIN, 0), ctl(ep, EPOLL_CTL_DEL, p[1], 0, 0), ctl(ep, EPOLL_CTL_MOD, p[1], EPOLLIN, 0), ctl(ep, EPOLL_CTL_ADD, 999, EPOLLIN, 0), ctl(ep, EPOLL_CTL_ADD, ep, EPOLLIN, 0));
    int file = open(dir, O_RDONLY);
    printf(" %d %d\n", ctl(ep, EPOLL_CTL_ADD, file, EPOLLIN, 0), ctl(p[0], EPOLL_CTL_ADD, p[1], EPOLLIN, 0));
    close(file);
    write(p[1], "z", 1);
    close(p[1]);
    ok("the writer is gone, but not its data", ready(p[0]) == (POLLIN | POLLHUP) && waited(ep, &got, 100) == 1 && got.events == (EPOLLIN | EPOLLHUP) && read(p[0], buf, 8) == 1);
    ok("now everything is read", ready(p[0]) == POLLHUP && waited(ep, &got, 100) == 1 && got.events == EPOLLHUP && read(p[0], buf, 8) == 0);
    close(p[0]);
    ok("a closed file is forgotten", waited(ep, &got, 0) == 0);
    pipe(p);
    ok("its number can be used again", !ctl(ep, EPOLL_CTL_ADD, p[0], EPOLLIN, 82));
    ok("events and timers in it", !ctl(ep, EPOLL_CTL_ADD, e, EPOLLIN | EPOLLOUT, 83) && !ctl(ep, EPOLL_CTL_ADD, f, EPOLLIN, 84) && waited(ep, &got, 0) == 1 && got.events == EPOLLOUT && got.data.u64 == 83);
    eventfd_write(e, 1);
    ok("both kinds of news together", waited(ep, &got, 0) == 1 && got.events == (EPOLLIN | EPOLLOUT));
    ctl(ep, EPOLL_CTL_DEL, e, 0, 0);
    i = (struct itimerspec){{0, 0}, {0, 10000000}};
    timerfd_settime(f, 0, &i, NULL);
    ok("a timer wakes it", waited(ep, &got, 1000) == 1 && got.data.u64 == 84 && read(f, &v, 8) == 8 && waited(ep, &got, 0) == 0);
    int outer = epoll_create1(0);
    ok("an epoll in an epoll", !ctl(outer, EPOLL_CTL_ADD, ep, EPOLLIN, 85) && waited(outer, &got, 0) == 0 && write(p[1], "x", 1) == 1 && waited(outer, &got, 100) == 1 && got.data.u64 == 85);
    read(p[0], buf, 8);
    ok("agrees when it is quiet again", waited(ep, &got, 0) == 0 && waited(outer, &got, 0) == 0);
    pthread_create(&t, NULL, late_event, &e);
    read(e, &v, 8);
    ctl(ep, EPOLL_CTL_ADD, e, EPOLLIN, 86);
    ok("another thread's write wakes it", waited(ep, &got, 5000) == 1 && got.data.u64 == 86);
    pthread_join(t, NULL);
    t0 = ms();
    ctl(ep, EPOLL_CTL_DEL, e, 0, 0);
    ok("it gives up on time", waited(ep, &got, 30) == 0 && ms() - t0 >= 29 && ms() - t0 < 60);
    struct sigaction sa = {.sa_handler = hit, .sa_flags = SA_RESTART};
    sigaction(SIGALRM, &sa, NULL);
    hits = 0;
    alarm_us(20000);
    ok("a signal interrupts it, whatever its flags", waited(ep, &got, 2000) == -1 && errno == EINTR && hits == 1);
    if (!fork()) { struct epoll_event g2; write(p[1], "y", 1); _exit(epoll_wait(ep, &g2, 1, 1000) == 1 && g2.data.u64 == 82 ? 0 : 1); }
    wait(&st);
    ok("it works in a forked child", st == 0);
    int many[200], ms0 = 1;
    for (int k = 0; k < 200; k++) { many[k] = eventfd(k % 3 == 0, EFD_NONBLOCK); ms0 &= !ctl(outer, EPOLL_CTL_ADD, many[k], EPOLLIN, 1000 + (uint64_t)k); }
    struct epoll_event all[256];
    int n = epoll_wait(outer, all, 256, 0);
    ok("200 at once", ms0 && n >= 64 && n <= 68);
    for (int k = 0; k < 200; k++) close(many[k]);
    close(outer); close(ep); close(e); close(b); close(s); close(f); close(g); close(p[0]); close(p[1]);
}

// ---- users
// One thread opens what another is just making. It belongs to them from the first moment.
static char race_dir[200];
static atomic_int race_at, race_seen, race_refused;
static void *race_open(void *folders) {
    char path[300];
    for (int i = 0; i < 400; i++) {
        snprintf(path, sizeof path, folders ? "%s/d%d/x" : "%s/f%d", race_dir, i);
        atomic_store(&race_seen, i);
        int fd;
        while ((fd = open(path, folders ? O_RDWR | O_CREAT : O_RDWR, 0600)) < 0) if (errno != ENOENT) { atomic_fetch_add(&race_refused, 1); break; }
        if (fd >= 0) close(fd);
    }
    return NULL;
}
static int race(int folders) {
    char path[300];
    pthread_t t;
    atomic_store(&race_seen, -1);
    atomic_store(&race_refused, 0);
    pthread_create(&t, NULL, race_open, folders ? &t : NULL);
    for (int i = 0; i < 400; i++) {
        while (atomic_load(&race_seen) < i) {}
        snprintf(path, sizeof path, folders ? "%s/d%d" : "%s/f%d", race_dir, i);
        if (folders) mkdir(path, 0700); else close(open(path, O_RDWR | O_CREAT, 0600));
    }
    pthread_join(t, NULL);
    for (int i = 0; i < 400; i++) {
        snprintf(path, sizeof path, folders ? "%s/d%d/x" : "%s/f%d", race_dir, i);
        unlink(path);
        if (folders) { *strrchr(path, '/') = 0; rmdir(path); }
    }
    return atomic_load(&race_refused);
}
static void users(const char *dir) {
    snprintf(race_dir, sizeof race_dir, "%s/dce-race", dir);
    mkdir(race_dir, 0700);
    chown(race_dir, 1000, 2000);
    int st;
    uid_t r, e, s;
    fflush(stdout);
    if (!fork()) {
        gid_t g[3] = {3003, 1005, 9}, h[8];
        ok("root can choose its groups", !setgroups(3, g) && getgroups(8, h) == 3 && h[1] == 1005);
        ok("and become someone else", !setresgid(2000, 2000, 2000) && !setresuid(1000, 2000, 1000) && getuid() == 1000 && geteuid() == 2000 && getgid() == 2000);
        ok("who can switch between their own", !setresuid(-1, 1000, -1) && geteuid() == 1000 && !getresuid(&r, &e, &s) && r == 1000 && e == 1000 && s == 1000);
        ok("but not to others", setuid(0) == -1 && errno == EPERM && setresuid(-1, 5, -1) == -1 && setgroups(1, g) == -1 && errno == EPERM);
        ok("a new file is theirs from the first moment", race(0) == 0);
        ok("a new folder too", race(1) == 0);
        fflush(stdout);
        execl("/system/bin/toybox", "id", NULL);
    }
    wait(&st);
    rmdir(race_dir);
}

// ---- what Android's crash reports need
static int private_ok, private_tid = 1, kept;
static char private_stack[64 << 10] __attribute__((aligned(16)));
static int private_files(void *a) {   // a thread that doesn't share the descriptors of the others
    (void)a;
    int good = 1, p[2], st = 0;
    for (int i = 0; i < 1024; i++) syscall(__NR_close, i);
    good &= open("/dev/null", O_RDWR) == 0 && dup2(0, 1) == 1 && dup2(0, 2) == 2;
    good &= !pipe(p) && p[0] == 3 && p[1] == 4 && fcntl(kept, F_GETFD) == -1;
    int pid = (int)syscall(__NR_clone, SIGCHLD, 0, 0, 0, 0);
    if (!pid) {
        dup2(p[1], 1);
        syscall(__NR_close, 3); syscall(__NR_close, 4);
        execl("/system/bin/toybox", "echo", "hi", NULL);
        _exit(1);
    }
    syscall(__NR_close, 4);
    char b[8] = "";
    good &= read(3, b, sizeof b) == 3 && !strcmp(b, "hi\n") && read(3, b, 1) == 0;
    good &= waitpid(pid, &st, 0) == pid && st == 0;
    private_ok = good;
    return 0;
}
static void reports(const char *dir) {
    int p[2];
    char b[4] = "";
    if (pipe(p)) return;
    kept = p[1];
    clone(private_files, private_stack + sizeof private_stack, CLONE_THREAD | CLONE_SIGHAND | CLONE_VM | CLONE_CHILD_SETTID | CLONE_CHILD_CLEARTID, NULL, NULL, NULL, &private_tid);
    for (int i = 0; i < 2000 && __atomic_load_n(&private_tid, __ATOMIC_SEQ_CST); i++) usleep(1000);
    ok("a thread with its own descriptors", private_ok);
    ok("which leaves those of the others alone", write(p[1], "abc", 3) == 3 && read(p[0], b, 3) == 3 && !strcmp(b, "abc"));
    close(p[0]); close(p[1]);
    char path[256], link_[64];
    struct stat s;
    int fd = open(dir, O_TMPFILE | O_WRONLY, 0640);
    ok("a file without a name", fd >= 0 && write(fd, "report", 6) == 6 && !fstat(fd, &s) && s.st_nlink == 0 && s.st_size == 6);
    snprintf(path, sizeof path, "%s/test-report", dir);
    unlink(path);
    snprintf(link_, sizeof link_, "/proc/self/fd/%d", fd);
    ok("gets one", !linkat(AT_FDCWD, link_, AT_FDCWD, path, AT_SYMLINK_FOLLOW) && !stat(path, &s) && s.st_size == 6 && s.st_nlink == 1 && (s.st_mode & 0777) == 0640);
    close(fd); unlink(path);
}

// ---- children of a process whose other threads are busy: what those hold must not stop a child

static atomic_int busy_end;
static void *busy(void *dir) {  // bionic's own calls would take locks of its own along
    static __thread char b[2048];
    while (!busy_end) {
        int fd = (int)syscall(SYS_openat, AT_FDCWD, dir, O_RDONLY | O_DIRECTORY, 0);
        syscall(SYS_getdents64, fd, b, sizeof b);
        syscall(SYS_close, fd);
        syscall(SYS_close_range, 900, 1000, 0);
    }
    return NULL;
}
static void children(char *dir) {
    pthread_t h[4];
    for (int i = 0; i < 4; i++) pthread_create(&h[i], NULL, busy, i & 1 ? dir : "/proc/self/fd");
    int ended = 0;
    for (int i = 0; i < 300; i++) {
        pid_t pid = (pid_t)syscall(SYS_clone, SIGCHLD, 0, 0, 0, 0);
        if (!pid) {
            char b[512];
            int fd = (int)syscall(SYS_openat, AT_FDCWD, "/proc/self/fd", O_RDONLY | O_DIRECTORY, 0);
            syscall(SYS_getdents64, fd, b, sizeof b);
            for (int f = 3; f < 20; f++) syscall(SYS_close, f);
            syscall(SYS_close_range, 20, 1000, 0);
            syscall(SYS_exit_group, 0);
        }
        int r = 0;
        for (int w = 0; w < 1500 && !(r = waitpid(pid, NULL, WNOHANG)); w++) usleep(w < 100 ? 200 : 1000);
        if (r != pid) { kill(pid, SIGKILL); waitpid(pid, NULL, 0); break; }
        ended++;
    }
    busy_end = 1;
    for (int i = 0; i < 4; i++) pthread_join(h[i], NULL);
    ok("children of a busy process", ended == 300);
}
// A child that is killed in its first moments, by an ordinary user, who may only do that to programs of their own
static void newborn(void) {
    pid_t pid = fork();
    if (!pid) {
        alarm(20);
        if (setresgid(2000, 2000, 2000) || setresuid(2000, 2000, 2000)) _exit(2);
        for (int i = 0; i < 300; i++) {
            pid_t kid = (pid_t)syscall(SYS_clone, SIGCHLD, 0, 0, 0, 0);
            if (!kid) for (;;) pause();
            int k = kill(kid, SIGKILL), s = 0;
            if (k || waitpid(kid, &s, 0) != kid || !WIFSIGNALED(s)) _exit(1);
        }
        _exit(0);
    }
    int s = 1;
    waitpid(pid, &s, 0);
    ok("kill a child at once", s == 0);
}
// A signal in the last moment of a system call: its handler has to run at once, not only at the next call
static _Atomic int last_came, last_go, last_sent;
static int last_tid;
static void on_last(int s) { last_came += s == SIGUSR1; }
static void *last_send(void *a) {
    for (int i = 1; i <= 150000; i++) {
        while (last_go != i) {}
        for (volatile int k = 0; k < i * 7 % 900; k++) {}
        syscall(SYS_tgkill, getpid(), last_tid, SIGUSR1);
        last_sent = i;
    }
    return a;
}
static void last_moment(void) {
    pthread_t t;
    int late = 0;
    last_tid = gettid();
    signal(SIGUSR1, on_last);
    pthread_create(&t, NULL, last_send, NULL);
    for (int i = 1; i <= 150000; i++) {
        last_go = i;
        for (int k = 0; k < 12; k++) syscall(SYS_getppid);
        while (last_sent != i) {}
        for (long spins = 0; last_came != i; spins++) if (spins == 400000) { late++; while (last_came != i) syscall(SYS_getppid); }
    }
    pthread_join(t, NULL);
    signal(SIGUSR1, SIG_DFL);
    if (late) printf("%d signals came late\n", late);
    ok("a signal in the last moment of a system call", !late);
}

int main(int argc, char **argv) {
    if (argc == 4 && !strcmp(argv[1], "child")) return !strcmp(argv[2], "a b") && !*argv[3] && getenv("DCE_TEST") ? 9 : 8;
    setenv("DCE_TEST", "1", 1);
    threads();
    signals();
    processes(argv[0]);
    memory();
    files(argc > 1 ? argv[1] : "/data/local/tmp");
    runtime(argc > 1 ? argv[1] : "/data/local/tmp");
    events(argc > 1 ? argv[1] : "/data/local/tmp");
    users(argc > 1 ? argv[1] : "/data/local/tmp");
    reports(argc > 1 ? argv[1] : "/data/local/tmp");
    children(argc > 1 ? argv[1] : "/data/local/tmp");
    newborn();
    last_moment();
    void *z = dlopen("libz.so", RTLD_NOW);
    const char *(*v)(void) = z ? (const char *(*)(void))dlsym(z, "zlibVersion") : NULL;
    ok("load a library at run time", v && strlen(v()) > 2);
    return 0;
}
