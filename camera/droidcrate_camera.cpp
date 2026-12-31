// AIDL camera provider for Android in droidcrate: a back and a front camera. They show the word "droidcrate" and a
// moving line (dc_picture.h), or what the Mac's camera sees if it is switched on (dc_frames.h).
//
// Streams: preview (IMPLEMENTATION_DEFINED, filled as RGBA_8888), RGBA_8888, YUV_420_888
// and JPEG (BLOB), up to three processed streams plus one JPEG at once, which covers
// CameraX Preview + ImageAnalysis + ImageCapture. All of it goes straight into droidcrate's own graphics memory
// (drivers/buffer.h), which says where the colors of a YUV picture are.

#include <android/binder_ibinder.h>

#include <aidl/android/hardware/camera/device/BnCameraDevice.h>
#include <aidl/android/hardware/camera/device/BnCameraDeviceSession.h>
#include <aidl/android/hardware/camera/provider/BnCameraProvider.h>
#include <aidl/android/hardware/graphics/common/BufferUsage.h>
#include <aidl/android/hardware/graphics/common/Dataspace.h>
#include <aidl/android/hardware/graphics/common/PixelFormat.h>

#include <dlfcn.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "dc_camera.h"

using ::aidl::android::hardware::camera::common::CameraResourceCost;
using ::aidl::android::hardware::camera::common::VendorTagSection;
using ::aidl::android::hardware::camera::device::BnCameraDevice;
using ::aidl::android::hardware::camera::device::BnCameraDeviceSession;
using ::aidl::android::hardware::camera::device::BufferCache;
using ::aidl::android::hardware::camera::device::BufferStatus;
using ::aidl::android::hardware::camera::device::CameraMetadata;
using ::aidl::android::hardware::camera::device::CameraOfflineSessionInfo;
using ::aidl::android::hardware::camera::device::CaptureRequest;
using ::aidl::android::hardware::camera::device::CaptureResult;
using ::aidl::android::hardware::camera::device::ErrorCode;
using ::aidl::android::hardware::camera::device::ErrorMsg;
using ::aidl::android::hardware::camera::device::ConfigureStreamsRet;
using ::aidl::android::hardware::camera::device::HalStream;
using ::aidl::android::hardware::camera::device::ICameraDevice;
using ::aidl::android::hardware::camera::device::ICameraDeviceCallback;
using ::aidl::android::hardware::camera::device::ICameraDeviceSession;
using ::aidl::android::hardware::camera::device::ICameraInjectionSession;
using ::aidl::android::hardware::camera::device::ICameraOfflineSession;
using ::aidl::android::hardware::camera::device::NotifyMsg;
using ::aidl::android::hardware::camera::device::RequestTemplate;
using ::aidl::android::hardware::camera::device::ShutterMsg;
using ::aidl::android::hardware::camera::device::Stream;
using ::aidl::android::hardware::camera::device::StreamBuffer;
using ::aidl::android::hardware::camera::device::StreamConfiguration;
using ::aidl::android::hardware::camera::device::StreamType;
using ::aidl::android::hardware::camera::provider::BnCameraProvider;
using ::aidl::android::hardware::camera::provider::CameraIdAndStreamCombination;
using ::aidl::android::hardware::camera::provider::ConcurrentCameraIdCombination;
using ::aidl::android::hardware::camera::provider::ICameraProviderCallback;
using ::aidl::android::hardware::common::fmq::MQDescriptor;
using ::aidl::android::hardware::common::fmq::SynchronizedReadWrite;
using ::aidl::android::hardware::graphics::common::BufferUsage;
using ::aidl::android::hardware::graphics::common::Dataspace;
using ::aidl::android::hardware::graphics::common::PixelFormat;
using ::ndk::ScopedAStatus;

