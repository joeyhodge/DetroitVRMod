#include "engine/VulkanQuanticOutputProbe.hpp"

#include "common/Log.hpp"

#include <Windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <array>
#include <iomanip>
#include <limits>
#include <sstream>
#include <string>
#include <string_view>
#include <type_traits>

namespace detroitvr {
namespace {

constexpr std::string_view kOutputVrFogSha256 =
    "297c6473ce0b9effd5a791d806865e5d31e275748bb19490738d7aa9ce09ada9";
constexpr std::string_view kOutputVrBasicSha256 =
    "33cf0093acbe2ea31a9adfe2770f75f856a06774155078c8dbc931400ee8f6ef";
constexpr std::string_view kStereoMatricesSha256 =
    "5cf8b0c749ebb8cde52e87c5e07def4a8012a779b731c9ccb59ab59c06884c1c";
constexpr std::size_t kOutputVrFogSize = 10264;
constexpr std::size_t kOutputVrBasicSize = 6832;
constexpr std::size_t kStereoMatricesSize = 8940;
constexpr uint32_t kMaximumTraversalDepth = 16;
constexpr uint32_t kMaximumDescriptorSpan = 65536;
constexpr VkDescriptorBindingFlags kTemporallyMutableDescriptorFlags =
    VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT |
    VK_DESCRIPTOR_BINDING_UPDATE_UNUSED_WHILE_PENDING_BIT;

std::optional<std::string> sha256_hex(
    const void* data,
    std::size_t size) noexcept {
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
            static_cast<ULONG>(size), 0) < 0 ||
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
        result[index * 2 + 1] = digits[digest[index] & 0x0FU];
    }
    return result;
}

template <typename Handle>
uint64_t handle_value(Handle handle) noexcept {
    if constexpr (std::is_pointer_v<Handle>) {
        return static_cast<uint64_t>(
            reinterpret_cast<std::uintptr_t>(handle));
    } else {
        return static_cast<uint64_t>(handle);
    }
}

const char* shader_kind_name(
    VulkanQuanticOutputProbe::ShaderKind kind) noexcept {
    switch (kind) {
    case VulkanQuanticOutputProbe::ShaderKind::OutputVrBasic:
        return "output-vr-basic";
    case VulkanQuanticOutputProbe::ShaderKind::OutputVrFog:
        return "output-vr-fog";
    case VulkanQuanticOutputProbe::ShaderKind::StereoMatrices:
        return "stereo-matrices";
    }
    return "unknown";
}

bool output_descriptor_valid(
    const VulkanQuanticOutputProbe::OutputImage& output,
    VkFormat expected_format) noexcept {
    const auto single_mip = output.view.range.levelCount == 1 ||
        (output.view.range.levelCount == VK_REMAINING_MIP_LEVELS &&
         output.view.range.baseMipLevel < output.image.mip_levels &&
         output.view.range.baseMipLevel + 1 == output.image.mip_levels);
    const auto single_layer = output.view.range.layerCount == 1 ||
        (output.view.range.layerCount == VK_REMAINING_ARRAY_LAYERS &&
         output.view.range.baseArrayLayer < output.image.array_layers &&
         output.view.range.baseArrayLayer + 1 == output.image.array_layers);
    return output.resolved &&
        output.descriptor.type == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE &&
        output.descriptor.view != VK_NULL_HANDLE &&
        output.descriptor.layout == VK_IMAGE_LAYOUT_GENERAL &&
        output.view.image != VK_NULL_HANDLE &&
        output.view.type == VK_IMAGE_VIEW_TYPE_2D &&
        output.view.format == expected_format &&
        output.image.format == expected_format &&
        (output.view.range.aspectMask & VK_IMAGE_ASPECT_COLOR_BIT) != 0 &&
        single_mip && single_layer &&
        output.image.type == VK_IMAGE_TYPE_2D &&
        output.image.extent.width != 0 && output.image.extent.height != 0 &&
        output.image.extent.depth == 1 &&
        output.view.range.baseMipLevel < output.image.mip_levels &&
        output.view.range.baseArrayLayer < output.image.array_layers &&
        output.image.samples == VK_SAMPLE_COUNT_1_BIT &&
        (output.image.usage & VK_IMAGE_USAGE_STORAGE_BIT) != 0 &&
        (output.binding_flags & kTemporallyMutableDescriptorFlags) == 0;
}

VkExtent2D output_extent(
    const VulkanQuanticOutputProbe::OutputImage& output) noexcept {
    const auto level = std::min(output.view.range.baseMipLevel, 31U);
    return {
        std::max(1U, output.image.extent.width >> level),
        std::max(1U, output.image.extent.height >> level),
    };
}

bool dispatch_matches_extent(
    const VulkanQuanticOutputProbe::DispatchInfo& dispatch) noexcept {
    const auto color_extent = output_extent(dispatch.color);
    const auto packed_extent = output_extent(dispatch.packed_vr);
    if (color_extent.width != packed_extent.width ||
        color_extent.height != packed_extent.height) {
        return false;
    }
    const auto groups_x =
        (static_cast<uint64_t>(color_extent.width) + 7U) / 8U;
    const auto groups_y =
        (static_cast<uint64_t>(color_extent.height) + 7U) / 8U;
    return dispatch.groups_x == groups_x && dispatch.groups_y == groups_y;
}

bool complete_output_dispatch(
    const VulkanQuanticOutputProbe::DispatchInfo& dispatch) noexcept {
    return !dispatch.indirect && dispatch.groups_x != 0 &&
        dispatch.groups_y != 0 && dispatch.groups_z == 1 &&
        dispatch.exact_layout &&
        output_descriptor_valid(
            dispatch.color, VK_FORMAT_R16G16B16A16_SFLOAT) &&
        output_descriptor_valid(
            dispatch.packed_vr, VK_FORMAT_R32_UINT) &&
        dispatch_matches_extent(dispatch);
}

bool same_output_profile(
    const VulkanQuanticOutputProbe::DispatchInfo& left,
    const VulkanQuanticOutputProbe::DispatchInfo& right) noexcept {
    return left.kind == right.kind && left.pipeline == right.pipeline &&
        left.groups_x == right.groups_x &&
        left.groups_y == right.groups_y &&
        left.groups_z == right.groups_z &&
        left.color.view.format == right.color.view.format &&
        left.packed_vr.view.format == right.packed_vr.view.format &&
        output_extent(left.color).width == output_extent(right.color).width &&
        output_extent(left.color).height == output_extent(right.color).height &&
        output_extent(left.packed_vr).width ==
            output_extent(right.packed_vr).width &&
        output_extent(left.packed_vr).height ==
            output_extent(right.packed_vr).height;
}

