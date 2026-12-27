#pragma once

#include <vulkan/vulkan_core.h>
#include <algorithm>
#include <cmath>
#include <optional>

namespace detroitvr {

struct StockTextureQuality {
    unsigned preset{};
    float max_anisotropy{}, max_bias{};

    static bool eligible(const VkSamplerCreateInfo& s) noexcept {
        // Not a mesh LOD override. Exclude shadow, LUT, screen, explicit
        // streaming clamps and special conversion/reduction samplers.
        return s.sType==VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO && !s.pNext && !s.flags &&
            !s.compareEnable && !s.unnormalizedCoordinates &&
            s.minFilter==VK_FILTER_LINEAR && s.magFilter==VK_FILTER_LINEAR &&
            s.mipmapMode==VK_SAMPLER_MIPMAP_MODE_LINEAR &&
            s.addressModeU==VK_SAMPLER_ADDRESS_MODE_REPEAT &&
            s.addressModeV==VK_SAMPLER_ADDRESS_MODE_REPEAT &&
            s.addressModeW==VK_SAMPLER_ADDRESS_MODE_REPEAT &&
            s.minLod==0.f && s.maxLod>=6.f && s.mipLodBias==0.f;
    }

    std::optional<VkSamplerCreateInfo> apply(const VkSamplerCreateInfo& s) const noexcept {
        if(!preset || preset>4 || !(max_anisotropy>=2) || !eligible(s)) return {};
        auto result=s;
        const float level=std::min(max_anisotropy,preset==1 ? 8.f : 16.f);
        if(!s.anisotropyEnable || level>s.maxAnisotropy) {
            result.anisotropyEnable=VK_TRUE;
            result.maxAnisotropy=level;
        }
        if(preset>=3 && max_bias>0) result.mipLodBias=-std::min(max_bias,preset==3 ? .25f : .5f);
        if(s.anisotropyEnable && result.maxAnisotropy==s.maxAnisotropy && result.mipLodBias==0) return {};
        return result;
    }
};

} // namespace detroitvr
