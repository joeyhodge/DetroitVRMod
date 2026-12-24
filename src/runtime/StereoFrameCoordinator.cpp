#include "StereoFrameCoordinator.hpp"

namespace detroitvr {

void StereoFrameCoordinator::configure(StereoMethod method) {
    std::scoped_lock lock(m_mutex);
    if (m_status.requested != method) m_status = {method};
}

PrivateCameraPresentOutcome StereoFrameCoordinator::present(OpenXRRuntime& runtime,
    const PrivateCameraRecordingOwner::PresentFrame& frame, VkImage image,
    std::span<const VkSemaphore> waits, bool source_ready) noexcept {
    StereoMethod method;
    { std::scoped_lock lock(m_mutex); method = m_status.requested; }
    if (method == StereoMethod::Mono) return {};
    const auto expected = method == StereoMethod::SameState
        ? CameraRenderCadence::SameSimulation : CameraRenderCadence::AlternateSimulation;
    const CameraRenderReceipt* receipt{};
    Blocker blocker{};
    using PresentStatus = PrivateCameraRecordingOwner::PresentStatus;
    if (frame.status == PresentStatus::Unrelated) blocker = Blocker::NativeAdmission;
    else if (frame.status != PresentStatus::Ready) blocker = Blocker::FinalImage;
    else if (frame.receipt.cadence != expected) blocker = Blocker::WrongCadence;
    else receipt = &frame.receipt;

    // Neither the request nor a hook hit can issue a receipt. The bridge owns
    // binary-wait handling; even rejection must leave Detroit's waits intact.
    PrivateCameraPresentOutcome outcome;
    bool ui_submitted{};
    try {
        if (!receipt && frame.status == PresentStatus::Ready && frame.receipt.pose.schedule)
            runtime.abandon_private_camera_frame(frame.receipt.pose, frame.receipt.engine_frame);
        if (receipt && !source_ready) {
            runtime.abandon_private_camera_frame(receipt->pose, receipt->engine_frame);
            blocker = Blocker::Capture;
            receipt = nullptr;
        }
        if (receipt) outcome = present_private_camera_frame(runtime, receipt, image, waits);
        else ui_submitted = runtime.submit_ui_only_frame();
    } catch (...) {
        // No bridge submit is attempted on the UI-only branch, so the game
        // waits remain untouched. The private bridge catches submit failures.
        blocker = Blocker::Capture;
    }
    if (receipt && outcome.waits == PrivatePresentWaits::Untouched) blocker = Blocker::Capture;
    if (outcome.waits == PrivatePresentWaits::SubmissionUncertain) blocker = Blocker::Submission;
    {
        std::scoped_lock lock(m_mutex);
        if (m_status.requested == method) {
            m_status.blocker = blocker;
            m_status.projection_submitted = outcome.hmd_submitted;
            m_status.ui_submitted = ui_submitted;
            if (receipt && outcome.waits == PrivatePresentWaits::Consumed) ++m_status.accepted;
            else ++m_status.rejected;
        }
    }
    return outcome;
}

StereoFrameCoordinator::Status StereoFrameCoordinator::status() const {
    std::scoped_lock lock(m_mutex); return m_status;
}

const char* StereoFrameCoordinator::name(StereoMethod method) noexcept {
    switch (method) {
    case StereoMethod::Mono: return "mono";
    case StereoMethod::Afr: return "afr";
    case StereoMethod::SameState: return "same_state";
    }
    return "invalid";
}
const char* StereoFrameCoordinator::name(Blocker blocker) noexcept {
    switch (blocker) {
    case Blocker::None: return "none";
    case Blocker::NativeAdmission: return "native-admission-unavailable";
    case Blocker::FinalImage: return "final-image-unavailable";
    case Blocker::WrongCadence: return "render-cadence-mismatch";
    case Blocker::Capture: return "image-capture-rejected";
    case Blocker::Submission: return "submission-uncertain";
    }
    return "invalid";
}

} // namespace detroitvr
