#include "PrivateCameraResources.hpp"
#include "StockGeometryReader.hpp"
#include "StockClothReader.hpp"
#include "runtime/StockDisplayLaunch.hpp"
#include "QuanticTaaLayout.hpp"
#include "PrivateNativeCameraObserver.hpp"
#include "common/PrivateReflectionProbeOwnership.hpp"
#include "PrivateCameraAoNoise.hpp"
#include "PrivateDepthFootprint.hpp"
#include "PrivateOcclusionFootprint.hpp"
#include "PrivateSceneZoneRows.hpp"
#include "PrivateSceneZoneScope.hpp"
#include "PrivateSkinningReach.hpp"

#include <algorithm>
#include <bit>
#include <cstring>
#include <iterator>
#include <limits>
#include <string_view>
#include <utility>

namespace detroitvr {
namespace {
constexpr size_t kBytes = 32 * 1024 * 1024, kEvents = 32768, kRegions = 256;
// Only the pinned stock matrix writer can use the larger index tables.
// Keep private replay and all other submit-time reads at their original limits.
constexpr size_t kStockMatrixLanes=16384, kStockIndexBytes=kStockMatrixLanes*sizeof(uint32_t);
VkImageSubresourceRange range(VkImageSubresourceLayers layers) {
    return {layers.aspectMask, layers.mipLevel, 1, layers.baseArrayLayer, layers.layerCount};
}
bool interval(VkDeviceSize total, VkDeviceSize offset, VkDeviceSize size) {
    return size && offset < total && size <= total - offset;
}
bool generated_transfer(const PrivateCameraResources::CameraRecording& recording,
    const PrivateCameraResources::RecordedCameraCommand::GeneratedSeed& seed,
    const PrivateCameraResources::BufferSlice& destination,uint64_t dispatch,bool published) {
    const auto original=seed.original.order;
    if(!original || original>UINT64_MAX-5 || dispatch!=original+4) return false;
    const auto copy=std::lower_bound(recording.buffer_writes.begin(),recording.buffer_writes.end(),original+2,
        [](const auto& w,uint64_t order){return w.order<order;});
    if(copy==recording.buffer_writes.end() || copy->order!=original+2 || copy->copy_source!=seed.source ||
        copy->resource!=destination) return false;
    const auto barrier=[&](uint64_t order,VkPipelineStageFlags source,VkPipelineStageFlags target,size_t count) {
        const auto event=std::lower_bound(recording.barriers.begin(),recording.barriers.end(),order,
            [](const auto& b,uint64_t n){return b.order<n;});
        return event!=recording.barriers.end() && event->order==order && event->declarations_complete &&
            !event->inside_render_pass && !event->flags && event->source_stages==source && event->destination_stages==target &&
            event->memory.empty() && event->images.empty() && event->private_buffers.empty() && event->buffers.size()==count
            ? &*event : nullptr;
    };
    const auto matches=[](const PrivateCameraResources::BufferBarrier& b,const PrivateCameraResources::BufferSlice& slice,
        VkAccessFlags source,VkAccessFlags target) {
        const auto& v=b.declaration;
        return b.resource==slice && v.buffer==slice.buffer && v.offset==slice.offset && v.size==slice.size &&
            !v.pNext && v.srcQueueFamilyIndex==VK_QUEUE_FAMILY_IGNORED && v.dstQueueFamilyIndex==VK_QUEUE_FAMILY_IGNORED &&
            v.srcAccessMask==source && v.dstAccessMask==target;
    };
    constexpr auto all=VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, transfer=VK_PIPELINE_STAGE_TRANSFER_BIT;
    constexpr auto read_write=VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT;
    const auto* prepare=barrier(original+1,all,transfer,2);
    const auto* copied=barrier(original+3,transfer,all,2);
    if(!prepare || !copied ||
        !matches(prepare->buffers[0],seed.source,VK_ACCESS_MEMORY_WRITE_BIT,VK_ACCESS_TRANSFER_READ_BIT) ||
        !matches(prepare->buffers[1],destination,read_write,VK_ACCESS_TRANSFER_WRITE_BIT) ||
        !matches(copied->buffers[0],seed.source,VK_ACCESS_TRANSFER_READ_BIT,read_write) ||
        !matches(copied->buffers[1],destination,VK_ACCESS_TRANSFER_WRITE_BIT,read_write)) return false;
    if (!published) return true;
    const auto* visible=barrier(dispatch+1,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,all,1);
    return visible && matches(visible->buffers[0],destination,VK_ACCESS_SHADER_WRITE_BIT,read_write);
}

using R=PrivateCameraResources;
using Call=R::RecordedCameraCommand;
using Role=QuanticCameraBufferRole;
bool same_image_slice(const R::ImageSlice& a,const R::ImageSlice& b) {
    const auto& x=a.subresource;const auto& y=b.subresource;
    return a.image==b.image && a.image_generation==b.image_generation && a.view==b.view &&
        a.view_generation==b.view_generation && a.allocation==b.allocation &&
        a.allocation_generation==b.allocation_generation && a.memory_offset==b.memory_offset &&
        a.memory_size==b.memory_size && a.extent.width==b.extent.width && a.extent.height==b.extent.height &&
        a.extent.depth==b.extent.depth && a.format==b.format && a.storage_format==b.storage_format &&
        a.swapchain==b.swapchain && a.swapchain_generation==b.swapchain_generation &&
        x.aspectMask==y.aspectMask && x.baseMipLevel==y.baseMipLevel && x.levelCount==y.levelCount &&
        x.baseArrayLayer==y.baseArrayLayer && x.layerCount==y.layerCount;
}
R::BufferSlice slice_of(const R::ShaderBufferAccess& b) {
    return {b.buffer,b.allocation,b.buffer_generation,b.allocation_generation,b.offset,b.range,b.allocation_offset};
}
const R::ShaderBufferAccess* access_at(const Call& call,uint32_t set,uint32_t binding) {
    const R::ShaderBufferAccess* found{};
    for(const auto& b:call.buffers) if(b.set==set && b.binding==binding) {
        if(found || b.element) return nullptr;
        found=&b;
    }
    return found;
}
struct Replacement {
    const PrivateCameraBufferBinding* binding{};
    uint64_t transaction{};
};
Replacement replacement_at(const Call& call,const R::ShaderBufferAccess& b) {
    Replacement found;
    for(const auto& redirect:call.redirections) if(redirect.set==b.set) {
        for(const auto& replacement:redirect.replacements) if(replacement.binding==b.binding && !replacement.element) {
            if(found.binding || !redirect.transaction || !redirect.updates.current() ||
                replacement.range!=b.range || !replacement.shared ||
                replacement.buffer!=replacement.shared.buffer() || replacement.buffer==b.buffer) return {};
            found={&replacement,redirect.transaction};
        }
    }
    return found;
}
}

#define OBSERVE try { auto guard = lock(); if (m_failed) return;
#define OBSERVED } catch (...) { unsupported(); }

bool PrivateCameraResources::charge_event(Command& command, size_t bytes) {
    if (m_recorded_calls >= kEvents || command.order == UINT64_MAX || bytes > kBytes - m_recorded_bytes) {
        unsupported(); return false;
    }
    ++m_recorded_calls; ++command.order;
    m_recorded_bytes += bytes; command.camera_bytes += bytes;
    return true;
}

void PrivateCameraResources::buffer_write(VkCommandBuffer cb,VkBuffer buffer,VkDeviceSize offset,VkDeviceSize size) OBSERVE
    const auto c=m_commands.find(cb);if(c==m_commands.end() || !c->second.recording) return;
    auto& command=c->second;
    CameraRecording::BufferWrite event;event.resource=buffer_slice(buffer,offset,size);
    if(!charge_event(command,sizeof(event))) return;
    event.order=command.order;command.camera_recording.buffer_writes.push_back(std::move(event));
OBSERVED

void PrivateCameraResources::buffer_copy(VkCommandBuffer cb,VkBuffer source,VkBuffer destination,const VkBufferCopy& region) OBSERVE
    const auto c=m_commands.find(cb);if(c==m_commands.end() || !c->second.recording) return;
    CameraRecording::BufferWrite event;event.resource=buffer_slice(destination,region.dstOffset,region.size);
    event.copy_source=buffer_slice(source,region.srcOffset,region.size);
    auto& command=c->second;if(!charge_event(command,sizeof(event))) return;
    event.order=command.order;command.camera_recording.buffer_writes.push_back(std::move(event));
OBSERVED

void PrivateCameraResources::clear_image(VkCommandBuffer cb,VkImage image,VkImageLayout layout,
    VkClearValue value,bool depth_stencil,std::span<const VkImageSubresourceRange> ranges) OBSERVE
    const auto c=m_commands.find(cb);if(c==m_commands.end() || !c->second.recording) return;
    if(ranges.empty() || ranges.size()>kRegions) {unsupported();return;}
    auto& command=c->second;
    ImageMutation event;event.kind=depth_stencil ? ImageMutation::Kind::ClearDepthStencil : ImageMutation::Kind::ClearColor;
    event.destination=image;event.layout=layout;event.clear=value;
    event.resources_complete=!command.inside_render_pass && !(command.flags&VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT);
    event.ranges.assign(ranges.begin(),ranges.end());
    for(const auto& range:ranges) {
        auto slice=image_slice(image,range);event.resources_complete &= slice.has_value();
        event.images.push_back(slice.value_or(ImageSlice{}));
    }
    if(!charge_event(command,sizeof(event)+ranges.size()*(sizeof(VkImageSubresourceRange)+sizeof(ImageSlice)))) return;
    event.order=command.order;command.camera_recording.image_mutations.push_back(std::move(event));
OBSERVED

void PrivateCameraResources::buffer_to_image(VkCommandBuffer cb,VkBuffer source,VkImage destination,
    VkImageLayout layout,std::span<const VkBufferImageCopy> regions) OBSERVE
    const auto c=m_commands.find(cb);if(c==m_commands.end() || !c->second.recording) return;
    if(regions.empty() || regions.size()>kRegions) {unsupported();return;}
    auto& command=c->second;
    ImageMutation event;event.kind=ImageMutation::Kind::BufferUpload;event.destination=destination;event.layout=layout;
    // Retain source allocation identity; format/row-pitch addressing and pixel
    // lineage are NOT inferred from an arbitrary byte-buffer descriptor.
    event.source=buffer_slice(source,0,VK_WHOLE_SIZE);
    if(const auto b=m_buffers.find(source);b!=m_buffers.end()) event.upload_source_usage=b->second.usage;
    event.resources_complete=event.source.has_value() && !command.inside_render_pass &&
        !(command.flags&VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT);
    event.regions.assign(regions.begin(),regions.end());
    for(const auto& region:regions) {
        auto slice=image_slice(destination,range(region.imageSubresource));event.resources_complete &= slice.has_value();
        event.images.push_back(slice.value_or(ImageSlice{}));
    }
    if(!charge_event(command,sizeof(event)+regions.size()*(sizeof(VkBufferImageCopy)+sizeof(ImageSlice)))) return;
    event.order=command.order;command.camera_recording.image_mutations.push_back(std::move(event));
OBSERVED

void PrivateCameraResources::clear_attachments(VkCommandBuffer cb,std::span<const VkClearAttachment> attachments,
    std::span<const VkClearRect> rectangles) OBSERVE
    const auto c=m_commands.find(cb);if(c==m_commands.end() || !c->second.recording) return;
    if(attachments.empty() || rectangles.empty() || attachments.size()>64 || rectangles.size()>kRegions) {unsupported();return;}
    auto& command=c->second;
    if(command.hud.active) for(const auto& a:attachments) {
        if(!(a.aspectMask&VK_IMAGE_ASPECT_STENCIL_BIT)) continue;
        if(rectangles.size()==1) command.hud.prompt.clear(command.hud.size,a,rectangles.front());
        else command.hud.prompt.local=command.hud.prompt.paired=false;
    }
    ImageMutation event;event.kind=ImageMutation::Kind::Attachments;event.render_scope=command.render_scope;
    event.resources_complete=command.inside_render_pass || (command.flags&VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT);
    event.attachments.assign(attachments.begin(),attachments.end());event.rectangles.assign(rectangles.begin(),rectangles.end());
    if(!charge_event(command,sizeof(event)+attachments.size()*sizeof(VkClearAttachment)+rectangles.size()*sizeof(VkClearRect))) return;
    event.order=command.order;command.camera_recording.image_mutations.push_back(std::move(event));
OBSERVED

size_t PrivateCameraResources::DrawBindings::bytes() const noexcept {
    size_t size=sizeof(*this)+vertices.size()*sizeof(Vertex)+sets.size()*sizeof(Set)+
        raster.viewports.size()*sizeof(VkViewport)+raster.scissors.size()*sizeof(VkRect2D);
    for(const auto& set:sets) size+=set.offsets.size()*sizeof(uint32_t);
    return size;
}

std::shared_ptr<const PrivateCameraResources::DrawBindings> PrivateCameraResources::snapshot_draw_bindings(
    const Command& command,const Pipeline& pipeline,const RecordedCameraCommand& call) const {
    using Kind=ShaderCommand;
    if(!m_draw_journal || !call.potential_work || command.conditional_scope_seen) return {};
    const bool inline_tail=command.replay_primary && command.reflection_seen && command.camera_recording.calls.size()<5;
    const bool compute=pipeline.point==VK_PIPELINE_BIND_POINT_COMPUTE;
    if(compute) {
        if(!inline_tail || command.inside_render_pass || call.kind!=Kind::Dispatch || !call.dispatch) return {};
    } else if(!(command.inside_render_pass || (command.flags&VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT)) ||
        (!call.scene_zone_writer_slots && !call.scene_zone_reflection && !(inline_tail && call.kind==Kind::Draw)) ||
        (call.kind==Kind::Draw ? !call.draw :
            ((call.kind!=Kind::DrawIndexed && call.kind!=Kind::DrawIndexedIndirect) || !call.indexed))) return {};
    DrawBindings result;
    if(!compute) {
        auto raster=command.replay_raster.capture(pipeline.replay_raster);
        if(!raster) return {};
        result.raster=std::move(*raster);
    }
    result.layout=pipeline.layout;result.layout_generation=pipeline.layout_generation;
    auto remaining=compute ? 0u : pipeline.replay_raster.vertex_bindings;
    while(remaining) {
        const auto slot=uint32_t(std::countr_zero(remaining));remaining&=remaining-1;
        const auto b=command.vertices.find(slot);
        if(b==command.vertices.end()) return {};
        const auto slice=buffer_slice(b->second.buffer,b->second.offset,VK_WHOLE_SIZE);
        if(!slice || slice->buffer_generation!=b->second.generation) return {};
        result.vertices.push_back({slot,*slice});
    }
    if(call.indexed) {
        if(!command.index) return {};
        const auto& b=*command.index;
        if(buffer_slice(b.slice.buffer,b.slice.offset,b.slice.size)!=b.slice) return {};
        if(const auto* d=std::get_if<RecordedCameraCommand::IndexedArguments>(&*call.indexed)) {
            const uint64_t element=b.type==VK_INDEX_TYPE_UINT16 ? 2 : b.type==VK_INDEX_TYPE_UINT32 ? 4 : 1;
            if((uint64_t(d->first_index)+d->indices)*element>b.slice.size) return {};
        }
        result.index=b;
    }
    const auto pl=m_pipeline_layouts.find(result.layout);
    if(pl==m_pipeline_layouts.end() || !pl->second.plain_draw || pl->second.generation!=result.layout_generation) return {};
    for(const auto& [binding,stages]:pipeline.resource_stages) {
        if(!stages) continue;
        const auto index=binding.first;
        if(!result.sets.empty() && result.sets.back().index==index) continue;
        const auto bound=command.sets.find({pipeline.point,index});
        if(bound==command.sets.end() || bound->second.layout!=result.layout ||
            bound->second.layout_generation!=result.layout_generation || index>=pl->second.sets.size() ||
            bound->second.offsets.size()>128) return {};
        const auto set=m_sets.find(bound->second.set);
        if(set==m_sets.end() || set->second.binding_generation!=bound->second.set_generation ||
            pl->second.sets[index]!=std::pair(set->second.layout,set->second.layout_generation)) return {};
        const auto* layout=set_layout(set->second);
        if(!layout) return {};
        result.mutable_descriptors|=std::any_of(layout->binding_flags.begin(),layout->binding_flags.end(),[](const auto& b){
            return bool(b.second&(VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT|VK_DESCRIPTOR_BINDING_UPDATE_UNUSED_WHILE_PENDING_BIT));
        });
        result.sets.push_back({index,bound->second.set,set->second.allocation_generation,
            set->second.binding_generation,bound->second.offsets});
    }
    return std::make_shared<const DrawBindings>(std::move(result));
}

bool PrivateCameraResources::draw_bindings_current(const RecordedCameraCommand& call) const {
    if(!call.draw_bindings) return false;
    const auto& d=*call.draw_bindings;
    const auto pl=m_pipeline_layouts.find(d.layout);
    if(pl==m_pipeline_layouts.end() || pl->second.generation!=d.layout_generation) return false;
    const auto current=[&](const BufferSlice& b) {
        return buffer_slice(b.buffer,b.offset,b.size)==b;
    };
    if((d.index && !current(d.index->slice)) ||
        !std::all_of(d.vertices.begin(),d.vertices.end(),[&](const auto& v){return current(v.slice);})) return false;
    if(call.indexed)
        if(const auto* i=std::get_if<RecordedCameraCommand::IndexedIndirectSource>(&*call.indexed);i && !current(i->arguments))
            return false;
    for(const auto& b:d.sets) {
        const auto s=m_sets.find(b.set);
        if(s==m_sets.end() || s->second.allocation_generation!=b.allocation || s->second.binding_generation!=b.generation ||
            b.index>=pl->second.sets.size() || pl->second.sets[b.index]!=std::pair(s->second.layout,s->second.layout_generation) ||
            !set_layout(s->second)) return false;
    }
    return true;
}

bool PrivateCameraResources::packed_world_secondary_candidate(VkCommandBuffer handle) const {
    const auto guard=lock();
    const auto c=m_commands.find(handle);
    if(m_failed || c==m_commands.end() || !c->second.recording || c->second.level!=VK_COMMAND_BUFFER_LEVEL_SECONDARY ||
        !c->second.replay_inheritance || c->second.inherited_subpass || c->second.conditional_scope_seen) return false;
    const auto* p=bound_pipeline(handle,VK_PIPELINE_BIND_POINT_GRAPHICS);
    return p && p->valid && p->scene_zone_writer_slots;
}

bool PrivateCameraResources::packed_reflection_tail_candidate(VkCommandBuffer handle) const {
    const auto guard=lock();
    const auto c=m_commands.find(handle);
    if(m_failed || c==m_commands.end() || !c->second.recording || !c->second.replay_primary ||
        !c->second.reflection_seen || c->second.inside_render_pass || c->second.conditional_scope_seen) return false;
    const auto* pipeline=bound_pipeline(handle,VK_PIPELINE_BIND_POINT_COMPUTE);
    return pipeline && pipeline->valid && pipeline->reflection_auxiliary==ReflectionAuxiliary::Volumetric;
}

bool PrivateCameraResources::defer_packed_world_secondary(VkCommandBuffer handle,uint64_t transaction) {
    const auto guard=lock();
    if(!transaction || !packed_world_secondary_candidate(handle)) return false;
    auto& command=m_commands.at(handle);
    if(command.next_packed_world_transaction) return false;
    command.next_packed_world_transaction=transaction;
    return true;
}

std::optional<PrivateCameraResources::PendingWorldSecondary> PrivateCameraResources::pending_world_secondary(
    const Submission& submit,uint64_t first) const try {
    auto guard=lock();
    const auto pending=m_pending_submission.lock();
    if(m_failed || pending.get()!=&submit || !submit.recordings_current || submit.result!=VK_NOT_READY ||
        !submit.sequence || !submit.queue || submit.family==VK_QUEUE_FAMILY_IGNORED ||
        !first || first>submit.execution_order.size()) return {};
    using E=Submission::Execution;
    const auto& e=submit.execution_order[first-1];
    if(e.ordinal!=first || !e.execute_event || !e.command || !e.primary || e.command==e.primary ||
        e.kind!=E::Kind::Shader || e.index || !e.inherited_scope || !e.recording ||
        e.batch>=submit.batches.size() || e.primary_index>=submit.batches[e.batch].commands.size()) return {};
    const auto& primary=submit.batches[e.batch].commands[e.primary_index];
    const auto child=m_commands.find(e.command);
    const auto root=m_commands.find(e.primary);
    if(primary.command!=e.primary || !primary.recording || primary.recording->generation!=e.primary_recording ||
        root==m_commands.end() || !root->second.executable || root->second.generation!=e.primary_recording ||
        child==m_commands.end() || !child->second.executable || !child->second.replay_inheritance ||
        child->second.conditional_scope_seen || child->second.generation!=e.recording->generation ||
        child->second.level!=VK_COMMAND_BUFFER_LEVEL_SECONDARY) return {};
    const auto& c=*e.recording;
    const auto& scope=*e.inherited_scope;
    const auto slot=PrivateSceneZoneScope::attachment_index(scope,PrivateSceneZoneScope::walking_load_scope(scope));
    const auto& state=child->second;
    if(!slot || state.inherited_pass!=scope.render_pass || state.inherited_pass_generation!=scope.render_pass_generation ||
        (state.inherited_framebuffer && (state.inherited_framebuffer!=scope.framebuffer ||
            state.inherited_framebuffer_generation!=scope.framebuffer_generation)) ||
        c.calls.empty() || c.calls.size()>1024 || c.calls.size()>submit.execution_order.size()-(first-1) ||
        !c.executions.empty() || !c.barriers.empty() || !c.transfers.empty() || !c.render_passes.empty() ||
        !c.buffer_writes.empty() || !c.image_mutations.empty()) return {};
    const auto live_scope=render_scope(scope.framebuffer,scope.render_pass,scope.subpass,scope.area);
    if(!live_scope || live_scope->framebuffer_generation!=scope.framebuffer_generation ||
        live_scope->render_pass_generation!=scope.render_pass_generation || live_scope->attachments.size()!=scope.attachments.size())
        return {};
    for(size_t n{};n<c.calls.size();++n) {
        const auto& d=c.calls[n];
        const auto& step=submit.execution_order[first-1+n];
        if(step.ordinal!=first+n || step.batch!=e.batch || step.primary_index!=e.primary_index ||
            step.primary!=e.primary || step.primary_recording!=e.primary_recording || step.execute_event!=e.execute_event ||
            step.kind!=E::Kind::Shader || step.index!=n || step.event!=d.order ||
            step.command!=e.command || step.recording!=e.recording || step.inherited_scope!=e.inherited_scope ||
            !step.draw_bindings_current || !d.draw_bindings || !d.potential_work || !d.access_reflected ||
            d.scene_zone_reflection || !(d.scene_zone_writer_slots&(1u<<*slot)) || !d.redirections.empty() ||
            !draw_bindings_current(d)) return {};
        const auto p=m_pipelines.find(d.pipeline);
        if(p==m_pipelines.end() || p->second.generation!=d.pipeline_generation || p->second.layout!=d.draw_bindings->layout)
            return {};
    }
    PendingWorldSecondary out;
    out.m_origin=pending;out.m_submit=submit.sequence;out.m_first=first;
    out.m_recording=e.recording;out.m_scope=e.inherited_scope;out.m_command=e.command;out.m_queue=submit.queue;out.m_family=submit.family;
    out.m_inheritance={VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO,nullptr,state.inherited_pass,state.inherited_subpass,
        state.inherited_framebuffer,state.inherited_occlusion,state.inherited_query_flags,0};
    return out;
} catch(...) {return {};}

bool PrivateCameraResources::pending_world_secondary_current(const PendingWorldSecondary& permit) const {
    auto guard=lock();
    const auto pending=permit.m_origin.lock();
    if(!pending || !permit || pending->sequence!=permit.m_submit) return false;
    const auto current=pending_world_secondary(*pending,permit.m_first);
    return current && current->m_recording==permit.m_recording && current->m_scope==permit.m_scope &&
        current->m_command==permit.m_command;
}

std::optional<PrivateCameraResources::BoundSet> PrivateCameraResources::pending_world_set(
    const PendingWorldSecondary& permit,size_t draw,uint32_t index) const try {
    auto guard=lock();
    if(m_failed || !permit || permit.m_origin.lock()!=m_pending_submission.lock() ||
        m_pending_submission.expired() || draw>=permit.draws().size()) return {};
    return pending_draw_set(permit.m_command,permit.m_recording->generation,permit.draws()[draw],index);
} catch(...) {return {};}

std::optional<PrivateCameraResources::BoundSet> PrivateCameraResources::pending_draw_set(
    VkCommandBuffer command,uint64_t recording,const RecordedCameraCommand& call,uint32_t index) const {
    if(!draw_bindings_current(call)) return {};
    const auto& fixed=*call.draw_bindings;
    const auto binding=std::find_if(fixed.sets.begin(),fixed.sets.end(),[&](const auto& b){return b.index==index;});
    if(binding==fixed.sets.end()) return {};
    const auto& source=m_sets.at(binding->set);
    const auto* l=set_layout(source);
    if(!l) return {};
    const CommandPoint cp{command,recording,call.order,call.pipeline,call.pipeline_generation,
        call.kind==ShaderCommand::Dispatch ? VK_PIPELINE_BIND_POINT_COMPUTE : VK_PIPELINE_BIND_POINT_GRAPHICS};
    BoundSet set{cp,binding->set,source.layout,fixed.layout,source.pool,
        source.generation,l->generation,fixed.layout_generation,source.pool_generation,index,
        m_pools.at(source.pool).flags,l->bindings,{},binding->offsets};
    set.allocation_generation=source.allocation_generation;set.binding_generation=source.binding_generation;
    if(!source.elements.visit([&](auto key,const Element& e) {
        if(!e.initialized) return true;
        if(!set.initialized.empty() && set.initialized.back().binding==key.first &&
            set.initialized.back().first_element+set.initialized.back().count==key.second)
            ++set.initialized.back().count;
        else set.initialized.push_back({key.first,key.second,1});
        return set.initialized.size()<=2048;
    })) return {};
    return descriptor_current(set,true) ? std::optional(std::move(set)) : std::nullopt;
}

bool PrivateCameraResources::submission_pending(const Submission& submit) const {
    auto guard=lock();
    return !m_failed && m_pending_submission.lock().get()==&submit && submit.recordings_current &&
        submit.sequence && submit.result==VK_NOT_READY;
}

std::optional<PrivateCameraResources::WorldPrimaryInput> PrivateCameraResources::pending_world_primary(
    const Submission& submit,uint32_t batch,uint32_t slot) const try {
    auto guard=lock();
    if(!submission_pending(submit) || batch>=submit.batches.size() || slot>=submit.batches[batch].commands.size()) return {};
    const auto& cmd=submit.batches[batch].commands[slot];
    if(!cmd.recording) return {};
    const auto& r=*cmd.recording;
    if(r.executions.empty() || r.executions.size()>128 || r.render_passes.size()!=2 ||
        !r.calls.empty() || !r.transfers.empty() || !r.buffer_writes.empty() || !r.image_mutations.empty()) return {};
    const auto& begin=r.render_passes.front();
    const auto& end=r.render_passes.back();
    if(begin.kind!=RenderPassBoundary::Kind::Begin || end.kind!=RenderPassBoundary::Kind::End ||
        !begin.after || begin.after!=end.before || begin.order>=end.order ||
        std::any_of(r.barriers.begin(),r.barriers.end(),[&](const auto& barrier) {
            return !barrier.declarations_complete || barrier.inside_render_pass || barrier.order>=begin.order ||
                !barrier.private_buffers.empty();
        })) return {};
    WorldPrimaryInput result{cmd.command,r.generation,cmd.recording,{}};
    result.children.reserve(r.executions.size());
    using E=Submission::Execution;
    for(const auto& step:submit.execution_order) {
        if(step.batch!=batch || step.primary_index!=slot || step.kind!=E::Kind::Shader || step.index) continue;
        if(result.children.size()==r.executions.size()) return {};
        const auto& exec=r.executions[result.children.size()];
        if(step.execute_event!=exec.order || exec.order<=begin.order || exec.order>=end.order ||
            step.inherited_scope!=begin.after) return {};
        auto child=pending_world_secondary(submit,step.ordinal);
        if(!child) return {};
        result.children.push_back(std::move(*child));
    }
    if(result.children.size()!=r.executions.size()) return {};
    return result;
} catch(...) {return {};}

std::optional<PrivateCameraResources::PendingReflectionPrimary> PrivateCameraResources::pending_reflection_primary(
    const Submission& submit,uint32_t batch,uint32_t slot) const try {
    auto guard=lock();
    if(!submission_pending(submit) || !submit.queue || submit.family==VK_QUEUE_FAMILY_IGNORED ||
        batch>=submit.batches.size() || slot>=submit.batches[batch].commands.size()) return {};
    const auto& source=submit.batches[batch].commands[slot];
    const auto live=m_commands.find(source.command);
    if(!source.recording || live==m_commands.end() || !live->second.replay_primary ||
        live->second.cached_recording!=source.recording || !recording_current(live->second)) return {};
    const auto& r=*source.recording;
    if(r.calls.size()!=5 || r.render_passes.size()!=8 || r.barriers.size()!=5 || !r.executions.empty() ||
        !r.transfers.empty() || !r.buffer_writes.empty() || !r.image_mutations.empty()) return {};

    // The archived walking primary has four inline passes and ends with one dispatch.
    constexpr std::array<size_t,5> image_counts{7,1,4,4,1};
    constexpr ReflectionAuxiliary phases[]{ReflectionAuxiliary::Unknown,ReflectionAuxiliary::ClearColor,
        ReflectionAuxiliary::SubsurfaceHorizontal,ReflectionAuxiliary::SubsurfaceComposite,ReflectionAuxiliary::Volumetric};
    for(size_t n{};n<image_counts.size();++n) {
        const auto& barrier=r.barriers[n];
        if(!barrier.declarations_complete || barrier.inside_render_pass || !barrier.source_stages ||
            !barrier.destination_stages || barrier.flags || !barrier.memory.empty() || !barrier.buffers.empty() ||
            !barrier.private_buffers.empty() || barrier.images.size()!=image_counts[n]) return {};
        for(const auto& i:barrier.images) {
            const auto now=image_slice(i.declaration.image,i.declaration.subresourceRange);
            if(!now || !i.resource || !same_image_slice(*now,*i.resource) ||
                i.declaration.srcQueueFamilyIndex!=VK_QUEUE_FAMILY_IGNORED ||
                i.declaration.dstQueueFamilyIndex!=VK_QUEUE_FAMILY_IGNORED) return {};
        }
        const auto& call=r.calls[n];
        if(!call.draw_bindings || !draw_bindings_current(call) ||
            !call.potential_work || !call.access_reflected || !call.buffer_bindings_complete || !call.image_bindings_complete ||
            !call.redirections.empty() || call.generated_seed || call.temporal_redirection || call.hbao_replacement || call.ssr_reset || call.ssr_ray ||
            call.scene_zone_writer_slots || call.scene_zone_reflection!=(n==0) || call.reflection_auxiliary!=phases[n] ||
            barrier.order>=call.order) return {};
        if(call.draw_bindings->mutable_descriptors) {
            const auto& sets=call.draw_bindings->sets;
            if(n || sets.size()!=1 || sets[0].index || !set_layout(m_sets.at(sets[0].set))->reflection_metadata) return {};
        }
        if(n==4) {
            if(call.kind!=ShaderCommand::Dispatch || call.inside_render_pass || !call.dispatch ||
                std::ranges::find(*call.dispatch,0u)!=call.dispatch->end() || !call.draw_bindings->vertices.empty() ||
                r.render_passes.back().order>=barrier.order) return {};
            continue;
        }
        const auto& begin=r.render_passes[2*n];const auto& end=r.render_passes[2*n+1];
        if(begin.kind!=RenderPassBoundary::Kind::Begin || begin.contents!=VK_SUBPASS_CONTENTS_INLINE ||
            end.kind!=RenderPassBoundary::Kind::End || !begin.after || begin.after!=end.before ||
            call.render_scope!=begin.after || barrier.order>=begin.order || begin.order>=call.order ||
            call.order>=end.order || end.order>=r.barriers[n+1].order || !call.inside_render_pass ||
            !begin.after->single_subpass || begin.after->subpass || call.kind!=ShaderCommand::Draw || !call.draw ||
            call.draw->vertices!=(n==0 ? 4u : 3u) || call.draw->instances!=1 || call.draw->first_vertex ||
            call.draw->first_instance || call.draw_bindings->index) return {};
        const auto& saved=*begin.after;
        const auto now=render_scope(saved.framebuffer,saved.render_pass,0,saved.area);
        if(!now || now->framebuffer_generation!=saved.framebuffer_generation ||
            now->render_pass_generation!=saved.render_pass_generation || now->attachments.size()!=saved.attachments.size()) return {};
        for(size_t i{};i<now->attachments.size();++i)
            if(!same_image_slice(now->attachments[i].image,saved.attachments[i].image)) return {};
    }
    // All events in this source slot must be the original primary's own events.
    size_t found{};
    for(const auto& step:submit.execution_order) if(step.batch==batch && step.primary_index==slot) {
        if(step.command!=source.command || step.primary!=source.command || step.recording!=source.recording ||
            step.primary_recording!=r.generation || step.execute_event || step.inherited_scope ||
            (step.kind==Submission::Execution::Kind::Shader && !step.draw_bindings_current)) return {};
        ++found;
    }
    if(found!=18) return {};
    PendingReflectionPrimary out;
    out.m_origin=m_pending_submission;out.m_recording=source.recording;out.m_command=source.command;
    out.m_queue=submit.queue;out.m_family=submit.family;out.m_batch=batch;out.m_slot=slot;
    return out;
} catch(...) {return {};}

bool PrivateCameraResources::pending_reflection_primary_current(const PendingReflectionPrimary& permit) const {
    auto guard=lock();
    const auto submit=permit.m_origin.lock();
    if(!submit) return false;
    const auto current=pending_reflection_primary(*submit,permit.m_batch,permit.m_slot);
    return current && current->m_recording==permit.m_recording && current->m_command==permit.m_command;
}

std::optional<PrivateCameraResources::BoundSet> PrivateCameraResources::pending_reflection_set(
    const PendingReflectionPrimary& permit,size_t call,uint32_t index) const try {
    auto guard=lock();
    if(m_failed || permit.m_origin.lock()!=m_pending_submission.lock() || m_pending_submission.expired() ||
        !permit.m_recording || call>=permit.recording().calls.size()) return {};
    return pending_draw_set(permit.m_command,permit.recording().generation,permit.recording().calls[call],index);
} catch(...) {return {};}

std::optional<PrivateCameraResources::ReflectionSnapshot> PrivateCameraResources::pending_reflection_snapshot(
    const PendingReflectionPrimary& permit) const try {
    auto guard=lock();
    if(!pending_reflection_primary_current(permit)) return {};
    const auto& call=permit.recording().calls.front();
    const auto& fixed=*call.draw_bindings;
    if(!call.images || fixed.sets.size()!=1 || fixed.sets[0].index) return {};
    const auto& binding=fixed.sets[0];const auto& set=m_sets.at(binding.set);
    const auto* layout=set_layout(set);
    if(!layout || !layout->reflection_metadata || binding.offsets.size()!=3) return {};
    const auto matches=[&](const auto& access) {
        return !access.set && access.descriptor_set==binding.set && access.descriptor_generation==set.generation &&
            access.binding_generation==set.binding_generation && access.read_only;
    };
    for(const auto& buf:call.buffers)
        if(!matches(buf) || buffer_slice(buf.buffer,buf.offset,buf.range)!=slice_of(buf)) return {};
    for(const auto& img:*call.images) {
        const auto now=image_slice(img.image.view);
        if(!matches(img) || !now || !same_image_slice(*now,img.image) ||
            !img.sampler || !sampler_current(img.sampler,img.sampler_generation)) return {};
    }
    return ReflectionSnapshot{binding.set,set.allocation_generation,set.generation,call.images,call.buffers};
} catch(...) {return {};}

std::optional<PrivateCameraResources::ReflectionOpticsSource> PrivateCameraResources::pending_reflection_optics(
    const PendingReflectionPrimary& permit,HostReader read) const try {
    const auto guard=lock();
    const auto snapshot=pending_reflection_snapshot(permit);
    if(!snapshot || !read) return {};
    const auto& calls=permit.recording().calls;
    if(calls.size()!=5 || calls[4].dispatch!=std::array{30u,17u,64u}) return {};
    const auto find_slice=[&](std::span<const ShaderBufferAccess> buffers,VkDescriptorSet handle,uint32_t slot,
        size_t size,VkShaderStageFlags stage,bool frozen)->std::optional<BufferSlice> {
        const auto& set=m_sets.at(handle);
        const auto* layout=set_layout(set);
        if(!layout) return {};
        const auto binding=std::ranges::find(layout->bindings,slot,&VkDescriptorSetLayoutBinding::binding);
        if(binding==layout->bindings.end() || binding->descriptorCount!=1 ||
            (binding->descriptorType!=VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER &&
                binding->descriptorType!=VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC)) return {};
        const auto match=[&](const auto& b){return !b.set && b.binding==slot;};
        const auto b=std::find_if(buffers.begin(),buffers.end(),match);
        constexpr auto allowed=VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT|VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        if(b==buffers.end() || std::count_if(buffers.begin(),buffers.end(),match)!=1 || b->element || b->range!=size ||
            b->stages!=stage || !b->read_only || (!frozen && b->update_after_bind) ||
            !(b->usage&VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT) || (b->usage&~allowed) ||
            b->descriptor_set!=handle || b->descriptor_generation!=set.generation ||
            b->binding_generation!=set.binding_generation) return {};
        const auto slice=slice_of(*b);
        return buffer_slice(b->buffer,b->offset,b->range)==slice ? std::optional(slice) : std::nullopt;
    };
    ReflectionOpticsSource source{};
    std::array<std::byte,48> composite{};
    const std::array<std::span<std::byte>,5> outputs{source.bytes.reflection,source.bytes.sss,composite,
        source.bytes.fog_common,source.bytes.fog_pass};
    constexpr std::array indices{0u,2u,3u,4u,4u}, bindings{53u,53u,53u,52u,53u};
    for(size_t n{};n<indices.size();++n) {
        const auto index=indices[n];
        VkDescriptorSet handle=snapshot->set; // The large native reflection set is metadata-only.
        if(index) {
            const auto set=pending_reflection_set(permit,index,0);
            if(!set) return {};
            handle=set->set;
        }
        const auto& buffers=index ? calls[index].buffers : snapshot->buffers;
        const auto slice=find_slice(buffers,handle,bindings[n],outputs[n].size(),
            index==4 ? VK_SHADER_STAGE_COMPUTE_BIT : VK_SHADER_STAGE_FRAGMENT_BIT,!index);
        if(!slice || !read_generated_bytes(*slice,outputs[n],read)) return {};
        source.slices[n]=*slice;
    }
    if(source.bytes.sss!=composite) return {};
    for(size_t n{};n<source.slices.size();++n) for(size_t i{};i<n;++i) {
        const auto& a=source.slices[n];const auto& b=source.slices[i];
        if(a.allocation!=b.allocation || a.allocation_generation!=b.allocation_generation) continue;
        if(i==1 && n==2 && a.memory_offset==b.memory_offset && a.size==b.size) continue;
        if(a.memory_offset>=b.memory_offset ? a.memory_offset-b.memory_offset<b.size : b.memory_offset-a.memory_offset<a.size) return {};
    }
    return source;
} catch(...) {return {};}

std::shared_ptr<const PrivateCameraResources::ReflectionPipeline> PrivateCameraResources::pending_reflection_pipeline(
    const PendingReflectionPrimary& permit) const {
    auto guard=lock();
    if(!pending_reflection_primary_current(permit)) return {};
    const auto& c=permit.recording().calls.front();
    const auto it=m_pipelines.find(c.pipeline);
    return it==m_pipelines.end() || !it->second.scene_zone_reflection || it->second.generation!=c.pipeline_generation ?
        nullptr : it->second.reflection_recipe;
}

std::optional<PrivateCameraResources::BufferSlice> PrivateCameraResources::buffer_slice(
    VkBuffer handle, VkDeviceSize offset, VkDeviceSize size) const {
    const auto b = m_buffers.find(handle);
    if (b == m_buffers.end()) {
        const auto p=m_private_buffers.find(handle);
        if(p==m_private_buffers.end() || !p->second.owner) return {};
        auto slice=p->second.slice;
        if(offset>=slice.size) return {};
        if(size==VK_WHOLE_SIZE) size=slice.size-offset;
        if(!interval(slice.size,offset,size)) return {};
        slice.offset=offset;slice.memory_offset+=offset;slice.size=size;return slice;
    }
    if (!b->second.valid) return {};
    const auto& buffer = b->second;
    if (offset >= buffer.size) return {};
    if (size == VK_WHOLE_SIZE) size = buffer.size - offset;
    const auto m = m_memories.find(buffer.memory);
    if (!interval(buffer.size, offset, size) || m == m_memories.end() || !m->second.valid ||
        m->second.generation != buffer.allocation_generation ||
        !interval(m->second.size, buffer.memory_offset, buffer.size)) return {};
    return BufferSlice{handle, buffer.memory, buffer.generation, buffer.allocation_generation,
        offset, size, buffer.memory_offset + offset};
}

std::optional<uint32_t> PrivateCameraResources::generated_replay(VkCommandBuffer cb,const BufferSlice& source) const try {
    std::scoped_lock guard(m_mutex);
    const auto c=m_commands.find(cb);
    const auto* pipeline=bound_pipeline(cb,VK_PIPELINE_BIND_POINT_COMPUTE);
    const auto buffer=m_buffers.find(source.buffer);
    if (m_failed || c==m_commands.end() || !c->second.recording || c->second.inside_render_pass ||
        (c->second.flags & VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT) || !pipeline ||
        !pipeline->generated_replay_program || buffer==m_buffers.end() ||
        !(buffer->second.usage & VK_BUFFER_USAGE_TRANSFER_SRC_BIT) || source.size%256 ||
        source.offset%4 || buffer_slice(source.buffer,source.offset,source.size)!=source) return {};
    const auto buffers=shader_buffer_accesses(cb,VK_PIPELINE_BIND_POINT_COMPUTE);
    const auto images=shader_image_accesses(cb,VK_PIPELINE_BIND_POINT_COMPUTE);
    if (!buffers || !images || !images->empty()) return {};
    unsigned writes{},viewports{};
    for (const auto& b:*buffers) {
        if (b.update_after_bind) return {}; // execution-time inputs cannot change after this preflight
        if (!b.read_only) {
            const BufferSlice actual{b.buffer,b.allocation,b.buffer_generation,b.allocation_generation,b.offset,b.range,b.allocation_offset};
            if (actual!=source || b.camera_role!=QuanticCameraBufferRole::GeneratedMatrices) return {};
            ++writes;
        } else {
            if (b.allocation==source.allocation && b.allocation_generation==source.allocation_generation &&
                (b.allocation_offset<=source.memory_offset ? source.memory_offset-b.allocation_offset<b.range :
                    b.allocation_offset-source.memory_offset<source.size)) return {};
            viewports+=b.camera_role==QuanticCameraBufferRole::ViewportInput;
        }
    }
    return writes==1 && viewports==1 ? std::optional(pipeline->generated_replay_program) : std::nullopt;
} catch (...) { return {}; }

bool PrivateCameraResources::generated_seeded(const CommandPoint& cp,const RecordedCameraCommand::GeneratedSeed& seed) try {
    auto guard=lock();
    const auto c=m_commands.find(cp.command);
    if (m_failed || c==m_commands.end() || !c->second.recording || c->second.generation!=cp.recording ||
        c->second.order!=cp.order || cp.bind_point!=VK_PIPELINE_BIND_POINT_COMPUTE ||
        seed.original.command!=cp.command || seed.original.recording!=cp.recording ||
        seed.original.pipeline!=cp.pipeline || seed.original.pipeline_generation!=cp.pipeline_generation ||
        seed.original.bind_point!=cp.bind_point ||
        !seed.destination || seed.destination.size()!=seed.source.size || seed.destination.buffer()==seed.source.buffer ||
        !seed.groups[0] || !seed.groups[1] || !seed.groups[2] || !seed.program) return false;
    auto& recording=c->second.camera_recording;
    auto& calls=recording.calls;
    if (calls.size()<2) return false;
    const auto& original=calls[calls.size()-2];auto& copy=calls.back();
    const auto destination=buffer_slice(seed.destination.buffer(),0,seed.source.size);
    if (!destination || !generated_transfer(recording,seed,*destination,cp.order,false) ||
        original.order!=seed.original.order || original.kind!=ShaderCommand::Dispatch ||
        !original.redirections.empty() || original.generated_seed || !original.buffer_bindings_complete ||
        original.pipeline!=cp.pipeline || original.pipeline_generation!=cp.pipeline_generation || original.dispatch!=seed.groups ||
        copy.order!=cp.order || copy.kind!=ShaderCommand::Dispatch || copy.generated_seed || copy.dispatch!=seed.groups ||
        generated_replay(cp.command,seed.source)!=seed.program) return false;
    copy.generated_seed=seed;
    return true;
} catch (...) { return false; }

std::optional<PrivateCameraResources::BarrierCommand> PrivateCameraResources::last_barrier(VkCommandBuffer command) const try {
    std::scoped_lock guard(m_mutex);
    const auto c=m_commands.find(command);
    if (m_failed || c==m_commands.end() || !c->second.recording || c->second.camera_recording.barriers.empty()) return {};
    const auto& b=c->second.camera_recording.barriers.back();
    return b.order==c->second.order ? std::optional(b) : std::nullopt;
} catch (...) { return {}; }

bool PrivateCameraResources::mirrored_barriers(VkCommandBuffer command, uint64_t order,
    std::span<const BarrierCommand::PrivateBuffer> buffers) try {
    auto guard=lock();const auto c=m_commands.find(command);
    const auto snapshot=last_barrier(command);
    if (!snapshot || snapshot->order!=order || !snapshot->declarations_complete || snapshot->inside_render_pass ||
        !snapshot->private_buffers.empty() || buffers.empty() || buffers.size()>kRegions) return false;
    const auto bytes=buffers.size()*sizeof(BarrierCommand::PrivateBuffer);
    if (bytes>kBytes-m_recorded_bytes) {unsupported();return false;}
    for (const auto& b:buffers) {
        const auto& d=b.declaration;const auto& o=b.original;
        if (!b.transaction || !b.allocation || d.buffer!=b.allocation.buffer() || d.pNext ||
            !interval(b.allocation.size(),d.offset,d.size) || o.size!=d.size ||
            std::none_of(snapshot->buffers.begin(),snapshot->buffers.end(),[&](const auto& source) {
                if (!source.resource) return false;
                const auto& r=*source.resource;const auto& s=source.declaration;
                return r.buffer==o.buffer && r.buffer_generation==o.buffer_generation && r.allocation==o.allocation &&
                    r.allocation_generation==o.allocation_generation && o.offset>=r.offset &&
                    interval(r.size,o.offset-r.offset,o.size) && o.memory_offset==r.memory_offset+(o.offset-r.offset) &&
                    d.srcAccessMask==s.srcAccessMask && d.dstAccessMask==s.dstAccessMask &&
                    d.srcQueueFamilyIndex==s.srcQueueFamilyIndex && d.dstQueueFamilyIndex==s.dstQueueFamilyIndex;
            })) return false;
    }
    auto& target=c->second.camera_recording.barriers.back();
    target.private_buffers.assign(buffers.begin(),buffers.end());
    m_recorded_bytes+=bytes;c->second.camera_bytes+=bytes;
    return true;
} catch (...) { unsupported();return false; }

std::optional<PrivateCameraResources::ImageSlice> PrivateCameraResources::image_slice(
    VkImage handle, VkImageSubresourceRange range) const try {
    return observed_image_slice(handle,range,false);
} catch (...) { return {}; }
std::optional<PrivateCameraResources::ImageSlice> PrivateCameraResources::observed_image_slice(
    VkImage handle, VkImageSubresourceRange range, bool observe) const try {
    std::scoped_lock guard(m_mutex);
    return observed_image_slice_locked(handle,range,observe);
} catch (...) {return {};}
std::optional<PrivateCameraResources::ImageSlice> PrivateCameraResources::observed_image_slice_locked(
    VkImage handle,VkImageSubresourceRange range,bool observe) const try {
    const auto i = m_images.find(handle);
    if (m_failed) return {};
    if (i == m_images.end()) {
        const auto p=m_private_images.find(handle);
        if(p==m_private_images.end() || !p->second.owner || range.aspectMask!=VK_IMAGE_ASPECT_COLOR_BIT ||
            range.baseMipLevel || range.baseArrayLayer ||
            (range.levelCount!=1 && range.levelCount!=VK_REMAINING_MIP_LEVELS) ||
            (range.layerCount!=1 && range.layerCount!=VK_REMAINING_ARRAY_LAYERS)) return {};
        auto slice=p->second.slice;slice.view={};slice.view_generation=0;slice.format=slice.storage_format;
        return slice;
    }
    if (!i->second.valid || (i->second.opaque_alias && (!observe || range.aspectMask!=VK_IMAGE_ASPECT_COLOR_BIT)))
        return {};
    const auto& image = i->second; const auto& info = image.info;
    if (!range.aspectMask || range.baseMipLevel >= info.mipLevels || range.baseArrayLayer >= info.arrayLayers) return {};
    if (range.levelCount == VK_REMAINING_MIP_LEVELS) range.levelCount = info.mipLevels - range.baseMipLevel;
    if (range.layerCount == VK_REMAINING_ARRAY_LAYERS) range.layerCount = info.arrayLayers - range.baseArrayLayer;
    if (!range.levelCount || !range.layerCount || range.levelCount > info.mipLevels - range.baseMipLevel ||
        range.layerCount > info.arrayLayers - range.baseArrayLayer) return {};
    if (image.swapchain) {
        const auto s = m_swapchains.find(image.swapchain);
        if (s == m_swapchains.end() || !s->second.valid || s->second.generation != image.swapchain_generation ||
            std::find(s->second.images.begin(), s->second.images.end(), handle) == s->second.images.end()) return {};
        // WSI owns the allocation. Do not invent a VkDeviceMemory handle or
        // treat image inventory as proof of acquisition/presentation ownership.
        return ImageSlice{handle, {}, {}, image.generation, 0, 0, 0, 0, range, info.extent, info.format, info.samples,
            image.swapchain, image.swapchain_generation,
            static_cast<uint32_t>(std::find(s->second.images.begin(),s->second.images.end(),handle)-s->second.images.begin()), info.format,
            info.usage,info.sharingMode};
    }
    const auto m = m_memories.find(image.memory);
    if (m == m_memories.end() || !m->second.valid || m->second.generation != image.allocation_generation ||
        !interval(m->second.size, image.memory_offset, image.memory_size)) return {};
    if(image.opaque_alias) {
        const auto owner=m_images.find(m->second.dedicated_image);
        if(owner==m_images.end() || !owner->second.valid || owner->second.generation!=m->second.dedicated_generation)
            return {};
    }
    return ImageSlice{handle, {}, image.memory, image.generation, 0, image.allocation_generation,
        image.memory_offset, image.memory_size, range,
        {std::max(1u, info.extent.width >> range.baseMipLevel), std::max(1u, info.extent.height >> range.baseMipLevel),
            std::max(1u, info.extent.depth >> range.baseMipLevel)},
        info.format, info.samples, {}, 0, UINT32_MAX, image.opaque_alias ? VK_FORMAT_UNDEFINED : info.format,info.usage,info.sharingMode, {},
        image.concurrent_families,image.concurrent_family_count,info.imageType};
} catch (...) { return {}; }

void PrivateCameraResources::swapchain(VkSwapchainKHR handle, const VkSwapchainCreateInfoKHR& info) OBSERVE
    destroy_swapchain(handle);
    if (!handle || m_swapchains.size() >= 64) {unsupported(); return;}
    Swapchain s; s.generation = next();
    const auto* mode=static_cast<const VkBaseInStructure*>(info.pNext);
    // Detroit's Windows fullscreen chain selects presentation behavior and a
    // monitor. It does not change the images' allocation, format, or subresources.
    const bool fullscreen=mode && mode->sType==VK_STRUCTURE_TYPE_SURFACE_FULL_SCREEN_EXCLUSIVE_INFO_EXT &&
        mode->pNext && mode->pNext->sType==VK_STRUCTURE_TYPE_SURFACE_FULL_SCREEN_EXCLUSIVE_WIN32_INFO_EXT &&
        !mode->pNext->pNext;
    s.valid = (!mode || fullscreen) && !info.flags && info.imageExtent.width && info.imageExtent.height && info.imageArrayLayers;
    s.image_info = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    auto& image = s.image_info; image.imageType = VK_IMAGE_TYPE_2D; image.format = info.imageFormat;
    image.extent = {info.imageExtent.width, info.imageExtent.height, 1}; image.mipLevels = 1;
    image.arrayLayers = info.imageArrayLayers; image.samples = VK_SAMPLE_COUNT_1_BIT;
    image.usage = info.imageUsage; image.sharingMode = info.imageSharingMode;
    m_swapchains[handle] = std::move(s);
OBSERVED
void PrivateCameraResources::swapchain_images(VkSwapchainKHR handle, std::span<const VkImage> images, VkResult result) OBSERVE
    const auto s = m_swapchains.find(handle); if (s == m_swapchains.end() || !s->second.valid) return;
    if (result != VK_SUCCESS) return; // VK_INCOMPLETE is not a full inventory.
    m_image_epoch = next();
    if (images.empty() || images.size() > 64) {s->second.valid = false; return;}
    for (size_t n{}; n < images.size(); ++n)
        if (!images[n] || std::find(images.begin(), images.begin() + n, images[n]) != images.begin() + n) {
            s->second.valid = false; return;
        }
    if (!s->second.images.empty()) {
        if (s->second.images.size() != images.size() || !std::equal(images.begin(), images.end(), s->second.images.begin()))
            s->second.valid = false;
        return;
    }
    if (images.size() > 16384 - m_images.size()) {unsupported(); return;}
    for (const auto handle : images) if (m_images.contains(handle)) {s->second.valid = false; return;}
    s->second.images.assign(images.begin(), images.end()); m_image_epoch = next();
    for (const auto image : images) {
        Image i; i.generation = next(); i.info = s->second.image_info; i.valid = true;
        i.swapchain = handle; i.swapchain_generation = s->second.generation;
        m_images[image] = i;
    }
OBSERVED
void PrivateCameraResources::destroy_swapchain(VkSwapchainKHR handle) OBSERVE
    if (!handle) return;
    m_draw_window.stock_display.reset();
    m_image_epoch = next();
    for (auto i = m_images.begin(); i != m_images.end();)
        if (i->second.swapchain == handle) i = m_images.erase(i); else ++i;
    m_swapchains.erase(handle);
OBSERVED

void PrivateCameraResources::describe_barrier(BarrierCommand& event,const Command& command, VkPipelineStageFlags source,
    VkPipelineStageFlags destination, VkDependencyFlags flags, std::span<const VkMemoryBarrier> memory,
    std::span<const VkBufferMemoryBarrier> buffers, std::span<const VkImageMemoryBarrier> images) const {
    event.source_stages = source; event.destination_stages = destination; event.flags = flags;
    event.inside_render_pass = command.inside_render_pass || (command.flags & VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT);
    event.render_scope = command.render_scope; event.declarations_complete = true;
    using Kind = BarrierCommand::Rejection::Kind;
    const auto reject=[&](const char* reason,Kind kind,size_t index) {
        event.declarations_complete=false;
        if(m_draw_journal && !event.rejection.reason) event.rejection={reason,static_cast<uint32_t>(index),kind};
    };
    for (auto declaration : memory) {
        if(declaration.sType!=VK_STRUCTURE_TYPE_MEMORY_BARRIER || declaration.pNext)
            reject("memory-header",Kind::Memory,event.memory.size());
        declaration.pNext = nullptr; event.memory.push_back(declaration);
    }
    for (auto declaration : buffers) {
        if(declaration.sType!=VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER || declaration.pNext)
            reject("buffer-header",Kind::Buffer,event.buffers.size());
        declaration.pNext = nullptr;
        auto resource = buffer_slice(declaration.buffer, declaration.offset, declaration.size);
        if(!resource) reject("buffer-slice-unproven",Kind::Buffer,event.buffers.size());
        event.buffers.push_back({declaration, std::move(resource)});
    }
    for (auto declaration : images) {
        if(declaration.sType!=VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER || declaration.pNext)
            reject("image-header",Kind::Image,event.images.size());
        declaration.pNext = nullptr;
        constexpr auto undefined=VK_IMAGE_LAYOUT_UNDEFINED,color=VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        constexpr auto readable=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,general=VK_IMAGE_LAYOUT_GENERAL;
        const auto old=declaration.oldLayout, next=declaration.newLayout;
        const bool known_alias_transition=(old==undefined && (next==color || next==general)) ||
            (old==color && (next==color || next==readable)) || (old==general && next==readable) ||
            (old==readable && (next==general || next==color));
        auto resource = observed_image_slice_locked(declaration.image,declaration.subresourceRange,
            known_alias_transition && !event.inside_render_pass && declaration.srcQueueFamilyIndex==VK_QUEUE_FAMILY_IGNORED &&
                declaration.dstQueueFamilyIndex==VK_QUEUE_FAMILY_IGNORED);
        if(!resource) {
            const char* reason="image-slice-unproven";
            if(m_draw_journal && !event.rejection.reason) {
                const auto image=m_images.find(declaration.image);
                if(image==m_images.end() && !m_private_images.contains(declaration.image)) reason="untracked-image";
                else if(image!=m_images.end() && !image->second.valid && image->second.invalid_reason)
                    reason=image->second.invalid_reason;
            }
            reject(reason,Kind::Image,event.images.size());
        }
        event.images.push_back({declaration, std::move(resource)});
    }
}
void PrivateCameraResources::pipeline_barrier(VkCommandBuffer cb, VkPipelineStageFlags source,
    VkPipelineStageFlags destination, VkDependencyFlags flags, std::span<const VkMemoryBarrier> memory,
    std::span<const VkBufferMemoryBarrier> buffers, std::span<const VkImageMemoryBarrier> images) try {
    DVR_COST(Barrier);
    // Allocate for this call only. The resource snapshots, generation checks
    // and order assignment still happen together under the ledger.
    if (memory.size() > kRegions || buffers.size() > kRegions || images.size() > kRegions) {unsupported(); return;}
    BarrierCommand event;
    event.memory.reserve(memory.size());
    event.buffers.reserve(buffers.size());
    event.images.reserve(images.size());
    auto guard=lock();if(m_failed) return;
    const auto c = m_commands.find(cb); if (c == m_commands.end() || !c->second.recording) return;
    auto& command=c->second;
    describe_barrier(event,command,source,destination,flags,memory,buffers,images);
    const auto bytes = sizeof(event) + event.memory.size() * sizeof(VkMemoryBarrier) +
        event.buffers.size() * sizeof(BufferBarrier) + event.images.size() * sizeof(ImageBarrier);
    if (!charge_event(command, bytes)) return;
    event.order = command.order; command.camera_recording.barriers.push_back(std::move(event));
OBSERVED

void PrivateCameraResources::event_marker(VkCommandBuffer cb,VkEvent handle,VkPipelineStageFlags stages,bool reset) OBSERVE
    const auto it=m_commands.find(cb);if(it==m_commands.end() || !it->second.recording) return;
    auto& cmd=it->second;
    if(!charge_event(cmd,sizeof(ImageMutation))) return;
    ImageMutation marker;
    marker.kind=reset ? ImageMutation::Kind::EventReset : ImageMutation::Kind::EventSet;
    marker.order=cmd.order;marker.event=handle;marker.event_stages=stages;
    marker.resources_complete=handle && stages;
    cmd.camera_recording.image_mutations.push_back(std::move(marker));
OBSERVED

void PrivateCameraResources::event_wait(VkCommandBuffer cb,std::span<const VkEvent> events,VkPipelineStageFlags src,
    VkPipelineStageFlags dst,std::span<const VkMemoryBarrier> memory,std::span<const VkBufferMemoryBarrier> buffers,
    std::span<const VkImageMemoryBarrier> images) OBSERVE
    const auto it=m_commands.find(cb);if(it==m_commands.end() || !it->second.recording) return;
    auto& cmd=it->second;
    if(memory.size()>kRegions || buffers.size()>kRegions || images.size()>kRegions) {unsupported();return;}
    const size_t bytes=sizeof(ImageMutation)+sizeof(BarrierCommand)+memory.size()*sizeof(VkMemoryBarrier)+
        buffers.size()*sizeof(BufferBarrier)+images.size()*sizeof(ImageBarrier);
    if(!charge_event(cmd,bytes)) return;
    auto dep=std::make_shared<BarrierCommand>();
    describe_barrier(*dep,cmd,src,dst,0,memory,buffers,images);
    dep->order=cmd.order;
    ImageMutation wait;
    wait.kind=ImageMutation::Kind::EventWait;wait.order=cmd.order;
    wait.event=events.size()==1 ? events.front() : VK_NULL_HANDLE;
    wait.resources_complete=!events.empty() && src && dst && dep->declarations_complete;
    if(m_draw_journal) {++m_draw_window.wait_commands;m_draw_window.unresolved_waits+=!wait.resources_complete;}
    wait.event_dependency=std::move(dep);
    cmd.camera_recording.image_mutations.push_back(std::move(wait));
OBSERVED

void PrivateCameraResources::transfer(Command& command, ImageTransfer event) {
    const auto count = event.copies.size() + event.blits.size() + event.resolves.size();
    if (!count || count > kRegions) {unsupported(); return;}
    event.resources_complete = !command.inside_render_pass && !(command.flags & VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT);
    const auto append = [&](const auto& region) {
        auto source = image_slice(event.source, range(region.srcSubresource));
        auto destination = image_slice(event.destination, range(region.dstSubresource));
        event.resources_complete &= source.has_value() && destination.has_value();
        event.resources.emplace_back(source.value_or(ImageSlice{}), destination.value_or(ImageSlice{}));
    };
    for (const auto& region : event.copies) append(region);
    for (const auto& region : event.blits) append(region);
    for (const auto& region : event.resolves) append(region);
    const auto bytes = sizeof(event) + event.copies.size() * sizeof(VkImageCopy) + event.blits.size() * sizeof(VkImageBlit) +
        event.resolves.size() * sizeof(VkImageResolve) + count * sizeof(std::pair<ImageSlice, ImageSlice>);
    if (!charge_event(command, bytes)) return;
    event.order = command.order; command.camera_recording.transfers.push_back(std::move(event));
}
void PrivateCameraResources::copy_image(VkCommandBuffer cb, VkImage source, VkImageLayout source_layout,
    VkImage destination, VkImageLayout destination_layout, std::span<const VkImageCopy> regions) OBSERVE
    const auto c = m_commands.find(cb); if (c == m_commands.end() || !c->second.recording) return;
    if (regions.size() > kRegions) {unsupported(); return;}
    ImageTransfer event; event.kind = ImageTransfer::Kind::Copy; event.source = source; event.destination = destination;
    event.source_layout = source_layout; event.destination_layout = destination_layout;
    event.copies.assign(regions.begin(), regions.end()); transfer(c->second, std::move(event));
OBSERVED
void PrivateCameraResources::blit_image(VkCommandBuffer cb, VkImage source, VkImageLayout source_layout,
    VkImage destination, VkImageLayout destination_layout, std::span<const VkImageBlit> regions, VkFilter filter) OBSERVE
    const auto c = m_commands.find(cb); if (c == m_commands.end() || !c->second.recording) return;
    if (regions.size() > kRegions) {unsupported(); return;}
    ImageTransfer event; event.kind = ImageTransfer::Kind::Blit; event.source = source; event.destination = destination;
    event.source_layout = source_layout; event.destination_layout = destination_layout; event.filter = filter;
    event.blits.assign(regions.begin(), regions.end()); transfer(c->second, std::move(event));
OBSERVED
void PrivateCameraResources::resolve_image(VkCommandBuffer cb, VkImage source, VkImageLayout source_layout,
    VkImage destination, VkImageLayout destination_layout, std::span<const VkImageResolve> regions) OBSERVE
    const auto c = m_commands.find(cb); if (c == m_commands.end() || !c->second.recording) return;
    if (regions.size() > kRegions) {unsupported(); return;}
    ImageTransfer event; event.kind = ImageTransfer::Kind::Resolve; event.source = source; event.destination = destination;
    event.source_layout = source_layout; event.destination_layout = destination_layout;
    event.resolves.assign(regions.begin(), regions.end()); transfer(c->second, std::move(event));
OBSERVED

void PrivateCameraResources::render_boundary(Command& command, RenderPassBoundary event) {
    if (!charge_event(command, sizeof(event) + event.clear_values.size() * sizeof(VkClearValue))) return;
    event.order = command.order; command.camera_recording.render_passes.push_back(std::move(event));
}

bool PrivateCameraResources::display_vertices_current(const DisplayVertices& vertices) const {
    const auto& s=vertices.slice;
    const auto current=m_display_vertices.find(s.buffer);
    const auto buffer=m_buffers.find(s.buffer);
    const auto memory=m_memories.find(s.allocation);
    return vertices.publication && current!=m_display_vertices.end() &&
        current->second->publication==vertices.publication && current->second->slice==s &&
        buffer_slice(s.buffer,s.offset,s.size)==std::optional(s) && memory!=m_memories.end() &&
        memory->second.valid && !memory->second.gpu_written && buffer!=m_buffers.end() &&
        buffer->second.write_epoch==vertices.write_epoch &&
        (vertices.native_unmap ? begin_vertex_upload(s.buffer,vertices.mapped_pointer).has_value() : !memory->second.pointer);
}

bool PrivateCameraResources::recording_current(const Command& command,VkCommandBuffer owner,
    DrawSubmitWindow::RecordingIssue* issue) const {
    auto generation=command.generation;
    const auto fail=[&](const char* reason,std::source_location site=std::source_location::current()) {
        if(issue && !issue->reason) *issue={owner,generation,reason,site};
        return false;
    };
    if(!command.executable) return fail("not-executable");
    if(command.conditional_scope_seen) return fail("conditional-render");
    const auto& recorded=command.recorded();
    if(command.generation!=recorded.generation) return fail("recording-generation");
    const auto descriptor_current=[&](VkDescriptorSet handle,uint64_t generation) {
        const auto s=m_sets.find(handle);
        return generation && s!=m_sets.end() && s->second.binding_generation==generation && set_layout(s->second);
    };
    std::set<const ImageAccessList*> checked_images;
    std::set<const RenderPassScope*> checked_alias_scopes;
    const auto alias_scope_current=[&](const std::shared_ptr<const RenderPassScope>& scope) {
        if(!scope || !scope->has_opaque_alias || !checked_alias_scopes.insert(scope.get()).second) return true;
        const auto framebuffer=m_framebuffers.find(scope->framebuffer);
        const auto pass=m_render_passes.find(scope->render_pass);
        return framebuffer!=m_framebuffers.end() && framebuffer->second.generation==scope->framebuffer_generation &&
            pass!=m_render_passes.end() && pass->second.generation==scope->render_pass_generation &&
            std::all_of(scope->attachments.begin(),scope->attachments.end(),[&](const auto& a) {
                if(a.image.storage_format!=VK_FORMAT_UNDEFINED) return true;
                const auto now=observed_image_slice(a.image.view,true);
                return now && same_image_slice(*now,a.image) && now->view_generation==a.image.view_generation;
            });
    };
    const auto uniform_current=[&](const RecordedCameraCommand::UniformWitness& w) {
        const auto& s=w.constants;
        const auto m=m_memories.find(s.allocation);
        if(m==m_memories.end() || !m->second.valid || m->second.gpu_written ||
            buffer_slice(s.buffer,s.offset,s.size)!=std::optional(s)) return false;
        if(w.reader) {
            const auto ptr=coherent_uniform_pointer(s,w.map_generation);
            PrivateSsrRayConstants actual;
            return ptr && s.size<=actual.size() && w.mapped_bytes.size()==s.size &&
                w.reader(ptr,actual.data(),size_t(s.size)) &&
                std::equal(w.mapped_bytes.begin(),w.mapped_bytes.end(),actual.begin());
        }
        return std::any_of(m_snapshots.begin(),m_snapshots.end(),[&](const auto& snap) {
            return snap.memory==s.allocation && snap.allocation==s.allocation_generation &&
                snap.offset==s.memory_offset && snap.bytes.size()==s.size &&
                snap.contents==w.contents && snap.producer==w.producer;
        });
    };
    const auto resources_current=[&](const CameraRecording& recording) {
        for(const auto& render:recording.render_passes)
            if(!alias_scope_current(render.before) || !alias_scope_current(render.after)) return fail("opaque-alias-scope-generation");
        for(const auto& barrier:recording.barriers) for(const auto& b:barrier.images)
            if(b.resource && b.resource->storage_format==VK_FORMAT_UNDEFINED) {
                const auto now=observed_image_slice(b.declaration.image,b.declaration.subresourceRange,true);
                if(!now || !same_image_slice(*now,*b.resource)) return fail("opaque-alias-barrier-generation");
            }
        for(const auto& m:recording.image_mutations) if(m.kind==ImageMutation::Kind::EventWait) {
            if(!m.resources_complete || !m.event_dependency) return fail("event-declarations");
            for(const auto& b:m.event_dependency->images) {
                const auto now=image_slice(b.declaration.image,b.declaration.subresourceRange);
                if(!now || !b.resource || now->image_generation!=b.resource->image_generation ||
                    now->allocation_generation!=b.resource->allocation_generation || now->allocation!=b.resource->allocation ||
                    now->swapchain_generation!=b.resource->swapchain_generation) return fail("event-image-generation");
            }
            for(const auto& b:m.event_dependency->buffers)
                if(!b.resource || buffer_slice(b.declaration.buffer,b.declaration.offset,b.declaration.size)!=b.resource) return fail("event-buffer-generation");
        }
        for(const auto& call:recording.calls) {
            if(!call.potential_work || !call.access_reflected) continue;
            if(call.hbao_replacement && (!call.hbao_replacement->descriptor.current() ||
                !call.hbao_replacement->pipeline.current() || !call.hbao_replacement->constants)) return fail("recorded-resource");
            const auto pipeline=m_pipelines.find(call.pipeline);
            if(pipeline==m_pipelines.end() || pipeline->second.generation!=call.pipeline_generation) return fail("pipeline-generation");
            if(call.ssr_reset && (!call.ssr_reset->pipeline.current() || !call.ssr_reset->transaction ||
                pipeline->second.temporal_program!=QuanticTemporalShader::NativeSsrResolve ||
                call.temporal_program!=QuanticTemporalShader::SsrCurrentOnly ||
                !uniform_current(call.ssr_reset->uniform) || !call.images || call.images->size()!=5 ||
                std::any_of(call.images->begin(),call.images->end(),[&](const auto& i) {
                    const auto image=image_slice(i.image.view);
                    return !image || image->allocation!=i.image.allocation ||
                        image->allocation_generation!=i.image.allocation_generation ||
                        (i.read_only && !sampler_current(i.sampler,i.sampler_generation));
                }))) return fail("recorded-resource");
            if(call.ssr_ray) {
                const auto& ray=*call.ssr_ray;
                if(!ray.transaction || !ray.descriptor.current() || !ray.constants || !ray.zero_motion ||
                    call.temporal_program!=QuanticTemporalShader::NativeSsrRays ||
                    pipeline->second.temporal_program!=QuanticTemporalShader::NativeSsrRays ||
                    !uniform_current(ray.native) || !call.images || call.images->size()!=9 || call.buffers.size()!=1 ||
                    !descriptor_current(ray.original_constants.descriptor_set,ray.original_constants.binding_generation)) return fail("recorded-resource");
                const auto& b=call.buffers.front();
                if(b.buffer!=ray.constants.buffer() || b.descriptor_set!=ray.descriptor.set() ||
                    buffer_slice(b.buffer,b.offset,b.range)!=BufferSlice{b.buffer,b.allocation,b.buffer_generation,
                        b.allocation_generation,b.offset,b.range,b.allocation_offset}) return fail("recorded-resource");
                for(const auto& i:*call.images) {
                    const auto image=image_slice(i.image.view);
                    if(!image || i.descriptor_set!=ray.descriptor.set() ||
                        i.descriptor_generation!=b.descriptor_generation || i.binding_generation!=b.binding_generation ||
                        image->view_generation!=i.image.view_generation || image->image!=i.image.image ||
                        image->image_generation!=i.image.image_generation || image->allocation!=i.image.allocation ||
                        image->allocation_generation!=i.image.allocation_generation ||
                        (i.sampler && !sampler_current(i.sampler,i.sampler_generation)) ||
                        (i.binding==10 && i.image.view!=ray.zero_motion.view())) return fail("recorded-resource");
                }
                continue;
            }
            if(call.ssr_mip && (call.temporal_program!=pipeline->second.temporal_program ||
                (call.temporal_program!=QuanticTemporalShader::NativeSsrMip0 &&
                    call.temporal_program!=QuanticTemporalShader::NativeSsrDownsample) ||
                !uniform_current(call.ssr_mip->uniform) || !call.images ||
                std::any_of(call.images->begin(),call.images->end(),[&](const auto& i) {
                    return i.read_only && !sampler_current(i.sampler,i.sampler_generation);
                }))) return fail("recorded-resource");
            if(call.generated_seed) {
                const auto& seed=*call.generated_seed;
                const auto target=buffer_slice(seed.destination.buffer(),0,seed.source.size);
                if(!target || !seed.destination || seed.destination.size()!=target->size ||
                    buffer_slice(seed.source.buffer,seed.source.offset,seed.source.size)!=seed.source ||
                    call.dispatch!=seed.groups || pipeline->second.generated_replay_program!=seed.program ||
                    !generated_transfer(recording,seed,*target,call.order,true)) return fail("recorded-resource");
            }
            if(call.images && (call.occlusion_downsample || call.occlusion_preparation || call.occlusion_tile_reduce ||
                call.occlusion_writer ||
                call.motion_program==QuanticMotionShader::AoReduceFragment)) {
                for(const auto& i:*call.images) if(!i.set && !i.element &&
                    ((i.binding==0 && i.sampler_lod_zero_and_one && call.occlusion_downsample) ||
                     (i.binding==2 && i.sampler_lod_zero_and_one && call.occlusion_preparation) ||
                     (i.binding==0 && i.sampler_lod_zero && (call.occlusion_preparation ||
                        call.motion_program==QuanticMotionShader::AoReduceFragment)) ||
                     (i.read_only && i.sampler_generation &&
                        (call.occlusion_preparation || call.occlusion_tile_reduce || call.occlusion_writer))) &&
                    !sampler_current(i.sampler,i.sampler_generation)) return fail("recorded-resource");
            }
            if(call.display_vertices && !display_vertices_current(*call.display_vertices)) return fail("display-vertex-generation");
            if(call.raw_depth_uv && (pipeline->second.motion_program!=QuanticMotionShader::RawDepthCopy ||
                !call.display_vertices || !PrivateDepthFootprint::triangle(call.display_vertices->bytes) ||
                !uniform_current(*call.raw_depth_uv))) return fail("recorded-resource");
            if(call.neutral_velocity) {
                if(!pipeline->second.neutral_velocity_program ||
                    !std::all_of(call.neutral_velocity->begin(),call.neutral_velocity->end(),uniform_current)) return fail("recorded-resource");
            }
            if(call.scene_color) {
                const auto& p=*call.scene_color;
                const auto& s=p.constants;
                const auto m=m_memories.find(s.allocation);
                if(pipeline->second.scene_color_program!=p.program || m==m_memories.end() ||
                    !m->second.valid || m->second.gpu_written ||
                    buffer_slice(s.buffer,s.offset,s.size)!=std::optional(s)) return fail("recorded-resource");
                if(p.reader) {
                    const auto ptr=coherent_uniform_pointer(s,p.map_generation);
                    std::array<std::byte,max_scene_color_constants> actual;
                    if(!ptr || p.mapped_bytes.size()!=s.size || !p.reader(ptr,actual.data(),size_t(s.size)) ||
                        !std::equal(p.mapped_bytes.begin(),p.mapped_bytes.end(),actual.begin())) return fail("recorded-resource");
                } else if(std::none_of(m_snapshots.begin(),m_snapshots.end(),[&](const auto& snap) {
                        return snap.memory==s.allocation && snap.allocation==s.allocation_generation &&
                            snap.offset==s.memory_offset && snap.bytes.size()==s.size &&
                            snap.contents==p.contents && snap.producer==p.producer;
                    })) return fail("recorded-resource");
            }
            if(call.temporal_redirection) {
                const auto& t=*call.temporal_redirection;
                const bool reset=call.temporal_program==QuanticTemporalShader::CurrentOnlyReset;
                if(!t.descriptor.current() || !t.constants || call.buffers.size()!=1 || !call.images ||
                    call.images->size()!=(reset ? 9u : 12u) ||
                    t.full_reset_outputs!=reset || bool(t.reset_pipeline.allocation())!=reset) return fail("recorded-resource");
                for(const auto& p:t.previous) if(bool(p)==reset) return fail("recorded-resource");
                const auto& b=call.buffers.front();const auto buffer=buffer_slice(b.buffer,b.offset,b.range);
                const auto& original=t.original_constants;
                const auto seed=buffer_slice(original.buffer,original.offset,original.range);
                // The native set was bound before our clone and restored after
                // dispatch. A non-UAB update still invalidates that recording.
                if(!descriptor_current(original.descriptor_set,original.binding_generation) ||
                    !buffer || b.buffer!=t.constants.buffer() || b.descriptor_set!=t.descriptor.set() || !b.binding_generation ||
                    buffer->buffer_generation!=b.buffer_generation || buffer->allocation!=b.allocation ||
                    buffer->allocation_generation!=b.allocation_generation || !seed ||
                    seed->buffer_generation!=original.buffer_generation || seed->allocation!=original.allocation ||
                    seed->allocation_generation!=original.allocation_generation) return fail("recorded-resource");
                for(const auto& i:*call.images) {
                    const auto image=image_slice(i.image.view);
                    if(!image || i.descriptor_set!=t.descriptor.set() || i.binding_generation!=b.binding_generation ||
                        image->view_generation!=i.image.view_generation || image->image!=i.image.image ||
                        image->image_generation!=i.image.image_generation || image->allocation!=i.image.allocation ||
                        image->allocation_generation!=i.image.allocation_generation ||
                        (i.sampler && !sampler_current(i.sampler,i.sampler_generation))) return fail("recorded-resource");
                }
                continue;
            }
            for(const auto& b:call.buffers) if(!b.update_after_bind) {
                const auto buffer=m_buffers.find(b.buffer);const auto memory=m_memories.find(b.allocation);
                if(!descriptor_current(b.descriptor_set,b.binding_generation) || buffer==m_buffers.end() ||
                    buffer->second.generation!=b.buffer_generation || memory==m_memories.end() ||
                    memory->second.generation!=b.allocation_generation) return fail("recorded-resource");
            }
            if(call.original_motion_sample) {
                const auto& original=*call.original_motion_sample;
                const auto matches_view=[&](const ShaderImageAccess& access) {
                    const auto image=image_slice(access.image.view);
                    return image && image->image==access.image.image && image->image_generation==access.image.image_generation &&
                        image->view_generation==access.image.view_generation && image->allocation==access.image.allocation &&
                        image->allocation_generation==access.image.allocation_generation && access.sampler &&
                        sampler_current(access.sampler,access.sampler_generation);
                };
                if(call.redirections.size()!=1 || !call.redirections.front().motion || !call.images ||
                    call.images->size()!=2 || !descriptor_current(original.descriptor_set,original.binding_generation) ||
                    !matches_view(original)) return fail("recorded-resource");
                const auto& redirect=call.redirections.front();
                if(redirect.motion->reset_constants) {
                    const auto b53=std::find_if(redirect.replacements.begin(),redirect.replacements.end(),[](const auto& b){
                        return b.binding==53 && !b.element && b.range==PrivateMotionReset::bytes;
                    });
                    if(b53==redirect.replacements.end() || b53->shared.buffer()!=b53->buffer ||
                        !buffer_slice(b53->buffer,0,b53->range)) return fail("recorded-resource");
                } else {
                    const auto& history=redirect.motion->history;
                    const auto allocation=m_memories.find(history.allocation);
                    if(buffer_slice(history.buffer,history.offset,history.size)!=std::optional(history) ||
                        allocation==m_memories.end() || !allocation->second.valid || allocation->second.gpu_written ||
                        std::none_of(m_snapshots.begin(),m_snapshots.end(),[&](const auto& snapshot) {
                            return snapshot.memory==history.allocation && snapshot.allocation==history.allocation_generation &&
                                snapshot.offset==history.memory_offset && snapshot.bytes.size()==history.size &&
                                snapshot.contents==redirect.motion->contents && snapshot.producer==redirect.motion->producer;
                        })) return fail("recorded-resource");
                }
                if(!redirect.updates.current() || std::any_of(call.images->begin(),call.images->end(),[&](const auto& i) {
                    return i.descriptor_set!=redirect.updates.set() || i.binding_generation!=original.binding_generation ||
                        !matches_view(i) || (!i.binding && i.image.view!=redirect.motion->sample.image.view());
                })) return fail("recorded-resource");
                continue; // b0 and b1 were both physically bound through the immutable clone.
            }
            if(call.images && checked_images.insert(call.images.get()).second) for(const auto& i:*call.images) if(!i.update_after_bind) {
                if(i.image.storage_format==VK_FORMAT_UNDEFINED) {
                    const auto now=observed_image_slice(i.image.view,true);
                    if(!now || !same_image_slice(*now,i.image) || now->view_generation!=i.image.view_generation)
                        return fail("opaque-alias-descriptor-generation");
                }
                const auto view=m_views.find(i.image.view);const auto image=m_images.find(i.image.image);
                if(!descriptor_current(i.descriptor_set,i.binding_generation) || view==m_views.end() ||
                    view->second.generation!=i.image.view_generation || image==m_images.end() ||
                    image->second.generation!=i.image.image_generation) return fail("recorded-resource");
                if(i.image.allocation) {
                    const auto memory=m_memories.find(i.image.allocation);
                    if(memory==m_memories.end() || memory->second.generation!=i.image.allocation_generation) return fail("recorded-resource");
                }
            }
        }
        return true;
    };
    // Non-UAB descriptor changes invalidate a recorded command. Checking only
    // command-buffer generations silently attributed an old texture at submit.
    // UAB contents remain explicitly unresolved, not frozen by this check.
    if(!resources_current(recorded)) return false;
    for (const auto& use : recorded.executions) {
        const auto child = m_commands.find(use.command);
        owner=use.command;generation=use.recording_generation;
        if(!use.recording || child==m_commands.end()) return fail("secondary-lifetime");
        if(!child->second.executable || child->second.level!=VK_COMMAND_BUFFER_LEVEL_SECONDARY ||
            child->second.generation!=generation) return fail("secondary-recording-generation");
        if(child->second.conditional_scope_seen) return fail("secondary-conditional-render");
        if(!use.inheritance_complete) return fail(use.inheritance_failure ? use.inheritance_failure : "secondary-inheritance");
        if(!alias_scope_current(use.inherited_scope)) return fail("opaque-alias-inherited-generation");
        if(!use.recording->executions.empty()) return fail("nested-secondary");
        if(!resources_current(*use.recording)) return false;
    }
    return true;
}

void PrivateCameraResources::note_submit_import_forward() {
    auto guard=lock();
    if(m_draw_journal) ++m_draw_window.import_forwards;
}

// Called under the resource lock; keep the first cause even if a later batch fails too.
void PrivateCameraResources::note_draw_rejection(const char* reason) {
    if(m_draw_journal && !m_draw_window.first_rejection) m_draw_window.first_rejection=reason;
}

std::optional<PrivateCameraResources::RecordedCameraCommand::SkinningWriter> PrivateCameraResources::skinning_writer(
    const Command& command,const Pipeline& pipeline,const RecordedCameraCommand& call) const {
    // Exact modules only. B24-B29 are read-only; B44/B45 are the only
    // writable bindings. This does not certify any bindless input index.
    if(!pipeline.skinning_variant || pipeline.resources.size()!=8 || !pipeline.cameras.empty() ||
        !command.replay_primary || command.conditional_scope_seen || command.inside_render_pass ||
        !call.dispatch || (*call.dispatch)[1]!=1 || (*call.dispatch)[2]!=1) return {};
    for(const auto binding:{24u,25u,26u,27u,28u,29u,44u,45u}) {
        const auto r=std::ranges::find_if(pipeline.resources,[&](const auto& res){return !res.set && res.binding==binding;});
        const auto stages=pipeline.resource_stages.find({0,binding});
        if(r==pipeline.resources.end() || r->type!=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER ||
            r->read_only!=(binding<44) || (binding>=44 && (r->runtime_array || r->count!=1)) ||
            stages==pipeline.resource_stages.end() || stages->second!=VK_SHADER_STAGE_COMPUTE_BIT) return {};
    }
    const auto it=command.sets.find({VK_PIPELINE_BIND_POINT_COMPUTE,0});
    if(it==command.sets.end() || it->second.layout!=pipeline.layout ||
        it->second.layout_generation!=pipeline.layout_generation || it->second.offsets.size()!=2) return {};
    const auto set=m_sets.find(it->second.set);
    if(set==m_sets.end() || set->second.binding_generation!=it->second.set_generation) return {};
    const auto* layout=set_layout(set->second);
    if(!layout || !layout->cluster_metadata) return {};
    return RecordedCameraCommand::SkinningWriter{it->second.set,set->second.allocation_generation,
        set->second.binding_generation,pipeline.skinning_variant};
}

std::optional<std::array<PrivateCameraResources::BufferSlice,2>> PrivateCameraResources::skinning_stores(
    const RecordedCameraCommand& call) const {
    if(!call.skinning_writer || call.packed_replay || !call.redirections.empty()) return {};
    const auto& writer=*call.skinning_writer;
    const auto set=m_sets.find(writer.set);
    const auto pipeline=m_pipelines.find(call.pipeline);
    if(set==m_sets.end() || set->second.allocation_generation!=writer.allocation ||
        set->second.binding_generation!=writer.binding_generation || pipeline==m_pipelines.end() ||
        pipeline->second.generation!=call.pipeline_generation || pipeline->second.skinning_variant!=writer.variant) return {};
    const auto* layout=set_layout(set->second);
    if(!layout || !layout->cluster_metadata) return {};
    std::array<BufferSlice,2> ranges;
    for(uint32_t i{};i<ranges.size();++i) {
        const auto binding=44+i;
        const auto entry=set->second.elements.find({binding,0});
        const auto flags=layout->binding_flags.find(binding);
        if(!entry || !entry->initialized || entry->type!=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER ||
            flags==layout->binding_flags.end() || flags->second!=VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT) return {};
        const auto slice=buffer_slice(entry->buffer.buffer,entry->buffer.offset,entry->buffer.range);
        if(!slice || slice->buffer_generation!=entry->buffer_generation ||
            !(m_buffers.at(slice->buffer).usage&VK_BUFFER_USAGE_STORAGE_BUFFER_BIT)) return {};
        ranges[i]=*slice;
    }
    return ranges;
}

void PrivateCameraResources::capture_skinning_audit(Command& command,const Pipeline& pipeline,const RecordedCameraCommand& call) {
    if(!call.dispatch || (*call.dispatch)[1]!=1 || (*call.dispatch)[2]!=1) return;
    const auto it=command.sets.find({VK_PIPELINE_BIND_POINT_COMPUTE,0});
    if(it==command.sets.end() || it->second.offsets.size()!=2 ||
        it->second.layout!=pipeline.layout || it->second.layout_generation!=pipeline.layout_generation) return;
    const auto& bound=it->second;
    const auto set=m_sets.find(bound.set);
    if(set==m_sets.end() || set->second.binding_generation!=bound.set_generation) return;
    const auto* layout=set_layout(set->second);
    if(!layout || !layout->cluster_metadata) return;
    auto& saved=command.camera_recording.skinning.emplace();
    saved.order=call.order;saved.set=bound.set;saved.set_allocation=set->second.allocation_generation;
    saved.binding_generation=bound.set_generation;saved.variant=pipeline.skinning_variant;
    saved.group_count=(*call.dispatch)[0];saved.rejected_slot=call.buffer_rejection.element;
    const auto capture=[&](uint32_t binding,uint32_t dynamic_offset,BufferSlice& slice,uint64_t& map) {
        const auto* entry=set->second.elements.find({binding,0});
        if(!entry || !entry->initialized || entry->type!=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC ||
            dynamic_offset>UINT64_MAX-entry->buffer.offset || (dynamic_offset && entry->buffer.range==VK_WHOLE_SIZE)) return;
        const auto s=buffer_slice(entry->buffer.buffer,entry->buffer.offset+dynamic_offset,entry->buffer.range);
        if(!s || s->buffer_generation!=entry->buffer_generation) return;
        const auto memory=m_memories.find(s->allocation);
        if(memory==m_memories.end()) return;
        slice=*s;map=memory->second.map_generation;
    };
    capture(24,bound.offsets[0],saved.rows,saved.row_map);
    capture(29,bound.offsets[1],saved.groups,saved.group_map);
}

bool PrivateCameraResources::capture_skinning_only(VkCommandBuffer cb,std::array<uint32_t,3> groups) try {
    auto guard=lock();
    if(!m_skinning_only || m_failed || !groups[0] || groups[0]>PrivateSkinningReach::max_dispatch_groups ||
        groups[1]!=1 || groups[2]!=1) return false;
    const auto c=m_commands.find(cb);
    if(c==m_commands.end()) return false;
    auto& command=c->second;
    if(!command.recording || !command.replay_primary || command.flags!=VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT ||
        command.conditional_scope_seen || command.inside_render_pass || command.camera_recording.skinning ||
        command.order==UINT64_MAX) return false;
    const auto* pipeline=bound_pipeline(cb,VK_PIPELINE_BIND_POINT_COMPUTE);
    if(!pipeline || !pipeline->skinning_variant) return false;
    RecordedCameraCommand call{++command.order,ShaderCommand::Dispatch,true,true};
    call.dispatch=groups;
    call.buffer_rejection.element=UINT32_MAX;
    const auto bound=command.sets.find({VK_PIPELINE_BIND_POINT_COMPUTE,0});
    if(bound!=command.sets.end()) if(const auto set=m_sets.find(bound->second.set);set!=m_sets.end()) {
        for(uint32_t i{};i<1000;++i) {
            const auto* e=set->second.elements.find({25,i});
            if(!e || !e->initialized) {call.buffer_rejection.element=i;break;}
        }
    }
    capture_skinning_audit(command,*pipeline,call);
    return command.camera_recording.skinning.has_value();
} catch(...) {return false;}

std::optional<PrivateCameraResources::SkinningReadbackSource> PrivateCameraResources::skinning_readback_source(
    VkCommandBuffer cb) const {
    auto guard=lock();
    const auto c=m_commands.find(cb);
    if(m_failed || c==m_commands.end()) return {};
    const auto& command=c->second;
    if(!command.recording || !command.replay_primary || command.flags!=VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT ||
        command.conditional_scope_seen || command.inside_render_pass || !command.camera_recording.skinning) return {};
    const auto& input=*command.camera_recording.skinning;
    if(input.order!=command.order || !input.group_count || input.group_count>PrivateSkinningReach::max_dispatch_groups) return {};
    for(const auto& slice:{input.rows,input.groups}) {
        const auto b=m_buffers.find(slice.buffer);
        if(b==m_buffers.end() || !(b->second.usage&VK_BUFFER_USAGE_TRANSFER_SRC_BIT) ||
            buffer_slice(slice.buffer,slice.offset,slice.size)!=slice) return {};
    }
    return SkinningReadbackSource{cb,command.generation,input};
}

std::optional<std::bitset<1000>> PrivateCameraResources::skinning_readback_slots(const SkinningReadbackSource& source) const {
    auto guard=lock();
    const auto c=m_commands.find(source.command);
    const auto& input=source.input;
    const auto set=m_sets.find(input.set);
    if(m_failed || c==m_commands.end() || !c->second.executable || c->second.generation!=source.recording ||
        !c->second.recorded().skinning || c->second.recorded().skinning->order!=input.order ||
        set==m_sets.end() || set->second.binding_generation!=input.binding_generation ||
        set->second.allocation_generation!=input.set_allocation || !set_layout(set->second) ||
        buffer_slice(input.rows.buffer,input.rows.offset,input.rows.size)!=input.rows ||
        buffer_slice(input.groups.buffer,input.groups.offset,input.groups.size)!=input.groups) return {};
    std::bitset<1000> slots;
    for(uint32_t i{};i<slots.size();++i) {
        const auto* entry=set->second.elements.find({25,i});
        if(!entry || !entry->initialized || entry->type!=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER) continue;
        const auto b=buffer_slice(entry->buffer.buffer,entry->buffer.offset,entry->buffer.range);
        if(b && b->buffer_generation==entry->buffer_generation) slots.set(i);
    }
    return slots;
}

void PrivateCameraResources::sample_skinning_audit(Submission& submission,HostReader read) {
    if(!read || m_skinning_audits>=32 || !flat_recorder::detailed_skinning_audit.load(std::memory_order_relaxed) ||
        std::chrono::steady_clock::now()<m_next_skinning_audit) return;
    const auto step=std::find_if(submission.execution_order.begin(),submission.execution_order.end(),[](const auto& e) {
        return e.recording->skinning && e.kind==Submission::Execution::Kind::Shader && e.recording->skinning->order==e.event;
    });
    if(step==submission.execution_order.end()) return;
    const auto& input=*step->recording->skinning;
    ++m_skinning_audits;m_next_skinning_audit=std::chrono::steady_clock::now()+std::chrono::seconds(3);
    auto& sample=submission.skinning_observation.emplace();
    sample.execution=step->ordinal;sample.variant=input.variant;sample.groups=input.group_count;sample.rejected_slot=input.rejected_slot;
    const auto set=m_sets.find(input.set);
    if(set==m_sets.end() || set->second.binding_generation!=input.binding_generation ||
        set->second.allocation_generation!=input.set_allocation || !set_layout(set->second)) return;
    const auto load=[&](const BufferSlice& original,uint64_t map,uint32_t index,auto& out) {
        const auto offset=VkDeviceSize(index)*sizeof(out);
        if(buffer_slice(original.buffer,original.offset,original.size)!=original ||
            !interval(original.size,offset,sizeof(out))) return false;
        const auto slice=buffer_slice(original.buffer,original.offset+offset,sizeof(out));
        if(!slice) return false;
        const auto ptr=coherent_uniform_pointer(*slice,map);
        return ptr && read(ptr,out.data(),sizeof(out));
    };
    const auto reach=PrivateSkinningReach::inspect(input.group_count,
        [&](uint32_t index,auto& out){return load(input.groups,input.group_map,index,out);},
        [&](uint32_t index,auto& out){return load(input.rows,input.row_map,index,out);});
    if(!reach) return;
    sample.read=true;sample.active_groups=reach->active_groups;sample.rows=reach->rows;
    sample.required=static_cast<uint32_t>(reach->required_b25.count());sample.possible=static_cast<uint32_t>(reach->possible_b25.count());
    if(sample.rejected_slot<reach->possible_b25.size()) {
        sample.reject_required=reach->required_b25.test(sample.rejected_slot);
        sample.reject_possible=reach->possible_b25.test(sample.rejected_slot);
    }
    for(uint32_t i{};i<reach->possible_b25.size();++i) {
        if(!reach->possible_b25.test(i)) continue;
        const auto* entry=set->second.elements.find({25,i});
        const auto slice=entry && entry->initialized && entry->type==VK_DESCRIPTOR_TYPE_STORAGE_BUFFER ?
            buffer_slice(entry->buffer.buffer,entry->buffer.offset,entry->buffer.range) : std::nullopt;
        if(!slice || slice->buffer_generation!=entry->buffer_generation) {
            ++sample.missing_possible;sample.missing_required+=reach->required_b25.test(i);
        }
    }
}

std::shared_ptr<PrivateCameraResources::Submission> PrivateCameraResources::prepare_submission(
    VkQueue queue, uint32_t family, std::span<const VkSubmitInfo> submits, VkFence fence,HostReader read_uniform,
    bool observe_zone_writers) try {
    auto guard = lock(); m_last_submission.reset();m_pending_submission.reset();
    if(m_skinning_only) return {};
    flat_recorder::Scope timing(flat_recorder::Phase::SubmitPrepare);
    if(m_draw_journal) ++m_draw_window.prepare_calls;
    if (m_failed || !queue || submits.size() > 256) {
        note_draw_rejection(m_failed ? "observer-failed" : !queue ? "null-queue" : "batch-limit");
        return {};
    }
    auto out = std::make_shared<Submission>(); out->sequence = next(); out->queue = queue;
    out->family = family; out->fence = fence; out->recordings_current = family != VK_QUEUE_FAMILY_IGNORED;
    if(!out->recordings_current) note_draw_rejection("unknown-queue-family");
    size_t commands{}, bytes{};
    for (const auto& info : submits) {
        SubmitBatch batch;
        if (info.sType != VK_STRUCTURE_TYPE_SUBMIT_INFO || info.pNext || info.commandBufferCount > 4096 - commands ||
            info.waitSemaphoreCount > 256 || info.signalSemaphoreCount > 256 ||
            (info.commandBufferCount && !info.pCommandBuffers) || (info.waitSemaphoreCount && (!info.pWaitSemaphores || !info.pWaitDstStageMask)) ||
            (info.signalSemaphoreCount && !info.pSignalSemaphores)) {
            note_draw_rejection(info.pNext ? "submit-extension" : "submit-header");
            out->recordings_current = false; break;
        }
        commands += info.commandBufferCount;
        if (info.waitSemaphoreCount) {
            batch.waits.assign(info.pWaitSemaphores, info.pWaitSemaphores + info.waitSemaphoreCount);
            batch.wait_stages.assign(info.pWaitDstStageMask, info.pWaitDstStageMask + info.waitSemaphoreCount);
        }
        if (info.signalSemaphoreCount) batch.signals.assign(info.pSignalSemaphores, info.pSignalSemaphores + info.signalSemaphoreCount);
        for (uint32_t n{}; n < info.commandBufferCount; ++n) {
            SubmittedCommand submitted{info.pCommandBuffers[n]}; const auto c = m_commands.find(submitted.command);
            if (c == m_commands.end() || c->second.level != VK_COMMAND_BUFFER_LEVEL_PRIMARY ||
                !recording_current(c->second,submitted.command,
                    m_draw_journal && !m_draw_window.first_rejection ? &m_draw_window.stale : nullptr)) {
                note_draw_rejection(c==m_commands.end() ? "unseen-command-buffer" :
                    c->second.level!=VK_COMMAND_BUFFER_LEVEL_PRIMARY ? "not-primary" : "stale-recording");
                out->recordings_current = false;
            } else {
                auto& command = c->second;
                // Charge repeated references conservatively; never retain an unbounded frame.
                if (command.camera_bytes > kBytes - bytes || command.secondary_bytes > kBytes - bytes - command.camera_bytes) {
                    note_draw_rejection("recording-byte-limit"); out->recordings_current = false; break;
                }
                bytes += command.camera_bytes + command.secondary_bytes;
                submitted.recording = command.freeze_recording();
            }
            batch.commands.push_back(std::move(submitted));
        }
        out->batches.push_back(std::move(batch));
    }
    if (out->recordings_current && !order_submission(*out,bytes,read_uniform)) {
        note_draw_rejection("recording-order"); out->recordings_current=false;
    }
    out->retained_recording_bytes=bytes;
    if (!out->recordings_current) {
        out->execution_order.clear();out->submitted_occlusion_samples.clear();out->submitted_downsample_uniforms.clear();
        out->submitted_ao_tail_uniforms.clear();out->submitted_hbao_uniforms.clear();
        out->submitted_reflection_clusters.clear();
        out->submitted_ao_noise_uploads.clear();
        out->submitted_mip0_footprints.clear();
        out->submitted_generated_writes.clear();out->submitted_generated_reads.clear();
        out->original_matrix_writes.clear();out->original_matrix_reads.clear();
        out->submitted_skinning_stores.clear();
        out->submitted_position_reads.clear();
        out->submitted_depth_alpha.clear();
        out->depth_alpha_miss.reset();
    } else if (observe_zone_writers) {
        try {observe_zone_scopes(*out,read_uniform);}
        catch (...) {out->zone_scopes.clear();out->zone_observations_truncated=true;}
        sample_skinning_audit(*out,read_uniform);
    }
    if(m_draw_journal && out->recordings_current) m_pending_submission=out;
    return out;
} catch (...) {unsupported(); return {};}

std::optional<PrivateCameraResources::ShaderImageAccess> PrivateCameraResources::current_occlusion_sample(
    const ImageAccessList& recorded) const {
    const auto slot=[](const auto& i){return i.set==1 && i.binding==17 && i.element==11;};
    const auto original=std::find_if(recorded.begin(),recorded.end(),slot);
    if(original==recorded.end() || !original->read_only || !original->update_after_bind ||
        original->stages!=VK_SHADER_STAGE_FRAGMENT_BIT || original->type!=VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER ||
        std::find_if(std::next(original),recorded.end(),slot)!=recorded.end()) return {};
    const auto set=m_sets.find(original->descriptor_set);
    if(set==m_sets.end() || set->second.binding_generation!=original->binding_generation) return {};
    const auto* layout=set_layout(set->second);
    if(!layout) return {};
    const auto flags=layout->binding_flags.find(17);
    if(flags==layout->binding_flags.end() || flags->second!=VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT) return {};
    const auto entry=set->second.elements.find({17,11});
    if(!entry || !entry->initialized || entry->type!=original->type ||
        entry->image.imageLayout!=VK_IMAGE_LAYOUT_GENERAL) return {};
    const auto& element=*entry;
    const auto image=image_slice(element.image.imageView);
    if(!image || image->view_generation!=element.view_generation || image->format!=VK_FORMAT_R8_UNORM ||
        image->sharing!=VK_SHARING_MODE_CONCURRENT || !sampler_current(element.image.sampler,element.sampler_generation)) return {};
    auto refreshed=*original;
    refreshed.image=*image;refreshed.layout=element.image.imageLayout;
    refreshed.descriptor_generation=set->second.generation;
    refreshed.sampler=element.image.sampler;refreshed.sampler_generation=element.sampler_generation;
    refreshed.sampler_lod_zero=m_samplers.at(refreshed.sampler).lod_zero;
    refreshed.sampler_nearest_clamp=m_samplers.at(refreshed.sampler).nearest_clamp;
    refreshed.sampler_linear_clamp=m_samplers.at(refreshed.sampler).linear_clamp;
    refreshed.sampler_lod_zero_and_one=m_samplers.at(refreshed.sampler).lod_zero_and_one;
    return refreshed;
}

std::optional<PrivateCameraResources::Submission::DownsampleUniform> PrivateCameraResources::occlusion_uniform(
    const RecordedCameraCommand& call,HostReader read) const {
    if(!read || !(call.occlusion_downsample || call.occlusion_tile_reduce || call.occlusion_writer) ||
        !call.potential_work || !call.access_reflected ||
        !call.buffer_bindings_complete || !call.image_bindings_complete ||
        call.kind!=ShaderCommand::Dispatch || call.inside_render_pass ||
        !call.dispatch || !call.redirections.empty() || call.buffers.size()!=1) return {};
    const auto& b=call.buffers.front();
    if(b.binding!=52 || b.stages!=VK_SHADER_STAGE_COMPUTE_BIT) return {};
    Submission::DownsampleUniform witness;
    const auto slice=submit_uniform(b,witness.bytes,read);
    if(!slice) return {};
    witness.slice=*slice;
    return witness;
}

bool PrivateCameraResources::ao_noise_upload(const ImageMutation& event,HostReader read,size_t& remaining) const {
    if(!read || !remaining) return false;
    const auto copy=PrivateCameraAoNoise::upload(event);
    if(!copy) return false;
    const auto& image=event.images[copy->mip0];
    const auto current=image_slice(image.image,image.subresource);
    if(!current || current->image_generation!=image.image_generation || current->allocation!=image.allocation ||
        current->allocation_generation!=image.allocation_generation || current->memory_offset!=image.memory_offset ||
        current->memory_size!=image.memory_size) return false;
    const auto& source=*event.source;
    const auto buffer=m_buffers.find(source.buffer);
    if(buffer==m_buffers.end() || buffer->second.usage!=VK_BUFFER_USAGE_TRANSFER_SRC_BIT ||
        buffer_slice(source.buffer,0,VK_WHOLE_SIZE)!=std::optional(source)) return false;
    const auto live=buffer_slice(source.buffer,copy->offset,copy->bytes);
    const auto memory=m_memories.find(source.allocation);
    if(!live || memory==m_memories.end()) return false;
    const auto pointer=coherent_uniform_pointer(*live,memory->second.map_generation);
    if(!pointer) return false;
    --remaining;
    std::array<std::byte,1024> texels;
    return read(pointer,texels.data(),size_t(copy->bytes)) &&
        matches_quantic_ao_noise(std::span(texels).first(size_t(copy->bytes)));
}

std::optional<PrivateCameraResources::BufferSlice> PrivateCameraResources::submit_uniform(
    const ShaderBufferAccess& b,std::span<std::byte> bytes,HostReader read) const {
    constexpr auto allowed=VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT|VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    if(!read || b.set || b.element || b.range!=bytes.size() || !b.read_only || b.update_after_bind ||
        !(b.usage&VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT) || (b.usage&~allowed) ||
        !b.binding_generation || !b.descriptor_generation) return {};
    const auto set=m_sets.find(b.descriptor_set);
    if(set==m_sets.end() || !set_layout(set->second) || set->second.binding_generation!=b.binding_generation ||
        set->second.generation!=b.descriptor_generation) return {};
    const auto slice=buffer_slice(b.buffer,b.offset,b.range);
    if(!slice || *slice!=BufferSlice{b.buffer,b.allocation,b.buffer_generation,b.allocation_generation,
        b.offset,b.range,b.allocation_offset}) return {};
    const auto memory=m_memories.find(slice->allocation);
    if(memory==m_memories.end()) return {};
    const auto pointer=coherent_uniform_pointer(*slice,memory->second.map_generation);
    if(!pointer || !read(pointer,bytes.data(),bytes.size())) return {};
    return slice;
}

std::optional<PrivateCameraResources::HbaoUniform> PrivateCameraResources::hbao_uniform(
    const CommandPoint& dispatch,const ShaderBufferAccess& b,const ImageAccessList& images,
    std::array<uint32_t,3> groups,HostReader read) const {
    if(b.binding!=52 || b.stages!=VK_SHADER_STAGE_COMPUTE_BIT || images.size()!=5 || !groups[0] ||
        !groups[1] || groups[2]!=1) return {};
    constexpr std::array slots{0u,2u,3u,16u,17u};
    constexpr std::array formats{VK_FORMAT_D32_SFLOAT,VK_FORMAT_R32_SFLOAT,VK_FORMAT_R8_UNORM,
        VK_FORMAT_R16_UINT,VK_FORMAT_R8_UINT};
    HbaoUniform result;
    for(size_t n{};n<slots.size();++n) {
        const auto i=std::find_if(images.begin(),images.end(),[&](const auto& desc){return desc.binding==slots[n];});
        const bool sampled=n<3;
        if(i==images.end() || i->set || i->element || i->update_after_bind || i->stages!=VK_SHADER_STAGE_COMPUTE_BIT ||
            i->descriptor_set!=b.descriptor_set || i->descriptor_generation!=b.descriptor_generation ||
            i->binding_generation!=b.binding_generation || !i->image.allocation || i->image.allocation==b.allocation ||
            i->image.swapchain || i->image.format!=formats[n] || i->read_only!=sampled ||
            i->layout!=(sampled ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_GENERAL) ||
            i->type!=(sampled ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE) ||
            (sampled && !sampler_current(i->sampler,i->sampler_generation))) return {};
        if(!i->image.view || !i->image.view_generation) return {};
        if(n==0) {
            const auto& e=i->image.extent;
            if(!e.width || !e.height || e.depth!=1 || groups[0]!=(e.width-1)/16+1 ||
                groups[1]!=(e.height-1)/16+1) return {};
            result.depth_view=i->image.view;result.depth_view_generation=i->image.view_generation;
        }
        if(n==1) {result.pyramid_view=i->image.view;result.pyramid_view_generation=i->image.view_generation;}
    }
    const auto slice=submit_uniform(b,result.bytes,read);
    if(!slice) return {};
    result.dispatch=dispatch;result.slice=*slice;result.descriptor_set=b.descriptor_set;
    result.binding_generation=b.binding_generation;result.descriptor_generation=b.descriptor_generation;
    result.map_generation=m_memories.at(slice->allocation).map_generation;result.groups=groups;
    return result;
}

std::optional<PrivateCameraResources::HbaoUniform> PrivateCameraResources::hbao_uniform_for_dispatch(
    VkCommandBuffer cb,std::array<uint32_t,3> groups,HostReader read) const try {
    const auto guard=lock();
    constexpr auto point=VK_PIPELINE_BIND_POINT_COMPUTE;
    const auto dispatch=command_point(cb,point);
    const auto* pipeline=bound_pipeline(cb,point);
    if(!dispatch || !pipeline || !pipeline->occlusion_preparation) return {};
    const auto& c=m_commands.at(cb);
    if(c.inside_render_pass || c.conditional_scope_seen || c.level!=VK_COMMAND_BUFFER_LEVEL_PRIMARY) return {};
    const auto buffers=shader_buffer_accesses(cb,point);
    const auto images=shader_image_accesses(cb,point);
    if(!buffers || buffers->size()!=1 || !images) return {};
    return hbao_uniform(*dispatch,buffers->front(),*images,groups,read);
} catch(...) {return {};}

std::optional<R::ClusterReplacement> PrivateCameraResources::cluster_for_dispatch(VkCommandBuffer cb,
    std::array<uint32_t,3> groups,const PrivateCameraImageLineage::Camera& camera,HostReader read) const try {
    constexpr auto point=VK_PIPELINE_BIND_POINT_COMPUTE;
    const auto guard=lock();
    const auto* p=bound_pipeline(cb,point);
    if(!p || !p->reflection_cluster_pass || p->reflection_cluster_pass>6) return {};
    const auto pass=p->reflection_cluster_pass;
    if(groups!=std::array{pass>=4 ? 270u : 1080u,1u,1u}) return {};
    const auto& c=m_commands.at(cb);
    if(!camera.transaction || camera.eye>1 || !c.replay_primary ||
        c.flags!=VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT || c.inside_render_pass ||
        c.conditional_scope_seen || c.level!=VK_COMMAND_BUFFER_LEVEL_PRIMARY) return {};
    // Do not start halfway through a cluster build, or on the same shader
    // used incidentally in another primary. Submit-time proof checks ranges.
    constexpr std::array<uint8_t,8> programs{7,4,5,6,7,1,2,3};
    const auto& rec=c.camera_recording;
    const size_t n=rec.calls.size();
    if(n>=programs.size() || pass!=programs[n] || rec.barriers.size()!=n || !rec.executions.empty() ||
        !rec.transfers.empty() || !rec.render_passes.empty() || !rec.buffer_writes.empty() || !rec.image_mutations.empty()) return {};
    for(size_t i=0;i<n;++i) {
        const auto& prev=rec.calls[i];const auto& b=rec.barriers[i];
        if(prev.reflection_cluster_pass!=programs[i] || prev.order>=b.order || (i && rec.barriers[i-1].order>=prev.order) ||
            !b.declarations_complete || b.inside_render_pass || b.source_stages!=VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT ||
            b.destination_stages!=VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT || b.flags || b.buffers.empty() ||
            !b.images.empty() || !b.memory.empty() || !b.private_buffers.empty() ||
            (programs[i]!=7 && (!prev.cluster_replacement || prev.cluster_replacement->camera!=camera))) return {};
    }
    const auto bound=bound_set(cb,point,0);
    const auto buffers=shader_buffer_accesses(cb,point);
    const auto images=shader_image_accesses(cb,point);
    if(!bound || !buffers || buffers->empty() || !images || !images->empty()) return {};
    ClusterReplacement w{};
    w.point=bound->command;w.original=bound->set;w.layout=bound->layout;w.generation=bound->generation;
    w.bindings=bound->binding_generation;w.pass=pass;w.camera=camera;
    const bool probes=pass==2 || pass==5;
    if(probes) w.source.probes.resize(cluster_probe_bytes);
    unsigned mask{};
    for(const auto& b:*buffers) {
        if(b.descriptor_set!=w.original || b.descriptor_generation!=w.generation ||
            b.binding_generation!=w.bindings || b.set || b.element || b.update_after_bind ||
            b.stages!=VK_SHADER_STAGE_COMPUTE_BIT) return {};
        if(b.binding<52 || b.binding>(probes ? 54u : 53u)) continue;
        const unsigned bit=1u<<(b.binding-52u);
        if((mask&bit) || !b.read_only || !(b.usage&VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT)) return {};
        mask|=bit;
        if(b.binding==54) {
            if(!read_reflection_probe_bytes(slice_of(b),w.source.probes,read)) return {};
        } else if(!submit_uniform(b,b.binding==52 ? w.source.fill : w.source.grid,read)) return {};
    }
    return mask==(probes ? 7u : 3u) ? std::optional(std::move(w)) : std::nullopt;
} catch(...) {return {};}

std::optional<PrivateCameraResources::Submission::Mip0Footprint> PrivateCameraResources::mip0_footprint(
    const RecordedCameraCommand& call,HostReader read) const {
    namespace F=PrivateOcclusionFootprint;
    if(!read || (call.motion_program!=QuanticMotionShader::AoReduceFragment &&
        call.motion_program!=QuanticMotionShader::SsrDepthFragment) || !call.ao_mip0_vertices ||
        !call.display_raster || !display_vertices_current(*call.ao_mip0_vertices) || !call.render_scope ||
        !PrivateDepthFootprint::triangle(call.ao_mip0_vertices->bytes) || call.display_raster->viewport.height<=0 ||
        !call.buffer_bindings_complete || call.buffers.size()!=2 || !call.images || call.images->size()!=1 ||
        !call.redirections.empty() || call.render_scope->attachments.size()!=2) return {};
    const auto& input=call.images->front();
    const auto& e=input.image.extent;
    if(input.set || input.binding || input.element || !input.read_only || input.update_after_bind ||
        input.stages!=VK_SHADER_STAGE_FRAGMENT_BIT || e.depth!=1 || (e.width&1u) || (e.height&1u) ||
        !call.display_raster->covers_extent({e.width/2,e.height/2,1})) return {};
    const auto get=[&](uint32_t binding,VkShaderStageFlags stage,std::span<std::byte> data) -> std::optional<BufferSlice> {
        const auto it=std::find_if(call.buffers.begin(),call.buffers.end(),[&](const auto& b) {
            return b.binding==binding && b.stages==stage && b.descriptor_set==input.descriptor_set &&
                b.binding_generation==input.binding_generation && b.descriptor_generation==input.descriptor_generation &&
                b.allocation!=input.image.allocation &&
                std::none_of(call.render_scope->attachments.begin(),call.render_scope->attachments.end(),
                    [&](const auto& a) {return b.allocation==a.image.allocation;});
        });
        return it==call.buffers.end() ? std::nullopt : submit_uniform(*it,data,read);
    };
    std::array<std::byte,F::mip0_vs_bytes> vs;
    std::array<std::byte,F::mip0_ps_bytes> ps;
    const auto filter=get(52,VK_SHADER_STAGE_VERTEX_BIT,vs);
    if(!filter || !F::quarter_texels(vs,e.width,e.height)) return {};
    const auto depth=get(53,VK_SHADER_STAGE_FRAGMENT_BIT,ps);
    if(!depth) return {};
    const auto projection=F::depth_projection(ps);
    if(!projection.valid()) return {};
    float far_plane{};
    std::memcpy(&far_plane,ps.data()+16,sizeof(far_plane));
    return Submission::Mip0Footprint{*filter,*depth,projection,{e.width,e.height},far_plane};
}

bool PrivateCameraResources::read_generated_bytes(const BufferSlice& s,std::span<std::byte> bytes,HostReader read,
    Submission::MatrixInputMiss* miss,bool stock_indices) const {
    const auto fail=[&](const char* cause){if(miss) miss->cause=cause;return false;};
    if(miss) {miss->binding=s;miss->read_bytes=bytes.size();}
    if(!read || bytes.empty() || bytes.size()>(stock_indices ? kStockIndexBytes : 16384) || bytes.size()>s.size ||
        buffer_slice(s.buffer,s.offset,s.size)!=std::optional(s)) return fail("stale-binding-or-size");
    const auto it=m_memories.find(s.allocation);
    if(it==m_memories.end()) return fail("allocation-untracked");
    const auto& m=it->second;
    if(miss) {miss->mapped_offset=m.map_offset;miss->mapped_bytes=m.map_size;}
    constexpr auto required=VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    if(!m.valid || m.generation!=s.allocation_generation) return fail("stale-allocation");
    if((m.properties&required)!=required) return fail("not-host-coherent");
    if(m.may_write(s.memory_offset,bytes.size())) {
        if(miss) {
            miss->hazard="unbounded";
            if(const auto* w=m.overlapping_write(s.memory_offset,bytes.size(),&miss->writer_generation)) {
                miss->hazard="buffer";
                miss->conflict_begin=w->begin;miss->conflict_end=w->end;
            } else for(const auto& [_,a]:m.image_aliases) {
                if(a.begin>=s.memory_offset+bytes.size() || a.end<=s.memory_offset) continue;
                miss->hazard="image-page";miss->writer_generation=a.generation;
                miss->conflict_begin=a.begin;miss->conflict_end=a.end;
                break;
            }
        }
        return fail("possible-gpu-write");
    }
    if(!m.pointer || !m.map_generation) return fail("unmapped");
    if(s.memory_offset<m.map_offset || !interval(m.map_size,s.memory_offset-m.map_offset,bytes.size()))
        return fail("outside-mapped-range");
    // Submit-time input, not a cached record-time read. The application must
    // obey Vulkan host/device synchronization for these native ranges.
    const auto at=m.pointer+(s.memory_offset-m.map_offset);
    for(size_t offset{};offset<bytes.size();) {
        const auto chunk=std::min(max_scene_color_constants,bytes.size()-offset);
        if(!read(at+offset,bytes.data()+offset,chunk)) return fail("host-read-failed");
        offset+=chunk;
    }
    return true;
}

PrivateCameraResources::ViewportComparison PrivateCameraResources::compare_viewport_bytes(const BufferSlice& s,
    std::span<const std::byte> expected,HostReader read) const {
    if(expected.empty() || expected.size()!=s.size || buffer_slice(s.buffer,s.offset,s.size)!=s)
        return ViewportComparison::Unreadable;
    const auto memory=m_memories.find(s.allocation);
    if(memory==m_memories.end() || memory->second.may_write(s.memory_offset,s.size))
        return ViewportComparison::Unreadable;
    std::array<std::byte,max_scene_color_constants> current;
    const auto& m=memory->second;
    if(!m.pointer && m_stock_read_device) {
        constexpr auto required=VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        if(!read || !m.valid || !m.map_generation || m_binary_sync_suspended ||
            m.generation!=s.allocation_generation || (m.properties&required)!=required ||
            (m.properties&VK_MEMORY_PROPERTY_PROTECTED_BIT) || !interval(m.size,s.memory_offset,s.size))
            return ViewportComparison::Unreadable;
        // Map only this published slice under the same external synchronization
        // as read_sealed_matrix_input. A later unrelated map is not a seal.
        void* pointer{};
        if(m_stock_read_map(m_stock_read_device,s.allocation,s.memory_offset,s.size,0,&pointer)!=VK_SUCCESS)
            return ViewportComparison::Unreadable;
        auto result=ViewportComparison::Match;
        const auto address=reinterpret_cast<uintptr_t>(pointer);
        for(size_t offset{};offset<expected.size();) {
            const auto count=std::min(current.size(),expected.size()-offset);
            if(!address || expected.size()>UINTPTR_MAX-address || !read(address+offset,current.data(),count)) {
                result=ViewportComparison::Unreadable;break;
            }
            if(std::memcmp(current.data(),expected.data()+offset,count)!=0) {
                result=ViewportComparison::Changed;break;
            }
            offset+=count;
        }
        m_stock_read_unmap(m_stock_read_device,s.allocation);
        return result;
    }
    for(size_t offset{};offset<expected.size();) {
        const auto count=std::min(current.size(),expected.size()-offset);
        const auto chunk=buffer_slice(s.buffer,s.offset+offset,count);
        if(!chunk || !read_generated_bytes(*chunk,std::span(current).first(count),read))
            return ViewportComparison::Unreadable;
        if(std::memcmp(current.data(),expected.data()+offset,count)!=0) return ViewportComparison::Changed;
        offset+=count;
    }
    return ViewportComparison::Match;
}

bool PrivateCameraResources::read_reflection_probe_bytes(const BufferSlice& source,std::span<std::byte> bytes,HostReader read) const {
    if((bytes.size()!=128*144 && bytes.size()!=128*272) || bytes.size()!=source.size ||
        buffer_slice(source.buffer,source.offset,source.size)!=source) return false;
    for(size_t offset{};offset<bytes.size();) {
        const auto count=std::min<size_t>(4096,bytes.size()-offset);
        const auto chunk=buffer_slice(source.buffer,source.offset+offset,count);
        if(!chunk || !read_generated_bytes(*chunk,bytes.subspan(offset,count),read)) return false;
        offset+=count;
    }
    return true;
}

std::optional<R::BufferSlice> PrivateCameraResources::generated_binding(const Call& call,uint32_t set,
    uint32_t binding,VkShaderStageFlags stage,VkBufferUsageFlags usage) const {
    const auto* b=access_at(call,set,binding);
    if(!b || !b->read_only || b->update_after_bind || !(b->stages&stage) || !(b->usage&usage) ||
        std::any_of(call.redirections.begin(),call.redirections.end(),[&](const auto& redirect) {
            return redirect.set==set && std::any_of(redirect.replacements.begin(),redirect.replacements.end(),
                [&](const auto& replacement){return replacement.binding==binding;});
        })) return {};
    const auto d=m_sets.find(b->descriptor_set);
    const auto s=slice_of(*b);
    if(d==m_sets.end() || !set_layout(d->second) || d->second.generation!=b->descriptor_generation ||
        d->second.binding_generation!=b->binding_generation || buffer_slice(s.buffer,s.offset,s.size)!=std::optional(s))
        return {};
    return s;
}

std::optional<R::ShaderBufferAccess> PrivateCameraResources::selected_position_slot(
    const Call::ZoneBinding& table,uint32_t slot,uint32_t index) const {
    const auto set=m_sets.find(table.set);
    if(index>=table.elements || set==m_sets.end() || set->second.binding_generation!=table.generation) return {};
    const auto* layout=set_layout(set->second);
    if(!layout || !layout->valid) return {};
    if(slot==34) {
        if(!(layout->position_mask&4u) || table.elements!=5000 || table.dynamic_offset ||
           stock_display_launch.load(std::memory_order_relaxed)!=StockDisplayLaunch::Geometry) return {};
    } else if(!layout->observes_position_slot(slot)) return {};
    const auto* element=set->second.elements.find({slot,index});
    if(!element || !element->initialized || element->type!=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER) return {};
    const auto buffer=m_buffers.find(element->buffer.buffer);
    if(buffer==m_buffers.end() || !(buffer->second.usage&VK_BUFFER_USAGE_STORAGE_BUFFER_BIT)) return {};
    const auto slice=buffer_slice(element->buffer.buffer,element->buffer.offset,element->buffer.range);
    if(!slice || slice->buffer_generation!=element->buffer_generation) return {};
    ShaderBufferAccess access{slice->buffer,slice->allocation,slice->buffer_generation,slice->allocation_generation,
        set->second.generation,slice->offset,slice->size,slice->memory_offset,1,slot,index,true};
    access.update_after_bind=true;access.stages=VK_SHADER_STAGE_VERTEX_BIT;
    access.descriptor_set=table.set;access.binding_generation=table.generation;access.usage=buffer->second.usage;
    access.concurrent_families=buffer->second.concurrent_families;
    access.concurrent_family_count=buffer->second.concurrent_family_count;
    return access;
}

std::optional<R::Submission::PositionReads> PrivateCameraResources::submitted_position_reads(const Call& call,
    HostReader read,std::optional<std::bitset<32>>& row_mask) const {
    if(!call.position_table || !call.potential_work || !call.access_reflected || call.buffer_bindings_complete ||
        call.packed_replay || !call.redirections.empty()) return {};
    row_mask=indexed_rows(call,read);
    if(!row_mask) return {};
    const auto constants=generated_binding(call,0,52,VK_SHADER_STAGE_VERTEX_BIT,VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
    if(!constants || constants->size!=32*48) return {};
    Submission::PositionReads result;
    const auto reader=call.geometry ? stock_reader(call.geometry->vs) : StockReader::Unknown;
    const bool cloth_history=call.direct_pass_matrix_reader && call.geometry &&
        cloth_previous(stock_cloth(call.geometry->vs));
    const bool velocity=stock_previous_position(reader) || cloth_history,bias=stock_depth_bias(reader);
    // B34 is in the same bound set and binding generation as B39. Its
    // element count is independent; never apply the position-table limit.
    const Call::ZoneBinding materials{call.position_table->set,call.position_table->generation,0,5000};
    result.reserve(row_mask->count()*(1+unsigned(bool(call.tangent_table))+unsigned(velocity)+unsigned(bias)));
    const auto take=[&](const Call::ZoneBinding& table,uint32_t slot,uint32_t member,size_t row) {
        const auto at=buffer_slice(constants->buffer,constants->offset+row*48+member,sizeof(uint32_t));
        uint32_t index{};
        if(!at || !read_generated_bytes(*at,std::as_writable_bytes(std::span(&index,1)),read)) return false;
        if(std::any_of(result.begin(),result.end(),[&](const auto& a){return a.binding==slot && a.element==index;})) return true;
        const auto access=selected_position_slot(table,slot,index);
        if(!access) return false;
        result.push_back(*access);return true;
    };
    // A subgroup broadcast can only select a row reached by a live invocation.
    // Certify the union; unknown indirect arguments never certify any slot.
    for(size_t row{};row<row_mask->size();++row) if(row_mask->test(row)) {
        if((bias && !take(materials,34,4,row)) ||
           !take(*call.position_table,39,20,row) || (velocity && !take(*call.position_table,39,24,row)) ||
           (call.tangent_table && !take(*call.tangent_table,40,28,row))) return {};
    }
    return result;
}

std::optional<R::Submission::DepthAlphaReads> PrivateCameraResources::submitted_depth_alpha(
    const Call& call,HostReader read,Submission::DepthAlphaMiss& miss) const {
    const auto fail=[&](const char* why)->std::optional<Submission::DepthAlphaReads> {miss.cause=why;return {};};
    if(!call.depth_alpha || !call.access_reflected || !call.attachment_writes_only ||
        !call.images || !call.images->empty() || call.packed_replay || !call.redirections.empty())
        return fail("alpha-draw-shape");
    const auto rows=indexed_rows(call,read);
    const auto constants=generated_binding(call,0,52,VK_SHADER_STAGE_FRAGMENT_BIT,VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
    if(!rows || !constants || constants->size!=32*48) return fail("alpha-draw-rows");
    const auto& [materials,textures,selector_contract]=*call.depth_alpha;
    if(!selector_contract) return fail("alpha-selector-contract");
    const auto set=m_sets.find(materials.set);
    if(set==m_sets.end() || set->second.binding_generation!=materials.generation ||
        materials.set!=textures.set || materials.generation!=textures.generation)
        return fail("alpha-set-generation");
    const auto* layout=set_layout(set->second);
    if(!layout || !layout->observes_position_geometry()) return fail("alpha-layout");

    Submission::DepthAlphaReads result;
    result.materials.reserve(rows->count());
    const auto fields=std::ranges::count_if(selector_contract.texture_offsets,[](uint8_t offset){return offset!=0;});
    result.textures.reserve(rows->count()*static_cast<size_t>(fields));
    std::array<uint32_t,32> material_slots{};
    size_t used_materials{};
    for(size_t row{};row<rows->size();++row) if(rows->test(row)) {
        miss.material=UINT32_MAX;miss.texture=UINT32_MAX;
        miss.word={};
        const auto selector=buffer_slice(constants->buffer,constants->offset+row*48+4,sizeof(uint32_t));
        if(!selector || !read_generated_bytes(*selector,std::as_writable_bytes(std::span(&miss.material,1)),read))
            return fail("alpha-material-selector");
        if(miss.material>=materials.elements) return fail("alpha-material-index");
        const auto end=material_slots.begin()+used_materials;
        if(std::find(material_slots.begin(),end,miss.material)!=end) continue;
        material_slots[used_materials++]=miss.material;
        const auto* material=set->second.elements.find({34,miss.material});
        if(!material || !material->initialized || material->type!=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER)
            return fail("alpha-material-descriptor");
        const auto b=m_buffers.find(material->buffer.buffer);
        const auto record=buffer_slice(material->buffer.buffer,material->buffer.offset,material->buffer.range);
        if(!record || record->size!=selector_contract.record_bytes || b==m_buffers.end() ||
            !(b->second.usage&VK_BUFFER_USAGE_STORAGE_BUFFER_BIT) ||
            record->buffer_generation!=material->buffer_generation) return fail("alpha-material-range");
        result.materials.push_back(*record);
        for(const auto offset:selector_contract.texture_offsets) if(offset) {
            if(offset%sizeof(uint32_t) || !interval(record->size,offset,sizeof(uint32_t)))
                return fail("alpha-texture-selector-range");
            const auto field=buffer_slice(record->buffer,record->offset+offset,sizeof(uint32_t));
            Submission::MatrixInputMiss detail{};
            if(!field) return fail("alpha-texture-selector-range");
            miss.word=*field;
            if(!read_generated_bytes(*field,std::as_writable_bytes(std::span(&miss.texture,1)),read,&detail)) {
                const auto why=std::string_view(detail.cause ? detail.cause : "alpha-texture-selector");
                MaterialUploadWord upload{};
                if((why!="unmapped" && why!="outside-mapped-range") ||
                    !read_material_word(*field,miss.texture,upload)) return fail(why.data());
                result.uploads.push_back(upload);
            }
            if(miss.texture>=textures.elements) return fail("alpha-texture-index");
            if(std::ranges::any_of(result.textures,[&](const auto& v){return v.element==miss.texture;})) continue;
            const auto* tex=set->second.elements.find({12,miss.texture});
            if(!tex || !tex->initialized || tex->type!=VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER ||
                !sampler_current(tex->image.sampler,tex->sampler_generation)) return fail("alpha-texture-descriptor");
            const auto* image=descriptor_image_slice(tex->image.imageView,tex->view_generation);
            if(!image || !(image->usage&VK_IMAGE_USAGE_SAMPLED_BIT) ||
                image->subresource.aspectMask!=VK_IMAGE_ASPECT_COLOR_BIT ||
                (tex->image.imageLayout!=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL &&
                    tex->image.imageLayout!=VK_IMAGE_LAYOUT_GENERAL)) return fail("alpha-texture-image");
            result.textures.push_back({*image,tex->image.imageLayout,set->second.generation,1,12,miss.texture,
                true,true,VK_SHADER_STAGE_FRAGMENT_BIT,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,materials.set,
                materials.generation,tex->image.sampler,tex->sampler_generation});
        }
    }
    return result;
}

std::optional<std::vector<uint32_t>> PrivateCameraResources::generated_selectors(const Call& call,
    std::array<uint32_t,3> groups,VkDeviceSize viewport_bytes,VkDeviceSize output_bytes,HostReader read,
    const char** rejection,std::optional<Submission::MatrixInputMiss>* input_miss,bool stock) const {
    const auto fail=[&](const char* why)->std::optional<std::vector<uint32_t>> {if(rejection) *rejection=why;return {};};
    if(!groups[0] || groups[1]!=1 || groups[2]!=1 || !viewport_bytes || viewport_bytes%400) return fail("dispatch-shape");
    constexpr auto stage=VK_SHADER_STAGE_COMPUTE_BIT;
    constexpr auto storage=VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    const auto count=generated_binding(call,0,52,stage,VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
    const auto selectors=generated_binding(call,0,25,stage,storage);
    const auto objects=generated_binding(call,0,24,stage,storage);
    const auto models=generated_binding(call,0,26,stage,storage);
    const auto previous=generated_binding(call,0,27,stage,storage);
    if(!count || count->size!=4) return fail("count-binding");
    if(!selectors || !objects || !models || !previous || models->size%64 || previous->size%64)
        return fail("selector-object-model-bindings");
    const bool original=stock && call.original_matrix_writer;
    const auto read_input=[&](uint32_t slot,const BufferSlice& slice,std::span<std::byte> dest) {
        const bool indices=original && (slot==24 || slot==25);
        if(indices && read_sealed_matrix_input(slice,dest,read)) return true;
        if(!input_miss) return read_generated_bytes(slice,dest,read,nullptr,indices);
        Submission::MatrixInputMiss detail;detail.slot=slot;
        if(read_generated_bytes(slice,dest,read,&detail,indices)) return true;
        *input_miss=detail;return false;
    };
    uint32_t lanes{};
    if(!read_input(52,*count,std::as_writable_bytes(std::span(&lanes,1)))) return fail("count-upload");
    const auto bad_count=[&](const char* cause,VkDeviceSize limit) {
        if(input_miss) {
            auto& m=input_miss->emplace();
            m.slot=52;m.binding=*count;m.read_bytes=sizeof(lanes);
            m.cause=cause;m.value=lanes;m.limit=limit;
        }
        return fail("count-range");
    };
    const auto budget=original ? kStockMatrixLanes : 4096u;
    if(!lanes) return bad_count("empty-count",1);
    if(lanes>budget) return bad_count("lane-budget",budget);
    if(lanes>output_bytes/256) return bad_count("output-B44",output_bytes/256);
    if(lanes>uint64_t(groups[0])*64) return bad_count("dispatch-X",uint64_t(groups[0])*64);
    if(lanes>selectors->size/4) return bad_count("selector-B25",selectors->size/4);
    if(lanes>objects->size/4) return bad_count("object-B24",objects->size/4);
    std::vector<uint32_t> result(lanes);
    std::vector<uint32_t> indices(lanes);
    if(!read_input(25,*selectors,std::as_writable_bytes(std::span(result)))) return fail("selector-upload");
    if(!read_input(24,*objects,std::as_writable_bytes(std::span(indices)))) return fail("object-upload");
    const auto model_count=std::min(models->size,previous->size)/64;
    // The pinned original compute shader reads B24[i] and B25[i] and
    // writes only B44[i]. Never certify an invalid lane, even if robust
    // access supplies zeros. Without robustness an out-of-descriptor
    // access invalidates the entire dispatch, not just the affected draw.
    if(stock && m_stock_sample_filter && !m_viewport_trace && call.original_matrix_writer) {
        const auto viewport=generated_binding(call,0,28,stage,storage);
        if(!viewport || viewport->size<viewport_bytes) return fail("viewport-binding-range");
        bool any=false,unsafe=false;
        for(size_t i=0;i<result.size();++i) {
            if(result[i]<viewport_bytes/400 && indices[i]<model_count) {any=true;continue;}
            if(!m_stock_robust_buffers && (result[i]>=viewport->size/400 || indices[i]>=model_count)) {
                unsafe=true;break;
            }
        }
        if(any && !unsafe) {
            for(size_t i=0;i<result.size();++i)
                if(result[i]>=viewport_bytes/400 || indices[i]>=model_count) result[i]=UINT32_MAX;
            return result;
        }
    }
    const auto valid_indices=[&](uint32_t slot,const BufferSlice& binding,const auto& values,VkDeviceSize limit) {
        const auto bad=std::ranges::find_if(values,[limit](uint32_t i){return i>=limit;});
        if(bad==values.end()) return true;
        if(input_miss) {
            auto& detail=input_miss->emplace();
            detail.slot=slot;detail.binding=binding;detail.read_bytes=values.size()*sizeof(uint32_t);
            detail.lane=static_cast<uint32_t>(bad-values.begin());detail.value=*bad;detail.limit=limit;
            detail.cause=slot==25 ? "viewport-index" : "model-index";
        }
        return false;
    };
    if(!valid_indices(25,*selectors,result,viewport_bytes/400) ||
        !valid_indices(24,*objects,indices,model_count))
        return fail("selector-or-model-index");
    return result;
}

void PrivateCameraResources::watch_stock_matrix_inputs(const Call& call,HostReader read) {
    if(m_stock_read_device || !m_draw_journal || !call.original_matrix_writer || !call.potential_work || !call.dispatch ||
        !call.buffer_bindings_complete || !call.image_bindings_complete || !call.images || !call.images->empty() ||
        !call.redirections.empty() || call.generated_seed) return;
    constexpr auto stage=VK_SHADER_STAGE_COMPUTE_BIT;
    const auto count=generated_binding(call,0,52,stage,VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
    uint32_t lanes{};
    const VkDeviceSize bound=std::min<VkDeviceSize>(kStockMatrixLanes,VkDeviceSize((*call.dispatch)[0])*64);
    if(count && count->size==4) read_generated_bytes(*count,std::as_writable_bytes(std::span(&lanes,1)),read);
    const auto max_bytes=sizeof(uint32_t)*(lanes && lanes<=bound ? lanes : bound);
    if(!max_bytes) return;
    for(const uint32_t slot:{24u,25u}) {
        const auto b=generated_binding(call,0,slot,stage,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
        if(!b) continue;
        const auto mem=m_memories.find(b->allocation);
        constexpr auto coherent=VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        if(mem==m_memories.end() || (mem->second.properties&coherent)!=coherent || !mem->second.map_generation) continue;
        if(!m_stock_matrix_watches.contains(b->allocation) && m_stock_matrix_watches.size()>=24) continue;
        auto& watched=m_stock_matrix_watches[b->allocation];
        if(const auto existing=std::find_if(watched.begin(),watched.end(),[&](const auto& w){return w.binding==*b;});
            existing!=watched.end()) {
            if(existing->bytes.size()<std::min(b->size,max_bytes)) {
                existing->bytes.resize(size_t(std::min(b->size,max_bytes)));existing->map_epoch=0;
            }
            continue;
        }
        if(watched.size()>=16) watched.erase(watched.begin());
        watched.push_back({*b,std::vector<std::byte>(size_t(std::min(b->size,max_bytes)))});
    }
}

bool PrivateCameraResources::read_sealed_matrix_input(const BufferSlice& b,std::span<std::byte> dest,HostReader read) const {
    const auto mapped=m_memories.find(b.allocation);
    if(mapped==m_memories.end() || !mapped->second.valid || mapped->second.pointer || !mapped->second.map_generation ||
        buffer_slice(b.buffer,b.offset,b.size)!=b || mapped->second.may_write(b.memory_offset,dest.size())) return false;
    if(m_stock_read_device) {
        const auto& m=mapped->second;
        constexpr auto coherent=VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        // A different suballocation can be the last range Detroit mapped.
        // Validate our own exact map against the allocation, not that old map.
        if(!read || m_binary_sync_suspended || !dest.size() || dest.size()>kStockIndexBytes ||
            dest.size()>b.size || !interval(m.size,b.memory_offset,dest.size()) ||
            (m.properties&coherent)!=coherent || (m.properties&VK_MEMORY_PROPERTY_PROTECTED_BIT)) return false;
        // Read only the actual producer's coherent CPU input. The recorder
        // lock also serializes the game's Map/Unmap/Free on this device.
        void* pointer{};
        if(m_stock_read_map(m_stock_read_device,b.allocation,b.memory_offset,dest.size(),0,&pointer)!=VK_SUCCESS) return false;
        bool copied=pointer!=nullptr;
        for(size_t at{};copied && at<dest.size();) {
            const auto count=std::min(max_scene_color_constants,dest.size()-at);
            copied=read(reinterpret_cast<uintptr_t>(pointer)+at,dest.data()+at,count);
            at+=count;
        }
        m_stock_read_unmap(m_stock_read_device,b.allocation);
        return copied;
    }
    const auto watch=m_stock_matrix_watches.find(b.allocation);
    if(watch==m_stock_matrix_watches.end()) return false;
    for(const auto& w:watch->second) if(w.binding==b && w.map_epoch==mapped->second.map_generation && dest.size()<=w.bytes.size()) {
        std::copy_n(w.bytes.begin(),dest.size(),dest.begin());return true;
    }
    return false;
}

std::optional<R::Submission::GeneratedWrite> PrivateCameraResources::generated_write(
    const Call& call,uint64_t visibility,HostReader read) const {
    if(!call.generated_seed || !visibility || !call.potential_work || !call.buffer_bindings_complete) return {};
    const auto& seed=*call.generated_seed;
    if(seed.program!=1) return {};
    const auto* vp=access_at(call,0,28);
    const auto* out=access_at(call,0,44);
    if(!vp || !out || vp->camera_role!=Role::ViewportInput || out->camera_role!=Role::GeneratedMatrices ||
        slice_of(*out)!=seed.source) return {};
    const auto view=replacement_at(call,*vp), dest=replacement_at(call,*out);
    const auto output=buffer_slice(seed.destination.buffer(),0,seed.source.size);
    if(!output || !view.binding || !dest.binding || view.transaction!=dest.transaction ||
        !dest.binding->shared.same_allocation(seed.destination)) return {};
    auto selectors=generated_selectors(call,seed.groups,vp->range,output->size,read);
    if(!selectors) return {};
    return Submission::GeneratedWrite{view.transaction,visibility,*output,view.binding->shared,std::move(*selectors)};
}

std::optional<R::Submission::GeneratedRead> PrivateCameraResources::generated_read(const Call& call,HostReader read,
    const PrivateCameraSharedBuffer* private_output,uint64_t transaction) const {
    if(!call.indexed || !call.potential_work || !call.buffer_bindings_complete) return {};
    constexpr auto stage=VK_SHADER_STAGE_VERTEX_BIT;
    const auto* matrices=access_at(call,1,24);
    if(!matrices || !matrices->read_only ||
        !(matrices->stages&stage) || matrices->camera_role!=Role::GeneratedMatrices) return {};
    VkBuffer output_buffer{};
    if(private_output) {
        if(!transaction || !*private_output || !call.redirections.empty() || private_output->size()!=matrices->range ||
            private_output->buffer()==matrices->buffer) return {};
        output_buffer=private_output->buffer();
    } else {
        const auto replacement=replacement_at(call,*matrices);
        if(!replacement.binding) return {};
        output_buffer=replacement.binding->buffer;transaction=replacement.transaction;
    }
    const auto output=buffer_slice(output_buffer,0,matrices->range);
    if(!output) return {};
    auto lanes=generated_lanes(call,*output,read);
    if(!lanes) return {};
    return Submission::GeneratedRead{transaction,*output,std::move(*lanes)};
}

std::optional<std::bitset<32>> PrivateCameraResources::indexed_rows(const Call& call,HostReader read) const {
    if(!call.indexed) return {};
    std::bitset<32> rows;
    const auto add=[&](uint32_t indices,uint32_t instances,uint32_t first,uint32_t draw) {
        if(!indices || !instances) return true;
        const auto row=uint64_t(first)+draw;
        if(row>=32 || instances>32-row) return false;
        for(uint64_t i=row;i<row+instances;++i) rows.set(i);
        return true;
    };
    if(const auto* direct=std::get_if<Call::IndexedArguments>(&*call.indexed)) {
        if(call.kind!=ShaderCommand::DrawIndexed || !add(direct->indices,direct->instances,direct->first_instance,0)) return {};
    } else {
        const auto& indirect=std::get<Call::IndexedIndirectSource>(*call.indexed);
        std::array<std::byte,4096> args;
        if(call.kind!=ShaderCommand::DrawIndexedIndirect || !indirect.count || indirect.count>32 ||
            indirect.arguments.size>args.size() ||
            !read_generated_bytes(indirect.arguments,std::span(args).first(size_t(indirect.arguments.size)),read)) return {};
        for(uint32_t i{};i<indirect.count;++i) {
            VkDrawIndexedIndirectCommand arg;
            const auto offset=VkDeviceSize(i)*indirect.stride;
            if(!interval(indirect.arguments.size,offset,sizeof(arg))) return {};
            std::memcpy(&arg,args.data()+offset,sizeof(arg));
            if(!add(arg.indexCount,arg.instanceCount,arg.firstInstance,i)) return {};
        }
    }
    return rows.any() ? std::optional(rows) : std::nullopt;
}

std::optional<std::vector<uint32_t>> PrivateCameraResources::generated_lanes(const Call& call,
    const BufferSlice& input,HostReader read,bool sparse,std::optional<std::bitset<32>> row_mask) const {
    const auto constants=generated_binding(call,0,52,VK_SHADER_STAGE_VERTEX_BIT,VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
    if(!constants || constants->size!=32*48 || !input.size || input.size%256) return {};
    if(!row_mask) row_mask=indexed_rows(call,read);
    if(!row_mask) return {};
    // A stock draw normally indexes only one row. Do not reread the full
    // write-combined table to identify the active 4-byte matrix lane.
    sparse=sparse && row_mask->count()<=8;
    std::array<std::byte,32*48> rows;
    if(!sparse && !read_generated_bytes(*constants,rows,read)) return {};
    std::vector<uint32_t> result;
    for(size_t i{};i<row_mask->size();++i) if(row_mask->test(i)) {
        uint32_t lane{};
        const size_t word=i*48+44;
        if(sparse) {
            const auto field=buffer_slice(constants->buffer,constants->offset+word,sizeof(lane));
            if(!field || !read_generated_bytes(*field,std::as_writable_bytes(std::span(&lane,1)),read)) return {};
        } else std::memcpy(&lane,rows.data()+word,sizeof(lane));
        if(lane>=input.size/256) return {};
        if(std::find(result.begin(),result.end(),lane)==result.end()) result.push_back(lane);
    }
    return result;
}

std::optional<R::BufferSlice> PrivateCameraResources::original_matrix_binding(const ShaderBufferAccess& b,
    const Call::ZoneBinding* geometry_table) const {
    if(b.element || !b.binding_generation || b.camera_role!=Role::GeneratedMatrices) return {};
    const auto s=m_sets.find(b.descriptor_set);
    if(s==m_sets.end() || s->second.binding_generation!=b.binding_generation) return {};
    const auto* l=set_layout(s->second);
    if(!l) return {};
    if(!b.update_after_bind) {
        const auto slice=slice_of(b);
        if(s->second.generation!=b.descriptor_generation || !(b.usage&VK_BUFFER_USAGE_STORAGE_BUFFER_BIT) ||
            buffer_slice(b.buffer,b.offset,b.range)!=slice) return {};
        return slice;
    }
    // Vulkan consumes this single stock UAB element no earlier than submit.
    // Do not use its cached record-time buffer or accept a mutable writer.
    if(b.set!=1 || b.binding!=24 || !b.read_only) return {};
    if(!l->observes_position_geometry()) {
        // Only the private geometry replay can opt into a subset of the
        // layout. Require the very set/generation used to resolve B39. No
        // original draw or descriptor set is cloned with this evidence.
        if(!geometry_table || stock_display_launch.load(std::memory_order_relaxed)!=StockDisplayLaunch::Geometry ||
           geometry_table->set!=b.descriptor_set || geometry_table->generation!=b.binding_generation ||
           geometry_table->dynamic_offset || geometry_table->elements!=2000 || !l->observes_position_slot(39) ||
           l->flags!=VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT ||
           !(b.stages&VK_SHADER_STAGE_VERTEX_BIT)) return {};
        const auto f=l->binding_flags.find(24);
        if(f==l->binding_flags.end() || f->second!=VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT ||
           !std::ranges::any_of(l->bindings,[&](const auto& slot) {
               return slot.binding==24 && slot.descriptorCount==1 && slot.descriptorType==VK_DESCRIPTOR_TYPE_STORAGE_BUFFER &&
                   (slot.stageFlags&b.stages)==b.stages;
           })) return {};
    }
    const auto* slot=s->second.elements.find({24,0});
    if(!slot || !slot->initialized || slot->type!=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER) return {};
    const auto buffer=m_buffers.find(slot->buffer.buffer);
    if(buffer==m_buffers.end() || !(buffer->second.usage&VK_BUFFER_USAGE_STORAGE_BUFFER_BIT)) return {};
    const auto slice=buffer_slice(slot->buffer.buffer,slot->buffer.offset,slot->buffer.range);
    return slice && slice->buffer_generation==slot->buffer_generation ? slice : std::nullopt;
}

std::optional<R::Submission::OriginalViewport> PrivateCameraResources::original_viewport_at_submit(
    const BufferSlice& descriptor,HostReader read,BufferSlice& upload,const char** rejection,const Call& call,
    std::optional<Submission::ViewportSubmitMiss>* miss) const {
    const auto fail=[&](const char* why)->std::optional<Submission::OriginalViewport> {
        if(rejection) *rejection=why;
        return {};
    };
    // Descriptor capacity can exceed the initialized rows. Only the native
    // publication at this exact offset can prove which prefix the GPU may use.
    const auto snap=std::find_if(m_snapshots.rbegin(),m_snapshots.rend(),[&](const auto& s) {
        return s.memory==descriptor.allocation && s.allocation==descriptor.allocation_generation &&
            s.offset==descriptor.memory_offset;
    });
    if(snap==m_snapshots.rend() || !snap->native_viewport || !snap->contents) {
        if(miss) {
            auto& trace=miss->emplace();trace.descriptor=descriptor;
            if(snap!=m_snapshots.rend()) trace.occupant_contents=snap->contents;
            if(const auto mem=m_memories.find(descriptor.allocation);mem!=m_memories.end() &&
                mem->second.generation==descriptor.allocation_generation) {
                trace.mapped=mem->second.pointer!=0;trace.current_map_epoch=mem->second.map_generation;
                trace.may_have_gpu_writer=mem->second.may_write(descriptor.memory_offset,descriptor.size);
                trace.memory_properties=mem->second.properties;
            }
            // Unowned Map attempts are useful even when there has never been
            // a valid camera publication at the descriptor's address.
            const auto maps=m_native_map_history.size();
            for(size_t i{};i<maps && trace.map_count<trace.overlapping_native_maps.size();++i) {
                const auto& map=m_native_map_history[(m_native_map_cursor+maps-1-i)%maps];
                if(map.allocation!=descriptor.allocation || map.generation!=descriptor.allocation_generation ||
                    (map.begin<=descriptor.memory_offset ? descriptor.memory_offset-map.begin>=map.size :
                        map.begin-descriptor.memory_offset>=descriptor.size)) continue;
                trace.overlapping_native_maps[trace.map_count++]=map;
            }
            const auto other=std::find_if(m_snapshots.rbegin(),m_snapshots.rend(),[&](const auto& s){
                return s.native_viewport && s.contents && s.buffer==descriptor.buffer &&
                    s.buffer_generation==descriptor.buffer_generation && s.memory==descriptor.allocation &&
                    s.allocation==descriptor.allocation_generation && s.offset!=descriptor.memory_offset;
            });
            if(other!=m_snapshots.rend()) {
                trace.latest_other_slot=BufferSlice{other->buffer,other->memory,other->buffer_generation,
                    other->allocation,other->buffer_offset,other->bytes.size(),other->offset};
                trace.other_slot_contents=other->contents;trace.other_slot_producer=other->producer;
            }
            const auto record=std::find_if(call.cameras.begin(),call.cameras.end(),[&](const auto& v) {
                return v && v->source.native_viewport && v->contract.role==Role::ViewportInput &&
                    v->contract.set==0 && v->contract.binding==28 && v->pipeline==call.pipeline &&
                    v->pipeline_generation==call.pipeline_generation;
            });
            if(record!=call.cameras.end()) {
                const auto& source=(*record)->source;
                trace.recorded_contents=source.generation.contents;trace.recorded_producer=source.producer;
                trace.recorded_buffer=source.buffer;trace.recorded_offset=source.offset;trace.recorded_size=source.range;
            }
            const auto n=m_viewport_retirements.size();
            for(size_t i{};i<n;++i) {
                const auto& old=m_viewport_retirements[(m_viewport_retirement_cursor+n-1-i)%n];
                if(old.upload.allocation!=descriptor.allocation || old.upload.allocation_generation!=descriptor.allocation_generation ||
                    old.upload.buffer!=descriptor.buffer || old.upload.buffer_generation!=descriptor.buffer_generation ||
                    old.upload.memory_offset!=descriptor.memory_offset ||
                    (trace.recorded_contents && old.contents!=trace.recorded_contents)) continue;
                trace.retired=old;break;
            }
        }
        return fail("viewport-no-submit-publication");
    }
    if(snap->buffer!=descriptor.buffer || snap->buffer_generation!=descriptor.buffer_generation)
        return fail("viewport-upload-buffer-generation");
    const auto& native=*snap->native_viewport;
    if(!snap->contents || !snap->producer || !native.producer || !native.renderer || !native.owner ||
        native.owner->copy!=snap->producer || !native.owner->source ||
        !native.owner->command.matches(native.owner->source->backend,NativeCameraQueue::viewport_opcode))
        return fail("viewport-upload-owner");
    const auto& published=native.upload;
    const auto buffer=m_buffers.find(descriptor.buffer);
    if(buffer==m_buffers.end() || published.buffer_size!=buffer->second.size ||
        !published.owner || !published.storage || !published.resource ||
        published.written_size!=snap->bytes.size() ||
        !quantic_upload_matches_descriptor(published,reinterpret_cast<uintptr_t>(descriptor.buffer),
            descriptor.offset,0,descriptor.size) ||
        !quantic_viewport_upload_matches(native.owner->source->bytes,snap->bytes))
        return fail("viewport-upload-layout");
    const auto whole=buffer_slice(descriptor.buffer,descriptor.offset,published.written_size);
    if(!whole) return fail("viewport-upload-slice");
    const auto checked=snap->stock_first ? whole->viewport_pair(*snap->stock_first) : whole;
    if(!checked || (snap->stock_first && !m_stock_sample_filter)) return fail("viewport-applied-range");
    const auto memory=m_memories.find(whole->allocation);
    if(memory==m_memories.end()) return fail("viewport-upload-unreadable");
    const auto& m=memory->second;
    if(!m.pointer && !m_stock_read_device) {
        // The last observed real unmap closed the verified mapping. A later
        // map changes its epoch; overlapping writes retire the publication.
        if(!m.map_generation || snap->sealed_unmap!=m.map_generation || m.may_write(checked->memory_offset,checked->size))
            return fail("viewport-upload-unreadable");
    } else {
        const auto comparison=compare_viewport_bytes(*checked,
            std::span(snap->bytes).subspan(checked->offset-whole->offset,checked->size),read);
        if(comparison!=ViewportComparison::Match)
            return fail(comparison==ViewportComparison::Changed ? "viewport-upload-changed" : "viewport-upload-unreadable");
    }
    upload=*whole;
    return Submission::OriginalViewport{snap->native_viewport,snap->producer,snap->contents,snap->stock_first};
}

std::optional<R::Submission::OriginalMatrixWrite> PrivateCameraResources::original_matrix_write(const Call& call,
    HostReader read,const char** rejection,std::optional<Submission::ViewportSubmitMiss>* miss,
    std::optional<Submission::MatrixInputMiss>* input_miss) const {
    const auto fail=[&](const char* why)->std::optional<Submission::OriginalMatrixWrite> {
        if(rejection) *rejection=why;return {};
    };
    if(!call.original_matrix_writer || !call.dispatch || !call.potential_work || !call.buffer_bindings_complete ||
        !call.image_bindings_complete || !call.images || !call.images->empty() || !call.redirections.empty() ||
        call.generated_seed || call.inside_render_pass) return fail("incomplete-producer");
    const auto* output=access_at(call,0,44);
    const auto vp=generated_binding(call,0,28,VK_SHADER_STAGE_COMPUTE_BIT,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    if(!output || output->read_only || output->update_after_bind || output->stages!=VK_SHADER_STAGE_COMPUTE_BIT ||
        !vp || std::count_if(call.buffers.begin(),call.buffers.end(),[](const auto& b){return !b.read_only;})!=1)
        return fail("viewport-or-output-binding");
    const auto slice=original_matrix_binding(*output);
    if(!slice || slice->size%256 || std::any_of(call.buffers.begin(),call.buffers.end(),[&](const auto& b) {
        return b.read_only && b.allocation==slice->allocation &&
            (b.allocation_offset<=slice->memory_offset ? slice->memory_offset-b.allocation_offset<b.range :
                 b.allocation_offset-slice->memory_offset<slice->size);
    })) return fail("producer-alias-or-range");
    BufferSlice uploaded_viewport;
    auto camera=original_viewport_at_submit(*vp,read,uploaded_viewport,rejection,call,miss);
    if(!camera) return {};
    auto selectors=generated_selectors(call,*call.dispatch,uploaded_viewport.size,slice->size,read,rejection,input_miss,true);
    if(!selectors) return {};
    const auto indices=buffer_slice(access_at(call,0,24)->buffer,access_at(call,0,24)->offset,selectors->size()*sizeof(uint32_t));
    const auto rows=buffer_slice(access_at(call,0,25)->buffer,access_at(call,0,25)->offset,selectors->size()*sizeof(uint32_t));
    if(!indices || !rows) return fail("selector-slice");
    return Submission::OriginalMatrixWrite{*slice,std::move(*camera),std::move(*selectors),
        {uploaded_viewport,slice_of(*access_at(call,0,52)),*indices,*rows}};
}

std::optional<R::Submission::OriginalMatrixRead> PrivateCameraResources::original_matrix_read(const Call& call,
    HostReader read,std::optional<std::bitset<32>> rows_at_submit) const {
    if(!call.original_matrix_reader || !call.potential_work || !call.indexed || call.packed_replay ||
        !call.redirections.empty()) return {};
    const auto* matrices=access_at(call,1,24);
    if(!matrices || !matrices->read_only || matrices->stages!=VK_SHADER_STAGE_VERTEX_BIT) return {};
    const auto input=original_matrix_binding(*matrices);
    if(!input) return {};
    auto lanes=generated_lanes(call,*input,read,m_stock_sample_filter,rows_at_submit);
    if(!lanes) return {};
    const auto* indirect=std::get_if<Call::IndexedIndirectSource>(&*call.indexed);
    return Submission::OriginalMatrixRead{*input,std::move(*lanes),
        {slice_of(*access_at(call,0,52)),indirect ? indirect->arguments : BufferSlice{}}};
}

std::optional<uint64_t> PrivateCameraResources::stock_matrix_host_epoch(const BufferSlice& slice) const {
    const auto guard=lock();
    if(m_failed || m_binary_sync_suspended || buffer_slice(slice.buffer,slice.offset,slice.size)!=slice) return {};
    const auto memory=m_memories.find(slice.allocation);
    if(memory==m_memories.end() || memory->second.pointer ||
       !(memory->second.properties&VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) return {};
    const auto& m=memory->second;
    if((m.properties&VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) &&
        !(m.properties&VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) return {};
    // Host-visible does not mean mapped. Keep the stamp even across Unmap:
    // an observed Map between two submits must invalidate the old witness.
    return std::max(m.map_generation,m.image_binding_epoch);
}

VkDeviceSize PrivateCameraResources::stock_image_free_prefix(const BufferSlice& slice,StockImageConflict* conflict,
    std::span<uint32_t> selectors) const {
    const auto guard=lock();
    if(conflict) *conflict={};
    const auto reject=[&](const char* reason) {
        std::ranges::fill(selectors,UINT32_MAX);
        if(conflict) {
            conflict->reason=reason;
            conflict->allocation_generation=slice.allocation_generation;
            conflict->buffer_begin=slice.memory_offset;
            conflict->buffer_bytes=slice.size;
            conflict->granularity=m_buffer_image_granularity;
        }
        return VkDeviceSize{};
    };
    if(m_failed || m_binary_sync_suspended) return reject("inactive");
    if(buffer_slice(slice.buffer,slice.offset,slice.size)!=slice) return reject("stale-slice");
    const auto it=m_memories.find(slice.allocation);
    if(it==m_memories.end() || !interval(it->second.size,slice.memory_offset,slice.size)) return reject("range");
    if(it->second.unbounded_image_binding) return reject("unbounded-image");
    // A shared image page can clip the head, middle or tail of B44.
    // Mask every touched 256-byte record, including partial records.
    // Never compact the table: the vertex shader indexes the original lanes.
    auto prefix=slice.size;
    for(const auto& [h,a]:it->second.image_aliases) {
        if(a.begin>=slice.memory_offset+slice.size || slice.memory_offset>=a.end) continue;
        const auto start=a.begin>slice.memory_offset ? a.begin-slice.memory_offset : 0;
        const auto end=std::min(slice.size,a.end-slice.memory_offset);
        const auto first=start/256;
        const auto stop=std::min<VkDeviceSize>(selectors.size(),(end-1)/256+1);
        if(first<stop) std::fill(selectors.begin()+first,selectors.begin()+stop,UINT32_MAX);
        if(start>=prefix) continue;
        prefix=start;
        if(conflict) {
            conflict->reason="image-page";
            conflict->allocation_generation=slice.allocation_generation;
            conflict->buffer_begin=slice.memory_offset;
            conflict->buffer_bytes=slice.size;
            conflict->granularity=m_buffer_image_granularity;
            conflict->image_begin=a.begin;
            conflict->image_end=a.end;
            conflict->image_generation=a.generation;
            conflict->binding=a.binding;
            conflict->extent={};
            conflict->usage=0;
            if(const auto i=m_images.find(h);i!=m_images.end() && i->second.generation==a.generation) {
                conflict->extent=i->second.info.extent;
                conflict->usage=i->second.info.usage;
            }
        }
        if(!prefix && selectors.empty()) break;
    }
    return prefix;
}

std::optional<VkBufferMemoryBarrier> PrivateCameraResources::stock_matrix_barrier_probe(VkCommandBuffer cb) const {
    const auto guard=lock();
    const auto it=m_commands.find(cb);
    if(m_failed || it==m_commands.end()) return {};
    const auto& c=it->second;
    const auto& calls=c.camera_recording.calls;
    if(!c.recording || c.level!=VK_COMMAND_BUFFER_LEVEL_PRIMARY || c.inside_render_pass ||
        c.conditional_scope_seen || calls.empty()) return {};
    const auto& call=calls.back();
    if(call.order!=c.order || !call.original_matrix_writer || !call.dispatch || !call.potential_work ||
        !(*call.dispatch)[0] || (*call.dispatch)[1]!=1 || (*call.dispatch)[2]!=1 ||
        !call.buffer_bindings_complete || !call.image_bindings_complete || !call.images || !call.images->empty() ||
        !call.redirections.empty() || call.generated_seed || call.inside_render_pass) return {};
    const auto* output=access_at(call,0,44);
    if(!output || output->read_only || output->update_after_bind || output->stages!=VK_SHADER_STAGE_COMPUTE_BIT ||
        std::count_if(call.buffers.begin(),call.buffers.end(),[](const auto& b){return !b.read_only;})!=1) return {};
    const auto slice=original_matrix_binding(*output);
    if(!slice || !slice->size || slice->size%256) return {};
    return VkBufferMemoryBarrier{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,nullptr,
        VK_ACCESS_SHADER_WRITE_BIT,VK_ACCESS_SHADER_READ_BIT,VK_QUEUE_FAMILY_IGNORED,VK_QUEUE_FAMILY_IGNORED,
        slice->buffer,slice->offset,slice->size};
}

std::optional<VkBufferMemoryBarrier> PrivateCameraResources::stock_matrix_eye_barrier(VkCommandBuffer cb,
    const NativeCameraPreparations::Snapshot& preparation,const QuanticUploadSlice& upload,HostReader read) const {
    const auto guard=lock();
    if(!preparation || !preparation->state.early_culling_input ||
        !preparation->state.early_culling_input->stock_render_view || !read) return {};
    const auto barrier=stock_matrix_barrier_probe(cb);
    if(!barrier) return {};
    const auto& cmd=m_commands.at(cb);
    const auto pool=m_stock_sync_pools.find(cmd.pool);
    constexpr VkQueueFlags required=VK_QUEUE_GRAPHICS_BIT|VK_QUEUE_COMPUTE_BIT;
    if(pool==m_stock_sync_pools.end() || (pool->second&required)!=required) return {};
    const auto& call=cmd.camera_recording.calls.back();
    const auto binding=generated_binding(call,0,28,VK_SHADER_STAGE_COMPUTE_BIT,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    if(!binding) return {};
    BufferSlice uploaded;
    const auto source=original_viewport_at_submit(*binding,read,uploaded,nullptr,call,nullptr);
    if(!source || source->native->upload!=upload || !std::ranges::any_of(source->native->owner->source->members,
        [&](const auto& row) {return !row.auxiliary_camera && row.packet && row.packet->preparation==preparation &&
            (!source->stock_first || *source->stock_first==row.first);})) return {};
    return barrier;
}

std::optional<R::GeneratedDrawRead> PrivateCameraResources::pending_packed_generated_read(
    const PendingWorldSecondary& permit,size_t draw,uint64_t transaction,const PrivateCameraSharedBuffer& output,
    HostReader read) const try {
    const auto guard=lock();
    if(!read || draw>=permit.draws().size() || !pending_world_secondary_current(permit)) return {};
    return generated_read(permit.draws()[draw],read,&output,transaction);
} catch(...) {return {};}

std::optional<R::BufferSlice> PrivateCameraResources::zone_buffer(const Call::ZoneBinding& bound,
    uint32_t binding,uint32_t element,VkDeviceSize offset,VkDeviceSize bytes) const {
    if(element>=bound.elements) return {};
    const auto set=m_sets.find(bound.set);
    if(set==m_sets.end() || set->second.binding_generation!=bound.generation || !set_layout(set->second)) return {};
    const auto found=set->second.elements.find({binding,element});
    if(!found || !found->initialized) return {};
    const auto& d=*found;
    const bool uniform=binding==52;
    if(uniform ? (d.type!=VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER && d.type!=VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC)
        : (d.type!=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER || bound.dynamic_offset)) return {};
    const auto b=m_buffers.find(d.buffer.buffer);
    if(b==m_buffers.end() || b->second.generation!=d.buffer_generation ||
        !(b->second.usage&(uniform ? VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT : VK_BUFFER_USAGE_STORAGE_BUFFER_BIT)) ||
        d.buffer.offset>=b->second.size || bound.dynamic_offset>b->second.size-d.buffer.offset) return {};
    const auto base=d.buffer.offset+bound.dynamic_offset;
    const auto capacity=b->second.size-base;
    if(d.buffer.range==VK_WHOLE_SIZE && bound.dynamic_offset) return {};
    const auto range=d.buffer.range==VK_WHOLE_SIZE ? capacity : d.buffer.range;
    if(range>capacity || !interval(range,offset,bytes)) return {};
    return buffer_slice(d.buffer.buffer,base+offset,bytes);
}

void PrivateCameraResources::observe_zone_scopes(Submission& submission,HostReader read) const {
    namespace Z=PrivateSceneZoneRows;
    using S=Submission::ZoneStatus;
    using E=Submission::Execution::Kind;
    constexpr size_t max_scopes=32, max_draws=1024, max_rows=4096;
    size_t draws{}, reads{};
    const RenderPassScope* active{};
    Submission::ZoneScope candidate;
    const auto reject=[&](S status,uint64_t at) {
        if(candidate.rejected_execution) return;
        candidate.rejected_execution=at;candidate.status=status;
    };
    const auto finish=[&](uint64_t end) {
        candidate.end=end;
        if(!candidate.rejected_execution && candidate.rows) candidate.status=S::DrawInputsObserved;
        submission.zone_scopes.push_back(candidate);
        active=nullptr;
    };
    for(const auto& execution:submission.execution_order) {
        const auto& rec=*execution.recording;
        const auto ordinal=execution.ordinal;
        if(execution.kind==E::RenderPass) {
            const auto& b=rec.render_passes[execution.index];
            if(active) {
                if(b.kind!=RenderPassBoundary::Kind::End || b.before.get()!=active)
                    reject(S::IncompleteScope,ordinal);
                finish(ordinal);
            }
            if(b.kind!=RenderPassBoundary::Kind::Begin || !b.after) continue;
            const auto index=PrivateSceneZoneScope::attachment_index(*b.after,
                PrivateSceneZoneScope::walking_load_scope(*b.after));
            if(!index) continue;
            const auto a=std::find_if(b.after->attachments.begin(),b.after->attachments.end(),
                [&](const auto& attachment){return attachment.index==*index;});
            if(a==b.after->attachments.end() || a->layout!=VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL ||
                !PrivateSceneZoneScope::scene_zone_format(a->image) || a->color_slot>=32) continue;
            if(submission.zone_scopes.size()==max_scopes) {submission.zone_observations_truncated=true;break;}
            active=b.after.get();candidate={};
            candidate.begin=ordinal;
            candidate.color_slot=a->color_slot;
            candidate.image_generation=a->image.image_generation;
            candidate.framebuffer_generation=active->framebuffer_generation;
            const auto current=image_slice(a->image.view);
            const auto fb=m_framebuffers.find(active->framebuffer);
            const auto rp=m_render_passes.find(active->render_pass);
            if(!current || current->image_generation!=a->image.image_generation ||
                current->view_generation!=a->image.view_generation ||
                current->allocation_generation!=a->image.allocation_generation ||
                fb==m_framebuffers.end() || fb->second.generation!=candidate.framebuffer_generation ||
                rp==m_render_passes.end() || rp->second.generation!=active->render_pass_generation)
                reject(S::IncompleteScope,ordinal);
            continue;
        }
        if(!active || candidate.rejected_execution) continue;
        if(execution.kind==E::ImageMutation) {
            const auto& change=rec.image_mutations[execution.index];
            if(change.kind!=ImageMutation::Kind::Attachments ||
                !change.resources_complete || std::any_of(change.attachments.begin(),change.attachments.end(),[&](const auto& a) {
                    return (a.aspectMask&VK_IMAGE_ASPECT_COLOR_BIT) && a.colorAttachment==candidate.color_slot;
                })) reject(S::OtherWrite,ordinal);
            continue;
        }
        if(execution.kind==E::Transfer) {reject(S::OtherWrite,ordinal);continue;}
        if(execution.kind!=E::Shader) continue;
        const auto& call=rec.calls[execution.index];
        const auto scope=call.render_scope ? call.render_scope.get() : execution.inherited_scope.get();
        if(scope!=active) {reject(S::IncompleteScope,ordinal);continue;}
        if(!call.potential_work) continue;
        if(++draws>max_draws) {reject(S::Budget,ordinal);continue;}
        ++candidate.draws;
        if(!(call.scene_zone_writer_slots&(1u<<candidate.color_slot)) ||
            !call.redirections.empty() || call.temporal_redirection || call.hbao_replacement) {
            reject(S::UnknownWriter,ordinal);continue;
        }
        if(!call.indexed) {reject(S::UnprovenArguments,ordinal);continue;}
        uint32_t reachable{};
        if(const auto* direct=std::get_if<Call::IndexedArguments>(&*call.indexed)) {
            if(call.kind!=ShaderCommand::DrawIndexed ||
                !Z::add(reachable,direct->indices,direct->instances,direct->first_instance,0))
                reject(S::UnprovenArguments,ordinal);
        } else {
            const auto& src=std::get<Call::IndexedIndirectSource>(*call.indexed);
            std::array<std::byte,4096> args;
            if(call.kind!=ShaderCommand::DrawIndexedIndirect || !src.count || src.count>Z::count ||
                src.arguments.size>args.size() || (src.count>1 && src.stride<sizeof(VkDrawIndexedIndirectCommand)) ||
                !read_generated_bytes(src.arguments,std::span(args).first(size_t(src.arguments.size)),read))
                reject(S::UnprovenArguments,ordinal);
            else for(uint32_t i{};i<src.count;++i) {
                const auto offset=VkDeviceSize(i)*src.stride;
                VkDrawIndexedIndirectCommand arg{};
                if(!interval(src.arguments.size,offset,sizeof(arg))) {reject(S::UnprovenArguments,ordinal);break;}
                std::memcpy(&arg,args.data()+offset,sizeof(arg));
                if(!Z::add(reachable,arg.indexCount,arg.instanceCount,arg.firstInstance,i)) {
                    reject(S::UnprovenArguments,ordinal);break;
                }
            }
        }
        if(candidate.rejected_execution || !reachable) continue;
        const auto& [row_binding,object_binding]=call.zone_bindings;
        if(!row_binding) {reject(S::UnprovenRows,ordinal);continue;}
        if(!object_binding) {reject(S::UnprovenObjectDescriptor,ordinal);continue;}
        std::array<std::byte,Z::count*Z::row_bytes> data;
        const auto rows=zone_buffer(*row_binding,52,0,0,data.size());
        if(!rows || !read_generated_bytes(*rows,data,read)) {reject(S::UnprovenRows,ordinal);continue;}
        while(reachable) {
            if(++reads>max_rows) {reject(S::Budget,ordinal);break;}
            uint32_t element{}, id{};
            const auto row=std::countr_zero(reachable);
            reachable &= reachable-1;
            std::memcpy(&element,data.data()+row*Z::row_bytes,sizeof(element));
            const auto block=zone_buffer(*object_binding,33,element,0,call.scene_zone_object_bytes);
            const auto object=block && interval(block->size,Z::object_zone_offset,sizeof(id)) ?
                buffer_slice(block->buffer,block->offset+Z::object_zone_offset,sizeof(id)) : std::nullopt;
            const bool known=object && read_generated_bytes(*object,std::as_writable_bytes(std::span(&id,1)),read);
            if(!known || id>=Z::unknown) {
                candidate.rejected_element=element;
                candidate.rejected_zone=known ? id : 0;
                reject(!object ? S::UnprovenObjectDescriptor :
                    !known ? S::UnprovenObjectBytes : S::SentinelCollision,ordinal);
                break;
            }
            candidate.ids.set(id);
            ++candidate.rows;
        }
    }
    if(active) {reject(S::IncompleteScope,candidate.begin);finish(0);}
}

bool PrivateCameraResources::order_submission(Submission& submission, size_t& bytes,HostReader read_uniform,bool stock) const {
    flat_recorder::Scope timing(flat_recorder::Phase::SubmitOrder);
    using Execution=Submission::Execution;
    static_assert(kEvents<=UINT16_MAX);
    struct Event { uint64_t order;Execution::Kind kind;uint16_t index;bool secondary; };
    // Only one level of secondary execution is legal here. Keep its scratch
    // separate from the unfinished primary, and reuse it for sibling lists.
    std::array<std::vector<Event>,2> scratch;
    std::optional<std::map<const ImageAccessList*,std::optional<ShaderImageAccess>>> checked_samples;
    const bool narrow=m_stock_sample_filter && !m_viewport_trace;
    size_t noise_reads=64,stock_writers_left=8,stock_reads_left=narrow ? 32u : 128u;
    if(narrow && StockGeometryWindow::active()) stock_reads_left=256;
    const bool inspect_stock_lanes=stock && m_draw_journal && (!m_stock_sample_filter || m_viewport_trace ||
        std::ranges::any_of(m_snapshots,[](const auto& s){return s.native_viewport && s.contents;}));
    const auto visit=[&](auto&& self, uint32_t batch, VkCommandBuffer command,
        const std::shared_ptr<const CameraRecording>& recording,
        const std::shared_ptr<const RenderPassScope>& inherited,VkCommandBuffer primary,
        uint64_t primary_recording,uint64_t execute_event,uint32_t primary_index) -> bool {
        const bool secondary=execute_event!=0;
        if (!recording || !recording->generation || (secondary && !recording->executions.empty())) return false;
        for (const auto& call:recording->calls) {
            for (const auto& redirect:call.redirections) if (!redirect.updates.current()) return false;
            if (call.temporal_redirection) {
                const auto& temporal=*call.temporal_redirection;
                const bool reset=call.temporal_program==QuanticTemporalShader::CurrentOnlyReset;
                if (!temporal.descriptor.current() || !temporal.constants ||
                    temporal.full_reset_outputs!=reset || temporal.reset_pipeline.current()!=reset) return false;
                for (const auto& image:temporal.previous) if (bool(image)==reset) return false;
            }
        }
        const auto count=recording->calls.size()+recording->barriers.size()+recording->transfers.size()+
            recording->render_passes.size()+recording->executions.size()+recording->buffer_writes.size()+recording->image_mutations.size();
        if (count>kEvents) return false;
        // The immutable call list already is the execution order for
        // draw-only secondaries. Don't materialize and sort it again on
        // every submit. Dynamic bindings and the ordinal check stay live.
        const bool direct=narrow && count==recording->calls.size();
        std::array<Event,32> local;
        auto* events=local.data();
        if(!direct) {
            if(count>local.size()) {
                auto& overflow=scratch[secondary];
                if(overflow.size()<count) overflow.resize(count);
                events=overflow.data();
            }
            size_t next{};
            const auto add=[&](const auto& entries, Execution::Kind kind, bool child=false) {
                for(size_t i{};i<entries.size();++i) events[next++]={entries[i].order,kind,uint16_t(i),child};
            };
            add(recording->calls,Execution::Kind::Shader);add(recording->barriers,Execution::Kind::Barrier);
            add(recording->transfers,Execution::Kind::Transfer);add(recording->render_passes,Execution::Kind::RenderPass);
            add(recording->buffer_writes,Execution::Kind::BufferWrite);
            add(recording->image_mutations,Execution::Kind::ImageMutation);
            add(recording->executions,Execution::Kind::Shader,true);
            const auto prior=[](const auto& a,const auto& b){return a.order<b.order;};
            if(!std::is_sorted(events,events+count,prior)) std::sort(events,events+count,prior);
        }
        uint64_t previous{};
        for(size_t i{};i<count;++i) {
            const auto event=direct ? Event{recording->calls[i].order,Execution::Kind::Shader,uint16_t(i),false} : events[i];
            if (!event.order || event.order<=previous) return false;
            previous=event.order;
            if (event.secondary) {
                const auto& child=recording->executions[event.index];
                if (!child.inheritance_complete || !child.recording || child.recording->generation!=child.recording_generation ||
                    !self(self,batch,child.command,child.recording,child.inherited_scope,primary,primary_recording,child.order,primary_index))
                    return false;
            } else {
                if (submission.execution_order.size()>=kEvents || sizeof(Execution)>kBytes-bytes) return false;
                bytes+=sizeof(Execution);
                submission.execution_order.push_back({submission.execution_order.size()+1,batch,command,recording,
                    event.order,event.kind,event.index,inherited,primary,primary_recording,execute_event,primary_index,
                    event.kind==Execution::Kind::Shader && (recording->calls[event.index].packed_replay ||
                        draw_bindings_current(recording->calls[event.index]))});
                // Only the D32/S8 consumer can witness a stock matrix read.
                // Don't touch write-combined B52 rows for unrelated draws or
                // when there is no camera upload. All writes remain ordered.
                const bool stock_consumer=[&] {
                    if(!inspect_stock_lanes || !stock_reads_left || event.kind!=Execution::Kind::Shader) return false;
                    const auto& call=recording->calls[event.index];
                    const auto& scope=call.render_scope ? call.render_scope : inherited;
                    // Direct cloth needs its own B39 slot check. It never
                    // qualifies as a generated B24 matrix consumer.
                    const bool cloth=call.direct_pass_matrix_reader && call.geometry && call.indexed &&
                        stock_cloth(call.geometry->vs)!=ClothStream::None;
                    return (call.original_matrix_reader || cloth) && scope &&
                        std::any_of(scope->attachments.begin(),scope->attachments.end(),[](const auto& a) {
                            return a.roles==R::DepthStencil && a.image.format==VK_FORMAT_D32_SFLOAT_S8_UINT;
                        });
                }();
                // Decode the indirect arguments only once for this execution.
                // A secondary can execute again with different host data.
                std::optional<std::bitset<32>> position_rows;
                if(event.kind==Execution::Kind::Shader && !m_binary_sync_suspended && (!narrow || stock_consumer) &&
                    submission.submitted_position_reads.size()<1024) {
                    const auto& call=recording->calls[event.index];
                    if(call.position_table)
                        if(auto accesses=submitted_position_reads(call,read_uniform,position_rows)) {
                            const auto cost=sizeof(Submission::PositionReads)+8*sizeof(void*)+
                                accesses->capacity()*sizeof(ShaderBufferAccess);
                            if(cost<=kBytes-bytes) {
                                bytes+=cost;
                                submission.submitted_position_reads.emplace(submission.execution_order.back().ordinal,std::move(*accesses));
                            }
                        }
                }
                if(event.kind==Execution::Kind::Shader && !m_stock_sample_filter && !m_binary_sync_suspended &&
                    submission.submitted_depth_alpha.size()<1024) {
                    const auto& call=recording->calls[event.index];
                    const auto ordinal=submission.execution_order.back().ordinal;
                    if(call.depth_alpha && (!call.position_table || submission.submitted_position_reads.contains(ordinal))) {
                        Submission::DepthAlphaMiss miss{ordinal};
                        if(auto reads=submitted_depth_alpha(call,read_uniform,miss)) {
                            const auto cost=sizeof(Submission::DepthAlphaReads)+8*sizeof(void*)+
                                reads->textures.capacity()*sizeof(ShaderImageAccess)+reads->materials.capacity()*sizeof(BufferSlice)+
                                reads->uploads.capacity()*sizeof(MaterialUploadWord);
                            if(cost<=kBytes-bytes) {
                                bytes+=cost;
                                submission.submitted_depth_alpha.emplace(ordinal,std::move(*reads));
                            } else miss.cause="alpha-receipt-budget";
                        }
                        if(miss.cause && !submission.depth_alpha_miss) submission.depth_alpha_miss=miss;
                    }
                }
                if(event.kind==Execution::Kind::Shader && !secondary && !m_binary_sync_suspended &&
                    submission.submitted_skinning_stores.size()<1024) {
                    const auto& call=recording->calls[event.index];
                    constexpr auto cost=sizeof(std::array<BufferSlice,2>)+8*sizeof(void*);
                    if(call.skinning_writer && cost<=kBytes-bytes) {
                        if(const auto ranges=skinning_stores(call)) {
                            bytes+=cost;
                            submission.submitted_skinning_stores.emplace(submission.execution_order.back().ordinal,*ranges);
                        }
                    }
                }
                if(event.kind==Execution::Kind::Shader && recording->calls[event.index].packed_generated_read) {
                    const auto& call=recording->calls[event.index];
                    const auto& read=*call.packed_generated_read;
                    const auto* matrices=access_at(call,1,24);
                    const auto cost=sizeof(GeneratedDrawRead)+8*sizeof(void*)+read.lanes.size()*sizeof(uint32_t);
                    if(!secondary || !call.packed_replay || !read.transaction || !matrices || !matrices->read_only ||
                        matrices->camera_role!=Role::GeneratedMatrices || matrices->update_after_bind ||
                        slice_of(*matrices)!=read.output || read.lanes.empty() || read.lanes.size()>32 ||
                        submission.submitted_generated_reads.size()>=4096 || cost>kBytes-bytes) return false;
                    bytes+=cost;
                    submission.submitted_generated_reads.emplace(submission.execution_order.back().ordinal,read);
                }
                if(event.kind==Execution::Kind::Shader && read_uniform && !recording->calls[event.index].packed_replay) {
                    const auto& call=recording->calls[event.index];
                    const auto ordinal=submission.execution_order.back().ordinal;
                    constexpr auto write_cost=sizeof(Submission::GeneratedWrite)+8*sizeof(void*)+4096*sizeof(uint32_t);
                    constexpr auto read_cost=sizeof(Submission::GeneratedRead)+8*sizeof(void*)+32*sizeof(uint32_t);
                    if(call.generated_seed && submission.submitted_generated_writes.size()<8 && write_cost<=kBytes-bytes) {
                        // The exact immediately following buffer barrier was
                        // already revalidated by recording_current.
                        if(auto write=generated_write(call,ordinal+1,read_uniform)) {
                            bytes+=write_cost;submission.submitted_generated_writes.emplace(ordinal,std::move(*write));
                        }
                    }
                    if(!m_stock_sample_filter && call.indexed && submission.submitted_generated_reads.size()<4096 && read_cost<=kBytes-bytes) {
                        if(auto read=generated_read(call,read_uniform)) {
                            bytes+=read_cost;submission.submitted_generated_reads.emplace(ordinal,std::move(*read));
                        }
                    }
                    if(inspect_stock_lanes) {
                        constexpr auto stock_write_cost=sizeof(Submission::OriginalMatrixWrite)+8*sizeof(void*)+kStockIndexBytes;
                        constexpr auto stock_read_cost=sizeof(Submission::OriginalMatrixRead)+8*sizeof(void*)+32*sizeof(uint32_t);
                        if(!secondary && call.original_matrix_writer && stock_writers_left &&
                            stock_write_cost<=kBytes-bytes) {
                            --stock_writers_left;
                            const auto rejected=(m_viewport_trace || narrow) && !submission.original_matrix_rejection ?
                                &submission.original_matrix_rejection : nullptr;
                            if(auto write=original_matrix_write(call,read_uniform,rejected,
                                rejected && m_viewport_trace ? &submission.viewport_submit_miss : nullptr,
                                rejected ? &submission.matrix_input_miss : nullptr)) {
                                bytes+=stock_write_cost;submission.original_matrix_writes.emplace(ordinal,std::move(*write));
                            }
                            if(rejected && submission.viewport_submit_miss) submission.viewport_submit_miss->execution=ordinal;
                        }
                        if(stock_consumer && stock_read_cost<=kBytes-bytes &&
                            (call.buffer_bindings_complete || submission.submitted_position_reads.contains(ordinal))) {
                            --stock_reads_left;
                            if(auto read=original_matrix_read(call,read_uniform,position_rows)) {
                                bytes+=stock_read_cost;submission.original_matrix_reads.emplace(ordinal,std::move(*read));
                            }
                        }
                    }
                }
                if(event.kind==Execution::Kind::ImageMutation && !m_stock_sample_filter && !secondary &&
                    submission.submitted_ao_noise_uploads.size()<32 && sizeof(uint64_t)<=kBytes-bytes &&
                    ao_noise_upload(recording->image_mutations[event.index],read_uniform,noise_reads)) {
                    bytes+=sizeof(uint64_t);
                    submission.submitted_ao_noise_uploads.push_back(submission.execution_order.back().ordinal);
                }
                if(event.kind==Execution::Kind::Shader && !m_stock_sample_filter && !recording->calls[event.index].packed_replay &&
                    !m_binary_sync_suspended && !m_binary_semaphores.empty()) {
                    const auto& call=recording->calls[event.index];
                    if(!secondary && call.reflection_cluster_pass && call.buffer_bindings_complete &&
                        submission.submitted_reflection_clusters.size()<24) {
                        const auto* fill=access_at(call,0,52);
                        const auto* grid=access_at(call,0,53);
                        const auto* probe=access_at(call,0,54);
                        constexpr size_t probe_bytes=128*144;
                        const bool probes=call.reflection_cluster_pass==2 || call.reflection_cluster_pass==5;
                        const bool reset=call.reflection_cluster_pass==7;
                        const auto cost=sizeof(Submission::ReflectionClusterInputs)+8*sizeof(void*)+
                            (probes ? probe_bytes : 0);
                        if(((fill && grid) || (reset && call.buffers.size()==1)) && cost<=kBytes-bytes &&
                            std::all_of(call.buffers.begin(),call.buffers.end(),[&](const auto& b){
                                const auto s=m_sets.find(b.descriptor_set);
                                return !b.update_after_bind && b.stages==VK_SHADER_STAGE_COMPUTE_BIT &&
                                    b.binding_generation && b.descriptor_generation && s!=m_sets.end() &&
                                    s->second.binding_generation==b.binding_generation && s->second.generation==b.descriptor_generation &&
                                    buffer_slice(b.buffer,b.offset,b.range)==slice_of(b);
                            })) {
                            Submission::ReflectionClusterInputs snapshot{};
                            if(probes) snapshot.probes.resize(probe_bytes);
                            if((reset || (submit_uniform(*fill,snapshot.fill,read_uniform) && submit_uniform(*grid,snapshot.grid,read_uniform))) &&
                                (snapshot.probes.empty() || (probe && probe->read_only &&
                                    (probe->usage&VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT) &&
                                    read_reflection_probe_bytes(slice_of(*probe),snapshot.probes,read_uniform)))) {
                                if(const auto& w=call.cluster_replacement) {
                                    // Recheck the source at submit; late CPU writes invalidate the clone.
                                    if(w->source!=static_cast<const PrivateClusterInputs&>(snapshot) ||
                                        !w->descriptor.current()) continue;
                                    const auto f=w->uploads[0].uploaded_bytes(), g=w->uploads[1].uploaded_bytes();
                                    const auto p=w->uploads[2].uploaded_bytes();
                                    if(f.size()!=snapshot.fill.size() || g.size()!=snapshot.grid.size() ||
                                        p.size()!=snapshot.probes.size()) continue;
                                    std::ranges::copy(f,snapshot.fill.begin());
                                    std::ranges::copy(g,snapshot.grid.begin());
                                    std::ranges::copy(p,snapshot.probes.begin());
                                    snapshot.applied=w->camera;
                                }
                                bytes+=cost;
                                submission.submitted_reflection_clusters.emplace(submission.execution_order.back().ordinal,std::move(snapshot));
                            }
                        }
                    }
                    constexpr auto uniform_cost=sizeof(Submission::DownsampleUniform)+8*sizeof(void*);
                    auto& uniforms=call.occlusion_downsample ? submission.submitted_downsample_uniforms :
                        submission.submitted_ao_tail_uniforms;
                    if(!secondary && uniforms.size()<64 && uniform_cost<=kBytes-bytes) {
                        if(auto uniform=occlusion_uniform(call,read_uniform)) {
                            bytes+=uniform_cost;
                            uniforms.emplace(submission.execution_order.back().ordinal,*uniform);
                        }
                    }
                    constexpr auto hbao_cost=sizeof(HbaoUniform)+8*sizeof(void*);
                    if(!secondary && call.occlusion_preparation && call.kind==ShaderCommand::Dispatch &&
                        call.potential_work && call.access_reflected && call.buffer_bindings_complete &&
                        call.image_bindings_complete && !call.inside_render_pass && call.redirections.empty() &&
                        call.dispatch && call.images && call.buffers.size()==1 &&
                        submission.submitted_hbao_uniforms.size()<64 && hbao_cost<=kBytes-bytes) {
                        const CommandPoint point{command,recording->generation,call.order,call.pipeline,
                            call.pipeline_generation,VK_PIPELINE_BIND_POINT_COMPUTE};
                        if(auto uniform=hbao_uniform(point,call.buffers.front(),*call.images,*call.dispatch,read_uniform)) {
                            bytes+=hbao_cost;
                            submission.submitted_hbao_uniforms.emplace(submission.execution_order.back().ordinal,*uniform);
                        }
                    }
                    constexpr auto footprint_cost=sizeof(Submission::Mip0Footprint)+8*sizeof(void*);
                    if(!secondary && submission.submitted_mip0_footprints.size()<64 && footprint_cost<=kBytes-bytes) {
                        if(const auto footprint=mip0_footprint(call,read_uniform)) {
                            bytes+=footprint_cost;
                            submission.submitted_mip0_footprints.emplace(submission.execution_order.back().ordinal,*footprint);
                        }
                    }
                    if(call.images && (!checked_samples || checked_samples->size()<4096) &&
                        call.kind!=ShaderCommand::Dispatch && call.kind!=ShaderCommand::DispatchIndirect) {
                        if(!checked_samples) checked_samples.emplace();
                        const auto [it,fresh]=checked_samples->try_emplace(call.images.get());
                        if(fresh) it->second=current_occlusion_sample(*call.images);
                        // The snapshot is evidence only. Drop just this
                        // optional path if its memory budget is exhausted.
                        constexpr auto cost=sizeof(ShaderImageAccess)+8*sizeof(void*);
                        if(it->second && submission.submitted_occlusion_samples.size()<4096 && cost<=kBytes-bytes) {
                            bytes+=cost;
                            submission.submitted_occlusion_samples.emplace(submission.execution_order.back().ordinal,*it->second);
                        }
                    }
                }
            }
        }
        return true;
    };
    if(narrow) {
        // Allocate once, including repeated executions of a secondary.
        // Never reserve from an unchecked or recursive command count.
        size_t total{};
        const auto charge=[&](const CameraRecording& r) {
            const auto size=r.calls.size()+r.barriers.size()+r.transfers.size()+r.render_passes.size()+
                r.buffer_writes.size()+r.image_mutations.size();
            if(size>kEvents-total) return false;
            total+=size;
            return true;
        };
        for(const auto& batch:submission.batches) for(const auto& cmd:batch.commands) {
            if(!cmd.recording || !charge(*cmd.recording) || cmd.recording->executions.size()>kEvents) return false;
            for(const auto& child:cmd.recording->executions)
                if(!child.recording || !charge(*child.recording)) return false;
        }
        if(total>(kBytes-bytes)/sizeof(Execution)) return false;
        submission.execution_order.reserve(total);
    }
    for (uint32_t batch{};batch<submission.batches.size();++batch) {
        const auto& commands=submission.batches[batch].commands;
        for(uint32_t slot{};slot<commands.size();++slot) {
            const auto& command=commands[slot];
            if (!visit(visit,batch,command.command,command.recording,{},command.command,command.recording->generation,0,slot))
                return false;
        }
    }
    return true;
}

std::shared_ptr<PrivateCameraResources::Submission> PrivateCameraResources::effective_submission(
    const Submission& original,uint32_t batch,uint32_t slot,SubmittedCommand replacement,HostReader read_uniform) const try {
    const auto guard=lock();
    if(!submission_pending(original) || batch>=original.batches.size() || slot>=original.batches[batch].commands.size() ||
        !replacement.command || !replacement.recording || !replacement.recording->generation) return {};
    auto out=std::make_shared<Submission>();
    out->sequence=original.sequence;out->queue=original.queue;out->family=original.family;out->fence=original.fence;
    out->acquisitions_complete=original.acquisitions_complete;out->acquisitions=original.acquisitions;
    out->batches=original.batches;
    for(size_t n{};n<out->batches.size();++n) {
        const auto& row=out->batches[n].commands;
        for(size_t i{};i<row.size();++i) {
            const auto& c=row[i];
            if(c.command==replacement.command || !c.recording) return {};
            if(n==batch && i==slot) continue;
            const auto live=m_commands.find(c.command);
            if(live==m_commands.end() || live->second.cached_recording!=c.recording ||
                !recording_current(live->second)) return {};
        }
    }
    size_t bytes=original.retained_recording_bytes;
    const auto charge=[&](size_t count,size_t size) {
        if(bytes>kBytes || count>(kBytes-bytes)/size) return false;
        bytes+=count*size;return true;
    };
    const auto visit=[&](auto&& self,const CameraRecording& c)->bool {
        if(!charge(1,sizeof(c)) || !charge(c.calls.size(),sizeof(RecordedCameraCommand)) ||
            !charge(c.barriers.size(),sizeof(BarrierCommand)) || !charge(c.render_passes.size(),sizeof(RenderPassBoundary)) ||
            !charge(c.image_mutations.size(),sizeof(ImageMutation)) || !charge(c.executions.size(),sizeof(SecondaryExecution))) return false;
        for(const auto& draw:c.calls) if(!draw.packed_replay || !draw.draw_bindings || !draw.images ||
            !charge(draw.buffers.size(),sizeof(ShaderBufferAccess)) || !charge(draw.images->size(),sizeof(ShaderImageAccess)) ||
            !charge(1,draw.draw_bindings->bytes())) return false;
        for(const auto& b:c.barriers) if(!charge(b.memory.size(),sizeof(VkMemoryBarrier)) ||
            !charge(b.buffers.size(),sizeof(BufferBarrier)) || !charge(b.images.size(),sizeof(ImageBarrier))) return false;
        for(const auto& pass:c.render_passes) if(!charge(pass.clear_values.size(),sizeof(VkClearValue))) return false;
        for(const auto& image:c.image_mutations) {
            if(image.event_dependency || image.kind==ImageMutation::Kind::EventSet || image.kind==ImageMutation::Kind::EventReset ||
                !charge(image.images.size(),sizeof(ImageSlice)) || !charge(image.ranges.size(),sizeof(VkImageSubresourceRange))) return false;
        }
        return std::all_of(c.executions.begin(),c.executions.end(),[&](const auto& child) {
            return child.recording && child.recording->executions.empty() && self(self,*child.recording);
        });
    };
    if(!visit(visit,*replacement.recording)) return {};
    out->batches[batch].commands[slot]=std::move(replacement);
    if(!order_submission(*out,bytes,read_uniform,false)) return {};
    out->retained_recording_bytes=bytes;
    out->recordings_current=true;
    return out;
} catch(...) {return {};}

void PrivateCameraResources::trace_write_submission(const Submission& s) {
    if(!m_viewport_trace || m_viewport_pending_writes.empty() || !s.recordings_current || s.result!=VK_SUCCESS) return;
    using K=Submission::Execution::Kind;
    for(const auto& x:s.execution_order) {
        if(!x.recording || (x.kind!=K::Shader && x.kind!=K::BufferWrite)) continue;
        const auto [first,last]=m_viewport_pending_writes.equal_range(x.recording->generation);
        for(auto it=first;it!=last;) {
            auto& e=m_viewport_writes[it->second].evidence;
            if(e.origin.command!=x.command) {++it;continue;}
            if(e.origin.event) {
                if(x.kind!=K::Shader || e.origin.event!=x.event) {++it;continue;}
            } else {
                if(x.kind!=K::BufferWrite || x.index>=x.recording->buffer_writes.size()) {++it;continue;}
                const auto& b=x.recording->buffer_writes[x.index].resource;
                if(!b || reinterpret_cast<uintptr_t>(b->buffer)!=e.writer || b->allocation!=e.allocation ||
                    b->allocation_generation!=e.generation || !e.write_bytes ||
                    (b->memory_offset<=e.write_begin ? e.write_begin-b->memory_offset>=b->size :
                     b->memory_offset-e.write_begin>=e.write_bytes)) {++it;continue;}
            }
            e.queue=s.queue;e.submit=s.sequence;e.execution=x.ordinal;
            it=m_viewport_pending_writes.erase(it);
        }
    }
}

void PrivateCameraResources::track_stock_display(const std::shared_ptr<Submission>& submit) {
    auto& display=m_draw_window.stock_display;
    if(!submit->queue || !submit->acquisitions_complete || submit->replacement || m_draw_window_failed ||
        !submit->recordings_current || submit->result!=VK_SUCCESS || m_binary_sync_suspended) {
        display.reset();
        return;
    }
    const bool graphics=submit->queue==m_stock_present_queue;
    if(graphics && !submit->acquisitions.empty() &&
        std::ranges::any_of(submit->batches,[](const auto& b){return !b.signals.empty();}) &&
        std::ranges::any_of(submit->execution_order,[](const auto& e){
            return e.kind==Submission::Execution::Kind::RenderPass;
        })) {
        // A later pass always displaces the candidate. Its actual STORE,
        // layout and exact semaphore are still checked at Present.
        display=submit;
        return;
    }
    if(!display) return;
    // Acquisitions are a snapshot of *all* outstanding tickets. Seeing
    // one on a later upload is not evidence the upload wrote that image.
    if(graphics && (submit->family!=display->family ||
        submit->acquisitions!=display->acquisitions)) {
        display.reset();
        return;
    }
    for(const auto& batch:submit->batches) {
        for(auto h:batch.waits) interrupt_stock_signal(h);
        for(auto h:batch.signals) interrupt_stock_signal(h);
        if(!display) return;
    }
    const auto unrelated=[&](VkImage image) {
        return image && std::ranges::none_of(display->acquisitions,[&](const auto& a){return a.image==image;});
    };
    const auto independent_barrier=[&](const BarrierCommand& b) {
        return b.declarations_complete && std::ranges::all_of(b.images,
            [&](const auto& i){return unrelated(i.declaration.image);});
    };
    const auto independent=[&](const Submission::Execution& e) {
        if(!e.recording || !e.event || e.inherited_scope || !e.command ||
            !e.recording->generation || e.batch>=submit->batches.size()) return false;
        const auto& r=*e.recording;
        using K=Submission::Execution::Kind;
        switch(e.kind) {
        case K::Shader: {
            // finish_draw_window also requires a non-storage WSI image.
            // Dispatch therefore cannot write it through a descriptor.
            if(e.index>=r.calls.size()) return false;
            const auto& c=r.calls[e.index];
            if(graphics && (!c.access_reflected || !c.image_bindings_complete || !c.images)) return false;
            return c.order==e.event && !c.render_scope &&
                (c.kind==ShaderCommand::Dispatch || c.kind==ShaderCommand::DispatchIndirect) &&
                (!c.images || std::ranges::all_of(*c.images,[&](const auto& i){
                    return (!graphics || !i.update_after_bind) && unrelated(i.image.image);
                }));
        }
        case K::Transfer:
            return e.index<r.transfers.size() && r.transfers[e.index].order==e.event &&
                unrelated(r.transfers[e.index].source) && unrelated(r.transfers[e.index].destination);
        case K::Barrier:
            return e.index<r.barriers.size() && r.barriers[e.index].order==e.event &&
                independent_barrier(r.barriers[e.index]);
        case K::ImageMutation: {
            if(e.index>=r.image_mutations.size()) return false;
            const auto& m=r.image_mutations[e.index];
            if(m.order!=e.event || m.render_scope || (graphics && !m.resources_complete)) return false;
            using M=ImageMutation::Kind;
            if(m.kind==M::EventSet || m.kind==M::EventReset) return true;
            if(m.kind==M::EventWait) return m.event_dependency && independent_barrier(*m.event_dependency);
            return (m.kind==M::BufferUpload || m.kind==M::ClearColor || m.kind==M::ClearDepthStencil) &&
                unrelated(m.destination);
        }
        case K::BufferWrite:
            return e.index<r.buffer_writes.size() && r.buffer_writes[e.index].order==e.event;
        default: return false;
        }
    };
    if(!std::ranges::all_of(submit->execution_order,independent)) display.reset();
}

void PrivateCameraResources::complete_submission(std::shared_ptr<Submission> submission, VkResult result) OBSERVE
    m_last_submission.reset();
    m_pending_submission.reset();
    if(m_draw_journal && m_draw_window_started &&
        (!submission || !submission->recordings_current || result!=VK_SUCCESS)) {
        note_draw_rejection(result!=VK_SUCCESS ? "queue-submit-result" : "incomplete-recording");
        m_draw_window_failed=true;
    }
    if (!submission || !submission->recordings_current || result != VK_SUCCESS)
        for (auto& [_, semaphore] : m_binary_semaphores) semaphore.signal.reset();
    if (!submission) return;
    submission->result = result;
    trace_write_submission(*submission);
    if (!submission->recordings_current || result != VK_SUCCESS) {
        submission->recordings_current = false;submission->execution_order.clear();submission->submitted_occlusion_samples.clear();
        submission->submitted_downsample_uniforms.clear();
        submission->submitted_ao_tail_uniforms.clear();submission->submitted_hbao_uniforms.clear();
        submission->submitted_reflection_clusters.clear();
        submission->submitted_ao_noise_uploads.clear();
        submission->submitted_mip0_footprints.clear();
        submission->submitted_generated_writes.clear();submission->submitted_generated_reads.clear();
        submission->original_matrix_writes.clear();submission->original_matrix_reads.clear();
        submission->submitted_skinning_stores.clear();
        submission->submitted_position_reads.clear();
        submission->submitted_depth_alpha.clear();
        submission->depth_alpha_miss.reset();
        submission->zone_scopes.clear();
    }
    std::erase_if(submission->submitted_position_reads,[&](const auto& item) {
        return submission->replacement || std::ranges::any_of(item.second,[&](const auto& slot) {
            const auto current=selected_position_slot({slot.descriptor_set,slot.binding_generation,0,
                slot.binding==34 ? 5000u : slot.binding==39 ? 2000u : 1500u},slot.binding,slot.element);
            return !current || current->descriptor_generation!=slot.descriptor_generation ||
                current->buffer!=slot.buffer || current->buffer_generation!=slot.buffer_generation ||
                current->allocation!=slot.allocation || current->allocation_generation!=slot.allocation_generation ||
                current->offset!=slot.offset || current->allocation_offset!=slot.allocation_offset || current->range!=slot.range;
        });
    });
    std::erase_if(submission->submitted_depth_alpha,[&](const auto& item) {
        const auto& reads=item.second;
        if(submission->replacement || reads.textures.empty() || !item.first || item.first>submission->execution_order.size())
            return true;
        const auto& e=submission->execution_order[item.first-1];
        if(!e.recording || e.kind!=Submission::Execution::Kind::Shader || e.index>=e.recording->calls.size() ||
            (e.recording->calls[e.index].position_table && !submission->submitted_position_reads.contains(item.first)))
            return true;
        const auto& first=reads.textures.front();
        const auto set=m_sets.find(first.descriptor_set);
        return set==m_sets.end() || set->second.generation!=first.descriptor_generation ||
            set->second.binding_generation!=first.binding_generation ||
            std::ranges::any_of(reads.materials,[&](const auto& s) {
                return buffer_slice(s.buffer,s.offset,s.size)!=std::optional(s);
            }) || std::ranges::any_of(reads.uploads,[&](const auto& upload) {
                const auto* current=current_material_word(upload.slice);
                return !current || current->pending_map || current->publication!=upload.publication;
            }) || std::ranges::any_of(reads.textures,[&](const auto& tex) {
                const auto* live=descriptor_image_slice(tex.image.view,tex.image.view_generation);
                return !live || live->image!=tex.image.image || live->image_generation!=tex.image.image_generation ||
                    live->allocation!=tex.image.allocation || live->allocation_generation!=tex.image.allocation_generation ||
                    !sampler_current(tex.sampler,tex.sampler_generation);
            });
    });
    if (submission->recordings_current && !m_binary_sync_suspended && !m_binary_semaphores.empty()) {
        submission->legacy_sync = true;
        size_t edges{};
        for (uint32_t index{}; index < submission->batches.size(); ++index) {
            auto& batch = submission->batches[index];
            const SubmitBatch::Position position{submission->queue, submission->sequence, submission->family, index};
            // Record the accepted signal instance, not merely the latest queue
            // or a reusable semaphore handle. A narrower wait consumes it too.
            for (size_t n{}; n < batch.waits.size(); ++n) {
                const auto h = batch.waits[n];
                const auto entry = m_binary_semaphores.find(h);
                if (entry == m_binary_semaphores.end() || !entry->second.signal) continue;
                if ((batch.wait_stages[n] & VK_PIPELINE_STAGE_ALL_COMMANDS_BIT) && edges++ < 256)
                    batch.binary_waits.push_back({h, entry->second.generation, *entry->second.signal, position});
                entry->second.signal.reset();
            }
            for (const auto h : batch.signals) {
                const auto entry = m_binary_semaphores.find(h);
                if (entry == m_binary_semaphores.end()) continue;
                if (entry->second.signal) m_binary_semaphores.erase(entry);
                else entry->second.signal = position;
            }
        }
        if (edges > 256) {
            submission->legacy_sync = false;
            for (auto& batch : submission->batches) batch.binary_waits.clear();
        }
    }
    if(m_draw_journal && m_draw_window_started) {
        auto& window=m_draw_window;
        if(!window.original_submits++) window.first_sequence=submission->sequence;
        if(!submission->sequence || submission->sequence<=window.last_sequence) {
            note_draw_rejection("journal-order");
            m_draw_window_failed=true;
        }
        window.last_sequence=submission->sequence;
        if(!m_draw_window_failed && submission->acquisitions_complete) {
            for(const auto& target:submission->acquisitions) {
                const auto end=window.acquisition_submits.begin()+window.acquisition_count;
                const auto entry=std::find_if(window.acquisition_submits.begin(),end,
                    [&](const auto& a) { return a.queue==submission->queue && a.target==target; });
                if(entry!=end) {
                    entry->sequence=submission->sequence;
                } else if(window.acquisition_count<window.acquisition_submits.size()) {
                    window.acquisition_submits[window.acquisition_count++]={submission->queue,target,submission->sequence};
                } else {
                    note_draw_rejection("journal-acquisition-limit");
                    m_draw_window_failed=true;
                    break;
                }
            }
        }
        for(const auto& e:submission->execution_order) {
            if(e.kind!=Submission::Execution::Kind::Shader || !e.recording || e.index>=e.recording->calls.size()) continue;
            const auto& draw=e.recording->calls[e.index];
            // Observation only. Sharing a present interval is not an image dependency.
            if(draw.kind==ShaderCommand::Dispatch && draw.potential_work && draw.dispatch && !submission->replacement) {
                window.stock_taa_native+=draw.temporal_program==QuanticTemporalShader::MonoTaa;
                window.stock_taa_current+=stock_current_taa(draw.temporal_program);
                window.stock_taa_depth+=draw.temporal_program==QuanticTemporalShader::StockTaaCurrentColorDepth;
                window.stock_taa_area+=draw.temporal_program==QuanticTemporalShader::StockTaaAreaColor;
                auto& t=window.taa;
                if(stock_current_taa(draw.temporal_program) ||
                   draw.temporal_program==QuanticTemporalShader::MonoTaa) {
                    t={};
                    t.queue=submission->queue;
                    t.submit=submission->sequence;
                    t.execution=e.ordinal;
                    t.groups_x=(*draw.dispatch)[0];t.groups_y=(*draw.dispatch)[1];
                    t.buffers=uint32_t(draw.buffers.size());
                    t.images=draw.images ? uint32_t(draw.images->size()) : 0;
                    t.rejection=draw.image_rejection.reason ? draw.image_rejection.reason : draw.buffer_rejection.reason;
                    t.missing=draw.image_rejection.reason ? draw.image_rejection.binding : draw.buffer_rejection.binding;
                    if(t.buffers==1) {
                        const auto& b=draw.buffers.front();
                        t.ubo=b.buffer_generation;t.offset=b.offset;t.descriptor=b.descriptor_generation;
                    }
                    if(draw.images) for(const auto& a:*draw.images) {
                        if(!a.set && !a.element && a.read_only && a.binding<8)
                            t.inputs[a.binding]=a.image.image_generation;
                        if(!a.set && !a.element && !a.read_only && a.binding>=16 && a.binding<20)
                            t.outputs[a.binding-16]=a.image.image_generation;
                        if(!a.set && !a.element && !a.read_only && a.binding==16) {
                            t.width=a.image.extent.width;t.height=a.image.extent.height;
                        }
                    }
                    if(const auto route=taa_layout::inspect<taa_layout::Observation>(draw,draw.temporal_program,&t)) {
                        const auto& b=route->constants;
                        t.layout=true;
                        t.descriptor=b.descriptor_generation;
                        t.ubo=b.buffer_generation;
                        t.offset=b.offset;
                        const auto set=m_sets.find(b.descriptor_set);
                        const auto buf=buffer_slice(b.buffer,b.offset,b.range);
                        t.fixed=set!=m_sets.end() && set->second.generation==b.descriptor_generation &&
                            set->second.binding_generation==b.binding_generation && buf &&
                            buf->buffer_generation==b.buffer_generation && buf->allocation_generation==b.allocation_generation;
                        for(const auto& a:*draw.images) {
                            const auto* live=descriptor_image_slice(a.image.view,a.image.view_generation);
                            t.fixed=t.fixed && live && live->image_generation==a.image.image_generation &&
                                live->allocation_generation==a.image.allocation_generation &&
                                (!a.read_only || sampler_current(a.sampler,a.sampler_generation));
                        }
                    }
                } else if((draw.stock_focus || draw.stock_bloom) && t.submit && t.queue==submission->queue) {
                    auto& input=draw.stock_focus ? t.focus_in : t.bloom_in;
                    auto& output=draw.stock_focus ? t.focus_out : t.bloom_out;
                    input=output=0;
                    if(draw.stock_focus) t.bloom_in=t.bloom_out=0;
                    t.grade=t.grade_in=t.grade_submit=0;t.direct_grade=false;
                    if(draw.image_bindings_complete && draw.images) for(const auto& a:*draw.images) {
                        if(a.set || a.element || a.update_after_bind) continue;
                        if(a.read_only && a.binding==(draw.stock_focus ? 2u : 0u)) input=a.image.image_generation;
                        if(!a.read_only && a.binding==16) output=a.image.image_generation;
                    }
                } else if(draw.stock_grade && t.submit && t.queue==submission->queue) {
                    t.grade_submit=submission->sequence;
                    t.grade=t.grade_in=0;t.direct_grade=false;
                    if(draw.image_bindings_complete && draw.images) for(const auto& a:*draw.images) {
                        if(a.set || a.element || a.update_after_bind) continue;
                        if(!a.read_only && a.binding==16) t.grade=a.image.image_generation;
                        if(a.read_only && !a.binding) t.grade_in=a.image.image_generation;
                        if(a.read_only && !a.binding && t.outputs[0] && a.image.image_generation==t.outputs[0]) t.direct_grade=true;
                    }
                }
            }
            if(draw.scene_zone_writer_slots || draw.scene_zone_reflection) {
                ++window.candidates;
                window.fixed_candidates+=e.draw_bindings_current;
            }
            if(!window.walking_draw && draw.walking_probe_draw) {
                const auto& scope=draw.render_scope ? draw.render_scope : e.inherited_scope;
                DrawSubmitWindow::WalkingDraw witness{submission->queue,e.command,submission->sequence,e.recording->generation,
                    e.ordinal,e.draw_bindings_current,bool(e.inherited_scope),scope ? scope->render_pass : VK_NULL_HANDLE};
                if(scope) for(const auto& a:scope->attachments) if(a.roles&DepthStencil) {
                    witness.depth_image=a.image.image;witness.depth_generation=a.image.image_generation;
                }
                window.walking_draw=witness;
            }
        }
    }
    if(m_retain_draw_submits && m_draw_window_started && !m_draw_window_failed) {
        constexpr size_t max_calls=64, max_bytes=64*1024*1024;
        auto charge=submission->retained_recording_bytes+sizeof(Submission)+
            submission->acquisitions.size()*sizeof(Submission::Acquisition)+
            submission->zone_scopes.size()*sizeof(Submission::ZoneScope);
        for(const auto& batch:submission->batches) charge+=sizeof(SubmitBatch)+
            batch.commands.size()*sizeof(SubmittedCommand)+(batch.waits.size()+batch.signals.size())*sizeof(VkSemaphore)+
            batch.wait_stages.size()*sizeof(VkPipelineStageFlags)+batch.binary_waits.size()*sizeof(SubmitBatch::BinaryWait);
        if(m_draw_window.calls.size()==max_calls || charge>max_bytes-m_draw_window_bytes) {
            note_draw_rejection(m_draw_window.calls.size()==max_calls ? "journal-call-limit" :
                "journal-byte-limit");
            m_draw_window_failed=true;
        } else try {
            m_draw_window.calls.push_back(submission);m_draw_window_bytes+=charge;
        } catch(...) {note_draw_rejection("journal-allocation");m_draw_window_failed=true;}
    }
    if(m_stock_present_queue && m_draw_window_started) track_stock_display(submission);
    m_last_submission = std::move(submission);
OBSERVED
PrivateCameraResources::DrawSubmitWindow PrivateCameraResources::finish_draw_window(
    VkQueue queue,const Submission::Acquisition* target) noexcept try {
    auto guard=lock();
    auto out=std::exchange(m_draw_window,{});
    {
        std::scoped_lock completed(m_completed_mutex);
        const auto counts=std::exchange(m_completed,{});
        out.ended+=counts.ended;
        out.indexed_draws+=counts.indexed;
        out.indexed_pipelines+=counts.indexed;
        out.indexed_camera_inputs+=counts.readers;
        out.packed_writer_draws+=counts.writers;
    }
    out.journal_enabled=m_draw_journal;out.retains_submits=m_retain_draw_submits;out.anchored=m_draw_window_started;
    out.observer_failed=m_failed;out.observer_failure=m_observer_failure;
    out.sync_suspended=m_binary_sync_suspended;out.sync_suspension=m_sync_suspension;
    out.descriptor_elements=m_element_count;out.descriptor_pages=m_descriptor_pages;out.descriptor_peak_pages=m_descriptor_peak_pages;
    out.descriptor_sparse_pages=m_descriptor_sparse_pages;out.descriptor_table_pages=m_descriptor_table_pages;
    out.live_buffers=m_buffers.size();out.peak_buffers=m_peak_buffers;
    if(!m_draw_journal) return out;
    const bool valid=queue && target && target->swapchain && target->generation && target->sequence && target->image;
    if(valid && !m_failed && !m_draw_window_failed && m_draw_window_started && !m_binary_sync_suspended) {
        const auto end=out.acquisition_submits.begin()+out.acquisition_count;
        const auto entry=std::find_if(out.acquisition_submits.begin(),end,
            [&](const auto& a) { return a.queue==queue && a.target==*target; });
        if(entry!=end) {out.complete=true;out.matching_submit=entry->sequence;}
    }
    if(out.stock_display) {
        const auto sc=valid ? m_swapchains.find(target->swapchain) : m_swapchains.end();
        constexpr auto allowed=VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT|
            VK_IMAGE_USAGE_TRANSFER_DST_BIT|VK_IMAGE_USAGE_SAMPLED_BIT;
        if(!out.complete || !m_last_submission || m_last_submission->sequence!=out.last_sequence ||
            out.stock_display->queue!=queue || out.stock_display->sequence>out.matching_submit ||
            out.stock_display->sequence>=out.last_sequence ||
            std::ranges::count(out.stock_display->acquisitions,*target)!=1 ||
            sc==m_swapchains.end() || !sc->second.valid || (sc->second.image_info.usage & ~allowed) ||
            target->index>=sc->second.images.size() || sc->second.images[target->index]!=target->image)
            out.stock_display.reset();
        else
            out.matching_submit=out.stock_display->sequence;
    }
    m_stock_present_queue=valid && m_stock_sample_filter && !m_retain_draw_submits ? queue : VK_NULL_HANDLE;
    m_draw_window_started=valid && !m_failed;m_draw_window_failed=false;m_draw_window_bytes=0;
    return out;
} catch(...) {return {};}
std::shared_ptr<const PrivateCameraResources::Submission> PrivateCameraResources::last_submission() const {
    std::scoped_lock guard(m_mutex); return m_failed ? nullptr : m_last_submission;
}

#undef OBSERVE
#undef OBSERVED
} // namespace detroitvr
