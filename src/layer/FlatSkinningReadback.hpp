#pragma once

#include "engine/FlatSkinningGpu.hpp"
#include "engine/PrivateCameraResources.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <filesystem>

namespace detroitvr {

// All entry points (except active) are called with the recorder lock held.
class FlatSkinningReadback {
public:
    void initialize(VkDevice device, PFN_vkGetDeviceProcAddr get, const VkPhysicalDeviceMemoryProperties& memory,
        const VkDeviceCreateInfo& create,PrivateCameraResources& resources) noexcept;
    bool active() const noexcept {return m_active.load(std::memory_order_relaxed);}
    bool only(VkDevice device) const noexcept {
        return device && m_only_device.load(std::memory_order_acquire)==device;
    }
    bool forward_unrelated(VkDevice device,uint32_t writes,const VkWriteDescriptorSet* write,
        uint32_t copies,const VkCopyDescriptorSet* copy) const noexcept;
    void present() noexcept;
    bool want_copy() const noexcept;
    void record(PrivateCameraResources& resources,VkCommandBuffer command) noexcept;
    void submitted(PrivateCameraResources& resources,VkQueue queue,std::span<const VkSubmitInfo> submits,
        VkResult result,uint64_t sequence) noexcept;
    void shutdown() noexcept;

private:
    struct Slot {
        VkBuffer buffer{};VkDeviceMemory memory{};VkFence fence{};
        uint64_t sequence{};
        bool issued{},fenced{};
        std::optional<PrivateCameraResources::SkinningReadbackSource> source;
        std::optional<std::bitset<1000>> descriptors;
        flat_skinning::Copy copy;
    };
    bool allocate(Slot& slot) noexcept;
    void release(Slot& slot) noexcept;
    void poll() noexcept;
    void report(const Slot& slot,const char* status,const PrivateSkinningReach::Result* reach=nullptr,
        std::span<const std::byte> bytes={}) noexcept;
    std::atomic_bool m_active{};
    std::atomic<VkDevice> m_only_device{};
    const PrivateCameraResources* m_resources{};
    std::filesystem::path m_arm,m_output;
    std::chrono::steady_clock::time_point m_next_check{},m_next_copy{};
    bool m_armed{};
    size_t m_used{};
    std::array<Slot,4> m_slots{};
    VkDevice m_device{};
    VkPhysicalDeviceMemoryProperties m_memory{};
    PrivateCameraGpuDispatch m_api;
    PFN_vkCmdPipelineBarrier m_barrier{};
    PFN_vkCmdCopyBuffer m_copy{};
    PFN_vkDeviceWaitIdle m_device_idle{};
};
}
