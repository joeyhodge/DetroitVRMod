#pragma once

#include <atomic>
#include <mutex>
#include <shared_mutex>

namespace detroitvr {

// Native trampolines remain process-lifetime; the runtime/resources they
// borrow do not. Stop new observations and drain current borrows before their
// owner is destroyed. Never hold a lease while calling the original engine.
class NativeCameraCallbackLifetime {
public:
    using Lease = std::shared_lock<std::shared_mutex>;
    bool start() noexcept {
        auto expected = State::Unarmed;
        return m_state.compare_exchange_strong(expected, State::Open, std::memory_order_acq_rel);
    }
    Lease borrow() {
        if (m_state.load(std::memory_order_acquire) != State::Open) return {};
        Lease lease(m_mutex);
        if (m_state.load(std::memory_order_acquire) != State::Open) return {};
        return lease;
    }
    // Safe from a callback: no attempt to drain our own outstanding lease.
    void reject() noexcept { m_state.store(State::Retired, std::memory_order_release); }
    // The returned lock covers clearing borrowed pointers, before destruction
    // of their owner begins. This method must not be called from an observer.
    std::unique_lock<std::shared_mutex> retire() {
        reject();
        return std::unique_lock<std::shared_mutex>(m_mutex);
    }
private:
    enum class State { Unarmed, Open, Retired };
    std::atomic<State> m_state{State::Unarmed};
    std::shared_mutex m_mutex;
};

} // namespace detroitvr
