#include <cstdint>

namespace {
constexpr int32_t kStatusNotSupported = static_cast<int32_t>(0xC00000BB);
}

extern "C" __attribute__((visibility("default"))) int32_t
D3DKMTSignalSynchronizationObjectFromSyncFile(void*) {
    return kStatusNotSupported;
}
