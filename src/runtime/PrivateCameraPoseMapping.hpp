#pragma once

#include "CameraRenderIdentity.hpp"
#include "common/QuanticCameraBlocks.hpp"

#include <algorithm>
#include <cmath>
#include <glm/gtc/quaternion.hpp>
#include <glm/gtc/type_ptr.hpp>

namespace detroitvr {

struct PrivateCameraMapping {
    stereo::Matrix4 basis{};
    float world_units_per_meter{};
    stereo::CameraProjectionPolicy projection{stereo::CameraProjectionPolicy::RuntimeFov};
};
struct MappedPrivateCameraPose {
    std::array<stereo::Matrix4,2> local_eyes{};
    std::array<stereo::FieldOfView,2> fovs{};
    std::array<XrFovf,2> rendered_fovs{};
};

// One shared mapping for the early CPU culling family and later GPU requests.
// The caller supplies a verified coordinate basis/scale, not a guessed engine
// convention. Value-only: no XR calls, history, camera writes or admission.
inline stereo::CameraBlockResult map_private_camera_pose(const CameraRenderPose& pose,
    const PrivateCameraMapping& mapping, const stereo::AuthoredCamera& authored,
    MappedPrivateCameraPose& output) noexcept {
    using namespace stereo;
    const auto scale=mapping.world_units_per_meter;
    if (!valid_camera_render_pose(pose) || !std::isfinite(scale) || scale<=0 || scale>10000 ||
        !rigid_view_matrix(mapping.basis)) return CameraBlockResult::InvalidPose;
    const auto basis=glm::make_mat4(mapping.basis.data());
    if (glm::length(glm::vec3(basis[3]))>1e-6f || std::abs(std::abs(glm::determinant(basis))-1)>0.001f)
        return CameraBlockResult::InvalidPose;
    if (mapping.projection!=CameraProjectionPolicy::RuntimeFov && mapping.projection!=CameraProjectionPolicy::PreserveAuthored)
        return CameraBlockResult::InvalidLayoutOrMatrices;
    MappedPrivateCameraPose result;
    for (size_t eye{}; eye<2; ++eye) {
        const auto& p=pose.relative_poses[eye];
        auto local=glm::mat4_cast(glm::quat{p.orientation.w,p.orientation.x,p.orientation.y,p.orientation.z});
        local[3]=glm::vec4{p.position.x*scale,p.position.y*scale,p.position.z*scale,1};
        local=basis*local*glm::inverse(basis);
        std::copy_n(glm::value_ptr(local),16,result.local_eyes[eye].begin());
        result.fovs[eye]={pose.views[eye].fov.angleLeft,pose.views[eye].fov.angleRight,
            pose.views[eye].fov.angleDown,pose.views[eye].fov.angleUp};
        result.rendered_fovs[eye]=pose.views[eye].fov;
        if (mapping.projection==CameraProjectionPolicy::PreserveAuthored) {
            const auto p=glm::make_mat4(authored.projection.data());
            // Image orientation for PreserveAuthored is only verified for this
            // captured RH positive-X/Y family; do not hide flips with abs().
            if (std::abs(p[2][3]+1)>1e-5f || p[0][0]<=0 || p[1][1]<=0)
                return CameraBlockResult::InvalidLayoutOrMatrices;
            result.rendered_fovs[eye]={std::atan((-1+p[2][0])/p[0][0]),std::atan((1+p[2][0])/p[0][0]),
                std::atan((1+p[2][1])/p[1][1]),std::atan((-1+p[2][1])/p[1][1])};
        }
    }
    output=result;
    return CameraBlockResult::Prepared;
}

inline stereo::CameraBlockResult prepare_private_current_family(const CameraRenderPose& pose,
    const PrivateCameraMapping& mapping, const stereo::AuthoredCamera& authored,
    stereo::PrivateCameraFamily& output, std::array<XrFovf,2>& rendered_fovs) noexcept {
    MappedPrivateCameraPose mapped;
    const auto result=map_private_camera_pose(pose,mapping,authored,mapped);
    if (result!=stereo::CameraBlockResult::Prepared) return result;
    stereo::PrivateCameraFamily candidate;
    if (!stereo::prepare_private_camera_family(authored,mapped.local_eyes,mapped.fovs,candidate,mapping.projection))
        return stereo::CameraBlockResult::InvalidLayoutOrMatrices;
    output=candidate; rendered_fovs=mapped.rendered_fovs;
    return stereo::CameraBlockResult::Prepared;
}

} // namespace detroitvr
