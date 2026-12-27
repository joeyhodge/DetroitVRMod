#pragma once

#include "CameraRenderIdentity.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <glm/gtc/quaternion.hpp>

namespace detroitvr {

// A single perspective, not a flat panel and not one of the stereo eyes.
// Keep the calibrated optical windows with the exact camera schedule that
// rendered them. The late compositor sample is not the rendered view.
struct StockMonoProjection {
    struct Window { float left{},right{},top{},bottom{}; };
    std::array<Window,2> windows{};
    XrFovf rendered{};

    static glm::quat rotation(XrPosef pose) noexcept {
        const auto q=pose.orientation;
        return glm::normalize(glm::quat{q.w,q.x,q.y,q.z});
    }

    static std::optional<StockMonoProjection> prepare(CameraRenderPose& pose) noexcept {
        if(!valid_camera_render_pose(pose)) return {};
        auto local=pose.views;
        for(size_t i=0;i<2;++i) local[i].pose=pose.relative_poses[i];
        XrPosef center{},relative{};
        if(!camera_center_pose(pose.views,center) || !camera_center_pose(local,relative)) return {};
        const auto basis=glm::conjugate(rotation(center));
        StockMonoProjection result;
        float width{},height{},fit=1;
        for(size_t i=0;i<2;++i) {
            const auto& v=pose.views[i];
            const auto q=basis*rotation(v.pose);
            const auto& f=v.fov;
            const float l=std::tan(f.angleLeft),r=std::tan(f.angleRight);
            const float t=std::tan(f.angleUp),b=std::tan(f.angleDown);
            if(!(l<0 && r>0 && b<0 && t>0)) return {};
            Window w{100,-100,-100,100};
            for(float x:{l,r}) for(float y:{t,b}) {
                const auto ray=q*glm::vec3{x,y,-1};
                if(!(ray.z<-.01f)) return {}; // cannot cover a horizon-crossing lens
                const float u=-ray.x/ray.z, a=-ray.y/ray.z;
                w.left=std::min(w.left,u); w.right=std::max(w.right,u);
                w.top=std::max(w.top,a); w.bottom=std::min(w.bottom,a);
            }
            if(!(w.left<0 && w.right>0 && w.bottom<0 && w.top>0)) return {};
            width=std::max({width,-w.left,w.right});
            height=std::max({height,-w.bottom,w.top});
            result.windows[i]=w;
            // The scene uses the union, but the in-scene reading area must
            // fit the intersection, even when one of the lenses has roll.
            for(auto n:{glm::vec3{1,0,l},glm::vec3{-1,0,-r},glm::vec3{0,1,b},glm::vec3{0,-1,-t}}) {
                const auto plane=q*n;
                const float edge=.94f*std::abs(plane.x)+std::max(.44f*plane.y,-.84f*plane.y);
                if(!(plane.z<0)) return {};
                if(edge>0) fit=std::min(fit,-plane.z/edge);
            }
        }
        if(!(width>.01f && height>.01f && width<100 && height<100 && fit>0)) return {};
        // Removing the head rotation from canted optics can cost a few ulps.
        // Stabilize the common projection (an exact temporal history key),
        // expanding by less than one tangent step. Keep the raw ray bounds
        // for the final outward-rounded crops.
        constexpr auto outer=[](float value) {
            return (std::floor(value*16384.f+.5f)+.5f)/16384.f;
        };
        width=outer(width);
        height=outer(height);
        result.rendered={-std::atan(width),std::atan(width),std::atan(height),-std::atan(height)};
        auto prepared=pose;
        for(auto& v:prepared.views) {
            v.pose=center;
            v.fov=result.rendered;
        }
        prepared.relative_poses.fill(relative);
        prepared.mono_hud_fit=fit;
        if(!valid_camera_render_pose(prepared)) return {};
        pose=prepared;
        return result;
    }

    bool matches(XrFovf f) const noexcept {
        return rendered.angleLeft==f.angleLeft && rendered.angleRight==f.angleRight &&
            rendered.angleUp==f.angleUp && rendered.angleDown==f.angleDown;
    }

    // Apply after transfer/scale. Describe the actual rounded pixel edges
    // to OpenXR, not the pre-rounding FOV or the desktop dimensions.
    bool crop(unsigned eye,XrExtent2Di size,XrRect2Di& dest,XrFovf& fov) const noexcept {
        if(eye>=2 || size.width<=0 || size.height<=0 || size.width>32768 || size.height>32768) return false;
        const auto w=windows[eye];
        const double x=std::tan(double(rendered.angleRight)),y=std::tan(double(rendered.angleUp));
        if(!(x>0 && y>0 && w.left<0 && w.right>0 && w.bottom<0 && w.top>0 &&
           -w.left<=x*1.0001 && w.right<=x*1.0001 && w.top<=y*1.0001 && -w.bottom<=y*1.0001)) return false;
        const auto lo=[](double t,int n){return std::clamp(int(std::floor((1+t)*.5*n)),0,n);};
        const auto hi=[](double t,int n){return std::clamp(int(std::ceil((1+t)*.5*n)),0,n);};
        const int l=lo(w.left/x,size.width),r=hi(w.right/x,size.width);
        const int t=lo(-w.top/y,size.height),b=hi(-w.bottom/y,size.height);
        if(r<=l || b<=t) return false;
        dest={{l,t},{r-l,b-t}};
        const auto edge=[](int i,int n,double span){return float(std::atan((2.*i/n-1.)*span));};
        fov={edge(l,size.width,x),edge(r,size.width,x),edge(t,size.height,-y),edge(b,size.height,-y)};
        return true;
    }
};

} // namespace detroitvr
