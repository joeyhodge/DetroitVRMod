#pragma once

#include "NativeCameraOwnership.hpp"
#include "NativeCameraQueue.hpp"
#include "NativeCameraVisibility.hpp"
#include "PrivateNativeEyeRequest.hpp"
#include "StockViewportPacing.hpp"
#include "common/QuanticUploadSlice.hpp"
#include <functional>

namespace detroitvr {

// Default route is read-only native provenance. No live stereo admission or
// inference of camera lifetime from a pointer.
class PrivateCameraResources;
struct CameraRenderPose;
enum class PrivateNativeObserverState { Unarmed, IdentityMismatch, HookFailure, Observing, ObservationFailure, Stopped };
PrivateNativeObserverState private_native_observer_state() noexcept;
const char* private_native_observer_state_name(PrivateNativeObserverState state) noexcept;
using PrivateNativePoseSampler = std::function<bool(const NativeCameraOwnership::Identity&, CameraRenderPose&)>;
using PrivateNativePoseCanceller = std::function<bool(const NativeCameraOwnership::Identity&, const CameraRenderPose&)>;
using PrivateNativePoseClaim = std::function<bool(const NativeCameraPreparations::Snapshot&)>;
using StockMissedTick = std::function<void(const NativeCameraOwnership::Identity&,bool eligible)>;
// Internal renderer owner only (not a TOML flag). The provider must reserve
// the eye and prepare its downstream recording route before permitting writes.
using PrivateNativeEarlyEyeProvider = std::function<PrivateNativeEyeRequest(const NativeCameraCullingInput&)>;
// Return true only if the camera/history/renderer owner took this exact eye.
using PrivateNativeLateEyeCompletion = std::function<bool(const PrivateNativeEyeRequest&, const NativeLateEyeFrustum::AppliedEye&)>;
using NativeViewportUploadObserver = std::function<void(const NativeCameraOwnership::Table&, const QuanticUploadSlice&,
    const StockViewportPublication&)>;
using StockRenderViewGate = std::function<std::optional<StockNativeRenderView>(
    const NativeCameraOwnership::Identity&, CameraRenderPose&, const stereo::Matrix4&,uint8_t,
    std::optional<CameraRenderLease>&)>;
void arm_private_native_camera_observer(PrivateCameraResources* resources = nullptr,
    PrivateNativePoseSampler sample_pose = {}, PrivateNativePoseCanceller cancel_pose = {},
    PrivateNativePoseClaim pose_claimed = {},
    PrivateNativeLateEyeCompletion late_completed = {}, PrivateNativeEarlyEyeProvider early_eye = {},
    NativeViewportUploadObserver viewport_uploaded = {}, StockRenderViewGate stock_render_view = {},
    bool preflight_stock_visibility = false,StockMissedTick missed_tick = {});
// Called by the runtime/resource owner before member destruction, outside an
// observer callback. Leaves process-lifetime passthrough trampolines installed.
void stop_private_native_camera_observer();

struct NativeCameraPass {
    NativeCameraQueue::Snapshot owner;
    QuanticUploadSlice upload;
    std::array<std::byte,stereo::kQuanticCameraPacketSize> packet;
    stereo::QuanticPacketProjection projection{};
};
struct NativeCameraViewport {
    NativeCameraQueue::TableSnapshot owner;
    QuanticUploadSlice upload;
    uint64_t renderer{}, producer{};
};
struct NativeCameraTemporal {
    NativeCameraQueue::Snapshot owner;
    QuanticUploadSlice upload;
    std::array<std::byte,496> constants;
    uint64_t renderer{}, packet{}, map_return{}, unmap_return{};
};

// These return owned copies only. Neither accessor issues a camera-lifetime,
// culling-applied or final-image proof.
NativeCameraOwnership::Snapshot private_native_camera_snapshot(uint64_t packet,std::span<const std::byte> bytes);
NativeCameraQueue::Snapshot private_native_installed_camera(uint64_t renderer,uint64_t packet,std::span<const std::byte> bytes);
std::optional<NativeCullingSnapshot> private_native_culling_snapshot(const NativeCameraOwnership::Identity& selection);

} // namespace detroitvr
