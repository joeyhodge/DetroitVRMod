#pragma once

#include "runtime/CameraRenderIdentity.hpp"

#include <glm/gtc/quaternion.hpp>

namespace detroitvr::atlas {

// A clip-space translation can preserve depth and W only for parallel views.
// Render along a common basis aligned to the measured baseline. XR receives
// that exact render pose, not the slightly canted optical pose of each lens.
inline bool parallel_render_views(std::array<XrView,2>& views) noexcept {
    XrPosef center{};
    if(!camera_center_pose(views,center)) return false;
    const auto& l=views[0].pose.position;
    const auto& r=views[1].pose.position;
    const glm::vec3 baseline{r.x-l.x,r.y-l.y,r.z-l.z};
    const float ipd=glm::length(baseline);
    if(!(ipd>=.035f && ipd<=.09f)) return false;
    const auto x=baseline/ipd;
    const auto rotation=[](XrQuaternionf q){return glm::quat(q.w,q.x,q.y,q.z);};
    const auto head=rotation(center.orientation);
    if(!(glm::dot(x,head*glm::vec3(1,0,0))>.999f)) return false;
    const auto z=glm::normalize(glm::cross(x,head*glm::vec3(0,1,0)));
    const auto y=glm::cross(z,x);
    const auto q=glm::normalize(glm::quat_cast(glm::mat3(x,y,z)));
    for(const auto& view:views)
        if(!(glm::abs(glm::dot(q,glm::normalize(rotation(view.pose.orientation))))>.9998f)) return false;
    for(auto& view:views) view.pose.orientation={q.x,q.y,q.z,q.w};
    return true;
}

} // namespace detroitvr::atlas
