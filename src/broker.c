// The broker: the process that knows every binder object, who refers to it, and who waits for what.
// On Linux this is the binder driver. There is one broker for each folder of Android files; the first
// process that opens binder starts it, and it leaves when nobody has used it for a while.
//
// It has one thread and handles one message at a time, so nothing here needs a lock. A process sends
// what it would tell the driver; if its thread wants something to read, the broker answers once there
// is something. Contents go straight into the receiver's mapped buffer, which the broker maps as well.
#include <fcntl.h>
#include <mach/mach_vm.h>
#include <pthread/qos.h>
#include <servers/bootstrap.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "binder.h"
#include "engine.h"

#define L_EPERM 1
#define L_EINTR 4
#define L_EBADF 9
#define L_EAGAIN 11
#define L_EBUSY 16
#define L_EINVAL 22
#define L_ENOSPC 28
#define L_ESRCH 3

// ---- what there is -------------------------------------------------------------------------

enum kind { W_CALL, W_COMPLETE, W_NODE, W_DEAD, W_DEAD_THEN_CLEAR, W_CLEARED, W_ERROR };
struct work { struct work *next, *prev; struct list *on; enum kind kind; };
struct list { struct work *first, *last; };

struct node {               // an object that some process offers
    struct work w;          // on a list when its owner has to be told about references
    struct proc *owner;     // NULL once that process is gone
    uint64_t ptr, cookie;
    uint32_t flags;
    int strong, weak;       // who needs it: references of other processes, and messages on their way
    bool told_strong, told_weak, ack_strong, ack_weak;  // what the owner knows, and whether it has confirmed
    bool one_way_busy;      // one-way calls to an object are delivered one after the other
    struct list one_way;
    struct ref *refs;
    struct node *next;
};
struct death { struct work w; uint64_t cookie; struct proc *p; };
struct ref {                // a process's handle to another one's object
    uint32_t handle;
    struct node *n;
    struct proc *p;
    int strong, weak;
    struct death *death;
    struct ref *next;       // other processes' references to the same object
};
struct buffer { uint32_t at, size, data, offsets, pieces; struct call *c; struct node *n; bool one_way, delivered; struct buffer *next; };
struct call {               // a transaction or a reply
    struct work w;
    struct thr *from, *to;
    struct proc *to_proc;
    struct call *from_below, *to_below;  // what the caller, and what the answering thread, were doing before
    struct buffer *b;
    uint32_t code, flags;
    bool reply;
    int pid;
    uint32_t euid;
    uint32_t files;
    mach_port_t *ports;
    struct file_slot *slots;
    uint64_t context;       // offset of the caller's security context
};
struct error { struct work w; uint32_t cmd; };
struct thr {
    int tid;
    struct proc *p;
    struct list todo;
    bool ready;             // false: what's in todo can wait until something else arrives
    bool fresh;             // a thread's first request never waits
    bool looper;
    bool cancelled;         // a signal arrived before the request it should interrupt
    struct call *stack;     // calls it waits for or is answering, innermost first
    struct error failed, reply_failed;
    uint32_t error_cmd;
    int32_t error_param;
    mach_port_t waiting;    // reply port of its unfinished request
    uint32_t read_size, consumed;
    struct thr *next, *next_idle;
};
struct proc {
    uint32_t id, device, euid;
    int pid;
    mach_port_t life;       // gone when the process is; also receives a poke when there is something to poll for
    char *map;              // our view of its buffer
    uint64_t addr;
    uint32_t size, one_way_left;
    struct buffer *buffers;
    struct list todo, delivered_deaths;
    struct thr *threads, *idle;
    struct node *nodes[256];
    struct ref **refs;
    uint32_t refs_room;
    uint32_t max_threads, asked, started;
    struct thr *poller;
    bool poked, leaving;
    uint32_t epoch;
};
static struct proc **procs;
static uint32_t procs_room, proc_count;
static struct { struct node *manager; bool has_uid; uint32_t uid; } devices[3];
static mach_port_t service;
static bool talk;

static void serve(struct thr *t);
static void wake(struct proc *p);

static void *make(size_t n) { void *p = calloc(1, n); if (!p) die("broker: out of memory"); return p; }

// ---- lists of work -------------------------------------------------------------------------

static void push(struct list *l, struct work *w) {
    w->on = l;
    w->next = NULL;
    w->prev = l->last;
    *(l->last ? &l->last->next : &l->first) = w;
    l->last = w;
}
static void unlink_work(struct work *w) {
    if (!w->on) return;
    *(w->prev ? &w->prev->next : &w->on->first) = w->next;
    *(w->next ? &w->next->prev : &w->on->last) = w->prev;
    w->on = NULL;
}
static void to_thread(struct thr *t, struct work *w) { push(&t->todo, w); t->ready = true; serve(t); }
static void to_proc(struct proc *p, struct work *w) { push(&p->todo, w); wake(p); }
static void to_looper(struct thr *t, struct work *w) { if (t->looper) to_thread(t, w); else to_proc(t->p, w); }

// ---- answers -------------------------------------------------------------------------------

// The last answer is held back so that one system call can send it and wait for the next request.
static union { struct msg m; char room[MSG_ROOM]; } out __attribute__((aligned(16)));
static bool out_full;
static void out_send(void) {
    if (!out_full) return;
    out_full = false;
    if (mach_msg(&out.m.h, MACH_SEND_MSG | MACH_SEND_TIMEOUT, out.m.h.msgh_size, 0, 0, 0, 0)) mach_msg_destroy(&out.m.h);
}
static void answer(mach_port_t to, const struct answer *a, const void *bytes, const struct file_slot *slots, const mach_port_t *ports) {
    out_send();
    char *p = msg_make(&out.m, ports, a->files, MACH_MSG_TYPE_MOVE_SEND, NULL, 0);
    memcpy(p, a, sizeof *a); p += sizeof *a;
    if (a->bytes) memcpy(p, bytes, a->bytes);
    p += a->bytes;
    if (a->files) memcpy(p, slots, a->files * sizeof *slots);
    p += a->files * sizeof *slots;
    out.m.h.msgh_bits |= MACH_MSGH_BITS(a->op == B_POKE ? MACH_MSG_TYPE_COPY_SEND : MACH_MSG_TYPE_MOVE_SEND_ONCE, 0);
    out.m.h.msgh_remote_port = to;
    out.m.h.msgh_local_port = 0;
    out.m.h.msgh_voucher_port = 0;
    out.m.h.msgh_id = (int)a->op;
    out.m.h.msgh_size = (mach_msg_size_t)((p - (char *)&out + 3) & ~3);
    out_full = true;
}

