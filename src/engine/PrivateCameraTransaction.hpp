#pragma once

#include "PrivateCameraRecordingOwner.hpp"
#include "common/QuanticCameraBlocks.hpp"

namespace detroitvr {

// These generations come from the renderer adapter's lifetime registry, not
// capture UIDs. It must hold the game's descriptor/source synchronization while
// validating and preparing the complete plan. Mapped GPU-written memory is NOT
// an acceptable CPU snapshot, even when it happens to look like a view matrix.
struct CameraSourceGeneration {
    uint64_t descriptor{}, pool{}, buffer{}, allocation{}, contents{};
    bool operator==(const CameraSourceGeneration&) const = default;
};

struct PrivateCameraDescriptorPlan {
    CameraSourceGeneration generation{};
    // The verified effective source descriptor interval, including its dynamic
    // offset. Snapshot the ENTIRE interval, not only the 1728-byte camera prefix:
    // later S_PASS fields still belong to the original shader's resource.
    VkDeviceSize source_buffer_size{}, source_offset{}, source_range{};
    VkDescriptorSet source_set{};
    VkDescriptorSetLayout layout{};
    VkPipelineLayout pipeline_layout{};
    uint32_t set_index{};
    uint32_t binding{};
    uint32_t array_element{};
    bool viewport{};
    size_t pass_index{};
    VkDescriptorPoolCreateFlags pool_flags{};
    std::span<const VkDescriptorSetLayoutBinding> layout_bindings;
    std::span<const CameraDescriptorElements> initialized_elements;
    std::span<const uint32_t> dynamic_offsets;
};

struct PrivateCameraBinding {
    CameraSourceGeneration generation{};
    VkDescriptorSet original{};
    VkPipelineLayout pipeline_layout{};
    uint32_t set_index{};
    PrivateCameraDescriptor descriptor{};
    std::vector<uint32_t> original_offsets;
    uint32_t member{UINT32_MAX}; // streaming member identity, independent of vector position
};

struct PreparedPrivateCameraTransaction {
    uint64_t transaction{};
    std::vector<PrivateCameraBinding> bindings;

    // Called at the original draw/dispatch recording point. Caller restores
    // immediately AFTER that original command, including early-return paths.
    bool bind(PrivateCameraRecordingOwner& owner, size_t member,
        CameraSourceGeneration current_generation, VkCommandBuffer command,
        VkPipelineBindPoint bind_point, PFN_vkCmdBindDescriptorSets next) const;
    bool restore(size_t member, VkCommandBuffer command, VkPipelineBindPoint bind_point,
        PFN_vkCmdBindDescriptorSets next) const;
    // Only AFTER issuing the original draw/dispatch. Binding by itself is not
    // proof that a world command consumed the private descriptor.
    bool recorded(PrivateCameraRecordingOwner& owner, size_t member, VkCommandBuffer command) const;
};

// Scope exactly one original draw/dispatch. Unwinding/early return restores
// all original offsets and abandons the incomplete frame, while the recording
// owner still retains the descriptor until command reset AND GPU retirement.
class PrivateCameraBindingScope {
public:
    PrivateCameraBindingScope(const PreparedPrivateCameraTransaction& transaction,
        PrivateCameraRecordingOwner& owner, size_t member, CameraSourceGeneration generation,
        VkCommandBuffer command, VkPipelineBindPoint point, PFN_vkCmdBindDescriptorSets next);
    ~PrivateCameraBindingScope();
    PrivateCameraBindingScope(const PrivateCameraBindingScope&) = delete;
    PrivateCameraBindingScope& operator=(const PrivateCameraBindingScope&) = delete;
    explicit operator bool() const { return m_bound; }
    bool recorded();

private:
    const PreparedPrivateCameraTransaction& m_transaction;
    PrivateCameraRecordingOwner& m_owner;
    size_t m_member{};
    VkCommandBuffer m_command{};
    VkPipelineBindPoint m_point{};
    PFN_vkCmdBindDescriptorSets m_next{};
    bool m_bound{}, m_recorded{};
};

// Connects the actual atomic HMD sample to BOTH Quantic camera routes. The
// supplied basis is an explicit orthogonal OpenXR-camera -> game-camera map,
// not the legacy bridge's hardcoded Z reflection. Caller proves this basis and
// world scale for this executable. History policy is explicit (frozen replay
// is not valid live temporal history). Tail/frustum ownership remains caller's.
stereo::CameraBlockResult prepare_private_camera_from_pose(
    const CameraRenderPose& pose, const stereo::Matrix4& camera_basis,
    float world_units_per_meter, uint64_t engine_frame, uint64_t camera_generation,
    std::span<const std::byte> viewport, std::span<const uint32_t> records,
    std::span<const std::span<const std::byte>> passes,
    stereo::CameraProjectionPolicy projection, stereo::CameraHistoryPolicy history,
    const std::array<stereo::PrivateEyeCamera, 2>* previous_eyes,
    stereo::PreparedQuanticFrame& output, std::array<XrFovf, 2>& rendered_fovs,
    std::span<const stereo::QuanticProjectionBranch> viewport_branches = {},
    std::span<const stereo::QuanticProjectionBranch> pass_branches = {});

// Viewport-only streaming preparation from the verified native packet's
// authored camera; no future S_PASS is fabricated or required. This cannot
// admit a scene image: the recording owner still requires all later passes.
stereo::CameraBlockResult prepare_private_camera_viewport_from_pose(
    const CameraRenderPose& pose, const stereo::Matrix4& basis, float scale,
    uint64_t frame, uint64_t generation, const stereo::AuthoredCamera& authored,
    std::span<const std::byte> viewport, std::span<const uint32_t> records,
    std::span<const stereo::QuanticProjectionBranch> branches,
    stereo::CameraProjectionPolicy projection, stereo::CameraHistoryPolicy history,
    const std::array<stereo::PrivateEyeCamera, 2>* previous,
    stereo::PreparedQuanticFrame& output, std::array<XrFovf, 2>& rendered_fovs);

// Allocates EVERY clone before publishing a transaction. Failure leaves
// output/owner untouched and destroys unsubmitted resources, never originals.
// validate must independently check descriptor/pool/buffer/allocation/content
// generations; returning true is not itself a main-camera ownership proof.
using ValidateCameraSource = bool (*)(void*, const PrivateCameraDescriptorPlan&);
VkResult prepare_private_camera_transaction(PrivateCameraGpuDispatch api,
    PrivateCameraRecordingOwner& owner, const stereo::PreparedQuanticFrame& frame,
    CameraRenderReceipt receipt, std::span<const PrivateCameraDescriptorPlan> plans,
    ValidateCameraSource validate, void* context, PreparedPrivateCameraTransaction& output);

// Append one immutable member at its original recording boundary. A viewport
// frame may have no pass snapshots yet; later passes need the SAME latched
// engine/camera/pose identity. The owner's final seal still requires both routes.
VkResult append_private_camera_member(PrivateCameraGpuDispatch api, PrivateCameraRecordingOwner& owner,
    uint64_t transaction, uint32_t member, const stereo::PreparedQuanticFrame& frame,
    const PrivateCameraDescriptorPlan& plan, ValidateCameraSource validate, void* context,
    PreparedPrivateCameraTransaction& output);

} // namespace detroitvr
