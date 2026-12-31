// Code that makes its own system calls instead of asking libc, the way copy protection and anti-tamper
// libraries do. The output must match tests/expected/own.txt, from real Linux.
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <linux/futex.h>
#include <sys/mman.h>
#include <sys/ptrace.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#define RAW(name, svc) \
    __attribute__((noinline, visibility("default"))) long name(long n, long a, long b, long c, long d, long e, long f) { \
        register long x8 __asm__("x8") = n, x0 __asm__("x0") = a, x1 __asm__("x1") = b, x2 __asm__("x2") = c, x3 __asm__("x3") = d, x4 __asm__("x4") = e, x5 __asm__("x5") = f; \
        __asm__ volatile(svc : "+r"(x0) : "r"(x8), "r"(x1), "r"(x2), "r"(x3), "r"(x4), "r"(x5) : "memory", "cc"); \
        return x0; \
    }
RAW(raw, "svc #0")
RAW(raw_odd, "svc #0x1337")  // Linux ignores the number; scanners for "svc #0" miss it
#ifndef LIB

static int bad;
#define OK(name, cond) do { int ok_ = (cond); printf("%-52s %s\n", name, ok_ ? "ok" : "FAILED"); if (!ok_) { bad++; printf("   errno %d line %d\n", errno, __LINE__); } fflush(stdout); } while (0)
#define R(...) RR(raw, __VA_ARGS__, 0, 0, 0, 0, 0, 0)
#define RR(f, n, a, b, c, d, e, g, ...) f(n, (long)(a), (long)(b), (long)(c), (long)(d), (long)(e), (long)(g))

// Every register but x0 must come back as it was: x1-x30, the flags, v0-v31.
static int registers(void) {
    static uint64_t in[31 + 64 + 1], out[31 + 64 + 1];
    for (int i = 0; i < 96; i++) in[i] = 0x1111111111111111ull * (uint64_t)(i % 15 + 1) ^ (uint64_t)i;
    in[8] = SYS_getppid;
    in[95] = 0xa0000000;  // N and C
    register uint64_t *pi __asm__("x0") = in, *po __asm__("x1") = out;
    __asm__ volatile(
        "stp x29, x30, [sp, #-128]!\n stp x19, x20, [sp, #16]\n stp x21, x22, [sp, #32]\n stp x23, x24, [sp, #48]\n stp x25, x26, [sp, #64]\n stp x27, x28, [sp, #80]\n stp x18, x1, [sp, #96]\n"
        "add x2, x0, #248\n ld1 {v0.2d-v3.2d}, [x2], #64\n ld1 {v4.2d-v7.2d}, [x2], #64\n ld1 {v8.2d-v11.2d}, [x2], #64\n ld1 {v12.2d-v15.2d}, [x2], #64\n"
        "ld1 {v16.2d-v19.2d}, [x2], #64\n ld1 {v20.2d-v23.2d}, [x2], #64\n ld1 {v24.2d-v27.2d}, [x2], #64\n ld1 {v28.2d-v31.2d}, [x2], #64\n ldr x3, [x2]\n msr nzcv, x3\n"
        "ldp x2, x3, [x0, #16]\n ldp x4, x5, [x0, #32]\n ldp x6, x7, [x0, #48]\n ldp x8, x9, [x0, #64]\n ldp x10, x11, [x0, #80]\n ldp x12, x13, [x0, #96]\n ldp x14, x15, [x0, #112]\n ldp x16, x17, [x0, #128]\n"
        "ldr x19, [x0, #152]\n ldp x20, x21, [x0, #160]\n ldp x22, x23, [x0, #176]\n ldp x24, x25, [x0, #192]\n ldp x26, x27, [x0, #208]\n ldp x28, x29, [x0, #224]\n ldr x30, [x0, #240]\n ldr x1, [x0, #8]\n"
        "svc #0\n"
        "ldr x0, [sp, #104]\n"
        "stp x1, x2, [x0, #8]\n stp x3, x4, [x0, #24]\n stp x5, x6, [x0, #40]\n stp x7, x8, [x0, #56]\n stp x9, x10, [x0, #72]\n stp x11, x12, [x0, #88]\n stp x13, x14, [x0, #104]\n stp x15, x16, [x0, #120]\n str x17, [x0, #136]\n"
        "stp x19, x20, [x0, #152]\n stp x21, x22, [x0, #168]\n stp x23, x24, [x0, #184]\n stp x25, x26, [x0, #200]\n stp x27, x28, [x0, #216]\n stp x29, x30, [x0, #232]\n"
        "add x2, x0, #248\n st1 {v0.2d-v3.2d}, [x2], #64\n st1 {v4.2d-v7.2d}, [x2], #64\n st1 {v8.2d-v11.2d}, [x2], #64\n st1 {v12.2d-v15.2d}, [x2], #64\n"
        "st1 {v16.2d-v19.2d}, [x2], #64\n st1 {v20.2d-v23.2d}, [x2], #64\n st1 {v24.2d-v27.2d}, [x2], #64\n st1 {v28.2d-v31.2d}, [x2], #64\n mrs x3, nzcv\n str x3, [x2]\n"
        "ldp x18, x1, [sp, #96]\n ldp x27, x28, [sp, #80]\n ldp x25, x26, [sp, #64]\n ldp x23, x24, [sp, #48]\n ldp x21, x22, [sp, #32]\n ldp x19, x20, [sp, #16]\n ldp x29, x30, [sp], #128\n"
        : "+r"(pi), "+r"(po) :: "x2", "x3", "x4", "x5", "x6", "x7", "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "memory", "cc",
          "v0", "v1", "v2", "v3", "v4", "v5", "v6", "v7", "v8", "v9", "v10", "v11", "v12", "v13", "v14", "v15", "v16", "v17", "v18", "v19", "v20", "v21", "v22", "v23", "v24", "v25", "v26", "v27", "v28", "v29", "v30", "v31");
    int differ = 0;
    for (int i = 1; i < 96; i++) if (i != 18 && in[i] != out[i]) { differ++; printf("   %s%d %llx -> %llx\n", i < 31 ? "x" : i < 95 ? "v" : "flags", i < 31 ? i : (i - 31) / 2, (unsigned long long)in[i], (unsigned long long)out[i]); }
    return !differ;
}

