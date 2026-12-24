#include "common/QuanticCameraBlocks.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/type_ptr.hpp>

using namespace detroitvr::stereo;

namespace {
void require(bool value, const char* message) {
    if (!value) { std::cerr << "FAILED: " << message << '\n'; std::exit(1); }
}
Matrix4 save(const glm::mat4& value) {
    Matrix4 result{};
    std::memcpy(result.data(), glm::value_ptr(value), 64);
    return result;
}
glm::mat4 get(std::span<const std::byte> bytes, std::size_t at) {
    Matrix4 m{};
    std::memcpy(m.data(), bytes.data() + at, 64);
    return glm::make_mat4(m.data());
}
void put(std::span<std::byte> bytes, std::size_t at, const glm::mat4& m) {
    std::memcpy(bytes.data() + at, glm::value_ptr(m), 64);
}
bool near(const glm::mat4& a, const glm::mat4& b) {
    for (int c{}; c < 4; ++c) for (int r{}; r < 4; ++r)
        if (!std::isfinite(a[c][r]) || !std::isfinite(b[c][r]) || std::abs(a[c][r] - b[c][r]) > 0.0003f) return false;
    return true;
}
}

int main() {
    const auto v = glm::inverse(glm::translate(glm::mat4{1}, {11.7f, 1.5f, 0.5f}) *
        glm::rotate(glm::mat4{1}, 0.4f, glm::vec3{0, 1, 0}));
    glm::mat4 p{0};
    p[0][0] = 1.428f; p[1][1] = 2.539f; p[2][3] = -1; p[3][2] = 0.1f;
    auto jp = p;
    jp[2][0] = -0.0004f; jp[2][1] = -0.0007f;
    std::vector<std::byte> pass(4096, std::byte{0xCD});
    for (const auto [at, value] : std::array<std::pair<std::size_t, glm::mat4>, 9>{{
        {0, jp * v}, {64, p * v}, {128, v}, {192, glm::inverse(v)}, {256, jp},
        {448, glm::mat4{0}}, {1280, jp}, {1408, p}, {1536, glm::inverse(jp * v)}}}) put(pass, at, value);
    const auto iv = glm::inverse(v);
    const glm::vec4 direction{glm::vec3{iv[2]}, 0}, position{iv[3]};
    std::memcpy(pass.data() + 1664, glm::value_ptr(direction), 16);
    std::memcpy(pass.data() + 1696, glm::value_ptr(position), 16);
    const float nan = std::numeric_limits<float>::quiet_NaN();
    for (int i{}; i < 4; ++i) std::memcpy(pass.data() + 1680 + i * 4, &nan, 4);
    std::vector<std::byte> viewport(47 * 400, std::byte{0xCD});
    for (const auto at : {0U, 400U}) {
        put(viewport, at, jp * v); put(viewport, at + 256, v); put(viewport, at + 320, glm::mat4{0});
    }
    // Deliberately same camera position with an orthographic projection.
    put(viewport, 40 * 400, v); put(viewport, 40 * 400 + 256, v); put(viewport, 40 * 400 + 320, glm::mat4{0});
    const auto original_pass = pass, original_viewport = viewport;
    AuthoredCamera authored{};
    require(decode_quantic_pass_camera(pass, authored) == CameraBlockResult::Prepared, "exact S_PASS ABI decoded");
    auto invalid_vector = pass;
    const float wrong_position = 400.0f;
    std::memcpy(invalid_vector.data() + 1696, &wrong_position, 4);
    AuthoredCamera unchanged = authored;
    require(decode_quantic_pass_camera(invalid_vector, unchanged) == CameraBlockResult::InvalidLayoutOrMatrices &&
        unchanged.view == authored.view, "reject inconsistent camera position without publishing partial state");
    QuanticCameraRequest left{};
    left.reference_view = save(v);
    left.local_eye_pose = save(glm::translate(glm::mat4{1}, {-0.032f, 0, 0}) *
        glm::rotate(glm::mat4{1}, 0.052359878f, glm::vec3{0, 1, 0}));
    auto right = left;
    right.local_eye_pose[12] = 0.032f;
    const std::array<uint32_t, 2> indices{0, 1};
    const std::array<std::span<const std::byte>, 1> passes{pass};
    auto identity_request = left;
    identity_request.local_eye_pose = save(glm::mat4{1});
    PreparedQuanticFrame identity_frame;
    require(prepare_quantic_frame({10, 2, 32}, viewport, indices, passes,
        {identity_request, identity_request}, identity_frame) == CameraBlockResult::Prepared,
        "validated identity family prepared");
    for (const auto& eye : identity_frame.eyes) {
        require(eye.viewport == viewport && eye.passes[0] == pass,
            "exact identity preserves every source byte rather than recomputing rounded matrices");
    }
    auto invalid_identity = identity_request;
    invalid_identity.reference_view[12] += 1;
    std::vector<std::byte> identity_sentinel{std::byte{0xAA}};
    require(prepare_quantic_pass(pass, invalid_identity, identity_sentinel) == CameraBlockResult::WrongCamera &&
        identity_sentinel == std::vector<std::byte>{std::byte{0xAA}}, "identity is not a validation bypass");
    PreparedQuanticFrame frame;
    require(prepare_quantic_frame({11, 2, 33}, viewport, indices, passes, {left, right}, frame) ==
        CameraBlockResult::Prepared, "complete two-eye family prepared");
    require(frame.identity == QuanticCameraFrameIdentity{11, 2, 33}, "identity preserved");
    for (const auto& eye : frame.eyes) {
        require(near(get(eye.viewport, 0), get(eye.passes[0], 0)), "generated and direct VP match");
        require(near(get(eye.viewport, 256), get(eye.passes[0], 128)), "generated and direct V match");
        require(near(get(eye.passes[0], 128) * get(eye.passes[0], 192), glm::mat4{1}), "inverse view coherent");
        require(near(get(eye.passes[0], 0) * get(eye.passes[0], 1536), glm::mat4{1}), "inverse VP coherent");
        require(std::equal(eye.viewport.begin() + 800, eye.viewport.end(), viewport.begin() + 800),
            "all unselected shadow/orthographic records unchanged");
        require(std::equal(eye.viewport.begin() + 64, eye.viewport.begin() + 256, viewport.begin() + 64),
            "viewport unused eye and captured history preserved");
        require(std::equal(eye.passes[0].begin() + 320, eye.passes[0].begin() + 1280, pass.begin() + 320),
            "S_PASS unused/current and previous fields preserved");
        require(std::equal(eye.passes[0].begin() + 1680, eye.passes[0].begin() + 1696, pass.begin() + 1680),
            "unused NaN eye direction untouched");
        require(std::equal(eye.passes[0].begin() + 1712, eye.passes[0].end(), pass.begin() + 1712),
            "unused position and every non-camera tail byte preserved");
    }
    require(get(frame.eyes[0].viewport, 0) != get(frame.eyes[1].viewport, 0), "eyes not duplicated");
    require(pass == original_pass && viewport == original_viewport, "sources read-only");
    const auto prior_output = frame.eyes[0].viewport;
    require(prepare_quantic_frame({0, 2, 33}, viewport, indices, passes, {left, right}, frame) !=
        CameraBlockResult::Prepared && frame.eyes[0].viewport == prior_output, "missing frame identity atomic reject");
    auto bad_pass = pass;
    put(bad_pass, 128, glm::mat4{1});
    const std::array<std::span<const std::byte>, 2> partial{pass, bad_pass};
    require(prepare_quantic_frame({11, 2, 33}, viewport, indices, partial, {left, right}, frame) !=
        CameraBlockResult::Prepared && frame.eyes[0].viewport == prior_output, "one bad participant rejects whole family");
    std::vector<std::byte> output{std::byte{0xAA}};
    const auto sentinel = output;
    require(prepare_quantic_viewports(viewport, std::array<uint32_t, 2>{0, 0}, left, output) !=
        CameraBlockResult::Prepared && output == sentinel, "duplicate record rejected atomically");
    require(prepare_quantic_viewports(viewport, std::array<uint32_t, 1>{47}, left, output) !=
        CameraBlockResult::Prepared && output == sentinel, "range checked by actual table not old fixed record count");
    require(prepare_quantic_viewports(viewport, std::array<uint32_t, 1>{40}, left, output) !=
        CameraBlockResult::Prepared && output == sentinel, "orthographic same-position record rejected");
    auto wrong = left;
    wrong.reference_view[12] += 0.01f;
    require(prepare_quantic_pass(pass, wrong, output) == CameraBlockResult::WrongCamera, "wrong camera rejected");
    wrong = left; wrong.local_eye_pose[0] = nan;
    require(prepare_quantic_pass(pass, wrong, output) == CameraBlockResult::InvalidPose && output == sentinel,
        "invalid pose rejected before output");
    auto fov_request = left;
    fov_request.projection = CameraProjectionPolicy::RuntimeFov;
    fov_request.fov = {-0.9f, 0.7f, -0.7f, 0.8f};
    require(prepare_quantic_viewports(viewport, indices, fov_request, output) != CameraBlockResult::Prepared,
        "runtime viewport FOV requires proven jitter association");
    fov_request.viewport_projection_reference = &authored;
    std::vector<std::byte> runtime_pass, runtime_viewport;
    require(prepare_quantic_pass(pass, fov_request, runtime_pass) == CameraBlockResult::Prepared &&
        prepare_quantic_viewports(viewport, indices, fov_request, runtime_viewport) == CameraBlockResult::Prepared &&
        near(get(runtime_pass, 0), get(runtime_viewport, 0)), "asymmetric runtime FOV coherent across both routes");
    auto history_request = left;
    history_request.history = CameraHistoryPolicy::SuppliedEyeHistory;
    require(prepare_quantic_pass(pass, history_request, output) == CameraBlockResult::MissingHistory,
        "no invented camera history");
    PrivateCameraFamily history;
    require(prepare_private_camera_family(authored, {left.local_eye_pose, right.local_eye_pose}, {}, history,
        CameraProjectionPolicy::PreserveAuthored), "prepare history fixture");
    history_request.previous_eye = &history.eyes[0];
    require(prepare_quantic_pass(pass, history_request, output) == CameraBlockResult::MissingHistory,
        "live history requires the producer branch, not a zero-jitter guess");
    history_request.pass_projection = QuanticProjectionBranch::Jittered;
    require(prepare_quantic_pass(pass, history_request, output) == CameraBlockResult::Prepared &&
        near(get(output, 640), glm::make_mat4(history.eyes[0].view_projection.data())), "explicit previous eye applied");
    require(std::equal(output.begin() + 960, output.begin() + 1280, pass.begin() + 960), "inactive previous eye still untouched");

    // 37B3B0 ALWAYS stores the jittered projection at 256, even for a draw
    // whose selected VP (0), projection (1280) and inverse VP are unjittered.
    auto unjittered_pass = pass;
    put(unjittered_pass, 0, p * v); put(unjittered_pass, 1280, p);
    put(unjittered_pass, 1536, glm::inverse(p * v));
    AuthoredCamera unjittered_authored{};
    require(decode_quantic_pass_camera(unjittered_pass, unjittered_authored) == CameraBlockResult::Prepared &&
        near(glm::make_mat4(unjittered_authored.projection.data()), p) &&
        unjittered_authored.jitter_ndc == authored.jitter_ndc,
        "unjittered consumer retains the full authored jittered projection");
    auto u_request = history_request;
    u_request.pass_projection = QuanticProjectionBranch::Unjittered;
    std::vector<std::byte> u_output;
    require(prepare_quantic_pass(unjittered_pass, u_request, u_output) == CameraBlockResult::Prepared,
        "unjittered pass prepares with same private pose");
    require(near(get(u_output, 0), get(u_output, 64)) && near(get(u_output, 1280), get(u_output, 1408)) &&
        near(get(u_output, 0) * get(u_output, 1536), glm::mat4{1}) &&
        near(get(u_output, 256), get(output, 256)) &&
        near(get(u_output, 640), glm::make_mat4(history.eyes[0].unjittered_view_projection.data())) &&
        near(get(u_output, 896), glm::make_mat4(history.eyes[0].projection.data())),
        "selected current and history branches stay unjittered without losing stored jitter");
    const auto u_saved = u_output;
    u_request.pass_projection = QuanticProjectionBranch::Jittered;
    require(prepare_quantic_pass(unjittered_pass, u_request, u_output) == CameraBlockResult::InvalidLayoutOrMatrices &&
        u_output == u_saved, "incorrect producer branch rejected without partial output");

    auto mixed_viewport = viewport;
    put(mixed_viewport, 400, p * v);
    const std::array<QuanticProjectionBranch, 2> branches{QuanticProjectionBranch::Jittered, QuanticProjectionBranch::Unjittered};
    auto vp_request = history_request;
    vp_request.viewport_projection_reference = &authored;
    require(prepare_quantic_viewports(mixed_viewport, indices, vp_request, u_output) == CameraBlockResult::MissingHistory,
        "both viewport branches must accompany live history");
    vp_request.viewport_branches = branches;
    require(prepare_quantic_viewports(mixed_viewport, indices, vp_request, u_output) == CameraBlockResult::Prepared &&
        near(get(u_output, 128), glm::make_mat4(history.eyes[0].view_projection.data())) &&
        near(get(u_output, 528), glm::make_mat4(history.eyes[0].unjittered_view_projection.data())),
        "each viewport record uses its own previous projection branch");
    auto zero_viewport = mixed_viewport;
    put(zero_viewport, 0, p * v);
    auto zero_authored = authored; zero_authored.jitter_ndc = {};
    vp_request.viewport_projection_reference = &zero_authored;
    require(prepare_quantic_viewports(zero_viewport, indices, vp_request, u_output) == CameraBlockResult::Prepared &&
        near(get(u_output, 128), glm::make_mat4(history.eyes[0].view_projection.data())) &&
        near(get(u_output, 528), glm::make_mat4(history.eyes[0].unjittered_view_projection.data())),
        "zero current jitter does not erase nonzero previous eye jitter");
    const std::array<std::span<const std::byte>, 2> mixed_passes{pass, unjittered_pass};
    vp_request.viewport_projection_reference = &authored;
    const auto mixed_original = mixed_viewport;
    require(prepare_quantic_frame({12, 2, 34}, mixed_viewport, indices, mixed_passes, {vp_request, vp_request}, frame, branches) ==
        CameraBlockResult::Prepared &&
        near(get(frame.eyes[0].viewport, 0), get(frame.eyes[0].passes[0], 0)) &&
        near(get(frame.eyes[0].viewport, 400), get(frame.eyes[0].passes[1], 0)) &&
        near(get(frame.eyes[0].viewport, 528), get(frame.eyes[0].passes[1], 640)),
        "mixed direct and generated routes agree for current and previous camera");
    require(pass == original_pass && viewport == original_viewport && mixed_viewport == mixed_original,
        "branch repair writes only private outputs");
    std::cout << "Quantic camera ABI, atomic family, projection, history and preservation tests passed\n";
}
