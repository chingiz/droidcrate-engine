// Sockets. Addresses, options and flags have other numbers here than on Linux, and three things don't exist:
//
// - Unix sockets with SOCK_SEQPACKET. We use a stream in which every message is a record of its own (a
//   control part, even an empty one, keeps macOS from joining records) and starts with a small header.
// - Who sent a message, for Unix datagrams. The same header says it.
// - Names that aren't files ("abstract" ones). Those are files in the run folder.
//
// A Unix socket is bound under a name that spells the Android path, then moved to where it belongs, so
// getsockname still knows the path. Names are given relative to a folder: macOS allows only 104 bytes.
#include <time.h>
#include <errno.h>
#include <fcntl.h>
#include <libproc.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <sys/un.h>
#include <unistd.h>
#include "world.h"

int pthread_fchdir_np(int fd);

#define L_CLOEXEC 02000000
#define L_NONBLOCK 04000
#define PACKET_ROOM 65600               // free space a sender waits for; also how we recognize such a socket later
#define PACKET_MAX (PACKET_ROOM - 16)
enum { SEQUENCE = 1, DATAGRAM };

struct packet_header { uint32_t len; int32_t pid; uint32_t uid, gid; };
struct cred { int32_t pid; uint32_t uid, gid; };
// SO_PASSCRED: kept in the socket itself, as an option that has no effect here, so that it goes along to other processes.
static bool wants_cred(int fd) { int v = 0; socklen_t n = sizeof v; return !getsockopt(fd, SOL_SOCKET, SO_DEBUG, &v, &n) && v; }

static int kind_of(int fd) { struct file *f = file_at((uint64_t)fd); return f && f->kind == FILE_PACKET ? (int)(intptr_t)f->data : 0; }

static void prepare(int fd, int kind) {
    int on = 1, room = PACKET_ROOM, big = 1 << 20;
    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof on);
    if (!kind) return;
    setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &big, sizeof big);
    setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &big, sizeof big);
    if (kind == SEQUENCE) setsockopt(fd, SOL_SOCKET, SO_SNDLOWAT, &room, sizeof room);
}
static int finish(int fd, int kind, uint64_t flags) {
    prepare(fd, kind);
    fcntl(fd, F_SETFD, flags & L_CLOEXEC ? FD_CLOEXEC : 0);
    fcntl(fd, F_SETFL, flags & L_NONBLOCK ? O_NONBLOCK : 0);
    if (kind && !file_add(fd, FILE_PACKET, flags, (void *)(intptr_t)kind)) return -24;
    return fd;
}
// A socket from another process or from before execve
void socket_adopt(int fd) {
    struct sockaddr_un u = {0};
    socklen_t n = sizeof u;
    int type = 0, room = 0;
    if (file_at((uint64_t)fd) || getsockname(fd, (struct sockaddr *)&u, &n) < 0 || u.sun_family != AF_UNIX) return;
    n = sizeof type;
    getsockopt(fd, SOL_SOCKET, SO_TYPE, &type, &n);
    n = sizeof room;
    getsockopt(fd, SOL_SOCKET, SO_SNDLOWAT, &room, &n);
    int kind = type == SOCK_DGRAM ? DATAGRAM : room == PACKET_ROOM ? SEQUENCE : 0;
    if (!kind) return;
    int cloexec = fcntl(fd, F_GETFD);
    file_add(fd, FILE_PACKET, cloexec & FD_CLOEXEC ? L_CLOEXEC : 0, (void *)(intptr_t)kind);
}

// ---- names of Unix sockets -------------------------------------------------------------------------

struct linux_un { uint16_t family; char path[108]; };
static const char *run_sockets(void) {
    static char path[1100];
    if (!*path) {
        char p[1100];
        snprintf(p, sizeof p, "%s/sockets", opt.run);
        mkdir(p, 0700);
        strlcpy(path, p, sizeof path);
    }
    return path;
}
// The name as one file name: '@' for abstract ones, '=' for paths, and no '/' in it
static void spell(const struct linux_un *u, size_t len, char out[104]) {
    bool abstract = !u->path[0];
    const char *s = abstract ? u->path + 1 : u->path;
    size_t n = abstract ? len - 3 : strnlen(s, len - 2);
    out[0] = abstract ? '@' : '=';
    for (size_t i = 0; i < n && i < 102; i++) out[1 + i] = s[i] == '/' ? '|' : s[i] ? s[i] : '\1';
    out[n < 102 ? n + 1 : 103] = 0;
}
static socklen_t unspell(const char *name, struct linux_un *u) {
    memset(u, 0, sizeof *u);
    u->family = 1;
    size_t n = strnlen(name, 104);
    if (!n) return 2;
    char *out = u->path + (name[0] == '@');
    for (size_t i = 1; i < n; i++) out[i - 1] = name[i] == '|' ? '/' : name[i] == '\1' ? 0 : name[i];
    return (socklen_t)(2 + (name[0] == '@') + n - 1 + (name[0] != '@'));
}

// Run a call with this thread's current folder elsewhere
static int with_folder(const char *folder, int fd, const char *name, int (*call)(int, const struct sockaddr *, socklen_t)) {
    struct sockaddr_un u = {.sun_family = AF_UNIX};
    int dir = open(folder, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dir < 0) return -1;
    strlcpy(u.sun_path, name, sizeof u.sun_path);
    u.sun_len = (uint8_t)SUN_LEN(&u);
    int r = pthread_fchdir_np(dir);
    if (!r) r = call(fd, (struct sockaddr *)&u, (socklen_t)(sizeof u - sizeof u.sun_path + strlen(u.sun_path) + 1));
    int e = errno;
    pthread_fchdir_np(-1);
    close(dir);
    errno = e;
    return r;
}

