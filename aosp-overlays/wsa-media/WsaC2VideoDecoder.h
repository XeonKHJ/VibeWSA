#pragma once

#include <SimpleC2Component.h>
#include <util/C2InterfaceHelper.h>

#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace android {

class WsaComponentStore;

struct WsaVideoDecoderSpec {
    const char* componentName;
    const char* mediaType;
    uint32_t codecId;
};

class WsaC2VideoDecoder : public SimpleC2Component {
public:
    class IntfImpl;

    WsaC2VideoDecoder(
            const WsaVideoDecoderSpec& spec,
            c2_node_id_t id,
            const std::shared_ptr<IntfImpl>& intfImpl);
    ~WsaC2VideoDecoder() override;

    c2_status_t onInit() override;
    c2_status_t onStop() override;
    void onReset() override;
    void onRelease() override;
    c2_status_t onFlush_sm() override;
    void process(
            const std::unique_ptr<C2Work>& work,
            const std::shared_ptr<C2BlockPool>& pool) override;
    c2_status_t drain(
            uint32_t drainMode,
            const std::shared_ptr<C2BlockPool>& pool) override;

private:
    bool ensureConnectedLocked();
    void closeSocketLocked();
    bool readExact(void* dst, size_t len);
    bool writeExact(const void* src, size_t len);
    void deliverDecodedFrame(
            uint32_t width,
            uint32_t height,
            uint64_t frameTag,
            const uint8_t* nv12Data,
            size_t nv12Bytes,
            const std::unique_ptr<C2Work>& currentWork,
            const std::shared_ptr<C2BlockPool>& pool,
            bool& filledCurrentWork);

    WsaVideoDecoderSpec mSpec;
    std::shared_ptr<IntfImpl> mIntf;
    int mSockFd{-1};
    uint32_t mWidth{1280};
    uint32_t mHeight{720};
    bool mHwAccelerated{false};
    bool mSignalledError{false};
    std::unordered_map<uint64_t, uint64_t> mTimestampByTag;
    std::vector<uint8_t> mFrameScratch;
};

void RegisterWsaVideoDecoders(
        WsaComponentStore* store,
        const std::shared_ptr<C2ReflectorHelper>& reflector);

}  // namespace android
