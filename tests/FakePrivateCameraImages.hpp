#pragma once

#include "FakePrivateCameraGpu.hpp"

namespace camera_gpu_test {
struct FakeImages {
    std::map<VkImage, VkImageCreateInfo> images;
    std::map<VkImageView, VkImageViewCreateInfo> views;
    std::map<VkDescriptorSet, std::map<std::pair<uint32_t, uint32_t>, VkDescriptorImageInfo>> descriptors;
    VkResult format_result{VK_SUCCESS}, create_result{VK_SUCCESS}, bind_result{VK_SUCCESS}, view_result{VK_SUCCESS};
    VkDeviceSize allocation_size{4096};
    uint32_t allocations{}, frees{};
} image_fake;

VKAPI_ATTR VkResult VKAPI_CALL image_formats(VkPhysicalDevice, VkFormat, VkImageType,
    VkImageTiling, VkImageUsageFlags, VkImageCreateFlags, VkImageFormatProperties* out) {
    *out={{4096,4096,1},1,1,VK_SAMPLE_COUNT_1_BIT,512ULL*1024*1024};
    return image_fake.format_result;
}
VKAPI_ATTR VkResult VKAPI_CALL create_image(VkDevice, const VkImageCreateInfo* info,
    const VkAllocationCallbacks*, VkImage* out) {
    if (image_fake.create_result!=VK_SUCCESS) return image_fake.create_result;
    require(info->initialLayout==VK_IMAGE_LAYOUT_UNDEFINED && info->mipLevels==1 &&
        info->arrayLayers==1 && info->sharingMode==VK_SHARING_MODE_EXCLUSIVE, "bounded uninitialized image");
    *out=handle<VkImage>(++fake.next);image_fake.images[*out]=*info;
    ++image_fake.allocations;return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL destroy_image(VkDevice, VkImage image, const VkAllocationCallbacks*) {
    require(image_fake.images.erase(image)==1,"image destroyed once");++image_fake.frees;
}
VKAPI_ATTR void VKAPI_CALL image_requirements(VkDevice, const VkImageMemoryRequirementsInfo2* info,
    VkMemoryRequirements2* out) {
    require(image_fake.images.contains(info->image),"requirements of owned image");
    out->memoryRequirements={image_fake.allocation_size,256,1};
    auto* dedicated=static_cast<VkMemoryDedicatedRequirements*>(out->pNext);
    require(dedicated && dedicated->sType==VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS,"dedicated query");
    dedicated->requiresDedicatedAllocation=VK_TRUE;
}
VKAPI_ATTR VkResult VKAPI_CALL allocate_images(VkDevice device, const VkMemoryAllocateInfo* info,
    const VkAllocationCallbacks* callbacks, VkDeviceMemory* out) {
    if (info->pNext) {
        const auto* only=static_cast<const VkMemoryDedicatedAllocateInfo*>(info->pNext);
        require(only->sType==VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO &&
            image_fake.images.contains(only->image) && !only->buffer,"required dedicated allocation");
    }
    return allocate(device,info,callbacks,out);
}
VKAPI_ATTR VkResult VKAPI_CALL bind_image(VkDevice, VkImage image, VkDeviceMemory memory, VkDeviceSize offset) {
    require(image_fake.images.contains(image) && fake.memories.contains(memory) && offset==0,"private image memory");
    return image_fake.bind_result;
}
VKAPI_ATTR VkResult VKAPI_CALL create_view(VkDevice, const VkImageViewCreateInfo* info,
    const VkAllocationCallbacks*, VkImageView* out) {
    if (image_fake.view_result!=VK_SUCCESS) return image_fake.view_result;
    require(image_fake.images.contains(info->image),"view of owned image");
    *out=handle<VkImageView>(++fake.next);image_fake.views[*out]=*info;return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL destroy_view(VkDevice, VkImageView view, const VkAllocationCallbacks*) {
    require(image_fake.views.erase(view)==1,"view destroyed once");
}
VKAPI_ATTR void VKAPI_CALL update_images(VkDevice device,uint32_t writes,const VkWriteDescriptorSet* write,
    uint32_t copies,const VkCopyDescriptorSet* copy) {
    for(uint32_t i=0;i<copies;++i) for(uint32_t e=0;e<copy[i].descriptorCount;++e) {
        const auto src=image_fake.descriptors.find(copy[i].srcSet);
        if(src==image_fake.descriptors.end()) continue;
        const auto value=src->second.find({copy[i].srcBinding,copy[i].srcArrayElement+e});
        if(value!=src->second.end())
            image_fake.descriptors[copy[i].dstSet][{copy[i].dstBinding,copy[i].dstArrayElement+e}]=value->second;
    }
    if(writes && write[0].pImageInfo) {
        require(!copies,"separate image override call");
        for(uint32_t i=0;i<writes;++i) {
            require(write[i].pImageInfo && !write[i].pBufferInfo,"image-only override");
            for(uint32_t e=0;e<write[i].descriptorCount;++e)
                image_fake.descriptors[write[i].dstSet][{write[i].dstBinding,write[i].dstArrayElement+e}]=write[i].pImageInfo[e];
        }
        fake.operations.push_back("redirect-images");
    } else update_sets(device,writes,write,copies,copy);
}
PrivateCameraGpuDispatch image_dispatch() {
    auto d=dispatch(true);d.physical_device=handle<VkPhysicalDevice>(2);
    d.memory_properties.memoryTypes[0].propertyFlags|=VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    d.image_format_properties=image_formats;d.create_image=create_image;d.destroy_image=destroy_image;
    d.image_requirements=image_requirements;d.bind_image=bind_image;
    d.create_image_view=create_view;d.destroy_image_view=destroy_view;
    d.allocate_memory=allocate_images;d.update_sets=update_images;return d;
}
void reset_images() { fake={};image_fake={}; }
}
