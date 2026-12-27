#pragma once

#include <vulkan/vulkan_core.h>

namespace detroitvr::atlas {

// Both passes use the same XYZ silhouette and replace stencil on depth
// success. Only one writes Z. Preserve dynamic stencil masks and reference.
inline bool portal_mask_pipeline(const VkGraphicsPipelineCreateInfo& p) noexcept {
    const auto* v=p.pVertexInputState;
    const auto* a=p.pInputAssemblyState;
    const auto* r=p.pRasterizationState;
    const auto* z=p.pDepthStencilState;
    if(!v || v->pNext || v->vertexBindingDescriptionCount!=1 || !v->pVertexBindingDescriptions ||
       v->vertexAttributeDescriptionCount!=1 || !v->pVertexAttributeDescriptions ||
       !a || a->topology!=VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST ||
       !r || r->rasterizerDiscardEnable || r->cullMode!=VK_CULL_MODE_NONE || r->polygonMode!=VK_POLYGON_MODE_FILL ||
       !z || !z->depthTestEnable || !z->stencilTestEnable || z->depthCompareOp!=VK_COMPARE_OP_GREATER_OR_EQUAL)
        return false;
    const auto& binding=*v->pVertexBindingDescriptions;
    const auto& pos=*v->pVertexAttributeDescriptions;
    if(binding.inputRate!=VK_VERTEX_INPUT_RATE_VERTEX || binding.stride!=12 ||
       pos.binding!=binding.binding || pos.location || pos.offset || pos.format!=VK_FORMAT_R32G32B32_SFLOAT)
        return false;
    const auto* d=p.pDynamicState;
    if(!d || !d->pDynamicStates) return false;
    for(uint32_t i=0;i<d->dynamicStateCount;++i) {
        switch(d->pDynamicStates[i]) {
        case VK_DYNAMIC_STATE_VIEWPORT:
        case VK_DYNAMIC_STATE_SCISSOR:
        case VK_DYNAMIC_STATE_DEPTH_BIAS:
        case VK_DYNAMIC_STATE_BLEND_CONSTANTS:
        case VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK:
        case VK_DYNAMIC_STATE_STENCIL_WRITE_MASK:
        case VK_DYNAMIC_STATE_STENCIL_REFERENCE: break;
        default: return false;
        }
    }
    const auto replaces=[](const VkStencilOpState& face) {
        return face.compareOp==VK_COMPARE_OP_ALWAYS && face.passOp==VK_STENCIL_OP_REPLACE &&
               face.failOp==VK_STENCIL_OP_KEEP && face.depthFailOp==VK_STENCIL_OP_KEEP;
    };
    return replaces(z->front) && replaces(z->back);
}

} // namespace detroitvr::atlas
