// A sound card that takes everything and stays silent, and hears silence: audio.primary.droidcrate.so, for Android 7 to 11.
// It does so in real time, because players and games go by it. (The driver in newer images does the same by itself.)
#include <errno.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <sys/system_properties.h>
#include <sys/types.h>
#include <time.h>
#include "hal.h"

#define SECOND 1000000000ll

struct stream {
    union { struct audio_out out; struct audio_in in; };
    uint32_t rate, channels;
    int64_t start;              // when this stretch of sound began; 0: it doesn't play
    uint64_t frames, before;    // of this stretch, and of those before it
};
_Static_assert(offsetof(struct stream, out) == 0 && offsetof(struct stream, in) == 0, "a stream starts with Android's part");

static int64_t now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * SECOND + t.tv_nsec;
}
static uint32_t frame_size(const struct stream *s) { return 2 * (uint32_t)__builtin_popcount(s->channels); }
static size_t some_frames(uint32_t rate) { return (rate / 50 + 15) & ~15u; }  // 20 ms

// What was heard until now
static uint64_t heard(const struct stream *s) {
    uint64_t n = s->start ? (uint64_t)((now() - s->start) * s->rate / SECOND) : 0;
    return n < s->frames ? n : s->frames;
}
static void stop(struct stream *s) {
    s->before += s->frames;
    s->frames = 0;
    s->start = 0;
}
// Take or give these frames, as fast as a sound card does: it has room for `ahead` more than it has played
static void pass(struct stream *s, size_t frames, size_t ahead) {
    int64_t t = now();
    if (s->start && t > s->start + (int64_t)s->frames * SECOND / s->rate + SECOND / 5) stop(s);  // there was a gap
    if (!s->start) s->start = t;
    s->frames += frames;
    if (s->frames <= ahead) return;
    int64_t until = s->start + (int64_t)(s->frames - ahead) * SECOND / s->rate;
    struct timespec at = {until / SECOND, until % SECOND};
    while (until > t && clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &at, NULL) == EINTR) {}
}

// ---- both directions ----
static uint32_t get_rate(const struct audio *a) { return ((const struct stream *)a)->rate; }
static int set_rate(struct audio *a, uint32_t rate) { return rate == get_rate(a) ? 0 : -ENOSYS; }
static size_t buffer_size(const struct audio *a) { return some_frames(get_rate(a)) * frame_size((const struct stream *)a); }
static uint32_t get_channels(const struct audio *a) { return ((const struct stream *)a)->channels; }
static uint32_t get_format(const struct audio *a) { return AUDIO_16_BIT; }
static int set_format(struct audio *a, uint32_t format) { return format == AUDIO_16_BIT ? 0 : -ENOSYS; }
static int standby(struct audio *a) { stop((struct stream *)a); return 0; }
static int dump(const struct audio *a, int fd) { return 0; }
static uint32_t get_device(const struct audio *a) { return 0; }
static int set_device(struct audio *a, uint32_t device) { return -ENOSYS; }
static int set_parameters(struct audio *a, const char *pairs) { return 0; }
static char *get_parameters(const struct audio *a, const char *keys) { return strdup(""); }
static int effect(const struct audio *a, void *which) { return 0; }
static const struct audio both = {get_rate, set_rate, buffer_size, get_channels, get_format, set_format, standby, dump, get_device, set_device,
    set_parameters, get_parameters, effect, effect};

// ---- playing ----
static uint32_t latency(const struct audio_out *o) { return 40; }
static int out_volume(struct audio_out *o, float left, float right) { return -ENOSYS; }  // Android does it
static ssize_t out_write(struct audio_out *o, const void *from, size_t n) {
    struct stream *s = (struct stream *)o;
    pass(s, n / frame_size(s), 2 * some_frames(s->rate));
    return (ssize_t)n;
}
static int render_position(const struct audio_out *o, uint32_t *frames) { *frames = (uint32_t)heard((const struct stream *)o); return 0; }
static int presentation_position(const struct audio_out *o, uint64_t *frames, struct timespec *when) {
    const struct stream *s = (const struct stream *)o;
    *frames = s->before + heard(s);
    clock_gettime(CLOCK_MONOTONIC, when);
    return 0;
}

