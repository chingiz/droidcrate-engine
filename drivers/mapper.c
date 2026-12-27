// droidcrate's graphics memory (buffer.c) the way Android 12 and newer ask for it, the "stable C" mapper:
// AIMapper_loadIMapper of mapper.droidcrate.so. The same as Android's hardware/graphics/mapper/IMapper.h.
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "buffer.h"

enum { FINE = 0, BAD_BUFFER = 2, BAD_VALUE = 3, NO_ROOM = 5, UNKNOWN = 7 };
struct area { int32_t left, top, right, bottom; };
struct kind { const char *name; int64_t value; };
struct about_kind { struct kind kind; const char *text; bool get, set; uint8_t reserved[32]; };
typedef void dumped(void *context, struct kind, const void *value, size_t);
struct mapper {
    _Alignas(16) uint32_t version;
    _Alignas(8) struct {
        int (*import)(buffer_handle_t, buffer_handle_t *);
        int (*release)(buffer_handle_t);
        int (*transport)(buffer_handle_t, uint32_t *fds, uint32_t *ints);
        int (*lock)(buffer_handle_t, uint64_t usage, struct area, int fence, void **);
        int (*unlock)(buffer_handle_t, int *fence);
        int (*flush)(buffer_handle_t);
        int (*reread)(buffer_handle_t);
        int32_t (*get)(buffer_handle_t, struct kind, void *, size_t);
        int32_t (*get_standard)(buffer_handle_t, int64_t, void *, size_t);
        int (*set)(buffer_handle_t, struct kind, const void *, size_t);
        int (*set_standard)(buffer_handle_t, int64_t, const void *, size_t);
        int (*kinds)(const struct about_kind **, size_t *);
        int (*dump)(buffer_handle_t, dumped *, void *context);
        int (*dump_all)(void (*begin)(void *), dumped *, void *context);
        int (*reserved)(buffer_handle_t, void **, uint64_t *);
    } v5;
};
_Static_assert(sizeof(struct mapper) == 128 && offsetof(struct mapper, v5) == 8, "Android's layout");

#define STANDARD "android.hardware.graphics.common.StandardMetadataType"
enum { ID = 1, NAME, WIDTH, HEIGHT, LAYERS, FORMAT, FOURCC, MODIFIER, USAGE, SIZE, PROTECTED, COMPRESSION, INTERLACED, SITING,
       PLANES, CROP, COLORS, BLENDING, MASTERING, LEVELS, DYNAMIC40, DYNAMIC10, STRIDE, KINDS };

static int import(buffer_handle_t h, buffer_handle_t *out) {
    struct buffer *b = buffer_of(h), *copy = b ? buffer_copy(b) : NULL;
    *out = (buffer_handle_t)copy;
    return copy ? FINE : b ? NO_ROOM : BAD_BUFFER;
}
static int release(buffer_handle_t h) {
    struct buffer *b = buffer_of(h);
    if (!b) return BAD_BUFFER;
    buffer_free(b);
    return FINE;
}
static int transport(buffer_handle_t h, uint32_t *fds, uint32_t *ints) {
    if (!buffer_of(h)) return BAD_BUFFER;
    *fds = 1;
    *ints = (uint32_t)BUFFER_INTS;
    return FINE;
}
static int lock(buffer_handle_t h, uint64_t usage, struct area area, int fence, void **out) {
    struct buffer *b = buffer_of(h);
    if (fence >= 0) {
        poll(&(struct pollfd){.fd = fence, .events = POLLIN}, 1, 3000);
        close(fence);
    }
    if (!b) return BAD_BUFFER;
    if (!(usage & 0xff)) return BAD_VALUE;
    *out = buffer_map(b);
    return *out ? FINE : NO_ROOM;
}
static int unlock(buffer_handle_t h, int *fence) {
    *fence = -1;
    return buffer_of(h) ? FINE : BAD_BUFFER;
}
static int flush(buffer_handle_t h) { return buffer_of(h) ? FINE : BAD_BUFFER; }

