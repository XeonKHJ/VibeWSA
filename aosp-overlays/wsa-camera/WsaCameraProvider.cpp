#define LOG_TAG "WsaCameraHAL"

#include "WsaCameraProvider.h"
#include "WsaCameraProtocol.h"

#include <CameraMetadata.h>
#include <aidl/android/hardware/camera/common/CameraDeviceStatus.h>
#include <aidl/android/hardware/camera/device/BufferStatus.h>
#include <aidl/android/hardware/camera/device/CameraBlob.h>
#include <aidl/android/hardware/camera/device/CameraBlobId.h>
#include <aidl/android/hardware/camera/device/CaptureResult.h>
#include <aidl/android/hardware/camera/device/ErrorCode.h>
#include <aidl/android/hardware/camera/device/ErrorMsg.h>
#include <aidl/android/hardware/camera/device/NotifyMsg.h>
#include <aidl/android/hardware/camera/device/ShutterMsg.h>
#include <aidl/android/hardware/camera/device/StreamBuffer.h>
#include <aidl/android/hardware/camera/device/StreamType.h>
#include <aidl/android/hardware/graphics/common/BufferUsage.h>
#include <aidl/android/hardware/graphics/common/Dataspace.h>
#include <aidl/android/hardware/graphics/common/PixelFormat.h>
#include <aidlcommonsupport/NativeHandle.h>
#include <cutils/native_handle.h>
#include <jpeglib.h>
#include <libyuv.h>
#include <log/log.h>
#include <sync/sync.h>
#include <system/camera_metadata.h>
#include <ui/GraphicBufferMapper.h>
#include <ui/Rect.h>
#include <utils/Timers.h>

#include <errno.h>
#include <linux/vm_sockets.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace android::wsa::camera {

using ::aidl::android::hardware::camera::common::CameraDeviceStatus;
using ::aidl::android::hardware::camera::device::BufferStatus;
using ::aidl::android::hardware::camera::device::CameraBlob;
using ::aidl::android::hardware::camera::device::CameraBlobId;
using ::aidl::android::hardware::camera::device::CaptureResult;
using ::aidl::android::hardware::camera::device::ErrorCode;
using ::aidl::android::hardware::camera::device::ErrorMsg;
using ::aidl::android::hardware::camera::device::NotifyMsg;
using ::aidl::android::hardware::camera::device::ShutterMsg;
using ::aidl::android::hardware::camera::device::StreamBuffer;
using ::aidl::android::hardware::camera::device::StreamType;
using ::aidl::android::hardware::graphics::common::BufferUsage;
using ::aidl::android::hardware::graphics::common::Dataspace;
using ::aidl::android::hardware::graphics::common::PixelFormat;
using HelperMetadata = ::android::hardware::camera::common::V1_0::helper::CameraMetadata;

