#include "StockAfrCamera.hpp"
#include "runtime/StockDisplayLaunch.hpp"
#include "StockDisplayRepeat.hpp"
#include "StockPairedViewport.hpp"
#include "StockSingleViewport.hpp"
#include "common/StockAtlasFrame.hpp"
#include "common/StockProfile.hpp"

#include "runtime/StereoRuntime.hpp"
#include "runtime/StockHudFraming.hpp"

#include <algorithm>

namespace detroitvr {

bool StockAfrCamera::Target::same_swapchain(const Target& b) const noexcept {
    return queue==b.queue && swapchain==b.swapchain && generation==b.generation &&
        width==b.width && height==b.height && format==b.format;
}

bool StockAfrCamera::Target::valid() const noexcept {
    return queue && swapchain && generation && acquisition && width && height && format;
}

bool StockAfrCamera::Epoch::matches(const Epoch& b) const noexcept {
    return frontend==b.frontend && lifetime==b.lifetime && backend==b.backend && camera==b.camera &&
        camera_lifetime==b.camera_lifetime && session==b.session && space==b.space &&
        framing==b.framing && calibration==b.calibration && target.same_swapchain(b.target);
}

void StockAfrCamera::update_target(const Target& target) {
    std::scoped_lock lock(m_mutex);
    if(target.valid()) m_target=target;
}

void StockAfrCamera::retire_target(VkSwapchainKHR swapchain) {
    std::scoped_lock lock(m_mutex);
    // An expired reservation can outlive the swapchain during a resize.
    // It must not arm a drain for a target that can never present again.
    for(auto& r:m_pending) if(r && r->target.swapchain==swapchain) {
        if(atlas::enabled()) atlas::Recorder::disarm(r->pose.schedule,r->key.engine_frame);
        r.reset();
    }
    if(m_epoch && m_epoch->target.swapchain==swapchain) {
        m_history={};
        m_upload_pacing={};
        m_epoch.reset();
        m_left_rig.reset();
        m_right_sample.reset();
    }
    if(m_last_modified && m_last_modified->swapchain==swapchain) {
        m_last_modified.reset();
        m_drain_for_panel=false;
        m_monitor={};
    }
    if(m_target && m_target->swapchain==swapchain) m_target.reset();
    if(m_last_candidate && m_last_candidate->swapchain==swapchain) m_last_candidate.reset();
    if(m_left_present && m_left_present->target.swapchain==swapchain) m_left_present.reset();
}

void StockAfrCamera::missed_eye(const Ready& frame) {
    std::scoped_lock lock(m_mutex);
    const auto& lost=frame.receipt;
    // A proven right WSI successor consumes its own reservation even if
    // its XR deadline elapsed. Do not drop an already placed next left.
    // panel_for still excludes the last two potentially modified images.
    if(lost.eye==1 && lost.pair && lost.camera_cut==m_cut && m_left_present &&
        lost.pose.schedule==m_left_present->schedule &&
        frame.previous_present.same_swapchain(m_left_present->target)) {
        for(auto& lane:m_history) if(lane.frame<=lost.engine_frame) lane={};
        return;
    }
    m_history={};
    if(m_last_modified) {
        m_drain_for_panel=true;
        m_monitor=frame.previous_present.same_swapchain(*m_last_modified) ? frame.monitor : MonitorDrain{};
    }
}

std::optional<bool> StockAfrCamera::panel_for(const Target& t) {
    std::scoped_lock lock(m_mutex);
    if(!t.valid()) return {};
    const bool recovery=m_last_candidate && m_last_candidate->same_swapchain(t) &&
        t.acquisition>=m_last_candidate->acquisition && t.acquisition-m_last_candidate->acquisition<=3;
    if(!m_last_modified || !m_last_modified->same_swapchain(t)) return recovery;
    if(t.acquisition<=m_last_modified->acquisition || t.acquisition-m_last_modified->acquisition<=2)
        return {};
    for(const auto& pending:m_pending)
        if(pending && pending->view && pending->request.lease && pending->request.lease->current()) return {};
    return recovery;
}

uint64_t StockAfrCamera::spectator_cut(const Target& t,bool* draining) {
    std::scoped_lock lock(m_mutex);
    if(draining) *draining=m_drain_for_panel;
    if((m_drain_for_panel && !draining) || !t.valid() || !m_epoch || !m_epoch->target.same_swapchain(t) ||
        !m_last_candidate || !m_last_candidate->same_swapchain(t) ||
        t.acquisition<m_last_candidate->acquisition)
        return 0;
    // A late Native present can already be the second acquire. Losing that
    // first restore also breaks the GPU's consecutive-acquire check for the
    // whole drain. Preserve only the known monitor shot, never an XR ticket.
    const auto age=t.acquisition-m_last_candidate->acquisition;
    if(m_drain_for_panel && m_monitor.saved_cut && m_monitor.current_cut==m_cut &&
        t.acquisition>=m_monitor.rejected_acquire && t.acquisition-m_monitor.rejected_acquire<=2 &&
        age<=(t.acquisition==m_monitor.rejected_acquire ? 2u : 1u)) return m_monitor.saved_cut;
    if(age>(m_drain_for_panel ? 1u : 2u)) return 0;
    // The CPU can already be on the new shot while the previous left is
    // going to the monitor. Never use its cut for an XR receipt or a drain.
    if(!m_drain_for_panel) for(const auto& r:m_pending)
        if(r && r->deferred_left && r->outgoing_cut && r->cut==m_cut &&
            r->target.same_swapchain(t) && t.acquisition>r->target.acquisition &&
            t.acquisition-r->target.acquisition==1) return r->outgoing_cut;
    return m_cut;
}

void StockAfrCamera::panel_presented(const Target& t) {
    std::scoped_lock lock(m_mutex);
    // A clean successful desktop present can retire a drain independently
    // of whether the XR worker needed to copy that image for a menu.
    if(m_last_modified && m_last_modified->same_swapchain(t) &&
        t.acquisition>m_last_modified->acquisition && t.acquisition-m_last_modified->acquisition>2) {
        m_drain_for_panel=false;
        m_monitor={};
        m_last_modified.reset();
    }
}

StockAfrCamera::Reservation* StockAfrCamera::find(const CameraFrameKey& key) noexcept {
    for(auto& r:m_pending) if(r && r->key==key) return &*r;
    return nullptr;
}

bool StockAfrCamera::begin(StereoCameraRuntime& runtime,const NativeCameraOwnership::Identity& frame,CameraRenderPose& pose) {
    DVR_ZONE("AFR camera begin");
    const auto key=PrivateNativeEyeRequest::frame_key(frame);
    Target target;
    bool defer_left{};
    {
        std::scoped_lock lock(m_mutex);
        m_last_candidate=m_target;
        for(auto& r:m_pending) if(r && (r->request.lease ? !r->request.lease->current() :
            (key.engine_frame>r->key.engine_frame && key.engine_frame-r->key.engine_frame>1))) {
            // Keep a placed but expired right through its exact WSI successor
            // for monitor cleanup. take() still rejects it for OpenXR.
            if(r->request.eye==1 && r->view && r->applied && m_left_present && m_target &&
                m_left_present->schedule==r->pose.schedule && m_left_present->target.same_swapchain(*m_target) &&
                m_target->acquisition==m_left_present->acquisition) {
                continue;
            }
            if(r->view && m_last_modified && r->target.same_swapchain(*m_last_modified))
                m_drain_for_panel=true;
            if(atlas::enabled()) atlas::Recorder::disarm(r->pose.schedule,r->key.engine_frame);
            r.reset();
        }
        if(m_drain_for_panel || !m_target || find(key) || std::ranges::all_of(m_pending,[](const auto& p){return p.has_value();}) ||
            !key.frontend || !key.lifetime ||
            !key.scope || !key.backend || !key.engine_frame)
            return false;
        target=*m_target;
        defer_left=m_epoch && m_epoch->frontend==key.frontend && m_epoch->lifetime==key.lifetime &&
            m_epoch->backend==key.backend && m_epoch->target.same_swapchain(target) &&
            m_upload_pacing.delay_left(m_cut,key.engine_frame);
    }
    StockFraming framing{};
    if(!runtime.begin_stock_camera_frame(key,pose,&framing,defer_left)) return false;
    DVR_PAIR(pose.schedule);
    {
        std::scoped_lock lock(m_mutex);
        if(m_target && m_target->same_swapchain(target) && m_target->acquisition>=target.acquisition &&
            m_target->acquisition-target.acquisition<=1 && !find(key))
            for(auto& r:m_pending) if(!r) {
                r=Reservation{key,pose,target};
                r->framing=framing;
                return true;
            }
    }
    runtime.abandon_private_camera_frame(pose,key.engine_frame,true);
    return false;
}

bool StockAfrCamera::cancel(const NativeCameraOwnership::Identity& frame,const CameraRenderPose& pose) {
    std::scoped_lock lock(m_mutex);
    const auto* slot=find(PrivateNativeEyeRequest::frame_key(frame));
    if(!slot || !same_camera_render_pose(slot->pose,pose)) return false;
    for(auto& r:m_pending) if(r && same_camera_render_pose(r->pose,pose)) {
        if(atlas::enabled()) atlas::Recorder::disarm(r->pose.schedule,r->key.engine_frame);
        if(r->view && m_last_modified && r->target.same_swapchain(*m_last_modified))
            m_drain_for_panel=true;
        r.reset();
    }
    return true;
}

std::optional<StockNativeRenderView> StockAfrCamera::select(StereoCameraRuntime& runtime,
    const NativeCameraOwnership::Identity& camera,CameraRenderPose& pose,const stereo::Matrix4& authored,
    float units_per_meter,uint8_t history_reset,std::optional<CameraRenderLease>* restart_lease) {
    if(restart_lease) restart_lease->reset();
    DVR_ZONE("AFR camera select");
    DVR_PAIR(pose.schedule);
    std::scoped_lock lock(m_mutex);
    auto* slot=find(PrivateNativeEyeRequest::frame_key(camera));
    if(m_drain_for_panel || !slot || slot->camera || !m_target || !slot->target.same_swapchain(*m_target) ||
        m_target->acquisition<slot->target.acquisition || m_target->acquisition-slot->target.acquisition>1 ||
        !same_camera_render_pose(slot->pose,pose) || !camera.camera || !camera.camera_lifetime || camera.selection ||
        history_reset>1)
        return {};
    const auto& t=slot->target;
    const Epoch epoch{camera.frontend,camera.allocation,camera.backend,camera.camera,camera.camera_lifetime,
        pose.session_epoch,pose.space_epoch,t,slot->framing,pose.calibration};
    // Compare L0 -> R0 -> L1, not L0 -> L1 with a one-tick limit. Only
    // the matching adjacent right is eligible. R1 still renders from L1.
    const bool same=m_epoch && m_epoch->matches(epoch);
    const bool adjacent=same && m_left_rig && m_right_sample && m_right_sample->cut==m_cut &&
        m_right_sample->schedule==m_left_rig->schedule && m_right_sample->pair==m_left_rig->pair &&
        pose.schedule>m_right_sample->schedule && camera.cpu_frame>m_right_sample->frame &&
        camera.cpu_frame-m_right_sample->frame==1;
    using Cut=StereoCameraRuntime::StockCut;
    using Step=StockNativeRenderView::Step;
    auto reason=Cut::None;
    std::optional<stereo::Matrix4> incoming,reference;
    if(!same) reason=Cut::Identity;
    else if(m_left_rig && m_left_rig->cut==m_cut) {
        const auto& prev=adjacent ? *m_right_sample : *m_left_rig;
        if(history_reset && !prev.history_reset) reason=Cut::History;
        else if(prev.scale!=units_per_meter) reason=Cut::Scale;
        else {
            // Only completed, consecutive authored samples can corroborate
            // fast motion. A restart can seed a direction but never an eye.
            if(prev.completed && camera.cpu_frame>prev.frame && camera.cpu_frame-prev.frame==1 &&
                (adjacent || prev.schedule==pose.schedule) && !history_reset && !prev.history_reset)
                incoming=prev.view;
            switch(StockNativeRenderView::step(prev.view,authored,units_per_meter,incoming ? prev.previous : std::nullopt)) {
                case Step::Continuous: break;
                case Step::Travel: reference=prev.previous; break;
                case Step::Translation:
                    runtime.note_stock_translation_cut(incoming.has_value(),prev.previous.has_value());
                    reason=Cut::Translation;
                    break;
                case Step::Rotation: incoming.reset(); reason=Cut::Rotation; break;
                case Step::Invalid: return {};
            }
        }
    }
    const bool changed=reason!=Cut::None;
    const bool crossing=changed && m_left_rig && m_left_rig->schedule==pose.schedule &&
        m_left_rig->cut==m_cut && camera.cpu_frame>m_left_rig->frame && camera.cpu_frame-m_left_rig->frame==1;
    if(changed) {
        if(m_cut==UINT64_MAX) return {};
        if(m_epoch) runtime.note_stock_cut(reason);
        m_left_rig.reset();
        m_right_sample.reset();
        m_history={};
        const bool continuing=m_epoch && m_epoch->frontend==epoch.frontend && m_epoch->lifetime==epoch.lifetime &&
            m_epoch->backend==epoch.backend && m_epoch->session==epoch.session &&
            m_epoch->space==epoch.space && m_epoch->target.same_swapchain(t);
        if(!continuing) m_upload_pacing={};
        // The first WSI acquire at a cut may still belong to the outgoing
        // shot. spectator_cut uses this only if take() actually deferred it.
        if(continuing && stock_single_source() && m_epoch->framing==epoch.framing &&
            m_epoch->calibration==epoch.calibration) slot->outgoing_cut=m_cut;
        m_epoch=epoch;
        ++m_cut;
    }
    CameraRenderPose replacement{};
    const bool strict=StockDisplayRepeat::required.load(std::memory_order_acquire);
    if(strict && !StockDisplayRepeat::current && m_left_rig && m_left_rig->schedule==pose.schedule)
        return {};
    const auto eye=runtime.claim_private_alternate_eye(slot->key,pose,camera.camera,camera.camera_lifetime,
        m_cut,t.queue,t.swapchain,t.generation,t.width,t.height,t.format,CameraLeaseDomain::StockOpenXR,t.acquisition,
        crossing && restart_lease && !StockDisplayRepeat::current ? &replacement : nullptr);
    if(!eye || (strict && eye->eye && !StockDisplayRepeat::current) || (stock_single_source() && eye->eye)) return {};
    if(auto* repeat=StockDisplayRepeat::current; repeat &&
        (eye->eye!=1 || replacement.schedule || !repeat->accept(camera,pose.schedule,authored))) return {};
    if(replacement.schedule) {
        // The old left may still be heading to WSI. Retire only that ticket;
        // its lease is dead and its draw cannot identify the replacement.
        for(auto& prior:m_pending) {
            if(!prior || &*prior==slot || prior->pose.schedule!=pose.schedule) continue;
            if(prior->applied && !prior->request.eye && prior->cut==m_cut-1 &&
                prior->target.same_swapchain(t) && t.acquisition>=prior->target.acquisition &&
                t.acquisition-prior->target.acquisition<=1 &&
                prior->pose.session_epoch==replacement.session_epoch &&
                prior->pose.space_epoch==replacement.space_epoch)
                slot->outgoing_cut=prior->cut;
            prior.reset();
        }
        if(m_left_present && m_left_present->schedule==pose.schedule) m_left_present.reset();
        pose=slot->pose=replacement;
        *restart_lease=eye->lease;
    }
    std::optional<stereo::Matrix4> origin;
    if(eye->eye==1) {
        if(!m_left_rig || m_left_rig->schedule!=pose.schedule || m_left_rig->pair!=eye->pair ||
            m_left_rig->cut!=m_cut || camera.cpu_frame<=m_left_rig->frame ||
            camera.cpu_frame-m_left_rig->frame!=1) return {};
        origin=m_left_rig->view;
    }
    std::optional<stereo::Matrix4> prior;
    if(eye->eye) prior=m_left_rig->damp_from;
    else if(pose.calibration.smooth_rig() && !changed && !history_reset && !reference && m_left_rig &&
            m_left_rig->completed && !m_left_rig->history_reset && m_left_rig->schedule+1==pose.schedule) {
        const auto& prev=adjacent ? *m_right_sample : *m_left_rig;
        if(prev.completed && !prev.history_reset && prev.frame+1==camera.cpu_frame &&
           StockNativeRenderView::continuous(prev.view,authored,units_per_meter)) prior=prev.view;
    }
    std::optional<float> floorY;
    if(atlas::enabled() && !changed && !history_reset && pose.calibration.guard==3 && pose.calibration.horizon!=2)
        floorY=atlas::depth_guard.minimum(m_cut,eye->pair,atlas::DepthGuard::Clock::now());
    const auto selected=StockNativeRenderView::tracked(authored,pose,eye->eye,units_per_meter,origin,
        eye->eye ? reference : std::nullopt,prior,floorY);
    if(!selected) return {};
    if(!eye->eye && selected->floor_lift>0) ++atlas::depth_guard.floorLifts;
    if(auto* repeat=StockDisplayRepeat::current) repeat->right_lease=eye->lease;
    if(reference) runtime.note_stock_travel(eye->eye);
    if(!eye->eye) {
        m_left_rig=Rig{authored,pose.schedule,eye->pair,m_cut,camera.cpu_frame,units_per_meter,history_reset,false,incoming};
        m_left_rig->damp_from=prior;
        m_left_rig->hud=runtime.stock_hud_tuning();
        m_right_sample.reset();
    }
    slot->hud=m_left_rig->hud;
    slot->history_reset=history_reset;
    slot->camera=camera;
    slot->view=selected;
    m_last_modified=*m_target;
    slot->request={nullptr,eye->lease,eye->eye,CameraLeaseDomain::StockOpenXR};
    slot->pair=eye->pair;
    slot->cut=m_cut;
    slot->expected_acquire=eye->expected_acquire;
    return selected;
}

PrivateNativeEyeRequest StockAfrCamera::claim(const NativeCameraCullingInput& input) {
    DVR_ZONE("AFR cull");
    if(input.pose) DVR_PAIR(input.pose->schedule);
    std::scoped_lock lock(m_mutex);
    auto* slot=find(PrivateNativeEyeRequest::frame_key(input.source));
    if(!slot || !slot->view || slot->camera!=input.source || slot->request.plan ||
        slot->view!=input.stock_render_view || input.history_reset_before!=slot->history_reset || !input.pose ||
        !same_camera_render_pose(*input.pose,slot->pose)) return {};
    const auto scale=slot->view->units_per_meter;
    auto plan=std::make_shared<NativeCameraCullingPlan>();
    const PrivateCameraMapping mapping{{1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1},scale,
        stereo::CameraProjectionPolicy::RuntimeFov};
    if(!plan->prepare(input,mapping)) return {};
    const auto index=slot->request.eye;
    const auto& eye=plan->family()->eyes[index];
    auto sources=input.renderer_sources;
    sources[4]=slot->view->applied;
    if(!slot->cut || slot->cut!=m_cut) return {};
    auto bank=StockRenderBank::make(sources,index,eye.unjittered_projection,eye.projection,
        slot->cut,input.source.cpu_frame,slot->history_reset ? nullptr : &m_history[index]);
    stereo::QuanticPacketSource decoded;
    if(stereo::decode_quantic_renderer_sources(bank.after,input.source.cpu_frame,decoded)!=
        stereo::QuanticPacketResult::Matched) return {};
    slot->request.stock_bank=std::move(bank);
    slot->request.plan=std::move(plan);
    // Workers can still be recording the first eye after the second claim.
    // Widen only the journal; the GPU lab still requires the exact left source.
    if(stock_display_launch.load(std::memory_order_relaxed)==StockDisplayLaunch::Geometry)
        StockGeometryWindow::arm(StockPairedViewport::sample(slot->pair));
    return slot->request;
}

bool StockAfrCamera::complete(const PrivateNativeEyeRequest& request,const NativeLateEyeFrustum::AppliedEye& eye) {
    DVR_ZONE("AFR cull complete");
    std::scoped_lock lock(m_mutex);
    if(!eye.preparation()) return false;
    auto* slot=find(PrivateNativeEyeRequest::frame_key(eye.preparation()->source));
    if(!slot || slot->applied || request.plan!=slot->request.plan ||
        request.eye!=slot->request.eye || request.domain!=CameraLeaseDomain::StockOpenXR ||
        !slot->request.matches(eye) || !request.matches(eye)) return false;
    slot->applied=eye.preparation();
    if(slot->view && m_left_rig && slot->cut==m_cut &&
        m_left_rig->schedule==slot->pose.schedule && m_left_rig->pair==slot->pair) {
        if(request.eye==0) m_left_rig->completed=true;
        else {
            m_right_sample=Rig{slot->view->authored,slot->pose.schedule,slot->pair,slot->cut,
                slot->applied->source.cpu_frame,slot->view->units_per_meter,slot->history_reset,true};
            if(m_left_rig->completed && !m_left_rig->history_reset && !slot->history_reset)
                m_right_sample->previous=m_left_rig->view;
        }
    }
    if(request.lease) request.lease->note_right(CameraRenderLease::Milestone::Applied);
    return true;
}

bool StockAfrCamera::owns(const NativeCameraPreparations::Snapshot& p) {
    std::scoped_lock lock(m_mutex);
    const auto* slot=p ? find(PrivateNativeEyeRequest::frame_key(p->source)) : nullptr;
    return slot && p==slot->applied && slot->request.lease && slot->request.lease->current();
}

NativeCameraPreparations::Snapshot StockAfrCamera::uploaded(
    const NativeCameraOwnership::Table& table,const QuanticUploadSlice& upload,
    const StockViewportPublication& publication,std::optional<CameraRenderLease>& lease,StockHudLens* hud) {
    DVR_ZONE("AFR viewport upload");
    DVR_RECORD(viewport());
    if(hud) *hud={};
    std::scoped_lock lock(m_mutex);
    Reservation* slot{};
    for(auto& r:m_pending) if(r && r->applied && r->applied->source.frame_scope==table.frame_scope) {
        if(slot) return {};slot=&*r;
    }
    if(!slot || slot->upload || slot->upload_failure!=Reservation::UploadFailure::None ||
        !slot->request.lease || !slot->request.lease->current()) return {};
    const auto& p=slot->applied;
    const auto& s=p->source;
    if(table.frontend!=s.frontend || table.allocation!=s.allocation ||
        table.frame_scope!=s.frame_scope || table.backend!=s.backend) return {};
    const NativeCameraOwnership::Viewports* matched{};
    for(const auto& row:table.members) {
        if(row.auxiliary_camera || !row.packet || row.packet->stock_append_only ||
            row.packet->preparation!=p) continue;
        if(!p->matches(row.packet->identity,row.packet->bytes)) return {};
        if(matched) return {};
        matched=&row;
    }
    if(!matched) return {};
    // Only retain a lane actually seen in the native upload. A missed eye,
    // discontinuity or a different camera lifetime resets motion to current.
    if(!p->state.stock_bank || !p->state.rendering_sources_verified()) return {};
    // A complete previous pair can still be in flight when the next left
    // starts a shot. Its own live lease can certify its exact upload, but
    // cannot publish temporal data or pacing into the successor's lanes.
    const bool current=slot->cut==m_cut;
    if(!current && (slot->cut>=m_cut || slot->request.eye!=1 || !m_left_present ||
        m_left_present->schedule!=slot->pose.schedule)) return {};
    if(current) m_upload_pacing.observe(slot->cut,s.cpu_frame,publication);
    DVR_PAIR(slot->pair);
    if(!publication.accepted) {
        // An observed native Unmap is not evidence that the submit ledger
        // accepted the viewport. Never advance motion history on rejection.
        slot->upload_failure=publication.conflict.expired() ?
            Reservation::UploadFailure::Other : Reservation::UploadFailure::ImageConflict;
        if(current) m_history[slot->request.eye]={};
        return {};
    }
    const auto& sources=p->state.packet_sources;
    const auto index=slot->request.eye;
    if(atlas::enabled()) {
        std::array<StockHudLens,2> lenses{};
        if(!index && current)
            for(unsigned i=0;i<2;++i) lenses[i]=stock_hud_lens(slot->pose,slot->pair,i,slot->hud);
        atlas::Recorder::publish(slot->pose.schedule,slot->pair,slot->cut,s.cpu_frame,
            {slot->target.width,slot->target.height},!index && current && slot->request.plan ?
                slot->request.plan->family() : nullptr,lenses,
            slot->pose.calibration.guard==3 && slot->view ? slot->view->units_per_meter : 0.f);
    }
    if(!index && current && stock_display_launch.load(std::memory_order_relaxed)==StockDisplayLaunch::Geometry &&
       slot->request.plan && slot->request.plan->family()) {
        StockSingleViewport::recorder().publish({slot->pose.schedule,slot->pair,slot->cut,slot->key},
            *slot->request.plan->family(),slot->history_reset!=0,matched->records);
    }
    if(StockDisplayRepeat::required && stock_display_launch.load(std::memory_order_relaxed)!=StockDisplayLaunch::Headset &&
       StockPairedViewport::sample(slot->pair)) {
        StockPairedViewport::recorder().observe(index,
            {slot->pose.schedule,slot->pair,slot->cut,slot->key},matched->records);
    }
    if(current) m_history[index]={slot->cut,index,s.cpu_frame,sources[0],sources[1],sources[4]};
    slot->upload=upload;
    if(hud && (slot->framing==StockFraming::Full || (atlas::enabled() && !index)))
    {
        auto tuning=slot->hud;
        if(stock_mono()) {
            // Preserve saved stereo preferences, but there is no disparity to correct.
            tuning.marker_relief=0;
            tuning.shared_markers=0;
        }
        *hud=stock_hud_lens(slot->pose,slot->pair,index,tuning);
    }
    lease=slot->request.lease;
    lease->note_right(CameraRenderLease::Milestone::Uploaded);
    return p;
}

std::optional<StockAfrCamera::Ready> StockAfrCamera::take(const Target& present,
    const NativeCameraPreparation* submitted_left) {
    DVR_ZONE("AFR match present");
    std::scoped_lock lock(m_mutex);
    std::optional<Reservation>* slot{};
    for(auto& r:m_pending) if(r && (!slot || r->key.engine_frame<(*slot)->key.engine_frame)) slot=&r;
    if(!slot) return {};
    auto& r=**slot;
    const bool same=r.target.same_swapchain(present);
    if(r.request.eye==1 && m_left_present && m_left_present->schedule==r.pose.schedule &&
        m_left_present->target.same_swapchain(present) && m_left_present->acquisition!=UINT64_MAX)
        r.expected_acquire=m_left_present->acquisition+1;
    if(same && (present.acquisition<=r.target.acquisition || present.acquisition<r.expected_acquire)) return {};
    // The CPU can upload frame N while frame N-1 is still headed to Present.
    // Defer *only* the unanchored left eye, within the original two-acquire
    // bound. Once left is selected, right must land on the very next image.
    if(same && !r.expected_acquire && !r.request.eye && present.acquisition-r.target.acquisition<2 &&
        (!r.upload || !r.applied || submitted_left!=r.applied.get())) {
        r.deferred_left=true;
        return {};
    }
    auto pending=std::move(r);
    if(atlas::enabled()) atlas::Recorder::disarm(pending.pose.schedule,pending.key.engine_frame);
    DVR_PAIR(pending.pair);
    slot->reset();
    if(pending.request.lease) pending.request.lease->note_right(CameraRenderLease::Milestone::Presented);
    Ready out;
    out.receipt.pose=pending.pose;
    out.receipt.engine_frame=pending.key.engine_frame;
    out.previous_present=pending.target;
    // A late right eye still changes the monitor. Identify that placement
    // only for the exact successor to this pair's left; this is NOT an XR
    // receipt (the writer and draw are certified separately at Present).
    // The GPU upload callback can arrive after lease revocation. A confirmed
    // native placement is sufficient for hiding that right on the monitor;
    // it must still fail the native-upload test below for XR.
    if(same && pending.applied && pending.view && pending.request.eye==1 &&
        pending.expected_acquire==present.acquisition && pending.cut==m_cut && m_left_present &&
        m_left_present->schedule==pending.pose.schedule && m_left_present->target.same_swapchain(present) &&
        present.acquisition>m_left_present->acquisition && present.acquisition-m_left_present->acquisition==1) {
        out.receipt.eye=1;
        out.receipt.camera_cut=pending.cut;
        out.receipt.pair=pending.pair;
    }
    if(!same) out.rejection="target-changed";
    else if(!pending.camera) out.rejection="camera-selection";
    else if(!pending.request.plan) out.rejection="camera-plan";
    else if(!pending.applied) out.rejection="camera-application";
    else if(pending.upload_failure==Reservation::UploadFailure::ImageConflict) {
        out.rejection="viewport-image-overlap";
        out.right_image_conflict=out.receipt.eye==1;
    }
    else if(pending.upload_failure==Reservation::UploadFailure::Other) out.rejection="viewport-publication";
    else if(!pending.upload || !pending.request.lease || !pending.request.lease->current()) {
        out.rejection=pending.upload ? "expired-lease" : "native-upload";
        if(stock_single_source() && pending.cut && pending.cut==m_cut && !pending.request.eye &&
           present.acquisition>pending.target.acquisition && present.acquisition-pending.target.acquisition<=2)
            out.monitor={present.acquisition,m_cut,pending.outgoing_cut && pending.outgoing_cut+1==m_cut ?
                pending.outgoing_cut : m_cut};
#ifdef DETROITVR_PROFILE
        // Zone value identifies the pair. A revoked lease deliberately
        // rejects a callback even if the native placement succeeded.
        if(pending.upload) {
            DVR_MISS("Native expired before present");
        } else if(!pending.request.lease || !pending.request.lease->current()) {
            if(pending.request.eye) DVR_MISS("AFR missing upload R revoked");
            else DVR_MISS("AFR missing upload L revoked");
        } else {
            if(pending.request.eye) DVR_MISS("AFR missing upload R live");
            else DVR_MISS("AFR missing upload L live");
        }
#endif
    }
    else if((!pending.request.eye && present.acquisition-pending.target.acquisition>2) ||
        (pending.request.eye && !pending.expected_acquire) ||
        (pending.expected_acquire && present.acquisition!=pending.expected_acquire)) out.rejection="acquisition-gap";
    if(out.rejection) return out;
    if(!pending.request.eye) m_left_present=LeftPresent{pending.pose.schedule,present.acquisition,present};
    out.receipt.eye=pending.request.eye;
    out.receipt.pair=pending.pair;
    out.receipt.camera_cut=pending.cut;
    out.receipt.camera_owner=pending.camera->camera;
    out.receipt.camera_generation=pending.camera->camera_lifetime;
    out.receipt.recording_transaction=pending.applied->sequence;
    out.receipt.rendered_fov=pending.request.plan->rendered_fovs()[pending.request.eye];
    out.receipt.stock_shared_pose=true;
    out.preparation=std::move(pending.applied);
    out.upload=*pending.upload;
    return out;
}

} // namespace detroitvr
