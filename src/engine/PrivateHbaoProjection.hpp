#pragma once

#include "PrivateOcclusionFootprint.hpp"

#include <algorithm>

namespace detroitvr::PrivateHbaoProjection {

inline constexpr size_t constants_bytes=192;
inline constexpr size_t ray_scale_offset=16, center_offset=40, focal_y_offset=100;
using Constants=std::array<std::byte,constants_bytes>;

// The caller must already own the applied world projection for this dispatch.
// Constants alone never prove which eye produced the depth image.
inline bool prepare(std::span<const std::byte> native,
    std::span<const float,16> authored,std::span<const float,16> applied,Constants& output) noexcept {
    if(native.size()!=constants_bytes) return false;
    const auto perspective=[](std::span<const float,16> p) {
        return std::all_of(p.begin(),p.end(),[](float v){return std::isfinite(v);}) &&
            p[1]==0 && p[4]==0 && p[12]==0 && p[13]==0 &&
            std::abs(p[0])>=0.0001f && std::abs(p[5])>=0.0001f;
    };
    if(!perspective(authored) || !perspective(applied) || authored[8]!=0 || authored[9]!=0 ||
        std::signbit(authored[0])!=std::signbit(applied[0]) || std::signbit(authored[5])!=std::signbit(applied[5]))
        return false;

    const auto get=[&](size_t offset) {
        float f;
        std::memcpy(&f,native.data()+offset,sizeof(f));
        return f;
    };
    const auto near_ulp=[](float a,float b) {
        return std::isnormal(a) && (a==b || std::nextafter(a,b)==b);
    };
    const float far_plane=-get(24), inverse_far=-get(28), focal=get(focal_y_offset);
    const auto depth=PrivateOcclusionFootprint::depth_projection(native.first(32));
    if(!std::isnormal(far_plane) || far_plane<=0 || !near_ulp(1.0f/far_plane,inverse_far) ||
        !depth.matches(authored,inverse_far) || !depth.matches(applied,inverse_far) ||
        !near_ulp(-1.0f/authored[0],get(ray_scale_offset)) ||
        !near_ulp(-1.0f/authored[5],get(ray_scale_offset+4)) ||
        !std::isnormal(focal) || focal<=0 || get(center_offset)!=0 || get(center_offset+4)!=0) return false;

    const float eye_focal=focal*std::abs(applied[5]/authored[5]);
    if(!std::isnormal(eye_focal)) return false;
    Constants copy;
    std::memcpy(copy.data(),native.data(),copy.size());
    const auto put=[&](size_t offset,float f) {std::memcpy(copy.data()+offset,&f,sizeof(f));};
    // With W=-viewZ: viewXY=(ndcXY+Pcolumn2.xy)*(-1/Pdiagonal.xy)*viewZ.
    // Bias only the reconstructed ray, never any texture coordinates.
    if(applied[0]!=authored[0]) put(ray_scale_offset,-1.0f/applied[0]);
    if(applied[5]!=authored[5]) {
        put(ray_scale_offset+4,-1.0f/applied[5]);
        put(focal_y_offset,eye_focal);
    }
    if(applied[8]!=0) put(center_offset,applied[8]);
    if(applied[9]!=0) put(center_offset+4,applied[9]);
    output=copy;
    return true;
}

} // namespace detroitvr::PrivateHbaoProjection
