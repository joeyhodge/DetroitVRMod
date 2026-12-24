#pragma once

#include "PrivateCameraFamily.hpp"
#include "PrivateReflectionLens.hpp"
#include "PrivateSssCamera.hpp"

namespace detroitvr {

struct PrivateReflectionOptics {
    std::array<std::byte,192> reflection;
    std::array<std::byte,48> sss;
    std::array<std::byte,560> fog_common;
    std::array<std::byte,4096> fog_pass;
};

inline std::optional<stereo::Matrix4> private_inverse_eye_projection(const stereo::Matrix4& p) noexcept {
    if(!stereo::finite_matrix(p) || p[0]<=1e-4f || p[5]<=1e-4f || p[10]<0 || p[11]!=-1 || p[14]<=1e-4f)
        return {};
    for(size_t i{};i<p.size();++i) if(i!=0 && i!=5 && i!=8 && i!=9 && i!=10 && i!=11 && i!=14 && p[i]!=0) return {};
    const stereo::Matrix4 out{1.f/p[0],0,0,0, 0,1.f/p[5],0,0,
        0,0,0,1.f/p[14], p[8]/p[0],p[9]/p[5],-1,p[10]/p[14]};
    return private_camera_inverse_matches(p,out) ? std::optional(out) : std::nullopt;
}

// Value transforms for exactly the pinned reflection/SSS/fog shaders. The
// caller still owns the actual submitted binding, eye and input images.
inline bool prepare_private_reflection_optics(const PrivateReflectionOptics& original,
    const stereo::PrivateCameraFamily& cameras,uint32_t eye,PrivateReflectionOptics& output) noexcept {
    if(eye>=cameras.eyes.size() || !stereo::rigid_view_matrix(cameras.authored.view)) return false;
    const auto& applied=cameras.eyes[eye];
    const auto& authored=cameras.authored;
    const auto inv_jittered=private_inverse_eye_projection(applied.projection);
    const auto inv_unjittered=private_inverse_eye_projection(applied.unjittered_projection);
    if(!inv_jittered || !inv_unjittered || !stereo::rigid_view_matrix(applied.inverse_view)) return false;
    for(const auto* p:{&authored.projection,&cameras.authored_jittered_projection,&applied.unjittered_projection})
        if((*p)[10]!=applied.projection[10] || (*p)[14]!=applied.projection[14] || (*p)[11]!=-1 || (*p)[15]!=0) return false;

    const auto reflection=private_reflection_lens(original.reflection);
    const auto sss=private_sss_camera(original.sss);
    const auto fog=private_ssr_fog_camera(original.fog_common,original.fog_pass,{30,17,64});
    if(!reflection || !sss || !fog) return false;
    const float far_plane=reflection->far_plane;
    if((!reflection->matches(cameras.authored_jittered_projection,far_plane) &&
        !reflection->matches(applied.projection,far_plane)) ||
        (!sss->matches(cameras.authored_jittered_projection,far_plane) &&
        !sss->matches(applied.projection,far_plane))) return false;
    std::array<float,2> sss_depth;
    std::memcpy(sss_depth.data(),original.sss.data()+32,sizeof(sss_depth));
    // Detroit rounds the SSS near-depth coefficient separately from P.
    const auto near_coefficient=applied.projection[14];
    if(sss_depth[0]!=applied.projection[10] || !std::isfinite(sss_depth[1]) ||
        (sss_depth[1]!=near_coefficient && sss_depth[1]!=std::nextafter(near_coefficient,sss_depth[1]))) return false;

    // The fog producer's P is unjittered, unlike the reflection inverse P.
    // Its view/position may already have been updated by native placement.
    if(!private_camera_inverse_matches(authored.projection,fog->inverse_projection) &&
        !private_camera_inverse_matches(applied.unjittered_projection,fog->inverse_projection)) return false;
    const auto& v=authored.view;
    stereo::Matrix4 authored_inverse{v[0],v[4],v[8],0,v[1],v[5],v[9],0,v[2],v[6],v[10],0,0,0,0,1};
    for(size_t row{};row<3;++row)
        authored_inverse[12+row]=-(authored_inverse[row]*v[12]+authored_inverse[4+row]*v[13]+authored_inverse[8+row]*v[14]);
    const auto matches_view=[&](const stereo::Matrix4& inverse_view) {
        auto check=*fog;
        check.inverse_projection=*inv_unjittered;
        return private_ssr_fog_matches(check,applied.unjittered_projection,inverse_view);
    };
    if(!matches_view(authored_inverse) && !matches_view(applied.inverse_view)) return false;

    auto next=original;
    const auto put=[](auto& bytes,size_t offset,const auto& value) {
        std::memcpy(bytes.data()+offset,&value,sizeof(value));
    };
    put(next.reflection,size_t(reflection->lane)*sizeof(stereo::Matrix4),*inv_jittered);
    put(next.sss,44,std::abs(applied.projection[5]));
    put(next.fog_common,64,*inv_unjittered);
    put(next.fog_pass,192,applied.inverse_view);
    const std::array position{applied.inverse_view[12],applied.inverse_view[13],applied.inverse_view[14],applied.inverse_view[15]};
    put(next.fog_pass,1696,position);
    output=next;
    return true;
}

} // namespace detroitvr