// ---- buffers -------------------------------------------------------------------------------

static struct buffer *buffer_new(struct proc *p, uint64_t want, bool one_way) {
    uint32_t size = want < 8 ? 8 : (uint32_t)want;
    if (!p->map || want > p->size || (one_way && size > p->one_way_left)) return NULL;
    struct buffer **best = NULL;
    uint32_t best_at = 0, best_gap = ~0u, at = 0;
    for (struct buffer **b = &p->buffers;; b = &(*b)->next) {  // the smallest gap that fits
        uint32_t gap = (*b ? (*b)->at : p->size) - at;
        if (gap >= size && gap < best_gap) { best = b; best_at = at; best_gap = gap; }
        if (!*b) break;
        at = (*b)->at + (*b)->size;
    }
    if (!best) return NULL;
    struct buffer *n = make(sizeof *n);
    *n = (struct buffer){.at = best_at, .size = size, .one_way = one_way, .next = *best};
    *best = n;
    if (one_way) p->one_way_left -= size;
    return n;
}
static void buffer_remove(struct proc *p, struct buffer *b) {
    struct buffer **q = &p->buffers;
    while (*q != b) q = &(*q)->next;
    *q = b->next;
    if (b->one_way) p->one_way_left += b->size;
    if (b->c) b->c->b = NULL;
    free(b);
}

// ---- objects and references ----------------------------------------------------------------

static struct node **node_slot(struct proc *p, uint64_t ptr) {
    struct node **n = &p->nodes[(ptr >> 4 ^ ptr >> 12) & 255];
    while (*n && (*n)->ptr != ptr) n = &(*n)->next;
    return n;
}
static struct node *node_new(struct proc *p, const struct obj *o) {
    struct node *n = make(sizeof *n);
    *n = (struct node){.w.kind = W_NODE, .owner = p, .ptr = o->ptr, .cookie = o->cookie, .flags = o->flags};
    struct node **s = node_slot(p, o->ptr);
    n->next = *s;
    return *s = n;
}
static bool node_has_news(const struct node *n) {
    bool strong = n->strong > 0, weak = strong || n->weak > 0;
    return (strong && !n->told_strong) || (weak && !n->told_weak) || (!strong && n->told_strong && !n->ack_strong)
        || (!weak && n->told_weak && !n->ack_weak);
}
// After a count changed: tell the owner, or forget the object. `t`: the owner's thread that caused it,
// which gets the news together with what it is waiting for.
static void node_changed(struct node *n, struct thr *t) {
    if (n->owner && n->owner->leaving) return;  // proc_exit takes care of it
    if (n->owner && node_has_news(n)) {
        if (n->w.on) return;
        if (t && t->p == n->owner) push(&t->todo, &n->w); else to_proc(n->owner, &n->w);
    } else if (n->strong <= 0 && n->weak <= 0 && !(n->owner && (n->told_strong || n->told_weak))) {
        unlink_work(&n->w);
        if (n->owner) *node_slot(n->owner, n->ptr) = n->next;
        free(n);
    }
}
static void node_count(struct node *n, int strong, int weak, struct thr *t) { n->strong += strong; n->weak += weak; node_changed(n, t); }

static struct ref *ref_find(struct proc *p, uint32_t handle) { return handle < p->refs_room ? p->refs[handle] : NULL; }
static struct ref *ref_get(struct proc *p, struct node *n, struct thr *t) {
    for (struct ref *r = n->refs; r; r = r->next) if (r->p == p) return r;
    uint32_t h = n == devices[p->device].manager ? 0 : 1;
    while (h < p->refs_room && p->refs[h]) h++;
    if (h >= p->refs_room) {
        uint32_t room = p->refs_room ? p->refs_room * 2 : 32;
        p->refs = realloc(p->refs, room * sizeof *p->refs);
        if (!p->refs) die("broker: out of memory");
        memset(p->refs + p->refs_room, 0, (room - p->refs_room) * sizeof *p->refs);
        p->refs_room = room;
    }
    struct ref *r = make(sizeof *r);
    *r = (struct ref){.handle = h, .n = n, .p = p, .next = n->refs};
    n->refs = r;
    n->weak++;  // the caller goes on with ref_count, which tells the owner
    return p->refs[h] = r;
}
static void death_free(struct death *d) { unlink_work(&d->w); free(d); }
static void ref_count(struct ref *r, int strong, int weak, struct thr *t) {
    struct node *n = r->n;
    int before = r->strong > 0;
    r->strong += strong;
    r->weak += weak;
    int node_strong = (r->strong > 0) - before, node_weak = 0;
    if (r->strong <= 0 && r->weak <= 0) {
        struct ref **q = &n->refs;
        while (*q != r) q = &(*q)->next;
        *q = r->next;
        r->p->refs[r->handle] = NULL;
        if (r->death) death_free(r->death);
        free(r);
        node_weak = -1;
    }
    node_count(n, node_strong, node_weak, t);
}

// Let go of what a message holds.
static void buffer_release(struct proc *p, struct buffer *b, uint32_t objects) {
    char *base = p->map + b->at;
    uint64_t *offsets = (uint64_t *)(base + UP8(b->data));
    for (uint32_t i = 0; i < objects; i++) {
        struct obj *o = (struct obj *)(base + offsets[i]);
        bool strong = o->type == OBJ_BINDER || o->type == OBJ_HANDLE;
        if (o->type == OBJ_BINDER || o->type == OBJ_WEAK_BINDER) {
            struct node *n = *node_slot(p, o->ptr);
            if (n) node_count(n, strong ? -1 : 0, strong ? 0 : -1, NULL);
        } else if (o->type == OBJ_HANDLE || o->type == OBJ_WEAK_HANDLE) {
            struct ref *r = ref_find(p, o->handle);
            if (r) ref_count(r, strong ? -1 : 0, strong ? 0 : -1, NULL);
        }
    }
    if (b->n) {
        struct node *n = b->n;
        b->n = NULL;
        if (b->one_way) {
            struct work *w = n->one_way.first;
            if (!w) n->one_way_busy = false;
            else { unlink_work(w); if (n->owner) to_proc(n->owner, w); }
        }
        node_count(n, -1, 0, NULL);
    }
}
static void buffer_free(struct proc *p, struct buffer *b) { buffer_release(p, b, b->offsets / 8); buffer_remove(p, b); }

