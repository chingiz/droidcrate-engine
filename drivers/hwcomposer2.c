// droidcrate's display (screen.c) the way Android 12 asks for it: hwcomposer.droidcrate.so, second generation ("HWC2").
// Google's own service, android.hardware.graphics.composer@2.x, loads it. The numbers are those of hardware/hwcomposer2.h.
//
// Like the other two (hwcomposer.c, display.cpp) it lets Android draw everything into one picture and shows that. While
// no window is there it says that it draws the layers itself, so that Android doesn't.
#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "screen.h"

typedef void (*function)(void);
struct composer2 {
    struct device common;
    void (*capabilities)(struct composer2 *, uint32_t *n, int32_t *out);
    function (*get)(struct composer2 *, int32_t which);
};
enum { OK, BAD_CONFIG, BAD_DISPLAY, BAD_LAYER, BAD_PARAMETER, HAS_CHANGES, NO_RESOURCES, NOT_VALIDATED, UNSUPPORTED };
enum { NOBODY, ANDROID, DEVICE, SIDEBAND = 5 };  // who draws a layer
enum { HOTPLUG = 1, REFRESH, VSYNC, VSYNC_2_4, CALLBACKS };
#define DISPLAY 0

static struct composer2 device;
static pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
static struct { function call; void *data; } calls[CALLBACKS];  // to Android
static struct layer2 { uint64_t id; int32_t by; bool moved; } *layers;  // moved: we want Android to draw it
static uint32_t count, room;
static uint64_t last;
static struct buffer *picture;                                   // what Android has drawn

static function call_of(int which, void **data) {
    pthread_mutex_lock(&mutex);
    function f = calls[which].call;
    *data = calls[which].data;
    pthread_mutex_unlock(&mutex);
    return f;
}
static void again(void) {
    void *data;
    function f = call_of(REFRESH, &data);
    if (f) ((void (*)(void *, uint64_t))f)(data, DISPLAY);
}
static void tick(int64_t when) {
    void *data;
    function f = call_of(VSYNC_2_4, &data);
    if (f) ((void (*)(void *, uint64_t, int64_t, uint32_t))f)(data, DISPLAY, when, (uint32_t)(1000000000 / screen.fps));
    else if ((f = call_of(VSYNC, &data))) ((void (*)(void *, uint64_t, int64_t))f)(data, DISPLAY, when);
}

// ---- what is shown ----
static struct layer2 *layer_of(uint64_t id) {
    for (uint32_t i = 0; i < count; i++) if (layers[i].id == id) return &layers[i];
    return NULL;
}
static int32_t layer_new(struct composer2 *c, uint64_t display, uint64_t *out) {
    if (display != DISPLAY) return BAD_DISPLAY;
    pthread_mutex_lock(&mutex);
    if (count == room) {
        struct layer2 *more = realloc(layers, (room + 64) * sizeof *layers);
        if (!more) { pthread_mutex_unlock(&mutex); return NO_RESOURCES; }
        layers = more;
        room += 64;
    }
    layers[count++] = (struct layer2){.id = *out = ++last};
    pthread_mutex_unlock(&mutex);
    return OK;
}
static int32_t layer_gone(struct composer2 *c, uint64_t display, uint64_t id) {
    if (display != DISPLAY) return BAD_DISPLAY;
    pthread_mutex_lock(&mutex);
    struct layer2 *l = layer_of(id);
    if (l) *l = layers[--count];
    pthread_mutex_unlock(&mutex);
    return l ? OK : BAD_LAYER;
}
static int32_t layer_by(struct composer2 *c, uint64_t display, uint64_t id, int32_t by) {
    pthread_mutex_lock(&mutex);
    struct layer2 *l = layer_of(id);
    if (l) { l->by = by; l->moved = false; }
    pthread_mutex_unlock(&mutex);
    return l ? OK : BAD_LAYER;
}
static int32_t layer_buffer(struct composer2 *c, uint64_t display, uint64_t id, buffer_handle_t b, int32_t fence) {
    if (fence >= 0) close(fence);
    return OK;
}
static int32_t target(struct composer2 *c, uint64_t display, buffer_handle_t handle, int32_t fence, int32_t colors, struct region damage) {
    if (fence >= 0) {
        struct pollfd p = {fence, POLLIN, 0};
        poll(&p, 1, 3000);
        close(fence);
    }
    struct buffer *b = buffer_of(handle);
    if (b) b = buffer_copy(b);  // Android may give the original back before the next one comes
    pthread_mutex_lock(&mutex);
    struct buffer *before = picture;
    picture = b;
    pthread_mutex_unlock(&mutex);
    if (before) buffer_free(before);
    return OK;
}
static int32_t validate(struct composer2 *c, uint64_t display, uint32_t *types, uint32_t *requests) {
    if (display != DISPLAY) return BAD_DISPLAY;
    bool seen = screen_seen();
    *types = *requests = 0;
    pthread_mutex_lock(&mutex);
    for (uint32_t i = 0; i < count; i++) {
        struct layer2 *l = &layers[i];
        l->moved = l->by != NOBODY && l->by != ANDROID && (seen || l->by == SIDEBAND);
        *types += l->moved;
    }
    pthread_mutex_unlock(&mutex);
    return *types ? HAS_CHANGES : OK;
}
static int32_t changes(struct composer2 *c, uint64_t display, uint32_t *n, uint64_t *ids, int32_t *types) {
    uint32_t most = ids && types ? *n : 0, found = 0;
    pthread_mutex_lock(&mutex);
    for (uint32_t i = 0; i < count; i++) {
        if (!layers[i].moved) continue;
        if (found < most) { ids[found] = layers[i].id; types[found] = ANDROID; }
        found++;
    }
    pthread_mutex_unlock(&mutex);
    *n = most && found > most ? most : found;
    return OK;
}
static int32_t accept(struct composer2 *c, uint64_t display) {
    pthread_mutex_lock(&mutex);
    for (uint32_t i = 0; i < count; i++) if (layers[i].moved) { layers[i].by = ANDROID; layers[i].moved = false; }
    pthread_mutex_unlock(&mutex);
    return OK;
}
static int32_t present(struct composer2 *c, uint64_t display, int32_t *fence) {
    if (display != DISPLAY) return BAD_DISPLAY;
    *fence = -1;
    pthread_mutex_lock(&mutex);
    struct buffer *b = picture && screen_seen() ? buffer_copy(picture) : NULL;
    pthread_mutex_unlock(&mutex);
    if (b) { screen_show(b); buffer_free(b); }
    return OK;
}
static int32_t requests(struct composer2 *c, uint64_t display, int32_t *of_display, uint32_t *n, uint64_t *ids, int32_t *of_layers) { *of_display = 0; *n = 0; return OK; }
static int32_t fences(struct composer2 *c, uint64_t display, uint32_t *n, uint64_t *ids, int32_t *out) { *n = 0; return OK; }

