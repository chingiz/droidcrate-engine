// Descriptors macOS has no equivalent for: eventfd, timerfd and epoll. Binder's are in binder.c.
//
// Each is a real macOS descriptor, so waiting for it, copying it and closing it work as usual. `files`
// says which numbers mean something special. Timers, epolls and binders are kqueues, which macOS
// doesn't hand to a forked child; the child makes its own.
#include <errno.h>
#include <fcntl.h>
#include <libproc.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/event.h>
#include <sys/param.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "world.h"

struct file *_Atomic files[MAX_FILES];
static struct file *spare;     // never freed: another thread may still be looking at one
static int top;                // no special file has a number above this
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;

#define L_CLOEXEC 02000000
#define L_NONBLOCK 04000

struct file *file_add(int fd, int kind, uint64_t flags, void *data) {
    if (fd >= MAX_FILES) { close(fd); return NULL; }
    fcntl(fd, F_SETFD, flags & L_CLOEXEC ? FD_CLOEXEC : 0);
    pthread_mutex_lock(&lock);
    struct file *f = spare;
    if (f) spare = f->next; else f = keep_new(sizeof *f);
    f->kind = kind;
    f->uses = 1;
    f->nonblock = !!(flags & L_NONBLOCK);
    f->data = data;
    files[fd] = f;
    if (fd > top) top = fd;
    pthread_mutex_unlock(&lock);
    return f;
}

void file_copy(int from, int to) {
    struct file *f = file_at((uint64_t)from);
    if (!f || to < 0 || to >= MAX_FILES) return;
    pthread_mutex_lock(&lock);
    f->uses++;
    files[to] = f;
    if (to > top) top = to;
    pthread_mutex_unlock(&lock);
}

// ---- eventfd: a FIFO without a name. Each write is one number, and a read adds them up. ------

#define EVENT_MARK 0010      // in the FIFO's mode, so that whoever receives it knows what it is
#define EVENT_SEMAPHORE 0001

// A FIFO without a name, open for both sides
int fifo_new(bool nonblock) {
    char name[1024];
    size_t n = confstr(_CS_DARWIN_USER_TEMP_DIR, name, sizeof name - 64);
    int fd = -1;
    for (int i = 0; fd < 0 && i < 100; i++) {
        snprintf(n ? name + n - 1 : name, 64, "%sdce.event.%08x%08x", n ? "" : "/tmp/", arc4random(), arc4random());
        if (mkfifo(name, 0600) < 0) { if (errno == EEXIST) continue; return -1; }
        fd = open(name, O_RDWR | O_CLOEXEC | (nonblock ? O_NONBLOCK : 0));
        int e = errno;
        unlink(name);
        if (fd < 0) { errno = e; return -1; }
    }
    return fd;
}
SYS(eventfd2) {
    UNUSED;
    if (b & ~(uint64_t)(1 | L_CLOEXEC | L_NONBLOCK)) return -22;
    int fd = fifo_new(b & L_NONBLOCK);
    if (fd < 0) return err(-1);
    fchmod(fd, 0600 | EVENT_MARK | (b & 1 ? EVENT_SEMAPHORE : 0));
    uint64_t first = (uint32_t)a;
    if (first) write(fd, &first, 8);
    return file_add(fd, FILE_EVENT, b, b & 1 ? files : NULL) ? fd : -24;
}

// ---- /dev/fuse: a FIFO too, because it is sent to another process ----------------------------
//
// The kernel's side is only a hello. What is written here are answers, which nobody needs.

#define FUSE_MARK 0100      // pipes never have the x bits
long fuse_open(uint64_t flags) {
    int fd = fifo_new(flags & L_NONBLOCK);
    if (fd < 0) return err(-1);
    fchmod(fd, 0600 | FUSE_MARK);
    return file_add(fd, FILE_FUSE, flags, NULL) ? fd : -24;
}
void fuse_hello(int fd) {
    struct { uint32_t len, what; uint64_t id, node; uint32_t uid, gid, pid, pad, major, minor, readahead, flags; }
        init = {.len = sizeof init, .what = 26, .id = 1, .major = 7, .minor = 13};  // from 14 on, the daemon would use splice
    struct file *f = file_at((uint64_t)fd);
    if (f && f->kind == FILE_FUSE) write(fd, &init, sizeof init);
}

