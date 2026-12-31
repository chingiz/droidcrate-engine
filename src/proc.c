// /proc, /sys and the control groups: files that Linux makes up when somebody looks.
//
// Everything about processes comes from the shared world and from macOS. What isn't made up here is
// looked for on the disk: `boot` fills a folder with the parts that never change.
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <libproc.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <mach/mach_vm.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/event.h>
#include <sys/param.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <time.h>
#include <unistd.h>
#include "world.h"

#define CGROUPS "/sys/fs/cgroup"
#define HZ 100

// ---- facts -------------------------------------------------------------------------------------

struct usage { uint64_t user, sys, start; uint64_t size, resident; int threads; };  // times in ticks
static void usage_of(const struct proc *p, struct usage *u) {
    struct proc_taskinfo i;
    static mach_timebase_info_data_t base;
    if (!base.denom) mach_timebase_info(&base);
    *u = (struct usage){.threads = 1};
    if (proc_pidinfo(p->pid, PROC_PIDTASKINFO, 0, &i, sizeof i) == sizeof i) {
        u->user = i.pti_total_user * base.numer / base.denom / (1000000000 / HZ);
        u->sys = i.pti_total_system * base.numer / base.denom / (1000000000 / HZ);
        u->size = i.pti_virtual_size;
        u->resident = i.pti_resident_size;
        u->threads = i.pti_threadnum;
    }
    int64_t since = (int64_t)(p->start / (1000000 / HZ)) - (int64_t)(world->started_wall * HZ);
    u->start = since > 0 ? (uint64_t)since : 1;
}

static uint64_t uptime(void) { return clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW) - world->started; }

void memory_facts(uint64_t *total, uint64_t *available, uint64_t *cached) {
    size_t n = sizeof *total;
    sysctlbyname("hw.memsize", total, &n, NULL, 0);
    vm_statistics64_data_t v;
    mach_msg_type_number_t count = HOST_VM_INFO64_COUNT;
    host_statistics64(mach_host_self(), HOST_VM_INFO64, (host_info64_t)&v, &count);
    uint64_t used = ((uint64_t)v.internal_page_count - v.purgeable_count + v.wire_count + v.compressor_page_count) * PAGE;
    *available = used < *total ? *total - used : *total / 8;
    *cached = (uint64_t)v.external_page_count * PAGE;
}

// Of another process, macOS says it, too. What it doesn't know is where its first stack is.
static void maps_of(int pid, FILE *f) {
    struct proc_regionwithpathinfo r;
    for (uint64_t at = place; proc_pidinfo(pid, PROC_PIDREGIONPATHINFO, at, &r, sizeof r) > 0; at = r.prp_prinfo.pri_address + r.prp_prinfo.pri_size) {
        struct proc_regioninfo *i = &r.prp_prinfo;
        if (i->pri_flags & 1) continue;    // the part that all programs on the Mac share
        char guest[1024] = "", *host = r.prp_vip.vip_path;
        struct code k;
        uint64_t off = i->pri_offset;
        if (*host && cache_source(host, &k)) {
            bool helper = off >= PAGE + k.len;
            off = helper ? 0 : off - PAGE + k.off;
            host = helper ? "" : k.path;
        }
        if (*host) path_guest(host, guest);
        fprintf(f, "%llx-%llx %c%c%c%c %08llx 00:00 0 %s%s\n", i->pri_address, i->pri_address + i->pri_size, i->pri_protection & 1 ? 'r' : '-',
                i->pri_protection & 2 ? 'w' : '-', i->pri_protection & 4 ? 'x' : '-', i->pri_share_mode == SM_TRUESHARED ? 's' : 'p',
                off, *guest ? "                          " : "", guest);
    }
}
static void maps(FILE *f) {
    mach_vm_address_t at = place;  // below that is only what belongs to macOS
    mach_vm_size_t len;
    natural_t depth = 0;
    for (;; at += len) {
        struct vm_region_submap_info_64 i;
        mach_msg_type_number_t n = VM_REGION_SUBMAP_INFO_COUNT_64;
        if (mach_vm_region_recurse(mach_task_self(), &at, &len, &depth, (vm_region_recurse_info_t)&i, &n)) break;
        if (i.is_submap) { depth++; len = 0; continue; }
        char host[MAXPATHLEN] = "", guest[1024] = "";
        if (i.external_pager && proc_regionfilename(getpid(), at, host, sizeof host) > 0) {
            struct code k;
            if (cache_source(host, &k)) {
                bool helper = i.offset >= PAGE + k.len;
                i.offset = helper ? 0 : i.offset - PAGE + k.off;
                strlcpy(host, helper ? "" : k.path, sizeof host);
            }
            if (*host) path_guest(host, guest);
        }
        // macOS joins neighbours it sees no difference between; Android measures its first stack here.
        if (at < opt.stack && at + len > opt.stack) len = opt.stack - at;
        if (at < opt.stack_end && at + len > opt.stack_end) len = opt.stack_end - at;
        if (at >= opt.stack && at < opt.stack_end) strlcpy(guest, "[stack]", sizeof guest);
        fprintf(f, "%llx-%llx %c%c%c%c %08llx 00:00 0 %s%s\n", at, at + len, i.protection & 1 ? 'r' : '-',
                i.protection & 2 ? 'w' : '-', i.protection & 4 ? 'x' : '-', i.share_mode == SM_TRUESHARED ? 's' : 'p',
                i.offset, *guest ? "                          " : "", guest);
    }
}

static void mounts(FILE *f, bool info) {
    if (info) fprintf(f, "1 0 0:1 / / ro,relatime shared:1 - ext4 /dev/root ro\n");
    else fprintf(f, "/dev/root / ext4 ro,relatime 0 0\n");
    for (uint32_t i = 0; i < world->mounts_n; i++) {
        struct mount *m = &world->mounts[i], source = *m;
        if (!mount_visible(m)) continue;
        if (m->bind) mount_of(m->from, &source);
        const char *how = m->image || source.image ? "ro" : "rw";
        const char *type = *m->type ? m->type : *source.type ? source.type : "ext4", *device = *m->device ? m->device : *source.device ? source.device : "none";
        if (info) fprintf(f, "%u 1 0:%u / %s %s,relatime shared:%u - %s %s %s%s%s\n", m->id, m->id, m->at, how, m->id, type, device, how, *m->options ? "," : "", m->options);
        else fprintf(f, "%s %s %s %s,relatime%s%s 0 0\n", device, m->at, type, how, *m->options ? "," : "", m->options);
    }
}