// ---- calls ---------------------------------------------------------------------------------

static void call_free(struct call *c) {
    unlink_work(&c->w);
    if (c->b) c->b->c = NULL;
    for (uint32_t i = 0; i < c->files; i++) if (c->ports[i]) mach_port_deallocate(mach_task_self(), c->ports[i]);
    free(c->ports);
    free(c->slots);
    free(c);
}
// The caller will get no reply. If it is gone too, whoever waits for it won't get one either.
static void call_failed(struct call *c, uint32_t why, int32_t param) {
    while (c) {
        struct thr *t = c->from;
        struct call *below = c->from_below;
        if (t) {
            t->stack = below;
            t->error_cmd = why;
            t->error_param = param;
            t->reply_failed.cmd = why;
            if (!t->reply_failed.w.on) to_thread(t, &t->reply_failed.w);
            call_free(c);
            return;
        }
        call_free(c);
        c = below;
    }
}

struct contents { const char *at; uint32_t left; mach_port_t *ports; uint32_t nports; };

// Copy the contents into the receiver's buffer and translate the objects in it. Returns 0 or an error.
static int translate(struct thr *t, struct call *c, struct proc *to, struct buffer *b, struct contents *in, bool files_allowed, bool pieces) {
    char *base = to->map + b->at;
    uint64_t user = to->addr + b->at;
    const uint64_t *offsets = (const uint64_t *)(base + UP8(b->data));
    uint32_t need = (uint32_t)(UP8(b->data) + UP8(b->offsets));
    if (in->left < need) return -L_EINVAL;
    memcpy(base, in->at, need);
    in->at += need;
    in->left -= need;
    uint32_t piece = need, piece_end = need + b->pieces, port = 0;
    uint64_t end_of_last = 0;
    if (in->nports) { c->ports = make(in->nports * sizeof *c->ports); c->slots = make(in->nports * sizeof *c->slots); }
    uint32_t count = b->offsets / 8, i = 0;
    int bad = -L_EINVAL;
    for (; i < count; i++) {
        uint64_t at = offsets[i];
        if (at % 4 || at < end_of_last || b->data < 4 || at > b->data - 4) goto fail;
        struct obj *o = (struct obj *)(base + at);
        uint32_t size = obj_size(o->type);
        if (!size || at + size > b->data) goto fail;
        end_of_last = at + size;
        bool strong = o->type == OBJ_BINDER || o->type == OBJ_HANDLE;
        switch (o->type) {
        case OBJ_BINDER: case OBJ_WEAK_BINDER: {
            struct node *n = *node_slot(t->p, o->ptr);
            if (n && n->cookie != o->cookie) goto fail;
            if (!n) n = node_new(t->p, o);
            struct ref *r = ref_get(to, n, t);
            *o = (struct obj){.type = strong ? OBJ_HANDLE : OBJ_WEAK_HANDLE, .flags = o->flags, .handle = r->handle};
            ref_count(r, strong, !strong, t);
            break;
        }
        case OBJ_HANDLE: case OBJ_WEAK_HANDLE: {
            struct ref *r = ref_find(t->p, o->handle);
            if (!r || (strong && r->strong <= 0)) goto fail;
            struct node *n = r->n;
            if (n->owner == to) {
                *o = (struct obj){.type = strong ? OBJ_BINDER : OBJ_WEAK_BINDER, .flags = o->flags, .ptr = n->ptr, .cookie = n->cookie};
                node_count(n, strong, !strong, NULL);
            } else {
                struct ref *m = ref_get(to, n, NULL);
                *o = (struct obj){.type = o->type, .flags = o->flags, .handle = m->handle};
                ref_count(m, strong, !strong, NULL);
            }
            break;
        }
        case OBJ_FD:
            if (!files_allowed) { bad = -L_EPERM; goto fail; }
            if (port >= in->nports || !in->ports[port]) { bad = -L_EBADF; goto fail; }
            c->slots[c->files] = (struct file_slot){.offset = (uint32_t)(b->at + at + 8)};
            c->ports[c->files++] = in->ports[port];
            in->ports[port++] = 0;  // ours now
            o->ptr = 0;
            break;
        case OBJ_PTR: {
            struct obj_ptr *q = (struct obj_ptr *)o;
            uint64_t len = q->length;
            if (!pieces || len > piece_end - piece || UP8(len) > in->left) goto fail;
            memcpy(base + piece, in->at, len);
            in->at += UP8(len);
            in->left -= (uint32_t)UP8(len);
            q->buffer = user + piece;
            piece += (uint32_t)UP8(len);
            if (q->flags & 1) {  // a pointer to it sits inside an earlier piece
                if (q->parent >= i) goto fail;
                struct obj_ptr *up = (struct obj_ptr *)(base + offsets[q->parent]);
                if (up->type != OBJ_PTR || up->length < 8 || q->parent_offset > up->length - 8) goto fail;
                memcpy(base + (up->buffer - user) + q->parent_offset, &q->buffer, 8);
            }
            break;
        }
        case OBJ_FD_ARRAY: {
            struct obj_fds *q = (struct obj_fds *)o;
            if (!files_allowed) { bad = -L_EPERM; goto fail; }
            if (q->parent >= i || q->count > in->nports - port) goto fail;
            struct obj_ptr *up = (struct obj_ptr *)(base + offsets[q->parent]);
            if (up->type != OBJ_PTR || q->count * 4 > up->length || q->parent_offset > up->length - q->count * 4) goto fail;
            for (uint64_t k = 0; k < q->count; k++) {
                if (!in->ports[port]) { bad = -L_EBADF; goto fail; }
                c->slots[c->files] = (struct file_slot){.offset = (uint32_t)(b->at + (up->buffer - user) + q->parent_offset + k * 4), .owned = 1};
                c->ports[c->files++] = in->ports[port];
                in->ports[port++] = 0;
            }
            break;
        }
        }
    }
    return 0;
fail:
    buffer_release(to, b, i);
    return bad;
}

