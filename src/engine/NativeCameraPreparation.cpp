#include "NativeCameraPreparation.hpp"
#include "NativeCameraCullingInput.hpp"
#include "runtime/CameraRenderIdentity.hpp"

#include <algorithm>
#include <cmath>

namespace detroitvr {
namespace {
bool finite(const NativeCameraPreparedState& s) {
    const auto good=[](const auto& v) {return std::all_of(v.begin(),v.end(),[](float x){return std::isfinite(x);});};
    return s.component && s.settings && s.native_stereo==0 && s.history_reset<=1 && s.history_reset_before<=1 &&
        ((!s.render_sources_before_culling && !s.stock_bank) || s.rendering_sources_verified()) &&
        (!s.culling_builder_matrices || s.culling_matrices_published()) &&
        std::all_of(s.packet_sources.begin(),s.packet_sources.end(),good) && good(s.native_view) &&
        good(s.native_projection) && good(s.component_projection) && good(s.alternate_projection) &&
        good(s.component_frustum) && good(s.primary_frustum);
}
}
bool NativeCameraPreparations::same_frame(const Identity& a, const Identity& b) {
    return a.frontend && a.allocation && a.frame_scope && a.backend &&
        a.frontend==b.frontend && a.allocation==b.allocation && a.frame_scope==b.frame_scope &&
        a.backend==b.backend && a.cpu_frame==b.cpu_frame;
}
bool NativeCameraPreparations::begin_frame(Identity frame, uint64_t thread, const CameraRenderPose* pose) {
    std::scoped_lock lock(m_mutex);
    const auto old=m_frames.find(frame.frontend);
    const bool overlap=old!=m_frames.end() && old->second.active;
    const bool reused=old!=m_frames.end() && old->second.identity.frame_scope>=frame.frame_scope;
    m_frames.erase(frame.frontend);
    if (m_failed || !thread || !same_frame(frame,frame) || frame.camera || frame.camera_lifetime ||
        frame.selection || overlap || reused || (pose && !valid_camera_render_pose(*pose))) return false;
    if (m_frames.size()>=64) {m_failed=true; m_frames.clear(); return false;}
    Frame current{frame,thread,true};
    if (pose) current.pose=std::make_shared<const CameraRenderPose>(*pose);
    m_frames.emplace(frame.frontend,std::move(current));
    return true;
}
bool NativeCameraPreparations::end_frame(Identity frame, uint64_t thread) {
    std::scoped_lock lock(m_mutex);
    const auto it=m_frames.find(frame.frontend);
    if (m_failed || it==m_frames.end() || !same_frame(it->second.identity,frame)) return false;
    auto& f=it->second;
    if (!f.active || f.thread!=thread || f.pending.sequence) {m_frames.erase(it); return false;}
    f.active=false;
    return true;
}
NativeCameraPreparations::Ticket NativeCameraPreparations::begin_camera(Identity source, uint64_t thread) {
    std::scoped_lock lock(m_mutex);
    const auto it=m_frames.find(source.frontend);
    if (m_failed || it==m_frames.end()) return {};
    auto& f=it->second;
    f.cameras.erase(source.camera);
    if (!same_frame(f.identity,source) || !f.active || f.thread!=thread || !source.camera ||
        !source.camera_lifetime || source.selection || f.pending.sequence) {
        f.pending={}; f.active=false; f.cameras.clear(); return {};
    }
    if (f.cameras.size()>=256 || m_sequence==UINT64_MAX) {m_failed=true; m_frames.clear(); return {};}
    f.pending={source,++m_sequence,thread};
    return f.pending;
}
bool NativeCameraPreparations::restart_stock_pose(const Ticket& t,const CameraRenderPose& previous,
    const CameraRenderPose& replacement,const CameraRenderLease& lease) {
    std::scoped_lock lock(m_mutex);
    const auto it=m_frames.find(t.source.frontend);
    if(m_failed || !t.sequence || it==m_frames.end() || !previous.schedule ||
        replacement.schedule<=previous.schedule || replacement.sequence<=previous.sequence ||
        replacement.session_epoch!=previous.session_epoch || replacement.space_epoch!=previous.space_epoch ||
        !valid_camera_render_pose(replacement)) return false;
    // Only the runtime knows whether a Wait already fixed the display time.
    // Require its new left lease for this exact cut, not just a later pose.
    const auto& id=t.source;
    if(!lease.permits_stock_restart({id.frontend,id.allocation,id.frame_scope,id.backend,id.cpu_frame},
        previous,replacement)) return false;
    auto& f=it->second;
    if(!f.active || f.restarted || f.thread!=t.thread || f.pending.sequence!=t.sequence ||
        f.pending.thread!=t.thread || f.pending.source!=t.source || !same_frame(f.identity,t.source) ||
        !f.pose || !same_camera_render_pose(*f.pose,previous)) return false;
    // Only the still-open primary preparation can latch the new camera.
    // Published auxiliary snapshots retain their own immutable pose.
    f.pose=std::make_shared<const CameraRenderPose>(replacement);
    f.restarted=true;
    return true;
}
NativeCameraPreparations::Snapshot NativeCameraPreparations::complete(const Ticket& t, const NativeCameraPreparedState& state) {
    std::scoped_lock lock(m_mutex);
    const auto it=m_frames.find(t.source.frontend);
    if (m_failed || !t.sequence || it==m_frames.end()) return {};
    auto& f=it->second;
    if (!f.active || !same_frame(f.identity,t.source) || f.thread!=t.thread ||
        f.pending.sequence!=t.sequence || f.pending.source!=t.source || f.pending.thread!=t.thread) return {};
    f.pending={};
    if (!finite(state) || (state.display_camera &&
        (!state.display_camera->matches(t.source.frontend,t.source.camera,t.source.cpu_frame) ||
            state.display_camera->component!=state.component))) return {};
    auto completed=state;
    if (const auto& input=state.early_culling_input) {
        auto expected_sources=input->renderer_sources;
        if(input->stock_render_view) {
            if(state.applied_placement_eye!=input->stock_render_view->eye) return {};
            expected_sources[4]=input->stock_render_view->applied;
        }
        if(state.stock_bank) {
            if(!input->stock_render_view || input->stock_render_view->units_per_meter<=0 ||
                input->history_reset_before!=state.history_reset_before ||
                state.stock_bank->before!=expected_sources) return {};
            expected_sources=state.stock_bank->after;
        }
        if (!valid_native_culling_input(*input) || input->source!=t.source || input->preparation!=t.sequence || input->thread!=t.thread ||
            !f.pose || !same_camera_render_pose(*input->pose,*f.pose) || input->component!=state.component || input->settings!=state.settings ||
            !state.display_camera || input->display!=*state.display_camera || expected_sources!=state.packet_sources ||
            !state.rendering_sources_verified() || !state.culling_matrices_published()) return {};
        auto owned=*input;owned.pose=f.pose;
        completed.early_culling_input=std::make_shared<const NativeCameraCullingInput>(std::move(owned));
    }
    auto result=std::make_shared<const NativeCameraPreparation>(NativeCameraPreparation{t.source,t.sequence,t.thread,f.pose,std::move(completed)});
    f.cameras[t.source.camera]=result;
    return result;
}
NativeCameraPreparations::Snapshot NativeCameraPreparations::find(Identity source) const {
    std::scoped_lock lock(m_mutex);
    const auto it=m_frames.find(source.frontend);
    if (m_failed || it==m_frames.end() || !same_frame(it->second.identity,source)) return {};
    const auto camera=it->second.cameras.find(source.camera);
    return camera!=it->second.cameras.end() && NativeCameraOwnership::same_camera_frame(source,camera->second->source)
        ? camera->second : Snapshot{};
}
NativeCameraPreparations::Snapshot NativeCameraPreparations::match(Identity source, std::span<const std::byte> packet) const {
    if (packet.size()!=stereo::kQuanticCameraPacketSize) return {};
    std::memcpy(&source.cpu_frame,packet.data()+0x28,4);
    const auto result=find(source);
    return result && result->matches(source,packet) ? result : Snapshot{};
}
NativeCameraPreparations::Snapshot NativeCameraPreparations::primary(Identity frame, const NativeDisplayCamera& display) const {
    std::scoped_lock lock(m_mutex);
    const auto it=m_frames.find(frame.frontend);
    if (m_failed || it==m_frames.end() || frame.camera || frame.camera_lifetime || frame.selection ||
        !same_frame(it->second.identity,frame) ||
        !display.matches(frame.frontend,display.camera,frame.cpu_frame)) return {};
    const auto camera=it->second.cameras.find(display.camera);
    if (camera==it->second.cameras.end() || !camera->second->state.display_camera ||
        *camera->second->state.display_camera!=display) return {};
    return camera->second;
}
void NativeCameraPreparations::retire_camera(uint64_t camera) {
    std::scoped_lock lock(m_mutex);
    for (auto& [unused,f]:m_frames) {
        f.cameras.erase(camera);
        if (f.pending.source.camera==camera) f.pending={};
    }
}
void NativeCameraPreparations::retire_frontend(uint64_t frontend) {
    std::scoped_lock lock(m_mutex); m_frames.erase(frontend);
}
void NativeCameraPreparations::invalidate() {
    std::scoped_lock lock(m_mutex); m_failed=true; m_frames.clear();
}
bool NativeCameraPreparations::healthy() const {
    std::scoped_lock lock(m_mutex); return !m_failed;
}
size_t NativeCameraPreparations::retained_preparations() const {
    std::scoped_lock lock(m_mutex);
    size_t total{}; for (const auto& [unused,f]:m_frames) total+=f.cameras.size();
    return total;
}
} // namespace detroitvr
