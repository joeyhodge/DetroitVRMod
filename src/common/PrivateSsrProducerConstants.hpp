#pragma once

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>

namespace detroitvr {

// Exact 1920x1080 walking recipe, not a generic downsample ABI.
inline std::optional<uint32_t> private_ssr_mip_footprint(bool base,
    std::span<const std::byte> bytes,std::array<uint32_t,3> groups) noexcept {
    if(base) {
        if(bytes.size()!=560 || groups!=std::array{240u,135u,1u}) return {};
        std::array<float,4> inv{}, controls{};
        std::memcpy(inv.data(),bytes.data()+288,16);
        std::memcpy(controls.data(),bytes.data()+304,16);
        // In this branch shader 1507 writes at (x/2,y/2) on even lanes.
        if(inv!=std::array{1.f/1920,1.f/1080,1.f/1920,1.f/1080} ||
            !std::isfinite(controls[0]) || controls[0]<=0 || controls[2]!=1 || controls[3]!=1) return {};
        return 0;
    }
    if(bytes.size()!=64 || groups[2]!=1) return {};
    uint32_t lod{};
    float exposure{};
    std::array<float,2> step{};
    std::array<uint32_t,4> src{},dst{};
    std::memcpy(&lod,bytes.data(),4);std::memcpy(&exposure,bytes.data()+4,4);
    std::memcpy(step.data(),bytes.data()+16,8);
    std::memcpy(src.data(),bytes.data()+32,16);std::memcpy(dst.data(),bytes.data()+48,16);
    if(lod>=9 || !std::isfinite(exposure) || exposure<=0) return {};
    const auto sw=960u>>lod,sh=540u>>lod;
    const auto dw=sw>>1,dh=sh>>1;
    if(src!=std::array{0u,0u,sw,sh} || dst!=std::array{0u,0u,dw,dh} ||
        step!=std::array{1.f/sw,1.f/sh} || groups[0]<(dw+7)/8 || groups[0]>dw/8+1 ||
        groups[1]<(dh+7)/8 || groups[1]>dh/8+1) return {};
    return lod+1;
}

} // namespace detroitvr
