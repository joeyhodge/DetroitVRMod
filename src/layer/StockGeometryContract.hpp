#pragma once

#include "engine/StockPairedViewport.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

namespace detroitvr::geometry {

constexpr uint32_t width=512, height=288, max_lanes=16384, max_draws=1536;
using Row=std::array<uint32_t,12>;
using Camera=StockPairedViewport;

// Compare the actual left upload: B53 stores VP at 0 and view at 128,
// whereas the paired B28 has the two previous VPs before the views.
inline bool cloth_camera_matches(std::span<const std::byte> pass,const Camera::Packed& camera) {
    if(pass.size()<192) return false;
    for(size_t base:{0,128}) for(size_t i=0;i<64;i+=4) {
        float actual{},expected{};
        std::memcpy(&actual,pass.data()+base+i,4);
        std::memcpy(&expected,camera.data()+2*base+i,4);
        if(!std::isfinite(actual) || !std::isfinite(expected) ||
           std::abs(actual-expected)>0.00003f+0.000003f*std::abs(expected)) return false;
    }
    return true;
}

// Preserve the original B44 index even for a mixed table. Unrelated lanes
// are mapped to valid inert input indices and never admitted to a draw.
struct Inputs {
    std::vector<uint32_t> models,selectors;
    std::vector<uint8_t> active;
    uint32_t count{};
    bool select(std::span<const uint32_t> objects,std::span<const uint32_t> views,
                uint32_t first,uint64_t limit) {
        count=0;
        if(!limit || first>510 || objects.empty() || objects.size()>max_lanes ||
            objects.size()!=views.size()) return false;
        active.assign(objects.size(),0);
        models.assign(objects.size(),0);
        selectors.assign(objects.size(),0);
        for(size_t i=0;i<views.size();++i) {
            if(views[i]<first || views[i]>first+1) continue;
            if(objects[i]>=limit) {count=0;return false;}
            models[i]=objects[i];
            selectors[i]=views[i]-first;
            active[i]=1;
            ++count;
        }
        return count!=0;
    }
    bool contains(uint32_t lane) const {return count && lane<active.size() && active[lane]!=0;}
};

inline Camera::Packed mono(Camera::Packed rows,unsigned eye) {
    if(eye>1) return {};
    for(size_t offset:{size_t{},Camera::stride})
        for(size_t field:{0,128,256}) {
            auto p=rows.data()+offset+field;
            if(eye) std::memcpy(p,p+64,64);
            std::memset(p+64,0,64);
        }
    return rows;
}

struct Check {
    uint32_t fields{},unequal{},distinct{};
    bool ok() const {return fields && distinct && !unequal;}
};

inline Check compare(const Inputs& inputs,std::span<const std::byte> both,
        std::span<const std::byte> left,std::span<const std::byte> right) {
    const size_t n=inputs.active.size();
    if(!inputs.count || n>max_lanes || both.size()<512*n || left.size()<256*n || right.size()<256*n) return {};
    Check result;
    for(size_t i=0;i<n;++i) if(inputs.active[i]) {
        for(size_t f=0;f<4;++f) {
            auto a=both.data()+i*512+f*128;
            const size_t b=i*256+f*64;
            result.unequal+=std::memcmp(a,left.data()+b,64)!=0;
            result.unequal+=std::memcmp(a+64,right.data()+b,64)!=0;
            result.fields+=2;
            if(!f) result.distinct+=std::memcmp(a,a+64,64)!=0;
        }
    }
    return result;
}

struct Coverage {
    uint32_t pixels[2]{}, differentDepth[2]{}, differentSurface[2]{}, stereo{};
    uint32_t differentMotion[2]{}, moving[2]{}, invalid{};
    bool ok() const {
        return pixels[0]>256 && pixels[1]>256 && stereo>64 && !invalid &&
            !differentMotion[0] && !differentMotion[1] &&
            !differentDepth[0] && !differentDepth[1] && !differentSurface[0] && !differentSurface[1];
    }
};

// Layer zero: one two-instance draw. Layer one: independent mono draws.
inline Coverage coverage(std::span<const uint32_t> rgba,std::span<const uint32_t> z,
                         std::span<const uint32_t> motion) {
    constexpr size_t area=2*width*height;
    if(rgba.size()!=2*area || z.size()!=2*area || motion.size()!=2*area) return {};
    Coverage out;
    for(size_t i=0;i<area;++i) {
        const auto eye=(i/width)&1;
        out.pixels[eye]+=(rgba[i]>>24)==255;
        out.differentDepth[eye]+=z[i]!=z[i+area];
        out.differentSurface[eye]+=rgba[i]!=rgba[i+area];
        out.differentMotion[eye]+=motion[i]!=motion[i+area];
        out.moving[eye]+=(motion[i]&0x7fff7fff)!=0;
        // Reject half-float NaNs and infinities even if both routes agree.
        out.invalid+=(motion[i]&0x7c00)==0x7c00 || (motion[i]&0x7c000000)==0x7c000000 ||
                     z[i]>0x3f800000u;
        if(!eye && (rgba[i]!=rgba[i+width] || z[i]!=z[i+width])) ++out.stereo;
    }
    return out;
}

} // namespace detroitvr::geometry
