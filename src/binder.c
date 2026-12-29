// Binder inside a process: turns what it asks of /dev/binder into messages for the broker.
#include <errno.h>
#include <fcntl.h>
#include <mach/mach_vm.h>
#include <servers/bootstrap.h>
#include <signal.h>
#include <spawn.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <sys/event.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>
#include "binder.h"
#include "world.h"

kern_return_t fileport_makeport(int fd, mach_port_t *port);
int fileport_makefd(mach_port_t port);

struct owned { uint64_t buffer; uint32_t count; int *fds; struct owned *next; };
struct binder {
    uint32_t proc;
    int pid;                   // a forked child can't use its parent's
    mach_port_t life;          // the broker sees it go when we do, and pokes it when there is something to read
    char *rw;                  // our own view of the buffer. Android's can't be written.
    uint64_t size;
    _Atomic int poller;        // the thread that waits with poll or epoll
    pthread_mutex_t lock;
    struct owned *owned;       // descriptors that are closed together with a message
};
static mach_port_t broker;
static pthread_mutex_t broker_lock = PTHREAD_MUTEX_INITIALIZER;

// ---- talking to the broker -----------------------------------------------------------------

static void start_broker(void) {
    posix_spawn_file_actions_t files_;
    posix_spawnattr_t attr;
    sigset_t none, all;
    sigemptyset(&none);
    sigfillset(&all);
    posix_spawnattr_init(&attr);
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_CLOEXEC_DEFAULT | POSIX_SPAWN_SETSIGDEF | POSIX_SPAWN_SETSIGMASK);
    posix_spawnattr_setsigdefault(&attr, &all);
    posix_spawnattr_setsigmask(&attr, &none);
    posix_spawn_file_actions_init(&files_);
    for (int i = 0; i < 3; i++) posix_spawn_file_actions_addopen(&files_, i, "/dev/null", O_RDWR, 0);
    char *argv[] = {opt.engine, "--broker", opt.run, NULL}, *env[] = {NULL};
    pid_t pid;
    int e = posix_spawn(&pid, opt.engine, &files_, &attr, argv, env);
    posix_spawn_file_actions_destroy(&files_);
    posix_spawnattr_destroy(&attr);
    if (e) die("can't start the binder broker: %s", strerror(e));
    while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) {}
}

static bool find_broker(void) {
    char name[64];
    broker_name(name);
    pthread_mutex_lock(&broker_lock);
    for (int i = 0; !broker && i < 50; i++) {
        if (!bootstrap_look_up(bootstrap_port, name, &broker)) break;
        broker = 0;
        start_broker();
    }
    pthread_mutex_unlock(&broker_lock);
    return broker;
}

static mach_port_t reply_port(struct thread *t) {
    if (!t->reply_port) {
        mach_port_options_t o = {.flags = 0};
        if (mach_port_construct(mach_task_self(), &o, 0, &t->reply_port)) die("no more Mach ports");
    }
    return t->reply_port;
}

// Send what is in `m` and wait for the answer, which replaces it. NULL if the broker is gone.
static struct answer *ask(struct thread *t, struct msg *m, const char *end, uint32_t room) {
    m->h.msgh_bits |= MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND, MACH_MSG_TYPE_MAKE_SEND_ONCE);
    m->h.msgh_remote_port = broker;
    m->h.msgh_local_port = reply_port(t);
    m->h.msgh_voucher_port = 0;
    m->h.msgh_size = (mach_msg_size_t)((end - (char *)m + 3) & ~3);
    kern_return_t k = mach_msg(&m->h, MACH_SEND_MSG | MACH_RCV_MSG, m->h.msgh_size, room, t->reply_port, 0, 0);
    if (!k && m->h.msgh_id == B_ANSWER) return (struct answer *)msg_rest(m);
    if (k > MACH_SEND_IN_PROGRESS && k < MACH_RCV_IN_PROGRESS) mach_msg_destroy(&m->h);
    if (opt.trace) note("binder: no answer from the broker (%#x)", k);
    return NULL;
}

