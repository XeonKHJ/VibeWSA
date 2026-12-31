#include "wsa_zerocopy_sink.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

#include <cstdlib>
#include <cstring>
#include <vector>

#include "color_buffer_vk.h"
#include "gfxstream/common/logging.h"
#include "vk_utils.h"

namespace gfxstream {
namespace host {
namespace vk {

namespace {

constexpr uint32_t kWsaZcMagicAttachReqV2 = 0x57534134u;  // "WSA4" (carries Vulkan GPU LUID)
constexpr uint32_t kWsaZcMagicAttachResp = 0x57534132u;   // "WSA2"
constexpr uint32_t kWsaZcMagicFrameReady = 0x57534133u;   // "WSA3"
constexpr uint64_t kReconnectIntervalUs = 50000u;         // 50 ms

#pragma pack(push, 1)
struct WsaZcAttachReqV2 {
    uint32_t magic;
    uint32_t displayId;
    uint32_t producerPid;
    uint32_t width;
    uint32_t height;
    uint32_t vkFormat;
    uint32_t slotCount;
    uint32_t adapterLuidLow;
    int32_t adapterLuidHigh;
    uint32_t adapterLuidValid;
};

struct WsaZcAttachResp {
    uint32_t magic;
    uint32_t displayId;
    uint32_t generation;
    uint32_t width;
    uint32_t height;
    uint32_t slotCount;
    uint64_t texHandles[3];
    uint64_t vkDoneFenceHandle;
    uint64_t d3dDoneFenceHandle;
};

struct WsaZcFrameReady {
    uint32_t magic;
    uint32_t displayId;
    uint32_t generation;
    uint32_t slotIndex;
    uint64_t frameSeq;
    uint64_t hostQpcUs;
};
#pragma pack(pop)

std::mutex gRoutingMutex;
std::unordered_map<uint32_t, uint32_t> gResourceToScanout;
WsaZeroCopySink* gActiveSink = nullptr;

#ifdef _WIN32
bool writeAll(HANDLE h, const void* data, size_t len) {
    const uint8_t* p = static_cast<const uint8_t*>(data);
    size_t sent = 0;
    while (sent < len) {
        DWORD chunk = 0;
        if (!WriteFile(h, p + sent, static_cast<DWORD>(len - sent), &chunk, nullptr) ||
            chunk == 0) {
            return false;
        }
        sent += chunk;
    }
    return true;
}

bool readAll(HANDLE h, void* data, size_t len) {
    uint8_t* p = static_cast<uint8_t*>(data);
    size_t got = 0;
    while (got < len) {
        DWORD chunk = 0;
        if (!ReadFile(h, p + got, static_cast<DWORD>(len - got), &chunk, nullptr) || chunk == 0) {
            return false;
        }
        got += chunk;
    }
    return true;
}

uint64_t queryQpcUs() {
    static LARGE_INTEGER freq = [] {
        LARGE_INTEGER f{};
        QueryPerformanceFrequency(&f);
        return f;
    }();
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    return static_cast<uint64_t>((now.QuadPart * 1000000LL) / (freq.QuadPart ? freq.QuadPart : 1));
}
#endif

}  // namespace

WsaZeroCopySink::ChannelResources::~ChannelResources() {
    if (!vk || device == VK_NULL_HANDLE) return;
    if (queueLock && queue != VK_NULL_HANDLE) {
        gfxstream::base::AutoLock lock(*queueLock);
        vk->vkQueueWaitIdle(queue);
    }
    if (cmdPoolMutex) {
        std::lock_guard<std::mutex> poolLock(*cmdPoolMutex);
        for (uint32_t i = 0; i < kSlotCount; ++i) {
            auto& s = slots[i];
            if (s.cmdBuf != VK_NULL_HANDLE && commandPool != VK_NULL_HANDLE) {
                vk->vkFreeCommandBuffers(device, commandPool, 1, &s.cmdBuf);
                s.cmdBuf = VK_NULL_HANDLE;
            }
            if (s.submitFence != VK_NULL_HANDLE) {
                vk->vkDestroyFence(device, s.submitFence, nullptr);
                s.submitFence = VK_NULL_HANDLE;
            }
            if (s.image != VK_NULL_HANDLE) {
                vk->vkDestroyImage(device, s.image, nullptr);
                s.image = VK_NULL_HANDLE;
            }
            if (s.memory != VK_NULL_HANDLE) {
                vk->vkFreeMemory(device, s.memory, nullptr);
                s.memory = VK_NULL_HANDLE;
            }
        }
    }
    if (vkDoneSem != VK_NULL_HANDLE) {
        vk->vkDestroySemaphore(device, vkDoneSem, nullptr);
        vkDoneSem = VK_NULL_HANDLE;
    }
    if (d3dDoneSem != VK_NULL_HANDLE) {
        vk->vkDestroySemaphore(device, d3dDoneSem, nullptr);
        d3dDoneSem = VK_NULL_HANDLE;
    }
}

bool WsaZeroCopySink::isEnabled() {
#ifdef _WIN32
    const char* env = std::getenv("WSA_ZEROCOPY_PIPE");
    return env != nullptr && env[0] != '\0';
#else
    return false;
#endif
}

void WsaZeroCopySink::bindResourceScanout(uint32_t resHandle, uint32_t scanoutId) {
    if (resHandle == 0) return;
    std::lock_guard<std::mutex> lock(gRoutingMutex);
    gResourceToScanout[resHandle] = scanoutId;
}

void WsaZeroCopySink::unbindResource(uint32_t resHandle) {
    if (resHandle == 0) return;
    std::lock_guard<std::mutex> lock(gRoutingMutex);
    gResourceToScanout.erase(resHandle);
}

void WsaZeroCopySink::notifyScanoutRemoved(uint32_t scanoutId) {
    WsaZeroCopySink* sink = nullptr;
    {
        std::lock_guard<std::mutex> lock(gRoutingMutex);
        for (auto it = gResourceToScanout.begin(); it != gResourceToScanout.end();) {
            if (it->second == scanoutId) {
                it = gResourceToScanout.erase(it);
            } else {
                ++it;
            }
        }
        sink = gActiveSink;
    }
    if (sink) {
        sink->removeScanout(scanoutId);
    }
}

uint32_t WsaZeroCopySink::lookupScanoutForResource(uint32_t resHandle) {
    std::lock_guard<std::mutex> lock(gRoutingMutex);
    auto it = gResourceToScanout.find(resHandle);
    return it != gResourceToScanout.end() ? it->second : 0u;
}

WsaZeroCopySink::WsaZeroCopySink(const VulkanDispatch& vk, VkPhysicalDevice physicalDevice,
                                 VkDevice device, uint32_t queueFamilyIndex, VkQueue queue,
                                 std::shared_ptr<gfxstream::base::Lock> queueLock,
                                 VkCommandPool commandPool)
    : mVk(vk),
      mPhysicalDevice(physicalDevice),
      mDevice(device),
      mQueueFamilyIndex(queueFamilyIndex),
      mQueue(queue),
      mQueueLock(std::move(queueLock)),
      mCommandPool(commandPool),
      mCmdPoolMutex(std::make_shared<std::mutex>()) {
#ifdef _WIN32
    mPipeHandle = INVALID_HANDLE_VALUE;
    const char* env = std::getenv("WSA_ZEROCOPY_PIPE");
    if (env && env[0]) {
        mPipePath = env;
        mGetMemWin32Props = reinterpret_cast<PFN_vkGetMemoryWin32HandlePropertiesKHR>(
            mVk.vkGetDeviceProcAddr(mDevice, "vkGetMemoryWin32HandlePropertiesKHR"));
        mImportSemWin32 = reinterpret_cast<PFN_vkImportSemaphoreWin32HandleKHR>(
            mVk.vkGetDeviceProcAddr(mDevice, "vkImportSemaphoreWin32HandleKHR"));
        VkPhysicalDeviceIDProperties idProps{};
        idProps.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES;
        VkPhysicalDeviceProperties2 props2{};
        props2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
        props2.pNext = &idProps;
        if (mVk.vkGetPhysicalDeviceProperties2) {
            mVk.vkGetPhysicalDeviceProperties2(mPhysicalDevice, &props2);
        } else if (mVk.vkGetPhysicalDeviceProperties2KHR) {
            mVk.vkGetPhysicalDeviceProperties2KHR(mPhysicalDevice, &props2);
        }
        if (idProps.deviceLUIDValid) {
            std::memcpy(&mAdapterLuidLow, idProps.deviceLUID, sizeof(uint32_t));
            std::memcpy(&mAdapterLuidHigh, idProps.deviceLUID + sizeof(uint32_t), sizeof(int32_t));
            mAdapterLuidValid = 1;
        }
        GFXSTREAM_INFO(
            "WsaZeroCopySink (multi-scanout) initialized for pipe=%s (getMemProps=%p, "
            "importSem=%p, vulkanLuid=%x:%x valid=%u)",
            mPipePath.c_str(), (void*)mGetMemWin32Props, (void*)mImportSemWin32,
            static_cast<unsigned>(mAdapterLuidHigh), static_cast<unsigned>(mAdapterLuidLow),
            mAdapterLuidValid);
    }
#endif
    std::lock_guard<std::mutex> lock(gRoutingMutex);
    gActiveSink = this;
}

WsaZeroCopySink::~WsaZeroCopySink() {
    {
        std::lock_guard<std::mutex> lock(gRoutingMutex);
        if (gActiveSink == this) {
            gActiveSink = nullptr;
        }
    }
    std::lock_guard<std::mutex> lock(mMutex);
    clearAllChannelsLocked();
    disconnectLocked();
}

void WsaZeroCopySink::removeScanout(uint32_t scanoutId) {
    std::lock_guard<std::mutex> lock(mMutex);
    auto it = mChannels.find(scanoutId);
    if (it != mChannels.end()) {
        GFXSTREAM_INFO("WsaZeroCopySink: releasing Vulkan resources for removed scanout=%u",
                       scanoutId);
        mChannels.erase(it);
    }
}

void WsaZeroCopySink::disconnectLocked() {
#ifdef _WIN32
    if (mPipeHandle != nullptr && mPipeHandle != INVALID_HANDLE_VALUE) {
        CloseHandle(static_cast<HANDLE>(mPipeHandle));
        mPipeHandle = INVALID_HANDLE_VALUE;
    }
#endif
}

void WsaZeroCopySink::clearAllChannelsLocked() {
    mChannels.clear();
}

bool WsaZeroCopySink::ensureConnectedLocked() {
#ifdef _WIN32
    if (mPipePath.empty()) return false;
    if (mPipeHandle != nullptr && mPipeHandle != INVALID_HANDLE_VALUE) return true;
    const uint64_t nowUs = queryQpcUs();
    if (mLastConnectAttemptUs != 0 && (nowUs - mLastConnectAttemptUs) < kReconnectIntervalUs) {
        return false;
    }
    mLastConnectAttemptUs = nowUs;
    HANDLE h = CreateFileA(mPipePath.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                           OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return false;
    }
    mPipeHandle = h;
    GFXSTREAM_INFO("WsaZeroCopySink connected to %s", mPipePath.c_str());
    return true;
#else
    return false;
#endif
}

bool WsaZeroCopySink::attachChannelLocked(DisplayChannel& ch, uint32_t displayId, uint32_t width,
                                          uint32_t height) {
#ifdef _WIN32
    if (!mGetMemWin32Props || !mImportSemWin32) {
        GFXSTREAM_ERROR("WsaZeroCopySink: missing Win32 external memory/semaphore entry points!");
        return false;
    }

    // Release any previous generation for this display before attaching the new size.
    ch.res.reset();
    ch.attached = false;
    ch.suppressed = false;
    ch.displayId = displayId;
    ch.width = 0;
    ch.height = 0;
    ch.generation = 0;
    ch.frameSeq = 0;

    WsaZcAttachReqV2 req{};
    req.magic = kWsaZcMagicAttachReqV2;
    req.displayId = displayId;
    req.producerPid = GetCurrentProcessId();
    req.width = width;
    req.height = height;
    req.vkFormat = static_cast<uint32_t>(VK_FORMAT_B8G8R8A8_UNORM);
    req.slotCount = kSlotCount;
    req.adapterLuidLow = mAdapterLuidLow;
    req.adapterLuidHigh = mAdapterLuidHigh;
    req.adapterLuidValid = mAdapterLuidValid;

    HANDLE pipe = static_cast<HANDLE>(mPipeHandle);
    if (!writeAll(pipe, &req, sizeof(req))) {
        GFXSTREAM_WARNING("WsaZeroCopySink: failed to write AttachReq display=%u (err=%lu)",
                          displayId, GetLastError());
        disconnectLocked();
        clearAllChannelsLocked();
        return false;
    }

    WsaZcAttachResp resp{};
    if (!readAll(pipe, &resp, sizeof(resp)) || resp.magic != kWsaZcMagicAttachResp) {
        GFXSTREAM_WARNING("WsaZeroCopySink: invalid AttachResp display=%u (magic=0x%x err=%lu)",
                          displayId, resp.magic, GetLastError());
        disconnectLocked();
        clearAllChannelsLocked();
        return false;
    }

    if (resp.slotCount == 0) {
        ch.displayId = displayId;
        ch.width = width;
        ch.height = height;
        ch.generation = resp.generation;
        ch.attached = true;
        ch.suppressed = true;
        GFXSTREAM_INFO("WsaZeroCopySink: host suppressed display=%u (%ux%u, zero VRAM allocated)",
                       displayId, width, height);
        return true;
    }

    if (resp.slotCount != kSlotCount) {
        GFXSTREAM_WARNING("WsaZeroCopySink: unsupported slotCount=%u for display=%u",
                          resp.slotCount, displayId);
        disconnectLocked();
        clearAllChannelsLocked();
        return false;
    }

    auto closeRespHandles = [&]() {
        for (uint32_t i = 0; i < kSlotCount; ++i) {
            if (resp.texHandles[i]) CloseHandle(reinterpret_cast<HANDLE>(resp.texHandles[i]));
        }
        if (resp.vkDoneFenceHandle) CloseHandle(reinterpret_cast<HANDLE>(resp.vkDoneFenceHandle));
        if (resp.d3dDoneFenceHandle) CloseHandle(reinterpret_cast<HANDLE>(resp.d3dDoneFenceHandle));
    };

    auto res = std::make_shared<ChannelResources>();
    res->vk = &mVk;
    res->device = mDevice;
    res->queue = mQueue;
    res->queueLock = mQueueLock;
    res->commandPool = mCommandPool;
    res->cmdPoolMutex = mCmdPoolMutex;

    for (uint32_t i = 0; i < kSlotCount; ++i) {
        HANDLE hTex = reinterpret_cast<HANDLE>(resp.texHandles[i]);
        VkExternalMemoryImageCreateInfo extImgCi{
            .sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO,
            .pNext = nullptr,
            .handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT,
        };
        VkImageCreateInfo imgCi{
            .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
            .pNext = &extImgCi,
            .flags = 0,
            .imageType = VK_IMAGE_TYPE_2D,
            .format = VK_FORMAT_B8G8R8A8_UNORM,
            .extent = {resp.width, resp.height, 1},
            .mipLevels = 1,
            .arrayLayers = 1,
            .samples = VK_SAMPLE_COUNT_1_BIT,
            .tiling = VK_IMAGE_TILING_OPTIMAL,
            .usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                     VK_IMAGE_USAGE_SAMPLED_BIT,
            .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
            .queueFamilyIndexCount = 0,
            .pQueueFamilyIndices = nullptr,
            .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
        };
        VkResult r = mVk.vkCreateImage(mDevice, &imgCi, nullptr, &res->slots[i].image);
        if (r != VK_SUCCESS) {
            GFXSTREAM_ERROR("WsaZeroCopySink: vkCreateImage display=%u slot=%u failed (%d)",
                            displayId, i, (int)r);
            closeRespHandles();
            return false;
        }

        VkMemoryRequirements memReqs{};
        mVk.vkGetImageMemoryRequirements(mDevice, res->slots[i].image, &memReqs);

        VkMemoryWin32HandlePropertiesKHR hProps{
            .sType = VK_STRUCTURE_TYPE_MEMORY_WIN32_HANDLE_PROPERTIES_KHR,
            .pNext = nullptr,
            .memoryTypeBits = 0,
        };
        r = mGetMemWin32Props(mDevice, VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT, hTex,
                              &hProps);
        if (r != VK_SUCCESS) {
            GFXSTREAM_ERROR(
                "WsaZeroCopySink: vkGetMemoryWin32HandlePropertiesKHR display=%u slot=%u failed "
                "(%d)",
                displayId, i, (int)r);
            closeRespHandles();
            return false;
        }

        uint32_t validBits = memReqs.memoryTypeBits & hProps.memoryTypeBits;
        uint32_t memTypeIdx = 0;
        while (memTypeIdx < 32 && !(validBits & (1u << memTypeIdx))) ++memTypeIdx;
        if (memTypeIdx >= 32) {
            GFXSTREAM_ERROR("WsaZeroCopySink: no matching memType (req=0x%x handle=0x%x)",
                            memReqs.memoryTypeBits, hProps.memoryTypeBits);
            closeRespHandles();
            return false;
        }

        VkMemoryDedicatedAllocateInfo dedInfo{
            .sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO,
            .pNext = nullptr,
            .image = res->slots[i].image,
            .buffer = VK_NULL_HANDLE,
        };
        VkImportMemoryWin32HandleInfoKHR impMem{
            .sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_WIN32_HANDLE_INFO_KHR,
            .pNext = &dedInfo,
            .handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT,
            .handle = hTex,
            .name = nullptr,
        };
        VkMemoryAllocateInfo mai{
            .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
            .pNext = &impMem,
            .allocationSize = memReqs.size,
            .memoryTypeIndex = memTypeIdx,
        };
        r = mVk.vkAllocateMemory(mDevice, &mai, nullptr, &res->slots[i].memory);
        if (r != VK_SUCCESS) {
            GFXSTREAM_ERROR("WsaZeroCopySink: vkAllocateMemory display=%u slot=%u failed (%d)",
                            displayId, i, (int)r);
            closeRespHandles();
            return false;
        }
        r = mVk.vkBindImageMemory(mDevice, res->slots[i].image, res->slots[i].memory, 0);
        if (r != VK_SUCCESS) {
            GFXSTREAM_ERROR("WsaZeroCopySink: vkBindImageMemory display=%u slot=%u failed (%d)",
                            displayId, i, (int)r);
            closeRespHandles();
            return false;
        }

        {
            std::lock_guard<std::mutex> poolLock(*mCmdPoolMutex);
            VkCommandBufferAllocateInfo cbai{
                .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                .pNext = nullptr,
                .commandPool = mCommandPool,
                .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
                .commandBufferCount = 1,
            };
            VK_CHECK(mVk.vkAllocateCommandBuffers(mDevice, &cbai, &res->slots[i].cmdBuf));
        }

        VkFenceCreateInfo fci{
            .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO,
            .pNext = nullptr,
            .flags = VK_FENCE_CREATE_SIGNALED_BIT,
        };
        VK_CHECK(mVk.vkCreateFence(mDevice, &fci, nullptr, &res->slots[i].submitFence));
    }

    auto importTimelineSem = [&](uint64_t rawHandle, VkSemaphore* outSem) -> bool {
        VkSemaphoreTypeCreateInfo stci{
            .sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO,
            .pNext = nullptr,
            .semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE,
            .initialValue = 0,
        };
        VkSemaphoreCreateInfo sci{
            .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO,
            .pNext = &stci,
            .flags = 0,
        };
        VkResult r = mVk.vkCreateSemaphore(mDevice, &sci, nullptr, outSem);
        if (r != VK_SUCCESS) return false;
        VkImportSemaphoreWin32HandleInfoKHR imp{
            .sType = VK_STRUCTURE_TYPE_IMPORT_SEMAPHORE_WIN32_HANDLE_INFO_KHR,
            .pNext = nullptr,
            .semaphore = *outSem,
            .flags = 0,
            .handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_D3D12_FENCE_BIT,
            .handle = reinterpret_cast<HANDLE>(rawHandle),
            .name = nullptr,
        };
        r = mImportSemWin32(mDevice, &imp);
        return r == VK_SUCCESS;
    };

    if (!importTimelineSem(resp.vkDoneFenceHandle, &res->vkDoneSem) ||
        !importTimelineSem(resp.d3dDoneFenceHandle, &res->d3dDoneSem)) {
        GFXSTREAM_ERROR(
            "WsaZeroCopySink: failed to import shared D3D12_FENCE timeline semaphores display=%u",
            displayId);
        closeRespHandles();
        return false;
    }

    closeRespHandles();
    ch.displayId = resp.displayId;
    ch.generation = resp.generation;
    ch.width = resp.width;
    ch.height = resp.height;
    ch.frameSeq = 0;
    ch.attached = true;
    ch.suppressed = false;
    ch.res = std::move(res);

    GFXSTREAM_INFO(
        "WsaZeroCopySink attached display=%u gen=%u %ux%u (%u slots, zero-copy D3D11_TEXTURE + "
        "D3D12_FENCE)",
        ch.displayId, ch.generation, ch.width, ch.height, kSlotCount);
    return true;
#else
    return false;
#endif
}

DisplayVk::PostResult WsaZeroCopySink::post(const DisplayVk::Post& postCmd) {
    auto completedFuture = std::async(std::launch::deferred, [] {}).share();
    completedFuture.wait();

#ifdef _WIN32
    if (postCmd.layers.empty() || !postCmd.layers[0].info) {
        return DisplayVk::PostResult{true, completedFuture};
    }

    const ColorBufferVkImageInfo* src = postCmd.layers[0].info;
    const uint32_t srcW = src->imageCreateInfoShallow.extent.width;
    const uint32_t srcH = src->imageCreateInfoShallow.extent.height;
    if (srcW == 0 || srcH == 0) {
        return DisplayVk::PostResult{true, completedFuture};
    }

    const uint32_t displayId = lookupScanoutForResource(src->id);

    std::lock_guard<std::mutex> lock(mMutex);

    const bool hadExistingPipe = (mPipeHandle != nullptr && mPipeHandle != INVALID_HANDLE_VALUE);
    if (!ensureConnectedLocked()) {
        return DisplayVk::PostResult{true, completedFuture};
    }

    DisplayChannel* chPtr = &mChannels[displayId];
    if (!chPtr->attached || chPtr->width != srcW || chPtr->height != srcH) {
        if (!attachChannelLocked(*chPtr, displayId, srcW, srcH)) {
            if (!hadExistingPipe) {
                return DisplayVk::PostResult{true, completedFuture};
            }
            // Stale pipe handle from a previously exited wsa-window-host.exe: reconnect immediately
            // so single-frame static apps never drop their initial frame!
            mLastConnectAttemptUs = 0;
            if (!ensureConnectedLocked()) {
                return DisplayVk::PostResult{true, completedFuture};
            }
            chPtr = &mChannels[displayId];
            if (!attachChannelLocked(*chPtr, displayId, srcW, srcH)) {
                return DisplayVk::PostResult{true, completedFuture};
            }
        }
    }
    DisplayChannel& ch = *chPtr;

    if (ch.suppressed || !ch.res) {
        return DisplayVk::PostResult{true, completedFuture};
    }

    std::shared_ptr<ChannelResources> res = ch.res;
    const uint64_t seq = ++ch.frameSeq;
    const uint32_t slotIdx = static_cast<uint32_t>((seq - 1) % kSlotCount);
    const uint64_t waitD3dVal = (seq > kSlotCount) ? (seq - kSlotCount) : 0;
    Slot& slot = res->slots[slotIdx];

    VK_CHECK(mVk.vkWaitForFences(mDevice, 1, &slot.submitFence, VK_TRUE, UINT64_MAX));
    VK_CHECK(mVk.vkResetFences(mDevice, 1, &slot.submitFence));

    {
        std::lock_guard<std::mutex> poolLock(*mCmdPoolMutex);
        VK_CHECK(mVk.vkResetCommandBuffer(slot.cmdBuf, 0));

        VkCommandBufferBeginInfo bi{
            .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
            .pNext = nullptr,
            .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
            .pInheritanceInfo = nullptr,
        };
        VK_CHECK(mVk.vkBeginCommandBuffer(slot.cmdBuf, &bi));

        std::vector<VkImageMemoryBarrier> acqQueueBarriers;
        std::vector<VkImageMemoryBarrier> acqLayoutBarriers;
        std::vector<VkImageMemoryBarrier> relLayoutBarriers;
        std::vector<VkImageMemoryBarrier> relQueueBarriers;
        vk_util::addNeededBarriersToUseImage(
            src->image, src->preBorrowQueueFamilyIndex, src->preBorrowLayout,
            src->postBorrowQueueFamilyIndex, src->postBorrowLayout, mQueueFamilyIndex,
            VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            VK_ACCESS_TRANSFER_READ_BIT, &acqQueueBarriers, &acqLayoutBarriers, &relLayoutBarriers,
            &relQueueBarriers);

        if (!acqQueueBarriers.empty()) {
            mVk.vkCmdPipelineBarrier(
                slot.cmdBuf,
                VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr,
                static_cast<uint32_t>(acqQueueBarriers.size()), acqQueueBarriers.data());
        }
        if (!acqLayoutBarriers.empty()) {
            mVk.vkCmdPipelineBarrier(
                slot.cmdBuf,
                VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr,
                static_cast<uint32_t>(acqLayoutBarriers.size()), acqLayoutBarriers.data());
        }

        const VkImageSubresourceRange subRange{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        VkImageMemoryBarrier dstAcq{
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .pNext = nullptr,
            .srcAccessMask = 0,
            .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
            .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
            .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = slot.image,
            .subresourceRange = subRange,
        };
        mVk.vkCmdPipelineBarrier(slot.cmdBuf, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                                 VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1,
                                 &dstAcq);

        VkImageBlit blitRegion{};
        blitRegion.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        blitRegion.srcOffsets[0] = {0, 0, 0};
        blitRegion.srcOffsets[1] = {static_cast<int32_t>(srcW), static_cast<int32_t>(srcH), 1};
        blitRegion.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        blitRegion.dstOffsets[0] = {0, 0, 0};
        blitRegion.dstOffsets[1] = {static_cast<int32_t>(ch.width), static_cast<int32_t>(ch.height),
                                    1};
        mVk.vkCmdBlitImage(slot.cmdBuf, src->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                           slot.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blitRegion,
                           VK_FILTER_NEAREST);

        VkImageMemoryBarrier dstRel{
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .pNext = nullptr,
            .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
            .dstAccessMask = 0,
            .oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            .newLayout = VK_IMAGE_LAYOUT_GENERAL,
            .srcQueueFamilyIndex = mQueueFamilyIndex,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL,
            .image = slot.image,
            .subresourceRange = subRange,
        };
        mVk.vkCmdPipelineBarrier(slot.cmdBuf, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                 VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, nullptr, 0, nullptr, 1,
                                 &dstRel);

        if (!relLayoutBarriers.empty()) {
            mVk.vkCmdPipelineBarrier(slot.cmdBuf, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                     VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr,
                                     static_cast<uint32_t>(relLayoutBarriers.size()),
                                     relLayoutBarriers.data());
        }
        if (!relQueueBarriers.empty()) {
            mVk.vkCmdPipelineBarrier(slot.cmdBuf, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                     VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr,
                                     static_cast<uint32_t>(relQueueBarriers.size()),
                                     relQueueBarriers.data());
        }

        VK_CHECK(mVk.vkEndCommandBuffer(slot.cmdBuf));
    }

    VkTimelineSemaphoreSubmitInfo tsSubmit{
        .sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO,
        .pNext = nullptr,
        .waitSemaphoreValueCount = waitD3dVal > 0 ? 1u : 0u,
        .pWaitSemaphoreValues = waitD3dVal > 0 ? &waitD3dVal : nullptr,
        .signalSemaphoreValueCount = 1,
        .pSignalSemaphoreValues = &seq,
    };
    VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_TRANSFER_BIT;
    VkSubmitInfo si{
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
        .pNext = &tsSubmit,
        .waitSemaphoreCount = waitD3dVal > 0 ? 1u : 0u,
        .pWaitSemaphores = waitD3dVal > 0 ? &res->d3dDoneSem : nullptr,
        .pWaitDstStageMask = waitD3dVal > 0 ? &waitStage : nullptr,
        .commandBufferCount = 1,
        .pCommandBuffers = &slot.cmdBuf,
        .signalSemaphoreCount = 1,
        .pSignalSemaphores = &res->vkDoneSem,
    };

    {
        gfxstream::base::AutoLock queueLock(*mQueueLock);
        VK_CHECK(mVk.vkQueueSubmit(mQueue, 1, &si, slot.submitFence));
    }

    WsaZcFrameReady msg{};
    msg.magic = kWsaZcMagicFrameReady;
    msg.displayId = ch.displayId;
    msg.generation = ch.generation;
    msg.slotIndex = slotIdx;
    msg.frameSeq = seq;
    msg.hostQpcUs = queryQpcUs();
    if (!writeAll(static_cast<HANDLE>(mPipeHandle), &msg, sizeof(msg))) {
        GFXSTREAM_WARNING("WsaZeroCopySink: pipe disconnected on display=%u frame=%llu",
                          ch.displayId, (unsigned long long)seq);
        disconnectLocked();
        clearAllChannelsLocked();
    }

    VkFence fence = slot.submitFence;
    return DisplayVk::PostResult{
        .success = true,
        .postCompletedWaitable =
            std::async(std::launch::deferred, [res, fence]() {
                if (res && res->vk && res->device != VK_NULL_HANDLE && fence != VK_NULL_HANDLE) {
                    res->vk->vkWaitForFences(res->device, 1, &fence, VK_TRUE,
                                             kVkWaitForFencesTimeoutNsecs);
                }
            }).share(),
    };
#else
    return DisplayVk::PostResult{true, completedFuture};
#endif
}

}  // namespace vk
}  // namespace host
}  // namespace gfxstream

#ifdef _WIN32
extern "C" {
__declspec(dllexport) void gfxstream_wsa_bind_resource_scanout(uint32_t resHandle,
                                                               uint32_t scanoutId) {
    gfxstream::host::vk::WsaZeroCopySink::bindResourceScanout(resHandle, scanoutId);
}

__declspec(dllexport) void gfxstream_wsa_unbind_resource(uint32_t resHandle) {
    gfxstream::host::vk::WsaZeroCopySink::unbindResource(resHandle);
}

__declspec(dllexport) void gfxstream_wsa_remove_scanout(uint32_t scanoutId) {
    gfxstream::host::vk::WsaZeroCopySink::notifyScanoutRemoved(scanoutId);
}
}
#endif
