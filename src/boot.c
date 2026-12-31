// droidcrate-engine boot: starts Android's own init as process 1 and stays until Android is gone.
//
// An instance is a folder. `data` in it is Android's /data and is kept. `run` holds what a real machine would
// have in memory: /dev, /sys, sockets, and the file that all processes share. It is made anew for each start.
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <copyfile.h>
#include <removefile.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/param.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include "input.h"
#include "world.h"

#define LOOPS 48  // loop devices: one for each apex, and some to spare
static char instance[700];

__attribute__((format(printf, 1, 2))) static const char *in_run(const char *f, ...) {
    static char path[4][1100];
    static int k;
    char *p = path[k++ & 3];
    size_t n = strlcpy(p, opt.run, 1100);
    p[n++] = '/';
    va_list l;
    va_start(l, f);
    vsnprintf(p + n, 1100 - n, f, l);
    va_end(l);
    return p;
}
static void folder(const char *path, uint32_t uid, uint32_t gid, mode_t mode) {
    struct owner o = {uid, gid, mode | S_IFDIR};
    if (mkdir(path, 0700) < 0 && errno != EEXIST) die("can't make %s: %s", path, strerror(errno));
    owner_set(-1, path, &o);
}
static void file(const char *path, const char *text, mode_t mode) {
    char parent[1100];
    for (size_t i = strlen(opt.run) + 1; path[i]; i++) if (path[i] == '/') {
        snprintf(parent, sizeof parent, "%.*s", (int)i, path);
        mkdir(parent, 0755);
    }
    int fd = open(path, O_CREAT | O_TRUNC | O_WRONLY | O_CLOEXEC, 0644);
    if (fd < 0) die("can't write %s: %s", path, strerror(errno));
    write(fd, text, strlen(text));
    struct owner o = {0, 0, mode | S_IFREG};
    owner_set(fd, path, &o);
    close(fd);
}
static void device(const char *path, uint32_t major, uint32_t minor, mode_t mode) {
    uint32_t number = major << 8 | minor;
    struct owner o = {0, 0, mode};
    int fd = open(path, O_CREAT | O_TRUNC | O_WRONLY | O_CLOEXEC, 0600);
    if (fd < 0) die("can't make %s: %s", path, strerror(errno));
    write(fd, &number, 4);
    owner_set(fd, path, &o);
    close(fd);
}
static void mounted(const char *at, const char *from, const char *type, const char *device_) {
    struct mount m = {0};
    strlcpy(m.at, at, sizeof m.at);
    strlcpy(m.from, from, sizeof m.from);
    strlcpy(m.type, type, sizeof m.type);
    strlcpy(m.device, device_, sizeof m.device);
    mount_add(&m);
}

// Android's network has fixed addresses. It reads them from such a file, which our init.droidcrate.rc copies to where
// it expects it. From the boot line come name servers (androidboot.droidcrate_dns=A,B) and a proxy (droidcrate_proxy=HOST:PORT,
// droidcrate_proxy_exclude=A,B or droidcrate_pac=URL).
static void number(char **o, uint32_t v) { v = htonl(v); memcpy(*o, &v, 4); *o += 4; }
static void text(char **o, const char *s) { size_t n = strlen(s); *(*o)++ = 0; *(*o)++ = (char)n; memcpy(*o, s, n); *o += n; }
static const char *option(const char *cmdline, const char *name, char out[256]) {
    char key[60];
    snprintf(key, sizeof key, "androidboot.droidcrate_%s=", name);
    const char *at = strstr(cmdline, key);
    if (!at) return NULL;
    at += strlen(key);
    size_t n = strcspn(at, " \n");
    if (!n || n > 255) return NULL;
    memcpy(out, at, n);
    out[n] = 0;
    return out;
}
static void fill_ipconfig(const char *cmdline) {
    char out[2048], value[256], *o = out;
    bool names = world->api >= 28;  // before that, networks had numbers, and there was only one with a cable
    number(&o, names ? 3 : 2);
    text(&o, "ipAssignment"); text(&o, "STATIC");
    text(&o, "linkAddress"); text(&o, "10.0.2.2"); number(&o, 24);
    text(&o, "gateway");
    number(&o, 1); text(&o, "0.0.0.0"); number(&o, 0);  // to everywhere. The other versions know that by themselves, 12 crashes.
    number(&o, 1); text(&o, "10.0.2.1");
    if (!option(cmdline, "dns", value)) strlcpy(value, "10.0.2.3", sizeof value);  // see names.c
    for (char *rest = value, *one; (one = strsep(&rest, ","));) if (*one) { text(&o, "dns"); text(&o, one); }
    text(&o, "proxySettings");
    if (option(cmdline, "pac", value)) { text(&o, "PAC"); text(&o, "proxyPac"); text(&o, value); }
    else if (option(cmdline, "proxy", value) && strrchr(value, ':')) {
        char *port = strrchr(value, ':');
        *port++ = 0;
        text(&o, "STATIC");
        text(&o, "proxyHost"); text(&o, value);
        text(&o, "proxyPort"); number(&o, (uint32_t)atoi(port));
        if (option(cmdline, "proxy_exclude", value)) { text(&o, "exclusionList"); text(&o, value); }
    } else text(&o, "NONE");
    text(&o, "id");
    if (names) text(&o, "eth0"); else number(&o, 0);
    text(&o, "eos");
    const char *path = in_run("dev/droidcrate/ipconfig.txt");
    file(path, "", 0644);
    int fd = open(path, O_WRONLY | O_CLOEXEC);
    write(fd, out, (size_t)(o - out));
    close(fd);
}

