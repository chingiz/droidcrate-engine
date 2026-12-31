// Files, directories and terminals.
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/clonefile.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <sys/xattr.h>
#include <libproc.h>
#include <stdatomic.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>
#include "input.h"
#include "world.h"

#define AT_LINUX_CWD (-100)
#define AT_LINUX_NOFOLLOW 0x100
#define AT_LINUX_REMOVEDIR 0x200
#define AT_LINUX_EMPTY_PATH 0x1000

// ---- open flags --------------------------------------------------------------------------

static const struct { int linux_flag, mac_flag; } open_flags[] = {
    {0100, O_CREAT}, {0200, O_EXCL}, {0400, O_NOCTTY}, {01000, O_TRUNC}, {02000, O_APPEND}, {04000, O_NONBLOCK},
    {010000, O_DSYNC}, {040000, O_DIRECTORY}, {0100000, O_NOFOLLOW}, {02000000, O_CLOEXEC}, {04000000, O_SYNC},
};
#define O_LINUX_PATH 010000000
#define O_LINUX_CLOEXEC 02000000
#define O_LINUX_NONBLOCK 04000

static int flags_to_mac(int f) {
    int m = f & 3;
    for (size_t i = 0; i < sizeof open_flags / sizeof *open_flags; i++)
        if (f & open_flags[i].linux_flag) m |= open_flags[i].mac_flag;
    return m;
}
static int flags_to_linux(int m) {
    int f = m & 3;
    for (size_t i = 0; i < sizeof open_flags / sizeof *open_flags; i++)
        if (m & open_flags[i].mac_flag) f |= open_flags[i].linux_flag;
    return f;
}

// ---- directory reading: macOS reads directories through a DIR, Linux through the descriptor ---

struct dir { int fd; DIR *d; struct dirent *held; int64_t pos; struct dir *next; };
static struct dir *dirs;
static pthread_mutex_t dirs_lock = PTHREAD_MUTEX_INITIALIZER;

static void dir_drop(int fd) {
    if (!dirs) return;
    pthread_mutex_lock(&dirs_lock);
    for (struct dir **p = &dirs; *p; p = &(*p)->next)
        if ((*p)->fd == fd) {
            struct dir *d = *p;
            *p = d->next;
            if (d->d) closedir(d->d);
            keep_free(d);
            break;
        }
    pthread_mutex_unlock(&dirs_lock);
}

static struct dir *dir_get(int fd) {
    struct dir *known = dirs;
    while (known && known->fd != fd) known = known->next;
    if (known && known->d) return known;
    int own = fcntl(fd, F_DUPFD_CLOEXEC, 0);
    DIR *h = own < 0 ? NULL : fdopendir(own);
    if (!h) { int e = errno; if (own >= 0) close(own); errno = e; return NULL; }
    if (known) {  // our parent's
        known->d = h;
        rewinddir(h);
        for (int64_t i = 0; i < known->pos && readdir(h); i++) {}
        return known;
    }
    struct dir *d = keep_new(sizeof *d);
    *d = (struct dir){.fd = fd, .d = h, .next = dirs};
    return dirs = d;
}
// A child gets the locks as they are, also those that another thread of its parent has, and that thread isn't in the child.
// So nobody may be in the middle of a folder while a process is copied; what the other locks protect starts anew.
static pthread_mutex_t range_lock = PTHREAD_MUTEX_INITIALIZER;
void dirs_lock_all(void) { pthread_mutex_lock(&dirs_lock); }
void dirs_unlock_all(void) { pthread_mutex_unlock(&dirs_lock); }
void dirs_after_fork(void) { pthread_mutex_init(&range_lock, NULL); }
void dirs_after_clone(void) {  // macOS's part of them stayed behind
    pthread_mutex_init(&dirs_lock, NULL);
    for (struct dir *d = dirs; d; d = d->next) { d->d = NULL; d->held = NULL; }
}

SYS(memfd_create) {
    UNUSED;
    if (b & ~31ull) return -22;  // asked for with all bits, to find out whether there is such a call
    int fd = temp_file("", 0);
    if (fd >= 0 && !(b & 1)) fcntl(fd, F_SETFD, 0);
    if (fd >= 0 && !(b & 2)) fsetxattr(fd, "seals", &(uint32_t){1}, 4, 0, 0);  // no seals wanted, so it's sealed against them
    return fd;
}

SYS(getdents64) {
    UNUSED;
    struct entry { uint64_t ino; int64_t off; uint16_t len; uint8_t type; char name[]; } __attribute__((packed));
    struct file *made_up = file_at(a);
    if (made_up) return made_up->kind == FILE_FOLDER ? folder_read(made_up, (void *)b, c) : -20;
    if (c > 1 << 20) c = 1 << 20;
    char *buf = malloc(c), *at = buf;
    pthread_mutex_lock(&dirs_lock);
    struct dir *dir = dir_get((int)a);
    long r = dir ? 0 : -errno_to_linux(errno);
    while (dir) {
        struct dirent *de = dir->held ? dir->held : readdir(dir->d);
        dir->held = NULL;
        if (!de) break;
        size_t n = strlen(de->d_name), len = (19 + n + 1 + 7) & ~7ul;
        if ((size_t)(at - buf) + len > c) { dir->held = de; if (at == buf) r = -22; break; }
        struct entry *o = (struct entry *)at;
        o->ino = de->d_ino; o->off = ++dir->pos; o->len = (uint16_t)len; o->type = de->d_type;
        memset(o->name + n, 0, len - 19 - n);
        memcpy(o->name, de->d_name, n);
        at += len;
    }
    pthread_mutex_unlock(&dirs_lock);
    if (!r) { r = at - buf; memcpy((void *)b, buf, (size_t)r); }
    free(buf);
    return r;
}

SYS(lseek) {
    UNUSED;
    struct file *made_up = file_at(a);
    if (made_up && made_up->kind == FILE_MEMORY && c < 2) {
        struct memory_file *m = made_up->data;
        return (long)(m->at = c ? m->at + b : b);
    }
    if (made_up) return made_up->kind == FILE_FOLDER ? folder_seek(made_up, c ? 0 : (int64_t)b) : -29;
    if (c == 0 && dirs) {
        pthread_mutex_lock(&dirs_lock);
        for (struct dir *dir = dirs; dir; dir = dir->next)
            if (dir->fd == (int)a) {
                rewinddir(dir->d);
                dir->held = NULL;
                for (dir->pos = 0; dir->pos < (int64_t)b && readdir(dir->d); dir->pos++) {}
                pthread_mutex_unlock(&dirs_lock);
                return (long)b;
            }
        pthread_mutex_unlock(&dirs_lock);
    }
    return err(lseek((int)a, (off_t)b, (int)c));
}

// ---- open, close, read, write ------------------------------------------------------------

// ---- devices: files in /dev whose contents say which one, see mknodat. In a system that isn't running
// there are none, so the usual ones are also known by name.

static const struct { const char *name; uint32_t number; bool block; } devices[] = {
    {"null", 0x103, false}, {"zero", 0x105, false}, {"full", 0x107, false}, {"random", 0x108, false}, {"urandom", 0x109, false},
    {"tty", 0x500, false}, {"ptmx", 0x502, false}, {"pts/ptmx", 0x502, false}, {"kmsg", 0x10b, false}, {"fuse", 0xae5, false}, {"loop-control", 0xaed, false},
    {"ashmem", 0xa3a, false},  // up to Android 11, see fill_dev
};

// Which device this is (major << 8 | minor), or -1
static int64_t device_at(const struct place *p, struct owner *o) {
    if (strncmp(p->guest, "/dev/", 5)) return -1;
    struct stat s;
    if (!lstat(p->host, &s)) {
        owner_get(&s, o);
        if (!S_ISCHR(o->mode) && !S_ISBLK(o->mode)) return -1;
        uint32_t number = 0;
        int fd = open(p->host, O_RDONLY | O_CLOEXEC);
        if (fd >= 0) { read(fd, &number, 4); close(fd); }
        return number;
    }
    if (!strncmp(p->guest, "/dev/pts/", 9) && p->guest[9] >= '0' && p->guest[9] <= '9') {
        char host[32];
        snprintf(host, sizeof host, "/dev/ttys%03d", atoi(p->guest + 9));
        if (access(host, F_OK)) return -1;
        *o = (struct owner){2000, 5, S_IFCHR | 0620};
        return 0x8800 | atoi(p->guest + 9);
    }
    for (size_t i = 0; i < sizeof devices / sizeof *devices; i++) if (!strcmp(p->guest + 5, devices[i].name) && (devices[i].number != 0xa3a || world->api < 31)) {
        *o = (struct owner){0, 0, S_IFCHR | 0666};
        return devices[i].number;
    }
    return -1;
}

