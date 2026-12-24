#pragma once

#include <array>
#include <cstdint>

namespace detroitvr {

// The native selector indexes 2 * eye + (rendererFrame & 1). There are
// four world targets and four texture objects, followed by two auxiliary
// targets and two textures used by the UI compositor in modes >= 2.
struct StockNativeTargets {
    static constexpr unsigned world=4,count=6;
    using Handles=std::array<uint64_t,count>;
    using Raw=std::array<uint64_t,count*2>;
    struct Slots {
        Handles targets{}, textures{};
        bool operator==(const Slots&) const = default;
        Raw packed() const noexcept {
            return {targets[0],targets[1],targets[2],targets[3],
                    textures[0],textures[1],textures[2],textures[3],
                    targets[4],targets[5],textures[4],textures[5]};
        }
    };
    static_assert(sizeof(Raw)==96);
    struct Binding {
        uint64_t image{},view{},memory{},offset{},size{};
        uint64_t image_generation{},view_generation{},memory_generation{};
        bool operator==(const Binding&) const = default;
        bool valid() const noexcept {
            return image && view && memory && size && size<=UINT64_MAX-offset &&
                image_generation && view_generation && memory_generation;
        }
        bool separate(const Binding& other) const noexcept {
            return valid() && other.valid() && image!=other.image && view!=other.view &&
                (memory!=other.memory || (memory_generation==other.memory_generation &&
                (offset+size<=other.offset || other.offset+other.size<=offset)));
        }
    };
    uint64_t pool{};
    uint32_t width{},height{},format{};
    Slots slots{};
    std::array<Binding,count> storage{};
    // Allow for implementation padding (16.3125 MiB per 1850x1041 allocation
    // on the test GPU) in addition to the 96 MiB logical image budget.
    static constexpr uint64_t storage_budget=120ull*1024*1024;
    static constexpr bool supported(uint32_t w,uint32_t h) noexcept {
        // Six RGBA16F outputs, no aliasing the desktop's transient heap.
        return w>=320 && h>=180 && w<=4096 && h<=4096 &&
            uint64_t{w}*h*count*8<=96*1024*1024;
    }

    // All callbacks are on the engine's target-pool create/retire boundary.
    // Registration is incremental; publication is a single whole-bank commit.
    template<class Pool> bool build(Pool& p) noexcept {
        if(pool || !p.address || !supported(p.width,p.height) || !p.format || !p.matches(Slots{})) return false;
        StockNativeTargets next{p.address,p.width,p.height,p.format};
        uint64_t available=storage_budget;
        for(unsigned i=0;i<count;++i) {
            auto& texture=next.slots.textures[i];
            auto& target=next.slots.targets[i];
            if(!p.allocate(texture,target,next.storage[i]) || !texture || !target ||
               !next.storage[i].valid() || next.storage[i].size>available) {
                next.release(p);
                return false;
            }
            available-=next.storage[i].size;
            for(unsigned j=0;j<i;++j) {
                if(texture==next.slots.textures[j] || target==next.slots.targets[j] ||
                   !next.storage[i].separate(next.storage[j])) {
                    next.release(p);
                    return false;
                }
            }
        }
        if(!p.replace(Slots{},next.slots)) {
            next.release(p);
            return false;
        }
        *this=next;
        return true;
    }

    template<class Pool> bool retire(Pool& p) noexcept {
        if(!pool || p.address!=pool || !p.replace(slots,Slots{})) return false;
        const bool complete=release(p);
        *this={};
        return complete;
    }
private:
    template<class Pool> bool release(Pool& p) noexcept {
        bool ok=true;
        // A target owns a view of its texture. Remove all target registrations
        // first. Never try to free a foreign address on a failed registration.
        for(auto& set:{&slots.targets,&slots.textures}) {
            for(unsigned i=count;i;--i) {
                auto& value=(*set)[i-1];
                if(!value) continue;
                for(unsigned j=0;j+1<i;++j) if((*set)[j]==value) (*set)[j]=0;
                ok=p.remove(set==&slots.targets,value) && ok;
            }
        }
        return ok;
    }
};
} // namespace detroitvr
