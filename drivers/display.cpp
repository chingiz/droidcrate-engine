// droidcrate's display (screen.c) and graphics memory (buffer.c) the way Android 13 and newer ask for them: two services,
// IComposer (composer3) and IAllocator, in one program.
//
// SurfaceFlinger draws the whole picture itself while a window shows it. While none does, this program says that it
// draws everything, so that nobody has to.
#include <aidl/android/hardware/graphics/allocator/AllocationError.h>
#include <aidl/android/hardware/graphics/allocator/BnAllocator.h>
#include <aidl/android/hardware/graphics/composer3/BnComposer.h>
#include <aidl/android/hardware/graphics/composer3/BnComposerClient.h>
#include <android/binder_ibinder.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <unistd.h>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>
#include "screen.h"

using namespace aidl::android::hardware::graphics::composer3;
namespace common = aidl::android::hardware::graphics::common;
namespace allocator = aidl::android::hardware::graphics::allocator;
using aidl::android::hardware::common::NativeHandle;
using ndk::ScopedAStatus;
using ndk::ScopedFileDescriptor;
template <typename T> using list = std::vector<T>;

static ScopedAStatus ok() { return ScopedAStatus::ok(); }
static ScopedAStatus no(int why) { return ScopedAStatus::fromServiceSpecificError(why); }

// ---- graphics memory ----
struct Allocator : allocator::BnAllocator {
    static bool can(const allocator::BufferDescriptorInfo &d) {
        const uint64_t usage = static_cast<uint64_t>(d.usage), closed = 1 << 14, unknown = 0xfffeull << 32;
        return d.layerCount == 1 && !(usage & (closed | unknown)) && d.reservedSize >= 0 && d.reservedSize <= 1 << 26 && d.additionalOptions.empty() &&
               buffer_can(d.width, d.height, static_cast<int>(d.format));
    }
    ScopedAStatus allocate(const list<uint8_t> &, int32_t, allocator::AllocationResult *) override {
        return no(static_cast<int>(allocator::AllocationError::UNSUPPORTED));  // only with the mapper before ours
    }
    ScopedAStatus allocate2(const allocator::BufferDescriptorInfo &d, int32_t count, allocator::AllocationResult *out) override {
        if (!can(d) || count < 0 || count > 64) return no(static_cast<int>(allocator::AllocationError::UNSUPPORTED));
        char name[32] = "";
        memcpy(name, d.name.data(), sizeof name - 1);
        for (int i = 0; i < count; i++) {
            struct buffer *b;
            if (buffer_new(d.width, d.height, static_cast<int>(d.format), static_cast<uint64_t>(d.usage), static_cast<uint64_t>(d.reservedSize), true, name, &b))
                return no(static_cast<int>(allocator::AllocationError::NO_RESOURCES));
            NativeHandle h;
            h.fds.emplace_back(b->fd);
            h.ints.assign(&b->magic, &b->magic + BUFFER_INTS);
            out->stride = b->stride;
            out->buffers.push_back(std::move(h));
            free(b);  // its file goes on in the answer
        }
        return ok();
    }
    ScopedAStatus isSupported(const allocator::BufferDescriptorInfo &d, bool *out) override { *out = can(d); return ok(); }
    ScopedAStatus getIMapperLibrarySuffix(std::string *out) override { *out = "droidcrate"; return ok(); }
};

// ---- the display ----
static constexpr int64_t kDisplay = 0;
static std::mutex mutex;
static std::shared_ptr<IComposerCallback> calls;
static std::shared_ptr<IComposerCallback> listener() { std::lock_guard<std::mutex> l(mutex); return calls; }

struct Free { void operator()(struct buffer *b) const { buffer_free(b); } };
using Picture = std::unique_ptr<struct buffer, Free>;
static Picture picture(const NativeHandle &h) {
    struct buffer b = {};
    if (h.fds.size() != 1 || h.ints.size() != static_cast<size_t>(BUFFER_INTS)) return nullptr;
    b.version = sizeof(struct native_handle);
    b.fds = 1;
    b.ints = BUFFER_INTS;
    b.fd = h.fds[0].get();
    memcpy(&b.magic, h.ints.data(), h.ints.size() * 4);
    return Picture(b.magic == BUFFER_MAGIC ? buffer_copy(&b) : nullptr);
}

struct Client : BnComposerClient {
    std::mutex mine;
    std::map<int64_t, Composition> layers;
    std::set<int64_t> moved;                  // the layers that we have asked Android to draw
    int64_t last = 0;
    list<Picture> pictures = list<Picture>(64);
    int now = -1;                             // which of them is Android's drawing

