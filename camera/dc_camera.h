// What both camera drivers share (droidcrate_camera.cpp for Android 13 and newer, hal3.cpp for older versions): how the
// cameras describe themselves, the Mac's camera, and how a picture gets into Android's memory.
#pragma once
#include <android/log.h>

#include <fcntl.h>
#include <poll.h>
#include <sys/mman.h>
#include <sys/system_properties.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <utility>
#include <vector>

#include "dc_frames.h"
#include "dc_jpeg.h"
#include "dc_picture.h"
#include "../drivers/buffer.h"

#define LOG_TAG "DroidcrateCam"
#define ALOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define ALOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

namespace droidcrate {

constexpr int kSensorW = 1920;  // 4:3 landscape sensor, like a phone's
constexpr int kSensorH = 1440;
constexpr int64_t kFrameNs = 33333333;      // 30 fps
constexpr int64_t kJpegStallNs = 100000000;  // JPEG stall reported to the framework
constexpr int32_t kJpegMaxSize = 4 * 1024 * 1024;
constexpr int kMaxProcessedStreams = 3;
constexpr int kMaxStallingStreams = 1;

constexpr uint32_t TAG_COLOR_CORRECTION_MODE = 0;
constexpr uint32_t TAG_COLOR_CORRECTION_ABERRATION_MODE = 3;
constexpr uint32_t TAG_COLOR_CORRECTION_AVAILABLE_ABERRATION_MODES = 4;
constexpr uint32_t TAG_CONTROL_AE_ANTIBANDING_MODE = 65536;
constexpr uint32_t TAG_CONTROL_AE_EXPOSURE_COMPENSATION = 65537;
constexpr uint32_t TAG_CONTROL_AE_LOCK = 65538;
constexpr uint32_t TAG_CONTROL_AE_MODE = 65539;
constexpr uint32_t TAG_CONTROL_AE_TARGET_FPS_RANGE = 65541;
constexpr uint32_t TAG_CONTROL_AE_PRECAPTURE_TRIGGER = 65542;
constexpr uint32_t TAG_CONTROL_AF_MODE = 65543;
constexpr uint32_t TAG_CONTROL_AF_TRIGGER = 65545;
constexpr uint32_t TAG_CONTROL_AWB_LOCK = 65546;
constexpr uint32_t TAG_CONTROL_AWB_MODE = 65547;
constexpr uint32_t TAG_CONTROL_CAPTURE_INTENT = 65549;
constexpr uint32_t TAG_CONTROL_EFFECT_MODE = 65550;
constexpr uint32_t TAG_CONTROL_MODE = 65551;
constexpr uint32_t TAG_CONTROL_SCENE_MODE = 65552;
constexpr uint32_t TAG_CONTROL_VIDEO_STABILIZATION_MODE = 65553;
constexpr uint32_t TAG_CONTROL_AE_AVAILABLE_ANTIBANDING_MODES = 65554;
constexpr uint32_t TAG_CONTROL_AE_AVAILABLE_MODES = 65555;
constexpr uint32_t TAG_CONTROL_AE_AVAILABLE_TARGET_FPS_RANGES = 65556;
constexpr uint32_t TAG_CONTROL_AE_COMPENSATION_RANGE = 65557;
constexpr uint32_t TAG_CONTROL_AE_COMPENSATION_STEP = 65558;
constexpr uint32_t TAG_CONTROL_AF_AVAILABLE_MODES = 65559;
constexpr uint32_t TAG_CONTROL_AVAILABLE_EFFECTS = 65560;
constexpr uint32_t TAG_CONTROL_AVAILABLE_SCENE_MODES = 65561;
constexpr uint32_t TAG_CONTROL_AVAILABLE_VIDEO_STABILIZATION_MODES = 65562;
constexpr uint32_t TAG_CONTROL_AWB_AVAILABLE_MODES = 65563;
constexpr uint32_t TAG_CONTROL_MAX_REGIONS = 65564;
constexpr uint32_t TAG_CONTROL_AE_STATE = 65567;
constexpr uint32_t TAG_CONTROL_AF_STATE = 65568;
constexpr uint32_t TAG_CONTROL_AWB_STATE = 65570;
constexpr uint32_t TAG_CONTROL_AE_LOCK_AVAILABLE = 65572;
constexpr uint32_t TAG_CONTROL_AWB_LOCK_AVAILABLE = 65573;
constexpr uint32_t TAG_CONTROL_AVAILABLE_MODES = 65574;
constexpr uint32_t TAG_EDGE_MODE = 196608;
constexpr uint32_t TAG_EDGE_AVAILABLE_EDGE_MODES = 196610;
constexpr uint32_t TAG_FLASH_MODE = 262146;
constexpr uint32_t TAG_FLASH_STATE = 262149;
constexpr uint32_t TAG_FLASH_INFO_AVAILABLE = 327680;
constexpr uint32_t TAG_HOT_PIXEL_MODE = 393216;
constexpr uint32_t TAG_HOT_PIXEL_AVAILABLE_HOT_PIXEL_MODES = 393217;
constexpr uint32_t TAG_JPEG_ORIENTATION = 458755;
constexpr uint32_t TAG_JPEG_QUALITY = 458756;
constexpr uint32_t TAG_JPEG_THUMBNAIL_QUALITY = 458757;
constexpr uint32_t TAG_JPEG_THUMBNAIL_SIZE = 458758;
constexpr uint32_t TAG_JPEG_AVAILABLE_THUMBNAIL_SIZES = 458759;
constexpr uint32_t TAG_JPEG_MAX_SIZE = 458760;
constexpr uint32_t TAG_LENS_FOCUS_DISTANCE = 524291;
constexpr uint32_t TAG_LENS_OPTICAL_STABILIZATION_MODE = 524292;
constexpr uint32_t TAG_LENS_FACING = 524293;
constexpr uint32_t TAG_LENS_STATE = 524297;
constexpr uint32_t TAG_LENS_INFO_AVAILABLE_APERTURES = 589824;
constexpr uint32_t TAG_LENS_INFO_AVAILABLE_FILTER_DENSITIES = 589825;
constexpr uint32_t TAG_LENS_INFO_AVAILABLE_FOCAL_LENGTHS = 589826;
constexpr uint32_t TAG_LENS_INFO_AVAILABLE_OPTICAL_STABILIZATION = 589827;
constexpr uint32_t TAG_LENS_INFO_HYPERFOCAL_DISTANCE = 589828;
constexpr uint32_t TAG_LENS_INFO_MINIMUM_FOCUS_DISTANCE = 589829;
constexpr uint32_t TAG_LENS_INFO_FOCUS_DISTANCE_CALIBRATION = 589831;
constexpr uint32_t TAG_NOISE_REDUCTION_MODE = 655360;
constexpr uint32_t TAG_NOISE_REDUCTION_AVAILABLE_NOISE_REDUCTION_MODES = 655362;
constexpr uint32_t TAG_REQUEST_MAX_NUM_OUTPUT_STREAMS = 786438;
constexpr uint32_t TAG_REQUEST_MAX_NUM_INPUT_STREAMS = 786440;
constexpr uint32_t TAG_REQUEST_PIPELINE_DEPTH = 786441;
constexpr uint32_t TAG_REQUEST_PIPELINE_MAX_DEPTH = 786442;
constexpr uint32_t TAG_REQUEST_PARTIAL_RESULT_COUNT = 786443;
constexpr uint32_t TAG_REQUEST_AVAILABLE_CAPABILITIES = 786444;
constexpr uint32_t TAG_REQUEST_AVAILABLE_REQUEST_KEYS = 786445;
constexpr uint32_t TAG_REQUEST_AVAILABLE_RESULT_KEYS = 786446;
constexpr uint32_t TAG_REQUEST_AVAILABLE_CHARACTERISTICS_KEYS = 786447;
constexpr uint32_t TAG_SCALER_CROP_REGION = 851968;
constexpr uint32_t TAG_SCALER_AVAILABLE_MAX_DIGITAL_ZOOM = 851972;
constexpr uint32_t TAG_SCALER_AVAILABLE_STREAM_CONFIGURATIONS = 851978;
constexpr uint32_t TAG_SCALER_AVAILABLE_MIN_FRAME_DURATIONS = 851979;
constexpr uint32_t TAG_SCALER_AVAILABLE_STALL_DURATIONS = 851980;
constexpr uint32_t TAG_SCALER_CROPPING_TYPE = 851981;
constexpr uint32_t TAG_SENSOR_EXPOSURE_TIME = 917504;
constexpr uint32_t TAG_SENSOR_FRAME_DURATION = 917505;
constexpr uint32_t TAG_SENSOR_SENSITIVITY = 917506;
constexpr uint32_t TAG_SENSOR_ORIENTATION = 917518;
constexpr uint32_t TAG_SENSOR_TIMESTAMP = 917520;
constexpr uint32_t TAG_SENSOR_TEST_PATTERN_MODE = 917528;
constexpr uint32_t TAG_SENSOR_AVAILABLE_TEST_PATTERN_MODES = 917529;
constexpr uint32_t TAG_SENSOR_ROLLING_SHUTTER_SKEW = 917530;
constexpr uint32_t TAG_SENSOR_INFO_ACTIVE_ARRAY_SIZE = 983040;
constexpr uint32_t TAG_SENSOR_INFO_SENSITIVITY_RANGE = 983041;
constexpr uint32_t TAG_SENSOR_INFO_COLOR_FILTER_ARRANGEMENT = 983042;
constexpr uint32_t TAG_SENSOR_INFO_EXPOSURE_TIME_RANGE = 983043;
constexpr uint32_t TAG_SENSOR_INFO_MAX_FRAME_DURATION = 983044;
constexpr uint32_t TAG_SENSOR_INFO_PHYSICAL_SIZE = 983045;
constexpr uint32_t TAG_SENSOR_INFO_PIXEL_ARRAY_SIZE = 983046;
constexpr uint32_t TAG_SENSOR_INFO_WHITE_LEVEL = 983047;
constexpr uint32_t TAG_SENSOR_INFO_TIMESTAMP_SOURCE = 983048;
constexpr uint32_t TAG_SENSOR_INFO_PRE_CORRECTION_ACTIVE_ARRAY_SIZE = 983050;
constexpr uint32_t TAG_STATISTICS_FACE_DETECT_MODE = 1114112;
constexpr uint32_t TAG_STATISTICS_HOT_PIXEL_MAP_MODE = 1114115;
constexpr uint32_t TAG_STATISTICS_LENS_SHADING_MAP_MODE = 1114128;
constexpr uint32_t TAG_STATISTICS_INFO_AVAILABLE_FACE_DETECT_MODES = 1179648;
constexpr uint32_t TAG_STATISTICS_INFO_MAX_FACE_COUNT = 1179650;
constexpr uint32_t TAG_TONEMAP_MODE = 1245187;
constexpr uint32_t TAG_TONEMAP_AVAILABLE_TONE_MAP_MODES = 1245189;
constexpr uint32_t TAG_INFO_SUPPORTED_HARDWARE_LEVEL = 1376256;
constexpr uint32_t TAG_BLACK_LEVEL_LOCK = 1441792;
constexpr uint32_t TAG_SYNC_MAX_LATENCY = 1507329;
constexpr uint32_t TAG_DISTORTION_CORRECTION_MODE = 1769472;
constexpr uint32_t TAG_DISTORTION_CORRECTION_AVAILABLE_MODES = 1769473;

// ---------------------------------------------------------------- camera_metadata_t

enum MetaType : uint8_t { T_BYTE = 0, T_INT32 = 1, T_FLOAT = 2, T_INT64 = 3, T_RATIONAL = 5 };

struct MetaEntry {
    uint32_t tag;
    uint32_t count;
    uint32_t data;
    uint8_t type;
    uint8_t reserved[3];
};
static_assert(sizeof(MetaEntry) == 16, "camera metadata entry is 16 bytes");

inline size_t elementSize(uint8_t type) {
    switch (type) {
        case T_INT32:
        case T_FLOAT:
            return 4;
        case T_INT64:
        case T_RATIONAL:
        case 4:  // double
            return 8;
        default:
            return 1;
    }
}

// Android 9 has added the last group of ours. Older versions find a type for each entry, and don't have one for these.
inline bool known(uint32_t tag) {
    static const int api = [] {
        char text[PROP_VALUE_MAX] = "";
        __system_property_get("ro.build.version.sdk", text);
        return std::atoi(text);
    }();
    return tag < TAG_DISTORTION_CORRECTION_MODE || api >= 28;
}

class Meta {
   public:
    void add(uint32_t tag, MetaType type, const void* bytes, size_t count) {
        if (!known(tag)) return;
        const size_t payload = elementSize(type) * count;
        MetaEntry entry{};
        entry.tag = tag;
        entry.count = static_cast<uint32_t>(count);
        entry.type = static_cast<uint8_t>(type);
        if (payload <= 4) {
            std::memcpy(&entry.data, bytes, payload);
        } else {
            const size_t aligned = (payload + 7u) & ~size_t{7};
            entry.data = static_cast<uint32_t>(data_.size());
            data_.resize(data_.size() + aligned, 0);
            std::memcpy(data_.data() + entry.data, bytes, payload);
        }
        entries_.push_back(entry);
    }

