#pragma once

#include "PrivateNativeEyeRequest.hpp"
#include "StockViewportPacing.hpp"
#include "StockHud.hpp"
#include "common/QuanticUploadSlice.hpp"
#include "runtime/StockFraming.hpp"

#include <mutex>
#include <vulkan/vulkan.h>

namespace detroitvr {
class StereoCameraRuntime;

// At most two consecutive engine frames share one XR reservation. A stock
// eye never authorizes shader replacement or an unverified present image.
class StockAfrCamera {
public:
    struct Target {
        VkQueue queue{};
        VkSwapchainKHR swapchain{};
        uint64_t generation{}, acquisition{};
        uint32_t width{}, height{}, format{};
        bool same_swapchain(const Target& other) const noexcept;
        bool valid() const noexcept;
    };
    struct MonitorDrain {
        uint64_t rejected_acquire{},current_cut{},saved_cut{};
    };
    struct Ready {
        CameraRenderReceipt receipt;
        NativeCameraPreparations::Snapshot preparation;
        QuanticUploadSlice upload;
        Target previous_present;
        const char* rejection{};
        bool right_image_conflict{};
        // Desktop only. Never a camera identity for this image's XR receipt.
        MonitorDrain monitor{};
    };
    void update_target(const Target& target);
    void retire_target(VkSwapchainKHR swapchain);
    bool begin(StereoCameraRuntime& runtime,const NativeCameraOwnership::Identity& frame,CameraRenderPose& pose);
    bool cancel(const NativeCameraOwnership::Identity& frame,const CameraRenderPose& pose);
    std::optional<StockNativeRenderView> select(StereoCameraRuntime& runtime,const NativeCameraOwnership::Identity& camera,
        CameraRenderPose& pose,const stereo::Matrix4& view,float units_per_meter,uint8_t history_reset=0,
        std::optional<CameraRenderLease>* restart_lease=nullptr);
    PrivateNativeEyeRequest claim(const NativeCameraCullingInput& input);
    bool complete(const PrivateNativeEyeRequest& request,const NativeLateEyeFrustum::AppliedEye& eye);
    bool owns(const NativeCameraPreparations::Snapshot& preparation);
    NativeCameraPreparations::Snapshot uploaded(const NativeCameraOwnership::Table& table,const QuanticUploadSlice& upload,
        const StockViewportPublication& publication,std::optional<CameraRenderLease>& lease,
        StockHudLens* hud=nullptr);
    // One attempt at the selected acquisition. The caller still
    // validates the tagged draw and the original terminal store/wait.
    std::optional<Ready> take(const Target& target,const NativeCameraPreparation* submitted_left);
    // Null while either of Detroit's queued presents may contain a partial eye.
    // A true result requests a visibly marked, clean desktop recovery image.
    std::optional<bool> panel_for(const Target& target);
    uint64_t spectator_cut(const Target& target,bool* draining=nullptr);
    void panel_presented(const Target& target);
    void missed_eye(const Ready& frame);

private:
    struct Reservation {
        CameraFrameKey key;
        CameraRenderPose pose;
        Target target;
        std::optional<NativeCameraOwnership::Identity> camera;
        std::optional<StockNativeRenderView> view;
        PrivateNativeEyeRequest request;
        NativeCameraPreparations::Snapshot applied;
        std::optional<QuanticUploadSlice> upload;
        enum class UploadFailure { None, ImageConflict, Other };
        UploadFailure upload_failure{};
        uint64_t pair{}, cut{}, expected_acquire{};
        StockFraming framing{StockFraming::Full};
        uint8_t history_reset{};
        uint64_t outgoing_cut{};
        bool deferred_left{};
        StockHudTuning hud{};
    };
    struct Epoch {
        uint64_t frontend{}, lifetime{}, backend{}, camera{}, camera_lifetime{}, session{}, space{};
        Target target;
        StockFraming framing{StockFraming::Full};
        StockCameraTuning calibration{};
        bool matches(const Epoch& other) const noexcept;
    };
    Reservation* find(const CameraFrameKey& key) noexcept;
    struct LeftPresent {uint64_t schedule{},acquisition{};Target target;};
    std::mutex m_mutex;
    std::optional<Target> m_target;
    std::optional<Target> m_last_modified;
    std::optional<Target> m_last_candidate;
    bool m_drain_for_panel{};
    MonitorDrain m_monitor{};
    std::optional<Epoch> m_epoch;
    // Active and prefetched schedules can each own both camera placements
    // before the first pair's last Present has drained.
    std::array<std::optional<Reservation>,4> m_pending;
    std::optional<LeftPresent> m_left_present;
    struct Rig {
        stereo::Matrix4 view;
        uint64_t schedule, pair, cut;
        uint32_t frame;
        float scale;
        uint8_t history_reset{};
        bool completed{};
        std::optional<stereo::Matrix4> previous;
        std::optional<stereo::Matrix4> damp_from;
        StockHudTuning hud{};
    };
    // Only the last authored tick is a one-tick motion reference. It is
    // never the applied (head-tracked) transform or an eye history source.
    std::optional<Rig> m_left_rig, m_right_sample;
    std::array<StockRenderBank::History,2> m_history{};
    StockViewportPacing m_upload_pacing;
    uint64_t m_cut{};
};
} // namespace detroitvr
