#pragma once
#include "layer/StockMultiviewTargets.hpp"
#include <chrono>
#include <span>
#include <unordered_map>
#include <utility>

namespace detroitvr::mv {

// Additional memory is permission, never a reservation. Grow only on real
// demand, one tier at a time; retreat before crowding out Detroit's streaming.
struct CacheBudget {
    static constexpr VkDeviceSize MiB=1ull<<20, base=288*MiB, middle=320*MiB, high=384*MiB;
    VkDeviceSize ceiling=base, headroom{}, lastEligible=base;
    unsigned heap=UINT32_MAX;
    void sample(const VkPhysicalDeviceMemoryProperties& props,
                const VkPhysicalDeviceMemoryBudgetPropertiesEXT& budget) noexcept {
        // Don't add independent heaps together: a sidecar must fit one heap.
        unsigned count=0;
        headroom=0;heap=UINT32_MAX;
        for(unsigned i=0;i<props.memoryHeapCount;++i) {
            const auto& heap=props.memoryHeaps[i];
            // RTX cards can expose a second small host-visible BAR as
            // device-local. It cannot back the extra tier. Never credit
            // its free space to allocations on the main heap.
            if(!(heap.flags&VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) || heap.size<high) continue;
            this->heap=i;
            ++count;
            const auto cap=std::min(heap.size,budget.heapBudget[i]);
            headroom=cap-std::min(cap,budget.heapUsage[i]);
        }
        if(count!=1) {headroom=0;heap=UINT32_MAX;}
        const auto large=(ceiling==high ? 1408:1792)*MiB;
        const auto medium=(ceiling>=middle ? 896:1216)*MiB;
        const auto eligible=headroom>=large ? high : headroom>=medium ? middle : base;
        ceiling=std::min(eligible,lastEligible);
        lastEligible=eligible;
    }
    VkDeviceSize promote(VkDeviceSize current) const noexcept {
        return std::min(ceiling,current<middle ? middle:high);
    }
    // The measured headroom already excludes resident sidecars. Reserve
    // space for streaming and the eye bridge even after filling the base tier.
    static constexpr VkDeviceSize reserve(bool largeGuides) noexcept {
        return (largeGuides ? 1024 : 512)*MiB;
    }
    bool fits_quality(VkDeviceSize resident,bool largeGuides=false,VkDeviceSize target=base) const noexcept {
        return heap!=UINT32_MAX && headroom>=reserve(largeGuides)+(target-std::min(target,resident));
    }
    void constrain_growth(VkDeviceSize resident,bool largeGuides) noexcept {
        // The legacy 320 MiB hysteresis can outlive the 1 GiB guide
        // reserve. Check the entire proposed cap, not just the base tier.
        if(ceiling==high && !fits_quality(resident,largeGuides,high)) ceiling=middle;
        if(ceiling==middle && !fits_quality(resident,largeGuides,middle)) ceiling=base;
    }
};

// Only for devices which passed the multiview checks. A shortfall is
// reversible; an unknown heap or a failed Vulkan allocation is not.
struct QualityGovernor {
    using Clock=std::chrono::steady_clock;
    using B=CacheBudget;
    static constexpr VkDeviceSize small=96*B::MiB,medium=192*B::MiB;
    VkDeviceSize limit=B::base;
    Clock::time_point lastVote{},lastResume{};
    uint32_t heap=UINT32_MAX,epoch{},votes{},relapses{};
    bool paused() const noexcept {return !limit;}