    template <typename T>
    void add(uint32_t tag, MetaType type, const T& value) {
        add(tag, type, &value, 1);
    }

    void addi32s(uint32_t tag, const std::vector<int32_t>& values) {
        add(tag, T_INT32, values.data(), values.size());
    }

    std::vector<uint8_t> finish() {
        std::sort(entries_.begin(), entries_.end(),
                  [](const MetaEntry& a, const MetaEntry& b) { return a.tag < b.tag; });
        const uint32_t count = static_cast<uint32_t>(entries_.size());
        const uint32_t dataCount = static_cast<uint32_t>(data_.size());
        const uint32_t entriesStart = 48;
        const uint32_t dataStart = (entriesStart + count * 16u + 7u) & ~7u;
        const uint32_t size = (dataStart + dataCount + 7u) & ~7u;
        std::vector<uint8_t> out(size, 0);
        auto put = [&](uint32_t offset, uint32_t value) { std::memcpy(out.data() + offset, &value, 4); };
        put(0, size);
        put(4, 1);
        put(8, 1);
        put(12, count);
        put(16, count);
        put(20, entriesStart);
        put(24, dataCount);
        put(28, dataCount);
        put(32, dataStart);
        const uint64_t vendor = ~uint64_t{0};
        std::memcpy(out.data() + 40, &vendor, 8);
        std::memcpy(out.data() + entriesStart, entries_.data(), count * sizeof(MetaEntry));
        if (!data_.empty()) std::memcpy(out.data() + dataStart, data_.data(), data_.size());
        return out;
    }

