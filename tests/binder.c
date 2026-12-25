// What binder does, seen from raw system calls. Built with the NDK for development only. The
// output must match tests/expected/binder.txt, which is what a real Linux kernel said.
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/android/binder.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define MAP_SIZE ((1 << 20) - 8192)
enum { SAME = 1, WHO, KEEP, CALL_BACK, GIVE, DROP, TAKE_FD, GIVE_FD, NAP, HOLD, FREE_HELD, DIE, LEAVE, NOTE, POOL, REFS, GATHER, FD_ARRAY, QUIT, BACK = 100 };

static int fd = -1;
static char *map;
static __thread uint8_t out[8192], in[1024];
static __thread size_t out_n, in_n, in_at;
static __thread char seen[2048];  // the replies this thread got, by name
static struct shared { atomic_int ready, go, count; char text[4096]; } *sh;

static void ok(const char *what, int good) { printf("%-60s %s\n", what, good ? "ok" : "FAILED"); fflush(stdout); }
static void show(const char *what) { printf("%-36s%s\n", what, seen); fflush(stdout); *seen = 0; }
static void add(const char *f, ...) { va_list a; va_start(a, f); size_t n = strlen(seen); vsnprintf(seen + n, sizeof seen - n, f, a); va_end(a); }
static void until(atomic_int *v, int n) { for (int i = 0; i < 5000 && atomic_load(v) < n; i++) usleep(1000); }

static void put(const void *p, size_t n) { if (out_n + n > sizeof out) abort(); memcpy(out + out_n, p, n); out_n += n; }
static void cmd(uint32_t c) { put(&c, 4); }
static void cmd32(uint32_t c, uint32_t v) { cmd(c); put(&v, 4); }
static void cmd64(uint32_t c, uint64_t v) { cmd(c); put(&v, 8); }

static int xfer(int reading) {
    struct binder_write_read b = {.write_size = out_n, .write_buffer = (uint64_t)out, .read_size = reading ? sizeof in : 0, .read_buffer = (uint64_t)in};
    int r = ioctl(fd, BINDER_WRITE_READ, &b);
    if (b.write_consumed == out_n) out_n = 0; else if (r >= 0) add(" (wrote %d of %d)", (int)b.write_consumed, (int)out_n), out_n = 0;
    if (r < 0) return -errno;
    if (reading) { in_n = b.read_consumed; in_at = 0; }
    return 0;
}
static void flush(void) { if (out_n) xfer(0); }

static const char *name(uint32_t c) {
    switch (c) {
    case BR_ERROR: return "ERROR"; case BR_OK: return "OK"; case BR_TRANSACTION: return "TRANSACTION"; case BR_TRANSACTION_SEC_CTX: return "TRANSACTION_SEC";
    case BR_REPLY: return "REPLY"; case BR_DEAD_REPLY: return "DEAD_REPLY"; case BR_TRANSACTION_COMPLETE: return "COMPLETE"; case BR_INCREFS: return "INCREFS";
    case BR_ACQUIRE: return "ACQUIRE"; case BR_RELEASE: return "RELEASE"; case BR_DECREFS: return "DECREFS"; case BR_NOOP: return "NOOP"; case BR_SPAWN_LOOPER: return "SPAWN";
    case BR_DEAD_BINDER: return "DEAD_BINDER"; case BR_CLEAR_DEATH_NOTIFICATION_DONE: return "CLEAR_DONE"; case BR_FAILED_REPLY: return "FAILED_REPLY";
    case BR_FROZEN_REPLY: return "FROZEN_REPLY"; case BR_ONEWAY_SPAM_SUSPECT: return "SPAM";
    }
    return "?";
}

struct event { uint32_t c; union { struct binder_transaction_data t; struct binder_transaction_data_secctx s; struct binder_ptr_cookie p; uint64_t cookie; uint32_t error; }; };
static int next(struct event *e) {  // 0, or -errno
    while (in_at >= in_n) { int r = xfer(1); if (r < 0) return r; }
    memset(e, 0, sizeof *e);
    memcpy(&e->c, in + in_at, 4);
    memcpy(&e->t, in + in_at + 4, _IOC_SIZE(e->c));
    in_at += 4 + _IOC_SIZE(e->c);
    if (e->c != BR_NOOP) add(" %s", name(e->c));
    if (e->c == BR_INCREFS) { cmd(BC_INCREFS_DONE); put(&e->p, sizeof e->p); }
    if (e->c == BR_ACQUIRE) { cmd(BC_ACQUIRE_DONE); put(&e->p, sizeof e->p); }
    return 0;
}

static void drop(const struct binder_transaction_data *t) { cmd64(BC_FREE_BUFFER, t->data.ptr.buffer); }
struct parcel { uint8_t d[1024]; size_t n; binder_size_t o[8]; size_t on; };
static void p32(struct parcel *p, uint32_t v) { memcpy(p->d + p->n, &v, 4); p->n += 4; }
static void pobj(struct parcel *p, uint32_t type, uint64_t v, uint64_t cookie, uint32_t flags) {
    while (p->n % 8) p->n++;
    struct flat_binder_object o = {.hdr.type = type, .flags = flags, .cookie = cookie};
    if (type == BINDER_TYPE_FD || type == BINDER_TYPE_HANDLE) o.handle = (uint32_t)v; else o.binder = v;
    p->o[p->on++] = p->n;
    memcpy(p->d + p->n, &o, sizeof o);
    p->n += sizeof o;
}
static void send(uint32_t c, uint32_t handle, uint32_t code, uint32_t flags, const struct parcel *p) {
    struct binder_transaction_data t = {.target.handle = handle, .code = code, .flags = flags, .data_size = p ? p->n : 0, .offsets_size = p ? p->on * 8 : 0};
    t.data.ptr.buffer = p ? (uint64_t)p->d : 0;
    t.data.ptr.offsets = p ? (uint64_t)p->o : 0;
    cmd(c);
    put(&t, sizeof t);
}