    // Called no more than once per second. Never credit unretired memory
    // towards a restart, nor carry votes across a loading screen.
    bool sample(const B& b,VkDeviceSize resident,bool largeGuides,Clock::time_point now) noexcept {
        using namespace std::chrono;
        if(b.heap==UINT32_MAX || (heap!=UINT32_MAX && b.heap!=heap)) return false;
        heap=b.heap;
        const auto reserve=B::reserve(largeGuides);
        const auto fits=[&](auto bytes) {return b.fits_quality(resident,largeGuides,bytes);};
        VkDeviceSize allowed=0;
        if(fits(B::base) && b.headroom>=reserve+128*B::MiB) allowed=B::base;
        else if(fits(medium) && b.headroom>=reserve+64*B::MiB) allowed=medium;
        else if(fits(small)) allowed=small;
        if(allowed<limit) {
            if(!allowed && epoch && now>=lastResume && now-lastResume<30s)
                relapses=std::min(2u,relapses+1);
            limit=allowed;votes=0;
            return true;
        }
        if(allowed==limit || (paused() && resident) ||
           b.headroom<reserve+B::base+(paused()?256:128)*B::MiB) {
            votes=0;
            return true;
        }
        if(votes && now>=lastVote && now-lastVote<1s) return true;
        if(now<lastVote || now-lastVote>2500ms) votes=0;
        lastVote=now;
        const auto required=paused() ? (4u<<relapses) : 3u;
        if(++votes>=required) {
            if(paused()) {
                if(epoch && now-lastResume>=30s) relapses=0;
                lastResume=now;
                ++epoch;
            }
            limit=std::min(allowed,limit+small);
            votes=0;
        }
        return true;
    }
};

// Three capacity misses in nearby frames mean that the in-flight copies
// do not fit together. Keep just that color pass on the packed route for
// this extent, instead of alternating pipelines as command pools retire.
struct ColorPressure {
    struct Entry {
        Pass pass{};
        uint64_t last{};
        unsigned strikes{};
    };
    std::array<Entry,16> entries{};
    VkExtent2D extent{};
    uint64_t bypasses{};
    bool saturated(const Pass& pass) const noexcept {
        if(pass.colors) for(const auto& e:entries)
            if(e.strikes>=3 && e.pass.compatible(pass)) return true;
        return false;
    }
    bool blocked(const Targets& target) noexcept {
        if(!target.pass.colors) return false;
        if(extent.width!=target.size.width || extent.height!=target.size.height) {
            entries={};extent=target.size;
        }
        if(saturated(target.pass)) {
            ++bypasses;
            return true;
        }
        return false;
    }
    void missed(const Targets& target,uint64_t schedule) noexcept {
        if(!target.pass.colors || !schedule) return;
        for(auto& e:entries) {
            if(e.strikes && !e.pass.compatible(target.pass)) continue;
            if(e.last>=schedule || e.strikes>=3) return;
            if(schedule-e.last>60) e.strikes=0;
            e.pass=target.pass;e.last=schedule;++e.strikes;
            return;
        }
    }
};

// Destroying a pool frees its secondaries implicitly. Track both levels;
// otherwise sealed tapes from an old chapter can fill the recording limit.
class RecordingOwners {
    struct Owner {VkCommandPool pool;bool primary;};
    std::unordered_map<VkCommandBuffer,Owner> entries;
public:
    static constexpr size_t capacity=4096;
    uint32_t refused{};
    void add(VkCommandPool pool,bool primary,std::span<const VkCommandBuffer> commands) {
        if(!pool || commands.size()>capacity-entries.size()) {++refused;return;}
        for(auto cb:commands) entries.emplace(cb,Owner{pool,primary});
    }
    bool tracked(VkCommandBuffer cb,bool primary) const noexcept {
        const auto i=entries.find(cb);
        return i!=entries.end() && i->second.primary==primary;
    }
    template<class Retire> void reset(VkCommandPool pool,bool destroy,Retire retire) noexcept {
        for(auto i=entries.begin();i!=entries.end();) {
            if(i->second.pool!=pool) {++i;continue;}
            retire(i->first,i->second.primary);
            if(destroy) i=entries.erase(i);else ++i;
        }
    }
    template<class Retire> void forget(VkCommandPool pool,VkCommandBuffer cb,Retire retire) noexcept {
        auto i=entries.find(cb);
        if(i==entries.end() || (pool && i->second.pool!=pool)) return;
        retire(cb,i->second.primary);
        if(pool) entries.erase(i); // null pool = individual command reset
    }
};

// A lease covers the *recording*, including possible later resubmissions.
// Return it on re-begin, successful reset, or free, never just on submit,
// present, a camera cut, or a wall-clock timeout. Access under the MV gate.
class TargetCache {
    struct Slot {
        VkCommandBuffer owner{};
        uint64_t lastUse{};
        Sidecar target{};
    };
    struct Frame {
        VkRenderPass pass{};
        Sides sides{};
        VkFramebuffer framebuffer{};
        std::array<Slot*,Max> slots{};
    };
    // Addresses embedded in recorded framebuffers must not move.
    std::array<Slot,64> slots{};
    std::array<Frame,64> frames{};
    uint64_t clock{};
    VkDeviceSize budget;

