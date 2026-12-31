// What Android expects of sockets, mounts-free. The output must match tests/expected/sockets.txt, from real Linux.
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/netlink.h>
#include <linux/rtnetlink.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/signalfd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <sys/un.h>
#include <grp.h>
#include <sys/wait.h>
#include <sys/xattr.h>
#include <unistd.h>

static int bad;
#define OK(name, cond) do { int ok_ = (cond); printf("%-52s %s\n", name, ok_ ? "ok" : "FAILED"); if (!ok_) { bad++; printf("   errno %d line %d\n", errno, __LINE__); } fflush(stdout); } while (0)

static socklen_t un(struct sockaddr_un *u, const char *name) {  // '@' first: abstract
    memset(u, 0, sizeof *u);
    u->sun_family = AF_UNIX;
    strcpy(u->sun_path, name);
    size_t n = strlen(name);
    if (*name == '@') u->sun_path[0] = 0; else n++;
    return offsetof(struct sockaddr_un, sun_path) + n;
}
static int send_fd(int s, int fd, const void *data, size_t n) {
    char c[CMSG_SPACE(4)] = {0};
    struct iovec v = {(void *)data, n};
    struct msghdr m = {.msg_iov = &v, .msg_iovlen = 1, .msg_control = c, .msg_controllen = sizeof c};
    struct cmsghdr *h = CMSG_FIRSTHDR(&m);
    h->cmsg_level = SOL_SOCKET; h->cmsg_type = SCM_RIGHTS; h->cmsg_len = CMSG_LEN(4);
    memcpy(CMSG_DATA(h), &fd, 4);
    return sendmsg(s, &m, 0);
}
struct got { int n, fds, fd[8], flags; struct ucred cred; int has_cred, order; char data[4096]; };
static struct got get(int s, size_t room, int flags) {
    struct got g = {0};
    char c[256];
    struct iovec v = {g.data, room};
    struct msghdr m = {.msg_iov = &v, .msg_iovlen = 1, .msg_control = c, .msg_controllen = sizeof c};
    g.n = recvmsg(s, &m, flags);
    if (g.n < 0) return g;
    g.flags = m.msg_flags & (MSG_TRUNC | MSG_CTRUNC);
    for (struct cmsghdr *h = CMSG_FIRSTHDR(&m); h; h = CMSG_NXTHDR(&m, h)) {
        if (h->cmsg_type == SCM_RIGHTS) { g.fds = (h->cmsg_len - CMSG_LEN(0)) / 4; memcpy(g.fd, CMSG_DATA(h), g.fds * 4); }
        if (h->cmsg_type == SCM_CREDENTIALS) { g.has_cred = 1; memcpy(&g.cred, CMSG_DATA(h), sizeof g.cred); }
    }
    return g;
}
static int waits(int fd, int ms) { struct pollfd p = {fd, POLLIN, 0}; return poll(&p, 1, ms) > 0 ? p.revents : 0; }

