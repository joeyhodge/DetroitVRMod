#include "common/PrivateCameraFamily.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <limits>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/type_ptr.hpp>

using namespace detroitvr::stereo;

namespace {

void require(bool condition, const char* message) {
    if (!condition) {
        std::cerr << "FAILED: " << message << '\n';
        std::exit(EXIT_FAILURE);
    }
}

Matrix4 save(const glm::mat4& value) {
    Matrix4 result{};
    std::memcpy(result.data(), glm::value_ptr(value), sizeof(result));
    return result;
}

glm::mat4 load(const Matrix4& value) {
    return glm::make_mat4(value.data());
}

bool near(float a, float b) {
    return std::isfinite(a) && std::isfinite(b) &&
        std::abs(a - b) < 0.003f * std::max({1.0f, std::abs(a), std::abs(b)});
}

void equal(const glm::vec4& a, const glm::vec4& b, const char* message) {
    for (int i{}; i < 4; ++i) {
        require(near(a[i], b[i]), message);
    }
}

glm::mat4 projection(float w_sign, float y_sign) {
    glm::mat4 p{0.0f};
    p[0][0] = 1.5f;
    p[1][1] = y_sign * 1.8f;
    p[2][0] = 0.12f;
    p[2][1] = -0.07f;
    p[2][3] = w_sign;
    p[3][2] = 0.1f; // Infinite reversed Z.
    return p;
}

const FieldOfView symmetric{-0.785398163f, 0.785398163f, -0.785398163f, 0.785398163f};

} // namespace

