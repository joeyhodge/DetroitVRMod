#pragma once

#include "runtime/StockFraming.hpp"
#include "engine/StockNativePrompts.hpp"

#include <vulkan/vulkan_core.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>

namespace detroitvr {

// The captured Scaleform programs with a cpos/depth test are world markers.
// Markers never take the screen-space resize or subtitle path.
enum class StockHudKind : uint8_t { None, Screen, Strip, Marker, CachedStrip };

inline StockHudKind stock_hud_kind(uint64_t vs, uint64_t fs, bool native=false) noexcept {
    if(vs==0x684ded5403a9d805ULL && fs==0x50f4277d81062b5aULL) return StockHudKind::Strip;
    // GFXReconstruct 45385, sh23222 + sh23503. This single-sampler
    // composite needs an independent glyph and same-pair check at draw time.
    if(vs==0x684ded5403a9d805ULL && fs==0x5c64fa4ad3a43674ULL) return StockHudKind::CachedStrip;
    // The cutscene capture also uses unmodulated texture and solid-colour
    // variants of the depth-tested Scaleform program (126797/126802).
    // Include the backplates when adjusting separate-eye text as well.
    if((vs==0x2ec882adc667363fULL && fs==0xe7b640a029214777ULL) ||
       (vs==0x88f62a3735e712bcULL && fs==0xa811efadd5240e65ULL))
        return StockHudKind::Marker;
    // Match mesh, glyph, fill and instanced siblings by complete interface,
    // not input device or draw count. Ordinary 2D quads must stay flat.
    if(native && native_prompt_program(vs,fs)) return StockHudKind::Marker;
    if((fs==0x41cc8a48b6524096ULL && (vs==0x04475d06f03601fbULL || vs==0x85a956f2588475abULL)) ||
       (fs==0x073260b4288a68c7ULL && vs==0x758a0c02bd1b4b5dULL) ||
       (fs==0xc9ae00974ca4d372ULL && vs==0x268980017befdd97ULL))
        return StockHudKind::Marker;
    if((fs==0x7e80b2ba18f48b3aULL && (vs==0xc548fb16ffcad58bULL || vs==0x2aa06aa42d535fdeULL)) ||
       (fs==0xf7a7fcf2eb5d5c10ULL && (vs==0xcac1bf972a2d665bULL || vs==0x9cd5ccf2c0ca83acULL)) ||
       (fs==0x80e5882326a4dd23ULL && (vs==0xbe3c4cd625e3be82ULL || vs==0xfa21074d44bf8abdULL)) ||
       (fs==0x2cc1b6a16f650e0eULL && vs==0x94aa7744014bafc4ULL) ||
       (fs==0xba6dd4e8891e99faULL && vs==0xdeaca1dc460ed958ULL))
        return StockHudKind::Screen;
    return StockHudKind::None;
}

// A few UI variants leave stencil enabled with no test and no writes. Do
// not mistake them for stencil writers or for draws gated on a mask.
inline bool stock_inert_stencil(const VkPipelineDepthStencilStateCreateInfo& state) noexcept {
    if(!state.stencilTestEnable) return true;
    const auto inert=[](const VkStencilOpState& f) {
        return f.compareOp==VK_COMPARE_OP_ALWAYS && f.passOp==VK_STENCIL_OP_KEEP &&
               f.failOp==VK_STENCIL_OP_KEEP && f.depthFailOp==VK_STENCIL_OP_KEEP;
    };
    return inert(state.front) && inert(state.back);
}
// A cpos mask and its ink in the graded HUD pass use a one-level stencil clip.
// Do not turn a generic stencil-enabled Scaleform pipeline into a marker.
enum class StockPromptClip : uint8_t { None, Mask, Ink };
inline StockPromptClip stock_prompt_clip(const VkGraphicsPipelineCreateInfo& p) noexcept {
    const auto* z=p.pDepthStencilState;
    const auto* c=p.pColorBlendState;
    if(!z || !z->stencilTestEnable || z->depthBoundsTestEnable || z->depthTestEnable ||
        z->depthWriteEnable || !c || c->attachmentCount!=1 || !c->pAttachments) return {};
    const auto both=[&](VkCompareOp compare,VkStencilOp pass) {
        const auto face=[&](const VkStencilOpState& s) {
            return s.compareOp==compare && s.passOp==pass && s.failOp==VK_STENCIL_OP_KEEP &&
                s.depthFailOp==VK_STENCIL_OP_KEEP;
        };
        return face(z->front) && face(z->back);
    };
    const auto channels=c->pAttachments[0].colorWriteMask;
    if(!channels && both(VK_COMPARE_OP_EQUAL,VK_STENCIL_OP_INCREMENT_AND_CLAMP))
        return StockPromptClip::Mask;
    if(channels==15 && both(VK_COMPARE_OP_LESS_OR_EQUAL,VK_STENCIL_OP_KEEP))
        return StockPromptClip::Ink;
    return {};
}
inline bool stock_prompt_clip_matches(StockPromptClip clip,uint64_t vs,uint64_t fs) noexcept {
    if(clip==StockPromptClip::Mask)
        return vs==0x61907940ec5a83b2ULL && fs==0x65b097fbf02c5a5dULL;
    // Jericho uses a textured fill. The motel also clips solid and glyph batches.
    return clip==StockPromptClip::Ink &&
        ((vs==0x758a0c02bd1b4b5dULL && fs==0x073260b4288a68c7ULL) ||
         (vs==0x04475d06f03601fbULL && fs==0x41cc8a48b6524096ULL) ||
         (vs==0x268980017befdd97ULL && fs==0xc9ae00974ca4d372ULL));
}
struct StockPromptScope {
    bool disposable{},local{},paired{};
    void begin(const VkAttachmentDescription& z,const VkRenderPassBeginInfo& pass) noexcept {
        paired=false;
        disposable=z.stencilStoreOp==VK_ATTACHMENT_STORE_OP_DONT_CARE;
        local=disposable && z.stencilLoadOp==VK_ATTACHMENT_LOAD_OP_CLEAR &&
              pass.clearValueCount>=2 && pass.pClearValues && pass.pClearValues[1].depthStencil.stencil==0;
    }
    void clear(VkExtent2D size,const VkClearAttachment& a,const VkClearRect& r) noexcept {
        if(!(a.aspectMask&VK_IMAGE_ASPECT_STENCIL_BIT)) return;
        // An explicit clear retires every earlier mask in this pass. Only a
        // complete zero clear can establish a fresh, private stencil scope.
        paired=false;
        local=disposable && !a.clearValue.depthStencil.stencil && !r.baseArrayLayer && r.layerCount==1 &&
            !r.rect.offset.x && !r.rect.offset.y && r.rect.extent.width==size.width && r.rect.extent.height==size.height;
    }
    bool admit(StockPromptClip phase,bool whole,uint32_t count) noexcept {
        if(phase==StockPromptClip::Mask) paired=false;
        return local && whole && (phase==StockPromptClip::Mask ? count==6 :
                phase==StockPromptClip::Ink && paired && count>0 && count%3==0);
    }
};
inline bool stock_hud_pipeline(const VkGraphicsPipelineCreateInfo& info,bool prompt_clip=false) noexcept {
    const auto* dyn=info.pDynamicState;
    const auto* vp=info.pViewportState;
    const auto* ds=info.pDepthStencilState;
    const auto* color=info.pColorBlendState;
    if(info.pNext || info.subpass || info.stageCount!=2 || !info.pStages ||
        info.pStages[0].pSpecializationInfo || info.pStages[1].pSpecializationInfo ||
        !dyn || dyn->pNext || !dyn->pDynamicStates || !vp || vp->pNext ||
        vp->viewportCount!=1 || vp->scissorCount!=1 || !ds || ds->pNext ||
        ds->depthWriteEnable || ds->depthTestEnable ||
        (!stock_inert_stencil(*ds) && (!prompt_clip || stock_prompt_clip(info)==StockPromptClip::None)) ||
        !color || color->pNext || color->logicOpEnable || color->attachmentCount!=1 ||
        !color->pAttachments) return false;
    // The zero-colour writer has no blend result. All colour draws still
    // require the game's blending, including every clipped ink draw.
    if(!color->pAttachments[0].blendEnable &&
       !(prompt_clip && stock_prompt_clip(info)==StockPromptClip::Mask)) return false;
    bool viewport{},scissor{};
    for(uint32_t i{};i<dyn->dynamicStateCount;++i) {
        switch(dyn->pDynamicStates[i]) {
        case VK_DYNAMIC_STATE_VIEWPORT: viewport=true; break;
        case VK_DYNAMIC_STATE_SCISSOR: scissor=true; break;
        case VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK:
        case VK_DYNAMIC_STATE_STENCIL_WRITE_MASK:
        case VK_DYNAMIC_STATE_BLEND_CONSTANTS:
        case VK_DYNAMIC_STATE_STENCIL_REFERENCE: break;
        default: return false;
        }
    }
    return viewport && scissor;
}

struct StockHudLens {
    uint64_t pair{};
    uint32_t eye{};
    float center_x{},center_y{},span_x{},span_y{};
    float fit{1};
    StockHudTuning tuning{};
    float ipd{};
    float common_x{},common_y{};
    float axis_x{},axis_y{};
};

struct StockMarkerLimits {
    uint32_t width{4096},height{4096};
    float lower{-8192},upper{8191};

