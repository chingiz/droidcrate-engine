// Sends the broker nonsense: random commands, half-right messages, processes killed in the middle.
// For the engine only. The broker must survive, and a well-behaved client must not notice.
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/android/binder.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static unsigned seed;
static int calm;  // this message should be mostly right
static unsigned rnd(unsigned n) { return (unsigned)rand_r(&seed) % n; }
static struct counts { _Atomic long sent, arrived, replies, deaths; } *counts;
static const uint32_t cmds[] = {BC_TRANSACTION, BC_REPLY, BC_FREE_BUFFER, BC_INCREFS, BC_ACQUIRE, BC_RELEASE, BC_DECREFS, BC_INCREFS_DONE, BC_ACQUIRE_DONE,
    BC_REGISTER_LOOPER, BC_ENTER_LOOPER, BC_EXIT_LOOPER, BC_REQUEST_DEATH_NOTIFICATION, BC_CLEAR_DEATH_NOTIFICATION, BC_DEAD_BINDER_DONE, BC_TRANSACTION_SG, BC_REPLY_SG};
static const uint32_t types[] = {BINDER_TYPE_BINDER, BINDER_TYPE_WEAK_BINDER, BINDER_TYPE_HANDLE, BINDER_TYPE_WEAK_HANDLE, BINDER_TYPE_FD, BINDER_TYPE_FDA, BINDER_TYPE_PTR, 0x1234};
static uint64_t number(void) { static const uint64_t odd[] = {0, 1, 2, 3, 4, 7, 8, 16, 24, 40, 64, 4096, 1 << 20, 0x7fffffff, 0x80000000, 0xffffffff, ~0ull, ~0ull - 7, 1ull << 63}; return rnd(8) ? rnd(12) : odd[rnd(sizeof odd / sizeof *odd)]; }

static uint8_t data[8][512];
static uint64_t offs[8][8];
static uint64_t buffers[64];
static int nbuffers;

static size_t message(uint8_t *p, int k) {  // a transaction with random objects, mostly in valid places
    calm = (int)rnd(3);
    counts->sent++;
    memset(data[k], (int)rnd(256), 512);
    int n = (int)rnd(6);
    uint64_t at = rnd(3) * 4;
    for (int i = 0; i < n; i++) {
        uint32_t type = types[calm ? rnd(2) * 6 : rnd(8)];
        uint64_t f[5] = {type | (uint64_t)rnd(2) << 32, number(), number(), rnd(4), rnd(3) * 8};
        if (type == BINDER_TYPE_FD) f[1] = rnd(6);
        if (type == BINDER_TYPE_PTR) { f[1] = (uint64_t)data[rnd(8)]; f[2] = rnd(5) * 12; }
        if (type == BINDER_TYPE_FDA) { f[1] = rnd(4); f[2] = rnd(4); f[3] = rnd(3) * 4; }
        if (type == BINDER_TYPE_BINDER || type == BINDER_TYPE_WEAK_BINDER) { f[1] = 0x1000 + rnd(8) * 16; f[2] = calm || rnd(9) ? 5 : 6; }
        memcpy(data[k] + at, f, 40);
        offs[k][i] = calm || rnd(20) ? at : number();
        at += calm || rnd(20) ? (type == BINDER_TYPE_PTR ? 40 : type == BINDER_TYPE_FDA ? 32 : 24) : rnd(40);
        if (at > 440) { n = i + 1; break; }
    }
    struct binder_transaction_data_sg t = {.transaction_data = {.target.handle = calm ? rnd(3) : rnd(4) ? rnd(6) : (uint32_t)number(), .code = rnd(5), .flags = calm || rnd(4) ? rnd(2) | rnd(2) << 4 : (uint32_t)number(),
        .data_size = calm || rnd(12) ? at + rnd(3) : number(), .offsets_size = calm || rnd(12) ? (uint64_t)n * 8 : number(), .data.ptr = {(uint64_t)data[k], (uint64_t)offs[k]}}, .buffers_size = calm ? 480 : rnd(9) ? rnd(20) * 8 : number()};
    if (t.transaction_data.data_size > 512 && t.transaction_data.data_size < 1 << 26) t.transaction_data.data_size = 512;
    if (t.transaction_data.offsets_size > 64 && t.transaction_data.offsets_size < 1 << 26) t.transaction_data.offsets_size = 64;
    memcpy(p, &t, sizeof t);
    return sizeof t;
}