typedef void (*handler)(struct event *e);
// Send a call and wait for its end, serving calls that come back meanwhile. Returns the last event's name.
static struct event last;
static uint32_t call(uint32_t handle, uint32_t code, uint32_t flags, const struct parcel *p, handler h) {
    struct event e;
    send(BC_TRANSACTION, handle, code, flags, p);
    for (;;) {
        int r = next(&e);
        if (r < 0) { add(" errno %d", -r); return 0; }
        if (e.c == BR_TRANSACTION && h) h(&e);
        if (e.c == BR_REPLY || e.c == BR_DEAD_REPLY || e.c == BR_FAILED_REPLY || (e.c == BR_TRANSACTION_COMPLETE && flags & TF_ONE_WAY)) { last = e; return e.c; }
    }
}
static uint32_t r32(int i) { return last.c == BR_REPLY && last.t.data_size >= (size_t)(i + 1) * 4 ? ((uint32_t *)last.t.data.ptr.buffer)[i] : ~0u; }
static struct flat_binder_object robj(const struct binder_transaction_data *t, int i) { struct flat_binder_object o; memcpy(&o, (char *)t->data.ptr.buffer + ((binder_size_t *)t->data.ptr.offsets)[i], sizeof o); return o; }
static uint32_t call32(uint32_t handle, uint32_t code) { uint32_t v = ~0u; if (call(handle, code, 0, NULL, NULL) == BR_REPLY) { v = r32(0); drop(&last.t); flush(); } return v; }

static int attach(void) {
    fd = open("/dev/binder", O_RDWR | O_CLOEXEC);
    if (fd < 0) return -1;
    map = mmap(NULL, MAP_SIZE, PROT_READ, MAP_PRIVATE | MAP_NORESERVE, fd, 0);
    in_n = in_at = out_n = 0;
    *seen = 0;
    return map == MAP_FAILED ? -1 : 0;
}

// ---- the server: context manager of the private binder -------------------------------------

static uint32_t kept[8];
static int kept_n;
static uint64_t held[64];
static int held_n;
static void on_call(struct event *e);
static void answer(struct event *e, const struct parcel *p) { drop(&e->t); send(BC_REPLY, 0, 0, 0, p); flush(); }
static void grow(void);
static void *pool_thread(void *a) { cmd(BC_REGISTER_LOOPER); struct event e; while (!next(&e)) { if (e.c == BR_SPAWN_LOOPER) grow(); if (e.c == BR_TRANSACTION) on_call(&e); } return a; }
static void grow(void) { pthread_t t; pthread_create(&t, NULL, pool_thread, NULL); pthread_detach(t); }

