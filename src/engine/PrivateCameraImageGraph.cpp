#include "PrivateCameraImageGraph.hpp"
#include "PrivatePackedWorldConsumption.hpp"
#include "PrivateDepthFootprint.hpp"
#include "common/QuanticSceneColorCoverage.hpp"

#include <algorithm>
#include <cstring>
#include <iterator>
#include <set>

namespace detroitvr {
namespace {
using G=PrivateCameraImageGraph;
using L=G::L;
using D=G::D;
using R=PrivateCameraResources;
constexpr size_t max_nodes=4096, max_input_depth=96, max_inputs=64;

uint64_t id(auto handle) {return reinterpret_cast<uintptr_t>(handle);}

L::Resource resource(const R::ImageSlice& i) {
    return {id(i.image),i.image_generation,id(i.allocation),i.allocation_generation,i.memory_offset,i.memory_size,
        L::Kind::Image,i.extent.width,i.extent.height,static_cast<uint32_t>(i.storage_format),id(i.swapchain),i.swapchain_generation,
        i.swapchain ? i.swapchain_index : 0};
}
bool full_mip(const R::ImageSlice& i) {
    const auto& s=i.subresource;
    const bool depth=i.storage_format==VK_FORMAT_D32_SFLOAT || i.storage_format==VK_FORMAT_D32_SFLOAT_S8_UINT;
    return i.image && i.image_generation && i.dimension==VK_IMAGE_TYPE_2D && i.extent.depth==1 && i.samples==VK_SAMPLE_COUNT_1_BIT &&
        s.aspectMask==(depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT) &&
        !s.baseMipLevel && s.levelCount==1 && !s.baseArrayLayer && s.layerCount==1;
}
bool full_fog(const R::ImageSlice& i) {
    const auto& s=i.subresource;
    return i.dimension==VK_IMAGE_TYPE_3D && i.extent.width==240 && i.extent.height==135 && i.extent.depth==64 &&
        i.format==VK_FORMAT_R16G16B16A16_SFLOAT && i.storage_format==i.format && i.image && i.image_generation &&
        i.allocation && i.allocation_generation && i.memory_size && !i.swapchain && i.samples==VK_SAMPLE_COUNT_1_BIT &&
        s.aspectMask==VK_IMAGE_ASPECT_COLOR_BIT && !s.baseMipLevel && s.levelCount==1 && !s.baseArrayLayer && s.layerCount==1;
}
bool same_write(const D::Write& a,const D::Write& b) {
    return a.version==b.version && a.operation==b.operation && resource(a.image)==resource(b.image) &&
        a.image.view==b.image.view && a.image.view_generation==b.image.view_generation &&
        a.image.format==b.image.format && a.encoding==b.encoding && a.layout==b.layout &&
        a.stages==b.stages && a.accesses==b.accesses && a.reset_binding==b.reset_binding &&
        a.reset_transaction==b.reset_transaction;
}
bool exact(const D::Write& a,const D::Write& b) {
    return same_write(a,b) && full_mip(a.image) && full_mip(b.image);
}
bool before(const L::Operation& a,const L::Operation& b) {
    return a.queue && a.queue==b.queue && a.submit && a.execution && b.execution &&
        (a.submit<b.submit || (a.submit==b.submit && a.execution<b.execution));
}
L::SampleBinding binding(const D::Read& r) {
    return {id(r.descriptor_set),r.binding_generation,r.descriptor_generation,id(r.accessed_image.view),
        r.accessed_image.view_generation,r.set,r.binding,r.element};
}
L::SampleBinding binding(const R::ShaderImageAccess& r) {
    return {id(r.descriptor_set),r.binding_generation,r.descriptor_generation,id(r.image.view),
        r.image.view_generation,r.set,r.binding,r.element};
}
bool same_read(const D::Read& a,const D::Read& b) {
    return exact(a.source,b.source) && a.operation==b.operation && a.dependency==b.dependency &&
        a.token==b.token && a.accesses==b.accesses && a.stages==b.stages && a.descriptor_read==b.descriptor_read &&
        binding(a)==binding(b) && resource(a.accessed_image)==resource(b.accessed_image) &&
        a.accessed_image.subresource.aspectMask==b.accessed_image.subresource.aspectMask &&
        a.accessed_image.format==b.accessed_image.format;
}
bool overlapping_storage(const R::ImageSlice& a,const R::ImageSlice& b) {
    if(a.image==b.image) return true;
    if(!a.allocation || a.allocation!=b.allocation || a.allocation_generation!=b.allocation_generation) return false;
    return a.memory_offset>=b.memory_offset ? a.memory_offset-b.memory_offset<b.memory_size
        : b.memory_offset-a.memory_offset<a.memory_size;
}
bool same_sample(const R::ShaderImageAccess& sample,const D::Read& r,const L::Operation& draw) {
    constexpr auto supported_stages=VK_SHADER_STAGE_VERTEX_BIT|VK_SHADER_STAGE_FRAGMENT_BIT;
    VkPipelineStageFlags stages{};
    if(sample.stages&VK_SHADER_STAGE_VERTEX_BIT) stages|=VK_PIPELINE_STAGE_VERTEX_SHADER_BIT;
    if(sample.stages&VK_SHADER_STAGE_FRAGMENT_BIT) stages|=VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    return sample.read_only && !sample.update_after_bind &&
        (sample.type==VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER || sample.type==VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE) &&
        stages && !(sample.stages&~supported_stages) && r.stages==stages &&
        r.descriptor_read && r.token && r.operation==draw && r.accesses==VK_ACCESS_SHADER_READ_BIT &&
        r.descriptor_set==sample.descriptor_set && r.descriptor_generation==sample.descriptor_generation &&
        r.binding_generation==sample.binding_generation && r.set==sample.set && r.binding==sample.binding &&
        r.element==sample.element && r.accessed_image.format==sample.image.format &&
        r.accessed_image.view==sample.image.view && r.accessed_image.view_generation==sample.image.view_generation &&
        full_mip(sample.image) && full_mip(r.accessed_image) &&
        resource(r.accessed_image)==resource(sample.image) && resource(r.source.image)==resource(sample.image);
}
const G::Submission::Execution* operation(const G::Submission& s,const L::Operation& op,G::Submission::Execution::Kind kind) {
    if(op.submit!=s.sequence || op.queue!=id(s.queue) || !op.execution || op.execution>s.execution_order.size()) return nullptr;
    const auto& event=s.execution_order[op.execution-1];
    return event.kind==kind && event.recording && event.recording->generation==op.recording &&
        id(event.command)==op.command && event.ordinal==op.execution && event.event==op.event ? &event : nullptr;
}
uint32_t reset_inputs(uint32_t output) {
    // Exact private CurrentOnlyReset program. In particular b17 writes
    // current depth from b3, not prior depth, color, or the motion vector.
    switch(output) {
    case 16: return (1u<<1)|(1u<<5);
    case 17: return 1u<<3;
    case 18: return (1u<<3)|(1u<<4);
    case 19: return 1u<<3;
    default: return 0;
    }
}

template<class Visit>
bool world_members(const G::Submission& s,const G::Submission::Execution& e,const R::RecordedCameraCommand& call,
    const L::Camera& camera,std::span<const L::Producer> submitted,Visit visit) {
    const L::Operation op{id(s.queue),s.sequence,id(e.command),e.recording->generation,e.event,e.ordinal};
    if(call.packed_world_transaction)
        return PrivatePackedWorldConsumption::accepted(s,e,call,camera,[&](const auto member) {
            const L::Producer producer{member,op};
            return std::binary_search(submitted.begin(),submitted.end(),producer) && visit(producer);
        });
    if(call.redirections.empty()) return false;
    for(const auto& redirect:call.redirections) {
        const L::Producer direct{{redirect.member,L::Route::Direct},op}, generated{{redirect.member,L::Route::Generated},op};
        const bool d=std::binary_search(submitted.begin(),submitted.end(),direct);
        const bool g=std::binary_search(submitted.begin(),submitted.end(),generated);
        if(redirect.transaction!=camera.transaction || d==g || !visit(d ? direct : generated)) return false;
    }
    return true;
}
}

void PrivateCameraImageGraph::reset() {
    m_transaction=m_last_submit=0;m_queue={};m_valid=false;m_nodes.clear();m_ao_output.reset();m_ssr_fog.clear();
    m_ao_evidence=0;
    m_sss_snapshots.clear();m_packed_expected=false;m_reflections.clear();
}

const PrivateCameraImageGraph::Reflection* PrivateCameraImageGraph::reflection_for(
    const D::Write& store,const L::Camera& camera) const {
    const auto found=m_reflections.find(store.version);
    if(found==m_reflections.end() || found->second.camera!=camera ||
        store.encoding!=D::Encoding::PackedRgb9e5 || !exact(found->second.color,store)) return nullptr;
    return &found->second;
}

std::vector<PrivateCameraImageGraph::WorldStore> PrivateCameraImageGraph::original_depth_worlds(const L::Camera& camera,
    const Submission& s,const D::Report& report,std::span<const L::Producer> submitted,const VerifyWorldDraw& verify) try {
    std::vector<WorldStore> stores;
    if(!camera.transaction || !camera.eye_state.valid() || !s.recordings_current || s.result!=VK_SUCCESS ||
        !report.valid || report.submission!=s.sequence || !verify || submitted.empty() || submitted.size()>L::max_producers ||
        !std::is_sorted(submitted.begin(),submitted.end())) return stores;
    for(const auto& depth:report.scene_depth_stores) {
        if(stores.size()>=64) break;
        if(depth.draws.empty() || depth.draws.size()>512 || depth.full_clear==depth.load.has_value()) continue;
        WorldStore store{camera,depth.store};
        std::set<L::Operation> seen;
        bool complete=true;
        for(const auto& draw:depth.draws) {
            const auto* e=operation(s,draw,Submission::Execution::Kind::Shader);
            if(!e || e->index>=e->recording->calls.size() || !seen.insert(draw).second) {complete=false;break;}
            const auto& call=e->recording->calls[e->index];
            if((call.kind!=R::ShaderCommand::DrawIndexed && call.kind!=R::ShaderCommand::DrawIndexedIndirect) ||
                !call.potential_work || !call.access_reflected || !call.buffer_bindings_complete || !call.image_bindings_complete ||
                !call.images || !call.images->empty()) {complete=false;break;}
            std::optional<WorldStore::GeometryInput> geometry;
            if(!verify(draw,call,geometry)) {complete=false;break;}
            if(geometry) {
                if(geometry->reader!=draw || geometry->buffer.kind!=L::Kind::Buffer || !geometry->visibility ||
                    !std::binary_search(submitted.begin(),submitted.end(),geometry->producer)) {complete=false;break;}
                // Every draw is checked above. This storage edge only needs
                // one representative reader for each immutable publication.
                const auto exists=std::any_of(store.geometry.begin(),store.geometry.end(),[&](const auto& old) {
                    return old.producer==geometry->producer && old.buffer==geometry->buffer &&
                        old.dependency==geometry->dependency && old.visibility==geometry->visibility;
                });
                if(!exists) store.geometry.push_back(*geometry);
            }
            complete=world_members(s,*e,call,camera,submitted,[&](const auto& p) {store.contributors.push_back(p);return true;});
            if(!complete || store.contributors.size()>L::max_producers || store.geometry.size()>max_inputs) {
                complete=false;break;
            }
        }
        if(complete) stores.push_back(std::move(store));
    }
    return stores;
} catch (...) {return {};}

std::vector<PrivateCameraImageGraph::WorldStore> PrivateCameraImageGraph::original_color_worlds(const L::Camera& camera,
    const Submission& s,const D::Report& report,std::span<const L::Producer> submitted,const VerifyWorldDraw& verify) try {
    using E=Submission::Execution;
    std::vector<WorldStore> result;
    if(!camera.transaction || !camera.eye_state.valid() || !s.queue || !s.recordings_current || s.result!=VK_SUCCESS ||
        !report.valid || report.submission!=s.sequence || !verify || submitted.empty() || submitted.size()>L::max_producers ||
        !std::is_sorted(submitted.begin(),submitted.end()) || std::adjacent_find(submitted.begin(),submitted.end())!=submitted.end())
        return result;

    // Multiple MRT slots share one draw inventory. Collect candidate stores
    // per scope so geometry and descriptor admissions are checked only once.
    std::map<uint64_t,std::vector<const D::Write*>> ends;
    for(const auto& w:report.writes) {
        if(w.image.swapchain || !full_mip(w.image) || !w.version ||
            w.stages!=VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT || w.accesses!=VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT ||
            !operation(s,w.operation,E::Kind::RenderPass)) continue;
        ends[w.operation.execution].push_back(&w);
    }
    for(const auto& [end,outputs]:ends) {
        const auto& closing=s.execution_order[end-1];
        if(closing.index>=closing.recording->render_passes.size()) continue;
        const auto& close=closing.recording->render_passes[closing.index];
        const auto& scope=close.before;
        if(close.kind!=R::RenderPassBoundary::Kind::End || !scope || !scope->single_subpass || scope->subpass ||
            scope->area.offset.x || scope->area.offset.y || outputs.size()>scope->attachments.size()) continue;

        uint64_t first=end-1;
        for(;first;--first) {
            const auto& event=s.execution_order[first-1];
            if(event.kind!=E::Kind::Shader) break;
        }
        if(!first) continue;
        const auto& opening=s.execution_order[first-1];
        if(opening.kind!=E::Kind::RenderPass || opening.command!=closing.command || opening.recording!=closing.recording ||
            opening.ordinal!=first || opening.index>=opening.recording->render_passes.size()) continue;
        const auto& open=opening.recording->render_passes[opening.index];
        if(open.kind!=R::RenderPassBoundary::Kind::Begin || open.after!=scope) continue;
        const L::Operation begin_op{id(s.queue),s.sequence,id(opening.command),opening.recording->generation,opening.event,first};
        const auto end_op=outputs.front()->operation;
        const auto mrt=[&](const auto& w) {return w.begin==begin_op && w.end==end_op;};
        const auto loads=std::find_if(report.world_loads.begin(),report.world_loads.end(),mrt);
        if(scope->attachments.size()>1 && (loads==report.world_loads.end() || scope->attachments.size()!=loads->attachments.size() ||
            std::find_if(std::next(loads),report.world_loads.end(),mrt)!=report.world_loads.end())) continue;
        if(scope->attachments.size()>1) {
            uint32_t seen{};
            for(const auto& a:scope->attachments) {
                if(a.index>=loads->attachments.size() || (seen&(1u<<a.index))) break;
                const auto& slot=loads->attachments[a.index];
                if(slot.index!=a.index || resource(slot.image)!=resource(a.image) ||
                    !slot.required || slot.required!=a.image.subresource.aspectMask || slot.visible!=slot.required ||
                    !slot.load || slot.load->descriptor_read || slot.load->operation!=begin_op || !slot.load->token ||
                    !slot.store || slot.store->operation!=end_op || resource(slot.store->image)!=resource(a.image) ||
                    resource(slot.load->source.image)!=resource(a.image)) break;
                seen|=1u<<a.index;
            }
            if(seen!=((1u<<loads->attachments.size())-1)) continue;
        }

        WorldStore coverage{camera};
        std::vector<L::Operation> draws;
        bool complete=true;
        for(size_t pos=first;pos<end-1;++pos) {
            const auto& e=s.execution_order[pos];
            if(!e.recording || !e.command || !e.event || e.ordinal!=pos+1 || e.index>=e.recording->calls.size()) {
                complete=false;break;
            }
            const auto& call=e.recording->calls[e.index];
            if(!call.potential_work) continue;
            if((call.render_scope ? call.render_scope : e.inherited_scope)!=scope ||
                call.kind==R::ShaderCommand::Dispatch || call.kind==R::ShaderCommand::DispatchIndirect ||
                !call.access_reflected || !call.buffer_bindings_complete || !call.image_bindings_complete || !call.images)
                {complete=false;break;}
            const L::Operation op{id(s.queue),s.sequence,id(e.command),e.recording->generation,e.event,e.ordinal};
            std::optional<WorldStore::GeometryInput> geometry;
            const bool motion=call.motion_program==QuanticMotionShader::VelocityReprojection;
            // The graph independently joins the captured motion operands. A
            // fullscreen motion draw is not evidence for any color store.
            if(!motion && !verify(op,call,geometry)) {complete=false;break;}
            const auto check_geometry=[&] {
                return geometry->reader==op && geometry->buffer.kind==L::Kind::Buffer && geometry->visibility &&
                    std::binary_search(submitted.begin(),submitted.end(),geometry->producer) &&
                    before(geometry->producer.operation,geometry->dependency) && before(geometry->dependency,op);
            };
            if(geometry && !check_geometry()) {complete=false;break;}
            if(geometry && std::none_of(coverage.geometry.begin(),coverage.geometry.end(),[&](const auto& old) {
                return old.producer==geometry->producer && old.buffer==geometry->buffer &&
                    old.dependency==geometry->dependency && old.visibility==geometry->visibility;
            })) coverage.geometry.push_back(*geometry);
            complete=world_members(s,e,call,camera,submitted,[&](const auto& p) {
                if(motion && p.member.route!=L::Route::Direct) return false;
                coverage.contributors.push_back(p);
                return true;
            });
            if(!complete || coverage.contributors.size()>L::max_producers || coverage.geometry.size()>max_inputs) {
                complete=false;break;
            }
            draws.push_back(op);
        }
        if(!complete || draws.empty()) continue;
        std::sort(coverage.contributors.begin(),coverage.contributors.end());
        if(std::adjacent_find(coverage.contributors.begin(),coverage.contributors.end())!=coverage.contributors.end()) continue;
        const auto motion=std::any_of(draws.begin(),draws.end(),[&](const auto& op) {
            const auto& e=s.execution_order[op.execution-1];
            return e.recording->calls[e.index].motion_program==QuanticMotionShader::VelocityReprojection;
        });
        for(const auto* out:outputs) {
            if(out->operation!=end_op || scope->area.extent.width!=out->image.extent.width ||
                scope->area.extent.height!=out->image.extent.height) continue;
            const auto match=[&](const auto& a) {
                return a.roles==R::Color && resource(a.image)==resource(out->image) &&
                    a.image.view==out->image.view && a.image.view_generation==out->image.view_generation;
            };
            const auto color=std::find_if(scope->attachments.begin(),scope->attachments.end(),match);
            if(color==scope->attachments.end() || color->description.flags || color->description.storeOp!=VK_ATTACHMENT_STORE_OP_STORE ||
                std::find_if(std::next(color),scope->attachments.end(),match)!=scope->attachments.end()) continue;
            if(out->image.storage_format==VK_FORMAT_R16G16_SFLOAT) {
                const auto retained=[&](const auto& v) {
                    return exact(v.store,*out) && v.begin==begin_op && v.load && !v.full_neutral &&
                        v.draws==draws && v.attachment==color->index && v.color_slot==color->color_slot;
                };
                if(std::count_if(report.velocity_stores.begin(),report.velocity_stores.end(),retained)!=1) continue;
            } else {
                if(motion) continue;
                if(scope->attachments.size()>1) {
                    if(!exact(*loads->attachments[color->index].store,*out)) continue;
                } else if(color->description.loadOp==VK_ATTACHMENT_LOAD_OP_CLEAR) {
                    if(color->index>=open.clear_values.size()) continue;
                } else if(color->description.loadOp!=VK_ATTACHMENT_LOAD_OP_LOAD) continue;
            }
            if(result.size()>=64) return {};
            auto& store=result.emplace_back(coverage);
            store.output=*out;
        }
    }
    return result;
} catch(...) {return {};}

bool PrivateCameraImageGraph::observe(uint64_t transaction,const Submission& s,const D::Report& report,
    std::span<const WorldStore> certified_world) try {
    if(transaction!=m_transaction) {
        reset();m_transaction=transaction;m_queue=s.queue;m_valid=transaction && m_queue;
    }
    const auto fail=[&]{m_valid=false;m_nodes.clear();m_ssr_fog.clear();m_sss_snapshots.clear();
        m_reflections.clear();m_ao_evidence=0;return false;};
    if(!m_valid || !report.valid || s.result!=VK_SUCCESS || !s.recordings_current || s.queue!=m_queue ||
        !s.sequence || s.sequence<=m_last_submit || s.sequence!=report.submission || certified_world.size()>max_nodes) return fail();
    if(m_ao_output && s.sequence<=m_ao_output->chain->filter.submit) return fail();
    m_last_submit=s.sequence;
    if(const auto& packed=s.replacement) {
        if(!packed->lifetime_tracked || packed->camera.transaction!=transaction || !packed->camera.eye_state.valid() ||
            !packed->actual || packed->actual==packed->original) return fail();
        m_packed_expected=true;
        bool seen_reflection{};
        // Observe the real reflection STORE. This identifies a candidate
        // version; only a separately certified world node can own its pixels.
        for(const auto& e:s.execution_order) {
            if(e.command!=packed->actual || e.primary!=packed->actual || e.batch!=packed->batch ||
                e.primary_index!=packed->slot || e.kind!=Submission::Execution::Kind::Shader ||
                !e.recording || e.index>=e.recording->calls.size()) continue;
            const auto& draw=e.recording->calls[e.index];
            if(!draw.scene_zone_reflection) continue;
            if(seen_reflection || !draw.packed_replay || !draw.render_scope || !draw.images ||
                draw.kind!=R::ShaderCommand::Draw || !draw.draw || draw.draw->vertices!=4 ||
                draw.draw->instances!=1 || draw.draw->first_instance || draw.draw->first_vertex) return fail();
            seen_reflection=true;
            const auto& scope=draw.render_scope;
            const L::Operation reader{id(s.queue),s.sequence,id(e.command),e.recording->generation,e.event,e.ordinal};
            const auto mask=[](const auto& i) {
                return !i.set && i.binding==9 && !i.element && i.image.format==VK_FORMAT_R8G8_UNORM &&
                    i.image.storage_format==i.image.format && i.image.usage==PrivateCameraGpuBatch::scene_zone_mask_usage &&
                    i.layout==VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL && full_mip(i.image);
            };
            const auto zone=std::find_if(draw.images->begin(),draw.images->end(),mask);
            if(zone==draw.images->end() || std::find_if(std::next(zone),draw.images->end(),mask)!=draw.images->end() ||
                std::count_if(report.reads.begin(),report.reads.end(),[&](const auto& read) {
                    return same_sample(*zone,read,reader);
                })!=1) continue;
            const auto is_store=[&](const D::Write& w) {
                const auto* end=operation(s,w.operation,Submission::Execution::Kind::RenderPass);
                return end && end->recording==e.recording && end->command==e.command && before(reader,w.operation) &&
                    end->index<end->recording->render_passes.size() &&
                    end->recording->render_passes[end->index].kind==R::RenderPassBoundary::Kind::End &&
                    end->recording->render_passes[end->index].before==scope &&
                    w.image.storage_format==VK_FORMAT_R32_UINT && w.image.format==VK_FORMAT_R32_UINT && full_mip(w.image) &&
                    w.stages==VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT && w.accesses==VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT &&
                    std::any_of(scope->attachments.begin(),scope->attachments.end(),[&](const auto& a) {
                        return a.roles==R::Color && !a.color_slot && resource(a.image)==resource(w.image) &&
                            a.image.view==w.image.view && a.image.view_generation==w.image.view_generation;
                    });
            };
            const auto store=std::find_if(report.writes.begin(),report.writes.end(),is_store);
            if(store==report.writes.end() || std::find_if(std::next(store),report.writes.end(),is_store)!=report.writes.end() ||
                !e.draw_bindings_current || e.ordinal<2 || store->operation.execution!=e.ordinal+1)
                continue;
            if(!store->version || m_reflections.size()>=32) return fail();
            const auto [it,fresh]=m_reflections.try_emplace(store->version,Reflection{packed->camera,*store});
            if(!fresh) return fail();
            auto& observed=it->second;
            observed.lens=draw.reflection_lens;
            observed.coverage=draw.reflection_coverage;
            const auto matches_cluster=[&](const auto& clusters) {
                return clusters.draw==reader && clusters.parents && clusters.probe_eye==packed->camera;
            };
            const auto clusters=std::find_if(report.reflection_clusters.begin(),report.reflection_clusters.end(),matches_cluster);
            if(clusters!=report.reflection_clusters.end() &&
                std::find_if(std::next(clusters),report.reflection_clusters.end(),matches_cluster)==report.reflection_clusters.end())
                observed.clusters=*clusters;
            const auto& opening=s.execution_order[e.ordinal-2];
            if(opening.kind!=Submission::Execution::Kind::RenderPass || opening.command!=e.command ||
                opening.recording!=e.recording || opening.index>=opening.recording->render_passes.size()) continue;
            const auto& begin=opening.recording->render_passes[opening.index];
            if(begin.kind!=R::RenderPassBoundary::Kind::Begin || begin.after!=scope || scope->attachments.size()!=2) continue;
            const L::Operation load{id(s.queue),s.sequence,id(e.command),e.recording->generation,opening.event,opening.ordinal};
            const auto unique_read=[&](const auto& pred)->std::optional<D::Read> {
                const auto at=std::find_if(report.reads.begin(),report.reads.end(),pred);
                return at!=report.reads.end() && std::find_if(std::next(at),report.reads.end(),pred)==report.reads.end()
                    ? std::optional{*at} : std::nullopt;
            };
            observed.retained=unique_read([&](const auto& r) {
                return r.operation==load && !r.descriptor_read && r.token && resource(r.source.image)==resource(store->image) &&
                    resource(r.accessed_image)==resource(store->image) && r.stages==VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT &&
                    r.accesses==VK_ACCESS_COLOR_ATTACHMENT_READ_BIT;
            });
            const auto& stencil=scope->attachments[1];
            observed.stencil=unique_read([&](const auto& r) {
                return stencil.roles==R::DepthStencil && r.operation==load && !r.descriptor_read && r.token &&
                    r.source.paired_stencil_store && resource(r.source.image)==resource(stencil.image) &&
                    resource(r.accessed_image)==resource(stencil.image) &&
                    r.stages==VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT && r.accesses==VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT;
            });
            for(size_t i{};i<observed.screen.size();++i) {
                const auto at_slot=[&](const auto& sample){return !sample.set && sample.binding==5+i && !sample.element;};
                const auto access=std::find_if(draw.images->begin(),draw.images->end(),at_slot);
                if(access==draw.images->end() || std::find_if(std::next(access),draw.images->end(),at_slot)!=draw.images->end()) continue;
                observed.screen[i]=unique_read([&](const auto& r){return same_sample(*access,r,reader);});
            }
        }
    }
    const auto add=[&](Node node) {
        const auto& w=node.output;
        const auto ao_count=node.occlusion.size();
        // The walking MRT has 356 ordered AO readers feeding each of two
        // color slots, not 356 independent material/depth inputs.
        constexpr auto max_ao_evidence=2*L::max_samples;
        if(!w.version || !full_mip(w.image) || w.image.swapchain || w.operation.submit!=s.sequence ||
            w.operation.queue!=id(s.queue) || !w.operation.execution || node.inputs.size()>max_inputs ||
            ao_count>max_ao_evidence-m_ao_evidence || m_nodes.size()>=max_nodes) return false;
        if(!m_nodes.try_emplace(w.version,std::move(node)).second) return false;
        m_ao_evidence+=ao_count;
        return true;
    };
    const auto tracked_read=[&](const D::Read& r) {
        return std::count_if(report.reads.begin(),report.reads.end(),[&](const auto& item){return same_read(item,r);})==1;
    };
    using Exec=Submission::Execution::Kind;
    for(const auto& receipt:report.sss_snapshots) {
        const auto& w=receipt.output;
        const auto* draw=operation(s,receipt.snapshot.operation,Exec::Shader);
        const auto& packed=s.replacement;
        if(!packed || packed->camera!=receipt.eye || !draw || !draw->draw_bindings_current ||
            draw->command!=packed->actual || draw->primary!=packed->actual || draw->batch!=packed->batch ||
            draw->primary_index!=packed->slot || draw->index>=draw->recording->calls.size() ||
            !operation(s,w.operation,Exec::RenderPass) || !tracked_read(receipt.retained) || !tracked_read(receipt.snapshot) ||
            std::count_if(report.writes.begin(),report.writes.end(),[&](const auto& actual){return exact(w,actual);})!=1)
            return fail();
        const auto& call=draw->recording->calls[draw->index];
        if(!call.packed_replay || call.reflection_auxiliary!=R::ReflectionAuxiliary::SubsurfaceComposite ||
            call.sss_camera!=receipt.camera ||
            m_sss_snapshots.size()>=16 || !m_sss_snapshots.try_emplace(w.version,receipt).second) return fail();
        if(receipt.horizontal) {
            const auto* filter=operation(s,receipt.horizontal_draw,Exec::Shader);
            if(!filter || filter->command!=packed->actual || filter->recording!=draw->recording ||
                filter->primary!=packed->actual || filter->batch!=packed->batch || filter->primary_index!=packed->slot ||
                !filter->draw_bindings_current || filter->index>=filter->recording->calls.size() ||
                !tracked_read(*receipt.horizontal)) return fail();
            const auto& horizontal=filter->recording->calls[filter->index];
            if(!horizontal.packed_replay || horizontal.reflection_auxiliary!=R::ReflectionAuxiliary::SubsurfaceHorizontal ||
                !receipt.camera || horizontal.sss_camera!=receipt.camera) return fail();
        }
    }
    for(const auto& fog:report.ssr_fog) {
        const auto& w=fog.output;
        const auto* e=operation(s,w.operation,Exec::Shader);
        const auto& packed=s.replacement;
        if(!packed || !packed->lifetime_tracked || packed->camera!=fog.eye || fog.eye.transaction!=transaction ||
            !e || e->command!=packed->actual || e->primary!=packed->actual || e->batch!=packed->batch ||
            e->primary_index!=packed->slot || !e->draw_bindings_current || e->index>=e->recording->calls.size() || !w.version ||
            !full_fog(w.image) ||
            w.stages!=VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT || w.accesses!=VK_ACCESS_SHADER_WRITE_BIT ||
            w.layout!=VK_IMAGE_LAYOUT_GENERAL ||
            std::count_if(report.writes.begin(),report.writes.end(),[&](const auto& actual){
                return full_fog(actual.image) && same_write(w,actual);
            })!=1 ||
            m_ssr_fog.size()>=32 || !m_ssr_fog.try_emplace(w.version,fog).second) return fail();
        const auto& call=e->recording->calls[e->index];
        if(!call.packed_replay || !call.ssr_fog || call.reflection_auxiliary!=R::ReflectionAuxiliary::Volumetric ||
            call.kind!=R::ShaderCommand::Dispatch || call.dispatch!=std::array{30u,17u,64u} ||
            call.ssr_fog->inverse_projection!=fog.uploaded.inverse_projection ||
            call.ssr_fog->inverse_view!=fog.uploaded.inverse_view || call.ssr_fog->position!=fog.uploaded.position)
            return fail();
    }
    for(const auto& w:report.neutral_clears) if(!add({w,Kind::Clear})) return fail();
    for(const auto& copy:report.copies) {
        if(copy.output.image.swapchain) continue; // Only the verified display can write the acquired endpoint.
        if(!add({copy.output,Kind::Copy,{{copy.input,false}}})) return fail();
    }
    for(const auto& copy:report.raw_depth_copies) {
        if(!copy.full_footprint) continue;
        const auto& w=copy.store;
        const auto& r=copy.sample;
        const auto* draw=operation(s,r.operation,Exec::Shader);
        const auto* store=operation(s,w.operation,Exec::RenderPass);
        if(!draw || draw->index>=draw->recording->calls.size() || !store || store->index>=store->recording->render_passes.size() ||
            !before(r.operation,w.operation) || !tracked_read(r) ||
            r.source.image.format!=VK_FORMAT_D32_SFLOAT_S8_UINT || w.image.format!=VK_FORMAT_D32_SFLOAT ||
            w.encoding!=D::Encoding::RawDepthCopy || w.stages!=VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT ||
            w.accesses!=VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT || r.set || r.binding || r.element ||
            w.image.extent.width!=r.accessed_image.extent.width || w.image.extent.height!=r.accessed_image.extent.height ||
            overlapping_storage(w.image,r.source.image) ||
            std::count_if(report.writes.begin(),report.writes.end(),[&](const auto& actual){return exact(w,actual);})!=1) return fail();
        const auto& call=draw->recording->calls[draw->index];
        const auto& end=store->recording->render_passes[store->index];
        if(end.kind!=R::RenderPassBoundary::Kind::End || !end.before || end.before!=call.render_scope ||
            end.before->attachments.size()!=1 || end.before->attachments.front().roles!=R::DepthStencil ||
            resource(end.before->attachments.front().image)!=resource(w.image) ||
            call.motion_program!=QuanticMotionShader::RawDepthCopy || !call.raw_depth_uv || !call.display_vertices ||
            call.display_vertices->slice.size!=PrivateDepthFootprint::buffer_bytes ||
            !PrivateDepthFootprint::triangle(call.display_vertices->bytes) ||
            !call.images || call.images->size()!=1 || !same_sample(call.images->front(),r,r.operation) ||
            !add({w,Kind::DepthCopy,{{r,true}}})) return fail();
    }
    for(const auto& ray:report.ssr_rays) if(ray.depth_read && ray.raw_depth) {
        const auto& reduced=ray.depth_read->source;
        const auto& raw=*ray.raw_depth;
        if(ray.transaction!=transaction || !tracked_read(*ray.depth_read) || !tracked_read(raw) ||
            ray.depth_read->operation!=ray.dispatch || !before(raw.operation,reduced.operation) ||
            !operation(s,raw.operation,Exec::Shader) || !operation(s,reduced.operation,Exec::RenderPass) ||
            raw.source.image.storage_format!=VK_FORMAT_D32_SFLOAT_S8_UINT || reduced.image.format!=VK_FORMAT_R16_SFLOAT ||
            overlapping_storage(raw.source.image,reduced.image) ||
            !add({reduced,Kind::DepthCopy,{{raw,true}}})) return fail();
    }
    for(const auto& edge:report.scene_color) {
        const auto primary=quantic_scene_color_binding(edge.program);
        if(primary>=32 || edge.unresolved_auxiliary_mask) continue;
        const auto expected=quantic_scene_color_image_mask(edge.program)&~(1u<<primary);
        uint32_t seen{};
        Node node{edge.output,Kind::Composite,{{edge.input,true}}};
        node.color_program=edge.program;
        const bool reset=edge.program==QuanticSceneColorShader::SsrResetColor ||
            edge.program==QuanticSceneColorShader::SsrResetTiles;
        if(edge.transaction!=(reset ? transaction : 0)) return fail();
        node.ssr_transaction=edge.transaction;
        for(const auto& aux:edge.auxiliary) {
            if(aux.binding>=32 || !(expected&(1u<<aux.binding)) || (seen&(1u<<aux.binding))) return fail();
            seen|=1u<<aux.binding;
            using Q=QuanticSceneColorShader;
            const bool shared=edge.program==Q::ViewportGrade ||
                ((edge.program==Q::DepthOfFieldFinish || edge.program==Q::BloomComposite) && aux.binding==1) ||
                (edge.program==Q::MotionBlurFinish && aux.binding==4);
            node.inputs.push_back({aux,!shared});
        }
        if(expected!=edge.required_auxiliary_mask || seen!=expected || !add(std::move(node))) return fail();
    }
    for(const auto& w:report.writes) if(w.reset_transaction==transaction) {
        const auto mask=reset_inputs(w.reset_binding);
        if(!mask) return fail();
        Node node{w,Kind::Reset};
        uint32_t seen{};
        for(const auto& r:report.reads) {
            if(r.operation!=w.operation || !r.descriptor_read || r.set || r.element || r.binding>=32 ||
                !(mask&(1u<<r.binding))) continue;
            const auto bit=1u<<r.binding;
            if(seen&bit) return fail();
            seen|=bit;node.inputs.push_back({r,r.binding!=5});
        }
        if(seen==mask && !add(std::move(node))) return fail();
    }
    for(const auto& world:certified_world) {
        const auto& w=world.output;
        if(!world.camera.eye_state.valid() || world.camera.transaction!=transaction || world.contributors.empty() ||
            world.contributors.size()>L::max_producers || world.inputs.size()>max_inputs ||
            world.geometry.size()>max_inputs ||
            !w.operation.execution || w.operation.execution>s.execution_order.size() ||
            std::none_of(report.writes.begin(),report.writes.end(),[&](const auto& actual){return exact(actual,w);})) return fail();
        const auto& store=s.execution_order[w.operation.execution-1];
        if(store.kind!=Submission::Execution::Kind::RenderPass || !store.recording ||
            store.index>=store.recording->render_passes.size() || store.ordinal!=w.operation.execution ||
            store.event!=w.operation.event || id(store.command)!=w.operation.command ||
            store.recording->generation!=w.operation.recording ||
            store.recording->render_passes[store.index].kind!=R::RenderPassBoundary::Kind::End) return fail();
        const auto& scope=store.recording->render_passes[store.index].before;
        const bool scene_depth=w.image.storage_format==VK_FORMAT_D32_SFLOAT_S8_UINT;
        if(!scope || scope->subpass || std::none_of(scope->attachments.begin(),scope->attachments.end(),[&](const auto& a) {
            return a.roles==(scene_depth ? R::DepthStencil : R::Color) && a.description.storeOp==VK_ATTACHMENT_STORE_OP_STORE &&
                resource(a.image)==resource(w.image);
        })) return fail();
        std::map<L::Operation,std::set<uint32_t>> draw_members;
        for(const auto& p:world.contributors) {
            const auto& op=p.operation;
            if(op.submit!=s.sequence || !before(op,w.operation) || op.execution>s.execution_order.size()) return fail();
            const auto& draw=s.execution_order[op.execution-1];
            if(!draw.recording || draw.kind!=Submission::Execution::Kind::Shader || draw.index>=draw.recording->calls.size() ||
                draw.ordinal!=op.execution || draw.event!=op.event || id(draw.command)!=op.command ||
                draw.recording->generation!=op.recording) return fail();
            const auto& call=draw.recording->calls[draw.index];
            if(!call.potential_work || (call.render_scope ? call.render_scope : draw.inherited_scope)!=scope ||
                !draw_members[op].insert(p.member.id).second) return fail();
        }
        for(const auto& [op,members]:draw_members) {
            const auto& draw=s.execution_order[op.execution-1];
            const auto& call=draw.recording->calls[draw.index];
            // One draw can consume both a private generated buffer and a
            // separate S_PASS block. Count executions, not descriptor sets.
            if(call.packed_world_transaction) {
                size_t seen{};
                if(!PrivatePackedWorldConsumption::accepted(s,draw,call,world.camera,[&](const auto member) {
                    ++seen;
                    return members.contains(member.id) && std::any_of(world.contributors.begin(),world.contributors.end(),
                        [&](const auto& p){return p.member==member && p.operation==op;});
                }) || seen!=members.size()) return fail();
            } else if(call.redirections.size()!=members.size() || std::any_of(call.redirections.begin(),call.redirections.end(),
                [&](const auto& redirect) {return redirect.transaction!=transaction || !members.contains(redirect.member);})) return fail();
        }
        Node node{w,Kind::World,{},world.contributors,world.camera,world.geometry};
        const auto color=std::find_if(scope->attachments.begin(),scope->attachments.end(),[&](const auto& a) {
            return a.roles==R::Color && resource(a.image)==resource(w.image);
        });
        if(m_ao_output && color!=scope->attachments.end() && color->color_slot<32) for(const auto& ao:report.occlusion) {
            if(std::none_of(world.contributors.begin(),world.contributors.end(),[&](const auto& p) {
                return p.operation==ao.draw;
            })) continue;
            const auto matches=[&](const D::Report::OcclusionRead& actual) {
                return actual.chain==ao.chain && actual.dispatch==ao.dispatch && actual.draw==ao.draw &&
                    actual.handoff.semaphore==ao.handoff.semaphore && actual.handoff.generation==ao.handoff.generation &&
                    actual.handoff.wait==ao.handoff.wait && actual.handoff.signal==ao.handoff.signal &&
                    binding(actual.sample)==binding(ao.sample) && binding(actual.storage)==binding(ao.storage) &&
                    resource(actual.sample.image)==resource(ao.sample.image) &&
                    resource(actual.storage.image)==resource(ao.storage.image);
            };
            const auto* execution=operation(s,ao.draw,Exec::Shader);
            if(!execution || execution->index>=execution->recording->calls.size()) return fail();
            const auto& call=execution->recording->calls[execution->index];
            if(!(call.occlusion_color_outputs&(1u<<color->color_slot))) continue;
            if(!m_ao_output || m_ao_output->camera!=world.camera || ao.chain!=m_ao_output->chain ||
                !ao.chain || ao.dispatch!=ao.chain->filter || ao.draw.submit!=s.sequence ||
                !before(ao.draw,w.operation) || ao.handoff.signal.submit!=ao.dispatch.submit || !ao.handoff.semaphore ||
                id(ao.handoff.signal.queue)!=ao.dispatch.queue || ao.handoff.signal.family!=m_ao_output->family ||
                ao.handoff.signal.batch<m_ao_output->minimum_batch || ao.handoff.signal.batch>=m_ao_output->signals.size() ||
                std::find(m_ao_output->signals[ao.handoff.signal.batch].begin(),
                    m_ao_output->signals[ao.handoff.signal.batch].end(),ao.handoff.semaphore)==
                    m_ao_output->signals[ao.handoff.signal.batch].end() ||
                !ao.handoff.generation || ao.handoff.wait.queue!=s.queue || ao.handoff.wait.family!=s.family ||
                ao.handoff.wait.submit<=ao.dispatch.submit || ao.handoff.wait.submit>s.sequence ||
                !binding(ao.sample).valid() || resource(ao.sample.image)!=resource(ao.chain->output.image) ||
                resource(ao.storage.image)!=resource(ao.chain->output.image) ||
                std::count_if(report.occlusion.begin(),report.occlusion.end(),matches)!=1) return fail();
            if(!call.images || ao.sample.set!=1 || ao.sample.binding!=17 || ao.sample.element!=11 ||
                !ao.sample.read_only || ao.sample.stages!=VK_SHADER_STAGE_FRAGMENT_BIT ||
                ao.sample.layout!=VK_IMAGE_LAYOUT_GENERAL || !full_mip(ao.sample.image) ||
                std::any_of(scope->attachments.begin(),scope->attachments.end(),[&](const auto& a) {
                    return overlapping_storage(a.image,ao.sample.image);
                }) ||
                std::count_if(call.images->begin(),call.images->end(),[&](const auto& original) {
                    return original.descriptor_set==ao.sample.descriptor_set &&
                        original.binding_generation==ao.sample.binding_generation && original.set==ao.sample.set &&
                        original.binding==ao.sample.binding && original.element==ao.sample.element &&
                        original.update_after_bind && original.read_only && original.stages==ao.sample.stages;
                })!=1) return fail();
            const L::OcclusionUse evidence{ao.chain->full.dispatch,ao.dispatch,ao.draw,id(ao.sample.image.image),
                ao.sample.image.image_generation,id(ao.handoff.semaphore),ao.handoff.generation,binding(ao.sample)};
            if(node.occlusion.size()>=L::max_samples ||
                std::find(node.occlusion.begin(),node.occlusion.end(),evidence)!=node.occlusion.end()) return fail();
            node.occlusion.push_back(evidence);
        }
        for(const auto& r:world.inputs) {
            if(std::none_of(report.reads.begin(),report.reads.end(),[&](const auto& actual){return same_read(actual,r);})) return fail();
            node.inputs.push_back({r,false});
        }
        if(!scene_depth && w.image.storage_format!=VK_FORMAT_R16G16_SFLOAT) {
            // STORE by itself describes neither the authorship of preserved
            // pixels nor which executed draws wrote the attachment.
            if(!scope->single_subpass || color==scope->attachments.end() ||
                (scope->attachments.size()!=1 && node.occlusion.empty()) ||
                w.stages!=VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT ||
                w.accesses!=VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT ||
                scope->area.offset.x || scope->area.offset.y ||
                scope->area.extent.width!=w.image.extent.width || scope->area.extent.height!=w.image.extent.height)
                return fail();
            const auto& a=*color;
            if(std::any_of(scope->attachments.begin(),scope->attachments.end(),[&](const auto& other) {
                return &other!=&a && overlapping_storage(a.image,other.image);
            })) return fail();
            const R::RenderPassBoundary* opening{};
            L::Operation begin;
            size_t draw_count{};
            for(size_t k=w.operation.execution-1;k>0;) {
                const auto& event=s.execution_order[--k];
                if(!event.recording || event.ordinal!=k+1) return fail();
                const L::Operation op{id(s.queue),s.sequence,id(event.command),event.recording->generation,event.event,event.ordinal};
                if(event.kind==Exec::RenderPass) {
                    if(event.index>=event.recording->render_passes.size()) return fail();
                    const auto& b=event.recording->render_passes[event.index];
                    if(b.kind!=R::RenderPassBoundary::Kind::Begin || b.after!=scope ||
                        event.command!=store.command || event.recording!=store.recording) return fail();
                    opening=&b;begin=op;break;
                }
                if(event.kind!=Exec::Shader || event.index>=event.recording->calls.size()) return fail();
                const auto& call=event.recording->calls[event.index];
                if(!call.potential_work) continue;
                if((call.render_scope ? call.render_scope : event.inherited_scope)!=scope ||
                    !call.access_reflected || !call.buffer_bindings_complete || !call.image_bindings_complete ||
                    !call.images || call.images->size()>max_inputs || call.kind==R::ShaderCommand::Dispatch ||
                    call.kind==R::ShaderCommand::DispatchIndirect ||
                    !draw_members.contains(op))
                    return fail();
                ++draw_count;
                for(const auto& sample:*call.images) {
                    if(std::any_of(scope->attachments.begin(),scope->attachments.end(),[&](const auto& a) {
                        return overlapping_storage(a.image,sample.image);
                    })) return fail();
                    const auto ao=std::find_if(node.occlusion.begin(),node.occlusion.end(),[&](const auto& a) {
                        return a.reader==op && a.binding.set==sample.set && a.binding.binding==sample.binding &&
                            a.binding.element==sample.element && a.binding.descriptor_set==id(sample.descriptor_set) &&
                            a.binding.binding_generation==sample.binding_generation;
                    });
                    if(ao!=node.occlusion.end()) continue; // Exact submit-time UAB AO slot.
                    const auto matches=[&](const auto& r){return same_sample(sample,r,op);};
                    const auto read=std::find_if(report.reads.begin(),report.reads.end(),matches);
                    if(read==report.reads.end() || std::find_if(std::next(read),report.reads.end(),matches)!=report.reads.end())
                        return fail();
                    const auto existing=std::find_if(node.inputs.begin(),node.inputs.end(),[&](const auto& input) {
                        return same_read(input.read,*read);
                    });
                    if(existing!=node.inputs.end()) existing->needs_eye=true;
                    else {
                        if(node.inputs.size()==max_inputs) return fail();
                        node.inputs.push_back({*read,true});
                    }
                }
            }
            if(!opening || draw_count!=draw_members.size() || a.description.flags) return fail();
            if(scope->attachments.size()!=1) {
                const auto same_scope=[&](const D::Report::WorldLoads& loads){return loads.begin==begin && loads.end==w.operation;};
                const auto proof=std::find_if(report.world_loads.begin(),report.world_loads.end(),same_scope);
                if(proof==report.world_loads.end() ||
                    std::find_if(std::next(proof),report.world_loads.end(),same_scope)!=report.world_loads.end() ||
                    scope->attachments.size()!=proof->attachments.size()) return fail();
                for(const auto& attached:scope->attachments) {
                    if(attached.index>=proof->attachments.size()) return fail();
                    const auto& slot=proof->attachments[attached.index];
                    if(slot.index!=attached.index || resource(slot.image)!=resource(attached.image) ||
                        !slot.required || slot.required!=attached.image.subresource.aspectMask || slot.visible!=slot.required ||
                        !slot.load || !slot.store || slot.load->operation!=begin || slot.load->descriptor_read ||
                        !tracked_read(*slot.load) || slot.store->operation!=w.operation ||
                        resource(slot.load->source.image)!=resource(attached.image) ||
                        resource(slot.store->image)!=resource(attached.image) ||
                        (&attached==&a && !exact(w,*slot.store))) return fail();
                    const auto input=std::find_if(node.inputs.begin(),node.inputs.end(),[&](const auto& entry) {
                        return same_read(entry.read,*slot.load);
                    });
                    if(input!=node.inputs.end()) input->needs_eye=true;
                    else {
                        if(node.inputs.size()>=max_inputs) return fail();
                        node.inputs.push_back({*slot.load,true});
                    }
                }
            }
            if(a.description.loadOp==VK_ATTACHMENT_LOAD_OP_CLEAR) {
                if(a.index>=opening->clear_values.size()) return fail();
            } else if(a.description.loadOp==VK_ATTACHMENT_LOAD_OP_LOAD) {
                const auto matches=[&](const auto& r) {
                    return !r.descriptor_read && r.operation==begin && r.token &&
                        r.stages==VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT &&
                        r.accesses==VK_ACCESS_COLOR_ATTACHMENT_READ_BIT &&
                        resource(r.source.image)==resource(w.image) && resource(r.accessed_image)==resource(w.image);
                };
                const auto load=std::find_if(report.reads.begin(),report.reads.end(),matches);
                if(load==report.reads.end() || std::find_if(std::next(load),report.reads.end(),matches)!=report.reads.end())
                    return fail();
                const auto existing=std::find_if(node.inputs.begin(),node.inputs.end(),[&](const auto& input) {
                    return same_read(input.read,*load);
                });
                if(existing!=node.inputs.end()) existing->needs_eye=true;
                else {
                    if(node.inputs.size()==max_inputs) return fail();
                    node.inputs.push_back({*load,true});
                }
            } else return fail();
        }
        if(scene_depth) {
            const auto matches=[&](const auto& v){return exact(v.store,w);};
            const auto depth=std::find_if(report.scene_depth_stores.begin(),report.scene_depth_stores.end(),matches);
            if(depth==report.scene_depth_stores.end() ||
                std::find_if(std::next(depth),report.scene_depth_stores.end(),matches)!=report.scene_depth_stores.end() ||
                w.stages!=VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT || w.accesses!=VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT ||
                depth->draws.size()!=draw_members.size() || !before(depth->begin,w.operation) ||
                depth->full_clear==depth->load.has_value()) return fail();
            const auto* begin=operation(s,depth->begin,Exec::RenderPass);
            if(!begin || begin->index>=begin->recording->render_passes.size()) return fail();
            const auto& b=begin->recording->render_passes[begin->index];
            if(b.kind!=R::RenderPassBoundary::Kind::Begin || b.after!=scope) return fail();
            std::set<L::Operation> seen;
            for(const auto& draw:depth->draws) if(!before(depth->begin,draw) ||
                !draw_members.contains(draw) || !seen.insert(draw).second) return fail();
            if(depth->load) {
                const auto& load=*depth->load;
                if(load.operation!=depth->begin || load.descriptor_read ||
                    load.stages!=VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT || load.accesses!=VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT ||
                    resource(load.source.image)!=resource(w.image) || resource(load.accessed_image)!=resource(w.image) ||
                    !tracked_read(load)) return fail();
                const auto existing=std::find_if(node.inputs.begin(),node.inputs.end(),[&](const auto& i){return same_read(i.read,load);});
                if(existing!=node.inputs.end()) existing->needs_eye=true;
                else node.inputs.push_back({load,true});
            }
        }
        if(w.image.storage_format==VK_FORMAT_R16G16_SFLOAT) {
            const auto is_store=[&](const auto& v){return exact(v.store,w);};
            const auto retained=std::find_if(report.velocity_stores.begin(),report.velocity_stores.end(),is_store);
            if(retained==report.velocity_stores.end() ||
                std::find_if(std::next(retained),report.velocity_stores.end(),is_store)!=report.velocity_stores.end() ||
                retained->full_neutral || !retained->load || retained->draws.size()!=draw_members.size() ||
                !before(retained->begin,w.operation) || retained->begin.submit!=s.sequence ||
                retained->begin.execution>s.execution_order.size() ||
                retained->load->operation!=retained->begin || retained->load->descriptor_read ||
                retained->load->stages!=VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT ||
                retained->load->accesses!=VK_ACCESS_COLOR_ATTACHMENT_READ_BIT ||
                resource(retained->load->source.image)!=resource(w.image) ||
                resource(retained->load->accessed_image)!=resource(w.image) ||
                std::none_of(report.reads.begin(),report.reads.end(),[&](const auto& r){return same_read(r,*retained->load);}))
                return fail();
            std::set<L::Operation> seen;
            for(const auto& draw:retained->draws) if(!before(retained->begin,draw) ||
                !draw_members.contains(draw) || !seen.insert(draw).second) return fail();
            const auto& begin=s.execution_order[retained->begin.execution-1];
            if(begin.kind!=Submission::Execution::Kind::RenderPass || !begin.recording ||
                begin.index>=begin.recording->render_passes.size() || begin.ordinal!=retained->begin.execution ||
                begin.event!=retained->begin.event || id(begin.command)!=retained->begin.command ||
                begin.recording->generation!=retained->begin.recording) return fail();
            const auto& boundary=begin.recording->render_passes[begin.index];
            if(boundary.kind!=R::RenderPassBoundary::Kind::Begin || boundary.after!=scope) return fail();
            if(std::none_of(node.inputs.begin(),node.inputs.end(),[&](const auto& i){return same_read(i.read,*retained->load);}))
                node.inputs.push_back({*retained->load,false});
            for(const auto& op:retained->draws) {
                // These coordinates were joined to actual scoped shader events above.
                const auto& event=s.execution_order[op.execution-1];
                const auto& call=event.recording->calls[event.index];
                if(!call.access_reflected || !call.image_bindings_complete || !call.images ||
                    call.images->size()>max_inputs) return fail();
                const auto reprojection=call.motion_program==QuanticMotionShader::VelocityReprojection;
                const auto proof=std::find_if(report.motion_snapshots.begin(),report.motion_snapshots.end(),[&](const auto& p) {
                    return p.draw==op && p.transaction==transaction;
                });
                if(reprojection && (!call.original_motion_sample || proof==report.motion_snapshots.end() ||
                    call.images->size()!=2 || proof->depth.source.encoding!=D::Encoding::RawDepthCopy ||
                    !tracked_read(proof->depth) || !tracked_read(proof->velocity))) return fail();
                for(const auto& sample:*call.images) {
                    // GENERAL and a pre-pass visibility grant do not establish
                    // a stable input while this draw writes the same storage.
                    if(std::any_of(scope->attachments.begin(),scope->attachments.end(),[&](const auto& attachment) {
                        return overlapping_storage(attachment.image,sample.image);
                    })) return fail();
                    const auto matches=[&](const auto& r){return same_sample(sample,r,op);};
                    const auto first=std::find_if(report.reads.begin(),report.reads.end(),matches);
                    if(first==report.reads.end() ||
                        std::find_if(std::next(first),report.reads.end(),matches)!=report.reads.end()) return fail();
                    if(reprojection) {
                        if(sample.set || sample.element || sample.binding>1 ||
                            !same_read(sample.binding ? proof->depth : proof->velocity,*first)) return fail();
                    } else if(sample.image.subresource.aspectMask!=VK_IMAGE_ASPECT_COLOR_BIT) return fail();
                    const auto bound=std::find_if(node.inputs.begin(),node.inputs.end(),[&](const auto& i) {
                        return same_read(i.read,*first);
                    });
                    if(bound!=node.inputs.end()) bound->needs_eye=true;
                    else {
                        if(node.inputs.size()>=max_inputs) return fail();
                        node.inputs.push_back({*first,true});
                    }
                }
            }
        }
        if(!add(std::move(node))) return fail();
    }
    return true;
} catch (...) {m_valid=false;m_nodes.clear();m_ssr_fog.clear();m_sss_snapshots.clear();m_reflections.clear();
    m_ao_evidence=0;return false;}

PrivateCameraImageGraph::Rejection PrivateCameraImageGraph::ao_depth_owner(const L::Camera& camera,
    std::span<const L::Producer> submitted,const D::Report::OcclusionChain& chain,const Submission& compute,
    std::span<const float,16> applied_projection,float inverse_far) const try {
    using E=Rejection;
    if(!m_valid || camera.transaction!=m_transaction || !camera.eye_state.valid() || submitted.empty() ||
        submitted.size()>L::max_producers || !std::is_sorted(submitted.begin(),submitted.end()) ||
        std::adjacent_find(submitted.begin(),submitted.end())!=submitted.end()) return E::WrongEye;
    const auto& full=chain.full;
    const auto& pyramid=chain.pyramid;
    if(!full.scene_depth || !pyramid.mip0_footprint || !pyramid.mip0_raw_depth ||
        !exact(full.source,pyramid.mip0_raw_depth->source) || full.dispatch!=pyramid.consumer ||
        !pyramid.mip0_footprint->projection.matches(applied_projection,inverse_far)) return E::Dependency;
    const auto prep=operation(compute,full.dispatch,Submission::Execution::Kind::Shader);
    const auto filter=operation(compute,chain.filter,Submission::Execution::Kind::Shader);
    if(!compute.legacy_sync || !compute.recordings_current || compute.result!=VK_SUCCESS ||
        compute.sequence<=m_last_submit || compute.queue==m_queue || !prep || !filter ||
        !before(full.dispatch,chain.filter) || prep->batch>=compute.batches.size() ||
        prep->index>=prep->recording->calls.size() || filter->index>=filter->recording->calls.size() ||
        !prep->recording->calls[prep->index].occlusion_preparation ||
        !filter->recording->calls[filter->index].occlusion_writer) return E::Dependency;
    const auto imported=[&](const D::BinaryWait& edge,const D::Write& source) {
        return edge.semaphore && edge.generation && edge.wait.queue==compute.queue && edge.wait.family==compute.family &&
            edge.wait.submit==compute.sequence && edge.wait.batch<=prep->batch && edge.wait.batch<compute.batches.size() &&
            edge.signal.queue==m_queue && source.operation.queue==id(m_queue) &&
            source.operation.submit<=edge.signal.submit && edge.signal.submit<edge.wait.submit &&
            std::any_of(compute.batches[edge.wait.batch].binary_waits.begin(),compute.batches[edge.wait.batch].binary_waits.end(),
                [&](const auto& actual) {return actual.semaphore==edge.semaphore && actual.generation==edge.generation &&
                    actual.signal==edge.signal && actual.wait==edge.wait;});
    };
    if(!imported(full.handoff,full.source) || !imported(pyramid.handoff,pyramid.mip0)) return E::Dependency;
    return hbao_depth_ancestry(camera,submitted,{full.source,pyramid.mip0,*full.scene_depth,*pyramid.mip0_raw_depth,
        *pyramid.mip0_footprint},applied_projection,inverse_far);
} catch (...) {return Rejection::Incomplete;}

PrivateCameraImageGraph::Rejection PrivateCameraImageGraph::hbao_depth_ancestry(const L::Camera& camera,
    std::span<const L::Producer> submitted,const D::HbaoDepthInputs& inputs,
    std::span<const float,16> applied_projection,float inverse_far) const try {
    using E=Rejection;
    if(!m_valid || camera.transaction!=m_transaction || !camera.eye_state.valid() || submitted.empty() ||
        submitted.size()>L::max_producers || !std::is_sorted(submitted.begin(),submitted.end()) ||
        std::adjacent_find(submitted.begin(),submitted.end())!=submitted.end()) return E::WrongEye;
    if(!exact(inputs.raw,inputs.mip0_input.source) ||
        !inputs.mip0_input.token || !before(inputs.raw.operation,inputs.mip0_input.operation) ||
        !before(inputs.mip0_input.operation,inputs.mip0.operation) ||
        !inputs.footprint.projection.matches(applied_projection,inverse_far)) return E::Dependency;
    const auto raw=m_nodes.find(inputs.raw.version);
    if(raw==m_nodes.end() || raw->second.kind!=Kind::DepthCopy || !exact(raw->second.output,inputs.raw) ||
        raw->second.inputs.size()!=1 || !same_read(raw->second.inputs.front().read,inputs.authored_depth)) return E::MissingWrite;
    const auto depth=m_nodes.find(inputs.authored_depth.source.version);
    if(depth==m_nodes.end() || depth->second.kind!=Kind::World) return E::MissingWorld;
    std::set<uint64_t> done;
    const auto visit=[&](auto&& self,const D::Write& write,unsigned recursion) -> E {
        const auto n=m_nodes.find(write.version);
        if(recursion>max_input_depth || done.size()>=max_nodes || n==m_nodes.end() || !exact(n->second.output,write))
            return E::Dependency;
        if(!done.insert(write.version).second) return E::None;
        const auto& node=n->second;
        if(node.kind==Kind::World) {
            if(!node.camera || *node.camera!=camera || node.contributors.empty() ||
                !std::all_of(node.contributors.begin(),node.contributors.end(),
                    [&](const auto& p){return std::binary_search(submitted.begin(),submitted.end(),p);})) return E::WrongEye;
        } else if(node.kind!=Kind::Clear && node.kind!=Kind::DepthCopy) return E::Dependency;
        for(const auto& g:node.geometry)
            if(!std::binary_search(submitted.begin(),submitted.end(),g.producer) ||
                g.producer.member.route!=L::Route::Generated || g.buffer.kind!=L::Kind::Buffer || !g.visibility ||
                !before(g.producer.operation,g.dependency) || !before(g.dependency,g.reader) ||
                std::none_of(node.contributors.begin(),node.contributors.end(),[&](const auto& p){return p.operation==g.reader;}))
                return E::Dependency;
        for(const auto& input:node.inputs) {
            const auto& r=input.read;
            if(!r.source.version || r.source.version>=write.version || !r.token ||
                !before(r.source.operation,r.operation) ||
                (!before(r.source.operation,r.dependency) && r.source.operation!=r.dependency) ||
                !before(r.dependency,r.operation) || !before(r.operation,write.operation)) return E::Dependency;
            if(const auto result=self(self,r.source,recursion+1);result!=E::None) return result;
        }
        return E::None;
    };
    return visit(visit,inputs.raw,0);
} catch (...) {return Rejection::Incomplete;}

PrivateCameraImageGraph::Rejection PrivateCameraImageGraph::ao_eye_uniform(const L::Camera& camera,
    std::span<const L::Producer> submitted,const D::Report::OcclusionChain& chain,const Submission& compute,
    const NativeLateEyeFrustum::AppliedEye& native,const R::HbaoUniform& recorded,
    stereo::QuanticProjectionBranch branch,std::span<const float,16> authored_projection,
    const PrivateHbaoProjection::Constants& uploaded) const {
    const auto& p=native.preparation();
    const auto& key=native.key();
    if(!p || !p->pose || camera.eye!=key.eye || camera.source!=p->source.camera ||
        camera.frame!=p->source.cpu_frame || camera.source_generation!=p->source.camera_lifetime ||
        camera.pose!=key.pose_sequence || camera.eye_state.applied_culling!=key.preparation ||
        camera.eye_state.session!=p->pose->session_epoch || camera.eye_state.space!=p->pose->space_epoch)
        return Rejection::WrongEye;
    size_t projection;
    if(branch==stereo::QuanticProjectionBranch::Jittered) projection=0;
    else if(branch==stereo::QuanticProjectionBranch::Unjittered) projection=1;
    else return Rejection::Dependency;
    const auto& dispatch=chain.full.dispatch;
    const auto b52=compute.submitted_hbao_uniforms.find(dispatch.execution);
    if(b52==compute.submitted_hbao_uniforms.end() || b52->second!=recorded ||
        dispatch.command!=id(recorded.dispatch.command) || dispatch.recording!=recorded.dispatch.recording ||
        dispatch.event!=recorded.dispatch.order || dispatch.submit!=compute.sequence || dispatch.queue!=id(compute.queue))
        return Rejection::Dependency;
    float inverse_far;
    std::memcpy(&inverse_far,recorded.bytes.data()+28,sizeof(inverse_far));
    const auto& applied=native.render_projections()[projection];
    PrivateHbaoProjection::Constants expected;
    if(!PrivateHbaoProjection::prepare(recorded.bytes,authored_projection,applied,expected) || expected!=uploaded)
        return Rejection::Dependency;
    return ao_depth_owner(camera,submitted,chain,compute,applied,-inverse_far);
}

PrivateCameraImageGraph::Rejection PrivateCameraImageGraph::observe_hbao(const L::Camera& camera,
    std::span<const L::Producer> submitted,const Submission& compute,const D::Report& report,
    const NativeLateEyeFrustum::AppliedEye& native,stereo::QuanticProjectionBranch branch,
    std::span<const float,16> authored,const D::HbaoDepthInputs* recorded_depth) try {
    if(m_ao_output || !report.valid || report.submission!=compute.sequence) return Rejection::Dependency;
    using Kind=Submission::Execution::Kind;
    const R::HbaoReplacement* replacement{};
    L::Operation operation_id{};
    for(const auto& e:compute.execution_order) {
        if(e.kind!=Kind::Shader || !e.recording || e.index>=e.recording->calls.size()) continue;
        const auto& saved=e.recording->calls[e.index].hbao_replacement;
        if(!saved) continue;
        // The submit observer already checked all three private leases.
        if(replacement || saved->transaction!=camera.transaction) return Rejection::WrongEye;
        replacement=saved.get();
        operation_id={id(compute.queue),compute.sequence,id(e.command),e.recording->generation,e.event,e.ordinal};
    }
    if(!replacement) return Rejection::Dependency;
    const auto is_chain=[&](const auto& c){return c && c->full.dispatch==operation_id;};
    const auto chain=std::find_if(report.occlusion_chains.begin(),report.occlusion_chains.end(),is_chain);
    if(chain==report.occlusion_chains.end() || !(*chain)->coverage || !(*chain)->noise_reads ||
        std::find_if(std::next(chain),report.occlusion_chains.end(),is_chain)!=
        report.occlusion_chains.end()) return Rejection::Dependency;
    if(recorded_depth) {
        const auto& full=(*chain)->full;
        const auto& low=(*chain)->pyramid;
        if(!full.scene_depth || !low.mip0_raw_depth || !exact(recorded_depth->raw,full.source) ||
            !exact(recorded_depth->mip0,low.mip0) ||
            !same_read(recorded_depth->authored_depth,*full.scene_depth) ||
            !same_read(recorded_depth->mip0_input,*low.mip0_raw_depth) ||
            full.descriptor.image.view!=replacement->original.depth_view ||
            full.descriptor.image.view_generation!=replacement->original.depth_view_generation ||
            low.descriptor.image.view!=replacement->original.pyramid_view ||
            low.descriptor.image.view_generation!=replacement->original.pyramid_view_generation)
            return Rejection::Dependency;
    }
    const auto result=ao_eye_uniform(camera,submitted,**chain,compute,native,replacement->original,branch,authored,
        replacement->uploaded);
    if(result!=Rejection::None) return result;
    const auto* filter=operation(compute,(*chain)->filter,Kind::Shader);
    if(!filter || filter->batch>=compute.batches.size()) return Rejection::Dependency;
    AoOutput output{camera,*chain,{},compute.family,filter->batch};
    for(const auto& batch:compute.batches) output.signals.push_back(batch.signals);
    m_ao_output=std::move(output);
    return Rejection::None;
} catch(...) { return Rejection::Incomplete; }

PrivateCameraImageGraph::Rejection PrivateCameraImageGraph::ssr_input_owner(const L::Camera& camera,
    std::span<const L::Producer> submitted,const D::Report::SsrRayExecution& ray,
    const stereo::Matrix4& inverse_view,const stereo::Matrix4* jittered_projection) const try {
    using E=Rejection;
    if(!m_valid || m_transaction!=camera.transaction || ray.transaction!=camera.transaction ||
        !camera.eye_state.valid() || !m_queue || ray.dispatch.queue!=id(m_queue) ||
        submitted.empty() || submitted.size()>L::max_producers || !std::is_sorted(submitted.begin(),submitted.end()) ||
        std::adjacent_find(submitted.begin(),submitted.end())!=submitted.end()) return E::WrongEye;
    if(!ray.mip_chain) return E::MissingWrite;
    const auto& chain=*ray.mip_chain;
    const auto base=chain.levels[0].writer;
    if(base.submit!=ray.dispatch.submit || !before(base,ray.dispatch)) return E::Dependency;

    // A raw resource or a lone matching contributor is not an eye-specific
    // color. All inherited inputs of each scene/GI root stay in the proof.
    enum class Owner { Invalid, Neutral, Eye };
    std::map<uint64_t,Owner> known;
    const auto owned=[&](auto&& self,const D::Write& w,unsigned depth)->Owner {
        const auto at=m_nodes.find(w.version);
        if(depth>max_input_depth || at==m_nodes.end() || !exact(at->second.output,w) ||
            (at->second.camera && *at->second.camera!=camera)) return Owner::Invalid;
        if(const auto cached=known.find(w.version);cached!=known.end()) return cached->second;
        const auto& node=at->second;
        if(!std::all_of(node.contributors.begin(),node.contributors.end(),[&](const auto& p) {
            return std::binary_search(submitted.begin(),submitted.end(),p);
        })) return Owner::Invalid;
        bool eye=!node.contributors.empty();
        bool neutral=node.kind==Kind::Clear || node.kind==Kind::Copy;
        for(const auto& dep:node.inputs) {
            const auto& r=dep.read;
            if(!r.token || !r.source.version || r.source.version>=w.version ||
                !before(r.source.operation,r.operation) ||
                (r.source.operation!=r.dependency && !before(r.source.operation,r.dependency)) ||
                !before(r.dependency,r.operation) ||
                (r.operation!=w.operation && !before(r.operation,w.operation))) return Owner::Invalid;
            const auto parent=self(self,r.source,depth+1);
            if(parent==Owner::Invalid || (dep.needs_eye && parent!=Owner::Eye)) return Owner::Invalid;
            eye|=parent==Owner::Eye;neutral&=parent==Owner::Neutral;
        }
        const auto result=eye ? Owner::Eye : neutral ? Owner::Neutral : Owner::Invalid;
        known.emplace(w.version,result);
        return result;
    };
    constexpr std::array slots{2u,5u,6u,7u};
    constexpr std::array formats{VK_FORMAT_R16G16B16A16_SFLOAT,VK_FORMAT_E5B9G9R9_UFLOAT_PACK32,
        VK_FORMAT_B8G8R8A8_SRGB,VK_FORMAT_R16G16B16A16_SFLOAT};
    const Reflection* reflection{};
    if(!m_reflections.empty()) {
        if(!chain.roots[1]) return E::MissingWrite;
        reflection=reflection_for(chain.roots[1]->source,camera);
        if(!reflection) return E::Dependency;
    }
    const auto same_reflection_tail=[&](const D::Write& w) {
        if(!reflection) return true;
        const auto& a=reflection->color.operation;
        const auto& b=w.operation;
        return a.submit==b.submit && a.command==b.command && a.recording==b.recording && before(a,b);
    };
    for(size_t i{};i<slots.size();++i) {
        if(!chain.roots[i]) return E::MissingWrite;
        const auto& r=*chain.roots[i];
        if(r.operation!=base || !r.descriptor_read || r.set || r.element || r.binding!=slots[i] ||
            !r.token || !r.source.version || r.stages!=VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT ||
            r.accesses!=VK_ACCESS_SHADER_READ_BIT || r.accessed_image.format!=formats[i] ||
            !binding(r).valid() || resource(r.accessed_image)!=resource(r.source.image) ||
            !before(r.source.operation,r.dependency) || !before(r.dependency,r.operation)) return E::Dependency;
        if(i==3) {
            const auto fog=m_ssr_fog.find(r.source.version);
            if(fog==m_ssr_fog.end()) return E::MissingWrite;
            if(fog->second.eye!=camera || !private_ssr_fog_matches(fog->second.uploaded,ray.applied_projection,inverse_view))
                return E::WrongEye;
            const auto& w=fog->second.output;
            if(!same_write(r.source,w) || !same_reflection_tail(w) || !full_fog(r.source.image) || !full_fog(r.accessed_image))
                return E::Dependency;
            continue;
        }
        if(!full_mip(r.accessed_image) || owned(owned,r.source,0)!=Owner::Eye) return E::WrongEye;
        if(!i && reflection) {
            const auto sss=m_sss_snapshots.find(r.source.version);
            if(sss==m_sss_snapshots.end() || !exact(sss->second.output,r.source)) return E::MissingWrite;
            if(!sss->second.camera || !sss->second.horizontal || !same_reflection_tail(sss->second.output)) return E::Dependency;
            if(sss->second.eye!=camera || !sss->second.camera->matches(ray.applied_projection,ray.depth_far_plane) ||
                owned(owned,sss->second.horizontal->source,0)!=Owner::Eye ||
                owned(owned,sss->second.retained.source,0)!=Owner::Eye ||
                owned(owned,sss->second.snapshot.source,0)!=Owner::Eye) return E::WrongEye;
        }
        if(i==1) {
            if(r.source.encoding!=D::Encoding::PackedRgb9e5) return E::Dependency;
            if(reflection) {
                const auto& packed=*reflection;
                if(!packed.clusters || !packed.lens || !jittered_projection ||
                    !packed.lens->matches(*jittered_projection,ray.depth_far_plane)) return E::WrongEye;
                const bool retained=packed.retained && owned(owned,packed.retained->source,0)!=Owner::Invalid;
                const bool overwrite=!retained && packed.coverage.result()==PrivateReflectionCoverage::Result::Full;
                if(!(retained || overwrite) || !packed.stencil ||
                    owned(owned,packed.stencil->source,0)!=Owner::Eye ||
                    std::any_of(packed.screen.begin(),packed.screen.end(),[&](const auto& input){
                        return !input || owned(owned,input->source,0)!=Owner::Eye;
                    })) return E::Dependency;
                // This is only the screen-space portion of the reflection
                // proof. The generic color graph must still own its STORE.
            }
        }
    }
    return E::None;
} catch(...) {return Rejection::Incomplete;}

PrivateCameraImageGraph::Result PrivateCameraImageGraph::issue(const L::Camera& camera,std::span<const L::Member> members,
    std::span<const L::Producer> submitted,const PrivateCameraDisplayRoute& route,const Submission& s,
    std::span<const VkSemaphore> waits,bool require_generated_ancestry,const D::Write* expected_taa,
    bool require_current_only_ssr,const D::Report::SsrRayExecution* expected_ray,
    const stereo::Matrix4* inverse_view,const stereo::Matrix4* jittered_projection) const try {
    using E=Rejection;
    if(!m_valid || m_transaction!=camera.transaction || !camera.eye_state.valid() || submitted.empty() ||
        submitted.size()>L::max_producers || !std::is_sorted(submitted.begin(),submitted.end()) ||
        std::adjacent_find(submitted.begin(),submitted.end())!=submitted.end()) return {{},E::WrongEye};
    if(m_last_submit!=s.sequence || m_queue!=s.queue || !route.display_sample ||
        !private_camera_copy_source(route,s,waits)) return {{},E::MissingEndpoint};
    if(expected_ray) {
        const auto proof=inverse_view ? ssr_input_owner(camera,submitted,*expected_ray,*inverse_view,jittered_projection) : E::WrongEye;
        if(proof!=E::None) return {{},proof};
    }
    std::map<uint64_t,const Node*> path;
    E error=E::None;
    const auto collect=[&](auto&& self,const D::Write& write,unsigned depth)->bool {
        if(depth>max_input_depth || path.size()>=max_nodes) {error=E::Incomplete;return false;}
        const auto n=m_nodes.find(write.version);
        if(n==m_nodes.end() || !exact(n->second.output,write)) {
            error=write.stages==VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT ? E::MissingWorld : E::MissingWrite;
            return false;
        }
        if(!path.try_emplace(write.version,&n->second).second) return true;
        const auto& node=n->second;
        if(node.camera && *node.camera!=camera) {error=E::WrongEye;return false;}
        for(const auto& p:node.contributors)
            if(!std::binary_search(submitted.begin(),submitted.end(),p)) {error=E::WrongEye;return false;}
        for(const auto& g:node.geometry) {
            if(!std::binary_search(submitted.begin(),submitted.end(),g.producer) ||
                g.producer.member.route!=L::Route::Generated || g.buffer.kind!=L::Kind::Buffer || !g.visibility ||
                !before(g.producer.operation,g.dependency) || !before(g.dependency,g.reader) ||
                std::none_of(node.contributors.begin(),node.contributors.end(),[&](const auto& p){return p.operation==g.reader;})) {
                error=E::Dependency;return false;
            }
        }
        for(const auto& input:node.inputs) {
            const auto& r=input.read;
            if(!r.source.version || r.source.version>=write.version || !r.token ||
                !before(r.source.operation,r.operation) ||
                (r.source.operation!=r.dependency && !before(r.source.operation,r.dependency)) ||
                !before(r.dependency,r.operation) ||
                (r.operation!=write.operation && !before(r.operation,write.operation))) {error=E::Dependency;return false;}
            if(!self(self,r.source,depth+1)) return false;
        }
        return true;
    };
    if(!collect(collect,route.display_sample->source,0)) return {{},error};
    if(require_generated_ancestry && std::none_of(path.begin(),path.end(),[](const auto& item) {
        return !item.second->geometry.empty();
    })) return {{},E::MissingWorld};
    if(m_packed_expected && m_reflections.empty()) return {{},E::MissingWorld};
    PrivateProjectionPath selected_path{};
    if(m_packed_expected || require_current_only_ssr) {
        if(!expected_taa) return {{},E::Dependency};
        using Q=QuanticSceneColorShader;
        const auto source=[&](const Node& node,uint32_t slot,VkFormat format,Q program)->const Node* {
            const auto input=std::find_if(node.inputs.begin(),node.inputs.end(),[&](const auto& entry) {
                const auto& r=entry.read;
                return entry.needs_eye && r.descriptor_read && !r.set && !r.element && r.binding==slot &&
                    r.accessed_image.format==format && resource(r.accessed_image)==resource(r.source.image);
            });
            if(input==node.inputs.end()) return nullptr;
            const auto& write=input->read.source;
            const auto p=path.find(write.version);
            return p!=path.end() && p->second->kind==Kind::Composite && p->second->color_program==program &&
                exact(p->second->output,write) ? p->second : nullptr;
        };
        const auto current_only=[&](const Node& composite) {
            constexpr auto hdr=VK_FORMAT_R16G16B16A16_SFLOAT, tile=VK_FORMAT_R8_UINT;
            const auto* filter=source(composite,0,hdr,Q::SsrFilter);
            const auto* dilated=source(composite,7,tile,Q::SsrTileDilation);
            if(!filter || !dilated || source(*filter,2,tile,Q::SsrTileDilation)!=dilated) return false;
            const auto* color=source(*filter,0,hdr,Q::SsrResetColor);
            const auto* tiles=source(*dilated,0,tile,Q::SsrResetTiles);
            if(!color || !tiles || color->output.operation!=tiles->output.operation ||
                color->ssr_transaction!=camera.transaction || tiles->ssr_transaction!=camera.transaction) return false;
            // Lower-level fixtures may exercise only the resolve suffix. The
            // live recorder always supplies its exact submitted ray execution.
            if(!expected_ray) return true;
            const auto& ray=*expected_ray;
            if(ray.transaction!=camera.transaction || !ray.depth_read || !ray.raw_depth || !ray.mip_chain ||
                ray.depth_read->operation!=ray.dispatch || ray.mips.subresource.levelCount!=10 ||
                ray.zero_motion.operation!=ray.dispatch || !ray.zero_motion.token ||
                !before(ray.dispatch,color->output.operation)) return false;
            const auto resolved_ray=[&](const Node& resolve,uint32_t slot,const R::ImageSlice& image)->const Node* {
                const auto i=std::find_if(resolve.inputs.begin(),resolve.inputs.end(),[&](const auto& x){
                    return x.needs_eye && x.read.descriptor_read && !x.read.set && !x.read.element &&
                        x.read.binding==slot && x.read.source.operation==ray.dispatch &&
                        x.read.source.image.view==image.view && x.read.source.image.view_generation==image.view_generation &&
                        resource(x.read.source.image)==resource(image);
                });
                if(i==resolve.inputs.end()) return nullptr;
                const auto n=path.find(i->read.source.version);
                if(n==path.end() || n->second->output.operation!=ray.dispatch) return nullptr;
                // No placeholder generation, adjacent command, or mip-zero
                // read may attest to the full ten-level sampled view.
                uint32_t mip_mask{};
                bool has_depth{},has_clear{};
                for(const auto& input:n->second->inputs) {
                    const auto& r=input.read;
                    has_depth|=input.needs_eye && same_read(r,*ray.depth_read);
                    has_clear|=!input.needs_eye && same_read(r,ray.zero_motion);
                    const auto& m=r.accessed_image;
                    if(!input.needs_eye || !r.token || !r.descriptor_read || r.set || r.element || r.binding!=0 ||
                        r.operation!=ray.dispatch || m.image!=ray.mips.image || m.image_generation!=ray.mips.image_generation ||
                        m.view!=ray.mips.view || m.view_generation!=ray.mips.view_generation ||
                        m.subresource.levelCount!=1 || m.subresource.baseMipLevel>=10 ||
                        r.source.image.image!=m.image || r.source.image.image_generation!=m.image_generation ||
                        r.source.image.subresource.levelCount!=1 ||
                        r.source.image.subresource.baseMipLevel!=m.subresource.baseMipLevel ||
                        r.source.encoding!=D::Encoding::PackedRgb9e5) continue;
                    const auto level=m.subresource.baseMipLevel;
                    const auto& certified=ray.mip_chain->levels[level];
                    if(r.source.operation!=certified.writer || r.dependency!=certified.visible_to_ray ||
                        resource(r.source.image)!=resource(certified.output) ||
                        r.source.image.view!=certified.output.view ||
                        r.source.image.view_generation!=certified.output.view_generation) continue;
                    const auto bit=1u<<level;
                    if(mip_mask&bit) return nullptr;
                    mip_mask|=bit;
                }
                return has_depth && has_clear && mip_mask==0x3ff ? n->second : nullptr;
            };
            const auto* radiance=resolved_ray(*color,0,ray.radiance);
            const auto* motion=resolved_ray(*color,5,ray.motion);
            return radiance && motion && resolved_ray(*tiles,0,ray.radiance)==radiance &&
                resolved_ray(*tiles,5,ray.motion)==motion;
        };
        const auto packed_sample=[](const D::Read& r,uint32_t slot) {
            return r.descriptor_read && !r.set && r.binding==slot && !r.element &&
                r.accessed_image.format==VK_FORMAT_E5B9G9R9_UFLOAT_PACK32 &&
                resource(r.accessed_image)==resource(r.source.image) && full_mip(r.accessed_image) &&
                r.source.image.format==VK_FORMAT_R32_UINT && r.source.image.storage_format==VK_FORMAT_R32_UINT &&
                r.source.encoding==D::Encoding::PackedRgb9e5;
        };
        const auto has_chain=std::any_of(path.begin(),path.end(),[&](const auto& item) {
            const auto& taa=*item.second;
            if(!exact(taa.output,*expected_taa) || taa.kind!=Kind::Reset ||
                taa.output.reset_binding!=16 || taa.output.reset_transaction!=camera.transaction ||
                taa.output.encoding!=D::Encoding::PackedRgb9e5) return false;
            return std::any_of(taa.inputs.begin(),taa.inputs.end(),[&](const auto& curr) {
                const auto& r=curr.read;
                if(!curr.needs_eye || !packed_sample(r,1)) return false;
                const auto ssr=path.find(r.source.version);
                if(ssr==path.end() || ssr->second->kind!=Kind::Composite ||
                    ssr->second->color_program!=Q::SsrComposite ||
                    (require_current_only_ssr && !current_only(*ssr->second))) return false;
                if(!m_packed_expected) return true;
                return std::any_of(ssr->second->inputs.begin(),ssr->second->inputs.end(),[&](const auto& ibl) {
                    const auto& b=ibl.read;
                    if(!ibl.needs_eye || !packed_sample(b,3)) return false;
                    const auto* reflection=reflection_for(b.source,camera);
                    if(!reflection || (require_current_only_ssr && !reflection->clusters)) return false;
                    const auto root=path.find(b.source.version);
                    if(root==path.end() || root->second->kind!=Kind::World || root->second->camera!=camera ||
                        !exact(root->second->output,reflection->color)) return false;
                    // Ray prepare and composite must consume the same STORE,
                    // not merely the same image handle or two valid eye writes.
                    if(expected_ray && (!expected_ray->mip_chain || !expected_ray->mip_chain->roots[1] ||
                        !exact(expected_ray->mip_chain->roots[1]->source,reflection->color))) return false;
                    if(reflection->clusters && reflection->clusters->parents) {
                        const auto point=[](const L::Operation& op) {
                            return PrivateProjectionPath::Point{op.queue,op.submit,op.execution};
                        };
                        const auto& clusters=*reflection->clusters;
                        selected_path.coarse_probe=point(clusters.parents->writers[1]);
                        selected_path.fine_probe=point(clusters.writers[1]);
                        selected_path.reflection_draw=point(clusters.draw);
                        selected_path.reflection_store=reflection->color.version;
                        if(expected_ray) selected_path.ssr_ray=point(expected_ray->dispatch);
                    }
                    return true;
                });
            });
        });
        if(!has_chain) return {{},E::Dependency};
    }
    L lineage;
    const auto target=resource(route.output);
    if(!lineage.begin(camera,members) || !lineage.resource(target) ||
        !lineage.acquire({id(route.target.swapchain),route.target.generation,route.target.sequence,
            id(route.target.image),route.target.index,route.output.swapchain_generation})) return {{},E::MissingEndpoint};
    struct Produced {uint64_t version{};bool eye{},neutral{};};
    std::map<uint64_t,Produced> produced;
    std::map<L::Producer,std::pair<L::Resource,uint64_t>> geometry;
    // Materialize verified buffer seeds before image writes. This is only
    // used with certified immutable geometry and cannot infer alias survival.
    for(const auto& [_,node]:path) for(const auto& g:node->geometry) {
        const auto [at,fresh]=geometry.try_emplace(g.producer,g.buffer,0);
        if(fresh) {
            if(!lineage.resource(g.buffer)) return {{},E::Dependency};
            at->second.second=lineage.write(g.buffer.handle,g.producer.operation,{},g.producer.member);
            if(!at->second.second) return {{},E::Dependency};
        } else if(at->second.first!=g.buffer) return {{},E::Dependency};
    }
    for(const auto& [original,node]:path) {
        const auto dst=resource(node->output.image);
        if(!lineage.resource(dst)) return {{},E::Dependency};
        bool eye=!node->contributors.empty(), neutral=node->kind==Kind::Clear || node->kind==Kind::Copy;
        std::vector<L::Read> inputs;
        for(const auto& g:node->geometry) inputs.push_back({geometry.at(g.producer).second,g.visibility});
        for(const auto& input:node->inputs) {
            const auto& r=input.read;
            const auto p=produced.find(r.source.version);
            if(p==produced.end() || (!p->second.eye && !p->second.neutral) || (input.needs_eye && !p->second.eye))
                return {{},E::WrongEye};
            L::Read read{p->second.version,r.token};
            if(r.descriptor_read) {read.sample=binding(r);read.sample_reader=r.operation;}
            inputs.push_back(read);eye|=p->second.eye;neutral&=p->second.neutral;
        }
        const auto version=lineage.write(dst.handle,node->output.operation,inputs,{},node->contributors,original,neutral);
        if(!version) return {{},E::Dependency};
        produced.emplace(original,Produced{version,eye,neutral});
    }
    const auto& display=*route.display_sample;
    const auto& resolved=produced.at(display.source.version);
    if(!resolved.eye) return {{},E::MissingWorld};
    const L::Read sample{resolved.version,display.token,binding(display),display.operation};
    const auto version=lineage.write(target.handle,route.store,{&sample,1});
    auto link=lineage.finish_presented(target.handle,{version,id(waits.front())},route.store);
    if(!link || !std::equal(link->producers.begin(),link->producers.end(),submitted.begin(),submitted.end()) ||
        !private_camera_display_owns_samples(route,*link)) return {{},E::Incomplete};
    std::set<L::OcclusionUse> ao;
    for(const auto& [_,node]:path) for(const auto& operand:node->occlusion) {
        ao.insert(operand);
        if(ao.size()>L::max_samples) return {{},E::Incomplete};
    }
    if(m_ao_output && (ao.empty() || m_ao_output->camera!=camera)) return {{},E::Dependency};
    link->occlusion.assign(ao.begin(),ao.end());
    link->projection_path=selected_path;
    return {std::move(link),E::None,m_packed_expected,require_current_only_ssr};
} catch (...) {return {{},Rejection::Incomplete};}

} // namespace detroitvr
