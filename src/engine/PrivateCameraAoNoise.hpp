#pragma once

#include "PrivateCameraResources.hpp"

namespace detroitvr::PrivateCameraAoNoise {

// Narrow operand contract, not a general texture-upload recognizer.
inline bool image(const PrivateCameraResources::ImageSlice& i) {
    const auto& r=i.subresource;
    constexpr auto usage=VK_IMAGE_USAGE_TRANSFER_DST_BIT|VK_IMAGE_USAGE_SAMPLED_BIT;
    constexpr auto allowed=usage|VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    return i.image && i.image_generation && i.allocation && i.allocation_generation && i.memory_size &&
        !i.swapchain && i.extent.depth==1 && i.extent.height==i.extent.width && (i.extent.width==16 || i.extent.width==32) &&
        i.samples==VK_SAMPLE_COUNT_1_BIT && i.format==VK_FORMAT_R8_UNORM && i.storage_format==i.format &&
        r.aspectMask==VK_IMAGE_ASPECT_COLOR_BIT && !r.baseMipLevel && !r.baseArrayLayer && r.layerCount==1 &&
        (i.usage&usage)==usage && !(i.usage&~allowed);
}

struct Upload {
    size_t mip0{};
    VkDeviceSize offset{}, bytes{};
};

inline std::optional<Upload> upload(const PrivateCameraResources::ImageMutation& event) {
    using R=PrivateCameraResources;
    if(event.kind!=R::ImageMutation::Kind::BufferUpload || !event.resources_complete || !event.source ||
        event.regions.empty() || event.regions.size()>5 || event.regions.size()!=event.images.size() ||
        (event.layout!=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL && event.layout!=VK_IMAGE_LAYOUT_GENERAL)) return {};
    std::optional<Upload> result;
    for(size_t n{};n<event.regions.size();++n) {
        const auto& r=event.regions[n];
        const auto& sub=r.imageSubresource;
        const auto& i=event.images[n];
        if(i.image!=event.destination || !i.allocation || i.allocation==event.source->allocation ||
            sub.mipLevel!=i.subresource.baseMipLevel || sub.mipLevel>4 || sub.aspectMask!=VK_IMAGE_ASPECT_COLOR_BIT ||
            sub.baseArrayLayer || sub.layerCount!=1 || i.subresource.levelCount!=1 ||
            i.subresource.aspectMask!=sub.aspectMask || i.subresource.baseArrayLayer || i.subresource.layerCount!=1) return {};
        if(sub.mipLevel) continue;
        if(result || !image(i) || r.imageOffset.x || r.imageOffset.y || r.imageOffset.z ||
            r.imageExtent.width!=i.extent.width || r.imageExtent.height!=i.extent.height || r.imageExtent.depth!=1 ||
            (r.bufferRowLength && r.bufferRowLength!=r.imageExtent.width) ||
            (r.bufferImageHeight && r.bufferImageHeight!=r.imageExtent.height)) return {};
        const VkDeviceSize bytes=VkDeviceSize(i.extent.width)*i.extent.height;
        if(event.source->offset || r.bufferOffset>event.source->size || bytes>event.source->size-r.bufferOffset) return {};
        result=Upload{n,r.bufferOffset,bytes};
    }
    return result;
}

} // namespace detroitvr::PrivateCameraAoNoise