    ~Client() override {
        screen_ticking(false);
        std::lock_guard<std::mutex> l(mutex);
        calls = nullptr;
    }

    void command(const DisplayCommand &c, list<CommandResultPayload> *out) {
        for (const auto &l : c.layers)
            if (l.composition) {
                auto found = layers.find(l.layer);
                if (found != layers.end()) found->second = l.composition->composition;
            }
        if (c.clientTarget) {
            const Buffer &b = c.clientTarget->buffer;
            if (b.fence.get() >= 0) {
                struct pollfd p = {b.fence.get(), POLLIN, 0};
                poll(&p, 1, 3000);
            }
            if (b.slot >= 0 && static_cast<size_t>(b.slot) < pictures.size()) {
                if (b.handle) pictures[static_cast<size_t>(b.slot)] = picture(*b.handle);
                now = b.slot;
            }
        }
        if (c.validateDisplay || c.presentOrValidateDisplay) {
            if (c.presentOrValidateDisplay) out->emplace_back(PresentOrValidate{.display = kDisplay, .result = PresentOrValidate::Result::Validated});
            ChangedCompositionTypes changed;
            changed.display = kDisplay;
            moved.clear();
            const bool seen = screen_seen();
            for (const auto &[id, by] : layers)
                if (by != Composition::CLIENT && by != Composition::INVALID && (seen || by == Composition::SIDEBAND)) {
                    changed.layers.push_back({.layer = id, .composition = Composition::CLIENT});
                    moved.insert(id);
                }
            if (!changed.layers.empty()) out->emplace_back(std::move(changed));
        }
        if (c.acceptDisplayChanges) {
            for (int64_t id : moved) {
                auto found = layers.find(id);
                if (found != layers.end()) found->second = Composition::CLIENT;
            }
            moved.clear();
        }
        if (c.presentDisplay && now >= 0 && pictures[static_cast<size_t>(now)] && screen_seen()) screen_show(pictures[static_cast<size_t>(now)].get());
    }
    ScopedAStatus executeCommands(const list<DisplayCommand> &commands, list<CommandResultPayload> *out) override {
        std::lock_guard<std::mutex> l(mine);
        for (size_t i = 0; i < commands.size(); i++)
            if (commands[i].display == kDisplay) command(commands[i], out);
            else out->emplace_back(CommandError{.commandIndex = static_cast<int32_t>(i), .errorCode = EX_BAD_DISPLAY});
        return ok();
    }
    ScopedAStatus createLayer(int64_t d, int32_t, int64_t *out) override {
        if (d != kDisplay) return no(EX_BAD_DISPLAY);
        std::lock_guard<std::mutex> l(mine);
        layers[*out = ++last] = Composition::INVALID;
        return ok();
    }
    ScopedAStatus destroyLayer(int64_t d, int64_t layer) override {
        std::lock_guard<std::mutex> l(mine);
        return d != kDisplay ? no(EX_BAD_DISPLAY) : layers.erase(layer) ? ok() : no(EX_BAD_LAYER);
    }
    ScopedAStatus setClientTargetSlotCount(int64_t d, int32_t count) override {
        if (d != kDisplay) return no(EX_BAD_DISPLAY);
        if (count < 1 || count > 256) return no(EX_BAD_PARAMETER);
        std::lock_guard<std::mutex> l(mine);
        pictures.clear();
        pictures.resize(static_cast<size_t>(count));
        now = -1;
        return ok();
    }

    ScopedAStatus registerCallback(const std::shared_ptr<IComposerCallback> &c) override {
        { std::lock_guard<std::mutex> l(mutex); calls = c; }
        int32_t version = 1;
        c->getInterfaceVersion(&version);
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
        if (version < 3) c->onHotplug(kDisplay, true);
        else c->onHotplugEvent(kDisplay, common::DisplayHotplugEvent::CONNECTED);
        return ok();
    }
    ScopedAStatus setVsyncEnabled(int64_t, bool on) override { screen_ticking(on); return ok(); }
    ScopedAStatus setPowerMode(int64_t, PowerMode m) override { return m == PowerMode::ON || m == PowerMode::OFF ? ok() : no(EX_UNSUPPORTED); }

