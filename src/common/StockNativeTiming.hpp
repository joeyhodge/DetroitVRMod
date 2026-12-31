#pragma once
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>

namespace detroitvr::native_timing {
// The camera producer, driver jobs and Vulkan recording run on different
// threads. This is just an advisory time window, never a frame/lease fence.
struct Transition {
    using Clock=std::chrono::steady_clock;
    static constexpr auto hold=std::chrono::milliseconds(100);
    std::atomic_int64_t until{};
    static int64_t stamp(Clock::time_point time) noexcept {
        return std::chrono::duration_cast<std::chrono::microseconds>(time.time_since_epoch()).count();
    }
    void mark(Clock::time_point now) noexcept {
        const auto end=stamp(now+hold);
        auto old=until.load(std::memory_order_relaxed);
        while(old<end && !until.compare_exchange_weak(old,end,std::memory_order_relaxed)) {}
    }
    bool active(Clock::time_point now) const noexcept {
        return stamp(now)<until.load(std::memory_order_relaxed);
    }
    unsigned backlog(bool gameCompiling,Clock::time_point now) const noexcept {
        // Keep the existing two-worker limit and defer to Detroit's own
        // compiles. A small burst of new materials needn't queue behind one
        // cold pipeline while the camera is changing.
        return gameCompiling ? 32u : active(now) ? 3u : 8u;
    }
};
inline Transition transition;
inline std::atomic_uint cutPacked{},cutHelpers{},cutHolds{};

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
