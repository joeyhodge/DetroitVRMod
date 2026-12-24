#pragma once

#include "engine/PrivateSkinningReach.hpp"
#include <vulkan/vulkan.h>

#include <cstring>
#include <span>

namespace detroitvr::flat_skinning {
inline constexpr VkDeviceSize max_rows=4096*sizeof(PrivateSkinningReach::Row);
inline constexpr VkDeviceSize max_groups=PrivateSkinningReach::max_dispatch_groups*sizeof(PrivateSkinningReach::Group);
inline constexpr VkDeviceSize capacity=max_rows+max_groups;

struct Slice {VkBuffer buffer{}; VkDeviceSize offset{},size{};};
struct Copy {
    Slice rows,groups;
    uint32_t count{};

    bool valid() const noexcept {
        return rows.buffer && groups.buffer && rows.size>=sizeof(PrivateSkinningReach::Row) &&
            rows.size<=max_rows && !(rows.size%sizeof(PrivateSkinningReach::Row)) &&
            count && count<=PrivateSkinningReach::max_dispatch_groups &&
            groups.size<=max_groups && groups.size==count*sizeof(PrivateSkinningReach::Group) &&
            !(rows.offset%4) && !(groups.offset%4) && rows.offset<=UINT64_MAX-rows.size && groups.offset<=UINT64_MAX-groups.size;
    }

    bool record(VkCommandBuffer cb,VkBuffer staging,PFN_vkCmdPipelineBarrier barrier,PFN_vkCmdCopyBuffer copy) const noexcept {
        if(!valid() || !cb || !staging || staging==rows.buffer || staging==groups.buffer || !barrier || !copy) return false;
        // Share the compute consumer's earlier producer/wait dependencies.
        // The global access scope also covers writes through buffer aliases.
        VkMemoryBarrier read{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        read.srcAccessMask=VK_ACCESS_MEMORY_WRITE_BIT;
        read.dstAccessMask=VK_ACCESS_TRANSFER_READ_BIT;
        barrier(cb,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,1,&read,0,nullptr,0,nullptr);
        const VkBufferCopy row_copy{rows.offset,0,rows.size},group_copy{groups.offset,max_rows,groups.size};
        copy(cb,rows.buffer,staging,1,&row_copy);
        copy(cb,groups.buffer,staging,1,&group_copy);
        VkBufferMemoryBarrier host{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
        host.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;
        host.dstAccessMask=VK_ACCESS_HOST_READ_BIT;
        host.srcQueueFamilyIndex=host.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
        host.buffer=staging;host.size=capacity;
        // Also order all later device work after the copy's reads, so it
        // cannot overwrite either source while the snapshot is being taken.
        barrier(cb,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT|VK_PIPELINE_STAGE_HOST_BIT,
            0,0,nullptr,1,&host,0,nullptr);
        return true;
    }

    std::optional<PrivateSkinningReach::Result> decode(std::span<const std::byte> staging) const {
        if(!valid() || staging.size()<capacity) return {};
        const auto load=[&](VkDeviceSize base,VkDeviceSize extent,uint32_t index,auto& out) {
            const auto offset=VkDeviceSize(index)*sizeof(out);
            if(offset>extent || sizeof(out)>extent-offset) return false;
            std::memcpy(out.data(),staging.data()+base+offset,sizeof(out));
            return true;
        };
        return PrivateSkinningReach::inspect(count,[&](auto i,auto& out){return load(max_rows,groups.size,i,out);},
            [&](auto i,auto& out){return load(0,rows.size,i,out);});
    }
};
}
