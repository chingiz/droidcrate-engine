// Android's name server, 10.0.2.3 (see fill_ipconfig in boot.c). It hands every question to macOS's own resolver: only that
// one knows the rules of the network, for example the servers of a VPN and which names are for them. A VPN may also forbid
// other programs to ask a name server at all. It runs in the process of `boot`, for as long as Android does.
//
// macOS doesn't tell a name that doesn't exist from one without such a record, so both get an empty answer here. For
// Android's apps that is the same: "unknown host".
#include <arpa/inet.h>
#include <dns_sd.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#include "world.h"

#define WAIT 12         // seconds; Android itself asks again after 5
#define WAIT_NEAR 3     // for names of devices nearby (.local): if there is none, nobody says so
#define MAX_WAITING 400
#define HEAD 12
enum { FAILED = 2, NO_SUCH_NAME = 3, NOT_HERE = 4 };

struct answer {
    uint8_t *out;
    size_t len, room;
    uint16_t type, count;
    int code;
    bool done, cut;     // cut: it didn't all fit, so ask again by TCP
};

static uint16_t get16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }
static void put16(uint8_t *p, unsigned v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }

// A name in a message is a list of labels with their lengths; macOS wants it as text, with "\" before what isn't a plain letter.
static size_t name_text(const uint8_t *m, size_t at, size_t n, char out[kDNSServiceMaxDomainName]) {  // where it ends, 0: broken
    size_t k = 0, labels = 0;
    while (at < n && m[at]) {
        size_t len = m[at++];
        if (len > 63 || at + len >= n || (labels += len + 1) > 254) return 0;
        for (size_t i = 0; i < len; i++, at++) {
            uint8_t c = m[at];
            if (c == '.' || c == '\\') { out[k++] = '\\'; out[k++] = (char)c; }
            else if (c > ' ' && c < 0x7f) out[k++] = (char)c;
            else k += (size_t)snprintf(out + k, 5, "\\%03d", c);
        }
        out[k++] = '.';
    }
    if (!k) out[k++] = '.';
    out[k] = 0;
    return at < n ? at + 1 : 0;
}
static size_t name_bytes(const char *s, uint8_t out[256]) {  // its length, 0: broken
    size_t k = 0;
    while (*s && strcmp(s, ".")) {
        size_t at = k++;
        for (; *s && *s != '.'; s++) {
            if (k > 253) return 0;
            if (*s == '\\' && s[1] >= '0' && s[1] <= '9' && s[2] && s[3]) { out[k++] = (uint8_t)((s[1] - '0') * 100 + (s[2] - '0') * 10 + s[3] - '0'); s += 3; }
            else if (*s == '\\' && s[1]) out[k++] = (uint8_t)*++s;
            else out[k++] = (uint8_t)*s;
        }
        if (k - at - 1 > 63 || k - at == 1) return 0;
        out[at] = (uint8_t)(k - at - 1);
        if (*s) s++;
    }
    out[k++] = 0;
    return k;
}

static void got(DNSServiceRef ref, DNSServiceFlags flags, uint32_t card, DNSServiceErrorType e, const char *name, uint16_t type, uint16_t class, uint16_t len, const void *data, uint32_t ttl, void *to) {
    struct answer *a = to;
    if (a->done) return;
    if (e) {
        a->code = e == kDNSServiceErr_NoSuchRecord ? 0 : e == kDNSServiceErr_NoSuchName ? NO_SUCH_NAME : FAILED;
        a->done = true;
        return;
    }
    if (!(flags & kDNSServiceFlagsAdd)) return;
    uint8_t owner[256], *p = a->out + a->len;
    size_t n = name_bytes(name, owner);
    if (n && a->len + n + 10 + len <= a->room) {
        memcpy(p, owner, n);
        p += n;
        put16(p, type);
        put16(p + 2, class);
        put16(p + 4, ttl >> 16);
        put16(p + 6, ttl);
        put16(p + 8, len);
        memcpy(p + 10, data, len);
        a->len += n + 10 + len;
        a->count++;
    } else {
        a->cut = true;
    }
    a->done = type == a->type && !(flags & kDNSServiceFlagsMoreComing);  // another type is a step on the way: CNAME
}

static double now(void) { return (double)clock_gettime_nsec_np(CLOCK_MONOTONIC) / 1e9; }

// `out` has 64 KB. The length of the answer, 0: none.
static size_t answer(const uint8_t *q, size_t n, uint8_t *out, bool tcp) {
    char name[kDNSServiceMaxDomainName];
    if (n < HEAD || q[2] & 0x80) return 0;
    size_t end = get16(q + 4) == 1 ? name_text(q, HEAD, n, name) : 0;
    if (!end || end + 4 > n) return 0;
    uint16_t type = get16(q + end), class = get16(q + end + 2), more = get16(q + 10);
    end += 4;
    size_t room = tcp ? 65535 : 512;
    if (!tcp && more && !get16(q + 6) && !get16(q + 8) && end + 11 <= n && !q[end] && get16(q + end + 1) == 41 && get16(q + end + 3) > room) room = get16(q + end + 3);  // EDNS: it takes more
    memcpy(out, q, end);
    memset(out + 6, 0, 6);
    size_t len = strlen(name);
    bool near = len > 7 && !strcasecmp(name + len - 7, ".local.");
    struct answer a = {.out = out, .len = end, .room = room, .type = type, .code = near ? 0 : FAILED};
    DNSServiceRef ref;
    if (q[2] & 0x78 || class != 1 || !type || (type >= 249 && type <= 255) || type == 41) {
        a.code = NOT_HERE;
    } else if (!DNSServiceQueryRecord(&ref, kDNSServiceFlagsReturnIntermediates, 0, name, type, class, got, &a)) {
        for (double until = now() + (near ? WAIT_NEAR : WAIT), left; !a.done && (left = until - now()) > 0;) {
            struct pollfd p = {DNSServiceRefSockFD(ref), POLLIN, 0};
            if (poll(&p, 1, (int)(left * 1000) + 1) > 0 && DNSServiceProcessResult(ref)) break;
        }
        DNSServiceRefDeallocate(ref);
        if (a.count && a.code == FAILED) a.code = 0;
    }
    out[2] = (uint8_t)(0x80 | (q[2] & 0x79) | (a.cut ? 2 : 0));
    out[3] = (uint8_t)(0x80 | a.code);
    put16(out + 6, a.count);
    return a.len;
}

