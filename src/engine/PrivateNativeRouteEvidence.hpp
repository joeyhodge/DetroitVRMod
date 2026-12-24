#pragma once

#include "PrivateNativeRecorder.hpp"
#include "PrivateCameraDisplayRoute.hpp"
#include "PrivateNativeCameraObserver.hpp"

#include <bitset>
#include <string_view>

namespace detroitvr {

// A completed desktop frame predicts the routing of its immediate successor.
// This is not an applied-eye or image-content receipt.
class PrivateNativeRouteEvidence {
    using R=PrivateCameraResources;
    using D=PrivateCameraImageDependencies;
    using Operation=PrivateCameraImageLineage::Operation;
public:
    struct SubmitRejection {
        const char* reason{};
        const char* detail{};
        VkQueue queue{};
        uint64_t submit{}, execution{}, event{}, pipeline_generation{};
        uint32_t kind{UINT32_MAX}, set{UINT32_MAX}, binding{UINT32_MAX}, element{UINT32_MAX};
        VkShaderStageFlags stages{};
        uint64_t shader_digest_prefix{};
        VkImageView view{};
        VkImage image{};
        uint64_t view_generation{}, image_generation{};
        VkDescriptorSet requested_set{};
        VkDescriptorSetLayout expected_layout{};
        VkImageLayout old_layout{}, new_layout{};
        bool same_cause(const SubmitRejection& b) const noexcept {
            return std::string_view(reason ? reason : "")==std::string_view(b.reason ? b.reason : "") &&
                std::string_view(detail ? detail : "")==std::string_view(b.detail ? b.detail : "") &&
                kind==b.kind && set==b.set && binding==b.binding && element==b.element &&
                stages==b.stages && shader_digest_prefix==b.shader_digest_prefix &&
                old_layout==b.old_layout && new_layout==b.new_layout;
        }
    };
    struct SubmitRejections {
        std::array<SubmitRejection,4> causes{};
        size_t count{};
    };
    enum class DepthFailure : uint8_t {
        None, DrawExecution, NoPassCamera, WrongPassBinding, MissingPassPublication,
        StalePassSlice, UploadMismatch, PreparationMismatch, DisplayCameraMismatch,
        DescriptorAccessMismatch, ConflictingOwner, StoreWithoutOwner, StoreLoadClear,
        MissingIndexedMatrices, MissingDepthLoadOwner
    };
    static const char* depth_failure_name(DepthFailure reason) noexcept {
        switch(reason) {
        case DepthFailure::None: return "none";
        case DepthFailure::DrawExecution: return "depth-draw-execution-mismatch";
        case DepthFailure::NoPassCamera: return "no-direct-pass-camera-source";
        case DepthFailure::WrongPassBinding: return "wrong-pass-binding";
        case DepthFailure::MissingPassPublication: return "missing-pass-publication";
        case DepthFailure::StalePassSlice: return "stale-pass-slice";
        case DepthFailure::UploadMismatch: return "pass-upload-mismatch";
        case DepthFailure::PreparationMismatch: return "native-preparation-mismatch";
        case DepthFailure::DisplayCameraMismatch: return "display-camera-mismatch";
        case DepthFailure::DescriptorAccessMismatch: return "pass-descriptor-access-mismatch";
        case DepthFailure::ConflictingOwner: return "conflicting-camera-owner";
        case DepthFailure::StoreWithoutOwner: return "depth-store-without-owner";
        case DepthFailure::StoreLoadClear: return "depth-load-clear-mismatch";
        case DepthFailure::MissingIndexedMatrices: return "unproven-indexed-depth-matrices";
        case DepthFailure::MissingDepthLoadOwner: return "unowned-depth-load";
        }
        return "unknown";
    }
    struct DepthDiagnostic {
        struct MatrixSync {
            struct Entry {
                const char* kind{};
                uint64_t submit{}, execution{};
                VkPipelineStageFlags source{}, destination{};
                VkAccessFlags writes{}, reads{};
                VkBuffer buffer{};
                VkDeviceSize offset{}, size{};
                uint32_t memory_count{}, buffer_count{}, image_count{};
                bool complete{}, in_render_scope{};
                uintptr_t object{};
                uint64_t signal_submit{};
                VkDependencyFlags flags{};
            };
            std::array<Entry,12> evidence{};
            size_t count{};
            VkQueue queue{};
            VkBuffer output{};
            uint32_t family{}, writer_batch{}, reader_batch{};
            uint64_t writer_submit{}, writer_execution{}, reader_submit{}, reader_execution{};
            uint32_t barriers{}, global_barriers{}, matrix_buffer_barriers{}, event_sets{}, event_waits{},
                semaphore_waits{}, tracked_waits{}, fence_submissions{}, external_subpass_dependencies{};
            void note(const Entry& e) noexcept {if(count<evidence.size()) evidence[count++]=e;}
        };
        struct Join {
            DepthFailure reason{};
            Operation store, draw;
            VkImage image{};
            uint64_t image_generation{}, version{}, pipeline_generation{};
            VkDescriptorSet set{};
            uint64_t descriptor_generation{};
            VkBuffer buffer{};
            uint64_t buffer_generation{}, allocation_generation{}, offset{}, range{};
            uint64_t frame_scope{}, camera_lifetime{};
            uint32_t cpu_frame{UINT32_MAX};
        };
        uint32_t reported_stores{}, direct_draws{}, owned_stores{}, neutral_stores{}, missing_submits{};
        uint32_t indexed_draws{}, indexed_writes{}, indexed_reads{}, indexed_joins{}, cross_submit_joins{};
        uint32_t writer_owners{}, writer_rejected{}, unknown_ranges{}, invalidated_outputs{}, visible_outputs{}, host_retirements{};
        uint32_t read_no_output{}, read_no_visibility{}, read_unowned_lanes{}, read_unstable{};
        std::optional<R::BufferSlice> first_writer_output, first_unjoined_input;
        MatrixSync matrix_sync;
        // Unowned shadow/auxiliary stores must not mask a failed direct draw.
        std::optional<Join> first_store_failure, first_draw_failure;
    };
    struct Owner {
        NativeCameraOwnership::Identity id;
        NativeDisplayCamera display;
        bool cut{};
        bool operator==(const Owner& other) const noexcept {
            return NativeCameraOwnership::same_camera_frame(id,other.id) && display==other.display && cut==other.cut;
        }
    };
    struct StockWitness {
        NativeCameraPreparations::Snapshot preparation;
        QuanticUploadSlice upload;
        Operation submitted_upload, validated_writer, matrix_draw, ao_draw;
        Operation first_exact_reader;
        Operation atlas_reader;
        uint64_t atlas_schedule{};
        // Ordinals are local to the submission currently being observed.
        std::vector<uint64_t> synchronized_draws;
        std::vector<D::Write> depth_stores, world_stores;
        std::optional<DepthDiagnostic::Join> depth_failure;
        unsigned depth_pass_traces{};
        std::array<R::BufferSlice,8> writer_slices{};
        size_t writer_slice_count{};
        uint32_t observed_read_count{};
        R::StockImageConflict writer_conflict{};
        const char* rejection{};
        uint32_t missing_slot{};
        const char* input_failure{};
        static bool same_write(const D::Write& a,const D::Write& b) noexcept {
            return a.version && a.version==b.version && a.operation==b.operation &&
                a.image.image==b.image.image && a.image.image_generation==b.image.image_generation;
        }
        bool carries_depth(const D::Write& input) const noexcept {
            return std::ranges::any_of(depth_stores,[&](const auto& store) {return same_write(store,input);});
        }
        bool matches(const R::Submission::OriginalViewport& source) const noexcept {
            const auto& n=source.native;
            return preparation && n && n->owner && n->owner->copy==source.producer && source.contents_generation &&
                n->upload==upload && n->owner->source &&
                std::ranges::any_of(n->owner->source->members,[&](const auto& member) {
                    return !member.auxiliary_camera && member.packet && member.packet->preparation==preparation &&
                        (!source.stock_first || *source.stock_first==member.first);
                });
        }
        bool contributes_to(const PrivateCameraDisplayRoute& display) const {
            return std::ranges::any_of(world_stores,[&](const auto& store) {
                return private_camera_display_carries_color(display,store);
            });
        }
    };
    struct Prediction {
        Owner owner;
        PrivateNativeRecorder::Target target;
        bool matches_target(VkQueue graphics,VkQueue compute,VkSwapchainKHR swapchain,uint64_t generation,
            VkExtent2D extent,VkFormat format) const noexcept {
            return target.queue==graphics && target.ao_queue==compute && target.swapchain==swapchain &&
                target.swapchain_generation==generation && target.width==extent.width && target.height==extent.height &&
                target.format==static_cast<uint32_t>(format);
        }
        bool expects(const NativeCameraOwnership::Identity& id) const noexcept {
            const auto& p=owner.id;
            return p.cpu_frame!=UINT32_MAX && id.cpu_frame==p.cpu_frame+1 && id.frame_scope>p.frame_scope &&
                id.frontend==p.frontend && id.backend==p.backend && id.allocation==p.allocation;
        }
        bool same_display(const NativeDisplayCamera& b) const noexcept {
            const auto& a=owner.display;
            return a.display==b.display && a.layer_reference==b.layer_reference && a.layer==b.layer &&
                a.list_reference==b.list_reference && a.list==b.list && a.viewport_reference==b.viewport_reference &&
                a.component_reference==b.component_reference && a.component==b.component;
        }
        bool selects(const NativeCameraCullingInput& input) const noexcept {
            const auto& b=input.display;
            return expects(input.source) && !input.history_reset_before && input.source.camera==owner.id.camera &&
                input.source.camera_lifetime==owner.id.camera_lifetime &&
                b.matches(input.source.frontend,input.source.camera,input.source.cpu_frame) &&
                same_display(b) && input.component==b.component;
        }
    };
    const char* stage() const noexcept {
        return m_invalid ? "incomplete-submit-window" : !m_depth_diagnostic.owned_stores ? "no-camera-owned-depth" :
            m_compute.empty() ? "no-depth-to-AO" : !m_route ? "no-AO-to-world" : "awaiting-present";
    }
    const SubmitRejections& submit_rejections() const noexcept { return m_submit_rejections; }
    const DepthDiagnostic& depth_diagnostic() const noexcept { return m_depth_diagnostic; }
    void missing_submission() noexcept {
        m_matrix_outputs={};
        m_invalid=true;
        ++m_depth_diagnostic.missing_submits;
    }
    void reset() noexcept {
        m_depth.clear();m_compute.clear();m_edges.clear();m_route.reset();m_invalid=false;
        m_matrix_outputs={};m_matrix_last_submit=0;
        m_submit_rejections.count=0;
        m_depth_diagnostic={};
    }
    void observe(const R& resources,const R::Submission& s,const D::Report& report,bool trace_matrix=false,
        StockWitness* stock=nullptr,bool stock_only=false,bool binding_ranges=false) {
        if(stock) {
            stock->synchronized_draws.clear();
            if(s.recordings_current && s.result==VK_SUCCESS) note_stock_submitted(*stock,s);
        }
        if(!report.valid || report.submission!=s.sequence || !s.recordings_current || s.result!=VK_SUCCESS) {
            m_matrix_outputs={};
            m_invalid=true;
            record_rejection(s,report);
        }
        if(m_invalid) {
            if(stock && stock->submitted_upload.submit && !stock->validated_writer.submit)
                stock->rejection="incomplete-submit-window";
            return;
        }
        const auto indexed=ordered_matrix_owners(resources,s,report,trace_matrix,stock,stock_only && binding_ranges);
        if(stock_only) return;
        m_depth_diagnostic.indexed_writes+=static_cast<uint32_t>(s.original_matrix_writes.size());
        m_depth_diagnostic.indexed_reads+=static_cast<uint32_t>(s.original_matrix_reads.size());
        m_depth_diagnostic.indexed_joins+=static_cast<uint32_t>(indexed.size());
        for(size_t batch{};batch<s.batches.size();++batch) for(const auto& wait:s.batches[batch].binary_waits) {
            if(!wait.signal.queue || wait.signal.queue==s.queue || !wait.signal.submit || wait.signal.submit>=s.sequence ||
                wait.wait.queue!=s.queue || wait.wait.submit!=s.sequence || wait.wait.batch!=batch) continue;
            if(m_edges.size()==256) {m_invalid=true;return;}
            m_edges.push_back(wait);
        }
        for(const auto& depth:report.scene_depth_stores) {
            ++m_depth_diagnostic.reported_stores;
            const bool stock_draw=stock && std::ranges::any_of(depth.draws,[&](const auto& draw) {
                return draw.submit==s.sequence && draw.queue==reinterpret_cast<uintptr_t>(s.queue) &&
                    std::ranges::binary_search(stock->synchronized_draws,draw.execution);
            });
            const bool stock_load=stock && depth.load && stock->carries_depth(depth.load->source);
            const auto rejected=[&](auto& dest,DepthFailure reason,const Operation& op={},
                const R::RecordedCameraCommand* draw=nullptr,const R::Source* src=nullptr,
                const NativeCameraOwnership::Identity* id=nullptr) {
                if(dest && (!(stock_draw || stock_load) || stock->depth_failure)) return;
                DepthDiagnostic::Join j{};
                j.reason=reason;j.store=depth.store.operation;j.draw=op;
                j.image=depth.store.image.image;j.image_generation=depth.store.image.image_generation;
                j.version=depth.store.version;
                if(draw) j.pipeline_generation=draw->pipeline_generation;
                if(src) {
                    j.set=src->set;j.descriptor_generation=src->generation.descriptor;
                    j.buffer=src->buffer;j.buffer_generation=src->generation.buffer;
                    j.allocation_generation=src->generation.allocation;j.offset=src->offset;j.range=src->range;
                }
                if(id) {j.cpu_frame=id->cpu_frame;j.frame_scope=id->frame_scope;j.camera_lifetime=id->camera_lifetime;}
                if(!dest) dest=j;
                if((stock_draw || stock_load) && !stock->depth_failure) stock->depth_failure=j;
            };
            const auto* parent=depth.load ? find_depth(depth.load->source) : nullptr;
            std::optional<Owner> owner=parent ? parent->owner : std::nullopt;
            const bool neutral_load=parent && !parent->owner;
            bool conflicting=false;
            for(const auto& op:depth.draws) {
                if(op.submit!=s.sequence || op.queue!=reinterpret_cast<uintptr_t>(s.queue) ||
                    !op.execution || op.execution>s.execution_order.size()) {
                    rejected(m_depth_diagnostic.first_draw_failure,DepthFailure::DrawExecution,op);
                    conflicting=true;break;
                }
                const auto& e=s.execution_order[op.execution-1];
                if(e.kind!=R::Submission::Execution::Kind::Shader || !e.recording || e.ordinal!=op.execution ||
                    e.event!=op.event || reinterpret_cast<uintptr_t>(e.command)!=op.command ||
                    e.recording->generation!=op.recording || e.index>=e.recording->calls.size()) {
                    rejected(m_depth_diagnostic.first_draw_failure,DepthFailure::DrawExecution,op);
                    conflicting=true;break;
                }
                const auto& draw=e.recording->calls[e.index];
                const bool uses_generated=draw.original_matrix_reader || std::any_of(draw.buffers.begin(),draw.buffers.end(),[](const auto& b) {
                    return b.read_only && b.camera_role==QuanticCameraBufferRole::GeneratedMatrices;
                });
                const auto generated=uses_generated ? indexed.find(op.execution) : indexed.end();
                if(uses_generated) {
                    ++m_depth_diagnostic.indexed_draws;
                    if(generated==indexed.end() || (owner && *owner!=generated->second)) {
                        rejected(m_depth_diagnostic.first_draw_failure,generated==indexed.end() ?
                            DepthFailure::MissingIndexedMatrices : DepthFailure::ConflictingOwner,op,&draw);
                        conflicting=true;break;
                    }
                    owner=generated->second;
                }
                const bool reads_pass=draw.direct_pass_matrix_reader || (uses_generated &&
                    std::any_of(draw.buffers.begin(),draw.buffers.end(),[](const auto& b) {
                        return b.read_only && b.set==2 && b.binding==53 && b.camera_role==QuanticCameraBufferRole::PassCamera;
                    }));
                if(!reads_pass) {
                    if(neutral_load && !uses_generated) {
                        rejected(m_depth_diagnostic.first_draw_failure,DepthFailure::NoPassCamera,op,&draw);
                        conflicting=true;break;
                    }
                    continue;
                }
                ++m_depth_diagnostic.direct_draws;
                std::optional<Owner> direct;
                DepthFailure failure=DepthFailure::NoPassCamera;
                const R::Source* failed_source{};
                const NativeCameraOwnership::Identity* failed_id{};
                const auto reached=[&](DepthFailure why,const R::Source& src,
                    const NativeCameraOwnership::Identity* id=nullptr) {
                    if(why<=failure) return;
                    failure=why;failed_source=&src;failed_id=id;
                };
                for(const auto& cam:draw.cameras) {
                    if(!cam || cam->contract.role!=QuanticCameraBufferRole::PassCamera ||
                        cam->pipeline!=draw.pipeline || cam->pipeline_generation!=draw.pipeline_generation) continue;
                    const auto& src=cam->source;
                    if(src.set_index!=2 || src.binding!=53 || src.element || cam->contract.set!=2 || cam->contract.binding!=53) {
                        reached(DepthFailure::WrongPassBinding,src);continue;
                    }
                    if(!src.native_pass || !src.native_pass->owner || !src.native_pass->owner->packet) {
                        reached(DepthFailure::MissingPassPublication,src);continue;
                    }
                    const auto& pkt=*src.native_pass->owner->packet;
                    if(!resources.source_slice(src)) {reached(DepthFailure::StalePassSlice,src,&pkt.identity);continue;}
                    const auto& upload=src.native_pass->upload;
                    if(src.producer!=src.native_pass->owner->copy || upload.buffer!=reinterpret_cast<uintptr_t>(src.buffer) ||
                        upload.offset!=src.offset || upload.written_size!=src.range) {
                        reached(DepthFailure::UploadMismatch,src,&pkt.identity);continue;
                    }
                    if(!pkt.identity.camera_lifetime || !pkt.preparation || !pkt.preparation->matches(pkt.identity,pkt.bytes) ||
                        !pkt.preparation->state.display_camera) {
                        reached(DepthFailure::PreparationMismatch,src,&pkt.identity);continue;
                    }
                    const auto& d=*pkt.preparation->state.display_camera;
                    if(!d.matches(pkt.identity.frontend,pkt.identity.camera,pkt.identity.cpu_frame) ||
                        d.component!=pkt.preparation->state.component) {
                        reached(DepthFailure::DisplayCameraMismatch,src,&pkt.identity);continue;
                    }
                    const auto n=std::count_if(draw.buffers.begin(),draw.buffers.end(),[&](const auto& b) {
                        return b.read_only && !b.update_after_bind && (b.stages&VK_SHADER_STAGE_VERTEX_BIT) &&
                            b.set==2 && b.binding==53 && !b.element && b.camera_role==cam->contract.role &&
                            b.descriptor_set==src.set && b.descriptor_generation==src.generation.descriptor &&
                            b.buffer_generation==src.generation.buffer && b.allocation_generation==src.generation.allocation &&
                            b.buffer==src.buffer && b.offset==src.offset && b.range==4096 && b.range==src.range;
                    });
                    if(n!=1) {reached(DepthFailure::DescriptorAccessMismatch,src,&pkt.identity);continue;}
                    if(direct) {reached(DepthFailure::ConflictingOwner,src,&pkt.identity);conflicting=true;break;}
                    direct=Owner{pkt.identity,d,pkt.preparation->state.history_reset_before!=0};
                }
                if(conflicting || !direct || (owner && *owner!=*direct)) {
                    rejected(m_depth_diagnostic.first_draw_failure,
                        direct ? DepthFailure::ConflictingOwner : failure,op,&draw,failed_source,
                        direct ? &direct->id : failed_id);
                    conflicting=true;break;
                }
                owner=direct;
            }
            if(conflicting) continue;
            if(depth.full_clear==depth.load.has_value()) {
                rejected(m_depth_diagnostic.first_store_failure,DepthFailure::StoreLoadClear);
                continue;
            }
            if(depth.load && !parent) {
                rejected(m_depth_diagnostic.first_store_failure,DepthFailure::MissingDepthLoadOwner);
                continue;
            }
            // A store with no draws can carry a clear or an identified LOAD.
            // A depth pass with any draws must still prove its camera.
            if(!owner && !((depth.full_clear || neutral_load) && depth.draws.empty())) {
                rejected(m_depth_diagnostic.first_store_failure,
                    DepthFailure::StoreWithoutOwner);
                continue;
            }
            if(m_depth.size()>=256) {m_invalid=true;return;}
            m_depth.push_back({depth.store.operation,depth.store.version,depth.store.image.image,
                depth.store.image.image_generation,owner});
            if(owner && (stock_draw || stock_load) && stock->depth_stores.size()<256)
                stock->depth_stores.push_back(depth.store);
            if(owner) ++m_depth_diagnostic.owned_stores;
            else ++m_depth_diagnostic.neutral_stores;
        }
        for(const auto& full:report.occlusion_full_depth) {
            if(!full.scene_depth || !find(full.scene_depth->source) || !observed(full.handoff) ||
                full.dispatch.queue!=reinterpret_cast<uintptr_t>(s.queue) || full.dispatch.submit!=s.sequence ||
                full.handoff.wait.queue!=s.queue) continue;
            if(m_compute.size()==64) {m_invalid=true;return;}
            m_compute.push_back({full.dispatch,full.scene_depth->source.version,full.handoff});
        }
        for(const auto& ao:report.occlusion) {
            if(!ao.chain || !ao.chain->full.scene_depth) continue;
            const auto owner=find(ao.chain->full.scene_depth->source);
            const auto& to=ao.chain->full.handoff;const auto& back=ao.handoff;
            if(!owner || !observed(back) || !std::any_of(m_compute.begin(),m_compute.end(),[&](const auto& c){
                    return c.dispatch==ao.chain->full.dispatch && c.raw==ao.chain->full.scene_depth->source.version &&
                        same(c.handoff,to);
                }) || ao.dispatch!=ao.chain->filter ||
                to.signal.queue!=s.queue || back.wait.queue!=s.queue || !to.wait.queue ||
                to.wait.queue==s.queue || to.wait.queue!=back.signal.queue ||
                ao.chain->full.scene_depth->source.operation.submit>to.signal.submit ||
                to.wait.submit>ao.chain->full.dispatch.submit || ao.chain->full.dispatch.submit>ao.dispatch.submit ||
                ao.dispatch.submit>back.signal.submit || back.wait.submit>ao.draw.submit ||
                ao.dispatch.queue!=reinterpret_cast<uintptr_t>(to.wait.queue) ||
                ao.draw.queue!=reinterpret_cast<uintptr_t>(s.queue) || ao.draw.submit!=s.sequence) continue;
            if(m_route && (m_route->owner!=*owner || m_route->graphics!=s.queue || m_route->compute!=to.wait.queue)) {
                m_invalid=true;return;
            }
            m_route=Route{*owner,s.queue,to.wait.queue,s.sequence};
            if(stock && stock->carries_depth(ao.chain->full.scene_depth->source))
                note_stock_world(*stock,s,report,ao.draw);
        }
    }
    std::optional<Prediction> finish(VkQueue queue,const PrivateCameraDisplayRoute* display,
        const R::Submission* submission,std::span<const VkSemaphore> waits) noexcept {
        std::optional<Prediction> out;
        if(!m_invalid && m_route && display && submission && queue==m_route->graphics &&
            display->store.queue==reinterpret_cast<uintptr_t>(queue) && display->store.submit>=m_route->submit &&
            private_camera_display_target_ready(*display,*submission,waits)) {
            PrivateNativeRecorder::Target t{1,display->target.generation,queue,display->target.swapchain,
                display->output.extent.width,display->output.extent.height,
                static_cast<uint32_t>(display->output.format),m_route->compute};
            if(t.valid()) out=Prediction{m_route->owner,t};
        }
        reset();return out;
    }
private:
    struct MatrixWriter {
        R::BufferSlice output;
        std::vector<uint32_t> selectors;
        Owner owner;
        std::bitset<512> primary;
        VkQueue queue{};
        uint32_t family{VK_QUEUE_FAMILY_IGNORED};
        uint64_t submission{};
        std::optional<uint64_t> host_epoch;
        bool visible{};
        bool stock_observed{};
        bool checked_stock_pages{};
    };
    static Operation operation(const R::Submission& s,const R::Submission::Execution& e) noexcept {
        return {reinterpret_cast<uintptr_t>(s.queue),s.sequence,reinterpret_cast<uintptr_t>(e.command),
            e.recording->generation,e.event,e.ordinal};
    }
    static void note_stock_submitted(StockWitness& stock,const R::Submission& s) {
        using K=R::Submission::Execution::Kind;
        // Observe execution order even if an unrelated image dependency later rejects this submit.
        for(const auto& e:s.execution_order) {
            if(!e.recording || e.kind!=K::Shader) continue;
            const auto at=e.ordinal;
            if(const auto write=s.original_matrix_writes.find(at);
                write!=s.original_matrix_writes.end() && stock.matches(write->second.viewport)) {
                if(!stock.submitted_upload.submit) stock.submitted_upload=operation(s,e);
                const auto known=std::span(stock.writer_slices).first(stock.writer_slice_count);
                if(stock.writer_slice_count<stock.writer_slices.size() &&
                    std::ranges::find(known,write->second.output)==known.end())
                    stock.writer_slices[stock.writer_slice_count++]=write->second.output;
            }
            if(!stock.submitted_upload.submit) continue;
            if(const auto read=s.original_matrix_reads.find(at);read!=s.original_matrix_reads.end()) {
                ++stock.observed_read_count;
                const auto slices=std::span(stock.writer_slices).first(stock.writer_slice_count);
                if(!stock.first_exact_reader.submit && std::ranges::find(slices,read->second.input)!=slices.end())
                    stock.first_exact_reader=operation(s,e);
            }
        }
        if(!stock.submitted_upload.submit && !stock.rejection && s.original_matrix_rejection) {
            stock.rejection=s.original_matrix_rejection;
            if(s.matrix_input_miss) {
                stock.missing_slot=s.matrix_input_miss->slot;
                stock.input_failure=s.matrix_input_miss->cause;
            }
        }
    }
    static void note_stock_world(StockWitness& stock,const R::Submission& s,const D::Report& report,const Operation& draw) {
        using K=R::Submission::Execution::Kind;
        if(!draw.execution || draw.execution>s.execution_order.size()) return;
        const auto& e=s.execution_order[draw.execution-1];
        if(e.kind!=K::Shader || !e.recording || e.index>=e.recording->calls.size() || !e.draw_bindings_current ||
            operation(s,e)!=draw) return;
        const auto& call=e.recording->calls[e.index];
        const auto scope=call.render_scope ? call.render_scope : e.inherited_scope;
        if(!scope || !scope->single_subpass || scope->subpass) return;
        const auto boundary=[&](const Operation& p,R::RenderPassBoundary::Kind kind) {
            if(!p.execution || p.execution>s.execution_order.size()) return false;
            const auto& r=s.execution_order[p.execution-1];
            if(r.kind!=K::RenderPass || !r.recording || r.index>=r.recording->render_passes.size() || operation(s,r)!=p)
                return false;
            const auto& b=r.recording->render_passes[r.index];
            return b.kind==kind && (kind==R::RenderPassBoundary::Kind::Begin ? b.after : b.before)==scope;
        };
        const D::Report::WorldLoads* matched=nullptr;
        for(const auto& loads:report.world_loads) if(loads.begin.execution<draw.execution && draw.execution<loads.end.execution &&
            boundary(loads.begin,R::RenderPassBoundary::Kind::Begin) && boundary(loads.end,R::RenderPassBoundary::Kind::End)) {
            if(matched) return;
            matched=&loads;
        }
        if(!matched) return;
        for(const auto& a:matched->attachments) if(a.store && a.store->version && a.store->operation==matched->end &&
            a.store->image.subresource.aspectMask==VK_IMAGE_ASPECT_COLOR_BIT &&
            a.store->accesses==VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT) {
            if(stock.world_stores.size()<256 && std::ranges::none_of(stock.world_stores,[&](const auto& store) {
                return StockWitness::same_write(store,*a.store);
            })) stock.world_stores.push_back(*a.store);
        }
        if(!stock.world_stores.empty() && !stock.ao_draw.submit) stock.ao_draw=draw;
    }
    static bool aliases(const R::BufferSlice& out,VkDeviceMemory allocation,uint64_t generation,
        VkDeviceSize start,VkDeviceSize size) {
        return out.allocation==allocation && (generation!=out.allocation_generation || !size ||
            (start<=out.memory_offset ? out.memory_offset-start<size : start-out.memory_offset<out.size));
    }
    static std::optional<MatrixWriter> identify_matrix_writer(const R::Submission::OriginalMatrixWrite& write,
        const NativeCameraPreparation* applied) {
        if(!write.viewport.native || !write.viewport.contents_generation || !write.output.buffer ||
            !write.output.allocation || !write.output.buffer_generation ||
            !write.output.allocation_generation || !write.output.size || write.output.size%256 ||
            write.selectors.empty() || write.selectors.size()>write.output.size/256) return {};
        const auto& native=write.viewport.native;
        const auto& s=write.host_inputs.front();
        if(!native->renderer || !native->producer || !native->owner || !native->owner->source ||
            !native->owner->copy || native->owner->copy!=write.viewport.producer || !s.buffer_generation ||
            !s.allocation_generation || s.size!=native->upload.written_size ||
            !quantic_upload_matches_descriptor(native->upload,reinterpret_cast<uintptr_t>(s.buffer),
                s.offset,0,native->upload.capacity)) return {};
        const auto& table=*native->owner->source;
        const auto& command=native->owner->command;
        if(!command.matches(table.backend,NativeCameraQueue::viewport_opcode) || s.size!=table.bytes.size() ||
            !s.size || s.size%400 || s.size>400*512 || table.members.empty() || table.members.size()>256) return {};
        std::bitset<512> seen, primary;
        NativeCameraOwnership::Snapshot selected;
        for(const auto& member:table.members) {
            if(!member.packet || member.first>=s.size/400 || member.unjittered()>=s.size/400 ||
                seen.test(member.first) || seen.test(member.unjittered()) ||
                !std::equal(member.records.begin(),member.records.end(),table.bytes.begin()+member.first*400)) return {};
            seen.set(member.first);seen.set(member.unjittered());
            const auto& pkt=*member.packet;
            const auto& id=pkt.identity;
            if(id.frontend!=table.frontend || id.allocation!=table.allocation || id.frame_scope!=table.frame_scope ||
                id.backend!=table.backend) return {};
            const auto& prep=pkt.preparation;
            if(member.auxiliary_camera || !prep || !prep->state.display_camera) continue;
            // The stock upload already selected exactly one applied preparation.
            // A second camera can share its table, not its draw lanes. Check
            // every member's range/bytes above, but never certify foreign rows.
            if(applied && prep.get()!=applied) continue;
            const auto& display=*prep->state.display_camera;
            if(!pkt.producer || !pkt.lineage || !id.selection || !id.camera_lifetime || !prep->matches(id,pkt.bytes) ||
                !display.matches(id.frontend,id.camera,id.cpu_frame) || display.component!=prep->state.component ||
                (selected && (selected->preparation!=prep ||
                    !NativeCameraOwnership::same_camera_frame(selected->identity,id)))) return {};
            selected=member.packet;primary.set(member.first);primary.set(member.unjittered());
        }
        if(!selected || (applied && primary.count()!=2)) return {};
        if(const auto first=write.viewport.stock_first;first && (!applied || !s.viewport_pair(*first) ||
            !primary.test(*first) || !primary.test(*first+1))) return {};
        const auto& state=selected->preparation->state;
        return MatrixWriter{write.output,write.selectors,
            {selected->identity,*state.display_camera,state.history_reset_before!=0},primary};
    }

