#pragma once

#include <atomic>
#include <cstdint>
#include <optional>

namespace detroitvr {

// Original-call evidence only. Zero counters at an observed return do not
// lock native objects or authorize publishing an eye into the worker pool.
class NativeCameraWorkerDrain {
public:
    enum class Boundary { PreVisibility, MainVisibility, LateVisibility, PrimaryAppend };
    struct Owner {
        uint64_t frontend{}, viewport{}, component{}, scene{}, visibility{}, worker{};
        uint64_t frame_scope{}, camera_lifetime{}, thread{};
        uint32_t cpu_frame{}, jobs{}, holding_thread{}, nesting{};
        bool fast{};
        bool idle() const {return !jobs && !holding_thread && !nesting;}
        bool valid() const {
            return frontend && viewport && component && scene && visibility && worker && frame_scope &&
                camera_lifetime && thread && cpu_frame && idle();
        }
        // A busy entry cannot issue a receipt. A verified return to idle on
        // that very worker can only retire a placement with no late redirects.
        bool busy_to_idle(const Owner& after) const noexcept {
            if(idle() || fast || !after.valid()) return false;
            auto normalized=*this;
            normalized.jobs=normalized.holding_thread=normalized.nesting=0;
            return normalized==after;
        }
        bool locked_without_jobs(const Owner& idle_owner) const noexcept {
            return !jobs && holding_thread && nesting && busy_to_idle(idle_owner);
        }
        bool operator==(const Owner&) const = default;
    };
    explicit NativeCameraWorkerDrain(Owner owner) : m_owner(owner), m_state(owner.valid() ? State::Open : State::Rejected) {}
    const Owner& owner() const {return m_owner;}

    // After a synchronous native return a different job can transiently
    // hold the same worker. Never spin on a different identity or accept
    // a single idle sample after observing contention. Cancellation only.
    template<class Sample>
    bool settled_for_drop(const Owner& busy,Sample sample) const {
        if(!busy.busy_to_idle(m_owner)) return false;
        bool idle=false;
        for(unsigned i=0;i<64;++i) {
            const auto next=sample();
            if(!next || (*next!=m_owner && !next->busy_to_idle(m_owner))) return false;
            if(idle && *next==m_owner) return true;
            idle=*next==m_owner;
        }
        return false;
    }

    bool begin_late(bool idle) noexcept {
        State before=State::Main;
        if(!m_owner.fast && idle && m_state.compare_exchange_strong(before,State::LateActive)) return true;
        reject();return false;
    }
    // Main can return while its worker lock is still nested. Even if the
    // lock is gone by late entry, this placement must never arm a frustum.
    bool defer_locked_main(const Owner& actual) noexcept {
        State before=State::Pre;
        if(actual.locked_without_jobs(m_owner) && m_state.compare_exchange_strong(before,State::DropMainLocked))
            return true;
        reject();return false;
    }
    bool begin_deferred_late_drop(const Owner& actual) noexcept {
        State before=State::DropMainLocked;
        if((actual==m_owner || actual.locked_without_jobs(m_owner)) &&
           m_state.compare_exchange_strong(before,State::DropActive)) return true;
        reject();return false;
    }
    // A busy late entry cannot arm the frustum. Observe the original call
    // and both subsequent returns on a separate, cancellation-only path.
    // No transition from this path can make drained() true.
    bool begin_busy_late_drop(const Owner& observed) noexcept {
        State before=State::Main;
        if(observed.busy_to_idle(m_owner) && m_state.compare_exchange_strong(before,State::DropActive)) return true;
        reject();return false;
    }
    // The original, unmodified late call can return with a lock still held
    // but no jobs. This is NOT an idle return. Defer cancellation until the
    // owned primary append and the outer return both prove idle independently.
    bool defer_locked_late(const Owner& actual) noexcept {
        State before=State::DropActive;
        if(actual.locked_without_jobs(m_owner) &&
            m_state.compare_exchange_strong(before,State::DropLocked)) return true;
        reject();return false;
    }
    bool completed(Boundary boundary, bool idle) noexcept {
        State before=State::Open, after=State::Pre;
        if(boundary==Boundary::MainVisibility) {
            if(m_owner.fast) {reject();return false;}
            before=State::Pre;after=State::Main;
        } else if(boundary==Boundary::LateVisibility) {
            if(m_state==State::DropActive) {before=State::DropActive;after=State::DropReturned;}
            else {before=State::LateActive;after=State::Late;}
        } else if(boundary==Boundary::PrimaryAppend) {
            const auto pending=m_state.load();
            if(pending==State::DropReturned || pending==State::DropLocked) {before=pending;after=State::DropAppended;}
            else {before=m_owner.fast ? State::Pre : State::Late;after=State::Appended;}
        }
        if(idle && m_state.compare_exchange_strong(before,after)) return true;
        reject();return false;
    }
    bool finish(Owner actual) noexcept {
        State before=State::Appended;
        if(actual==m_owner && m_state.compare_exchange_strong(before,State::Closed)) return true;
        reject();return false;
    }
    bool discard_busy_late(const Owner& actual) noexcept {
        State before=State::DropAppended;
        if(actual==m_owner && m_state.compare_exchange_strong(before,State::Discarded)) return true;
        reject();return false;
    }
    // A returned stock worker can be idle even when its primary packet
    // could not be attributed. Retire it without granting a drain receipt.
    bool discard_unmatched_append(const Owner& actual) noexcept {
        State before=State::Late;
        return actual==m_owner && !actual.fast && actual.valid() &&
            m_state.compare_exchange_strong(before,State::Rejected);
    }
    void reject() noexcept {m_state=State::Rejected;}
    bool drained() const noexcept {return m_state==State::Closed;}
    const char* pending_step() const noexcept {
        switch(m_state.load()) {
        case State::Open: return "pre-return";
        case State::Pre: return m_owner.fast ? "fast-append" : "main-return";
        case State::Main: return "late-entry";
        case State::LateActive: return "late-return";
        case State::Late: return "primary-append";
        case State::Appended: return "outer-return";
        case State::DropMainLocked: return "cancel-late-entry";
        case State::DropActive: return "cancel-late-return";
        case State::DropLocked: return "cancel-locked-append";
        case State::DropReturned: return "cancel-append";
        case State::DropAppended: return "cancel-outer";
        case State::Discarded: return "discarded";
        case State::Closed: return "closed";
        case State::Rejected: return "rejected";
        }
        return "unknown";
    }
private:
    enum class State { Open, Pre, Main, LateActive, Late, Appended, Closed, Rejected,
        DropMainLocked, DropActive, DropLocked, DropReturned, DropAppended, Discarded };
    const Owner m_owner;
    std::atomic<State> m_state;
};

} // namespace detroitvr