namespace {

using namespace ::droidcrate;

constexpr char kServiceName[] = "android.hardware.camera.provider.ICameraProvider/internal/0";
CameraMetadata blob(const std::vector<uint8_t>& bytes) {
    CameraMetadata metadata;
    metadata.metadata = bytes;
    return metadata;
}

// ---------------------------------------------------------------- buffers

bool supportedCombination(const std::vector<Stream>& streams) {
    int processed = 0, stalling = 0;
    for (const auto& stream : streams) {
        if (stream.streamType != StreamType::OUTPUT || !supportedFormat(static_cast<int>(stream.format))) return false;
        if (!supportedSize(stream.width, stream.height)) return false;
        if (stream.format == PixelFormat::BLOB) {
            ++stalling;
        } else {
            ++processed;
        }
    }
    return processed <= kMaxProcessedStreams && stalling <= kMaxStallingStreams;
}

struct PendingBuffer {
    int32_t streamId = 0;
    int64_t bufferId = 0;
    CachedBuffer* cached = nullptr;
    int fence = -1;
};

struct Pending {
    int32_t frameNumber = 0;
    Settings settings;
    std::vector<PendingBuffer> buffers;
};

class Session : public BnCameraDeviceSession {
   public:
    Session(const std::shared_ptr<ICameraDeviceCallback>& callback, bool front)
        : callback_(callback), front_(front), painter_(front) {
        worker_ = std::thread([this] { loop(); });
    }

    ~Session() override { shutdown(); }

    ScopedAStatus close() override {
        shutdown();
        return ScopedAStatus::ok();
    }

    ScopedAStatus configureStreams(const StreamConfiguration& requested, std::vector<HalStream>* aidlReturn) override {
        return configure(requested, aidlReturn);
    }

    ScopedAStatus configureStreamsV2(const StreamConfiguration& requested, ConfigureStreamsRet* aidlReturn) override {
        return configure(requested, &aidlReturn->halStreams);
    }

    ScopedAStatus constructDefaultRequestSettings(RequestTemplate type, CameraMetadata* aidlReturn) override {
        if (type == RequestTemplate::ZERO_SHUTTER_LAG || type == RequestTemplate::MANUAL) {
            return ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
        }
        *aidlReturn = blob(requestTemplate(static_cast<int>(type)));
        return ScopedAStatus::ok();
    }

    ScopedAStatus flush() override {
        std::unique_lock<std::mutex> lock(mu_);
        flushing_ = true;
        cv_.notify_all();
        idle_.notify_all();
        idle_.wait(lock, [this] { return queue_.empty() && !busy_; });
        flushing_ = false;
        return ScopedAStatus::ok();
    }

    ScopedAStatus getCaptureRequestMetadataQueue(MQDescriptor<int8_t, SynchronizedReadWrite>* aidlReturn) override {
        *aidlReturn = MQDescriptor<int8_t, SynchronizedReadWrite>{};
        aidlReturn->quantum = 1;
        return ScopedAStatus::ok();
    }

    ScopedAStatus getCaptureResultMetadataQueue(MQDescriptor<int8_t, SynchronizedReadWrite>* aidlReturn) override {
        *aidlReturn = MQDescriptor<int8_t, SynchronizedReadWrite>{};
        aidlReturn->quantum = 1;
        return ScopedAStatus::ok();
    }

    ScopedAStatus isReconfigurationRequired(const CameraMetadata&, const CameraMetadata&, bool* aidlReturn) override {
        *aidlReturn = false;
        return ScopedAStatus::ok();
    }

