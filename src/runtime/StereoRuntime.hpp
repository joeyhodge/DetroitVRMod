#pragma once

#include "runtime/CameraRenderIdentity.hpp"
#include "runtime/LiveControls.hpp"
#include "runtime/GameVulkanCopyContext.hpp"
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <optional>

namespace detroitvr {

enum class PrivateSceneCaptureResult {
    RejectedBeforeSubmit,
    Captured,
    // A queue submission was attempted. Do NOT retry the application's binary
    // semaphore waits or fall back to presenting them as if untouched.
    SubmissionUncertain,
};

// Engine camera code consumes frame values, never session handles or loader
// calls. An eye may advance only against the reservation that supplied its pose.
class StereoCameraRuntime {
public:
    virtual ~StereoCameraRuntime() = default;
    enum class StockCut { None, Identity, History, Scale, Rotation, Translation, Count };
    struct AlternateEye {
        CameraRenderLease lease;
        uint64_t pair{};
        uint32_t eye{};
        uint64_t expected_acquire{};
    };
    virtual bool begin_stock_camera_frame(const CameraFrameKey& key,CameraRenderPose& output,StockFraming* framing=nullptr,
        bool defer_left=false) = 0;
    virtual void stock_missed_tick(const CameraFrameKey& key,bool eligible) noexcept = 0;
    virtual void note_stock_cut(StockCut reason) noexcept = 0;
    virtual void note_stock_travel(uint32_t eye) noexcept = 0;
    virtual void note_stock_translation_cut(bool adjacent,bool reference) noexcept = 0;
    virtual StockHudTuning stock_hud_tuning() const noexcept = 0;
    virtual bool abandon_private_camera_frame(const CameraRenderPose& pose, uint64_t engine_frame,bool nonblocking=false,
        bool right_image_conflict=false) = 0;
    virtual std::optional<AlternateEye> claim_private_alternate_eye(const CameraFrameKey& key,const CameraRenderPose& pose,
        uint64_t owner,uint64_t generation,uint64_t cut,VkQueue queue,VkSwapchainKHR swapchain,
        uint64_t swapchain_generation,uint32_t width,uint32_t height,uint32_t format,
        CameraLeaseDomain domain = CameraLeaseDomain::OpenXR, uint64_t previous_acquire = 0,
        CameraRenderPose* cut_restart = nullptr) noexcept = 0;
};

// The presentation backend owns scheduling, synchronization and image
// lifetimes. A submitted copy must not consume the game's waits a second time.
class StereoRuntime : public StereoCameraRuntime {
public:
    // One worker rescans all slots. Preserve a Present, cancellation or
    // camera tick arriving between the scan and the worker going to sleep.
    class StockCopyWake {
    public:
        void notify_one() noexcept {
            {
                std::lock_guard lock{mutex};
                if(posted) return;
                posted=true;
            }
            ready.notify_one();
        }
        bool wait_until(std::chrono::steady_clock::time_point deadline) {
            std::unique_lock lock{mutex};
            if(!ready.wait_until(lock,deadline,[this]{return posted;})) return false;
            posted=false;
            return true;
        }
    private:
        std::mutex mutex;
        std::condition_variable ready;
        bool posted{};
    };
    struct StockCopySubmission {
        PrivateSceneCaptureResult result{PrivateSceneCaptureResult::RejectedBeforeSubmit};
        VkSemaphore present_ready{};
        std::atomic<int>* present_status{};
        StockCopyWake* wake{};
        void presented(VkResult result) const noexcept {
            if(present_status) present_status->store(result==VK_SUCCESS || result==VK_SUBOPTIMAL_KHR ? 1 : -1,
                std::memory_order_release);
            if(wake) wake->notify_one();
        }
    };
    struct StockDisplayImage {
        VkSwapchainKHR swapchain{};
        uint64_t generation{}, acquisition{};
        uint32_t index{};
        VkImage image{};
        VkExtent2D extent{};
        VkFormat format{};
    };
    virtual StockCopySubmission queue_stock_eye_copy(const GameVulkanCopyContext& game,VkImage source_image,
        uint32_t wait_count,const VkSemaphore* waits,const CameraRenderReceipt& receipt,bool spectator_left=false) = 0;
    virtual StockCopySubmission queue_stock_panel_copy(const GameVulkanCopyContext&,const StockDisplayImage&,
        uint32_t wait_count,const VkSemaphore* waits,bool recovery,uint64_t spectator_cut=0) = 0;
    virtual StockCopySubmission queue_stock_spectator(const GameVulkanCopyContext&,const StockDisplayImage&,
        uint32_t wait_count,const VkSemaphore* waits,uint64_t cut,uint64_t right_pair=0,bool world_gap=false,
        uint64_t dropped_left=0) = 0;
    virtual void release_stock_swapchain(VkDevice device,VkSwapchainKHR swapchain) = 0;
    virtual bool hold_stock_world() noexcept = 0;
    virtual void note_stock_grade(uint64_t pair,uint32_t eye,bool immediate) noexcept = 0;
    virtual void note_stock_subtitle(uint64_t pair,uint32_t eye,uint32_t band=0) noexcept = 0;
    virtual void stock_motion_input(LiveControls::Input&) const noexcept {}
    virtual void stock_inspection_input(bool held) noexcept = 0;
    virtual StockFraming cycle_stock_framing(bool backwards=false) noexcept = 0;
    virtual void update_stock_menu(const LiveControls::Update& input) noexcept = 0;
    virtual void request_recenter() noexcept = 0;
    virtual void configure_ui_quad(
        bool enabled,
        bool head_locked,
        float safe_fraction,
        float distance,
        float width,
        float vertical_offset,bool nonblocking=false) = 0;
};
} // namespace detroitvr
