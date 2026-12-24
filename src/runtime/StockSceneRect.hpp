#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vulkan/vulkan.h>
#if defined(_M_X64) || defined(__SSE2__)
#include <emmintrin.h>
#endif

namespace detroitvr {

// The windowed 1920x1017 present contains a centered 1808x1017 render.
// Mapping the entire present to an asymmetric XR lens moves both optical
// centers inward. Only strip padding if both images confirm the same rect.
inline VkRect2D stock_eye_rect(VkExtent2D size, std::span<const std::byte> pixels) noexcept {
    const VkRect2D full{{},size};
    const auto w=size.width, h=size.height;
    if(!w || !h || w>16384 || h>16384 || pixels.size()!=size_t(w)*h*4)
        return full;
    const bool sides=w*9>h*16;
    const auto across=sides ? w : h;
    const auto expected=sides ? (h*16+4)/9 : (w*9+8)/16;
    if(expected>=across || across-expected<8 || (across-expected)/2>across/8) return full;
    const auto pad=(across-expected)/2;
    const auto length=sides ? h : w;
    // In windowed mode the outer columns have a single possible outcome:
    // any RGB byte > 3 vetoes the crop. Check four pixels per load, leaving
    // the alignment tolerance and the partial block to the exact scan.
    uint32_t prefix{};
#if defined(_M_X64) || defined(__SSE2__)
    if(sides) prefix=(pad-2)&~3u;
#endif
    // Detroit aligns the viewport to pixels independently of the outer
    // window (e.g. 1904x1041 has 26 and 28 black columns). Measure the
    // actual edges; never round into a pixel with content in either eye.
    std::array<uint32_t,2> padding{};
    for(const auto end : {false,true}) {
        uint32_t first=pad+3, hits{};
        for(uint32_t i=0;i<length;++i) {
#if defined(_M_X64) || defined(__SSE2__)
            if(prefix) {
                const auto* edge=pixels.data()+4*(i*w+(end ? w-prefix : 0));
                auto bits=_mm_setzero_si128();
                for(uint32_t j=0;j<prefix;j+=4)
                    bits=_mm_or_si128(bits,_mm_loadu_si128(reinterpret_cast<const __m128i*>(edge+4*j)));
                bits=_mm_and_si128(bits,_mm_set1_epi32(0x00fcfcfc));
                if(_mm_movemask_epi8(_mm_cmpeq_epi8(bits,_mm_setzero_si128()))!=0xffff) return full;
            }
#endif
            const auto rgb=[&](uint32_t j) {
                const auto p=end ? across-1-j : j;
                const auto index=sides ? i*w+p : p*w+i;
                return std::to_integer<unsigned>(pixels[4*index] | pixels[4*index+1] | pixels[4*index+2]);
            };
            for(uint32_t j=prefix;j<=first && j<=pad+2;++j) if(rgb(j)>3) {
                if(j+2<pad) return full;
                if(j<first) {first=j;hits=0;}
                ++hits;
                break;
            }
        }
        if(hits<length/64+1) return full;
        padding[end]=first;
    }
    const auto active=across-padding[0]-padding[1];
    if(active+2<expected || active>expected+2) return full;
    return sides ? VkRect2D{{int32_t(padding[0]),0},{active,h}} : VkRect2D{{0,int32_t(padding[0])},{w,active}};
}

inline VkRect2D stock_common_rect(VkExtent2D size,VkRect2D left,VkRect2D right) noexcept {
    return left.offset.x==right.offset.x && left.offset.y==right.offset.y &&
        left.extent.width==right.extent.width && left.extent.height==right.extent.height
        ? left : VkRect2D{{},size};
}

inline VkRect2D stock_scene_rect(VkExtent2D size,std::span<const std::byte> left,
    std::span<const std::byte> right) noexcept {
    return stock_common_rect(size,stock_eye_rect(size,left),stock_eye_rect(size,right));
}

} // namespace detroitvr