    ScopedAStatus processCaptureRequest(const std::vector<CaptureRequest>& requests,
                                        const std::vector<BufferCache>& cachesToRemove,
                                        int32_t* aidlReturn) override {
        dropCaches(cachesToRemove);
        std::vector<Pending> pending;
        for (const auto& request : requests) {
            settings_.update(request.settings.metadata);
            Pending item;
            item.frameNumber = request.frameNumber;
            item.settings = settings_;
            for (const auto& output : request.outputBuffers) {
                PendingBuffer buffer;
                buffer.streamId = output.streamId;
                buffer.bufferId = output.bufferId;
                buffer.cached = lookup(output);
                if (!output.acquireFence.fds.empty() && output.acquireFence.fds[0].get() >= 0) {
                    buffer.fence = ::dup(output.acquireFence.fds[0].get());
                }
                item.buffers.push_back(buffer);
            }
            pending.push_back(std::move(item));
        }
        {
            // Two on their way are enough. Android 13 and up keep some of a stream's buffers back to show the pictures evenly, and if all
            // others are here, they give up a request, now and then the one with the photo.
            std::unique_lock<std::mutex> lock(mu_);
            idle_.wait(lock, [this] { return queue_.size() + (busy_ ? 1 : 0) < 2 || flushing_ || stopped_.load(); });
            for (auto& item : pending) queue_.push_back(std::move(item));
        }
        cv_.notify_one();
        *aidlReturn = static_cast<int32_t>(requests.size());
        return ScopedAStatus::ok();
    }

    ScopedAStatus signalStreamFlush(const std::vector<int32_t>&, int32_t) override { return ScopedAStatus::ok(); }

    ScopedAStatus switchToOffline(const std::vector<int32_t>&, CameraOfflineSessionInfo*,
                                  std::shared_ptr<ICameraOfflineSession>*) override {
        return ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
    }

    ScopedAStatus repeatingRequestEnd(int32_t, const std::vector<int32_t>&) override { return ScopedAStatus::ok(); }

   private:
    ScopedAStatus configure(const StreamConfiguration& requested, std::vector<HalStream>* out) {
        if (!supportedCombination(requested.streams)) {
            for (const auto& stream : requested.streams) {
                ALOGE("rejected stream %d format %d %dx%d type %d", stream.id, static_cast<int>(stream.format),
                      stream.width, stream.height, static_cast<int>(stream.streamType));
            }
            return ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
        }
        {
            // let queued frames finish before their streams go away
            std::unique_lock<std::mutex> lock(mu_);
            flushing_ = true;
            cv_.notify_all();
            idle_.notify_all();
            idle_.wait(lock, [this] { return queue_.empty() && !busy_; });
            flushing_ = false;
            releaseAllLocked();
            streams_.clear();
        }
        out->clear();
        std::lock_guard<std::mutex> lock(mu_);
        for (const auto& stream : requested.streams) {
            StreamInfo info;
            info.width = stream.width;
            info.height = stream.height;
            info.kind = kindOf(static_cast<int>(stream.format));
            info.bufferSize = stream.bufferSize;
            streams_[stream.id] = info;
            HalStream hal;
            hal.id = stream.id;
            hal.producerUsage = BufferUsage::CPU_WRITE_OFTEN;
            hal.consumerUsage = BufferUsage(0);
            hal.supportOffline = false;
            hal.enableHalBufferManager = false;
            if (info.kind == Kind::Rgba) {
                hal.overrideFormat = PixelFormat::RGBA_8888;
                hal.overrideDataSpace = Dataspace::SRGB;
                hal.maxBuffers = 4;
            } else {
                hal.overrideFormat = stream.format;
                hal.overrideDataSpace = stream.dataSpace;
                hal.maxBuffers = info.kind == Kind::Blob ? 2 : 4;
            }
            out->push_back(std::move(hal));
            ALOGI("camera %d stream %d format %d %dx%d size %lld", front_ ? 1 : 0, stream.id,
                  static_cast<int>(stream.format), stream.width, stream.height,
                  static_cast<long long>(stream.bufferSize));
        }
        return ScopedAStatus::ok();
    }

    // ---- buffer cache

