#pragma once

#include "CameraRenderIdentity.hpp"
#include "common/StockDepthGuard.hpp"
#include "engine/StockHud.hpp"

#include <algorithm>
#include <cmath>
#include <glm/gtc/quaternion.hpp>

namespace detroitvr {

// Apply once to a fresh located pair, upstream of both cull and render.
// Travel scales only movement of the midpoint, never the eye separation.
inline bool calibrate_stock_pair(CameraRenderPose& pose, StockCameraTuning tuning) noexcept {
    if(!tuning.valid() || pose.calibration!=StockCameraTuning{}) return false;
    if(tuning==StockCameraTuning{}) return true;
    if(!valid_camera_render_pose(pose)) return false;
    const auto position=[](const auto& p) {return glm::vec3{p.position.x,p.position.y,p.position.z};};
    const auto center=.5f*(position(pose.relative_poses[0])+position(pose.relative_poses[1]));
    const auto offset=glm::vec3{tuning.lateral*.01f,tuning.height*.01f,-tuning.forward*.01f-tuning.dolly*.1f};
    // Bound the midpoint, never the two eyes independently. Depth is a
    // conservative previous-frame clearance, not a collision ray.
    const float scale=100.f/tuning.world_percent();
    glm::vec3 correction{};
    if(tuning.guard) {
        const auto midpoint=center*(scale*(1.f+.1f*tuning.travel))+offset;
        const float d=glm::length(midpoint);
        const float cap=tuning.guard==3 ? atlas::depth_guard.limit(atlas::DepthGuard::Clock::now()) : .060f;
        const float start=std::min(.025f,cap*.5f);
        if(tuning.guard==2 || cap==0) correction=-midpoint;
        else if(d>start) {
            const float tail=cap-start;
            const float radius=start+tail*(d-start)/(tail+(d-start));
            correction=midpoint*(radius/d-1.f);
        }
    }
    auto eyes=pose.relative_poses;
    glm::quat extra{1,0,0,0};
    if(tuning.yaw) {
        glm::vec3 ray{};
        for(const auto& eye:eyes) {
            const auto& q=eye.orientation;
            ray+=glm::quat(q.w,q.x,q.y,q.z)*glm::vec3{0,0,-.5f};
        }
        // Smooth through +/-180 degrees. Rotate the whole rig, not two
        // independent eyes; never modify the actual xrLocateViews poses.
        extra=glm::angleAxis(-.05f*tuning.yaw*ray.x,glm::vec3{0,1,0});
    }
    for(auto& eye:eyes) {
        auto p=position(eye);
        if(tuning.yaw) {
            p=center+extra*(p-center);
            auto& q=eye.orientation;
            const auto orientation=extra*glm::quat{q.w,q.x,q.y,q.z};
            q={orientation.x,orientation.y,orientation.z,orientation.w};
        }
        const auto translated=(p+center*(.1f*tuning.travel))*scale+offset+correction;
        if(!(glm::length(p)<=3.f && glm::length(translated)<=3.f)) return false;
        eye.position={translated.x,translated.y,translated.z};
    }
    pose.relative_poses=eyes;
    pose.calibration=tuning;
    return true;
}

// Project one common reading point ahead of the eye midpoint.
// Validate both eyes even when only one is being recorded this engine tick.
inline StockHudLens stock_hud_lens(const CameraRenderPose& pose,uint64_t pair,uint32_t eye,
    StockHudTuning tuning={}) noexcept {
    XrPosef center{};
    if(!pair || eye>1 || !valid_camera_render_pose(pose) || !camera_center_pose(pose.views,center)) return {};
    const auto pos=[](const auto& p){return glm::vec3{p.position.x,p.position.y,p.position.z};};
    const auto rot=[](const auto& p){
        const auto& q=p.orientation;
        return glm::normalize(glm::quat{q.w,q.x,q.y,q.z});
    };
    const auto forward=rot(center)*glm::vec3{0,0,-pose.calibration.reading_distance()};
    const auto point=pos(center)+forward;
    StockHudLens selected{};
    float fit=1,common_x{},common_y{};
    for(unsigned i{};i<2;++i) {
        const auto& v=pose.views[i];
        const auto local=glm::conjugate(rot(v.pose))*(point-pos(v.pose));
        const auto& f=v.fov;
        const float left=std::tan(f.angleLeft),top=std::tan(f.angleUp);
        const float width=std::tan(f.angleRight)-left,height=top-std::tan(f.angleDown);
        if(!(local.z < -1.5f && width>0 && height>0)) return {};
        common_x=i ? std::min(common_x,width) : width;
        common_y=i ? std::min(common_y,height) : height;
        StockHudLens lens{pair,i,(local.x/-local.z-left)/width,(top-local.y/-local.z)/height,width,height};
        // Use the intersection of the two lenses, not a different text size
        // per eye. Reserve the full adjustment range so lifting a subtitle
        // can't resize the hints (or the other way around).
        if(!(lens.center_x>0 && lens.center_x<1 && lens.center_y>0 && lens.center_y<1)) return {};
        fit=std::min({fit,width*std::min(lens.center_x,1-lens.center_x)/.94f,
            height*lens.center_y/.84f,height*(1-lens.center_y)/.44f});
        if(i==eye) {
            selected=lens;
            const auto ray=glm::conjugate(rot(v.pose))*forward;
            if(ray.z<-.01f) {
                selected.axis_x=(ray.x/-ray.z-left)/width;
                selected.axis_y=(top-ray.y/-ray.z)/height;
            }
        }
    }
    if(!(fit>=.5f)) return {};
    selected.fit=std::min(fit,pose.mono_hud_fit);
    selected.common_x=common_x;
    selected.common_y=common_y;
    selected.tuning=tuning;
    const auto delta=glm::conjugate(rot(center))*(pos(pose.views[1].pose)-pos(pose.views[0].pose));
    if(std::abs(delta.y)<.01f && std::abs(delta.z)<.01f) selected.ipd=delta.x;
    return selected;
}

enum class StockHudWindow { Standard, Fitted, Wide };

// Detroit has already blended dialogue and hints into the graded world by
// Present. For reading, render both eyes through the same 16:9 window at 2m.
// Do this BEFORE culling, not by shrinking a rendered image or tagging it with
// a different FOV. A point on that window has the same pixel in both eyes.
inline bool fit_stock_dialogue(CameraRenderPose& pose,StockHudWindow window=StockHudWindow::Standard) noexcept {
    if(!valid_camera_render_pose(pose)) return false;
    const auto orientation=[](const XrPosef& p) {
        const auto& q=p.orientation;
        return glm::normalize(glm::quat{q.w,q.x,q.y,q.z});
    };
    const auto& l=pose.views[0].pose;
    const auto& r=pose.views[1].pose;
    XrPosef middle{};
    if(!camera_center_pose(pose.views,middle)) return false;
    const auto q=orientation(middle);
    // Render parallel *virtual* cameras at the two tracked eye positions.
    // The compositor receives the actual virtual cameras, never the old
    // lens poses with new FOVs. Reject implausibly divergent tracking.
    if(std::abs(glm::dot(orientation(l),orientation(r)))<.9659258f) return false;
    const auto delta=glm::conjugate(q)*glm::vec3{r.position.x-l.position.x,
        r.position.y-l.position.y,r.position.z-l.position.z};
    if(!(delta.x>.02f && delta.x<.11f && std::abs(delta.y)<.01f && std::abs(delta.z)<.01f)) return false;

    constexpr float aspect=16.f/9.f, distance=2.f, safe=.78f;
    // This is the enclosing optical window. Fit the two paced views inside
    // the same envelope so a raised subtitle never pushes a hint out the top.
    const bool paced=window!=StockHudWindow::Standard;
    const float envelope_lift=paced ? .20f : .12f;
    auto axes=q;
    auto separation=delta;
    const auto fit=[&](float width,float raise) {
        for(unsigned i{};i<2;++i) {
            const auto& f=pose.views[i].fov;
            const auto center=separation*(i ? -.5f : .5f);
            const auto rotation=glm::conjugate(axes)*orientation(pose.views[i].pose);
            // Intersect each original lens with the plane in its new basis.
            for(const auto normal : {glm::vec3{1,0,safe*std::tan(f.angleLeft)},
                                     glm::vec3{-1,0,-safe*std::tan(f.angleRight)},
                                     glm::vec3{0,1,safe*std::tan(f.angleDown)},
                                     glm::vec3{0,-1,-safe*std::tan(f.angleUp)}}) {
                const auto n=rotation*normal;
                const auto extent=std::abs(n.x)+(std::abs(n.y)-raise*n.y)/aspect;
                const auto margin=glm::dot(n,center-glm::vec3{0,0,distance});
                if(!(margin>0)) return 0.f;
                if(extent>0) width=std::min(width,margin/extent);
            }
        }
        return width;
    };
    const float base=fit(distance*.70f,envelope_lift);
    if(base<distance*.3f) return false;
    float half_width=base;
    if(paced) {
        // Carry the lift in the tracked view, not an off-centre vertical
        // lens. Inset the bottom edge slightly for the pitched reading plane.
        const bool fitted=window==StockHudWindow::Fitted;
        const float radius=base/(aspect*distance);
        const float top=std::atan((fitted ? .91f : 1.16f)*radius);
        const float bottom=std::atan((fitted ? -.51f : -.68f)*radius);
        const auto pitch=glm::angleAxis(.5f*(top+bottom),glm::vec3{1,0,0});
        axes=glm::normalize(q*pitch);
        separation=glm::conjugate(pitch)*delta;
        half_width=fit(distance*aspect*std::tan(.5f*(top-bottom)),0.f);
        if(!(half_width>0)) return false;
    }
    const float half_height=half_width/aspect;
    const float lift=paced ? 0.f : envelope_lift*half_height;
    auto result=pose;
    for(unsigned i{};i<2;++i) {
        const auto center=separation*(i ? -.5f : .5f);
        const float depth=distance-center.z;
        const auto correction=glm::conjugate(orientation(pose.views[i].pose))*axes;
        const auto local=glm::normalize(orientation(pose.relative_poses[i])*correction);
        result.relative_poses[i].orientation={local.x,local.y,local.z,local.w};
        result.views[i].pose.orientation={axes.x,axes.y,axes.z,axes.w};
        result.views[i].fov={std::atan((center.x-half_width)/depth),std::atan((center.x+half_width)/depth),
            std::atan((center.y+lift+half_height)/depth),std::atan((center.y+lift-half_height)/depth)};
    }
    if(!valid_camera_render_pose(result)) return false;
    pose=result;
    return true;
}

} // namespace detroitvr
