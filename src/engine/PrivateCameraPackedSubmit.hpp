#pragma once

#include "PrivateCameraPackedZone.hpp"
#include "PrivateCameraRecordingOwner.hpp"

#include <algorithm>
#include <functional>

namespace detroitvr {

// Lives for one vkQueueSubmit call under the resource and application queue
// locks. The caller forwards data() exactly once, with the original fence.
class PrivateCameraPackedSubmit {
public:
    struct Request {
        std::shared_ptr<PrivateCameraPackedZone> zone;
        PrivateCameraPackedZone::Eye eye;
        uint32_t batch{},slot{};
        enum class Pass { World, Reflection } pass{};
        std::vector<std::vector<PrivateCameraPackedZone::WriterDraw>> children;
        std::shared_ptr<const std::vector<uint32_t>> fragment;
        // The live binder derives B52/B53/B54 from the selected native draw.
        std::vector<PrivateCameraPackedZone::EyeBuffer> uniforms;
        std::vector<PrivateCameraPackedZone::EyeBuffer> auxiliary;
    };
    using Source=std::function<std::optional<Request>(const PrivateCameraResources&,
        const PrivateCameraResources::Submission&,const PrivateCameraImageLineage::Camera&)>;

    bool prepare(Request request,const PrivateCameraImageLineage::Camera& camera,
        PrivateCameraResources& resources,const PrivateCameraResources::Submission& submitted,
        PrivateCameraRecordingOwner& owner,std::span<const VkSubmitInfo> native,
        const PrivateCameraPackedZone::SubmitCommands& api,PrivateCameraResources::HostReader read=nullptr) noexcept try {
        if(m_slot || !request.zone || request.eye.camera!=camera || request.eye.queue!=submitted.queue ||
            !resources.submission_pending(submitted) || native.size()!=submitted.batches.size() ||
            request.batch>=native.size()) return false;
        const auto& s=native[request.batch];
        const auto& tracked=submitted.batches[request.batch];
        if(s.sType!=VK_STRUCTURE_TYPE_SUBMIT_INFO || s.pNext || !s.pCommandBuffers ||
            !s.commandBufferCount || s.commandBufferCount!=tracked.commands.size() || request.slot>=s.commandBufferCount ||
            tracked.waits.size()!=s.waitSemaphoreCount || tracked.wait_stages.size()!=s.waitSemaphoreCount ||
            tracked.signals.size()!=s.signalSemaphoreCount ||
            (s.waitSemaphoreCount && (!s.pWaitSemaphores || !s.pWaitDstStageMask ||
                !std::equal(tracked.waits.begin(),tracked.waits.end(),s.pWaitSemaphores) ||
                !std::equal(tracked.wait_stages.begin(),tracked.wait_stages.end(),s.pWaitDstStageMask))) ||
            (s.signalSemaphoreCount && (!s.pSignalSemaphores ||
                !std::equal(tracked.signals.begin(),tracked.signals.end(),s.pSignalSemaphores)))) return false;
        for(size_t n{};n<tracked.commands.size();++n)
            if(s.pCommandBuffers[n]!=tracked.commands[n].command) return false;
        const auto original=s.pCommandBuffers[request.slot];
        size_t occurrences{};
        for(const auto& b:native) {
            if(b.commandBufferCount && !b.pCommandBuffers) return false;
            if(b.commandBufferCount)
                occurrences+=std::count(b.pCommandBuffers,b.pCommandBuffers+b.commandBufferCount,original);
        }
        if(!original || occurrences!=1 || !request.zone->m_owner) return false;
        if((request.pass!=Request::Pass::World && request.pass!=Request::Pass::Reflection) ||
            (request.pass==Request::Pass::World && (request.fragment || !request.uniforms.empty() ||
                !request.auxiliary.empty() || request.children.empty())) ||
            (request.pass==Request::Pass::Reflection && (!request.fragment || request.fragment->empty() ||
                request.uniforms.size()!=3 || request.auxiliary.empty() || !request.children.empty()))) return false;

        m_submits.assign(native.begin(),native.end());
        m_commands.assign(s.pCommandBuffers,s.pCommandBuffers+s.commandBufferCount);
        auto& zone=*request.zone;
        const auto slot=request.pass==Request::Pass::World ?
            zone.record_submit_world(request.eye,resources,submitted,request.batch,request.slot,request.children,api) :
            zone.record_submit_reflection(request.eye,resources,submitted,request.batch,request.slot,*request.fragment,
                request.uniforms,request.auxiliary,api);
        if(!slot || !zone.submit_slot_current(*slot) || !resources.submission_pending(submitted) ||
            slot->m_native!=original || slot->m_batch!=request.batch || slot->m_slot!=request.slot ||
            slot->m_submit!=submitted.sequence) return false;
        auto effective=resources.effective_submission(submitted,request.batch,request.slot,
            {slot->m_replacement,slot->m_executed},read);
        if(!effective) return false; // Never forward unjournaled private commands.
        auto& storage=*zone.m_owner;
        const auto keep=[&](const auto& batch) {
            if(!batch || batch.get()==&storage || batch->m_api.device!=storage.m_api.device || batch->m_packed_recording ||
                batch->m_retired || batch->m_failed || batch->m_completion_unknown) return false;
            auto& keepers=storage.m_packed_keepers;
            if(std::find(keepers.begin(),keepers.end(),batch)!=keepers.end()) return true;
            if(keepers.size()>=128) return false;
            keepers.push_back(batch);
            return true;
        };
        for(const auto& scope:zone.m_scopes) if(scope.replacement.pass && !keep(scope.template_owner)) return false;
        for(const auto& writer:zone.m_writer_caches) if(!keep(writer)) return false;
        if(!owner.register_external_batch(zone.m_owner)) return false;
        m_commands[request.slot]=slot->m_replacement;
        m_submits[request.batch].pCommandBuffers=m_commands.data();
        m_zone=std::move(request.zone);
        m_original=&submitted;
        m_effective=std::move(effective);
        m_slot=slot;
        return true;
    } catch(...) {return false;}

