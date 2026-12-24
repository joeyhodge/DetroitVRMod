#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <string_view>

namespace detroitvr::flat_recorder {

enum class Phase { ResourceLock, DescriptorUpdates, DescriptorForward, DescriptorDuplicates, DescriptorMemoHits, StockUnobservedSamples, ShaderRecord, ShaderBuffers, ShaderImages,
    ShaderWrites, SubmitPrepare, SubmitOrder, SubmitForward, SubmitProof, DisplayProof, DescriptorLockHold, SubmitLockHold, NativeMappedWrites,
    DescriptorTables, DescriptorCopies, DescriptorRollover, DescriptorWrites, DescriptorExpanded, DescriptorCached,
    DescriptorDeferred, DescriptorResolved, Acquire, Present, ForwardPresent, WaitFences,
    FastDraw, SkippedDraw, DepthDraw, OtherDraw, UnknownDraw, StorageDraw, Count };
inline constexpr std::array<std::string_view,static_cast<size_t>(Phase::Count)> names{
    "resource-lock", "descriptor-updates", "descriptor-forward", "descriptor-duplicates", "descriptor-memo-hits", "stock-unobserved-samples", "shader-record", "shader-buffers", "shader-images",
    "shader-writes", "submit-prepare", "submit-order", "submit-forward", "submit-proof", "display-proof",
    "descriptor-lock-hold", "submit-lock-hold", "native-mapped-writes",
    "descriptor-tables", "descriptor-copies", "descriptor-rollover", "descriptor-writes", "descriptor-expanded", "descriptor-cached",
    "descriptor-deferred", "descriptor-resolved", "acquire", "present", "forward-present", "wait-fences",
    "fast-draw", "skipped-draw", "depth-draw", "other-draw", "unknown-draw", "storage-draw"};
struct Timing { uint64_t nanoseconds{}, calls{}; };
struct Counters { std::atomic<uint64_t> nanoseconds{}, calls{}; };
inline std::atomic<bool> enabled{};
inline std::atomic<bool> detailed_skinning_audit{};
inline std::array<Counters,names.size()> totals;
inline void count(Phase phase,uint64_t n) noexcept {
    if(enabled.load(std::memory_order_relaxed))
        totals[static_cast<size_t>(phase)].calls.fetch_add(n,std::memory_order_relaxed);
}

class Scope {
    using Clock=std::chrono::steady_clock;
    Counters* counter{};
    Clock::time_point start{};
public:
    explicit Scope(Phase phase,bool active=true) noexcept {
        if(!active || !enabled.load(std::memory_order_relaxed)) return;
        counter=&totals[static_cast<size_t>(phase)];
        start=Clock::now();
    }
    Scope(const Scope&)=delete;
    Scope& operator=(const Scope&)=delete;
    ~Scope() {stop();}
    void stop() noexcept {
        if(!counter) return;
        const auto ns=std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now()-start).count();
        counter->nanoseconds.fetch_add(static_cast<uint64_t>(ns),std::memory_order_relaxed);
        counter->calls.fetch_add(1,std::memory_order_relaxed);
        counter=nullptr;
    }
};
inline std::array<Timing,names.size()> take() noexcept {
    std::array<Timing,names.size()> result{};
    for(size_t i{};i<result.size();++i)
        result[i]={totals[i].nanoseconds.exchange(0,std::memory_order_relaxed),
            totals[i].calls.exchange(0,std::memory_order_relaxed)};
    return result;
}
}
