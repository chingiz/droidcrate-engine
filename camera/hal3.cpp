// The cameras for Android 7 to 12L, as a driver of the older kind ("camera HAL 3"). Android 7's camera service loads it itself,
// on newer versions a camera provider of Google's does. What they show and say about themselves is in dc_camera.h.
#include "dc_camera.h"

#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>

namespace {

using namespace droidcrate;

constexpr uint32_t kWritesOften = 0x30;  // usage: the processor writes these buffers

class Camera : public camera_device {
   public:
    explicit Camera(const module* driver, bool front);
    ~Camera() {
        {
            std::lock_guard<std::mutex> lock(mu_);
            stopped_ = true;
        }
        cv_.notify_all();
        worker_.join();
    }

    int initialize(const camera_callbacks* callbacks) {
        callbacks_ = callbacks;
        return 0;
    }

    int configure(camera_streams* requested) {
        int processed = 0, stalling = 0;
        for (uint32_t i = 0; i < requested->count; ++i) {
            const camera_stream& s = *requested->all[i];
            const bool fine = s.type == 0 && supportedFormat(s.format) && supportedSize(static_cast<int>(s.width), static_cast<int>(s.height));
            ++(s.format == BLOB ? stalling : processed);
            if (!fine) {
                ALOGE("rejected stream format %d %ux%u type %d", s.format, s.width, s.height, s.type);
                return -EINVAL;
            }
        }
        if (requested->count == 0 || requested->mode != 0 || processed > kMaxProcessedStreams || stalling > kMaxStallingStreams) return -EINVAL;
        flush();  // let queued frames finish before their streams go away
        for (uint32_t i = 0; i < requested->count; ++i) {
            camera_stream& s = *requested->all[i];
            ALOGI("camera %d stream format %d %ux%u", front_ ? 1 : 0, s.format, s.width, s.height);
            if (s.format == ANY) s.format = RGBA;
            s.usage = kWritesOften;
            s.max_buffers = s.format == BLOB ? 2 : 4;
        }
        return 0;
    }

    const void* defaults(int kind) {
        if (kind < 1 || kind > 5) return nullptr;  // no manual control. 5 is zero shutter lag, which Android 7's camera app wants
        std::lock_guard<std::mutex> lock(mu_);
        auto& known = defaults_[kind];
        if (known.empty()) known = requestTemplate(kind);
        return known.data();
    }

    int request(const camera_request* request) {
        if (request->input != nullptr || request->count == 0) return -EINVAL;
        std::vector<uint8_t> settings;
        if (request->settings != nullptr) {
            uint32_t size;
            std::memcpy(&size, request->settings, sizeof(size));
            const auto* bytes = static_cast<const uint8_t*>(request->settings);
            settings.assign(bytes, bytes + size);
        }
        settings_.update(settings);
        {
            std::lock_guard<std::mutex> lock(mu_);
            queue_.push_back({request->frame, settings_, {request->buffers, request->buffers + request->count}});
        }
        cv_.notify_all();
        return 0;
    }

    int flush() {
        std::unique_lock<std::mutex> lock(mu_);
        ++hurry_;
        cv_.notify_all();
        idle_.wait(lock, [this] { return queue_.empty() && !busy_; });
        --hurry_;
        return 0;
    }

   private:
    struct Pending {
        uint32_t frame = 0;
        Settings settings;
        std::vector<camera_buffer> buffers;
    };

    // One request in 33 ms, results in order
    void loop() {
        int64_t next = 0;
        std::unique_lock<std::mutex> lock(mu_);
        for (;;) {
            cv_.wait(lock, [this] { return stopped_ || !queue_.empty(); });
            if (queue_.empty()) return;
            const int64_t early = next - clockNow();
            if (early > 0) cv_.wait_for(lock, std::chrono::nanoseconds(early), [this] { return stopped_ || hurry_ > 0; });
            Pending item = std::move(queue_.front());
            queue_.pop_front();
            busy_ = true;
            lock.unlock();
            const int64_t now = clockNow();
            next = std::max(next + kFrameNs, now);
            deliver(item, now);
            lock.lock();
            busy_ = false;
            idle_.notify_all();
        }
    }

