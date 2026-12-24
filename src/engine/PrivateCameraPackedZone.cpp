#include "PrivateCameraPackedZone.hpp"
#include "PrivateQueryInheritance.hpp"
#include "common/PrivateClusterEyeInputs.hpp"
#include "PrivateCameraImageDependencies.hpp"
#include "PrivateSceneZoneScope.hpp"
#include "common/PrivateReflectionClusterOptics.hpp"
#include "common/PrivateReflectionProbeOwnership.hpp"
#include "common/QuanticShaderContract.hpp"

#include <algorithm>

namespace detroitvr {
namespace {
using Packed=PrivateCameraPackedZone;
namespace Zone=PrivateSceneZoneScope;
using R=PrivateCameraResources;
using Pass=Packed::Pass;
using Image=R::ImageSlice;

bool same_storage(const Image& a,const Image& b) {
    return a.image==b.image && a.image_generation==b.image_generation && a.allocation==b.allocation &&
        a.allocation_generation==b.allocation_generation && a.memory_offset==b.memory_offset &&
        a.memory_size==b.memory_size && a.extent.width==b.extent.width && a.extent.height==b.extent.height;
}
bool color_alias(const Image& a,const Image& b) {
    return a.image==b.image || (a.allocation && a.allocation==b.allocation &&
        a.allocation_generation==b.allocation_generation &&
        (a.memory_offset>=b.memory_offset ? a.memory_offset-b.memory_offset<b.memory_size :
            b.memory_offset-a.memory_offset<a.memory_size));
}
bool copyable_sss_source(const R::ShaderImageAccess& sample,const R::Attachment& output) {
    const auto& src=sample.image;
    const auto& dst=output.image;
    const auto& s=src.subresource;
    const auto& d=dst.subresource;
    const auto identity=[](VkComponentMapping c) {
        return (c.r==VK_COMPONENT_SWIZZLE_IDENTITY || c.r==VK_COMPONENT_SWIZZLE_R) &&
            (c.g==VK_COMPONENT_SWIZZLE_IDENTITY || c.g==VK_COMPONENT_SWIZZLE_G) &&
            (c.b==VK_COMPONENT_SWIZZLE_IDENTITY || c.b==VK_COMPONENT_SWIZZLE_B) &&
            (c.a==VK_COMPONENT_SWIZZLE_IDENTITY || c.a==VK_COMPONENT_SWIZZLE_A);
    };
    return sample.set==0 && sample.binding==5 && sample.element==0 && !sample.update_after_bind &&
        sample.read_only && sample.stages==VK_SHADER_STAGE_FRAGMENT_BIT &&
        sample.type==VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER && sample.sampler && sample.sampler_generation &&
        sample.sampler_lod_zero && sample.layout==VK_IMAGE_LAYOUT_GENERAL &&
        output.layout==sample.layout && output.description.initialLayout==sample.layout &&
        output.description.finalLayout==sample.layout && output.description.loadOp==VK_ATTACHMENT_LOAD_OP_LOAD &&
        output.description.storeOp==VK_ATTACHMENT_STORE_OP_STORE && !output.description.flags &&
        same_storage(src,dst) && src.allocation && src.allocation_generation && src.memory_size &&
        src.view && dst.view && src.view_generation && dst.view_generation &&
        !src.swapchain && !dst.swapchain && src.dimension==VK_IMAGE_TYPE_2D && dst.dimension==VK_IMAGE_TYPE_2D &&
        src.extent.width==1920 && src.extent.height==1080 && src.extent.depth==1 && dst.extent.depth==1 &&
        src.samples==VK_SAMPLE_COUNT_1_BIT && dst.samples==src.samples &&
        src.format==VK_FORMAT_R16G16B16A16_SFLOAT && src.storage_format==src.format && dst.format==src.format &&
        (dst.usage&VK_IMAGE_USAGE_TRANSFER_SRC_BIT) && identity(src.components) && identity(dst.components) &&
        s.aspectMask==VK_IMAGE_ASPECT_COLOR_BIT && !s.baseMipLevel && s.levelCount &&
        !s.baseArrayLayer && s.layerCount==1 && s.aspectMask==d.aspectMask && !d.baseMipLevel && d.levelCount==1 &&
        !d.baseArrayLayer && d.layerCount==1;
}
bool same_attachment(const VkAttachmentDescription& a,const VkAttachmentDescription& b) {
    return a.flags==b.flags && a.format==b.format && a.samples==b.samples && a.loadOp==b.loadOp &&
        a.storeOp==b.storeOp && a.stencilLoadOp==b.stencilLoadOp && a.stencilStoreOp==b.stencilStoreOp &&
        a.initialLayout==b.initialLayout && a.finalLayout==b.finalLayout;
}
size_t role(uint32_t slot) {return slot==4 ? 0 : slot==5 ? 1 : slot==1 ? 2 : 3;}
bool supported(const Pass& d,uint32_t slot) {
    const auto site=role(slot);
    if(site>=3 || !d.handle || !d.generation || d.dependencies.size()>256) return false;
    constexpr VkFormat world[]{VK_FORMAT_R16G16B16A16_SFLOAT,VK_FORMAT_R32_UINT,VK_FORMAT_B8G8R8A8_SRGB,
        VK_FORMAT_R8_UNORM,VK_FORMAT_R8_UNORM,VK_FORMAT_D32_SFLOAT_S8_UINT};
    constexpr VkFormat middle[]{VK_FORMAT_R16G16B16A16_SFLOAT,VK_FORMAT_R32_UINT,VK_FORMAT_B8G8R8A8_SRGB,
        VK_FORMAT_R16G16B16A16_SFLOAT,VK_FORMAT_R8_UNORM,VK_FORMAT_R8_UNORM,VK_FORMAT_D32_SFLOAT_S8_UINT};
    constexpr VkFormat late[]{VK_FORMAT_R16G16_SFLOAT,VK_FORMAT_R8_UNORM,VK_FORMAT_D32_SFLOAT_S8_UINT};
    const std::span<const VkFormat> formats=site==0 ? std::span<const VkFormat>(world) :
        site==1 ? std::span<const VkFormat>(middle) : std::span<const VkFormat>(late);
    if(d.attachments.size()!=formats.size() || d.colors.size()+1!=formats.size() ||
        d.depth.attachment!=d.colors.size()) return false;
    for(size_t i{};i<formats.size();++i) {
        if(d.attachments[i].format!=formats[i] || d.attachments[i].flags ||
            d.attachments[i].samples!=VK_SAMPLE_COUNT_1_BIT ||
            (i<d.colors.size() && d.colors[i].attachment!=i)) return false;
    }
    return d.colors[slot].layout==VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
}
VkRenderPassCreateInfo pass_info(Pass& d,VkSubpassDescription& sub,uint32_t slot) {
    d.attachments[slot].format=PrivateCameraGpuBatch::scene_zone_mask_format;
    sub.pipelineBindPoint=VK_PIPELINE_BIND_POINT_GRAPHICS;
    sub.colorAttachmentCount=uint32_t(d.colors.size());sub.pColorAttachments=d.colors.data();
    sub.pDepthStencilAttachment=&d.depth;
    VkRenderPassCreateInfo info{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    info.attachmentCount=uint32_t(d.attachments.size());info.pAttachments=d.attachments.data();
    info.subpassCount=1;info.pSubpasses=&sub;
    info.dependencyCount=uint32_t(d.dependencies.size());info.pDependencies=d.dependencies.data();
    return info;
}
bool valid(const Packed::Eye& eye) {
    const auto& c=eye.camera;
    return eye.queue && eye.projection_revision && c.transaction && c.source && c.source_generation &&
        c.pose && c.frame && c.eye<2 && c.eye_state.valid();
}
bool compatible_reader(const Pass& tpl,const R::RenderPassScope& scope,VkExtent2D extent) {
    if(!tpl.handle || !tpl.generation || tpl.attachments.size()!=2 || tpl.colors.size()!=1 ||
        tpl.colors[0].attachment!=0 || tpl.depth.attachment!=1 ||
        tpl.attachments[0].format!=VK_FORMAT_R32_UINT || tpl.attachments[1].format!=VK_FORMAT_D32_SFLOAT_S8_UINT ||
        !scope.render_pass || !scope.render_pass_generation || !scope.framebuffer || !scope.framebuffer_generation ||
        !scope.single_subpass || scope.subpass || scope.attachments.size()!=2 ||
        scope.area.offset.x || scope.area.offset.y ||
        scope.area.extent.width!=extent.width || scope.area.extent.height!=extent.height) return false;
    unsigned seen{};
    for(const auto& a:scope.attachments) {
        if(a.index>=tpl.attachments.size() || (seen&(1u<<a.index)) || tpl.attachments[a.index].flags ||
            a.image.format!=tpl.attachments[a.index].format || a.image.samples!=VK_SAMPLE_COUNT_1_BIT ||
            tpl.attachments[a.index].samples!=VK_SAMPLE_COUNT_1_BIT ||
            (a.index ? a.roles!=R::DepthStencil : (a.roles!=R::Color || a.color_slot))) return false;
        seen|=1u<<a.index;
    }
    return true;
}
bool same_binding(const R::BoundSet& a,const R::BoundSet& b) {
    return a.command==b.command && a.set==b.set && a.layout==b.layout && a.pipeline_layout==b.pipeline_layout &&
        a.pool==b.pool && a.index==b.index && a.offsets==b.offsets && a.generation==b.generation &&
        a.layout_generation==b.layout_generation && a.pipeline_layout_generation==b.pipeline_layout_generation &&
        a.pool_generation==b.pool_generation && a.allocation_generation==b.allocation_generation &&
        a.binding_generation==b.binding_generation;
}
constexpr auto color_layout=VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
constexpr auto sample_layout=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

VkImageMemoryBarrier zone_barrier(VkCommandBuffer command,VkImage image,VkImageLayout from,VkImageLayout to,PFN_vkCmdPipelineBarrier issue) {
    constexpr auto color=VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    constexpr auto sample=VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    barrier.srcAccessMask=from==color_layout ? VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT : VK_ACCESS_SHADER_READ_BIT;
    barrier.dstAccessMask=to==color_layout ? VK_ACCESS_COLOR_ATTACHMENT_READ_BIT|VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT :
        VK_ACCESS_SHADER_READ_BIT;
    barrier.oldLayout=from;barrier.newLayout=to;
    barrier.srcQueueFamilyIndex=barrier.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
    barrier.image=image;barrier.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
    issue(command,from==color_layout ? color : sample,to==color_layout ? color : sample,0,
        0,nullptr,0,nullptr,1,&barrier);
    return barrier;
}
}

std::unique_ptr<PrivateCameraPackedZone::Template> PrivateCameraPackedZone::prepare_template(
    std::shared_ptr<PrivateCameraGpuBatch> owner,const Pass& native,uint32_t slot) try {
    if(!owner || !supported(native,slot)) return {};
    auto result=std::make_unique<Template>();
    result->m_native=native;result->m_slot=slot;result->m_owner=std::move(owner);
    auto paired=native;VkSubpassDescription sub{};
    if(result->m_owner->packed_render_scope(pass_info(paired,sub,slot),nullptr,result->m_private)!=VK_SUCCESS) return {};
    return result;
} catch(...) {return {};}

bool PrivateCameraPackedZone::Template::current() const noexcept {
    return m_owner && m_owner->owns_render_scope(m_private);
}

PrivateCameraSharedPipeline PrivateCameraPackedZone::Template::writer(PrivateCameraGpuBatch& cache,const VkGraphicsPipelineCreateInfo& original,
    VkShaderModule fragment,std::span<const uint32_t> source,std::span<const uint32_t> replacement) const try {
    if(!current() || cache.m_api.device!=m_owner->m_api.device || original.renderPass!=m_native.handle ||
        !matches_quantic_zone_validity_program(source,replacement,int(m_slot))) return {};
    const auto* color=original.pColorBlendState;
    if(!color || color->sType!=VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO || color->pNext ||
        color->flags || color->logicOpEnable || color->attachmentCount!=m_native.colors.size() || !color->pAttachments)
        return {};
    const auto* dynamic=original.pDynamicState;
    if(dynamic && (dynamic->sType!=VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO || dynamic->pNext ||
        dynamic->flags || dynamic->dynamicStateCount>9 || (dynamic->dynamicStateCount && !dynamic->pDynamicStates))) return {};
    if(dynamic) for(uint32_t i{};i<dynamic->dynamicStateCount;++i)
        if(dynamic->pDynamicStates[i]<VK_DYNAMIC_STATE_VIEWPORT ||
            dynamic->pDynamicStates[i]>VK_DYNAMIC_STATE_STENCIL_REFERENCE) return {};
    std::array<VkPipelineColorBlendAttachmentState,6> slots{};
    std::copy_n(color->pAttachments,color->attachmentCount,slots.begin());
    auto& target=slots[m_slot];
    if(target.blendEnable || !(target.colorWriteMask&VK_COLOR_COMPONENT_R_BIT)) return {};
    target.colorWriteMask|=VK_COLOR_COMPONENT_G_BIT;
    auto paired_color=*color;paired_color.pAttachments=slots.data();
    auto paired=original;paired.renderPass=m_private.pass;paired.pColorBlendState=&paired_color;
    VkPipeline pipeline{};
    return cache.graphics_fragment_pipeline(paired,fragment,replacement,pipeline)==VK_SUCCESS
        ? cache.share_pipeline(pipeline) : PrivateCameraSharedPipeline{};
} catch(...) {return {};}

PrivateCameraPackedZone::Writer PrivateCameraPackedZone::Template::pair_writer(const Resources& resources,
    std::shared_ptr<PrivateCameraGpuBatch> cache,VkPipeline native,uint64_t generation,
    const VkGraphicsPipelineCreateInfo& original,VkShaderModule fragment,
    std::span<const uint32_t> source,std::span<const uint32_t> replacement) const try {
    if(!cache || !native || !generation) return {};
    const auto lock=resources.lock();
    const auto pass=resources.pipeline_graphics_pass(native,generation);
    if(!pass || pass->handle!=m_native.handle || pass->generation!=m_native.generation ||
        !resources.current_writer_source(native,generation,original,fragment,source,m_slot)) return {};
    auto paired=writer(*cache,original,fragment,source,replacement);
    if(!paired) return {};
    Writer out;
    out.m_native=native;out.m_generation=generation;
    out.m_cache=std::move(cache);out.m_pipeline=std::move(paired);out.m_template=m_private;
    return out;
} catch(...) {return {};}

std::unique_ptr<PrivateCameraPackedZone> PrivateCameraPackedZone::prepare(std::shared_ptr<PrivateCameraGpuBatch> owner,
    const Eye& eye,const Resources::ImageSlice& native_zone) try {
    if(!owner || owner->m_packed_recording || !owner->m_owned_commands.empty() ||
        !valid(eye) || !native_zone.image || !native_zone.image_generation || !native_zone.allocation ||
        !native_zone.allocation_generation || !native_zone.memory_size || native_zone.swapchain ||
        !Zone::scene_zone_format(native_zone) || native_zone.extent.depth!=1 ||
        native_zone.samples!=VK_SAMPLE_COUNT_1_BIT || !native_zone.view || !native_zone.view_generation ||
        native_zone.subresource.aspectMask!=VK_IMAGE_ASPECT_COLOR_BIT || native_zone.subresource.baseMipLevel ||
        native_zone.subresource.baseArrayLayer || native_zone.subresource.layerCount!=1 ||
        native_zone.subresource.levelCount!=1) return {};
    auto result=std::make_unique<PrivateCameraPackedZone>();
    result->m_eye=eye;result->m_zone=native_zone;result->m_owner=std::move(owner);
    if(result->m_owner->scene_zone_mask_image({native_zone.extent.width,native_zone.extent.height},result->m_image)!=VK_SUCCESS)
        return {};
    result->m_owner->m_packed_recording=true;
    return result;
} catch(...) {return {};}

bool PrivateCameraPackedZone::add_scope(const Eye& eye,const Scope& s,const Pass& active,
    const Template& pipeline_template) try {
    const auto slot=Zone::attachment_index(s,Zone::walking_load_scope(s));
    const auto image=m_image.allocation();
    // Later framebuffer generations are first observed at their actual submit.
    if(eye!=m_eye || !slot || role(*slot)>=m_scopes.size() ||
        (m_seeded && (!m_live_slots || !m_last_slot_submit || m_execution_failed || m_pending_primary ||
            role(*slot)!=m_next_writer || (m_next_writer==2 && !m_reflected))) || !pipeline_template.current() ||
        !image || image->device!=pipeline_template.m_owner->m_api.device ||
        pipeline_template.m_slot!=*slot || !supported(active,*slot) || s.render_pass!=active.handle ||
        s.render_pass_generation!=active.generation || !s.framebuffer || !s.framebuffer_generation ||
        s.attachments.size()!=active.attachments.size() || s.area.extent.width!=image->extent.width ||
        s.area.extent.height!=image->extent.height) return false;
    auto& instance=m_scopes[role(*slot)];
    if(instance.replacement.pass) return false;
    std::array<VkImageView,7> views{};
    for(const auto& a:s.attachments) {
        if(a.index>=active.attachments.size() || !same_attachment(a.description,active.attachments[a.index]) ||
            !a.image.view || !a.image.view_generation || image->image==a.image.image || image->memory==a.image.allocation)
            return false;
        const auto& ref=a.roles==R::DepthStencil ? active.depth : active.colors[a.color_slot];
        if(ref.attachment!=a.index || ref.layout!=a.layout) return false;
        if(a.index==*slot) {
            if(!same_storage(a.image,m_zone) || !Zone::scene_zone_format(a.image)) return false;
            views[a.index]=image->view;
        } else views[a.index]=a.image.view;
    }
    auto pack=active;VkSubpassDescription sub{};
    VkFramebufferCreateInfo fb{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    fb.attachmentCount=uint32_t(s.attachments.size());fb.pAttachments=views.data();
    fb.width=s.area.extent.width;fb.height=s.area.extent.height;fb.layers=1;
    PrivateCameraGpuBatch::RenderScope owned;
    if(m_owner->packed_render_scope(pass_info(pack,sub,*slot),&fb,owned)!=VK_SUCCESS) return false;
    instance={active.handle,pipeline_template.m_native.handle,s.framebuffer,s.render_pass_generation,s.framebuffer_generation,
        owned,pipeline_template.m_owner,pipeline_template.m_private};
    return true;
} catch(...) {return false;}

bool PrivateCameraPackedZone::record_seed(const Eye& eye,uint32_t queue_family,
    PFN_vkCmdPipelineBarrier barrier,PFN_vkCmdClearColorImage clear) {
    // Earlier world submits can be observed before the reflection descriptor
    // exists. The seed is private and cannot be submitted on its own.
    if(eye!=m_eye || m_seeded || !barrier || !clear || !m_owner->m_owned_commands.empty() ||
        (m_read && (!m_read->pipeline.current() || (!m_read->static_set.set && !m_read->descriptor.updates.current()))) ||
        !std::all_of(m_scopes.begin(),m_scopes.end(),
        [&](const auto& s){return m_owner->owns_render_scope(s.replacement) && s.template_owner &&
            s.template_owner->owns_render_scope(s.paired_template);})) return false;
    const auto command=m_owner->begin_owned(eye.queue,queue_family);
    if(!command || !m_owner->clear_scene_zone_mask(command,eye.queue,m_image,barrier,clear)) return false;
    m_seeded=m_owner->end_owned(command);
    return m_seeded;
}

bool PrivateCameraPackedZone::prepare_reflection(const Eye& eye,const Resources::RecordedCameraCommand& call,
    const Resources::BoundSet& bound,const Pass& pipeline_template,const VkGraphicsPipelineCreateInfo& pipeline,
    VkShaderModule fragment,std::span<const uint32_t> source,std::span<const uint32_t> replacement,
    std::span<const PrivateCameraBufferBinding> camera_buffers) try {
    if(eye!=m_eye || m_seeded || m_read || !call.render_scope ||
        !compatible_reader(pipeline_template,*call.render_scope,m_image.extent()) ||
        pipeline.renderPass!=pipeline_template.handle || !bound.command.command || !bound.command.recording ||
        bound.command.bind_point!=VK_PIPELINE_BIND_POINT_GRAPHICS || bound.command.pipeline!=call.pipeline ||
        bound.command.order!=call.order || bound.command.pipeline_generation!=call.pipeline_generation ||
        !bound.set || !bound.layout || !bound.pipeline_layout || bound.pipeline_layout!=pipeline.layout ||
        !bound.generation || !bound.layout_generation || !bound.pipeline_layout_generation ||
        !bound.pool_generation || !bound.binding_generation || !bound.allocation_generation ||
        bound.index || (bound.pool_flags&VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT) ||
        !call.redirections.empty() || call.kind!=Resources::ShaderCommand::Draw || !call.draw || call.draw->vertices!=4 ||
        call.draw->instances!=1 || call.draw->first_vertex || call.draw->first_instance ||
        !matches_quantic_zone_validity_program(source,replacement,-1)) return false;
    const auto& fixed=call.draw_bindings;
    if(!fixed || fixed->index || fixed->layout!=bound.pipeline_layout || fixed->layout_generation!=bound.pipeline_layout_generation ||
        fixed->mutable_descriptors || fixed->sets.size()!=1 || fixed->sets[0].index || fixed->sets[0].set!=bound.set ||
        fixed->sets[0].generation!=bound.binding_generation || fixed->sets[0].allocation!=bound.allocation_generation ||
        fixed->sets[0].offsets!=bound.offsets) return false;
    const auto image=PrivateCameraImageDependencies::packed_scene_zone_sample(call,m_zone,m_image);
    if(!image || std::count_if(call.images->begin(),call.images->end(),[&](const auto& a) {
        return !a.set && a.binding==9 && !a.element && a.descriptor_set==bound.set &&
            a.descriptor_generation==bound.generation && a.binding_generation==bound.binding_generation;
    })!=1) return false;
    Reflection read;
    read.native=bound;read.scope=call.render_scope;read.fixed=fixed;read.image=*image;
    read.buffers.assign(camera_buffers.begin(),camera_buffers.end());
    VkPipeline cloned{};
    if(m_owner->graphics_fragment_pipeline(pipeline,fragment,replacement,cloned)!=VK_SUCCESS ||
        m_owner->clone_buffers(bound.set,bound.layout,bound.bindings,bound.initialized,bound.offsets,
            camera_buffers,bound.pool_flags,read.descriptor)!=VK_SUCCESS ||
        !m_owner->redirect_images_impl(read.descriptor,{&read.image,1},PrivateCameraGpuBatch::ImageRoute::PackedZone)) return false;
    read.pipeline=m_owner->share_pipeline(cloned);
    m_read=std::move(read);
    return true;
} catch(...) {return false;}

bool PrivateCameraPackedZone::bind_pending_reflection_optics(const Eye& eye,const Resources& resources,
    const Resources::PendingReflectionPrimary& permit,const stereo::PrivateCameraFamily& family,
    Resources::HostReader read,std::vector<EyeBuffer>& reflection,std::vector<EyeBuffer>& auxiliary) noexcept try {
    const auto guard=resources.lock();
    m_verified_probes.reset();
    if(eye!=m_eye || permit.queue()!=eye.queue || !m_live_slots || m_execution_failed || m_pending_primary ||
        m_next_writer!=2 || m_read || m_mixed_recorded || reflection.size()>1 || !auxiliary.empty() ||
        eye.camera.eye>=family.eyes.size()) return false;
    const auto snapshot=resources.pending_reflection_snapshot(permit);
    if(!snapshot) return false;
    const auto optics=resources.pending_reflection_optics(permit,read);
    if(!optics) return false;
    const auto lens_layout=private_reflection_lens(optics->bytes.reflection);
    if(!lens_layout) return false;
    const auto& applied=family.eyes[eye.camera.eye];
    VerifiedProbeUploads checked{permit.submit_sequence(),permit.original(),permit.recording().generation};
    if(!checked.submit) return false;
    std::optional<EyeBuffer> eye_grid,eye_probes;
    // Pinned module 1717 reads B52 only through its S_CLUSTER_INFO tail.
    // Retain the original prefix and use the same grid builder as compute.
    for(const auto slot:{52u,54u}) {
        const auto binding=std::find_if(snapshot->buffers.begin(),snapshot->buffers.end(),[&](const auto& b){return b.binding==slot;});
        if(binding==snapshot->buffers.end() || binding->element || !binding->read_only) return false;
        const Resources::BufferSlice source{binding->buffer,binding->allocation,binding->buffer_generation,
            binding->allocation_generation,binding->offset,binding->range,binding->allocation_offset};
        if(slot==54) {
            if(source.size!=reflection_probe_bytes) return false;
            std::vector<std::byte> authored(reflection_probe_bytes),applied_bytes(reflection_probe_bytes);
            if(!resources.read_reflection_probe_bytes(source,authored,read) ||
                !prepare_reflection_probes(authored,applied_bytes,lens_layout->lane,applied.view_delta,applied.inverse_view_delta))
                return false;
            VkBuffer buffer{};
            if(m_owner->upload_uniform(applied_bytes,buffer)!=VK_SUCCESS) return false;
            auto owned=m_owner->share(buffer);
            if(!owned) return false;
            checked.uploads[1]=owned;
            eye_probes=EyeBuffer{0,source,{54,0,buffer,source.size,std::move(owned)}};
            continue;
        }
        std::array<std::byte,1840> grid;
        if(source.size!=grid.size() || !resources.read_generated_bytes(source,grid,read)) return false;
        auto tail=std::span(grid).subspan(1520);
        if(!prepare_private_cluster_grid(tail,family.authored.projection,applied.unjittered_projection,tail)) return false;
        if(reflection.empty()) {
            VkBuffer gpu{};
            if(m_owner->upload_uniform(grid,gpu)!=VK_SUCCESS) return false;
            auto held=m_owner->share(gpu);
            if(!held) return false;
            checked.uploads[0]=held;
            eye_grid=EyeBuffer{0,source,{52,0,gpu,source.size,std::move(held)}};
            continue;
        }
        const auto is_owned=[&](const auto& value){
            const auto& b=value.replacement;
            return !value.set && value.original==source && b.binding==slot && !b.element && b.buffer!=source.buffer &&
                b.shared && b.buffer==b.shared.buffer() && b.range==source.size && b.shared.size()==source.size &&
                b.shared.supports(m_owner->m_api.device,VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT) &&
                std::ranges::equal(b.shared.uploaded_bytes(),grid);
        };
        const auto chosen=std::find_if(reflection.begin(),reflection.end(),is_owned);
        if(chosen==reflection.end() || std::count_if(reflection.begin(),reflection.end(),is_owned)!=1) return false;
        checked.uploads[(slot-52)/2]=chosen->replacement.shared;
    }
    const auto& source=optics;
    PrivateReflectionOptics next;
    if(!eye_probes || !prepare_private_reflection_optics(source->bytes,family,eye.camera.eye,next)) return false;
    const auto upload=[&](size_t index,uint32_t binding,std::span<const std::byte> bytes)->std::optional<EyeBuffer> {
        VkBuffer buffer{};
        if(m_owner->upload_uniform(bytes,buffer)!=VK_SUCCESS) return {};
        auto held=m_owner->share(buffer);
        if(!held) return {};
        return EyeBuffer{0,source->slices[index],{binding,0,buffer,bytes.size(),std::move(held)}};
    };
    const auto lens=upload(0,53,next.reflection), sss=upload(1,53,next.sss),
        fog=upload(3,52,next.fog_common), view=upload(4,53,next.fog_pass);
    if(!lens || !sss || !fog || !view) {m_execution_failed=true;return false;}
    auto aux=std::vector<EyeBuffer>{*sss,*fog,*view};
    if(source->slices[1]!=source->slices[2]) {
        // Keep distinct native dynamic slices, reuse the same immutable upload.
        auto other=*sss;other.original=source->slices[2];aux.push_back(std::move(other));
    }
    if(eye_grid) reflection.push_back(std::move(*eye_grid));
    reflection.push_back(*lens);
    reflection.push_back(std::move(*eye_probes));
    auxiliary=std::move(aux);
    m_verified_probes=std::move(checked);
    return true;
} catch(...) {return false;}

bool PrivateCameraPackedZone::prepare_pending_reflection(const Eye& eye,const Resources& resources,
    const Resources::PendingReflectionPrimary& permit,std::span<const uint32_t> replacement,
    std::span<const EyeBuffer> eye_uniforms) try {
    auto guard=resources.lock();
    if(eye!=m_eye || permit.queue()!=eye.queue || m_read || eye_uniforms.size()!=3 ||
        (m_seeded && (m_next_writer!=2 || !m_owner->owns_command(m_world,VK_COMMAND_BUFFER_LEVEL_PRIMARY,true)))) return false;
    const auto pipeline=resources.pending_reflection_pipeline(permit);
    if(!pipeline || !matches_quantic_zone_validity_program(*pipeline->fragment,replacement,-1)) return false;
    const auto snapshot=resources.pending_reflection_snapshot(permit);
    if(!snapshot || snapshot->images->size()!=133 || snapshot->buffers.size()!=5) return false;
    const auto& call=permit.recording().calls.front();
    if(!call.render_scope || !compatible_reader(pipeline->render_pass,*call.render_scope,m_image.extent())) return false;
    std::array<VkDescriptorImageInfo,133> images{};
    std::array<VkDescriptorBufferInfo,5> buffers{};
    std::array<PrivateCameraSharedBuffer,3> retained{};
    Reflection read;
    for(const auto& i:*snapshot->images) {
        if(i.type!=VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER || i.stages!=VK_SHADER_STAGE_FRAGMENT_BIT ||
            (i.binding==4 ? i.element>=128 : i.binding<5 || i.binding>9 || i.element)) return false;
        const auto at=i.binding==4 ? i.element : 128+i.binding-5;
        if(images[at].imageView) return false;
        images[at]={i.sampler,i.image.view,i.layout};
        if(i.binding==9) {
            const auto& r=i.image.subresource;
            const auto& sw=i.image.components;
            if(!same_storage(i.image,m_zone) || i.image.format!=VK_FORMAT_R8_UNORM ||
                i.layout!=sample_layout || r.aspectMask!=VK_IMAGE_ASPECT_COLOR_BIT || r.baseMipLevel ||
                r.levelCount!=1 || r.baseArrayLayer || r.layerCount!=1 ||
                (sw.r!=VK_COMPONENT_SWIZZLE_IDENTITY && sw.r!=VK_COMPONENT_SWIZZLE_R)) return false;
            read.image={9,0,m_image,i.sampler,i.layout};images[at].imageView=m_image.view();
        }
    }
    for(const auto& a:snapshot->buffers) {
        if(a.element || a.stages!=VK_SHADER_STAGE_FRAGMENT_BIT) return false;
        const size_t at=a.binding==24 ? 0 : a.binding==25 ? 1 : a.binding>=52 && a.binding<=54 ? a.binding-50 : 5;
        if(at>=buffers.size() || buffers[at].buffer) return false;
        if(at<2) {
            buffers[at]={a.buffer,a.offset,a.range};
        } else {
            const Resources::BufferSlice original{a.buffer,a.allocation,a.buffer_generation,a.allocation_generation,
                a.offset,a.range,a.allocation_offset};
            const auto match=[&](const auto& b){return !b.set && b.original==original && b.replacement.binding==a.binding;};
            const auto b=std::find_if(eye_uniforms.begin(),eye_uniforms.end(),match);
            if(b==eye_uniforms.end() || std::count_if(eye_uniforms.begin(),eye_uniforms.end(),match)!=1 ||
                !b->replacement.shared || b->replacement.buffer!=b->replacement.shared.buffer() ||
                b->replacement.buffer==a.buffer || b->replacement.element || b->replacement.range!=a.range ||
                b->replacement.shared.size()<a.range) return false;
            retained[at-2]=b->replacement.shared;
            buffers[at]={b->replacement.buffer,0,a.range};
        }
    }
    if(!m_owner->retain(retained) ||
        m_owner->reflection_descriptor_set(images,buffers,read.static_set)!=VK_SUCCESS) return false;
    VkPipeline compiled{};
    if(m_owner->reflection_pipeline(pipeline->recipe,read.static_set.layout,call.render_scope->render_pass,
        *pipeline->vertex,replacement,compiled)!=VK_SUCCESS) return false;
    read.pipeline=m_owner->share_pipeline(compiled);
    read.eye_uniforms.assign(eye_uniforms.begin(),eye_uniforms.end());
    constexpr std::array<unsigned char,32> fullscreen_fan{
        0xf4,0xbf,0x6c,0x15,0x12,0xef,0x66,0x59,0xcf,0xd1,0x6b,0x46,0x56,0x58,0xa0,0x3a,
        0x80,0x1f,0x33,0x56,0xf8,0xa1,0x53,0x6e,0x9b,0x5c,0xfa,0x21,0x19,0x82,0xa2,0x07};
    const auto target=std::find_if(call.render_scope->attachments.begin(),call.render_scope->attachments.end(),
        [](const auto& a){return a.roles==Resources::Color && !a.color_slot;});
    read.coverage_eligible=m_owner->m_api.precise_coverage_enabled && target!=call.render_scope->attachments.end() &&
        target->image.format==VK_FORMAT_R32_UINT && target->image.storage_format==target->image.format &&
        target->description.storeOp==VK_ATTACHMENT_STORE_OP_STORE && target->image.samples==VK_SAMPLE_COUNT_1_BIT &&
        target->image.subresource.aspectMask==VK_IMAGE_ASPECT_COLOR_BIT && !target->image.subresource.baseMipLevel &&
        target->image.subresource.levelCount==1 && !target->image.subresource.baseArrayLayer &&
        target->image.subresource.layerCount==1 && target->image.extent.depth==1 &&
        pipeline->vertex->size()==353 && quantic_program_fingerprint(*pipeline->vertex)==fullscreen_fan &&
        pipeline->recipe.count_covers_color(call.draw_bindings->raster,target->image.extent);
    read.scope=call.render_scope;read.fixed=call.draw_bindings;
    read.captured_set=snapshot->set;read.captured_allocation=snapshot->allocation;read.captured_version=snapshot->version;
    m_read=std::move(read);
    return true;
} catch(...) {return false;}

bool PrivateCameraPackedZone::record_reflection(const Eye& eye,VkCommandBuffer command,const Resources::BoundSet& native,
    const Scope& current,const VkRenderPassBeginInfo& begin,const ReflectionCommands& api) {
    if(eye!=m_eye || !m_seeded || m_next_writer!=2 || m_reflected || m_mixed_recorded || !m_read || m_read->static_set.set ||
        !m_owner->owns_command(command,VK_COMMAND_BUFFER_LEVEL_PRIMARY,false) ||
        command!=m_world || command==native.command.command || !api.begin || !api.end || !api.barrier ||
        !api.pipeline || !api.descriptors || !api.draw || !same_binding(m_read->native,native) ||
        !m_read->descriptor.updates.matches(native.set,native.layout,m_read->buffers,{&m_read->image,1})) return false;
    const auto& saved=*m_read->scope;
    if(current.render_pass!=saved.render_pass || current.framebuffer!=saved.framebuffer ||
        current.render_pass_generation!=saved.render_pass_generation || current.framebuffer_generation!=saved.framebuffer_generation ||
        begin.sType!=VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO || begin.pNext ||
        begin.renderPass!=saved.render_pass || begin.framebuffer!=saved.framebuffer ||
        begin.renderArea.offset.x || begin.renderArea.offset.y ||
        begin.renderArea.extent.width!=saved.area.extent.width || begin.renderArea.extent.height!=saved.area.extent.height ||
        (begin.clearValueCount && !begin.pClearValues)) return false;
    const auto p=m_read->pipeline.allocation();
    const auto image=m_image.image();
    const auto& fixed=*m_read->fixed;
    if(!image || !p || p->layout!=native.pipeline_layout || p->bind_point!=VK_PIPELINE_BIND_POINT_GRAPHICS ||
        !fixed.raster.ready(api.raster) || (!fixed.vertices.empty() && !api.vertices)) return false;
    constexpr auto point=VK_PIPELINE_BIND_POINT_GRAPHICS;
    zone_barrier(command,image,color_layout,sample_layout,api.barrier);
    api.begin(command,&begin,VK_SUBPASS_CONTENTS_INLINE);
    api.pipeline(command,point,p->pipeline);
    (void)fixed.raster.record(command,api.raster);
    for(const auto& vertex:fixed.vertices)
        api.vertices(command,vertex.binding,1,&vertex.slice.buffer,&vertex.slice.offset);
    api.descriptors(command,point,p->layout,0,1,&m_read->descriptor.set,
        uint32_t(m_read->descriptor.dynamic_offsets.size()),m_read->descriptor.dynamic_offsets.data());
    api.draw(command,4,1,0,0);
    api.descriptors(command,point,p->layout,0,1,&native.set,uint32_t(native.offsets.size()),native.offsets.data());
    api.pipeline(command,point,native.command.pipeline);
    api.end(command);
    zone_barrier(command,image,sample_layout,color_layout,api.barrier);
    m_reflected=true;
    return true;
}

bool PrivateCameraPackedZone::journal_draw(Resources& resources,Resources::RecordedCameraCommand& call,
    VkPipeline pipeline,uint64_t generation,VkPipelineLayout layout,std::span<const ReplaySet> sets,
    std::span<const EyeBuffer> buffers,const PrivateCameraImageBinding* image) const {
    if(!pipeline || !generation || !layout || !call.draw_bindings || !call.images ||
        !call.image_bindings_complete || !call.buffer_bindings_complete || !call.access_reflected ||
        !call.redirections.empty() || call.generated_seed || call.hbao_replacement || call.temporal_redirection ||
        sets.size()!=call.draw_bindings->sets.size()) return false;
    auto fixed=std::make_shared<Resources::DrawBindings>(*call.draw_bindings);
    auto images=std::make_shared<Resources::ImageAccessList>(*call.images);
    if(fixed->layout!=layout) {fixed->layout=layout;fixed->layout_generation=resources.next();}
    size_t used_buffers{},used_images{};
    for(const auto& selected:sets) {
        const auto match=[&](const auto& item){return item.index==selected.index;};
        const auto from=std::find_if(fixed->sets.begin(),fixed->sets.end(),match);
        if(from==fixed->sets.end() || !selected.set || std::count_if(sets.begin(),sets.end(),match)!=1) return false;
        if(from->set==selected.set) {
            if(from->offsets!=selected.offsets) return false;
            continue;
        }
        const auto binding=resources.next(),version=resources.next();
        if(!binding || !version) return false;
        for(auto& b:call.buffers) if(b.set==selected.index) {
            if(b.descriptor_set!=from->set) return false;
            const auto borrowed=resources.buffer_slice(b.buffer,b.offset,b.range);
            if(!borrowed || *borrowed!=Resources::BufferSlice{b.buffer,b.allocation,b.buffer_generation,
                b.allocation_generation,b.offset,b.range,b.allocation_offset}) return false;
            const auto matches=[&](const auto& r) {
                return r.set==b.set && r.replacement.binding==b.binding && r.replacement.element==b.element;
            };
            const auto r=std::find_if(buffers.begin(),buffers.end(),matches);
            if(r!=buffers.end()) {
                const auto& x=r->replacement;
                if(std::count_if(buffers.begin(),buffers.end(),matches)!=1 ||
                    r->original!=Resources::BufferSlice{b.buffer,b.allocation,b.buffer_generation,b.allocation_generation,
                        b.offset,b.range,b.allocation_offset} || !x.shared || x.shared.buffer()!=x.buffer || x.range!=b.range ||
                    !resources.observe_private(x.shared)) return false;
                const auto actual=resources.buffer_slice(x.buffer,0,x.range);
                const auto owned=x.shared.allocation();
                if(!actual || !owned || actual->buffer==b.buffer || actual->allocation!=owned->memory) return false;
                b.buffer=actual->buffer;b.allocation=actual->allocation;b.buffer_generation=actual->buffer_generation;
                b.allocation_generation=actual->allocation_generation;b.offset=actual->offset;
                b.allocation_offset=actual->memory_offset;b.usage=owned->usage;
                ++used_buffers;
            }
            b.descriptor_set=selected.set;b.binding_generation=binding;b.descriptor_generation=version;b.update_after_bind=false;
        }
        for(auto& i:*images) if(i.set==selected.index) {
            if(i.descriptor_set!=from->set) return false;
            const auto borrowed=resources.image_slice(i.image.view);
            if(!borrowed || !same_storage(*borrowed,i.image) || borrowed->format!=i.image.format ||
                borrowed->view_generation!=i.image.view_generation ||
                (i.sampler && !resources.sampler_current(i.sampler,i.sampler_generation))) return false;
            if(image && !selected.index && i.binding==image->binding && i.element==image->element) {
                if(i.layout!=image->layout || i.sampler!=image->sampler ||
                    !resources.observe_private(image->image)) return false;
                const auto actual=resources.image_slice(image->image.view());
                if(!actual || actual->image==i.image.image) return false;
                i.image=*actual;
                ++used_images;
            }
            i.descriptor_set=selected.set;i.binding_generation=binding;i.descriptor_generation=version;i.update_after_bind=false;
        }
        *from={selected.index,selected.set,binding,binding,selected.offsets};
    }
    if(used_buffers!=buffers.size() || used_images!=size_t(image!=nullptr) || resources.m_failed) return false;
    fixed->mutable_descriptors=false;
    call.pipeline=pipeline;call.pipeline_generation=generation;
    call.draw_bindings=std::move(fixed);call.images=std::move(images);
    call.cameras.clear();call.zone_bindings={};call.packed_replay=true;
    const auto uploaded=[&](uint32_t binding) {
        const auto selected=std::find_if(buffers.begin(),buffers.end(),[&](const auto& b){
            return !b.set && b.replacement.binding==binding && !b.replacement.element;
        });
        return selected==buffers.end() ? std::span<const std::byte>{} : selected->replacement.shared.uploaded_bytes();
    };
    if(call.reflection_auxiliary==Resources::ReflectionAuxiliary::Volumetric && call.dispatch && buffers.size()==2) {
        if(auto fog=private_ssr_fog_camera(uploaded(52),uploaded(53),*call.dispatch))
            call.ssr_fog=std::make_shared<const PrivateSsrFogCamera>(*fog);
    } else if((call.reflection_auxiliary==Resources::ReflectionAuxiliary::SubsurfaceHorizontal ||
        call.reflection_auxiliary==Resources::ReflectionAuxiliary::SubsurfaceComposite) && buffers.size()==1) {
        call.sss_camera=private_sss_camera(uploaded(53));
    } else if(call.scene_zone_reflection && image && image->binding==9 && buffers.size()==3) {
        if(auto lens=private_reflection_lens(uploaded(53)))
            call.reflection_lens=std::make_shared<const PrivateReflectionLens>(*lens);
    }
    return true;
}

VkCommandBuffer PrivateCameraPackedZone::record_pending_reflection_primary(const Eye& eye,Resources& resources,
    const Resources::PendingReflectionPrimary& native,const MixedCommands& api,const AuxiliaryUniforms* auxiliary,
    Resources::CameraRecording* executed) noexcept try {
    auto guard=resources.lock();
    if(eye!=m_eye || !m_seeded || m_next_writer!=2 || m_reflected || m_mixed_recorded || !m_read ||
        !m_owner->owns_command(m_world,VK_COMMAND_BUFFER_LEVEL_PRIMARY,true) || eye.queue!=native.queue() ||
        !api.pipeline || !api.descriptors || !api.draw || !api.begin || !api.end || !api.barrier || !api.dispatch ||
        !resources.pending_reflection_primary_current(native)) return {};
    const auto& original=native.recording();
    const auto& read=*m_read;
    if(bool(read.static_set.set)!=bool(auxiliary) || (auxiliary && (auxiliary->eye!=eye || auxiliary->buffers.empty() ||
        auxiliary->buffers.size()>4))) return {};
    const auto pipeline=read.pipeline.allocation();
    const auto image=m_image.image();
    const auto layout=read.static_set.set ? read.static_set.layout : read.native.pipeline_layout;
    if(!image || !pipeline || pipeline->device!=m_owner->m_api.device ||
        pipeline->bind_point!=VK_PIPELINE_BIND_POINT_GRAPHICS || pipeline->layout!=layout ||
        original.calls.front().render_scope!=read.scope || original.calls.front().draw_bindings!=read.fixed) return {};

    // Keep all native barriers, including the one on the original zone. It
    // may still be needed by native consumers. Mirror just its exact mip on the private image.
    struct Images {std::array<VkImageMemoryBarrier,8> values;uint32_t count{};};
    std::array<Images,5> dependencies{};
    bool mirrored{};
    for(size_t n{};n<dependencies.size();++n) {
        const auto& b=original.barriers[n];auto& copy=dependencies[n];
        for(const auto& i:b.images) {
            if(i.declaration.image==image) return {};
            copy.values[copy.count++]=i.declaration;
            if(i.declaration.image!=m_zone.image) continue;
            const auto& d=i.declaration;const auto& s=i.resource->subresource;
            if(n || mirrored || !same_storage(*i.resource,m_zone) || s.aspectMask!=VK_IMAGE_ASPECT_COLOR_BIT ||
                s.baseMipLevel || s.levelCount!=1 || s.baseArrayLayer || s.layerCount!=1 ||
                d.oldLayout!=color_layout || d.newLayout!=sample_layout ||
                d.srcAccessMask!=(VK_ACCESS_COLOR_ATTACHMENT_READ_BIT|VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT) ||
                d.dstAccessMask!=VK_ACCESS_SHADER_READ_BIT || !(b.source_stages&VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT) ||
                !(b.destination_stages&VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT)) return {};
            auto transition=d;transition.image=image;transition.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
            // Append after cloning the whole native list, not instead of the game transition.
            dependencies[0].values[b.images.size()]=transition;
            mirrored=true;
        }
    }
    if(!mirrored) return {};
    ++dependencies[0].count;

    struct SssCopy {
        PrivateCameraImageBinding binding;
        Image source,destination;
        std::array<VkImageMemoryBarrier,2> before,after;
        VkImageCopy region;
    };
    std::optional<SssCopy> sss;
    constexpr size_t composite=3;
    const auto& sss_call=original.calls[composite];
    const auto& scope=*sss_call.render_scope;
    if(!sss_call.images) return {};
    for(const auto& sample:*sss_call.images) for(const auto& target:scope.attachments) {
        if(target.roles!=Resources::Color || !color_alias(target.image,sample.image)) continue;
        // The retail SSS composite samples its own mip 0. Do not replay a
        // GENERAL-layout feedback loop as if it read the previous STORE.
        if(sss || !executed || !auxiliary || !api.copy || target.color_slot || !copyable_sss_source(sample,target) ||
            scope.area.offset.x || scope.area.offset.y || scope.area.extent.width!=target.image.extent.width ||
            scope.area.extent.height!=target.image.extent.height ||
            !resources.sampler_current(sample.sampler,sample.sampler_generation)) return {};
        PrivateCameraSharedImage snapshot;
        if(m_owner->history_image(scope.area.extent,target.image.format,target.image.format,snapshot)!=VK_SUCCESS ||
            !resources.observe_private(snapshot)) return {};
        const auto copy_image=resources.image_slice(snapshot.view());
        if(!copy_image || color_alias(*copy_image,target.image)) return {};
        auto& p=sss.emplace();
        p.binding={5,0,snapshot,sample.sampler,VK_IMAGE_LAYOUT_GENERAL};
        p.source=target.image;p.destination=*copy_image;
        const auto barrier=[](const Image& i,VkImageLayout old,VkImageLayout next,VkAccessFlags src,VkAccessFlags dst) {
            VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
            b.srcAccessMask=src;b.dstAccessMask=dst;b.oldLayout=old;b.newLayout=next;
            b.srcQueueFamilyIndex=b.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
            b.image=i.image;b.subresourceRange=i.subresource;
            return b;
        };
        constexpr auto general=VK_IMAGE_LAYOUT_GENERAL, transfer=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        p.before={barrier(p.source,general,general,VK_ACCESS_MEMORY_WRITE_BIT,VK_ACCESS_TRANSFER_READ_BIT),
            barrier(p.destination,VK_IMAGE_LAYOUT_UNDEFINED,transfer,0,VK_ACCESS_TRANSFER_WRITE_BIT)};
        p.after={barrier(p.source,general,general,VK_ACCESS_MEMORY_WRITE_BIT|VK_ACCESS_TRANSFER_READ_BIT,
                VK_ACCESS_COLOR_ATTACHMENT_READ_BIT|VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT),
            barrier(p.destination,transfer,general,VK_ACCESS_TRANSFER_WRITE_BIT,VK_ACCESS_SHADER_READ_BIT)};
        p.region={};p.region.srcSubresource=p.region.dstSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,1};
        p.region.extent=p.source.extent;
    }

    std::array<std::vector<ReplaySet>,5> sets;
    std::array<std::optional<Resources::BoundSet>,5> auxiliary_sources;
    std::array<std::vector<PrivateCameraBufferBinding>,5> auxiliary_replacements;
    std::array<std::vector<EyeBuffer>,5> selected_uniforms;
    std::array<bool,4> used{};
    for(size_t n{};n<sets.size();++n) {
        const auto& call=original.calls[n];const auto& fixed=*call.draw_bindings;
        if(!fixed.raster.ready(api.raster) || (!fixed.vertices.empty() && !api.vertices)) return {};
        if(!n && read.static_set.set) {
            const auto snapshot=resources.pending_reflection_snapshot(native);
            if(!snapshot || snapshot->set!=read.captured_set || snapshot->version!=read.captured_version ||
                snapshot->allocation!=read.captured_allocation) return {};
            continue;
        }
        for(const auto& set:fixed.sets) {
            auto bound=resources.pending_reflection_set(native,n,set.index);
            if(!bound || !resources.descriptor_current(*bound)) return {};
            if(!n && (!same_binding(read.native,*bound) ||
                !read.descriptor.updates.matches(bound->set,bound->layout,read.buffers,{&read.image,1}))) return {};
            if(auxiliary && n>=2) {
                if(set.index || fixed.sets.size()!=1) return {};
                for(const auto& access:call.buffers) if(!access.set && (access.binding==53 || (n==4 && access.binding==52))) {
                    const Resources::BufferSlice source{access.buffer,access.allocation,access.buffer_generation,
                        access.allocation_generation,access.offset,access.range,access.allocation_offset};
                    const auto match=[&](const auto& b){return !b.set && b.original==source && b.replacement.binding==access.binding;};
                    const auto& routes=auxiliary->buffers;
                    const auto found=std::find_if(routes.begin(),routes.end(),match);
                    if(found==routes.end() || std::count_if(routes.begin(),routes.end(),match)!=1 ||
                        !access.read_only || access.element || access.update_after_bind || access.descriptor_set!=bound->set ||
                        access.descriptor_generation!=bound->generation || !(access.usage&VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT) ||
                        !found->replacement.shared || found->replacement.buffer!=found->replacement.shared.buffer() ||
                        found->replacement.buffer==source.buffer || found->replacement.element ||
                        found->replacement.range!=source.size || found->replacement.shared.size()<source.size) return {};
                    used[size_t(found-routes.begin())]=true;
                    auxiliary_replacements[n].push_back(found->replacement);
                    selected_uniforms[n].push_back(*found);
                }
                if(auxiliary_replacements[n].size()!=(n==4 ? 2u : 1u)) return {};
                auxiliary_sources[n]=*bound;
            }
            sets[n].push_back({bound->index,bound->set,std::move(bound->offsets)});
        }
        if(!n && sets[n].size()!=1) return {};
    }
    if(auxiliary) {
        if(!std::all_of(used.begin(),used.begin()+auxiliary->buffers.size(),[](bool b){return b;})) return {};
        // All auxiliary operations were validated before allocating clones or
        // writing into any command buffer. Preserve unrelated UBOs/textures.
        for(size_t n=2;n<sets.size();++n) {
            if(!auxiliary_sources[n] || sets[n].size()!=1) return {};
            const auto& b=*auxiliary_sources[n];
            PrivateCameraDescriptor prepared;
            if(m_owner->clone_buffers(b.set,b.layout,b.bindings,b.initialized,b.offsets,auxiliary_replacements[n],b.pool_flags,
                prepared)!=VK_SUCCESS) return {};
            if(n==composite && sss && !m_owner->redirect_history_images(prepared,{&sss->binding,1})) return {};
            sets[n][0]={b.index,prepared.set,std::move(prepared.dynamic_offsets)};
        }
    }

    const auto journal=executed!=nullptr;
    if(journal) {
        if(!read.static_set.set || !auxiliary || !resources.observe_private(m_image)) return {};
        const auto snapshot=resources.pending_reflection_snapshot(native);
        if(!snapshot) return {};
        executed->generation=resources.next();
        if(!executed->generation) return {};
        const auto packed=resources.image_slice(image,{VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1});
        if(!packed) return {};
        sets.front().push_back({0,read.static_set.set,{}});
        uint64_t event{};
        for(size_t n{};n<sets.size();++n) {
            auto barrier=original.barriers[n];
            barrier.order=++event;
            if(n==0) barrier.images.push_back({dependencies[0].values[dependencies[0].count-1],packed});
            executed->barriers.push_back(std::move(barrier));
            if(n==composite && sss) {
                const auto& p=*sss;
                const auto add=[&](const auto& bs,VkPipelineStageFlags src,VkPipelineStageFlags dst) {
                    Resources::BarrierCommand b;
                    b.order=++event;b.declarations_complete=true;b.source_stages=src;b.destination_stages=dst;
                    b.images={{bs[0],p.source},{bs[1],p.destination}};
                    executed->barriers.push_back(std::move(b));
                };
                add(p.before,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT);
                Resources::ImageTransfer copy;
                copy.order=++event;copy.kind=Resources::ImageTransfer::Kind::Copy;copy.resources_complete=true;
                copy.source=p.source.image;copy.destination=p.destination.image;copy.source_layout=VK_IMAGE_LAYOUT_GENERAL;
                copy.destination_layout=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
                copy.copies={p.region};copy.resources={{p.source,p.destination}};
                executed->transfers.push_back(std::move(copy));
                add(p.after,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                    VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT|VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
            }
            if(n<4) {
                auto open=original.render_passes[2*n];open.order=++event;
                executed->render_passes.push_back(std::move(open));
            }
            auto call=original.calls[n];
            call.order=++event;
            if(!n) {
                // The private R/G shader uses the frozen submit-time array.
                call.images=snapshot->images;call.buffers=snapshot->buffers;
            }
            if(!journal_draw(resources,call,n ? call.pipeline : pipeline->pipeline,
                n ? call.pipeline_generation : pipeline->generation,n ? call.draw_bindings->layout : layout,
                sets[n],n ? selected_uniforms[n] : read.eye_uniforms,
                !n ? &read.image : n==composite && sss ? &sss->binding : nullptr)) return {};
            if(!n && m_verified_probes) {
                const auto& verified=*m_verified_probes;
                if(verified.submit!=native.submit_sequence() || verified.command!=native.original() ||
                    verified.recording!=native.recording().generation) return {};
                const auto observed=[&](uint32_t slot)->std::optional<std::pair<Resources::BufferSlice,PrivateCameraSharedBuffer>> {
                    const auto b=std::find_if(call.buffers.begin(),call.buffers.end(),[&](const auto& a){
                        return !a.set && a.binding==slot && !a.element && !a.update_after_bind && a.read_only;
                    });
                    const auto upload=std::find_if(read.eye_uniforms.begin(),read.eye_uniforms.end(),[&](const auto& a){
                        return !a.set && a.replacement.binding==slot && !a.replacement.element;
                    });
                    if(b==call.buffers.end() || upload==read.eye_uniforms.end() ||
                        b->buffer!=upload->replacement.shared.buffer() ||
                        !verified.uploads[(slot-52)/2].same_allocation(upload->replacement.shared)) return {};
                    return std::pair{Resources::BufferSlice{b->buffer,b->allocation,b->buffer_generation,
                        b->allocation_generation,b->offset,b->range,b->allocation_offset},upload->replacement.shared};
                };
                const auto cluster=observed(52),probes=observed(54);
                if(!cluster || !probes || !call.reflection_lens) return {};
                call.reflection_probes=std::make_shared<const Resources::RecordedCameraCommand::ReflectionProbes>(
                    Resources::RecordedCameraCommand::ReflectionProbes{eye.camera,cluster->first,probes->first,
                        cluster->second,probes->second});
            }
            executed->calls.push_back(std::move(call));
            if(n<4) {
                auto end=original.render_passes[2*n+1];end.order=++event;
                executed->render_passes.push_back(std::move(end));
            }
        }
    }
    const auto command=m_owner->begin_owned(eye.queue,native.family());
    if(!command) return {};
    VkQueryPool coverage_pool{};
    if(journal && read.coverage_eligible && api.reset_query && api.begin_query && api.end_query) {
        auto [pool,coverage]=m_owner->reflection_query(command,read.scope->area.extent);
        if(pool) {
            coverage_pool=pool;
            executed->calls.front().reflection_coverage=std::move(coverage);
            api.reset_query(command,pool,0,1);
        }
    }
    for(size_t n{};n<sets.size();++n) {
        const auto& b=original.barriers[n];const auto& image_list=dependencies[n];
        api.barrier(command,b.source_stages,b.destination_stages,b.flags,0,nullptr,0,nullptr,
            image_list.count,image_list.values.data());
        if(n==composite && sss) {
            const auto& p=*sss;
            api.barrier(command,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,
                0,nullptr,0,nullptr,2,p.before.data());
            api.copy(command,p.source.image,VK_IMAGE_LAYOUT_GENERAL,p.destination.image,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                1,&p.region);
            api.barrier(command,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT|VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,0,
                0,nullptr,0,nullptr,2,p.after.data());
        }
        const bool compute=n==sets.size()-1;const auto& call=original.calls[n];const auto& fixed=*call.draw_bindings;
        const auto point=compute ? VK_PIPELINE_BIND_POINT_COMPUTE : VK_PIPELINE_BIND_POINT_GRAPHICS;
        if(!compute) {
            const auto& native_begin=original.render_passes[2*n];const auto& scope=*native_begin.after;
            VkRenderPassBeginInfo begin{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
            begin.renderPass=scope.render_pass;begin.framebuffer=scope.framebuffer;begin.renderArea=scope.area;
            begin.clearValueCount=uint32_t(native_begin.clear_values.size());begin.pClearValues=native_begin.clear_values.data();
            api.begin(command,&begin,native_begin.contents);
        }
        api.pipeline(command,point,n ? call.pipeline : pipeline->pipeline);
        if(!compute) {
            (void)fixed.raster.record(command,api.raster);
            for(const auto& v:fixed.vertices) api.vertices(command,v.binding,1,&v.slice.buffer,&v.slice.offset);
        }
        if(!n && read.static_set.set) api.descriptors(command,point,layout,0,1,&read.static_set.set,0,nullptr);
        for(const auto& set:sets[n]) {
            if(!n && read.static_set.set) continue; // Already bound the shadow layout above.
            const auto& handle=n ? set.set : read.descriptor.set;
            const auto& offsets=n ? set.offsets : read.descriptor.dynamic_offsets;
            api.descriptors(command,point,fixed.layout,set.index,1,&handle,uint32_t(offsets.size()),offsets.data());
        }
        if(compute) {
            const auto& groups=*call.dispatch;
            api.dispatch(command,groups[0],groups[1],groups[2]);
        } else {
            const auto& a=*call.draw;
            if(!n && coverage_pool) api.begin_query(command,coverage_pool,0,VK_QUERY_CONTROL_PRECISE_BIT);
            api.draw(command,a.vertices,a.instances,a.first_vertex,a.first_instance);
            if(!n && coverage_pool) api.end_query(command,coverage_pool,0);
            api.end(command);
        }
    }
    // The late writer's native transition is in a different primary. Only
    // hand our own image back in color layout, after the preserved tail.
    const auto back=zone_barrier(command,image,sample_layout,color_layout,api.barrier);
    if(journal) {
        const auto resource=resources.image_slice(image,back.subresourceRange);
        if(!resource) return {};
        executed->barriers.push_back({executed->calls.back().order+1,VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,0,true,false,{},{},{},{{back,resource}}});
    }
    if(!m_owner->end_owned(command)) return {};
    m_mixed_recorded=true;
    // No group-submit admission yet: this must not authorize sealing the batch.
    return command;
} catch(...) {return {};}

VkCommandBuffer PrivateCameraPackedZone::begin_writer_secondary(const Eye& eye,const Scope& actual,
    uint32_t queue_family,const VkCommandBufferInheritanceInfo& native) noexcept try {
    const auto* instance=scope(eye,actual);
    constexpr size_t limit=128;
    if(!m_seeded || !instance || m_writer_children.size()>=limit) return {};
    const auto slot=size_t(instance-m_scopes.data());
    if(slot<m_next_writer) return {};
    const auto paired=inherit(eye,actual,native);
    if(!paired) return {};
    m_writer_children.reserve(m_writer_children.size()+1);
    const auto command=m_owner->begin_owned(eye.queue,queue_family,&*paired);
    if(command) m_writer_children.push_back({command,slot});
    return command;
} catch(...) {return {};}

std::optional<PrivateCameraPackedZone::WriterSet> PrivateCameraPackedZone::clone_pending_writer_set(
    const Eye& eye,const Resources& resources,const Resources::PendingWorldSecondary& native,
    size_t draw,uint32_t index,std::span<const PrivateCameraBufferBinding> replacements) noexcept try {
    const auto lock=resources.lock();
    if(eye!=m_eye || !native || native.queue()!=eye.queue || !scope(eye,native.scope()) ||
        !resources.pending_world_secondary_current(native)) return {};
    const auto set=resources.pending_world_set(native,draw,index);
    if(!set || replacements.empty() || replacements.size()>128) return {};
    for(const auto& b:replacements)
        if(!b.shared || b.shared.buffer()!=b.buffer || b.shared.size()!=b.range) return {};
    for(const auto& access:native.draws()[draw].buffers)
        if(access.set==index && access.camera_role && access.update_after_bind &&
            access.descriptor_generation!=set->generation) return {};
    WriterSet out;
    const auto cached=std::find_if(m_writer_descriptors.begin(),m_writer_descriptors.end(),[&](const auto& item) {
        const auto& old=item.source;
        return old.set==set->set && old.layout_generation==set->layout_generation &&
            old.pipeline_layout==set->pipeline_layout && old.pipeline_layout_generation==set->pipeline_layout_generation &&
            old.allocation_generation==set->allocation_generation && old.binding_generation==set->binding_generation &&
            old.generation==set->generation && old.index==set->index && m_owner->owns_draw_descriptor(item.descriptor,set->set,
            set->layout,set->offsets,replacements);
    });
    if(cached!=m_writer_descriptors.end()) out.m_descriptor=cached->descriptor;
    else {
        if(m_writer_descriptors.size()>=256 || m_owner->clone_buffers(set->set,set->layout,set->bindings,
            set->initialized,set->offsets,replacements,set->pool_flags,out.m_descriptor)!=VK_SUCCESS) return {};
        m_writer_descriptors.push_back({*set,out.m_descriptor});
    }
    out.m_eye=eye;out.m_submit=native.submit();out.m_execution=native.first()+draw;
    out.m_generation=set->generation;out.m_allocation=set->allocation_generation;out.m_index=index;
    return out;
} catch(...) {return {};}

bool PrivateCameraPackedZone::bind_pending_world(const Eye& eye,const Resources& resources,
    const Resources::Submission& submit,uint32_t batch,uint32_t slot,std::vector<std::vector<WriterDraw>>& draws,
    const WorldBindingResolver& resolve) noexcept try {
    const auto lock=resources.lock();
    if(eye!=m_eye || eye.queue!=submit.queue || !resolve || m_execution_failed || m_pending_primary) return false;
    const auto source=resources.pending_world_primary(submit,batch,slot);
    if(!source || source->children.size()!=draws.size() || draws.empty()) return false;
    auto planned=draws;
    // Resolve the complete pass before creating any descriptor clones.
    for(size_t c{};c<planned.size();++c) {
        const auto& child=source->children[c];
        if(!scope(eye,child.scope()) || child.draws().size()!=planned[c].size()) return false;
        for(size_t n{};n<planned[c].size();++n) {
            const auto& call=child.draws()[n];auto& write=planned[c][n];
            if(!write.pipeline || write.execution!=child.first()+n || !write.buffers.empty() ||
                !write.modified_sets.empty() || write.generated || !call.draw_bindings ||
                !call.image_bindings_complete || !call.buffer_bindings_complete) return false;
            for(const auto& b:call.buffers) if(b.camera_role) {
                if(!b.read_only || !b.range) return false;
                if(b.update_after_bind) {
                    const auto set=resources.pending_world_set(child,n,b.set);
                    if(!set || set->set!=b.descriptor_set || set->generation!=b.descriptor_generation ||
                        set->binding_generation!=b.binding_generation) return false;
                }
                const auto replacement=resolve(child,n,b);
                if(!replacement || !replacement->buffer || replacement->buffer.size()!=b.range ||
                    replacement->buffer.buffer()==b.buffer) return false;
                if(*b.camera_role==QuanticCameraBufferRole::GeneratedMatrices) {
                    if(write.generated || !replacement->generated ||
                        replacement->generated->transaction!=eye.camera.transaction ||
                        replacement->generated->output.buffer!=replacement->buffer.buffer() ||
                        replacement->generated->output.offset || replacement->generated->output.size!=b.range)
                        return false;
                    write.generated=replacement->generated;
                } else if(replacement->generated) return false;
                write.buffers.push_back({b.set,{b.buffer,b.allocation,b.buffer_generation,b.allocation_generation,
                    b.offset,b.range,b.allocation_offset},{b.binding,b.element,replacement->buffer.buffer(),b.range,replacement->buffer}});
            }
            if(write.buffers.empty() || write.buffers.size()>128) return false;
        }
    }
    for(size_t c{};c<planned.size();++c) {
        const auto& child=source->children[c];
        for(size_t n{};n<planned[c].size();++n) {
            auto& write=planned[c][n];
            std::map<uint32_t,std::vector<PrivateCameraBufferBinding>> sets;
            for(const auto& b:write.buffers) sets[b.set].push_back(b.replacement);
            for(const auto& [set,bindings]:sets) {
                auto clone=clone_pending_writer_set(eye,resources,child,n,set,bindings);
                if(!clone) return false;
                write.modified_sets.push_back(std::move(*clone));
            }
        }
    }
    draws=std::move(planned);
    return true;
} catch(...) {return false;}

VkCommandBuffer PrivateCameraPackedZone::record_pending_writer_secondary(const Eye& eye,Resources& resources,
    const Resources::PendingWorldSecondary& native,std::span<const WriterDraw> routes,const DrawCommands& api,
    Resources::CameraRecording* executed) noexcept try {
    const auto lock=resources.lock();
    const auto key=std::pair(native.submit(),native.first());
    if(eye!=m_eye || !native || native.queue()!=eye.queue || !api.pipeline || !api.descriptors ||
        routes.empty() || routes.size()!=native.draws().size() || !resources.pending_world_secondary_current(native) ||
        std::find(m_replayed_secondaries.begin(),m_replayed_secondaries.end(),key)!=m_replayed_secondaries.end()) return {};
    const auto* instance=scope(eye,native.scope());
    if(!m_seeded || !instance) return {};
    using Kind=Resources::ShaderCommand;
    using Draw=Resources::RecordedCameraCommand;
    struct Prepared {
        PrivateCameraSharedPipeline::Allocation pipeline;
        std::vector<ReplaySet> sets;
    };
    if(executed && !(executed->generation=resources.next())) return {};
    std::vector<Prepared> prepared;prepared.reserve(routes.size());
    std::vector<std::shared_ptr<PrivateCameraGpuBatch>> caches;
    for(size_t n{};n<routes.size();++n) {
        const auto& route=routes[n];
        const auto& draw=native.draws()[n];
        const auto& writer=route.pipeline;
        const auto& fixed=*draw.draw_bindings;
        const auto pipeline=writer.m_pipeline.allocation();
        if(route.execution!=native.first()+n || !writer.m_cache || !pipeline ||
            pipeline->device!=m_owner->m_api.device || pipeline->layout!=fixed.layout ||
            pipeline->bind_point!=VK_PIPELINE_BIND_POINT_GRAPHICS ||
            writer.m_native!=draw.pipeline || writer.m_generation!=draw.pipeline_generation ||
            writer.m_template.pass!=instance->paired_template.pass ||
            writer.m_template.generation!=instance->paired_template.generation ||
            !draw.buffer_bindings_complete || !draw.image_bindings_complete ||
            route.buffers.empty() || route.buffers.size()>128 || route.modified_sets.size()>fixed.sets.size() ||
            !fixed.raster.ready(api.raster) || (!fixed.vertices.empty() && !api.vertices) ||
            (fixed.index && !api.index)) return {};
        if(draw.kind==Kind::Draw) {
            if(!api.draw || !draw.draw || fixed.index) return {};
        } else if(draw.kind==Kind::DrawIndexed) {
            if(!api.indexed || !fixed.index || !draw.indexed || !std::holds_alternative<Draw::IndexedArguments>(*draw.indexed))
                return {};
        } else if(draw.kind==Kind::DrawIndexedIndirect) {
            if(!api.indirect || !fixed.index || !draw.indexed ||
                !std::holds_alternative<Draw::IndexedIndirectSource>(*draw.indexed)) return {};
        } else return {};

        // Require the exact eye buffer for every reflected camera operand.
        // Read-only material descriptors may remain native when immutable;
        // mutable material sets need the eye descriptor owner's lease.
        size_t camera_buffers{};
        for(const auto& access:draw.buffers) if(access.camera_role) {
            ++camera_buffers;
            const Resources::BufferSlice original{access.buffer,access.allocation,access.buffer_generation,
                access.allocation_generation,access.offset,access.range,access.allocation_offset};
            if(!access.read_only || std::count_if(route.buffers.begin(),route.buffers.end(),[&](const auto& b) {
                return b.set==access.set && b.original==original && b.replacement.binding==access.binding &&
                    b.replacement.element==access.element && b.replacement.range==original.size;
            })!=1) return {};
        }
        if(camera_buffers!=route.buffers.size()) return {};
        Prepared next{*pipeline};
        size_t modified{};
        for(const auto& binding:fixed.sets) {
            const auto set=resources.pending_world_set(native,n,binding.index);
            if(!set) return {};
            std::vector<PrivateCameraBufferBinding> replacements;
            for(const auto& b:route.buffers) if(b.set==binding.index) replacements.push_back(b.replacement);
            const auto match=[&](const auto& s){return s.m_index==binding.index;};
            if(const auto private_set=std::find_if(route.modified_sets.begin(),route.modified_sets.end(),match);
                private_set!=route.modified_sets.end()) {
                if(std::count_if(route.modified_sets.begin(),route.modified_sets.end(),match)!=1 ||
                    private_set->m_eye!=eye || private_set->m_submit!=native.submit() ||
                    private_set->m_execution!=route.execution || private_set->m_generation!=set->generation ||
                    private_set->m_allocation!=set->allocation_generation ||
                    !m_owner->owns_draw_descriptor(private_set->m_descriptor,set->set,set->layout,set->offsets,replacements))
                    return {};
                if(executed) {
                    // This clone freezes the whole actual set, not just the
                    // camera members. An old UAB material entry is not the
                    // material copied by clone_buffers at this submit.
                    const auto stale=[&](const auto& access) {
                        return access.set==binding.index && access.descriptor_generation!=set->generation;
                    };
                    if(!draw.images || std::any_of(draw.buffers.begin(),draw.buffers.end(),stale) ||
                        std::any_of(draw.images->begin(),draw.images->end(),stale)) return {};
                }
                next.sets.push_back({binding.index,private_set->m_descriptor.set,private_set->m_descriptor.dynamic_offsets});
                ++modified;
            } else {
                if(!replacements.empty() || !resources.descriptor_current(*set)) return {};
                next.sets.push_back({binding.index,set->set,set->offsets});
            }
        }
        if(modified!=route.modified_sets.size()) return {};
        if(executed) {
            auto journal=draw;
            journal.order=n+1;
            journal.render_scope.reset();
            journal.inside_render_pass=true;
            if(!journal_draw(resources,journal,pipeline->pipeline,pipeline->generation,pipeline->layout,next.sets,route.buffers))
                return {};
            journal.packed_generated_read=route.generated;
            executed->calls.push_back(std::move(journal));
        }
        prepared.push_back(std::move(next));
        if(std::find(m_writer_caches.begin(),m_writer_caches.end(),writer.m_cache)==m_writer_caches.end() &&
            std::find(caches.begin(),caches.end(),writer.m_cache)==caches.end()) caches.push_back(writer.m_cache);
    }
    if(caches.size()+m_writer_caches.size()>128) return {};
    m_writer_caches.reserve(m_writer_caches.size()+caches.size());
    m_replayed_secondaries.reserve(m_replayed_secondaries.size()+1);
    // Before this point there are no Vulkan commands from this secondary.
    // Once a driver end error occurs the batch cannot seal or submit.
    const auto command=begin_writer_secondary(eye,native.scope(),native.family(),native.inheritance());
    if(!command) return {};
    constexpr auto graphics=VK_PIPELINE_BIND_POINT_GRAPHICS;
    for(size_t n{};n<prepared.size();++n) {
        const auto& d=native.draws()[n];const auto& fixed=*d.draw_bindings;
        const auto& p=prepared[n];
        api.pipeline(command,graphics,p.pipeline.pipeline);
        (void)fixed.raster.record(command,api.raster);
        for(const auto& set:p.sets) api.descriptors(command,graphics,p.pipeline.layout,set.index,1,&set.set,
            uint32_t(set.offsets.size()),set.offsets.data());
        for(const auto& v:fixed.vertices) api.vertices(command,v.binding,1,&v.slice.buffer,&v.slice.offset);
        if(fixed.index) api.index(command,fixed.index->slice.buffer,fixed.index->slice.offset,fixed.index->type);
        if(d.kind==Kind::Draw) {
            const auto& a=*d.draw;
            api.draw(command,a.vertices,a.instances,a.first_vertex,a.first_instance);
        } else if(d.kind==Kind::DrawIndexed) {
            const auto& a=std::get<Draw::IndexedArguments>(*d.indexed);
            api.indexed(command,a.indices,a.instances,a.first_index,a.vertex_offset,a.first_instance);
        } else {
            const auto& a=std::get<Draw::IndexedIndirectSource>(*d.indexed);
            api.indirect(command,a.arguments.buffer,a.arguments.offset,a.count,a.stride);
        }
    }
    if(!m_owner->end_owned(command)) return {};
    m_writer_caches.insert(m_writer_caches.end(),caches.begin(),caches.end());
    m_replayed_secondaries.push_back(key);
    return command;
} catch(...) {return {};}

bool PrivateCameraPackedZone::record_writer_pass(const Eye& eye,const Scope& actual,VkCommandBuffer primary,
    const VkRenderPassBeginInfo& native,std::span<const VkCommandBuffer> children,const WriterCommands& api,
    VkImageMemoryBarrier* emitted) {
    const auto* instance=scope(eye,actual);
    if(!instance || m_next_writer!=size_t(instance-m_scopes.data()) || (m_next_writer==2 && !m_reflected) ||
        (!m_live_slots && m_world && m_world!=primary) || !m_owner->owns_command(primary,VK_COMMAND_BUFFER_LEVEL_PRIMARY,false) ||
        !api.begin || !api.execute || !api.end || !api.barrier ||
        children.empty() || children.size()>m_writer_children.size()) return false;
    const auto start=begin(eye,actual,native);
    if(!start) return false;
    size_t n{};
    // Keep journal order and require every owned child of this exact pass.
    // A swapped, repeated or unfinished recording cannot enter the primary.
    for(const auto& child:m_writer_children) if(child.slot==m_next_writer) {
        if(n>=children.size() || children[n++]!=child.command ||
            !m_owner->owns_command(child.command,VK_COMMAND_BUFFER_LEVEL_SECONDARY,true)) return false;
    }
    const auto image=m_image.image();
    if(!image || n!=children.size()) return false;
    if(m_next_writer==1) {
        const auto barrier=zone_barrier(primary,image,color_layout,color_layout,api.barrier);
        if(emitted) *emitted=barrier;
    }
    api.begin(primary,&*start,VK_SUBPASS_CONTENTS_SECONDARY_COMMAND_BUFFERS);
    api.execute(primary,uint32_t(children.size()),children.data());
    api.end(primary);
    m_world=primary;
    ++m_next_writer;
    if(m_next_writer==m_scopes.size()) m_owner->m_packed_closed=true;
    return true;
}

std::optional<PrivateCameraPackedZone::SubmitSlot> PrivateCameraPackedZone::record_submit_world(
    const Eye& eye,Resources& resources,const Resources::Submission& submit,uint32_t batch,uint32_t slot,
    std::span<const std::vector<WriterDraw>> routes,const SubmitCommands& api) noexcept try {
    const auto lock=resources.lock();
    if(eye!=m_eye || m_execution_failed || m_pending_primary || submit.queue!=eye.queue || submit.sequence<=m_last_slot_submit ||
        m_next_writer>=m_scopes.size() || (m_seeded && !m_live_slots) || (m_next_writer==2 && !m_reflected) ||
        !api.writer.begin || !api.writer.execute || !api.writer.end || !api.writer.barrier || (!m_seeded && !api.clear)) return {};
    const auto source=resources.pending_world_primary(submit,batch,slot);
    if(!source || source->children.empty() || source->children.size()!=routes.size()) return {};
    const auto& original=*source->recording;
    const auto& open=original.render_passes.front();
    const auto* instance=scope(eye,*open.after);
    if(!instance || open.contents!=VK_SUBPASS_CONTENTS_SECONDARY_COMMAND_BUFFERS ||
        size_t(instance-m_scopes.data())!=m_next_writer) return {};

    struct Prefix {
        std::vector<VkImageMemoryBarrier> images;
        std::vector<VkBufferMemoryBarrier> buffers;
    };
    std::vector<Prefix> prefix(original.barriers.size());
    uint64_t previous{};
    for(size_t n{};n<prefix.size();++n) {
        const auto& barrier=original.barriers[n];
        if(barrier.order<=previous || !barrier.source_stages || !barrier.destination_stages ||
            std::any_of(barrier.memory.begin(),barrier.memory.end(),[](const auto& m){return m.pNext!=nullptr;})) return {};
        previous=barrier.order;
        for(const auto& b:barrier.buffers) {
            const auto& d=b.declaration;
            const auto current=resources.buffer_slice(d.buffer,d.offset,d.size);
            if(d.pNext || !current || !b.resource || *current!=*b.resource) return {};
            prefix[n].buffers.push_back(d);
        }
        for(const auto& i:barrier.images) {
            const auto& d=i.declaration;
            const auto current=resources.image_slice(d.image,d.subresourceRange);
            if(d.pNext || !current || !i.resource || !same_storage(*current,*i.resource) || d.image==m_image.image())
                return {};
            prefix[n].images.push_back(d);
        }
    }
    for(const auto& c:source->children)
        if(!resources.pending_world_secondary_current(c)) return {};
    if(!resources.observe_private(m_image)) return {};
    const auto packed=resources.image_slice(m_image.view());
    if(!packed) return {};
    auto executed=std::make_shared<Resources::CameraRecording>();
    executed->generation=resources.next();
    auto active_scope=std::make_shared<Scope>(*open.after);
    active_scope->render_pass=instance->replacement.pass;
    active_scope->framebuffer=instance->replacement.framebuffer;
    active_scope->render_pass_generation=resources.next();active_scope->framebuffer_generation=resources.next();
    if(!executed->generation || !active_scope->framebuffer_generation || resources.m_failed) return {};
    const auto attached=std::find_if(active_scope->attachments.begin(),active_scope->attachments.end(),[&](const auto& a) {
        return a.roles==Resources::Color && same_storage(a.image,m_zone);
    });
    if(attached==active_scope->attachments.end() || std::count_if(active_scope->attachments.begin(),active_scope->attachments.end(),
        [&](const auto& a){return same_storage(a.image,m_zone);})!=1) return {};
    attached->description.format=packed->format;attached->image=*packed;
    const auto primary=m_owner->begin_owned(eye.queue,submit.family);
    if(!primary) return {};
    // From this point a failed construction cannot leave a usable prefix.
    m_execution_failed=true;
    m_live_slots=true;
    uint64_t event{};
    const auto add_barrier=[&](const VkImageMemoryBarrier& barrier,VkPipelineStageFlags from,VkPipelineStageFlags to) {
        auto image=*packed;
        image.view={};image.view_generation={};image.format=image.storage_format;
        executed->barriers.push_back({++event,from,to,0,true,false,{},{},{},{{barrier,image}}});
    };
    if(!m_seeded) {
        PrivateCameraGpuBatch::ZoneSeed seed;
        if(m_next_writer || !m_owner->clear_scene_zone_mask(primary,eye.queue,m_image,api.writer.barrier,api.clear,&seed)) return {};
        add_barrier(seed.to_clear,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT);
        Resources::ImageMutation clear;
        clear.order=++event;clear.kind=Resources::ImageMutation::Kind::ClearColor;
        clear.destination=seed.to_clear.image;clear.layout=seed.to_clear.newLayout;clear.resources_complete=true;
        clear.ranges={seed.to_clear.subresourceRange};clear.clear.color=seed.value;
        auto target=*packed;target.view={};target.view_generation={};target.format=target.storage_format;
        clear.images={target};executed->image_mutations.push_back(std::move(clear));
        add_barrier(seed.to_color,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
        m_seeded=true;
    }
    std::vector<VkCommandBuffer> children;
    children.reserve(routes.size());
    for(size_t n{};n<routes.size();++n) {
        auto journal=std::make_shared<Resources::CameraRecording>();
        const auto child=record_pending_writer_secondary(eye,resources,source->children[n],routes[n],api.draw,journal.get());
        if(!child) return {};
        executed->executions.push_back({0,child,journal->generation,true,nullptr,active_scope,std::move(journal)});
        children.push_back(child);
    }
    for(size_t n{};n<prefix.size();++n) {
        const auto& b=original.barriers[n];const auto& p=prefix[n];
        api.writer.barrier(primary,b.source_stages,b.destination_stages,b.flags,
            uint32_t(b.memory.size()),b.memory.data(),uint32_t(p.buffers.size()),p.buffers.data(),
            uint32_t(p.images.size()),p.images.data());
        auto journal=b;journal.order=++event;executed->barriers.push_back(std::move(journal));
    }
    VkRenderPassBeginInfo info{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    info.renderPass=open.after->render_pass;info.framebuffer=open.after->framebuffer;info.renderArea=open.after->area;
    info.clearValueCount=uint32_t(open.clear_values.size());info.pClearValues=open.clear_values.data();
    VkImageMemoryBarrier middle{};
    if(!record_writer_pass(eye,*open.after,primary,info,children,api.writer,&middle) || !m_owner->end_owned(primary)) return {};
    if(middle.image) add_barrier(middle,VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
    auto begin=open;begin.after=active_scope;begin.order=++event;executed->render_passes.push_back(std::move(begin));
    for(auto& child:executed->executions) child.order=++event;
    auto end=original.render_passes.back();end.before=active_scope;end.order=++event;executed->render_passes.push_back(std::move(end));
    SubmitSlot result;result.m_owner=this;result.m_eye=eye;result.m_submit=submit.sequence;result.m_batch=batch;
    result.m_slot=slot;result.m_native=source->original;result.m_replacement=primary;
    result.m_executed=std::move(executed);
    m_pending_primary=primary;m_execution_failed=false;
    return result;
} catch(...) {return {};}

std::optional<PrivateCameraPackedZone::SubmitSlot> PrivateCameraPackedZone::record_submit_reflection(
    const Eye& eye,Resources& resources,const Resources::Submission& submit,uint32_t batch,uint32_t slot,
    std::span<const uint32_t> replacement,std::span<const EyeBuffer> uniforms,std::span<const EyeBuffer> auxiliary,
    const SubmitCommands& api) noexcept try {
    const auto lock=resources.lock();
    if(eye!=m_eye || m_execution_failed || !m_live_slots || m_pending_primary || m_next_writer!=2 ||
        !m_last_slot_submit || submit.queue!=eye.queue || submit.sequence<=m_last_slot_submit) return {};
    const auto source=resources.pending_reflection_primary(submit,batch,slot);
    if(!source) return {};
    m_execution_failed=true;
    const AuxiliaryUniforms tail{eye,auxiliary};
    if(!prepare_pending_reflection(eye,resources,*source,replacement,uniforms)) return {};
    auto executed=std::make_shared<Resources::CameraRecording>();
    const auto primary=record_pending_reflection_primary(eye,resources,*source,api.reflection,&tail,executed.get());
    if(!primary) return {};
    SubmitSlot result;result.m_owner=this;result.m_eye=eye;result.m_submit=submit.sequence;result.m_batch=batch;
    result.m_slot=slot;result.m_native=source->original();result.m_replacement=primary;
    result.m_executed=std::move(executed);
    m_pending_primary=primary;m_execution_failed=false;
    return result;
} catch(...) {return {};}

bool PrivateCameraPackedZone::submit_slot_current(const SubmitSlot& slot) const noexcept {
    return m_live_slots && !m_execution_failed && slot.m_owner==this && slot.m_eye==m_eye && slot.m_submit>m_last_slot_submit &&
        m_pending_primary && slot.m_executed && slot.m_replacement==m_pending_primary && slot.m_replacement!=slot.m_native &&
        m_owner->descriptors_current() && m_owner->owns_command(slot.m_replacement,VK_COMMAND_BUFFER_LEVEL_PRIMARY,true);
}

bool PrivateCameraPackedZone::commit_submit_slot(const SubmitSlot& slot) noexcept {
    if(!submit_slot_current(slot)) return false;
    m_last_slot_submit=slot.m_submit;m_pending_primary={};
    m_owner->m_owned_attempted=true;
    if(m_mixed_recorded) {
        m_reflected=true;
        if(!slot.m_executed->calls.empty())
            m_owner->accept_reflection_query(slot.m_replacement,slot.m_executed->calls.front().reflection_coverage);
    }
    return true;
}

const PrivateCameraPackedZone::Instance* PrivateCameraPackedZone::scope(const Eye& eye,const Scope& actual) const noexcept {
    if(eye!=m_eye) return nullptr;
    for(const auto& s:m_scopes)
        if(s.native_pass==actual.render_pass && s.native_fb==actual.framebuffer &&
            s.native_pass_generation==actual.render_pass_generation && s.native_fb_generation==actual.framebuffer_generation &&
            actual.single_subpass && !actual.subpass && !actual.area.offset.x && !actual.area.offset.y &&
            actual.area.extent.width==m_zone.extent.width && actual.area.extent.height==m_zone.extent.height &&
            m_owner->owns_render_scope(s.replacement) && s.template_owner &&
            s.template_owner->owns_render_scope(s.paired_template)) return &s;
    return nullptr;
}

std::optional<VkRenderPassBeginInfo> PrivateCameraPackedZone::begin(const Eye& eye,const Scope& actual,
    const VkRenderPassBeginInfo& native) const {
    const auto* paired=scope(eye,actual);
    if(!m_seeded || !paired || native.sType!=VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO || native.pNext ||
        native.renderPass!=actual.render_pass || native.framebuffer!=actual.framebuffer ||
        native.renderArea.offset.x || native.renderArea.offset.y ||
        native.renderArea.extent.width!=actual.area.extent.width || native.renderArea.extent.height!=actual.area.extent.height ||
        (native.clearValueCount && !native.pClearValues))
        return {};
    auto result=native;result.renderPass=paired->replacement.pass;result.framebuffer=paired->replacement.framebuffer;
    return result;
}

std::optional<VkCommandBufferInheritanceInfo> PrivateCameraPackedZone::inherit(const Eye& eye,const Scope& actual,
    const VkCommandBufferInheritanceInfo& native) const {
    const auto* paired=scope(eye,actual);
    if(!paired || native.sType!=VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO || native.pNext ||
        native.subpass || !supported_query_inheritance(native) ||
        (native.renderPass!=paired->native_pass && native.renderPass!=paired->native_template) ||
        (native.framebuffer && native.framebuffer!=paired->native_fb)) return {};
    auto result=native;result.renderPass=paired->replacement.pass;
    if(result.framebuffer) result.framebuffer=paired->replacement.framebuffer;
    return result;
}
} // namespace detroitvr