// A request without contents
static int32_t simple(struct thread *t, struct request *q, const mach_port_t *ports, uint32_t n, uint8_t *arg, uint32_t *proc) {
    _Alignas(16) char room[512];
    struct msg *m = (struct msg *)room;
    char *p = msg_make(m, ports, n, MACH_MSG_TYPE_MAKE_SEND, NULL, 0);
    if (q->op == B_MAP) ((mach_msg_port_descriptor_t *)(m + 1))->disposition = MACH_MSG_TYPE_COPY_SEND;
    q->tid = t->tid;
    memcpy(p, q, sizeof *q);
    m->h.msgh_id = (int)q->op;
    struct answer *a = ask(t, m, p + sizeof *q, sizeof room);
    if (!a) return -1000;
    if (arg) memcpy(arg, a->arg, 24);
    if (proc) *proc = a->proc;
    return a->result;
}

// A socket is about to go to another process, or has arrived there: see broker.c. No answer, because the order is enough.
static bool tell(uint32_t op, uint64_t which, mach_port_t port) {
    _Alignas(16) char room[512];
    struct msg *m = (struct msg *)room;
    char *p = msg_make(m, &port, port != 0, MACH_MSG_TYPE_COPY_SEND, NULL, 0);
    struct request q = {.op = op, .addr = which};
    memcpy(p, &q, sizeof q);
    m->h.msgh_bits |= MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND, 0);
    m->h.msgh_remote_port = broker;
    m->h.msgh_local_port = m->h.msgh_voucher_port = 0;
    m->h.msgh_id = (int)op;
    m->h.msgh_size = (mach_msg_size_t)(p + sizeof q - room);
    return !mach_msg(&m->h, MACH_SEND_MSG, m->h.msgh_size, 0, 0, 0, 0);
}
void socket_leaves(int fd, uint64_t which) {
    mach_port_t port = 0;
    if (fileport_makeport(fd, &port)) return;
    for (int i = 0; i < 10 && find_broker() && !tell(B_HOLD, which, port); i++) { mach_port_deallocate(mach_task_self(), broker); broker = 0; }
    mach_port_deallocate(mach_task_self(), port);
}
void socket_arrives(uint64_t which) { if (find_broker()) tell(B_GOT, which, 0); }

// From a signal handler: the thread it interrupted may be waiting in the broker.
void binder_interrupt(struct thread *t) {
    _Alignas(16) char room[512];
    struct msg *m = (struct msg *)room;
    char *p = msg_make(m, NULL, 0, 0, NULL, 0);
    struct request q = {.op = B_CANCEL, .proc = t->binder_wait - 1, .tid = t->tid};
    memcpy(p, &q, sizeof q);
    m->h.msgh_bits |= MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND, 0);
    m->h.msgh_remote_port = broker;
    m->h.msgh_local_port = m->h.msgh_voucher_port = 0;
    m->h.msgh_id = B_CANCEL;
    m->h.msgh_size = (mach_msg_size_t)(p + sizeof q - room);
    mach_msg(&m->h, MACH_SEND_MSG, m->h.msgh_size, 0, 0, 0, 0);
}

// ---- open, map, close, poll ----------------------------------------------------------------

int binder_device(const char *path) {
    static const char *const names[] = {"binder", "hwbinder", "vndbinder"};
    if (strncmp(path, "/dev/", 5)) return -1;
    path += strncmp(path + 5, "binderfs/", 9) ? 5 : 14;
    for (int i = 0; i < 3; i++) if (!strcmp(path, names[i])) return i;
    return -1;
}

