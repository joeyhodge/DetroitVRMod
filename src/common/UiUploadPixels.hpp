#pragma once

#include <vulkan/vulkan.h>

#include <algorithm>
#include <cstdint>
#include <span>

namespace detroitvr::ui {
// The desktop image is already composited. Its alpha may be zero, and is not
// coverage. The quad is opaque; only the channel order needs conversion.
inline bool pack_display_pixels(std::span<const std::uint8_t> source, VkFormat from,
                                std::span<std::uint8_t> destination,VkFormat to) {
    const auto order=[](VkFormat f) {
        if(f==VK_FORMAT_R8G8B8A8_UNORM || f==VK_FORMAT_R8G8B8A8_SRGB) return 0;
        if(f==VK_FORMAT_B8G8R8A8_UNORM || f==VK_FORMAT_B8G8R8A8_SRGB) return 1;
        return -1;
    };
    if(order(from)<0 || order(to)<0 || source.empty() || source.size()!=destination.size() || source.size()%4)
        return false;
    if(order(from)==order(to)) std::copy(source.begin(),source.end(),destination.begin());
    else for(size_t i{};i<source.size();i+=4) {
        destination[i]=source[i+2];destination[i+1]=source[i+1];
        destination[i+2]=source[i];destination[i+3]=source[i+3];
    }
    return true;
}

// Render a small 2D badge on our private staging bytes, never Detroit's image.
inline void mark_recovery(std::span<std::uint8_t> pixels,uint32_t width,uint32_t height) {
    if(width<32 || height<18 || pixels.size()!=size_t(width)*height*4) return;
    const uint32_t scale=std::max(1u,std::min(width/400,height/220));
    constexpr unsigned glyph[]={0b1110111100,0b0000100010,0b0000100010,0b1110100010,
                                0b1000100010,0b1000100010,0b1110111100};
    for(uint32_t y{};y<11*scale;++y) for(uint32_t x{};x<14*scale;++x) {
        const auto row=y/scale,col=x/scale;
        const bool lit=row>=2 && row<9 && col>=2 && col<12 && (glyph[row-2] & (1u<<(11-col)));
        const size_t p=(size_t(y+scale)*width+x+scale)*4;
        pixels[p]=pixels[p+1]=pixels[p+2]=lit ? 255 : 18;
        pixels[p+3]=255;
    }
}
inline bool pack_quad_upload(std::span<const std::uint8_t> rgba,
                             std::span<std::uint8_t> staging, VkFormat format) {
    return pack_display_pixels(rgba,VK_FORMAT_R8G8B8A8_UNORM,staging,format);
}
}
