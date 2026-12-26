#pragma once
#include "runtime/StockFraming.hpp"
#include <vulkan/vulkan.h>
#include <array>
#include <cmath>
#include <cstdint>

namespace detroitvr::gpu {
// There is no motion field for the final color (it includes text). If
// either eye moved appreciably, seed both histories from the current pair.
struct EyePose {
    std::array<float,3> position{};
    std::array<float,4> orientation{0,0,0,1};
    bool operator==(const EyePose&) const = default;
    bool near_pose(const EyePose& old) const noexcept {
        float distance{},a{},b{},dot{};
        for(size_t i=0;i<position.size();++i) {
            const float d=position[i]-old.position[i];
            distance+=d*d;
        }
        for(size_t i=0;i<orientation.size();++i) {
            const float q=orientation[i],p=old.orientation[i];
            a+=q*q;b+=p*p;dot+=q*p;
        }
        // 5 mm / 0.5 degrees. q and -q describe the same orientation.
        return distance<=0.005f*0.005f && std::abs(a-1.f)<0.002f && std::abs(b-1.f)<0.002f &&
            dot*dot>=0.99998096f*a*b;
    }
};

struct Shot {
    uint64_t session{},space{},camera{},generation{},cut{},swapchain{},schedule{},first{},last{};
    int64_t display{};
    StockCameraTuning tuning{};
    std::array<float,8> fov{};
    std::array<EyePose,2> eyes{};
    bool operator==(const Shot&) const = default;
    bool follows(const Shot& old) const noexcept {
        if(!session || !space || !camera || !generation || !cut || !swapchain || !schedule || !first ||
           last<first || last-first>1 || old.last<old.first || last-first!=old.last-old.first ||
           schedule<=old.schedule || schedule-old.schedule!=1 || first<=old.last || first-old.last!=1 ||
           old.display<=0 || display<=old.display || display-old.display>65'000'000) return false;
        return session==old.session && space==old.space && camera==old.camera && generation==old.generation &&
            cut==old.cut && swapchain==old.swapchain && tuning==old.tuning && fov==old.fov &&
            eyes[0].near_pose(old.eyes[0]) && eyes[1].near_pose(old.eyes[1]);
    }
};

struct Shape {
    uint32_t pitch{},stride{},left0{},right0{},width{},height{},dst_width{},reuse{};
    uint32_t vignette{},clarity{};
    bool operator==(const Shape&) const = default;
    static Shape make(VkExtent2D src,VkRect2D area,bool packed,uint32_t max_width,bool expand) noexcept {
        if(!src.width || !src.height || src.width>16384 || src.height>16384 ||
            !area.extent.width || !area.extent.height || area.offset.x<0 || area.offset.y<0 ||
            area.extent.width>src.width || area.extent.height>src.height ||
            uint32_t(area.offset.x)>src.width-area.extent.width || uint32_t(area.offset.y)>src.height-area.extent.height)
            return {};
        const auto width=area.extent.width/(packed ? 2u : 1u);
        const auto left=uint32_t(area.offset.y)*src.width+uint32_t(area.offset.x);
        const auto right=left+(packed ? area.extent.width-width : src.width*src.height);
        uint32_t out=width;
        if(packed && expand && max_width>width) out=max_width<width*2 ? max_width : width*2;
        return {src.width,src.width*src.height,left,right,width,area.extent.height,out,0};
    }
};

struct History {
    Shot last{};
    Shape layout{};
    bool accepted{};
    bool begin(Shot next,Shape shape) noexcept {
        const bool reuse=accepted && shape==layout && next.follows(last);
        accepted=false;
        last=next;
        layout=shape;
        return reuse;
    }
    void delivered(uint64_t schedule,uint64_t first,bool timely) noexcept {
        accepted=timely && schedule && schedule==last.schedule && first && first==last.first;
    }
};

// Opt-in. Only shed the history filter, never vary the lens, eye layout,
// or reconstruction width. Outliers (including one-off cuts) don't count.
struct ResolveBudget {
    bool adaptive{},paused{};
    uint32_t expensive{},light{};
    void sample(double ms,uint32_t hz_x10) noexcept {
        if(!adaptive || !(ms>0 && ms<1000)) return;
        const auto limit=hz_x10>=600 && hz_x10<=1440 ? 1800.0/hz_x10 : 2.0;
        if(!paused) {
            expensive=ms>limit ? expensive+1 : 0;
            if(expensive>=8) {paused=true; light=0;}
        } else {
            light=ms<.55*limit ? light+1 : 0;
            if(light>=180) {paused=false; expensive=0;}
        }
    }
};

struct Resolve {
    // Optics and the engine's private history never touch these allocations.
    // Only a stereo pair acknowledged by xrEndFrame can seed the next pass.
    VkDevice device{};
    PFN_vkGetDeviceProcAddr get{};
    VkDeviceSize bytes{};
    VkBuffer source{},result{};
    VkDeviceMemory input_mem{},output_mem{};
    VkDescriptorPool pool{};
    VkDescriptorSetLayout layout{};
    VkDescriptorSet set{};
    VkPipelineLayout pipeline_layout{};
    VkPipeline pipeline{};
    PFN_vkUpdateDescriptorSets update{};
    PFN_vkCmdCopyBuffer copy{};
    PFN_vkCmdBindPipeline bind{};
    PFN_vkCmdBindDescriptorSets descriptor{};
    PFN_vkCmdPushConstants push{};
    PFN_vkCmdDispatch dispatch{};
    PFN_vkCmdPipelineBarrier barrier{};
    History history{};
    ResolveBudget budget{};
    bool expand{},temporal{},clarity{};

    template<class T> T fn(const char* name) const {return reinterpret_cast<T>(get(device,name));}
    bool warm(VkDevice,PFN_vkGetDeviceProcAddr);
    void release_images();
    bool prepare(VkDevice,PFN_vkGetDeviceProcAddr,const VkPhysicalDeviceMemoryProperties&,VkDeviceSize);
    void release();
    void record(VkCommandBuffer,const std::array<VkBuffer,2>&,const std::array<VkDeviceSize,2>&,bool,Shape,
                bool direct=false,bool mono=false);
};
} // namespace detroitvr::gpu