static void call_send(struct thr *t, const struct txn_data *d, bool reply, uint64_t pieces, struct contents *in) {
    struct call *c = make(sizeof *c), *answered = NULL;
    struct node *n = NULL;
    struct proc *to = NULL;
    struct thr *to_thr = NULL;
    uint32_t error = BR_FAILED_REPLY;
    int param = -L_EINVAL;
    bool one_way = !reply && d->flags & TF_ONE_WAY, files;
    *c = (struct call){.w.kind = W_CALL, .reply = reply, .code = d->code, .flags = d->flags, .euid = t->p->euid};
    if (reply) {
        answered = t->stack;
        if (!answered || answered->to != t) { answered = NULL; goto fail; }
        t->stack = answered->to_below;
        to_thr = answered->from;
        if (!to_thr) { error = BR_DEAD_REPLY; param = -L_ESRCH; goto fail; }
        to = to_thr->p;
        files = answered->flags & TF_ACCEPT_FDS;
    } else {
        struct ref *r = d->target.handle ? ref_find(t->p, d->target.handle) : NULL;
        n = d->target.handle ? (r && r->strong > 0 ? r->n : NULL) : devices[t->p->device].manager;
        if (!n) { if (!d->target.handle) error = BR_DEAD_REPLY; goto fail; }
        to = n->owner;
        if (!to) { error = BR_DEAD_REPLY; param = -L_ESRCH; goto fail; }
        if (to == t->p && !d->target.handle) goto fail;  // the context manager can't call itself
        files = n->flags & NODE_ACCEPTS_FDS;
        if (!one_way && t->stack) {
            if (t->stack->to != t) goto fail;
            // Somebody up the chain of calls is waiting in that process: that thread takes this one.
            for (struct call *up = t->stack; up && !to_thr; up = up->from_below) if (up->from && up->from->p == to) to_thr = up->from;
        }
    }
    static const char context[] = "unconfined";  // what a system without SELinux reports
    bool with_context = n && n->flags & NODE_WANTS_CONTEXT;
    if (d->offsets_size % 8 || pieces % 8) goto fail;
    uint64_t size = UP8(d->data_size) + UP8(d->offsets_size) + pieces;
    if (d->data_size > 1ull << 30 || d->offsets_size > 1ull << 30 || pieces > 1ull << 30) goto fail;
    c->b = buffer_new(to, size + (with_context ? UP8(sizeof context) : 0), one_way);
    if (!c->b) { param = -L_ENOSPC; goto fail; }
    c->b->c = c;
    c->b->data = (uint32_t)d->data_size;
    c->b->offsets = (uint32_t)d->offsets_size;
    c->b->pieces = (uint32_t)pieces;
    int r = translate(t, c, to, c->b, in, files, pieces);
    if (r < 0) { buffer_remove(to, c->b); param = r; goto fail; }
    if (with_context) { c->context = size; memcpy(to->map + c->b->at + size, context, sizeof context); }
    c->to_proc = to;

    struct work *done = make(sizeof *done);
    done->kind = W_COMPLETE;
    if (reply) {
        to_thr->stack = answered->from_below;
        call_free(answered);
        to_thread(t, done);
        to_thread(to_thr, &c->w);
        return;
    }
    c->b->n = n;
    n->strong++;
    if (one_way) {
        to_thread(t, done);
        if (n->one_way_busy) push(&n->one_way, &c->w);
        else { n->one_way_busy = true; to_proc(to, &c->w); }
        return;
    }
    push(&t->todo, done);  // delivered along with the reply
    c->pid = t->p->pid;
    c->from = t;
    c->from_below = t->stack;
    t->stack = c;
    if (to_thr) to_thread(to_thr, &c->w); else to_proc(to, &c->w);
    return;
fail:
    c->b = NULL;
    call_free(c);
    if (talk) note("broker: %d:%d %s to %u failed: %d", t->p->pid, t->tid, reply ? "reply" : "call", d->target.handle, param);
    if (answered) {
        done = make(sizeof *done);
        done->kind = W_COMPLETE;
        to_thread(t, done);
        call_failed(answered, error, param);
    } else {
        t->error_cmd = error;
        t->error_param = param;
        t->failed.cmd = error;
        to_thread(t, &t->failed.w);
    }
}

// ---- reading -------------------------------------------------------------------------------

static bool idle(const struct thr *t) { return !t->stack && !t->todo.first; }  // free to take the process's work
static bool has_work(const struct thr *t) { return t->fresh || (t->todo.first && t->ready) || (idle(t) && t->p->todo.first); }

static void put(char **p, uint32_t cmd, const void *arg) { memcpy(*p, &cmd, 4); memcpy(*p + 4, arg, ARG_SIZE(cmd)); *p += 4 + ARG_SIZE(cmd); }

static void leave_idle(struct thr *t) {
    for (struct thr **q = &t->p->idle; *q; q = &(*q)->next_idle) if (*q == t) { *q = t->next_idle; return; }
}

static void poke(struct proc *p) {
    struct thr *t = p->poller;
    if (!t || p->poked || !(p->todo.first || (t->todo.first && t->ready))) return;
    p->poked = true;
    answer(p->life, &(struct answer){.op = B_POKE, .epoch = p->epoch}, NULL, NULL, NULL);
}

