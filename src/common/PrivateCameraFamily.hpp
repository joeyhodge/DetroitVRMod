#pragma once

#include "StereoCameraMath.hpp"

#include <array>

namespace detroitvr::stereo {

// Value-only preparation. No hooks, engine writes, GPU resource ownership, or
// stereo-ready signal lives here. The caller must prove those independently.
struct AuthoredCamera {
    Matrix4 view{};
    // Unjittered projection; jitter is an explicit clip-XY / clip-W offset.
    Matrix4 projection{};
    std::array<float, 2> jitter_ndc{};
};

struct PrivateEyeCamera {
    Matrix4 view{};
    Matrix4 inverse_view{};
    Matrix4 projection{};
    Matrix4 unjittered_projection{};
    Matrix4 view_projection{};
    Matrix4 unjittered_view_projection{};
    Matrix4 inverse_view_projection{};
    Matrix4 view_delta{};
    Matrix4 inverse_view_delta{};
    Matrix4 clip_delta{};
};

struct PrivateCameraFamily {
    AuthoredCamera authored{};
    Matrix4 authored_jittered_projection{};
    std::array<PrivateEyeCamera, 2> eyes{};
};

struct GeneratedCurrentMatrices {
    Matrix4 model_view_projection{};
    Matrix4 model_view{};
    Matrix4 inverse_model_view{};
};

enum class CameraProjectionPolicy {
    RuntimeFov,
    PreserveAuthored,
};

// Poses are already mapped into the authored camera's coordinate basis and
// scale. Both eyes must come from the same xrLocateViews result. No toe-in.
// All-or-nothing: a failed preparation leaves output untouched.
bool prepare_private_camera_family(
    const AuthoredCamera& authored,
    const std::array<Matrix4, 2>& local_eye_poses,
    const std::array<FieldOfView, 2>& fovs,
    PrivateCameraFamily& output,
    CameraProjectionPolicy projection_policy = CameraProjectionPolicy::RuntimeFov) noexcept;

// Applies the SAME change of camera as the S_PASS world-position route.
// Does not touch model, skinning, previous-frame matrices, or source storage.
// Numeric consistency is necessary, but cannot prove pass/camera ownership.
bool retarget_generated_current_matrices(
    const PrivateCameraFamily& family,
    std::size_t eye,
    const GeneratedCurrentMatrices& source,
    GeneratedCurrentMatrices& output) noexcept;

} // namespace detroitvr::stereo
