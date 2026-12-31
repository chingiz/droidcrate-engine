// POSIX timers (timer_create): one helper thread waits for all timers of the process and sends the signals.
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/event.h>
#include <time.h>
#include <unistd.h>
#include "world.h"

#define TIMERS 128
struct timer { bool used, wall; int how, signo, tid; uint64_t value, next, every; uint32_t round; };
static struct timer timers[TIMERS];
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static int kq = -1, kq_of;
void timers_after_fork(void) { pthread_mutex_init(&lock, NULL); }

static uint64_t now_of(const struct timer *m) { return m->wall ? clock_gettime_nsec_np(CLOCK_REALTIME) : clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW); }

static void *wait_for_timers(void *arg) {
    int q = (int)(intptr_t)arg;
    pthread_setname_np("dce timers");
    for (;;) {
        struct kevent64_s e;
        if (kevent64(q, NULL, 0, &e, 1, 0, NULL) != 1) { if (errno == EINTR) continue; return NULL; }
        pthread_mutex_lock(&lock);
        struct timer *m = &timers[e.ident % TIMERS], was = *m;
        bool mine = m->used && m->next && e.udata == m->round;
        if (mine) {
            uint64_t now = now_of(m);
            if (now + 50000 < m->next) {  // the wall clock was set back
                struct kevent64_s again = {.ident = e.ident, .filter = EVFILT_TIMER, .flags = EV_ADD | EV_ONESHOT, .fflags = NOTE_NSECONDS, .data = (int64_t)(m->next - now), .udata = m->round};
                kevent64(q, &again, 1, NULL, 0, 0, NULL);
                mine = false;
            } else if (m->every) {
                while (m->next <= now) m->next += m->every;
                struct kevent64_s again = {.ident = e.ident, .filter = EVFILT_TIMER, .flags = EV_ADD | EV_ONESHOT, .fflags = NOTE_NSECONDS, .data = (int64_t)(m->next - now), .udata = m->round};
                kevent64(q, &again, 1, NULL, 0, 0, NULL);
            } else {
                m->next = 0;
            }
        }
        pthread_mutex_unlock(&lock);
        if (!mine || was.how == 1) continue;  // SIGEV_NONE
        struct thread *to = thread_find(was.how == 4 ? was.tid : pid_in(getpid()));
        if (!to) continue;
        struct linux_siginfo i = {.signo = was.signo, .code = -2};  // SI_TIMER
        memcpy((char *)&i + 24, &was.value, 8);
        if (sig_to_mac(was.signo)) raise_in(to, was.signo);
        else signals_queue(to, was.signo, &i);
    }
}
static int queue(void) {
    if (kq >= 0 && kq_of == getpid()) return kq;
    int k = kqueue(), high = fcntl(k, F_DUPFD_CLOEXEC, HIGH_FILES);
    if (high >= 0) { close(k); k = high; }
    kq = k;
    if (kq_of != getpid()) memset(timers, 0, sizeof timers);  // a child doesn't inherit them
    kq_of = getpid();
    pthread_t h;
    sigset_t all, old;
    sigfillset(&all);
    pthread_sigmask(SIG_SETMASK, &all, &old);
    if (!pthread_create(&h, NULL, wait_for_timers, (void *)(intptr_t)k)) pthread_detach(h);
    pthread_sigmask(SIG_SETMASK, &old, NULL);
    return kq;
}

struct event { uint64_t value; int32_t signo, how, tid; };
struct spec { int64_t every_s, every_ns, s, ns; };

SYS(timer_create) {
    UNUSED;
    const struct event *ev = (void *)b;
    if (a == 2 || a == 3) return -22;  // CPU time
    pthread_mutex_lock(&lock);
    queue();
    int i = 0;
    while (i < TIMERS && timers[i].used) i++;
    if (i < TIMERS) {
        uint32_t round = timers[i].round + 1;
        timers[i] = (struct timer){.used = true, .wall = a == 0 || a == 8, .how = ev ? ev->how : 0, .signo = ev ? ev->signo : 14, .tid = ev ? ev->tid : 0, .value = ev ? ev->value : (uint64_t)i, .round = round};
        *(int32_t *)c = i;
    }
    pthread_mutex_unlock(&lock);
    return i < TIMERS ? 0 : -11;
}
static void spec_out(const struct timer *m, struct spec *o) {
    uint64_t now = now_of(m), left = m->next > now ? m->next - now : m->next ? 1 : 0;
    *o = (struct spec){(int64_t)(m->every / 1000000000), (int64_t)(m->every % 1000000000), (int64_t)(left / 1000000000), (int64_t)(left % 1000000000)};
}
SYS(timer_settime) {
    UNUSED;
    const struct spec *n = (void *)c;
    if (a >= TIMERS || !timers[a].used) return -22;
    if (n->ns < 0 || n->ns > 999999999 || n->s < 0) return -22;
    pthread_mutex_lock(&lock);
    struct timer *m = &timers[a];
    if (d) spec_out(m, (void *)d);
    int64_t at = n->s * 1000000000 + n->ns;
    m->round++;
    m->every = (uint64_t)(n->every_s * 1000000000 + n->every_ns);
    m->next = 0;
    struct kevent64_s k = {.ident = a, .filter = EVFILT_TIMER, .flags = EV_DELETE};
    if (at) {
        int64_t now = (int64_t)now_of(m), wait = b & 1 ? at - now : at;
        if (wait < 0) wait = 0;
        m->next = (uint64_t)(now + wait);
        k = (struct kevent64_s){.ident = a, .filter = EVFILT_TIMER, .flags = EV_ADD | EV_ONESHOT, .fflags = NOTE_NSECONDS, .data = wait, .udata = m->round};
    }
    kevent64(queue(), &k, 1, NULL, 0, 0, NULL);
    pthread_mutex_unlock(&lock);
    return 0;
}
SYS(timer_gettime) { UNUSED; if (a >= TIMERS || !timers[a].used) return -22; pthread_mutex_lock(&lock); spec_out(&timers[a], (void *)b); pthread_mutex_unlock(&lock); return 0; }
SYS(timer_getoverrun) { UNUSED; return a >= TIMERS || !timers[a].used ? -22 : 0; }
SYS(timer_delete) {
    UNUSED;
    if (a >= TIMERS || !timers[a].used) return -22;
    pthread_mutex_lock(&lock);
    struct kevent64_s k = {.ident = a, .filter = EVFILT_TIMER, .flags = EV_DELETE};
    kevent64(queue(), &k, 1, NULL, 0, 0, NULL);
    timers[a].used = false;
    timers[a].round++;
    pthread_mutex_unlock(&lock);
    return 0;
}
