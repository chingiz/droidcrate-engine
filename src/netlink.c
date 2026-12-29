// Netlink: how Linux programs ask the kernel about networks and hear about changes.
//
// Android sees two interfaces: lo, and eth0, which stands for "whatever connection the Mac has". Requests
// are answered on the spot; news goes to every socket that listens, in all processes. A netlink socket is
// a Unix datagram socket with a file in the run folder, so that anybody can write to it.
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <sys/un.h>
#include <unistd.h>
#include "world.h"

int pthread_fchdir_np(int fd);

struct nl { int proto; uint32_t port, groups; char name[48]; };
struct nl_msg { uint32_t len; uint16_t type, flags; uint32_t seq, pid; };

static const char *folder(void) {
    static char path[1100];
    if (!*path) {
        char p[1100];
        snprintf(p, sizeof p, "%s/netlink", opt.run);
        mkdir(p, 0700);
        strlcpy(path, p, sizeof path);
    }
    return path;
}

// ---- sending to a socket ---------------------------------------------------------------------------

static long post(const char *name, uint32_t group, const void *data, uint32_t len) {
    static _Atomic int out = -1;
    if (out < 0) {
        int s = socket(AF_UNIX, SOCK_DGRAM, 0), big = 1 << 20, high = fcntl(s, F_DUPFD_CLOEXEC, HIGH_FILES);
        setsockopt(high, SOL_SOCKET, SO_SNDBUF, &big, sizeof big);
        close(s);
        int none = -1;
        if (!atomic_compare_exchange_strong(&out, &none, high)) close(high);
    }
    struct netlink_header h = {group, len};
    struct iovec v[2] = {{&h, sizeof h}, {(void *)data, len}};
    struct sockaddr_un u = {.sun_family = AF_UNIX};
    strlcpy(u.sun_path, name, sizeof u.sun_path);
    struct msghdr m = {.msg_name = &u, .msg_namelen = sizeof u, .msg_iov = v, .msg_iovlen = 2};
    int dir = open(folder(), O_RDONLY | O_CLOEXEC);
    pthread_fchdir_np(dir);
    ssize_t r = sendmsg(out, &m, 0x20000);  // MSG_NBIO. With MSG_DONTWAIT macOS also gives up if another thread is sending
    int e = errno;
    pthread_fchdir_np(-1);
    close(dir);
    errno = e;
    return r < 0 ? err(-1) : 0;
}
// News for everyone who listens to this kind
void netlink_broadcast(int proto, uint32_t group, const void *data, uint32_t len) {
    char start[16];
    int n = snprintf(start, sizeof start, "%d.g.", proto);
    DIR *d = opendir(folder());
    for (struct dirent *e; d && (e = readdir(d));) {
        if (strncmp(e->d_name, start, (size_t)n) || post(e->d_name, group, data, len) != -111) continue;
        char path[1200];
        snprintf(path, sizeof path, "%s/%s", folder(), e->d_name);
        unlink(path);
    }
    if (d) closedir(d);
}

// ---- messages about interfaces -----------------------------------------------------------------------

struct out { char b[8192]; uint32_t at, start; };
static void begin(struct out *o, uint16_t type, uint16_t flags, uint32_t seq, uint32_t pid, const void *head, uint32_t n) {
    o->start = o->at;
    struct nl_msg m = {0, type, flags, seq, pid};
    memcpy(o->b + o->at, &m, sizeof m);
    o->at += sizeof m;
    if (n) memcpy(o->b + o->at, head, n);
    o->at += (n + 3) & ~3u;
}
static void attr(struct out *o, uint16_t type, const void *data, uint16_t n) {
    uint16_t h[2] = {(uint16_t)(n + 4), type};
    memcpy(o->b + o->at, h, 4);
    memcpy(o->b + o->at + 4, data, n);
    o->at += (uint32_t)(n + 4 + 3) & ~3u;
}
static void done(struct out *o) { ((struct nl_msg *)(o->b + o->start))->len = o->at - o->start; }

