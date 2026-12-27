// Does register x18 keep its value? Code for Android 7 to 9 relies on it. In threads, in forked children, in their
// children, and across signals and system calls.
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

static atomic_int lost, rounds;
static void on(int s) { (void)s; __asm__ volatile("mov x18, #77" ::: "x18"); }

static void *run(void *arg) {
    uint64_t want = 0x7a00000000ull + (uint64_t)arg * 0x1000, got;
    for (int i = 0; i < 12; i++) {
        __asm__ volatile("mov x18, %1\n mov x9, #0x300000\n 1: subs x9, x9, #1\n b.ne 1b\n mov %0, x18" : "=r"(got) : "r"(want) : "x9", "x18", "cc");
        rounds++; lost += got != want;
        __asm__ volatile("mov x18, %1\n mov x9, #200\n 1: mov x8, #172\n svc #0\n subs x9, x9, #1\n b.ne 1b\n mov %0, x18"
                         : "=r"(got) : "r"(want) : "x0", "x8", "x9", "x18", "cc", "memory");
        rounds++; lost += got != want;
        __asm__ volatile("mov x18, %1\n mov x0, %2\n mov x1, %3\n mov x2, #10\n mov x8, #131\n svc #0\n mov %0, x18"  // tgkill: SIGUSR1 to this thread
                         : "=r"(got) : "r"(want), "r"((uint64_t)getpid()), "r"((uint64_t)gettid()) : "x0", "x1", "x2", "x8", "x18", "cc", "memory");
        rounds++; lost += got != want;
        usleep(500);
    }
    return NULL;
}
static void all(const char *who) {
    pthread_t t[24];
    for (long i = 0; i < 24; i++) pthread_create(&t[i], NULL, run, (void *)(i + 1));
    for (int i = 0; i < 24; i++) pthread_join(t[i], NULL);
    printf("%s: %d checks, x18 lost %d times\n", who, rounds, lost);
    fflush(stdout);
}
int main(void) {
    signal(SIGUSR1, on);
    int *data = malloc(1 << 20), st;
    data[5] = 1;
    all("process");
    if (!fork()) {
        lost = rounds = 0;
        data[5]++;
        all("child");
        if (!fork()) { lost = rounds = 0; all("its child"); _exit(data[5] == 2 ? 3 : 4); }
        wait(&st);
        _exit(WEXITSTATUS(st) + 1);
    }
    wait(&st);
    printf("result %d (4), data %d (1)\n", WEXITSTATUS(st), data[5]);
}
