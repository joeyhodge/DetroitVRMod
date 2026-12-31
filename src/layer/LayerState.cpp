#include "layer/LayerState.hpp"

#include "common/Log.hpp"
#include "runtime/StockPreferencesFile.hpp"
#include "runtime/StockDisplayLaunch.hpp"
#ifdef DETROITVR_PROFILE
#include "common/StockProfile.hpp"
#include <cstdio>
#endif
#include "engine/PrivateNativeCameraObserver.hpp"
#include "engine/PrivateSceneZoneScope.hpp"

#include <Windows.h>
#include <Xinput.h>
#include <algorithm>
#include <bit>
#include <cstring>
#include <fstream>
#include <set>
#include <sstream>
#include <string_view>

namespace detroitvr {
namespace {
thread_local bool openxr_startup_thread{};

// Only format the bounded trace on a sampled display failure. A missing
// offscreen scope and a missing WSI transition require different fixes.
void describe_stock_endpoint(std::ostream& line,const PrivateCameraResources::Submission& submit,
                             const PrivateCameraResources::Submission::Acquisition& target) {
    using R=PrivateCameraResources;
    using K=R::Submission::Execution::Kind;
    line<<" ticket="<<std::ranges::count(submit.acquisitions,target)<<" index="<<target.index<<" trace=";
    for(const auto& e:submit.execution_order) {
        if(!e.recording || e.ordinal>32) break;
        const auto& r=*e.recording;
        line<<e.ordinal<<'.'<<int(e.kind);
        if(e.kind==K::RenderPass && e.index<r.render_passes.size()) {
            const auto& b=r.render_passes[e.index];
            const auto& scope=b.after ? b.after : b.before;
            line<<(b.after ? 'B' : 'E');
            if(!scope) {
                line<<'?';
                for(const auto& child:r.executions) if(child.inheritance_failure) {
                    line<<child.inheritance_failure;
                    break;
                }
            } else {
                line<<scope->attachments.size();
                for(const auto& a:scope->attachments) if(a.image.image==target.image)
                    line<<"w"<<a.image.swapchain_index<<':'<<a.description.storeOp<<':'<<a.description.finalLayout
                        <<':'<<scope->area.extent.width<<'x'<<scope->area.extent.height;
            }
        } else if(e.kind==K::Barrier && e.index<r.barriers.size()) {
            const auto& b=r.barriers[e.index];
            if(!b.declarations_complete) line<<'?';
            for(const auto& i:b.images) if(i.declaration.image==target.image)
                line<<"w"<<bool(i.resource)<<':'<<i.declaration.oldLayout<<'>'<<i.declaration.newLayout;
        } else if(e.kind==K::ImageMutation && e.index<r.image_mutations.size()) {
            const auto& m=r.image_mutations[e.index];
            line<<':'<<int(m.kind)<<':'<<m.resources_complete;
        }
        line<<',';
    }
}

void log_openxr_startup(log::Level level, std::string_view text) noexcept try {
    log::write(level, text);
} catch (...) {}

bool stock_probe_chord_down() noexcept {
    DWORD foreground_pid{};
    if(const auto hwnd=GetForegroundWindow()) GetWindowThreadProcessId(hwnd,&foreground_pid);
    const auto down=[](int key) {return (GetAsyncKeyState(key)&0x8000)!=0;};
    return foreground_pid==GetCurrentProcessId() && down(VK_CONTROL) && down(VK_MENU) && down(VK_F10);
}

void log_native_submit_rejection(uint64_t acquisition,const PrivateNativeRouteEvidence::SubmitRejection& r,
    const PrivateCameraResources& resources) noexcept try {
    std::ostringstream detail;
    detail<<"Native AFR world-candidate submit rejection: acquire="<<acquisition
        <<" reason="<<r.reason<<" queue="<<r.queue<<" submit="<<r.submit
        <<" execution="<<r.execution<<" event="<<r.event<<" kind="<<r.kind;
    if(r.detail) detail<<" detail="<<r.detail;
    if(r.pipeline_generation) detail<<" pipeline_generation="<<r.pipeline_generation;
    if(r.set!=UINT32_MAX) detail<<" set="<<r.set<<" binding="<<r.binding;
    if(r.element!=UINT32_MAX) detail<<" element="<<r.element;
    if(r.stages) detail<<" shader_stages=0x"<<std::hex<<r.stages<<std::dec;
    if(r.shader_digest_prefix) detail<<" spirv_sha256_prefix="<<std::hex<<r.shader_digest_prefix<<std::dec;
    if(r.view) detail<<" image_view="<<r.view;
    if(r.image) detail<<" image="<<r.image;
    if(r.old_layout || r.new_layout) detail<<" old_layout="<<r.old_layout<<" new_layout="<<r.new_layout;
    detail<<resources.image_rejection_inventory(r.image,r.view,r.image_generation,r.view_generation);
    detail<<resources.descriptor_rejection_inventory(r.requested_set,r.expected_layout);
    log::write(log::Level::Info,detail.str());
} catch (...) {}

void log_native_depth_join(uint64_t acquisition,const PrivatePresentedColor& color,
    const PrivateNativeRouteEvidence::DepthDiagnostic& d) noexcept try {
    std::ostringstream out;
    out<<"Native AFR display/depth observation (not an eye receipt): acquire="<<acquisition
        <<" display_image="<<color.image.image<<" display_image_generation="<<color.image.image_generation
        <<" display_store="<<color.store.submit<<':'<<color.store.execution
        <<" display_ready="<<color.layout_ready.submit<<':'<<color.layout_ready.execution
        <<" depth_stores="<<d.reported_stores<<" direct_pass_draws="<<d.direct_draws
        <<" indexed_depth_draws="<<d.indexed_draws<<" stock_matrix_writes="<<d.indexed_writes
        <<" stock_matrix_reads="<<d.indexed_reads<<" stock_matrix_joins="<<d.indexed_joins
        <<" stock_matrix_cross_submit="<<d.cross_submit_joins
        <<" writer_owner="<<d.writer_owners<<" writer_rejected="<<d.writer_rejected
        <<" matrix_unknown_ranges="<<d.unknown_ranges<<" matrix_invalidated="<<d.invalidated_outputs
        <<" matrix_host_retirements="<<d.host_retirements
        <<" matrix_visible="<<d.visible_outputs<<" read_no_output="<<d.read_no_output
        <<" read_no_visibility="<<d.read_no_visibility<<" read_unowned_lanes="<<d.read_unowned_lanes
        <<" read_unstable="<<d.read_unstable
        <<" camera_owned_stores="<<d.owned_stores<<" neutral_depth_stores="<<d.neutral_stores
        <<" missing_submits="<<d.missing_submits;
    const auto matrix_slice=[&](const char* label,const auto& slice) {
        if(slice) out<<' '<<label<<'='<<slice->buffer<<':'<<slice->buffer_generation
            <<':'<<slice->allocation_generation<<':'<<slice->offset<<':'<<slice->size;
    };
    matrix_slice("first_matrix_output",d.first_writer_output);
    matrix_slice("first_unjoined_input",d.first_unjoined_input);
    const auto& join=d.first_draw_failure ? d.first_draw_failure : d.first_store_failure;
    if(join) {
        const auto& j=*join;
        out<<" failure="<<PrivateNativeRouteEvidence::depth_failure_name(j.reason)
            <<" depth_image="<<j.image<<" depth_image_generation="<<j.image_generation
            <<" depth_version="<<j.version<<" depth_store="<<j.store.submit<<':'<<j.store.execution
            <<" draw="<<j.draw.submit<<':'<<j.draw.execution<<" draw_event="<<j.draw.event
            <<" draw_command="<<j.draw.command<<" draw_recording="<<j.draw.recording
            <<" pipeline_generation="<<j.pipeline_generation;
        if(j.set || j.buffer)
            out<<" set2="<<j.set<<" set_generation="<<j.descriptor_generation
                <<" pass_buffer="<<j.buffer<<" pass_buffer_generation="<<j.buffer_generation
                <<" allocation_generation="<<j.allocation_generation<<" pass_offset="<<j.offset<<" pass_range="<<j.range;
        if(j.cpu_frame!=UINT32_MAX)
            out<<" cpu_frame="<<j.cpu_frame<<" frame_scope="<<j.frame_scope<<" camera_lifetime="<<j.camera_lifetime;
    }
    log::write(log::Level::Info,out.str());
} catch (...) {}

void log_stock_matrix_sync(uint64_t acquisition,const PrivateNativeRouteEvidence::DepthDiagnostic& d) noexcept try {
    const auto& sync=d.matrix_sync;
    if(sync.writer_submit && (sync.reader_submit || !d.indexed_joins)) {
        std::ostringstream line;
        line<<"Stock matrix GPU dependency trace: acquire="<<acquisition<<" queue="<<sync.queue<<" family="<<sync.family
            <<" output="<<sync.output<<" writer="<<sync.writer_submit<<':'<<sync.writer_batch<<':'<<sync.writer_execution
            <<" reader="<<sync.reader_submit<<':'<<sync.reader_batch<<':'<<sync.reader_execution
            <<" barriers="<<sync.barriers<<" global_memory="<<sync.global_barriers
            <<" matrix_buffer="<<sync.matrix_buffer_barriers<<" gpu_event_sets="<<sync.event_sets
            <<" gpu_event_waits="<<sync.event_waits<<" semaphore_waits="<<sync.semaphore_waits
            <<" tracked_waits="<<sync.tracked_waits<<" fences="<<sync.fence_submissions
            <<" external_subpass_dependencies="<<sync.external_subpass_dependencies;
        for(size_t i{};i<sync.count;++i) {
            const auto& item=sync.evidence[i];
            line<<" ["<<item.kind<<' '<<item.submit<<':'<<item.execution
                <<" stages=0x"<<std::hex<<item.source<<":0x"<<item.destination
                <<" accesses=0x"<<item.writes<<":0x"<<item.reads<<std::dec
                <<" counts="<<item.memory_count<<':'<<item.buffer_count<<':'<<item.image_count
                <<" complete="<<item.complete<<" render_scope="<<item.in_render_scope;
            if(item.buffer) line<<" buffer="<<item.buffer<<'+'<<item.offset<<':'<<item.size;
            if(item.object) line<<" handle=0x"<<std::hex<<item.object<<std::dec;
            if(item.signal_submit) line<<" signal_submit="<<item.signal_submit;
            if(item.flags) line<<" flags=0x"<<std::hex<<item.flags<<std::dec;
            line<<']';
        }
        log::write(log::Level::Info,line.str());
    }
} catch (...) {}

bool viewport_trace_enabled() noexcept {
    static const bool enabled=[] {
        wchar_t flag[2]{};
        return GetEnvironmentVariableW(L"DETROITVR_VIEWPORT_TRACE",flag,2)==1 && flag[0]==L'1';
    }();
    return enabled;
}

bool alpha_history_enabled() noexcept {
    static const bool enabled=[] {
        wchar_t flag[2]{};
        return GetEnvironmentVariableW(L"DETROITVR_TEST_ALPHA_HISTORY",flag,2)==1 && flag[0]==L'1';
    }();
    return enabled;
}

void trace_alpha_history(const PrivateCameraImageDependencies::Report& report) {
    if(!alpha_history_enabled() || !report.depth_alpha_visibility_miss) return;
    const auto& miss=*report.depth_alpha_visibility_miss;
    static std::set<std::pair<VkImage,uint64_t>> seen; // Called under the resource lock.
    if(seen.size()>=128 || !seen.emplace(miss.image,miss.image_generation).second) return;
    std::ostringstream line;
    line<<"Alpha texture submit history (observation, not GPU completion): image="<<miss.image<<':'
        <<miss.image_generation<<" allocation="<<miss.allocation<<':'<<miss.allocation_generation
        <<':'<<miss.allocation_offset<<':'<<miss.allocation_size<<" element="<<miss.element<<" mip="<<miss.mip<<" reason="<<miss.reason
        <<" history="<<miss.trace_count<<" exhausted="<<miss.trace_capacity_exhausted
        <<" last_global_clear="<<(miss.last_ledger_clear_reason ? miss.last_ledger_clear_reason : "none")
        <<':'<<miss.last_ledger_clear.submit<<':'<<miss.last_ledger_clear.execution;
    for(uint32_t n{};n<miss.trace_count;++n) {
        const auto& e=miss.trace[n];
        line<<" ["<<e.action<<" submit="<<e.operation.submit<<':'<<e.operation.execution
            <<" queue=0x"<<std::hex<<e.operation.queue<<std::dec<<" family="<<e.family
            <<" command=0x"<<std::hex<<e.operation.command<<std::dec<<':'<<e.operation.recording
            <<" fence="<<e.fence
            <<" allocation="<<e.allocation<<':'<<e.allocation_generation<<" source=0x"<<std::hex<<e.source
            <<std::dec<<':'<<e.source_generation<<" layout="<<e.old_layout<<':'<<e.new_layout
            <<" mips="<<e.mip<<':'<<e.levels<<" complete="<<e.complete;
        if(e.following_action) line<<" next="<<e.following_action<<":0x"<<std::hex<<e.following_resource<<std::dec;
        line<<']';
    }
    log::write(log::Level::Info,line.str());
}

void trace_depth_store(const PrivateCameraResources::Submission& submit,
    const PrivateCameraImageDependencies::Report& report,PrivateNativeRouteEvidence::StockWitness* stock=nullptr) {
    using R=PrivateCameraResources;
    using K=R::Submission::Execution::Kind;
    if(submit.original_matrix_reads.empty() || submit.replacement) return;
    // Find a stock matrix consumer in the full-size depth pass. An older
    // menu/depth-map probe must not consume the hallway's diagnostic slot.
    std::array<const R::RenderPassScope*,8> examined{};
    size_t count{};
    for(const auto& [ordinal,read]:submit.original_matrix_reads) {
        if(stock && (stock->depth_pass_traces>=4 ||
            !std::ranges::binary_search(stock->synchronized_draws,ordinal))) continue;
        if(read.input.size<256*128 || !ordinal || ordinal>submit.execution_order.size()) continue;
        const auto& draw=submit.execution_order[ordinal-1];
        if(draw.kind!=K::Shader || !draw.recording || draw.index>=draw.recording->calls.size()) continue;
        const auto& call=draw.recording->calls[draw.index];
        const auto& scope=call.render_scope ? call.render_scope : draw.inherited_scope;
        if(!scope || scope->area.extent.width<1280 || scope->area.extent.height<720) continue;
        const auto a=std::find_if(scope->attachments.begin(),scope->attachments.end(),[](const auto& v) {
            return (v.roles&R::DepthStencil)!=0;
        });
        if(a==scope->attachments.end()) continue;
        if(std::find(examined.begin(),examined.begin()+count,scope.get())!=examined.begin()+count) continue;
        if(count==examined.size()) break;
        examined[count++]=scope.get();
        const auto stored=std::ranges::find_if(report.scene_depth_stores,[&](const auto& store) {
            return std::ranges::any_of(store.draws,[&](const auto& op){return op.execution==ordinal;});
        });
        const R::Submission::Execution* begin{};
        const R::Submission::Execution* end{};
        const R::RecordedCameraCommand* incomplete{};
        const R::ShaderImageAccess* first_alpha{};
        const R::MaterialUploadWord* first_upload{};
        struct Gap { uint64_t ordinal{}; const R::RecordedCameraCommand* call{}; };
        std::array<Gap,12> gaps{};
        size_t gap_count{};
        uint64_t incomplete_exec{};
        unsigned readers{}, others{}, unresolved{}, depth_aliases{}, alpha_snapshots{}, alpha_visible{};
        size_t alpha_uploads{}, alpha_native_uploads{};
        for(const auto& e:submit.execution_order) {
            if(!e.recording) continue;
            if(e.kind==K::RenderPass && e.index<e.recording->render_passes.size()) {
                const auto& pass=e.recording->render_passes[e.index];
                if(e.ordinal<ordinal && pass.kind==R::RenderPassBoundary::Kind::Begin && pass.after==scope) {
                    begin=&e;readers=others=unresolved=depth_aliases=0;incomplete=nullptr;incomplete_exec=0;
                    alpha_snapshots=alpha_visible=0;
                    alpha_uploads=alpha_native_uploads=0;
                    gap_count=0;
                    first_alpha=nullptr;
                    first_upload=nullptr;
                }
                if(e.ordinal>ordinal && pass.kind==R::RenderPassBoundary::Kind::End && pass.before==scope) {
                    end=&e;break;
                }
            }
            if(e.kind!=K::Shader || e.index>=e.recording->calls.size()) continue;
            const auto& c=e.recording->calls[e.index];
            if((c.render_scope ? c.render_scope : e.inherited_scope)!=scope || !c.potential_work) continue;
            if(submit.original_matrix_reads.contains(e.ordinal)) ++readers;else ++others;
            const bool alpha_proven=c.depth_alpha &&
                std::ranges::find(report.depth_alpha_proven,e.ordinal)!=report.depth_alpha_proven.end();
            if(const auto alpha=submit.submitted_depth_alpha.find(e.ordinal);alpha!=submit.submitted_depth_alpha.end()) {
                ++alpha_snapshots;
                if(!first_alpha && !alpha->second.textures.empty()) first_alpha=&alpha->second.textures.front();
                for(const auto& upload:alpha->second.uploads) {
                    ++alpha_uploads;alpha_native_uploads+=upload.native;
                    if(!first_upload || (!first_upload->native && upload.native)) first_upload=&upload;
                }
            }
            alpha_visible+=alpha_proven;
            const bool unresolved_access=c.depth_alpha ? !alpha_proven : (!c.access_reflected ||
                (!c.buffer_bindings_complete && !submit.submitted_position_reads.contains(e.ordinal)) ||
                !c.image_bindings_complete || !c.images);
            if(unresolved_access) {
                ++unresolved;
                if(!incomplete) {incomplete=&c;incomplete_exec=e.ordinal;}
                if(gap_count<gaps.size() && std::none_of(gaps.begin(),gaps.begin()+gap_count,[&](const auto& gap) {
                    return gap.call->pipeline_generation==c.pipeline_generation;
                })) gaps[gap_count++]={e.ordinal,&c};
            }
            if(c.images) for(const auto& i:*c.images) {
                if(i.image.image==a->image.image) ++depth_aliases;
            }
        }
        const auto load_seen=begin && std::ranges::any_of(report.reads,[&](const auto& read) {
            return read.operation.execution==begin->ordinal && read.source.image.image==a->image.image;
        });
        const auto raw_store=end && std::ranges::any_of(report.writes,[&](const auto& w) {
            return w.operation.execution==end->ordinal && w.image.image==a->image.image;
        });
        const unsigned bucket=unsigned(stored!=report.scene_depth_stores.end()) | (unsigned(bool(incomplete))<<1) |
            (unsigned(load_seen)<<2) | (unsigned(raw_store)<<3) | (unsigned(a->image.format==VK_FORMAT_D32_SFLOAT_S8_UINT)<<4);
        static uint32_t seen[4]{};
        auto& known=seen[alpha_native_uploads ? 3 : alpha_uploads ? 2 : alpha_snapshots ? 1 : 0];
        const auto bit=uint32_t{1}<<bucket;
        if(stock) ++stock->depth_pass_traces;
        else {
            if(known&bit) continue;
            known|=bit;
        }
        std::ostringstream line;
        line<<"Stock matrix depth pass trace: submit="<<submit.sequence<<" draw="<<ordinal<<" tagged="<<bool(stock)
            <<" begin="<<(begin ? begin->ordinal : 0)<<" end="<<(end ? end->ordinal : 0)
            <<" image="<<a->image.image<<" generation="<<a->image.image_generation<<" format="<<a->image.format
            <<" aspect="<<a->image.subresource.aspectMask<<" rect="<<scope->area.offset.x<<':'<<scope->area.offset.y<<':'
            <<scope->area.extent.width<<'x'<<scope->area.extent.height<<" extent="<<a->image.extent.width<<'x'<<a->image.extent.height
            <<" load="<<a->description.loadOp<<':'<<a->description.stencilLoadOp
            <<" store="<<a->description.storeOp<<':'<<a->description.stencilStoreOp<<" layout="<<a->layout
            <<':'<<a->description.initialLayout<<':'<<a->description.finalLayout<<" single_subpass="<<scope->single_subpass
            <<" attachments="<<scope->attachments.size()<<" load_visible="<<load_seen<<" raw_store="<<raw_store
            <<" camera_store="<<(stored!=report.scene_depth_stores.end())<<" indexed_reads="<<readers<<" other_draws="<<others
            <<" unresolved_draws="<<unresolved<<" draws_sampling_depth="<<depth_aliases
            <<" alpha_snapshots="<<alpha_snapshots<<" alpha_visible="<<alpha_visible
            <<" alpha_upload_words="<<alpha_uploads<<" alpha_native_words="<<alpha_native_uploads;
        if(first_alpha)
            line<<" alpha_first_texture="<<first_alpha->element<<':'<<first_alpha->image.image
                <<':'<<first_alpha->image.image_generation<<" alpha_mips="<<first_alpha->image.subresource.baseMipLevel
                <<':'<<first_alpha->image.subresource.levelCount;
        if(const auto& m=report.depth_alpha_visibility_miss; m && begin && end &&
            m->draw.execution>begin->ordinal && m->draw.execution<end->ordinal) {
            if(stock) trace_alpha_history(report);
            line<<" alpha_visibility_miss="<<m->draw.execution<<':'<<m->reason<<':'<<m->element<<':'<<m->mip
                <<" alpha_image="<<m->image<<':'<<m->image_generation<<" format="<<m->format<<" usage="<<m->usage
                <<" alpha_layout="<<m->tracked<<':'<<m->expected<<" alpha_copy="<<m->copy.submit<<':'<<m->copy.execution
                <<" alpha_ready="<<m->ready.submit<<':'<<m->ready.execution<<" alpha_queue_family="<<m->source_family;
        }
        if(const auto& f=report.depth_alpha_fence_read; f && begin && end &&
            f->draw.execution>begin->ordinal && f->draw.execution<end->ordinal) {
            line<<" alpha_host_fence="<<f->completion.fence<<':'<<f->completion.payload<<':'<<f->completion.submit
                <<" alpha_fenced_draw="<<f->draw.execution<<':'<<f->element<<':'<<f->mip
                <<" alpha_fenced_image="<<f->image<<':'<<f->image_generation
                <<" alpha_fenced_copy="<<f->copy.submit<<':'<<f->copy.execution
                <<" alpha_fenced_ready="<<f->ready.submit<<':'<<f->ready.execution;
        }
        if(first_upload)
            line<<" alpha_first_upload="<<first_upload->slice.buffer<<':'<<first_upload->slice.allocation<<':'
                <<first_upload->slice.allocation_generation<<':'<<first_upload->slice.memory_offset<<':'
                <<first_upload->publication<<" caller_rva=0x"<<std::hex<<first_upload->caller_rva<<std::dec;
        if(const auto& m=submit.depth_alpha_miss; m && (!stock || (begin && end &&
            m->execution>begin->ordinal && m->execution<end->ordinal))) {
            line<<" alpha_miss="<<m->execution<<':'<<m->cause<<':'<<m->material<<':'<<m->texture;
            if(m->word.buffer) line<<" alpha_miss_word="<<m->word.buffer<<':'<<m->word.allocation<<':'
                <<m->word.allocation_generation<<':'<<m->word.memory_offset;
        }
        if(incomplete) {
            const auto& b=incomplete->buffer_rejection;
            const auto& i=incomplete->image_rejection;
            line<<" first_unresolved="<<incomplete_exec<<" buffer_failure="<<(b.reason ? b.reason : "none")
                <<':'<<b.set<<':'<<b.binding<<':'<<b.element<<" image_failure="<<(i.reason ? i.reason : "none")
                <<':'<<i.set<<':'<<i.binding<<':'<<i.element
                <<" buffer_shader=0x"<<std::hex<<b.shader_digest_prefix<<" image_shader=0x"<<i.shader_digest_prefix<<std::dec;
        }
        for(size_t n=1;n<gap_count;++n) {
            const auto& [at,c]=gaps[n];
            const auto& b=c->buffer_rejection;const auto& i=c->image_rejection;
            line<<" [unresolved="<<at<<" pipeline="<<c->pipeline_generation
                <<" buffer="<<(b.reason ? b.reason : "none")<<':'<<b.set<<':'<<b.binding
                <<" image="<<(i.reason ? i.reason : "none")<<':'<<i.set<<':'<<i.binding
                <<" shaders=0x"<<std::hex<<b.shader_digest_prefix<<":0x"<<i.shader_digest_prefix<<std::dec<<']';
        }
        log::write(log::Level::Info,line.str());
    }
}

void trace_viewport_submit(const PrivateCameraResources::Submission& submit,
    const PrivateCameraImageDependencies::Report& report) noexcept try {
    if(!viewport_trace_enabled() || submit.result!=VK_SUCCESS || !submit.recordings_current) return;
    trace_depth_store(submit,report);
    trace_alpha_history(report);
    using R=PrivateCameraResources;
    using K=R::Submission::Execution::Kind;
    static uint32_t seen{}; // Called under the resource lock.
    if(const auto& miss=submit.viewport_submit_miss) {
        struct Sample {const char* cause{};bool matched_recording{};uint32_t count{};VkDeviceSize bytes{};};
        static std::array<Sample,16> samples{};
        const auto cause=miss->retired ? miss->retired->cause : "unattributed";
        const bool matched=miss->recorded_contents && miss->retired && miss->retired->contents==miss->recorded_contents;
        for(auto& s:samples) {
            if(s.count && (std::string_view(s.cause)!=cause || s.matched_recording!=matched ||
                s.bytes!=miss->descriptor.size)) continue;
            if(s.count>=2) break;
            s={cause,matched,s.count+1,miss->descriptor.size};
            std::ostringstream out;
            const auto& b=miss->descriptor;
            out<<"Viewport submit miss: queue="<<submit.queue<<" submit="<<submit.sequence<<" execution="<<miss->execution
                <<" b28="<<b.buffer<<" buffer_generation="<<b.buffer_generation<<" allocation="<<b.allocation
                <<" allocation_generation="<<b.allocation_generation<<" offset="<<b.offset<<" bytes="<<b.size
                <<" allocation_offset="<<b.memory_offset<<" recorded_buffer="<<miss->recorded_buffer
                <<" recorded_offset="<<miss->recorded_offset<<" recorded_bytes="<<miss->recorded_size
                <<" recorded_contents="<<miss->recorded_contents<<" recorded_producer="<<miss->recorded_producer
                <<" occupant_contents="<<miss->occupant_contents<<" matched_recording="<<matched<<" cause="<<cause
                <<" mapped="<<miss->mapped<<" map_epoch="<<miss->current_map_epoch<<" possible_gpu_writer="<<miss->may_have_gpu_writer
                <<" memory_properties=0x"<<std::hex<<miss->memory_properties<<std::dec
                <<" overlapping_native_maps="<<miss->map_count;
            for(size_t i{};i<miss->map_count;++i) {
                const auto& map=miss->overlapping_native_maps[i];
                out<<" native_map["<<i<<"]="<<map.begin<<':'<<map.size
                    <<" native_resource=0x"<<std::hex<<map.native_resource<<" caller_rva=0x"<<map.caller_rva<<std::dec
                    <<" native_map_epoch="<<map.map_epoch<<" viewport_copy="<<map.viewport_copy;
            }
            if(const auto& other=miss->latest_other_slot)
                out<<" other_slot="<<other->offset<<':'<<other->size<<" other_allocation_offset="<<other->memory_offset
                    <<" other_slot_contents="<<miss->other_slot_contents<<" other_slot_producer="<<miss->other_slot_producer;
            if(const auto& old=miss->retired) out<<" retired_contents="<<old->contents<<" retired_producer="<<old->producer
                <<" retired_begin="<<old->upload.memory_offset<<" retired_bytes="<<old->upload.size
                <<" invalidation_begin="<<old->begin<<" invalidation_bytes="<<old->size
                <<" actor=0x"<<std::hex<<old->actor<<std::dec<<" site="<<old->site.file_name()<<":"<<old->site.line();
            log::write(log::Level::Info,out.str());break;
        }
    }
    unsigned pinned{}, owned_viewports{};
    const R::Submission::Execution* reader{};
    const R::RecordedCameraCommand* draw{};
    for(const auto& x:submit.execution_order) {
        if(x.kind!=K::Shader || !x.recording || x.index>=x.recording->calls.size()) continue;
        const auto& c=x.recording->calls[x.index];
        if(c.original_matrix_writer) {
            ++pinned;
            owned_viewports+=std::ranges::any_of(c.cameras,[](const auto& source) {
                return source && source->source.native_viewport;
            });
        }
        const auto& scope=c.render_scope ? c.render_scope : x.inherited_scope;
        if(c.walking_probe_draw || (!reader && c.original_matrix_reader && scope &&
            std::ranges::any_of(scope->attachments,[](const auto& a) {
                return a.roles==R::DepthStencil && a.image.format==VK_FORMAT_D32_SFLOAT_S8_UINT;
            }))) {reader=&x;draw=&c;}
    }
    if(!pinned && !reader) return;
    const auto captured=reader && submit.original_matrix_reads.contains(reader->ordinal);
    const auto bucket=draw && draw->walking_probe_draw ? 6u+unsigned(captured) :
        reader ? 4u+unsigned(captured) : unsigned(owned_viewports!=0)+2u*unsigned(!submit.original_matrix_writes.empty());
    const auto bit=uint32_t{1}<<bucket;
    if(seen&bit) return;
    const auto store=std::ranges::find_if(report.scene_depth_stores,[&](const auto& depth) {
        return reader && std::ranges::any_of(depth.draws,[&](const auto& x){return x.execution==reader->ordinal;});
    });
    seen|=bit;
    std::ostringstream out;
    out<<"Viewport route trace (observed, not an eye receipt): queue="<<submit.queue<<" submit="<<submit.sequence
        <<" pinned_writers="<<pinned<<" owned_viewports="<<owned_viewports
        <<" captured_writers="<<submit.original_matrix_writes.size()<<" captured_reads="<<submit.original_matrix_reads.size()
        <<" writer_rejection="<<(submit.original_matrix_rejection ? submit.original_matrix_rejection : "none")
        <<" report_valid="<<report.valid<<" report_failure="<<(report.failure ? report.failure : "none")
        <<" failure_execution="<<report.failure_execution;
    if(const auto& m=submit.matrix_input_miss) out<<" input_b="<<m->slot<<" input_failure="<<m->cause
        <<" input_buffer="<<m->binding.buffer<<" input_generation="<<m->binding.buffer_generation
        <<" input_allocation="<<m->binding.allocation<<" input_allocation_generation="<<m->binding.allocation_generation
        <<" input_base="<<m->binding.memory_offset<<" input_read_bytes="<<m->read_bytes
        <<" mapped_offset="<<m->mapped_offset<<" mapped_bytes="<<m->mapped_bytes;
    if(!submit.original_matrix_writes.empty()) {
        const auto& [execution,write]=*submit.original_matrix_writes.begin();
        const auto& viewport=write.host_inputs.front();
        out<<" writer_execution="<<execution<<" viewport_buffer="<<viewport.buffer
            <<" viewport_generation="<<viewport.buffer_generation<<" viewport_allocation="<<viewport.allocation_generation
            <<" viewport_offset="<<viewport.offset<<" viewport_bytes="<<viewport.size
            <<" viewport_contents="<<write.viewport.contents_generation<<" viewport_producer="<<write.viewport.producer
            <<" output_buffer="<<write.output.buffer<<" output_generation="<<write.output.buffer_generation
            <<" output_offset="<<write.output.offset<<" output_bytes="<<write.output.size;
    }
    if(reader) {
        out<<" walking="<<draw->walking_probe_draw<<" primary="<<reader->primary
        <<" primary_recording="<<reader->primary_recording<<" execute_event="<<reader->execute_event
        <<" child="<<reader->command<<" child_recording="<<reader->recording->generation
        <<" draw_event="<<reader->event<<" execution="<<reader->ordinal<<" captured_read="<<captured
        <<" draw_kind="<<static_cast<unsigned>(draw->kind)
        <<" fixed_buffers="<<draw->buffer_bindings_complete
        <<" position_read="<<submit.submitted_position_reads.contains(reader->ordinal)
        <<" buffer_failure="<<(draw->buffer_rejection.reason ? draw->buffer_rejection.reason : "none");
        if(draw->buffer_rejection.reason) out<<" set="<<draw->buffer_rejection.set<<" binding="<<draw->buffer_rejection.binding
            <<" element="<<draw->buffer_rejection.element<<" shader=0x"<<std::hex<<draw->buffer_rejection.shader_digest_prefix<<std::dec;
        if(draw->indexed) {
            if(const auto* direct=std::get_if<PrivateCameraResources::RecordedCameraCommand::IndexedArguments>(&*draw->indexed))
                out<<" indices="<<direct->indices<<" instances="<<direct->instances<<" first_instance="<<direct->first_instance;
            else {
                const auto& indirect=std::get<PrivateCameraResources::RecordedCameraCommand::IndexedIndirectSource>(*draw->indexed);
                out<<" indirect_count="<<indirect.count<<" indirect_stride="<<indirect.stride;
            }
        }
    }
    if(store!=report.scene_depth_stores.end())
        out<<" depth_image="<<store->store.image.image<<" depth_version="<<store->store.version
            <<" depth_store_execution="<<store->store.operation.execution;
    log::write(log::Level::Info,out.str());
} catch(...) {}

const std::filesystem::path& layer_directory() {
    static const auto directory=[] {
        static int module_anchor{};
        HMODULE module{};
        if(!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(&module_anchor),&module)) return std::filesystem::path{};
        wchar_t path[4096]{};
        const auto n=GetModuleFileNameW(module,path,DWORD(std::size(path)));
        if(!n || n>=std::size(path)) return std::filesystem::path{};
        return std::filesystem::path(path).parent_path();
    }();
    return directory;
}
const std::filesystem::path& scene_zone_local_arm() {
    static const auto marker=[] {
        if(layer_directory().empty()) return std::filesystem::path{};
        auto arm=layer_directory()/L"scene-zone.arm";
        std::error_code ec;
        return std::filesystem::is_regular_file(arm,ec) ? arm : std::filesystem::path{};
    }();
    return marker;
}

bool scene_zone_game_process() {
    wchar_t path[4096]{};
    const auto n=GetModuleFileNameW(nullptr,path,DWORD(std::size(path)));
    return n && n<std::size(path) && _wcsicmp(std::filesystem::path(path).filename().c_str(),L"DetroitBecomeHuman.exe")==0;
}

const std::filesystem::path& scene_zone_trace_path() {
    static const auto path=[] {
        if(const auto& arm=scene_zone_local_arm();!arm.empty())
            return scene_zone_game_process() ? arm.parent_path()/L"scene-zone.jsonl" : std::filesystem::path{};
        wchar_t buffer[4096]{};
        const auto n=GetEnvironmentVariableW(L"DETROITVR_SCENE_ZONE_TRACE",buffer,DWORD(std::size(buffer)));
        return n && n<std::size(buffer) ? std::filesystem::path(buffer) : std::filesystem::path{};
    }();
    return path;
}
const std::filesystem::path& recorder_timing_path() {
    static const auto path=[] {
        wchar_t buffer[4096]{};
        const auto n=GetEnvironmentVariableW(L"DETROITVR_RECORDER_TIMING",buffer,DWORD(std::size(buffer)));
        return n && n<std::size(buffer) ? std::filesystem::path(buffer) : std::filesystem::path{};
    }();
    return path;
}
std::atomic<uint64_t> scene_zone_desktop_presents{};

bool trace_scene_zone(const Config& config) {
    return config.enabled && config.private_camera_resource_tracking && config.uses_openxr() &&
        config.render_mode=="mono" && !config.needs_openxr_presentation() && !scene_zone_trace_path().empty();
}

const char* zone_scope_status(PrivateCameraResources::Submission::ZoneStatus status) noexcept {
    using S=PrivateCameraResources::Submission::ZoneStatus;
    switch(status) {
    case S::DrawInputsObserved:return "draw-inputs-observed";
    case S::Empty:return "no-active-writers";
    case S::UnknownWriter:return "unverified-writer";
    case S::UnprovenArguments:return "unproven-arguments";
    case S::UnprovenRows:return "unproven-b52";
    case S::UnprovenObjectDescriptor:return "unproven-b33-binding";
    case S::UnprovenObjectBytes:return "unproven-b33-bytes";
    case S::SentinelCollision:return "sentinel-collision";
    case S::OtherWrite:return "other-write";
    case S::IncompleteScope:return "incomplete-scope";
    case S::Budget:return "budget-exceeded";
    }
    return "unknown";
}

void log_scene_zone(uint64_t submit,const PrivateCameraImageDependencies::Report& report,
    const PrivateCameraResources::Submission* submission=nullptr) noexcept try {
    struct Stamp {uint64_t submit{},presents{};};
    static std::array<Stamp,4096> frames;
    static std::ofstream file(scene_zone_trace_path(),std::ios::out|std::ios::app);
    static unsigned recorded{},invalid{},writer_records{};
    if(!file) return;
    static bool announced{};
    if(!announced) {
        announced=true;
        file<<"{\"site\":\"attached\",\"pid\":"<<GetCurrentProcessId()<<"}\n"<<std::flush;
    }
    const auto frame=scene_zone_desktop_presents.load(std::memory_order_relaxed);
    if(submit) frames[submit%frames.size()]={submit,frame};
    if(submission && submission->skinning_observation) {
        const auto& s=*submission->skinning_observation;
        file<<"{\"site\":\"skinning-b25-audit\",\"submit\":"<<submit<<",\"desktopPresents\":"<<frame
            <<",\"execution\":"<<s.execution<<",\"archivedShader\":"<<(489+int(s.variant))
            <<",\"groups\":"<<s.groups<<",\"hostInputsRead\":"<<s.read<<",\"activeGroups\":"<<s.active_groups
            <<",\"rows\":"<<s.rows<<",\"rejectedSlot\":"<<s.rejected_slot
            <<",\"requiredB25\":"<<s.required<<",\"possibleB25\":"<<s.possible
            <<",\"missingRequiredB25\":"<<s.missing_required<<",\"missingPossibleB25\":"<<s.missing_possible
            <<",\"rejectedSlotRequired\":"<<s.reject_required<<",\"rejectedSlotPossible\":"<<s.reject_possible
            <<"}\n"<<std::flush;
    }
    if(submission && writer_records<240) {
        if(submission->zone_observations_truncated) {
            ++writer_records;
            file<<"{\"site\":\"pre-submit-writers-truncated\",\"submit\":"<<submit<<"}\n";
        }
        for(const auto& scope:submission->zone_scopes) {
            if(writer_records==240) break;
            ++writer_records;
            file<<"{\"site\":\"pre-submit-writers\",\"submit\":"<<submit<<",\"desktopPresents\":"<<frame
                <<",\"imageGeneration\":"<<scope.image_generation<<",\"framebufferGeneration\":"<<scope.framebuffer_generation
                <<",\"slot\":"<<scope.color_slot<<",\"begin\":"<<scope.begin<<",\"end\":"<<scope.end
                <<",\"status\":\""<<zone_scope_status(scope.status)<<"\",\"drawsExamined\":"<<scope.draws
                <<",\"rowsChecked\":"<<scope.rows<<",\"rejectedExecution\":"<<scope.rejected_execution;
            if(scope.rejected_element!=UINT32_MAX) file<<",\"element\":"<<scope.rejected_element;
            if(scope.status==PrivateCameraResources::Submission::ZoneStatus::SentinelCollision)
                file<<",\"zone\":"<<scope.rejected_zone;
            file<<",\"observedIds\":[";
            bool first=true;
            for(size_t id{};id<scope.ids.size();++id) if(scope.ids.test(id)) {
                if(!first) file<<',';
                file<<id;first=false;
            }
            file<<"]}\n";
        }
        if(submission->zone_observations_truncated || !submission->zone_scopes.empty()) file<<std::flush;
    }
    if(!report.valid) {
        static uint64_t next_failure_frame{};
        if(invalid<80 && (invalid<8 || frame>=next_failure_frame)) {
            ++invalid;
            if(invalid>=8) next_failure_frame=frame+120;
            const auto failure=report.failure ? report.failure : !submission ? "no-submission" :
                !submission->recordings_current ? "incomplete-command-recordings" : "unclassified-dependency";
            file<<"{\"site\":\"journal-incomplete\",\"submit\":"<<submit<<",\"desktopPresents\":"<<frame
                <<",\"failure\":\""<<failure<<"\",\"execution\":"<<report.failure_execution;
            if(submission && report.failure_execution && report.failure_execution<=submission->execution_order.size()) {
                const auto& e=submission->execution_order[report.failure_execution-1];
                file<<",\"command\":"<<reinterpret_cast<uintptr_t>(e.command)<<",\"event\":"<<e.event
                    <<",\"kind\":"<<static_cast<unsigned>(e.kind);
                using R=PrivateCameraResources;
                using Kind=R::Submission::Execution::Kind;
                const R::BarrierCommand* barrier{};
                if(e.recording && e.kind==Kind::Barrier && e.index<e.recording->barriers.size())
                    barrier=&e.recording->barriers[e.index];
                if(e.recording && e.kind==Kind::ImageMutation && e.index<e.recording->image_mutations.size())
                    barrier=e.recording->image_mutations[e.index].event_dependency.get();
                if(barrier && barrier->rejection.reason) {
                    using Entry=R::BarrierCommand::Rejection::Kind;
                    const auto& b=barrier->rejection;
                    file<<",\"barrierReason\":\""<<b.reason<<"\",\"barrierEntry\":"<<b.index
                        <<",\"barrierEntryKind\":"<<static_cast<unsigned>(b.kind);
                    if(b.kind==Entry::Image && b.index<barrier->images.size()) {
                        const auto& d=barrier->images[b.index].declaration;
                        file<<",\"oldLayout\":"<<d.oldLayout<<",\"newLayout\":"<<d.newLayout
                            <<",\"aspect\":"<<d.subresourceRange.aspectMask<<",\"baseMip\":"<<d.subresourceRange.baseMipLevel
                            <<",\"mipCount\":"<<d.subresourceRange.levelCount;
                    }
                }
                if(e.recording && e.kind==Kind::Shader && e.index<e.recording->calls.size()) {
                    const auto& call=e.recording->calls[e.index];
                    const auto& b=call.buffer_rejection;
                    if(b.reason) {
                        file<<",\"bufferReason\":\""<<b.reason<<"\",\"shaderCommand\":"<<static_cast<unsigned>(call.kind)
                            <<",\"pipelineGeneration\":"<<call.pipeline_generation
                            <<",\"descriptorSet\":"<<b.set<<",\"binding\":"<<b.binding;
                        if(b.element!=UINT32_MAX) file<<",\"element\":"<<b.element;
                    }
                }
            }
            file<<"}\n"<<std::flush;
        }
        return;
    }
    if(recorded>=240) return;
    const auto operation=[&](const PrivateCameraImageDependencies::Operation& o) {
        if(!o.queue || !o.submit) {file<<"null";return;}
        const auto& entry=frames[o.submit%frames.size()];
        file<<"{\"queue\":"<<o.queue<<",\"submit\":"<<o.submit<<",\"command\":"<<o.command
            <<",\"recording\":"<<o.recording<<",\"event\":"<<o.event<<",\"execution\":"<<o.execution
            <<",\"desktopPresents\":";
        if(entry.submit==o.submit) file<<entry.presents; else file<<"null";
        file<<'}';
    };
    for(const auto& access:report.scene_zone) {
        if(recorded++>=240) break;
        const auto& i=access.image;
        using Site=PrivateCameraImageDependencies::Report::SceneZoneAccess::Site;
        const auto site=[&] {
            switch(access.site) {
            case Site::WorldLoad:return "world-load";
            case Site::BeforeReflectionLoad:return "before-reflection-load";
            case Site::AfterReflectionLoad:return "after-reflection-load";
            case Site::ReflectionFetch:return "reflection-b9";
            }
            return "unknown";
        }();
        file<<"{\"site\":\""<<site
            <<"\",\"image\":"<<reinterpret_cast<uintptr_t>(i.image)<<",\"imageGen\":"<<i.image_generation
            <<",\"allocationGen\":"<<i.allocation_generation<<",\"width\":"<<i.extent.width
            <<",\"height\":"<<i.extent.height<<",\"priorLayout\":"<<access.prior_layout<<",\"operation\":";
        operation(access.operation);
        file<<",\"prior\":";
        if(access.prior) {
            file<<"{\"stage\":"<<access.prior->stages<<",\"access\":"<<access.prior->accesses
                <<",\"version\":"<<access.prior->version<<",\"operation\":";
            operation(access.prior->operation);file<<'}';
        } else file<<"null";
        file<<",\"visible\":";
        if(access.visible) {
            file<<"{\"version\":"<<access.visible->source.version<<",\"dependency\":";
            operation(access.visible->dependency);file<<",\"source\":";
            operation(access.visible->source.operation);file<<'}';
        } else file<<"null";
        file<<",\"stored\":";
        if(access.stored) {
            const auto& w=*access.stored;
            file<<"{\"version\":"<<w.version<<",\"operation\":";operation(w.operation);file<<'}';
        } else file<<"null";
        file<<",\"invalidated\":";operation(access.invalidated);
        file<<",\"invalidationKind\":";
        using Kind=PrivateCameraResources::Submission::Execution::Kind;
        if(!access.invalidation_kind) file<<"null";
        else switch(*access.invalidation_kind) {
        case Kind::Shader: file<<"\"shader\"";break;
        case Kind::Barrier: file<<"\"barrier\"";break;
        case Kind::Transfer: file<<"\"image-transfer\"";break;
        case Kind::RenderPass: file<<"\"render-pass\"";break;
        case Kind::BufferWrite: file<<"\"buffer-write\"";break;
        case Kind::ImageMutation: file<<"\"clear-or-upload\"";break;
        }
        file<<"}\n";
    }
    if(!report.scene_zone.empty()) file.flush();
} catch(...) {}
}

