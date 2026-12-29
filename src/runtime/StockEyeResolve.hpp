#pragma once
#include "runtime/StockFraming.hpp"
#include <vulkan/vulkan.h>
#include <algorithm>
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
    uint32_t motion{},weight{},contrast{},strip[2]{};
    uint32_t native_light{};
    bool operator==(const Shape&) const = default;
    void subtitles(uint32_t left,uint32_t right,uint32_t level) noexcept {
        contrast=strip[0]=strip[1]=0;
        if(!pitch || !height || !left || !right || level>3) return;
        const uint32_t full=stride/pitch, crop=left0/pitch;
        auto pixels=[&](uint32_t y){return (y*full+32767u)/65535u;};
        const auto band=[&](uint32_t normalized) -> uint32_t {
            const auto a=pixels(normalized&65535u),b=pixels(normalized>>16);
            if(a<crop || b>crop+height || b<=a || b-a>(full+3)/4) return 0;
            return ((b-crop)<<16)|(a-crop);
        };
        // Never darken a guessed region or one eye on its own.
        const auto l=band(left),r=band(right);
        if(l && r) {strip[0]=l;strip[1]=r;contrast=level;}
    }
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

static_assert(sizeof(Shape)==64);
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

// Adapt only post-render work. Never resize Detroit or change its lenses
// during a shot. Reduce Native reconstruction in steps, not below source.
struct ResolveBudget {
    bool adaptive{},paused{};
    uint32_t expensive{},light{};
    uint32_t reference_hz{},step{};
    uint32_t rebounds{},probation{};
    void limit(Shape& s) const noexcept {
        if(adaptive && step && s.dst_width>s.width)
            s.dst_width=s.width+(s.dst_width-s.width)*(2-std::min(2u,step))/2;
    }
    void sample(double ms,uint32_t hz_x10) noexcept {
        if(!adaptive) return;
        if(!(ms>0 && ms<1000)) {expensive=light=0;return;}
        if(reference_hz) hz_x10=10*reference_hz;
        const auto threshold=hz_x10>=450 && hz_x10<=1440 ? 1800.0/hz_x10 : 2.0;
        expensive=ms>threshold ? expensive+1 : 0;
        light=ms<.62*threshold ? light+1 : 0;
        // When a restored level immediately overruns the GPU again, increase
        // the evidence required for the next promotion instead of pulsing.
        if(probation && !--probation) rebounds=0;
        if(expensive>=(paused ? 24u : 8u)) {
            if(probation) {rebounds=std::min(rebounds+1,2u);probation=0;}
            if(paused) step=std::min(2u,step+1);
            paused=true; expensive=0;
        } else if(paused && light>=(180u<<rebounds)) {
            if(step) --step;
            else paused=false;
            probation=60;
            light=0;
        }
        light=std::min(light,720u);
    }
};

struct Resolve {
    // Optics and the engine's private history never touch these allocations.
    // Only a stereo pair acknowledged by xrEndFrame can seed the next pass.
    VkDevice device{};
    PFN_vkGetDeviceProcAddr get{};
    VkDeviceSize bytes{};
    VkBuffer source{},result{},previous{};
    VkDeviceMemory input_mem{},output_mem{},previous_mem{};
    VkDescriptorPool pool{};
    VkDescriptorSetLayout layout{};
    VkDescriptorSet set{},alternate{};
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
    bool prepare(VkDevice,PFN_vkGetDeviceProcAddr,const VkPhysicalDeviceMemoryProperties&,VkDeviceSize,bool motion=false);
    void release();
    void record(VkCommandBuffer,const std::array<VkBuffer,2>&,const std::array<VkDeviceSize,2>&,bool,Shape,
                bool direct=false,bool mono=false);
};
} // namespace detroitvr::gpu
