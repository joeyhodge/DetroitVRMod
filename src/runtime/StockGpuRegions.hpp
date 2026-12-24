#pragma once
#include "runtime/StockEyeContinuity.hpp"
#include <vulkan/vulkan.h>
#include <array>

namespace detroitvr::gpu {
// Preserve the original row pitch. Only the exact border tests and 32
// diagnostic rows used by StockEyeContinuity need to reach host memory.
struct Regions {
    std::array<VkBufferImageCopy,StockEyeContinuity::side + 2> copies{};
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
            // A vertical crop changes the sampled Y grid for the two tiles.
            // Keep a full diagnostic readback for that uncommon shape.
            if(!sides && packed) return false;
            border=(across-expected)/2+3;
            if(sides) {add(0,0,border,h);add(w-border,0,border,h);}
            else {add(0,0,w,border);add(0,h-border,w,border);}
        }
        constexpr auto side=StockEyeContinuity::side;
        for(unsigned j=0;j<side;++j) {
            const uint32_t y=(2*j+1)*h/(2*side);
            if(sides) add(border,y,w-2*border,1);
            else if(y>=border && y<h-border) add(0,y,w,1);
        }
        return count!=0;
    }
};
} // namespace detroitvr::gpu