LayerState& LayerState::instance() {
    static LayerState state{};
    return state;
}

LayerState::~LayerState() {
    stop_private_native_camera_observer();
    m_private_native_recorder.retire();
}

bool LayerState::load_private_camera_dispatch(VkDevice device) {
    if(!device) return false;
    if(m_private_camera_dispatch.device!=device) {
        const auto state=get_device(device);
        const auto instance=state ? get_instance(state->instance) : nullptr;
        if(!state || !instance || !state->next_get_device_proc_addr || !instance->next_get_instance_proc_addr) return false;
        const auto memory=reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties>(
            instance->next_get_instance_proc_addr(state->instance,"vkGetPhysicalDeviceMemoryProperties"));
        if(!memory) return false;
        VkPhysicalDeviceMemoryProperties properties{};memory(state->physical_device,&properties);
        const auto image_formats=reinterpret_cast<PFN_vkGetPhysicalDeviceImageFormatProperties>(
            instance->next_get_instance_proc_addr(state->instance,"vkGetPhysicalDeviceImageFormatProperties"));
        m_private_camera_dispatch=PrivateCameraGpuDispatch::load(device,properties,state->next_get_device_proc_addr,
            state->physical_device,image_formats);
        m_private_camera_dispatch.precise_coverage_enabled=state->precise_coverage_enabled;
        m_private_camera_dispatch.independent_blend_enabled=state->independent_blend_enabled;
        const auto device_properties=reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(
            instance->next_get_instance_proc_addr(state->instance,"vkGetPhysicalDeviceProperties"));
        if(device_properties) {
            VkPhysicalDeviceProperties hardware{};device_properties(state->physical_device,&hardware);
            m_private_camera_dispatch.limits=hardware.limits;
        }
        m_private_camera_dispatch.set_loader_data=state->set_loader_data;
        m_private_camera_dispatch.layer_dispatch=true;
    }
    return m_private_camera_dispatch.valid();
}

