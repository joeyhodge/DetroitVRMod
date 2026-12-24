#pragma once

#include "PrivateSsrFog.hpp"

namespace detroitvr {

// Pinned shader 1717, view-coincident cluster variant. This validates the
// uploaded projection only, not the compute writers of B24/B25 or probe B54.
inline bool private_cluster_grid_lens(std::span<const std::byte> bytes,
    const stereo::Matrix4& applied_unjittered) noexcept {
    if(bytes.size()!=320 || !stereo::finite_matrix(applied_unjittered) || applied_unjittered[11]!=-1.f ||
        applied_unjittered[15]!=0.f || applied_unjittered[0]<=0.f || applied_unjittered[5]<=0.f) return false;
    const auto read=[&]<class T>(size_t at) {
        T value;
        std::memcpy(&value,bytes.data()+at,sizeof(value));
        return value;
    };
    constexpr stereo::Matrix4 identity{1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};
    constexpr size_t cluster=0;
    if(read.template operator()<stereo::Matrix4>(cluster)!=identity ||
        read.template operator()<stereo::Matrix4>(cluster+64)!=identity ||
        read.template operator()<std::array<float,4>>(cluster+256)!=std::array<float,4>{} ||
        read.template operator()<std::array<uint32_t,4>>(cluster+272)!=std::array{36u,20u,48u,720u} ||
        read.template operator()<float>(cluster+316)!=1.f ||
        read.template operator()<stereo::Matrix4>(cluster+128)!=applied_unjittered) return false;
    const auto near_plane=read.template operator()<float>(cluster+304);
    const auto inverse_near=read.template operator()<float>(cluster+308);
    const auto cluster_end=read.template operator()<float>(cluster+312);
    const auto factor=read.template operator()<float>(cluster+288);
    const auto inverse_log=read.template operator()<float>(cluster+292);
    return std::isnormal(near_plane) && near_plane>0 && std::isnormal(inverse_near) &&
        std::abs(near_plane*inverse_near-1.f)<=2e-6f && std::isnormal(cluster_end) && cluster_end>near_plane &&
        std::isnormal(factor) && factor>1.f && std::isnormal(inverse_log) && inverse_log>0.f &&
        private_camera_inverse_matches(applied_unjittered,read.template operator()<stereo::Matrix4>(cluster+192));
}

inline bool private_reflection_cluster_lens(std::span<const std::byte> bytes,
    const stereo::Matrix4& applied_unjittered) noexcept {
    return bytes.size()==1840 && private_cluster_grid_lens(bytes.subspan(1520),applied_unjittered);
}

} // namespace detroitvr
