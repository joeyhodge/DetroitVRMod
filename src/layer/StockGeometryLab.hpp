#pragma once

#include "common/Log.hpp"
#include "engine/PrivateCameraResources.hpp"
#include "engine/PrivateNativeCameraObserver.hpp"
#include "engine/StockSingleViewport.hpp"

#include <algorithm>
#include <sstream>

namespace detroitvr {

struct DeviceState;

// Locked by the submission journal. A new writer cancels the prior candidate,
// even when the buffer was recycled at exactly the same offset.
class StockGeometryLab {
    using R=PrivateCameraResources;
    using S=R::Submission;
    using Call=R::RecordedCameraCommand;
    using View=StockSingleViewport;
    uint64_t pair{}, producer{};
    VkQueue queue{};
    R::BufferSlice output{};
    unsigned budgets{},attempts{},readerBudget{},received{};
    static const Call* call(const S& s,uint64_t ordinal) {
        for(const auto& e:s.execution_order) if(e.ordinal==ordinal && e.kind==S::Execution::Kind::Shader &&
            e.recording && e.index<e.recording->calls.size()) return &e.recording->calls[e.index];
        return nullptr;
    }
    static std::optional<View::Sample> camera(const S::OriginalMatrixWrite& w,uint32_t& first) {
        const auto& n=w.viewport.native;
        if(!n || !n->owner || !n->owner->source) return {};
        const auto& table=*n->owner->source;
        std::optional<View::Sample> sample;
        for(const auto& row:table.members) {
            if(row.auxiliary_camera || !row.packet || !row.packet->preparation ||
                (w.viewport.stock_first && *w.viewport.stock_first!=row.first)) continue;
            auto frame=PrivateNativeEyeRequest::frame_key(row.packet->preparation->source);
            auto match=View::recorder().find(frame);
            if(!match) continue;
            if(sample || !w.host_inputs[0].viewport_pair(row.first)) return {};
            first=row.first;
            sample=match;
        }
        return sample;
    }
public:
    VkResult forward(const DeviceState&,R&,R::HostReader,const S&,uint32_t,const VkSubmitInfo*,
                     VkFence,PFN_vkQueueSubmit) noexcept;
    void shutdown(VkDevice device) noexcept;
    static StockGeometryLab& instance() {
        static StockGeometryLab lab;
        return lab;
    }
    void observe(const S& s,uint32_t count,const VkSubmitInfo* submits) noexcept try {
        if(!count || !submits || !s.queue) return;
        if((!received++ || (!s.original_matrix_writes.empty() && !(attempts++%720)))) {
            std::ostringstream status;
            status<<"Native geometry journal submit="<<s.sequence<<" family="<<s.family
                <<" live="<<s.recordings_current<<" writers="<<s.original_matrix_writes.size()
                <<" readers="<<s.original_matrix_reads.size()<<" slots="<<s.submitted_position_reads.size()
                <<" rejects="<<(s.original_matrix_rejection ? s.original_matrix_rejection : "-");
            log::write(log::Level::Info,status.str());
        }
        for(const auto& [o,w]:s.original_matrix_writes) {
            pair=0;
            uint32_t first{};
            const auto sample=camera(w,first);
            auto c=call(s,o);
            if(!sample || !c) continue;
            pair=sample->key.pair;
            producer=s.sequence;
            output=w.output;
            queue=s.queue;
            budgets=12;
            readerBudget=3;
            std::ostringstream line;
            line<<"Native geometry source pair="<<pair<<" submit="<<producer<<":"<<o
                <<" tick="<<sample->key.frame.engine_frame<<" history="<<sample->continued
                <<" family="<<s.family<<" live="<<s.recordings_current
                <<" batches="<<count<<":"<<submits[0].commandBufferCount<<":"<<bool(submits[0].pNext)
                <<" rows="<<first<<":"<<w.host_inputs[0].size<<" count="<<w.selectors.size();
            for(const auto& b:c->buffers) line<<" B"<<b.binding<<"="<<b.offset<<":"<<b.range<<":"<<b.usage;
            log::write(log::Level::Info,line.str());
        }
        if(!pair || s.sequence<producer ||
           !budgets || s.original_matrix_reads.empty()) return;
        std::ostringstream line;
        unsigned total{},direct{},indexed{},positions{},tangents{};
        for(const auto& [o,r]:s.original_matrix_reads) {
            if(r.input.buffer!=output.buffer || r.input.buffer_generation!=output.buffer_generation ||
               r.input.offset!=output.offset) continue;
            const auto* c=call(s,o);
            if(!c || !c->indexed) continue;
            ++total;
            auto a=std::get_if<Call::IndexedArguments>(&*c->indexed);
            direct+=a!=nullptr;
            if(!c->geometry) continue;
            ++indexed;
            const auto slots=s.submitted_position_reads.find(o);
            if(slots==s.submitted_position_reads.end()) continue;
            ++positions;
            tangents+=std::any_of(slots->second.begin(),slots->second.end(),
                [](const auto& slot){return slot.binding==40;});
            if(positions>4) continue;
            line<<" ["<<o<<" "<<std::hex<<c->geometry->vs<<":"<<c->geometry->fs<<std::dec;
            if(a) line<<" n="<<a->indices<<":"<<a->instances<<":"<<a->first_index<<":"<<a->vertex_offset<<":"<<a->first_instance;
            line<<" idx="<<c->geometry->index.type<<":"<<c->geometry->index.slice.size;
            for(const auto& b:slots->second) line<<" B"<<b.binding<<"="<<b.element<<":"<<b.offset<<":"<<b.range<<":"<<b.usage;
            line<<"]";
        }
        if(!total) {
            if(readerBudget) {
                --readerBudget;
                auto& in=s.original_matrix_reads.begin()->second.input;
                std::ostringstream reason;
                reason<<"Native geometry unmatched pair="<<pair<<" same="<<(in.buffer==output.buffer)
                    <<" offsets="<<in.offset<<':'<<output.offset<<" ranges="<<in.size<<':'<<output.size;
                log::write(log::Level::Info,reason.str());
            }
            return;
        }
        --budgets;
        std::ostringstream h;
        h<<"Native geometry readers pair="<<pair<<" submit="<<s.sequence<<" sameQueue="<<(s.queue==queue)<<" batches="<<count<<":"
          <<submits[0].commandBufferCount<<":"<<bool(submits[0].pNext)
          <<" reads="<<total<<" direct="<<direct<<" indexed="<<indexed<<" positions="<<positions<<" tangents="<<tangents;
        log::write(log::Level::Info,h.str()+line.str());
    } catch(...) {pair=0;}
};
}