void LayerState::capture_private_packed_writer(VkDevice device,VkPipeline pipeline,
    const VkGraphicsPipelineCreateInfo& info) noexcept try {
    const auto& cfg=config();
    if(cfg.private_camera_zone_shader_pack.empty() || !is_primary_device(device)) return;
    const auto lock=m_private_camera_resources.lock();
    if(load_private_camera_dispatch(device))
        m_private_packed_writers.capture(m_private_camera_resources,m_private_camera_dispatch,
            cfg.private_camera_zone_shader_pack,pipeline,info);
} catch(...) {}

void LayerState::prepare_private_camera_command(VkCommandBuffer command, VkPipelineBindPoint point) noexcept {
    try {
        if (!m_private_camera_live_stream.pending()) return;
        auto lock=m_private_camera_resources.lock();
        if(!load_private_camera_dispatch(primary_device())) {
            m_private_camera_live_stream.reject(m_private_camera_recordings,m_private_camera_consumers,
                PrivateCameraLiveStream::Failure::WrongDevice);return;
        }
        m_private_camera_live_stream.before(m_private_camera_resources,m_private_camera_recordings,
            m_private_camera_consumers,m_private_camera_dispatch,command,point);
    } catch (...) {
        m_private_camera_live_stream.reject(m_private_camera_recordings,m_private_camera_consumers,
            PrivateCameraLiveStream::Failure::Allocation);
    }
}
void LayerState::cancel_rejected_private_camera_frame() noexcept {
    try {
        // Called at the outer Present boundary, not under a Vulkan resource or
        // native observer lock. This can cancel only the rejected reservation.
        if (const auto camera=m_private_camera_live_stream.take_rejected()) {
            m_private_native_recorder.cancel(camera->engine_frame,camera->pose);
            if (auto* runtime = openxr_if_started()) runtime->abandon_private_camera_frame(camera->pose,camera->engine_frame);
        }
    } catch (...) {}
}

void LayerState::finish_private_native_present(uint64_t ticket,std::optional<PrivateNativeRouteEvidence::Prediction> next,VkResult result) noexcept try {
    auto resource_lock=m_private_camera_resources.lock();
    if(!ticket || ticket!=m_private_present_ticket.load()) return;
    if(result!=VK_SUCCESS || !next || !m_config.enabled || !m_config.uses_openxr() ||
        m_config.render_mode!="afr" || !m_config.private_camera_native_tracking ||
        m_config.private_camera_zone_shader_pack.empty() || !m_private_camera_dispatch.precise_coverage_enabled ||
        !m_private_camera_dispatch.independent_blend_enabled) {
        m_private_route_evidence.reset();
        std::scoped_lock lock{m_mutex};m_private_prediction.reset();return;
    }
    {
        std::scoped_lock lock{m_mutex};
        const auto sw=m_swapchains.find(next->target.swapchain);
        if(sw==m_swapchains.end() || sw->second->device!=m_primary_device ||
            m_primary_device!=m_private_camera_dispatch.device ||
            std::count_if(m_swapchains.begin(),m_swapchains.end(),[&](const auto& p){return p.second->device==m_primary_device;})!=1 ||
            !next->matches_target(next->target.queue,next->target.ao_queue,sw->first,
                sw->second->camera_identity.generation(),sw->second->extent,sw->second->format)) {
            m_private_prediction.reset();return;
        }
        const auto& prev=m_private_prediction;
        if(prev) next->target.cut=prev->target.cut;
        if(!prev || !prev->expects(next->owner.id) || prev->target!=next->target ||
            prev->owner.id.camera!=next->owner.id.camera || prev->owner.id.camera_lifetime!=next->owner.id.camera_lifetime ||
            !prev->same_display(next->owner.display) || next->owner.cut) {
            if(m_private_route_cut==UINT64_MAX) {m_private_prediction.reset();return;}
            next->target.cut=++m_private_route_cut;
        }
        m_private_prediction=next;
        if(m_private_native_recorder.ready()) return;
    }
    if(!m_private_route_shader_checked) {
        m_private_route_shader_checked=true;
        auto path=m_config.private_camera_zone_shader_pack/L"hbao-offaxis.spv";
        std::error_code ec;
        if(!std::filesystem::is_regular_file(path,ec) && !layer_directory().empty())
            path=layer_directory()/L"stereo-shaders"/L"hbao-offaxis.spv";
        std::ifstream file(path,std::ios::binary|std::ios::ate);
        if(file && file.tellg()==static_cast<std::streamoff>(kRetailOffaxisHbaoBytes)) {
            auto words=std::make_shared<std::vector<uint32_t>>(kRetailOffaxisHbaoBytes/sizeof(uint32_t));
            file.seekg(0);
            if(file.read(reinterpret_cast<char*>(words->data()),kRetailOffaxisHbaoBytes) &&
                reflect_quantic_camera_contract(*words).occlusion_offaxis) m_private_route_shader=std::move(words);
        }
        if(!m_private_route_shader) log::write(log::Level::Warning,"Native AFR route rejected: missing or invalid HBAO shader.");
    }
    if(!m_private_route_shader) return;
    PrivateNativeRecorder::Route route;
    route.hbao_program=m_private_route_shader;
    route.mapping.basis={1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1};
    route.mapping.world_units_per_meter=m_config.world_scale;
    route.projection_revision=1;route.model_layout_revision=1;
    route.select=[this](const NativeCameraCullingInput& input)->std::optional<PrivateNativeRecorder::Target>{
        std::unique_lock lock{m_mutex,std::try_to_lock};
        if(!lock.owns_lock() || !m_private_prediction || !m_private_prediction->selects(input)) return {};
        return m_private_prediction->target;
    };
    if(install_private_native_route(std::move(route),[this](const auto& resources,const auto& submit,const auto& camera){
        return private_zone_request(resources,submit,camera);
    })) log::write(log::Level::Info,"Native AFR recorder connected: primary camera, AO queue and presented swapchain observed; eye output not yet verified.");
} catch(...) {
    std::scoped_lock lock{m_mutex};m_private_prediction.reset();
}

std::optional<PrivateCameraPackedSubmit::Request> LayerState::private_zone_request(const PrivateCameraResources& resources,
    const PrivateCameraResources::Submission& submit,const PrivateCameraImageLineage::Camera& camera) {
    using Request=PrivateCameraPackedSubmit::Request;
    const PrivateCameraPackedZone::Eye eye{camera,submit.queue,1};
    if(m_private_zone_eye!=eye) {m_private_route_zone.reset();m_private_zone_eye=eye;}
    std::optional<Request> candidate;
    std::optional<PrivateCameraResources::WorldPrimaryInput> world;
    for(uint32_t b=0;b<submit.batches.size();++b) for(uint32_t i=0;i<submit.batches[b].commands.size();++i) {
        auto w=resources.pending_world_primary(submit,b,i);
        const bool reflection=resources.pending_reflection_primary(submit,b,i).has_value();
        if(!w && !reflection) continue;
        if(candidate || (w && reflection)) return {};
        candidate.emplace();candidate->eye=eye;candidate->batch=b;candidate->slot=i;
        candidate->pass=w ? Request::Pass::World : Request::Pass::Reflection;
        world=std::move(w);
    }
    if(!candidate) return {};
    if(world) {
        if(world->children.empty()) return {};
        const auto& scope=world->children.front().scope();
        const auto slot=PrivateSceneZoneScope::attachment_index(scope,PrivateSceneZoneScope::walking_load_scope(scope));
        const auto pass=resources.plain_graphics_pass(scope.render_pass,scope.render_pass_generation);
        if(!slot || !pass) return {};
        const auto attachment=std::find_if(scope.attachments.begin(),scope.attachments.end(),[&](const auto& a){return a.index==*slot;});
        if(attachment==scope.attachments.end()) return {};
        const auto draws=world->children.front().draws();
        if(draws.empty()) return {};
        const auto pair=m_private_packed_writers.find(resources,draws.front().pipeline,draws.front().pipeline_generation);
        if(!pair || !pair->pass || pair->slot!=*slot) return {};
        if(!m_private_route_zone) {
            if(*slot!=4) return {};
            m_private_route_zone=PrivateCameraPackedZone::prepare(std::make_shared<PrivateCameraGpuBatch>(m_private_camera_dispatch),
                eye,attachment->image);
        }
        if(!m_private_route_zone || !m_private_route_zone->add_scope(eye,scope,*pass,*pair->pass)) return {};
    }
    if(!m_private_route_zone) return {};
    candidate->zone=m_private_route_zone;
    return candidate;
}

bool LayerState::install_private_native_route(PrivateNativeRecorder::Route route,PrivateCameraPackedSubmit::Source source) {
    if(!route.select || !route.hbao_program || !source) return false;
    route.select=[this,select=std::move(route.select)](const NativeCameraCullingInput& input)
        -> std::optional<PrivateNativeRecorder::Target> {
        const auto target=select(input);
        if(!target || !target->valid() || !target->ao_queue) return {};
        std::unique_lock lock{m_mutex,std::try_to_lock};
        if(!lock.owns_lock() || !m_primary_device || !m_private_prediction ||
            !m_private_prediction->selects(input) || m_private_prediction->target!=*target ||
            std::count_if(m_swapchains.begin(),m_swapchains.end(),[&](const auto& p){return p.second->device==m_primary_device;})!=1) return {};
        const auto q=m_queues.find(target->queue);
        const auto ao=m_queues.find(target->ao_queue);
        const auto sw=m_swapchains.find(target->swapchain);
        if(q==m_queues.end() || q->second->device!=m_primary_device || ao==m_queues.end() ||
            ao->second->device!=m_primary_device || sw==m_swapchains.end()) return {};
        const auto& state=*sw->second;
        if(state.device!=m_primary_device || !m_private_prediction->matches_target(q->first,ao->first,sw->first,
            state.camera_identity.generation(),state.extent,state.format)) return {};
        return target;
    };
    auto producer=std::make_shared<const PrivateCameraPackedSubmit::Source>(std::move(source));
    std::scoped_lock lock{m_mutex};
    if(!m_private_native_recorder.install(std::move(route))) return false;
    m_private_packed_source=std::move(producer);
    return true;
}

