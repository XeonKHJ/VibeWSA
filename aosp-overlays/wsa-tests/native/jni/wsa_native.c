#include <android/hardware_buffer.h>
#include <jni.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>
#include <vulkan/vulkan_android.h>

#if defined(__x86_64__)
#define WSA_NATIVE_ABI "x86_64"
#elif defined(__aarch64__)
#define WSA_NATIVE_ABI "arm64-v8a"
#else
#define WSA_NATIVE_ABI "unknown"
#endif

JNIEXPORT jstring JNICALL
Java_org_wsa_probe_nativeprobe_MainActivity_nativeProbe(JNIEnv *env, jclass type) {
    (void)type;
    return (*env)->NewStringUTF(env, "native-ok abi=" WSA_NATIVE_ABI);
}

static const char *vulkan_result_name(VkResult result) {
    switch (result) {
        case VK_SUCCESS:
            return "success";
        case VK_INCOMPLETE:
            return "incomplete";
        case VK_ERROR_INITIALIZATION_FAILED:
            return "initialization-failed";
        case VK_ERROR_DEVICE_LOST:
            return "device-lost";
        case VK_ERROR_MEMORY_MAP_FAILED:
            return "memory-map-failed";
        case VK_ERROR_FEATURE_NOT_PRESENT:
            return "feature-not-present";
        case VK_ERROR_INCOMPATIBLE_DRIVER:
            return "incompatible-driver";
        case VK_ERROR_OUT_OF_HOST_MEMORY:
            return "out-of-host-memory";
        case VK_ERROR_OUT_OF_DEVICE_MEMORY:
            return "out-of-device-memory";
        default:
            return "error";
    }
}

static uint32_t find_memory_type(
        VkPhysicalDevice physical_device, uint32_t required_type_bits) {
    VkPhysicalDeviceMemoryProperties properties;
    vkGetPhysicalDeviceMemoryProperties(physical_device, &properties);
    for (uint32_t i = 0; i < properties.memoryTypeCount; i++) {
        if ((required_type_bits & (1u << i)) != 0 &&
            (properties.memoryTypes[i].propertyFlags &
             VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) != 0) {
            return i;
        }
    }
    return UINT32_MAX;
}