static void fill_dev(const char *cmdline) {
    static const struct { const char *name; uint32_t major, minor; mode_t mode; } nodes[] = {
        {"null", 1, 3, 0666}, {"zero", 1, 5, 0666}, {"full", 1, 7, 0666}, {"random", 1, 8, 0666}, {"urandom", 1, 9, 0666}, {"kmsg", 1, 11, 0644}, {"kmsg_debug", 1, 11, 0622},
        {"tty", 5, 0, 0666}, {"ptmx", 5, 2, 0666}, {"fuse", 10, 229, 0666}, {"loop-control", 10, 237, 0660}, {"hw_random", 10, 183, 0660},
    };
    folder(in_run("dev"), 0, 0, 0755);
    for (size_t i = 0; i < sizeof nodes / sizeof *nodes; i++) device(in_run("dev/%s", nodes[i].name), nodes[i].major, nodes[i].minor, nodes[i].mode | S_IFCHR);
    static const char *const folders[] = {"block", "pts", "socket", "binderfs", "shm", "input", "dm-user", "dma_heap", "fscklogs", "cpuset", "cpuctl", "blkio", "memcg", "stune"};
    for (size_t i = 0; i < sizeof folders / sizeof *folders; i++) folder(in_run("dev/%s", folders[i]), 0, i == 8 ? 1000 : 0, i == 8 ? 0770 : 0755);
    folder(in_run("dev/droidcrate"), 1000, 1003, 0755);  // where the display driver makes its socket
    fill_ipconfig(cmdline);
    for (uint32_t i = 0; i < LOOPS; i++) device(in_run("dev/block/loop%u", i), 7, i, 0600 | S_IFBLK);
    for (uint32_t i = 0; i < INPUT_DEVICES; i++) {
        const char *at = in_run("dev/input/event%u", i);
        device(at, 13, 64 + i, 0660 | S_IFCHR);
        owner_set(-1, at, &(struct owner){0, 1004, 0660 | S_IFCHR});
    }
    input_create();
    device(in_run("dev/dma_heap/system"), 249, 0, 0444 | S_IFCHR);
    if (world->api < 34) {  // later ones do without; the web view of these insists
        device(in_run("dev/ashmem"), 10, 58, 0666 | S_IFCHR);
        device(in_run("dev/ashmem%s", world->boot_id), 10, 58, 0666 | S_IFCHR);
    }
    if (world->api == 29 || world->api == 30) device(in_run("dev/ion"), 10, 57, 0664 | S_IFCHR);
    if (world->api < 29) device(in_run("dev/xt_qtaguid"), 10, 59, 0644 | S_IFCHR);
    camera_create();
    static const char *const names[] = {"binder", "hwbinder", "vndbinder"};
    for (int i = 0; i < 3; i++) device(in_run("dev/binderfs/%s", names[i]), 235, (uint32_t)i + 1, 0666 | S_IFCHR);
}