std::optional<PrivateCameraPackedSubmit::Request> LayerState::select_private_packed_submit(
    const PrivateCameraResources::Submission& pending,const PrivateCameraImageLineage::Camera& camera,
    PrivateCameraResources::HostReader read) noexcept try {
    std::shared_ptr<const PrivateCameraPackedSubmit::Source> source;
    {
        std::scoped_lock lock{m_mutex};
        if(!m_private_native_recorder.ready()) return {};
        source=m_private_packed_source;
    }
    auto request=source ? (*source)(m_private_camera_resources,pending,camera) : std::nullopt;
    if(!request || !request->zone || request->eye.camera!=camera || request->eye.queue!=pending.queue) return {};
    if(request->pass==PrivateCameraPackedSubmit::Request::Pass::World) {
        if(!request->children.empty()) return {}; // Caller cannot supply its own world eye buffers.
        auto inventory=m_private_packed_writers.pending_world(m_private_camera_resources,pending,request->batch,request->slot);
        if(!inventory || !m_private_camera_live_stream.bind_packed_world(m_private_camera_resources,pending,*request->zone,
            request->eye,request->batch,request->slot,inventory->children,read)) return {};
        request->children=std::move(inventory->children);
    } else if(request->pass==PrivateCameraPackedSubmit::Request::Pass::Reflection) {
        if(request->fragment || !request->auxiliary.empty() || !request->children.empty()) return {};
        const auto permit=m_private_camera_resources.pending_reflection_primary(pending,request->batch,request->slot);
        const auto program=permit ? m_private_camera_resources.pending_reflection_pipeline(*permit) : nullptr;
        if(!program) return {};
        request->fragment=PrivatePackedWriterCache::variant(config().private_camera_zone_shader_pack,*program->fragment,-1);
        if(!request->fragment || !m_private_camera_live_stream.bind_packed_reflection(m_private_camera_resources,
            *request->zone,request->eye,*permit,read,request->uniforms,request->auxiliary)) return {};
    }
    return request;
} catch(...) {return {};}

bool LayerState::defer_private_packed_world(VkCommandBuffer command) noexcept try {
    {
        std::scoped_lock lock{m_mutex};
        if(!m_private_packed_source || !m_private_native_recorder.ready()) return false;
    }
    return m_private_camera_live_stream.defer_packed_world(m_private_camera_resources,command);
} catch(...) {return false;}

bool LayerState::defer_private_reflection_tail(VkCommandBuffer command) noexcept try {
    {
        std::scoped_lock lock{m_mutex};
        if(!m_private_packed_source || !m_private_native_recorder.ready()) return false;
    }
    return m_private_camera_live_stream.pending() && m_private_camera_resources.packed_reflection_tail_candidate(command);
} catch(...) {return false;}

bool LayerState::admit_private_native_eye(const PrivateNativeEyeRequest& request,
    const NativeLateEyeFrustum::AppliedEye& native) noexcept try {
    // Runs at native worker drain; never enter OpenXR or Vulkan from here.
    auto admission=m_private_native_recorder.admit(request,native);
    if(!admission) return false;
    const auto camera=admission->camera;
    if(m_private_camera_live_stream.admit_native(std::move(*admission),native,*request.lease)) return true;
    m_private_native_recorder.cancel(camera.engine_frame,camera.pose);
    return false;
} catch(...) {return false;}

bool LayerState::dispatch_private_camera_compute(VkCommandBuffer command,std::array<uint32_t,3> groups,
    PrivateCameraResources::HostReader read) noexcept {
    if(!m_private_camera_live_stream.pending()) return false;
    try {
        const auto state=get_device(primary_device());
        if(!state || !state->next_get_device_proc_addr) return false;
        const auto next=state->next_get_device_proc_addr;
        const auto device=m_private_camera_dispatch.device;
        if(!device || device!=state->device) return false;
        PrivateCameraTemporalCommands api;
#define TEMPORAL(member,name) api.member=reinterpret_cast<PFN_##name>(next(device,#name))
        TEMPORAL(barrier,vkCmdPipelineBarrier);TEMPORAL(copy_buffer,vkCmdCopyBuffer);
        TEMPORAL(update_buffer,vkCmdUpdateBuffer);TEMPORAL(bind,vkCmdBindDescriptorSets);
        TEMPORAL(dispatch,vkCmdDispatch);TEMPORAL(copy_image,vkCmdCopyImage);TEMPORAL(bind_pipeline,vkCmdBindPipeline);
        TEMPORAL(clear_color,vkCmdClearColorImage);
#undef TEMPORAL
        if(m_private_camera_live_stream.dispatch_cluster(m_private_camera_resources,m_private_camera_recordings,
            m_private_camera_consumers,command,groups,read,{api.bind_pipeline,api.bind,api.dispatch})) return true;
        if(m_private_camera_live_stream.dispatch_ssr_ray(m_private_camera_resources,m_private_camera_recordings,
            m_private_camera_consumers,command,groups,read,api)) return true;
        if(m_private_camera_live_stream.dispatch_hbao(m_private_camera_resources,m_private_camera_recordings,
            m_private_camera_consumers,command,groups,read,{api.bind_pipeline,api.bind,api.dispatch},
            m_private_image_dependencies)) return true;
        if(m_private_camera_live_stream.dispatch_ssr(m_private_camera_resources,m_private_camera_recordings,
            m_private_camera_consumers,command,groups,api)) return true;
        return m_private_camera_live_stream.dispatch_temporal(m_private_camera_resources,m_private_camera_recordings,
            m_private_camera_consumers,command,groups,api);
    } catch(...) {
        m_private_camera_live_stream.reject(m_private_camera_recordings,m_private_camera_consumers,
            PrivateCameraLiveStream::Failure::Allocation);return false;
    }
}

void LayerState::observe_private_image_dependencies() noexcept {
    try {
        auto lock=m_private_camera_resources.lock();
        flat_recorder::Scope timing(flat_recorder::Phase::SubmitProof);
        const auto submission=m_private_camera_resources.last_submission();
        const bool trace=trace_scene_zone(m_config);
        if(m_config.uses_stock_stereo()) {
            for(auto& e:m_stock_eye_observations) if(e.witness && !e.live()) {
                m_private_camera_resources.retire_stock_viewport_uploads(e.witness->preparation->source.frame_scope);
                e.reset();
            }
            if(std::ranges::none_of(m_stock_eye_observations,[](const auto& e){return bool(e.witness);})) return;
            if(!submission) {
                for(auto& e:m_stock_eye_observations) if(e.witness) e.evidence.missing_submission();
                return;
            }
            // Stock draws need matrix ownership and allocation isolation,
            // not reconstruction of every private AO/reflection/image edge.
            const bool narrow=!trace && !m_config.stock_eye_gpu_audit && !viewport_trace_enabled();
            PrivateCameraImageDependencies::Report boundary;
            if(narrow) {
                boundary.valid=submission->recordings_current && submission->legacy_sync;
                boundary.submission=submission->sequence;
            } else {
                boundary=m_private_image_dependencies.submitted(*submission,trace || m_config.stock_eye_gpu_audit);
                trace_viewport_submit(*submission,boundary);
            }
            for(auto& e:m_stock_eye_observations) if(e.witness) {
                const bool had_failure=e.witness->input_failure!=nullptr;
                e.evidence.observe(m_private_camera_resources,*submission,boundary,!narrow,&*e.witness,true,narrow);
                // The dispatch can include independent non-camera lanes.
                // Count excluded indices before the image-page mask. This
                // event does not imply a matching draw or XR presentation.
                if(narrow && !submission->original_matrix_writes.empty()) {
                    static unsigned reported{};
                    if(reported<6) for(const auto& [ordinal,writer]:submission->original_matrix_writes) {
                        if(!e.witness->matches(writer.viewport)) continue;
                        const auto excluded=std::count(writer.selectors.begin(),writer.selectors.end(),UINT32_MAX);
                        if(!excluded) continue;
                        ++reported;
                        std::ostringstream line;
                        line<<"Stock matrix index exclusions submit="<<submission->sequence<<" ordinal="<<ordinal
                            <<" frame="<<e.witness->preparation->source.cpu_frame<<" excluded="<<excluded
                            <<" total="<<writer.selectors.size();
                        log::write(log::Level::Info,line.str());
                        break;
                    }
                }
                if(!had_failure && e.witness->input_failure && submission->matrix_input_miss) {
                    const auto& m=*submission->matrix_input_miss;
                    static std::array<unsigned,5> logged{};
                    const auto bucket=m.slot==52 ? 4 : (m.slot==25 ? 2 : 0)+(m.limit ? 1 : 0);
                    if(logged[bucket]<6) {
                        ++logged[bucket];
                        std::ostringstream line;
                        line<<"Stock matrix input rejected submit="<<submission->sequence
                            <<" frame="<<e.witness->preparation->source.cpu_frame
                            <<" binding="<<m.slot<<" cause="<<m.cause
                            <<" allocation="<<m.binding.allocation_generation
                            <<" buffer="<<m.binding.buffer_generation<<" bytes="<<m.binding.memory_offset<<"+"<<m.read_bytes;
                        if(m.slot==52) line<<" count="<<m.value<<" bound="<<m.limit;
                        else if(m.limit) line<<" lane="<<m.lane<<" value="<<m.value<<" bound="<<m.limit;
                        if(m.hazard) line<<" hazard="<<m.hazard<<" generation="<<m.writer_generation
                            <<" range="<<m.conflict_begin<<".."<<m.conflict_end;
                        log::write(log::Level::Info,line.str());
                    }
                }
                if(e.lease && e.witness->matrix_draw.submit)
                    e.lease->note_right(CameraRenderLease::Milestone::Draw);
            }
            return;
        }
        m_private_preceding_color={};
        if(submission) {
            if(alpha_history_enabled()) m_private_image_dependencies.enable_alpha_history(true);
            auto next=m_private_image_dependencies.submitted(*submission,trace || m_config.stock_eye_gpu_audit || m_config.uses_private_stereo(),
                m_private_camera_live_stream.cluster_compute_eye(submission->queue));
            trace_viewport_submit(*submission,next);
            if(trace) log_scene_zone(submission->sequence,next,submission.get());
            if(m_config.private_camera_native_tracking && (m_config.render_mode=="afr" || trace || m_stock_gpu_witness)) {
                m_private_route_evidence.observe(m_private_camera_resources,*submission,next,
                    viewport_trace_enabled() || m_stock_gpu_witness.has_value(),
                    m_stock_gpu_witness ? &*m_stock_gpu_witness : nullptr,m_config.uses_stock_stereo());
                if(m_stock_gpu_witness && !m_config.uses_stock_stereo() && !m_stock_gpu_witness->synchronized_draws.empty())
                    trace_depth_store(*submission,next,&*m_stock_gpu_witness);
            }
            if(next.valid && m_private_image_dependency_report.valid) {
                auto& old=m_private_image_dependency_report;
                m_private_preceding_color.submission=old.submission;
                m_private_preceding_color.valid=true;
                m_private_preceding_color.scene_color=std::move(old.scene_color);
                m_private_preceding_color.attachment_color=std::move(old.attachment_color);
            }
            m_private_image_dependency_report=std::move(next);
            m_private_camera_live_stream.observe_submission(m_private_camera_recordings,m_private_camera_consumers,
                *submission,m_private_image_dependency_report);
        }
        else {
            m_private_route_evidence.missing_submission();
            if(trace) log_scene_zone(0,{});
            m_private_image_dependencies.reset();m_private_image_dependency_report={};
        }
        if(!m_private_image_dependency_report.valid) m_private_camera_recordings.invalidate_image_outputs();
    } catch (...) {reset_private_image_dependencies();}
}

void LayerState::record_stock_matrix_sync(VkCommandBuffer command,PrivateCameraResources::HostReader read,
    PFN_vkCmdPipelineBarrier insert) noexcept try {
    if(!m_config.stock_eye_matrix_sync || !insert) return;
    const auto guard=m_private_camera_resources.lock();
    bool immediate{};
    if(m_private_camera_resources.stock_hud_pending(command,&immediate)) {
        // One verified viewport upload and matrix writer per graded eye. Never
        // infer the eye from present parity or reuse an earlier frame's lens.
        StockHudLens lens{};
        unsigned matches{};
        if(m_config.stock_hud_safe_area && m_config.uses_stock_stereo()) {
            for(auto& e:m_stock_eye_observations) {
                if(!e.matrix_sync || e.hud_claimed || !e.live() || e.witness->validated_writer.submit) continue;
                lens=e.hud;
                e.hud_claimed=true;
                ++matches;
            }
        }
        if(matches!=1) lens={};
        m_private_camera_resources.stock_hud_place(command,lens);
        if(lens.pair) if(auto* xr=stereo_if_started()) xr->note_stock_grade(lens.pair,lens.eye,immediate);
        static unsigned grades{};
        if(m_config.stock_hud_safe_area && (++grades<=4 || grades%900==0)) {
            std::ostringstream message;
            message<<"Stock HUD grade: uploads="<<matches<<" pair="<<lens.pair<<" eye="<<lens.eye;
            log::write(log::Level::Info,message.str());
        }
    }
    auto* witness=m_stock_gpu_witness ? &*m_stock_gpu_witness : nullptr;
    auto* recorded=&m_stock_matrix_sync_recorded;
    std::optional<VkBufferMemoryBarrier> barrier;
    if(m_config.uses_stock_stereo()) {
        for(auto& e:m_stock_eye_observations) if(e.live() && !e.matrix_sync) {
            barrier=m_private_camera_resources.stock_matrix_eye_barrier(command,e.witness->preparation,e.witness->upload,read);
            if(barrier) {witness=&*e.witness;recorded=&e.matrix_sync;break;}
        }
    } else if(witness && !*recorded) {
        barrier=m_private_camera_resources.stock_matrix_eye_barrier(command,witness->preparation,witness->upload,read);
    }
    if(!barrier || !witness) return;
    const auto& s=*witness;
    // The primary command's pool was created on a graphics+compute family.
    constexpr auto src=VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,dst=VK_PIPELINE_STAGE_VERTEX_SHADER_BIT;
    insert(command,src,dst,0,0,nullptr,1,&*barrier,0,nullptr);
    *recorded=true;
    m_private_camera_resources.pipeline_barrier(command,src,dst,0,{},std::span(&*barrier,1),{});
    if(m_config.uses_stock_stereo()) {
        static unsigned recorded{};
        if(++recorded>4 && recorded%300!=0) return;
    }
    std::ostringstream message;
    message<<"Stock eye matrix dependency recorded: scope="<<s.preparation->source.frame_scope
        <<" buffer="<<barrier->buffer<<'+'<<barrier->offset<<':'<<barrier->size;
    log::write(log::Level::Info,message.str());
} catch (...) {}

bool LayerState::recorder_profiling_requested() const noexcept try {
    return !recorder_timing_path().empty();
} catch(...) {return false;}
void LayerState::note_scene_zone_present() noexcept try {
    const bool trace_active=scene_zone_tracing();
    const bool profile=flat_recorder::enabled.load(std::memory_order_relaxed);
    if(!trace_active && !profile) return;
    scene_zone_desktop_presents.fetch_add(1,std::memory_order_relaxed);
    static const bool intervals_only=[] {
        wchar_t flag[2]{};
        return GetEnvironmentVariableW(L"DETROITVR_TRACE_SKINNING_ONLY",flag,2)==1 && flag[0]==L'1';
    }();
    if(!profile && !intervals_only) return;
    using Clock=std::chrono::steady_clock;
    static std::mutex mutex;
    std::scoped_lock guard(mutex);
    static auto last=Clock::now();
    static uint64_t last_present{};
    static unsigned samples{};
    const auto now=Clock::now();
    if(samples>=900 || now-last<std::chrono::seconds(1)) return;
    const auto index=scene_zone_desktop_presents.load(std::memory_order_relaxed);
    static std::ofstream trace(recorder_timing_path().empty() ?
        scene_zone_trace_path().parent_path()/"recorder-timing.jsonl" : recorder_timing_path());
    if(!trace) return;
    LARGE_INTEGER tick{},frequency{};
    QueryPerformanceCounter(&tick); QueryPerformanceFrequency(&frequency);
    trace<<"{\"present\":"<<index<<",\"intervalFrames\":"<<(index-last_present)
        <<",\"intervalMs\":"<<std::chrono::duration<double,std::milli>(now-last).count()
        <<",\"qpcMs\":"<<std::fixed<<double(tick.QuadPart)*1000.0/double(frequency.QuadPart)
        <<",\"phases\":{";
    if(profile) {
        const auto metrics=flat_recorder::take();
        for(size_t n{};n<metrics.size();++n) {
            if(n) trace<<',';
            trace<<'"'<<flat_recorder::names[n]<<"\":{\"ms\":"<<double(metrics[n].nanoseconds)/1'000'000.0
                <<",\"calls\":"<<metrics[n].calls<<'}';
        }
    }
    trace<<"},\"holds\":[";
    if(profile) {
        bool first=true;
        for(const auto& site:m_private_camera_resources.sample_holds()) {
            if(!site.calls) continue;
            if(!first) trace<<',';
            trace<<"{\"line\":"<<site.line<<",\"calls\":"<<site.calls<<",\"ns\":"<<site.ns
                <<",\"max\":"<<site.longest<<'}';
            first=false;
        }
    }
    trace<<"]}\n"<<std::flush;
    last=now; last_present=index;++samples;
} catch(...) {}
bool LayerState::scene_zone_tracing() const noexcept try {
    return trace_scene_zone(m_config);
} catch(...) {return false;}
void LayerState::retire_private_alpha_image(VkImage image) noexcept {
    try {
        auto lock=m_private_camera_resources.lock();
        m_private_image_dependencies.retire_alpha_image(image);
    } catch (...) {}
}
void LayerState::reset_private_image_dependencies() noexcept {
    try {
        auto lock=m_private_camera_resources.lock();
        m_private_route_evidence.reset();
        for(auto& e:m_stock_eye_observations) e.reset();
        {std::scoped_lock state_lock{m_mutex};m_private_prediction.reset();}
        m_private_image_dependencies.reset();m_private_image_dependency_report={};m_private_preceding_color={};
        m_private_camera_recordings.invalidate_image_outputs();
    } catch (...) {}
}
PrivateCameraImageDependencies::Report LayerState::private_image_dependencies_report() {
    auto lock=m_private_camera_resources.lock();return m_private_image_dependency_report;
}