    static StockMarkerLimits from(const VkPhysicalDeviceLimits& limits) noexcept {
        const auto* dims=limits.maxViewportDimensions;
        const auto* bounds=limits.viewportBoundsRange;
        if(!dims[0] || !dims[1] || !(bounds[0]<0 && bounds[1]>0)) return {};
        return {dims[0],dims[1],bounds[0],bounds[1]};
    }
    bool contains(VkViewport v) const noexcept {
        return v.width>0 && v.height>0 && v.width<=width && v.height<=height &&
            v.x>=lower && v.y>=lower && v.x+v.width<=upper && v.y+v.height<=upper;
    }
};

struct StockHudDraw {
    VkViewport original{}, adjusted{};
    StockHudKind kind{};
    uint64_t pair{};
    uint32_t eye{};
    struct Clip { VkRect2D original{},adjusted{}; };
    std::optional<Clip> clip;
    StockMarkerLimits limits{};
    bool prompt_mask{};
    // Invert the recognized pre-flip band into normalized final-image Y.
    // A fullscreen draw alone says nothing about the location of the text.
    uint32_t subtitle_band() const noexcept {
        if(kind!=StockHudKind::Strip || !clip || original.y!=0 || !(original.height>0)) return 0;
        const auto& rect=clip->adjusted;
        const float h=original.height;
        if(rect.offset.y<0 || !rect.extent.height || rect.extent.height>h*.25f ||
           float(rect.offset.y)+rect.extent.height>h) return 0;
        const auto top=uint32_t((h-rect.offset.y-rect.extent.height)*65535.f/h);
        const auto end=uint32_t((h-rect.offset.y)*65535.f/h);
        return top | (end<<16);
    }
};

// Work in the actual eye viewport, not the desktop or a whole packed atlas.
// Shared coordinates land on the common 2 m reading plane. For separate
// projections zoom around parallel rays, not around the two image centres.
// Scaleform cpos (occlusion), the scene camera and input stay untouched.
inline VkViewport stock_marker_viewport(const StockHudLens& lens,VkViewport v,bool packed,
                                         StockMarkerLimits limits={}) noexcept {
    const bool shared=!packed && lens.tuning.shared_markers;
    if(!lens.pair || lens.eye>1 || !lens.tuning.valid() || !(lens.span_x>0 && lens.span_y>0) ||
       !limits.contains(v)) return v;
    if(shared && !(lens.common_x>0 && lens.common_x<=lens.span_x &&
                   lens.common_y>0 && lens.common_y<=lens.span_y)) return v;
    auto out=v;
    if(shared || lens.tuning.marker_zoom) {
        if(!(lens.center_x>0 && lens.center_x<1 && lens.center_y>0 && lens.center_y<1)) return v;
        // Cap both views by the same device dimensions before applying the
        // lens ratios. A fixed 4096 cap would disable a 160% zoom at 4K.
        const float zoom=std::min({lens.tuning.marker_percent()*.01f,
            limits.width/v.width,limits.height/v.height});
        out.width=v.width*zoom*(shared ? lens.common_x/lens.span_x : 1.f);
        out.height=v.height*zoom*(shared ? lens.common_y/lens.span_y : 1.f);
        // The display pass flips Y. Shared inputs have a single image centre;
        // already projected inputs, including Native, have one per lens.
        const bool axial=!shared && !packed && lens.axis_x>0 && lens.axis_x<1 && lens.axis_y>0 && lens.axis_y<1;
        const float cx=axial ? lens.axis_x : lens.center_x;
        const float cy=1.f-(axial ? lens.axis_y : lens.center_y);
        out.x+=cx*v.width-(shared ? .5f : cx)*out.width;
        out.y+=cy*v.height-(shared ? .5f : cy)*out.height;
    }
    if(lens.tuning.marker_relief && lens.ipd>.02f && lens.ipd<.11f && lens.span_x<10) {
        const float cap=.008f*(lens.common_x>0 ? lens.common_x : lens.span_x);
        const float offset=std::clamp(.5f*lens.ipd*.15f*lens.tuning.marker_relief,-cap,cap);
        out.x+=(lens.eye ? v.width : -v.width)*offset/lens.span_x;
    }
    return limits.contains(out) ? out : v;
}

// A UI mask belongs to the original 16:9 coordinates. Project its edges
// exactly once into the final (possibly odd-width) tile, not the full atlas.
inline std::optional<VkRect2D> stock_screen_mask(VkViewport src,VkRect2D clip,VkViewport dst) noexcept {
    const float x=float(clip.offset.x), y=float(clip.offset.y);
    const float end_x=x+clip.extent.width, end_y=y+clip.extent.height;
    if(!(src.x==0 && src.y==0 && x>=0 && y>=0 && end_x>x && end_y>y &&
         end_x<=src.width && end_y<=src.height && dst.width>0 && dst.height>0 &&
         dst.x>=0 && dst.y>=0 && dst.x+dst.width<=16384 && dst.y+dst.height<=16384)) return {};
    const auto first_x=int32_t(std::floor(dst.x+x/src.width*dst.width));
    const auto first_y=int32_t(std::floor(dst.y+y/src.height*dst.height));
    const auto last_x=int32_t(std::ceil(dst.x+end_x/src.width*dst.width));
    const auto last_y=int32_t(std::ceil(dst.y+end_y/src.height*dst.height));
    if(last_x<=first_x || last_y<=first_y) return {};
    return VkRect2D{{first_x,first_y},{uint32_t(last_x-first_x),uint32_t(last_y-first_y)}};
}

// Draw in angular space, not a fixed percentage of Detroit's 16:9 pixels.
// The separate text strip gets more resolution than a whole screen of hints.
inline std::optional<StockHudDraw> stock_hud_draw(const StockHudLens& lens, StockHudKind kind,
    VkRect2D area, VkViewport v, VkRect2D clip, bool packed=false,StockMarkerLimits limits={}) noexcept {
    const float w=v.width,h=v.height;
    if(!lens.pair || lens.eye>1 || !lens.tuning.valid() ||
        (kind!=StockHudKind::Screen && kind!=StockHudKind::Strip && kind!=StockHudKind::Marker) ||
        !(w>=640 && h>=360 && w<=16384 && h<=16384 && v.x>=0 && v.y>=0) ||
        v.minDepth!=0 || v.maxDepth!=1 || std::abs(w/h-16.f/9.f)>.025f ||
        !(lens.span_x>0 && lens.span_y>0 && lens.fit>0 && lens.fit<=1)) return {};
    const auto covers=[&](VkRect2D rect) {
        return rect.offset.x>=0 && rect.offset.y>=0 && v.x>=rect.offset.x && v.y>=rect.offset.y &&
            v.x+w<=float(rect.offset.x)+rect.extent.width && v.y+h<=float(rect.offset.y)+rect.extent.height;
    };
    if(!covers(area)) return {};
    if(kind==StockHudKind::Marker) {
        // Separate images already contain the game's marker at relief zero.
        // Packed images still need two draws and two different depth lookups.
        if(!packed && (!lens.tuning.adjust_markers() || !covers(clip) || v.x!=0 || v.y!=0 ||
            area.extent.width!=w || area.extent.height!=h)) return {};
        if(w>8192 || (!packed && lens.tuning.marker_relief &&
            !(lens.ipd>.02f && lens.ipd<.11f && lens.span_x<10))) return {};
        // Packed viewports are adjusted after splitting so the right eye can
        // use its own FOV and no primitive can escape its original scissor.
        const auto adjusted=packed ? v : stock_marker_viewport(lens,v,false,limits);
        return StockHudDraw{v,adjusted,kind,lens.pair,lens.eye,{},limits};
    }
    const bool strip=kind==StockHudKind::Strip;
    const bool clipped=!covers(clip);
    // A full-width text band is still in the original, pre-flip coordinate
    // system. Moving just its viewport would clip the newly raised line.
    // Do not widen arbitrary masks or reinterpret any other HUD program.
    const bool panel_mask=packed && clipped && kind==StockHudKind::Screen;
    if(clipped && !panel_mask && (!strip || v.x!=0 || v.y!=0 || clip.offset.x!=0 || clip.extent.width!=w ||
        clip.offset.y<0 || !clip.extent.height || float(clip.offset.y)+clip.extent.height>h*.25f)) return {};
    const auto [half_width,half_height,lift]=stock_hud_bounds(lens.tuning,strip);
    const float sx=2*half_width*lens.fit/lens.span_x, sy=2*half_height*lens.fit/lens.span_y;
    const float x=lens.center_x-.5f*sx, top=lens.center_y-lift*lens.fit/lens.span_y-.5f*sy;
    if(!(x>=0 && x+sx<=1 && top>=0 && top+sy<=1)) return {};
    // The display pass samples the graded color bottom to top (hallway
    // events 160723 -> 160747). Reflect the rectangle, not the glyphs.
    const float y=1.f-(top+sy);
    VkViewport placed{v.x+x*w,v.y+y*h,w*sx,h*sy,v.minDepth,v.maxDepth};
    StockHudDraw result{v,placed,kind,lens.pair,lens.eye,{}};
    if(panel_mask) {
        const auto mask=stock_screen_mask(v,clip,placed);
        if(!mask) return {};
        result.clip=StockHudDraw::Clip{clip,*mask};
    } else if(clipped) {
        const auto first=int32_t(std::floor(placed.y+clip.offset.y*sy));
        const auto end=int32_t(std::ceil(placed.y+(clip.offset.y+clip.extent.height)*sy));
        if(first<0 || end<=first || end>h) return {};
        result.clip=StockHudDraw::Clip{clip,{{0,first},{clip.extent.width,uint32_t(end-first)}}};
    }
    return result;
}

} // namespace detroitvr