// The file says what kind of socket it is, because macOS can't tell our packets from a stream.
static void remember_kind(const char *host, int fd, mode_t mode) {
    owner_new(-1, host, mode, false);
    if (kind_of(fd) != SEQUENCE) return;
    struct stat s;
    struct owner o;
    if (lstat(host, &s) < 0) return;
    owner_get(&s, &o);
    o.mode = mode | (o.mode & S_IFMT);
    o.packets = true;
    owner_set(-1, host, &o);
}
static long unix_connect(int fd, const char *folder, const char *name) {
    char host[1200];
    struct stat s;
    struct owner o;
    snprintf(host, sizeof host, "%s/%s", folder, name);
    if (lstat(host, &s) < 0) return err(-1);
    owner_get(&s, &o);
    if (S_ISSOCK(s.st_mode) && me->uid[3] && *name != '@' && !owner_allows(&o, me->uid[3], 2)) return -13;
    if (S_ISSOCK(s.st_mode) && (kind_of(fd) == SEQUENCE) != o.packets) {
        return -91;
    }
    long r = err(with_folder(folder, fd, name, connect));
    return r == -88 ? -111 : r;  // not a socket
}

static long unix_bind(int fd, const struct linux_un *u, size_t len) {
    char name[104], from[1300];
    if (len <= 2) return -22;
    spell(u, len, name);
    const char *folder = run_sockets();
    snprintf(from, sizeof from, "%s/%s", folder, name);
    if (u->path[0]) {
        struct place p;
        char path[109] = "";
        memcpy(path, u->path, len - 2 < 108 ? len - 2 : 108);
        int r = path_find(-100, path, P_NOFOLLOW, &p);
        if (r < 0) return r;
        if (!access(p.host, F_OK)) return -98;
        unlink(from);
        if (with_folder(folder, fd, name, bind) < 0) return err(-1);
        if (rename(from, p.host) < 0) { long e = err(-1); unlink(from); return e; }
        remember_kind(p.host, fd, 0777 & ~me->umask);
        return 0;
    }
    for (int i = 0; i < 2; i++) {
        if (!with_folder(folder, fd, name, bind)) { remember_kind(from, fd, 0777); return 0; }
        if (errno != EADDRINUSE) return err(-1);
        // Left over from a process that is gone? Asked with the wrong type, so that the owner doesn't notice.
        int type = 0, probe;
        socklen_t n = sizeof type;
        getsockopt(fd, SOL_SOCKET, SO_TYPE, &type, &n);
        probe = socket(AF_UNIX, type == SOCK_STREAM ? SOCK_DGRAM : SOCK_STREAM, 0);
        int r = with_folder(folder, probe, name, connect), e = errno;
        close(probe);
        if (r == 0 || e != ECONNREFUSED) return -98;
        unlink(from);
    }
    return -98;
}

// The folder and file name of a Unix address
static long unix_find(const struct linux_un *u, size_t len, char folder[1024], char name[104]) {
    if (len <= 2) return -22;
    if (!u->path[0]) { spell(u, len, name); strlcpy(folder, run_sockets(), 1024); return 0; }
    struct place p;
    char path[109] = "";
    memcpy(path, u->path, len - 2 < 108 ? len - 2 : 108);
    int r = path_find(-100, path, 0, &p);
    if (r < 0) return r;
    char *cut = strrchr(p.host, '/');
    if (strlen(cut + 1) > 103) return -36;
    strlcpy(name, cut + 1, 104);
    *cut = 0;
    strlcpy(folder, p.host, 1024);
    return 0;
}
static uint64_t socket_id(int fd);
static int sendmsg_to(int fd, const struct sockaddr *a, socklen_t n);  // with_folder's way to send
static _Thread_local struct msghdr *pending_msg;
static _Thread_local int pending_flags;
static _Thread_local ssize_t pending_sent;
static int sendmsg_to(int fd, const struct sockaddr *a, socklen_t n) {
    pending_msg->msg_name = (void *)a;
    pending_msg->msg_namelen = n;
    pending_sent = sendmsg(fd, pending_msg, pending_flags);
    pending_msg->msg_name = NULL;
    return pending_sent < 0 ? -1 : 0;
}

// ---- other addresses -------------------------------------------------------------------------------

