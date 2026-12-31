// Bluetooth: a chip that the engine plays, so that Android has an adapter that can be switched on. Nobody is ever in
// range of it: searches find nothing, and connections end as if the other side were too far away.
//
// Google's driver opens a Linux Bluetooth socket. On its "control channel" it asks which chips there are. On the "user
// channel" of the chip it then exchanges packets as in the Bluetooth Core Specification, volume 4, part E: a byte that
// says what follows (1: a command, 2: data, 4: an event), and the packet. Commands are answered at once. What takes time
// on a real chip takes the same time here, because apps rely on it: some start the next search when one has ended.
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/uio.h>
#include <time.h>
#include <unistd.h>
#include "world.h"

enum { COMMAND = 1, EVENT = 4 };
enum { OK = 0, UNKNOWN_COMMAND = 1, UNKNOWN_CONNECTION = 2, PAGE_TIMEOUT = 4, DISALLOWED = 0x0c };
enum { INQUIRY_COMPLETE = 0x01, CONNECTION_COMPLETE = 0x03, NAME_COMPLETE = 0x07, COMMAND_COMPLETE = 0x0e, COMMAND_STATUS = 0x0f, LE_META = 0x3e };

// Settings that the chip only has to remember: the commands that read and write one, its size and what it is after a reset.
// `octet` and `bit` say where the list of supported commands has the first of the two; the second comes right after it.
#define SETTINGS(X) \
    X(0x080e, 0x080f, 2, 5, 3, 0)            /* default link policy */ \
    X(0x0c15, 0x0c16, 2, 7, 2, 0x1fa0)       /* connection accept timeout */ \
    X(0x0c17, 0x0c18, 2, 7, 4, 0x2000)       /* page timeout, in 0.625 ms */ \
    X(0x0c19, 0x0c1a, 1, 7, 6, 0)            /* who may find us and connect */ \
    X(0x0c1b, 0x0c1c, 4, 8, 0, 0x00120800)   /* page scan: interval, window */ \
    X(0x0c1d, 0x0c1e, 4, 8, 2, 0x00121000)   /* inquiry scan: interval, window */ \
    X(0x0c1f, 0x0c20, 1, 8, 4, 0)            /* authentication */ \
    X(0x0c23, 0x0c24, 3, 9, 0, 0)            /* class of device */ \
    X(0x0c25, 0x0c26, 2, 9, 2, 0x0060)       /* voice */ \
    X(0x0c2e, 0x0c2f, 1, 10, 3, 0)           /* flow control for sound */ \
    X(0x0c42, 0x0c43, 1, 12, 4, 0)           /* inquiry scan type */ \
    X(0x0c44, 0x0c45, 1, 12, 6, 0)           /* inquiry mode */ \
    X(0x0c46, 0x0c47, 1, 13, 0, 0)           /* page scan type */ \
    X(0x0c55, 0x0c56, 1, 17, 5, 0)           /* simple pairing */ \
    X(0x0c58, 0x0c59, 1, 18, 0, 0)           /* power of inquiries */ \
    X(0x0c6c, 0x0c6d, 2, 24, 5, 0)           /* low energy: the host knows it */ \
    X(0x0c79, 0x0c7a, 1, 32, 2, 0)           /* secure connections: the host knows them */ \
    X(0x2023, 0x2024, 4, 33, 7, 0x0148001b)  /* low energy: length of data, time for it */
static const struct setting { uint16_t read, write; uint8_t size, octet, bit; uint32_t first; } settings[] = {
#define X(...) {__VA_ARGS__},
    SETTINGS(X)
#undef X
};
#define SETTINGS_N (sizeof settings / sizeof *settings)