static void on_call(struct event *e) {
    struct binder_transaction_data *t = &e->t;
    const uint32_t *d = (const uint32_t *)t->data.ptr.buffer;
    struct parcel p = {.n = 0};
    switch (t->code) {
    case SAME:
        p.n = t->data_size < sizeof p.d ? t->data_size : 4;
        memcpy(p.d, d, p.n);
        break;
    case WHO: p32(&p, (uint32_t)t->sender_pid); p32(&p, t->sender_euid); p32(&p, t->flags); p32(&p, (uint32_t)t->target.ptr); break;
    case KEEP: {
        struct flat_binder_object o = robj(t, 0);
        p32(&p, o.hdr.type == BINDER_TYPE_HANDLE); p32(&p, o.handle); p32(&p, (uint32_t)o.cookie);
        cmd32(BC_INCREFS, o.handle); cmd32(BC_ACQUIRE, o.handle);
        kept[kept_n++] = o.handle;
        break;
    }
    case CALL_BACK: {
        struct parcel q = {.n = 0};
        p32(&q, 40);
        uint32_t r = call(kept[kept_n - 1], BACK, 0, &q, on_call);
        p32(&p, r == BR_REPLY); p32(&p, r32(0));
        if (r == BR_REPLY) drop(&last.t);
        break;
    }
    case GIVE: if (kept_n) pobj(&p, BINDER_TYPE_HANDLE, kept[kept_n - 1], 0, 0); break;
    case DROP: p32(&p, (uint32_t)kept_n); while (kept_n) { kept_n--; cmd32(BC_RELEASE, kept[kept_n]); cmd32(BC_DECREFS, kept[kept_n]); } break;
    case TAKE_FD: {
        struct flat_binder_object o = robj(t, 0);
        p32(&p, (uint32_t)write((int)o.handle, "from the server", 15)); p32(&p, (uint32_t)fcntl((int)o.handle, F_GETFD));
        close((int)o.handle);
        break;
    }
    case GIVE_FD: {
        int f = (int)syscall(__NR_memfd_create, "x", 0);
        write(f, "a file", 6);
        pobj(&p, BINDER_TYPE_FD, (uint64_t)f, 0, 0);
        answer(e, &p);
        close(f);
        return;
    }
    case NAP: usleep(d[0] * 1000); p32(&p, 1); break;
    case HOLD: held[held_n++] = t->data.ptr.buffer; if (!(t->flags & TF_ONE_WAY)) { send(BC_REPLY, 0, 0, 0, &p); flush(); } return;
    case FREE_HELD: p32(&p, (uint32_t)held_n); while (held_n) cmd64(BC_FREE_BUFFER, held[--held_n]); break;
    case DIE: _exit(3);
    case LEAVE: drop(t); flush(); ioctl(fd, BINDER_THREAD_EXIT, 0); pthread_exit(NULL);
    case NOTE: snprintf(sh->text + strlen(sh->text), 100, " %u", d[0]); usleep(2000); atomic_fetch_add(&sh->count, 1); break;
    case POOL: { uint32_t n = d[0]; ioctl(fd, BINDER_SET_MAX_THREADS, &n); p32(&p, n); break; }
    case REFS: {  // how many references others have to the object we were given
        struct binder_node_info_for_ref i = {.handle = kept[kept_n - 1]};
        int r = ioctl(fd, BINDER_GET_NODE_INFO_FOR_REF, &i);
        p32(&p, (uint32_t)r); p32(&p, i.strong_count); p32(&p, i.weak_count);
        break;
    }
    case GATHER: {  // data in several pieces, as hwbinder sends it
        struct { uint64_t start; struct binder_buffer_object a, b; } o;
        memcpy(&o, d, sizeof o);
        struct { char *text; uint64_t n; } *outer = (void *)o.a.buffer;
        p32(&p, o.a.length == 16 && outer->n == 5 && (uint64_t)outer->text == o.b.buffer && !strcmp(outer->text, "deep"));
        p32(&p, (char *)outer > map && outer->text < map + MAP_SIZE);
        break;
    }
    case FD_ARRAY: {
        struct { uint64_t start; struct binder_buffer_object a; struct binder_fd_array_object f; } o;
        memcpy(&o, d, sizeof o);
        int *fds = (int *)(o.a.buffer + o.f.parent_offset);
        p32(&p, (uint32_t)o.f.num_fds); p32(&p, (uint32_t)write(fds[0], "one", 3)); p32(&p, (uint32_t)write(fds[1], "two", 3));
        int first = fds[0];
        drop(t); flush();
        usleep(1000);
        p32(&p, (uint32_t)(fcntl(first, F_GETFD) == -1));  // closed together with the buffer
        send(BC_REPLY, 0, 0, 0, &p); flush();
        return;
    }
    case BACK: { p32(&p, d[0] + 2); break; }
    case QUIT: answer(e, NULL); _exit(0);
    }
    if (t->flags & TF_ONE_WAY) { drop(t); flush(); } else answer(e, &p);
}

static pid_t server(void) {
    atomic_store(&sh->ready, 0);
    *sh->text = 0;
    pid_t pid = fork();
    if (pid) { until(&sh->ready, 1); return pid; }
    if (attach()) _exit(1);
    struct flat_binder_object o = {.flags = FLAT_BINDER_FLAG_ACCEPTS_FDS};
    if (ioctl(fd, BINDER_SET_CONTEXT_MGR_EXT, &o)) _exit(2);
    cmd(BC_ENTER_LOOPER);
    flush();
    atomic_store(&sh->ready, 1);
    struct event e;
    while (!next(&e)) {
        if (e.c == BR_SPAWN_LOOPER) grow();
        if (e.c == BR_TRANSACTION) on_call(&e);
        if (e.c == BR_DEAD_BINDER) { cmd64(BC_DEAD_BINDER_DONE, e.cookie); }
    }
    _exit(4);
}
static void quit(void) { call(0, QUIT, 0, NULL, NULL); }
// Run a client in a process of its own.
static const char *only;
static int client_(const char *what, void (*f)(void)) {
    if (only && f != quit && strcmp(only, what)) return 0;
    fflush(stdout);
    pid_t p = fork();
    if (!p) { if (attach()) { printf("can't open binder\n"); _exit(1); } f(); fflush(stdout); _exit(0); }
    int st;
    waitpid(p, &st, 0);
    return st;
}

#define client(f) client_(#f, f)

// ---- what clients check ----------------------------------------------------------------------

