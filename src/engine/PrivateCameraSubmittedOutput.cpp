#include "PrivateCameraRecordingOwner.hpp"
#include "PrivateCameraResources.hpp"
#include "PrivatePackedWorldConsumption.hpp"

#include <algorithm>

namespace detroitvr {
namespace {
template<class T> uint64_t value(T handle) { return reinterpret_cast<uintptr_t>(handle); }
bool matches(const PrivateCameraImageLineage::Resource& expected, const PrivateCameraResources::ImageSlice& actual) {
    return expected.kind==PrivateCameraImageLineage::Kind::Image && expected.handle==value(actual.image) &&
        expected.generation==actual.image_generation && expected.width==actual.extent.width &&
        expected.height==actual.extent.height && expected.format==actual.format && actual.extent.depth==1 &&
        actual.samples==VK_SAMPLE_COUNT_1_BIT && actual.subresource.aspectMask==VK_IMAGE_ASPECT_COLOR_BIT &&
        actual.subresource.baseMipLevel==0 && actual.subresource.levelCount==1 &&
        actual.subresource.baseArrayLayer==0 && actual.subresource.layerCount==1 &&
        expected.allocation==value(actual.allocation) && expected.allocation_generation==actual.allocation_generation &&
        expected.offset==actual.memory_offset && expected.size==actual.memory_size &&
        expected.swapchain==value(actual.swapchain) && expected.swapchain_generation==actual.swapchain_generation &&
        (!expected.swapchain || expected.image_index==actual.swapchain_index);
}
bool mutation_touches(const PrivateCameraResources::Submission::Execution& execution,
    const PrivateCameraImageLineage::Resource& image) {
    using R=PrivateCameraResources;
    if(!execution.recording || execution.index>=execution.recording->image_mutations.size()) return true;
    const auto& mutation=execution.recording->image_mutations[execution.index];
    if(!mutation.resources_complete || mutation.order!=execution.event) return true;
    if(mutation.kind==R::ImageMutation::Kind::Attachments) {
        const auto scope=mutation.render_scope ? mutation.render_scope : execution.inherited_scope;
        if(!scope || mutation.attachments.empty() || mutation.rectangles.empty()) return true;
        VkImageAspectFlags aspects{};
        for(const auto& attachment:mutation.attachments) aspects|=attachment.aspectMask;
        return std::any_of(scope->attachments.begin(),scope->attachments.end(),[&](const auto& a) {
            return (aspects&VK_IMAGE_ASPECT_COLOR_BIT) && (a.roles&(R::Color|R::Resolve)) && matches(image,a.image);
        });
    }
    if(mutation.images.empty()) return true;
    return std::any_of(mutation.images.begin(),mutation.images.end(),[&](const auto& slice) {return matches(image,slice);});
}
bool writes_image(const PrivateCameraResources::Submission::Execution& execution,
    const PrivateCameraImageLineage::Resource& image) {
    using E=PrivateCameraResources::Submission::Execution;
    if (!execution.recording) return false;
    const auto& r=*execution.recording;
    if (execution.kind==E::Kind::Shader) {
        if (execution.index>=r.calls.size()) return false;
        const auto& call=r.calls[execution.index];
        if (call.order!=execution.event || !call.potential_work || !call.access_reflected || !call.image_bindings_complete) return false;
        if (call.images && std::any_of(call.images->begin(),call.images->end(),[&](const auto& a) {
            return !a.read_only && !a.update_after_bind && matches(image,a.image);
        })) return true;
        const auto scope=call.render_scope ? call.render_scope : execution.inherited_scope;
        if (scope && std::any_of(scope->attachments.begin(),scope->attachments.end(),[&](const auto& a) {
            return (a.roles & (PrivateCameraResources::Color|PrivateCameraResources::Resolve)) && matches(image,a.image);
        })) return true;
    } else if (execution.kind==E::Kind::Transfer) {
        if (execution.index>=r.transfers.size()) return false;
        const auto& transfer=r.transfers[execution.index];
        return transfer.order==execution.event && transfer.resources_complete &&
            std::any_of(transfer.resources.begin(),transfer.resources.end(),[&](const auto& pair) {return matches(image,pair.second);});
    } else if (execution.kind==E::Kind::RenderPass) {
        if (execution.index>=r.render_passes.size()) return false;
        const auto& boundary=r.render_passes[execution.index];
        return boundary.order==execution.event && boundary.kind==PrivateCameraResources::RenderPassBoundary::Kind::End &&
            boundary.before && std::any_of(boundary.before->attachments.begin(),boundary.before->attachments.end(),[&](const auto& a) {
                return (a.roles & (PrivateCameraResources::Color|PrivateCameraResources::Resolve)) &&
                    a.description.storeOp==VK_ATTACHMENT_STORE_OP_STORE && matches(image,a.image);
            });
    }
    return false;
}
std::vector<PrivateCameraImageLineage::Resource> wsi_writes(const PrivateCameraResources::Submission::Execution& execution) {
    using E=PrivateCameraResources::Submission::Execution;
    std::vector<PrivateCameraImageLineage::Resource> result;
    const auto add=[&](const PrivateCameraResources::ImageSlice& image) {
        if (!image.swapchain || !image.swapchain_generation || image.swapchain_index==UINT32_MAX) return;
        PrivateCameraImageLineage::Resource r{value(image.image),image.image_generation,0,0,0,0,
            PrivateCameraImageLineage::Kind::Image,image.extent.width,image.extent.height,
            static_cast<uint32_t>(image.format),value(image.swapchain),image.swapchain_generation,image.swapchain_index};
        if (matches(r,image) && writes_image(execution,r) && std::find(result.begin(),result.end(),r)==result.end())
            result.push_back(r);
    };
    if (!execution.recording) return result;
    const auto& r=*execution.recording;
    if (execution.kind==E::Kind::Shader && execution.index<r.calls.size()) {
        const auto& call=r.calls[execution.index];
        if (call.images) for (const auto& image:*call.images) if (!image.read_only) add(image.image);
        const auto scope=call.render_scope ? call.render_scope : execution.inherited_scope;
        if (scope) for (const auto& a:scope->attachments)
            if (a.roles & (PrivateCameraResources::Color|PrivateCameraResources::Resolve)) add(a.image);
    } else if (execution.kind==E::Kind::Transfer && execution.index<r.transfers.size()) {
        for (const auto& pair:r.transfers[execution.index].resources) add(pair.second);
    } else if (execution.kind==E::Kind::RenderPass && execution.index<r.render_passes.size()) {
        const auto& boundary=r.render_passes[execution.index];
        if (boundary.kind==PrivateCameraResources::RenderPassBoundary::Kind::End && boundary.before)
            for (const auto& a:boundary.before->attachments) add(a.image);
    }
    return result;
}
}

void PrivateCameraRecordingOwner::submitted_original(VkQueue queue, std::span<const VkSubmitInfo> submits,
    VkResult result, const PrivateCameraResources& resources) try {
    // Caller holds resources.lock() across BOTH observers and the original API.
    const auto resource_lock=resources.lock();
    const auto snapshot=resources.last_submission();
    bool valid=snapshot && snapshot->sequence && snapshot->queue==queue && snapshot->result==result &&
        snapshot->recordings_current && snapshot->batches.size()==submits.size();
    {
        std::scoped_lock lock(m_mutex);
        valid=valid && snapshot->sequence>m_original_call;
        m_original_call=valid ? snapshot->sequence : 0;
        m_original_queue=valid ? queue : VK_NULL_HANDLE;
    }
    OriginalTracking tracking;
    for (uint32_t index{};index<submits.size();++index) {
        const auto& info=submits[index];
        OriginalBatch evidence{snapshot ? snapshot->sequence : 0,index,valid};
        evidence.tracking=&tracking;
        if (evidence.valid) {
            const auto& batch=snapshot->batches[index];
            evidence.valid=batch.commands.size()==info.commandBufferCount && (info.commandBufferCount==0 || info.pCommandBuffers);
            for (size_t c{};evidence.valid && c<batch.commands.size();++c)
                evidence.valid=batch.commands[c].command==info.pCommandBuffers[c] && batch.commands[c].recording;
            for (const auto& execution:snapshot->execution_order) {
                if (execution.batch!=index || execution.kind!=PrivateCameraResources::Submission::Execution::Kind::Shader) continue;
                if (!execution.recording || execution.index>=execution.recording->calls.size()) {evidence.valid=false;break;}
                const auto& call=execution.recording->calls[execution.index];
                for (const auto& change:call.redirections) {
                    if (!execution.ordinal || call.order!=execution.event || !call.potential_work || evidence.uses.size()>=32768) {
                        evidence.valid=false;break;
                    }
                    evidence.uses.push_back({change.transaction,change.member,execution.command,
                        execution.recording->generation,execution.event,execution.ordinal});
                }
                if(call.temporal_redirection) {
                    const auto& temporal=*call.temporal_redirection;
                    if(!execution.ordinal || call.order!=execution.event || !call.potential_work ||
                        !temporal.descriptor.current() || evidence.uses.size()>=32768) {evidence.valid=false;break;}
                    evidence.uses.push_back({temporal.transaction,temporal.member,execution.command,
                        execution.recording->generation,execution.event,execution.ordinal});
                }
            }
        }
        if (info.commandBufferCount && !info.pCommandBuffers) {bookkeeping_failed();return;}
        submitted_batch(queue,{info.pCommandBuffers,info.commandBufferCount},result,&evidence);
    }
    std::scoped_lock lock(m_mutex);
    std::sort(tracking.batches.begin(),tracking.batches.end(),std::less<PrivateCameraGpuBatch*>{});
    tracking.batches.erase(std::unique(tracking.batches.begin(),tracking.batches.end()),tracking.batches.end());
    if (!tracking.batches.empty() && PrivateCameraGpuBatch::track_submitted(tracking.batches,queue)!=VK_SUCCESS)
        for (const auto& frame:tracking.frames) frame->abandoned=true;
    if (!valid || result!=VK_SUCCESS) {
        for (auto& [_,f]:m_frames) {
            f->submitted_images.clear();
            if (f->streaming && f->queue && !f->consumed) f->abandoned=true;
        }
        return;
    }
    if (m_frames.empty()) return;
    if(const auto& replacement=snapshot->replacement) {
        namespace Packed=PrivatePackedWorldConsumption;
        using L=PrivateCameraImageLineage;
        const auto& camera=replacement->camera;
        if(const auto it=m_frames.find(camera.transaction);it!=m_frames.end()) {
            auto& f=*it->second;
            const auto& r=f.receipt;
            const L::Camera registered{r.recording_transaction,r.camera_owner,r.pose.sequence,r.engine_frame,
                r.eye,r.camera_generation,f.eye_state};
            for(const auto& e:snapshot->execution_order) {
                if(e.kind!=PrivateCameraResources::Submission::Execution::Kind::Shader || !e.recording ||
                    e.index>=e.recording->calls.size()) continue;
                const auto& draw=e.recording->calls[e.index];
                if(!draw.packed_world_transaction) continue;
                const L::Operation op{value(queue),snapshot->sequence,value(e.command),e.recording->generation,e.event,e.ordinal};
                if(!f.streaming || f.sealed || f.abandoned || f.consumed || f.queue!=queue || camera!=registered ||
                    !f.viewport || f.submitted_chunks.empty() ||
                    !Packed::accepted(*snapshot,e,draw,registered,[&](const auto member) {
                        if(f.producers.size()>=L::max_producers || !f.producers.insert({member,op}).second) return false;
                        const auto route=member==Packed::direct ? MemberRoute::DirectPass : MemberRoute::GeneratedConsumer;
                        const auto [found,fresh]=f.member_routes.emplace(member.id,route);
                        if(found->second!=route || f.member_batches.contains(member.id)) return false;
                        if(fresh) {
                            if(f.required.size()>=256) return false;
                            f.required.insert(std::lower_bound(f.required.begin(),f.required.end(),member.id),member.id);
                            f.submitted_members.insert(std::lower_bound(f.submitted_members.begin(),f.submitted_members.end(),member.id),member.id);
                        }
                        f.direct|=member==Packed::direct;
                        return true;
                    })) {f.abandoned=true;break;}
                if(f.original_call<op.submit || (f.original_call==op.submit && f.original_execution<op.execution)) {
                    f.original_call=op.submit;f.original_batch=e.batch;f.original_execution=op.execution;
                }
            }
        }
    }
    // Distill only exact WSI writes while the original snapshot still exists.
    // A subsequent synchronization-only submit need not repeat the image write.
    // This journal is not proof of coverage, content provenance or visibility.
    for (const auto& execution:snapshot->execution_order) {
        if(execution.kind==PrivateCameraResources::Submission::Execution::Kind::ImageMutation) {
            for(auto& [_,f]:m_frames) {
                if(!f->streaming || f->abandoned || f->consumed) continue;
                // A clear/upload can erase earlier scene content, even with a
                // partial rectangle. It can NEVER become new scene evidence.
                const auto touches=[&](const auto& entry) {return mutation_touches(execution,entry.resource);};
                const bool affected=std::any_of(f->submitted_images.begin(),f->submitted_images.end(),touches);
                if(affected && (f->sealed || f->queue!=queue)) f->abandoned=true;
                std::erase_if(f->submitted_images,touches);
            }
            continue;
        }
        for (const auto& image:wsi_writes(execution)) {
            const PrivateCameraImageLineage::Operation op{value(queue),snapshot->sequence,value(execution.command),
                execution.recording->generation,execution.event,execution.ordinal};
            const auto acquired=std::find_if(snapshot->acquisitions.begin(),snapshot->acquisitions.end(),[&](const auto& a) {
                return value(a.swapchain)==image.swapchain && value(a.image)==image.handle && a.index==image.image_index;
            });
            const bool unique_acquire=snapshot->acquisitions_complete && acquired!=snapshot->acquisitions.end() &&
                acquired->generation && acquired->sequence && std::count_if(snapshot->acquisitions.begin(),snapshot->acquisitions.end(),
                    [&](const auto& a) {return value(a.image)==image.handle;})==1;
            for (auto& [_,f]:m_frames) {
                if (!f->streaming || f->abandoned || f->consumed) continue;
                if (f->sealed) {
                    if (f->receipt.image==image.handle) f->abandoned=true;
                    continue;
                }
                const auto old=std::find_if(f->submitted_images.begin(),f->submitted_images.end(),
                    [&](const auto& entry) {return entry.resource.handle==image.handle;});
                if (f->queue!=queue) {
                    if (old!=f->submitted_images.end()) {f->submitted_images.clear();f->abandoned=true;}
                    continue;
                }
                if (!f->original_call || f->original_call>op.submit ||
                    (f->original_call==op.submit && f->original_execution>op.execution)) continue;
                if (!unique_acquire) {f->submitted_images.clear();f->abandoned=true;continue;}
                if (old!=f->submitted_images.end()) *old={image,op,acquired->generation,acquired->sequence};
                else if (f->submitted_images.size()<16) f->submitted_images.push_back({image,op,acquired->generation,acquired->sequence});
                else {f->submitted_images.clear();f->abandoned=true;}
            }
        }
    }
} catch (...) {bookkeeping_failed();}

std::vector<PrivateCameraImageLineage::Member> PrivateCameraRecordingOwner::accepted_packed_world_members(
    Transaction transaction) const {
    std::scoped_lock lock(m_mutex);
    const auto it=m_frames.find(transaction);
    if(m_failed || it==m_frames.end() || it->second->abandoned) return {};
    std::vector<PrivateCameraImageLineage::Member> result;
    for(const auto m:{PrivatePackedWorldConsumption::direct,PrivatePackedWorldConsumption::generated})
        if(std::binary_search(it->second->submitted_members.begin(),it->second->submitted_members.end(),m.id)) result.push_back(m);
    return result;
}

bool PrivateCameraRecordingOwner::finish_submitted_stream(Transaction transaction, const PrivateCameraResources& resources,
    const PrivateCameraImageLineage::Link& output, std::span<const uint32_t> members) try {
    // Same lock order as recording/submission: resources, then owner. Keep the
    // current WSI identity and the frozen submission stable throughout the join.
    const auto resource_lock=resources.lock();
    const auto snapshot=resources.last_submission();
    std::scoped_lock lock(m_mutex);
    const auto it=m_frames.find(transaction);
    if (m_failed || it==m_frames.end() || !snapshot || !snapshot->recordings_current || snapshot->result!=VK_SUCCESS ||
        snapshot->sequence!=m_original_call || snapshot->queue!=m_original_queue) return false;
    auto& f=*it->second; auto& r=f.receipt; const auto& op=output.operation; const auto& target=output.target;
    if (!f.streaming || !f.eye_state.valid() || f.producers.empty() || f.sealed || f.abandoned || f.consumed ||
        f.output_submitted || f.unjoined_use ||
        !f.viewport || !f.direct || f.completion_unknown() || !f.descriptors_current() || value(f.queue)!=op.queue || !f.original_call ||
        !std::equal(members.begin(),members.end(),f.required.begin(),f.required.end()) || f.submitted_members!=f.required ||
        output.camera.transaction!=transaction || output.camera.source!=r.camera_owner ||
        output.camera.source_generation!=r.camera_generation || output.camera.pose!=r.pose.sequence ||
        output.camera.frame!=r.engine_frame || output.camera.eye!=r.eye || output.camera.eye_state!=f.eye_state ||
        !std::equal(output.producers.begin(),output.producers.end(),f.producers.begin(),f.producers.end()) ||
        !output.version || !output.visibility_dependency ||
        output.members.size()!=f.required.size() || !op.submit || op.submit>snapshot->sequence ||
        !op.execution || f.original_call>op.submit || (f.original_call==op.submit && f.original_execution>op.execution) ||
        !target.swapchain || !target.generation || !target.acquire || target.image!=output.resource.handle ||
        output.resource.swapchain!=target.swapchain || output.resource.swapchain_generation!=target.resource_generation ||
        output.resource.image_index!=target.index) return false;
    for (size_t n{};n<f.required.size();++n) {
        const auto id=f.required[n]; const auto route=f.member_routes.find(id);
        if (route==f.member_routes.end() || output.members[n].id!=id) return false;
        const auto expected=route->second==MemberRoute::DirectPass ? PrivateCameraImageLineage::Route::Direct :
            PrivateCameraImageLineage::Route::Generated;
        if (output.members[n].route!=expected) return false;
    }
    const auto actual=std::find_if(f.submitted_images.begin(),f.submitted_images.end(),[&](const auto& e) {
        return e.operation==op && e.resource==output.resource && e.swapchain_epoch==target.generation &&
            e.acquire_sequence==target.acquire;
    });
    if (actual==f.submitted_images.end()) return false;
    const auto current=resources.image_slice(reinterpret_cast<VkImage>(static_cast<uintptr_t>(target.image)),
        {VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1});
    if (!current || !matches(output.resource,*current)) return false;
    // A later display-only submit need not reference any camera descriptors.
    // The earlier camera-batch markers cannot prove that its final write has
    // completed. Append a tail marker on the actual present queue, after the
    // joined original submit, without consuming its presentation semaphores.
    if (f.submitted_chunks.empty() || f.submitted_chunks.front()>=f.batches.size() ||
        !f.batches[f.submitted_chunks.front()] ||
        f.batches[f.submitted_chunks.front()]->track_submitted(f.queue)!=VK_SUCCESS) {
        f.abandoned=true;
        return false;
    }
    r.swapchain=target.swapchain; r.swapchain_generation=target.generation; r.acquire_sequence=target.acquire;
    r.image=target.image; r.image_index=target.index;
    r.width=output.resource.width; r.height=output.resource.height; r.format=output.resource.format;
    r.queue=op.queue; r.submit_sequence=op.submit;
    r.image_generation=output.resource.generation;
    r.output_version=output.version; r.output_execution=op.execution;
    r.camera_cut=output.camera.eye_state.cut;
    r.projection_path=output.projection_path;
    f.sealed=true; f.output_submitted=true;
    return true;
} catch (...) {bookkeeping_failed();return false;}

} // namespace detroitvr