// Commands whose answer is always the same: "done", and what follows here.
static const struct fixed { uint16_t command; uint8_t octet, bit, size; uint8_t with[8]; } fixed[] = {
    {0x0c01, 5, 6, 0, {0}},                                // which events to send
    {0x0c05, 6, 0, 0, {0}},                                // event filter
    {0x0c0d, 6, 5, 4, {0}},                                // stored keys: room for 0, 0 read
    {0x0c12, 6, 7, 2, {0}},                                // delete stored keys: 0 deleted
    {0x0c31, 10, 5, 0, {0}}, {0x0c33, 10, 6, 0, {0}},      // flow control from us to Android, and its room
    {0x0c38, 11, 2, 1, {2}},                               // how many inquiry codes we listen to
    {0x0c39, 11, 3, 4, {1, 0x33, 0x8b, 0x9e}}, {0x0c3a, 11, 4, 0, {0}},  // which: the general one
    {0x0c63, 22, 2, 0, {0}},                               // more events
    {0x1001, 14, 3, 8, {9, 0, 0, 9, 0xff, 0xff, 0, 0}},    // version 5.0, made by nobody (0xffff is for tests)
    {0x1003, 14, 5, 8, {0xbf, 0xfe, 0x0d, 0xfe, 0xdb, 0xff, 0x5b, 0x83}},  // what an ordinary chip for both kinds of Bluetooth can do
    {0x1005, 14, 7, 7, {0xfd, 0x03, 60, 8, 0, 8, 0}},      // room: 8 packets of 1021 bytes, for sound 8 of 60
    {0x2001, 25, 0, 0, {0}},                               // which low energy events to send
    {0x2002, 25, 1, 3, {251, 0, 8}},                       // room for low energy
    {0x2003, 25, 2, 8, {0x21}},                            // low energy: encryption, long packets
    {0x2005, 25, 4, 0, {0}},                               // our random address
    {0x2006, 25, 5, 0, {0}}, {0x2007, 25, 6, 1, {0}}, {0x2008, 25, 7, 0, {0}}, {0x2009, 26, 0, 0, {0}}, {0x200a, 26, 1, 0, {0}},  // advertising
    {0x200b, 26, 2, 0, {0}}, {0x200c, 26, 3, 0, {0}},      // scanning
    {0x200f, 26, 6, 1, {16}}, {0x2010, 26, 7, 0, {0}}, {0x2011, 27, 0, 0, {0}}, {0x2012, 27, 1, 0, {0}},  // the list of accepted devices
    {0x2014, 27, 3, 0, {0}},                               // which channels to use
    {0x201c, 28, 3, 8, {0xff, 0xff, 0xff, 0xff, 0xff, 0x03}},  // what we can do at the same time
    {0x202f, 35, 3, 8, {251, 0, 0x48, 0x08, 251, 0, 0x48, 0x08}},  // the longest packets and their time
};
// Commands that answer() knows by itself: where the list of supported commands has them
static const uint8_t others[][2] = {{0, 0}, {0, 1}, {0, 4}, {0, 7}, {2, 3}, {2, 4}, {5, 7}, {7, 0}, {7, 1}, {14, 6}, {15, 1}, {17, 0}, {17, 1}, {17, 7}, {20, 4}, {26, 4}, {26, 5}, {27, 7}};

struct chip {
    int out;               // what we write here, the driver reads from its socket
    int channel;           // 1: the chip; 3: which chips there are; -1: not said yet
    uint8_t set[SETTINGS_N][4], name[248], response[241];
    bool le_connecting;
};

static void event(struct chip *c, int code, const void *data, size_t len) {
    uint8_t p[3 + 255] = {EVENT, (uint8_t)code, (uint8_t)len};
    memcpy(p + 3, data, len);
    write(c->out, p, 3 + len);
}
static void complete(struct chip *c, int command, int status, const void *with, size_t len) {
    uint8_t p[255] = {1, (uint8_t)command, (uint8_t)(command >> 8), (uint8_t)status};
    if (len) memcpy(p + 4, with, len);
    event(c, COMMAND_COMPLETE, p, 4 + len);
}
static void status(struct chip *c, int command, int status) { event(c, COMMAND_STATUS, (uint8_t[]){(uint8_t)status, 1, (uint8_t)command, (uint8_t)(command >> 8)}, 4); }