int main() {
    const auto identity = save(glm::mat4{1.0f});
    const std::array<FieldOfView, 2> asymmetric{{
        {-0.95f, 0.71f, -0.69f, 0.83f},
        {-0.71f, 0.95f, -0.72f, 0.80f},
    }};
    for (const auto w_sign : {-1.0f, 1.0f}) {
        for (const auto y_sign : {-1.0f, 1.0f}) {
            const auto p = projection(w_sign, y_sign);
            const auto camera = glm::translate(glm::mat4{1.0f}, {12.5f, 1.67f, -5.1f}) *
                glm::rotate(glm::mat4{1.0f}, 0.47f, {0.0f, 1.0f, 0.0f});
            AuthoredCamera authored{save(glm::inverse(camera)), save(p)};
            const auto original_authored = authored;
            const auto head = glm::translate(glm::mat4{1.0f}, {0.12f, 0.07f, -0.14f}) *
                glm::rotate(glm::mat4{1.0f}, 0.18f, {0.0f, 1.0f, 0.0f});
            std::array<Matrix4, 2> poses{
                save(head * glm::translate(glm::mat4{1.0f}, {-0.032f, 0.0f, 0.0f})),
                save(head * glm::translate(glm::mat4{1.0f}, {0.032f, 0.0f, 0.0f})),
            };
            const auto original_poses = poses;
            PrivateCameraFamily family{};
            require(prepare_private_camera_family(authored, poses, asymmetric, family),
                    "valid two-eye family prepares");
            require(std::memcmp(&authored, &original_authored, sizeof(authored)) == 0 && poses == original_poses,
                    "authored camera and input poses remain untouched");
            for (std::size_t eye{}; eye < 2; ++eye) {
                const auto ep = load(family.eyes[eye].projection);
                const auto& fov = asymmetric[eye];
                const auto lower = ep * glm::vec4{std::tan(fov.angle_left) * 3.0f,
                    std::tan(fov.angle_down) * 3.0f, w_sign * 3.0f, 1.0f};
                const auto upper = ep * glm::vec4{std::tan(fov.angle_right) * 3.0f,
                    std::tan(fov.angle_up) * 3.0f, w_sign * 3.0f, 1.0f};
                require(near(lower.x / lower.w, -1.0f) && near(upper.x / upper.w, 1.0f),
                        "asymmetric horizontal FOV maps both edges, for either clip-W sign");
                require(near(lower.y / lower.w, -y_sign) && near(upper.y / upper.w, y_sign),
                        "Vulkan Y orientation is preserved");
                for (int c{}; c < 4; ++c) {
                    require(ep[c][2] == p[c][2] && ep[c][3] == p[c][3],
                            "depth and clip-W rows are unchanged");
                }
                const auto vp = load(family.eyes[eye].view_projection);
                const auto inverse_vp = load(family.eyes[eye].inverse_view_projection);
                for (int instance{}; instance < 31; ++instance) {
                    const auto model = glm::translate(glm::mat4{1.0f},
                        {0.13f * instance, 0.05f * instance, 0.27f * instance}) *
                        glm::rotate(glm::mat4{1.0f}, instance * 0.08f, {0.0f, 1.0f, 0.0f}) *
                        glm::scale(glm::mat4{1.0f}, {0.4f + instance * 0.02f, 1.3f, 0.8f});
                    const auto mv = load(authored.view) * model;
                    GeneratedCurrentMatrices source{save(p * mv), save(mv), save(glm::inverse(mv))};
                    const auto original = source;
                    GeneratedCurrentMatrices adjusted{};
                    require(retarget_generated_current_matrices(family, eye, source, adjusted),
                            "coherent generated object matrices retarget");
                    require(std::memcmp(&original, &source, sizeof(source)) == 0,
                            "generated source and model/skinning storage are not written");
                    const auto local_position = glm::vec4{0.2f, 0.7f, 2.4f, 1.0f};
                    const auto world_position = model * local_position;
                    const auto generated_clip = load(adjusted.model_view_projection) * local_position;
                    const auto pass_clip = vp * world_position;
                    equal(generated_clip, pass_clip,
                          "generated-MVP and S_PASS world-position routes must agree");
                    equal(inverse_vp * pass_clip, world_position,
                          "deferred inverse-VP reconstructs the same world position");
                    equal(load(adjusted.inverse_model_view) * load(adjusted.model_view) * local_position,
                          local_position, "normal/deferred model-view inverse is coherent");
                }
            }
        }
    }

    AuthoredCamera authored{identity, save(projection(1.0f, 1.0f))};
    const std::array<Matrix4, 2> poses{
        save(glm::translate(glm::mat4{1.0f}, {-0.032f, 0.0f, 0.0f})),
        save(glm::translate(glm::mat4{1.0f}, {0.032f, 0.0f, 0.0f})),
    };
    PrivateCameraFamily family{};
    require(prepare_private_camera_family(authored, poses, {symmetric, symmetric}, family), "stereo pair prepares");
    float disparity[2]{};
    for (int depth{}; depth < 2; ++depth) {
        const auto point = glm::vec4{0.0f, 0.0f, 2.0f + 2.0f * depth, 1.0f};
        const auto left = load(family.eyes[0].view_projection) * point;
        const auto right = load(family.eyes[1].view_projection) * point;
        disparity[depth] = left.x / left.w - right.x / right.w;
    }
    require(disparity[0] > 0.0f && near(disparity[0], disparity[1] * 2.0f),
            "parallax varies with depth; not a constant 2D image shift");

    const auto saved_family = family;
    auto invalid_poses = poses;
    invalid_poses[1][0] = std::numeric_limits<float>::quiet_NaN();
    require(!prepare_private_camera_family(authored, invalid_poses, {symmetric, symmetric}, family),
            "invalid right eye rejects the entire pair");
    require(std::memcmp(&family, &saved_family, sizeof(family)) == 0, "failed pair is not partially published");
    auto bad_fov = symmetric;
    bad_fov.angle_left = 3.14159f;
    require(!prepare_private_camera_family(authored, poses, {bad_fov, symmetric}, family),
            "periodic tan cannot make an invalid angle valid");
    auto reflected = poses;
    reflected[0][0] = -1.0f;
    require(!prepare_private_camera_family(authored, reflected, {symmetric, symmetric}, family),
            "reflections are not head poses");
    auto orthographic = authored;
    orthographic.projection = identity;
    require(!prepare_private_camera_family(orthographic, poses, {symmetric, symmetric}, family),
            "UI/orthographic projection cannot enter the private stereo family");

    GeneratedCurrentMatrices source{authored.projection, identity, identity}, output{};
    require(retarget_generated_current_matrices(family, 0, source, output), "valid source retargets");
    const auto saved_output = output;
    source.model_view_projection[0] *= 1.2f;
    require(!retarget_generated_current_matrices(family, 0, source, output),
            "incompatible projection family is rejected");
    require(std::memcmp(&output, &saved_output, sizeof(output)) == 0, "rejection leaves output unchanged");
    require(!retarget_generated_current_matrices(family, 2, source, output), "invalid eye rejected");

    authored.jitter_ndc = {0.001f, -0.002f};
    require(prepare_private_camera_family(authored, poses, {symmetric, symmetric}, family),
            "explicit per-frame jitter prepares separately from the eye FOV");
    const glm::vec4 point{0.2f, -0.1f, 2.0f, 1.0f};
    for (const auto& eye : family.eyes) {
        const auto a = load(eye.view_projection) * point;
        const auto b = load(eye.unjittered_view_projection) * point;
        require(std::abs(a.x / a.w - b.x / b.w - authored.jitter_ndc[0]) < 0.000001f &&
                std::abs(a.y / a.w - b.y / b.w - authored.jitter_ndc[1]) < 0.000001f,
                "jitter stays the same NDC offset in both eye projections");
    }
    source = {family.authored_jittered_projection, identity, identity};
    require(retarget_generated_current_matrices(family, 0, source, output), "jittered source retargets");
    equal(load(output.model_view_projection) * point, load(family.eyes[0].view_projection) * point,
          "generated and S_PASS routes agree with jitter as well");
    authored.jitter_ndc[1] = std::numeric_limits<float>::infinity();
    require(!prepare_private_camera_family(authored, poses, {symmetric, symmetric}, family),
            "invalid jitter cannot poison the family");
    std::cout << "Private camera algebra passes; this is NOT live stereo or replay proof.\n";
}