    std::vector<int32_t> tags() const {
        std::vector<int32_t> out;
        out.reserve(entries_.size());
        for (const auto& entry : entries_) out.push_back(static_cast<int32_t>(entry.tag));
        return out;
    }

   private:
    std::vector<MetaEntry> entries_;
    std::vector<uint8_t> data_;
};

// Reads entries out of a serialized camera_metadata_t (the request settings).
class MetaReader {
   public:
    explicit MetaReader(const std::vector<uint8_t>& bytes) : bytes_(bytes) {}

    template <typename T>
    bool get(uint32_t tag, T* out, size_t n = 1) const {
        uint32_t size, count, entriesStart, dataStart;
        if (bytes_.size() < 48) return false;
        std::memcpy(&size, bytes_.data(), 4);
        std::memcpy(&count, bytes_.data() + 12, 4);
        std::memcpy(&entriesStart, bytes_.data() + 20, 4);
        std::memcpy(&dataStart, bytes_.data() + 32, 4);
        if (size > bytes_.size() || entriesStart + uint64_t{count} * 16 > size) return false;
        for (uint32_t i = 0; i < count; ++i) {
            MetaEntry entry;
            std::memcpy(&entry, bytes_.data() + entriesStart + i * 16u, sizeof(entry));
            if (entry.tag != tag || entry.count < n) continue;
            const size_t element = elementSize(entry.type);
            if (element != sizeof(T)) return false;
            const size_t payload = element * entry.count;
            if (payload <= 4) {
                std::memcpy(out, &entry.data, sizeof(T) * n);
            } else {
                const uint64_t at = uint64_t{dataStart} + entry.data;
                if (at + sizeof(T) * n > size) return false;
                std::memcpy(out, bytes_.data() + at, sizeof(T) * n);
            }
            return true;
        }
        return false;
    }

   private:
    const std::vector<uint8_t>& bytes_;
};

struct Rational {
    int32_t numerator;
    int32_t denominator;
};

// What the HAL keeps from request settings (they are sticky: an empty settings buffer
// means "same as the previous request").
struct Settings {
    uint8_t captureIntent = 1;
    int32_t jpegOrientation = 0;
    uint8_t jpegQuality = 95;
    uint8_t thumbnailQuality = 90;
    int32_t thumbnail[2] = {0, 0};  // its size; 0: none
    uint8_t aeMode = 1;
    uint8_t afMode = 0;
    uint8_t aePrecaptureTrigger = 0;
    uint8_t afTrigger = 0;
    int32_t fps[2] = {15, 30};