std::optional<PrivateCameraCopySource> LayerState::observe_private_display_present(
    VkQueue queue,const PrivateCameraResources::Submission::Acquisition& target,std::span<const VkSemaphore> waits,
    bool private_requested,bool exact_boundary,std::optional<PrivateNativeRouteEvidence::Prediction>& prediction,
    const std::optional<StockAfrCamera::Target>& stock_target,
    std::optional<StockAfrCamera::Ready>& stock_result) noexcept {
    try {
        auto lock=m_private_camera_resources.lock();
        flat_recorder::Scope timing(flat_recorder::Phase::DisplayProof);
        const auto journal=m_private_camera_resources.finish_draw_window(queue,exact_boundary ? &target : nullptr);
        // Inspect the GPU evidence and consume the reservation under the same
        // resource lock as the draw-window boundary. An upload is not a draw.
        if(stock_target && m_config.uses_stock_stereo()) {
            const NativeCameraPreparation* left{};
            for(const auto& e:m_stock_eye_observations) if(e.live() && e.witness->matrix_draw.submit) {
                const auto* p=e.witness->preparation.get();
                if(p->state.applied_placement_eye==0 && (!left || p->source.frame_scope<left->source.frame_scope)) left=p;
            }
            stock_result=m_stock_afr_camera.take(*stock_target,left);
            m_stock_afr_camera.update_target(*stock_target);
        }
        auto* stock_frame=stock_result ? &*stock_result : nullptr;
        const auto latest=m_private_camera_resources.last_submission();
        const bool stock_only=m_config.uses_stock_stereo();
        const bool isolated_tail=stock_only && !private_requested && stock_frame && journal.stock_display;
        const auto& submission=isolated_tail ? journal.stock_display : latest;
        std::optional<PrivatePresentedColor> presented_color;
        const bool check_presented_color=exact_boundary && (private_requested || scene_zone_tracing() ||
            m_stock_gpu_witness || stock_frame || m_config.uses_stock_stereo());
        const auto route=submission ? private_camera_display_route(*submission,queue,target,
            stock_only ? nullptr : &m_private_image_dependency_report,stock_only ? nullptr : &m_private_preceding_color,
            check_presented_color ? &presented_color : nullptr) : std::nullopt;
        const auto source=route ? private_camera_copy_source(*route,*submission,waits) : std::nullopt;
        const auto warmup_stage=m_private_route_evidence.stage();
        std::optional<bool> terminal_ready;
        const auto terminal_wait_linked=[&] {
            if(!terminal_ready)
                terminal_ready=presented_color && submission && private_present_color_ready(*presented_color,*submission,waits);
            return *terminal_ready;
        };
        if(m_config.uses_stock_stereo()) {
            if(!stock_frame && exact_boundary && submission && target.sequence%600==0) {
                std::ostringstream line;
                line<<"Stock panel endpoint: acquisition="<<target.sequence<<" linked="<<terminal_wait_linked();
                if(!presented_color) describe_stock_endpoint(line,*submission,target);
                log::write(log::Level::Info,line.str());
            }
            static size_t reported_buffer_band{};
            const auto band=journal.peak_buffers/4096;
            if(band>reported_buffer_band)
                log::write(log::Level::Info,"Stock AFR buffer inventory: live="+std::to_string(journal.live_buffers)+
                    " peak="+std::to_string(journal.peak_buffers));
            reported_buffer_band=band;
            static size_t reported_page_band{};
            if(journal.descriptor_peak_pages/16384>reported_page_band) {
                reported_page_band=journal.descriptor_peak_pages/16384;
                log::write(log::Level::Info,"Stock AFR descriptor inventory: live="+std::to_string(journal.descriptor_pages)+
                    " peak="+std::to_string(journal.descriptor_peak_pages)+" sparse="+std::to_string(journal.descriptor_sparse_pages)+
                    " table="+std::to_string(journal.descriptor_table_pages));
            }
            if(journal.observer_failed || journal.sync_suspended) {
                static bool logged{};
                if(!logged) {
                    logged=true;
                    const auto site=journal.observer_failed ? journal.observer_failure : journal.sync_suspension;
                    std::string_view file{site.file_name()};
                    log::write(log::Level::Warning,"Stock AFR recorder stopped: "+
                        std::string(file.substr(file.find_last_of("/\\")+1))+":"+std::to_string(site.line())+
                        " buffers="+std::to_string(journal.live_buffers)+" peakBuffers="+std::to_string(journal.peak_buffers)+
                        " sparse="+std::to_string(journal.descriptor_sparse_pages)+" table="+std::to_string(journal.descriptor_table_pages));
                }
            }
            const char* reject=nullptr;
            const char* writer_reason=nullptr;
            const char* input_failure=nullptr;
            uint32_t missing_slot{};
            if(stock_frame) {
                const auto eye=std::ranges::find_if(m_stock_eye_observations,[&](const auto& e) {
                    return e.witness && e.witness->preparation==stock_frame->preparation;
                });
                if(stock_frame->rejection) reject=stock_frame->rejection;
                else if(!stock_frame->preparation) reject="native-viewport";
                else if(eye==m_stock_eye_observations.end() || !eye->live() ||
                    eye->witness->preparation->state.applied_placement_eye!=stock_frame->receipt.eye ||
                    eye->witness->upload!=stock_frame->upload) reject="viewport-upload";
                else if(!terminal_wait_linked()) {
                    reject="terminal-present-wait";
                    // A missed left revokes the following right. Diagnose
                    // the first failure, not just the resulting upload miss.
                    static uint64_t last_miss{};
                    if(!last_miss || target.sequence<last_miss || target.sequence-last_miss>=60) {
                        last_miss=target.sequence;
                        std::ostringstream line;
                        line<<"Stock AFR terminal miss: pair="<<stock_frame->receipt.pair
                            <<" eye="<<unsigned(stock_frame->receipt.eye)<<" acquisition="<<target.sequence
                            <<" exact="<<exact_boundary<<" anchored="<<journal.anchored
                            <<" journal="<<journal.matching_submit<<" last="<<(latest ? latest->sequence : 0)
                            <<" sameQueue="<<bool(latest && latest->queue==queue)<<" tail="<<isolated_tail
                            <<" waits="<<waits.size()<<" store="<<(presented_color ? presented_color->store.submit : 0)
                            <<" layout="<<(presented_color ? int(presented_color->layout) : -1)
                            <<" reason="<<(journal.first_rejection ? journal.first_rejection : "none");
                        if(submission) {
                            line<<" current="<<submission->recordings_current
                                <<" complete="<<submission->acquisitions_complete<<" targets="<<submission->acquisitions.size()
                                <<" ops="<<submission->execution_order.size()<<" signals=";
                            for(const auto& batch:submission->batches) line<<batch.signals.size()<<':';
                            if(!presented_color) describe_stock_endpoint(line,*submission,target);
                        }
                        log::write(log::Level::Info,line.str());
                    }
#ifdef DETROITVR_PROFILE
                    // Distinguish a different final submission from a missing
                    // store or an unsatisfied wait. Never substitute a submit.
                    DVR_EVENT({
                        char line[320]{};
                        const int n=std::snprintf(line,sizeof(line),
                            "AFR terminal pair=%llu eye=%u acquire=%llu journal=%llu latest=%llu sameQueue=%d tail=%d "
                            "exact=%d current=%d complete=%d store=%llu layout=%llu waits=%zu",
                            static_cast<unsigned long long>(stock_frame->receipt.pair),
                            static_cast<unsigned>(stock_frame->receipt.eye),
                            static_cast<unsigned long long>(target.sequence),
                            static_cast<unsigned long long>(journal.matching_submit),
                            static_cast<unsigned long long>(latest ? latest->sequence : 0),
                            latest && latest->queue==queue,isolated_tail,exact_boundary,
                            submission && submission->recordings_current,submission && submission->acquisitions_complete,
                            static_cast<unsigned long long>(presented_color ? presented_color->store.submit : 0),
                            static_cast<unsigned long long>(presented_color ? presented_color->layout_ready.submit : 0),
                            waits.size());
                        if(n>0 && size_t(n)<sizeof(line)) TracyMessage(line,size_t(n));
                    });
#endif
                }
                else if(journal.observer_failed || journal.sync_suspended || !journal.anchored ||
                    journal.matching_submit!=presented_color->store.submit) reject="submit-window";
                else {
                    const auto& s=*eye->witness;
                    const auto q=reinterpret_cast<uintptr_t>(queue);
                    const auto& c=s.writer_conflict;
                    static unsigned conflicts_logged{};
                    if(c.reason && conflicts_logged<6) {
                        ++conflicts_logged;
                        log::write(log::Level::Info,std::string("Stock AFR matrix conflict=")+c.reason+
                            " allocation="+std::to_string(c.allocation_generation)+
                            " buffer="+std::to_string(c.buffer_begin)+"+"+std::to_string(c.buffer_bytes)+
                            " image="+std::to_string(c.image_generation)+" page="+std::to_string(c.image_begin)+
                            ".."+std::to_string(c.image_end)+" granularity="+std::to_string(c.granularity)+
                            " binding="+std::to_string(c.binding.offset)+"+"+std::to_string(c.binding.size)+
                            " tiling="+std::to_string(c.binding.tiling)+
                            " size="+std::to_string(c.extent.width)+"x"+std::to_string(c.extent.height)+
                            " usage="+std::to_string(c.usage)+" drawSubmit="+std::to_string(s.matrix_draw.submit));
                    }
                    if(!s.validated_writer.submit || s.validated_writer.queue!=q) {
                        reject="matrix-writer";
                        writer_reason=s.rejection ? s.rejection :
                            (s.submitted_upload.submit ? "writer-validation" : "no-current-upload");
                        input_failure=s.input_failure;
                        missing_slot=s.missing_slot;
                    }
                    else if(!s.matrix_draw.submit || s.matrix_draw.queue!=q ||
                        s.matrix_draw.submit>presented_color->store.submit) reject="matrix-reader";
                    else if(!journal.contains_draw(s.matrix_draw.submit)) reject="stale-matrix-draw";
                    else if(single_display(stock_display_launch.load(std::memory_order_relaxed)) &&
                        (!s.atlas_reader.submit || s.atlas_schedule!=stock_frame->receipt.pose.schedule ||
                         s.atlas_reader.queue!=q || s.atlas_reader.submit>presented_color->store.submit ||
                         !journal.contains_draw(s.atlas_reader.submit))) reject="unpaired-atlas-reader";
                    else {
                        auto& receipt=stock_frame->receipt;
                        receipt.queue=q;
                        receipt.submit_sequence=presented_color->store.submit;
                        receipt.swapchain=reinterpret_cast<uintptr_t>(target.swapchain);
                        receipt.swapchain_generation=target.generation;
                        receipt.acquire_sequence=target.sequence;
                        receipt.image=reinterpret_cast<uintptr_t>(target.image);
                        receipt.image_index=target.index;
                        receipt.width=presented_color->image.extent.width;
                        receipt.height=presented_color->image.extent.height;
                        receipt.format=static_cast<uint32_t>(presented_color->image.format);
                        receipt.image_generation=presented_color->image.image_generation;
                        receipt.output_execution=presented_color->layout_ready.execution;
                        receipt.stock_matrix_writer={q,s.validated_writer.submit,s.validated_writer.execution};
                        const auto& draw=single_display(stock_display_launch.load(std::memory_order_relaxed)) ?
                            s.atlas_reader : s.matrix_draw;
                        receipt.stock_world_draw={q,draw.submit,draw.execution};
                        if(m_config.stock_taa_current_color && journal.complete &&
                           (++m_stock_taa_windows<=10 || m_stock_taa_windows%600<5)) {
                            const auto& t=journal.taa;
                            std::ostringstream msg;
                            msg<<"Stock AFR TAA submitted window="<<m_stock_taa_windows<<" eye="<<receipt.eye
                               <<" current="<<journal.stock_taa_current<<" native="<<journal.stock_taa_native
                               <<" centerDepth="<<journal.stock_taa_depth
                               <<" areaColor="<<journal.stock_taa_area
                               <<" schedule="<<receipt.pose.schedule<<" tick="<<receipt.engine_frame
                               <<" world="<<s.matrix_draw.submit<<" taa="<<t.submit<<':'<<t.execution
                               <<" queueMatch="<<(t.queue==queue)<<" grade="<<t.grade_submit<<':'<<t.grade
                               <<" direct="<<t.direct_grade<<" final="<<receipt.submit_sequence
                               <<" focus="<<t.focus_in<<':'<<t.focus_out<<" gradeIn="<<t.grade_in
                               <<" bloom="<<t.bloom_in<<':'<<t.bloom_out
                               <<" bindings="<<t.buffers<<':'<<t.images<<" layout="<<t.layout<<" fixed="<<t.fixed
                               <<" missing="<<(t.rejection ? t.rejection : "-")<<':'<<t.missing
                               <<" ubo="<<t.ubo<<':'<<t.offset<<" set="<<t.descriptor
                               <<" size="<<t.width<<'x'<<t.height<<" groups="<<t.groups_x<<'x'<<t.groups_y
                               <<" in=";
                            for(auto id:t.inputs) msg<<id<<',';
                            msg<<" out=";
                            for(auto id:t.outputs) msg<<id<<',';
                            log::write(log::Level::Info,msg.str());
                        }
                        if(isolated_tail) {
                            static unsigned reports{};
                            if(reports++<8) log::write(log::Level::Info,
                                "Stock AFR certified across independent tail: store="+std::to_string(receipt.submit_sequence)+
                                " sameQueue="+std::to_string(latest->queue==queue)+
                                " latest="+std::to_string(latest->sequence)+" acquire="+std::to_string(target.sequence));
                        }
                    }
                }
                if(stock_frame->preparation) {
                    m_private_camera_resources.retire_stock_viewport_uploads(stock_frame->preparation->source.frame_scope);
                    if(eye!=m_stock_eye_observations.end()) eye->reset();
                }
            }
            static std::string last_stage;
            if(stock_frame) {
                std::string stage=reject ? reject : "certified";
                if(writer_reason) stage+=":"+std::string(writer_reason);
                if(input_failure) stage+=":B"+std::to_string(missing_slot)+":"+input_failure;
                if(last_stage!=stage) {
                    last_stage=stage;
                    log::write(log::Level::Info,"Stock AFR present stage="+last_stage);
                }
            }
            return {};
        }
        if(m_stock_gpu_witness && exact_boundary) {
            const auto& s=*m_stock_gpu_witness;
            const bool color_link=route && s.contributes_to(*route) && terminal_wait_linked() &&
                presented_color->store==route->store && presented_color->layout_ready==route->layout_ready;
            if(++m_stock_gpu_presents==8 || color_link) {
                std::ostringstream message;
                const auto& diagnostics=m_private_route_evidence.depth_diagnostic();
                const auto& rejects=m_private_route_evidence.submit_rejections();
                const auto depth=s.depth_stores.empty() ? PrivateCameraImageDependencies::Operation{} :
                    s.depth_stores.front().operation;
                message<<"Stock eye GPU audit: scope="<<s.preparation->source.frame_scope
                    <<" writer_submit="<<s.submitted_upload.submit<<':'<<s.submitted_upload.execution
                    <<" validated_writer="<<s.validated_writer.submit<<':'<<s.validated_writer.execution
                    <<" observed_reads="<<s.observed_read_count
                    <<" first_exact_reader="<<s.first_exact_reader.submit<<':'<<s.first_exact_reader.execution
                    <<" reader_on_writer_queue="<<(s.first_exact_reader.submit && s.first_exact_reader.queue==s.submitted_upload.queue)
                    <<" matrix_draw="<<s.matrix_draw.submit<<':'<<s.matrix_draw.execution
                    <<" depth_store="<<depth.submit<<':'<<depth.execution<<" depth_versions="<<s.depth_stores.size()
                    <<" tagged_depth_passes="<<s.depth_pass_traces
                    <<" ao_input_draw="<<s.ao_draw.submit<<':'<<s.ao_draw.execution
                    <<" world_color_stores="<<s.world_stores.size()<<" color_ancestry="<<color_link
                    <<" rejection="<<(s.rejection ? s.rejection : "none")
                    <<" submit_gap="<<(rejects.count ? rejects.causes[0].reason : "none")
                    <<" read_no_visibility="<<diagnostics.read_no_visibility
                    <<" read_unowned_lanes="<<diagnostics.read_unowned_lanes
                    <<" matrix_barrier_recorded="<<m_stock_matrix_sync_recorded
                    <<" terminal_present_wait_link="<<terminal_wait_linked();
                if(const auto& j=s.depth_failure)
                    message<<" tagged_depth_failure="<<PrivateNativeRouteEvidence::depth_failure_name(j->reason)
                        <<" depth_rejected_store="<<j->store.submit<<':'<<j->store.execution<<':'<<j->version
                        <<" depth_rejected_draw="<<j->draw.submit<<':'<<j->draw.execution;
                message<<"; image dependencies are not pixel or stereo proof";
                log::write(log::Level::Info,message.str());
                log_stock_matrix_sync(target.sequence,diagnostics);
                m_stock_gpu_witness.reset();
            }
        }
        if(private_requested && exact_boundary &&
            (journal.walking_draw || (journal.packed_writer_draws && journal.indexed_camera_inputs))) {
            const auto& d=m_private_route_evidence.depth_diagnostic();
            const auto& join=d.first_draw_failure ? d.first_draw_failure : d.first_store_failure;
            const auto bucket=d.indexed_joins ? 36u : d.indexed_reads ? 37u : d.indexed_writes ? 38u :
                d.indexed_draws ? 39u : join ? static_cast<unsigned>(join->reason) :
                d.owned_stores ? 32u : d.missing_submits ? 33u : d.reported_stores ? 34u : 35u;
            const auto bit=uint64_t{1}<<bucket;
            const bool periodic=viewport_trace_enabled() && target.sequence%120==0;
            if((periodic || !(m_private_depth_diagnostics_seen&bit)) && terminal_wait_linked()) {
                log_native_depth_join(target.sequence,*presented_color,d);
                log_stock_matrix_sync(target.sequence,d);
                m_private_depth_diagnostics_seen|=bit;
            }
        }
        const auto& rejected_submits=m_private_route_evidence.submit_rejections();
        if(private_requested && (journal.packed_writer_draws || journal.indexed_camera_inputs)) {
            for(size_t i{};i<rejected_submits.count && m_private_world_rejection_count<m_private_world_rejections.size();++i) {
                const auto& cause=rejected_submits.causes[i];
                const auto end=m_private_world_rejections.begin()+m_private_world_rejection_count;
                if(std::none_of(m_private_world_rejections.begin(),end,[&](const auto& seen){return seen.same_cause(cause);})) {
                    m_private_world_rejections[m_private_world_rejection_count++]=cause;
                    log_native_submit_rejection(target.sequence,cause,m_private_camera_resources);
                }
            }
        }
        const bool flat_verify=scene_zone_tracing() && m_config.private_camera_native_tracking;
        auto observed=m_stock_gpu_witness ? std::optional<PrivateNativeRouteEvidence::Prediction>{} :
            m_private_route_evidence.finish(queue,(private_requested || flat_verify) && exact_boundary && route ? &*route : nullptr,
                submission.get(),waits);
        const bool flat_route_verified=flat_verify && observed.has_value();
        if(private_requested) prediction=std::move(observed);
        using Phase=PrivateCameraLiveStream::State;
        const auto phase=private_requested ? m_private_camera_live_stream.status().state : Phase::Idle;
        const bool attempting=phase==Phase::AwaitingProducer || phase==Phase::Recording || phase==Phase::AwaitingImage;
        const auto resolution=attempting
            ? m_private_camera_live_stream.resolve_present(m_private_camera_resources,m_private_camera_recordings,
                m_private_camera_consumers,source ? &*route : nullptr,submission.get(),waits)
            : PrivateCameraLiveStream::PresentResolution{};
        const auto rejection=resolution.rejection;
        const bool linked=resolution.copy.has_value();
        // Once replacement is active, its verified graph supersedes the
        // warm-up route; never require the displaced commands to execute too.
        if(exact_boundary && linked && resolution.applied_preparation && resolution.verified_compute) {
            const auto& p=*resolution.applied_preparation;
            if(p.state.display_camera && p.state.display_camera->matches(p.source.frontend,p.source.camera,p.source.cpu_frame)) {
                const auto& image=resolution.copy->image;
                prediction=PrivateNativeRouteEvidence::Prediction{{p.source,*p.state.display_camera,p.state.history_reset_before!=0},
                    {1,target.generation,queue,target.swapchain,image.extent.width,image.extent.height,
                        static_cast<uint32_t>(image.format),resolution.verified_compute}};
            }
        }
        const auto output=private_requested ? resolution.copy : source;
        int missing_inputs{};
        if(route) for(const auto& edge:route->upstream_color) missing_inputs+=std::popcount(edge.unresolved_auxiliary_mask);
        const int status=route ? 1 + (route->input_dependency ? 2 : 0) + (route->covers_output() ? 4 : 0) +
            8*static_cast<int>(route->upstream_color.size()) +
            512*static_cast<int>(route->upstream_attachments.size()) + (source ? 32768 : 0) + 65536*missing_inputs +
            (linked ? 1<<25 : 0) + (static_cast<int>(rejection)<<26) : 0;
        if(private_requested && !m_logged_walking_draw && journal.walking_draw) {
            const auto& draw=*journal.walking_draw;
            std::ostringstream text;
            text<<"Walking reference shader pair and draw arguments observed; not an eye receipt. queue="<<draw.queue
                <<" submit="<<draw.submit<<" command="<<draw.command<<" generation="<<draw.recording
                <<" execution="<<draw.execution<<" fixed_bindings="<<draw.fixed_bindings
                <<" inherited="<<draw.inherited<<" render_pass="<<draw.render_pass;
            if(draw.depth_image)
                text<<" depth_image="<<draw.depth_image<<" depth_generation="<<draw.depth_generation;
            log::write(log::Level::Info,text.str());
            m_logged_walking_draw=true;
        }
        if(private_requested && !m_logged_density_dispatch && journal.density_dispatch) {
            const auto& d=*journal.density_dispatch;
            std::ostringstream detail;
            detail<<"Native AFR density dispatch recorded (not submit proof): acquire="<<target.sequence
                <<" command="<<d.command<<" recording="<<d.recording<<" event="<<d.event
                <<" set0="<<d.attempted_set<<" set0_expected_layout="<<d.expected_layout
                <<" bind_failure="<<(d.bind_failure ? d.bind_failure : "none")
                <<" buffer_failure="<<(d.buffers.reason ? d.buffers.reason : "none")
                <<" buffer_binding="<<d.buffers.binding
                <<" image_failure="<<(d.images.reason ? d.images.reason : "none")
                <<" image_binding="<<d.images.binding
                <<m_private_camera_resources.descriptor_rejection_inventory(d.attempted_set,d.expected_layout);
            log::write(log::Level::Info,detail.str());
            m_logged_density_dispatch=true;
        }
        const std::string_view stage=prediction || flat_route_verified ? "present-candidate" : warmup_stage;
        if(++m_private_display_samples!=1 && status==m_private_display_status &&
            stage==m_private_display_stage && m_private_display_samples%120) return output;
        m_private_display_status=status;
        m_private_display_stage=stage;
        std::ostringstream message;
        if(private_requested && m_config.render_mode=="afr")
            message << "Native AFR route=" << stage
                << " shaders=" << (!m_config.private_camera_zone_shader_pack.empty()) << " precise="
                << m_private_camera_dispatch.precise_coverage_enabled << " independent_blend="
                << m_private_camera_dispatch.independent_blend_enabled << "; ";
        if(flat_verify) message<<"Flat native route="<<stage<<"; ";
        message << "Private display endpoint status=" << (route ? "matched" : "unresolved")
            << " present_image=" << target.image << " image_index=" << target.index << " acquire=" << target.sequence;
        if(check_presented_color) {
            message << " terminal_color=" << (terminal_wait_linked() ? "wait-linked" : presented_color ? "store-only" : "unobserved");
            if(presented_color) message << " terminal_submit=" << presented_color->store.submit
                << " terminal_store=" << presented_color->store.execution;
        }
        if(private_requested || scene_zone_tracing()) {
            message << " draw_submit_window=" << (journal.complete ? "observed" : "incomplete")
                << " journal_mode=" << (journal.retains_submits ? "full" : "compact")
                << " original_submits=" << journal.original_submits
                << " acquired_submit=" << journal.matching_submit
                << " fixed_draw_bindings=" << journal.fixed_candidates << '/' << journal.candidates;
            message << " allocated=" << journal.allocated << " begun=" << journal.begun << " ended=" << journal.ended
                << " indexed_game_draws=" << journal.indexed_draws << " bound_indexed=" << journal.indexed_pipelines
                << " camera_vertex_matches=" << journal.indexed_camera_inputs << " packed_writer_matches=" << journal.packed_writer_draws
                << " cmd_wait_events=" << journal.wait_commands << " unresolved_waits=" << journal.unresolved_waits
                << " descriptor_elements=" << journal.descriptor_elements << " descriptor_pages=" << journal.descriptor_pages
                << " descriptor_peak_pages=" << journal.descriptor_peak_pages
                << " storage_taint_walks=" << journal.storage_taint_walks << " storage_taint_reuses=" << journal.storage_taint_reuses;
            if(!journal.complete) {
                message << " journal_enabled=" << journal.journal_enabled << " anchored=" << journal.anchored
                    << " submit_import_forwards=" << journal.import_forwards << " submit_prepare_calls=" << journal.prepare_calls
                    << " first_submit_reject=" << (journal.first_rejection ? journal.first_rejection : "none")
                    << " resource_failed=" << journal.observer_failed << " sync_suspended=" << journal.sync_suspended;
                const auto site=[&](const char* label,std::source_location where) {
                    if(!where.line()) return;
                    const std::string_view file{where.file_name()};
                    message << ' ' << label << '=' << file.substr(file.find_last_of("/\\")+1) << ':' << where.line();
                };
                if(journal.stale.reason) {
                    message << " stale=" << journal.stale.reason << " command=" << journal.stale.owner
                        << " generation=" << journal.stale.generation;
                    site("stale_site",journal.stale.site);
                }
                site("first_resource_failure",journal.observer_failure);
                site("first_sync_suspension",journal.sync_suspension);
            }
        }
        if(route) {
            message << " source_image=" << route->input.image << " source_generation=" << route->input.image_generation
                << " pipeline=" << route->pipeline << " submit=" << route->draw.submit << " command=" << route->draw.command
                << " recording=" << route->draw.recording << " draw_event=" << route->draw.event << " store_event=" << route->store.event
                << " source_visibility=" << (route->input_dependency!=0)
                << " verified_scene_color_edges=" << route->upstream_color.size()
                << " attachment_load_store_edges=" << route->upstream_attachments.size()
                << " unresolved_postprocess_inputs=" << missing_inputs;
            for(const auto& edge:route->upstream_color) if(edge.unresolved_auxiliary_mask)
                message << " missing_set0[" << edge.output.operation.submit << ':' << edge.output.operation.event
                        << "]=0x" << std::hex << edge.unresolved_auxiliary_mask << std::dec;
        }
        message << " raster_extent=" << (route && route->raster_extent_matches ? "matched" : "unproven")
            << " display_geometry=" << (route && route->covers_output() ? "matched" : "unproven")
            << " present_wait_link=" << (source ? "matched" : "unproven")
            << " graph_rejection=" << static_cast<unsigned>(rejection)
            << " upstream_camera=" << (linked ? "linked" : "unproven") << " stereo_receipt=" << linked;
        log::write(log::Level::Info,message.str());
        return output;
    } catch (...) {return {};}
}

