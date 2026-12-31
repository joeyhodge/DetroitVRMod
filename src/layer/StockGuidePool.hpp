#pragma once
#include "common/StockReconstruction.hpp"
#include <array>
#include <chrono>

namespace detroitvr::atlas {
// Depth and motion snapshots are made on the device after the pass, not
// pulled through the CPU. Eight planes permit four independent recordings.
struct GuidePool {
    using Clock=std::chrono::steady_clock;
    struct Entry {
        std::shared_ptr<reconstruction::Plane> plane;
        VkDeviceMemory memory{};
        VkDeviceSize allocation{};
    };
    std::array<Entry,reconstruction::plane_count> entries{};
    VkPhysicalDeviceMemoryProperties props{};
    Clock::time_point retry{};
    static constexpr VkDeviceSize budget=128ull<<20;
    template<class Api> void free(const Api& a,VkDevice device,Entry& e) noexcept {
        if(e.plane && e.plane->buffer) a.DestroyBuffer(device,e.plane->buffer,nullptr);
        if(e.memory) a.FreeMemory(device,e.memory,nullptr);
        e={};
    }
    template<class Api> reconstruction::Pin acquire(const Api& a,VkDevice device,VkDeviceSize bytes,VkExtent2D trial={}) {
        if(!reconstruction::guide_size(bytes,trial) || Clock::now()<retry) return {};
        Entry* idle{};
        VkDeviceSize used{};
        for(auto& e:entries) {
            used+=e.allocation;
            if(e.plane.use_count()>1) continue;
            if(e.plane && e.plane->bytes==bytes) {
                return e.plane;
            }
            if(!idle || !e.plane) idle=&e;
        }
        if(!idle) return {};
        auto& e=*idle;
        used-=e.allocation;
        if(bytes>budget-used) return {};
        free(a,device,e);
        auto p=std::make_shared<reconstruction::Plane>();
        auto fail=[&]() -> reconstruction::Pin {
            free(a,device,e);
            retry=Clock::now()+std::chrono::seconds(2);
            return {};
        };
        VkBufferCreateInfo ci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        ci.size=bytes;ci.usage=VK_BUFFER_USAGE_TRANSFER_SRC_BIT|VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        if(a.CreateBuffer(device,&ci,nullptr,&p->buffer)!=VK_SUCCESS) return fail();
        p->bytes=bytes;
        e.plane=p;
        VkMemoryRequirements req{};
        a.GetBufferMemoryRequirements(device,p->buffer,&req);
        if(!req.size || req.size>budget-used) {free(a,device,e);return {};}
        for(uint32_t n=0;n<props.memoryTypeCount;n++) {
            auto flags=props.memoryTypes[n].propertyFlags;
            if(!(req.memoryTypeBits&(1u<<n)) || !(flags&VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) ||
               (flags&(VK_MEMORY_PROPERTY_PROTECTED_BIT|VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT))) continue;
            VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,nullptr,req.size,n};
            VkDeviceMemory mem{};
            if(a.AllocateMemory(device,&ai,nullptr,&mem)!=VK_SUCCESS) return fail();
            e.memory=mem;e.allocation=req.size;
            if(a.BindBufferMemory(device,p->buffer,mem,0)!=VK_SUCCESS) return fail();
            return p;
        }
        return fail();
    }
    template<class Api> static void snapshot(const Api& api,VkCommandBuffer cb,VkImage image,
                       VkExtent2D size,VkBuffer out,bool depth) noexcept {
        VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        b.srcAccessMask=VK_ACCESS_MEMORY_WRITE_BIT;b.dstAccessMask=VK_ACCESS_TRANSFER_READ_BIT;
        // The raw depth copy has no stencil. Restore Detroit's exact layout
        // before it transitions this image to a velocity shader input.
        b.oldLayout=depth ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_GENERAL;
        b.newLayout=depth ? VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL : VK_IMAGE_LAYOUT_GENERAL;
        b.srcQueueFamilyIndex=b.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
        b.image=image;
        b.subresourceRange={VkImageAspectFlags(depth ? VK_IMAGE_ASPECT_DEPTH_BIT:VK_IMAGE_ASPECT_COLOR_BIT),0,1,0,1};
        api.CmdPipelineBarrier(cb,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,
                               0,0,nullptr,0,nullptr,1,&b);
        VkBufferImageCopy region{};
        region.imageSubresource={VkImageAspectFlags(depth ? VK_IMAGE_ASPECT_DEPTH_BIT:VK_IMAGE_ASPECT_COLOR_BIT),0,0,1};
        region.imageExtent={size.width,size.height,1};
        api.CmdCopyImageToBuffer(cb,image,b.newLayout,out,1,&region);
        // Order the next game write and make the plane visible to a later
        // transfer on this exact queue. No implicit cross-queue dependency.
        VkBufferMemoryBarrier copy{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
        copy.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;copy.dstAccessMask=VK_ACCESS_TRANSFER_READ_BIT;
        copy.srcQueueFamilyIndex=copy.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
        copy.buffer=out;copy.size=VK_WHOLE_SIZE;
        std::swap(b.oldLayout,b.newLayout);
        b.srcAccessMask=VK_ACCESS_TRANSFER_READ_BIT;
        b.dstAccessMask=VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT;
        api.CmdPipelineBarrier(cb,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                               0,0,nullptr,1,&copy,1,&b);
    }
};
} // namespace detroitvr::atlas