// ---- control groups ----------------------------------------------------------------------------

// Up to Android 11 the groups of apps and services are in /acct. 0: not a place for groups, else how long its name is.
static size_t cgroup_root(const char *guest) {
    size_t n = !strncmp(guest, CGROUPS, sizeof CGROUPS - 1) ? sizeof CGROUPS - 1 : world->api < 31 && !strncmp(guest, "/acct", 5) ? 5 : 0;
    return guest[n] == '/' || !guest[n] ? n : 0;
}
static bool cgroup_file(const char *guest, char folder[256], const char **name) {
    size_t n = cgroup_root(guest);
    if (!n || !guest[n]) return false;
    const char *rel = guest + n, *cut = strrchr(rel, '/');
    snprintf(folder, 256, "%.*s", cut == rel ? 1 : (int)(cut - rel), rel);
    *name = cut + 1;
    return true;
}
static bool folder_exists(const char *guest) {
    char host[1024];
    struct stat s;
    return !path_host(-100, guest, 0, host) && !lstat(host, &s) && S_ISDIR(s.st_mode);
}
static int cgroup_members(const char *folder, bool below, int *out, int max) {
    int all[MAX_PROCS], n = proc_list(all, MAX_PROCS), found = 0;
    size_t len = strcmp(folder, "/") ? strlen(folder) : 0;
    for (int i = 0; i < n && found < max; i++) {
        struct proc *p = proc_find(all[i]);
        struct proc_bsdshortinfo b;
        if (p && proc_pidinfo(all[i], PROC_PIDT_SHORTBSDINFO, 0, &b, sizeof b) != sizeof b) continue;  // ended, but nobody has asked how yet
        if (p && (!strcmp(p->cgroup, folder) || (below && !strncmp(p->cgroup, folder, len) && p->cgroup[len] == '/'))) out[found++] = all[i];
    }
    return found;
}

// The older groups, which nothing depends on: /dev/cpuset and others. Writing always works.
static bool old_cgroup_file(const char *guest) {
    static const char *const roots[] = {"/dev/cpuset/", "/dev/cpuctl/", "/dev/blkio/", "/dev/memcg/", "/dev/stune/"};
    static const char names[] = " tasks cgroup.procs cpus mems cpu.shares cpu.uclamp.min cpu.uclamp.max cpu.uclamp.latency_sensitive blkio.weight blkio.bfq.weight blkio.group_idle notify_on_release ";
    char folder[256], name[64];
    for (int i = 0; i < 5; i++) if (!strncmp(guest, roots[i], strlen(roots[i]))) {
        const char *cut = strrchr(guest, '/');
        if (strlen(cut) > 60) return false;
        snprintf(name, sizeof name, " %s ", cut + 1);
        snprintf(folder, sizeof folder, "%.*s", (int)(cut - guest), guest);
        return strstr(names, name) && folder_exists(folder);
    }
    return false;
}

// ---- the files ---------------------------------------------------------------------------------

enum { NONE = 0, TEXT, CONTROL, FOLDER, LINK };  // CONTROL can be written too

static const char process_files[] = "attr auxv cgroup cmdline comm cwd environ exe fd fdinfo io limits loginuid maps mem mountinfo mounts net ns oom_adj "
    "oom_score oom_score_adj personality root sched schedstat smaps smaps_rollup stat statm status task timerslack_ns wchan";
static const char task_files[] = "attr cgroup comm cwd exe fd io oom_adj oom_score_adj sched schedstat stat statm status wchan";
static const char general_files[] = "cgroups cmdline cpuinfo devices diskstats filesystems kmsg loadavg meminfo misc modules mounts net partitions "
    "pressure self stat swaps sys sysrq-trigger thread-self uptime version vmstat zoneinfo";
static const char cgroup_files[] = "cgroup.controllers cgroup.events cgroup.freeze cgroup.kill cgroup.procs cgroup.subtree_control cgroup.threads cgroup.type";
static const char net_files[] = "arp dev if_inet6 netlink packet psched raw raw6 route snmp sockstat tcp tcp6 udp udp6 unix";

static bool listed(const char *list, const char *name) {
    size_t n = strlen(name);
    for (const char *s = list; (s = strstr(s, name)); s += n) if ((s == list || s[-1] == ' ') && (!s[n] || s[n] == ' ')) return n > 0;
    return false;
}