static void pairs(void) {
    int s[2], v;
    socklen_t n;
    char b[5000];
    socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, s);
    OK("seqpacket: cloexec", fcntl(s[0], F_GETFD) == FD_CLOEXEC);
    OK("seqpacket: send three", send(s[0], "one", 3, 0) == 3 && send(s[0], "twotwo", 6, 0) == 6 && write(s[0], "3", 1) == 1);
    OK("seqpacket: FIONREAD", ioctl(s[1], FIONREAD, &v) == 0 && (v == 3 || v == 10));
    OK("seqpacket: peek", recv(s[1], b, 100, MSG_PEEK) == 3 && !memcmp(b, "one", 3));
    OK("seqpacket: one at a time", read(s[1], b, 100) == 3);
    OK("seqpacket: a short read drops the rest", recv(s[1], b, 2, 0) == 2 && !memcmp(b, "tw", 2) && recv(s[1], b, 100, 0) == 1 && *b == '3');
    send(s[0], "abcdef", 6, 0);
    OK("seqpacket: MSG_TRUNC gives the real size", recv(s[1], b, 2, MSG_TRUNC) == 6);
    send(s[0], "abcdef", 6, 0);
    struct got g = get(s[1], 3, 0);
    OK("seqpacket: MSG_TRUNC is reported", g.n == 3 && g.flags == MSG_TRUNC);
    n = 4; getsockopt(s[0], SOL_SOCKET, SO_TYPE, &v, &n);
    OK("seqpacket: SO_TYPE", v == SOCK_SEQPACKET);
    OK("seqpacket: nothing there", recv(s[1], b, 9, MSG_DONTWAIT) == -1 && errno == EAGAIN);
    memset(b, 7, sizeof b);
    int sent = 0;
    while (send(s[0], b, 4000, MSG_DONTWAIT) == 4000) sent++;
    OK("seqpacket: full in the end", errno == EAGAIN && sent > 20);
    struct pollfd p = {s[0], POLLOUT, 0};
    OK("seqpacket: poll says so", poll(&p, 1, 0) == 0);
    int got = 0;
    while (recv(s[1], b, 5000, MSG_DONTWAIT) == 4000) got++;
    OK("seqpacket: all came", got == sent);
    OK("seqpacket: poll says there is room", poll(&p, 1, 0) == 1 && p.revents == POLLOUT);
    int e = eventfd(5, 0);
    OK("seqpacket: send a descriptor", send_fd(s[0], e, "fd", 2) == 2);
    g = get(s[1], 100, MSG_CMSG_CLOEXEC);
    uint64_t c = 0;
    OK("seqpacket: it works", g.n == 2 && g.fds == 1 && fcntl(g.fd[0], F_GETFD) == FD_CLOEXEC && read(g.fd[0], &c, 8) == 8 && c == 5);
    close(g.fd[0]);
    send_fd(s[0], e, "fd", 2); send(s[0], "next", 4, 0);
    OK("seqpacket: ignored descriptor", read(s[1], b, 100) == 2 && read(s[1], b, 100) == 4);
    close(s[0]);
    OK("seqpacket: end", read(s[1], b, 100) == 0 && (waits(s[1], 0) & (POLLIN | POLLHUP)) == (POLLIN | POLLHUP));
    signal(SIGPIPE, SIG_IGN);
    OK("seqpacket: EPIPE", send(s[1], "x", 1, 0) == -1 && errno == EPIPE);
    close(s[1]);

    socketpair(AF_UNIX, SOCK_DGRAM, 0, s);
    OK("dgram: two messages", send(s[0], "one", 3, 0) == 3 && send(s[0], "", 0, 0) == 0 && send(s[0], "three", 5, 0) == 5);
    OK("dgram: they stay apart", recv(s[1], b, 100, 0) == 3 && recv(s[1], b, 100, 0) == 0 && recv(s[1], b, 100, 0) == 5);
    memset(b, 1, sizeof b);
    OK("dgram: 4 KB", send(s[0], b, 4096, 0) == 4096 && recv(s[1], b, 5000, 0) == 4096);
    close(s[0]); close(s[1]);

    socketpair(AF_UNIX, SOCK_STREAM, 0, s);
    OK("stream: write twice, read once", write(s[0], "ab", 2) == 2 && write(s[0], "cd", 2) == 2 && read(s[1], b, 100) == 4);
    send_fd(s[0], e, "x", 1);
    g = get(s[1], 100, 0);
    OK("stream: descriptor", g.n == 1 && g.fds == 1 && !(fcntl(g.fd[0], F_GETFD) & FD_CLOEXEC));
    OK("stream: shutdown", shutdown(s[0], SHUT_WR) == 0 && read(s[1], b, 9) == 0 && write(s[1], "k", 1) == 1 && read(s[0], b, 9) == 1);
    close(s[0]); close(s[1]); close(e);
}