const Config& LayerState::config() {
    // The config never changes after initialization; live controls own their
    // own mutable state. Avoid the shared state lock at each Vulkan call.
    if (m_config_loaded.load(std::memory_order_acquire)) return m_config;
    std::scoped_lock lock{m_mutex};
    if (!m_config_loaded.load(std::memory_order_relaxed)) {
        if(const auto& arm=scene_zone_local_arm();!arm.empty()) {
            // Steam owns the relaunch environment. This profile belongs only
            // to the explicitly staged copy, never the installed layer.
            if(scene_zone_game_process()) {
                m_config.enabled=true;
                m_config.runtime="openxr";
                m_config.private_camera_resource_tracking=true;
                m_config.live_hotkeys=false;
                m_config.source_path=arm;
            }
        } else m_config=load_config_from_environment();
        if(m_config.enabled && m_config.uses_openxr() && m_config.render_mode=="afr" &&
            m_config.private_camera_zone_shader_pack.empty() && !layer_directory().empty()) {
            const auto pack=layer_directory()/L"stereo-shaders";
            std::error_code ec;
            if(std::filesystem::is_regular_file(pack/L"reflection-validity.spv",ec))
                m_config.private_camera_zone_shader_pack=pack;
        }
        m_live_controls.configure({m_config.openxr_ui_safe_fraction,m_config.openxr_ui_quad_distance,
            m_config.openxr_ui_quad_width,m_config.openxr_ui_quad_vertical_offset},m_config.stock_hud_safe_area);
        if(m_config.uses_stock_stereo() && m_config.stock_settings_menu && m_config.live_hotkeys) {
            wchar_t name[1024]{};
            auto n=GetEnvironmentVariableW(L"DETROITVR_PREFERENCES",name,DWORD(std::size(name)));
            if(n && n<std::size(name)) {
                const std::filesystem::path path(name);
                wchar_t id[17]{};
                const auto len=GetEnvironmentVariableW(L"DETROITVR_PROFILE_ID",id,DWORD(std::size(id)));
                const bool epic_sim=GetEnvironmentVariableW(L"DETROITVR_EPIC_SIMULATOR",nullptr,0)!=0;
                const bool epic_wmr=GetEnvironmentVariableW(L"DETROITVR_EPIC_WMR",nullptr,0)!=0;
                const bool epic_xr=GetEnvironmentVariableW(L"DETROITVR_EPIC_OPENXR",nullptr,0)!=0;
                if(len<std::size(id) && path.is_absolute() && path.parent_path()==m_config.source_path.parent_path() &&
                   preferences::accepts_profile(path.filename().native(),{id,len},epic_sim,epic_wmr,epic_xr)) {
                    m_preference_path=path;
                    if(auto p=preferences::load(path)) {
                        m_live_controls.restore(*p);
                        log::write(log::Level::Info,"Restored DetroitVR settings: "+path.filename().string());
                    } else {
                        std::error_code ec;
                        if(std::filesystem::exists(path,ec) || ec) {
                            m_preference_path.clear();
                            log::write(log::Level::Warning,"Unreadable DetroitVR preferences; using defaults without overwriting");
                        } else if(len && !epic_xr) {
                            // Seed a new model from the old generic settings, never WMR or the simulator.
                            if(auto seed=preferences::load(path.parent_path()/L"Preferences-OpenXR.ini"))
                                m_live_controls.restore(*seed);
                        }
                    }
                }
            }
        }
        if(m_config.uses_stock_stereo()) {
            const auto framing=m_live_controls.preferences().current.framing;
            log::write(log::Level::Info,framing==StockFraming::Full ? "Startup 3D framing: Full lens" :
                framing==StockFraming::Fitted ? "Startup 3D framing: Fitted" : "Startup 3D framing: Wide");
        }
        if(m_config.uses_stock_stereo() && m_config.stock_taa_current_color) {
            // Resolve the launch profile once, before any shader or swapchain.
            // A saved setting may opt out of a capability, never opt into it.
            const auto enabled=[](const wchar_t* key) {
                wchar_t value[2]{};
                return GetEnvironmentVariableW(key,value,2)==1 && value[0]==L'1';
            };
            wchar_t manifest[1024]{};
            const auto len=GetEnvironmentVariableW(L"XR_RUNTIME_JSON",manifest,1024);
            m_stock_center_depth=enabled(L"DETROITVR_SIMULATOR_CENTER_DEPTH") &&
                enabled(L"SIMXR_AUTOMATION_ONLY") && len && len<1024 &&
                std::wstring_view(manifest,len).ends_with(L"\\openxr_simulator.json");
            if(!m_preference_path.empty() && m_config.stock_spectator_left && m_config.stock_disable_dof) {
                m_live_controls.enable_render_page(m_stock_center_depth,true);
                const auto& r=m_live_controls.preferences().rendering;
                m_eye_scale=r.eye_scale;
                m_config.stock_spectator_left=!r.unmirrored;
                m_config.stock_disable_dof=!r.original_dof;
                m_stock_center_depth&=!r.original_depth;
                log::write(log::Level::Info,std::string("Stock rendering: spectator=")+
                    (r.unmirrored ? "engine" : "left")+" dof="+(r.original_dof ? "engine" : "sharp")+
                    " depth="+(m_stock_center_depth ? "center" : "original"));
            }
        }
        m_stereo_frames.configure(m_config.render_mode == "same_state" ? StereoMethod::SameState :
            m_config.render_mode == "afr" ? StereoMethod::Afr : StereoMethod::Mono);
        const auto stock_probe=StockNativeEyeProbe::parse(m_config.stock_eye_probe);
        if(stock_probe!=StockNativeEyeProbe::Mode::Off) {
            const auto trigger=m_config.source_path.parent_path()/L"stock-eye.trigger";
            arm_private_native_camera_observer(m_config.stock_eye_gpu_audit ? &m_private_camera_resources : nullptr,
                [this,stock_probe,trigger](const auto& frame,auto& pose) {
                    const uint64_t now=GetTickCount64();
                    auto last=m_stock_eye_trigger_poll.load(std::memory_order_relaxed);
                    if(!m_stock_eye_triggered.load(std::memory_order_relaxed) && now>=last && now-last>=250 &&
                        m_stock_eye_trigger_poll.compare_exchange_strong(last,now,std::memory_order_relaxed)) {
                        std::error_code error;
                        if(std::filesystem::is_regular_file(trigger,error))
                            m_stock_eye_triggered.store(true,std::memory_order_relaxed);
                    }
                    return (m_stock_eye_triggered.load(std::memory_order_relaxed) || stock_probe_chord_down()) &&
                        m_stock_eye_probe.begin(stock_probe,frame,pose);
                },[this](const auto& frame,const auto& pose) {
                    const bool failed=m_stock_eye_probe.finish(frame,pose);
                    if(failed) log_openxr_startup(log::Level::Warning,
                        "Stock eye probe: native request retired without a verified visibility result.");
                    return true;
                },[this](const auto& preparation) {return m_stock_eye_probe.owns(preparation);},
                [this](const auto& request,const auto& applied) {
                    const bool ok=m_stock_eye_probe.complete(request,applied);
                    if(ok) log_openxr_startup(log::Level::Info,
                        "Stock eye probe: native placement, viewport append and original visibility drain matched.");
                    return ok;
                },[this](const auto& input) {
                    auto request=m_stock_eye_probe.claim(input);
                    if(request.lease) log_openxr_startup(log::Level::Info,
                        "Stock eye probe: selected one early primary-camera request; not render proof.");
                    return request;
                },[this](const auto& table,const auto& upload,const auto&) {
                    NativeCameraPreparations::Snapshot applied;
                    const auto proof=m_stock_eye_probe.uploaded(table,m_config.stock_eye_gpu_audit ? &applied : nullptr);
                    if(proof==StockNativeEyeProbe::Upload::None) return;
                    if(applied) {
                        auto guard=m_private_camera_resources.lock();
                        m_private_route_evidence.reset();
                        m_stock_gpu_witness=PrivateNativeRouteEvidence::StockWitness{std::move(applied),upload};
                        m_stock_gpu_presents=0;
                        m_stock_matrix_sync_recorded=false;
                    }
                    std::ostringstream message;
                    message<<"Stock eye probe: selected render view reached native upload. visibility="
                        <<(proof==StockNativeEyeProbe::Upload::RenderAndVisibility ? "matched" : "unproven")
                        <<" frame_scope="<<table.frame_scope<<" buffer=0x"<<std::hex<<upload.buffer<<std::dec
                        <<" offset="<<upload.offset<<" bytes="<<upload.written_size<<"; GPU consumption not yet proven.";
                    log_openxr_startup(log::Level::Info,message.str());
                },[this](const auto& camera,const auto& pose,const auto& authored,uint8_t,auto&) {
                    const auto view=StockNativeRenderView::yaw(authored,pose);
                    return view && m_stock_eye_probe.reserve_renderer(camera,pose,*view) ? view : std::nullopt;
                });
            log_openxr_startup(log::Level::Info,
                "Stock eye probe: desktop only. Use the one-shot trigger in walking gameplay.");
        } else if(m_config.enabled && m_config.uses_openxr() && m_config.uses_stock_stereo()) {
            wchar_t hold_flag[2]{};
            const bool hold=GetEnvironmentVariableW(L"DETROITVR_HOLD_STOCK_AFR",hold_flag,2)==1 && hold_flag[0]==L'1';
            const auto gate=m_config.source_path.parent_path()/L"stock-afr.trigger";
            arm_private_native_camera_observer(&m_private_camera_resources,
                [this,hold,gate](const auto& frame,auto& pose) {
                    if(hold && !m_stock_eye_triggered.load(std::memory_order_relaxed)) {
                        const uint64_t now=GetTickCount64();
                        auto last=m_stock_eye_trigger_poll.load(std::memory_order_relaxed);
                        if(now>=last && now-last>=250 &&
                            m_stock_eye_trigger_poll.compare_exchange_strong(last,now,std::memory_order_relaxed)) {
                            std::error_code error;
                            if(std::filesystem::is_regular_file(gate,error))
                                m_stock_eye_triggered.store(true,std::memory_order_relaxed);
                        }
                        if(!m_stock_eye_triggered.load(std::memory_order_relaxed)) return false;
                    }
                    auto* runtime=stereo_if_started();
                    return runtime && m_private_camera_resources.stock_binary_sync_active() &&
                        m_stock_afr_camera.begin(*runtime,frame,pose);
                },[this](const auto& frame,const auto& pose) {
                    if(m_stock_afr_camera.cancel(frame,pose))
                        if(auto* runtime=stereo_if_started())
                            return runtime->abandon_private_camera_frame(pose,frame.cpu_frame,true);
                    return false;
                },[this](const auto& p) {return m_stock_afr_camera.owns(p);},
                [this](const auto& request,const auto& applied) {return m_stock_afr_camera.complete(request,applied);},
                [this](const auto& input) {return m_stock_afr_camera.claim(input);},
                [this](const auto& table,const auto& upload,const auto& publication) {
                    std::optional<CameraRenderLease> lease;
                    StockHudLens hud{};
                    if(auto p=m_stock_afr_camera.uploaded(table,upload,publication,lease,
                        m_config.stock_hud_safe_area ? &hud : nullptr)) {
                        auto lock=m_private_camera_resources.lock();
                        if(!p->state.applied_placement_eye || *p->state.applied_placement_eye>=2) return;
                        const auto eye=std::ranges::find_if(m_stock_eye_observations,[](const auto& e){return !e.live();});
                        if(eye==m_stock_eye_observations.end()) return;
                        if(eye->witness) m_private_camera_resources.retire_stock_viewport_uploads(
                            eye->witness->preparation->source.frame_scope);
                        eye->reset();
                        eye->hud=hud;
                        eye->lease=std::move(lease);
                        eye->witness=PrivateNativeRouteEvidence::StockWitness{std::move(p),upload};
                    }
                },[this](const auto& camera,auto& pose,const auto& authored,uint8_t history_reset,auto& restart) {
                    auto* runtime=stereo_if_started();
                    return runtime ? m_stock_afr_camera.select(*runtime,camera,pose,authored,m_config.world_scale,
                        history_reset,&restart) : std::nullopt;
                },true,[this](const auto& frame,bool eligible) {
                    if(auto* runtime=stereo_if_started())
                        runtime->stock_missed_tick(PrivateNativeEyeRequest::frame_key(frame),eligible);
                });
            log_openxr_startup(log::Level::Info,"Stock AFR: original renderer, selected native view and culling required.");
        } else if (m_config.enabled && m_config.private_camera_native_tracking) {
            PrivateNativePoseSampler sampler;
            PrivateNativeEarlyEyeProvider early_eye;
            PrivateNativeLateEyeCompletion completed;
            const bool native_afr=m_config.uses_openxr() && m_config.render_mode=="afr";
            if (native_afr) {
                early_eye=[this](const NativeCameraCullingInput& input) {
                    auto* runtime = openxr_if_started();
                    return runtime ? m_private_native_recorder.claim(input,*runtime) : PrivateNativeEyeRequest{};
                };
                completed=[this](const auto& request,const auto& native) {return admit_private_native_eye(request,native);};
            }
            if (m_config.uses_openxr()) sampler=[this,native_afr](const NativeCameraOwnership::Identity& frame,CameraRenderPose& pose) {
                auto* runtime = openxr_if_started();
                if (!runtime) return false;
                bool expected=false;
                if(native_afr) {
                    std::unique_lock lock{m_mutex,std::try_to_lock};
                    expected=lock.owns_lock() && m_private_prediction && m_private_prediction->expects(frame) &&
                        m_private_native_recorder.ready();
                }
                if (m_config.private_camera_frame_scheduling || expected) {
                    return runtime->begin_private_camera_frame(
                        {frame.frontend,frame.allocation,frame.frame_scope,frame.backend,frame.cpu_frame},pose);
                }
                return runtime->try_snapshot_private_camera_pose(pose);
            };
            arm_private_native_camera_observer(m_config.private_camera_resource_tracking ? &m_private_camera_resources : nullptr,
                std::move(sampler),[this](const NativeCameraOwnership::Identity& frame,const CameraRenderPose& pose) {
                    if (pose.schedule) {
                        m_private_native_recorder.cancel(frame.cpu_frame,pose);
                        if (auto* runtime = openxr_if_started()) return runtime->abandon_private_camera_frame(pose,frame.cpu_frame);
                    }
                    return false;
                },[this](const NativeCameraPreparations::Snapshot& preparation) {
                    return m_private_camera_live_stream.owns_reservation(preparation);
                },std::move(completed),std::move(early_eye));
        }
        // Vulkan UI render passes and framebuffers are usually created before
        // the first present. Arm the detector as soon as configuration loads
        // so those long-lived objects are not missed.
        const auto ui_tracking = m_config.tracks_openxr_ui();
        m_vulkan_ui_overlay_probe.configure(
            ui_tracking, m_config.openxr_ui_quad, m_config.uses_private_stereo() || m_config.uses_stock_stereo());
        const auto quantic_output_tracking =
            m_config.enabled && m_config.uses_openxr() &&
            m_config.monoscopic_preview && m_config.openxr_scene_copy &&
            m_config.uses_quantic_native();
        m_vulkan_quantic_output_probe.configure(quantic_output_tracking);
        if (m_config.rejected_verified_sequential_requested) {
            log::write(
                log::Level::Warning,
                "Detroit verified sequential matrix-producer route was runtime-rejected after deforming skinned meshes; forcing the known-safe mono path");
        }
        if (m_config.rejected_legacy_stereo_requested) {
            log::write(log::Level::Warning,
                "Retired stereo booleans were ignored; select mono, afr or same_state explicitly. No legacy camera mutation or Vulkan replay was enabled.");
        }
        if (m_config.uses_private_stereo() && !m_config.uses_openxr()) {
            log::write(log::Level::Warning,
                "Requested private stereo requires OpenXR; OpenVR mono/smoke fallback is disabled for this request.");
        }
        if (m_config.uses_private_stereo() && m_config.uses_openxr()) {
            std::ostringstream readiness;
            readiness << "Private stereo native source=" << private_native_observer_state_name(private_native_observer_state())
                << " recorder_route=" << (m_private_native_recorder.ready() ? "installed" : "absent")
                << "; observer status is not camera/culling admission or whole-scene output proof";
            log::write(log::Level::Info, readiness.str());
        }
        std::ostringstream stream;
        stream << "DetroitVR Vulkan layer loaded runtime=" << m_config.runtime
               << " render_mode=" << m_config.render_mode
               << " stereo_validation=" << m_config.stereo_validation
               << " compute_coherence="
               << m_config.stereo_require_compute_coherence
               << " ui_quad=" << m_config.openxr_ui_quad
               << " ui_mode=" << m_config.openxr_ui_mode
               << " ui_head_locked=" << m_config.openxr_ui_quad_head_locked
               << " live_hotkeys=" << m_config.live_hotkeys
               << " config=" << m_config.source_path.string();
        log::write(log::Level::Info, stream.str());
        m_config_loaded.store(true,std::memory_order_release);
    }
    return m_config;
}