// A descriptor from another process or from before execve
void file_adopt(int fd) {
    struct stat s;
    if (fstat(fd, &s) < 0 || file_at((uint64_t)fd)) return;
    if (S_ISSOCK(s.st_mode)) { socket_adopt(fd); return; }
    if (!S_ISFIFO(s.st_mode) || !(s.st_mode & (EVENT_MARK | FUSE_MARK))) return;
    uint64_t flags = fcntl(fd, F_GETFD) & FD_CLOEXEC ? L_CLOEXEC : 0;
    if (s.st_mode & FUSE_MARK) file_add(fd, FILE_FUSE, flags, NULL);
    else file_add(fd, FILE_EVENT, flags, s.st_mode & EVENT_SEMAPHORE ? files : NULL);
}
void files_adopt_all(void) {
    struct proc_fdinfo fds[1024];
    int n = proc_pidinfo(getpid(), PROC_PIDLISTFDS, 0, fds, sizeof fds) / (int)sizeof *fds;
    for (int i = 0; i < n; i++)
        if (fds[i].proc_fd < HIGH_FILES && (fds[i].proc_fdtype == PROX_FDTYPE_SOCKET || fds[i].proc_fdtype == PROX_FDTYPE_PIPE || fds[i].proc_fdtype == PROX_FDTYPE_VNODE)) file_adopt(fds[i].proc_fd);
}

static long event_read(int fd, struct file *f, uint64_t *out, uint64_t len) {
    uint64_t v[512], sum = 0;
    if (len < 8) return -22;
    ssize_t n = read(fd, v, f->data ? 8 : sizeof v);
    if (n < 0) return err(-1);
    if (f->data) {
        sum = 1;
        if (--v[0]) write(fd, v, 8);
    } else {
        for (ssize_t i = 0; i < n / 8; i++) sum += v[i];
    }
    *out = sum;
    return 8;
}
static long event_write(int fd, struct file *f, const uint64_t *in, uint64_t len) {
    uint64_t v = len < 8 ? ~0ull : *in, more[512];
    if (v == ~0ull) return -22;
    if (!v) return 8;
    for (;;) {
        struct pollfd p = {fd, POLLOUT, 0};
        bool full = !(fcntl(fd, F_GETFL) & O_NONBLOCK) && !poll(&p, 1, 0);
        if (!full && write(fd, &v, 8) == 8) return 8;
        if (!full && errno != EAGAIN) return err(-1);
        // Nobody reads, and the FIFO is full: join the numbers in it.
        for (ssize_t n = read(fd, more, sizeof more) / 8; n > 0; n--) v += more[n - 1];
    }
}

// ---- timerfd: a kqueue with one timer ------------------------------------------------------

struct timer { pthread_mutex_t lock; clockid_t clock; int64_t next, interval; };  // nanoseconds; next 0: off

static void timer_arm(int kq, struct timer *m) {
    struct kevent k;
    EV_SET(&k, 1, EVFILT_TIMER, EV_DELETE, 0, 0, NULL);
    kevent(kq, &k, 1, NULL, 0, NULL);
    if (!m->next) return;
    int64_t left = m->next - (int64_t)clock_gettime_nsec_np(m->clock);
    EV_SET(&k, 1, EVFILT_TIMER, EV_ADD | EV_ONESHOT, NOTE_NSECONDS | NOTE_CRITICAL, left > 0 ? left : 0, NULL);
    kevent(kq, &k, 1, NULL, 0, NULL);
}

SYS(timerfd_create) {
    UNUSED;
    static const int8_t clocks[10] = {1, 2, 0, 0, 0, 0, 0, 3, 1, 3};
    if (a > 9 || !clocks[a] || b & ~(uint64_t)(L_CLOEXEC | L_NONBLOCK)) return -22;
    int kq = kqueue();
    if (kq < 0) return err(-1);
    struct timer *m = keep_new(sizeof *m);
    m->clock = clocks[a] == 1 ? CLOCK_REALTIME : clocks[a] == 2 ? CLOCK_UPTIME_RAW : CLOCK_MONOTONIC_RAW;
    pthread_mutex_init(&m->lock, NULL);
    return file_add(kq, FILE_TIMER, b, m) ? kq : -24;
}

