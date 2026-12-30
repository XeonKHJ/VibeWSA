#pragma once

#include <vulkan/vulkan.h>

#include <cstdint>
#include <future>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>

#include "display_vk.h"
#include "gfxstream/synchronization/Lock.h"
#include "goldfish_vk_dispatch.h"

namespace gfxstream {
namespace host {
namespace vk {

class WsaZeroCopySink {
   public:
    WsaZeroCopySink(const VulkanDispatch& vk, VkPhysicalDevice physicalDevice, VkDevice device,
                    uint32_t queueFamilyIndex, VkQueue queue,
                    std::shared_ptr<gfxstream::base::Lock> queueLock, VkCommandPool commandPool);
    ~WsaZeroCopySink();

    static bool isEnabled();

    DisplayVk::PostResult post(const DisplayVk::Post& postCmd);

    void removeScanout(uint32_t scanoutId);

    static void bindResourceScanout(uint32_t resHandle, uint32_t scanoutId);
    static void unbindResource(uint32_t resHandle);
    static void notifyScanoutRemoved(uint32_t scanoutId);

   private:
    static constexpr uint32_t kSlotCount = 3;

    struct Slot {
        VkImage image = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkCommandBuffer cmdBuf = VK_NULL_HANDLE;
        VkFence submitFence = VK_NULL_HANDLE;
    };

    struct ChannelResources {
        const VulkanDispatch* vk = nullptr;
        VkDevice device = VK_NULL_HANDLE;
        VkQueue queue = VK_NULL_HANDLE;
        std::shared_ptr<gfxstream::base::Lock> queueLock;
        VkCommandPool commandPool = VK_NULL_HANDLE;
        std::shared_ptr<std::mutex> cmdPoolMutex;

        Slot slots[kSlotCount]{};
        VkSemaphore vkDoneSem = VK_NULL_HANDLE;
        VkSemaphore d3dDoneSem = VK_NULL_HANDLE;

        ~ChannelResources();
    };

    struct DisplayChannel {
        uint32_t displayId = 0;
        uint32_t generation = 0;
        uint32_t width = 0;
        uint32_t height = 0;
        uint64_t frameSeq = 0;
        bool attached = false;
        bool suppressed = false;
        std::shared_ptr<ChannelResources> res;
    };

    static uint32_t lookupScanoutForResource(uint32_t resHandle);

    bool ensureConnectedLocked();
    void disconnectLocked();
    void clearAllChannelsLocked();
    bool attachChannelLocked(DisplayChannel& ch, uint32_t displayId, uint32_t width,
                             uint32_t height);

    const VulkanDispatch& mVk;
    VkPhysicalDevice mPhysicalDevice;
    VkDevice mDevice;
    uint32_t mQueueFamilyIndex;
    VkQueue mQueue;
    std::shared_ptr<gfxstream::base::Lock> mQueueLock;
    VkCommandPool mCommandPool;
    std::shared_ptr<std::mutex> mCmdPoolMutex;

    std::mutex mMutex;
    std::string mPipePath;
    void* mPipeHandle = nullptr;  // HANDLE (INVALID_HANDLE_VALUE when disconnected)
    uint64_t mLastConnectAttemptUs = 0;

    std::unordered_map<uint32_t, DisplayChannel> mChannels;

#ifdef _WIN32
    PFN_vkGetMemoryWin32HandlePropertiesKHR mGetMemWin32Props = nullptr;
    PFN_vkImportSemaphoreWin32HandleKHR mImportSemWin32 = nullptr;
    uint32_t mAdapterLuidLow = 0;
    int32_t mAdapterLuidHigh = 0;
    uint32_t mAdapterLuidValid = 0;
#endif
};

}  // namespace vk
}  // namespace host
}  // namespace gfxstream
