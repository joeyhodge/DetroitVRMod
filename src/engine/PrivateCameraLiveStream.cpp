#include "common/QuanticGraphicsLayout.hpp"
#include "PrivateCameraLiveStream.hpp"
#include "PrivateClusterDescriptor.hpp"
#include "PrivateNativeCameraObserver.hpp"
#include "PrivateCameraReservedMembers.hpp"
#include "shaders/generated/PrivateSsrResetSpirv.hpp"

#include <algorithm>
#include <iterator>
#include <utility>

namespace detroitvr {
namespace {
using R = PrivateCameraResources;
using Role = QuanticCameraBufferRole;
bool same_fov(const XrFovf& a, const XrFovf& b) {
    return a.angleLeft==b.angleLeft && a.angleRight==b.angleRight &&
        a.angleUp==b.angleUp && a.angleDown==b.angleDown;
}
bool same_source(const R::CameraSource& source, const NativeCameraPreparation& preparation) {
    if (source.source.native_pass) {
        const auto& pass=*source.source.native_pass;
        return pass.owner && pass.owner->packet &&
            NativeCameraOwnership::same_camera_frame(pass.owner->packet->identity,preparation.source);
    }
    if (source.source.native_viewport && source.source.native_viewport->owner &&
        source.source.native_viewport->owner->source) {
        const auto& table=*source.source.native_viewport->owner->source;
        return table.frontend==preparation.source.frontend && table.allocation==preparation.source.allocation &&
            table.frame_scope==preparation.source.frame_scope && table.backend==preparation.source.backend &&
            std::any_of(table.members.begin(),table.members.end(),[&](const auto& member) {
                return member.packet && !member.packet->stock_append_only &&
                    NativeCameraOwnership::same_camera_frame(member.packet->identity,preparation.source);
            });
    }
    return false;
}
}

#ifdef DETROITVR_TESTING
bool PrivateCameraLiveStream::admit_fixture(Admission admission) {
    return admit_impl(std::move(admission),nullptr,{});
}
#endif

bool PrivateCameraLiveStream::admit_native(Admission admission,const NativeLateEyeFrustum::AppliedEye& native,
    CameraRenderLease lease) {
    return admit_impl(std::move(admission),&native,std::move(lease));
}

bool PrivateCameraLiveStream::admit_impl(Admission admission,const NativeLateEyeFrustum::AppliedEye* native,
    std::optional<CameraRenderLease> lease) try {
    std::scoped_lock lock(m_mutex);
    // A rejected reservation must be handed back before accepting a successor.
    if ((m_status.state!=State::Idle && m_status.state!=State::Linked && m_status.state!=State::Rejected) || m_rejected)
        return false;
    const auto& p=admission.preparation; const auto& c=admission.camera;
    if (!p || !p->sequence || !p->thread || !p->pose || !p->pose->schedule || !p->state.early_culling_input ||
        !p->state.display_camera || !p->state.display_camera->matches(p->source.frontend,p->source.camera,p->source.cpu_frame) ||
        !valid_camera_render_pose(c.pose) || !same_camera_render_pose(c.pose,*p->pose) ||
        (c.cadence!=CameraRenderCadence::AlternateSimulation && c.cadence!=CameraRenderCadence::SameSimulation) || !c.pair || c.eye>1 ||
        c.engine_frame!=p->source.cpu_frame || c.camera_owner!=p->source.camera ||
        c.camera_generation!=p->source.camera_lifetime || !c.camera_generation ||
        c.recording_transaction || c.queue || c.submit_sequence || c.swapchain || c.swapchain_generation ||
        c.acquire_sequence || c.image || c.image_index || c.width || c.height || c.format ||
        c.image_generation || c.output_version || c.output_execution ||
        !admission.eye_state.valid() || admission.eye_state.session!=c.pose.session_epoch ||
        admission.eye_state.space!=c.pose.space_epoch || !admission.current || admission.current()!=admission.eye_state) return false;
    if(native) {
        const auto& s=p->source;
        const CameraFrameKey key{s.frontend,s.allocation,s.frame_scope,s.backend,s.cpu_frame};
        if(native->preparation()!=p || native->key().preparation!=admission.eye_state.applied_culling ||
            native->key().eye!=c.eye || !lease || !lease->matches(key,c.pose,c.cadence,c.eye) ||
            p->state.applied_placement_eye!=c.eye || p->state.applied_render_projections!=native->render_projections() ||
            !admission.native_output || !admission.native_output->valid() || !c.camera_cut || c.camera_cut!=admission.eye_state.cut ||
            admission.temporal==TemporalMode::Unavailable) return false;
    }
    if(const auto& ao=admission.hbao;ao && (!native || ao->native.preparation()!=p || ao->native.key()!=native->key() ||
        ao->native.key().eye!=c.eye ||
        ao->native.key().preparation!=admission.eye_state.applied_culling || !ao->compute || !ao->code ||
        !admission.native_output || ao->compute==admission.native_output->queue ||
        (ao->branch!=stereo::QuanticProjectionBranch::Jittered && ao->branch!=stereo::QuanticProjectionBranch::Unjittered)))
        return false;
    m_source.reset();m_publications.clear();m_members.clear();m_api={};
    m_eye_viewport={};m_eye_generated.reset();m_generated.reset();
    m_temporal.reset();m_temporal_keeper.reset();m_temporal_color.reset();m_motion_snapshot.reset();
    m_image_graph.reset();m_hbao_recorded=m_hbao_submitted=m_packed_output_required=m_ssr_recorded=false;
    m_hbao_depth.reset();
    m_ssr_ray.reset();m_ssr_ray_submitted.reset();
    m_admission=std::move(admission);m_native_lease=std::move(lease);
    m_status={State::AwaitingProducer,Failure::None,0,0};
    return true;
} catch (...) { return false; }

bool PrivateCameraLiveStream::pending() const {
    std::scoped_lock lock(m_mutex);
    return m_status.state==State::AwaitingProducer || m_status.state==State::Recording;
}

std::optional<PrivateCameraImageLineage::Camera> PrivateCameraLiveStream::packed_eye(VkQueue queue) const {
    std::scoped_lock lock(m_mutex);
    if(m_status.state!=State::Recording || !m_native_lease || !m_admission.native_output || !m_status.transaction ||
        queue!=m_admission.native_output->queue || !current()) return {};
    const auto& r=m_admission.camera;
    return PrivateCameraImageLineage::Camera{m_status.transaction,r.camera_owner,r.pose.sequence,r.engine_frame,
        r.eye,r.camera_generation,m_admission.eye_state};
}

std::optional<PrivateCameraImageLineage::Camera> PrivateCameraLiveStream::cluster_compute_eye(VkQueue queue) const {
    std::scoped_lock lock(m_mutex);
    if(m_status.state!=State::Recording || !m_native_lease || !m_admission.hbao || !m_status.transaction ||
        queue!=m_admission.hbao->compute || !current()) return {};
    const auto& r=m_admission.camera;
    return PrivateCameraImageLineage::Camera{m_status.transaction,r.camera_owner,r.pose.sequence,r.engine_frame,
        r.eye,r.camera_generation,m_admission.eye_state};
}

bool PrivateCameraLiveStream::bind_packed_world(R& resources,const R::Submission& submit,PrivateCameraPackedZone& zone,
    const PrivateCameraPackedZone::Eye& eye,uint32_t batch,uint32_t slot,
    std::vector<std::vector<PrivateCameraPackedZone::WriterDraw>>& draws,R::HostReader read) noexcept try {
    const auto resource_lock=resources.lock();
    std::scoped_lock lock(m_mutex);
    const auto& r=m_admission.camera;
    const PrivateCameraImageLineage::Camera camera{m_status.transaction,r.camera_owner,r.pose.sequence,
        r.engine_frame,r.eye,r.camera_generation,m_admission.eye_state};
    if(m_status.state!=State::Recording || !m_native_lease || !m_admission.native_output ||
        m_admission.native_output->queue!=submit.queue || eye.queue!=submit.queue || eye.camera!=camera ||
        !current()) return false;
    using Result=PrivateCameraPackedZone::ResolvedWorldBinding;
    return zone.bind_pending_world(eye,resources,submit,batch,slot,draws,
        [&](const R::PendingWorldSecondary& child,size_t draw,const R::ShaderBufferAccess& access)->std::optional<Result> {
            const R::BufferSlice original{access.buffer,access.allocation,access.buffer_generation,access.allocation_generation,
                access.offset,access.range,access.allocation_offset};
            if(resources.current_buffer_slice(access.buffer,access.offset,access.range)!=original) return {};
            const auto& call=child.draws()[draw];
            if(call.packed_world_transaction!=camera.transaction) return {};
            if(access.camera_role==Role::GeneratedMatrices) {
                if(!m_eye_generated || m_eye_generated->slice!=original || access.set!=1 || access.binding!=24 ||
                    access.element || !(access.stages&VK_SHADER_STAGE_VERTEX_BIT)) return {};
                const auto& replacement=m_eye_generated->replacement;
                const auto proof=resources.pending_packed_generated_read(child,draw,camera.transaction,replacement,read);
                if(!proof || !m_generated.accepts_read(camera,submit.queue,submit.sequence,child.first()+draw,
                    *proof,m_source.viewport_records())) return {};
                return Result{replacement,std::make_shared<const R::GeneratedDrawRead>(std::move(*proof))};
            }
            if(access.camera_role!=Role::PassCamera || access.set!=2 || access.binding!=53 || access.element ||
                access.range!=4096 || !(access.stages&VK_SHADER_STAGE_VERTEX_BIT)) return {};
            const R::CameraSource* native{};
            for(const auto& s:call.cameras) if(s && s->contract.role==Role::PassCamera && s->contract.set==access.set &&
                s->contract.binding==access.binding && s->source.element==access.element && s->source.set==access.descriptor_set &&
                s->source.generation.descriptor==access.descriptor_generation && resources.source_slice(s->source)==original &&
                same_source(*s,*m_admission.preparation)) {
                if(native) return {};
                native=s.get();
            }
            if(!native) return {};
            const auto published=std::find_if(m_publications.begin(),m_publications.end(),[&](const auto& p){
                return p.role==Role::PassCamera && p.slice==original && p.contents==native->source.generation.contents &&
                    p.producer==native->source.producer && p.replacement.uploaded_bytes().size()==original.size;
            });
            return published==m_publications.end() ? std::nullopt : std::optional(Result{published->replacement});
        }) && current();
} catch(...) {return false;}

bool PrivateCameraLiveStream::defer_packed_world(R& resources,VkCommandBuffer command) noexcept try {
    const auto resource_lock=resources.lock();
    std::scoped_lock lock(m_mutex);
    if(m_status.state!=State::Recording || !m_status.transaction || !m_native_lease || !current() ||
        !resources.defer_packed_world_secondary(command,m_status.transaction)) return false;
    m_packed_output_required=true;
    return true;
} catch(...) {return false;}

bool PrivateCameraLiveStream::bind_packed_reflection(R& resources,PrivateCameraPackedZone& zone,
    const PrivateCameraPackedZone::Eye& eye,const R::PendingReflectionPrimary& permit,R::HostReader read,
    std::vector<PrivateCameraPackedZone::EyeBuffer>& reflection,
    std::vector<PrivateCameraPackedZone::EyeBuffer>& auxiliary) noexcept try {
    const auto resource_lock=resources.lock();
    std::scoped_lock lock(m_mutex);
    const auto& r=m_admission.camera;
    const PrivateCameraImageLineage::Camera camera{m_status.transaction,r.camera_owner,r.pose.sequence,
        r.engine_frame,r.eye,r.camera_generation,m_admission.eye_state};
    const auto* plan=m_source.culling_plan();
    if(m_status.state!=State::Recording || !m_native_lease || !m_packed_output_required || !m_admission.native_output ||
        m_admission.native_output->queue!=permit.queue() || eye.queue!=permit.queue() || eye.camera!=camera ||
        !plan || !plan->matches_applied_render(*m_admission.preparation,camera.eye) || !current()) return false;
    const auto* family=plan->family();
    return family && zone.bind_pending_reflection_optics(eye,resources,permit,*family,read,reflection,auxiliary) && current();
} catch(...) {return false;}

bool PrivateCameraLiveStream::owns_reservation(const NativeCameraPreparations::Snapshot& preparation) const {
    std::scoped_lock lock(m_mutex);
    return preparation && preparation==m_admission.preparation &&
        (!m_native_lease || m_native_lease->current()) &&
        m_status.state!=State::Idle && m_status.state!=State::Rejected;
}
PrivateCameraLiveStream::Status PrivateCameraLiveStream::status() const {std::scoped_lock lock(m_mutex);return m_status;}
bool PrivateCameraLiveStream::current() const {
    return (!m_native_lease || m_native_lease->current()) && m_admission.preparation &&
        m_admission.current && m_admission.current()==m_admission.eye_state &&
        (!m_source.open() || (m_source.visibility_current() && m_source.original_workers_drained()));
}
void PrivateCameraLiveStream::fail(PrivateCameraRecordingOwner& owner, PrivateCameraConsumers& consumers, Failure failure) {
    if (m_status.transaction) {consumers.reset(owner);owner.abandon(m_status.transaction);}
    if (m_admission.preparation && m_status.state!=State::Linked) m_rejected=m_admission.camera;
    m_source.reset();m_publications.clear();m_members.clear();m_admission.current={};
    m_eye_viewport={};m_eye_generated.reset();m_generated.reset();
    m_admission.certify_motion_history={};m_admission.hbao.reset();m_hbao_depth.reset();m_native_lease.reset();
    m_temporal.reset();m_temporal_keeper.reset();m_temporal_color.reset();m_motion_snapshot.reset();
    m_image_graph.reset();
    m_status.state=State::Rejected;m_status.failure=failure;
}
std::optional<PrivateCameraConsumers::Route> PrivateCameraLiveStream::upload(PrivateCameraGpuBatch& batch,
    R& resources, const R::CameraSource& source, std::span<const std::byte> bytes) {
    const auto& s=source.source;
    const auto slice=resources.source_slice(s);
    if (!slice || bytes.size()!=s.range || slice->buffer_generation!=s.generation.buffer ||
        slice->allocation_generation!=s.generation.allocation) return {};
    PrivateCameraDescriptor buffer;
    if (batch.clone(s.set,s.layout,s.bindings,s.initialized,s.binding,s.element,s.dynamic_offsets,
        bytes,s.pool_flags,buffer)!=VK_SUCCESS) return {};
    return PrivateCameraConsumers::Route{*slice,batch.share(buffer.buffer),source.contract.role,s.generation.contents,s.producer};
}

bool PrivateCameraLiveStream::start(R& resources, PrivateCameraRecordingOwner& owner,
    PrivateCameraConsumers& consumers, const R::CameraSource& viewport, VkCommandBuffer command, VkPipelineBindPoint point) {
    if (point!=VK_PIPELINE_BIND_POINT_COMPUTE || consumers.active()) return false;
    const auto accesses=resources.buffer_accesses(command,point);
    const auto cp=resources.command_point(command,point);
    if (!accesses || !cp) return false;
    const R::ShaderBufferAccess* generated{};
    for (const auto& access:*accesses) if (access.camera_role==Role::GeneratedMatrices && !access.read_only) {
        if (generated) return false;
        generated=&access;
    }
    if (!generated || generated->element || !generated->range || generated->range%256) return false;
    R::BufferSlice slice{generated->buffer,generated->allocation,generated->buffer_generation,
        generated->allocation_generation,generated->offset,generated->range,generated->allocation_offset};
    if (!resources.generated_replay(command,slice)) return false;
    stereo::PreparedQuanticFrame frame;std::array<XrFovf,2> fovs{};
    auto parameters=m_admission.parameters;
    parameters.reset_history=m_admission.temporal==TemporalMode::CurrentOnlyReset;
    if (m_source.begin(viewport,m_admission.preparation,parameters,frame,fovs)!=
        PrivateNativeCameraFrame::Result::Prepared || !m_source.original_workers_drained()) return false;
    const auto eye=m_admission.camera.eye;
    if (!same_fov(fovs[eye],m_admission.camera.rendered_fov)) return false;
    PrivateCameraGpuBatch storage(m_api);
    const auto input=upload(storage,resources,viewport,frame.eyes[eye].viewport);
    VkBuffer output{};
    if (!input || storage.storage(slice.size,output)!=VK_SUCCESS) return false;
    const PrivateCameraConsumers::Route routes[]{*input,
        {slice,storage.share(output),Role::GeneratedMatrices,0,0,cp->pipeline,cp->pipeline_generation}};
    const auto transaction=owner.begin_stream(m_admission.camera,m_admission.eye_state);
    if (!transaction) return false;
    m_status.transaction=transaction;
    // Consumers retains the allocations before local upload storage is freed.
    if (!consumers.activate(owner,m_api,transaction,routes)) return false;
    m_eye_viewport=input->replacement;
    m_eye_generated=Publication{slice,Role::GeneratedMatrices,0,0,routes[1].replacement};
    m_publications.push_back({input->original,input->role,input->contents,input->producer,input->replacement});
    m_status.state=State::Recording;m_status.publications=m_publications.size();
    return true;
}

bool PrivateCameraLiveStream::pass(R& resources, PrivateCameraRecordingOwner& owner,
    PrivateCameraConsumers& consumers, const R::CameraSource& source) {
    const auto& s=source.source;
    const auto slice=resources.source_slice(s);
    if (!slice) return false;
    for (const auto& old:m_publications) if (old.slice==*slice && old.contents==s.generation.contents)
        return old.role==source.contract.role && old.producer==s.producer;
    if (source.contract.role!=Role::PassCamera || m_publications.size()>=256) return false;
    stereo::PreparedQuanticFrame frame;std::array<XrFovf,2> fovs{};
    if (m_source.pass(source,frame,fovs)!=PrivateNativeCameraFrame::Result::Prepared || !m_source.original_workers_drained()) return false;
    const auto eye=m_admission.camera.eye;
    if (!same_fov(fovs[eye],m_admission.camera.rendered_fov) || frame.eyes[eye].passes.size()!=1) return false;
    PrivateCameraGpuBatch storage(m_api);
    const auto route=upload(storage,resources,source,frame.eyes[eye].passes.front());
    if (!route || !consumers.extend(owner,m_status.transaction,std::span(&*route,1))) return false;
    m_publications.push_back({route->original,route->role,route->contents,route->producer,route->replacement});
    m_status.publications=m_publications.size();return true;
}

bool PrivateCameraLiveStream::before(R& resources, PrivateCameraRecordingOwner& owner,
    PrivateCameraConsumers& consumers, PrivateCameraGpuDispatch api, VkCommandBuffer command, VkPipelineBindPoint point) try {
    auto resource_lock=resources.lock();std::scoped_lock lock(m_mutex);
    if (m_status.state!=State::AwaitingProducer && m_status.state!=State::Recording) return false;
    if (!resources.healthy()) {fail(owner,consumers,Failure::WrongSource);return false;}
    if (!current()) {fail(owner,consumers,Failure::LostAdmission);return false;}
    if (!api.valid() || (m_api.device && m_api.device!=api.device)) {fail(owner,consumers,Failure::WrongDevice);return false;}
    m_api=api;
    const auto sources=resources.camera_sources(command,point);
    const R::CameraSource* viewport{};
    for (const auto& source:sources) if (same_source(source,*m_admission.preparation) && source.contract.role==Role::ViewportInput) {
        if (viewport) {fail(owner,consumers,Failure::WrongSource);return false;}
        viewport=&source;
    }
    if (m_status.state==State::AwaitingProducer) {
        if (!viewport) {
            if (std::any_of(sources.begin(),sources.end(),[&](const auto& s){return same_source(s,*m_admission.preparation);}))
                fail(owner,consumers,Failure::SourceOrder);
            return false;
        }
        if (!start(resources,owner,consumers,*viewport,command,point)) {fail(owner,consumers,Failure::MissingProducer);return false;}
    }
    if (!consumers.active() || !owner.stream_camera(m_status.transaction)) {fail(owner,consumers,Failure::ConsumerRejected);return false;}
    for (const auto& source:sources) if (same_source(source,*m_admission.preparation) && !pass(resources,owner,consumers,source)) {
        fail(owner,consumers,Failure::WrongSource);return false;
    }
    return true;
} catch (...) {reject(owner,consumers,Failure::Allocation);return false;}

void PrivateCameraLiveStream::after(R& resources, PrivateCameraRecordingOwner& owner,
    PrivateCameraConsumers& consumers, VkCommandBuffer) try {
    auto resource_lock=resources.lock();std::scoped_lock lock(m_mutex);
    if (m_status.state==State::Recording && (!current() || !consumers.active() || !owner.stream_camera(m_status.transaction)))
        fail(owner,consumers,Failure::ConsumerRejected);
} catch (...) {reject(owner,consumers,Failure::ConsumerRejected);}

bool PrivateCameraLiveStream::dispatch_temporal(R& resources,PrivateCameraRecordingOwner& owner,
    PrivateCameraConsumers& consumers,VkCommandBuffer command,std::array<uint32_t,3> groups,
    const PrivateCameraTemporalCommands& api) {
    bool emitted{};
    try {
    auto resource_lock=resources.lock();std::scoped_lock lock(m_mutex);
    if(m_status.state!=State::Recording) return false;
    const auto call=resources.temporal_command(command,groups);
    if(!call) return false;
    const auto source=resources.resolve(command,VK_PIPELINE_BIND_POINT_COMPUTE,0,52,0);
    // Exact native producer association is required: a TAA shader, dimensions,
    // or the globally active camera cannot select a temporal pass by itself.
    if(!source || !source->native_temporal || !source->native_temporal->owner ||
        !source->native_temporal->owner->packet ||
        source->native_temporal->owner->packet->preparation!=m_admission.preparation) return false;
    const auto& native=*source->native_temporal;
    const auto& packet=*native.owner->packet;
    const auto early=m_admission.preparation->state.early_culling_input;
    const auto route=private_camera_temporal_route(*call);
    const auto binding=resources.bound_set(command,VK_PIPELINE_BIND_POINT_COMPUTE,0);
    if(!current() || m_temporal || !early || !route || !binding || !resources.source_slice(*source) ||
        m_admission.temporal!=TemporalMode::CurrentOnlyReset || source->range!=496 ||
        source->bytes.size()!=native.constants.size() ||
        !std::equal(source->bytes.begin(),source->bytes.end(),native.constants.begin()) ||
        native.map_return!=early->environment.module+stock_layout::rva(0x33f0de) || native.unmap_return!=early->environment.module+stock_layout::rva(0x33f8ba) ||
        source->producer!=native.owner->copy || native.upload.buffer!=reinterpret_cast<uintptr_t>(source->buffer) ||
        native.upload.offset!=source->offset || native.upload.written_size!=source->range ||
        !packet.visibility || !packet.visibility->matches(packet.identity,m_admission.preparation,packet.bytes)) {
        fail(owner,consumers,Failure::WrongSource);return false;
    }
    auto pass=std::make_unique<PrivateCameraTemporalPass>();
    if(prepare_private_temporal_reset(m_api,*route,*binding,*source,*pass)!=VK_SUCCESS) {
        fail(owner,consumers,Failure::Allocation);return false;
    }
    auto keeper=std::make_shared<PrivateCameraGpuBatch>(m_api);
    if(!keeper->retain_images(pass->next) || !owner.register_external_batch(keeper)) {
        fail(owner,consumers,Failure::Allocation);return false;
    }
    // Consumer members grow from zero; their bounded lifetime members descend
    // from UINT32_MAX. Reserve a disjoint middle value for this one TAA pass.
    if(!record_private_temporal_pass(*pass,resources,owner,m_status.transaction,PrivateCameraReservedMembers::temporal,command,api,&emitted)) {
        fail(owner,consumers,Failure::ConsumerRejected);return emitted;
    }
    if(!resources.healthy() || !owner.stream_camera(m_status.transaction)) {
        fail(owner,consumers,Failure::ConsumerRejected);return true;
    }
    m_temporal=std::move(pass);m_temporal_keeper=std::move(keeper);return true;
    } catch(...) {reject(owner,consumers,Failure::Allocation);return emitted;}
}

bool PrivateCameraLiveStream::dispatch_ssr_ray(R& resources,PrivateCameraRecordingOwner& owner,
    PrivateCameraConsumers& consumers,VkCommandBuffer command,std::array<uint32_t,3> groups,
    R::HostReader read,const PrivateCameraTemporalCommands& api) {
    bool emitted{};
    try {
        const auto guard=resources.lock();
        std::scoped_lock lock(m_mutex);
        if(m_status.state!=State::Recording || !m_admission.current_only_ssr || !m_native_lease ||
            m_admission.temporal!=TemporalMode::CurrentOnlyReset ||
            !resources.temporal_command(command,groups,QuanticTemporalShader::NativeSsrRays)) return false;
        const auto* plan=m_source.culling_plan();
        const auto source=resources.ssr_ray_source(command,groups,read);
        PrivateSsrRayConstants bytes{};
        if(m_ssr_ray || !current() || !plan || !m_admission.native_output || !source ||
            m_admission.native_output->width!=1920 || m_admission.native_output->height!=1080 ||
            !plan->prepare_ssr_ray_reset(*m_admission.preparation,m_admission.camera.eye,source->native,bytes)) {
            fail(owner,consumers,Failure::WrongSource);return false;
        }
        R::CommandPoint recorded;
        emitted=record_private_ssr_ray(resources,owner,m_status.transaction,command,groups,*source,bytes,
            m_api,api,&recorded);
        if(!recorded.order) fail(owner,consumers,Failure::ConsumerRejected);
        else m_ssr_ray=recorded;
        return emitted;
    } catch(...) {reject(owner,consumers,Failure::ConsumerRejected);return emitted;}
}

bool PrivateCameraLiveStream::dispatch_ssr(R& resources,PrivateCameraRecordingOwner& owner,
    PrivateCameraConsumers& consumers,VkCommandBuffer command,std::array<uint32_t,3> groups,
    const PrivateCameraTemporalCommands& api) {
    bool emitted{},journaled{},unsafe_binding{};
    try {
        const auto guard=resources.lock();
        std::scoped_lock lock(m_mutex);
        constexpr auto compute=VK_PIPELINE_BIND_POINT_COMPUTE;
        if(m_status.state!=State::Recording || !m_admission.current_only_ssr || !m_native_lease ||
            m_admission.temporal!=TemporalMode::CurrentOnlyReset ||
            !resources.temporal_command(command,groups,QuanticTemporalShader::NativeSsrResolve)) return false;
        const auto original=resources.bound_set(command,compute,0);
        if(!current() || !m_admission.native_output || m_admission.native_output->width!=1920 ||
            m_admission.native_output->height!=1080 || !m_ssr_ray || m_ssr_recorded ||
            !original || !api.bind_pipeline || !api.dispatch) {
            fail(owner,consumers,Failure::WrongSource);
            return false;
        }
        auto batch=std::make_unique<PrivateCameraGpuBatch>(m_api);
        VkPipeline pipeline{};
        if(batch->compute_pipeline(original->pipeline_layout,shaders::kPrivateSsrResetSpirv,pipeline)!=VK_SUCCESS) {
            fail(owner,consumers,Failure::Allocation);return false;
        }
        const auto shared=batch->share_pipeline(pipeline);
        constexpr auto member=PrivateCameraReservedMembers::ssr_filter;
        if(!shared || !owner.append(m_status.transaction,member,PrivateCameraRecordingOwner::MemberRoute::LifetimeOnly,
            std::move(batch)) || !owner.bound(command,m_status.transaction,member)) {
            fail(owner,consumers,Failure::Allocation);return false;
        }
        const auto recorded=resources.ssr_dispatched(command,groups,*original,shared,m_status.transaction);
        if(!recorded) {
            fail(owner,consumers,Failure::WrongSource);return false;
        }
        journaled=true;
        // The compatible native descriptor set isn't changed. Only the owned
        // shader changes, and the next native command sees its prior pipeline.
        try {
            api.bind_pipeline(command,compute,pipeline);
            emitted=true;
            api.dispatch(command,groups[0],groups[1],groups[2]);
            api.bind_pipeline(command,compute,recorded->pipeline);
        } catch(...) {
            try {api.bind_pipeline(command,compute,recorded->pipeline);}
            catch(...) {unsafe_binding=true;}
            throw;
        }
        if(!owner.auxiliary_referenced(command,m_status.transaction,member,recorded->recording,recorded->order)) {
            resources.unsupported();
            fail(owner,consumers,Failure::ConsumerRejected);
        } else m_ssr_recorded=true;
        return true;
    } catch(...) {
        if(journaled) resources.unsupported();
        reject(owner,consumers,Failure::ConsumerRejected);
        return emitted || unsafe_binding;
    }
}

bool PrivateCameraLiveStream::dispatch_cluster(R& resources,PrivateCameraRecordingOwner& owner,
    PrivateCameraConsumers& consumers,VkCommandBuffer command,std::array<uint32_t,3> groups,
    R::HostReader read,const PrivateHbaoCommands& api) {
    if((groups[0]!=270 && groups[0]!=1080) || groups[1]!=1 || groups[2]!=1 || !api.bind || !api.dispatch) return false;
    bool emitted{};
    try {
        const auto guard=resources.lock();
        std::scoped_lock lock(m_mutex);
        if(m_status.state!=State::Recording || !m_native_lease || !m_admission.hbao ||
            !m_admission.current_only_ssr || !m_admission.preparation || !current()) return false;
        const auto* plan=m_source.culling_plan();
        const auto& r=m_admission.camera;
        if(!plan || !plan->matches_applied_render(*m_admission.preparation,r.eye) || !plan->family()) return false;
        const PrivateCameraImageLineage::Camera camera{m_status.transaction,r.camera_owner,r.pose.sequence,
            r.engine_frame,r.eye,r.camera_generation,m_admission.eye_state};
        auto w=resources.cluster_for_dispatch(command,groups,camera,read);
        if(!w) return false;
        const auto reject=[&]{fail(owner,consumers,Failure::ConsumerRejected);return false;};
        const auto bound=resources.bound_set(command,VK_PIPELINE_BIND_POINT_COMPUTE,0);
        if(!bound || bound->command!=w->point || bound->set!=w->original) return reject();
        auto batch=std::make_unique<PrivateCameraGpuBatch>(m_api);
        PrivateCameraDescriptor descriptor;
        if(!stage_private_cluster_descriptor(*batch,*bound,*w,*plan->family(),descriptor) ||
            !resources.descriptor_current(*bound) || !current()) return reject();
        const auto member=PrivateCameraReservedMembers::cluster_first+w->pass-1u;
        if(!owner.append_compute(m_status.transaction,member,m_admission.hbao->compute,std::move(batch)) ||
            !owner.bound(command,m_status.transaction,member)) return reject();
        w->descriptor=descriptor.updates;
        const auto bind=[&](VkDescriptorSet set,const auto& offsets) {
            api.bind(command,VK_PIPELINE_BIND_POINT_COMPUTE,bound->pipeline_layout,0,1,&set,
                uint32_t(offsets.size()),offsets.data());
        };
        bind(descriptor.set,descriptor.dynamic_offsets);
        emitted=true;
        api.dispatch(command,groups[0],groups[1],groups[2]);
        bind(bound->set,bound->offsets);
        resources.shader_command(command,R::ShaderCommand::Dispatch,true,true,{},groups);
        if(!resources.cluster_dispatched(std::move(*w))) {
            resources.unsupported();fail(owner,consumers,Failure::ConsumerRejected);
        }
    } catch(...) {
        if(emitted) resources.unsupported();
        reject(owner,consumers,Failure::ConsumerRejected);
    }
    return emitted;
}

bool PrivateCameraLiveStream::dispatch_hbao(R& resources,PrivateCameraRecordingOwner& owner,
    PrivateCameraConsumers& consumers,VkCommandBuffer command,std::array<uint32_t,3> groups,
    R::HostReader read,const PrivateHbaoCommands& api,const PrivateCameraImageDependencies& dependencies) {
    bool emitted{};
    try {
        const auto resource_lock=resources.lock();
        std::scoped_lock lock(m_mutex);
        if(m_status.state!=State::Recording || !m_admission.hbao || m_hbao_recorded || !current()) return false;
        const auto& ao=*m_admission.hbao;
        const auto source=resources.hbao_uniform_for_dispatch(command,groups,read);
        if(!source || !m_admission.native_output) return false;
        const auto raw=resources.image_slice(source->depth_view);
        const auto pyramid=resources.image_slice(source->pyramid_view);
        if(!raw || !pyramid || raw->view_generation!=source->depth_view_generation ||
            pyramid->view_generation!=source->pyramid_view_generation) return false;
        const auto inputs=dependencies.hbao_depth_inputs(m_admission.native_output->queue,*raw,*pyramid);
        const auto drawn=owner.submitted_eye_depth_prefix(m_status.transaction);
        const auto& r=m_admission.camera;
        const PrivateCameraImageLineage::Camera camera{m_status.transaction,r.camera_owner,r.pose.sequence,
            r.engine_frame,r.eye,r.camera_generation,m_admission.eye_state};
        const auto& projection=ao.native.render_projections()[ao.branch==stereo::QuanticProjectionBranch::Jittered ? 0 : 1];
        float inverse_far{};
        std::memcpy(&inverse_far,source->bytes.data()+28,sizeof(inverse_far));
        if(!inputs || !drawn || drawn->camera!=camera || m_image_graph.hbao_depth_ancestry(camera,
            drawn->producers,*inputs,projection,-inverse_far)!=PrivateCameraImageGraph::Rejection::None) return false;
        PrivateHbaoResources prepared;
        if(prepare_private_hbao_resources(resources,m_api,command,groups,read,*ao.code,ao.authored,projection,prepared)!=VK_SUCCESS ||
            prepared.live_uniform!=source) {
            fail(owner,consumers,Failure::Allocation);
            return false;
        }
        const auto result=record_private_hbao(prepared,resources,owner,m_status.transaction,ao.compute,api);
        emitted=result!=PrivateHbaoRecord::NotRecorded;
        if(result!=PrivateHbaoRecord::Recorded) fail(owner,consumers,Failure::ConsumerRejected);
        else {m_hbao_depth=*inputs;m_hbao_recorded=true;}
        return emitted;
    } catch(...) {reject(owner,consumers,Failure::ConsumerRejected);return emitted;}
}

void PrivateCameraLiveStream::prepare_motion_snapshot(R& resources, PrivateCameraRecordingOwner& owner,
    PrivateCameraConsumers& consumers, VkCommandBuffer command, const VkRenderPassBeginInfo& begin,
    PFN_vkCmdPipelineBarrier barrier, PFN_vkCmdCopyImage copy) try {
    std::scoped_lock lock(m_mutex);
    if(m_status.state!=State::Recording ||
        (m_admission.temporal!=TemporalMode::CurrentOnlyReset && !m_admission.certify_motion_history) || m_motion_snapshot ||
        !m_api.images_valid() || !barrier || !copy) return;
    const auto boundary=resources.motion_boundary(command,begin);
    if(!boundary || !current() || !consumers.active() || !owner.stream_camera(m_status.transaction)) return;
    const auto& source=boundary->scope->attachments.front().image;
    constexpr auto member=PrivateCameraReservedMembers::motion;
    const auto transaction=m_status.transaction;
    auto batch=std::make_unique<PrivateCameraGpuBatch>(m_api);
    PrivateCameraSharedImage image;
    if(batch->history_image({source.extent.width,source.extent.height},source.format,source.format,image)!=VK_SUCCESS ||
        !resources.observe_private(image) ||
        !owner.append(transaction,member,PrivateCameraRecordingOwner::MemberRoute::LifetimeOnly,std::move(batch)) ||
        !owner.bound(command,transaction,member) || !owner.require_transfer_wait(command)) {
        fail(owner,consumers,Failure::Allocation);return;
    }

    // Snapshot before LOAD, without changing the game's image layout. The
    // matching draw later borrows this copy through its own immutable set.
    const auto emit=[&](VkPipelineStageFlags src,VkPipelineStageFlags dst,std::span<const VkImageMemoryBarrier> images) {
        barrier(command,src,dst,0,0,nullptr,0,nullptr,static_cast<uint32_t>(images.size()),images.data());
        resources.pipeline_barrier(command,src,dst,0,{},{},images);
    };
    VkImageMemoryBarrier original{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    original.srcQueueFamilyIndex=original.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
    original.image=source.image;original.subresourceRange=source.subresource;
    original.oldLayout=original.newLayout=VK_IMAGE_LAYOUT_GENERAL;
    original.srcAccessMask=VK_ACCESS_MEMORY_WRITE_BIT;
    original.dstAccessMask=VK_ACCESS_TRANSFER_READ_BIT;
    auto snapshot=original;
    snapshot.image=image.image();snapshot.oldLayout=VK_IMAGE_LAYOUT_UNDEFINED;
    snapshot.newLayout=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    snapshot.srcAccessMask=0;snapshot.dstAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;
    const VkImageMemoryBarrier before[]{original,snapshot};
    emit(VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,before);
    VkImageCopy region{};
    region.srcSubresource=region.dstSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,1};
    region.extent=source.extent;
    copy(command,source.image,original.oldLayout,image.image(),snapshot.newLayout,1,&region);
    resources.copy_image(command,source.image,original.oldLayout,image.image(),snapshot.newLayout,{&region,1});
    original.srcAccessMask=VK_ACCESS_TRANSFER_READ_BIT;
    original.dstAccessMask=VK_ACCESS_COLOR_ATTACHMENT_READ_BIT|VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    snapshot.oldLayout=snapshot.newLayout;snapshot.newLayout=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    snapshot.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;snapshot.dstAccessMask=VK_ACCESS_SHADER_READ_BIT;
    const VkImageMemoryBarrier after[]{original,snapshot};
    emit(VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT|VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,after);
    if(!resources.healthy()) {fail(owner,consumers,Failure::ConsumerRejected);return;}
    m_motion_snapshot=MotionSnapshot{command,*boundary,image};
} catch(...) {reject(owner,consumers,Failure::Allocation);}

std::optional<R::MotionBinding> PrivateCameraLiveStream::motion_binding(R& resources,VkCommandBuffer command,
    const R::RecordedCameraCommand::DrawArguments& draw) try {
    std::scoped_lock lock(m_mutex);
    if(m_status.state!=State::Recording || !m_motion_snapshot || m_motion_snapshot->command!=command ||
        !m_motion_snapshot->image || !resources.motion_program_bound(command)) return {};
    const auto sample=resources.motion_sample(command,m_motion_snapshot->boundary,draw);
    if(!sample || !current()) return {};
    const PrivateCameraImageBinding velocity{0,0,m_motion_snapshot->image,sample->sampler,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    if(m_admission.temporal==TemporalMode::CurrentOnlyReset) {
        const auto reset=PrivateMotionReset::prepare(sample->image.extent.width,sample->image.extent.height);
        if(!reset) return {};
        return R::MotionBinding{velocity,{},0,0,reset};
    }
    const auto b53=resources.resolve(command,VK_PIPELINE_BIND_POINT_GRAPHICS,0,53,0);
    if(!b53 || b53->range!=144 || b53->bytes.size()!=144) return {};
    const auto history=resources.source_slice(*b53);
    if(!history || !m_admission.certify_motion_history || !m_admission.certify_motion_history(*b53)) return {};
    return R::MotionBinding{velocity,*history,b53->generation.contents,b53->producer};
} catch(...) {return {};}

bool PrivateCameraLiveStream::direct_world_read(const R::RecordedCameraCommand& call) const {
    const auto slot=[](const auto& b){return b.set==2 && b.binding==53 && !b.element;};
    const auto b=std::find_if(call.buffers.begin(),call.buffers.end(),slot);
    if(b==call.buffers.end() || std::find_if(std::next(b),call.buffers.end(),slot)!=call.buffers.end() ||
        b->camera_role!=Role::PassCamera || !b->read_only || b->update_after_bind || b->range!=4096 ||
        !(b->stages&VK_SHADER_STAGE_VERTEX_BIT)) return false;
    const auto slice=R::BufferSlice{b->buffer,b->allocation,b->buffer_generation,b->allocation_generation,
        b->offset,b->range,b->allocation_offset};
    if(call.packed_replay && call.packed_world_transaction==m_status.transaction && !b->offset) {
        return std::count_if(m_publications.begin(),m_publications.end(),[&](const auto& p) {
            const auto owned=p.replacement.allocation();
            return p.role==Role::PassCamera && owned && owned->buffer==b->buffer && owned->memory==b->allocation &&
                p.replacement.uploaded_bytes().size()==b->range;
        })==1;
    }
    const R::Source* source{};
    for(const auto& item:call.cameras) if(item && item->contract.role==Role::PassCamera &&
        item->contract.set==2 && item->contract.binding==53 &&
        item->source.set==b->descriptor_set && item->source.buffer==slice.buffer &&
        item->source.generation.buffer==slice.buffer_generation &&
        item->source.generation.allocation==slice.allocation_generation &&
        item->source.offset==slice.offset && item->source.range==slice.size &&
        same_source(*item,*m_admission.preparation)) {
        if(source) return false;
        source=&item->source;
    }
    if(!source) return false;
    const auto publication=std::find_if(m_publications.begin(),m_publications.end(),[&](const auto& p) {
        return p.role==Role::PassCamera && p.slice==slice && p.contents==source->generation.contents &&
            p.producer==source->producer && p.replacement;
    });
    if(publication==m_publications.end()) return false;
    const auto change=std::find_if(call.redirections.begin(),call.redirections.end(),[&](const auto& d) {
        return d.transaction==m_status.transaction && d.set==2 && d.updates.current();
    });
    return change!=call.redirections.end() && std::count_if(change->replacements.begin(),change->replacements.end(),[&](const auto& r) {
        return r.binding==53 && !r.element && r.range==slice.size && r.buffer==publication->replacement.buffer() &&
            r.shared.same_allocation(publication->replacement);
    })==1;
}

void PrivateCameraLiveStream::observe_submission(PrivateCameraRecordingOwner& owner, PrivateCameraConsumers& consumers,
    const R::Submission& submission, const PrivateCameraImageDependencies::Report& report) try {
    std::scoped_lock lock(m_mutex);
    if(m_status.state!=State::Recording && m_status.state!=State::AwaitingImage) return;
    for(const auto& e:submission.execution_order) {
        if(e.kind!=R::Submission::Execution::Kind::Shader || !e.recording || e.index>=e.recording->calls.size()) continue;
        const auto& call=e.recording->calls[e.index];
        if(call.hbao_replacement && (!m_admission.hbao || submission.queue!=m_admission.hbao->compute ||
            call.hbao_replacement->transaction!=m_status.transaction)) {
            fail(owner,consumers,Failure::MissingImage);return;
        }
        if(call.packed_world_transaction && (call.packed_world_transaction!=m_status.transaction || !call.packed_replay ||
            !submission.replacement || !submission.replacement->lifetime_tracked ||
            e.batch!=submission.replacement->batch || e.primary_index!=submission.replacement->slot ||
            e.primary!=submission.replacement->actual)) {
            fail(owner,consumers,Failure::MissingImage);return;
        }
        if(call.ssr_ray && call.ssr_ray->transaction==m_status.transaction) {
            using Op=PrivateCameraImageLineage::Operation;
            const Op op{reinterpret_cast<uintptr_t>(submission.queue),submission.sequence,
                reinterpret_cast<uintptr_t>(e.command),e.recording->generation,e.event,e.ordinal};
            if(!m_ssr_ray || m_ssr_ray_submitted || !m_admission.native_output || !report.valid ||
                !submission.recordings_current || submission.result!=VK_SUCCESS ||
                submission.queue!=m_admission.native_output->queue || e.command!=m_ssr_ray->command ||
                e.event!=m_ssr_ray->order || e.recording->generation!=m_ssr_ray->recording) {
                fail(owner,consumers,Failure::WrongSource);return;
            }
            const auto matches=[&](const auto& ray) {
                return ray.dispatch==op && ray.transaction==m_status.transaction;
            };
            const auto ray=std::find_if(report.ssr_rays.begin(),report.ssr_rays.end(),matches);
            if(ray==report.ssr_rays.end() || std::find_if(std::next(ray),report.ssr_rays.end(),matches)!=report.ssr_rays.end()) {
                fail(owner,consumers,Failure::MissingImage);return;
            }
            m_ssr_ray_submitted=*ray;
        }
        if(!call.original_motion_sample || call.redirections.size()!=1 ||
            call.redirections.front().transaction!=m_status.transaction) continue;
        const auto count=std::count_if(report.motion_snapshots.begin(),report.motion_snapshots.end(),[&](const auto& w) {
            return w.transaction==m_status.transaction && w.draw.submit==submission.sequence &&
                w.draw.queue==reinterpret_cast<uintptr_t>(submission.queue) &&
                w.draw.command==reinterpret_cast<uintptr_t>(e.command) && w.draw.recording==e.recording->generation &&
                w.draw.execution==e.ordinal && w.draw.event==e.event;
        });
        if(count!=1) {fail(owner,consumers,Failure::MissingImage);return;}
    }
    const auto& r=m_admission.camera;
    const PrivateCameraImageLineage::Camera camera{m_status.transaction,r.camera_owner,r.pose.sequence,
        r.engine_frame,r.eye,r.camera_generation,m_admission.eye_state};
    if(const auto& replacement=submission.replacement) {
        if(replacement->camera!=camera || !replacement->lifetime_tracked || !submission.recordings_current) {
            fail(owner,consumers,Failure::MissingImage);return;
        }
        m_packed_output_required=true;
    }
    if(m_native_lease && (!current() || !m_generated.observe(camera,m_eye_viewport,submission))) {
        fail(owner,consumers,Failure::MissingGeometry);return;
    }
    if(const auto& ao=m_admission.hbao;ao && submission.queue==ao->compute) {
        if(!report.valid || !submission.recordings_current || submission.result!=VK_SUCCESS) {
            fail(owner,consumers,Failure::MissingImage);
            return;
        }
        const auto replacement=std::any_of(submission.execution_order.begin(),submission.execution_order.end(),[](const auto& e) {
            return e.kind==R::Submission::Execution::Kind::Shader && e.recording &&
                e.index<e.recording->calls.size() && bool(e.recording->calls[e.index].hbao_replacement);
        });
        // The dependency resolver has already accounted for these writes and
        // invalidated affected AO/depth versions. They do not join this graph.
        if(!replacement) return;
        const auto drawn=owner.submitted_eye_depth_prefix(m_status.transaction);
        if(!m_hbao_recorded || !m_hbao_depth || m_hbao_submitted || !current() || !drawn || drawn->camera!=camera ||
            m_image_graph.observe_hbao(camera,drawn->producers,submission,report,ao->native,ao->branch,
                ao->authored,&*m_hbao_depth)!=PrivateCameraImageGraph::Rejection::None)
            fail(owner,consumers,Failure::MissingImage);
        else m_hbao_submitted=true;
        return;
    }
    std::vector<PrivateCameraImageGraph::WorldStore> world;
    if(m_native_lease && report.valid && submission.queue==m_admission.native_output->queue) {
        using L=PrivateCameraImageLineage;
        using G=PrivateCameraImageGraph::WorldStore::GeometryInput;
        const auto drawn=owner.submitted_eye_depth_prefix(m_status.transaction);
        if(drawn && drawn->camera==camera) {
            const auto verify=[&](const L::Operation& op,const R::RecordedCameraCommand& call,std::optional<G>& edge) {
                const bool reads_generated=std::any_of(call.buffers.begin(),call.buffers.end(),[](const auto& buffer) {
                    return buffer.read_only && buffer.camera_role==Role::GeneratedMatrices;
                });
                if(!reads_generated) return call.direct_pass_matrix_reader && direct_world_read(call);
                if(std::any_of(call.buffers.begin(),call.buffers.end(),[](const auto& b) {
                    return b.set==2 && b.binding==53 && b.camera_role==Role::PassCamera;
                }) && !direct_world_read(call)) return false;
                const auto proof=m_generated.reader(camera,submission,op,m_source.viewport_records());
                if(!proof) return false;
                const auto writer=[&](const auto& p){return p.member.route==L::Route::Generated && p.operation==proof->producer;};
                const auto producer=std::find_if(drawn->producers.begin(),drawn->producers.end(),writer);
                if(producer==drawn->producers.end() || std::find_if(std::next(producer),drawn->producers.end(),writer)!=drawn->producers.end())
                    return false;
                edge=G{proof->buffer,*producer,proof->dependency,op,proof->dependency.execution};
                return true;
            };
            world=PrivateCameraImageGraph::original_depth_worlds(camera,submission,report,drawn->producers,verify);
            auto color=PrivateCameraImageGraph::original_color_worlds(camera,submission,report,drawn->producers,verify);
            world.insert(world.end(),std::make_move_iterator(color.begin()),std::make_move_iterator(color.end()));
        }
    }
    if(!m_image_graph.observe(m_status.transaction,submission,report,world)) {
        fail(owner,consumers,Failure::MissingImage);return;
    }
    if(!m_temporal) return;
    PrivateCameraImageDependencies::Write color;
    const auto result=private_temporal_submission(*m_temporal,submission,report,&color);
    if(result==PrivateTemporalSubmission::NotSeen) return;
    if(result==PrivateTemporalSubmission::Invalid || m_temporal_color) {
        fail(owner,consumers,Failure::WrongSource);
        return;
    }
    m_temporal_color=color;
} catch (...) {reject(owner,consumers,Failure::MissingImage);}

std::optional<PrivateCameraLiveStream::TemporalImages> PrivateCameraLiveStream::completed_temporal_images(
    PrivateCameraRecordingOwner& owner) const {
    std::scoped_lock lock(m_mutex);
    if(m_status.state!=State::Linked || !m_temporal_color || !m_temporal || !m_temporal->dispatched || !m_temporal_keeper ||
        !std::all_of(m_temporal->next.begin(),m_temporal->next.end(),[](const auto& image) {return image.allocation().has_value();}))
        return {};
    const auto completed=owner.completed_frame(m_status.transaction);
    const auto& camera=completed.receipt;
    const auto& expected=m_admission.camera;
    if(completed.status!=PrivateCameraRecordingOwner::CompletionStatus::Complete ||
        camera.recording_transaction!=m_status.transaction || camera.eye!=expected.eye || camera.pair!=expected.pair ||
        camera.engine_frame!=expected.engine_frame || camera.camera_owner!=expected.camera_owner ||
        camera.camera_generation!=expected.camera_generation || !same_camera_render_pose(camera.pose,expected.pose) ||
        camera.queue!=m_temporal_color->operation.queue || camera.submit_sequence<m_temporal_color->operation.submit ||
        (camera.submit_sequence==m_temporal_color->operation.submit && camera.output_execution<=m_temporal_color->operation.execution) ||
        !camera.output_version || !camera.image_generation || !camera.output_execution) return {};
    return TemporalImages{camera,m_admission.eye_state,m_temporal->next,m_temporal_keeper,
        m_admission.temporal==TemporalMode::CurrentOnlyReset};
}

bool PrivateCameraLiveStream::close(PrivateCameraRecordingOwner& owner, PrivateCameraConsumers& consumers) try {
    std::scoped_lock lock(m_mutex);
    if (m_status.state!=State::Recording) return false;
    if (!current()) {fail(owner,consumers,Failure::LostAdmission);return false;}
    if(m_admission.temporal==TemporalMode::CurrentOnlyReset && !m_temporal) {
        fail(owner,consumers,Failure::MissingFamily);return false;
    }
    if((m_admission.current_only_ssr && (!m_ssr_recorded || !m_ssr_ray_submitted)) ||
        (m_admission.hbao && !m_hbao_submitted)) {
        fail(owner,consumers,Failure::MissingFamily);return false;
    }
    auto members=consumers.finish(owner,m_status.transaction);
    if (!members || members->empty()) {fail(owner,consumers,Failure::MissingFamily);return false;}
    m_members=std::move(*members);m_status.state=State::AwaitingImage;return true;
} catch (...) {reject(owner,consumers,Failure::MissingFamily);return false;}

bool PrivateCameraLiveStream::link(R& resources, PrivateCameraRecordingOwner& owner,
    const PrivateCameraImageGraph::Result& proof, const PrivateCameraDisplayRoute* display) try {
    auto resource_lock=resources.lock();std::scoped_lock lock(m_mutex);
    if(!proof.link || (m_packed_output_required && !proof.packed_color) ||
        (m_admission.current_only_ssr && !proof.current_only_ssr)) return false;
    const auto& image=*proof.link;
    if (m_status.state!=State::AwaitingImage || !current() || image.members!=m_members ||
        image.camera.eye_state!=m_admission.eye_state || !display || !private_camera_display_owns_samples(*display,image)) return false;
    if(m_admission.native_output && !m_admission.native_output->matches(image)) return false;
    if(m_packed_output_required && m_admission.current_only_ssr && !image.projection_path.complete()) return false;
    if(m_admission.hbao && (!m_hbao_submitted || image.occlusion.empty())) return false;
    if(m_admission.temporal==TemporalMode::CurrentOnlyReset &&
        (!m_temporal_color || !private_camera_display_carries_color(*display,*m_temporal_color))) return false;
    std::vector<uint32_t> ids;ids.reserve(m_members.size());for (const auto& member:m_members) ids.push_back(member.id);
    if (!owner.finish_submitted_stream(m_status.transaction,resources,image,ids)) return false;
    m_status.state=State::Linked;m_admission.current={};m_source.reset();m_publications.clear();
    m_eye_viewport={};m_eye_generated.reset();m_generated.reset();
    m_image_graph.reset();
    return true;
} catch (...) {return false;}

PrivateCameraLiveStream::PresentResolution PrivateCameraLiveStream::resolve_present(R& resources,
    PrivateCameraRecordingOwner& owner, PrivateCameraConsumers& consumers, const PrivateCameraDisplayRoute* display,
    const R::Submission* submission,std::span<const VkSemaphore> waits) {
    using E=PrivateCameraImageGraph::Rejection;
    const auto guard=resources.lock();
    const auto phase=status().state;
    if(phase==State::AwaitingProducer) {
        reject(owner,consumers,Failure::MissingProducer);
        return {E::Incomplete};
    }
    if(phase!=State::Recording && phase!=State::AwaitingImage) return {};
    auto copy=display && submission ? private_camera_copy_source(*display,*submission,waits) : std::nullopt;
    if(!copy) {
        reject(owner,consumers,Failure::MissingImage);
        return {E::MissingEndpoint};
    }
    if(phase==State::Recording && !close(owner,consumers)) return {E::Incomplete};
    const auto issue=[&] {
        std::scoped_lock lock(m_mutex);
        const auto eye=owner.submitted_eye(m_status.transaction);
        if(!eye || !current()) return PrivateCameraImageGraph::Result{{},E::WrongEye};
        const auto* plan=m_source.culling_plan();
        const auto* family=plan && plan->matches_applied_render(*m_admission.preparation,eye->camera.eye) ?
            plan->family() : nullptr;
        return m_image_graph.issue(eye->camera,m_members,eye->producers,*display,*submission,waits,
            m_native_lease.has_value(),m_temporal_color ? &*m_temporal_color : nullptr,m_admission.current_only_ssr,
            m_ssr_ray_submitted ? &*m_ssr_ray_submitted : nullptr,
            family ? &family->eyes[eye->camera.eye].inverse_view : nullptr,
            family ? &family->eyes[eye->camera.eye].projection : nullptr);
    };
    const auto output=issue();
    if(output.link && link(resources,owner,output,display)) {
        copy->expected_transaction=output.link->camera.transaction;
        copy->expected_output_version=output.link->version;
        copy->expected_pose=output.link->camera.pose;
        copy->expected_eye=output.link->camera.eye;
        copy->expected_cut=output.link->camera.eye_state.cut;
        std::scoped_lock lock(m_mutex);
        if(m_status.state==State::Linked && m_status.transaction==copy->expected_transaction &&
            m_native_lease && m_admission.hbao && m_hbao_submitted)
            return {E::None,std::move(copy),m_admission.preparation,m_admission.hbao->compute};
        return {E::None,std::move(copy)};
    }
    reject(owner,consumers,output.link ? Failure::StaleImage : Failure::MissingImage);
    return {output.link ? E::Incomplete : output.rejection};
}

std::vector<PrivateCameraImageLineage::Member> PrivateCameraLiveStream::members() const {std::scoped_lock lock(m_mutex);return m_members;}
std::optional<CameraRenderReceipt> PrivateCameraLiveStream::camera() const {
    std::scoped_lock lock(m_mutex);
    if (!m_admission.preparation || m_status.state==State::Idle || m_status.state==State::Rejected) return {};
    auto camera=m_admission.camera;camera.recording_transaction=m_status.transaction;return camera;
}
std::optional<CameraRenderReceipt> PrivateCameraLiveStream::reject(PrivateCameraRecordingOwner& owner,
    PrivateCameraConsumers& consumers, Failure failure) {
    std::scoped_lock lock(m_mutex);
    if (m_status.state==State::Idle || m_status.state==State::Linked || m_status.state==State::Rejected) return {};
    fail(owner,consumers,failure);return m_rejected;
}
std::optional<CameraRenderReceipt> PrivateCameraLiveStream::take_rejected() {
    std::scoped_lock lock(m_mutex);return std::exchange(m_rejected,std::nullopt);
}
void PrivateCameraLiveStream::reset(PrivateCameraRecordingOwner& owner, PrivateCameraConsumers& consumers) {
    std::scoped_lock lock(m_mutex);
    if (m_status.state!=State::Idle && m_status.state!=State::Linked && m_status.state!=State::Rejected)
        fail(owner,consumers,Failure::LostAdmission);
    m_source.reset();m_admission={};m_native_lease.reset();m_publications.clear();m_members.clear();m_api={};m_status={};
    m_eye_viewport={};m_eye_generated.reset();m_generated.reset();
    m_temporal.reset();m_temporal_keeper.reset();m_temporal_color.reset();m_motion_snapshot.reset();
    m_ssr_ray.reset();m_ssr_ray_submitted.reset();
    m_hbao_depth.reset();
    m_image_graph.reset();
}

} // namespace detroitvr
