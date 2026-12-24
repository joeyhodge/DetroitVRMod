#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <mutex>
#include <span>
#include <unordered_map>
#include <vulkan/vulkan.h>

namespace detroitvr {

// Observe the game's existing fences. This class never waits on the GPU.
class StockTextureUploadFences {
public:
    struct Receipt {
        VkFence fence{};
        VkQueue queue{};
        uint64_t payload{}, submit{};
        uint32_t family{VK_QUEUE_FAMILY_IGNORED};
        bool operator==(const Receipt&) const = default;
    };
    using Observations = std::array<Receipt,16>;
    using Snapshot = std::array<Receipt,8>;

    void begin_device(VkDevice device) noexcept {
        const std::lock_guard lock(m_mutex);
        m_fences.clear();
        m_epoch.store(next_epoch(),std::memory_order_release);
        m_device.store(device,std::memory_order_release);
    }
    void end_device(VkDevice device) noexcept {
        const std::lock_guard lock(m_mutex);
        if(!active(device)) return;
        m_device.store(VK_NULL_HANDLE,std::memory_order_release);
        m_fences.clear();
        m_epoch.store(next_epoch(),std::memory_order_release);
    }
    bool active(VkDevice device) const noexcept {
        return device && m_device.load(std::memory_order_acquire)==device;
    }

    void created(VkDevice device,VkFence fence,const VkFenceCreateInfo& info) noexcept try {
        if(!fence) return;
        const std::lock_guard lock(m_mutex);
        if(!active(device)) return;
        m_fences.erase(fence);
        if(!info.pNext && m_fences.size()<4096)
            m_fences.emplace(fence,State{next_epoch(),!(info.flags&VK_FENCE_CREATE_SIGNALED_BIT)});
    } catch(...) {} // An untracked fence cannot produce evidence.

    void forget(VkDevice device,VkFence fence) noexcept {
        if(!fence) return;
        const std::lock_guard lock(m_mutex);
        if(active(device)) m_fences.erase(fence);
    }
    void invalidate(VkDevice device) noexcept {
        const std::lock_guard lock(m_mutex);
        if(!active(device)) return;
        m_fences.clear();
        m_epoch.store(next_epoch(),std::memory_order_release);
    }
    void reset(VkDevice device,std::span<const VkFence> fences) noexcept {
        const std::lock_guard lock(m_mutex);
        if(!active(device)) return;
        for(const auto fence:fences)
            if(const auto it=m_fences.find(fence);it!=m_fences.end()) it->second={next_epoch(),true};
    }
    void submitted(VkDevice device,VkFence fence,VkQueue queue,uint32_t family,uint64_t submit) noexcept {
        if(!fence || !queue || family==VK_QUEUE_FAMILY_IGNORED || !submit) return;
        const std::lock_guard lock(m_mutex);
        if(!active(device)) return;
        if(const auto it=m_fences.find(fence);it!=m_fences.end()) {
            if(!it->second.unsignaled) {
                m_fences.erase(it);
                return;
            }
            it->second.unsignaled=false;
            it->second.receipt={fence,queue,it->second.payload,submit,family};
        }
    }

    // Capture the exact payload before calling down; a wait-for-any result
    // does not identify which of several fences signaled.
    size_t observe(VkDevice device,std::span<const VkFence> fences,VkBool32 wait_all,Observations& out) const noexcept {
        if(fences.size()>out.size() || (fences.size()>1 && wait_all!=VK_TRUE)) return 0;
        const std::lock_guard lock(m_mutex);
        if(!active(device)) return 0;
        size_t count{};
        for(const auto fence:fences)
            if(const auto it=m_fences.find(fence);it!=m_fences.end() && it->second.receipt.submit)
                out[count++]=it->second.receipt;
        return count;
    }
    void completed(VkDevice device,std::span<const Receipt> observed,VkResult result) noexcept {
        if(result!=VK_SUCCESS || observed.empty()) return;
        const std::lock_guard lock(m_mutex);
        if(!active(device)) return;
        const auto epoch=m_epoch.load(std::memory_order_relaxed);
        if(s_thread.epoch!=epoch) s_thread={epoch,{}};
        for(const auto& receipt:observed) {
            const auto it=m_fences.find(receipt.fence);
            if(it==m_fences.end() || it->second.receipt!=receipt) continue;
            auto& entries=s_thread.receipts;
            auto slot=std::ranges::find_if(entries,[&](const auto& x){return x.queue==receipt.queue;});
            if(slot==entries.end()) slot=std::ranges::find(entries,VkQueue{},&Receipt::queue);
            if(slot!=entries.end() && slot->submit<receipt.submit) *slot=receipt;
        }
    }
    Snapshot before_submit(VkDevice device) const noexcept {
        // A completion seen by a streaming worker is not evidence of host
        // ordering on the thread actually calling vkQueueSubmit.
        if(active(device) && s_thread.epoch==m_epoch.load(std::memory_order_acquire)) return s_thread.receipts;
        return {};
    }

private:
    struct State { uint64_t payload; bool unsignaled; Receipt receipt{}; };
    struct Thread { uint64_t epoch; Snapshot receipts; };
    static uint64_t next_epoch() noexcept {return s_epochs.fetch_add(1,std::memory_order_relaxed);}
    inline static std::atomic_uint64_t s_epochs{1};
    inline static thread_local Thread s_thread{};
    std::atomic<VkDevice> m_device{};
    std::atomic_uint64_t m_epoch{};
    mutable std::mutex m_mutex;
    std::unordered_map<VkFence,State> m_fences;
};

} // namespace detroitvr
