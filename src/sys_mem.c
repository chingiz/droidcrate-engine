// Memory: Linux with 4 KB pages on top of macOS with 16 KB pages.
//
// Android's libc and linker have 4 KB compiled in. Most mappings are bigger than a Mac page, so
// only their edges need care: for a Mac page whose four quarters differ, `parts` remembers what
// Android believes about each quarter, and the real page gets their combined permissions.
#include <stdatomic.h>
#include <errno.h>
#include <fcntl.h>
#include <libkern/OSCacheControl.h>
#include <libproc.h>
#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/ucontext.h>
#include <unistd.h>
#include "elf.h"
#include "world.h"

#define L_SHARED 1
#define L_FIXED 0x10
#define L_ANON 0x20
#define L_NORESERVE 0x4000
#define L_FIXED_NOREPLACE 0x100000
#define SMALL ((uint64_t)world->page)  // Android's pages: 4 KB, or as large as the Mac's
#define UP4(x) (((x) + SMALL - 1) & ~(SMALL - 1))
#define GONE 0xff  // a quarter that isn't mapped

static int prot_to_mac(uint64_t p) {
    int m = (int)(p & 7);
    return m & PROT_EXEC ? m | PROT_READ : m;  // Android maps code execute-only; we need to read it to patch it
}

static bool region_at(uint64_t addr, struct vm_region_submap_info_64 *i, uint64_t *start, uint64_t *end) {
    mach_vm_address_t at = addr;
    mach_vm_size_t size;
    natural_t depth = 0;
    mach_msg_type_number_t n = VM_REGION_SUBMAP_INFO_COUNT_64;
    if (mach_vm_region_recurse(mach_task_self(), &at, &size, &depth, (vm_region_recurse_info_t)i, &n)) return false;
    *start = at;
    *end = at + size;
    return true;
}

#define REACH (127l << 20)
// Memory that is reserved will often be filled with code. It gets room for the helper code in front, always at the
// same distance, so that the result can be shared (cache.c). Android aligns large libraries to 2 MB.
static struct spare { uint64_t from, used, room, start, end; } spares[4096];  // the reservation is [start, end)
static int spares_n;
static uint64_t reserve(uint64_t len) {
    uint64_t align = len >= 2 << 20 ? 2 << 20 : 65536, room = PAGE_UP(len < 128 << 20 ? len / 32 : 4 << 20) + 65536;
    char *m = mmap((void *)place, room + len + align, PROT_NONE, MAP_PRIVATE | MAP_ANON | MAP_NORESERVE, -1, 0);
    if (m == MAP_FAILED) return 0;
    uint64_t start = ((uint64_t)m + room + align - 1) & ~(align - 1), from = start - room, end = (uint64_t)m + room + len + align;
    if (from > (uint64_t)m) munmap(m, from - (uint64_t)m);
    if (end > start + len) munmap((void *)(start + len), end - start - len);
    int i = 0;
    while (i < spares_n && spares[i].end) i++;
    if (i == 4096) munmap((void *)from, room);
    else { spares[i] = (struct spare){from, 0, room, start, start + len}; if (i == spares_n) spares_n++; }
    return start;
}
static struct spare *spare_of(uint64_t at, uint64_t len) {
    for (int i = spares_n - 1; i >= 0; i--) if (at >= spares[i].start && at + len <= spares[i].end) return &spares[i];
    return NULL;
}
// Rewrite code, with the helper code in front of the reservation if there is room
static int patch_here(uint64_t from, uint64_t len, uint64_t tail, uint64_t tail_end) {
    struct spare *s = spare_of(from, len);
    int r = patch_code(from, len, s ? s->from + s->used : 0, s ? s->room - s->used : 0, tail, tail_end);
    if (r > 1) s->used += (uint64_t)r;
    return r;
}
// Part of a reservation is given back, or all of it: then what's left of the room is free again.
// If it's the front, the room moves along, so that its distance to the library stays the same. True: the unmapping is done.
static bool spares_unmap(uint64_t from, uint64_t to) {
    for (int i = 0; i < spares_n; i++) {
        struct spare *s = &spares[i];
        if (to <= s->start || from >= s->end) continue;
        if (from > s->start) { s->end = from; continue; }
        if (to < s->end) {
            bool move = from == s->start && !s->used;
            if (move) {
                uint64_t old = s->from;
                s->from = to - s->room;
                munmap((void *)old, s->from - old);
                mmap((void *)s->from, s->room, PROT_NONE, MAP_FIXED | MAP_PRIVATE | MAP_ANON | MAP_NORESERVE, -1, 0);
            }
            s->start = to;
            if (move) return true;
            continue;
        }
        if (s->used < s->room) munmap((void *)(s->from + s->used), s->room - s->used);
        *s = (struct spare){0};
    }
    return false;
}
// Where all memory is close together (`place`), there may be no gap within reach. So some is kept for that: 1 MB in every 64.
#define ISLANDS 64
static struct { uint64_t at; _Atomic uint32_t used; } islands[ISLANDS];
void mem_begin(void) {
    for (int i = 0; place && i < ISLANDS; i++) {
        void *m = mmap((void *)(place + ((uint64_t)i * 64 + 40) * (1 << 20)), 1 << 20, PROT_NONE, MAP_PRIVATE | MAP_ANON | MAP_NORESERVE, -1, 0);
        if (m != MAP_FAILED) islands[i].at = (uint64_t)m;
    }
}
static void *island_near(uint64_t low, uint64_t high, size_t len) {
    for (int i = 0; i < ISLANDS; i++) {
        uint32_t used = islands[i].used;
        while (islands[i].at + used >= low && islands[i].at + used <= high && used + len <= 1 << 20) {
            if (!atomic_compare_exchange_weak(&islands[i].used, &used, used + (uint32_t)len)) continue;
            void *m = (void *)(islands[i].at + used);
            return mprotect(m, len, PROT_READ | PROT_WRITE) ? NULL : m;
        }
    }
    return NULL;
}
// Memory that branches in the code at [start, end) can reach (they span 128 MB)
void *map_near(uint64_t start, uint64_t end, size_t len) {
    // The first gap above the code that is large enough, or else the closest one below. Another thread may be faster.
    uint64_t low = end - start < REACH ? end - REACH : start, high = start + REACH - len, best = 0, from, to;
    if (low < 1ull << 32) low = 1ull << 32;
    for (int tries = 0; tries < 20; tries++, best = 0) {
        for (uint64_t at = low; at <= high; at = to) {
            struct vm_region_submap_info_64 i;
            if (!region_at(at, &i, &from, &to)) from = to = ~0ull;
            if (from <= at || from - at < len) continue;
            if (at >= end) { best = at; break; }
            uint64_t last = PAGE_DOWN(from - len);
            if (last + len <= start) best = last;
        }
        if (!best) break;
        mach_vm_address_t got = best;
        if (!mach_vm_allocate(mach_task_self(), &got, len, VM_FLAGS_FIXED)) return (void *)got;
    }
    void *kept = place ? island_near(low, high, PAGE_UP(len)) : NULL;
    if (kept) return kept;
    note("no room for %zu bytes of helper code near %#llx-%#llx", len, start, end);
    return NULL;
}

