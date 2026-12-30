#pragma once

#include "common/StereoCameraMath.hpp"
#include "runtime/CameraRenderIdentity.hpp"

#include <cmath>
#include <cstring>
#include <glm/gtc/quaternion.hpp>
#include <glm/gtc/type_ptr.hpp>

namespace detroitvr {

// Apply the tracked view once. The stock packet bank retains authored jitter.
struct StockNativeRenderView {
    stereo::Matrix4 authored{}, applied{};
    uint32_t eye{};
    float units_per_meter{}; // Zero is reserved for the bounded yaw probe.
    // The authored value is still the exact native value used for rollback.
    // An adjacent right tick can use the left tick's rig for BOTH render and cull.
    std::optional<stereo::Matrix4> pair_origin;
    // Only for a corroborated fast pan. Never used as the rendering origin.
    std::optional<stereo::Matrix4> motion_reference;
    // Optional prior game tick and the common, untracked rig used by
    // rendering AND culling. Neither is a substitute for the rollback view.
    std::optional<stereo::Matrix4> damp_from, comfort_origin;
    std::optional<float> minimum_y; // immutable pair-wide near-corner guard, metres
    float floor_lift{};
    bool operator==(const StockNativeRenderView&) const = default;

    enum class Step { Continuous, Invalid, Rotation, Translation, Travel };
    static Step step(const stereo::Matrix4& a,const stereo::Matrix4& b,float scale,
        const std::optional<stereo::Matrix4>& previous={}) noexcept {
        if(!(scale>0 && scale<=10000) || !stereo::rigid_view_matrix(a) || !stereo::rigid_view_matrix(b))
            return Step::Invalid;
        const auto delta=glm::make_mat4(a.data())*glm::inverse(glm::make_mat4(b.data()));
        const float cosine=(delta[0][0]+delta[1][1]+delta[2][2]-1.f)*0.5f;
        // Bound motion over one simulation tick. A Ctrl reversal or a hard
        // cut can reuse the very same native camera object and lifetime.
        if(!(cosine>=0.9063078f)) return Step::Rotation;
        const auto move=glm::vec3(delta[3])/scale;
        const float distance=glm::length(move);
        if(distance<=0.35f) return Step::Continuous;
        if(!previous || !(distance<=1.4f) || !stereo::rigid_view_matrix(*previous)) return Step::Translation;

        // Compare the two displacements in their respective local camera
        // bases. A fixed-radius orbit has a near-constant local step, even
        // though the centre of the camera sweeps a large arc in world space.
        const auto before=glm::make_mat4(previous->data())*glm::inverse(glm::make_mat4(a.data()));
        const auto last=glm::vec3(before[3])/scale;
        const float length=glm::length(last);
        const float prior_cosine=(before[0][0]+before[1][1]+before[2][2]-1.f)*0.5f;
        if(!(prior_cosine>=0.9063078f && length<=1.4f && length>=distance*.5f && length<=distance*2.f))
            return Step::Translation;
        const float alignment=glm::dot(last,move)/(length*distance);
        // Straight travel requires two nearly parallel, similar-sized steps.
        if(cosine>=.99939f && prior_cosine>=.99939f && alignment>=.985f &&
            distance<=.70f && length<=.70f && length>=distance*.67f && length<=distance*1.5f)
            return Step::Travel;

        // An orbit about a point r metres in front of the camera satisfies
        // t = r * (R*z - z). Reject a reversed pan or a change of pivot.
        const auto x=glm::vec3(before[2])-glm::vec3(0,0,1);
        const auto y=glm::vec3(delta[2])-glm::vec3(0,0,1);
        const float u=glm::length(x),v=glm::length(y);
        if(!(alignment>=.90f && u>=.035f && v>=.035f && glm::dot(x,y)>=.90f*u*v &&
            glm::dot(x,last)>=.88f*u*length && glm::dot(y,move)>=.88f*v*distance))
            return Step::Translation;
        const float r0=length/u,r1=distance/v;
        return r0>=.6f && r0<=6.f && r1>=.6f && r1<=6.f && r1>=r0*.75f && r1<=r0*1.33f ?
            Step::Travel : Step::Translation;
    }
    static bool continuous(const stereo::Matrix4& a,const stereo::Matrix4& b,float scale) noexcept {
        return step(a,b,scale)==Step::Continuous;
    }

