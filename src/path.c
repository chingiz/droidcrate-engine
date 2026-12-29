// Android paths -> macOS paths: Android's root folder, what is mounted in it, and its links.
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/param.h>
#include <sys/stat.h>
#include <unistd.h>
#include "world.h"

const char *path_cwd(void) { return me->cwd; }

// ---- what is mounted ---------------------------------------------------------------------------

static uint64_t hash_of(const char *s) {
    uint64_t h = 14695981039346656037ull;
    for (; *s; s++) h = (h ^ (uint8_t)*s) * 1099511628211ull;
    return h ? h : 1;
}

bool mount_visible(const struct mount *m) { return !m->ns || m->ns == me->ns + 1; }
static const struct mount *mount_at(const char *guest) {
    if (!world->mounts_n) return NULL;
    uint64_t h = hash_of(guest);
    if (!(world->maybe[h >> 6 & 63] >> (h & 63) & 1)) return NULL;
    for (int i = (int)world->mounts_n; i-- > 0;)
        if (world->hashes[i] == h && mount_visible(&world->mounts[i]) && !strcmp(world->mounts[i].at, guest)) return &world->mounts[i];
    return NULL;
}

static void locate(const char *guest, struct place *p, int depth);
// The path in p has just grown by a name. Is something mounted there?
static bool step(struct place *p, int depth) {
    const struct mount *m = mount_at(p->canon);
    if (!m) return false;
    if (m->bind) {
        char from[1024];
        strlcpy(from, m->from, sizeof from);
        if (depth < 8) locate(from, p, depth + 1);
    } else {
        strlcpy(p->host, m->from, sizeof p->host);
        p->image = m->image;
    }
    return true;
}
// Where the contents of an Android path without links are. Follows bind mounts.
static void locate(const char *guest, struct place *p, int depth) {
    size_t len = strlcpy(p->host, world->root, sizeof p->host), n = 0;
    p->image = true;
    *p->canon = 0;
    for (const char *s = guest; *s;) {
        size_t c = 1 + strcspn(s + 1, "/");
        if (n + c + 1 > sizeof p->canon || len + c + 1 > sizeof p->host) return;
        memcpy(p->canon + n, s, c);
        p->canon[n += c] = 0;
        if (step(p, depth)) {
            len = strlen(p->host);
            n = strlen(p->canon);
        } else {
            memcpy(p->host + len, s, c);
            p->host[len += c] = 0;
        }
        s += c;
    }
}

static void remember_all(void) {
    memset(world->maybe, 0, sizeof world->maybe);
    for (uint32_t i = 0; i < world->mounts_n; i++) {
        uint64_t h = world->hashes[i] = hash_of(world->mounts[i].at);
        world->maybe[h >> 6 & 63] |= 1ull << (h & 63);
    }
}
static void mount_drop(uint32_t i) {
    memmove(&world->mounts[i], &world->mounts[i + 1], (world->mounts_n - i - 1) * sizeof *world->mounts);
    world->mounts_n--;
}
static bool below(const char *path, const char *folder) {
    size_t n = strlen(folder);
    return !strncmp(path, folder, n) && path[n] == '/';
}

static bool own_view(const char *at) { return !strcmp(at, "/apex") || below(at, "/apex") || !strcmp(at, "/linkerconfig") || below(at, "/linkerconfig"); }
// init makes itself a second view, a copy of the one it has.
void mount_views_split(void) {
    world_lock();
    atomic_fetch_add(&world->changes, 1);
    int ns = (int)++world->next_ns;
    uint32_t n = world->mounts_n;
    for (uint32_t i = 0; i < n && world->mounts_n < MAX_MOUNTS; i++) if (world->mounts[i].ns && mount_visible(&world->mounts[i])) {
        struct mount *c = &world->mounts[world->mounts_n++];
        *c = world->mounts[i];
        c->ns = ns + 1;
        c->id = 20 + world->next_id++;
    }
    me->ns = ns;
    remember_all();
    atomic_fetch_add(&world->changes, 1);
    world_unlock();
}

