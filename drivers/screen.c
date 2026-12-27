// droidcrate's display.
//
// It hands every finished picture to a program that connects to /dev/droidcrate/screen (the engine's window, src/window.c):
// 16 numbers that describe the picture, one byte with the buffer itself, and it goes on when three bytes come back.
#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/system_properties.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>
#include "screen.h"

#define PATH "/dev/droidcrate/screen"

struct screen screen;
static _Atomic int client = -1;  // a socket, or -1
static pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER, showing = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t change = PTHREAD_COND_INITIALIZER;
static bool ticking;

static int setting(const char *name, int otherwise) {
    char value[PROP_VALUE_MAX] = "";
    int n = __system_property_get(name, value) > 0 ? atoi(value) : 0;
    return n > 0 ? n : otherwise;
}

static void *listening(void *unused) {
    struct sockaddr_un a = {.sun_family = AF_UNIX, .sun_path = PATH};
    unlink(PATH);
    int s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (bind(s, (void *)&a, sizeof a) || listen(s, 2)) { close(s); return NULL; }
    chmod(PATH, 0666);
    for (;;) {
        int c = accept4(s, NULL, NULL, SOCK_CLOEXEC);
        if (c < 0) { sleep(1); continue; }
        int before = atomic_exchange(&client, c);
        if (before >= 0) {
            shutdown(before, SHUT_RDWR);
            pthread_mutex_lock(&showing);  // screen_show may be using it
            close(before);
            pthread_mutex_unlock(&showing);
        }
        screen.again();
    }
}

static void *clock_(void *unused) {
    int64_t each = 1000000000 / screen.fps;
    for (;;) {
        pthread_mutex_lock(&mutex);
        while (!ticking) pthread_cond_wait(&change, &mutex);
        pthread_mutex_unlock(&mutex);
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        int64_t next = ((now.tv_sec * 1000000000LL + now.tv_nsec) / each + 1) * each;
        struct timespec until = {next / 1000000000, next % 1000000000};
        while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &until, NULL) == EINTR) {}
        if (ticking) screen.tick(next);
    }
}

static bool give(int to, struct buffer *b) {
    int32_t about[16] = {BUFFER_MAGIC, b->width, b->height, b->stride, b->format, (int32_t)b->size};
    char byte = 0, control[CMSG_SPACE(4)] = {0}, answer[3];
    if (send(to, about, sizeof about, MSG_NOSIGNAL) != sizeof about) return false;
    struct iovec v = {&byte, 1};
    struct msghdr m = {.msg_iov = &v, .msg_iovlen = 1, .msg_control = control, .msg_controllen = sizeof control};
    struct cmsghdr *h = CMSG_FIRSTHDR(&m);
    h->cmsg_level = SOL_SOCKET;
    h->cmsg_type = SCM_RIGHTS;
    h->cmsg_len = CMSG_LEN(4);
    memcpy(CMSG_DATA(h), &b->fd, 4);
    if (sendmsg(to, &m, MSG_NOSIGNAL) != 1) return false;
    for (size_t got = 0; got < 3;) {
        struct pollfd p = {.fd = to, .events = POLLIN};
        int r = poll(&p, 1, 2000);
        if (r < 0 && errno == EINTR) continue;
        ssize_t n = r > 0 ? read(to, answer + got, 3 - got) : 0;
        if (n <= 0) return false;
        got += (size_t)n;
    }
    return true;
}

bool screen_seen(void) { return atomic_load(&client) >= 0; }
void screen_ticking(bool on) {
    pthread_mutex_lock(&mutex);
    ticking = on;
    pthread_cond_signal(&change);
    pthread_mutex_unlock(&mutex);
}
void screen_show(struct buffer *b) {
    pthread_mutex_lock(&showing);
    int to = atomic_load(&client);
    if (to >= 0 && !give(to, b)) {
        int same = to;
        if (atomic_compare_exchange_strong(&client, &same, -1)) close(to);
    }
    pthread_mutex_unlock(&showing);
}
void screen_start(void) {
    screen.width = setting("ro.boot.droidcrate_width", 1080);
    screen.height = setting("ro.boot.droidcrate_height", 2400);
    screen.dpi = setting("ro.boot.droidcrate_dpi", 420);
    screen.fps = setting("ro.boot.droidcrate_fps", 60);
    pthread_t t;
    pthread_create(&t, NULL, listening, NULL);
    pthread_create(&t, NULL, clock_, NULL);
}
