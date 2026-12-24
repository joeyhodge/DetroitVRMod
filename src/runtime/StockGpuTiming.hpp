#pragma once

#include "common/StockProfile.hpp"
#include <vulkan/vulkan.h>

#include <array>
#include <optional>

namespace detroitvr::profile {
// Each pool follows one fenced command slot on one Vulkan device. Game
// and XR clocks have unrelated epochs: only plot within-device durations.
struct StockGpuTiming {
    VkQueryPool pool{};
    PFN_vkCmdResetQueryPool reset{};
    PFN_vkCmdWriteTimestamp write{};
    PFN_vkGetQueryPoolResults results{};
    PFN_vkDestroyQueryPool destroy{};
    uint64_t mask{};
    float period{};
    bool attempted{},recording{},pending{};

    void init(VkInstance instance,PFN_vkGetInstanceProcAddr gi,VkPhysicalDevice physical,uint32_t family,
        VkDevice device,PFN_vkGetDeviceProcAddr gd) noexcept {
        if(attempted || !gi || !gd || !instance || !physical || !device) return;
        attempted=true;
        const auto queues=reinterpret_cast<PFN_vkGetPhysicalDeviceQueueFamilyProperties>(
            gi(instance,"vkGetPhysicalDeviceQueueFamilyProperties"));
        const auto props=reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(gi(instance,"vkGetPhysicalDeviceProperties"));
        if(!queues || !props) return;
        std::array<VkQueueFamilyProperties,64> families{};
        uint32_t count=static_cast<uint32_t>(families.size());
        queues(physical,&count,families.data());
        if(family>=count) return;
        const auto bits=families[family].timestampValidBits;
        if(!bits || bits>64) return;
        mask=UINT64_MAX>>(64-bits);
        VkPhysicalDeviceProperties properties{};
        props(physical,&properties);
        period=properties.limits.timestampPeriod;
        const auto create=reinterpret_cast<PFN_vkCreateQueryPool>(gd(device,"vkCreateQueryPool"));
        destroy=reinterpret_cast<PFN_vkDestroyQueryPool>(gd(device,"vkDestroyQueryPool"));
        results=reinterpret_cast<PFN_vkGetQueryPoolResults>(gd(device,"vkGetQueryPoolResults"));
        reset=reinterpret_cast<PFN_vkCmdResetQueryPool>(gd(device,"vkCmdResetQueryPool"));
        write=reinterpret_cast<PFN_vkCmdWriteTimestamp>(gd(device,"vkCmdWriteTimestamp"));
        if(!create || !destroy || !results || !reset || !write || !(period>0.f)) return;
        VkQueryPoolCreateInfo info{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
        info.queryType=VK_QUERY_TYPE_TIMESTAMP;
        info.queryCount=2;
        if(create(device,&info,nullptr,&pool)!=VK_SUCCESS) pool={};
    }
    void begin(VkCommandBuffer command,bool enabled) noexcept {
        recording=enabled && pool && !pending;
        if(!recording) return;
        reset(command,pool,0,2);
        write(command,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,pool,0);
    }
    void end(VkCommandBuffer command) noexcept {
        if(!recording) return;
        write(command,VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,pool,1);
        recording=false;
        pending=true;
    }
    // Call only after this submission's existing fence signalled. No
    // query waits, extra submissions or queue idle, even on a lost sample.
    std::optional<double> collect(VkDevice device,bool game) noexcept {
        if(!pending) return {};
        pending=false;
        uint64_t ticks[2]{};
        if(results(device,pool,0,2,sizeof(ticks),ticks,sizeof(uint64_t),VK_QUERY_RESULT_64_BIT)!=VK_SUCCESS) return {};
        const double ms=double((ticks[1]-ticks[0])&mask)*period/1e6;
        if(game) DVR_PLOT("Game GPU copy interval (ms)",ms);
        else DVR_PLOT("XR GPU upload interval (ms)",ms);
        return ms;
    }
    void release(VkDevice device) noexcept {
        if(pool) destroy(device,pool,nullptr);
        *this={};
    }
};
} // namespace detroitvr::profile