    CachedBuffer* lookup(const StreamBuffer& buffer) {
        std::lock_guard<std::mutex> lock(mu_);
        const auto found = cache_.find(buffer.bufferId);
        if (found != cache_.end()) return &found->second;
        if (streams_.find(buffer.streamId) == streams_.end()) return nullptr;
        const auto& handle = buffer.buffer;
        struct buffer sent {};
        if (handle.fds.size() != 1 || handle.ints.size() != BUFFER_INTS) {
            ALOGE("unexpected buffer handle (fds %zu, ints %zu)", handle.fds.size(), handle.ints.size());
            return nullptr;
        }
        sent.version = sizeof(struct native_handle);
        sent.fds = 1;
        sent.ints = BUFFER_INTS;
        sent.fd = handle.fds[0].get();
        std::memcpy(&sent.magic, handle.ints.data(), sizeof(int) * BUFFER_INTS);
        CachedBuffer cached;
        cached.memory = sent.magic == BUFFER_MAGIC ? buffer_copy(&sent) : nullptr;
        cached.map = cached.memory != nullptr ? static_cast<uint8_t*>(buffer_map(cached.memory)) : nullptr;
        if (cached.map == nullptr) {
            ALOGE("can't use buffer %lld", static_cast<long long>(buffer.bufferId));
            releaseCached(cached);
            return nullptr;
        }
        return &cache_.emplace(buffer.bufferId, cached).first->second;
    }

    void dropCaches(const std::vector<BufferCache>& caches) {
        std::lock_guard<std::mutex> lock(mu_);
        for (const auto& cache : caches) {
            const auto found = cache_.find(cache.bufferId);
            if (found == cache_.end()) continue;
            releaseCached(found->second);
            cache_.erase(found);
        }
    }

    static void releaseCached(CachedBuffer& cached) {
        if (cached.memory != nullptr) buffer_free(cached.memory);
        cached = CachedBuffer{};
    }

    void releaseAllLocked() {
        for (auto& item : cache_) releaseCached(item.second);
        cache_.clear();
    }

    void shutdown() {
        bool expected = false;
        if (!stopped_.compare_exchange_strong(expected, true)) return;
        { std::lock_guard<std::mutex> lock(mu_); }  // nobody is between looking at `stopped_` and falling asleep
        cv_.notify_all();
        idle_.notify_all();
        if (worker_.joinable()) worker_.join();
        std::lock_guard<std::mutex> lock(mu_);
        releaseAllLocked();
    }

    // ---- the frame loop: one request per 33 ms, results in order

    void loop() {
        int64_t next = 0;
        for (;;) {
            Pending item;
            {
                std::unique_lock<std::mutex> lock(mu_);
                cv_.wait(lock, [this] { return stopped_.load() || !queue_.empty(); });
                if (queue_.empty()) return;
                item = std::move(queue_.front());
                queue_.pop_front();
                busy_ = true;
            }
            const bool hurry = stopped_.load() || flushing_;
            const int64_t now = clockNow();
            if (!hurry && next > now) {
                const int64_t wait = next - now;
                timespec ts{static_cast<time_t>(wait / 1000000000LL), static_cast<long>(wait % 1000000000LL)};
                nanosleep(&ts, nullptr);
            }
            const int64_t timestamp = clockNow();
            next = std::max(next + kFrameNs, timestamp);
            deliver(item, timestamp);
            {
                std::lock_guard<std::mutex> lock(mu_);
                busy_ = false;
            }
            idle_.notify_all();
        }
    }