static int family_in(int f) { return f == 10 ? AF_INET6 : f == 2 ? AF_INET : f == 1 ? AF_UNIX : f == 0 ? AF_UNSPEC : -1; }
// Android asks its name server at DNS_AT, and names.c answers. Without `boot` there is none: then it's the Mac's first one.
#define DNS_AT 0x0302000au  // 10.0.2.3
static uint32_t name_server(void) {
    static _Atomic uint32_t last;
    static _Atomic long checked;
    long now = (long)time(NULL);
    if (now == checked) return last;
    FILE *f = fopen("/etc/resolv.conf", "r");
    char line[256], ip[64];
    struct in_addr a = {0};
    while (f && !a.s_addr && fgets(line, sizeof line, f)) if (sscanf(line, "nameserver %63s", ip) == 1 && inet_pton(AF_INET, ip, &a) != 1) a.s_addr = 0;
    if (f) fclose(f);
    last = a.s_addr;
    checked = now;
    return a.s_addr;
}
static bool is_local(const struct sockaddr_storage *a) {
    const uint8_t *six = ((const struct sockaddr_in6 *)a)->sin6_addr.s6_addr, *four = (const uint8_t *)&((const struct sockaddr_in *)a)->sin_addr;
    static const uint8_t mapped[12] = {[10] = 0xff, [11] = 0xff};
    if (a->ss_family == AF_INET6) { if (memcmp(six, mapped, 12)) return !memcmp(six, mapped, 10) && !six[10]; four = six + 12; }
    return !*four || *four == 127;
}
static long inet_in(const void *a, uint64_t len, struct sockaddr_storage *o, socklen_t *n) {
    uint16_t f = len >= 2 ? *(const uint16_t *)a : 0;
    *n = f == 10 ? sizeof(struct sockaddr_in6) : f == 2 ? sizeof(struct sockaddr_in) : 0;
    if (f == 0) { memset(o, 0, sizeof *o); o->ss_len = 16; *n = 16; return 0; }
    if (!*n) return -97;
    if (len < (f == 10 ? 24 : 16)) return -22;
    memset(o, 0, sizeof *o);
    memcpy(o, a, len < *n ? len : *n);
    o->ss_len = (uint8_t)*n;
    o->ss_family = (uint8_t)family_in(f);
    if (world->net_down && !is_local(o)) return -101;
    struct sockaddr_in *i = (void *)o;
    struct sockaddr_in6 *six = (void *)o;
    uint32_t *four = f == 2 ? &i->sin_addr.s_addr : IN6_IS_ADDR_V4MAPPED(&six->sin6_addr) ? &six->sin6_addr.__u6_addr.__u6_addr32[3] : NULL;  // Java's sockets are all IPv6
    if (!four) return 0;
    if (*four == DNS_AT && world->name_port) {  // the rest of its ports, too: that address may be somebody else's on the Mac's network
        *four = htonl(INADDR_LOOPBACK);
        if (i->sin_port == htons(53)) i->sin_port = world->name_port;
    } else if (*four == DNS_AT && i->sin_port == htons(53)) {
        *four = name_server();
    }
    // Android's own address, which macOS doesn't know. For the emulator it means the Mac, and that's the same here.
    if (*four && *four == world->net_address) *four = htonl(INADDR_LOOPBACK);
    return 0;
}
static uint32_t addr_out(const struct sockaddr_storage *a, socklen_t n, void *out) {  // out: 110 bytes at least
    if (n < 2 || a->ss_family == AF_UNSPEC) { *(uint16_t *)out = 1; return n ? 2 : 0; }
    if (a->ss_family == AF_UNIX) {
        const struct sockaddr_un *u = (const void *)a;
        char name[105] = "";
        size_t k = n > offsetof(struct sockaddr_un, sun_path) ? n - offsetof(struct sockaddr_un, sun_path) : 0;
        memcpy(name, u->sun_path, k < 104 ? k : 104);
        return unspell(name, out);
    }
    memcpy(out, a, n);
    *(uint16_t *)out = a->ss_family == AF_INET6 ? 10 : 2;
    struct sockaddr_in *i = out;
    struct sockaddr_in6 *six = out;
    uint32_t *four = a->ss_family == AF_INET ? &i->sin_addr.s_addr : a->ss_family == AF_INET6 && IN6_IS_ADDR_V4MAPPED(&six->sin6_addr) ? &six->sin6_addr.__u6_addr.__u6_addr32[3] : NULL;
    if (!four) return n;
    if (world->name_port ? i->sin_port == world->name_port && *four == htonl(INADDR_LOOPBACK) : i->sin_port == htons(53) && *four == name_server()) {
        *four = DNS_AT;
        i->sin_port = htons(53);
    }
    return n;
}
static void name_out(const struct sockaddr_storage *a, socklen_t n, void *to, uint32_t *len) {
    char tmp[sizeof *a];
    if (!to || !len) return;
    uint32_t k = addr_out(a, n, tmp);
    memcpy(to, tmp, k < *len ? k : *len);
    *len = k;
}

// ---- calls -----------------------------------------------------------------------------------------

SYS(socket) {
    UNUSED;
    int type = (int)b & 15, fam = family_in((int)a);
    if (a == 16) return netlink_open((int)c, b);
    if (a == 17 || a == 15) return netlink_open(-1, b);  // raw network packets, keys: nobody ever sends any; netd only opens and closes one of the second kind
    if (a == 31 && world->api >= 31) return bluetooth_open((int)c, b);
    if (fam <= 0) return -97;
    if (fam == AF_UNIX) {
        int kind = type == 5 ? SEQUENCE : type == 2 || type == 3 ? DATAGRAM : 0;
        if (type != 1 && !kind) return -94;
        int fd = socket(AF_UNIX, kind == DATAGRAM ? SOCK_DGRAM : SOCK_STREAM, 0);
        return fd < 0 ? err(-1) : finish(fd, kind, b);
    }
    if (type > 3) return -94;
    int fd = socket(fam, type, type == 3 && c == 255 ? IPPROTO_RAW : (int)c);
    if (fd < 0 && type == 3 && errno == EPERM && (c == 1 || c == 58)) fd = socket(fam, SOCK_DGRAM, (int)c);  // ping
    if (fd >= 0 && type == 2 && c == 1) setsockopt(fd, IPPROTO_IP, IP_STRIPHDR, &(int){1}, 4);  // so does Linux
    return fd < 0 ? err(-1) : finish(fd, 0, b);
}
SYS(socketpair) {
    UNUSED;
    int type = (int)b & 15, kind = type == 5 ? SEQUENCE : type == 2 ? DATAGRAM : 0, s[2];
    if (a != 1) return -95;
    if (socketpair(AF_UNIX, kind == DATAGRAM ? SOCK_DGRAM : SOCK_STREAM, 0, s) < 0) return err(-1);
    finish(s[0], kind, b);
    finish(s[1], kind, b);
    memcpy((void *)d, s, sizeof s);
    return 0;
}