// Shared memory of older versions: each time the device is opened there is a new piece, which is a file like a memfd.
// It has to look like the device, or libcutils refuses it. Its name is in an attribute.
static long ashmem_open(void) {
    int fd = temp_file(NULL, 0);
    if (fd < 0) return fd;
    owner_set(fd, NULL, &(struct owner){0, 0, S_IFCHR | 0666});
    fsetxattr(fd, "ashmem", "", 1, 0, 0);
    return fd;
}
static bool is_ashmem(int fd) { return fgetxattr(fd, "ashmem", NULL, 0, 0, 0) > 0; }
// Nobody wrote to it, so a private copy is the same as new memory. macOS handles that better, and madvise() can empty it.
bool ashmem_empty(int fd) {
    struct stat s;
    return !fstat(fd, &s) && S_ISREG(s.st_mode) && !s.st_blocks && is_ashmem(fd);
}
static long ashmem_ioctl(int fd, uint32_t what, uint64_t arg) {
    struct stat s;
    uint32_t seals = seals_of(fd);
    if (fstat(fd, &s) < 0) return -25;
    if (!is_ashmem(fd)) {  // a memfd answers most of these questions, too, and Android 16 only uses memfds that do
        char path[1024];
        if (!S_ISREG(s.st_mode) || s.st_nlink || fcntl(fd, F_GETPATH, path) < 0 || !strstr(path, "/dce.")) return -25;
        switch (what & 0xff) {
        case 1: case 3: return -22;  // it got both when it was made
        case 2: memset((char *)arg, 0, 256); strcpy((char *)arg, "shared"); return 0;
        case 5:
            if (arg & 2 || seals & 24) return arg & 2 && seals & 24 ? -22 : 0;
            if (seals & 1) return -1;
            seals |= 16;
            return err(fsetxattr(fd, "seals", &seals, sizeof seals, 0, 0));
        case 6: return seals & 24 ? 5 : 7;
        }
    }
    switch (what & 0xff) {
    case 1: return err(fsetxattr(fd, "ashmem", (char *)arg, strnlen((char *)arg, 255) + 1, 0, 0));
    case 2: memset((char *)arg, 0, 256); fgetxattr(fd, "ashmem", (char *)arg, 255, 0, 0); return 0;
    case 3: return err(ftruncate(fd, (off_t)arg));
    case 4: return s.st_size;
    case 5:  // what may be mapped from now on: it can only get less
        if (arg & seals >> 8 & 7) return -22;
        seals |= (~arg & 7) << 8 | (arg & 2 ? 0 : 24);
        return err(fsetxattr(fd, "seals", &seals, sizeof seals, 0, 0));
    case 6: return ~seals >> 8 & 7;
    case 7: case 8: return 0;   // it is never thrown away
    case 9: return 1;
    case 10: return 0;
    }
    return -22;
}

static long device_open(uint32_t number, int flags, uint64_t linux_flags) {
    const char *host = NULL;
    char path[1100];
    flags &= ~(O_CREAT | O_EXCL | O_TRUNC);
    switch (number) {
    case 0x103: case 0xf900: case 0xa39: host = "/dev/null"; break;  // /dev/dma_heap/system and /dev/ion, which are all in ioctl
    case 0x105: case 0x107: host = "/dev/zero"; break;
    case 0x108: case 0x109: case 0xab7: host = "/dev/urandom"; break;
    case 0x500: host = "/dev/tty"; break;
    case 0x502: host = "/dev/ptmx"; break;
    case 0x10b:  // the kernel's log: a file that everybody adds to
        snprintf(path, sizeof path, "%s/kmsg", opt.run);
        return err(open(path, (flags & ~3) | ((flags & 3) == O_RDONLY ? O_RDONLY : O_RDWR | O_APPEND) | O_CREAT, 0600));
    case 0xaed: case 0xae5: return special_open(number, linux_flags);
    case 0xa3a: { long fd = ashmem_open(); if (fd >= 0 && !(flags & O_CLOEXEC)) fcntl((int)fd, F_SETFD, 0); return fd; }
    case 0xa3b: host = "/dev/null"; break;  // xt_qtaguid, which counts each app's network traffic
    }
    if (number >> 8 == 13) return input_open((int)(number & 0xff) - 64, flags);
    if (number >> 8 == 0x88) { snprintf(path, sizeof path, "/dev/ttys%03u", number & 0xff); host = path; }
    if (number >> 8 == 7) return special_open(number, linux_flags);
    return host ? err(open(host, flags)) : -6;
}

