#pragma once

#include "PrivateCameraPresentBridge.hpp"
#include "engine/PrivateCameraRecordingOwner.hpp"

#include <mutex>

namespace detroitvr {

enum class StereoMethod { Mono, Afr, SameState };

// The present-side owner of the new modes. A mode request must never enter a
// legacy replay or mono fallback while native admission/output is incomplete.
class StereoFrameCoordinator {
public:
    enum class Blocker { None, NativeAdmission, FinalImage, WrongCadence, Capture, Submission };
    struct Status {
        StereoMethod requested{StereoMethod::Mono};
        Blocker blocker{Blocker::None};
        uint64_t accepted{}, rejected{};
        bool projection_submitted{};
        bool ui_submitted{};
    };

    void configure(StereoMethod method);
    PrivateCameraPresentOutcome present(OpenXRRuntime& runtime,
        const PrivateCameraRecordingOwner::PresentFrame& frame, VkImage image,
        std::span<const VkSemaphore> waits, bool source_ready = true) noexcept;
    Status status() const;
    static const char* name(StereoMethod method) noexcept;
    static const char* name(Blocker blocker) noexcept;

private:
    mutable std::mutex m_mutex;
    Status m_status;
};

} // namespace detroitvr