long binder_open(struct thread *t, int device, uint64_t flags) {
    struct binder *b = keep_new(sizeof *b);
    pthread_mutex_init(&b->lock, NULL);
    b->pid = getpid();
    int kq = kqueue();
    if (kq < 0) { keep_free(b); return err(-1); }
    mach_port_options_t o = {.flags = 0};
    if (mach_port_construct(mach_task_self(), &o, 0, &b->life)) die("no more Mach ports");
    struct kevent k;
    EV_SET(&k, b->life, EVFILT_MACHPORT, EV_ADD, 0, 0, NULL);
    kevent(kq, &k, 1, NULL, 0, NULL);
    int32_t r = -1000;
    for (int i = 0; r == -1000 && i < 10 && find_broker(); i++) {
        struct request q = {.op = B_OPEN, .cmd = (uint32_t)device, .euid = me->uid[1], .pid = (uint32_t)pid_in(b->pid)};
        r = simple(t, &q, &b->life, 1, NULL, &b->proc);
        if (r == -1000) { mach_port_deallocate(mach_task_self(), broker); broker = 0; }  // it was just leaving
    }
    if (r < 0) die("the binder broker doesn't answer");
    return file_add(kq, FILE_BINDER, flags, b) ? kq : -24;
}

void binder_close(struct binder *b) {
    struct thread *t = thread_self();
    if (b->pid == getpid()) {
        struct request q = {.op = B_CLOSE, .proc = b->proc};
        simple(t, &q, NULL, 0, NULL, NULL);
        mach_port_destruct(mach_task_self(), b->life, 0, 0);
    }
    if (b->rw) munmap(b->rw, PAGE_UP(b->size));
    keep_free(b);
}

// The buffer that messages arrive in: the broker writes, Android reads.
long binder_map(struct thread *t, struct file *f, uint64_t at, uint64_t len, int prot, bool fixed) {
    struct binder *b = f->data;
    if (prot & (PROT_WRITE | PROT_EXEC)) return -1;
    if (b->pid != getpid()) return -22;
    if (b->rw) return -16;
    uint64_t size = len > 4 << 20 ? 4 << 20 : len;
    memory_object_size_t whole = PAGE_UP(size);
    mach_port_t entry = 0;
    mach_vm_address_t rw = place, ro = at;
    if (mach_make_memory_entry_64(mach_task_self(), &whole, 0, MAP_MEM_NAMED_CREATE | VM_PROT_READ | VM_PROT_WRITE, &entry, 0)) return -12;
    kern_return_t k = mach_vm_map(mach_task_self(), &rw, whole, 0, VM_FLAGS_ANYWHERE, entry, 0, FALSE, VM_PROT_READ | VM_PROT_WRITE, VM_PROT_READ | VM_PROT_WRITE, VM_INHERIT_NONE);
    if (!k) k = mach_vm_map(mach_task_self(), &ro, whole, 0, fixed ? VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE : VM_FLAGS_ANYWHERE, entry, 0, FALSE, VM_PROT_READ, VM_PROT_READ, VM_INHERIT_NONE);
    int32_t r = -12;
    if (!k) {
        struct request q = {.op = B_MAP, .proc = b->proc, .addr = ro, .size = size};
        r = simple(t, &q, &entry, 1, NULL, NULL);
    }
    mach_port_deallocate(mach_task_self(), entry);
    if (r < 0) return r;
    b->size = size;
    b->rw = (char *)rw;
    return (long)ro;
}

// This thread is about to wait for the descriptor: ask the broker to tell when there is work.
void binder_polled(struct thread *t, struct file *f) {
    struct binder *b = f->data;
    if (b->poller == t->tid || b->pid != getpid()) return;
    struct request q = {.op = B_POLL, .proc = b->proc};
    if (!simple(t, &q, NULL, 0, NULL, NULL)) b->poller = t->tid;
}