// O_TMPFILE: a file without a name in that folder. linkat can give it one.
static long nameless_open(uint64_t at, const char *folder, uint64_t linux_flags, uint64_t mode) {
    struct place p;
    struct stat s;
    int r = path_find((int)at, folder, 0, &p), fd;
    if (r < 0) return r;
    if (!(linux_flags & 3)) return -22;
    if (stat(p.host, &s) < 0) return err(-1);
    if (!S_ISDIR(s.st_mode)) return -20;
    if (p.image) return -30;
    char path[1100];
    snprintf(path, sizeof path, "%s/.droidcrate-%d-%08x", p.host, getpid(), arc4random());
    if ((r = may_change_folder(path)) < 0) return r;
    // Readable in any case: giving it a name (SYS(linkat)) copies it, and Android's tombstones are open for writing only
    fd = open(path, (flags_to_mac((int)(linux_flags & ~020040000ull)) & ~3) | O_RDWR | O_CREAT | O_EXCL, owner_making(false));
    if (fd < 0) return err(-1);
    owner_new(fd, path, (mode_t)mode & 07777 & ~me->umask, false);
    unlink(path);
    return fd;
}
SYS(openat) {
    UNUSED;
    struct place p;
    int flags = flags_to_mac((int)c);
    if (c & O_LINUX_PATH) flags &= ~3;
    if ((c & 020040000) == 020040000) return nameless_open(a, (const char *)b, c, d);
    int r = path_find((int)a, (const char *)b, c & 0100000 ? P_NOFOLLOW : 0, &p);
    if (r < 0) return r;
    int device = binder_device(p.guest);
    if (device >= 0) return binder_open(t, device, c);
    long fd = proc_open(t, p.guest, flags);
    if (fd != -1000) return fd;
    struct owner o;
    int64_t number = device_at(&p, &o);
    if (number >= 0 && !(c & O_LINUX_PATH)) return device_open((uint32_t)number, flags, c);
    if (p.image && (flags & 3 || flags & (O_CREAT | O_TRUNC))) {
        if (!(flags & 3) && !(flags & O_TRUNC) && !access(p.host, F_OK)) flags &= ~O_CREAT;
        else return access(p.host, F_OK) ? (flags & O_CREAT ? -30 : -2) : -30;  // read-only
    }
    if (c & O_LINUX_PATH && flags & O_NOFOLLOW) flags = (flags & ~O_NOFOLLOW) | O_SYMLINK;
    if (c & O_LINUX_PATH) {
        struct stat s;
        if (lstat(p.host, &s) < 0) return err(-1);
        if (!S_ISSOCK(s.st_mode) && !S_ISFIFO(s.st_mode)) return err(open(p.host, flags));
        struct place *copy = keep_new(sizeof *copy);
        *copy = p;
        int kq = kqueue();
        return kq < 0 ? err(-1) : file_add(kq, FILE_PATH, c, copy) ? kq : -24;
    }
    // Emptying has to wait until we know that it is allowed.
    int empty = flags & O_TRUNC && me->uid[3] ? O_TRUNC : 0;
    if (!(flags & O_CREAT)) {
        fd = may_open(open(p.host, flags & ~empty), p.host, flags);
        if (fd >= 0 && empty) ftruncate((int)fd, 0);
        return err(fd);
    }
    // Whether the file is new decides if it gets an owner.
    mode_t mode = (mode_t)d & 07777 & ~me->umask;
    for (int i = 0; i < 20; i++) {
        if (!(flags & O_EXCL) && ((fd = open(p.host, flags & ~(O_CREAT | empty))) >= 0 || errno != ENOENT)) {
            fd = may_open((int)fd, p.host, flags);
            if (fd >= 0 && empty) ftruncate((int)fd, 0);
            return err(fd);
        }
        if ((r = may_change_folder(p.host)) < 0) return r;
        fd = open(p.host, flags | O_EXCL, owner_making(false));
        if (fd >= 0) { owner_new((int)fd, p.host, mode, false); return fd; }
        if (errno != EEXIST || flags & O_EXCL) return err(-1);
    }
    return -17;
}
SYS(close) { UNUSED; dir_drop((int)a); file_close((int)a); return err(close((int)a)); }
SYS(read) { UNUSED; struct file *s = file_at(a); return s ? file_read(t, (int)a, s, (void *)b, c) : err(read((int)a, (void *)b, c)); }
SYS(write) { UNUSED; struct file *s = file_at(a); return s ? file_write((int)a, s, (void *)b, c) : err(write((int)a, (void *)b, c)); }
// Descriptors of our own see one piece of memory.
static long in_one_piece(struct thread *t, int fd, struct file *f, const struct iovec *v, uint64_t n, bool out) {
    size_t len = 0;
    for (uint64_t i = 0; i < n; i++) len += v[i].iov_len;
    if (n == 1) return out ? file_write(fd, f, v->iov_base, len) : file_read(t, fd, f, v->iov_base, len);
    char *buf = malloc(len + 1), *at = buf;
    for (uint64_t i = 0; out && i < n; at += v[i++].iov_len) memcpy(at, v[i].iov_base, v[i].iov_len);
    long r = out ? file_write(fd, f, buf, len) : file_read(t, fd, f, buf, len);
    long left = r;
    for (uint64_t i = 0; !out && i < n && left > 0; i++) {
        size_t k = v[i].iov_len < (size_t)left ? v[i].iov_len : (size_t)left;
        memcpy(v[i].iov_base, at, k);
        at += k;
        left -= (long)k;
    }
    free(buf);
    return r;
}
SYS(readv) { UNUSED; struct file *s = file_at(a); return s ? in_one_piece(t, (int)a, s, (void *)b, c, false) : err(readv((int)a, (void *)b, (int)c)); }
SYS(writev) { UNUSED; struct file *s = file_at(a); return s ? in_one_piece(t, (int)a, s, (void *)b, c, true) : err(writev((int)a, (void *)b, (int)c)); }
SYS(preadv) { UNUSED; return err(preadv((int)a, (void *)b, (int)c, (off_t)d)); }
SYS(pwritev) { UNUSED; return err(pwritev((int)a, (void *)b, (int)c, (off_t)d)); }
long memory_pread(struct file *f, void *buf, uint64_t len, uint64_t at, bool write) {
    long r = trace_memory(((struct memory_file *)f->data)->pid, at, buf, len, write);
    return r < 0 ? -5 : r;
}
SYS(pread64) { UNUSED; struct file *m = file_at(a); return m && m->kind == FILE_MEMORY ? memory_pread(m, (void *)b, c, d, false) : err(pread((int)a, (void *)b, c, (off_t)d)); }
SYS(pwrite64) { UNUSED; struct file *m = file_at(a); return m && m->kind == FILE_MEMORY ? memory_pread(m, (void *)b, c, d, true) : err(pwrite((int)a, (void *)b, c, (off_t)d)); }
// What may no longer happen to a piece of shared memory: 2 shrinking, 4 growing, 8 and 16 new writable mappings
uint32_t seals_of(int fd) { uint32_t seals = 0; fgetxattr(fd, "seals", &seals, sizeof seals, 0, 0); return seals; }
SYS(ftruncate) {
    UNUSED;
    uint32_t seals = seals_of((int)a);
    struct stat s;
    if (seals & 6 && !fstat((int)a, &s) && ((seals & 2 && (off_t)b < s.st_size) || (seals & 4 && (off_t)b > s.st_size))) return -1;
    return err(ftruncate((int)a, (off_t)b));
}
SYS(fsync) { UNUSED; return err(fsync((int)a)); }
SYS(flock) { UNUSED; return err(flock((int)a, (int)b)); }
SYS(sync) { UNUSED; return 0; }
SYS(fallocate) {
    UNUSED;
    struct stat s;
    if (fstat((int)a, &s) < 0) return err(-1);
    if (b & 2) {  // PUNCH_HOLE: zeros, but macOS only frees whole blocks
        static const char zeros[65536];
        for (uint64_t at = c, end = c + d < (uint64_t)s.st_size ? c + d : (uint64_t)s.st_size; at < end;) {
            ssize_t n = pwrite((int)a, zeros, end - at < sizeof zeros ? end - at : sizeof zeros, (off_t)at);
            if (n <= 0) return err(-1);
            at += (uint64_t)n;
        }
        return 0;
    }
    if (b & ~1ull) return -95;
    return b & 1 || c + d <= (uint64_t)s.st_size ? 0 : err(ftruncate((int)a, (off_t)(c + d)));
}
SYS(close_range) {
    UNUSED;
    static struct proc_fdinfo fds[8192];
    pthread_mutex_lock(&range_lock);
    int n = proc_pidinfo(getpid(), PROC_PIDLISTFDS, 0, fds, sizeof fds) / (int)sizeof *fds;
    for (int i = 0; i < n; i++) {
        uint64_t fd = (uint64_t)fds[i].proc_fd;
        if (fd < a || fd > b || fd >= HIGH_FILES) continue;
        if (c & 4) fcntl((int)fd, F_SETFD, FD_CLOEXEC); else sys_close(t, fd, 0, 0, 0, 0, 0);
    }
    pthread_mutex_unlock(&range_lock);
    return 0;
}

// macOS has no call that copies between any two files, so read and write.
static long copy(int in, off_t *in_at, int out, off_t *out_at, size_t want) {
    char buf[65536];
    size_t done = 0;
    while (done < want) {
        size_t n = want - done < sizeof buf ? want - done : sizeof buf;
        ssize_t got = in_at ? pread(in, buf, n, *in_at) : read(in, buf, n);
        if (got <= 0) return got < 0 && !done ? err(-1) : (long)done;
        for (ssize_t w = 0; w < got;) {
            ssize_t k = out_at ? pwrite(out, buf + w, (size_t)(got - w), *out_at) : write(out, buf + w, (size_t)(got - w));
            if (k < 0) return done ? (long)done : err(-1);
            if (out_at) *out_at += k;
            w += k;
        }
        if (in_at) *in_at += got;
        done += (size_t)got;
    }
    return (long)done;
}
SYS(sendfile) { UNUSED; return copy((int)b, (off_t *)c, (int)a, NULL, d); }
SYS(splice) { UNUSED; return copy((int)a, (off_t *)b, (int)c, (off_t *)d, e < 65536 ? e : 65536); }
SYS(copy_file_range) { UNUSED; return f ? -22 : copy((int)a, (off_t *)b, (int)c, (off_t *)d, e); }

static long copied(int from, long to) { if (to >= 0) file_copy(from, (int)to); return to; }
SYS(dup) { UNUSED; return copied((int)a, err(dup((int)a))); }
SYS(dup3) {
    UNUSED;
    if (a == b || c & ~(uint64_t)O_LINUX_CLOEXEC) return -22;
    if (fcntl((int)a, F_GETFD) < 0) return -9;
    dir_drop((int)b);
    file_close((int)b);
    long r = copied((int)a, err(dup2((int)a, (int)b)));
    if (r >= 0 && c & O_LINUX_CLOEXEC) fcntl((int)r, F_SETFD, FD_CLOEXEC);
    return r;
}
SYS(pipe2) {
    UNUSED;
    if (b & ~(uint64_t)(O_LINUX_CLOEXEC | O_LINUX_NONBLOCK | 040000)) return -22;
    int p[2];
    if (pipe(p) < 0) return err(-1);
    for (int i = 0; i < 2; i++) {
        if (b & O_LINUX_CLOEXEC) fcntl(p[i], F_SETFD, FD_CLOEXEC);
        if (b & O_LINUX_NONBLOCK) fcntl(p[i], F_SETFL, O_NONBLOCK);
    }
    memcpy((void *)a, p, sizeof p);
    return 0;
}

