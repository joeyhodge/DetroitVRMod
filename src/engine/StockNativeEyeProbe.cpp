#include "StockNativeEyeProbe.hpp"

#include <cmath>

namespace detroitvr {
namespace {
constexpr auto kCadence=CameraRenderCadence::AlternateSimulation;
constexpr auto kDomain=CameraLeaseDomain::DesktopProbe;
constexpr uint32_t kEye=0;
}

StockNativeEyeProbe::Mode StockNativeEyeProbe::parse(std::string_view value) noexcept {
    return value=="control" ? Mode::Control : value=="yaw" ? Mode::Yaw : Mode::Off;
}

bool StockNativeEyeProbe::begin(Mode mode, const NativeCameraOwnership::Identity& id, CameraRenderPose& output) {
    const auto key=PrivateNativeEyeRequest::frame_key(id);
    if(mode==Mode::Off || !key.frontend || !key.lifetime || !key.scope || !key.backend || !key.engine_frame) return false;
    std::scoped_lock lock(m_mutex);
    if(m_attempted || m_frame) return false;
    CameraRenderPose pose;
    pose.session_epoch=pose.space_epoch=1;
    pose.sequence=pose.schedule=key.scope;
    pose.display_time=1; // Not an OpenXR time; usable only by the DesktopProbe lease.
    pose.flags=XR_VIEW_STATE_ORIENTATION_VALID_BIT | XR_VIEW_STATE_POSITION_VALID_BIT;
    constexpr float yaw_half=0.087266463f; // 10-degree test rotation.
    const auto angle=mode==Mode::Yaw ? yaw_half : 0.0f;
    for(size_t i=0;i<2;++i) {
        pose.relative_poses[i]={{0,std::sin(angle),0,std::cos(angle)},{0,0,0}};
        pose.views[i]={XR_TYPE_VIEW,nullptr,pose.relative_poses[i],{-0.65f,0.65f,0.45f,-0.45f}};
    }
    if(!valid_camera_render_pose(pose)) return false;
    m_frame=key;m_pose=pose;output=pose;
    return true;
}

bool StockNativeEyeProbe::reserve_renderer(const NativeCameraOwnership::Identity& camera,
    const CameraRenderPose& pose,const StockNativeRenderView& view) {
    std::scoped_lock lock(m_mutex);
    if(m_attempted || !m_frame || *m_frame!=PrivateNativeEyeRequest::frame_key(camera) ||
        !camera.camera || !camera.camera_lifetime || camera.selection || !same_camera_render_pose(pose,m_pose) ||
        StockNativeRenderView::yaw(view.authored,pose)!=view) return false;
    m_attempted=true;
    m_draw_camera=camera;
    m_draw_view=view;
    return true;
}

PrivateNativeEyeRequest StockNativeEyeProbe::claim(const NativeCameraCullingInput& input) {
    std::scoped_lock lock(m_mutex);
    if(m_lease || !m_frame || m_draw_camera!=input.source || !m_draw_view || m_draw_view!=input.stock_render_view ||
        *m_frame!=PrivateNativeEyeRequest::frame_key(input.source) ||
        input.history_reset_before || !input.pose || !same_camera_render_pose(*input.pose,m_pose)) return {};
    const PrivateCameraMapping mapping{{1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1},1,
        stereo::CameraProjectionPolicy::PreserveAuthored};
    auto plan=std::make_shared<NativeCameraCullingPlan>();
    if(!plan->prepare(input,mapping)) return {};
    m_lease=std::make_shared<CameraRenderLease::State>(*m_frame,m_pose,kCadence,kEye,kDomain);
    m_plan=std::move(plan);
    return {m_plan,CameraRenderLease(m_lease),kEye,kDomain};
}

bool StockNativeEyeProbe::complete(const PrivateNativeEyeRequest& request, const NativeLateEyeFrustum::AppliedEye& applied) {
    std::scoped_lock lock(m_mutex);
    if(!m_lease || m_applied || request.plan!=m_plan || request.domain!=kDomain || !request.matches(applied)) return false;
    m_applied=applied.preparation();
    return true;
}

bool StockNativeEyeProbe::owns(const NativeCameraPreparations::Snapshot& p) {
    std::scoped_lock lock(m_mutex);
    if(!m_frame || !p || p!=m_applied || PrivateNativeEyeRequest::frame_key(p->source)!=*m_frame) return false;
    m_frame.reset();
    if(m_lease) m_lease->live.store(false,std::memory_order_release);
    m_lease.reset();
    m_plan.reset();
    if(m_upload_seen) m_applied.reset();
    return true;
}

StockNativeEyeProbe::Upload StockNativeEyeProbe::uploaded(const NativeCameraOwnership::Table& table,
    NativeCameraPreparations::Snapshot* applied) {
    if(applied) applied->reset();
    std::scoped_lock lock(m_mutex);
    if(!m_draw_camera || !m_draw_view || m_upload_seen) return Upload::None;
    const auto& s=*m_draw_camera;
    if(table.frontend!=s.frontend || table.allocation!=s.allocation ||
        table.frame_scope!=s.frame_scope || table.backend!=s.backend) return Upload::None;
    NativeCameraPreparations::Snapshot matched;
    for(const auto& row:table.members) {
        if(row.auxiliary_camera || !row.packet || row.packet->stock_append_only || !row.packet->preparation) continue;
        const auto& p=row.packet->preparation;
        if(p->source!=s) continue;
        if(matched || !p->state.early_culling_input || p->state.early_culling_input->stock_render_view!=m_draw_view ||
            p->state.packet_sources[4]!=m_draw_view->applied || !p->matches(row.packet->identity,row.packet->bytes))
            return Upload::None;
        matched=p;
    }
    if(!matched) return Upload::None;
    const auto result=matched==m_applied ? Upload::RenderAndVisibility : Upload::RenderViewOnly;
    if(applied && result==Upload::RenderAndVisibility) *applied=matched;
    m_upload_seen=true;
    m_upload_frame=s.cpu_frame;
    if(!m_frame) m_applied.reset();
    return result;
}

bool StockNativeEyeProbe::finish(const NativeCameraOwnership::Identity& frame, const CameraRenderPose& pose) {
    std::scoped_lock lock(m_mutex);
    if(!m_frame || *m_frame!=PrivateNativeEyeRequest::frame_key(frame) || !same_camera_render_pose(m_pose,pose)) return false;
    m_frame.reset();
    if(m_lease) m_lease->live.store(false,std::memory_order_release);
    m_lease.reset();m_plan.reset();m_applied.reset();
    return m_attempted;
}

std::optional<uint64_t> StockNativeEyeProbe::take_upload_frame() {
    std::scoped_lock lock(m_mutex);
    return std::exchange(m_upload_frame,std::nullopt);
}

} // namespace detroitvr
