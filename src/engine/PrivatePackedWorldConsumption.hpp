#pragma once

#include "PrivateCameraResources.hpp"
#include "PrivateCameraImageLineage.hpp"
#include "PrivateCameraReservedMembers.hpp"

#include <algorithm>

namespace detroitvr::PrivatePackedWorldConsumption {
using R=PrivateCameraResources;
using L=PrivateCameraImageLineage;
using Role=QuanticCameraBufferRole;

// These IDs are reserved for accepted private-secondary executions. They
// cannot collide with normal clone IDs or the descending lifetime-only IDs.
inline constexpr L::Member direct{PrivateCameraReservedMembers::packed_direct,L::Route::Direct};
inline constexpr L::Member generated{PrivateCameraReservedMembers::packed_generated,L::Route::Generated};

template<class Visit>
bool accepted(const R::Submission& submit,const R::Submission::Execution& e,
    const R::RecordedCameraCommand& draw,const L::Camera& camera,Visit visit) {
    const auto& replacement=submit.replacement;
    if(!replacement || !replacement->lifetime_tracked || replacement->camera!=camera ||
        submit.result!=VK_SUCCESS || !submit.recordings_current || !submit.queue || !submit.sequence ||
        e.kind!=R::Submission::Execution::Kind::Shader || !e.recording || !e.recording->generation ||
        !e.ordinal || !e.event || !e.command || !e.draw_bindings_current || !e.inherited_scope ||
        e.batch!=replacement->batch || e.primary_index!=replacement->slot || e.primary!=replacement->actual ||
        e.command==replacement->actual || !draw.packed_replay || draw.packed_world_transaction!=camera.transaction ||
        !draw.redirections.empty() || !draw.buffer_bindings_complete || !draw.image_bindings_complete ||
        !draw.draw_bindings || !draw.potential_work || draw.order!=e.event) return false;
    bool d{},g{};
    for(const auto& b:draw.buffers) if(b.camera_role) {
        const auto s=std::find_if(draw.draw_bindings->sets.begin(),draw.draw_bindings->sets.end(),[&](const auto& binding) {
            return binding.index==b.set && binding.set==b.descriptor_set && binding.generation==b.binding_generation;
        });
        if(!b.read_only || b.update_after_bind || b.offset || !b.buffer || !b.allocation || !b.buffer_generation ||
            !b.allocation_generation || b.element || !(b.stages&VK_SHADER_STAGE_VERTEX_BIT) ||
            s==draw.draw_bindings->sets.end()) return false;
        if(b.camera_role==Role::PassCamera && !d && b.set==2 && b.binding==53 && b.range==4096) d=true;
        else if(b.camera_role==Role::GeneratedMatrices && !g && b.set==1 && b.binding==24) {
            const auto read=submit.submitted_generated_reads.find(e.ordinal);
            const R::BufferSlice slice{b.buffer,b.allocation,b.buffer_generation,b.allocation_generation,b.offset,b.range,b.allocation_offset};
            if(read==submit.submitted_generated_reads.end() || read->second.transaction!=camera.transaction ||
                read->second.output!=slice || read->second.lanes.empty()) return false;
            g=true;
        } else return false;
    }
    if(!d && !g) return false;
    if((d && !visit(direct)) || (g && !visit(generated))) return false;
    return true;
}
} // namespace detroitvr::PrivatePackedWorldConsumption
