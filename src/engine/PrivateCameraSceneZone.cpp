#include "PrivateCameraSceneZone.hpp"
#include "common/QuanticShaderContract.hpp"

#include <algorithm>

namespace detroitvr {
namespace {
using Zone=PrivateCameraSceneZone;
using Resources=PrivateCameraResources;
using Dependencies=PrivateCameraImageDependencies;

bool context_valid(const Zone::Context& f) {
    const auto& c=f.camera;
    return f.queue && f.projection_revision && c.transaction && c.eye<2 && c.source &&
        c.source_generation && c.pose && c.frame && c.eye_state.valid();
}
bool same_binding(const Resources::BoundSet& a,const Resources::BoundSet& b) {
    return a.command==b.command && a.set==b.set && a.layout==b.layout && a.pipeline_layout==b.pipeline_layout &&
        a.pool==b.pool && a.index==b.index && a.offsets==b.offsets && a.generation==b.generation &&
        a.layout_generation==b.layout_generation && a.pipeline_layout_generation==b.pipeline_layout_generation &&
        a.pool_generation==b.pool_generation && a.allocation_generation==b.allocation_generation &&
        a.binding_generation==b.binding_generation;
}
bool before(const Dependencies::Operation& a,const Dependencies::Operation& b) {
    return a.queue && a.queue==b.queue && a.submit &&
        (a.submit<b.submit || (a.submit==b.submit && a.execution && a.execution<b.execution));
}
}

std::unique_ptr<PrivateCameraSceneZone> PrivateCameraSceneZone::prepare(std::shared_ptr<PrivateCameraGpuBatch> batch,
    const Context& frame,const WriterInventory& writers,const Resources::ImageSlice& native_zone,
    const Resources::RecordedCameraCommand& native_call,const Resources::BoundSet& native_set,
    const VkGraphicsPipelineCreateInfo& native_pipeline,VkShaderModule native_fragment,
    std::span<const uint32_t> replacement,std::span<const PrivateCameraBufferBinding> buffers) try {
    if(!batch || !context_valid(frame) || writers.frame!=frame || writers.possible_zone_ids.empty() ||
        writers.possible_zone_ids.size()>65536 ||
        std::any_of(writers.possible_zone_ids.begin(),writers.possible_zone_ids.end(),[](uint32_t id){return id>=255;}) ||
        !matches_quantic_zone_reflection_reset(replacement) ||
        native_call.kind!=Resources::ShaderCommand::Draw || !native_call.draw ||
        native_call.draw->vertices!=4 || native_call.draw->instances!=1 ||
        native_call.draw->first_vertex || native_call.draw->first_instance ||
        !native_call.render_scope || native_call.render_scope->render_pass!=native_pipeline.renderPass ||
        !native_set.command.command || !native_set.command.recording ||
        native_set.command.bind_point!=VK_PIPELINE_BIND_POINT_GRAPHICS ||
        native_set.command.pipeline!=native_call.pipeline ||
        native_set.command.pipeline_generation!=native_call.pipeline_generation ||
        native_set.command.order!=native_call.order || native_set.index ||
        !native_set.set || !native_set.layout || !native_set.pipeline_layout ||
        native_set.pipeline_layout!=native_pipeline.layout || !native_set.generation ||
        !native_set.layout_generation || !native_set.pipeline_layout_generation ||
        !native_set.pool_generation || !native_set.binding_generation || !native_set.allocation_generation ||
        (native_set.pool_flags&VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT)) return {};
    auto p=std::unique_ptr<PrivateCameraSceneZone>(new PrivateCameraSceneZone);
    p->m_frame=frame;p->m_original=native_set;p->m_batch=std::move(batch);
    p->m_buffers.assign(buffers.begin(),buffers.end());
    PrivateCameraSharedImage image;
    if(p->m_batch->scene_zone_image({native_zone.extent.width,native_zone.extent.height},image)!=VK_SUCCESS)
        return {};
    const auto binding=Dependencies::scene_zone_sample(native_call,native_zone,image);
    if(!binding || !p->m_batch->tag_scene_zone_unknown(image)) return {};
    const auto& accesses=*native_call.images;
    if(std::count_if(accesses.begin(),accesses.end(),[&](const auto& i){
        return !i.set && i.binding==9 && !i.element && i.descriptor_set==native_set.set &&
            i.binding_generation==native_set.binding_generation && i.descriptor_generation==native_set.generation;
    })!=1) return {};
    p->m_zone=*binding;
    VkPipeline pipeline{};
    if(p->m_batch->graphics_fragment_pipeline(native_pipeline,native_fragment,replacement,pipeline)!=VK_SUCCESS ||
        p->m_batch->clone_buffers(native_set.set,native_set.layout,native_set.bindings,native_set.initialized,
            native_set.offsets,buffers,native_set.pool_flags,p->m_clone)!=VK_SUCCESS ||
        !p->m_batch->redirect_images_impl(p->m_clone,{&p->m_zone,1},PrivateCameraGpuBatch::ImageRoute::LegacyZone)) return {};
    p->m_pipeline=p->m_batch->share_pipeline(pipeline);
    return p;
} catch(...) { return {}; }

bool PrivateCameraSceneZone::can_reuse(const PrivateCameraSceneZone& previous) const {
    const auto& a=previous.m_frame.camera;const auto& b=m_frame.camera;
    const auto& p=a.eye_state;const auto& q=b.eye_state;
    const auto from=previous.image().allocation(),to=image().allocation();
    return previous.m_store_version && previous.m_drawn && from && to && from->scene_zone_unknown &&
        to->scene_zone_unknown && !image().same_allocation(previous.image()) &&
        from->extent.width==to->extent.width && from->extent.height==to->extent.height &&
        a.eye==b.eye && a.source==b.source && a.source_generation==b.source_generation &&
        a.frame<b.frame && a.pose<b.pose && a.transaction!=b.transaction && previous.m_frame.queue==m_frame.queue &&
        previous.m_frame.projection_revision==m_frame.projection_revision && p.session==q.session &&
        p.space==q.space && p.cut==q.cut && p.history_epoch==q.history_epoch &&
        p.eye_sequence!=UINT64_MAX && p.eye_sequence+1==q.eye_sequence;
}

PrivateCameraSceneZone::Seed PrivateCameraSceneZone::seed(VkCommandBuffer command,const Context& current,
    const PrivateCameraSceneZone* previous,const Commands& api) {
    if(current!=m_frame || m_seed!=Seed::Rejected || !m_pipeline.current() || !m_clone.updates.current()) return Seed::Rejected;
    if(previous && can_reuse(*previous) && m_batch->copy_scene_zone_impl(command,current.queue,*previous->m_batch,
            previous->image(),image(),api.barrier,api.copy,true)) {
        m_seed=Seed::Reused;
    } else if(m_batch->clear_scene_zone_unknown(command,current.queue,image(),api.barrier,api.clear)) {
        m_seed=Seed::Cold;
    }
    return m_seed;
}

bool PrivateCameraSceneZone::reflect(const Context& current,const Resources::BoundSet& actual,const Commands& api) {
    const auto pipeline=m_pipeline.allocation();
    const auto allocation=image().allocation();
    if(current!=m_frame || m_seed==Seed::Rejected || m_drawn || !same_binding(m_original,actual) ||
        !api.bind_pipeline || !api.bind_set || !api.draw || !pipeline || !allocation || !allocation->scene_zone_unknown ||
        pipeline->bind_point!=VK_PIPELINE_BIND_POINT_GRAPHICS || pipeline->device!=allocation->device ||
        pipeline->layout!=actual.pipeline_layout ||
        !m_clone.updates.matches(actual.set,actual.layout,m_buffers,{&m_zone,1})) return false;
    const auto cb=actual.command.command;
    constexpr auto point=VK_PIPELINE_BIND_POINT_GRAPHICS;
    api.bind_pipeline(cb,point,pipeline->pipeline);
    api.bind_set(cb,point,pipeline->layout,0,1,&m_clone.set,
        uint32_t(m_clone.dynamic_offsets.size()),m_clone.dynamic_offsets.data());
    api.draw(cb,4,1,0,0);
    api.bind_set(cb,point,pipeline->layout,0,1,&actual.set,uint32_t(actual.offsets.size()),actual.offsets.data());
    api.bind_pipeline(cb,point,actual.command.pipeline);
    m_drawn=true;
    return true;
}

bool PrivateCameraSceneZone::confirm_reflection(const Context& current,const Dependencies::Report& report) {
    const auto a=image().allocation();
    if(current!=m_frame || !m_drawn || m_read.execution || !a || !report.valid || !report.submission) return false;
    const Dependencies::Read* match{};
    for(const auto& read:report.reads) {
        if(read.descriptor_set!=m_clone.set || read.set || read.binding!=9 || read.element) continue;
        const auto& op=read.operation;
        const auto& read_image=read.accessed_image;
        if(match || !read.descriptor_read || !read.token || op.queue!=reinterpret_cast<uintptr_t>(m_frame.queue) ||
            op.submit!=report.submission || op.command!=reinterpret_cast<uintptr_t>(m_original.command.command) ||
            op.recording!=m_original.command.recording || op.event!=m_original.command.order || !op.execution ||
            read_image.image!=a->image || read_image.view!=a->view || read_image.allocation!=a->memory ||
            !read_image.image_generation || !read_image.view_generation || !read_image.allocation_generation ||
            read.source.stages!=VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT ||
            read.source.accesses!=VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT ||
            read.source.image.image!=a->image || read.source.image.allocation!=a->memory ||
            read.source.image.image_generation!=read_image.image_generation ||
            read.source.image.allocation_generation!=read_image.allocation_generation ||
            !before(read.source.operation,op) || !before(read.dependency,op) ||
            (read.source.operation!=read.dependency && !before(read.source.operation,read.dependency)) ||
            read.stages!=VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT || read.accesses!=VK_ACCESS_SHADER_READ_BIT) return false;
        match=&read;
    }
    if(!match) return false;
    m_read=match->operation;
    m_read_image_generation=match->accessed_image.image_generation;
    m_read_allocation_generation=match->accessed_image.allocation_generation;
    return true;
}

bool PrivateCameraSceneZone::publish(const Context& current,const Dependencies::Report& report) {
    const auto allocation=image().allocation();
    if(current!=m_frame || !m_read.execution || m_store_version || !allocation || !report.valid || !report.submission ||
        m_batch->poll_submitted()!=VK_SUCCESS) return false;
    const Dependencies::Write* candidate{};
    for(const auto& w:report.writes) {
        if(w.image.image!=allocation->image) continue;
        if(!w.version || w.image.allocation!=allocation->memory || w.image.image_generation!=m_read_image_generation ||
            w.image.allocation_generation!=m_read_allocation_generation || !w.operation.recording || !w.operation.execution ||
            w.operation.queue!=reinterpret_cast<uintptr_t>(m_frame.queue) || w.operation.submit!=report.submission ||
            w.layout!=VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL ||
            w.accesses!=VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT || w.stages!=VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT)
            return false;
        if(!candidate || w.operation.execution>candidate->operation.execution) candidate=&w;
    }
    if(!candidate || !before(m_read,candidate->operation) || std::any_of(report.unknown.begin(),report.unknown.end(),[&](const auto& v){
        return v.image.image==allocation->image;
    })) return false;
    using Site=Dependencies::Report::SceneZoneAccess::Site;
    if(std::count_if(report.scene_zone.begin(),report.scene_zone.end(),[&](const auto& zone){
        return zone.site==Site::AfterReflectionLoad && zone.stored && zone.stored->version==candidate->version &&
            zone.stored->operation==candidate->operation && zone.stored->image.image==allocation->image &&
            zone.stored->image.allocation==allocation->memory;
    })!=1) return false;
    m_store_version=candidate->version;
    return true;
}

} // namespace detroitvr
