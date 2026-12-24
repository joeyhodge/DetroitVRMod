#pragma once

#include "OpenXRRuntime.hpp"

#include <span>

namespace detroitvr {

enum class PrivatePresentWaits { Untouched, Consumed, SubmissionUncertain };
struct PrivateCameraPresentOutcome {
    PrivatePresentWaits waits{PrivatePresentWaits::Untouched};
    bool hmd_submitted{};
};

// Used ONLY for a present already associated with private-camera work. Null
// receipt means that work was incomplete/rejected; never show it as mono.
// With early scheduling a null/stale receipt cannot finish the owned XR frame;
// its native owner must explicitly cancel when no complete image can be issued.
// The caller prepares the copy resources before passing a non-null receipt.
// Consumed means the copy restored the present layout and its fence completed;
// forward Present without waits. On SubmissionUncertain do not retry the waits.
PrivateCameraPresentOutcome present_private_camera_frame(OpenXRRuntime& runtime,
    const CameraRenderReceipt* receipt, VkImage image, std::span<const VkSemaphore> waits) noexcept;

} // namespace detroitvr
