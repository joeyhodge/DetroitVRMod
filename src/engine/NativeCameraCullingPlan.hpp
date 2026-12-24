#pragma once

#include "NativeCameraCullingInput.hpp"
#include "common/PrivateSsrRayConstants.hpp"
#include "runtime/PrivateCameraPoseMapping.hpp"

namespace detroitvr {

// Pre-visibility camera values from the ONE early reservation. This plan can
// be computed at the native culling entry, before packet/upload construction.
// It is not a culling-applied receipt or an asynchronous native-object lease.
class NativeCameraCullingPlan {
public:
    bool prepare(const NativeCameraCullingInput& input, const PrivateCameraMapping& mapping);
    bool prepare_math(uint32_t eye, NativeCullingScratch& scratch) const noexcept;
    bool matches(const NativeCameraCullingInput& input) const noexcept;
    bool matches_applied_render(const NativeCameraPreparation& native, uint32_t eye) const noexcept;
    // Prepare values only after matching the applied render lens. The caller
    // still owns the original B52 binding and the same-eye GPU inputs.
    bool prepare_ssr_ray_reset(const NativeCameraPreparation& native, uint32_t eye,
        std::span<const std::byte> constants, PrivateSsrRayConstants& output) const noexcept;
    void reset() noexcept {m_input.reset();m_family={};m_fovs={};}
    const NativeCameraCullingInput* input() const noexcept {return m_input.get();}
    const stereo::PrivateCameraFamily* family() const noexcept {return m_input ? &m_family : nullptr;}
    const std::array<XrFovf,2>& rendered_fovs() const noexcept {return m_fovs;}
    bool matches_viewports(const stereo::PreparedQuanticFrame& frame, std::span<const uint32_t> records,
        std::span<const stereo::QuanticProjectionBranch> branches) const noexcept;
    bool matches_passes(const stereo::PreparedQuanticFrame& frame, stereo::QuanticProjectionBranch branch) const noexcept;
private:
    std::shared_ptr<const NativeCameraCullingInput> m_input;
    stereo::PrivateCameraFamily m_family{};
    std::array<XrFovf,2> m_fovs{};
};

} // namespace detroitvr
