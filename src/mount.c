// Mounting. A mount is a line in the shared world: from here on, this Android path shows that macOS folder,
// or another Android path. Disk images aren't read: `boot` was given their contents as folders.
#include <errno.h>
#include <fcntl.h>
#include <removefile.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/event.h>
#include <sys/param.h>
#include <sys/stat.h>
#include <unistd.h>
#include "world.h"

#define MS_RDONLY 1
#define MS_REMOUNT 32
#define MS_BIND 4096
#define MS_MOVE 8192
#define MS_KINDS (1 << 17 | 1 << 18 | 1 << 19 | 1 << 20)  // shared, private, slave, unbindable

// ---- loop devices --------------------------------------------------------------------------------

struct loop { int number; };
static void loop_note(int number, char out[1100]) { snprintf(out, 1100, "%s/loop/%d", opt.run, number); }
// Android's apexd reads this when it is started again, to see which packages are there. Without it Android itself can't
// start again after a crash.
static void loop_backing(int number, const char *host) {
    char path[1200], guest[1024];
    snprintf(path, sizeof path, "%s/sys/block/loop%d/loop", opt.run, number);
    if (host) mkdir(path, 0755);
    strlcat(path, "/backing_file", sizeof path);
    FILE *f = host && path_guest(host, guest) > 0 ? fopen(path, "we") : NULL;
    if (!f) { unlink(path); return; }
    fprintf(f, "%s\n", guest);
    fclose(f);
}

long special_open(uint32_t number, uint64_t flags) {
    if (number == 0xae5) return fuse_open(flags);
    int fd = kqueue();
    if (fd < 0) return err(-1);
    struct loop *l = keep_new(sizeof *l);
    l->number = number == 0xaed ? -1 : (int)(number & 0xff);
    return file_add(fd, FILE_LOOP, flags, l) ? fd : -24;
}

struct loop_info { uint64_t device, inode, rdevice, offset, size; uint32_t number, crypt, key_size, flags; uint8_t file[64], crypt_name[64], key[32]; uint64_t init[2]; };
struct loop_config { uint32_t fd, block_size; struct loop_info info; uint64_t reserved[8]; };

static long loop_set(int number, int fd) {
    char host[MAXPATHLEN], note_[1100];
    if (fcntl(fd, F_GETPATH, host) < 0) return err(-1);
    loop_note(number, note_);
    int out = open(note_, O_CREAT | O_TRUNC | O_WRONLY | O_CLOEXEC, 0600);
    if (out < 0) return err(-1);
    write(out, host, strlen(host));
    close(out);
    loop_backing(number, host);
    return 0;
}

long special_ioctl(int fd, struct file *f, uint32_t cmd, uint64_t arg) {
    if (f->kind != FILE_LOOP) return -1000;
    int number = ((struct loop *)f->data)->number;
    char note_[1100];
    loop_note(number, note_);
    switch (cmd) {
    case 0x4c82:  // LOOP_CTL_GET_FREE
        for (int i = 0; i < 256; i++) { loop_note(i, note_); if (access(note_, F_OK)) return i; }
        return -28;
    case 0x4c80: return (long)arg;  // LOOP_CTL_ADD
    case 0x4c81: return (long)arg;
    case 0x4c00: return loop_set(number, (int)arg);
    case 0x4c0a: return loop_set(number, (int)((struct loop_config *)arg)->fd);
    case 0x4c01: loop_backing(number, NULL); return err(unlink(note_));
    case 0x4c04: return access(note_, F_OK) ? -6 : 0;
    case 0x4c05: {
        if (access(note_, F_OK)) return -6;
        struct loop_info *i = (void *)arg;
        memset(i, 0, sizeof *i);
        i->number = (uint32_t)number;
        return 0;
    }
    case 0x4c06: case 0x4c07: case 0x4c08: case 0x4c09: return 0;  // capacity, change, direct io, block size
    case 0x1260: case 0x80081272: *(uint64_t *)arg = 64 << 20; return 0;  // the size
    case 0x1261: case 0x1263: case 0x125d: case 0x125e: return 0;
    case 0x1268: *(int *)arg = 512; return 0;
    }
    return -25;
}