static void names(void) {
    struct sockaddr_un u, w;
    socklen_t n, k = sizeof w;
    char b[200];
    int l = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0), on = 1, v;
    n = un(&u, "@dce/test one");
    OK("abstract: bind and listen", bind(l, (void *)&u, n) == 0 && listen(l, 4) == 0);
    OK("abstract: getsockname", getsockname(l, (void *)&w, &k) == 0 && k == n && !memcmp(&u, &w, n));
    int l2 = socket(AF_UNIX, SOCK_STREAM, 0);
    OK("abstract: taken", bind(l2, (void *)&u, n) == -1 && errno == EADDRINUSE);
    n = 4; getsockopt(l, SOL_SOCKET, SO_ACCEPTCONN, &v, &n);
    OK("SO_ACCEPTCONN", v == 1);
    fflush(stdout);
    pid_t pid = fork();
    if (!pid) {
        gid_t groups[] = {3003, 9997, 20149};
        setgroups(3, groups); setgid(2000); setuid(1234);
        int s = socket(AF_UNIX, SOCK_STREAM, 0);
        n = un(&u, "@dce/test one");
        if (connect(s, (void *)&u, n)) _exit(2);
        struct ucred c;
        n = sizeof c;
        getsockopt(s, SOL_SOCKET, SO_PEERCRED, &c, &n);
        write(s, "hello", 5);
        read(s, b, 1);
        _exit(c.uid == 0 && c.pid == getppid() ? 0 : 3);
    }
    int s = accept4(l, (void *)&w, (k = sizeof w, &k), SOCK_CLOEXEC);
    OK("accept4", s >= 0 && fcntl(s, F_GETFD) == FD_CLOEXEC && k == 2 && w.sun_family == AF_UNIX);
    OK("first words", read(s, b, 100) == 5);
    struct ucred c;
    n = sizeof c;
    OK("SO_PEERCRED", getsockopt(s, SOL_SOCKET, SO_PEERCRED, &c, &n) == 0 && c.pid == pid);
    printf("   uid %d gid %d\n", c.uid, c.gid);
    gid_t groups[8] = {0};
    n = 4;
    OK("SO_PEERGROUPS: too little room", getsockopt(s, SOL_SOCKET, 59, groups, &n) == -1 && errno == ERANGE && n == 12);
    n = sizeof groups;
    OK("SO_PEERGROUPS", !getsockopt(s, SOL_SOCKET, 59, groups, &n) && n == 12 && groups[0] == 3003 && groups[1] == 9997 && groups[2] == 20149);
    write(s, "x", 1);
    int st;
    waitpid(pid, &st, 0);
    OK("the other side sees us", st == 0);
    if (!(pid = fork())) { poll(&(struct pollfd){l, POLLIN}, 1, 0); _exit(0); }  // somebody else has it, too, uses it and ends
    waitpid(pid, &st, 0);
    if (!(pid = fork())) {
        int s = socket(AF_UNIX, SOCK_STREAM, 0);
        n = un(&u, "@dce/test one");
        if (connect(s, (void *)&u, n)) _exit(2);
        n = sizeof c;
        getsockopt(s, SOL_SOCKET, SO_PEERCRED, &c, &n);
        _exit(c.uid == 0 && c.pid == getppid() ? 0 : 3);
    }
    waitpid(pid, &st, 0);
    OK("  also before we take the call", st == 0);
    int cut = 0;  // a socket on its way that nobody else has any more, while others are closed
    for (int i = 0; i < 200; i++) {
        int way[2], ends[2], other[2], here;
        socketpair(AF_UNIX, SOCK_STREAM, 0, way); socketpair(AF_UNIX, SOCK_STREAM, 0, ends);
        char control[CMSG_SPACE(4)] = {0}, byte = 1;
        struct iovec io = {&byte, 1};
        struct msghdr m = {.msg_iov = &io, .msg_iovlen = 1, .msg_control = control, .msg_controllen = sizeof control};
        struct cmsghdr *h = CMSG_FIRSTHDR(&m);
        *h = (struct cmsghdr){.cmsg_len = CMSG_LEN(4), .cmsg_level = SOL_SOCKET, .cmsg_type = SCM_RIGHTS};
        memcpy(CMSG_DATA(h), &ends[1], 4);
        sendmsg(way[0], &m, 0);
        close(ends[1]);
        socketpair(AF_UNIX, SOCK_STREAM, 0, other); close(other[0]); close(other[1]);
        usleep(100);
        m.msg_controllen = sizeof control;
        recvmsg(way[1], &m, 0);
        memcpy(&here, CMSG_DATA(CMSG_FIRSTHDR(&m)), 4);
        cut += recv(here, &byte, 1, MSG_DONTWAIT) != -1 || errno != EAGAIN;
        close(ends[0]);
        struct pollfd end = {here, POLLIN};
        cut += poll(&end, 1, 1000) != 1 || recv(here, &byte, 1, MSG_DONTWAIT) != 0;  // and its end comes at once
        close(here); close(way[0]); close(way[1]);
    }
    OK("a socket stays connected on its way", !cut);
    OK("the end", read(s, b, 9) == 0);
    close(s); close(l);
    OK("abstract: free again", bind(l2, (void *)&u, un(&u, "@dce/test one")) == 0);
    close(l2);
    n = un(&u, "@dce/test one");
    s = socket(AF_UNIX, SOCK_STREAM, 0);
    OK("abstract: nobody", connect(s, (void *)&u, n) == -1 && errno == ECONNREFUSED);

    mkdir("/data/local/tmp/dce.d", 0755);
    const char *path = "/data/local/tmp/dce.d/socket";
    unlink(path);
    n = un(&u, path);
    OK("path: nobody", connect(s, (void *)&u, n) == -1 && errno == ENOENT);
    l = socket(AF_UNIX, SOCK_SEQPACKET, 0);
    OK("path: bind", bind(l, (void *)&u, n) == 0 && listen(l, 4) == 0);
    struct stat i;
    OK("path: it's a socket", stat(path, &i) == 0 && S_ISSOCK(i.st_mode));
    OK("path: chmod, chown", chmod(path, 0660) == 0 && chown(path, 1000, 1001) == 0 && stat(path, &i) == 0 && (i.st_mode & 0777) == 0660 && i.st_uid == 1000 && S_ISSOCK(i.st_mode));
    k = sizeof w;
    OK("path: getsockname", getsockname(l, (void *)&w, &k) == 0 && !strcmp(w.sun_path, path) && k == n);
    OK("path: wrong type", connect(s, (void *)&u, n) == -1 && errno == EPROTOTYPE);
    close(s);
    s = socket(AF_UNIX, SOCK_SEQPACKET, 0);
    OK("path: connect", connect(s, (void *)&u, n) == 0);
    int a = accept(l, NULL, NULL);
    OK("path: message", send(s, "abc", 3, 0) == 3 && send(s, "de", 2, 0) == 2 && recv(a, b, 99, 0) == 3 && recv(a, b, 99, 0) == 2);
    OK("path: message with who", setsockopt(a, SOL_SOCKET, SO_PASSCRED, &on, 4) == 0 && send(s, "abc", 3, 0) == 3);
    struct got g = get(a, 100, 0);
    OK("SCM_CREDENTIALS", g.n == 3 && g.has_cred && g.cred.pid == getpid() && g.cred.uid == 0);
    close(a); close(s); close(l);
    OK("path: refused", (s = socket(AF_UNIX, SOCK_SEQPACKET, 0), connect(s, (void *)&u, n)) == -1 && errno == ECONNREFUSED);
    OK("path: still in use", bind(s, (void *)&u, n) == -1 && errno == EADDRINUSE);
    close(s); unlink(path);

    // like logd: many senders to one datagram socket
    l = socket(AF_UNIX, SOCK_DGRAM, 0);
    bind(l, (void *)&u, n);
    chmod(path, 0666);
    setsockopt(l, SOL_SOCKET, SO_PASSCRED, &on, 4);
    fflush(stdout);
    for (int p = 0; p < 4; p++) if (!fork()) {
        setgid(5000 + p); setuid(5000 + p);
        s = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
        if (connect(s, (void *)&u, n)) _exit(1);
        for (int j = 0; j < 500; j++) { struct iovec v[3] = {{&p, 4}, {&j, 4}, {b, 100}}; if (writev(s, v, 3) != 108) _exit(2); }
        _exit(0);
    }
    int count = 0, wrong = 0, next[4] = {0};
    while (count < 2000 && waits(l, 3000)) {
        g = get(l, 200, 0);
        int *q = (int *)g.data;
        if (g.n != 108 || !g.has_cred || g.cred.uid != 5000u + q[0] || q[1] != next[q[0]]++) wrong++;
        count++;
    }
    int failed = 0;
    while (wait(&st) > 0) failed += st != 0;
    OK("2000 datagrams from 4 users", count == 2000 && !wrong && !failed);
    s = socket(AF_UNIX, SOCK_DGRAM, 0);
    OK("sendto a path", sendto(s, "x", 1, 0, (void *)&u, n) == 1 && recv(l, b, 9, 0) == 1);
    struct sockaddr_un f;
    socklen_t fl = sizeof f;
    sendto(s, "x", 1, 0, (void *)&u, n);
    OK("recvfrom without a name", recvfrom(l, b, 9, 0, (void *)&f, &fl) == 1);
    printf("   length %d\n", fl);
    close(l); close(s); unlink(path); rmdir("/data/local/tmp/dce.d");
}