static void basics(void) {
    struct binder_version v = {0};
    ok("protocol version", !ioctl(fd, BINDER_VERSION, &v) && v.protocol_version == 8);
    int zero = 0;
    ok("there can only be one context manager", ioctl(fd, BINDER_SET_CONTEXT_MGR, &zero) == -1 && errno == EBUSY);
    ok("an unknown request", ioctl(fd, _IOWR('b', 99, int), &zero) == -1 && errno == EINVAL);
    ok("the buffer can't be mapped for writing", mmap(NULL, 8192, PROT_READ | PROT_WRITE, MAP_PRIVATE, fd, 0) == MAP_FAILED && errno == EPERM);
    ok("the buffer can't be mapped twice", mmap(NULL, 8192, PROT_READ, MAP_PRIVATE, fd, 0) == MAP_FAILED && errno == EBUSY);
    struct parcel p = {.n = 0};
    for (uint32_t i = 0; i < 25; i++) p32(&p, i * 3);
    uint32_t r = call(0, SAME, 0, &p, NULL);
    ok("a call and its reply", r == BR_REPLY && last.t.data_size == 100 && !memcmp((void *)last.t.data.ptr.buffer, p.d, 100));
    ok("the reply is in the mapped buffer", (char *)last.t.data.ptr.buffer >= map && (char *)last.t.data.ptr.buffer < map + MAP_SIZE);
    drop(&last.t);
    show("  got");
    p.n = 0;
    call(0, SAME, 0, &p, NULL);
    ok("an empty call", last.c == BR_REPLY && last.t.data_size == 0);
    drop(&last.t);
    p.n = 7;
    call(0, SAME, 0, &p, NULL);
    ok("an odd size", last.c == BR_REPLY && last.t.data_size == 7 && last.t.data.ptr.buffer % 8 == 0);
    drop(&last.t);
    call(0, WHO, TF_ACCEPT_FDS, NULL, NULL);
    ok("the server knows who called", r32(0) == (uint32_t)getpid() && r32(1) == 0 && r32(2) == TF_ACCEPT_FDS && r32(3) == 0);
    printf("reply: sender pid %d, uid %d, flags %#x, code %u\n", last.t.sender_pid, last.t.sender_euid, last.t.flags, last.t.code);
    drop(&last.t);
    *seen = 0;
    call(77, SAME, 0, NULL, NULL);
    show("call to an unknown handle");
    struct binder_extended_error x = {0};
    int e = ioctl(fd, BINDER_GET_EXTENDED_ERROR, &x);
    printf("extended error: %d, command %s, param %d\n", e, name(x.command), x.param);
    flush();
    cmd64(BC_FREE_BUFFER, 12345);  // the kernel only complains in its log
    ok("freeing a wrong buffer is ignored", xfer(0) == 0);
    cmd32(BC_ACQUIRE, 55);
    ok("a reference to an unknown handle is ignored", xfer(0) == 0);
    cmd(0x1234);
    ok("an unknown command", xfer(0) == -EINVAL);
    out_n = 0;
    fcntl(fd, F_SETFL, O_NONBLOCK);
    struct event ev;
    ok("reading without waiting", next(&ev) == -EAGAIN);
    fcntl(fd, F_SETFL, 0);
}
static void other_user(void) { call(0, WHO, 0, NULL, NULL); printf("another user calls: pid %s, uid %u\n", r32(0) == (uint32_t)getpid() ? "right" : "wrong", r32(1)); drop(&last.t); flush(); }

static void back_call(struct event *e) { add(" (for %llx/%llx)", (long long)e->t.target.ptr, (long long)e->t.cookie); on_call(e); }
static void objects(void) {
    struct parcel p = {.n = 0};
    pobj(&p, BINDER_TYPE_BINDER, 0x1000, 0xc001, 0x100);
    call(0, KEEP, 0, &p, NULL);
    ok("an object arrives as a handle", r32(0) == 1 && r32(1) == 1 && r32(2) == 0);
    drop(&last.t);
    show("  sender got");
    call(0, CALL_BACK, 0, NULL, back_call);
    ok("the server calls it back while we wait", r32(0) == 1 && r32(1) == 42);
    drop(&last.t);
    show("  got");
    call(0, GIVE, 0, NULL, NULL);
    struct flat_binder_object o = robj(&last.t, 0);
    ok("our object comes home as itself", o.hdr.type == BINDER_TYPE_BINDER && o.binder == 0x1000 && o.cookie == 0xc001);
    drop(&last.t);
    call(0, REFS, 0, NULL, NULL);
    printf("references: result %d, strong %u, weak %u\n", (int)r32(0), r32(1), r32(2));
    drop(&last.t);
    *seen = 0;
    call(0, KEEP, 0, &p, NULL);
    ok("the same object gets the same handle", r32(1) == 1);
    drop(&last.t);
    struct parcel q = {.n = 0};
    pobj(&q, BINDER_TYPE_BINDER, 0x2000, 0xc002, 0);
    call(0, KEEP, 0, &q, NULL);
    ok("another object gets the next handle", r32(1) == 2);
    drop(&last.t);
    show("  got");
    call(0, DROP, 0, NULL, NULL);
    drop(&last.t);
    flush();
    struct event e;
    fcntl(fd, F_SETFL, O_NONBLOCK);
    usleep(20000);
    while (!next(&e)) {}
    show("the server lets go of both");
    fcntl(fd, F_SETFL, 0);
    q.n = q.on = 0;
    pobj(&q, BINDER_TYPE_HANDLE, 66, 0, 0);
    call(0, SAME, 0, &q, NULL);
    show("sending a handle we don't have");
    q.n = q.on = 0;
    pobj(&q, 0x12345678, 1, 0, 0);
    call(0, SAME, 0, &q, NULL);
    show("sending an unknown kind of object");
    q.n = q.on = 0;
    pobj(&q, BINDER_TYPE_BINDER, 0x3000, 1, 0);
    q.o[0] = 4000;
    call(0, SAME, 0, &q, NULL);
    show("an object outside the data");
}