    void update(const std::vector<uint8_t>& bytes) {
        if (bytes.empty()) {
            aePrecaptureTrigger = 0;  // triggers are one-shot
            afTrigger = 0;
            return;
        }
        MetaReader reader(bytes);
        reader.get(TAG_CONTROL_CAPTURE_INTENT, &captureIntent);
        reader.get(TAG_JPEG_ORIENTATION, &jpegOrientation);
        reader.get(TAG_JPEG_QUALITY, &jpegQuality);
        reader.get(TAG_JPEG_THUMBNAIL_QUALITY, &thumbnailQuality);
        reader.get(TAG_JPEG_THUMBNAIL_SIZE, thumbnail, 2);
        reader.get(TAG_CONTROL_AE_MODE, &aeMode);
        reader.get(TAG_CONTROL_AF_MODE, &afMode);
        aePrecaptureTrigger = 0;
        afTrigger = 0;
        reader.get(TAG_CONTROL_AE_PRECAPTURE_TRIGGER, &aePrecaptureTrigger);
        reader.get(TAG_CONTROL_AF_TRIGGER, &afTrigger);
        if (jpegQuality < 1 || jpegQuality > 100) jpegQuality = 95;
    }
};

inline void addControls(Meta& meta, uint8_t intent, const int32_t fps[2]) {
    const uint8_t b0 = 0, b1 = 1, b3 = 3;
    meta.add(TAG_CONTROL_MODE, T_BYTE, b1);
    meta.add(TAG_CONTROL_AE_MODE, T_BYTE, b1);
    meta.add(TAG_CONTROL_AE_ANTIBANDING_MODE, T_BYTE, b3);
    meta.add(TAG_CONTROL_AE_EXPOSURE_COMPENSATION, T_INT32, int32_t{0});
    meta.add(TAG_CONTROL_AE_LOCK, T_BYTE, b0);
    meta.add(TAG_CONTROL_AE_TARGET_FPS_RANGE, T_INT32, fps, 2);
    meta.add(TAG_CONTROL_AE_PRECAPTURE_TRIGGER, T_BYTE, b0);
    meta.add(TAG_CONTROL_AF_MODE, T_BYTE, b0);
    meta.add(TAG_CONTROL_AF_TRIGGER, T_BYTE, b0);
    meta.add(TAG_CONTROL_AWB_MODE, T_BYTE, b1);
    meta.add(TAG_CONTROL_AWB_LOCK, T_BYTE, b0);
    meta.add(TAG_CONTROL_CAPTURE_INTENT, T_BYTE, intent);
    meta.add(TAG_CONTROL_EFFECT_MODE, T_BYTE, b0);
    meta.add(TAG_CONTROL_SCENE_MODE, T_BYTE, b0);
    meta.add(TAG_CONTROL_VIDEO_STABILIZATION_MODE, T_BYTE, b0);
    meta.add(TAG_FLASH_MODE, T_BYTE, b0);
    meta.add(TAG_LENS_OPTICAL_STABILIZATION_MODE, T_BYTE, b0);
    meta.add(TAG_LENS_FOCUS_DISTANCE, T_FLOAT, 0.f);
    const int32_t crop[] = {0, 0, kSensorW, kSensorH};
    meta.add(TAG_SCALER_CROP_REGION, T_INT32, crop, 4);
    meta.add(TAG_STATISTICS_FACE_DETECT_MODE, T_BYTE, b0);
    meta.add(TAG_NOISE_REDUCTION_MODE, T_BYTE, b0);
    meta.add(TAG_EDGE_MODE, T_BYTE, b0);
    meta.add(TAG_COLOR_CORRECTION_MODE, T_BYTE, b1);
    meta.add(TAG_COLOR_CORRECTION_ABERRATION_MODE, T_BYTE, b0);
    meta.add(TAG_HOT_PIXEL_MODE, T_BYTE, b0);
    meta.add(TAG_TONEMAP_MODE, T_BYTE, b1);
    meta.add(TAG_BLACK_LEVEL_LOCK, T_BYTE, b0);
    meta.add(TAG_SENSOR_TEST_PATTERN_MODE, T_INT32, int32_t{0});
    meta.add(TAG_DISTORTION_CORRECTION_MODE, T_BYTE, b0);
    meta.add(TAG_JPEG_QUALITY, T_BYTE, uint8_t{95});
    meta.add(TAG_JPEG_THUMBNAIL_QUALITY, T_BYTE, uint8_t{90});
    const int32_t thumb[] = {0, 0};
    meta.add(TAG_JPEG_THUMBNAIL_SIZE, T_INT32, thumb, 2);
    meta.add(TAG_JPEG_ORIENTATION, T_INT32, int32_t{0});
}

inline std::vector<uint8_t> requestTemplate(int type) {
    uint8_t intent = 1;
    int32_t fps[2] = {15, 30};
    switch (type) {
        case 2:  // still capture
            intent = 2;
            break;
        case 3:  // video record
            intent = 3;
            fps[0] = 30;
            break;
        case 4:  // video snapshot
            intent = 4;
            fps[0] = 30;
            break;
        case 5:  // zero shutter lag
            intent = 5;
            break;
        default:
            break;
    }
    Meta meta;
    addControls(meta, intent, fps);
    return meta.finish();
}

inline std::vector<uint8_t> resultMetadata(int64_t timestamp, const Settings& s) {
    Meta meta;
    const uint8_t b0 = 0, b1 = 1, b3 = 3;
    meta.add(TAG_CONTROL_MODE, T_BYTE, b1);
    meta.add(TAG_CONTROL_AE_MODE, T_BYTE, s.aeMode);
    meta.add(TAG_CONTROL_AE_ANTIBANDING_MODE, T_BYTE, b3);
    meta.add(TAG_CONTROL_AE_EXPOSURE_COMPENSATION, T_INT32, int32_t{0});
    meta.add(TAG_CONTROL_AE_LOCK, T_BYTE, b0);
    meta.add(TAG_CONTROL_AE_TARGET_FPS_RANGE, T_INT32, s.fps, 2);
    meta.add(TAG_CONTROL_AE_PRECAPTURE_TRIGGER, T_BYTE, s.aePrecaptureTrigger);
    meta.add(TAG_CONTROL_AF_MODE, T_BYTE, s.afMode);
    meta.add(TAG_CONTROL_AF_TRIGGER, T_BYTE, s.afTrigger);
    meta.add(TAG_CONTROL_AWB_MODE, T_BYTE, b1);
    meta.add(TAG_CONTROL_AWB_LOCK, T_BYTE, b0);
    meta.add(TAG_CONTROL_CAPTURE_INTENT, T_BYTE, s.captureIntent);
    meta.add(TAG_CONTROL_EFFECT_MODE, T_BYTE, b0);
    meta.add(TAG_CONTROL_SCENE_MODE, T_BYTE, b0);
    meta.add(TAG_CONTROL_VIDEO_STABILIZATION_MODE, T_BYTE, b0);
    meta.add(TAG_FLASH_MODE, T_BYTE, b0);
    meta.add(TAG_LENS_OPTICAL_STABILIZATION_MODE, T_BYTE, b0);
    meta.add(TAG_LENS_FOCUS_DISTANCE, T_FLOAT, 0.f);
    const int32_t crop[] = {0, 0, kSensorW, kSensorH};
    meta.add(TAG_SCALER_CROP_REGION, T_INT32, crop, 4);
    meta.add(TAG_STATISTICS_FACE_DETECT_MODE, T_BYTE, b0);
    meta.add(TAG_NOISE_REDUCTION_MODE, T_BYTE, b0);
    meta.add(TAG_EDGE_MODE, T_BYTE, b0);
    meta.add(TAG_COLOR_CORRECTION_MODE, T_BYTE, b1);
    meta.add(TAG_COLOR_CORRECTION_ABERRATION_MODE, T_BYTE, b0);
    meta.add(TAG_HOT_PIXEL_MODE, T_BYTE, b0);
    meta.add(TAG_TONEMAP_MODE, T_BYTE, b1);
    meta.add(TAG_BLACK_LEVEL_LOCK, T_BYTE, b0);
    meta.add(TAG_SENSOR_TEST_PATTERN_MODE, T_INT32, int32_t{0});
    meta.add(TAG_DISTORTION_CORRECTION_MODE, T_BYTE, b0);
    meta.add(TAG_JPEG_QUALITY, T_BYTE, s.jpegQuality);
    meta.add(TAG_JPEG_THUMBNAIL_QUALITY, T_BYTE, s.thumbnailQuality);
    meta.add(TAG_JPEG_THUMBNAIL_SIZE, T_INT32, s.thumbnail, 2);
    meta.add(TAG_JPEG_ORIENTATION, T_INT32, s.jpegOrientation);
    meta.add(TAG_SENSOR_TIMESTAMP, T_INT64, timestamp);
    meta.add(TAG_SENSOR_EXPOSURE_TIME, T_INT64, int64_t{10000000});
    meta.add(TAG_SENSOR_FRAME_DURATION, T_INT64, kFrameNs);
    meta.add(TAG_SENSOR_SENSITIVITY, T_INT32, int32_t{100});
    meta.add(TAG_SENSOR_ROLLING_SHUTTER_SKEW, T_INT64, int64_t{0});
    const uint8_t aeConverged = 2, afInactive = 0, awbConverged = 2, flashUnavailable = 0;
    meta.add(TAG_CONTROL_AE_STATE, T_BYTE, aeConverged);
    meta.add(TAG_CONTROL_AF_STATE, T_BYTE, afInactive);
    meta.add(TAG_CONTROL_AWB_STATE, T_BYTE, awbConverged);
    meta.add(TAG_FLASH_STATE, T_BYTE, flashUnavailable);
    meta.add(TAG_LENS_STATE, T_BYTE, b0);
    meta.add(TAG_REQUEST_PIPELINE_DEPTH, T_BYTE, uint8_t{2});
    meta.add(TAG_STATISTICS_HOT_PIXEL_MAP_MODE, T_BYTE, b0);
    meta.add(TAG_STATISTICS_LENS_SHADING_MAP_MODE, T_BYTE, b0);
    return meta.finish();
}

const int32_t kSizes[][2] = {{1920, 1440}, {1920, 1080}, {1280, 960}, {1280, 720}, {640, 480}, {320, 240}};

const int32_t kThumbnails[3][2] = {{0, 0}, {160, 120}, {256, 144}};  // for 4:3 and 16:9

inline std::vector<uint8_t> staticCharacteristics(bool front) {
    Meta meta;
    const uint8_t zero = 0, one = 1;
    const uint8_t aberration[] = {0};
    meta.add(TAG_COLOR_CORRECTION_AVAILABLE_ABERRATION_MODES, T_BYTE, aberration, 1);
    const uint8_t antibanding[] = {3, 0};
    meta.add(TAG_CONTROL_AE_AVAILABLE_ANTIBANDING_MODES, T_BYTE, antibanding, 2);
    const uint8_t aeModes[] = {1};
    meta.add(TAG_CONTROL_AE_AVAILABLE_MODES, T_BYTE, aeModes, 1);
    const int32_t fps[] = {15, 30, 30, 30};
    meta.add(TAG_CONTROL_AE_AVAILABLE_TARGET_FPS_RANGES, T_INT32, fps, 4);
    const int32_t aeRange[] = {0, 0};
    meta.add(TAG_CONTROL_AE_COMPENSATION_RANGE, T_INT32, aeRange, 2);
    const Rational step{1, 1};
    meta.add(TAG_CONTROL_AE_COMPENSATION_STEP, T_RATIONAL, step);
    const uint8_t afModes[] = {0};
    meta.add(TAG_CONTROL_AF_AVAILABLE_MODES, T_BYTE, afModes, 1);
    const uint8_t effects[] = {0};
    meta.add(TAG_CONTROL_AVAILABLE_EFFECTS, T_BYTE, effects, 1);
    const uint8_t scenes[] = {0};
    meta.add(TAG_CONTROL_AVAILABLE_SCENE_MODES, T_BYTE, scenes, 1);
    const uint8_t stab[] = {0};
    meta.add(TAG_CONTROL_AVAILABLE_VIDEO_STABILIZATION_MODES, T_BYTE, stab, 1);
    const uint8_t awb[] = {1};
    meta.add(TAG_CONTROL_AWB_AVAILABLE_MODES, T_BYTE, awb, 1);
    const int32_t regions[] = {0, 0, 0};
    meta.add(TAG_CONTROL_MAX_REGIONS, T_INT32, regions, 3);
    meta.add(TAG_CONTROL_AE_LOCK_AVAILABLE, T_BYTE, zero);
    meta.add(TAG_CONTROL_AWB_LOCK_AVAILABLE, T_BYTE, zero);
    const uint8_t modes[] = {1};
    meta.add(TAG_CONTROL_AVAILABLE_MODES, T_BYTE, modes, 1);
    const uint8_t edges[] = {0};
    meta.add(TAG_EDGE_AVAILABLE_EDGE_MODES, T_BYTE, edges, 1);
    meta.add(TAG_FLASH_INFO_AVAILABLE, T_BYTE, zero);
    const uint8_t hot[] = {0};
    meta.add(TAG_HOT_PIXEL_AVAILABLE_HOT_PIXEL_MODES, T_BYTE, hot, 1);
    meta.add(TAG_JPEG_AVAILABLE_THUMBNAIL_SIZES, T_INT32, kThumbnails, 6);  // Android 7 to 9 insist on more than "none"
    meta.add(TAG_JPEG_MAX_SIZE, T_INT32, kJpegMaxSize);
    meta.add(TAG_LENS_FACING, T_BYTE, front ? zero : one);
    const float aperture[] = {2.0f};
    meta.add(TAG_LENS_INFO_AVAILABLE_APERTURES, T_FLOAT, aperture, 1);
    const float density[] = {0.f};
    meta.add(TAG_LENS_INFO_AVAILABLE_FILTER_DENSITIES, T_FLOAT, density, 1);
    const float focal[] = {3.5f};
    meta.add(TAG_LENS_INFO_AVAILABLE_FOCAL_LENGTHS, T_FLOAT, focal, 1);
    meta.add(TAG_LENS_INFO_AVAILABLE_OPTICAL_STABILIZATION, T_BYTE, zero);
    meta.add(TAG_LENS_INFO_HYPERFOCAL_DISTANCE, T_FLOAT, 0.f);
    meta.add(TAG_LENS_INFO_MINIMUM_FOCUS_DISTANCE, T_FLOAT, 0.f);  // fixed focus
    meta.add(TAG_LENS_INFO_FOCUS_DISTANCE_CALIBRATION, T_BYTE, zero);
    meta.add(TAG_NOISE_REDUCTION_AVAILABLE_NOISE_REDUCTION_MODES, T_BYTE, zero);
    meta.add(TAG_REQUEST_AVAILABLE_CAPABILITIES, T_BYTE, zero);  // BACKWARD_COMPATIBLE
    const int32_t outputs[] = {0, kMaxProcessedStreams, kMaxStallingStreams};
    meta.add(TAG_REQUEST_MAX_NUM_OUTPUT_STREAMS, T_INT32, outputs, 3);
    meta.add(TAG_REQUEST_MAX_NUM_INPUT_STREAMS, T_INT32, int32_t{0});
    meta.add(TAG_REQUEST_PARTIAL_RESULT_COUNT, T_INT32, int32_t{1});
    meta.add(TAG_REQUEST_PIPELINE_MAX_DEPTH, T_BYTE, uint8_t{4});
    meta.add(TAG_SCALER_AVAILABLE_MAX_DIGITAL_ZOOM, T_FLOAT, 1.f);

    const int32_t formats[] = {ANY,
                               YUV420,
                               RGBA,
                               BLOB};
    std::vector<int32_t> configs;
    std::vector<int64_t> durations;
    std::vector<int64_t> stalls;
    for (int format : formats) {
        const bool jpeg = format == BLOB;
        for (const auto& size : kSizes) {
            configs.insert(configs.end(), {format, size[0], size[1], 0 /* OUTPUT */});
            durations.insert(durations.end(), {format, size[0], size[1], kFrameNs});
            stalls.insert(stalls.end(), {format, size[0], size[1], jpeg ? kJpegStallNs : 0});
        }
    }
    meta.addi32s(TAG_SCALER_AVAILABLE_STREAM_CONFIGURATIONS, configs);
    meta.add(TAG_SCALER_AVAILABLE_MIN_FRAME_DURATIONS, T_INT64, durations.data(), durations.size());
    meta.add(TAG_SCALER_AVAILABLE_STALL_DURATIONS, T_INT64, stalls.data(), stalls.size());
    meta.add(TAG_SCALER_CROPPING_TYPE, T_BYTE, zero);
    const int32_t active[] = {0, 0, kSensorW, kSensorH};
    meta.add(TAG_SENSOR_INFO_ACTIVE_ARRAY_SIZE, T_INT32, active, 4);
    meta.add(TAG_SENSOR_INFO_PRE_CORRECTION_ACTIVE_ARRAY_SIZE, T_INT32, active, 4);
    const int32_t pixels[] = {kSensorW, kSensorH};
    meta.add(TAG_SENSOR_INFO_PIXEL_ARRAY_SIZE, T_INT32, pixels, 2);
    const int32_t iso[] = {50, 800};
    meta.add(TAG_SENSOR_INFO_SENSITIVITY_RANGE, T_INT32, iso, 2);
    meta.add(TAG_SENSOR_INFO_COLOR_FILTER_ARRANGEMENT, T_BYTE, zero);
    const int64_t exposure[] = {1000000, 100000000};
    meta.add(TAG_SENSOR_INFO_EXPOSURE_TIME_RANGE, T_INT64, exposure, 2);
    meta.add(TAG_SENSOR_INFO_MAX_FRAME_DURATION, T_INT64, int64_t{200000000});
    const float physical[] = {4.8f, 3.6f};
    meta.add(TAG_SENSOR_INFO_PHYSICAL_SIZE, T_FLOAT, physical, 2);
    meta.add(TAG_SENSOR_INFO_WHITE_LEVEL, T_INT32, int32_t{1023});
    meta.add(TAG_SENSOR_INFO_TIMESTAMP_SOURCE, T_BYTE, zero);
    meta.add(TAG_SENSOR_ORIENTATION, T_INT32, int32_t{front ? 270 : 90});
    meta.add(TAG_SENSOR_AVAILABLE_TEST_PATTERN_MODES, T_INT32, int32_t{0});
    meta.add(TAG_STATISTICS_INFO_AVAILABLE_FACE_DETECT_MODES, T_BYTE, zero);
    meta.add(TAG_STATISTICS_INFO_MAX_FACE_COUNT, T_INT32, int32_t{0});
    meta.add(TAG_TONEMAP_AVAILABLE_TONE_MAP_MODES, T_BYTE, one);
    meta.add(TAG_INFO_SUPPORTED_HARDWARE_LEVEL, T_BYTE, zero);  // LIMITED
    meta.add(TAG_SYNC_MAX_LATENCY, T_INT32, int32_t{0});
    meta.add(TAG_DISTORTION_CORRECTION_AVAILABLE_MODES, T_BYTE, zero);

    std::vector<int32_t> requestKeys = {
            TAG_CONTROL_MODE,
            TAG_CONTROL_AE_MODE,
            TAG_CONTROL_AE_ANTIBANDING_MODE,
            TAG_CONTROL_AE_EXPOSURE_COMPENSATION,
            TAG_CONTROL_AE_LOCK,
            TAG_CONTROL_AE_TARGET_FPS_RANGE,
            TAG_CONTROL_AE_PRECAPTURE_TRIGGER,
            TAG_CONTROL_AF_MODE,
            TAG_CONTROL_AF_TRIGGER,
            TAG_CONTROL_AWB_MODE,
            TAG_CONTROL_AWB_LOCK,
            TAG_CONTROL_CAPTURE_INTENT,
            TAG_CONTROL_EFFECT_MODE,
            TAG_CONTROL_SCENE_MODE,
            TAG_CONTROL_VIDEO_STABILIZATION_MODE,
            TAG_FLASH_MODE,
            TAG_LENS_OPTICAL_STABILIZATION_MODE,
            TAG_LENS_FOCUS_DISTANCE,
            TAG_SCALER_CROP_REGION,
            TAG_STATISTICS_FACE_DETECT_MODE,
            TAG_NOISE_REDUCTION_MODE,
            TAG_EDGE_MODE,
            TAG_COLOR_CORRECTION_MODE,
            TAG_COLOR_CORRECTION_ABERRATION_MODE,
            TAG_HOT_PIXEL_MODE,
            TAG_TONEMAP_MODE,
            TAG_BLACK_LEVEL_LOCK,
            TAG_SENSOR_TEST_PATTERN_MODE,
            TAG_DISTORTION_CORRECTION_MODE,
            TAG_JPEG_QUALITY,
            TAG_JPEG_THUMBNAIL_QUALITY,
            TAG_JPEG_THUMBNAIL_SIZE,
            TAG_JPEG_ORIENTATION,
    };
    requestKeys.erase(std::remove_if(requestKeys.begin(), requestKeys.end(), [](int32_t tag) { return !known(static_cast<uint32_t>(tag)); }), requestKeys.end());
    std::vector<int32_t> resultKeys = requestKeys;
    const uint32_t extra[] = {TAG_SENSOR_TIMESTAMP,           TAG_SENSOR_EXPOSURE_TIME,
                              TAG_SENSOR_FRAME_DURATION,      TAG_SENSOR_SENSITIVITY,
                              TAG_SENSOR_ROLLING_SHUTTER_SKEW, TAG_CONTROL_AE_STATE,
                              TAG_CONTROL_AF_STATE,           TAG_CONTROL_AWB_STATE,
                              TAG_FLASH_STATE,                TAG_LENS_STATE,
                              TAG_REQUEST_PIPELINE_DEPTH,     TAG_STATISTICS_HOT_PIXEL_MAP_MODE,
                              TAG_STATISTICS_LENS_SHADING_MAP_MODE};
    for (uint32_t tag : extra) resultKeys.push_back(static_cast<int32_t>(tag));
    meta.addi32s(TAG_REQUEST_AVAILABLE_REQUEST_KEYS, requestKeys);
    meta.addi32s(TAG_REQUEST_AVAILABLE_RESULT_KEYS, resultKeys);
    auto characteristics = meta.tags();
    characteristics.push_back(static_cast<int32_t>(TAG_REQUEST_AVAILABLE_CHARACTERISTICS_KEYS));
    std::sort(characteristics.begin(), characteristics.end());
    meta.addi32s(TAG_REQUEST_AVAILABLE_CHARACTERISTICS_KEYS, characteristics);
    return meta.finish();
}

// ---------------------------------------------------------------- the Mac's camera, see dc_frames.h

inline int64_t clockNow() {  // the clock that goes with TIMESTAMP_SOURCE_UNKNOWN; video files get wrong times from any other
    timespec now{};
    clock_gettime(CLOCK_MONOTONIC, &now);
    return static_cast<int64_t>(now.tv_sec) * 1000000000LL + now.tv_nsec;
}

class MacCamera {
   public:
    enum class Look { Painted, Blank, Live };

