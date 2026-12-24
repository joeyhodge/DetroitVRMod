#include "StockProfile.hpp"

#include <Windows.h>
#include <TraceLoggingProvider.h>
#include <array>
#include <chrono>

// Only registered by the diagnostic layer. The session and ETL belong
// to the external collector, never to Detroit's render threads.
TRACELOGGING_DEFINE_PROVIDER(g_record_provider, "DetroitVR.Recorder",
    (0x6235e70f,0x14c0,0x4c2f,0x83,0x44,0x48,0xcf,0xcf,0x09,0x92,0x90));

namespace detroitvr::profile::record {
namespace {
struct Cost {
    uint64_t calls{},elapsed{},locks{},wait{},held{};
};
struct Local {
    uint64_t window{},start{},cycles{},locked{},wait{};
    Kind kind{},owner{};
    std::array<Cost,static_cast<unsigned>(Kind::Count)> costs{};
    Cost& at(Kind k) noexcept {return costs[static_cast<unsigned>(k)];}
};
thread_local Local local;
std::atomic<uint64_t> current{},sequence{};
bool registered{};

uint64_t now() noexcept {
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
}

// Worker batches are emitted on next use, keyed by the original interval.
// A scope crossing a boundary belongs to the interval in which it began.
// Never wait for a worker to flush, and never publish while owning the lock.
void flush() noexcept {
    Access access;
    if(access.active && registered && TraceLoggingProviderEnabled(g_record_provider,0,0)) {
        for(unsigned i=0;i<local.costs.size();++i) {
            const auto& c=local.costs[i];
            if(!c.calls && !c.locks) continue;
            TraceLoggingWrite(g_record_provider,"ThreadWork",
                TraceLoggingUInt64(local.window,"Window"),
                TraceLoggingUInt32(GetCurrentThreadId(),"Tid"),
                TraceLoggingUInt32(i,"Kind"),
                TraceLoggingUInt64(c.calls,"Calls"),
                TraceLoggingUInt64(c.elapsed,"InclusiveNs"),
                TraceLoggingUInt64(c.locks,"Locks"),
                TraceLoggingUInt64(c.wait,"AcquireNs"),
                TraceLoggingUInt64(c.held,"HeldNs"));
        }
    }
    local={};
}

bool tracking() noexcept {
    const auto id=current.load(std::memory_order_relaxed);
    if(!id) return false;
    if(local.window!=id) {
        if(local.locked || local.kind!=Kind::Other) return false;
        if(local.window) flush();
        local.window=id;
    }
    return true;
}
}

void start() noexcept {
    registered=TraceLoggingRegister(g_record_provider)==ERROR_SUCCESS;
}

void stop() noexcept {
    current.store(0,std::memory_order_relaxed);
    if(registered) TraceLoggingUnregister(g_record_provider);
    registered=false;
}

void present() noexcept {
    if(!local.start) return;
    auto id=local.window;
    current.compare_exchange_strong(id,0,std::memory_order_relaxed);
    local.start=0;
}

void viewport() noexcept {
    Access access;
    if(!access.active || !registered || !TraceLoggingProviderEnabled(g_record_provider,0,0)) return;
    if(local.start) {present(); return;}
    if(local.locked || local.kind!=Kind::Other) return;
    if(local.window) flush();
    local.window=++sequence;
    QueryThreadCycleTime(GetCurrentThread(),&local.cycles);
    local.start=now();
    current.store(local.window,std::memory_order_relaxed);
}

void submit() noexcept {
    if(!local.start) return; // Only the upload thread may end the span.
    const auto elapsed=now()-local.start;
    uint64_t cycles{};
    if(!QueryThreadCycleTime(GetCurrentThread(),&cycles) || cycles<local.cycles || !local.cycles) cycles=0;
    else cycles-=local.cycles;
    auto id=local.window;
    local.start=0;
    if(!current.compare_exchange_strong(id,0,std::memory_order_relaxed)) return;
    Access access;
    if(!access.active || !registered) return;
    TraceLoggingWrite(g_record_provider,"Lead",
        TraceLoggingUInt64(id,"Window"),
        TraceLoggingUInt32(GetCurrentThreadId(),"Tid"),
        TraceLoggingUInt64(elapsed,"ElapsedNs"),
        TraceLoggingUInt64(cycles,"Cycles"));
    if(!local.locked && local.kind==Kind::Other) flush();
}

Scope::Scope(Kind kind) noexcept {
    if(!tracking()) return;
    previous=local.kind;
    local.kind=kind;
    begin=now();
}
Scope::~Scope() {
    if(!begin) return;
    auto& c=local.at(local.kind);
    ++c.calls;
    c.elapsed+=now()-begin;
    local.kind=previous;
}

Wait::Wait() noexcept {
    if(!local.locked && tracking()) begin=now();
}
Wait::~Wait() {
    if(!begin) return;
    local.locked=now();
    local.owner=local.kind;
    local.wait=local.locked-begin;
}
// The authoritative pipeline is known only after acquisition. Attribute
// the entire outer draw, including contention, to that pipeline's path.
void classify_draw(Kind kind) noexcept {
    if(local.kind!=Kind::Draw || local.owner!=Kind::Draw || !local.locked) return;
    local.kind=local.owner=kind;
}
void release() noexcept {
    if(!local.locked) return;
    auto& c=local.at(local.owner);
    ++c.locks;
    c.wait+=local.wait;
    c.held+=now()-local.locked;
    local.locked=0;
}
}
