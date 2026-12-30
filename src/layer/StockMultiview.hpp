#pragma once
#include "runtime/StockDisplayLaunch.hpp"
#include <vulkan/vulkan.h>
#include <vulkan/vk_layer.h>
#include <atomic>
#include <array>
#include <span>
#include <vector>

namespace detroitvr {
struct DeviceState;
namespace mv {
// The portable Native route shares a schedule with WMR. Never infer the
// experiment from that schedule or carry a simulator switch into a headset.
enum class Trial { Off, Audit, Simulator, WmrDesktop, WmrQuality, WmrUltra };
template<class Read> Trial trial(StockDisplayLaunch launch,Read read) noexcept {
    const auto sim=read(L"DETROITVR_MULTIVIEW");
    const auto wmr=read(L"DETROITVR_WMR_MULTIVIEW");
    if(launch==StockDisplayLaunch::NativeFrame && !wmr && read(L"SIMXR_DATA_DIR"))
        return sim==L'2' ? Trial::Simulator : sim==L'1' ? Trial::Audit : Trial::Off;
    if(launch!=StockDisplayLaunch::NativeHeadset || !wmr || sim ||
       read(L"DETROITVR_WMR_NATIVE")!=L'1' || read(L"SIMXR_DATA_DIR") || read(L"XR_RUNTIME_JSON") ||
       read(L"DETROITVR_OPENXR_MODE") || read(L"DETROITVR_SCENE_PERCENT") ||
       read(L"DETROITVR_GPU_COPY")!=L'1' || read(L"DETROITVR_STABLE_COLOR")!=L'1' ||
       read(L"DETROITVR_EXPAND_TILES")!=L'1' || read(L"DETROITVR_ADAPTIVE_COLOR") ||
       read(L"DETROITVR_CLARITY") || read(L"DETROITVR_REPROJECT")) return Trial::Off;
    const auto output=read(L"DETROITVR_NATIVE_OUTPUT");
    if(wmr==L'1' && !output) return Trial::WmrDesktop;
    if(wmr==L'Q' && output==L'Q') return Trial::WmrQuality;
    if(wmr==L'U' && output==L'U') return Trial::WmrUltra;
    return Trial::Off;
}
constexpr bool within_extent(Trial trial,uint32_t width,uint32_t height) noexcept {
    if(!width || !height || (width&1)) return false;
    if(trial==Trial::WmrDesktop) return width<=1920 && height<=1080;
    if(trial==Trial::WmrQuality) return width==2304 && height==1296;
    if(trial==Trial::WmrUltra) return width==2560 && height==1440;
    return (trial==Trial::Simulator || trial==Trial::Audit) &&
        ((width<=2560 && height<=1440) || (width==2688 && height==1512) || (width==3072 && height==1728));
}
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
    Trial scope{};
    unsigned mode{},maxInstance{};
    std::vector<const char*> extensions;
    void prepare(VkInstance,PFN_vkGetInstanceProcAddr,VkPhysicalDevice,uint32_t,VkDeviceCreateInfo&) noexcept;
};
inline std::atomic_uint mode{};
inline bool observing() noexcept { return mode.load(std::memory_order_relaxed)!=0; }
inline bool enabled() noexcept { return mode.load(std::memory_order_relaxed)==2; }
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