// Forget pokes from before this answer. If a newer one is among them, put it back.
static void forget_pokes(int kq, struct binder *b, uint32_t epoch) {
    _Alignas(16) char room[512];
    struct msg *m = (struct msg *)room;
    bool newer = false;
    while (!mach_msg(&m->h, MACH_RCV_MSG | MACH_RCV_TIMEOUT, 0, sizeof room, b->life, 0, 0))
        newer |= (int32_t)(((struct answer *)msg_rest(m))->epoch - epoch) >= 0;
    if (!newer) {  // an epoll that watches the kqueue believes in the message until the kqueue looks again
        struct kevent k;
        kevent(kq, NULL, 0, &k, 1, &(struct timespec){0, 0});
        return;
    }
    char *p = msg_make(m, NULL, 0, 0, NULL, 0);
    struct answer a = {.op = B_POKE, .epoch = epoch};
    memcpy(p, &a, sizeof a);
    m->h.msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_MAKE_SEND, 0);
    m->h.msgh_remote_port = b->life;
    m->h.msgh_local_port = m->h.msgh_voucher_port = 0;
    m->h.msgh_id = B_POKE;
    m->h.msgh_size = (mach_msg_size_t)(p + sizeof a - room);
    mach_msg(&m->h, MACH_SEND_MSG | MACH_SEND_TIMEOUT, m->h.msgh_size, 0, 0, 0, 0);
}

// ---- reading and writing -------------------------------------------------------------------

struct outgoing { char *at; mach_port_t ports[MAX_PORTS]; uint32_t nports; };

static void add_file(struct outgoing *o, int fd) {
    if (o->nports == MAX_PORTS) return;
    mach_port_t p = 0;
    if (fcntl(fd, F_GETFD) < 0 || fileport_makeport(fd, &p)) p = 0;  // the broker refuses the message
    o->ports[o->nports++] = p;
}

// Copy a message's contents: data, offsets, and the pieces and files its objects point to.
static void add_contents(struct outgoing *o, const struct txn_data *d, uint64_t pieces) {
    struct payload *pl = (struct payload *)o->at;
    char *data = o->at + sizeof *pl;
    uint64_t *offsets = (uint64_t *)(data + UP8(d->data_size));
    uint32_t before = o->nports;
    memcpy(data, (void *)d->buffer, d->data_size);
    memcpy(offsets, (void *)d->offsets, d->offsets_size);
    o->at = (char *)offsets + UP8(d->offsets_size);
    char *end = o->at + pieces;
    for (uint64_t i = 0; i < d->offsets_size / 8; i++) {
        uint32_t type;
        if (d->data_size < 4 || offsets[i] > d->data_size - 4) break;
        memcpy(&type, data + offsets[i], 4);
        if (!obj_size(type) || offsets[i] + obj_size(type) > d->data_size) break;
        if (type == OBJ_FD) {
            struct obj f;
            memcpy(&f, data + offsets[i], sizeof f);
            add_file(o, (int)f.handle);
        } else if (type == OBJ_PTR) {
            struct obj_ptr p;
            memcpy(&p, data + offsets[i], sizeof p);
            if (p.length > pieces || UP8(p.length) > (uint64_t)(end - o->at)) break;
            memcpy(o->at, (void *)p.buffer, p.length);
            o->at += UP8(p.length);
        } else if (type == OBJ_FD_ARRAY) {
            struct obj_fds f;
            struct obj_ptr p;
            memcpy(&f, data + offsets[i], sizeof f);
            if (f.parent >= i || f.count > MAX_PORTS) break;
            memcpy(&p, data + offsets[f.parent], sizeof p);
            if (p.type != OBJ_PTR || f.count * 4 > p.length || f.parent_offset > p.length - f.count * 4) break;
            for (uint64_t k = 0; k < f.count; k++) add_file(o, ((int *)(p.buffer + f.parent_offset))[k]);
        }
    }
    *pl = (struct payload){(uint32_t)(o->at - data), o->nports - before};
}

static void close_owned(struct binder *b, uint64_t buffer) {
    struct owned *found = NULL;
    pthread_mutex_lock(&b->lock);
    for (struct owned **p = &b->owned; *p; p = &(*p)->next) if ((*p)->buffer == buffer) { found = *p; *p = found->next; break; }
    pthread_mutex_unlock(&b->lock);
    if (!found) return;
    for (uint32_t i = 0; i < found->count; i++) { file_close(found->fds[i]); close(found->fds[i]); }
    keep_free(found->fds);
    keep_free(found);
}