    void deliver(Pending& item, int64_t timestamp) {
        ShutterMsg shutter;
        shutter.frameNumber = item.frameNumber;
        shutter.timestamp = timestamp;
        shutter.readoutTimestamp = timestamp;
        std::vector<NotifyMsg> notes;
        notes.push_back(NotifyMsg::make<NotifyMsg::Tag::shutter>(shutter));

        CaptureResult result;
        result.frameNumber = item.frameNumber;
        result.fmqResultSize = 0;
        result.partialResult = 1;
        result.inputBuffer.streamId = -1;  // no input buffer; streamId 0 makes cameraserver crash
        result.result = blob(resultMetadata(timestamp, item.settings));
        const MacCamera::Look look = painter_.look();
        for (auto& buffer : item.buffers) {
            StreamInfo info;
            {
                std::lock_guard<std::mutex> lock(mu_);
                const auto found = streams_.find(buffer.streamId);
                if (found != streams_.end()) info = found->second;
            }
            StreamBuffer returned;
            returned.streamId = buffer.streamId;
            returned.bufferId = buffer.bufferId;
            returned.status = BufferStatus::ERROR;
            // Android knows the buffer by its number
            if (info.width > 0 && painter_.fill(buffer.cached, buffer.fence, info, item.settings, item.frameNumber, look)) returned.status = BufferStatus::OK;
            if (buffer.fence >= 0) ::close(buffer.fence);
            if (returned.status != BufferStatus::OK) {
                ErrorMsg error;
                error.frameNumber = item.frameNumber;
                error.errorStreamId = buffer.streamId;
                error.errorCode = ErrorCode::ERROR_BUFFER;
                notes.push_back(NotifyMsg::make<NotifyMsg::Tag::error>(error));
            }
            result.outputBuffers.push_back(std::move(returned));
        }
        if (item.frameNumber < 3 || item.frameNumber % 300 == 0) {
            ALOGI("camera %d frame %d: %zu buffers", front_ ? 1 : 0, item.frameNumber, result.outputBuffers.size());
        }
        std::vector<CaptureResult> results;
        results.push_back(std::move(result));
        if (callback_ != nullptr) {
            callback_->notify(notes);
            callback_->processCaptureResult(results);
        }
    }

    std::shared_ptr<ICameraDeviceCallback> callback_;
    const bool front_;
    std::mutex mu_;
    std::condition_variable cv_;
    std::condition_variable idle_;
    std::map<int32_t, StreamInfo> streams_;
    std::map<int64_t, CachedBuffer> cache_;
    std::deque<Pending> queue_;
    Settings settings_;  // only touched on the binder thread that calls processCaptureRequest
    Painter painter_;    // only used on the worker thread
    std::thread worker_;
    std::atomic<bool> stopped_{false};
    bool busy_ = false;
    bool flushing_ = false;
};

class Device : public BnCameraDevice {
   public:
    explicit Device(bool front) : front_(front) {}

    ScopedAStatus getCameraCharacteristics(CameraMetadata* aidlReturn) override {
        *aidlReturn = blob(staticCharacteristics(front_));
        return ScopedAStatus::ok();
    }

    ScopedAStatus getPhysicalCameraCharacteristics(const std::string&, CameraMetadata*) override {
        return ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
    }

    ScopedAStatus getResourceCost(CameraResourceCost* aidlReturn) override {
        aidlReturn->resourceCost = 50;
        return ScopedAStatus::ok();
    }

    ScopedAStatus isStreamCombinationSupported(const StreamConfiguration& streams, bool* aidlReturn) override {
        *aidlReturn = supportedCombination(streams.streams);
        return ScopedAStatus::ok();
    }

    ScopedAStatus open(const std::shared_ptr<ICameraDeviceCallback>& callback,
                       std::shared_ptr<ICameraDeviceSession>* aidlReturn) override {
        *aidlReturn = ndk::SharedRefBase::make<Session>(callback, front_);
        ALOGI("camera %d opened", front_ ? 1 : 0);
        return ScopedAStatus::ok();
    }

    ScopedAStatus openInjectionSession(const std::shared_ptr<ICameraDeviceCallback>&,
                                       std::shared_ptr<ICameraInjectionSession>*) override {
        return ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
    }

    ScopedAStatus setTorchMode(bool) override { return ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION); }

    ScopedAStatus turnOnTorchWithStrengthLevel(int32_t) override {
        return ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
    }

    ScopedAStatus getTorchStrengthLevel(int32_t*) override {
        return ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
    }

    ScopedAStatus constructDefaultRequestSettings(RequestTemplate type, CameraMetadata* aidlReturn) override {
        if (type == RequestTemplate::ZERO_SHUTTER_LAG || type == RequestTemplate::MANUAL) {
            return ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
        }
        *aidlReturn = blob(requestTemplate(static_cast<int>(type)));
        return ScopedAStatus::ok();
    }

    ScopedAStatus isStreamCombinationWithSettingsSupported(const StreamConfiguration& streams,
                                                           bool* aidlReturn) override {
        return isStreamCombinationSupported(streams, aidlReturn);
    }

