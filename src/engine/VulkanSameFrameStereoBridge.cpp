#include "engine/VulkanSameFrameStereoBridge.hpp"

#include "common/Log.hpp"

#include <algorithm>
#include <optional>
#include <sstream>

namespace detroitvr {
namespace {

constexpr std::size_t kMaxFrameBatches = 128;
constexpr std::size_t kMaxFrameCommandBuffers = 2048;

} // namespace

VkCommandBufferBeginInfo VulkanSameFrameStereoBridge::replay_safe_begin_info(
    bool enabled,
    const VkCommandBufferBeginInfo& begin_info) {
    auto adjusted = begin_info;
    if (enabled) {
        adjusted.flags &= ~VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        adjusted.flags |= VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT;
    }
    return adjusted;
}

void VulkanSameFrameStereoBridge::on_begin_command_buffer(
    bool enabled,
    VkCommandBuffer command_buffer,
    VkResult result) {
    if (command_buffer == VK_NULL_HANDLE) {
        return;
    }

    std::scoped_lock lock{m_mutex};
    if (enabled && result == VK_SUCCESS) {
        m_replay_safe_command_buffers.insert(command_buffer);
    } else {
        // A handle re-recorded while the option is disabled must not inherit
        // replay-safe status from an older command-buffer generation.
        m_replay_safe_command_buffers.erase(command_buffer);
    }
}

void VulkanSameFrameStereoBridge::record_submit(
    bool enabled,
    VkQueue queue,
    PFN_vkQueueSubmit submit,
    PFN_vkQueueWaitIdle wait_idle,
    uint32_t submit_count,
    const VkSubmitInfo* submits,
    VkResult result,
    bool contains_world_camera) {
    if (!enabled) {
        return;
    }

    std::scoped_lock lock{m_mutex};
    if (m_blocked || result != VK_SUCCESS || queue == VK_NULL_HANDLE ||
        submit == nullptr || wait_idle == nullptr || submit_count == 0 ||
        submits == nullptr) {
        if (result != VK_SUCCESS) {
            block_locked("original queue submission failed");
        }
        return;
    }

    // Nothing before Detroit's verified world-camera submission needs to be
    // rendered again. Ignoring bootstrap, upload, and shadow submissions here
    // also prevents the pre-world stream from exhausting guarded retention.
    if (!m_world_anchor_seen) {
        if (!contains_world_camera) {
            return;
        }
        m_world_anchor_seen = true;
        m_batches.clear();
    }

    std::size_t total_command_buffers{};
    for (const auto& batch : m_batches) {
        total_command_buffers += batch.command_buffers.size();
    }
    for (uint32_t index{}; index < submit_count; ++index) {
        const auto& source = submits[index];
        if (source.sType != VK_STRUCTURE_TYPE_SUBMIT_INFO ||
            source.pNext != nullptr) {
            block_locked("submit pNext chain is not replay-safe");
            return;
        }
        if (source.commandBufferCount == 0) {
            continue;
        }
        if (source.pCommandBuffers == nullptr ||
            m_batches.size() >= kMaxFrameBatches ||
            source.commandBufferCount >
                kMaxFrameCommandBuffers - total_command_buffers) {
            block_locked("frame command stream exceeded guarded limits");
            return;
        }
        for (uint32_t command_index{}; command_index < source.commandBufferCount;
             ++command_index) {
            if (!m_replay_safe_command_buffers.contains(
                    source.pCommandBuffers[command_index])) {
                block_locked(
                    "submitted command buffer was not recorded with replay-safe usage flags");
                return;
            }
        }

        Batch batch{};
        batch.queue = queue;
        batch.submit = submit;
        batch.wait_idle = wait_idle;
        batch.command_buffers.assign(
            source.pCommandBuffers,
            source.pCommandBuffers + source.commandBufferCount);
        if (source.waitSemaphoreCount != 0) {
            if (source.pWaitSemaphores == nullptr ||
                source.pWaitDstStageMask == nullptr) {
                block_locked("submit wait semaphore metadata is incomplete");
                return;
            }
            batch.wait_semaphores.assign(
                source.pWaitSemaphores,
                source.pWaitSemaphores + source.waitSemaphoreCount);
        }
        if (source.signalSemaphoreCount != 0) {
            if (source.pSignalSemaphores == nullptr) {
                block_locked("submit signal semaphore metadata is incomplete");
                return;
            }
            batch.signal_semaphores.assign(
                source.pSignalSemaphores,
                source.pSignalSemaphores + source.signalSemaphoreCount);
        }
        batch.contains_world_camera = contains_world_camera;
        total_command_buffers += batch.command_buffers.size();
        m_batches.push_back(std::move(batch));
    }

    if (!m_batches.empty() && !m_logged_ready) {
        log::write(
            log::Level::Info,
            "Detroit same-frame stereo is retaining replay-safe Vulkan command submissions; game semaphores and fences will not be reused");
        m_logged_ready = true;
    }
}

bool VulkanSameFrameStereoBridge::replay(VkQueue present_queue) {
    std::scoped_lock lock{m_mutex};
    if (m_blocked || m_batches.empty() || present_queue == VK_NULL_HANDLE) {
        return false;
    }

    std::optional<std::size_t> world_anchor{};
    for (std::size_t index{}; index < m_batches.size(); ++index) {
        const auto& batch = m_batches[index];
        if (batch.queue == present_queue && batch.contains_world_camera) {
            world_anchor = index;
            break;
        }
    }
    if (!world_anchor.has_value()) {
        block_locked(
            "present queue did not submit the verified world-camera command graph");
        return false;
    }

    const auto wait_idle = m_batches[*world_anchor].wait_idle;
    std::size_t replayed_batches{};
    for (std::size_t index = *world_anchor; index < m_batches.size(); ++index) {
        const auto& batch = m_batches[index];
        // The first-eye frame and capture have completed, so auxiliary queue
        // products are already available. Replaying their consumed binary
        // semaphores would be invalid; the graphics suffix safely reuses them.
        if (batch.queue != present_queue) {
            continue;
        }
        if (batch.queue == VK_NULL_HANDLE || batch.submit == nullptr ||
            batch.wait_idle != wait_idle || batch.command_buffers.empty()) {
            block_locked("recorded batch lost required replay state");
            return false;
        }

        VkSubmitInfo replay{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        replay.commandBufferCount =
            static_cast<uint32_t>(batch.command_buffers.size());
        replay.pCommandBuffers = batch.command_buffers.data();
        const auto submit_result =
            batch.submit(batch.queue, 1, &replay, VK_NULL_HANDLE);
        if (submit_result != VK_SUCCESS) {
            block_locked("serialized right-eye command replay failed");
            return false;
        }
        ++replayed_batches;
    }
    if (wait_idle == nullptr || wait_idle(present_queue) != VK_SUCCESS) {
        block_locked("right-eye replay did not complete on Detroit's graphics queue");
        return false;
    }

    if (!m_logged_replayed) {
        std::ostringstream stream;
        stream << "Detroit same-frame stereo replayed " << replayed_batches
               << " present-queue batches from the verified world-camera "
                  "submission for the second eye";
        log::write(log::Level::Info, stream.str());
        m_logged_replayed = true;
    }
    return true;
}

void VulkanSameFrameStereoBridge::finish_frame() {
    std::scoped_lock lock{m_mutex};
    m_batches.clear();
    m_blocked = false;
    m_world_anchor_seen = false;
}

void VulkanSameFrameStereoBridge::reset() {
    std::scoped_lock lock{m_mutex};
    m_batches.clear();
    m_replay_safe_command_buffers.clear();
    m_blocked = false;
    m_world_anchor_seen = false;
    m_logged_ready = false;
    m_logged_blocked = false;
    m_logged_replayed = false;
    m_last_block_reason.clear();
}

void VulkanSameFrameStereoBridge::block_locked(const char* reason) {
    m_blocked = true;
    m_batches.clear();
    const std::string current_reason =
        reason != nullptr ? reason : "unknown guarded replay failure";
    if (!m_logged_blocked || m_last_block_reason != current_reason) {
        std::ostringstream stream;
        stream << "Detroit same-frame stereo fell back to mono for this frame: "
               << current_reason;
        log::write(log::Level::Warning, stream.str());
        m_logged_blocked = true;
        m_last_block_reason = current_reason;
    }
}

} // namespace detroitvr
