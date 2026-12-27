// Who a process is. Android gives every service and app a user of its own; for macOS they all belong to
// the person running the engine, so this is only what Android believes. It starts out as root.
#include <stdlib.h>
#include <string.h>
#include "world.h"

#define KEEP 0xffffffffu
static bool root(void) { return !me->uid[1]; }
enum { SETGID = 6, SETUID = 7 };  // what a process may still do after giving up being root (capabilities)
static bool may(const uint32_t *id) { return root() || me->caps >> (id == me->uid ? SETUID : SETGID) & 1; }
static bool one_of(const uint32_t *id, uint32_t v) { return v == KEEP || v == id[0] || v == id[1] || v == id[2]; }

static long set_all(uint32_t *id, uint32_t r, uint32_t e, uint32_t s) {
    if (!may(id) && !(one_of(id, r) && one_of(id, e) && one_of(id, s))) return -1;
    bool was_root = !me->uid[0] || !me->uid[1] || !me->uid[2];
    if (r != KEEP) id[0] = r;
    if (e != KEEP) id[1] = id[3] = e;
    if (s != KEEP) id[2] = s;
    if (was_root && id == me->uid && id[0] && id[1] && id[2]) me->caps = 0;
    return 0;
}
static long set_one(uint32_t *id, uint32_t v) { return may(id) ? set_all(id, v, v, v) : one_of(id, v) ? set_all(id, KEEP, v, KEEP) : -1; }
static long set_two(uint32_t *id, uint32_t r, uint32_t e) { return set_all(id, r, e, r != KEEP || (e != KEEP && e != id[0]) ? (e != KEEP ? e : id[1]) : KEEP); }
static long set_file(uint32_t *id, uint32_t v) { uint32_t old = id[3]; if (v != KEEP && (may(id) || one_of(id, v))) id[3] = v; return old; }

SYS(getuid) { UNUSED; return me->uid[0]; }
SYS(geteuid) { UNUSED; return me->uid[1]; }
SYS(getgid) { UNUSED; return me->gid[0]; }
SYS(getegid) { UNUSED; return me->gid[1]; }
SYS(setuid) { UNUSED; return set_one(me->uid, (uint32_t)a); }
SYS(setgid) { UNUSED; return set_one(me->gid, (uint32_t)a); }
SYS(setreuid) { UNUSED; return set_two(me->uid, (uint32_t)a, (uint32_t)b); }
SYS(setregid) { UNUSED; return set_two(me->gid, (uint32_t)a, (uint32_t)b); }
SYS(setresuid) { UNUSED; return set_all(me->uid, (uint32_t)a, (uint32_t)b, (uint32_t)c); }
SYS(setresgid) { UNUSED; return set_all(me->gid, (uint32_t)a, (uint32_t)b, (uint32_t)c); }
SYS(setfsuid) { UNUSED; return set_file(me->uid, (uint32_t)a); }
SYS(setfsgid) { UNUSED; return set_file(me->gid, (uint32_t)a); }
SYS(getresuid) { UNUSED; *(uint32_t *)a = me->uid[0]; *(uint32_t *)b = me->uid[1]; *(uint32_t *)c = me->uid[2]; return 0; }
SYS(getresgid) { UNUSED; *(uint32_t *)a = me->gid[0]; *(uint32_t *)b = me->gid[1]; *(uint32_t *)c = me->gid[2]; return 0; }
SYS(getgroups) {
    UNUSED;
    if (a && a < me->ngroups) return -22;
    if (a) memcpy((void *)b, me->groups, me->ngroups * 4);
    return me->ngroups;
}
static int by_number(const void *a, const void *b) { uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b; return (x > y) - (x < y); }
SYS(setgroups) {
    UNUSED;
    if (!may(me->gid)) return -1;
    if (a > MAX_GROUPS) return -22;
    memcpy(me->groups, (void *)b, a * 4);
    qsort(me->groups, a, 4, by_number);
    me->ngroups = (uint32_t)a;
    return 0;
}
SYS(umask) { UNUSED; uint32_t old = me->umask; me->umask = (uint32_t)a & 0777; return old; }

// Capabilities: root has them all, unless it gave them away.
struct cap_header { uint32_t version; int pid; };
struct cap_data { uint32_t effective, permitted, inheritable; };
SYS(capget) {
    UNUSED;
    struct cap_header *h = (void *)a;
    struct cap_data *o = (void *)b;
    int n = h->version == 0x19980330 ? 1 : 2;  // the first kind only has 32 of them
    if (n == 2 && h->version != 0x20080522 && h->version != 0x20071026) { h->version = 0x20080522; return o ? -22 : 0; }
    struct proc *p = h->pid ? proc_find(pid_out(h->pid)) : me;
    if (!p) return -3;
    if (!o) return 0;
    for (int i = 0; i < n; i++) o[i] = (struct cap_data){(uint32_t)(p->caps >> 32 * i), (uint32_t)(p->caps >> 32 * i), 0};
    return 0;
}
SYS(capset) {
    UNUSED;
    struct cap_header *h = (void *)a;
    struct cap_data *n = (void *)b;
    bool first = h->version == 0x19980330;
    if (!first && h->version != 0x20080522 && h->version != 0x20071026) return -22;
    me->caps = (n[0].permitted | (first ? me->caps >> 32 : n[1].permitted) << 32) & ~0ull >> 23;
    return 0;
}
bool in_group(uint32_t gid) {
    if (gid == me->gid[3]) return true;
    for (uint32_t i = 0; i < me->ngroups; i++) if (me->groups[i] == gid) return true;
    return false;
}
