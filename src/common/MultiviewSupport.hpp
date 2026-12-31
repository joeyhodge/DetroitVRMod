#pragma once
#include <vulkan/vulkan.h>

#include <string_view>
#include <vector>

namespace detroitvr::mv {
// The runtime adapter is advisory. Always repeat the check on Detroit's
// actual physical device, then validate its enabled features and queues.
struct Support {
    uint32_t views{},viewports{},maxInstance{};
    bool multiview{},multiViewport{},viewportIndex{},conditional{},budget{};
    uint32_t storageRange{};

    constexpr const char* unavailable() const noexcept {
        if(!multiview || views<2) return "requires two Vulkan multiview views";
        if(!multiViewport || viewports<2) return "requires two Vulkan viewports";
        if(!viewportIndex) return "missing VK_EXT_shader_viewport_index_layer";
        return nullptr;
    }
};

inline const char* probe(VkInstance instance,PFN_vkGetInstanceProcAddr get,VkPhysicalDevice gpu,
                         uint32_t api,Support& out) noexcept try {
    out={};
    if(!get || api<VK_API_VERSION_1_1) return "requires Vulkan 1.1 device queries";
    auto features=reinterpret_cast<PFN_vkGetPhysicalDeviceFeatures2>(get(instance,"vkGetPhysicalDeviceFeatures2"));
    auto properties=reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2>(get(instance,"vkGetPhysicalDeviceProperties2"));
    auto enumerate=reinterpret_cast<PFN_vkEnumerateDeviceExtensionProperties>(
        get(instance,"vkEnumerateDeviceExtensionProperties"));
    if(!features || !properties || !enumerate) return "Vulkan device queries unavailable";
    VkPhysicalDeviceMultiviewProperties limits{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTIVIEW_PROPERTIES};
    VkPhysicalDeviceProperties2 props{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,&limits};
    properties(gpu,&props);
    if(props.properties.apiVersion<VK_API_VERSION_1_1) return "requires a Vulkan 1.1 device";
    VkPhysicalDeviceMultiviewFeatures supported{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTIVIEW_FEATURES};
    VkPhysicalDeviceFeatures2 query{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,&supported};
    features(gpu,&query);
    out.views=limits.maxMultiviewViewCount;
    out.maxInstance=limits.maxMultiviewInstanceIndex;
    out.viewports=props.properties.limits.maxViewports;
    out.storageRange=props.properties.limits.maxStorageBufferRange;
    out.multiview=supported.multiview!=VK_FALSE;
    out.multiViewport=query.features.multiViewport!=VK_FALSE;
    uint32_t count{};
    if(enumerate(gpu,nullptr,&count,nullptr)!=VK_SUCCESS || !count) return "cannot query Vulkan extensions";
    std::vector<VkExtensionProperties> names(count);
    if(enumerate(gpu,nullptr,&count,names.data())!=VK_SUCCESS) return "incomplete Vulkan extension list";
    for(uint32_t i=0;i<count;++i) {
        const std::string_view name=names[i].extensionName;
        out.viewportIndex|=name==VK_EXT_SHADER_VIEWPORT_INDEX_LAYER_EXTENSION_NAME;
        out.conditional|=name==VK_EXT_CONDITIONAL_RENDERING_EXTENSION_NAME;
        out.budget|=name==VK_EXT_MEMORY_BUDGET_EXTENSION_NAME;
    }
    return out.unavailable();
} catch(...) {return "Vulkan capability probe failed";}
} // namespace detroitvr::mv
