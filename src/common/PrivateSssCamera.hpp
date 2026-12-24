#pragma once

#include "StereoCameraMath.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <optional>
#include <span>

namespace detroitvr {

struct PrivateSssCamera {
    float width_u{},width_v{},noise_slice{},far_plane{},focal_y{};
    bool operator==(const PrivateSssCamera&) const = default;

    // Both filters convert normalized depth to view units and scale taps
    // with the vertical focal length. This does not identify the depth image.
    bool matches(const stereo::Matrix4& projection,float certified_far) const noexcept {
        const float focal=std::abs(projection[5]);
        return certified_far>0 && std::isfinite(certified_far) && far_plane==certified_far &&
            focal>0 && std::isfinite(focal) &&
            std::abs(focal_y-focal)<=2e-6f*std::max(focal_y,focal);
    }
};

inline std::optional<PrivateSssCamera> private_sss_camera(std::span<const std::byte> uniform) noexcept {
    if(uniform.size()!=48) return {};
    std::array<float,12> words;
    std::memcpy(words.data(),uniform.data(),uniform.size());
    const PrivateSssCamera out{words[0],words[1],words[4],words[10],words[11]};
    const auto positive=[](float v){return std::isfinite(v) && v>0;};
    if(!positive(out.width_u) || !positive(out.width_v) || !positive(out.far_plane) ||
        !positive(out.focal_y) || !std::isfinite(out.noise_slice) || out.noise_slice<0 || out.noise_slice>=8 ||
        out.noise_slice!=std::trunc(out.noise_slice)) return {};
    return out;
}

} // namespace detroitvr