bool same_output_subresource(
    const VulkanQuanticOutputProbe::OutputImage& left,
    const VulkanQuanticOutputProbe::OutputImage& right) noexcept {
    return left.view.image == right.view.image &&
        left.view.range.baseMipLevel == right.view.range.baseMipLevel &&
        left.view.range.baseArrayLayer == right.view.range.baseArrayLayer;
}

bool distinct_output_resources(
    const VulkanQuanticOutputProbe::DispatchInfo& left,
    const VulkanQuanticOutputProbe::DispatchInfo& right) noexcept {
    return !same_output_subresource(left.color, right.color) &&
        !same_output_subresource(left.packed_vr, right.packed_vr);
}

uint64_t summary_signature(
    std::size_t dispatch_count,
    std::size_t complete_count,
    std::size_t candidate_pair_count,
    uint32_t stereo_dispatches,
    bool overflow,
    bool engine_stereo_coherent) noexcept {
    uint64_t value = static_cast<uint64_t>(dispatch_count & 0xFFFFU);
    value |= static_cast<uint64_t>(complete_count & 0xFFFFU) << 16U;
    value |= static_cast<uint64_t>(candidate_pair_count & 0xFFFFU) << 32U;
    value |= static_cast<uint64_t>(stereo_dispatches & 0x3FFFU) << 48U;
    value |= static_cast<uint64_t>(overflow) << 62U;
    value |= static_cast<uint64_t>(engine_stereo_coherent) << 63U;
    return value;
}

void append_output(
    std::ostringstream& stream,
    const char* name,
    const VulkanQuanticOutputProbe::OutputImage& output) {
    stream << ' ' << name << "={view=0x" << std::hex
           << handle_value(output.descriptor.view) << " image=0x"
           << handle_value(output.view.image) << std::dec
           << " format=" << static_cast<int>(output.view.format)
           << " extent=" << output_extent(output).width << 'x'
           << output_extent(output).height
           << " usage=0x" << std::hex << output.image.usage << std::dec
           << " binding_flags=0x" << std::hex << output.binding_flags
           << std::dec
           << " layout=" << static_cast<int>(output.descriptor.layout)
           << " mip=" << output.view.range.baseMipLevel << '+'
           << output.view.range.levelCount
           << " layer=" << output.view.range.baseArrayLayer << '+'
           << output.view.range.layerCount
           << " serial=" << output.descriptor.update_serial
           << " resolved=" << output.resolved << '}';
}

} // namespace

void VulkanQuanticOutputProbe::configure(bool enabled) noexcept {
    const auto previous = m_enabled.exchange(enabled, std::memory_order_acq_rel);
    if (previous == enabled) {
        return;
    }
    if (!enabled) {
        reset();
        return;
    }
    log::write(
        log::Level::Info,
        "Detroit Output_VR attribution armed read-only; exact shader, descriptor, command-order, and same-frame resource proof are required before stereo capture");
}

void VulkanQuanticOutputProbe::on_create_swapchain(
    VkSwapchainKHR swapchain,
    const VkSwapchainCreateInfoKHR* create_info) {
    if (!m_enabled.load(std::memory_order_acquire) ||
        swapchain == VK_NULL_HANDLE || create_info == nullptr) {
        return;
    }

    SwapchainInfo info{};
    info.image = {
        VK_IMAGE_TYPE_2D,
        create_info->imageFormat,
        {create_info->imageExtent.width, create_info->imageExtent.height, 1},
        1,
        create_info->imageArrayLayers,
        VK_SAMPLE_COUNT_1_BIT,
        VK_IMAGE_TILING_OPTIMAL,
        create_info->imageUsage,
    };

    std::scoped_lock lock{m_mutex};
    if (const auto previous = m_swapchains.find(swapchain);
        previous != m_swapchains.end()) {
        for (const auto image : previous->second.images) {
            const auto owner = m_swapchain_image_owners.find(image);
            if (owner != m_swapchain_image_owners.end() &&
                owner->second == swapchain) {
                m_images.erase(image);
                m_swapchain_image_owners.erase(owner);
            }
        }
    }
    m_swapchains[swapchain] = std::move(info);
}

void VulkanQuanticOutputProbe::on_get_swapchain_images(
    VkSwapchainKHR swapchain,
    uint32_t image_count,
    const VkImage* images) {
    if (!m_enabled.load(std::memory_order_acquire) ||
        swapchain == VK_NULL_HANDLE || image_count == 0 || images == nullptr) {
        return;
    }

    std::scoped_lock lock{m_mutex};
    const auto tracked = m_swapchains.find(swapchain);
    if (tracked == m_swapchains.end()) {
        return;
    }
    for (uint32_t index{}; index < image_count; ++index) {
        const auto image = images[index];
        if (image == VK_NULL_HANDLE) {
            continue;
        }
        const auto owner = m_swapchain_image_owners.find(image);
        if (owner != m_swapchain_image_owners.end() &&
            owner->second != swapchain) {
            // A live image cannot belong to two swapchains. Keep ambiguous
            // handles unresolved rather than assigning false provenance.
            m_images.erase(image);
            continue;
        }
        if (owner == m_swapchain_image_owners.end() &&
            m_images.contains(image)) {
            // A stale or bypassed vkCreateImage lifetime is indistinguishable
            // from handle reuse, so fail closed for this image.
            continue;
        }
        tracked->second.images.insert(image);
        m_swapchain_image_owners[image] = swapchain;
        m_images[image] = tracked->second.image;
    }
}

void VulkanQuanticOutputProbe::on_destroy_swapchain(
    VkSwapchainKHR swapchain) {
    if (!m_enabled.load(std::memory_order_acquire) ||
        swapchain == VK_NULL_HANDLE) {
        return;
    }

    std::scoped_lock lock{m_mutex};
    const auto tracked = m_swapchains.find(swapchain);
    if (tracked == m_swapchains.end()) {
        return;
    }
    for (const auto image : tracked->second.images) {
        const auto owner = m_swapchain_image_owners.find(image);
        if (owner != m_swapchain_image_owners.end() &&
            owner->second == swapchain) {
            m_images.erase(image);
            m_swapchain_image_owners.erase(owner);
        }
    }
    m_swapchains.erase(tracked);
}

