#pragma once
#include "runtime/StockFraming.hpp"
#include "common/StockReconstruction.hpp"
#include "common/StockRegions.hpp"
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
    bool near_pose(const EyePose& old,bool guided=false) const noexcept {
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
        return distance<=(guided ? .08f*.08f : .005f*.005f) && std::abs(a-1.f)<0.002f && std::abs(b-1.f)<0.002f &&
            dot*dot>=(guided ? .99240388f : .99998096f)*a*b;
    }
};

struct Shot {
    uint64_t session{},space{},camera{},generation{},cut{},swapchain{},schedule{},first{},last{};
    int64_t display{};
    StockCameraTuning tuning{};
    std::array<float,8> fov{};
    std::array<EyePose,2> eyes{};
    bool operator==(const Shot&) const = default;
    bool follows(const Shot& old,bool guided=false) const noexcept {
        if(!session || !space || !camera || !generation || !cut || !swapchain || !schedule || !first ||
           last<first || last-first>1 || old.last<old.first || last-first!=old.last-old.first ||
           schedule<=old.schedule || schedule-old.schedule!=1 || first<=old.last || first-old.last!=1 ||
           old.display<=0 || display<=old.display || display-old.display>65'000'000) return false;
        return session==old.session && space==old.space && camera==old.camera && generation==old.generation &&
            cut==old.cut && swapchain==old.swapchain && tuning==old.tuning && fov==old.fov &&
            eyes[0].near_pose(old.eyes[0],guided) && eyes[1].near_pose(old.eyes[1],guided);
    }
};