static void timer_get(struct timer *m, struct timespec *o) {
    int64_t left = m->next ? m->next - (int64_t)clock_gettime_nsec_np(m->clock) : 0;
    if (m->next && left <= 0) left = m->interval ? m->interval - -left % m->interval : 0;
    o[0] = (struct timespec){m->interval / 1000000000, m->interval % 1000000000};
    o[1] = (struct timespec){left / 1000000000, left % 1000000000};
}
SYS(timerfd_settime) {
    UNUSED;
    struct file *file = file_at(a);
    const struct timespec *n = (void *)c;
    if (!file) return fcntl((int)a, F_GETFD) < 0 ? -9 : -22;
    if (file->kind != FILE_TIMER || n[0].tv_nsec >= 1000000000 || n[1].tv_nsec >= 1000000000) return -22;
    struct timer *m = file->data;
    pthread_mutex_lock(&m->lock);
    if (d) timer_get(m, (void *)d);
    int64_t first = n[1].tv_sec * 1000000000 + n[1].tv_nsec;
    m->interval = n[0].tv_sec * 1000000000 + n[0].tv_nsec;
    m->next = !first ? 0 : b & 1 ? first : first + (int64_t)clock_gettime_nsec_np(m->clock);
    timer_arm((int)a, m);
    pthread_mutex_unlock(&m->lock);
    return 0;
}
SYS(timerfd_gettime) {
    UNUSED;
    struct file *file = file_at(a);
    if (!file || file->kind != FILE_TIMER) return -22;
    struct timer *m = file->data;
    pthread_mutex_lock(&m->lock);
    timer_get(m, (void *)b);
    pthread_mutex_unlock(&m->lock);
    return 0;
}

static long timer_read(struct thread *t, int kq, struct file *f, uint64_t *out, uint64_t len) {
    struct timer *m = f->data;
    if (len < 8) return -22;
    for (;;) {
        pthread_mutex_lock(&m->lock);
        int64_t late = m->next ? (int64_t)clock_gettime_nsec_np(m->clock) - m->next : -1;
        uint64_t times = 0;
        if (late >= 0) {
            times = 1 + (m->interval ? (uint64_t)(late / m->interval) : 0);
            m->next = m->interval ? m->next + (int64_t)times * m->interval : 0;
            timer_arm(kq, m);
        }
        pthread_mutex_unlock(&m->lock);
        if (times) { *out = times; return 8; }
        if (f->nonblock) return -11;
        struct timespec wait = {0, late < -1 ? -late % 1000000000 : 100000000};
        if (late < -1 && -late >= 1000000000) wait = (struct timespec){1, 0};  // someone may change the timer
        if (nanosleep(&wait, NULL) < 0 && signals_waiting(t)) return -4;
    }
}

// ---- epoll: a kqueue, and what was asked for each descriptor -------------------------------

#define L_IN 1u
#define L_PRI 2u
#define L_OUT 4u
#define L_ERR 8u
#define L_HUP 16u
#define L_RDNORM 0x40u
#define L_WRNORM 0x100u
#define L_RDHUP 0x2000u
#define L_ONESHOT (1u << 30)
#define L_EDGE (1u << 31)
struct linux_epoll_event { uint32_t events; uint64_t data; };

struct watch { uint32_t events; bool on, pipe, socket; uint64_t data; bool silent; };
struct epoll { pthread_mutex_t lock; struct watch *w; int n; struct epoll *next; };
static struct epoll *epolls;

SYS(epoll_create1) {
    UNUSED;
    if (a & ~(uint64_t)L_CLOEXEC) return -22;
    int kq = kqueue();
    if (kq < 0) return err(-1);
    struct epoll *p = keep_new(sizeof *p);
    pthread_mutex_init(&p->lock, NULL);
    if (!file_add(kq, FILE_EPOLL, a, p)) return -24;
    pthread_mutex_lock(&lock);
    p->next = epolls;
    epolls = p;
    pthread_mutex_unlock(&lock);
    return kq;
}