uint64_t VulkanQuanticOutputProbe::descriptor_key(
    uint32_t binding,
    uint32_t array_element) noexcept {
    return (static_cast<uint64_t>(binding) << 32U) | array_element;
}

void VulkanQuanticOutputProbe::on_create_image(
    VkImage image,
    const VkImageCreateInfo* create_info) {
    if (!m_enabled.load(std::memory_order_acquire) ||
        image == VK_NULL_HANDLE || create_info == nullptr) {
        return;
    }
    std::scoped_lock lock{m_mutex};
    m_images[image] = {
        create_info->imageType,
        create_info->format,
        create_info->extent,
        create_info->mipLevels,
        create_info->arrayLayers,
        create_info->samples,
        create_info->tiling,
        create_info->usage,
    };
}

void VulkanQuanticOutputProbe::on_destroy_image(VkImage image) {
    if (!m_enabled.load(std::memory_order_acquire)) {
        return;
    }
    std::scoped_lock lock{m_mutex};
    m_images.erase(image);
}

void VulkanQuanticOutputProbe::on_create_image_view(
    VkImageView image_view,
    const VkImageViewCreateInfo* create_info) {
    if (!m_enabled.load(std::memory_order_acquire) ||
        image_view == VK_NULL_HANDLE || create_info == nullptr) {
        return;
    }
    std::scoped_lock lock{m_mutex};
    m_image_views[image_view] = {
        create_info->image,
        create_info->viewType,
        create_info->format,
        create_info->subresourceRange,
    };
}

void VulkanQuanticOutputProbe::on_destroy_image_view(VkImageView image_view) {
    if (!m_enabled.load(std::memory_order_acquire)) {
        return;
    }
    std::scoped_lock lock{m_mutex};
    m_image_views.erase(image_view);
}

void VulkanQuanticOutputProbe::on_create_shader_module(
    VkShaderModule shader_module,
    const VkShaderModuleCreateInfo* create_info) {
    if (!m_enabled.load(std::memory_order_acquire) ||
        shader_module == VK_NULL_HANDLE || create_info == nullptr ||
        create_info->pCode == nullptr) {
        return;
    }

    const auto size = create_info->codeSize;
    if (size != kOutputVrFogSize && size != kOutputVrBasicSize &&
        size != kStereoMatricesSize) {
        return;
    }
    const auto digest = sha256_hex(create_info->pCode, size);
    if (!digest.has_value()) {
        return;
    }

    std::optional<ShaderKind> kind{};
    if (*digest == kOutputVrFogSha256) {
        kind = ShaderKind::OutputVrFog;
    } else if (*digest == kOutputVrBasicSha256) {
        kind = ShaderKind::OutputVrBasic;
    } else if (*digest == kStereoMatricesSha256) {
        kind = ShaderKind::StereoMatrices;
    }
    if (!kind.has_value()) {
        return;
    }

    bool first_kind{};
    {
        std::scoped_lock lock{m_mutex};
        m_shader_modules[shader_module] = *kind;
        if (*kind == ShaderKind::StereoMatrices) {
            first_kind = !m_stereo_shader_seen;
            m_stereo_shader_seen = true;
        } else {
            first_kind = !m_output_shader_seen;
            m_output_shader_seen = true;
        }
    }
    if (first_kind) {
        std::ostringstream stream;
        stream << "Detroit exact retail shader matched kind="
               << shader_kind_name(*kind) << " module=0x" << std::hex
               << handle_value(shader_module) << std::dec
               << " bytes=" << size << " sha256=" << *digest;
        log::write(log::Level::Info, stream.str());
    }
}

void VulkanQuanticOutputProbe::on_destroy_shader_module(
    VkShaderModule shader_module) {
    if (!m_enabled.load(std::memory_order_acquire)) {
        return;
    }
    std::scoped_lock lock{m_mutex};
    m_shader_modules.erase(shader_module);
}

void VulkanQuanticOutputProbe::on_create_compute_pipelines(
    uint32_t create_info_count,
    const VkComputePipelineCreateInfo* create_infos,
    const VkPipeline* pipelines) {
    if (!m_enabled.load(std::memory_order_acquire) ||
        create_info_count == 0 || create_infos == nullptr ||
        pipelines == nullptr) {
        return;
    }

    std::vector<std::pair<VkPipeline, PipelineInfo>> matches{};
    {
        std::scoped_lock lock{m_mutex};
        for (uint32_t index{}; index < create_info_count; ++index) {
            if (pipelines[index] == VK_NULL_HANDLE) {
                continue;
            }
            if (create_infos[index].stage.stage !=
                VK_SHADER_STAGE_COMPUTE_BIT) {
                continue;
            }
            const auto shader =
                m_shader_modules.find(create_infos[index].stage.module);
            if (shader == m_shader_modules.end()) {
                continue;
            }
            PipelineInfo info{
                shader->second,
                create_infos[index].layout,
                create_infos[index].stage.module,
            };
            m_pipelines[pipelines[index]] = info;
            matches.emplace_back(pipelines[index], info);
        }
    }
    for (const auto& [pipeline, info] : matches) {
        std::ostringstream stream;
        stream << "Detroit exact retail compute pipeline matched kind="
               << shader_kind_name(info.kind) << " pipeline=0x" << std::hex
               << handle_value(pipeline) << " layout=0x"
               << handle_value(info.layout) << std::dec;
        log::write(log::Level::Info, stream.str());
    }
}

void VulkanQuanticOutputProbe::on_destroy_pipeline(VkPipeline pipeline) {
    if (!m_enabled.load(std::memory_order_acquire)) {
        return;
    }
    std::scoped_lock lock{m_mutex};
    m_pipelines.erase(pipeline);
}