SYS(bind) {
    UNUSED;
    struct file *file = file_at(a);
    if (file && file->kind == FILE_NETLINK) return netlink_bind(file, (void *)b, c);
    if (file && file->kind == FILE_BLUETOOTH) return bluetooth_bind(file, (void *)b, c);
    if (*(uint16_t *)b == 1) return unix_bind((int)a, (void *)b, c);
    struct sockaddr_storage m;
    socklen_t n;
    long r = inet_in((void *)b, c, &m, &n);
    if (r) return r;
    // Only this Mac may talk to services that Android opens.
    int type = 0;
    socklen_t k = sizeof type;
    getsockopt((int)a, SOL_SOCKET, SO_TYPE, &type, &k);
    struct sockaddr_in *v4 = (void *)&m;
    struct sockaddr_in6 *v6 = (void *)&m;
    if (type == SOCK_STREAM && m.ss_family == AF_INET && v4->sin_addr.s_addr == INADDR_ANY) v4->sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (type == SOCK_STREAM && m.ss_family == AF_INET6 && IN6_IS_ADDR_UNSPECIFIED(&v6->sin6_addr)) {
        int only = 0;
        k = sizeof only;
        getsockopt((int)a, IPPROTO_IPV6, IPV6_V6ONLY, &only, &k);
        v6->sin6_addr = (struct in6_addr)IN6ADDR_LOOPBACK_INIT;
        if (!only) inet_pton(AF_INET6, "::ffff:127.0.0.1", &v6->sin6_addr);
    }
    // As root, old versions' adbd also wants the port of the Mac's own adb. Nobody calls it there.
    if (world->api < 31 && type == SOCK_STREAM && m.ss_family == AF_INET && v4->sin_port == htons(5037)) v4->sin_port = 0;
    return err(bind((int)a, (struct sockaddr *)&m, n));
}
static void listener_note(int fd);
SYS(listen) { UNUSED; listener_note((int)a); return err(listen((int)a, b < 16 ? 16 : (int)b)); }

SYS(connect) {
    UNUSED;
    struct file *file = file_at(a);
    if (file && file->kind == FILE_NETLINK) return 0;
    if (*(uint16_t *)b == 1) {
        char folder[1024], name[104];
        long r = unix_find((void *)b, c, folder, name);
        if (r) return r;
        r = unix_connect((int)a, folder, name);
        // Android 7 to 9 start faster here than their network service, and would try again only after 5 seconds
        for (int i = 0; r == -111 && i < 200 && world->api < 29 && !strcmp(((struct linux_un *)b)->path, "/dev/socket/netd"); i++) {
            usleep(10000);
            r = unix_connect((int)a, folder, name);
        }
        return r == -2 && !((struct linux_un *)b)->path[0] ? -111 : r;
    }
    struct sockaddr_storage m;
    socklen_t n;
    long r = inet_in((void *)b, c, &m, &n);
    if (r) return r;
    // Without a port it only asks whether there is a way to that address. macOS wants one, and the port is at the same place in both kinds.
    int type = 0;
    socklen_t k = sizeof type;
    struct sockaddr_in *i = (void *)&m;
    if ((m.ss_family == AF_INET || m.ss_family == AF_INET6) && !i->sin_port && !getsockopt((int)a, SOL_SOCKET, SO_TYPE, &type, &k) && type == SOCK_DGRAM) {
        i->sin_port = htons(9);
        int test = socket(m.ss_family, SOCK_DGRAM, 0);  // after a "no", macOS wouldn't let this socket try IPv4 any more
        r = err(connect(test, (struct sockaddr *)&m, n));
        close(test);
        if (r < 0) return r;
    }
    return err(connect((int)a, (struct sockaddr *)&m, n));
}

SYS(accept4) {
    UNUSED;
    struct sockaddr_storage m;
    socklen_t n = sizeof m;
    int fd = accept((int)a, (struct sockaddr *)&m, &n);
    if (fd < 0) return err(-1);
    name_out(&m, n, (void *)b, (void *)c);
    return finish(fd, kind_of((int)a) == SEQUENCE ? SEQUENCE : 0, d);
}
SYS(accept) { UNUSED; return sys_accept4(t, a, b, c, 0, 0, 0); }
SYS(shutdown) { UNUSED; return file_at(a) && file_at(a)->kind == FILE_NETLINK ? 0 : err(shutdown((int)a, (int)b)); }

SYS(getsockname) {
    UNUSED;
    struct sockaddr_storage m = {0};
    socklen_t n = sizeof m;
    struct file *file = file_at(a);
    if (file && file->kind == FILE_NETLINK) return netlink_name(file, (void *)b, (void *)c);
    if (getsockname((int)a, (struct sockaddr *)&m, &n) < 0) return err(-1);
    name_out(&m, n, (void *)b, (void *)c);
    return 0;
}
SYS(getpeername) {
    UNUSED;
    struct sockaddr_storage m = {0};
    socklen_t n = sizeof m;
    if (getpeername((int)a, (struct sockaddr *)&m, &n) < 0) return err(-1);
    name_out(&m, n, (void *)b, (void *)c);
    return 0;
}

// ---- messages ----------------------------------------------------------------------------------------

struct linux_msg { void *name; uint32_t namelen, pad; struct iovec *iov; uint64_t iovlen; void *control; uint64_t controllen; int32_t flags; };
struct linux_cmsg { uint64_t len; int32_t level, type; };
#define L_ALIGN(n) (((n) + 7) & ~7ull)

#define MSG_NBIO 0x20000  // MSG_DONTWAIT only works for receiving
static int send_flags(int f) { return (f & 5) | (f & 0x40 ? MSG_NBIO : 0); }
static int flags_in(int f) { return (f & 7) | (f & 0x20 ? MSG_TRUNC : 0) | (f & 0x40 ? MSG_DONTWAIT : 0) | (f & 0x100 ? MSG_WAITALL : 0); }

static bool blocking(int fd, int flags) { return !(flags & 0x40) && !(fcntl(fd, F_GETFL) & O_NONBLOCK); }

static long broken(struct thread *t, long r, int flags) {
    if (r == -32 && !(flags & 0x4000)) pthread_kill(t->host, SIGPIPE);
    return r;
}

