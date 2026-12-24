#include "PrivateCameraFamily.hpp"

#include <algorithm>
#include <cmath>
#include <glm/gtc/type_ptr.hpp>
#include <glm/mat4x4.hpp>

namespace detroitvr::stereo {
namespace {

glm::mat4 load(const Matrix4& value) noexcept {
    return glm::make_mat4(value.data());
}

Matrix4 save(const glm::mat4& value) noexcept {
    Matrix4 result{};
    std::copy_n(glm::value_ptr(value), result.size(), result.begin());
    return result;
}

bool close(const glm::mat4& a, const glm::mat4& b) noexcept {
    for (int c{}; c < 4; ++c) {
        for (int r{}; r < 4; ++r) {
            if (!std::isfinite(a[c][r]) || !std::isfinite(b[c][r]) ||
                std::abs(a[c][r] - b[c][r]) >
                    0.001f * std::max({1.0f, std::abs(a[c][r]), std::abs(b[c][r])})) {
                return false;
            }
        }
    }
    return true;
}

bool proper_pose(const Matrix4& matrix) noexcept {
    return rigid_view_matrix(matrix) &&
        std::abs(glm::determinant(load(matrix)) - 1.0f) < 0.03f;
}

bool perspective(const Matrix4& matrix) noexcept {
    const auto p = load(matrix);
    return finite_matrix(matrix) &&
        std::abs(std::abs(p[2][3]) - 1.0f) < 0.0001f &&
        std::abs(p[3][3]) < 0.0001f &&
        std::abs(p[0][3]) < 0.0001f && std::abs(p[1][3]) < 0.0001f &&
        std::abs(p[0][1]) < 0.0001f && std::abs(p[1][0]) < 0.0001f &&
        std::abs(p[3][0]) < 0.0001f && std::abs(p[3][1]) < 0.0001f &&
        std::abs(p[0][0]) > 0.0001f && std::abs(p[1][1]) > 0.0001f &&
        std::abs(glm::determinant(p)) > 0.0000001f;
}

bool eye_projection(const Matrix4& source, const FieldOfView& fov, Matrix4& result) noexcept {
    constexpr float half_pi = 1.57079632679f;
    const std::array angles{fov.angle_left, fov.angle_right, fov.angle_down, fov.angle_up};
    for (const auto angle : angles) {
        if (!std::isfinite(angle) || std::abs(angle) >= half_pi - 0.001f) {
            return false;
        }
    }
    const auto l = std::tan(fov.angle_left);
    const auto r = std::tan(fov.angle_right);
    const auto d = std::tan(fov.angle_down);
    const auto u = std::tan(fov.angle_up);
    if (r - l < 0.01f || u - d < 0.01f) {
        return false;
    }
    auto p = load(source);
    const auto x_sign = std::copysign(1.0f, p[0][0]);
    const auto y_sign = std::copysign(1.0f, p[1][1]);
    const auto w_sign = std::copysign(1.0f, p[2][3]);
    p[0][0] = x_sign * 2.0f / (r - l);
    p[1][1] = y_sign * 2.0f / (u - d);
    // Off-axis bias depends on clip W's sign, not the graphics API name.
    // Preserve Detroit's Y orientation and depth/oblique clipping terms.
    p[2][0] = -w_sign * x_sign * (r + l) / (r - l);
    p[2][1] = -w_sign * y_sign * (u + d) / (u - d);
    result = save(p);
    return perspective(result);
}

glm::mat4 jitter_projection(glm::mat4 p, const std::array<float, 2>& jitter) noexcept {
    for (int c{}; c < 4; ++c) {
        p[c][0] += jitter[0] * p[c][3];
        p[c][1] += jitter[1] * p[c][3];
    }
    return p;
}

} // namespace

bool prepare_private_camera_family(
    const AuthoredCamera& authored,
    const std::array<Matrix4, 2>& local_eye_poses,
    const std::array<FieldOfView, 2>& fovs,
    PrivateCameraFamily& output,
    CameraProjectionPolicy projection_policy) noexcept {
    if ((projection_policy != CameraProjectionPolicy::RuntimeFov &&
            projection_policy != CameraProjectionPolicy::PreserveAuthored) ||
        !proper_pose(authored.view) || !perspective(authored.projection) ||
        !std::isfinite(authored.jitter_ndc[0]) || !std::isfinite(authored.jitter_ndc[1]) ||
        std::abs(authored.jitter_ndc[0]) > 0.1f || std::abs(authored.jitter_ndc[1]) > 0.1f) {
        return false;
    }
    PrivateCameraFamily candidate{};
    candidate.authored = authored;
    const auto v = load(authored.view);
    const auto p = jitter_projection(load(authored.projection), authored.jitter_ndc);
    candidate.authored_jittered_projection = save(p);
    const auto inverse_v = glm::inverse(v);
    const auto inverse_vp = glm::inverse(p * v);
    for (std::size_t index{}; index < candidate.eyes.size(); ++index) {
        if (!proper_pose(local_eye_poses[index])) {
            return false;
        }
        auto& eye = candidate.eyes[index];
        if (projection_policy == CameraProjectionPolicy::PreserveAuthored) {
            eye.unjittered_projection = authored.projection;
        } else {
            if (!eye_projection(authored.projection, fovs[index], eye.unjittered_projection)) {
                return false;
            }
        }
        eye.projection = save(jitter_projection(load(eye.unjittered_projection), authored.jitter_ndc));
        const auto pose = load(local_eye_poses[index]);
        const auto eye_v = glm::inverse(pose) * v;
        const auto eye_vp = load(eye.projection) * eye_v;
        eye.view = save(eye_v);
        eye.inverse_view = save(inverse_v * pose);
        eye.view_projection = save(eye_vp);
        eye.unjittered_view_projection = save(load(eye.unjittered_projection) * eye_v);
        eye.inverse_view_projection = save(glm::inverse(eye_vp));
        eye.view_delta = save(glm::inverse(pose));
        eye.inverse_view_delta = local_eye_poses[index];
        eye.clip_delta = save(eye_vp * inverse_vp);
        if (!proper_pose(eye.view) || !finite_matrix(eye.clip_delta) ||
            !finite_matrix(eye.inverse_view_projection) ||
            !close(eye_vp * load(eye.inverse_view_projection), glm::mat4{1.0f})) {
            return false;
        }
    }
    output = candidate;
    return true;
}

bool retarget_generated_current_matrices(
    const PrivateCameraFamily& family,
    std::size_t eye_index,
    const GeneratedCurrentMatrices& source,
    GeneratedCurrentMatrices& output) noexcept {
    if (eye_index >= family.eyes.size() || !perspective(family.authored.projection) ||
        !finite_matrix(source.model_view_projection) || !finite_matrix(source.model_view) ||
        !finite_matrix(source.inverse_model_view)) {
        return false;
    }
    const auto mv = load(source.model_view);
    const auto inverse_mv = load(source.inverse_model_view);
    const auto mvp = load(source.model_view_projection);
    if (!close(load(family.authored_jittered_projection) * mv, mvp) ||
        !close(mv * inverse_mv, glm::mat4{1.0f})) {
        return false;
    }
    const auto& eye = family.eyes[eye_index];
    if (!perspective(eye.projection) || !proper_pose(eye.view_delta) ||
        !proper_pose(eye.inverse_view_delta)) {
        return false;
    }
    GeneratedCurrentMatrices candidate{
        save(load(eye.clip_delta) * mvp),
        save(load(eye.view_delta) * mv),
        save(inverse_mv * load(eye.inverse_view_delta)),
    };
    if (!finite_matrix(candidate.model_view_projection) ||
        !finite_matrix(candidate.model_view) || !finite_matrix(candidate.inverse_model_view) ||
        !close(load(candidate.model_view) * load(candidate.inverse_model_view), glm::mat4{1.0f}) ||
        !close(load(eye.projection) * load(candidate.model_view), load(candidate.model_view_projection))) {
        return false;
    }
    output = candidate;
    return true;
}

} // namespace detroitvr::stereo