SYS(fcntl) {
    UNUSED;
    int fd = (int)a;
    struct file *s = file_at(a);
    bool real = s && (s->kind == FILE_EVENT || s->kind == FILE_PACKET || s->kind == FILE_NETLINK || s->kind == FILE_FUSE || s->kind == FILE_BLUETOOTH);  // macOS knows whether it blocks
    struct lock { int16_t type, whence; int32_t pad; int64_t start, len; int32_t pid; } *l = (void *)c;
    switch (b) {
    case 0: return copied(fd, err(fcntl(fd, F_DUPFD, (int)c)));
    case 1030: return copied(fd, err(fcntl(fd, F_DUPFD_CLOEXEC, (int)c)));
    case 1: return err(fcntl(fd, F_GETFD));
    case 2: return err(fcntl(fd, F_SETFD, (int)c));
    case 3: if (s && !real) return 2 | (s->nonblock ? O_LINUX_NONBLOCK : 0); { long r = err(fcntl(fd, F_GETFL)); return r < 0 ? r : flags_to_linux((int)r); }
    case 4: if (s && !real) { s->nonblock = !!(c & O_LINUX_NONBLOCK); return 0; } return err(fcntl(fd, F_SETFL, flags_to_mac((int)c)));
    case 5: case 6: case 7: case 36: case 37: case 38: {  // the last three belong to the open file, not to the process
        static const short to_mac[] = {F_RDLCK, F_WRLCK, F_UNLCK};
        if ((unsigned)l->type > 2) return -22;
        struct flock m = {.l_type = to_mac[l->type], .l_whence = l->whence, .l_start = l->start, .l_len = l->len};
        long r = err(fcntl(fd, b == 5 ? F_GETLK : b == 6 ? F_SETLK : b == 7 ? F_SETLKW : b == 36 ? F_OFD_GETLK : b == 37 ? F_OFD_SETLK : F_OFD_SETLKW, &m));
        if (r >= 0 && (b == 5 || b == 36)) {
            l->type = m.l_type == F_RDLCK ? 0 : m.l_type == F_WRLCK ? 1 : 2;
            l->whence = m.l_whence; l->start = m.l_start; l->len = m.l_len; l->pid = m.l_pid;
        }
        return r;
    }
    case 1031: return (long)c;    // F_SETPIPE_SZ: macOS grows pipes by itself
    case 1032: return 65536;      // F_GETPIPE_SZ
    case 1033: case 1034: {       // F_ADD_SEALS, F_GET_SEALS: kept with the file; mmap and ftruncate respect them
        uint32_t seals = seals_of(fd);
        if (b == 1034) return seals & 0xff;
        if (seals & 1) return -1;
        seals |= (uint32_t)c;
        fsetxattr(fd, "seals", &seals, sizeof seals, 0, 0);
        return 0;
    }
    }
    return -22;
}

SYS(ppoll) {
    UNUSED;
    struct timespec *ts = (struct timespec *)c;
    for (uint64_t i = 0; i < b; i++) {
        struct file *s = file_at((uint64_t)((struct pollfd *)a)[i].fd);
        if (s && s->kind == FILE_BINDER) binder_polled(t, s);
    }
    int64_t end = ts ? wait_until(t, ts->tv_sec * 1000000000 + ts->tv_nsec) : 0;
    for (;;) {
        int64_t left = ts ? (end - (int64_t)clock_gettime_nsec_np(CLOCK_UPTIME_RAW) + 999999) / 1000000 : -1;
        // Linux always says when the other side has hung up, macOS only if asked
        for (uint64_t i = 0; i < b; i++) if (!((struct pollfd *)a)[i].events) ((struct pollfd *)a)[i].events = POLLHUP;
        long r = err(poll((struct pollfd *)a, (nfds_t)b, ts && left < 0 ? 0 : (int)(left > INT32_MAX ? INT32_MAX : left)));
        for (uint64_t i = 0; i < b; i++) if (((struct pollfd *)a)[i].events == POLLHUP) ((struct pollfd *)a)[i].events = 0;
        for (uint64_t i = 0; r > 0 && i < b; i++) {  // for a pipe whose writer is gone, Linux says POLLIN only while there is data
            struct pollfd *p = &((struct pollfd *)a)[i];
            struct stat s;
            int n = 0;
            if ((p->revents & (POLLIN | POLLHUP)) == (POLLIN | POLLHUP) && !fstat(p->fd, &s) && S_ISFIFO(s.st_mode) && !ioctl(p->fd, FIONREAD, &n) && !n)
                p->revents &= ~(POLLIN | POLLRDNORM);
        }
        if (r != -4 || signals_waiting(t)) return r;
    }
}

SYS(pselect6) {
    UNUSED;
    struct pollfd list[1024];
    uint64_t *sets[3] = {(uint64_t *)b, (uint64_t *)c, (uint64_t *)d};
    static const short what[] = {POLLIN, POLLOUT, POLLPRI};
    nfds_t n = 0;
    if (a > 1024) return -22;
    for (uint64_t fd = 0; fd < a; fd++) {
        short events = 0;
        for (int i = 0; i < 3; i++) if (sets[i] && sets[i][fd / 64] >> fd % 64 & 1) events |= what[i];
        if (events) list[n++] = (struct pollfd){(int)fd, events, 0};
    }
    long r = sys_ppoll(t, (uint64_t)list, n, e, 0, 0, 0);
    if (r < 0) return r;
    for (int i = 0; i < 3; i++) if (sets[i]) memset(sets[i], 0, (a + 63) / 64 * 8);
    r = 0;
    for (nfds_t k = 0; k < n; k++) {
        if (list[k].revents & POLLNVAL) return -9;
        short got = list[k].revents | (list[k].revents & (POLLHUP | POLLERR) ? POLLIN : 0) | (list[k].revents & POLLERR ? POLLOUT : 0);
        for (int i = 0; i < 3; i++) if (sets[i] && list[k].events & got & what[i]) { sets[i][list[k].fd / 64] |= 1ull << list[k].fd % 64; r++; }
    }
    return r;
}

// ---- file information --------------------------------------------------------------------

struct linux_stat {
    uint64_t dev, ino; uint32_t mode, nlink, uid, gid; uint64_t rdev, pad1; int64_t size; int32_t blksize, pad2;
    int64_t blocks; struct timespec atime, mtime, ctime; uint32_t unused[2];
};
_Static_assert(sizeof(struct linux_stat) == 128, "stat");

static void stat_out(const struct stat *s, struct linux_stat *o) {
    struct owner w;
    uint64_t rdev = 0;
    owner_get(s, &w);
    if (S_ISCHR(s->st_mode)) {
        rdev = (uint64_t)major(s->st_rdev) << 8 | minor(s->st_rdev);
        if (rdev == 0x302) rdev = 0x103;       // /dev/null
        else if (rdev == 0x303) rdev = 0x105;  // /dev/zero
        else if (rdev >> 8 == 0x10) rdev = 0x8800 | (rdev & 0xff);  // a terminal
        else if (rdev >> 8 == 0x0e) rdev = 0x109;
    }
    *o = (struct linux_stat){
        .dev = (uint32_t)s->st_dev, .ino = s->st_ino, .mode = S_ISLNK(s->st_mode) ? S_IFLNK | 0777 : w.mode, .nlink = s->st_nlink, .uid = w.uid,
        .gid = w.gid, .rdev = rdev, .size = s->st_size, .blksize = 4096, .blocks = s->st_blocks,
        .atime = s->st_atimespec, .mtime = s->st_mtimespec, .ctime = s->st_ctimespec};
}
static struct linux_stat made_up(const struct owner *o, uint64_t ino, uint64_t rdev) {
    struct timespec now = {(time_t)world->started_wall, 0};
    return (struct linux_stat){.dev = 5, .ino = ino, .mode = o->mode, .nlink = 1, .uid = o->uid, .gid = o->gid, .rdev = rdev, .blksize = 4096, .atime = now, .mtime = now, .ctime = now};
}