static long send_msg(struct thread *t, int fd, const struct linux_msg *l, int flags) {
    struct file *file = file_at((uint64_t)fd);
    if (file && file->kind == FILE_NETLINK) return netlink_send(file, l->iov, l->iovlen);
    if (file && file->kind == FILE_BLUETOOTH) return l->iovlen == 1 ? bluetooth_write(file, l->iov->iov_base, l->iov->iov_len) : -90;
    int kind = kind_of(fd);
    struct packet_header head = {0, pid_in(getpid()), me->uid[0], me->gid[0]};
    struct iovec v[1025];
    struct sockaddr_storage to;
    struct msghdr m = {0};
    union { struct cmsghdr h; char room[CMSG_SPACE(254 * 4)]; } control;
    int temp[16], temps = 0;
    size_t len = 0;
    if (l->iovlen > 1024) return -90;
    memcpy(v + 1, l->iov, l->iovlen * sizeof *v);
    for (uint64_t i = 0; i < l->iovlen; i++) len += l->iov[i].iov_len;
    v[0] = (struct iovec){&head, sizeof head};
    head.len = (uint32_t)len;
    m.msg_iov = kind ? v : v + 1;
    m.msg_iovlen = (int)l->iovlen + (kind != 0);
    if (kind && len > PACKET_MAX) return -90;
    uint32_t fds = 0, sent_n = 0;
    uint64_t sent[253];  // sockets among them
    for (uint64_t at = 0; l->control && at + sizeof(struct linux_cmsg) <= l->controllen;) {
        const struct linux_cmsg *c = (const void *)((const char *)l->control + at);
        if (c->len < sizeof *c) break;
        if (c->level == 1 && c->type == 1) {
            uint32_t n = (uint32_t)(c->len - sizeof *c) / 4;
            const int *from = (const int *)(c + 1);
            for (uint32_t i = 0; i < n && fds < 253; i++) {
                struct file *f = file_at((uint64_t)from[i]);
                int give = from[i];
                if (f && (f->kind == FILE_CONTROL || f->kind == FILE_LOOP) && temps < 16) give = temp[temps++] = open("/dev/null", O_RDWR | O_CLOEXEC);  // these mean nothing elsewhere
                uint64_t id = socket_id(give);
                if (id) { socket_leaves(give, id); sent[sent_n++] = id; }
                ((int *)CMSG_DATA(&control.h))[fds++] = give;
            }
        } else if (c->level == 1 && c->type == 2 && !me->uid[1]) {
            const struct cred *w = (const void *)(c + 1);
            head.pid = w->pid; head.uid = w->uid; head.gid = w->gid;
        }
        at += L_ALIGN(c->len);
    }
    if (fds || kind == SEQUENCE) {
        control.h = (struct cmsghdr){CMSG_LEN(fds * 4), SOL_SOCKET, SCM_RIGHTS};
        m.msg_control = &control;
        m.msg_controllen = CMSG_SPACE(fds * 4);
    }
    char folder[1024], name[104];
    bool named = l->name && l->namelen, un = named && *(uint16_t *)l->name == 1;
    if (un) {
        long r = unix_find(l->name, l->namelen, folder, name);
        if (r) return r;
    } else if (named) {
        socklen_t n;
        long r = inet_in(l->name, l->namelen, &to, &n);
        if (r) return r;
        m.msg_name = &to;
        m.msg_namelen = n;
    }
    long r;
    for (int tries = 0;; tries++) {
        if (un) {
            pending_msg = &m;
            pending_flags = send_flags(flags);
            r = with_folder(folder, fd, name, sendmsg_to) < 0 ? err(-1) : pending_sent;
        } else {
            r = err(sendmsg(fd, &m, send_flags(flags)));
        }
        if (!(r == -105 && kind) && !(r == -90 && kind == SEQUENCE)) break;  // its queue is full: Linux waits
        if (!blocking(fd, flags)) { r = -11; break; }
        if (signals_waiting(t)) { r = -4; break; }
        usleep(tries < 20 ? 100 : 1000);
    }
    while (temps) close(temp[--temps]);
    if (r < 0) while (sent_n) socket_arrives(sent[--sent_n]);
    if (un && r == -2 && !((struct linux_un *)l->name)->path[0]) r = -111;
    if (kind && r >= 0) r -= (long)sizeof head;
    if (kind == DATAGRAM && r == -104) r = -111;
    if (kind == DATAGRAM && r == -89) r = -107;  // not connected
    return broken(t, r, flags);
}

// Who is behind a socket that this process has connected: on Linux the one that called listen(), even if others have the
// socket too. macOS only knows who touched it last, for example a copy of adbd that has ended since. So listen() leaves a note.
static void listener_file(const struct sockaddr_un *u, char out[1300]) { snprintf(out, 1300, "%s/listen %.104s", run_sockets(), u->sun_path); }
static void listener_note(int fd) {
    struct sockaddr_un u = {0};
    socklen_t n = sizeof u;
    char path[1300];
    if (getsockname(fd, (struct sockaddr *)&u, &n) < 0 || u.sun_family != AF_UNIX || !*u.sun_path) return;
    listener_file(&u, path);
    int note = open(path, O_WRONLY | O_CREAT | O_CLOEXEC, 0600);
    if (note < 0) return;
    struct cred c = {pid_in(getpid()), me->uid[1], me->gid[1]};
    pwrite(note, &c, sizeof c, 0);
    close(note);
}
static bool listener_of(int fd, struct cred *c) {
    struct sockaddr_un u = {0};
    socklen_t n = sizeof u;
    char path[1300];
    if (getpeername(fd, (struct sockaddr *)&u, &n) < 0 || u.sun_family != AF_UNIX || !*u.sun_path) return false;
    listener_file(&u, path);
    int note = open(path, O_RDONLY | O_CLOEXEC);
    if (note < 0) return false;
    bool ok = read(note, c, sizeof *c) == sizeof *c;
    close(note);
    return ok;
}
static void peer_of(int fd, struct cred *c) {
    pid_t pid = 0;
    socklen_t n = sizeof pid;
    *c = (struct cred){0, 0xfffe, 0xfffe};
    if (getsockopt(fd, SOL_LOCAL, LOCAL_PEERPID, &pid, &n) < 0 || !pid) return;
    struct proc *p = proc_find(pid);
    if (p) *c = (struct cred){pid_in(pid), p->uid[1], p->gid[1]};
    else listener_of(fd, c);
}