static void *stream_back(void *arg) {
    int s = accept(*(int *)arg, NULL, NULL);
    char b[65536];
    long n, all = 0;
    while ((n = read(s, b, sizeof b)) > 0) all += n;
    write(s, &all, 8);
    close(s);
    return NULL;
}
static void internet(void) {
    int l = socket(AF_INET, SOCK_STREAM, 0), on = 1, v = 0;
    struct sockaddr_in a = {.sin_family = AF_INET}, b;
    socklen_t n = sizeof b;
    OK("tcp: options", setsockopt(l, SOL_SOCKET, SO_REUSEADDR, &on, 4) == 0 && setsockopt(l, IPPROTO_TCP, TCP_NODELAY, &on, 4) == 0 && getsockopt(l, IPPROTO_TCP, TCP_NODELAY, &v, &n) == 0 && v == 1);
    n = sizeof b;
    OK("tcp: listen", bind(l, (void *)&a, sizeof a) == 0 && listen(l, 1) == 0 && getsockname(l, (void *)&b, &n) == 0 && b.sin_port && n == 16 && b.sin_family == AF_INET);
    pthread_t t;
    pthread_create(&t, NULL, stream_back, &l);
    b.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int s = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0), e = epoll_create1(0);
    int r = connect(s, (void *)&b, sizeof b);
    OK("tcp: connect without waiting", r == 0 || errno == EINPROGRESS);
    struct epoll_event w = {EPOLLOUT | EPOLLET, {.fd = s}};
    epoll_ctl(e, EPOLL_CTL_ADD, s, &w);
    n = 4;
    OK("tcp: connected", epoll_wait(e, &w, 1, 2000) == 1 && getsockopt(s, SOL_SOCKET, SO_ERROR, &v, &n) == 0 && v == 0);
    fcntl(s, F_SETFL, 0);
    static char big[1 << 20];
    long all = 0, back = 0;
    for (int i = 0; i < 20; i++) { long k = send(s, big, sizeof big, MSG_NOSIGNAL); if (k > 0) all += k; }
    shutdown(s, SHUT_WR);
    OK("tcp: 20 MB", read(s, &back, 8) == 8 && back == all && all == 20 << 20);
    pthread_join(t, NULL);
    close(s); close(l); close(e);
    s = socket(AF_INET, SOCK_STREAM, 0);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK); a.sin_port = htons(1);
    OK("tcp: refused", connect(s, (void *)&a, sizeof a) == -1 && errno == ECONNREFUSED);
    close(s);
    int s6 = socket(AF_INET6, SOCK_STREAM, 0);
    struct sockaddr_in6 a6 = {.sin6_family = AF_INET6};
    OK("tcp6: listen for both", bind(s6, (void *)&a6, sizeof a6) == 0 && listen(s6, 4) == 0);
    n = sizeof a6; getsockname(s6, (void *)&a6, &n);
    s = socket(AF_INET, SOCK_STREAM, 0);
    a.sin_port = a6.sin6_port;
    OK("tcp6: IPv4 gets in", connect(s, (void *)&a, sizeof a) == 0);
    int c = accept(s6, NULL, NULL);
    OK("tcp6: and is accepted", c >= 0);
    close(c); close(s); close(s6);
    s = socket(AF_INET, SOCK_DGRAM, 0); l = socket(AF_INET, SOCK_DGRAM, 0);
    a.sin_port = 0;
    bind(l, (void *)&a, sizeof a); n = sizeof b; getsockname(l, (void *)&b, &n);
    char x[10];
    OK("udp", sendto(s, "udp", 3, 0, (void *)&b, n) == 3 && (n = sizeof a, recvfrom(l, x, 10, 0, (void *)&a, &n)) == 3 && a.sin_family == AF_INET && ntohl(a.sin_addr.s_addr) == INADDR_LOOPBACK);
    struct timeval tv = {0, 50000};
    setsockopt(l, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    OK("SO_RCVTIMEO", recv(l, x, 10, 0) == -1 && errno == EAGAIN);
    close(s); close(l);
    n = 4;
    s = socket(AF_INET6, SOCK_DGRAM, 0); getsockopt(s, SOL_SOCKET, SO_DOMAIN, &v, &n);
    OK("SO_DOMAIN", v == AF_INET6);
    close(s);
    int p[2]; pipe(p);
    OK("not a socket", send(p[1], "x", 1, 0) == -1 && errno == ENOTSOCK && getsockopt(p[0], SOL_SOCKET, SO_TYPE, &v, &n) == -1 && errno == ENOTSOCK);
    close(p[0]); close(p[1]);
}

