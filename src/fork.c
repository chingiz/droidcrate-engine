// Android 7 to 9: keeping register x18, and a fork that keeps it too.
//
// Code for these versions uses x18 like any other register, but macOS clears it whenever a thread loses the CPU. It
// doesn't for programs that say they were built before macOS 13, and build/droidcrate-engine-old says so. A forked
// child loses that again, because macOS only looks when a program is started. So here the child is a newly started
// engine, which clones its parent's memory: like a real fork, pages are only copied once somebody writes to them.
//
// What Android has mapped, and what the engine has to remember about it, is all above HERE. What macOS's own libraries
// keep for themselves is below, and stays with the process it belongs to. That needs the engine at the same address in
// every process, so it is started without address randomization. macOS's libraries, stacks and memory are still random.
#include <errno.h>
#include <fcntl.h>
#include <libproc.h>
#include <mach-o/dyld.h>
#include <mach-o/getsect.h>
#include <mach-o/ldsyms.h>
#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <signal.h>
#include <spawn.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>
#include "binder.h"
#include "world.h"

#define HERE 0x7000000000ull
#define HERE_END 0x600000000000ull
#define NO_ASLR 0x0100   // _POSIX_SPAWN_DISABLE_ASLR
extern char **environ;

#ifdef KEEP_X18
const uint64_t place = HERE;
#else
const uint64_t place = 0;
#endif

// ---- memory for what the engine has to remember ------------------------------------------------

// Blocks of 32, 64, 128 … bytes; a freed one is used again for the same size.
struct block { uint64_t size; struct block *next; };
static struct { char *at, *end; struct block *spare[48]; } keep;
static pthread_mutex_t keep_lock = PTHREAD_MUTEX_INITIALIZER;

