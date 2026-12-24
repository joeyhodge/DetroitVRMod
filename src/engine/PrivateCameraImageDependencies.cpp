#include "PrivateCameraImageDependencies.hpp"
#include "common/PrivateReflectionProbeOwnership.hpp"
#include "PrivateSceneZoneScope.hpp"
#include "PrivateCameraAoNoise.hpp"
#include "PrivateDepthFootprint.hpp"
#include "PrivateOcclusionFootprint.hpp"
#include "StockTextureUpload.hpp"
#include "common/QuanticSceneColorCoverage.hpp"

#include <algorithm>
#include <cstring>
#include <iterator>

namespace detroitvr {
namespace {
using R=PrivateCameraResources;
using Op=PrivateCameraImageLineage::Operation;
constexpr VkPipelineStageFlags graphics=VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT|VK_PIPELINE_STAGE_VERTEX_INPUT_BIT|
    VK_PIPELINE_STAGE_VERTEX_SHADER_BIT|VK_PIPELINE_STAGE_TESSELLATION_CONTROL_SHADER_BIT|
    VK_PIPELINE_STAGE_TESSELLATION_EVALUATION_SHADER_BIT|VK_PIPELINE_STAGE_GEOMETRY_SHADER_BIT|
    VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT|VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT|
    VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT|VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
constexpr VkPipelineStageFlags work=graphics|VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT|VK_PIPELINE_STAGE_TRANSFER_BIT;
constexpr VkAccessFlags reads=VK_ACCESS_INDIRECT_COMMAND_READ_BIT|VK_ACCESS_INDEX_READ_BIT|VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT|
    VK_ACCESS_UNIFORM_READ_BIT|VK_ACCESS_INPUT_ATTACHMENT_READ_BIT|VK_ACCESS_SHADER_READ_BIT|
    VK_ACCESS_COLOR_ATTACHMENT_READ_BIT|VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT|VK_ACCESS_TRANSFER_READ_BIT|VK_ACCESS_HOST_READ_BIT;
constexpr VkAccessFlags writes=VK_ACCESS_SHADER_WRITE_BIT|VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT|
    VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT|VK_ACCESS_TRANSFER_WRITE_BIT|VK_ACCESS_HOST_WRITE_BIT;
bool raw_depth(const R::ImageSlice& i) {
    return !i.swapchain && i.format==i.storage_format && (i.subresource.aspectMask&VK_IMAGE_ASPECT_DEPTH_BIT) &&
        (i.storage_format==VK_FORMAT_D32_SFLOAT ? i.subresource.aspectMask==VK_IMAGE_ASPECT_DEPTH_BIT :
            i.storage_format==VK_FORMAT_D32_SFLOAT_S8_UINT &&
            !(i.subresource.aspectMask&~(VK_IMAGE_ASPECT_DEPTH_BIT|VK_IMAGE_ASPECT_STENCIL_BIT)));
}
R::ImageSlice depth_plane(R::ImageSlice i) {
    if(raw_depth(i)) i.subresource.aspectMask=VK_IMAGE_ASPECT_DEPTH_BIT;
    return i;
}
VkPipelineStageFlags stages(VkPipelineStageFlags mask) {
    if(mask&VK_PIPELINE_STAGE_ALL_COMMANDS_BIT) mask|=work;
    if(mask&VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT) mask|=graphics;
    return mask;
}
VkAccessFlags accesses(VkAccessFlags mask) {
    if(mask&VK_ACCESS_MEMORY_READ_BIT) mask|=reads;
    if(mask&VK_ACCESS_MEMORY_WRITE_BIT) mask|=writes;
    return mask;
}
VkPipelineStageFlags shader_stages(VkShaderStageFlags mask) {
    VkPipelineStageFlags result{};
    if(mask&VK_SHADER_STAGE_VERTEX_BIT) result|=VK_PIPELINE_STAGE_VERTEX_SHADER_BIT;
    if(mask&VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT) result|=VK_PIPELINE_STAGE_TESSELLATION_CONTROL_SHADER_BIT;
    if(mask&VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT) result|=VK_PIPELINE_STAGE_TESSELLATION_EVALUATION_SHADER_BIT;
    if(mask&VK_SHADER_STAGE_GEOMETRY_BIT) result|=VK_PIPELINE_STAGE_GEOMETRY_SHADER_BIT;
    if(mask&VK_SHADER_STAGE_FRAGMENT_BIT) result|=VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    if(mask&VK_SHADER_STAGE_COMPUTE_BIT) result|=VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
    return result;
}
bool before(const Op& a,const Op& b) {
    return a.queue && a.queue==b.queue && a.submit && (a.submit<b.submit ||
        (a.submit==b.submit && a.execution && a.execution<b.execution));
}
bool covered(const R::SubmitBatch::Position& source,const R::SubmitBatch::Position& signal) {
    return source.queue && source.submit && source.queue==signal.queue && source.family==signal.family &&
        (source.submit<signal.submit || (source.submit==signal.submit && source.batch<=signal.batch));
}
using PrivateSceneZoneScope::overlap;
using PrivateSceneZoneScope::full_area;
using PrivateSceneZoneScope::scene_zone_format;
using PrivateSceneZoneScope::walking_load_scope;
VkDeviceSize inclusive_memory_end(VkDeviceSize offset,VkDeviceSize size) noexcept {
    return offset+std::min(size ? size-1 : 0,UINT64_MAX-offset);
}
using ZoneSite=PrivateCameraImageDependencies::Report::SceneZoneAccess::Site;
std::optional<std::pair<ZoneSite,uint32_t>> scene_zone_slot(const R::RenderPassScope& scope,bool walking) {
    const auto candidate=PrivateSceneZoneScope::attachment_index(scope,walking);
    if(!candidate) return {};
    return std::pair{walking ? ZoneSite::WorldLoad :
        *candidate==5 ? ZoneSite::BeforeReflectionLoad : ZoneSite::AfterReflectionLoad,*candidate};
}
bool origin(VkOffset3D o) {return !o.x && !o.y && !o.z;}
bool extent(VkExtent3D a,VkExtent3D b) {return a.width==b.width && a.height==b.height && a.depth==b.depth;}
bool full_blit(const VkOffset3D (&o)[2],VkExtent3D e) {
    const auto axis=[](int32_t a,int32_t b,uint32_t n){return (a==0 && b>=0 && uint32_t(b)==n)||(b==0 && a>=0 && uint32_t(a)==n);};
    return axis(o[0].x,o[1].x,e.width) && axis(o[0].y,o[1].y,e.height) && axis(o[0].z,o[1].z,e.depth);
}
constexpr auto alpha_sample_stages=VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
bool pyramid_view(const R::ImageSlice& image) {
    const auto& r=image.subresource;
    const auto c=image.components;
    return !image.swapchain && image.format==VK_FORMAT_R32_SFLOAT && image.storage_format==image.format &&
        image.sharing==VK_SHARING_MODE_CONCURRENT && (image.usage&VK_IMAGE_USAGE_SAMPLED_BIT) &&
        (image.usage&VK_IMAGE_USAGE_STORAGE_BIT) && (image.usage&VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) &&
        image.samples==VK_SAMPLE_COUNT_1_BIT && image.extent.depth==1 &&
        r.aspectMask==VK_IMAGE_ASPECT_COLOR_BIT && !r.baseArrayLayer && r.layerCount==1 &&
        (c.r==VK_COMPONENT_SWIZZLE_IDENTITY || c.r==VK_COMPONENT_SWIZZLE_R);
}
bool recorded_compute_slot(const R::ShaderImageAccess& access,uint32_t slot,VkDescriptorType type,bool read) {
    return !access.set && access.binding==slot && !access.element && access.type==type && access.read_only==read &&
        !access.update_after_bind && access.stages==VK_SHADER_STAGE_COMPUTE_BIT &&
        access.descriptor_set && access.descriptor_generation && access.binding_generation &&
        access.image.view && access.image.view_generation;
}
bool submitted_packed_command(const R::Submission& submit,const R::Submission::Execution& e) {
    const auto& r=submit.replacement;
    return submit.legacy_sync && r && r->lifetime_tracked && r->camera.eye_state.valid() &&
        r->actual==e.command && r->actual==e.primary && r->actual!=r->original &&
        r->batch==e.batch && r->slot==e.primary_index && !e.inherited_scope;
}
bool same_recording(const Op& earlier,const Op& later) {
    return before(earlier,later) && earlier.submit==later.submit &&
        earlier.command==later.command && earlier.recording==later.recording;
}

bool identity_components(VkComponentMapping c) {
    return (c.r==VK_COMPONENT_SWIZZLE_IDENTITY || c.r==VK_COMPONENT_SWIZZLE_R) &&
        (c.g==VK_COMPONENT_SWIZZLE_IDENTITY || c.g==VK_COMPONENT_SWIZZLE_G) &&
        (c.b==VK_COMPONENT_SWIZZLE_IDENTITY || c.b==VK_COMPONENT_SWIZZLE_B) &&
        (c.a==VK_COMPONENT_SWIZZLE_IDENTITY || c.a==VK_COMPONENT_SWIZZLE_A);
}
bool ssr_fog_volume(const R::ImageSlice& i) {
    const auto& s=i.subresource;
    return i.dimension==VK_IMAGE_TYPE_3D && i.format==VK_FORMAT_R16G16B16A16_SFLOAT &&
        i.storage_format==i.format && i.image && i.image_generation && i.allocation && i.allocation_generation &&
        i.memory_size && i.memory_offset<=UINT64_MAX-i.memory_size && !i.swapchain && i.samples==VK_SAMPLE_COUNT_1_BIT &&
        i.extent.width==240 && i.extent.height==135 && i.extent.depth==64 &&
        s.aspectMask==VK_IMAGE_ASPECT_COLOR_BIT && !s.baseMipLevel && s.levelCount==1 &&
        !s.baseArrayLayer && s.layerCount==1 && identity_components(i.components);
}

std::optional<PrivateCameraSharedImage::Allocation> zone_backing(
    const R::ImageSlice& original,const PrivateCameraSharedImage& replacement,bool packed=false) {
    const auto image=replacement.allocation();
    if(!image || !scene_zone_format(original) || original.swapchain ||
        image->usage!=(packed ? PrivateCameraGpuBatch::scene_zone_mask_usage : PrivateCameraGpuBatch::scene_zone_usage) ||
        image->storage!=(packed ? PrivateCameraGpuBatch::scene_zone_mask_format : VK_FORMAT_R8_UNORM) ||
        image->sampled!=image->storage || image->image==original.image ||
        image->view==original.view || image->memory==original.allocation ||
        image->extent.width!=original.extent.width || image->extent.height!=original.extent.height ||
        !identity_components(original.components)) return {};
    return image;
}
}

VkFramebufferCreateInfo PrivateCameraImageDependencies::SceneZoneFramebuffer::create_info() const noexcept {
    VkFramebufferCreateInfo info{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    info.renderPass=render_pass;info.width=extent.width;info.height=extent.height;info.layers=1;
    info.attachmentCount=attachment_count;info.pAttachments=views.data();
    return info;
}

std::optional<VkCommandBufferInheritanceInfo> PrivateCameraImageDependencies::SceneZoneFramebuffer::inheritance(
    const VkCommandBufferInheritanceInfo& source,VkFramebuffer replacement) const noexcept {
    if(source.sType!=VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO || source.pNext || source.subpass ||
        !replacement || replacement==original || !render_pass || !original || source.renderPass!=render_pass ||
        (source.framebuffer && source.framebuffer!=original)) return {};
    auto result=source;
    if(result.framebuffer) result.framebuffer=replacement;
    return result;
}

std::optional<PrivateCameraImageDependencies::SceneZoneFramebuffer> PrivateCameraImageDependencies::scene_zone_framebuffer(
    const R::RenderPassScope& scope,const VkFramebufferCreateInfo& original,const R::ImageSlice& original_zone,
    const PrivateCameraSharedImage& replacement) {
    const auto slot=scene_zone_slot(scope,walking_load_scope(scope));
    if(!slot || !scope.framebuffer || !scope.render_pass || !scope.framebuffer_generation || !scope.render_pass_generation ||
        original.sType!=VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO || original.pNext || original.flags ||
        !original.pAttachments || original.renderPass!=scope.render_pass || original.layers!=1 ||
        original.width!=scope.area.extent.width || original.height!=scope.area.extent.height ||
        original.attachmentCount!=scope.attachments.size() || !supported(original_zone)) return {};
    const auto image=zone_backing(original_zone,replacement);
    if(!image) return {};
    SceneZoneFramebuffer result{scope.render_pass,scope.framebuffer,scope.render_pass_generation,
        scope.framebuffer_generation,scope.area.extent,original.attachmentCount,slot->second,{},slot->first};
    for(const auto& attachment:scope.attachments) {
        const auto& a=attachment.image;
        if(!a.view || !a.view_generation || original.pAttachments[attachment.index]!=a.view ||
            a.view==image->view || a.image==image->image || a.allocation==image->memory) return {};
        if(attachment.index==slot->second) {
            if(!same(a,original_zone) || attachment.layout!=VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL ||
                !scene_zone_format(a) || !identity_components(a.components)) return {};
            result.views[attachment.index]=image->view;
        } else {
            result.views[attachment.index]=a.view;
        }
    }
    return result;
}

std::optional<PrivateCameraImageBinding> PrivateCameraImageDependencies::scene_zone_sample(
    const R::RecordedCameraCommand& call,const R::ImageSlice& original_zone,const PrivateCameraSharedImage& replacement) {
    return scene_zone_sample_impl(call,original_zone,replacement,false);
}

std::optional<PrivateCameraImageBinding> PrivateCameraImageDependencies::packed_scene_zone_sample(
    const R::RecordedCameraCommand& call,const R::ImageSlice& original_zone,const PrivateCameraSharedImage& replacement) {
    return scene_zone_sample_impl(call,original_zone,replacement,true);
}

std::optional<PrivateCameraImageBinding> PrivateCameraImageDependencies::scene_zone_sample_impl(
    const R::RecordedCameraCommand& call,const R::ImageSlice& original_zone,const PrivateCameraSharedImage& replacement,bool packed) {
    const auto allocation=zone_backing(original_zone,replacement,packed);
    if(!call.scene_zone_reflection || !call.potential_work || !call.access_reflected || !call.image_bindings_complete ||
        call.kind==R::ShaderCommand::Dispatch || call.kind==R::ShaderCommand::DispatchIndirect || !call.pipeline ||
        !call.pipeline_generation || !call.images || !supported(original_zone) || !allocation || allocation->scene_zone_unknown)
        return {};
    const R::ShaderImageAccess* match{};
    for(const auto& a:*call.images) if(!a.set && a.binding==9 && !a.element) {
        if(match || !a.read_only || a.update_after_bind || a.stages!=VK_SHADER_STAGE_FRAGMENT_BIT ||
            a.type!=VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER || !a.sampler || !a.sampler_generation ||
            !a.descriptor_set || !a.descriptor_generation || !a.binding_generation ||
            a.layout!=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL || !a.image.view || !a.image.view_generation ||
            !same(a.image,original_zone) || !scene_zone_format(a.image) || !identity_components(a.image.components)) return {};
        match=&a;
    }
    if(!match) return {};
    return PrivateCameraImageBinding{9,0,replacement,match->sampler,match->layout};
}

bool PrivateCameraImageDependencies::supported(const R::ImageSlice& i) {
    const auto& s=i.subresource;
    return i.image && i.image_generation && i.storage_format!=VK_FORMAT_UNDEFINED && i.dimension==VK_IMAGE_TYPE_2D &&
        i.extent.width && i.extent.height && i.extent.depth==1 &&
        i.samples==VK_SAMPLE_COUNT_1_BIT && (s.aspectMask==VK_IMAGE_ASPECT_COLOR_BIT || raw_depth(i)) && !s.baseMipLevel &&
        s.levelCount==1 && !s.baseArrayLayer && s.layerCount==1 &&
        (i.swapchain ? i.swapchain_generation && i.swapchain_index!=UINT32_MAX :
            i.allocation && i.allocation_generation && i.memory_size && i.memory_offset<=UINT64_MAX-i.memory_size);
}
bool PrivateCameraImageDependencies::same(const R::ImageSlice& a,const R::ImageSlice& b) {
    return a.image==b.image && a.image_generation==b.image_generation && a.allocation==b.allocation &&
        a.allocation_generation==b.allocation_generation && a.memory_offset==b.memory_offset && a.memory_size==b.memory_size &&
        a.storage_format==b.storage_format && a.dimension==b.dimension && extent(a.extent,b.extent) &&
        a.swapchain==b.swapchain && a.swapchain_generation==b.swapchain_generation &&
        a.swapchain_index==b.swapchain_index && a.subresource.aspectMask==b.subresource.aspectMask &&
        a.subresource.baseMipLevel==b.subresource.baseMipLevel && a.subresource.levelCount==b.subresource.levelCount &&
        a.subresource.baseArrayLayer==b.subresource.baseArrayLayer && a.subresource.layerCount==b.subresource.layerCount;
}

std::optional<PrivateCameraImageDependencies::HbaoDepthInputs> PrivateCameraImageDependencies::hbao_depth_inputs(
    VkQueue graphics_queue,const R::ImageSlice& raw,const R::ImageSlice& pyramid) const {
    if(!graphics_queue || !m_previous_legacy_sync || !supported(raw) || !raw_depth(raw) ||
        raw.storage_format!=VK_FORMAT_D32_SFLOAT || !pyramid_view(pyramid) || pyramid.subresource.baseMipLevel ||
        pyramid.subresource.levelCount<2 || overlap(raw,pyramid)) return {};
    auto mip0=pyramid;mip0.subresource.levelCount=1;
    const auto f=m_images.find(raw.image), l=m_images.find(mip0.image);
    if(f==m_images.end() || l==m_images.end()) return {};
    const auto& full=f->second;
    const auto& low=l->second;
    if(!same(full.image,raw) || !same(low.image,mip0) || !full.write || !full.full_raw_depth ||
        !full.ao_depth_source || full.layout!=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL ||
        full.write->encoding!=Encoding::RawDepthCopy || !low.write || !low.ao_depth_source || !low.mip0_footprint ||
        low.layout!=VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL ||
        low.write->stages!=VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT ||
        low.write->accesses!=VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT ||
        full.write_position.queue!=graphics_queue || full.layout_position.queue!=graphics_queue ||
        low.write_position.queue!=graphics_queue || low.layout_position.queue!=graphics_queue ||
        low.ao_depth_source->source.version!=full.write->version ||
        low.ao_depth_source->source.operation!=full.write->operation ||
        !before(full.write->operation,low.ao_depth_source->operation) ||
        !before(low.ao_depth_source->operation,low.write->operation)) return {};
    return HbaoDepthInputs{*full.write,*low.write,*full.ao_depth_source,*low.ao_depth_source,*low.mip0_footprint};
}

bool PrivateCameraImageDependencies::occlusion_image(const R::ImageSlice& i) {
    constexpr auto usage=VK_IMAGE_USAGE_STORAGE_BIT|VK_IMAGE_USAGE_SAMPLED_BIT;
    return supported(i) && !i.swapchain && i.subresource.aspectMask==VK_IMAGE_ASPECT_COLOR_BIT &&
        i.format==VK_FORMAT_R8_UNORM && i.storage_format==i.format && (i.usage&usage)==usage &&
        i.sharing==VK_SHARING_MODE_CONCURRENT && i.concurrent_family_count>=2 &&
        i.concurrent_family_count<=i.concurrent_families.size();
}
void PrivateCameraImageDependencies::accept_waits(const R::Submission& submit,uint32_t batch) {
    if(!submit.legacy_sync) return;
    for(const auto& edge:submit.batches[batch].binary_waits) {
        if(!edge.semaphore || !edge.generation || !edge.signal.queue || !edge.signal.submit ||
            edge.signal.queue==submit.queue || edge.signal.submit>=submit.sequence ||
            edge.wait.queue!=submit.queue || edge.wait.submit!=submit.sequence ||
            edge.wait.family!=submit.family || edge.wait.batch!=batch) continue;
        const auto& def=submit.batches[batch];
        if(!m_alpha_textures.empty() && def.waits.size()==def.wait_stages.size()) {
            const auto it=std::ranges::find(def.waits,edge.semaphore);
            const auto scope=it==def.waits.end() ? 0u : stages(def.wait_stages[it-def.waits.begin()]);
            if(scope&(alpha_sample_stages|VK_PIPELINE_STAGE_TRANSFER_BIT)) {
                const auto previous=std::ranges::find_if(m_alpha_waits,[&](const auto& old) {
                    return old.stages==scope && old.edge.signal.queue==edge.signal.queue &&
                        old.edge.signal.family==edge.signal.family && old.edge.wait.queue==edge.wait.queue &&
                        old.edge.wait.family==edge.wait.family;
                });
                if(previous!=m_alpha_waits.end()) {
                    if(covered(previous->edge.signal,edge.signal)) *previous={edge,scope};
                } else if(m_alpha_waits.size()<64) m_alpha_waits.push_back({edge,scope});
            }
        }
        for(auto& [_,s]:m_images) {
            const bool low_store=s.write && pyramid_view(s.image) && s.layout==VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL &&
                s.write->stages==VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT &&
                s.write->accesses==VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT &&
                s.write->layout==VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            if((!s.occlusion && !s.full_raw_depth && !low_store && !s.noise) || s.image.sharing!=VK_SHARING_MODE_CONCURRENT ||
                s.image.concurrent_family_count<2 || s.image.concurrent_family_count>s.image.concurrent_families.size()) continue;
            const auto families=std::span(s.image.concurrent_families).first(s.image.concurrent_family_count);
            const auto has=[&](uint32_t family){return std::find(families.begin(),families.end(),family)!=families.end();};
            if(!has(edge.signal.family) || !has(submit.family)) continue;
            if(s.noise && s.noise->layout_ready.queue && s.layout==VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL &&
                covered(s.noise->upload_position,edge.signal) && covered(s.noise->layout_position,edge.signal))
                s.noise->handoff=edge;
            if(s.occlusion && covered(s.occlusion->position,edge.signal)) s.occlusion->handoff=edge;
            if((low_store || (s.full_raw_depth && s.layout==VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)) && s.write &&
                covered(s.write_position,edge.signal) && covered(s.layout_position,edge.signal))
                s.depth_wait=edge;
        }
    }
}
std::optional<PrivateCameraImageDependencies::Report::OcclusionLowDepth> PrivateCameraImageDependencies::downsample(
    const R::RecordedCameraCommand& call,const R::ShaderImageAccess& output,Op dispatch,
    const R::Submission::DownsampleUniform& uniform) const {
    if(!call.occlusion_downsample || call.kind!=R::ShaderCommand::Dispatch || !call.dispatch ||
        call.inside_render_pass || !call.redirections.empty() || call.images->size()!=2 ||
        !recorded_compute_slot(output,16,VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,false) ||
        output.layout!=VK_IMAGE_LAYOUT_GENERAL || !pyramid_view(output.image) ||
        output.image.subresource.baseMipLevel!=1 || output.image.subresource.levelCount!=1 ||
        call.buffers.size()!=1) return {};
    const auto& b=call.buffers.front();
    if(b.set || b.binding!=52 || b.element || !b.read_only || b.update_after_bind ||
        b.stages!=VK_SHADER_STAGE_COMPUTE_BIT || b.descriptor_set!=output.descriptor_set ||
        b.descriptor_generation!=output.descriptor_generation || b.binding_generation!=output.binding_generation ||
        !uniform.slice.buffer || !uniform.slice.allocation || !uniform.slice.buffer_generation ||
        !uniform.slice.allocation_generation || uniform.slice.size!=PrivateOcclusionFootprint::bytes ||
        uniform.slice!=R::BufferSlice{b.buffer,b.allocation,b.buffer_generation,b.allocation_generation,
            b.offset,b.range,b.allocation_offset} || b.allocation==output.image.allocation) return {};
    const auto input=std::find_if(call.images->begin(),call.images->end(),[](const auto& sample){
        return recorded_compute_slot(sample,0,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,true);
    });
    if(input==call.images->end() || input->layout!=VK_IMAGE_LAYOUT_GENERAL || !pyramid_view(input->image) ||
        input->image.subresource.baseMipLevel || input->image.subresource.levelCount<2 || !input->sampler ||
        !input->sampler_generation || !input->sampler_nearest_clamp || !input->sampler_lod_zero_and_one ||
        input->descriptor_set!=output.descriptor_set || input->descriptor_generation!=output.descriptor_generation ||
        input->binding_generation!=output.binding_generation) return {};
    const auto entry=m_images.find(output.image.image);
    if(entry==m_images.end() || !entry->second.pyramid || entry->second.layout!=VK_IMAGE_LAYOUT_GENERAL) return {};
    const auto& proof=*entry->second.pyramid;
    if(proof.mip1_dispatch.execution || !same_recording(proof.to_general,dispatch) ||
        proof.general_levels<input->image.subresource.levelCount) return {};
    auto mip0=input->image;
    mip0.subresource.levelCount=1; // OpImageGather reads the base level.
    const auto width=mip0.extent.width/2, height=mip0.extent.height/2;
    if(!width || !height || !same(mip0,proof.mip0.image) ||
        !extent(output.image.extent,{width,height,1}) ||
        !PrivateOcclusionFootprint::downsample(uniform.bytes,mip0.extent.width,mip0.extent.height,width,height,*call.dispatch)) return {};
    auto expected=mip0;
    expected.extent=output.image.extent;expected.subresource.baseMipLevel=1;
    if(!same(expected,output.image)) return {};
    auto result=proof;result.mip1_dispatch=dispatch;result.mip1=output;result.constants=uniform.slice;
    return result;
}
void PrivateCameraImageDependencies::occlusion_low_depth(const R::RecordedCameraCommand& call,Op dispatch,Report& report) {
    if(!call.occlusion_preparation || call.kind!=R::ShaderCommand::Dispatch ||
        !call.dispatch || !(*call.dispatch)[0] || !(*call.dispatch)[1] || (*call.dispatch)[2]!=1 ||
        call.inside_render_pass || !call.redirections.empty()) return;
    const auto matches=[](const auto& a){return !a.set && a.binding==2 && !a.element;};
    const auto input=std::find_if(call.images->begin(),call.images->end(),matches);
    if(input==call.images->end() || std::find_if(std::next(input),call.images->end(),matches)!=call.images->end() ||
        !recorded_compute_slot(*input,2,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,true) ||
        !pyramid_view(input->image) || input->image.subresource.baseMipLevel || input->image.subresource.levelCount<2 ||
        input->layout!=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL || !input->sampler || !input->sampler_generation ||
        !input->sampler_nearest_clamp || !input->sampler_lod_zero_and_one) return;
    const auto entry=m_images.find(input->image.image);
    if(entry==m_images.end() || !entry->second.pyramid || entry->second.layout!=input->layout) return;
    auto mip0=input->image;mip0.subresource.levelCount=1;
    const auto& proof=*entry->second.pyramid;
    if(!same(mip0,proof.mip0.image) || !same_recording(proof.to_sample,dispatch) ||
        proof.sampled_levels<input->image.subresource.levelCount || report.occlusion_low_depth.size()>=64)
        return;
    auto result=proof;result.descriptor=*input;result.consumer=dispatch;
    const auto full=std::find_if(report.occlusion_full_depth.begin(),report.occlusion_full_depth.end(),[&](const auto& d) {
        return d.dispatch==dispatch;
    });
    if(result.mip0_raw_depth && (full==report.occlusion_full_depth.end() ||
        !full->scene_depth || full->source.version!=result.mip0_raw_depth->source.version ||
        full->source.operation!=result.mip0_raw_depth->source.operation))
        result.mip0_raw_depth.reset();
    if(!result.mip0_raw_depth) result.mip0_footprint.reset();
    report.occlusion_low_depth.push_back(std::move(result));
}
void PrivateCameraImageDependencies::occlusion_full_depth(const R::RecordedCameraCommand& call,Op dispatch,Report& report) {
    if(!call.occlusion_preparation || call.kind!=R::ShaderCommand::Dispatch || !call.dispatch ||
        !(*call.dispatch)[0] || !(*call.dispatch)[1] || (*call.dispatch)[2]!=1 || call.inside_render_pass ||
        !call.redirections.empty()) return;
    const auto slot=[](const auto& i){return !i.set && !i.binding && !i.element;};
    const auto sample=std::find_if(call.images->begin(),call.images->end(),slot);
    if(sample==call.images->end() || std::find_if(std::next(sample),call.images->end(),slot)!=call.images->end() ||
        !sample->read_only || sample->update_after_bind || sample->stages!=VK_SHADER_STAGE_COMPUTE_BIT ||
        sample->type!=VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER || !sample->sampler_lod_zero || !sample->sampler_nearest_clamp ||
        !sample->descriptor_set || !sample->binding_generation || !sample->descriptor_generation ||
        !sample->image.view || !sample->image.view_generation || sample->layout!=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL ||
        sample->image.format!=VK_FORMAT_D32_SFLOAT || sample->image.storage_format!=sample->image.format ||
        (sample->image.usage&VK_IMAGE_USAGE_SAMPLED_BIT)==0 || !supported(sample->image)) return;
    const auto entry=m_images.find(sample->image.image);
    if(entry==m_images.end()) return;
    const auto& state=entry->second;
    if(!state.write || !state.full_raw_depth || !state.depth_wait || !same(state.image,sample->image) ||
        state.layout!=sample->layout || !covered(state.depth_wait->wait,m_position)) return;
    if(report.occlusion_full_depth.size()<64)
        report.occlusion_full_depth.push_back({dispatch,*state.write,*sample,*state.depth_wait,state.ao_depth_source});
}

std::shared_ptr<const PrivateCameraImageDependencies::Report::OcclusionChain>
PrivateCameraImageDependencies::occlusion_chain(const R::Submission& submit,Op filter,
    const R::ShaderImageAccess& output,const Report& report) const {
    using Exec=R::Submission::Execution::Kind;
    // The original compute primary runs HBAO -> barrier -> tile reduce ->
    // barrier -> filter. Require those five real operations, not proximity
    // of event IDs or any order inferred across queues.
    if(filter.execution<5 || filter.execution>submit.execution_order.size()) return {};
    const auto five=std::span(submit.execution_order).subspan(size_t(filter.execution-5),5);
    const auto recorded=five.back().recording;
    if(!recorded || std::any_of(five.begin(),five.end(),[&](const auto& e) {
        return e.recording!=recorded || e.command!=five.back().command || e.batch!=five.back().batch || e.inherited_scope;
    })) return {};
    const auto op=[&](size_t n) {
        return Op{filter.queue,filter.submit,filter.command,filter.recording,five[n].event,five[n].ordinal};
    };
    const auto dispatch=[&](size_t n) -> const R::RecordedCameraCommand* {
        const auto& e=five[n];
        if(e.kind!=Exec::Shader || e.index>=recorded->calls.size()) return nullptr;
        const auto& c=recorded->calls[e.index];
        return c.kind==R::ShaderCommand::Dispatch && c.dispatch && c.potential_work && !c.inside_render_pass &&
            c.redirections.empty() && c.images && c.image_bindings_complete && c.buffer_bindings_complete ? &c : nullptr;
    };
    const auto* prepare=dispatch(0);
    const auto* reduce=dispatch(2);
    const auto* finish=dispatch(4);
    if(!prepare || !prepare->occlusion_preparation || prepare->images->size()!=5 ||
        !reduce || !reduce->occlusion_tile_reduce || reduce->images->size()!=2 ||
        !finish || !finish->occlusion_writer || finish->images->size()!=4) return {};

    const auto find_slot=[&](const auto& c,uint32_t binding,VkFormat view,VkFormat image,bool read,bool lod0_only=false)
        -> const R::ShaderImageAccess* {
        const auto matches=[&](const auto& i){return !i.set && i.binding==binding && !i.element;};
        const auto i=std::find_if(c.images->begin(),c.images->end(),matches);
        if(i==c.images->end() || std::find_if(std::next(i),c.images->end(),matches)!=c.images->end() ||
            !recorded_compute_slot(*i,binding,read ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,read) ||
            i->layout!=(read ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_GENERAL) ||
            i->image.swapchain || i->image.format!=view || i->image.storage_format!=image ||
            !(i->image.usage & (read ? VK_IMAGE_USAGE_SAMPLED_BIT : VK_IMAGE_USAGE_STORAGE_BIT)) ||
            (read && (!i->sampler || !i->sampler_generation ||
                (i->image.components.r!=VK_COMPONENT_SWIZZLE_IDENTITY && i->image.components.r!=VK_COMPONENT_SWIZZLE_R))))
            return nullptr;
        auto sampled_range=i->image;
        // Preparation noise is an integer LOD-0 fetch from a multi-mip view.
        if(lod0_only && sampled_range.subresource.levelCount<=5 && sampled_range.subresource.levelCount)
            sampled_range.subresource.levelCount=1;
        return supported(sampled_range) ? &*i : nullptr;
    };
    const auto* packed=find_slot(*prepare,16,VK_FORMAT_R16_UINT,VK_FORMAT_R16_UINT,false);
    const auto* tiles=find_slot(*prepare,17,VK_FORMAT_R8_UINT,VK_FORMAT_R8_UINT,false);
    const auto* noise=find_slot(*prepare,3,VK_FORMAT_R8_UNORM,VK_FORMAT_R8_UNORM,true,true);
    const auto* tile_read=find_slot(*reduce,0,VK_FORMAT_R8_UINT,VK_FORMAT_R8_UINT,true);
    const auto* reduced=find_slot(*reduce,16,VK_FORMAT_R8_UINT,VK_FORMAT_R8_UINT,false);
    const auto* filter_tiles=find_slot(*finish,0,VK_FORMAT_R8_UNORM,VK_FORMAT_R8_UINT,true);
    const auto* filter_packed=find_slot(*finish,1,VK_FORMAT_R16_UINT,VK_FORMAT_R16_UINT,true);
    const auto* filter_noise=find_slot(*finish,2,VK_FORMAT_R8_UNORM,VK_FORMAT_R8_UNORM,true);
    if(!packed || !tiles || !noise || !tile_read || !reduced || !filter_tiles || !filter_packed || !filter_noise ||
        !same(tiles->image,tile_read->image) || !same(packed->image,filter_packed->image) ||
        !same(reduced->image,filter_tiles->image)) return {};

    const auto full=std::find_if(report.occlusion_full_depth.begin(),report.occlusion_full_depth.end(),
        [&](const auto& r){return r.dispatch==op(0) && r.scene_depth;});
    const auto pyr=std::find_if(report.occlusion_low_depth.begin(),report.occlusion_low_depth.end(),
        [&](const auto& r){return r.consumer==op(0) && r.mip0_raw_depth && r.mip0_footprint;});
    if(full==report.occlusion_full_depth.end() || pyr==report.occlusion_low_depth.end() ||
        full->source.version!=pyr->mip0_raw_depth->source.version) return {};
    const auto size=full->source.image.extent;
    const auto ceil_div=[](uint32_t value,uint32_t divisor) {return value ? (value-1)/divisor+1 : 0;};
    if(!extent(size,output.image.extent) || !extent(size,packed->image.extent) ||
        !extent(tiles->image.extent,{ceil_div(size.width,8),ceil_div(size.height,8),1}) ||
        !extent(tiles->image.extent,reduced->image.extent) ||
        *prepare->dispatch!=std::array<uint32_t,3>{ceil_div(size.width,16),ceil_div(size.height,16),1} ||
        !(*reduce->dispatch)[0] || !(*reduce->dispatch)[1] || (*reduce->dispatch)[2]!=1 ||
        *finish->dispatch!=std::array<uint32_t,3>{ceil_div(size.width,8),ceil_div(size.height,8),1}) return {};

    const std::array writes{&packed->image,&tiles->image,&reduced->image,&output.image};
    for(size_t a{};a<writes.size();++a) {
        for(size_t b{};b<a;++b) if(overlap(*writes[a],*writes[b])) return {};
        for(auto* input:{&full->source.image,&pyr->mip0.image,&noise->image,&filter_noise->image})
            if(overlap(*writes[a],*input)) return {};
    }
    const auto pair=[&](size_t n,const R::ImageSlice& read,const R::ImageSlice& other,bool other_read) {
        if(five[n].kind!=Exec::Barrier || five[n].index>=recorded->barriers.size()) return false;
        const auto& b=recorded->barriers[five[n].index];
        if(b.flags || !b.declarations_complete || b.inside_render_pass || !b.memory.empty() || !b.buffers.empty() ||
            b.images.size()!=2 || b.source_stages!=VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT ||
            b.destination_stages!=VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT) return false;
        const auto transition=[&](const R::ImageSlice& image,bool reading) {
            const auto it=std::find_if(b.images.begin(),b.images.end(),[&](const auto& v) {
                return v.resource && same(*v.resource,image);
            });
            if(it==b.images.end()) return false;
            const auto& d=it->declaration;
            constexpr auto general=VK_IMAGE_LAYOUT_GENERAL;
            constexpr auto sampled=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            constexpr auto r=VK_ACCESS_SHADER_READ_BIT,w=VK_ACCESS_SHADER_WRITE_BIT;
            const auto& sub=d.subresourceRange;
            return !d.pNext && d.image==image.image && d.srcQueueFamilyIndex==VK_QUEUE_FAMILY_IGNORED &&
                d.dstQueueFamilyIndex==VK_QUEUE_FAMILY_IGNORED && sub.aspectMask==VK_IMAGE_ASPECT_COLOR_BIT &&
                !sub.baseMipLevel && !sub.baseArrayLayer &&
                (sub.levelCount==1 || sub.levelCount==VK_REMAINING_MIP_LEVELS) &&
                (sub.layerCount==1 || sub.layerCount==VK_REMAINING_ARRAY_LAYERS) &&
                d.oldLayout==(reading ? general : sampled) && d.newLayout==(reading ? sampled : general) &&
                (d.srcAccessMask&(reading ? w : r)) && (d.dstAccessMask&(reading ? r : w));
        };
        return transition(read,true) && transition(other,other_read);
    };
    if(!pair(1,tiles->image,reduced->image,false) || !pair(3,reduced->image,packed->image,true)) return {};
    const auto uniform=[&](size_t n, const R::RecordedCameraCommand& call) -> const R::Submission::DownsampleUniform* {
        const auto u=submit.submitted_ao_tail_uniforms.find(five[n].ordinal);
        if(u==submit.submitted_ao_tail_uniforms.end() || call.buffers.size()!=1) return nullptr;
        const auto& b=call.buffers.front();
        if(u->second.slice!=R::BufferSlice{b.buffer,b.allocation,b.buffer_generation,b.allocation_generation,
            b.offset,b.range,b.allocation_offset} || !b.buffer || !b.allocation ||
            !b.buffer_generation || !b.allocation_generation || !b.read_only || b.update_after_bind ||
            b.set || b.binding!=52 || b.element || b.range!=PrivateOcclusionFootprint::bytes ||
            b.stages!=VK_SHADER_STAGE_COMPUTE_BIT) return nullptr;
        for(const auto& i:*call.images) {
            if(i.descriptor_set!=b.descriptor_set || i.binding_generation!=b.binding_generation ||
                i.descriptor_generation!=b.descriptor_generation || i.image.allocation==b.allocation) return nullptr;
        }
        return &u->second;
    };
    std::optional<PrivateOcclusionFootprint::ComputeCoverage> coverage;
    const auto setup=submit.submitted_hbao_uniforms.find(five[0].ordinal);
    const auto* dilate=uniform(2,*reduce);
    const auto* blur=uniform(4,*finish);
    if(setup!=submit.submitted_hbao_uniforms.end() && setup->second.groups==*prepare->dispatch && dilate && blur &&
        extent(noise->image.extent,{16,16,1}) && extent(filter_noise->image.extent,{32,32,1}) &&
        filter_packed->sampler_linear_clamp && filter_packed->sampler_lod_zero) {
        coverage=PrivateOcclusionFootprint::compute({size.width,size.height},
            {tiles->image.extent.width,tiles->image.extent.height},{reduced->image.extent.width,reduced->image.extent.height},
            setup->second.bytes,dilate->bytes,blur->bytes,*prepare->dispatch,*reduce->dispatch,*finish->dispatch);
    }
    std::optional<std::array<Report::AoNoiseRead,2>> noise_reads;
    if(coverage && !overlap(noise->image,filter_noise->image)) {
        const auto a=ao_noise_read(*noise,op(0)),b=ao_noise_read(*filter_noise,filter);
        if(a && b) noise_reads=std::array{*a,*b};
    }
    return std::make_shared<const Report::OcclusionChain>(Report::OcclusionChain{
        *full,*pyr,op(2),filter,op(1),op(3),*packed,*tiles,*reduced,output,*noise,*filter_noise,coverage,noise_reads});
}

std::optional<PrivateCameraImageDependencies::Report::AoNoiseRead> PrivateCameraImageDependencies::ao_noise_read(
    const R::ShaderImageAccess& sample,Op op) const {
    auto mip=sample.image;
    if(!PrivateCameraAoNoise::image(mip) || sample.layout!=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) return {};
    mip.subresource.levelCount=1; // The exact two programs fetch LOD 0.
    const auto it=m_images.find(mip.image);
    if(it==m_images.end() || !same(it->second.image,mip) || it->second.layout!=sample.layout || !it->second.noise)
        return {};
    const auto& n=*it->second.noise;
    if(!n.layout_ready.queue) return {};
    if(n.local_visible && before(n.layout_ready,op))
        return Report::AoNoiseRead{n.upload,n.layout_ready,op,{}};
    if(n.handoff && covered(n.handoff->wait,m_position))
        return Report::AoNoiseRead{n.upload,n.layout_ready,op,n.handoff};
    return {};
}

void PrivateCameraImageDependencies::ImageIntervals::update_prefix(size_t from) noexcept {
    VkDeviceSize end=from ? ranges[from-1].prefix_last : 0;
    for(;from<ranges.size();++from) {
        end=std::max(end,ranges[from].last);
        ranges[from].prefix_last=end;
    }
}
void PrivateCameraImageDependencies::ImageIntervals::insert(const Slice& image) {
    const auto at=std::ranges::lower_bound(ranges,image.memory_offset,{},&ImageInterval::first);
    const auto pos=static_cast<size_t>(at-ranges.begin());
    ranges.insert(at,{image.image,image.memory_offset,inclusive_memory_end(image.memory_offset,image.memory_size),0});
    update_prefix(pos);
}
void PrivateCameraImageDependencies::ImageIntervals::erase(const Slice& image) {
    auto at=std::ranges::lower_bound(ranges,image.memory_offset,{},&ImageInterval::first);
    for(;at!=ranges.end() && at->first==image.memory_offset;++at) if(at->image==image.image) {
        const auto pos=static_cast<size_t>(at-ranges.begin());
        ranges.erase(at);
        update_prefix(pos);
        return;
    }
}

PrivateCameraImageDependencies::State* PrivateCameraImageDependencies::state(const R::ImageSlice& i) {
    if(!supported(i) && !ssr_fog_volume(i)) return nullptr;
    auto it=m_images.find(i.image);
    const AllocationKey key{i.allocation,i.allocation_generation};
    if(it==m_images.end()) {
        if(m_images.size()>=4096) return nullptr;
        it=m_images.emplace(i.image,State{i}).first;
        if(i.allocation) m_image_allocations[key].insert(i);
        if(i.swapchain) m_swapchain_images.insert(i.image);
    } else if(!same(it->second.image,i)) {
        const auto& old=it->second.image;
        const AllocationKey previous{old.allocation,old.allocation_generation};
        if(key!=previous || old.memory_offset!=i.memory_offset || old.memory_size!=i.memory_size) {
            if(old.allocation) {
                if(auto bucket=m_image_allocations.find(previous);bucket!=m_image_allocations.end()) {
                    bucket->second.erase(old);
                    if(bucket->second.ranges.empty()) m_image_allocations.erase(bucket);
                }
            }
            if(i.allocation) m_image_allocations[key].insert(i);
        }
        if(bool(old.swapchain)!=bool(i.swapchain)) {
            if(i.swapchain) m_swapchain_images.insert(i.image);
            else m_swapchain_images.erase(i.image);
        }
        it->second=State{i};
    }
    return &it->second;
}
void PrivateCameraImageDependencies::clear_images(bool keep_alpha,const char* reason) noexcept {
    m_images.clear();
    m_image_allocations.clear();
    m_swapchain_images.clear();
    if(!keep_alpha) {
        if(m_alpha_history_enabled) {
            m_alpha_history_clear=m_alpha_current_operation;
            if(!m_alpha_history_clear.submit) {
                m_alpha_history_clear.queue=reinterpret_cast<uintptr_t>(m_queue);
                m_alpha_history_clear.submit=m_submit;
            }
            m_alpha_history_clear_reason=reason;
        }
        m_alpha_textures.clear();m_alpha_allocations.clear();m_alpha_waits.clear();
    }
}

void PrivateCameraImageDependencies::trace_alpha(const R::ImageSlice& image,const Report::AlphaTraceEvent& event) {
    if(!m_alpha_history_enabled || !image.image || !image.image_generation ||
        !stock_texture_block(image.storage_format).bytes) return;
    auto it=m_alpha_history.find(image.image);
    if(it==m_alpha_history.end()) {
        if(m_alpha_history.size()>=8192) {m_alpha_history_exhausted=true;return;}
        it=m_alpha_history.emplace(image.image,AlphaHistory{}).first;
    }
    auto& history=it->second;
    if(history.generation!=image.image_generation || history.allocation!=image.allocation ||
        history.allocation_generation!=image.allocation_generation || history.allocation_offset!=image.memory_offset ||
        history.allocation_size!=image.memory_size) {
        history={};history.generation=image.image_generation;history.allocation=image.allocation;
        history.allocation_generation=image.allocation_generation;history.allocation_offset=image.memory_offset;
        history.allocation_size=image.memory_size;history.format=image.storage_format;
    }
    auto stored=event;
    stored.allocation=image.allocation;stored.allocation_generation=image.allocation_generation;
    if(event.operation.submit==m_alpha_current_operation.submit) stored.fence=m_alpha_current_fence;
    history.entries[history.next]=stored;
    history.next=(history.next+1)%history.entries.size();
    history.count=std::min<uint32_t>(history.count+1,static_cast<uint32_t>(history.entries.size()));
}

void PrivateCameraImageDependencies::trace_unresolved_alpha(VkImage image,const Report::AlphaTraceEvent& event) {
    if(!m_alpha_history_enabled) return;
    const auto it=m_alpha_history.find(image);
    if(it==m_alpha_history.end()) return;
    const auto& h=it->second;
    R::ImageSlice known{};
    known.image=image;known.image_generation=h.generation;known.allocation=h.allocation;
    known.allocation_generation=h.allocation_generation;known.memory_offset=h.allocation_offset;
    known.memory_size=h.allocation_size;known.storage_format=h.format;
    trace_alpha(known,event); // Handle-only observation: never used as a resource identity proof.
}

void PrivateCameraImageDependencies::observe_alpha_submit(const R::Submission& submit) {
    if(!m_alpha_history_enabled || submit.result!=VK_SUCCESS || !submit.recordings_current || submit.replacement) return;
    using K=R::Submission::Execution::Kind;
    for(const auto& e:submit.execution_order) {
        if(!e.recording || !e.command || !e.event || e.batch>=submit.batches.size()) continue;
        const Op op{reinterpret_cast<uintptr_t>(submit.queue),submit.sequence,reinterpret_cast<uintptr_t>(e.command),
            e.recording->generation,e.event,e.ordinal};
        const auto observe_barriers=[&](const R::BarrierCommand& b,const char* action) {
            for(const auto& entry:b.images) {
                const auto& d=entry.declaration;
                const auto range=entry.resource ? entry.resource->subresource : d.subresourceRange;
                Report::AlphaTraceEvent event{op,{},0,0,0,d.oldLayout,d.newLayout,range.baseMipLevel,
                    range.levelCount,submit.family,action,b.declarations_complete && bool(entry.resource)};
                if(entry.resource) trace_alpha(*entry.resource,event);
                else {event.action="submit-barrier-unresolved-handle";trace_unresolved_alpha(d.image,event);}
            }
        };
        if(e.kind==K::Barrier && e.index<e.recording->barriers.size()) {
            const auto& b=e.recording->barriers[e.index];
            if(b.order!=e.event) continue;
            observe_barriers(b,"submit-barrier");
        } else if(e.kind==K::ImageMutation && e.index<e.recording->image_mutations.size()) {
            const auto& m=e.recording->image_mutations[e.index];
            if(m.order!=e.event) continue;
            if(m.kind==R::ImageMutation::Kind::EventWait && m.event_dependency) {
                observe_barriers(*m.event_dependency,"submit-event-wait-barrier");
                continue;
            }
            if(m.kind!=R::ImageMutation::Kind::BufferUpload || m.images.empty()) continue;
            const auto& image=m.images.front();
            trace_alpha(image,{op,{},0,reinterpret_cast<uintptr_t>(m.source ? m.source->buffer : VK_NULL_HANDLE),
                m.source ? m.source->buffer_generation : 0,{},m.layout,image.subresource.baseMipLevel,
                static_cast<uint32_t>(m.images.size()),submit.family,"submit-buffer-upload",m.resources_complete});
        } else if(e.kind==K::Transfer && e.index<e.recording->transfers.size()) {
            const auto& t=e.recording->transfers[e.index];
            if(t.order!=e.event || t.resources.empty()) continue;
            const auto& [source,destination]=t.resources.front();
            Report::AlphaTraceEvent event{op,{},0,reinterpret_cast<uintptr_t>(source.image),source.image_generation,
                t.source_layout,t.destination_layout,destination.subresource.baseMipLevel,
                static_cast<uint32_t>(t.resources.size()),submit.family,"submit-image-transfer",t.resources_complete};
            if(e.ordinal<submit.execution_order.size()) {
                const auto& next=submit.execution_order[size_t(e.ordinal)];
                if(next.ordinal==e.ordinal+1 && next.recording && next.command==e.command && next.batch==e.batch) {
                    switch(next.kind) {
                    case K::Barrier:
                        event.following_action="barrier";
                        if(next.index<next.recording->barriers.size() && !next.recording->barriers[next.index].images.empty())
                            event.following_resource=reinterpret_cast<uintptr_t>(next.recording->barriers[next.index].images.front().declaration.image);
                        break;
                    case K::ImageMutation: event.following_action="image-mutation";break;
                    case K::BufferWrite: event.following_action="buffer-write";break;
                    case K::Transfer: event.following_action="image-transfer";break;
                    case K::Shader: event.following_action="shader";break;
                    case K::RenderPass: event.following_action="render-pass";break;
                    }
                }
            }
            trace_alpha(destination,event);
        }
    }
}

void PrivateCameraImageDependencies::fill_alpha_history(Report::DepthAlphaVisibilityMiss& miss) const {
    if(!m_alpha_history_enabled) return;
    miss.last_ledger_clear=m_alpha_history_clear;miss.last_ledger_clear_reason=m_alpha_history_clear_reason;
    miss.trace_capacity_exhausted=m_alpha_history_exhausted;
    const auto it=m_alpha_history.find(miss.image);
    if(it==m_alpha_history.end() || it->second.generation!=miss.image_generation || it->second.allocation!=miss.allocation ||
        it->second.allocation_generation!=miss.allocation_generation || it->second.allocation_offset!=miss.allocation_offset ||
        it->second.allocation_size!=miss.allocation_size) return;
    const auto& h=it->second;miss.trace_count=h.count;
    for(uint32_t n{};n<h.count;++n) miss.trace[n]=h.entries[(h.next+h.entries.size()-1-n)%h.entries.size()];
}

PrivateCameraImageDependencies::AlphaTexture* PrivateCameraImageDependencies::alpha_texture(const R::ImageSlice& i,bool create) {
    constexpr auto needed=VK_IMAGE_USAGE_SAMPLED_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if(!i.image || !i.image_generation || !i.allocation || !i.allocation_generation || !i.memory_size ||
        i.memory_size>UINT64_MAX-i.memory_offset || i.swapchain || i.format!=i.storage_format ||
        !stock_texture_block(i.format).bytes || i.dimension!=VK_IMAGE_TYPE_2D || i.samples!=VK_SAMPLE_COUNT_1_BIT ||
        i.subresource.aspectMask!=VK_IMAGE_ASPECT_COLOR_BIT || i.subresource.baseArrayLayer ||
        i.subresource.layerCount!=1 || i.subresource.baseMipLevel>=max_alpha_mips ||
        !i.subresource.levelCount || i.subresource.levelCount>max_alpha_mips-i.subresource.baseMipLevel ||
        (i.usage&needed)!=needed || (i.usage&~(needed|VK_IMAGE_USAGE_TRANSFER_SRC_BIT))) return nullptr;
    auto it=m_alpha_textures.find(i.image);
    if(it!=m_alpha_textures.end()) {
        const auto& a=it->second.image;
        if(a.image_generation==i.image_generation && a.storage_format==i.storage_format &&
            a.allocation==i.allocation && a.allocation_generation==i.allocation_generation &&
            a.memory_offset==i.memory_offset && a.memory_size==i.memory_size) return &it->second;
        erase_alpha_texture(i.image);
    }
    if(!create || m_alpha_textures.size()>=4096) return nullptr;
    m_alpha_allocations[{i.allocation,i.allocation_generation}].insert(i.image);
    return &m_alpha_textures.emplace(i.image,AlphaTexture{i,{}}).first->second;
}

void PrivateCameraImageDependencies::erase_alpha_texture(VkImage image) {
    const auto current=m_alpha_textures.find(image);
    if(current==m_alpha_textures.end()) return;
    const auto& a=current->second.image;
    const auto memory=m_alpha_allocations.find({a.allocation,a.allocation_generation});
    if(memory!=m_alpha_allocations.end()) {
        memory->second.erase(image);
        if(memory->second.empty()) m_alpha_allocations.erase(memory);
    }
    m_alpha_textures.erase(current);
}

void PrivateCameraImageDependencies::retire_alpha_image(VkImage image) {
    erase_alpha_texture(image);
    m_alpha_history.erase(image);
}

void PrivateCameraImageDependencies::invalidate_alpha(const R::ImageSlice& i,bool aliases_only,bool forget_layout) {
    if(m_alpha_textures.empty()) return;
    if(!aliases_only && i.image) if(auto it=m_alpha_textures.find(i.image);it!=m_alpha_textures.end()) {
        const auto& range=i.subresource;
        const bool own=i.image_generation==it->second.image.image_generation &&
            i.allocation==it->second.image.allocation && i.allocation_generation==it->second.image.allocation_generation &&
            range.aspectMask==VK_IMAGE_ASPECT_COLOR_BIT && !range.baseArrayLayer && range.layerCount==1 &&
            range.baseMipLevel<max_alpha_mips && range.levelCount && range.levelCount<=max_alpha_mips-range.baseMipLevel;
        if(own) for(auto n=range.baseMipLevel;n<range.baseMipLevel+range.levelCount;++n) {
            auto& mip=it->second.mips[n];
            if(!n && mip.upload.execution) trace_alpha(it->second.image,{m_alpha_current_operation,{},0,0,0,
                mip.layout,mip.layout,0,1,m_alpha_current_family,"ledger-invalidate",true});
            if(forget_layout) mip={};
            else {mip.upload={};mip.ready={};mip.preserved={};mip.position={};mip.fragment_visible=mip.transfer_visible=false;}
        } else it->second.mips={};
    }
    if(!i.allocation) return;
    const auto it=m_alpha_allocations.find({i.allocation,i.allocation_generation});
    if(it==m_alpha_allocations.end()) return;
    for(const auto handle:it->second) if(handle!=i.image) {
        auto& a=m_alpha_textures.at(handle);
        if(overlap(i,a.image)) {
            if(a.mips[0].upload.execution) trace_alpha(a.image,{m_alpha_current_operation,{},0,0,0,
                a.mips[0].layout,a.mips[0].layout,0,1,m_alpha_current_family,"ledger-alias-invalidate",true});
            a.mips={};
        }
    }
}

bool PrivateCameraImageDependencies::alpha_handoff(const R::ImageSlice& i,Position source,Position target,
    VkPipelineStageFlags needed) const {
    if(i.sharing!=VK_SHARING_MODE_CONCURRENT || i.concurrent_family_count<2 ||
        i.concurrent_family_count>i.concurrent_families.size()) return false;
    const auto families=std::span(i.concurrent_families).first(i.concurrent_family_count);
    return std::ranges::find(families,source.family)!=families.end() &&
        std::ranges::find(families,target.family)!=families.end() &&
        std::ranges::any_of(m_alpha_waits,[&](const auto& w) {
            return (w.stages&needed)==needed && covered(source,w.edge.signal) && covered(w.edge.wait,target);
        });
}

void PrivateCameraImageDependencies::alpha_barrier(const R::BarrierCommand& b,const R::ImageBarrier& event,Op op,Position position) {
    if(!event.resource) return;
    const auto& i=*event.resource;
    const auto& d=event.declaration;
    const auto& r=d.subresourceRange;
    if(d.oldLayout!=d.newLayout) invalidate_alpha(i,true);
    const bool complete=!b.inside_render_pass && !b.flags && !d.pNext && d.image==i.image &&
        d.srcQueueFamilyIndex==VK_QUEUE_FAMILY_IGNORED && d.dstQueueFamilyIndex==VK_QUEUE_FAMILY_IGNORED &&
        r.aspectMask==i.subresource.aspectMask && r.baseMipLevel==i.subresource.baseMipLevel &&
        r.baseArrayLayer==i.subresource.baseArrayLayer &&
        (r.levelCount==i.subresource.levelCount || r.levelCount==VK_REMAINING_MIP_LEVELS) &&
        (r.layerCount==i.subresource.layerCount || r.layerCount==VK_REMAINING_ARRAY_LAYERS);
    const bool writable=d.newLayout==VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL || d.newLayout==VK_IMAGE_LAYOUT_GENERAL;
    auto* state=alpha_texture(i,complete && writable && d.oldLayout==VK_IMAGE_LAYOUT_UNDEFINED);
    if(!state) return;
    for(auto n=i.subresource.baseMipLevel;n<i.subresource.baseMipLevel+i.subresource.levelCount;++n) {
        auto& mip=state->mips[n];
        if(complete && mip.ready==op && mip.layout==d.newLayout) continue;
        if(!complete || (d.oldLayout!=VK_IMAGE_LAYOUT_UNDEFINED && mip.layout!=d.oldLayout)) {mip={};continue;}
        const auto src=stages(b.source_stages), dst=stages(b.destination_stages);
        const auto from=accesses(d.srcAccessMask), to=accesses(d.dstAccessMask);
        const bool sampled=d.newLayout==VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL || d.newLayout==VK_IMAGE_LAYOUT_GENERAL;
        const bool copy_source=d.newLayout==VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        const bool ordered_content=mip.upload.execution &&
            (d.oldLayout==VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL || d.oldLayout==VK_IMAGE_LAYOUT_GENERAL) &&
            (src&VK_PIPELINE_STAGE_TRANSFER_BIT) &&
            (from&VK_ACCESS_TRANSFER_WRITE_BIT) && (before(mip.upload,op) || before(mip.preserved,op));
        // A previously uploaded mip may survive the sampled -> transfer-dst
        // transition without being one of the regions replaced by this copy.
        const bool reenter=mip.upload.execution && mip.ready.execution &&
            d.oldLayout==VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL && (writable || copy_source) &&
            (b.source_stages&VK_PIPELINE_STAGE_ALL_COMMANDS_BIT) && (from&VK_ACCESS_SHADER_READ_BIT) &&
            (dst&VK_PIPELINE_STAGE_TRANSFER_BIT) && (to&(writable ? VK_ACCESS_TRANSFER_WRITE_BIT : VK_ACCESS_TRANSFER_READ_BIT)) &&
            ((mip.fragment_visible && before(mip.ready,op)) ||
                alpha_handoff(i,mip.position,position,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT));
        if(m_alpha_history_enabled && !n && mip.upload.execution && mip.ready.execution &&
            d.oldLayout==VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL && d.newLayout==VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL) {
            trace_alpha(i,{op,{},0,0,0,d.oldLayout,d.newLayout,0,1,position.family,
                reenter ? "ledger-stitch-retained" : "ledger-stitch-rejected",reenter});
        }
        if(((sampled || copy_source) && d.oldLayout!=VK_IMAGE_LAYOUT_UNDEFINED && ordered_content) ||
            (copy_source && reenter)) {
            mip.ready=op;mip.position=position;
            mip.fragment_visible=sampled && (dst&alpha_sample_stages) && (to&VK_ACCESS_SHADER_READ_BIT);
            mip.transfer_visible=copy_source && (dst&VK_PIPELINE_STAGE_TRANSFER_BIT) && (to&VK_ACCESS_TRANSFER_READ_BIT);
            mip.preserved={};
        } else if(writable && reenter) {
            const auto content=mip.upload;
            mip={};mip.upload=content;mip.preserved=op;
        } else if(d.oldLayout!=d.newLayout) mip={};
        mip.layout=d.newLayout;
        if(writable && (stages(b.destination_stages)&VK_PIPELINE_STAGE_TRANSFER_BIT) &&
            (accesses(d.dstAccessMask)&VK_ACCESS_TRANSFER_WRITE_BIT)) mip.transfer_ready=op;
    }
}

void PrivateCameraImageDependencies::alpha_upload(const R::ImageMutation& upload,Op op) {
    if(upload.kind!=R::ImageMutation::Kind::BufferUpload || !upload.source ||
        !(upload.upload_source_usage&VK_BUFFER_USAGE_TRANSFER_SRC_BIT) ||
        upload.images.size()!=upload.regions.size() ||
        (upload.layout!=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL && upload.layout!=VK_IMAGE_LAYOUT_GENERAL)) return;
    const auto& source=*upload.source;
    for(size_t n{};n<upload.images.size();++n) {
        const auto& i=upload.images[n];const auto& r=upload.regions[n];
        auto* state=alpha_texture(i,false);
        if(!state && !i.subresource.baseMipLevel) trace_alpha(i,{op,{},0,reinterpret_cast<uintptr_t>(source.buffer),
            source.buffer_generation,{},upload.layout,0,1,m_alpha_current_family,"ledger-upload-no-state",false});
        if(!state || i.image!=upload.destination || !source.buffer || !source.allocation || !source.allocation_generation ||
            source.allocation==i.allocation || !origin(r.imageOffset) || !extent(r.imageExtent,i.extent) ||
            !i.extent.width || !i.extent.height || i.extent.depth!=1 || i.subresource.levelCount!=1 ||
            r.imageSubresource.aspectMask!=i.subresource.aspectMask || r.imageSubresource.mipLevel!=i.subresource.baseMipLevel ||
            r.imageSubresource.baseArrayLayer || r.imageSubresource.layerCount!=1 ||
            !stock_texture_upload_fits(i.storage_format,r,i.extent,source.size)) continue;
        auto& mip=state->mips[i.subresource.baseMipLevel];
        if(mip.layout!=upload.layout || !before(mip.transfer_ready,op)) {
            if(!i.subresource.baseMipLevel) trace_alpha(i,{op,{},0,reinterpret_cast<uintptr_t>(source.buffer),
                source.buffer_generation,mip.layout,upload.layout,0,1,m_alpha_current_family,"ledger-upload-no-barrier",false});
            continue;
        }
        mip.upload=op;mip.ready={};mip.preserved={};mip.position={};mip.fragment_visible=mip.transfer_visible=false;
        if(!i.subresource.baseMipLevel) trace_alpha(i,{op,{},0,reinterpret_cast<uintptr_t>(source.buffer),
            source.buffer_generation,upload.layout,upload.layout,0,1,m_alpha_current_family,"ledger-upload-accepted",true});
    }
}

void PrivateCameraImageDependencies::alpha_copy(const R::ImageTransfer& copy,Op op,Position position) {
    if(copy.kind!=R::ImageTransfer::Kind::Copy || copy.copies.size()!=copy.resources.size() ||
        copy.source_layout!=VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL || copy.destination_layout!=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL ||
        copy.source==copy.destination) return;
    for(size_t n{};n<copy.copies.size();++n) {
        const auto& r=copy.copies[n];
        const auto& [src,dst]=copy.resources[n];
        const auto exact=[](const R::ImageSlice& s,const VkImageSubresourceLayers& sub,VkOffset3D offset,VkExtent3D size) {
            return origin(offset) && extent(s.extent,size) && size.width && size.height && size.depth==1 &&
                sub.aspectMask==VK_IMAGE_ASPECT_COLOR_BIT && s.subresource.aspectMask==sub.aspectMask &&
                sub.mipLevel==s.subresource.baseMipLevel && s.subresource.levelCount==1 &&
                !sub.baseArrayLayer && sub.layerCount==1 && !s.subresource.baseArrayLayer && s.subresource.layerCount==1;
        };
        if(src.image!=copy.source || dst.image!=copy.destination || src.storage_format!=dst.storage_format ||
            !(src.usage&VK_IMAGE_USAGE_TRANSFER_SRC_BIT) || overlap(src,dst) ||
            !exact(src,r.srcSubresource,r.srcOffset,r.extent) || !exact(dst,r.dstSubresource,r.dstOffset,r.extent)) continue;
        auto* from=alpha_texture(src,false);
        auto* to=alpha_texture(dst,false);
        if(!from || !to) {
            if(!dst.subresource.baseMipLevel) trace_alpha(dst,{op,{},0,reinterpret_cast<uintptr_t>(src.image),
                src.image_generation,copy.source_layout,copy.destination_layout,0,1,position.family,"ledger-copy-no-state",false});
            continue;
        }
        const auto& input=from->mips[src.subresource.baseMipLevel];
        auto& output=to->mips[dst.subresource.baseMipLevel];
        if(!input.upload.execution || !input.ready.execution || input.layout!=copy.source_layout ||
            output.layout!=copy.destination_layout || !before(output.transfer_ready,op) ||
            (!(input.transfer_visible && before(input.ready,op)) &&
                !alpha_handoff(src,input.position,position,VK_PIPELINE_STAGE_TRANSFER_BIT))) {
            if(!dst.subresource.baseMipLevel) trace_alpha(dst,{op,{},0,reinterpret_cast<uintptr_t>(src.image),
                src.image_generation,input.layout,output.layout,0,1,position.family,"ledger-copy-not-visible",false});
            continue;
        }
        output.upload=op;output.ready={};output.preserved={};output.position={};
        output.fragment_visible=output.transfer_visible=false;
        if(!dst.subresource.baseMipLevel) trace_alpha(dst,{op,{},0,reinterpret_cast<uintptr_t>(src.image),
            src.image_generation,copy.source_layout,copy.destination_layout,0,1,position.family,"ledger-copy-accepted",true});
    }
}

bool PrivateCameraImageDependencies::alpha_texture_visible(const R::ShaderImageAccess& access,Op op,
    const std::optional<StockTextureUploadFences::Snapshot>& completions,Report::DepthAlphaVisibilityMiss& miss,
    std::optional<Report::DepthAlphaFenceRead>& fence_read) const {
    const auto& i=access.image;
    const auto& r=i.subresource;
    const auto fail=[&](const char* reason) {
        miss.reason=reason;miss.draw=op;miss.image=i.image;miss.image_generation=i.image_generation;
        miss.allocation=i.allocation;miss.allocation_generation=i.allocation_generation;
        miss.allocation_offset=i.memory_offset;miss.allocation_size=i.memory_size;
        miss.format=i.format;miss.usage=i.usage;miss.expected=access.layout;miss.element=access.element;
        return false;
    };
    if(!r.levelCount || r.baseMipLevel>=max_alpha_mips || r.levelCount>max_alpha_mips-r.baseMipLevel ||
        r.aspectMask!=VK_IMAGE_ASPECT_COLOR_BIT || r.baseArrayLayer || r.layerCount!=1) return fail("view-range");
    const auto it=m_alpha_textures.find(i.image);
    if(!stock_texture_block(i.storage_format).bytes) return fail("format-not-tracked");
    if(it==m_alpha_textures.end()) return fail("no-upload-record");
    const auto& a=it->second.image;
    if(i.image_generation!=a.image_generation || i.format!=a.storage_format || i.storage_format!=a.storage_format ||
        i.allocation!=a.allocation || i.allocation_generation!=a.allocation_generation ||
        i.memory_offset!=a.memory_offset || i.memory_size!=a.memory_size) return fail("image-identity");
    std::optional<Report::DepthAlphaFenceRead> completion;
    for(auto n=r.baseMipLevel;n<r.baseMipLevel+r.levelCount;++n) {
        const auto& mip=it->second.mips[n];
        const auto fail_mip=[&](const char* reason) {
            miss.mip=n;miss.copy=mip.upload;miss.ready=mip.ready;miss.tracked=mip.layout;
            if(mip.ready.execution) miss.source_family=mip.position.family;
            return fail(reason);
        };
        if(!mip.upload.execution) return fail_mip("no-current-mip-copy");
        if(mip.layout!=access.layout) return fail_mip("layout-mismatch");
        if(!mip.ready.execution) return fail_mip("no-transfer-release");
        if(mip.fragment_visible && before(mip.ready,op)) continue;
        if(a.sharing!=VK_SHARING_MODE_CONCURRENT || a.concurrent_family_count<2 ||
            a.concurrent_family_count>a.concurrent_families.size()) return fail_mip("no-fragment-visibility");
        const auto families=std::span(a.concurrent_families).first(a.concurrent_family_count);
        if(std::ranges::find(families,mip.position.family)==families.end() ||
            std::ranges::find(families,m_position.family)==families.end()) return fail_mip("queue-family");
        if(alpha_handoff(i,mip.position,m_position,alpha_sample_stages)) continue;
        // The fence signal makes earlier writes on its queue available;
        // the subsequent vkQueueSubmit makes them visible on the device.
        // Require both the copy and its exact sampled transition on that queue.
        if(completions && mip.position.queue!=m_position.queue && before(mip.upload,mip.ready)) {
            const auto hit=std::ranges::find_if(*completions,[&](const auto& c) {
                return c.fence && c.payload && c.queue==mip.position.queue && c.family==mip.position.family &&
                    c.submit>=mip.position.submit && c.submit<m_position.submit;
            });
            if(hit!=completions->end()) {
                if(!completion) completion=Report::DepthAlphaFenceRead{
                    op,mip.upload,mip.ready,i.image,i.image_generation,access.element,n,*hit};
                continue;
            }
        }
        return fail_mip("no-fragment-wait");
    }
    if(completion && !fence_read) fence_read=completion;
    return true;
}
template<class Visit>
bool PrivateCameraImageDependencies::visit_overlapping(const R::ImageSlice& image,Visit&& visit) {
    // Handle identity also covers swapchain images and recycled handles.
    if(auto it=m_images.find(image.image);it!=m_images.end() && visit(it->second)) return true;
    if(!image.allocation) return false;
    const auto bucket=m_image_allocations.find({image.allocation,image.allocation_generation});
    if(bucket==m_image_allocations.end()) return false;
    // Earlier intervals can extend across later starts. A prefix maximum
    // skips all impossible aliases without assuming suballocations disjoint.
    const auto& ranges=bucket->second.ranges;
    const auto last=inclusive_memory_end(image.memory_offset,image.memory_size);
    const auto first=std::ranges::lower_bound(ranges,image.memory_offset,{},&ImageInterval::prefix_last);
    for(auto at=first;at!=ranges.end() && at->first<=last;++at) {
        if(at->image==image.image || at->last<image.memory_offset) continue;
        auto& entry=m_images.at(at->image);
        if(overlap(entry.image,image) && visit(entry)) return true;
    }
    return false;
}
void PrivateCameraImageDependencies::unknown(const R::ImageSlice& image,Report& report,Op op,bool exact_higher_mips,bool observe_alpha) {
    if(observe_alpha) invalidate_alpha(image);
    visit_overlapping(image,[&](State& s) {
        if(m_trace_scene_zone) {s.last_unknown=op;s.last_unknown_kind=m_trace_kind;}
        s.write.reset();s.grants.clear();s.occlusion.reset();s.depth_wait.reset();s.pyramid.reset();
        s.ao_depth_source.reset();s.mip0_footprint.reset();s.full_raw_depth=false;
        if(s.noise) {
            auto base=image;
            base.extent=s.image.extent;
            base.subresource.baseMipLevel=0;
            base.subresource.levelCount=1;
            if(!exact_higher_mips || !image.subresource.baseMipLevel || !image.subresource.levelCount ||
                !same(base,s.image)) s.noise.reset();
        }
        return false;
    });
    if(report.unknown.size()<4096) report.unknown.push_back({image,op}); else report.valid=false;
}
void PrivateCameraImageDependencies::write(const R::ImageSlice& i,Op op,VkPipelineStageFlags stage,VkAccessFlags access,
    VkImageLayout layout,Report& report,Encoding encoding) {
    unknown(i,report,op);
    auto* s=state(i);
    if(!s || !stage || !access || m_sequence==UINT64_MAX || report.writes.size()>=8192) {report.valid=false;return;}
    s->layout=layout;s->write=Write{i,op,stage,access,layout,++m_sequence,encoding};
    s->last_unknown={};s->last_unknown_kind.reset();
    s->write_position=s->layout_position=m_position;
    report.writes.push_back(*s->write);
}
void PrivateCameraImageDependencies::grant(State& s,Op op,VkPipelineStageFlags src,VkAccessFlags source,
    VkPipelineStageFlags dst,VkAccessFlags destination) {
    if(!s.write || s.write->operation.queue!=op.queue ||
        (!before(s.write->operation,op) && s.write->operation!=op) ||
        (stages(src)&s.write->stages)!=s.write->stages || (accesses(source)&s.write->accesses)!=s.write->accesses ||
        !(stages(dst)&work) || !destination || m_sequence==UINT64_MAX || s.grants.size()>=64) return;
    s.grants.push_back({op,stages(dst),accesses(destination),++m_sequence});
}
void PrivateCameraImageDependencies::read(const R::ImageSlice& i,Op op,VkPipelineStageFlags stage,VkAccessFlags access,
    VkImageLayout layout,Report& report,const R::ShaderImageAccess* descriptor,SubmitSample snapshot) {
    const bool mutable_binding=descriptor && descriptor->update_after_bind;
    if(mutable_binding && snapshot==SubmitSample::None) return;
    auto* s=state(i);
    if(s && s->occlusion && s->occlusion->handoff && s->layout==VK_IMAGE_LAYOUT_GENERAL && layout==s->layout &&
        descriptor && descriptor->read_only && descriptor->descriptor_set &&
        descriptor->binding_generation && descriptor->descriptor_generation && i.view && i.view_generation &&
        descriptor->set==1 && descriptor->binding==17 && descriptor->element==11 &&
        (descriptor->type==VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER || descriptor->type==VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE) &&
        stage==VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT && access==VK_ACCESS_SHADER_READ_BIT && occlusion_image(i)) {
        const auto& ao=*s->occlusion;
        const auto& wait=ao.handoff->wait;
        if(wait.queue==m_position.queue && wait.family==m_position.family &&
            (wait.submit<op.submit || (wait.submit==op.submit && wait.batch<=m_position.batch))) {
            if(report.occlusion.size()<4096)
                report.occlusion.push_back({ao.dispatch,op,ao.storage,*descriptor,*ao.handoff,ao.chain});
            else report.valid=false;
        }
    }
    if(!s || !s->write || s->layout!=layout || !before(s->write->operation,op) || !stage || !access ||
        (mutable_binding && snapshot!=SubmitSample::DepthAlpha)) return;
    const auto g=std::find_if(s->grants.rbegin(),s->grants.rend(),[&](const auto& grant){
        return before(grant.operation,op) && (grant.stages&stage)==stage && (grant.accesses&access)==access;
    });
    if(g==s->grants.rend()) return;
    if(report.reads.size()>=65536) {report.valid=false;return;}
    Read result{*s->write,op,g->operation,stage,access,g->token};
    result.accessed_image=i;
    if(descriptor) {
        result.set=descriptor->set;result.binding=descriptor->binding;result.element=descriptor->element;
        result.descriptor_read=true;result.descriptor_set=descriptor->descriptor_set;
        result.binding_generation=descriptor->binding_generation;
        result.descriptor_generation=descriptor->descriptor_generation;
    }
    report.reads.push_back(std::move(result));
}
void PrivateCameraImageDependencies::barriers(const R::BarrierCommand& b,Op op,Report& report) {
    if(!b.declarations_complete) {report.failure="incomplete-barrier";report.valid=false;return;}
    for(const auto& image:b.images) alpha_barrier(b,image,op,m_position);
    // Region-local scopes cannot prove visibility for arbitrary texture UVs.
    if(b.inside_render_pass || b.flags) {
        for(const auto& image:b.images) {
            if(!image.resource) {report.valid=false;return;}
            const bool foreign=visit_overlapping(*image.resource,[&](const State& s) {
                return s.write && s.write->operation.queue!=op.queue;
            });
            if(foreign) unknown(*image.resource,report,op,false,false);
            visit_overlapping(*image.resource,[&](State& s) {
                s.noise.reset();
                if(pyramid_view(s.image)) {
                    s.pyramid.reset();s.depth_wait.reset();s.layout_position={};
                }
                if(s.write) s.write->paired_stencil_store=false;
                if(s.full_raw_depth) {
                    s.depth_wait.reset();s.layout_position={};
                }
                if(foreign || occlusion_image(s.image)) {
                    s.occlusion.reset();s.layout=VK_IMAGE_LAYOUT_UNDEFINED;
                }
                return false;
            });
        }
        return;
    }
    for(const auto& memory:b.memory) {
        if(memory.pNext) {report.valid=false;return;}
        for(auto& [handle,s]:m_images) grant(s,op,b.source_stages,memory.srcAccessMask,b.destination_stages,memory.dstAccessMask);
    }
    for(const auto& barrier:b.images) {
        if(!barrier.resource) {report.valid=false;return;}
        const auto& i=*barrier.resource;const auto& d=barrier.declaration;
        if(i.storage_format==VK_FORMAT_UNDEFINED) {
            unknown(i,report,op,false,false);
            continue;
        }
        const auto& range=d.subresourceRange;
        const bool range_matches=range.aspectMask==i.subresource.aspectMask && range.baseMipLevel==i.subresource.baseMipLevel &&
            range.baseArrayLayer==i.subresource.baseArrayLayer &&
            (range.levelCount==i.subresource.levelCount || range.levelCount==VK_REMAINING_MIP_LEVELS) &&
            (range.layerCount==i.subresource.layerCount || range.layerCount==VK_REMAINING_ARRAY_LAYERS);
        auto base=depth_plane(i);
        // The journal tracks only mip 0. An exact larger range beginning at
        // mip 0 applies to it, but must never certify any other mip.
        if(range_matches && !base.subresource.baseMipLevel && base.subresource.levelCount)
            base.subresource.levelCount=1;
        auto* s=state(base);
        if(!s) {
            // The same image's higher mips do not touch the noise lookup at LOD 0.
            const bool higher=range_matches && !d.pNext && d.image==i.image &&
                d.srcQueueFamilyIndex==VK_QUEUE_FAMILY_IGNORED && d.dstQueueFamilyIndex==VK_QUEUE_FAMILY_IGNORED;
            unknown(i,report,op,higher,false);continue;
        }
        const bool aliased_transition=d.oldLayout!=d.newLayout &&
            visit_overlapping(i,[&](const State& entry) {
                return entry.image.image!=i.image && (entry.write || entry.pyramid || entry.noise);
            });
        std::optional<Report::OcclusionLowDepth> low;
        constexpr auto rw=VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT;
        if(!aliased_transition && range_matches && pyramid_view(i) && !range.baseMipLevel && i.subresource.levelCount>=2 &&
            !d.pNext && d.image==i.image && d.srcQueueFamilyIndex==VK_QUEUE_FAMILY_IGNORED &&
            d.dstQueueFamilyIndex==VK_QUEUE_FAMILY_IGNORED && d.oldLayout==s->layout &&
            b.source_stages==VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT && b.destination_stages==VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT &&
            (d.srcAccessMask&rw)==rw) {
            if(d.oldLayout==VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL && d.newLayout==VK_IMAGE_LAYOUT_GENERAL &&
                (d.dstAccessMask&rw)==rw && s->write && s->depth_wait && covered(s->depth_wait->wait,m_position)) {
                // The binary wait imports the graphics STORE, not a guessed
                // dependency from the compute transition's source scope.
                low.emplace();low->mip0=*s->write;low->handoff=*s->depth_wait;low->to_general=op;
                low->general_levels=i.subresource.levelCount;
                low->mip0_raw_depth=s->ao_depth_source;
                low->mip0_footprint=s->mip0_footprint;
            } else if(d.oldLayout==VK_IMAGE_LAYOUT_GENERAL && d.newLayout==VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL &&
                (d.dstAccessMask&VK_ACCESS_SHADER_READ_BIT) && s->pyramid &&
                i.subresource.levelCount<=s->pyramid->general_levels && same_recording(s->pyramid->mip1_dispatch,op)) {
                low=std::move(s->pyramid);low->to_sample=op;
                low->sampled_levels=i.subresource.levelCount;
            }
        }
        if(s->occlusion && (d.oldLayout!=VK_IMAGE_LAYOUT_GENERAL || d.newLayout!=VK_IMAGE_LAYOUT_GENERAL))
            s->occlusion.reset();
        if(s->write && range.aspectMask!=(VK_IMAGE_ASPECT_DEPTH_BIT|VK_IMAGE_ASPECT_STENCIL_BIT))
            s->write->paired_stencil_store=false;
        if(aliased_transition || d.pNext || !range_matches || d.image!=i.image || d.srcQueueFamilyIndex!=VK_QUEUE_FAMILY_IGNORED ||
            d.dstQueueFamilyIndex!=VK_QUEUE_FAMILY_IGNORED || d.oldLayout==VK_IMAGE_LAYOUT_UNDEFINED ||
            d.oldLayout!=s->layout || (s->write && s->write->operation.queue!=op.queue)) unknown(i,report,op,false,false);
        else grant(*s,op,b.source_stages,d.srcAccessMask,b.destination_stages,d.dstAccessMask);
        if(s->noise && d.oldLayout!=d.newLayout) {
            auto& noise=*s->noise;
            if(noise.layout_ready.queue || !before(noise.upload,op) ||
                (d.oldLayout!=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL && d.oldLayout!=VK_IMAGE_LAYOUT_GENERAL) ||
                d.newLayout!=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL ||
                !(stages(b.source_stages)&VK_PIPELINE_STAGE_TRANSFER_BIT) ||
                !(accesses(d.srcAccessMask)&VK_ACCESS_TRANSFER_WRITE_BIT)) s->noise.reset();
            else {
                noise.layout_ready=op;noise.layout_position=m_position;
                noise.local_visible=(stages(b.destination_stages)&VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT) &&
                    (accesses(d.dstAccessMask)&VK_ACCESS_SHADER_READ_BIT);
            }
        }
        if(s->layout!=d.newLayout) {
            s->depth_wait.reset();s->layout_position=m_position;
        }
        s->layout=d.newLayout;
        // All other barriers on this image revoke the narrow pyramid route.
        s->pyramid=std::move(low);
    }
}
void PrivateCameraImageDependencies::render_pass(const R::RenderPassBoundary& b,Op op,Report& report) {
    const auto scope=b.kind==R::RenderPassBoundary::Kind::End ? b.before : b.after;
    if(!scope) {report.failure="unresolved-render-pass";report.valid=false;return;}
    if(b.kind==R::RenderPassBoundary::Kind::Next || scope->subpass) {
        for(const auto& a:scope->attachments) unknown(a.image,report,op);
        return;
    }
    for(const auto& a:scope->attachments) {
        if(a.image.storage_format==VK_FORMAT_UNDEFINED) {
            // A driver-observed alias proves an overlapping access, not pixels.
            unknown(a.image,report,op);
            continue;
        }
        const bool depth=a.roles==R::DepthStencil && raw_depth(a.image) &&
            (a.layout==VK_IMAGE_LAYOUT_GENERAL || a.layout==VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
        if(a.roles!=R::Color && !depth) {
            // An unsupported depth/resolve/input attachment may share memory
            // with a previously tracked color image.
            unknown(a.image,report,op);continue;
        }
        const auto image=depth_plane(a.image);
        auto* s=state(image);
        if(!s || !full_area(*scope,image)) {unknown(image,report,op);continue;}
        const auto& d=a.description;
        if(b.kind==R::RenderPassBoundary::Kind::Begin) {
            if(d.initialLayout==VK_IMAGE_LAYOUT_UNDEFINED || s->layout!=d.initialLayout) unknown(a.image,report,op);
            for(const auto& dep:scope->dependencies) if(dep.srcSubpass==VK_SUBPASS_EXTERNAL && dep.dstSubpass==0 && !dep.dependencyFlags)
                grant(*s,op,dep.srcStageMask,dep.srcAccessMask,dep.dstStageMask,dep.dstAccessMask);
            if(d.loadOp!=VK_ATTACHMENT_LOAD_OP_LOAD) unknown(a.image,report,op);
            // LOAD/read-modify-write ordering and full pixel content are the
            // content resolver's responsibility, not inferred from this layout.
            if(s->layout!=a.layout) {s->depth_wait.reset();s->layout_position=m_position;}
            s->layout=a.layout;
        } else {
            if(d.storeOp!=VK_ATTACHMENT_STORE_OP_STORE) {unknown(a.image,report,op);s->layout=d.finalLayout;continue;}
            // A full-area attachment STORE is the last memory write in this
            // pass. It does not imply that every pixel has defined scene color.
            write(image,op,depth ? VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT : VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                depth ? VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT : VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,d.finalLayout,report);
            if(report.valid && depth && a.image.subresource.aspectMask==(VK_IMAGE_ASPECT_DEPTH_BIT|VK_IMAGE_ASPECT_STENCIL_BIT) &&
                d.stencilStoreOp==VK_ATTACHMENT_STORE_OP_STORE) {
                report.writes.back().paired_stencil_store=true;
                s->write->paired_stencil_store=true;
            }
            for(const auto& dep:scope->dependencies) if(dep.srcSubpass==0 && dep.dstSubpass==VK_SUBPASS_EXTERNAL && !dep.dependencyFlags)
                grant(*s,op,dep.srcStageMask,dep.srcAccessMask,dep.dstStageMask,dep.dstAccessMask);
        }
    }
}

PrivateCameraImageDependencies::Report::SceneZoneAccess PrivateCameraImageDependencies::scene_zone_access(
    Report::SceneZoneAccess::Site site,const R::ImageSlice& image,Op op) const {
    Report::SceneZoneAccess note{site,op,image};
    const auto found=m_images.find(image.image);
    if(found!=m_images.end() && same(found->second.image,image)) {
        const auto& s=found->second;
        note.prior_layout=s.layout;note.prior=s.write;note.invalidated=s.last_unknown;note.invalidation_kind=s.last_unknown_kind;
    }
    return note;
}

namespace {
R::BufferSlice cluster_slice(const R::ShaderBufferAccess& a) {
    return {a.buffer,a.allocation,a.buffer_generation,a.allocation_generation,a.offset,a.range,a.allocation_offset};
}
bool cluster_valid_slice(const R::BufferSlice& b) {
    return b.buffer && b.allocation && b.buffer_generation && b.allocation_generation && b.size &&
        b.size<=UINT64_MAX-b.memory_offset && b.size<=UINT64_MAX-b.offset;
}
bool cluster_overlaps(const R::BufferSlice& a,const R::BufferSlice& b) {
    if(a.buffer==b.buffer && a.buffer_generation!=b.buffer_generation) return true;
    if(a.allocation!=b.allocation) return false;
    if(a.allocation_generation!=b.allocation_generation || !cluster_valid_slice(a) || !cluster_valid_slice(b)) return true;
    return a.memory_offset<b.memory_offset+b.size && b.memory_offset<a.memory_offset+a.size;
}

const std::array<R::BufferSlice,2>* skinning_footprint(const R::Submission& s,const R::Submission::Execution& e,
    const R::RecordedCameraCommand& c) {
    if(!s.legacy_sync || !c.skinning_writer || !c.skinning_writer->variant ||
        c.skinning_writer->variant>PrivateSkinningReach::pins.size() || !c.skinning_writer->set ||
        !c.skinning_writer->allocation || !c.skinning_writer->binding_generation || !c.pipeline || !c.pipeline_generation ||
        c.kind!=R::ShaderCommand::Dispatch || !c.dispatch || !(*c.dispatch)[0] ||
        (*c.dispatch)[1]!=1 || (*c.dispatch)[2]!=1 || !c.access_reflected || c.inside_render_pass ||
        e.execute_event || e.inherited_scope || !c.redirections.empty() || c.packed_replay ||
        !c.image_bindings_complete || !c.images || !c.images->empty()) return nullptr;
    const auto ranges=s.submitted_skinning_stores.find(e.ordinal);
    if(ranges==s.submitted_skinning_stores.end() || !std::ranges::all_of(ranges->second,cluster_valid_slice)) return nullptr;
    return &ranges->second;
}
const R::ShaderBufferAccess* cluster_slot(const R::RecordedCameraCommand& call,uint32_t slot,VkDeviceSize size,
    VkShaderStageFlags stage,VkBufferUsageFlags usage,bool sampled) {
    const R::ShaderBufferAccess* selected{};
    for(const auto& a:call.buffers) if(!a.set && a.binding==slot) {
        if(selected || a.element || a.range!=size || a.stages!=stage || a.update_after_bind ||
            a.read_only!=sampled || !a.descriptor_set || !a.binding_generation || !a.descriptor_generation ||
            !(a.usage&usage) || !cluster_valid_slice(cluster_slice(a))) return nullptr;
        selected=&a;
    }
    return selected;
}

bool cluster_barrier(const R::BarrierCommand& b,const R::BufferSlice& target,VkAccessFlags dst) {
    if(!b.declarations_complete || b.inside_render_pass || b.flags ||
        !(stages(b.source_stages)&VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT) ||
        !(stages(b.destination_stages)&VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT)) return false;
    return std::any_of(b.buffers.begin(),b.buffers.end(),[&](const auto& item) {
        if(!item.resource) return false;
        const auto& slice=*item.resource;
        const auto& decl=item.declaration;
        return cluster_valid_slice(slice) && slice.buffer==target.buffer && slice.allocation==target.allocation &&
            slice.buffer_generation==target.buffer_generation && slice.allocation_generation==target.allocation_generation &&
            slice.offset<=target.offset && slice.memory_offset<=target.memory_offset &&
            target.offset-slice.offset==target.memory_offset-slice.memory_offset &&
            target.offset-slice.offset<=slice.size && target.size<=slice.size-(target.offset-slice.offset) &&
            decl.buffer==target.buffer && !decl.pNext &&
            decl.srcQueueFamilyIndex==VK_QUEUE_FAMILY_IGNORED && decl.dstQueueFamilyIndex==VK_QUEUE_FAMILY_IGNORED &&
            (accesses(decl.srcAccessMask)&VK_ACCESS_SHADER_WRITE_BIT) && (accesses(decl.dstAccessMask)&dst)==dst;
    });
}

// The two captured mip levels are contiguous in one primary. Do not use an
// older reset/parent set when an unrecognized draw, transfer or barrier intervenes.
std::optional<PrivateCameraImageDependencies::Report::ClusterParents> cluster_parents(
    const R::Submission& s,const R::Submission::Execution& last) {
    using Exec=R::Submission::Execution;
    using Parents=PrivateCameraImageDependencies::Report::ClusterParents;
    constexpr std::array<unsigned,8> programs{7,4,5,6,7,1,2,3};
    constexpr auto read=VK_ACCESS_SHADER_READ_BIT;
    constexpr auto rw=read|VK_ACCESS_SHADER_WRITE_BIT;
    constexpr auto compute=VK_SHADER_STAGE_COMPUTE_BIT;
    constexpr auto storage=VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    constexpr auto uniform=VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
    if(last.ordinal<15 || last.ordinal>s.execution_order.size()) return {};
    const auto events=std::span(s.execution_order).subspan(last.ordinal-15,15);
    std::array<const R::RecordedCameraCommand*,8> calls{};
    std::array<const R::Submission::ReflectionClusterInputs*,8> inputs{};
    std::array<const R::BarrierCommand*,7> barriers{};
    Parents proof{};
    for(size_t n=0;n<15;++n) {
        const auto& e=events[n];
        if(e.ordinal!=events.front().ordinal+n || e.batch!=last.batch || e.recording!=last.recording ||
            e.command!=last.command || e.inherited_scope || e.execute_event || (n && e.event<=events[n-1].event)) return {};
        const auto& rec=*e.recording;
        if(n%2) {
            if(e.kind!=Exec::Kind::Barrier || e.index>=rec.barriers.size() || rec.barriers[e.index].order!=e.event) return {};
            const auto& b=rec.barriers[e.index];
            if(!b.memory.empty() || !b.images.empty() || !b.private_buffers.empty() ||
                std::ranges::any_of(b.buffers,[](const auto& i){return !i.resource || i.declaration.pNext ||
                    i.declaration.srcQueueFamilyIndex!=VK_QUEUE_FAMILY_IGNORED ||
                    i.declaration.dstQueueFamilyIndex!=VK_QUEUE_FAMILY_IGNORED;})) return {};
            barriers[n/2]=&b;
            continue;
        }
        const size_t i=n/2;
        const auto program=programs[i];
        const auto snapshot=s.submitted_reflection_clusters.find(e.ordinal);
        if(e.kind!=Exec::Kind::Shader || e.index>=rec.calls.size() || snapshot==s.submitted_reflection_clusters.end()) return {};
        const auto& call=rec.calls[e.index];
        if(call.order!=e.event || call.kind!=R::ShaderCommand::Dispatch || call.reflection_cluster_pass!=program ||
            !call.potential_work || !call.access_reflected || !call.buffer_bindings_complete || !call.image_bindings_complete ||
            !call.images || !call.images->empty() || call.inside_render_pass ||
            call.dispatch!=std::array{program==7 ? 1u : program>=4 ? 270u : 1080u,1u,1u}) return {};
        inputs[i]=&snapshot->second;calls[i]=&call;
        const PrivateCameraImageDependencies::Operation op{reinterpret_cast<uintptr_t>(s.queue),s.sequence,
            reinterpret_cast<uintptr_t>(e.command),rec.generation,e.event,e.ordinal};
        if(i==0 || i==4) proof.resets[i/4]=op;
        else if(i<4) proof.writers[i-1]=op;
    }
    const auto first=cluster_slot(*calls[0],44,4,compute,storage,false);
    const auto reset=cluster_slot(*calls[4],44,4,compute,storage,false);
    if(!first || !reset || calls[0]->buffers.size()!=1 || calls[4]->buffers.size()!=1 ||
        cluster_slice(*first)!=cluster_slice(*reset)) return {};
    const auto counter=cluster_slice(*first);
    if(!cluster_barrier(*barriers[0],counter,rw) || !cluster_barrier(*barriers[3],counter,VK_ACCESS_SHADER_WRITE_BIT) ||
        !cluster_barrier(*barriers[4],counter,rw)) return {};
    std::array<R::BufferSlice,5> targets{};
    targets[4]=counter;
    for(size_t i=1;i<=3;++i) {
        const auto& coarse=*calls[i];const auto& fine=*calls[i+4];
        const auto operand=[&](const auto& call,uint32_t slot,VkDeviceSize size,bool sampled,bool ubo=false) {
            const auto* a=cluster_slot(call,slot,size,compute,ubo ? uniform : storage,sampled);
            return a ? cluster_slice(*a) : R::BufferSlice{};
        };
        const auto same_input=[&](uint32_t slot,VkDeviceSize size,bool ubo) {
            const auto a=operand(coarse,slot,size,true,ubo);
            return a.buffer && a==operand(fine,slot,size,true,ubo);
        };
        const std::array<R::BufferSlice,4> cur{operand(coarse,46,103680,false),operand(coarse,44,4000016,false),
            operand(fine,46,829440,false),operand(fine,44,4000016,false)};
        if(i==1) std::copy(cur.begin(),cur.end(),targets.begin());
        if(!std::equal(cur.begin(),cur.end(),targets.begin()) ||
            operand(fine,26,103680,true)!=cur[0] || operand(fine,25,4000016,true)!=cur[1] ||
            operand(fine,45,4,false)!=counter || operand(coarse,45,4,false)!=counter ||
            !same_input(53,320,true) || !same_input(54,std::array{57344u,18432u,65520u}[i-1],true) ||
            (i==1 && !same_input(29,32768,false))) return {};
        for(size_t n=0;n<targets.size();++n) {
            if(!cluster_valid_slice(targets[n])) return {};
            for(size_t j=0;j<n;++j) if(cluster_overlaps(targets[n],targets[j])) return {};
            for(const auto* call:{&coarse,&fine}) for(const auto& input:call->buffers)
                if(input.read_only && input.binding!=25 && input.binding!=26 &&
                    cluster_overlaps(cluster_slice(input),targets[n])) return {};
        }
        for(size_t n=0;n<2;++n)
            if(!cluster_barrier(*barriers[i==3 ? 4 : i],cur[n],i==3 ? read : rw)) return {};
        if(i<3 && !cluster_barrier(*barriers[i],counter,rw)) return {};
        const auto& a=*inputs[i];const auto& b=*inputs[i+4];
        if(a.applied!=inputs[1]->applied || b.applied!=inputs[1]->applied) return {};
        const auto fill=reflection_operand<std::array<uint32_t,16>>(a.fill,0);
        const auto child=reflection_operand<std::array<uint32_t,16>>(b.fill,0);
        if(fill[0]!=18 || fill[1]!=10 || fill[2]!=24 || fill[4]!=2 || fill[5]!=2 || fill[6]!=2 ||
            fill[7]!=1 || fill[8]!=i-1 || fill[9]!=child[9] || fill[9]>std::array{512u,128u,819u}[i-1] ||
            fill[10]!=1000000 || fill[11] || fill[12] || fill[13]!=1 || fill[14] || fill[15] ||
            !reflection_cluster_same_grid(a.grid,b.grid) || (i==2 && a.probes!=b.probes)) return {};
        float prev{};
        for(size_t z=0;z<24;++z) {
            const float parent=reflection_operand<float>(a.fill,64+4*z);
            const float lo=reflection_operand<float>(b.fill,64+8*z);
            const float hi=reflection_operand<float>(b.fill,68+8*z);
            if(!std::isfinite(parent) || !std::isfinite(lo) || !std::isfinite(hi) || !(prev<lo && lo<hi) ||
                std::abs(parent-hi)>1e-5f*hi) return {};
            prev=hi;
        }
    }
    proof.cells_list_counter={targets[0],targets[1],counter};
    return proof;
}
}

void PrivateCameraImageDependencies::cluster_waits(const R::Submission& s,uint32_t batch) {
    if(!m_clusters || m_clusters->passes!=3 || batch>=s.batches.size() || !s.legacy_sync) return;
    auto& c=*m_clusters;
    const auto& b=s.batches[batch];
    if(b.waits.size()!=b.wait_stages.size()) return;
    for(const auto& edge:b.binary_waits) {
        if(!edge.semaphore || !edge.generation || edge.wait!=Position{s.queue,s.sequence,s.family,batch} ||
            edge.signal.family!=c.position.family || edge.signal.queue!=c.position.queue ||
            edge.wait.queue==c.position.queue || !covered(c.position,edge.signal) || edge.signal.submit>=s.sequence) continue;
        const auto it=std::find(b.waits.begin(),b.waits.end(),edge.semaphore);
        if(it==b.waits.end() || std::find(std::next(it),b.waits.end(),edge.semaphore)!=b.waits.end() ||
            !(b.wait_stages[size_t(it-b.waits.begin())]&(VK_PIPELINE_STAGE_ALL_COMMANDS_BIT|
                VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT|VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT))) continue;
        if(c.imports.size()==8) {m_clusters.reset();return;}
        c.imports.push_back(edge);
    }
}

void PrivateCameraImageDependencies::cluster_execution(const R::Submission& s,const R::Submission::Execution& e,
    Operation op,Report& report,const std::optional<PrivateCameraImageLineage::Camera>& cluster_eye) {
    using Exec=R::Submission::Execution::Kind;
    const auto& rec=*e.recording;
    if(m_clusters && e.kind==Exec::Barrier && e.index<rec.barriers.size()) {
        const auto& barrier=rec.barriers[e.index];
        for(const auto& b:barrier.buffers) if(b.declaration.srcQueueFamilyIndex!=b.declaration.dstQueueFamilyIndex &&
            (!b.resource || std::any_of(m_clusters->outputs.begin(),m_clusters->outputs.end(),[&](const auto& a){
                return cluster_overlaps(*b.resource,cluster_slice(a));
            }))) {m_clusters.reset();return;}
        auto& c=*m_clusters;
        if(c.passes!=3 && same_recording(c.writers[c.passes-1],op) && barrier.declarations_complete &&
            !barrier.inside_render_pass && !barrier.flags &&
            (stages(barrier.source_stages)&VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT) &&
            (stages(barrier.destination_stages)&VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT)) {
            for(size_t n{};n<c.outputs.size();++n) {
                const auto target=cluster_slice(c.outputs[n]);
                if(cluster_barrier(barrier,target,VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT)) c.barriers|=1u<<n;
            }
        }
        return;
    }
    if(e.kind==Exec::BufferWrite && m_clusters && e.index<rec.buffer_writes.size()) {
        const auto& write=rec.buffer_writes[e.index].resource;
        if(!write || std::any_of(m_clusters->outputs.begin(),m_clusters->outputs.end(),[&](const auto& a){
            return cluster_overlaps(*write,cluster_slice(a));
        })) m_clusters.reset();
        return;
    }
    if(e.kind!=Exec::Shader || e.index>=rec.calls.size()) return;
    const auto& call=rec.calls[e.index];
    if(!call.potential_work) return;
    const auto pass=call.reflection_cluster_pass;
    if(pass>=1 && pass<=3) {
        const auto found=s.submitted_reflection_clusters.find(e.ordinal);
        constexpr auto storage=VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
        constexpr auto compute=VK_SHADER_STAGE_COMPUTE_BIT;
        const auto* cells=cluster_slot(call,46,829440,compute,storage,false);
        const auto* list=cluster_slot(call,44,4000016,compute,storage,false);
        const auto* counter=cluster_slot(call,45,4,compute,storage,false);
        const auto bad=[&]{m_clusters.reset();};
        if(!cells || !list || !counter || found==s.submitted_reflection_clusters.end() ||
            !call.access_reflected || !call.buffer_bindings_complete || e.inherited_scope || e.execute_event ||
            call.inside_render_pass || call.dispatch!=std::array{1080u,1u,1u} ||
            cluster_overlaps(cluster_slice(*cells),cluster_slice(*list)) ||
            cluster_overlaps(cluster_slice(*list),cluster_slice(*counter)) ||
            cluster_overlaps(cluster_slice(*cells),cluster_slice(*counter))) {bad();return;}
        const auto& a=found->second;
        const auto fill=reflection_operand<std::array<uint32_t,16>>(a.fill,0);
        if(fill[0]!=36 || fill[1]!=20 || fill[2]!=48 || fill[4]!=1 || fill[5]!=1 || fill[6]!=1 || fill[7] ||
            fill[8]!=pass-1u || fill[10]!=1000000 || fill[11] || fill[12] || fill[13] || fill[14] || fill[15] ||
            (pass==2 && (a.probes.size()!=cluster_probe_bytes || fill[9]>reflection_probe_rows))) {bad();return;}
        if(pass==1) {
            m_clusters=ClusterWrites{};
            m_clusters->outputs={*cells,*list,*counter};
            m_clusters->inputs.grid=a.grid;
            m_clusters->eye=(a.applied==cluster_eye ? a.applied : std::nullopt);
        } else if(!m_clusters || m_clusters->passes!=pass-1u || m_clusters->barriers!=7 ||
            !same_recording(m_clusters->writers[pass-2],op) ||
            m_clusters->position!=Position{s.queue,s.sequence,s.family,e.batch} ||
            cluster_slice(m_clusters->outputs[0])!=cluster_slice(*cells) ||
            cluster_slice(m_clusters->outputs[1])!=cluster_slice(*list) ||
            cluster_slice(m_clusters->outputs[2])!=cluster_slice(*counter) ||
            !reflection_cluster_same_grid(m_clusters->inputs.grid,a.grid)) {bad();return;}
        auto& c=*m_clusters;
        c.passes=pass;c.writers[pass-1]=op;c.barriers=0;c.position={s.queue,s.sequence,s.family,e.batch};
        if(pass==2) {c.inputs.probes=a.probes;c.probe_count=fill[9];}
        if(pass==3) c.parents=cluster_parents(s,e);
        return;
    }
    if(!m_clusters) return;
    if(const auto* skin=skinning_footprint(s,e,call)) {
        if(std::ranges::any_of(*skin,[&](const auto& b){
            return std::ranges::any_of(m_clusters->outputs,[&](const auto& a){
                return cluster_overlaps(cluster_slice(a),b);
            });
        })) m_clusters.reset();
        return;
    }
    if(!call.access_reflected || !call.buffer_bindings_complete ||
        std::any_of(call.buffers.begin(),call.buffers.end(),[&](const auto& b){
            return !b.read_only && std::any_of(m_clusters->outputs.begin(),m_clusters->outputs.end(),[&](const auto& a){
                return cluster_overlaps(cluster_slice(a),cluster_slice(b));
            });
        })) {m_clusters.reset();return;}
    const auto& c=*m_clusters;
    if(c.passes!=3 || !call.scene_zone_reflection || !e.draw_bindings_current || report.reflection_clusters.size()>=32) return;
    constexpr auto fragment=VK_SHADER_STAGE_FRAGMENT_BIT;
    constexpr auto storage=VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    const auto* cells=cluster_slot(call,24,829440,fragment,storage,true);
    const auto* list=cluster_slot(call,25,4000016,fragment,storage,true);
    const auto shared=[&](const auto& access) {
        if(c.position.family==s.family) return true;
        if(access.concurrent_family_count<2 || access.concurrent_family_count>access.concurrent_families.size()) return false;
        const auto f=std::span(access.concurrent_families).first(access.concurrent_family_count);
        return std::ranges::find(f,c.position.family)!=f.end() && std::ranges::find(f,s.family)!=f.end();
    };
    const auto wait=std::find_if(c.imports.rbegin(),c.imports.rend(),[&](const auto& edge){
        return covered(edge.wait,{s.queue,s.sequence,s.family,e.batch});
    });
    if(!cells || !list || wait==c.imports.rend() || cluster_slice(c.outputs[0])!=cluster_slice(*cells) ||
        cluster_slice(c.outputs[1])!=cluster_slice(*list) || !shared(c.outputs[0]) || !shared(c.outputs[1])) return;
    Report::ReflectionClusters proof{op,c.writers,{cluster_slice(*cells),cluster_slice(*list)},*wait};
    proof.parents=c.parents;
    constexpr auto uniform=VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
    const auto* grid=cluster_slot(call,52,1840,fragment,uniform,true);
    const auto* probes=cluster_slot(call,54,reflection_probe_bytes,fragment,uniform,true);
    if(const auto& p=call.reflection_probes; proof.parents && p && c.eye==p->camera && grid && probes && call.reflection_lens &&
        submitted_packed_command(s,e) && s.replacement->camera==p->camera && cluster_slice(*grid)==p->cluster &&
        cluster_slice(*probes)==p->probes && grid->buffer==p->cluster_upload.buffer() && probes->buffer==p->probe_upload.buffer()) {
        const auto bytes=p->cluster_upload.uploaded_bytes();
        if(bytes.size()==1840 && reflection_cluster_same_grid(c.inputs.grid,bytes.subspan(1520)) &&
            reflection_probe_pair(c.inputs.probes,p->probe_upload.uploaded_bytes(),0,call.reflection_lens->lane,c.probe_count))
            proof.probe_eye=p->camera;
    }
    report.reflection_clusters.push_back(std::move(proof));
}

bool PrivateCameraImageDependencies::keep_alpha_after_rejection(const R::Submission& submit,uint64_t first) {
    if(m_alpha_textures.empty() || submit.replacement || !submit.legacy_sync || !first ||
        first>submit.execution_order.size() || submit.execution_order.size()-first>=512) return false;
    using K=R::Submission::Execution::Kind;
    const auto image_known=[](const R::ImageSlice& i) {
        return i.image && i.image_generation && (i.swapchain || (i.allocation && i.allocation_generation &&
            i.memory_size && i.memory_size<=UINT64_MAX-i.memory_offset));
    };
    const auto invalidate=[&](const R::ImageSlice& i) {
        if(!image_known(i)) return false;
        invalidate_alpha(i,false,true);
        return true;
    };
    const auto buffer=[&](const R::BufferSlice& b) {
        if(!cluster_valid_slice(b)) return false;
        R::ImageSlice alias;alias.allocation=b.allocation;alias.allocation_generation=b.allocation_generation;
        alias.memory_offset=b.memory_offset;alias.memory_size=b.size;
        invalidate_alpha(alias);
        return true;
    };
    const auto attachments=[&](const auto& scope) {
        return scope && !scope->has_opaque_alias && std::ranges::all_of(scope->attachments,[&](const auto& a) {
            return invalidate(a.image);
        });
    };
    const auto barrier=[&](const R::BarrierCommand& b,const R::Submission::Execution& e,Op op,bool certify) {
        if(!b.declarations_complete || std::ranges::any_of(b.memory,[](const auto& d){return d.pNext!=nullptr;}))
            return false;
        for(const auto& i:b.buffers) {
            const auto& d=i.declaration;
            if(d.pNext || !i.resource || (d.srcQueueFamilyIndex!=d.dstQueueFamilyIndex && !buffer(*i.resource))) return false;
        }
        return std::ranges::all_of(b.images,[&](const auto& i) {
            const auto& d=i.declaration;
            if(!i.resource || !image_known(*i.resource) || d.pNext) return false;
            if(certify && !b.inside_render_pass && !b.flags && !e.inherited_scope &&
                d.srcQueueFamilyIndex==VK_QUEUE_FAMILY_IGNORED && d.dstQueueFamilyIndex==VK_QUEUE_FAMILY_IGNORED) {
                alpha_barrier(b,i,op,{submit.queue,submit.sequence,submit.family,e.batch});
                return true;
            }
            if(d.oldLayout==d.newLayout && d.oldLayout!=VK_IMAGE_LAYOUT_UNDEFINED &&
                d.srcQueueFamilyIndex==d.dstQueueFamilyIndex) return true;
            return invalidate(*i.resource);
        });
    };
    // A failed graph report is not a write. The original submission still ran,
    // so account for all possible writes the main graph did not finish visiting.
    for(size_t n=size_t(first-1);n<submit.execution_order.size();++n) {
        const auto& e=submit.execution_order[n];
        if(!e.recording || !e.recording->generation || !e.command || !e.event ||
            e.ordinal!=n+1 || e.batch>=submit.batches.size()) return false;
        const Op op{reinterpret_cast<uintptr_t>(submit.queue),submit.sequence,reinterpret_cast<uintptr_t>(e.command),
            e.recording->generation,e.event,e.ordinal};
        m_alpha_current_operation=op;
        const auto& r=*e.recording;
        const auto get=[&](const auto& entries) {
            return e.index<entries.size() && entries[e.index].order==e.event ? &entries[e.index] : nullptr;
        };
        switch(e.kind) {
        case K::Shader: {
            const auto* call=get(r.calls);
            if(!call) return false;
            if(!call->potential_work) break;
            if(!call->access_reflected || call->packed_replay || call->packed_world_transaction || call->temporal_redirection ||
                call->hbao_replacement || call->cluster_replacement || call->ssr_ray || call->ssr_reset ||
                !call->redirections.empty()) return false;
            const auto scope=call->render_scope ? call->render_scope : e.inherited_scope;
            if(call->inside_render_pass || scope) {
                if(!attachments(scope)) return false;
                if(call->attachment_writes_only) break;
            }
            if(const auto* skin=skinning_footprint(submit,e,*call)) {
                if(!std::ranges::all_of(*skin,buffer)) return false;
                break;
            }
            if(!call->buffer_bindings_complete || !call->image_bindings_complete || !call->images) return false;
            for(const auto& b:call->buffers) if(!b.read_only && (b.update_after_bind || !buffer(cluster_slice(b)))) return false;
            for(const auto& i:*call->images) if(!i.read_only && (i.update_after_bind || !invalidate(i.image))) return false;
            break;
        }
        case K::RenderPass: {
            const auto* b=get(r.render_passes);
            if(!b || (!b->before && !b->after) || (b->before && !attachments(b->before)) ||
                (b->after && !attachments(b->after))) return false;
            break;
        }
        case K::Barrier: {
            const auto* b=get(r.barriers);
            if(!b || !barrier(*b,e,op,true)) return false;
            break;
        }
        case K::BufferWrite: {
            const auto* b=get(r.buffer_writes);
            if(!b || !b->resource || !buffer(*b->resource)) return false;
            break;
        }
        case K::Transfer: {
            const auto* t=get(r.transfers);
            if(!t || !t->resources_complete || t->resources.empty() ||
                !std::ranges::all_of(t->resources,[&](const auto& pair){return image_known(pair.second);})) return false;
            const bool direct=t->kind==R::ImageTransfer::Kind::Copy && !e.inherited_scope;
            for(const auto& pair:t->resources) invalidate_alpha(pair.second,false,!direct);
            if(direct) alpha_copy(*t,op,{submit.queue,submit.sequence,submit.family,e.batch});
            break;
        }
        case K::ImageMutation: {
            const auto* m=get(r.image_mutations);
            if(!m || !m->resources_complete) return false;
            using MK=R::ImageMutation::Kind;
            if(m->kind==MK::EventSet || m->kind==MK::EventReset) break;
            if(m->kind==MK::EventWait) {
                if(!m->event_dependency || !barrier(*m->event_dependency,e,op,false)) return false;
            } else if(m->kind==MK::Attachments) {
                if(!attachments(m->render_scope ? m->render_scope : e.inherited_scope)) return false;
            } else if(m->kind==MK::BufferUpload && !e.inherited_scope) {
                if(!m->source || !cluster_valid_slice(*m->source) || m->images.empty() ||
                    m->images.size()!=m->regions.size() || !std::ranges::all_of(m->images,image_known)) return false;
                for(const auto& i:m->images) invalidate_alpha(i);
                alpha_upload(*m,op);
            } else if(m->images.empty() || !std::ranges::all_of(m->images,invalidate)) return false;
            break;
        }
        default: return false;
        }
    }
    return true;
}

PrivateCameraImageDependencies::Report PrivateCameraImageDependencies::submitted(const R::Submission& submit,bool trace_scene_zone,
    std::optional<PrivateCameraImageLineage::Camera> cluster_eye) try {
    m_trace_scene_zone=trace_scene_zone;m_trace_kind.reset();
    m_alpha_current_family=submit.family;
    m_alpha_current_operation={reinterpret_cast<uintptr_t>(submit.queue),submit.sequence};
    m_alpha_current_fence=submit.fence;
    observe_alpha_submit(submit);
    Report report;report.submission=submit.sequence;
    if(!submit.sequence || submit.sequence<=m_submit || !submit.queue || submit.result!=VK_SUCCESS || !submit.recordings_current ||
        submit.execution_order.size()>65536 || submit.batches.size()>256 ||
        (m_queue && m_queue!=submit.queue && !submit.legacy_sync)) {
        report.failure=!submit.sequence || submit.sequence<=m_submit ? "submit-sequence" :
            !submit.queue ? "unknown-queue" : submit.result!=VK_SUCCESS ? "submit-failed" :
            !submit.recordings_current ? "incomplete-command-recordings" :
            submit.execution_order.size()>65536 || submit.batches.size()>256 ? "submit-budget" :
            "queue-change-without-sync-observation";
        clear_images(false,report.failure);m_clusters.reset();m_acquisitions.clear();m_queue=VK_NULL_HANDLE;m_previous_legacy_sync=false;
        m_submit=std::max(m_submit,submit.sequence);return report;
    }
    if(m_previous_legacy_sync && !submit.legacy_sync) clear_images(false,"sync-observation-lost");
    if(!submit.legacy_sync) m_clusters.reset();
    // Complete foreign submissions only revoke the slices they may touch.
    // This preserves ordinary same-queue dependencies over intervening compute
    // submits without letting a consumer inherit availability on another queue.
    m_submit=submit.sequence;m_queue=submit.queue;m_previous_legacy_sync=submit.legacy_sync;report.valid=true;
    if(submit.acquisitions.size()>4096) {reset();return {};}
    std::map<VkImage,R::Submission::Acquisition> acquired;
    if(submit.acquisitions_complete) for(const auto& a:submit.acquisitions) {
        if(!a.image || !a.swapchain || !a.sequence || !a.generation || !acquired.emplace(a.image,a).second) {report.valid=false;break;}
    }
    for(const auto handle:m_swapchain_images) {
        auto& s=m_images.at(handle);
        const auto old=m_acquisitions.find(handle),next=acquired.find(handle);
        if(old==m_acquisitions.end() || next==acquired.end() || old->second.generation!=next->second.generation ||
            old->second.sequence!=next->second.sequence || old->second.swapchain!=next->second.swapchain ||
            next->second.swapchain!=s.image.swapchain || next->second.index!=s.image.swapchain_index) unknown(s.image,report);
    }
    m_acquisitions=std::move(acquired);
    if(!report.valid) {clear_images(false,"invalid-acquisition");m_clusters.reset();return report;}
    using Color=PrivateAttachmentColor;
    struct ActiveColor {
        std::shared_ptr<const R::RenderPassScope> scope;
        Read load;
        Color mode{Color::NoRgbWrite};
    };
    std::optional<ActiveColor> active_color;
    struct ActiveVelocity {
        std::shared_ptr<const R::RenderPassScope> scope;
        const R::Attachment* attachment{};
        Op begin;
        std::optional<Read> load;
        std::vector<Op> draws;
        bool full_neutral{};
    };
    std::optional<ActiveVelocity> active_velocity;
    struct ActiveDepth {
        std::shared_ptr<const R::RenderPassScope> scope;
        std::optional<Read> sample;
        bool full_footprint{};
    };
    std::optional<ActiveDepth> active_depth;
    struct ActiveMip0 {
        Op begin;
        std::shared_ptr<const R::RenderPassScope> scope;
        R::ImageSlice target;
        std::optional<Read> source;
        std::optional<R::Submission::Mip0Footprint> footprint;
        bool ssr{};
    };
    std::optional<ActiveMip0> active_mip0;
    struct ActiveSceneDepth {
        std::shared_ptr<const R::RenderPassScope> scope;
        R::ImageSlice depth;
        Op begin;
        std::optional<Read> load;
        std::vector<Op> draws;
        bool full_clear{};
    };
    std::optional<ActiveSceneDepth> active_scene_depth;
    std::optional<Report::WorldLoads> active_world;
    std::shared_ptr<const R::RenderPassScope> world_scope;
    struct ActiveZone {
        std::shared_ptr<const R::RenderPassScope> scope;
        Report::SceneZoneAccess load;
        VkImageLayout layout{};
    };
    std::optional<ActiveZone> active_zone;
    struct RasterScope {
        const R::RenderPassScope* scope{};
        Op begin;
        uint32_t batch{};
        VkSubpassContents contents{};
        bool unknown_outputs{};
    } raster;
    const auto attachment_only=[&](const R::Submission::Execution& e,const R::RecordedCameraCommand& call,Op op) {
        if(!raster.scope || raster.batch!=e.batch || !call.access_reflected || !call.attachment_writes_only ||
            (call.kind!=R::ShaderCommand::Draw && call.kind!=R::ShaderCommand::DrawIndexed &&
                call.kind!=R::ShaderCommand::DrawIndirect && call.kind!=R::ShaderCommand::DrawIndexedIndirect) ||
            call.packed_replay || call.packed_world_transaction || call.temporal_redirection || !call.redirections.empty()) return false;
        return e.inherited_scope ? e.inherited_scope.get()==raster.scope && e.execute_event && !call.render_scope &&
            raster.contents==VK_SUBPASS_CONTENTS_SECONDARY_COMMAND_BUFFERS &&
            reinterpret_cast<uintptr_t>(e.primary)==raster.begin.command && e.primary_recording==raster.begin.recording &&
            e.execute_event>raster.begin.event : call.inside_render_pass && call.render_scope.get()==raster.scope &&
            !e.execute_event && raster.contents==VK_SUBPASS_CONTENTS_INLINE && same_recording(raster.begin,op);
    };
    uint64_t ordinal{};
    uint32_t next_batch{};
    for(const auto& e:submit.execution_order) {
        if(!report.valid) break;
        report.failure_execution=e.ordinal;
        if(!e.recording || !e.recording->generation || !e.command || !e.event || e.ordinal!=++ordinal || e.batch>=submit.batches.size()) {
            report.valid=false;break;
        }
        if(e.batch+1<next_batch) {report.valid=false;break;}
        while(next_batch<=e.batch) {cluster_waits(submit,next_batch);accept_waits(submit,next_batch++);}
        m_position={submit.queue,submit.sequence,submit.family,e.batch};
        if(trace_scene_zone) m_trace_kind=e.kind;
        Op op{reinterpret_cast<uintptr_t>(submit.queue),submit.sequence,reinterpret_cast<uintptr_t>(e.command),e.recording->generation,e.event,e.ordinal};
        m_alpha_current_operation=op;
        if(submit.legacy_sync) cluster_execution(submit,e,op,report,cluster_eye);
        if(raster.unknown_outputs && e.kind!=R::Submission::Execution::Kind::Shader &&
            e.kind!=R::Submission::Execution::Kind::RenderPass) {
            report.failure="unproven-raster-scope-event";report.valid=false;break;
        }
        if(active_mip0 && (!same_recording(active_mip0->begin,op) || e.inherited_scope ||
            (e.kind!=R::Submission::Execution::Kind::RenderPass && e.kind!=R::Submission::Execution::Kind::Shader)))
            active_mip0.reset();
        if(e.kind==R::Submission::Execution::Kind::Barrier) {
            if(e.index>=e.recording->barriers.size() || e.recording->barriers[e.index].order!=e.event) {report.valid=false;break;}
            if(active_color) active_color.reset();
            active_velocity.reset();
            active_depth.reset();
            active_scene_depth.reset();
            barriers(e.recording->barriers[e.index],op,report);
        } else if(e.kind==R::Submission::Execution::Kind::RenderPass) {
            if(e.index>=e.recording->render_passes.size() || e.recording->render_passes[e.index].order!=e.event) {report.valid=false;break;}
            const auto& b=e.recording->render_passes[e.index];
            using Kind=R::RenderPassBoundary::Kind;
            if(raster.unknown_outputs) {
                if(b.kind!=Kind::End || b.before.get()!=raster.scope || b.after || e.batch!=raster.batch ||
                    e.inherited_scope || e.execute_event || !same_recording(raster.begin,op)) {
                    report.failure="unproven-raster-scope-end";report.valid=false;break;
                }
                // Retain the final layouts, but do not publish these STOREs as evidence of content.
                for(const auto& a:b.before->attachments) {
                    if(auto* s=state(depth_plane(a.image))) {
                        s->layout=a.description.finalLayout;s->layout_position=m_position;
                    }
                }
                raster={};
                continue;
            }
            raster={};
            if(!submit.replacement && b.kind==Kind::Begin && !b.before && b.after &&
                !b.after->subpass && b.after->single_subpass &&
                !e.inherited_scope && !e.execute_event)
                raster={b.after.get(),op,e.batch,b.contents};
            const auto first_read=report.reads.size();
            const auto mip0_finish=b.kind==Kind::End && active_mip0 && active_mip0->scope==b.before && active_mip0->source
                ? std::move(active_mip0) : std::nullopt;
            active_mip0.reset();
            if(b.kind==Kind::Begin && b.after && b.after->single_subpass && !b.after->subpass &&
                b.after->attachments.size()==2 && b.after->dependencies.empty() && b.clear_values.empty()) {
                const auto& all=b.after->attachments;
                const auto color=std::find_if(all.begin(),all.end(),[](const auto& a) {return a.roles==R::Color;});
                if(color!=all.end()) {
                    const auto& depth= (&all.front()==&*color) ? all.back() : all.front();
                    const bool ssr=color->image.format==VK_FORMAT_R16_SFLOAT &&
                        color->image.storage_format==VK_FORMAT_R16_SFLOAT &&
                        color->image.extent.width==960 && color->image.extent.height==540 &&
                        color->image.subresource.aspectMask==VK_IMAGE_ASPECT_COLOR_BIT;
                    if(!color->index && !color->color_slot && supported(color->image) && (ssr || pyramid_view(color->image)) &&
                        full_area(*b.after,color->image) && !color->description.flags &&
                        color->description.loadOp==VK_ATTACHMENT_LOAD_OP_LOAD &&
                        color->description.storeOp==VK_ATTACHMENT_STORE_OP_STORE &&
                        color->layout==VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL &&
                        color->description.initialLayout==color->layout && color->description.finalLayout==color->layout &&
                        depth.index==1 && depth.roles==R::DepthStencil && supported(depth.image) &&
                        depth.image.storage_format==VK_FORMAT_D32_SFLOAT && extent(depth.image.extent,color->image.extent) &&
                        !overlap(color->image,depth.image)) active_mip0=ActiveMip0{op,b.after,color->image,{},{},ssr};
                }
            }
            const auto depth_finish=b.kind==Kind::End && active_depth && active_depth->scope==b.before && active_depth->sample
                ? active_depth : std::nullopt;
            active_depth.reset();
            std::optional<ActiveSceneDepth> scene_depth;
            if(b.kind==Kind::End && active_scene_depth && active_scene_depth->scope==b.before) {
                const auto* old=state(active_scene_depth->depth);
                if(active_scene_depth->full_clear ||
                    (old && old->write && active_scene_depth->load && old->write->version==active_scene_depth->load->source.version))
                    scene_depth=std::move(active_scene_depth);
            }
            active_scene_depth.reset();
            if(b.kind==Kind::Begin && b.after && b.after->single_subpass && !b.after->subpass &&
                b.after->attachments.size()<=8) {
                const auto& all=b.after->attachments;
                for(const auto& a:all) {
                    constexpr auto both=VK_IMAGE_ASPECT_DEPTH_BIT|VK_IMAGE_ASPECT_STENCIL_BIT;
                    if(a.roles!=R::DepthStencil || !raw_depth(a.image) || a.image.subresource.aspectMask!=both ||
                        a.image.format!=VK_FORMAT_D32_SFLOAT_S8_UINT || !full_area(*b.after,a.image) || a.description.flags ||
                        a.description.storeOp!=VK_ATTACHMENT_STORE_OP_STORE || a.description.stencilStoreOp!=VK_ATTACHMENT_STORE_OP_STORE ||
                        a.description.loadOp!=a.description.stencilLoadOp ||
                        !std::all_of(all.begin(),all.end(),[&](const auto& other) {
                            return &other==&a || (other.roles==R::Color && other.image.allocation && other.image.memory_size &&
                                !overlap(other.image,a.image));
                        })) continue;
                    const auto plane=depth_plane(a.image);
                    if(a.description.loadOp==VK_ATTACHMENT_LOAD_OP_CLEAR && a.index<b.clear_values.size()) {
                        const float depth=b.clear_values[a.index].depthStencil.depth;
                        if(depth>=0 && depth<=1) active_scene_depth=ActiveSceneDepth{b.after,plane,op,{}, {},true};
                    } else if(a.description.loadOp==VK_ATTACHMENT_LOAD_OP_LOAD && a.layout==a.description.initialLayout) {
                        const auto prior=report.reads.size();
                        read(plane,op,VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT,VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT,
                            a.layout,report);
                        if(report.reads.size()==prior+1) active_scene_depth=ActiveSceneDepth{b.after,plane,op,report.reads.back()};
                    }
                }
            }
            if(b.kind==Kind::Begin && b.after && b.after->single_subpass && !b.after->subpass &&
                b.after->attachments.size()==1 && b.after->dependencies.empty()) {
                const auto& a=b.after->attachments.front();
                if(a.roles==R::DepthStencil && !a.index && raw_depth(a.image) &&
                    a.image.format==VK_FORMAT_D32_SFLOAT && full_area(*b.after,a.image) &&
                    !a.description.flags && a.description.loadOp==VK_ATTACHMENT_LOAD_OP_LOAD &&
                    a.description.storeOp==VK_ATTACHMENT_STORE_OP_STORE &&
                    a.layout==VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL &&
                    a.layout==a.description.initialLayout && a.layout==a.description.finalLayout)
                    active_depth=ActiveDepth{b.after};
            }
            std::optional<ActiveVelocity> velocity;
            if(b.kind==Kind::End && active_velocity && active_velocity->scope==b.before && !active_velocity->draws.empty()) {
                const auto* s=state(active_velocity->attachment->image);
                if(active_velocity->load && (!s || !s->write || s->write->version!=active_velocity->load->source.version))
                    active_velocity->load.reset();
                velocity=std::move(active_velocity);
            }
            active_velocity.reset();
            if(b.kind==Kind::Begin && b.after && b.after->single_subpass && !b.after->subpass &&
                b.after->attachments.size()<=8) {
                const auto candidate=[](const R::Attachment& a) {
                    return a.roles==R::Color && a.color_slot<8 && a.image.format==VK_FORMAT_R16G16_SFLOAT &&
                        a.image.storage_format==a.image.format && !a.description.flags &&
                        a.description.loadOp==VK_ATTACHMENT_LOAD_OP_LOAD && a.description.storeOp==VK_ATTACHMENT_STORE_OP_STORE &&
                        a.layout==a.description.initialLayout &&
                        (a.layout==VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL || a.layout==VK_IMAGE_LAYOUT_GENERAL);
                };
                const auto& all=b.after->attachments;
                const auto a=std::find_if(all.begin(),all.end(),candidate);
                if(a!=all.end() && supported(a->image) && !a->image.swapchain && full_area(*b.after,a->image) &&
                    std::all_of(all.begin(),all.end(),[&](const auto& other) {
                        return &other==&*a || ((other.roles==R::Color || other.roles==R::DepthStencil) &&
                            !candidate(other) && other.image.allocation && other.image.allocation_generation &&
                            other.image.memory_size && !overlap(a->image,other.image) &&
                            (other.roles!=R::Color || other.color_slot!=a->color_slot));
                    })) {
                    active_velocity=ActiveVelocity{b.after,&*a,op};
                    const auto count=report.reads.size();
                    read(a->image,op,VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,VK_ACCESS_COLOR_ATTACHMENT_READ_BIT,
                        a->layout,report);
                    if(report.reads.size()>count) active_velocity->load=report.reads.back();
                }
            }
            std::optional<ActiveColor> finishing;
            if(b.kind==Kind::End && active_color && active_color->scope==b.before) {
                const auto* s=state(active_color->load.accessed_image);
                if(s && s->layout==VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL &&
                    s->write && s->write->version==active_color->load.source.version) finishing=std::move(active_color);
            }
            active_color.reset();
            if(b.kind==Kind::Begin && b.after && !b.after->subpass &&
                b.after->attachments.size()>=1 && b.after->attachments.size()<=2) {
                const auto& attachments=b.after->attachments;
                const auto color=std::find_if(attachments.begin(),attachments.end(),[](const auto& a){return a.roles==R::Color;});
                if(color!=attachments.end() && supported(color->image) &&
                    color->image.format==VK_FORMAT_R16G16B16A16_SFLOAT && color->image.storage_format==color->image.format &&
                    full_area(*b.after,color->image) && color->description.loadOp==VK_ATTACHMENT_LOAD_OP_LOAD &&
                    color->description.storeOp==VK_ATTACHMENT_STORE_OP_STORE &&
                    color->description.initialLayout==VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL &&
                    color->layout==VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL &&
                    std::all_of(attachments.begin(),attachments.end(),[&](const auto& a) {
                        return &a==&*color || (a.roles==R::DepthStencil && a.image.allocation &&
                            a.image.allocation_generation && a.image.memory_size && !overlap(a.image,color->image));
                    })) {
                    const auto count=report.reads.size();
                    read(color->image,op,VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,VK_ACCESS_COLOR_ATTACHMENT_READ_BIT,
                        color->description.initialLayout,report);
                    if(report.reads.size()>count) active_color=ActiveColor{b.after,report.reads.back()};
                }
            }
            const auto first_write=report.writes.size();
            const bool walking_begin=b.kind==Kind::Begin && b.after && walking_load_scope(*b.after);
            const auto packed_begin=b.kind==Kind::Begin && b.after && submit.replacement &&
                submit.replacement->actual==e.command && submit.replacement->lifetime_tracked ?
                PrivateSceneZoneScope::packed_attachment_index(*b.after) : std::nullopt;
            auto finished_zone=std::move(active_zone);
            active_zone.reset();
            if(trace_scene_zone && b.kind==Kind::Begin && b.after && report.scene_zone.size()<64) {
                if(const auto match=scene_zone_slot(*b.after,walking_begin)) {
                    const auto it=std::find_if(b.after->attachments.begin(),b.after->attachments.end(),[&](const auto& a) {
                        return a.index==match->second;
                    });
                    if(it!=b.after->attachments.end() && it->layout==VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL &&
                        scene_zone_format(it->image)) {
                        auto* image=state(it->image);
                        if(image && walking_begin) image->scene_zone_world=true;
                        if(image && image->scene_zone_world)
                            active_zone=ActiveZone{b.after,scene_zone_access(match->first,it->image,op),it->layout};
                    }
                }
            }
            render_pass(b,op,report);
            // The replacement records one inline composite draw. Preserve an
            // independent LOAD and require that the private B5 snapshot was
            // copied from the same version, not merely from the same VkImage.
            const auto tail_call=[&](const R::Submission::Execution& draw,
                R::ReflectionAuxiliary phase=R::ReflectionAuxiliary::SubsurfaceComposite) -> const R::RecordedCameraCommand* {
                if(draw.kind!=R::Submission::Execution::Kind::Shader || !draw.draw_bindings_current ||
                    !submitted_packed_command(submit,draw) || draw.recording!=e.recording ||
                    draw.index>=draw.recording->calls.size()) return nullptr;
                const auto& call=draw.recording->calls[draw.index];
                return call.packed_replay && call.potential_work && call.access_reflected && call.image_bindings_complete &&
                    call.buffer_bindings_complete && call.images && call.order==draw.event &&
                    call.reflection_auxiliary==phase && call.inside_render_pass &&
                    call.kind==R::ShaderCommand::Draw && call.draw && call.draw->vertices==3 && call.draw->instances==1 &&
                    !call.draw->first_vertex && !call.draw->first_instance ? &call : nullptr;
            };
            const auto color=[&](const std::shared_ptr<const R::RenderPassScope>& scope) -> const R::Attachment* {
                if(!scope || !scope->single_subpass || scope->subpass || scope->attachments.size()!=2) return nullptr;
                const auto& a=scope->attachments[0];
                const auto& depth=scope->attachments[1];
                return !a.index && !a.color_slot && a.roles==R::Color && depth.roles==R::DepthStencil &&
                    supported(a.image) && full_area(*scope,a.image) && !overlap(a.image,depth.image) &&
                    a.image.format==VK_FORMAT_R16G16B16A16_SFLOAT && a.image.storage_format==a.image.format &&
                    !a.description.flags && a.description.loadOp==VK_ATTACHMENT_LOAD_OP_LOAD &&
                    a.description.storeOp==VK_ATTACHMENT_STORE_OP_STORE && a.layout==VK_IMAGE_LAYOUT_GENERAL &&
                    a.description.initialLayout==a.layout && a.description.finalLayout==a.layout ? &a : nullptr;
            };
            if(report.valid && submitted_packed_command(submit,e) && b.kind==Kind::Begin &&
                b.contents==VK_SUBPASS_CONTENTS_INLINE && e.ordinal<submit.execution_order.size()) {
                const auto& next=submit.execution_order[e.ordinal];
                const auto* call=tail_call(next);
                if(const auto* a=call && call->render_scope==b.after ? color(b.after) : nullptr)
                    read(a->image,op,VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                        VK_ACCESS_COLOR_ATTACHMENT_READ_BIT,a->layout,report);
                if(!call && next.kind==R::Submission::Execution::Kind::Shader && next.recording==e.recording &&
                    next.draw_bindings_current && submitted_packed_command(submit,next) &&
                    next.index<next.recording->calls.size() && b.after && b.after->single_subpass &&
                    !b.after->subpass && b.after->attachments.size()==2) {
                    const auto& reflection=next.recording->calls[next.index];
                    const auto& target=b.after->attachments[0];
                    const auto& depth=b.after->attachments[1];
                    if(reflection.scene_zone_reflection && reflection.packed_replay && reflection.render_scope==b.after &&
                        target.roles==R::Color && !target.index && !target.color_slot && supported(target.image) &&
                        target.image.format==VK_FORMAT_R32_UINT && target.image.storage_format==target.image.format &&
                        target.layout==VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL && target.description.initialLayout==target.layout &&
                        target.description.loadOp==VK_ATTACHMENT_LOAD_OP_LOAD && full_area(*b.after,target.image) &&
                        depth.index==1 && depth.roles==R::DepthStencil && !overlap(target.image,depth.image) &&
                        depth.image.storage_format==VK_FORMAT_D32_SFLOAT_S8_UINT &&
                        depth.image.subresource.aspectMask==(VK_IMAGE_ASPECT_DEPTH_BIT|VK_IMAGE_ASPECT_STENCIL_BIT) &&
                        depth.description.loadOp==VK_ATTACHMENT_LOAD_OP_LOAD &&
                        depth.description.stencilLoadOp==VK_ATTACHMENT_LOAD_OP_LOAD &&
                        depth.layout==depth.description.initialLayout && full_area(*b.after,depth.image)) {
                        read(target.image,op,VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                            VK_ACCESS_COLOR_ATTACHMENT_READ_BIT,target.layout,report);
                        read(depth_plane(depth.image),op,VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT,
                            VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT,depth.layout,report);
                    }
                }
            } else if(report.valid && submitted_packed_command(submit,e) && b.kind==Kind::End && e.ordinal>=3 &&
                report.sss_snapshots.size()<8) {
                const auto& opening=submit.execution_order[e.ordinal-3];
                const auto& drawn=submit.execution_order[e.ordinal-2];
                const auto* call=tail_call(drawn);
                const auto* a=call && call->render_scope==b.before ? color(b.before) : nullptr;
                if(a && opening.kind==R::Submission::Execution::Kind::RenderPass && opening.recording==e.recording &&
                    submitted_packed_command(submit,opening) && opening.index<opening.recording->render_passes.size() &&
                    opening.recording->render_passes[opening.index].kind==Kind::Begin &&
                    opening.recording->render_passes[opening.index].after==b.before) {
                    const auto retained=[&](const Read& r) {
                        return r.operation.submit==op.submit && r.operation.execution==opening.ordinal && !r.descriptor_read &&
                            r.stages==VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT && r.accesses==VK_ACCESS_COLOR_ATTACHMENT_READ_BIT &&
                            same(r.accessed_image,a->image);
                    };
                    const auto prior=std::find_if(report.reads.begin(),report.reads.end(),retained);
                    const auto is_b5=[](const R::ShaderImageAccess& i) {
                        return !i.set && i.binding==5 && !i.element && i.sampler_lod_zero && i.sampler &&
                            i.sampler_generation && i.read_only && !i.update_after_bind && i.stages==VK_SHADER_STAGE_FRAGMENT_BIT &&
                            i.type==VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER && i.layout==VK_IMAGE_LAYOUT_GENERAL;
                    };
                    const auto slot=std::find_if(call->images->begin(),call->images->end(),is_b5);
                    const auto sampled=[&](const Read& r) {
                        return slot!=call->images->end() && r.operation.submit==op.submit && r.operation.execution==drawn.ordinal &&
                            r.descriptor_read && !r.set && r.binding==5 && !r.element &&
                            r.stages==VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT && r.accesses==VK_ACCESS_SHADER_READ_BIT &&
                            r.descriptor_set==slot->descriptor_set && r.binding_generation==slot->binding_generation &&
                            r.descriptor_generation==slot->descriptor_generation && same(r.accessed_image,slot->image) &&
                            r.accessed_image.view==slot->image.view && r.accessed_image.view_generation==slot->image.view_generation;
                    };
                    const auto b5=std::find_if(report.reads.begin(),report.reads.end(),sampled);
                    const auto store=std::find_if(report.writes.begin()+first_write,report.writes.end(),
                        [&](const auto& w){return same(w.image,a->image);});
                    if(prior!=report.reads.end() && b5!=report.reads.end() && store!=report.writes.end() &&
                        std::count_if(call->images->begin(),call->images->end(),is_b5)==1 &&
                        !overlap(b5->accessed_image,a->image) &&
                        std::count_if(report.copies.begin(),report.copies.end(),[&](const auto& copy) {
                            return copy.output.version==b5->source.version && copy.output.operation==b5->source.operation &&
                                same_recording(copy.output.operation,prior->operation) && same(copy.output.image,b5->accessed_image) &&
                                copy.input.source.version==prior->source.version && same(copy.input.source.image,prior->source.image) &&
                                copy.input.token && before(copy.output.operation,b5->dependency) &&
                                before(b5->dependency,b5->operation);
                        })==1) {
                        auto& sss=report.sss_snapshots.emplace_back(
                            Report::SssSnapshotRead{*store,*prior,*b5,submit.replacement->camera,call->sss_camera});
                        const auto join_horizontal=[&] {
                            const auto b6_slot=[](const auto& img) {
                                return !img.set && img.binding==6 && !img.element;
                            };
                            const auto b6=std::find_if(call->images->begin(),call->images->end(),b6_slot);
                            if(!sss.camera || b6==call->images->end() || !b6->read_only || b6->update_after_bind ||
                                !b6->sampler_lod_zero || b6->stages!=VK_SHADER_STAGE_FRAGMENT_BIT ||
                                b6->type!=VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER || overlap(b6->image,a->image) ||
                                std::find_if(std::next(b6),call->images->end(),b6_slot)!=call->images->end()) return;
                            const auto horizontal_read=[&](const Read& r) {
                                return r.operation.submit==op.submit && r.operation.execution==drawn.ordinal &&
                                    r.descriptor_read && !r.set && r.binding==6 && !r.element &&
                                    r.stages==VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT && r.accesses==VK_ACCESS_SHADER_READ_BIT &&
                                    r.descriptor_set==b6->descriptor_set && r.binding_generation==b6->binding_generation &&
                                    r.descriptor_generation==b6->descriptor_generation && same(r.accessed_image,b6->image) &&
                                    r.accessed_image.view==b6->image.view && r.accessed_image.view_generation==b6->image.view_generation;
                            };
                            const auto visible=std::find_if(report.reads.begin(),report.reads.end(),horizontal_read);
                            if(visible==report.reads.end() || std::find_if(std::next(visible),report.reads.end(),horizontal_read)!=report.reads.end() ||
                                visible->source.operation.submit!=op.submit || visible->source.operation.execution<3 ||
                                visible->source.operation.execution>=opening.ordinal ||
                                !before(visible->source.operation,visible->dependency) ||
                                !before(visible->dependency,visible->operation)) return;
                            const auto& finish=submit.execution_order[visible->source.operation.execution-1];
                            const auto& filtered=submit.execution_order[finish.ordinal-2];
                            const auto& start=submit.execution_order[finish.ordinal-3];
                            const auto* h=tail_call(filtered,R::ReflectionAuxiliary::SubsurfaceHorizontal);
                            if(!h || h->sss_camera!=sss.camera || !h->render_scope || finish.recording!=e.recording ||
                                start.recording!=e.recording || !submitted_packed_command(submit,finish) ||
                                !submitted_packed_command(submit,start) || finish.kind!=R::Submission::Execution::Kind::RenderPass ||
                                start.kind!=R::Submission::Execution::Kind::RenderPass ||
                                finish.index>=e.recording->render_passes.size() || start.index>=e.recording->render_passes.size()) return;
                            const auto& end=e.recording->render_passes[finish.index];
                            const auto& begin=e.recording->render_passes[start.index];
                            if(end.kind!=Kind::End || end.before!=h->render_scope || begin.kind!=Kind::Begin ||
                                begin.contents!=VK_SUBPASS_CONTENTS_INLINE || begin.after!=h->render_scope ||
                                std::count_if(h->render_scope->attachments.begin(),h->render_scope->attachments.end(),[&](const auto& target) {
                                    return target.roles==R::Color && !target.color_slot && full_area(*h->render_scope,target.image) &&
                                        target.description.storeOp==VK_ATTACHMENT_STORE_OP_STORE &&
                                        same(target.image,visible->source.image) && target.image.view==visible->source.image.view &&
                                        target.image.view_generation==visible->source.image.view_generation;
                                })!=1) return;
                            sss.horizontal=*visible;
                            sss.horizontal_draw={op.queue,op.submit,op.command,op.recording,filtered.event,filtered.ordinal};
                        };
                        join_horizontal();
                    }
                }
            }
            if(active_world) {
                if(report.valid && b.kind==Kind::End && b.before==world_scope &&
                    active_world->begin.command==op.command && active_world->begin.recording==op.recording) {
                    active_world->end=op;
                    for(auto& slot:active_world->attachments) {
                        const auto plane=depth_plane(slot.image);
                        const auto stored=std::find_if(report.writes.begin()+first_write,report.writes.end(),
                            [&](const auto& w){return same(w.image,plane);});
                        if(stored!=report.writes.end()) slot.store=*stored;
                    }
                    if(report.world_loads.size()<64) report.world_loads.push_back(std::move(*active_world));
                }
                active_world.reset();world_scope.reset();
            }
            if(report.valid && (walking_begin || packed_begin)) {
                if(walking_begin || *packed_begin==4) {
                    active_world.emplace();active_world->begin=op;world_scope=b.after;
                }
                for(const auto& a:b.after->attachments) {
                    const auto depth=a.roles==R::DepthStencil;
                    const auto plane=depth_plane(a.image);
                    Report::WorldLoads::Attachment side;
                    auto& slot=active_world ? active_world->attachments[a.index] : side;
                    slot.image=a.image;slot.index=a.index;slot.required=a.image.subresource.aspectMask;
                    const auto from=report.reads.begin()+first_read;
                    const auto existing=std::find_if(from,report.reads.end(),[&](const auto& r) {
                        return !r.descriptor_read && r.operation==op && same(r.accessed_image,plane);
                    });
                    if(existing!=report.reads.end()) slot.load=*existing;
                    else {
                        const auto before=report.reads.size();
                        read(plane,op,depth ? VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT : VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                            depth ? VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT : VK_ACCESS_COLOR_ATTACHMENT_READ_BIT,a.layout,report);
                        if(report.reads.size()==before+1) slot.load=report.reads.back();
                    }
                    if(slot.load) {
                        slot.visible=plane.subresource.aspectMask;
                        if(depth && slot.load->source.paired_stencil_store) slot.visible|=VK_IMAGE_ASPECT_STENCIL_BIT;
                    }
                }
            }
            if(report.valid && active_zone) {
                auto& load=active_zone->load;
                if(walking_begin && active_world) load.visible=active_world->attachments[4].load;
                else {
                    const auto count=report.reads.size();
                    read(load.image,op,VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,VK_ACCESS_COLOR_ATTACHMENT_READ_BIT,
                        active_zone->layout,report);
                    if(report.reads.size()==count+1) load.visible=report.reads.back();
                }
            }
            if(report.valid && b.kind==Kind::End && finished_zone && finished_zone->scope==b.before &&
                same_recording(finished_zone->load.operation,op) && report.scene_zone.size()<64) {
                auto& load=finished_zone->load;
                const auto store=std::find_if(report.writes.begin()+first_write,report.writes.end(),[&](const auto& w) {
                    return same(w.image,load.image);
                });
                if(store!=report.writes.end()) {
                    load.stored=*store;
                    report.scene_zone.push_back(std::move(load));
                }
            }
            if(depth_finish && report.valid && report.writes.size()==first_write+1) {
                if(report.raw_depth_copies.size()>=512) {report.valid=false;break;}
                auto& w=report.writes.back();
                w.encoding=Encoding::RawDepthCopy;
                auto* st=state(w.image);st->write=w;st->full_raw_depth=depth_finish->full_footprint;
                if(st->full_raw_depth) st->ao_depth_source=*depth_finish->sample;
                report.raw_depth_copies.push_back({*depth_finish->sample,w,depth_finish->full_footprint});
            }
            if(mip0_finish && report.valid) {
                const auto stored=std::find_if(report.writes.begin()+first_write,report.writes.end(),[&](const auto& w) {
                    return same(w.image,mip0_finish->target);
                });
                if(stored!=report.writes.end()) if(auto* st=state(stored->image)) {
                    if(mip0_finish->ssr) {
                        if(mip0_finish->footprint && report.ssr_depth.size()<16)
                            report.ssr_depth.push_back({*mip0_finish->source,*stored,*mip0_finish->footprint});
                    } else {
                        st->ao_depth_source=mip0_finish->source;
                        st->mip0_footprint=mip0_finish->footprint;
                    }
                }
            }
            if(scene_depth && report.valid) {
                const auto store=std::find_if(report.writes.begin()+first_write,report.writes.end(),[&](const auto& w) {
                    return same(w.image,scene_depth->depth);
                });
                if(store!=report.writes.end()) {
                    if(report.scene_depth_stores.size()>=512) {report.valid=false;break;}
                    report.scene_depth_stores.push_back({scene_depth->begin,*store,std::move(scene_depth->load),
                        std::move(scene_depth->draws),scene_depth->full_clear});
                }
            }
            if(velocity && report.valid) {
                const auto& a=*velocity->attachment;
                const auto store=std::find_if(report.writes.begin()+first_write,report.writes.end(),[&](const auto& w) {
                    return same(w.image,a.image);
                });
                if(store!=report.writes.end()) {
                    if(report.velocity_stores.size()>=512) {report.valid=false;break;}
                    if(velocity->full_neutral) report.neutral_clears.push_back(*store);
                    report.velocity_stores.push_back({velocity->begin,*store,std::move(velocity->load),
                        std::move(velocity->draws),a.index,a.color_slot,velocity->full_neutral});
                }
            }
            if(finishing && report.valid) {
                const auto store=std::find_if(report.writes.begin()+first_write,report.writes.end(),[&](const auto& w) {
                    return same(w.image,finishing->load.accessed_image);
                });
                if(store!=report.writes.end()) {
                    if(report.attachment_color.size()>=512) {report.valid=false;break;}
                    report.attachment_color.push_back({finishing->mode,std::move(finishing->load),*store});
                }
            }
        } else if(e.kind==R::Submission::Execution::Kind::Shader) {
            if(e.index>=e.recording->calls.size() || e.recording->calls[e.index].order!=e.event) {report.valid=false;break;}
            const auto& call=e.recording->calls[e.index];
            if(!call.potential_work) continue;
            if(raster.unknown_outputs) {
                if(!attachment_only(e,call,op)) {
                    report.failure="unproven-raster-scope-draw";report.valid=false;break;
                }
                continue;
            }
            if(call.skinning_writer) {
                const auto* skin=skinning_footprint(submit,e,call);
                if(!skin) {
                    report.failure="unproven-skinning-writes";report.valid=false;break;
                }
                active_depth.reset();active_mip0.reset();active_scene_depth.reset();
                active_color.reset();active_velocity.reset();
                for(const auto& b:*skin) {
                    R::ImageSlice alias;alias.allocation=b.allocation;alias.allocation_generation=b.allocation_generation;
                    alias.memory_offset=b.memory_offset;alias.memory_size=b.size;unknown(alias,report,op);
                }
                continue; // Aliasing only. No image, camera or geometry producer.
            }
            // Selected ordinary-draw UAB slots are read-only, not replay proof.
            const auto position=submit.submitted_position_reads.find(e.ordinal);
            const auto matches_table=[](const R::ShaderBufferAccess& a,const auto& table,uint32_t slot) {
                return table && a.set==1 && a.binding==slot && a.read_only && a.update_after_bind &&
                    a.descriptor_set==table->set && a.binding_generation==table->generation;
            };
            const bool observed_position=call.position_table && !submit.replacement &&
                position!=submit.submitted_position_reads.end() && position->second.size()<=64 &&
                std::any_of(position->second.begin(),position->second.end(),
                    [&](const auto& a){return matches_table(a,call.position_table,39);}) &&
                (!call.tangent_table || std::any_of(position->second.begin(),position->second.end(),
                    [&](const auto& a){return matches_table(a,call.tangent_table,40);})) &&
                std::all_of(position->second.begin(),position->second.end(),[&](const auto& a) {
                    return matches_table(a,call.position_table,39) || matches_table(a,call.tangent_table,40);
                });
            bool observed_alpha=false;
            const auto alpha=submit.submitted_depth_alpha.find(e.ordinal);
            if(call.depth_alpha && attachment_only(e,call,op) && observed_position &&
                !submit.replacement && call.images && call.images->empty() && raster.scope &&
                alpha!=submit.submitted_depth_alpha.end() && !alpha->second.materials.empty() &&
                !alpha->second.textures.empty() && alpha->second.materials.size()<=32 && alpha->second.textures.size()<=64 &&
                call.depth_alpha->selector &&
                std::ranges::any_of(raster.scope->attachments,[](const auto& a) {
                    return a.roles==R::DepthStencil && a.image.format==VK_FORMAT_D32_SFLOAT_S8_UINT;
                })) {
                const auto& table=call.depth_alpha->textures;
                const auto aliases_output=[&](const auto& image) {
                    return std::ranges::any_of(raster.scope->attachments,[&](const auto& a){return overlap(a.image,image);});
                };
                observed_alpha=std::ranges::none_of(alpha->second.materials,[&](const auto& material) {
                    R::ImageSlice alias;alias.allocation=material.allocation;alias.allocation_generation=material.allocation_generation;
                    alias.memory_offset=material.memory_offset;alias.memory_size=material.size;
                    return !material.allocation || material.size!=call.depth_alpha->selector.record_bytes || aliases_output(alias);
                }) && std::ranges::all_of(alpha->second.textures,[&](const auto& i) {
                    return i.set==1 && i.binding==12 && i.element<table.elements && i.update_after_bind && i.read_only &&
                        i.descriptor_set==table.set && i.binding_generation==table.generation && i.descriptor_generation &&
                        i.stages==VK_SHADER_STAGE_FRAGMENT_BIT && i.type==VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER &&
                        i.sampler && i.sampler_generation && !aliases_output(i.image);
                });
                std::optional<Report::DepthAlphaFenceRead> fence_read;
                if(observed_alpha) for(const auto& i:alpha->second.textures) {
                    Report::DepthAlphaVisibilityMiss miss{};
                    if(alpha_texture_visible(i,op,submit.alpha_upload_completions,miss,fence_read)) continue;
                    const auto before_read=report.reads.size();
                    read(i.image,op,VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,VK_ACCESS_SHADER_READ_BIT,
                        i.layout,report,&i,SubmitSample::DepthAlpha);
                    if(report.reads.size()!=before_read+1) {
                        if(!report.depth_alpha_visibility_miss) {
                            fill_alpha_history(miss);
                            report.depth_alpha_visibility_miss=miss;
                        }
                        observed_alpha=false;break;
                    }
                }
                if(observed_alpha) {
                    report.depth_alpha_proven.push_back(e.ordinal);
                    if(fence_read && !report.depth_alpha_fence_read) report.depth_alpha_fence_read=fence_read;
                }
            }
            const bool buffers_complete=call.depth_alpha ? observed_alpha : (call.buffer_bindings_complete || observed_position);
            if(!call.access_reflected || !buffers_complete ||
                (!call.image_bindings_complete && !observed_alpha) || !call.images) {
                if(attachment_only(e,call,op) && !raster.scope->attachments.empty() &&
                    std::all_of(raster.scope->attachments.begin(),raster.scope->attachments.end(),[](const auto& a) {
                        const auto& i=a.image;
                        return (a.roles==R::Color || a.roles==R::DepthStencil) && i.image && i.image_generation &&
                            i.allocation && i.allocation_generation && i.memory_size && i.memory_size<=UINT64_MAX-i.memory_offset;
                    })) {
                    // Unknown material reads cannot write arbitrary resources. Invalidate only the
                    // known attachment allocations, and stop proving draws/reads inside this pass.
                    for(const auto& a:raster.scope->attachments) unknown(a.image,report,op);
                    active_color.reset();active_velocity.reset();active_depth.reset();active_mip0.reset();
                    active_scene_depth.reset();active_world.reset();world_scope.reset();active_zone.reset();
                    raster.unknown_outputs=true;
                    ++report.unknown_raster_passes;
                    continue;
                }
                report.failure=!call.access_reflected ? "unreflected-shader" :
                    !buffers_complete ? "incomplete-shader-buffers" : "incomplete-shader-images";
                report.valid=false;break;
            }
            if(submit.legacy_sync && !e.inherited_scope) {
                occlusion_full_depth(call,op,report);
                occlusion_low_depth(call,op,report);
            }
            if(active_scene_depth) {
                const auto scope=call.render_scope ? call.render_scope : e.inherited_scope;
                if(scope!=active_scene_depth->scope || active_scene_depth->draws.size()>=512 ||
                    call.kind==R::ShaderCommand::Dispatch || call.kind==R::ShaderCommand::DispatchIndirect ||
                    std::any_of(call.images->begin(),call.images->end(),[&](const auto& i) {
                        return !i.read_only || overlap(i.image,active_scene_depth->depth);
                    }) || std::any_of(call.buffers.begin(),call.buffers.end(),[](const auto& b){return !b.read_only;}))
                    active_scene_depth.reset();
                else active_scene_depth->draws.push_back(op);
            }
            if(active_velocity) {
                const auto scope=call.render_scope ? call.render_scope : e.inherited_scope;
                if(scope!=active_velocity->scope || call.kind==R::ShaderCommand::Dispatch || call.kind==R::ShaderCommand::DispatchIndirect ||
                    active_velocity->draws.size()>=512 ||
                    std::any_of(call.buffers.begin(),call.buffers.end(),[](const auto& b){return !b.read_only;}) ||
                    std::any_of(call.images->begin(),call.images->end(),[](const auto& i){return !i.read_only;})) active_velocity.reset();
                else {
                    const auto& a=*active_velocity->attachment;
                    active_velocity->full_neutral=!observed_position && active_velocity->draws.empty() &&
                        scope->attachments.size()==1 && !a.color_slot &&
                        call.neutral_velocity && call.redirections.empty() && call.display_raster &&
                        call.display_raster->covers_extent(a.image.extent) &&
                        std::none_of(call.buffers.begin(),call.buffers.end(),[&](const auto& b) {
                            R::ImageSlice alias;alias.allocation=b.allocation;alias.allocation_generation=b.allocation_generation;
                            alias.memory_offset=b.allocation_offset;alias.memory_size=b.range;
                            return overlap(a.image,alias);
                        });
                    active_velocity->draws.push_back(op);
                }
            }
            if(active_color) {
                const auto scope=call.render_scope ? call.render_scope : e.inherited_scope;
                if(scope!=active_color->scope || call.kind==R::ShaderCommand::Dispatch ||
                    call.kind==R::ShaderCommand::DispatchIndirect || call.attachment_color==Color::Unknown ||
                    !call.redirections.empty()) active_color.reset();
                else if(call.attachment_color==Color::AlphaDestination || active_color->mode==Color::NoRgbWrite)
                    active_color->mode=call.attachment_color;
            }
            const auto first_read=report.reads.size();
            for(const auto& i:*call.images) {
                VkAccessFlags access=VK_ACCESS_SHADER_READ_BIT;
                switch(i.type) {
                case VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER:
                case VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE:
                case VK_DESCRIPTOR_TYPE_STORAGE_IMAGE: break;
                case VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT:
                    access=VK_ACCESS_INPUT_ATTACHMENT_READ_BIT;
                    if(i.stages!=VK_SHADER_STAGE_FRAGMENT_BIT) report.valid=false;
                    break;
                default: report.valid=false;break;
                }
                // A mutable storage descriptor could now point at ANY image,
                // not just the one observed while recording.
                if(i.update_after_bind && !i.read_only) report.valid=false;
                if(i.read_only) {
                    const bool zone=trace_scene_zone && call.scene_zone_reflection &&
                        (call.render_scope || e.inherited_scope) && !i.set && i.binding==9 && !i.element &&
                        i.stages==VK_SHADER_STAGE_FRAGMENT_BIT && i.type==VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER &&
                        scene_zone_format(i.image) && supported(i.image) && report.scene_zone.size()<64;
                    const auto old_reads=report.reads.size();
                    if(zone)
                        report.scene_zone.push_back(scene_zone_access(Report::SceneZoneAccess::Site::ReflectionFetch,i.image,op));
                    if(i.update_after_bind) {
                        if(submit.legacy_sync && i.set==1 && i.binding==17 && i.element==11) {
                            const auto snapshot=submit.submitted_occlusion_samples.find(e.ordinal);
                            if(snapshot!=submit.submitted_occlusion_samples.end()) {
                                const auto& sample=snapshot->second;
                                if(sample.update_after_bind && sample.set==i.set && sample.binding==i.binding &&
                                    sample.element==i.element && sample.descriptor_set==i.descriptor_set &&
                                    sample.binding_generation==i.binding_generation)
                                    read(sample.image,op,shader_stages(sample.stages),access,sample.layout,report,&sample,SubmitSample::Occlusion);
                            }
                        }
                        continue;
                    }
                    auto image=i.image;
                    // Pinned motion-blur colorMap has one OpImageFetch, with
                    // explicit Lod 0. Keep the actual view/generation intact.
                    if(call.scene_color && call.scene_color->program==QuanticSceneColorShader::MotionBlurFinish &&
                        !i.set && !i.binding && !i.element && !image.subresource.baseMipLevel &&
                        image.subresource.levelCount && i.type==VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER)
                        image.subresource.levelCount=1;
                    // Pinned 1507 fetches InputColor B2 with an explicit integer LOD 0.
                    if(call.ssr_mip && !call.ssr_mip->mip &&
                        call.temporal_program==QuanticTemporalShader::NativeSsrMip0 &&
                        recorded_compute_slot(i,2,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,true) &&
                        !image.subresource.baseMipLevel && image.subresource.levelCount)
                        image.subresource.levelCount=1;
                    // These SSS views expose the whole HDR chain, but the
                    // cloned sampler clamps their samples to mip zero.
                    const bool sss_mip_zero=
                        (call.reflection_auxiliary==R::ReflectionAuxiliary::SubsurfaceHorizontal && i.binding==5) ||
                        (call.reflection_auxiliary==R::ReflectionAuxiliary::SubsurfaceComposite && i.binding==4);
                    if(sss_mip_zero && call.packed_replay && submitted_packed_command(submit,e) && e.draw_bindings_current &&
                        !i.set && !i.element && i.sampler_lod_zero && i.sampler_generation &&
                        i.stages==VK_SHADER_STAGE_FRAGMENT_BIT && i.type==VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER &&
                        !image.subresource.baseMipLevel && image.subresource.levelCount)
                        image.subresource.levelCount=1;
                    const bool fog=i.image.dimension==VK_IMAGE_TYPE_3D;
                    if((!fog || (call.ssr_mip && !call.ssr_mip->mip &&
                        (recorded_compute_slot(i,7,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,true) ||
                         recorded_compute_slot(i,7,VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,true)) && ssr_fog_volume(image))) &&
                        (!raw_depth(image) || (image.subresource.aspectMask==VK_IMAGE_ASPECT_DEPTH_BIT &&
                        !i.set && !i.element && i.type==VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER &&
                        i.sampler_lod_zero && i.sampler_nearest_clamp &&
                        i.stages==VK_SHADER_STAGE_FRAGMENT_BIT && i.layout==VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL &&
                        ((i.binding==0 && call.motion_program==QuanticMotionShader::RawDepthCopy &&
                            image.format==VK_FORMAT_D32_SFLOAT_S8_UINT) ||
                         (i.binding==6 && call.scene_zone_reflection && call.packed_replay &&
                            submitted_packed_command(submit,e) && e.draw_bindings_current &&
                            image.format==VK_FORMAT_D32_SFLOAT) ||
                         (i.binding==1 && call.motion_program==QuanticMotionShader::VelocityReprojection &&
                            image.format==VK_FORMAT_D32_SFLOAT) ||
                         (i.binding==0 && active_mip0 && call.motion_program==QuanticMotionShader::AoReduceFragment &&
                            image.format==VK_FORMAT_D32_SFLOAT) ||
                         (i.binding==0 && active_mip0 && active_mip0->ssr &&
                            call.motion_program==QuanticMotionShader::SsrDepthFragment &&
                            image.format==VK_FORMAT_D32_SFLOAT_S8_UINT)))))
                        read(image,op,shader_stages(i.stages),access,i.layout,report,&i);
                    if(zone && report.reads.size()==old_reads+1) report.scene_zone.back().visible=report.reads.back();
                }
            }
            if(active_mip0) {
                const auto& target=active_mip0->target;
                if(active_mip0->source || call.render_scope!=active_mip0->scope ||
                    call.motion_program!=(active_mip0->ssr ? QuanticMotionShader::SsrDepthFragment :
                        QuanticMotionShader::AoReduceFragment) || call.kind!=R::ShaderCommand::Draw ||
                    !call.draw || call.draw->vertices!=3 || call.draw->instances!=1 ||
                    call.draw->first_vertex || call.draw->first_instance || !call.redirections.empty() ||
                    call.images->size()!=1 || report.reads.size()!=first_read+1 ||
                    std::any_of(call.buffers.begin(),call.buffers.end(),[](const auto& b){return !b.read_only;}))
                    active_mip0.reset();
                else {
                    const auto& r=report.reads.back();
                    const auto& in=call.images->front();
                    const auto& src=r.source.image;
                    const auto* raw=state(src);
                    if(!raw || (!active_mip0->ssr && (!raw->full_raw_depth || !raw->ao_depth_source ||
                        r.source.encoding!=Encoding::RawDepthCopy)) ||
                        !in.descriptor_set || !in.binding_generation || !in.descriptor_generation ||
                        !in.image.view || !in.image.view_generation || !in.sampler || !in.sampler_generation ||
                        !raw_depth(src) ||
                        src.extent.width/2!=target.extent.width || src.extent.height/2!=target.extent.height ||
                        std::any_of(call.render_scope->attachments.begin(),call.render_scope->attachments.end(),[&](const auto& a) {
                            return overlap(a.image,src);
                        })) active_mip0.reset();
                    else {
                        active_mip0->source=r;
                        const auto it=submit.submitted_mip0_footprints.find(e.ordinal);
                        if(it!=submit.submitted_mip0_footprints.end() && it->second.projection.valid() &&
                            it->second.source_extent.width==src.extent.width &&
                            it->second.source_extent.height==src.extent.height &&
                            target.extent.width*uint64_t{2}==src.extent.width &&
                            target.extent.height*uint64_t{2}==src.extent.height)
                            active_mip0->footprint=it->second;
                    }
                }
            }
            if(active_depth) {
                const auto& dst=active_depth->scope->attachments.front().image;
                if(active_depth->sample || e.inherited_scope || call.render_scope!=active_depth->scope ||
                    call.motion_program!=QuanticMotionShader::RawDepthCopy || call.kind!=R::ShaderCommand::Draw ||
                    !call.draw || call.draw->vertices!=3 || call.draw->instances!=1 ||
                    call.draw->first_vertex || call.draw->first_instance || !call.display_raster ||
                    !call.display_raster->covers_extent(dst.extent) || !call.redirections.empty() ||
                    call.images->size()!=1 || report.reads.size()!=first_read+1 ||
                    !raw_depth(report.reads.back().accessed_image) || overlap(dst,report.reads.back().accessed_image) ||
                    !extent(dst.extent,report.reads.back().accessed_image.extent)) active_depth.reset();
                else {
                    active_depth->sample=report.reads.back();
                    active_depth->full_footprint=call.raw_depth_uv && call.display_vertices &&
                        call.display_vertices->slice.size==PrivateDepthFootprint::buffer_bytes &&
                        PrivateDepthFootprint::triangle(call.display_vertices->bytes) && call.display_raster->viewport.height>0;
                }
            }
            if(call.original_motion_sample && active_velocity && active_velocity->load && call.redirections.size()==1 &&
                call.redirections.front().motion && report.reads.size()==first_read+2 && active_velocity->draws.size()==1) {
                const auto from=report.reads.begin()+first_read;
                const auto velocity=std::find_if(from,report.reads.end(),[](const auto& r){return !r.set && !r.binding;});
                const auto depth=std::find_if(from,report.reads.end(),[](const auto& r){return !r.set && r.binding==1;});
                if(velocity!=report.reads.end() && depth!=report.reads.end() && depth->source.encoding==Encoding::RawDepthCopy &&
                    std::any_of(report.copies.begin(),report.copies.end(),[&](const auto& copy) {
                        return copy.output.version==velocity->source.version &&
                            copy.input.source.version==active_velocity->load->source.version &&
                            same(copy.input.accessed_image,call.original_motion_sample->image) &&
                            same(copy.output.image,velocity->accessed_image) && before(copy.output.operation,active_velocity->begin);
                    })) {
                    if(report.motion_snapshots.size()>=512) {report.valid=false;break;}
                    report.motion_snapshots.push_back({op,call.redirections.front().transaction,*velocity,*depth});
                }
            }
            if(call.ssr_ray && !e.inherited_scope && !call.inside_render_pass) {
                using Edge=Report::SsrRayExecution;
                const auto& ray=*call.ssr_ray;
                const auto read_binding=[&](uint32_t slot)->const Read* {
                    const auto begin=report.reads.begin()+first_read;
                    const auto at=std::find_if(begin,report.reads.end(),[&](const auto& r) {
                        return r.descriptor_read && r.operation==op && !r.set && !r.element &&
                            r.binding==slot && r.descriptor_set==ray.descriptor.set();
                    });
                    return at!=report.reads.end() ? &*at : nullptr;
                };
                const auto image_binding=[&](uint32_t slot)->const R::ImageSlice* {
                    const auto at=std::find_if(call.images->begin(),call.images->end(),[&](const auto& i) {
                        return !i.set && !i.element && i.binding==slot && i.descriptor_set==ray.descriptor.set();
                    });
                    return at!=call.images->end() ? &at->image : nullptr;
                };
                const auto* zero=read_binding(10);
                const auto* mips=image_binding(0);
                const auto* depth=image_binding(2);
                const auto* radiance=image_binding(16);
                const auto* motion=image_binding(17);
                if(zero && mips && depth && radiance && motion && zero->source.image.image==ray.zero_motion.image() &&
                    zero->accessed_image.view==ray.zero_motion.view() && same_recording(zero->source.operation,op) &&
                    same_recording(zero->dependency,op) && zero->source.stages==VK_PIPELINE_STAGE_TRANSFER_BIT &&
                    std::any_of(report.neutral_clears.begin(),report.neutral_clears.end(),[&](const auto& w) {
                        return w.version==zero->source.version && w.operation==zero->source.operation;
                    })) {
                    if(report.ssr_rays.size()>=16) {report.valid=false;break;}
                    Edge proof{op,ray.transaction,*zero,*mips,*depth,*radiance,*motion};
                    proof.applied_projection=ray.applied_projection;
                    if(const auto* r=read_binding(2)) {
                        proof.depth_read=*r;
                        const auto reduced=[&](const auto& candidate) {
                            return candidate.reduced.version==r->source.version &&
                                candidate.reduced.operation==r->source.operation &&
                                same(candidate.reduced.image,r->accessed_image) &&
                                candidate.footprint.far_plane>0 && std::isfinite(candidate.footprint.far_plane) &&
                                candidate.footprint.projection.matches(ray.applied_projection,1.f/candidate.footprint.far_plane);
                        };
                        const auto found=std::find_if(report.ssr_depth.begin(),report.ssr_depth.end(),reduced);
                        if(found!=report.ssr_depth.end() &&
                            std::find_if(std::next(found),report.ssr_depth.end(),reduced)==report.ssr_depth.end()) {
                            proof.raw_depth=found->raw;
                            proof.depth_far_plane=found->footprint.far_plane;
                        }
                    }
                    report.ssr_rays.push_back(std::move(proof));
                }
            }
            // Only pinned, full-footprint dispatches may publish known writes.
            // This does not give the original TAA a full-output claim.
            const bool full_reset=call.temporal_program==QuanticTemporalShader::CurrentOnlyReset &&
                call.temporal_redirection && call.temporal_redirection->full_reset_outputs;
            const bool ssr_reset=call.temporal_program==QuanticTemporalShader::SsrCurrentOnly &&
                call.ssr_reset && !call.inside_render_pass && !e.inherited_scope;
            for(const auto& i:*call.images) if(!i.read_only) {
                const bool full_color=call.scene_color && call.kind==R::ShaderCommand::Dispatch &&
                    !call.inside_render_pass && !e.inherited_scope &&
                    quantic_scene_color_binding(call.scene_color->program)!=UINT32_MAX && i.binding==16 &&
                    (call.scene_color->program!=QuanticSceneColorShader::SsrComposite ||
                        (i.image.format==VK_FORMAT_R32_UINT && i.image.storage_format==VK_FORMAT_R32_UINT));
                const auto& replacement=submit.replacement;
                const bool fog=call.ssr_fog && call.packed_replay && submit.legacy_sync && replacement &&
                    replacement->lifetime_tracked && replacement->camera.eye_state.valid() && e.draw_bindings_current &&
                    replacement->actual==e.command && replacement->actual==e.primary &&
                    replacement->batch==e.batch && replacement->slot==e.primary_index &&
                    call.reflection_auxiliary==R::ReflectionAuxiliary::Volumetric &&
                    call.kind==R::ShaderCommand::Dispatch && call.dispatch==std::array{30u,17u,64u} &&
                    !call.inside_render_pass && !e.inherited_scope && call.images->size()==1 &&
                    recorded_compute_slot(i,16,VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,false) && ssr_fog_volume(i.image);
                auto* layout=(full_reset || full_color || ssr_reset || fog) ? state(i.image) : nullptr;
                if(layout && layout->layout==VK_IMAGE_LAYOUT_GENERAL && i.layout==VK_IMAGE_LAYOUT_GENERAL &&
                    !i.set && i.binding>=16 && i.binding<=19 && !i.element && i.stages==VK_SHADER_STAGE_COMPUTE_BIT &&
                    i.type==VK_DESCRIPTOR_TYPE_STORAGE_IMAGE && !i.update_after_bind) {
                    const bool ssr_color=full_color && call.scene_color->program==QuanticSceneColorShader::SsrComposite;
                    const bool packed_color=(full_reset || ssr_color) && i.binding==16 && i.image.format==VK_FORMAT_R32_UINT &&
                        i.image.storage_format==VK_FORMAT_R32_UINT;
                    write(i.image,op,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_ACCESS_SHADER_WRITE_BIT,i.layout,report,
                        packed_color ? Encoding::PackedRgb9e5 : Encoding::Unspecified);
                    if(fog && report.valid) {
                        if(report.ssr_fog.size()>=8) {report.valid=false;break;}
                        report.ssr_fog.push_back({report.writes.back(),replacement->camera,*call.ssr_fog});
                    }
                    if(full_reset && report.valid) {
                        auto& w=report.writes.back();
                        w.reset_binding=i.binding;w.reset_transaction=call.temporal_redirection->transaction;
                        state(i.image)->write=w;
                    }
                    if((full_color || ssr_reset) && report.valid) {
                        using Q=QuanticSceneColorShader;
                        const auto program=full_color ? call.scene_color->program :
                            i.binding==16 ? Q::SsrResetColor : Q::SsrResetTiles;
                        const auto binding=quantic_scene_color_binding(program);
                        const auto matches_color=[&](const auto& r) {
                            if(r.operation!=op || !r.descriptor_read || r.set || r.binding!=binding || r.element || !r.token)
                                return false;
                            // A compatible Vulkan view is not proof that its writer encoded RGB9E5.
                            if(program==QuanticSceneColorShader::MotionBlurFinish)
                                return r.source.encoding==Encoding::PackedRgb9e5 &&
                                    r.source.image.format==VK_FORMAT_R32_UINT &&
                                    r.accessed_image.format==VK_FORMAT_E5B9G9R9_UFLOAT_PACK32;
                            if(ssr_reset)
                                return r.accessed_image.format==VK_FORMAT_R16G16B16A16_UINT &&
                                    r.source.image.storage_format==VK_FORMAT_R16G16B16A16_SFLOAT;
                            const auto fmt=program==Q::SsrTileDilation ? VK_FORMAT_R8_UINT : VK_FORMAT_R16G16B16A16_SFLOAT;
                            return r.accessed_image.format==fmt &&
                                r.source.image.format==r.accessed_image.format;
                        };
                        const auto from=report.reads.begin()+first_read;
                        const auto input=std::find_if(from,report.reads.end(),matches_color);
                        if(input!=report.reads.end() && std::find_if(std::next(input),report.reads.end(),matches_color)==report.reads.end()) {
                            if(report.scene_color.size()>=512) {report.valid=false;break;}
                            Report::SceneColorEdge edge{program,*input,report.writes.back()};
                            if(ssr_reset) edge.transaction=call.ssr_reset->transaction;
                            edge.required_auxiliary_mask=quantic_scene_color_image_mask(program)&~(1u<<binding);
                            edge.unresolved_auxiliary_mask=edge.required_auxiliary_mask;
                            for(uint32_t slot{};slot<8;++slot) {
                                const auto bit=1u<<slot;
                                if(!(edge.required_auxiliary_mask&bit)) continue;
                                const auto at_slot=[&](const auto& d){return !d.set && d.binding==slot && !d.element;};
                                const auto bound=std::find_if(call.images->begin(),call.images->end(),at_slot);
                                if(bound==call.images->end() || std::find_if(std::next(bound),call.images->end(),at_slot)!=call.images->end() ||
                                    bound->type!=VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER || !bound->read_only ||
                                    bound->update_after_bind || bound->stages!=VK_SHADER_STAGE_COMPUTE_BIT ||
                                    !bound->descriptor_set || !bound->binding_generation || !bound->descriptor_generation ||
                                    !bound->image.view || !bound->image.view_generation || overlap(bound->image,i.image)) continue;
                                const auto matches_operand=[&](const Read& candidate) {
                                    if(program==QuanticSceneColorShader::SsrComposite && slot==3 &&
                                        (candidate.source.encoding!=Encoding::PackedRgb9e5 ||
                                         candidate.source.image.format!=VK_FORMAT_R32_UINT ||
                                         candidate.source.image.storage_format!=VK_FORMAT_R32_UINT ||
                                         candidate.accessed_image.format!=VK_FORMAT_E5B9G9R9_UFLOAT_PACK32)) return false;
                                    return candidate.descriptor_read && at_slot(candidate) && candidate.operation==op &&
                                        candidate.descriptor_set==bound->descriptor_set && candidate.binding_generation==bound->binding_generation &&
                                        candidate.descriptor_generation==bound->descriptor_generation && candidate.token &&
                                        same(candidate.accessed_image,bound->image) && candidate.accessed_image.format==bound->image.format &&
                                        candidate.accessed_image.view==bound->image.view &&
                                        candidate.accessed_image.view_generation==bound->image.view_generation;
                                };
                                const auto operand=std::find_if(from,report.reads.end(),matches_operand);
                                if(operand==report.reads.end() || std::find_if(std::next(operand),report.reads.end(),matches_operand)!=report.reads.end())
                                    continue;
                                edge.auxiliary.push_back(*operand);
                                edge.unresolved_auxiliary_mask&=~bit;
                            }
                            report.scene_color.push_back(std::move(edge));
                        }
                    }
                } else {
                    const auto uniform=submit.submitted_downsample_uniforms.find(e.ordinal);
                    auto pyramid=submit.legacy_sync && !e.inherited_scope && uniform!=submit.submitted_downsample_uniforms.end()
                        ? downsample(call,i,op,uniform->second) : std::nullopt;
                    unknown(i.image,report,op);
                    if(pyramid) m_images.at(i.image.image).pyramid=std::move(pyramid);
                    // Identify the actual original writer without claiming a
                    // full overwrite, which would need coverage and input proof.
                    if(submit.legacy_sync && call.occlusion_writer && call.kind==R::ShaderCommand::Dispatch &&
                        call.dispatch && (*call.dispatch)[0] && (*call.dispatch)[1] && (*call.dispatch)[2] &&
                        !call.inside_render_pass && !e.inherited_scope && !i.set && i.binding==16 && !i.element &&
                        !i.update_after_bind && i.descriptor_set && i.descriptor_generation && i.binding_generation &&
                        i.image.view && i.image.view_generation && i.type==VK_DESCRIPTOR_TYPE_STORAGE_IMAGE &&
                        i.stages==VK_SHADER_STAGE_COMPUTE_BIT && i.layout==VK_IMAGE_LAYOUT_GENERAL && occlusion_image(i.image)) {
                        if(auto* candidate=state(i.image); candidate && candidate->layout==i.layout) {
                            auto chain=report.occlusion_chains.size()<64 ? occlusion_chain(submit,op,i,report) : nullptr;
                            if(chain) report.occlusion_chains.push_back(chain);
                            candidate->occlusion=OcclusionWrite{op,m_position,i,{},std::move(chain)};
                        }
                    }
                }
            }
            for(const auto& buffer:call.buffers) if(!buffer.read_only) {
                R::ImageSlice alias;alias.allocation=buffer.allocation;alias.allocation_generation=buffer.allocation_generation;
                if(buffer.update_after_bind) report.valid=false;
                alias.memory_offset=buffer.allocation_offset;alias.memory_size=buffer.range;unknown(alias,report,op);
            }
        } else if(e.kind==R::Submission::Execution::Kind::ImageMutation) {
            active_velocity.reset();
            active_depth.reset();
            active_scene_depth.reset();
            if(e.index>=e.recording->image_mutations.size() || e.recording->image_mutations[e.index].order!=e.event) {
                report.valid=false;break;
            }
            const auto& mutation=e.recording->image_mutations[e.index];
            if(!mutation.resources_complete) {report.valid=false;break;}
            using MK=R::ImageMutation::Kind;
            if(mutation.kind==MK::EventReset || mutation.kind==MK::EventSet) continue;
            if(mutation.kind==MK::EventWait) {
                const auto& dep=mutation.event_dependency;
                if(!dep || dep->order!=e.event || !dep->declarations_complete) {report.valid=false;break;}
                // The source ends at the signal, not at the wait. A set on an
                // already-signaled event need not produce a fresh signal.
                const auto marker=[&](size_t back,MK kind) {
                    if(e.ordinal<=back || e.event<=back) return false;
                    const auto& prev=submit.execution_order[e.ordinal-1-back];
                    if(prev.kind!=R::Submission::Execution::Kind::ImageMutation || prev.command!=e.command ||
                        prev.recording!=e.recording || prev.batch!=e.batch || prev.event!=e.event-back ||
                        prev.index>=e.recording->image_mutations.size()) return false;
                    const auto& m=e.recording->image_mutations[prev.index];
                    return m.resources_complete && m.kind==kind && m.order==prev.event && m.event==mutation.event &&
                        (kind==MK::EventReset || m.event_stages==dep->source_stages);
                };
                // Recording order alone does not order a reset against a set.
                // Accept only a full execution dependency between them.
                const auto ordered_reset=[&] {
                    if(!marker(3,MK::EventReset)) return false;
                    const auto& mid=submit.execution_order[e.ordinal-3];
                    if(mid.kind!=R::Submission::Execution::Kind::Barrier || mid.command!=e.command ||
                        mid.recording!=e.recording || mid.batch!=e.batch || mid.event!=e.event-2 ||
                        mid.inherited_scope || mid.index>=e.recording->barriers.size()) return false;
                    const auto& b=e.recording->barriers[mid.index];
                    return b.order==mid.event && b.declarations_complete && !b.flags && !b.inside_render_pass &&
                        (b.source_stages&VK_PIPELINE_STAGE_ALL_COMMANDS_BIT) &&
                        (b.destination_stages&VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
                };
                active_color.reset();
                if(!dep->buffers.empty()) m_clusters.reset();
                if(std::any_of(dep->buffers.begin(),dep->buffers.end(),[](const auto& b) {
                    return b.declaration.srcQueueFamilyIndex!=b.declaration.dstQueueFamilyIndex;
                })) {report.valid=false;break;}
                if(mutation.event && !dep->inside_render_pass && !e.inherited_scope &&
                    !(dep->source_stages&VK_PIPELINE_STAGE_HOST_BIT) && marker(1,MK::EventSet) && ordered_reset()) {
                    barriers(*dep,op,report);
                } else for(const auto& b:dep->images) {
                    if(!b.resource) {report.valid=false;break;}
                    const auto& d=b.declaration;
                    if(d.oldLayout!=d.newLayout || d.oldLayout==VK_IMAGE_LAYOUT_UNDEFINED ||
                        d.srcQueueFamilyIndex!=d.dstQueueFamilyIndex) unknown(*b.resource,report,op);
                }
                continue;
            }
            if(mutation.kind==R::ImageMutation::Kind::Attachments) {
                const auto scope=mutation.render_scope ? mutation.render_scope : e.inherited_scope;
                if(!scope || mutation.attachments.empty() || mutation.rectangles.empty()) {report.valid=false;break;}
                // Conservative until exact subpass color-slot/rect coverage is
                // proven. A partial clear cannot inherit a full scene label.
                VkImageAspectFlags aspects{};for(const auto& a:mutation.attachments) aspects|=a.aspectMask;
                for(const auto& a:scope->attachments)
                    if(((aspects&VK_IMAGE_ASPECT_COLOR_BIT) && (a.roles&(R::Color|R::Resolve))) ||
                        ((aspects&(VK_IMAGE_ASPECT_DEPTH_BIT|VK_IMAGE_ASPECT_STENCIL_BIT)) && (a.roles&R::DepthStencil)))
                        unknown(a.image,report,op);
                if(active_color && (scope!=active_color->scope || (aspects&VK_IMAGE_ASPECT_COLOR_BIT))) active_color.reset();
            } else {
                if(active_color) active_color.reset();
                if(mutation.images.empty() ||
                    (mutation.kind==R::ImageMutation::Kind::BufferUpload && (!mutation.source || mutation.regions.empty())) ||
                    (mutation.kind!=R::ImageMutation::Kind::BufferUpload && mutation.ranges.empty())) {report.valid=false;break;}
                std::array<uint32_t,4> clear_bits{};
                std::memcpy(clear_bits.data(),&mutation.clear.color,sizeof(clear_bits));
                const auto uploaded=!e.inherited_scope &&
                    std::binary_search(submit.submitted_ao_noise_uploads.begin(),submit.submitted_ao_noise_uploads.end(),e.ordinal)
                    ? PrivateCameraAoNoise::upload(mutation) : std::nullopt;
                for(const auto& i:mutation.images) {
                    if(trace_scene_zone && scene_zone_format(i)) state(i);
                    const auto* s=mutation.kind==R::ImageMutation::Kind::ClearColor ? state(i) : nullptr;
                    const bool neutral=supported(i) && mutation.kind==R::ImageMutation::Kind::ClearColor && mutation.images.size()==1 &&
                        mutation.ranges.size()==1 && s && s->layout==mutation.layout && i.image==mutation.destination &&
                        !i.swapchain && (i.usage&VK_IMAGE_USAGE_TRANSFER_DST_BIT) &&
                        (mutation.layout==VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL || mutation.layout==VK_IMAGE_LAYOUT_GENERAL) &&
                        std::all_of(clear_bits.begin(),clear_bits.end(),[](auto bits){return !bits;});
                    if(neutral) {
                        write(i,op,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_ACCESS_TRANSFER_WRITE_BIT,mutation.layout,report);
                        if(report.valid) report.neutral_clears.push_back(report.writes.back());
                    } else unknown(i,report,op,mutation.kind==R::ImageMutation::Kind::BufferUpload &&
                        mutation.source->allocation!=i.allocation && i.image==mutation.destination && !e.inherited_scope);
                }
                if(uploaded) {
                    const auto& image=mutation.images[uploaded->mip0];
                    if(auto* s=state(image);s && s->layout==mutation.layout)
                        s->noise=AoNoiseUpload{op,{},m_position};
                }
                if(!e.inherited_scope && !submit.replacement) alpha_upload(mutation,op);
            }
        } else if(e.kind==R::Submission::Execution::Kind::BufferWrite) {
            active_velocity.reset();
            active_depth.reset();
            active_scene_depth.reset();
            if(active_color) active_color.reset();
            if(e.index>=e.recording->buffer_writes.size() || e.recording->buffer_writes[e.index].order!=e.event ||
                !e.recording->buffer_writes[e.index].resource) {report.valid=false;break;}
            const auto& buffer=*e.recording->buffer_writes[e.index].resource;
            R::ImageSlice alias;alias.allocation=buffer.allocation;alias.allocation_generation=buffer.allocation_generation;
            alias.memory_offset=buffer.memory_offset;alias.memory_size=buffer.size;unknown(alias,report,op);
        } else if(e.kind==R::Submission::Execution::Kind::Transfer) {
            active_velocity.reset();
            active_depth.reset();
            active_scene_depth.reset();
            if(active_color) active_color.reset();
            if(e.index>=e.recording->transfers.size() || e.recording->transfers[e.index].order!=e.event) {report.valid=false;break;}
            const auto& t=e.recording->transfers[e.index];
            if(!t.resources_complete || t.resources.empty()) {report.valid=false;break;}
            bool full=t.resources.size()==1;
            const auto& [source,destination]=t.resources.front();
            if(t.kind==R::ImageTransfer::Kind::Copy) {
                full=full && t.copies.size()==1 && origin(t.copies[0].srcOffset) && origin(t.copies[0].dstOffset) &&
                    extent(t.copies[0].extent,source.extent) && extent(t.copies[0].extent,destination.extent);
            } else if(t.kind==R::ImageTransfer::Kind::Blit) {
                full=full && t.blits.size()==1 && full_blit(t.blits[0].srcOffsets,source.extent) && full_blit(t.blits[0].dstOffsets,destination.extent);
            } else full=false; // MSAA coverage/resolution is not represented by this color-only tracker.
            for(const auto& [src,dst]:t.resources) {
                auto* destination_state=state(dst);
                if(full && supported(dst) && src.subresource.aspectMask==VK_IMAGE_ASPECT_COLOR_BIT &&
                    dst.subresource.aspectMask==VK_IMAGE_ASPECT_COLOR_BIT && supported(src) &&
                    destination_state && destination_state->layout==t.destination_layout && !overlap(src,dst)) {
                    const auto count=report.reads.size();
                    read(src,op,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_ACCESS_TRANSFER_READ_BIT,t.source_layout,report);
                    write(dst,op,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_ACCESS_TRANSFER_WRITE_BIT,t.destination_layout,report);
                    if(report.valid && report.reads.size()==count+1 && t.kind==R::ImageTransfer::Kind::Copy &&
                        src.format==src.storage_format && dst.format==dst.storage_format && src.format==dst.format)
                        report.copies.push_back({report.reads.back(),report.writes.back()});
                } else unknown(dst,report,op);
            }
            if(!submit.replacement && !e.inherited_scope) alpha_copy(t,op,m_position);
        } else {report.valid=false;break;}
        if(!report.valid) break;
    }
    if(report.valid && raster.unknown_outputs) {
        report.failure="unproven-raster-scope-end";report.valid=false;
    }
    while(report.valid && next_batch<submit.batches.size()) {cluster_waits(submit,next_batch);accept_waits(submit,next_batch++);}
    if(report.valid) for(auto& ray:report.ssr_rays)
        if(auto chain=ssr_mip_chain(submit,report,ray))
            ray.mip_chain=std::make_shared<const Report::SsrMipChain>(std::move(*chain));
    if(!report.valid) {
        m_clusters.reset();report.reflection_clusters.clear();
        clear_images(keep_alpha_after_rejection(submit,report.failure_execution),"rejected-scene-graph");
        report.writes.clear();report.reads.clear();report.scene_color.clear();report.attachment_color.clear();
        report.neutral_clears.clear();report.copies.clear();report.velocity_stores.clear();report.raw_depth_copies.clear();
        report.ssr_rays.clear();report.ssr_depth.clear();report.ssr_fog.clear();report.sss_snapshots.clear();
        report.motion_snapshots.clear();
        report.scene_depth_stores.clear();
        report.depth_alpha_proven.clear();
        report.depth_alpha_fence_read.reset();
        report.world_loads.clear();
        report.scene_zone.clear();
        report.occlusion.clear();
        report.occlusion_full_depth.clear();
        report.occlusion_low_depth.clear();
        report.occlusion_chains.clear();
    } else report.failure_execution=0;
    return report;
} catch (...) {reset();return {};}

std::optional<PrivateCameraImageDependencies::Report::SsrMipChain> PrivateCameraImageDependencies::ssr_mip_chain(
    const R::Submission& submit,const Report& report,const Report::SsrRayExecution& ray) {
    using Kind=R::Submission::Execution::Kind;
    constexpr VkAccessFlags rw=VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT;
    const auto& target=ray.mips;
    if(!submit.legacy_sync || !submit.recordings_current || submit.result!=VK_SUCCESS ||
        !report.valid || report.submission!=submit.sequence || ray.dispatch.submit!=submit.sequence ||
        ray.dispatch.queue!=reinterpret_cast<uintptr_t>(submit.queue) ||
        !ray.dispatch.execution || ray.dispatch.execution>submit.execution_order.size() ||
        target.storage_format!=VK_FORMAT_R32_UINT || target.format!=VK_FORMAT_E5B9G9R9_UFLOAT_PACK32 ||
        target.subresource.baseMipLevel || target.subresource.levelCount!=10 || target.subresource.baseArrayLayer ||
        target.subresource.layerCount!=1 || target.subresource.aspectMask!=VK_IMAGE_ASPECT_COLOR_BIT ||
        target.extent.width!=960 || target.extent.height!=540 || !target.view_generation || !target.allocation_generation) return {};
    const auto allocation=[&](const R::ImageSlice& i) {
        return i.image==target.image && i.image_generation==target.image_generation &&
            i.allocation && i.allocation==target.allocation && i.allocation_generation==target.allocation_generation &&
            i.memory_offset==target.memory_offset && i.memory_size==target.memory_size;
    };
    const auto range=[&](const R::ImageSlice& i) {
        const auto& s=i.subresource;
        if(!allocation(i) || s.aspectMask!=VK_IMAGE_ASPECT_COLOR_BIT || s.baseArrayLayer || s.layerCount!=1 ||
            !s.levelCount || s.baseMipLevel>=10 || s.levelCount>10-s.baseMipLevel) return 0u;
        return ((1u<<s.levelCount)-1u)<<s.baseMipLevel;
    };
    Report::SsrMipChain chain{};
    std::array<VkImageLayout,10> layouts{};
    auto invalidation=report.unknown.begin();
    const auto address=[](const auto& e) {return reinterpret_cast<uintptr_t>(e.command);};
    for(size_t n{};n<ray.dispatch.execution;++n) {
        const auto& e=submit.execution_order[n];
        if(e.ordinal!=n+1 || !e.recording || !e.event || !e.command) return {};
        const Op op{ray.dispatch.queue,submit.sequence,address(e),e.recording->generation,e.event,e.ordinal};
        const auto* call=e.kind==Kind::Shader && e.index<e.recording->calls.size() ? &e.recording->calls[e.index] : nullptr;
        const R::ImageSlice* known{};
        uint32_t level{};
        if(call && call->ssr_mip && call->ssr_mip->mip<10 && call->images && !call->inside_render_pass && !e.inherited_scope &&
            call->order==e.event && call->potential_work && call->access_reflected && call->buffer_bindings_complete &&
            call->image_bindings_complete && call->kind==R::ShaderCommand::Dispatch) {
            level=call->ssr_mip->mip;
            const auto program=level ? QuanticTemporalShader::NativeSsrDownsample : QuanticTemporalShader::NativeSsrMip0;
            const auto output=std::find_if(call->images->begin(),call->images->end(),[&](const auto& i) {
                return !i.set && !i.element && !i.read_only && !i.update_after_bind && i.binding==(level ? 16u : 18u) &&
                    i.layout==VK_IMAGE_LAYOUT_GENERAL && i.image.format==VK_FORMAT_R32_UINT &&
                    i.image.storage_format==VK_FORMAT_R32_UINT && range(i.image)==(1u<<level) &&
                    i.image.extent.width==(960u>>level) && i.image.extent.height==(540u>>level);
            });
            if(level<10 && call->temporal_program==program && output!=call->images->end() &&
                layouts[level]==VK_IMAGE_LAYOUT_GENERAL) known=&output->image;
        }
        bool collision{};
        while(invalidation!=report.unknown.end() && invalidation->operation.execution<=e.ordinal) {
            const auto& change=*invalidation++;
            if(!change.operation.execution || !overlap(target,change.image)) continue;
            if(known && change.operation==op && same(*known,change.image)) continue;
            const auto affected=range(change.image);
            for(uint32_t level{};level<10;++level)
                if(!affected || (affected&(1u<<level))) chain.levels[level]={};
            collision|=known && (!affected || (affected&(1u<<level)));
        }
        if(op==ray.dispatch) {
            if(!call || !call->ssr_ray || call->ssr_ray->transaction!=ray.transaction) return {};
            for(size_t i{};i<chain.levels.size();++i) {
                const auto& l=chain.levels[i];
                if(layouts[i]!=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL || !before(l.writer,l.visible_to_ray) ||
                    !before(l.visible_to_ray,op) || (i && (l.previous_writer!=chain.levels[i-1].writer ||
                        !before(l.previous_writer,l.previous_dependency) || !before(l.previous_dependency,l.writer)))) return {};
            }
            constexpr std::array slots{2u,5u,6u,7u};
            constexpr std::array formats{VK_FORMAT_R16G16B16A16_SFLOAT,VK_FORMAT_E5B9G9R9_UFLOAT_PACK32,
                VK_FORMAT_B8G8R8A8_SRGB,VK_FORMAT_R16G16B16A16_SFLOAT};
            for(size_t i{};i<slots.size();++i) {
                const auto input=[&](const auto& r) {
                    return r.operation==chain.levels[0].writer && r.descriptor_read && !r.set && !r.element &&
                        r.binding==slots[i] && r.token && r.stages==VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT &&
                        r.accesses==VK_ACCESS_SHADER_READ_BIT && r.accessed_image.format==formats[i] &&
                        r.descriptor_set && r.descriptor_generation && r.binding_generation &&
                        r.accessed_image.view_generation && same(r.accessed_image,r.source.image) &&
                        before(r.source.operation,r.dependency) && before(r.dependency,r.operation);
                };
                const auto r=std::find_if(report.reads.begin(),report.reads.end(),input);
                if(r!=report.reads.end() && std::find_if(std::next(r),report.reads.end(),input)==report.reads.end())
                    chain.roots[i]=*r;
            }
            return chain;
        }
        if(known && !collision) {
            auto next=Report::SsrMipChain::Level{*known,op};
            if(level) {
                const auto& prior=chain.levels[level-1];
                const bool same_view=std::any_of(call->images->begin(),call->images->end(),[&](const auto& i) {
                    return !i.set && !i.element && !i.binding && i.read_only && !i.update_after_bind &&
                        i.layout==VK_IMAGE_LAYOUT_GENERAL && i.image.view==target.view &&
                        i.image.view_generation==target.view_generation && range(i.image)==0x3ff;
                });
                if(!same_view || layouts[level-1]!=VK_IMAGE_LAYOUT_GENERAL ||
                    !before(prior.writer,prior.visible_to_ray) || !before(prior.visible_to_ray,op)) {
                    chain.levels[level]={};continue;
                }
                next.previous_writer=prior.writer;next.previous_dependency=prior.visible_to_ray;
            }
            chain.levels[level]=next;
        }
        if(e.kind!=Kind::Barrier || e.index>=e.recording->barriers.size()) continue;
        const auto& b=e.recording->barriers[e.index];
        for(const auto& image:b.images) {
            if(!image.resource || !overlap(target,*image.resource)) continue;
            const auto& d=image.declaration;
            const auto mask=range(*image.resource);
            const auto& r=d.subresourceRange;
            if(!mask || !b.declarations_complete || b.inside_render_pass || b.flags || e.inherited_scope || d.pNext ||
                d.image!=target.image || r.baseMipLevel!=image.resource->subresource.baseMipLevel ||
                (r.levelCount!=image.resource->subresource.levelCount && r.levelCount!=VK_REMAINING_MIP_LEVELS) ||
                r.aspectMask!=VK_IMAGE_ASPECT_COLOR_BIT || r.baseArrayLayer ||
                (r.layerCount!=1 && r.layerCount!=VK_REMAINING_ARRAY_LAYERS) ||
                d.srcQueueFamilyIndex!=VK_QUEUE_FAMILY_IGNORED || d.dstQueueFamilyIndex!=VK_QUEUE_FAMILY_IGNORED) return {};
            for(uint32_t i{};i<10;++i) if(mask&(1u<<i)) {
                auto& l=chain.levels[i];
                if(d.oldLayout==VK_IMAGE_LAYOUT_UNDEFINED || (layouts[i] && layouts[i]!=d.oldLayout)) l={};
                layouts[i]=d.newLayout;
                const bool grant=l.writer.execution && before(l.writer,op) &&
                    (stages(b.source_stages)&VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT) &&
                    (stages(b.destination_stages)&VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT) &&
                    (accesses(d.srcAccessMask)&VK_ACCESS_SHADER_WRITE_BIT) &&
                    (accesses(d.dstAccessMask)&VK_ACCESS_SHADER_READ_BIT);
                if(grant) l.visible_to_ray=op;
                else if(d.oldLayout!=d.newLayout) l.visible_to_ray={};
            }
        }
    }
    return {};
}

void PrivateCameraImageDependencies::reset() {
    m_clusters.reset();
    clear_images(false,"observer-reset");m_acquisitions.clear();m_queue=VK_NULL_HANDLE;m_submit=0;m_previous_legacy_sync=false;
    m_trace_scene_zone=false;m_trace_kind.reset();
}

} // namespace detroitvr
