#pragma once

#include "StockMono.hpp"

namespace detroitvr {

// Menu images and ImGui already own a released XR swapchain. A flat panel
// can be represented exactly by two off-axis projections of the same pixels:
// each projection looks along the panel normal, from the corresponding eye.
// No extra image acquisition, blending into the scene or depth synthesis.
struct StockMonoUi {
    std::array<XrCompositionLayerProjectionView,2> views{};
    XrCompositionLayerProjection layer{XR_TYPE_COMPOSITION_LAYER_PROJECTION};

    static bool rejected(XrResult result) noexcept {
        return result==XR_ERROR_LAYER_INVALID || result==XR_ERROR_LAYER_LIMIT_EXCEEDED ||
               result==XR_ERROR_SWAPCHAIN_RECT_INVALID || result==XR_ERROR_POSE_INVALID;
    }

    bool project(const XrCompositionLayerQuad& quad,const std::array<XrView,2>& located,
                 XrSpace local,XrSpace viewSpace,uint32_t width,uint32_t height) noexcept {
        const auto& rect=quad.subImage.imageRect;
        constexpr XrCompositionLayerFlags blend=XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
        constexpr XrCompositionLayerFlags straight=XR_COMPOSITION_LAYER_UNPREMULTIPLIED_ALPHA_BIT;
        if(!local || !quad.space || (quad.space!=local && quad.space!=viewSpace) ||
           quad.type!=XR_TYPE_COMPOSITION_LAYER_QUAD || quad.next || quad.eyeVisibility!=XR_EYE_VISIBILITY_BOTH ||
           (quad.layerFlags&~(blend|straight)) || quad.layerFlags==straight ||
           !quad.subImage.swapchain || quad.subImage.imageArrayIndex ||
           rect.extent.width<=0 || rect.extent.height<=0 || rect.offset.x<0 || rect.offset.y<0 ||
           uint64_t(rect.offset.x)+rect.extent.width>width || uint64_t(rect.offset.y)+rect.extent.height>height ||
           !(quad.size.width>0 && quad.size.height>0)) return false;
        const auto& o=quad.pose.orientation;
        const glm::quat rotation{o.w,o.x,o.y,o.z};
        if(!(std::abs(glm::dot(rotation,rotation)-1.f)<.001f)) return false;
        XrPosef center{};
        if(!camera_center_pose(located,center)) return false;
        constexpr auto xyz=[](XrVector3f p){return glm::vec3{p.x,p.y,p.z};};
        std::array<XrCompositionLayerProjectionView,2> next{};
        for(size_t i=0;i<2;++i) {
            if(located[i].type!=XR_TYPE_VIEW) return false;
            auto eye=xyz(located[i].pose.position);
            if(quad.space==viewSpace)
                eye=glm::conjugate(StockMonoProjection::rotation(center))*(eye-xyz(center.position));
            const auto p=glm::conjugate(glm::normalize(rotation))*(xyz(quad.pose.position)-eye);
            const float w=quad.size.width*.5f,h=quad.size.height*.5f;
            if(!(p.z<-.05f && std::abs(p.x)+w<-8*p.z && std::abs(p.y)+h<-8*p.z)) return false;
            auto& v=next[i];
            v.type=XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW;
            v.pose={o,{eye.x,eye.y,eye.z}};
            v.fov={std::atan((p.x-w)/-p.z),std::atan((p.x+w)/-p.z),
                   std::atan((p.y+h)/-p.z),std::atan((p.y-h)/-p.z)};
            if(!(v.fov.angleRight-v.fov.angleLeft>.001f && v.fov.angleUp-v.fov.angleDown>.001f)) return false;
            v.subImage=quad.subImage;
        }
        views=next;
        layer.layerFlags=quad.layerFlags;
        layer.space=quad.space;
        layer.viewCount=2;
        layer.views=views.data();
        return true;
    }
};

} // namespace detroitvr