// ---- memory that Android writes and runs ---------------------------------------------------
//
// macOS allows one of the two at a time. Such pages change sides when they are used the other way: a crash
// that the signal handler repairs. That is slow, but rare: mostly the end of a library's code, whose Mac
// page also holds the start of its data. Compilers that ask for writable code get it this way too.

// It's also when new code is rewritten: when it is about to run for the first time since it was written. That's
// why the second, runnable view of memory that is written through another view is in this list too (`view`).

static struct { _Atomic uint64_t from, to; _Atomic bool view; } mixes[512];
static _Atomic int mix_count;
static _Atomic uint32_t changes;  // of what may be done with memory

static void mixed_remove(uint64_t from, uint64_t to) {
    int n = mix_count;
    for (int i = 0; i < n; i++) {
        uint64_t a = mixes[i].from, b = mixes[i].to;
        if (!b || b <= from || a >= to) continue;
        if (a < from && b > to) {  // a hole in the middle
            mixes[i].to = from;
            if (mix_count < 512) { mixes[mix_count].from = to; mixes[mix_count].to = b; mixes[mix_count].view = mixes[i].view; mix_count++; }
        } else if (a < from) mixes[i].to = from;
        else if (b > to) mixes[i].from = to;
        else mixes[i].to = mixes[i].from = 0;
    }
}
static int mixed_at(uint64_t page) {
    for (int i = 0; i < mix_count; i++) if (page >= mixes[i].from && page < mixes[i].to) return i;
    return -1;
}
static long mixed_note(uint64_t from, uint64_t to, bool view) {
    changes++;
    mixed_remove(from, to);
    int i = 0;
    while (i < mix_count && mixes[i].to) i++;
    if (i == 512) return -12;
    mixes[i].from = from;
    mixes[i].view = view;
    mixes[i].to = to;
    if (i == mix_count) mix_count++;
    return 0;
}
static long mixed_put(uint64_t from, uint64_t to, bool view) {
    patch_forget(from, to - from, false);
    long r = mixed_note(from, to, view);
    return r ? r : err(mprotect((void *)from, to - from, view ? PROT_READ : PROT_READ | PROT_WRITE));
}
static long mixed_add(uint64_t from, uint64_t to) { return mixed_put(from, to, false); }
// The kernel couldn't write to a system call's arguments: maybe because of us. True if it's worth another try.
bool mixed_writable(void) {
    bool any = false;
    for (int i = 0; i < mix_count; i++) {
        uint64_t a = mixes[i].from, b = mixes[i].to;
        if (b && !mixes[i].view) any |= !mprotect((void *)a, b - a, PROT_READ | PROT_WRITE);
    }
    return any;
}
// Code that writes to its own page: that instruction runs in a page of its own, from where a breakpoint leads back.
// If it's the second half of ldxr/stxr, the first half comes along: the store only works if nothing at all has happened
// since the load, so with a signal in between it would fail forever.
struct step { uint32_t touch[16], code[64], exits[40]; uint64_t back[40], outer, from; int n, load; };

