#pragma once

#include "PrivateReflectionOptics.hpp"
#include "PrivateReflectionProbeOwnership.hpp"
#include "PrivateClusterInputs.hpp"

namespace detroitvr {

inline bool prepare_private_cluster_grid(std::span<const std::byte> source, const stereo::Matrix4& from,
    const stereo::Matrix4& to, std::span<std::byte> output) noexcept {
    const auto inv=private_inverse_eye_projection(to);
    if(output.size()!=320 || !private_cluster_grid_lens(source,from) || !private_inverse_eye_projection(from) ||
        !inv || from[10]!=to[10] || from[14]!=to[14]) return false;
    std::memmove(output.data(),source.data(),output.size());
    std::memcpy(output.data()+128,to.data(),sizeof(to));
    std::memcpy(output.data()+192,inv->data(),sizeof(*inv));
    return true;
}

// Both probe shaders read slot zero even for the right eye. This is a local-
// to-view transform; the reflection shader consumes its inverse. Never write
// the other slot, padding, extents, or inactive (often uninitialized) rows.
inline bool prepare_private_cluster_inputs(const PrivateClusterInputs& source, uint8_t pass,
    const stereo::PrivateCameraFamily& family, uint32_t eye, PrivateClusterInputs& output) {
    if(pass<1 || pass>6 || eye>=family.eyes.size()) return false;
    const auto& from=family.authored.projection;
    const auto& applied=family.eyes[eye];
    const auto& to=applied.unjittered_projection;
    if(!stereo::rigid_view_matrix(applied.view_delta) ||
        !private_camera_inverse_matches(applied.view_delta,applied.inverse_view_delta)) return false;

    const uint32_t type=(pass-1)%3, step=pass>3 ? 2u : 1u, mip=step-1;
    const auto header=reflection_operand<std::array<uint32_t,16>>(source.fill,0);
    if(header[0]!=36/step || header[1]!=20/step || header[2]!=48/step || header[4]!=step ||
        header[5]!=step || header[6]!=step || header[7]!=mip || header[8]!=type ||
        header[9]>std::array{512u,128u,819u}[type] || header[10]!=1000000 || header[11] ||
        header[12] || header[13]!=mip || header[14] || header[15] ||
        source.probes.size()!=(type==1 ? cluster_probe_bytes : 0u)) return false;
    auto next=source;
    const auto put=[](auto& bytes,size_t offset,const auto& v){std::memcpy(bytes.data()+offset,&v,sizeof(v));};
    if(!prepare_private_cluster_grid(source.grid,from,to,next.grid)) return false;
    // Width at each native Z boundary is proportional to the diagonal of
    // a fine XY cell at unit depth. Keep the game's special last Z boundary.
    const auto diagonal=[](const auto& p) {return std::hypot(2.f/(36*p[0]),2.f/(20*p[5]));};
    const auto ratio=diagonal(to)/diagonal(from);
    float previous{};
    for(size_t i=0;i<header[2];++i) {
        const auto width=reflection_operand<float>(source.fill,64+i*4);
        const auto adjusted=width*ratio;
        if(!std::isfinite(adjusted) || !(adjusted>previous)) return false;
        put(next.fill,64+i*4,adjusted);previous=adjusted;
    }
    if(type==1) for(size_t i=0;i<header[9];++i) {
        const auto offset=i*cluster_probe_stride;
        const auto a=reflection_operand<stereo::Matrix4>(source.probes,offset);
        const auto e=reflection_operand<std::array<float,4>>(source.probes,offset+128);
        if(!stereo::finite_matrix(a) || !std::ranges::all_of(e,[](float v){return std::isfinite(v);}) ||
            !(e[0]>0 && e[1]>0 && e[2]>0)) return false;
        stereo::Matrix4 transformed{};
        for(size_t c=0;c<4;++c) for(size_t r=0;r<4;++r) for(size_t k=0;k<4;++k)
            transformed[c*4+r]+=applied.view_delta[k*4+r]*a[c*4+k];
        if(!stereo::finite_matrix(transformed)) return false;
        put(next.probes,offset,transformed);
    }
    output=std::move(next);
    return true;
}

} // namespace detroitvr