// The same number in every process that has the socket; 0: it isn't one
static uint64_t socket_id(int fd) {
    struct stat s;
    if (fstat(fd, &s) < 0 || !S_ISSOCK(s.st_mode)) return 0;
    if (s.st_ino) return s.st_ino;
    struct sockaddr_storage ends[2] = {0};  // of the internet
    getsockname(fd, (struct sockaddr *)&ends[0], &(socklen_t){sizeof ends[0]});
    getpeername(fd, (struct sockaddr *)&ends[1], &(socklen_t){sizeof ends[1]});
    uint64_t h = 14695981039346656037ull;
    for (const uint8_t *c = (const uint8_t *)ends; c < (const uint8_t *)(ends + 2); c++) h = (h ^ *c) * 1099511628211ull;
    return h | 1ull << 63;
}

static long recv_msg(struct thread *t, int fd, struct linux_msg *l, int flags) {
    struct file *file = file_at((uint64_t)fd);
    int kind = kind_of(fd);
    bool netlink = file && file->kind == FILE_NETLINK;
    if (flags & 0x2000) return -11;  // the error queue is always empty
    struct packet_header head = {0};
    struct netlink_header news = {0};
    struct iovec v[1025];
    struct sockaddr_storage from = {0};
    char control[CMSG_SPACE(254 * 4) + 64];
    if (l->iovlen > 1024) return -90;
    memcpy(v + 1, l->iov, l->iovlen * sizeof *v);
    v[0] = netlink ? (struct iovec){&news, sizeof news} : (struct iovec){&head, sizeof head};
    struct msghdr m = {.msg_name = &from, .msg_namelen = sizeof from, .msg_iov = kind || netlink ? v : v + 1, .msg_iovlen = (int)l->iovlen + (kind || netlink),
        .msg_control = control, .msg_controllen = sizeof control};
    ssize_t r = recvmsg(fd, &m, flags_in(flags) & ~MSG_TRUNC);
    if (r < 0) return err(-1);
    int out_flags = m.msg_flags & MSG_TRUNC ? 0x20 : 0;
    bool end = kind && r == 0;
    if (netlink) {
        r -= (ssize_t)sizeof news;
        if (news.len > (size_t)r) out_flags |= 0x20;
        if (flags & 0x20) r = news.len;
    }
    if (kind && r > 0) {
        r -= (ssize_t)sizeof head;
        if (r < 0) r = 0;
        if (head.len > (size_t)r) {
            out_flags |= 0x20;
            // The rest of the message is lost, as on Linux.
            for (size_t left = head.len - (size_t)r; kind == SEQUENCE && !(flags & 2) && left;) {
                char junk[4096];
                ssize_t k = recv(fd, junk, left < sizeof junk ? left : sizeof junk, MSG_DONTWAIT);
                if (k <= 0) break;
                left -= (size_t)k;
            }
        }
        if (flags & 0x20) r = head.len;
    }
    // who and what came along
    char *c = l->control;
    uint64_t c_room = l->control ? l->controllen : 0, used = 0;
    for (struct cmsghdr *h = m.msg_controllen ? CMSG_FIRSTHDR(&m) : NULL; h; h = CMSG_NXTHDR(&m, h)) {
        if (h->cmsg_level != SOL_SOCKET || h->cmsg_type != SCM_RIGHTS) continue;
        uint32_t n = (uint32_t)(h->cmsg_len - CMSG_LEN(0)) / 4, fits = c_room >= used + sizeof(struct linux_cmsg) + 4 ? (uint32_t)((c_room - used - sizeof(struct linux_cmsg)) / 4) : 0;
        int *fds = (int *)CMSG_DATA(h);
        if (flags & 2) { for (uint32_t i = 0; i < n; i++) close(fds[i]); continue; }
        for (uint32_t i = 0; i < n; i++) { uint64_t id = socket_id(fds[i]); if (id) socket_arrives(id); }
        for (uint32_t i = 0; i < n; i++) {
            if (i >= fits) { close(fds[i]); out_flags |= 8; continue; }
            fcntl(fds[i], F_SETFD, flags & 0x40000000 ? FD_CLOEXEC : 0);
            file_adopt(fds[i]);
        }
        if (n > fits) n = fits;
        if (!n) continue;
        *(struct linux_cmsg *)(c + used) = (struct linux_cmsg){sizeof(struct linux_cmsg) + n * 4, 1, 1};
        memcpy(c + used + sizeof(struct linux_cmsg), fds, n * 4);
        used += L_ALIGN(sizeof(struct linux_cmsg) + n * 4);
    }
    if (l->control && !end && wants_cred(fd) && r >= 0 && (r || kind)) {
        struct cred w = {head.pid, head.uid, head.gid};  // all 0 is the kernel: Android ignores news of the network from others
        if (!kind && !netlink) peer_of(fd, &w);
        if (c_room >= used + sizeof(struct linux_cmsg) + sizeof w) {
            *(struct linux_cmsg *)(c + used) = (struct linux_cmsg){sizeof(struct linux_cmsg) + sizeof w, 1, 2};
            memcpy(c + used + sizeof(struct linux_cmsg), &w, sizeof w);
            used += L_ALIGN(sizeof(struct linux_cmsg) + sizeof w);
        } else {
            out_flags |= 8;
        }
    }
    if (netlink) netlink_from(news.group, l->name, &l->namelen);
    else if (l->name && from.ss_family == AF_UNIX && !((struct sockaddr_un *)&from)->sun_path[0]) l->namelen = 0;
    else if (l->name) name_out(&from, m.msg_namelen, l->name, &l->namelen);
    else l->namelen = 0;
    l->controllen = used < c_room ? used : c_room;
    l->flags = out_flags;
    return r;
}