    template<class Api> void drop(const Api& a,Slot& slot) noexcept {
        auto& t=slot.target;
        if(!t.image) return;
        // No recording can still reference this framebuffer: it would
        // also own this slot. Retire the framebuffer before the image view.
        for(auto& f:frames) if(f.framebuffer &&
            std::find(f.sides.begin(),f.sides.end(),&t)!=f.sides.end()) {
            a.DestroyFramebuffer(t.d,f.framebuffer,nullptr);
            f={};
        }
        used-=t.bytes;
        t.release(a);
        slot={};
    }
public:
    static constexpr VkDeviceSize limit=CacheBudget::base;
    TargetCache(VkDeviceSize cap=limit) noexcept : budget(cap) {}
    VkDeviceSize used{},peak{};
    uint32_t hits{},allocations{},evictions{},pressure{},failures{},frameHits{};
    VkDeviceSize capacity() const noexcept {return budget;}
    template<class Api> void resize(const Api& a,VkDeviceSize cap) noexcept {
        budget=cap;
        while(used>budget) {
            Slot* oldest{};
            for(auto& s:slots) if(!s.owner && s.target.image && (!oldest || s.lastUse<oldest->lastUse))
                oldest=&s;
            if(!oldest) break; // Pinned recordings may temporarily exceed a reduced limit.
            drop(a,*oldest);++evictions;
        }
    }

    void retire(VkCommandBuffer owner) noexcept {
        for(auto& s:slots) if(s.owner==owner) s.owner={};
    }
    template<class Api> void release(const Api& a) noexcept {
        for(auto& s:slots) drop(a,s);
    }

