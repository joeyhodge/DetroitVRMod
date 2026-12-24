#pragma once

#include "NativeCameraOwnership.hpp"
#include "NativeDisplayCamera.hpp"

#include <cstring>

namespace detroitvr {

struct CameraRenderPose;
class CameraRenderLease;
struct NativeCameraCullingInput;

// Current and previous values for one selected stock lane, not a second
// simulation. The native component has already supplied the tracked view.
struct StockRenderBank {
    using Sources=std::array<stereo::Matrix4,6>;
    struct History {
        uint64_t cut{};
        uint32_t eye{},frame{};
        stereo::Matrix4 projection{}, jittered{}, view{};
    };
    Sources before{},after{};
    uint32_t eye{};

    static StockRenderBank make(const Sources& original,uint32_t index,
        const stereo::Matrix4& projection,const stereo::Matrix4& jittered,
        uint64_t cut,uint32_t frame,const History* previous) noexcept {
        StockRenderBank bank{original,original,index};
        const bool contiguous=previous && cut && previous->cut==cut && previous->eye==index &&
            previous->frame && previous->frame<frame && frame-previous->frame==2;
        bank.after[0]=projection;
        bank.after[1]=jittered;
        bank.after[2]=contiguous ? previous->projection : projection;
        bank.after[3]=contiguous ? previous->jittered : jittered;
        bank.after[5]=contiguous ? previous->view : original[4];
        return bank;
    }
};

// An owned pre-selection snapshot, NOT permission to modify the camera. These
// are the six FIRST-eye sources copied by pinned 155F10, not camera+16F0 alone.
// The latter is a culling view and is not the packet's source address.
// Production captures this state only after the full native outer preparation,
// not at the earlier inner matrix-builder return before bounds/cell work.
struct NativeCameraPreparedState {
    inline static constexpr std::array<size_t,6> camera_offsets{0x1090,0x1250,0x1150,0x12d0,0x1d0,0xf90};
    inline static constexpr std::array<size_t,6> packet_offsets{0x50,0x110,0x190,0x210,0x290,0x350};
    std::array<stereo::Matrix4,6> packet_sources{};
    // Captured at the original mono culling-builder entry, after the render
    // loop. Equality at full outer return proves source separation only, not
    // an applied HMD culling volume or a GPU/history admission.
    std::optional<std::array<stereo::Matrix4,6>> render_sources_before_culling;
    // Actual component V/P on return from that SAME original culling call.
    // Full outer completion must contain the exact values in viewport16F0/1730.
    std::optional<std::array<stereo::Matrix4,2>> culling_builder_matrices;
    // Owned ORIGINAL arguments/data captured before that math call. It is not
    // an applied culling camera; completion deep-copies only a matching scope.
    std::shared_ptr<const NativeCameraCullingInput> early_culling_input;
    // Present only once the guarded native publication AND both original
    // placement consumers have run. Still not a worker-drain/image receipt.
    std::optional<uint32_t> applied_placement_eye;
    std::optional<std::array<stereo::Matrix4,2>> applied_render_projections;
    std::optional<StockRenderBank> stock_bank;
    bool rendering_sources_unchanged() const {
        return render_sources_before_culling && *render_sources_before_culling==packet_sources;
    }
    bool rendering_sources_verified() const {
        if(!stock_bank) return rendering_sources_unchanged();
        const auto& bank=*stock_bank;
        return bank.eye<2 && applied_placement_eye==bank.eye && early_culling_input &&
            render_sources_before_culling==bank.before && bank.after==packet_sources &&
            bank.before[4]==bank.after[4] && applied_render_projections &&
            (*applied_render_projections)[0]==bank.after[1] && (*applied_render_projections)[1]==bank.after[0];
    }
    uint64_t component{}, settings{};
    stereo::Matrix4 native_view{}, native_projection{}, component_projection{}, alternate_projection{};
    std::array<float,60> component_frustum{}, primary_frustum{};
    uint8_t native_stereo{}, history_reset{}, history_reset_before{};
    // Present only when the original primary-display list and this frame's
    // prepared viewport array agree before AND after native preparation.
    std::optional<NativeDisplayCamera> display_camera;
    bool culling_matrices_published() const {
        return culling_builder_matrices && (*culling_builder_matrices)[0]==native_view &&
            (*culling_builder_matrices)[1]==native_projection;
    }
};

struct NativeCameraPreparation {
    NativeCameraOwnership::Identity source;
    uint64_t sequence{}, thread{};
    // Null for a flat run or when OpenXR had no valid early sample. No late
    // upload/Present may replace it with a different pose from a global slot.
    std::shared_ptr<const CameraRenderPose> pose;
    NativeCameraPreparedState state;

    bool matches(const NativeCameraOwnership::Identity& identity, std::span<const std::byte> packet) const {
        if (!sequence || !thread || !NativeCameraOwnership::same_camera_frame(source,identity) ||
            packet.size()!=stereo::kQuanticCameraPacketSize) return false;
        uint32_t frame{}; std::memcpy(&frame,packet.data()+0x28,4);
        if (frame!=source.cpu_frame) return false;
        for (size_t n{}; n<state.packet_sources.size(); ++n)
            if (std::memcmp(state.packet_sources[n].data(),packet.data()+state.packet_offsets[n],64)!=0) return false;
        return true;
    }
};

// Bounded native frame/preparation journal. Construction lifetimes and frame
// scopes come from NativeCameraOwnership, never equal matrix values or parity.
// Held snapshots survive queued work; address lookup does not survive reuse.
class NativeCameraPreparations {
public:
    using Identity = NativeCameraOwnership::Identity;
    using Snapshot = std::shared_ptr<const NativeCameraPreparation>;
    struct Ticket { Identity source; uint64_t sequence{}, thread{}; };
    bool begin_frame(Identity frame, uint64_t thread, const CameraRenderPose* pose);
    bool end_frame(Identity frame, uint64_t thread);
    Ticket begin_camera(Identity source, uint64_t thread);
    bool restart_stock_pose(const Ticket&,const CameraRenderPose& previous,const CameraRenderPose& replacement,
        const CameraRenderLease& lease);
    Snapshot complete(const Ticket& ticket, const NativeCameraPreparedState& state);
    Snapshot find(Identity source) const;
    Snapshot primary(Identity frame, const NativeDisplayCamera& display) const;
    Snapshot match(Identity source, std::span<const std::byte> packet) const;
    void retire_camera(uint64_t camera);
    void retire_frontend(uint64_t frontend);
    void invalidate();
    bool healthy() const;
    size_t retained_preparations() const;
private:
    struct Frame {
        Identity identity;
        uint64_t thread{};
        bool active{};
        std::shared_ptr<const CameraRenderPose> pose;
        Ticket pending;
        std::map<uint64_t,Snapshot> cameras;
        bool restarted{};
    };
    static bool same_frame(const Identity& a, const Identity& b);
    mutable std::mutex m_mutex;
    std::map<uint64_t,Frame> m_frames;
    uint64_t m_sequence{};
    bool m_failed{};
};

} // namespace detroitvr