    explicit MacCamera(bool front) : front_(front), opened_(clockNow()) {
        fd_ = ::open("/dev/droidcrate-camera", O_RDWR | O_CLOEXEC);
        if (fd_ < 0) return;
        void* map = mmap(nullptr, DC_FRAMES_SIZE, PROT_READ, MAP_SHARED, fd_, 0);
        if (map == MAP_FAILED) return;
        shared_ = static_cast<const uint8_t*>(map);
        if (frames()->magic != DC_FRAMES_MAGIC) {
            munmap(map, DC_FRAMES_SIZE);
            shared_ = nullptr;
            return;
        }
        seen_ = load(frames()->latest);
        ask(opened_);
    }
    ~MacCamera() {
        if (shared_ != nullptr) munmap(const_cast<uint8_t*>(shared_), DC_FRAMES_SIZE);
        if (fd_ >= 0) ::close(fd_);
    }
    MacCamera(const MacCamera&) = delete;
    MacCamera& operator=(const MacCamera&) = delete;

    // What to show now. Live: pixels() is a copy of the newest picture, width() x height().
    Look look() {
        if (shared_ == nullptr || load(frames()->state) != DC_CAMERA_READY) return Look::Painted;
        const int64_t now = clockNow();
        if (now - asked_ > 500000000LL) ask(now);
        const uint32_t latest = load(frames()->latest);
        if (latest != seen_ && take()) {
            changed_ = now;
            return Look::Live;
        }
        if (changed_ != 0 && now - changed_ < 2000000000LL) return Look::Live;  // the same one once more
        return changed_ == 0 && now - opened_ < 3000000000LL ? Look::Blank : Look::Painted;
    }
    const uint32_t* pixels() const { return pixels_.data(); }
    int width() const { return width_; }
    int height() const { return height_; }