static const uint8_t mac[2][6] = {{0}, {0x02, 0xdc, 0xda, 0x7e, 0x00, 0x01}};
static const char *const names[2] = {"lo", "eth0"};
static uint32_t flags_of(int i) {  // UP, BROADCAST/LOOPBACK, RUNNING, MULTICAST, LOWER_UP
    return i == 1 ? 0x10049 : world->net_down ? 0x1002 : 0x11043;
}
static void link_out(struct out *o, int i, uint16_t type, uint16_t flags, uint32_t seq, uint32_t pid) {
    struct { uint8_t family, pad; uint16_t type; int32_t index; uint32_t flags, change; } h = {0, 0, i == 1 ? 772 : 1, i, flags_of(i), 0xffffffff};
    uint32_t mtu = i == 1 ? 65536 : 1500, queue = 1000;
    uint8_t up = i == 1 ? 0 : world->net_down ? 2 : 6, carrier = !(i == 2 && world->net_down);
    begin(o, type, flags, seq, pid, &h, sizeof h);
    attr(o, 3, names[i - 1], (uint16_t)strlen(names[i - 1]) + 1);
    attr(o, 13, &queue, 4);
    attr(o, 16, &up, 1);
    attr(o, 4, &mtu, 4);
    attr(o, 33, &carrier, 1);
    attr(o, 1, mac[i - 1], 6);
    done(o);
}
static void address_out(struct out *o, int i, uint16_t type, uint16_t flags, uint32_t seq, uint32_t pid) {
    struct { uint8_t family, prefix, flags, scope; uint32_t index; } h = {2, i == 1 ? 8 : world->net_prefix, 0x80, i == 1 ? 254 : 0, (uint32_t)i};
    uint32_t a = i == 1 ? htonl(0x7f000001) : world->net_address, all = 0x80, times[4] = {~0u, ~0u, 0, 0}, wide = a | ~htonl(~0u << (32 - h.prefix));
    begin(o, type, flags, seq, pid, &h, sizeof h);
    attr(o, 1, &a, 4);
    attr(o, 2, &a, 4);
    if (i == 2) attr(o, 4, &wide, 4);
    attr(o, 3, names[i - 1], (uint16_t)strlen(names[i - 1]) + 1);
    attr(o, 8, &all, 4);
    attr(o, 6, times, 16);
    done(o);
}
static void tell_link(void) { struct out o = {0}; link_out(&o, 2, 16, 0, 0, 0); netlink_broadcast(0, 1, o.b, o.at); }
static void tell_address(bool gone) { struct out o = {0}; address_out(&o, 2, gone ? 21 : 20, 0, 0, 0); netlink_broadcast(0, 0x10, o.b, o.at); }

// The connection goes away or comes back
void network_set(bool up) {
    if (world->net_down == !up) return;
    world->net_down = !up;
    if (!up && world->net_address) tell_address(true);
    tell_link();
    if (up && world->net_address) tell_address(false);
}
static void address_set(uint32_t a, uint8_t prefix) {
    if (world->net_address && world->net_address != a) tell_address(true);
    world->net_address = a;
    world->net_prefix = prefix;
    if (a) tell_address(false);
}

// ---- requests ------------------------------------------------------------------------------------------

static const void *find_attr(const struct nl_msg *m, uint32_t head, uint16_t type, uint16_t *n) {
    const char *b = (const char *)m;
    for (uint32_t at = sizeof *m + head; at + 4 <= m->len;) {
        const uint16_t *h = (const void *)(b + at);
        if (h[0] < 4) break;
        if ((h[1] & 0x3fff) == type) { *n = h[0] - 4; return h + 2; }
        at += (h[0] + 3u) & ~3u;
    }
    return NULL;
}

// Is everything that rule `a` says also in `b`? Both start with the 12 bytes of a rule message, then attributes.
static bool rule_in(const uint8_t *a, uint32_t a_len, const uint8_t *b, uint32_t b_len) {
    if (a[0] != b[0]) return false;  // IPv4 or IPv6
    for (uint32_t at = 12; at + 4 <= a_len;) {
        const uint16_t *h = (const void *)(a + at);
        if (h[0] < 4 || at + h[0] > a_len) return false;
        bool found = false;
        for (uint32_t to = 12; to + 4 <= b_len && !found;) {
            const uint16_t *k = (const void *)(b + to);
            if (k[0] < 4) break;
            found = h[0] == k[0] && to + k[0] <= b_len && !memcmp(h, k, h[0]);
            to += (k[0] + 3u) & ~3u;
        }
        if (!found) return false;
        at += (h[0] + 3u) & ~3u;
    }
    return true;
}
static int rule_change(const struct nl_msg *m) {
    const uint8_t *body = (const void *)(m + 1);
    uint32_t len = m->len - (uint32_t)sizeof *m, i = 0;
    if (m->len < sizeof *m + 12 || len > sizeof world->rules->body) return -22;
    world_lock();
    int r = 0;
    if (m->type == 32) {
        while (i < world->rules_n && !(world->rules[i].len == len && rule_in(body, len, world->rules[i].body, len))) i++;
        if (i < world->rules_n && m->flags & 0x200) r = -17;
        else if (world->rules_n == MAX_RULES) r = -12;
        else { struct rule *n = &world->rules[world->rules_n++]; n->len = (uint16_t)len; memcpy(n->body, body, len); }
    } else {
        while (i < world->rules_n && !rule_in(body, len, world->rules[i].body, world->rules[i].len)) i++;
        if (i == world->rules_n) r = -2;
        else world->rules[i] = world->rules[--world->rules_n];
    }
    world_unlock();
    return r;
}