    // A same-queue barrier can cover earlier submissions, but their order
    // alone is not visibility. Keep only bounded stock proof within one present.
    static bool matrix_shader_scope(const R::BarrierCommand& b) noexcept {
        constexpr auto source=VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT|VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
        constexpr auto destination=VK_PIPELINE_STAGE_VERTEX_SHADER_BIT|VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT|
            VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
        return b.declarations_complete && !b.inside_render_pass && !b.flags &&
            (b.source_stages&source) && (b.destination_stages&destination);
    }
    static bool matrix_shader_access(VkAccessFlags source,VkAccessFlags destination) noexcept {
        return (source&(VK_ACCESS_SHADER_WRITE_BIT|VK_ACCESS_MEMORY_WRITE_BIT)) &&
            (destination&(VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_MEMORY_READ_BIT));
    }
    std::map<uint64_t,Owner> ordered_matrix_owners(const R& resources,const R::Submission& s,const D::Report& report,bool trace_matrix,
        StockWitness* stock,bool binding_ranges) {
        std::map<uint64_t,Owner> joined;
        auto& outputs=m_matrix_outputs;
        if(!s.legacy_sync || s.replacement || !s.queue || !s.sequence || s.sequence<=m_matrix_last_submit) {
            outputs={};return joined;
        }
        m_matrix_last_submit=s.sequence;
        for(auto& w:outputs) if(w && (!w->host_epoch || resources.stock_matrix_host_epoch(w->output)!=w->host_epoch)) {
            ++m_depth_diagnostic.host_retirements;w.reset();
        }
        if(s.original_matrix_writes.empty() && std::none_of(outputs.begin(),outputs.end(),[](const auto& w){return bool(w);})) {
            m_depth_diagnostic.read_no_output+=static_cast<uint32_t>(s.original_matrix_reads.size());
            if(!m_depth_diagnostic.first_unjoined_input && !s.original_matrix_reads.empty())
                m_depth_diagnostic.first_unjoined_input=s.original_matrix_reads.begin()->second.input;
            return joined;
        }
        using K=R::Submission::Execution::Kind;
        const auto invalidate=[&](VkDeviceMemory memory,uint64_t generation,VkDeviceSize start,VkDeviceSize bytes) {
            for(auto& w:outputs) if(w && (!memory || aliases(w->output,memory,generation,start,bytes))) {
                ++m_depth_diagnostic.invalidated_outputs;w.reset();
            }
        };
        struct WriteRange {const R::ImageSlice* image;uint64_t ordinal;};
        std::multimap<VkDeviceMemory,WriteRange> writes;
        bool unknown_image_memory=false;
        const auto track=[&](const auto& entries) {
            for(const auto& v:entries) {
                if(v.image.allocation) writes.emplace(v.image.allocation,WriteRange{&v.image,v.operation.execution});
                else if(v.image.image && !v.image.swapchain) unknown_image_memory=true;
            }
        };
        if(!binding_ranges) {track(report.writes);track(report.unknown);}
        if(unknown_image_memory) {++m_depth_diagnostic.unknown_ranges;outputs={};return joined;}
        const auto may_overlap=[&](const R::BufferSlice& b,uint64_t until,bool image_only) {
            if(!b.allocation) return bool(b.buffer);
            if(binding_ranges) return !resources.stock_excludes_image_aliases(b);
            const auto [begin,end]=writes.equal_range(b.allocation);
            return std::any_of(begin,end,[&](const auto& v) {
                const auto& i=*v.second.image;
                return (!image_only || i.image) && (!v.second.ordinal || v.second.ordinal<=until) &&
                    aliases(b,i.allocation,i.allocation_generation,i.memory_offset,i.memory_size);
            });
        };
        const auto stable_inputs=[&](const auto& in,uint64_t at) {
            return in.front().buffer && std::none_of(in.begin(),in.end(),[&](const auto& b) {
                return may_overlap(b,at,false);
            });
        };
        const auto last=s.execution_order.size();
        const auto valid_ordinals=[last](const auto& entries) {
            return entries.empty() || (entries.begin()->first && entries.rbegin()->first<=last);
        };
        if(!valid_ordinals(s.original_matrix_writes) || !valid_ordinals(s.original_matrix_reads)) {outputs={};return {};}
        // For a stock lane mask the host epoch check above retires the witness
        // on any new image binding. Destroying an image cannot grow the proof.
        for(auto& w:outputs) if(w && !(binding_ranges && w->checked_stock_pages) && may_overlap(w->output,last,true)) w.reset();
        const auto bad_execution=[&]() -> std::map<uint64_t,Owner> {outputs={};return {};};
        auto& trace=m_depth_diagnostic.matrix_sync;
        const auto tracing=[&] {return trace_matrix && trace.writer_submit && !trace.reader_submit && trace.queue==s.queue;};
        size_t next_trace_batch{};
        const auto trace_batches_until=[&](size_t end) {
            end=(std::min)(end,s.batches.size());
            for(;next_trace_batch<end;++next_trace_batch) {
                const auto& batch=s.batches[next_trace_batch];
                trace.semaphore_waits+=static_cast<uint32_t>(batch.waits.size());
                trace.tracked_waits+=static_cast<uint32_t>(batch.binary_waits.size());
                for(size_t i{};i<batch.waits.size() && i<batch.wait_stages.size();++i) {
                    DepthDiagnostic::MatrixSync::Entry entry{"semaphore-wait",s.sequence,0,0,batch.wait_stages[i]};
                    entry.object=reinterpret_cast<uintptr_t>(batch.waits[i]);
                    const auto matched=std::find_if(batch.binary_waits.begin(),batch.binary_waits.end(),[&](const auto& x) {
                        return x.semaphore==batch.waits[i];
                    });
                    if(matched!=batch.binary_waits.end()) entry.signal_submit=matched->signal.submit;
                    trace.note(entry);
                }
            }
        };
        if(tracing() && s.fence) ++trace.fence_submissions;
        const auto trace_barrier=[&](const R::BarrierCommand& b,const auto& e,bool event,VkEvent event_handle={}) {
            if(!tracing()) return;
            if(event) ++trace.event_waits;
            else ++trace.barriers;
            trace.global_barriers+=static_cast<uint32_t>(b.memory.size());
            const auto entry=[&](const char* kind,VkAccessFlags src,VkAccessFlags dst,VkBuffer buffer={},
                VkDeviceSize offset=0,VkDeviceSize size=0) {
                trace.note({kind,s.sequence,e.ordinal,b.source_stages,b.destination_stages,src,dst,buffer,offset,size,
                    static_cast<uint32_t>(b.memory.size()),static_cast<uint32_t>(b.buffers.size()),
                    static_cast<uint32_t>(b.images.size()),b.declarations_complete,b.inside_render_pass || bool(e.inherited_scope),
                    reinterpret_cast<uintptr_t>(event_handle)});
            };
            for(const auto& m:b.memory) entry(event ? "event-memory" : "memory",m.srcAccessMask,m.dstAccessMask);
            for(const auto& v:b.buffers) {
                const auto& d=v.declaration;
                if(d.buffer==trace.output) {
                    ++trace.matrix_buffer_barriers;
                    entry(event ? "event-matrix-buffer" : "matrix-buffer",d.srcAccessMask,d.dstAccessMask,d.buffer,d.offset,d.size);
                }
            }
            if(b.memory.empty() && (event || matrix_shader_scope(b))) {
                if(b.buffers.empty()) entry(event ? "event-no-buffer-scope" : "no-buffer-scope",0,0);
                else {
                    const auto& d=b.buffers.front().declaration;
                    entry(event ? "event-buffer-scope" : "buffer-scope",d.srcAccessMask,d.dstAccessMask,d.buffer,d.offset,d.size);
                }
            }
        };
        for(uint64_t at=1;at<=last;++at) {
            const auto& e=s.execution_order[at-1];
            if(!e.recording || e.ordinal!=at) return bad_execution();
            if(tracing() && next_trace_batch<=e.batch) trace_batches_until(size_t(e.batch)+1);
            if(e.kind==K::Shader) {
                if(e.index>=e.recording->calls.size()) return bad_execution();
                const auto& call=e.recording->calls[e.index];
                if(call.order!=e.event) return bad_execution();
                if(!call.potential_work) continue;
                if(call.skinning_writer) {
                    const auto footprint=s.submitted_skinning_stores.find(at);
                    if(footprint==s.submitted_skinning_stores.end()) invalidate({},0,0,0);
                    else for(const auto& b:footprint->second) invalidate(b.allocation,b.allocation_generation,b.memory_offset,b.size);
                } else if(!call.attachment_writes_only) {
                    if(!call.access_reflected || !call.buffer_bindings_complete) invalidate({},0,0,0);
                    else for(const auto& b:call.buffers) if(!b.read_only)
                        invalidate(b.update_after_bind ? VK_NULL_HANDLE : b.allocation,b.allocation_generation,b.allocation_offset,b.range);
                }
                if(const auto w=s.original_matrix_writes.find(at);w!=s.original_matrix_writes.end()) {
                    if(!m_depth_diagnostic.first_writer_output) m_depth_diagnostic.first_writer_output=w->second.output;
                    const bool observed=stock && stock->matches(w->second.viewport);
                    const auto* applied=observed && binding_ranges ? stock->preparation.get() : nullptr;
                    const auto& output=w->second.output;
                    // The pinned B44 producer and B24 vertex fetch use the same
                    // 256-byte stride. Keep the full binding for identity, barrier
                    // coverage and clobber checks, but prove only whole safe lanes.
                    const auto stable_writer=[&] {
                        const auto first=w->second.viewport.stock_first;
                        if(!first) return stable_inputs(w->second.host_inputs,at);
                        if(!applied) return false;
                        auto inputs=w->second.host_inputs;
                        const auto pair=inputs.front().viewport_pair(*first);
                        if(!pair) return false;
                        inputs.front()=*pair;
                        return stable_inputs(inputs,at);
                    };
                    const char* reason=!call.original_matrix_writer || e.inherited_scope ? "writer-scope" :
                        !stable_writer() ? "writer-input-alias" :
                        (!applied && may_overlap(output,last,true)) ? "writer-output-alias" : nullptr;
                    auto candidate=reason ? std::nullopt : identify_matrix_writer(w->second,applied);
                    if(candidate && applied) {
                        if(!resources.filter_stock_matrix_pages(output,candidate->selectors,stock->writer_conflict)) {
                            candidate.reset();
                            reason="writer-output-alias";
                        } else {
                            candidate->checked_stock_pages=true;
                        }
                    }
                    if(candidate) {
                        auto slot=std::find_if(outputs.begin(),outputs.end(),[](const auto& v){return !v;});
                        if(slot==outputs.end()) slot=std::min_element(outputs.begin(),outputs.end(),[](const auto& a,const auto& b) {
                            return a->submission<b->submission;
                        });
                        candidate->queue=s.queue;candidate->family=s.family;candidate->submission=s.sequence;
                        candidate->host_epoch=resources.stock_matrix_host_epoch(candidate->output);
                        candidate->stock_observed=observed;
                        if(candidate->stock_observed && !stock->validated_writer.submit)
                            stock->validated_writer=operation(s,e);
                        if(trace_matrix && !trace.writer_submit && (!stock || candidate->stock_observed)) {
                            trace.queue=s.queue;trace.family=s.family;trace.writer_submit=s.sequence;
                            trace.writer_execution=at;trace.writer_batch=e.batch;trace.output=candidate->output.buffer;
                            // A wait in the writer's own batch precedes the write.
                            next_trace_batch=size_t(e.batch)+1;
                            if(s.fence) ++trace.fence_submissions;
                        }
                        *slot=std::move(candidate);
                        ++m_depth_diagnostic.writer_owners;
                    } else {
                        if(observed && !stock->validated_writer.submit) {
                            stock->rejection=reason ? reason : "writer-viewport-table";
                            stock->input_failure=nullptr;
                        }
                        ++m_depth_diagnostic.writer_rejected;
                    }
                }
                if(const auto r=s.original_matrix_reads.find(at);r!=s.original_matrix_reads.end() &&
                    call.original_matrix_reader && !r->second.lanes.empty()) {
                    if(!stable_inputs(r->second.host_inputs,at)) {++m_depth_diagnostic.read_unstable;continue;}
                    bool matching_output=false, matching_visibility=false;
                    for(const auto& w:outputs) if(w && w->queue==s.queue && w->family==s.family &&
                        w->output==r->second.input && (w->submission==s.sequence ||
                            (s.family!=VK_QUEUE_FAMILY_IGNORED && w->host_epoch))) {
                        matching_output=true;
                        if(tracing() && w->submission==trace.writer_submit) {
                            trace.reader_submit=s.sequence;trace.reader_execution=at;trace.reader_batch=e.batch;
                            const auto& scope=call.render_scope ? call.render_scope : e.inherited_scope;
                            if(scope) for(const auto& d:scope->dependencies)
                                if(d.srcSubpass==VK_SUBPASS_EXTERNAL && d.dstSubpass==scope->subpass) {
                                    ++trace.external_subpass_dependencies;
                                    DepthDiagnostic::MatrixSync::Entry entry{"external-subpass",s.sequence,at,
                                        d.srcStageMask,d.dstStageMask,d.srcAccessMask,d.dstAccessMask};
                                    entry.flags=d.dependencyFlags;trace.note(entry);
                                }
                        }
                        if(!w->visible) continue;
                        matching_visibility=true;
                        if(!std::all_of(r->second.lanes.begin(),r->second.lanes.end(),[&](uint32_t lane) {
                            return lane<w->selectors.size() && w->selectors[lane]<w->primary.size() &&
                                w->primary.test(w->selectors[lane]);
                        })) continue;
                        if(joined.emplace(at,w->owner).second) {
                            if(w->submission!=s.sequence) ++m_depth_diagnostic.cross_submit_joins;
                            if(stock && w->stock_observed) {
                                stock->synchronized_draws.push_back(at);
                                if(!stock->matrix_draw.submit) stock->matrix_draw=operation(s,e);
                                if(call.atlas_schedule && !stock->atlas_reader.submit) {
                                    stock->atlas_reader=operation(s,e);
                                    stock->atlas_schedule=call.atlas_schedule;
                                }
                            }
                        }
                    }
                    if(!joined.contains(at)) {
                        if(!m_depth_diagnostic.first_unjoined_input) m_depth_diagnostic.first_unjoined_input=r->second.input;
                        if(!matching_output) ++m_depth_diagnostic.read_no_output;
                        else if(!matching_visibility) ++m_depth_diagnostic.read_no_visibility;
                        else ++m_depth_diagnostic.read_unowned_lanes;
                    }
                }
            } else if(e.kind==K::BufferWrite) {
                if(e.index>=e.recording->buffer_writes.size()) return bad_execution();
                const auto& b=e.recording->buffer_writes[e.index];
                if(b.order!=e.event) return bad_execution();
                if(!b.resource) invalidate({},0,0,0);
                else invalidate(b.resource->allocation,b.resource->allocation_generation,b.resource->memory_offset,b.resource->size);
            } else if(e.kind==K::Barrier) {
                if(e.index>=e.recording->barriers.size()) return bad_execution();
                const auto& b=e.recording->barriers[e.index];
                if(b.order!=e.event) return bad_execution();
                trace_barrier(b,e,false);
                if(!b.declarations_complete) {invalidate({},0,0,0);continue;}
                for(const auto& v:b.buffers) if(v.resource &&
                    (v.declaration.srcQueueFamilyIndex!=VK_QUEUE_FAMILY_IGNORED || v.declaration.dstQueueFamilyIndex!=VK_QUEUE_FAMILY_IGNORED))
                    invalidate(v.resource->allocation,v.resource->allocation_generation,v.resource->memory_offset,v.resource->size);
                if(e.inherited_scope || !matrix_shader_scope(b)) continue;
                const bool global=std::any_of(b.memory.begin(),b.memory.end(),[](const auto& m) {
                    return m.sType==VK_STRUCTURE_TYPE_MEMORY_BARRIER && !m.pNext && matrix_shader_access(m.srcAccessMask,m.dstAccessMask);
                });
                for(auto& w:outputs) if(w && !w->visible && w->queue==s.queue && w->family==s.family) {
                    const auto& out=w->output;
                    w->visible=global || std::any_of(b.buffers.begin(),b.buffers.end(),[&](const auto& v) {
                        const auto& d=v.declaration;
                        if(!v.resource || d.sType!=VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER || d.pNext ||
                            d.buffer!=out.buffer || d.srcQueueFamilyIndex!=VK_QUEUE_FAMILY_IGNORED ||
                            d.dstQueueFamilyIndex!=VK_QUEUE_FAMILY_IGNORED || !matrix_shader_access(d.srcAccessMask,d.dstAccessMask)) return false;
                        const auto& range=*v.resource;
                        return d.offset==range.offset && (d.size==VK_WHOLE_SIZE || d.size==range.size) &&
                            range.buffer==out.buffer && range.buffer_generation==out.buffer_generation &&
                            range.allocation==out.allocation && range.allocation_generation==out.allocation_generation &&
                            range.memory_offset<=out.memory_offset && out.memory_offset-range.memory_offset<=range.size &&
                            out.size<=range.size-(out.memory_offset-range.memory_offset);
                    });
                    if(w->visible) ++m_depth_diagnostic.visible_outputs;
                }
            } else if(e.kind==K::ImageMutation) {
                if(e.index>=e.recording->image_mutations.size()) return bad_execution();
                const auto& mutation=e.recording->image_mutations[e.index];
                if(tracing() && mutation.kind==R::ImageMutation::Kind::EventSet) {
                    ++trace.event_sets;
                    DepthDiagnostic::MatrixSync::Entry entry{"event-set",s.sequence,e.ordinal,mutation.event_stages};
                    entry.object=reinterpret_cast<uintptr_t>(mutation.event);trace.note(entry);
                }
                if(const auto& wait=mutation.event_dependency) {
                    trace_barrier(*wait,e,true,mutation.event);
                    if(!wait->declarations_complete) {outputs={};continue;}
                    // An event wait never grants our pipeline-barrier proof.
                    for(const auto& v:wait->buffers) if(!v.resource ||
                        v.declaration.srcQueueFamilyIndex!=VK_QUEUE_FAMILY_IGNORED ||
                        v.declaration.dstQueueFamilyIndex!=VK_QUEUE_FAMILY_IGNORED) {
                        if(!v.resource) invalidate({},0,0,0);
                        else invalidate(v.resource->allocation,v.resource->allocation_generation,v.resource->memory_offset,v.resource->size);
                    }
                }
            }
        }
        if(tracing()) trace_batches_until(s.batches.size());
        for(auto& w:outputs) if(w && w->submission==s.sequence && !w->host_epoch) {
            ++m_depth_diagnostic.host_retirements;w.reset();
        }
        return joined;
    }

