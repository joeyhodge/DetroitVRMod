#include "engine/VulkanUiOverlayProbe.hpp"

#include "common/Log.hpp"
#include "common/DetroitMenuShape.hpp"
#include "shaders/generated/UiHdrToRgbaSpirv.hpp"

#include <Windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <iomanip>
#include <sstream>
#include <string_view>

namespace detroitvr {
namespace {

constexpr uint32_t kScaleformVsSolid = 1;
constexpr uint32_t kScaleformFsSolid = 2;
constexpr uint32_t kScaleformVsSolidMatrix = 3;
constexpr uint32_t kScaleformFsSolidAlt = 4;
constexpr uint32_t kScaleformVsTexture = 5;
constexpr uint32_t kScaleformFsTexture = 6;
constexpr uint32_t kScaleformVsTextureAlt = 7;
constexpr uint32_t kScaleformFsTextureAlt = 8;
constexpr uint32_t kScaleformVsDynamic = 9;
constexpr uint32_t kScaleformVsDynamicAlt = 10;
constexpr std::size_t kMaxTrackedSampledDescriptorSets = 131072;
constexpr uint32_t kMinimumStandaloneScaleformDraws = 32;

struct ScaleformShaderDigest {
    std::string_view digest;
    uint32_t kind;
};

constexpr std::array kScaleformShaderDigests{
    ScaleformShaderDigest{
        "c548fb16ffcad58bc82526607d94e5eb5d95212f2d0e45029ed77ea281126954",
        kScaleformVsSolid},
    ScaleformShaderDigest{
        "7e80b2ba18f48b3a1083c7025dfc52b92dd19a163dfe5282bd7735c26e052eec",
        kScaleformFsSolid},
    ScaleformShaderDigest{
        "cac1bf972a2d665b0b688593cbd2c2aa23c0773c9697e08e79a79c80eb0281ca",
        kScaleformVsSolidMatrix},
    ScaleformShaderDigest{
        "f7a7fcf2eb5d5c1034c41beed15e370a099fe8b4afd44d73adff626c232dbeef",
        kScaleformFsSolidAlt},
    ScaleformShaderDigest{
        "94aa7744014bafc4fbde71daf6c5b0c3209fed00a3ea921a18642b6387d2a909",
        kScaleformVsTexture},
    ScaleformShaderDigest{
        "2cc1b6a16f650e0e362781c46bd6cd3bdb8bbe3e9258674f1e18ad9a73d305a0",
        kScaleformFsTexture},
    ScaleformShaderDigest{
        "be3c4cd625e3be82bd10bb5567646583fc91619739b14a59385b54aa4de5def1",
        kScaleformVsTextureAlt},
    ScaleformShaderDigest{
        "80e5882326a4dd2370e02785389695049583e7c7894f6a9b3f73c2e3c413da89",
        kScaleformFsTextureAlt},
    ScaleformShaderDigest{
        "2aa06aa42d535fdefccd83bd124d049c2ade5a2c31a34a2c83281345f18340d4",
        kScaleformVsDynamic},
    ScaleformShaderDigest{
        "9cd5ccf2c0ca83ac61419d196bae6082b12dd9c193baecb25ab602895d27a293",
        kScaleformVsDynamicAlt},
};

constexpr std::array<std::size_t, 10> kScaleformShaderSizes{
    676, 920, 1000, 1188, 1748, 1988, 2036, 2276, 2444, 2916};

std::optional<std::string> sha256_hex(
    const void* data, std::size_t size) noexcept {
    if (data == nullptr || size == 0 || size > ULONG_MAX) {
        return std::nullopt;
    }
    BCRYPT_ALG_HANDLE algorithm{};
    BCRYPT_HASH_HANDLE hash{};
    std::array<uint8_t, 32> digest{};
    if (BCryptOpenAlgorithmProvider(
            &algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0) {
        return std::nullopt;
    }
    const auto close = [&]() {
        if (hash != nullptr) {
            BCryptDestroyHash(hash);
        }
        BCryptCloseAlgorithmProvider(algorithm, 0);
    };
    if (BCryptCreateHash(
            algorithm, &hash, nullptr, 0, nullptr, 0, 0) < 0 ||
        BCryptHashData(
            hash,
            reinterpret_cast<PUCHAR>(const_cast<void*>(data)),
            static_cast<ULONG>(size),
            0) < 0 ||
        BCryptFinishHash(
            hash, digest.data(), static_cast<ULONG>(digest.size()), 0) < 0) {
        close();
        return std::nullopt;
    }
    close();

    constexpr char digits[] = "0123456789abcdef";
    std::string result(digest.size() * 2, '0');
    for (std::size_t index{}; index < digest.size(); ++index) {
        result[index * 2] = digits[digest[index] >> 4U];
        result[index * 2 + 1] = digits[digest[index] & 0x0fU];
    }
    return result;
}

std::optional<uint32_t> scaleform_shader_kind(
    std::string_view digest) noexcept {
    for (const auto& known : kScaleformShaderDigests) {
        if (known.digest == digest) {
            return known.kind;
        }
    }
    return std::nullopt;
}

bool scaleform_shader_pair(
    uint32_t vertex, uint32_t fragment, bool& textured) noexcept {
    textured = false;
    if ((vertex == kScaleformVsSolid &&
            fragment == kScaleformFsSolid) ||
        (vertex == kScaleformVsSolidMatrix &&
            fragment == kScaleformFsSolidAlt) ||
        (vertex == kScaleformVsDynamic &&
            fragment == kScaleformFsSolid) ||
        (vertex == kScaleformVsDynamicAlt &&
            fragment == kScaleformFsSolidAlt)) {
        return true;
    }
    if ((vertex == kScaleformVsTexture &&
            fragment == kScaleformFsTexture) ||
        (vertex == kScaleformVsTextureAlt &&
            fragment == kScaleformFsTextureAlt)) {
        textured = true;
        return true;
    }
    return false;
}

bool ui_render_pass_compatible(
    const VkRenderPassCreateInfo* info) noexcept {
    if (info == nullptr || info->attachmentCount != 2 ||
        info->pAttachments == nullptr || info->subpassCount != 1 ||
        info->pSubpasses == nullptr) {
        return false;
    }
    const auto& color = info->pAttachments[0];
    const auto& depth = info->pAttachments[1];
    const auto& subpass = info->pSubpasses[0];
    return color.format == VK_FORMAT_R16G16B16A16_SFLOAT &&
        color.samples == VK_SAMPLE_COUNT_1_BIT &&
        depth.format == VK_FORMAT_D32_SFLOAT_S8_UINT &&
        depth.samples == VK_SAMPLE_COUNT_1_BIT &&
        subpass.pipelineBindPoint == VK_PIPELINE_BIND_POINT_GRAPHICS &&
        subpass.colorAttachmentCount == 1 &&
        subpass.pColorAttachments != nullptr &&
        subpass.pColorAttachments[0].attachment == 0 &&
        subpass.pDepthStencilAttachment != nullptr &&
        subpass.pDepthStencilAttachment->attachment == 1;
}

bool ui_render_pass_signature(const VkRenderPassCreateInfo* info) noexcept {
    if (!ui_render_pass_compatible(info)) {
        return false;
    }
    const auto& color = info->pAttachments[0];
    const auto& depth = info->pAttachments[1];
    return
        color.loadOp == VK_ATTACHMENT_LOAD_OP_LOAD &&
        color.storeOp == VK_ATTACHMENT_STORE_OP_STORE &&
        color.initialLayout == VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL &&
        color.finalLayout == VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL &&
        depth.loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR &&
        depth.initialLayout ==
            VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL &&
        depth.finalLayout ==
            VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
}

uint32_t find_memory_type(
    uint32_t type_bits,
    const VkPhysicalDeviceMemoryProperties& properties,
    VkMemoryPropertyFlags required) noexcept {
    for (uint32_t index{}; index < properties.memoryTypeCount; ++index) {
        if ((type_bits & (1U << index)) != 0 &&
            (properties.memoryTypes[index].propertyFlags & required) ==
                required) {
            return index;
        }
    }
    return properties.memoryTypeCount;
}

} // namespace

void VulkanUiOverlayProbe::configure(
    bool tracking_enabled, bool hdr_capture_enabled,bool composed_menus) {
    std::scoped_lock lock{m_mutex};
    m_compose_menus=composed_menus;
    m_enabled = tracking_enabled;
    m_hdr_capture_enabled = tracking_enabled && hdr_capture_enabled;
    if (!tracking_enabled) {
        m_commands.clear();
        m_command_buffer_pools.clear();
        m_pool_command_buffers.clear();
    }
    if (!m_hdr_capture_enabled) {
        destroy_async_readback_locked();
        m_accumulated_overlay = {};
    }
}

void VulkanUiOverlayProbe::on_create_shader_module(
    VkShaderModule shader_module,
    const VkShaderModuleCreateInfo* create_info) {
    if (shader_module == VK_NULL_HANDLE || create_info == nullptr ||
        create_info->pCode == nullptr || create_info->codeSize == 0) {
        return;
    }
    if (std::ranges::find(
            kScaleformShaderSizes, create_info->codeSize) ==
        kScaleformShaderSizes.end()) {
        return;
    }
    const auto digest =
        sha256_hex(create_info->pCode, create_info->codeSize);
    if (!digest) {
        return;
    }
    const auto kind = scaleform_shader_kind(*digest);
    if (!kind) {
        return;
    }
    std::scoped_lock lock{m_mutex};
    if (m_enabled) {
        m_scaleform_shader_kinds.insert_or_assign(shader_module, *kind);
    }
}

void VulkanUiOverlayProbe::on_destroy_shader_module(
    VkShaderModule shader_module) {
    std::scoped_lock lock{m_mutex};
    m_scaleform_shader_kinds.erase(shader_module);
}

void VulkanUiOverlayProbe::on_create_graphics_pipelines(
    uint32_t create_info_count,
    const VkGraphicsPipelineCreateInfo* create_infos,
    const VkPipeline* pipelines) {
    if (create_info_count == 0 || create_infos == nullptr ||
        pipelines == nullptr) {
        return;
    }
    std::scoped_lock lock{m_mutex};
    if (!m_enabled) {
        return;
    }
    for (uint32_t index{}; index < create_info_count; ++index) {
        if (pipelines[index] == VK_NULL_HANDLE) {
            continue;
        }
        uint32_t vertex{};
        uint32_t fragment{};
        for (uint32_t stage{}; stage < create_infos[index].stageCount;
             ++stage) {
            const auto& shader = create_infos[index].pStages[stage];
            const auto known =
                m_scaleform_shader_kinds.find(shader.module);
            if (known == m_scaleform_shader_kinds.end()) {
                continue;
            }
            if ((shader.stage & VK_SHADER_STAGE_VERTEX_BIT) != 0) {
                vertex = known->second;
            } else if (
                (shader.stage & VK_SHADER_STAGE_FRAGMENT_BIT) != 0) {
                fragment = known->second;
            }
        }
        bool textured{};
        if (!scaleform_shader_pair(vertex, fragment, textured)) {
            continue;
        }
        const auto& info = create_infos[index];
        const auto valid_blend =
            info.pColorBlendState != nullptr &&
            info.pColorBlendState->attachmentCount == 1 &&
            info.pColorBlendState->pAttachments != nullptr &&
            info.pColorBlendState->pAttachments[0].blendEnable == VK_TRUE;
        const auto valid_depth =
            info.pDepthStencilState != nullptr &&
            info.pDepthStencilState->depthTestEnable == VK_FALSE &&
            info.pDepthStencilState->depthWriteEnable == VK_FALSE;
        const auto valid_raster =
            info.pMultisampleState != nullptr &&
            info.pMultisampleState->rasterizationSamples ==
                VK_SAMPLE_COUNT_1_BIT;
        if (!valid_blend || !valid_depth || !valid_raster) {
            continue;
        }
        const auto* vi=info.pVertexInputState;
        bool mirror=info.stageCount==2 && !info.pDepthStencilState->stencilTestEnable && info.layout &&
            vi && vi->vertexBindingDescriptionCount==1 && vi->pVertexBindingDescriptions &&
            vi->pVertexBindingDescriptions[0].binding==0 && !info.subpass;
        unsigned dynamic{};
        const auto constant_factor=[](VkBlendFactor f) {
            return f==VK_BLEND_FACTOR_CONSTANT_COLOR || f==VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR ||
                   f==VK_BLEND_FACTOR_CONSTANT_ALPHA || f==VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA;
        };
        const auto& blend=info.pColorBlendState->pAttachments[0];
        if(const auto* ds=info.pDynamicState) for(uint32_t i=0;i<ds->dynamicStateCount;++i) {
            const auto state=ds->pDynamicStates[i];
            switch(state) {
            case VK_DYNAMIC_STATE_VIEWPORT:
            case VK_DYNAMIC_STATE_SCISSOR:
                break;
            case VK_DYNAMIC_STATE_DEPTH_BIAS:
                mirror &= info.pRasterizationState && !info.pRasterizationState->depthBiasEnable;
                break;
            case VK_DYNAMIC_STATE_BLEND_CONSTANTS:
                mirror &= !constant_factor(blend.srcColorBlendFactor) && !constant_factor(blend.dstColorBlendFactor) &&
                          !constant_factor(blend.srcAlphaBlendFactor) && !constant_factor(blend.dstAlphaBlendFactor);
                break;
            case VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK:
            case VK_DYNAMIC_STATE_STENCIL_WRITE_MASK:
            case VK_DYNAMIC_STATE_STENCIL_REFERENCE:
                mirror &= !info.pDepthStencilState->stencilTestEnable;
                break;
            default:
                mirror=false;
                continue;
            }
            // Equal masks across all copied draws preserve otherwise unused
            // dynamic bindings on return to the game's command stream.
            dynamic|=1u<<static_cast<unsigned>(state);
        }
        m_scaleform_pipelines.insert_or_assign(pipelines[index], ScaleformPipelineInfo{
            textured,(vertex << 8U) | fragment,mirror ? info.layout : VK_NULL_HANDLE,dynamic});
        if (!m_logged_scaleform_pipeline) {
            std::ostringstream stream;
            stream
                << "Detroit UI classifier found a capture-verified Scaleform pipeline"
                << " pipeline=0x" << std::hex
                << reinterpret_cast<std::uintptr_t>(pipelines[index])
                << " textured=" << std::boolalpha << textured;
            log::write(log::Level::Info, stream.str());
            m_logged_scaleform_pipeline = true;
        }
    }
}

void VulkanUiOverlayProbe::on_destroy_pipeline(VkPipeline pipeline) {
    std::scoped_lock lock{m_mutex};
    m_scaleform_pipelines.erase(pipeline);
}

void VulkanUiOverlayProbe::on_update_descriptor_sets(
    uint32_t write_count,
    const VkWriteDescriptorSet* writes,
    uint32_t copy_count,
    const VkCopyDescriptorSet* copies) {
    std::scoped_lock lock{m_mutex};
    if (!m_enabled) {
        return;
    }
    for (uint32_t index{}; index < write_count; ++index) {
        const auto& write = writes[index];
        if (write.dstSet == VK_NULL_HANDLE || write.dstBinding != 2 ||
            write.dstArrayElement != 0 || write.descriptorCount == 0) {
            continue;
        }
        if ((write.descriptorType ==
                 VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER ||
                write.descriptorType ==
                    VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE) &&
            write.pImageInfo != nullptr) {
            const auto& image = write.pImageInfo[0];
            m_scaleform_sampled_images.insert_or_assign(
                write.dstSet,
                SampledImageInfo{
                    image.sampler, image.imageView, image.imageLayout});
        } else {
            m_scaleform_sampled_images.erase(write.dstSet);
        }
    }
    for (uint32_t index{}; index < copy_count; ++index) {
        const auto& copy = copies[index];
        if (copy.dstBinding != 2 || copy.dstArrayElement != 0 ||
            copy.srcBinding != 2 || copy.srcArrayElement != 0 ||
            copy.descriptorCount == 0) {
            continue;
        }
        const auto source =
            m_scaleform_sampled_images.find(copy.srcSet);
        if (source == m_scaleform_sampled_images.end()) {
            m_scaleform_sampled_images.erase(copy.dstSet);
        } else {
            m_scaleform_sampled_images.insert_or_assign(
                copy.dstSet, source->second);
        }
    }
    if (m_scaleform_sampled_images.size() >
        kMaxTrackedSampledDescriptorSets) {
        m_scaleform_sampled_images.clear();
        if (!m_logged_descriptor_overflow) {
            log::write(
                log::Level::Warning,
                "Detroit UI descriptor tracker reached its bounded cache; stale sampled-image identities were discarded safely");
            m_logged_descriptor_overflow = true;
        }
    }
}

void VulkanUiOverlayProbe::on_bind_descriptor_sets(
    VkCommandBuffer command_buffer,
    VkPipelineBindPoint pipeline_bind_point,
    uint32_t first_set,
    uint32_t descriptor_set_count,
    const VkDescriptorSet* descriptor_sets, VkPipelineLayout layout, uint32_t dynamic_offsets) {
    if (pipeline_bind_point != VK_PIPELINE_BIND_POINT_GRAPHICS ||
        descriptor_set_count == 0 || descriptor_sets == nullptr) {
        return;
    }
    std::scoped_lock lock{m_mutex};
    if (!m_enabled) {
        return;
    }
    auto& command = m_commands[command_buffer];
    auto& menu=command.menu;
    if(menu.active && !menu.bad) {
        if(first_set || descriptor_set_count!=1 || dynamic_offsets || !layout || !descriptor_sets[0]) menu.reject("descriptor-binding");
        else {menu.next.layout=layout;menu.next.set=descriptor_sets[0];menu.known|=1;menu.binds|=1;}
    }
    for (uint32_t index{}; index < descriptor_set_count; ++index) {
        command.descriptor_sets.insert_or_assign(
            first_set + index, descriptor_sets[index]);
    }
}

void VulkanUiOverlayProbe::on_bind_pipeline(
    VkCommandBuffer command_buffer,
    VkPipelineBindPoint pipeline_bind_point,
    VkPipeline pipeline) {
    if (pipeline_bind_point != VK_PIPELINE_BIND_POINT_GRAPHICS) {
        return;
    }
    std::scoped_lock lock{m_mutex};
    if (m_enabled) {
        auto& cmd=m_commands[command_buffer];
        cmd.graphics_pipeline=pipeline;
        auto& m=cmd.menu;
        if(m.active && !m.bad) {
            const auto it=m_scaleform_pipelines.find(pipeline);
            if(it==m_scaleform_pipelines.end() || !it->second.menu_layout ||
                (!m.draws.empty() && m.dynamic_mask!=it->second.dynamic_mask)) m.reject("pipeline-shape");
            else {m.dynamic_mask=it->second.dynamic_mask;m.next.pipeline=pipeline;m.known|=8;m.binds|=8;}
        }
    }
}

void VulkanUiOverlayProbe::menu_image(VkImage image,const VkImageCreateInfo* ci) {
    if(!image) return;
    std::scoped_lock lock{m_mutex};
    m_menu_images.erase(image);
    // Detroit's captured HDR attachment is alias-capable. Copy only from
    // the actual framebuffer image immediately after STORE, never from a sibling alias.
    if(m_compose_menus && ci && !ci->pNext && !(ci->flags & ~VkImageCreateFlags(VK_IMAGE_CREATE_ALIAS_BIT)) &&
       ci->format==VK_FORMAT_R16G16B16A16_SFLOAT && ci->imageType==VK_IMAGE_TYPE_2D &&
       ci->samples==VK_SAMPLE_COUNT_1_BIT && ci->mipLevels==1 && ci->arrayLayers==1 && ci->extent.depth==1 &&
       (ci->usage&VK_IMAGE_USAGE_TRANSFER_SRC_BIT) && (ci->usage&VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) &&
       ci->extent.width==1920 && ci->extent.height==1080)
        m_menu_images.emplace(image,VkExtent2D{ci->extent.width,ci->extent.height});
}

void VulkanUiOverlayProbe::on_create_image_view(
    VkImageView image_view,
    const VkImageViewCreateInfo* create_info) {
    if (image_view == VK_NULL_HANDLE || create_info == nullptr) {
        return;
    }
    std::scoped_lock lock{m_mutex};
    if (m_enabled) {
        m_image_views.insert_or_assign(
            image_view,
            ImageViewInfo{create_info->image, create_info->format,
                m_menu_images.contains(create_info->image) && !create_info->pNext && !create_info->flags &&
                create_info->viewType==VK_IMAGE_VIEW_TYPE_2D &&
                create_info->components.r==VK_COMPONENT_SWIZZLE_IDENTITY && create_info->components.g==VK_COMPONENT_SWIZZLE_IDENTITY &&
                create_info->components.b==VK_COMPONENT_SWIZZLE_IDENTITY && create_info->components.a==VK_COMPONENT_SWIZZLE_IDENTITY &&
                create_info->format==VK_FORMAT_R16G16B16A16_SFLOAT &&
                create_info->subresourceRange.aspectMask==VK_IMAGE_ASPECT_COLOR_BIT &&
                create_info->subresourceRange.baseMipLevel==0 && create_info->subresourceRange.levelCount==1 &&
                create_info->subresourceRange.baseArrayLayer==0 && create_info->subresourceRange.layerCount==1});
    }
}

void VulkanUiOverlayProbe::on_destroy_image_view(VkImageView image_view) {
    std::scoped_lock lock{m_mutex};
    m_image_views.erase(image_view);
}

void VulkanUiOverlayProbe::on_create_render_pass(
    const GameVulkanCopyContext& context,
    VkRenderPass render_pass,
    const VkRenderPassCreateInfo* create_info) {
    if (render_pass == VK_NULL_HANDLE || create_info == nullptr) {
        return;
    }
    std::scoped_lock lock{m_mutex};
    if (!m_hdr_capture_enabled) {
        return;
    }
    RenderPassInfo info{};
    info.ui_signature = ui_render_pass_signature(create_info);
    info.ui_compatible = ui_render_pass_compatible(create_info);
    if (info.ui_signature) {
        const auto& depth = create_info->pAttachments[1];
        info.depth_discardable = depth.stencilLoadOp != VK_ATTACHMENT_LOAD_OP_LOAD &&
            depth.storeOp == VK_ATTACHMENT_STORE_OP_DONT_CARE &&
            depth.stencilStoreOp == VK_ATTACHMENT_STORE_OP_DONT_CARE;
    }
    info.device = context.device;
    info.get_proc = context.get_device_proc_addr;
    if (info.ui_signature && context.device != VK_NULL_HANDLE &&
        context.get_device_proc_addr != nullptr) {
        const auto create_render_pass =
            reinterpret_cast<PFN_vkCreateRenderPass>(
                context.get_device_proc_addr(
                    context.device, "vkCreateRenderPass"));
        info.destroy_render_pass =
            reinterpret_cast<PFN_vkDestroyRenderPass>(
                context.get_device_proc_addr(
                    context.device, "vkDestroyRenderPass"));
        if (create_render_pass != nullptr) {
            std::vector<VkAttachmentDescription> attachments(
                create_info->pAttachments,
                create_info->pAttachments +
                    create_info->attachmentCount);
            attachments[0].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
            attachments[1].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
            attachments[1].storeOp = attachments[1].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
            attachments[0].stencilLoadOp =
                VK_ATTACHMENT_LOAD_OP_DONT_CARE;
            VkRenderPassCreateInfo redirected = *create_info;
            redirected.pAttachments = attachments.data();
            if (create_render_pass(
                    context.device, &redirected, nullptr,
                    &info.redirected) != VK_SUCCESS) {
                info.redirected = VK_NULL_HANDLE;
            }
        }
    }
    m_render_passes.insert_or_assign(render_pass, info);
    if (info.ui_signature && info.redirected != VK_NULL_HANDLE &&
        !m_logged_render_pass) {
        m_logged_render_pass = true;
        log::write(
            log::Level::Info,
            "Detroit UI extraction created a render-pass-compatible transparent Scaleform target");
    }
}

void VulkanUiOverlayProbe::on_destroy_render_pass(VkRenderPass render_pass) {
    std::scoped_lock lock{m_mutex};
    const auto tracked = m_render_passes.find(render_pass);
    if (tracked != m_render_passes.end()) {
        if (tracked->second.redirected != VK_NULL_HANDLE &&
            tracked->second.destroy_render_pass != nullptr) {
            tracked->second.destroy_render_pass(
                tracked->second.device,
                tracked->second.redirected, nullptr);
        }
        m_render_passes.erase(tracked);
    }
}

void VulkanUiOverlayProbe::on_create_framebuffer(
    const GameVulkanCopyContext& context,
    VkFramebuffer framebuffer,
    const VkFramebufferCreateInfo* create_info) {
    if (framebuffer == VK_NULL_HANDLE || create_info == nullptr) {
        return;
    }
    std::scoped_lock lock{m_mutex};
    if (!m_hdr_capture_enabled) {
        return;
    }
    FramebufferInfo info{};
    if (m_framebuffer_generation == UINT64_MAX) return;
    info.generation = ++m_framebuffer_generation;
    info.extent = VkExtent2D{create_info->width, create_info->height};
    info.device = context.device;
    info.original_render_pass = create_info->renderPass;
    info.create_flags = create_info->flags;
    info.layers = create_info->layers;
    if (create_info->attachmentCount != 0 &&
        create_info->pAttachments != nullptr) {
        info.attachments.assign(
            create_info->pAttachments,
            create_info->pAttachments +
                create_info->attachmentCount);
    }
    const auto imageless =
        (create_info->flags & VK_FRAMEBUFFER_CREATE_IMAGELESS_BIT) != 0;
    info.imageless = imageless;
    if (!imageless && create_info->attachmentCount >= 1 &&
        create_info->pAttachments != nullptr) {
        if (const auto view = m_image_views.find(create_info->pAttachments[0]);
            view != m_image_views.end()) {
            info.color_image = view->second.image;
            info.color_format = view->second.format;
            info.copyable_color=view->second.copyable && info.layers==1;
        }
    }
    m_framebuffers.insert_or_assign(framebuffer, std::move(info));
}

void VulkanUiOverlayProbe::on_destroy_framebuffer(VkFramebuffer framebuffer) {
    std::scoped_lock lock{m_mutex};
    const auto tracked = m_framebuffers.find(framebuffer);
    if (tracked != m_framebuffers.end()) {
        // Detroit's submission fence does not cover our subsequent transfer.
        // Keep the private image alive until all ring slots reading it retire.
        if (pending_source_locked(tracked->second.private_color_image)) {
            m_retired_targets.push_back(std::move(tracked->second));
        } else {
            destroy_private_framebuffer_locked(tracked->second);
        }
        m_framebuffers.erase(tracked);
    }
}

void VulkanUiOverlayProbe::invalidate_command_buffer_locked(
    VkCommandBuffer command_buffer) {
    m_commands.erase(command_buffer);
}

void VulkanUiOverlayProbe::on_allocate_command_buffers(
    VkCommandPool command_pool,
    uint32_t command_buffer_count,
    const VkCommandBuffer* command_buffers) {
    if (command_pool == VK_NULL_HANDLE || command_buffer_count == 0 ||
        command_buffers == nullptr) {
        return;
    }
    std::scoped_lock lock{m_mutex};
    if (!m_enabled) {
        return;
    }
    auto& pool_commands = m_pool_command_buffers[command_pool];
    for (uint32_t index{}; index < command_buffer_count; ++index) {
        const auto command_buffer = command_buffers[index];
        if (command_buffer == VK_NULL_HANDLE) {
            continue;
        }
        if (const auto old_pool = m_command_buffer_pools.find(command_buffer);
            old_pool != m_command_buffer_pools.end() &&
            old_pool->second != command_pool) {
            if (auto tracked = m_pool_command_buffers.find(old_pool->second);
                tracked != m_pool_command_buffers.end()) {
                tracked->second.erase(command_buffer);
            }
        }
        invalidate_command_buffer_locked(command_buffer);
        m_command_buffer_pools.insert_or_assign(command_buffer, command_pool);
        pool_commands.insert(command_buffer);
    }
}

void VulkanUiOverlayProbe::on_free_command_buffers(
    VkCommandPool command_pool,
    uint32_t command_buffer_count,
    const VkCommandBuffer* command_buffers) {
    if (command_buffer_count == 0 || command_buffers == nullptr) {
        return;
    }
    std::scoped_lock lock{m_mutex};
    auto tracked_pool = m_pool_command_buffers.find(command_pool);
    for (uint32_t index{}; index < command_buffer_count; ++index) {
        const auto command_buffer = command_buffers[index];
        invalidate_command_buffer_locked(command_buffer);
        m_command_buffer_pools.erase(command_buffer);
        if (tracked_pool != m_pool_command_buffers.end()) {
            tracked_pool->second.erase(command_buffer);
        }
    }
    if (tracked_pool != m_pool_command_buffers.end() &&
        tracked_pool->second.empty()) {
        m_pool_command_buffers.erase(tracked_pool);
    }
}

void VulkanUiOverlayProbe::on_reset_command_buffer(
    VkCommandBuffer command_buffer) {
    std::scoped_lock lock{m_mutex};
    invalidate_command_buffer_locked(command_buffer);
}

void VulkanUiOverlayProbe::on_reset_command_pool(VkCommandPool command_pool) {
    std::scoped_lock lock{m_mutex};
    const auto tracked = m_pool_command_buffers.find(command_pool);
    if (tracked == m_pool_command_buffers.end()) {
        return;
    }
    for (const auto command_buffer : tracked->second) {
        invalidate_command_buffer_locked(command_buffer);
    }
}

void VulkanUiOverlayProbe::on_destroy_command_pool(
    VkCommandPool command_pool) {
    std::scoped_lock lock{m_mutex};
    const auto tracked = m_pool_command_buffers.find(command_pool);
    if (tracked == m_pool_command_buffers.end()) {
        return;
    }
    for (const auto command_buffer : tracked->second) {
        invalidate_command_buffer_locked(command_buffer);
        m_command_buffer_pools.erase(command_buffer);
    }
    m_pool_command_buffers.erase(tracked);
}

void VulkanUiOverlayProbe::PassLedger::begin(VkRenderPass pass,VkFramebuffer fb,bool eligible) {
    if(active.ordinal || ordinal==UINT32_MAX) {invalid=true; return;}
    active={++ordinal,eligible ? pass : VK_NULL_HANDLE,eligible ? fb : VK_NULL_HANDLE};
    draws=verified=0;
    draw_shape=14695981039346656037ULL;
}
void VulkanUiOverlayProbe::PassLedger::draw(bool scaleform, uint32_t shader_pair, uint32_t simple_index_count) {
    if(!active.ordinal || !active.pass) {has_other_draws=true;return;}
    if(draws==UINT32_MAX) {invalid=true;return;}
    ++draws;
    if(scaleform) ++verified;
    if (!shader_pair || !simple_index_count) draw_shape = 0;
    else if (draw_shape) {
        draw_shape = (draw_shape ^ shader_pair) * 1099511628211ULL;
        draw_shape = (draw_shape ^ simple_index_count) * 1099511628211ULL;
    }
}
void VulkanUiOverlayProbe::PassLedger::end() {
    if(!active.ordinal) {invalid=true;return;}
    if(active.pass && draws) {
        if(draws!=verified || verified<kMinimumStandaloneScaleformDraws) has_other_draws=true;
        else if(candidate.ordinal) invalid=true;
        else {candidate=active;candidate_draws=verified;candidate_shape=draw_shape;}
    }
    active={};draws=verified=0;
}
bool VulkanUiOverlayProbe::PassLedger::reviewed_bottom_up_menu(VkExtent2D extent) const {
    // Row convention only, never an admission token. Based on the ordered shader
    // pairs and indexed draws of the two pixel-verified 1920x1080 menu passes.
    return complete() && extent.width == 1920 && extent.height == 1080 &&
        ((candidate_draws == 90 && candidate_shape == 0xd81ce96d4445a479ULL) ||
         (candidate_draws == 165 && candidate_shape == 0xc523164903bed1a4ULL));
}
void VulkanUiOverlayProbe::menu_guard(VkCommandBuffer cb,bool enter) {
    std::scoped_lock lock{m_mutex};
    if(auto it=m_commands.find(cb);it!=m_commands.end()) {
        if(it->second.menu.active) it->second.menu.bad=true;
        auto& depth=it->second.guard_depth;
        if(enter) { if(depth!=UINT32_MAX) ++depth; }
        else if(depth && depth!=UINT32_MAX) --depth;
        else depth=UINT32_MAX;
    }
}
void VulkanUiOverlayProbe::menu_vertex(VkCommandBuffer cb,VkBuffer buf,VkDeviceSize offset) {
    std::scoped_lock lock{m_mutex};
    if(auto it=m_commands.find(cb);it!=m_commands.end() && it->second.menu.active) {
        auto& m=it->second.menu;
        if(!buf) m.reject("vertex-binding");
        else {m.next.vertex=buf;m.next.vertex_offset=offset;m.known|=4;m.binds|=4;}
    }
}
void VulkanUiOverlayProbe::menu_index(VkCommandBuffer cb,VkBuffer buf,VkDeviceSize offset) {
    std::scoped_lock lock{m_mutex};
    if(auto it=m_commands.find(cb);it!=m_commands.end() && it->second.menu.active) {
        auto& m=it->second.menu;
        if(!buf) m.reject("index-binding");
        else {m.next.index=buf;m.next.index_offset=offset;m.known|=2;m.binds|=2;}
    }
}
void VulkanUiOverlayProbe::menu_viewport(VkCommandBuffer cb,const VkViewport* v) {
    std::scoped_lock lock{m_mutex};
    if(auto it=m_commands.find(cb);it!=m_commands.end() && it->second.menu.active) {
        auto& m=it->second.menu;
        if(!v || !m.draws.empty()) m.reject("viewport");
        m.viewport=v && v->x==0 && v->y==0 && v->width==1920 && v->height==1080 && v->minDepth==0 && v->maxDepth==1;
    }
}
void VulkanUiOverlayProbe::menu_scissor(VkCommandBuffer cb,const VkRect2D* r) {
    std::scoped_lock lock{m_mutex};
    if(auto it=m_commands.find(cb);it!=m_commands.end() && it->second.menu.active) {
        auto& m=it->second.menu;
        if(!r || !m.draws.empty()) m.reject("scissor");
        m.scissor=r && !r->offset.x && !r->offset.y && r->extent.width==1920 && r->extent.height==1080;
    }
}

void VulkanUiOverlayProbe::on_end_render_pass(VkCommandBuffer cb,bool can_emit) {
    std::scoped_lock lock{m_mutex};
    const auto it=m_commands.find(cb);
    if(!m_hdr_capture_enabled || it==m_commands.end()) return;
    auto& cmd=it->second;
    const auto key=cmd.passes.active;
    cmd.passes.end();
    auto& m=cmd.menu;
    if(!m.active) return;
    m.active=false;
    if(m.bad || m.binds || !cmd.passes.complete() || cmd.passes.candidate!=key ||
        cmd.passes.candidate_draws!=m.draws.size() || m.draws.size()<kMinimumStandaloneScaleformDraws) return;
    m.eligible=true;
    const auto f=m_framebuffers.find(key.framebuffer);
    const auto r=m_render_passes.find(key.pass);
    if(cmd.guard_depth || !can_emit || f==m_framebuffers.end() || r==m_render_passes.end() || !r->second.get_proc ||
        f->second.generation!=m.generation || !f->second.private_framebuffer || !r->second.redirected) return;
    const auto& fb=f->second;
    // These commands run after the real pass in the same primary, before any
    // later writes can change the inputs. Rebind only the state Detroit bound
    // on every draw, ending on the exact same layout, pipeline, and buffers.
    const auto proc=[&](auto& fn,const char* name) {
        fn=reinterpret_cast<std::remove_reference_t<decltype(fn)>>(r->second.get_proc(fb.device,name));
        return bool(fn);
    };
    if(m_compose_menus && fb.copyable_color && m_menu_images.contains(fb.color_image)) {
        std::array<uint32_t,166> shape{};
        bool representable=m.draws.size()<=shape.size();
        if(representable) for(size_t i=0;i<m.draws.size();++i) {
            const auto p=m_scaleform_pipelines.find(m.draws[i].pipeline);
            if(p==m_scaleform_pipelines.end() || m.draws[i].indices>UINT16_MAX) {representable=false;break;}
            shape[i]=(p->second.shader_pair<<16)|m.draws[i].indices;
        }
        const auto draws=std::span(shape).first(representable ? m.draws.size() : 0);
        const auto known_menu=ui::is_composed_menu(draws);
        PFN_vkCmdPipelineBarrier sync{};PFN_vkCmdCopyImage copy{};
        if(known_menu &&
           proc(sync,"vkCmdPipelineBarrier") && proc(copy,"vkCmdCopyImage")) {
            // Snapshot the STORED result at this exact pass boundary, never a
            // later use of the game attachment. Restore its layout before continuing.
            VkImageMemoryBarrier b[2]{{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER},{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER}};
            for(auto& x:b) {x.srcQueueFamilyIndex=x.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
                x.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};}
            b[0].image=fb.color_image;b[0].srcAccessMask=VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
            b[0].dstAccessMask=VK_ACCESS_TRANSFER_READ_BIT;b[0].oldLayout=VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            b[0].newLayout=VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            b[1].image=fb.private_color_image;b[1].srcAccessMask=VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT;
            b[1].dstAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;b[1].oldLayout=VK_IMAGE_LAYOUT_UNDEFINED;
            b[1].newLayout=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            sync(cb,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,0,nullptr,0,nullptr,2,b);
            VkImageCopy region{};region.srcSubresource=region.dstSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,1};
            region.extent={fb.extent.width,fb.extent.height,1};
            copy(cb,b[0].image,b[0].newLayout,b[1].image,b[1].newLayout,1,&region);
            for(auto& x:b) {x.srcAccessMask=x.dstAccessMask;x.dstAccessMask=VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT;
                x.oldLayout=x.newLayout;x.newLayout=VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;}
            sync(cb,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,0,0,nullptr,0,nullptr,2,b);
            m.composed=m.mirrored=true;
            return;
        }
        if(!draws.empty() && !known_menu && m_unrecognized_menu_shapes.back()==0) {
            uint64_t signature=0xcbf29ce484222325ull;
            for(const auto v:draws) signature=(signature^v)*0x100000001b3ull;
            if(!signature) signature=1;
            if(std::ranges::find(m_unrecognized_menu_shapes,signature)==m_unrecognized_menu_shapes.end()) {
                *std::ranges::find(m_unrecognized_menu_shapes,uint64_t{0})=signature;
                std::ostringstream shape_log;
                shape_log<<"Detroit UI unrecognized composed-menu draw sequence (shader pair and index count):";
                for(const auto v:draws) shape_log<<' '<<std::hex<<v;
                log::write(log::Level::Info,shape_log.str());
            }
        }
    }
    if(m_compose_menus && !m_logged_controls_fallback) {
        std::ostringstream msg;
        msg << "Detroit UI using controls-only mirror: draws=" << m.draws.size()
            << " source_copyable=" << fb.copyable_color
            << " transfer_image_tracked=" << m_menu_images.contains(fb.color_image)
            << " (composed snapshot requires a known menu draw sequence and a copyable source)";
        log::write(log::Level::Info,msg.str());m_logged_controls_fallback=true;
    }
    PFN_vkCmdPipelineBarrier barrier{}; PFN_vkCmdBeginRenderPass begin{}; PFN_vkCmdEndRenderPass end{};
    PFN_vkCmdBindDescriptorSets sets{}; PFN_vkCmdBindIndexBuffer index{}; PFN_vkCmdBindVertexBuffers vertices{};
    PFN_vkCmdBindPipeline pipe{}; PFN_vkCmdDrawIndexed draw{};
    PFN_vkCmdSetViewport viewport{}; PFN_vkCmdSetScissor scissor{};
    if(!proc(barrier,"vkCmdPipelineBarrier") || !proc(begin,"vkCmdBeginRenderPass") || !proc(end,"vkCmdEndRenderPass") ||
        !proc(sets,"vkCmdBindDescriptorSets") || !proc(index,"vkCmdBindIndexBuffer") || !proc(vertices,"vkCmdBindVertexBuffers") ||
        !proc(pipe,"vkCmdBindPipeline") || !proc(draw,"vkCmdDrawIndexed") ||
        !proc(viewport,"vkCmdSetViewport") || !proc(scissor,"vkCmdSetScissor")) return;
    VkImageMemoryBarrier color{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    color.srcAccessMask=VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT|VK_ACCESS_TRANSFER_READ_BIT;
    color.dstAccessMask=VK_ACCESS_COLOR_ATTACHMENT_READ_BIT|VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    color.oldLayout=VK_IMAGE_LAYOUT_UNDEFINED;color.newLayout=VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    color.srcQueueFamilyIndex=color.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;color.image=fb.private_color_image;
    color.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
    auto depth=color;depth.srcAccessMask=VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    depth.dstAccessMask=VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT|VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    depth.newLayout=VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;depth.image=fb.private_depth_image;
    depth.subresourceRange.aspectMask=VK_IMAGE_ASPECT_DEPTH_BIT|VK_IMAGE_ASPECT_STENCIL_BIT;
    const VkImageMemoryBarrier barriers[]{color,depth};
    constexpr auto stages=VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT|VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT|VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    barrier(cb,stages|VK_PIPELINE_STAGE_TRANSFER_BIT,stages,0,0,nullptr,0,nullptr,2,barriers);
    const VkClearValue clears[]{VkClearValue{},m.depth_clear};
    const VkRect2D rect{{0,0},fb.extent};
    const VkViewport vp{0,0,float(fb.extent.width),float(fb.extent.height),0,1};
    VkRenderPassBeginInfo bi{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    bi.renderPass=r->second.redirected;bi.framebuffer=fb.private_framebuffer;bi.renderArea=rect;
    bi.clearValueCount=2;bi.pClearValues=clears;
    begin(cb,&bi,VK_SUBPASS_CONTENTS_INLINE);
    for(const auto& d:m.draws) {
        sets(cb,VK_PIPELINE_BIND_POINT_GRAPHICS,d.layout,0,1,&d.set,0,nullptr);
        index(cb,d.index,d.index_offset,VK_INDEX_TYPE_UINT16);
        vertices(cb,0,1,&d.vertex,&d.vertex_offset);
        pipe(cb,VK_PIPELINE_BIND_POINT_GRAPHICS,d.pipeline);
        if(m.dynamic_mask&1) viewport(cb,0,1,&vp);
        if(m.dynamic_mask&2) scissor(cb,0,1,&rect);
        draw(cb,d.indices,1,0,0,0);
    }
    end(cb);
    m.mirrored=true;
}
void VulkanUiOverlayProbe::on_non_inline_work(VkCommandBuffer cb) {
    std::scoped_lock lock{m_mutex};
    if(auto it=m_commands.find(cb);m_hdr_capture_enabled && it!=m_commands.end()) {
        auto& ledger=it->second.passes;
        if(it->second.menu.active) it->second.menu.bad=true;
        ledger.has_other_draws=true;
        if(ledger.active.pass) ledger.invalid=true;
    }
}
void VulkanUiOverlayProbe::on_begin_command_buffer(
    VkCommandBuffer command_buffer) {
    std::scoped_lock lock{m_mutex};
    if (m_enabled) {
        m_commands.insert_or_assign(command_buffer, CommandInfo{});
    }
}

bool VulkanUiOverlayProbe::redirect_begin_render_pass(
    VkCommandBuffer command_buffer,
    const VkRenderPassBeginInfo* begin_info,
    PFN_vkCmdPipelineBarrier pipeline_barrier,
    UiRenderPassRedirect& redirect, VkSubpassContents contents) {
    if (begin_info == nullptr) {
        return false;
    }
    std::scoped_lock lock{m_mutex};
    if (!m_hdr_capture_enabled) {
        return false;
    }
    const auto framebuffer = m_framebuffers.find(begin_info->framebuffer);
    const auto render_pass = m_render_passes.find(begin_info->renderPass);
    const auto verified_ui_pass =
        render_pass != m_render_passes.end() &&
        render_pass->second.ui_signature;
    auto& command = m_commands[command_buffer];
    command.passes.begin(begin_info->renderPass,begin_info->framebuffer,
        verified_ui_pass && contents==VK_SUBPASS_CONTENTS_INLINE && framebuffer!=m_framebuffers.end());
    if (!verified_ui_pass) {
        return false;
    }
    if (framebuffer == m_framebuffers.end()) {
        if (!m_logged_framebuffer_failure) {
            log::write(
                log::Level::Warning,
                "Detroit UI extraction blocked: the verified Scaleform render pass used an untracked framebuffer");
            m_logged_framebuffer_failure = true;
        }
        return false;
    }
    command.extent = framebuffer->second.extent;
    command.ui_signature = true;
    command.source_framebuffer = begin_info->framebuffer;
    auto& menu=command.menu;
    if(!command.passes.candidate.ordinal) {
        // Keep the actual candidate's state and first failure until submit.
        // A later empty compatible pass must not replace its diagnostics.
        menu={};
        menu.framebuffer=begin_info->framebuffer;menu.generation=framebuffer->second.generation;
        if(command.guard_depth) menu.reject("conditional-or-query-scope");
        else if(contents!=VK_SUBPASS_CONTENTS_INLINE || begin_info->pNext || framebuffer->second.imageless) menu.reject("begin-shape");
        else if(command.extent.width!=1920 || command.extent.height!=1080 || begin_info->renderArea.offset.x ||
            begin_info->renderArea.offset.y || begin_info->renderArea.extent.width!=command.extent.width ||
            begin_info->renderArea.extent.height!=command.extent.height) menu.reject("render-area");
        else if(begin_info->clearValueCount<2 || !begin_info->pClearValues) menu.reject("missing-depth-clear");
        else {menu.active=true;menu.depth_clear=begin_info->pClearValues[1];}
    }
    if(!pipeline_barrier) command.observation_only=true;
    // Always forward the original begin and all of its draws to Detroit.
    return false;
}

void VulkanUiOverlayProbe::on_draw(VkCommandBuffer command_buffer, uint32_t simple_index_count) {
    std::scoped_lock lock{m_mutex};
    const auto command = m_commands.find(command_buffer);
    if (!m_enabled || command == m_commands.end()) {
        return;
    }
    ++command->second.total_draws;
    const auto pipeline =
        m_scaleform_pipelines.find(command->second.graphics_pipeline);
    if (m_hdr_capture_enabled) {
        const bool matched = pipeline != m_scaleform_pipelines.end();
        command->second.passes.draw(matched, matched ? pipeline->second.shader_pair : 0, simple_index_count);
    }
    auto& m=command->second.menu;
    if(m.active && !m.bad) {
        if(!simple_index_count || m.known!=15 || !m.viewport || !m.scissor || m.draws.size()>=384 ||
            pipeline==m_scaleform_pipelines.end() || pipeline->second.menu_layout!=m.next.layout) m.reject("incomplete-indexed-draw");
        else {m.next.indices=simple_index_count;m.draws.push_back(m.next);m.binds=0;}
    }
    if (pipeline == m_scaleform_pipelines.end()) {
        return;
    }
    ++command->second.scaleform_draws;
    if (!pipeline->second.textured) {
        if (!m_logged_untextured_scaleform) {
            log::write(
                log::Level::Info,
                "Detroit UI classifier confirmed untextured Scaleform geometry; the captured UI is a draw family, not one finished sampled texture");
            m_logged_untextured_scaleform = true;
        }
        return;
    }
    const auto set = command->second.descriptor_sets.find(0);
    if (set == command->second.descriptor_sets.end()) {
        return;
    }
    const auto sampled = m_scaleform_sampled_images.find(set->second);
    if (sampled == m_scaleform_sampled_images.end() ||
        sampled->second.image_view == VK_NULL_HANDLE ||
        m_logged_sampled_image_views.contains(
            sampled->second.image_view)) {
        return;
    }
    m_logged_sampled_image_views.insert(sampled->second.image_view);
    const auto view = m_image_views.find(sampled->second.image_view);
    std::ostringstream stream;
    stream
        << "Detroit UI classifier captured a verified Scaleform sampled image descriptor"
        << " set=0 binding=2 descriptor_set=0x" << std::hex
        << reinterpret_cast<std::uintptr_t>(set->second)
        << " image_view=0x"
        << reinterpret_cast<std::uintptr_t>(sampled->second.image_view)
        << " image=0x"
        << (view != m_image_views.end()
                ? reinterpret_cast<std::uintptr_t>(view->second.image)
                : 0)
        << " sampler=0x"
        << reinterpret_cast<std::uintptr_t>(sampled->second.sampler)
        << " layout=" << std::dec
        << static_cast<int>(sampled->second.layout);
    log::write(log::Level::Info, stream.str());
}

bool VulkanUiOverlayProbe::is_verified_scaleform_draw(
    VkCommandBuffer command_buffer) {
    std::scoped_lock lock{m_mutex};
    const auto command = m_commands.find(command_buffer);
    return m_enabled && command != m_commands.end() &&
        m_scaleform_pipelines.contains(
        command->second.graphics_pipeline);
}

bool VulkanUiOverlayProbe::before_queue_submit(
    const GameVulkanCopyContext& context,
    PFN_vkQueueSubmit queue_submit,
    uint32_t submit_count,
    const VkSubmitInfo* submits,
    VkFence fence, UiReadbackRequest& request) {
    std::scoped_lock lock{m_mutex};
    request = {};
    if (!m_enabled || queue_submit == nullptr || submit_count == 0 ||
        submits == nullptr) {
        return false;
    }
    if (!m_logged_scaleform_submit) {
        uint32_t verified_draws{};
        for (uint32_t submit_index{}; submit_index < submit_count;
             ++submit_index) {
            if (submits[submit_index].pCommandBuffers == nullptr) {
                continue;
            }
            for (uint32_t command_index{};
                 command_index < submits[submit_index].commandBufferCount;
                 ++command_index) {
                const auto command = m_commands.find(
                    submits[submit_index].pCommandBuffers[command_index]);
                if (command != m_commands.end()) {
                    verified_draws += command->second.scaleform_draws;
                }
            }
        }
        if (verified_draws != 0) {
            std::ostringstream stream;
            stream
                << "Detroit UI classifier isolated a submitted Scaleform command family"
                << " scaleform_draws=" << verified_draws
                << "; eye-camera patching is suppressed for only these verified draws";
            log::write(log::Level::Info, stream.str());
            m_logged_scaleform_submit = true;
        }
    }
    collect_completed_readbacks_locked();
    if (!m_hdr_capture_enabled) {
        return false;
    }
    enum class MenuGate { NoSignature, PassIncomplete, MultipleCandidates, MirrorUnavailable, Ready };
    constexpr std::array gates{"no-signature","pass-incomplete","multiple-candidates","mirror-unavailable","ready"};
    const auto sample_gate=[&](MenuGate gate,VkCommandBuffer cb,const CommandInfo& cmd) {
        if(!m_compose_menus || cmd.scaleform_draws<16 || m_menu_gate_samples.back()) return;
        const auto& ledger=cmd.passes;const auto& m=cmd.menu;
        const auto count_bucket=[](size_t count) {return count/32;};
        uint64_t key=1;
        const auto mix=[&](uint64_t n) {key=(key^n)*1099511628211ULL;};
        mix(static_cast<unsigned>(gate));mix(cmd.ui_signature);mix(count_bucket(cmd.scaleform_draws));
        mix(count_bucket(m.draws.size()));mix(ledger.invalid);mix(ledger.has_other_draws);
        mix(m.bad);mix(m.known);mix(m.eligible);mix(m.mirrored);
        if(!key) key=1;
        if(std::ranges::find(m_menu_gate_samples,key)!=m_menu_gate_samples.end()) return;
        *std::ranges::find(m_menu_gate_samples,uint64_t{})=key;
        std::ostringstream detail;
        detail<<"Scaleform submitted menu gate="<<gates[static_cast<size_t>(gate)]<<" queue="<<context.queue<<" command="<<cb
            <<" signature="<<cmd.ui_signature<<" draws="<<cmd.total_draws<<" scaleform="<<cmd.scaleform_draws
            <<" candidate_draws="<<ledger.candidate_draws<<" shape=0x"<<std::hex<<ledger.candidate_shape<<std::dec
            <<" invalid="<<ledger.invalid<<" mixed="<<ledger.has_other_draws<<" saved_draws="<<m.draws.size()
            <<" reason="<<(m.reason ? m.reason : "none")<<" known="<<m.known<<" eligible="<<m.eligible
            <<" mirrored="<<m.mirrored<<" composed="<<m.composed
            <<" viewport="<<m.viewport<<" scissor="<<m.scissor
            <<" extent="<<cmd.extent.width<<'x'<<cmd.extent.height<<" framebuffer="<<m.framebuffer;
        log::write(log::Level::Info,detail.str());
    };
    const CommandInfo* ui_command{};
    VkCommandBuffer ui_cb{};
    for (uint32_t submit_index{}; submit_index < submit_count;
         ++submit_index) {
        const auto& submit = submits[submit_index];
        if (submit.pCommandBuffers == nullptr) {
            continue;
        }
        for (uint32_t command_index{};
             command_index < submit.commandBufferCount;
             ++command_index) {
            const auto cb=submit.pCommandBuffers[command_index];
            const auto command = m_commands.find(cb);
            if(command==m_commands.end()) continue;
            if (!command->second.ui_signature ||
                command->second.scaleform_draws == 0 ||
                command->second.source_framebuffer ==
                    VK_NULL_HANDLE) {
                sample_gate(MenuGate::NoSignature,cb,command->second);
                continue;
            }
            const auto& ledger = command->second.passes;
            const auto fb = m_framebuffers.find(ledger.candidate.framebuffer);
            if (fb != m_framebuffers.end() && ledger.reviewed_bottom_up_menu(fb->second.extent)) {
                const bool options = ledger.candidate_draws == 165;
                if (!m_logged_reviewed_menu[options]) {
                    std::ostringstream out;
                    out << "Submitted Detroit " << (options ? "Options" : "main menu") << " matches reviewed draw sequence"
                        << " ordinal=" << ledger.candidate.ordinal << " draws=" << ledger.candidate_draws
                        << " mixed=" << ledger.has_other_draws << " metadata_only=" << command->second.observation_only
                        << " private_target=" << command->second.menu.mirrored;
                    log::write(log::Level::Info,out.str());
                    m_logged_reviewed_menu[options] = true;
                }
            }
            const auto& m=command->second.menu;
            if(!m.eligible || !ledger.complete() || ledger.candidate.framebuffer!=m.framebuffer) {
                sample_gate(MenuGate::PassIncomplete,cb,command->second);
                if(ledger.complete() && !m_logged_embedded_pass) {
                    std::ostringstream out;out<<"Scaleform mirror withheld: pass_draws="<<ledger.candidate_draws
                        <<" saved_draws="<<m.draws.size()<<" bad_state="<<m.bad<<" reason="<<(m.reason?m.reason:"none")<<" known="<<m.known<<" stage="<<m.binds
                        <<" viewport="<<m.viewport<<" scissor="<<m.scissor<<" generation="<<m.generation;
                    log::write(log::Level::Info,out.str());m_logged_embedded_pass=true;
                }
                continue;
            }
            if (ui_command) {sample_gate(MenuGate::MultipleCandidates,cb,command->second);return false;}
            ui_command = &command->second;
            ui_cb=cb;
        }
    }
    if (ui_command == nullptr) {
        return false;
    }
    const auto& menu=ui_command->menu;
    if(!menu.eligible || !ui_command->passes.complete() ||
        ui_command->passes.candidate.framebuffer!=menu.framebuffer) return false;
    const auto f=m_framebuffers.find(menu.framebuffer);
    if(f==m_framebuffers.end() || f->second.generation!=menu.generation ||
        (f->second.queue_family!=UINT32_MAX && f->second.queue_family!=context.queue_family) ||
        !prime_framebuffer_locked(context,f->second,ui_command->passes.candidate.pass) ||
        !ensure_async_readback_locked(context,f->second.extent) || !menu.mirrored) {
        sample_gate(MenuGate::MirrorUnavailable,ui_cb,*ui_command);return false;
    }
    sample_gate(MenuGate::Ready,ui_cb,*ui_command);
    request={context.queue,menu.framebuffer,f->second.private_color_image,menu.generation,true,menu.composed};
    if (!m_logged_boundary) {
        std::ostringstream stream;
        stream
            << "Detroit menu mirror recorded for submit; original desktop pass preserved"
            << " extent=" << ui_command->extent.width << 'x'
            << ui_command->extent.height
            << " scaleform_draws="
            << menu.draws.size()
            << " readback_ring="
            << m_async_readback.slots.size();
        log::write(log::Level::Info, stream.str());
        m_logged_boundary = true;
    }
    return true;
}

void VulkanUiOverlayProbe::after_queue_submit(
    PFN_vkQueueSubmit queue_submit,
    VkResult original_result, const UiReadbackRequest& request) {
    std::scoped_lock lock{m_mutex};
    const auto it = m_framebuffers.find(request.framebuffer);
    if (!m_hdr_capture_enabled || original_result != VK_SUCCESS || !request.image || !request.generation ||
        it == m_framebuffers.end() || it->second.generation != request.generation ||
        it->second.private_color_image != request.image || m_async_readback.queue != request.queue ||
        m_async_readback.device != it->second.device || m_async_readback.extent.width != it->second.extent.width ||
        m_async_readback.extent.height != it->second.extent.height) return;
    m_menu_live=m_menu_seen=true;
    const auto tick=GetTickCount64();
    if(m_last_readback_submit_tick && tick-m_last_readback_submit_tick<33) return;
    if (!submit_async_readback_locked(queue_submit, request.image, request.bottom_up, request.composed_menu)) {
        if (!m_logged_blocked) {
            log::write(
                log::Level::Warning,
                "Detroit UI extraction retained the previous quad because no asynchronous readback slot was available");
            m_logged_blocked = true;
        }
    } else {
        m_last_readback_submit_tick=tick;
        if(m_logged_overlay_metrics) return;
        log::write(
            log::Level::Info,
            "Detroit UI extraction submitted a non-blocking HDR readback; no queue-idle wait is used");
        m_logged_overlay_metrics = true;
    }
}

std::optional<UiOverlayFrame> VulkanUiOverlayProbe::consume_overlay() {
    std::scoped_lock lock{m_mutex};
    return consume_locked();
}

std::optional<UiOverlayFrame> VulkanUiOverlayProbe::consume_present_overlay(VkSwapchainKHR chain,uint64_t generation) {
    std::scoped_lock lock{m_mutex};
    const bool changed=m_menu_swapchain && (m_menu_swapchain!=chain || m_menu_swapchain_generation!=generation);
    m_menu_swapchain=chain;m_menu_swapchain_generation=generation;
    if(m_menu_seen) m_missing_presents=0;
    else if(m_missing_presents<3) ++m_missing_presents;
    m_menu_seen=false;
    if(m_menu_live && (changed || !chain || m_missing_presents>=3) && m_readback_sequence!=UINT64_MAX) {
        // Give the clear its own sequence. A fence from the previous menu
        // can still signal, but must not resurrect that menu over gameplay.
        m_menu_live=false;m_published_sequence=++m_readback_sequence;
        m_accumulated_overlay={};m_accumulated_overlay.capture_sequence=m_published_sequence;
        m_overlay_clear_requested=true;m_last_readback_submit_tick=0;
        m_composed_readback_tick=0;m_composed_readback_source=VK_NULL_HANDLE;
        log::write(log::Level::Info,"Retired Detroit menu quad: its swapchain changed or its draws stopped");
    }
    return consume_locked();
}

std::optional<UiOverlayFrame> VulkanUiOverlayProbe::consume_locked() {
    if (!m_hdr_capture_enabled) {
        return std::nullopt;
    }
    collect_completed_readbacks_locked();
    if (m_accumulated_overlay.rgba.empty()) {
        if (!m_overlay_clear_requested) {
            return std::nullopt;
        }
        m_overlay_clear_requested = false;
        auto frame = std::move(m_accumulated_overlay);
        m_accumulated_overlay = {};
        return frame;
    }
    auto frame = std::move(m_accumulated_overlay);
    m_accumulated_overlay = {};
    return frame;
}

void VulkanUiOverlayProbe::release_device(VkDevice device) {
    std::scoped_lock lock{m_mutex};
    if (m_async_readback.device == device) {
        destroy_async_readback_locked();
    }
    for (auto& [_, framebuffer] : m_framebuffers) {
        if (framebuffer.device == device) {
            destroy_private_framebuffer_locked(framebuffer);
        }
    }
    for (auto& [_, render_pass] : m_render_passes) {
        if (render_pass.device == device &&
            render_pass.redirected != VK_NULL_HANDLE &&
            render_pass.destroy_render_pass != nullptr) {
            render_pass.destroy_render_pass(
                device, render_pass.redirected, nullptr);
            render_pass.redirected = VK_NULL_HANDLE;
        }
    }
}

void VulkanUiOverlayProbe::reset() {
    std::scoped_lock lock{m_mutex};
    destroy_async_readback_locked();
    for (auto& [_, framebuffer] : m_framebuffers) {
        destroy_private_framebuffer_locked(framebuffer);
    }
    for (auto& [_, render_pass] : m_render_passes) {
        if (render_pass.redirected != VK_NULL_HANDLE &&
            render_pass.destroy_render_pass != nullptr) {
            render_pass.destroy_render_pass(
                render_pass.device, render_pass.redirected, nullptr);
        }
    }
    m_image_views.clear();
    m_menu_images.clear();m_menu_live=m_menu_seen=m_logged_controls_fallback=false;m_missing_presents=0;
    m_unrecognized_menu_shapes.fill(0);
    m_menu_swapchain=VK_NULL_HANDLE;m_menu_swapchain_generation=0;
    m_render_passes.clear();
    m_framebuffers.clear();
    m_commands.clear();
    m_command_buffer_pools.clear();
    m_pool_command_buffers.clear();
    m_scaleform_shader_kinds.clear();
    m_scaleform_pipelines.clear();
    m_scaleform_sampled_images.clear();
    m_logged_sampled_image_views.clear();
    m_logged_render_pass = false;
    m_logged_framebuffer = false;
    m_logged_framebuffer_failure = false;
    m_logged_command_boundary = false;
    m_logged_submit_shape = false;
    m_logged_embedded_pass = false;
    m_logged_reviewed_menu = {};
    m_logged_readback_warmup = false;
    m_logged_readback_failure = false;
    m_logged_boundary = false;
    m_logged_blocked = false;
    m_logged_overlay_metrics = false;
    m_logged_overlay_rejection = false;
    m_logged_scaleform_pipeline = false;
    m_logged_scaleform_submit = false;
    m_logged_untextured_scaleform = false;
    m_logged_descriptor_overflow = false;
    m_accumulated_overlay = {};
    m_overlay_clear_requested = false;
    m_last_readback_submit_tick = 0;
}

bool VulkanUiOverlayProbe::prime_framebuffer_locked(
    const GameVulkanCopyContext& context,
    FramebufferInfo& framebuffer, VkRenderPass submitted_pass) {
    const auto original_render_pass =
        m_render_passes.find(framebuffer.original_render_pass);
    if (original_render_pass == m_render_passes.end() ||
        original_render_pass->second.device != context.device ||
        !original_render_pass->second.ui_compatible ||
        framebuffer.extent.width < 1280 ||
        framebuffer.extent.height < 720 ||
        (!framebuffer.imageless &&
            framebuffer.attachments.size() != 2)) {
        return false;
    }

    const auto submitted = m_render_passes.find(submitted_pass);
    if (submitted == m_render_passes.end() || submitted->second.device != context.device ||
        !submitted->second.ui_signature || !submitted->second.redirected)
        return false;
    const auto redirected_render_pass = submitted->second.redirected;

    if (framebuffer.private_color_image == VK_NULL_HANDLE) {
        VkFramebufferCreateInfo create_info{
            VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
        create_info.flags = framebuffer.create_flags;
        create_info.renderPass = framebuffer.original_render_pass;
        create_info.attachmentCount =
            static_cast<uint32_t>(framebuffer.attachments.size());
        create_info.pAttachments = framebuffer.attachments.empty()
            ? nullptr
            : framebuffer.attachments.data();
        create_info.width = framebuffer.extent.width;
        create_info.height = framebuffer.extent.height;
        create_info.layers = framebuffer.layers;
        if (!create_private_framebuffer_locked(
                context, framebuffer, &create_info,
                redirected_render_pass)) {
            framebuffer.ui_signature = false;
            return false;
        }
    }
    framebuffer.ui_signature = true;

    if (context.queue != VK_NULL_HANDLE) {
        if (framebuffer.queue_family ==
            std::numeric_limits<uint32_t>::max()) {
            framebuffer.queue_family = context.queue_family;
        } else if (framebuffer.queue_family !=
            context.queue_family) {
            return false;
        }
    }

    if (!m_logged_framebuffer) {
        m_logged_framebuffer = true;
        std::ostringstream stream;
        stream
            << "Detroit UI extraction prepared a private HDR Scaleform framebuffer"
            << " extent=" << framebuffer.extent.width << 'x'
            << framebuffer.extent.height
            << " imageless=" << framebuffer.imageless
            << " compatible_render_pass="
            << (original_render_pass->second.ui_signature
                    ? "direct"
                    : "alternate-handle")
            << " replacement_framebuffer="
            << (framebuffer.private_framebuffer !=
                    VK_NULL_HANDLE)
            << " capture_resources=deferred-until-complete-pass";
        log::write(log::Level::Info, stream.str());
    }
    return true;
}

bool VulkanUiOverlayProbe::create_private_framebuffer_locked(
    const GameVulkanCopyContext& context,
    FramebufferInfo& framebuffer,
    const VkFramebufferCreateInfo* create_info,
    VkRenderPass redirected_render_pass) {
    const auto reject = [&](std::string_view reason) {
        if (!m_logged_framebuffer_failure) {
            std::ostringstream stream;
            stream << "Detroit UI extraction could not create its private HDR framebuffer: "
                   << reason;
            log::write(log::Level::Warning, stream.str());
            m_logged_framebuffer_failure = true;
        }
        return false;
    };
    if (context.device == VK_NULL_HANDLE ||
        context.physical_device == VK_NULL_HANDLE ||
        context.get_device_proc_addr == nullptr ||
        context.get_memory_properties == nullptr ||
        create_info == nullptr || create_info->width == 0 ||
        create_info->height == 0 || create_info->layers != 1 ||
        redirected_render_pass == VK_NULL_HANDLE) {
        return reject("invalid Vulkan context or framebuffer shape");
    }
    auto proc = [&](const char* name) {
        return context.get_device_proc_addr(context.device, name);
    };
    const auto create_image =
        reinterpret_cast<PFN_vkCreateImage>(proc("vkCreateImage"));
    const auto get_image_requirements =
        reinterpret_cast<PFN_vkGetImageMemoryRequirements>(
            proc("vkGetImageMemoryRequirements"));
    const auto allocate_memory =
        reinterpret_cast<PFN_vkAllocateMemory>(
            proc("vkAllocateMemory"));
    const auto bind_image_memory =
        reinterpret_cast<PFN_vkBindImageMemory>(
            proc("vkBindImageMemory"));
    const auto create_image_view =
        reinterpret_cast<PFN_vkCreateImageView>(
            proc("vkCreateImageView"));
    const auto create_framebuffer =
        reinterpret_cast<PFN_vkCreateFramebuffer>(
            proc("vkCreateFramebuffer"));
    framebuffer.destroy_image =
        reinterpret_cast<PFN_vkDestroyImage>(
            proc("vkDestroyImage"));
    framebuffer.free_memory =
        reinterpret_cast<PFN_vkFreeMemory>(
            proc("vkFreeMemory"));
    framebuffer.destroy_image_view =
        reinterpret_cast<PFN_vkDestroyImageView>(
            proc("vkDestroyImageView"));
    framebuffer.destroy_framebuffer =
        reinterpret_cast<PFN_vkDestroyFramebuffer>(
            proc("vkDestroyFramebuffer"));
    if (create_image == nullptr || get_image_requirements == nullptr ||
        allocate_memory == nullptr || bind_image_memory == nullptr ||
        create_image_view == nullptr ||
        framebuffer.destroy_image == nullptr ||
        framebuffer.free_memory == nullptr ||
        framebuffer.destroy_image_view == nullptr ||
        !create_framebuffer || !framebuffer.destroy_framebuffer) {
        return reject("one or more required Vulkan device procedures are unavailable");
    }

    if (create_info->flags & ~VK_FRAMEBUFFER_CREATE_IMAGELESS_BIT)
        return reject("unsupported framebuffer creation flags");
    VkPhysicalDeviceMemoryProperties properties{};
    context.get_memory_properties(context.physical_device, &properties);
    auto attachment = [&](VkFormat format, VkImageUsageFlags usage, VkImageAspectFlags aspects,
                          VkImage& image, VkDeviceMemory& memory, VkImageView& view) -> bool {
        VkImageCreateInfo desc{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        desc.imageType = VK_IMAGE_TYPE_2D;
        desc.format = format;
        desc.extent = {create_info->width, create_info->height, 1};
        desc.mipLevels = desc.arrayLayers = 1;
        desc.samples = VK_SAMPLE_COUNT_1_BIT;
        desc.usage = usage;
        desc.tiling = VK_IMAGE_TILING_OPTIMAL;
        desc.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        desc.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        if (create_image(context.device, &desc, nullptr, &image) != VK_SUCCESS) return false;
        VkMemoryRequirements requirements{};
        get_image_requirements(context.device, image, &requirements);
        auto type = find_memory_type(requirements.memoryTypeBits, properties, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (type == properties.memoryTypeCount) type = find_memory_type(requirements.memoryTypeBits, properties, 0);
        if (type == properties.memoryTypeCount) return false;
        VkMemoryAllocateInfo allocation{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        allocation.allocationSize = requirements.size;
        allocation.memoryTypeIndex = type;
        if (allocate_memory(context.device, &allocation, nullptr, &memory) != VK_SUCCESS ||
            bind_image_memory(context.device, image, memory, 0) != VK_SUCCESS) return false;
        VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vi.image = image;
        vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
        vi.format = format;
        vi.subresourceRange = {aspects, 0, 1, 0, 1};
        return create_image_view(context.device, &vi, nullptr, &view) == VK_SUCCESS;
    };
    if (!attachment(VK_FORMAT_R16G16B16A16_SFLOAT, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
            VK_IMAGE_ASPECT_COLOR_BIT, framebuffer.private_color_image, framebuffer.private_color_memory, framebuffer.private_color_view) ||
        !attachment(VK_FORMAT_D32_SFLOAT_S8_UINT, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
            VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT,
            framebuffer.private_depth_image, framebuffer.private_depth_memory, framebuffer.private_depth_view)) {
        destroy_private_framebuffer_locked(framebuffer);
        return reject("could not allocate both private menu attachments");
    }
    const std::array views{framebuffer.private_color_view, framebuffer.private_depth_view};
    VkFramebufferCreateInfo fi{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    fi.width = create_info->width;
    fi.height = create_info->height;
    fi.layers = 1;
    fi.renderPass = redirected_render_pass;
    fi.attachmentCount = static_cast<uint32_t>(views.size());
    fi.pAttachments = views.data();
    if (create_framebuffer(context.device, &fi, nullptr, &framebuffer.private_framebuffer) != VK_SUCCESS) {
        destroy_private_framebuffer_locked(framebuffer);
        return reject("could not create the private color and depth framebuffer");
    }
    return true;
}

void VulkanUiOverlayProbe::destroy_private_framebuffer_locked(
    FramebufferInfo& framebuffer) {
    if (framebuffer.device != VK_NULL_HANDLE &&
        framebuffer.private_framebuffer != VK_NULL_HANDLE &&
        framebuffer.destroy_framebuffer != nullptr) {
        framebuffer.destroy_framebuffer(
            framebuffer.device, framebuffer.private_framebuffer,
            nullptr);
    }
    if (framebuffer.device != VK_NULL_HANDLE &&
        framebuffer.private_color_view != VK_NULL_HANDLE &&
        framebuffer.destroy_image_view != nullptr) {
        framebuffer.destroy_image_view(
            framebuffer.device, framebuffer.private_color_view,
            nullptr);
    }
    if (framebuffer.device != VK_NULL_HANDLE &&
        framebuffer.private_color_image != VK_NULL_HANDLE &&
        framebuffer.destroy_image != nullptr) {
        framebuffer.destroy_image(
            framebuffer.device, framebuffer.private_color_image,
            nullptr);
    }
    if (framebuffer.device != VK_NULL_HANDLE &&
        framebuffer.private_color_memory != VK_NULL_HANDLE &&
        framebuffer.free_memory != nullptr) {
        framebuffer.free_memory(
            framebuffer.device, framebuffer.private_color_memory,
            nullptr);
    }
    if (framebuffer.private_depth_view) framebuffer.destroy_image_view(framebuffer.device, framebuffer.private_depth_view, nullptr);
    if (framebuffer.private_depth_image) framebuffer.destroy_image(framebuffer.device, framebuffer.private_depth_image, nullptr);
    if (framebuffer.private_depth_memory) framebuffer.free_memory(framebuffer.device, framebuffer.private_depth_memory, nullptr);
    framebuffer.private_depth_view = VK_NULL_HANDLE;
    framebuffer.private_depth_image = VK_NULL_HANDLE;
    framebuffer.private_depth_memory = VK_NULL_HANDLE;
    framebuffer.private_framebuffer = VK_NULL_HANDLE;
    framebuffer.private_color_view = VK_NULL_HANDLE;
    framebuffer.private_color_image = VK_NULL_HANDLE;
    framebuffer.private_color_memory = VK_NULL_HANDLE;
}

bool VulkanUiOverlayProbe::ensure_async_readback_locked(
    const GameVulkanCopyContext& context,
    VkExtent2D extent) {
    if (m_async_readback.device == context.device &&
        m_async_readback.queue == context.queue &&
        m_async_readback.queue_family == context.queue_family &&
        m_async_readback.extent.width == extent.width &&
        m_async_readback.extent.height == extent.height &&
        m_async_readback.command_pool != VK_NULL_HANDLE) {
        return true;
    }
    destroy_async_readback_locked();
    const auto fail = [&](std::string_view reason) {
        destroy_async_readback_locked();
        if (!m_logged_readback_failure) {
            std::ostringstream stream;
            stream
                << "Detroit UI extraction could not initialize its asynchronous HDR conversion path: "
                << reason;
            log::write(log::Level::Warning, stream.str());
            m_logged_readback_failure = true;
        }
        return false;
    };
    if (context.device == VK_NULL_HANDLE ||
        context.physical_device == VK_NULL_HANDLE ||
        context.queue == VK_NULL_HANDLE ||
        context.get_device_proc_addr == nullptr ||
        context.get_memory_properties == nullptr ||
        extent.width == 0 || extent.height == 0) {
        return fail("invalid Vulkan queue, device, or target extent");
    }
    auto proc = [&](const char* name) {
        return context.get_device_proc_addr(context.device, name);
    };
    const auto create_buffer =
        reinterpret_cast<PFN_vkCreateBuffer>(proc("vkCreateBuffer"));
    const auto get_requirements =
        reinterpret_cast<PFN_vkGetBufferMemoryRequirements>(
            proc("vkGetBufferMemoryRequirements"));
    const auto allocate_memory =
        reinterpret_cast<PFN_vkAllocateMemory>(
            proc("vkAllocateMemory"));
    const auto bind_memory =
        reinterpret_cast<PFN_vkBindBufferMemory>(
            proc("vkBindBufferMemory"));
    const auto map_memory =
        reinterpret_cast<PFN_vkMapMemory>(proc("vkMapMemory"));
    const auto create_pool =
        reinterpret_cast<PFN_vkCreateCommandPool>(
            proc("vkCreateCommandPool"));
    const auto allocate_commands =
        reinterpret_cast<PFN_vkAllocateCommandBuffers>(
            proc("vkAllocateCommandBuffers"));
    const auto create_fence =
        reinterpret_cast<PFN_vkCreateFence>(proc("vkCreateFence"));
    const auto create_descriptor_set_layout =
        reinterpret_cast<PFN_vkCreateDescriptorSetLayout>(
            proc("vkCreateDescriptorSetLayout"));
    const auto create_pipeline_layout =
        reinterpret_cast<PFN_vkCreatePipelineLayout>(
            proc("vkCreatePipelineLayout"));
    const auto create_shader_module =
        reinterpret_cast<PFN_vkCreateShaderModule>(
            proc("vkCreateShaderModule"));
    const auto create_compute_pipelines =
        reinterpret_cast<PFN_vkCreateComputePipelines>(
            proc("vkCreateComputePipelines"));
    const auto create_descriptor_pool =
        reinterpret_cast<PFN_vkCreateDescriptorPool>(
            proc("vkCreateDescriptorPool"));
    const auto allocate_descriptor_sets =
        reinterpret_cast<PFN_vkAllocateDescriptorSets>(
            proc("vkAllocateDescriptorSets"));
    auto& readback = m_async_readback;
    readback.device = context.device;
    readback.queue = context.queue;
    readback.queue_family = context.queue_family;
    readback.extent = extent;
    readback.byte_size =
        static_cast<VkDeviceSize>(extent.width) *
        static_cast<VkDeviceSize>(extent.height) * 4U;
    readback.hdr_byte_size =
        static_cast<VkDeviceSize>(extent.width) *
        static_cast<VkDeviceSize>(extent.height) * 8U;
    readback.destroy_buffer =
        reinterpret_cast<PFN_vkDestroyBuffer>(
            proc("vkDestroyBuffer"));
    readback.destroy_descriptor_pool =
        reinterpret_cast<PFN_vkDestroyDescriptorPool>(
            proc("vkDestroyDescriptorPool"));
    readback.destroy_descriptor_set_layout =
        reinterpret_cast<PFN_vkDestroyDescriptorSetLayout>(
            proc("vkDestroyDescriptorSetLayout"));
    readback.destroy_pipeline_layout =
        reinterpret_cast<PFN_vkDestroyPipelineLayout>(
            proc("vkDestroyPipelineLayout"));
    readback.destroy_shader_module =
        reinterpret_cast<PFN_vkDestroyShaderModule>(
            proc("vkDestroyShaderModule"));
    readback.destroy_pipeline =
        reinterpret_cast<PFN_vkDestroyPipeline>(
            proc("vkDestroyPipeline"));
    readback.free_memory =
        reinterpret_cast<PFN_vkFreeMemory>(
            proc("vkFreeMemory"));
    readback.unmap_memory =
        reinterpret_cast<PFN_vkUnmapMemory>(
            proc("vkUnmapMemory"));
    readback.destroy_command_pool =
        reinterpret_cast<PFN_vkDestroyCommandPool>(
            proc("vkDestroyCommandPool"));
    readback.destroy_fence =
        reinterpret_cast<PFN_vkDestroyFence>(
            proc("vkDestroyFence"));
    readback.reset_fences =
        reinterpret_cast<PFN_vkResetFences>(
            proc("vkResetFences"));
    readback.get_fence_status =
        reinterpret_cast<PFN_vkGetFenceStatus>(
            proc("vkGetFenceStatus"));
    readback.reset_command_buffer =
        reinterpret_cast<PFN_vkResetCommandBuffer>(
            proc("vkResetCommandBuffer"));
    readback.begin_command_buffer =
        reinterpret_cast<PFN_vkBeginCommandBuffer>(
            proc("vkBeginCommandBuffer"));
    readback.end_command_buffer =
        reinterpret_cast<PFN_vkEndCommandBuffer>(
            proc("vkEndCommandBuffer"));
    readback.cmd_pipeline_barrier =
        reinterpret_cast<PFN_vkCmdPipelineBarrier>(
            proc("vkCmdPipelineBarrier"));
    readback.cmd_copy_image_to_buffer =
        reinterpret_cast<PFN_vkCmdCopyImageToBuffer>(
            proc("vkCmdCopyImageToBuffer"));
    readback.cmd_copy_buffer =
        reinterpret_cast<PFN_vkCmdCopyBuffer>(
            proc("vkCmdCopyBuffer"));
    readback.cmd_bind_pipeline =
        reinterpret_cast<PFN_vkCmdBindPipeline>(
            proc("vkCmdBindPipeline"));
    readback.cmd_bind_descriptor_sets =
        reinterpret_cast<PFN_vkCmdBindDescriptorSets>(
            proc("vkCmdBindDescriptorSets"));
    readback.cmd_push_constants =
        reinterpret_cast<PFN_vkCmdPushConstants>(
            proc("vkCmdPushConstants"));
    readback.cmd_dispatch =
        reinterpret_cast<PFN_vkCmdDispatch>(
            proc("vkCmdDispatch"));
    readback.update_descriptor_sets =
        reinterpret_cast<PFN_vkUpdateDescriptorSets>(
            proc("vkUpdateDescriptorSets"));
    readback.device_wait_idle =
        reinterpret_cast<PFN_vkDeviceWaitIdle>(
            proc("vkDeviceWaitIdle"));
    if (create_buffer == nullptr || get_requirements == nullptr ||
        allocate_memory == nullptr || bind_memory == nullptr ||
        map_memory == nullptr || create_pool == nullptr ||
        allocate_commands == nullptr || create_fence == nullptr ||
        create_descriptor_set_layout == nullptr ||
        create_pipeline_layout == nullptr ||
        create_shader_module == nullptr ||
        create_compute_pipelines == nullptr ||
        create_descriptor_pool == nullptr ||
        allocate_descriptor_sets == nullptr ||
        readback.destroy_buffer == nullptr ||
        readback.destroy_descriptor_pool == nullptr ||
        readback.destroy_descriptor_set_layout == nullptr ||
        readback.destroy_pipeline_layout == nullptr ||
        readback.destroy_shader_module == nullptr ||
        readback.destroy_pipeline == nullptr ||
        readback.free_memory == nullptr ||
        readback.unmap_memory == nullptr ||
        readback.destroy_command_pool == nullptr ||
        readback.destroy_fence == nullptr ||
        readback.reset_fences == nullptr ||
        readback.get_fence_status == nullptr ||
        readback.reset_command_buffer == nullptr ||
        readback.begin_command_buffer == nullptr ||
        readback.end_command_buffer == nullptr ||
        readback.cmd_pipeline_barrier == nullptr ||
        readback.cmd_copy_image_to_buffer == nullptr ||
        readback.cmd_copy_buffer == nullptr ||
        readback.cmd_bind_pipeline == nullptr ||
        readback.cmd_bind_descriptor_sets == nullptr ||
        readback.cmd_push_constants == nullptr ||
        readback.cmd_dispatch == nullptr ||
        readback.update_descriptor_sets == nullptr || readback.device_wait_idle == nullptr) {
        return fail("one or more required Vulkan device procedures are unavailable");
    }

    VkCommandPoolCreateInfo pool_info{
        VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pool_info.flags =
        VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pool_info.queueFamilyIndex = context.queue_family;
    if (create_pool(
            context.device, &pool_info, nullptr,
            &readback.command_pool) != VK_SUCCESS) {
        return fail("vkCreateCommandPool failed");
    }
    std::array<VkCommandBuffer, 3> commands{};
    VkCommandBufferAllocateInfo command_info{
        VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    command_info.commandPool = readback.command_pool;
    command_info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    command_info.commandBufferCount =
        static_cast<uint32_t>(commands.size());
    if (allocate_commands(
            context.device, &command_info,
            commands.data()) != VK_SUCCESS) {
        return fail("vkAllocateCommandBuffers failed");
    }

    VkPhysicalDeviceMemoryProperties properties{};
    context.get_memory_properties(
        context.physical_device, &properties);

    const std::array descriptor_bindings{
        VkDescriptorSetLayoutBinding{
            0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1,
            VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        VkDescriptorSetLayoutBinding{
            1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1,
            VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
    };
    VkDescriptorSetLayoutCreateInfo descriptor_layout_info{
        VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    descriptor_layout_info.bindingCount =
        static_cast<uint32_t>(descriptor_bindings.size());
    descriptor_layout_info.pBindings = descriptor_bindings.data();
    if (create_descriptor_set_layout(
            context.device, &descriptor_layout_info, nullptr,
            &readback.descriptor_set_layout) != VK_SUCCESS) {
        return fail("vkCreateDescriptorSetLayout failed");
    }

    VkPipelineLayoutCreateInfo pipeline_layout_info{
        VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pipeline_layout_info.setLayoutCount = 1;
    pipeline_layout_info.pSetLayouts =
        &readback.descriptor_set_layout;
    const VkPushConstantRange push_range{
        VK_SHADER_STAGE_COMPUTE_BIT, 0,
        static_cast<uint32_t>(sizeof(uint32_t) * 2U)};
    pipeline_layout_info.pushConstantRangeCount = 1;
    pipeline_layout_info.pPushConstantRanges = &push_range;
    if (create_pipeline_layout(
            context.device, &pipeline_layout_info, nullptr,
            &readback.pipeline_layout) != VK_SUCCESS) {
        return fail("vkCreatePipelineLayout failed");
    }

    VkShaderModuleCreateInfo shader_info{
        VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    shader_info.codeSize =
        shaders::kUiHdrToRgbaSpirv.size() *
        sizeof(shaders::kUiHdrToRgbaSpirv.front());
    shader_info.pCode = shaders::kUiHdrToRgbaSpirv.data();
    if (create_shader_module(
            context.device, &shader_info, nullptr,
            &readback.shader_module) != VK_SUCCESS) {
        return fail("vkCreateShaderModule failed");
    }

    VkComputePipelineCreateInfo pipeline_info{
        VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    pipeline_info.stage.sType =
        VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    pipeline_info.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    pipeline_info.stage.module = readback.shader_module;
    pipeline_info.stage.pName = "main";
    pipeline_info.layout = readback.pipeline_layout;
    if (create_compute_pipelines(
            context.device, VK_NULL_HANDLE, 1, &pipeline_info,
            nullptr, &readback.pipeline) != VK_SUCCESS) {
        return fail("vkCreateComputePipelines failed");
    }

    const VkDescriptorPoolSize descriptor_pool_size{
        VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
        static_cast<uint32_t>(readback.slots.size() * 2U)};
    VkDescriptorPoolCreateInfo descriptor_pool_info{
        VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    descriptor_pool_info.maxSets =
        static_cast<uint32_t>(readback.slots.size());
    descriptor_pool_info.poolSizeCount = 1;
    descriptor_pool_info.pPoolSizes = &descriptor_pool_size;
    if (create_descriptor_pool(
            context.device, &descriptor_pool_info, nullptr,
            &readback.descriptor_pool) != VK_SUCCESS) {
        return fail("vkCreateDescriptorPool failed");
    }
    std::array<VkDescriptorSetLayout, 3> layouts{};
    layouts.fill(readback.descriptor_set_layout);
    std::array<VkDescriptorSet, 3> descriptor_sets{};
    VkDescriptorSetAllocateInfo descriptor_set_info{
        VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    descriptor_set_info.descriptorPool =
        readback.descriptor_pool;
    descriptor_set_info.descriptorSetCount =
        static_cast<uint32_t>(descriptor_sets.size());
    descriptor_set_info.pSetLayouts = layouts.data();
    if (allocate_descriptor_sets(
            context.device, &descriptor_set_info,
            descriptor_sets.data()) != VK_SUCCESS) {
        return fail("vkAllocateDescriptorSets failed");
    }

    for (std::size_t index{}; index < readback.slots.size();
         ++index) {
        auto& slot = readback.slots[index];
        slot.command_buffer = commands[index];
        slot.descriptor_set = descriptor_sets[index];

        const auto create_device_buffer =
            [&](VkDeviceSize size, VkBufferUsageFlags usage,
                VkBuffer& buffer, VkDeviceMemory& memory) {
                VkBufferCreateInfo buffer_info{
                    VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
                buffer_info.size = size;
                buffer_info.usage = usage;
                buffer_info.sharingMode =
                    VK_SHARING_MODE_EXCLUSIVE;
                if (create_buffer(
                        context.device, &buffer_info, nullptr,
                        &buffer) != VK_SUCCESS) {
                    return false;
                }
                VkMemoryRequirements requirements{};
                get_requirements(
                    context.device, buffer, &requirements);
                auto memory_type = find_memory_type(
                    requirements.memoryTypeBits, properties,
                    VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
                if (memory_type == properties.memoryTypeCount) {
                    memory_type = find_memory_type(
                        requirements.memoryTypeBits, properties, 0);
                }
                if (memory_type == properties.memoryTypeCount) {
                    return false;
                }
                VkMemoryAllocateInfo allocation{
                    VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
                allocation.allocationSize = requirements.size;
                allocation.memoryTypeIndex = memory_type;
                return allocate_memory(
                           context.device, &allocation, nullptr,
                           &memory) == VK_SUCCESS &&
                    bind_memory(
                        context.device, buffer, memory, 0) ==
                        VK_SUCCESS;
            };
        if (!create_device_buffer(
                readback.hdr_byte_size,
                VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                    VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                slot.hdr_buffer, slot.hdr_memory) ||
            !create_device_buffer(
                readback.byte_size,
                VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                    VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                slot.rgba_buffer, slot.rgba_memory)) {
            return fail("device-local HDR or RGBA buffer creation failed");
        }

        VkBufferCreateInfo buffer_info{
            VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        buffer_info.size = readback.byte_size;
        buffer_info.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        buffer_info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        if (create_buffer(
                context.device, &buffer_info, nullptr,
                &slot.buffer) != VK_SUCCESS) {
            return fail("host-visible RGBA readback buffer creation failed");
        }
        VkMemoryRequirements requirements{};
        get_requirements(
            context.device, slot.buffer, &requirements);
        const auto memory_type = find_memory_type(
            requirements.memoryTypeBits, properties,
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        if (memory_type == properties.memoryTypeCount) {
            return fail("no host-coherent memory type exists for RGBA readback");
        }
        VkMemoryAllocateInfo allocation{
            VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        allocation.allocationSize = requirements.size;
        allocation.memoryTypeIndex = memory_type;
        if (allocate_memory(
                context.device, &allocation, nullptr,
                &slot.memory) != VK_SUCCESS ||
            bind_memory(
                context.device, slot.buffer, slot.memory, 0) !=
                VK_SUCCESS ||
            map_memory(
                context.device, slot.memory, 0,
                readback.byte_size, 0, &slot.mapped) !=
                VK_SUCCESS) {
            return fail("host RGBA readback memory setup failed");
        }
        VkFenceCreateInfo fence_info{
            VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        if (create_fence(
                context.device, &fence_info, nullptr,
                &slot.fence) != VK_SUCCESS) {
            return fail("vkCreateFence failed for the readback ring");
        }

        const std::array descriptor_buffers{
            VkDescriptorBufferInfo{
                slot.hdr_buffer, 0, readback.hdr_byte_size},
            VkDescriptorBufferInfo{
                slot.rgba_buffer, 0, readback.byte_size},
        };
        std::array<VkWriteDescriptorSet, 2> descriptor_writes{};
        for (uint32_t binding{}; binding < 2; ++binding) {
            descriptor_writes[binding].sType =
                VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            descriptor_writes[binding].dstSet =
                slot.descriptor_set;
            descriptor_writes[binding].dstBinding = binding;
            descriptor_writes[binding].descriptorCount = 1;
            descriptor_writes[binding].descriptorType =
                VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            descriptor_writes[binding].pBufferInfo =
                &descriptor_buffers[binding];
        }
        readback.update_descriptor_sets(
            context.device,
            static_cast<uint32_t>(descriptor_writes.size()),
            descriptor_writes.data(), 0, nullptr);
    }
    log::write(
        log::Level::Info,
        "Detroit UI extraction created a three-slot GPU HDR transfer, conversion, and asynchronous RGBA readback ring");
    return true;
}

bool VulkanUiOverlayProbe::submit_async_readback_locked(
    PFN_vkQueueSubmit queue_submit,
    VkImage image, bool bottom_up, bool composed_menu) {
    if (queue_submit == nullptr || image == VK_NULL_HANDLE ||
        m_async_readback.command_pool == VK_NULL_HANDLE ||
        m_readback_sequence == std::numeric_limits<uint64_t>::max()) {
        return false;
    }
    collect_completed_readbacks_locked();
    ReadbackSlot* available{};
    for (std::size_t probe{}; probe < m_async_readback.slots.size();
         ++probe) {
        const auto index =
            (m_async_readback.next_slot + probe) %
            m_async_readback.slots.size();
        if (!m_async_readback.slots[index].pending) {
            available = &m_async_readback.slots[index];
            m_async_readback.next_slot =
                (index + 1) % m_async_readback.slots.size();
            break;
        }
    }
    if (available == nullptr ||
        m_async_readback.reset_command_buffer(
            available->command_buffer, 0) != VK_SUCCESS) {
        return false;
    }
    VkCommandBufferBeginInfo begin{
        VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (m_async_readback.begin_command_buffer(
            available->command_buffer, &begin) != VK_SUCCESS) {
        return false;
    }

    VkImageMemoryBarrier source_to_transfer{
        VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    source_to_transfer.srcAccessMask =
        VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
    source_to_transfer.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    source_to_transfer.oldLayout =
        VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    source_to_transfer.newLayout =
        VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    source_to_transfer.srcQueueFamilyIndex =
        VK_QUEUE_FAMILY_IGNORED;
    source_to_transfer.dstQueueFamilyIndex =
        VK_QUEUE_FAMILY_IGNORED;
    source_to_transfer.image = image;
    source_to_transfer.subresourceRange.aspectMask =
        VK_IMAGE_ASPECT_COLOR_BIT;
    source_to_transfer.subresourceRange.levelCount = 1;
    source_to_transfer.subresourceRange.layerCount = 1;
    VkBufferMemoryBarrier hdr_to_transfer{
        VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
    hdr_to_transfer.srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
    hdr_to_transfer.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    hdr_to_transfer.srcQueueFamilyIndex =
        VK_QUEUE_FAMILY_IGNORED;
    hdr_to_transfer.dstQueueFamilyIndex =
        VK_QUEUE_FAMILY_IGNORED;
    hdr_to_transfer.buffer = available->hdr_buffer;
    hdr_to_transfer.size = m_async_readback.hdr_byte_size;
    m_async_readback.cmd_pipeline_barrier(
        available->command_buffer,
        VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT,
        0, 0, nullptr, 1, &hdr_to_transfer,
        1, &source_to_transfer);

    VkBufferImageCopy image_copy{};
    image_copy.imageSubresource.aspectMask =
        VK_IMAGE_ASPECT_COLOR_BIT;
    image_copy.imageSubresource.layerCount = 1;
    image_copy.imageExtent = VkExtent3D{
        m_async_readback.extent.width,
        m_async_readback.extent.height, 1};
    m_async_readback.cmd_copy_image_to_buffer(
        available->command_buffer, image,
        VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        available->hdr_buffer, 1, &image_copy);

    VkImageMemoryBarrier source_to_color{
        VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    source_to_color.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    source_to_color.dstAccessMask =
        VK_ACCESS_COLOR_ATTACHMENT_READ_BIT |
        VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    source_to_color.oldLayout =
        VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    source_to_color.newLayout =
        VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    source_to_color.srcQueueFamilyIndex =
        VK_QUEUE_FAMILY_IGNORED;
    source_to_color.dstQueueFamilyIndex =
        VK_QUEUE_FAMILY_IGNORED;
    source_to_color.image = image;
    source_to_color.subresourceRange.aspectMask =
        VK_IMAGE_ASPECT_COLOR_BIT;
    source_to_color.subresourceRange.levelCount = 1;
    source_to_color.subresourceRange.layerCount = 1;
    std::array<VkBufferMemoryBarrier, 2> to_compute{};
    to_compute[0].sType =
        VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
    to_compute[0].srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    to_compute[0].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    to_compute[0].srcQueueFamilyIndex =
        VK_QUEUE_FAMILY_IGNORED;
    to_compute[0].dstQueueFamilyIndex =
        VK_QUEUE_FAMILY_IGNORED;
    to_compute[0].buffer = available->hdr_buffer;
    to_compute[0].size = m_async_readback.hdr_byte_size;
    to_compute[1] = to_compute[0];
    to_compute[1].srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    to_compute[1].dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    to_compute[1].buffer = available->rgba_buffer;
    to_compute[1].size = m_async_readback.byte_size;
    m_async_readback.cmd_pipeline_barrier(
        available->command_buffer,
        VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
        0, 0, nullptr,
        static_cast<uint32_t>(to_compute.size()),
        to_compute.data(), 1, &source_to_color);

    m_async_readback.cmd_bind_pipeline(
        available->command_buffer,
        VK_PIPELINE_BIND_POINT_COMPUTE,
        m_async_readback.pipeline);
    m_async_readback.cmd_bind_descriptor_sets(
        available->command_buffer,
        VK_PIPELINE_BIND_POINT_COMPUTE,
        m_async_readback.pipeline_layout,
        0, 1, &available->descriptor_set, 0, nullptr);
    const std::array<uint32_t, 2> dimensions{
        m_async_readback.extent.width,
        m_async_readback.extent.height};
    m_async_readback.cmd_push_constants(
        available->command_buffer,
        m_async_readback.pipeline_layout,
        VK_SHADER_STAGE_COMPUTE_BIT, 0,
        static_cast<uint32_t>(sizeof(dimensions)),
        dimensions.data());
    m_async_readback.cmd_dispatch(
        available->command_buffer,
        (m_async_readback.extent.width + 7U) / 8U,
        (m_async_readback.extent.height + 7U) / 8U,
        1);

    std::array<VkBufferMemoryBarrier, 2> to_transfer{};
    to_transfer[0].sType =
        VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
    to_transfer[0].srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    to_transfer[0].dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    to_transfer[0].srcQueueFamilyIndex =
        VK_QUEUE_FAMILY_IGNORED;
    to_transfer[0].dstQueueFamilyIndex =
        VK_QUEUE_FAMILY_IGNORED;
    to_transfer[0].buffer = available->rgba_buffer;
    to_transfer[0].size = m_async_readback.byte_size;
    to_transfer[1] = to_transfer[0];
    to_transfer[1].srcAccessMask = VK_ACCESS_HOST_READ_BIT;
    to_transfer[1].dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    to_transfer[1].buffer = available->buffer;
    m_async_readback.cmd_pipeline_barrier(
        available->command_buffer,
        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
            VK_PIPELINE_STAGE_HOST_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT,
        0, 0, nullptr,
        static_cast<uint32_t>(to_transfer.size()),
        to_transfer.data(), 0, nullptr);
    VkBufferCopy copy{};
    copy.size = m_async_readback.byte_size;
    m_async_readback.cmd_copy_buffer(
        available->command_buffer, available->rgba_buffer,
        available->buffer, 1, &copy);
    VkBufferMemoryBarrier host_ready{
        VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
    host_ready.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    host_ready.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    host_ready.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    host_ready.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    host_ready.buffer = available->buffer;
    host_ready.size = m_async_readback.byte_size;
    m_async_readback.cmd_pipeline_barrier(
        available->command_buffer,
        VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_HOST_BIT,
        0, 0, nullptr, 1, &host_ready, 0, nullptr);
    if (m_async_readback.end_command_buffer(
            available->command_buffer) != VK_SUCCESS) {
        return false;
    }
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &available->command_buffer;
    if (queue_submit(
            m_async_readback.queue, 1, &submit,
            available->fence) != VK_SUCCESS) {
        return false;
    }
    available->pending = true;
    available->sequence = ++m_readback_sequence;
    available->submitted_at = GetTickCount64();
    available->bottom_up = bottom_up;
    available->composed_menu = composed_menu;
    available->source = image;
    return true;
}

void VulkanUiOverlayProbe::collect_completed_readbacks_locked() {
    if (m_async_readback.get_fence_status == nullptr) {
        return;
    }
    ReadbackSlot* newest{};
    ReadbackSlot* composed{};
    for (auto& slot : m_async_readback.slots) {
        if (!slot.pending ||
            m_async_readback.get_fence_status(
                m_async_readback.device, slot.fence) != VK_SUCCESS) {
            continue;
        }
        // Ring index is not chronology after wraparound. In particular an
        // old transparent frame must not erase a newer menu/button image.
        if (slot.sequence > m_published_sequence && (!newest || slot.sequence > newest->sequence))
            newest = &slot;
        if(slot.composed_menu && slot.sequence>m_published_sequence && (!composed || slot.sequence>composed->sequence))
            composed=&slot;
        m_async_readback.reset_fences(
            m_async_readback.device, 1, &slot.fence);
        slot.pending = false;
    }
    // All slot operations take this lock. No submit can reuse the mapped
    // memory before publication. Don't process several superseded 1080p images.
    if (newest) {
        const auto now=GetTickCount64();
        const auto fresh=[now](uint64_t tick) {return tick && tick<=now && now-tick<=150;};
        m_published_sequence = newest->sequence;
        const auto selected=!newest->composed_menu && composed && composed->source &&
            composed->source==newest->source && fresh(composed->submitted_at) ? composed : newest;
        // Do not alternate between a complete menu and transparent controls on
        // transient draw-list variations. A new source or an expired full
        // snapshot can never inherit the old background.
        if(selected->composed_menu || !selected->source || selected->source!=m_composed_readback_source ||
            !fresh(m_composed_readback_tick)) {
            auto frame = build_redirected_overlay_locked(m_async_readback, *selected);
            if(selected->composed_menu && !frame.rgba.empty()) {
                m_composed_readback_tick=selected->submitted_at;
                m_composed_readback_source=selected->source;
            } else {m_composed_readback_tick=0;m_composed_readback_source=VK_NULL_HANDLE;}
            m_overlay_clear_requested = frame.rgba.empty();
            m_accumulated_overlay = std::move(frame);
        }
    }
    collect_retired_targets_locked();
}

bool VulkanUiOverlayProbe::pending_source_locked(VkImage image) const {
    return image && std::ranges::any_of(m_async_readback.slots,
        [image](const auto& slot) { return slot.pending && slot.source == image; });
}

void VulkanUiOverlayProbe::collect_retired_targets_locked() {
    std::erase_if(m_retired_targets, [&](auto& target) {
        if (pending_source_locked(target.private_color_image)) return false;
        destroy_private_framebuffer_locked(target);
        return true;
    });
}

void VulkanUiOverlayProbe::destroy_async_readback_locked() {
    auto& readback = m_async_readback;
    if (readback.device != VK_NULL_HANDLE &&
        readback.device_wait_idle != nullptr) {
        readback.device_wait_idle(readback.device);
    }
    for (auto& slot : readback.slots) {
        if (slot.mapped != nullptr && slot.memory != VK_NULL_HANDLE &&
            readback.unmap_memory != nullptr) {
            readback.unmap_memory(readback.device, slot.memory);
        }
        if (slot.fence != VK_NULL_HANDLE &&
            readback.destroy_fence != nullptr) {
            readback.destroy_fence(
                readback.device, slot.fence, nullptr);
        }
        if (slot.buffer != VK_NULL_HANDLE &&
            readback.destroy_buffer != nullptr) {
            readback.destroy_buffer(
                readback.device, slot.buffer, nullptr);
        }
        if (slot.hdr_buffer != VK_NULL_HANDLE &&
            readback.destroy_buffer != nullptr) {
            readback.destroy_buffer(
                readback.device, slot.hdr_buffer, nullptr);
        }
        if (slot.rgba_buffer != VK_NULL_HANDLE &&
            readback.destroy_buffer != nullptr) {
            readback.destroy_buffer(
                readback.device, slot.rgba_buffer, nullptr);
        }
        if (slot.memory != VK_NULL_HANDLE &&
            readback.free_memory != nullptr) {
            readback.free_memory(
                readback.device, slot.memory, nullptr);
        }
        if (slot.hdr_memory != VK_NULL_HANDLE &&
            readback.free_memory != nullptr) {
            readback.free_memory(
                readback.device, slot.hdr_memory, nullptr);
        }
        if (slot.rgba_memory != VK_NULL_HANDLE &&
            readback.free_memory != nullptr) {
            readback.free_memory(
                readback.device, slot.rgba_memory, nullptr);
        }
    }
    if (readback.command_pool != VK_NULL_HANDLE &&
        readback.destroy_command_pool != nullptr) {
        readback.destroy_command_pool(
            readback.device, readback.command_pool, nullptr);
    }
    if (readback.descriptor_pool != VK_NULL_HANDLE &&
        readback.destroy_descriptor_pool != nullptr) {
        readback.destroy_descriptor_pool(
            readback.device, readback.descriptor_pool, nullptr);
    }
    if (readback.pipeline != VK_NULL_HANDLE &&
        readback.destroy_pipeline != nullptr) {
        readback.destroy_pipeline(
            readback.device, readback.pipeline, nullptr);
    }
    if (readback.shader_module != VK_NULL_HANDLE &&
        readback.destroy_shader_module != nullptr) {
        readback.destroy_shader_module(
            readback.device, readback.shader_module, nullptr);
    }
    if (readback.pipeline_layout != VK_NULL_HANDLE &&
        readback.destroy_pipeline_layout != nullptr) {
        readback.destroy_pipeline_layout(
            readback.device, readback.pipeline_layout, nullptr);
    }
    if (readback.descriptor_set_layout != VK_NULL_HANDLE &&
        readback.destroy_descriptor_set_layout != nullptr) {
        readback.destroy_descriptor_set_layout(
            readback.device, readback.descriptor_set_layout, nullptr);
    }
    readback = {};
    m_composed_readback_tick=0;m_composed_readback_source=VK_NULL_HANDLE;
    collect_retired_targets_locked();
}

UiOverlayFrame VulkanUiOverlayProbe::build_redirected_overlay_locked(
    const AsyncReadback& readback,
    const ReadbackSlot& slot) {
    UiOverlayFrame frame{};
    frame.capture_sequence = slot.sequence;
    frame.composed_menu = slot.composed_menu;
    frame.width = readback.extent.width;
    frame.height = readback.extent.height;
    if (slot.mapped == nullptr || frame.width == 0 ||
        frame.height == 0) {
        return frame;
    }
    const auto pixel_count =
        static_cast<std::size_t>(frame.width) * frame.height;
    const auto* source =
        static_cast<const std::uint8_t*>(slot.mapped);
    if (!slot.composed_menu) {
        size_t first = 0;
        while (first < pixel_count && !source[first * 4U + 3U]) ++first;
        if (first == pixel_count) return frame;
    }
    frame.rgba.resize(pixel_count * 4U);
    if (slot.bottom_up) {
        const size_t stride = size_t(frame.width) * 4;
        for (size_t row = 0; row < frame.height; ++row)
            std::copy_n(source + (frame.height - 1 - row) * stride, stride, frame.rgba.data() + row * stride);
    } else {
        std::copy_n(source, frame.rgba.size(), frame.rgba.data());
    }
    return frame;
}

} // namespace detroitvr