// ---- events that come later ------------------------------------------------------------------------

static struct later { struct chip *to; int code; uint64_t when; uint8_t len, data[255]; } later[8];
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t changed = PTHREAD_COND_INITIALIZER;

static void *waiter(void *unused) {
    (void)unused;
    pthread_setname_np("bluetooth");
    pthread_mutex_lock(&lock);
    for (;;) {
        uint64_t now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW), next = UINT64_MAX;
        for (int i = 0; i < 8; i++) {
            if (!later[i].to) continue;
            if (later[i].when <= now) { event(later[i].to, later[i].code, later[i].data, later[i].len); later[i].to = NULL; }
            else if (later[i].when < next) next = later[i].when;
        }
        if (next == UINT64_MAX) { pthread_cond_wait(&changed, &lock); continue; }
        struct timespec left = {(time_t)((next - now) / 1000000000), (long)((next - now) % 1000000000)};
        pthread_cond_timedwait_relative_np(&changed, &lock, &left);
    }
}
// Takes back an event of this kind, or all of them (0). True if there was one.
static bool take_back(struct chip *c, int code) {
    bool found = false;
    pthread_mutex_lock(&lock);
    for (int i = 0; i < 8; i++) if (later[i].to == c && (!code || later[i].code == code)) { later[i].to = NULL; found = true; }
    pthread_mutex_unlock(&lock);
    return found;
}
static void in_time(struct chip *c, double seconds, int code, const void *data, size_t len) {
    static bool runs;
    pthread_mutex_lock(&lock);
    if (!runs) {
        sigset_t all, before;
        pthread_t id;
        sigfillset(&all);
        pthread_sigmask(SIG_SETMASK, &all, &before);  // signals are for Android's threads
        runs = !pthread_create(&id, NULL, waiter, NULL);
        if (runs) pthread_detach(id);
        pthread_sigmask(SIG_SETMASK, &before, NULL);
    }
    for (int i = 0; i < 8; i++) {
        if (later[i].to) continue;
        later[i] = (struct later){c, code, clock_gettime_nsec_np(CLOCK_UPTIME_RAW) + (uint64_t)(seconds * 1e9), (uint8_t)len, {0}};
        memcpy(later[i].data, data, len);
        break;
    }
    pthread_cond_signal(&changed);
    pthread_mutex_unlock(&lock);
}

// ---- commands --------------------------------------------------------------------------------------

static void reset(struct chip *c) {
    take_back(c, 0);
    for (size_t i = 0; i < SETTINGS_N; i++) memcpy(c->set[i], &settings[i].first, 4);
    memset(c->name, 0, sizeof c->name);
    memset(c->response, 0, sizeof c->response);
    c->le_connecting = false;
}
static struct setting const *setting_of(uint16_t write) { for (size_t i = 0; i < SETTINGS_N; i++) if (settings[i].write == write) return &settings[i]; return NULL; }
static uint8_t *value_of(struct chip *c, uint16_t write) { return c->set[setting_of(write) - settings]; }

// An address of its own for each device. The second lowest bit says that it wasn't bought from anybody.
static void address(uint8_t out[6]) {
    uint64_t h = 0xcbf29ce484222325;
    for (const char *p = opt.run; *p; p++) h = (h ^ (uint8_t)*p) * 0x100000001b3;
    h ^= h >> 32;
    memcpy(out, &h, 5);
    out[5] = 0x02;  // the lowest byte comes first
}

