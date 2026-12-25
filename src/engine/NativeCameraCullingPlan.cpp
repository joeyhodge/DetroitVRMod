#include "NativeCameraCullingPlan.hpp"
#include "NativeCameraPreparation.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace detroitvr {
namespace {
bool same_matrix(std::span<const std::byte> bytes, size_t at, const stereo::Matrix4& expected) noexcept {
    if (at>bytes.size() || sizeof(expected)>bytes.size()-at) return false;
    stereo::Matrix4 actual; std::memcpy(actual.data(),bytes.data()+at,sizeof(actual));
    for (size_t i{};i<16;++i)
        if (!std::isfinite(actual[i]) || std::abs(actual[i]-expected[i])>0.00003f+0.000003f*std::abs(expected[i])) return false;
    return true;
}
bool branch_valid(stereo::QuanticProjectionBranch b) noexcept {
    return b==stereo::QuanticProjectionBranch::Jittered || b==stereo::QuanticProjectionBranch::Unjittered;
}
}
bool NativeCameraCullingPlan::prepare(const NativeCameraCullingInput& input, const PrivateCameraMapping& mapping) {
    reset();
    if (!valid_native_culling_input(input)) return false;
    stereo::QuanticPacketSource camera;
    if (stereo::decode_quantic_renderer_sources(input.renderer_sources,input.source.cpu_frame,camera)!=stereo::QuanticPacketResult::Matched)
        return false;
    if(input.stock_render_view) {
        if(input.stock_render_view->comfort_origin)
            camera.current.view=*input.stock_render_view->comfort_origin;
        else if(input.stock_render_view->pair_origin)
            camera.current.view=*input.stock_render_view->pair_origin;
        // Detroit advances its desktop sample pattern on every engine tick.
        // A tracked AFR pair spans two ticks. Use the same stable pixel center
        // in both raster slots without touching either asymmetric XR lens.
        if(input.stock_render_view->units_per_meter>0) camera.current.jitter_ndc={};
    }
    stereo::PrivateCameraFamily family;std::array<XrFovf,2> fovs;
    if (prepare_private_current_family(*input.pose,mapping,camera.current,family,fovs)!=stereo::CameraBlockResult::Prepared) return false;
    // All-or-nothing preflight of both native math inputs. Does not invoke the
    // original engine builder; current family preparation needs no GPU history.
    for (const auto& eye:family.eyes) {
        NativeCullingScratch scratch;
        if (!scratch.prepare(input.component_bytes,input.settings_bytes,eye,input.component_far_override)) return false;
    }
    auto owned=input;
    owned.pose=std::make_shared<const CameraRenderPose>(*input.pose);
    m_input=std::make_shared<const NativeCameraCullingInput>(std::move(owned));m_family=family;m_fovs=fovs;
    return true;
}
bool NativeCameraCullingPlan::prepare_math(uint32_t eye, NativeCullingScratch& scratch) const noexcept {
    return m_input && eye<2 && scratch.prepare(m_input->component_bytes,m_input->settings_bytes,m_family.eyes[eye],
        m_input->component_far_override);
}
bool NativeCameraCullingPlan::matches(const NativeCameraCullingInput& input) const noexcept {
    return m_input && valid_native_culling_input(input) && input.source==m_input->source &&
        input.preparation==m_input->preparation && input.thread==m_input->thread && input.component==m_input->component &&
        input.unused_first==m_input->unused_first && input.culling_return==m_input->culling_return &&
        input.settings==m_input->settings && input.primary_frustum==m_input->primary_frustum && input.display==m_input->display &&
        input.environment==m_input->environment &&
        same_camera_render_pose(*input.pose,*m_input->pose) && input.renderer_sources==m_input->renderer_sources &&
        input.stock_render_view==m_input->stock_render_view && input.history_reset_before==m_input->history_reset_before &&
        input.component_bytes==m_input->component_bytes && input.settings_bytes==m_input->settings_bytes &&
        input.original_aspect==m_input->original_aspect && input.original_vertical_fov==m_input->original_vertical_fov &&
        input.component_far_override==m_input->component_far_override;
}
bool NativeCameraCullingPlan::matches_applied_render(const NativeCameraPreparation& native,uint32_t eye) const noexcept {
    if(!m_input || eye>1 || native.source!=m_input->source || native.sequence!=m_input->preparation ||
        native.thread!=m_input->thread || !native.pose || !same_camera_render_pose(*native.pose,*m_input->pose) ||
        native.state.component!=m_input->component || native.state.settings!=m_input->settings ||
        native.state.applied_placement_eye!=eye || !native.state.applied_render_projections ||
        *native.state.applied_render_projections!=
            std::array{m_family.eyes[eye].projection,m_family.eyes[eye].unjittered_projection}) return false;
    // The native culling lens is an envelope, not the GPU render lens.
    // Compare its actually published view, and the separately recorded
    // render projections for both jittered/unjittered shader inputs.
    return same_matrix(std::as_bytes(std::span(native.state.native_view)),0,m_family.eyes[eye].view);
}
bool NativeCameraCullingPlan::prepare_ssr_ray_reset(const NativeCameraPreparation& native, uint32_t eye,
    std::span<const std::byte> constants, PrivateSsrRayConstants& output) const noexcept {
    if(!matches_applied_render(native,eye)) return false;
    // The ray block matches unjittered S_PASS P, not the culling envelope or
    // the jittered raster matrices. Lane zero holds this one selected eye.
    return prepare_private_ssr_ray_reset(constants,m_family.authored.projection,
        (*native.state.applied_render_projections)[1],output);
}
bool NativeCameraCullingPlan::matches_viewports(const stereo::PreparedQuanticFrame& frame,
    std::span<const uint32_t> records,std::span<const stereo::QuanticProjectionBranch> branches) const noexcept {
    if (!m_input || frame.identity.engine_frame!=m_input->source.cpu_frame ||
        frame.identity.camera_generation!=m_input->source.camera_lifetime || frame.identity.pose_sequence!=m_input->pose->sequence ||
        records.empty() || records.size()>256 || branches.size()!=records.size() ||
        frame.eyes[0].viewport.size()!=frame.eyes[1].viewport.size()) return false;
    for (size_t n{};n<records.size();++n) {
        if (!branch_valid(branches[n]) || std::find(records.begin(),records.begin()+n,records[n])!=records.begin()+n) return false;
        for (size_t i{};i<2;++i) {
            const auto& eye=m_family.eyes[i];const auto& bytes=frame.eyes[i].viewport;
            if (bytes.empty() || bytes.size()%stereo::kQuanticViewportStride || records[n]>=bytes.size()/stereo::kQuanticViewportStride) return false;
            const auto offset=size_t(records[n])*stereo::kQuanticViewportStride;
            const auto& vp=branches[n]==stereo::QuanticProjectionBranch::Jittered ? eye.view_projection : eye.unjittered_view_projection;
            if (!same_matrix(bytes,offset,vp) || !same_matrix(bytes,offset+256,eye.view)) return false;
        }
    }
    return true;
}
bool NativeCameraCullingPlan::matches_passes(const stereo::PreparedQuanticFrame& frame,stereo::QuanticProjectionBranch branch) const noexcept {
    if (!m_input || !branch_valid(branch) || frame.identity.engine_frame!=m_input->source.cpu_frame ||
        frame.identity.camera_generation!=m_input->source.camera_lifetime || frame.identity.pose_sequence!=m_input->pose->sequence ||
        frame.eyes[0].passes.size()!=frame.eyes[1].passes.size()) return false;
    for (size_t i{};i<2;++i) {
        const auto& eye=m_family.eyes[i];
        if (frame.eyes[i].passes.empty() || frame.eyes[i].passes.size()>256) return false;
        for (const auto& pass:frame.eyes[i].passes) {
            const auto& vp=branch==stereo::QuanticProjectionBranch::Jittered ? eye.view_projection : eye.unjittered_view_projection;
            const auto& p=branch==stereo::QuanticProjectionBranch::Jittered ? eye.projection : eye.unjittered_projection;
            stereo::Matrix4 inverse;
            const auto inv=branch==stereo::QuanticProjectionBranch::Jittered ? glm::make_mat4(eye.inverse_view_projection.data()) :
                glm::inverse(glm::make_mat4(eye.unjittered_view_projection.data()));
            std::memcpy(inverse.data(),glm::value_ptr(inv),64);
            if (pass.size()!=4096 || !same_matrix(pass,0,vp) || !same_matrix(pass,64,eye.unjittered_view_projection) ||
                !same_matrix(pass,128,eye.view) || !same_matrix(pass,192,eye.inverse_view) || !same_matrix(pass,256,eye.projection) ||
                !same_matrix(pass,1280,p) || !same_matrix(pass,1408,eye.unjittered_projection) || !same_matrix(pass,1536,inverse)) return false;
        }
    }
    return true;
}
} // namespace detroitvr
