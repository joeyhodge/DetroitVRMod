#pragma once
#include <vulkan/vulkan.h>
#include <algorithm>
#include <array>
#include <cstring>
#include <vector>

namespace detroitvr::gpu {
struct Access {
    bool enabled{};
    std::array<uint8_t,VK_UUID_SIZE> device{},driver{};
    bool storage{};
    bool matches(const Access& rhs) const noexcept {
        return enabled && rhs.enabled && device==rhs.device && driver==rhs.driver &&
            device!=decltype(device){} && driver!=decltype(driver){};
    }
};

inline constexpr auto handle=VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT;
inline constexpr auto sem_handle=VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_WIN32_BIT;
inline constexpr VkBufferUsageFlags usage=VK_BUFFER_USAGE_TRANSFER_SRC_BIT|VK_BUFFER_USAGE_TRANSFER_DST_BIT;
inline constexpr const char* required[]{"VK_KHR_external_memory_win32","VK_KHR_external_semaphore_win32"};

// Both the instance and physical device must allow the core 1.1 queries.
// Never derive compatibility from an adapter's human-readable name.
inline Access probe(VkInstance instance,uint32_t version,PFN_vkGetInstanceProcAddr proc,VkPhysicalDevice pd) {
    if(!proc || !instance || !pd || version<VK_API_VERSION_1_1) return {};
    const auto props=reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2>(proc(instance,"vkGetPhysicalDeviceProperties2"));
    const auto list=reinterpret_cast<PFN_vkEnumerateDeviceExtensionProperties>(proc(instance,"vkEnumerateDeviceExtensionProperties"));
    const auto buffer=reinterpret_cast<PFN_vkGetPhysicalDeviceExternalBufferProperties>(proc(instance,"vkGetPhysicalDeviceExternalBufferProperties"));
    const auto sem=reinterpret_cast<PFN_vkGetPhysicalDeviceExternalSemaphoreProperties>(proc(instance,"vkGetPhysicalDeviceExternalSemaphoreProperties"));
    if(!props || !list || !buffer || !sem) return {};
    VkPhysicalDeviceIDProperties ids{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
    VkPhysicalDeviceProperties2 properties{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,&ids};
    props(pd,&properties);
    if(properties.properties.apiVersion<VK_API_VERSION_1_1) return {};
    uint32_t count{};
    if(list(pd,nullptr,&count,nullptr)!=VK_SUCCESS || !count || count>4096) return {};
    std::vector<VkExtensionProperties> extensions(count);
    if(list(pd,nullptr,&count,extensions.data())!=VK_SUCCESS) return {};
    for(const auto name:required)
        if(std::none_of(extensions.begin(),extensions.end(),[&](auto& p){return !std::strcmp(name,p.extensionName);})) return {};
    VkPhysicalDeviceExternalBufferInfo info{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_BUFFER_INFO};
    info.usage=usage;
    info.handleType=handle;
    VkExternalBufferProperties b{VK_STRUCTURE_TYPE_EXTERNAL_BUFFER_PROPERTIES};
    buffer(pd,&info,&b);
    VkPhysicalDeviceExternalSemaphoreInfo si{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_SEMAPHORE_INFO};
    si.handleType=sem_handle;
    VkExternalSemaphoreProperties s{VK_STRUCTURE_TYPE_EXTERNAL_SEMAPHORE_PROPERTIES};
    sem(pd,&si,&s);
    constexpr auto mem_flags=VK_EXTERNAL_MEMORY_FEATURE_EXPORTABLE_BIT|VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT;
    constexpr auto sem_flags=VK_EXTERNAL_SEMAPHORE_FEATURE_EXPORTABLE_BIT|VK_EXTERNAL_SEMAPHORE_FEATURE_IMPORTABLE_BIT;
    if((b.externalMemoryProperties.externalMemoryFeatures&mem_flags)!=mem_flags ||
       (s.externalSemaphoreFeatures&sem_flags)!=sem_flags) return {};
    // A transfer-only import remains usable even on drivers that don't
    // support exposing the same allocation to a storage descriptor.
    Access out{true};
    info.usage|=VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    b.externalMemoryProperties={};
    buffer(pd,&info,&b);
    out.storage=(b.externalMemoryProperties.externalMemoryFeatures&mem_flags)==mem_flags;
    std::copy_n(ids.deviceUUID,VK_UUID_SIZE,out.device.begin());
    std::copy_n(ids.driverUUID,VK_UUID_SIZE,out.driver.begin());
    return out;
}
} // namespace detroitvr::gpu