static void answer(struct chip *c, int command, const uint8_t *p, size_t n) {
    uint8_t in[255] = {0}, out[255] = {0};  // a command that is too short has zeros at its end
    memcpy(in, p, n);
    switch (command) {
    case 0x0401:  // search: for in[3] times 1.28 s
        if (!in[3]) { status(c, command, 0x12); return; }
        take_back(c, INQUIRY_COMPLETE);
        status(c, command, OK);
        in_time(c, in[3] * 1.28, INQUIRY_COMPLETE, out, 1);
        return;
    case 0x0402: complete(c, command, take_back(c, INQUIRY_COMPLETE) ? OK : DISALLOWED, NULL, 0); return;
    case 0x0405: case 0x0419: {  // connect to a device, ask for its name: it doesn't answer in time
        bool connect = command == 0x0405;
        uint16_t slots;
        memcpy(&slots, value_of(c, 0x0c18), 2);
        status(c, command, OK);
        out[0] = PAGE_TIMEOUT;
        memcpy(out + (connect ? 3 : 1), in, 6);
        if (connect) out[9] = 1;
        in_time(c, slots * 0.000625, connect ? CONNECTION_COMPLETE : NAME_COMPLETE, out, connect ? 11 : 255);
        return;
    }
    case 0x0408: case 0x041a: {  // never mind
        int code = command == 0x0408 ? CONNECTION_COMPLETE : NAME_COMPLETE;
        bool was = take_back(c, code);
        complete(c, command, was ? OK : UNKNOWN_CONNECTION, in, 6);
        if (!was) return;
        out[0] = UNKNOWN_CONNECTION;
        memcpy(out + (code == CONNECTION_COMPLETE ? 3 : 1), in, 6);
        if (code == CONNECTION_COMPLETE) out[9] = 1;
        event(c, code, out, code == CONNECTION_COMPLETE ? 11 : 255);
        return;
    }
    case 0x200d:  // low energy: connect. It waits until it is told to stop.
        status(c, command, c->le_connecting ? DISALLOWED : OK);
        c->le_connecting = true;
        return;
    case 0x200e:
        complete(c, command, c->le_connecting ? OK : DISALLOWED, NULL, 0);
        if (!c->le_connecting) return;
        c->le_connecting = false;
        out[0] = 1; out[1] = UNKNOWN_CONNECTION;
        event(c, LE_META, out, 19);
        return;
    case 0x0c03: reset(c); complete(c, command, OK, NULL, 0); return;
    case 0x0c13: memcpy(c->name, in, sizeof c->name); complete(c, command, OK, NULL, 0); return;
    case 0x0c14: complete(c, command, OK, c->name, sizeof c->name); return;
    case 0x0c51: complete(c, command, OK, c->response, sizeof c->response); return;  // what a search by others would show
    case 0x0c52: memcpy(c->response, in, sizeof c->response); complete(c, command, OK, NULL, 0); return;
    case 0x0c57: arc4random_buf(out, 32); complete(c, command, OK, out, 32); return;  // for pairing by other ways than Bluetooth
    case 0x0c35: return;  // Android has read so many packets: the only command without an answer
    case 0x1002:
        for (size_t i = 0; i < sizeof fixed / sizeof *fixed; i++) out[fixed[i].octet] |= 1 << fixed[i].bit;
        for (size_t i = 0; i < sizeof others / sizeof *others; i++) out[others[i][0]] |= 1 << others[i][1];
        for (size_t i = 0; i < SETTINGS_N; i++) {
            int at = settings[i].octet * 8 + settings[i].bit;
            out[at / 8] |= 1 << at % 8;
            out[(at + 1) / 8] |= 1 << (at + 1) % 8;
        }
        complete(c, command, OK, out, 64);
        return;
    case 0x1004:  // features in pages: 0 the chip's, 1 what the host has switched on
        out[0] = in[0]; out[1] = 1;
        if (in[0] == 0) for (size_t i = 0; i < sizeof fixed / sizeof *fixed; i++) { if (fixed[i].command == 0x1003) memcpy(out + 2, fixed[i].with, 8); }
        if (in[0] == 1) out[2] = (uint8_t)((value_of(c, 0x0c56)[0] & 1) | (value_of(c, 0x0c6d)[0] & 1) << 1 | (value_of(c, 0x0c6d)[1] & 1) << 2 | (value_of(c, 0x0c7a)[0] & 1) << 3);
        complete(c, command, in[0] > 1 ? 0x12 : OK, out, 10);
        return;
    case 0x1009: address(out); complete(c, command, OK, out, 6); return;
    case 0x1408: complete(c, command, UNKNOWN_CONNECTION, in, 3); return;  // how long a connection's key is. Android 12 insists that we know it
    case 0x2018: arc4random_buf(out, 8); complete(c, command, OK, out, 8); return;
    }
    for (size_t i = 0; i < sizeof fixed / sizeof *fixed; i++) if (fixed[i].command == command) { complete(c, command, OK, fixed[i].with, fixed[i].size); return; }
    for (size_t i = 0; i < SETTINGS_N; i++) {
        if (settings[i].read == command) { complete(c, command, OK, c->set[i], settings[i].size); return; }
        if (settings[i].write == command) { memcpy(c->set[i], in, settings[i].size); complete(c, command, OK, NULL, 0); return; }
    }
    if (me->trace) note("bluetooth: unknown command %#06x, %zu bytes", command, n);
    complete(c, command, UNKNOWN_COMMAND, NULL, 0);
}

