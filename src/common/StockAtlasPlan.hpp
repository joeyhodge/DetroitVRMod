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

// Supply the full focal lengths and centres for the pre-projection XY.
// Translation is from the base view to the other eye, not a second handoff.
inline std::array<ClipRows,2> billboard_rows(const stereo::PrivateCameraFamily& family,
                                             const ClipRows& right) noexcept {
    const auto& l=family.eyes[0].projection;
    const auto& r=family.eyes[1].projection;
    ClipRows a{{l[0],-1,l[8]/l[11],0},{0,l[5],l[9]/l[11],0}};
    auto b=right;
    b.x[0]=r[0];
    b.y[1]=r[5];
    b.x[1]=1;
    b.x[2]=r[8]/r[11];
    b.y[2]=r[9]/r[11];
    return {a,b};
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

// Scissors are in framebuffer coordinates, while the aperture vertices use
// clipRight = scale*clipLeft + bias*W + translation. Bound 1/W over the
// entire Vulkan depth interval, not just one guessed mirror distance.
inline float inverse_near(const std::array<float,16>& p) noexcept {
    if(!(std::abs(p[11])>.99f && std::abs(p[14])>1.e-7f)) return 0;
    const float farBias=p[10]/p[11];
    const float limit=std::max(-farBias/p[14],(1.f-farBias)/p[14]);
    return std::isfinite(limit) && limit>0 ? limit : 0;
}

// Use only for the portal silhouette or a read-only IBL stencil that
// excludes the background. Those tests, not the box, own the exact shape.
// Leave a clipped edge open: the other lens can see beyond the base view.
inline bool project_aperture(const VkViewport& v,const VkRect2D& c,VkRect2D area,
                             const ClipRows& rows,float maxInvW,std::array<Tile,2>& tiles) noexcept {
    if(!(maxInvW>0 && std::isfinite(maxInvW)) || rows.x[1]!=0 || rows.y[0]!=0 ||
       !c.extent.width || !c.extent.height || c.offset.x<0 || c.offset.y<0 ||
       area.offset.x<0 || area.offset.y<0) return false;
    const auto axis=[&](float start,float size,int32_t from,uint32_t length,float base,float span,
                        int32_t bound,uint32_t extent,float scale,float bias,float translation,
                        int32_t& offset,uint32_t& count) {
        const double low=std::min(start,start+size),len=std::abs(size);
        const double dst=std::min(base,base+span),w=std::abs(span);
        if(!(low>=0 && len>0 && low+len<=16384 && dst>=0 && w>0 && dst+w<=16384 &&
             scale>.4f && scale<2.5f && std::isfinite(bias) && std::isfinite(translation) &&
             double(from)<low+len && double(from)+length>low)) return false;
        const double sign=size<0 ? -1. : 1.;
        const double drift=sign*translation*maxInvW;
        const auto map=[&](double t,double delta) {
            return dst+.5*w*(1.+scale*(2.*(t-low)/len-1.)+sign*bias+delta);
        };
        const double lo=from<=low ? dst : std::floor(map(from,std::min(0.,drift)));
        const double hi=double(from)+length>=low+len ? dst+w :
            std::ceil(map(double(from)+length,std::max(0.,drift)));
        const double a=std::max({lo,std::floor(dst),double(bound)});
        const double b=std::min({hi,std::ceil(dst+w),double(bound)+extent});
        if(!(a<b)) return false;
        offset=int32_t(a);count=uint32_t(b-a);
        return true;
    };
    const auto& r=tiles[1].viewport;
    VkRect2D out{};
    if(!axis(v.x,v.width,c.offset.x,c.extent.width,r.x,r.width,area.offset.x,area.extent.width,
             rows.x[0],rows.x[2],rows.x[3],out.offset.x,out.extent.width) ||
       !axis(v.y,v.height,c.offset.y,c.extent.height,r.y,r.height,area.offset.y,area.extent.height,
             rows.y[1],rows.y[2],rows.y[3],out.offset.y,out.extent.height) ||
       int64_t(tiles[0].scissor.offset.x)+tiles[0].scissor.extent.width>out.offset.x) return false;
    tiles[1].scissor=out;
    return true;
}

// The engine's scissor can be in the authored camera, before head motion.
// Union it with its eight projected frustum corners, never shrink or cross
// a tile. Only a verified stencil silhouette can bound this extra coverage.
inline bool expand_portal(const VkViewport& v,VkRect2D clip,VkRect2D area,
                          const std::array<stereo::Matrix4,2>& delta,
                          const std::array<Tile,2>& eyes,std::array<Tile,2>& target) noexcept {
    if(!area.extent.width || !area.extent.height || !clip.extent.width || !clip.extent.height ||
       !(v.width>0 && std::abs(v.height)>0) || area.offset.x<0 || area.offset.y<0) return false;
    auto next=target;
    bool changed=false;
    for(unsigned i=0;i<2;++i) {
        const auto& t=eyes[i].viewport;
        const auto m=glm::make_mat4(delta[i].data());
        if(!(t.width>0 && std::abs(t.height)>0) || !(std::abs(glm::determinant(m))>1e-7f)) return false;
        const float x0=std::max(t.x,float(area.offset.x));
        const float x1=std::min(t.x+t.width,float(area.offset.x)+area.extent.width);
        const float y0=std::max(std::min(t.y,t.y+t.height),float(area.offset.y));
        const float y1=std::min(std::max(t.y,t.y+t.height),float(area.offset.y)+area.extent.height);
        auto& c=next[i].scissor;
        float a=float(c.offset.x),b=a+c.extent.width,h=float(c.offset.y),k=h+c.extent.height;
        if(!(a>=x0 && b<=x1 && h>=y0 && k<=y1 && a<b && h<k && b<=16384 && k<=16384)) return false;
        // project_aperture replaces the right rectangle. Keep the original
        // tile-local extent too: at the sink these two boxes can be disjoint.
        const auto& original=eyes[i].scissor;
        if(!original.extent.width || !original.extent.height) return false;
        a=std::min(a,float(original.offset.x));h=std::min(h,float(original.offset.y));
        b=std::max(b,float(original.offset.x)+original.extent.width);
        k=std::max(k,float(original.offset.y)+original.extent.height);
        std::array<glm::vec4,8> corners{};
        constexpr float front=1.e-4f;
        auto include=[&](const glm::vec4& q) {
            const float u=t.x+.5f*t.width*(q.x/q.w+1),w=t.y+.5f*t.height*(q.y/q.w+1);
            if(!std::isfinite(u) || !std::isfinite(w)) return false;
            a=std::min(a,u);b=std::max(b,u);h=std::min(h,w);k=std::max(k,w);
            return true;
        };
        unsigned visible{};
        for(unsigned p=0;p<8;++p) {
            const float x=float(clip.offset.x)+((p&1) ? clip.extent.width : 0);
            const float y=float(clip.offset.y)+((p&2) ? clip.extent.height : 0);
            const auto q=m*glm::vec4{2*(x-v.x)/v.width-1,2*(y-v.y)/v.height-1,float(p>>2),1};
            if(!std::isfinite(q.w) || !std::isfinite(q.x) || !std::isfinite(q.y)) return false;
            corners[p]=q;
            if(q.w>=front) {
                if(!include(q)) return false;
                ++visible;
            }
        }
        // Clipping a moving aperture at the eye plane creates additional
        // vertices along its twelve edges. Don't revert to the flat scissor
        // just because one corner passed behind the eye.
        if(!visible) return false;
        if(visible!=8) for(unsigned p=0;p<8;++p) for(unsigned axis:{1u,2u,4u}) {
            if(p&axis) continue;
            const auto& from=corners[p];
            const auto& to=corners[p|axis];
            if((from.w>=front)==(to.w>=front)) continue;
            auto q=from+(to-from)*((front-from.w)/(to.w-from.w));
            q.w=front;
            if(!include(q)) return false;
        }
        const auto l=int32_t(std::max(std::ceil(x0),std::floor(a)));
        const auto r=int32_t(std::min(std::floor(x1),std::ceil(b)));
        const auto top=int32_t(std::max(std::ceil(y0),std::floor(h)));
        const auto bottom=int32_t(std::min(std::floor(y1),std::ceil(k)));
        if(l>=r || top>=bottom) return false;
        changed|=c.offset.x!=l || c.offset.y!=top || c.extent.width!=uint32_t(r-l) ||
                 c.extent.height!=uint32_t(bottom-top);
        c={{l,top},{uint32_t(r-l),uint32_t(bottom-top)}};
    }
    if(!changed || int64_t(next[0].scissor.offset.x)+next[0].scissor.extent.width>next[1].scissor.offset.x)
        return false;
    target=next;
    return true;
}

// The aperture mask and its lighting pass must agree on partial coverage,
// including a scissor cropped only at the bottom of an inverted viewport.
inline bool scissor_covers(const VkViewport& v,const VkRect2D& c,bool checkHeight) noexcept {
    return c.offset.x<=v.x && int64_t(c.offset.x)+c.extent.width>=v.x+v.width &&
           (!checkHeight || (c.offset.y<=std::min(v.y,v.y+v.height) &&
            int64_t(c.offset.y)+c.extent.height>=std::max(v.y,v.y+v.height)));
}

// The IBL shader reconstructs both rays from a single full-width quad.
// A partial desktop scissor, unlike that quad, belongs in BOTH tiles.
// Move only the scissors, and never expand outside the active render area.
enum class ReflectionClip { Full, Paired, Projected, Unverified };
inline ReflectionClip reflection_clip(const VkViewport& viewport, const VkRect2D& scissor,
                                      VkRect2D area, std::array<Tile,2>& tiles,
                                      const ClipRows* rows=nullptr,float maxInvW=0) noexcept {
    const auto end=[](int32_t x,uint32_t size) {return int64_t(x)+size;};
    if(scissor_covers(viewport,scissor,rows!=nullptr)) return ReflectionClip::Full;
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
    const bool projected=rows && project_aperture(viewport,scissor,area,*rows,maxInvW,tiles);
    for(auto& tile:tiles) tile.viewport=viewport;
    return projected ? ReflectionClip::Projected : ReflectionClip::Paired;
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
