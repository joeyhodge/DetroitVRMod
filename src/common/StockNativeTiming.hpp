#pragma once
#include <atomic>
#include <chrono>
#include <cstdint>

namespace detroitvr::native_timing {
// Slow pipeline creation can overlap a missing camera tick. Keep separate
// interval peaks for the original driver call and our optional replacements.
// These are wall times from possibly different threads, never additive.
struct Peak {
    std::atomic_uint64_t us{};
    void record(std::chrono::steady_clock::duration span) noexcept {
        const auto elapsed=std::chrono::duration_cast<std::chrono::microseconds>(span).count();
        if(elapsed<10000) return;
        auto old=us.load(std::memory_order_relaxed);
        while(old<uint64_t(elapsed) && !us.compare_exchange_weak(old,uint64_t(elapsed),std::memory_order_relaxed)) {}
    }
    uint64_t take() noexcept {return us.exchange(0,std::memory_order_relaxed);}
};
inline Peak game,packed,multiview;
}
