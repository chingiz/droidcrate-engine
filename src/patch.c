// Rewrites Android's machine code as it is mapped.
//
//   svc #0               -> branch to a stub that calls dce_entry
//   svc #anything else   -> the same, if it is code beyond doubt; Linux ignores the number
//   mrs xN, tpidr_el0    -> branch to a stub that loads the value from a pthread key
//   msr tpidr_el0, xN    -> branch to a stub that stores it there
//   mrs xN, ctr_el0      -> branch to a stub with a constant (macOS doesn't let programs read it)
//   mrs xN, <CPU id>     -> mov xN, #0 (same reason)
//
// macOS overwrites TPIDR_EL0 at every context switch (tests/cpu.c), hence the second and third.
// Stubs live within branch range of the code, one block per mapping.
//
// Libraries for 4 KB pages can have the end of their code and the start of their data in one Mac page, which can't be
// written and run at once. That code gets a copy among the stubs, and all branches to it lead there ("the tail").
#include <errno.h>
#include <libkern/OSCacheControl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include "engine.h"

#define SVC 0xd4000001u

struct region { uint64_t start, end, pool; size_t pool_len; bool stale; struct region *next; };
static struct region *regions;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;

void patch_lock(void) { pthread_mutex_lock(&lock); }
void patch_unlock(void) { pthread_mutex_unlock(&lock); }
void patch_after_fork(void) { pthread_mutex_init(&lock, NULL); }

// Could this word be an instruction? About a third of all random words can't.
static bool instruction(uint32_t w) {
    switch (w >> 25 & 15) {
    case 0: case 1: case 2: case 3: return false;
    case 10: case 11:            // branches and system instructions
        return (w & 0x7c000000) == 0x14000000 || (w & 0x7c000000) == 0x34000000 || (w & 0xff000010) == 0x54000000 || (w & 0xff9ffc1f) == 0xd61f0000
            || (w & 0xffe0001f) == 0xd4200000 || (w & 0xffe0001f) == SVC || (w & 0xffc00000) == 0xd5000000;
    }
    return true;
}
static bool sets_x8(uint32_t w) {
    uint32_t kind = w >> 25 & 15;
    return (w & 31) == 8 && (kind == 8 || kind == 9 || kind == 5 || kind == 13 || ((kind == 4 || kind == 12) && w & 1u << 22));
}
// Is this `svc` with a number? Constants between the code can look like one (1 in 65,536 does by chance), so it must
// have an instruction after it, and before it, not far away, one that sets the system call's number.
static bool odd_svc(const uint32_t *p, const uint32_t *start, const uint32_t *end) {
    if ((*p & 0xffe0001f) != SVC || *p == SVC || p + 1 >= end || !instruction(p[1])) return false;
    for (const uint32_t *q = p - 1; q >= start && p - q <= 8 && instruction(*q); q--) if (sets_x8(*q)) return true;
    return false;
}

// Instructions the stub for this word needs; 0: leave the word alone
static int stub_size(uint32_t w) {
    if (w == SVC) return 4;
    switch (w & ~0x1fu) {
    case 0xd53bd040: return 3;   // mrs xN, tpidr_el0
    case 0xd51bd040: return 6;   // msr tpidr_el0, xN
    case 0xd53b0020: return 3;   // mrs xN, ctr_el0
    }
    return 0;
}

static uint32_t branch(uint32_t op, const uint32_t *from, const uint32_t *to) {
    long d = to - from;
    if (d >= (1l << 25) || d < -(1l << 25)) die("stub out of branch range");
    return op | ((uint32_t)d & 0x3ffffff);
}
#define B 0x14000000u
#define BL 0x94000000u

static uint32_t *write_stub(uint32_t *s, uint32_t *site, const uint32_t *island) {
    uint32_t w = *site, n = w & 31;
    uint32_t *at = s;
    if (w == SVC) {
        *s++ = 0xa9bf7bf0;                              // stp x16, x30, [sp, #-16]!
        *s = branch(BL, s, island); s++;
        *s++ = 0xa8c17bf0;                              // ldp x16, x30, [sp], #16
    } else if ((w & ~0x1fu) == 0xd53bd040) {
        *s++ = 0xd53bd060 | n;                          // mrs xN, tpidrro_el0
        *s++ = 0xf9400000 | KEY_TP << 10 | n << 5 | n;  // ldr xN, [xN, #KEY_TP * 8]
    } else if ((w & ~0x1fu) == 0xd51bd040) {
        *s++ = 0xa9bf47f0;                              // stp x16, x17, [sp, #-16]!
        *s++ = 0xaa0003f0 | n << 16;                    // mov x16, xN
        *s++ = 0xd53bd071;                              // mrs x17, tpidrro_el0
        *s++ = 0xf9000000 | KEY_TP << 10 | 17 << 5 | 16;
        *s++ = 0xa8c147f0;                              // ldp x16, x17, [sp], #16
    } else {                                            // 64-byte cache lines
        *s++ = 0xd2800000 | 0x8004 << 5 | n;            // movz xN, #0x8004
        *s++ = 0xf2a00000 | 0x8444 << 5 | n;            // movk xN, #0x8444, lsl #16
    }
    *s = branch(B, s, site + 1); s++;
    *site = branch(B, site, at);
    return s;
}