    template<class Api> bool attach(const Api& a,VkDevice device,
        const VkPhysicalDeviceMemoryProperties& props,VkCommandBuffer owner,Targets& t,
        unsigned expansionHeap=UINT32_MAX,bool requireHeap=false,bool residentOnly=false) noexcept {
        if(!budget || (requireHeap && expansionHeap>=props.memoryHeapCount)) return false;
        if(!t.renderPass || !owner || !t.size.width || !t.size.height || !t.pass.eligible()) return false;
        const auto n=t.pass.count;
        t.sides={};t.framebuffer={};
        // Reacquire an intact set as a unit. Avoid taking idle duplicates if
        // this recording already has a compatible depth or color lease.
        const bool fresh=std::none_of(slots.begin(),slots.end(),[&](const Slot& slot){return slot.owner==owner;});
        for(auto& f:frames) {
            if(!f.framebuffer || f.pass!=t.renderPass) continue;
            unsigned j=0;
            for(;j<n;++j) {
                const auto slot=f.slots[j];
                if(!slot || slot->owner!=(fresh ? VK_NULL_HANDLE:owner) ||
                   slot->target.extent.width!=t.size.width || slot->target.extent.height!=t.size.height ||
                   slot->target.format!=t.pass.items[j].format || (slot->target.aspects==DepthStencil)!=(j==t.pass.z)) break;
            }
            if(j!=n || (n<Max && f.slots[n])) continue;
            for(j=0;j<n;++j) {f.slots[j]->owner=owner;f.slots[j]->lastUse=++clock;}
            t.sides=f.sides;t.framebuffer=f.framebuffer;
            ++frameHits;hits+=n;
            return true;
        }
        // During a cut use an intact set or keep the original packed draw.
        // This is not a capacity miss: no eviction, construction or strike.
        if(residentOnly) return false;
        std::array<Slot*,Max> pick{};
        std::array<Sidecar,Max> staged{};
        std::array<VkMemoryRequirements,Max> req{};
        const auto rollback=[&](bool capacity) {
            for(auto& tmp:staged) tmp.release(a);
            t.sides={};
            if(capacity) ++pressure; else ++failures;
            return false;
        };
        const auto chosen=[&](const Slot& s) {
            return std::find(pick.begin(),pick.end(),&s)!=pick.end();
        };
        // Prefer this primary's own attachments, then matching idle ones.
        // Two attachments of the same format must still be distinct.
        unsigned missing=0;
        VkDeviceSize needed=0;
        for(unsigned j=0;j<n;++j) {
            const auto fmt=t.pass.items[j].format;
            const bool depth=j==t.pass.z;
            VkDeviceSize hint{};
            for(auto& s:slots) {
                const auto& v=s.target;
                if(!v.image || v.format!=fmt || v.extent.width!=t.size.width ||
                   v.extent.height!=t.size.height || (v.aspects==DepthStencil)!=depth) continue;
                hint=v.bytes;
                if((s.owner && s.owner!=owner) || chosen(s)) continue;
                if(!pick[j] || s.owner) pick[j]=&s;
                if(s.owner) break;
            }
            if(pick[j]) continue;
            ++missing;
            // Use an existing identical allocation as a cheap early-out
            // when all matching images are busy. Actual sizes are rechecked.
            if(!hint) {
                if(!staged[j].prepare(a,device,t.size,fmt,depth,req[j])) return rollback(false);
                hint=req[j].size;
            }
            if(hint>budget-needed) return rollback(true);
            needed+=hint;
        }

        if(missing) {
            unsigned idle=0;
            VkDeviceSize pinned=used;
            for(auto& s:slots) if(!s.owner && !chosen(s)) {
                ++idle;pinned-=s.target.bytes;
            }
            const VkDeviceSize available=budget-std::min(pinned,budget);
            if(idle<missing || needed>available) return rollback(true);
            needed=0;
            for(unsigned j=0;j<n;++j) if(!pick[j]) {
                if(!staged[j].image && !staged[j].prepare(a,device,t.size,t.pass.items[j].format,
                                                           j==t.pass.z,req[j])) return rollback(false);
                if(req[j].size>available-needed) return rollback(true);
                if(requireHeap || (budget>CacheBudget::base && expansionHeap!=UINT32_MAX)) {
                    // Check the actual image's type bits; a static heap
                    // size or aggregate budget doesn't imply eligibility.
                    for(unsigned k=0;k<props.memoryTypeCount;++k) {
                        const auto& type=props.memoryTypes[k];
                        if(type.heapIndex!=expansionHeap || !(type.propertyFlags&VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) ||
                           (type.propertyFlags&(VK_MEMORY_PROPERTY_PROTECTED_BIT|VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT)))
                            req[j].memoryTypeBits&=~(1u<<k);
                    }
                    if(!req[j].memoryTypeBits) return rollback(true);
                }
                needed+=req[j].size;
            }
            for(unsigned j=0;j<n;++j) if(!pick[j]) {
                for(auto& s:slots) if(!s.owner && !chosen(s) &&
                    (!pick[j] || s.lastUse<pick[j]->lastUse)) pick[j]=&s;
                if(!pick[j]) return rollback(true);
                if(pick[j]->target.image) { drop(a,*pick[j]);++evictions; }
            }
            while(used>budget || needed>budget-used) {
                Slot* oldest{};
                for(auto& s:slots) if(!s.owner && s.target.image && !chosen(s) &&
                    (!oldest || s.lastUse<oldest->lastUse)) oldest=&s;
                if(!oldest) return rollback(true);
                drop(a,*oldest);++evictions;
            }
        }
        for(unsigned j=0;j<n;++j) {
            if(staged[j].image && !staged[j].bind(a,props,req[j])) return rollback(false);
            t.sides[j]=&pick[j]->target;
        }
        Frame* vacant{};
        for(auto& f:frames) {
            if(!f.framebuffer) {if(!vacant) vacant=&f;continue;}
            if(f.pass==t.renderPass && f.sides==t.sides) {
                t.framebuffer=f.framebuffer;
                break;
            }
        }
        if(!t.framebuffer) {
            if(!vacant) {
                for(auto& f:frames) {
                    const bool busy=std::any_of(slots.begin(),slots.end(),[&](const Slot& s) {
                        return s.owner && std::find(f.sides.begin(),f.sides.end(),&s.target)!=f.sides.end();
                    });
                    if(busy) continue;
                    a.DestroyFramebuffer(device,f.framebuffer,nullptr);
                    f={};vacant=&f;break;
                }
            }
            if(!vacant) return rollback(true);
            Sides views=t.sides;
            for(unsigned j=0;j<n;++j) if(staged[j].image) views[j]=&staged[j];
            t.framebuffer=create_frame(a,device,t.renderPass,views,n);
            if(!t.framebuffer) return rollback(false);
            *vacant={t.renderPass,t.sides,t.framebuffer,pick};
        }
        // Publish the whole set only after all Vulkan objects exist.
        for(unsigned j=0;j<n;++j) {
            auto& s=*pick[j];
            if(staged[j].image) {
                s.target=std::exchange(staged[j],Sidecar{});
                used+=s.target.bytes;++allocations;
            } else ++hits;
            s.owner=owner;s.lastUse=++clock;
        }
        peak=std::max(peak,used);
        return true;
    }
};
} // namespace detroitvr::mv
