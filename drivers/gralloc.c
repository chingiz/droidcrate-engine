// droidcrate's graphics memory (buffer.c) the way Android 7 and our drawing library ask for it: gralloc.droidcrate.so.
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include "buffer.h"

static int registerBuffer(const struct gralloc_module *m, buffer_handle_t h) {
    struct buffer *b = buffer_of(h);
    if (!b) return -EINVAL;
    b->pid = 0;  // it came from another program, or is a copy
    return 0;
}
static int unregisterBuffer(const struct gralloc_module *m, buffer_handle_t h) {
    struct buffer *b = buffer_of(h);
    if (!b) return -EINVAL;
    buffer_unmap(b);
    return 0;
}
static int lock(const struct gralloc_module *m, buffer_handle_t h, int usage, int l, int t, int w, int high, void **at) {
    struct buffer *b = buffer_of(h);
    if (!b) return -EINVAL;
    void *p = buffer_map(b);
    if (at) *at = p;
    return p ? 0 : -ENOMEM;
}
static int unlock(const struct gralloc_module *m, buffer_handle_t h) { return buffer_of(h) ? 0 : -EINVAL; }
static int lock_ycbcr(const struct gralloc_module *m, buffer_handle_t h, int usage, int l, int t, int w, int high, struct ycbcr *out) {
    struct buffer *b = buffer_of(h);
    if (!b || !b->step) return -EINVAL;
    char *p = buffer_map(b);
    if (!p) return -ENOMEM;
    *out = (struct ycbcr){p, p + b->cb, p + b->cr, (size_t)b->stride, (size_t)b->cstride, (size_t)b->step, {0}};
    return 0;
}
static int perform(const struct gralloc_module *m, int what, ...) { return -EINVAL; }

static int allocate(struct alloc_device *d, int w, int h, int format, int usage, buffer_handle_t *out, int *stride) {
    struct buffer *b;
    int e = buffer_new(w, h, format, (uint32_t)usage, 0, false, NULL, &b);
    if (e) return e;
    *out = (buffer_handle_t)b;
    *stride = b->stride;
    return 0;
}
static int release(struct alloc_device *d, buffer_handle_t h) {
    struct buffer *b = buffer_of(h);
    if (!b) return -EINVAL;
    buffer_free(b);
    return 0;
}

static int close_(struct device *d) { free(d); return 0; }
static int open_(const struct module *m, const char *id, struct device **out) {
    if (strcmp(id, "gpu0")) return -EINVAL;
    struct alloc_device *d = calloc(1, sizeof *d);
    if (!d) return -ENOMEM;
    d->common = (struct device){.tag = DEVICE_TAG, .module = m, .close = close_};
    d->alloc = allocate;
    d->free = release;
    *out = &d->common;
    return 0;
}
static const struct module_methods methods = {open_};
MODULE gralloc_module MODULE_NAME = {
    .common = {.tag = MODULE_TAG, .version = 2, .id = "gralloc", .name = "droidcrate graphics memory", .author = "droidcrate", .methods = &methods},
    .registerBuffer = registerBuffer, .unregisterBuffer = unregisterBuffer, .lock = lock, .unlock = unlock, .perform = perform, .lock_ycbcr = lock_ycbcr,
};