// Settings of the kernel that Android reads or writes. Writing changes the file and nothing else.
static void fill_proc_sys(const char *cmdline) {
    static const char *const zero[] = {
        "sys/kernel/sched_schedstats", "sys/kernel/panic_on_oops", "sys/kernel/hung_task_timeout_secs", "sys/kernel/randomize_va_space", "sys/kernel/kptr_restrict",
        "sys/kernel/dmesg_restrict", "sys/kernel/perf_event_paranoid", "sys/kernel/perf_event_max_sample_rate", "sys/kernel/perf_cpu_time_max_percent", "sys/kernel/perf_event_mlock_kb",
        "sys/kernel/sched_rt_runtime_us", "sys/kernel/sched_child_runs_first", "sys/kernel/sysrq", "sys/kernel/domainname", "sys/kernel/hostname", "sys/kernel/unprivileged_bpf_disabled",
        "sys/kernel/modprobe", "sys/kernel/panic", "sys/kernel/core_pattern", "sys/kernel/core_pipe_limit",
        "sys/vm/mmap_min_addr", "sys/vm/page-cluster", "sys/vm/drop_caches", "sys/vm/compact_memory", "sys/vm/dirty_background_ratio", "sys/vm/dirty_expire_centisecs", "sys/vm/dirty_writeback_centisecs",
        "sys/vm/min_free_kbytes", "sys/vm/extra_free_kbytes", "sys/vm/watermark_scale_factor", "sys/vm/watermark_boost_factor", "sys/vm/swappiness", "sys/vm/overcommit_ratio", "sys/vm/panic_on_oom",
        "sys/fs/protected_hardlinks", "sys/fs/protected_symlinks", "sys/fs/suid_dumpable", "sys/fs/verity/require_signatures",
        "sys/net/core/xfrm_acq_expires", "sys/net/core/bpf_jit_enable", "sys/net/core/bpf_jit_kallsyms", "sys/net/core/rmem_max", "sys/net/core/wmem_max",
        "sys/net/unix/max_dgram_qlen", "sys/net/ipv4/ping_group_range", "sys/net/ipv4/conf/all/accept_redirects", "sys/net/ipv4/conf/default/accept_redirects", "sys/net/ipv4/tcp_default_init_rwnd",
        "sys/net/ipv4/ip_forward", "sys/net/ipv4/tcp_mem", "sys/net/ipv4/fwmark_reflect", "sys/net/ipv4/tcp_fwmark_accept", "sys/net/ipv4/ip_unprivileged_port_start",
        "sys/net/ipv6/conf/all/forwarding", "sys/net/ipv6/conf/default/accept_ra", "sys/net/ipv6/conf/all/disable_ipv6", "sys/net/ipv6/conf/default/disable_ipv6", "sys/net/ipv6/conf/eth0/disable_ipv6",
        "sys/net/ipv6/conf/eth0/accept_ra", "sys/net/ipv6/conf/lo/disable_ipv6", "sys/net/ipv6/neigh/eth0/gc_stale_time", "sys/net/ipv4/neigh/eth0/gc_stale_time", "sys/net/ipv4/conf/eth0/arp_ignore",
        "sys/net/ipv6/fwmark_reflect", "sys/net/ipv6/conf/all/accept_redirects", "sys/net/ipv6/conf/default/accept_redirects", "sys/net/ipv6/flowlabel_consistency",
    };
    for (size_t i = 0; i < sizeof zero / sizeof *zero; i++) file(in_run("proc/%s", zero[i]), "0\n", 0644);
    file(in_run("proc/sys/vm/mmap_rnd_bits"), "33\n", 0644);
    file(in_run("proc/sys/vm/mmap_rnd_compat_bits"), "16\n", 0644);
    file(in_run("proc/sys/net/unix/max_dgram_qlen"), "600\n", 0644);
    file(in_run("proc/sys/kernel/hostname"), "localhost\n", 0644);
    file(in_run("proc/cmdline"), cmdline, 0444);
    file(in_run("proc/asound/version"), "", 0444);
}