void VulkanQuanticOutputProbe::on_create_descriptor_set_layout(
    VkDescriptorSetLayout set_layout,
    const VkDescriptorSetLayoutCreateInfo* create_info) {
    if (!m_enabled.load(std::memory_order_acquire) ||
        set_layout == VK_NULL_HANDLE || create_info == nullptr) {
        return;
    }

    const VkDescriptorSetLayoutBindingFlagsCreateInfo* flags_info{};
    for (auto* extension = reinterpret_cast<const VkBaseInStructure*>(
             create_info->pNext);
         extension != nullptr; extension = extension->pNext) {
        if (extension->sType ==
            VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO) {
            flags_info = reinterpret_cast<
                const VkDescriptorSetLayoutBindingFlagsCreateInfo*>(extension);
            break;
        }
    }

    auto layout = std::make_shared<DescriptorSetLayoutInfo>();
    const auto flags_valid = flags_info == nullptr ||
        (flags_info->bindingCount == create_info->bindingCount &&
         (flags_info->bindingCount == 0 ||
          flags_info->pBindingFlags != nullptr));
    layout->reliable = flags_valid &&
        (create_info->bindingCount == 0 || create_info->pBindings != nullptr);
    if (layout->reliable) {
        for (uint32_t index{}; index < create_info->bindingCount; ++index) {
            const auto& source = create_info->pBindings[index];
            const auto binding_flags = flags_info != nullptr
                ? flags_info->pBindingFlags[index]
                : VkDescriptorBindingFlags{};
            const auto [_, inserted] = layout->bindings.emplace(
                source.binding,
                DescriptorBindingInfo{
                    source.descriptorType,
                    source.descriptorCount,
                    source.stageFlags,
                    binding_flags,
                    source.pImmutableSamplers != nullptr,
                });
            if (!inserted ||
                source.descriptorType == VK_DESCRIPTOR_TYPE_MUTABLE_EXT) {
                layout->reliable = false;
            }
            if ((binding_flags &
                 VK_DESCRIPTOR_BINDING_VARIABLE_DESCRIPTOR_COUNT_BIT) != 0) {
                if (layout->variable_binding.has_value()) {
                    layout->reliable = false;
                }
                layout->variable_binding = source.binding;
            }
        }
    }

    std::scoped_lock lock{m_mutex};
    m_descriptor_layouts[set_layout] = std::move(layout);
}

void VulkanQuanticOutputProbe::on_destroy_descriptor_set_layout(
    VkDescriptorSetLayout set_layout) {
    if (!m_enabled.load(std::memory_order_acquire)) {
        return;
    }
    std::scoped_lock lock{m_mutex};
    // Allocated sets retain a shared immutable copy of their layout metadata.
    m_descriptor_layouts.erase(set_layout);
}

void VulkanQuanticOutputProbe::on_allocate_descriptor_sets(
    const VkDescriptorSetAllocateInfo* allocate_info,
    const VkDescriptorSet* descriptor_sets) {
    if (!m_enabled.load(std::memory_order_acquire) ||
        allocate_info == nullptr ||
        allocate_info->descriptorPool == VK_NULL_HANDLE ||
        allocate_info->descriptorSetCount == 0 ||
        allocate_info->pSetLayouts == nullptr || descriptor_sets == nullptr) {
        return;
    }

    const VkDescriptorSetVariableDescriptorCountAllocateInfo* variable_info{};
    for (auto* extension = reinterpret_cast<const VkBaseInStructure*>(
             allocate_info->pNext);
         extension != nullptr; extension = extension->pNext) {
        if (extension->sType ==
            VK_STRUCTURE_TYPE_DESCRIPTOR_SET_VARIABLE_DESCRIPTOR_COUNT_ALLOCATE_INFO) {
            variable_info = reinterpret_cast<
                const VkDescriptorSetVariableDescriptorCountAllocateInfo*>(
                    extension);
            break;
        }
    }
    const auto variable_counts_valid = variable_info != nullptr &&
        variable_info->descriptorSetCount ==
            allocate_info->descriptorSetCount &&
        variable_info->pDescriptorCounts != nullptr;

    std::scoped_lock lock{m_mutex};
    for (uint32_t index{}; index < allocate_info->descriptorSetCount; ++index) {
        if (descriptor_sets[index] == VK_NULL_HANDLE) {
            continue;
        }
        // Vulkan handles may be recycled after a pool reset. Never let the
        // recycled set inherit binding evidence from its prior lifetime.
        m_descriptor_sets[descriptor_sets[index]] = {};
        DescriptorOwner owner{};
        owner.pool = allocate_info->descriptorPool;
        const auto layout = m_descriptor_layouts.find(
            allocate_info->pSetLayouts[index]);
        if (layout != m_descriptor_layouts.end()) {
            owner.layout = layout->second;
            if (owner.layout->variable_binding.has_value() &&
                variable_info != nullptr && !variable_counts_valid) {
                m_descriptor_sets[descriptor_sets[index]].reliable = false;
            }
            if (owner.layout->variable_binding.has_value() &&
                variable_counts_valid) {
                owner.variable_count = variable_info->pDescriptorCounts[index];
                const auto binding = owner.layout->bindings.find(
                    *owner.layout->variable_binding);
                if (binding == owner.layout->bindings.end() ||
                    owner.variable_count > binding->second.count) {
                    m_descriptor_sets[descriptor_sets[index]].reliable = false;
                }
            }
        } else {
            m_descriptor_sets[descriptor_sets[index]].reliable = false;
        }
        m_descriptor_owners[descriptor_sets[index]] = std::move(owner);
    }
}

void VulkanQuanticOutputProbe::on_free_descriptor_sets(
    uint32_t descriptor_set_count,
    const VkDescriptorSet* descriptor_sets,
    VkResult result) {
    if (!m_enabled.load(std::memory_order_acquire) || result != VK_SUCCESS ||
        descriptor_sets == nullptr) {
        return;
    }
    std::scoped_lock lock{m_mutex};
    for (uint32_t index{}; index < descriptor_set_count; ++index) {
        m_descriptor_sets.erase(descriptor_sets[index]);
        m_descriptor_owners.erase(descriptor_sets[index]);
    }
}

void VulkanQuanticOutputProbe::on_reset_descriptor_pool(
    VkDescriptorPool descriptor_pool,
    VkResult result) {
    if (!m_enabled.load(std::memory_order_acquire) || result != VK_SUCCESS ||
        descriptor_pool == VK_NULL_HANDLE) {
        return;
    }
    std::scoped_lock lock{m_mutex};
    for (auto owner = m_descriptor_owners.begin();
         owner != m_descriptor_owners.end();) {
        if (owner->second.pool != descriptor_pool) {
            ++owner;
            continue;
        }
        m_descriptor_sets.erase(owner->first);
        owner = m_descriptor_owners.erase(owner);
    }
}

