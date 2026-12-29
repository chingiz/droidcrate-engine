// Rewritten code, kept in files, so that all processes share one copy of it.
//
// The first process that maps a library's code rewrites it (patch.c) and stores the result with its helper
// code. The others map that file. Branches between the two are relative, so the helper code must be at the
// same distance in every process: memory that is reserved for a library has room for it in front (sys_mem.c).
// Libraries inside of an APK start at any 4 KB, where macOS can't map them. Their large constant parts are kept here, too.
// The files are in ~/Library/Caches/droidcrate-engine. Each names its source and is only used for exactly that.
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/param.h>
#include <sys/stat.h>
#include <unistd.h>
#include "world.h"

static bool describe(struct code *k, const struct stat *s) {
    struct stat e;
    static uint64_t engine;
    if (!engine && !stat(opt.engine, &e)) engine = (uint64_t)e.st_mtimespec.tv_sec * 1000000000 + (uint64_t)e.st_mtimespec.tv_nsec;
    k->engine = engine;
    k->dev = (uint64_t)s->st_dev;
    k->ino = s->st_ino;
    k->size = (uint64_t)s->st_size;
    k->changed = (uint64_t)s->st_mtimespec.tv_sec * 1000000000 + (uint64_t)s->st_mtimespec.tv_nsec;
    return engine;
}

static void name(const struct code *k, char out[1100]) {
    uint64_t h = 14695981039346656037ull;
    for (const uint8_t *c = (const uint8_t *)k; c < (const uint8_t *)&k->pool; c++) h = (h ^ *c) * 1099511628211ull;
    snprintf(out, 1100, "%s/%016llx", world->cache, h);
}

// What identifies the code at [at, at + len), mapped from fd, with its helper code at `pool`. False: don't store it.
bool cache_key(struct code *k, int fd, uint64_t at, uint64_t len, uint64_t off, uint64_t bytes, uint64_t pool) {
    struct stat s;
    memset(k, 0, sizeof *k);
    if (!*world->cache || fstat(fd, &s) < 0 || !S_ISREG(s.st_mode) || !s.st_nlink) return false;
    k->off = off;
    k->len = len;
    k->bytes = bytes;
    k->distance = at - pool;
    return describe(k, &s);
}

// Map the stored code there. False: there is none.
bool cache_map(struct code *k, uint64_t at, uint64_t pool, size_t room, int prot) {
    char path[1100];
    struct code found;
    name(k, path);
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    bool ok = pread(fd, &found, sizeof found, 0) == sizeof found && !memcmp(&found, k, offsetof(struct code, pool)) && found.pool <= room;
    if (ok) {
        k->pool = found.pool;
        ok = mmap((void *)at, k->len, PROT_READ, MAP_FIXED | MAP_PRIVATE, fd, PAGE) != MAP_FAILED && !mprotect((void *)at, k->len, prot);
        if (ok && k->pool) ok = mmap((void *)pool, k->pool, PROT_READ, MAP_FIXED | MAP_PRIVATE, fd, (off_t)(PAGE + k->len)) != MAP_FAILED
            && !mprotect((void *)pool, k->pool, PROT_READ | PROT_EXEC);
        if (!ok) die("can't map stored code: %s", strerror(errno));
    }
    close(fd);
    return ok;
}

static bool put(int fd, const void *data, size_t n) {
    for (ssize_t w; n; data = (const char *)data + w, n -= (size_t)w) if ((w = write(fd, data, n)) <= 0) return false;
    return true;
}
void cache_store(struct code *k, int source, uint64_t at, uint64_t pool, size_t pool_len) {
    char path[1100], temp[1200];
    static const char empty[PAGE];
    if (fcntl(source, F_GETPATH, k->path) < 0) return;
    k->pool = pool_len;
    name(k, path);
    snprintf(temp, sizeof temp, "%s.%d", path, getpid());
    int fd = open(temp, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0) return;
    bool ok = put(fd, k, sizeof *k) && put(fd, empty, PAGE - sizeof *k) && put(fd, (void *)at, k->len) && put(fd, (void *)pool, pool_len);
    close(fd);
    if (!ok || rename(temp, path) < 0) unlink(temp);
}

// The Android file and offset that a stored file's code came from
bool cache_source(const char *file, struct code *k) {
    size_t n = strlen(world->cache);
    if (!n || strncmp(file, world->cache, n) || file[n] != '/') return false;
    int fd = open(file, O_RDONLY | O_CLOEXEC);
    bool ok = fd >= 0 && pread(fd, k, sizeof *k, 0) == sizeof *k;
    if (fd >= 0) close(fd);
    return ok;
}

// When Android starts: remove what belongs to files that are gone or have changed, or to another version of the engine.
void cache_clean(void) {
    DIR *d = opendir(world->cache);
    char file[1400];
    for (struct dirent *e; d && (e = readdir(d));) {
        if (*e->d_name == '.') continue;
        snprintf(file, sizeof file, "%s/%s", world->cache, e->d_name);
        struct code k, now;
        struct stat s;
        bool keep = cache_source(file, &k);
        if (keep) { now = k; keep = !stat(k.path, &s) && describe(&now, &s) && !memcmp(&now, &k, sizeof k); }
        if (!keep) unlink(file);
    }
    if (d) closedir(d);
}
