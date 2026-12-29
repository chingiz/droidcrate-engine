// bpf(): the maps are real, the programs are not. Android loads small programs into the kernel that count and
// filter network traffic. There is no such kernel here, so they are accepted and never run. The maps they
// share with Android's services work: a map is a file that everyone who has it open maps.
#include <errno.h>
#include <fcntl.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include "world.h"

#define MAGIC 0x64636266
struct head { uint32_t magic, map, type, key, value, max, flags, id, slots, used; char name[16]; _Atomic uint32_t lock; uint32_t each; };  // map: 1, program: 0
#define FIRST 128  // where the entries start

enum { HASH = 1, ARRAY, PROG_ARRAY, PERF_ARRAY, PERCPU_HASH, PERCPU_ARRAY, LRU_PERCPU_HASH = 10, LPM_TRIE, ARRAY_OF_MAPS, HASH_OF_MAPS, RINGBUF = 27 };
static bool is_array(uint32_t type) { return type == ARRAY || type == PROG_ARRAY || type == PERF_ARRAY || type == PERCPU_ARRAY || type == ARRAY_OF_MAPS || type == 14 || type == 16 || type == 17; }
static size_t slot_size(const struct head *h) { return (4 + h->key + h->value + 7) & ~7ul; }

static long new_object(const struct head *h, size_t size, uint64_t flags) {
    char path[1200];
    snprintf(path, sizeof path, "%s/bpf", opt.run);
    mkdir(path, 0700);
    snprintf(path, sizeof path, "%s/bpf/%u", opt.run, h->id);
    int fd = open(path, O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 01600);  // the mark lets epoll wait for it, in vain
    if (fd < 0) return err(-1);
    fchmod(fd, 01600);
    pwrite(fd, h, sizeof *h, 0);
    ftruncate(fd, (off_t)size);
    return fd;
}

