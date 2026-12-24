#pragma once

#include "QuanticShaderContract.hpp"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstring>

namespace detroitvr {

inline constexpr uint32_t quantic_scene_color_binding(QuanticSceneColorShader program) noexcept {
    switch(program) {
    case QuanticSceneColorShader::SsrComposite: return 5;
    case QuanticSceneColorShader::DepthOfFieldFinish: return 2;
    case QuanticSceneColorShader::MotionBlurFinish:
    case QuanticSceneColorShader::SsrTileDilation:
    case QuanticSceneColorShader::SsrFilter:
    case QuanticSceneColorShader::SsrResetColor:
    case QuanticSceneColorShader::SsrResetTiles:
    case QuanticSceneColorShader::BloomComposite:
    case QuanticSceneColorShader::ViewportGrade: return 0;
    default: return UINT32_MAX;
    }
}

// Set 0 sampled-image operands of the exact-hash SPIR-V programs.
// Branch-specific reads are included; this is not a per-pixel access trace.
inline constexpr uint32_t quantic_scene_color_image_mask(QuanticSceneColorShader program) noexcept {
    switch(program) {
    // B1 is declared in the descriptor set, but shader 702 does not read it.
    case QuanticSceneColorShader::SsrComposite: return 0xfd;
    case QuanticSceneColorShader::SsrTileDilation: return 1;
    case QuanticSceneColorShader::SsrFilter: return 0x0f;
    case QuanticSceneColorShader::SsrResetColor:
    case QuanticSceneColorShader::SsrResetTiles: return 0x31;
    case QuanticSceneColorShader::MotionBlurFinish: return 0x7f;
    case QuanticSceneColorShader::DepthOfFieldFinish: return 0x3f;
    case QuanticSceneColorShader::BloomComposite: return 0x07;
    case QuanticSceneColorShader::ViewportGrade: return 0x1f;
    default: return 0;
    }
}

inline bool quantic_full_scene_color_dispatch(QuanticSceneColorShader program,
    std::span<const std::byte> constants, uint32_t width, uint32_t height,
    std::array<uint32_t,3> groups) noexcept {
    if(!width || !height || width>65535u*8 || height>65535u*8 ||
        groups[0]>65535 || groups[1]>65535 || groups[2]!=1) return false;
    const auto rounded=std::array<uint32_t,3>{(width+7)/8,(height+7)/8,1};
    const std::array<int32_t,4> expected{0,0,static_cast<int32_t>(width),static_cast<int32_t>(height)};
    std::array<int32_t,4> viewport{};
    switch(program) {
    case QuanticSceneColorShader::SsrTileDilation:
        if(width!=120 || height!=68 || constants.size()!=32 || groups!=rounded) return false;
        std::memcpy(viewport.data(),constants.data(),16);
        return viewport==std::array<int32_t,4>{120,68,120,68};
    case QuanticSceneColorShader::SsrFilter: {
        if(width!=960 || height!=540 || constants.size()!=112 || groups!=rounded) return false;
        std::array<float,2> size{};
        std::memcpy(size.data(),constants.data(),8);
        std::memcpy(viewport.data(),constants.data()+64,16);
        return size==std::array{960.0f,540.0f} && viewport==std::array<int32_t,4>{1,1,2,2};
    }
    case QuanticSceneColorShader::SsrComposite: {
        // B52 starts with origin XY and viewport size XY. Bounds are
        // tested before the store; the normal branches add the origin to
        // the invocation coordinate. The fringe visualization skips B3.
        if(constants.size()<96 || groups!=rounded) return false;
        std::memcpy(viewport.data(),constants.data(),16);
        std::array<int32_t,2> modes{};
        std::memcpy(modes.data(),constants.data()+64,8);
        return viewport==expected && (modes[0]==0 || modes[0]==1) && !modes[1];
    }
    case QuanticSceneColorShader::BloomComposite: {
        // b52+32 is minXY/maxXY. The scene term at b0 is scaled by a
        // luminance floor, then added to the separate bloom input.
        if(constants.size()<64 || groups!=rounded) return false;
        std::memcpy(viewport.data(),constants.data()+32,16);
        float floor{};
        std::memcpy(&floor,constants.data()+48,4);
        return viewport==expected && std::isfinite(floor) && floor>0;
    }
    case QuanticSceneColorShader::ViewportGrade: {
        // Unlike bloom, b52+32 is offsetXY/sizeXY. Zero offset is required
        // for a complete one-to-one output. Mire modes can replace the scene.
        // Captured grade dispatch uses floor(size/8)+1; payload size guards
        // every store, so an aligned axis may have one wholly inactive group.
        const auto padded=std::array<uint32_t,3>{width/8+1,height/8+1,1};
        if(constants.size()<144 || (groups!=rounded && groups!=padded)) return false;
        std::memcpy(viewport.data(),constants.data()+32,16);
        int32_t mire{};
        std::memcpy(&mire,constants.data()+48,4);
        return viewport==expected && mire==0;
    }
    case QuanticSceneColorShader::MotionBlurFinish: {
        // Both branch exits store at GlobalInvocationID after the _viWorkSizes guard.
        if(constants.size()!=112 || groups!=rounded) return false;
        std::array<int32_t,2> work{};
        std::memcpy(work.data(),constants.data()+16,8);
        return work==std::array{expected[2],expected[3]};
    }
    case QuanticSceneColorShader::DepthOfFieldFinish: {
        // Unconditional store with no bounds guard. No overdispatch is allowed.
        if(constants.size()!=2816 || width%8 || height%8 || groups!=rounded) return false;
        std::array<int32_t,2> work{};
        std::memcpy(work.data(),constants.data()+96,8);
        return work==std::array{expected[2],expected[3]};
    }
    default: return false;
    }
}

} // namespace detroitvr