SYS(sendmsg) { UNUSED; return send_msg(t, (int)a, (void *)b, (int)c); }
SYS(recvmsg) { UNUSED; return recv_msg(t, (int)a, (void *)b, (int)c); }
SYS(sendto) {
    UNUSED;
    struct iovec v = {(void *)b, c};
    struct linux_msg m = {.name = (void *)e, .namelen = (uint32_t)f, .iov = &v, .iovlen = 1};
    return send_msg(t, (int)a, &m, (int)d);
}
SYS(recvfrom) {
    UNUSED;
    struct iovec v = {(void *)b, c};
    struct linux_msg m = {.name = (void *)e, .namelen = f ? *(uint32_t *)f : 0, .iov = &v, .iovlen = 1};
    long r = recv_msg(t, (int)a, &m, (int)d);
    if (r >= 0 && f) *(uint32_t *)f = m.namelen;
    return r;
}
struct linux_mmsg { struct linux_msg m; uint32_t len, pad; };
SYS(sendmmsg) {
    UNUSED;
    struct linux_mmsg *m = (void *)b;
    for (uint32_t i = 0; i < c; i++) {
        long r = send_msg(t, (int)a, &m[i].m, (int)d);
        if (r < 0) return i ? i : r;
        m[i].len = (uint32_t)r;
    }
    return (long)c;
}
SYS(recvmmsg) {
    UNUSED;
    struct linux_mmsg *m = (void *)b;
    for (uint32_t i = 0; i < c; i++) {
        long r = recv_msg(t, (int)a, &m[i].m, (int)d | (i ? 0x40 : 0));
        if (r < 0) return i ? i : r;
        m[i].len = (uint32_t)r;
    }
    return (long)c;
}
// read and write on a socket with messages
long packet_read(struct thread *t, int fd, void *buf, uint64_t len) {
    struct iovec v = {buf, len};
    struct linux_msg m = {.iov = &v, .iovlen = 1};
    return recv_msg(t, fd, &m, 0);
}
long packet_write(struct thread *t, int fd, const void *buf, uint64_t len) {
    struct iovec v = {(void *)buf, len};
    struct linux_msg m = {.iov = &v, .iovlen = 1};
    return send_msg(t, fd, &m, 0);
}
long packet_waiting(int fd) {  // FIONREAD
    struct packet_header h;
    ssize_t n = recv(fd, &h, sizeof h, MSG_PEEK | MSG_DONTWAIT);
    return n == sizeof h ? h.len : 0;
}

// ---- options -------------------------------------------------------------------------------------------

static int option_in(int level, int name, int *m_level) {
    static const struct { short level, name; int m_level, m_name; } map[] = {
        {1, 2, SOL_SOCKET, SO_REUSEADDR}, {1, 3, SOL_SOCKET, SO_TYPE}, {1, 4, SOL_SOCKET, SO_ERROR}, {1, 5, SOL_SOCKET, SO_DONTROUTE}, {1, 6, SOL_SOCKET, SO_BROADCAST},
        {1, 7, SOL_SOCKET, SO_SNDBUF}, {1, 8, SOL_SOCKET, SO_RCVBUF}, {1, 9, SOL_SOCKET, SO_KEEPALIVE}, {1, 10, SOL_SOCKET, SO_OOBINLINE}, {1, 13, SOL_SOCKET, SO_LINGER},
        {1, 15, SOL_SOCKET, SO_REUSEPORT}, {1, 20, SOL_SOCKET, SO_RCVTIMEO}, {1, 21, SOL_SOCKET, SO_SNDTIMEO}, {1, 32, SOL_SOCKET, SO_SNDBUF}, {1, 33, SOL_SOCKET, SO_RCVBUF},
        {6, 1, IPPROTO_TCP, TCP_NODELAY}, {6, 2, IPPROTO_TCP, TCP_MAXSEG}, {6, 4, IPPROTO_TCP, TCP_KEEPALIVE}, {6, 5, IPPROTO_TCP, TCP_KEEPINTVL}, {6, 6, IPPROTO_TCP, TCP_KEEPCNT},
        {0, 1, IPPROTO_IP, IP_TOS}, {0, 2, IPPROTO_IP, IP_TTL}, {0, 3, IPPROTO_IP, IP_HDRINCL}, {0, 32, IPPROTO_IP, IP_MULTICAST_IF}, {0, 33, IPPROTO_IP, IP_MULTICAST_TTL}, {0, 34, IPPROTO_IP, IP_MULTICAST_LOOP},
        {0, 35, IPPROTO_IP, IP_ADD_MEMBERSHIP}, {0, 36, IPPROTO_IP, IP_DROP_MEMBERSHIP},
        {41, 16, IPPROTO_IPV6, IPV6_UNICAST_HOPS}, {41, 17, IPPROTO_IPV6, IPV6_MULTICAST_IF}, {41, 18, IPPROTO_IPV6, IPV6_MULTICAST_HOPS}, {41, 19, IPPROTO_IPV6, IPV6_MULTICAST_LOOP},
        {41, 20, IPPROTO_IPV6, IPV6_JOIN_GROUP}, {41, 21, IPPROTO_IPV6, IPV6_LEAVE_GROUP}, {41, 26, IPPROTO_IPV6, IPV6_V6ONLY}, {41, 67, IPPROTO_IPV6, IPV6_TCLASS},
    };
    for (size_t i = 0; i < sizeof map / sizeof *map; i++) if (map[i].level == level && map[i].name == name) { *m_level = map[i].m_level; return map[i].m_name; }
    return -1;
}