static int process_file(struct proc *p, int tid, const char *name, FILE *f) {
    struct usage u;
    int pid = pid_in(p->pid);
    const char *comm = p->name;
    struct task *k = task_find(tid);
    if (k) comm = k->name;
    #define IS(s) (!strcmp(name, s))
    if (IS("task") || IS("fd") || IS("fdinfo") || IS("ns") || IS("attr") || IS("net")) return FOLDER;
    if (IS("exe") || IS("cwd") || IS("root")) return LINK;
    if (IS("comm") || IS("oom_score_adj") || IS("oom_adj") || IS("timerslack_ns") || IS("loginuid")) {
        if (!f) return CONTROL;
        if (IS("comm")) fprintf(f, "%s\n", comm);
        else if (IS("oom_score_adj")) fprintf(f, "%d\n", p->oom_adj);
        else fprintf(f, IS("timerslack_ns") ? "50000\n" : IS("loginuid") ? "4294967295" : "0\n");
        return CONTROL;
    }
    if (!strncmp(name, "attr/", 5)) {
        name += 5;
        if (!listed("current exec fscreate keycreate prev sockcreate", name)) return NONE;
        const char *is = selinux_read(p, name);
        if (f && *is) fwrite(is, 1, strlen(is) + 1, f);
        return CONTROL;
    }
    if (!strncmp(name, "ns/", 3)) return listed("cgroup ipc mnt net pid user uts", name + 3) ? (f && !strcmp(name + 3, "mnt") ? fprintf(f, "%d%s", p->ns, p->own_mounts ? " own" : "") : 0, TEXT) : NONE;
    if (!strncmp(name, "net/", 4)) return -1;  // net_file knows
    if (!listed(process_files, name)) return NONE;
    if (!f) return TEXT;
    if (IS("cmdline")) {
        char *a = proc_args(p);
        if (a) fwrite(a, 1, p->args_len < ARGS_SIZE ? p->args_len : ARGS_SIZE, f);
        proc_args_done(a);
    } else if (IS("maps") || IS("smaps")) {
        if (p == me) maps(f); else maps_of(p->pid, f);
    } else if (IS("mem")) {                // see proc_open
    } else if (IS("auxv")) {
        size_t n = 0;
        while (n + 2 < sizeof p->aux / 8 && p->aux[n]) n += 2;
        fwrite(p->aux, 8, n + 2, f);
    } else if (IS("mounts")) mounts(f, false);
    else if (IS("mountinfo")) mounts(f, true);
    else if (IS("cgroup")) fprintf(f, "%s0::%s\n", world->api < 29 ? "2:cpuset:/\n1:cpu:/\n" : "", p->cgroup);
    else if (IS("oom_score")) fprintf(f, "%d\n", p->oom_adj > 0 ? p->oom_adj : 0);
    else if (IS("personality")) fprintf(f, "00000000\n");
    else if (IS("schedstat")) { usage_of(p, &u); fprintf(f, "%llu 0 1\n", (u.user + u.sys) * (1000000000 / HZ)); }
    else if (IS("io")) fprintf(f, "rchar: 0\nwchar: 0\nsyscr: 0\nsyscw: 0\nread_bytes: 0\nwrite_bytes: 0\ncancelled_write_bytes: 0\n");
    else if (IS("wchan")) fprintf(f, "0");
    else if (IS("limits")) fprintf(f, "Limit                     Soft Limit           Hard Limit           Units     \nMax open files            32768                32768                files     \n");
    else if (IS("statm")) { usage_of(p, &u); fprintf(f, "%llu %llu %llu 1 0 %llu 0\n", u.size / world->page, u.resident / world->page, u.resident / 2 / world->page, u.resident / 2 / world->page); }
    else if (IS("smaps_rollup")) {
        usage_of(p, &u);
        struct rusage_info_v4 r = {0};
        proc_pid_rusage(p->pid, RUSAGE_INFO_V4, (rusage_info_t *)&r);
        uint64_t rss = u.resident / 1024, own = r.ri_phys_footprint / 1024 < rss ? r.ri_phys_footprint / 1024 : rss;
        fprintf(f, "00400000-7fffffffff ---p 00000000 00:00 0                                [rollup]\nRss:            %8llu kB\nPss:            %8llu kB\nPss_Dirty:      %8llu kB\n"
                   "Pss_Anon:       %8llu kB\nPss_File:       %8llu kB\nPss_Shmem:             0 kB\nShared_Clean:   %8llu kB\nShared_Dirty:          0 kB\nPrivate_Clean:         0 kB\n"
                   "Private_Dirty:  %8llu kB\nSwap:                  0 kB\nSwapPss:               0 kB\n", rss, own, own, own, 0ull, rss - own, own);
    } else if (IS("stat")) {
        usage_of(p, &u);
        struct proc_bsdinfo b = {0};
        proc_pidinfo(p->pid, PROC_PIDTBSDINFO, 0, &b, sizeof b);
        struct proc *up = proc_find(p->parent);
        fprintf(f, "%d (%s) %c %d %d %d 0 -1 4194560 0 0 0 0 %llu %llu 0 0 20 0 %d 0 %llu %llu %llu 18446744073709551615 0 0 %llu 0 0 0 0 0 0 0 0 0 17 0 0 0 0 0 0 0 0 0 0 0 0 0 0\n",
                tid, comm, p == me ? 'R' : trace_stopped(tid) ? 't' : 'S', pid == 1 ? 0 : up ? pid_in(p->parent) : 1, pid_in((int)b.pbi_pgid), pid_in((int)b.pbi_pgid), u.user, u.sys, u.threads,
                u.start, u.size, u.resident / world->page, p == me ? opt.stack_start : 0);
    } else if (IS("status")) {
        usage_of(p, &u);
        struct proc *up = proc_find(p->parent);
        fprintf(f, "Name:\t%s\nUmask:\t%04o\nState:\t%s\nTgid:\t%d\nNgid:\t0\nPid:\t%d\nPPid:\t%d\nTracerPid:\t%d\nUid:\t%u\t%u\t%u\t%u\nGid:\t%u\t%u\t%u\t%u\nFDSize:\t256\nGroups:\t",
                comm, p->umask, p == me ? "R (running)" : trace_stopped(tid) ? "t (tracing stop)" : "S (sleeping)", pid, tid, pid == 1 ? 0 : up ? pid_in(p->parent) : 1, p->tracer ? pid_in(p->tracer) : 0, p->uid[0], p->uid[1], p->uid[2], p->uid[3], p->gid[0], p->gid[1], p->gid[2], p->gid[3]);
        for (uint32_t i = 0; i < p->ngroups; i++) fprintf(f, "%u ", p->groups[i]);
        uint64_t kb = u.resident / 1024;
        fprintf(f, "\nVmPeak:\t%8llu kB\nVmSize:\t%8llu kB\nVmLck:\t       0 kB\nVmPin:\t       0 kB\nVmHWM:\t%8llu kB\nVmRSS:\t%8llu kB\nRssAnon:\t%8llu kB\nRssFile:\t%8llu kB\nRssShmem:\t       0 kB\n"
                   "VmData:\t%8llu kB\nVmStk:\t    8192 kB\nVmExe:\t       4 kB\nVmLib:\t       4 kB\nVmPTE:\t       4 kB\nVmSwap:\t       0 kB\nThreads:\t%d\n",
                u.size / 1024, u.size / 1024, kb, kb, kb / 2, kb - kb / 2, kb, u.threads);
        fprintf(f, "SigQ:\t0/15214\nSigPnd:\t0000000000000000\nShdPnd:\t0000000000000000\nSigBlk:\t%016llx\nSigIgn:\t0000000000000000\nSigCgt:\t0000000000000000\nCapInh:\t0000000000000000\n"
                   "CapPrm:\t%016llx\nCapEff:\t%016llx\nCapBnd:\t%016llx\nCapAmb:\t0000000000000000\nNoNewPrivs:\t0\nSeccomp:\t0\nCpus_allowed:\tff\nCpus_allowed_list:\t0-7\n"
                   "voluntary_ctxt_switches:\t1\nnonvoluntary_ctxt_switches:\t1\n", p == me ? thread_self()->mask : 0, p->caps, p->caps, ~0ull >> 23);
    }
    return TEXT;
}

