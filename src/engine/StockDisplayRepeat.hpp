#pragma once

#include "NativeCameraOwnership.hpp"
#include "runtime/CameraRenderIdentity.hpp"
#include "runtime/StockDisplayMode.hpp"

namespace detroitvr {

// A render tick is not a simulation tick. This capability exists only on the
// thread inside the original display callback, while it prepares a second
// view. Neither the next gameplay update nor a graphics worker can borrow it.
struct StockDisplayRepeat {
    using Identity=NativeCameraOwnership::Identity;
    Identity left{};
    uint64_t schedule{}, batch{};
    stereo::Matrix4 authored{};
    uint32_t candidates{};
    bool matched{};
    std::optional<CameraRenderLease> right_lease;
    CameraFrameKey right_frame{};

    // Render ticks and WSI acquisitions still advance separately. Bind the
    // simulation witness to the right render lease, never to the latest pair.
    bool publish() const noexcept {
        if(!matched || candidates!=1 || !right_lease || !right_lease->current()) return false;
        auto& state=*right_lease->m_state;
        if(state.eye!=1 || state.domain!=CameraLeaseDomain::StockOpenXR ||
           state.pose.schedule!=schedule || state.key!=right_frame) return false;
        uint64_t empty{};
        return state.display_batch.compare_exchange_strong(empty,batch,std::memory_order_release);
    }

    static inline auto& required=stock_synced_sequential;

    bool accept(const Identity& right,uint64_t reservation,const stereo::Matrix4& view) noexcept {
        if(++candidates!=1 || !batch || !reservation || schedule!=reservation ||
            !left.cpu_frame || left.cpu_frame==UINT32_MAX || right.cpu_frame!=left.cpu_frame+1 ||
            !left.frame_scope || right.frame_scope<=left.frame_scope ||
            !left.frontend || left.frontend!=right.frontend ||
            !left.backend || left.backend!=right.backend ||
            !left.allocation || left.allocation!=right.allocation ||
            !left.camera || left.camera!=right.camera ||
            !left.camera_lifetime || left.camera_lifetime!=right.camera_lifetime ||
            view!=authored) return false;
        right_frame={right.frontend,right.allocation,right.frame_scope,right.backend,right.cpu_frame};
        return matched=true;
    }

    static inline thread_local StockDisplayRepeat* current{};
    struct Scope {
        explicit Scope(StockDisplayRepeat& repeat) noexcept : previous(current) {
            if(previous) ++previous->candidates;
            current=previous ? nullptr : &repeat;
        }
        ~Scope() { current=previous; }
        Scope(const Scope&)=delete;
        StockDisplayRepeat* previous;
    };
};

} // namespace detroitvr
