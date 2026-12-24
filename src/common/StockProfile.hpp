#pragma once

#ifdef DETROITVR_PROFILE
#include <atomic>
#include <cstdint>
#include <tracy/Tracy.hpp>

namespace detroitvr::profile {
// Optional ETW counters. No addresses, game data or per-draw events.
namespace record {
enum class Kind : unsigned { Other, Begin, End, Draw, Dispatch, Descriptor, Map, Unmap,
                             Sample257, Execute, Barrier, Reset, RenderPass, Event, Fixed,
                             Transfer, Elided, Matrix, Storage, Display, Count };
void classify_draw(Kind kind) noexcept;
void start() noexcept;
void stop() noexcept;
void viewport() noexcept;
void submit() noexcept;
void present() noexcept;
void release() noexcept;
struct Scope {
    uint64_t begin{};
    Kind previous{};
    explicit Scope(Kind kind) noexcept;
    Scope(const Scope&)=delete;
    ~Scope();
};
struct Wait {
    uint64_t begin{};
    Wait() noexcept;
    Wait(const Wait&)=delete;
    ~Wait();
};
}
// The Vulkan layer can see multiple devices. Own a single client, outside
// DllMain, and close admission before retiring its thread-local queues.
inline constexpr unsigned closed = 1u << 31;
inline std::atomic<unsigned> users{closed};
inline std::atomic_flag started{};
inline void start() {
    if (started.test_and_set()) return;
    tracy::StartupProfiler();
    record::start();
    users.store(0, std::memory_order_release);
}
struct Access {
    bool active{};
    Access() noexcept {
        auto n = users.load(std::memory_order_relaxed);
        while (!(n & closed)) {
            if (users.compare_exchange_weak(n, n + 1, std::memory_order_acquire)) {
                active = true;
                return;
            }
        }
    }
    Access(const Access&) = delete;
    ~Access() {
        if (active && users.fetch_sub(1, std::memory_order_release) == closed + 1)
            users.notify_all();
    }
};
inline bool connected() noexcept {
    Access guard;
    return guard.active && TracyIsConnected;
}
inline void stop() {
    if (users.fetch_or(closed, std::memory_order_acq_rel) & closed) return;
    for (auto n = users.load(); n != closed; n = users.load()) users.wait(n);
    record::stop();
    tracy::ShutdownProfiler();
}
} // namespace detroitvr::profile

#define DVR_ZONE(name) detroitvr::profile::Access dvrAccess; ZoneNamedN(dvrZone,name,dvrAccess.active)
#define DVR_PAIR(value) ZoneValueV(dvrZone,static_cast<uint64_t>(value))
#define DVR_EVENT(code) do { detroitvr::profile::Access guard; if (guard.active && TracyIsConnected) { code; } } while(false)
#define DVR_PLOT(name,value) DVR_EVENT(TracyPlot(name,static_cast<double>(value)))
#define DVR_MARK(name) DVR_EVENT(FrameMarkNamed(name))
#define DVR_COST(kind) detroitvr::profile::record::Scope dvrCost(detroitvr::profile::record::Kind::kind)
#define DVR_RECORD(expr) detroitvr::profile::record::expr
#define DVR_MISS(name) DVR_EVENT(TracyMessageL(name))
#else
#define DVR_ZONE(name) ((void)0)
#define DVR_PAIR(value) ((void)0)
#define DVR_PLOT(name,value) ((void)0)
#define DVR_MARK(name) ((void)0)
#define DVR_COST(kind) ((void)0)
#define DVR_RECORD(expr) ((void)0)
#define DVR_MISS(name) ((void)0)
#endif
