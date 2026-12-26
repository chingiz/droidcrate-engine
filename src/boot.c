// droidcrate-engine boot: starts Android's own init as process 1 and stays until Android is gone.
//
// An instance is a folder. `data` in it is Android's /data and is kept. `run` holds what a real machine would
// have in memory: /dev, /sys, sockets, and the file that all processes share. It is made anew for each start.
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

static void fill_dev(void) {
    static const struct { const char *name; uint32_t major, minor; mode_t mode; } nodes[] = {
        {"null", 1, 3, 0666}, {"zero", 1, 5, 0666}, {"full", 1, 7, 0666}, {"random", 1, 8, 0666}, {"urandom", 1, 9, 0666}, {"kmsg", 1, 11, 0644}, {"kmsg_debug", 1, 11, 0622},
        {"tty", 5, 0, 0666}, {"ptmx", 5, 2, 0666}, {"fuse", 10, 229, 0666}, {"loop-control", 10, 237, 0660}, {"hw_random", 10, 183, 0660},
    };
    folder(in_run("dev"), 0, 0, 0755);
    for (size_t i = 0; i < sizeof nodes / sizeof *nodes; i++) device(in_run("dev/%s", nodes[i].name), nodes[i].major, nodes[i].minor, nodes[i].mode | S_IFCHR);
    static const char *const folders[] = {"block", "pts", "socket", "binderfs", "shm", "input", "dm-user", "dma_heap", "fscklogs", "cpuset", "cpuctl", "blkio", "memcg", "stune"};
    for (size_t i = 0; i < sizeof folders / sizeof *folders; i++) folder(in_run("dev/%s", folders[i]), 0, i == 8 ? 1000 : 0, i == 8 ? 0770 : 0755);
    for (uint32_t i = 0; i < LOOPS; i++) device(in_run("dev/block/loop%u", i), 7, i, 0600 | S_IFBLK);
    for (uint32_t i = 0; i < INPUT_DEVICES; i++) {
        const char *at = in_run("dev/input/event%u", i);
        device(at, 13, 64 + i, 0660 | S_IFCHR);
        owner_set(-1, at, &(struct owner){0, 1004, 0660 | S_IFCHR});
    }
    input_create();
    device(in_run("dev/dma_heap/system"), 249, 0, 0444 | S_IFCHR);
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
    rmdir(in_run("sys/fs/selinux"));  // Android then knows that it is switched off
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
    world->ending = c == 0x1234567 || c == 0xa1b2c3d4 ? 2 : 1;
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

static void prepare(const char *cmdline, int port) {
    static const char *const old[] = {"world", "world.args", "dev", "proc", "sys", "tmp", "loop", "sockets", "netlink", "kmsg", "engine.log", "bpf"};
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
    fill_dev();
    fill_proc_sys(cmdline);
    fill_sys();
    mounted("/dev", in_run("dev"), "tmpfs", "tmpfs");
    mounted("/proc", in_run("proc"), "proc", "proc");
    mounted("/sys", in_run("sys"), "sysfs", "sysfs");
    static const char *const empty[] = {"/mnt", "/metadata", "/cache", "/debug_ramdisk", "/second_stage_resources", "/tmp", "/acct", "/config", "/bootstrap-apex", "/storage", "/data_mirror", "/postinstall", "/ipc"};
    for (size_t i = 0; i < sizeof empty / sizeof *empty; i++) {
        const char *at = in_run("tmp%s", empty[i]);
        folder(at, i < 6 ? 0 : 0, i ? 0 : 1000, 0755);
        mounted(empty[i], at, "tmpfs", "tmpfs");
    }
    static const char *const more[] = {"mnt/vendor", "mnt/product", "mnt/user", "mnt/pass_through", "mnt/runtime", "mnt/media_rw", "mnt/installer", "mnt/androidwritable"};
    for (size_t i = 0; i < sizeof more / sizeof *more; i++) folder(in_run("tmp/%s", more[i]), 0, 0, 0755);
    mounted("/data", data, "ext4", "/dev/block/data");
    // Android's init reads the properties of its first stage from here, before everybody else's.
    for (const char *p = "system/etc/ramdisk/", *s = p; (s = strchr(s, '/')); s++) folder(in_run("tmp/second_stage_resources/%.*s", (int)(s - p), p), 0, 0, 0755);
    FILE *f = fopen(in_run("tmp/second_stage_resources/system/etc/ramdisk/build.prop"), "w");
    if (!f) die("can't write the properties");
    fprintf(f, "service.adb.tcp.port=%d\n"
        // Apps see each other's folder names: hiding them takes mounts of their own for each app.
        "persist.zygote.app_data_isolation=false\npersist.sys.vold_app_data_isolation_enabled=false\n", port);
    fclose(f);
    world->net_address = htonl(0x0a000202);  // 10.0.2.2/24, as good as any
    world->net_prefix = 24;
    world->booted = true;
    cache_clean();
}

int boot(int argc, char **argv) {
    const char *dir = NULL, *only = "", *extra[32];
    int port = 5650, width = 1080, height = 2400, dpi = 420, fps = 30, more = 0;
    for (int i = 0; i < argc; i++) {
        if (!strcmp(argv[i], "--instance") && i + 1 < argc) dir = argv[++i];
        else if (!strcmp(argv[i], "--port") && i + 1 < argc) port = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--size") && i + 1 < argc) { if (sscanf(argv[++i], "%dx%d@%d", &width, &height, &dpi) < 2) die("--size is WIDTHxHEIGHT@DPI"); }
        else if (!strcmp(argv[i], "--fps") && i + 1 < argc) fps = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--set") && i + 1 < argc && more < 30) extra[more++] = argv[++i];
        else if (!strcmp(argv[i], "--trace")) opt.trace = 1;
        else if (!strcmp(argv[i], "--trace-only") && i + 1 < argc) only = argv[++i];
        else if (!strcmp(argv[i], "--root") && i + 1 < argc) { if (!realpath(argv[++i], opt.root) || strlen(opt.root) > 700) die("no Android files at %s", argv[i]); }
        else die("boot doesn't know %s", argv[i]);
    }
    char path[1100];
    if (!dir) die("which instance? --instance DIR");
    mkdir(dir, 0700);
    instance_use(dir);
    if (claim() < 0) die("%s is already running", instance);
    own_engine(argv - 2);
    signal(SIGINT, on_stop);
    signal(SIGTERM, on_stop);
    signal(SIGHUP, on_stop);
    static char words[40][300];
    char cmdline[8192] = "";
    int n = 0;
    snprintf(words[n++], 300, "/init");
    snprintf(words[n++], 300, "second_stage");
    static const char *const fixed[] = {"qemu=1", "androidboot.hardware=redroid", "androidboot.redroid_gpu_mode=guest", "androidboot.use_memfd=1",
        "androidboot.redroid_net_ndns=1", "androidboot.redroid_net_dns1=10.0.2.3",  // the latter: see name_server() in socket.c
        "androidboot.use_redroid_stream=1"};  // the display driver gives its pictures to whoever asks, see window.c
    for (int i = 0; i < 7; i++) strlcpy(words[n++], fixed[i], 300);
    snprintf(words[n++], 300, "androidboot.redroid_width=%d", width);
    snprintf(words[n++], 300, "androidboot.redroid_height=%d", height);
    snprintf(words[n++], 300, "androidboot.redroid_dpi=%d", dpi);
    snprintf(words[n++], 300, "androidboot.redroid_fps=%d", fps);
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
        prepare(cmdline, port);
        strlcpy(world->trace_name, only, sizeof world->trace_name);
        world->width = width;
        world->height = height;
        world->dpi = dpi;
        snprintf(path, sizeof path, "%s/kmsg", opt.run);
        pid_t pid = fork();
        if (pid < 0) die("can't fork");
        if (!pid) {
            char *args[41], *env[] = {"PATH=/product/bin:/apex/com.android.runtime/bin:/apex/com.android.art/bin:/system_ext/bin:/system/bin:/system/xbin:/odm/bin:/vendor/bin:/vendor/xbin", NULL};
            for (int i = 0; i < n; i++) args[i] = words[i];
            args[n] = NULL;
            setsid();
            signal(SIGINT, SIG_DFL);
            signal(SIGTERM, SIG_DFL);
            signal(SIGHUP, SIG_DFL);
            proc_after_fork(getppid());
            world->init = getpid();
            program_run("/system/bin/init", args, env, false);
        }
        camera_boot();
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
