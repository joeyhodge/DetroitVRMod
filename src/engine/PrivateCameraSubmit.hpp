#pragma once

#include "PrivateCameraRecordingOwner.hpp"

namespace detroitvr {

// Owns only replacement wait masks and submit headers. The application's
// semaphore/command arrays, fence and pNext chains stay unchanged. Prepare
// BEFORE the real submit; report the effective masks to dependency tracking.
class PrivateCameraSubmit {
public:
    VkResult prepare(const PrivateCameraRecordingOwner& owner, std::span<const VkSubmitInfo> original) noexcept {
        m_submits.clear();m_masks.clear();
        try {
            for(size_t i{};i<original.size();++i) {
                const auto& s=original[i];
                if(!s.waitSemaphoreCount || !s.commandBufferCount) continue;
                if(!s.pCommandBuffers || !s.pWaitDstStageMask || !s.pWaitSemaphores)
                    return fail(VK_ERROR_INITIALIZATION_FAILED);
                const auto required=owner.submission_wait_stages({s.pCommandBuffers,s.commandBufferCount});
                if(!required) continue;
                bool change{};
                for(uint32_t w{};w<s.waitSemaphoreCount;++w)
                    change|=!(s.pWaitDstStageMask[w]&VK_PIPELINE_STAGE_ALL_COMMANDS_BIT) &&
                        (s.pWaitDstStageMask[w]&required)!=required;
                if(!change) continue;
                if(m_submits.empty()) {
                    m_submits.assign(original.begin(),original.end());m_masks.resize(original.size());
                }
                auto& masks=m_masks[i];
                masks.assign(s.pWaitDstStageMask,s.pWaitDstStageMask+s.waitSemaphoreCount);
                for(auto& mask:masks) if(!(mask&VK_PIPELINE_STAGE_ALL_COMMANDS_BIT)) mask|=required;
                m_submits[i].pWaitDstStageMask=masks.data();
            }
            return VK_SUCCESS;
        } catch(...) {return fail(VK_ERROR_OUT_OF_HOST_MEMORY);}
    }
    const VkSubmitInfo* data(const VkSubmitInfo* original) const {
        return m_submits.empty() ? original : m_submits.data();
    }
    PrivateCameraSubmit()=default;
    PrivateCameraSubmit(const PrivateCameraSubmit&)=delete;
    PrivateCameraSubmit& operator=(const PrivateCameraSubmit&)=delete;
private:
    VkResult fail(VkResult result) {m_submits.clear();m_masks.clear();return result;}
    std::vector<VkSubmitInfo> m_submits;
    std::vector<std::vector<VkPipelineStageFlags>> m_masks;
};

} // namespace detroitvr