static int net_file(const char *name, FILE *f) {
    if (!strncmp(name, "xt_qtaguid", 10) && world->api < 29) {  // how much each app has sent. Nothing, as far as we know.
        name += 10;
        if (!*name) return FOLDER;
        if (IS("/ctrl")) return CONTROL;
        if (IS("/stats")) { if (f) fputs("idx iface acct_tag_hex uid_tag_int cnt_set rx_bytes rx_packets tx_bytes tx_packets rx_tcp_bytes rx_tcp_packets rx_udp_bytes rx_udp_packets "
            "rx_other_bytes rx_other_packets tx_tcp_bytes tx_tcp_packets tx_udp_bytes tx_udp_packets tx_other_bytes tx_other_packets\n", f);
            return TEXT; }
        if (IS("/iface_stat_fmt")) { if (f) fputs("ifname total_skb_rx_bytes total_skb_rx_packets total_skb_tx_bytes total_skb_tx_packets\n", f); return TEXT; }
        return IS("/iface_stat_all") ? TEXT : NONE;
    }
    if (IS("xt_quota")) return FOLDER;
    if (!strncmp(name, "xt_quota/", 9)) {  // how much may still be sent, by name. Android 13 crashes if it can't set one.
        if (f) fprintf(f, "%lld\n", INT64_MAX);
        return CONTROL;
    }
    if (!listed(net_files, name)) return NONE;
    if (!f) return TEXT;
    if (IS("dev")) fprintf(f, "Inter-|   Receive                                                |  Transmit\n face |bytes    packets errs drop fifo frame compressed multicast|bytes    packets errs drop fifo colls carrier compressed\n"
        "    lo:       0       0    0    0    0     0          0         0        0       0    0    0    0     0       0          0\n  eth0:       0       0    0    0    0     0          0         0        0       0    0    0    0     0       0          0\n");
    else if (IS("route")) fprintf(f, "Iface\tDestination\tGateway \tFlags\tRefCnt\tUse\tMetric\tMask\t\tMTU\tWindow\tIRTT\n"
                 "eth0\t00000000\t0102000A\t0003\t0\t0\t0\t00000000\t0\t0\t0\n"  // the way out: 10.0.2.1
                 "eth0\t0002000A\t00000000\t0001\t0\t0\t0\t00FFFFFF\t0\t0\t0\n");
    else if (IS("arp")) fprintf(f, "IP address       HW type     Flags       HW address            Mask     Device\n");
    else if (IS("psched")) fprintf(f, "000003e8 00000040 000f4240 3b9aca00\n");
    else if (IS("unix")) fprintf(f, "Num       RefCount Protocol Flags    Type St Inode Path\n");
    else if (IS("netlink")) fprintf(f, "sk               Eth Pid        Groups   Rmem     Wmem     Dump  Locks    Drops    Inode\n");
    else if (!IS("if_inet6") && !IS("snmp") && !IS("sockstat")) fprintf(f, "  sl  local_address rem_address   st tx_queue rx_queue tr tm->when retrnsmt   uid  timeout inode\n");
    return TEXT;
}