// `m` appears at m->at, on top of whatever was there.
int mount_add(const struct mount *m) {
    world_lock();
    if (world->mounts_n >= MAX_MOUNTS) { world_unlock(); return -28; }
    atomic_fetch_add(&world->changes, 1);
    for (uint32_t i = world->mounts_n; i-- > 0;) if (mount_visible(&world->mounts[i]) && below(world->mounts[i].at, m->at)) mount_drop(i);
    struct mount *n = &world->mounts[world->mounts_n++];
    *n = *m;
    n->id = 20 + world->next_id++;
    n->ns = own_view(m->at) ? me->ns + 1 : 0;
    remember_all();
    atomic_fetch_add(&world->changes, 1);
    world_unlock();
    return 0;
}
bool mount_of_type(const char *type) {
    bool found = false;
    world_lock();
    for (uint32_t i = 0; !found && i < world->mounts_n; i++) found = !strcmp(world->mounts[i].type, type);
    world_unlock();
    return found;
}
int mount_remove(const char *at, bool with_children) {
    world_lock();
    int found = -1;
    for (uint32_t i = 0; i < world->mounts_n; i++) if (mount_visible(&world->mounts[i]) && !strcmp(world->mounts[i].at, at)) found = (int)i;
    if (found < 0) { world_unlock(); return -22; }
    for (uint32_t i = 0; !with_children && i < world->mounts_n; i++)
        if (mount_visible(&world->mounts[i]) && below(world->mounts[i].at, at)) { world_unlock(); return -16; }
    atomic_fetch_add(&world->changes, 1);
    mount_drop((uint32_t)found);
    for (uint32_t i = world->mounts_n; i-- > 0;) if (mount_visible(&world->mounts[i]) && below(world->mounts[i].at, at)) mount_drop(i);
    remember_all();
    atomic_fetch_add(&world->changes, 1);
    world_unlock();
    return 0;
}
// A copy of the mount this path is on; false: Android's root folder
bool mount_of(const char *guest, struct mount *out) {
    char s[1024];
    strlcpy(s, guest, sizeof s);
    for (;;) {
        const struct mount *m = mount_at(s);
        if (m) { *out = *m; return true; }
        char *cut = strrchr(s, '/');
        if (!cut || cut == s) return false;
        *cut = 0;
    }
}

// ---- macOS path -> Android path ----------------------------------------------------------------

int path_guest(const char *host, char out[1024]) {
    if (!strncmp(host, "/dev/ttys", 9)) return snprintf(out, 1024, "/dev/pts/%d", atoi(host + 9));
    size_t best = strlen(world->root);
    const struct mount *found = NULL;
    bool in_root = !strncmp(host, world->root, best) && (host[best] == '/' || !host[best]);
    if (!in_root) best = 0;
    for (uint32_t i = 0; i < world->mounts_n; i++) {
        const struct mount *m = &world->mounts[i];
        if (m->bind || !mount_visible(m)) continue;
        size_t n = strlen(m->from);
        if (n < best || strncmp(host, m->from, n) || (host[n] != '/' && host[n])) continue;
        best = n;
        found = m;
    }
    if (!found && !in_root) return (int)strlcpy(out, host, 1024);
    const char *rest = host + best;
    int n = snprintf(out, 1024, "%s%s", found ? found->at : "", rest);
    if (!strncmp(out, "/bootstrap-apex/", 16) && me->exe[0]) {  // early services know it as /apex
        const struct mount *m = mount_at("/apex");
        if (m && m->bind) { memcpy(out, "/apex", 5); memmove(out + 5, out + 15, strlen(out + 15) + 1); n = (int)strlen(out); }
    }
    // /apex/NAME@VERSION is also shown as /apex/NAME, and that is the name everybody uses.
    char *version = strncmp(out, "/apex/", 6) ? NULL : strchr(out + 6, '@');
    if (version && version < out + 6 + strcspn(out + 6, "/")) {
        char *end = version + strcspn(version, "/");
        memmove(version, end, strlen(end) + 1);
        n = (int)strlen(out);
    }
    // Shared storage is a view of /data/media, and apps only know files by their name there.
    if (!strncmp(out, "/data/media/", 12) && isdigit(out[12]) && (mount_at("/mnt/user/0/emulated") || mount_at("/mnt/runtime/default/emulated"))) {
        char inside[1024];
        strlcpy(inside, out + 12, sizeof inside);
        n = snprintf(out, 1024, "/storage/emulated/%s", inside);
    }
    if (!n) n = (int)strlcpy(out, "/", 1024);
    return n;
}