// ---- what the display is ----
static int32_t vsync(struct composer2 *c, uint64_t display, int32_t on) { screen_ticking(on == 1); return OK; }
static int32_t active(struct composer2 *c, uint64_t display, uint32_t *out) { *out = 0; return display == DISPLAY ? OK : BAD_DISPLAY; }
static int32_t configs(struct composer2 *c, uint64_t display, uint32_t *n, uint32_t *out) {
    if (display != DISPLAY) return BAD_DISPLAY;
    if (out && *n) *out = 0;
    *n = 1;
    return OK;
}
static int32_t attribute(struct composer2 *c, uint64_t display, uint32_t config, int32_t which, int32_t *out) {
    if (display != DISPLAY) return BAD_DISPLAY;
    if (config) return BAD_CONFIG;
    const int32_t all[] = {-1, screen.width, screen.height, 1000000000 / screen.fps, screen.dpi * 1000, screen.dpi * 1000, 0, 0};
    *out = which > 0 && which < 8 ? all[which] : -1;
    return OK;
}
static int32_t activate(struct composer2 *c, uint64_t display, uint32_t config) { return config ? BAD_CONFIG : OK; }
struct when { int64_t applied; bool refresh; int64_t refresh_at; };
static int32_t activate_then(struct composer2 *c, uint64_t display, uint32_t config, const int64_t *wanted, struct when *out) {
    if (config) return BAD_CONFIG;
    *out = (struct when){.applied = *wanted};
    return OK;
}
static int32_t period(struct composer2 *c, uint64_t display, uint32_t *out) { *out = (uint32_t)(1000000000 / screen.fps); return OK; }
static int32_t text(uint32_t *n, char *out, const char *s) {
    uint32_t len = (uint32_t)strlen(s);
    if (out) memcpy(out, s, *n < len ? *n : len);
    if (!out || *n > len) *n = len;
    return OK;
}
static int32_t name(struct composer2 *c, uint64_t display, uint32_t *n, char *out) { return text(n, out, "droidcrate"); }
static void dump(struct composer2 *c, uint32_t *n, char *out) {
    char s[160];
    snprintf(s, sizeof s, "droidcrate: %dx%d, %d dpi, %d a second, %s\n", screen.width, screen.height, screen.dpi, screen.fps,
             screen_seen() ? "a window shows it" : "nobody is looking");
    text(n, out, s);
}
static int32_t one_zero(struct composer2 *c, uint64_t display, uint32_t *n, int32_t *out) {  // one color mode: as it is
    if (out && *n) *out = 0;
    *n = 1;
    return OK;
}
static int32_t intents(struct composer2 *c, uint64_t display, int32_t mode, uint32_t *n, int32_t *out) { return one_zero(c, display, n, out); }
static int32_t color_mode(struct composer2 *c, uint64_t display, int32_t mode) { return mode ? UNSUPPORTED : OK; }
static int32_t matrix(struct composer2 *c, int32_t colors, float *out) {
    for (int i = 0; i < 16; i++) out[i] = i % 5 ? 0 : 1;
    return OK;
}
static int32_t hdr(struct composer2 *c, uint64_t display, uint32_t *n, int32_t *types, float *most, float *average, float *least) {
    *n = 0;
    *most = *average = *least = 0;
    return OK;
}
static int32_t is_one(struct composer2 *c, uint64_t display, int32_t *out) { *out = 1; return OK; }     // its type: a real display
static int32_t is_zero(struct composer2 *c, uint64_t display, int32_t *out) { *out = 0; return OK; }    // built in, no doze
static int32_t is_false(struct composer2 *c, uint64_t display, bool *out) { *out = false; return OK; }  // no brightness
static int32_t none(struct composer2 *c, uint64_t display, uint32_t *n, void *out) { *n = 0; return OK; }
static int32_t target_kind(struct composer2 *c, uint64_t display, int32_t out[2]) { out[0] = RGBA; out[1] = 0; return OK; }
static uint32_t virtuals(struct composer2 *c) { return 0; }
static int32_t fine(void) { return OK; }        // Android draws, so most of what it says about a layer doesn't matter here
static int32_t cannot(void) { return UNSUPPORTED; }