static uint64_t inode_of(const char *guest) {
    uint64_t ino = 100;
    for (; *guest; guest++) ino = (ino * 31 + (uint8_t)*guest) & 0xffffffff;
    return ino;
}
SYS(fstat) {
    UNUSED;
    struct stat s;
    struct file *f_ = file_at(a);
    if (f_ && f_->kind == FILE_PATH) {
        if (lstat(((struct place *)f_->data)->host, &s) < 0) return err(-1);
        stat_out(&s, (void *)b);
        return 0;
    }
    if (f_ && f_->kind != FILE_PACKET) {
        struct owner o = {0, 0, f_->kind == FILE_FOLDER ? S_IFDIR | 0555 : f_->kind == FILE_CONTROL || f_->kind == FILE_MEMORY ? S_IFREG | 0644 : f_->kind == FILE_BINDER ? S_IFCHR | 0666
            : f_->kind == FILE_NETLINK || f_->kind == FILE_BLUETOOTH ? S_IFSOCK | 0777 : f_->kind == FILE_LOOP ? S_IFBLK | 0600 : 0600};
        if (f_->kind == FILE_FOLDER) proc_stat(folder_path(f_), &o);
        *(struct linux_stat *)b = made_up(&o, f_->kind == FILE_FOLDER ? inode_of(folder_path(f_)) : 1, f_->kind == FILE_BINDER ? 235 << 8 | 1 : 0);
        return 0;
    }
    if (fstat((int)a, &s) < 0) return err(-1);
    owner_settle((int)a, NULL, &s);
    struct linux_stat *out = (void *)b;
    stat_out(&s, out);
    if (S_ISCHR(out->mode) && S_ISREG(s.st_mode) && is_ashmem((int)a)) { out->rdev = 0xa3a; out->dev = 5; }  // as /dev has it: Chromium compares
    return 0;
}
SYS(newfstatat) {
    UNUSED;
    const char *path = (const char *)b;
    struct linux_stat *out = (void *)c;
    if (!*path && d & AT_LINUX_EMPTY_PATH) return (int)a == AT_LINUX_CWD ? sys_newfstatat(t, a, (uint64_t)".", c, 0, 0, 0) : sys_fstat(t, a, c, 0, 0, 0, 0);
    struct place p;
    struct owner o;
    struct stat s;
    int r = path_find((int)a, path, d & AT_LINUX_NOFOLLOW ? P_NOFOLLOW : 0, &p);
    if (r < 0) return r;
    if (binder_device(p.guest) >= 0) {
        o = (struct owner){0, 0, S_IFCHR | 0666};
        *out = made_up(&o, 2, (uint64_t)(235 << 8 | (binder_device(p.guest) + 1)));
        return 0;
    }
    if (!proc_stat(p.guest, &o)) {
        if (S_ISLNK(o.mode) && !(d & AT_LINUX_NOFOLLOW)) {  // an open file, or nothing
            long fd = proc_open(t, p.guest, O_RDONLY | O_CLOEXEC);
            if (fd < 0) return fd == -1000 ? -2 : fd;
            r = (int)sys_fstat(t, (uint64_t)fd, c, 0, 0, 0, 0);
            sys_close(t, (uint64_t)fd, 0, 0, 0, 0, 0);
            return r;
        }
        *out = made_up(&o, inode_of(p.guest), 0);
        return 0;
    }
    int64_t number = device_at(&p, &o);
    if (number >= 0) { *out = made_up(&o, 10 + (uint64_t)number, (uint64_t)number); return 0; }
    if (lstat(p.host, &s) < 0) return err(-1);
    owner_settle(-1, p.host, &s);
    stat_out(&s, out);
    struct mount m;
    if (world->api < 30 && mount_of(p.guest, &m) && (!strcmp(m.type, "fuse") || !strcmp(m.type, "sdcardfs")) && !strcmp(m.at, p.guest)) out->dev = 0x100 + m.id;  // Android waits for this to change
    return 0;
}
SYS(statx) {
    UNUSED;
    struct when { int64_t sec; uint32_t nsec; int32_t pad; };
    struct linux_statx {
        uint32_t mask, blksize; uint64_t attributes; uint32_t nlink, uid, gid; uint16_t mode, pad; uint64_t ino, size, blocks, known;
        struct when atime, btime, ctime, mtime; uint32_t rdev[2], dev[2]; uint64_t more[14];
    } *o = (void *)e;
    _Static_assert(sizeof(struct linux_statx) == 256, "statx");
    struct linux_stat s;
    long r = sys_newfstatat(t, a, b, (uint64_t)&s, c, 0, 0);
    if (r < 0) return r;
    #define WHEN(x) {x.tv_sec, (uint32_t)x.tv_nsec, 0}
    *o = (struct linux_statx){.mask = 0x7ff, .blksize = (uint32_t)s.blksize, .nlink = s.nlink, .uid = s.uid, .gid = s.gid, .mode = (uint16_t)s.mode, .ino = s.ino, .size = (uint64_t)s.size,
        .blocks = (uint64_t)s.blocks, .atime = WHEN(s.atime), .ctime = WHEN(s.ctime), .mtime = WHEN(s.mtime), .rdev = {(uint32_t)(s.rdev >> 8), (uint32_t)(s.rdev & 0xff)}, .dev = {(uint32_t)(s.dev >> 8), (uint32_t)(s.dev & 0xff)}};
    return 0;
}

// ---- owners, permissions, devices ----------------------------------------------------------------

// The owner of an open file or a path, to change it
static long owner_change(int fd, const char *host, uint32_t uid, uint32_t gid, int64_t mode) {
    struct stat s;
    struct owner o;
    if ((fd >= 0 ? fstat(fd, &s) : lstat(host, &s)) < 0) return err(-1);
    if (S_ISCHR(s.st_mode)) return 0;  // macOS's own device
    owner_settle(fd, host, &s);
    owner_get(&s, &o);
    // Root may, and who has the right for it: CAP_FOWNER or CAP_CHOWN. An owner may do all but give the file away.
    bool may = !me->uid[3] || me->caps >> (mode >= 0 ? 3 : 0) & 1;
    if (!may && !(o.uid == me->uid[3] && (uid == ~0u || uid == o.uid))) return -1;
    if (uid != ~0u) o.uid = uid;
    if (gid != ~0u) o.gid = gid;
    if (mode >= 0) {
        o.mode = (o.mode & S_IFMT) | (mode_t)(mode & 07777);
        mode_t m = owner_mac_mode((mode_t)mode, S_ISDIR(s.st_mode));
        if ((s.st_mode & 0777) != m && !S_ISLNK(s.st_mode) && (fd >= 0 ? fchmod(fd, m) : chmod(host, m)) < 0) return err(-1);
        if (!(s.st_flags & UF_OPAQUE) && (mode_t)(mode & 07777) == m) return 0;
    }
    if (!(s.st_flags & UF_OPAQUE) && mode < 0 && !o.uid && !o.gid) return 0;
    return S_ISSOCK(s.st_mode) || S_ISFIFO(s.st_mode) || S_ISREG(s.st_mode) || S_ISDIR(s.st_mode) || S_ISLNK(s.st_mode) ? err(owner_set(fd, host, &o)) : 0;
}
#define READONLY(p) do { if ((p).image) return -30; } while (0)
static const char *path_only(uint64_t fd) { struct file *f = file_at(fd); return f && f->kind == FILE_PATH ? ((struct place *)f->data)->host : NULL; }
SYS(fchown) {
    UNUSED;
    struct stat what;
    if (!fstat((int)a, &what) && S_ISSOCK(what.st_mode)) return 0;  // who a connection is counted for: nobody asks
    return path_only(a) ? owner_change(-1, path_only(a), (uint32_t)b, (uint32_t)c, -1) : file_at(a) ? 0 : owner_change((int)a, NULL, (uint32_t)b, (uint32_t)c, -1); }
