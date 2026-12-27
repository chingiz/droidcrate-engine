// A piece of graphics memory: a file without a name that every program that needs it maps.
//
// Everything is drawn by the processor, so it is ordinary shared memory. Its rows have no gaps: the engine's window
// counts on that.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include "hal.h"

#define BUFFER_MAGIC 0x43424344  // "DCBC"
struct buffer {
    int version, fds, ints;                    // what Android sees, a native_handle; then the file and our numbers
    int fd;
    int magic, format, width, height, stride;  // stride: in points; for the kinds with several planes, of the first, in bytes
    int cstride, step;                         // the colors of a camera's or a video's picture: bytes in a row, and between two values
    int cb, cr;                                // where they start
    uint32_t size;                             // of the picture; notes and what an app has reserved follow it
    uint32_t reserved;
    uint32_t notes;                            // where `struct notes` is, or 0
    uint32_t usage[2], id[2];
    char name[32];
    int pid;                                   // `at` is only true in this process
    int at[2];
};
#define BUFFER_INTS ((int)(sizeof(struct buffer) / 4) - 4)

enum {
    RGBA = 1, RGBX, RGB, RGB565, BGRA, RGBA_HALF = 0x16, RGBA_1010102 = 0x2b, R8 = 0x38,
    RAW16 = 0x20, BLOB = 0x21, ANY = 0x22, YUV420 = 0x23, NV21 = 0x11, YV12 = 0x32315659, Y8 = 0x20203859, Y16 = 0x20363159,
};

// What Android 12 and newer note about a picture, for all programs that use it
struct notes {
    int32_t colors, blending;                  // Dataspace, BlendMode
    uint32_t smpte2086, cta861_3, smpte2094_10, smpte2094_40;  // how many bytes of them are set
    uint8_t mastering[40], levels[8], dynamic10[1024], dynamic40[1024];
};

#ifdef __cplusplus
extern "C" {
#endif
// 0 or an error; without `notes` it is only the picture. The caller frees it with buffer_free.
int buffer_new(int width, int height, int format, uint64_t usage, uint64_t reserved, bool notes, const char *name, struct buffer **);
bool buffer_can(int width, int height, int format);
struct buffer *buffer_copy(const struct buffer *);  // for this program, with a file of its own
void buffer_free(struct buffer *);
void *buffer_map(struct buffer *);                  // where it is in this program, or NULL
void buffer_unmap(struct buffer *);

static inline struct buffer *buffer_of(buffer_handle_t h) {
    struct buffer *b = (struct buffer *)(uintptr_t)h;
    return b && b->fds == 1 && b->ints == BUFFER_INTS && b->magic == BUFFER_MAGIC ? b : NULL;
}
static inline uint64_t buffer_whole(const struct buffer *b) {
    return (uint64_t)b->size + (b->notes ? 16384 : 0) + (((uint64_t)b->reserved + 16383) & ~(uint64_t)16383);
}
#ifdef __cplusplus
}
#endif
