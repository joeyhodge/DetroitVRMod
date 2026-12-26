#pragma once

#include "common/NativeOutput.hpp"
#include "common/Log.hpp"
#include "layer/LayerState.hpp"
#include <Windows.h>
#include <memory>
#include <sstream>
#include <string_view>

namespace detroitvr::output {

inline unsigned request() noexcept {
    wchar_t value[5]{};
    if(GetEnvironmentVariableW(L"DETROITVR_NATIVE_OUTPUT",value,5)!=4) return 0;
    const std::wstring_view mode(value);
    if(mode==L"1440") return 1440;
    if(mode==L"1296") return 1296;
    return 0;
}

inline bool device_support(const InstanceState& instance,VkPhysicalDevice physical,
                           const VkDeviceCreateInfo& info) noexcept {
    if(!instance.output_height || instance.api_version<VK_API_VERSION_1_1) return false;
    for(auto* n=static_cast<const VkBaseInStructure*>(info.pNext);n;n=n->pNext)
        if(n->sType==VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SWAPCHAIN_MAINTENANCE_1_FEATURES_EXT) return false;
    const auto get=instance.next_get_instance_proc_addr;
    const auto find=reinterpret_cast<PFN_vkEnumerateDeviceExtensionProperties>(
        get(instance.instance,"vkEnumerateDeviceExtensionProperties"));
    const auto properties=reinterpret_cast<PFN_vkGetPhysicalDeviceFeatures2>(
        get(instance.instance,"vkGetPhysicalDeviceFeatures2"));
    if(!find || !properties || !get(instance.instance,"vkGetPhysicalDeviceSurfaceCapabilities2KHR")) return false;
    uint32_t count{};
    if(find(physical,nullptr,&count,nullptr)!=VK_SUCCESS || !count || count>4096) return false;
    std::unique_ptr<VkExtensionProperties[]> names(new(std::nothrow) VkExtensionProperties[count]);
    if(!names || find(physical,nullptr,&count,names.get())!=VK_SUCCESS ||
       std::none_of(names.get(),names.get()+count,[](const auto& n){
           return std::string_view(n.extensionName)==VK_EXT_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME;
       })) return false;
    VkPhysicalDeviceSwapchainMaintenance1FeaturesEXT scaling{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SWAPCHAIN_MAINTENANCE_1_FEATURES_EXT};
    VkPhysicalDeviceFeatures2 features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,&scaling};
    properties(physical,&features);
    return scaling.swapchainMaintenance1==VK_TRUE;
}

inline bool supports_modes(const InstanceState& instance,VkPhysicalDevice gpu,
                           VkSurfaceKHR surface,VkExtent2D target) noexcept {
    const auto get=instance.next_get_instance_proc_addr;
    const auto query=reinterpret_cast<PFN_vkGetPhysicalDeviceSurfaceCapabilities2KHR>(
        get(instance.instance,"vkGetPhysicalDeviceSurfaceCapabilities2KHR"));
    const auto modes=reinterpret_cast<PFN_vkGetPhysicalDeviceSurfacePresentModesKHR>(
        get(instance.instance,"vkGetPhysicalDeviceSurfacePresentModesKHR"));
    std::array<VkPresentModeKHR,16> values{};
    uint32_t count=uint32_t(values.size());
    if(!query || !modes || modes(gpu,surface,&count,values.data())!=VK_SUCCESS || !count) return false;
    // Detroit chooses the mode before asking for the surface extent. Only
    // override it when the WSI can scale every mode that Detroit can select.
    bool fifo=false;
    for(uint32_t i=0;i<count;++i) {
        const auto mode=values[i];
        if(mode!=VK_PRESENT_MODE_FIFO_KHR && mode!=VK_PRESENT_MODE_IMMEDIATE_KHR &&
           mode!=VK_PRESENT_MODE_FIFO_RELAXED_KHR && mode!=VK_PRESENT_MODE_MAILBOX_KHR) continue;
        VkSurfacePresentModeEXT request{VK_STRUCTURE_TYPE_SURFACE_PRESENT_MODE_EXT,nullptr,mode};
        VkPhysicalDeviceSurfaceInfo2KHR info{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SURFACE_INFO_2_KHR,&request,surface};
        VkSurfacePresentScalingCapabilitiesEXT scaling{VK_STRUCTURE_TYPE_SURFACE_PRESENT_SCALING_CAPABILITIES_EXT};
        VkSurfaceCapabilities2KHR caps{VK_STRUCTURE_TYPE_SURFACE_CAPABILITIES_2_KHR,&scaling};
        if(query(gpu,&info,&caps)!=VK_SUCCESS || !supported(target,scaling)) return false;
        fifo|=mode==VK_PRESENT_MODE_FIFO_KHR;
    }
    return fifo;
}

// The engine clamps the dimensions of its framebuffer and its swapchain to
// this query. Changing only vkCreateSwapchainKHR would leave the renderer at
// the old size. The desktop is scaled *after* the eye copy by presentation.
inline VKAPI_ATTR VkResult VKAPI_CALL surface_caps(VkPhysicalDevice gpu,VkSurfaceKHR surface,
                                                   VkSurfaceCapabilitiesKHR* caps) {
    auto& layer=LayerState::instance();
    const auto instance=layer.get_instance(layer.latest_instance());
    if(!instance) return VK_ERROR_INITIALIZATION_FAILED;
    const auto next=reinterpret_cast<PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR>(
        instance->next_get_instance_proc_addr(instance->instance,"vkGetPhysicalDeviceSurfaceCapabilitiesKHR"));
    if(!next || next==surface_caps) return VK_ERROR_INITIALIZATION_FAILED;
    const auto status=next(gpu,surface,caps);
    if(status!=VK_SUCCESS || !caps || layer.is_auxiliary_runtime_call()) return status;
    const auto dev=layer.get_device(layer.primary_device());
    if(!dev || dev->physical_device!=gpu || !dev->output_scaling) return status;
    const auto target=size(instance->output_height);
    const auto desktop=caps->currentExtent;
    if(!eligible(desktop,target)) return status;
    if(!supports_modes(*instance,gpu,surface,target)) {
        log::write(log::Level::Warning,"Native output: WSI scaling unavailable, using desktop resolution");
        return status;
    }
    if(!state.advertise({dev->device,surface,{},desktop,target},GetTickCount64())) {
        log::write(log::Level::Warning,"Native output: inactive or repeated resize, using desktop resolution");
        return status;
    }
    caps->minImageExtent=caps->maxImageExtent=caps->currentExtent=target;
    std::ostringstream msg;
    msg<<"Native output: desktop="<<desktop.width<<"x"<<desktop.height<<" requested="<<target.width<<"x"<<target.height;
    log::write(log::Level::Info,msg.str());
    return status;
}

} // namespace detroitvr::output
