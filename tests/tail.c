// Libraries for 4 KB pages: the end of the code (tail.S) and the start of the data are in one page of macOS, which can't be
// written and run at once. The engine runs a copy of that code; the program must not notice.
#define _GNU_SOURCE
#include <android/dlext.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ucontext.h>
#include <time.h>
#include <unistd.h>
#include <unwind.h>

#define TAIL(...) extern __attribute__((visibility("hidden"))) long __VA_ARGS__
typedef long function(void);
TAIL(t_plt(void), t_out(void), t_out_back(void), t_blr(function *), t_blr_back(void), t_blr30(function *), t_blr30_back(void), t_jump(void), t_libc(void));
TAIL(t_cbz(long), t_tbz(long), t_ne(long), t_adr(void), t_adrp(void), t_words(void), t_floats(void), t_table(long), t_svc(void), t_tls(void));
TAIL(t_fault(void), t_fault_at(void), t_loop(long, long *));
__attribute__((visibility("hidden"))) long data = 1;
__attribute__((visibility("hidden"), noinline)) long caller(void) { return (long)__builtin_return_address(0); }

static int bad;
#define OK(name, cond) do { int ok_ = (cond); printf("%-52s %s\n", name, ok_ ? "ok" : "FAILED"); bad += !ok_; fflush(stdout); } while (0)

static uintptr_t frames[64];
static int frames_n;
static _Unwind_Reason_Code frame(struct _Unwind_Context *c, void *unused) {
    if (frames_n < 64) frames[frames_n++] = _Unwind_GetIP(c);
    return _URC_NO_REASON;
}
static __attribute__((noinline)) long walk(void) { frames_n = 0; _Unwind_Backtrace(frame, NULL); return 1; }
static uintptr_t fault_pc;
static void on_fault(int sig, siginfo_t *i, void *uc) {
    fault_pc = ((ucontext_t *)uc)->uc_mcontext.pc;
    ((ucontext_t *)uc)->uc_mcontext.pc += 4;
}
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (double)t.tv_sec + (double)t.tv_nsec / 1e9; }
static void *busy(void *mine) { t_loop(2000, mine); return NULL; }
// Tables of functions often point into that page, above all in Android 10
static function *volatile pointer = t_adr;
static long calls(int n) { long right = 0; while (n--) right += pointer() == (long)t_adr; return right; }
static void *caller_thread(void *right) { *(long *)right = calls(100000); return NULL; }