static int watch_arm(int kq, int fd, struct watch *w) {
    struct kevent k[4], r[4];
    if (w->silent) return 0;
    uint32_t e = w->on ? w->events : 0;
    bool in = e & (L_IN | L_RDNORM | L_RDHUP), out = e & (L_OUT | L_WRNORM);
    uint16_t how = (uint16_t)(EV_ADD | (e & L_EDGE ? EV_CLEAR : 0) | (e & L_ONESHOT ? EV_DISPATCH : 0));
    int n = 0;
    EV_SET(&k[n++], fd, EVFILT_READ, EV_DELETE | EV_RECEIPT, 0, 0, NULL);
    EV_SET(&k[n++], fd, EVFILT_WRITE, EV_DELETE | EV_RECEIPT, 0, 0, NULL);
    // Even when it isn't asked for, epoll tells that the other side is gone.
    if (w->on && (in || !out)) EV_SET(&k[n++], fd, EVFILT_READ, how | (in ? 0 : EV_CLEAR) | EV_RECEIPT, 0, 0, NULL);
    if (w->on && out) EV_SET(&k[n++], fd, EVFILT_WRITE, how | EV_RECEIPT, 0, 0, NULL);
    if (kevent(kq, k, n, r, n, NULL) < 0) return errno;
    for (int i = 2; i < n; i++) if (r[i].data && !(k[i].filter == EVFILT_WRITE && file_at((uint64_t)fd))) return (int)r[i].data;
    return 0;
}

SYS(epoll_ctl) {
    UNUSED;
    struct file *file = file_at(a), *g = file_at(c);
    int fd = (int)c;
    struct stat st = {0};
    if (fcntl((int)a, F_GETFD) < 0 || fcntl(fd, F_GETFD) < 0) return -9;
    if (!file || file->kind != FILE_EPOLL || a == c || fd >= MAX_FILES) return -22;
    if (!g && !fstat(fd, &st) && ((S_ISREG(st.st_mode) && !(st.st_mode & S_ISVTX)) || S_ISDIR(st.st_mode))) return -1;
    struct linux_epoll_event ev = {0};
    if (b != 2) ev = *(struct linux_epoll_event *)d;
    if (b == 1 && g && g->kind == FILE_BINDER) binder_polled(t, g);
    struct epoll *p = file->data;
    long r = 0;
    pthread_mutex_lock(&p->lock);
    if (fd >= p->n && b == 1) {
        int n = (fd | 63) + 1;
        p->w = keep_more(p->w, (size_t)n * sizeof *p->w);
        memset(p->w + p->n, 0, (size_t)(n - p->n) * sizeof *p->w);
        p->n = n;
    }
    struct watch *w = fd < p->n ? &p->w[fd] : NULL;
    bool on = w && w->on;
    if (b < 1 || b > 3) r = -22;
    else if (b == 1 && on) r = -17;
    else if (b != 1 && !on) r = -2;
    else {
        struct watch old = *w;
        *w = (struct watch){.events = ev.events, .data = ev.data, .on = b != 2, .pipe = b == 3 ? old.pipe : S_ISFIFO(st.st_mode),
            .socket = b == 3 ? old.socket : g ? g->kind == FILE_PACKET : S_ISSOCK(st.st_mode), .silent = b == 3 ? old.silent : S_ISREG(st.st_mode)};
        int e = watch_arm((int)a, fd, w);
        if (e) { *w = old; if (b == 1) w->on = false; r = -errno_to_linux(e); }
    }
    pthread_mutex_unlock(&p->lock);
    return r;
}

