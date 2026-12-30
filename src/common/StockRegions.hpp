#pragma once
#include <vulkan/vulkan.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cmath>

namespace detroitvr::stock_regions {
// Four UNORM8 edges. Round outwards on both conversions: these are filter
// exclusions, not geometry. Zero is never a valid non-empty rectangle.
constexpr uint32_t pack(uint32_t l,uint32_t t,uint32_t r,uint32_t b) noexcept {
    return l|(t<<8)|(r<<16)|(b<<24);
}
constexpr uint32_t unite(uint32_t a,uint32_t b) noexcept {
    if(!a || !b) return a|b;
    return pack(std::min(a&255,b&255),std::min((a>>8)&255,(b>>8)&255),
                std::max((a>>16)&255,(b>>16)&255),std::max(a>>24,b>>24));
}
constexpr uint32_t bounds(uint32_t w,uint32_t h,uint32_t x,uint32_t y,uint32_t r,uint32_t b) noexcept {
    if(!w || !h || w>16384 || h>16384 || x>=r || r>w || y>=b || b>h) return 0;
    return pack(x*255/w,y*255/h,(r*255+w-1)/w,(b*255+h-1)/h);
}
constexpr VkRect2D rect(uint32_t code,uint32_t w,uint32_t h) noexcept {
    if(!code || !w || !h || w>16384 || h>16384) return {};
    const auto x=(code&255)*w/255,y=((code>>8)&255)*h/255;
    const auto r=(((code>>16)&255)*w+254)/255,b=((code>>24)*h+254)/255;
    if(r<=x || b<=y) return {};
    return {{int32_t(x),int32_t(y)},{r-x,b-y}};
}
using Pair=std::array<uint32_t,2>;
using Clips=std::array<Pair,6>;
// The shader can reject one reflective/reactive box per eye. Keep the
// linked aperture first. Do not turn two distant effects into an exclusion
// of the whole scene, or accept only one half of a stereo draw.
constexpr Pair with_effects(Pair mirrors,const Clips& effects) noexcept {
    const auto area=[](uint32_t code) {
        auto r=rect(code,255,255);
        return r.extent.width*r.extent.height;
    };
    Pair out=mirrors;
    for(const auto& p:effects) {
        Pair next{};
        bool fits=true;
        for(unsigned e=0;e<2;e++) {
            next[e]=unite(out[e],p[e]);
            if(!area(p[e]) || area(next[e])>area(mirrors[e])+255*255/16) {fits=false;break;}
        }
        if(fits) out=next;
    }
    return out;
}
// The two scissors are observed together. Never join eye halves from
// different recording threads or move a stale label into a later pair.
struct Patches {
    std::array<std::atomic_uint64_t,Clips{}.size()> entries{};
    void add(Pair both) noexcept {
        for(auto code:both) {
            const auto e=rect(code,255,255).extent;
            if(!e.width || !e.height || e.width*e.height*4>255*255) return;
        }
        const uint64_t key=both[0]|(uint64_t(both[1])<<32);
        for(auto& slot:entries) {
            uint64_t empty{};
            if(slot.compare_exchange_strong(empty,key,std::memory_order_relaxed) || empty==key) break;
        }
    }
    Clips read() const noexcept {
        Clips out{};
        for(size_t i=0;i<out.size();++i) {
            const auto key=entries[i].load(std::memory_order_relaxed);
            out[i]={uint32_t(key),uint32_t(key>>32)};
        }
        return out;
    }
};
struct Coverage {
    std::array<std::atomic_uint32_t,2> eyes{};
    Pair read() const noexcept {
        return {eyes[0].load(std::memory_order_relaxed),eyes[1].load(std::memory_order_relaxed)};
    }
    template<class Tiles>
    static Pair measure(VkExtent2D size,const Tiles& tiles,bool flip) noexcept {
        if(!size.width || size.width%2 || size.width>16384 || !size.height || size.height>16384) return {};
        Pair both{};
        const auto w=size.width/2,h=size.height;
        for(unsigned i=0;i<2;++i) {
            const auto& v=tiles[i].viewport;
            const auto& c=tiles[i].scissor;
            if(c.offset.x<int32_t(i*w) || c.offset.y<0 || c.extent.width>w || c.extent.height>h) return {};
            const uint32_t a=c.offset.x-i*w,b=c.offset.y;
            if(a>w-c.extent.width || b>h-c.extent.height) return {};
            const float x=v.x-i*w,y=std::min(v.y,v.y+v.height);
            if(!(v.width>0 && v.width<=4*w && std::abs(v.height)>0 && std::abs(v.height)<=4*h &&
                 std::abs(x)<=4*w && std::abs(y)<=4*h)) return {};
            const auto l=std::max(int(a),int(std::floor(x))),t=std::max(int(b),int(std::floor(y)));
            const auto r=std::min(int(a+c.extent.width),int(std::ceil(x+v.width)));
            const auto end=std::min(int(b+c.extent.height),int(std::ceil(y+std::abs(v.height))));
            if(l>=r || t>=end) return {};
            both[i]=bounds(w,h,l,flip ? h-end : t,r,flip ? h-t : end);
        }
        return both;
    }
    void include(Pair both) noexcept {
        for(unsigned i=0;i<2;++i) {
            auto old=eyes[i].load(std::memory_order_relaxed);
            while(true) {
                auto next=unite(old,both[i]);
                if(next==old || eyes[i].compare_exchange_weak(old,next,std::memory_order_relaxed)) break;
            }
        }
    }
    template<class Tiles>
    Pair observe(VkExtent2D size,const Tiles& tiles,bool flip) noexcept {
        const auto both=measure(size,tiles,flip);
        include(both);
        return both;
    }
};
} // namespace detroitvr::stock_regions