    static glm::mat4 steady_rig(glm::mat4 view,StockCameraTuning tuning,float scale,
        const std::optional<stereo::Matrix4>& previous) noexcept {
        if(previous && tuning.smooth_rig()) {
            const auto old=glm::inverse(glm::make_mat4(previous->data()));
            auto now=glm::inverse(view);
            const auto q=glm::normalize(glm::quat_cast(now)),p=glm::normalize(glm::quat_cast(old));
            // Taper out by 6 cm / 3 degrees; a pan or cut should not drag.
            const float displacement=glm::length(glm::vec3(now[3]-old[3]))/scale;
            const float weight=.15f*float(tuning.damping)*(1.f-glm::smoothstep(.02f,.06f,displacement))*
                glm::smoothstep(.9996573f,.999962f,std::abs(glm::dot(q,p)));
            // Suppress short authored push-ins independently of head motion.
            // Never extrapolate across a cut or a large camera turn.
            const float bump=.16f*tuning.bump*(1.f-glm::smoothstep(.04f,.12f,displacement))*
                glm::smoothstep(.9996573f,.999962f,std::abs(glm::dot(q,p)));
            // One preceding, continuous game tick only. The cinematic
            // filter takes the edge off short pans without moving the pivot.
            const float pan=.14f*tuning.cinema*(1.f-glm::smoothstep(.025f,.085f,displacement))*
                glm::smoothstep(.9961947f,.9993908f,std::abs(glm::dot(q,p)));
            if(weight>0 || bump>0 || pan>0) {
                // A guarded shot must never drag the midpoint from the last shot.
                const auto pos=tuning.guard ? now[3] : glm::mix(now[3],old[3],std::max(weight,bump));
                now=glm::mat4_cast(glm::slerp(q,p,std::max(weight,pan)));
                now[3]=pos;
                view=glm::inverse(now);
            }
        }
        if(tuning.cinema) {
            // The authored up-vector lives in camera coordinates. Level
            // around the optical centre, not the world origin. Fade out
            // before the pole where roll cannot be determined reliably.
            const glm::vec3 up=view[tuning.horizon==2 ? 2 : 1];
            const float weight=glm::smoothstep(.28f,.70f,up.y);
            if(weight>0) {
                const float bank=std::atan2(up.x,up.y);
                const float pitch=std::asin(glm::clamp(up.z,-1.f,1.f));
                const float strength=tuning.cinema/3.f;
                const float roll=weight*glm::clamp(bank,-.65f,.65f)*
                    (tuning.horizon ? 1.f : strength);
                const float level=weight*strength*glm::clamp(-pitch,-.26f,.26f);
                view=glm::rotate(glm::mat4{1.f},level,glm::vec3{1,0,0})*
                     glm::rotate(glm::mat4{1.f},roll,glm::vec3{0,0,1})*view;
            }
        } else if(tuning.horizon) {
            // Cancel small authored rolls only. Ignore overhead shots,
            // inverted views and large cinematic banks, with a soft boundary.
            // The extended cinematic setting uses Detroit's Y-up basis;
            // it must never index the translation column or level the HMD.
            const bool cinema=tuning.horizon==3;
            const auto up=glm::vec3(view[cinema ? 1 : tuning.horizon]);
            const float roll=std::atan2(up.x,up.y);
            const float assist=glm::smoothstep(.45f,.75f,up.y)*
                (1.f-glm::smoothstep(cinema ? .28f : .14f,cinema ? .52f : .28f,std::abs(roll)));
            if(assist>0) view=glm::rotate(glm::mat4{1.f},roll*assist,glm::vec3{0,0,1})*view;
        }
        if(tuning.pitch)
            view=glm::rotate(glm::mat4{1.f},glm::radians(-2.f*tuning.pitch),glm::vec3{1,0,0})*view;
        return view;
    }

