#pragma once
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>

namespace detroitvr::native_timing {
// Slow pipeline creation can overlap a missing camera tick. Keep separate
// interval peaks for the original driver call and our optional replacements.
// These are wall times from possibly different threads, never additive.
struct Peak {
    std::atomic_uint64_t us{};
    void record(std::chrono::steady_clock::duration span,int64_t minimum=10000) noexcept {
        const auto elapsed=std::chrono::duration_cast<std::chrono::microseconds>(span).count();
        if(elapsed<minimum) return;
        auto old=us.load(std::memory_order_relaxed);
        while(old<uint64_t(elapsed) && !us.compare_exchange_weak(old,uint64_t(elapsed),std::memory_order_relaxed)) {}
    }
    uint64_t take() noexcept {return us.exchange(0,std::memory_order_relaxed);}
};
inline Peak game,packed,multiview,worker,firstBind;
inline std::atomic_uint queued{},coalesced{},completed{},failed{},claimed{},joined{},ready{};
inline std::atomic_uint noPass{},noLayout{},noModule{},otherSync{};
inline std::atomic_uint helpers{},hits{},misses{},fills{},bypasses{},slow{};
inline std::atomic_uint originals{};
}
