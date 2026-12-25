// What does macOS preserve for a process that runs Android code?
//
// Android keeps its thread pointer in TPIDR_EL0 and reserves x18. macOS documents neither as
// available, so this measures them: each thread writes its own value, then checks it after
// spinning, system calls, sleeps and forced context switches (more threads than cores).
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <libkern/OSCacheControl.h>

#pragma clang diagnostic ignored "-Winline-asm"  // using x18 is the point of the test

#define THREADS 40

enum { SPIN, SYSCALL, YIELD, SLEEP, MODES };
static const char *mode_name[MODES] = {"spinning", "getppid", "sched_yield", "sleeping"};
static atomic_int tp_lost[MODES], x18_lost[MODES], rounds[MODES];
static _Atomic uint64_t tp_seen, x18_seen;

static void work(int mode) {
    switch (mode) {
    case SPIN: for (volatile int i = 0; i < 2000000; i++) {} break;
    case SYSCALL: for (int i = 0; i < 200; i++) getppid(); break;
    case YIELD: for (int i = 0; i < 50; i++) sched_yield(); break;
    case SLEEP: usleep(1000); break;
    }
}

static void *thread(void *arg) {
    uint64_t want = 0x7a00000000ull + (uint64_t)(uintptr_t)arg * 0x1000, got;
    for (int mode = 0; mode < MODES; mode++) {
        for (int i = 0; i < 20; i++) {
            __asm__ volatile("msr tpidr_el0, %0" :: "r"(want));
            work(mode);
            __asm__ volatile("mrs %0, tpidr_el0" : "=r"(got));
            rounds[mode]++;
            if (got != want) { tp_lost[mode]++; tp_seen = got; }
        }
        for (int i = 0; i < 20; i++) {
            // x18 has to be checked in one asm block, so only spinning is tested here
            if (mode != SPIN) break;
            __asm__ volatile("mov x18, %1\n mov x9, #0x400000\n 1: subs x9, x9, #1\n b.ne 1b\n mov %0, x18"
                             : "=r"(got) : "r"(want) : "x9", "x18", "cc");
            if (got != want) { x18_lost[mode]++; x18_seen = got; }
        }
    }
    return NULL;
}

int main(void) {
    printf("page size: %d\n", getpagesize());
    pthread_t t[THREADS];
    for (long i = 0; i < THREADS; i++) pthread_create(&t[i], NULL, thread, (void *)(i + 1));
    for (int i = 0; i < THREADS; i++) pthread_join(t[i], NULL);
    for (int m = 0; m < MODES; m++)
        printf("TPIDR_EL0 after %-12s lost %d of %d\n", mode_name[m], tp_lost[m], rounds[m]);
    if (tp_seen) printf("  a lost value read back as %#llx\n", (unsigned long long)tp_seen);
    printf("x18 after spinning             lost %d of %d (read back %#llx)\n", x18_lost[SPIN], rounds[SPIN],
           (unsigned long long)x18_seen);

    // Can we run code we wrote ourselves, without any entitlement? (patched copies of Android's code)
    uint32_t *code = mmap(NULL, 16384, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    code[0] = 0xd2800540;  // mov x0, #42
    code[1] = 0xd65f03c0;  // ret
    int rc = mprotect(code, 16384, PROT_READ | PROT_EXEC);
    sys_icache_invalidate(code, 8);
    printf("write, then run a page:        %s\n", rc == 0 && ((int (*)(void))code)() == 42 ? "yes" : "no");
    pid_t pid = fork();
    if (pid == 0) _exit(((int (*)(void))code)());
    int st; waitpid(pid, &st, 0);
    printf("run it in a forked child:      %s\n", WIFEXITED(st) && WEXITSTATUS(st) == 42 ? "yes" : "no");
    void *low = mmap((void *)0x10000000, 16384, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, 0);
    printf("map memory below 4 GB:         %s\n", low == MAP_FAILED ? "no" : "yes");
    uint64_t pac;
    __asm__ volatile("mov x30, %1\n mov x9, sp\n paciasp\n mov %0, x30\n autiasp" : "=r"(pac)
                     : "r"((uint64_t)(uintptr_t)main) : "x30", "x9");
    printf("return-address signing:        %s\n", pac == (uint64_t)(uintptr_t)main ? "off (instructions do nothing)" : "on");
    return 0;
}