static void netlink(void) {
    int s = socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC, NETLINK_ROUTE);
    struct sockaddr_nl a = {.nl_family = AF_NETLINK};
    socklen_t n = sizeof a;
    OK("netlink: bind", s >= 0 && bind(s, (void *)&a, sizeof a) == 0 && getsockname(s, (void *)&a, &n) == 0 && a.nl_pid == (uint32_t)getpid());
    struct { struct nlmsghdr h; struct ifinfomsg i; } q = {{sizeof q, RTM_GETLINK, NLM_F_REQUEST | NLM_F_DUMP, 7, 0}, {0}};
    OK("netlink: ask for links", send(s, &q, sizeof q, 0) == sizeof q);
    char b[32768];
    int links = 0, done = 0, lo = 0;
    while (!done) {
        long k = recv(s, b, sizeof b, 0);
        if (k <= 0) break;
        for (struct nlmsghdr *h = (void *)b; NLMSG_OK(h, k); h = NLMSG_NEXT(h, k)) {
            if (h->nlmsg_type == NLMSG_DONE) { done = 1; break; }
            if (h->nlmsg_type != RTM_NEWLINK || h->nlmsg_seq != 7) continue;
            links++;
            struct ifinfomsg *i = NLMSG_DATA(h);
            int rest = IFLA_PAYLOAD(h);
            for (struct rtattr *r = IFLA_RTA(i); RTA_OK(r, rest); r = RTA_NEXT(r, rest)) if (r->rta_type == IFLA_IFNAME && !strcmp(RTA_DATA(r), "lo") && i->ifi_index == 1) lo = 1;
        }
    }
    OK("netlink: lo and more", done && lo && links >= 2);
    close(s);
    s = socket(AF_NETLINK, SOCK_DGRAM, NETLINK_KOBJECT_UEVENT);
    a = (struct sockaddr_nl){.nl_family = AF_NETLINK, .nl_groups = 0xffffffff};
    OK("netlink: kernel events", s >= 0 && bind(s, (void *)&a, sizeof a) == 0 && recv(s, b, 9, MSG_DONTWAIT) == -1 && errno == EAGAIN);
    close(s);
}