SYS(setsockopt) {
    UNUSED;
    int fd = (int)a, level = (int)b, name = (int)c, m_level;
    struct file *file = file_at(a);
    if (file && file->kind == FILE_NETLINK && !(level == 1 && name == 16)) return netlink_option(file, level, name, (void *)d, e);  // 16: SO_PASSCRED
    if (fcntl(fd, F_GETFD) < 0) return -9;
    if (level == 1 && name == 16) return err(setsockopt(fd, SOL_SOCKET, SO_DEBUG, (void *)d, 4));
    int m = option_in(level, name, &m_level);
    if (m < 0) return 0;  // marks, priorities, devices, filters: nothing depends on them here
    if (kind_of(fd) && level == 1 && (m == SO_SNDBUF || m == SO_RCVBUF)) return 0;
    if (level == 1 && (m == SO_RCVTIMEO || m == SO_SNDTIMEO)) {
        int64_t *l = (void *)d;
        struct timeval tv = {l[0], (int)l[1]};
        return err(setsockopt(fd, m_level, m, &tv, sizeof tv));
    }
    if (level == 1 && m == SO_LINGER) m = SO_LINGER_SEC;
    long r = err(setsockopt(fd, m_level, m, (void *)d, (socklen_t)e));
    if (r == -22 && (m_level == IPPROTO_IPV6 || m_level == IPPROTO_TCP || m_level == IPPROTO_IP)) return 0;
    if (r == -105 || (r == -22 && level == 1)) return 0;  // a bigger buffer than macOS allows
    return r;
}
SYS(getsockopt) {
    UNUSED;
    int fd = (int)a, level = (int)b, name = (int)c, m_level, v = 0;
    uint32_t *len = (void *)e;
    struct file *file = file_at(a);
    struct stat s;
    if (fstat(fd, &s) < 0) return -9;
    if (!S_ISSOCK(s.st_mode)) return -88;
    bool netlink = file && file->kind == FILE_NETLINK;
    if (level == 1 && (name == 39 || name == 38 || name == 3 || name == 30 || name == 16 || name == 57)) {
        struct sockaddr_storage m = {0};
        socklen_t n = sizeof m;
        getsockname(fd, (struct sockaddr *)&m, &n);
        int type = 0;
        n = sizeof type;
        getsockopt(fd, SOL_SOCKET, SO_TYPE, &type, &n);
        if (name == 39) v = netlink ? 16 : m.ss_family == AF_INET6 ? 10 : m.ss_family == AF_INET ? 2 : 1;
        else if (name == 3) v = netlink ? 3 : kind_of(fd) == SEQUENCE ? 5 : type;
        else if (name == 38) v = m.ss_family == AF_UNIX ? 0 : type == SOCK_STREAM ? 6 : 17;
        else if (name == 16) v = wants_cred(fd);
        else if (name == 30) { struct socket_fdinfo i; v = proc_pidfdinfo(getpid(), fd, PROC_PIDFDSOCKETINFO, &i, sizeof i) == sizeof i && i.psi.soi_options & SO_ACCEPTCONN; }
        else { uint64_t cookie = s.st_ino; if (*len < 8) return -22; memcpy((void *)d, &cookie, 8); *len = 8; return 0; }
        goto number;
    }
    if (level == 1 && name == 17) {
        struct cred w;
        if (!listener_of(fd, &w)) peer_of(fd, &w);
        memcpy((void *)d, &w, *len < sizeof w ? *len : sizeof w);
        *len = sizeof w;
        return 0;
    }
    if (level == 1 && name == 59) {  // SO_PEERGROUPS: logd asks who may read everybody's messages
        struct cred w;
        if (!listener_of(fd, &w)) peer_of(fd, &w);
        struct proc *p = proc_find(pid_out((int)w.pid));
        if (!w.pid) return -61;
        uint32_t n = p ? p->ngroups * 4 : 0, room = *len;
        *len = n;
        if (room < n) return -34;
        if (n) memcpy((void *)d, p->groups, n);
        return 0;
    }
    if (level == 1 && name == 31) {  // SO_PEERSEC
        struct cred w;
        if (!listener_of(fd, &w)) peer_of(fd, &w);
        struct proc *p = proc_find(pid_out((int)w.pid));
        const char *is = p ? p->label : "u:r:kernel:s0";
        uint32_t n = (uint32_t)strlen(is) + 1, room = (uint32_t)*len;
        *len = (int)n;
        if (room < n) return -34;
        memcpy((void *)d, is, n);
        return 0;
    }
    if (netlink) { v = 1 << 20; goto number; }
    int m = option_in(level, name, &m_level);
    if (level == 1 && (m == SO_RCVTIMEO || m == SO_SNDTIMEO)) {
        struct timeval tv;
        socklen_t n = sizeof tv;
        if (getsockopt(fd, m_level, m, &tv, &n) < 0) return err(-1);
        ((int64_t *)d)[0] = tv.tv_sec;
        ((int64_t *)d)[1] = tv.tv_usec;
        *len = 16;
        return 0;
    }
    if (level == 1 && m == SO_LINGER) m = SO_LINGER_SEC;
    if (level == 6 && name == 11) { memset((void *)d, 0, *len); *(uint8_t *)d = 1; return 0; }  // TCP_INFO: connected
    if (m < 0) goto number;
    if (level == 1 && m == SO_LINGER_SEC) return err(getsockopt(fd, m_level, m, (void *)d, (socklen_t *)len));
    socklen_t n = sizeof v;
    if (getsockopt(fd, m_level, m, &v, &n) < 0) return err(-1);
    if (level == 1 && name == 4) v = v ? errno_to_linux(v) : 0;
    else if (level == 1 && (name == 2 || name == 6 || name == 9 || name == 15)) v = v != 0;
    else if (level == 6 && name == 1) v = v != 0;
number:
    memcpy((void *)d, &v, *len < 4 ? *len : 4);
    if (*len > 4) *len = 4;
    return 0;
}