SYS(fchmod) { UNUSED; return path_only(a) ? owner_change(-1, path_only(a), ~0u, ~0u, (int64_t)(b & 07777)) : file_at(a) ? 0 : owner_change((int)a, NULL, ~0u, ~0u, (int64_t)(b & 07777)); }
SYS(fchownat) {
    UNUSED;
    if (!*(const char *)b && e & AT_LINUX_EMPTY_PATH) return sys_fchown(t, a, c, d, 0, 0, 0);
    struct place p;
    struct owner o;
    int r = path_find((int)a, (const char *)b, e & AT_LINUX_NOFOLLOW ? P_NOFOLLOW : 0, &p);
    if (r < 0) return r;
    if (!proc_stat(p.guest, &o) || binder_device(p.guest) >= 0) return 0;
    READONLY(p);
    return owner_change(-1, p.host, (uint32_t)c, (uint32_t)d, -1);
}
SYS(fchmodat) {
    UNUSED;
    struct place p;
    struct owner o;
    int r = path_find((int)a, (const char *)b, 0, &p);
    if (r < 0) return r;
    if (!proc_stat(p.guest, &o) || binder_device(p.guest) >= 0) return 0;
    READONLY(p);
    return owner_change(-1, p.host, ~0u, ~0u, (int64_t)(c & 07777));
}
SYS(mknodat) {
    UNUSED;
    struct place p;
    int r = path_find((int)a, (const char *)b, P_NOFOLLOW, &p);
    if (r < 0) return r;
    READONLY(p);
    mode_t mode = (mode_t)c & ~me->umask;
    if ((c & S_IFMT) == S_IFIFO) {
        if (mkfifo(p.host, owner_mac_mode(mode, false)) < 0) return err(-1);
        owner_new(-1, p.host, mode & 07777, false);
        return 0;
    }
    int fd = open(p.host, O_CREAT | O_EXCL | O_RDWR | O_CLOEXEC, S_ISCHR(c) || S_ISBLK(c) ? 0600 : owner_making(false));
    if (fd < 0) return err(-1);
    if (S_ISCHR(c) || S_ISBLK(c)) {
        uint32_t number = (uint32_t)((d >> 8 & 0xfff) << 8 | (d & 0xff) | (d >> 12 & 0xfff00));
        write(fd, &number, 4);
        struct owner o = {me->uid[3], me->gid[3], mode};
        owner_set(fd, NULL, &o);
    } else {
        owner_new(fd, p.host, mode & 07777, false);
    }
    close(fd);
    return 0;
}

// Attributes keep their Linux names, after a mark of ours.
static long attribute_name(const char *name, char out[256]) {
    if (strlen(name) > 120) return -34;
    snprintf(out, 256, "linux.%s", name);
    return 0;
}
static long label_out(const char *is, void *value, size_t size) {
    size_t n = strlen(is) + 1;
    if (size && size < n) return -34;
    if (size) memcpy(value, is, n);
    return (long)n;
}
static long attribute(uint64_t path, int fd, bool follow, int op, const char *name, void *value, size_t size, int flags) {
    struct place p;
    char full[256];
    const char *file = NULL;
    struct file *special = path ? NULL : file_at((uint64_t)fd);
    bool label = name && !strcmp(name, "security.selinux");
    #define UNLABELED (label ? label_out("u:object_r:unlabeled:s0", value, size) : -61)
    if (special) return op == 0 ? UNLABELED : op == 2 || label ? 0 : -95;
    if (path) {
        struct owner o;
        int r = path_find(AT_LINUX_CWD, (const char *)path, follow ? 0 : P_NOFOLLOW, &p);
        if (r < 0) return r;
        if (!proc_stat(p.guest, &o) || binder_device(p.guest) >= 0) return op == 0 ? UNLABELED : op == 2 || label ? 0 : -95;
        if (op & 1) READONLY(p);
        file = p.host;
    }
    if (op != 2) { long r = attribute_name(name, full); if (r) return r; }
    int no = XATTR_NOFOLLOW;
    switch (op) {
    case 0: {
        long r = err(file ? getxattr(file, full, size ? value : NULL, size, 0, no) : fgetxattr(fd, full, size ? value : NULL, size, 0, 0));
        return r == -61 && label && path && !strncmp(p.guest, "/sys/fs/bpf", 11) ? label_out(selinux_bpf(p.guest + 11, full, sizeof full), value, size) : r == -61 ? UNLABELED : r;
    }
    case 1: flags = (flags & 1 ? XATTR_CREATE : 0) | (flags & 2 ? XATTR_REPLACE : 0);
        return err(file ? setxattr(file, full, value, size, 0, no | flags) : fsetxattr(fd, full, value, size, 0, flags));
    case 3: return err(file ? removexattr(file, full, no) : fremovexattr(fd, full, 0));
    }
    char all[4096];
    ssize_t n = file ? listxattr(file, all, sizeof all, no) : flistxattr(fd, all, sizeof all, 0), used = 0;
    if (n < 0) return err(-1);
    for (char *s = all; s < all + n; s += strlen(s) + 1) {
        if (strncmp(s, "linux.", 6)) continue;
        size_t k = strlen(s + 6) + 1;
        if (size) { if ((size_t)used + k > size) return -34; memcpy((char *)value + used, s + 6, k); }
        used += (ssize_t)k;
    }
    return used;
}
SYS(setxattr) { UNUSED; return attribute(a, -1, true, 1, (void *)b, (void *)c, d, (int)e); }
SYS(lsetxattr) { UNUSED; return attribute(a, -1, false, 1, (void *)b, (void *)c, d, (int)e); }
SYS(fsetxattr) { UNUSED; return attribute(0, (int)a, true, 1, (void *)b, (void *)c, d, (int)e); }
SYS(getxattr) { UNUSED; return attribute(a, -1, true, 0, (void *)b, (void *)c, d, 0); }
SYS(lgetxattr) { UNUSED; return attribute(a, -1, false, 0, (void *)b, (void *)c, d, 0); }
SYS(fgetxattr) { UNUSED; return attribute(0, (int)a, true, 0, (void *)b, (void *)c, d, 0); }
SYS(listxattr) { UNUSED; return attribute(a, -1, true, 2, NULL, (void *)b, c, 0); }
SYS(llistxattr) { UNUSED; return attribute(a, -1, false, 2, NULL, (void *)b, c, 0); }
SYS(flistxattr) { UNUSED; return attribute(0, (int)a, true, 2, NULL, (void *)b, c, 0); }
SYS(removexattr) { UNUSED; return attribute(a, -1, true, 3, (void *)b, NULL, 0, 0); }
SYS(lremovexattr) { UNUSED; return attribute(a, -1, false, 3, (void *)b, NULL, 0, 0); }
SYS(fremovexattr) { UNUSED; return attribute(0, (int)a, true, 3, (void *)b, NULL, 0, 0); }

static long may_access(struct thread *t, int dirfd, const char *path, int want, uint32_t uid, int flags) {
    struct linux_stat s;
    long r = sys_newfstatat(t, (uint64_t)dirfd, (uint64_t)path, (uint64_t)&s, (uint64_t)(flags & AT_LINUX_NOFOLLOW), 0, 0);
    if (r < 0 || !want) return r;
    struct owner o = {s.uid, s.gid, (mode_t)s.mode};
    struct place p;
    if (!owner_allows(&o, uid, want) && (path_find(dirfd, path, 0, &p) || !in_shared_storage(p.host))) return -13;
    if (want & 2 && !path_find(dirfd, path, 0, &p) && p.image) return -30;
    return 0;
}
SYS(faccessat) { UNUSED; return may_access(t, (int)a, (const char *)b, (int)c, me->uid[0], 0); }
SYS(faccessat2) {
    UNUSED;
    if (!*(const char *)b && d & AT_LINUX_EMPTY_PATH) return fcntl((int)a, F_GETFD) < 0 ? -9 : 0;
    return may_access(t, (int)a, (const char *)b, (int)c, d & 0x200 ? me->uid[1] : me->uid[0], (int)d);
}
SYS(readlinkat) {
    UNUSED;
    char out[1024];
    struct place p;
    if (!*(const char *)b) {  // the link that O_PATH | O_NOFOLLOW opened
        char host[1024];
        if (fcntl((int)a, F_GETPATH, host) < 0) return err(-1);
        long n = err(readlink(host, out, sizeof out));
        if (n > 0) memcpy((void *)c, out, (size_t)n < d ? (size_t)n : d);
        return n;
    }
    int r = path_find((int)a, (const char *)b, P_NOFOLLOW, &p);
    if (r < 0) return r;
    long n = proc_readlink(p.guest, out);
    if (n == -1000) n = err(readlink(p.host, out, sizeof out));
    if (n < 0) return n;
    if ((uint64_t)n > d) n = (long)d;
    memcpy((void *)c, out, (size_t)n);
    return n;
}