    void record_rejection(const R::Submission& submit,const D::Report& report) noexcept {
        if (m_submit_rejections.count==m_submit_rejections.causes.size()) return;
        SubmitRejection cause;
        const bool same_submit=report.submission==submit.sequence;
        cause.reason=!same_submit ? "dependency-report-submit-mismatch" : report.failure ? report.failure :
            submit.result!=VK_SUCCESS ? "submit-failed" : !submit.recordings_current ? "incomplete-command-recordings" :
            "unclassified-dependency";
        cause.submit=submit.sequence;cause.queue=submit.queue;
        cause.execution=same_submit ? report.failure_execution : 0;
        using Kind=R::Submission::Execution::Kind;
        if (cause.execution && cause.execution<=submit.execution_order.size()) {
            const auto& e=submit.execution_order[cause.execution-1];
            if (e.recording && e.ordinal==cause.execution) {
                cause.event=e.event;cause.kind=static_cast<uint32_t>(e.kind);
                if (e.kind==Kind::Shader && e.index<e.recording->calls.size()) {
                    const auto& draw=e.recording->calls[e.index];
                    cause.pipeline_generation=draw.pipeline_generation;
                    if(std::string_view(cause.reason)=="incomplete-shader-images") {
                        const auto& reject=draw.image_rejection;
                        cause.detail=reject.reason;cause.set=reject.set;cause.binding=reject.binding;cause.element=reject.element;
                        cause.stages=reject.stages;cause.shader_digest_prefix=reject.shader_digest_prefix;
                        cause.view=reject.view;cause.image=reject.image;
                        cause.view_generation=reject.view_generation;cause.image_generation=reject.image_generation;
                    } else if(const auto& reject=draw.buffer_rejection;reject.reason &&
                        std::string_view(cause.reason)=="incomplete-shader-buffers") {
                        cause.detail=reject.reason;cause.set=reject.set;cause.binding=reject.binding;cause.element=reject.element;
                        cause.stages=reject.stages;cause.shader_digest_prefix=reject.shader_digest_prefix;
                        cause.requested_set=reject.requested_set;cause.expected_layout=reject.expected_layout;
                    }
                }
                const R::BarrierCommand* barrier{};
                if (e.kind==Kind::Barrier && e.index<e.recording->barriers.size()) barrier=&e.recording->barriers[e.index];
                if (e.kind==Kind::ImageMutation && e.index<e.recording->image_mutations.size())
                    barrier=e.recording->image_mutations[e.index].event_dependency.get();
                if (barrier && barrier->rejection.reason) {
                    const auto& reject=barrier->rejection;
                    cause.detail=reject.reason;
                    if (reject.kind==R::BarrierCommand::Rejection::Kind::Image && reject.index<barrier->images.size()) {
                        const auto& d=barrier->images[reject.index].declaration;
                        cause.image=d.image;cause.old_layout=d.oldLayout;cause.new_layout=d.newLayout;
                    }
                }
            }
        }
        const auto end=m_submit_rejections.causes.begin()+m_submit_rejections.count;
        if(std::none_of(m_submit_rejections.causes.begin(),end,[&](const auto& b){return cause.same_cause(b);}))
            m_submit_rejections.causes[m_submit_rejections.count++]=cause;
    }
    static bool same(const D::BinaryWait& a,const D::BinaryWait& b) noexcept {
        return a.semaphore && a.generation && a.semaphore==b.semaphore && a.generation==b.generation &&
            a.wait==b.wait && a.signal==b.signal;
    }
    bool observed(const D::BinaryWait& edge) const noexcept {
        return std::any_of(m_edges.begin(),m_edges.end(),[&](const auto& e){return same(e,edge);});
    }
    struct Compute {Operation dispatch;uint64_t raw;D::BinaryWait handoff;};
    std::vector<Compute> m_compute;
    std::vector<D::BinaryWait> m_edges;
    struct Depth {Operation op;uint64_t version;VkImage image;uint64_t generation;std::optional<Owner> owner;};
    struct Route {Owner owner;VkQueue graphics,compute;uint64_t submit;};
    const Depth* find_depth(const D::Write& w) const noexcept {
        for(const auto& d:m_depth) if(w.version && d.version==w.version && d.op==w.operation &&
            d.image==w.image.image && d.generation==w.image.image_generation) return &d;
        return nullptr;
    }
    std::optional<Owner> find(const D::Write& w) const noexcept {
        const auto* d=find_depth(w);
        return d ? d->owner : std::nullopt;
    }
    std::vector<Depth> m_depth;
    std::array<std::optional<MatrixWriter>,8> m_matrix_outputs;
    uint64_t m_matrix_last_submit{};
    std::optional<Route> m_route;
    bool m_invalid{};
    SubmitRejections m_submit_rejections;
    DepthDiagnostic m_depth_diagnostic;
};
}