// ---- the socket ------------------------------------------------------------------------------------

long bluetooth_open(int protocol, uint64_t flags) {
    if (protocol != 1) return -93;  // only the way to the chip; Android does the rest itself
    int s[2], big = 1 << 16;
    if (socketpair(AF_UNIX, SOCK_DGRAM, 0, s) < 0) return err(-1);
    struct chip *c = keep_new(sizeof *c);
    c->out = fcntl(s[1], F_DUPFD_CLOEXEC, HIGH_FILES);
    c->channel = -1;
    close(s[1]);
    setsockopt(s[0], SOL_SOCKET, SO_RCVBUF, &big, sizeof big);
    if (flags & 04000) fcntl(s[0], F_SETFL, O_NONBLOCK);
    fcntl(c->out, F_SETFL, O_NONBLOCK);
    reset(c);
    return file_add(s[0], FILE_BLUETOOTH, flags, c) ? s[0] : -24;
}
void bluetooth_close(void *data) {
    struct chip *c = data;
    take_back(c, 0);
    close(c->out);
    keep_free(c);
}
long bluetooth_bind(struct file *f, const uint16_t *to, uint64_t len) {  // family, which chip, channel
    if (len < 6 || to[0] != 31) return -22;
    if (to[2] == 1 && to[1]) return -19;
    if (to[2] != 1 && to[2] != 3) return -22;
    ((struct chip *)f->data)->channel = to[2];
    return 0;
}
long bluetooth_write(struct file *f, const uint8_t *p, uint64_t len) {
    struct chip *c = f->data;
    if (c->channel == 3) {  // command, which chip, length of the rest
        uint16_t q[3];
        if (len < 6) return -22;
        memcpy(q, p, 6);
        uint16_t list[] = {1, 0xffff, 7, q[0], 0x0100, 0, 0};  // done: this command, status 0, one chip, number 0
        if (q[0] == 3) write(c->out, list, 13);
        else { uint16_t no[] = {2, q[1], 3, q[0], 1}; write(c->out, no, 9); }  // status 1: we don't know that command
        return (long)len;
    }
    if (c->channel != 1) return -107;
    if (len >= 4 && p[0] == COMMAND && len >= 4u + p[3]) {
        if (me->trace) note("bluetooth: command %#06x, %d bytes", p[1] | p[2] << 8, p[3]);
        answer(c, p[1] | p[2] << 8, p + 4, p[3]);
    }
    return (long)len;  // there is no connection that data could belong to
}