static void signals(void) {
    sigset_t m;
    sigemptyset(&m); sigaddset(&m, SIGCHLD); sigaddset(&m, SIGTERM);
    sigprocmask(SIG_BLOCK, &m, NULL);
    int fd = signalfd(-1, &m, SFD_CLOEXEC | SFD_NONBLOCK), e = epoll_create1(0);
    struct epoll_event w = {EPOLLIN, {.fd = 1}};
    epoll_ctl(e, EPOLL_CTL_ADD, fd, &w);
    struct signalfd_siginfo i;
    OK("signalfd: nothing yet", read(fd, &i, sizeof i) == -1 && errno == EAGAIN && epoll_wait(e, &w, 1, 0) == 0);
    fflush(stdout);
    pid_t pid = fork();
    if (!pid) _exit(9);
    OK("signalfd: a child ended", epoll_wait(e, &w, 1, 2000) == 1 && read(fd, &i, sizeof i) == sizeof i && i.ssi_signo == SIGCHLD && i.ssi_pid == (uint32_t)pid);
    int st;
    OK("signalfd: and can be collected", waitpid(-1, &st, WNOHANG) == pid && WEXITSTATUS(st) == 9);
    kill(getpid(), SIGTERM);
    OK("signalfd: kill", waits(fd, 1000) == POLLIN && read(fd, &i, sizeof i) == sizeof i && i.ssi_signo == SIGTERM && i.ssi_pid == (uint32_t)getpid());
    close(fd); close(e);
    fd = signalfd(-1, &m, SFD_CLOEXEC);  // this one waits for data, but whoever sends must never wait for room
    for (int n = 0; n < 200; n++) kill(getpid(), SIGTERM);
    OK("signalfd: many of a kind are one", waits(fd, 1000) == POLLIN && read(fd, &i, sizeof i) == sizeof i && i.ssi_signo == SIGTERM && waits(fd, 0) == 0);
    kill(getpid(), SIGTERM);
    OK("signalfd: and the next one comes", waits(fd, 1000) == POLLIN && read(fd, &i, sizeof i) == sizeof i && waits(fd, 0) == 0);
    close(fd);
    sigprocmask(SIG_UNBLOCK, &m, NULL);
    siginfo_t si = {0};
    if (!(pid = fork())) _exit(4);
    OK("waitid: leave it", waitid(P_PID, pid, &si, WEXITED | WNOWAIT) == 0 && si.si_pid == pid && si.si_status == 4 && si.si_code == CLD_EXITED);
    OK("waitid: take it", waitid(P_ALL, 0, &si, WEXITED) == 0 && waitid(P_ALL, 0, &si, WEXITED) == -1 && errno == ECHILD);
}

