#pragma once

#include <array>
#include <cstdint>
#include <memory>

namespace detroitvr {

// Mapping the native table and publishing an admissible B28 snapshot are
// different events. The alias token expires with this exact image binding.
struct StockViewportPublication {
    bool accepted{};
    uint64_t allocation_generation{}, begin{};
    std::weak_ptr<const uint64_t> conflict;
};

// A timing hint, never a substitute for checking either actual upload.
// Only delay a NEW pair if the same physical slot has collided twice and
// two consecutive alternatives have really published in the same ring.
class StockViewportPacing {
    struct Slot {
        StockViewportPublication sample;
        bool repeated{};
    };
    struct Cycle {
        std::array<Slot,4> slots{};
        bool confirms(uint32_t period,uint64_t frame,const StockViewportPublication& sample) const {
            const auto& prior=slots[frame%period].sample;
            if(prior.allocation_generation!=sample.allocation_generation || prior.begin!=sample.begin ||
               prior.accepted!=sample.accepted) return false;
            if(!sample.accepted && (prior.conflict.expired() || prior.conflict.owner_before(sample.conflict) ||
               sample.conflict.owner_before(prior.conflict))) return false;
            for(uint32_t i=0;i<period;++i) {
                const auto& slot=slots[i];
                if(slot.repeated && !slot.sample.conflict.expired() &&
                   slots[(i+1)%period].sample.accepted && slots[(i+2)%period].sample.accepted) return true;
            }
            return false;
        }
        void observe(uint32_t period,uint64_t frame,const StockViewportPublication& sample) {
            const auto index=frame%period;
            const auto& old=slots[index].sample;
            const bool repeated=old.allocation_generation && !sample.accepted && !old.accepted &&
                !old.conflict.expired() && !old.conflict.owner_before(sample.conflict) &&
                !sample.conflict.owner_before(old.conflict);
            for(uint32_t i=0;i<period;++i) {
                const auto& prior=slots[i].sample;
                if(!prior.allocation_generation) continue;
                const bool same=sample.allocation_generation==prior.allocation_generation && sample.begin==prior.begin;
                if(same!=(i==index) || (same && prior.accepted!=sample.accepted)) {
                    slots={};
                    slots[index]={sample,false};
                    return;
                }
            }
            slots[index]={sample,repeated};
        }
        bool delay(uint32_t period,uint64_t frame) const {
            const auto& a=slots[frame%period];
            const auto& b=slots[(frame+1)%period];
            if(!(a.repeated && !a.sample.conflict.expired()) &&
               !(b.repeated && !b.sample.conflict.expired())) return false;
            for(uint32_t step=1;step<=2;++step)
                if(slots[(frame+step)%period].sample.accepted &&
                    slots[(frame+step+1)%period].sample.accepted) return true;
            return false;
        }
    };
    // Detroit's rotating resources use three or four slots. Validate the
    // address sequence instead of assuming cpu_frame equals the ring index.
    std::array<Cycle,2> cycles{};
    uint64_t last{},cut{};
public:
    void observe(uint64_t camera_cut,uint64_t frame,const StockViewportPublication& sample) {
        if(!frame || !camera_cut || !sample.allocation_generation ||
            (!sample.accepted && sample.conflict.expired())) { *this={};return; }
        if(frame<=last || frame-last>8) cycles={};
        // A cut resets eye history, not necessarily the physical upload ring.
        // Never defer on a new shot until its first publication revalidates
        // the predicted address, acceptance and live collision lifetime.
        if(cut!=camera_cut) {
            for(uint32_t i=0;i<cycles.size();++i)
                if(camera_cut<=cut || camera_cut-cut!=1 || frame<=last || frame-last>3 ||
                    !cycles[i].confirms(3+i,frame,sample)) cycles[i]={};
        }
        last=frame;cut=camera_cut;
        for(uint32_t i=0;i<cycles.size();++i) cycles[i].observe(3+i,frame,sample);
    }
    bool delay_left(uint64_t camera_cut,uint64_t frame) const {
        if(!cut || camera_cut!=cut || frame<=last || frame-last>8) return false;
        return cycles[0].delay(3,frame) || cycles[1].delay(4,frame);
    }
};
} // namespace detroitvr