void VulkanQuanticOutputProbe::on_destroy_descriptor_pool(
    VkDescriptorPool descriptor_pool) {
    if (!m_enabled.load(std::memory_order_acquire) ||
        descriptor_pool == VK_NULL_HANDLE) {
        return;
    }
    std::scoped_lock lock{m_mutex};
    for (auto owner = m_descriptor_owners.begin();
         owner != m_descriptor_owners.end();) {
        if (owner->second.pool != descriptor_pool) {
            ++owner;
            continue;
        }
        m_descriptor_sets.erase(owner->first);
        owner = m_descriptor_owners.erase(owner);
    }
}

std::optional<VulkanQuanticOutputProbe::DescriptorSpan>
VulkanQuanticOutputProbe::descriptor_span_locked(
    VkDescriptorSet descriptor_set,
    uint32_t binding,
    uint32_t array_element,
    uint32_t descriptor_count) const {
    if (descriptor_count > kMaximumDescriptorSpan) {
        return std::nullopt;
    }
    const auto owner = m_descriptor_owners.find(descriptor_set);
    const auto state = m_descriptor_sets.find(descriptor_set);
    if (owner == m_descriptor_owners.end() ||
        state == m_descriptor_sets.end() || !state->second.reliable ||
        owner->second.layout == nullptr ||
        !owner->second.layout->reliable) {
        return std::nullopt;
    }

    const auto& layout = *owner->second.layout;
    const auto first = layout.bindings.find(binding);
    if (first == layout.bindings.end() || first->second.count == 0) {
        return std::nullopt;
    }
    const auto expected = first->second;
    DescriptorSpan span{};
    span.type = expected.type;
    span.keys.reserve(descriptor_count);

    auto current_binding = binding;
    auto current_element = array_element;
    auto remaining = descriptor_count;
    while (remaining != 0) {
        const auto current = layout.bindings.find(current_binding);
        if (current == layout.bindings.end()) {
            return std::nullopt;
        }
        const auto& info = current->second;
        if (info.count == 0) {
            if (current_binding == std::numeric_limits<uint32_t>::max()) {
                return std::nullopt;
            }
            ++current_binding;
            current_element = 0;
            continue;
        }
        if (info.type != expected.type || info.stages != expected.stages ||
            info.flags != expected.flags ||
            info.immutable_samplers != expected.immutable_samplers) {
            return std::nullopt;
        }
        auto count = info.count;
        if (layout.variable_binding == current_binding) {
            count = owner->second.variable_count;
        }
        if (current_element >= count) {
            return std::nullopt;
        }
        const auto available = count - current_element;
        const auto consumed = std::min(remaining, available);
        for (uint32_t element{}; element < consumed; ++element) {
            span.keys.push_back(descriptor_key(
                current_binding, current_element + element));
        }
        remaining -= consumed;
        if (remaining == 0) {
            break;
        }
        if (current_binding == std::numeric_limits<uint32_t>::max()) {
            return std::nullopt;
        }
        ++current_binding;
        current_element = 0;
    }
    return span;
}

void VulkanQuanticOutputProbe::on_update_descriptor_sets(
    uint32_t write_count,
    const VkWriteDescriptorSet* writes,
    uint32_t copy_count,
    const VkCopyDescriptorSet* copies) {
    if (!m_enabled.load(std::memory_order_acquire)) {
        return;
    }

    if ((write_count == 0 || writes == nullptr) &&
        (copy_count == 0 || copies == nullptr)) {
        return;
    }

    std::scoped_lock lock{m_mutex};
    for (uint32_t index{}; index < write_count && writes != nullptr; ++index) {
        const auto& write = writes[index];
        if (write.dstSet == VK_NULL_HANDLE) {
            continue;
        }
        if (write.descriptorCount == 0) {
            continue;
        }
        auto& set = m_descriptor_sets[write.dstSet];
        const auto span = descriptor_span_locked(
            write.dstSet, write.dstBinding, write.dstArrayElement,
            write.descriptorCount);
        if (!span.has_value() || span->type != write.descriptorType) {
            set.reliable = false;
            continue;
        }
        if (write.descriptorType != VK_DESCRIPTOR_TYPE_STORAGE_IMAGE) {
            for (const auto key : span->keys) {
                set.images.erase(key);
            }
            continue;
        }
        if (write.pImageInfo == nullptr) {
            set.reliable = false;
            continue;
        }
        for (uint32_t element{}; element < span->keys.size(); ++element) {
            const auto& image = write.pImageInfo[element];
            set.images[span->keys[element]] = {
                write.descriptorType,
                VK_NULL_HANDLE,
                image.imageView,
                image.imageLayout,
                ++m_descriptor_update_serial,
            };
        }
    }

    for (uint32_t index{}; index < copy_count && copies != nullptr; ++index) {
        const auto& copy = copies[index];
        if (copy.srcSet == VK_NULL_HANDLE || copy.dstSet == VK_NULL_HANDLE) {
            continue;
        }
        if (copy.descriptorCount == 0) {
            continue;
        }
        auto& destination = m_descriptor_sets[copy.dstSet];
        const auto source = m_descriptor_sets.find(copy.srcSet);
        const auto source_span = descriptor_span_locked(
            copy.srcSet, copy.srcBinding, copy.srcArrayElement,
            copy.descriptorCount);
        const auto destination_span = descriptor_span_locked(
            copy.dstSet, copy.dstBinding, copy.dstArrayElement,
            copy.descriptorCount);
        if (source == m_descriptor_sets.end() ||
            !source->second.reliable || !source_span.has_value() ||
            !destination_span.has_value() ||
            source_span->type != destination_span->type ||
            source_span->keys.size() != destination_span->keys.size()) {
            destination.reliable = false;
            continue;
        }

        std::vector<std::optional<DescriptorImage>> copied_images{};
        copied_images.reserve(source_span->keys.size());
        for (const auto key : source_span->keys) {
            const auto image = source->second.images.find(key);
            copied_images.emplace_back(
                image != source->second.images.end()
                    ? std::optional<DescriptorImage>{image->second}
                    : std::nullopt);
        }
        for (std::size_t element{}; element < copied_images.size(); ++element) {
            const auto destination_key = destination_span->keys[element];
            if (!copied_images[element].has_value()) {
                destination.images.erase(destination_key);
                continue;
            }
            auto copied = *copied_images[element];
            copied.update_serial = ++m_descriptor_update_serial;
            destination.images[destination_key] = copied;
        }
    }
}