static void selinux_file(const char *name, const void *content, size_t size) {
    const char *path = in_run("sys/fs/selinux/%s", name);
    file(path, "", 0644);
    int fd = open(path, O_WRONLY | O_CLOEXEC);
    write(fd, content, size);
    close(fd);
}
static void fill_sys(void) {
    static const char *const folders[] = {"block", "bus", "class/net", "class/power_supply", "class/thermal", "class/wakeup", "class/android_usb", "class/udc", "class/input", "class/rtc", "class/leds", "class/backlight",
        "dev/block", "dev/char", "devices/system/cpu", "devices/virtual/net", "devices/virtual/block", "firmware", "fs/cgroup", "fs/pstore", "fs/bpf", "fs/fuse/connections", "fs/f2fs", "fs/ext4",
        "fs/selinux", "hypervisor", "kernel/config", "kernel/debug", "kernel/tracing", "kernel/mm", "module"};
    for (size_t i = 0; i < sizeof folders / sizeof *folders; i++) {
        const char *path = in_run("sys/%s", folders[i]);
        file(in_run("sys/%s/.keep", folders[i]), "", 0444);
        unlink(in_run("sys/%s/.keep", folders[i]));
        (void)path;
    }
    selinux_fill(selinux_file);
    static const struct { const char *name, *text; } files[] = {
        {"power/state", "freeze mem\n"}, {"power/wake_lock", ""}, {"power/wake_unlock", ""}, {"power/wakeup_count", "0\n"}, {"power/pm_wakeup_irq", ""}, {"power/autosleep", "off\n"}, {"power/resume", ""},
        {"power/suspend_stats/success", "0\n"}, {"power/suspend_stats/fail", "0\n"}, {"power/suspend_stats/failed_freeze", "0\n"}, {"power/suspend_stats/failed_prepare", "0\n"},
        {"power/suspend_stats/failed_suspend", "0\n"}, {"power/suspend_stats/failed_suspend_late", "0\n"}, {"power/suspend_stats/failed_suspend_noirq", "0\n"}, {"power/suspend_stats/failed_resume", "0\n"},
        {"power/suspend_stats/failed_resume_early", "0\n"}, {"power/suspend_stats/failed_resume_noirq", "0\n"}, {"power/suspend_stats/last_failed_dev", ""}, {"power/suspend_stats/last_failed_errno", "0\n"},
        {"power/suspend_stats/last_failed_step", ""}, {"kernel/wakeup_reasons/last_resume_reason", ""}, {"kernel/wakeup_reasons/last_suspend_time", "0 0 0 0 0\n"},
        {"module/lowmemorykiller/parameters/minfree", "0\n"}, {"module/binder/parameters/debug_mask", "0\n"}, {"module/binder/parameters/devices", "binder,hwbinder,vndbinder\n"},
        {"kernel/mm/transparent_hugepage/enabled", "always [madvise] never\n"}, {"kernel/mm/lru_gen/enabled", "0x0000\n"},
    };
    for (size_t i = 0; i < sizeof files / sizeof *files; i++) file(in_run("sys/%s", files[i].name), files[i].text, 0644);
    for (int i = 0; i < LOOPS; i++) {
        file(in_run("sys/block/loop%d/queue/scheduler", i), "[none]\n", 0644);
        file(in_run("sys/block/loop%d/queue/nr_requests", i), "128\n", 0644);
        file(in_run("sys/block/loop%d/queue/read_ahead_kb", i), "128\n", 0644);
    }
    // Since Android 15, apps that ask how large the phone's storage is get this: the size of the Mac's disk, in blocks of 512 bytes.
    struct statfs disk;
    if (!statfs(opt.run, &disk)) {
        char size[32];
        snprintf(size, sizeof size, "%llu\n", (unsigned long long)disk.f_blocks * disk.f_bsize / 512);
        file(in_run("sys/block/data/size"), size, 0444);
    }
    // Processors with one speed for all. Android 7 counts the folders, 15 complains a lot without a speed.
    char all[256] = "";
    for (long i = 0; i < sysconf(_SC_NPROCESSORS_ONLN); i++) {
        file(in_run("sys/devices/system/cpu/cpu%ld/online", i), "1\n", 0644);
        symlink("../cpufreq/policy0", in_run("sys/devices/system/cpu/cpu%ld/cpufreq", i));
        size_t n = strlen(all);
        snprintf(all + n, sizeof all - n, "%s%ld", i ? " " : "", i);
    }
    strlcat(all, "\n", sizeof all);
    static const char *const speeds[][2] = {{"affected_cpus"}, {"related_cpus"}, {"cpuinfo_min_freq", "4000000\n"}, {"cpuinfo_max_freq", "4000000\n"},
        {"scaling_min_freq", "4000000\n"}, {"scaling_max_freq", "4000000\n"}, {"scaling_cur_freq", "4000000\n"}, {"stats/time_in_state", "4000000 0\n"}};
    for (size_t i = 0; i < sizeof speeds / sizeof *speeds; i++) file(in_run("sys/devices/system/cpu/cpufreq/policy0/%s", speeds[i][0]), speeds[i][1] ? speeds[i][1] : all, 0444);
    static const char *const net[2][10] = {{"lo", "1", "772", "65536", "unknown", "00:00:00:00:00:00", "0x9"}, {"eth0", "2", "1", "1500", "up", "02:dc:da:7e:00:01", "0x1003"}};
    for (int i = 0; i < 2; i++) {
        const char *n = net[i][0];
        static const char *const keys[] = {"ifindex", "type", "mtu", "operstate", "address", "flags"};
        for (int k = 0; k < 6; k++) { char line[64]; snprintf(line, sizeof line, "%s\n", net[i][k + 1]); file(in_run("sys/devices/virtual/net/%s/%s", n, keys[k]), line, 0644); }
        file(in_run("sys/devices/virtual/net/%s/uevent", n), "", 0644);
        file(in_run("sys/devices/virtual/net/%s/carrier", n), "1\n", 0444);
        static const char *const counts[] = {"rx_bytes", "tx_bytes", "rx_packets", "tx_packets", "rx_errors", "tx_errors", "rx_dropped", "tx_dropped"};
        for (int k = 0; k < 8; k++) file(in_run("sys/devices/virtual/net/%s/statistics/%s", n, counts[k]), "0\n", 0444);
        char target[64];
        snprintf(target, sizeof target, "../../devices/virtual/net/%s", n);
        symlink(target, in_run("sys/class/net/%s", n));
    }
}

