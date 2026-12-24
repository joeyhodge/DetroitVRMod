#pragma once

#include "PrivateCameraRasterState.hpp"
#include "PrivateDisplayRaster.hpp"

namespace detroitvr {

// The pinned reflection pipeline has no vertex streams, push constants,
// specialization or extension state. Retain only that classic declaration.
// No pointers into vkCreateGraphicsPipelines arguments may escape the call.
class PrivateReflectionPipelineRecipe {
public:
    static std::optional<PrivateReflectionPipelineRecipe> capture(const VkGraphicsPipelineCreateInfo& info) noexcept {
        const auto plain=[](const auto* value,VkStructureType type) {
            return value && value->sType==type && !value->pNext && !value->flags;
        };
        if(info.sType!=VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO || info.pNext || info.flags ||
            info.pTessellationState || info.basePipelineHandle || !info.layout || !info.renderPass || info.subpass ||
            !plain(info.pVertexInputState,VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO) ||
            !plain(info.pInputAssemblyState,VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO) ||
            !plain(info.pViewportState,VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO) ||
            !plain(info.pRasterizationState,VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO) ||
            !plain(info.pMultisampleState,VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO) ||
            !plain(info.pDepthStencilState,VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO) ||
            !plain(info.pColorBlendState,VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO) ||
            !plain(info.pDynamicState,VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO)) return {};
        const auto& vi=*info.pVertexInputState;const auto& vp=*info.pViewportState;
        const auto& ms=*info.pMultisampleState;const auto& cb=*info.pColorBlendState;
        const auto& dyn=*info.pDynamicState;
        const auto raster=PrivateCameraRasterState::Pipeline::describe(info);
        if(!raster.valid || vi.vertexBindingDescriptionCount || vi.vertexAttributeDescriptionCount ||
            vp.viewportCount!=1 || vp.scissorCount!=1 || !raster.dynamic[VK_DYNAMIC_STATE_VIEWPORT] ||
            !raster.dynamic[VK_DYNAMIC_STATE_SCISSOR] || ms.rasterizationSamples!=VK_SAMPLE_COUNT_1_BIT || ms.pSampleMask ||
            cb.attachmentCount!=1 || !cb.pAttachments || cb.logicOpEnable || cb.pAttachments->blendEnable) return {};
        PrivateReflectionPipelineRecipe result;
        result.m_input=*info.pInputAssemblyState;result.m_raster=*info.pRasterizationState;
        result.m_multisample=ms;result.m_depth=*info.pDepthStencilState;
        result.m_color=cb;result.m_color.pAttachments=nullptr;result.m_attachment=cb.pAttachments[0];
        result.m_count=dyn.dynamicStateCount;
        for(uint32_t i{};i<result.m_count;++i) result.m_dynamic[i]=dyn.pDynamicStates[i];
        return result;
    }

    // With the pinned four-vertex fan and one unconditional uint output,
    // no pixel can contribute more than one sample to the precise query.
    bool count_covers_color(const PrivateCameraRasterState::Snapshot& raster,VkExtent3D extent) const noexcept {
        const auto& r=m_raster;
        const auto& m=m_multisample;
        const auto& d=m_depth;
        return m_input.topology==VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN && !m_input.primitiveRestartEnable &&
            !r.rasterizerDiscardEnable && !r.depthClampEnable && !r.depthBiasEnable &&
            r.polygonMode==VK_POLYGON_MODE_FILL && r.cullMode==VK_CULL_MODE_NONE &&
            m.rasterizationSamples==VK_SAMPLE_COUNT_1_BIT && !m.sampleShadingEnable && !m.pSampleMask &&
            !m.alphaToCoverageEnable && !m.alphaToOneEnable && !m_attachment.blendEnable && !m_color.logicOpEnable &&
            (m_attachment.colorWriteMask&VK_COLOR_COMPONENT_R_BIT) && !d.depthWriteEnable &&
            (!d.stencilTestEnable || (d.front.failOp==VK_STENCIL_OP_KEEP && d.front.passOp==VK_STENCIL_OP_KEEP &&
                d.front.depthFailOp==VK_STENCIL_OP_KEEP && d.back.failOp==VK_STENCIL_OP_KEEP &&
                d.back.passOp==VK_STENCIL_OP_KEEP && d.back.depthFailOp==VK_STENCIL_OP_KEEP)) &&
            raster.viewports.size()==1 && raster.scissors.size()==1 &&
            PrivateDisplayRaster{raster.viewports.front(),raster.scissors.front()}.covers_extent(extent);
    }

    // The create callback consumes these pointers synchronously.
    template<class Create> auto with_info(VkPipelineLayout layout,VkRenderPass pass,VkShaderModule vertex,
        VkShaderModule fragment,Create&& create) const {
        const VkPipelineShaderStageCreateInfo stages[]{
            {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,nullptr,0,VK_SHADER_STAGE_VERTEX_BIT,vertex,"main"},
            {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,nullptr,0,VK_SHADER_STAGE_FRAGMENT_BIT,fragment,"main"}};
        const VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        const VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,nullptr,0,1,nullptr,1,nullptr};
        const VkPipelineDynamicStateCreateInfo dyn{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,nullptr,0,m_count,m_dynamic.data()};
        auto color=m_color;color.pAttachments=&m_attachment;
        VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
        info.stageCount=2;info.pStages=stages;info.pVertexInputState=&vi;info.pInputAssemblyState=&m_input;
        info.pViewportState=&vp;info.pRasterizationState=&m_raster;info.pMultisampleState=&m_multisample;
        info.pDepthStencilState=&m_depth;info.pColorBlendState=&color;info.pDynamicState=&dyn;
        info.layout=layout;info.renderPass=pass;info.basePipelineIndex=-1;
        return create(info);
    }

private:
    VkPipelineInputAssemblyStateCreateInfo m_input{};
    VkPipelineRasterizationStateCreateInfo m_raster{};
    VkPipelineMultisampleStateCreateInfo m_multisample{};
    VkPipelineDepthStencilStateCreateInfo m_depth{};
    VkPipelineColorBlendStateCreateInfo m_color{};
    VkPipelineColorBlendAttachmentState m_attachment{};
    uint32_t m_count{};
    std::array<VkDynamicState,PrivateCameraRasterState::state_count> m_dynamic{};
};

} // namespace detroitvr
