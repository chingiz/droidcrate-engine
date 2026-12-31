// A thread with its own table of descriptors: Linux gives one to a thread that is made without CLONE_FILES. macOS has one
// table for all threads of a process, so such a thread keeps a list of what its numbers stand for. Android's crash handler
// is one: it closes all descriptors first, which the rest of the app must not notice, opens a pipe, and starts crash_dump.
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "engine.h"

#define N 1024                     // numbers from here on are the same as the process's
struct own_files { int host[N]; bool mine[N]; };
SYS(close); SYS(dup); SYS(close_range);
#define CLOSE(fd) sys_close(t, (uint64_t)(fd), 0, 0, 0, 0, 0)

void own_files_new(struct thread *t) {
    struct own_files *o = keep_new(sizeof *o);
    for (int g = 0; g < N; g++) o->host[g] = fcntl(g, F_GETFD) < 0 ? -1 : g;
    t->own = o;
}
void own_files_free(struct thread *t) {
    struct own_files *o = t->own;
    if (!o) return;
    t->own = NULL;
    for (int g = 0; g < N; g++) if (o->mine[g] && o->host[g] >= 0) CLOSE(o->host[g]);
    keep_free(o);
}
// The thread has become a process: now the numbers can be real.
void own_files_settle(struct thread *t) {
    struct own_files *o = t->own;
    if (!o) return;
    t->own = NULL;
    int away[N], flags[N];
    for (int g = 0; g < N; g++) {
        away[g] = o->host[g] < 0 ? -1 : fcntl(o->host[g], F_DUPFD, 2 * N);
        if (away[g] < 0) continue;
        flags[g] = fcntl(o->host[g], F_GETFD);
        file_copy(o->host[g], away[g]);
    }
    sys_close_range(t, 0, 2 * N - 1, 0, 0, 0, 0);
    for (int g = 0; g < N; g++) {
        if (away[g] < 0) continue;
        dup2(away[g], g);
        file_copy(away[g], g);
        fcntl(g, F_SETFD, flags[g]);
        CLOSE(away[g]);
    }
    keep_free(o);
}

static long give(struct thread *t, long fd, int from) {
    if (fd < 0 || fd >= HIGH_FILES) return fd;
    for (int g = from; g < N; g++) if (t->own->host[g] < 0) { t->own->host[g] = (int)fd; t->own->mine[g] = true; return g; }
    CLOSE(fd);
    return -24;
}
static long let_go(struct thread *t, uint64_t g) {
    struct own_files *o = t->own;
    int fd = o->host[g];
    o->host[g] = -1;
    return fd < 0 ? -9 : o->mine[g] ? (o->mine[g] = false, CLOSE(fd)) : 0;
}
long own_files_call(struct thread *t, unsigned nr, const uint64_t *x, syscall_fn call) {
    struct own_files *o = t->own;
    uint64_t y[6];
    memcpy(y, x, sizeof y);
    #define HOST(i) if (y[i] < N) y[i] = (uint64_t)(int64_t)o->host[y[i]]
    long r;
    switch (nr) {
    case 57: if (y[0] < N) return let_go(t, y[0]); break;                               // close
    case 436:                                                                           // close_range
        if (y[2] & 4) break;
        for (uint64_t g = y[0]; g < N && g <= y[1]; g++) let_go(t, g);
        return 0;
    case 24:                                                                            // dup3
        if (y[0] == y[1] || y[1] >= N) return -22;
        HOST(0);
        if ((r = sys_dup(t, y[0], 0, 0, 0, 0, 0)) < 0) return r;
        if (y[2]) fcntl((int)r, F_SETFD, FD_CLOEXEC);
        let_go(t, y[1]);
        o->host[y[1]] = (int)r;
        o->mine[y[1]] = true;
        return (long)y[1];
    case 59: {                                                                          // pipe2
        int p[2];
        if ((r = call(t, (uint64_t)p, y[1], 0, 0, 0, 0)) < 0) return r;
        for (int i = 0; i < 2; i++) ((int *)y[0])[i] = (int)give(t, p[i], 0);
        return 0;
    }
    case 25:                                                                            // fcntl
        HOST(0);
        if (y[1] && y[1] != 1030) break;
        return give(t, call(t, y[0], y[1], 0, 0, 0, 0), y[2] < N ? (int)y[2] : N);
    case 23: HOST(0); return give(t, call(t, y[0], 0, 0, 0, 0, 0), 0);                  // dup
    case 56: HOST(0); return give(t, call(t, y[0], y[1], y[2], y[3], 0, 0), 0);         // openat
    case 19: case 20: case 85: case 198: case 279: case 434: return give(t, call(t, y[0], y[1], y[2], y[3], 0, 0), 0);  // eventfd2, epoll_create1, timerfd_create, socket, memfd_create, pidfd_open
    case 202: case 242: HOST(0); return give(t, call(t, y[0], y[1], y[2], y[3], 0, 0), 0);  // accept
    case 222: if (!(y[3] & 0x20)) HOST(4); break;                                       // mmap
    case 29: case 32: case 46: case 48: case 61: case 62: case 63: case 64: case 65: case 66: case 67: case 68: case 78: case 79: case 80: case 82: case 200: case 201:
    case 203: case 206: case 207: case 208: case 209: case 210: case 211: case 212: HOST(0); break;  // what begins with a descriptor
    }
    return call(t, y[0], y[1], y[2], y[3], y[4], y[5]);
}