int path_of_fd(int fd, char out[1024]) {
    struct file *f = file_at((uint64_t)fd);
    if (f && f->kind == FILE_FOLDER) return (int)strlcpy(out, folder_path(f), 1024);
    if (f && f->kind == FILE_PATH) return (int)strlcpy(out, ((struct place *)f->data)->guest, 1024);
    char host[MAXPATHLEN];
    if (fcntl(fd, F_GETPATH, host) < 0) return -errno_to_linux(errno);
    return path_guest(host, out);
}

// ---- Android path -> macOS path ----------------------------------------------------------------

static int find_once(int dirfd, const char *path, int flags, struct place *p) {
    char rest[2048], link[1024], tmp[2048];
    if (!*path) return -2;  // ENOENT
    if (*path == '/') {
        strlcpy(rest, path, sizeof rest);
    } else if (dirfd == -100) {
        snprintf(rest, sizeof rest, "%s/%s", me->cwd, path);
    } else {
        char base[1024];
        int r = path_of_fd(dirfd, base);
        if (r < 0) return r;
        snprintf(rest, sizeof rest, "%s/%s", base, path);
    }
    char *g = p->guest, *h = p->host;
    size_t gn = 0, hn = strlcpy(h, world->root, sizeof p->host);
    *g = *p->canon = 0;
    p->image = true;
    int links = 0;
    for (char *s = rest; *s;) {
        while (*s == '/') s++;
        if (!*s) break;
        size_t n = strcspn(s, "/");
        char *end = s + n;
        if (n == 1 && *s == '.') { s = end; continue; }
        if (n == 2 && s[0] == '.' && s[1] == '.') {
            while (gn && g[--gn] != '/') {}
            g[gn] = 0;
            locate(g, p, 0);
            hn = strlen(h);
            s = end;
            continue;
        }
        if (n > 255 || gn + n + 2 > sizeof p->guest || hn + n + 2 > sizeof p->host) return -36;  // ENAMETOOLONG
        size_t g_parent = gn, h_parent = hn, c_parent = strlen(p->canon);
        if (c_parent + n + 2 > sizeof p->canon) return -36;
        p->canon[c_parent] = '/';
        memcpy(p->canon + c_parent + 1, s, n);
        p->canon[c_parent + 1 + n] = 0;
        g[gn++] = '/';
        memcpy(g + gn, s, n);
        g[gn += n] = 0;
        if (step(p, 0)) {
            hn = strlen(h);
            s = end;
            continue;
        }
        h[hn++] = '/';
        memcpy(h + hn, s, n);
        h[hn += n] = 0;
        ssize_t l = -1;
        if (*end || !(flags & P_NOFOLLOW)) {
            bool in_proc = !strncmp(g, "/proc/", 6);
            if (in_proc) l = proc_readlink(g, link);
            if (in_proc && l >= 0 && (*link != '/' && strchr(link, ':'))) l = -1;  // an open file without a name
            if (in_proc && !*end && strstr(g, "/fd/")) l = -1;                     // openat looks at the descriptor itself
            if (l < 0) l = readlink(h, link, sizeof link - 1);
        }
        if (l < 0) { s = end; continue; }
        if (++links > 40) return -40;  // ELOOP
        link[l] = 0;
        snprintf(tmp, sizeof tmp, "%s%s", link, end);
        if (*link == '/') {
            gn = 0;
            hn = strlcpy(h, world->root, sizeof p->host);
            p->image = true;
            *p->canon = 0;
        } else {
            gn = g_parent;
            hn = h_parent;
            p->canon[c_parent] = 0;
        }
        g[gn] = h[hn] = 0;
        strlcpy(rest, tmp, sizeof rest);
        s = rest;
    }
    if (!gn) strlcpy(g, "/", 2);
    if (!world->booted) p->image = false;
    return 0;
}

int path_find(int dirfd, const char *path, int flags, struct place *p) {
    for (int i = 0;; i++) {
        uint32_t before = atomic_load(&world->changes);
        int r = before & 1 ? 0 : find_once(dirfd, path, flags, p);
        if (!(before & 1) && atomic_load(&world->changes) == before) return r;
        if (i > 20) usleep(100);  // someone is mounting
    }
}

