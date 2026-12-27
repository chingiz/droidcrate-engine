// droidcrate's display (screen.c) the way Android 7 to 11 ask for it: hwcomposer.droidcrate.so.
//
// While no window is there it says that it draws everything itself, so that Android doesn't, and throws it away.
#include <errno.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include "screen.h"

static struct composer device;
static const struct callbacks *_Atomic calls;

static void again(void) {
    const struct callbacks *c = atomic_load(&calls);
    if (c) c->invalidate(c);
}
static void tick(int64_t when) {
    const struct callbacks *c = atomic_load(&calls);
    if (c) c->vsync(c, 0, when);
}

static int prepare(struct composer *c, size_t n, struct contents **all) {
    bool seen = screen_seen();
    if (n && all && all[0])
        for (size_t i = 0; i < all[0]->n; i++)
            if (all[0]->layers[i].by != PICTURE) all[0]->layers[i].by = seen || all[0]->layers[i].flags & 1 ? BY_ANDROID : BY_US;
    return 0;
}
static int set(struct composer *c, size_t n, struct contents **all) {
    for (size_t d = 0; all && d < n; d++) {
        if (!all[d]) continue;
        all[d]->retire = -1;
        for (size_t i = 0; i < all[d]->n; i++) {
            struct layer *l = &all[d]->layers[i];
            struct buffer *b = !d && l->by == PICTURE ? buffer_of(l->buffer) : NULL;
            if (b) screen_show(b);
            if (l->acquire >= 0) close(l->acquire);
            l->acquire = l->release = -1;
        }
    }
    return 0;
}
static int event(struct composer *c, int display, int what, int on) {
    if (display || what) return -EINVAL;
    screen_ticking(on);
    return 0;
}
static int blank(struct composer *c, int display, int off) { return display ? -EINVAL : 0; }
static int query(struct composer *c, int what, int *value) {
    if (what == 1) *value = 1000000000 / screen.fps;
    else if (what == 2) *value = 1;  // only a built-in screen
    else return -EINVAL;
    return 0;
}
static void callbacks(struct composer *c, const struct callbacks *to) { atomic_store(&calls, to); }
static void dump(struct composer *c, char *out, int room) {
    snprintf(out, (size_t)room, "droidcrate: %dx%d, %d dpi, %d a second, %s\n", screen.width, screen.height, screen.dpi, screen.fps,
             screen_seen() ? "a window shows it" : "nobody is looking");
}
static int configs(struct composer *c, int display, uint32_t *out, size_t *n) {
    if (display) return -EINVAL;
    if (*n) { *out = 0; *n = 1; }
    return 0;
}
static int attributes(struct composer *c, int display, uint32_t config, const uint32_t *which, int32_t *values) {
    if (display) return -EINVAL;
    const int32_t all[] = {0, 1000000000 / screen.fps, screen.width, screen.height, screen.dpi * 1000, screen.dpi * 1000, 0};
    for (; *which; which++, values++) *values = *which < 7 ? all[*which] : 0;
    return 0;
}

static int close_(struct device *d) { return 0; }
static int open_(const struct module *m, const char *id, struct device **out) {
    static bool started;
    if (strcmp(id, "composer")) return -EINVAL;
    if (!started) {
        started = true;
        device = (struct composer){
            .common = {.tag = DEVICE_TAG, .version = 0x01010001, .module = m, .close = close_},  // 1.1
            .prepare = prepare, .set = set, .event = event, .blank = blank, .query = query, .callbacks = callbacks, .dump = dump,
            .configs = configs, .attributes = attributes,
        };
        screen.again = again;
        screen.tick = tick;
        screen_start();
    }
    *out = &device.common;
    return 0;
}
static const struct module_methods methods = {open_};
MODULE module MODULE_NAME = {.tag = MODULE_TAG, .version = 1, .id = "hwcomposer", .name = "droidcrate display", .author = "droidcrate", .methods = &methods};
