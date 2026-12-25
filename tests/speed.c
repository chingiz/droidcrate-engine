// The operations most likely to make Android slow without a Linux kernel.
// Builds on macOS and, with the NDK, for Linux: same code, so the numbers compare directly.
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#ifdef __APPLE__
#include <mach/mach.h>
#include <os/os_sync_wait_on_address.h>
#include <servers/bootstrap.h>
#else
#include <linux/android/binder.h>
#include <linux/futex.h>
#include <sys/ioctl.h>
#include <sys/syscall.h>
#endif

static double now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e6 + t.tv_nsec / 1e3;
}
static int cmp(const void *a, const void *b) { double d = *(double *)a - *(double *)b; return (d > 0) - (d < 0); }
static void report(const char *name, double us) { printf("%-44s %10.2f us\n", name, us); fflush(stdout); }

// Median of 9 batches of n
#define BENCH(name, n, ...) do { double r_[9]; \
    for (int b_ = 0; b_ < 9; b_++) { double t_ = now(); for (int i_ = 0; i_ < (n); i_++) { __VA_ARGS__; } r_[b_] = (now() - t_) / (n); } \
    qsort(r_, 9, sizeof(double), cmp); report(name, r_[4]); } while (0)

static void futex_wait(_Atomic uint32_t *p, uint32_t v) {
#ifdef __APPLE__
    os_sync_wait_on_address(p, v, 4, OS_SYNC_WAIT_ON_ADDRESS_SHARED);
#else
    syscall(SYS_futex, p, FUTEX_WAIT, v, NULL, NULL, 0);
#endif
}
static void futex_wake(_Atomic uint32_t *p) {
#ifdef __APPLE__
    os_sync_wake_by_address_any(p, 4, OS_SYNC_WAKE_BY_ADDRESS_SHARED);
#else
    syscall(SYS_futex, p, FUTEX_WAKE, 1, NULL, NULL, 0);
#endif
}

static void socket_round_trip(void) {
    int s[2];
    socketpair(AF_UNIX, SOCK_STREAM, 0, s);
    char buf[128] = {0};
    pid_t pid = fork();
    if (pid == 0) { close(s[0]); while (read(s[1], buf, 128) == 128) write(s[1], buf, 128); _exit(0); }
    close(s[1]);
    BENCH("round trip, 128 bytes: Unix socket", 5000, write(s[0], buf, 128); read(s[0], buf, 128));
    close(s[0]);
    waitpid(pid, NULL, 0);
}

static void futex_round_trip(void) {
    _Atomic uint32_t *w = mmap(NULL, 65536, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANON, -1, 0);
    pid_t pid = fork();
    if (pid == 0) {
        for (uint32_t n = 1;; n += 2) {
            uint32_t v;
            while ((v = atomic_load(w)) != n) { if (v == UINT32_MAX) _exit(0); futex_wait(w, v); }
            atomic_store(w, n + 1);
            futex_wake(w);
        }
    }
    uint32_t n = 0;
    BENCH("round trip: shared memory and futex", 5000, {
        atomic_store(w, n + 1); futex_wake(w);
        uint32_t v; while ((v = atomic_load(w)) != n + 2) futex_wait(w, v);
        n += 2;
    });
    atomic_store(w, UINT32_MAX); futex_wake(w);
    waitpid(pid, NULL, 0);
}