struct map { struct head *h; size_t size; };
static long map_open(int fd, struct map *m) {
    struct stat s;
    struct head h;
    if (fstat(fd, &s) < 0) return -9;
    if (!S_ISREG(s.st_mode) || pread(fd, &h, sizeof h, 0) != sizeof h || h.magic != MAGIC || !h.map) return -22;
    m->size = (size_t)s.st_size;
    m->h = mmap((void *)place, m->size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (m->h == MAP_FAILED) return err(-1);
    shared_lock(&m->h->lock);
    return 0;
}
static void map_close(struct map *m) { atomic_store(&m->h->lock, 0); munmap(m->h, m->size); }

static char *slot(struct head *h, uint32_t i) { return (char *)h + FIRST + slot_size(h) * i; }
static char *find(struct head *h, const void *key, char **spare) {
    uint64_t x = 14695981039346656037ull;
    for (uint32_t i = 0; i < h->key; i++) x = (x ^ ((const uint8_t *)key)[i]) * 1099511628211ull;
    if (spare) *spare = NULL;
    for (uint32_t i = 0; i < h->slots; i++) {
        char *s = slot(h, (uint32_t)((x + i) % h->slots));
        uint32_t state = *(uint32_t *)s;  // 0: never used, 1: used, 2: deleted
        if (state == 1 && !memcmp(s + 4, key, h->key)) return s;
        if (state != 1 && spare && !*spare) *spare = s;
        if (!state) break;
    }
    return NULL;
}

struct elem { uint32_t fd, pad; uint64_t key, value, flags; };
static long element(int cmd, struct elem *e) {
    struct map m;
    long r = map_open((int)e->fd, &m);
    if (r) return r;
    struct head *h = m.h;
    const void *key = (const void *)e->key;
    void *value = (void *)e->value;
    if (is_array(h->type)) {
        uint32_t i = key ? *(const uint32_t *)key : ~0u;
        char *at = (char *)h + FIRST + (size_t)h->value * i;
        if (cmd == 4) {
            if (i == ~0u || i >= h->max) *(uint32_t *)value = 0;
            else if (i + 1 >= h->max) r = -2;
            else *(uint32_t *)value = i + 1;
        } else if (i >= h->max) r = cmd == 2 ? -7 : -2;
        else if (cmd == 1) memcpy(value, at, h->value);
        else if (cmd == 2) { if (e->flags == 1) r = -17; else if (h->type != PROG_ARRAY) memcpy(at, value, h->value); }
        else if (cmd == 3) r = h->type == PROG_ARRAY ? 0 : -22;
    } else if (h->type == RINGBUF) {
        r = -95;
    } else if (cmd == 4) {
        uint32_t i = 0;
        char *s = key ? find(h, key, NULL) : NULL;
        if (s) i = (uint32_t)((size_t)(s - slot(h, 0)) / slot_size(h)) + 1;
        while (i < h->slots && *(uint32_t *)slot(h, i) != 1) i++;
        if (i < h->slots) memcpy(value, slot(h, i) + 4, h->key);
        else r = -2;
    } else {
        char *spare, *s = find(h, key, &spare);
        if (cmd == 1 || cmd == 21) {
            if (!s) r = -2;
            else memcpy(value, s + 4 + h->key, h->value);
        } else if (cmd == 2) {
            if (s && e->flags == 1) r = -17;
            else if (!s && e->flags == 2) r = -2;
            else if (!s && (h->used >= h->max || !spare)) r = -7;
            else {
                if (!s) { s = spare; h->used++; memcpy(s + 4, key, h->key); *(uint32_t *)s = 1; }
                memcpy(s + 4 + h->key, value, h->value);
            }
        }
        if (cmd == 3 || (cmd == 21 && s)) {
            if (!s) r = -2;
            else { *(uint32_t *)s = 2; h->used--; }
        }
    }
    map_close(&m);
    return r;
}

static long map_new(const uint32_t *a) {  // type, key size, value size, max entries, flags, inner map, numa node, name[16]
    struct head h = {MAGIC, 1, a[0], a[1], a[2], a[3], a[4], 1 + atomic_fetch_add(&world->next_file, 1), 0, 0, "", 0};
    memcpy(h.name, a + 7, 15);
    h.each = h.value;  // for one processor, if there is a value for every one
    if (h.type == 14 || h.type == 25) h.flags |= 0x80;  // the kernel adds "read-only for programs" to these
    if (!h.max && h.type != 24) return -22;
    if (h.type == RINGBUF) return new_object(&h, 2 * 16384 + 2 * (size_t)h.max, 0);  // read as empty, forever
    if (h.type == PERCPU_HASH || h.type == PERCPU_ARRAY || h.type == LRU_PERCPU_HASH) h.value = ((h.value + 7) & ~7u) * (uint32_t)sysconf(_SC_NPROCESSORS_ONLN);
    if (is_array(h.type)) return new_object(&h, FIRST + (size_t)h.value * h.max, 0);
    h.slots = h.max + h.max / 2 + 8;
    return new_object(&h, FIRST + slot_size(&h) * h.slots, 0);
}

SYS(bpf) {
    UNUSED;
    uint32_t *w = (void *)b;
    struct head h;
    char host[1024];
    switch (a) {
    case 0: return map_new(w);
    case 1: case 2: case 3: case 4: case 21: return element((int)a, (struct elem *)b);
    case 5: {  // load a program
        h = (struct head){MAGIC, 0, w[0], 0, 0, w[1], 0, 1 + atomic_fetch_add(&world->next_file, 1), 0, 0, "", 0};
        return new_object(&h, sizeof h, 0);
    }
    case 6: {  // give it a name in /sys/fs/bpf
        struct { uint64_t path; uint32_t fd, flags; } *p = (void *)b;
        char from[1024];
        int r = path_host(-100, (const char *)p->path, P_NOFOLLOW, host);
        if (r < 0) return r;
        if (fcntl((int)p->fd, F_GETPATH, from) < 0) return err(-1);
        return err(link(from, host));
    }
    case 7: {
        struct { uint64_t path; uint32_t fd, flags; } *p = (void *)b;
        struct place at;
        struct stat s;
        int r = path_find(-100, (const char *)p->path, 0, &at);
        if (r < 0) return r;
        bool read_only = p->flags & 8, write_only = p->flags & 16;
        int fd = open(at.host, O_RDWR | O_CLOEXEC);
        if (fd < 0) return err(-1);
        if (fstat(fd, &s) < 0 || pread(fd, &h, sizeof h, 0) != sizeof h || h.magic != MAGIC) { close(fd); return -22; }
        return err(may_open(fd, "", read_only ? O_RDONLY : write_only ? O_WRONLY : O_RDWR));
    }
    case 15: {
        struct { uint32_t fd, len; uint64_t info; } *p = (void *)b;
        uint32_t info[80] = {0};
        if (pread((int)p->fd, &h, sizeof h, 0) != sizeof h || h.magic != MAGIC) return -22;
        info[0] = h.type;
        info[1] = h.id;
        if (h.map) { info[2] = h.key; info[3] = h.each; info[4] = h.max; info[5] = h.flags; memcpy(info + 6, h.name, 16); }
        else { memcpy(info + 2, &h.id, 4); info[4] = info[5] = h.max * 8; }  // its size, translated for the processor and not
        memcpy((void *)p->info, info, p->len < sizeof info ? p->len : sizeof info);
        if (p->len > sizeof info) p->len = sizeof info;
        return 0;
    }
    case 8: case 9:  // attach, detach: cgroup, program, kind
        if (w[2] >= 64) return -22;
        if (a == 8 && (pread((int)w[1], &h, sizeof h, 0) != sizeof h || h.magic != MAGIC || h.map)) return -9;
        world->programs[w[2]] = a == 8 ? h.id : 0;
        return 0;
    case 22: return 0;                                    // freeze
    case 10: return 0;
    case 11: case 12: case 13: case 14: return -2;        // go through all of them
    case 16: {                                            // what is attached
        uint32_t id = w[1] < 64 ? world->programs[w[1]] : 0, *out = *(uint32_t **)(w + 4);
        if (id && out && w[6]) *out = id;
        w[6] = id != 0;
        return 0;
    }
    case 17: case 18: case 28: return err(open("/dev/null", O_RDWR | O_CLOEXEC));
    }
    return -22;
}