// Files that came with a message: give them numbers here and put those into the message.
static void take_files(struct binder *b, struct msg *m, const struct answer *a, const char *bytes) {
    const struct file_slot *s = (const struct file_slot *)(bytes + a->bytes);
    const mach_msg_port_descriptor_t *d = (const mach_msg_port_descriptor_t *)(m + 1);
    struct owned *own = NULL;
    for (uint32_t i = 0; i < a->files; i++) {
        struct file_slot slot;
        memcpy(&slot, &s[i], sizeof slot);
        int fd = fileport_makefd(d[i].name);
        mach_port_deallocate(mach_task_self(), d[i].name);
        if (fd >= 0) { fcntl(fd, F_SETFD, FD_CLOEXEC); file_adopt(fd); }
        memcpy(b->rw + slot.offset, &fd, 4);
        if (!slot.owned || fd < 0) continue;
        if (!own) {
            own = keep_new(sizeof *own);
            own->fds = keep_new(a->files * sizeof(int));
            memcpy(&own->buffer, bytes + a->bytes - 64 + offsetof(struct txn_data, buffer), 8);  // the message comes last
        }
        own->fds[own->count++] = fd;
    }
    if (!own) return;
    pthread_mutex_lock(&b->lock);
    own->next = b->owned;
    b->owned = own;
    pthread_mutex_unlock(&b->lock);
}

static long write_read(struct thread *t, int kq, struct file *f, struct write_read *w) {
    struct binder *b = f->data;
    _Alignas(16) char room[MSG_ROOM + 1024];
    struct msg *m = (struct msg *)room;
    for (;;) {
        const char *in = (const char *)(w->write_buffer + w->write_consumed);
        uint64_t size = w->write_size > w->write_consumed ? w->write_size - w->write_consumed : 0;
        uint64_t space = w->read_size > w->read_consumed ? w->read_size - w->read_consumed : 0;
        if (size > 1 << 20) size = 1 << 20;
        // How much is there to send?
        uint64_t need = UP8(size);
        for (uint64_t at = 0; at + 4 <= size;) {
            uint32_t cmd;
            memcpy(&cmd, in + at, 4);
            uint64_t next = at + 4 + ARG_SIZE(cmd);
            if (next > size) break;
            if (cmd == BC_TRANSACTION || cmd == BC_REPLY || cmd == BC_TRANSACTION_SG || cmd == BC_REPLY_SG) {
                struct txn_data d;
                uint64_t pieces = 0;
                memcpy(&d, in + at + 4, sizeof d);
                if (ARG_SIZE(cmd) == 72) memcpy(&pieces, in + at + 68, 8);
                need += sizeof(struct payload);
                if (d.data_size <= 8 << 20 && d.offsets_size <= 8 << 20 && pieces <= 8 << 20) need += UP8(d.data_size) + UP8(d.offsets_size) + UP8(pieces);
            } else if (cmd == BC_FREE_BUFFER && b->owned) {
                uint64_t buffer;
                memcpy(&buffer, in + at + 4, 8);
                close_owned(b, buffer);
            }
            at = next;
        }
        // Build it in the message, or apart when it is big.
        struct request q = {.op = B_RW, .proc = b->proc, .tid = t->tid, .write_size = (uint32_t)size, .read_size = space > 1 << 20 ? 1 << 20 : (uint32_t)space, .no_wait = (uint32_t)f->nonblock};
        mach_vm_address_t apart = 0;
        char *start = msg_make(m, NULL, 0, 0, NULL, 0) + sizeof q;
        if (need > MSG_INLINE) {
            if (mach_vm_allocate(mach_task_self(), &apart, need, VM_FLAGS_ANYWHERE)) return -12;
            start = (char *)apart;
        }
        struct outgoing o;
        o.at = start + UP8(size);
        o.nports = 0;
        memcpy(start, in, size);
        for (uint64_t at = 0; at + 4 <= size;) {
            uint32_t cmd;
            memcpy(&cmd, start + at, 4);
            uint64_t next = at + 4 + ARG_SIZE(cmd);
            if (next > size) break;
            if (cmd == BC_TRANSACTION || cmd == BC_REPLY || cmd == BC_TRANSACTION_SG || cmd == BC_REPLY_SG) {
                struct txn_data d;
                uint64_t pieces = 0;
                memcpy(&d, start + at + 4, sizeof d);
                if (ARG_SIZE(cmd) == 72) memcpy(&pieces, start + at + 68, 8);
                if (d.data_size > 8 << 20 || d.offsets_size > 8 << 20 || pieces > 8 << 20) {  // the broker will find it too big
                    *(struct payload *)o.at = (struct payload){0, 0};
                    o.at += sizeof(struct payload);
                } else {
                    add_contents(&o, &d, pieces);
                }
            }
            at = next;
        }
        q.bytes = (uint32_t)(o.at - start);
        char *p, *end;
        if (apart) {
            p = msg_make(m, o.ports, o.nports, MACH_MSG_TYPE_MOVE_SEND, (void *)apart, (uint32_t)need);
            end = p + sizeof q;
        } else {
            uint32_t len = q.bytes;
            if (o.nports) {
                char *to = (char *)UP8((uint64_t)((char *)(m + 1) + o.nports * sizeof(mach_msg_port_descriptor_t)));
                memmove(to + sizeof q, start, len);
                p = msg_make(m, o.ports, o.nports, MACH_MSG_TYPE_MOVE_SEND, NULL, 0);
            } else {
                p = start - sizeof q;
            }
            end = p + sizeof q + len;
        }
        // From here on, a signal makes the broker answer at once.
        if (space) {
            atomic_store(&t->binder_wait, b->proc + 1);
            if (signals_waiting(t)) q.no_wait = 2;
        }
        memcpy(p, &q, sizeof q);
        m->h.msgh_id = B_RW;
        struct answer *r = ask(t, m, end, sizeof room), a;
        atomic_store(&t->binder_wait, 0);
        if (!r) return -22;
        memcpy(&a, r, sizeof a);
        const char *bytes = (const char *)r + sizeof a;
        if (a.files) take_files(b, m, &a, bytes);
        if (b->poller) forget_pokes(kq, b, a.epoch);
        w->write_consumed += a.consumed;
        if (a.bytes) { memcpy((void *)(w->read_buffer + w->read_consumed), bytes, a.bytes); w->read_consumed += a.bytes; }
        if (a.result == -11 && q.no_wait == 2) a.result = -4;
        if (a.result == -4 && !signals_waiting(t)) continue;  // a signal Android never sees
        t->no_restart = a.result == -4;
        return a.result;
    }
}