static int general_file(const char *name, FILE *f) {
    if (IS("sys") || IS("pressure") || IS("net")) return FOLDER;
    if (IS("self") || IS("thread-self") || IS("mounts")) return LINK;
    if (!strncmp(name, "net/", 4)) return net_file(name + 4, f);
    if (IS("sysrq-trigger")) return CONTROL;
    if (IS("kmsg")) return TEXT;
    if (IS("pressure/memory") || IS("pressure/cpu") || IS("pressure/io")) {
        if (f) fprintf(f, "some avg10=0.00 avg60=0.00 avg300=0.00 total=0\nfull avg10=0.00 avg60=0.00 avg300=0.00 total=0\n");
        return CONTROL;
    }
    static const struct { const char *name, *text; } fixed[] = {
        {"sys/kernel/pid_max", "4194304\n"}, {"sys/kernel/osrelease", "6.6.0-droidcrate-engine\n"}, {"sys/kernel/ostype", "Linux\n"},
        {"sys/kernel/random/entropy_avail", "256\n"}, {"sys/kernel/random/poolsize", "256\n"}, {"sys/kernel/cap_last_cap", "40\n"},
        {"sys/kernel/threads-max", "30428\n"}, {"sys/kernel/ngroups_max", "65536\n"}, {"sys/fs/file-max", "1000000\n"}, {"sys/fs/nr_open", "1048576\n"},
        {"sys/fs/pipe-max-size", "1048576\n"}, {"sys/net/core/somaxconn", "4096\n"}, {"sys/vm/overcommit_memory", "1\n"}, {"sys/vm/max_map_count", "65530\n"},
        {"sys/net/ipv4/tcp_rmem", "4096 131072 6291456\n"}, {"sys/net/ipv4/tcp_wmem", "4096 16384 4194304\n"}, {"sys/net/ipv4/ip_local_port_range", "32768 60999\n"},
        {"filesystems", "nodev\tsysfs\nnodev\ttmpfs\nnodev\tproc\nnodev\tcgroup2\nnodev\tbinder\nnodev\tfuse\n\text4\n"},
        {"version", "Linux version 6.6.0-droidcrate-engine (droidcrate) #1 SMP PREEMPT\n"}, {"modules", ""}, {"misc", ""}, {"partitions", "major minor  #blocks  name\n\n"},
        {"devices", "Character devices:\n  1 mem\n  5 /dev/tty\n 10 misc\n\nBlock devices:\n  7 loop\n"}, {"diskstats", ""},
        {"swaps", "Filename\t\t\t\tType\t\tSize\t\tUsed\t\tPriority\n"}, {"loadavg", "0.10 0.10 0.10 1/400 1000\n"},
        {"cgroups", "#subsys_name\thierarchy\tnum_cgroups\tenabled\ncpuset\t0\t1\t1\ncpu\t0\t1\t1\nmemory\t0\t1\t0\nfreezer\t0\t1\t1\n"},
    };
    if (IS("config.gz")) {  // packed: "# CONFIG_VMAP_STACK is not set". Android's system server only wants it to be there.
        static const char packed[] = "\037\213\010\000\000\000\000\000\000\003\001\037\000\340\377# CONFIG_VMAP_STACK is not set\012\273J\347\262\037\000\000";
        _Static_assert(sizeof packed == 54, "all of it");
        if (f) fwrite(packed, 1, sizeof packed, f);
        return TEXT;
    }
    if (IS("wakelocks") && world->api < 30) {  // what keeps the phone awake: nothing. Without the file it complains all the time
        if (f) fputs("name\tcount\texpire_count\twake_count\tactive_since\ttotal_time\tsleep_time\tmax_time\tlast_change\n", f);
        return TEXT;
    }
    if (f && IS("filesystems")) fputs("nodev\tselinuxfs\n", f);
    for (size_t i = 0; i < sizeof fixed / sizeof *fixed; i++) if (IS(fixed[i].name)) { if (f) fputs(fixed[i].text, f); return TEXT; }
    if (IS("sys/kernel/random/boot_id")) { if (f) fprintf(f, "%s\n", world->boot_id); return TEXT; }
    if (IS("sys/kernel/random/uuid")) {
        uint32_t r[4];
        arc4random_buf(r, sizeof r);
        if (f) fprintf(f, "%08x-%04x-4%03x-a%03x-%04x%08x\n", r[0], r[1] >> 16, r[1] & 0xfff, r[2] >> 20, r[2] & 0xffff, r[3]);
        return TEXT;
    }
    if (IS("uptime")) { uint64_t u = uptime() / 10000000; if (f) fprintf(f, "%llu.%02llu %llu.00\n", u / 100, u % 100, u / 100); return TEXT; }
    long cpus = sysconf(_SC_NPROCESSORS_ONLN);
    if (IS("cpuinfo")) {
        for (long i = 0; f && i < cpus; i++)
            fprintf(f, "processor\t: %ld\nBogoMIPS\t: 48.00\nFeatures\t: fp asimd evtstrm aes pmull sha1 sha2 crc32 atomics fphp asimdhp cpuid asimdrdm jscvt fcma lrcpc dcpop sha3 asimddp sha512\n"
                       "CPU implementer\t: 0x61\nCPU architecture: 8\nCPU variant\t: 0x0\nCPU part\t: 0x000\nCPU revision\t: 0\n\n", i);
        return TEXT;
    }
    if (IS("stat")) {
        host_cpu_load_info_data_t c = {0};
        mach_msg_type_number_t n = HOST_CPU_LOAD_INFO_COUNT;
        if (!f) return TEXT;
        host_statistics(mach_host_self(), HOST_CPU_LOAD_INFO, (host_info_t)&c, &n);
        fprintf(f, "cpu  %u %u %u %u 0 0 0 0 0 0\n", c.cpu_ticks[0], c.cpu_ticks[3], c.cpu_ticks[1], c.cpu_ticks[2]);
        for (long i = 0; i < cpus; i++) fprintf(f, "cpu%ld %u %u %u %u 0 0 0 0 0 0\n", i, c.cpu_ticks[0] / (uint32_t)cpus, c.cpu_ticks[3] / (uint32_t)cpus, c.cpu_ticks[1] / (uint32_t)cpus, c.cpu_ticks[2] / (uint32_t)cpus);
        fprintf(f, "intr 0\nctxt 0\nbtime %llu\nprocesses 1000\nprocs_running 1\nprocs_blocked 0\n", world->started_wall);
        return TEXT;
    }
    if (IS("meminfo") || IS("vmstat") || IS("zoneinfo")) {
        uint64_t total, free_, cached;
        if (!f) return TEXT;
        memory_facts(&total, &free_, &cached);
        if (cached > free_) cached = free_;
        uint64_t now = free_ - cached / 2;
        if (IS("meminfo")) fprintf(f, "MemTotal:       %8llu kB\nMemFree:        %8llu kB\nMemAvailable:   %8llu kB\nBuffers:               0 kB\nCached:         %8llu kB\nSwapCached:            0 kB\nActive:         %8llu kB\n"
            "Inactive:       %8llu kB\nActive(anon):          0 kB\nInactive(anon):        0 kB\nActive(file):   %8llu kB\nInactive(file): %8llu kB\nUnevictable:           0 kB\nMlocked:               0 kB\n"
            "SwapTotal:             0 kB\nSwapFree:              0 kB\nDirty:                 0 kB\nWriteback:             0 kB\nAnonPages:             0 kB\nMapped:                0 kB\nShmem:                 0 kB\n"
            "KReclaimable:          0 kB\nSlab:                  0 kB\nSReclaimable:          0 kB\nSUnreclaim:            0 kB\nKernelStack:           0 kB\nPageTables:            0 kB\nVmallocTotal:   135288315904 kB\n"
            "VmallocUsed:           0 kB\nVmallocChunk:          0 kB\nCmaTotal:              0 kB\nCmaFree:               0 kB\n",
            total >> 10, now >> 10, free_ >> 10, cached >> 11, cached >> 11, cached >> 11, cached >> 12, cached >> 12);
        else if (IS("vmstat")) fprintf(f, "nr_free_pages %llu\nnr_inactive_file %llu\nnr_active_file %llu\nworkingset_refault 0\nworkingset_refault_file 0\npgpgin 0\npgpgout 0\npswpin 0\npswpout 0\npgfault 0\npgmajfault 0\n"
            "pgscan_kswapd 0\npgscan_direct 0\npgscan_direct_throttle 0\npgsteal_kswapd 0\noom_kill 0\n", now / world->page, cached / 2 / world->page, cached / 2 / world->page);
        else fprintf(f, "Node 0, zone   Normal\n  per-node stats\n      nr_inactive_anon 0\n      nr_active_anon 0\n      nr_inactive_file %llu\n      nr_active_file %llu\n  pages free     %llu\n        boost    0\n        min      2816\n"
            "        low      3520\n        high     4224\n        spanned  %llu\n        present  %llu\n        managed  %llu\n        protection: (0, 0, 0, 0)\n      nr_free_pages %llu\n",
            cached / 2 / world->page, cached / 2 / world->page, now / world->page, total / world->page, total / world->page, total / world->page, now / world->page);
        return TEXT;
    }
    return NONE;
}