namespace {

constexpr char kCameraDeviceName[] = "device@1.1/external/0";
constexpr size_t kMetadataQueueSize = 1u << 18;  // 256 KiB
constexpr int32_t kMaxJpegSize = 2 * 1024 * 1024;
constexpr uint64_t kVsockBufSize = 2ULL * 1024ULL * 1024ULL;

ScopedAStatus fromStatus(Status s) {
    if (s == Status::OK) return ScopedAStatus::ok();
    return ScopedAStatus::fromServiceSpecificError(static_cast<int32_t>(s));
}

bool sockReadAll(int fd, void* dst, size_t len) {
    uint8_t* p = static_cast<uint8_t*>(dst);
    size_t got = 0;
    while (got < len) {
        ssize_t n = ::recv(fd, p + got, len - got, 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (n == 0) return false;
        got += static_cast<size_t>(n);
    }
    return true;
}

bool sockWriteAll(int fd, const void* src, size_t len) {
    const uint8_t* p = static_cast<const uint8_t*>(src);
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = ::send(fd, p + sent, len - sent, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (n == 0) return false;
        sent += static_cast<size_t>(n);
    }
    return true;
}

std::vector<uint8_t> serializeHelperMetadata(const HelperMetadata& meta) {
    const camera_metadata_t* raw = meta.getAndLock();
    std::vector<uint8_t> bytes;
    if (raw) {
        const size_t sz = get_camera_metadata_size(raw);
        bytes.resize(sz);
        std::memcpy(bytes.data(), raw, sz);
        meta.unlock(raw);
    }
    return bytes;
}

void scaleNv12(
        const uint8_t* src,
        uint32_t srcW,
        uint32_t srcH,
        uint32_t dstW,
        uint32_t dstH,
        std::vector<uint8_t>& dst) {
    const size_t ySize = static_cast<size_t>(dstW) * dstH;
    const size_t uvSize = static_cast<size_t>(dstW) * (dstH / 2);
    dst.resize(ySize + uvSize);
    if (srcW == dstW && srcH == dstH) {
        std::memcpy(dst.data(), src, ySize + uvSize);
        return;
    }
    const uint8_t* srcY = src;
    const uint8_t* srcUV = src + static_cast<size_t>(srcW) * srcH;
    uint8_t* dstY = dst.data();
    uint8_t* dstUV = dst.data() + ySize;
    libyuv::NV12Scale(
            srcY, static_cast<int>(srcW),
            srcUV, static_cast<int>(srcW),
            static_cast<int>(srcW), static_cast<int>(srcH),
            dstY, static_cast<int>(dstW),
            dstUV, static_cast<int>(dstW),
            static_cast<int>(dstW), static_cast<int>(dstH),
            libyuv::kFilterLinear);
}

bool encodeNv12ToJpeg(
        const uint8_t* nv12,
        uint32_t width,
        uint32_t height,
        uint8_t* dstBuf,
        size_t dstCap,
        size_t& jpegSizeOut) {
    std::vector<uint8_t> rgb(static_cast<size_t>(width) * height * 3u);
    const uint8_t* srcY = nv12;
    const uint8_t* srcUV = nv12 + static_cast<size_t>(width) * height;
    // libyuv NV12ToRAW produces R,G,B 24-bit byte order (opposite of RGB24 which is B,G,R).
    libyuv::NV12ToRAW(
            srcY, static_cast<int>(width),
            srcUV, static_cast<int>(width),
            rgb.data(), static_cast<int>(width * 3u),
            static_cast<int>(width), static_cast<int>(height));

    struct jpeg_compress_struct cinfo{};
    struct jpeg_error_mgr jerr{};
    cinfo.err = jpeg_std_error(&jerr);
    jpeg_create_compress(&cinfo);

    unsigned char* memBuf = nullptr;
    unsigned long memSize = 0;
    jpeg_mem_dest(&cinfo, &memBuf, &memSize);

    cinfo.image_width = width;
    cinfo.image_height = height;
    cinfo.input_components = 3;
    cinfo.in_color_space = JCS_RGB;
    jpeg_set_defaults(&cinfo);
    jpeg_set_quality(&cinfo, 88, TRUE);
    jpeg_start_compress(&cinfo, TRUE);

    const size_t rowStride = static_cast<size_t>(width) * 3u;
    while (cinfo.next_scanline < cinfo.image_height) {
        JSAMPROW row = rgb.data() + static_cast<size_t>(cinfo.next_scanline) * rowStride;
        jpeg_write_scanlines(&cinfo, &row, 1);
    }
    jpeg_finish_compress(&cinfo);
    jpeg_destroy_compress(&cinfo);

    bool ok = false;
    if (memBuf && memSize > 0 && memSize + sizeof(CameraBlob) <= dstCap) {
        std::memcpy(dstBuf, memBuf, memSize);
        CameraBlob blob{};
        blob.blobId = CameraBlobId::JPEG;
        blob.blobSizeBytes = static_cast<int32_t>(memSize);
        std::memcpy(dstBuf + (dstCap - sizeof(CameraBlob)), &blob, sizeof(blob));
        jpegSizeOut = memSize;
        ok = true;
    }
    if (memBuf) {
        ::free(memBuf);
    }
    return ok;
}

std::vector<uint8_t> buildStaticCharacteristics() {
    HelperMetadata m;
    const uint8_t hwLevel = ANDROID_INFO_SUPPORTED_HARDWARE_LEVEL_LIMITED;
    m.update(ANDROID_INFO_SUPPORTED_HARDWARE_LEVEL, &hwLevel, 1);

    const uint8_t lensFacing = ANDROID_LENS_FACING_FRONT;
    m.update(ANDROID_LENS_FACING, &lensFacing, 1);

    const uint8_t caps[] = {ANDROID_REQUEST_AVAILABLE_CAPABILITIES_BACKWARD_COMPATIBLE};
    m.update(ANDROID_REQUEST_AVAILABLE_CAPABILITIES, caps, 1);

    const uint8_t aberration[] = {ANDROID_COLOR_CORRECTION_ABERRATION_MODE_OFF};
    m.update(ANDROID_COLOR_CORRECTION_AVAILABLE_ABERRATION_MODES, aberration, 1);

    const uint8_t antibanding[] = {ANDROID_CONTROL_AE_ANTIBANDING_MODE_AUTO};
    m.update(ANDROID_CONTROL_AE_AVAILABLE_ANTIBANDING_MODES, antibanding, 1);

    const uint8_t aeModes[] = {ANDROID_CONTROL_AE_MODE_ON};
    m.update(ANDROID_CONTROL_AE_AVAILABLE_MODES, aeModes, 1);

    const int32_t fpsRanges[] = {15, 30, 30, 30};
    m.update(ANDROID_CONTROL_AE_AVAILABLE_TARGET_FPS_RANGES, fpsRanges, 4);

    const int32_t aeCompRange[] = {0, 0};
    m.update(ANDROID_CONTROL_AE_COMPENSATION_RANGE, aeCompRange, 2);
    const camera_metadata_rational_t aeCompStep = {1, 1};
    m.update(ANDROID_CONTROL_AE_COMPENSATION_STEP, &aeCompStep, 1);

    const uint8_t afModes[] = {ANDROID_CONTROL_AF_MODE_OFF};
    m.update(ANDROID_CONTROL_AF_AVAILABLE_MODES, afModes, 1);

    const uint8_t awbModes[] = {ANDROID_CONTROL_AWB_MODE_AUTO};
    m.update(ANDROID_CONTROL_AWB_AVAILABLE_MODES, awbModes, 1);

    const uint8_t effects[] = {ANDROID_CONTROL_EFFECT_MODE_OFF};
    m.update(ANDROID_CONTROL_AVAILABLE_EFFECTS, effects, 1);

    const uint8_t scenes[] = {ANDROID_CONTROL_SCENE_MODE_DISABLED};
    m.update(ANDROID_CONTROL_AVAILABLE_SCENE_MODES, scenes, 1);

    const uint8_t stab[] = {ANDROID_CONTROL_VIDEO_STABILIZATION_MODE_OFF};
    m.update(ANDROID_CONTROL_AVAILABLE_VIDEO_STABILIZATION_MODES, stab, 1);

    const uint8_t ctrlModes[] = {ANDROID_CONTROL_MODE_OFF, ANDROID_CONTROL_MODE_AUTO};
    m.update(ANDROID_CONTROL_AVAILABLE_MODES, ctrlModes, 2);

    const int32_t maxRegions[] = {0, 0, 0};
    m.update(ANDROID_CONTROL_MAX_REGIONS, maxRegions, 3);

    const uint8_t aeLock = ANDROID_CONTROL_AE_LOCK_AVAILABLE_FALSE;
    m.update(ANDROID_CONTROL_AE_LOCK_AVAILABLE, &aeLock, 1);
    const uint8_t awbLock = ANDROID_CONTROL_AWB_LOCK_AVAILABLE_FALSE;
    m.update(ANDROID_CONTROL_AWB_LOCK_AVAILABLE, &awbLock, 1);

    const uint8_t edge[] = {ANDROID_EDGE_MODE_OFF};
    m.update(ANDROID_EDGE_AVAILABLE_EDGE_MODES, edge, 1);

    const uint8_t flash = ANDROID_FLASH_INFO_AVAILABLE_FALSE;
    m.update(ANDROID_FLASH_INFO_AVAILABLE, &flash, 1);

    const uint8_t hotPixel[] = {ANDROID_HOT_PIXEL_MODE_OFF};
    m.update(ANDROID_HOT_PIXEL_AVAILABLE_HOT_PIXEL_MODES, hotPixel, 1);

    const int32_t thumbSizes[] = {0, 0, 160, 120, 320, 240};
    m.update(ANDROID_JPEG_AVAILABLE_THUMBNAIL_SIZES, thumbSizes, 6);
    m.update(ANDROID_JPEG_MAX_SIZE, &kMaxJpegSize, 1);

    const float focalLengths[] = {3.5f};
    m.update(ANDROID_LENS_INFO_AVAILABLE_FOCAL_LENGTHS, focalLengths, 1);
    const float apertures[] = {2.0f};
    m.update(ANDROID_LENS_INFO_AVAILABLE_APERTURES, apertures, 1);
    const float minFocusDist = 0.0f;
    m.update(ANDROID_LENS_INFO_MINIMUM_FOCUS_DISTANCE, &minFocusDist, 1);
    const uint8_t focusCalib = ANDROID_LENS_INFO_FOCUS_DISTANCE_CALIBRATION_UNCALIBRATED;
    m.update(ANDROID_LENS_INFO_FOCUS_DISTANCE_CALIBRATION, &focusCalib, 1);
    const uint8_t ois[] = {ANDROID_LENS_OPTICAL_STABILIZATION_MODE_OFF};
    m.update(ANDROID_LENS_INFO_AVAILABLE_OPTICAL_STABILIZATION, ois, 1);

    const uint8_t nr[] = {ANDROID_NOISE_REDUCTION_MODE_OFF};
    m.update(ANDROID_NOISE_REDUCTION_AVAILABLE_NOISE_REDUCTION_MODES, nr, 1);

    const int32_t partialCount = 1;
    m.update(ANDROID_REQUEST_PARTIAL_RESULT_COUNT, &partialCount, 1);
    const uint8_t pipelineDepth = 4;
    m.update(ANDROID_REQUEST_PIPELINE_MAX_DEPTH, &pipelineDepth, 1);
    const int32_t maxOutStreams[] = {0, 2, 1};
    m.update(ANDROID_REQUEST_MAX_NUM_OUTPUT_STREAMS, maxOutStreams, 3);
    const int32_t maxInStreams = 0;
    m.update(ANDROID_REQUEST_MAX_NUM_INPUT_STREAMS, &maxInStreams, 1);

    const float maxZoom = 1.0f;
    m.update(ANDROID_SCALER_AVAILABLE_MAX_DIGITAL_ZOOM, &maxZoom, 1);
    const uint8_t cropType = ANDROID_SCALER_CROPPING_TYPE_CENTER_ONLY;
    m.update(ANDROID_SCALER_CROPPING_TYPE, &cropType, 1);

    const int32_t activeArray[] = {0, 0, 1280, 720};
    m.update(ANDROID_SENSOR_INFO_ACTIVE_ARRAY_SIZE, activeArray, 4);
    m.update(ANDROID_SENSOR_INFO_PRE_CORRECTION_ACTIVE_ARRAY_SIZE, activeArray, 4);
    const int32_t pixelArray[] = {1280, 720};
    m.update(ANDROID_SENSOR_INFO_PIXEL_ARRAY_SIZE, pixelArray, 2);
    const float physicalSize[] = {4.8f, 2.7f};
    m.update(ANDROID_SENSOR_INFO_PHYSICAL_SIZE, physicalSize, 2);
    const int32_t orientation = 0;
    m.update(ANDROID_SENSOR_ORIENTATION, &orientation, 1);
    const uint8_t tsSource = ANDROID_SENSOR_INFO_TIMESTAMP_SOURCE_UNKNOWN;
    m.update(ANDROID_SENSOR_INFO_TIMESTAMP_SOURCE, &tsSource, 1);
    const int32_t testPatterns[] = {ANDROID_SENSOR_TEST_PATTERN_MODE_OFF};
    m.update(ANDROID_SENSOR_AVAILABLE_TEST_PATTERN_MODES, testPatterns, 1);
    const uint8_t readoutTs = ANDROID_SENSOR_READOUT_TIMESTAMP_NOT_SUPPORTED;
    m.update(ANDROID_SENSOR_READOUT_TIMESTAMP, &readoutTs, 1);

    const uint8_t shading[] = {ANDROID_SHADING_MODE_OFF};
    m.update(ANDROID_SHADING_AVAILABLE_MODES, shading, 1);

    const uint8_t face[] = {ANDROID_STATISTICS_FACE_DETECT_MODE_OFF};
    m.update(ANDROID_STATISTICS_INFO_AVAILABLE_FACE_DETECT_MODES, face, 1);
    const int32_t maxFace = 0;
    m.update(ANDROID_STATISTICS_INFO_MAX_FACE_COUNT, &maxFace, 1);
    const uint8_t hotMap[] = {ANDROID_STATISTICS_HOT_PIXEL_MAP_MODE_OFF};
    m.update(ANDROID_STATISTICS_INFO_AVAILABLE_HOT_PIXEL_MAP_MODES, hotMap, 1);
    const uint8_t shadingMap[] = {ANDROID_STATISTICS_LENS_SHADING_MAP_MODE_OFF};
    m.update(ANDROID_STATISTICS_INFO_AVAILABLE_LENS_SHADING_MAP_MODES, shadingMap, 1);

    const int32_t syncLatency = ANDROID_SYNC_MAX_LATENCY_UNKNOWN;
    m.update(ANDROID_SYNC_MAX_LATENCY, &syncLatency, 1);

    // Supported formats & sizes (640x480 + 1280x720 for preview, YUV_420_888, RGBA_8888, JPEG)
    const int32_t streamConfigs[] = {
            HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED, 640, 480, ANDROID_SCALER_AVAILABLE_STREAM_CONFIGURATIONS_OUTPUT,
            HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED, 1280, 720, ANDROID_SCALER_AVAILABLE_STREAM_CONFIGURATIONS_OUTPUT,
            HAL_PIXEL_FORMAT_YCbCr_420_888, 640, 480, ANDROID_SCALER_AVAILABLE_STREAM_CONFIGURATIONS_OUTPUT,
            HAL_PIXEL_FORMAT_YCbCr_420_888, 1280, 720, ANDROID_SCALER_AVAILABLE_STREAM_CONFIGURATIONS_OUTPUT,
            HAL_PIXEL_FORMAT_BLOB, 640, 480, ANDROID_SCALER_AVAILABLE_STREAM_CONFIGURATIONS_OUTPUT,
            HAL_PIXEL_FORMAT_BLOB, 1280, 720, ANDROID_SCALER_AVAILABLE_STREAM_CONFIGURATIONS_OUTPUT,
    };
    m.update(ANDROID_SCALER_AVAILABLE_STREAM_CONFIGURATIONS, streamConfigs,
             sizeof(streamConfigs) / sizeof(streamConfigs[0]));

    const int64_t frameNs = 33333333LL;  // 30 fps
    const int64_t minDurations[] = {
            HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED, 640, 480, frameNs,
            HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED, 1280, 720, frameNs,
            HAL_PIXEL_FORMAT_YCbCr_420_888, 640, 480, frameNs,
            HAL_PIXEL_FORMAT_YCbCr_420_888, 1280, 720, frameNs,
            HAL_PIXEL_FORMAT_BLOB, 640, 480, frameNs,
            HAL_PIXEL_FORMAT_BLOB, 1280, 720, frameNs,
    };
    m.update(ANDROID_SCALER_AVAILABLE_MIN_FRAME_DURATIONS, minDurations,
             sizeof(minDurations) / sizeof(minDurations[0]));

    const int64_t stallDurations[] = {
            HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED, 640, 480, 0,
            HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED, 1280, 720, 0,
            HAL_PIXEL_FORMAT_YCbCr_420_888, 640, 480, 0,
            HAL_PIXEL_FORMAT_YCbCr_420_888, 1280, 720, 0,
            HAL_PIXEL_FORMAT_BLOB, 640, 480, 50000000LL,
            HAL_PIXEL_FORMAT_BLOB, 1280, 720, 50000000LL,
    };
    m.update(ANDROID_SCALER_AVAILABLE_STALL_DURATIONS, stallDurations,
             sizeof(stallDurations) / sizeof(stallDurations[0]));

    const int32_t reqKeys[] = {
            ANDROID_CONTROL_AE_ANTIBANDING_MODE,
            ANDROID_CONTROL_AE_EXPOSURE_COMPENSATION,
            ANDROID_CONTROL_AE_LOCK,
            ANDROID_CONTROL_AE_MODE,
            ANDROID_CONTROL_AE_PRECAPTURE_TRIGGER,
            ANDROID_CONTROL_AE_TARGET_FPS_RANGE,
            ANDROID_CONTROL_AF_MODE,
            ANDROID_CONTROL_AF_TRIGGER,
            ANDROID_CONTROL_AWB_LOCK,
            ANDROID_CONTROL_AWB_MODE,
            ANDROID_CONTROL_CAPTURE_INTENT,
            ANDROID_CONTROL_EFFECT_MODE,
            ANDROID_CONTROL_MODE,
            ANDROID_CONTROL_SCENE_MODE,
            ANDROID_CONTROL_VIDEO_STABILIZATION_MODE,
            ANDROID_FLASH_MODE,
            ANDROID_JPEG_ORIENTATION,
            ANDROID_JPEG_QUALITY,
            ANDROID_JPEG_THUMBNAIL_QUALITY,
            ANDROID_JPEG_THUMBNAIL_SIZE,
            ANDROID_NOISE_REDUCTION_MODE,
            ANDROID_SCALER_CROP_REGION,
            ANDROID_STATISTICS_FACE_DETECT_MODE,
    };
    m.update(ANDROID_REQUEST_AVAILABLE_REQUEST_KEYS, reqKeys, sizeof(reqKeys) / sizeof(reqKeys[0]));

    const int32_t resKeys[] = {
            ANDROID_CONTROL_AE_ANTIBANDING_MODE,
            ANDROID_CONTROL_AE_EXPOSURE_COMPENSATION,
            ANDROID_CONTROL_AE_LOCK,
            ANDROID_CONTROL_AE_MODE,
            ANDROID_CONTROL_AE_PRECAPTURE_TRIGGER,
            ANDROID_CONTROL_AE_STATE,
            ANDROID_CONTROL_AE_TARGET_FPS_RANGE,
            ANDROID_CONTROL_AF_MODE,
            ANDROID_CONTROL_AF_STATE,
            ANDROID_CONTROL_AF_TRIGGER,
            ANDROID_CONTROL_AWB_LOCK,
            ANDROID_CONTROL_AWB_MODE,
            ANDROID_CONTROL_AWB_STATE,
            ANDROID_CONTROL_CAPTURE_INTENT,
            ANDROID_CONTROL_EFFECT_MODE,
            ANDROID_CONTROL_MODE,
            ANDROID_CONTROL_SCENE_MODE,
            ANDROID_CONTROL_VIDEO_STABILIZATION_MODE,
            ANDROID_FLASH_MODE,
            ANDROID_FLASH_STATE,
            ANDROID_JPEG_ORIENTATION,
            ANDROID_JPEG_QUALITY,
            ANDROID_JPEG_THUMBNAIL_QUALITY,
            ANDROID_JPEG_THUMBNAIL_SIZE,
            ANDROID_LENS_FOCAL_LENGTH,
            ANDROID_LENS_STATE,
            ANDROID_NOISE_REDUCTION_MODE,
            ANDROID_REQUEST_PIPELINE_DEPTH,
            ANDROID_SCALER_CROP_REGION,
            ANDROID_SENSOR_TIMESTAMP,
            ANDROID_STATISTICS_FACE_DETECT_MODE,
            ANDROID_STATISTICS_SCENE_FLICKER,
    };
    m.update(ANDROID_REQUEST_AVAILABLE_RESULT_KEYS, resKeys, sizeof(resKeys) / sizeof(resKeys[0]));

    const int32_t charKeys[] = {
            ANDROID_COLOR_CORRECTION_AVAILABLE_ABERRATION_MODES,
            ANDROID_CONTROL_AE_AVAILABLE_ANTIBANDING_MODES,
            ANDROID_CONTROL_AE_AVAILABLE_MODES,
            ANDROID_CONTROL_AE_AVAILABLE_TARGET_FPS_RANGES,
            ANDROID_CONTROL_AE_COMPENSATION_RANGE,
            ANDROID_CONTROL_AE_COMPENSATION_STEP,
            ANDROID_CONTROL_AE_LOCK_AVAILABLE,
            ANDROID_CONTROL_AF_AVAILABLE_MODES,
            ANDROID_CONTROL_AVAILABLE_EFFECTS,
            ANDROID_CONTROL_AVAILABLE_MODES,
            ANDROID_CONTROL_AVAILABLE_SCENE_MODES,
            ANDROID_CONTROL_AVAILABLE_VIDEO_STABILIZATION_MODES,
            ANDROID_CONTROL_AWB_AVAILABLE_MODES,
            ANDROID_CONTROL_AWB_LOCK_AVAILABLE,
            ANDROID_CONTROL_MAX_REGIONS,
            ANDROID_EDGE_AVAILABLE_EDGE_MODES,
            ANDROID_FLASH_INFO_AVAILABLE,
            ANDROID_HOT_PIXEL_AVAILABLE_HOT_PIXEL_MODES,
            ANDROID_INFO_SUPPORTED_HARDWARE_LEVEL,
            ANDROID_JPEG_AVAILABLE_THUMBNAIL_SIZES,
            ANDROID_JPEG_MAX_SIZE,
            ANDROID_LENS_FACING,
            ANDROID_LENS_INFO_AVAILABLE_APERTURES,
            ANDROID_LENS_INFO_AVAILABLE_FOCAL_LENGTHS,
            ANDROID_LENS_INFO_AVAILABLE_OPTICAL_STABILIZATION,
            ANDROID_LENS_INFO_FOCUS_DISTANCE_CALIBRATION,
            ANDROID_LENS_INFO_MINIMUM_FOCUS_DISTANCE,
            ANDROID_NOISE_REDUCTION_AVAILABLE_NOISE_REDUCTION_MODES,
            ANDROID_REQUEST_AVAILABLE_CAPABILITIES,
            ANDROID_REQUEST_MAX_NUM_INPUT_STREAMS,
            ANDROID_REQUEST_MAX_NUM_OUTPUT_STREAMS,
            ANDROID_REQUEST_PARTIAL_RESULT_COUNT,
            ANDROID_REQUEST_PIPELINE_MAX_DEPTH,
            ANDROID_SCALER_AVAILABLE_MAX_DIGITAL_ZOOM,
            ANDROID_SCALER_AVAILABLE_MIN_FRAME_DURATIONS,
            ANDROID_SCALER_AVAILABLE_STALL_DURATIONS,
            ANDROID_SCALER_AVAILABLE_STREAM_CONFIGURATIONS,
            ANDROID_SCALER_CROPPING_TYPE,
            ANDROID_SENSOR_AVAILABLE_TEST_PATTERN_MODES,
            ANDROID_SENSOR_INFO_ACTIVE_ARRAY_SIZE,
            ANDROID_SENSOR_INFO_PHYSICAL_SIZE,
            ANDROID_SENSOR_INFO_PIXEL_ARRAY_SIZE,
            ANDROID_SENSOR_INFO_PRE_CORRECTION_ACTIVE_ARRAY_SIZE,
            ANDROID_SENSOR_INFO_TIMESTAMP_SOURCE,
            ANDROID_SENSOR_ORIENTATION,
            ANDROID_SHADING_AVAILABLE_MODES,
            ANDROID_STATISTICS_INFO_AVAILABLE_FACE_DETECT_MODES,
            ANDROID_STATISTICS_INFO_AVAILABLE_HOT_PIXEL_MAP_MODES,
            ANDROID_STATISTICS_INFO_AVAILABLE_LENS_SHADING_MAP_MODES,
            ANDROID_STATISTICS_INFO_MAX_FACE_COUNT,
            ANDROID_SYNC_MAX_LATENCY,
    };
    m.update(ANDROID_REQUEST_AVAILABLE_CHARACTERISTICS_KEYS, charKeys,
             sizeof(charKeys) / sizeof(charKeys[0]));

    return serializeHelperMetadata(m);
}

std::vector<uint8_t> buildTemplateRequest(RequestTemplate type) {
    HelperMetadata m;
    const uint8_t antibanding = ANDROID_CONTROL_AE_ANTIBANDING_MODE_AUTO;
    m.update(ANDROID_CONTROL_AE_ANTIBANDING_MODE, &antibanding, 1);
    const int32_t expComp = 0;
    m.update(ANDROID_CONTROL_AE_EXPOSURE_COMPENSATION, &expComp, 1);
    const uint8_t lockOff = ANDROID_CONTROL_AE_LOCK_OFF;
    m.update(ANDROID_CONTROL_AE_LOCK, &lockOff, 1);
    const uint8_t aeMode = ANDROID_CONTROL_AE_MODE_ON;
    m.update(ANDROID_CONTROL_AE_MODE, &aeMode, 1);
    const uint8_t aeTrigger = ANDROID_CONTROL_AE_PRECAPTURE_TRIGGER_IDLE;
    m.update(ANDROID_CONTROL_AE_PRECAPTURE_TRIGGER, &aeTrigger, 1);
    const int32_t fps[] = {15, 30};
    m.update(ANDROID_CONTROL_AE_TARGET_FPS_RANGE, fps, 2);
    const uint8_t afMode = ANDROID_CONTROL_AF_MODE_OFF;
    m.update(ANDROID_CONTROL_AF_MODE, &afMode, 1);
    const uint8_t afTrigger = ANDROID_CONTROL_AF_TRIGGER_IDLE;
    m.update(ANDROID_CONTROL_AF_TRIGGER, &afTrigger, 1);
    const uint8_t awbLockOff = ANDROID_CONTROL_AWB_LOCK_OFF;
    m.update(ANDROID_CONTROL_AWB_LOCK, &awbLockOff, 1);
    const uint8_t awbMode = ANDROID_CONTROL_AWB_MODE_AUTO;
    m.update(ANDROID_CONTROL_AWB_MODE, &awbMode, 1);

    uint8_t intent = ANDROID_CONTROL_CAPTURE_INTENT_PREVIEW;
    if (type == RequestTemplate::STILL_CAPTURE) {
        intent = ANDROID_CONTROL_CAPTURE_INTENT_STILL_CAPTURE;
    } else if (type == RequestTemplate::VIDEO_RECORD) {
        intent = ANDROID_CONTROL_CAPTURE_INTENT_VIDEO_RECORD;
    } else if (type == RequestTemplate::VIDEO_SNAPSHOT) {
        intent = ANDROID_CONTROL_CAPTURE_INTENT_VIDEO_SNAPSHOT;
    }
    m.update(ANDROID_CONTROL_CAPTURE_INTENT, &intent, 1);

    const uint8_t effectOff = ANDROID_CONTROL_EFFECT_MODE_OFF;
    m.update(ANDROID_CONTROL_EFFECT_MODE, &effectOff, 1);
    const uint8_t ctrlAuto = ANDROID_CONTROL_MODE_AUTO;
    m.update(ANDROID_CONTROL_MODE, &ctrlAuto, 1);
    const uint8_t sceneOff = ANDROID_CONTROL_SCENE_MODE_DISABLED;
    m.update(ANDROID_CONTROL_SCENE_MODE, &sceneOff, 1);
    const uint8_t stabOff = ANDROID_CONTROL_VIDEO_STABILIZATION_MODE_OFF;
    m.update(ANDROID_CONTROL_VIDEO_STABILIZATION_MODE, &stabOff, 1);
    const uint8_t flashOff = ANDROID_FLASH_MODE_OFF;
    m.update(ANDROID_FLASH_MODE, &flashOff, 1);
    const int32_t jpegOrient = 0;
    m.update(ANDROID_JPEG_ORIENTATION, &jpegOrient, 1);
    const uint8_t jpegQual = 88;
    m.update(ANDROID_JPEG_QUALITY, &jpegQual, 1);
    m.update(ANDROID_JPEG_THUMBNAIL_QUALITY, &jpegQual, 1);
    const int32_t thumbSize[] = {0, 0};
    m.update(ANDROID_JPEG_THUMBNAIL_SIZE, thumbSize, 2);
    const uint8_t nrOff = ANDROID_NOISE_REDUCTION_MODE_OFF;
    m.update(ANDROID_NOISE_REDUCTION_MODE, &nrOff, 1);
    const int32_t crop[] = {0, 0, 1280, 720};
    m.update(ANDROID_SCALER_CROP_REGION, crop, 4);
    const uint8_t faceOff = ANDROID_STATISTICS_FACE_DETECT_MODE_OFF;
    m.update(ANDROID_STATISTICS_FACE_DETECT_MODE, &faceOff, 1);

    return serializeHelperMetadata(m);
}

std::vector<uint8_t> buildResultMetadata(int64_t timestampNs) {
    HelperMetadata m;
    const uint8_t antibanding = ANDROID_CONTROL_AE_ANTIBANDING_MODE_AUTO;
    m.update(ANDROID_CONTROL_AE_ANTIBANDING_MODE, &antibanding, 1);
    const int32_t expComp = 0;
    m.update(ANDROID_CONTROL_AE_EXPOSURE_COMPENSATION, &expComp, 1);
    const uint8_t lockOff = ANDROID_CONTROL_AE_LOCK_OFF;
    m.update(ANDROID_CONTROL_AE_LOCK, &lockOff, 1);
    const uint8_t aeMode = ANDROID_CONTROL_AE_MODE_ON;
    m.update(ANDROID_CONTROL_AE_MODE, &aeMode, 1);
    const uint8_t aeTrigger = ANDROID_CONTROL_AE_PRECAPTURE_TRIGGER_IDLE;
    m.update(ANDROID_CONTROL_AE_PRECAPTURE_TRIGGER, &aeTrigger, 1);
    const uint8_t aeState = ANDROID_CONTROL_AE_STATE_CONVERGED;
    m.update(ANDROID_CONTROL_AE_STATE, &aeState, 1);
    const int32_t fps[] = {15, 30};
    m.update(ANDROID_CONTROL_AE_TARGET_FPS_RANGE, fps, 2);
    const uint8_t afMode = ANDROID_CONTROL_AF_MODE_OFF;
    m.update(ANDROID_CONTROL_AF_MODE, &afMode, 1);
    const uint8_t afState = ANDROID_CONTROL_AF_STATE_INACTIVE;
    m.update(ANDROID_CONTROL_AF_STATE, &afState, 1);
    const uint8_t afTrigger = ANDROID_CONTROL_AF_TRIGGER_IDLE;
    m.update(ANDROID_CONTROL_AF_TRIGGER, &afTrigger, 1);
    const uint8_t awbLockOff = ANDROID_CONTROL_AWB_LOCK_OFF;
    m.update(ANDROID_CONTROL_AWB_LOCK, &awbLockOff, 1);
    const uint8_t awbMode = ANDROID_CONTROL_AWB_MODE_AUTO;
    m.update(ANDROID_CONTROL_AWB_MODE, &awbMode, 1);
    const uint8_t awbState = ANDROID_CONTROL_AWB_STATE_CONVERGED;
    m.update(ANDROID_CONTROL_AWB_STATE, &awbState, 1);
    const uint8_t intent = ANDROID_CONTROL_CAPTURE_INTENT_PREVIEW;
    m.update(ANDROID_CONTROL_CAPTURE_INTENT, &intent, 1);
    const uint8_t effectOff = ANDROID_CONTROL_EFFECT_MODE_OFF;
    m.update(ANDROID_CONTROL_EFFECT_MODE, &effectOff, 1);
    const uint8_t ctrlAuto = ANDROID_CONTROL_MODE_AUTO;
    m.update(ANDROID_CONTROL_MODE, &ctrlAuto, 1);
    const uint8_t sceneOff = ANDROID_CONTROL_SCENE_MODE_DISABLED;
    m.update(ANDROID_CONTROL_SCENE_MODE, &sceneOff, 1);
    const uint8_t stabOff = ANDROID_CONTROL_VIDEO_STABILIZATION_MODE_OFF;
    m.update(ANDROID_CONTROL_VIDEO_STABILIZATION_MODE, &stabOff, 1);
    const uint8_t flashOff = ANDROID_FLASH_MODE_OFF;
    m.update(ANDROID_FLASH_MODE, &flashOff, 1);
    const uint8_t flashState = ANDROID_FLASH_STATE_UNAVAILABLE;
    m.update(ANDROID_FLASH_STATE, &flashState, 1);
    const int32_t jpegOrient = 0;
    m.update(ANDROID_JPEG_ORIENTATION, &jpegOrient, 1);
    const uint8_t jpegQual = 88;
    m.update(ANDROID_JPEG_QUALITY, &jpegQual, 1);
    m.update(ANDROID_JPEG_THUMBNAIL_QUALITY, &jpegQual, 1);
    const int32_t thumbSize[] = {0, 0};
    m.update(ANDROID_JPEG_THUMBNAIL_SIZE, thumbSize, 2);
    const float focal = 3.5f;
    m.update(ANDROID_LENS_FOCAL_LENGTH, &focal, 1);
    const uint8_t lensState = ANDROID_LENS_STATE_STATIONARY;
    m.update(ANDROID_LENS_STATE, &lensState, 1);
    const uint8_t nrOff = ANDROID_NOISE_REDUCTION_MODE_OFF;
    m.update(ANDROID_NOISE_REDUCTION_MODE, &nrOff, 1);
    const uint8_t depth = 2;
    m.update(ANDROID_REQUEST_PIPELINE_DEPTH, &depth, 1);
    const int32_t crop[] = {0, 0, 1280, 720};
    m.update(ANDROID_SCALER_CROP_REGION, crop, 4);
    m.update(ANDROID_SENSOR_TIMESTAMP, &timestampNs, 1);
    const uint8_t faceOff = ANDROID_STATISTICS_FACE_DETECT_MODE_OFF;
    m.update(ANDROID_STATISTICS_FACE_DETECT_MODE, &faceOff, 1);
    const uint8_t flicker = ANDROID_STATISTICS_SCENE_FLICKER_NONE;
    m.update(ANDROID_STATISTICS_SCENE_FLICKER, &flicker, 1);
    return serializeHelperMetadata(m);
}

}  // namespace

// ======================== WsaCameraDeviceSession ========================

WsaCameraDeviceSession::WsaCameraDeviceSession(
        const std::shared_ptr<ICameraDeviceCallback>& callback)
    : mCallback(callback) {
    mReqQueue = std::make_unique<::android::AidlMessageQueue<int8_t, SynchronizedReadWrite>>(
            kMetadataQueueSize, false);
    mResQueue = std::make_unique<::android::AidlMessageQueue<int8_t, SynchronizedReadWrite>>(
            kMetadataQueueSize, false);
    mWorkerThread = std::thread(&WsaCameraDeviceSession::workerLoop, this);
}

WsaCameraDeviceSession::~WsaCameraDeviceSession() {
    close();
}

void WsaCameraDeviceSession::workerLoop() {
    while (true) {
        PendingRequest req;
        bool flushed = false;
        {
            std::unique_lock<std::mutex> lk(mWorkLock);
            mWorkCv.wait(lk, [&]() { return mStopWorker || !mPendingRequests.empty(); });
            if (mPendingRequests.empty()) {
                if (mStopWorker) break;
                continue;
            }
            req = std::move(mPendingRequests.front());
            mPendingRequests.pop_front();
            flushed = mStopWorker || mFlushing;
        }
        completeRequest(req, flushed);
    }
}

void WsaCameraDeviceSession::completeRequest(PendingRequest& req, bool flushed) {
    std::unique_lock<std::mutex> lk(mLock);
    auto cb = mCallback;
    if (mClosed || !cb) {
        for (auto& ob : req.outputs) {
            if (ob.acquireFenceFd >= 0) {
                ::close(ob.acquireFenceFd);
                ob.acquireFenceFd = -1;
            }
        }
        return;
    }

    auto emitRequestError = [&]() {
        NotifyMsg errNotify{};
        ErrorMsg errMsg{};
        errMsg.frameNumber = req.frameNumber;
        errMsg.errorStreamId = -1;
        errMsg.errorCode = ErrorCode::ERROR_REQUEST;
        errNotify.set<NotifyMsg::Tag::error>(errMsg);
        cb->notify({errNotify});

        CaptureResult res{};
        res.frameNumber = req.frameNumber;
        res.partialResult = 0;
        res.inputBuffer.streamId = -1;
        res.inputBuffer.bufferId = 0;
        for (auto& ob : req.outputs) {
            if (ob.acquireFenceFd >= 0) {
                ::close(ob.acquireFenceFd);
                ob.acquireFenceFd = -1;
            }
            StreamBuffer outBuf{};
            outBuf.streamId = ob.streamId;
            outBuf.bufferId = ob.bufferId;
            outBuf.status = BufferStatus::ERROR;
            res.outputBuffers.push_back(std::move(outBuf));
        }
        std::vector<CaptureResult> results;
        results.push_back(std::move(res));
        cb->processCaptureResult(results);
    };

    if (flushed || mFlushing.load(std::memory_order_acquire)) {
        emitRequestError();
        return;
    }

    uint32_t targetW = 640, targetH = 480;
    for (const auto& [sid, cs] : mStreams) {
        targetW = std::max(targetW, cs.width);
        targetH = std::max(targetH, cs.height);
    }

    uint32_t frameW = targetW, frameH = targetH;
    uint16_t frameFlags = 0;
    bool haveFrame = ensureHostStreamLocked(targetW, targetH) &&
                     grabHostFrameLocked(mFrameNv12, frameW, frameH, frameFlags);

    if (!haveFrame) {
        // Pace failed capture requests to ~30 fps (immediately interruptible on flush/close)
        // and emit a Camera3 ERROR_REQUEST without a bogus Shutter notification.
        lk.unlock();
        {
            std::unique_lock<std::mutex> wlk(mWorkLock);
            mWorkCv.wait_for(
                    wlk,
                    std::chrono::milliseconds(33),
                    [&]() { return mStopWorker || mFlushing.load(std::memory_order_acquire); });
        }
        lk.lock();
        cb = mCallback;
        if (mClosed || !cb) {
            for (auto& ob : req.outputs) {
                if (ob.acquireFenceFd >= 0) {
                    ::close(ob.acquireFenceFd);
                    ob.acquireFenceFd = -1;
                }
            }
            return;
        }
        emitRequestError();
        return;
    }

    const int64_t tsNs = systemTime(SYSTEM_TIME_MONOTONIC);

    // 1. Shutter notification (only when a valid frame was acquired)
    NotifyMsg shutterMsg{};
    ShutterMsg shutter{};
    shutter.frameNumber = req.frameNumber;
    shutter.timestamp = tsNs;
    shutterMsg.set<NotifyMsg::Tag::shutter>(shutter);
    cb->notify({shutterMsg});

    // 2. Fill each requested output buffer
    CaptureResult res{};
    res.frameNumber = req.frameNumber;
    res.partialResult = 1;
    res.inputBuffer.streamId = -1;  // NO_STREAM (critical: default 0 breaks cameraserver!)
    res.inputBuffer.bufferId = 0;

    const auto resMetaBytes = buildResultMetadata(tsNs);
    if (!resMetaBytes.empty() && mResQueue->availableToWrite() >= resMetaBytes.size() &&
        mResQueue->write(reinterpret_cast<const int8_t*>(resMetaBytes.data()),
                         resMetaBytes.size())) {
        res.fmqResultSize = static_cast<int64_t>(resMetaBytes.size());
    } else {
        res.result.metadata.assign(resMetaBytes.begin(), resMetaBytes.end());
    }

    auto& mapper = GraphicBufferMapper::get();
    std::vector<uint8_t> scaledNv12;
    for (auto& ob : req.outputs) {
        if (ob.acquireFenceFd >= 0) {
            sync_wait(ob.acquireFenceFd, 1000);
            ::close(ob.acquireFenceFd);
            ob.acquireFenceFd = -1;
        }

        StreamBuffer outBuf{};
        outBuf.streamId = ob.streamId;
        outBuf.bufferId = ob.bufferId;
        outBuf.status = BufferStatus::ERROR;

        auto stIt = mStreams.find(ob.streamId);
        if (haveFrame && ob.handle && stIt != mStreams.end()) {
            const ConfiguredStream& cs = stIt->second;
            scaleNv12(mFrameNv12.data(), frameW, frameH, cs.width, cs.height, scaledNv12);

            if (cs.format == HAL_PIXEL_FORMAT_YCbCr_420_888) {
                android_ycbcr ycbcr{};
                const Rect bounds(static_cast<int32_t>(cs.width), static_cast<int32_t>(cs.height));
                if (mapper.lockYCbCr(ob.handle, GRALLOC_USAGE_SW_WRITE_OFTEN, bounds, &ycbcr) == OK &&
                    ycbcr.y && ycbcr.cb && ycbcr.cr) {
                    const uint8_t* srcY = scaledNv12.data();
                    const uint8_t* srcUV = scaledNv12.data() + static_cast<size_t>(cs.width) * cs.height;
                    uint8_t* dstY = static_cast<uint8_t*>(ycbcr.y);
                    uint8_t* dstCb = static_cast<uint8_t*>(ycbcr.cb);
                    uint8_t* dstCr = static_cast<uint8_t*>(ycbcr.cr);
                    for (uint32_t r = 0; r < cs.height; ++r) {
                        std::memcpy(dstY + r * ycbcr.ystride,
                                    srcY + static_cast<size_t>(r) * cs.width, cs.width);
                    }
                    const uint32_t chW = cs.width / 2;
                    const uint32_t chH = cs.height / 2;
                    if (ycbcr.chroma_step == 2 && dstCr == dstCb + 1) {
                        for (uint32_t r = 0; r < chH; ++r) {
                            std::memcpy(dstCb + r * ycbcr.cstride,
                                        srcUV + static_cast<size_t>(r) * cs.width, cs.width);
                        }
                    } else if (ycbcr.chroma_step == 1) {
                        libyuv::SplitUVPlane(
                                srcUV, static_cast<int>(cs.width),
                                dstCb, static_cast<int>(ycbcr.cstride),
                                dstCr, static_cast<int>(ycbcr.cstride),
                                static_cast<int>(chW), static_cast<int>(chH));
                    } else {
                        for (uint32_t r = 0; r < chH; ++r) {
                            const uint8_t* sRow = srcUV + static_cast<size_t>(r) * cs.width;
                            uint8_t* cbRow = dstCb + r * ycbcr.cstride;
                            uint8_t* crRow = dstCr + r * ycbcr.cstride;
                            for (uint32_t c = 0; c < chW; ++c) {
                                cbRow[c * ycbcr.chroma_step] = sRow[c * 2];
                                crRow[c * ycbcr.chroma_step] = sRow[c * 2 + 1];
                            }
                        }
                    }
                    mapper.unlock(ob.handle);
                    outBuf.status = BufferStatus::OK;
                }
            } else if (cs.format == HAL_PIXEL_FORMAT_BLOB) {
                uint64_t grallocW = 0;
                uint32_t blobCap = (cs.bufferSize > sizeof(CameraBlob))
                        ? cs.bufferSize
                        : static_cast<uint32_t>(kMaxJpegSize);
                if (mapper.getWidth(ob.handle, &grallocW) == OK &&
                    grallocW > sizeof(CameraBlob) && grallocW <= 16ULL * 1024ULL * 1024ULL) {
                    blobCap = static_cast<uint32_t>(grallocW);
                }
                void* ptr = nullptr;
                const Rect bounds(static_cast<int32_t>(blobCap), 1);
                if (mapper.lock(ob.handle, GRALLOC_USAGE_SW_WRITE_OFTEN, bounds, &ptr) == OK && ptr) {
                    size_t jpegSz = 0;
                    if (encodeNv12ToJpeg(
                            scaledNv12.data(), cs.width, cs.height,
                            static_cast<uint8_t*>(ptr),
                            static_cast<size_t>(blobCap),
                            jpegSz)) {
                        outBuf.status = BufferStatus::OK;
                    }
                    mapper.unlock(ob.handle);
                } else {
                    ALOGE("BLOB mapper.lock failed stream=%d blobCap=%u", ob.streamId, blobCap);
                }
            }
        }

        res.outputBuffers.push_back(std::move(outBuf));
    }

    std::vector<CaptureResult> results;
    results.push_back(std::move(res));
    cb->processCaptureResult(results);
}

void WsaCameraDeviceSession::clearBufferCacheLocked() {
    auto& mapper = GraphicBufferMapper::get();
    for (auto& [sid, bufMap] : mBufCache) {
        for (auto& [bid, handle] : bufMap) {
            if (handle) {
                mapper.freeBuffer(handle);
            }
        }
    }
    mBufCache.clear();
}

buffer_handle_t WsaCameraDeviceSession::importOrLookupBufferLocked(
        int32_t streamId, int64_t bufferId, const native_handle_t* rawHandle) {
    if (bufferId == 0) {
        return nullptr;
    }
    auto& streamMap = mBufCache[streamId];
    auto it = streamMap.find(bufferId);
    if (it != streamMap.end()) {
        return it->second;
    }
    if (!rawHandle) {
        return nullptr;
    }
    auto stIt = mStreams.find(streamId);
    if (stIt == mStreams.end()) {
        return nullptr;
    }
    const auto& cs = stIt->second;
    buffer_handle_t imported = nullptr;
    uint32_t w = cs.width;
    uint32_t h = cs.height;
    uint32_t stride = cs.width;
    if (cs.format == HAL_PIXEL_FORMAT_BLOB) {
        w = static_cast<uint32_t>(kMaxJpegSize);
        h = 1;
        stride = w;
    }
    status_t err = GraphicBufferMapper::get().importBufferNoValidate(rawHandle, &imported);
    if (err != OK || !imported) {
        ALOGE("importBufferNoValidate failed stream=%d err=%d (w=%u h=%u stride=%u)",
              streamId, err, w, h, stride);
        return nullptr;
    }
    streamMap[bufferId] = imported;
    return imported;
}

bool WsaCameraDeviceSession::ensureHostStreamLocked(uint32_t reqW, uint32_t reqH) {
    if (mSockFd >= 0 && mHostW == reqW && mHostH == reqH) {
        return true;
    }
    const auto now = std::chrono::steady_clock::now();
    if (mNextConnectRetry != std::chrono::steady_clock::time_point{} && now < mNextConnectRetry) {
        return false;
    }
    stopHostStreamLocked();
    auto failWithBackoff = [this]() -> bool {
        mNextConnectRetry = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
        return false;
    };

    int fd = ::socket(AF_VSOCK, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        ALOGE("socket(AF_VSOCK) failed errno=%d", errno);
        return failWithBackoff();
    }
    uint64_t bufSz = kVsockBufSize;
    ::setsockopt(fd, AF_VSOCK, SO_VM_SOCKETS_BUFFER_SIZE, &bufSz, sizeof(bufSz));
    struct timeval tv{};
    tv.tv_sec = 5;
    tv.tv_usec = 0;
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    struct sockaddr_vm addr{};
    addr.svm_family = AF_VSOCK;
    addr.svm_cid = VMADDR_CID_HOST;
    addr.svm_port = ::wsa::camera::kCameraVsockPort;
    if (::connect(fd, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) != 0) {
        ALOGE("connect(AF_VSOCK port=%u) failed errno=%d",
              ::wsa::camera::kCameraVsockPort, errno);
        ::close(fd);
        return failWithBackoff();
    }

    ::wsa::camera::WsaCameraMsgHeader req{};
    req.magic = ::wsa::camera::kCameraMagic;
    req.cmd = ::wsa::camera::kCamCmdStart;
    req.width = reqW;
    req.height = reqH;
    req.frameSeq = 30;
    if (!sockWriteAll(fd, &req, sizeof(req))) {
        ::close(fd);
        return failWithBackoff();
    }

    ::wsa::camera::WsaCameraMsgHeader resp{};
    if (!sockReadAll(fd, &resp, sizeof(resp)) || resp.magic != ::wsa::camera::kCameraMagic) {
        ::close(fd);
        return failWithBackoff();
    }
    if (resp.payloadLen > 0) {
        std::vector<uint8_t> skip(std::min<uint32_t>(resp.payloadLen, 65536u));
        (void)sockReadAll(fd, skip.data(), skip.size());
    }
    if (resp.cmd != ::wsa::camera::kCamRespStarted) {
        ALOGE("host camera START rejected cmd=0x%x (retry backoff 500ms)", resp.cmd);
        ::close(fd);
        return failWithBackoff();
    }

    mSockFd = fd;
    mHostW = resp.width;
    mHostH = resp.height;
    mNextConnectRetry = std::chrono::steady_clock::time_point{};
    ALOGI("Connected to host Windows camera bridge: %ux%u flags=0x%x",
          mHostW, mHostH, resp.flags);
    return true;
}

void WsaCameraDeviceSession::stopHostStreamLocked() {
    if (mSockFd >= 0) {
        ::wsa::camera::WsaCameraMsgHeader req{};
        req.magic = ::wsa::camera::kCameraMagic;
        req.cmd = ::wsa::camera::kCamCmdStop;
        if (sockWriteAll(mSockFd, &req, sizeof(req))) {
            ::wsa::camera::WsaCameraMsgHeader resp{};
            (void)sockReadAll(mSockFd, &resp, sizeof(resp));
        }
        ::close(mSockFd);
        mSockFd = -1;
    }
    mHostW = 0;
    mHostH = 0;
}

bool WsaCameraDeviceSession::grabHostFrameLocked(
        std::vector<uint8_t>& nv12Out,
        uint32_t& wOut,
        uint32_t& hOut,
        uint16_t& flagsOut) {
    if (mSockFd < 0) {
        return false;
    }
    ::wsa::camera::WsaCameraMsgHeader req{};
    req.magic = ::wsa::camera::kCameraMagic;
    req.cmd = ::wsa::camera::kCamCmdGrab;
    if (!sockWriteAll(mSockFd, &req, sizeof(req))) {
        stopHostStreamLocked();
        mNextConnectRetry = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
        return false;
    }
    ::wsa::camera::WsaCameraMsgHeader resp{};
    if (!sockReadAll(mSockFd, &resp, sizeof(resp)) ||
        resp.magic != ::wsa::camera::kCameraMagic ||
        resp.payloadLen > ::wsa::camera::kMaxCamFrameBytes) {
        stopHostStreamLocked();
        mNextConnectRetry = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
        return false;
    }
    nv12Out.resize(resp.payloadLen);
    if (resp.payloadLen > 0 && !sockReadAll(mSockFd, nv12Out.data(), resp.payloadLen)) {
        stopHostStreamLocked();
        mNextConnectRetry = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
        return false;
    }
    if (resp.cmd != ::wsa::camera::kCamRespFrame) {
        ALOGE("host camera GRAB failed cmd=0x%x (retry backoff 500ms)", resp.cmd);
        stopHostStreamLocked();
        mNextConnectRetry = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
        return false;
    }
    wOut = resp.width;
    hOut = resp.height;
    flagsOut = resp.flags;
    return true;
}

ScopedAStatus WsaCameraDeviceSession::close() {
    {
        std::lock_guard<std::mutex> wlk(mWorkLock);
        mStopWorker = true;
        mFlushing = true;
    }
    mWorkCv.notify_all();
    if (mWorkerThread.joinable()) {
        mWorkerThread.join();
    }
    std::lock_guard<std::mutex> lk(mLock);
    if (!mClosed) {
        mClosed = true;
        stopHostStreamLocked();
        clearBufferCacheLocked();
        mStreams.clear();
        mCallback.reset();
    }
    return ScopedAStatus::ok();
}

ScopedAStatus WsaCameraDeviceSession::configureStreams(
        const StreamConfiguration& in_requestedConfiguration,
        std::vector<HalStream>* _aidl_return) {
    (void)flush();
    std::lock_guard<std::mutex> lk(mLock);
    if (mClosed) return fromStatus(Status::INTERNAL_ERROR);
    if (in_requestedConfiguration.streams.empty()) {
        return fromStatus(Status::ILLEGAL_ARGUMENT);
    }

    stopHostStreamLocked();
    mNextConnectRetry = std::chrono::steady_clock::time_point{};
    clearBufferCacheLocked();
    mStreams.clear();
    _aidl_return->clear();

    uint32_t maxW = 640;
    uint32_t maxH = 480;
    for (const Stream& s : in_requestedConfiguration.streams) {
        if (s.streamType != StreamType::OUTPUT) {
            return fromStatus(Status::ILLEGAL_ARGUMENT);
        }
        if (s.width <= 0 || s.height <= 0 || s.width > 1920 || s.height > 1080) {
            return fromStatus(Status::ILLEGAL_ARGUMENT);
        }
        maxW = std::max(maxW, static_cast<uint32_t>(s.width));
        maxH = std::max(maxH, static_cast<uint32_t>(s.height));

        HalStream hs{};
        hs.id = s.id;
        hs.maxBuffers = 4;
        hs.producerUsage = BufferUsage::CPU_WRITE_OFTEN;
        hs.consumerUsage = static_cast<BufferUsage>(0);
        hs.overrideDataSpace = s.dataSpace;

        int32_t halFmt = static_cast<int32_t>(s.format);
        if (s.format == PixelFormat::BLOB) {
            hs.overrideFormat = PixelFormat::BLOB;
            halFmt = HAL_PIXEL_FORMAT_BLOB;
            hs.overrideDataSpace = Dataspace::JFIF;
        } else {
            hs.overrideFormat = PixelFormat::YCBCR_420_888;
            halFmt = HAL_PIXEL_FORMAT_YCbCr_420_888;
        }
        _aidl_return->push_back(hs);

        ConfiguredStream cs{};
        cs.id = s.id;
        cs.width = static_cast<uint32_t>(s.width);
        cs.height = static_cast<uint32_t>(s.height);
        cs.format = halFmt;
        cs.maxBuffers = static_cast<uint32_t>(hs.maxBuffers);
        cs.bufferSize = (s.bufferSize > 0) ? static_cast<uint32_t>(s.bufferSize) : 0u;
        mStreams[s.id] = cs;
    }

    if (!ensureHostStreamLocked(maxW, maxH)) {
        ALOGW("configureStreams: host camera stream not immediately ready; will retry on capture");
    }
    return ScopedAStatus::ok();
}

ScopedAStatus WsaCameraDeviceSession::constructDefaultRequestSettings(
        RequestTemplate in_type,
        CameraMetadata* _aidl_return) {
    auto bytes = buildTemplateRequest(in_type);
    _aidl_return->metadata.assign(bytes.begin(), bytes.end());
    return ScopedAStatus::ok();
}

ScopedAStatus WsaCameraDeviceSession::flush() {
    {
        std::lock_guard<std::mutex> wlk(mWorkLock);
        mFlushing = true;
    }
    mWorkCv.notify_all();
    // Wait until any queued requests have been drained by the worker thread.
    while (true) {
        {
            std::lock_guard<std::mutex> wlk(mWorkLock);
            if (mPendingRequests.empty()) {
                break;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    std::lock_guard<std::mutex> lk(mLock);
    {
        std::lock_guard<std::mutex> wlk(mWorkLock);
        mFlushing = false;
    }
    return mClosed ? fromStatus(Status::INTERNAL_ERROR) : ScopedAStatus::ok();
}

ScopedAStatus WsaCameraDeviceSession::getCaptureRequestMetadataQueue(
        MQDescriptor<int8_t, SynchronizedReadWrite>* _aidl_return) {
    *_aidl_return = mReqQueue->dupeDesc();
    return ScopedAStatus::ok();
}

ScopedAStatus WsaCameraDeviceSession::getCaptureResultMetadataQueue(
        MQDescriptor<int8_t, SynchronizedReadWrite>* _aidl_return) {
    *_aidl_return = mResQueue->dupeDesc();
    return ScopedAStatus::ok();
}

ScopedAStatus WsaCameraDeviceSession::isReconfigurationRequired(
        const CameraMetadata& /*old*/,
        const CameraMetadata& /*next*/,
        bool* _aidl_return) {
    *_aidl_return = false;
    return ScopedAStatus::ok();
}

ScopedAStatus WsaCameraDeviceSession::processCaptureRequest(
        const std::vector<CaptureRequest>& in_requests,
        const std::vector<BufferCache>& in_cachesToRemove,
        int32_t* _aidl_return) {
    std::vector<PendingRequest> batch;
    batch.reserve(in_requests.size());

    {
        std::lock_guard<std::mutex> lk(mLock);
        if (mClosed || !mCallback) {
            *_aidl_return = 0;
            return fromStatus(Status::INTERNAL_ERROR);
        }

        // Evict removed buffers from cache
        auto& mapper = GraphicBufferMapper::get();
        for (const auto& bc : in_cachesToRemove) {
            auto sIt = mBufCache.find(bc.streamId);
            if (sIt != mBufCache.end()) {
                auto bIt = sIt->second.find(bc.bufferId);
                if (bIt != sIt->second.end()) {
                    if (bIt->second) mapper.freeBuffer(bIt->second);
                    sIt->second.erase(bIt);
                }
            }
        }

        for (const CaptureRequest& req : in_requests) {
            if (req.fmqSettingsSize > 0) {
                mLastSettings.resize(static_cast<size_t>(req.fmqSettingsSize));
                mReqQueue->read(reinterpret_cast<int8_t*>(mLastSettings.data()),
                                static_cast<size_t>(req.fmqSettingsSize));
            } else if (!req.settings.metadata.empty()) {
                mLastSettings.assign(req.settings.metadata.begin(), req.settings.metadata.end());
            }

            PendingRequest pr{};
            pr.frameNumber = req.frameNumber;
            pr.outputs.reserve(req.outputBuffers.size());
            for (const StreamBuffer& inBuf : req.outputBuffers) {
                PendingBuffer pb{};
                pb.streamId = inBuf.streamId;
                pb.bufferId = inBuf.bufferId;
                if (!inBuf.acquireFence.fds.empty()) {
                    int rawFd = inBuf.acquireFence.fds[0].get();
                    if (rawFd >= 0) {
                        pb.acquireFenceFd = ::dup(rawFd);
                    }
                }
                native_handle_t* tmpNative = nullptr;
                if (!inBuf.buffer.fds.empty() || !inBuf.buffer.ints.empty()) {
                    tmpNative = ::android::makeFromAidl(inBuf.buffer);
                }
                pb.handle = importOrLookupBufferLocked(
                        inBuf.streamId, inBuf.bufferId, tmpNative);
                if (tmpNative) {
                    native_handle_delete(tmpNative);
                }
                pr.outputs.push_back(pb);
            }
            batch.push_back(std::move(pr));
        }
    }

    const int32_t processed = static_cast<int32_t>(batch.size());
    {
        std::lock_guard<std::mutex> wlk(mWorkLock);
        for (auto& pr : batch) {
            mPendingRequests.push_back(std::move(pr));
        }
    }
    mWorkCv.notify_one();

    *_aidl_return = processed;
    return ScopedAStatus::ok();
}

ScopedAStatus WsaCameraDeviceSession::signalStreamFlush(
        const std::vector<int32_t>& /*in_streamIds*/,
        int32_t /*in_streamConfigCounter*/) {
    return ScopedAStatus::ok();
}

ScopedAStatus WsaCameraDeviceSession::switchToOffline(
        const std::vector<int32_t>& /*in_streamsToKeep*/,
        CameraOfflineSessionInfo* /*out_offlineSessionInfo*/,
        std::shared_ptr<ICameraOfflineSession>* _aidl_return) {
    *_aidl_return = nullptr;
    return fromStatus(Status::OPERATION_NOT_SUPPORTED);
}

ScopedAStatus WsaCameraDeviceSession::repeatingRequestEnd(
        int32_t /*in_frameNumber*/,
        const std::vector<int32_t>& /*in_streamIds*/) {
    return ScopedAStatus::ok();
}

// ======================== WsaCameraDevice ========================

WsaCameraDevice::WsaCameraDevice() : mCharsBytes(buildStaticCharacteristics()) {}

ScopedAStatus WsaCameraDevice::getCameraCharacteristics(CameraMetadata* _aidl_return) {
    _aidl_return->metadata.assign(mCharsBytes.begin(), mCharsBytes.end());
    return ScopedAStatus::ok();
}

ScopedAStatus WsaCameraDevice::getPhysicalCameraCharacteristics(
        const std::string& /*in_physicalCameraId*/,
        CameraMetadata* /*_aidl_return*/) {
    return fromStatus(Status::ILLEGAL_ARGUMENT);
}

ScopedAStatus WsaCameraDevice::getResourceCost(CameraResourceCost* _aidl_return) {
    _aidl_return->resourceCost = 100;
    _aidl_return->conflictingDevices.clear();
    return ScopedAStatus::ok();
}

ScopedAStatus WsaCameraDevice::isStreamCombinationSupported(
        const StreamConfiguration& in_streams,
        bool* _aidl_return) {
    *_aidl_return = !in_streams.streams.empty() && in_streams.streams.size() <= 3;
    return ScopedAStatus::ok();
}

ScopedAStatus WsaCameraDevice::open(
        const std::shared_ptr<ICameraDeviceCallback>& in_callback,
        std::shared_ptr<ICameraDeviceSession>* _aidl_return) {
    if (!in_callback) {
        return fromStatus(Status::ILLEGAL_ARGUMENT);
    }
    *_aidl_return = ::ndk::SharedRefBase::make<WsaCameraDeviceSession>(in_callback);
    return ScopedAStatus::ok();
}

ScopedAStatus WsaCameraDevice::openInjectionSession(
        const std::shared_ptr<ICameraDeviceCallback>& /*in_callback*/,
        std::shared_ptr<ICameraInjectionSession>* _aidl_return) {
    *_aidl_return = nullptr;
    return fromStatus(Status::OPERATION_NOT_SUPPORTED);
}

ScopedAStatus WsaCameraDevice::setTorchMode(bool /*in_on*/) {
    return fromStatus(Status::OPERATION_NOT_SUPPORTED);
}

ScopedAStatus WsaCameraDevice::turnOnTorchWithStrengthLevel(int32_t /*in_torchStrength*/) {
    return fromStatus(Status::OPERATION_NOT_SUPPORTED);
}

ScopedAStatus WsaCameraDevice::getTorchStrengthLevel(int32_t* /*_aidl_return*/) {
    return fromStatus(Status::OPERATION_NOT_SUPPORTED);
}

// ======================== WsaCameraProvider ========================

ScopedAStatus WsaCameraProvider::setCallback(
        const std::shared_ptr<ICameraProviderCallback>& in_callback) {
    std::lock_guard<std::mutex> lk(mLock);
    mCallback = in_callback;
    if (mCallback) {
        mCallback->cameraDeviceStatusChange(kCameraDeviceName, CameraDeviceStatus::PRESENT);
    }
    return ScopedAStatus::ok();
}

ScopedAStatus WsaCameraProvider::getVendorTags(std::vector<VendorTagSection>* _aidl_return) {
    _aidl_return->clear();
    return ScopedAStatus::ok();
}

ScopedAStatus WsaCameraProvider::getCameraIdList(std::vector<std::string>* _aidl_return) {
    _aidl_return->clear();
    _aidl_return->push_back(kCameraDeviceName);
    return ScopedAStatus::ok();
}

ScopedAStatus WsaCameraProvider::getCameraDeviceInterface(
        const std::string& in_cameraDeviceName,
        std::shared_ptr<ICameraDevice>* _aidl_return) {
    if (in_cameraDeviceName != kCameraDeviceName) {
        *_aidl_return = nullptr;
        return fromStatus(Status::ILLEGAL_ARGUMENT);
    }
    *_aidl_return = ::ndk::SharedRefBase::make<WsaCameraDevice>();
    return ScopedAStatus::ok();
}

ScopedAStatus WsaCameraProvider::notifyDeviceStateChange(int64_t /*in_deviceState*/) {
    return ScopedAStatus::ok();
}

ScopedAStatus WsaCameraProvider::getConcurrentCameraIds(
        std::vector<ConcurrentCameraIdCombination>* _aidl_return) {
    _aidl_return->clear();
    return ScopedAStatus::ok();
}

ScopedAStatus WsaCameraProvider::isConcurrentStreamCombinationSupported(
        const std::vector<CameraIdAndStreamCombination>& /*in_configs*/,
        bool* _aidl_return) {
    *_aidl_return = false;
    return ScopedAStatus::ok();
}

}  // namespace android::wsa::camera