   private:
    const dc_frames* frames() const { return reinterpret_cast<const dc_frames*>(shared_); }
    static uint32_t load(const uint32_t& value) { return __atomic_load_n(&value, __ATOMIC_ACQUIRE); }

    void ask(int64_t now) {
        const uint32_t words[2] = {load(frames()->asked) + 1, front_ ? 1u : 0u};
        if (pwrite(fd_, words, sizeof(words), offsetof(dc_frames, asked)) != sizeof(words)) ALOGE("can't ask for the Mac's camera");
        asked_ = now;
    }

    bool take() {
        for (int attempt = 0; attempt < 3; ++attempt) {
            const uint32_t latest = load(frames()->latest);
            const auto& slot = frames()->slots[latest % DC_FRAMES_SLOTS];
            const uint32_t width = load(slot.width), height = load(slot.height);
            if (latest == 0 || width == 0 || height == 0 || static_cast<uint64_t>(width) * height * 4 > DC_FRAMES_SLOT) return false;
            const auto* from = reinterpret_cast<const uint32_t*>(
                    shared_ + DC_FRAMES_HEADER + static_cast<size_t>(latest % DC_FRAMES_SLOTS) * DC_FRAMES_SLOT);
            pixels_.assign(from, from + static_cast<size_t>(width) * height);
            if (load(frames()->latest) - latest >= DC_FRAMES_SLOTS - 1) continue;  // it was being overwritten
            width_ = static_cast<int>(width);
            height_ = static_cast<int>(height);
            seen_ = latest;
            return true;
        }
        return false;
    }

