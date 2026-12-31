#pragma once

#include "StockPreferences.hpp"
#include <openxr/openxr.h>
#include <glm/gtc/quaternion.hpp>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>

namespace detroitvr {

// Authored cuts only. A calibration change creates an Identity boundary,
// which must never re-arm this detector. Times are monotonic milliseconds.
class StockComfort {
    std::atomic_int64_t last{};
    std::atomic_bool active{};
public:
    void reset() noexcept {active=false;last=0;}
    void cut(int64_t now) noexcept {
        // Several records can describe one shot change. Neither count those
        // as separate cuts nor expire leveling on a timer during a long take.
        const auto prev=last.load();
        if(now<=prev || (prev>0 && now-prev<180)) return;
        last=now;
        active=prev>0 && now-prev<=4100;
    }
    StockCameraTuning apply(StockCameraTuning c,int mode,int64_t now,bool inspecting) const noexcept {
        if(mode<=0 || mode>3 || inspecting) return c;
        if(mode==3 && (!active.load() || now<last.load())) return c;
        c.cinema=std::max<int8_t>(c.cinema,mode==1 ? 1 : 2);
        if(!c.guard && mode>=2) c.guard=3;
        return c;
    }
};

struct StockScreen {
    int8_t mode{},zoom{},distance{},height{},follow{},x{},y{},unused{};
};
static_assert(sizeof(StockScreen)==8);

// Only the frame owner modifies the anchor. Use the just-released eye
// subimages, not a desktop crop, a retained pause image or a CPU readback.
struct StockScreenAnchor {
    XrPosef anchor{};
    uint64_t epoch{};
    int mode{};
    bool follow{};
    bool rejected{};
    bool compose(const StockScreen& s,const XrCompositionLayerProjection& projection,
                 XrSpace view,uint64_t space_epoch,uint32_t layer_limit,
                 std::array<XrCompositionLayerQuad,4>& q,
                 const XrCompositionLayerBaseHeader** layers,uint32_t& count) noexcept {
        if(!s.mode) {mode=0;return false;}
        if(rejected || !layers || count!=1 || !projection.views || projection.viewCount!=2 ||
           !projection.space || !view || s.mode<1 || s.mode>2 || layer_limit<uint32_t(s.mode) ||
           s.zoom<0 || s.zoom>12 || s.distance<7 || s.distance>30 || s.height<-6 || s.height>6 ||
           std::abs(int(s.x))>10 || std::abs(int(s.y))>10) return false;
        const bool document=s.mode==1;
        const bool track=document && s.follow;
        const auto& a=projection.views[0].pose;
        const auto& b=projection.views[1].pose;
        if(mode!=s.mode || epoch!=space_epoch || follow!=track) {
            const glm::quat qa{a.orientation.w,a.orientation.x,a.orientation.y,a.orientation.z};
            const glm::quat qb{b.orientation.w,b.orientation.x,b.orientation.y,b.orientation.z};
            if(!(std::abs(glm::dot(qa,qb))>.85f && glm::length(qa)<1.02f && glm::length(qb)<1.02f)) return false;
            const auto rot=glm::normalize(glm::slerp(qa,qb,.5f));
            anchor=track ? XrPosef{{0,0,0,1},{}} : XrPosef{{rot.x,rot.y,rot.z,rot.w},
                {(a.position.x+b.position.x)*.5f,(a.position.y+b.position.y)*.5f,(a.position.z+b.position.z)*.5f}};
            mode=s.mode;epoch=space_epoch;follow=track;
        }
        const auto& r=anchor.orientation;
        const float distance=document ? s.distance*.1f : 2.4f;
        const auto shift=glm::quat{r.w,r.x,r.y,r.z}*glm::vec3{0,document ? s.height*.05f : 0.f,-distance};
        auto pose=anchor;
        pose.position.x+=shift.x;pose.position.y+=shift.y;pose.position.z+=shift.z;
        if(!std::isfinite(pose.position.x+pose.position.y+pose.position.z)) return false;
        // Fit the *intersection* of asymmetric lens fields. Cropping the
        // same pixel fraction in each eye causes a vergence offset.
        float halfX=100.f,halfY=100.f;
        for(int i=0;i<s.mode;++i) {
            const auto& f=projection.views[i].fov;
            const float x=std::min(-std::tan(f.angleLeft),std::tan(f.angleRight));
            const float y=std::min(-std::tan(f.angleDown),std::tan(f.angleUp));
            if(!(x>.04f && y>.04f && x<20 && y<20)) return false;
            halfX=std::min(halfX,x);halfY=std::min(halfY,y);
        }
        const float aspect=std::clamp(halfX/halfY,.75f,1.85f);
        halfY=std::min(halfY,halfX/aspect)/(document ? 1.f+.25f*s.zoom : 1.f);
        halfX=halfY*aspect;
        const float height=distance*std::min(1.20f,1.62f/aspect);
        for(int i=0;i<s.mode;++i) {
            const auto& eye=projection.views[i];
            auto& quad=q[i];
            quad={XR_TYPE_COMPOSITION_LAYER_QUAD};
            quad.space=track ? view : projection.space;
            quad.pose=pose;quad.size={height*aspect,height};
            quad.eyeVisibility=document ? XR_EYE_VISIBILITY_BOTH : i ? XR_EYE_VISIBILITY_RIGHT : XR_EYE_VISIBILITY_LEFT;
            quad.subImage=eye.subImage;
            auto& rect=quad.subImage.imageRect;
            const auto& f=eye.fov;
            auto crop=[](float a,float b,float half,int pan,int32_t& offset,int32_t& length) {
                const float span=a+b;
                if(!(a>0 && b>0 && span<100) || offset<0 || length<4 || length>65536 || offset>INT32_MAX-length) return false;
                const int n=std::clamp(int(std::round(length*2.f*half/span)),1,length);
                const int start=std::clamp(int(std::round(length*(a-half)/span)),0,length-n);
                offset+=start+(pan<0 ? start : length-n-start)*pan/10;
                length=n;
                return true;
            };
            if(!eye.subImage.swapchain ||
               !crop(-std::tan(f.angleLeft),std::tan(f.angleRight),halfX,document?s.x:0,rect.offset.x,rect.extent.width) ||
               !crop(std::tan(f.angleUp),-std::tan(f.angleDown),halfY,document?s.y:0,rect.offset.y,rect.extent.height)) return false;
        }
        count=uint32_t(s.mode);
        for(unsigned i=0;i<count;++i) layers[i]=reinterpret_cast<const XrCompositionLayerBaseHeader*>(&q[i]);
        return true;
    }
};
} // namespace detroitvr