// A function that returns what system call `n` returns: mov x8, #n; svc #imm; ret
static void write_call(uint32_t *at, int n, int imm) {
    at[0] = 0xd2800008u | (uint32_t)n << 5;
    at[1] = 0xd4000001u | (uint32_t)imm << 5;
    at[2] = 0xd65f03c0;
    __builtin___clear_cache((char *)at, (char *)(at + 3));
}
#define CALL(at) (((long (*)(void))(at))())

static int thread_done, thread_tid;
static int raw_thread(void *arg) {
    __atomic_store_n(&thread_tid, (int)R(SYS_gettid), __ATOMIC_SEQ_CST);
    __atomic_store_n(&thread_done, (int)(long)arg, __ATOMIC_SEQ_CST);
    R(SYS_futex, &thread_done, FUTEX_WAKE_PRIVATE, 1);
    R(SYS_exit, 0);
    return 0;
}

static volatile sig_atomic_t got_signal;
static void on_signal(int s) { got_signal = s; }
__attribute__((naked)) static void own_restorer(void) { __asm__("mov x8, #139\n svc #0"); }
struct kernel_sigaction { void (*handler)(int); unsigned long flags; void (*restorer)(void); unsigned long mask; };

static int in_child(int (*f)(void)) {
    pid_t p = fork();
    if (!p) _exit(f());
    int st = 0;
    waitpid(p, &st, 0);
    return WIFEXITED(st) ? WEXITSTATUS(st) : 256 + WTERMSIG(st);
}
static int trace_me(void) { return ptrace(PTRACE_TRACEME, 0, 0, 0) == 0; }
static int trace_me_raw(void) { return R(SYS_ptrace, PTRACE_TRACEME) == 0; }
static int trace_me_twice(void) { return ptrace(PTRACE_TRACEME, 0, 0, 0) == 0 && ptrace(PTRACE_TRACEME, 0, 0, 0) == -1 && errno == EPERM; }
static int exit_raw(void) { R(SYS_exit_group, 42); return 1; }
static int kill_raw(void) { R(SYS_kill, R(SYS_getpid), SIGKILL); return 1; }

static int tracer(void) {  // TracerPid in /proc/self/status, read without libc
    char b[4096];
    int fd = (int)R(SYS_openat, AT_FDCWD, "/proc/self/status", O_RDONLY);
    long n = R(SYS_read, fd, b, sizeof b - 1);
    R(SYS_close, fd);
    if (n <= 0) return -1;
    b[n] = 0;
    char *p = strstr(b, "TracerPid:");
    return p ? atoi(p + 10) : -1;
}