// ---- what a buffer is: written as numbers of 4 and 8 bytes, and texts with their length before them ----
struct writer { char *at; size_t room; int32_t size; };
static void put(struct writer *w, const void *from, size_t n) {
    if (n <= w->room) { memcpy(w->at, from, n); w->at += n; w->room -= n; }
    else w->room = 0;
    w->size += (int32_t)n;
}
static void put4(struct writer *w, uint32_t v) { put(w, &v, 4); }
static void put8(struct writer *w, uint64_t v) { put(w, &v, 8); }
static void text(struct writer *w, const char *s) { put8(w, strlen(s)); put(w, s, strlen(s)); }
static void part(struct writer *w, int64_t kind, int from, int bits) {  // a component of a plane
    text(w, "android.hardware.graphics.common.PlaneLayoutComponentType");
    put8(w, (uint64_t)kind); put8(w, (uint64_t)from); put8(w, (uint64_t)bits);
}
static void plane(struct writer *w, uint64_t at, int bits, int stride, int width, int height, int sub) {
    put8(w, at); put8(w, (uint64_t)bits); put8(w, (uint64_t)stride);
    put8(w, (uint64_t)width); put8(w, (uint64_t)height); put8(w, (uint64_t)stride * (uint64_t)height);
    put8(w, (uint64_t)sub); put8(w, (uint64_t)sub);
}
enum { Y = 1, CB = 2, CR = 4, R = 1 << 10, G = 1 << 11, B = 1 << 12, RAW = 1 << 20, A = 1 << 30 };

static const struct format {
    int format, bits;
    const char *fourcc;
    struct { int kind, from, bits; } parts[4];
} formats[] = {
    {RGBA, 32, "AB24", {{R, 0, 8}, {G, 8, 8}, {B, 16, 8}, {A, 24, 8}}},
    {ANY, 32, "AB24", {{R, 0, 8}, {G, 8, 8}, {B, 16, 8}, {A, 24, 8}}},
    {RGBX, 32, "XB24", {{R, 0, 8}, {G, 8, 8}, {B, 16, 8}}},
    {BGRA, 32, "AR24", {{B, 0, 8}, {G, 8, 8}, {R, 16, 8}, {A, 24, 8}}},
    {RGB, 24, "BG24", {{R, 0, 8}, {G, 8, 8}, {B, 16, 8}}},
    {RGB565, 16, "RG16", {{B, 0, 5}, {G, 5, 6}, {R, 11, 5}}},
    {RGBA_1010102, 32, "AB30", {{R, 0, 10}, {G, 10, 10}, {B, 20, 10}, {A, 30, 2}}},
    {RGBA_HALF, 64, "AB4H", {{R, 0, 16}, {G, 16, 16}, {B, 32, 16}, {A, 48, 16}}},
    {R8, 8, "R8  ", {{R, 0, 8}}},
    {BLOB, 8, "R8  ", {{RAW, 0, 8}}},
    {RAW16, 16, "R16 ", {{RAW, 0, 16}}},
    {Y8, 8, "R8  ", {{Y, 0, 8}}},
    {Y16, 16, "R16 ", {{Y, 0, 16}}},
    {YV12, 8, "YV12", {{Y, 0, 8}}},
    {NV21, 8, "NV21", {{Y, 0, 8}}},
    {YUV420, 8, "NV21", {{Y, 0, 8}}},
};
static const struct format *format_of(const struct buffer *b) {
    for (size_t i = 0; i < sizeof formats / sizeof *formats; i++)
        if (formats[i].format == b->format) return &formats[i];
    return &formats[0];
}
static void planes(struct writer *w, const struct buffer *b) {
    const struct format *f = format_of(b);
    int parts = 0;
    put8(w, b->step == 1 ? 3 : b->step == 2 ? 2 : 1);
    while (parts < 4 && f->parts[parts].kind) parts++;
    put8(w, (uint64_t)parts);
    for (int i = 0; i < parts; i++) part(w, f->parts[i].kind, f->parts[i].from, f->parts[i].bits);
    plane(w, 0, f->bits, b->stride * f->bits / 8, b->width, b->height, 1);
    int cw = (b->width + 1) / 2, ch = (b->height + 1) / 2;
    if (b->step == 2) {
        put8(w, 2);
        part(w, CR, 0, 8);
        part(w, CB, 8, 8);
        plane(w, (uint64_t)b->cr, 16, b->cstride, cw, ch, 2);
    } else if (b->step == 1) {
        put8(w, 1); part(w, CR, 0, 8); plane(w, (uint64_t)b->cr, 8, b->cstride, cw, ch, 2);
        put8(w, 1); part(w, CB, 0, 8); plane(w, (uint64_t)b->cb, 8, b->cstride, cw, ch, 2);
    }
}

