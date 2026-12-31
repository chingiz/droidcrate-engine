// droidcrate-engine: runs Android's own arm64 programs as ordinary macOS processes.
#pragma once

// Offsets shared with entry.S
#define REG_X17 136
#define REG_X30 240
#define REG_SP 248
#define REG_PC 256
#define REG_NZCV 264
#define REG_FPSR 272
#define REG_V 288
#define T_HOST_SP 800
#define T_STUB 808
#define T_IN_HOST 816
#define T_FULL 820
#define T_MASK 856
#define T_PENDING 904

// Fixed pthread keys. Patched Android code reads them straight from the thread's key table.
#define KEY_TP 320       // the value Android believes is in TPIDR_EL0
#define KEY_THREAD 321   // struct thread *
#define KEY_ENTRY 322    // address of dce_entry

#ifndef __ASSEMBLER__
#include <pthread.h>
#include <signal.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>
#include <sys/ucontext.h>

#define PAGE 16384ul
#define PAGE_DOWN(x) ((x) & ~(PAGE - 1))
#define PAGE_UP(x) PAGE_DOWN((x) + PAGE - 1)

struct regs {
    uint64_t x[31], sp, pc, nzcv;
    uint32_t fpsr, fpcr;
    uint64_t pad;
    __uint128_t v[32];
};

struct linux_siginfo {
    int32_t signo, err, code, pad;
    union {
        struct { int32_t pid; uint32_t uid; union { int32_t status; uint64_t value; }; } from;
        uint64_t addr;
        uint8_t raw[112];
    };
};

// One Android thread. While Android code runs, nothing of ours is on the host stack:
// a system call switches to it, and leaving the call abandons it.
struct thread {
    struct regs r;            // Android's registers while we handle a system call
    uint64_t host_sp;
    uint64_t stub;            // where to return in the call's stub; 0: go to r.pc
    uint32_t in_host;         // our code runs, also before a new thread begins: signals wait until it looks for them
    uint32_t full;            // restore every register, for returning from a signal handler
    // everything below is only used from C
    int tid;
    pthread_t host;
    struct thread *next;
    uint32_t *clear_tid;
    uint64_t mask;            // blocked Linux signals
    uint64_t alt_sp, alt_size;
    int alt_flags;
    uint64_t unmap_at, unmap_len;  // stack to free once the thread is gone
    _Atomic uint64_t pending;      // signals that arrived while we were in a system call
    struct linux_siginfo info[65];
    char name[16];
    bool no_restart;               // this call isn't repeated after a signal, whatever Android asked for
    uint64_t resumes;              // a stop has interrupted a call that starts again, with this stack pointer (a handler has another)
    int64_t until;                 // when the wait in this call ends (CLOCK_UPTIME_RAW), or 0
    uint32_t reply_port;           // where binder's answers arrive
    _Atomic uint32_t binder_wait;  // waiting for binder: whose, plus one
    uint64_t step;                 // a page with instructions that can't run in their own (step_out)
    uint64_t fault[4];             // the last crash: pc, lr, fp, address
    uint64_t again_at;             // the last fault that wasn't one any more when we looked (allowed_now), and
    uint32_t again;                // which change of memory was the last one then
    struct traced *traced;         // it is traced, see trace.c
    int event;                     // what the tracer has to hear about: a new thread, say
    uint64_t event_message;
    bool stepping, stepped;        // it runs one instruction, or has
    uint64_t svc_at;               // the system call that this instruction is; it runs in a place of ours
    _Atomic bool waiting;          // for a child
    struct own_files *own;         // its own table of descriptors
};
_Static_assert(offsetof(struct regs, sp) == REG_SP && offsetof(struct regs, pc) == REG_PC, "regs");
_Static_assert(offsetof(struct regs, fpsr) == REG_FPSR && offsetof(struct regs, v) == REG_V, "regs");
_Static_assert(offsetof(struct thread, host_sp) == T_HOST_SP && offsetof(struct thread, stub) == T_STUB, "thread");
_Static_assert(offsetof(struct thread, in_host) == T_IN_HOST && offsetof(struct thread, full) == T_FULL, "thread");
_Static_assert(offsetof(struct thread, mask) == T_MASK && offsetof(struct thread, pending) == T_PENDING, "thread");

#define MAX_GROUPS 64
struct file;
struct options {
    char root[1024];          // Android's files, as a real macOS path
    char run[1024];           // the folder with the state its processes share, see world.h
    char engine[1024];        // this program, for execve
    char exe[1024];           // the running program's Android path
    uint64_t stack, stack_end, stack_start;
    int trace;                // print each system call
    uint32_t page;            // the size of Android's pages, for world_open
};
extern struct options opt;