    static std::optional<StockNativeRenderView> tracked(const stereo::Matrix4& view,
        const CameraRenderPose& pose, uint32_t eye, float units_per_meter,
        const std::optional<stereo::Matrix4>& origin={},
        const std::optional<stereo::Matrix4>& reference={},
        const std::optional<stereo::Matrix4>& prior={},std::optional<float> floorY={}) noexcept {
        if(eye>1 || !valid_camera_render_pose(pose) || !pose.schedule ||
            !stereo::rigid_view_matrix(view) || !std::isfinite(units_per_meter) ||
            units_per_meter<=0 || units_per_meter>10000) return {};
        const auto& p=pose.relative_poses[eye];
        if(glm::length(glm::vec3{p.position.x,p.position.y,p.position.z})>3.f) return {};
        if(reference && !origin) return {};
        if(origin && (eye!=1 || step(*origin,view,units_per_meter,reference)!=
                (reference ? Step::Travel : Step::Continuous))) return {};
        const auto& base=origin ? *origin : view;
        if(prior && (!pose.calibration.smooth_rig() || !continuous(*prior,base,units_per_meter))) return {};
        auto v=steady_rig(glm::make_mat4(base.data()),pose.calibration,units_per_meter,prior);
        float appliedLift{};
        if(floorY) {
            if(!std::isfinite(*floorY) || pose.calibration.guard!=3 || pose.calibration.horizon==2) return {};
            const auto& a=pose.relative_poses[0].position;
            const auto& b=pose.relative_poses[1].position;
            const auto center=glm::vec4(glm::vec3(a.x+b.x,a.y+b.y,a.z+b.z)*(.5f*units_per_meter),1.f);
            const float y=(glm::inverse(v)*center).y/units_per_meter;
            // Move the shared rig (before culling), not either eye, the
            // projection coefficients, depth encoding or the authored view.
            const float lift=*floorY-y;
            if(lift>0 && lift<.10f) {
                appliedLift=std::min(lift,.035f);
                v=glm::translate(v,glm::vec3(0,-appliedLift*units_per_meter,0));
            }
        }
        if(std::abs(glm::determinant(v)-1.f)>0.0002f) return {};
        auto local=glm::mat4_cast(glm::quat{p.orientation.w,p.orientation.x,p.orientation.y,p.orientation.z});
        local[3]=glm::vec4{p.position.x*units_per_meter,p.position.y*units_per_meter,p.position.z*units_per_meter,1.f};
        const auto result=glm::inverse(local)*v;
        StockNativeRenderView out{view,{},eye,units_per_meter,origin,reference,prior};
        out.minimum_y=floorY;
        out.floor_lift=appliedLift;
        if(prior || pose.calibration.horizon || pose.calibration.cinema || pose.calibration.pitch || floorY) {
            out.comfort_origin.emplace();
            std::memcpy(out.comfort_origin->data(),glm::value_ptr(v),sizeof(view));
        }
        std::memcpy(out.applied.data(),glm::value_ptr(result),sizeof(out.applied));
        return stereo::rigid_view_matrix(out.applied) ? std::optional(out) : std::nullopt;
    }

    bool matches(const CameraRenderPose& pose) const noexcept {
        const auto expected=units_per_meter==0 ? yaw(authored,pose) :
            tracked(authored,pose,eye,units_per_meter,pair_origin,motion_reference,damp_from,minimum_y);
        return expected && *expected==*this;
    }

    static std::optional<StockNativeRenderView> yaw(const stereo::Matrix4& view, const CameraRenderPose& pose) noexcept {
        if(!valid_camera_render_pose(pose) || !pose.schedule || !stereo::rigid_view_matrix(view)) return {};
        const auto& a=pose.relative_poses[0];
        const auto& b=pose.relative_poses[1];
        const auto pure=[&](const XrPosef& p) {
            return p.position.x==0 && p.position.y==0 && p.position.z==0 &&
                p.orientation.x==0 && p.orientation.z==0 &&
                p.orientation.y==a.orientation.y && p.orientation.w==a.orientation.w;
        };
        if(!pure(a) || !pure(b) || a.orientation.w<0.99619f || std::abs(a.orientation.y)>0.08716f) return {};
        const auto v=glm::make_mat4(view.data());
        if(std::abs(glm::determinant(v)-1.0f)>0.0002f) return {};
        if(a.orientation.y==0 && a.orientation.w==1) return StockNativeRenderView{view,view};
        const auto local=glm::mat4_cast(glm::quat{a.orientation.w,0,a.orientation.y,0});
        const auto result=glm::inverse(local)*v;
        StockNativeRenderView out{view,{}};
        std::memcpy(out.applied.data(),glm::value_ptr(result),sizeof(out.applied));
        return stereo::rigid_view_matrix(out.applied) ? std::optional(out) : std::nullopt;
    }
};

} // namespace detroitvr
