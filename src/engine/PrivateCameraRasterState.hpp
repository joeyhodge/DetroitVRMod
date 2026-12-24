#pragma once

#include <vulkan/vulkan.h>

#include <array>
#include <bitset>
#include <optional>
#include <span>
#include <vector>

namespace detroitvr {

// Only classic graphics pipelines with core dynamic state. A static pipeline
// bind overwrites the corresponding state; an inherited render pass does not
// inherit any of these values.
struct PrivateCameraRasterState {
    static constexpr size_t state_count=9, max_viewports=16;
    struct Pipeline {
        bool valid{};
        std::bitset<state_count> dynamic;
        uint32_t viewport_count{},scissor_count{};
        uint32_t vertex_bindings{};
        static Pipeline describe(const VkGraphicsPipelineCreateInfo& info) noexcept {
            const auto* vp=info.pViewportState;
            const auto* vi=info.pVertexInputState;
            if(info.pNext || !info.renderPass || info.subpass || !vp || vp->pNext || vp->flags ||
                !vi || vi->pNext || vi->flags || vi->vertexBindingDescriptionCount>32 ||
                vi->vertexAttributeDescriptionCount>32 ||
                (vi->vertexBindingDescriptionCount && !vi->pVertexBindingDescriptions) ||
                (vi->vertexAttributeDescriptionCount && !vi->pVertexAttributeDescriptions)) return {};
            Pipeline p;
            if(const auto* dyn=info.pDynamicState) {
                if(dyn->sType!=VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO || dyn->pNext || dyn->flags ||
                    dyn->dynamicStateCount>state_count || (dyn->dynamicStateCount && !dyn->pDynamicStates)) return {};
                for(auto state:std::span(dyn->pDynamicStates,dyn->dynamicStateCount)) {
                    if(uint32_t(state)>=state_count || p.dynamic[state]) return {};
                    p.dynamic[state]=true;
                }
            }
            uint32_t declared{};
            for(const auto& binding:std::span(vi->pVertexBindingDescriptions,vi->vertexBindingDescriptionCount)) {
                if(binding.binding>=32 || (declared&(1u<<binding.binding))) return {};
                declared|=1u<<binding.binding;
            }
            for(const auto& attribute:std::span(vi->pVertexAttributeDescriptions,vi->vertexAttributeDescriptionCount)) {
                if(attribute.binding>=32 || !(declared&(1u<<attribute.binding))) return {};
                p.vertex_bindings|=1u<<attribute.binding;
            }
            if(!vp->viewportCount || !vp->scissorCount || vp->viewportCount>max_viewports || vp->scissorCount>max_viewports) return {};
            p.viewport_count=vp->viewportCount;p.scissor_count=vp->scissorCount;
            p.valid=true;
            return p;
        }
    };
    struct Values {
        std::optional<float> line_width;
        std::optional<std::array<float,3>> depth_bias;
        std::optional<std::array<float,4>> blend_constants;
        std::optional<std::array<float,2>> depth_bounds;
        // Each command can set the front and back faces independently.
        std::array<std::array<std::optional<uint32_t>,2>,3> stencil;
    };
    struct Snapshot {
        struct Commands {
            PFN_vkCmdSetViewport viewport{};
            PFN_vkCmdSetScissor scissor{};
            PFN_vkCmdSetLineWidth line_width{};
            PFN_vkCmdSetDepthBias depth_bias{};
            PFN_vkCmdSetBlendConstants blend_constants{};
            PFN_vkCmdSetDepthBounds depth_bounds{};
            PFN_vkCmdSetStencilCompareMask stencil_compare{};
            PFN_vkCmdSetStencilWriteMask stencil_write{};
            PFN_vkCmdSetStencilReference stencil_reference{};
        };
        std::vector<VkViewport> viewports;
        std::vector<VkRect2D> scissors;
        Values values;
        bool ready(const Commands& api) const noexcept {
            return (viewports.empty() || api.viewport) && (scissors.empty() || api.scissor) &&
                (!values.line_width || api.line_width) && (!values.depth_bias || api.depth_bias) &&
                (!values.blend_constants || api.blend_constants) && (!values.depth_bounds || api.depth_bounds) &&
                (!(values.stencil[0][0] || values.stencil[0][1]) || api.stencil_compare) &&
                (!(values.stencil[1][0] || values.stencil[1][1]) || api.stencil_write) &&
                (!(values.stencil[2][0] || values.stencil[2][1]) || api.stencil_reference);
        }
        bool record(VkCommandBuffer cmd,const Commands& api) const noexcept {
            if(!cmd || !ready(api)) return false;
            if(!viewports.empty()) api.viewport(cmd,0,uint32_t(viewports.size()),viewports.data());
            if(!scissors.empty()) api.scissor(cmd,0,uint32_t(scissors.size()),scissors.data());
            if(values.line_width) api.line_width(cmd,*values.line_width);
            if(const auto& d=values.depth_bias) api.depth_bias(cmd,(*d)[0],(*d)[1],(*d)[2]);
            if(const auto& c=values.blend_constants) api.blend_constants(cmd,c->data());
            if(const auto& d=values.depth_bounds) api.depth_bounds(cmd,(*d)[0],(*d)[1]);
            using Stencil=void(VKAPI_PTR*)(VkCommandBuffer,VkStencilFaceFlags,uint32_t);
            const std::array<Stencil,3> stencil{api.stencil_compare,api.stencil_write,api.stencil_reference};
            for(size_t i{};i<stencil.size();++i)
                for(size_t face{};face<2;++face)
                    if(const auto& value=values.stencil[i][face])
                        stencil[i](cmd,face ? VK_STENCIL_FACE_BACK_BIT : VK_STENCIL_FACE_FRONT_BIT,*value);
            return true;
        }
    };
    std::array<std::optional<VkViewport>,max_viewports> viewports;
    std::array<std::optional<VkRect2D>,max_viewports> scissors;
    Values values;

