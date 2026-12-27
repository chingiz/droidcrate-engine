// Graphics memory (buffer.h): made, mapped and copied
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>
#include "buffer.h"

static pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;

void *buffer_map(struct buffer *b) {
    void *at = NULL;
    pthread_mutex_lock(&mutex);
    if (b->pid == getpid()) memcpy(&at, b->at, sizeof at);
    else {
        at = mmap(NULL, buffer_whole(b), PROT_READ | PROT_WRITE, MAP_SHARED, b->fd, 0);
        if (at == MAP_FAILED) at = NULL;
        else { memcpy(b->at, &at, sizeof at); b->pid = getpid(); }
    }
    pthread_mutex_unlock(&mutex);
    return at;
}
void buffer_unmap(struct buffer *b) {
    void *at;
    pthread_mutex_lock(&mutex);
    memcpy(&at, b->at, sizeof at);
    if (b->pid == getpid()) munmap(at, buffer_whole(b));
    b->pid = 0;
    pthread_mutex_unlock(&mutex);
}

// The layout of a picture; false if there is no such thing
static bool lay_out(struct buffer *b) {
    int w = b->width, h = b->height;
    if (w <= 0 || h <= 0 || w > 1 << 28 || h > 1 << 14 || (b->format != BLOB && w > 1 << 14)) return false;
    size_t size, points = (size_t)w * (size_t)((h + 1) & ~1) + (w & 1);  // SwiftShader always draws two by two points
    b->stride = w;
    switch (b->format) {
    case RGBA: case RGBX: case BGRA: case RGBA_1010102: case ANY: size = points * 4; break;
    case RGBA_HALF: size = points * 8; break;
    case RGB: size = points * 3; break;
    case RGB565: case RAW16: case Y16: size = points * 2; break;
    case BLOB: case R8: size = points; break;
    case Y8: size = (size_t)(b->stride = (w + 15) & ~15) * (size_t)h; break;
    case YV12: case NV21: case YUV420: {
        b->stride = (w + 15) & ~15;
        int rows = (h + 1) / 2, y = b->stride * h;
        b->step = b->format == YV12 ? 1 : 2;
        b->cstride = b->format == YV12 ? (b->stride / 2 + 15) & ~15 : b->stride;
        b->cr = y;
        b->cb = b->format == YV12 ? y + b->cstride * rows : y + 1;
        size = (size_t)(y + b->cstride * rows * (b->format == YV12 ? 2 : 1));
        break;
    }
    default: return false;
    }
    if (size > INT32_MAX - 16384) return false;
    b->size = (uint32_t)((size + 16383) & ~(size_t)16383);
    return true;
}
bool buffer_can(int w, int h, int format) {
    struct buffer b = {.width = w, .height = h, .format = format};
    return lay_out(&b);
}

int buffer_new(int w, int h, int format, uint64_t usage, uint64_t reserved, bool notes, const char *name, struct buffer **out) {
    static uint32_t count;
    struct buffer b = {.version = sizeof(struct native_handle), .fds = 1, .ints = BUFFER_INTS, .magic = BUFFER_MAGIC, .format = format, .width = w, .height = h};
    if (!lay_out(&b) || reserved > 1 << 26) return -EINVAL;
    b.notes = notes ? b.size : 0;
    b.reserved = (uint32_t)reserved;
    memcpy(b.usage, &usage, sizeof usage);
    b.id[0] = __atomic_add_fetch(&count, 1, __ATOMIC_RELAXED);
    b.id[1] = (uint32_t)getpid();
    if (name) strncpy(b.name, name, sizeof b.name - 1);
    b.fd = (int)syscall(__NR_memfd_create, "graphics", 1);
    if (b.fd < 0) return -errno;
    struct buffer *copy = ftruncate(b.fd, (off_t)buffer_whole(&b)) ? NULL : malloc(sizeof b);
    if (!copy) { close(b.fd); return -ENOMEM; }
    *copy = b;
    *out = copy;
    return 0;
}
struct buffer *buffer_copy(const struct buffer *b) {
    struct buffer *copy = malloc(sizeof *copy);
    if (!copy) return NULL;
    *copy = *b;
    copy->pid = 0;
    copy->fd = fcntl(b->fd, F_DUPFD_CLOEXEC, 0);
    if (copy->fd < 0) { free(copy); return NULL; }
    return copy;
}
void buffer_free(struct buffer *b) {
    buffer_unmap(b);
    close(b->fd);
    b->magic = 0;
    free(b);
}
