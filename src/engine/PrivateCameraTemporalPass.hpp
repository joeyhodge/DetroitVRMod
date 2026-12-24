#pragma once

#include "PrivateCameraResources.hpp"
#include "PrivateCameraImageDependencies.hpp"
#include "common/QuanticTemporalCamera.hpp"

namespace detroitvr {

// Exact original TAA dispatch bindings, not pixel coverage or camera ownership.
// In particular, the UBO controls viewport/crop/debug branches; group counts and
// matching image extents alone must not certify a full-image producer.
struct PrivateCameraTemporalRoute {
    PrivateCameraResources::ShaderBufferAccess constants;
    std::array<PrivateCameraResources::ShaderImageAccess,8> inputs;
    std::array<PrivateCameraResources::ShaderImageAccess,4> outputs;
    VkPipeline pipeline{};
    uint64_t pipeline_generation{}, event{};
    std::array<uint32_t,3> groups{};
};
std::optional<PrivateCameraTemporalRoute> private_camera_temporal_route(
    const PrivateCameraResources::RecordedCameraCommand& command);

struct PrivateCameraTemporalCommands {
    PFN_vkCmdPipelineBarrier barrier{};
    PFN_vkCmdCopyBuffer copy_buffer{};
    PFN_vkCmdUpdateBuffer update_buffer{};
    PFN_vkCmdBindDescriptorSets bind{};
    PFN_vkCmdDispatch dispatch{};
    PFN_vkCmdCopyImage copy_image{};
    PFN_vkCmdBindPipeline bind_pipeline{};
    PFN_vkCmdClearColorImage clear_color{};
};

// Records one native ray dispatch through one private B52/B10 set. No
// render-graph certificate is issued by recording or allocating the image.
bool record_private_ssr_ray(PrivateCameraResources& resources,PrivateCameraRecordingOwner& owner,
    uint64_t transaction,VkCommandBuffer command,std::array<uint32_t,3> groups,
    const PrivateCameraResources::SsrRaySource& source,const PrivateSsrRayConstants& bytes,
    PrivateCameraGpuDispatch gpu,const PrivateCameraTemporalCommands& api,
    PrivateCameraResources::CommandPoint* recorded=nullptr) noexcept;

struct PrivateCameraTemporalPass {
    PrivateCameraTemporalRoute source;
    PrivateCameraResources::BoundSet binding;
    PrivateCameraDescriptor descriptor;
    PrivateCameraSharedBuffer constants;
    // Order is color, depth, speed/flags. The original game's resources stay
    // untouched; these are COPY destinations, not alternate native outputs.
    std::array<PrivateCameraSharedImage,3> previous, next;
    stereo::QuanticTemporalMatrices matrices;
    bool recorded{};
    bool dispatched{};
    std::optional<PrivateCameraResources::CommandPoint> recorded_dispatch;
    PrivateCameraSharedPipeline reset_pipeline;
    std::optional<PrivateCameraResources::Source> reset_source;
    std::unique_ptr<PrivateCameraGpuBatch> batch;
};

// Caller proves same-eye completed/initialized histories, native crop and
// current/previous/earlier matrices, and holds original descriptor synchronization.
// Builds one combined UBO+image clone; does not enable live camera admission.
VkResult prepare_private_temporal_pass(PrivateCameraGpuDispatch api,
    const PrivateCameraTemporalRoute& route, const PrivateCameraResources::BoundSet& binding,
    const stereo::QuanticTemporalMatrices& matrices,
    const std::array<PrivateCameraSharedImage,3>& previous, PrivateCameraTemporalPass& output);

// Bootstrap/cut/recenter path. The owned reset shader reads current inputs
// only, so no prior color/depth/speed image is needed or labeled initialized.
// Native output images are snapshotted after this one replacement dispatch.
VkResult prepare_private_temporal_reset(PrivateCameraGpuDispatch api,
    const PrivateCameraTemporalRoute& route, const PrivateCameraResources::BoundSet& binding,
    const PrivateCameraResources::Source& native_constants, PrivateCameraTemporalPass& output);

// Adopts/seals the batch and retains a lifetime-only command reference BEFORE
// any GPU command. Never presents that reference as camera or image evidence.
// Next images become history only AFTER completion + actual final-image proof.
// This utility does not manufacture either proof. Raw functions bypass wrappers;
// their exact private accesses/transfers/barriers are journaled after each call.
// True means the dispatch was recorded, even if later metadata admission fails.
// Original images stay on the SAME command queue/family (including CONCURRENT
// resources). Submit waits must cover the added transfers, not just COMPUTE;
// allocation sharing is not proof of producer visibility or completion.
bool record_private_temporal_pass(PrivateCameraTemporalPass& pass, PrivateCameraResources& resources,
    PrivateCameraRecordingOwner& owner, uint64_t transaction, uint32_t member,
    VkCommandBuffer command, const PrivateCameraTemporalCommands& api, bool* dispatched = nullptr);

// Check the original flattened execution and actual barriers/copies. NotSeen
// permits unrelated submissions; an ambiguous or partial execution is invalid.
enum class PrivateTemporalSubmission { NotSeen, Invalid, SnapshotsVisible };
PrivateTemporalSubmission private_temporal_submission(const PrivateCameraTemporalPass& pass,
    const PrivateCameraResources::Submission& submission, const PrivateCameraImageDependencies::Report& report,
    PrivateCameraImageDependencies::Write* submitted_color = nullptr);

} // namespace detroitvr
