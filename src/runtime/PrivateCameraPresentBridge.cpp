#include "PrivateCameraPresentBridge.hpp"

namespace detroitvr {

PrivateCameraPresentOutcome present_private_camera_frame(OpenXRRuntime& runtime,
    const CameraRenderReceipt* receipt, VkImage image, std::span<const VkSemaphore> waits) noexcept {
    PrivateCameraPresentOutcome outcome;
    try {
        if (receipt) {
            const auto result = runtime.capture_scene_from_game_for_render(image,
                static_cast<uint32_t>(waits.size()), waits.data(), *receipt);
            if (result == PrivateSceneCaptureResult::SubmissionUncertain) {
                runtime.discard_private_camera_frames();
                runtime.abandon_private_camera_frame(receipt->pose,receipt->engine_frame);
                return {PrivatePresentWaits::SubmissionUncertain, false};
            }
            if (result == PrivateSceneCaptureResult::Captured) {
                outcome.waits = PrivatePresentWaits::Consumed;
                outcome.hmd_submitted = runtime.submit_captured_private_scene();
                return outcome;
            }
        }
        if (receipt && receipt->pose.schedule) {
            // Rejected camera/image proof still identifies which timing
            // reservation to cancel. A stale ticket must NOT cancel another.
            runtime.abandon_private_camera_frame(receipt->pose,receipt->engine_frame);
            return outcome;
        }
        if (runtime.discard_private_camera_frames(true)) return outcome;
        // Advance the XR frame loop (and pose sampling) with no scene layer.
        // It must never stretch the rejected camera frame into a mono quad.
        outcome.hmd_submitted = runtime.submit_captured_private_scene();
        return outcome;
    } catch (...) {
        try {
            runtime.discard_private_camera_frames();
            if (receipt) runtime.abandon_private_camera_frame(receipt->pose,receipt->engine_frame);
        } catch (...) {}
        // Preserve completed copy ownership even if OpenXR presentation failed.
        if (outcome.waits != PrivatePresentWaits::Consumed)
            outcome.waits = PrivatePresentWaits::SubmissionUncertain;
        outcome.hmd_submitted = false;
        return outcome;
    }
}

} // namespace detroitvr
