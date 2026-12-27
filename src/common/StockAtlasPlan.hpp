#pragma once
#include "common/PrivateCameraFamily.hpp"
#include <algorithm>
#include <cmath>
#include <optional>
#include <vulkan/vulkan_core.h>
#include <glm/gtc/type_ptr.hpp>

namespace detroitvr::atlas {

struct ClipRows {
    std::array<float,4> x{}, y{};
    bool same(const ClipRows& b) const noexcept {
        for(unsigned i=0;i<4;++i)
            if(std::abs(x[i]-b.x[i])>1.e-6f || std::abs(y[i]-b.y[i])>1.e-6f) return false;
        return true;
    }
};
static_assert(sizeof(ClipRows)==32);

// Used under the existing recording gate. A whole pass typically uses
// just a handful of projections. Cache exact *queries*, not approximate
// matches: the tolerance in same() isn't transitive. Entries never move.
template<unsigned Capacity>
class ClipRowIndex {
    struct Hit {ClipRows key; unsigned index;};
    std::array<Hit,8> recent{};
    std::array<ClipRows,Capacity> rows{};
    unsigned count{},cursor{};
public:
    struct Slot {unsigned index; bool appended;};
    std::optional<Slot> find_or_append(const ClipRows& in) noexcept {
        for(unsigned i=0;i<std::min(cursor,8u);++i) {
            const auto& h=recent[(cursor-1-i)&7u];
            if(h.key.x==in.x && h.key.y==in.y) return Slot{h.index,false};
        }
        for(unsigned j=0;j<4;++j)
            if(!std::isfinite(in.x[j]) || !std::isfinite(in.y[j])) return {};
        unsigned i=0;
        while(i<count && !rows[i].same(in)) ++i;
        if(i==Capacity) return {};
        const bool fresh=i==count;
        if(fresh) rows[count++]=in;
        recent[cursor++&7u]={in,i};
        return Slot{i,fresh};
    }
};

// A parallel rig leaves the stock reversed-Z, material bias and W unchanged.
// Derive the second view in head space, without subtracting world positions
// (which can be thousands of units from the origin).
inline std::optional<ClipRows> other_eye(const stereo::PrivateCameraFamily& family,unsigned base) noexcept {
    if(base>1) return {};
    const auto& a=family.eyes[base];
    const auto& b=family.eyes[1-base];
    const auto delta=glm::make_mat4(b.view_delta.data())*glm::make_mat4(a.inverse_view_delta.data());
    for(unsigned i=0;i<4;++i) for(unsigned j=0;j<4;++j) {
        if(!std::isfinite(delta[i][j])) return {};
        if(i==3 && j<2) continue;
        if(std::abs(delta[i][j]-float(i==j))>0.00001f) return {};
    }
    if(std::abs(delta[3][0])<0.0001f || std::abs(delta[3][1])>std::abs(delta[3][0])*.25f) return {};
    const auto& l=a.projection;
    const auto& r=b.projection;
    for(unsigned i=0;i<16;++i) {
        if(!std::isfinite(l[i]) || !std::isfinite(r[i])) return {};
        if(i!=0 && i!=5 && i!=8 && i!=9 && std::abs(l[i]-r[i])>0.00001f) return {};
    }
    for(unsigned i:{1u,2u,3u,4u,6u,7u,12u,13u,15u})
        if(std::abs(l[i])>0.00001f) return {};
    if(std::abs(std::abs(l[11])-1.f)>0.00001f || std::abs(l[0])<.1f || std::abs(l[5])<.1f) return {};
    const float sx=r[0]/l[0], sy=r[5]/l[5];
    if(!(sx>.4f && sx<2.5f && sy>.4f && sy<2.5f)) return {};
    ClipRows out{{sx,0,(r[8]-sx*l[8])/l[11],r[0]*delta[3][0]},
                 {0,sy,(r[9]-sy*l[9])/l[11],r[5]*delta[3][1]}};
    for(unsigned i=0;i<4;++i) if(!std::isfinite(out.x[i]) || !std::isfinite(out.y[i])) return {};
    return out;
}

struct Tile { VkViewport viewport; VkRect2D scissor; };

// Scaleform projects using its own MVP, so clip W need not be in game
// units. Recover the view translation from the same Z/W as the depth test:
// z_ndc = P[10]/P[11] + P[14]/distance. The source is the shader's
// *output*, already in the same raster orientation as the graded world.
// Negating the Y bias again flips the two lenses' vertical separation.
// Element x[1] selects the depth tile and is never multiplied by vertex Y.
inline std::optional<ClipRows> marker_rows(const stereo::PrivateCameraFamily& family,
                                           const ClipRows& clip) noexcept {
    const auto& p=family.eyes[0].projection;
    if(!(std::abs(p[14])>1.e-7f && std::abs(p[11])>.99f)) return {};
    const float bias=p[10]/p[11];
    const float tx=clip.x[3]/p[14],ty=clip.y[3]/p[14];
    ClipRows out{{clip.x[0],1,tx,clip.x[2]-tx*bias},
                 {0,clip.y[1],ty,clip.y[2]-ty*bias}};
    for(unsigned i=0;i<4;++i)
        if(!std::isfinite(out.x[i]) || !std::isfinite(out.y[i])) return {};
    return out;
}

// Invert the clip update only for ray reconstruction. A probe lookup
// additionally needs the eye's origin in the base view, but a direction
// must never include this translation.
inline ClipRows probe_rows(const stereo::PrivateCameraFamily& family,const ClipRows& clip) noexcept {
    const auto& right=family.eyes[1].projection;
    return {{1/clip.x[0],1/clip.y[1],-clip.x[2]/clip.x[0],-clip.y[2]/clip.y[1]},
            {-clip.x[3]/right[0],-clip.y[3]/right[5],0,0}};
}

inline std::optional<std::array<Tile,2>> split_viewport(const VkViewport& v,const VkRect2D& c,
                                                      VkExtent2D target) noexcept {
    const auto w=v.width,h=std::abs(v.height),y=std::min(v.y,v.y+v.height);
    if(!target.width || !target.height || target.width>16384 || target.height>16384 ||
       !(w>=target.width*.82f && w<=target.width && h>=target.height*.82f && h<=target.height &&
         v.x>=0 && v.x+w<=target.width && y>=0 && y+h<=target.height) ||
       std::abs(w/h-16.f/9.f)>.04f || w!=std::floor(w) || v.x!=std::floor(v.x) ||
       c.offset.x<0 || c.offset.y<0 || !c.extent.width || !c.extent.height ||
       c.extent.width>16384 || c.extent.height>16384) return {};
    const auto lw=int(w)/2;
    const int begin=int(v.x),end=begin+int(w);
    const int left=std::max(c.offset.x,begin),right=std::min(c.offset.x+int(c.extent.width),end);
    if(left>=right) return {};
    std::array<Tile,2> out{};
    for(int side=0;side<2;++side) {
        auto& t=out[side];
        const int x=side ? end-lw : begin;
        t.viewport=v;
        t.viewport.x=float(x);t.viewport.width=float(lw);
        t.scissor=c;
        // Clip each half independently; never let an edge triangle bleed.
        t.scissor.offset.x=x+(left-begin)*lw/int(w);
        t.scissor.extent.width=uint32_t(x+((right-begin)*lw+int(w)-1)/int(w)-t.scissor.offset.x);
    }
    return out;
}

// The IBL shader reconstructs both rays from a single full-width quad.
// A partial desktop scissor, unlike that quad, belongs in BOTH tiles.
// Move only the scissors, and never expand outside the active render area.
enum class ReflectionClip { Full, Paired, Unverified };
inline ReflectionClip reflection_clip(const VkViewport& viewport, const VkRect2D& scissor,
                                      VkRect2D area, std::array<Tile,2>& tiles) noexcept {
    const auto end=[](int32_t x,uint32_t size) {return int64_t(x)+size;};
    if(scissor.offset.x<=viewport.x &&
       end(scissor.offset.x,scissor.extent.width)>=viewport.x+viewport.width)
        return ReflectionClip::Full;
    for(const auto& tile:tiles) {
        const auto& c=tile.scissor;
        if(!c.extent.width || !c.extent.height ||
           c.offset.x<area.offset.x || c.offset.y<area.offset.y ||
           end(c.offset.x,c.extent.width)>end(area.offset.x,area.extent.width) ||
           end(c.offset.y,c.extent.height)>end(area.offset.y,area.extent.height))
            return ReflectionClip::Unverified;
    }
    if(end(tiles[0].scissor.offset.x,tiles[0].scissor.extent.width)>tiles[1].scissor.offset.x)
        return ReflectionClip::Unverified;
    for(auto& tile:tiles) tile.viewport=viewport;
    return ReflectionClip::Paired;
}

// Detroit may draw the world into a supersampled 16:9 attachment and
// downsample before presentation. Never enlarge the presentation bounds or
// use a larger shadow map as evidence of a larger scene.
inline std::optional<std::array<Tile,2>> split_scene(const VkViewport& v,const VkRect2D& c,
                                                    VkExtent2D display,unsigned percent) noexcept {
    if(auto base=split_viewport(v,c,display)) return base;
    if(percent<=100 || percent>200 || !display.width || !display.height ||
       display.width>16384 || display.height>16384) return {};
    const float w=float(display.width)*percent*.01f,h=float(display.height)*percent*.01f;
    const float sceneW=std::min(w,h*16.f/9.f),sceneH=std::min(h,w*9.f/16.f);
    const float y=std::min(v.y,v.y+v.height);
    // Render targets may align to a compute group. Allow either a standalone
    // scene (origin zero) or a centred viewport in a scaled window.
    constexpr float tolerance=8.f;
    if(!(std::abs(v.width-sceneW)<=tolerance && std::abs(std::abs(v.height)-sceneH)<=tolerance &&
         (v.x<=tolerance || std::abs(v.x-(w-sceneW)*.5f)<=tolerance) &&
         (y<=tolerance || std::abs(y-(h-sceneH)*.5f)<=tolerance) &&
         v.x>=0 && y>=0 && v.x+v.width<=16384 && y+std::abs(v.height)<=16384)) return {};
    const VkExtent2D target{uint32_t(std::ceil(v.x+v.width)),uint32_t(std::ceil(y+std::abs(v.height)))};
    return split_viewport(v,c,target);
}
} // namespace detroitvr::atlas