// What this path is. With `f` a file's text is written there.
static int look(const char *guest, FILE *f) {
    char folder[256];
    const char *name;
    if (!strncmp(guest, "/proc", 5) && (!guest[5] || guest[5] == '/')) {
        if (!guest[5]) return FOLDER;
        char *end;
        long id = strtol(guest + 6, &end, 10);
        if (end == guest + 6 || (*end && *end != '/')) return general_file(guest + 6, f);
        struct proc *p = proc_find(pid_out((int)id));
        int tid = (int)id;
        struct task *k = p ? NULL : task_find(tid);
        if (k) p = proc_find(k->pid);
        if (!p || (p != me && kill(p->pid, 0) < 0 && errno == ESRCH)) return NONE;
        if (!*end) return FOLDER;
        name = end + 1;
        if (!strncmp(name, "task/", 5)) {
            tid = (int)strtol(name + 5, &end, 10);
            k = task_find(tid);
            if (pid_out(tid) != p->pid && (!k || k->pid != p->pid)) return NONE;
            if (!*end) return FOLDER;
            name = end + 1;
        }
        if (!strncmp(name, "fd/", 3)) return LINK;
        if (!strncmp(name, "fdinfo/", 7)) { if (f) fprintf(f, "pos:\t0\nflags:\t02\nmnt_id:\t15\n"); return TEXT; }
        int r = process_file(p, tid, name, f);
        return r == -1 ? net_file(name + 4, f) : r;
    }
    if (!strncmp(guest, "/dev/", 5)) {
        name = strrchr(guest, '/') + 1;
        if (f && IS("cpus")) fprintf(f, "0-%ld\n", sysconf(_SC_NPROCESSORS_ONLN) - 1);
        if (f && IS("mems")) fprintf(f, "0\n");
        return CONTROL;
    }
    if (selinux_asks(guest)) return CONTROL;
    if (cgroup_file(guest, folder, &name) && listed(cgroup_files, name)) {
        char dir[512];
        snprintf(dir, sizeof dir, "%.*s", (int)(name - 1 - guest), guest);
        if (!folder_exists(dir)) return NONE;
        if (!f) return CONTROL;
        int pids[MAX_PROCS];
        if (IS("cgroup.procs") || IS("cgroup.threads")) { int n = cgroup_members(folder, false, pids, MAX_PROCS); for (int i = 0; i < n; i++) fprintf(f, "%d\n", pid_in(pids[i])); }
        else if (IS("cgroup.events")) fprintf(f, "populated %d\nfrozen 0\n", cgroup_members(folder, true, pids, 1));
        else if (IS("cgroup.controllers")) fprintf(f, "cpuset cpu io memory pids\n");
        else if (IS("cgroup.type")) fprintf(f, "domain\n");
        else if (IS("cgroup.freeze")) fprintf(f, "0\n");
        return CONTROL;
    }
    if (!strncmp(guest, "/sys/devices/system/cpu/", 24)) {
        name = guest + 24;
        if (IS("possible") || IS("present") || IS("online")) { if (f) fprintf(f, "0-%ld\n", sysconf(_SC_NPROCESSORS_ONLN) - 1); return TEXT; }
    }
    return NONE;
    #undef IS
}

// ---- writing -----------------------------------------------------------------------------------

struct control { char path[600], answer[256]; size_t left; };

long control_write(struct file *file, const char *buf, uint64_t len) {
    const char *guest = ((struct control *)file->data)->path, *name = strrchr(guest, '/') + 1;
    char text[128], folder[256];
    snprintf(text, sizeof text, "%.*s", len < 127 ? (int)len : 127, buf);
    const char *cg;
    if (selinux_asks(guest)) {
        char question[1024];
        snprintf(question, sizeof question, "%.*s", (int)len, buf);
        struct control *c = file->data;
        selinux_answer(guest, question, c->answer);
        c->left = strcmp(name, "user") ? strlen(c->answer) : 3 + strlen(c->answer + 2);
        return (long)len;
    }
    if (cgroup_file(guest, folder, &cg)) {
        int pid = atoi(text);
        struct proc *p = pid ? proc_find(pid_out(pid)) : me;
        if (!strcmp(name, "cgroup.procs")) {
            if (!p) return -3;
            strlcpy(p->cgroup, folder, sizeof p->cgroup);
        } else if (!strcmp(name, "cgroup.kill")) {
            int pids[MAX_PROCS], n = cgroup_members(folder, true, pids, MAX_PROCS);
            for (int i = 0; i < n; i++) kill(pids[i], SIGKILL);
            for (int i = 0; i < n; i++) trace_killed(pids[i]);
        }
        return (long)len;
    }
    int id = !strncmp(guest, "/proc/", 6) ? atoi(guest + 6) : 0;
    struct proc *p = id ? proc_find(pid_out(id)) : NULL;
    if (id && !p) { struct task *k = task_find(id); if (k) p = proc_find(k->pid); }
    if (p && !strcmp(name, "oom_score_adj")) p->oom_adj = atoi(text);
    else if (p && !strcmp(name, "comm")) {
        text[strcspn(text, "\n")] = 0;
        const char *task = strstr(guest, "/task/");
        int tid = task ? atoi(task + 6) : id;
        task_name(tid, text);
        if (pid_out(tid) == p->pid) strlcpy(p->name, text, sizeof p->name);
        struct thread *t = thread_find(tid);
        if (t) strlcpy(t->name, text, sizeof t->name);
    } else if (p && strstr(guest, "/attr/")) selinux_write(p, name, buf, len);
    return (long)len;
}
long control_read(struct file *file, char *buf, uint64_t len) {
    struct control *c = file->data;
    size_t n = c->left < len ? c->left : len;
    memcpy(buf, c->answer, n);
    c->left = 0;
    return (long)n;
}

// ---- folders -----------------------------------------------------------------------------------

struct folder { char path[1024]; char *names; size_t used, room; int count, at; size_t at_byte; };  // each: type, name, 0

static void add(struct folder *d, uint8_t type, const char *name) {
    size_t n = strlen(name) + 2;
    for (size_t at = 0; at < d->used; at += strlen(d->names + at + 1) + 2) if (!strcmp(d->names + at + 1, name)) return;
    if (d->used + n > d->room) d->names = keep_more(d->names, d->room = d->room * 2 + n + 1024);
    d->names[d->used] = (char)type;
    memcpy(d->names + d->used + 1, name, n - 1);
    d->used += n;
    d->count++;
}
static void add_list(struct folder *d, const char *list) {
    char name[64], path[1200];
    while (*list) {
        size_t n = strcspn(list, " ");
        snprintf(name, sizeof name, "%.*s", (int)n, list);
        snprintf(path, sizeof path, "%s/%s", d->path, name);
        int k = look(path, NULL);
        add(d, k == FOLDER ? DT_DIR : k == LINK ? DT_LNK : DT_REG, name);
        list += n + (list[n] == ' ');
    }
}