    const bool front_;
    const int64_t opened_;
    int fd_ = -1;
    const uint8_t* shared_ = nullptr;
    int64_t asked_ = 0, changed_ = 0;
    uint32_t seen_ = 0;
    std::vector<uint32_t> pixels_;
    int width_ = 0, height_ = 0;
};

// ---------------------------------------------------------------- buffers

enum class Kind { Rgba, Yuv, Blob };

inline Kind kindOf(int format) {
    if (format == YUV420) return Kind::Yuv;
    if (format == BLOB) return Kind::Blob;
    return Kind::Rgba;
}

inline bool supportedFormat(int format) {
    return format == ANY || format == RGBA ||
           format == YUV420 || format == BLOB;
}

inline bool supportedSize(int32_t width, int32_t height) {
    for (const auto& size : kSizes) {
        if (size[0] == width && size[1] == height) return true;
    }
    return false;
}

struct StreamInfo {
    int32_t width = 0;
    int32_t height = 0;
    Kind kind = Kind::Rgba;
    int64_t bufferSize = 0;
};

struct CachedBuffer {
    struct buffer* memory = nullptr;  // droidcrate's graphics memory, see drivers/buffer.h
    uint8_t* map = nullptr;           // where it is in this program
};

// Fills Android's memory with what a camera sees. Only used on one thread.
class Painter {
   public:
    explicit Painter(bool front) : front_(front), mac_(front) {}