struct Shape {
    uint32_t pitch{},stride{},left0{},right0{},width{},height{},dst_width{},reuse{};
    uint32_t vignette{},clarity{};
    uint32_t motion{},weight{},contrast{},strip[2]{};
    uint32_t native_light{};
    uint32_t dst_height{},out_stride{},guidance{},reserved{};
    stock_regions::Pair hud{},mirror{},prior_hud{},prior_mirror{};
    uint32_t full_width{},full_height{};
    stock_regions::Pair overlay{};
    uint32_t rows() const noexcept {return dst_height ? dst_height : height;}
    uint32_t spacing() const noexcept {return dst_height ? out_stride : stride;}
    // Limit only the *expansion* remaining after the delivery governor.
    // Never change game resolution, exceed the output buffer or shrink
    // below the current eye's source resolution.
    void quality(unsigned preset) noexcept {
        if(!preset || preset>5 || !dst_height || dst_width<width || dst_height<height) return;
        constexpr unsigned columns[]{4,1,3,4,4,0},rows[]{4,0,0,2,4,0};
        dst_width=width+(dst_width-width)*columns[preset]/4;
        dst_height=height+(dst_height-height)*rows[preset]/4;
    }
    bool extend(uint32_t limit,VkDeviceSize capacity,bool depth) noexcept {
        if(!width || !height || !stride || dst_width<width || !pitch || !limit || capacity%4 ||
           capacity>64ull*1024*1024) return false;
        const auto y=std::max(height,std::min(limit,height*2));
        if(uint64_t(y)*dst_width+(depth ? stride/2u : 0u)>capacity/4) return false;
        dst_height=y; out_stride=uint32_t(capacity/4);
        return true;
    }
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

static_assert(sizeof(Shape)==128);
struct HudPlan {
    struct Patch {
        stock_regions::Pair masks{};
        VkRect2D rects[2]{};
        uint32_t offset{};
    };
    std::array<Patch,4> patches{};
    unsigned count{};
    // Keep separate hints, prompts and subtitles separate in both images.
    // An identical relative offset in both eye buffers avoids asymmetric
    // allocation failure. Never let a patch reach the depth history tail.
    bool make(Shape& s,uint32_t w,uint32_t h,const stock_regions::Clips& clips={}) noexcept {
        count=0;
        s.full_width=s.full_height=0;
        if(!s.dst_height || !s.out_stride || !w || !h || w>16384 || h>16384 ||
           w<s.dst_width || h<s.dst_height || (w==s.dst_width && h==s.dst_height)) return false;
        const uint64_t world=uint64_t(s.dst_width)*s.dst_height;
        uint32_t used=0;
        auto add=[&](stock_regions::Pair masks) {
            if(count==patches.size()) return;
            Patch p{masks};
            uint32_t area{};
            for(int i=0;i<2;i++) {
                auto& a=p.rects[i];
                a=stock_regions::rect(masks[i],w,h);
                if(!a.extent.width || !a.extent.height) return;
                area=std::max(area,a.extent.width*a.extent.height);
                for(unsigned j=0;j<count;j++) {
                    const auto& b=patches[j].rects[i];
                    if(a.offset.x<b.offset.x+int(b.extent.width) && b.offset.x<a.offset.x+int(a.extent.width) &&
                       a.offset.y<b.offset.y+int(b.extent.height) && b.offset.y<a.offset.y+int(a.extent.height)) return;
                }
            }
            if(used+area>w*h/4 || world+used+area+s.stride/2>s.out_stride) return;
            p.offset=uint32_t(world)+used;
            patches[count++]=p;
            used+=area;
        };
        stock_regions::Pair band{};
        for(unsigned i=0;i<2;i++)
            band[i]=stock_regions::bounds(s.width,s.height,0,s.strip[i]&65535,s.width,s.strip[i]>>16);
        add(band);
        for(auto pair:clips) add(pair);
        add(s.hud);
        if(count) {s.full_width=w;s.full_height=h;}
        return count!=0;
    }
};

struct History {
    Shot last{};
    Shape layout{};
    bool accepted{};
    reconstruction::Camera camera{};
    reconstruction::Transform transform{};
    bool begin(Shot next,Shape shape,const reconstruction::Camera* view=nullptr,Shape* dispatch=nullptr) noexcept {
        // Changes to masks invalidate the covered pixels, not the entire scene.
        // Also reject a reprojected tap inside the last delivered footprint.
        Shape check=layout;
        if(dispatch && shape.dst_height) {
            dispatch->prior_hud=layout.hud;
            dispatch->prior_mirror=layout.mirror;
            check.hud=shape.hud; check.mirror=shape.mirror;
            check.overlay=shape.overlay;
            check.full_width=shape.full_width;check.full_height=shape.full_height;
        }
        const bool reuse=accepted && shape==check && next.follows(last,shape.guidance!=0) &&
            (!shape.guidance || (view && transform.make(*view,camera,(shape.native_light>>4)!=0)));
        camera=view ? *view : reconstruction::Camera{};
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
    enum class Profile {Auto,Quality,Performance};
    bool adaptive{},paused{};
    uint32_t expensive{},light{};
    uint32_t reference_hz{},step{};
    uint32_t rebounds{},probation{};
    Profile profile{};
    bool wide{};
    uint32_t pressure{};
    bool horizontal_fx{},defer_hud{},half_row{},defer_detail{};
    void configure(Profile selected,bool horizontal,bool guided,bool fx=false) noexcept {
        paused=false;
        profile=selected; wide=horizontal;
        horizontal_fx=guided && fx;
        defer_hud=half_row=defer_detail=false;
        expensive=light=rebounds=probation=pressure=0;
        step=adaptive && guided && profile==Profile::Performance ? 1u:0u;
    }
    void limit(Shape& s) const noexcept {
        if(!adaptive || !step) return;
        // A one-to-one 2D resolve skips the reconstruction kernel. Preserve
        // a quarter-size increment before that discontinuity. The original
        // width-only filter keeps its existing two steps.
        const auto part=step==1 ? 2u : step==2 && s.dst_height ? 1u : 0u;
        // A packed eye is short of horizontal samples. Trade part of the
        // vertical expansion for width without growing the total pixel budget.
        const uint32_t old_w=s.dst_width,old_h=s.dst_height;
        if(old_h>s.height) s.dst_height=s.height+(old_h-s.height)*part/4;
        if(old_w>s.width) s.dst_width=s.width+(old_w-s.width)*part/4;
        // Before retreating to source, spend the remaining reconstruction
        // budget on the short axis of the packed eye, not extra rows.
        if(horizontal_fx && step==2 && old_h>=s.height && s.dst_width>s.width) {
            if(half_row) s.dst_width=s.width+(old_w-s.width)/2;
            s.dst_height=s.height;
            return;
        }
        if(wide && part && old_h>s.height && old_w>s.width) {
            const uint64_t pixels=uint64_t(s.dst_width)*s.dst_height;
            const auto more=s.dst_width+(old_w-s.width)/8;
            s.dst_width=uint32_t(std::min<uint64_t>(more,pixels/s.height));
            s.dst_height=uint32_t(pixels/s.dst_width);
        }
    }
    void sample(double ms,uint32_t hz_x10,bool guided_output=false,bool late_blit=false,
                bool rowAvailable=false,bool holdPromotion=false,bool extra=false) noexcept {
        if(!adaptive) return;
        if(!(ms>0 && ms<1000)) {expensive=light=pressure=0;return;}
        if(reference_hz) hz_x10=10*reference_hz;
        // The last guided row avoids the full 2D resolve. At 90 Hz, allow
        // 2.4 rather than 2.0 ms to keep it if the delivery queue is healthy.
        // Don't use this grace for full-height work, a user budget, or a miss.
        const bool row=guided_output && horizontal_fx && rowAvailable && profile!=Profile::Performance;
        const bool steadyRow=row && step==2 && !paused && !holdPromotion && !reference_hz;
        const double share=profile==Profile::Quality ? .23 : profile==Profile::Performance ? .14 :
                           steadyRow ? .216 : .18;
        const auto threshold=10000.*share/(hz_x10>=450 && hz_x10<=1440 ? hz_x10 : 900);
        expensive=ms>threshold ? expensive+1 : 0;
        // Also catch repeated two-slow/one-fast GPU bursts. A single loading
        // spike costs just one vote regardless of its duration.
        pressure=ms>threshold ? pressure+1 : pressure ? pressure-1 : 0;
        // At source size, a fast sample says little about the cost of
        // restoring twelve taps. Require extra headroom for that jump.
        const bool probe=guided_output && step==3 && !paused && horizontal_fx;
        const bool restore_hud=guided_output && step==2 && !paused && defer_hud;
        // Increasing width alone is cheap with the row kernel. Returning to
        // the full 2D filter costs considerably more than the pixel ratio.
        const double headroom=restore_hud ? .46 : half_row && row ? .43 :
            guided_output && step==3 && !paused ? (probe ? .52 : .40) : .62;
        // Only shorten Auto's healthy row path. A width-only promotion is
        // cheap; the subsequent move back to 2D needs a longer, cheaper run.
        // Keep the old threshold and full retry delay after any rebound.
        const bool recover=steadyRow && profile==Profile::Auto && !defer_hud &&
                           !defer_detail && !rebounds;
        const auto restoreVotes=recover ? (half_row ? 240u : 144u) :
                                guided_output ? 360u : 180u;
        // One brief upload should not erase six seconds of headroom.
        // Repeated spikes still drain the vote and normal overload wins.
        if(holdPromotion) light=0;
        else if(ms<headroom*threshold) ++light;
        else if(recover && ms<threshold && light>4) light-=4;
        else if(probe && ms<2*threshold && light>16) light-=16;
        else light=0;
        // When a restored level immediately overruns the GPU again, increase
        // the evidence required for the next promotion instead of pulsing.
        if(probation && !--probation) rebounds=0;
        // A full-height resolve can exceed the temporal budget even with
        // history disabled. Reduce its output first; otherwise a costly
        // opening leaves us stuck in a spatial-only state indefinitely.
        const auto votes=(paused || (guided_output && step)) ? 24u : 8u;
        if(expensive>=votes || pressure>=votes*2) {
            if(probation) {rebounds=std::min(rebounds+1,2u);probation=0;}
            // A small overlay forces a full-size blit for BOTH eyes. Keep
            // the enlarged world and its protected UI before falling back
            // to source size (which also loses the late overlay).
            if(guided_output && !paused && step==2 && horizontal_fx && late_blit &&
               !defer_hud && profile!=Profile::Quality) defer_hud=true;
            else if(step==2 && half_row) half_row=false;
            // Before giving up the last horizontal upsample entirely, shed
            // only the extra surface passes. Keep both eyes on the same tier.
            else if(guided_output && !paused && step==2 && extra && !defer_detail)
                defer_detail=true;
            else if(guided_output && !paused && step<3) {
                ++step;
                half_row=step==2 && row;
            }
            else {
                if(paused && step<2) ++step;
                paused=true;
            }
            light=expensive=pressure=0;
        } else if((paused || step) && light>=(restoreVotes<<rebounds)) {
            if(guided_output && paused) paused=false;
            else if(restore_hud) defer_hud=false;
            else if(step==2 && defer_detail) defer_detail=false;
            else if(step==2 && row && !half_row) half_row=true;
            else if(step) {--step;half_row=false;}
            else paused=false;
            // The hallway could sustain an enlarged resolve for several
            // seconds before falling back. Don't forget a recent rebound
            // after just one second of valid measurements.
            probation=guided_output ? 1800u : 60u;
            light=pressure=0;
        }
        light=std::min(light,guided_output ? 1440u : 720u);
    }
};

struct Resolve {
    // Optics and the engine's private history never touch these allocations.
    // Only a stereo pair acknowledged by xrEndFrame can seed the next pass.
    VkDevice device{};
    PFN_vkGetDeviceProcAddr get{};
    VkDeviceSize bytes{};
    VkDeviceSize output_bytes{};
    unsigned reconstruction_mode{};
    bool full_hud{};
    VkBuffer source{},result{},previous{};
    VkDeviceMemory input_mem{},output_mem{},previous_mem{};
    VkDescriptorPool pool{};
    VkDescriptorSetLayout layout{};
    VkDescriptorSet set{},alternate{};
    VkPipelineLayout pipeline_layout{};
    VkPipeline pipeline{};
    VkPipeline reconstruct{};
    VkPipeline fidelity{};
    VkPipeline fidelity_row{};
    VkPipeline fidelity_row_base{};
    bool fx_requested{},fx_dispatched{},fx_row{};
    PFN_vkCmdUpdateBuffer write_constants{};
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
    bool prepare(VkDevice,PFN_vkGetDeviceProcAddr,const VkPhysicalDeviceMemoryProperties&,VkDeviceSize,bool motion=false,
                 VkDeviceSize requested_output=0,bool use_fidelity=false);
    void release();
    void record(VkCommandBuffer,const std::array<VkBuffer,2>&,const std::array<VkDeviceSize,2>&,bool,Shape,
                bool direct=false,bool mono=false,const HudPlan& hud={});
};
} // namespace detroitvr::gpu
