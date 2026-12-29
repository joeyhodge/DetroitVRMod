#pragma once

#include <vulkan/vulkan_core.h>
#include <array>
#include <optional>

namespace detroitvr::atlas {

// The pinned IBL pair has both a background and an aperture pipeline.
// Never expand the scissor on a draw that could shade cleared stencil.
struct PortalStencil {
    using Faces=std::array<std::optional<uint32_t>,2>;
    Faces mask{},ref{},write{};
    void set(VkDynamicState which,VkStencilFaceFlags faces,uint32_t value) noexcept {
        if(which!=VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK && which!=VK_DYNAMIC_STATE_STENCIL_REFERENCE &&
           which!=VK_DYNAMIC_STATE_STENCIL_WRITE_MASK) return;
        auto& field=which==VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK ? mask :
            which==VK_DYNAMIC_STATE_STENCIL_WRITE_MASK ? write : ref;
        if(faces&VK_STENCIL_FACE_FRONT_BIT) field[0]=value;
        if(faces&VK_STENCIL_FACE_BACK_BIT) field[1]=value;
    }
};

// Only transfer scissor coverage when both faces actually write and read
// the same nonzero stencil bits. A shared depth attachment isn't enough.
struct PortalWrite {
    bool dynamicMask{},dynamicRef{};
    uint32_t mask{},ref{};
    static PortalWrite inspect(const VkGraphicsPipelineCreateInfo& p) noexcept {
        PortalWrite out;
        const auto& z=*p.pDepthStencilState;
        const auto& d=*p.pDynamicState;
        for(uint32_t i=0;i<d.dynamicStateCount;++i) {
            out.dynamicMask|=d.pDynamicStates[i]==VK_DYNAMIC_STATE_STENCIL_WRITE_MASK;
            out.dynamicRef|=d.pDynamicStates[i]==VK_DYNAMIC_STATE_STENCIL_REFERENCE;
        }
        out.ref=z.front.reference;
        out.mask=z.front.writeMask&z.back.writeMask;
        if(!out.dynamicRef && z.front.reference!=z.back.reference) return {};
        return out;
    }
    uint32_t bits(const PortalStencil& v) const noexcept {
        uint32_t bits=255;
        for(unsigned i=0;i<2;++i) {
            bits&=dynamicMask ? v.write[i].value_or(0) : mask;
            bits&=dynamicRef ? v.ref[i].value_or(0) : ref;
        }
        return bits;
    }
};
struct PortalRead {
    VkCompareOp compare{VK_COMPARE_OP_NEVER};
    bool dynamicMask{},dynamicRef{};
    uint32_t mask{},ref{};
    enum class Reader { Lighting, Geometry };
    static PortalRead inspect(const VkGraphicsPipelineCreateInfo& p,Reader reader=Reader::Lighting) noexcept {
        const auto* z=p.pDepthStencilState;
        const auto* d=p.pDynamicState;
        if(!z || z->pNext || !z->stencilTestEnable ||
           !d || d->pNext || (d->dynamicStateCount && !d->pDynamicStates)) return {};
        if(reader==Reader::Lighting) {
            if(z->depthTestEnable || z->depthWriteEnable) return {};
        } else if(!z->depthTestEnable || z->depthBoundsTestEnable ||
                  z->front.compareOp!=VK_COMPARE_OP_EQUAL) return {};
        const auto reads=[](const VkStencilOpState& f) {
            return (f.compareOp==VK_COMPARE_OP_EQUAL || f.compareOp==VK_COMPARE_OP_NOT_EQUAL) &&
                   f.passOp==VK_STENCIL_OP_KEEP && f.failOp==VK_STENCIL_OP_KEEP &&
                   f.depthFailOp==VK_STENCIL_OP_KEEP;
        };
        if(!reads(z->front) || !reads(z->back) || z->front.compareOp!=z->back.compareOp) return {};
        PortalRead out{z->front.compareOp};
        for(uint32_t i=0;i<d->dynamicStateCount;++i) {
            switch(d->pDynamicStates[i]) {
            case VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK: out.dynamicMask=true;break;
            case VK_DYNAMIC_STATE_STENCIL_REFERENCE: out.dynamicRef=true;break;
            case VK_DYNAMIC_STATE_VIEWPORT: case VK_DYNAMIC_STATE_SCISSOR:
            case VK_DYNAMIC_STATE_STENCIL_WRITE_MASK: case VK_DYNAMIC_STATE_DEPTH_BIAS:
            case VK_DYNAMIC_STATE_BLEND_CONSTANTS: break;
            default:return {};
            }
        }
        if(!out.dynamicMask) {
            if(z->front.compareMask!=z->back.compareMask) return {};
            out.mask=z->front.compareMask;
        }
        if(!out.dynamicRef) {
            if(z->front.reference!=z->back.reference) return {};
            out.ref=z->front.reference;
        }
        return out;
    }
    bool aperture(const PortalStencil& current) const noexcept {
        if(compare!=VK_COMPARE_OP_EQUAL && compare!=VK_COMPARE_OP_NOT_EQUAL) return false;
        for(unsigned i=0;i<2;++i) {
            if((dynamicMask && !current.mask[i]) || (dynamicRef && !current.ref[i])) return false;
            const auto m=(dynamicMask ? *current.mask[i] : mask)&0xffu;
            const auto r=(dynamicRef ? *current.ref[i] : ref)&m;
            if(!m || (compare==VK_COMPARE_OP_EQUAL)!=(r!=0)) return false;
        }
        return true;
    }
    uint32_t required_bits(const PortalStencil& v) const noexcept {
        if(!aperture(v) || compare!=VK_COMPARE_OP_EQUAL) return 0;
        const auto m=(dynamicMask ? *v.mask[0] : mask)&255u;
        if(dynamicMask && (*v.mask[1]&255u)!=m) return 0;
        for(unsigned i=0;i<2;++i) if(((dynamicRef ? *v.ref[i] : ref)&m)!=m) return 0;
        return m;
    }
};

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
