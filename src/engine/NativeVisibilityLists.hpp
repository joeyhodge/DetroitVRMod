#pragma once

#include "NativeLateEyeFrustum.hpp"

#include <algorithm>
#include <array>
#include <cstdint>

namespace detroitvr {

enum class LateListState { Inactive, Selected, Unsupported };

struct NativeVisibilityLists {
    using List=NativeLateEyeFrustum::List;
    std::array<List,NativeLateEyeFrustum::max_active_lists> lists{};
    size_t count{};
    uint32_t entries{};
    uint64_t table{};
    const char* failure{};

    // 2D7460 counts successful 276A40 calls, not raw table entries.
    // Stop at the engine's last scratch record. A chunk boundary is not
    // a scene limit, and an unknown active preparer cannot be skipped.
    template<class Read,class Select>
    bool collect(uint64_t visibility,bool stock,Read read,Select select) {
        count=entries=0;table=0;failure=nullptr;
        uint32_t packed{},capacity{};
        const auto fail=[&](const char* why){count=0;failure=why;return false;};
        if(!visibility || visibility>UINT64_MAX-0x70 || !read(visibility+0x68,&packed,4) ||
            !read(visibility+0x6c,&capacity,4)) return fail("header");
        entries=packed>>1;
        if(entries>capacity || entries>65536 || (!stock && entries!=2)) return fail("count");
        if(!entries) return true;
        if(!read(visibility+0x60,&table,8) || !table || table>UINT64_MAX-uint64_t(entries)*8)
            return fail("table");
        std::array<uint64_t,64> chunk;
        for(size_t first=0;first<entries;first+=chunk.size()) {
            const auto size=std::min(chunk.size(),entries-first);
            if(!read(table+first*8,chunk.data(),size*8)) return fail("chunk");
            for(size_t i{};i<size;++i) {
                const auto state=select(chunk[i],lists[count]);
                if(stock && state==LateListState::Inactive) continue;
                if(state!=LateListState::Selected) return fail("preparer");
                if(++count==lists.size()) return true;
            }
        }
        return true;
    }
};

// A resident world can temporarily disable every optional late list.
// An empty menu, a replaced table or a gap cannot inherit this lane.
struct StockVisibilityRun {
    struct Identity {
        uint64_t frontend{}, viewport{}, component{}, scene{}, visibility{}, table{}, lifetime{};
        bool operator==(const Identity&) const = default;
    };
    Identity owner{};
    uint32_t frame{};
    struct Progress {
        uint64_t culls{},queued{},mono{},stereo{};
        bool operator==(const Progress&) const = default;
    };
    // Pause can keep the same camera, table and display loop running even
    // though no scene work is produced. Look for *all* producers stopping,
    // not an XR miss. Keep the owner so a resumed inactive list still works.
    bool panel_only(Progress now) noexcept {
        if(!frame) return false;
        if(!observed || frame<observed || frame-observed>1 || now!=progress) {
            quiet=0;
            progress=now;
        } else if(frame!=observed && quiet<4) {
            ++quiet;
        }
        observed=frame;
        return quiet==4;
    }
    uint32_t observed{},quiet{};
    Progress progress{};
    uint64_t worker{};
    void confirm(Identity key,uint32_t current,uint64_t primary_worker=0) noexcept {
        owner=key;frame=current;worker=primary_worker;
    }
    bool adjacent(Identity key,uint32_t current) const noexcept {
        return frame && current>=frame && current-frame<=1 && owner==key;
    }
    bool continues(Identity key,uint32_t current,const NativeVisibilityLists& lists) const noexcept {
        return !lists.failure && !lists.count && lists.entries && lists.table && key.table==lists.table &&
            adjacent(key,current);
    }
    // The table can be reallocated inside the original worker after
    // preflight. Only a new, fully inspected *inactive* table in this very
    // worker can be sampled again at drain; do not redirect an old list.
    bool retabled(Identity key,uint32_t current,uint64_t actual_worker,const NativeVisibilityLists& lists) const noexcept {
        if(!frame || frame!=current || !worker || worker!=actual_worker || !owner.table ||
            !key.table || owner.table==key.table || key.table!=lists.table ||
            lists.failure || lists.count || !lists.entries) return false;
        key.table=owner.table;
        return key==owner;
    }
    // Missing packet attribution invalidates an eye, not necessarily the
    // resident scene. This cannot seed or advance the preflight evidence.
    bool retains_after_drop(Identity key,uint32_t current,const NativeVisibilityLists& after) const noexcept {
        // An active list may go idle at the end of the same worker. Only
        // preserve preflight continuity, never its old list contents.
        return frame && frame==current && owner==key && !after.failure && after.entries &&
            after.table && key.table==after.table;
    }
};

// The animated main menu also runs a full worker with disabled lists.
// An empty table, load or frame gap ends the current continuity window.
struct StockWorldWindow {
    uint64_t frontend{},allocation{},scene{},visibility{};
    uint32_t frame{};
    bool advance(StockVisibilityRun::Identity id,uint64_t current_allocation,uint32_t current) noexcept {
        if(!frame || !allocation || !frontend || !scene || !visibility || current<frame || current-frame>1 ||
            frontend!=id.frontend || allocation!=current_allocation || scene!=id.scene ||
            visibility!=id.visibility || !id.table || !id.lifetime) {
            *this={};
            return false;
        }
        frame=current;
        return true;
    }
};

// A camera switch can leave every optional list disabled. Observe one
// untouched primary worker all the way through its append and idle return.
// The next frame can then try the regular eye path; this is NOT an eye
// receipt, a frustum, or permission to reuse any of the preceding image.
struct StockInactiveProbe {
    StockVisibilityRun::Identity id{};
    uint64_t allocation{},scope{},thread{},worker{};
    uint32_t frame{},entries{};
    StockVisibilityRun::Progress before{};
    bool witnessed{};

