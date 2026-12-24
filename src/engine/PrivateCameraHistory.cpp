#include "PrivateCameraHistory.hpp"
#include "common/QuanticTemporalCamera.hpp"

#include <array>
#include <cmath>
#include <glm/gtc/type_ptr.hpp>

namespace detroitvr {
bool PrivateCameraHistory::valid(const Context& c) {
    return c.session && c.space && c.camera_lifetime && c.cut && c.projection_revision &&
        c.model_layout_revision && c.width && c.height && c.format;
}
bool PrivateCameraHistory::aliases(std::span<const Slice> a,std::span<const Slice> b) {
    for(const auto& x:a) for(const auto& y:b) {
        if (x.resource==y.resource && x.generation==y.generation) return true;
        if(x.allocation==y.allocation && x.allocation_generation==y.allocation_generation &&
            (x.offset>=y.offset ? x.offset-y.offset<y.size : y.offset-x.offset<x.size)) return true;
    }
    return false;
}
bool PrivateCameraHistory::valid_resources(std::span<const Slice> resources,uint32_t eye) {
    if(resources.size()<5 || resources.size()>256) return false;
    std::array<bool,5> roles{};
    for(size_t i{};i<resources.size();++i) {
        const auto& s=resources[i]; const auto role=static_cast<size_t>(s.role);
        if(role>=roles.size() || !s.resource || !s.generation || !s.allocation || !s.allocation_generation ||
            !s.size || s.offset>UINT64_MAX-s.size || !s.content || s.eye!=eye || !s.lifetime) return false;
        roles[role]=true;
        if(aliases(resources.subspan(i,1),resources.first(i))) return false;
    }
    for(bool role:roles) if(!role) return false;
    return true;
}
PrivateCameraHistory::Result PrivateCameraHistory::inspect(const Request& r) const {
    if(!m_epoch || r.history_epoch!=m_epoch || !valid(r.context) || r.eye>1 || !r.eye_sequence || !r.pose || !r.culling_proof) return {};
    if(r.context.session<m_session || (r.context.session==m_session &&
        (r.context.space<m_space || (r.context.space==m_space && (r.pose<m_pose || r.engine_frame<m_engine_frame))))) return {};
    // One simulation/pose can produce two eyes, not two different shots.
    // Do not let a cut between the eyes repurpose the existing reservation.
    if(r.context.session==m_session && r.context.space==m_space && r.pose==m_pose &&
        r.engine_frame==m_engine_frame && r.context!=m_latest_context) return {};
    const auto& old=m_completed[r.eye];
    if(!old || old->context!=r.context) return {Selection::ResetRequired,{}};
    if(r.eye_sequence<=old->eye_sequence || r.engine_frame<=old->output.camera.frame || r.pose<=old->output.camera.pose) return {};
    if(old->eye_sequence==UINT64_MAX || r.eye_sequence!=old->eye_sequence+1) return {Selection::ResetRequired,{}};
    const auto& earlier=m_earlier[r.eye];
    if(!earlier || earlier->eye_sequence==UINT64_MAX || earlier->eye_sequence+1!=old->eye_sequence ||
        earlier->engine_frame>=old->output.camera.frame || earlier->pose>=old->output.camera.pose)
        return {Selection::ResetRequired,old,{}};
    return {Selection::Reuse,old,earlier};
}
bool PrivateCameraHistory::prepare_taa(const Request& request, const stereo::PrivateEyeCamera& current,
    const stereo::Matrix4& crop, std::span<const std::byte> source, std::vector<std::byte>& output) const {
    const auto selected=inspect(request);
    if(selected.selection!=Selection::Reuse || !selected.previous || !selected.previous_previous ||
        !stereo::rigid_view_matrix(current.view) || !stereo::finite_matrix(current.unjittered_projection) ||
        !stereo::finite_matrix(current.unjittered_view_projection)) return false;
    const auto computed=glm::make_mat4(current.unjittered_projection.data())*glm::make_mat4(current.view.data());
    const auto actual=glm::make_mat4(current.unjittered_view_projection.data());
    for(int c=0;c<4;++c) for(int r=0;r<4;++r)
        if(!std::isfinite(computed[c][r]) || std::abs(computed[c][r]-actual[c][r])>.0003f) return false;
    return stereo::prepare_quantic_taa_constants(source,current.unjittered_view_projection,
        selected.previous->matrices.unjittered_view_projection,
        selected.previous_previous->matrices.unjittered_view_projection,crop,output);
}
bool PrivateCameraHistory::commit(const Request& r,Completed completed,bool gpu_completed,bool reset_without_history) {
    const auto state=inspect(r);
    if(!gpu_completed || state.selection==Selection::Unavailable ||
        (state.selection==Selection::ResetRequired && !reset_without_history) || completed.context!=r.context ||
        completed.eye_sequence!=r.eye_sequence || completed.output.camera.eye!=r.eye || completed.output.camera.frame!=r.engine_frame ||
        completed.output.camera.pose!=r.pose || !completed.output.camera.transaction || !completed.output.camera.source ||
        completed.output.camera.source_generation!=r.context.camera_lifetime || completed.output.camera.eye_state!=r.eye_state() ||
        !completed.output.version || !completed.output.visibility_dependency || !completed.output.target.acquire || !completed.output.target.generation ||
        !completed.output.target.swapchain || completed.output.target.image!=completed.output.resource.handle ||
        !completed.output.target.resource_generation ||
        completed.output.resource.swapchain!=completed.output.target.swapchain ||
        completed.output.resource.swapchain_generation!=completed.output.target.resource_generation ||
        completed.output.resource.image_index!=completed.output.target.index ||
        !completed.output.resource.generation || !completed.output.operation.queue || !completed.output.operation.submit ||
        !completed.output.operation.command || !completed.output.operation.recording ||
        !completed.output.operation.event || !completed.output.operation.execution ||
        completed.output.resource.kind!=PrivateCameraImageLineage::Kind::Image ||
        completed.output.resource.width!=r.context.width || completed.output.resource.height!=r.context.height ||
        completed.output.resource.format!=r.context.format || !valid_resources(completed.resources,r.eye) ||
        !stereo::rigid_view_matrix(completed.matrices.view) || !stereo::rigid_view_matrix(completed.matrices.inverse_view) ||
        !stereo::finite_matrix(completed.matrices.projection) || !stereo::finite_matrix(completed.matrices.view_projection) ||
        !stereo::finite_matrix(completed.matrices.unjittered_view_projection)) return false;
    const auto& m=completed.matrices;
    const auto near=[](const glm::mat4& a,const glm::mat4& b) {
        for(int c{};c<4;++c)for(int r{};r<4;++r)
            if(!std::isfinite(a[c][r]) || !std::isfinite(b[c][r]) || std::abs(a[c][r]-b[c][r])>.0003f) return false;
        return true;
    };
    const auto view=glm::make_mat4(m.view.data()),p=glm::make_mat4(m.projection.data());
    if(!near(view*glm::make_mat4(m.inverse_view.data()),glm::mat4{1}) ||
        !near(p*view,glm::make_mat4(m.view_projection.data())) ||
        std::abs(glm::determinant(p))<1e-12f ||
        !near(glm::make_mat4(m.unjittered_projection.data())*view,glm::make_mat4(m.unjittered_view_projection.data()))) return false;
    // Never overwrite either eye's previous image/model block, even on a cut.
    // Resetting the selection is not proof that in-flight GPU readers retired.
    for(const auto& old:m_completed) if(old && aliases(old->resources,completed.resources)) return false;
    auto next=std::make_shared<Completed>(std::move(completed));
    if(m_completed[1-r.eye] && m_completed[1-r.eye]->context!=r.context) {
        m_completed[1-r.eye].reset();m_earlier[1-r.eye].reset();
    }
    const auto& old=m_completed[r.eye];
    m_earlier[r.eye].reset();
    if(old && old->context==r.context && old->eye_sequence!=UINT64_MAX && old->eye_sequence+1==r.eye_sequence)
        m_earlier[r.eye]=EarlierMatrices{old->matrices,old->eye_sequence,old->output.camera.frame,old->output.camera.pose};
    m_completed[r.eye]=std::move(next);
    m_session=r.context.session; m_space=r.context.space; m_pose=r.pose; m_engine_frame=r.engine_frame;
    m_latest_context=r.context;
    return true;
}
void PrivateCameraHistory::invalidate() {
    m_completed={}; m_earlier={}; m_latest_context={};m_session=m_space=m_pose=m_engine_frame=0;
    // Do not wrap an epoch and accidentally accept a previously issued request.
    m_epoch=m_epoch && m_epoch!=UINT64_MAX ? m_epoch+1 : 0;
}
} // namespace detroitvr
