#pragma once
#include "common/StockAtlasPlan.hpp"
#include "common/StockReconstruction.hpp"
#include "common/StockRegions.hpp"
#include "common/StockDepthGuard.hpp"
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
    std::array<ClipRows,2> particles{};
    std::array<stereo::Matrix4,2> clipDelta{};
    reconstruction::Camera camera;
    std::atomic<reconstruction::Pin> fullDepth,velocity;
    std::atomic_uint32_t depthCopies{},velocityCopies{},guideBusy{},guideUnsupported{};
    std::atomic_uintptr_t depthQueue{},velocityQueue{};
    std::atomic_bool depthConflict{},velocityConflict{};
    std::atomic_int worldSign{};
    reconstruction::Inputs take_planes(uintptr_t queue) noexcept {
        reconstruction::Inputs planes;
        if(!queue || queue!=graphics || !paired() || queue!=depthQueue || depthConflict) return planes;
        planes.depth=fullDepth.exchange({});
        planes.camera=camera;
        // The blit's full-screen viewport is not the game's world viewport.
        planes.camera.y_sign=worldSign.load();
        if(velocityQueue==queue && !velocityConflict) planes.velocity=velocity.exchange({});
        return planes;
    }
    std::atomic_uint64_t apertureDepth{};
    // Only used by the portal pass. Several worker recordings can contribute
    // to one ticket; unrelated apertures must not inherit each other's bounds.
    struct Aperture {
        uint32_t writes{};
        VkRect2D source{};
        std::array<Tile,2> masks{};
    };
    std::mutex apertureMutex;
    std::array<Aperture,4> apertures{};
    unsigned apertureCount{};
    void remember_mask(uint64_t depth,uint32_t bits,VkRect2D source,const std::array<Tile,2>& tiles) {
        if(!depth || !bits || depth!=apertureDepth.load()) return;
        std::scoped_lock lock(apertureMutex);
        if(apertureCount<apertures.size())
            apertures[apertureCount++]={bits,source,tiles};
    }
    bool match_mask(uint64_t depth,uint32_t bits,VkRect2D source,VkRect2D area,
                    const std::array<Tile,2>& eyes,std::array<Tile,2>& tiles) {
        if(!bits || !depth || depth==UINT64_MAX || depth!=apertureDepth.load()) return false;
        auto next=tiles;
        std::scoped_lock lock(apertureMutex);
        bool matched=false;
        const auto end=[](int32_t base,uint32_t size){return int64_t(base)+size;};
        for(unsigned i=0;i<apertureCount;++i) {
            const auto& a=apertures[i];
            if((a.writes&bits)!=bits || a.source.offset.x!=source.offset.x ||
               a.source.offset.y!=source.offset.y || a.source.extent.width!=source.extent.width ||
               a.source.extent.height!=source.extent.height) continue;
            for(unsigned eye=0;eye<2;++eye) {
                const auto& m=a.masks[eye].scissor;
                const auto& v=a.masks[eye].viewport;
                const auto& t=eyes[eye].viewport;
                if(v.x!=t.x || v.y!=t.y || v.width!=t.width || v.height!=t.height ||
                   v.minDepth!=t.minDepth || v.maxDepth!=t.maxDepth) return false;
                auto& r=next[eye].scissor;
                const auto x=std::min(r.offset.x,m.offset.x),y=std::min(r.offset.y,m.offset.y);
                const auto w=std::max(end(r.offset.x,r.extent.width),end(m.offset.x,m.extent.width));
                const auto h=std::max(end(r.offset.y,r.extent.height),end(m.offset.y,m.extent.height));
                if(x<area.offset.x || y<area.offset.y || w>end(area.offset.x,area.extent.width) ||
                   h>end(area.offset.y,area.extent.height) || x<t.x || w>t.x+t.width ||
                   y<std::min(t.y,t.y+t.height) || h>std::max(t.y,t.y+t.height)) return false;
                r={{x,y},{uint32_t(w-x),uint32_t(h-y)}};
            }
            matched=true;
        }
        if(!matched || depth!=apertureDepth.load()) return false;
        tiles=next;
        return true;
    }
    void note_mask(uint64_t id) noexcept {
        if(!id) return;
        uint64_t first{};
        if(!apertureDepth.compare_exchange_strong(first,id) && first!=id) apertureDepth=UINT64_MAX;
    }
    float maxInvW{};
    DepthGuard::Source guard{};
    std::atomic_bool sampled{};
    std::optional<ClipRows> marker;
    std::array<StockHudLens,2> lenses{};
    Clock::time_point until{};
    std::atomic_uint32_t depth{},color{},alpha{},cloth{},missed{},submitted{};
    std::atomic_uint32_t recorded{},hud{},billboards{},flares{},reflections{},portalMasks{};
    stock_regions::Coverage screen_regions,reflection_regions;
    stock_regions::Patches text_clips,light_clips;
    std::atomic_uint32_t portalWorld{},portalMatched{};
    std::atomic_uint32_t mvPasses{},mvDepth{},mvOpaque{};
    // A second lighting draw can target the same attachment. Do not infer
    // a second camera (or a mirror) from the draw count alone.
    std::atomic_uint64_t firstIblImage{};
    std::atomic_bool distinctIblImage{},unknownIblImage{},pairedIblClip{},unknownIblClip{};
    std::atomic_bool projectedIbl{};
    void observe_ibl(uint64_t generation,ReflectionClip clip) noexcept {
        if(!generation) unknownIblImage=true;
        else {
            uint64_t first{};
            if(!firstIblImage.compare_exchange_strong(first,generation) && first!=generation)
                distinctIblImage=true;
        }
        if(clip==ReflectionClip::Paired || clip==ReflectionClip::Projected) pairedIblClip=true;
        if(clip==ReflectionClip::Projected) projectedIbl=true;
        if(clip==ReflectionClip::Unverified) unknownIblClip=true;
        ++reflections;
    }
    std::atomic_uint32_t markers{},sprites{};
    // A submitted draw's actual per-eye raster, not the XR image or the
    // requested scale. Draws are serialized by the atlas recording gate.
    struct RasterSize {
        std::atomic_uint32_t packed{};
        void observe(const VkViewport& tile) noexcept {
            const auto value=(uint32_t(tile.width)<<16)|uint32_t(std::abs(tile.height));
            if(value>packed.load(std::memory_order_relaxed)) packed.store(value,std::memory_order_relaxed);
        }
        VkExtent2D read() const noexcept {
            const auto value=packed.load(std::memory_order_relaxed);
            return {value>>16,value&0xffffu};
        }
    } depthEye,colorEye;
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

