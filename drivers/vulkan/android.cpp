// SwiftShader's door to Android's graphics memory: ours (../buffer.h), without a detour through Android's library for it
#include "System/GrallocAndroid.hpp"
#include <cerrno>
#include <poll.h>

extern "C" void *droidcrate_map(buffer_handle_t);  // memory.c

GrallocModule *GrallocModule::getInstance() { static GrallocModule one; return &one; }
GrallocModule::GrallocModule() {}
int GrallocModule::import(buffer_handle_t handle, buffer_handle_t *imported) { *imported = handle; return 0; }  // the loader holds on to it
int GrallocModule::release(buffer_handle_t) { return 0; }
int GrallocModule::lock(buffer_handle_t handle, int, int, int, int, int, void **at) {
    *at = droidcrate_map(handle);
    return *at ? 0 : -EINVAL;
}
int GrallocModule::unlock(buffer_handle_t) { return 0; }

extern "C" int sync_wait(int fence, int timeout) {
    pollfd p = {fence, POLLIN, 0};
    int n;
    do n = poll(&p, 1, timeout); while (n < 0 && (errno == EINTR || errno == EAGAIN));
    if (n > 0 && !(p.revents & (POLLERR | POLLNVAL))) return 0;
    if (n >= 0) errno = n ? EINVAL : ETIME;
    return -1;
}