__attribute__((visibility("default"))) int run(void) {
#ifdef LIB
    printf("a library\n");
#else
    printf("a program\n");
#endif
    OK("its code and data are in one page", (uintptr_t)t_plt >> 14 == (uintptr_t)&data >> 14 && (uintptr_t)run >> 14 != (uintptr_t)&data >> 14);
    data = 5;
    OK("a call to another library", t_plt() == getppid());
    OK("  back to where the caller expects it", caller() && t_out() == (long)t_out_back);
    OK("  through a register", t_blr(caller) == (long)t_blr_back);
    OK("  through x30", t_blr30(caller) == (long)t_blr30_back);
    uintptr_t from = (uintptr_t)t_jump();
    OK("a jump out", from >> 14 == (uintptr_t)run >> 14 && t_libc() == getppid());
    OK("cbz", t_cbz(0) == 77 && t_cbz(1) == 5);
    OK("tbz", t_tbz(0) == 77 && t_tbz(8) == 6);
    OK("b.ne", t_ne(8) == 77 && t_ne(9) == 7);
    OK("adr, adrp", t_adr() == (long)t_adr && t_adrp() == (long)&data);
    OK("constants between the code", t_words() == 0x1122334455667788 + 0x80000001l + (int)0x80000001);
    OK("  for floating point", t_floats() == 0x1122334455667788 + 0x0102030405060708 + 0x80000001l + 7);
    OK("a table of jumps", t_table(0) == 20 && t_table(1) == 30);
    OK("a system call", t_svc() == getpid());
    OK("the thread's own memory", t_tls() == (long)__builtin_thread_pointer());
    OK("the page is still written to", ++data == 6);
    Dl_info i;
    OK("dladdr knows it", dladdr((void *)t_adr(), &i) && i.dli_fbase);
    t_blr(walk);
    int at = 0;
    while (at < frames_n && frames[at] != (uintptr_t)t_blr_back) at++;
    OK("the callers are found through it", at < frames_n - 1 && frames[at + 1] > (uintptr_t)run && frames[at + 1] < (uintptr_t)run + 8192);
    struct sigaction sa = {.sa_sigaction = on_fault, .sa_flags = SA_SIGINFO}, old;
    sigaction(SIGSEGV, &sa, &old);
    OK("a crash that a handler repairs", t_fault() == 88 && fault_pc == (uintptr_t)t_fault_at);
    sigaction(SIGSEGV, &old, NULL);
    data = 0;
    double start = now();
    for (int k = 0; k < 1000000; k++) data += rand() >= 0;
    OK("a million calls and writes", data == 1000000);
    OK("  are fast", now() - start < 0.5);
    start = now();
    OK("a million calls through a pointer", calls(1000000) == 1000000);
    OK("  are fast", now() - start < 0.5);
    data = 0;
    start = now();
    long right = 0;
    for (int k = 0; k < 20000; k++) { data++; right += calls(1); }
    OK("  with writes between them", data == 20000 && right == 20000 && now() - start < 2);
    pthread_t other;
    data = right = 0;
    pthread_create(&other, NULL, caller_thread, &right);
    for (int k = 0; k < 100000; k++) __atomic_add_fetch(&data, 1, __ATOMIC_SEQ_CST);
    pthread_join(other, NULL);
    OK("  and in another thread", data == 100000 && right == 100000);
    data = 0;
    t_loop(20000, &data);
    OK("a loop with calls in that page", data == 20000);
    static long own[4];
    pthread_t all[4];
    for (int k = 0; k < 4; k++) pthread_create(&all[k], NULL, busy, &own[k]);
    for (int k = 0; k < 4; k++) pthread_join(all[k], NULL);
    OK("  in four threads", own[0] == 2000 && own[1] == 2000 && own[2] == 2000 && own[3] == 2000);
    return bad;
}
#ifndef LIB
int main(int argc, char **argv) {
    int all = run();
    void *lib = argc > 1 ? dlopen(argv[1], RTLD_NOW) : NULL;
    if (argc > 1 && !lib) printf("%s\n", dlerror());
    if (lib) { all += ((int (*)(void))dlsym(lib, "run"))(); printf("closed: %d\n", dlclose(lib)); lib = dlopen(argv[1], RTLD_NOW); all += ((int (*)(void))dlsym(lib, "run"))(); }
    // The same inside of a larger file, as in an APK: not where a page of macOS starts
    char inside[200];
    snprintf(inside, sizeof inside, "%s.apk", argv[1]);
    int from = open(argv[1], O_RDONLY), to = open(inside, O_RDWR | O_CREAT | O_TRUNC, 0644);
    static char some[1 << 20];
    lseek(to, 4096, SEEK_SET);
    for (ssize_t n; (n = read(from, some, sizeof some)) > 0;) write(to, some, (size_t)n);
    android_dlextinfo e = {.flags = ANDROID_DLEXT_USE_LIBRARY_FD | ANDROID_DLEXT_USE_LIBRARY_FD_OFFSET | ANDROID_DLEXT_FORCE_LOAD, .library_fd = to, .library_fd_offset = 4096};
    lib = android_dlopen_ext("inside.so", RTLD_NOW, &e);
    printf("in a larger file: %s\n", lib ? "loaded" : dlerror());
    if (lib) all += ((int (*)(void))dlsym(lib, "run"))();
    int pieces = 0;
    FILE *f = fopen("/proc/self/maps", "r");
    for (char line[600]; fgets(line, sizeof line, f);) pieces += strstr(line, inside) != NULL;
    OK("it's in a few pieces", pieces && pieces < 9);
    printf("%d failed\n", all + bad);
    return all + bad != 0;
}
#endif
