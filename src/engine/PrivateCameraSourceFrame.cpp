#include "PrivateCameraSourceFrame.hpp"

#include <algorithm>

namespace detroitvr {
namespace {
bool valid(const PrivateCameraSourceIdentity& id) {
    return id.frontend && id.generation && id.camera_generation && id.cpu_frame &&
        (!(id.frame_scope || id.backend || id.camera) || (id.frame_scope && id.backend && id.camera));
}
std::optional<stereo::QuanticPacketProjection> packet_branch(stereo::QuanticProjectionBranch b) {
    if (b == stereo::QuanticProjectionBranch::Jittered) return stereo::QuanticPacketProjection::Jittered;
    if (b == stereo::QuanticProjectionBranch::Unjittered) return stereo::QuanticPacketProjection::Unjittered;
    return {};
}
PrivateCameraSourceResult validate_viewport(const PrivateViewportSource& viewport, stereo::QuanticPacketSource& camera) {
    using namespace stereo;
    using Result = PrivateCameraSourceResult;
    if (!valid(viewport.identity)) return Result::InvalidIdentity;
    if (viewport.records.empty() || viewport.records.size() > 256 ||
        viewport.branches.size() != viewport.records.size() || viewport.uploaded_table.empty() ||
        viewport.uploaded_table.size() > kQuanticViewportStride * 512 ||
        viewport.uploaded_table.size() % kQuanticViewportStride) return Result::InvalidExtent;
    if (decode_quantic_packet_source(viewport.append_packet, camera) != QuanticPacketResult::Matched)
        return Result::WrongCamera;
    if (camera.cpu_frame != viewport.identity.cpu_frame) return Result::WrongFrame;
    for (size_t i{}; i < viewport.records.size(); ++i) {
        const auto index = viewport.records[i];
        if (index >= viewport.uploaded_table.size() / kQuanticViewportStride ||
            std::find(viewport.records.begin(), viewport.records.begin() + i, index) != viewport.records.begin() + i)
            return Result::InvalidExtent;
        const auto branch = packet_branch(viewport.branches[i]);
        if (!branch || match_quantic_packet_viewport(viewport.append_packet,
                viewport.uploaded_table.subspan(index * kQuanticViewportStride, kQuanticViewportStride), *branch) !=
                QuanticPacketResult::Matched) return Result::UnverifiedViewport;
    }
    return Result::Prepared;
}
}

PrivateCameraSourceResult prepare_private_camera_source_frame(
    const PrivateViewportSource& viewport, std::span<const PrivatePassSource> passes,
    const CameraRenderPose& pose, const stereo::Matrix4& basis, float scale,
    stereo::CameraProjectionPolicy projection, stereo::CameraHistoryPolicy history,
    const std::array<stereo::PrivateEyeCamera, 2>* previous,
    stereo::PreparedQuanticFrame& output, std::array<XrFovf, 2>& fovs) {
    using namespace stereo;
    using Result = PrivateCameraSourceResult;
    if (passes.empty() || passes.size() > 256) return Result::InvalidExtent;
    QuanticPacketSource camera{};
    const auto verified = validate_viewport(viewport, camera);
    if (verified != Result::Prepared) return verified;
    std::vector<std::span<const std::byte>> snapshots;
    std::vector<QuanticProjectionBranch> branches;
    snapshots.reserve(passes.size()); branches.reserve(passes.size());
    for (const auto& pass : passes) {
        if (!valid(pass.identity) || pass.identity.frontend != viewport.identity.frontend ||
            pass.identity.generation != viewport.identity.generation ||
            pass.identity.camera_generation != viewport.identity.camera_generation ||
            pass.identity.frame_scope != viewport.identity.frame_scope ||
            pass.identity.backend != viewport.identity.backend ||
            pass.identity.camera != viewport.identity.camera) return Result::InvalidIdentity;
        if (pass.identity.cpu_frame != camera.cpu_frame) return Result::WrongFrame;
        // The native writer observed for this build writes a complete 4096-
        // byte block. A descriptor plan later proves the full effective range.
        if (pass.uploaded_pass.size() != 4096) return Result::InvalidExtent;
        QuanticPacketSource pass_camera{};
        if (decode_quantic_packet_source(pass.writer_packet, pass_camera) != QuanticPacketResult::Matched)
            return Result::WrongCamera;
        if (pass_camera.cpu_frame != camera.cpu_frame) return Result::WrongFrame;
        if (!same_quantic_packet_source(camera, pass_camera)) return Result::WrongCamera;
        const auto branch = packet_branch(pass.branch);
        if (!branch || match_quantic_packet_pass(pass.writer_packet, pass.uploaded_pass, *branch) !=
                QuanticPacketResult::Matched) return Result::UnverifiedPass;
        snapshots.push_back(pass.uploaded_pass); branches.push_back(pass.branch);
    }
    PreparedQuanticFrame prepared;
    std::array<XrFovf, 2> actual_fovs{};
    if (prepare_private_camera_from_pose(pose, basis, scale, camera.cpu_frame,
            viewport.identity.camera_generation, viewport.uploaded_table, viewport.records, snapshots,
            projection, history, previous, prepared, actual_fovs, viewport.branches, branches) != CameraBlockResult::Prepared)
        return Result::CameraPreparationFailed;
    output = std::move(prepared); fovs = actual_fovs;
    return Result::Prepared;
}

PrivateCameraSourceResult PrivateCameraSourceStream::begin(const PrivateViewportSource& viewport,
    const CameraRenderPose& pose, const stereo::Matrix4& basis, float scale,
    stereo::CameraProjectionPolicy projection, stereo::CameraHistoryPolicy history,
    const std::array<stereo::PrivateEyeCamera, 2>* previous,
    stereo::PreparedQuanticFrame& output, std::array<XrFovf, 2>& fovs) {
    using Result = PrivateCameraSourceResult;
    if (m_open) { reset(); return Result::InvalidIdentity; }
    stereo::QuanticPacketSource camera{};
    const auto verified = validate_viewport(viewport, camera);
    if (verified != Result::Prepared) return verified;
    stereo::PreparedQuanticFrame candidate;
    std::array<XrFovf, 2> actual_fovs{};
    if (prepare_private_camera_viewport_from_pose(pose, basis, scale, viewport.identity.cpu_frame,
            viewport.identity.camera_generation, camera.current, viewport.uploaded_table, viewport.records,
            viewport.branches, projection, history, previous, candidate, actual_fovs) != stereo::CameraBlockResult::Prepared)
        return Result::CameraPreparationFailed;
    m_identity = viewport.identity; m_pose = pose; m_basis = basis; m_scale = scale;
    m_projection = projection; m_history = history;
    m_previous = previous ? std::optional(*previous) : std::nullopt;
    m_packet.assign(viewport.append_packet.begin(), viewport.append_packet.end());
    m_viewport.assign(viewport.uploaded_table.begin(), viewport.uploaded_table.end());
    m_records.assign(viewport.records.begin(), viewport.records.end());
    m_branches.assign(viewport.branches.begin(), viewport.branches.end());
    m_pass_count = 0; m_open = true;
    output = std::move(candidate); fovs = actual_fovs;
    return Result::Prepared;
}

PrivateCameraSourceResult PrivateCameraSourceStream::pass(const PrivatePassSource& source,
    stereo::PreparedQuanticFrame& output, std::array<XrFovf, 2>& fovs) {
    using Result = PrivateCameraSourceResult;
    if (!m_open) return Result::InvalidIdentity;
    if (m_pass_count >= 256) { reset(); return Result::InvalidExtent; }
    const auto result = prepare_private_camera_source_frame({m_identity, m_packet, m_viewport, m_records, m_branches},
        std::span(&source, 1), m_pose, m_basis, m_scale, m_projection, m_history,
        m_previous ? &*m_previous : nullptr, output, fovs);
    if (result != Result::Prepared) reset();
    else ++m_pass_count;
    return result;
}

void PrivateCameraSourceStream::reset() {
    m_open = false; m_pass_count = 0; m_identity = {}; m_pose = {}; m_previous.reset();
    m_packet.clear(); m_viewport.clear(); m_records.clear(); m_branches.clear();
}

} // namespace detroitvr
