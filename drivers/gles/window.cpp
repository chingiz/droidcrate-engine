// Android's windows for SwiftShader. Newer versions of Android have these functions; older ones, like Android 7, only have
// the window itself, whose layout is the same in all of them.
#include <vndk/window.h>
#include <cutils/native_handle.h>
#include <errno.h>
#include <poll.h>
#include <stdint.h>

struct Window {
    android_native_base_t common;
    uint32_t flags;
    int minSwapInterval, maxSwapInterval;
    float xdpi, ydpi;
    intptr_t oem[4];
    int (*setSwapInterval)(ANativeWindow *, int);
    void *old[3];
    int (*query)(const ANativeWindow *, int what, int *value);
    int (*perform)(ANativeWindow *, int what, ...);
    void *old2;
    int (*dequeueBuffer)(ANativeWindow *, ANativeWindowBuffer **, int *fence);
    int (*queueBuffer)(ANativeWindow *, ANativeWindowBuffer *, int fence);
    int (*cancelBuffer)(ANativeWindow *, ANativeWindowBuffer *, int fence);
};
static Window *w(ANativeWindow *window) { return reinterpret_cast<Window *>(window); }
static int32_t ask(ANativeWindow *window, int what) {
    int value = 0, error = w(window)->query(window, what, &value);
    return error < 0 ? error : value;
}

void ANativeWindow_acquire(ANativeWindow *window) { w(window)->common.incRef(&w(window)->common); }
void ANativeWindow_release(ANativeWindow *window) { w(window)->common.decRef(&w(window)->common); }
int32_t ANativeWindow_getWidth(ANativeWindow *window) { return ask(window, 0); }
int32_t ANativeWindow_getHeight(ANativeWindow *window) { return ask(window, 1); }
int ANativeWindow_dequeueBuffer(ANativeWindow *window, ANativeWindowBuffer **buffer, int *fence) { return w(window)->dequeueBuffer(window, buffer, fence); }
int ANativeWindow_queueBuffer(ANativeWindow *window, ANativeWindowBuffer *buffer, int fence) { return w(window)->queueBuffer(window, buffer, fence); }
int ANativeWindow_cancelBuffer(ANativeWindow *window, ANativeWindowBuffer *buffer, int fence) { return w(window)->cancelBuffer(window, buffer, fence); }
int ANativeWindow_setUsage(ANativeWindow *window, uint64_t usage) { return w(window)->perform(window, 0, static_cast<int>(usage)); }

extern "C" int sync_wait(int fence, int timeout) {
    pollfd p = {fence, POLLIN, 0};
    int n;
    do n = poll(&p, 1, timeout); while (n < 0 && (errno == EINTR || errno == EAGAIN));
    if (n > 0 && !(p.revents & (POLLERR | POLLNVAL))) return 0;
    if (n >= 0) errno = n ? EINVAL : ETIME;
    return -1;
}
