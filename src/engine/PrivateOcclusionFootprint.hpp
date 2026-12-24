#pragma once

#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <optional>
#include <span>

namespace detroitvr::PrivateOcclusionFootprint {

inline constexpr size_t bytes=32;
inline constexpr size_t mip0_vs_bytes=96, mip0_ps_bytes=32;

using Extent=std::array<uint32_t,2>;
using Groups=std::array<uint32_t,3>;

struct ComputeCoverage {
    Extent packed, prepared_tiles, outlined_tiles, output;
    bool operator==(const ComputeCoverage&) const = default;
};

inline std::optional<ComputeCoverage> compute(Extent scene,Extent tile_capacity,Extent reduced_capacity,
    std::span<const std::byte> prepare,std::span<const std::byte> reduce,std::span<const std::byte> filter,
    Groups prepare_groups,Groups reduce_groups,Groups filter_groups) {
    constexpr uint32_t max_scene=32768;
    if(prepare.size()!=192 || reduce.size()!=bytes || filter.size()!=bytes ||
        !scene[0] || !scene[1] || scene[0]>max_scene || scene[1]>max_scene || ((scene[0]|scene[1])&1u)) return {};
    const auto word=[](std::span<const std::byte> data,size_t offset) {
        uint32_t value;
        std::memcpy(&value,data.data()+offset,sizeof(value));
        return value;
    };
    const auto f=[&](auto data,size_t offset) {return std::bit_cast<float>(word(data,offset));};
    const auto ceil_div=[](uint32_t n,uint32_t d) {return (n-1)/d+1;};
    // Module 1404 writes a 2x2 quad per lane and one tile per group. The
    // padded image stores have no effect; only the dispatched tiles exist.
    const Extent prepared{ceil_div(scene[0],16),ceil_div(scene[1],16)};
    const Extent outlined{prepared[0]+1,prepared[1]+1};
    if(prepare_groups!=Groups{prepared[0],prepared[1],1} ||
        reduce_groups!=Groups{ceil_div(outlined[0],8),ceil_div(outlined[1],8),1} ||
        filter_groups!=Groups{ceil_div(scene[0],8),ceil_div(scene[1],8),1} ||
        word(prepare,56)!=2 || word(prepare,60)!=2 || word(reduce,16)!=255) return {};
    // Module 568 clamps reads to prepared, and writes only outlined.
    // Module 1406 indexes reduced tiles by pixel >> 4 and writes both
    // branches for each in-bounds pixel in the final viewport.
    for(size_t axis{};axis<scene.size();++axis) {
        const auto b=axis*4;
        const auto inv=1.0f/float(scene[axis]);
        if(tile_capacity[axis]<prepared[axis] || reduced_capacity[axis]<outlined[axis] ||
            f(prepare,112+b)!=float(scene[axis]) || f(prepare,120+b)!=inv || f(prepare,136+b)!=inv ||
            word(reduce,b)!=prepared[axis] || word(reduce,8+b)!=outlined[axis] ||
            word(filter,b)!=scene[axis] || f(filter,8+b)!=inv) return {};
    }
    if(!std::isfinite(f(filter,16)) || !std::isfinite(f(prepare,160))) return {};
    for(const auto offset:{64u,68u,72u,76u,80u,84u,88u,92u,100u,156u,164u,168u})
        if(!std::isfinite(f(prepare,offset))) return {};
    return ComputeCoverage{scene,prepared,outlined,scene};
}

// The screen triangle interpolates identity UV. Four signed offsets
// move the taps to the centers of the corresponding 2x2 source texels.
inline bool quarter_texels(std::span<const std::byte> uniforms,uint32_t width,uint32_t height) {
    if(uniforms.size()!=mip0_vs_bytes || !width || !height || (width&1u) || (height&1u)) return false;
    std::array<float,16> fields;
    std::memcpy(fields.data(),uniforms.data(),sizeof(fields));
    if(fields[0]!=1 || fields[1]!=1 || fields[2]!=0 || fields[3]!=0 ||
        fields[4]!=0.5f/float(width) || fields[5]!=0.5f/float(height)) return false;
    constexpr std::array<float,8> taps{-1,-1,-1,1,1,-1,1,1};
    for(size_t i{};i<taps.size();++i) if(fields[i+8]!=taps[i]) return false;
    return true;
}

struct DepthProjection {
    float offset{}, normalized_scale{}, scale{};
    bool operator==(const DepthProjection&) const = default;
    bool valid() const noexcept {
        return offset>0 && normalized_scale>0 && scale>0 && std::isfinite(offset) &&
            std::isfinite(scale) && std::isfinite(normalized_scale/offset);
    }
    // Only the depth mapping. Different off-axis FOVs can share this pair;
    // a numeric match must never identify a camera or its eye.
    bool matches(std::span<const float,16> p,float inverse_far) const noexcept {
        if(!valid() || p[2]!=0 || p[3]!=0 || p[6]!=0 || p[7]!=0 || p[11]!=-1 || p[15]!=0 ||
            offset!=p[10] || scale!=p[14] || inverse_far<=0 || !std::isfinite(inverse_far)) return false;
        const float expected=scale*inverse_far;
        // Independent rounded calculations differ by one ULP in the archive.
        return std::isnormal(expected) &&
            (normalized_scale==expected || normalized_scale==std::nextafter(expected,normalized_scale));
    }
};

inline DepthProjection depth_projection(std::span<const std::byte> uniforms) {
    DepthProjection result;
    if(uniforms.size()==mip0_ps_bytes) {
        std::memcpy(&result.offset,uniforms.data(),sizeof(float));
        std::memcpy(&result.normalized_scale,uniforms.data()+sizeof(float),sizeof(float));
        std::memcpy(&result.scale,uniforms.data()+2*sizeof(float),sizeof(float));
    }
    return result;
}

inline bool downsample(std::span<const std::byte> uniforms, uint32_t width, uint32_t height,
    uint32_t out_width, uint32_t out_height, const std::array<uint32_t,3>& groups) {
    // Module 1409 uses signed ivec2 bounds and ((2 * pixel + 0.5) * invSize)
    // for its gather. The last two words are padding, not shader inputs.
    if(uniforms.size()!=bytes || !out_width || !out_height || width>INT32_MAX || height>INT32_MAX ||
        out_width!=width/2 || out_height!=height/2 ||
        groups!=std::array<uint32_t,3>{(out_width-1)/8+1,(out_height-1)/8+1,1}) return false;
    std::array<uint32_t,8> words;
    std::memcpy(words.data(),uniforms.data(),bytes);
    return words[0]==width && words[1]==height && words[2]==out_width && words[3]==out_height &&
        words[4]==std::bit_cast<uint32_t>(1.0f/float(width)) &&
        words[5]==std::bit_cast<uint32_t>(1.0f/float(height));
}

} // namespace detroitvr::PrivateOcclusionFootprint