static void request(struct nl *l, const struct nl_msg *m) {
    struct out o = {0};
    bool dump = (m->flags & 0x300) == 0x300;
    int error = 0;
    uint16_t n;
    if (l->proto == 0) {
        const uint8_t *body = (const uint8_t *)(m + 1);
        uint16_t more = dump ? 2 : 0;
        switch (m->type) {
        case 18: {  // which links are there
            int32_t want = m->len >= sizeof *m + 16 ? ((const int32_t *)body)[1] : 0;
            const char *name = find_attr(m, 16, 3, &n);
            if (!dump && name) want = !strcmp(name, "lo") ? 1 : !strcmp(name, "eth0") ? 2 : -1;
            for (int i = 1; i <= 2; i++) if (dump || want == i) link_out(&o, i, 16, more, m->seq, l->port);
            if (!dump && !o.at) error = -19;
            break;
        }
        case 16: case 19: {  // change a link
            const uint32_t *h = (const void *)body;
            if (m->len >= sizeof *m + 16 && h[1] == 2 && h[3] & 1) network_set(h[2] & 1);
            break;
        }
        case 22:
            if (m->len > sizeof *m && body[0] == 10) break;  // no IPv6 addresses
            address_out(&o, 1, 20, more, m->seq, l->port);
            if (world->net_address && !world->net_down) address_out(&o, 2, 20, more, m->seq, l->port);
            break;
        case 20: case 21: {
            const uint32_t *a = find_attr(m, 8, 2, &n);
            if (body[0] == 2 && a && ((const uint32_t *)body)[1] == 2) address_set(m->type == 20 ? *a : 0, body[1]);
            break;
        }
        case 24: case 25:  // a new route, or one less: listeners want to know
            netlink_broadcast(0, 0x40, m, m->len);
            break;
        case 26: case 30: case 34: break;  // routes, neighbours, rules: none
        case 32: case 33: error = rule_change(m); break;
        }
    }
    if (dump) {
        int32_t zero = 0;
        begin(&o, 3, 2, m->seq, l->port, &zero, 4);
        done(&o);
    } else if (error || m->flags & 4) {
        struct { int32_t error; struct nl_msg m; } e = {error, *m};
        begin(&o, 2, 0, m->seq, l->port, &e, sizeof e);
        done(&o);
    }
    if (o.at) post(l->name, 0, o.b, o.at);
}

long netlink_send(struct file *f, const struct iovec *v, uint64_t count) {
    char b[65536];
    size_t n = 0;
    for (uint64_t i = 0; i < count && n + v[i].iov_len <= sizeof b; n += v[i++].iov_len) memcpy(b + n, v[i].iov_base, v[i].iov_len);
    struct nl *l = f->data;
    for (size_t at = 0; l->proto >= 0 && at + sizeof(struct nl_msg) <= n;) {
        const struct nl_msg *m = (const void *)(b + at);
        if (m->len < sizeof *m || at + m->len > n) break;
        request(l, m);
        at += (m->len + 3u) & ~3u;
    }
    return (long)n;
}

// ---- the socket ------------------------------------------------------------------------------------------

