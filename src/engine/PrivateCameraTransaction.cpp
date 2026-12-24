#include "PrivateCameraTransaction.hpp"
#include "runtime/PrivateCameraPoseMapping.hpp"

#include <algorithm>
#include <numeric>

namespace detroitvr {
namespace {
stereo::CameraBlockResult pose_requests(const CameraRenderPose& pose, const stereo::Matrix4& camera_basis,
    float scale, const stereo::AuthoredCamera& authored, stereo::CameraProjectionPolicy projection,
    stereo::CameraHistoryPolicy history, const std::array<stereo::PrivateEyeCamera, 2>* previous,
    std::span<const stereo::QuanticProjectionBranch> viewport_branches,
    std::array<stereo::QuanticCameraRequest, 2>& requests, std::array<XrFovf, 2>& actual_fovs) {
    using namespace stereo;
    MappedPrivateCameraPose mapped;
    const auto result=map_private_camera_pose(pose,{camera_basis,scale,projection},authored,mapped);
    if (result!=CameraBlockResult::Prepared) return result;
    if (history == CameraHistoryPolicy::SuppliedEyeHistory && !previous) return CameraBlockResult::MissingHistory;
    for (size_t eye = 0; eye < 2; ++eye) {
        auto& request = requests[eye];
        request.local_eye_pose=mapped.local_eyes[eye];
        request.reference_view = authored.view;
        request.fov=mapped.fovs[eye];
        request.projection = projection; request.history = history;
        request.previous_eye = previous ? &(*previous)[eye] : nullptr;
        request.viewport_projection_reference = &authored;
        request.viewport_branches = viewport_branches;
        actual_fovs[eye]=mapped.rendered_fovs[eye];
    }
    return CameraBlockResult::Prepared;
}
} // namespace

stereo::CameraBlockResult prepare_private_camera_from_pose(
    const CameraRenderPose& pose, const stereo::Matrix4& camera_basis,
    float scale, uint64_t engine_frame, uint64_t camera_generation,
    std::span<const std::byte> viewport, std::span<const uint32_t> records,
    std::span<const std::span<const std::byte>> passes,
    stereo::CameraProjectionPolicy projection, stereo::CameraHistoryPolicy history,
    const std::array<stereo::PrivateEyeCamera, 2>* previous,
    stereo::PreparedQuanticFrame& output, std::array<XrFovf, 2>& fovs,
    std::span<const stereo::QuanticProjectionBranch> viewport_branches,
    std::span<const stereo::QuanticProjectionBranch> pass_branches) {
    using namespace stereo;
    if (passes.empty()) return CameraBlockResult::InvalidPose;
    AuthoredCamera authored;
    const auto decoded = decode_quantic_pass_camera(passes[0], authored);
    if (decoded != CameraBlockResult::Prepared) return decoded;
    std::array<QuanticCameraRequest, 2> requests{};
    std::array<XrFovf, 2> actual_fovs{};
    const auto mapped = pose_requests(pose, camera_basis, scale, authored, projection, history,
        previous, viewport_branches, requests, actual_fovs);
    if (mapped != CameraBlockResult::Prepared) return mapped;
    PreparedQuanticFrame result;
    const auto status = prepare_quantic_frame({engine_frame, camera_generation, pose.sequence},
        viewport, records, passes, requests, result, pass_branches);
    if (status != CameraBlockResult::Prepared) return status;
    output = std::move(result); fovs = actual_fovs;
    return CameraBlockResult::Prepared;
}
stereo::CameraBlockResult prepare_private_camera_viewport_from_pose(
    const CameraRenderPose& pose, const stereo::Matrix4& basis, float scale,
    uint64_t frame, uint64_t generation, const stereo::AuthoredCamera& authored,
    std::span<const std::byte> viewport, std::span<const uint32_t> records,
    std::span<const stereo::QuanticProjectionBranch> branches,
    stereo::CameraProjectionPolicy projection, stereo::CameraHistoryPolicy history,
    const std::array<stereo::PrivateEyeCamera, 2>* previous,
    stereo::PreparedQuanticFrame& output, std::array<XrFovf, 2>& fovs) {
    using namespace stereo;
    if (!frame || !generation || viewport.empty() || viewport.size() > kQuanticViewportStride * 512 ||
        records.empty() || records.size() > 256 || branches.size() != records.size()) return CameraBlockResult::InvalidExtent;
    std::array<QuanticCameraRequest, 2> requests{};
    std::array<XrFovf, 2> actual_fovs{};
    const auto mapped = pose_requests(pose, basis, scale, authored, projection, history, previous, branches, requests, actual_fovs);
    if (mapped != CameraBlockResult::Prepared) return mapped;
    PreparedQuanticFrame candidate;
    candidate.identity = {frame, generation, pose.sequence};
    for (size_t eye{}; eye < 2; ++eye) {
        const auto result = prepare_quantic_viewports(viewport, records, requests[eye], candidate.eyes[eye].viewport);
        if (result != CameraBlockResult::Prepared) return result;
    }
    output = std::move(candidate); fovs = actual_fovs;
    return CameraBlockResult::Prepared;
}


VkResult prepare_private_camera_transaction(PrivateCameraGpuDispatch api,
    PrivateCameraRecordingOwner& owner, const stereo::PreparedQuanticFrame& frame,
    CameraRenderReceipt receipt, std::span<const PrivateCameraDescriptorPlan> plans,
    ValidateCameraSource validate, void* context, PreparedPrivateCameraTransaction& output) try {
    if (!api.valid() || !validate || receipt.eye >= 2 || !valid_camera_render_pose(receipt.pose) ||
        frame.identity.engine_frame != receipt.engine_frame || frame.identity.camera_generation != receipt.camera_generation ||
        frame.identity.pose_sequence != receipt.pose.sequence || plans.size() < 2 || plans.size() > 256 ||
        output.transaction || !output.bindings.empty())
        return VK_ERROR_INITIALIZATION_FAILED;
    const auto& eye = frame.eyes[receipt.eye];
    if (eye.passes.empty() || eye.passes.size() > 256 || eye.viewport.empty()) return VK_ERROR_INITIALIZATION_FAILED;
    std::vector<bool> covered(eye.passes.size());
    bool has_viewport{};
    for (const auto& p : plans) {
        if (!p.source_set || !p.layout || !p.pipeline_layout || !p.generation.descriptor || !p.generation.pool ||
            !p.generation.buffer || !p.generation.allocation || !p.generation.contents || !validate(context, p))
            return VK_ERROR_INITIALIZATION_FAILED;
        if (p.viewport) has_viewport = true;
        else if (p.pass_index < covered.size()) covered[p.pass_index] = true;
        else return VK_ERROR_INITIALIZATION_FAILED;
        const auto& snapshot = p.viewport ? eye.viewport : eye.passes[p.pass_index];
        if (!p.source_range || p.source_offset > p.source_buffer_size ||
            p.source_range > p.source_buffer_size - p.source_offset || p.source_range != snapshot.size())
            return VK_ERROR_INITIALIZATION_FAILED;
    }
    if (!has_viewport || !std::all_of(covered.begin(), covered.end(), [](bool b) { return b; }))
        return VK_ERROR_INITIALIZATION_FAILED;
    for (size_t i = 0; i < plans.size(); ++i) for (size_t j = 0; j < i; ++j) {
        const auto& a = plans[i]; const auto& b = plans[j];
        // Independent one-binding clones cannot be composed by binding them
        // successively at the same set index: the last bind loses the first
        // replacement. Such a layout needs a single combined clone instead.
        if (a.source_set == b.source_set && a.pipeline_layout == b.pipeline_layout && a.set_index == b.set_index &&
            (a.binding != b.binding || a.array_element != b.array_element || a.viewport != b.viewport ||
                (!a.viewport && a.pass_index != b.pass_index))) return VK_ERROR_INITIALIZATION_FAILED;
    }
    auto batch = std::make_unique<PrivateCameraGpuBatch>(api);
    PreparedPrivateCameraTransaction prepared;
    for (const auto& p : plans) {
        PrivateCameraBinding binding;
        const auto& bytes = p.viewport ? eye.viewport : eye.passes[p.pass_index];
        const auto result = batch->clone(p.source_set, p.layout, p.layout_bindings, p.initialized_elements,
            p.binding, p.array_element, p.dynamic_offsets, bytes, p.pool_flags, binding.descriptor);
        if (result != VK_SUCCESS) return result;
        binding.original = p.source_set; binding.pipeline_layout = p.pipeline_layout;
        binding.set_index = p.set_index; binding.generation = p.generation;
        binding.original_offsets.assign(p.dynamic_offsets.begin(), p.dynamic_offsets.end());
        prepared.bindings.push_back(std::move(binding));
    }
    for (const auto& p : plans) if (!validate(context, p)) return VK_ERROR_INITIALIZATION_FAILED;
    std::vector<uint32_t> members(plans.size());
    std::iota(members.begin(), members.end(), 0);
    prepared.transaction = owner.adopt(std::move(batch), receipt, members);
    if (!prepared.transaction) return VK_ERROR_INITIALIZATION_FAILED;
    output = std::move(prepared);
    return VK_SUCCESS;
} catch (const std::bad_alloc&) {
    return VK_ERROR_OUT_OF_HOST_MEMORY;
} catch (...) {
    return VK_ERROR_INITIALIZATION_FAILED;
}

bool PreparedPrivateCameraTransaction::bind(PrivateCameraRecordingOwner& owner, size_t member,
    CameraSourceGeneration current, VkCommandBuffer command, VkPipelineBindPoint point, PFN_vkCmdBindDescriptorSets next) const {
    if (!next || member >= bindings.size() || !command ||
        (point != VK_PIPELINE_BIND_POINT_GRAPHICS && point != VK_PIPELINE_BIND_POINT_COMPUTE)) {
        owner.abandon(transaction); return false;
    }
    const auto& b = bindings[member];
    const auto id = b.member == UINT32_MAX ? static_cast<uint32_t>(member) : b.member;
    if (b.generation != current || !owner.accepts(command, transaction, id) || !owner.bound(command, transaction, id)) {
        owner.abandon(transaction);
        return false;
    }
    next(command, point, b.pipeline_layout, b.set_index, 1, &b.descriptor.set,
        static_cast<uint32_t>(b.descriptor.dynamic_offsets.size()), b.descriptor.dynamic_offsets.data());
    return true;
}
bool PreparedPrivateCameraTransaction::restore(size_t member, VkCommandBuffer command,
    VkPipelineBindPoint point, PFN_vkCmdBindDescriptorSets next) const {
    if (!next || member >= bindings.size() || !command ||
        (point != VK_PIPELINE_BIND_POINT_GRAPHICS && point != VK_PIPELINE_BIND_POINT_COMPUTE)) return false;
    const auto& b = bindings[member];
    next(command, point, b.pipeline_layout, b.set_index, 1, &b.original,
        static_cast<uint32_t>(b.original_offsets.size()), b.original_offsets.data());
    return true;
}
bool PreparedPrivateCameraTransaction::recorded(PrivateCameraRecordingOwner& owner, size_t member, VkCommandBuffer command) const {
    if (member >= bindings.size() || !owner.referenced(command, transaction,
        bindings[member].member == UINT32_MAX ? static_cast<uint32_t>(member) : bindings[member].member)) {
        owner.abandon(transaction);
        return false;
    }
    return true;
}

VkResult append_private_camera_member(PrivateCameraGpuDispatch api, PrivateCameraRecordingOwner& owner,
    uint64_t transaction, uint32_t member, const stereo::PreparedQuanticFrame& frame,
    const PrivateCameraDescriptorPlan& p, ValidateCameraSource validate, void* context,
    PreparedPrivateCameraTransaction& output) try {
    const auto fail = [&](VkResult result) { owner.abandon(transaction); return result; };
    const auto camera = owner.stream_camera(transaction);
    if (!api.valid() || !camera || member == UINT32_MAX || !validate || output.transaction || !output.bindings.empty() ||
        frame.identity.engine_frame != camera->engine_frame || frame.identity.camera_generation != camera->camera_generation ||
        frame.identity.pose_sequence != camera->pose.sequence || !p.source_set || !p.layout || !p.pipeline_layout ||
        !p.generation.descriptor || !p.generation.pool || !p.generation.buffer || !p.generation.allocation ||
        !p.generation.contents || !validate(context, p)) return fail(VK_ERROR_INITIALIZATION_FAILED);
    const auto& eye = frame.eyes[camera->eye];
    if (!p.viewport && p.pass_index >= eye.passes.size()) return fail(VK_ERROR_INITIALIZATION_FAILED);
    const auto& bytes = p.viewport ? eye.viewport : eye.passes[p.pass_index];
    if (!p.source_range || p.source_offset > p.source_buffer_size || p.source_range > p.source_buffer_size - p.source_offset ||
        p.source_range != bytes.size()) return fail(VK_ERROR_INITIALIZATION_FAILED);
    PreparedPrivateCameraTransaction prepared;
    prepared.transaction = transaction; prepared.bindings.resize(1);
    auto& binding = prepared.bindings.front();
    binding.member = member; binding.original = p.source_set; binding.pipeline_layout = p.pipeline_layout;
    binding.set_index = p.set_index; binding.generation = p.generation;
    binding.original_offsets.assign(p.dynamic_offsets.begin(), p.dynamic_offsets.end());
    auto batch = std::make_unique<PrivateCameraGpuBatch>(api);
    const auto result = batch->clone(p.source_set, p.layout, p.layout_bindings, p.initialized_elements,
        p.binding, p.array_element, p.dynamic_offsets, bytes, p.pool_flags, binding.descriptor);
    if (result != VK_SUCCESS) return fail(result);
    if (!validate(context, p) || !owner.append(transaction, member,
        p.viewport ? PrivateCameraRecordingOwner::MemberRoute::ViewportProducer : PrivateCameraRecordingOwner::MemberRoute::DirectPass,
        std::move(batch))) return fail(VK_ERROR_INITIALIZATION_FAILED);
    output = std::move(prepared);
    return VK_SUCCESS;
} catch (const std::bad_alloc&) { owner.abandon(transaction); return VK_ERROR_OUT_OF_HOST_MEMORY; }
catch (...) { owner.abandon(transaction); return VK_ERROR_INITIALIZATION_FAILED; }

PrivateCameraBindingScope::PrivateCameraBindingScope(const PreparedPrivateCameraTransaction& transaction,
    PrivateCameraRecordingOwner& owner, size_t member, CameraSourceGeneration generation,
    VkCommandBuffer command, VkPipelineBindPoint point, PFN_vkCmdBindDescriptorSets next)
    : m_transaction(transaction), m_owner(owner), m_member(member), m_command(command), m_point(point), m_next(next) {
    m_bound = transaction.bind(owner, member, generation, command, point, next);
}
PrivateCameraBindingScope::~PrivateCameraBindingScope() {
    if (!m_bound) return;
    const bool restored = m_transaction.restore(m_member, m_command, m_point, m_next);
    if (!restored || !m_recorded) m_owner.abandon(m_transaction.transaction);
}
bool PrivateCameraBindingScope::recorded() {
    if (!m_bound || m_recorded) return false;
    m_recorded = m_transaction.recorded(m_owner, m_member, m_command);
    return m_recorded;
}
} // namespace detroitvr