// The image in a loop device is an apex; its contents are in the folder of that name.
static bool apex_folder(const char *at, char out[1024]) {
    const char *name = strrchr(at, '/') + 1;
    int n = (int)strcspn(name, "@");
    snprintf(out, 1024, "%s/%.*s", world->image, n, name);
    return !access(out, F_OK);
}

// ---- mount and umount ------------------------------------------------------------------------------

SYS(mount) {
    UNUSED;
    const char *from = (const char *)a, *type = (const char *)c, *options = (const char *)e;
    struct place at;
    int r = path_find(-100, (const char *)b, 0, &at);
    if (r < 0) return r;
    if (me->trace) note("mount %s on %s, %s, flags %#llx, %s", from ? from : "", at.guest, type ? type : "", d, options ? options : "");
    if (me->uid[1]) return -1;
    if (me->own_mounts) return 0;  // see unshare
    if (d & MS_REMOUNT || (d & MS_KINDS && !(d & MS_BIND))) return 0;
    struct stat s;
    if (lstat(at.host, &s) < 0) return err(-1);
    struct mount m = {0};
    strlcpy(m.at, at.canon, sizeof m.at);
    if (d & (MS_BIND | MS_MOVE)) {
        struct place source;
        if ((r = path_find(-100, from, 0, &source)) < 0) return r;
        if (lstat(source.host, &s) < 0) return err(-1);
        if (!strcmp(source.guest, at.guest) || !strcmp(source.canon, at.canon)) return 0;  // itself, maybe seen through another mount
        size_t n = strlen(source.guest);
        if (!strncmp(at.guest, source.guest, n) && at.guest[n] == '/') return 0;  // inside itself
        n = strlen(at.guest);
        if (!strncmp(source.guest, at.guest, n) && source.guest[n] == '/') {  // from below, where the mount itself will hide it
            strlcpy(m.from, source.host, sizeof m.from);
            m.image = source.image;
            return mount_add(&m);
        }
        n = strlen(source.guest);
        if (strlen(source.canon) >= sizeof m.from) return -36;
        m.bind = true;
        strlcpy(m.from, source.canon, sizeof m.from);
        struct mount below;
        if (mount_of(source.guest, &below) && !strcmp(below.type, "sdcardfs")) strlcpy(m.type, below.type, sizeof m.type);
        r = mount_add(&m);
        if (!r && d & MS_MOVE) mount_remove(source.canon, true);
        return r;
    }
    if (!type) return -22;
    strlcpy(m.type, type, sizeof m.type);
    if (from) strlcpy(m.device, from, sizeof m.device);
    if (options) strlcpy(m.options, options, sizeof m.options);
    if (!strcmp(type, "proc") || !strcmp(type, "sysfs") || !strcmp(type, "devpts") || !strcmp(type, "binder") || !strcmp(type, "selinuxfs"))
        return strcmp(type, "selinuxfs") ? 0 : -19;  // these are always there, or never
    if (!strcmp(type, "ext4") || !strcmp(type, "erofs") || !strcmp(type, "f2fs")) {
        if (!strncmp(at.guest, "/apex/", 6) || !strncmp(at.guest, "/bootstrap-apex/", 16)) {
            if (!apex_folder(at.guest, m.from)) return -2;
            m.image = true;
            r = mount_add(&m);
            size_t n = strlen(CONSCRYPT);
            if (r || strncmp(at.guest, CONSCRYPT, n) || (at.guest[n] && at.guest[n] != '@')) return r;
            snprintf(m.from, sizeof m.from, "%s/cacerts", opt.run);  // see trust() in boot.c
            if (access(m.from, F_OK) || strlcat(m.at, "/cacerts", sizeof m.at) >= sizeof m.at) return 0;
            strlcpy(m.type, "tmpfs", sizeof m.type);
            strlcpy(m.device, "tmpfs", sizeof m.device);
            return mount_add(&m);
        }
        return -6;
    }
    if (!strcmp(type, "fuse")) {
        // Shared storage. Android's daemon would only pass everything on to this folder, so it is shown directly. The
        // daemon runs all the same: Android waits until it has answered the kernel's hello, and asks it other things.
        const char *end = strrchr(at.guest, '/'), *fd = options ? strstr(options, "fd=") : NULL;
        if (!end || strcmp(end, "/emulated") || !fd) return -19;
        m.bind = true;
        strlcpy(m.from, "/data/media", sizeof m.from);
        if (!(r = mount_add(&m))) fuse_hello(atoi(fd + 3));
        return r;
    }
    if (!strcmp(type, "sdcardfs")) {  // the same in Android 10, by a file system of the kernel's
        m.bind = true;
        strlcpy(m.from, "/data/media", sizeof m.from);
        return mount_add(&m);
    }
    bool known = !strcmp(type, "tmpfs") || !strcmp(type, "cgroup2") || !strcmp(type, "configfs") || !strcmp(type, "tracefs") || !strcmp(type, "debugfs") || !strcmp(type, "bpf")
        || !strcmp(type, "pstore") || !strcmp(type, "fusectl") || !strcmp(type, "functionfs") || !strcmp(type, "ramfs");
    if (!strcmp(type, "cgroup") || !strcmp(type, "cpuset")) return 0;  // old style: proc.c plays along in these folders
    if (!known) return -19;
    snprintf(m.from, sizeof m.from, "%s/tmp/%u", opt.run, atomic_fetch_add(&world->next_id, 1));
    if (mkdir(m.from, 0755) < 0) return err(-1);
    struct owner o = {0, 0, 01777 | S_IFDIR};
    const char *mode = options ? strstr(options, "mode=") : NULL, *uid = options ? strstr(options, "uid=") : NULL, *gid = options ? strstr(options, "gid=") : NULL;
    if (mode) o.mode = (mode_t)strtoul(mode + 5, NULL, 8) | S_IFDIR;
    if (uid) o.uid = (uint32_t)atoi(uid + 4);
    if (gid) o.gid = (uint32_t)atoi(gid + 4);
    owner_set(-1, m.from, &o);
    return mount_add(&m);
}

