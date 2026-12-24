#include "common/StereoCameraMath.hpp"

#include <algorithm>
#include <cmath>

#include <glm/gtc/quaternion.hpp>
#include <glm/gtc/type_ptr.hpp>
#include <glm/mat4x4.hpp>

namespace detroitvr::stereo {
namespace {

constexpr float kRigidTolerance = 0.03f;

glm::mat4 load_matrix(const Matrix4& matrix) noexcept {
    return glm::make_mat4(matrix.data());
}

Matrix4 store_matrix(const glm::mat4& matrix) noexcept {
    Matrix4 result{};
    const auto* values = glm::value_ptr(matrix);
    std::copy(values, values + result.size(), result.begin());
    return result;
}

bool finite_vector(const glm::vec3& value) noexcept {
    return std::isfinite(value.x) && std::isfinite(value.y) &&
        std::isfinite(value.z);
}

bool finite_glm_matrix(const glm::mat4& matrix) noexcept {
    const auto* values = glm::value_ptr(matrix);
    for (std::size_t index{}; index < 16; ++index) {
        if (!std::isfinite(values[index]) ||
            std::abs(values[index]) > 100000.0f) {
            return false;
        }
    }
    return true;
}

glm::vec3 map_openxr_vector(const Vector3& value) noexcept {
    return {value.x, value.y, -value.z};
}

glm::mat4 mapped_openxr_rotation(const Quaternion& orientation) noexcept {
    const glm::quat openxr{
        orientation.w,
        orientation.x,
        orientation.y,
        orientation.z,
    };
    const glm::mat4 basis{
        1.0f, 0.0f, 0.0f, 0.0f,
        0.0f, 1.0f, 0.0f, 0.0f,
        0.0f, 0.0f, -1.0f, 0.0f,
        0.0f, 0.0f, 0.0f, 1.0f,
    };
    return basis * glm::mat4_cast(glm::normalize(openxr)) * basis;
}

bool valid_fov(const FieldOfView& fov) noexcept {
    const auto left = std::tan(fov.angle_left);
    const auto right = std::tan(fov.angle_right);
    const auto down = std::tan(fov.angle_down);
    const auto up = std::tan(fov.angle_up);
    return std::isfinite(left) && std::isfinite(right) &&
        std::isfinite(down) && std::isfinite(up) &&
        right - left >= 0.1f && up - down >= 0.1f;
}

} // namespace

bool finite_matrix(const Matrix4& matrix) noexcept {
    return finite_glm_matrix(load_matrix(matrix));
}

bool rigid_view_matrix(const Matrix4& matrix) noexcept {
    const auto view = load_matrix(matrix);
    if (!finite_glm_matrix(view) ||
        std::abs(view[0][3]) > 0.001f ||
        std::abs(view[1][3]) > 0.001f ||
        std::abs(view[2][3]) > 0.001f ||
        std::abs(view[3][3] - 1.0f) > 0.001f) {
        return false;
    }

    const glm::vec3 right{view[0]};
    const glm::vec3 up{view[1]};
    const glm::vec3 forward{view[2]};
    return std::abs(glm::length(right) - 1.0f) < kRigidTolerance &&
        std::abs(glm::length(up) - 1.0f) < kRigidTolerance &&
        std::abs(glm::length(forward) - 1.0f) < kRigidTolerance &&
        std::abs(glm::dot(right, up)) < kRigidTolerance &&
        std::abs(glm::dot(right, forward)) < kRigidTolerance &&
        std::abs(glm::dot(up, forward)) < kRigidTolerance;
}

bool build_eye_local_pose(
    const EyePose& eye,
    const PatchSettings& settings,
    Matrix4& local_pose_output,
    std::array<float, 4>& fov_scale_bias) noexcept {
    if (!eye.orientation_valid ||
        !std::isfinite(settings.world_units_per_meter) ||
        !std::isfinite(settings.ipd_multiplier) ||
        !std::isfinite(settings.head_translation_scale) ||
        settings.world_units_per_meter <= 0.0f) {
        return false;
    }

    const auto quaternion_length = std::sqrt(
        eye.orientation.x * eye.orientation.x +
        eye.orientation.y * eye.orientation.y +
        eye.orientation.z * eye.orientation.z +
        eye.orientation.w * eye.orientation.w);
    if (!std::isfinite(quaternion_length) ||
        quaternion_length < 0.9f || quaternion_length > 1.1f) {
        return false;
    }

    glm::vec3 translation{};
    if (eye.position_valid) {
        const Vector3 scaled_head{
            eye.head_position.x * settings.world_units_per_meter *
                settings.head_translation_scale,
            eye.head_position.y * settings.world_units_per_meter *
                settings.head_translation_scale,
            eye.head_position.z * settings.world_units_per_meter *
                settings.head_translation_scale,
        };
        const Vector3 scaled_eye{
            eye.eye_offset.x * settings.world_units_per_meter *
                settings.ipd_multiplier,
            eye.eye_offset.y * settings.world_units_per_meter *
                settings.ipd_multiplier,
            eye.eye_offset.z * settings.world_units_per_meter *
                settings.ipd_multiplier,
        };
        translation =
            map_openxr_vector(scaled_head) + map_openxr_vector(scaled_eye);
    }
    if (!finite_vector(translation)) {
        return false;
    }

    auto local_pose = mapped_openxr_rotation(eye.orientation);
    local_pose[3] = glm::vec4{translation, 1.0f};

    if (settings.apply_fov) {
        if (!valid_fov(eye.fov)) {
            return false;
        }
        const auto left = std::tan(eye.fov.angle_left);
        const auto right = std::tan(eye.fov.angle_right);
        const auto down = std::tan(eye.fov.angle_down);
        const auto up = std::tan(eye.fov.angle_up);
        fov_scale_bias = {
            2.0f / (right - left),
            2.0f / (up - down),
            (right + left) / (right - left),
            (up + down) / (up - down),
        };
    } else {
        fov_scale_bias = {};
    }
    local_pose_output = store_matrix(local_pose);
    return finite_matrix(local_pose_output);
}

bool patch_camera(
    const Matrix4& authored_view_projection,
    const Matrix4& authored_view,
    const EyePose& eye,
    const PatchSettings& settings,
    PatchedCamera& output) noexcept {
    if (!rigid_view_matrix(authored_view) ||
        !finite_matrix(authored_view_projection)) {
        return false;
    }

    Matrix4 local_pose_data{};
    std::array<float, 4> fov_scale_bias{};
    if (!build_eye_local_pose(
            eye, settings, local_pose_data, fov_scale_bias)) {
        return false;
    }

    const auto authored_vp = load_matrix(authored_view_projection);
    const auto authored_v = load_matrix(authored_view);
    const auto authored_camera_to_world = glm::inverse(authored_v);
    auto projection = authored_vp * authored_camera_to_world;
    const auto adjusted_camera_to_world =
        authored_camera_to_world * load_matrix(local_pose_data);
    const auto adjusted_view = glm::inverse(adjusted_camera_to_world);

    if (settings.apply_fov) {
        projection[0][0] = fov_scale_bias[0];
        projection[1][1] = fov_scale_bias[1];
        projection[2][0] = fov_scale_bias[2];
        projection[2][1] = fov_scale_bias[3];
    }

    const auto adjusted_vp = projection * adjusted_view;
    if (!finite_glm_matrix(adjusted_view) ||
        !finite_glm_matrix(adjusted_vp)) {
        return false;
    }
    output.view = store_matrix(adjusted_view);
    output.view_projection = store_matrix(adjusted_vp);
    output.projection = store_matrix(projection);
    return rigid_view_matrix(output.view);
}

} // namespace detroitvr::stereo