// entry.S
extern char dce_entry[], dce_entry_end[], dce_resume[], dce_resume_end[], dce_recheck[], dce_fault[], dce_full[];
extern _Noreturn void dce_enter(struct thread *t);

// loader.c
int program_load(const char *path, char **argv, char **envp, struct regs *r);
long program_exec(const char *path, char **argv, char **envp);

// patch.c
bool patch_needed(uint64_t start, size_t len);
void patch_drop_unused(uint64_t start, size_t len);
bool mixed_fault(struct thread *t, ucontext_t *u);
bool step_back(struct thread *t, ucontext_t *u);
bool mixed_writable(void);
bool part_writable(uint64_t at);
// Rewrite freshly mapped code, still writable. The helper code goes to `pool` if it fits in `room`, or else somewhere near.
int patch_code(uint64_t start, size_t len, uint64_t pool, size_t room, uint64_t tail, uint64_t tail_end);  // the size of what is at `pool`, 1: it is elsewhere, or -errno
void patch_known(uint64_t start, size_t len, uint64_t pool, size_t pool_len, uint64_t tail, uint64_t tail_end);  // it was rewritten before
bool patched_already(uint64_t start, size_t len);
uint64_t patch_moved(uint64_t pc);     // where the copy of this code is that can run, or 0
bool patch_often(uint64_t pc);         // is it called so often that its page should run instead of being writable?
uint64_t patch_original(uint64_t pc);  // for an address in such a copy: which one Android knows
void patch_forget(uint64_t start, size_t len, bool gone);  // the range is being unmapped, or only written to
void patch_lock(void);
void patch_unlock(void);
void patch_after_fork(void);
uint32_t *stub_return_address(uint64_t stub);
bool patch_in_stub(uint64_t pc);                           // in helper code that has no address of its own for Android
void patch_show(uint64_t at, uint8_t *bytes, uint64_t n);  // make code that was read there look as if it was never rewritten
long patch_put(uint64_t at, uint32_t w);                   // for a debugger: another instruction here

// cache.c
struct code {
    uint64_t engine, dev, ino, size, changed, off, len, bytes, distance;  // what it was made from, and for where
    uint64_t pool;            // the size of its helper code
    char path[1024];          // the macOS path of its source
};
bool cache_key(struct code *k, int fd, uint64_t at, uint64_t len, uint64_t off, uint64_t bytes, uint64_t pool);
bool cache_map(struct code *k, uint64_t at, uint64_t pool, size_t room, int prot);
void cache_store(struct code *k, int source, uint64_t at, uint64_t pool, size_t pool_len);
bool cache_source(const char *file, struct code *k);
void cache_clean(void);

// fork.c
extern const uint64_t place;                         // where memory goes that Android sees or that a child needs; 0: anywhere
void *keep_new(size_t n);                            // malloc for what a child needs too; filled with zeros
void *keep_more(void *p, size_t n);
void keep_free(void *p);
int engine_exec(char **argv, char **envp);
void engine_settle(char **argv, char **envp);
void engine_for(char **argv);                        // boot.c: go on as the build that these Android files need
pid_t fork_clone(struct thread *t, uint64_t a, uint64_t b, uint64_t d, uint64_t e);
_Noreturn void fork_arrive(void);
_Noreturn void fork_continue(struct thread *t, uint64_t tp, int parent, uint64_t a, uint64_t b, uint64_t d, uint64_t e);

// quirks.c
void quirks_apply(int fd, char *code, uint64_t off, uint64_t len);

// sys_mem.c
void mem_lock(void);                                 // held across fork
void mem_unlock(void);
void mem_after_fork(void);
void mem_begin(void);
long mem_poke(uint64_t at, const void *from, uint64_t n);  // for a debugger: write within one page, whether the program may or not
bool step_out(struct thread *t, uint64_t pc, uint64_t data, uint64_t *to);  // run the instruction there in a page of its own
void step_undo(struct thread *t, ucontext_t *u);           // it failed: back to its own place