static void more_files(void) {
    const char *f = "/data/local/tmp/dce.x";
    char b[100];
    unlink(f);
    int fd = open(f, O_CREAT | O_RDWR, 0640);
    struct stat s;
    OK("chown", fchown(fd, 1000, 1007) == 0 && fstat(fd, &s) == 0 && s.st_uid == 1000 && s.st_gid == 1007 && (s.st_mode & 07777) == 0640);
    OK("setgid bit", fchmod(fd, 02750) == 0 && stat(f, &s) == 0 && (s.st_mode & 07777) == 02750 && s.st_uid == 1000);
    OK("xattr", setxattr(f, "user.test", "abc", 3, 0) == 0 && getxattr(f, "user.test", b, 100) == 3 && getxattr(f, "user.none", b, 100) == -1 && errno == ENODATA);
    OK("xattr: only if new", fsetxattr(fd, "user.test", "x", 1, XATTR_CREATE) == -1 && errno == EEXIST);
    OK("pwritev", pwritev(fd, (struct iovec[]){{"ab", 2}, {"cd", 2}}, 2, 10) == 4 && fstat(fd, &s) == 0 && s.st_size == 14);
    OK("fallocate", fallocate(fd, 0, 0, 4096) == 0 && fstat(fd, &s) == 0 && s.st_size == 4096);
    struct statx x;
    OK("statx", syscall(__NR_statx, AT_FDCWD, f, 0, STATX_BASIC_STATS, &x) == 0 && x.stx_size == 4096 && x.stx_uid == 1000);
    fflush(stdout);
    if (!fork()) {
        setgroups(0, NULL); setgid(5000); setuid(5000);
        int r = open(f, O_RDONLY) == -1 && errno == EACCES && access(f, R_OK) == -1 && unlink(f) == -1;
        _exit(!r);
    }
    int st;
    wait(&st);
    OK("another user stays out", st == 0);
    if (!fork()) { setgid(1007); setuid(5000); int g = open(f, O_RDONLY); _exit(g < 0 || open(f, O_WRONLY) != -1); }
    wait(&st);
    OK("its group may read", st == 0);
    if (!fork()) { umask(077); int g = creat("/data/local/tmp/dce.y", 0666); fstat(g, &s); _exit((s.st_mode & 0777) != 0600); }
    wait(&st);
    OK("umask", st == 0);
    unlink("/data/local/tmp/dce.y");
    unlink(f);
    close(fd);
    prctl(PR_SET_NAME, "new name");
    fd = open("/proc/self/comm", O_RDONLY);
    OK("/proc/self/comm", read(fd, b, 100) == 9 && !memcmp(b, "new name\n", 9));
    close(fd);
    fd = open("/proc/self/oom_score_adj", O_RDWR | O_CLOEXEC);
    OK("oom_score_adj", write(fd, "-900", 4) == 4);
    close(fd);
    fd = open("/proc/self/oom_score_adj", O_RDONLY);
    OK("oom_score_adj reads back", read(fd, b, 100) == 5 && !memcmp(b, "-900\n", 5));
    close(fd);
}