// If this thread waits and there is something for it, answer its request.
static void serve(struct thr *t) {
    struct proc *p = t->p;
    if (!t->waiting) { poke(p); return; }
    if (!has_work(t)) return;
    static char buf[4096];
    uint32_t room = t->read_size < sizeof buf ? t->read_size : sizeof buf;
    char *at = buf;
    struct call *c = NULL;
    bool from_proc = idle(t);
    put(&at, BR_NOOP, NULL);
    leave_idle(t);
    while (!c && (size_t)(at - buf) + 4 + 72 <= room) {
        struct work *w = t->todo.first ? t->todo.first : from_proc ? p->todo.first : NULL;
        if (!w) break;
        unlink_work(w);
        if (!t->todo.first) t->ready = false;
        switch (w->kind) {
        case W_COMPLETE: put(&at, BR_COMPLETE, NULL); free(w); break;
        case W_ERROR: put(&at, ((struct error *)w)->cmd, NULL); ((struct error *)w)->cmd = BR_OK; break;
        case W_NODE: {
            struct node *n = (struct node *)w;
            uint64_t id[2] = {n->ptr, n->cookie};
            bool strong = n->strong > 0, weak = strong || n->weak > 0;
            if (weak && !n->told_weak) { n->told_weak = n->ack_weak = true; put(&at, BR_INCREFS, id); }
            if (strong && !n->told_strong) { n->told_strong = n->ack_strong = true; put(&at, BR_ACQUIRE, id); }
            if (!strong && n->told_strong && !n->ack_strong) { n->told_strong = false; put(&at, BR_RELEASE, id); }
            if (!weak && n->told_weak && !n->ack_weak) { n->told_weak = false; put(&at, BR_DECREFS, id); }
            node_changed(n, NULL);
            break;
        }
        case W_CLEARED: put(&at, BR_CLEAR_DEATH_DONE, &((struct death *)w)->cookie); free(w); break;
        case W_DEAD: case W_DEAD_THEN_CLEAR:
            put(&at, BR_DEAD_BINDER, &((struct death *)w)->cookie);
            push(&p->delivered_deaths, w);
            room = 0;  // it may lead to calls, so let the process act on it first
            break;
        case W_CALL: c = (struct call *)w; break;
        }
    }
    struct answer a = {.op = B_ANSWER, .consumed = t->consumed, .epoch = ++p->epoch};
    if (c) {
        struct buffer *b = c->b;
        struct { struct txn_data d; uint64_t context; } d = {.d = {.code = c->code, .flags = c->flags, .sender_pid = c->pid, .sender_euid = c->euid,
            .data_size = b->data, .offsets_size = b->offsets, .buffer = p->addr + b->at, .offsets = p->addr + b->at + UP8(b->data)}};
        if (b->n) { d.d.target.ptr = b->n->ptr; d.d.cookie = b->n->cookie; }
        if (c->context) d.context = p->addr + b->at + c->context;
        put(&at, c->reply ? BR_REPLY : c->context ? BR_TRANSACTION_SEC : BR_TRANSACTION, &d);
        b->delivered = true;
        a.files = c->files;
    }
    t->fresh = false;
    if (!p->asked && !p->idle && p->started < p->max_threads && t->looper) {
        p->asked++;
        memcpy(buf, &(uint32_t){BR_SPAWN_LOOPER}, 4);
    }
    a.bytes = (uint32_t)(at - buf);
    mach_port_t port = t->waiting;
    t->waiting = 0;
    p->poked = false;
    answer(port, &a, buf, c ? c->slots : NULL, c ? c->ports : NULL);
    if (c) {
        c->files = 0;  // they went with the answer
        if (c->reply || c->flags & TF_ONE_WAY) {
            call_free(c);
        } else {
            c->to = t;
            c->to_below = t->stack;
            t->stack = c;
        }
    }
    wake(p);
}
// The process has something to do: give it to an idle thread, or tell whoever polls.
static void wake(struct proc *p) {
    if (!p->todo.first) return;
    if (p->idle) serve(p->idle); else poke(p);
}

// ---- writing -------------------------------------------------------------------------------

static void reference(struct thr *t, uint32_t cmd, uint32_t handle) {
    struct proc *p = t->p;
    struct ref *r = ref_find(p, handle);
    bool up = cmd == BC_INCREFS || cmd == BC_ACQUIRE, strong = cmd == BC_ACQUIRE || cmd == BC_RELEASE;
    if (!r && up && !handle && devices[p->device].manager && devices[p->device].manager->owner != p) r = ref_get(p, devices[p->device].manager, NULL);
    if (!r || (!up && (strong ? r->strong : r->weak) <= 0)) return;
    ref_count(r, strong ? (up ? 1 : -1) : 0, strong ? 0 : (up ? 1 : -1), NULL);
}

static void death_request(struct thr *t, uint32_t handle, uint64_t cookie) {
    struct ref *r = ref_find(t->p, handle);
    if (!r || r->death) return;
    r->death = make(sizeof *r->death);
    *r->death = (struct death){.w.kind = W_DEAD, .cookie = cookie, .p = t->p};
    if (!r->n->owner) to_proc(t->p, &r->death->w);
}
static void death_clear(struct thr *t, uint32_t handle, uint64_t cookie) {
    struct ref *r = ref_find(t->p, handle);
    struct death *d = r ? r->death : NULL;
    if (!d || d->cookie != cookie) return;
    r->death = NULL;
    if (d->w.on) { d->w.kind = W_DEAD_THEN_CLEAR; return; }  // the notification comes first
    d->w.kind = W_CLEARED;
    to_looper(t, &d->w);
}
static void death_done(struct thr *t, uint64_t cookie) {
    for (struct work *w = t->p->delivered_deaths.first; w; w = w->next) {
        struct death *d = (struct death *)w;
        if (d->cookie != cookie) continue;
        unlink_work(w);
        if (w->kind == W_DEAD_THEN_CLEAR) { w->kind = W_CLEARED; to_looper(t, w); return; }
        struct ref *r = NULL;  // still being watched, so its reference keeps it
        for (uint32_t h = 0; h < t->p->refs_room && !r; h++) if (t->p->refs[h] && t->p->refs[h]->death == d) r = t->p->refs[h];
        if (!r) free(d);
        return;
    }
}

