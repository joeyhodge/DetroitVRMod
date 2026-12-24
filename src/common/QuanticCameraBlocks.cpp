#include "QuanticCameraBlocks.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <glm/gtc/type_ptr.hpp>
#include <glm/mat4x4.hpp>
#include <unordered_set>

namespace detroitvr::stereo {
namespace {

glm::mat4 read_matrix(std::span<const std::byte> bytes, std::size_t offset) noexcept {
    Matrix4 value{};
    std::memcpy(value.data(), bytes.data() + offset, sizeof(value));
    return glm::make_mat4(value.data());
}

Matrix4 save(const glm::mat4& value) noexcept {
    Matrix4 result{};
    std::memcpy(result.data(), glm::value_ptr(value), sizeof(result));
    return result;
}

void write(std::span<std::byte> bytes, std::size_t offset, const Matrix4& matrix) noexcept {
    std::memcpy(bytes.data() + offset, matrix.data(), sizeof(matrix));
}

bool close(const glm::mat4& a, const glm::mat4& b, float epsilon = 0.0002f) noexcept {
    for (int c{}; c < 4; ++c) {
        for (int r{}; r < 4; ++r) {
            if (!std::isfinite(a[c][r]) || !std::isfinite(b[c][r]) ||
                std::abs(a[c][r] - b[c][r]) > epsilon) {
                return false;
            }
        }
    }
    return true;
}

bool valid_reference(const Matrix4& view) noexcept {
    return rigid_view_matrix(view) &&
        std::abs(glm::determinant(glm::make_mat4(view.data())) - 1.0f) < 0.0002f;
}

bool preserve_exact_current(const QuanticCameraRequest& request) noexcept {
    // Exact identity only, not an epsilon dead zone for real head motion.
    // Avoid round-trip FP drift when the requested frozen camera is unchanged.
    return request.projection == CameraProjectionPolicy::PreserveAuthored &&
        request.history == CameraHistoryPolicy::PreserveCaptured &&
        request.local_eye_pose == save(glm::mat4{1.0f});
}

bool history_valid(const QuanticCameraRequest& request) noexcept {
    if (request.history == CameraHistoryPolicy::PreserveCaptured || request.history == CameraHistoryPolicy::ResetToCurrent) {
        return request.previous_eye == nullptr;
    }
    if (request.history != CameraHistoryPolicy::SuppliedEyeHistory || request.previous_eye == nullptr) {
        return false;
    }
    const auto& h = *request.previous_eye;
    const auto view = glm::make_mat4(h.view.data());
    return valid_reference(h.view) && finite_matrix(h.projection) &&
        finite_matrix(h.unjittered_projection) &&
        close(view * glm::make_mat4(h.inverse_view.data()), glm::mat4{1.0f}) &&
        close(glm::make_mat4(h.projection.data()) * view, glm::make_mat4(h.view_projection.data())) &&
        close(glm::make_mat4(h.unjittered_projection.data()) * view,
            glm::make_mat4(h.unjittered_view_projection.data()));
}

bool prepare(const AuthoredCamera& camera, const QuanticCameraRequest& request,
             PrivateEyeCamera& output) noexcept {
    PrivateCameraFamily family{};
    if (!prepare_private_camera_family(camera, {request.local_eye_pose, request.local_eye_pose},
            {request.fov, request.fov}, family, request.projection)) {
        return false;
    }
    output = family.eyes[0];
    return true;
}

bool branch_valid(QuanticProjectionBranch branch) {
    return branch == QuanticProjectionBranch::Unjittered || branch == QuanticProjectionBranch::Jittered;
}

bool resolve_branch(const glm::mat4& selected, const glm::mat4& jittered, const glm::mat4& unjittered,
    std::optional<QuanticProjectionBranch> required, QuanticProjectionBranch& output) {
    const bool j = close(selected, jittered, 0.00002f), u = close(selected, unjittered, 0.00002f);
    if (required) {
        if (!branch_valid(*required) || (*required == QuanticProjectionBranch::Jittered ? !j : !u)) return false;
        output = *required;
    } else {
        if (!j && !u) return false;
        output = j ? QuanticProjectionBranch::Jittered : QuanticProjectionBranch::Unjittered;
    }
    return true;
}

void write_pass_matrices(std::span<std::byte> bytes, std::size_t offset, const PrivateEyeCamera& eye,
    QuanticProjectionBranch branch) {
    write(bytes, offset, branch == QuanticProjectionBranch::Jittered ? eye.view_projection : eye.unjittered_view_projection);
    write(bytes, offset + 64, eye.unjittered_view_projection);
    write(bytes, offset + 128, eye.view);
    write(bytes, offset + 192, eye.inverse_view);
    write(bytes, offset + 256, eye.projection);
}

} // namespace

CameraBlockResult decode_quantic_pass_camera(
    std::span<const std::byte> source, AuthoredCamera& output) noexcept {
    if (source.size() < kQuanticPassCameraPrefix) {
        return CameraBlockResult::InvalidExtent;
    }
    const auto v = read_matrix(source, 128);
    const auto iv = read_matrix(source, 192);
    const auto p = read_matrix(source, 256);
    const auto selected = read_matrix(source, 1280);
    const auto unjittered = read_matrix(source, 1408);
    QuanticProjectionBranch branch{};
    if (!valid_reference(save(v)) || !close(v * iv, glm::mat4{1.0f}) ||
        !resolve_branch(selected, p, unjittered, {}, branch) ||
        !close(read_matrix(source, 0), selected * v) ||
        !close(read_matrix(source, 64), unjittered * v) ||
        !close(read_matrix(source, 0) * read_matrix(source, 1536), glm::mat4{1.0f}) ||
        !close(read_matrix(source, 448), glm::mat4{0.0f}) ||
        std::abs(p[2][3]) < 0.9f) {
        return CameraBlockResult::InvalidLayoutOrMatrices;
    }
    AuthoredCamera candidate{save(v), save(unjittered),
        {(p[2][0] - unjittered[2][0]) / p[2][3],
         (p[2][1] - unjittered[2][1]) / p[2][3]}};
    auto expected = unjittered;
    for (int c{}; c < 4; ++c) {
        expected[c][0] += candidate.jitter_ndc[0] * unjittered[c][3];
        expected[c][1] += candidate.jitter_ndc[1] * unjittered[c][3];
    }
    if (!close(expected, p)) {
        return CameraBlockResult::InvalidLayoutOrMatrices;
    }
    for (std::size_t i{}; i < 2; ++i) {
        glm::vec4 vector{};
        std::memcpy(glm::value_ptr(vector), source.data() + 1664 + i * 32, 16);
        const auto expected_vector = iv[i == 0 ? 2 : 3];
        for (int c{}; c < 4; ++c) {
            const float expected_value = c == 3 ? static_cast<float>(i) : expected_vector[c];
            if (!std::isfinite(vector[c]) || std::abs(vector[c] - expected_value) > 0.0002f)
                return CameraBlockResult::InvalidLayoutOrMatrices;
        }
    }
    PrivateCameraFamily checked{};
    const auto identity = save(glm::mat4{1.0f});
    if (!prepare_private_camera_family(candidate, {identity, identity}, {}, checked,
            CameraProjectionPolicy::PreserveAuthored)) {
        return CameraBlockResult::InvalidLayoutOrMatrices;
    }
    output = candidate;
    return CameraBlockResult::Prepared;
}

CameraBlockResult prepare_quantic_pass(std::span<const std::byte> source,
    const QuanticCameraRequest& request, std::vector<std::byte>& output) {
    AuthoredCamera authored{};
    const auto decoded = decode_quantic_pass_camera(source, authored);
    if (decoded != CameraBlockResult::Prepared) {
        return decoded;
    }
    if (!valid_reference(request.reference_view) ||
        !close(glm::make_mat4(authored.view.data()), glm::make_mat4(request.reference_view.data()))) {
        return CameraBlockResult::WrongCamera;
    }
    if (!history_valid(request)) {
        return CameraBlockResult::MissingHistory;
    }
    if (request.history != CameraHistoryPolicy::PreserveCaptured && !request.pass_projection)
        return CameraBlockResult::MissingHistory;
    QuanticProjectionBranch branch{};
    if (!resolve_branch(read_matrix(source, 1280), read_matrix(source, 256), read_matrix(source, 1408),
            request.pass_projection, branch)) return CameraBlockResult::InvalidLayoutOrMatrices;
    PrivateEyeCamera eye{};
    if (!prepare(authored, request, eye)) {
        return CameraBlockResult::InvalidPose;
    }
    if (preserve_exact_current(request)) {
        output.assign(source.begin(), source.end());
        return CameraBlockResult::Prepared;
    }
    const auto world_delta = glm::make_mat4(eye.inverse_view.data()) *
        glm::make_mat4(authored.view.data());
    std::array<glm::vec4, 2> vectors{};
    for (std::size_t i{}; i < vectors.size(); ++i) {
        std::memcpy(glm::value_ptr(vectors[i]), source.data() + 1664 + i * 32, 16);
        for (int c{}; c < 4; ++c) {
            if (!std::isfinite(vectors[i][c])) {
                return CameraBlockResult::InvalidLayoutOrMatrices;
            }
        }
        const float w = vectors[i].w;
        vectors[i].w = static_cast<float>(i);
        vectors[i] = world_delta * vectors[i];
        vectors[i].w = w;
    }
    std::vector<std::byte> candidate(source.begin(), source.end());
    write_pass_matrices(candidate, 0, eye, branch);
    write(candidate, 1280, branch == QuanticProjectionBranch::Jittered ? eye.projection : eye.unjittered_projection);
    write(candidate, 1408, eye.unjittered_projection);
    write(candidate, 1536, branch == QuanticProjectionBranch::Jittered ? eye.inverse_view_projection :
        save(glm::inverse(glm::make_mat4(eye.unjittered_view_projection.data()))));
    for (std::size_t i{}; i < vectors.size(); ++i) {
        std::memcpy(candidate.data() + 1664 + i * 32, glm::value_ptr(vectors[i]), 16);
    }
    if (request.history == CameraHistoryPolicy::SuppliedEyeHistory) {
        write_pass_matrices(candidate, 640, *request.previous_eye, branch);
    } else if (request.history == CameraHistoryPolicy::ResetToCurrent) {
        write_pass_matrices(candidate,640,eye,branch);
    }
    output = std::move(candidate);
    return CameraBlockResult::Prepared;
}

CameraBlockResult prepare_quantic_viewports(std::span<const std::byte> source,
    std::span<const uint32_t> records, const QuanticCameraRequest& request,
    std::vector<std::byte>& output) {
    if (source.empty() || source.size() % kQuanticViewportStride != 0 || records.empty()) {
        return CameraBlockResult::InvalidExtent;
    }
    if (!valid_reference(request.reference_view)) {
        return CameraBlockResult::WrongCamera;
    }
    if (!history_valid(request)) {
        return CameraBlockResult::MissingHistory;
    }
    if ((!request.viewport_branches.empty() && request.viewport_branches.size() != records.size()) ||
        (request.history != CameraHistoryPolicy::PreserveCaptured &&
            (request.viewport_branches.size() != records.size() || !request.viewport_projection_reference)))
        return CameraBlockResult::MissingHistory;
    std::unordered_set<uint32_t> seen;
    std::vector<std::byte> candidate(source.begin(), source.end());
    for (size_t participant{}; participant < records.size(); ++participant) {
        const auto index = records[participant];
        if (index >= source.size() / kQuanticViewportStride || !seen.insert(index).second) {
            return CameraBlockResult::InvalidExtent;
        }
        const auto record = source.subspan(index * kQuanticViewportStride, kQuanticViewportStride);
        const auto v = read_matrix(record, 256);
        if (!close(v, glm::make_mat4(request.reference_view.data()))) {
            return CameraBlockResult::WrongCamera;
        }
        if (!close(read_matrix(record, 320), glm::mat4{0.0f})) {
            return CameraBlockResult::InvalidLayoutOrMatrices;
        }
        AuthoredCamera authored{save(v), save(read_matrix(record, 0) * glm::inverse(v))};
        PrivateEyeCamera eye{};
        QuanticProjectionBranch branch{QuanticProjectionBranch::Jittered};
        if (request.projection != CameraProjectionPolicy::PreserveAuthored ||
            request.viewport_projection_reference || !request.viewport_branches.empty()) {
            const auto* reference = request.viewport_projection_reference;
            if (reference == nullptr || !close(glm::make_mat4(reference->view.data()), v)) {
                return CameraBlockResult::InvalidLayoutOrMatrices;
            }
            const auto unjittered = glm::make_mat4(reference->projection.data());
            auto jittered = unjittered;
            for (int c{}; c < 4; ++c) {
                jittered[c][0] += reference->jitter_ndc[0] * unjittered[c][3];
                jittered[c][1] += reference->jitter_ndc[1] * unjittered[c][3];
            }
            const auto measured = glm::make_mat4(authored.projection.data());
            // Tighter than camera identity tolerance: a subpixel jitter must
            // not be mistaken for zero when matching these two projections.
            const auto required = request.viewport_branches.empty() ? std::optional<QuanticProjectionBranch>{} :
                std::optional<QuanticProjectionBranch>{request.viewport_branches[participant]};
            if (!resolve_branch(measured, jittered, unjittered, required, branch)) {
                return CameraBlockResult::InvalidLayoutOrMatrices;
            }
            authored = *reference;
            if (branch == QuanticProjectionBranch::Unjittered) authored.jitter_ndc = {};
        }
        if (!prepare(authored, request, eye)) {
            return CameraBlockResult::InvalidPose;
        }
        if (preserve_exact_current(request)) continue;
        const auto offset = index * kQuanticViewportStride;
        write(candidate, offset, eye.view_projection);
        write(candidate, offset + 256, eye.view);
        if (request.history == CameraHistoryPolicy::SuppliedEyeHistory) {
            write(candidate, offset + 128, branch == QuanticProjectionBranch::Jittered ?
                request.previous_eye->view_projection : request.previous_eye->unjittered_view_projection);
        } else if(request.history==CameraHistoryPolicy::ResetToCurrent) {
            write(candidate,offset+128,eye.view_projection);
        }
    }
    output = std::move(candidate);
    return CameraBlockResult::Prepared;
}

CameraBlockResult prepare_quantic_frame(QuanticCameraFrameIdentity identity,
    std::span<const std::byte> viewport, std::span<const uint32_t> records,
    std::span<const std::span<const std::byte>> passes,
    const std::array<QuanticCameraRequest, 2>& requests, PreparedQuanticFrame& output,
    std::span<const QuanticProjectionBranch> pass_branches) {
    if (identity.engine_frame == 0 || identity.camera_generation == 0 || identity.pose_sequence == 0 ||
        passes.empty() || passes.size() > 256 || records.size() > 256 ||
        !close(glm::make_mat4(requests[0].reference_view.data()),
            glm::make_mat4(requests[1].reference_view.data())) ||
        requests[0].history != requests[1].history || requests[0].projection != requests[1].projection ||
        (!pass_branches.empty() && pass_branches.size() != passes.size()) ||
        (requests[0].history != CameraHistoryPolicy::PreserveCaptured && pass_branches.size() != passes.size())) {
        return CameraBlockResult::InvalidLayoutOrMatrices;
    }
    PreparedQuanticFrame candidate{};
    candidate.identity = identity;
    for (std::size_t eye{}; eye < 2; ++eye) {
        auto result = prepare_quantic_viewports(viewport, records, requests[eye], candidate.eyes[eye].viewport);
        if (result != CameraBlockResult::Prepared) return result;
        for (size_t index{}; index < passes.size(); ++index) {
            const auto pass = passes[index];
            auto request = requests[eye];
            if (!pass_branches.empty()) request.pass_projection = pass_branches[index];
            std::vector<std::byte> prepared;
            result = prepare_quantic_pass(pass, request, prepared);
            if (result != CameraBlockResult::Prepared) return result;
            candidate.eyes[eye].passes.push_back(std::move(prepared));
        }
    }
    output = std::move(candidate);
    return CameraBlockResult::Prepared;
}

} // namespace detroitvr::stereo
