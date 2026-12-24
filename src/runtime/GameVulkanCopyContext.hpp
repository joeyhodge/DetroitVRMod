#pragma once

#include <vulkan/vulkan.h>
#include "runtime/StockGpuAccess.hpp"

namespace detroitvr {
struct GameVulkanCopyContext {
    VkPhysicalDevice physical_device{};
    VkDevice device{};
    VkQueue queue{};
    uint32_t queue_family{};
    PFN_vkGetDeviceProcAddr get_device_proc_addr{};
    PFN_vkGetPhysicalDeviceMemoryProperties get_memory_properties{};
#ifdef DETROITVR_PROFILE
    VkInstance instance{};
    PFN_vkGetInstanceProcAddr get_instance_proc_addr{};
#endif
    gpu::Access gpu_access{};
};
} // namespace detroitvr