void *keep_new(size_t n) {
    if (!place) return calloc(1, n);
    int k = 5;
    while ((1ull << k) < n + sizeof(struct block)) k++;
    size_t size = 1ull << k;
    pthread_mutex_lock(&keep_lock);
    struct block *b = keep.spare[k];
    if (b) {
        keep.spare[k] = b->next;
        memset(b, 0, size);
    } else if (size > 256 << 10) {
        b = mmap((void *)place, PAGE_UP(size), PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    } else {
        if ((size_t)(keep.end - keep.at) < size) {
            keep.at = mmap((void *)place, 1 << 20, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
            if (keep.at == MAP_FAILED) die("out of memory");
            keep.end = keep.at + (1 << 20);
        }
        b = (struct block *)keep.at;
        keep.at += size;
    }
    pthread_mutex_unlock(&keep_lock);
    if (b == MAP_FAILED) return NULL;
    b->size = size;
    return b + 1;
}
void keep_free(void *p) {
    if (!place) { free(p); return; }
    if (!p) return;
    struct block *b = (struct block *)p - 1;
    int k = __builtin_ctzll(b->size);
    pthread_mutex_lock(&keep_lock);
    b->next = keep.spare[k];
    keep.spare[k] = b;
    pthread_mutex_unlock(&keep_lock);
}
void *keep_more(void *p, size_t n) {
    if (!place) return realloc(p, n);
    size_t had = p ? ((struct block *)p - 1)->size - sizeof(struct block) : 0;
    if (n <= had) return p;
    void *more = keep_new(n);
    if (more && p) memcpy(more, p, had);
    keep_free(p);
    return more;
}

// ---- starting the engine at its fixed address --------------------------------------------------

// Like execve(opt.engine, …). Returns an errno if it fails.
int engine_exec(char **argv, char **envp) {
    if (!place) { execve(opt.engine, argv, envp); return errno; }
    posix_spawnattr_t a;
    posix_spawnattr_init(&a);
    posix_spawnattr_setflags(&a, POSIX_SPAWN_SETEXEC | NO_ASLR);
    int e = posix_spawn(NULL, opt.engine, NULL, &a, argv, envp);
    posix_spawnattr_destroy(&a);
    return e;
}
void engine_settle(char **argv, char **envp) {
    if (place && _dyld_get_image_vmaddr_slide(0)) die("can't start at a fixed address: %s", strerror(engine_exec(argv, envp)));
}

// ---- parent and child --------------------------------------------------------------------------

// What the child has to know. It is part of the memory that it clones.
static struct {
    struct thread *t;
    uint64_t tp, a, b, d, e;
    int parent, closing_n;
    int *closing;      // descriptors with FD_CLOEXEC, which is switched off while the child starts
} hand;

struct letter { mach_msg_header_t h; mach_msg_body_t body; mach_msg_port_descriptor_t ports[2]; };
struct letter_in { struct letter l; mach_msg_max_trailer_t trailer; };
enum { HELLO = 0xdce0, CLONE, DONE };

static kern_return_t letter_send(mach_port_t to, int id, mach_port_t one, mach_port_t two) {
    struct letter l = {.h = {.msgh_bits = MACH_MSGH_BITS_SET(MACH_MSG_TYPE_COPY_SEND, 0, 0, MACH_MSGH_BITS_COMPLEX), .msgh_size = sizeof l,
        .msgh_remote_port = to, .msgh_id = id}, .body = {2}};
    for (int i = 0; i < 2; i++)
        l.ports[i] = (mach_msg_port_descriptor_t){.name = i ? two : one, .disposition = MACH_MSG_TYPE_COPY_SEND, .type = MACH_MSG_PORT_DESCRIPTOR};
    return mach_msg(&l.h, MACH_SEND_MSG, sizeof l, 0, 0, 0, 0);
}
// Wait for this message; `from` is who sends it. False if that process ended.
static bool letter_get(mach_port_t at, int id, pid_t from, mach_port_t out[2]) {
    for (;;) {
        struct letter_in m = {0};
        kern_return_t k = mach_msg(&m.l.h, MACH_RCV_MSG | MACH_RCV_TIMEOUT, 0, sizeof m, at, 200, 0);
        if (k == MACH_RCV_TIMED_OUT) {
            siginfo_t i = {0};
            if (from ? waitid(P_PID, (id_t)from, &i, WEXITED | WNOHANG | WNOWAIT) < 0 || i.si_pid : getppid() == 1) return false;
        } else if (!k && m.l.h.msgh_id == id && m.l.body.msgh_descriptor_count == 2) {
            for (int n = 0; n < 2; n++) out[n] = m.l.ports[n].name;
            return true;
        } else if (!k) mach_msg_destroy(&m.l.h);
    }
}
static mach_port_t port_new(void) {
    mach_port_t p = 0;
    mach_port_options_t o = {.flags = MPO_INSERT_SEND_RIGHT};
    if (mach_port_construct(mach_task_self(), &o, 0, &p)) die("no more Mach ports");
    return p;
}
static void port_done(mach_port_t p) { mach_port_destruct(mach_task_self(), p, -1, 0); }

// Start the child. It gets every descriptor except the kqueues, which don't survive a fork either.
static int child_start(pid_t *pid, mach_port_t at) {
    posix_spawnattr_t a;
    posix_spawnattr_init(&a);
    posix_spawnattr_setflags(&a, NO_ASLR);
    mach_ports_register(mach_task_self(), (mach_port_t[]){at}, 1);  // it inherits this
    int room = proc_pidinfo(getpid(), PROC_PIDLISTFDS, 0, NULL, 0) + 64 * (int)sizeof(struct proc_fdinfo);
    struct proc_fdinfo *fds = malloc((size_t)room);
    int n = proc_pidinfo(getpid(), PROC_PIDLISTFDS, 0, fds, room) / (int)sizeof *fds;
    hand.closing = keep_new((size_t)(n + 1) * sizeof(int));
    hand.closing_n = 0;
    for (int i = 0; i < n; i++) {
        if (fds[i].proc_fdtype == PROX_FDTYPE_KQUEUE || !(fcntl(fds[i].proc_fd, F_GETFD) & FD_CLOEXEC)) continue;
        fcntl(fds[i].proc_fd, F_SETFD, 0);
        hand.closing[hand.closing_n++] = fds[i].proc_fd;
    }
    char *argv[] = {opt.engine, "--fork", NULL};
    int e = posix_spawn(pid, opt.engine, NULL, &a, argv, environ);
    mach_ports_register(mach_task_self(), NULL, 0);
    for (int i = 0; i < hand.closing_n; i++) fcntl(hand.closing[i], F_SETFD, FD_CLOEXEC);
    free(fds);
    posix_spawnattr_destroy(&a);
    return e;
}

// Instead of fork(), in the parent. mem_lock() is held. The child goes on in fork_arrive().
pid_t fork_clone(struct thread *t, uint64_t a, uint64_t b, uint64_t d, uint64_t e) {
    pid_t pid = -1;
    mach_port_t at = port_new(), got[2];
    int error = child_start(&pid, at);
    if (error || !letter_get(at, HELLO, pid, got)) {
        port_done(at);
        keep_free(hand.closing);
        if (!error) { waitpid(pid, NULL, 0); error = EAGAIN; }
        errno = error;
        return -1;
    }
    mach_port_t child = got[0];
    hand.t = t;
    hand.tp = (uint64_t)pthread_getspecific(KEY_TP);
    hand.a = a; hand.b = b; hand.d = d; hand.e = e;
    hand.parent = getpid();
    threads_hold(true);                  // nobody may change anything while it is being cloned
    pthread_mutex_lock(&keep_lock);
    letter_send(child, CLONE, mach_task_self(), MACH_PORT_NULL);
    bool ok = letter_get(at, DONE, pid, got);
    pthread_mutex_unlock(&keep_lock);
    threads_hold(false);
    mach_port_deallocate(mach_task_self(), child);
    port_done(at);
    keep_free(hand.closing);
    if (!ok) { waitpid(pid, NULL, 0); errno = ENOMEM; return -1; }
    return pid;
}

// The engine's own variables: whole pages are cloned, the rest is copied.
static bool clone_variables(mach_port_t parent) {
    static const char *const names[] = {"__data", "__bss", "__common"};
    for (int i = 0; i < 3; i++) {
        unsigned long size = 0;
        uint64_t from = (uint64_t)getsectiondata(&_mh_execute_header, "__DATA", names[i], &size), to = from + size;
        if (!size) continue;
        uint64_t start = PAGE_UP(from), end = PAGE_DOWN(to);
        mach_vm_size_t got;
        mach_vm_address_t at = start;
        vm_prot_t cur, max;
        if (start >= end) {
            if (mach_vm_read_overwrite(parent, from, to - from, from, &got)) return false;
        } else if ((start > from && mach_vm_read_overwrite(parent, from, start - from, from, &got))
                || (to > end && mach_vm_read_overwrite(parent, end, to - end, end, &got))
                || mach_vm_remap(mach_task_self(), &at, end - start, 0, VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE, parent, start, TRUE, &cur, &max, VM_INHERIT_COPY)) return false;
    }
    return true;
}

// The child, right after its start
_Noreturn void fork_arrive(void) {
    mach_port_t give = MACH_PORT_NULL, mine = port_new(), got[2] = {0}, *list = NULL;
    mach_msg_type_number_t listed = 0;
    if (!mach_ports_lookup(mach_task_self(), &list, &listed) && listed) give = list[0];
    mach_ports_register(mach_task_self(), NULL, 0);
    if (!give || letter_send(give, HELLO, mine, mine) || !letter_get(mine, CLONE, 0, got)) _exit(125);
    port_done(mine);
    mach_port_t parent = got[0];

    mach_vm_address_t at = HERE;
    mach_vm_size_t len;
    natural_t depth = 0;
    for (;; at += len) {
        struct vm_region_submap_info_64 r;
        mach_msg_type_number_t n = VM_REGION_SUBMAP_INFO_COUNT_64;
        if (mach_vm_region_recurse(parent, &at, &len, &depth, (vm_region_recurse_info_t)&r, &n) || at >= HERE_END) break;
        if (r.inheritance == VM_INHERIT_NONE) continue;
        mach_vm_address_t to = at;
        vm_prot_t cur, max;
        kern_return_t k = mach_vm_remap(mach_task_self(), &to, len, 0, VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE, parent, at, r.inheritance != VM_INHERIT_SHARE,
            &cur, &max, r.inheritance);
        if (k) die("fork: can't clone %#llx-%#llx: %s", at, at + len, mach_error_string(k));
    }
    if (!clone_variables(parent)) die("fork: can't clone the engine's variables");
    letter_send(give, DONE, MACH_PORT_NULL, MACH_PORT_NULL);
    mach_port_deallocate(mach_task_self(), parent);
    mach_port_deallocate(mach_task_self(), give);
    pthread_mutex_init(&keep_lock, NULL);
    mem_after_fork();
    for (int i = 0; i < hand.closing_n; i++) fcntl(hand.closing[i], F_SETFD, FD_CLOEXEC);
    keep_free(hand.closing);
    fork_continue(hand.t, hand.tp, hand.parent, hand.a, hand.b, hand.d, hand.e);
}