    const VkSubmitInfo* data(const VkSubmitInfo* original) const noexcept {
        return m_slot ? m_submits.data() : original;
    }
    bool replaced() const noexcept {return m_slot.has_value();}

    void complete(VkResult result,std::shared_ptr<PrivateCameraResources::Submission>& accepted) noexcept {
        if(!m_slot || !m_zone) return;
        const auto slot=*m_slot;
        auto& storage=*m_zone->m_owner;
        const bool tracked=result==VK_SUCCESS && storage.track_submitted_impl(slot.m_eye.queue,true)==VK_SUCCESS;
        const bool current=accepted && accepted.get()==m_original && accepted->sequence==slot.m_submit &&
            accepted->queue==slot.m_eye.queue && m_effective;
        const bool committed=tracked && current && m_zone->commit_submit_slot(slot);
        if(!committed) {
            m_zone->m_execution_failed=true;
            if(!tracked) storage.abandon_completion();
        }
        if(current) {
            accepted=std::move(m_effective);
            if(result==VK_SUCCESS) accepted->replacement=PrivateCameraResources::Submission::Replacement{
                slot.m_batch,slot.m_slot,slot.m_native,slot.m_replacement,slot.m_eye.camera,committed};
        }
        if(accepted && !committed) accepted->recordings_current=false;
        m_slot.reset();
        m_zone.reset();
        m_original=nullptr;
        m_effective.reset();
    }

    PrivateCameraPackedSubmit()=default;
    PrivateCameraPackedSubmit(const PrivateCameraPackedSubmit&)=delete;
    PrivateCameraPackedSubmit& operator=(const PrivateCameraPackedSubmit&)=delete;
private:
    std::shared_ptr<PrivateCameraPackedZone> m_zone;
    std::optional<PrivateCameraPackedZone::SubmitSlot> m_slot;
    const PrivateCameraResources::Submission* m_original{};
    std::shared_ptr<PrivateCameraResources::Submission> m_effective;
    std::vector<VkSubmitInfo> m_submits;
    std::vector<VkCommandBuffer> m_commands;
};

} // namespace detroitvr