struct linux_statfs { int64_t type, bsize, blocks, bfree, bavail, files, ffree; int32_t fsid[2]; int64_t namelen, frsize, flags, spare[4]; };
static long statfs_out(const struct statfs *s, const char *guest, struct linux_statfs *o) {
    static const struct { const char *type; int64_t magic; } kinds[] = {{"tmpfs", 0x01021994}, {"proc", 0x9fa0}, {"sysfs", 0x62656572}, {"cgroup2", 0x63677270},
        {"fuse", 0x65735546}, {"bpf", 0xcafe4a11}, {"devpts", 0x1cd1}, {"configfs", 0x62656570}, {"tracefs", 0x74726163}, {"binder", 0x6c6f6f70}, {"selinuxfs", 0xf97cff8c}};
    struct mount m;
    int64_t magic = 0xef53;
    bool readonly = world->booted, mounted = mount_of(guest, &m);
    if (mounted) readonly = m.image;
    for (size_t i = 0; mounted && i < sizeof kinds / sizeof *kinds; i++) if (!strcmp(m.type, kinds[i].type)) magic = kinds[i].magic;
    *o = (struct linux_statfs){.type = magic, .bsize = 4096, .blocks = (int64_t)(s->f_blocks * (s->f_bsize / 4096)), .bfree = (int64_t)(s->f_bfree * (s->f_bsize / 4096)),
        .bavail = (int64_t)(s->f_bavail * (s->f_bsize / 4096)), .files = (int64_t)s->f_files, .ffree = (int64_t)s->f_ffree,
        .fsid = {s->f_fsid.val[0], mounted ? (int)m.id : s->f_fsid.val[1]}, .namelen = 255, .frsize = 4096, .flags = 0x20 | readonly};
    // Android's own files are a full partition of 4 GB, as on phones: up to Android 14, Settings adds its size to that of /data.
    if (world->booted && !mounted) o->blocks = 1 << 20, o->bfree = o->bavail = 0;
    return 0;
}
SYS(fstatfs) {
    UNUSED;
    struct statfs s;
    char guest[1024];
    if (file_at(a)) return statfs("/", &s), statfs_out(&s, file_at(a)->kind == FILE_FOLDER ? folder_path(file_at(a)) : "/", (void *)b);
    if (fstatfs((int)a, &s) < 0) return err(-1);
    if (path_of_fd((int)a, guest) < 0) *guest = 0;
    return statfs_out(&s, guest, (void *)b);
}
SYS(statfs) {
    UNUSED;
    struct place p;
    struct statfs s;
    int r = path_find(AT_LINUX_CWD, (const char *)a, 0, &p);
    if (r < 0) return r;
    return statfs(p.host, &s) < 0 ? err(-1) : statfs_out(&s, p.guest, (void *)b);
}

// ---- changing the file tree --------------------------------------------------------------

#define HOST(var, fd, path, flags) char var[1024]; do { struct place p_; int r_ = path_find((int)(fd), (const char *)(path), flags, &p_); if (r_ < 0) return r_; \
    if (p_.image && lstat(p_.host, &(struct stat){0}) == 0) return -30; strlcpy(var, p_.host, sizeof var); } while (0)
#define HOST_NEW(var, fd, path) char var[1024]; do { struct place p_; int r_ = path_find((int)(fd), (const char *)(path), P_NOFOLLOW, &p_); if (r_ < 0) return r_; \
    if (p_.image) return lstat(p_.host, &(struct stat){0}) == 0 ? -17 : -30; if ((r_ = may_change_folder(p_.host)) < 0 && lstat(p_.host, &(struct stat){0})) return r_; strlcpy(var, p_.host, sizeof var); } while (0)

SYS(mkdirat) {
    UNUSED;
    HOST_NEW(h, a, b);
    mode_t mode = (mode_t)c & 01777 & ~me->umask;
    size_t n = strlen(h);
    while (n > 1 && h[n - 1] == '/') h[--n] = 0;
    if (mkdir(h, owner_making(true)) < 0) return err(-1);
    owner_new(-1, h, mode, true);
    return 0;
}
SYS(unlinkat) {
    UNUSED;
    HOST(h, a, b, P_NOFOLLOW);
    int no = may_change_folder(h);
    if (no < 0) return lstat(h, &(struct stat){0}) ? err(-1) : no;
    if (c & AT_LINUX_REMOVEDIR) return err(rmdir(h));
    struct stat s;
    long r = err(unlink(h));
    return r == -1 && !lstat(h, &s) && S_ISDIR(s.st_mode) ? -21 : r;  // Linux says EISDIR
}
SYS(symlinkat) {
    UNUSED;
    HOST_NEW(h, b, c);
    if (symlink((const char *)a, h) < 0) {
        if (errno != EEXIST || !me->own_mounts) return err(-1);
        // Android fills a folder it believes to have mounted, and so to be empty (see unshare). Fine if it leads there already.
        struct place there, wanted;
        return !path_find((int)b, (const char *)c, 0, &there) && !path_find((int)b, (const char *)a, 0, &wanted) && !strcmp(there.host, wanted.host) ? 0 : -17;
    }
    if (me->uid[3]) owner_new(-1, h, 0777, false);
    return 0;
}
SYS(linkat) {
    UNUSED;
    HOST_NEW(to, c, d);
    if (e & AT_LINUX_EMPTY_PATH || !strncmp((const char *)b, "/proc/self/fd/", 14)) {  // another name for an open file: how Android keeps its reports
        char open_file[1024];
        struct stat s;
        int fd = e & AT_LINUX_EMPTY_PATH ? (int)a : atoi((const char *)b + 14);
        if (fstat(fd, &s) < 0 || !S_ISREG(s.st_mode)) return -18;
        if (!s.st_nlink) return err(fclonefileat(fd, AT_FDCWD, to, 0));  // a file without a name
        if (fcntl(fd, F_GETPATH, open_file) < 0) return -18;
        return err(link(open_file, to));
    }
    HOST(from, a, b, P_NOFOLLOW);
    return err(link(from, to));
}
SYS(renameat2) {
    UNUSED;
    HOST(from, a, b, P_NOFOLLOW);
    HOST(to, c, d, P_NOFOLLOW);
    if (e & ~3ull) return -22;
    int no = may_change_folder(from);
    if (no >= 0) no = may_change_folder(to);
    if (no < 0) return no;
    return err(renamex_np(from, to, (e & 1 ? RENAME_EXCL : 0) | (e & 2 ? RENAME_SWAP : 0)));
}
SYS(renameat) { UNUSED; return sys_renameat2(t, a, b, c, d, 0, 0); }
SYS(truncate) { UNUSED; HOST(h, AT_LINUX_CWD, a, 0); return err(truncate(h, (off_t)b)); }
SYS(utimensat) {
    UNUSED;
    struct timespec ts[2] = {{0, UTIME_NOW}, {0, UTIME_NOW}};
    if (c) {
        memcpy(ts, (void *)c, sizeof ts);
        for (int i = 0; i < 2; i++) {
            if (ts[i].tv_nsec == 0x3fffffff) ts[i].tv_nsec = UTIME_NOW;
            if (ts[i].tv_nsec == 0x3ffffffe) ts[i].tv_nsec = UTIME_OMIT;
        }
    }
    // macOS moves the creation time to before the new time, and that is where we keep the owner.
    struct stat s;
    struct owner o;
    if (!b) {
        if (file_at(a)) return 0;
        bool keep = !fstat((int)a, &s) && s.st_flags & UF_OPAQUE;
        if (keep) owner_get(&s, &o);
        long r = err(futimens((int)a, ts));
        if (keep) owner_set((int)a, NULL, &o);
        return r;
    }
    struct place p;
    int found = path_find((int)a, (const char *)b, d & AT_LINUX_NOFOLLOW ? P_NOFOLLOW : 0, &p);
    if (found < 0) return found;
    if (!proc_stat(p.guest, &o)) return 0;
    if (p.image) return -30;
    bool keep = !lstat(p.host, &s) && s.st_flags & UF_OPAQUE;
    if (keep) owner_get(&s, &o);
    long r = err(utimensat(AT_FDCWD, p.host, ts, AT_SYMLINK_NOFOLLOW));
    if (keep) owner_set(-1, p.host, &o);
    return r;
}
SYS(getcwd) {
    UNUSED;
    size_t n = strlen(path_cwd()) + 1;
    if (n > b) return -34;
    memcpy((void *)a, path_cwd(), n);
    return (long)n;
}
SYS(chdir) {
    UNUSED;
    struct place p;
    int r = path_find(AT_LINUX_CWD, (const char *)a, 0, &p);
    return r < 0 ? r : path_chdir(p.guest, p.host);
}
SYS(fchdir) {
    UNUSED;
    char guest[1024];
    struct place p;
    int r = path_of_fd((int)a, guest);
    if (r < 0 || (r = path_find(AT_LINUX_CWD, guest, 0, &p)) < 0) return r;
    return path_chdir(p.guest, p.host);
}