static pthread_mutex_t fds_lock = PTHREAD_MUTEX_INITIALIZER;
void folders_after_fork(void) { pthread_mutex_init(&fds_lock, NULL); }
static long folder_open(const char *guest, uint64_t flags) {
    struct folder *d = keep_new(sizeof *d);
    char num[16], host[1024];
    strlcpy(d->path, guest, sizeof d->path);
    add(d, DT_DIR, ".");
    add(d, DT_DIR, "..");
    const char *last = strrchr(guest, '/') + 1;
    if (!strcmp(guest, "/proc")) {
        int pids[MAX_PROCS], n = proc_list(pids, MAX_PROCS);
        add_list(d, general_files);
        for (int i = 0; i < n; i++) { snprintf(num, sizeof num, "%d", pid_in(pids[i])); add(d, DT_DIR, num); }
    } else if (!strncmp(guest, "/proc/", 6) && atoi(guest + 6)) {
        struct proc *p = proc_find(pid_out(atoi(guest + 6)));
        if (!p) { struct task *k = task_find(atoi(guest + 6)); p = k ? proc_find(k->pid) : NULL; }
        int pid = p ? p->pid : 0;
        if (!strcmp(last, "task")) {
            for (int i = 0; i < MAX_THREADS; i++) if (world->tasks[i].tid && world->tasks[i].pid == pid) { snprintf(num, sizeof num, "%d", world->tasks[i].tid); add(d, DT_DIR, num); }
        } else if (!strcmp(last, "fd") || !strcmp(last, "fdinfo")) {
            static struct proc_fdinfo fds[4096];
            pthread_mutex_lock(&fds_lock);
            int n = proc_pidinfo(pid, PROC_PIDLISTFDS, 0, fds, sizeof fds) / (int)sizeof *fds;
            for (int i = 0; i < n; i++) if (fds[i].proc_fd < HIGH_FILES) { snprintf(num, sizeof num, "%d", fds[i].proc_fd); add(d, last[2] ? DT_REG : DT_LNK, num); }
            pthread_mutex_unlock(&fds_lock);
        } else if (!strcmp(last, "ns")) add_list(d, "cgroup ipc mnt net pid user uts");
        else if (!strcmp(last, "attr")) add_list(d, "current exec fscreate keycreate prev sockcreate");
        else if (!strcmp(last, "net")) add_list(d, net_files);
        else add_list(d, strstr(guest, "/task/") ? task_files : process_files);
    } else if (!strcmp(guest, "/proc/pressure")) add_list(d, "cpu io memory");
    else if (!strcmp(guest, "/proc/net")) add_list(d, net_files);
    else if (cgroup_root(guest)) add_list(d, cgroup_files);
    // and what is on the disk
    DIR *disk = path_host(-100, guest, 0, host) ? NULL : opendir(host);
    for (struct dirent *e; disk && (e = readdir(disk));) add(d, e->d_type, e->d_name);
    if (disk) closedir(disk);
    int fd = kqueue();
    if (fd < 0) return err(-1);
    return file_add(fd, FILE_FOLDER, flags, d) ? fd : -24;
}
const char *folder_path(struct file *f) { return ((struct folder *)f->data)->path; }
void folder_close(void *data) { keep_free(((struct folder *)data)->names); keep_free(data); }

long folder_read(struct file *f, void *out, uint64_t size) {
    struct entry { uint64_t ino; int64_t off; uint16_t len; uint8_t type; char name[]; } __attribute__((packed));
    struct folder *d = f->data;
    char *at = out;
    while (d->at_byte < d->used) {
        const char *name = d->names + d->at_byte + 1;
        size_t n = strlen(name), len = (19 + n + 1 + 7) & ~7ul;
        if ((size_t)(at - (char *)out) + len > size) { if (at == (char *)out) return -22; break; }
        struct entry *o = (struct entry *)at;
        o->ino = 100 + (uint64_t)d->at; o->off = ++d->at; o->len = (uint16_t)len; o->type = (uint8_t)name[-1];
        memset(o->name + n, 0, len - 19 - n);
        memcpy(o->name, name, n);
        at += len;
        d->at_byte += n + 2;
    }
    return at - (char *)out;
}
long folder_seek(struct file *f, int64_t to) {
    struct folder *d = f->data;
    for (d->at = 0, d->at_byte = 0; d->at < to && d->at_byte < d->used; d->at++) d->at_byte += strlen(d->names + d->at_byte + 1) + 2;
    return d->at;
}

// ---- what the file calls use -------------------------------------------------------------------

static bool ours(const char *guest) { return !strncmp(guest, "/proc", 5) || !strncmp(guest, "/sys", 4) || cgroup_root(guest) || old_cgroup_file(guest); }

