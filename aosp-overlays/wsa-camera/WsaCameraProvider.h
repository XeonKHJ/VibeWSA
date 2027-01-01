#pragma once

#include <aidl/android/hardware/camera/common/CameraDeviceStatus.h>
#include <aidl/android/hardware/camera/common/CameraResourceCost.h>
#include <aidl/android/hardware/camera/common/Status.h>
#include <aidl/android/hardware/camera/common/VendorTagSection.h>
#include <aidl/android/hardware/camera/device/BnCameraDevice.h>
#include <aidl/android/hardware/camera/device/BnCameraDeviceSession.h>
#include <aidl/android/hardware/camera/device/ICameraDeviceCallback.h>
#include <aidl/android/hardware/camera/provider/BnCameraProvider.h>
#include <aidl/android/hardware/camera/provider/ICameraProviderCallback.h>
#include <fmq/AidlMessageQueue.h>
#include <hardware/gralloc.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace android::wsa::camera {

using ::aidl::android::hardware::camera::common::CameraResourceCost;
using ::aidl::android::hardware::camera::common::Status;
using ::aidl::android::hardware::camera::common::VendorTagSection;
using ::aidl::android::hardware::camera::device::BnCameraDevice;
using ::aidl::android::hardware::camera::device::BnCameraDeviceSession;
using ::aidl::android::hardware::camera::device::BufferCache;
using ::aidl::android::hardware::camera::device::CameraMetadata;
using ::aidl::android::hardware::camera::device::CameraOfflineSessionInfo;
using ::aidl::android::hardware::camera::device::CaptureRequest;
using ::aidl::android::hardware::camera::device::HalStream;
using ::aidl::android::hardware::camera::device::ICameraDevice;
using ::aidl::android::hardware::camera::device::ICameraDeviceCallback;
using ::aidl::android::hardware::camera::device::ICameraDeviceSession;
using ::aidl::android::hardware::camera::device::ICameraInjectionSession;
using ::aidl::android::hardware::camera::device::ICameraOfflineSession;
using ::aidl::android::hardware::camera::device::RequestTemplate;
using ::aidl::android::hardware::camera::device::Stream;
using ::aidl::android::hardware::camera::device::StreamConfiguration;
using ::aidl::android::hardware::camera::provider::BnCameraProvider;
using ::aidl::android::hardware::camera::provider::CameraIdAndStreamCombination;
using ::aidl::android::hardware::camera::provider::ConcurrentCameraIdCombination;
using ::aidl::android::hardware::camera::provider::ICameraProviderCallback;
using ::aidl::android::hardware::common::fmq::MQDescriptor;
using ::aidl::android::hardware::common::fmq::SynchronizedReadWrite;
using ::ndk::ScopedAStatus;

class WsaCameraDeviceSession : public BnCameraDeviceSession {
public:
    explicit WsaCameraDeviceSession(const std::shared_ptr<ICameraDeviceCallback>& callback);
    ~WsaCameraDeviceSession() override;

    ScopedAStatus close() override;
    ScopedAStatus configureStreams(
            const StreamConfiguration& in_requestedConfiguration,
            std::vector<HalStream>* _aidl_return) override;
    ScopedAStatus constructDefaultRequestSettings(
            RequestTemplate in_type,
            CameraMetadata* _aidl_return) override;
    ScopedAStatus flush() override;
    ScopedAStatus getCaptureRequestMetadataQueue(
            MQDescriptor<int8_t, SynchronizedReadWrite>* _aidl_return) override;
    ScopedAStatus getCaptureResultMetadataQueue(
            MQDescriptor<int8_t, SynchronizedReadWrite>* _aidl_return) override;
    ScopedAStatus isReconfigurationRequired(
            const CameraMetadata& in_oldSessionParams,
            const CameraMetadata& in_newSessionParams,
            bool* _aidl_return) override;
    ScopedAStatus processCaptureRequest(
            const std::vector<CaptureRequest>& in_requests,
            const std::vector<BufferCache>& in_cachesToRemove,
            int32_t* _aidl_return) override;
    ScopedAStatus signalStreamFlush(
            const std::vector<int32_t>& in_streamIds,
            int32_t in_streamConfigCounter) override;
    ScopedAStatus switchToOffline(
            const std::vector<int32_t>& in_streamsToKeep,
            CameraOfflineSessionInfo* out_offlineSessionInfo,
            std::shared_ptr<ICameraOfflineSession>* _aidl_return) override;
    ScopedAStatus repeatingRequestEnd(
            int32_t in_frameNumber,
            const std::vector<int32_t>& in_streamIds) override;

private:
    struct ConfiguredStream {
        int32_t id{0};
        uint32_t width{640};
        uint32_t height{480};
        int32_t format{0};
        uint32_t maxBuffers{4};
        uint32_t bufferSize{0};
    };