static int write_commands(struct thr *t, const char *p, uint32_t size, struct contents *all, uint32_t *consumed) {
    const char *start = p, *end = p + size;
    while (end - p >= 4 && t->failed.cmd == BR_OK) {  // after a failed call the rest waits
        uint32_t cmd, n[4];
        memcpy(&cmd, p, 4);
        const char *arg = p + 4;
        if ((cmd & 0xff00) != 'c' << 8 || arg + ARG_SIZE(cmd) > end) return -L_EINVAL;
        uint64_t id[2] = {0};
        if (ARG_SIZE(cmd) == 16) memcpy(id, arg, 16);
        else if (ARG_SIZE(cmd) == 8) memcpy(id, arg, 8);
        else if (ARG_SIZE(cmd) && ARG_SIZE(cmd) <= 12) memcpy(n, arg, ARG_SIZE(cmd));
        switch (cmd) {
        case BC_TRANSACTION: case BC_REPLY: case BC_TRANSACTION_SG: case BC_REPLY_SG: {
            struct txn_data d;
            struct payload pl;
            uint64_t pieces = 0;
            memcpy(&d, arg, sizeof d);
            if (ARG_SIZE(cmd) == 72) memcpy(&pieces, arg + 64, 8);
            if (all->left < sizeof pl) return -L_EINVAL;
            memcpy(&pl, all->at, sizeof pl);
            all->at += sizeof pl; all->left -= sizeof pl;
            if (pl.bytes > all->left || pl.ports > all->nports) return -L_EINVAL;
            struct contents one = {all->at, pl.bytes, all->ports, pl.ports};
            all->at += pl.bytes; all->left -= pl.bytes;
            all->ports += pl.ports; all->nports -= pl.ports;
            call_send(t, &d, cmd == BC_REPLY || cmd == BC_REPLY_SG, pieces, &one);
            break;
        }
        case BC_FREE_BUFFER:
            for (struct buffer *b = t->p->buffers; b; b = b->next)
                if (t->p->addr + b->at == id[0]) { if (b->delivered) buffer_free(t->p, b); break; }
            break;
        case BC_INCREFS: case BC_ACQUIRE: case BC_RELEASE: case BC_DECREFS: reference(t, cmd, n[0]); break;
        case BC_INCREFS_DONE: case BC_ACQUIRE_DONE: {
            struct node *o = *node_slot(t->p, id[0]);
            if (!o || o->cookie != id[1]) break;
            if (cmd == BC_INCREFS_DONE) o->ack_weak = false; else o->ack_strong = false;
            node_changed(o, NULL);
            break;
        }
        case BC_REGISTER_LOOPER:
            if (t->p->asked) { t->p->asked--; t->p->started++; }
            // falls through
        case BC_ENTER_LOOPER: t->looper = true; break;
        case BC_EXIT_LOOPER: t->looper = false; break;
        case BC_REQUEST_DEATH: case BC_CLEAR_DEATH:
            memcpy(id, arg + 4, 8);
            if (cmd == BC_REQUEST_DEATH) death_request(t, n[0], id[0]); else death_clear(t, n[0], id[0]);
            break;
        case BC_DEAD_BINDER_DONE: death_done(t, id[0]); break;
        default: return -L_EINVAL;
        }
        p = arg + ARG_SIZE(cmd);
        *consumed = (uint32_t)(p - start);
    }
    return 0;
}

// ---- threads and processes come and go -----------------------------------------------------

static struct thr *thr_get(struct proc *p, int tid) {
    for (struct thr *t = p->threads; t; t = t->next) if (t->tid == tid) return t;
    struct thr *t = make(sizeof *t);
    *t = (struct thr){.tid = tid, .p = p, .fresh = true, .failed = {{.kind = W_ERROR}, BR_OK}, .reply_failed = {{.kind = W_ERROR}, BR_OK}, .error_cmd = BR_OK, .next = p->threads};
    return p->threads = t;
}

static void drop_work(struct list *l) {
    for (struct work *w; (w = l->first);) {
        unlink_work(w);
        struct call *c = (struct call *)w;
        switch (w->kind) {
        case W_CALL:
            if (!c->reply && !(c->flags & TF_ONE_WAY)) call_failed(c, BR_DEAD_REPLY, 0); else call_free(c);
            break;
        case W_COMPLETE: case W_CLEARED: free(w); break;
        case W_NODE: node_changed((struct node *)w, NULL); break;
        case W_DEAD_THEN_CLEAR: free(w); break;
        case W_DEAD: case W_ERROR: break;  // part of a reference or a thread
        }
    }
}

static void thr_exit(struct thr *t) {
    struct proc *p = t->p;
    struct thr **q = &p->threads;
    while (*q != t) q = &(*q)->next;
    *q = t->next;
    leave_idle(t);
    if (p->poller == t) p->poller = NULL;
    struct call *owed = t->stack && t->stack->to == t ? t->stack : NULL;
    for (struct call *c = t->stack; c;) {  // others may still hold these calls
        if (c->to == t) {
            c->to = NULL;
            c->to_proc = NULL;
            if (c->b) { c->b->c = NULL; c->b = NULL; }
            c = c->to_below;
        } else {
            c->from = NULL;
            c = c->from_below;
        }
    }
    unlink_work(&t->failed.w);
    unlink_work(&t->reply_failed.w);
    if (owed) call_failed(owed, BR_DEAD_REPLY, 0);
    drop_work(&t->todo);
    if (t->waiting) mach_port_deallocate(mach_task_self(), t->waiting);
    free(t);
}

static void proc_exit(struct proc *p) {
    if (talk) note("broker: %d leaves", p->pid);
    procs[p->id] = NULL;
    proc_count--;
    if (devices[p->device].manager && devices[p->device].manager->owner == p) {
        struct node *n = devices[p->device].manager;
        devices[p->device].manager = NULL;
        n->strong--; n->weak--;
        n->told_strong = n->told_weak = false;
    }
    p->leaving = true;
    p->poller = NULL;
    while (p->threads) thr_exit(p->threads);
    drop_work(&p->todo);
    while (p->buffers) buffer_free(p, p->buffers);
    for (int i = 0; i < 256; i++)
        for (struct node *n; (n = p->nodes[i]);) {
            p->nodes[i] = n->next;
            unlink_work(&n->w);
            drop_work(&n->one_way);
            n->owner = NULL;
            n->strong++;  // hold it while we go through its references
            for (struct ref *r = n->refs, *next; r; r = next) {
                next = r->next;
                if (r->death && !r->death->w.on) to_proc(r->p, &r->death->w);
            }
            node_count(n, -1, 0, NULL);
        }
    for (uint32_t h = 0; h < p->refs_room; h++) if (p->refs[h]) ref_count(p->refs[h], -p->refs[h]->strong, -p->refs[h]->weak, NULL);
    drop_work(&p->todo);
    for (struct work *w; (w = p->delivered_deaths.first);) { unlink_work(w); free(w); }
    if (p->map) mach_vm_deallocate(mach_task_self(), (mach_vm_address_t)p->map, PAGE_UP(p->size));
    mach_port_deallocate(mach_task_self(), p->life);
    free(p->refs);
    free(p);
    if (talk && !proc_count) {  // these numbers should not grow
        mach_port_name_array_t names;
        mach_port_type_array_t types;
        mach_msg_type_number_t n = 0, m = 0;
        if (!mach_port_names(mach_task_self(), &names, &n, &types, &m)) {
            mach_vm_deallocate(mach_task_self(), (mach_vm_address_t)names, n * sizeof *names);
            mach_vm_deallocate(mach_task_self(), (mach_vm_address_t)types, m * sizeof *types);
        }
        note("broker: nobody left, %u ports", n);
    }
}

// ---- requests ------------------------------------------------------------------------------

