#pragma once
#include <vulkan/vulkan.h>
#include <algorithm>
#include <cstring>
#include <vector>

namespace detroitvr::atlas {
// Add an optional feature only to the game's Native device. Keep the game's
// original feature choices, including any explicit disable, and extension list.
struct ProbeFeature {
    VkPhysicalDevicePipelineCreationCacheControlFeatures feature{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_CREATION_CACHE_CONTROL_FEATURES};
    std::vector<const char*> names;
    bool prepare(VkInstance instance,PFN_vkGetInstanceProcAddr get,VkPhysicalDevice gpu,
                 uint32_t api,VkDeviceCreateInfo& info) noexcept try {
        if(!instance || !get || !gpu || api<VK_API_VERSION_1_1) return false;
        for(auto n=static_cast<const VkBaseInStructure*>(info.pNext);n;n=n->pNext) {
            if(n->sType==feature.sType)
                return reinterpret_cast<const VkPhysicalDevicePipelineCreationCacheControlFeatures*>(n)
                    ->pipelineCreationCacheControl!=VK_FALSE;
            if(n->sType==VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES)
                return reinterpret_cast<const VkPhysicalDeviceVulkan13Features*>(n)
                    ->pipelineCreationCacheControl!=VK_FALSE;
        }
        auto query=reinterpret_cast<PFN_vkGetPhysicalDeviceFeatures2>(get(instance,"vkGetPhysicalDeviceFeatures2"));
        auto list=reinterpret_cast<PFN_vkEnumerateDeviceExtensionProperties>(
            get(instance,"vkEnumerateDeviceExtensionProperties"));
        uint32_t count{};
        if(!query || !list || list(gpu,nullptr,&count,nullptr)!=VK_SUCCESS || !count) return false;
        std::vector<VkExtensionProperties> ext(count);
        if(list(gpu,nullptr,&count,ext.data())!=VK_SUCCESS) return false;
        constexpr auto required=VK_EXT_PIPELINE_CREATION_CACHE_CONTROL_EXTENSION_NAME;
        if(std::none_of(ext.begin(),ext.end(),[&](const auto& e) {return !std::strcmp(e.extensionName,required);}))
            return false;
        VkPhysicalDeviceFeatures2 support{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,&feature};
        query(gpu,&support);
        if(!feature.pipelineCreationCacheControl) return false;
        for(unsigned i=0;i<info.enabledExtensionCount;i++) names.push_back(info.ppEnabledExtensionNames[i]);
        if(std::none_of(names.begin(),names.end(),[&](const char* e){return !std::strcmp(e,required);}))
            names.push_back(required);
        feature.pNext=const_cast<void*>(info.pNext);
        info.pNext=&feature;
        info.enabledExtensionCount=uint32_t(names.size());
        info.ppEnabledExtensionNames=names.data();
        return true;
    } catch(...) {return false;}
};

// Probe only the private clones. Never ask the game to handle COMPILE_REQUIRED.
// An individual element can succeed even when its sibling needs compilation.
struct WarmPipelines {
    VkPipeline out[2]{};
    unsigned ready{};
    template<class Api> VkResult probe(const Api& api,VkDevice device,VkPipelineCache cache,
            const VkGraphicsPipelineCreateInfo& native,const VkGraphicsPipelineCreateInfo* paired) noexcept {
        VkGraphicsPipelineCreateInfo infos[]{native,paired ? *paired:native};
        for(auto& ci:infos) ci.flags|=VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT;
        const auto status=api.CreateGraphicsPipelines(device,cache,paired ? 2u:1u,infos,nullptr,out);
        ready=unsigned(bool(out[0]))+unsigned(bool(out[1]));
        return status;
    }
    template<class Api> VkPipeline complete(const Api& api,VkDevice device,VkResult status,
            const VkGraphicsPipelineCreateInfo& native,const VkGraphicsPipelineCreateInfo* paired,
            VkPipeline& stereo,VkPipelineCache fill={}) noexcept {
        // If both are missing the caller uses the usual batched compiler.
        if(status==VK_PIPELINE_COMPILE_REQUIRED && ready==1 && paired) {
            const unsigned missing=out[0] ? 1u:0u;
            status=api.CreateGraphicsPipelines(device,fill,1,missing ? paired:&native,nullptr,&out[missing]);
        }
        if(!out[0] || status==VK_ERROR_DEVICE_LOST) {
            for(auto p:out) if(p) api.DestroyPipeline(device,p,nullptr);
            stereo={};
            return {};
        }
        stereo=out[1];
        return out[0];
    }
};
} // namespace detroitvr::atlas