    MacCamera::Look look() { return mac_.look(); }

    // fence: wait for it first; it stays open
    bool fill(const CachedBuffer* cached, int fence, const StreamInfo& info, const Settings& settings, int32_t frame,
              MacCamera::Look look) {
        if (cached == nullptr) return false;
        if (fence >= 0) {
            pollfd p{fence, POLLIN, 0};
            ::poll(&p, 1, 1000);
        }
        if (look == MacCamera::Look::Live) {
            return fill(*cached, Scaled(mac_.pixels(), mac_.width(), mac_.height(), info.width, info.height), info,
                        settings);
        }
        auto& painted = painted_[{info.width, info.height}];
        if (painted == nullptr) painted = std::make_unique<Painted>(info.width, info.height, front_);
        painted->frame(frame, look == MacCamera::Look::Blank);
        return fill(*cached, *painted, info, settings);
    }

   private:
    bool fill(const CachedBuffer& cached, const Picture& picture, const StreamInfo& info, const Settings& settings) {
        switch (info.kind) {
            case Kind::Rgba:
                return fillRgba(cached, picture, info);
            case Kind::Yuv:
                return fillYuv(cached, picture, info);
            case Kind::Blob:
                return fillJpeg(cached, picture, info, settings);
        }
        return false;
    }

    static bool fillRgba(const CachedBuffer& cached, const Picture& picture, const StreamInfo& info) {
        const auto& memory = *cached.memory;
        if (memory.width < info.width || memory.height < info.height || (memory.format != RGBA && memory.format != RGBX && memory.format != ANY)) return false;
        for (int y = 0; y < info.height; ++y) picture.row(y, reinterpret_cast<uint32_t*>(cached.map) + static_cast<size_t>(y) * memory.stride);
        return true;
    }

    static bool fillYuv(const CachedBuffer& cached, const Picture& picture, const StreamInfo& info) {
        const auto& memory = *cached.memory;
        if (memory.width < info.width || memory.height < info.height || memory.step == 0) return false;
        std::vector<uint32_t> line(static_cast<size_t>(info.width));
        for (int y = 0; y < info.height; ++y) {
            picture.row(y, line.data());
            uint8_t* row = cached.map + static_cast<size_t>(y) * memory.stride;
            for (int x = 0; x < info.width; ++x) row[x] = ::droidcrate::lumaOf(line[x]);
            if (y % 2 != 0) continue;
            const size_t start = static_cast<size_t>(y / 2) * memory.cstride;
            uint8_t *cr = cached.map + memory.cr + start, *cb = cached.map + memory.cb + start;
            for (int x = 0; x + 1 < info.width; x += 2, cr += memory.step, cb += memory.step) {
                *cr = ::droidcrate::redOf(line[x]);
                *cb = ::droidcrate::blueOf(line[x]);
            }
        }
        return true;
    }

    // The picture once more, small, for galleries
    std::vector<uint8_t> thumbnail(const Picture& picture, const StreamInfo& info, const Settings& settings) {
        const int width = settings.thumbnail[0], height = settings.thumbnail[1];
        if (width <= 0 || height <= 0 || width > info.width || height > info.height || width * height > 512 * 512) return {};
        std::vector<uint32_t> sums(static_cast<size_t>(width) * height * 4), line(static_cast<size_t>(info.width));
        for (int y = 0; y < info.height; ++y) {
            picture.row(y, line.data());
            uint32_t* to = &sums[static_cast<size_t>(y * height / info.height) * width * 4];
            for (int x = 0; x < info.width; ++x) {
                uint32_t* sum = to + x * width / info.width * 4;
                for (int c = 0; c < 3; ++c) sum[c] += line[x] >> (8 * c) & 255;
                ++sum[3];
            }
        }
        std::vector<uint32_t> pixels(static_cast<size_t>(width) * height);
        for (size_t i = 0; i < pixels.size(); ++i) {
            const uint32_t* sum = &sums[i * 4];
            pixels[i] = 0xFF000000u | sum[2] / sum[3] << 16 | sum[1] / sum[3] << 8 | sum[0] / sum[3];
        }
        const Scaled reduced(pixels.data(), width, height, width, height);
        for (int quality = std::min<int>(settings.thumbnailQuality, 100); quality > 0; quality -= 15) {
            std::vector<uint8_t> jpeg = jpeg_.encode(reduced, width, height, quality, 0, {}, false);
            if (jpeg.size() < 60000) return jpeg;  // the EXIF block can't be larger than 64 KB
        }
        return {};
    }

    bool fillJpeg(const CachedBuffer& cached, const Picture& picture, const StreamInfo& info, const Settings& settings) {
        const size_t whole = static_cast<size_t>(cached.memory->width);  // memory for a JPEG is one row
        const size_t capacity = info.bufferSize > 0 ? std::min(static_cast<size_t>(info.bufferSize), whole) : whole;
        const size_t trailer = 8;  // CameraBlob { blobId = JPEG (0x00FF), blobSizeBytes }
        const std::vector<uint8_t> small = thumbnail(picture, info, settings);
        std::vector<uint8_t> jpeg;
        // A real picture can need more room than the buffer has, so go down with the quality until it fits
        for (int quality = settings.jpegQuality;; quality -= 15) {
            jpeg = jpeg_.encode(picture, info.width, info.height, quality, settings.jpegOrientation, small);
            if (capacity >= trailer && jpeg.size() <= capacity - trailer) break;
            if (quality <= 15) {
                ALOGE("JPEG of %zu bytes does not fit a %zu-byte buffer", jpeg.size(), capacity);
                return false;
            }
        }
        std::memcpy(cached.map, jpeg.data(), jpeg.size());
        const int32_t header[2] = {0x00FF, static_cast<int32_t>(jpeg.size())};
        std::memcpy(cached.map + capacity - trailer, header, trailer);
        ALOGI("JPEG %dx%d q%d rot %d: %zu bytes", info.width, info.height, settings.jpegQuality,
              settings.jpegOrientation, jpeg.size());
        return true;
    }

    const bool front_;
    JpegEncoder jpeg_;
    MacCamera mac_;
    std::map<std::pair<int32_t, int32_t>, std::unique_ptr<Painted>> painted_;  // by size
};

}  // namespace droidcrate