    // what the display is
    static int period() { return 1000000000 / screen.fps; }
    ScopedAStatus getActiveConfig(int64_t, int32_t *out) override { *out = 0; return ok(); }
    ScopedAStatus getDisplayConfigs(int64_t, list<int32_t> *out) override { *out = {0}; return ok(); }
    ScopedAStatus getDisplayConfigurations(int64_t, int32_t, list<DisplayConfiguration> *out) override {
        DisplayConfiguration c;
        c.configId = 0;
        c.width = screen.width;
        c.height = screen.height;
        c.dpi = DisplayConfiguration::Dpi{static_cast<float>(screen.dpi), static_cast<float>(screen.dpi)};
        c.configGroup = 0;
        c.vsyncPeriod = period();
        out->push_back(std::move(c));
        return ok();
    }
    ScopedAStatus getDisplayAttribute(int64_t, int32_t config, DisplayAttribute a, int32_t *out) override {
        if (config) return no(EX_BAD_CONFIG);
        switch (a) {
        case DisplayAttribute::WIDTH: *out = screen.width; break;
        case DisplayAttribute::HEIGHT: *out = screen.height; break;
        case DisplayAttribute::VSYNC_PERIOD: *out = period(); break;
        case DisplayAttribute::DPI_X: case DisplayAttribute::DPI_Y: *out = screen.dpi * 1000; break;
        case DisplayAttribute::CONFIG_GROUP: *out = 0; break;
        default: *out = -1; return no(EX_BAD_PARAMETER);
        }
        return ok();
    }
    ScopedAStatus getDisplayName(int64_t, std::string *out) override { *out = "droidcrate"; return ok(); }
    ScopedAStatus getDisplayVsyncPeriod(int64_t, int32_t *out) override { *out = period(); return ok(); }
    ScopedAStatus getDisplayConnectionType(int64_t, DisplayConnectionType *out) override { *out = DisplayConnectionType::INTERNAL; return ok(); }
    ScopedAStatus getDisplayPhysicalOrientation(int64_t, common::Transform *out) override { *out = common::Transform::NONE; return ok(); }
    ScopedAStatus getDisplayCapabilities(int64_t, list<DisplayCapability> *) override { return ok(); }
    ScopedAStatus getDisplayIdentificationData(int64_t, DisplayIdentification *) override { return no(EX_UNSUPPORTED); }
    ScopedAStatus getColorModes(int64_t, list<ColorMode> *out) override { *out = {ColorMode::NATIVE}; return ok(); }
    ScopedAStatus getRenderIntents(int64_t, ColorMode, list<RenderIntent> *out) override { *out = {RenderIntent::COLORIMETRIC}; return ok(); }
    ScopedAStatus setColorMode(int64_t, ColorMode m, RenderIntent) override { return m == ColorMode::NATIVE ? ok() : no(EX_UNSUPPORTED); }
    ScopedAStatus getDataspaceSaturationMatrix(common::Dataspace, list<float> *out) override {
        *out = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
        return ok();
    }
    ScopedAStatus getHdrCapabilities(int64_t, HdrCapabilities *) override { return ok(); }
    ScopedAStatus getPerFrameMetadataKeys(int64_t, list<PerFrameMetadataKey> *) override { return no(EX_UNSUPPORTED); }
    ScopedAStatus getOverlaySupport(OverlayProperties *) override { return no(EX_UNSUPPORTED); }
    ScopedAStatus getSupportedContentTypes(int64_t, list<ContentType> *) override { return ok(); }
    ScopedAStatus getMaxVirtualDisplayCount(int32_t *out) override { *out = 0; return ok(); }
    ScopedAStatus getPreferredBootDisplayConfig(int64_t, int32_t *out) override { *out = 0; return ok(); }
    ScopedAStatus setActiveConfig(int64_t, int32_t c) override { return c ? no(EX_BAD_CONFIG) : ok(); }
    ScopedAStatus setActiveConfigWithConstraints(int64_t, int32_t c, const VsyncPeriodChangeConstraints &when, VsyncPeriodChangeTimeline *out) override {
        if (c) return no(EX_BAD_CONFIG);
        *out = {.newVsyncAppliedTimeNanos = when.desiredTimeNanos, .refreshRequired = false, .refreshTimeNanos = 0};
        return ok();
    }

