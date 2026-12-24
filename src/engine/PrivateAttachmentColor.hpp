#pragma once

#include <vulkan/vulkan.h>
#include <cstdint>

namespace detroitvr {

// Classifies the RGB destination operand only. Alpha blending can eliminate
// that operand at any covered sample; neither mode proves unoccluded pixels.
enum class PrivateAttachmentColor { Unknown, NoRgbWrite, AddDestination, AlphaDestination };

inline uint32_t private_ao_color_locations(const VkGraphicsPipelineCreateInfo& info,uint32_t shader_outputs) noexcept {
    if(!shader_outputs || info.sType!=VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO || info.pNext ||
        !info.renderPass || info.subpass || !info.pColorBlendState || !info.pRasterizationState ||
        !info.pMultisampleState ||
        (info.flags&~(VK_PIPELINE_CREATE_DISABLE_OPTIMIZATION_BIT|VK_PIPELINE_CREATE_ALLOW_DERIVATIVES_BIT))) return 0;
    const auto& blend=*info.pColorBlendState;
    const auto& raster=*info.pRasterizationState;
    const auto& ms=*info.pMultisampleState;
    if(blend.sType!=VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO || blend.pNext || blend.flags ||
        blend.logicOpEnable || blend.attachmentCount>32 || !blend.pAttachments ||
        raster.sType!=VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO || raster.pNext || raster.flags ||
        raster.rasterizerDiscardEnable || ms.sType!=VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO ||
        ms.pNext || ms.flags || ms.rasterizationSamples!=VK_SAMPLE_COUNT_1_BIT || ms.alphaToCoverageEnable ||
        (ms.pSampleMask && !(*ms.pSampleMask&1))) return 0;
    if(const auto* d=info.pDynamicState) {
        if(d->sType!=VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO || d->pNext || d->flags ||
            d->dynamicStateCount>7 || (d->dynamicStateCount && !d->pDynamicStates)) return 0;
        for(uint32_t i{};i<d->dynamicStateCount;++i) switch(d->pDynamicStates[i]) {
        case VK_DYNAMIC_STATE_VIEWPORT:
        case VK_DYNAMIC_STATE_SCISSOR:
        case VK_DYNAMIC_STATE_DEPTH_BIAS:
        case VK_DYNAMIC_STATE_BLEND_CONSTANTS:
        case VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK:
        case VK_DYNAMIC_STATE_STENCIL_WRITE_MASK:
        case VK_DYNAMIC_STATE_STENCIL_REFERENCE: break;
        default: return 0; // Includes dynamic color writes and rasterizer discard.
        }
    }
    uint32_t result{};
    constexpr auto rgb=VK_COLOR_COMPONENT_R_BIT|VK_COLOR_COMPONENT_G_BIT|VK_COLOR_COMPONENT_B_BIT;
    for(uint32_t slot{};slot<blend.attachmentCount;++slot)
        if(!blend.pAttachments[slot].blendEnable && (blend.pAttachments[slot].colorWriteMask&rgb)==rgb)
            result|=shader_outputs&(1u<<slot);
    return result;
}

inline PrivateAttachmentColor private_attachment_color(const VkGraphicsPipelineCreateInfo& info) noexcept {
    using Color=PrivateAttachmentColor;
    if(info.sType!=VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO || info.pNext || !info.renderPass || info.subpass ||
        (info.flags&~(VK_PIPELINE_CREATE_DISABLE_OPTIMIZATION_BIT|VK_PIPELINE_CREATE_ALLOW_DERIVATIVES_BIT)) ||
        !info.pColorBlendState || !info.pMultisampleState) return Color::Unknown;
    const auto& blend=*info.pColorBlendState;
    const auto& samples=*info.pMultisampleState;
    if(blend.sType!=VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO || blend.pNext || blend.flags ||
        blend.logicOpEnable || blend.attachmentCount>1 || (blend.attachmentCount && !blend.pAttachments) ||
        samples.sType!=VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO || samples.pNext || samples.flags ||
        samples.rasterizationSamples!=VK_SAMPLE_COUNT_1_BIT) return Color::Unknown;
    if(info.pDynamicState) {
        const auto& dynamic=*info.pDynamicState;
        if(dynamic.sType!=VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO || dynamic.pNext || dynamic.flags ||
            dynamic.dynamicStateCount>7 || (dynamic.dynamicStateCount && !dynamic.pDynamicStates)) return Color::Unknown;
        for(uint32_t i{};i<dynamic.dynamicStateCount;++i) switch(dynamic.pDynamicStates[i]) {
        case VK_DYNAMIC_STATE_VIEWPORT:
        case VK_DYNAMIC_STATE_SCISSOR:
        case VK_DYNAMIC_STATE_DEPTH_BIAS:
        case VK_DYNAMIC_STATE_BLEND_CONSTANTS:
        case VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK:
        case VK_DYNAMIC_STATE_STENCIL_WRITE_MASK:
        case VK_DYNAMIC_STATE_STENCIL_REFERENCE: break; // none changes the equation below
        default: return Color::Unknown;
        }
    }
    constexpr auto rgb=VK_COLOR_COMPONENT_R_BIT|VK_COLOR_COMPONENT_G_BIT|VK_COLOR_COMPONENT_B_BIT;
    if(!blend.attachmentCount || !(blend.pAttachments[0].colorWriteMask&rgb)) return Color::NoRgbWrite;
    const auto& a=blend.pAttachments[0];
    if(!a.blendEnable || a.colorBlendOp!=VK_BLEND_OP_ADD ||
        (a.srcColorBlendFactor!=VK_BLEND_FACTOR_ONE && a.srcColorBlendFactor!=VK_BLEND_FACTOR_SRC_ALPHA)) return Color::Unknown;
    switch(a.dstColorBlendFactor) {
    case VK_BLEND_FACTOR_ONE: return Color::AddDestination;
    case VK_BLEND_FACTOR_SRC_ALPHA:
    case VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA: return Color::AlphaDestination;
    default: return Color::Unknown;
    }
}

} // namespace detroitvr
