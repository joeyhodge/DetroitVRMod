#pragma once
#include "runtime/StockMultiviewLaunch.hpp"
#include <vulkan/vulkan.h>
#include <vulkan/vk_layer.h>
#include <atomic>
#include <array>
#include <span>
#include <vector>

namespace detroitvr {
struct DeviceState;
namespace mv {
// Only the known Detroit device-chain prefix can be extended. Keep the
// loader links and the tail verbatim and never mutate caller-owned storage.
struct ConditionChain {
    VkPhysicalDeviceSwapchainMaintenance1FeaturesEXT scale{};
    std::array<VkLayerDeviceCreateInfo,4> loaders{};
    VkPhysicalDeviceDescriptorIndexingFeatures indexing{};
    VkPhysicalDeviceConditionalRenderingFeaturesEXT condition{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CONDITIONAL_RENDERING_FEATURES_EXT};
    const void* link(const void* head,bool present) noexcept {
        if(!present) {
            condition.pNext=const_cast<void*>(head);
            return &condition;
        }
        auto p=static_cast<const VkBaseInStructure*>(head);
        std::array<const VkBaseInStructure*,6> prefix{};
        unsigned used=0;
        for(;p && p->sType!=condition.sType;p=p->pNext) {
            if(used==prefix.size()) return nullptr;
            prefix[used++]=p;
        }
        if(!p) return nullptr;
        auto& original=*reinterpret_cast<const VkPhysicalDeviceConditionalRenderingFeaturesEXT*>(p);
        if(original.conditionalRendering && original.inheritedConditionalRendering) return head;
        condition.pNext=original.pNext;
        void* top=&condition;
        unsigned layers=0;
        while(used) {
            p=prefix[--used];
            if(p->sType==VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO && layers<loaders.size()) {
                auto& copy=loaders[layers++];
                copy=*reinterpret_cast<const VkLayerDeviceCreateInfo*>(p);
                copy.pNext=top;top=&copy;
            } else if(p->sType==VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_FEATURES && !indexing.sType) {
                indexing=*reinterpret_cast<const VkPhysicalDeviceDescriptorIndexingFeatures*>(p);
                indexing.pNext=top;top=&indexing;
            } else if(p->sType==VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SWAPCHAIN_MAINTENANCE_1_FEATURES_EXT && !scale.sType) {
                scale=*reinterpret_cast<const VkPhysicalDeviceSwapchainMaintenance1FeaturesEXT*>(p);
                scale.pNext=top;top=&scale;
            } else return nullptr;
        }
        return top;
    }
};
struct Request {
    PFN_vkGetPhysicalDeviceMemoryProperties2 budgetQuery{};
    VkPhysicalDeviceMultiviewFeatures features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTIVIEW_FEATURES};
    ConditionChain chain{};
    bool indirect{};
    bool quality{},largeGuides{};
    Trial scope{};
    const char* reason{};
    unsigned mode{},maxInstance{};
    std::vector<const char*> extensions;
    void prepare(VkInstance,PFN_vkGetInstanceProcAddr,VkPhysicalDevice,uint32_t,VkDeviceCreateInfo&,uint32_t) noexcept;
};
inline std::atomic_uint mode{};
inline bool observing() noexcept {
    return mode.load(std::memory_order_relaxed)!=0 && status.load(std::memory_order_relaxed)!=Status::Fallback;
}
inline bool enabled() noexcept { return mode.load(std::memory_order_relaxed)==2; }
// Keep enabled() true while draining: deferred original commands and
// recording-scoped leases still need the end/reset/free hooks.
inline bool tracking() noexcept {return enabled() && observing();}
inline bool accepting() noexcept {
    const auto current=status.load(std::memory_order_relaxed);
    return enabled() && current!=Status::Fallback && current!=Status::Cooling;
}
void open(const DeviceState&,const Request&) noexcept;
void close(VkDevice) noexcept;
void buffer(VkDevice,VkBuffer,const VkBufferCreateInfo*) noexcept;
void image(VkDevice,VkImage,const VkImageCreateInfo*) noexcept;
void view(VkDevice,VkImageView,const VkImageViewCreateInfo*) noexcept;
void framebuffer(VkDevice,VkFramebuffer,const VkFramebufferCreateInfo*) noexcept;
void pass(VkDevice,VkRenderPass,const VkRenderPassCreateInfo*) noexcept;
void inspect(VkCommandBuffer,const VkRenderPassBeginInfo&,VkSubpassContents) noexcept;
struct Program {
    VkRenderPass pass{};
    VkPipeline handle{};
    VkPipelineLayout layout{};
    uint32_t vertices{},dynamic{};
    unsigned colorLocations{};
    bool writesDepthStencil{};
};
Program candidate(const VkGraphicsPipelineCreateInfo&) noexcept;
// Hand related pipelines to the driver together with our internally
// synchronized private cache, never Detroit's cache. Vulkan can return
// an error and STILL create either element. Never publish a pair alone.
template<class Api> VkPipeline create_pair(const Api& a,VkDevice device,
    const VkGraphicsPipelineCreateInfo& native,const VkGraphicsPipelineCreateInfo& stereo,
    VkPipeline& paired,VkPipelineCache cache=VK_NULL_HANDLE) noexcept {
    const VkGraphicsPipelineCreateInfo infos[]{native,stereo};
    VkPipeline out[2]{};
    const auto status=a.CreateGraphicsPipelines(device,cache,2,infos,nullptr,out);
    paired={};
    if(out[0]) {
        paired=out[1];
        return out[0];
    }
    if(out[1]) a.DestroyPipeline(device,out[1],nullptr);
    if(status!=VK_ERROR_DEVICE_LOST)
        a.CreateGraphicsPipelines(device,cache,1,&native,nullptr,out);
    return out[0];
}
bool inherit(const VkCommandBufferBeginInfo&) noexcept;
void begin(VkCommandBuffer,const VkCommandBufferBeginInfo&,bool) noexcept;
void allocated(VkDevice,VkCommandPool,VkCommandBufferLevel,std::span<const VkCommandBuffer>) noexcept;
void reset_pool(VkDevice,VkCommandPool,bool) noexcept;
void forget(VkDevice,VkCommandPool,std::span<const VkCommandBuffer>) noexcept;
void finish(VkCommandBuffer,VkResult) noexcept;
void reject(VkCommandBuffer,const char* reason="unsupported command",bool excludePrimary=false) noexcept;
void index(VkCommandBuffer,VkBuffer,VkDeviceSize,VkIndexType) noexcept;
void vertices(VkCommandBuffer,uint32_t,uint32_t,const VkBuffer*,const VkDeviceSize*) noexcept;
void sets(VkCommandBuffer,VkPipelineBindPoint,VkPipelineLayout,uint32_t,uint32_t,const VkDescriptorSet*,uint32_t,const uint32_t*) noexcept;
void stencil(VkCommandBuffer,VkDynamicState,VkStencilFaceFlags,uint32_t) noexcept;
void bias(VkCommandBuffer,float,float,float) noexcept;
void blend(VkCommandBuffer,const float*) noexcept;
struct Indexed {
    uint32_t count{},instances{},first{};
    int32_t base{};
    uint32_t start{};
    VkBuffer indirect{};
    VkDeviceSize offset{};
    uint32_t stride{};
};
void draw(VkCommandBuffer,const Program&,VkBuffer,VkDeviceSize,const VkViewport*,const VkRect2D*,
          uint64_t,const Indexed&) noexcept;
bool defer(VkCommandBuffer,std::span<const VkCommandBuffer>) noexcept;
struct Count {uint32_t passes{},depth{},opaque{};};
Count end(VkCommandBuffer) noexcept;
}
}