    void deliver(Pending& item, int64_t time) {
        camera_message shutter{};
        shutter.type = 2;
        shutter.shutter = {item.frame, static_cast<uint64_t>(time)};
        callbacks_->notify(callbacks_, &shutter);
        const MacCamera::Look look = painter_.look();
        for (camera_buffer& buffer : item.buffers) {
            CachedBuffer memory;
            memory.memory = buffer_of(*buffer.buffer);
            if (memory.memory != nullptr) memory.map = static_cast<uint8_t*>(buffer_map(memory.memory));
            StreamInfo info;
            info.width = static_cast<int>(buffer.stream->width);
            info.height = static_cast<int>(buffer.stream->height);
            info.kind = kindOf(buffer.stream->format);
            const bool filled = memory.map != nullptr
                    && painter_.fill(&memory, buffer.acquire, info, item.settings, static_cast<int32_t>(item.frame), look);
            if (buffer.acquire >= 0) ::close(buffer.acquire);
            buffer.acquire = buffer.release = -1;
            buffer.status = filled ? 0 : 1;
            if (filled) continue;
            ALOGE("frame %u: no picture for a stream of format %d", item.frame, buffer.stream->format);
            camera_message error{};
            error.type = 1;
            error.error = {item.frame, buffer.stream, 4};
            callbacks_->notify(callbacks_, &error);
        }
        const std::vector<uint8_t> metadata = resultMetadata(time, item.settings);
        camera_result result{};
        result.frame = item.frame;
        result.result = metadata.data();
        result.count = static_cast<uint32_t>(item.buffers.size());
        result.buffers = item.buffers.data();
        result.part = 1;
        callbacks_->result(callbacks_, &result);
    }

    const bool front_;
    const camera_callbacks* callbacks_ = nullptr;
    std::mutex mu_;
    std::condition_variable cv_, idle_;
    std::deque<Pending> queue_;
    std::map<int, std::vector<uint8_t>> defaults_;
    Settings settings_;  // only on the thread that calls request
    Painter painter_;    // only on the worker thread
    bool stopped_ = false, busy_ = false;
    int hurry_ = 0;
    std::thread worker_;
};

Camera* of(const camera_device* device) { return static_cast<Camera*>(const_cast<camera_device*>(device)); }

const camera_functions kFunctions = {
        .initialize = [](const camera_device* d, const camera_callbacks* c) { return of(d)->initialize(c); },
        .configure = [](const camera_device* d, camera_streams* s) { return of(d)->configure(s); },
        .unused = nullptr,
        .defaults = [](const camera_device* d, int kind) { return of(d)->defaults(kind); },
        .request = [](const camera_device* d, camera_request* r) { return of(d)->request(r); },
        .unused2 = nullptr,
        .dump = [](const camera_device*, int) {},
        .flush = [](const camera_device* d) { return of(d)->flush(); },
        .reserved = {},
};

Camera::Camera(const module* driver, bool front) : camera_device{}, front_(front), painter_(front) {
    common.tag = DEVICE_TAG;
    common.version = 0x303;  // 3.3, which Android 7 knows, too
    common.module = driver;
    common.close = [](device* d) {
        delete of(reinterpret_cast<camera_device*>(d));
        return 0;
    };
    functions = &kFunctions;
    worker_ = std::thread([this] { loop(); });
}

int openCamera(const module* driver, const char* id, device** out) {
    if (std::strcmp(id, "0") != 0 && std::strcmp(id, "1") != 0) return -EINVAL;
    *out = &(new Camera(driver, id[0] == '1'))->common;
    ALOGI("camera %s opened", id);
    return 0;
}

int describe(int id, camera_info* info) {
    static const std::vector<uint8_t> all[2] = {staticCharacteristics(false), staticCharacteristics(true)};
    if (id < 0 || id > 1) return -EINVAL;
    *info = {.facing = id, .orientation = id == 1 ? 270 : 90, .device_version = 0x303, .description = all[id].data(), .cost = 50, .conflicts = nullptr, .conflict_count = 0};
    return 0;
}

const module_methods kMethods = {openCamera};

}  // namespace

extern "C" MODULE camera_module MODULE_NAME = {
        .common = {.tag = MODULE_TAG, .version = 0x204, .hal_version = 0, .id = "camera", .name = "droidcrate cameras", .author = "droidcrate", .methods = &kMethods, .dso = nullptr, .reserved = {}},
        .count = [] { return 2; },
        .info = describe,
        .callbacks = [](const void*) { return 0; },
        .vendor_tags = nullptr,
        .open_legacy = nullptr,
        .torch = [](const char*, bool) { return -ENOSYS; },
        .init = nullptr,
        .reserved = {},
};