// Everybody in this Android stops at once.
static void stop_all(void) {
    int pids[MAX_PROCS];
    for (int round = 0; round < 50; round++) {
        int n = proc_list(pids, MAX_PROCS), left = 0;
        for (int i = 0; i < n; i++) if (pids[i] != getpid() && !kill(pids[i], SIGKILL)) left++;
        while (waitpid(-1, NULL, WNOHANG) > 0) {}
        if (!left) return;
        usleep(20000);
    }
}

SYS(reboot) {
    UNUSED;
    if (me->uid[1]) return -1;
    if (a != 0xfee1dead) return -22;
    if (c == 0 || c == 0x89abcdef) return 0;  // about ctrl-alt-del
    // Linux's 0x1234567 and 0xa1b2c3d4 are restarts, the second one with a destination. These don't exist here; init also asks
    // for one of them if it can't go on, and would do so again and again.
    static const char *const nowhere[] = {"bootloader", "recovery", "fastboot", "sideload"};
    bool again = c == 0x1234567 || c == 0xa1b2c3d4;
    for (size_t i = 0; c == 0xa1b2c3d4 && d && i < sizeof nowhere / sizeof *nowhere; i++) if (!strncmp((char *)d, nowhere[i], strlen(nowhere[i]))) again = false;
    world->ending = again ? 1 : 2;
    kill(world->init, SIGKILL);
    for (;;) pause();
}

static volatile sig_atomic_t asked;
static void on_stop(int s) { asked = s; }

// The instance's lock says whether it runs. Returns the locked descriptor, or -1.
static int claim(void) {
    char path[1100];
    snprintf(path, sizeof path, "%s/lock", instance);
    int fd = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (fd < 0) die("can't open %s: %s", path, strerror(errno));
    if (flock(fd, LOCK_EX | LOCK_NB) < 0) { close(fd); return -1; }
    int high = fcntl(fd, F_DUPFD_CLOEXEC, HIGH_FILES);
    if (high >= 0) { close(fd); fd = high; }
    return fd;
}

bool instance_running(void) {
    int fd = claim();
    if (fd >= 0) close(fd);
    return fd < 0;
}

void instance_use(const char *dir) {
    char real[MAXPATHLEN];
    if (!realpath(dir, real)) die("no instance at %s", dir);
    if (strlen(real) > 600) die("the path of the instance is too long");
    strlcpy(instance, real, sizeof instance);
    snprintf(opt.run, sizeof opt.run, "%s/run", instance);
}

// An Android keeps the engine it was started with, in its own folder. Its programs start the engine again and again,
// and after an update two builds would talk past each other.
static bool same_engine(const char *copy) {
    struct stat a, b;
    return !stat(copy, &a) && !stat(opt.engine, &b) && a.st_size == b.st_size && a.st_mtimespec.tv_sec == b.st_mtimespec.tv_sec && a.st_mtimespec.tv_nsec == b.st_mtimespec.tv_nsec;
}
// Android 7 to 9 need a build of their own, see fork.c.
void engine_for(char **argv) {
    char old[1100];
    int api = api_of(opt.root);
    snprintf(old, sizeof old, "%s-old", opt.engine);
    if (place || !api || api > 28) return;
    if (access(old, X_OK)) die("%s is missing, which Android %d needs", old, api);
    setenv("DROIDCRATE_ENGINE_ROOT", opt.root, 1);
    execv(old, argv);
    die("can't start %s", old);
}
static void own_engine(char **argv) {
    char copy[1100];
    snprintf(copy, sizeof copy, "%s/droidcrate-engine", opt.run);
    if (!strcmp(copy, opt.engine)) return;
    mkdir(opt.run, 0700);
    if (!same_engine(copy)) {
        unlink(copy);
        if (copyfile(opt.engine, copy, NULL, COPYFILE_ALL | COPYFILE_CLONE) < 0 || !same_engine(copy)) die("can't copy the engine to %s", copy);
    }
    setenv("DROIDCRATE_ENGINE_ROOT", opt.root, 1);
    execv(copy, argv);
    die("can't start %s", copy);
}
void instance_engine(char **argv) {
    char copy[1100];
    snprintf(copy, sizeof copy, "%s/droidcrate-engine", opt.run);
    if (!access(copy, X_OK) && !same_engine(copy) && instance_running()) execv(copy, argv);
}

