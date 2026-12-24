#include "layer/StockGeometryLab.hpp"
#if __has_include("StockGeometryPrograms.inc")
#include "layer/StockGeometryGpu.hpp"
#include "engine/StockGeometryReader.hpp"
#include "engine/StockClothReader.hpp"
#endif

namespace detroitvr {
#if __has_include("StockGeometryPrograms.inc")
namespace {

bool exact(const Access& b,const Slice& s) {
    return b.buffer==s.buffer && b.allocation==s.allocation &&
        b.buffer_generation==s.buffer_generation && b.allocation_generation==s.allocation_generation &&
        b.offset==s.offset && b.allocation_offset==s.memory_offset && b.range==s.size;
}

} // namespace
#endif

void StockGeometryLab::shutdown(VkDevice device) noexcept {
#if __has_include("StockGeometryPrograms.inc")
    // As for all of Detroit's own child objects, the caller has completed
    // device work before vkDestroyDevice. Never wait on the present path.
    if(device==gpu.device) gpu.release();
#endif
}

VkResult StockGeometryLab::forward(const DeviceState& dev,R& resources,R::HostReader read,const S& s,
        uint32_t count,const VkSubmitInfo* submits,VkFence fence,PFN_vkQueueSubmit send) noexcept {
    if(!send) return VK_ERROR_INITIALIZATION_FAILED;
    const auto original=[&]() {return send(s.queue,count,submits,fence);};
    observe(s,count,submits);
#if __has_include("StockGeometryPrograms.inc")
    if(gpu.failed || (gpu.device && gpu.device!=dev.device)) return original();
    unsigned command{};
    VkSubmitInfo batch{};
    std::vector<VkCommandBuffer> list;
    try {
        gpu.poll();
        const bool writer=!s.original_matrix_writes.empty();
        // Keep only readers of this publication. Never submit to another
        // queue on its behalf, even when the two queues share a family.
        if(gpu.assembled && (writer || !s.recordings_current || gpu.age>=48 ||
                             gpu.batches>=maxBatches || gpu.draws>=max_draws)) gpu.age=100;
        if(gpu.assembled && gpu.age==100 && gpu.owner==s.queue) gpu.seal(send);
        if(!s.recordings_current || !s.queue || count!=1 || !submits || submits->pNext ||
           !submits->commandBufferCount || submits->commandBufferCount>64 || !submits->pCommandBuffers ||
           s.family>=dev.stock_sync_families.size()) return original();
        constexpr auto flags=VK_QUEUE_COMPUTE_BIT|VK_QUEUE_GRAPHICS_BIT;
        if((dev.stock_sync_families[s.family].queueFlags&flags)!=flags ||
           (gpu.owner && gpu.owner!=s.queue)) return original();
        // Report only submitted draws, including draws without a B24 witness.
        // Never use this inventory to select buffers or issue geometry.
        if(!writer && gpu.assembled && !gpu.measured && s.sequence>gpu.live.submit) {
            std::ostringstream gaps;
            unsigned missed{};
            for(const auto& e:s.execution_order) {
                if(e.kind!=S::Execution::Kind::Shader || !e.recording || e.index>=e.recording->calls.size()) continue;
                const auto& c=e.recording->calls[e.index];
                if(!c.geometry || !c.indexed ||
                   (c.direct_pass_matrix_reader && stock_cloth(c.geometry->vs)!=ClothStream::None)) continue;
                const bool matrix=s.original_matrix_reads.contains(e.ordinal);
                if(matrix && stock_reader(c.geometry->vs)!=StockReader::Unknown) continue;
                if(++missed>32) continue;
                const auto* args=std::get_if<Call::IndexedArguments>(&*c.indexed);
                gaps<<" ["<<std::hex<<c.geometry->vs<<':'<<c.geometry->fs<<std::dec
                    <<" indices="<<(args ? args->indices : 0)<<" witness="<<c.original_matrix_reader<<':'<<matrix
                    <<" slots="<<s.submitted_position_reads.contains(e.ordinal);
                if(c.buffer_rejection.reason) gaps<<" reject="<<c.buffer_rejection.reason<<':'<<c.buffer_rejection.binding;
                for(const auto& b:c.buffers) if(b.set==1 && b.binding==24)
                    gaps<<" b24="<<b.stages<<':'<<b.range;
                gaps<<']';
            }
            if(missed) log::write(log::Level::Info,"Native reader census pair="+std::to_string(gpu.live.pair)+
                " submit="+std::to_string(s.sequence)+" commands="+std::to_string(missed)+gaps.str());
        }
        if(!writer && (!gpu.assembled || gpu.measured || s.sequence<=gpu.live.submit ||
           (s.original_matrix_reads.empty() && s.submitted_position_reads.empty()))) return original();
        // Pay for pipeline creation before the sampled camera's short
        // recording window. Do not let a warm-up writer choose the queue.
        if(writer && !gpu.device) {
            const auto instance=LayerState::instance().get_instance(dev.instance);
            auto query=instance && instance->next_get_instance_proc_addr ?
                reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(instance->next_get_instance_proc_addr(
                    dev.instance,"vkGetPhysicalDeviceProperties")) : nullptr;
            VkPhysicalDeviceProperties properties{};
            if(query && dev.physical_device) query(dev.physical_device,&properties);
            if(properties.limits.maxPerStageDescriptorStorageBuffers<5 ||
               properties.limits.maxDescriptorSetStorageBuffers<5)
                throw std::runtime_error("storage descriptor limit");
            const auto start=std::chrono::steady_clock::now();
            gpu.open(dev,s);
            gpu.owner=VK_NULL_HANDLE;
            log::write(log::Level::Info,"Native lab ready family="+std::to_string(s.family)+" initUs="+
                std::to_string(std::chrono::duration_cast<std::chrono::microseconds>(
                    std::chrono::steady_clock::now()-start).count()));
        }
        if(s.family!=gpu.family) return original();

        // A private tail may borrow an input only if the original submit
        // did not release its queue ownership or subsequently overwrite it.
        const auto stable=[&](VkBuffer buffer,VkDeviceMemory memory,uint64_t ordinal) {
            for(const auto& e:s.execution_order) if(e.ordinal>ordinal && e.recording) {
                const auto& record=*e.recording;
                if(e.kind==S::Execution::Kind::Barrier) {
                    if(e.index>=record.barriers.size()) return false;
                    for(const auto& b:record.barriers[e.index].buffers) {
                        const auto& d=b.declaration;
                        if(d.buffer==buffer && d.srcQueueFamilyIndex!=d.dstQueueFamilyIndex) return false;
                    }
                } else if(e.kind==S::Execution::Kind::BufferWrite) {
                    if(e.index>=record.buffer_writes.size()) return false;
                    const auto& b=record.buffer_writes[e.index].resource;
                    if(!b || b->buffer==buffer || b->allocation==memory) return false;
                } else if(e.kind==S::Execution::Kind::Shader) {
                    if(e.index>=record.calls.size()) return false;
                    for(const auto& b:record.calls[e.index].buffers)
                        if(!b.read_only && b.buffer==buffer) return false;
                }
            }
            return true;
        };
        const auto valid=[&](const Access& b,uint64_t ordinal) {
            if(!b.read_only || !b.range || !(b.usage&VK_BUFFER_USAGE_STORAGE_BUFFER_BIT)) return false;
            const auto slice=resources.buffer_slice(b.buffer,b.offset,b.range);
            return slice && exact(b,*slice) && stable(b.buffer,b.allocation,ordinal);
        };
        const auto reject=[&](const char* reason) {
            log::write(log::Level::Info,std::string("Native lab rejected: ")+reason);
            return original();
        };
        if(writer) {
            if(gpu.assembled || gpu.inFlight) return original();
            Source src{};
            const auto& [o,w]=*s.original_matrix_writes.rbegin();
            const auto sample=camera(w,src.first);
            if(!sample || sample->key.pair==gpu.lastPair) return original();
            auto c=call(s,o);
            if(!c || w.selectors.empty() || w.selectors.size()>max_lanes) return reject("scope");
            src.pair=sample->key.pair;src.submit=s.sequence;src.ordinal=o;
            src.original=w.output;src.rows=sample->rows;
            src.lenses=sample->projection;src.continued=sample->continued;
            for(const auto& b:c->buffers) if(!b.set && (b.binding==26 || b.binding==27)) {
                if(!valid(b,o) || b.update_after_bind || b.range%64 || src.model[b.binding-26].buffer)
                    return reject("model binding");
                src.model[b.binding-26]={b.buffer,b.offset,b.range};
            }
            std::vector<uint32_t> ids(w.selectors.size());
            auto bytes=std::as_writable_bytes(std::span(ids));
            if(w.host_inputs[2].size!=bytes.size() ||
                (!resources.read_sealed_matrix_input(w.host_inputs[2],bytes,read) &&
                 !resources.read_generated_bytes(w.host_inputs[2],bytes,read,nullptr,true))) return reject("object index");
            if(!src.inputs.select(ids,w.selectors,src.first,std::min(src.model[0].range,src.model[1].range)/64))
                return reject("no active lanes");
            gpu.owner=s.queue;
            gpu.reset(std::move(src));
        }
        const auto& src=gpu.live;
        std::vector<Draw> jobs;
        uint32_t triangles{};
        const auto belongs=[&](const S::OriginalMatrixRead& r) {
            const auto& b=r.input;
            return b.buffer==src.original.buffer && b.buffer_generation==src.original.buffer_generation &&
                b.offset==src.original.offset && b.allocation_generation==src.original.allocation_generation &&
                b.allocation==src.original.allocation && b.memory_offset==src.original.memory_offset;
        };
        // Re-establish the exact live matrix slot for the pinned geometry
        // shaders only. The production, complete-layout witness is unchanged.
        const auto local_matrix=[&](const Call& c,bool& shared)->std::optional<S::OriginalMatrixRead> {
            if(!c.original_matrix_reader || !c.attachment_writes_only || !c.potential_work || c.packed_replay ||
               !c.redirections.empty() || s.replacement || !c.geometry || !c.position_table ||
               stock_reader(c.geometry->vs)==StockReader::Unknown) return {};
            const Access* matrices{};
            for(const auto& b:c.buffers) if(b.set==1 && b.binding==24) {
                if(matrices || !b.read_only || (b.stages!=VK_SHADER_STAGE_VERTEX_BIT &&
                   b.stages!=(VK_SHADER_STAGE_VERTEX_BIT|VK_SHADER_STAGE_FRAGMENT_BIT)))
                    return {};
                matrices=&b;
            }
            if(!matrices) return {};
            shared=matrices->stages!=VK_SHADER_STAGE_VERTEX_BIT;
            const auto input=resources.original_matrix_binding(*matrices,&*c.position_table);
            const auto rows=resources.generated_binding(c,0,52,VK_SHADER_STAGE_VERTEX_BIT,VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
            if(!input || !rows || rows->size!=32*sizeof(Row)) return {};
            auto lanes=resources.generated_lanes(c,*input,read,true);
            if(!lanes) return {};
            const auto* indirect=std::get_if<Call::IndexedIndirectSource>(&*c.indexed);
            return S::OriginalMatrixRead{*input,std::move(*lanes),{*rows,indirect ? indirect->arguments : Slice{}}};
        };
        const auto same_camera=[&](const Slice& pass,uint64_t ordinal) {
            // Prefer direct matrix evidence. A device-only pass may instead
            // share the exact B53 slice with a proved reader in this submit.
            std::array<std::byte,192> matrices{};
            if(resources.read_generated_bytes(pass,matrices,read))
                return cloth_camera_matches(matrices,src.rows);
            for(const auto& [peer,other]:s.original_matrix_reads) {
                if((writer && peer<=src.ordinal) || !belongs(other) ||
                   !std::ranges::any_of(other.lanes,[&](auto lane){return src.inputs.contains(lane);})) continue;
                const auto* sibling=call(s,peer);
                if(!sibling || !sibling->geometry || stock_reader(sibling->geometry->vs)==StockReader::Unknown) continue;
                const auto b=resources.generated_binding(*sibling,2,53,VK_SHADER_STAGE_VERTEX_BIT,VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
                if(b && *b==pass && stable(pass.buffer,pass.allocation,std::min(ordinal,peer))) return true;
            }
            return false;
        };
        // Walk submitted order, not map order by pipeline. Cloth has no
        // generated matrix lane and must never manufacture a B24 witness.
        for(const auto& execution:s.execution_order) {
            const auto o=execution.ordinal;
            if((writer && o<=src.ordinal) || gpu.draws+jobs.size()>=max_draws ||
               execution.kind!=S::Execution::Kind::Shader || !execution.recording ||
               execution.index>=execution.recording->calls.size()) continue;
            const auto* c=&execution.recording->calls[execution.index];
            if(!c->geometry || !c->indexed) continue;
            const auto clothStream=c->direct_pass_matrix_reader ? stock_cloth(c->geometry->vs) : ClothStream::None;
            const bool cloth=clothStream!=ClothStream::None;
            auto positions=s.submitted_position_reads.find(o);
            const auto recorded=s.original_matrix_reads.find(o);
            const auto* matrix=recorded==s.original_matrix_reads.end() ? nullptr : &recorded->second;
            std::optional<S::OriginalMatrixRead> local;
            bool shared{};
            if(!cloth && !matrix && positions!=s.submitted_position_reads.end() && c->original_matrix_reader &&
               stock_reader(c->geometry->vs)!=StockReader::Unknown) {
                const auto& scope=c->render_scope ? c->render_scope : execution.inherited_scope;
                if(!scope || !std::ranges::any_of(scope->attachments,[](const auto& a) {
                    return a.roles==R::DepthStencil && a.image.format==VK_FORMAT_D32_SFLOAT_S8_UINT;
                })) continue;
                local=local_matrix(*c,shared);
                if(local) matrix=&*local;
                else ++gpu.unresolvedMatrix;
            }
            if(!cloth && (!matrix || !belongs(*matrix))) continue;
            if(cloth) ++gpu.clothReads;
            else ++gpu.readers;
            const auto reader=stock_reader(c->geometry->vs);
            if(!cloth && reader==StockReader::Unknown) {
                ++gpu.unknownReaders;
                if(!gpu.unknownVS) gpu.unknownVS=c->geometry->vs;
                continue;
            }
            auto& missing=cloth ? gpu.clothMissing : gpu.missingInput;
            if(positions==s.submitted_position_reads.end() ||
               bool(c->tangent_table)!=bool(stock_normal_words(reader))) {
                ++missing;
                continue;
            }
            const auto before=jobs.size();
            const auto pass=resources.generated_binding(*c,2,53,VK_SHADER_STAGE_VERTEX_BIT,VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
            if(!pass || pass->size<4044 || !stable(pass->buffer,pass->allocation,o)) {
                ++gpu.missingPass;
                continue;
            }
            std::array<Slice,2> hosts{};
            if(cloth) {
                if(pass->size!=4096 || !same_camera(*pass,o)) { ++gpu.clothUnmatched;continue; }
                const auto main=resources.generated_binding(*c,0,52,VK_SHADER_STAGE_VERTEX_BIT,VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
                if(!main || main->size!=32*sizeof(Row)) { ++missing;continue; }
                hosts[0]=*main;
                if(auto indirect=std::get_if<Call::IndexedIndirectSource>(&*c->indexed)) hosts[1]=indirect->arguments;
            } else hosts=matrix->host_inputs;
            const auto& ix=c->geometry->index;
            const auto& index=ix.slice;
            const uint64_t element=ix.type==VK_INDEX_TYPE_UINT16 ? 2u : ix.type==VK_INDEX_TYPE_UINT32 ? 4u : 0u;
            if(!element || index.offset%element || resources.buffer_slice(index.buffer,index.offset,index.size)!=index ||
               !stable(index.buffer,index.allocation,o)) continue;
            const auto add=[&](Call::IndexedArguments a,uint32_t draw) {
                const uint64_t first=uint64_t(a.first_instance)+draw;
                if(!a.indices || a.indices%3 || uint64_t(a.first_index)+a.indices>index.size/element ||
                   !a.instances || first+a.instances>32 || hosts[0].size!=32*sizeof(Row)) return;
                for(uint32_t i=0;i<a.instances && gpu.draws+jobs.size()<max_draws;++i) {
                    if(a.indices/3>2000000-gpu.triangles-triangles) {
                        gpu.triangleLimit=true;
                        break;
                    }
                    auto row=resources.buffer_slice(hosts[0].buffer,
                        hosts[0].offset+(first+i)*sizeof(Row),sizeof(Row));
                    Row words{};
                    if(!row || !resources.read_generated_bytes(*row,std::as_writable_bytes(std::span(words)),read)) continue;
                    const auto lane=cloth ? UINT32_MAX : words[11];
                    if(!cloth && (!src.inputs.contains(lane) ||
                       std::ranges::find(matrix->lanes,lane)==matrix->lanes.end())) continue;
                    const auto& slots=positions->second;
                    const auto input=[&](uint32_t binding,uint32_t slot,uint32_t stride,uint32_t base)->VkDescriptorBufferInfo {
                        const auto p=std::find_if(slots.begin(),slots.end(),[&](const auto& entry){
                            return entry.set==1 && entry.binding==binding && entry.element==slot;
                        });
                        if(p==slots.end() || !stride || base>=p->range/stride || !valid(*p,o)) return {};
                        return {p->buffer,p->offset,p->range};
                    };
                    const auto stride=cloth ? cloth_stride(clothStream) : 12u;
                    Draw job{index,ix.type,a,input(39,words[5],stride,words[8]),lane,words[8],
                        0x9e3779b9u*((cloth ? words[0] : lane)+1u) ^ words[1]};
                    job.clothStride=cloth_stride(clothStream);
                    job.passData={pass->buffer,pass->offset,pass->size};
                    if(stock_depth_bias(reader)) {
                        job.material=input(34,words[1],32,0);
                        if(!job.material.buffer) { ++gpu.missingInput;continue; }
                        job.material.range=32;
                    }
                    if(stock_previous_position(reader) || cloth_previous(clothStream)) {
                        job.previousBase=words[9];
                        job.previous=input(39,words[6],stride,words[9]);
                        if(!job.previous.buffer) { ++missing;continue; }
                    }
                    if(c->tangent_table) {
                        job.normalStride=stock_normal_words(reader);
                        job.normalBase=words[10];
                        job.normals=input(40,words[7],4*job.normalStride,words[10]);
                        if(!job.normals.buffer) { ++gpu.missingInput;continue; }
                    }
                    if(!job.positions.buffer) { ++missing;continue; }
                    const auto current=resources.buffer_slice(job.positions.buffer,job.positions.offset,job.positions.range);
                    if(!current) { ++missing;continue; }
                    const MotionStream stream{index,*current,ix.type,a.first_index,a.indices,a.vertex_offset,
                        job.lane,job.vertexBase,stride};
                    if(job.previous.buffer) gpu.motionStreams.push_back(stream);
                    else if(std::ranges::find(gpu.motionStreams,stream)!=gpu.motionStreams.end()) {
                        ++gpu.matchedSurfaces;
                        if(shared) ++gpu.matchedShared;
                    }
                    if(shared) ++gpu.sharedStageDraws;
                    else if(local) {
                        ++gpu.extraReaders;
                        if(job.previous.buffer) ++gpu.extraMotion;
                    }
                    jobs.push_back(job);
                    triangles+=a.indices/3;
                }
            };
            if(auto direct=std::get_if<Call::IndexedArguments>(&*c->indexed)) add(*direct,0);
            else {
                const auto& a=std::get<Call::IndexedIndirectSource>(*c->indexed);
                std::array<std::byte,4096> args;
                if(!a.count || a.count>32 || a.arguments!=hosts[1] || a.arguments.size>args.size() ||
                    !resources.read_generated_bytes(a.arguments,std::span(args).first(size_t(a.arguments.size)),read)) continue;
                for(unsigned i=0;i<a.count;++i) {
                    const size_t at=size_t(i)*a.stride;
                    VkDrawIndexedIndirectCommand d{};
                    if(at+sizeof(d)>a.arguments.size) break;
                    std::memcpy(&d,args.data()+at,sizeof(d));
                    add({d.indexCount,d.instanceCount,d.firstIndex,d.vertexOffset,d.firstInstance},i);
                }
            }
            if(!cloth && jobs.size()!=before) ++gpu.usedReaders;
        }
        if(!writer && jobs.empty()) return original();
        command=writer ? 0u : 1u+gpu.batches;
        auto cmd=gpu.commands[command];
        gpu.begin(cmd);
        if(writer) gpu.dispatch(cmd);
        if(!jobs.empty()) {
            gpu.paint(cmd,jobs);
            gpu.triangles+=triangles;
            gpu.drawSequence=s.sequence;
        }
        gpu.finish(cmd);
        batch=*submits;
        list.assign(batch.pCommandBuffers,batch.pCommandBuffers+batch.commandBufferCount);
        list.push_back(cmd);
        batch.pCommandBuffers=list.data();batch.commandBufferCount=uint32_t(list.size());
    } catch(const std::exception& ex) {
        gpu.disable(ex.what());
        return original();
    } catch(...) {
        gpu.disable("recording");
        return original();
    }
    // Never retry the application submit or change its waits/signals/fence.
    const auto result=send(s.queue,1,&batch,fence);
    if(result==VK_SUCCESS) gpu.assembled=true;
    else gpu.disable("submission");
    return result;
#else
    return original();
#endif
}

} // namespace detroitvr