// ---- the tail ----
static struct { _Atomic uint64_t from, to, copy; _Atomic int calls, most; } moves[1024];
static _Atomic int moves_n;

// Where the copy of this code is, or 0; and the other way round, or `pc` itself
uint64_t patch_moved(uint64_t pc) {
    for (int i = moves_n; i-- > 0;) if (pc >= moves[i].from && pc < moves[i].to) return moves[i].copy + (pc - moves[i].from);
    return 0;
}
// Someone came through a pointer to code that has a copy, and was sent there. Is that so frequent that its page had better
// run itself? Each time that it had to become writable again since then, it takes twice as many.
bool patch_often(uint64_t pc) {
    for (int i = moves_n; i-- > 0;) {
        if (pc < moves[i].from || pc >= moves[i].to) continue;
        if (++moves[i].calls < moves[i].most) return false;
        moves[i].calls = 0;
        if (moves[i].most < 1 << 16) moves[i].most *= 2;
        return true;
    }
    return false;
}
uint64_t patch_original(uint64_t pc) {
    for (int i = moves_n; i-- > 0;) {
        uint64_t from = moves[i].from, to = moves[i].to, copy = moves[i].copy;
        if (to && pc >= copy && pc < copy + (to - from)) return from + (pc - copy);
    }
    return pc;
}
static bool move_note(uint64_t from, uint64_t to, uint64_t copy) {
    int i = 0;
    while (i < moves_n && moves[i].to) i++;
    if (i == sizeof moves / sizeof *moves) return false;
    moves[i].from = from;
    moves[i].copy = copy;
    moves[i].calls = 0;
    moves[i].most = 4;
    moves[i].to = to;
    if (i == moves_n) moves_n++;
    return true;
}
static void moves_drop(uint64_t pool, size_t pool_len) {
    for (int i = 0; i < moves_n; i++) if (moves[i].copy >= pool && moves[i].copy < pool + pool_len) moves[i].to = 0;
}
static bool moves_in(uint64_t pool, size_t pool_len) {
    for (int i = 0; i < moves_n; i++) if (moves[i].to && moves[i].copy >= pool && moves[i].copy < pool + pool_len) return true;
    return false;
}