// Android's list of the certificates that it trusts, plus those in `extra`: a company's network may open HTTPS with one of its
// own. Their names have to be like Android's, HASH.0. On Android 14 and up the list is in the package of conscrypt, and
// SYS(mount) puts ours there, once that package is mounted.
#define TRUSTED "/system/etc/security/cacerts"
static void trust(const char *extra) {
    char from[1100], to[1200], path[2200];
    snprintf(from, sizeof from, "%s" CONSCRYPT "/cacerts", opt.root);
    if (access(from, F_OK)) snprintf(from, sizeof from, "%s" TRUSTED, opt.root);
    strlcpy(to, in_run("cacerts"), sizeof to);
    folder(to, 0, 0, 0755);
    int added = 0;
    for (int ours = 0; ours < 2; ours++) {
        const char *where = ours ? extra : from;
        DIR *d = opendir(where);
        if (!d) die("can't read %s: %s", where, strerror(errno));
        for (struct dirent *e; (e = readdir(d));) {
            char name[300], copy[1600];
            if (*e->d_name == '.' || !strchr(e->d_name, '.')) continue;
            strlcpy(name, e->d_name, sizeof name);
            snprintf(path, sizeof path, "%s/%s", where, name);
            for (int n = 0;; n++) {  // different ones may have the same hash, and get the next number
                snprintf(copy, sizeof copy, "%s/%.*s.%d", to, (int)(strrchr(name, '.') - name), name, n);
                if (access(copy, F_OK)) break;
            }
            if (copyfile(path, copy, NULL, COPYFILE_DATA | (ours ? 0 : COPYFILE_CLONE)) < 0) die("can't copy %s: %s", path, strerror(errno));
            chmod(copy, 0600);
            owner_set(-1, copy, &(struct owner){0, 0, 0644 | S_IFREG});
            added += ours;
        }
        closedir(d);
    }
    mounted(TRUSTED, to, "tmpfs", "tmpfs");
    fprintf(stderr, "droidcrate-engine: Android also trusts %d certificate%s of %s\n", added, added == 1 ? "" : "s", extra);
}

static void prepare(const char *cmdline, int port, const char *certificates) {
    static const char *const old[] = {"world", "world.args", "dev", "proc", "sys", "tmp", "loop", "sockets", "netlink", "kmsg", "engine.log", "bpf", "cacerts"};
    char path[1100];
    mkdir(opt.run, 0700);
    for (size_t i = 0; i < sizeof old / sizeof *old; i++) {  // what an earlier start left behind
        snprintf(path, sizeof path, "%s/%s", opt.run, old[i]);
        removefile(path, NULL, REMOVEFILE_RECURSIVE);
    }
    char run_[1024], data[1100];
    strlcpy(run_, opt.run, sizeof run_);
    world_open(run_, opt.root);
    snprintf(world->image, sizeof world->image, "%s/apex", opt.root);
    snprintf(data, sizeof data, "%s/data", instance);
    folder(data, 1000, 1000, 0771);
    mkdir(in_run("tmp"), 0700);
    mkdir(in_run("loop"), 0700);
    fill_dev(cmdline);
    fill_proc_sys(cmdline);
    fill_sys();
    mounted("/dev", in_run("dev"), "tmpfs", "tmpfs");
    mounted("/proc", in_run("proc"), "proc", "proc");
    mounted("/sys", in_run("sys"), "sysfs", "sysfs");
    mounted("/sys/fs/selinux", in_run("sys/fs/selinux"), "selinuxfs", "selinuxfs");
    static const char *const empty[] = {"/mnt", "/metadata", "/cache", "/debug_ramdisk", "/second_stage_resources", "/tmp", "/acct", "/config", "/bootstrap-apex", "/storage", "/data_mirror", "/postinstall", "/ipc"};
    for (size_t i = 0; i < sizeof empty / sizeof *empty; i++) {
        if (world->api < 31) {  // these have fewer folders
            snprintf(path, sizeof path, "%s%s", opt.root, empty[i]);
            if (access(path, F_OK)) continue;
        }
        const char *at = in_run("tmp%s", empty[i]);
        folder(at, i < 6 ? 0 : 0, i ? 0 : 1000, 0755);
        mounted(empty[i], at, "tmpfs", "tmpfs");
    }
    static const char *const more[] = {"mnt/vendor", "mnt/product", "mnt/user", "mnt/pass_through", "mnt/runtime", "mnt/media_rw", "mnt/installer", "mnt/androidwritable"};
    for (size_t i = 0; i < sizeof more / sizeof *more; i++) folder(in_run("tmp/%s", more[i]), 0, 0, 0755);
    mounted("/data", data, "ext4", "/dev/block/data");
    if (certificates) trust(certificates);
    if (world->api < 31) goto done;  // those get them from versions/*/init.droidcrate.rc
    // Android's init reads the properties of its first stage from here, before everybody else's.
    for (const char *p = "system/etc/ramdisk/", *s = p; (s = strchr(s, '/')); s++) folder(in_run("tmp/second_stage_resources/%.*s", (int)(s - p), p), 0, 0, 0755);
    FILE *f = fopen(in_run("tmp/second_stage_resources/system/etc/ramdisk/build.prop"), "w");
    if (!f) die("can't write the properties");
    fprintf(f, "service.adb.tcp.port=%d\n"
        // Apps see each other's folder names: hiding them takes mounts of their own for each app.
        "persist.zygote.app_data_isolation=false\npersist.sys.vold_app_data_isolation_enabled=false\n", port);
    fclose(f);
done:
    world->net_address = htonl(0x0a000202);  // 10.0.2.2/24, as good as any
    world->net_prefix = 24;
    world->booted = true;
    cache_clean();
}

