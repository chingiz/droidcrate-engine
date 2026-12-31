// The state that all processes of one Android share, see world.h.
#include <errno.h>
#include <fcntl.h>
#include <libproc.h>
#include <mach/mach_time.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "world.h"

struct world *world;
struct proc *me;
static int fd_world = -1;

// The file: the world, then for each process a page about it and a page with its arguments
#define PROCS_AT PAGE_UP(sizeof(struct world))
#define SLOT (2 * PAGE)
_Static_assert(sizeof(struct proc) <= PAGE, "a process fits in its page");
#define WORLD_SIZE (PROCS_AT + MAX_PROCS * SLOT)
static struct proc *slot_at(int i) { return (struct proc *)((char *)world + PROCS_AT + (size_t)i * SLOT); }
static int slot_of(const struct proc *p) { return (int)(((const char *)p - (char *)world - PROCS_AT) / SLOT); }

// ---- a lock that survives its owner being killed ---------------------------------------------

void shared_lock(_Atomic uint32_t *lock) {  // 0, or the process that has it
    uint32_t mine = (uint32_t)getpid(), free_ = 0;
    for (int tries = 0; !atomic_compare_exchange_weak(lock, &free_, mine); tries++) {
        if (free_ && tries > 200 && tries % 50 == 0 && kill((pid_t)free_, 0) < 0 && errno == ESRCH) {
            if (atomic_compare_exchange_strong(lock, &free_, mine)) return;
        }
        free_ = 0;
        if (tries > 50) usleep(50); else sched_yield();
    }
}
void world_lock(void) { shared_lock(&world->lock); }
void world_unlock(void) { atomic_store(&world->lock, 0); }

// ---- processes ---------------------------------------------------------------------------------

static uint64_t started(int pid) {
    struct proc_bsdinfo i;
    if (proc_pidinfo(pid, PROC_PIDTBSDINFO, 0, &i, sizeof i) != sizeof i) return 0;
    return i.pbi_start_tvsec * 1000000 + i.pbi_start_tvusec;
}

static _Atomic int children[16];     // the last ones that this process forked
struct proc *proc_find(int pid) {
    if (pid <= 0) return NULL;
    for (int tries = 0; tries < 2000; tries++) {
        for (int i = 0; i < MAX_PROCS; i++) if (world->pids[(pid + i) % MAX_PROCS] == pid) return slot_at((pid + i) % MAX_PROCS);
        // A child that was forked a moment ago is still busy putting itself in there.
        bool ours = false;
        for (int i = 0; i < 16; i++) ours |= children[i] == pid;
        if (!ours) return NULL;
        usleep(50);
    }
    return NULL;
}
void proc_forked(int pid) { static _Atomic unsigned n; children[n++ % 16] = pid; }

static bool dead(int pid) { return kill(pid, 0) < 0 && errno == ESRCH; }

// `like`: what the others get to see from the first moment on, or NULL
static struct proc *slot_new(int pid, const struct proc *like) {
    world_lock();
    int at = -1;
    for (int i = 0; i < MAX_PROCS; i++) if (world->pids[(pid + i) % MAX_PROCS] == pid) at = (pid + i) % MAX_PROCS;
    for (int i = 0; at < 0 && i < MAX_PROCS; i++) if (!world->pids[(pid + i) % MAX_PROCS]) at = (pid + i) % MAX_PROCS;
    for (int i = 0; at < 0 && i < MAX_PROCS; i++) if (dead(world->pids[i])) at = i;
    if (at < 0) { world_unlock(); die("too many processes"); }
    struct proc *p = slot_at(at);
    if (like) {
        atomic_store(&world->pids[at], 0);     // it may be there from another one that had this number
        *p = *like;
    }
    p->pid = pid;
    atomic_store(&world->pids[at], pid);
    world_unlock();
    return p;
}

void proc_gone(int pid) {
    for (int i = 0; i < 16; i++) if (children[i] == pid) children[i] = 0;
    struct proc *p = proc_find(pid);
    if (!p) return;
    for (int i = 0; i < MAX_THREADS; i++) if (world->tasks[i].tid && world->tasks[i].pid == pid) atomic_store(&world->tasks[i].tid, 0);
    atomic_store(&world->pids[slot_of(p)], 0);
}

int proc_list(int *pids, int max) {
    int n = 0;
    for (int i = 0; i < MAX_PROCS && n < max; i++) {
        int pid = world->pids[i];
        if (!pid) continue;
        if (dead(pid)) { proc_gone(pid); continue; }
        pids[n++] = pid;
    }
    return n;
}

// Our own arguments are at a place of their own, so that a forked child can put its page there.
static char *own_args;
char *proc_args(struct proc *p) {
    void *a = mmap(NULL, PAGE, PROT_READ, MAP_SHARED, fd_world, (off_t)(PROCS_AT + (size_t)slot_of(p) * SLOT + PAGE));
    return a == MAP_FAILED ? NULL : a;
}
void proc_args_done(char *a) { if (a) munmap(a, PAGE); }
static void args_map(void) {
    own_args = mmap(own_args ? own_args : (char *)place, PAGE, PROT_READ | PROT_WRITE, MAP_SHARED | (own_args ? MAP_FIXED : 0), fd_world,
                    (off_t)(PROCS_AT + (size_t)slot_of(me) * SLOT + PAGE));
    if (own_args == MAP_FAILED) die("can't map the arguments");
}
char *args_page(void) { return own_args; }