void VulkanQuanticOutputProbe::on_begin_command_buffer(
    VkCommandBuffer command_buffer) {
    if (!m_enabled.load(std::memory_order_acquire) ||
        command_buffer == VK_NULL_HANDLE) {
        return;
    }
    std::scoped_lock lock{m_mutex};
    auto& command = m_commands[command_buffer];
    command = {};
    command.generation = ++m_command_generation;
}

void VulkanQuanticOutputProbe::on_bind_descriptor_sets(
    VkCommandBuffer command_buffer,
    VkPipelineBindPoint bind_point,
    VkPipelineLayout layout,
    uint32_t first_set,
    uint32_t descriptor_set_count,
    const VkDescriptorSet* descriptor_sets) {
    if (!m_enabled.load(std::memory_order_acquire) ||
        bind_point != VK_PIPELINE_BIND_POINT_COMPUTE ||
        command_buffer == VK_NULL_HANDLE || descriptor_sets == nullptr) {
        return;
    }
    std::scoped_lock lock{m_mutex};
    auto& command = m_commands[command_buffer];
    if (command.generation == 0) {
        command.generation = ++m_command_generation;
    }
    command.descriptor_layout = layout;
    for (uint32_t index{}; index < descriptor_set_count; ++index) {
        command.compute_sets[first_set + index] = descriptor_sets[index];
    }
}

void VulkanQuanticOutputProbe::on_bind_pipeline(
    VkCommandBuffer command_buffer,
    VkPipelineBindPoint bind_point,
    VkPipeline pipeline) {
    if (!m_enabled.load(std::memory_order_acquire) ||
        bind_point != VK_PIPELINE_BIND_POINT_COMPUTE ||
        command_buffer == VK_NULL_HANDLE) {
        return;
    }
    std::scoped_lock lock{m_mutex};
    auto& command = m_commands[command_buffer];
    if (command.generation == 0) {
        command.generation = ++m_command_generation;
    }
    command.compute_pipeline = pipeline;
}

std::optional<VulkanQuanticOutputProbe::DescriptorImage>
VulkanQuanticOutputProbe::descriptor_image_locked(
    VkDescriptorSet descriptor_set,
    uint32_t binding,
    uint32_t array_element) const {
    if (m_descriptor_owners.find(descriptor_set) ==
        m_descriptor_owners.end()) {
        return std::nullopt;
    }
    const auto set = m_descriptor_sets.find(descriptor_set);
    if (set == m_descriptor_sets.end() || !set->second.reliable) {
        return std::nullopt;
    }
    const auto image = set->second.images.find(
        descriptor_key(binding, array_element));
    return image != set->second.images.end()
        ? std::optional<DescriptorImage>{image->second}
        : std::nullopt;
}

VulkanQuanticOutputProbe::OutputImage
VulkanQuanticOutputProbe::resolve_output_locked(
    VkDescriptorSet descriptor_set,
    uint32_t binding) const {
    OutputImage output{};
    const auto descriptor = descriptor_image_locked(
        descriptor_set, binding, 0);
    if (!descriptor.has_value()) {
        return output;
    }
    output.descriptor = *descriptor;
    const auto owner = m_descriptor_owners.find(descriptor_set);
    if (owner == m_descriptor_owners.end() ||
        owner->second.layout == nullptr ||
        !owner->second.layout->reliable) {
        return {};
    }
    const auto binding_info = owner->second.layout->bindings.find(binding);
    if (binding_info == owner->second.layout->bindings.end() ||
        binding_info->second.type != VK_DESCRIPTOR_TYPE_STORAGE_IMAGE ||
        binding_info->second.count == 0) {
        return {};
    }
    output.binding_flags = binding_info->second.flags;
    const auto view = m_image_views.find(descriptor->view);
    if (view == m_image_views.end()) {
        return output;
    }
    const auto image = m_images.find(view->second.image);
    if (image == m_images.end()) {
        return output;
    }
    output.view = view->second;
    output.image = image->second;
    output.resolved = true;
    return output;
}

void VulkanQuanticOutputProbe::record_dispatch_locked(
    VkCommandBuffer command_buffer,
    uint32_t group_count_x,
    uint32_t group_count_y,
    uint32_t group_count_z,
    bool indirect,
    VkBuffer indirect_buffer,
    VkDeviceSize indirect_offset) {
    auto command = m_commands.find(command_buffer);
    if (command == m_commands.end() || command->second.overflow) {
        return;
    }
    const auto pipeline = m_pipelines.find(command->second.compute_pipeline);
    if (pipeline == m_pipelines.end()) {
        return;
    }
    if (command->second.events.size() >= kMaximumCommandEvents) {
        command->second.overflow = true;
        command->second.events.clear();
        return;
    }

    DispatchInfo dispatch{};
    dispatch.kind = pipeline->second.kind;
    dispatch.pipeline = pipeline->first;
    dispatch.pipeline_layout = pipeline->second.layout;
    dispatch.descriptor_layout = command->second.descriptor_layout;
    dispatch.groups_x = group_count_x;
    dispatch.groups_y = group_count_y;
    dispatch.groups_z = group_count_z;
    dispatch.indirect = indirect;
    dispatch.indirect_buffer = indirect_buffer;
    dispatch.indirect_offset = indirect_offset;
    dispatch.exact_layout =
        dispatch.pipeline_layout != VK_NULL_HANDLE &&
        dispatch.pipeline_layout == dispatch.descriptor_layout;
    const auto set = command->second.compute_sets.find(0);
    if (set != command->second.compute_sets.end()) {
        dispatch.descriptor_set = set->second;
    }

    CommandEvent event{};
    event.type = CommandEvent::Type::Dispatch;
    event.dispatch = dispatch;
    command->second.events.push_back(event);
}

void VulkanQuanticOutputProbe::on_dispatch(
    VkCommandBuffer command_buffer,
    uint32_t group_count_x,
    uint32_t group_count_y,
    uint32_t group_count_z) {
    if (!m_enabled.load(std::memory_order_acquire)) {
        return;
    }
    std::scoped_lock lock{m_mutex};
    record_dispatch_locked(
        command_buffer, group_count_x, group_count_y, group_count_z,
        false, VK_NULL_HANDLE, 0);
}

