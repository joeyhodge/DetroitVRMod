#pragma once

#include "PrivateNativeEyeRequest.hpp"

#include <mutex>
#include <string_view>
#include <utility>

namespace detroitvr {

// Desktop-only, one native request per process. The synthetic pose cannot
// authorize runtime submission or unlock the private replacement renderer.
class StockNativeEyeProbe {
public:
    enum class Mode { Off, Control, Yaw };
    static Mode parse(std::string_view value) noexcept;
    bool begin(Mode mode, const NativeCameraOwnership::Identity& frame, CameraRenderPose& pose);
    bool reserve_renderer(const NativeCameraOwnership::Identity& camera, const CameraRenderPose& pose,
        const StockNativeRenderView& view);
    PrivateNativeEyeRequest claim(const NativeCameraCullingInput& input);
    bool complete(const PrivateNativeEyeRequest& request, const NativeLateEyeFrustum::AppliedEye& applied);
    bool owns(const NativeCameraPreparations::Snapshot& preparation);
    // Native map/unmap correlation, not proof that a GPU draw read the bytes.
    enum class Upload { None, RenderViewOnly, RenderAndVisibility };
    Upload uploaded(const NativeCameraOwnership::Table& table, NativeCameraPreparations::Snapshot* applied=nullptr);
    bool finish(const NativeCameraOwnership::Identity& frame, const CameraRenderPose& pose);
    std::optional<uint64_t> take_upload_frame();

private:
    std::mutex m_mutex;
    std::optional<CameraFrameKey> m_frame;
    CameraRenderPose m_pose{};
    std::optional<NativeCameraOwnership::Identity> m_draw_camera;
    std::optional<StockNativeRenderView> m_draw_view;
    NativeCameraPreparations::Snapshot m_applied;
    std::shared_ptr<CameraRenderLease::State> m_lease;
    std::shared_ptr<const NativeCameraCullingPlan> m_plan;
    bool m_attempted{};
    bool m_upload_seen{};
    std::optional<uint64_t> m_upload_frame;
};

} // namespace detroitvr
