// What Android expects of a driver ("HAL module"), as far as ours need it. The same as in Android's hardware/hardware.h,
// gralloc.h, hwcomposer.h and audio.h, for 64 bits.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

struct native_handle { int version, numFds, numInts, data[]; };
typedef const struct native_handle *buffer_handle_t;

struct module;
struct device;
struct module_methods { int (*open)(const struct module *, const char *id, struct device **); };
struct module {
    uint32_t tag;
    uint16_t version, hal_version;
    const char *id, *name, *author;
    const struct module_methods *methods;
    void *dso;
    uint64_t reserved[32 - 7];
};
struct device {
    uint32_t tag, version;
    const struct module *module;
    uint64_t reserved[12];
    int (*close)(struct device *);
};
_Static_assert(sizeof(struct module) == 248 && sizeof(struct device) == 120, "Android's layout");
#define MODULE_TAG 0x48574d54  // 'HWMT'
#define DEVICE_TAG 0x48574454  // 'HWDT'
#define MODULE __attribute__((visibility("default"))) struct
#define MODULE_NAME HMI        // the symbol that Android looks for

// ---- graphics memory ----
struct ycbcr { void *y, *cb, *cr; size_t ystride, cstride, chroma_step; uint32_t reserved[8]; };
struct gralloc_module {
    struct module common;
    int (*registerBuffer)(const struct gralloc_module *, buffer_handle_t);
    int (*unregisterBuffer)(const struct gralloc_module *, buffer_handle_t);
    int (*lock)(const struct gralloc_module *, buffer_handle_t, int usage, int l, int t, int w, int h, void **at);
    int (*unlock)(const struct gralloc_module *, buffer_handle_t);
    int (*perform)(const struct gralloc_module *, int what, ...);
    int (*lock_ycbcr)(const struct gralloc_module *, buffer_handle_t, int usage, int l, int t, int w, int h, struct ycbcr *);
    int (*lockAsync)(const struct gralloc_module *, buffer_handle_t, int usage, int l, int t, int w, int h, void **at, int fence);
    int (*unlockAsync)(const struct gralloc_module *, buffer_handle_t, int *fence);
    int (*lockAsync_ycbcr)(const struct gralloc_module *, buffer_handle_t, int usage, int l, int t, int w, int h, struct ycbcr *, int fence);
    void *reserved[3];
};
struct alloc_device {
    struct device common;
    int (*alloc)(struct alloc_device *, int w, int h, int format, int usage, buffer_handle_t *, int *stride);
    int (*free)(struct alloc_device *, buffer_handle_t);
    void (*dump)(struct alloc_device *, char *, int);
    void *reserved[7];
};

// ---- the display ----
struct rect { int left, top, right, bottom; };
struct region { size_t n; const struct rect *rects; };
enum { BY_ANDROID = 0, BY_US = 1, PICTURE = 3 };  // who draws a layer; the last: what Android has drawn itself
struct layer {
    int32_t by;
    uint32_t hints, flags;
    buffer_handle_t buffer;
    uint32_t transform;
    int32_t blending;
    struct rect from, to;
    struct region visible;
    int acquire, release;    // fences, which Android closes
    uint8_t alpha, pad[3];
    struct region damage;
    uint8_t reserved[8];
};
struct contents { int retire; void *display, *surface; uint32_t flags; size_t n; struct layer layers[]; };
_Static_assert(sizeof(struct layer) == 120 && offsetof(struct contents, layers) == 40, "Android's layout");
struct callbacks {
    void (*invalidate)(const struct callbacks *);
    void (*vsync)(const struct callbacks *, int display, int64_t when);
    void (*hotplug)(const struct callbacks *, int display, int connected);
};
struct composer {
    struct device common;
    int (*prepare)(struct composer *, size_t n, struct contents **);
    int (*set)(struct composer *, size_t n, struct contents **);
    int (*event)(struct composer *, int display, int event, int on);
    int (*blank)(struct composer *, int display, int blank);
    int (*query)(struct composer *, int what, int *value);
    void (*callbacks)(struct composer *, const struct callbacks *);
    void (*dump)(struct composer *, char *, int);
    int (*configs)(struct composer *, int display, uint32_t *configs, size_t *n);
    int (*attributes)(struct composer *, int display, uint32_t config, const uint32_t *which, int32_t *values);
    int (*active)(struct composer *, int display);
    int (*activate)(struct composer *, int display, int index);
    int (*cursor)(struct composer *, int display, int x, int y);
    void *reserved[1];
};

