#pragma once

#include <array>
#include <cstdint>

namespace detroitvr::stereo {

using Matrix4 = std::array<float, 16>;

struct Quaternion {
    float x{};
    float y{};
    float z{};
    float w{1.0f};
};

struct Vector3 {
    float x{};
    float y{};
    float z{};
};

struct FieldOfView {
    float angle_left{};
    float angle_right{};
    float angle_down{};
    float angle_up{};
};

struct EyePose {
    Quaternion orientation{};
    Vector3 head_position{};
    Vector3 eye_offset{};
    FieldOfView fov{};
    bool orientation_valid{};
    bool position_valid{};
};

struct PatchSettings {
    float world_units_per_meter{1.0f};
    float ipd_multiplier{1.0f};
    float head_translation_scale{1.0f};
    bool apply_fov{true};
};

struct PatchedCamera {
    Matrix4 view_projection{};
    Matrix4 view{};
    Matrix4 projection{};
};

bool finite_matrix(const Matrix4& matrix) noexcept;
bool rigid_view_matrix(const Matrix4& matrix) noexcept;
bool build_eye_local_pose(
    const EyePose& eye,
    const PatchSettings& settings,
    Matrix4& local_pose,
    std::array<float, 4>& fov_scale_bias) noexcept;

// Detroit's captured matrices are column-major and follow VP = P * V.
bool patch_camera(
    const Matrix4& authored_view_projection,
    const Matrix4& authored_view,
    const EyePose& eye,
    const PatchSettings& settings,
    PatchedCamera& output) noexcept;

} // namespace detroitvr::stereo
