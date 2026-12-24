#include "PrivateNativeRecorder.hpp"

#include <cmath>

namespace detroitvr {

bool PrivateNativeRecorder::install(Route route) {
    const auto& m=route.mapping;
    if(!route.select || !route.projection_revision || !route.model_layout_revision ||
        !std::isfinite(m.world_units_per_meter) || m.world_units_per_meter<=0 || m.world_units_per_meter>10000 ||
        !stereo::rigid_view_matrix(m.basis)) return false;
    if(route.hbao_program && (route.hbao_program->size()*sizeof(uint32_t)!=kRetailOffaxisHbaoBytes ||
        !reflect_quantic_camera_contract(*route.hbao_program).occlusion_offaxis)) return false;
    auto owner=std::make_shared<const Route>(std::move(route));
    std::scoped_lock lock(m_mutex);
    reset_locked();m_route=std::move(owner);
    return true;
}

void PrivateNativeRecorder::reset_locked() noexcept {
    if(m_pending) m_pending->alive.store(false,std::memory_order_release);
    m_pending.reset();m_epoch.reset();m_eye_sequences={};m_history.invalidate();
}

void PrivateNativeRecorder::retire() noexcept {
    std::scoped_lock lock(m_mutex);
    reset_locked();m_route.reset();
}

void PrivateNativeRecorder::retire_target(VkSwapchainKHR swapchain) noexcept {
    std::scoped_lock lock(m_mutex);
    ++m_target_revision;
    if(m_epoch && m_epoch->target.swapchain==swapchain) {reset_locked();m_route.reset();}
}

bool PrivateNativeRecorder::ready() const noexcept {
    std::scoped_lock lock(m_mutex);
    return m_route && m_history.epoch() && m_cut!=UINT64_MAX;
}

PrivateNativeEyeRequest PrivateNativeRecorder::claim(const NativeCameraCullingInput& input,OpenXRRuntime& runtime) noexcept try {
    std::shared_ptr<const Route> route;
    uint64_t target_revision{};
    {
        std::scoped_lock lock(m_mutex);
        if(!m_route || (m_pending && m_pending->request.lease->current())) return {};
        route=m_route;
        target_revision=m_target_revision;
    }
    if(input.stock_render_view || !input.pose || !input.pose->schedule || !valid_native_culling_input(input)) return {};
    const auto target=route->select(input);
    if(!target || !target->valid() || bool(target->ao_queue)!=bool(route->hbao_program)) return {};
    auto plan=std::make_shared<NativeCameraCullingPlan>();
    if(!plan->prepare(input,route->mapping)) return {};
    auto pending=std::make_shared<Pending>();
    const auto& s=input.source;const auto& pose=*input.pose;
    const Epoch epoch{*target,pose.session_epoch,pose.space_epoch,s.frontend,s.allocation,s.backend,s.camera,s.camera_lifetime};
    const auto key=PrivateNativeEyeRequest::frame_key(s);

    std::scoped_lock lock(m_mutex);
    if(route!=m_route || target_revision!=m_target_revision || (m_pending && m_pending->request.lease->current())) return {};
    if(m_epoch!=epoch) {
        if(m_cut==UINT64_MAX) return {};
        reset_locked();m_epoch=epoch;++m_cut;
    }
    if(!m_history.epoch() || m_eye_sequences[0]==UINT64_MAX || m_eye_sequences[1]==UINT64_MAX) return {};
    // try_lock only, no wait-frame, graphics operation or application call.
    const auto selected=runtime.claim_private_alternate_eye(key,pose,s.camera,s.camera_lifetime,m_cut,
        target->queue,target->swapchain,target->swapchain_generation,target->width,target->height,target->format);
    if(!selected) return {};
    if(m_pending) m_pending->alive.store(false,std::memory_order_release);
    pending->request={std::move(plan),selected->lease,selected->eye};
    pending->target=*target;pending->cut=m_cut;pending->pair=selected->pair;
    pending->eye_sequence=++m_eye_sequences[selected->eye];
    m_pending=pending;
    return pending->request;
} catch(...) {return {};}

std::optional<PrivateCameraLiveStream::Admission> PrivateNativeRecorder::admit(const PrivateNativeEyeRequest& request,
    const NativeLateEyeFrustum::AppliedEye& native) noexcept try {
    std::scoped_lock lock(m_mutex);
    const auto pending=m_pending;
    if(!m_route || !pending || pending->admitted || !pending->alive.load(std::memory_order_acquire) ||
        request.domain!=CameraLeaseDomain::OpenXR ||
        request.plan!=pending->request.plan || request.eye!=pending->request.eye ||
        !pending->request.matches(native) || !request.matches(native)) return {};
    const auto& p=native.preparation();const auto& s=p->source;const auto& pose=*p->pose;
    const auto& t=pending->target;
    PrivateCameraHistory::Request history{{pose.session_epoch,pose.space_epoch,s.camera_lifetime,pending->cut,
        m_route->projection_revision,m_route->model_layout_revision,t.width,t.height,t.format},
        request.eye,pending->eye_sequence,s.cpu_frame,pose.sequence,native.key().preparation,m_history.epoch()};
    // The current-only reset has real GPU producers. The native model and
    // skinning history publisher does not exist yet, so do not claim reuse.
    if(m_history.inspect(history).selection!=PrivateCameraHistory::Selection::ResetRequired) return {};
    PrivateCameraLiveStream::Admission result;
    result.preparation=p;
    result.parameters={m_route->mapping.basis,m_route->mapping.world_units_per_meter,m_route->mapping.projection,{},true};
    result.camera.pose=pose;result.camera.rendered_fov=request.plan->rendered_fovs()[request.eye];
    result.camera.pair=pending->pair;result.camera.eye=request.eye;result.camera.engine_frame=s.cpu_frame;
    result.camera.camera_owner=s.camera;result.camera.camera_generation=s.camera_lifetime;
    result.camera.camera_cut=pending->cut;
    result.eye_state=history.eye_state();
    result.native_output=PrivateCameraLiveStream::NativeOutput{t.queue,t.swapchain,t.swapchain_generation,t.width,t.height,t.format};
    result.temporal=PrivateCameraLiveStream::TemporalMode::CurrentOnlyReset;
    result.current_only_ssr=true;
    if(t.ao_queue) {
        const auto* family=request.plan->family();
        if(!family || !m_route->hbao_program || !request.plan->matches_applied_render(*p,request.eye)) return {};
        result.hbao=PrivateCameraLiveStream::Admission::Hbao{native,t.ao_queue,m_route->hbao_program,
            family->authored.projection,stereo::QuanticProjectionBranch::Unjittered};
    }
    result.current=[pending,eye=result.eye_state]() -> std::optional<PrivateCameraImageLineage::EyeState> {
        return pending->alive.load(std::memory_order_acquire) && pending->request.lease->current() ?
            std::optional(eye) : std::nullopt;
    };
    pending->admitted=true;
    return result;
} catch(...) {return {};}

void PrivateNativeRecorder::cancel(uint64_t engine_frame,const CameraRenderPose& pose) noexcept {
    std::scoped_lock lock(m_mutex);
    if(m_pending && m_pending->request.plan->input() &&
        m_pending->request.plan->input()->source.cpu_frame==engine_frame &&
        same_camera_render_pose(*m_pending->request.plan->input()->pose,pose)) reset_locked();
}

} // namespace detroitvr
