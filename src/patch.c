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

static size_t scan(uint32_t *code, uint32_t *end) {
    size_t need = 0;
    for (uint32_t *p = code; p < end; p++) {
        if ((*p & 0xffe0001f) == SVC && odd_svc(p, code, end)) *p = SVC;
        need += (size_t)stub_size(*p);
        if ((*p & 0xfffff000) == 0xd5380000) *p = 0xd2800000 | (*p & 31);
    }
    return need;
}

void patch_known(uint64_t start, size_t len, uint64_t pool, size_t pool_len) {
    struct region *r = keep_new(sizeof *r);
    r->start = start;
    r->end = start + len;
    r->pool = pool_len ? pool : 0;
    r->pool_len = pool_len;
    patch_lock();
    r->next = regions;
    regions = r;
    patch_unlock();
}

int patch_code(uint64_t start, size_t len, uint64_t pool_at, size_t room) {
    uint32_t *code = (uint32_t *)start, *end = code + len / 4;
    size_t need = scan(code, end);
    size_t pool_len = need ? PAGE_UP((need + 3) * 4) : 0;
    uint32_t *pool = NULL;
    if (need) {
        if (pool_len > room) pool_at = 0;
        pool = pool_at ? mmap((void *)pool_at, pool_len, PROT_READ | PROT_WRITE, MAP_FIXED | MAP_PRIVATE | MAP_ANON, -1, 0) : map_near(start, start + len, pool_len);
        if (!pool || pool == MAP_FAILED) return -ENOMEM;
        uint32_t *s = pool;
        *s++ = 0xd53bd070;                              // island: mrs x16, tpidrro_el0
        *s++ = 0xf9400000 | KEY_ENTRY << 10 | 16 << 5 | 16;
        *s++ = 0xd61f0200;                              // br x16
        for (uint32_t *p = code; p < end; p++)
            if (stub_size(*p)) s = write_stub(s, p, pool);
        if (mprotect(pool, pool_len, PROT_READ | PROT_EXEC)) die("can't make stubs executable: %s", strerror(errno));
        sys_icache_invalidate(pool, pool_len);
    }
    sys_icache_invalidate(code, len);
    patch_known(start, len, (uint64_t)pool, pool_len);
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
        bool used = r->start != start || r->end != start + len;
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
            if (r->pool) munmap((void *)r->pool, r->pool_len);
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