long netlink_open(int proto, uint64_t flags) {
    static _Atomic uint32_t count;
    int fd = socket(AF_UNIX, SOCK_DGRAM, 0), big = 1 << 20;
    if (fd < 0) return err(-1);
    setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &big, sizeof big);
    struct nl *l = keep_new(sizeof *l);
    l->proto = proto;
    uint32_t k = count++;
    l->port = k ? (uint32_t)getpid() + (k << 22) : (uint32_t)pid_in(getpid());
    snprintf(l->name, sizeof l->name, "%d.s.%d.%u.%08x", proto, getpid(), k, arc4random());
    struct sockaddr_un u = {.sun_family = AF_UNIX};
    strlcpy(u.sun_path, l->name, sizeof u.sun_path);
    int dir = open(folder(), O_RDONLY | O_CLOEXEC);
    pthread_fchdir_np(dir);
    int r = bind(fd, (struct sockaddr *)&u, sizeof u);
    pthread_fchdir_np(-1);
    close(dir);
    if (r < 0) { long e = err(-1); close(fd); keep_free(l); return e; }
    fcntl(fd, F_SETFL, flags & 04000 ? O_NONBLOCK : 0);
    return file_add(fd, FILE_NETLINK, flags, l) ? fd : -24;
}
void netlink_close(void *data) {
    struct nl *l = data;
    char path[1200];
    snprintf(path, sizeof path, "%s/%s", folder(), l->name);
    if (strstr(l->name, ".s.") || strstr(l->name, ".g.")) unlink(path);
    keep_free(l);
}
static void listens(struct nl *l) {
    char from[1200], to[1200], name[48];
    if (strstr(l->name, ".g.")) return;
    strlcpy(name, l->name, sizeof name);
    strstr(name, ".s.")[1] = 'g';
    snprintf(from, sizeof from, "%s/%s", folder(), l->name);
    snprintf(to, sizeof to, "%s/%s", folder(), name);
    if (!rename(from, to)) strlcpy(l->name, name, sizeof l->name);
}
struct address { uint16_t family, pad; uint32_t port, groups; };
long netlink_bind(struct file *f, const void *a, uint64_t len) {
    struct nl *l = f->data;
    const struct address *w = a;
    if (len < sizeof *w) return -22;
    if (w->port) l->port = w->port;
    l->groups |= w->groups;
    if (l->groups) listens(l);
    return 0;
}
long netlink_option(struct file *f, int level, int name, const void *v, uint64_t len) {
    if (level == 270 && name == 1) { ((struct nl *)f->data)->groups |= 1; listens(f->data); }  // join a group
    return 0;
}
long netlink_name(struct file *f, void *out, uint32_t *len) {
    struct nl *l = f->data;
    struct address w = {16, 0, l->port, l->groups};
    memcpy(out, &w, *len < sizeof w ? *len : sizeof w);
    *len = sizeof w;
    return 0;
}
void netlink_from(uint32_t group, void *out, uint32_t *len) {
    struct address w = {16, 0, 0, group};
    if (out) memcpy(out, &w, *len < sizeof w ? *len : sizeof w);
    *len = out ? sizeof w : 0;
}

// ---- the older way to ask: ioctl on any socket -------------------------------------------------------------

struct ifreq_ { char name[16]; union { struct { uint16_t family, port; uint32_t v4; uint8_t rest[8]; } a; int32_t n; int16_t flags; char other[24]; }; };
long net_ioctl(uint32_t cmd, uint64_t arg) {
    if (cmd < 0x8900 || cmd > 0x89ff) return -1000;
    struct ifreq_ *q = (void *)arg;
    if (cmd == 0x8912) {  // SIOCGIFCONF
        struct { int32_t len; int32_t pad; struct ifreq_ *list; } *c = (void *)arg;
        _Static_assert(sizeof(struct ifreq_) == 40, "ifreq");
        int count = 1 + (world->net_address && !world->net_down);
        if (c->list) {
            if (c->len < count * 40) count = c->len / 40;
            for (int i = 0; i < count; i++) {
                memset(&c->list[i], 0, 40);
                strlcpy(c->list[i].name, names[i], 16);
                c->list[i].a.family = 2;
                c->list[i].a.v4 = i ? world->net_address : htonl(0x7f000001);
            }
        }
        c->len = count * 40;
        return 0;
    }
    if (cmd == 0x8910) {  // SIOCGIFNAME
        if (q->n < 1 || q->n > 2) return -19;
        strlcpy(q->name, names[q->n - 1], 16);
        return 0;
    }
    int i = !strncmp(q->name, "lo", 16) ? 1 : !strncmp(q->name, "eth0", 16) ? 2 : 0;
    if (!i) return -19;
    uint32_t mask = htonl(~0u << (32 - (i == 1 ? 8 : world->net_prefix ? world->net_prefix : 24)));
    switch (cmd) {
    case 0x8913: q->flags = (int16_t)flags_of(i); return 0;
    case 0x8914: if (i == 2) network_set(q->flags & 1); return 0;
    case 0x8915: if (i == 2 && !world->net_address) return -99; memset(&q->a, 0, 16); q->a.family = 2; q->a.v4 = i == 1 ? htonl(0x7f000001) : world->net_address; return 0;
    case 0x8916: if (i == 2) address_set(q->a.v4, world->net_prefix ? world->net_prefix : 24); return 0;
    case 0x891b: memset(&q->a, 0, 16); q->a.family = 2; q->a.v4 = mask; return 0;
    case 0x891c: if (i == 2) { world->net_prefix = (uint8_t)__builtin_popcount(q->a.v4); if (world->net_address) tell_address(false); } return 0;
    case 0x8919: memset(&q->a, 0, 16); q->a.family = 2; q->a.v4 = world->net_address | ~mask; return 0;
    case 0x8921: q->n = i == 1 ? 65536 : 1500; return 0;
    case 0x8927: memset(&q->a, 0, 16); q->a.family = i == 1 ? 772 : 1; memcpy((char *)&q->a + 2, mac[i - 1], 6); return 0;
    case 0x8933: q->n = i; return 0;
    case 0x8942: q->n = 1000; return 0;
    case 0x8922: case 0x8924: case 0x8931: case 0x8932: case 0x891a: case 0x890b: case 0x890c: return 0;
    }
    return -95;
}