// path.c
#define P_NOFOLLOW 1
struct place {                // where an Android path leads
    char host[1024];          // the macOS path
    char guest[1024];         // the Android path, without links
    char canon[1024];         // and without bind mounts: mounts are kept under this name
    bool image;               // in Android's own files, which can't change while Android runs
};
int path_find(int dirfd, const char *path, int flags, struct place *p);  // 0 or -errno
int path_host(int dirfd, const char *path, int flags, char out[1024]);   // only the macOS path
int path_guest(const char *host, char out[1024]);    // macOS path -> Android path
int path_of_fd(int fd, char out[1024]);              // Android path of an open file
long path_chdir(const char *guest, const char *host);
const char *path_cwd(void);
int temp_file(const void *data, size_t len);         // an unlinked file with this in it: fd or -errno
struct mount;
uint32_t seals_of(int fd);
bool ashmem_empty(int fd);
void *map_near(uint64_t start, uint64_t end, size_t len);
int mount_add(const struct mount *m);
int mount_remove(const char *at, bool with_children);
void mount_views_split(void);
bool mount_of(const char *guest, struct mount *out);
bool mount_visible(const struct mount *);              // for this process: /apex and /linkerconfig differ between views
bool mount_of_type(const char *type);
struct owner { uint32_t uid, gid; mode_t mode; bool packets; };    // as Android sees them; the mode says what kind of file it is
struct stat;
void owner_get(const struct stat *s, struct owner *o);
int owner_set(int fd, const char *host, const struct owner *o);  // fd < 0: use the path
mode_t owner_mac_mode(mode_t mode, bool folder);
mode_t owner_making(bool folder);                     // make it with this mode, then call owner_new
void owner_settle(int fd, const char *host, struct stat *s);  // before owner_get, for a file that may be brand new
int may_change_folder(const char *host);              // add or remove this file: 0 or an error
int may_open(int fd, const char *host, int flags);
bool owner_allows(const struct owner *o, uint32_t uid, int want);
bool in_shared_storage(const char *host);
void owner_new(int fd, const char *host, mode_t mode, bool folder);

// proc.c: /proc and /sys. -1000: this path isn't one of ours, look at the disk
long proc_open(struct thread *t, const char *guest, int flags);
long proc_stat(const char *guest, struct owner *o);  // 0: it exists
long proc_readlink(const char *guest, char out[1024]);
const char *folder_path(struct file *f);
long folder_read(struct file *f, void *out, uint64_t size);
long folder_seek(struct file *f, int64_t to);

// files.c: descriptors macOS has no equivalent for
#define MAX_FILES 65536
enum { FILE_BINDER = 1, FILE_EVENT, FILE_TIMER, FILE_EPOLL, FILE_FOLDER, FILE_CONTROL, FILE_SIGNAL, FILE_WATCH, FILE_NETLINK, FILE_PACKET, FILE_LOOP, FILE_FUSE, FILE_MEMORY,
       FILE_BLUETOOTH,
       FILE_PATH };  // the last: O_PATH on something that macOS can't open; its data is a struct place
struct file { int kind, uses; _Atomic int nonblock; void *data; struct file *next; };
extern struct file *_Atomic files[MAX_FILES];
static inline struct file *file_at(uint64_t fd) { return fd < MAX_FILES ? files[fd] : NULL; }
struct file *file_add(int fd, int kind, uint64_t flags, void *data);
void file_copy(int from, int to);
void file_adopt(int fd);
void files_adopt_all(void);
int fifo_new(bool nonblock);
long fuse_open(uint64_t flags);
void fuse_hello(int fd);
void file_close(int fd);
long file_read(struct thread *t, int fd, struct file *f, void *buf, uint64_t len);
long file_write(int fd, struct file *f, const void *buf, uint64_t len);
struct memory_file { int pid; uint64_t at; };           // /proc/PID/mem
long memory_pread(struct file *f, void *buf, uint64_t len, uint64_t at, bool write);
void files_after_fork(void);
long control_write(struct file *f, const char *buf, uint64_t len);
long control_read(struct file *f, char *buf, uint64_t len);
void folder_close(void *data);

// mount.c: mounting, loop devices, FUSE
long special_open(uint32_t number, uint64_t flags);
long special_ioctl(int fd, struct file *f, uint32_t cmd, uint64_t arg);  // -1000: nothing special

#define HIGH_FILES 40000     // our own descriptors start here, and Android doesn't get to see them

// socket.c
void socket_adopt(int fd);
void socket_leaves(int fd, uint64_t which);  // both in binder.c
void socket_arrives(uint64_t which);
long packet_read(struct thread *t, int fd, void *buf, uint64_t len);
long packet_write(struct thread *t, int fd, const void *buf, uint64_t len);
long packet_waiting(int fd);

// bluetooth.c
long bluetooth_open(int protocol, uint64_t flags);
long bluetooth_bind(struct file *f, const uint16_t *to, uint64_t len);
long bluetooth_write(struct file *f, const uint8_t *p, uint64_t len);
void bluetooth_close(void *data);

// netlink.c
struct iovec;
struct netlink_header { uint32_t group, len; };      // in front of every message
long netlink_open(int proto, uint64_t flags);
long netlink_bind(struct file *f, const void *a, uint64_t len);
long netlink_name(struct file *f, void *out, uint32_t *len);
long netlink_send(struct file *f, const struct iovec *v, uint64_t count);
long netlink_option(struct file *f, int level, int name, const void *v, uint64_t len);
void netlink_from(uint32_t group, void *out, uint32_t *len);
void netlink_close(void *data);
long net_ioctl(uint32_t cmd, uint64_t arg);
void network_set(bool up);

