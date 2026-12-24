#include "PrivateCameraTemporalPass.hpp"
#include "QuanticTaaLayout.hpp"
#include "PrivateCameraReservedMembers.hpp"
#include "shaders/generated/PrivateTemporalResetSpirv.hpp"
#include "common/PrivateTemporalResetConstants.hpp"

#include <algorithm>
#include <cstring>

namespace detroitvr {
namespace {
using R=PrivateCameraResources;
using taa_layout::previous_bindings;
using taa_layout::storage_formats;
using taa_layout::sampled_formats;
bool matches(const PrivateCameraSharedImage& p,size_t channel,VkExtent3D size) {
    return p && p.view() && p.extent().width==size.width && p.extent().height==size.height &&
        p.storage_format()==storage_formats[channel] && p.sampled_format()==sampled_formats[channel];
}
VkBufferMemoryBarrier buffer_barrier(VkBuffer b,VkDeviceSize offset,VkDeviceSize size,VkAccessFlags from,VkAccessFlags to) {
    VkBufferMemoryBarrier out{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};out.buffer=b;out.offset=offset;out.size=size;
    out.srcAccessMask=from;out.dstAccessMask=to;out.srcQueueFamilyIndex=out.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
    return out;
}
VkImageMemoryBarrier image_barrier(VkImage image,VkImageLayout from,VkImageLayout to,VkAccessFlags src,VkAccessFlags dst) {
    VkImageMemoryBarrier out{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};out.image=image;out.oldLayout=from;out.newLayout=to;
    out.srcAccessMask=src;out.dstAccessMask=dst;out.srcQueueFamilyIndex=out.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
    out.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};return out;
}
bool source_binding(const PrivateCameraTemporalRoute& r,const R::BoundSet& binding) {
    R::RecordedCameraCommand c;c.order=r.event;c.kind=R::ShaderCommand::Dispatch;c.potential_work=true;
    c.access_reflected=c.buffer_bindings_complete=c.image_bindings_complete=true;c.pipeline=r.pipeline;c.pipeline_generation=r.pipeline_generation;
    c.temporal_program=QuanticTemporalShader::MonoTaa;c.dispatch=r.groups;c.buffers={r.constants};
    auto images=std::make_shared<R::ImageAccessList>();images->insert(images->end(),r.inputs.begin(),r.inputs.end());
    images->insert(images->end(),r.outputs.begin(),r.outputs.end());c.images=images;
    return private_camera_temporal_route(c) && (r.constants.usage&VK_BUFFER_USAGE_TRANSFER_SRC_BIT) &&
        !binding.index && binding.layout && binding.pipeline_layout && binding.set==r.constants.descriptor_set &&
        binding.generation==r.constants.descriptor_generation && binding.binding_generation==r.constants.binding_generation &&
        binding.command.pipeline==r.pipeline && binding.command.pipeline_generation==r.pipeline_generation &&
        binding.command.order==r.event && binding.command.command && binding.command.recording &&
        binding.command.bind_point==VK_PIPELINE_BIND_POINT_COMPUTE;
}
}

std::optional<PrivateCameraTemporalRoute> private_camera_temporal_route(const R::RecordedCameraCommand& c) {
    return taa_layout::inspect<PrivateCameraTemporalRoute>(c,QuanticTemporalShader::MonoTaa);
}