inline void adjust_marker_tiles(const Frame& f,std::array<Tile,2>& tiles,ClipRows& rows,
                                StockMarkerLimits limits={}) noexcept {
    const auto& a=f.lenses[0];
    const auto& b=f.lenses[1];
    const bool plane=a.tuning.native_plane!=0;
    if(!f.pair || a.pair!=f.pair || b.pair!=f.pair || a.eye || b.eye!=1 ||
       a.tuning!=b.tuning || !a.tuning.valid() ||
       (!plane && !a.tuning.marker_zoom && !a.tuning.marker_relief)) return;
    auto right=b;
    if(a.tuning.marker_zoom || plane) {
        // R = A*L + B + T*z/w. Map the left zoom pivot by A and B.
        // The marker variant divides T by zoom only for raster position,
        // so the viewport enlarges the label, never the binocular disparity.
        right.center_x=.5f*(1.f+rows.x[0]*(2*a.center_x-1.f)+rows.x[3]);
        right.center_y=.5f*(1.f-rows.y[1]*(1.f-2*a.center_y)-rows.y[3]);
    }
    const auto l=stock_marker_viewport(a,tiles[0].viewport,true,limits);
    auto r=stock_marker_viewport(right,tiles[1].viewport,true,limits);
    if(a.tuning.marker_zoom) {
        if(l.width<=tiles[0].viewport.width || r.width<=tiles[1].viewport.width) return;
    }
    if(plane) {
        // A single Scaleform draw supplies both eyes. Cancel the depth term
        // only in the right raster, then align the mapped left anchor with
        // the right lens's reading point. cpos still samples the real depth.
        const auto valid=[](const StockHudLens& lens) {
            return lens.center_x>0 && lens.center_x<1 && lens.center_y>0 && lens.center_y<1 &&
                   lens.span_x>0 && lens.span_y>0;
        };
        if(!valid(a) || !valid(b) || !valid(right) ||
           !(rows.x[1]==1 && rows.y[0]==0 && rows.x[0]>0 && rows.y[1]>0)) return;
        const auto& base=tiles[1].viewport;
        r.x+=(b.center_x-right.center_x)*base.width;
        r.y+=(right.center_y-b.center_y)*base.height;
        if(!limits.contains(l) || !limits.contains(r)) return;
        rows.y[0]=-1.f;
    } else if(a.tuning.marker_zoom) rows.y[0]=tiles[0].viewport.width/l.width-1.f;
    tiles[0].viewport=l;
    tiles[1].viewport=r;
}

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
    auto right=stock_hud_draw(f.lenses[1],left.kind,rect,src,left.clip->original,true);
    if(!right) return {};
    for(unsigned eye=0;eye<2;++eye) {
        auto& tile=(*bounds)[eye];
        const auto& draw=eye ? *right : left;
        const auto ratio=tile.viewport.width/src.width;
        const auto x=tile.viewport.x+(draw.adjusted.x-src.x)*ratio;
        tile.viewport=draw.adjusted;
        tile.viewport.x=x;
        tile.viewport.width*=ratio;
        if(left.kind==StockHudKind::Screen && right->clip) {
            const auto mask=stock_screen_mask(src,left.clip->original,tile.viewport);
            if(!mask) return {};
            tile.scissor=*mask;
        } else if(draw.clip) {
            tile.scissor.offset.y=draw.clip->adjusted.offset.y;
            tile.scissor.extent.height=draw.clip->adjusted.extent.height;
        }
    }
    return PairedHud{*right,*bounds};
}