static int32_t callback(struct composer2 *c, int32_t which, void *data, function f) {
    if (which < 1 || which >= CALLBACKS) return OK;
    pthread_mutex_lock(&mutex);
    calls[which].call = f;
    calls[which].data = data;
    pthread_mutex_unlock(&mutex);
    if (which == HOTPLUG && f) ((void (*)(void *, uint64_t, int32_t))f)(data, DISPLAY, 1);
    return OK;
}

#define F(name) (function)(name)
static const function functions[] = {
    [1] = F(accept), [2] = F(layer_new), [3] = F(cannot) /* virtual display */, [4] = F(layer_gone), [5] = F(cannot), [6] = F(dump), [7] = F(active),
    [8] = F(changes), [9] = F(fine) /* target support */, [10] = F(one_zero), [11] = F(attribute), [12] = F(configs), [13] = F(name), [14] = F(requests),
    [15] = F(is_one), [16] = F(is_zero), [17] = F(hdr), [18] = F(virtuals), [19] = F(fences), [20] = F(present), [21] = F(callback), [22] = F(activate),
    [23] = F(target), [24] = F(color_mode), [25] = F(fine) /* color transform */, [26] = F(fine) /* cursor */,
    [27] = F(fine), [28] = F(layer_buffer), [29] = F(fine), [30] = F(layer_by), [31] = F(fine), [32] = F(fine), [33] = F(fine), [34] = F(fine), [35] = F(fine),
    [36] = F(fine), [37] = F(fine), [38] = F(fine), [39] = F(fine),  // about a layer
    [40] = F(cannot), [41] = F(fine) /* power */, [42] = F(vsync), [43] = F(validate),
    // 2.2
    [44] = F(fine), [45] = F(cannot), [46] = F(none), [47] = F(cannot), [48] = F(cannot), [49] = F(cannot), [50] = F(intents), [51] = F(color_mode), [52] = F(matrix),
    // 2.3
    [53] = F(cannot) /* EDID */, [54] = F(none), [55] = F(cannot), [56] = F(cannot), [57] = F(cannot), [58] = F(cannot), [59] = F(cannot), [60] = F(is_false), [61] = F(cannot),
    // 2.4
    [62] = F(is_zero), [63] = F(period), [64] = F(activate_then), [65] = F(cannot), [66] = F(none), [67] = F(cannot), [68] = F(target_kind),
};
static function get(struct composer2 *c, int32_t which) {
    return which > 0 && which < (int32_t)(sizeof functions / sizeof *functions) ? functions[which] : NULL;
}
static void capabilities(struct composer2 *c, uint32_t *n, int32_t *out) { *n = 0; }

static int close_(struct device *d) { return 0; }
static int open_(const struct module *m, const char *id, struct device **out) {
    static bool started;
    if (strcmp(id, "composer")) return -EINVAL;
    if (!started) {
        started = true;
        device = (struct composer2){
            .common = {.tag = DEVICE_TAG, .version = 0x02000001, .module = m, .close = close_},  // 2.0
            .capabilities = capabilities, .get = get,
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