static void one_way(void) {
    struct parcel p = {.n = 0};
    pobj(&p, BINDER_TYPE_BINDER, 0x5000, 0xc005, 0);
    atomic_store(&sh->count, 0);
    uint64_t t0, t1;
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts); t0 = (uint64_t)ts.tv_sec * 1000000000 + (uint64_t)ts.tv_nsec;
    for (uint32_t i = 1; i <= 10; i++) { struct parcel q = {.n = 0}; p32(&q, i); call(0, NOTE, TF_ONE_WAY, &q, NULL); }
    clock_gettime(CLOCK_MONOTONIC, &ts); t1 = (uint64_t)ts.tv_sec * 1000000000 + (uint64_t)ts.tv_nsec;
    ok("one-way calls don't wait", t1 - t0 < 15000000);
    show("  got");
    until(&sh->count, 10);
    ok("they arrive in order", !strcmp(sh->text, " 1 2 3 4 5 6 7 8 9 10"));
}

static void files(void) {
    int pp[2];
    pipe(pp);
    char b[64] = "";
    struct parcel p = {.n = 0};
    pobj(&p, BINDER_TYPE_FD, (uint64_t)pp[1], 0, 0);
    call(0, TAKE_FD, 0, &p, NULL);
    ok("the server writes into our pipe", r32(0) == 15 && r32(1) == FD_CLOEXEC && read(pp[0], b, 64) == 15 && !strcmp(b, "from the server"));
    drop(&last.t);
    close(pp[1]);
    fcntl(pp[0], F_SETFL, O_NONBLOCK);
    ok("and has closed its copy", read(pp[0], b, 64) == 0);
    call(0, GIVE_FD, TF_ACCEPT_FDS, NULL, NULL);
    struct flat_binder_object o = robj(&last.t, 0);
    memset(b, 0, sizeof b);
    ok("the server gives us a file", o.hdr.type == BINDER_TYPE_FD && pread((int)o.handle, b, 64, 0) == 6 && !strcmp(b, "a file"));
    drop(&last.t);
    flush();
    ok("it stays open when the reply is freed", fcntl((int)o.handle, F_GETFD) == FD_CLOEXEC);
    *seen = 0;
    call(0, GIVE_FD, 0, NULL, NULL);
    show("a file we said we don't accept");
    p.n = p.on = 0;
    pobj(&p, BINDER_TYPE_FD, 999, 0, 0);
    call(0, TAKE_FD, 0, &p, NULL);
    show("sending a file that isn't open");
}