    // what it doesn't have
    ScopedAStatus createVirtualDisplay(int32_t, int32_t, common::PixelFormat, int32_t, VirtualDisplay *) override { return no(EX_UNSUPPORTED); }
    ScopedAStatus destroyVirtualDisplay(int64_t) override { return no(EX_UNSUPPORTED); }
    ScopedAStatus getDisplayedContentSample(int64_t, int64_t, int64_t, DisplayContentSample *) override { return no(EX_UNSUPPORTED); }
    ScopedAStatus getDisplayedContentSamplingAttributes(int64_t, DisplayContentSamplingAttributes *) override { return no(EX_UNSUPPORTED); }
    ScopedAStatus getReadbackBufferAttributes(int64_t, ReadbackBufferAttributes *) override { return no(EX_UNSUPPORTED); }
    ScopedAStatus getReadbackBufferFence(int64_t, ScopedFileDescriptor *) override { return no(EX_UNSUPPORTED); }
    ScopedAStatus getDisplayDecorationSupport(int64_t, std::optional<common::DisplayDecorationSupport> *) override { return no(EX_UNSUPPORTED); }
    ScopedAStatus setBootDisplayConfig(int64_t, int32_t) override { return no(EX_UNSUPPORTED); }
    ScopedAStatus clearBootDisplayConfig(int64_t) override { return no(EX_UNSUPPORTED); }
    ScopedAStatus setAutoLowLatencyMode(int64_t, bool) override { return no(EX_UNSUPPORTED); }
    ScopedAStatus setContentType(int64_t, ContentType t) override { return t == ContentType::NONE ? ok() : no(EX_UNSUPPORTED); }
    ScopedAStatus setDisplayedContentSamplingEnabled(int64_t, bool, FormatColorComponent, int64_t) override { return no(EX_UNSUPPORTED); }
    ScopedAStatus setReadbackBuffer(int64_t, const NativeHandle &, const ScopedFileDescriptor &) override { return no(EX_UNSUPPORTED); }
    ScopedAStatus setIdleTimerEnabled(int64_t, int32_t) override { return no(EX_UNSUPPORTED); }
    ScopedAStatus getHdrConversionCapabilities(list<common::HdrConversionCapability> *) override { return no(EX_UNSUPPORTED); }
    ScopedAStatus setHdrConversionStrategy(const common::HdrConversionStrategy &, common::Hdr *) override { return no(EX_UNSUPPORTED); }
    ScopedAStatus setRefreshRateChangedCallbackDebugEnabled(int64_t, bool) override { return no(EX_UNSUPPORTED); }
    ScopedAStatus notifyExpectedPresent(int64_t, const ClockMonotonicTimestamp &, int32_t) override { return ok(); }
};

struct Composer : BnComposer {
    std::weak_ptr<Client> client;
    ScopedAStatus createClient(std::shared_ptr<IComposerClient> *out) override {
        auto c = ndk::SharedRefBase::make<Client>();
        client = c;
        *out = c;
        return ok();
    }
    ScopedAStatus getCapabilities(list<Capability> *out) override { *out = {Capability::PRESENT_FENCE_IS_NOT_RELIABLE}; return ok(); }
    binder_status_t dump(int fd, const char **, uint32_t) override {
        dprintf(fd, "droidcrate: %dx%d, %d dpi, %d a second, %s\n", screen.width, screen.height, screen.dpi, screen.fps, screen_seen() ? "a window shows it" : "nobody is looking");
        return STATUS_OK;
    }
};

// Android's library has these, the NDK's list of it doesn't
template <typename F> static F *binder(const char *name) {
    static void *lib = dlopen("libbinder_ndk.so", RTLD_NOW);
    return reinterpret_cast<F *>(dlsym(lib, name));
}

int main() {
    signal(SIGPIPE, SIG_IGN);
    screen.again = [] { if (auto c = listener()) c->onRefresh(kDisplay); };
    screen.tick = [](int64_t when) { if (auto c = listener()) c->onVsync(kDisplay, when, Client::period()); };
    screen_start();
    binder<bool(uint32_t)>("ABinderProcess_setThreadPoolMaxThreadCount")(4);
    binder<void()>("ABinderProcess_startThreadPool")();
    auto add = binder<binder_status_t(AIBinder *, const char *)>("AServiceManager_addService");
    auto memory = ndk::SharedRefBase::make<Allocator>();
    auto composer = ndk::SharedRefBase::make<Composer>();
    // Android 13 and older don't know this kind, and versions/N/vintf/ doesn't list it: they get their memory from mapper2.cpp
    const char *name = "android.hardware.graphics.allocator.IAllocator/default";
    if (binder<bool(const char *)>("AServiceManager_isDeclared")(name) && add(memory->asBinder().get(), name) != STATUS_OK) return 1;
    if (add(composer->asBinder().get(), "android.hardware.graphics.composer3.IComposer/default") != STATUS_OK) return 1;
    binder<void()>("ABinderProcess_joinThreadPool")();
}