JNIEXPORT jstring JNICALL
Java_org_wsa_probe_nativeprobe_MainActivity_nativeGpuProbe(
        JNIEnv *env, jclass type) {
    (void)type;
    char output[768];
    VkApplicationInfo application = {
        .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
        .pApplicationName = "WsaNativeProbe",
        .applicationVersion = 1,
        .pEngineName = "wsa",
        .engineVersion = 1,
        .apiVersion = VK_API_VERSION_1_1,
    };
    VkInstanceCreateInfo instance_info = {
        .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
        .pApplicationInfo = &application,
    };
    VkInstance instance = VK_NULL_HANDLE;
    VkResult result = vkCreateInstance(&instance_info, NULL, &instance);
    if (result != VK_SUCCESS) {
        snprintf(
                output,
                sizeof(output),
                "vulkan-fail create-instance=%s(%d)",
                vulkan_result_name(result),
                result);
        return (*env)->NewStringUTF(env, output);
    }

    uint32_t device_count = 0;
    result = vkEnumeratePhysicalDevices(instance, &device_count, NULL);
    if (result != VK_SUCCESS || device_count == 0) {
        snprintf(output, sizeof(output), "vulkan-fail physical-devices=%u result=%s(%d)",
                 device_count, vulkan_result_name(result), result);
        vkDestroyInstance(instance, NULL);
        return (*env)->NewStringUTF(env, output);
    }
    VkPhysicalDevice *devices =
            calloc(device_count, sizeof(*devices));
    if (devices == NULL) {
        snprintf(output, sizeof(output), "vulkan-fail host-memory");
        vkDestroyInstance(instance, NULL);
        return (*env)->NewStringUTF(env, output);
    }
    result = vkEnumeratePhysicalDevices(instance, &device_count, devices);
    VkPhysicalDevice selected = VK_NULL_HANDLE;
    VkPhysicalDeviceProperties selected_properties = {};
    uint32_t queue_family = UINT32_MAX;
    if (result == VK_SUCCESS) {
        for (uint32_t d = 0; d < device_count; d++) {
            VkPhysicalDeviceProperties properties;
            vkGetPhysicalDeviceProperties(devices[d], &properties);
            if (properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU) {
                continue;
            }
            uint32_t queue_count = 0;
            vkGetPhysicalDeviceQueueFamilyProperties(devices[d], &queue_count, NULL);
            VkQueueFamilyProperties *queues =
                    calloc(queue_count, sizeof(*queues));
            if (queues == NULL) {
                continue;
            }
            vkGetPhysicalDeviceQueueFamilyProperties(
                    devices[d], &queue_count, queues);
            for (uint32_t q = 0; q < queue_count; q++) {
                if (queues[q].queueCount > 0 &&
                    (queues[q].queueFlags & VK_QUEUE_GRAPHICS_BIT) != 0) {
                    selected = devices[d];
                    selected_properties = properties;
                    queue_family = q;
                    break;
                }
            }
            free(queues);
            if (selected != VK_NULL_HANDLE) {
                break;
            }
        }
    }
    free(devices);
    if (selected == VK_NULL_HANDLE) {
        snprintf(output, sizeof(output),
                 "vulkan-fail no-hardware-device physical-devices=%u",
                 device_count);
        vkDestroyInstance(instance, NULL);
        return (*env)->NewStringUTF(env, output);
    }

    uint32_t extension_count = 0;
    VkResult extension_result = vkEnumerateDeviceExtensionProperties(
            selected, NULL, &extension_count, NULL);
    VkExtensionProperties *extensions = NULL;
    int supports_android_hardware_buffer = 0;
    if (extension_result == VK_SUCCESS && extension_count > 0) {
        extensions = calloc(extension_count, sizeof(*extensions));
        if (extensions != NULL) {
            extension_result = vkEnumerateDeviceExtensionProperties(
                    selected, NULL, &extension_count, extensions);
            for (uint32_t i = 0;
                 extension_result == VK_SUCCESS && i < extension_count;
                 i++) {
                if (strcmp(
                            extensions[i].extensionName,
                            VK_ANDROID_EXTERNAL_MEMORY_ANDROID_HARDWARE_BUFFER_EXTENSION_NAME) ==
                        0) {
                    supports_android_hardware_buffer = 1;
                    break;
                }
            }
        } else {
            extension_result = VK_ERROR_OUT_OF_HOST_MEMORY;
        }
    }
    free(extensions);
    if (extension_result != VK_SUCCESS || !supports_android_hardware_buffer) {
        snprintf(
                output,
                sizeof(output),
                "vulkan-fail ahardwarebuffer-extension=%s(%d) supported=%d device=%s",
                vulkan_result_name(extension_result),
                extension_result,
                supports_android_hardware_buffer,
                selected_properties.deviceName);
        vkDestroyInstance(instance, NULL);
        return (*env)->NewStringUTF(env, output);
    }

    float priority = 1.0f;
    VkDeviceQueueCreateInfo queue_info = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
        .queueFamilyIndex = queue_family,
        .queueCount = 1,
        .pQueuePriorities = &priority,
    };
    VkDeviceCreateInfo device_info = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
        .queueCreateInfoCount = 1,
        .pQueueCreateInfos = &queue_info,
        .enabledExtensionCount = 1,
        .ppEnabledExtensionNames = (const char *const[]) {
            VK_ANDROID_EXTERNAL_MEMORY_ANDROID_HARDWARE_BUFFER_EXTENSION_NAME,
        },
    };
    VkDevice device = VK_NULL_HANDLE;
    result = vkCreateDevice(selected, &device_info, NULL, &device);
    if (result != VK_SUCCESS) {
        snprintf(output, sizeof(output), "vulkan-fail create-device=%s(%d) device=%s",
                 vulkan_result_name(result), result, selected_properties.deviceName);
        vkDestroyInstance(instance, NULL);
        return (*env)->NewStringUTF(env, output);
    }

    const char *stage = "allocate-ahardwarebuffer";
    AHardwareBuffer *hardware_buffer = NULL;
    AHardwareBuffer_Desc buffer_desc = {
        .width = 64,
        .height = 64,
        .layers = 1,
        .format = AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM,
        .usage = AHARDWAREBUFFER_USAGE_GPU_COLOR_OUTPUT |
                 AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE,
    };
    int buffer_result = AHardwareBuffer_allocate(&buffer_desc, &hardware_buffer);
    if (buffer_result != 0 || hardware_buffer == NULL) {
        result = VK_ERROR_INITIALIZATION_FAILED;
    }

    PFN_vkGetAndroidHardwareBufferPropertiesANDROID get_buffer_properties =
            (PFN_vkGetAndroidHardwareBufferPropertiesANDROID)
                    vkGetDeviceProcAddr(
                            device,
                            "vkGetAndroidHardwareBufferPropertiesANDROID");
    VkAndroidHardwareBufferFormatPropertiesANDROID buffer_format = {
        .sType = VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_FORMAT_PROPERTIES_ANDROID,
    };
    VkAndroidHardwareBufferPropertiesANDROID buffer_properties = {
        .sType = VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_PROPERTIES_ANDROID,
        .pNext = &buffer_format,
    };
    if (result == VK_SUCCESS) {
        stage = "query-ahardwarebuffer";
        if (get_buffer_properties == NULL) {
            result = VK_ERROR_EXTENSION_NOT_PRESENT;
        } else {
            result = get_buffer_properties(
                    device, hardware_buffer, &buffer_properties);
        }
    }

    VkExternalFormatANDROID external_format = {
        .sType = VK_STRUCTURE_TYPE_EXTERNAL_FORMAT_ANDROID,
        .externalFormat = buffer_format.externalFormat,
    };
    VkExternalMemoryImageCreateInfo external_memory_image = {
        .sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO,
        .pNext = buffer_format.externalFormat == 0 ? NULL : &external_format,
        .handleTypes =
                VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID,
    };
    VkImage image = VK_NULL_HANDLE;
    VkImageCreateInfo image_info = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .pNext = &external_memory_image,
        .imageType = VK_IMAGE_TYPE_2D,
        .format = buffer_format.format,
        .extent = {64, 64, 1},
        .mipLevels = 1,
        .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                 VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                 VK_IMAGE_USAGE_SAMPLED_BIT,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
    };
    if (result == VK_SUCCESS) {
        stage = "create-importable-image";
        if (buffer_format.format == VK_FORMAT_UNDEFINED) {
            result = VK_ERROR_FORMAT_NOT_SUPPORTED;
        } else {
            result = vkCreateImage(device, &image_info, NULL, &image);
        }
    }
    VkDeviceMemory memory = VK_NULL_HANDLE;
    uint32_t memory_type = UINT32_MAX;
    if (result == VK_SUCCESS) {
        stage = "import-ahardwarebuffer";
        memory_type = find_memory_type(
                selected, buffer_properties.memoryTypeBits);
        if (memory_type != UINT32_MAX) {
            VkImportAndroidHardwareBufferInfoANDROID import_buffer = {
                .sType =
                        VK_STRUCTURE_TYPE_IMPORT_ANDROID_HARDWARE_BUFFER_INFO_ANDROID,
                .buffer = hardware_buffer,
            };
            VkMemoryDedicatedAllocateInfo dedicated_allocation = {
                .sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO,
                .pNext = &import_buffer,
                .image = image,
            };
            VkMemoryAllocateInfo allocation = {
                .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                .pNext = &dedicated_allocation,
                .allocationSize = buffer_properties.allocationSize,
                .memoryTypeIndex = memory_type,
            };
            result = vkAllocateMemory(device, &allocation, NULL, &memory);
        } else {
            result = VK_ERROR_FEATURE_NOT_PRESENT;
        }
    }
    if (result == VK_SUCCESS) {
        stage = "bind-ahardwarebuffer";
        result = vkBindImageMemory(device, image, memory, 0);
    }

    VkCommandPool command_pool = VK_NULL_HANDLE;
    VkCommandBuffer command = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    if (result == VK_SUCCESS) {
        stage = "create-command-pool";
        VkCommandPoolCreateInfo pool_info = {
            .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
            .queueFamilyIndex = queue_family,
        };
        result = vkCreateCommandPool(device, &pool_info, NULL, &command_pool);
    }
    if (result == VK_SUCCESS) {
        stage = "allocate-command-buffer";
        VkCommandBufferAllocateInfo command_info = {
            .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
            .commandPool = command_pool,
            .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
            .commandBufferCount = 1,
        };
        result = vkAllocateCommandBuffers(device, &command_info, &command);
    }
    if (result == VK_SUCCESS) {
        stage = "record-clear";
        VkCommandBufferBeginInfo begin = {
            .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        };
        result = vkBeginCommandBuffer(command, &begin);
    }
    if (result == VK_SUCCESS) {
        VkImageMemoryBarrier barrier = {
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
            .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = image,
            .subresourceRange = {
                VK_IMAGE_ASPECT_COLOR_BIT,
                0,
                1,
                0,
                1,
            },
            .srcAccessMask = 0,
            .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
        };
        vkCmdPipelineBarrier(
                command,
                VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                VK_PIPELINE_STAGE_TRANSFER_BIT,
                0,
                0,
                NULL,
                0,
                NULL,
                1,
                &barrier);
        VkClearColorValue color = {{0.0f, 0.0f, 1.0f, 1.0f}};
        VkImageSubresourceRange range = {
            VK_IMAGE_ASPECT_COLOR_BIT,
            0,
            1,
            0,
            1,
        };
        vkCmdClearColorImage(
                command,
                image,
                VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                &color,
                1,
                &range);
        result = vkEndCommandBuffer(command);
    }
    if (result == VK_SUCCESS) {
        stage = "create-fence";
        VkFenceCreateInfo fence_info = {
            .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO,
        };
        result = vkCreateFence(device, &fence_info, NULL, &fence);
    }
    if (result == VK_SUCCESS) {
        stage = "submit";
        VkQueue queue;
        vkGetDeviceQueue(device, queue_family, 0, &queue);
        VkSubmitInfo submit = {
            .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
            .commandBufferCount = 1,
            .pCommandBuffers = &command,
        };
        result = vkQueueSubmit(queue, 1, &submit, fence);
    }
    if (result == VK_SUCCESS) {
        stage = "wait";
        result = vkWaitForFences(device, 1, &fence, VK_TRUE, 5 * 1000 * 1000LL);
    }

    snprintf(
            output,
            sizeof(output),
            "vulkan-%s device=%s vendor=0x%04x type=%u "
            "ahardwarebuffer=%s format=%d memory-type=%u "
            "gpu-submit=%s stage=%s",
            result == VK_SUCCESS ? "ok" : "fail",
            selected_properties.deviceName,
            selected_properties.vendorID,
            selected_properties.deviceType,
            hardware_buffer != NULL ? "allocated" : "unavailable",
            buffer_format.format,
            memory_type,
            vulkan_result_name(result),
            stage);
    if (fence != VK_NULL_HANDLE) {
        vkDestroyFence(device, fence, NULL);
    }
    if (command_pool != VK_NULL_HANDLE) {
        vkDestroyCommandPool(device, command_pool, NULL);
    }
    if (image != VK_NULL_HANDLE) {
        vkDestroyImage(device, image, NULL);
    }
    if (memory != VK_NULL_HANDLE) {
        vkFreeMemory(device, memory, NULL);
    }
    vkDeviceWaitIdle(device);
    if (hardware_buffer != NULL) {
        AHardwareBuffer_release(hardware_buffer);
    }
    vkDestroyDevice(device, NULL);
    vkDestroyInstance(instance, NULL);
    return (*env)->NewStringUTF(env, output);
}