// ---- recording ----
static int in_gain(struct audio_in *i, float gain) { return 0; }
static ssize_t in_read(struct audio_in *i, void *to, size_t n) {
    struct stream *s = (struct stream *)i;
    pass(s, n / frame_size(s), 0);
    memset(to, 0, n);
    return (ssize_t)n;
}
static uint32_t in_lost(struct audio_in *i) { return 0; }

// ---- the card ----
static uint32_t devices(const struct audio_device *d) { return 0; }
static int fine(const struct audio_device *d) { return 0; }
static int voice_volume(struct audio_device *d, float v) { return 0; }
static int no_volume(struct audio_device *d, float v) { return -ENOSYS; }
static int no_get_volume(struct audio_device *d, float *v) { return -ENOSYS; }
static int mode(struct audio_device *d, int m) { return 0; }
static bool muted;
static int set_mute(struct audio_device *d, bool m) { muted = m; return 0; }
static int get_mute(const struct audio_device *d, bool *m) { *m = muted; return 0; }
static int set_all(struct audio_device *d, const char *pairs) { return 0; }
static char *get_all(const struct audio_device *d, const char *keys) { return strdup(""); }
static size_t in_size(const struct audio_device *d, const struct audio_config *c) {
    return some_frames(c->rate) * 2 * (size_t)__builtin_popcount(c->channels);
}
static bool usable(struct audio_config *c, uint32_t channels) {
    bool good = (!c->format || c->format == AUDIO_16_BIT) && c->rate <= 192000;
    if (!c->rate || !good) c->rate = 48000;
    if (!c->channels || !good) c->channels = channels;
    c->format = AUDIO_16_BIT;       // if not, Android tries again with these
    return good;
}
static struct stream *stream_new(const struct audio_config *c) {
    struct stream *s = calloc(1, sizeof *s);
    if (!s) return NULL;
    s->rate = c->rate;
    s->channels = c->channels;
    return s;
}
static int open_out(struct audio_device *d, int handle, uint32_t which, uint32_t flags, struct audio_config *c, struct audio_out **out, const char *address) {
    struct stream *s = usable(c, 3) ? stream_new(c) : NULL;
    *out = NULL;
    if (!s) return -EINVAL;
    s->out = (struct audio_out){.both = both, .latency = latency, .volume = out_volume, .write = out_write, .render_position = render_position,
        .presentation_position = presentation_position};
    *out = &s->out;
    return 0;
}
static void close_out(struct audio_device *d, struct audio_out *o) { free(o); }
static int open_in(struct audio_device *d, int handle, uint32_t which, struct audio_config *c, struct audio_in **in, uint32_t flags, const char *address, int source) {
    struct stream *s = usable(c, 0x10) ? stream_new(c) : NULL;
    *in = NULL;
    if (!s) return -EINVAL;
    s->in = (struct audio_in){.both = both, .gain = in_gain, .read = in_read, .lost = in_lost};
    *in = &s->in;
    return 0;
}
static void close_in(struct audio_device *d, struct audio_in *i) { free(i); }
static int dump_all(const struct audio_device *d, int fd) { return 0; }
static int microphones(const struct audio_device *d, void *all, size_t *count) { *count = 0; return -ENOSYS; }

static struct audio_device device;
static int close_(struct device *d) { return 0; }
static int open_(const struct module *m, const char *id, struct device **out) {
    if (strcmp(id, "audio_hw_if")) return -EINVAL;
    device = (struct audio_device){
        .common = {.tag = DEVICE_TAG, .version = 0x0200, .module = m, .close = close_},  // 2.0
        .devices = devices, .fine = fine, .voice_volume = voice_volume, .set_volume = no_volume, .get_volume = no_get_volume, .mode = mode,
        .set_mute = set_mute, .get_mute = get_mute, .set = set_all, .get = get_all, .in_size = in_size, .open_out = open_out, .close_out = close_out,
        .open_in = open_in, .close_in = close_in,
    };
    char api[92] = "";
    __system_property_get("ro.build.version.sdk", api);
    if (atoi(api) < 28) device.old.dump = dump_all;
    else device.since9.microphones = microphones, device.since9.dump = dump_all;
    *out = &device.common;
    return 0;
}
static const struct module_methods methods = {open_};
MODULE module MODULE_NAME = {.tag = MODULE_TAG, .version = 1, .id = "audio", .name = "droidcrate sound", .author = "droidcrate", .methods = &methods};