void VulkanQuanticOutputProbe::on_dispatch_indirect(
    VkCommandBuffer command_buffer,
    VkBuffer parameter_buffer,
    VkDeviceSize parameter_offset) {
    if (!m_enabled.load(std::memory_order_acquire)) {
        return;
    }
    std::scoped_lock lock{m_mutex};
    record_dispatch_locked(
        command_buffer, 0, 0, 0, true,
        parameter_buffer, parameter_offset);
}

void VulkanQuanticOutputProbe::on_execute_commands(
    VkCommandBuffer command_buffer,
    uint32_t command_buffer_count,
    const VkCommandBuffer* command_buffers) {
    if (!m_enabled.load(std::memory_order_acquire) ||
        command_buffer == VK_NULL_HANDLE || command_buffers == nullptr) {
        return;
    }
    std::scoped_lock lock{m_mutex};
    auto& parent = m_commands[command_buffer];
    if (parent.generation == 0) {
        parent.generation = ++m_command_generation;
    }
    for (uint32_t index{}; index < command_buffer_count; ++index) {
        if (parent.events.size() >= kMaximumCommandEvents) {
            parent.overflow = true;
            parent.events.clear();
            return;
        }
        const auto child = m_commands.find(command_buffers[index]);
        CommandEvent event{};
        event.type = CommandEvent::Type::Execute;
        event.child = {
            command_buffers[index],
            child != m_commands.end() ? child->second.generation : 0,
        };
        parent.events.push_back(event);
    }
}

void VulkanQuanticOutputProbe::collect_command_locked(
    const CommandReference& reference,
    PreparedSubmission& submission,
    uint32_t& order,
    uint64_t& stereo_epoch,
    std::unordered_set<VkCommandBuffer>& recursion_stack,
    uint32_t depth) {
    if (reference.command_buffer == VK_NULL_HANDLE ||
        reference.generation == 0 || depth > kMaximumTraversalDepth ||
        !recursion_stack.insert(reference.command_buffer).second) {
        return;
    }
    const auto command = m_commands.find(reference.command_buffer);
    if (command == m_commands.end() || command->second.overflow ||
        command->second.generation != reference.generation) {
        recursion_stack.erase(reference.command_buffer);
        return;
    }

    for (const auto& event : command->second.events) {
        if (event.type == CommandEvent::Type::Execute) {
            collect_command_locked(
                event.child, submission, order, stereo_epoch,
                recursion_stack, depth + 1);
            continue;
        }
        ++order;
        if (event.dispatch.kind == ShaderKind::StereoMatrices) {
            ++submission.stereo_matrix_dispatches;
            stereo_epoch = ++m_stereo_sequence_serial;
            continue;
        }
        if (submission.output_dispatches.size() >=
            kMaximumFrameDispatches) {
            submission.overflow = true;
            continue;
        }
        auto dispatch = event.dispatch;
        dispatch.color = resolve_output_locked(
            dispatch.descriptor_set, kColorBinding);
        dispatch.packed_vr = resolve_output_locked(
            dispatch.descriptor_set, kPackedVrBinding);
        submission.output_dispatches.push_back({
            dispatch,
            submission.queue,
            submission.submit_serial,
            order,
            stereo_epoch,
            stereo_epoch != 0,
        });
    }
    recursion_stack.erase(reference.command_buffer);
}

VulkanQuanticOutputProbe::PreparedSubmission
VulkanQuanticOutputProbe::prepare_queue_submit(
    VkQueue queue,
    uint32_t submit_count,
    const VkSubmitInfo* submits,
    bool engine_stereo_coherent) {
    PreparedSubmission submission{};
    if (!m_enabled.load(std::memory_order_acquire) ||
        !engine_stereo_coherent || queue == VK_NULL_HANDLE ||
        submit_count == 0 || submits == nullptr) {
        if (!engine_stereo_coherent) {
            m_unlabelled_pair_proven.store(
                false, std::memory_order_release);
        }
        return submission;
    }

    std::scoped_lock lock{m_mutex};
    submission.valid = true;
    submission.queue = queue;
    submission.submit_serial = ++m_submit_serial;
    submission.frame_serial = m_frame_serial;
    uint32_t order{};
    auto stereo_epoch = m_frame_stereo_epoch_by_queue[queue];
    for (uint32_t submit_index{}; submit_index < submit_count; ++submit_index) {
        const auto& submit = submits[submit_index];
        if (submit.pCommandBuffers == nullptr) {
            continue;
        }
        for (uint32_t command_index{};
             command_index < submit.commandBufferCount;
             ++command_index) {
            const auto command = m_commands.find(
                submit.pCommandBuffers[command_index]);
            if (command == m_commands.end()) {
                continue;
            }
            std::unordered_set<VkCommandBuffer> recursion_stack{};
            collect_command_locked(
                {command->first, command->second.generation}, submission,
                order, stereo_epoch,
                recursion_stack, 0);
        }
    }
    submission.final_stereo_epoch = stereo_epoch;
    return submission;
}

void VulkanQuanticOutputProbe::complete_queue_submit(
    PreparedSubmission submission,
    VkResult result,
    bool engine_stereo_coherent) {
    if (!m_enabled.load(std::memory_order_acquire) || !submission.valid) {
        return;
    }
    if (!engine_stereo_coherent || result != VK_SUCCESS) {
        if (!engine_stereo_coherent) {
            m_unlabelled_pair_proven.store(
                false, std::memory_order_release);
        }
        return;
    }

    std::scoped_lock lock{m_mutex};
    if (submission.frame_serial != m_frame_serial) {
        // Never carry a delayed submit snapshot across a desktop-present
        // boundary; its descriptor identities belong to the prior frame.
        return;
    }
    m_frame_stereo_epoch_by_queue[submission.queue] =
        submission.final_stereo_epoch;
    if (submission.stereo_matrix_dispatches >
        std::numeric_limits<uint32_t>::max() -
            m_frame_stereo_matrix_dispatches) {
        m_frame_overflow = true;
    } else {
        m_frame_stereo_matrix_dispatches +=
            submission.stereo_matrix_dispatches;
    }
    if (submission.overflow || submission.output_dispatches.size() >
        kMaximumFrameDispatches - std::min(
            kMaximumFrameDispatches,
            m_frame_output_dispatches.size())) {
        m_frame_overflow = true;
        return;
    }
    m_frame_output_dispatches.insert(
        m_frame_output_dispatches.end(),
        submission.output_dispatches.begin(),
        submission.output_dispatches.end());
}

