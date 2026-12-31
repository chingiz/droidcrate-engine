// What all processes of one running Android share: who they are, their threads, and what is mounted where.
// It is one file, `world` in the run folder, that every process maps.
#pragma once
#include "engine.h"

#define MAX_PROCS 2048
#define MAX_THREADS 65536
#define MAX_MOUNTS 1024
#define ARGS_SIZE PAGE

// One process. It stays the same across execve.
struct proc {
    int pid;                     // macOS's number
    int parent;                  // who forked it
    uint64_t start;              // when, in microseconds; a number can be used again for another process
    int trace;
    uint32_t umask;
    uint32_t uid[4], gid[4];     // real, effective, saved, for files
    uint32_t groups[MAX_GROUPS], ngroups;
    uint64_t caps;
    int oom_adj;
    int ns;                      // init uses two views of /apex and /linkerconfig, one for early services
    bool own_mounts;             // it asked for a private view of the mounts, and what it changes there is ignored
    bool dumpable;
    _Atomic uint64_t sent;       // signals that another process sent, although they usually are faults (signal.c)
    int tracer;                  // this process traces it
    uint64_t aux[40];            // what its first stack said about it: /proc/PID/auxv
    uint32_t args_len;           // its arguments, in the args page: /proc/PID/cmdline
    char name[16];
    char exe[512], cwd[1024], cgroup[256];
    char label[160], label_next[160], label_files[160];  // see selinux.c
};

struct task { _Atomic int tid; int pid; char name[16]; };

// A thread that another process traces, see trace.c
#define MAX_TRACED 512
struct traced {
    _Atomic int tid;             // Android's number; 0: free
    int pid, tracer;             // macOS's numbers
    uint32_t options;
    bool seized;
    _Atomic bool adopted;        // the thread knows about it
    _Atomic bool news;           // the tracer hasn't heard of the state yet
    _Atomic uint32_t state, want;  // want: it should stop
    _Atomic uint64_t sent;       // signals for it, and what came with the last one
    struct linux_siginfo sender;
    uint32_t status;             // as wait4 says it
    uint64_t message, mask, tp;
    int how, signal;             // how it goes on, and with which signal
    struct linux_siginfo info;
    struct regs r;               // while it stands still
    _Atomic uint32_t turn;       // a question of the tracer: what, where, how much, and the answer
    int op;
    uint64_t at, len;
    long result;
    uint8_t data[4096];
};

#define MAX_RULES 512
struct mount {
    uint32_t id;
    bool bind;                   // `from` is an Android path that is shown here too; otherwise a macOS folder
    int ns;                      // only for processes with this `ns`, plus 1; 0: for all
    bool image;                  // Android's own files: read-only once Android runs
    char at[256], from[768];
    char type[16], device[256], options[128];
};

struct world {
    char root[1024];             // Android's files
    char image[512];             // the folder with the unpacked apexes, "" if they are already in place
    char cache[512];             // where rewritten code is kept, see cache.c
    uint32_t version;
    int api;                     // which Android this is: 24 is Android 7.0, 35 is Android 15
    uint32_t page;               // the size of the memory pages that programs see: 4096, or 16384 as on newer phones
    _Atomic int init;            // the process Android knows as number 1
    _Atomic int ending;          // Android wants a restart (1) or to stop (2)
    bool booted;                 // started by `boot`: there are mounts, and Android's files are read-only
    uint64_t started;            // when, CLOCK_MONOTONIC_RAW in ns
    uint64_t started_wall;       // seconds since 1970
    char boot_id[40];
    struct { _Atomic uint64_t file, at; } quirks[64];  // where the functions of quirks.c are, in each file that has them
    _Atomic uint32_t programs[64];  // network filters that Android believes to run, by kind
    int width, height, dpi;      // the screen
    char trace_name[64];         // --trace-only: print the system calls of programs with this in their path
    bool net_down;               // the network, see netlink.c
    uint8_t net_prefix;
    uint32_t net_address;
    _Atomic uint16_t name_port;  // where Android's name server listens on the Mac, see names.c; in the network's byte order
    _Atomic uint32_t lock;
    _Atomic uint32_t changes;    // odd while the mounts are being changed
    _Atomic uint32_t mounts_n, next_id, next_file, next_ns;
    uint64_t hashes[MAX_MOUNTS];
    uint64_t maybe[64];          // a bit for each hash, to answer "nothing mounted here" quickly
    struct rule { uint16_t len; uint8_t body[158]; } rules[MAX_RULES];  // which route is for whom: only kept, because netd deletes them until none is left
    uint32_t rules_n;
    struct mount mounts[MAX_MOUNTS];
    _Atomic int pids[MAX_PROCS]; // 0: free
    struct task tasks[MAX_THREADS];
    _Atomic uint32_t trace_lock, trace_bell;  // the bell: some traced thread has news
    _Atomic int traced_n;
    struct traced traced[MAX_TRACED];
};
extern struct world *world;
extern struct proc *me;

int api_of(const char *root);                        // the same of a folder with Android's files; 0: unknown
const char *android_name(const char *root);          // "Android 15"
void world_open(const char *run, const char *root);  // root NULL: it exists already
char *args_page(void);                               // ours, ARGS_SIZE bytes
void world_lock(void);
void shared_lock(_Atomic uint32_t *lock);
void world_unlock(void);
struct proc *proc_find(int host_pid);
char *proc_args(struct proc *p);                     // map its args page for reading; proc_args_done() after
void proc_args_done(char *args);
void proc_after_fork(int parent);
void proc_forked(int host_pid);                      // in the parent
void proc_gone(int host_pid);
// selinux.c
void selinux_fill(void (*file)(const char *name, const void *content, size_t size));
bool selinux_asks(const char *path);
void selinux_answer(const char *path, const char *question, char out[256]);
bool selinux_write(struct proc *p, const char *name, const char *text, size_t n);
const char *selinux_read(struct proc *p, const char *name);
const char *selinux_bpf(const char *path, char *out, size_t size);
void selinux_exec(void);

bool in_group(uint32_t gid);
int proc_list(int *pids, int max);                   // macOS numbers of everything alive
void task_add(int tid, int host_pid, const char *name);
void task_remove(int tid);
struct task *task_find(int tid);
void task_name(int tid, const char *name);

// Android's process numbers: the same as macOS's, except that init is 1
static inline int pid_in(int host) { return host && world && host == world->init ? 1 : host; }
static inline int pid_out(int guest) { return guest == 1 && world->init ? world->init : guest; }