// boot.c, main.c
int boot(const char *root, int argc, char **argv);
uint32_t pages_given(const char *kilobytes);         // for opt.page
int instance_stop(const char *dir);
void instance_use(const char *dir);
bool instance_running(void);
void instance_engine(char **argv);                   // go on as the build that this instance was started with
int window(const char *dir, const char *title);      // window.c
int camera(const char *dir, const char *what);       // camera.c
void camera_create(void);
void camera_boot(void);
#define CONSCRYPT "/apex/com.android.conscrypt"
void names_start(void);
_Noreturn void program_run(const char *path, char **argv, char **envp, bool restarted);

// binder.c
struct binder;
int binder_device(const char *path);                 // which one this path means, or -1
long binder_open(struct thread *t, int device, uint64_t flags);
long binder_ioctl(struct thread *t, int fd, struct file *f, uint32_t cmd, uint64_t arg);
long binder_map(struct thread *t, struct file *f, uint64_t at, uint64_t len, int prot, bool fixed);
void binder_polled(struct thread *t, struct file *f);
void binder_close(struct binder *b);
void binder_interrupt(struct thread *t);
void binder_after_fork(struct thread *t);

// signal.c
void signals_init(void);
void signals_after_fork(void);
long signal_file_read(int fd, void *buf, uint64_t len);
void signals_after_clone(void);
void dirs_after_clone(void);
void dirs_lock_all(void);
void dirs_unlock_all(void);
void dirs_after_fork(void);
void folders_after_fork(void);
void timers_after_fork(void);
void signals_before_exec(void);
void signals_thread_start(struct thread *t);
bool signals_waiting(struct thread *t);
bool signals_deliver(struct thread *t, long *ret, uint64_t x0, bool restartable);
void signals_queue(struct thread *t, int sig, const struct linux_siginfo *info);
extern uint64_t signal_svc;                          // a system call that single steps use
int signal_next(struct thread *t, struct linux_siginfo *i);
bool signal_act(struct thread *t, struct regs *r, int sig, const struct linux_siginfo *i, int call, bool crash);
void signals_mask(struct thread *t);
int sig_to_mac(int sig);
int sig_to_linux(int sig);

// sys.c
struct thread *thread_self(void);
struct thread *thread_new(void);
struct thread *thread_find(int tid);
void thread_only_me(void);                           // after fork
void threads_hold(bool stop);
int raise_in(struct thread *t, int sig);
void thread_kick(int tid);                           // interrupt it; -1: all that wait for a child. Safe in a signal handler
long wait_child(struct thread *t, int which, int *status, int options, void *usage);
_Noreturn void thread_exit(struct thread *t, int code);
long err(long r);                                    // macOS result -> Linux result
int errno_to_linux(int e);
int linux_tid(void);
const char *syscall_name(unsigned nr);
_Noreturn void die(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void note(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

// trace.c
struct traced;
void trace_kicked(struct thread *t, bool outside);
bool trace_waiting(struct thread *t);
void trace_run(struct thread *t, struct regs *r, int call, int sig, struct linux_siginfo *info);
void trace_step_again(struct thread *t, struct regs *r);
bool trace_before_call(struct thread *t);
int64_t wait_until(struct thread *t, int64_t ns);
bool trace_after_call(struct thread *t, long ret, uint64_t first, int restart);
void trace_begin(struct thread *t, bool program);
void trace_new_thread(struct thread *t, const struct traced *from, uint64_t flags);
void trace_thread_event(struct thread *t, int tid, uint64_t flags);
void trace_forked(struct thread *t, int child, uint64_t flags);
void trace_thread_ends(struct thread *t, int code, bool last);
void trace_process_ends(uint32_t status);
bool trace_send(int tid, const struct linux_siginfo *i);
bool trace_stopped(int tid);
void trace_killed(int pid);
long trace_memory(int pid, uint64_t at, uint8_t *buf, uint64_t n, bool write);
bool trace_any(void);
long trace_wait(struct thread *t, int which, int *status, int options, void *usage);

typedef long (*syscall_fn)(struct thread *t, uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e, uint64_t f);
// own_files.c
void own_files_new(struct thread *t);
void own_files_free(struct thread *t);
void own_files_settle(struct thread *t);
long own_files_call(struct thread *t, unsigned nr, const uint64_t *x, syscall_fn call);

#define SYS(name) long sys_##name(struct thread *t, uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e, uint64_t f)
#define UNUSED (void)t, (void)a, (void)b, (void)c, (void)d, (void)e, (void)f
#endif