    ScopedAStatus getSessionCharacteristics(const StreamConfiguration&, CameraMetadata* aidlReturn) override {
        return getCameraCharacteristics(aidlReturn);
    }

   private:
    const bool front_;
};

constexpr const char* kDeviceNames[] = {"device@1.1/internal/0", "device@1.1/internal/1"};

class Provider : public BnCameraProvider {
   public:
    ScopedAStatus setCallback(const std::shared_ptr<ICameraProviderCallback>&) override { return ScopedAStatus::ok(); }

    ScopedAStatus getVendorTags(std::vector<VendorTagSection>* aidlReturn) override {
        aidlReturn->clear();
        return ScopedAStatus::ok();
    }

    ScopedAStatus getCameraIdList(std::vector<std::string>* aidlReturn) override {
        aidlReturn->assign(std::begin(kDeviceNames), std::end(kDeviceNames));
        return ScopedAStatus::ok();
    }

    ScopedAStatus getCameraDeviceInterface(const std::string& name, std::shared_ptr<ICameraDevice>* aidlReturn) override {
        for (size_t i = 0; i < 2; ++i) {
            if (name == kDeviceNames[i]) {
                *aidlReturn = ndk::SharedRefBase::make<Device>(i == 1);
                return ScopedAStatus::ok();
            }
        }
        return ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
    }

    ScopedAStatus notifyDeviceStateChange(int64_t) override { return ScopedAStatus::ok(); }

    ScopedAStatus getConcurrentCameraIds(std::vector<ConcurrentCameraIdCombination>* aidlReturn) override {
        aidlReturn->clear();
        return ScopedAStatus::ok();
    }

    ScopedAStatus isConcurrentStreamCombinationSupported(const std::vector<CameraIdAndStreamCombination>&,
                                                         bool* aidlReturn) override {
        *aidlReturn = false;
        return ScopedAStatus::ok();
    }
};

using AddServiceFn = int (*)(AIBinder*, const char*);
using SetThreadsFn = bool (*)(uint32_t);
using VoidFn = void (*)();

void* binderSymbol(const char* name) {
    void* lib = dlopen("libbinder_ndk.so", RTLD_NOW);
    if (lib == nullptr) {
        ALOGE("dlopen libbinder_ndk: %s", dlerror());
        return nullptr;
    }
    void* symbol = dlsym(lib, name);
    if (symbol == nullptr) ALOGE("%s missing: %s", name, dlerror());
    return symbol;
}

}  // namespace

// The NDK r30 stub library omits these, but the device libbinder_ndk.so has them.
extern "C" {
binder_status_t AServiceManager_addService(AIBinder* binder, const char* instance) {
    static auto fn = reinterpret_cast<AddServiceFn>(binderSymbol("AServiceManager_addService"));
    return fn == nullptr ? STATUS_UNKNOWN_ERROR : fn(binder, instance);
}
bool ABinderProcess_setThreadPoolMaxThreadCount(uint32_t count) {
    static auto fn = reinterpret_cast<SetThreadsFn>(binderSymbol("ABinderProcess_setThreadPoolMaxThreadCount"));
    return fn != nullptr && fn(count);
}
void ABinderProcess_startThreadPool() {
    static auto fn = reinterpret_cast<VoidFn>(binderSymbol("ABinderProcess_startThreadPool"));
    if (fn != nullptr) fn();
}
void ABinderProcess_joinThreadPool() {
    static auto fn = reinterpret_cast<VoidFn>(binderSymbol("ABinderProcess_joinThreadPool"));
    if (fn != nullptr) fn();
}
}

int main() {
    ABinderProcess_setThreadPoolMaxThreadCount(4);
    ABinderProcess_startThreadPool();
    auto provider = ndk::SharedRefBase::make<Provider>();
    const binder_status_t status = AServiceManager_addService(provider->asBinder().get(), kServiceName);
    ALOGI("registered %s (%d)", kServiceName, status);
    if (status != STATUS_OK) return 1;
    ABinderProcess_joinThreadPool();
    return 0;
}