    void bound(const Pipeline& p) noexcept {
        if(!p.valid) {*this={};return;}
        const auto d=p.dynamic;
        if(!d[VK_DYNAMIC_STATE_VIEWPORT]) viewports={};
        if(!d[VK_DYNAMIC_STATE_SCISSOR]) scissors={};
        if(!d[VK_DYNAMIC_STATE_LINE_WIDTH]) values.line_width.reset();
        if(!d[VK_DYNAMIC_STATE_DEPTH_BIAS]) values.depth_bias.reset();
        if(!d[VK_DYNAMIC_STATE_BLEND_CONSTANTS]) values.blend_constants.reset();
        if(!d[VK_DYNAMIC_STATE_DEPTH_BOUNDS]) values.depth_bounds.reset();
        for(size_t n{};n<values.stencil.size();++n)
            if(!d[VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK+n]) values.stencil[n]={};
    }
    void stencil(VkDynamicState state,VkStencilFaceFlags faces,uint32_t value) noexcept {
        if(state<VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK || state>VK_DYNAMIC_STATE_STENCIL_REFERENCE) return;
        auto& pair=values.stencil[state-VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK];
        if(!faces || (faces&~VK_STENCIL_FACE_FRONT_AND_BACK)) {pair={};return;}
        if(faces&VK_STENCIL_FACE_FRONT_BIT) pair[0]=value;
        if(faces&VK_STENCIL_FACE_BACK_BIT) pair[1]=value;
    }
    std::optional<Snapshot> capture(const Pipeline& p) const {
        if(!p.valid) return {};
        Snapshot out;
        const auto copy=[](auto& to,const auto& from,uint32_t count) {
            if(count>from.size()) return false;
            for(uint32_t n{};n<count;++n) {
                if(!from[n]) return false;
                to.push_back(*from[n]);
            }
            return true;
        };
        const auto d=p.dynamic;
        if((d[VK_DYNAMIC_STATE_VIEWPORT] && !copy(out.viewports,viewports,p.viewport_count)) ||
            (d[VK_DYNAMIC_STATE_SCISSOR] && !copy(out.scissors,scissors,p.scissor_count))) return {};
        const auto require=[&](auto& destination,const auto& source,VkDynamicState state) {
            if(!d[state]) return true;
            destination=source;
            return bool(destination);
        };
        if(!require(out.values.line_width,values.line_width,VK_DYNAMIC_STATE_LINE_WIDTH) ||
            !require(out.values.depth_bias,values.depth_bias,VK_DYNAMIC_STATE_DEPTH_BIAS) ||
            !require(out.values.blend_constants,values.blend_constants,VK_DYNAMIC_STATE_BLEND_CONSTANTS) ||
            !require(out.values.depth_bounds,values.depth_bounds,VK_DYNAMIC_STATE_DEPTH_BOUNDS)) return {};
        for(size_t n{};n<values.stencil.size();++n) if(d[VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK+n]) {
            out.values.stencil[n]=values.stencil[n];
            if(!out.values.stencil[n][0] || !out.values.stencil[n][1]) return {};
        }
        return out;
    }
};

} // namespace detroitvr
