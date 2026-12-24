#pragma once

#include <vulkan/vulkan.h>

#include <cmath>
#include <optional>

namespace detroitvr {

// This proves the raster extent, NOT that the input vertices cover it or that
// the sampled image contains a complete stereo scene. Keep those proofs separate.
struct PrivateDisplayRaster {
    VkViewport viewport{};
    VkRect2D scissor{};

    bool covers_extent(VkExtent3D extent) const noexcept {
        const auto finite = [](float v) { return std::isfinite(v); };
        if (!extent.width || !extent.height || extent.depth != 1 ||
            !finite(viewport.x) || !finite(viewport.y) || !finite(viewport.width) ||
            !finite(viewport.height) || !finite(viewport.minDepth) || !finite(viewport.maxDepth)) return false;
        const double width = extent.width, height = extent.height;
        // Exact integer edges, not a tolerant comparison that admits a clipped strip.
        const bool vertical = (viewport.y == 0 && viewport.height == height) ||
            (viewport.y == height && viewport.height == -height);
        return viewport.x == 0 && viewport.width == width && vertical &&
            viewport.minDepth == 0 && viewport.maxDepth == 1 &&
            scissor.offset.x == 0 && scissor.offset.y == 0 &&
            scissor.extent.width == extent.width && scissor.extent.height == extent.height;
    }
};

struct PrivateDisplayRasterPipeline {
    bool valid{}, dynamic_viewport{}, dynamic_scissor{};
    VkViewport viewport{};
    VkRect2D scissor{};

    static PrivateDisplayRasterPipeline from(const VkGraphicsPipelineCreateInfo& info,
        VkPrimitiveTopology topology=VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN, bool depth_copy=false, bool red_depth=false) noexcept {
        PrivateDisplayRasterPipeline result;
        if (info.sType != VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO || info.pNext ||
            (info.flags & ~(VK_PIPELINE_CREATE_DISABLE_OPTIMIZATION_BIT | VK_PIPELINE_CREATE_ALLOW_DERIVATIVES_BIT)) ||
            !info.pInputAssemblyState || !info.pViewportState || !info.pRasterizationState ||
            !info.pMultisampleState || !info.pColorBlendState) return result;
        const auto& assembly = *info.pInputAssemblyState;
        const auto& viewport = *info.pViewportState;
        const auto& raster = *info.pRasterizationState;
        const auto& samples = *info.pMultisampleState;
        const auto& blend = *info.pColorBlendState;
        if (assembly.sType != VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO ||
            viewport.sType != VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO ||
            raster.sType != VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO ||
            samples.sType != VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO ||
            blend.sType != VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO ||
            assembly.pNext || assembly.flags || assembly.topology != topology ||
            assembly.primitiveRestartEnable || viewport.pNext || viewport.flags ||
            viewport.viewportCount != 1 || viewport.scissorCount != 1 || raster.pNext || raster.flags ||
            raster.depthClampEnable || raster.rasterizerDiscardEnable || raster.depthBiasEnable ||
            raster.polygonMode != VK_POLYGON_MODE_FILL || raster.cullMode != VK_CULL_MODE_NONE ||
            samples.pNext || samples.flags || samples.rasterizationSamples != VK_SAMPLE_COUNT_1_BIT ||
            samples.sampleShadingEnable || samples.alphaToCoverageEnable || samples.alphaToOneEnable ||
            (samples.pSampleMask && !(samples.pSampleMask[0] & 1u)) || blend.pNext || blend.flags ||
            blend.logicOpEnable) return result;
        if ((depth_copy || red_depth) && !info.pDepthStencilState) return result;
        if (depth_copy ? blend.attachmentCount!=0 :
            (blend.attachmentCount!=1 || !blend.pAttachments || blend.pAttachments[0].blendEnable ||
                blend.pAttachments[0].colorWriteMask!=(red_depth ? VK_COLOR_COMPONENT_R_BIT :
                    VK_COLOR_COMPONENT_R_BIT|VK_COLOR_COMPONENT_G_BIT|VK_COLOR_COMPONENT_B_BIT|VK_COLOR_COMPONENT_A_BIT))) return result;
        if (info.pDepthStencilState) {
            const auto& depth = *info.pDepthStencilState;
            if (depth.sType != VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO ||
                depth.pNext || depth.flags ||
                ((depth_copy || red_depth) ? !depth.depthTestEnable || !depth.depthWriteEnable || depth.depthCompareOp!=VK_COMPARE_OP_ALWAYS
                    : depth.depthTestEnable || depth.depthWriteEnable) ||
                depth.depthBoundsTestEnable || depth.stencilTestEnable) return result;
        }
        if (info.pDynamicState) {
            const auto& dynamic = *info.pDynamicState;
            if (dynamic.sType != VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO ||
                dynamic.pNext || dynamic.flags || dynamic.dynamicStateCount > 7 ||
                (dynamic.dynamicStateCount && !dynamic.pDynamicStates)) return result;
            uint32_t seen{};
            for (uint32_t i{}; i < dynamic.dynamicStateCount; ++i) {
                uint32_t bit{};
                switch (dynamic.pDynamicStates[i]) {
                case VK_DYNAMIC_STATE_VIEWPORT: bit=1; result.dynamic_viewport=true; break;
                case VK_DYNAMIC_STATE_SCISSOR: bit=2; result.dynamic_scissor=true; break;
                // The captured display pipeline declares these even though
                // their corresponding tests/blending/bias are statically OFF.
                case VK_DYNAMIC_STATE_DEPTH_BIAS: bit=4; break;
                case VK_DYNAMIC_STATE_BLEND_CONSTANTS: bit=8; break;
                case VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK: bit=16; break;
                case VK_DYNAMIC_STATE_STENCIL_WRITE_MASK: bit=32; break;
                case VK_DYNAMIC_STATE_STENCIL_REFERENCE: bit=64; break;
                default: return {};
                }
                if (seen & bit) return {};
                seen |= bit;
            }
        }
        if ((!result.dynamic_viewport && !viewport.pViewports) ||
            (!result.dynamic_scissor && !viewport.pScissors)) return {};
        if (!result.dynamic_viewport) result.viewport = viewport.pViewports[0];
        if (!result.dynamic_scissor) result.scissor = viewport.pScissors[0];
        result.valid = true;
        return result;
    }
};

struct PrivateDisplayRasterCommands {
    std::optional<VkViewport> viewport;
    std::optional<VkRect2D> scissor;
    bool viewport_after_bind{}, scissor_after_bind{};

    void bound(const PrivateDisplayRasterPipeline* pipeline) noexcept {
        // A static/unknown bind invalidates the previously set dynamic value.
        if (!pipeline || !pipeline->valid || !pipeline->dynamic_viewport) viewport.reset();
        if (!pipeline || !pipeline->valid || !pipeline->dynamic_scissor) scissor.reset();
        viewport_after_bind = scissor_after_bind = false;
    }
    std::optional<PrivateDisplayRaster> snapshot(const PrivateDisplayRasterPipeline& p) const noexcept {
        if (!p.valid || (p.dynamic_viewport ? !viewport : viewport_after_bind) ||
            (p.dynamic_scissor ? !scissor : scissor_after_bind)) return {};
        return PrivateDisplayRaster{p.dynamic_viewport ? *viewport : p.viewport,
            p.dynamic_scissor ? *scissor : p.scissor};
    }
};

} // namespace detroitvr
