#pragma once
#include "common/StockDepthGuard.hpp"
#include <vulkan/vulkan_core.h>

namespace detroitvr::atlas {
// Called outside the render pass, on its graphics queue, for a stored
// D32_SFLOAT_S8_UINT attachment. The caller owns the aligned host slot.
inline void record_depth_copy(VkCommandBuffer cb,VkImage image,VkExtent2D tile,
                              VkBuffer stream,VkDeviceSize base,
                              PFN_vkCmdPipelineBarrier barrier,PFN_vkCmdCopyImageToBuffer copy) noexcept {
    // The attachment remains GENERAL. Order the tiny reads after store and
    // before any subsequent reuse. No device wait, no extra queue submit.
    VkImageMemoryBarrier read{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    // An implicit final-layout transition can be the last writer, after
    // the depth tests. Cover that write too, scoped to this subresource.
    read.srcAccessMask=VK_ACCESS_MEMORY_WRITE_BIT;
    read.dstAccessMask=VK_ACCESS_TRANSFER_READ_BIT;
    read.oldLayout=read.newLayout=VK_IMAGE_LAYOUT_GENERAL;
    read.srcQueueFamilyIndex=read.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
    read.image=image;
    read.subresourceRange={VK_IMAGE_ASPECT_DEPTH_BIT|VK_IMAGE_ASPECT_STENCIL_BIT,0,1,0,1};
    barrier(cb,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT,0,0,nullptr,0,nullptr,1,&read);
    std::array<VkBufferImageCopy,DepthGuard::patches> rect{};
    for(unsigned n=0;n<rect.size();++n) {
        auto& r=rect[n];
        r.bufferOffset=base+n*DepthGuard::patch*DepthGuard::patch*sizeof(float);
        r.imageSubresource={VK_IMAGE_ASPECT_DEPTH_BIT,0,0,1};
        r.imageOffset={int32_t((n/DepthGuard::perEye)*tile.width+tile.width*(1+n%3)/4)-int32_t(DepthGuard::patch/2),
                       int32_t(tile.height*DepthGuard::eighths[(n%DepthGuard::perEye)/3]/8)-int32_t(DepthGuard::patch/2),0};
        r.imageExtent={DepthGuard::patch,DepthGuard::patch,1};
    }
    copy(cb,image,VK_IMAGE_LAYOUT_GENERAL,stream,uint32_t(rect.size()),rect.data());
    VkBufferMemoryBarrier host{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
    host.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;host.dstAccessMask=VK_ACCESS_HOST_READ_BIT;
    host.srcQueueFamilyIndex=host.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
    host.buffer=stream;host.offset=base;host.size=DepthGuard::count*sizeof(float);
    barrier(cb,VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_ALL_COMMANDS_BIT|VK_PIPELINE_STAGE_HOST_BIT,0,0,nullptr,1,&host,0,nullptr);
}
} // namespace detroitvr::atlas