// ---- sound ----
#define AUDIO_16_BIT 1  // the format
struct audio_config { uint32_t rate, channels, format; };  // and more behind it; channels is a mask
struct audio {
    uint32_t (*get_rate)(const struct audio *);
    int (*set_rate)(struct audio *, uint32_t);
    size_t (*buffer_size)(const struct audio *);
    uint32_t (*get_channels)(const struct audio *);
    uint32_t (*get_format)(const struct audio *);
    int (*set_format)(struct audio *, uint32_t);
    int (*standby)(struct audio *);
    int (*dump)(const struct audio *, int fd);
    uint32_t (*get_device)(const struct audio *);
    int (*set_device)(struct audio *, uint32_t);
    int (*set_parameters)(struct audio *, const char *);
    char *(*get_parameters)(const struct audio *, const char *);
    int (*add_effect)(const struct audio *, void *);
    int (*remove_effect)(const struct audio *, void *);
};
struct timespec;
struct audio_out {
    struct audio both;
    uint32_t (*latency)(const struct audio_out *);
    int (*volume)(struct audio_out *, float left, float right);
    ssize_t (*write)(struct audio_out *, const void *, size_t);
    int (*render_position)(const struct audio_out *, uint32_t *frames);
    int (*next_write)(const struct audio_out *, int64_t *);
    int (*callback)(struct audio_out *, void *, void *);
    int (*pause)(struct audio_out *);
    int (*resume)(struct audio_out *);
    int (*drain)(struct audio_out *, int);
    int (*flush)(struct audio_out *);
    int (*presentation_position)(const struct audio_out *, uint64_t *frames, struct timespec *);
    void *later[24];    // Android 8 and newer
};
struct audio_in {
    struct audio both;
    int (*gain)(struct audio_in *, float);
    ssize_t (*read)(struct audio_in *, void *, size_t);
    uint32_t (*lost)(struct audio_in *);
    int (*position)(const struct audio_in *, int64_t *frames, int64_t *time);
    void *later[24];
};
struct audio_device {
    struct device common;
    uint32_t (*devices)(const struct audio_device *);
    int (*fine)(const struct audio_device *);
    int (*voice_volume)(struct audio_device *, float);
    int (*set_volume)(struct audio_device *, float);
    int (*get_volume)(struct audio_device *, float *);
    int (*mode)(struct audio_device *, int);
    int (*set_mute)(struct audio_device *, bool);
    int (*get_mute)(const struct audio_device *, bool *);
    int (*set)(struct audio_device *, const char *);
    char *(*get)(const struct audio_device *, const char *);
    size_t (*in_size)(const struct audio_device *, const struct audio_config *);
    int (*open_out)(struct audio_device *, int handle, uint32_t device, uint32_t flags, struct audio_config *, struct audio_out **, const char *address);
    void (*close_out)(struct audio_device *, struct audio_out *);
    int (*open_in)(struct audio_device *, int handle, uint32_t device, struct audio_config *, struct audio_in **, uint32_t flags, const char *address, int source);
    void (*close_in)(struct audio_device *, struct audio_in *);
    union {
        struct { int (*dump)(const struct audio_device *, int fd); void *later[24]; } old;  // up to Android 8
        struct {
            int (*microphones)(const struct audio_device *, void *all, size_t *count);
            int (*dump)(const struct audio_device *, int fd);
        } since9;
    };
};

// ---- the cameras ---- (what later versions add at the end is only read if a driver says that it is that new)
struct camera_info {
    int facing, orientation;    // facing: 0 is the back
    uint32_t device_version;
    const void *description;    // camera_metadata, as everywhere below
    int cost;
    char **conflicts;
    size_t conflict_count;
};
struct vendor_tags { void *functions[5], *reserved[8]; };
struct camera_module {
    struct module common;
    int (*count)(void);
    int (*info)(int id, struct camera_info *);
    int (*callbacks)(const void *);
    void (*vendor_tags)(struct vendor_tags *);
    int (*open_legacy)(const struct module *, const char *id, uint32_t version, struct device **);
    int (*torch)(const char *id, bool on);
    int (*init)(void);
    void *reserved[5];
};
struct camera_stream {
    int type;                   // 0: out of the camera
    uint32_t width, height;
    int format;
    uint32_t usage, max_buffers;
    void *priv;
    int32_t colors;
    int rotation;
    void *reserved[7];
};
struct camera_streams { uint32_t count; struct camera_stream **all; uint32_t mode; const void *settings; };
struct camera_buffer { struct camera_stream *stream; buffer_handle_t *buffer; int status, acquire, release; };  // status: 0 is fine; then fences
struct camera_request {
    uint32_t frame;
    const void *settings;       // NULL: those of the last one
    struct camera_buffer *input;
    uint32_t count;
    const struct camera_buffer *buffers;
};
struct camera_result {
    uint32_t frame;
    const void *result;
    uint32_t count;
    const struct camera_buffer *buffers, *input;
    uint32_t part;
    void *later[3];
};
struct camera_message {
    int type;                   // 1: an error, 2: the shutter
    union {
        struct { uint32_t frame; struct camera_stream *stream; int code; } error;    // code 4: a buffer without a picture
        struct { uint32_t frame; uint64_t time; } shutter;
        uint8_t room[32];
    };
};
struct camera_callbacks {
    void (*result)(const struct camera_callbacks *, const struct camera_result *);
    void (*notify)(const struct camera_callbacks *, const struct camera_message *);
};
struct camera_device;
struct camera_functions {
    int (*initialize)(const struct camera_device *, const struct camera_callbacks *);
    int (*configure)(const struct camera_device *, struct camera_streams *);
    void *unused;
    const void *(*defaults)(const struct camera_device *, int kind);
    int (*request)(const struct camera_device *, struct camera_request *);
    void *unused2;
    void (*dump)(const struct camera_device *, int fd);
    int (*flush)(const struct camera_device *);
    void *reserved[8];
};
struct camera_device { struct device common; const struct camera_functions *functions; void *priv; };
_Static_assert(sizeof(struct camera_stream) == 96 && offsetof(struct camera_stream, priv) == 24 && sizeof(struct camera_buffer) == 32
    && offsetof(struct camera_result, part) == 40 && offsetof(struct camera_message, shutter.time) == 16, "Android's layout");