// How far a branch goes, in instructions; false: it's none, or one through a register
static bool distance(uint32_t w, int *bits, int *low, int64_t *far) {
    *bits = (w & 0xff000010) == 0x54000000 || (w & 0x7e000000) == 0x34000000 ? 19 : (w & 0x7e000000) == 0x36000000 ? 14 : (w & 0x7c000000) == 0x14000000 ? 26 : 0;
    *low = *bits == 26 ? 0 : 5;
    if (*bits) *far = (int32_t)(w << (32 - *bits - *low)) >> (32 - *bits);
    return *bits;
}
static uint32_t *put_address(uint32_t *s, uint32_t reg, uint64_t to) {  // adrp and add
    uint32_t pages = (uint32_t)((int64_t)(to >> 12) - (int64_t)((uint64_t)s >> 12));
    *s++ = 0x90000000 | (pages & 3) << 29 | (pages >> 2 & 0x7ffff) << 5 | reg;
    *s++ = 0x91000000 | (uint32_t)(to & 0xfff) << 10 | reg << 5 | reg;
    return s;
}
// The most instructions that move_one needs for it, besides its place
static int move_size(uint32_t w) {
    int bits, low;
    int64_t far;
    if (stub_size(w)) return stub_size(w);
    if (distance(w, &bits, &low, &far)) return bits != 26 ? 1 : w >> 31 ? 3 : 0;
    if ((w & 0xfffffc1f) == 0xd63f0000) return 4;
    if ((w & 0x9f000000) == 0x10000000) return 3;
    return (w & 0x3b000000) != 0x18000000 || w >> 30 == 3 ? 0 : w >> 26 & 1 ? 6 : 4;
}
// The copy of the instruction `w` from `from`, at `to`, with what it needs at `s`. Returns the end of that.
static uint32_t *move_one(uint32_t w, uint64_t from, uint32_t *to, uint32_t *s, uint64_t tail, uint64_t tail_end, uint32_t *copy, const uint32_t *island) {
    uint32_t *at = s, n = w & 31;
    int bits, low;
    int64_t far;
    *to = w;
    if (stub_size(w)) return write_stub(s, to, island);
    if (distance(w, &bits, &low, &far)) {
        uint64_t goal = from + (uint64_t)far * 4;
        bool inside = goal >= tail && goal < tail_end, call = bits == 26 && w >> 31;
        if (inside && !call) return s;
        uint32_t *go = inside ? copy + (goal - tail) / 4 : (uint32_t *)goal;
        if (bits == 26 && !call) { *to = branch(B, to, go); return s; }
        if (call) s = put_address(s, 30, from + 4);  // whoever looks at the callers has to find the library
        *s = branch(B, s, go); s++;
        if (call) *to = branch(B, to, at);
        else *to = (w & ~(((1u << bits) - 1) << low)) | ((uint32_t)(at - to) & ((1u << bits) - 1)) << low;
        return s;
    }
    if ((w & 0xfffffc1f) == 0xd63f0000) {  // blr
        uint32_t reg = w >> 5 & 31;
        if (reg == 30) { *s++ = 0xaa1e03f0; reg = 16; }
        s = put_address(s, 30, from + 4);
        *s++ = 0xd61f0000 | reg << 5;
        *to = branch(B, to, at);
        return s;
    }
    int64_t value = (int64_t)(int32_t)((w >> 5 & 0x7ffff) << 13) >> 11 | (w >> 29 & 3);  // of adr and adrp
    if ((w & 0x9f000000) == 0x90000000) {
        uint32_t pages = (uint32_t)((int64_t)(from >> 12) + value - (int64_t)((uint64_t)to >> 12));
        *to = 0x90000000 | (pages & 3) << 29 | (pages >> 2 & 0x7ffff) << 5 | n;
        return s;
    }
    bool adr = (w & 0x9f000000) == 0x10000000, vector = w >> 26 & 1;
    if (!adr && (w & 0x3b000000) != 0x18000000) return s;
    uint32_t kind = w >> 30;  // ldr from an address near the code
    uint64_t goal = adr ? from + (uint64_t)value : from + (uint64_t)((int64_t)((int32_t)(w << 8) >> 13) * 4);
    if (!adr && (kind == 3 || (!vector && n == 31))) { *to = 0xd503201f; return s; }  // prfm: nop
    if (vector && !adr) {
        *s++ = 0xa9bf47f0;  // stp x16, x17, [sp, #-16]!
        s = put_address(s, 16, goal);
        *s++ = (kind == 0 ? 0xbd400000 : kind == 1 ? 0xfd400000 : 0x3dc00000) | 16 << 5 | n;
        *s++ = 0xa8c147f0;  // ldp x16, x17, [sp], #16
    } else {
        s = put_address(s, n, goal);
        if (!adr) *s++ = (kind == 0 ? 0xb9400000 : kind == 1 ? 0xf9400000 : 0xb9800000) | n << 5 | n;
    }
    *s = branch(B, s, to + 1); s++;
    *to = branch(B, to, at);
    return s;
}
static bool is_conditional(uint32_t w) { int bits, low; int64_t far; return distance(w, &bits, &low, &far) && bits != 26; }
#define TAIL_AT 4                 // in the pool, after the island

static size_t scan(uint32_t *code, uint32_t *end) {
    size_t need = 0;
    for (uint32_t *p = code; p < end; p++) {
        if ((*p & 0xffe0001f) == SVC && odd_svc(p, code, end)) *p = SVC;
        need += (size_t)stub_size(*p);
        if ((*p & 0xfffff000) == 0xd5380000) *p = 0xd2800000 | (*p & 31);
    }
    return need;
}

void patch_known(uint64_t start, size_t len, uint64_t pool, size_t pool_len, uint64_t tail, uint64_t tail_end) {
    struct region *r = keep_new(sizeof *r);
    r->start = start;
    r->end = start + len;
    r->pool = pool_len ? pool : 0;
    r->pool_len = pool_len;
    patch_lock();
    r->next = regions;
    regions = r;
    if (tail && pool_len) move_note(tail, tail_end, pool + TAIL_AT * 4);
    patch_unlock();
}