#ifdef __APPLE__
typedef struct { mach_msg_header_t h; char data[128]; mach_msg_trailer_t t; } msg_t;
static void mach_round_trip(void) {
    // A port the child can find: hand it over through the bootstrap server.
    mach_port_t port;
    char name[64];
    snprintf(name, sizeof name, "droidcrate.speed.%d", getpid());
    if (bootstrap_check_in(bootstrap_port, name, &port) != KERN_SUCCESS) { puts("round trip: Mach message               (no port)"); return; }
    pid_t pid = fork();
    if (pid == 0) {
        mach_port_t to, reply;
        bootstrap_look_up(bootstrap_port, name, &to);
        mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &reply);
        BENCH("round trip, 128 bytes: Mach message", 5000, {
            msg_t m = {.h = {MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND, MACH_MSG_TYPE_MAKE_SEND_ONCE), sizeof(m) - sizeof(m.t), to, reply, 0, 1}};
            mach_msg(&m.h, MACH_SEND_MSG | MACH_RCV_MSG, sizeof(m) - sizeof(m.t), sizeof(m), reply, 0, 0);
        });
        msg_t m = {.h = {MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND, 0), sizeof(m) - sizeof(m.t), to, 0, 0, 2}};
        mach_msg(&m.h, MACH_SEND_MSG, sizeof(m) - sizeof(m.t), 0, 0, 0, 0);
        _exit(0);
    }
    for (;;) {
        msg_t m;
        if (mach_msg(&m.h, MACH_RCV_MSG, 0, sizeof m, port, 0, 0) != KERN_SUCCESS || m.h.msgh_id == 2) break;
        m.h.msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_MOVE_SEND_ONCE, 0);
        m.h.msgh_local_port = 0;
        m.h.msgh_size = sizeof(m) - sizeof(m.t);
        mach_msg(&m.h, MACH_SEND_MSG, m.h.msgh_size, 0, 0, 0, 0);
    }
    waitpid(pid, NULL, 0);
}
#else
static void binder_round_trip(void) {  // ping servicemanager, handle 0
    int fd = open("/dev/binder", O_RDWR | O_CLOEXEC);
    void *map = fd < 0 ? MAP_FAILED : mmap(NULL, 1 << 20, PROT_READ, MAP_PRIVATE | MAP_NORESERVE, fd, 0);
    if (map == MAP_FAILED) { printf("binder: %s\n", strerror(errno)); return; }
    int failed = 0;
    BENCH("round trip: binder ping", 5000, {
        struct { uint32_t cmd; struct binder_transaction_data t; } __attribute__((packed)) out = {BC_TRANSACTION, {.code = B_PACK_CHARS('_', 'P', 'N', 'G')}};
        char in[256];
        struct binder_write_read bwr = {.write_size = sizeof out, .write_buffer = (uintptr_t)&out};
        for (int done = 0; !done;) {
            bwr.read_size = sizeof in; bwr.read_consumed = 0; bwr.read_buffer = (uintptr_t)in;
            if (ioctl(fd, BINDER_WRITE_READ, &bwr) < 0) { failed = errno; break; }
            bwr.write_size = 0; bwr.write_consumed = 0;
            for (uint32_t off = 0; off < bwr.read_consumed;) {
                uint32_t cmd; memcpy(&cmd, in + off, 4); off += 4;
                if (cmd == BR_REPLY) {
                    struct binder_transaction_data r; memcpy(&r, in + off, sizeof r);
                    struct { uint32_t cmd; binder_uintptr_t p; } __attribute__((packed)) fr = {BC_FREE_BUFFER, r.data.ptr.buffer};
                    struct binder_write_read w2 = {.write_size = sizeof fr, .write_buffer = (uintptr_t)&fr};
                    ioctl(fd, BINDER_WRITE_READ, &w2);
                    done = 1;
                } else if (cmd == BR_DEAD_REPLY || cmd == BR_FAILED_REPLY) { failed = 1; done = 1; }
                off += _IOC_SIZE(cmd);
            }
        }
    });
    if (failed) printf("  (binder ping failed: %d)\n", failed);
    close(fd);
}
#endif

static void fork_test(int maps, size_t dirty_mb) {
    // Alternate protections so neighbours can't merge into one mapping.
    size_t page = 16384;
    char *base = mmap(NULL, maps * page + 1, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    for (int i = 0; i < maps; i++) { base[i * page] = 1; if (i & 1) mprotect(base + i * page, page, PROT_READ); }
    size_t dirty = dirty_mb << 20;
    char *heap = dirty ? mmap(NULL, dirty, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0) : NULL;
    if (heap) memset(heap, 1, dirty);
    char name[80];
    snprintf(name, sizeof name, "fork + exit + wait: %d mappings, %zu MB", maps, dirty_mb);
    BENCH(name, 10, { pid_t p = fork(); if (!p) _exit(0); waitpid(p, NULL, 0); });
    if (dirty) {
        snprintf(name, sizeof name, "  and the child writes 20 MB of it");
        BENCH(name, 5, { pid_t p = fork(); if (!p) { for (size_t o = 0; o < 20u << 20; o += 4096) heap[o] = 2; _exit(0); } waitpid(p, NULL, 0); });
        munmap(heap, dirty);
    }
    munmap(base, maps * page + 1);
}

static void *nothing(void *a) { return a; }

int main(int argc, char **argv) {
    const char *dir = argc > 1 ? argv[1] : "/tmp";
    char path[512], buf[4096];
    struct stat st;
    snprintf(path, sizeof path, "%s/dc-speed-%d", dir, getpid());
    int fd = open(path, O_CREAT | O_RDWR | O_TRUNC, 0600);
    if (fd < 0) { perror(path); return 1; }
    memset(buf, 7, sizeof buf);
    write(fd, buf, sizeof buf);

    double t = now();
    volatile uint64_t h = 1469598103934665603ull;
    for (int i = 0; i < 100000000; i++) h = (h ^ (uint64_t)i) * 1099511628211ull;
    printf("%-44s %10.1f ms\n", "plain CPU work", (now() - t) / 1000);

    BENCH("system call (getppid)", 100000, getppid());
    BENCH("stat a file", 20000, stat(path, &st));
    BENCH("open + close a file", 10000, close(open(path, O_RDONLY)));
    BENCH("read 4 KB", 20000, pread(fd, buf, sizeof buf, 0));
    BENCH("map + touch + unmap 64 KB", 5000, { char *m = mmap(NULL, 65536, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0); for (int o = 0; o < 65536; o += 4096) m[o] = 1; munmap(m, 65536); });
    BENCH("create + join a thread", 1000, { pthread_t th; pthread_create(&th, NULL, nothing, NULL); pthread_join(th, NULL); });
    socket_round_trip();
    futex_round_trip();
#ifdef __APPLE__
    mach_round_trip();
#else
    binder_round_trip();
#endif
    fork_test(1, 0);
    fork_test(5000, 0);
    fork_test(5000, 100);
    close(fd);
    unlink(path);
    return 0;
}
