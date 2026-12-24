#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <string_view>
#include <vulkan/vulkan.h>
#include "PrivateCommandForward.hpp"

namespace detroitvr {

// An application calling the loader export normally reaches its first
// device layer through a trampoline. Fold that hop only if this exact
// device resolves to us, never through an overlay or another layer.
inline bool stock_sample_chain_starts_here(PFN_vkUpdateDescriptorSets imported,
    PFN_vkUpdateDescriptorSets exported,PFN_vkUpdateDescriptorSets device_entry,
    PFN_vkUpdateDescriptorSets ours,PFN_vkUpdateDescriptorSets next) noexcept {
    return imported && imported==exported && ours && device_entry==ours &&
        next && next!=ours && next!=exported;
}

template<class Fn>
class VulkanNextProcCache {
public:
    template<class Resolve>
    Fn find(VkDevice device, uint64_t generation, std::string_view name, Resolve resolve) {
        if (m_function && m_device == device && m_generation == generation &&
            name == std::string_view(m_name.data(), m_name_length)) return m_function;
        const auto fn = resolve();
        if (fn && device && name.size() <= m_name.size()) {
            m_device = device;
            m_generation = generation;
            std::copy(name.begin(), name.end(), m_name.begin());
            m_name_length = name.size();
            m_function = fn;
        }
        return fn;
    }
private:
    VkDevice m_device{};
    uint64_t m_generation{};
    std::array<char, 80> m_name{};
    size_t m_name_length{};
    Fn m_function{};
};

// A device handed to us by an upper Vulkan layer is already inside the
// loader chain. The game's imported loader functions are not valid callees.
class VulkanDeviceChain {
public:
    VulkanDeviceChain() noexcept : previous(inside) {inside=true;}
    ~VulkanDeviceChain() {inside=previous;}
    VulkanDeviceChain(const VulkanDeviceChain&)=delete;
    static bool active() noexcept {return inside;}
private:
    bool previous;
    inline static thread_local bool inside{};
};

template<auto Command> struct VulkanDeviceEntry;
template<class Result,class... Args,Result (VKAPI_PTR *Command)(Args...)>
struct VulkanDeviceEntry<Command> {
    static VKAPI_ATTR Result VKAPI_CALL call(Args... args) {
        VulkanDeviceChain chain;
        if constexpr((std::is_void_v<Result> || std::is_same_v<Result,VkResult>) && sizeof...(Args)>0) {
            using Route=PrivateCommandForward<Command>;
            // The outer recorder has already resolved this device's lower
            // entry. Only fold our own second wrapper for the identical draw.
            // Changed/repeated calls must still take the rejection path.
            if constexpr(std::is_same_v<std::tuple_element_t<0,typename Route::Args>,VkCommandBuffer> ||
                         std::is_same_v<decltype(Command),PFN_vkUpdateDescriptorSets>) {
                if(auto* call=Route::active;call && call->resolved_next && !call->seen &&
                    call->args==typename Route::Args{args...}) {
                    call->seen=true;
                    if constexpr(std::is_void_v<Result>) return call->resolved_next(args...);
                    else return call->result=call->resolved_next(args...);
                }
            }
        }
        return Command(args...);
    }
};
}