static struct notes *notes_of(struct buffer *b) {
    char *at = b->notes ? buffer_map(b) : NULL;
    return at ? (struct notes *)(void *)(at + b->notes) : NULL;
}

static int32_t get_standard(buffer_handle_t h, int64_t kind, void *out, size_t room) {
    struct buffer *b = buffer_of(h);
    if (!b) return -BAD_BUFFER;
    struct writer w = {out, out ? room : 0, 0};
    struct notes *n = kind >= COLORS && kind <= DYNAMIC10 ? notes_of(b) : NULL;
    text(&w, STANDARD);
    put8(&w, (uint64_t)kind);
    switch (kind) {
    case ID: put(&w, b->id, 8); break;
    case NAME: text(&w, b->name); break;
    case WIDTH: put8(&w, (uint64_t)b->width); break;
    case HEIGHT: put8(&w, (uint64_t)b->height); break;
    case LAYERS: put8(&w, 1); break;
    case FORMAT: put4(&w, (uint32_t)b->format); break;
    case FOURCC: put(&w, format_of(b)->fourcc, 4); break;
    case MODIFIER: case PROTECTED: put8(&w, 0); break;
    case USAGE: put(&w, b->usage, 8); break;
    case SIZE: put8(&w, b->size); break;
    case COMPRESSION: text(&w, "android.hardware.graphics.common.Compression"); put8(&w, 0); break;
    case INTERLACED: text(&w, "android.hardware.graphics.common.Interlaced"); put8(&w, 0); break;
    case SITING: text(&w, "android.hardware.graphics.common.ChromaSiting"); put8(&w, b->step ? 2 : 0); break;
    case PLANES: planes(&w, b); break;
    case CROP: {
        int count = b->step == 1 ? 3 : b->step == 2 ? 2 : 1;
        put8(&w, (uint64_t)count);
        for (int i = 0; i < count; i++) {
            put4(&w, 0); put4(&w, 0);
            put4(&w, (uint32_t)(i ? (b->width + 1) / 2 : b->width)); put4(&w, (uint32_t)(i ? (b->height + 1) / 2 : b->height));
        }
        break;
    }
    case COLORS: put4(&w, n ? (uint32_t)n->colors : 0); break;
    case BLENDING: put4(&w, n ? (uint32_t)n->blending : 0); break;
    case MASTERING: if (!n || !n->smpte2086) return 0; put(&w, n->mastering, sizeof n->mastering); break;
    case LEVELS: if (!n || !n->cta861_3) return 0; put(&w, n->levels, sizeof n->levels); break;
    case DYNAMIC40: if (!n || !n->smpte2094_40) return 0; put8(&w, n->smpte2094_40); put(&w, n->dynamic40, n->smpte2094_40); break;
    case DYNAMIC10: if (!n || !n->smpte2094_10) return 0; put8(&w, n->smpte2094_10); put(&w, n->dynamic10, n->smpte2094_10); break;
    case STRIDE: put4(&w, (uint32_t)b->stride); break;
    default: return -UNKNOWN;
    }
    return w.size;
}
static int32_t get(buffer_handle_t h, struct kind kind, void *out, size_t room) {
    return strcmp(kind.name, STANDARD) ? -UNKNOWN : get_standard(h, kind.value, out, room);
}

