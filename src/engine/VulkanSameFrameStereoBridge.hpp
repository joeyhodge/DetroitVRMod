#pragma once

#include <vulkan/vulkan.h>

#include <mutex>
#include <string>
#include <unordered_set>
#include <vector>

namespace detroitvr {

// Detroit-only proof path for rendering the captured frame command stream a
// second time after the left-eye image has completed. It is inert unless the
// explicit same-frame option is enabled.
class VulkanSameFrameStereoBridge {
public:
    VkCommandBufferBeginInfo replay_safe_begin_info(
        bool enabled,
        const VkCommandBufferBeginInfo& begin_info);
    void on_begin_command_buffer(
        bool enabled,
        VkCommandBuffer command_buffer,
        VkResult result);
    void record_submit(
        bool enabled,
        VkQueue queue,
        PFN_vkQueueSubmit submit,
        PFN_vkQueueWaitIdle wait_idle,
        uint32_t submit_count,
        const VkSubmitInfo* submits,
        VkResult result,
        bool contains_world_camera);
    bool replay(VkQueue present_queue);
    void finish_frame();
    void reset();

private:
    struct Batch {
        VkQueue queue{};
        PFN_vkQueueSubmit submit{};
        PFN_vkQueueWaitIdle wait_idle{};
        std::vector<VkCommandBuffer> command_buffers{};
        std::vector<VkSemaphore> wait_semaphores{};
        std::vector<VkSemaphore> signal_semaphores{};
        bool contains_world_camera{};
    };

    void block_locked(const char* reason);

    std::mutex m_mutex{};
    std::vector<Batch> m_batches{};
    std::unordered_set<VkCommandBuffer> m_replay_safe_command_buffers{};
    bool m_blocked{};
    bool m_world_anchor_seen{};
    bool m_logged_ready{};
    bool m_logged_blocked{};
    bool m_logged_replayed{};
    std::string m_last_block_reason{};
};

} // namespace detroitvr
