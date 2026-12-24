#pragma once

#include "NativeCameraPreparation.hpp"
#include "NativeCameraCullingPlan.hpp"
#include "NativeCameraVisibility.hpp"
#include "PrivateCameraResources.hpp"
#include "PrivateCameraSourceFrame.hpp"

namespace detroitvr {

// The native -> GPU source adapter. The caller selects a camera using proven
// primary-display membership; this class NEVER picks the first camera/table member.
// Display-list membership is not a claim that the final image contains this view.
// A scheduled early pose AND its original pre-culling input are required, not
// the read-only cached sample or a later reconstruction of original arguments.
// Preparation is not draw admission: generated index coverage, applied culling,
// temporal resource ownership and final-image proof are still required.
class PrivateNativeCameraFrame {
public:
    struct Parameters {
        stereo::Matrix4 camera_basis{};
        float world_units_per_meter{};
        stereo::CameraProjectionPolicy projection{stereo::CameraProjectionPolicy::RuntimeFov};
        std::array<stereo::PrivateEyeCamera,2> previous_eyes;
        bool reset_history{};
    };
    enum class Result {
        Prepared, InvalidSource, WrongNativeOwner, WrongDisplayOwner, MissingEarlyPose, MissingEarlyCullingInput,
        UnverifiedUpload, MissingViewportMembership, AmbiguousPreparation,
        CameraPreparationFailed, EarlyCullingFamilyMismatch, MissingNativeVisibility,
    };
    Result begin(const PrivateCameraResources::CameraSource& source,
        NativeCameraPreparations::Snapshot selected, const Parameters& parameters,
        stereo::PreparedQuanticFrame& output, std::array<XrFovf,2>& rendered_fovs);
    Result pass(const PrivateCameraResources::CameraSource& source,
        stereo::PreparedQuanticFrame& output, std::array<XrFovf,2>& rendered_fovs);
    void reset();
    bool open() const {
        return m_stream.open() && m_preparation != nullptr && m_culling_plan.has_value() && !m_visibility_owners.empty();
    }
    NativeCameraPreparations::Snapshot preparation() const { return m_preparation; }
    std::span<const uint32_t> viewport_records() const { return m_stream.viewport_records(); }
    PrivateCameraSourceIdentity source_identity() const { return m_identity; }
    // Prepared camera values only, never an applied native visibility receipt.
    const NativeCameraCullingPlan* culling_plan() const {return m_culling_plan ? &*m_culling_plan : nullptr;}
    bool visibility_current() const {
        return !m_visibility_owners.empty() && std::all_of(m_visibility_owners.begin(),m_visibility_owners.end(),[&](const auto& owner) {
            const auto completed=owner ? owner->completed() : nullptr;
            return completed && completed->preparation==m_preparation;
        });
    }
    bool original_workers_drained() const {
        return !m_visibility_owners.empty() && std::all_of(m_visibility_owners.begin(),m_visibility_owners.end(),[](const auto& owner) {
            return owner && owner->original_workers_drained();
        });
    }

private:
    PrivateCameraSourceStream m_stream;
    NativeCameraPreparations::Snapshot m_preparation;
    PrivateCameraSourceIdentity m_identity{};
    std::optional<NativeCameraCullingPlan> m_culling_plan;
    std::vector<std::shared_ptr<const NativeCameraVisibility>> m_visibility_owners;
    bool m_reset_history{};
};

} // namespace detroitvr