void VulkanQuanticOutputProbe::log_frame_locked(
    VkExtent2D desktop_extent,
    bool engine_stereo_coherent) {
    std::vector<const SubmittedDispatch*> complete{};
    for (const auto& submitted : m_frame_output_dispatches) {
        if (complete_output_dispatch(submitted.dispatch) &&
            submitted.stereo_matrices_preceded) {
            complete.push_back(&submitted);
        }
    }

    std::vector<std::pair<std::size_t, std::size_t>> candidate_pairs{};
    for (std::size_t left{}; left < complete.size(); ++left) {
        for (std::size_t right = left + 1; right < complete.size(); ++right) {
            if (same_output_profile(
                complete[left]->dispatch,
                    complete[right]->dispatch) &&
                complete[left]->queue == complete[right]->queue &&
                complete[left]->submit_serial ==
                    complete[right]->submit_serial &&
                complete[left]->order < complete[right]->order &&
                complete[left]->stereo_epoch != 0 &&
                complete[left]->stereo_epoch ==
                    complete[right]->stereo_epoch &&
                distinct_output_resources(
                    complete[left]->dispatch,
                    complete[right]->dispatch)) {
                candidate_pairs.emplace_back(left, right);
            }
        }
    }

    const auto proven = engine_stereo_coherent && !m_frame_overflow &&
        candidate_pairs.size() == 1;
    m_unlabelled_pair_proven.store(proven, std::memory_order_release);
    const auto signature = summary_signature(
        m_frame_output_dispatches.size(), complete.size(),
        candidate_pairs.size(), m_frame_stereo_matrix_dispatches,
        m_frame_overflow, engine_stereo_coherent);
    const auto changed = signature != m_last_summary_signature;
    m_last_summary_signature = signature;
    if (!changed && m_detailed_log_budget == 0) {
        return;
    }

    std::ostringstream summary;
    summary << "Detroit Output_VR frame=" << m_frame_serial
            << " engine_stereo_coherent=" << engine_stereo_coherent
            << " stereo_matrix_dispatches="
            << m_frame_stereo_matrix_dispatches
            << " output_dispatches=" << m_frame_output_dispatches.size()
            << " complete_outputs=" << complete.size()
            << " candidate_pairs=" << candidate_pairs.size()
            << " overflow=" << m_frame_overflow
            << " pair_state="
            << (proven ? "proven-unlabelled" : "rejected")
            << " desktop_extent=" << desktop_extent.width << 'x'
            << desktop_extent.height;
    log::write(
        proven ? log::Level::Info : log::Level::Warning,
        summary.str());

    if (m_detailed_log_budget == 0) {
        return;
    }
    --m_detailed_log_budget;
    const auto detail_count = std::min<std::size_t>(
        m_frame_output_dispatches.size(), 6);
    for (std::size_t index{}; index < detail_count; ++index) {
        const auto& submitted = m_frame_output_dispatches[index];
        const auto& dispatch = submitted.dispatch;
        std::ostringstream detail;
        detail << "Detroit Output_VR dispatch[" << index << "] kind="
               << shader_kind_name(dispatch.kind)
               << " pipeline=0x" << std::hex
               << handle_value(dispatch.pipeline)
               << " set0=0x" << handle_value(dispatch.descriptor_set)
               << std::dec << " groups=" << dispatch.groups_x << 'x'
               << dispatch.groups_y << 'x' << dispatch.groups_z
               << " indirect=" << dispatch.indirect
               << " exact_layout=" << dispatch.exact_layout
               << " stereo_preceded="
               << submitted.stereo_matrices_preceded
               << " stereo_epoch=" << submitted.stereo_epoch
               << " submit=" << submitted.submit_serial
               << " queue=0x" << std::hex
               << handle_value(submitted.queue) << std::dec
               << " order=" << submitted.order;
        append_output(detail, "binding16", dispatch.color);
        append_output(detail, "binding20", dispatch.packed_vr);
        log::write(log::Level::Info, detail.str());
    }
}

void VulkanQuanticOutputProbe::clear_frame_locked() {
    m_frame_output_dispatches.clear();
    m_frame_stereo_epoch_by_queue.clear();
    m_frame_stereo_matrix_dispatches = 0;
    m_frame_overflow = false;
}

void VulkanQuanticOutputProbe::on_present(
    VkExtent2D desktop_extent,
    bool engine_stereo_coherent) {
    if (!m_enabled.load(std::memory_order_acquire)) {
        return;
    }
    std::scoped_lock lock{m_mutex};
    ++m_frame_serial;
    if (m_frame_output_dispatches.empty()) {
        m_unlabelled_pair_proven.store(false, std::memory_order_release);
        if (engine_stereo_coherent) {
            ++m_active_empty_frames;
            if (m_active_empty_frames == 1 || m_active_empty_frames == 60 ||
                m_active_empty_frames == 300) {
                std::ostringstream stream;
                stream << "Detroit Output_VR attribution is waiting for an exact dispatch after "
                       << m_active_empty_frames
                       << " active present(s); output_shader_seen="
                       << m_output_shader_seen
                       << " stereo_shader_seen=" << m_stereo_shader_seen
                       << " mono_fallback=active";
                log::write(log::Level::Warning, stream.str());
            }
        }
        clear_frame_locked();
        return;
    }
    m_active_empty_frames = 0;
    log_frame_locked(desktop_extent, engine_stereo_coherent);
    clear_frame_locked();
}

bool VulkanQuanticOutputProbe::unlabelled_pair_proven() const noexcept {
    return m_unlabelled_pair_proven.load(std::memory_order_acquire);
}

void VulkanQuanticOutputProbe::reset() {
    std::scoped_lock lock{m_mutex};
    m_images.clear();
    m_swapchains.clear();
    m_swapchain_image_owners.clear();
    m_image_views.clear();
    m_shader_modules.clear();
    m_pipelines.clear();
    m_descriptor_layouts.clear();
    m_descriptor_sets.clear();
    m_descriptor_owners.clear();
    m_commands.clear();
    clear_frame_locked();
    m_unlabelled_pair_proven.store(false, std::memory_order_release);
    m_descriptor_update_serial = 0;
    m_command_generation = 0;
    m_submit_serial = 0;
    m_stereo_sequence_serial = 0;
    m_frame_serial = 0;
    m_active_empty_frames = 0;
    m_last_summary_signature = 0;
    m_detailed_log_budget = 8;
    m_output_shader_seen = false;
    m_stereo_shader_seen = false;
}

} // namespace detroitvr