static void *count_many(void *page) {
    for (int i = 0; i < 500; i++) ((int (*)(uint32_t *))page)((uint32_t *)page + 1024);
    return NULL;
}
void count_up(void), swap(void), swap2(void);
__asm__(".text\ncount_up: ldxr w1, [x0]\n add w1, w1, #1\n stxr w2, w1, [x0]\n cbnz w2, count_up\n mov w0, w1\n ret\n .space 64\n"
        "swap: ldaxr w3, [x0]\n cmp w3, w1\n b.ne 1f\n stlxr w4, w2, [x0]\n cbnz w4, swap\n1: mov w0, w3\n ret\n .space 64\n"
        // the same with the load behind the store, as in Android 12's liblog.so
        "swap2: b 2f\n1: stlxr w4, w2, [x0]\n cbz w4, 3f\n2: ldaxr w3, [x0]\n cmp w3, w1\n b.eq 1b\n clrex\n3: mov w0, w3\n ret\n .space 64\n");

// Adds 1 to a number, and before each try calls code that is in the number's page. Returns how many tries that took.
long between(uint32_t *, void *);
__asm__("between: stp x29, x30, [sp, #-48]!\n stp x19, x20, [sp, #16]\n str x21, [sp, #32]\n mov x19, x0\n mov x20, x1\n mov x21, #0\n"
        "1: add x21, x21, #1\n cmp x21, #1000\n b.eq 2f\n blr x20\n ldaxr w3, [x19]\n add w3, w3, #1\n stlxr w4, w3, [x19]\n cbnz w4, 1b\n"
        "2: mov x0, x21\n ldr x21, [sp, #32]\n ldp x19, x20, [sp, #16]\n ldp x29, x30, [sp], #48\n ret\n");

// A function as Clang makes it with -fsanitize=shadow-call-stack: a second copy of its return address goes to where x18 points.
// (On Linux that is a stack. macOS leaves 0 in x18, so here too, and the engine leaves these two instructions out.)
long shadow(long);
__asm__("shadow: mov x18, #0\n .inst 0xf800865e\n sub sp, sp, #32\n stp x29, x30, [sp, #16]\n add x0, x0, #1\n bl 1f\n ldp x29, x30, [sp, #16]\n add sp, sp, #32\n"
        " .inst 0xf85f8e5e\n ret\n1: add x0, x0, #1\n ret\n");