SYS(umount2) {
    UNUSED;
    struct place at;
    int r = path_find(-100, (const char *)a, b & 8 ? P_NOFOLLOW : 0, &at);
    if (r < 0) return r;
    if (me->trace) note("umount %s", at.guest);
    if (me->uid[1]) return -1;
    if (me->own_mounts) return 0;
    r = mount_remove(at.guest, b & 2);  // at.canon is already what a bind mount shows
    return r == -22 ? mount_remove(at.canon, b & 2) : r;
}

// Private mounts. Android hides parts of the storage from each app this way. That isn't needed for things to work,
// so a process that asks for its own view keeps seeing everybody's, and what it mounts there is ignored. init
// and other services also ask, but mean the mounts to be seen.
SYS(unshare) { UNUSED; 
    if (a & 0x20000 && strstr(me->exe, "/app_process")) me->own_mounts = true;
    else if (a & 0x20000 && getpid() == world->init) mount_views_split();
    return 0;
}
SYS(setns) {
    UNUSED;
    char text[16] = "";  // what /proc/PID/ns/mnt says
    if (pread((int)a, text, sizeof text - 1, 0) <= 0) return 0;
    me->ns = atoi(text);
    if (strstr(text, "own")) me->own_mounts = true;
    return 0;
}
SYS(chroot) { UNUSED; return -1; }
SYS(pivot_root) { UNUSED; return -1; }