// Only the code's owner can say where its tail is; 0: it has none.
int patch_code(uint64_t start, size_t len, uint64_t pool_at, size_t room, uint64_t tail, uint64_t tail_end) {
    uint32_t *code = (uint32_t *)start, *end = code + len / 4;
    size_t need = scan(code, end), moved = tail ? (tail_end - tail) / 4 : 0;
    const uint32_t *old = (uint32_t *)tail;
    for (size_t i = 0; i < moved; i++) need += 1 + (size_t)move_size(old[i]);
    size_t pool_len = need ? PAGE_UP((need + TAIL_AT) * 4) : 0;
    uint32_t *pool = NULL;
    if (need) {
        if (pool_len > room) pool_at = 0;
        pool = pool_at ? mmap((void *)pool_at, pool_len, PROT_READ | PROT_WRITE, MAP_FIXED | MAP_PRIVATE | MAP_ANON, -1, 0) : map_near(start, start + len, pool_len);
        if (!pool || pool == MAP_FAILED) return -ENOMEM;
        uint32_t *s = pool;
        *s++ = 0xd53bd070;                              // island: mrs x16, tpidrro_el0
        *s++ = 0xf9400000 | KEY_ENTRY << 10 | 16 << 5 | 16;
        *s++ = 0xd61f0200;                              // br x16
        *s++ = 0;
        if (moved) {
            uint32_t *copy = s;
            s += moved;
            for (int far = 0; far < 2; far++)           // branches that don't reach far have to find their detour close by
                for (size_t i = 0; i < moved; i++)
                    if (is_conditional(old[i]) != far) s = move_one(old[i], (uint64_t)(old + i), copy + i, s, tail, tail_end, copy, pool);
            for (uint32_t *p = code; p < old; p++) {    // calls into it
                long to = (int32_t)(*p << 6) >> 6;
                if ((*p & 0x7c000000) != 0x14000000 || p + to < old || p + to >= old + moved || (p > code && !instruction(p[-1])) || !instruction(p[1])) continue;
                uint32_t *go = copy + (p + to - old);
                if (labs(go - p) < 1l << 25) *p = branch(*p & 0xfc000000, p, go);
            }
        }
        for (uint32_t *p = code; p < end; p++)
            if (stub_size(*p)) s = write_stub(s, p, pool);
        if (mprotect(pool, pool_len, PROT_READ | PROT_EXEC)) die("can't make stubs executable: %s", strerror(errno));
        sys_icache_invalidate(pool, pool_len);
    }
    sys_icache_invalidate(code, len);
    patch_known(start, len, (uint64_t)pool, pool_len, tail, tail_end);
    return !need ? 0 : pool_at ? (int)pool_len : 1;
}

// Is there something to rewrite?
bool patch_needed(uint64_t start, size_t len) {
    const uint32_t *code = (uint32_t *)start, *end = code + len / 4;
    for (const uint32_t *p = code; p < end; p++)
        if (stub_size(*p) || (*p & 0xfffff000) == 0xd5380000 || ((*p & 0xffe0001f) == SVC && odd_svc(p, code, end))) return true;
    return false;
}

// Code that is about to be rewritten again: drop the helper code of earlier times that nothing branches to anymore.
void patch_drop_unused(uint64_t start, size_t len) {
    patch_lock();
    for (struct region **at = &regions; *at;) {
        struct region *r = *at;
        bool used = r->start != start || r->end != start + len || (r->pool && moves_in(r->pool, r->pool_len));
        for (uint32_t *p = (uint32_t *)start; !used && r->pool && p < (uint32_t *)(start + len); p++) {
            uint64_t to = (uint64_t)(p + ((int32_t)(*p << 6) >> 6));
            used = *p >> 26 == 5 && to >= r->pool && to < r->pool + r->pool_len;
        }
        if (used) { at = &r->next; continue; }
        if (r->pool) munmap((void *)r->pool, r->pool_len);
        *at = r->next;
        keep_free(r);
    }
    patch_unlock();
}

bool patched_already(uint64_t start, size_t len) {
    patch_lock();
    bool found = false;
    for (struct region *r = regions; r && !found; r = r->next) found = !r->stale && r->start <= start && start + len <= r->end;
    patch_unlock();
    return found;
}

void patch_forget(uint64_t start, size_t len, bool gone) {
    patch_lock();
    for (struct region **p = &regions; *p;) {
        struct region *r = *p;
        if (gone && start <= r->start && r->end <= start + len) {
            if (r->pool) { moves_drop(r->pool, r->pool_len); munmap((void *)r->pool, r->pool_len); }
            *p = r->next;
            keep_free(r);
        } else {
            if (start < r->end && r->start < start + len) r->stale = true;  // part of it is about to change
            p = &r->next;
        }
    }
    patch_unlock();
}

// dce_entry's x30 points at a stub's `ldp`; the branch after it leads back to Android's code.
uint32_t *stub_return_address(uint64_t stub) {
    uint32_t *b = (uint32_t *)stub + 1;
    return b + ((int32_t)(*b << 6) >> 6);
}