SYS(epoll_pwait) {
    UNUSED;
    struct file *file = file_at(a);
    struct linux_epoll_event *out = (void *)b, o[128];
    struct kevent k[128];
    int fds[128], max = (int)c < 128 ? (int)c : 128, ms = (int)d;
    if (!file || file->kind != FILE_EPOLL || max <= 0) return fcntl((int)a, F_GETFD) < 0 ? -9 : -22;
    struct epoll *p = file->data;
    int64_t end = ms > 0 ? wait_until(t, ms * 1000000ll) : 0;
    for (;;) {
        int64_t left = ms > 0 ? end - (int64_t)clock_gettime_nsec_np(CLOCK_UPTIME_RAW) : 0;
        struct timespec ts = {0};
        if (left > 0) ts = (struct timespec){left / 1000000000, left % 1000000000};
        int n = kevent((int)a, NULL, 0, k, max, ms < 0 ? NULL : &ts), count = 0;
        if (n < 0) {
            if (errno == EINTR && !signals_waiting(t)) continue;
            return err(-1);
        }
        if (!n) return 0;
        pthread_mutex_lock(&p->lock);
        for (int i = 0; i < n; i++) {
            int fd = (int)k[i].ident, at = 0;
            struct watch *w = fd < p->n ? &p->w[fd] : NULL;
            if (!w || !w->on) continue;
            bool end_of = k[i].flags & EV_EOF;
            uint32_t e = k[i].filter == EVFILT_WRITE ? L_OUT | L_WRNORM | (end_of ? L_ERR : 0)
                : (w->pipe && end_of && !k[i].data ? 0 : L_IN | L_RDNORM) | (!end_of ? 0 : w->pipe ? L_HUP : L_RDHUP);
            if (end_of && k[i].fflags) e |= L_ERR | L_HUP;
            struct sockaddr_storage peer;
            socklen_t len = sizeof peer;
            if (end_of && w->socket && getpeername(fd, (struct sockaddr *)&peer, &len) < 0) e |= L_HUP;  // gone, not just done sending
            e &= w->events | L_ERR | L_HUP;
            if (!e) continue;
            while (at < count && fds[at] != fd) at++;
            if (at == count) {
                fds[count] = fd;
                o[count++] = (struct linux_epoll_event){.data = w->data};
                // macOS reports reading and writing apart, and maybe only one of them this time.
                struct pollfd both = {fd, POLLIN | POLLOUT, 0};
                if (w->events & L_IN && w->events & L_OUT && poll(&both, 1, 0) > 0) e |= (uint32_t)both.revents & (L_IN | L_OUT);
            }
            o[at].events |= e;
        }
        pthread_mutex_unlock(&p->lock);
        if (!count) continue;
        memcpy(out, o, (size_t)count * sizeof *o);
        return count;
    }
}

// ---- what all of them share ----------------------------------------------------------------

long file_read(struct thread *t, int fd, struct file *f, void *buf, uint64_t len) {
    switch (f->kind) {
    case FILE_EVENT: return event_read(fd, f, buf, len);
    case FILE_TIMER: return timer_read(t, fd, f, buf, len);
    case FILE_PACKET: case FILE_NETLINK: return packet_read(t, fd, buf, len);
    case FILE_SIGNAL: return signal_file_read(fd, buf, len);
    case FILE_BLUETOOTH: return err(read(fd, buf, len));
    case FILE_FOLDER: return -21;
    case FILE_CONTROL: return control_read(f, buf, len);
    case FILE_MEMORY: { struct memory_file *m = f->data; long r = memory_pread(f, buf, len, m->at, false); if (r > 0) m->at += (uint64_t)r; return r; }
    case FILE_FUSE:
        for (;;) {
            struct pollfd p = {fd, POLLIN, 0};
            if (poll(&p, 1, 200) > 0) return err(read(fd, buf, len));
            if (!mount_of_type("fuse")) return -19;  // the daemon ends when its storage is unmounted
            if (fcntl(fd, F_GETFL) & O_NONBLOCK) return -11;
            if (signals_waiting(t)) return -4;
        }
    case FILE_WATCH: {  // nothing ever arrives
        while (!f->nonblock) { if (signals_waiting(t)) return -4; usleep(200000); }
        return -11;
    }
    }
    return -22;
}
long file_write(int fd, struct file *f, const void *buf, uint64_t len) {
    switch (f->kind) {
    case FILE_EVENT: return event_write(fd, f, buf, len);
    case FILE_PACKET: case FILE_NETLINK: return packet_write(thread_self(), fd, buf, len);
    case FILE_CONTROL: return control_write(f, buf, len);
    case FILE_MEMORY: { struct memory_file *m = f->data; long r = memory_pread(f, (void *)buf, len, m->at, true); if (r > 0) m->at += (uint64_t)r; return r; }
    case FILE_FUSE: return (long)len;
    case FILE_BLUETOOTH: return bluetooth_write(f, buf, len);
    }
    return -22;
}