long proc_open(struct thread *t, const char *guest, int flags) {
    if (!strcmp(guest, "/dev/binderfs/features/extended_error")) return temp_file("1\n", 2);
    if (!ours(guest)) return -1000;
    int kind = look(guest, NULL);
    if (kind == LINK) {
        const char *fd = strstr(guest, "/fd/");
        if (!fd) return -1000;
        struct proc *p = proc_find(pid_out(atoi(guest + 6)));
        int old = atoi(fd + 4), new = -1;
        char host[MAXPATHLEN];
        struct stat s;
        if (p != me) {
            struct vnode_fdinfowithpath v;
            if (!p || proc_pidfdinfo(p->pid, old, PROC_PIDFDVNODEPATHINFO, &v, sizeof v) != sizeof v) return -13;
            new = open(v.pvip.vip_path, (flags & 3) | O_CLOEXEC);
        } else {
            if (file_at((uint64_t)old)) { new = fcntl(old, F_DUPFD_CLOEXEC, 0); if (new >= 0) file_copy(old, new); return err(new); }
            if (!fstat(old, &s) && S_ISREG(s.st_mode) && fcntl(old, F_GETPATH, host) == 0) new = open(host, (flags & (3 | O_TRUNC | O_APPEND)) | O_CLOEXEC);
            if (new < 0) new = fcntl(old, F_DUPFD_CLOEXEC, 0);
        }
        return err(new);
    }
    if (kind == NONE) return -1000;
    if (kind == FOLDER) return (flags & 3) ? -21 : folder_open(guest, flags & O_CLOEXEC ? 02000000 : 0);
    if (flags & O_DIRECTORY) return -20;
    size_t len = strlen(guest);
    if (len > 4 && !strcmp(guest + len - 4, "/mem") && !strncmp(guest, "/proc/", 6)) {
        int id = atoi(guest + 6), fd;
        struct task *k = proc_find(pid_out(id)) ? NULL : task_find(id);
        struct memory_file *m = keep_new(sizeof *m);
        m->pid = k ? k->pid : pid_out(id);
        if ((fd = kqueue()) < 0) return err(-1);
        return file_add(fd, FILE_MEMORY, flags & O_CLOEXEC ? 02000000 : 0, m) ? fd : -24;
    }
    if (kind == CONTROL && flags & 3) {
        struct control *c = keep_new(sizeof *c);
        strlcpy(c->path, guest, sizeof c->path);
        int fd = kqueue();
        if (fd < 0) return err(-1);
        return file_add(fd, FILE_CONTROL, flags & O_CLOEXEC ? 02000000 : 0, c) ? fd : -24;
    }
    if (flags & 3) return -13;
    if (!strcmp(guest, "/proc/kmsg")) {  // the kernel never has news
        int fd = fifo_new(flags & O_NONBLOCK);
        if (fd >= 0 && flags & O_CLOEXEC) fcntl(fd, F_SETFD, FD_CLOEXEC);
        return err(fd);
    }
    char *text = NULL;
    size_t size = 0;
    FILE *f = open_memstream(&text, &size);
    look(guest, f);
    fclose(f);
    int fd = temp_file(text, size);
    free(text);
    if (fd >= 0 && !(flags & O_CLOEXEC)) fcntl(fd, F_SETFD, 0);
    if (strstr(guest, "/mount")) fchmod(fd, 01400);  // epoll takes this one, and stays silent: changes aren't reported
    return fd;
}

long proc_stat(const char *guest, struct owner *o) {
    if (!ours(guest)) return -1000;
    int kind = look(guest, NULL);
    if (kind == NONE) return -1000;
    *o = (struct owner){0, 0, kind == FOLDER ? S_IFDIR | 0555 : kind == LINK ? S_IFLNK | 0777 : S_IFREG | (kind == CONTROL ? 0644 : 0444)};
    struct proc *p = !strncmp(guest, "/proc/", 6) ? proc_find(pid_out(atoi(guest + 6))) : NULL;
    if (p) { o->uid = p->uid[1]; o->gid = p->gid[1]; }
    return 0;
}

long proc_readlink(const char *guest, char out[1024]) {
    if (strncmp(guest, "/proc/", 6)) return -1000;
    if (!strcmp(guest, "/proc/self")) return snprintf(out, 1024, "%d", pid_in(getpid()));
    if (!strcmp(guest, "/proc/thread-self")) return snprintf(out, 1024, "%d/task/%d", pid_in(getpid()), thread_self()->tid);
    if (!strcmp(guest, "/proc/mounts")) return snprintf(out, 1024, "self/mounts");
    if (!strcmp(guest, "/proc/net")) return snprintf(out, 1024, "self/net");
    char *end;
    int id = (int)strtol(guest + 6, &end, 10);
    if (end == guest + 6 || *end != '/') return -1000;
    struct proc *p = proc_find(pid_out(id));
    if (!p) { struct task *k = task_find(id); p = k ? proc_find(k->pid) : NULL; }
    if (!p) return -1000;
    const char *name = end + 1;
    if (!strncmp(name, "task/", 5)) { name = strchr(name + 5, '/'); if (!name) return -1000; name++; }
    if (!strcmp(name, "exe")) return *p->exe ? (long)strlcpy(out, p->exe, 1024) : -2;
    if (!strcmp(name, "cwd")) return (long)strlcpy(out, p->cwd, 1024);
    if (!strcmp(name, "root")) return (long)strlcpy(out, "/", 1024);
    if (!strncmp(name, "ns/", 3)) return snprintf(out, 1024, "%s:[%ld]", name + 3, 4026531840 + (strcmp(name + 3, "mnt") ? 0 : p->own_mounts ? p->pid : p->ns));
    if (strncmp(name, "fd/", 3)) return -1000;
    int fd = atoi(name + 3);
    struct stat s;
    if (p != me) {
        struct vnode_fdinfowithpath v;
        if (proc_pidfdinfo(p->pid, fd, PROC_PIDFDVNODEPATHINFO, &v, sizeof v) == sizeof v) return path_guest(v.pvip.vip_path, out);
        return snprintf(out, 1024, "socket:[%d]", fd);
    }
    struct file *f = file_at((uint64_t)fd);
    static const char *const kinds[] = {[FILE_EVENT] = "[eventfd]", [FILE_TIMER] = "[timerfd]", [FILE_EPOLL] = "[eventpoll]", [FILE_SIGNAL] = "[signalfd]", [FILE_WATCH] = "inotify"};
    if (f && f->kind == FILE_FOLDER) return (long)strlcpy(out, folder_path(f), 1024);
    if (f && f->kind == FILE_CONTROL) return (long)strlcpy(out, ((struct control *)f->data)->path, 1024);
    if (f && f->kind == FILE_BINDER) return (long)strlcpy(out, "/dev/binderfs/binder", 1024);
    if (f && f->kind < (int)(sizeof kinds / sizeof *kinds) && kinds[f->kind]) return snprintf(out, 1024, "anon_inode:%s", kinds[f->kind]);
    if (fstat(fd, &s) < 0) return -2;
    if (S_ISSOCK(s.st_mode)) return snprintf(out, 1024, "socket:[%llu]", s.st_ino % 1000000 + 1000);
    if (S_ISFIFO(s.st_mode)) return snprintf(out, 1024, "pipe:[%llu]", s.st_ino % 1000000 + 1000);
    int r = path_of_fd(fd, out);
    if (r >= 0 && !s.st_nlink) strlcpy(out, strstr(out, "/dce.") ? "/memfd:shared (deleted)" : out, 1024);
    return r >= 0 ? (long)strlen(out) : -2;
}