void LayerState::note_stock_probe_present(const CameraSwapchainAcquisition& image,VkSwapchainKHR swapchain,
    uint32_t waits,VkResult result) noexcept try {
    if(const auto frame=m_stock_eye_probe.take_upload_frame()) {
        std::ostringstream message;
        message<<"Stock eye probe: next WSI present after uploaded frame="<<*frame
            <<" swapchain="<<swapchain<<" generation="<<image.swapchain_generation<<" acquire="<<image.acquire_sequence
            <<" image="<<image.image<<" index="<<image.image_index<<" waits="<<waits<<" result="<<result
            <<"; timing observation only, not a camera-to-image link";
        log::write(log::Level::Info,message.str());
    }
} catch(...) {}

OpenVRRuntime& LayerState::openvr() {
    return m_openvr;
}

bool LayerState::ensure_openvr() {
    const auto& current_config = config();
    return current_config.enabled && !current_config.uses_openxr() && m_openvr.initialize();
}

OpenXRRuntime* LayerState::openxr_if_started() noexcept {
    return m_openxr_startup.ready() ? &m_openxr : nullptr;
}

void LayerState::request_openxr_startup_after_present() noexcept {
    if (m_openxr_startup.try_begin()) {
        m_openxr_startup_tick.store(GetTickCount64(), std::memory_order_relaxed);
        // The worker may outlive Detroit's Vulkan instance. Keep this DLL alive
        // through callback completion, without a join during process detach.
        static int module_anchor{};
        HMODULE module{};
        if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                reinterpret_cast<LPCWSTR>(&module_anchor), &module)) {
            if (TrySubmitThreadpoolCallback(initialize_openxr_on_worker, module, nullptr)) return;
            FreeLibrary(module);
        }
        m_openxr_startup.complete(false);
        log_openxr_startup(log::Level::Warning, "OpenXR could not schedule its startup worker; desktop present unchanged");
    } else if (m_openxr_startup.phase() == DeferredRuntimeStartup::Phase::Starting &&
        !m_openxr_pending_logged.load(std::memory_order_relaxed)) {
        const auto tick = m_openxr_startup_tick.load(std::memory_order_relaxed);
        if (tick && GetTickCount64() - tick >= 5000 && !m_openxr_pending_logged.exchange(true)) {
            log_openxr_startup(log::Level::Info, "OpenXR startup still pending after 5 seconds; Detroit is completing desktop presents");
        }
    }
}

void CALLBACK LayerState::initialize_openxr_on_worker(PTP_CALLBACK_INSTANCE callback, void* context) noexcept {
    FreeLibraryWhenCallbackReturns(callback, static_cast<HMODULE>(context));
    (void)CallbackMayRunLong(callback);
    auto& state = instance();
    const auto previous = std::exchange(openxr_startup_thread, true);
    log_openxr_startup(log::Level::Info, "OpenXR startup worker started after a successful Detroit desktop present");
    bool initialized{};
    try {
        initialized = state.m_openxr.initialize(state.m_eye_scale);
    } catch (...) {
        try { state.m_openxr.shutdown(); } catch (...) {}
    }
    openxr_startup_thread = previous;
    log_openxr_startup(initialized ? log::Level::Info : log::Level::Warning,
        initialized ? "OpenXR startup worker completed; the render thread can now submit frames" :
            "OpenXR startup worker failed; desktop present unchanged");
    state.m_openxr_startup.complete(initialized);
}

void LayerState::queue_preferences_locked() noexcept {
    if(m_preference_path.empty()) return;
    m_pending_preferences=m_live_controls.preferences();
    if(m_preference_writer) return;
    static int anchor;
    HMODULE module{};
    if(!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,reinterpret_cast<LPCWSTR>(&anchor),&module))
        return;
    m_preference_writer=TrySubmitThreadpoolCallback(write_preferences,module,nullptr)!=FALSE;
    if(!m_preference_writer) FreeLibrary(module);
}

void CALLBACK LayerState::write_preferences(PTP_CALLBACK_INSTANCE callback, void* context) noexcept {
    FreeLibraryWhenCallbackReturns(callback,static_cast<HMODULE>(context));
    auto& state=instance();
    // One writer per process, coalescing changes while a prior write is pending.
    // Never hold a present/controls lock across file access.
    for(;;) {
        std::optional<StockPreferences> request;
        {
            std::scoped_lock lock(state.m_live_controls_mutex);
            request=std::exchange(state.m_pending_preferences,std::nullopt);
            if(!request) {state.m_preference_writer=false;return;}
        }
        if(!preferences::save(state.m_preference_path,*request))
            log::write(log::Level::Warning,"DetroitVR settings could not be saved");
    }
}

uint32_t LayerState::take_gamepad_actions_locked(bool focused) noexcept {
    const auto now = GetTickCount64();
    if (!focused || now >= m_pad_focus_until) {
        m_lb_until=0;
        m_pad_actions = 0;
        m_pad_reset = m_pad_polling;
        m_pad_focus_until = 0;
    }
    if (!focused) return 0;
    m_pad_focus_until = now + 350;
    if (!m_pad_polling && now >= m_pad_next_probe) {
        static int anchor{};
        HMODULE module{};
        m_pad_next_probe = now + 3000;
        if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                reinterpret_cast<LPCWSTR>(&anchor), &module)) {
            m_pad_polling = TrySubmitThreadpoolCallback(poll_gamepads_on_worker, module, nullptr) != FALSE;
            if (!m_pad_polling) FreeLibrary(module);
        }
    }
    return std::exchange(m_pad_actions, 0u);
}

void CALLBACK LayerState::poll_gamepads_on_worker(PTP_CALLBACK_INSTANCE callback, void* context) noexcept {
    FreeLibraryWhenCallbackReturns(callback, static_cast<HMODULE>(context));
    auto& state = instance();
    GamepadShortcut pads[XUSER_MAX_COUNT]{};
    uint64_t hold_ms=800;
    uint64_t probe[XUSER_MAX_COUNT]{};
    constexpr WORD sticks = XINPUT_GAMEPAD_LEFT_THUMB | XINPUT_GAMEPAD_RIGHT_THUMB;
    constexpr WORD navigation = XINPUT_GAMEPAD_DPAD_UP | XINPUT_GAMEPAD_DPAD_DOWN |
        XINPUT_GAMEPAD_DPAD_LEFT | XINPUT_GAMEPAD_DPAD_RIGHT | XINPUT_GAMEPAD_A | XINPUT_GAMEPAD_B;
    bool persistent{};
    for (;;) {
        // Device discovery can stall, particularly for empty XInput slots.
        // Never hold a present lock or enter XR while querying the driver.
        const auto now = GetTickCount64();
        uint32_t actions{};
        bool lb{};
        bool connected{};
        for (DWORD i = 0; i < XUSER_MAX_COUNT; ++i) {
            if (now < probe[i]) continue;
            XINPUT_STATE sample{};
            if (XInputGetState(i, &sample) != ERROR_SUCCESS) {
                pads[i] = {};
                probe[i] = now + 3000;
                continue;
            }
            connected = true;
            const auto& pad = sample.Gamepad;
            lb|=(pad.wButtons & XINPUT_GAMEPAD_LEFT_SHOULDER)!=0;
            const bool trigger = pad.bLeftTrigger > XINPUT_GAMEPAD_TRIGGER_THRESHOLD ||
                pad.bRightTrigger > XINPUT_GAMEPAD_TRIGGER_THRESHOLD;
            actions |= pads[i].poll(now, pad.wButtons & XINPUT_GAMEPAD_LEFT_THUMB,
                pad.wButtons & XINPUT_GAMEPAD_RIGHT_THUMB, trigger || (pad.wButtons & ~sticks),hold_ms);
            uint32_t keys{};
            if (pad.wButtons & XINPUT_GAMEPAD_DPAD_UP) keys |= LiveControls::Up;
            if (pad.wButtons & XINPUT_GAMEPAD_DPAD_DOWN) keys |= LiveControls::Down;
            if (pad.wButtons & XINPUT_GAMEPAD_DPAD_LEFT) keys |= LiveControls::Left;
            if (pad.wButtons & XINPUT_GAMEPAD_DPAD_RIGHT) keys |= LiveControls::Right;
            if (pad.wButtons & XINPUT_GAMEPAD_A) keys |= LiveControls::Select;
            if (pad.wButtons & XINPUT_GAMEPAD_B) keys |= LiveControls::Back;
            actions |= pads[i].navigation(keys, trigger || (pad.wButtons & ~navigation));
        }
        DWORD pid{};
        GetWindowThreadProcessId(GetForegroundWindow(), &pid);
        {
            std::scoped_lock lock{state.m_live_controls_mutex};
            const auto end = GetTickCount64();
            state.m_lb_until=0;
            if (!connected || pid != GetCurrentProcessId() || end >= state.m_pad_focus_until) {
                state.m_pad_polling = false;
                state.m_pad_next_probe = connected ? 0 : end + 3000;
                return;
            }
            const auto next_hold=state.m_live_controls.hold_ms();
            if (std::exchange(state.m_pad_reset, false) || end - now > 250 || next_hold!=hold_ms) {
                hold_ms=next_hold;
                for (auto& pad : pads) pad = {};
            } else {
                state.m_pad_actions |= actions;
                if(lb) state.m_lb_until=end+120;
            }
        }
        if (!persistent) {
            (void)CallbackMayRunLong(callback);
            persistent = true;
        }
        Sleep(20);
    }
}

void LayerState::apply_openxr_live_controls() {
    const auto& settings = config();
    auto* runtime = stereo_if_started();
    if (!settings.enabled || !settings.uses_openxr() || !runtime) return;
    LiveControls::Update update;
    uint32_t pad{};
    const bool menu = settings.uses_stock_stereo() && settings.stock_settings_menu && settings.live_hotkeys;
    {
        std::scoped_lock lock{m_live_controls_mutex};
        LiveControls::Input input;
        DWORD process{};
        const auto foreground = GetForegroundWindow();
        if (settings.live_hotkeys && foreground && GetWindowThreadProcessId(foreground,&process) &&
            process == GetCurrentProcessId()) {
            const auto down = [](int key) { return (GetAsyncKeyState(key) & 0x8000) != 0; };
            input.foreground = true; input.control = down(VK_CONTROL); input.alt = down(VK_MENU);
            if (down('R')) input.keys |= LiveControls::Recenter;
            if (settings.uses_stock_stereo() && down(VK_F8)) input.keys |= LiveControls::Dialogue;
            if (menu) {
                runtime->stock_motion_input(input);
                if (down(VK_F5)) input.keys |= LiveControls::CinemaToggle;
                if (down(VK_F4)) input.keys |= LiveControls::Document;
                if (down(VK_F3)) input.keys |= LiveControls::Theater;
                if (down(VK_OEM_PLUS) || down(VK_ADD)) input.keys |= LiveControls::ZoomIn;
                if (down(VK_OEM_MINUS) || down(VK_SUBTRACT)) input.keys |= LiveControls::ZoomOut;
                if (down(VK_INSERT)) input.keys |= LiveControls::Menu;
                if (down(VK_F7)) input.keys |= LiveControls::RenderingMenu;
                if (down(VK_F9)) input.keys |= LiveControls::Performance;
                if (down(VK_F6)) input.keys |= LiveControls::Reader;
                if (down(VK_F10)) input.keys |= LiveControls::NextPage;
                if (down(VK_UP)) input.keys |= LiveControls::Up;
                if (down(VK_DOWN)) input.keys |= LiveControls::Down;
                if (down(VK_LEFT)) input.keys |= LiveControls::Left;
                if (down(VK_RIGHT)) input.keys |= LiveControls::Right;
                if (down(VK_RETURN)) input.keys |= LiveControls::Select;
                if (down(VK_BACK)) input.keys |= LiveControls::Back;
            }
            if (down(VK_OEM_MINUS) || down(VK_SUBTRACT)) input.keys |= LiveControls::Smaller;
            if (down(VK_OEM_PLUS) || down(VK_ADD)) input.keys |= LiveControls::Larger;
            if (down(VK_PRIOR)) input.keys |= LiveControls::Farther;
            if (down(VK_NEXT)) input.keys |= LiveControls::Nearer;
            if (down(VK_HOME)) input.keys |= LiveControls::Higher;
            if (down(VK_END)) input.keys |= LiveControls::Lower;
            if (down('0') || down(VK_NUMPAD0)) input.keys |= LiveControls::ResetLayout;
        }
        if (settings.uses_stock_stereo() && settings.gamepad_shortcuts)
            pad = take_gamepad_actions_locked(input.foreground);
        if (settings.uses_stock_stereo()) {
            input.inspect=input.foreground && ((GetAsyncKeyState(VK_RBUTTON)&0x8000)!=0 ||
                (settings.gamepad_shortcuts && GetTickCount64()<m_lb_until));
            runtime->stock_inspection_input(input.inspect);
        }
        const auto old_keys=m_live_controls.preferences().shortcuts;
        update = m_live_controls.poll(input, menu, pad,
            single_display(stock_display_launch.load(std::memory_order_acquire)));
        if(menu) {
            pad=update.pad_recenter ? LiveControls::Recenter : 0u;
            if(update.shortcuts!=old_keys) m_pad_reset=m_pad_polling;
            if(update.save_requested) queue_preferences_locked();
        }
    }
    if (update.toggle_dialogue || (pad & LiveControls::Dialogue)) {
        const auto framing = runtime->cycle_stock_framing(update.reverse_framing);
        log::write(log::Level::Info, std::string(framing == StockFraming::Full ?
            "Stock full-field framing requested for the next stereo pair" : framing == StockFraming::Fitted ?
            "Stock dialogue framing requested for the next stereo pair" :
            "Stock wide framing requested for the next stereo pair") +
            (update.menu_action ? " (settings menu)" : update.toggle_dialogue ? " (F8)" : " (gamepad tap)"));
    }
    if (update.recenter || (pad & LiveControls::Recenter)) {
        runtime->request_recenter();
        log::write(log::Level::Info, update.menu_action ?
            "OpenXR recenter requested by settings menu (deferred while a stereo frame is reserved)" : update.recenter ?
            "OpenXR recenter requested by shortcut (deferred while a stereo frame is reserved)" :
            "OpenXR recenter requested by gamepad hold (deferred while a stereo frame is reserved)");
    }
    const auto& layout = update.layout;
    if (menu) runtime->update_stock_menu(update);
    if(menu && (update.restore_framing || update.save_requested)) {
        std::ostringstream message;
        message<<"Stock preferences: slot="<<int(update.selected)+1<<" savedMask="<<int(update.occupied)
            <<" framing="<<int(update.framing)<<" worldPct="<<update.camera.world_percent()
            <<" travelPct="<<update.camera.travel_percent()<<" heightCm="<<int(update.camera.height)
            <<" forwardCm="<<int(update.camera.forward)<<" hintLift="<<int(update.hud.hint_lift)
            <<" relief="<<int(update.hud.marker_relief)<<" markerPct="<<update.hud.marker_percent()
            <<" sharedMarkers="<<int(update.hud.shared_markers)<<" nativePlane="<<int(update.hud.native_plane)
            <<" boost="<<int(update.read_boost)
            <<" stats="<<update.performance;
        log::write(log::Level::Info,message.str());
    }
    if (menu && update.hud_changed) {
        log::write(log::Level::Info, "Next Full lens pair: subtitleLift="+
            std::to_string(update.hud.subtitle_lift)+" hudScalePct="+std::to_string(update.hud.scale_percent())+
            " markerPct="+std::to_string(update.hud.marker_percent())+" relief="+std::to_string(update.hud.marker_relief)+
            " sharedMarkers="+std::to_string(update.hud.shared_markers)+
            " nativePlane="+std::to_string(update.hud.native_plane));
    }
    runtime->configure_ui_quad(settings.openxr_ui_quad,settings.openxr_ui_quad_head_locked,
        layout.safe_fraction,layout.distance,layout.width,layout.vertical_offset,settings.uses_stock_stereo());
    if (update.layout_changed) {
        std::ostringstream message;
        message << "Live UI layout width=" << layout.width << " safe_fraction=" << layout.safe_fraction
            << " distance=" << layout.distance << " vertical_offset=" << layout.vertical_offset;
        log::write(log::Level::Info,message.str());
    }
}