// ---- terminals ---------------------------------------------------------------------------

struct linux_termios { uint32_t iflag, oflag, cflag, lflag; uint8_t line, cc[19]; };
struct bits { uint32_t linux_bit; tcflag_t mac_bit; };
static const struct bits iflags[] = {{1, IGNBRK}, {2, BRKINT}, {4, IGNPAR}, {8, PARMRK}, {16, INPCK}, {32, ISTRIP}, {64, INLCR},
    {128, IGNCR}, {256, ICRNL}, {1024, IXON}, {2048, IXANY}, {4096, IXOFF}, {8192, IMAXBEL}, {16384, IUTF8}};
static const struct bits oflags[] = {{1, OPOST}, {4, ONLCR}, {8, OCRNL}, {16, ONOCR}, {32, ONLRET}};
static const struct bits cflags[] = {{0x30, CS8}, {0x40, CSTOPB}, {0x80, CREAD}, {0x100, PARENB}, {0x200, PARODD}, {0x400, HUPCL}, {0x800, CLOCAL}};
static const struct bits lflags[] = {{1, ISIG}, {2, ICANON}, {8, ECHO}, {16, ECHOE}, {32, ECHOK}, {64, ECHONL}, {128, NOFLSH},
    {256, TOSTOP}, {512, ECHOCTL}, {1024, ECHOPRT}, {2048, ECHOKE}, {4096, FLUSHO}, {16384, PENDIN}, {32768, IEXTEN}};
static const int8_t cc_map[17] = {VINTR, VQUIT, VERASE, VKILL, VEOF, VTIME, VMIN, -1, VSTART, VSTOP, VSUSP, VEOL, VREPRINT, VDISCARD, VWERASE, VLNEXT, VEOL2};
#define TO_LINUX(v, map) ({ uint32_t o_ = 0; for (size_t i_ = 0; i_ < sizeof map / sizeof *map; i_++) if (((v) & map[i_].mac_bit) == map[i_].mac_bit) o_ |= map[i_].linux_bit; o_; })
#define TO_MAC(old, v, map) ({ tcflag_t o_ = (old); for (size_t i_ = 0; i_ < sizeof map / sizeof *map; i_++) { o_ &= ~map[i_].mac_bit; if (((v) & map[i_].linux_bit) == map[i_].linux_bit) o_ |= map[i_].mac_bit; } o_; })

// Memory to share with devices, which the codecs work with. There are no devices, so it's like a memfd.
static long media_memory(uint64_t len, bool cloexec) {
    if (!len || len > 1ull << 32) return -22;
    int memory = temp_file(NULL, 0);
    if (memory < 0) return memory;
    if (ftruncate(memory, (off_t)((len + 4095) & ~4095ull)) < 0) { long r = err(-1); close(memory); return r; }
    if (!cloexec) fcntl(memory, F_SETFD, 0);
    return memory;
}

SYS(ioctl) {
    UNUSED;
    int fd = (int)a;
    struct file *s = file_at(a);
    if (s && s->kind == FILE_BINDER) return binder_ioctl(t, fd, s, (uint32_t)b, c);
    if ((b >> 8 & 0xff) == 'E') { long r = input_ioctl(fd, (uint32_t)b, c); if (r != -1000) return r; }
    if (b >> 8 == 0x89) { long r = net_ioctl((uint32_t)b, c); if (r != -1000) return r; }
    if ((b >> 8 & 0xff) == 0x77) return ashmem_ioctl(fd, (uint32_t)b, c);
    if (s) { long r = special_ioctl(fd, s, (uint32_t)b, c); if (r != -1000) return r; }
    struct termios m;
    struct linux_termios *l = (void *)c;
    switch (b) {
    case 0x5401:
        if (tcgetattr(fd, &m) < 0) return -25;
        *l = (struct linux_termios){TO_LINUX(m.c_iflag, iflags), TO_LINUX(m.c_oflag, oflags), 15 | TO_LINUX(m.c_cflag, cflags), TO_LINUX(m.c_lflag, lflags), 0, {0}};
        for (int i = 0; i < 17; i++) if (cc_map[i] >= 0) l->cc[i] = m.c_cc[cc_map[i]];
        return 0;
    case 0x5402: case 0x5403: case 0x5404:
        if (tcgetattr(fd, &m) < 0) return -25;
        m.c_iflag = TO_MAC(m.c_iflag, l->iflag, iflags);
        m.c_oflag = TO_MAC(m.c_oflag, l->oflag, oflags);
        m.c_cflag = TO_MAC(m.c_cflag, l->cflag, cflags);
        m.c_lflag = TO_MAC(m.c_lflag, l->lflag, lflags);
        for (int i = 0; i < 17; i++) if (cc_map[i] >= 0) m.c_cc[cc_map[i]] = l->cc[i];
        return err(tcsetattr(fd, b == 0x5402 ? TCSANOW : b == 0x5403 ? TCSADRAIN : TCSAFLUSH, &m));
    case 0x5413: return err(ioctl(fd, TIOCGWINSZ, c));
    case 0x5414: return err(ioctl(fd, TIOCSWINSZ, c));
    case 0x540f: { pid_t p = tcgetpgrp(fd); if (p < 0) return err(-1); *(int *)c = p; return 0; }
    case 0x5410: return err(tcsetpgrp(fd, *(int *)c));
    case 0x80045430: {  // a new terminal's number
        char name[128];
        if (ioctl(fd, TIOCPTYGNAME, name) < 0) return -25;
        *(int *)c = atoi(name + strlen("/dev/ttys"));
        return 0;
    }
    case 0x80045200: *(int *)c = 256; return 0;  // how much randomness there is
    case 0x40045431: return ioctl(fd, TIOCPTYGRANT) < 0 || ioctl(fd, TIOCPTYUNLK) < 0 ? err(-1) : 0;
    case 0x540e: return err(ioctl(fd, TIOCSCTTY, 0));
    case 0x5411: { int n = 0; socklen_t size = sizeof n; if (getsockopt(fd, SOL_SOCKET, SO_NWRITE, &n, &size) < 0 && ioctl(fd, TIOCOUTQ, &n) < 0) return -25; *(int *)c = n; return 0; }  // not sent yet
    case 0x541b: if (s && s->kind == FILE_PACKET) { *(int *)c = (int)packet_waiting(fd); return 0; } return err(ioctl(fd, FIONREAD, c));
    case 0x5421: if (s && s->kind != FILE_EVENT && s->kind != FILE_PACKET && s->kind != FILE_NETLINK && s->kind != FILE_FUSE && s->kind != FILE_BLUETOOTH) { s->nonblock = *(int *)c != 0; return 0; } return err(ioctl(fd, FIONBIO, c));
    case 0xc0184800: {  // DMA_HEAP_IOCTL_ALLOC
        struct { uint64_t len; uint32_t fd, fd_flags; uint64_t heap_flags; } *h = (void *)c;
        long memory = media_memory(h->len, h->fd_flags & 02000000);
        if (memory < 0) return memory;
        h->fd = (uint32_t)memory;
        return 0;
    }
    case 0xc0184900: {  // ION_IOC_ALLOC, the same up to Android 11
        struct { uint64_t len; uint32_t heaps, flags, fd, unused; } *h = (void *)c;
        long memory = media_memory(h->len, true);
        if (memory < 0) return memory;
        h->fd = (uint32_t)memory;
        return 0;
    }
    case 0x40086200: case 0x40046201: case 0x40086201: return fcntl(fd, F_GETFD) < 0 ? -9 : 0;  // DMA_BUF: sync, and its name
    // Attributes of files: vold gives each app's folder on shared storage a project number, to count its size by. There
    // are no quotas here, so nothing is kept.
    case 0x801c581f: memset((void *)c, 0, 28); return fcntl(fd, F_GETFD) < 0 ? -9 : 0;  // FS_IOC_FSGETXATTR
    case 0x80086601: *(uint32_t *)c = 0; return fcntl(fd, F_GETFD) < 0 ? -9 : 0;        // FS_IOC_GETFLAGS
    case 0x401c5820: case 0x40086602: return fcntl(fd, F_GETFD) < 0 ? -9 : 0;
    case 0x5450: return err(fcntl(fd, F_SETFD, 0));
    case 0x5451: return err(fcntl(fd, F_SETFD, FD_CLOEXEC));
    }
    return -25;
}