static void attack(int fd) {
    if (fd < 0) fd = open("/dev/binder", O_RDWR | O_CLOEXEC);
    fcntl(fd, F_SETFL, O_NONBLOCK);
    if (rnd(20)) mmap(NULL, rnd(3) ? 1 << 20 : 8192, PROT_READ, MAP_PRIVATE, fd, 0);
    for (int round = 0; round < 1500; round++) {
        uint8_t out[1024], in[512];
        size_t n = 0;
        int k = 0;
        for (int i = (int)rnd(6); i >= 0; i--) {
            uint32_t c = rnd(3) ? cmds[rnd(2) ? 0 : 1 + rnd(16)] : cmds[rnd(17)];
            if (!rnd(200)) c = (uint32_t)rand_r(&seed);
            memcpy(out + n, &c, 4);
            n += 4;
            size_t len = _IOC_SIZE(c);
            if ((c == BC_TRANSACTION || c == BC_REPLY || c == BC_TRANSACTION_SG || c == BC_REPLY_SG) && k < 8) message(out + n, k++);
            else if (c == BC_FREE_BUFFER && nbuffers && rnd(9)) { nbuffers--; memcpy(out + n, &buffers[nbuffers], 8); }
            else if (c == BC_INCREFS_DONE || c == BC_ACQUIRE_DONE) { uint64_t o[2] = {0x1000 + rnd(8) * 16, 5}; memcpy(out + n, o, 16); }
            else if (len == 12) { uint32_t o[3] = {rnd(6), rnd(4), 0}; memcpy(out + n, o, 12); }
            else for (size_t j = 0; j + 4 <= len && n + j + 4 <= sizeof out; j += 4) { uint32_t v = (uint32_t)number(); memcpy(out + n + j, &v, 4); }
            n += len;
            if (n > 700) { n = n > sizeof out ? sizeof out : n; break; }
        }
        struct binder_write_read b = {.write_size = n, .write_buffer = (uint64_t)out, .read_size = rnd(5) ? sizeof in : number() % 512, .read_buffer = (uint64_t)in};
        ioctl(fd, BINDER_WRITE_READ, &b);
        for (size_t at = 0; at + 4 <= b.read_consumed;) {
            uint32_t c;
            memcpy(&c, in + at, 4);
            if (c == BR_TRANSACTION) counts->arrived++;
            if (c == BR_REPLY) counts->replies++;
            if (c == BR_DEAD_BINDER) counts->deaths++;
            if ((c == BR_TRANSACTION || c == BR_REPLY) && nbuffers < 64) buffers[nbuffers++] = ((struct binder_transaction_data *)(in + at + 4))->data.ptr.buffer;
            at += 4 + _IOC_SIZE(c);
        }
        uint32_t arg[6] = {rnd(8), rnd(9) ? 0 : 1};
        if (!rnd(15)) ioctl(fd, rnd(2) ? BINDER_SET_MAX_THREADS : rnd(2) ? BINDER_GET_NODE_DEBUG_INFO : rnd(2) ? BINDER_GET_NODE_INFO_FOR_REF : BINDER_GET_EXTENDED_ERROR, arg);
        if (!rnd(300)) ioctl(fd, BINDER_THREAD_EXIT, 0);
        if (!rnd(4000)) raise(SIGKILL);
        for (int f = 10; f < 40; f++) if (f != fd && !rnd(40)) close(f);
    }
}

int main(int argc, char **argv) {
    int seconds = argc > 1 ? atoi(argv[1]) : 10, runs = 0;
    time_t end = time(NULL) + seconds;
    int first = open("/dev/binder", O_RDWR);  // keeps the broker, and is a manager to call
    struct flat_binder_object o = {.flags = FLAT_BINDER_FLAG_ACCEPTS_FDS};
    pid_t kids[8] = {0};
    counts = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    pid_t manager = fork();
    if (!manager) {
        close(first);
        for (int i = 0;; i++) {
            pid_t p = fork();
            if (!p) { seed = (unsigned)i * 31 + 7; int fd = open("/dev/binder", O_RDWR); ioctl(fd, BINDER_SET_CONTEXT_MGR_EXT, &o); close(fd); 
                fd = open("/dev/binder", O_RDWR); mmap(NULL, 1 << 20, PROT_READ, MAP_PRIVATE, fd, 0); ioctl(fd, BINDER_SET_CONTEXT_MGR_EXT, &o);
                attack(fd); _exit(0); }
            waitpid(p, NULL, 0);
        }
    }
    while (time(NULL) < end) {
        for (int i = 0; i < 8; i++) {
            if (kids[i] && !waitpid(kids[i], NULL, WNOHANG)) continue;
            runs++;
            if (!(kids[i] = fork())) { seed = (unsigned)(runs * 7919 + getpid()); attack(-1); _exit(0); }
        }
        usleep(2000);
    }
    kill(manager, SIGKILL);
    for (int i = 0; i < 8; i++) if (kids[i]) { kill(kids[i], SIGKILL); waitpid(kids[i], NULL, 0); }
    struct binder_version v = {0};
    uint32_t max = 3;
    printf("%s after %s processes of nonsense\n", !ioctl(first, BINDER_VERSION, &v) && !ioctl(first, BINDER_SET_MAX_THREADS, &max) ? "still there" : "GONE", runs > 50 ? "many" : "few");
    fprintf(stderr, "%ld messages sent, %ld calls and %ld replies arrived, %ld deaths told\n", counts->sent, counts->arrived, counts->replies, counts->deaths);
    return 0;
}