long binder_ioctl(struct thread *t, int fd, struct file *f, uint32_t cmd, uint64_t arg) {
    struct binder *b = f->data;
    if (b->pid != getpid()) return -22;
    if (cmd == BINDER_WRITE_READ) {
        struct write_read w;
        memcpy(&w, (void *)arg, sizeof w);
        long r = write_read(t, fd, f, &w);
        memcpy((void *)arg, &w, sizeof w);
        return r;
    }
    if (cmd == BINDER_VERSION) { *(int32_t *)arg = 8; return 0; }
    struct request q = {.op = B_CONTROL, .proc = b->proc, .cmd = cmd};
    uint32_t n = ARG_SIZE(cmd) > 24 ? 24 : ARG_SIZE(cmd);
    if (cmd != BINDER_THREAD_EXIT && n && (arg || cmd != 0x40046207)) memcpy(q.arg, (void *)arg, n);  // old service managers register with NULL
    uint8_t out[24];
    int32_t r = simple(t, &q, NULL, 0, out, NULL);
    if (r == -1000) return -22;
    if (r >= 0 && cmd >> 31) memcpy((void *)arg, out, n);
    return r;
}

void binder_after_fork(struct thread *t) {
    pthread_mutex_init(&broker_lock, NULL);
    broker = 0;
    t->reply_port = 0;
    t->binder_wait = 0;
}
