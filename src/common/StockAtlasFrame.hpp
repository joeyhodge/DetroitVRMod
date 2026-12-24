#pragma once
#include "common/StockAtlasPlan.hpp"
#include "engine/StockHud.hpp"
#include "runtime/StockDisplayLaunch.hpp"
#include <memory>
#include <mutex>

namespace detroitvr::atlas {
inline bool enabled() noexcept {
    const auto launch=stock_display_launch.load(std::memory_order_relaxed);
    return launch==StockDisplayLaunch::Atlas || single_display(launch);
}
inline bool single() noexcept {
    return single_display(stock_display_launch.load(std::memory_order_relaxed));
}
struct Frame {
    using Clock=std::chrono::steady_clock;
    uint64_t schedule{},pair{},cut{},tick{};
    VkExtent2D size{};
    ClipRows rows{},probe{};
    std::optional<ClipRows> marker;
    std::array<StockHudLens,2> lenses{};
    Clock::time_point until{};
    std::atomic_uint32_t depth{},color{},alpha{},cloth{},missed{},submitted{};
    std::atomic_uint32_t recorded{},hud{},billboards{},flares{},reflections{};
    std::atomic_uint32_t markers{};
    std::atomic_uintptr_t graphics{};
    std::atomic_bool conflict{};
    bool valid() const noexcept {return Clock::now()<until && !conflict.load(std::memory_order_relaxed);}
    bool paired() const noexcept {
        return depth && color && recorded && submitted==recorded && graphics && !missed && !conflict;
    }
};
using Ticket=std::shared_ptr<Frame>;

struct PairedHud {
    StockHudDraw right;
    std::array<Tile,2> tiles;
};

// The game's screen, hint and subtitle vertices are in a single 16:9
// coordinate system. First frame each lens, then pack into its own tile.
inline std::optional<PairedHud> pack_hud(const Frame& f,const StockHudDraw& left) noexcept {
    if(left.kind==StockHudKind::Marker || left.eye || !left.clip ||
       left.pair!=f.pair || f.lenses[1].pair!=left.pair ||
       f.lenses[1].eye!=1 || f.lenses[0].pair!=left.pair || f.lenses[0].eye) return {};
    const auto& src=left.original;
    auto bounds=split_viewport(src,left.clip->original,f.size);
    if(!bounds || src.height<=0) return {};
    const VkRect2D rect{{0,0},{uint32_t(src.x+src.width),uint32_t(src.y+src.height)}};
    auto right=stock_hud_draw(f.lenses[1],left.kind,rect,src,left.clip->original);
    if(!right) return {};
    for(unsigned eye=0;eye<2;++eye) {
        auto& tile=(*bounds)[eye];
        const auto& draw=eye ? *right : left;
        const auto ratio=tile.viewport.width/src.width;
        const auto x=tile.viewport.x+(draw.adjusted.x-src.x)*ratio;
        tile.viewport=draw.adjusted;
        tile.viewport.x=x;
        tile.viewport.width*=ratio;
        if(draw.clip) {
            tile.scissor.offset.y=draw.clip->adjusted.offset.y;
            tile.scissor.extent.height=draw.clip->adjusted.extent.height;
        }
    }
    return PairedHud{*right,*bounds};
}

// Only the accepted base camera supplies geometry. The adjacent reference
// tick is an independent control, never a source of right-hand atlas pixels.
struct Recorder {
    static inline std::atomic<Ticket> active;
    static inline std::mutex lock;
    static inline Ticket slots[8];
    static void publish(uint64_t schedule,uint64_t pair,uint64_t cut,uint64_t tick,
                        VkExtent2D size,const stereo::PrivateCameraFamily* family,
                        std::array<StockHudLens,2> lenses={}) noexcept try {
        active.store({});
        if(!schedule || !pair || !cut || !tick || !family) return;
        const auto rows=other_eye(*family,0);
        if(!rows) return;
        Ticket f=std::make_shared<Frame>();
        f->schedule=schedule;f->pair=pair;f->cut=cut;f->tick=tick;
        f->size=size;f->rows=*rows;
        f->probe=probe_rows(*family,*rows);
        f->marker=marker_rows(*family,*rows);
        f->lenses=lenses;
        f->until=Frame::Clock::now()+std::chrono::milliseconds(120);
        std::scoped_lock guard(lock);
        slots[pair%8]=f;
        active.store(f);
    } catch(...) {active.store({});}
    // Stop accepting new draws at the end of this camera's lifetime. Keep
    // its slot for the image copy, and never clear a newer worker's ticket.
    static void disarm(uint64_t schedule,uint64_t tick) noexcept {
        auto f=active.load();
        if(f && f->schedule==schedule && f->tick==tick) active.compare_exchange_strong(f,{});
    }
    static Ticket find(uint64_t schedule,uint64_t pair,uint64_t cut,uint64_t tick) {
        std::scoped_lock guard(lock);
        auto f=slots[pair%8];
        return f && f->schedule==schedule && f->pair==pair && f->cut==cut && f->tick==tick ? f : nullptr;
    }
};
} // namespace detroitvr::atlas