static int control(struct proc *p, struct request *q, uint8_t arg[24]) {
    uint32_t v[6];
    memcpy(v, q->arg, 24);
    switch (q->cmd) {
    case BINDER_SET_MAX_THREADS: p->max_threads = v[0]; return 0;
    case BINDER_THREAD_EXIT: thr_exit(thr_get(p, q->tid)); return 0;
    case BINDER_ONEWAY_SPAM: return 0;
    case BINDER_SET_CONTEXT_MGR: case BINDER_SET_CONTEXT_MGR_EXT: {
        struct obj o = {.type = 0};
        if (q->cmd == BINDER_SET_CONTEXT_MGR_EXT) memcpy(&o, q->arg, 24);
        if (devices[p->device].manager) return -L_EBUSY;
        if (devices[p->device].has_uid && devices[p->device].uid != p->euid) return -L_EPERM;
        devices[p->device].has_uid = true;
        devices[p->device].uid = p->euid;
        struct node *n = devices[p->device].manager = node_new(p, &o);
        n->strong = n->weak = 1;
        n->told_strong = n->told_weak = true;
        return 0;
    }
    case BINDER_NODE_INFO_FOR_REF: {
        struct ref *r = ref_find(p, v[0]);
        if (!devices[p->device].manager || devices[p->device].manager->owner != p) return -L_EPERM;
        if (v[1] || v[2] || v[3] || v[4] || v[5] || !r) return -L_EINVAL;
        v[1] = (uint32_t)r->n->strong;
        memcpy(arg, v, 24);
        return 0;
    }
    case BINDER_NODE_DEBUG_INFO: {  // the object with the next higher address
        uint64_t after;
        memcpy(&after, v, 8);
        struct node *best = NULL;
        for (int i = 0; i < 256; i++) for (struct node *n = p->nodes[i]; n; n = n->next) if (n->ptr > after && (!best || n->ptr < best->ptr)) best = n;
        struct { uint64_t ptr, cookie; uint32_t strong, weak; } o = {0};
        if (best) { o.ptr = best->ptr; o.cookie = best->cookie; o.strong = best->told_strong; o.weak = best->told_weak; }
        memcpy(arg, &o, 24);
        return 0;
    }
    case BINDER_EXTENDED_ERROR: {
        struct thr *t = thr_get(p, q->tid);
        uint32_t o[3] = {0, t->error_cmd, (uint32_t)t->error_param};
        memcpy(arg, o, 12);
        t->error_cmd = BR_OK;
        t->error_param = 0;
        return 0;
    }
    }
    return -L_EINVAL;
}

static void read_write(struct proc *p, struct request *q, const char *bytes, mach_port_t *ports, uint32_t nports, mach_port_t reply) {
    struct thr *t = thr_get(p, q->tid);
    struct answer a = {.op = B_ANSWER, .epoch = p->epoch};
    if (UP8(q->write_size) > q->bytes) { a.result = -L_EINVAL; goto now; }
    if (q->write_size) {
        struct contents all = {bytes + UP8(q->write_size), q->bytes - (uint32_t)UP8(q->write_size), ports, nports};
        a.result = write_commands(t, bytes, q->write_size, &all, &a.consumed);
    }
    if (a.result || !q->read_size) goto now;
    if (!has_work(t) && (q->no_wait || t->cancelled)) {
        a.result = q->no_wait ? -L_EAGAIN : -L_EINTR;
        a.epoch = ++p->epoch;
        p->poked = t->cancelled = false;
        goto now;
    }
    t->waiting = reply;
    t->read_size = q->read_size;
    t->consumed = a.consumed;
    if (idle(t)) { t->next_idle = p->idle; p->idle = t; }
    serve(t);
    return;
now:
    t->fresh = false;
    answer(reply, &a, NULL, NULL, NULL);
}

// Sockets on their way from one process to another (socket.c). If nobody else has such a socket open, macOS takes it for
// garbage and cuts its connection as soon as any process closes another Unix socket. So we keep it until it has arrived.
#define HOLD_MOST 10  // seconds: maybe nobody ever receives it
static struct held { uint64_t which; mach_port_t port; uint64_t until; } *held;
static uint32_t held_count, held_room;
static void held_drop(uint32_t i) {
    mach_port_deallocate(mach_task_self(), held[i].port);
    memmove(held + i, held + i + 1, (--held_count - i) * sizeof *held);
}
static void held_check(void) { while (held_count && held->until < clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW)) held_drop(0); }
static void hold(uint64_t which, mach_port_t port) {
    if (held_count == held_room) {
        held = realloc(held, (held_room += 64) * sizeof *held);
        if (!held) die("broker: out of memory");
    }
    held[held_count++] = (struct held){which, port, clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW) + HOLD_MOST * 1000000000ull};
}
static void got(uint64_t which) {
    for (uint32_t i = 0; i < held_count; i++) if (held[i].which == which) { held_drop(i); return; }
}