void LayerState::apply_engine_vr_mode() {
    const auto& runtime_config = config();
    if (!runtime_config.uses_quantic_native()) {
        m_quantic_vr_mode.apply_once(runtime_config.engine_vr_mode);
    }
}

void LayerState::apply_quantic_coherent_stereo() {
    const auto& runtime_config = config();
    const auto enabled = runtime_config.enabled &&
        runtime_config.uses_openxr() &&
        runtime_config.monoscopic_preview &&
        runtime_config.openxr_scene_copy &&
        runtime_config.uses_quantic_native();
    m_quantic_coherent_stereo.configure(enabled);
}

void LayerState::apply_openxr_head_tracking() {
    const auto& runtime_config = config();
    auto* runtime = openxr_if_started();
    if (!runtime_config.uses_openxr() || !runtime_config.head_tracking_mouse_bridge || !runtime) {
        m_head_tracking_mouse_bridge.reset();
        return;
    }
    m_head_tracking_mouse_bridge.apply(*runtime, runtime_config.head_tracking_mouse_sensitivity);
}

void LayerState::apply_camera_system_probe() {
    // Sequential stereo cannot safely guess at an unlabelled renderer matrix.
    // Keep this probe read-only, but make the validated CameraSystem available
    // whenever the opt-in sequential path needs to correlate its input.
    const auto& runtime_config = config();
    m_quantic_camera_probe.observe(
        runtime_config.camera_system_probe || runtime_config.synchronized_sequential_stereo ||
        runtime_config.renderer_snapshot_sequential_stereo ||
        runtime_config.vulkan_synchronized_sequential_stereo ||
        runtime_config.vulkan_native_same_frame_stereo ||
        runtime_config.uses_quantic_native() ||
        runtime_config.vulkan_camera_binding_probe ||
        runtime_config.vulkan_camera_upload_probe);
}

void LayerState::apply_renderer_bridge_probe() {
    const auto& runtime_config = config();
    const auto renderer_snapshot_mapping = runtime_config.enabled && runtime_config.uses_openxr() &&
        runtime_config.monoscopic_preview && runtime_config.openxr_scene_copy &&
        (runtime_config.renderer_snapshot_sequential_stereo ||
            runtime_config.vulkan_synchronized_sequential_stereo ||
            runtime_config.vulkan_native_same_frame_stereo);
    m_renderer_bridge_probe.configure(
        runtime_config.renderer_bridge_probe || renderer_snapshot_mapping,
        runtime_config.renderer_snapshot_sequential_stereo,
        runtime_config.ipd_multiplier,
        runtime_config.world_scale,
        runtime_config.head_translation_scale,
        m_quantic_camera_probe.active_camera_system(),
        openxr_if_started());
}

void LayerState::apply_synchronized_sequential_stereo() {
    const auto& runtime_config = config();
    // The older source-consumer hook changes an intermediate composition
    // camera. Keep it out of the validated final-snapshot Vulkan path.
    const auto enabled = runtime_config.enabled && runtime_config.uses_openxr() &&
        runtime_config.monoscopic_preview && runtime_config.openxr_scene_copy &&
        runtime_config.synchronized_sequential_stereo &&
        !runtime_config.vulkan_synchronized_sequential_stereo;
    m_synchronized_sequential_stereo.configure(
        enabled,
        runtime_config.ipd_multiplier,
        runtime_config.world_scale,
        openxr_if_started());
}

void LayerState::apply_vulkan_camera_binding_probe() {
    const auto& runtime_config = config();
    const auto verified_sequential =
        runtime_config.vulkan_synchronized_sequential_stereo &&
        runtime_config.stereo_validation &&
        runtime_config.stereo_require_compute_coherence;
    const auto sequential_enabled = runtime_config.enabled && runtime_config.uses_openxr() &&
        runtime_config.monoscopic_preview && runtime_config.openxr_scene_copy &&
        (verified_sequential ||
            runtime_config.vulkan_native_same_frame_stereo);
    if (runtime_config.vulkan_synchronized_sequential_stereo &&
        (!runtime_config.stereo_validation ||
            !runtime_config.stereo_require_compute_coherence)) {
        static std::atomic_bool warned{false};
        if (!warned.exchange(true)) {
            log::write(
                log::Level::Warning,
                "Detroit verified sequential mode is blocked because one of its required safety gates is disabled; mono fallback remains active");
        }
    }
    const auto renderer_snapshot_mapping = runtime_config.renderer_bridge_probe || sequential_enabled;
    m_vulkan_camera_binding_probe.configure(
        runtime_config.enabled &&
            (runtime_config.vulkan_camera_binding_probe || runtime_config.vulkan_camera_upload_probe || sequential_enabled),
        runtime_config.enabled &&
            (runtime_config.vulkan_camera_upload_probe || sequential_enabled),
        runtime_config.enabled &&
            (runtime_config.vulkan_camera_binding_probe || runtime_config.vulkan_camera_upload_probe),
        sequential_enabled,
        runtime_config.vulkan_native_same_frame_stereo,
        runtime_config.ipd_multiplier,
        runtime_config.world_scale,
        runtime_config.head_translation_scale,
        m_quantic_camera_probe.active_camera_system(),
        openxr_if_started(),
        renderer_snapshot_mapping,
        renderer_snapshot_mapping ? m_renderer_bridge_probe.active_view() : std::nullopt);
}

void LayerState::apply_ui_overlay_probe() {
    const auto& runtime_config = config();
    const auto tracking_enabled = runtime_config.tracks_openxr_ui();
    m_vulkan_ui_overlay_probe.configure(
        tracking_enabled, runtime_config.openxr_ui_quad,
        runtime_config.uses_private_stereo() || runtime_config.uses_stock_stereo());
}

QuanticCoherentStereoBridge& LayerState::quantic_coherent_stereo() {
    return m_quantic_coherent_stereo;
}

QuanticSequentialStereoBridge& LayerState::synchronized_sequential_stereo() {
    return m_synchronized_sequential_stereo;
}

QuanticRendererBridgeProbe& LayerState::renderer_bridge_probe() {
    return m_renderer_bridge_probe;
}

VulkanCameraBindingProbe& LayerState::camera_binding_probe() {
    return m_vulkan_camera_binding_probe;
}

VulkanSameFrameStereoBridge& LayerState::same_frame_stereo() {
    return m_vulkan_same_frame_stereo;
}

VulkanUiOverlayProbe& LayerState::ui_overlay_probe() {
    return m_vulkan_ui_overlay_probe;
}

VulkanDepthProbe& LayerState::depth_probe() {
    return m_vulkan_depth_probe;
}

VulkanQuanticOutputProbe& LayerState::quantic_output_probe() {
    return m_vulkan_quantic_output_probe;
}

void LayerState::add_instance(InstanceState state, bool primary) {
    std::scoped_lock lock{m_mutex};
    if (primary && m_primary_instance == VK_NULL_HANDLE) {
        m_primary_instance = state.instance;
    }
    m_instances[state.instance] = std::make_shared<InstanceState>(std::move(state));
}

std::shared_ptr<InstanceState> LayerState::get_instance(VkInstance instance) {
    std::scoped_lock lock{m_mutex};
    const auto it = m_instances.find(instance);
    return it != m_instances.end() ? it->second : nullptr;
}

VkInstance LayerState::latest_instance() {
    std::scoped_lock lock{m_mutex};
    return m_primary_instance;
}

bool LayerState::has_observed_instance() {
    std::scoped_lock lock{m_mutex};
    return m_primary_instance != VK_NULL_HANDLE;
}

void LayerState::remove_instance(VkInstance instance) {
    std::scoped_lock lock{m_mutex};
    m_instances.erase(instance);
    if (m_primary_instance == instance) {
        m_primary_instance = VK_NULL_HANDLE;
    }
}

void LayerState::add_device(DeviceState state, bool primary) {
    std::scoped_lock lock{m_mutex};
    const auto device=state.device;
    m_devices[device] = std::make_shared<DeviceState>(std::move(state));
    ++m_device_dispatch_generation;
    if(primary && !m_primary_device.load(std::memory_order_relaxed))
        m_primary_device.store(device,std::memory_order_release);
}

std::shared_ptr<DeviceState> LayerState::get_device(VkDevice device) {
    std::scoped_lock lock{m_mutex};
    const auto it = m_devices.find(device);
    return it != m_devices.end() ? it->second : nullptr;
}

bool LayerState::has_primary_device() {
    return primary_device()!=VK_NULL_HANDLE;
}

VkDevice LayerState::device_for_dispatchable(const void* handle) {
    if(!handle) return VK_NULL_HANDLE;
    // The loader dispatch table pointer is the common key for a device and
    // its queues/command buffers. Never use the primary device as a guess.
    const void* key{};
    std::memcpy(&key,handle,sizeof(key));
    if(!key) return VK_NULL_HANDLE;
    std::scoped_lock lock{m_mutex};
    VkDevice found{};
    for(const auto& [device,_]:m_devices) {
        const void* candidate{};
        std::memcpy(&candidate,device,sizeof(candidate));
        if(candidate!=key) continue;
        if(found) return VK_NULL_HANDLE;
        found=device;
    }
    return found;
}

bool LayerState::is_primary_device(VkDevice device) {
    return device!=VK_NULL_HANDLE && device==primary_device();
}

VkDevice LayerState::primary_device() {
    return m_primary_device.load(std::memory_order_acquire);
}

void LayerState::remove_device(VkDevice device) {
    auto resource_lock=m_private_camera_resources.lock();
    std::scoped_lock lock{m_mutex};
    const bool primary=is_primary_device(device);
    if(primary) m_primary_device.store(VK_NULL_HANDLE,std::memory_order_release);
    if (m_private_camera_dispatch.device==device) {
        m_private_zone_eye.reset();m_private_route_zone.reset();
        m_private_prediction.reset();m_private_route_evidence.reset();
        m_private_packed_writers.clear();
        m_private_camera_dispatch={};
    }
    for (auto it = m_queues.begin(); it != m_queues.end();) {
        if (it->second->device == device) {
            it = m_queues.erase(it);
        } else {
            ++it;
        }
    }
    for (auto it = m_swapchains.begin(); it != m_swapchains.end();) {
        if (it->second->device == device) {
            it = m_swapchains.erase(it);
        } else {
            ++it;
        }
    }
    if (m_devices.erase(device)) ++m_device_dispatch_generation;
    if (primary) {
        // Do not promote an OpenVR helper device after Detroit has torn down.
        m_private_native_recorder.retire();
        m_private_packed_source.reset();
    }
}

void LayerState::add_queue(VkQueue queue, QueueState state) {
    std::scoped_lock lock{m_mutex};
    m_queues[queue] = std::make_shared<QueueState>(std::move(state));
}

std::shared_ptr<QueueState> LayerState::get_queue(VkQueue queue) {
    std::scoped_lock lock{m_mutex};
    const auto it = m_queues.find(queue);
    return it != m_queues.end() ? it->second : nullptr;
}

std::optional<std::pair<VkQueue, QueueState>>
LayerState::primary_queue_for_device(VkDevice device) {
    std::scoped_lock lock{m_mutex};
    std::optional<std::pair<VkQueue, QueueState>> selected{};
    for (const auto& [queue, state] : m_queues) {
        if (state == nullptr || state->device != device) {
            continue;
        }
        if (!selected ||
            state->index < selected->second.index ||
            (state->index == selected->second.index &&
                state->family < selected->second.family)) {
            selected = std::pair{queue, *state};
        }
    }
    return selected;
}

void LayerState::add_swapchain(VkSwapchainKHR swapchain, SwapchainState state) {
    std::scoped_lock lock{m_mutex};
    if (m_swapchain_generation != UINT64_MAX) state.camera_identity.created(++m_swapchain_generation);
    m_swapchains[swapchain] = std::make_shared<SwapchainState>(std::move(state));
}

std::shared_ptr<const SwapchainState> LayerState::get_swapchain(VkSwapchainKHR swapchain) {
    std::scoped_lock lock{m_mutex};
    const auto it = m_swapchains.find(swapchain);
    return it != m_swapchains.end() ? std::make_shared<const SwapchainState>(*it->second) : nullptr;
}

void LayerState::set_swapchain_images(VkSwapchainKHR swapchain, std::span<const VkImage> images, VkResult result) {
    std::scoped_lock lock{m_mutex};
    const auto it = m_swapchains.find(swapchain);
    if (it == m_swapchains.end()) return;
    auto& state = *it->second;
    state.camera_identity.images(images, result);
    if (result == VK_SUCCESS) state.images.assign(images.begin(), images.end());
}

void LayerState::acquired_swapchain_image(VkSwapchainKHR swapchain, uint32_t index, VkResult result) {
    std::scoped_lock lock{m_mutex};
    const auto it = m_swapchains.find(swapchain);
    if (it == m_swapchains.end() || (result != VK_SUCCESS && result != VK_SUBOPTIMAL_KHR)) return;
    if (m_acquire_sequence == UINT64_MAX) { it->second->camera_identity.invalidate(); return; }
    it->second->camera_identity.acquired(index, ++m_acquire_sequence, result);
}

void LayerState::snapshot_private_acquisitions(VkDevice device, PrivateCameraResources::Submission& submission) noexcept {
    submission.acquisitions_complete=false;
    submission.acquisitions.clear();
    try {
        std::scoped_lock lock{m_mutex};
        if (!device) return;
        for (const auto& [swapchain,state]:m_swapchains) {
            if (state->device!=device) continue;
            for (uint32_t index{};index<state->images.size();++index) {
                const auto ticket=state->camera_identity.lookup(index);
                if (!ticket) continue;
                if (submission.acquisitions.size()>=4096) {submission.acquisitions.clear();return;}
                submission.acquisitions.push_back({swapchain,ticket->swapchain_generation,ticket->acquire_sequence,
                    ticket->image,ticket->image_index});
            }
        }
        submission.acquisitions_complete=true;
    } catch (...) {submission.acquisitions.clear();}
}

void LayerState::begin_swapchain_present(VkSwapchainKHR swapchain, uint32_t index) {
    std::scoped_lock lock{m_mutex};
    const auto it = m_swapchains.find(swapchain);
    if (it != m_swapchains.end()) it->second->camera_identity.begin_present(index);
}

void LayerState::remove_swapchain(VkSwapchainKHR swapchain) {
    std::scoped_lock lock{m_mutex};
    if(m_private_prediction && m_private_prediction->target.swapchain==swapchain) m_private_prediction.reset();
    m_private_native_recorder.retire_target(swapchain);
    m_stock_afr_camera.retire_target(swapchain);
    if(!m_private_native_recorder.ready()) m_private_packed_source.reset();
    m_swapchains.erase(swapchain);
}

void LayerState::enter_openvr_runtime_call() {
    m_openvr_runtime_call_depth.fetch_add(1, std::memory_order_acq_rel);
}

void LayerState::leave_openvr_runtime_call() {
    m_openvr_runtime_call_depth.fetch_sub(1, std::memory_order_acq_rel);
}

bool LayerState::is_auxiliary_runtime_call() const {
    return openxr_startup_thread || m_openvr_runtime_call_depth.load(std::memory_order_acquire) != 0;
}

VkLayerInstanceCreateInfo* find_instance_link_info(const VkInstanceCreateInfo* create_info) {
    auto* current = reinterpret_cast<VkLayerInstanceCreateInfo*>(const_cast<void*>(create_info->pNext));
    while (current != nullptr) {
        if (current->sType == VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO && current->function == VK_LAYER_LINK_INFO) {
            return current;
        }
        current = reinterpret_cast<VkLayerInstanceCreateInfo*>(const_cast<void*>(current->pNext));
    }
    return nullptr;
}

VkLayerDeviceCreateInfo* find_device_layer_info(const VkDeviceCreateInfo* create_info,VkLayerFunction function) {
    auto* current = reinterpret_cast<VkLayerDeviceCreateInfo*>(const_cast<void*>(create_info->pNext));
    while (current != nullptr) {
        if (current->sType == VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO && current->function == function) {
            return current;
        }
        current = reinterpret_cast<VkLayerDeviceCreateInfo*>(const_cast<void*>(current->pNext));
    }
    return nullptr;
}

std::vector<const char*> merge_extensions(uint32_t count, const char* const* existing, const std::vector<std::string>& required) {
    std::vector<const char*> result;
    result.reserve(count + required.size());
    for (uint32_t index = 0; index < count; ++index) {
        result.push_back(existing[index]);
    }
    for (const auto& extension : required) {
        const auto found = std::any_of(result.begin(), result.end(), [&](const char* enabled) {
            return std::strcmp(enabled, extension.c_str()) == 0;
        });
        if (!found) {
            result.push_back(extension.c_str());
        }
    }
    return result;
}

} // namespace detroitvr
