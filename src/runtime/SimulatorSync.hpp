#pragma once
#include <vulkan/vulkan.h>
#include <algorithm>
#include <string_view>
#include <vector>

namespace detroitvr::xr_vk {

// Simulator 1.7.1 imports its D3D12 fence on the application's VkDevice.
// Its enable2 function adds extension names, but does not enable features.
// Keep the feature alive through either device creation call.
struct SimulatorSync {
    enum class Route { Unchanged, Cpu, Extension, Core };
    VkPhysicalDeviceTimelineSemaphoreFeatures timeline{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES};

    template<class List,class Query>
    Route probe(std::string_view runtime,bool cpu,uint32_t api,List list,Query query) {
        if(runtime!="OpenXR Simulator Runtime") return Route::Unchanged;
        if(cpu || api<VK_API_VERSION_1_1) return Route::Cpu;
        if(api<VK_API_VERSION_1_2) {
            uint32_t n{};
            if(list(&n,nullptr)!=VK_SUCCESS || !n || n>4096) return Route::Cpu;
            std::vector<VkExtensionProperties> extensions(n);
            if(list(&n,extensions.data())!=VK_SUCCESS || n>extensions.size()) return Route::Cpu;
            if(std::none_of(extensions.begin(),extensions.begin()+n,[](const auto& e) {
                return std::string_view(e.extensionName)==VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME;
            })) return Route::Cpu;
        }
        VkPhysicalDeviceFeatures2 supported{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,&timeline};
        timeline.timelineSemaphore=VK_FALSE;
        query(&supported);
        if(!timeline.timelineSemaphore) return Route::Cpu;
        return api<VK_API_VERSION_1_2 ? Route::Extension : Route::Core;
    }
};
} // namespace detroitvr::xr_vk
