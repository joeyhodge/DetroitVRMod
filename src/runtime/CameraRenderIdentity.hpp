#pragma once

#include "StockFraming.hpp"

#include "common/PrivateProjectionPath.hpp"

#include <openxr/openxr.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>

namespace detroitvr {

// One atomic xrLocateViews sample. Raw views are in LOCAL space, relative
// poses in the recentered camera basis. Never substitute a newer sample when
// copying an already rendered image. No pointers to runtime-owned storage.
struct CameraRenderPose {
    uint64_t session_epoch{};
    uint64_t space_epoch{};
    uint64_t sequence{};
    XrTime display_time{};
    XrViewStateFlags flags{};
    std::array<XrView, 2> views{};
    std::array<XrPosef, 2> relative_poses{};
    // Nonzero for an owned reservation. Delivery-paced rendering samples
    // tracking before its xrWaitFrame, unlike an already begun XR frame.
    // This is timing provenance, NOT camera admission or final-image proof.
    uint64_t schedule{};
    StockCameraTuning calibration{};
    float mono_hud_fit{1.f}; // common visible reading area, before the two optical crops
};

struct CameraFrameKey {
    uint64_t frontend{}, lifetime{}, scope{}, backend{}, engine_frame{};
    bool operator==(const CameraFrameKey&) const = default;
};

bool same_camera_render_pose(const CameraRenderPose& a, const CameraRenderPose& b) noexcept;

bool valid_camera_render_pose(const CameraRenderPose& pose) noexcept;
bool make_camera_render_pose(uint64_t session_epoch, uint64_t space_epoch,
    uint64_t sequence, XrTime display_time, XrViewStateFlags flags,
    const std::array<XrView, 2>& views, const XrPosef& center_baseline,
    CameraRenderPose& output) noexcept;
bool camera_center_pose(const std::array<XrView, 2>& views, XrPosef& output) noexcept;

enum class CameraRenderCadence { SameSimulation, AlternateSimulation };
enum class CameraLeaseDomain { OpenXR, DesktopProbe, StockOpenXR };

// A live capability issued by a frame owner, not by a pose snapshot. The
// separate desktop domain cannot satisfy an OpenXR lease check.
class CameraRenderLease {
public:
    // Diagnostic only. A callback can finish after its lease was revoked;
    // publish to that lease, never to a "current right eye" global.
    enum class Milestone : size_t { Applied, Uploaded, Draw, Presented, Count };
    void note_right(Milestone stage) const noexcept {
        if(!m_state || m_state->domain!=CameraLeaseDomain::StockOpenXR || m_state->eye!=1 ||
            stage>=Milestone::Count) return;
        auto& value=m_state->reached[static_cast<size_t>(stage)];
        if(value.load(std::memory_order_relaxed)) return;
        const auto us=std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
        int64_t empty{};
        value.compare_exchange_strong(empty,us,std::memory_order_relaxed);
    }
    bool current() const noexcept {
        return m_state && m_state->live.load(std::memory_order_acquire);
    }
    bool matches(const CameraFrameKey& key,const CameraRenderPose& pose,CameraRenderCadence cadence,uint32_t eye,
        CameraLeaseDomain domain = CameraLeaseDomain::OpenXR) const noexcept {
        return current() && identifies(key,pose,cadence,eye,domain);
    }
    bool permits_stock_restart(const CameraFrameKey& key,const CameraRenderPose& previous,
        const CameraRenderPose& replacement) const noexcept {
        return previous.schedule && matches(key,replacement,CameraRenderCadence::AlternateSimulation,
            0,CameraLeaseDomain::StockOpenXR) && m_state->restart_from==previous.schedule &&
            (replacement.display_time==previous.display_time ||
                (m_state->renewable_time && replacement.display_time>previous.display_time));
    }
    // Attribution of work already issued survives revocation; authority to
    // apply a new eye or submit its image does not.
    bool identifies(const CameraFrameKey& key,const CameraRenderPose& pose,CameraRenderCadence cadence,uint32_t eye,
        CameraLeaseDomain domain) const noexcept {
        return m_state && m_state->key==key && m_state->cadence==cadence && m_state->eye==eye &&
            m_state->domain==domain && same_camera_render_pose(m_state->pose,pose);
    }
private:
    friend class OpenXRRuntime;
    friend class StockNativeEyeProbe;
    friend struct StockDisplayRepeat;
    struct State {
        State(CameraFrameKey k,const CameraRenderPose& p,CameraRenderCadence c,uint32_t e,
            CameraLeaseDomain d = CameraLeaseDomain::OpenXR,uint64_t prior=0,bool renewed=false)
            : key(k),pose(p),cadence(c),eye(e),domain(d),restart_from(prior),renewable_time(renewed) {}
        const CameraFrameKey key;
        const CameraRenderPose pose;
        const CameraRenderCadence cadence;
        const uint32_t eye;
        const CameraLeaseDomain domain;
        const uint64_t restart_from;
        const bool renewable_time;
        // Published only after a second view returns to its original display callback.
        std::atomic<uint64_t> display_batch{};
        std::array<std::atomic<int64_t>,static_cast<size_t>(Milestone::Count)> reached{};
        std::atomic_bool live{true};
    };
    explicit CameraRenderLease(std::shared_ptr<State> state) : m_state(std::move(state)) {}
    std::shared_ptr<State> m_state;
};

// Issued only after the renderer's private camera family reaches its final
// scene image. A shader ABI match or a count of differing pixels is not a
// producer/camera/image receipt. All handle fields have independent generations.
struct CameraRenderReceipt {
    CameraRenderPose pose{};
    XrFovf rendered_fov{};
    CameraRenderCadence cadence{CameraRenderCadence::AlternateSimulation};
    uint64_t pair{};
    uint64_t engine_frame{};
    uint64_t camera_owner{};
    uint64_t camera_generation{};
    uint64_t recording_transaction{};
    uint64_t queue{};
    uint64_t submit_sequence{};
    uint64_t swapchain{};
    uint64_t swapchain_generation{};
    uint64_t acquire_sequence{};
    uint64_t image{};
    uint32_t image_index{};
    uint32_t width{};
    uint32_t height{};
    uint32_t format{};
    uint32_t eye{};
    // Actual final-image lineage, independent of WSI acquisition. These are
    // required when two same-state passes reuse one acquired desktop image.
    uint64_t image_generation{}, output_version{}, output_execution{};
    // Filled from the sealed applied-eye context, not from input key events.
    uint64_t camera_cut{};
    PrivateProjectionPath projection_path;
    // Original renderer: these are the tagged B44 writer and its world draw,
    // not a claim that any private reflection/temporal commands ran.
    PrivateProjectionPath::Point stock_matrix_writer, stock_world_draw;
    bool stock_shared_pose{};
    bool stock_scene() const noexcept { return stock_matrix_writer.present() && stock_world_draw.present(); }
};

inline constexpr XrDuration maximum_projection_pair_age = 100'000'000;
bool stock_afr_can_follow(const CameraRenderReceipt& left, const CameraRenderPose& right_pose,
    uint64_t right_frame, uint64_t right_acquire) noexcept;

enum class CameraPairResult { Rejected, PendingLeft, Complete };

// Metadata only. The caller makes image bytes durable BEFORE commit(). No
// shared "current eye" or pose lookup is performed by this class. One pending
// pair, monotonically ordered render receipts, bounded memory. On discontinuity
// discard pending and completed images in the caller as well as reset().
class CameraRenderPair {
public:
    CameraPairResult inspect(const CameraRenderReceipt& receipt) const noexcept;
    CameraPairResult commit(const CameraRenderReceipt& receipt) noexcept;
    // Preserve acquisition and pair monotonicity without manufacturing a
    // second pass. The source owner validates the atlas tiles or Mono view.
    bool retire_single_source(const CameraRenderReceipt& receipt) noexcept;
    bool retire_before_cut(uint64_t cut) noexcept;
    void reset() noexcept;
    const std::optional<CameraRenderReceipt>& pending_left() const noexcept {return m_left;}
    const std::optional<std::array<CameraRenderReceipt, 2>>& complete() const noexcept { return m_complete; }
private:
    std::optional<CameraRenderReceipt> m_left{};
    std::optional<std::array<CameraRenderReceipt, 2>> m_complete{};
    uint64_t m_last_pair{};
    uint64_t m_last_acquire{};
    uint64_t m_cut{};
};

} // namespace detroitvr
