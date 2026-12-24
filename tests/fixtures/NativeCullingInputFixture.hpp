#pragma once

#include "engine/NativeCameraCullingPlan.hpp"
#include "engine/NativeCameraVisibility.hpp"

#include <cstring>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/gtc/type_ptr.hpp>

namespace detroitvr::testfixtures {
struct DerivedCameraReader {
    uint64_t viewport{},object{};
    stereo::Matrix4 view{},projection{},cached{};
    std::array<float,2> clip{},limits{};
    bool missing_far{};
    DerivedCameraReader(uint64_t vp,uint64_t list,const NativeCullingScratch& scratch)
        :viewport(vp),object(list),view(scratch.result()->view),projection(scratch.result()->projection),
         cached(projection),clip(scratch.viewport_clip()),limits(clip) {}
    bool operator()(uint64_t address,void* p,size_t n) const {
        auto copy=[&](const auto& value) {
            if(n!=sizeof(value)) return false;
            std::memcpy(p,&value,n);return true;
        };
        if(address==viewport+0x16f0) return copy(view);
        if(address==viewport+0x1730) return copy(projection);
        if(address==viewport+0x1950) return copy(clip[0]);
        if(address==viewport+0x1958) return !missing_far && copy(clip[1]);
        if(address==object+0x4e0) return copy(cached);
        if(address==object+0x520) return copy(limits);
        return false;
    }
};

inline stereo::Matrix4 matrix(const glm::mat4& m) {
    stereo::Matrix4 result;std::memcpy(result.data(),glm::value_ptr(m),64);return result;
}
template<class Buffer,class T> void put(Buffer& b,size_t at,const T& value) {
    std::memcpy(b.data()+at,&value,sizeof(value));
}
struct NativeCullingFixture {NativeCameraCullingInput input;PrivateCameraMapping mapping;};
inline std::shared_ptr<NativeCameraVisibility> mock_native_visibility(
    const NativeCameraPreparations::Snapshot& p,const NativeCameraOwnership::Identity& selected,bool fast=true) {
    NativeCullingSnapshot s;s.selection=selected;s.sequence=1;s.path=NativeCullingSnapshot::Path::PreVisibility;
    s.preparation=p;s.component=p->state.component;s.settings=p->state.settings;s.fast_path=fast ? 1 : 0;
    s.history_reset_signal=p->state.history_reset;s.native_stereo=p->state.native_stereo;
    s.native_view=p->state.native_view;s.native_projection=p->state.native_projection;
    s.component_frustum=p->state.component_frustum;s.primary_frustum=p->state.primary_frustum;
    if(!fast) return NativeCameraVisibility::begin(std::move(s));
    NativeCameraWorkerDrain::Owner owner{selected.frontend,selected.camera,p->state.component,
        600,601,602,selected.frame_scope,selected.camera_lifetime,p->thread,selected.cpu_frame,0,0,0,true};
    auto workers=std::make_shared<NativeCameraWorkerDrain>(owner);
    using Boundary=NativeCameraWorkerDrain::Boundary;
    if(!workers->completed(Boundary::PreVisibility,true) || !workers->completed(Boundary::PrimaryAppend,true) ||
        !workers->finish(owner)) return {};
    return NativeCameraVisibility::begin(std::move(s),std::move(workers));
}
inline NativeCullingFixture native_culling_fixture(size_t index=0) {
    NativeCullingFixture f;auto& input=f.input;
    input.source={0x30000000,11,12,0,0x10006000,uint32_t(23444+index),15,16};
    input.preparation=17+index;input.thread=18;input.component=0x31000000;input.settings=0x32000000;
    input.primary_frustum=input.source.camera+0x13a0;
    input.display={0x51000000,input.source.frontend,52,53,54,55,56,input.source.camera,57,input.source.cpu_frame,58,input.component};
    input.environment={0x140000000,input.display.display,1,1.0f,static_cast<uint8_t>(index&1),{},
        matrix(glm::mat4{1})};
    input.environment.display_scale=std::array{0.5f,1.0f,1.7f,1.25f}[index%4];
    input.unused_first=std::array<uint64_t,4>{0,1,UINT64_MAX,input.settings+0x1210}[index%4];
    input.culling_return=input.environment.module+0x16b829;
    input.original_aspect=16.0f/9;input.original_vertical_fov=0.75f;
    input.component_bytes.fill(std::byte{0x5a});input.settings_bytes.fill(std::byte{0x96});
    input.component_bytes[0x192]=std::byte{static_cast<uint8_t>((index>>1)&1)};
    input.component_bytes[0x450]=std::byte{};input.settings_bytes[0x83]=std::byte{};
    input.settings_bytes[0x85]=std::byte{static_cast<uint8_t>(index&1)};
    put(input.component_bytes,0x194,0.2f);put(input.component_bytes,0x198,333.0f);
    for(auto offset:{0x1c8,0x1ec,0x56c}) put(input.component_bytes,offset,1.0f);
    for(auto offset:{0x1f0,0x1f4,0x1f8,0x1fc,0x3ec,0x3f0}) put(input.component_bytes,offset,0.25f);
    if(index&4) input.component_far_override=37.0f;
    input.environment.component_far_override=input.component_far_override;
    glm::mat4 p{0};p[0][0]=(index&4) ? -1.4f : 1.4f;p[1][1]=(index&2) ? -2.5f : 2.5f;
    p[2][2]=0.00001f;p[2][3]=-1;p[3][2]=0.1f;p[2][0]=0.04f;p[2][1]=-0.02f;
    auto jittered=p;jittered[2][0]-=0.004f;jittered[2][1]+=0.003f;
    auto previous_jittered=p;previous_jittered[2][0]+=0.002f;previous_jittered[2][1]-=0.001f;
    auto world=glm::translate(glm::mat4{1},glm::vec3{11.7f,1.5f,-4.0f-float(index)*0.1f});
    world=glm::rotate(world,0.4f+float(index)*0.01f,glm::vec3{0,1,0});
    const auto previous=glm::translate(world,glm::vec3{-0.1f,0,0.04f});
    input.renderer_sources={matrix(p),matrix(jittered),matrix(p),matrix(previous_jittered),matrix(glm::inverse(world)),matrix(glm::inverse(previous))};
    auto pose=std::make_shared<CameraRenderPose>();
    pose->session_epoch=1;pose->space_epoch=2;pose->sequence=index+1;pose->display_time=123456+index;pose->schedule=99+index;
    pose->flags=XR_VIEW_STATE_POSITION_VALID_BIT|XR_VIEW_STATE_ORIENTATION_VALID_BIT;
    const auto q=glm::quat{glm::vec3{float(index)*0.007f,0.12f+float(index)*0.01f,-float(index)*0.004f}};
    for(size_t eye{};eye<2;++eye) {
        auto& v=pose->views[eye];v.type=XR_TYPE_VIEW;
        const auto point=glm::vec3{0.1f,0.03f,-0.08f}+q*glm::vec3{eye ? 0.032f : -0.032f,0,0};
        pose->relative_poses[eye]={{q.x,q.y,q.z,q.w},{point.x,point.y,point.z}};
        v.pose=pose->relative_poses[eye];v.pose.position.y+=1.7f;
        v.fov=eye ? XrFovf{-1.0f,0.8f,0.85f,-0.7f} : XrFovf{-0.8f,1.0f,0.85f,-0.7f};
    }
    input.pose=std::move(pose);
    auto basis=glm::rotate(glm::mat4{1},0.4f,glm::vec3{0,1,0});
    if(index&16) basis=glm::scale(basis,glm::vec3{1,1,-1});
    f.mapping={matrix(basis),(index&8) ? 100.0f : 1.0f,stereo::CameraProjectionPolicy::RuntimeFov};
    return f;
}

// Real paused-game bytes with deliberately synthetic pose/lifetime identities
// for OFFLINE math tests. These records cannot issue a live native/GPU receipt.
inline NativeCullingFixture frozen_native_culling_fixture(const std::filesystem::path& directory,size_t index) {
    const auto load=[&]<class T>(const char* name) {
        T value{};const auto path=directory/name;
        if(std::filesystem::file_size(path)!=sizeof(value)) throw std::runtime_error("Frozen native fixture size mismatch");
        std::ifstream stream(path,std::ios::binary);
        if(!stream.read(reinterpret_cast<char*>(&value),sizeof(value))) throw std::runtime_error("Frozen native fixture read failed");
        return value;
    };
    const auto meta=load.template operator()<std::array<uint64_t,7>>("metadata.bin");
    const auto environment=load.template operator()<std::array<std::byte,112>>("environment.bin");
    const auto viewport=load.template operator()<std::array<std::byte,0x2800>>("viewport.bin");
    const auto get=[&]<class T>(const auto& buffer,size_t offset) {
        T value{};std::memcpy(&value,buffer.data()+offset,sizeof(value));return value;
    };
    auto f=native_culling_fixture(index);auto& in=f.input;
    in.component_bytes=load.template operator()<decltype(in.component_bytes)>("component.bin");
    in.settings_bytes=load.template operator()<decltype(in.settings_bytes)>("settings.bin");
    in.source.frontend=meta[2];in.source.camera=meta[5];in.source.cpu_frame=static_cast<uint32_t>(meta[6]);
    in.component=meta[3];in.settings=meta[4];in.primary_frustum=in.source.camera+0x13a0;
    in.display.frontend=meta[2];in.display.camera=meta[5];in.display.cpu_frame=in.source.cpu_frame;in.display.display=meta[1];
    in.display.component=in.component;
    in.environment={meta[0],meta[1],get.template operator()<uint64_t>(environment,16),
        get.template operator()<float>(environment,32),get.template operator()<uint64_t>(environment,24),{},
        get.template operator()<stereo::Matrix4>(environment,48)};
    if(get.template operator()<uint32_t>(environment,36))
        in.environment.component_far_override=get.template operator()<float>(environment,40);
    in.component_far_override=in.environment.component_far_override;
    in.culling_return=meta[0]+0x16b829;
    in.original_aspect=get.template operator()<float>(in.component_bytes,0x1a4);
    in.original_vertical_fov=get.template operator()<float>(in.component_bytes,0x19c);
    constexpr std::array<size_t,6> offsets{0x1090,0x1250,0x1150,0x12d0,0x1d0,0xf90};
    for(size_t i{};i<offsets.size();++i) in.renderer_sources[i]=get.template operator()<stereo::Matrix4>(viewport,offsets[i]);
    return f;
}
} // namespace detroitvr::testfixtures
