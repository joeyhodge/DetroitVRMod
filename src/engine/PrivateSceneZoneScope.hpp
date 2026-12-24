#pragma once

#include "PrivateCameraResources.hpp"

#include <algorithm>

namespace detroitvr::PrivateSceneZoneScope {
using R=PrivateCameraResources;

inline bool scene_zone_format(const R::ImageSlice& i) {
    constexpr auto role=VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|VK_IMAGE_USAGE_STORAGE_BIT|VK_IMAGE_USAGE_SAMPLED_BIT;
    return i.format==VK_FORMAT_R8_UNORM && i.storage_format==i.format && (i.usage&role)==role;
}

inline bool full_area(const R::RenderPassScope& s,const R::ImageSlice& i) {
    return !s.area.offset.x && !s.area.offset.y && s.area.extent.width==i.extent.width && s.area.extent.height==i.extent.height;
}

inline bool overlap(const R::ImageSlice& a,const R::ImageSlice& b) {
    if(a.image==b.image) return true;
    if(!a.allocation || a.allocation!=b.allocation || a.allocation_generation!=b.allocation_generation) return false;
    return a.memory_offset>=b.memory_offset ? a.memory_offset-b.memory_offset<b.memory_size : b.memory_offset-a.memory_offset<a.memory_size;
}

template<size_t N>
bool retained_scope(const R::RenderPassScope& scope,const VkFormat (&formats)[N],bool ordered_colors) {
    constexpr auto both=VK_IMAGE_ASPECT_DEPTH_BIT|VK_IMAGE_ASPECT_STENCIL_BIT;
    if(!scope.single_subpass || scope.subpass || scope.attachments.size()!=N) return false;
    uint32_t seen{};
    for(const auto& a:scope.attachments) {
        const bool depth=a.index==N-1;
        const auto& i=a.image;const auto& d=a.description;
        if(a.index>=N || (seen&(1u<<a.index)) || a.roles!=(depth ? R::DepthStencil : R::Color) ||
            (!depth && (a.color_slot>=N-1 || (ordered_colors && a.color_slot!=a.index))) ||
            i.format!=formats[a.index] || i.storage_format!=i.format || d.format!=i.format ||
            i.swapchain || !i.allocation || !i.allocation_generation || !i.memory_size || i.extent.depth!=1 ||
            i.samples!=VK_SAMPLE_COUNT_1_BIT || i.subresource.baseMipLevel || i.subresource.levelCount!=1 ||
            i.subresource.baseArrayLayer || i.subresource.layerCount!=1 ||
            i.subresource.aspectMask!=(depth ? both : VK_IMAGE_ASPECT_COLOR_BIT) ||
            d.flags || d.loadOp!=VK_ATTACHMENT_LOAD_OP_LOAD || d.storeOp!=VK_ATTACHMENT_STORE_OP_STORE ||
            (depth && (d.stencilLoadOp!=VK_ATTACHMENT_LOAD_OP_LOAD || d.stencilStoreOp!=VK_ATTACHMENT_STORE_OP_STORE)) ||
            a.layout==VK_IMAGE_LAYOUT_UNDEFINED || a.layout!=d.initialLayout || a.layout!=d.finalLayout || !full_area(scope,i) ||
            std::any_of(scope.attachments.begin(),scope.attachments.end(),[&](const auto& other) {
                return &other!=&a && (overlap(i,other.image) ||
                    (!depth && other.roles==R::Color && other.color_slot==a.color_slot));
            })) return false;
        seen|=1u<<a.index;
    }
    return true;
}

inline bool walking_load_scope(const R::RenderPassScope& scope) {
    constexpr VkFormat formats[]{VK_FORMAT_R16G16B16A16_SFLOAT,VK_FORMAT_R32_UINT,VK_FORMAT_B8G8R8A8_SRGB,
        VK_FORMAT_R8_UNORM,VK_FORMAT_R8_UNORM,VK_FORMAT_D32_SFLOAT_S8_UINT};
    return retained_scope(scope,formats,true);
}

inline std::optional<uint32_t> packed_attachment_index(const R::RenderPassScope& scope) {
    constexpr VkFormat world[]{VK_FORMAT_R16G16B16A16_SFLOAT,VK_FORMAT_R32_UINT,VK_FORMAT_B8G8R8A8_SRGB,
        VK_FORMAT_R8_UNORM,VK_FORMAT_R8G8_UNORM,VK_FORMAT_D32_SFLOAT_S8_UINT};
    constexpr VkFormat before[]{VK_FORMAT_R16G16B16A16_SFLOAT,VK_FORMAT_R32_UINT,VK_FORMAT_B8G8R8A8_SRGB,
        VK_FORMAT_R16G16B16A16_SFLOAT,VK_FORMAT_R8_UNORM,VK_FORMAT_R8G8_UNORM,VK_FORMAT_D32_SFLOAT_S8_UINT};
    constexpr VkFormat after[]{VK_FORMAT_R16G16_SFLOAT,VK_FORMAT_R8G8_UNORM,VK_FORMAT_D32_SFLOAT_S8_UINT};
    const auto exact=[&](uint32_t slot) {
        return std::any_of(scope.attachments.begin(),scope.attachments.end(),[&](const auto& a) {
            return a.index==slot && a.image.usage==PrivateCameraGpuBatch::scene_zone_mask_usage;
        });
    };
    if(retained_scope(scope,world,true) && exact(4)) return 4u;
    if(retained_scope(scope,before,false) && exact(5)) return 5u;
    if(retained_scope(scope,after,false) && exact(1)) return 1u;
    return {};
}

// This is only a topology candidate. In particular, some late passes use
// the same topology for a different image; correlate the actual image.
inline std::optional<uint32_t> attachment_index(const R::RenderPassScope& scope,bool walking) {
    if(walking) return 4u;
    constexpr VkFormat before_reflection[]{VK_FORMAT_R16G16B16A16_SFLOAT,VK_FORMAT_R32_UINT,VK_FORMAT_B8G8R8A8_SRGB,
        VK_FORMAT_R16G16B16A16_SFLOAT,VK_FORMAT_R8_UNORM,VK_FORMAT_R8_UNORM,VK_FORMAT_D32_SFLOAT_S8_UINT};
    constexpr VkFormat after_reflection[]{VK_FORMAT_R16G16_SFLOAT,VK_FORMAT_R8_UNORM,VK_FORMAT_D32_SFLOAT_S8_UINT};
    if(retained_scope(scope,before_reflection,false)) return 5u;
    if(retained_scope(scope,after_reflection,false)) return 1u;
    return {};
}
}
