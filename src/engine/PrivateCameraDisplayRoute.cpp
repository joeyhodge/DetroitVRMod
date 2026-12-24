#include "PrivateCameraDisplayRoute.hpp"
#include "common/QuanticSceneColorCoverage.hpp"

#include <algorithm>
#include <iterator>

namespace detroitvr {
namespace {
using R=PrivateCameraResources;
using Op=PrivateCameraImageLineage::Operation;
bool same_target(const R::Submission::Acquisition& a,const R::Submission::Acquisition& b) {
    return a.swapchain==b.swapchain && a.generation==b.generation && a.sequence==b.sequence &&
        a.image==b.image && a.index==b.index;
}
bool full_color(const R::ImageSlice& i) {
    return i.image && i.image_generation && i.view && i.view_generation &&
        i.extent.width && i.extent.height && i.extent.depth==1 && i.samples==VK_SAMPLE_COUNT_1_BIT &&
        i.subresource.aspectMask==VK_IMAGE_ASPECT_COLOR_BIT && !i.subresource.baseMipLevel &&
        i.subresource.levelCount==1 && !i.subresource.baseArrayLayer && i.subresource.layerCount==1;
}
bool output_pass(const R::RenderPassScope& p,const R::Submission::Acquisition& target) {
    if(!p.render_pass || !p.render_pass_generation || !p.framebuffer || !p.framebuffer_generation ||
        p.subpass || p.attachments.size()!=1 || p.area.offset.x || p.area.offset.y) return false;
    const auto& a=p.attachments.front();const auto& i=a.image;
    return a.roles==R::Color && !a.index && full_color(i) && i.swapchain==target.swapchain &&
        i.swapchain_generation && i.swapchain_index==target.index && i.image==target.image &&
        p.area.extent.width==i.extent.width && p.area.extent.height==i.extent.height &&
        a.description.storeOp==VK_ATTACHMENT_STORE_OP_STORE;
}
bool same_pass(const R::RenderPassScope& a,const R::RenderPassScope& b) {
    return a.render_pass==b.render_pass && a.render_pass_generation==b.render_pass_generation &&
        a.framebuffer==b.framebuffer && a.framebuffer_generation==b.framebuffer_generation && a.subpass==b.subpass;
}
bool earlier(const Op& a,const Op& b) {
    return a.queue && a.queue==b.queue && a.submit && a.execution &&
        (a.submit<b.submit || (a.submit==b.submit && a.execution<b.execution));
}
}

std::optional<PrivateCameraDisplayRoute> private_camera_display_route(
    const R::Submission& submit,VkQueue queue,const R::Submission::Acquisition& target,
    const PrivateCameraImageDependencies::Report* dependencies,
    const PrivateCameraImageDependencies::Report* preceding_color,
    std::optional<PrivatePresentedColor>* presented_color) try {
    if(presented_color) presented_color->reset();
    if(!submit.sequence || !queue || queue!=submit.queue || submit.result!=VK_SUCCESS ||
        !submit.recordings_current || !submit.acquisitions_complete || !target.swapchain || !target.image ||
        !target.sequence || !target.generation || submit.execution_order.size()>65536) return {};
    const auto acquisitions=std::count_if(submit.acquisitions.begin(),submit.acquisitions.end(),
        [&](const auto& a){return a.image==target.image || (a.swapchain==target.swapchain && a.index==target.index);});
    if(acquisitions!=1 || std::none_of(submit.acquisitions.begin(),submit.acquisitions.end(),
        [&](const auto& a){return same_target(a,target);})) return {};

    std::optional<PrivateCameraDisplayRoute> pending,stored;
    std::optional<PrivatePresentedColor> terminal;
    std::shared_ptr<const R::RenderPassScope> pass;
    bool pass_unknown{};uint64_t ordinal{};
    const auto invalidate_display=[&]{pending.reset();stored.reset();pass_unknown=true;};
    const auto invalidate=[&]{invalidate_display();terminal.reset();};
    const auto touches=[&](const R::RenderPassScope& scope) {
        return std::any_of(scope.attachments.begin(),scope.attachments.end(),
            [&](const auto& a){return a.image.image==target.image;});
    };
    for(const auto& e:submit.execution_order) {
        if(!e.command || !e.recording || !e.recording->generation || !e.event || e.ordinal!=++ordinal ||
            e.batch>=submit.batches.size()) return {};
        Op op{reinterpret_cast<uintptr_t>(queue),submit.sequence,reinterpret_cast<uintptr_t>(e.command),
            e.recording->generation,e.event,e.ordinal};
        using K=R::Submission::Execution::Kind;
        if(e.kind==K::RenderPass) {
            if(e.index>=e.recording->render_passes.size()) return {};
            const auto& b=e.recording->render_passes[e.index];if(b.order!=e.event) return {};
            if(b.kind==R::RenderPassBoundary::Kind::End) {
                if(!b.before) return {};
                if(touches(*b.before)) {
                    stored.reset();
                    terminal.reset();
                    if(pass && same_pass(*pass,*b.before) && output_pass(*b.before,target)) {
                        const auto& color=b.before->attachments.front();
                        if(presented_color) terminal=PrivatePresentedColor{target,color.image,op,op,color.description.finalLayout};
                        if(!pass_unknown && pending) {
                            pending->store=op;
                            pending->layout_ready=op;
                            pending->final_layout=color.description.finalLayout;
                            stored=pending;
                        }
                    }
                    pending.reset();pass.reset();pass_unknown=false;
                }
            } else {
                if(!b.after) return {};
                if((b.before && touches(*b.before)) || touches(*b.after)) {
                    invalidate();pass.reset();
                    if(b.kind==R::RenderPassBoundary::Kind::Begin && output_pass(*b.after,target)) {
                        pass=b.after;pass_unknown=false;
                    }
                }
            }
        } else if(e.kind==K::Shader) {
            if(e.index>=e.recording->calls.size()) return {};
            const auto& c=e.recording->calls[e.index];if(c.order!=e.event) return {};
            if(!c.potential_work) continue;
            if(!c.access_reflected || !c.image_bindings_complete || !c.images) {invalidate();continue;}
            for(const auto& image:*c.images) if(!image.read_only &&
                (image.update_after_bind || image.image.image==target.image)) invalidate();
            const auto scope=c.render_scope ? c.render_scope : e.inherited_scope;
            if(!scope || !touches(*scope)) continue;
            // Multiple/unknown draws within the output pass are not treated as
            // a full replace. This also catches repeated secondary execution.
            if(!pass || pass_unknown || pending || !same_pass(*pass,*scope) || !output_pass(*scope,target) ||
                !c.display_program || c.kind!=R::ShaderCommand::Draw || !c.draw ||
                c.draw->vertices!=4 || c.draw->instances!=1 || c.draw->first_vertex || c.draw->first_instance ||
                !c.buffer_bindings_complete || c.images->size()!=1 || !c.pipeline || !c.pipeline_generation ||
                !c.redirections.empty()) {invalidate_display();continue;}
            const auto& input=c.images->front();
            if(input.set || input.binding || input.element || !input.read_only || input.update_after_bind ||
                input.stages!=VK_SHADER_STAGE_FRAGMENT_BIT || input.type!=VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER ||
                !input.descriptor_set || !input.binding_generation || !input.descriptor_generation || !full_color(input.image) ||
                input.image.image==target.image || input.image.swapchain || !input.image.allocation ||
                !input.image.allocation_generation || !input.image.memory_size) {invalidate_display();continue;}
            pending=PrivateCameraDisplayRoute{target,input.image,scope->attachments.front().image,op,{},c.pipeline,c.pipeline_generation};
            pending->raster_extent_matches=c.display_raster && c.display_raster->covers_extent(pending->output.extent);
            pending->vertex_coverage_matches=c.display_vertices &&
                PrivateDisplayVertexLayout::covers_clip(c.display_vertices->bytes);
            if(dependencies && dependencies->valid && dependencies->submission==submit.sequence) {
                for(const auto& read:dependencies->reads) if(read.operation==op && read.descriptor_read && !read.set &&
                    !read.binding && !read.element && read.accessed_image.view==input.image.view &&
                    read.accessed_image.view_generation==input.image.view_generation &&
                    read.source.image.image==input.image.image &&
                    read.source.image.image_generation==input.image.image_generation && read.token &&
                    earlier(read.source.operation,op) && earlier(read.dependency,op)) {
                    if(pending->input_dependency) {
                        pending->input_version=pending->input_dependency=0;
                        pending->input_writer={};
                        pending->color_root.reset();
                        pending->display_sample.reset();
                        break;
                    }
                    pending->input_version=read.source.version;pending->input_dependency=read.token;
                    pending->input_writer=read.source.operation;
                    pending->color_root=read.source;
                    pending->display_sample=read;
                }
            }
        } else if(e.kind==K::Transfer) {
            if(e.index>=e.recording->transfers.size()) return {};
            const auto& t=e.recording->transfers[e.index];if(t.order!=e.event) return {};
            if(!t.resources_complete || std::any_of(t.resources.begin(),t.resources.end(),
                [&](const auto& r){return r.second.image==target.image;})) invalidate();
        } else if(e.kind==K::ImageMutation) {
            if(e.index>=e.recording->image_mutations.size()) return {};
            const auto& m=e.recording->image_mutations[e.index];if(m.order!=e.event) return {};
            const auto scope=m.render_scope ? m.render_scope : e.inherited_scope;
            if(!m.resources_complete || m.destination==target.image ||
                std::any_of(m.images.begin(),m.images.end(),[&](const auto& i){return i.image==target.image;}) ||
                (m.kind==R::ImageMutation::Kind::Attachments && (!scope || touches(*scope)))) invalidate();
        } else if(e.kind==K::Barrier) {
            if(e.index>=e.recording->barriers.size()) return {};
            const auto& b=e.recording->barriers[e.index];if(b.order!=e.event) return {};
            if(!b.declarations_complete) {invalidate();continue;}
            for(const auto& barrier:b.images) {
                const auto& image=barrier.declaration;
                if(image.image!=target.image) continue;
                if(image.oldLayout==VK_IMAGE_LAYOUT_UNDEFINED ||
                    image.srcQueueFamilyIndex!=VK_QUEUE_FAMILY_IGNORED ||
                    image.dstQueueFamilyIndex!=VK_QUEUE_FAMILY_IGNORED) {
                    invalidate();continue;
                }
                const auto transition=[&](const R::ImageSlice& output,VkImageLayout& layout,Op& ready) {
                    const auto& r=image.subresourceRange;
                    if(!barrier.resource || image.pNext || b.inside_render_pass ||
                        barrier.resource->image_generation!=output.image_generation ||
                        image.oldLayout!=layout || r.aspectMask!=VK_IMAGE_ASPECT_COLOR_BIT ||
                        r.baseMipLevel || r.baseArrayLayer ||
                        (r.levelCount!=1 && r.levelCount!=VK_REMAINING_MIP_LEVELS) ||
                        (r.layerCount!=1 && r.layerCount!=VK_REMAINING_ARRAY_LAYERS)) return false;
                    layout=image.newLayout;ready=op;
                    return true;
                };
                if(stored && !transition(stored->output,stored->final_layout,stored->layout_ready)) invalidate_display();
                if(terminal && !transition(terminal->image,terminal->layout,terminal->layout_ready)) {
                    terminal.reset();
                }
            }
        } else if(e.kind==K::BufferWrite) {
            if(e.index>=e.recording->buffer_writes.size() || e.recording->buffer_writes[e.index].order!=e.event ||
                !e.recording->buffer_writes[e.index].resource) invalidate();
        } else return {};
    }
    if(pass) return {};
    if(presented_color) *presented_color=std::move(terminal);
    if(!stored) return {};
    if(dependencies && dependencies->valid && dependencies->submission==submit.sequence &&
        stored->covers_output() && stored->input_dependency) {
        uint64_t version=stored->input_version;
        auto image=stored->input.image;
        auto generation=stored->input.image_generation;
        auto event=stored->draw;
        auto writer=stored->input_writer;
        // A STORE is a new version. Traverse it only with an exact LOAD edge,
        // never by searching for an earlier write with the same image handle.
        // The walking capture alone has 14 particle stores and six UI stores.
        while(version && stored->upstream_color.size()+stored->upstream_attachments.size()<32) {
            const PrivateCameraImageDependencies::Read* input{};
            using Report=PrivateCameraImageDependencies::Report;
            const Report::SceneColorEdge* compute{};
            const Report::AttachmentColorEdge* attachment{};
            bool duplicate{};
            // The final display quad may be a separate submit. Only the
            // exact writer supplied by the synchronization report selects
            // the prior snapshot; queue order alone cannot join anything.
            const auto* report=dependencies;
            if(writer.submit!=dependencies->submission) {
                if(!preceding_color || !preceding_color->valid ||
                    preceding_color->submission>=dependencies->submission ||
                    preceding_color->submission!=writer.submit) break;
                report=preceding_color;
            }
            for(const auto& e:report->scene_color) if(e.output.version==version) {
                if(compute) {duplicate=true;break;}
                compute=&e;
            }
            for(const auto& e:report->attachment_color) if(e.store.version==version) {
                if(attachment || compute) {duplicate=true;break;}
                attachment=&e;
            }
            if(duplicate || (!compute && !attachment)) break;
            const auto& output=compute ? compute->output : attachment->store;
            input=compute ? &compute->input : &attachment->load;
            if(output.image.image!=image || output.image.image_generation!=generation ||
                output.operation!=writer || !earlier(output.operation,event) ||
                !input->token || !earlier(input->dependency,input->operation) ||
                !earlier(input->source.operation,input->operation) ||
                !input->source.version || input->source.version>=version) break;
            if(compute) {
                if(input->operation!=output.operation || !input->descriptor_read) break;
                stored->upstream_color.push_back(*compute);
            } else {
                if(attachment->mode==PrivateAttachmentColor::Unknown || input->descriptor_read ||
                    input->accessed_image.image!=output.image.image ||
                    input->accessed_image.image_generation!=output.image.image_generation ||
                    input->operation.submit!=output.operation.submit || !earlier(input->operation,output.operation)) break;
                stored->upstream_attachments.push_back(*attachment);
            }
            version=input->source.version;
            image=input->source.image.image;
            generation=input->source.image.image_generation;
            event=input->operation;
            writer=input->source.operation;
            stored->color_root=input->source;
        }
    }
    return stored;
} catch(...) {return {};}

bool private_camera_display_carries_color(const PrivateCameraDisplayRoute& route,
    const PrivateCameraImageDependencies::Write& color) {
    if(!route.covers_output() || !route.input_dependency || !route.color_root ||
        route.final_layout!=VK_IMAGE_LAYOUT_PRESENT_SRC_KHR || !earlier(color.operation,route.draw) ||
        !earlier(route.draw,route.store) || !color.version) return false;
    const auto& root=*route.color_root;
    const auto& a=root.image;const auto& b=color.image;
    return root.operation==color.operation && root.version==color.version && root.encoding==color.encoding &&
        a.image && a.image==b.image && a.image_generation && a.image_generation==b.image_generation &&
        a.allocation && a.allocation==b.allocation && a.allocation_generation &&
        a.allocation_generation==b.allocation_generation && a.memory_offset==b.memory_offset && a.memory_size &&
        a.memory_size==b.memory_size && a.format==b.format && a.storage_format==b.storage_format &&
        a.view==b.view && a.view_generation==b.view_generation && a.extent.width==b.extent.width &&
        a.extent.height==b.extent.height && a.extent.depth==b.extent.depth &&
        a.subresource.aspectMask==b.subresource.aspectMask && a.subresource.baseMipLevel==b.subresource.baseMipLevel &&
        a.subresource.levelCount==b.subresource.levelCount && a.subresource.baseArrayLayer==b.subresource.baseArrayLayer &&
        a.subresource.layerCount==b.subresource.layerCount;
}

bool private_camera_display_matches_output(const PrivateCameraDisplayRoute& route,
    const PrivateCameraImageLineage::Link& output) {
    const auto& image=route.output;
    const auto& target=output.target;
    const auto& resource=output.resource;
    return route.store==output.operation && target.swapchain && target.generation && target.acquire &&
        reinterpret_cast<uintptr_t>(route.target.swapchain)==target.swapchain &&
        route.target.generation==target.generation && route.target.sequence==target.acquire &&
        route.target.index==target.index && reinterpret_cast<uintptr_t>(route.target.image)==target.image &&
        target.image && image.image==route.target.image && image.image_generation &&
        image.image_generation==resource.generation && image.swapchain==route.target.swapchain &&
        image.swapchain_generation && image.swapchain_generation==target.resource_generation &&
        image.swapchain_index==target.index && resource.kind==PrivateCameraImageLineage::Kind::Image &&
        resource.handle==target.image && resource.swapchain==target.swapchain &&
        resource.swapchain_generation==target.resource_generation && resource.image_index==target.index &&
        resource.width==image.extent.width && resource.height==image.extent.height && resource.format==image.format;
}

bool private_camera_display_owns_samples(const PrivateCameraDisplayRoute& route,
    const PrivateCameraImageLineage::Link& output) {
    using L=PrivateCameraImageLineage;
    using Shader=QuanticSceneColorShader;
    using Read=PrivateCameraImageDependencies::Read;
    if (!route.covers_output() || route.final_layout!=VK_IMAGE_LAYOUT_PRESENT_SRC_KHR ||
        !route.input_dependency || !route.display_sample || !output.camera.eye_state.valid() ||
        output.samples.size()>L::max_samples || !private_camera_display_matches_output(route,output)) return false;
    const auto owned=[&](const Read& read,bool require_eye) {
        const L::SampleBinding binding{reinterpret_cast<uintptr_t>(read.descriptor_set),
            read.binding_generation,read.descriptor_generation,reinterpret_cast<uintptr_t>(read.accessed_image.view),
            read.accessed_image.view_generation,read.set,read.binding,read.element};
        if(!binding.valid() || !read.descriptor_read || !read.token || !read.source.version ||
            !earlier(read.source.operation,read.operation) || !earlier(read.dependency,read.operation)) return false;
        const auto matches=[&](const auto& sample) {
            return sample.writer==read.source.operation && sample.reader==read.operation &&
                sample.image==reinterpret_cast<uintptr_t>(read.source.image.image) &&
                sample.generation==read.source.image.image_generation &&
                sample.observed_version==read.source.version && sample.dependency==read.token && sample.binding==binding;
        };
        const auto found=std::find_if(output.samples.begin(),output.samples.end(),matches);
        return found!=output.samples.end() && std::find_if(std::next(found),output.samples.end(),matches)==output.samples.end() &&
            (found->eye_owned ? !found->certified_independent : !require_eye && found->certified_independent);
    };
    const auto& display=*route.display_sample;
    if(display.operation!=route.draw || display.source.operation!=route.input_writer ||
        display.source.version!=route.input_version || display.token!=route.input_dependency || !owned(display,true)) return false;
    for(const auto& edge:route.upstream_color) {
        const auto slot=quantic_scene_color_binding(edge.program);
        if(slot>=32 || edge.input.set || edge.input.binding!=slot || edge.input.element ||
            edge.input.operation!=edge.output.operation || !owned(edge.input,true)) return false;
        const auto expected=quantic_scene_color_image_mask(edge.program)&~(1u<<slot);
        if(edge.required_auxiliary_mask!=expected || edge.unresolved_auxiliary_mask) return false;
        uint32_t seen{};
        for(const auto& read:edge.auxiliary) {
            if(read.set || read.binding>=32 || read.element || read.operation!=edge.output.operation) return false;
            const auto bit=1u<<read.binding;
            if(!(expected&bit) || (seen&bit)) return false;
            // Only LUT/noise and luminance can use explicitly certified
            // independent content. Depth, motion and blur need this eye.
            const bool independent=edge.program==Shader::ViewportGrade ||
                ((edge.program==Shader::BloomComposite || edge.program==Shader::DepthOfFieldFinish) && read.binding==1) ||
                (edge.program==Shader::MotionBlurFinish && read.binding==4);
            if(!owned(read,!independent)) return false;
            seen|=bit;
        }
        if(seen!=expected) return false;
    }
    return true;
}

bool PrivateCameraCopySource::matches(const CameraRenderReceipt& r) const noexcept {
    return r.image==reinterpret_cast<uintptr_t>(target.image) &&
        r.swapchain==reinterpret_cast<uintptr_t>(target.swapchain) && r.swapchain_generation==target.generation &&
        r.acquire_sequence==target.sequence && r.image_index==target.index && r.image_generation==image.image_generation &&
        r.width==image.extent.width && r.height==image.extent.height && r.format==image.format &&
        r.queue==store.queue && r.submit_sequence==store.submit && r.output_execution==store.execution && r.output_version &&
        (!expected_transaction || (r.recording_transaction==expected_transaction &&
            r.output_version==expected_output_version)) &&
        (!expected_pose || (r.pose.sequence==expected_pose && r.eye==expected_eye)) &&
        (!expected_cut || r.camera_cut==expected_cut);
}

bool private_present_color_ready(const PrivatePresentedColor& color,const R::Submission& submission,
    std::span<const VkSemaphore> waits) {
    if(!color.target.swapchain || !color.target.generation || !color.target.sequence || !full_color(color.image) ||
        color.image.image!=color.target.image || color.image.swapchain!=color.target.swapchain ||
        !color.image.swapchain_generation || color.image.swapchain_index!=color.target.index ||
        color.layout!=VK_IMAGE_LAYOUT_PRESENT_SRC_KHR || !(color.image.usage&VK_IMAGE_USAGE_TRANSFER_SRC_BIT) ||
        submission.result!=VK_SUCCESS ||
        !submission.recordings_current || !submission.acquisitions_complete || waits.empty() || waits.size()>16 ||
        !submission.queue || submission.sequence!=color.store.submit ||
        reinterpret_cast<uintptr_t>(submission.queue)!=color.store.queue ||
        (color.store!=color.layout_ready && !earlier(color.store,color.layout_ready))) return false;
    if(std::any_of(submission.acquisitions.begin(),submission.acquisitions.end(),[&](const auto& a) {
        return !same_target(a,color.target) && (a.image==color.target.image ||
            (a.swapchain==color.target.swapchain && a.index==color.target.index));
    }) || std::count_if(submission.acquisitions.begin(),submission.acquisitions.end(),
            [&](const auto& a){return same_target(a,color.target);})!=1) return false;
    const auto batch=[&](const Op& op)->std::optional<size_t> {
        if(!op.execution || op.execution>submission.execution_order.size() ||
            op.queue!=color.store.queue || op.submit!=submission.sequence) return {};
        const auto& ex=submission.execution_order[op.execution-1];
        if(!ex.recording || ex.ordinal!=op.execution || ex.event!=op.event || ex.recording->generation!=op.recording ||
            reinterpret_cast<uintptr_t>(ex.command)!=op.command || ex.batch>=submission.batches.size()) return {};
        return ex.batch;
    };
    const auto store_batch=batch(color.store), layout_batch=batch(color.layout_ready);
    if(!store_batch || !layout_batch || *store_batch>*layout_batch) return false;
    const auto& store=submission.execution_order[color.store.execution-1];
    if(store.kind!=R::Submission::Execution::Kind::RenderPass || store.index>=store.recording->render_passes.size()) return false;
    const auto& boundary=store.recording->render_passes[store.index];
    if(boundary.kind!=R::RenderPassBoundary::Kind::End || boundary.order!=color.store.event ||
        !boundary.before || !output_pass(*boundary.before,color.target)) return false;
    const auto& recorded=boundary.before->attachments.front().image;
    if(recorded.image_generation!=color.image.image_generation || recorded.swapchain_generation!=color.image.swapchain_generation ||
        recorded.view!=color.image.view || recorded.view_generation!=color.image.view_generation ||
        recorded.extent.width!=color.image.extent.width || recorded.extent.height!=color.image.extent.height ||
        recorded.format!=color.image.format || recorded.usage!=color.image.usage) return false;
    if(color.store==color.layout_ready) {
        if(boundary.before->attachments.front().description.finalLayout!=color.layout) return false;
    } else {
        const auto& end=submission.execution_order[color.layout_ready.execution-1];
        if(end.kind!=R::Submission::Execution::Kind::Barrier || end.index>=end.recording->barriers.size()) return false;
        const auto& barriers=end.recording->barriers[end.index];
        if(barriers.order!=color.layout_ready.event || !barriers.declarations_complete || barriers.inside_render_pass) return false;
        const auto target_barrier=[&](const auto& b) {return b.declaration.image==color.image.image;};
        const auto at=std::ranges::find_if(barriers.images,target_barrier);
        if(at==barriers.images.end() || std::find_if(std::next(at),barriers.images.end(),target_barrier)!=barriers.images.end() ||
            !at->resource || at->resource->image_generation!=color.image.image_generation) return false;
        const auto& b=at->declaration;
        const auto& r=b.subresourceRange;
        if(b.pNext || b.newLayout!=color.layout || b.oldLayout==VK_IMAGE_LAYOUT_UNDEFINED ||
            b.srcQueueFamilyIndex!=VK_QUEUE_FAMILY_IGNORED || b.dstQueueFamilyIndex!=VK_QUEUE_FAMILY_IGNORED ||
            r.aspectMask!=VK_IMAGE_ASPECT_COLOR_BIT || r.baseMipLevel || r.baseArrayLayer ||
            (r.levelCount!=1 && r.levelCount!=VK_REMAINING_MIP_LEVELS) ||
            (r.layerCount!=1 && r.layerCount!=VK_REMAINING_ARRAY_LAYERS)) return false;
    }
    for(size_t i{};i<waits.size();++i) {
        const auto semaphore=waits[i];
        if(!semaphore || std::find(waits.begin(),waits.begin()+i,semaphore)!=waits.begin()+i) return false;
        bool signaled{};
        for(size_t j{};j<submission.batches.size();++j) {
            const auto& b=submission.batches[j];
            // Reject a wait after our signal, including consumption and reuse
            // in another batch of the same original vkQueueSubmit.
            if(signaled && std::find(b.waits.begin(),b.waits.end(),semaphore)!=b.waits.end()) return false;
            const auto count=std::count(b.signals.begin(),b.signals.end(),semaphore);
            if(count) {
                if(signaled || count!=1 || j<*layout_batch) return false;
                signaled=true;
            }
        }
        if(!signaled) return false;
    }
    return true;
}

bool private_camera_display_target_ready(
    const PrivateCameraDisplayRoute& route,const R::Submission& submission,std::span<const VkSemaphore> waits) {
    return route.raster_extent_matches && route.input_dependency && private_present_color_ready(
        {route.target,route.output,route.store,route.layout_ready,route.final_layout},submission,waits);
}

std::optional<PrivateCameraCopySource> private_camera_copy_source(
    const PrivateCameraDisplayRoute& route,const R::Submission& submission,std::span<const VkSemaphore> waits) {
    if(!route.covers_output() || !private_camera_display_target_ready(route,submission,waits)) return {};
    return PrivateCameraCopySource{route.target,route.output,route.store};
}

} // namespace detroitvr
