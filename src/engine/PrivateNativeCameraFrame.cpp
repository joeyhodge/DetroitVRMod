#include "PrivateNativeCameraFrame.hpp"
#include "PrivateNativeCameraObserver.hpp"
#include "PrivateMotionReset.hpp"

#include <algorithm>

namespace detroitvr {
namespace {
using Source = PrivateCameraResources::Source;
using Identity = NativeCameraOwnership::Identity;
bool source_valid(const PrivateCameraResources::CameraSource& input, QuanticCameraBufferRole role) {
    const auto& s=input.source; const auto& g=s.generation;
    return input.contract.role==role && input.pipeline && input.pipeline_generation &&
        s.pipeline_layout_generation && s.recording_generation &&
        s.layout_generation && s.producer && g.descriptor && g.pool && g.buffer && g.allocation && g.contents &&
        s.set && s.layout && s.pipeline_layout && s.buffer && s.range && s.range==s.bytes.size() &&
        s.offset<s.buffer_size && s.range<=s.buffer_size-s.offset &&
        input.contract.set==s.set_index && input.contract.binding==s.binding && s.element==0 &&
        input.contract.stride==(role==QuanticCameraBufferRole::ViewportInput ? 400u : 1728u);
}
bool upload_matches(const QuanticUploadSlice& upload,const Source& source) {
    // Source::offset already includes its dynamic descriptor offset. Check the
    // whole publication, not an arbitrary subrange sharing the same VkBuffer.
    return upload.resource && upload.storage && upload.owner &&
        upload.buffer==reinterpret_cast<uintptr_t>(source.buffer) && upload.buffer_size==source.buffer_size &&
        upload.offset==source.offset && upload.written_size==source.range && upload.capacity>=source.range &&
        quantic_upload_matches_descriptor(upload,reinterpret_cast<uintptr_t>(source.buffer),source.offset,0,source.range);
}
bool identity_valid(const Identity& source) {
    return source.frontend && source.allocation && source.frame_scope && source.backend &&
        source.camera && source.camera_lifetime && source.cpu_frame;
}
PrivateCameraSourceIdentity make_source_identity(const Identity& source) {
    return {source.frontend,source.allocation,source.camera_lifetime,source.cpu_frame,
        source.frame_scope,source.backend,source.camera};
}
bool prepared_packet(const NativeCameraOwnership::Snapshot& packet,
    const NativeCameraPreparations::Snapshot& preparation) {
    return packet && packet->producer && packet->lineage && packet->identity.selection &&
        packet->preparation==preparation && preparation->matches(packet->identity,packet->bytes);
}
}

PrivateNativeCameraFrame::Result PrivateNativeCameraFrame::begin(
    const PrivateCameraResources::CameraSource& input, NativeCameraPreparations::Snapshot selected,
    const Parameters& parameters, stereo::PreparedQuanticFrame& output, std::array<XrFovf,2>& fovs) try {
    const auto fail=[&](Result reason) {reset();return reason;};
    if(open() || !source_valid(input,QuanticCameraBufferRole::ViewportInput) ||
        input.source.native_pass || !input.source.native_viewport) return fail(Result::InvalidSource);
    if(!selected || !identity_valid(selected->source) || !selected->sequence || !selected->thread ||
        selected->state.native_stereo) return fail(Result::WrongNativeOwner);
    if(!selected->state.display_camera || !selected->state.display_camera->matches(
        selected->source.frontend,selected->source.camera,selected->source.cpu_frame)) return fail(Result::WrongDisplayOwner);
    // A cached diagnostic pose is not an owned XR frame. Native activation
    // must carry the reservation taken before the original preparation.
    if(!selected->pose || !selected->pose->schedule || !valid_camera_render_pose(*selected->pose))
        return fail(Result::MissingEarlyPose);
    if(!selected->state.early_culling_input) return fail(Result::MissingEarlyCullingInput);
    if(selected->state.early_culling_input->stock_render_view) return fail(Result::WrongNativeOwner);
    const auto& native=*input.source.native_viewport;
    if(!native.owner || !native.owner->source || !native.renderer || !native.producer ||
        !native.owner->copy || input.source.producer!=native.owner->copy ||
        !native.owner->command.matches(selected->source.backend,NativeCameraQueue::viewport_opcode))
        return fail(Result::WrongNativeOwner);
    const auto& table=*native.owner->source;
    if(table.frontend!=selected->source.frontend || table.allocation!=selected->source.allocation ||
        table.frame_scope!=selected->source.frame_scope || table.backend!=selected->source.backend)
        return fail(Result::WrongNativeOwner);
    if(!upload_matches(native.upload,input.source) ||
        !quantic_viewport_upload_matches(table.bytes,input.source.bytes)) return fail(Result::UnverifiedUpload);
    if(table.members.empty() || table.members.size()>256) return fail(Result::MissingViewportMembership);
    std::vector<uint32_t> records;
    std::vector<stereo::QuanticProjectionBranch> branches;
    NativeCameraOwnership::Snapshot packet;
    std::vector<std::shared_ptr<const NativeCameraVisibility>> visibility_owners;
    std::vector<uint32_t> all_records;
    for(const auto& member:table.members) {
        if(!member.packet || !member.packet->producer || !member.packet->lineage ||
            member.first>=table.bytes.size()/400 || member.unjittered()>=table.bytes.size()/400)
            return fail(Result::MissingViewportMembership);
        for(auto index:{member.first,member.unjittered()}) {
            if(std::find(all_records.begin(),all_records.end(),index)!=all_records.end())
                return fail(Result::AmbiguousPreparation);
            all_records.push_back(index);
        }
        if(member.auxiliary_camera || member.packet->stock_append_only ||
            !NativeCameraOwnership::same_camera_frame(member.packet->identity,selected->source)) continue;
        if(!prepared_packet(member.packet,selected)) return fail(Result::AmbiguousPreparation);
        if(packet && packet->preparation!=member.packet->preparation) return fail(Result::AmbiguousPreparation);
        if(!member.packet->visibility || !member.packet->visibility->matches(member.packet->identity,selected,member.packet->bytes))
            return fail(Result::MissingNativeVisibility);
        if(std::find(visibility_owners.begin(),visibility_owners.end(),member.packet->visibility)==visibility_owners.end())
            visibility_owners.push_back(member.packet->visibility);
        packet=member.packet;
        // Original 2CF640 append order. Zero jitter must not erase the branch:
        // the matching previous eye can still have a nonzero jitter.
        records.push_back(member.first);branches.push_back(stereo::QuanticProjectionBranch::Jittered);
        records.push_back(member.unjittered());branches.push_back(stereo::QuanticProjectionBranch::Unjittered);
        if(records.size()>256) return fail(Result::MissingViewportMembership);
    }
    if(!packet) return fail(Result::MissingViewportMembership);
    auto identity=make_source_identity(selected->source);
    stereo::PreparedQuanticFrame candidate;std::array<XrFovf,2> rendered{};
    // There is deliberately no PreserveCaptured mode on this native adapter.
    // Supplying matrices prepares math only; live GPU histories must also be
    // owned/bound before a caller is allowed to activate these inputs.
    const auto history=parameters.reset_history ? stereo::CameraHistoryPolicy::ResetToCurrent
        : stereo::CameraHistoryPolicy::SuppliedEyeHistory;
    if(m_stream.begin({identity,packet->bytes,input.source.bytes,records,branches},*selected->pose,
        parameters.camera_basis,parameters.world_units_per_meter,parameters.projection,
        history,parameters.reset_history ? nullptr : &parameters.previous_eyes,candidate,rendered)!=
        PrivateCameraSourceResult::Prepared) return fail(Result::CameraPreparationFailed);
    if (const auto& early=selected->state.early_culling_input) {
        NativeCameraCullingPlan plan;
        if (early->source!=selected->source || early->preparation!=selected->sequence || early->thread!=selected->thread ||
            early->component!=selected->state.component || early->settings!=selected->state.settings ||
            early->display!=*selected->state.display_camera ||
            !early->pose || !same_camera_render_pose(*early->pose,*selected->pose) || early->renderer_sources!=selected->state.packet_sources ||
            !plan.prepare(*early,{parameters.camera_basis,parameters.world_units_per_meter,parameters.projection}) ||
            !plan.matches_viewports(candidate,records,branches) ||
            (selected->state.applied_placement_eye &&
                !plan.matches_applied_render(*selected,*selected->state.applied_placement_eye)))
            return fail(Result::EarlyCullingFamilyMismatch);
        m_culling_plan=std::move(plan);
    }
    m_preparation=std::move(selected);m_identity=identity;m_visibility_owners=std::move(visibility_owners);
    m_reset_history=parameters.reset_history;
    output=std::move(candidate);fovs=rendered;return Result::Prepared;
} catch (...) {reset();return Result::InvalidSource;}

PrivateNativeCameraFrame::Result PrivateNativeCameraFrame::pass(
    const PrivateCameraResources::CameraSource& input, stereo::PreparedQuanticFrame& output,
    std::array<XrFovf,2>& fovs) try {
    const auto fail=[&](Result reason) {reset();return reason;};
    if(!open() || !source_valid(input,QuanticCameraBufferRole::PassCamera) ||
        input.source.native_viewport || !input.source.native_pass) return fail(Result::InvalidSource);
    if(!visibility_current()) return fail(Result::MissingNativeVisibility);
    const auto& native=*input.source.native_pass;
    if(!native.owner || !native.owner->copy || input.source.producer!=native.owner->copy ||
        !native.owner->command.matches(m_preparation->source.backend,NativeCameraQueue::packet_opcode) ||
        !prepared_packet(native.owner->packet,m_preparation) || !native.owner->packet->visibility ||
        !native.owner->packet->visibility->matches(native.owner->packet->identity,m_preparation,native.owner->packet->bytes) ||
        !m_preparation->matches(native.owner->packet->identity,native.packet)) return fail(Result::WrongNativeOwner);
    const auto& visibility=native.owner->packet->visibility;
    if(std::find(m_visibility_owners.begin(),m_visibility_owners.end(),visibility)==m_visibility_owners.end()) {
        if(m_visibility_owners.size()>=256)return fail(Result::WrongNativeOwner);
        m_visibility_owners.push_back(visibility);
    }
    if(!upload_matches(native.upload,input.source) || input.source.range!=4096) return fail(Result::UnverifiedUpload);
    stereo::QuanticProjectionBranch branch;
    if(native.projection==stereo::QuanticPacketProjection::Jittered) branch=stereo::QuanticProjectionBranch::Jittered;
    else if(native.projection==stereo::QuanticPacketProjection::Unjittered) branch=stereo::QuanticProjectionBranch::Unjittered;
    else return fail(Result::InvalidSource);
    stereo::PreparedQuanticFrame candidate;std::array<XrFovf,2> rendered{};
    if(m_stream.pass({m_identity,native.packet,input.source.bytes,branch},candidate,rendered)!=PrivateCameraSourceResult::Prepared)
        return fail(Result::CameraPreparationFailed);
    if (!m_culling_plan->matches_passes(candidate,branch)) return fail(Result::EarlyCullingFamilyMismatch);
    if(m_reset_history) for(auto& eye:candidate.eyes)
        if(eye.passes.size()!=1 || !PrivateMotionReset::reset_pass(eye.passes.front()))
            return fail(Result::CameraPreparationFailed);
    output=std::move(candidate);fovs=rendered;return Result::Prepared;
} catch (...) {reset();return Result::InvalidSource;}
void PrivateNativeCameraFrame::reset() {
    m_stream.reset();m_preparation.reset();m_identity={};m_culling_plan.reset();m_visibility_owners.clear();m_reset_history=false;
}

} // namespace detroitvr
