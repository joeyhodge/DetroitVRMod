#pragma once
#include "runtime/StockEyeContinuity.hpp"
#include <vulkan/vulkan.h>
#include <algorithm>
#include <array>

namespace detroitvr::gpu {
// Preserve the original row pitch. Only the exact border tests and 32
// diagnostic rows used by StockEyeContinuity need to reach host memory.
struct Regions {
    std::array<VkBufferImageCopy,2*StockEyeContinuity::side + 2> copies{};
    uint32_t count{};
    uint64_t bytes{};
    bool make(VkExtent2D size, bool packed) noexcept {
        count=0;
        bytes=0;
        const auto w=size.width,h=size.height;
        if(w<128 || h<128 || w>16384 || h>16384) return false;
        const auto add=[&](uint32_t x,uint32_t y,uint32_t width,uint32_t height) {
            auto& r=copies[count++];
            r.bufferOffset=4*(VkDeviceSize(y)*w+x);
            r.bufferRowLength=w;
            r.imageSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,1};
            r.imageOffset={int32_t(x),int32_t(y),0};
            r.imageExtent={width,height,1};
            bytes+=4ull*width*height;
        };
        const bool sides=w*9>h*16;
        const uint32_t across=sides?w:h;
        const uint32_t expected=sides?(h*16+4)/9:(w*9+8)/16;
        uint32_t border=0;
        if(expected<across && across-expected>=8 && (across-expected)/2<=across/8) {
            border=(across-expected)/2+3;
            if(sides) {add(0,0,border,h);add(w-border,0,border,h);}
            else {add(0,0,w,border);add(0,h-border,w,border);}
        }
        constexpr auto side=StockEyeContinuity::side;
        if(!sides && packed && border) {
            // The crop test accepts either full height or two edges within
            // +/-2 rows of pad. Every cropped sample interpolates those
            // edges, so five rows per nominal sample cover all outcomes.
            // Merge the two sorted grids: overlapping copy regions are invalid.
            const uint32_t pad=border-3;
            uint32_t start=border,end=border;
            const auto row=[&](uint32_t j,uint32_t margin) {
                return j<side ? margin+(2*j+1)*(h-2*margin)/(2*side) : h+3;
            };
            for(uint32_t full=0,crop=0;full<side || crop<side;) {
                auto y=row(full,0),z=row(crop,pad)-2;
                const auto lo=std::max(border,std::min(y,z));
                const auto hi=std::min(h-border,y<=z ? y+1 : z+5);
                if(y<=z) ++full; else ++crop;
                if(lo>=hi) continue;
                if(lo>end) {
                    if(end>start) add(0,start,w,end-start);
                    start=lo;
                }
                end=std::max(end,hi);
            }
            if(end>start) add(0,start,w,end-start);
            return true;
        }
        for(unsigned j=0;j<side;++j) {
            const uint32_t y=(2*j+1)*h/(2*side);
            if(sides) add(border,y,w-2*border,1);
            else if(y>=border && y<h-border) add(0,y,w,1);
        }
        return count!=0;
    }
};
} // namespace detroitvr::gpu
