#pragma once

#include <vulkan/vulkan.h>

namespace detroitvr {

struct StockTextureBlock {
    uint32_t texels{}, bytes{};
};

// The layouts seen in Detroit's sampled 2D texture stream.
constexpr StockTextureBlock stock_texture_block(VkFormat format) noexcept {
    switch (format) {
    case VK_FORMAT_BC1_RGB_UNORM_BLOCK:
    case VK_FORMAT_BC1_RGB_SRGB_BLOCK:
    case VK_FORMAT_BC4_UNORM_BLOCK: return {4, 8};
    case VK_FORMAT_BC3_UNORM_BLOCK:
    case VK_FORMAT_BC3_SRGB_BLOCK:
    case VK_FORMAT_BC5_UNORM_BLOCK: return {4, 16};
    case VK_FORMAT_R8_UNORM:
    case VK_FORMAT_R8_SRGB: return {1, 1};
    default: return {};
    }
}

inline bool stock_texture_upload_fits(VkFormat format, const VkBufferImageCopy& region,
    VkExtent3D extent, VkDeviceSize source_size) noexcept {
    const auto [texels, bytes] = stock_texture_block(format);
    if (!bytes || !extent.width || !extent.height || extent.depth != 1 || region.bufferOffset % bytes ||
        (region.bufferRowLength && (region.bufferRowLength < extent.width || region.bufferRowLength % texels)) ||
        (region.bufferImageHeight && (region.bufferImageHeight < extent.height || region.bufferImageHeight % texels))) return false;

    const auto blocks = [texels](uint32_t n) { return (VkDeviceSize(n) + texels - 1) / texels; };
    const auto rows = blocks(extent.height);
    const auto stride = blocks(region.bufferRowLength ? region.bufferRowLength : extent.width) * bytes;
    const auto tail = blocks(extent.width) * bytes;
    if (region.bufferOffset > source_size || tail > source_size - region.bufferOffset) return false;
    return rows - 1 <= (source_size - region.bufferOffset - tail) / stride;
}

} // namespace detroitvr