int path_host(int dirfd, const char *path, int flags, char out[1024]) {
    struct place p;
    int r = path_find(dirfd, path, flags, &p);
    if (!r) strlcpy(out, p.host, 1024);
    return r;
}

// macOS's own current folder follows along where it can, for programs that look at open files only.
long path_chdir(const char *guest, const char *host) {
    if (chdir(host) < 0) return err(-1);
    strlcpy(me->cwd, guest, sizeof me->cwd);
    return 0;
}

int temp_file(const void *data, size_t len) {
    char name[1024];
    size_t n = confstr(_CS_DARWIN_USER_TEMP_DIR, name, sizeof name - 32);
    strlcpy(n ? name + n - 1 : name, n ? "dce.XXXXXX" : "/tmp/dce.XXXXXX", 32);
    int fd = mkostemp(name, O_CLOEXEC);
    if (fd < 0) return -errno_to_linux(errno);
    unlink(name);
    if (len && pwrite(fd, data, len, 0) != (ssize_t)len) { close(fd); return -5; }
    return fd;
}

// ---- owners and permissions --------------------------------------------------------------------
//
// To macOS every file belongs to the person who runs the engine. What Android believes is kept in the
// file's creation time, which Linux programs never see, with a flag that says so. Reading it back costs
// nothing, because it arrives with every stat.

#include <sys/attr.h>
#define MARK UF_OPAQUE  // on a local disk this flag has no other effect

static bool marked(const struct stat *s) { return s->st_flags & MARK; }
void owner_get(const struct stat *s, struct owner *o) {
    if (!marked(s)) {
        *o = (struct owner){.uid = s->st_uid == getuid() ? 0 : s->st_uid, .gid = s->st_gid == getgid() || s->st_uid == getuid() ? 0 : s->st_gid, .mode = s->st_mode};
        return;
    }
    uint64_t v = (uint64_t)s->st_birthtimespec.tv_sec * 1000000000 + (uint64_t)s->st_birthtimespec.tv_nsec;
    *o = (struct owner){.uid = v & 0x1fffff, .gid = v >> 21 & 0x1fffff, .mode = (v >> 42 & 07777) | (s->st_mode & S_IFMT)};
    int type = v >> 54 & 3;
    if (type) o->mode = (o->mode & 07777) | (type == 1 ? S_IFCHR : type == 2 ? S_IFBLK : S_IFSOCK);
    o->packets = type == 3;  // a socket for SOCK_SEQPACKET
}
// With a file descriptor or a path. Links are marked themselves.
static int owner_set_all(int fd, const char *host, const struct owner *o, int mac_mode) {
    uint64_t type = S_ISCHR(o->mode) ? 1 : S_ISBLK(o->mode) ? 2 : o->packets ? 3 : 0;
    uint64_t v = (o->uid & 0x1fffff) | (uint64_t)(o->gid & 0x1fffff) << 21 | (uint64_t)(o->mode & 07777) << 42 | type << 54;
    struct attrlist a = {.bitmapcount = ATTR_BIT_MAP_COUNT, .commonattr = ATTR_CMN_CRTIME | ATTR_CMN_FLAGS};
    struct { struct timespec born; uint32_t rest[2]; } __attribute__((packed, aligned(4))) b = {{(time_t)(v / 1000000000), (long)(v % 1000000000)}, {MARK}};
    size_t size = sizeof b - 4;
    if (mac_mode >= 0) { a.commonattr |= ATTR_CMN_ACCESSMASK; b.rest[0] = (uint32_t)mac_mode; b.rest[1] = MARK; size += 4; }
    return fd >= 0 ? fsetattrlist(fd, &a, &b, size, 0) : setattrlist(host, &a, &b, size, FSOPT_NOFOLLOW);
}
int owner_set(int fd, const char *host, const struct owner *o) { return owner_set_all(fd, host, o, -1); }
// What macOS itself enforces: the engine must always get in.
mode_t owner_mac_mode(mode_t mode, bool folder) { return (mode & 0777) | (folder ? 0700 : 0600); }