// ---- inotify: accepted, but nothing is ever reported ---------------------------------------

SYS(inotify_init1) {
    UNUSED;
    if (a & ~(uint64_t)(L_CLOEXEC | L_NONBLOCK)) return -22;
    int fd = kqueue();
    if (fd < 0) return err(-1);
    return file_add(fd, FILE_WATCH, a, keep_new(4)) ? fd : -24;
}
SYS(inotify_add_watch) {
    UNUSED;
    struct file *f_ = file_at(a);
    struct place p;
    struct stat s;
    if (!f_ || f_->kind != FILE_WATCH) return -22;
    int r = path_find(-100, (const char *)b, 0, &p);
    if (r < 0) return r;
    if (lstat(p.host, &s) < 0) return err(-1);
    return ++*(int *)f_->data;
}
SYS(inotify_rm_watch) { UNUSED; return 0; }

// The descriptor is about to be closed or replaced. Every epoll forgets it.
void file_close(int fd) {
    if (fd < 0 || fd >= MAX_FILES || (!epolls && !files[fd])) return;
    pthread_mutex_lock(&lock);
    for (struct epoll *p = epolls; p; p = p->next) {
        pthread_mutex_lock(&p->lock);
        if (fd < p->n) p->w[fd].on = false;
        pthread_mutex_unlock(&p->lock);
    }
    struct file *f = files[fd];
    files[fd] = NULL;
    bool last = f && !--f->uses;
    struct file old = {0};
    if (last) {
        old = *f;
        if (old.kind == FILE_EPOLL) {
            struct epoll **q = &epolls;
            while (*q != old.data) q = &(*q)->next;
            *q = (*q)->next;
        }
        f->next = spare;
        spare = f;
    }
    pthread_mutex_unlock(&lock);
    if (!last) return;
    if (old.kind == FILE_EPOLL) keep_free(((struct epoll *)old.data)->w);
    if (old.kind == FILE_BINDER) binder_close(old.data);
    else if (old.kind == FILE_FOLDER) folder_close(old.data);
    else if (old.kind == FILE_NETLINK) netlink_close(old.data);
    else if (old.kind == FILE_BLUETOOTH) bluetooth_close(old.data);
    else if (old.kind != FILE_EVENT && old.kind != FILE_PACKET && old.kind != FILE_SIGNAL) keep_free(old.data);
}

void files_after_fork(void) {
    pthread_mutex_init(&lock, NULL);
    for (int fd = 0; fd <= top; fd++) {  // in order, so a new number never takes a place still needed
        struct file *f = files[fd];
        if (!f || f->kind == FILE_EVENT || f->kind == FILE_PACKET || f->kind == FILE_NETLINK || f->kind == FILE_SIGNAL || f->kind == FILE_BLUETOOTH) continue;
        int first = 0;
        while (first < fd && files[first] != f) first++;
        int new = first < fd ? dup(first) : kqueue();
        if (new >= 0 && new != fd) { dup2(new, fd); close(new); }
        fcntl(fd, F_SETFD, FD_CLOEXEC);  // it can't survive execve anyway
        if (first == fd && f->kind == FILE_TIMER) {
            pthread_mutex_init(&((struct timer *)f->data)->lock, NULL);
            timer_arm(fd, f->data);
        }
    }
    for (int fd = 0; fd <= top; fd++) {
        struct file *f = files[fd];
        if (!f || f->kind != FILE_EPOLL) continue;
        struct epoll *p = f->data;
        pthread_mutex_init(&p->lock, NULL);
        for (int i = 0; i < p->n; i++) if (p->w[i].on) watch_arm(fd, i, &p->w[i]);
    }
}