// ---- who asks ------------------------------------------------------------------------------------

struct asked { int fd; struct sockaddr_in from; size_t len; uint8_t q[1500]; };
static _Atomic int waiting;

static void run(void *(*what)(void *), void *with, int fd) {  // each question has a thread, because macOS may take seconds
    pthread_t t;
    if (++waiting <= MAX_WAITING && !pthread_create(&t, NULL, what, with)) { pthread_detach(t); return; }
    waiting--;
    free(with);
    if (fd >= 0) close(fd);
}
static void *one_udp(void *arg) {
    struct asked *a = arg;
    uint8_t *out = malloc(65536);
    size_t n = out ? answer(a->q, a->len, out, false) : 0;
    if (n) sendto(a->fd, out, n, 0, (struct sockaddr *)&a->from, sizeof a->from);
    free(out);
    free(a);
    waiting--;
    return NULL;
}
static bool all(int fd, uint8_t *to, size_t n) {
    for (ssize_t r; n; to += r, n -= (size_t)r) if ((r = recv(fd, to, n, 0)) <= 0) return false;
    return true;
}
static void *one_tcp(void *arg) {
    struct asked *a = arg;
    uint8_t *out = malloc(65538), size[2];
    setsockopt(a->fd, SOL_SOCKET, SO_NOSIGPIPE, &(int){1}, 4);
    setsockopt(a->fd, SOL_SOCKET, SO_RCVTIMEO, &(struct timeval){30, 0}, sizeof(struct timeval));
    while (out && all(a->fd, size, 2) && get16(size) <= sizeof a->q && all(a->fd, a->q, get16(size))) {
        size_t n = answer(a->q, get16(size), out + 2, true);
        if (!n) break;
        put16(out, (unsigned)n);
        if (send(a->fd, out, n + 2, 0) != (ssize_t)n + 2) break;
    }
    close(a->fd);
    free(out);
    free(a);
    waiting--;
    return NULL;
}
static void *udp(void *arg) {
    int fd = (int)(intptr_t)arg;
    for (;;) {
        struct asked *a = malloc(sizeof *a);
        if (!a) { sleep(1); continue; }
        socklen_t n = sizeof a->from;
        ssize_t r = recvfrom(fd, a->q, sizeof a->q, 0, (struct sockaddr *)&a->from, &n);
        if (r <= 0) { free(a); continue; }
        a->fd = fd;
        a->len = (size_t)r;
        run(one_udp, a, -1);
    }
}
static void *tcp(void *arg) {
    int fd = (int)(intptr_t)arg;
    for (;;) {
        int c = accept(fd, NULL, NULL);
        if (c < 0) { usleep(10000); continue; }
        fcntl(c, F_SETFD, FD_CLOEXEC);
        struct asked *a = malloc(sizeof *a);
        if (!a) { close(c); continue; }
        a->fd = c;
        run(one_tcp, a, c);
    }
}

void names_start(void) {
    struct sockaddr_in at = {.sin_len = sizeof at, .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    int t = -1, u = -1;
    for (int i = 0; i < 50; i++) {  // the same port for both kinds
        t = socket(AF_INET, SOCK_STREAM, 0);
        u = socket(AF_INET, SOCK_DGRAM, 0);
        at.sin_port = 0;
        if (t >= 0 && u >= 0 && !bind(t, (struct sockaddr *)&at, sizeof at) && !getsockname(t, (struct sockaddr *)&at, &(socklen_t){sizeof at})
            && !bind(u, (struct sockaddr *)&at, sizeof at) && !listen(t, 64)) goto open;
        close(t);
        close(u);
    }
    note("no port for Android's name server: it asks the first one in /etc/resolv.conf instead");
    return;
open:
    fcntl(t, F_SETFD, FD_CLOEXEC);  // a restart of Android begins with execv
    fcntl(u, F_SETFD, FD_CLOEXEC);
    sigset_t every, before;  // signals are for the main thread, see boot()
    sigfillset(&every);
    pthread_sigmask(SIG_SETMASK, &every, &before);
    pthread_t a, b;
    if (!pthread_create(&a, NULL, udp, (void *)(intptr_t)u) && !pthread_create(&b, NULL, tcp, (void *)(intptr_t)t)) world->name_port = at.sin_port;
    pthread_sigmask(SIG_SETMASK, &before, NULL);
}