uint32_t pages_given(const char *kilobytes) {
    if (!strcmp(kilobytes, "4")) return 4096;
    if (!strcmp(kilobytes, "16")) return 16384;
    die("--pages is 4 or 16, in KB");
}
// Google's Android 15 and up are built for pages of 16 KB as well, which newer phones have. microG's own libraries aren't.
static uint32_t pages_of(const char *root, int api) {
    char path[1100];
    snprintf(path, sizeof path, "%s/product/priv-app/GmsCore", root);
    return api >= 35 && access(path, F_OK) ? 16384 : 4096;
}
int boot(const char *root, int argc, char **argv) {
    const char *dir = NULL, *only = "", *extra[32], *certificates = NULL;
    int port = 5650, width = 1080, height = 2400, dpi = 420, fps = 30, more = 0;
    for (int i = 0; i < argc; i++) {
        if (!strcmp(argv[i], "--instance") && i + 1 < argc) dir = argv[++i];
        else if (!strcmp(argv[i], "--port") && i + 1 < argc) port = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--size") && i + 1 < argc) { if (sscanf(argv[++i], "%dx%d@%d", &width, &height, &dpi) < 2) die("--size is WIDTHxHEIGHT@DPI"); }
        else if (!strcmp(argv[i], "--fps") && i + 1 < argc) fps = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--pages") && i + 1 < argc) opt.page = pages_given(argv[++i]);
        else if (!strcmp(argv[i], "--set") && i + 1 < argc && more < 30) extra[more++] = argv[++i];
        else if (!strcmp(argv[i], "--certificates") && i + 1 < argc) certificates = argv[++i];
        else if (!strcmp(argv[i], "--trace")) opt.trace = 1;
        else if (!strcmp(argv[i], "--trace-only") && i + 1 < argc) only = argv[++i];
        else if (!strcmp(argv[i], "--root") && i + 1 < argc) root = argv[++i];
        else die("boot doesn't know %s", argv[i]);
    }
    char path[1100];
    if (!dir) die("which instance? --instance DIR");
    if (!realpath(root, opt.root) || strlen(opt.root) > 700) die("no Android files at %s", root);
    mkdir(dir, 0700);
    instance_use(dir);
    // After a restart, the last processes of the old Android may take a moment to go. And also after an ordinary stop, macOS
    // frees the lock some milliseconds later than the last process that had it.
    for (int i = 0; claim() < 0; i++) {
        if (i > (getenv("DROIDCRATE_AGAIN") ? 1000 : 50)) die("%s is already running", instance);
        usleep(10000);
    }
    unsetenv("DROIDCRATE_AGAIN");
    engine_for(argv - 2);
    own_engine(argv - 2);
    int api = api_of(opt.root);
    bool old = api && api < 29;
    if (opt.page > 4096 && api < 35) die("pages of 16 KB are there since Android 15");
    if (!opt.page) opt.page = pages_of(opt.root, api);
    signal(SIGINT, on_stop);
    signal(SIGTERM, on_stop);
    signal(SIGHUP, on_stop);
    static char words[40][300];
    char cmdline[8192] = "";
    int n = 0;
    snprintf(words[n++], 300, "/init");
    snprintf(words[n++], 300, old ? "--second-stage" : "second_stage");
    strlcpy(words[n++], "androidboot.hardware=droidcrate", 300);
    strlcpy(words[n++], "androidboot.selinux=permissive", 300);
    snprintf(words[n++], 300, "androidboot.droidcrate_width=%d", width);  // for our drivers, see drivers/hwcomposer.c
    snprintf(words[n++], 300, "androidboot.droidcrate_height=%d", height);
    snprintf(words[n++], 300, "androidboot.droidcrate_dpi=%d", dpi);
    snprintf(words[n++], 300, "androidboot.droidcrate_fps=%d", fps);
    snprintf(words[n++], 300, "androidboot.droidcrate_port=%d", port);
    for (int i = 0; i < more; i++) {  // --set, also of something that is already there
        int at = 2;
        size_t name = strcspn(extra[i], "=");
        while (at < n && (strncmp(words[at], extra[i], name) || words[at][name] != '=')) at++;
        strlcpy(words[at], extra[i], 300);
        if (at == n) n++;
    }
    for (int i = 2; i < n; i++) { strlcat(cmdline, words[i], sizeof cmdline); strlcat(cmdline, i + 1 < n ? " " : "\n", sizeof cmdline); }
    {
        prepare(cmdline, port, certificates);
        strlcpy(world->trace_name, only, sizeof world->trace_name);
        world->width = width;
        world->height = height;
        world->dpi = dpi;
        snprintf(path, sizeof path, "%s/kmsg", opt.run);
        pid_t pid = fork();
        if (pid < 0) die("can't fork");
        if (!pid) {
            char *args[3] = {words[0], words[1], NULL}, *env[] = {"PATH=/product/bin:/apex/com.android.runtime/bin:/apex/com.android.art/bin:/system_ext/bin:/system/bin:/system/xbin:/odm/bin:/vendor/bin:/vendor/xbin", NULL, NULL, NULL}, *bare[] = {"HOME=/", "TERM=linux", NULL};
            const char *init = old ? "/init" : "/system/bin/init";
            // Its init asks the first half of itself how long that took, and here there is none
            if (api == 29) { env[1] = "INIT_STARTED_AT=0"; env[2] = "INIT_SELINUX_TOOK=0"; }
            setsid();
            signal(SIGINT, SIG_DFL);
            signal(SIGTERM, SIG_DFL);
            signal(SIGHUP, SIG_DFL);
            proc_after_fork(getppid());
            world->init = getpid();
            me->umask = 0;  // as its first half leaves it
            strlcpy(me->label, "u:r:init:s0", sizeof me->label);
            if (place) {  // a forked child wouldn't keep x18
                char *more[7] = {opt.engine, "--exec", opt.run, (char *)init};
                for (int i = 0; args[i]; i++) more[4 + i] = args[i];
                die("can't start init: %s", strerror(engine_exec(more, old ? bare : env)));
            }
            program_run(init, args, old ? bare : env, false);
        }
        camera_boot();
        names_start();  // has threads, so after the last fork
        int status = 0;
        while (waitpid(pid, &status, 0) != pid) if (asked) { kill(pid, SIGKILL); }
        int ending = world->ending;
        stop_all();
        if (asked) return 0;
        if (!ending) {
            fprintf(stderr, "droidcrate-engine: Android's init ended (%s %d); see %s\n", WIFSIGNALED(status) ? "signal" : "status", WIFSIGNALED(status) ? WTERMSIG(status) : WEXITSTATUS(status), path);
            return 1;
        }
        if (ending == 2) return 0;
        fprintf(stderr, "droidcrate-engine: Android asked for a restart\n");
        setenv("DROIDCRATE_AGAIN", "1", 1);
        execv(opt.engine, argv - 2);  // the same command again
        return 1;
    }
}

int instance_stop(const char *dir) {
    instance_use(dir);
    int fd = claim();
    if (fd >= 0) { puts("not running"); return 0; }
    world_open(opt.run, NULL);
    proc_gone(getpid());  // everybody in there is about to be stopped, but not us
    world->ending = 2;
    if (world->init) kill(world->init, SIGKILL);
    usleep(100000);
    stop_all();
    for (int i = 0; i < 500; i++) { if ((fd = claim()) >= 0) return 0; usleep(20000); }
    die("it doesn't stop");
}
