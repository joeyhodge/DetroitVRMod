#pragma once

#include "NativeCameraOwnership.hpp"
#include "NativeDisplayCamera.hpp"
#include "NativeCullingScratch.hpp"
#include "NativeCameraMathEnvironment.hpp"
#include "StockNativeRenderView.hpp"

namespace detroitvr {
struct CameraRenderPose;

// Captured BEFORE the original culling math, inside its matched outer/inner
// scope. Addresses are identities only, not permission to dereference later.
// Publication is delayed until the full outer preparation verifies ownership.
struct NativeCameraCullingInput {
    NativeCameraOwnership::Identity source;
    uint64_t preparation{}, thread{}, component{}, settings{}, primary_frustum{};
    // Original volatile RCX, unused by16A7E0. It is NOT a native object pointer.
    uint64_t unused_first{};
    uint64_t culling_return{};
    NativeDisplayCamera display;
    NativeCameraMathEnvironment environment;
    std::shared_ptr<const CameraRenderPose> pose;
    std::array<stereo::Matrix4,6> renderer_sources{};
    // Stock/probe. renderer_sources[4] remains the authored culling-plan basis.
    std::optional<StockNativeRenderView> stock_render_view;
    std::array<std::byte,NativeCullingScratch::component_size> component_bytes{};
    std::array<std::byte,NativeCullingScratch::settings_size> settings_bytes{};
    float original_aspect{}, original_vertical_fov{};
    std::optional<float> component_far_override;
    uint8_t native_stereo{}, alternate{}, history_reset_before{};
};

// Value validation, not native application/worker/GPU authorization.
bool valid_native_culling_input(const NativeCameraCullingInput& input) noexcept;

} // namespace detroitvr