static void handle(struct msg *m) {
    if (m->h.msgh_id == MACH_NOTIFY_DEAD_NAME) {
        mach_port_name_t name = ((mach_dead_name_notification_t *)m)->not_port;
        for (uint32_t i = 0; i < procs_room; i++) if (procs[i] && procs[i]->life == name) { proc_exit(procs[i]); break; }
        mach_port_deallocate(mach_task_self(), name);
        return;
    }
    if (m->h.msgh_id < B_OPEN || m->h.msgh_id > B_GOT) { mach_msg_destroy(&m->h); return; }
    static mach_port_t ports[MAX_PORTS + 1];
    uint32_t nports = 0;
    char *memory = NULL, *d = (char *)(m + 1);
    mach_msg_size_t memory_size = 0;
    for (uint32_t i = 0; m->h.msgh_bits & MACH_MSGH_BITS_COMPLEX && i < m->body.msgh_descriptor_count; i++) {
        if (((mach_msg_type_descriptor_t *)d)->type == MACH_MSG_OOL_DESCRIPTOR) {
            memory = ((mach_msg_ool_descriptor_t *)d)->address;
            memory_size = ((mach_msg_ool_descriptor_t *)d)->size;
            d += sizeof(mach_msg_ool_descriptor_t);
        } else {
            if (nports < MAX_PORTS) ports[nports++] = ((mach_msg_port_descriptor_t *)d)->name;
            d += sizeof(mach_msg_port_descriptor_t);
        }
    }
    char *rest = msg_rest(m);
    struct request q;
    memcpy(&q, rest, sizeof q);
    mach_port_t reply = m->h.msgh_remote_port;
    struct proc *p = q.op != B_OPEN && q.proc < procs_room ? procs[q.proc] : NULL;
    struct answer a = {.op = B_ANSWER, .proc = q.proc};
    if (q.op == B_HOLD) {
        hold(q.addr, ports[0]);
        ports[0] = 0;
    } else if (q.op == B_GOT) {
        got(q.addr);
    } else if (!p && q.op != B_OPEN) {
        a.result = -L_EBADF;
    } else switch (q.op) {
    case B_OPEN: {
        uint32_t id = 0;
        while (id < procs_room && procs[id]) id++;
        if (id == procs_room) {
            procs = realloc(procs, (procs_room + 64) * sizeof *procs);
            if (!procs) die("broker: out of memory");
            memset(procs + procs_room, 0, 64 * sizeof *procs);
            procs_room += 64;
        }
        p = procs[id] = make(sizeof *p);
        *p = (struct proc){.id = id, .device = q.cmd % 3, .euid = q.euid, .pid = (int)q.pid, .life = ports[0]};
        ports[0] = 0;
        proc_count++;
        mach_port_t before = 0;
        if (mach_port_request_notification(mach_task_self(), p->life, MACH_NOTIFY_DEAD_NAME, 1, service, MACH_MSG_TYPE_MAKE_SEND_ONCE, &before)) {
            proc_exit(p);  // it has died already, before we got its message
            a.result = -L_EBADF;
            break;
        }
        a.proc = id;
        if (talk) note("broker: %d opens device %u", p->pid, p->device);
        break;
    }
    case B_MAP: {
        mach_vm_address_t at = 0;
        if (mach_vm_map(mach_task_self(), &at, PAGE_UP(q.size), 0, VM_FLAGS_ANYWHERE, ports[0], 0, FALSE, VM_PROT_READ | VM_PROT_WRITE,
                VM_PROT_READ | VM_PROT_WRITE, VM_INHERIT_NONE)) { a.result = -L_EINVAL; break; }
        p->map = (char *)at;
        p->addr = q.addr;
        p->size = (uint32_t)q.size;
        p->one_way_left = p->size / 2;
        break;
    }
    case B_RW:
        if (q.bytes > (memory ? memory_size : (uint32_t)((char *)m + m->h.msgh_size - rest) - sizeof q)) { a.result = -L_EINVAL; break; }
        read_write(p, &q, memory ? memory : rest + sizeof q, ports, nports, reply);
        reply = 0;
        break;
    case B_CANCEL: {
        struct thr *t = thr_get(p, q.tid);
        if (t->waiting) {
            leave_idle(t);
            answer(t->waiting, &(struct answer){.op = B_ANSWER, .result = -L_EINTR, .consumed = t->consumed, .epoch = p->epoch}, NULL, NULL, NULL);
            t->waiting = 0;
        } else {
            t->cancelled = true;  // the request it is meant for comes right after
        }
        break;
    }
    case B_CONTROL: a.result = control(p, &q, a.arg); break;
    case B_POLL: p->poller = thr_get(p, q.tid); p->poller->fresh = false; poke(p); break;
    case B_CLOSE: proc_exit(p); break;
    }
    if (reply) answer(reply, &a, NULL, NULL, NULL);
    for (uint32_t i = 0; i < nports; i++) if (ports[i]) mach_port_deallocate(mach_task_self(), ports[i]);
    if (memory) mach_vm_deallocate(mach_task_self(), (mach_vm_address_t)memory, memory_size);
}

// ---- the process ---------------------------------------------------------------------------

void broker_name(char out_name[64]) {
    uint64_t h = 14695981039346656037ull;
    for (const char *c = opt.run; *c; c++) h = (h ^ (uint8_t)*c) * 1099511628211ull;
    struct stat s;  // a new build of the engine doesn't talk to the old one's broker
    if (!stat(opt.engine, &s)) h = (h ^ (uint64_t)s.st_mtimespec.tv_sec) * 1099511628211ull ^ (uint64_t)s.st_mtimespec.tv_nsec;
    snprintf(out_name, 64, "dev.droidcrate.engine.%u.%016llx", getuid(), h);
}

void broker_main(bool foreground) {
    int ready[2];
    talk = foreground;
    if (!foreground) {
        // Whoever starts us waits for this process, which leaves once the real broker can be found.
        if (pipe(ready)) _exit(1);
        pid_t pid = fork();
        if (pid) { char c; close(ready[1]); _exit(pid > 0 && read(ready[0], &c, 1) == 1 ? 0 : 1); }
        close(ready[0]);
        setsid();
    }
    char name[64];
    broker_name(name);
    if (bootstrap_check_in(bootstrap_port, name, &service)) {  // there is one already
        if (foreground) die("a broker is already running for %s", opt.run);
        write(ready[1], "", 1);
        _exit(0);
    }
    mach_port_limits_t limit = {MACH_PORT_QLIMIT_LARGE};
    mach_port_set_attributes(mach_task_self(), service, MACH_PORT_LIMITS_INFO, (mach_port_info_t)&limit, MACH_PORT_LIMITS_INFO_COUNT);
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
    if (!foreground) { write(ready[1], "", 1); close(ready[1]); }
    static union { struct msg m; char room[MSG_ROOM + 1024]; } in __attribute__((aligned(16)));
    for (;;) {
        mach_msg_option_t opts = MACH_RCV_MSG | (out_full ? MACH_SEND_MSG | MACH_SEND_TIMEOUT : 0) | (proc_count && !held_count ? 0 : MACH_RCV_TIMEOUT);
        // Sending and receiving use the same memory in one call, so send from a copy.
        mach_msg_size_t size = 0;
        if (out_full) { size = out.m.h.msgh_size; memcpy(&in, &out, size); out_full = false; }
        in.m.h.msgh_local_port = size ? 0 : service;
        kern_return_t k = mach_msg_overwrite(&in.m.h, opts, size, sizeof in, service, held_count ? 1000 : proc_count ? 0 : 5000, 0, &in.m.h, 0);
        if (held_count) held_check();
        if (k == MACH_RCV_TIMED_OUT && (proc_count || held_count)) continue;
        if (k == MACH_RCV_TIMED_OUT) _exit(0);
        if (k > MACH_SEND_IN_PROGRESS && k < MACH_RCV_IN_PROGRESS) { mach_msg_destroy(&in.m.h); continue; }
        if (k) { note("broker: message error %#x", k); continue; }
        handle(&in.m);
    }
}
