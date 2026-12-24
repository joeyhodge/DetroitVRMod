#pragma once

#include "common/QuanticTemporalCamera.hpp"
#include <optional>

namespace detroitvr {

// Single-owner, bounded experiment. The owner supplies completion for all
// producers *and* readers. No game descriptor, XR lease or implicit wait.
class StockTemporalHistory {
public:
    using Matrix=stereo::Matrix4;
    struct Context {
        uint64_t session{},space{},camera{},cut{},calibration{},allocation{};
        uint32_t width{},height{};
        Matrix crop{};
        bool operator==(const Context&) const = default;
    };
    struct Eye {
        Matrix unjittered{};
        uint64_t tick{},model_sample{},skin_sample{},depth_writer{},color_writer{};
        uint64_t motion_from_tick{},model_from{},skin_from{};
    };
    struct Pair {
        Context context;
        uint64_t schedule{};
        std::array<Eye,2> eyes{};
        bool same_simulation{};
    };
    struct Work {
        uint64_t ticket{};
        bool blend{};
        unsigned source{},destination{}; // banks, not eyes
        std::array<stereo::QuanticTemporalMatrices,2> matrices{};
    };
    enum class Done : uint8_t { Producer, LastReader };
    enum class Status { Stale, Pending, Discarded, Published };

    void invalidate() noexcept {
        previous.reset();
        if(pending) pending->reject=true; // retain banks until both queues retire
    }
    bool busy() const noexcept {return pending.has_value();}
    std::optional<Work> begin(const Pair& next) noexcept {
        if(pending) return {};
        const auto& c=next.context;
        const auto& l=next.eyes[0];
        const auto& r=next.eyes[1];
        if(!next.schedule || !c.session || !c.space || !c.camera || !c.calibration ||
           !c.allocation || !c.width || !c.height || !l.tick || !r.tick ||
           !l.model_sample || !r.model_sample || !l.skin_sample || !r.skin_sample ||
           !l.depth_writer || !r.depth_writer || l.depth_writer==r.depth_writer ||
           !l.color_writer || !r.color_writer || l.color_writer==r.color_writer ||
           (next.same_simulation ? (l.tick!=r.tick || l.model_sample!=r.model_sample || l.skin_sample!=r.skin_sample)
                                 : (r.tick!=l.tick+1)) || serial==UINT64_MAX) {
            invalidate();return {};
        }
        bool reuse=previous && previous->context==c && previous->same_simulation==next.same_simulation &&
            next.schedule==previous->schedule+1 && l.tick==previous->eyes[1].tick+1;
        for(unsigned i=0;reuse && i<2;++i) {
            const auto& now=next.eyes[i];
            const auto& last=previous->eyes[i];
            reuse=now.motion_from_tick==last.tick && now.model_from==last.model_sample && now.skin_from==last.skin_sample;
        }
        Work w{++serial,reuse,bank,bank^1u};
        for(unsigned i=0;i<2;++i) {
            const auto& current=next.eyes[i].unjittered;
            if(!stereo::prepare_quantic_temporal_matrices(current,
                reuse ? previous->eyes[i].unjittered : current,reuse ? older[i] : current,c.crop,w.matrices[i])) {
                invalidate();return {};
            }
        }
        pending=Pending{next,w};
        return w;
    }

    Status retire(uint64_t ticket,unsigned eye,Done stage,bool success) noexcept {
        if(!pending || ticket!=pending->work.ticket || eye>1 ||
            (stage!=Done::Producer && stage!=Done::LastReader)) return Status::Stale;
        const auto bit=1u<<(2*eye+unsigned(stage));
        if(pending->finished & bit) return Status::Stale;
        pending->reject|=!success;
        pending->finished|=bit;
        if(pending->finished!=15) return Status::Pending;
        const bool discard=pending->reject;
        if(discard) previous.reset();
        else {
            for(unsigned i=0;i<2;++i)
                older[i]=(pending->work.blend ? previous->eyes[i] : pending->pair.eyes[i]).unjittered;
            previous=pending->pair;
            bank=pending->work.destination;
        }
        pending.reset();
        return discard ? Status::Discarded : Status::Published;
    }
private:
    struct Pending {Pair pair;Work work;unsigned finished{};bool reject{};};
    uint64_t serial{};
    unsigned bank{};
    std::array<Matrix,2> older{};
    std::optional<Pair> previous;
    std::optional<Pending> pending;
};
} // namespace detroitvr