    struct PendingBuffer {
        int32_t streamId{0};
        int64_t bufferId{0};
        buffer_handle_t handle{nullptr};
        int acquireFenceFd{-1};
    };

    struct PendingRequest {
        int32_t frameNumber{0};
        std::vector<PendingBuffer> outputs;
    };

    bool ensureHostStreamLocked(uint32_t reqW, uint32_t reqH);
    void stopHostStreamLocked();
    bool grabHostFrameLocked(
            std::vector<uint8_t>& nv12Out,
            uint32_t& wOut,
            uint32_t& hOut,
            uint16_t& flagsOut);
    void clearBufferCacheLocked();
    buffer_handle_t importOrLookupBufferLocked(
            int32_t streamId, int64_t bufferId, const native_handle_t* rawHandle);
    void workerLoop();
    void completeRequest(PendingRequest& req, bool flushed);

    std::shared_ptr<ICameraDeviceCallback> mCallback;
    std::unique_ptr<::android::AidlMessageQueue<int8_t, SynchronizedReadWrite>> mReqQueue;
    std::unique_ptr<::android::AidlMessageQueue<int8_t, SynchronizedReadWrite>> mResQueue;

    std::mutex mLock;
    bool mClosed{false};
    std::atomic<bool> mFlushing{false};
    int mSockFd{-1};
    uint32_t mHostW{0};
    uint32_t mHostH{0};
    std::chrono::steady_clock::time_point mNextConnectRetry{};
    std::unordered_map<int32_t, ConfiguredStream> mStreams;
    std::unordered_map<int32_t, std::unordered_map<int64_t, buffer_handle_t>> mBufCache;
    std::vector<uint8_t> mLastSettings;
    std::vector<uint8_t> mFrameNv12;

    std::mutex mWorkLock;
    std::condition_variable mWorkCv;
    bool mStopWorker{false};
    std::deque<PendingRequest> mPendingRequests;
    std::thread mWorkerThread;
};

class WsaCameraDevice : public BnCameraDevice {
public:
    WsaCameraDevice();
    ~WsaCameraDevice() override = default;

    ScopedAStatus getCameraCharacteristics(CameraMetadata* _aidl_return) override;
    ScopedAStatus getPhysicalCameraCharacteristics(
            const std::string& in_physicalCameraId,
            CameraMetadata* _aidl_return) override;
    ScopedAStatus getResourceCost(CameraResourceCost* _aidl_return) override;
    ScopedAStatus isStreamCombinationSupported(
            const StreamConfiguration& in_streams,
            bool* _aidl_return) override;
    ScopedAStatus open(
            const std::shared_ptr<ICameraDeviceCallback>& in_callback,
            std::shared_ptr<ICameraDeviceSession>* _aidl_return) override;
    ScopedAStatus openInjectionSession(
            const std::shared_ptr<ICameraDeviceCallback>& in_callback,
            std::shared_ptr<ICameraInjectionSession>* _aidl_return) override;
    ScopedAStatus setTorchMode(bool in_on) override;
    ScopedAStatus turnOnTorchWithStrengthLevel(int32_t in_torchStrength) override;
    ScopedAStatus getTorchStrengthLevel(int32_t* _aidl_return) override;

private:
    std::vector<uint8_t> mCharsBytes;
};

class WsaCameraProvider : public BnCameraProvider {
public:
    WsaCameraProvider() = default;
    ~WsaCameraProvider() override = default;

    ScopedAStatus setCallback(
            const std::shared_ptr<ICameraProviderCallback>& in_callback) override;
    ScopedAStatus getVendorTags(std::vector<VendorTagSection>* _aidl_return) override;
    ScopedAStatus getCameraIdList(std::vector<std::string>* _aidl_return) override;
    ScopedAStatus getCameraDeviceInterface(
            const std::string& in_cameraDeviceName,
            std::shared_ptr<ICameraDevice>* _aidl_return) override;
    ScopedAStatus notifyDeviceStateChange(int64_t in_deviceState) override;
    ScopedAStatus getConcurrentCameraIds(
            std::vector<ConcurrentCameraIdCombination>* _aidl_return) override;
    ScopedAStatus isConcurrentStreamCombinationSupported(
            const std::vector<CameraIdAndStreamCombination>& in_configs,
            bool* _aidl_return) override;

private:
    std::mutex mLock;
    std::shared_ptr<ICameraProviderCallback> mCallback;
};

}  // namespace android::wsa::camera
