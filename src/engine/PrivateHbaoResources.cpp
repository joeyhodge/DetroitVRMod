#include "PrivateHbaoResources.hpp"
#include "PrivateCameraRecordingOwner.hpp"
#include "PrivateCameraReservedMembers.hpp"

namespace detroitvr {

namespace {
VkResult stage(PrivateCameraGpuDispatch api,std::span<const uint32_t> code,
    std::span<const std::byte> bytes,std::span<const float,16> authored,
    std::span<const float,16> applied,PrivateHbaoResources& prepared) {
    if(!api.compute_valid() || code.size_bytes()!=kRetailOffaxisHbaoBytes ||
        !reflect_quantic_camera_contract(code).occlusion_offaxis) return VK_ERROR_INITIALIZATION_FAILED;
    PrivateHbaoProjection::Constants constants;
    if(!PrivateHbaoProjection::prepare(bytes,authored,applied,constants)) return VK_ERROR_INITIALIZATION_FAILED;
    prepared.uploaded_constants=constants;
    const auto& bound=prepared.original;
    prepared.batch=std::make_unique<PrivateCameraGpuBatch>(api);
    VkPipeline pipeline{};
    auto hr=prepared.batch->compute_pipeline(bound.pipeline_layout,code,pipeline);
    if(hr!=VK_SUCCESS) return hr;
    prepared.pipeline=prepared.batch->share_pipeline(pipeline);
    VkBuffer buffer{};
    hr=prepared.batch->upload_uniform(constants,buffer);
    if(hr!=VK_SUCCESS) return hr;
    prepared.constants=prepared.batch->share(buffer);
    if(!prepared.pipeline || !prepared.constants) return VK_ERROR_INITIALIZATION_FAILED;
    const PrivateCameraBufferBinding replacement{52,0,buffer,constants.size(),{}};
    return prepared.batch->clone_buffers(bound.set,bound.layout,bound.bindings,bound.initialized,bound.offsets,
        {&replacement,1},bound.pool_flags,prepared.descriptor);
}
}

VkResult prepare_private_hbao_resources(PrivateCameraResources& resources,PrivateCameraGpuDispatch api,
    VkCommandBuffer command,std::span<const uint32_t> code,std::span<const float,16> authored,
    std::span<const float,16> applied,PrivateHbaoResources& output) noexcept try {
    const auto lock=resources.lock();
    const auto source=resources.hbao_source(command);
    const auto bound=resources.bound_set(command,VK_PIPELINE_BIND_POINT_COMPUTE,0);
    if(!source || !bound || !resources.source_slice(*source) || source->set!=bound->set ||
        source->layout!=bound->layout || source->pipeline_layout!=bound->pipeline_layout ||
        source->recording_generation!=bound->command.recording) return VK_ERROR_INITIALIZATION_FAILED;
    PrivateHbaoResources prepared;
    prepared.original=*bound;prepared.publication=*source;
    const auto result=stage(api,code,source->bytes,authored,applied,prepared);
    if(result==VK_SUCCESS) output=std::move(prepared);
    return result;
} catch(...) {return VK_ERROR_OUT_OF_HOST_MEMORY;}

VkResult prepare_private_hbao_resources(PrivateCameraResources& resources,PrivateCameraGpuDispatch api,
    VkCommandBuffer command,std::array<uint32_t,3> groups,PrivateCameraResources::HostReader read,
    std::span<const uint32_t> code,std::span<const float,16> authored,
    std::span<const float,16> applied,PrivateHbaoResources& output) noexcept try {
    const auto lock=resources.lock();
    const auto witness=resources.hbao_uniform_for_dispatch(command,groups,read);
    const auto bound=resources.bound_set(command,VK_PIPELINE_BIND_POINT_COMPUTE,0);
    if(!witness || !bound || witness->dispatch!=bound->command || witness->descriptor_set!=bound->set ||
        witness->binding_generation!=bound->binding_generation ||
        witness->descriptor_generation!=bound->generation) return VK_ERROR_INITIALIZATION_FAILED;
    PrivateHbaoResources prepared;
    prepared.original=*bound;prepared.live_uniform=*witness;
    const auto result=stage(api,code,witness->bytes,authored,applied,prepared);
    if(result==VK_SUCCESS) output=std::move(prepared);
    return result;
} catch(...) {return VK_ERROR_OUT_OF_HOST_MEMORY;}

PrivateHbaoRecord record_private_hbao(PrivateHbaoResources& p,PrivateCameraResources& resources,
    PrivateCameraRecordingOwner& owner,uint64_t transaction,VkQueue compute,const PrivateHbaoCommands& api) noexcept {
    bool emitted{};
    try {
        const auto guard=resources.lock();
        constexpr auto bind_point=VK_PIPELINE_BIND_POINT_COMPUTE;
        constexpr auto member=PrivateCameraReservedMembers::hbao;
        const auto pipeline=p.pipeline.allocation();
        if(!p.live_uniform || !pipeline || !p.batch || !compute || !api.pipeline || !api.bind || !api.dispatch ||
            !p.descriptor.set || !p.constants || !resources.descriptor_current(p.original) ||
            resources.command_point(p.original.command.command,bind_point)!=std::optional(p.live_uniform->dispatch))
            return PrivateHbaoRecord::NotRecorded;
        const auto point=p.live_uniform->dispatch;
        if(!owner.append_compute(transaction,member,compute,std::move(p.batch)) ||
            !owner.bound(point.command,transaction,member)) return PrivateHbaoRecord::NotRecorded;
        const auto bind=[&](VkDescriptorSet set,const std::vector<uint32_t>& offsets) {
            api.bind(point.command,bind_point,p.original.pipeline_layout,0,1,&set,
                static_cast<uint32_t>(offsets.size()),offsets.data());
        };
        api.pipeline(point.command,bind_point,pipeline->pipeline);
        bind(p.descriptor.set,p.descriptor.dynamic_offsets);
        const auto groups=p.live_uniform->groups;
        emitted=true;
        api.dispatch(point.command,groups[0],groups[1],groups[2]);
        api.pipeline(point.command,bind_point,point.pipeline);
        bind(p.original.set,p.original.offsets);
        // Only B52 and the shader changed. Keep the original image operands
        // for the dependency resolver, and label the dispatch separately.
        resources.shader_command(point.command,PrivateCameraResources::ShaderCommand::Dispatch,true,true,{},groups);
        if(resources.hbao_dispatched(point,{*p.live_uniform,transaction,p.descriptor.updates,
            p.pipeline,p.constants,p.uploaded_constants})) return PrivateHbaoRecord::Recorded;
    } catch(...) {}
    if(emitted) {
        resources.unsupported();
        return PrivateHbaoRecord::Unobserved;
    }
    return PrivateHbaoRecord::NotRecorded;
}

} // namespace detroitvr