    bool valid() const noexcept {
        return id.frontend && id.viewport && id.component && id.scene && id.visibility &&
            id.table && id.lifetime && allocation && scope && thread && worker && frame && entries;
    }
    bool observe(const NativeCameraWorkerDrain& drain,const NativeVisibilityLists& after) noexcept {
        const auto& owner=drain.owner();
        witnessed=valid() && drain.drained() && !owner.fast && owner.valid() &&
            owner.frontend==id.frontend && owner.viewport==id.viewport && owner.component==id.component &&
            owner.scene==id.scene && owner.visibility==id.visibility && owner.camera_lifetime==id.lifetime &&
            owner.worker==worker && owner.frame_scope==scope && owner.thread==thread && owner.cpu_frame==frame &&
            !after.failure && !after.count && after.entries==entries && after.table==id.table;
        return witnessed;
    }
    bool adjacent_worker(const StockInactiveProbe& next) const noexcept {
        return witnessed && valid() && next.valid() && next.id==id && next.allocation==allocation &&
            next.scope>scope && next.thread==thread && next.worker==worker && next.entries==entries &&
            next.frame>frame && next.frame-frame==1 && next.before.culls>before.culls &&
            next.before.queued>before.queued && next.before.mono>=before.mono &&
            next.before.stereo==before.stereo;
    }
    bool followed_by(const StockInactiveProbe& next) const noexcept {
        return adjacent_worker(next) && next.before.mono>before.mono;
    }
    bool permits_next(const StockInactiveProbe& next,const StockWorldWindow& window) const noexcept {
        return window.frame==next.frame && window.frontend==id.frontend && window.allocation==allocation &&
            window.scene==id.scene && window.visibility==id.visibility && followed_by(next);
    }
};

// A chapter's establishing shot can precede its first active late list.
// Learn the boot panel's packet cadence on this frontend. Only try a cold
// camera after a real empty/quiet load and consecutive complete workers
// with additional camera work. Packet counts alone never authorize an eye.
struct StockColdLoad {
    using Progress=StockVisibilityRun::Progress;
    uint64_t frontend{},allocation{},baseline{},candidate{};
    uint32_t samples{},frame{},quiet{};
    Progress idle{};
    bool loaded{},matrix_due{};
    static constexpr uint32_t minimum=4;
    uint32_t baseline_entries{};
    // Observation only. Never publish this as the resident world window.
    StockWorldWindow pending{};
    static constexpr uint32_t retry_limit=1200;
    uint32_t remaining{};

    void empty(uint32_t current,Progress now) noexcept {
        if(pending.frame) entered();
        samples=0;candidate=0;matrix_due=false;
        if(!baseline) return;
        if(current>frame && current-frame==1 && idle==now) {
            if(quiet<minimum) ++quiet;
            if(quiet==minimum) loaded=true;
        } else quiet=0;
        idle=now;
        frame=current;
    }
    void entered() noexcept {
        loaded=false;samples=quiet=0;candidate=0;matrix_due=false;
        pending={};remaining=0;
    }
    bool needs_sample() const noexcept {return !baseline || loaded;}
    bool try_start(const StockInactiveProbe& prev,const StockInactiveProbe& next) noexcept {
        if(!needs_sample()) return false;
        if(frontend!=next.id.frontend || allocation!=next.allocation) {
            *this={};
            frontend=next.id.frontend;
            allocation=next.allocation;
        }
        if(pending.frame) {
            if(!remaining || next.entries<=baseline_entries ||
                !pending.advance(next.id,next.allocation,next.frame)) {
                entered();
                return false;
            }
            --remaining;
        }
        quiet=0;
        const bool continuous=frame==prev.frame;
        frame=next.frame;
        if(!prev.adjacent_worker(next) || next.before.culls-prev.before.culls!=1) {
            samples=0;matrix_due=false;
            return false;
        }
        // The backend can queue packets outside the front-end callback.
        // Use the validated queue delta between two primary boundaries.
        const auto packets=next.before.queued-prev.before.queued;
        if(!continuous || candidate!=packets) {samples=0;matrix_due=false;}
        candidate=packets;
        // A matrix dispatch can straddle a worker boundary. Accept 0,2
        // only as a closed pair on adjacent otherwise identical workers.
        // Never start on the zero, or carry a debt across an invalid sample.
        const auto matrices=next.before.mono-prev.before.mono;
        if(matrix_due ? matrices!=2 : matrices>1) {
            samples=0;matrix_due=false;
            return false;
        }
        matrix_due=matrices==0;
        if(++samples<minimum || matrix_due) return false;
        // A loaded scene can start at the animated menu's exact cadence.
        // A larger inactive table buys observation time, never admission.
        // Later work must earn a fresh, strictly above-baseline streak.
        if(loaded && baseline && candidate==baseline && next.entries>baseline_entries) {
            if(!pending.frame) {
                pending={frontend,allocation,next.id.scene,next.id.visibility,next.frame};
                remaining=retry_limit;
            }
            candidate=0;samples=0;
            return false;
        }
        const bool start=loaded && baseline && candidate>baseline;
        if(!baseline) {baseline=candidate;baseline_entries=next.entries;}
        entered();
        return start;
    }
};

} // namespace detroitvr
