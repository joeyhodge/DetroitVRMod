#pragma once

#include "PrivateCameraTransaction.hpp"
#include "common/QuanticCameraPacket.hpp"

namespace detroitvr {

// Issued by the frontend/arena lifetime registry, NOT a camera-matrix hash.
// The CPU packet frame is preserved across render-thread queueing. A native
// upload's frame/ring slot cannot substitute for any field in this identity.
struct PrivateCameraSourceIdentity {
    uint64_t frontend{}, generation{}, camera_generation{};
    uint32_t cpu_frame{};
    // Native sources carry all three. Zero is reserved for offline fixtures;
    // an upload-ring tag or a repeated CPU frame number cannot replace them.
    uint64_t frame_scope{}, backend{}, camera{};
    bool operator==(const PrivateCameraSourceIdentity&) const = default;
};

struct PrivateViewportSource {
    PrivateCameraSourceIdentity identity{};
    std::span<const std::byte> append_packet;
    std::span<const std::byte> uploaded_table;
    std::span<const uint32_t> records;
    std::span<const stereo::QuanticProjectionBranch> branches;
};

struct PrivatePassSource {
    PrivateCameraSourceIdentity identity{};
    std::span<const std::byte> writer_packet;
    std::span<const std::byte> uploaded_pass;
    stereo::QuanticProjectionBranch branch{};
};

enum class PrivateCameraSourceResult {
    Prepared, InvalidExtent, InvalidIdentity, WrongFrame, WrongCamera,
    UnverifiedViewport, UnverifiedPass, CameraPreparationFailed,
};

// The first live-adapter stage: connect the native CPU producer snapshots to
// both private GPU input preparations. It does NOT admit a draw or issue a
// render receipt. Descriptor generations, complete consumer/image dependency,
// original submissions and temporal/model history still belong to the adapter.
// Pose is the one latched for this CPU frame, not a new sample at each upload.
// No original packet/table/buffer/descriptor is modified, including on failure.
PrivateCameraSourceResult prepare_private_camera_source_frame(
    const PrivateViewportSource& viewport, std::span<const PrivatePassSource> passes,
    const CameraRenderPose& latched_pose, const stereo::Matrix4& camera_basis,
    float world_units_per_meter, stereo::CameraProjectionPolicy projection,
    stereo::CameraHistoryPolicy history, const std::array<stereo::PrivateEyeCamera, 2>* previous_eyes,
    stereo::PreparedQuanticFrame& output, std::array<XrFovf, 2>& rendered_fovs);

// Owns the original source snapshots and pose while native uploads arrive in
// recording order. No pointer to a transient native packet/runtime pose is
// retained. A failure invalidates the stream; its caller must abandon the GPU
// transaction too. This is preparation, NOT final-image or history admission.
class PrivateCameraSourceStream {
public:
    PrivateCameraSourceResult begin(const PrivateViewportSource& viewport,
        const CameraRenderPose& pose, const stereo::Matrix4& basis, float scale,
        stereo::CameraProjectionPolicy projection, stereo::CameraHistoryPolicy history,
        const std::array<stereo::PrivateEyeCamera, 2>* previous,
        stereo::PreparedQuanticFrame& output, std::array<XrFovf, 2>& rendered_fovs);
    PrivateCameraSourceResult pass(const PrivatePassSource& pass,
        stereo::PreparedQuanticFrame& output, std::array<XrFovf, 2>& rendered_fovs);
    void reset();
    bool open() const { return m_open; }
    std::span<const uint32_t> viewport_records() const { return m_records; }

private:
    bool m_open{};
    uint32_t m_pass_count{};
    PrivateCameraSourceIdentity m_identity{};
    CameraRenderPose m_pose{};
    stereo::Matrix4 m_basis{};
    float m_scale{};
    stereo::CameraProjectionPolicy m_projection{};
    stereo::CameraHistoryPolicy m_history{};
    std::optional<std::array<stereo::PrivateEyeCamera, 2>> m_previous;
    std::vector<std::byte> m_packet, m_viewport;
    std::vector<uint32_t> m_records;
    std::vector<stereo::QuanticProjectionBranch> m_branches;
};

} // namespace detroitvr
