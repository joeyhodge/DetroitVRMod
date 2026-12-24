#pragma once

#include "PrivateCameraResources.hpp"
#include "PrivateCameraImageLineage.hpp"

#include <algorithm>

namespace detroitvr {

// One applied eye, one sealed viewport upload and one same-queue generated
// output. The seed copy and barrier must already be proven by the journal.
// A read proof is not world coverage, culling or a display receipt.
class PrivateGeneratedGeometry {
    using R=PrivateCameraResources;
    using L=PrivateCameraImageLineage;
    using Execution=R::Submission::Execution;
public:
    void reset() { m_writer.reset(); }
    bool observe(const L::Camera& camera,const PrivateCameraSharedBuffer& viewport,const R::Submission& s) {
        if(!camera.transaction || !camera.eye_state.valid() || !viewport ||
            !s.recordings_current || s.result!=VK_SUCCESS || !s.sequence || !s.queue) return false;
        for(const auto& e:s.execution_order) {
            if(e.kind==Execution::Kind::BufferWrite && m_writer) {
                if(!e.recording || e.index>=e.recording->buffer_writes.size()) return false;
                const auto& written=e.recording->buffer_writes[e.index].resource;
                // Private geometry is immutable after publication, including
                // across later original submits on the same graphics queue.
                if(!written || written->allocation==m_writer->output.allocation) return false;
            }
            if(e.kind!=Execution::Kind::Shader || !e.recording || e.index>=e.recording->calls.size()) continue;
            const auto& call=e.recording->calls[e.index];
            if(!call.generated_seed || std::none_of(call.redirections.begin(),call.redirections.end(),
                [&](const auto& redirect){return redirect.transaction==camera.transaction;})) continue;
            const auto it=s.submitted_generated_writes.find(e.ordinal);
            if(m_writer || it==s.submitted_generated_writes.end()) return false;
            const auto& write=it->second;
            if(write.transaction!=camera.transaction || !write.viewport.same_allocation(viewport) ||
                write.selectors.empty() || !write.output.buffer || !write.output.allocation ||
                !e.ordinal || write.visibility!=e.ordinal+1 || write.visibility>s.execution_order.size())
                return false;
            const auto& barrier=s.execution_order[write.visibility-1];
            if(barrier.kind!=Execution::Kind::Barrier || barrier.ordinal!=write.visibility ||
                barrier.batch!=e.batch || barrier.recording!=e.recording || barrier.command!=e.command ||
                barrier.event!=e.event+1 || barrier.index>=barrier.recording->barriers.size()) return false;
            const auto& published=barrier.recording->barriers[barrier.index];
            if(published.buffers.size()!=1 || published.buffers.front().resource!=write.output) return false;
            m_writer=Writer{camera,operation(s,e),operation(s,barrier),write.output,write.selectors};
        }
        return true;
    }
    struct Proof {
        L::Operation producer, dependency;
        L::Resource buffer;
    };
    bool accepts_read(const L::Camera& camera,VkQueue queue,uint64_t submit,uint64_t execution,
        const R::GeneratedDrawRead& read,std::span<const uint32_t> family) const {
        return m_writer && m_writer->camera==camera && reinterpret_cast<uintptr_t>(queue)==m_writer->visible.queue &&
            (submit>m_writer->visible.submit || (submit==m_writer->visible.submit && execution>m_writer->visible.execution)) &&
            read.transaction==camera.transaction && read.output==m_writer->output && !read.lanes.empty() && !family.empty() &&
            std::none_of(read.lanes.begin(),read.lanes.end(),[&](uint32_t lane) {
                return lane>=m_writer->selectors.size() || std::find(family.begin(),family.end(),m_writer->selectors[lane])==family.end();
            });
    }
    std::optional<Proof> reader(const L::Camera& camera,const R::Submission& s,
        const L::Operation& reader,std::span<const uint32_t> family) const {
        if(!m_writer || m_writer->camera!=camera || !s.recordings_current || s.result!=VK_SUCCESS ||
            reader.queue!=reinterpret_cast<uintptr_t>(s.queue) || reader.submit!=s.sequence ||
            reader.queue!=m_writer->visible.queue || reader.submit<m_writer->visible.submit ||
            (reader.submit==m_writer->visible.submit && reader.execution<=m_writer->visible.execution) ||
            !reader.execution || reader.execution>s.execution_order.size() || family.empty()) return {};
        const auto& exec=s.execution_order[reader.execution-1];
        if(!exec.recording || exec.kind!=Execution::Kind::Shader || operation(s,exec)!=reader) return {};
        const auto found=s.submitted_generated_reads.find(reader.execution);
        if(found==s.submitted_generated_reads.end() || !accepts_read(camera,s.queue,s.sequence,reader.execution,found->second,family))
            return {};
        const auto& b=m_writer->output;
        return Proof{m_writer->dispatch,m_writer->visible,
            {reinterpret_cast<uintptr_t>(b.buffer),b.buffer_generation,reinterpret_cast<uintptr_t>(b.allocation),
                b.allocation_generation,b.memory_offset,b.size,L::Kind::Buffer}};
    }
private:
    static L::Operation operation(const R::Submission& s,const Execution& e) {
        return {reinterpret_cast<uintptr_t>(s.queue),s.sequence,reinterpret_cast<uintptr_t>(e.command),
            e.recording->generation,e.event,e.ordinal};
    }
    struct Writer {
        L::Camera camera;
        L::Operation dispatch, visible;
        R::BufferSlice output;
        std::vector<uint32_t> selectors;
    };
    std::optional<Writer> m_writer;
};

} // namespace detroitvr
