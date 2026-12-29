// droidcrate's graphics memory (buffer.c) the way Android 8 to 13 ask for it: the interfaces
// android.hardware.graphics.mapper@2.1 and allocator@2.0. Each program loads this and makes its own memory; there is no
// service. What of Android's C++ classes is needed is written down here, in the same order and with the same layout, so
// that one library fits all these versions.
#include <functional>
#include <poll.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>
#include "buffer.h"

namespace android {
class RefBase {     // in libutils.so
protected:
    RefBase();
    virtual ~RefBase();
    virtual void onFirstRef();
    virtual void onLastStrongRef(const void *);
    virtual bool onIncStrongAttempted(uint32_t, const void *);
    virtual void onLastWeakRef(const void *);
private:
    void *const refs;
};
}

namespace {
template <class T> struct Pointer { alignas(8) T *at = nullptr; };
template <class T> struct Vec { Pointer<T> data; uint32_t count = 0; bool owned = false; };
struct Text : Vec<const char> {
    Text() {}
    Text(const char *s) { data.at = s; count = static_cast<uint32_t>(strlen(s)); }
};
struct Handle { Pointer<const native_handle> h; alignas(8) bool owned = false; };
static_assert(sizeof(Vec<int>) == 16 && sizeof(Text) == 16 && sizeof(Handle) == 16, "Android's layout");

// How a call went, as far as passing it on goes: always fine
class Status {
protected:
    int32_t exception = 0, error = 0;
    alignas(8) char text[24] = {};
    bool seen = false;
public:
    Status() {}
    ~Status() {}
};
template <class T> class Return : public Status { T value; public: Return(T v) : value(v) {} };
template <> class Return<void> : public Status {};
static_assert(sizeof(Status) == 40 && sizeof(Return<int32_t>) == 40, "Android's layout");
template <class... T> using Answer = std::function<void(T...)>;
using Texts = Vec<Text>;

struct Base : virtual android::RefBase {     // android.hidl.base@1.0::IBase
    virtual bool isRemote() const { return false; }
    virtual Return<void> interfaceChain(Answer<const Texts &>) = 0;
    virtual Return<void> debug(const Handle &, const Texts &) { return {}; }
    virtual Return<void> interfaceDescriptor(Answer<const Text &>) = 0;
    virtual Return<void> getHashChain(Answer<const Vec<uint8_t[32]> &> answer) { answer({}); return {}; }
    virtual Return<void> setHALInstrumentation() { return {}; }
    virtual Return<bool> linkToDeath(const void *, uint64_t) { return true; }
    virtual Return<void> ping() { return {}; }
    virtual Return<void> getDebugInfo(Answer<const uint64_t (&)[3]> answer) { answer({static_cast<uint64_t>(getpid()), 0, 2}); return {}; }
    virtual Return<void> notifySyspropsChanged() { return {}; }
    virtual Return<bool> unlinkToDeath(const void *) { return true; }
};
struct Names {   // a class and what it is made of
    const char *const *list;
    uint32_t count;
    void chain(const Answer<const Texts &> &answer) const {
        Text texts[4];
        for (uint32_t i = 0; i < count; i++) texts[i] = Text(list[i]);
        Texts all;
        all.data.at = texts;
        all.count = count;
        answer(all);
    }
};
#define IS_A(names) \
    Return<void> interfaceChain(Answer<const Texts &> answer) override { names.chain(answer); return {}; } \
    Return<void> interfaceDescriptor(Answer<const Text &> answer) override { answer(Text(names.list[0])); return {}; }

enum : int32_t { FINE = 0, BAD_DESCRIPTOR = 1, BAD_BUFFER = 2, BAD_VALUE = 3, NO_ROOM = 5, UNSUPPORTED = 7 };
struct Wish { uint32_t width, height, layers; int32_t format; uint64_t usage; };
struct Area { int32_t left, top, width, height; };
struct Planes { void *y, *cb, *cr; uint32_t ystride, cstride, step; };
using Descriptor = Vec<const uint32_t>;
constexpr uint32_t WORDS = sizeof(Wish) / 4;

// Waits until nobody draws into it any more, and gives its place in this program
struct buffer *ready(void *h, const Handle &fence, void **at) {
    struct buffer *b = buffer_of(static_cast<buffer_handle_t>(h));
    const native_handle *f = fence.h.at;
    if (f && f->numFds == 1) {
        struct pollfd wait = {f->data[0], POLLIN, 0};
        poll(&wait, 1, 3000);
    }
    *at = b ? buffer_map(b) : nullptr;
    return b;
}

const char *const mapper_list[] = {"android.hardware.graphics.mapper@2.1::IMapper", "android.hardware.graphics.mapper@2.0::IMapper", "android.hidl.base@1.0::IBase"};
constexpr Names mapper_names = {mapper_list, 3};
struct Mapper final : Base {
    IS_A(mapper_names)
    virtual Return<void> createDescriptor(const Wish &w, Answer<int32_t, const Descriptor &> answer) {
        Descriptor d;
        bool fine = w.layers == 1 && buffer_can(static_cast<int>(w.width), static_cast<int>(w.height), w.format);
        if (fine) { d.data.at = reinterpret_cast<const uint32_t *>(&w); d.count = WORDS; }
        answer(fine ? FINE : w.width && w.height && w.layers ? UNSUPPORTED : BAD_VALUE, d);
        return {};
    }
    virtual Return<void> importBuffer(const Handle &h, Answer<int32_t, void *> answer) {
        struct buffer *b = buffer_of(h.h.at), *copy = b ? buffer_copy(b) : nullptr;
        answer(copy ? FINE : b ? NO_ROOM : BAD_BUFFER, copy);
        return {};
    }
    virtual Return<int32_t> freeBuffer(void *h) {
        struct buffer *b = buffer_of(static_cast<buffer_handle_t>(h));
        if (!b) return BAD_BUFFER;
        buffer_free(b);
        return FINE;
    }
    virtual Return<void> lock(void *h, uint64_t, const Area &, const Handle &fence, Answer<int32_t, void *> answer) {
        void *at;
        struct buffer *b = ready(h, fence, &at);
        answer(at ? FINE : b ? NO_ROOM : BAD_BUFFER, at);
        return {};
    }
    virtual Return<void> lockYCbCr(void *h, uint64_t, const Area &, const Handle &fence, Answer<int32_t, const Planes &> answer) {
        void *at;
        struct buffer *b = ready(h, fence, &at);
        char *p = static_cast<char *>(at);
        if (at && b->step) answer(FINE, {p, p + b->cb, p + b->cr, static_cast<uint32_t>(b->stride), static_cast<uint32_t>(b->cstride), static_cast<uint32_t>(b->step)});
        else answer(!b ? BAD_BUFFER : at ? UNSUPPORTED : NO_ROOM, {});
        return {};
    }
    virtual Return<void> unlock(void *h, Answer<int32_t, const Handle &> answer) {
        answer(buffer_of(static_cast<buffer_handle_t>(h)) ? FINE : BAD_BUFFER, {});
        return {};
    }
    virtual Return<int32_t> validateBufferSize(void *h, const Wish &w, uint32_t stride) {
        struct buffer *b = buffer_of(static_cast<buffer_handle_t>(h));
        if (!b) return BAD_BUFFER;
        return w.layers == 1 && w.format == b->format && static_cast<int>(w.width) <= b->width && static_cast<int>(w.height) <= b->height &&
            static_cast<int>(stride) == b->stride ? FINE : BAD_VALUE;
    }
    virtual Return<void> getTransportSize(void *h, Answer<int32_t, uint32_t, uint32_t> answer) {
        bool fine = buffer_of(static_cast<buffer_handle_t>(h));
        answer(fine ? FINE : BAD_BUFFER, fine ? 1 : 0, fine ? BUFFER_INTS : 0);
        return {};
    }
    virtual Return<void> createDescriptor_2_1(const Wish &w, Answer<int32_t, const Descriptor &> answer) { return createDescriptor(w, answer); }
};

const char *const allocator_list[] = {"android.hardware.graphics.allocator@2.0::IAllocator", "android.hidl.base@1.0::IBase"};
constexpr Names allocator_names = {allocator_list, 2};
struct Allocator final : Base {
    IS_A(allocator_names)
    virtual Return<void> dumpDebugInfo(Answer<const Text &> answer) { answer(Text("")); return {}; }
    virtual Return<void> allocate(const Descriptor &d, uint32_t count, Answer<int32_t, uint32_t, const Vec<Handle> &> answer) {
        constexpr uint32_t MOST = 64;
        Handle handles[MOST];
        Vec<Handle> all;
        Wish w;
        int32_t e = d.count != WORDS ? BAD_DESCRIPTOR : count > MOST ? NO_ROOM : FINE;
        if (!e) memcpy(&w, d.data.at, sizeof w);
        uint32_t n = 0, stride = 0;
        for (struct buffer *b; !e && n < count; n++) {
            if (buffer_new(static_cast<int>(w.width), static_cast<int>(w.height), w.format, w.usage, 0, false, nullptr, &b)) { e = NO_ROOM; break; }
            handles[n].h.at = reinterpret_cast<const native_handle *>(b);
            stride = static_cast<uint32_t>(b->stride);
        }
        if (!e) { all.data.at = handles; all.count = n; }
        answer(e, stride, all);          // whoever asked makes copies of them
        while (n) buffer_free(buffer_of(handles[--n].h.at));
        return {};
    }
};
}

#define DOOR extern "C" __attribute__((visibility("default")))
DOOR Base *HIDL_FETCH_IMapper(const char *name) { return strcmp(name, "default") ? nullptr : new Mapper; }
DOOR Base *HIDL_FETCH_IAllocator(const char *name) { return strcmp(name, "default") ? nullptr : new Allocator; }
