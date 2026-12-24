#pragma once

#include "PrivateSsrFog.hpp"

namespace detroitvr {

struct PrivateReflectionLens {
    stereo::Matrix4 inverse_projection{};
    float depth_offset{}, inverse_far_scale{}, far_plane{};
    uint32_t lane{};

    bool matches(const stereo::Matrix4& projection,float certified_far) const noexcept {
        if(far_plane!=certified_far || !std::isfinite(certified_far) || certified_far<=0 ||
            projection[11]!=-1 || projection[15]!=0 || depth_offset!=projection[10]) return false;
        const float scale=projection[14]/certified_far;
        return std::isnormal(scale) && scale>0 &&
            (inverse_far_scale==scale || inverse_far_scale==std::nextafter(scale,inverse_far_scale)) &&
            private_camera_inverse_matches(projection,inverse_projection);
    }
};

// Pinned 1717/packed-validity layout. Only B53 is validated here; cluster
// selection (B52/B24/B25) and probe transforms in B54 are separate inputs.
inline std::optional<PrivateReflectionLens> private_reflection_lens(std::span<const std::byte> bytes) noexcept {
    if(bytes.size()!=192) return {};
    const auto read=[&]<class T>(size_t offset) {
        T value{};
        std::memcpy(&value,bytes.data()+offset,sizeof(value));
        return value;
    };
    const auto lane=read.template operator()<uint32_t>(176);
    if(lane>1 || read.template operator()<uint32_t>(184)!=0 ||
        read.template operator()<std::array<float,4>>(144)!=std::array{0.f,0.f,1.f,1.f}) return {};
    PrivateReflectionLens lens{read.template operator()<stereo::Matrix4>(size_t(lane)*64),
        read.template operator()<float>(128),read.template operator()<float>(132),
        read.template operator()<float>(188),lane};
    if(!std::ranges::all_of(lens.inverse_projection,[](float f){return std::isfinite(f);}) ||
        !std::isfinite(lens.far_plane) || lens.far_plane<=0 || !std::isfinite(lens.depth_offset) ||
        !std::isnormal(lens.inverse_far_scale) || lens.inverse_far_scale<=0) return {};
    return lens;
}

} // namespace detroitvr