// The bits of a branch that say how far, and that distance
static int branch(uint32_t c, int *low, int64_t *far) {
    int bits = (c & 0xff000010) == 0x54000000 || (c & 0x7e000000) == 0x34000000 ? 19 : (c & 0x7e000000) == 0x36000000 ? 14 : (c & 0xfc000000) == 0x14000000 ? 26 : 0;
    *low = bits == 26 ? 0 : 5;
    if (bits) *far = (int32_t)(c << (32 - bits - *low)) >> (32 - bits);
    return bits;
}
static bool halves(uint32_t load, uint32_t store) { return (load & 0xffe003e0) == ((store & 0xffe003e0) | 1 << 22); }
// The code around the store at `at` that has both halves; returns where the load is.
static const uint32_t *pair_find(const uint32_t *at, const uint32_t **from, const uint32_t **last) {
    if ((*at & 0x3fc00000) != 0x08000000 || (*at >> 21 & 1 && !(*at >> 31))) return NULL;  // not stxr, stlxr, stxp, stlxp
    struct vm_region_submap_info_64 i;
    uint64_t low = PAGE_DOWN((uint64_t)at), high = low + PAGE, a, b;
    if (region_at(low - PAGE, &i, &a, &b) && a < low && i.protection & PROT_READ) low -= PAGE;
    int before = 0, after = 0, far_low;
    for (int n = 1; n < 24 && !before && (uint64_t)(at - n) >= low; n++) if (halves(at[-n], *at)) before = n;
    for (int n = 1; n < 24 && !after && (uint64_t)(at + n) < high; n++) if (halves(at[n], *at)) after = n;
    // The load may come behind the store. Then a branch behind that leads back to the store, or a little before it.
    for (int n = after + 1; after && n < after + 16 && (uint64_t)(at + n) < high; n++) {
        int64_t far;
        if (!branch(at[n], &far_low, &far) || n + far > 0 || n + far < -8 || (before && n + far <= -before)) continue;
        *from = at + n + far;
        *last = at + n;
        return at + after;
    }
    *from = at - before;
    *last = at;
    return before ? *from : NULL;
}
bool step_out(struct thread *t, uint64_t pc, uint64_t data, uint64_t *to) {
    const uint32_t *at = (const uint32_t *)pc, *from = at, *last = at, *load = pair_find(at, &from, &last);
    struct step *s = mmap((void *)place, PAGE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (s == MAP_FAILED) return false;
again:;
    if (!load) from = last = load = at;
    int n = (int)(last - from) + 1, exits = 1, low;
    s->back[0] = (uint64_t)(last + 1);
    for (int i = 0; i < n; i++) {
        uint32_t c = from[i];
        int64_t far;
        int bits = branch(c, &low, &far);
        bool leaves = bits && (i + far < 0 || i + far >= n);
        if (leaves && exits < 40) {
            uint32_t mask = (1u << bits) - 1;
            s->back[exits] = (uint64_t)(from + i + far);
            c = (c & ~(mask << low)) | ((uint32_t)(&s->exits[exits++] - &s->code[i]) & mask) << low;
        } else if (leaves || (n > 1 && !bits && ((c & 0x1f000000) == 0x10000000 || (c & 0x3b000000) == 0x18000000 || (c & 0x7c000000) == 0x14000000 || (c & 0xfe000000) == 0xd6000000))) {
            load = NULL;  // it needs its place: then only the store
            goto again;
        }
        s->code[i] = c;
    }
    s->code[n] = 0x14000000 | (uint32_t)(&s->exits[0] - &s->code[n]);
    for (int i = 0; i < exits; i++) s->exits[i] = 0xd4200000;  // brk
    // macOS stops the first write to a page that was just made writable, which would end the pair as well. So this writes
    // to it before: adds 0, with two registers put aside.
    const uint32_t touch[] = {
        0xa9bf47f0,  // stp x16, x17, [sp, #-16]!
        0xd2800010 | (uint32_t)(data & 0xffff) << 5, 0xf2a00010 | (uint32_t)(data >> 16 & 0xffff) << 5,  // x16 = data
        0xf2c00010 | (uint32_t)(data >> 32 & 0xffff) << 5, 0xf2e00010 | (uint32_t)(data >> 48) << 5,
        0xd2800011, 0x38310211,  // mov x17, #0; ldaddb w17, w17, [x16]
        0xa8c147f0,  // ldp x16, x17, [sp], #16
        0x14000000 | (uint32_t)(s->code + (load - from) - (s->touch + 8)),
    };
    memcpy(s->touch, touch, sizeof touch);
    s->outer = t->step;
    s->from = (uint64_t)from;
    s->n = n;
    s->load = (int)(load - from);
    mprotect(s, PAGE, PROT_READ | PROT_EXEC);
    sys_icache_invalidate(s, sizeof *s);
    t->step = (uint64_t)s;
    *to = (uint64_t)(n > 1 ? s->touch : s->code);
    return true;
}
bool step_back(struct thread *t, ucontext_t *u) {
    struct step *s = (void *)t->step;
    int64_t i = (int64_t)(u->uc_mcontext->__ss.__pc - (uint64_t)s->exits) / 4;
    if (i < 0 || i >= 40) return false;
    u->uc_mcontext->__ss.__pc = s->back[i];
    t->step = s->outer;
    munmap(s, PAGE);
    return true;
}
void step_undo(struct thread *t, ucontext_t *u) {
    struct step *s = (void *)t->step;
    struct __darwin_arm_thread_state64 *r = &u->uc_mcontext->__ss;
    uint64_t pc = r->__pc;
    if (pc >= (uint64_t)s->touch && pc < (uint64_t)s->code) {
        if (pc > (uint64_t)s->touch) { r->__x[16] = ((uint64_t *)r->__sp)[0]; r->__x[17] = ((uint64_t *)r->__sp)[1]; r->__sp += 16; }
        r->__pc = s->from + (uint64_t)s->load * 4;
    } else if (pc >= (uint64_t)s->code && pc < (uint64_t)(s->code + s->n)) r->__pc = s->from + (pc - (uint64_t)s->code);
    else return;
    t->step = s->outer;
    munmap(s, PAGE);
}
static bool run_page(uint64_t page);
static void run_tail(uint64_t page);
static bool allowed_now(struct thread *t, uint64_t at, uint64_t esr);
// In the signal handler
bool mixed_fault(struct thread *t, ucontext_t *u) {
    uint64_t esr = u->uc_mcontext->__es.__esr, kind = esr >> 26, pc = u->uc_mcontext->__ss.__pc;
    uint64_t page = PAGE_DOWN(kind == 0x20 ? pc : u->uc_mcontext->__es.__far);
    if (kind == 0x20) {
        uint64_t moved = patch_moved(pc);
        if (moved) {
            if (patch_often(pc)) run_tail(page);
            u->uc_mcontext->__ss.__pc = moved;
            return true;
        }
    }
    int i = mixed_at(page);
    if (i < 0) return allowed_now(t, kind == 0x20 ? pc : u->uc_mcontext->__es.__far, esr);
    if (kind == 0x20) return run_page(page);
    if (kind != 0x24 || mixes[i].view || !(esr & 64)) return false;
    // This interruption makes the second half of ldxr/stxr fail. If the program calls into the page before it tries again,
    // that never ends, so both halves run as if the page was the code's own.
    bool half = (*(uint32_t *)pc & 0x3fc00000) == 0x08000000;
    if ((page == PAGE_DOWN(pc) || half) && t) {
        uint64_t to;
        if (!step_out(t, pc, u->uc_mcontext->__es.__far, &to)) return false;
        u->uc_mcontext->__ss.__pc = to;
    }
    return !mprotect((void *)page, PAGE, PROT_READ | PROT_WRITE);
}

// ---- pages whose quarters differ -----------------------------------------------------------

struct part { uint64_t page; uint8_t prot[4]; struct part *next; };
#define BUCKETS 1024
static struct part *parts[BUCKETS];
static size_t part_count;
static pthread_mutex_t parts_lock = PTHREAD_MUTEX_INITIALIZER;

void mem_lock(void) { pthread_mutex_lock(&parts_lock); patch_lock(); }
void mem_unlock(void) { patch_unlock(); pthread_mutex_unlock(&parts_lock); }
void mem_after_fork(void) { patch_after_fork(); pthread_mutex_init(&parts_lock, NULL); }

static struct part **slot(uint64_t page) {
    struct part **p = &parts[page / PAGE % BUCKETS];
    while (*p && (*p)->page != page) p = &(*p)->next;
    return p;
}
static void drop(struct part **p) { struct part *dead = *p; *p = dead->next; keep_free(dead); part_count--; }

static struct part *part_get(uint64_t page) {
    struct part **p = slot(page);
    if (*p) return *p;
    struct vm_region_submap_info_64 i;
    uint64_t start, end;
    uint8_t now = region_at(page, &i, &start, &end) && start <= page ? (uint8_t)i.protection : GONE;
    struct part *n = keep_new(sizeof *n);
    n->page = page;
    memset(n->prot, now, 4);
    part_count++;
    return *p = n;
}

// Whole pages changed: what we knew about their quarters no longer matters.
static void parts_forget(uint64_t from, uint64_t to) {
    if (!part_count) return;
    if ((to - from) / PAGE < part_count) {
        for (uint64_t p = from; p < to; p += PAGE) { struct part **s = slot(p); if (*s) drop(s); }
        return;
    }
    for (int b = 0; b < BUCKETS; b++)
        for (struct part **p = &parts[b]; *p;)
            if ((*p)->page >= from && (*p)->page < to) drop(p); else p = &(*p)->next;
}

static void part_mark(struct part *p, uint64_t from, uint64_t to, uint8_t prot) {
    for (int q = 0; q < 4; q++) {
        uint64_t at = p->page + (uint64_t)q * 4096;
        if (at >= from && at < to) p->prot[q] = prot;
    }
}

// Whether a program may write at this address, as far as we know better than macOS.
bool part_writable(uint64_t at) {
    if (!part_count) return true;
    pthread_mutex_lock(&parts_lock);
    struct part *p = *slot(PAGE_DOWN(at));
    uint8_t prot = p ? p->prot[at % PAGE / 4096] : PROT_WRITE;
    pthread_mutex_unlock(&parts_lock);
    return prot != GONE && prot & PROT_WRITE;
}

// Whether a quarter of a page has been unmapped, while the rest of the page is still there.
static bool part_gone(uint64_t at) {
    if (!part_count) return false;
    pthread_mutex_lock(&parts_lock);
    struct part *p = *slot(PAGE_DOWN(at));
    bool gone = p && p->prot[at % PAGE / 4096] == GONE;
    pthread_mutex_unlock(&parts_lock);
    return gone;
}

// Make the real page match its quarters.
static long part_apply(struct part *p) {
    int prot = 0, live = 0;
    for (int q = 0; q < 4; q++) if (p->prot[q] != GONE) { prot |= p->prot[q]; live++; }
    uint64_t page = p->page;
    bool same = p->prot[0] == p->prot[1] && p->prot[1] == p->prot[2] && p->prot[2] == p->prot[3];
    if (same) drop(slot(page));
    if (!live) return err(munmap((void *)page, PAGE));
    if (prot & PROT_WRITE && prot & PROT_EXEC) {
        if (!patch_moved(page)) return mixed_add(page, page + PAGE);
        prot = PROT_READ | PROT_WRITE;  // its code runs elsewhere
    }
    if (mix_count) mixed_remove(page, page + PAGE);
    return err(mprotect((void *)page, PAGE, prot));
}

// The end of a library's code, whose copy is called through pointers all the time (tables of functions are often there),
// and which nobody writes to: now it runs itself, and the next one to write to the data behind it has to wait.
static void run_tail(uint64_t page) {
    pthread_mutex_lock(&parts_lock);
    struct part *p = part_count ? *slot(page) : NULL;
    int prot = 0;
    for (int q = 0; p && q < 4; q++) if (p->prot[q] != GONE) prot |= p->prot[q];
    if (prot & PROT_WRITE && prot & PROT_EXEC && !mixed_note(page, page + PAGE, false)) mprotect((void *)page, PAGE, PROT_READ | PROT_EXEC);
    pthread_mutex_unlock(&parts_lock);
}

// A page that was written to is about to run
static bool run_page(uint64_t page) {
    struct vm_region_submap_info_64 i;
    uint64_t start, end;
    bool ok = true;
    pthread_mutex_lock(&parts_lock);
    if (region_at(page, &i, &start, &end) && start <= page && !(i.protection & VM_PROT_EXECUTE)) {  // or else another thread was faster
        struct part *p = part_count ? *slot(page) : NULL;
        for (uint64_t q = 0; q < (p ? 4 : 1) && ok; q++) {
            uint64_t from = page + q * 4096, len = p ? 4096 : PAGE;
            if ((p && !(p->prot[q] & PROT_EXEC)) || !patch_needed(from, len)) continue;
            ok = !mprotect((void *)page, PAGE, PROT_READ | PROT_WRITE);
            if (!ok) break;
            patch_drop_unused(from, len);
            ok = patch_code(from, len, 0, 0, 0, 0) >= 0;
        }
        ok = ok && !mprotect((void *)page, PAGE, PROT_READ | PROT_EXEC);
    }
    pthread_mutex_unlock(&parts_lock);
    return ok;
}

// Can the whole Mac page be replaced? Yes if nobody can see the quarters outside [from, to).
static bool part_alone(struct part *p, uint64_t from, uint64_t to) {
    for (int q = 0; q < 4; q++) {
        uint64_t at = p->page + (uint64_t)q * 4096;
        if ((at < from || at >= to) && p->prot[q] != GONE && p->prot[q] != 0) return false;
    }
    return true;
}

// ---- mapping -----------------------------------------------------------------------------

// Memory that one view writes and another runs, for compilers. macOS won't run an unsigned file's
// pages, so from now on every view of this part of the file shows ordinary memory instead.
// Reading or writing the file itself no longer affects them.
static long map_shared_code(uint64_t want, uint64_t len, int prot, int flags, int fd, uint64_t off) {
    char *file = mmap(NULL, len, PROT_READ, MAP_SHARED, fd, (off_t)off);
    if (file == MAP_FAILED) return err(-1);
    struct vm_region_submap_info_64 i;
    uint64_t start, end;
    mach_vm_address_t mem = 0;
    vm_prot_t cur, max;
    if (!region_at((uint64_t)file, &i, &start, &end) || mach_vm_allocate(mach_task_self(), &mem, len, VM_FLAGS_ANYWHERE)) die("no memory for compiled code");
    uint64_t object = i.object_id_full;
    static const char empty[PAGE];
    for (uint64_t p = 0; p < len; p += PAGE)  // usually all empty; don't use memory for that
        if (memcmp(file + p, empty, PAGE)) memcpy((char *)mem + p, file + p, PAGE);
    munmap(file, len);
    for (uint64_t at = 0; region_at(at, &i, &start, &end); at = end) {
        if (i.object_id_full != object || i.offset >= off + len || i.offset + (end - start) <= off) continue;
        uint64_t from = i.offset > off ? i.offset : off, to = i.offset + (end - start) < off + len ? i.offset + (end - start) : off + len;
        mach_vm_address_t view = start + from - i.offset;
        if (mach_vm_remap(mach_task_self(), &view, to - from, 0, VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE, mach_task_self(), mem + from - off,
                FALSE, &cur, &max, VM_INHERIT_SHARE) || mprotect((void *)view, to - from, i.protection)) die("can't share compiled code");
    }
    mach_vm_address_t at = want;
    kern_return_t k = mach_vm_remap(mach_task_self(), &at, len, 0, flags & MAP_FIXED ? VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE : VM_FLAGS_ANYWHERE,
        mach_task_self(), mem, FALSE, &cur, &max, VM_INHERIT_SHARE);
    munmap((void *)mem, len);
    long r = k ? -12 : mixed_put(at, at + len, true);
    return r < 0 ? r : (long)at;
}

// Where the code of this library, about to be mapped at `at`, shares its last Mac page with data that can be written
static uint64_t tail_of(int fd, uint64_t at, uint64_t off, const struct spare *s, uint64_t *tail_end) {
    char file[4096];
    mach_vm_size_t got = 0;
    if (at == s->start) got = (mach_vm_size_t)pread(fd, file, sizeof file, (off_t)off);
    else mach_vm_read_overwrite(mach_task_self(), s->start, sizeof file, (mach_vm_address_t)file, &got);  // the linker has mapped it before
    const struct ehdr *h = (void *)file;
    if (got != sizeof file || !elf_is_arm64(h) || h->phoff + h->phnum * sizeof(struct phdr) > sizeof file) return 0;
    const struct phdr *ph = (void *)(file + h->phoff);
    uint64_t base = 0, end = 0, tail = 0;
    for (int i = 0; i < h->phnum; i++) {
        if (ph[i].type != PT_LOAD) continue;
        if (!base) base = s->start - (ph[i].vaddr & ~4095ull);
        uint64_t from = base + ph[i].vaddr;
        if (ph[i].flags & 1 && at >= PAGE_DOWN(from) && at < from + ph[i].filesz) end = from + (ph[i].filesz & ~3ull);  // its first page may be mapped by itself
        else if (end && ph[i].flags & 2 && from >= end && PAGE_DOWN(from) < end) { tail = PAGE_DOWN(from); break; }
    }
    *tail_end = end;
    return tail >= at ? tail : 0;
}

// Whole Mac pages with a part of a file that starts within one of its Mac pages, so that macOS can't map it. It's a copy,
// and if it's large and constant, all processes share it.
static long map_shifted(uint64_t at, uint64_t len, int prot, int flags, int fd, uint64_t off, uint64_t bytes) {
    struct code k;
    bool keep = flags & MAP_FIXED && !(prot & PROT_WRITE) && len >= 1 << 18 && cache_key(&k, fd, at, len, off, bytes, at);
    if (keep && cache_map(&k, at, at, 0, prot)) return (long)at;
    char *m = mmap((void *)at, len, PROT_READ | PROT_WRITE, (flags & MAP_FIXED) | MAP_PRIVATE | MAP_ANON, -1, 0);
    if (m == MAP_FAILED) return err(-1);
    size_t done = 0;
    for (ssize_t n; done < bytes && (n = pread(fd, m + done, bytes - done, (off_t)(off + done))) > 0;) done += (size_t)n;
    if (keep) {
        cache_store(&k, fd, at, at, 0);
        if (cache_map(&k, at, at, 0, prot)) return (long)at;
    }
    return mprotect(m, len, prot) < 0 ? err(-1) : (long)m;
}

// Whole Mac pages. Code is copied and rewritten, so it never shares memory with its file.
static long map_pages(uint64_t at, uint64_t len, int prot, int flags, int fd, uint64_t off, uint64_t bytes) {
    if (flags & MAP_FIXED) { patch_forget(at, len, true); if (mix_count) mixed_remove(at, at + len); }
    else if (at < place) at = place;
    struct file *f = fd < 0 ? NULL : file_at((uint64_t)fd);
    if (f) return f->kind == FILE_BINDER ? binder_map(thread_self(), f, at, bytes, prot, flags & MAP_FIXED) : -19;
    if (!(prot & PROT_EXEC) && fd >= 0 && off % PAGE) return map_shifted(at, len, prot, flags, fd, off, bytes);
    if (!(prot & PROT_EXEC)) return err((long)mmap((void *)at, len, prot, flags, fd, (off_t)off));
    if (flags & MAP_SHARED && prot & PROT_WRITE) { note("mmap: shared writable code isn't supported"); return -13; }
    if (flags & MAP_SHARED && fd >= 0) return map_shared_code(at, len, prot, flags, fd, off);
    struct spare *s = fd >= 0 && flags & MAP_FIXED && !(prot & PROT_WRITE) ? spare_of(at, len) : NULL;
    uint64_t pool = s ? s->from + s->used : 0;
    uint64_t tail_end = 0, tail = s ? tail_of(fd, at, off, s, &tail_end) : 0;
    if (tail_end > at + len) tail = 0;
    struct code k;
    if (s && !cache_key(&k, fd, at, len, off, bytes, pool)) s = NULL;  // it can't be stored: then only for this process
    if (s && cache_map(&k, at, pool, s->room - s->used, PROT_READ | PROT_EXEC)) {
        s->used += k.pool;
        patch_known(at, len, pool, k.pool, tail, tail_end);
        return (long)at;
    }
    void *m = mmap((void *)at, len, PROT_READ | PROT_WRITE, (flags & MAP_FIXED) | MAP_PRIVATE | MAP_ANON, -1, 0);
    if (m == MAP_FAILED) return err(-1);
    if (fd >= 0) {
        size_t done = 0;
        for (ssize_t n; done < bytes && (n = pread(fd, (char *)m + done, bytes - done, (off_t)(off + done))) > 0;) done += (size_t)n;
        quirks_apply(fd, m, off, done);
        int r = patch_here((uint64_t)m, PAGE_UP(done), tail, tail_end);
        if (r < 0) { munmap(m, len); return r; }
        if (s && r != 1) {  // the next one to need it finds it done; and so do we
            cache_store(&k, fd, at, pool, (size_t)r);
            if (cache_map(&k, at, pool, (size_t)r, PROT_READ | PROT_EXEC)) return (long)at;
        }
    }
    if (prot & PROT_WRITE) { long r = mixed_add((uint64_t)m, (uint64_t)m + len); return r < 0 ? r : (long)m; }
    return mprotect(m, len, prot) < 0 ? err(-1) : (long)m;
}

// Part of a Mac page, at a fixed place where the neighbours are in use: fill it in by hand.
static long map_part(struct part *p, uint64_t from, uint64_t to, int prot, int flags, int fd, uint64_t off) {
    if (flags & MAP_SHARED) { note("mmap: can't share part of a page (%#llx)", from); return -22; }
    if (mprotect((void *)p->page, PAGE, PROT_READ | PROT_WRITE) < 0) return err(-1);
    memset((void *)from, 0, to - from);
    if (fd >= 0) pread(fd, (void *)from, to - from, (off_t)off);
    if (prot & PROT_EXEC) { int r = patch_here(from, to - from, 0, 0); if (r < 0) return r; }
    part_mark(p, from, to, (uint8_t)prot);
    return part_apply(p);
}

static long map_fixed(uint64_t from, uint64_t to, int prot, int flags, int fd, uint64_t off) {
    struct file *f = fd < 0 ? NULL : file_at((uint64_t)fd);
    bool whole = fd < 0 || (from - off) % PAGE == 0 || (flags & MAP_PRIVATE && !f);  // the last ones as copies
    // Edges nobody else is using can be mapped as whole pages, together with the middle.
    uint64_t start = PAGE_UP(from), end = PAGE_DOWN(to);
    struct part *head = from % PAGE ? part_get(PAGE_DOWN(from)) : NULL, *tail = NULL;
    if (to % PAGE && !(head && PAGE_DOWN(to) == head->page)) tail = part_get(end);
    if (!whole) start = end = 0;
    if (whole && head && part_alone(head, from, to) && (fd < 0 || off >= from - head->page)) start = head->page;
    if (whole && tail && part_alone(tail, from, to)) end = tail->page + PAGE;
    if (start < end) {
        long r = map_pages(start, end - start, prot, flags, fd, fd < 0 ? 0 : off + start - from, end - start);
        if (r < 0) return r;
        parts_forget(PAGE_UP(from), PAGE_DOWN(to));
    }
    for (uint64_t page = PAGE_DOWN(from); page < to; page += PAGE) {
        if (page >= start && page < end) {
            if (page >= from && page + PAGE <= to) { page = PAGE_DOWN(to) - PAGE; continue; }  // done above
            struct part *p = part_get(page);
            part_mark(p, from, to, (uint8_t)prot);
            long r = part_apply(p);
            if (r < 0) return r;
            continue;
        }
        struct part *p = part_get(page);
        uint64_t a = page > from ? page : from, b = page + PAGE < to ? page + PAGE : to;
        bool gone = p->prot[0] == GONE && p->prot[1] == GONE && p->prot[2] == GONE && p->prot[3] == GONE;
        if (gone && mmap((void *)page, PAGE, PROT_READ | PROT_WRITE, MAP_FIXED | MAP_PRIVATE | MAP_ANON, -1, 0) == MAP_FAILED) return err(-1);
        long r = map_part(p, a, b, prot, flags, fd, off + (a - from));
        if (r < 0) return r;
    }
    return (long)from;
}

SYS(mmap) {
    UNUSED;
    uint64_t len = UP4(b), off = f;
    int prot = prot_to_mac(c), fd = (int)e, flags = d & L_SHARED ? MAP_SHARED : MAP_PRIVATE;
    if (!b || off % SMALL) return -22;
    if (d & L_NORESERVE) flags |= MAP_NORESERVE;
    if (d & L_ANON) { flags |= MAP_ANON; fd = -1; off = 0; }
    if (fd >= 0 && flags & MAP_SHARED && prot & PROT_WRITE && seals_of(fd) & 24) return -1;
    if (fd >= 0 && flags & MAP_PRIVATE && world->api < 31 && ashmem_empty(fd)) { flags |= MAP_ANON; fd = -1; off = 0; }  // up to Android 11, ART's heap
    pthread_mutex_lock(&parts_lock);
    long r;
    if (d & L_FIXED) {
        if (a % SMALL) r = -22;
        else if (a < 1ull << 32 || a < place) r = -12;  // macOS keeps the first 4 GB out of reach
        else r = map_fixed(a, a + len, prot, flags | MAP_FIXED, fd, off);
    } else if (!a && d & L_ANON && !(d & L_NORESERVE) && !prot && flags & MAP_PRIVATE) {
        r = (long)reserve(PAGE_UP(len));
        if (!r) r = -12;
        else {
            uint64_t to = (uint64_t)r + len;
            parts_forget((uint64_t)r, PAGE_UP(to));
            if (to % PAGE) part_mark(part_get(PAGE_DOWN(to)), to, PAGE_UP(to), GONE);
        }
    } else {
        uint64_t skip = off % PAGE, total = PAGE_UP(skip + len);
        r = map_pages(PAGE_DOWN(a), total, prot, flags, fd, off - skip, skip + len);
        if (r > 0) {
            uint64_t m = (uint64_t)r, from = m + skip, to = from + len;
            if (d & L_FIXED_NOREPLACE && from != a) {
                munmap((void *)m, total);
                r = -17;
            } else {
                parts_forget(m, m + total);
                if (skip) { struct part *p = part_get(m); part_mark(p, m, from, GONE); if (to < m + PAGE) part_mark(p, to, m + PAGE, GONE); }
                if (to % PAGE && (!skip || to > m + PAGE)) part_mark(part_get(PAGE_DOWN(to)), to, PAGE_UP(to), GONE);
                r = (long)from;
            }
        }
    }
    pthread_mutex_unlock(&parts_lock);
    return r;
}

// Another thread may have changed the page after the fault. Linux looks again before it reports one, so we do, too. Android 7's
// compiler makes all of its code writable for a moment, each time that it adds some, while other threads run it.
static bool allowed_now(struct thread *t, uint64_t at, uint64_t esr) {
    uint64_t kind = esr >> 26, why = esr & 0x3c;
    if (!t || t->in_host || (kind != 0x20 && kind != 0x24) || (why != 4 && why != 12)) return false;  // not there, or not allowed
    int want = kind == 0x20 ? VM_PROT_EXECUTE : esr & 64 ? VM_PROT_WRITE : VM_PROT_READ;
    struct vm_region_submap_info_64 i;
    uint64_t start, end;
    pthread_mutex_lock(&parts_lock);  // so a change that has begun is complete
    uint32_t now = changes;
    bool yes = mixed_at(PAGE_DOWN(at)) >= 0 || (region_at(at, &i, &start, &end) && start <= at && i.protection & want);
    yes = yes && !(t->again_at == at && t->again == now);
    pthread_mutex_unlock(&parts_lock);
    if (yes) { t->again_at = at; t->again = now; }
    return yes;
}

// Apply a change to [from, to): partial pages at the edges through their quarters, the rest directly.
static long change(uint64_t from, uint64_t to, uint8_t prot, long (*whole)(uint64_t from, uint64_t to, int prot)) {
    long r = 0;
    changes++;
    while (from < to && !r) {
        uint64_t page = PAGE_DOWN(from);
        if (page == from && to - from >= PAGE) {
            uint64_t end = PAGE_DOWN(to);
            r = whole(from, end, prot);
            if (!r) parts_forget(from, end);
            from = end;
        } else {
            uint64_t end = page + PAGE < to ? page + PAGE : to;
            struct part *p = part_get(page);
            if (prot == GONE || (prot & (PROT_WRITE | PROT_EXEC)) == PROT_WRITE) patch_forget(from, end - from, prot == GONE);
            part_mark(p, from, end, prot);
            r = part_apply(p);
            from = end;
        }
    }
    return r;
}

static long unmap_whole(uint64_t from, uint64_t to, int prot) {
    patch_forget(from, to - from, true);
    if (mix_count) mixed_remove(from, to);
    return spares_unmap(from, to) ? 0 : err(munmap((void *)from, to - from));
}
static long protect_whole(uint64_t from, uint64_t to, int prot) {
    if (prot & PROT_WRITE && prot & PROT_EXEC) return mixed_add(from, to);
    if (mix_count) mixed_remove(from, to);
    if (prot & PROT_WRITE) patch_forget(from, to - from, false);
    return err(mprotect((void *)from, to - from, prot));
}

SYS(munmap) {
    UNUSED;
    if (a % SMALL || !b) return -22;
    uint64_t end = a + UP4(b);
    if (t && t->r.sp > a && t->r.sp <= end) {  // a thread freeing its own stack on the way out
        t->unmap_at = a;
        t->unmap_len = b;
        return 0;
    }
    pthread_mutex_lock(&parts_lock);
    long r = change(a, end, GONE, unmap_whole);
    pthread_mutex_unlock(&parts_lock);
    return r;
}

SYS(mprotect) {
    UNUSED;
    if (a % SMALL) return -22;
    if (!b) return 0;
    uint64_t end = a + UP4(b);
    int prot = prot_to_mac(c);
    long r = 0;
    pthread_mutex_lock(&parts_lock);
    if (prot & PROT_EXEC && !(prot & PROT_WRITE)) {
        uint64_t from = PAGE_DOWN(a), to = PAGE_UP(end);
        // Write access to a private file mapping gives us our own copy of the page.
        if (!patched_already(a, end - a)) r = mprotect((void *)from, to - from, PROT_READ | PROT_WRITE) < 0 ? err(-1) : patch_here(a, end - a, 0, 0);
    }
    if (r >= 0) r = change(a, end, (uint8_t)prot, protect_whole);
    pthread_mutex_unlock(&parts_lock);
    return r;
}

// The file that a mapping shows, to map more of it
static int file_behind(uint64_t at, bool write) {
    struct proc_regionwithpathinfo r;
    if (proc_pidinfo(getpid(), PROC_PIDREGIONPATHINFO, at, &r, sizeof r) <= 0 || r.prp_prinfo.pri_address > at) return -1;
    const struct vinfo_stat *want = &r.prp_vip.vip_vi.vi_stat;
    struct stat s;
    if (!want->vst_ino) return -1;
    int fd = open(r.prp_vip.vip_path, (write ? O_RDWR : O_RDONLY) | O_CLOEXEC | O_NONBLOCK);
    if (fd >= 0) {
        if (!fstat(fd, &s) && s.st_ino == want->vst_ino && s.st_dev == (dev_t)want->vst_dev) return fd;
        close(fd);
    }
    for (int i = 0, n = getdtablesize(); i < n; i++)  // it was deleted or renamed: the program may still have it open
        if (!fstat(i, &s) && s.st_ino == want->vst_ino && s.st_dev == (dev_t)want->vst_dev) return fcntl(i, F_DUPFD_CLOEXEC, 0);
    return -1;
}

// More of a shared file. The new part has to show the file, too; databases like SQLite count on that.
static long grow_file(uint64_t a, uint64_t old_len, uint64_t new_len, uint64_t want, const struct vm_region_submap_info_64 *i, uint64_t start) {
    uint64_t end = a + old_len, page = PAGE_DOWN(end - 1);
    int prot = i->protection;
    pthread_mutex_lock(&parts_lock);
    struct part *p = part_count ? *slot(page) : NULL;
    if (p) {
        prot = p->prot[(end - 1) % PAGE / 4096];
        bool room = !want && a + new_len <= page + PAGE;  // the Mac's page shows the rest already
        for (uint64_t q = end; room && q < a + new_len; q += 4096) room = p->prot[q % PAGE / 4096] == GONE;
        if (room) {
            part_mark(p, end, a + new_len, (uint8_t)prot);
            long r = part_apply(p);
            pthread_mutex_unlock(&parts_lock);
            return r ? r : (long)a;
        }
    }
    pthread_mutex_unlock(&parts_lock);
    int fd = file_behind(a, i->max_protection & VM_PROT_WRITE);
    if (fd < 0) return 0;
    long to = sys_mmap(NULL, want, new_len, (uint64_t)prot, L_SHARED | (want ? L_FIXED : 0), (uint64_t)fd, i->offset + a - start);
    close(fd);
    if (to > 0) sys_munmap(NULL, a, old_len, 0, 0, 0, 0);
    return to;
}

// Other threads may read what a fixed mremap replaces: Android's linker does so with the table for its checks of calls
// (CFI), and a check that finds zeros there ends the program. So the new bytes go over the old ones, without a gap.
#define REPLACED_AT_ONCE (4 << 20)
static bool replace(uint64_t to, uint64_t from, uint64_t n, int protection) {
    struct vm_region_submap_info_64 i;
    uint64_t start, end;
    if (n > REPLACED_AT_ONCE) return false;
    for (uint64_t at = to; at < to + n; at = end) {
        if (!region_at(at, &i, &start, &end) || start > at || i.external_pager || i.inheritance == VM_INHERIT_SHARE || (i.protection & VM_PROT_EXECUTE)) return false;
    }
    for (uint64_t at = to; at < to + n; at += SMALL) if (part_gone(at)) return false;
    if (sys_mprotect(NULL, to, n, 3, 0, 0, 0)) return false;
    memcpy((void *)to, (void *)from, n);
    sys_mprotect(NULL, to, n, (uint64_t)protection, 0, 0, 0);
    sys_munmap(NULL, from, n, 0, 0, 0, 0);
    return true;
}
SYS(mremap) {
    UNUSED;
    uint64_t old_len = UP4(b), new_len = UP4(c);
    bool fixed = d & 2;
    if (a % SMALL || !c || (fixed && e % SMALL)) return -22;
    if (!fixed && new_len <= old_len) return new_len < old_len ? sys_munmap(NULL, a + new_len, old_len - new_len, 0, 0, 0, 0) ?: (long)a : (long)a;
    if (!fixed && !(d & 1)) return -12;
    struct vm_region_submap_info_64 i;
    uint64_t start, end, move = old_len < new_len ? old_len : new_len;
    if (!region_at(a, &i, &start, &end) || start > a) return -14;
    if (new_len > old_len && i.external_pager && i.inheritance == VM_INHERIT_SHARE) {
        long r = grow_file(a, old_len, new_len, fixed ? e : 0, &i, start);
        if (r) return r;
    }
    if (fixed && new_len == old_len && end >= a + old_len && !i.external_pager && i.inheritance != VM_INHERIT_SHARE && !(i.protection & VM_PROT_EXECUTE)
        && (e >= a + old_len || a >= e + new_len) && replace(e, a, new_len, i.protection)) return (long)e;
    long to = sys_mmap(NULL, fixed ? e : 0, new_len, 3, 2 | L_ANON | (fixed ? L_FIXED : 0), ~0ull, 0);
    if (to < 0) return to;
    mach_vm_address_t at = (uint64_t)to;
    vm_prot_t cur, max;
    if (a % PAGE || to % PAGE || move % PAGE || mach_vm_remap(mach_task_self(), &at, move, 0, VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE,
            mach_task_self(), a, FALSE, &cur, &max, VM_INHERIT_DEFAULT))
        memcpy((void *)to, (void *)a, move);
    sys_mprotect(NULL, (uint64_t)to, new_len, (uint64_t)i.protection, 0, 0, 0);
    sys_munmap(NULL, a, old_len, 0, 0, 0, 0);
    return to;
}

SYS(madvise) {
    UNUSED;
    if (a % SMALL) return -22;
    uint64_t end = a + UP4(b);
    if (c == 8) return PAGE_UP(a) < PAGE_DOWN(end) ? err(madvise((void *)PAGE_UP(a), PAGE_DOWN(end) - PAGE_UP(a), MADV_FREE)) : 0;
    if (c != 4) return 0;
    // MADV_DONTNEED: on Linux private anonymous pages read as zero afterwards, on macOS they don't.
    for (uint64_t at = a; at < end;) {
        struct vm_region_submap_info_64 i;
        uint64_t start, stop;
        if (!region_at(at, &i, &start, &stop) || start >= end) break;
        uint64_t from = start > at ? start : at, to = stop < end ? stop : end;
        if (!i.external_pager && i.share_mode != SM_TRUESHARED && i.share_mode != SM_SHARED && !(i.protection & VM_PROT_EXECUTE)) {
            uint64_t first = PAGE_UP(from), last = PAGE_DOWN(to);
            if (first < last) mmap((void *)first, last - first, i.protection, MAP_FIXED | MAP_PRIVATE | MAP_ANON, -1, 0);
            else first = last = to;
            if (i.protection & VM_PROT_WRITE) { memset((void *)from, 0, (first < to ? first : to) - from); memset((void *)last, 0, to - last); }
        }
        at = to;
    }
    return 0;
}

// Which pages are in memory: a byte for each of Android's pages
SYS(mincore) {
    UNUSED;
    if (a % SMALL) return -22;
    uint8_t *out = (uint8_t *)c;
    for (uint64_t at = a, end = a + UP4(b); at < end;) {
        struct vm_region_submap_info_64 i;
        uint64_t start, stop;
        if (!region_at(at, &i, &start, &stop) || start > at) return -12;
        if (stop > end) stop = end;
        while (at < stop) {
            char now[256];
            uint64_t page = PAGE_DOWN(at), n = (PAGE_UP(stop) - page) / PAGE;
            if (n > sizeof now) n = sizeof now;
            if (mincore((void *)page, n * PAGE, now) < 0) memset(now, 1, n);
            for (; at < stop && at < page + n * PAGE; at += SMALL) {
                if (part_gone(at)) return -12;
                *out++ = now[(at - page) / PAGE] & 1;
            }
        }
    }
    return 0;
}

// The program may not write there itself, but its debugger may, as on Linux. All of it is in one page.
long mem_poke(uint64_t at, const void *from, uint64_t n) {
    struct vm_region_submap_info_64 i;
    uint64_t start, end, page = PAGE_DOWN(at);
    long r = 0;
    pthread_mutex_lock(&parts_lock);
    if (!region_at(at, &i, &start, &end) || start > at) r = -14;
    else {
        bool may = i.protection & PROT_WRITE;
        if (!may && mprotect((void *)page, PAGE, PROT_READ | PROT_WRITE)) r = -14;
        else {
            memcpy((void *)at, from, n);
            if (!may) mprotect((void *)page, PAGE, i.protection);
            if (i.protection & PROT_EXEC) sys_icache_invalidate((void *)at, n);
        }
        changes++;
    }
    pthread_mutex_unlock(&parts_lock);
    return r;
}

// Our own memory, without crashing on bad addresses, which stack traces rely on, or that of a process that we trace
static long vm_copy_(uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e, bool write);
SYS(process_vm_writev) { UNUSED; return vm_copy_(a, b, c, d, e, true); }
SYS(process_vm_readv) { UNUSED; return vm_copy_(a, b, c, d, e, false); }
static long vm_copy_(uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e, bool write) {
    struct vec { uint64_t at, len; } *to = (void *)b, *from = (void *)d;
    int pid = pid_out((int)a);
    if (pid != getpid()) {
        struct task *k = proc_find(pid) ? NULL : task_find((int)a);
        if (k) pid = k->pid;
        if (!proc_find(pid)) return -3;
    }
    long done = 0;
    uint64_t i = 0, j = 0, x = 0, y = 0;
    while (i < c && j < e) {
        uint64_t n = to[i].len - x < from[j].len - y ? to[i].len - x : from[j].len - y;
        mach_vm_size_t got = 0;
        long r = (long)n;
        if (n && pid != getpid()) r = trace_memory(pid, from[j].at + y, (uint8_t *)to[i].at + x, n, write);
        else if (n && mach_vm_read_overwrite(mach_task_self(), write ? to[i].at + x : from[j].at + y, n, write ? from[j].at + y : to[i].at + x, &got)) r = -14;
        if (r < 0) return done ? done : r;
        done += r; x += n; y += n;
        if (r < (long)n) return done;
        if (x == to[i].len) { i++; x = 0; }
        if (y == from[j].len) { j++; y = 0; }
    }
    return done;
}

SYS(msync) { UNUSED; return err(msync((void *)PAGE_DOWN(a), b + a % PAGE, (c & 1 ? MS_ASYNC : 0) | (c & 2 ? MS_INVALIDATE : 0) | (c & 4 ? MS_SYNC : 0))); }
SYS(brk) { UNUSED; return 0; }  // Android's allocator uses mmap
