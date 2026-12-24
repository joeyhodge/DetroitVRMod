#pragma once

#include "PrivateReflectionClusterOptics.hpp"

namespace detroitvr {

inline constexpr size_t reflection_probe_rows=128, reflection_probe_stride=272, cluster_probe_stride=144;
inline constexpr size_t reflection_probe_bytes=reflection_probe_rows*reflection_probe_stride;
inline constexpr size_t cluster_probe_bytes=reflection_probe_rows*cluster_probe_stride;

template<class T> inline T reflection_operand(std::span<const std::byte> bytes,size_t offset) noexcept {
    T value{};
    std::memcpy(&value,bytes.data()+offset,sizeof(value));
    return value;
}

inline bool reflection_probe_active(std::span<const std::byte> row) noexcept {
    const auto e=reflection_operand<std::array<float,4>>(row,192);
    return e[0]>0 && e[1]>0 && e[2]>0;
}

// Non-transform bytes, including inherited rows, are from this draw's original
// probe slice, not from another pass, ring slot or a previous headset frame.
inline bool reflection_probe_retarget(std::span<const std::byte> authored,std::span<const std::byte> actual,
    uint32_t lane,const stereo::Matrix4& view_delta) noexcept {
    if(authored.size()!=reflection_probe_bytes || actual.size()!=authored.size() ||
        lane>1 || !stereo::rigid_view_matrix(view_delta)) return false;
    constexpr auto mat=sizeof(stereo::Matrix4);
    bool active{};
    for(size_t i{};i<reflection_probe_rows;++i) {
        const auto from=authored.subspan(i*reflection_probe_stride,reflection_probe_stride);
        const auto to=actual.subspan(i*reflection_probe_stride,reflection_probe_stride);
        if(!std::ranges::equal(from.subspan(2*mat),to.subspan(2*mat))) return false;
        if(!reflection_probe_active(from)) {
            if(!std::ranges::equal(from,to)) return false;
            continue;
        }
        active=true;
        for(size_t j{};j<2;++j) {
            if(j!=lane && std::ranges::equal(from.subspan(j*mat,mat),to.subspan(j*mat,mat))) continue;
            const auto a=reflection_operand<stereo::Matrix4>(from,j*mat);
            const auto b=reflection_operand<stereo::Matrix4>(to,j*mat);
            for(size_t col{};col<4;++col) for(size_t row{};row<4;++row) {
                float v{};
                for(size_t k{};k<4;++k) v+=b[k*4+row]*view_delta[col*4+k];
                if(!std::isfinite(v) || !std::isfinite(a[col*4+row]) ||
                    std::abs(v-a[col*4+row])>2e-5f*std::max(1.f,std::abs(a[col*4+row]))) return false;
            }
        }
    }
    return active;
}

inline bool prepare_reflection_probes(std::span<const std::byte> authored,std::span<std::byte> output,uint32_t lane,
    const stereo::Matrix4& view_delta,const stereo::Matrix4& inverse_delta) noexcept {
    if(authored.size()!=reflection_probe_bytes || output.size()!=authored.size() || lane>1 ||
        !stereo::rigid_view_matrix(view_delta) || !private_camera_inverse_matches(view_delta,inverse_delta)) return false;
    std::memcpy(output.data(),authored.data(),authored.size());
    for(size_t i{};i<reflection_probe_rows;++i) {
        const auto row=authored.subspan(i*reflection_probe_stride,reflection_probe_stride);
        if(!reflection_probe_active(row)) continue;
        const auto original=reflection_operand<stereo::Matrix4>(row,lane*64);
        stereo::Matrix4 next{};
        for(size_t c{};c<4;++c) for(size_t r{};r<4;++r)
            for(size_t k{};k<4;++k) next[c*4+r]+=original[k*4+r]*inverse_delta[c*4+k];
        std::memcpy(output.data()+i*reflection_probe_stride+lane*64,next.data(),sizeof(next));
    }
    return reflection_probe_retarget(authored,output,lane,view_delta);
}

inline bool reflection_probe_pair(std::span<const std::byte> compact,std::span<const std::byte> full,
    uint32_t compact_lane,uint32_t full_lane,uint32_t count) noexcept {
    if(compact.size()!=cluster_probe_bytes || full.size()!=reflection_probe_bytes || compact_lane>1 || full_lane>1 ||
        !count || count>reflection_probe_rows) return false;
    for(size_t i{};i<count;++i) {
        const auto c=compact.subspan(i*cluster_probe_stride,cluster_probe_stride);
        const auto f=full.subspan(i*reflection_probe_stride,reflection_probe_stride);
        const auto extent=reflection_operand<std::array<float,4>>(c,128);
        const auto blend=reflection_operand<float>(f,260);
        if(!reflection_probe_active(f) ||
            !std::ranges::all_of(extent,[](float x){return std::isfinite(x);}) ||
            extent!=reflection_operand<std::array<float,4>>(f,192) ||
            !std::isfinite(blend) || reflection_operand<uint32_t>(f,264)>=128 ||
            (blend!=0 && reflection_operand<uint32_t>(f,268)>=128) ||
            !private_camera_inverse_matches(reflection_operand<stereo::Matrix4>(c,compact_lane*64),
                reflection_operand<stereo::Matrix4>(f,full_lane*64))) return false;
    }
    return true;
}

inline bool reflection_probe_pair(std::span<const std::byte> compact,std::span<const std::byte> full,
    uint32_t lane,uint32_t count) noexcept {
    return reflection_probe_pair(compact,full,lane,lane,count);
}

inline bool reflection_cluster_same_grid(std::span<const std::byte> a,std::span<const std::byte> b) noexcept {
    // The named dummy at 296 differs in the captured cutscene.
    return a.size()==320 && b.size()==320 && std::ranges::equal(a.first(296),b.first(296)) &&
        std::ranges::equal(a.subspan(300),b.subspan(300));
}

} // namespace detroitvr