// Things that went wrong while Android was starting
static void boot_finds(void) {
    int s[2], st, got = 0;
    char b[300];
    // A slow reader gets every message, also when the queue is full all the time and the sender has left at the end.
    socketpair(AF_UNIX, SOCK_SEQPACKET, 0, s);
    if (!fork()) { close(s[1]); for (int i = 0; i < 20000; i++) if (send(s[0], b, 100 + i % 150, 0) != 100 + i % 150) _exit(1); _exit(0); }
    close(s[0]);
    for (ssize_t n; (n = recv(s[1], b, sizeof b, 0)) > 0; got++) { if (n != 100 + got % 150) break; if (got % 100 == 0) usleep(100); }
    wait(&st);
    OK("20,000 packets to a slow reader", got == 20000 && !st);
    close(s[1]);

    int u = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in in = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    OK("give a socket to another user", fchown(u, 1073, -1) == 0);
    OK("is there a way to an address: connect, port 0", connect(u, (void *)&in, sizeof in) == 0);
    close(u);

    int m = syscall(__NR_memfd_create, "sealed", 3u);
    ftruncate(m, 4096);
    void *before = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, m, 0);
    OK("seal: size, later writers", fcntl(m, 1033, 2 | 4 | 16) == 0 && fcntl(m, 1034) == 22);
    *(char *)before = 'x';
    void *after = mmap(NULL, 4096, PROT_READ, MAP_SHARED, m, 0);
    OK("readers and the first writer go on", after != MAP_FAILED && *(char *)after == 'x');
    OK("no new writer", mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, m, 0) == MAP_FAILED && errno == EPERM);
    OK("no other size", ftruncate(m, 8192) == -1 && errno == EPERM && ftruncate(m, 0) == -1 && errno == EPERM);
    close(m);

    m = syscall(__NR_memfd_create, "open", 1u);
    OK("no seals without asking for them", fcntl(m, 1034) == 1 && fcntl(m, 1033, 2) == -1 && errno == EPERM);
    close(m);
#define NO(...) (syscall(__VA_ARGS__) == -1 && errno == EINVAL)
    uint64_t none = 0;
    OK("flags that don't exist", NO(__NR_memfd_create, "", ~0) && NO(__NR_eventfd2, 0, ~0) && NO(__NR_epoll_create1, ~0) && NO(__NR_timerfd_create, 1, ~0)
        && NO(__NR_signalfd4, -1, &none, 8, ~0) && NO(__NR_inotify_init1, ~0) && NO(__NR_pipe2, &none, ~0) && NO(__NR_dup3, 0, 99, ~0) && NO(__NR_getrandom, &none, 8, ~0));

    int refused = 0;  // parent and child both put the child into a group of its own, as init does
    for (int i = 0; i < 400; i++) {
        int pid = fork();
        if (!pid) _exit(setpgid(0, 0) != 0);
        if (setpgid(pid, pid) && errno != EACCES && errno != ESRCH) refused++;
        waitpid(pid, &st, 0);
        refused += st != 0;
    }
    OK("a new process group from both sides", !refused);

    if (!fork()) {  // allowed to become somebody else without being root
        struct { uint32_t version; int pid; } h = {0x20080522, 0};
        struct { uint32_t effective, permitted, inheritable; } c[2] = {{0xc0, 0xc0, 0}, {0, 0, 0}};
        prctl(PR_SET_KEEPCAPS, 1);
        setresuid(1053, 1053, 1053);
        if (syscall(__NR_capset, &h, c)) _exit(1);
        if (setresgid(99000, 99000, 99000)) _exit(2);
        if (setresuid(99000, 99000, 99000)) _exit(3);
        _exit(getuid() == 99000 && getgid() == 99000 ? 0 : 4);
    }
    wait(&st);
    OK("change user with a capability", st == 0);
}

// Every question to the kernel gets its answer, also while others ask
static void *ask(void *p) {
    int fd = socket(AF_NETLINK, SOCK_RAW, 0), right = 0;
    struct sockaddr_nl a = {.nl_family = AF_NETLINK};
    bind(fd, (struct sockaddr *)&a, sizeof a);
    for (int i = 0; i < 1500; i++) {
        struct { struct nlmsghdr h; struct ifinfomsg m; } q = {{sizeof q, RTM_GETLINK, NLM_F_REQUEST | NLM_F_DUMP, (unsigned)i, 0}, {0}};
        send(fd, &q, sizeof q, 0);
        struct pollfd w = {fd, POLLIN, 0};
        char b[4096];
        if (poll(&w, 1, 200) < 1) break;
        right += recv(fd, b, sizeof b, 0) > 0;
    }
    close(fd);
    *(int *)p = right;
    return NULL;
}
static void answers(void) {
    pthread_t t[4];
    int right[4], all = 0;
    for (int i = 0; i < 4; i++) pthread_create(&t[i], NULL, ask, &right[i]);
    for (int i = 0; i < 4; i++) { pthread_join(t[i], NULL); all += right[i]; }
    OK("four threads at once get all answers", all == 6000);
}

int main(void) {
    pairs(); names(); internet(); netlink(); signals(); more_files(); boot_finds(); answers();
    printf("%d failed\n", bad);
    return bad != 0;
}
