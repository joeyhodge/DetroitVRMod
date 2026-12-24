#pragma once

#include "PrivateCameraFamily.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace detroitvr::stereo {

// Shader 597's MONO input, not the 512-byte stereo output or model/skin data.
inline constexpr std::size_t kQuanticViewportStride = 400;
inline constexpr std::size_t kQuanticPassCameraPrefix = 1728;

enum class CameraBlockResult {
    Prepared,
    InvalidExtent,
    WrongCamera,
    InvalidLayoutOrMatrices,
    InvalidPose,
    MissingHistory,
};

enum class CameraHistoryPolicy {
    // Offline replay only: temporal images/model history belong to the capture.
    PreserveCaptured,
    // The caller must also provide corresponding per-eye temporal/model data.
    SuppliedEyeHistory,
    // Explicit current-only frame. No previous-camera matrices are borrowed.
    // The caller must also reset the GPU temporal pass before issuing an eye.
    ResetToCurrent,
};

enum class QuanticProjectionBranch { Unjittered, Jittered };

struct QuanticCameraRequest {
    Matrix4 reference_view{};
    Matrix4 local_eye_pose{};
    FieldOfView fov{};
    CameraProjectionPolicy projection{CameraProjectionPolicy::PreserveAuthored};
    CameraHistoryPolicy history{CameraHistoryPolicy::PreserveCaptured};
    const PrivateEyeCamera* previous_eye{};
    // Required for RuntimeFov viewport changes: its source projection must
    // match this associated S_PASS's jittered or unjittered projection.
    const AuthoredCamera* viewport_projection_reference{};
    // Supply the ORIGINAL producer branch for live history. Zero current
    // jitter cannot reveal whether previous-frame jitter must be used.
    std::optional<QuanticProjectionBranch> pass_projection{};
    std::span<const QuanticProjectionBranch> viewport_branches{};
};

// Exact column-major float32 ABI, using memcpy rather than aliasing casted game
// memory. Source is never modified. The caller proves descriptor/submit/main-
// camera ownership independently; a numeric match is NOT that proof.
CameraBlockResult decode_quantic_pass_camera(
    std::span<const std::byte> source, AuthoredCamera& output) noexcept;

// Only first-eye current fields are transformed. Inactive second-eye bytes
// (including captured NaNs), padding and the rest of S_PASS are preserved.
CameraBlockResult prepare_quantic_pass(
    std::span<const std::byte> source, const QuanticCameraRequest& request,
    std::vector<std::byte>& output);

// Explicit record indices supplied by the verified camera owner. Never scan
// and mutate "every perspective record" (which includes shadow cameras).
CameraBlockResult prepare_quantic_viewports(
    std::span<const std::byte> source, std::span<const uint32_t> records,
    const QuanticCameraRequest& request, std::vector<std::byte>& output);

struct QuanticCameraFrameIdentity {
    uint64_t engine_frame{};
    uint64_t camera_generation{};
    uint64_t pose_sequence{};
    bool operator==(const QuanticCameraFrameIdentity&) const = default;
};

struct PreparedQuanticEye {
    std::vector<std::byte> viewport{};
    std::vector<std::vector<std::byte>> passes{};
};

struct PreparedQuanticFrame {
    QuanticCameraFrameIdentity identity{};
    std::array<PreparedQuanticEye, 2> eyes{};
};

// Transactional preparation: no partial viewport-only or S_PASS-only result.
// These identities are caller-supplied correlation tokens, not self-certified
// engine ownership. They must survive GPU submission and image association.
CameraBlockResult prepare_quantic_frame(
    QuanticCameraFrameIdentity identity, std::span<const std::byte> viewport,
    std::span<const uint32_t> records,
    std::span<const std::span<const std::byte>> passes,
    const std::array<QuanticCameraRequest, 2>& requests, PreparedQuanticFrame& output,
    std::span<const QuanticProjectionBranch> pass_branches = {});

} // namespace detroitvr::stereo
