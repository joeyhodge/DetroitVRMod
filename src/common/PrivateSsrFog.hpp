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

struct PrivateSsrFogCamera {
    stereo::Matrix4 inverse_projection{},inverse_view{};
    std::array<float,4> position{};
};

// Shader 1463 only reads these current camera fields for the output volume.
// The surrounding native block is not a same-eye witness by itself.
inline std::optional<PrivateSsrFogCamera> private_ssr_fog_camera(std::span<const std::byte> common,
    std::span<const std::byte> pass,std::array<uint32_t,3> groups) noexcept {
    if(common.size()!=560 || pass.size()!=4096 || groups!=std::array{30u,17u,64u}) return {};
    const auto read=[]<typename T>(std::span<const std::byte> bytes,size_t offset) {
        T value{};
        std::memcpy(&value,bytes.data()+offset,sizeof(value));
        return value;
    };
    if(read.template operator()<std::array<uint32_t,2>>(common,392)!=std::array{1920u,1080u} ||
        read.template operator()<std::array<uint32_t,4>>(common,448)!=std::array{240u,135u,64u,32400u} ||
        read.template operator()<std::array<float,4>>(common,416)!=std::array{1.f,1.f,0.f,0.f}) return {};
    const auto ratio=read.template operator()<float>(common,384);
    const auto near_plane=read.template operator()<float>(common,496);
    if(!std::isfinite(ratio) || ratio<=1.f || !std::isfinite(near_plane) || near_plane<=0.f) return {};
    PrivateSsrFogCamera camera{read.template operator()<stereo::Matrix4>(common,64),
        read.template operator()<stereo::Matrix4>(pass,192),
        read.template operator()<std::array<float,4>>(pass,1696)};
    const auto finite=[](const auto& v){return std::ranges::all_of(v,[](float f){return std::isfinite(f);});};
    if(!finite(camera.inverse_projection) || !finite(camera.inverse_view) || !finite(camera.position)) return {};
    return camera;
}

inline bool private_camera_inverse_matches(const stereo::Matrix4& matrix,const stereo::Matrix4& inverse) noexcept {
    for(size_t column{};column<4;++column) for(size_t row{};row<4;++row) {
        float value{};
        for(size_t k{};k<4;++k) value+=matrix[k*4+row]*inverse[column*4+k];
        if(!std::isfinite(value) || std::abs(value-(row==column ? 1.f : 0.f))>2e-5f) return false;
    }
    return true;
}

inline bool private_ssr_fog_matches(const PrivateSsrFogCamera& fog,const stereo::Matrix4& projection,
    const stereo::Matrix4& inverse_view) noexcept {
    const auto close=[](float a,float b) {
        return std::isfinite(a) && std::isfinite(b) &&
            std::abs(a-b)<=2e-5f*std::max({1.f,std::abs(a),std::abs(b)});
    };
    for(size_t i{};i<inverse_view.size();++i)
        if(!close(fog.inverse_view[i],inverse_view[i])) return false;
    for(size_t i{};i<fog.position.size();++i)
        if(!close(fog.position[i],inverse_view[12+i])) return false;
    return private_camera_inverse_matches(projection,fog.inverse_projection);
}

} // namespace detroitvr