VkResult prepare_private_temporal_pass(PrivateCameraGpuDispatch api,const PrivateCameraTemporalRoute& r,
    const R::BoundSet& binding,const stereo::QuanticTemporalMatrices& matrices,
    const std::array<PrivateCameraSharedImage,3>& previous,PrivateCameraTemporalPass& output) try {
    // Source route must come from the exact dispatcher above. Recheck its
    // complete shape so hand-built/stale plans cannot bypass the same guards.
    if(!source_binding(r,binding) || !stereo::finite_matrix(matrices.previous) || !stereo::finite_matrix(matrices.previous_previous))
        return VK_ERROR_INITIALIZATION_FAILED;
    for(size_t n{};n<3;++n) {
        if(!matches(previous[n],n,r.outputs[n].image.extent) || !(r.outputs[n].image.usage&VK_IMAGE_USAGE_TRANSFER_SRC_BIT))
            return VK_ERROR_INITIALIZATION_FAILED;
        for(const auto& i:r.inputs) if(previous[n].image()==i.image.image) return VK_ERROR_INITIALIZATION_FAILED;
        for(const auto& i:r.outputs) if(previous[n].image()==i.image.image) return VK_ERROR_INITIALIZATION_FAILED;
        for(size_t j{};j<n;++j) if(previous[n].image()==previous[j].image()) return VK_ERROR_INITIALIZATION_FAILED;
    }
    PrivateCameraTemporalPass p;p.source=r;p.binding=binding;p.previous=previous;p.matrices=matrices;
    p.batch=std::make_unique<PrivateCameraGpuBatch>(api);auto& batch=*p.batch;
    VkBuffer uniform{};auto result=batch.uniform_storage(stereo::kQuanticTaaConstantsSize,uniform);
    if(result!=VK_SUCCESS) return result;p.constants=batch.share(uniform);
    if(!p.constants || !batch.retain_images(previous)) return VK_ERROR_INITIALIZATION_FAILED;
    const PrivateCameraBufferBinding replacement{52,0,uniform,stereo::kQuanticTaaConstantsSize,{}};
    result=batch.clone_buffers(binding.set,binding.layout,binding.bindings,binding.initialized,binding.offsets,
        {&replacement,1},binding.pool_flags,p.descriptor);
    if(result!=VK_SUCCESS) return result;
    std::array<PrivateCameraImageBinding,3> overrides;
    for(size_t n{};n<3;++n) {
        const auto b=previous_bindings[n];overrides[n]={b,0,previous[n],r.inputs[b].sampler,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        const auto size=r.outputs[n].image.extent;
        result=batch.history_image({size.width,size.height},storage_formats[n],sampled_formats[n],p.next[n]);
        if(result!=VK_SUCCESS) return result;
    }
    if(!batch.redirect_history_images(p.descriptor,overrides)) return VK_ERROR_INITIALIZATION_FAILED;
    output=std::move(p);return VK_SUCCESS;
} catch(...) {return VK_ERROR_OUT_OF_HOST_MEMORY;}

VkResult prepare_private_temporal_reset(PrivateCameraGpuDispatch api,const PrivateCameraTemporalRoute& r,
    const R::BoundSet& binding,const R::Source& source,PrivateCameraTemporalPass& output) try {
    if(!source_binding(r,binding) || !api.compute_valid() || source.buffer!=r.constants.buffer ||
        source.offset!=r.constants.offset || source.range!=496 || source.bytes.size()!=496 ||
        source.generation.buffer!=r.constants.buffer_generation || source.generation.allocation!=r.constants.allocation_generation ||
        source.generation.descriptor!=r.constants.descriptor_generation || !source.generation.contents || !source.producer)
        return VK_ERROR_INITIALIZATION_FAILED;
    const auto extent=[](const R::ImageSlice& i){return PrivateTemporalResetExtent{i.extent.width,i.extent.height};};
    const PrivateTemporalResetDimensions dimensions{extent(r.inputs[1].image),extent(r.inputs[3].image),
        extent(r.inputs[4].image),extent(r.inputs[5].image),extent(r.inputs[6].image),
        extent(r.outputs[0].image),extent(r.outputs[1].image),extent(r.outputs[2].image),extent(r.outputs[3].image),
        r.groups};
    if(!validate_private_temporal_reset_constants(source.bytes,dimensions)) return VK_ERROR_INITIALIZATION_FAILED;
    for(size_t n{};n<3;++n)
        if(!(r.outputs[n].image.usage&VK_IMAGE_USAGE_TRANSFER_SRC_BIT)) return VK_ERROR_INITIALIZATION_FAILED;
    PrivateCameraTemporalPass p;p.source=r;p.binding=binding;p.reset_source=source;
    p.batch=std::make_unique<PrivateCameraGpuBatch>(api);auto& batch=*p.batch;
    VkPipeline reset{};
    auto result=batch.compute_pipeline(binding.pipeline_layout,shaders::kPrivateTemporalResetSpirv,reset);
    if(result!=VK_SUCCESS) return result;
    p.reset_pipeline=batch.share_pipeline(reset);
    if(!p.reset_pipeline.allocation()) return VK_ERROR_INITIALIZATION_FAILED;
    VkBuffer uniform{};result=batch.uniform_storage(stereo::kQuanticTaaConstantsSize,uniform);
    if(result!=VK_SUCCESS) return result;p.constants=batch.share(uniform);
    const PrivateCameraBufferBinding replacement{52,0,uniform,stereo::kQuanticTaaConstantsSize,{}};
    result=batch.clone_buffers(binding.set,binding.layout,binding.bindings,binding.initialized,binding.offsets,
        {&replacement,1},binding.pool_flags,p.descriptor);
    if(result!=VK_SUCCESS) return result;
    for(size_t n{};n<3;++n) {
        const auto size=r.outputs[n].image.extent;
        result=batch.history_image({size.width,size.height},storage_formats[n],sampled_formats[n],p.next[n]);
        if(result!=VK_SUCCESS) return result;
    }
    output=std::move(p);return VK_SUCCESS;
} catch(...) {return VK_ERROR_OUT_OF_HOST_MEMORY;}

bool record_private_temporal_pass(PrivateCameraTemporalPass& p,R& resources,PrivateCameraRecordingOwner& owner,
    uint64_t transaction,uint32_t member,VkCommandBuffer command,const PrivateCameraTemporalCommands& api,bool* emitted) {
    if(emitted)*emitted=false;
    auto lock=resources.lock();
    const auto reset=p.reset_pipeline.allocation();
    const auto current_source=reset ? resources.resolve(command,VK_PIPELINE_BIND_POINT_COMPUTE,0,52,0) : std::nullopt;
    const auto current=resources.command_point(command,VK_PIPELINE_BIND_POINT_COMPUTE);
    if(!command || !p.batch || p.recorded || !p.constants || !p.descriptor.set || !p.descriptor.updates.current() ||
        !api.barrier || !api.copy_buffer || !api.update_buffer || !api.bind || !api.dispatch || !api.copy_image ||
        (reset && (!api.bind_pipeline || reset->layout!=p.binding.pipeline_layout)) ||
        (reset && (!p.reset_source || !current_source || !resources.source_slice(*p.reset_source) ||
            current_source->generation!=p.reset_source->generation || current_source->producer!=p.reset_source->producer ||
            current_source->bytes!=p.reset_source->bytes || current_source->bytes.size()!=496)) ||
        !current || *current!=p.binding.command || p.source.event!=current->order || !resources.descriptor_current(p.binding)) return false;
    for(size_t n{};n<3;++n) if(bool(p.previous[n])==bool(reset) || !p.next[n]) return false;
    for(const auto& i:p.source.inputs) if(!resources.sampler_current(i.sampler,i.sampler_generation)) return false;
    const PrivateCameraBufferBinding replacement{52,0,p.constants.buffer(),stereo::kQuanticTaaConstantsSize,{}};
    std::array<PrivateCameraImageBinding,3> overrides;
    for(size_t n{};n<3;++n)
        overrides[n]={previous_bindings[n],0,p.previous[n],p.source.inputs[previous_bindings[n]].sampler,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    if(p.descriptor.set!=p.descriptor.updates.set() ||
        !p.descriptor.updates.matches(p.binding.set,p.binding.layout,{&replacement,1},
            reset ? std::span<const PrivateCameraImageBinding>{} : std::span<const PrivateCameraImageBinding>{overrides}) ||
        !resources.observe_private(p.constants)) return false;
    for(size_t n{};n<3;++n)
        if((!reset && !resources.observe_private(p.previous[n])) || !resources.observe_private(p.next[n])) return false;
    if(!owner.append(transaction,member,PrivateCameraRecordingOwner::MemberRoute::LifetimeOnly,std::move(p.batch)) ||
        !owner.bound(command,transaction,member) || !owner.require_transfer_wait(command)) {
        owner.abandon(transaction);return false;
    }
    p.recorded=true; // never replay this immutable allocation into another frame
    const auto size=stereo::kQuanticTaaConstantsSize;
    auto source=buffer_barrier(p.source.constants.buffer,p.source.constants.offset,size,
        VK_ACCESS_MEMORY_WRITE_BIT,VK_ACCESS_TRANSFER_READ_BIT);
    if(reset) {
        // Use the validated immutable upload. Re-reading the game's buffer
        // during execution would make the coverage proof depend on mutable bytes.
        api.update_buffer(command,p.constants.buffer(),0,size,current_source->bytes.data());
        resources.buffer_write(command,p.constants.buffer(),0,size);
    } else {
        api.barrier(command,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,0,nullptr,1,&source,0,nullptr);
        resources.pipeline_barrier(command,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,{},{&source,1},{});
        const VkBufferCopy copy{p.source.constants.offset,0,size};api.copy_buffer(command,source.buffer,p.constants.buffer(),1,&copy);
        resources.buffer_copy(command,source.buffer,p.constants.buffer(),copy);
        auto patch=buffer_barrier(p.constants.buffer(),0,128,VK_ACCESS_TRANSFER_WRITE_BIT,VK_ACCESS_TRANSFER_WRITE_BIT);
        api.barrier(command,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,0,nullptr,1,&patch,0,nullptr);
        resources.pipeline_barrier(command,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,{},{&patch,1},{});
        static_assert(sizeof(stereo::QuanticTemporalMatrices)==128);
        api.update_buffer(command,p.constants.buffer(),0,128,&p.matrices);
        resources.buffer_write(command,p.constants.buffer(),0,128);
    }
    const VkBufferMemoryBarrier ready[]{buffer_barrier(p.constants.buffer(),0,size,VK_ACCESS_TRANSFER_WRITE_BIT,VK_ACCESS_UNIFORM_READ_BIT),
        buffer_barrier(source.buffer,source.offset,size,VK_ACCESS_TRANSFER_READ_BIT,VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT)};
    const size_t ready_count=reset ? 1 : 2;
    api.barrier(command,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,0,0,nullptr,
        static_cast<uint32_t>(ready_count),ready,0,nullptr);
    resources.pipeline_barrier(command,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,0,{},{ready,ready_count},{});
    struct RestoreBindings {
        VkCommandBuffer command;const PrivateCameraTemporalCommands& api;const R::BoundSet& source;
        bool descriptor_pending{},pipeline_pending{},failed{};
        void restore() noexcept {
            if(descriptor_pending)try {
                api.bind(command,VK_PIPELINE_BIND_POINT_COMPUTE,source.pipeline_layout,0,1,&source.set,
                    static_cast<uint32_t>(source.offsets.size()),source.offsets.data());
                descriptor_pending=false;
            } catch(...) {failed=true;}
            if(pipeline_pending)try {
                api.bind_pipeline(command,VK_PIPELINE_BIND_POINT_COMPUTE,source.command.pipeline);
                pipeline_pending=false;
            } catch(...) {failed=true;}
        }
        ~RestoreBindings(){restore();if(descriptor_pending || pipeline_pending)restore();}
    } restore{command,api,p.binding};
    if(reset) {restore.pipeline_pending=true;api.bind_pipeline(command,VK_PIPELINE_BIND_POINT_COMPUTE,reset->pipeline);}
    restore.descriptor_pending=true;
    api.bind(command,VK_PIPELINE_BIND_POINT_COMPUTE,p.binding.pipeline_layout,0,1,&p.descriptor.set,
        static_cast<uint32_t>(p.descriptor.dynamic_offsets.size()),p.descriptor.dynamic_offsets.data());
    p.dispatched=true;if(emitted)*emitted=true;
    api.dispatch(command,p.source.groups[0],p.source.groups[1],p.source.groups[2]);
    const auto dispatched=resources.temporal_dispatched(command,p.source.groups,p.binding,p.descriptor,
        p.constants,p.previous,transaction,member,p.reset_pipeline,
        reset ? std::span<const std::byte>(current_source->bytes) : std::span<const std::byte>{});
    restore.restore();
    std::array<VkImageMemoryBarrier,6> images;
    for(size_t n{};n<3;++n) {
        images[n]=image_barrier(p.source.outputs[n].image.image,VK_IMAGE_LAYOUT_GENERAL,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            VK_ACCESS_SHADER_WRITE_BIT,VK_ACCESS_TRANSFER_READ_BIT);
        images[n+3]=image_barrier(p.next[n].image(),VK_IMAGE_LAYOUT_UNDEFINED,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,0,VK_ACCESS_TRANSFER_WRITE_BIT);
    }
    struct RestoreNativeLayouts {
        VkCommandBuffer command;const PrivateCameraTemporalCommands& api;R& resources;
        std::array<VkImageMemoryBarrier,3> barriers;
        bool pending{};
        ~RestoreNativeLayouts() {
            if(!pending)return;
            try {
                api.barrier(command,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                    0,0,nullptr,0,nullptr,3,barriers.data());
                pending=false;
                resources.pipeline_barrier(command,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                    0,{},{},barriers);
            } catch(...) {try {resources.unsupported();} catch(...) {}}
        }
    } native_layouts{command,api,resources};
    for(size_t n{};n<3;++n)
        native_layouts.barriers[n]=image_barrier(images[n].image,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,VK_IMAGE_LAYOUT_GENERAL,
            VK_ACCESS_TRANSFER_READ_BIT,VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT);
    api.barrier(command,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,0,nullptr,0,nullptr,6,images.data());
    native_layouts.pending=true;
    resources.pipeline_barrier(command,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,{},{},images);
    for(size_t n{};n<3;++n) {
        VkImageCopy region{};region.srcSubresource=region.dstSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,1};region.extent=p.source.outputs[n].image.extent;
        api.copy_image(command,images[n].image,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,images[n+3].image,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,1,&region);
        resources.copy_image(command,images[n].image,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            images[n+3].image,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,{&region,1});
        images[n]=image_barrier(images[n].image,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,VK_IMAGE_LAYOUT_GENERAL,
            VK_ACCESS_TRANSFER_READ_BIT,VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT);
        images[n+3]=image_barrier(images[n+3].image,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            VK_ACCESS_TRANSFER_WRITE_BIT,VK_ACCESS_SHADER_READ_BIT);
    }
    api.barrier(command,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,0,0,nullptr,0,nullptr,6,images.data());
    native_layouts.pending=false;
    resources.pipeline_barrier(command,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,0,{},{},images);
    if(restore.failed || !dispatched || !resources.healthy() || !owner.auxiliary_referenced(command,transaction,member,dispatched->recording,dispatched->order)) {
        // GPU commands already exist. Reject admission, but do NOT tell the
        // wrapper to dispatch the game's TAA a second time on this recording.
        resources.unsupported();owner.abandon(transaction);
    } else p.recorded_dispatch=dispatched;
    return true;
}

bool record_private_ssr_ray(R& resources,PrivateCameraRecordingOwner& owner,uint64_t transaction,
    VkCommandBuffer command,std::array<uint32_t,3> groups,const R::SsrRaySource& source,
    const PrivateSsrRayConstants& bytes,PrivateCameraGpuDispatch gpu,const PrivateCameraTemporalCommands& api,
    R::CommandPoint* recorded) noexcept {
    if(recorded) *recorded={};
    bool emitted{},changed{},journaled{};
    const auto restore=[&] {
        api.bind(command,VK_PIPELINE_BIND_POINT_COMPUTE,source.bound.pipeline_layout,0,1,&source.bound.set,
            static_cast<uint32_t>(source.bound.offsets.size()),source.bound.offsets.data());
        changed=false;
    };
    try {
        auto lock=resources.lock();
        if(!transaction || !api.barrier || !api.clear_color || !api.bind || !api.dispatch ||
            source.bound.command.command!=command ||
            resources.command_point(command,VK_PIPELINE_BIND_POINT_COMPUTE)!=source.bound.command ||
            !resources.descriptor_current(source.bound)) return false;
        auto batch=std::make_unique<PrivateCameraGpuBatch>(gpu);
        VkBuffer uniform{};
        PrivateCameraSharedImage zero;
        PrivateCameraDescriptor descriptor;
        constexpr auto format=VK_FORMAT_R16G16_SFLOAT;
        if(batch->upload_uniform(bytes,uniform)!=VK_SUCCESS ||
            batch->history_image({1,1},format,format,zero)!=VK_SUCCESS) return false;
        const auto constants=batch->share(uniform);
        const PrivateCameraBufferBinding b52{52,0,uniform,bytes.size(),{}};
        const PrivateCameraImageBinding b10{10,0,zero,source.motion.sampler,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        const auto& set=source.bound;
        if(!constants || batch->clone_buffers(set.set,set.layout,set.bindings,set.initialized,set.offsets,{&b52,1},
            set.pool_flags,descriptor)!=VK_SUCCESS || !batch->redirect_history_images(descriptor,{&b10,1}) ||
            !resources.observe_private(constants) || !resources.observe_private(zero)) return false;
        constexpr auto member=PrivateCameraReservedMembers::ssr_ray;
        if(!owner.append(transaction,member,PrivateCameraRecordingOwner::MemberRoute::LifetimeOnly,std::move(batch)) ||
            !owner.bound(command,transaction,member) || !owner.require_transfer_wait(command)) {
            owner.abandon(transaction);return false;
        }
        auto barrier=image_barrier(zero.image(),VK_IMAGE_LAYOUT_UNDEFINED,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            0,VK_ACCESS_TRANSFER_WRITE_BIT);
        const auto emit=[&](VkPipelineStageFlags src,VkPipelineStageFlags dst) {
            api.barrier(command,src,dst,0,0,nullptr,0,nullptr,1,&barrier);
            resources.pipeline_barrier(command,src,dst,0,{},{},{&barrier,1});
        };
        emit(VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT);
        const VkClearValue clear{};
        api.clear_color(command,zero.image(),barrier.newLayout,&clear.color,1,&barrier.subresourceRange);
        resources.clear_image(command,zero.image(),barrier.newLayout,clear,false,{&barrier.subresourceRange,1});
        barrier=image_barrier(zero.image(),VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            VK_ACCESS_TRANSFER_WRITE_BIT,VK_ACCESS_SHADER_READ_BIT);
        emit(VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
        const auto point=resources.ssr_ray_dispatched(command,groups,source,descriptor,constants,zero,transaction,bytes);
        if(!point) {owner.abandon(transaction);return false;}
        journaled=true;
        changed=true;
        api.bind(command,VK_PIPELINE_BIND_POINT_COMPUTE,set.pipeline_layout,0,1,&descriptor.set,
            static_cast<uint32_t>(descriptor.dynamic_offsets.size()),descriptor.dynamic_offsets.data());
        emitted=true;
        api.dispatch(command,groups[0],groups[1],groups[2]);
        restore();
        if(!resources.healthy() || !owner.auxiliary_referenced(command,transaction,member,point->recording,point->order)) {
            resources.unsupported();owner.abandon(transaction);
        } else if(recorded) *recorded=*point;
        return true;
    } catch(...) {
        if(changed) try {restore();} catch(...) {}
        if(journaled) resources.unsupported();
        owner.abandon(transaction);
        return emitted || changed;
    }
}

PrivateTemporalSubmission private_temporal_submission(const PrivateCameraTemporalPass& pass,
    const R::Submission& submitted, const PrivateCameraImageDependencies::Report& report,
    PrivateCameraImageDependencies::Write* submitted_color) {
    using Result=PrivateTemporalSubmission;
    using Execution=R::Submission::Execution;
    if(submitted_color) *submitted_color={};
    if(!pass.recorded_dispatch || !pass.reset_pipeline.current()) return Result::Invalid;
    const auto& expected=*pass.recorded_dispatch;
    const Execution* dispatch{};
    for(const auto& e:submitted.execution_order) {
        if(e.kind!=Execution::Kind::Shader || e.command!=expected.command || e.event!=expected.order ||
            !e.recording || e.recording->generation!=expected.recording) continue;
        if(dispatch || e.index>=e.recording->calls.size()) return Result::Invalid;
        const auto& c=e.recording->calls[e.index];
        if(c.temporal_program!=QuanticTemporalShader::CurrentOnlyReset || !c.temporal_redirection ||
            !c.temporal_redirection->full_reset_outputs ||
            c.temporal_redirection->reset_pipeline.allocation()!=pass.reset_pipeline.allocation()) return Result::Invalid;
        dispatch=&e;
    }
    if(!dispatch) return Result::NotSeen;
    if(!submitted.recordings_current || submitted.result!=VK_SUCCESS || !report.valid ||
        report.submission!=submitted.sequence) return Result::Invalid;
    using Op=PrivateCameraImageLineage::Operation;
    const Op producer{reinterpret_cast<uintptr_t>(submitted.queue),submitted.sequence,
        reinterpret_cast<uintptr_t>(dispatch->command),expected.recording,dispatch->event,dispatch->ordinal};
    PrivateCameraImageDependencies::Write color;
    for(size_t n{};n<pass.next.size();++n) {
        const auto destination=pass.next[n].allocation();
        if(!destination) return Result::Invalid;
        size_t copies{};
        for(const auto& w:report.writes) {
            if(w.image.image!=destination->image) continue;
            if(w.image.allocation!=destination->memory || w.image.memory_offset || w.image.memory_size!=destination->memory_size ||
                w.image.storage_format!=destination->storage || w.operation.queue!=producer.queue || w.operation.command!=producer.command ||
                w.operation.recording!=producer.recording || w.operation.submit!=producer.submit ||
                w.operation.execution<=producer.execution || w.stages!=VK_PIPELINE_STAGE_TRANSFER_BIT ||
                w.accesses!=VK_ACCESS_TRANSFER_WRITE_BIT || w.layout!=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL)
                return Result::Invalid;
            const auto& src=pass.source.outputs[n].image;
            size_t readers{};
            for(const auto& r:report.reads) if(!r.descriptor_read && r.operation==w.operation && r.token && r.source.operation==producer &&
                    r.source.image.image==src.image && r.source.image.image_generation==src.image_generation &&
                    r.stages==VK_PIPELINE_STAGE_TRANSFER_BIT && r.accesses==VK_ACCESS_TRANSFER_READ_BIT) {
                ++readers;
                if(n==0) color=r.source;
            }
            if(readers!=1) return Result::Invalid;
            for(const auto& invalid:report.unknown) {
                if(invalid.operation.submit!=producer.submit || invalid.operation.execution<=w.operation.execution) continue;
                if(invalid.image.image==destination->image ||
                    (invalid.image.allocation && invalid.image.allocation==destination->memory &&
                        invalid.image.allocation_generation==w.image.allocation_generation &&
                        invalid.image.memory_size && invalid.image.memory_offset<destination->memory_size))
                    return Result::Invalid;
            }
            const auto readable=std::count_if(submitted.execution_order.begin(),submitted.execution_order.end(),[&](const auto& e) {
                if(e.kind!=Execution::Kind::Barrier || e.ordinal<=w.operation.execution ||
                    e.command!=dispatch->command || !e.recording || e.recording->generation!=expected.recording ||
                    e.index>=e.recording->barriers.size()) return false;
                const auto& b=e.recording->barriers[e.index];
                if(!b.declarations_complete || b.inside_render_pass || b.order!=e.event ||
                    b.source_stages!=VK_PIPELINE_STAGE_TRANSFER_BIT || b.destination_stages!=VK_PIPELINE_STAGE_ALL_COMMANDS_BIT)
                    return false;
                return std::any_of(b.images.begin(),b.images.end(),[&](const auto& i) {
                    const auto& x=i.declaration;
                    return i.resource && i.resource->image_generation==w.image.image_generation &&
                        x.image==destination->image && x.oldLayout==VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL &&
                        x.newLayout==VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL && x.srcAccessMask==VK_ACCESS_TRANSFER_WRITE_BIT &&
                        x.dstAccessMask==VK_ACCESS_SHADER_READ_BIT && x.srcQueueFamilyIndex==VK_QUEUE_FAMILY_IGNORED &&
                        x.dstQueueFamilyIndex==VK_QUEUE_FAMILY_IGNORED;
                });
            });
            if(readable!=1) return Result::Invalid;
            ++copies;
        }
        if(copies!=1) return Result::Invalid;
    }
    if(!color.version || color.encoding!=PrivateCameraImageDependencies::Encoding::PackedRgb9e5)
        return Result::Invalid;
    if(submitted_color) *submitted_color=color;
    return Result::SnapshotsVisible;
}
} // namespace detroitvr