static void sizes(void) {
    static char big[1 << 20];
    memset(big, 7, sizeof big);
    struct parcel p = {.n = 0};
    size_t n[] = {200 << 10, 900 << 10, 1100 << 10};
    for (int i = 0; i < 3; i++) {
        struct binder_transaction_data t = {.code = SAME, .data_size = n[i], .data.ptr.buffer = (uint64_t)big};
        if (n[i] > sizeof big) t.data.ptr.buffer = (uint64_t)mmap(NULL, n[i], PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        cmd(BC_TRANSACTION);
        put(&t, sizeof t);
        struct event e;
        do next(&e); while (e.c != BR_REPLY && e.c != BR_FAILED_REPLY && e.c != BR_DEAD_REPLY);
        if (e.c == BR_REPLY) { add(" %s", *(uint32_t *)e.t.data.ptr.buffer == 0x07070707 ? "right" : "wrong"); drop(&e.t); }
        char what[40];
        snprintf(what, sizeof what, "%d KB", (int)(n[i] >> 10));
        show(what);
    }
    (void)p;
    int held_calls = 0;
    struct event e;
    for (; held_calls < 20; held_calls++) {
        struct binder_transaction_data t = {.code = HOLD, .data_size = 100 << 10, .data.ptr.buffer = (uint64_t)big};
        cmd(BC_TRANSACTION);
        put(&t, sizeof t);
        do next(&e); while (e.c != BR_REPLY && e.c != BR_FAILED_REPLY);
        if (e.c != BR_REPLY) break;
        drop(&e.t);
    }
    printf("calls of 100 KB until the server's buffer is full: %d\n", held_calls);
    printf("freed %u\n", call32(0, FREE_HELD));
    int async = 0;
    for (; async < 20; async++) {
        struct binder_transaction_data t = {.code = HOLD, .flags = TF_ONE_WAY, .data_size = 100 << 10, .data.ptr.buffer = (uint64_t)big};
        cmd(BC_TRANSACTION);
        put(&t, sizeof t);
        do next(&e); while (e.c != BR_TRANSACTION_COMPLETE && e.c != BR_FAILED_REPLY);
        if (e.c == BR_FAILED_REPLY) break;
    }
    printf("one-way calls get half of it: %d\n", async);
    uint32_t total = 0;
    for (int i = 0; i < 40 && total < (uint32_t)async; i++) { total += call32(0, FREE_HELD); usleep(3000); }
    printf("freed %u\n", total);
    *seen = 0;
    call(0, SAME, 0, NULL, NULL);
    show("and there is room again");
    drop(&last.t);
    flush();
}

static void gather(void) {
    char deep[8] = "deep";
    struct { char *text; uint64_t n; } outer = {deep, 5};
    struct { uint64_t start; struct binder_buffer_object a, b; } o = {0,  // the first object can't be at 0
        {.hdr.type = BINDER_TYPE_PTR, .buffer = (uint64_t)&outer, .length = 16},
        {.hdr.type = BINDER_TYPE_PTR, .flags = BINDER_BUFFER_FLAG_HAS_PARENT, .buffer = (uint64_t)deep, .length = 5, .parent = 0, .parent_offset = 0}};
    binder_size_t off[2] = {8, 8 + sizeof o.a};
    struct binder_transaction_data_sg t = {.transaction_data = {.code = GATHER, .data_size = sizeof o, .offsets_size = 16, .data.ptr = {(uint64_t)&o, (uint64_t)off}}, .buffers_size = 24};
    cmd(BC_TRANSACTION_SG);
    put(&t, sizeof t);
    struct event e;
    do next(&e); while (e.c != BR_REPLY && e.c != BR_FAILED_REPLY);
    last = e;
    struct binder_extended_error x = {0};
    ioctl(fd, BINDER_GET_EXTENDED_ERROR, &x);
    if (e.c != BR_REPLY) printf("error %d\n", x.param);
    show("  got");
    ok("data in several pieces, with pointers between them", r32(0) == 1 && r32(1) == 1);
    if (e.c == BR_REPLY) drop(&e.t);
    int one[2], two[2];
    pipe(one); pipe(two);
    int fds[2] = {one[1], two[1]};
    struct { uint64_t start; struct binder_buffer_object a; struct binder_fd_array_object f; } fo = {0,
        {.hdr.type = BINDER_TYPE_PTR, .buffer = (uint64_t)fds, .length = 8}, {.hdr.type = BINDER_TYPE_FDA, .num_fds = 2, .parent = 0, .parent_offset = 0}};
    binder_size_t off2[2] = {8, 8 + sizeof fo.a};
    struct binder_transaction_data_sg u = {.transaction_data = {.code = FD_ARRAY, .data_size = sizeof fo, .offsets_size = 16, .data.ptr = {(uint64_t)&fo, (uint64_t)off2}}, .buffers_size = 8};
    cmd(BC_TRANSACTION_SG);
    put(&u, sizeof u);
    do next(&e); while (e.c != BR_REPLY && e.c != BR_FAILED_REPLY);
    last = e;
    char b[8] = "", c[8] = "";
    ok("an array of files", r32(0) == 2 && r32(1) == 3 && r32(2) == 3 && read(one[0], b, 8) == 3 && read(two[0], c, 8) == 3 && !strcmp(b, "one") && !strcmp(c, "two"));
    ok("closed when its buffer is freed", r32(3) == 1);
}

// ---- death ---------------------------------------------------------------------------------

static void owner(void) {  // gives the server an object, then lives until told
    struct parcel p = {.n = 0};
    pobj(&p, BINDER_TYPE_BINDER, 0x7000, 0xc007, 0);
    call(0, KEEP, 0, &p, NULL);
    drop(&last.t);
    cmd(BC_ENTER_LOOPER);
    flush();
    atomic_store(&sh->go, 1);
    struct event e;
    while (!next(&e)) if (e.c == BR_TRANSACTION) on_call(&e);
}
static pid_t spawn(void (*f)(void)) { pid_t p = fork(); if (!p) { if (attach()) _exit(1); f(); _exit(0); } return p; }
static uint32_t take(void) { call(0, GIVE, 0, NULL, NULL); if (last.c != BR_REPLY || !last.t.offsets_size) return 0; struct flat_binder_object o = robj(&last.t, 0); cmd32(BC_INCREFS, o.handle); cmd32(BC_ACQUIRE, o.handle); drop(&last.t); flush(); return o.handle; }
static void watch(uint32_t c, uint32_t handle, uint64_t cookie) { struct binder_handle_cookie h = {handle, cookie}; cmd(c); put(&h, sizeof h); }

static void death(void) {
    atomic_store(&sh->go, 0);
    pid_t p = spawn(owner);
    until(&sh->go, 1);
    uint32_t h = take();
    *seen = 0;
    struct parcel q = {.n = 0};
    p32(&q, 5);
    call(h, BACK, 0, &q, NULL);
    ok("a call between two clients", r32(0) == 7);
    drop(&last.t);
    watch(BC_REQUEST_DEATH_NOTIFICATION, h, 0xdead);
    flush();
    *seen = 0;
    struct event e = {0};
    kill(p, SIGKILL);
    while (e.c != BR_DEAD_BINDER && !next(&e)) {}
    printf("cookie %llx,", (long long)e.cookie);
    show(" its owner is killed");
    cmd64(BC_DEAD_BINDER_DONE, e.cookie);
    call(h, BACK, 0, &q, NULL);
    show("a call to it now");
    waitpid(p, NULL, 0);
    watch(BC_CLEAR_DEATH_NOTIFICATION, h, 0xdead);
    e.c = 0;
    while (e.c != BR_CLEAR_DEATH_NOTIFICATION_DONE && !next(&e)) {}
    show("stop watching");
    watch(BC_REQUEST_DEATH_NOTIFICATION, h, 0xdeae);
    e.c = 0;
    while (e.c != BR_DEAD_BINDER && !next(&e)) {}
    show("watch something already dead");
    cmd64(BC_DEAD_BINDER_DONE, e.cookie);
    flush();
    call32(0, DROP);
}
static void clear_alive(void) {
    atomic_store(&sh->go, 0);
    pid_t p = spawn(owner);
    until(&sh->go, 1);
    uint32_t h = take();
    *seen = 0;
    watch(BC_REQUEST_DEATH_NOTIFICATION, h, 0xaaaa);
    watch(BC_CLEAR_DEATH_NOTIFICATION, h, 0xaaaa);
    struct event e = {0};
    while (e.c != BR_CLEAR_DEATH_NOTIFICATION_DONE && !next(&e)) {}
    show("watch, then stop watching");
    kill(p, SIGKILL);
    waitpid(p, NULL, 0);
    call32(0, DROP);
}
static void server_dies(void) { call(0, DIE, 0, NULL, NULL); show("the server dies during a call"); call(0, SAME, 0, NULL, NULL); show("a call when it is gone"); }
static void thread_leaves(void) { call(0, LEAVE, 0, NULL, NULL); show("the server's thread leaves during a call"); }

// ---- waiting, threads --------------------------------------------------------------------------

static void waiting(void) {
    struct pollfd pf = {fd, POLLIN, 0};
    cmd(BC_ENTER_LOOPER);
    flush();
    ok("nothing to read yet", poll(&pf, 1, 0) == 0);
    int ep = epoll_create1(EPOLL_CLOEXEC);
    struct epoll_event ev = {.events = EPOLLIN, .data.u64 = 0x123456789abcull}, got = {0};
    ok("wait with epoll", !epoll_ctl(ep, EPOLL_CTL_ADD, fd, &ev) && epoll_wait(ep, &got, 1, 20) == 0);
    struct parcel p = {.n = 0};
    pobj(&p, BINDER_TYPE_BINDER, 0x9000, 0xc009, 0);
    call(0, KEEP, 0, &p, NULL);
    drop(&last.t);
    flush();
    pid_t c = fork();
    if (!c) { close(fd); attach(); uint32_t h = take(); struct parcel q = {.n = 0}; p32(&q, 9); call(h, BACK, 0, &q, NULL); _exit(r32(0) == 11 ? 0 : 1); }
    int n = epoll_wait(ep, &got, 1, 5000);
    ok("another process calls and epoll tells", n == 1 && got.events == EPOLLIN && got.data.u64 == 0x123456789abcull);
    ok("poll agrees", poll(&pf, 1, 0) == 1 && pf.revents & POLLIN);
    *seen = 0;
    struct event e = {0};
    while (e.c != BR_TRANSACTION && !next(&e)) {}
    on_call(&e);
    int st = 1;
    waitpid(c, &st, 0);
    ok("the call is answered", st == 0);
    fcntl(fd, F_SETFL, O_NONBLOCK);
    while (!next(&e)) {}
    fcntl(fd, F_SETFL, 0);
    ok("nothing left to read", epoll_wait(ep, &got, 1, 0) == 0);
    call32(0, DROP);
}
static void on_alarm(int s) { (void)s; }
static void interrupted(void) {
    struct sigaction a = {.sa_handler = on_alarm};
    sigaction(SIGUSR1, &a, NULL);
    pid_t me = getpid(), c = fork();
    if (!c) { usleep(30000); kill(me, SIGUSR1); _exit(0); }
    struct event e;
    ok("a thread's first request never waits", next(&e) == 0 && e.c == BR_NOOP);
    int first = next(&e);
    ok("a signal interrupts waiting", first == -EINTR);
    waitpid(c, NULL, 0);
    if (!(c = fork())) { usleep(30000); kill(me, SIGUSR1); _exit(0); }
    struct parcel p = {.n = 0};
    p32(&p, 80);
    send(BC_TRANSACTION, 0, NAP, 0, &p);
    int breaks = 0, r;
    do { r = next(&e); if (r == -EINTR) breaks++; } while (r == -EINTR || (r == 0 && e.c != BR_REPLY));
    ok("a call goes on after a signal", breaks == 1 && r == 0 && *(uint32_t *)e.t.data.ptr.buffer == 1);
    waitpid(c, NULL, 0);
}

static atomic_int storms;
static void on_storm(int s) { (void)s; atomic_fetch_add(&storms, 1); }
static void storm(void) {  // calls while signals keep arriving: every reply must still come, once
    struct sigaction a = {.sa_handler = on_storm, .sa_flags = SA_RESTART};
    sigaction(SIGUSR1, &a, NULL);
    pid_t me = getpid(), c = fork();
    if (!c) for (;;) { kill(me, SIGUSR1); usleep(30); }
    int bad = 0;
    for (uint32_t i = 0; i < 20000 || (atomic_load(&storms) < 200 && i < 400000); i++) {
        struct parcel p = {.n = 0};
        struct event e = {0};
        p32(&p, i);
        send(BC_TRANSACTION, 0, SAME, 0, &p);
        int r;
        do r = next(&e); while (r == -EINTR || (r == 0 && e.c != BR_REPLY && e.c != BR_FAILED_REPLY));
        bad += r || e.c != BR_REPLY || *(uint32_t *)e.t.data.ptr.buffer != i;
        if (e.c == BR_REPLY) drop(&e.t);
        *seen = 0;
    }
    kill(c, SIGKILL);
    waitpid(c, NULL, 0);
    ok("20,000 calls under constant signals", !bad && storms >= 200);
}

static void *napper(void *a) { struct parcel p = {.n = 0}; p32(&p, 60); call(0, NAP, 0, &p, NULL); *(uint32_t *)a = r32(0); drop(&last.t); flush(); ioctl(fd, BINDER_THREAD_EXIT, 0); return NULL; }
static void pool(void) {
    struct parcel p = {.n = 0};
    p32(&p, 7);
    call(0, POOL, 0, &p, NULL);
    drop(&last.t);
    flush();
    pthread_t t[8];
    uint32_t r[8] = {0};
    struct timespec a, b;
    clock_gettime(CLOCK_MONOTONIC, &a);
    for (int i = 0; i < 8; i++) pthread_create(&t[i], NULL, napper, &r[i]);
    int good = 1;
    for (int i = 0; i < 8; i++) { pthread_join(t[i], NULL); good &= r[i] == 1; }
    clock_gettime(CLOCK_MONOTONIC, &b);
    long ms = (b.tv_sec - a.tv_sec) * 1000 + (b.tv_nsec - a.tv_nsec) / 1000000;
    ok("eight calls at once, served by a pool that grows", good && ms < 200);
}

// ---- many processes at once --------------------------------------------------------------------

static void *hammer(void *a) {
    unsigned seed = (unsigned)(uintptr_t)a * 7919 + (unsigned)getpid();
    long bad = 0;
    for (int i = 0; i < 400; i++) {
        struct parcel p = {.n = 0};
        int n = rand_r(&seed) % 200;
        for (int k = 0; k < n; k++) p32(&p, (uint32_t)rand_r(&seed));
        struct event e = {0};
        send(BC_TRANSACTION, 0, SAME, 0, &p);
        do { if (next(&e)) break; } while (e.c != BR_REPLY && e.c != BR_FAILED_REPLY && e.c != BR_DEAD_REPLY);
        if (e.c != BR_REPLY || e.t.data_size != p.n || memcmp((void *)e.t.data.ptr.buffer, p.d, p.n)) bad++;
        if (e.c == BR_REPLY) drop(&e.t);
        *seen = 0;
    }
    flush();
    ioctl(fd, BINDER_THREAD_EXIT, 0);
    return (void *)bad;
}
static void crowd(void) {
    pthread_t t[4];
    long bad = 0;
    for (long i = 0; i < 4; i++) pthread_create(&t[i], NULL, hammer, (void *)i);
    for (int i = 0; i < 4; i++) { void *r; pthread_join(t[i], &r); bad += (long)r; }
    _exit(bad ? 1 : 0);
}

static void speed(void) {
    struct timespec a, b;
    struct parcel p = {.n = 100};
    int n = 5000;
    for (int round = 0; round < 2; round++) {
        clock_gettime(CLOCK_MONOTONIC, &a);
        for (int i = 0; i < n; i++) { call(0, SAME, 0, &p, NULL); drop(&last.t); *seen = 0; }
        clock_gettime(CLOCK_MONOTONIC, &b);
    }
    fprintf(stderr, "a call and its reply: %.1f us\n", ((double)(b.tv_sec - a.tv_sec) * 1e9 + (double)(b.tv_nsec - a.tv_nsec)) / 1000 / n);
}

int main(int argc, char **argv) {
    if (argc > 1) only = argv[1];  // the name of one of the functions above
    signal(SIGPIPE, SIG_IGN);
    sh = mmap(NULL, 1 << 16, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    int st;
    if (attach()) { printf("can't open binder: %s\n", strerror(errno)); return 1; }
    call(0, SAME, 0, NULL, NULL);
    show("no context manager");
    close(fd);
    munmap(map, MAP_SIZE);
    pid_t s = server();
    client(basics);
    fflush(stdout);
    if (!fork()) { if (setgid(2000) || setuid(2000) || attach()) printf("can't open as another user\n"); else other_user(); fflush(stdout); _exit(0); }
    wait(NULL);
    client(objects);
    client(one_way);
    client(files);
    client(sizes);
    client(gather);
    client(death);
    client(clear_alive);
    client(waiting);
    client(interrupted);
    client(storm);
    client(speed);
    client(pool);
    if (only) return client(quit);
    fflush(stdout);
    pid_t c[6];
    for (int i = 0; i < 6; i++) c[i] = spawn(crowd);
    int good = 1;
    for (int i = 0; i < 6; i++) { waitpid(c[i], &st, 0); good &= st == 0; }
    ok("24 threads in 6 processes, 9,600 calls", good);
    for (int i = 0; i < 6; i++) c[i] = spawn(crowd);
    usleep(5000);
    for (int i = 0; i < 6; i += 2) kill(c[i], SIGKILL);
    good = 1;
    for (int i = 0; i < 6; i++) { waitpid(c[i], &st, 0); good &= i % 2 ? st == 0 : 1; }
    ok("the same with half of them killed on the way", good);
    client(quit);
    ok("the server leaves when asked", waitpid(s, &st, 0) == s && st == 0);
    s = server();
    client(thread_leaves);
    kill(s, SIGKILL);
    waitpid(s, NULL, 0);
    s = server();
    client(server_dies);
    waitpid(s, &st, 0);
    ok("a new server can take over", (s = server()) > 0 && client(quit) == 0 && waitpid(s, &st, 0) == s && st == 0);
    return 0;
}