// A file can be seen as soon as it is made, and that is before we could say whose it is. So it is made with a mode that
// nobody uses. Whoever sees that waits a moment, for owner_new.
mode_t owner_making(bool folder) { return folder ? 0702 : 0602; }
void owner_settle(int fd, const char *host, struct stat *s) {
    for (int i = 0; !marked(s) && (S_ISREG(s->st_mode) || S_ISDIR(s->st_mode)) && (s->st_mode & 07777) == owner_making(S_ISDIR(s->st_mode)); i++) {
        if (i < 50) sched_yield(); else usleep(1000);
        // Whoever made it was killed at the wrong moment.
        if (i == 200) { mode_t m = owner_mac_mode(0, S_ISDIR(s->st_mode)); if (fd >= 0) fchmod(fd, m); else chmod(host, m); }
        if (i > 200 || (fd >= 0 ? fstat(fd, s) : lstat(host, s)) < 0) return;
    }
}

// May this user do that? `want`: 4 read, 2 write, 1 run or enter
bool owner_allows(const struct owner *o, uint32_t uid, int want) {
    if (!uid) return !(want & 1) || S_ISDIR(o->mode) || o->mode & 0111;
    int bits = o->uid == uid ? o->mode >> 6 : in_group(o->gid) ? o->mode >> 3 : o->mode;
    return (bits & want) == want;
}

// Shared storage belongs to all apps: Android's daemon opens its files for them. Here they do it themselves.
bool in_shared_storage(const char *host) {
    size_t n = strlen(opt.run);  // the instance's folder, and "run"
    return n > 3 && !strncmp(host, opt.run, n - 3) && !strncmp(host + n - 3, "data/media/", 11);
}

static bool above_permissions(void) { return !me->uid[3] || me->caps >> 1 & 1; }
int may_change_folder(const char *host) {
    if (above_permissions()) return 0;
    char parent[1024];
    struct stat s;
    struct owner o;
    strlcpy(parent, host, sizeof parent);
    char *cut = strrchr(parent, '/');
    if (!cut || cut == parent) return 0;
    *cut = 0;
    if (lstat(parent, &s) < 0) return 0;
    owner_settle(-1, parent, &s);
    owner_get(&s, &o);
    return owner_allows(&o, me->uid[3], 3) || in_shared_storage(host) ? 0 : -13;
}
// For a file that was just opened. The answer takes its place if it's no.
int may_open(int fd, const char *host, int flags) {
    struct stat s;
    struct owner o;
    if (fd < 0 || above_permissions() || fstat(fd, &s) < 0) return fd;
    owner_settle(fd, NULL, &s);
    owner_get(&s, &o);
    int want = (flags & 3) == O_RDONLY ? 4 : (flags & 3) == O_WRONLY ? 2 : 6;
    if (owner_allows(&o, me->uid[3], want) || in_shared_storage(host)) return fd;
    close(fd);
    errno = EACCES;
    return -1;
}

// A new file or folder belongs to whoever makes it, or to its folder's group if that says so. This also gives it its
// real mode, in the same step.
void owner_new(int fd, const char *host, mode_t mode, bool folder) {
    struct owner o = {me->uid[3], me->gid[3], mode};
    struct stat s;
    char parent[1024];
    strlcpy(parent, host, sizeof parent);
    char *cut = strrchr(parent, '/');
    if (cut && cut != parent) {
        *cut = 0;
        if (!lstat(parent, &s) && (owner_settle(-1, parent, &s), marked(&s))) {
            struct owner p;
            owner_get(&s, &p);
            if (p.mode & S_ISGID) { o.gid = p.gid; if (folder) o.mode |= S_ISGID; }
        }
    }
    mode_t mac = owner_mac_mode(mode, folder);
    bool needed = o.uid || o.gid || (mode & 07777) != mac || o.mode & 07000 || mac == owner_making(folder);
    if ((fd >= 0 ? fstat(fd, &s) : lstat(host, &s)) < 0) return;
    if (!S_ISREG(s.st_mode) && !S_ISDIR(s.st_mode)) { if (needed) owner_set(fd, host, &o); return; }
    if (needed) owner_set_all(fd, host, &o, mac); else if (fd >= 0) fchmod(fd, mac); else chmod(host, mac);
}
