#pragma once

#include "PrivateCameraResources.hpp"
#include "common/PrivateClusterEyeInputs.hpp"

namespace detroitvr {

// Stage before binding; a failure cannot modify the original descriptor or issue GPU work.
inline bool stage_private_cluster_descriptor(PrivateCameraGpuBatch& batch,const PrivateCameraResources::BoundSet& bound,
    PrivateCameraResources::ClusterReplacement& w,const stereo::PrivateCameraFamily& family,PrivateCameraDescriptor& descriptor) {
    PrivateClusterInputs values;
    if(bound.command!=w.point || bound.set!=w.original || bound.layout!=w.layout || bound.generation!=w.generation ||
        bound.binding_generation!=w.bindings || !prepare_private_cluster_inputs(w.source,w.pass,family,w.camera.eye,values)) return false;
    const std::array<std::span<const std::byte>,3> bytes{values.fill,values.grid,values.probes};
    const size_t count=values.probes.empty() ? 2 : 3;
    std::array<PrivateCameraBufferBinding,3> buffers{};
    for(size_t i=0;i<count;++i) {
        VkBuffer upload{};
        if(batch.upload_uniform(bytes[i],upload)!=VK_SUCCESS || !(w.uploads[i]=batch.share(upload))) return false;
        buffers[i]={uint32_t(52+i),0,upload,bytes[i].size(),{}};
    }
    return batch.clone_buffers(bound.set,bound.layout,bound.bindings,bound.initialized,bound.offsets,
        std::span(buffers).first(count),bound.pool_flags,descriptor)==VK_SUCCESS &&
        descriptor.updates.matches(bound.set,bound.layout,std::span(buffers).first(count),{});
}

} // namespace detroitvr