// `from` begins with the kind, like what get_standard writes. Nothing at all takes a note away.
static int note(const char *from, size_t n, void *to, size_t size, uint32_t *is) {
    if (n && n != size) return UNKNOWN;
    if (n) memcpy(to, from, n);
    if (is) *is = (uint32_t)n;
    return FINE;
}
static int dynamic(const char *from, size_t n, uint8_t to[1024], uint32_t *is) {
    uint64_t size = 0;
    if (n) {
        if (n < 8) return UNKNOWN;
        memcpy(&size, from, 8);
        if (size != n - 8) return UNKNOWN;
        if (size > 1024) return NO_ROOM;
        memcpy(to, from + 8, size);
    }
    *is = (uint32_t)size;
    return FINE;
}
static int set_standard(buffer_handle_t h, int64_t kind, const void *value, size_t n) {
    static const size_t head = 8 + sizeof STANDARD - 1 + 8;
    struct buffer *b = buffer_of(h);
    if (!b) return BAD_BUFFER;
    if (kind <= 0 || kind >= KINDS) return UNKNOWN;
    if (kind < COLORS || kind == STRIDE) return kind <= FORMAT || kind == USAGE ? BAD_VALUE : UNKNOWN;
    struct notes *to = notes_of(b);
    if (!to) return NO_ROOM;
    const char *from = value;
    if (n) {
        int64_t said;
        if (n < head || memcmp(from + 8, STANDARD, sizeof STANDARD - 1)) return UNKNOWN;
        memcpy(&said, from + head - 8, 8);
        if (said != kind) return UNKNOWN;
        from += head;
        n -= head;
    }
    switch (kind) {
    case COLORS: return n ? note(from, n, &to->colors, 4, NULL) : UNKNOWN;
    case BLENDING: return n ? note(from, n, &to->blending, 4, NULL) : UNKNOWN;
    case MASTERING: return note(from, n, to->mastering, sizeof to->mastering, &to->smpte2086);
    case LEVELS: return note(from, n, to->levels, sizeof to->levels, &to->cta861_3);
    case DYNAMIC40: return dynamic(from, n, to->dynamic40, &to->smpte2094_40);
    default: return dynamic(from, n, to->dynamic10, &to->smpte2094_10);
    }
}
static int set(buffer_handle_t h, struct kind kind, const void *value, size_t n) {
    return strcmp(kind.name, STANDARD) ? UNKNOWN : set_standard(h, kind.value, value, n);
}

static int kinds(const struct about_kind **out, size_t *n) {
    static struct about_kind all[KINDS - 1];
    for (int i = 1; i < KINDS; i++) all[i - 1] = (struct about_kind){.kind = {STANDARD, i}, .get = true, .set = i >= COLORS && i < STRIDE};
    *out = all;
    *n = KINDS - 1;
    return FINE;
}
static int dump(buffer_handle_t h, dumped *tell, void *context) {
    char value[2048];
    if (!buffer_of(h)) return BAD_BUFFER;
    for (int i = 1; i < KINDS; i++) {
        int32_t n = get_standard(h, i, value, sizeof value);
        if (n > 0 && (size_t)n <= sizeof value) tell(context, (struct kind){STANDARD, i}, value, (size_t)n);
    }
    return FINE;
}
static int dump_all(void (*begin)(void *), dumped *tell, void *context) { return FINE; }
static int reserved(buffer_handle_t h, void **out, uint64_t *size) {
    struct buffer *b = buffer_of(h);
    *out = NULL;
    *size = 0;
    if (!b) return BAD_BUFFER;
    if (!b->reserved) return FINE;
    char *at = buffer_map(b);
    if (!at) return NO_ROOM;
    *out = at + b->size + (b->notes ? 16384 : 0);
    *size = b->reserved;
    return FINE;
}

__attribute__((visibility("default"))) int AIMapper_loadIMapper(struct mapper **out);
int AIMapper_loadIMapper(struct mapper **out) {
    static struct mapper mapper = {.version = 5, .v5 = {
        .import = import, .release = release, .transport = transport, .lock = lock, .unlock = unlock, .flush = flush, .reread = flush,
        .get = get, .get_standard = get_standard, .set = set, .set_standard = set_standard, .kinds = kinds, .dump = dump,
        .dump_all = dump_all, .reserved = reserved,
    }};
    *out = &mapper;
    return FINE;
}