int main(int argc, char **argv) {
    char b[8192];
    if (argc > 2) {
        void *lib = dlopen(argv[2], RTLD_NOW);
        long (*theirs)(long, long, long, long, long, long, long) = lib ? dlsym(lib, "raw") : NULL, (*odd)(long, long, long, long, long, long, long) = lib ? dlsym(lib, "raw_odd") : NULL;
        OK("a library: loaded", theirs && odd);
        if (theirs) OK("a library: svc #0", RR(theirs, SYS_getpid, 0, 0, 0, 0, 0, 0) == getpid());
        if (odd) OK("a library: svc #0x1337", RR(odd, SYS_getpid, 0, 0, 0, 0, 0, 0) == getpid());
    }
    OK("getpid", R(SYS_getpid) == getpid());
    OK("a second copy of the return address", shadow(40) == 42);
    OK("svc with another number", RR(raw_odd, SYS_getpid, 0, 0, 0, 0, 0, 0) == getpid());
    OK("an error comes back as -errno", R(SYS_openat, AT_FDCWD, "/no/such/file", O_RDONLY) == -ENOENT);
    OK("an unknown call", R(4000) == -ENOSYS);
    OK("registers and flags are left alone", registers());
    int fd = (int)R(SYS_openat, AT_FDCWD, argv[0], O_RDONLY);
    OK("open and read this program", fd >= 0 && R(SYS_read, fd, b, 4) == 4 && !memcmp(b, "\177ELF", 4));
    R(SYS_close, fd);
    fd = (int)R(SYS_openat, AT_FDCWD, "/proc/self/maps", O_RDONLY);
    long n = R(SYS_read, fd, b, sizeof b - 1);
    b[n > 0 ? n : 0] = 0;
    OK("/proc/self/maps names this program", strstr(b, strrchr(argv[0], '/') + 1) != NULL);
    R(SYS_close, fd);

    // Generated code
    uint32_t *p = mmap(NULL, 65536, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    write_call(p, SYS_getpid, 0);
    OK("written, then made executable", !mprotect(p, 65536, PROT_READ | PROT_EXEC) && CALL(p) == getpid());
    OK("made writable again", !mprotect(p, 65536, PROT_READ | PROT_WRITE));
    write_call(p, SYS_getppid, 7);
    OK("changed, and executable again", !mprotect(p, 65536, PROT_READ | PROT_EXEC) && CALL(p) == getppid());
    OK("writable and executable at once", !mprotect(p, 65536, PROT_READ | PROT_WRITE | PROT_EXEC));
    write_call(p, SYS_getpid, 0);
    write_call(p + 8192, SYS_getppid, 0);
    OK("  the changed page", CALL(p) == getpid());
    OK("  another page", CALL(p + 8192) == getppid());
    int right = 0;
    for (int i = 0; i < 200; i++) {
        write_call(p + 16 * (i % 64), i & 1 ? SYS_getpid : SYS_getppid, i & 3);
        right += CALL(p + 16 * (i % 64)) == (i & 1 ? getpid() : getppid());
    }
    OK("  changed 200 times", right == 200);
    write_call(p + 4096, SYS_getppid, 0);
    OK("  changed, then only executable", !mprotect(p, 65536, PROT_READ | PROT_EXEC) && CALL(p + 4096) == getppid());
    munmap(p, 65536);
    p = mmap(NULL, 65536, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    OK("mapped writable and executable", p != MAP_FAILED);
    write_call(p, SYS_getppid, 0);
    OK("  works", CALL(p) == getppid());
    // Android 12's and older libraries have locks in the page that the code is in
    memcpy(p, count_up, 64);
    memcpy(p + 32, swap, 64);
    __builtin___clear_cache((char *)p, (char *)(p + 64));
    uint32_t *value = p + 1024;
    int (*up)(uint32_t *) = (void *)p, (*change)(uint32_t *, int, int) = (void *)(p + 32);
    *value = 40;
    OK("  adds to a number in its own page", up(value) == 41 && up(value) == 42 && *value == 42);
    OK("  exchanges it", change(value, 42, 7) == 42 && *value == 7);
    OK("  not if it's another", change(value, 42, 8) == 7 && *value == 7);
    memcpy(p + 32, swap2, 64);
    __builtin___clear_cache((char *)p, (char *)(p + 64));
    OK("  the other way round", change(value, 7, 9) == 7 && *value == 9 && change(value, 7, 8) == 9 && *value == 9);
    write_call(p + 64, SYS_getppid, 0);
    OK("  from another page, with a call to this one before", between(value, p + 64) < 10 && *value == 10);
    *value = 0;
    pthread_t all[4];
    for (int i = 0; i < 4; i++) pthread_create(&all[i], NULL, count_many, p);
    for (int i = 0; i < 4; i++) pthread_join(all[i], NULL);
    OK("  four threads at once", *value == 2000);
    munmap(p, 65536);
    fd = memfd_create("own", 0);
    ftruncate(fd, 65536);
    uint32_t *w = mmap(NULL, 65536, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0), *x = mmap(NULL, 65536, PROT_READ | PROT_EXEC, MAP_SHARED, fd, 0);
    OK("one view to write, one to run", w != MAP_FAILED && x != MAP_FAILED);
    write_call(w, SYS_getpid, 0);
    __builtin___clear_cache((char *)x, (char *)(x + 3));
    OK("  works", CALL(x) == getpid());
    write_call(w + 8192, SYS_getppid, 0);
    __builtin___clear_cache((char *)(x + 8192), (char *)(x + 8195));
    OK("  another page", CALL(x + 8192) == getppid());

    // Threads, signals and processes without libc
    static char stack[65536] __attribute__((aligned(16)));
    pid_t tid = clone(raw_thread, stack + sizeof stack, CLONE_VM | CLONE_FS | CLONE_FILES | CLONE_SIGHAND | CLONE_THREAD | CLONE_SYSVSEM, (void *)5L);
    while (!__atomic_load_n(&thread_done, __ATOMIC_SEQ_CST)) R(SYS_futex, &thread_done, FUTEX_WAIT_PRIVATE, 0);
    OK("a thread that never uses libc", tid > 0 && thread_done == 5 && thread_tid == tid);
    struct kernel_sigaction sa = {.handler = on_signal, .flags = 0x04000000, .restorer = own_restorer}, old;
    OK("rt_sigaction with its own way back", R(SYS_rt_sigaction, SIGUSR1, &sa, &old, 8) == 0);
    OK("  tgkill", R(SYS_tgkill, getpid(), gettid(), SIGUSR1) == 0 && got_signal == SIGUSR1);
    OK("exit_group", in_child(exit_raw) == 42);
    OK("kill", in_child(kill_raw) == 256 + SIGKILL);

    // Is somebody watching?
    OK("nobody traces us", tracer() == 0);
    OK("ptrace: trace me", in_child(trace_me) == 1);
    OK("ptrace: trace me, without libc", in_child(trace_me_raw) == 1);
    OK("ptrace: only once", in_child(trace_me_twice) == 1);
    printf("%d failed\n", bad);
    return bad != 0;
}
#endif