// Only the accepted base camera supplies geometry. The adjacent reference
// tick is an independent control, never a source of right-hand atlas pixels.
// The camera allocates frames, the Vulkan recorder fills them and OpenXR
// consumes them. Bind all three translation units to the same layout: an
// incremental build using a stale frame size must fail at link time.
template<size_t Bytes,size_t Alignment>
struct FrameRecorder {
    static std::atomic<Ticket> active;
    static std::mutex lock;
    static Ticket slots[8];
    static std::atomic_bool probing;
    static void publish(uint64_t schedule,uint64_t pair,uint64_t cut,uint64_t tick,
                        VkExtent2D size,const stereo::PrivateCameraFamily* family,
                        std::array<StockHudLens,2> lenses={},float metresScale=0) noexcept try {
        active.store({});
        if(!schedule || !pair || !cut || !tick || !family) return;
        const auto rows=other_eye(*family,0);
        if(!rows) return;
        Ticket f=std::make_shared<Frame>();
        f->schedule=schedule;f->pair=pair;f->cut=cut;f->tick=tick;
        f->size=size;f->rows=*rows;
        f->probe=probe_rows(*family,*rows);
        f->particles=billboard_rows(*family,*rows);
        f->clipDelta={family->eyes[0].clip_delta,family->eyes[1].clip_delta};
        for(unsigned eye=0;eye<2;eye++) {
            f->camera.world_to_clip[eye]=family->eyes[eye].view_projection;
            f->camera.clip_to_world[eye]=family->eyes[eye].inverse_view_projection;
        }
        f->camera.jitter=family->authored.jitter_ndc;
        const auto& p=family->eyes[0].projection;
        f->maxInvW=inverse_near(p);
        if(metresScale>0 && std::isfinite(metresScale)) {
            depth_guard.reset(cut,pair);
            f->guard={cut,pair,Frame::Clock::now(),p[10]/p[11],p[14]/metresScale};
            f->guard.stride=3;
            for(unsigned i=0;i<2;++i) {
                const auto& e=family->eyes[i];
                f->guard.vertical[i]=DepthGuard::Vertical::from(e.projection,e.inverse_view,metresScale,
                                                              inverse_near(e.projection));
            }
        }
        f->marker=marker_rows(*family,*rows);
        f->lenses=lenses;
        f->until=Frame::Clock::now()+std::chrono::milliseconds(120);
        std::scoped_lock guard(lock);
        if(probing.exchange(f->guard.cut!=0,std::memory_order_relaxed) && !f->guard.cut)
            depth_guard.reset();
        // The old ticket can no longer be found for a new copy. A recorder
        // may still retain the frame for accounting, not for its snapshots.
        // The writer and any already queued transfer stay pinned separately.
        if(auto& prior=slots[pair%8]) {
            prior->fullDepth.store({});
            prior->velocity.store({});
        }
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
using Recorder=FrameRecorder<sizeof(Frame),alignof(Frame)>;
} // namespace detroitvr::atlas