void proc_after_fork(int parent) {
    struct proc *old = me;
    char copy[PAGE];
    memcpy(copy, own_args, sizeof copy);
    // Complete before anybody can find it: our parent may send a signal at once, and it is refused if the user isn't there yet.
    struct proc like = *old;
    like.parent = parent;
    like.tracer = 0;
    like.start = started(getpid());
    me = slot_new(getpid(), &like);
    args_map();
    memcpy(own_args, copy, sizeof copy);
}

// ---- threads -----------------------------------------------------------------------------------

struct task *task_find(int tid) {
    for (int i = 0; i < 256; i++) {
        struct task *t = &world->tasks[(tid + i) % MAX_THREADS];
        if (t->tid == tid) return t;
    }
    return NULL;
}
void task_name(int tid, const char *name) { struct task *t = task_find(tid); if (t) strlcpy(t->name, name, sizeof t->name); }
void task_add(int tid, int pid, const char *name) {
    for (int i = 0; i < 256; i++) {
        struct task *t = &world->tasks[(tid + i) % MAX_THREADS];
        int was = 0;
        if (t->tid != tid && !atomic_compare_exchange_strong(&t->tid, &was, tid)) continue;
        t->pid = pid;
        strlcpy(t->name, name, sizeof t->name);
        return;
    }
}
void task_remove(int tid) { struct task *t = task_find(tid); if (t) atomic_store(&t->tid, 0); }

// ---- opening -----------------------------------------------------------------------------------

// ~/Library/Caches/droidcrate-engine, or "" if that can't be made
static void cache_folder(char out[512]) {
    const char *home = getenv("HOME");
    *out = 0;
    if (!home || *home != '/' || strlen(home) > 400) return;
    snprintf(out, 512, "%s/Library/Caches/droidcrate-engine", home);
    struct stat s;
    if (mkdir(out, 0700) < 0 && (stat(out, &s) < 0 || !S_ISDIR(s.st_mode) || s.st_uid != geteuid())) *out = 0;
}

// A property from the files of Android, before or without starting it
static void from_build(const char *root, const char *name, char out[64]) {
    char path[1200], line[256];
    size_t n = strlen(name);
    *out = 0;
    snprintf(path, sizeof path, "%s/system/build.prop", root);
    FILE *f = fopen(path, "re");
    while (f && !*out && fgets(line, sizeof line, f)) if (!strncmp(line, name, n) && line[n] == '=') sscanf(line + n + 1, "%63s", out);
    if (f) fclose(f);
}
int api_of(const char *root) {
    char api[64];
    from_build(root, "ro.build.version.sdk", api);
    return atoi(api);
}
const char *android_name(const char *root) {
    static char name[80] = "Android ";
    from_build(root, "ro.build.version.release", name + 8);
    if (api_of(root) == 32) strlcat(name, "L", sizeof name);  // 12L calls itself 12
    return name;
}

void world_open(const char *run, const char *root) {
    char path[1100];
    if (run != opt.run) strlcpy(opt.run, run, sizeof opt.run);
    snprintf(path, sizeof path, "%s/world", run);
    mkdir(run, 0700);
    int fd = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (fd < 0) die("can't open %s: %s", path, strerror(errno));
    // Out of the way of Android's numbers, which start low
    int high = fcntl(fd, F_DUPFD_CLOEXEC, HIGH_FILES);
    if (high < 0) high = fcntl(fd, F_DUPFD_CLOEXEC, 200);
    if (high >= 0) { close(fd); fd = high; }
    fd_world = fd;
    struct stat s;
    if (fstat(fd, &s) < 0 || (s.st_size < (off_t)WORLD_SIZE && ftruncate(fd, (off_t)WORLD_SIZE) < 0)) die("can't make %s", path);
    // Far from the program: helper code has to fit within 128 MB of it, and macOS itself keeps 64 MB there
    world = mmap((void *)(place ? place : 0x6000000000), WORLD_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (world == MAP_FAILED) die("can't map %s", path);
    if (!*world->root) {
        if (!root) die("no Android runs in %s", run);
        world_lock();
        if (!*world->root) {
            world->version = (uint32_t)sizeof *world;
            world->started = clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW);
            world->started_wall = (uint64_t)time(NULL);
            uint8_t r[16];
            arc4random_buf(r, sizeof r);
            snprintf(world->boot_id, sizeof world->boot_id, "%02x%02x%02x%02x-%02x%02x-4%01x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x", r[0], r[1], r[2], r[3], r[4], r[5],
                     r[6] & 15, r[7], (r[8] & 0x3f) | 0x80, r[9], r[10], r[11], r[12], r[13], r[14], r[15]);
            cache_folder(world->cache);
            world->api = api_of(root);
            world->page = opt.page ? opt.page : 4096;
            strlcpy(world->root, root, sizeof world->root);
        }
        world_unlock();
    }
    if (world->version != sizeof *world) die("%s belongs to another version of the engine", path);
    strlcpy(opt.root, world->root, sizeof opt.root);
    int pid = getpid();
    uint64_t start = started(pid);
    struct proc *p = proc_find(pid);
    if (!p || p->start != start) {  // not one of ours before
        if (p) proc_gone(pid);
        p = slot_new(pid, NULL);
        memset((char *)p + sizeof p->pid, 0, sizeof *p - sizeof p->pid);
        p->start = start;
        p->parent = getppid();
        p->umask = 022;
        p->caps = ~0ull >> 23;
        p->dumpable = true;
        strlcpy(p->cwd, "/", sizeof p->cwd);
        strlcpy(p->cgroup, "/", sizeof p->cgroup);
        strlcpy(p->label, "u:r:su:s0", sizeof p->label);
    }
    me = p;
    args_map();
}
