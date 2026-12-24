#pragma once

#include <atomic>

namespace detroitvr {

class DeferredRuntimeStartup {
public:
    enum class Phase { Idle, Starting, Ready, Failed };

    bool try_begin() noexcept {
        auto expected = Phase::Idle;
        return m_phase.compare_exchange_strong(expected, Phase::Starting, std::memory_order_acq_rel);
    }

    void complete(bool succeeded) noexcept {
        auto expected = Phase::Starting;
        (void)m_phase.compare_exchange_strong(expected, succeeded ? Phase::Ready : Phase::Failed,
            std::memory_order_release, std::memory_order_relaxed);
    }

    // Ready publishes the entire initialized runtime, not just its session handle.
    Phase phase() const noexcept { return m_phase.load(std::memory_order_acquire); }
    bool ready() const noexcept { return phase() == Phase::Ready; }

private:
    std::atomic<Phase> m_phase{Phase::Idle};
};

} // namespace detroitvr
