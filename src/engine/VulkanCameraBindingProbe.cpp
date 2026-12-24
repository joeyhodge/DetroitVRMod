#include "engine/VulkanCameraBindingProbe.hpp"

#include "common/Log.hpp"
#include "common/StereoCameraMath.hpp"
#include "runtime/OpenXRRuntime.hpp"
#include "shaders/generated/VerifiedMatrixStereoSpirv.hpp"
#include "shaders/generated/ViewportStereoPatchSpirv.hpp"

#include <Windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <iomanip>
#include <iterator>
#include <limits>
#include <sstream>
#include <string>
#include <string_view>
#include <type_traits>

namespace detroitvr {
namespace {

constexpr std::string_view kWorldPositionShaderSha256 =
    "24c3471f8aaccd9364551672ea4b7131224990313ad8a832297a9a13dc25ce6a";
constexpr std::string_view kWorldFragmentShaderSha256 =
    "12a30da27811d88566f24d0c880197a4441f55be847dc78d3245ebe45c72f91b";
constexpr std::string_view kWorldComputeShaderSha256 =
    "a73c36d98fea89910b44153556a4cc19954e35f282e60e5dce582a9f9e47abf7";
constexpr std::string_view kViewportMatrixProducerShaderSha256 =
    "a0e1769d21957964a93e1ce747fb9a1e9eb01bc858e78f0061975f0e01ab0f81";
constexpr VkDeviceSize kFramePartitionSize = 12582912;
constexpr VkDeviceSize kRetailCameraBufferSize =
    kFramePartitionSize * 3;
constexpr VkDeviceSize kCameraArenaBegin = 65536;
constexpr VkDeviceSize kCameraArenaEnd = 524288;
struct CameraBindingSlot {
    uint32_t set;
    uint32_t binding;
};
// The installed Steam build's world S_PASS is set 0/binding 54. The
// Steamless capture's set 2/binding 53 aliases an auxiliary pass in this
// executable, so accepting both profiles at runtime can deform character
// geometry instead of moving the camera.
constexpr std::array<CameraBindingSlot, 1> kRetailGraphicsCameraSlots{{
    {0, 54},
}};
constexpr uint32_t kRetailComputeCameraSet = 0;
constexpr uint32_t kRetailComputeCameraBinding = 53;
constexpr uint32_t kViewportProducerSet = 0;
constexpr uint32_t kViewportProducerBinding = 28;
constexpr uint32_t kViewportProducerOutputBinding = 44;
constexpr VkDeviceSize kViewportRecordStride = 400;
constexpr VkDeviceSize kViewportViewProjectionOffset = 0;
constexpr VkDeviceSize kViewportViewOffset = 256;
constexpr VkDeviceSize kViewportBufferSize = 44400;
constexpr uint32_t kViewportRecordCount = 37;
constexpr VkDeviceSize kViewportPrivateParametersSize = 96;
constexpr uint32_t kViewportPartitionCount = 3;
constexpr uint32_t kViewportPatchConstantsMagic = 0x44565243;
constexpr VkDeviceSize kViewportPrivateConstantsSize =
    kViewportPrivateParametersSize * kViewportPartitionCount;
constexpr VkDeviceSize kViewportPrivateControlSize =
    kViewportPrivateConstantsSize;
static_assert(
    kViewportBufferSize / kViewportPartitionCount ==
    kViewportRecordStride * kViewportRecordCount);
static_assert(
    (kViewportBufferSize / kViewportPartitionCount) / sizeof(uint32_t) ==
    3700);

std::optional<std::string> sha256_hex(const void* data, std::size_t size) noexcept {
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
    const auto close_algorithm = [&]() {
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
        close_algorithm();
        return std::nullopt;
    }
    close_algorithm();

    constexpr char digits[] = "0123456789abcdef";
    std::string result(digest.size() * 2, '0');
    for (std::size_t index{}; index < digest.size(); ++index) {
        result[index * 2] = digits[digest[index] >> 4U];
        result[index * 2 + 1] = digits[digest[index] & 0x0fU];
    }
    return result;
}

template <typename Handle>
std::uintptr_t handle_value(Handle handle) noexcept {
    return reinterpret_cast<std::uintptr_t>(handle);
}

std::size_t hash_combine(std::size_t seed, std::uintptr_t value) noexcept {
    return seed ^ (std::hash<std::uintptr_t>{}(value) + 0x9e3779b9U + (seed << 6U) + (seed >> 2U));
}

class FingerprintBuilder {
public:
    template <typename T>
    void value(const T& value) {
        static_assert(std::is_trivially_copyable_v<T>);
        const auto* first = reinterpret_cast<const std::byte*>(&value);
        m_bytes.insert(m_bytes.end(), first, first + sizeof(T));
    }

    void boolean(bool value) {
        const uint8_t encoded = value ? 1U : 0U;
        this->value(encoded);
    }

    void string(std::string_view value) {
        const auto size = static_cast<uint64_t>(value.size());
        this->value(size);
        const auto* first = reinterpret_cast<const std::byte*>(value.data());
        m_bytes.insert(m_bytes.end(), first, first + value.size());
    }

    void bytes(const void* data, std::size_t size) {
        const auto encoded_size = static_cast<uint64_t>(size);
        this->value(encoded_size);
        if (data == nullptr || size == 0) {
            return;
        }
        const auto* first = reinterpret_cast<const std::byte*>(data);
        m_bytes.insert(m_bytes.end(), first, first + size);
    }

    void pnext_types(const void* pnext) {
        const auto* current = reinterpret_cast<const VkBaseInStructure*>(pnext);
        uint32_t count{};
        while (current != nullptr && count < 32) {
            this->value(current->sType);
            current = current->pNext;
            ++count;
        }
        this->value(count);
    }

    std::string finish() const {
        const auto digest = sha256_hex(m_bytes.data(), m_bytes.size());
        return digest.value_or(std::string{});
    }

private:
    std::vector<std::byte> m_bytes{};
};

void append_specialization(
    FingerprintBuilder& builder,
    const VkSpecializationInfo* specialization) {
    builder.boolean(specialization != nullptr);
    if (specialization == nullptr) {
        return;
    }
    builder.value(specialization->mapEntryCount);
    for (uint32_t index{}; index < specialization->mapEntryCount; ++index) {
        const auto& entry = specialization->pMapEntries[index];
        builder.value(entry.constantID);
        builder.value(entry.offset);
        builder.value(static_cast<uint64_t>(entry.size));
    }
    builder.bytes(specialization->pData, specialization->dataSize);
}

void append_attachment_reference(
    FingerprintBuilder& builder,
    const VkAttachmentReference* reference) {
    builder.boolean(reference != nullptr);
    if (reference == nullptr) {
        return;
    }
    builder.value(reference->attachment);
    builder.value(reference->layout);
}

std::string descriptor_layout_fingerprint(
    const VkDescriptorSetLayoutCreateInfo& create_info,
    const std::vector<VkDescriptorBindingFlags>& binding_flags) {
    FingerprintBuilder builder{};
    builder.string("detroitvr-descriptor-layout-v1");
    builder.value(create_info.flags);
    builder.pnext_types(create_info.pNext);
    struct BindingRecord {
        VkDescriptorSetLayoutBinding binding{};
        VkDescriptorBindingFlags flags{};
    };
    std::vector<BindingRecord> records{};
    records.reserve(create_info.bindingCount);
    for (uint32_t index{}; index < create_info.bindingCount; ++index) {
        records.push_back(BindingRecord{
            create_info.pBindings[index],
            index < binding_flags.size() ? binding_flags[index] : 0});
    }
    std::sort(records.begin(), records.end(), [](const auto& left, const auto& right) {
        return left.binding.binding < right.binding.binding;
    });
    builder.value(static_cast<uint32_t>(records.size()));
    for (const auto& record : records) {
        builder.value(record.binding.binding);
        builder.value(record.binding.descriptorType);
        builder.value(record.binding.descriptorCount);
        builder.value(record.binding.stageFlags);
        builder.value(record.flags);
        builder.boolean(record.binding.pImmutableSamplers != nullptr);
    }
    return builder.finish();
}

std::string pipeline_layout_fingerprint(
    const VkPipelineLayoutCreateInfo& create_info,
    const std::vector<std::string>& set_layout_fingerprints) {
    FingerprintBuilder builder{};
    builder.string("detroitvr-pipeline-layout-v1");
    builder.value(create_info.flags);
    builder.pnext_types(create_info.pNext);
    builder.value(static_cast<uint32_t>(set_layout_fingerprints.size()));
    for (const auto& fingerprint : set_layout_fingerprints) {
        builder.string(fingerprint);
    }
    std::vector<VkPushConstantRange> ranges{};
    if (create_info.pushConstantRangeCount != 0 &&
        create_info.pPushConstantRanges != nullptr) {
        ranges.assign(
            create_info.pPushConstantRanges,
            create_info.pPushConstantRanges + create_info.pushConstantRangeCount);
    }
    std::sort(ranges.begin(), ranges.end(), [](const auto& left, const auto& right) {
        if (left.offset != right.offset) {
            return left.offset < right.offset;
        }
        return left.stageFlags < right.stageFlags;
    });
    builder.value(static_cast<uint32_t>(ranges.size()));
    for (const auto& range : ranges) {
        builder.value(range.stageFlags);
        builder.value(range.offset);
        builder.value(range.size);
    }
    return builder.finish();
}

std::string render_pass_fingerprint(const VkRenderPassCreateInfo& create_info) {
    FingerprintBuilder builder{};
    builder.string("detroitvr-render-pass-v1");
    builder.value(create_info.flags);
    builder.pnext_types(create_info.pNext);
    builder.value(create_info.attachmentCount);
    for (uint32_t index{}; index < create_info.attachmentCount; ++index) {
        const auto& attachment = create_info.pAttachments[index];
        builder.value(attachment.flags);
        builder.value(attachment.format);
        builder.value(attachment.samples);
        builder.value(attachment.loadOp);
        builder.value(attachment.storeOp);
        builder.value(attachment.stencilLoadOp);
        builder.value(attachment.stencilStoreOp);
        builder.value(attachment.initialLayout);
        builder.value(attachment.finalLayout);
    }
    builder.value(create_info.subpassCount);
    for (uint32_t index{}; index < create_info.subpassCount; ++index) {
        const auto& subpass = create_info.pSubpasses[index];
        builder.value(subpass.flags);
        builder.value(subpass.pipelineBindPoint);
        builder.value(subpass.inputAttachmentCount);
        for (uint32_t attachment{}; attachment < subpass.inputAttachmentCount; ++attachment) {
            append_attachment_reference(builder, &subpass.pInputAttachments[attachment]);
        }
        builder.value(subpass.colorAttachmentCount);
        for (uint32_t attachment{}; attachment < subpass.colorAttachmentCount; ++attachment) {
            append_attachment_reference(builder, &subpass.pColorAttachments[attachment]);
        }
        builder.boolean(subpass.pResolveAttachments != nullptr);
        if (subpass.pResolveAttachments != nullptr) {
            for (uint32_t attachment{}; attachment < subpass.colorAttachmentCount; ++attachment) {
                append_attachment_reference(builder, &subpass.pResolveAttachments[attachment]);
            }
        }
        append_attachment_reference(builder, subpass.pDepthStencilAttachment);
        builder.value(subpass.preserveAttachmentCount);
        for (uint32_t attachment{}; attachment < subpass.preserveAttachmentCount; ++attachment) {
            builder.value(subpass.pPreserveAttachments[attachment]);
        }
    }
    builder.value(create_info.dependencyCount);
    for (uint32_t index{}; index < create_info.dependencyCount; ++index) {
        const auto& dependency = create_info.pDependencies[index];
        builder.value(dependency.srcSubpass);
        builder.value(dependency.dstSubpass);
        builder.value(dependency.srcStageMask);
        builder.value(dependency.dstStageMask);
        builder.value(dependency.srcAccessMask);
        builder.value(dependency.dstAccessMask);
        builder.value(dependency.dependencyFlags);
    }
    return builder.finish();
}

void append_shader_stage(
    FingerprintBuilder& builder,
    const VkPipelineShaderStageCreateInfo& stage,
    std::string_view shader_digest) {
    builder.value(stage.flags);
    builder.value(stage.stage);
    builder.string(shader_digest);
    builder.string(stage.pName != nullptr ? stage.pName : "");
    builder.pnext_types(stage.pNext);
    append_specialization(builder, stage.pSpecializationInfo);
}

std::string graphics_pipeline_fingerprint(
    const VkGraphicsPipelineCreateInfo& create_info,
    const std::unordered_map<VkShaderModule, std::string>& shader_digests,
    std::string_view layout_fingerprint,
    std::string_view render_pass_fingerprint) {
    FingerprintBuilder builder{};
    builder.string("detroitvr-graphics-pipeline-v1");
    builder.value(create_info.flags);
    builder.pnext_types(create_info.pNext);
    std::vector<const VkPipelineShaderStageCreateInfo*> stages{};
    for (uint32_t index{}; index < create_info.stageCount; ++index) {
        stages.push_back(&create_info.pStages[index]);
    }
    std::sort(stages.begin(), stages.end(), [](const auto* left, const auto* right) {
        return left->stage < right->stage;
    });
    builder.value(static_cast<uint32_t>(stages.size()));
    for (const auto* stage : stages) {
        const auto digest = shader_digests.find(stage->module);
        append_shader_stage(
            builder, *stage,
            digest != shader_digests.end() ? digest->second : std::string_view{});
    }
    builder.string(layout_fingerprint);
    builder.string(render_pass_fingerprint);
    builder.value(create_info.subpass);

    builder.boolean(create_info.pVertexInputState != nullptr);
    if (create_info.pVertexInputState != nullptr) {
        const auto& state = *create_info.pVertexInputState;
        builder.value(state.flags);
        builder.pnext_types(state.pNext);
        builder.value(state.vertexBindingDescriptionCount);
        for (uint32_t index{}; index < state.vertexBindingDescriptionCount; ++index) {
            const auto& binding = state.pVertexBindingDescriptions[index];
            builder.value(binding.binding);
            builder.value(binding.stride);
            builder.value(binding.inputRate);
        }
        builder.value(state.vertexAttributeDescriptionCount);
        for (uint32_t index{}; index < state.vertexAttributeDescriptionCount; ++index) {
            const auto& attribute = state.pVertexAttributeDescriptions[index];
            builder.value(attribute.location);
            builder.value(attribute.binding);
            builder.value(attribute.format);
            builder.value(attribute.offset);
        }
    }
    builder.boolean(create_info.pInputAssemblyState != nullptr);
    if (create_info.pInputAssemblyState != nullptr) {
        const auto& state = *create_info.pInputAssemblyState;
        builder.value(state.flags);
        builder.value(state.topology);
        builder.value(state.primitiveRestartEnable);
        builder.pnext_types(state.pNext);
    }
    builder.boolean(create_info.pTessellationState != nullptr);
    if (create_info.pTessellationState != nullptr) {
        builder.value(create_info.pTessellationState->flags);
        builder.value(create_info.pTessellationState->patchControlPoints);
        builder.pnext_types(create_info.pTessellationState->pNext);
    }
    builder.boolean(create_info.pViewportState != nullptr);
    if (create_info.pViewportState != nullptr) {
        const auto& state = *create_info.pViewportState;
        builder.value(state.flags);
        builder.value(state.viewportCount);
        builder.boolean(state.pViewports != nullptr);
        if (state.pViewports != nullptr) {
            for (uint32_t index{}; index < state.viewportCount; ++index) {
                builder.value(state.pViewports[index]);
            }
        }
        builder.value(state.scissorCount);
        builder.boolean(state.pScissors != nullptr);
        if (state.pScissors != nullptr) {
            for (uint32_t index{}; index < state.scissorCount; ++index) {
                builder.value(state.pScissors[index]);
            }
        }
        builder.pnext_types(state.pNext);
    }
    builder.boolean(create_info.pRasterizationState != nullptr);
    if (create_info.pRasterizationState != nullptr) {
        const auto& state = *create_info.pRasterizationState;
        builder.value(state.flags);
        builder.value(state.depthClampEnable);
        builder.value(state.rasterizerDiscardEnable);
        builder.value(state.polygonMode);
        builder.value(state.cullMode);
        builder.value(state.frontFace);
        builder.value(state.depthBiasEnable);
        builder.value(state.depthBiasConstantFactor);
        builder.value(state.depthBiasClamp);
        builder.value(state.depthBiasSlopeFactor);
        builder.value(state.lineWidth);
        builder.pnext_types(state.pNext);
    }
    builder.boolean(create_info.pMultisampleState != nullptr);
    if (create_info.pMultisampleState != nullptr) {
        const auto& state = *create_info.pMultisampleState;
        builder.value(state.flags);
        builder.value(state.rasterizationSamples);
        builder.value(state.sampleShadingEnable);
        builder.value(state.minSampleShading);
        const auto sample_words =
            (static_cast<uint32_t>(state.rasterizationSamples) + 31U) / 32U;
        builder.boolean(state.pSampleMask != nullptr);
        if (state.pSampleMask != nullptr) {
            for (uint32_t index{}; index < sample_words; ++index) {
                builder.value(state.pSampleMask[index]);
            }
        }
        builder.value(state.alphaToCoverageEnable);
        builder.value(state.alphaToOneEnable);
        builder.pnext_types(state.pNext);
    }
    builder.boolean(create_info.pDepthStencilState != nullptr);
    if (create_info.pDepthStencilState != nullptr) {
        const auto& state = *create_info.pDepthStencilState;
        builder.value(state.flags);
        builder.value(state.depthTestEnable);
        builder.value(state.depthWriteEnable);
        builder.value(state.depthCompareOp);
        builder.value(state.depthBoundsTestEnable);
        builder.value(state.stencilTestEnable);
        builder.value(state.front);
        builder.value(state.back);
        builder.value(state.minDepthBounds);
        builder.value(state.maxDepthBounds);
        builder.pnext_types(state.pNext);
    }
    builder.boolean(create_info.pColorBlendState != nullptr);
    if (create_info.pColorBlendState != nullptr) {
        const auto& state = *create_info.pColorBlendState;
        builder.value(state.flags);
        builder.value(state.logicOpEnable);
        builder.value(state.logicOp);
        builder.value(state.attachmentCount);
        for (uint32_t index{}; index < state.attachmentCount; ++index) {
            builder.value(state.pAttachments[index]);
        }
        for (const auto constant : state.blendConstants) {
            builder.value(constant);
        }
        builder.pnext_types(state.pNext);
    }
    builder.boolean(create_info.pDynamicState != nullptr);
    if (create_info.pDynamicState != nullptr) {
        const auto& state = *create_info.pDynamicState;
        std::vector<VkDynamicState> dynamic_states{};
        if (state.dynamicStateCount != 0 && state.pDynamicStates != nullptr) {
            dynamic_states.assign(
                state.pDynamicStates,
                state.pDynamicStates + state.dynamicStateCount);
            std::sort(dynamic_states.begin(), dynamic_states.end());
        }
        builder.value(state.flags);
        builder.value(static_cast<uint32_t>(dynamic_states.size()));
        for (const auto dynamic_state : dynamic_states) {
            builder.value(dynamic_state);
        }
        builder.pnext_types(state.pNext);
    }
    builder.boolean(create_info.basePipelineHandle != VK_NULL_HANDLE);
    builder.value(create_info.basePipelineIndex);
    return builder.finish();
}

std::string compute_pipeline_fingerprint(
    const VkComputePipelineCreateInfo& create_info,
    const std::unordered_map<VkShaderModule, std::string>& shader_digests,
    std::string_view layout_fingerprint) {
    FingerprintBuilder builder{};
    builder.string("detroitvr-compute-pipeline-v1");
    builder.value(create_info.flags);
    builder.pnext_types(create_info.pNext);
    const auto digest = shader_digests.find(create_info.stage.module);
    append_shader_stage(
        builder, create_info.stage,
        digest != shader_digests.end() ? digest->second : std::string_view{});
    builder.string(layout_fingerprint);
    builder.boolean(create_info.basePipelineHandle != VK_NULL_HANDLE);
    builder.value(create_info.basePipelineIndex);
    return builder.finish();
}

template <typename T>
bool guarded_read(std::uintptr_t address, T& value) noexcept {
    __try {
        std::memcpy(&value, reinterpret_cast<const void*>(address), sizeof(value));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

template <typename T>
bool guarded_write(std::uintptr_t address, const T& value) noexcept {
    __try {
        std::memcpy(reinterpret_cast<void*>(address), &value, sizeof(value));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool guarded_read_bytes(
    std::uintptr_t address,
    void* destination,
    std::size_t size) noexcept {
    if (address == 0 || destination == nullptr || size == 0) {
        return false;
    }
    __try {
        std::memcpy(destination, reinterpret_cast<const void*>(address), size);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

struct CameraSnapshot {
    float position_x{};
    float position_y{};
    float position_z{};
    float at_x{};
    float at_y{};
    float at_z{};
    std::array<float, 16> source_transform{};
    bool has_source_transform{};
};

struct Vec3 {
    float x{};
    float y{};
    float z{};
};

Vec3 add(Vec3 left, Vec3 right) noexcept {
    return {left.x + right.x, left.y + right.y, left.z + right.z};
}

Vec3 scale(Vec3 value, float factor) noexcept {
    return {value.x * factor, value.y * factor, value.z * factor};
}

float length(Vec3 value) noexcept {
    return std::sqrt(value.x * value.x + value.y * value.y + value.z * value.z);
}

std::optional<Vec3> normalized(Vec3 value) noexcept {
    const auto magnitude = length(value);
    if (!std::isfinite(magnitude) || magnitude < 0.0001f) {
        return std::nullopt;
    }
    return scale(value, 1.0f / magnitude);
}

bool finite(Vec3 value) noexcept {
    return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
}

Vec3 matrix_row(const std::array<float, 16>& matrix, std::size_t row) noexcept {
    const auto offset = row * 4;
    return {matrix[offset], matrix[offset + 1], matrix[offset + 2]};
}

void set_matrix_row(std::array<float, 16>& matrix, std::size_t row, Vec3 value) noexcept {
    const auto offset = row * 4;
    matrix[offset] = value.x;
    matrix[offset + 1] = value.y;
    matrix[offset + 2] = value.z;
}

bool apply_direct_eye_pose(
    std::array<float, 16>& matrix,
    float head_yaw,
    float head_pitch,
    float signed_ipd) noexcept {
    const auto original_right = normalized(matrix_row(matrix, 0));
    const auto original_up = normalized(matrix_row(matrix, 1));
    const auto original_forward = normalized(matrix_row(matrix, 2));
    if (!original_right || !original_up || !original_forward) {
        return false;
    }

    const auto yaw_cosine = std::cos(head_yaw);
    const auto yaw_sine = std::sin(head_yaw);
    const auto pitch_cosine = std::cos(head_pitch);
    const auto pitch_sine = std::sin(head_pitch);
    const auto yaw_right = normalized(add(scale(*original_right, yaw_cosine), scale(*original_forward, yaw_sine)));
    const auto yaw_forward = normalized(add(scale(*original_forward, yaw_cosine), scale(*original_right, -yaw_sine)));
    if (!yaw_right || !yaw_forward) {
        return false;
    }
    const auto adjusted_forward = normalized(add(scale(*yaw_forward, pitch_cosine), scale(*original_up, pitch_sine)));
    const auto adjusted_up = normalized(add(scale(*original_up, pitch_cosine), scale(*yaw_forward, -pitch_sine)));
    if (!adjusted_forward || !adjusted_up) {
        return false;
    }

    const auto position = add(matrix_row(matrix, 3), scale(*yaw_right, signed_ipd));
    if (!finite(position)) {
        return false;
    }
    set_matrix_row(matrix, 0, *yaw_right);
    set_matrix_row(matrix, 1, *adjusted_up);
    set_matrix_row(matrix, 2, *adjusted_forward);
    set_matrix_row(matrix, 3, position);
    return true;
}

bool apply_openxr_eye_pose(
    std::array<float, 16>& matrix,
    const OpenXRStereoView& view,
    float fallback_signed_ipd,
    float world_units_per_meter,
    float ipd_multiplier,
    float head_translation_scale) noexcept {
    const auto original_right = normalized(matrix_row(matrix, 0));
    const auto original_up = normalized(matrix_row(matrix, 1));
    const auto original_forward = normalized(matrix_row(matrix, 2));
    if (!original_right || !original_up || !original_forward) {
        return false;
    }

    auto orientation = view.pose.orientation;
    const auto magnitude = std::sqrt(
        orientation.x * orientation.x + orientation.y * orientation.y +
        orientation.z * orientation.z + orientation.w * orientation.w);
    if (!std::isfinite(magnitude) || magnitude < 0.9f || magnitude > 1.1f) {
        return false;
    }
    const auto inverse_magnitude = 1.0f / magnitude;
    orientation.x *= inverse_magnitude;
    orientation.y *= inverse_magnitude;
    orientation.z *= inverse_magnitude;
    orientation.w *= inverse_magnitude;

    const auto rotate = [&orientation](Vec3 value) {
        const Vec3 q{orientation.x, orientation.y, orientation.z};
        const auto cross = [](Vec3 left, Vec3 right) {
            return Vec3{
                left.y * right.z - left.z * right.y,
                left.z * right.x - left.x * right.z,
                left.x * right.y - left.y * right.x,
            };
        };
        const auto first = cross(q, value);
        const auto second = cross(q, first);
        return add(
            value,
            scale(add(scale(first, orientation.w), second), 2.0f));
    };
    const auto map_openxr_axis = [&](Vec3 value) {
        return add(
            add(
                scale(*original_right, value.x),
                scale(*original_up, value.y)),
            scale(*original_forward, -value.z));
    };

    const auto adjusted_right =
        normalized(map_openxr_axis(rotate(Vec3{1.0f, 0.0f, 0.0f})));
    const auto adjusted_up =
        normalized(map_openxr_axis(rotate(Vec3{0.0f, 1.0f, 0.0f})));
    const auto adjusted_forward =
        normalized(map_openxr_axis(rotate(Vec3{0.0f, 0.0f, -1.0f})));
    if (!adjusted_right || !adjusted_up || !adjusted_forward) {
        return false;
    }

    Vec3 eye_translation{};
    if ((view.state_flags & XR_VIEW_STATE_POSITION_VALID_BIT) != 0) {
        const auto& head = view.head_position;
        const auto& eye = view.eye_offset;
        if (!std::isfinite(head.x) || !std::isfinite(head.y) ||
            !std::isfinite(head.z) || !std::isfinite(eye.x) ||
            !std::isfinite(eye.y) || !std::isfinite(eye.z) ||
            std::abs(head.x) > 5.0f || std::abs(head.y) > 5.0f ||
            std::abs(head.z) > 5.0f || std::abs(eye.x) > 0.2f ||
            std::abs(eye.y) > 0.2f || std::abs(eye.z) > 0.2f) {
            return false;
        }
        const auto scaled_head = Vec3{
            head.x * world_units_per_meter * head_translation_scale,
            head.y * world_units_per_meter * head_translation_scale,
            head.z * world_units_per_meter * head_translation_scale,
        };
        const auto scaled_eye = Vec3{
            eye.x * world_units_per_meter * ipd_multiplier,
            eye.y * world_units_per_meter * ipd_multiplier,
            eye.z * world_units_per_meter * ipd_multiplier,
        };
        eye_translation =
            add(map_openxr_axis(scaled_head), map_openxr_axis(scaled_eye));
    } else {
        eye_translation = scale(*adjusted_right, fallback_signed_ipd);
    }
    const auto position = add(matrix_row(matrix, 3), eye_translation);
    if (!finite(position)) {
        return false;
    }

    set_matrix_row(matrix, 0, *adjusted_right);
    set_matrix_row(matrix, 1, *adjusted_up);
    set_matrix_row(matrix, 2, *adjusted_forward);
    set_matrix_row(matrix, 3, position);
    return true;
}

bool nearly_equal(float left, float right) noexcept;
bool vector_near(float x, float y, float z, float target_x, float target_y, float target_z) noexcept;

bool source_transform_matches_camera(const std::array<float, 16>& matrix, const CameraSnapshot& snapshot) noexcept {
    for (const auto value : matrix) {
        if (!std::isfinite(value) || std::abs(value) > 100000.0f) {
            return false;
        }
    }
    const auto right_length = std::sqrt(matrix[0] * matrix[0] + matrix[1] * matrix[1] + matrix[2] * matrix[2]);
    const auto up_length = std::sqrt(matrix[4] * matrix[4] + matrix[5] * matrix[5] + matrix[6] * matrix[6]);
    const auto forward_length = std::sqrt(matrix[8] * matrix[8] + matrix[9] * matrix[9] + matrix[10] * matrix[10]);
    const auto forward_alignment = matrix[8] * snapshot.at_x + matrix[9] * snapshot.at_y + matrix[10] * snapshot.at_z;
    return nearly_equal(matrix[15], 1.0f) && nearly_equal(matrix[3], 0.0f) &&
        nearly_equal(matrix[7], 0.0f) && nearly_equal(matrix[11], 0.0f) &&
        right_length >= 0.5f && right_length <= 2.0f && up_length >= 0.5f && up_length <= 2.0f &&
        forward_length >= 0.5f && forward_length <= 2.0f &&
        std::abs(forward_alignment / forward_length) >= 0.85f &&
        vector_near(matrix[12], matrix[13], matrix[14],
            snapshot.position_x, snapshot.position_y, snapshot.position_z);
}

bool read_camera_snapshot(std::uintptr_t camera_system, CameraSnapshot& snapshot) noexcept {
    constexpr std::uintptr_t kCamera3DOffset = 0x1350;
    constexpr std::uintptr_t kRendererSourceTransformOffset = 0x4E0;
    std::uintptr_t parent{};
    const auto camera = camera_system + kCamera3DOffset;
    if (camera_system == 0 || !guarded_read(camera, parent) || parent != camera_system ||
        !guarded_read(camera + 0x14, snapshot.position_x) ||
        !guarded_read(camera + 0x18, snapshot.position_y) ||
        !guarded_read(camera + 0x1C, snapshot.position_z) ||
        !guarded_read(camera + 0x2C, snapshot.at_x) ||
        !guarded_read(camera + 0x30, snapshot.at_y) ||
        !guarded_read(camera + 0x34, snapshot.at_z)) {
        return false;
    }
    snapshot.has_source_transform = guarded_read(camera_system + kRendererSourceTransformOffset, snapshot.source_transform) &&
        source_transform_matches_camera(snapshot.source_transform, snapshot);
    return true;
}

bool nearly_equal(float left, float right) noexcept {
    return std::isfinite(left) && std::isfinite(right) &&
        std::abs(left - right) <= 0.001f * (1.0f + std::max(std::abs(left), std::abs(right)));
}

bool vector_near(float x, float y, float z, float target_x, float target_y, float target_z) noexcept {
    const auto scale = 0.04f * (1.0f + std::max({std::abs(target_x), std::abs(target_y), std::abs(target_z)}));
    const auto dx = x - target_x;
    const auto dy = y - target_y;
    const auto dz = z - target_z;
    return std::isfinite(dx) && std::isfinite(dy) && std::isfinite(dz) && dx * dx + dy * dy + dz * dz <= scale * scale;
}

bool matrix_near(const std::array<float, 16>& left, const std::array<float, 16>& right) noexcept {
    for (std::size_t index = 0; index < left.size(); ++index) {
        if (!nearly_equal(left[index], right[index])) {
            return false;
        }
    }
    return true;
}

std::array<float, 16> transpose_matrix(const std::array<float, 16>& matrix) noexcept {
    std::array<float, 16> transposed{};
    for (std::size_t row = 0; row < 4; ++row) {
        for (std::size_t column = 0; column < 4; ++column) {
            transposed[row * 4 + column] = matrix[column * 4 + row];
        }
    }
    return transposed;
}

std::array<float, 16> inverse_rigid_row_matrix(const std::array<float, 16>& matrix) noexcept {
    std::array<float, 16> inverse{};
    inverse[0] = matrix[0];
    inverse[1] = matrix[4];
    inverse[2] = matrix[8];
    inverse[4] = matrix[1];
    inverse[5] = matrix[5];
    inverse[6] = matrix[9];
    inverse[8] = matrix[2];
    inverse[9] = matrix[6];
    inverse[10] = matrix[10];
    // With row-vector transforms, translation multiplies the inverse basis
    // by columns. The previous row selection was transposed and prevented an
    // otherwise exact direct/view pair from validating.
    inverse[12] = -(matrix[12] * matrix[0] + matrix[13] * matrix[1] + matrix[14] * matrix[2]);
    inverse[13] = -(matrix[12] * matrix[4] + matrix[13] * matrix[5] + matrix[14] * matrix[6]);
    inverse[14] = -(matrix[12] * matrix[8] + matrix[13] * matrix[9] + matrix[14] * matrix[10]);
    inverse[15] = 1.0f;
    return inverse;
}

std::array<float, 16> multiply_column_matrices(
    const std::array<float, 16>& left,
    const std::array<float, 16>& right) noexcept {
    std::array<float, 16> result{};
    for (std::size_t column{}; column < 4; ++column) {
        for (std::size_t row{}; row < 4; ++row) {
            for (std::size_t index{}; index < 4; ++index) {
                result[column * 4 + row] +=
                    left[index * 4 + row] * right[column * 4 + index];
            }
        }
    }
    return result;
}

bool inverse_column_matrix(
    const std::array<float, 16>& matrix,
    std::array<float, 16>& inverse) noexcept {
    double augmented[4][8]{};
    for (std::size_t row{}; row < 4; ++row) {
        for (std::size_t column{}; column < 4; ++column) {
            augmented[row][column] = matrix[column * 4 + row];
        }
        augmented[row][4 + row] = 1.0;
    }

    for (std::size_t column{}; column < 4; ++column) {
        std::size_t pivot = column;
        for (std::size_t row = column + 1; row < 4; ++row) {
            if (std::abs(augmented[row][column]) >
                std::abs(augmented[pivot][column])) {
                pivot = row;
            }
        }
        if (!std::isfinite(augmented[pivot][column]) ||
            std::abs(augmented[pivot][column]) < 1.0e-10) {
            return false;
        }
        if (pivot != column) {
            for (std::size_t index{}; index < 8; ++index) {
                std::swap(augmented[pivot][index], augmented[column][index]);
            }
        }

        const auto divisor = augmented[column][column];
        for (auto& value : augmented[column]) {
            value /= divisor;
        }
        for (std::size_t row{}; row < 4; ++row) {
            if (row == column) {
                continue;
            }
            const auto factor = augmented[row][column];
            for (std::size_t index{}; index < 8; ++index) {
                augmented[row][index] -= factor * augmented[column][index];
            }
        }
    }

    for (std::size_t row{}; row < 4; ++row) {
        for (std::size_t column{}; column < 4; ++column) {
            const auto value = augmented[row][4 + column];
            if (!std::isfinite(value) ||
                std::abs(value) > std::numeric_limits<float>::max()) {
                return false;
            }
            inverse[column * 4 + row] = static_cast<float>(value);
        }
    }
    return true;
}

template <typename T, std::size_t Size>
T block_read(
    const std::array<std::byte, Size>& block,
    std::size_t offset) noexcept {
    T value{};
    std::memcpy(&value, block.data() + offset, sizeof(value));
    return value;
}

template <typename T, std::size_t Size>
void block_write(
    std::array<std::byte, Size>& block,
    std::size_t offset,
    const T& value) noexcept {
    std::memcpy(block.data() + offset, &value, sizeof(value));
}

bool rigid_row_matrix(const std::array<float, 16>& matrix) noexcept {
    if (!nearly_equal(matrix[3], 0.0f) || !nearly_equal(matrix[7], 0.0f) ||
        !nearly_equal(matrix[11], 0.0f) || !nearly_equal(matrix[15], 1.0f)) {
        return false;
    }

    const auto right = matrix_row(matrix, 0);
    const auto up = matrix_row(matrix, 1);
    const auto forward = matrix_row(matrix, 2);
    const auto right_length = length(right);
    const auto up_length = length(up);
    const auto forward_length = length(forward);
    if (!std::isfinite(right_length) || !std::isfinite(up_length) || !std::isfinite(forward_length) ||
        std::abs(right_length - 1.0f) > 0.02f || std::abs(up_length - 1.0f) > 0.02f ||
        std::abs(forward_length - 1.0f) > 0.02f) {
        return false;
    }

    const auto dot = [](Vec3 left, Vec3 right) noexcept {
        return left.x * right.x + left.y * right.y + left.z * right.z;
    };
    return std::abs(dot(right, up)) < 0.02f && std::abs(dot(right, forward)) < 0.02f &&
        std::abs(dot(up, forward)) < 0.02f;
}

bool perspective_projection_matrix(const std::array<float, 16>& matrix) noexcept {
    for (const auto value : matrix) {
        if (!std::isfinite(value) || std::abs(value) > 100000.0f) {
            return false;
        }
    }
    return std::abs(matrix[15]) < 0.001f && std::abs(std::abs(matrix[11]) - 1.0f) < 0.02f &&
        // Detroit's narrow-FOV menu/cinematic cameras legitimately exceed
        // 5.0 on the vertical projection scale.
        std::abs(matrix[0]) >= 0.25f && std::abs(matrix[0]) <= 16.0f &&
        std::abs(matrix[5]) >= 0.25f && std::abs(matrix[5]) <= 16.0f;
}

bool apply_openxr_fov(
    std::array<float, 16>& projection,
    const XrFovf& fov) noexcept {
    const auto left = std::tan(fov.angleLeft);
    const auto right = std::tan(fov.angleRight);
    const auto down = std::tan(fov.angleDown);
    const auto up = std::tan(fov.angleUp);
    const auto width = right - left;
    const auto height = up - down;
    if (!std::isfinite(left) || !std::isfinite(right) ||
        !std::isfinite(down) || !std::isfinite(up) ||
        width < 0.1f || height < 0.1f) {
        return false;
    }

    projection[0] = 2.0f / width;
    projection[5] = 2.0f / height;
    projection[8] = (right + left) / width;
    projection[9] = (up + down) / height;
    return perspective_projection_matrix(projection);
}

bool desktop_world_extent(VkExtent2D extent) noexcept {
    if (extent.width < 960 || extent.height < 540) {
        return false;
    }
    const auto aspect = static_cast<float>(extent.width) / static_cast<float>(extent.height);
    // This rejects Detroit's square shadow atlases while permitting normal
    // 16:9/21:9 world targets and dynamic-resolution variants.
    return aspect >= 1.2f && aspect <= 2.5f;
}

constexpr bool retail_camera_binding(
    VkPipelineBindPoint bind_point,
    uint32_t set_index,
    uint32_t binding) noexcept {
    if (bind_point == VK_PIPELINE_BIND_POINT_GRAPHICS) {
        return std::ranges::any_of(
            kRetailGraphicsCameraSlots,
            [set_index, binding](const CameraBindingSlot& slot) {
                return set_index == slot.set && binding == slot.binding;
            });
    }
    return bind_point == VK_PIPELINE_BIND_POINT_COMPUTE &&
        set_index == kRetailComputeCameraSet &&
        binding == kRetailComputeCameraBinding;
}

static_assert(retail_camera_binding(
    VK_PIPELINE_BIND_POINT_GRAPHICS, 0, 54));
static_assert(!retail_camera_binding(
    VK_PIPELINE_BIND_POINT_GRAPHICS, 0, 53));
static_assert(!retail_camera_binding(
    VK_PIPELINE_BIND_POINT_GRAPHICS, 2, 53));

uint32_t classify_camera_transform(const std::array<float, 16>& matrix, const CameraSnapshot& camera) noexcept {
    for (const auto value : matrix) {
        if (!std::isfinite(value) || std::abs(value) > 100000.0f) {
            return 0;
        }
    }
    if (camera.has_source_transform) {
        if (matrix_near(matrix, camera.source_transform)) {
            return 1; // SourceDirect
        }
        const auto source_inverse = inverse_rigid_row_matrix(camera.source_transform);
        if (matrix_near(matrix, source_inverse)) {
            return 2; // SourceInverse
        }
        if (matrix_near(matrix, transpose_matrix(camera.source_transform))) {
            return 3; // SourceDirectTransposed
        }
        if (matrix_near(matrix, transpose_matrix(source_inverse))) {
            return 4; // SourceInverseTransposed
        }
    }

    if (!nearly_equal(matrix[15], 1.0f) || !nearly_equal(matrix[3], 0.0f) ||
        !nearly_equal(matrix[7], 0.0f) || !nearly_equal(matrix[11], 0.0f)) {
        return 0;
    }

    const std::array<std::array<float, 3>, 6> axes{{
        {{matrix[0], matrix[1], matrix[2]}},
        {{matrix[4], matrix[5], matrix[6]}},
        {{matrix[8], matrix[9], matrix[10]}},
        {{matrix[0], matrix[4], matrix[8]}},
        {{matrix[1], matrix[5], matrix[9]}},
        {{matrix[2], matrix[6], matrix[10]}},
    }};
    bool direction_match{};
    for (const auto& axis : axes) {
        const auto length = std::sqrt(axis[0] * axis[0] + axis[1] * axis[1] + axis[2] * axis[2]);
        if (!std::isfinite(length) || length < 0.5f || length > 2.0f) {
            continue;
        }
        const auto alignment = std::abs((axis[0] * camera.at_x + axis[1] * camera.at_y + axis[2] * camera.at_z) / length);
        if (std::isfinite(alignment) && alignment >= 0.85f) {
            direction_match = true;
            break;
        }
    }
    if (!direction_match) {
        return 0;
    }

    if (vector_near(matrix[12], matrix[13], matrix[14], camera.position_x, camera.position_y, camera.position_z)) {
        return 5; // FallbackColumnDirect
    }
    const auto inverse_x = -(matrix[0] * matrix[12] + matrix[1] * matrix[13] + matrix[2] * matrix[14]);
    const auto inverse_y = -(matrix[4] * matrix[12] + matrix[5] * matrix[13] + matrix[6] * matrix[14]);
    const auto inverse_z = -(matrix[8] * matrix[12] + matrix[9] * matrix[13] + matrix[10] * matrix[14]);
    return vector_near(inverse_x, inverse_y, inverse_z, camera.position_x, camera.position_y, camera.position_z)
        ? 6 // FallbackColumnInverse
        : 0;
}

uint32_t classify_renderer_snapshot_transform(
    const std::array<float, 16>& matrix,
    const RendererViewFingerprint& renderer_view) noexcept {
    for (const auto value : matrix) {
        if (!std::isfinite(value) || std::abs(value) > 100000.0f) {
            return 0;
        }
    }

    // Search raw matrices copied by the verified renderer snapshot path. The
    // catalog includes direct, inverse, projection, and pre-composed forms;
    // it deliberately does not accept merely camera-like data.
    const auto matrix_count = std::min<uint32_t>(
        renderer_view.matrix_count,
        static_cast<uint32_t>(kRendererSnapshotMatrixCount));
    for (uint32_t index{}; index < matrix_count; ++index) {
        const auto& snapshot_matrix = renderer_view.matrices[index];
        if (matrix_near(matrix, snapshot_matrix)) {
            return 7; // RendererSnapshotExact
        }
        if (matrix_near(matrix, transpose_matrix(snapshot_matrix))) {
            return 9; // RendererSnapshotExactTransposed
        }

        const bool affine = nearly_equal(snapshot_matrix[3], 0.0f) &&
            nearly_equal(snapshot_matrix[7], 0.0f) &&
            nearly_equal(snapshot_matrix[11], 0.0f) &&
            nearly_equal(snapshot_matrix[15], 1.0f);
        if (!affine) {
            continue;
        }
        const auto opposite_view = inverse_rigid_row_matrix(snapshot_matrix);
        if (matrix_near(matrix, opposite_view)) {
            return 8; // RendererSnapshotOpposite
        }
        if (matrix_near(matrix, transpose_matrix(opposite_view))) {
            return 10; // RendererSnapshotOppositeTransposed
        }
    }
    return 0;
}

std::optional<std::pair<uint32_t, uint32_t>> find_renderer_snapshot_matrix(
    const void* data,
    std::size_t size,
    const RendererViewFingerprint& renderer_view) noexcept {
    constexpr std::size_t kMatrixBytes = sizeof(float) * 16;
    if (data == nullptr || size < kMatrixBytes) {
        return std::nullopt;
    }

    const auto address = reinterpret_cast<std::uintptr_t>(data);
    for (std::size_t offset{}; offset + kMatrixBytes <= size; offset += sizeof(float)) {
        std::array<float, 16> matrix{};
        if (!guarded_read(address + offset, matrix)) {
            return std::nullopt;
        }
        const auto kind = classify_renderer_snapshot_transform(matrix, renderer_view);
        if (kind != 0) {
            return std::pair{static_cast<uint32_t>(offset), kind};
        }
    }
    return std::nullopt;
}

const char* transform_kind_name(uint32_t kind) noexcept {
    switch (kind) {
    case 1: return "source_direct";
    case 2: return "source_inverse";
    case 3: return "source_direct_transposed";
    case 4: return "source_inverse_transposed";
    case 5: return "fallback_direct";
    case 6: return "fallback_inverse";
    case 7: return "renderer_snapshot_exact";
    case 8: return "renderer_snapshot_opposite";
    case 9: return "renderer_snapshot_exact_transposed";
    case 10: return "renderer_snapshot_opposite_transposed";
    default: return "none";
    }
}

} // namespace

std::size_t VulkanCameraBindingProbe::CandidateKeyHash::operator()(const CandidateKey& key) const noexcept {
    auto seed = hash_combine(0, handle_value(key.command_buffer));
    seed = hash_combine(seed, static_cast<std::uintptr_t>(key.command_generation));
    seed = hash_combine(seed, handle_value(key.render_pass));
    seed = hash_combine(seed, handle_value(key.framebuffer));
    seed = hash_combine(seed, handle_value(key.pipeline));
    seed = hash_combine(seed, handle_value(key.descriptor_set));
    seed = hash_combine(seed, handle_value(key.buffer));
    seed = hash_combine(seed, static_cast<std::uintptr_t>(key.offset));
    seed = hash_combine(seed, static_cast<std::uintptr_t>(key.range));
    seed = hash_combine(seed, key.set_index);
    seed = hash_combine(seed, key.binding);
    return hash_combine(seed, key.array_element);
}

std::size_t VulkanCameraBindingProbe::CommandRefHash::operator()(const CommandRef& command) const noexcept {
    return hash_combine(
        handle_value(command.command_buffer),
        static_cast<std::uintptr_t>(command.generation));
}

std::size_t VulkanCameraBindingProbe::TransformMatchKeyHash::operator()(const TransformMatchKey& key) const noexcept {
    auto seed = hash_combine(0, handle_value(key.buffer));
    seed = hash_combine(seed, static_cast<std::uintptr_t>(key.buffer_offset));
    return hash_combine(seed, key.kind);
}

std::size_t VulkanCameraBindingProbe::CameraBlockKeyHash::operator()(const CameraBlockKey& key) const noexcept {
    return hash_combine(handle_value(key.buffer), static_cast<std::uintptr_t>(key.offset));
}

std::size_t VulkanCameraBindingProbe::CopyRouteHash::operator()(const CopyRoute& route) const noexcept {
    auto seed = hash_combine(0, handle_value(route.source));
    seed = hash_combine(seed, handle_value(route.destination));
    seed = hash_combine(seed, static_cast<std::uintptr_t>(route.source_offset));
    seed = hash_combine(seed, static_cast<std::uintptr_t>(route.destination_offset));
    return hash_combine(seed, static_cast<std::uintptr_t>(route.size));
}

bool VulkanCameraBindingProbe::uniform_descriptor_type(VkDescriptorType type) noexcept {
    return type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER || type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
}

bool VulkanCameraBindingProbe::dynamic_buffer_descriptor_type(
    VkDescriptorType type) noexcept {
    return type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC ||
        type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC;
}

bool VulkanCameraBindingProbe::tracked_buffer_descriptor_type(
    VkDescriptorType type) noexcept {
    return uniform_descriptor_type(type) ||
        type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER ||
        type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC;
}

uint64_t VulkanCameraBindingProbe::dynamic_offset_key(uint32_t binding, uint32_t array_element) noexcept {
    return (static_cast<uint64_t>(binding) << 32U) | array_element;
}

bool VulkanCameraBindingProbe::consume_draw_budget(std::atomic_uint32_t& budget) noexcept {
    auto remaining = budget.load(std::memory_order_relaxed);
    while (remaining != 0) {
        if (budget.compare_exchange_weak(remaining, remaining - 1, std::memory_order_relaxed)) {
            return true;
        }
    }
    return false;
}

bool VulkanCameraBindingProbe::span_contains(
    VkDeviceSize begin,
    VkDeviceSize size,
    VkDeviceSize offset,
    VkDeviceSize bytes) noexcept {
    return bytes <= size && offset >= begin && offset - begin <= size - bytes;
}

bool VulkanCameraBindingProbe::spans_overlap(
    VkDeviceSize left_offset,
    VkDeviceSize left_size,
    VkDeviceSize right_offset,
    VkDeviceSize right_size) noexcept {
    if (left_size == 0 || right_size == 0 ||
        left_offset > std::numeric_limits<VkDeviceSize>::max() - left_size ||
        right_offset > std::numeric_limits<VkDeviceSize>::max() - right_size) {
        return false;
    }
    const auto left_end = left_offset + left_size;
    const auto right_end = right_offset + right_size;
    return left_offset < right_end && right_offset < left_end;
}

std::size_t VulkanCameraBindingProbe::attribution_hash(
    const TransformMatchKey& match,
    const CandidateAttribution& attribution) noexcept {
    auto seed = TransformMatchKeyHash{}(match);
    seed = hash_combine(seed, CandidateKeyHash{}(attribution.candidate));
    return hash_combine(seed, attribution.route_depth);
}

VulkanCameraBindingProbe::CommandRef
VulkanCameraBindingProbe::current_command_ref_locked(
    VkCommandBuffer command_buffer) const noexcept {
    const auto state = m_command_states.find(command_buffer);
    if (state == m_command_states.end() || state->second.generation == 0) {
        return {};
    }
    return CommandRef{command_buffer, state->second.generation};
}

bool VulkanCameraBindingProbe::command_generation_live_locked(
    const CandidateKey& key) const noexcept {
    const auto state = m_command_states.find(key.command_buffer);
    return state != m_command_states.end() &&
        state->second.generation != 0 &&
        state->second.generation == key.command_generation;
}

void VulkanCameraBindingProbe::invalidate_command_buffer_locked(
    VkCommandBuffer command_buffer) {
    if (command_buffer == VK_NULL_HANDLE) {
        return;
    }
    for (auto resource = m_private_spass_resources.begin();
         resource != m_private_spass_resources.end();) {
        if (resource->first.command_buffer != command_buffer) {
            ++resource;
            continue;
        }
        resource->second.candidate = {};
        resource->second.bind_point = VK_PIPELINE_BIND_POINT_MAX_ENUM;
        resource->second.source_set = VK_NULL_HANDLE;
        resource->second.source_generation = 0;
        resource->second.dynamic_offsets.clear();
        resource->second.camera_dynamic_offset = 0;
        resource->second.bound_slot = 0;
        resource->second.source_snapshot_valid = false;
        resource->second.camera_redirect_valid = false;
        m_retired_private_spass_resources.push_back(
            std::move(resource->second));
        resource = m_private_spass_resources.erase(resource);
    }
    std::erase_if(m_candidates, [command_buffer](const auto& entry) {
        return entry.first.command_buffer == command_buffer;
    });
    std::erase_if(m_frame_camera_candidates, [command_buffer](const auto& entry) {
        return entry.first.command_buffer == command_buffer;
    });
    std::erase_if(m_executed_commands, [command_buffer](auto& entry) {
        if (entry.first.command_buffer == command_buffer) {
            return true;
        }
        std::erase_if(entry.second, [command_buffer](const CommandRef& child) {
            return child.command_buffer == command_buffer;
        });
        return entry.second.empty();
    });
    m_recording_patched_graphics_commands.erase(command_buffer);
    m_recording_patched_compute_commands.erase(command_buffer);
    m_private_bound_cameras.erase(command_buffer);
    m_command_states.erase(command_buffer);
}

bool VulkanCameraBindingProbe::pipeline_layout_has_camera_slot_locked(
    VkPipelineLayout layout,
    VkPipelineBindPoint bind_point) const {
    const auto pipeline_layout = m_pipeline_layouts.find(layout);
    if (pipeline_layout == m_pipeline_layouts.end()) {
        return false;
    }
    const auto has_slot = [&](uint32_t set_index, uint32_t binding_index) {
        if (set_index >= pipeline_layout->second.set_layouts.size()) {
            return false;
        }
        const auto descriptor_layout = m_descriptor_layouts.find(
            pipeline_layout->second.set_layouts[set_index]);
        if (descriptor_layout == m_descriptor_layouts.end() ||
            !descriptor_layout->second.supported) {
            return false;
        }
        return std::ranges::any_of(
            descriptor_layout->second.bindings,
            [&](const VkDescriptorSetLayoutBinding& binding) {
                return binding.binding == binding_index &&
                    binding.descriptorCount == 1 &&
                    uniform_descriptor_type(binding.descriptorType);
            });
    };
    if (bind_point == VK_PIPELINE_BIND_POINT_COMPUTE) {
        return has_slot(
            kRetailComputeCameraSet, kRetailComputeCameraBinding);
    }
    if (bind_point != VK_PIPELINE_BIND_POINT_GRAPHICS) {
        return false;
    }
    return std::ranges::any_of(
        kRetailGraphicsCameraSlots,
        [&](const CameraBindingSlot& slot) {
            return has_slot(slot.set, slot.binding);
        });
}

void VulkanCameraBindingProbe::refresh_traced_upload_sources_locked() {
    // Copies often happen before Detroit binds the destination UBO for its
    // first draw. Once a destination becomes an exact candidate, walk the
    // already-recorded copy graph backwards so later map/unmap scans include
    // its staging sources as well.
    m_copy_routes_to_candidates = 0;
    for (const auto& route : m_copy_routes) {
        if (copy_route_touches_candidate_locked(route)) {
            ++m_copy_routes_to_candidates;
        }
    }

    for (uint32_t depth = 0; depth < 4; ++depth) {
        bool changed{};
        for (const auto& route : m_copy_routes) {
            if (route.size == 0 ||
                (!copy_route_touches_candidate_locked(route) &&
                    !m_traced_upload_buffers.contains(route.destination))) {
                continue;
            }
            changed |= m_traced_upload_buffers.insert(route.source).second;
        }
        if (!changed) {
            break;
        }
    }
}

bool VulkanCameraBindingProbe::copy_route_touches_candidate_locked(const CopyRoute& route) const {
    if (route.size == 0) {
        return false;
    }
    for (const auto& [key, _] : m_candidates) {
        if (key.buffer == route.destination &&
            spans_overlap(route.destination_offset, route.size, key.offset, key.range)) {
            return true;
        }
    }
    return false;
}

std::optional<VulkanCameraBindingProbe::CandidateAttribution>
VulkanCameraBindingProbe::find_candidate_for_location_locked(
    VkBuffer buffer,
    VkDeviceSize offset,
    VkDeviceSize bytes) const {
    const CandidateKey* best{};
    const Candidate* best_candidate{};
    uint64_t best_area{};

    for (const auto& [key, candidate] : m_candidates) {
        if (key.buffer != buffer || !span_contains(key.offset, key.range, offset, bytes)) {
            continue;
        }
        const auto area = static_cast<uint64_t>(candidate.extent.width) * candidate.extent.height;
        if (best == nullptr || area > best_area || (area == best_area && candidate.uses > best_candidate->uses)) {
            best = &key;
            best_candidate = &candidate;
            best_area = area;
        }
    }

    if (best == nullptr) {
        return std::nullopt;
    }
    return CandidateAttribution{*best, 0, best_candidate->extent, best_candidate->uses};
}

std::optional<VulkanCameraBindingProbe::CandidateAttribution>
VulkanCameraBindingProbe::find_candidate_for_transform_locked(const TransformMatchKey& match) const {
    constexpr VkDeviceSize kMatrixBytes = sizeof(float) * 16;
    struct Node {
        VkBuffer buffer{};
        VkDeviceSize offset{};
        uint32_t depth{};
    };

    std::array<Node, 64> pending{};
    std::size_t head{};
    std::size_t tail{};
    pending[tail++] = Node{match.buffer, match.buffer_offset, 0};

    while (head < tail) {
        const auto current = pending[head++];
        if (auto attribution = find_candidate_for_location_locked(current.buffer, current.offset, kMatrixBytes)) {
            attribution->route_depth = current.depth;
            return attribution;
        }
        if (current.depth >= 4) {
            continue;
        }

        for (const auto& route : m_copy_routes) {
            if (route.source != current.buffer ||
                !span_contains(route.source_offset, route.size, current.offset, kMatrixBytes)) {
                continue;
            }
            const auto delta = current.offset - route.source_offset;
            if (route.destination_offset > std::numeric_limits<VkDeviceSize>::max() - delta) {
                continue;
            }
            const auto destination_offset = route.destination_offset + delta;
            if (tail >= pending.size()) {
                continue;
            }
            const auto duplicate = std::any_of(pending.begin(), pending.begin() + tail, [&](const Node& node) {
                return node.buffer == route.destination && node.offset == destination_offset;
            });
            if (!duplicate) {
                pending[tail++] = Node{route.destination, destination_offset, current.depth + 1};
            }
        }
    }
    return std::nullopt;
}

void VulkanCameraBindingProbe::configure(
    bool enabled,
    bool trace_uploads,
    bool diagnostic_tracing,
    bool synchronized_stereo,
    bool same_frame_stereo,
    float ipd_multiplier,
    float world_scale,
    float head_translation_scale,
    std::uintptr_t active_camera_system,
    OpenXRRuntime* openxr,
    bool require_renderer_snapshot_fingerprint,
    const std::optional<RendererViewFingerprint>& renderer_snapshot_fingerprint) {
    m_active_camera_system.store(active_camera_system, std::memory_order_release);
    m_openxr.store(openxr, std::memory_order_release);
    m_require_renderer_snapshot_fingerprint.store(require_renderer_snapshot_fingerprint, std::memory_order_release);
    update_renderer_snapshot_fingerprint(
        require_renderer_snapshot_fingerprint ? renderer_snapshot_fingerprint : std::nullopt);
    if (!enabled) {
        m_enabled.store(false, std::memory_order_release);
        m_trace_uploads.store(false, std::memory_order_release);
        m_diagnostic_tracing.store(false, std::memory_order_release);
        m_synchronized_stereo.store(false, std::memory_order_release);
        m_same_frame_stereo.store(false, std::memory_order_release);
        return;
    }

    const bool was_enabled = m_enabled.exchange(true, std::memory_order_acq_rel);
    m_trace_uploads.store(trace_uploads, std::memory_order_release);
    m_diagnostic_tracing.store(diagnostic_tracing, std::memory_order_release);
    m_synchronized_stereo.store(synchronized_stereo, std::memory_order_release);
    m_same_frame_stereo.store(same_frame_stereo, std::memory_order_release);
    m_same_frame_eye.store(0, std::memory_order_release);
    const auto multiplier = std::clamp(ipd_multiplier, 0.25f, 4.0f);
    const auto scale = std::clamp(world_scale, 0.05f, 10.0f);
    m_half_ipd_units.store(0.032f * multiplier * scale, std::memory_order_release);
    m_world_units_per_meter.store(scale, std::memory_order_release);
    m_ipd_multiplier.store(multiplier, std::memory_order_release);
    m_head_translation_scale.store(
        std::clamp(head_translation_scale, 0.0f, 4.0f),
        std::memory_order_release);
    if (!was_enabled) {
        // The first few hundred draws cover the menu and the first world pass
        // without leaving an observer in Detroit's steady-state hot path.
        m_draw_budget.store(diagnostic_tracing ? 768 : 0, std::memory_order_release);
        m_upload_scan_budget.store(diagnostic_tracing && trace_uploads ? 4096 : 0, std::memory_order_release);
        m_command_payload_scan_budget.store(diagnostic_tracing && trace_uploads ? 2048 : 0, std::memory_order_release);
        log::write(log::Level::Info,
            synchronized_stereo
                ? "Detroit Vulkan camera-binding probe is active: experimental sequential stereo can modify only capture-verified 4 KiB world-camera blocks"
                : "Detroit Vulkan camera-binding probe is active: observing final-pass uniform bindings only; no buffers or camera data are modified");
    }
    if (diagnostic_tracing && trace_uploads) {
        static std::atomic_bool upload_trace_logged{false};
        if (!upload_trace_logged.exchange(true)) {
            log::write(log::Level::Info,
                synchronized_stereo
                    ? "Detroit Vulkan camera-upload probe is active: scanning mapped uploads and validating the explicit sequential world-camera route"
                    : "Detroit Vulkan camera-upload probe is active: scanning mapped uploads plus exact renderer-view push/update payloads; no upload bytes are modified");
        }
    }
}

void VulkanCameraBindingProbe::on_allocate_command_buffers(
    VkCommandPool command_pool,
    uint32_t command_buffer_count,
    const VkCommandBuffer* command_buffers) {
    if (!m_enabled.load(std::memory_order_acquire) ||
        command_pool == VK_NULL_HANDLE || command_buffer_count == 0 ||
        command_buffers == nullptr) {
        return;
    }
    std::scoped_lock lock{m_mutex};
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

void VulkanCameraBindingProbe::on_free_command_buffers(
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

void VulkanCameraBindingProbe::on_reset_command_buffer(
    VkCommandBuffer command_buffer) {
    std::scoped_lock lock{m_mutex};
    invalidate_command_buffer_locked(command_buffer);
}

void VulkanCameraBindingProbe::on_reset_command_pool(
    VkCommandPool command_pool) {
    std::scoped_lock lock{m_mutex};
    const auto tracked = m_pool_command_buffers.find(command_pool);
    if (tracked == m_pool_command_buffers.end()) {
        return;
    }
    const auto command_buffers = tracked->second;
    for (const auto command_buffer : command_buffers) {
        invalidate_command_buffer_locked(command_buffer);
    }
}

void VulkanCameraBindingProbe::on_destroy_command_pool(
    VkCommandPool command_pool) {
    std::scoped_lock lock{m_mutex};
    const auto tracked = m_pool_command_buffers.find(command_pool);
    if (tracked == m_pool_command_buffers.end()) {
        return;
    }
    const auto command_buffers = tracked->second;
    for (const auto command_buffer : command_buffers) {
        invalidate_command_buffer_locked(command_buffer);
        m_command_buffer_pools.erase(command_buffer);
    }
    m_pool_command_buffers.erase(command_pool);
}

void VulkanCameraBindingProbe::on_begin_command_buffer(
    VkCommandBuffer command_buffer,
    const VkCommandBufferBeginInfo* begin_info) {
    if (!m_enabled.load(std::memory_order_acquire) || command_buffer == VK_NULL_HANDLE || begin_info == nullptr) {
        return;
    }

    std::scoped_lock lock{m_mutex};
    invalidate_command_buffer_locked(command_buffer);
    auto& state = m_command_states[command_buffer];
    state.generation = ++m_next_command_generation;
    state.begin_flags = begin_info->flags;
    if (state.generation == 0) {
        state.generation = ++m_next_command_generation;
    }
    const auto inheritance = begin_info->pInheritanceInfo;
    if ((begin_info->flags & VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT) == 0 ||
        inheritance == nullptr || inheritance->renderPass == VK_NULL_HANDLE ||
        inheritance->framebuffer == VK_NULL_HANDLE) {
        return;
    }

    state.render_pass = inheritance->renderPass;
    state.framebuffer = inheritance->framebuffer;
    if (const auto extent = m_framebuffer_extents.find(inheritance->framebuffer);
        extent != m_framebuffer_extents.end()) {
        state.extent = extent->second;
    }
}

void VulkanCameraBindingProbe::on_create_framebuffer(
    VkFramebuffer framebuffer,
    const VkFramebufferCreateInfo* create_info) {
    if (!m_enabled.load(std::memory_order_acquire) || framebuffer == VK_NULL_HANDLE || create_info == nullptr) {
        return;
    }
    std::scoped_lock lock{m_mutex};
    m_framebuffer_extents.insert_or_assign(framebuffer, VkExtent2D{create_info->width, create_info->height});
}

void VulkanCameraBindingProbe::on_destroy_framebuffer(VkFramebuffer framebuffer) {
    if (!m_enabled.load(std::memory_order_acquire) || framebuffer == VK_NULL_HANDLE) {
        return;
    }
    std::scoped_lock lock{m_mutex};
    m_framebuffer_extents.erase(framebuffer);
    std::erase_if(m_frame_camera_candidates, [framebuffer](const auto& entry) {
        return entry.first.framebuffer == framebuffer;
    });
}

void VulkanCameraBindingProbe::update_renderer_snapshot_fingerprint(
    const std::optional<RendererViewFingerprint>& fingerprint) noexcept {
    if (!fingerprint || fingerprint->sequence == 0) {
        m_renderer_snapshot_fingerprint_valid.store(false, std::memory_order_release);
        return;
    }

    const auto prior_sequence = m_renderer_snapshot_source_sequence.load(std::memory_order_acquire);
    if (m_renderer_snapshot_fingerprint_valid.load(std::memory_order_acquire) &&
        prior_sequence == fingerprint->sequence) {
        return;
    }

    // The renderer bridge is called from the render path while Vulkan can
    // inspect its fingerprint from another thread. Mark this publication
    // in-progress so readers never combine old and new matrix slots.
    m_renderer_snapshot_publish_sequence.fetch_add(1, std::memory_order_acq_rel);
    for (std::size_t index{}; index < fingerprint->view_matrix.size(); ++index) {
        m_renderer_snapshot_view_matrix[index].store(
            std::bit_cast<uint32_t>(fingerprint->view_matrix[index]), std::memory_order_relaxed);
    }
    const auto matrix_count = std::min<uint32_t>(
        fingerprint->matrix_count,
        static_cast<uint32_t>(kRendererSnapshotMatrixCount));
    for (uint32_t matrix_index{}; matrix_index < matrix_count; ++matrix_index) {
        m_renderer_snapshot_matrix_offsets[matrix_index].store(
            fingerprint->matrix_offsets[matrix_index], std::memory_order_relaxed);
        for (std::size_t element{}; element < fingerprint->matrices[matrix_index].size(); ++element) {
            m_renderer_snapshot_matrices[matrix_index][element].store(
                std::bit_cast<uint32_t>(fingerprint->matrices[matrix_index][element]), std::memory_order_relaxed);
        }
    }
    m_renderer_snapshot_matrix_count.store(matrix_count, std::memory_order_relaxed);
    m_renderer_snapshot_source_sequence.store(fingerprint->sequence, std::memory_order_relaxed);
    m_renderer_snapshot_representation.store(
        static_cast<uint32_t>(fingerprint->representation), std::memory_order_relaxed);
    m_renderer_snapshot_publish_sequence.fetch_add(1, std::memory_order_release);
    m_renderer_snapshot_fingerprint_valid.store(true, std::memory_order_release);
}

std::optional<RendererViewFingerprint> VulkanCameraBindingProbe::renderer_snapshot_fingerprint() const noexcept {
    if (!m_renderer_snapshot_fingerprint_valid.load(std::memory_order_acquire)) {
        return std::nullopt;
    }
    const auto before = m_renderer_snapshot_publish_sequence.load(std::memory_order_acquire);
    if (before == 0 || (before & 1U) != 0) {
        return std::nullopt;
    }

    RendererViewFingerprint fingerprint{};
    fingerprint.sequence = m_renderer_snapshot_source_sequence.load(std::memory_order_relaxed);
    for (std::size_t index{}; index < fingerprint.view_matrix.size(); ++index) {
        fingerprint.view_matrix[index] = std::bit_cast<float>(
            m_renderer_snapshot_view_matrix[index].load(std::memory_order_relaxed));
    }
    fingerprint.matrix_count = std::min<uint32_t>(
        m_renderer_snapshot_matrix_count.load(std::memory_order_relaxed),
        static_cast<uint32_t>(kRendererSnapshotMatrixCount));
    for (uint32_t matrix_index{}; matrix_index < fingerprint.matrix_count; ++matrix_index) {
        fingerprint.matrix_offsets[matrix_index] =
            m_renderer_snapshot_matrix_offsets[matrix_index].load(std::memory_order_relaxed);
        for (std::size_t element{}; element < fingerprint.matrices[matrix_index].size(); ++element) {
            fingerprint.matrices[matrix_index][element] = std::bit_cast<float>(
                m_renderer_snapshot_matrices[matrix_index][element].load(std::memory_order_relaxed));
        }
    }
    fingerprint.representation = static_cast<RendererViewRepresentation>(
        m_renderer_snapshot_representation.load(std::memory_order_relaxed));
    const auto after = m_renderer_snapshot_publish_sequence.load(std::memory_order_acquire);
    if (before != after || (after & 1U) != 0 ||
        fingerprint.sequence == 0) {
        return std::nullopt;
    }
    return fingerprint;
}

void VulkanCameraBindingProbe::on_update_descriptor_sets(
    VkDevice device,
    PFN_vkUpdateDescriptorSets update_descriptor_sets,
    uint32_t write_count,
    const VkWriteDescriptorSet* writes,
    uint32_t copy_count,
    const VkCopyDescriptorSet* copies) {
    if (!m_enabled.load(std::memory_order_acquire) ||
        ((write_count == 0 || writes == nullptr) &&
            (copy_count == 0 || copies == nullptr))) {
        return;
    }

    std::scoped_lock lock{m_mutex};
    ++m_descriptor_updates;
    for (uint32_t index = 0; index < write_count; ++index) {
        const auto& write = writes[index];
        if (write.dstSet == VK_NULL_HANDLE) {
            continue;
        }
        ++m_descriptor_generations[write.dstSet];
        auto& destination_set = m_descriptor_sets[write.dstSet];
        auto& initialized =
            destination_set.initialized_elements[write.dstBinding];
        for (uint32_t element{}; element < write.descriptorCount; ++element) {
            initialized.insert(write.dstArrayElement + element);
        }
        if (!tracked_buffer_descriptor_type(write.descriptorType) ||
            write.descriptorCount == 0 || write.pBufferInfo == nullptr) {
            continue;
        }

        auto& destination = destination_set.uniforms;
        destination.erase(
            std::remove_if(destination.begin(), destination.end(), [&](const UniformBinding& existing) {
                return existing.binding == write.dstBinding &&
                    existing.array_element >= write.dstArrayElement &&
                    existing.array_element < write.dstArrayElement + write.descriptorCount;
            }),
            destination.end());
        destination.reserve(destination.size() + write.descriptorCount);
        for (uint32_t element = 0; element < write.descriptorCount; ++element) {
            const auto& source = write.pBufferInfo[element];
            if (source.buffer == VK_NULL_HANDLE || source.range == 0) {
                continue;
            }
            destination.push_back(UniformBinding{
                source.buffer,
                source.offset,
                source.range,
                write.dstBinding,
                write.dstArrayElement + element,
                write.descriptorType,
                dynamic_buffer_descriptor_type(write.descriptorType),
            });
        }
    }
    for (uint32_t index{}; index < copy_count; ++index) {
        const auto& copy = copies[index];
        if (copy.dstSet == VK_NULL_HANDLE) {
            continue;
        }
        ++m_descriptor_generations[copy.dstSet];
        const auto source_set = m_descriptor_sets.find(copy.srcSet);
        if (source_set == m_descriptor_sets.end()) {
            continue;
        }
        const auto source_initialized =
            source_set->second.initialized_elements.find(copy.srcBinding);
        const auto source_initialized_elements =
            source_initialized !=
                source_set->second.initialized_elements.end()
            ? source_initialized->second
            : std::unordered_set<uint32_t>{};
        const auto source_uniforms = source_set->second.uniforms;
        auto& destination_set = m_descriptor_sets[copy.dstSet];
        auto& destination_initialized =
            destination_set.initialized_elements[copy.dstBinding];
        for (uint32_t element{}; element < copy.descriptorCount; ++element) {
            destination_initialized.erase(copy.dstArrayElement + element);
        }
        for (uint32_t element{}; element < copy.descriptorCount; ++element) {
            const auto source_element = copy.srcArrayElement + element;
            const auto destination_element = copy.dstArrayElement + element;
            if (source_initialized_elements.contains(source_element)) {
                destination_initialized.insert(destination_element);
            }
        }

        auto& destination_uniforms = destination_set.uniforms;
        destination_uniforms.erase(
            std::remove_if(
                destination_uniforms.begin(), destination_uniforms.end(),
                [&](const UniformBinding& existing) {
                    return existing.binding == copy.dstBinding &&
                        existing.array_element >= copy.dstArrayElement &&
                        existing.array_element <
                            copy.dstArrayElement + copy.descriptorCount;
                }),
            destination_uniforms.end());
        for (const auto& source_uniform : source_uniforms) {
            if (source_uniform.binding != copy.srcBinding ||
                source_uniform.array_element < copy.srcArrayElement ||
                source_uniform.array_element >=
                    copy.srcArrayElement + copy.descriptorCount) {
                continue;
            }
            auto cloned = source_uniform;
            cloned.binding = copy.dstBinding;
            cloned.array_element =
                copy.dstArrayElement +
                (source_uniform.array_element - copy.srcArrayElement);
            destination_uniforms.push_back(cloned);
        }
    }
    mirror_private_viewport_descriptor_updates_locked(
        device, update_descriptor_sets, write_count, writes,
        copy_count, copies);
    mirror_private_spass_descriptor_updates_locked(
        device, update_descriptor_sets, write_count, writes,
        copy_count, copies);
}

void VulkanCameraBindingProbe::on_create_descriptor_set_layout(
    VkDescriptorSetLayout layout,
    const VkDescriptorSetLayoutCreateInfo* create_info) {
    if (!m_enabled.load(std::memory_order_acquire) ||
        layout == VK_NULL_HANDLE || create_info == nullptr) {
        return;
    }

    DescriptorLayoutInfo info{};
    info.flags = create_info->flags;
    if (create_info->bindingCount != 0 &&
        create_info->pBindings != nullptr) {
        info.bindings.assign(
            create_info->pBindings,
            create_info->pBindings + create_info->bindingCount);
    }
    info.binding_flags.resize(info.bindings.size());
    const auto* next = reinterpret_cast<const VkBaseInStructure*>(
        create_info->pNext);
    while (next != nullptr) {
        if (next->sType ==
            VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO) {
            const auto* flags = reinterpret_cast<
                const VkDescriptorSetLayoutBindingFlagsCreateInfo*>(next);
            if (flags->bindingCount == info.binding_flags.size() &&
                flags->pBindingFlags != nullptr) {
                std::copy(
                    flags->pBindingFlags,
                    flags->pBindingFlags + flags->bindingCount,
                    info.binding_flags.begin());
            }
            break;
        }
        next = next->pNext;
    }
    info.supported =
        (info.flags &
            VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR) == 0;
    for (const auto flags : info.binding_flags) {
        if ((flags &
                VK_DESCRIPTOR_BINDING_VARIABLE_DESCRIPTOR_COUNT_BIT) != 0) {
            info.supported = false;
        }
    }
    info.fingerprint = descriptor_layout_fingerprint(
        *create_info, info.binding_flags);

    std::scoped_lock lock{m_mutex};
    m_descriptor_layouts.insert_or_assign(layout, std::move(info));
}

void VulkanCameraBindingProbe::on_destroy_descriptor_set_layout(
    VkDescriptorSetLayout layout) {
    std::scoped_lock lock{m_mutex};
    m_descriptor_layouts.erase(layout);
}

void VulkanCameraBindingProbe::on_create_pipeline_layout(
    VkPipelineLayout layout,
    const VkPipelineLayoutCreateInfo* create_info) {
    if (!m_enabled.load(std::memory_order_acquire) ||
        layout == VK_NULL_HANDLE || create_info == nullptr) {
        return;
    }
    PipelineLayoutInfo info{};
    if (create_info->setLayoutCount != 0 &&
        create_info->pSetLayouts != nullptr) {
        info.set_layouts.assign(
            create_info->pSetLayouts,
            create_info->pSetLayouts + create_info->setLayoutCount);
    }
    std::scoped_lock lock{m_mutex};
    std::vector<std::string> set_layout_fingerprints{};
    set_layout_fingerprints.reserve(info.set_layouts.size());
    for (const auto set_layout : info.set_layouts) {
        const auto tracked = m_descriptor_layouts.find(set_layout);
        set_layout_fingerprints.push_back(
            tracked != m_descriptor_layouts.end()
                ? tracked->second.fingerprint
                : std::string{"missing"});
    }
    info.fingerprint = pipeline_layout_fingerprint(
        *create_info, set_layout_fingerprints);
    m_pipeline_layouts.insert_or_assign(layout, std::move(info));
}

void VulkanCameraBindingProbe::on_destroy_pipeline_layout(
    VkPipelineLayout layout) {
    std::scoped_lock lock{m_mutex};
    m_pipeline_layouts.erase(layout);
}

void VulkanCameraBindingProbe::on_create_render_pass(
    VkRenderPass render_pass,
    const VkRenderPassCreateInfo* create_info) {
    if (!m_enabled.load(std::memory_order_acquire) ||
        render_pass == VK_NULL_HANDLE || create_info == nullptr) {
        return;
    }
    RenderPassInfo info{};
    info.fingerprint = render_pass_fingerprint(*create_info);
    info.subpass_count = create_info->subpassCount;
    std::scoped_lock lock{m_mutex};
    m_render_passes.insert_or_assign(render_pass, std::move(info));
}

void VulkanCameraBindingProbe::on_destroy_render_pass(
    VkRenderPass render_pass) {
    std::scoped_lock lock{m_mutex};
    m_render_passes.erase(render_pass);
}

void VulkanCameraBindingProbe::on_begin_render_pass(VkCommandBuffer command_buffer, const VkRenderPassBeginInfo* begin_info) {
    if (!m_enabled.load(std::memory_order_acquire) || command_buffer == VK_NULL_HANDLE || begin_info == nullptr ||
        begin_info->renderPass == VK_NULL_HANDLE || begin_info->framebuffer == VK_NULL_HANDLE) {
        return;
    }

    std::scoped_lock lock{m_mutex};
    auto& state = m_command_states[command_buffer];
    state.render_pass = begin_info->renderPass;
    state.framebuffer = begin_info->framebuffer;
    state.extent = begin_info->renderArea.extent;
    // Vulkan pipeline and descriptor-set bindings persist across render-pass
    // boundaries. Clearing them here silently drops the exact world binding
    // when Detroit binds it before vkCmdBeginRenderPass.
    capture_exact_camera_candidates_locked(command_buffer, state);
}

void VulkanCameraBindingProbe::on_bind_descriptor_sets(
    VkCommandBuffer command_buffer,
    VkPipelineBindPoint pipeline_bind_point,
    VkPipelineLayout layout,
    uint32_t first_set,
    uint32_t descriptor_set_count,
    const VkDescriptorSet* descriptor_sets,
    uint32_t dynamic_offset_count,
    const uint32_t* dynamic_offsets) {
    if (!m_enabled.load(std::memory_order_acquire) || command_buffer == VK_NULL_HANDLE || descriptor_set_count == 0 ||
        descriptor_sets == nullptr ||
        (pipeline_bind_point != VK_PIPELINE_BIND_POINT_GRAPHICS &&
            pipeline_bind_point != VK_PIPELINE_BIND_POINT_COMPUTE)) {
        return;
    }

    std::scoped_lock lock{m_mutex};
    auto& state = m_command_states[command_buffer];
    if (pipeline_bind_point == VK_PIPELINE_BIND_POINT_COMPUTE) {
        m_recording_patched_compute_commands.erase(command_buffer);
        state.compute_pipeline_layout = layout;
    } else {
        m_recording_patched_graphics_commands.erase(command_buffer);
        state.pipeline_layout = layout;
    }
    auto& bound_sets = pipeline_bind_point == VK_PIPELINE_BIND_POINT_COMPUTE
        ? state.compute_descriptor_sets
        : state.descriptor_sets;
    auto& bound_offsets = pipeline_bind_point == VK_PIPELINE_BIND_POINT_COMPUTE
        ? state.compute_dynamic_offsets
        : state.dynamic_offsets;
    for (uint32_t index = 0; index < descriptor_set_count; ++index) {
        const auto set_index = first_set + index;
        const auto descriptor_set = descriptor_sets[index];
        bound_sets[set_index] = descriptor_set;
        bound_offsets.erase(set_index);
    }

    struct DynamicDescriptorSlot {
        uint32_t set_index{};
        uint32_t binding{};
        uint32_t array_element{};
    };
    std::vector<DynamicDescriptorSlot> dynamic_slots{};
    const auto pipeline_layout = m_pipeline_layouts.find(layout);
    if (pipeline_layout != m_pipeline_layouts.end()) {
        for (uint32_t index = 0; index < descriptor_set_count; ++index) {
            const auto set_index = first_set + index;
            if (set_index >= pipeline_layout->second.set_layouts.size()) {
                dynamic_slots.clear();
                break;
            }
            const auto descriptor_layout = m_descriptor_layouts.find(
                pipeline_layout->second.set_layouts[set_index]);
            if (descriptor_layout == m_descriptor_layouts.end() ||
                !descriptor_layout->second.supported) {
                dynamic_slots.clear();
                break;
            }
            auto bindings = descriptor_layout->second.bindings;
            std::sort(
                bindings.begin(), bindings.end(),
                [](const VkDescriptorSetLayoutBinding& left,
                   const VkDescriptorSetLayoutBinding& right) {
                    return left.binding < right.binding;
                });
            for (const auto& binding : bindings) {
                if (!dynamic_buffer_descriptor_type(binding.descriptorType)) {
                    continue;
                }
                for (uint32_t element{}; element < binding.descriptorCount;
                     ++element) {
                    dynamic_slots.push_back(
                        DynamicDescriptorSlot{
                            set_index, binding.binding, element});
                }
            }
        }
    }
    if (!dynamic_slots.empty() && dynamic_offsets != nullptr &&
        dynamic_slots.size() == dynamic_offset_count) {
        for (uint32_t index = 0; index < dynamic_offset_count; ++index) {
            const auto& slot = dynamic_slots[index];
            bound_offsets[slot.set_index].insert_or_assign(
                dynamic_offset_key(slot.binding, slot.array_element),
                dynamic_offsets[index]);
        }
    }
    ++m_descriptor_binds;
    capture_exact_camera_candidates_locked(command_buffer, state);
}

void VulkanCameraBindingProbe::on_bind_pipeline(
    VkCommandBuffer command_buffer,
    VkPipelineBindPoint pipeline_bind_point,
    VkPipeline pipeline) {
    if (!m_enabled.load(std::memory_order_acquire) || command_buffer == VK_NULL_HANDLE || pipeline == VK_NULL_HANDLE) {
        return;
    }

    std::scoped_lock lock{m_mutex};
    auto& state = m_command_states[command_buffer];
    if (pipeline_bind_point == VK_PIPELINE_BIND_POINT_COMPUTE) {
        if (state.compute_pipeline != pipeline) {
            m_recording_patched_compute_commands.erase(command_buffer);
        }
        state.compute_pipeline = pipeline;
        if (m_world_compute_pipelines.contains(pipeline) &&
            !m_logged_world_compute_bind) {
            std::ostringstream stream;
            stream
                << "Detroit Vulkan bridge observed the verified deferred-compute camera pipeline bound"
                << " pipeline=0x" << std::hex << handle_value(pipeline)
                << " command_buffer=0x" << handle_value(command_buffer);
            log::write(log::Level::Info, stream.str());
            m_logged_world_compute_bind = true;
        }
        if (m_viewport_matrix_producer_pipelines.contains(pipeline) &&
            !m_logged_viewport_matrix_producer_bind) {
            std::ostringstream stream;
            stream
                << "Detroit Vulkan bridge observed the replay-verified viewport matrix producer bound"
                << " pipeline=0x" << std::hex << handle_value(pipeline)
                << " command_buffer=0x" << handle_value(command_buffer);
            log::write(log::Level::Info, stream.str());
            m_logged_viewport_matrix_producer_bind = true;
        }
    } else if (pipeline_bind_point == VK_PIPELINE_BIND_POINT_GRAPHICS) {
        if (state.pipeline != pipeline) {
            m_recording_patched_graphics_commands.erase(command_buffer);
        }
        state.pipeline = pipeline;
        if (m_world_graphics_pipelines.contains(pipeline)) {
            m_world_rendering_observed.store(
                true, std::memory_order_release);
            if (!m_logged_world_graphics_bind) {
                std::ostringstream stream;
                stream << "Detroit Vulkan bridge observed the verified world graphics pipeline bound"
                       << " pipeline=0x" << std::hex << handle_value(pipeline)
                       << " command_buffer=0x" << handle_value(command_buffer);
                log::write(log::Level::Info, stream.str());
                m_logged_world_graphics_bind = true;
            }
        }
    } else {
        return;
    }
    capture_exact_camera_candidates_locked(command_buffer, state);
}

bool VulkanCameraBindingProbe::prepare_verified_matrix_shader_create_info(
    const VkShaderModuleCreateInfo* original,
    VkShaderModuleCreateInfo& replacement) const {
    // September paired replay proves the ORIGINAL producer is one half of
    // the camera family: its viewport input and direct S_PASS must agree.
    // The old substitute transforms every perspective record (also shadows)
    // and invents previous-frame data. Do not reactivate that implementation.
    (void)original;
    (void)replacement;
    return false;

#if 0
    if (!m_enabled.load(std::memory_order_acquire) ||
        !m_synchronized_stereo.load(std::memory_order_acquire) ||
        m_same_frame_stereo.load(std::memory_order_acquire) ||
        original == nullptr || original->pCode == nullptr ||
        original->codeSize == 0) {
        return false;
    }
    const auto digest = sha256_hex(original->pCode, original->codeSize);
    if (!digest || *digest != kViewportMatrixProducerShaderSha256) {
        return false;
    }

    replacement = *original;
    replacement.codeSize =
        shaders::kVerifiedMatrixStereoSpirv.size() *
        sizeof(shaders::kVerifiedMatrixStereoSpirv[0]);
    replacement.pCode = shaders::kVerifiedMatrixStereoSpirv.data();
    return true;
#endif
}

void VulkanCameraBindingProbe::on_create_shader_module(
    VkShaderModule shader_module,
    const VkShaderModuleCreateInfo* create_info,
    bool verified_matrix_replacement) {
    if (!m_enabled.load(std::memory_order_acquire) ||
        shader_module == VK_NULL_HANDLE || create_info == nullptr ||
        create_info->pCode == nullptr || create_info->codeSize == 0) {
        return;
    }
    const auto digest = sha256_hex(create_info->pCode, create_info->codeSize);
    if (!digest) {
        return;
    }

    // Once per shader creation, never at draw/submit. Retain structural ABI
    // for the new private family route without widening the retired writer.
    const auto camera_contract = reflect_quantic_camera_contract(
        std::span{create_info->pCode, create_info->codeSize / sizeof(uint32_t)});

    std::scoped_lock lock{m_mutex};
    m_shader_digests.insert_or_assign(shader_module, *digest);
    m_shader_camera_contracts.insert_or_assign(shader_module, camera_contract);
    if (*digest == kWorldPositionShaderSha256) {
        m_world_position_shaders.insert(shader_module);
        if (!m_logged_world_position_shader) {
            log::write(
                log::Level::Info,
                "Detroit Vulkan bridge found the capture-verified world position shader; geometry camera selection is now shader-gated");
            m_logged_world_position_shader = true;
        }
    } else if (*digest == kWorldFragmentShaderSha256) {
        m_world_fragment_shaders.insert(shader_module);
        if (!m_logged_world_fragment_shader) {
            log::write(
                log::Level::Info,
                "Detroit Vulkan bridge found the capture-verified world material fragment shader");
            m_logged_world_fragment_shader = true;
        }
    } else if (*digest == kWorldComputeShaderSha256) {
        m_world_compute_shaders.insert(shader_module);
        if (!m_logged_world_compute_shader) {
            log::write(
                log::Level::Info,
                "Detroit Vulkan bridge found the capture-verified deferred camera compute shader");
            m_logged_world_compute_shader = true;
        }
    } else if (*digest == kViewportMatrixProducerShaderSha256) {
        m_viewport_matrix_producer_shaders.insert(shader_module);
        if (verified_matrix_replacement) {
            m_verified_matrix_replacement_shaders.insert(shader_module);
        }
        if (verified_matrix_replacement &&
            !m_logged_verified_matrix_shader_replacement) {
            log::write(
                log::Level::Info,
                "Detroit verified sequential mode substituted the exact normal matrix producer with its interface-compatible private-control variant");
            m_logged_verified_matrix_shader_replacement = true;
        }
        if (!verified_matrix_replacement &&
            m_synchronized_stereo.load(std::memory_order_relaxed) &&
            !m_same_frame_stereo.load(std::memory_order_relaxed) &&
            !m_logged_verified_matrix_shader_missing) {
            log::write(
                log::Level::Warning,
                "Detroit's exact normal matrix producer remained original; the private-control stereo path will stay inactive and preserve mono output");
            m_logged_verified_matrix_shader_missing = true;
        }
        if (!m_logged_viewport_matrix_producer_shader) {
            log::write(
                log::Level::Info,
                "Detroit Vulkan bridge found the replay-verified viewport-to-world matrix producer shader");
            m_logged_viewport_matrix_producer_shader = true;
        }
    }
}

void VulkanCameraBindingProbe::on_destroy_shader_module(
    VkShaderModule shader_module) {
    std::scoped_lock lock{m_mutex};
    m_world_position_shaders.erase(shader_module);
    m_world_fragment_shaders.erase(shader_module);
    m_world_compute_shaders.erase(shader_module);
    m_viewport_matrix_producer_shaders.erase(shader_module);
    m_verified_matrix_replacement_shaders.erase(shader_module);
    m_shader_digests.erase(shader_module);
    m_shader_camera_contracts.erase(shader_module);
}

void VulkanCameraBindingProbe::on_create_graphics_pipelines(
    uint32_t create_info_count,
    const VkGraphicsPipelineCreateInfo* create_infos,
    const VkPipeline* pipelines) {
    if (!m_enabled.load(std::memory_order_acquire) ||
        create_info_count == 0 || create_infos == nullptr || pipelines == nullptr) {
        return;
    }
    std::scoped_lock lock{m_mutex};
    for (uint32_t index{}; index < create_info_count; ++index) {
        if (pipelines[index] == VK_NULL_HANDLE) {
            continue;
        }
        const auto& create_info = create_infos[index];
        PipelineFingerprintInfo fingerprint{};
        if (const auto layout = m_pipeline_layouts.find(create_info.layout);
            layout != m_pipeline_layouts.end()) {
            fingerprint.layout_fingerprint = layout->second.fingerprint;
        }
        if (const auto render_pass = m_render_passes.find(create_info.renderPass);
            render_pass != m_render_passes.end()) {
            fingerprint.render_pass_fingerprint =
                render_pass->second.fingerprint;
        }

        bool exact_vertex{};
        bool exact_fragment{};
        for (uint32_t stage{}; stage < create_info.stageCount; ++stage) {
            const auto& shader = create_info.pStages[stage];
            const auto digest = m_shader_digests.find(shader.module);
            fingerprint.stages.emplace_back(
                static_cast<VkShaderStageFlagBits>(shader.stage),
                digest != m_shader_digests.end()
                    ? digest->second
                    : std::string{});
            if (shader.stage == VK_SHADER_STAGE_VERTEX_BIT &&
                m_world_position_shaders.contains(shader.module)) {
                exact_vertex = true;
            } else if (shader.stage == VK_SHADER_STAGE_FRAGMENT_BIT &&
                m_world_fragment_shaders.contains(shader.module)) {
                exact_fragment = true;
            }
        }
        std::sort(
            fingerprint.stages.begin(), fingerprint.stages.end(),
            [](const auto& left, const auto& right) {
                return left.first < right.first;
            });
        for (uint32_t stage{}; stage < create_info.stageCount; ++stage) {
            const auto abi = m_shader_camera_contracts.find(create_info.pStages[stage].module);
            if (abi != m_shader_camera_contracts.end()) {
                fingerprint.camera_bindings.insert(fingerprint.camera_bindings.end(),
                    abi->second.bindings.begin(), abi->second.bindings.end());
            }
        }
        fingerprint.fingerprint = graphics_pipeline_fingerprint(
            create_info, m_shader_digests,
            fingerprint.layout_fingerprint,
            fingerprint.render_pass_fingerprint);

        const auto depth_state = create_info.pDepthStencilState;
        const auto depth_write_world = depth_state != nullptr &&
            depth_state->depthTestEnable == VK_TRUE &&
            depth_state->depthWriteEnable == VK_TRUE;
        bool blending_disabled = create_info.pColorBlendState != nullptr;
        if (const auto blend_state = create_info.pColorBlendState;
            blend_state != nullptr) {
            if (blend_state->attachmentCount != 0 &&
                blend_state->pAttachments == nullptr) {
                blending_disabled = false;
            } else {
                for (uint32_t attachment{};
                     attachment < blend_state->attachmentCount;
                     ++attachment) {
                    if (blend_state->pAttachments[attachment].blendEnable ==
                        VK_TRUE) {
                        blending_disabled = false;
                        break;
                    }
                }
            }
        }
        const auto render_pass = m_render_passes.find(create_info.renderPass);
        const auto valid_subpass = render_pass != m_render_passes.end() &&
            create_info.subpass < render_pass->second.subpass_count;
        // The retail set 0/binding 54 camera producer is a separate command
        // path from this capture-verified world-mesh pipeline. Requiring that
        // descriptor in the mesh layout prevents both world detection and the
        // independently verified producer from ever becoming active.
        fingerprint.replay_world_graphics =
            exact_vertex && exact_fragment && depth_write_world &&
            blending_disabled && valid_subpass;
        m_pipeline_fingerprints.insert_or_assign(
            pipelines[index], fingerprint);
        if (!fingerprint.replay_world_graphics) {
            continue;
        }

        m_world_graphics_pipelines.insert(pipelines[index]);
        if (!m_logged_world_graphics_pipeline) {
            std::ostringstream stream;
            stream
                << "Detroit Vulkan bridge created the capture-verified world graphics pipeline"
                << " pipeline=0x" << std::hex
                << handle_value(pipelines[index])
                << " fingerprint=" << fingerprint.fingerprint
                << " vertex=" << kWorldPositionShaderSha256
                << " fragment=" << kWorldFragmentShaderSha256;
            log::write(log::Level::Info, stream.str());
            m_logged_world_graphics_pipeline = true;
        }
    }
}

void VulkanCameraBindingProbe::on_create_compute_pipelines(
    uint32_t create_info_count,
    const VkComputePipelineCreateInfo* create_infos,
    const VkPipeline* pipelines) {
    if (!m_enabled.load(std::memory_order_acquire) ||
        create_info_count == 0 || create_infos == nullptr || pipelines == nullptr) {
        return;
    }
    std::scoped_lock lock{m_mutex};
    for (uint32_t index{}; index < create_info_count; ++index) {
        if (pipelines[index] == VK_NULL_HANDLE) {
            continue;
        }
        const auto& create_info = create_infos[index];
        PipelineFingerprintInfo fingerprint{};
        if (const auto layout = m_pipeline_layouts.find(create_info.layout);
            layout != m_pipeline_layouts.end()) {
            fingerprint.layout_fingerprint = layout->second.fingerprint;
        }
        if (const auto abi = m_shader_camera_contracts.find(create_info.stage.module);
            abi != m_shader_camera_contracts.end()) {
            fingerprint.camera_bindings = abi->second.bindings;
        }
        const auto digest = m_shader_digests.find(create_info.stage.module);
        fingerprint.stages.emplace_back(
            static_cast<VkShaderStageFlagBits>(create_info.stage.stage),
            digest != m_shader_digests.end()
                ? digest->second
                : std::string{});
        fingerprint.fingerprint = compute_pipeline_fingerprint(
            create_info, m_shader_digests,
            fingerprint.layout_fingerprint);
        const auto exact_compute_stage =
            create_info.stage.stage == VK_SHADER_STAGE_COMPUTE_BIT;
        const auto has_camera_slot = pipeline_layout_has_camera_slot_locked(
            create_info.layout, VK_PIPELINE_BIND_POINT_COMPUTE);
        fingerprint.replay_world_compute = exact_compute_stage &&
            has_camera_slot &&
            m_world_compute_shaders.contains(create_info.stage.module);
        fingerprint.replay_viewport_producer = exact_compute_stage &&
            m_viewport_matrix_producer_shaders.contains(
                create_info.stage.module);
        m_pipeline_fingerprints.insert_or_assign(
            pipelines[index], fingerprint);

        if (fingerprint.replay_world_compute) {
            m_world_compute_pipelines.insert(pipelines[index]);
        }
        if (fingerprint.replay_viewport_producer) {
            m_viewport_matrix_producer_pipelines.insert(pipelines[index]);
            if (m_verified_matrix_replacement_shaders.contains(
                    create_info.stage.module)) {
                m_verified_matrix_replacement_pipelines.insert(
                    pipelines[index]);
            }
            if (!m_logged_viewport_matrix_producer_pipeline) {
                std::ostringstream stream;
                stream
                    << "Detroit Vulkan bridge created the replay-verified viewport matrix producer pipeline"
                    << " pipeline=0x" << std::hex
                    << handle_value(pipelines[index])
                    << " fingerprint=" << fingerprint.fingerprint
                    << " guarded_replacement="
                    << m_verified_matrix_replacement_pipelines.contains(
                           pipelines[index]);
                log::write(log::Level::Info, stream.str());
                m_logged_viewport_matrix_producer_pipeline = true;
            }
        }
    }
}

void VulkanCameraBindingProbe::on_destroy_pipeline(VkPipeline pipeline) {
    std::scoped_lock lock{m_mutex};
    m_world_graphics_pipelines.erase(pipeline);
    m_world_compute_pipelines.erase(pipeline);
    m_viewport_matrix_producer_pipelines.erase(pipeline);
    m_verified_matrix_replacement_pipelines.erase(pipeline);
    m_pipeline_fingerprints.erase(pipeline);
}

bool VulkanCameraBindingProbe::prepare_recorded_camera_command(
    VkCommandBuffer command_buffer,
    VkPipelineBindPoint pipeline_bind_point) {
    if (!m_enabled.load(std::memory_order_acquire) ||
        !m_synchronized_stereo.load(std::memory_order_acquire) ||
        command_buffer == VK_NULL_HANDLE ||
        (pipeline_bind_point != VK_PIPELINE_BIND_POINT_GRAPHICS &&
            pipeline_bind_point != VK_PIPELINE_BIND_POINT_COMPUTE)) {
        return false;
    }

    uint64_t command_generation{};
    {
        std::scoped_lock lock{m_mutex};
        const auto command = m_command_states.find(command_buffer);
        if (command == m_command_states.end() ||
            command->second.generation == 0) {
            return false;
        }
        command_generation = command->second.generation;
        const auto pipeline =
            pipeline_bind_point == VK_PIPELINE_BIND_POINT_GRAPHICS
            ? command->second.pipeline
            : command->second.compute_pipeline;
        const auto verified =
            pipeline_bind_point == VK_PIPELINE_BIND_POINT_GRAPHICS
            ? m_world_graphics_pipelines.contains(pipeline)
            : m_world_compute_pipelines.contains(pipeline);
        if (!verified) {
            return false;
        }
        capture_exact_camera_candidates_locked(
            command_buffer, command->second, true);
    }

    // Locate the predicted OpenXR views before the driver records the draw.
    // Submit-time writes were observably too late for Detroit's recycled
    // secondary command buffers.
    const auto openxr = m_openxr.load(std::memory_order_acquire);
    if (openxr == nullptr) {
        return false;
    }

    std::scoped_lock lock{m_mutex};
    bool patched{};
    for (const auto& [key, candidate_info] : m_frame_camera_candidates) {
        if (key.command_buffer == command_buffer &&
            key.command_generation == command_generation &&
            candidate_info.bind_point == pipeline_bind_point) {
            patched =
                patch_verified_world_camera_block_locked(
                    key, candidate_info) ||
                patched;
        }
    }
    if (!patched) {
        return false;
    }

    auto& patched_commands =
        pipeline_bind_point == VK_PIPELINE_BIND_POINT_GRAPHICS
        ? m_recording_patched_graphics_commands
        : m_recording_patched_compute_commands;
    patched_commands.insert(command_buffer);
    if (!m_logged_recording_time_camera_patch) {
        log::write(
            log::Level::Info,
            "Detroit Vulkan sequential bridge patched the verified S_PASS camera before recording its world draw/dispatch");
        m_logged_recording_time_camera_patch = true;
    }
    return true;
}

std::optional<VulkanCameraBindingProbe::PrivateCameraPatch>
VulkanCameraBindingProbe::prepare_private_camera_patch_locked(
    VkCommandBuffer command_buffer,
    VkPipelineBindPoint pipeline_bind_point) {
    const auto command = m_command_states.find(command_buffer);
    if (command == m_command_states.end()) {
        return std::nullopt;
    }
    capture_exact_camera_candidates_locked(
        command_buffer, command->second, true);
    for (const auto& [key, candidate_info] : m_frame_camera_candidates) {
        if (key.command_buffer != command_buffer ||
            key.command_generation != command->second.generation ||
            candidate_info.bind_point != pipeline_bind_point) {
            continue;
        }
        const auto& state = command->second;
        const auto graphics =
            pipeline_bind_point == VK_PIPELINE_BIND_POINT_GRAPHICS;
        const auto active_pipeline =
            graphics ? state.pipeline : state.compute_pipeline;
        const auto& active_sets =
            graphics ? state.descriptor_sets : state.compute_descriptor_sets;
        const auto active_set = active_sets.find(key.set_index);
        if (key.pipeline != active_pipeline ||
            active_set == active_sets.end() ||
            active_set->second != key.descriptor_set ||
            (graphics &&
                (key.render_pass != state.render_pass ||
                    key.framebuffer != state.framebuffer))) {
            continue;
        }
        const auto descriptor = m_descriptor_sets.find(key.descriptor_set);
        if (descriptor == m_descriptor_sets.end()) {
            continue;
        }
        const UniformBinding* camera_binding{};
        for (const auto& uniform : descriptor->second.uniforms) {
            if (uniform.binding == key.binding &&
                uniform.array_element == key.array_element &&
                uniform.buffer == key.buffer &&
                uniform_descriptor_type(uniform.descriptor_type)) {
                camera_binding = &uniform;
                break;
            }
        }
        if (camera_binding == nullptr) {
            continue;
        }
        VkDeviceSize current_effective_offset = camera_binding->offset;
        if (camera_binding->dynamic) {
            const auto& bound_offsets = graphics
                ? state.dynamic_offsets
                : state.compute_dynamic_offsets;
            const auto offsets = bound_offsets.find(key.set_index);
            if (offsets == bound_offsets.end()) {
                continue;
            }
            const auto dynamic = offsets->second.find(dynamic_offset_key(
                key.binding, key.array_element));
            if (dynamic == offsets->second.end() ||
                current_effective_offset >
                    std::numeric_limits<VkDeviceSize>::max() -
                        dynamic->second) {
                continue;
            }
            current_effective_offset += dynamic->second;
        }
        // Frame candidates persist for the lifetime of a recorded command
        // buffer. Never pair an older camera block with the dynamic offset
        // currently bound for a later draw.
        if (current_effective_offset != key.offset) {
            continue;
        }
        PrivateCameraPatch patch{};
        if (patch_verified_world_camera_block_locked(
                key, candidate_info, &patch)) {
            patch.candidate = key;
            patch.candidate_info = candidate_info;
            return patch;
        }
    }
    return std::nullopt;
}

std::optional<VulkanCameraBindingProbe::PrivateCameraPatch>
VulkanCameraBindingProbe::prepare_private_viewport_patch_locked(
    VkCommandBuffer command_buffer) {
    const auto command = m_command_states.find(command_buffer);
    if (command == m_command_states.end() ||
        !m_viewport_matrix_producer_pipelines.contains(
            command->second.compute_pipeline) ||
        !m_verified_matrix_replacement_pipelines.contains(
            command->second.compute_pipeline) ||
        command->second.compute_pipeline_layout == VK_NULL_HANDLE) {
        return std::nullopt;
    }
    const auto reject = [this](const char* reason)
        -> std::optional<PrivateCameraPatch> {
        if (!m_logged_viewport_matrix_rejection) {
            std::ostringstream stream;
            stream
                << "Detroit viewport matrix producer redirect was rejected at "
                << reason << "; preserving the original descriptor";
            log::write(log::Level::Warning, stream.str());
            m_logged_viewport_matrix_rejection = true;
        }
        return std::nullopt;
    };

    const auto source_set_it =
        command->second.compute_descriptor_sets.find(kViewportProducerSet);
    if (source_set_it == command->second.compute_descriptor_sets.end()) {
        return std::nullopt;
    }
    const auto descriptors = m_descriptor_sets.find(source_set_it->second);
    if (descriptors == m_descriptor_sets.end()) {
        return std::nullopt;
    }

    // The retail gfxreconstruct trace proves this exact set-0 layout feeds the
    // viewport-to-world producer. Make that immutable GPU contract the camera
    // attribution guard instead of comparing its final perspective record to
    // CameraSystem, which Detroit stores in a separate table record.
    const auto pipeline_layout = m_pipeline_layouts.find(
        command->second.compute_pipeline_layout);
    if (pipeline_layout == m_pipeline_layouts.end() ||
        pipeline_layout->second.set_layouts.size() != 1) {
        return reject("pipeline-layout topology");
    }
    const auto descriptor_layout = m_descriptor_layouts.find(
        pipeline_layout->second.set_layouts[kViewportProducerSet]);
    if (descriptor_layout == m_descriptor_layouts.end() ||
        !descriptor_layout->second.supported ||
        descriptor_layout->second.bindings.size() != 7) {
        return reject("descriptor-layout topology");
    }
    constexpr std::array expected_layout{
        std::pair{24U, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC},
        std::pair{25U, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC},
        std::pair{26U, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC},
        std::pair{27U, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC},
        std::pair{kViewportProducerBinding,
                  VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC},
        std::pair{kViewportProducerOutputBinding,
                  VK_DESCRIPTOR_TYPE_STORAGE_BUFFER},
        std::pair{52U, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC},
    };
    auto actual_layout = descriptor_layout->second.bindings;
    PrivateCameraPatch patch{};
    std::sort(
        actual_layout.begin(), actual_layout.end(),
        [](const VkDescriptorSetLayoutBinding& left,
           const VkDescriptorSetLayoutBinding& right) {
            return left.binding < right.binding;
        });
    for (std::size_t index{}; index < expected_layout.size(); ++index) {
        if (actual_layout[index].binding != expected_layout[index].first ||
            actual_layout[index].descriptorType !=
                expected_layout[index].second ||
            actual_layout[index].descriptorCount != 1) {
            return reject("descriptor-layout signature");
        }
    }

    const UniformBinding* viewport_binding{};
    bool has_output{};
    constexpr std::array required_bindings{
        24U, 25U, 26U, 27U, kViewportProducerBinding,
        kViewportProducerOutputBinding, 52U};
    std::array<bool, required_bindings.size()> found_bindings{};
    std::vector<const UniformBinding*> dynamic_bindings{};
    for (const auto& binding : descriptors->second.uniforms) {
        for (std::size_t index{}; index < required_bindings.size(); ++index) {
            if (binding.binding == required_bindings[index] &&
                binding.array_element == 0) {
                found_bindings[index] = true;
            }
        }
        if (binding.binding == kViewportProducerBinding &&
            binding.array_element == 0 &&
            binding.descriptor_type ==
                VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC) {
            viewport_binding = &binding;
        }
        if (binding.binding == kViewportProducerOutputBinding &&
            binding.array_element == 0 &&
            (binding.descriptor_type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER ||
                binding.descriptor_type ==
                    VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC)) {
            has_output = true;
        }
        if (binding.dynamic) {
            dynamic_bindings.push_back(&binding);
        }
    }
    if (viewport_binding == nullptr || !has_output ||
        !std::ranges::all_of(found_bindings, [](bool found) { return found; }) ||
        viewport_binding->range !=
            kViewportBufferSize / kViewportPartitionCount) {
        return std::nullopt;
    }

    const auto offsets = command->second.compute_dynamic_offsets.find(
        kViewportProducerSet);
    if (offsets == command->second.compute_dynamic_offsets.end()) {
        return std::nullopt;
    }
    const auto viewport_dynamic = offsets->second.find(dynamic_offset_key(
        kViewportProducerBinding, viewport_binding->array_element));
    if (viewport_dynamic == offsets->second.end() ||
        viewport_binding->offset >
            std::numeric_limits<VkDeviceSize>::max() -
                viewport_dynamic->second) {
        return reject("viewport dynamic offset");
    }
    const auto effective_offset =
        viewport_binding->offset + viewport_dynamic->second;

    const auto buffer = m_buffers.find(viewport_binding->buffer);
    if (buffer == m_buffers.end() ||
        buffer->second.size != kViewportBufferSize ||
        effective_offset > buffer->second.size ||
        viewport_binding->range >
            buffer->second.size - effective_offset ||
        (buffer->second.usage & VK_BUFFER_USAGE_TRANSFER_SRC_BIT) == 0 ||
        buffer->second.memory == VK_NULL_HANDLE ||
        buffer->second.memory_offset >
            std::numeric_limits<VkDeviceSize>::max() - effective_offset ||
        effective_offset % viewport_binding->range != 0 ||
        effective_offset / viewport_binding->range >=
            kViewportPartitionCount) {
        return reject("source-buffer ownership");
    }

    std::sort(
        dynamic_bindings.begin(), dynamic_bindings.end(),
        [](const UniformBinding* left, const UniformBinding* right) {
            if (left->binding != right->binding) {
                return left->binding < right->binding;
            }
            return left->array_element < right->array_element;
        });
    patch.dynamic_offsets.reserve(dynamic_bindings.size());
    for (const auto* binding : dynamic_bindings) {
        const auto value = offsets->second.find(dynamic_offset_key(
            binding->binding, binding->array_element));
        if (value == offsets->second.end()) {
            return reject("ordered dynamic-offset reconstruction");
        }
        patch.dynamic_offsets.push_back(value->second);
    }

    patch.pipeline_layout = command->second.compute_pipeline_layout;
    patch.producer_pipeline = command->second.compute_pipeline;
    patch.source_set = source_set_it->second;
    patch.source_buffer = viewport_binding->buffer;
    patch.source_buffer_size = buffer->second.size;
    patch.descriptor_offset = viewport_binding->offset;
    patch.effective_offset = effective_offset;
    patch.range = viewport_binding->range;
    patch.set_index = kViewportProducerSet;
    patch.binding = kViewportProducerBinding;
    patch.eye = m_next_eye.load(std::memory_order_acquire) & 1U;
    patch.descriptor_type = viewport_binding->descriptor_type;
    return patch;
}

std::optional<VulkanCameraBindingProbe::GpuViewportPatchConstants>
VulkanCameraBindingProbe::make_gpu_viewport_patch_constants_locked(
    const PrivateCameraPatch& patch,
    uint32_t eye,
    const OpenXRStereoView& openxr_view) const {
    if (patch.set_index != kViewportProducerSet ||
        patch.binding != kViewportProducerBinding ||
        patch.range != kViewportBufferSize / kViewportPartitionCount ||
        patch.effective_offset % patch.range != 0 ||
        patch.effective_offset / patch.range >=
            kViewportPartitionCount ||
        patch.effective_offset % sizeof(uint32_t) != 0 ||
        patch.effective_offset / sizeof(uint32_t) >
            std::numeric_limits<uint32_t>::max()) {
        return std::nullopt;
    }

    stereo::EyePose eye_pose{
        .orientation = {
            openxr_view.pose.orientation.x,
            openxr_view.pose.orientation.y,
            openxr_view.pose.orientation.z,
            openxr_view.pose.orientation.w,
        },
        .head_position = {
            openxr_view.head_position.x,
            openxr_view.head_position.y,
            openxr_view.head_position.z,
        },
        .eye_offset = {
            openxr_view.eye_offset.x,
            openxr_view.eye_offset.y,
            openxr_view.eye_offset.z,
        },
        .fov = {
            openxr_view.fov.angleLeft,
            openxr_view.fov.angleRight,
            openxr_view.fov.angleDown,
            openxr_view.fov.angleUp,
        },
        .orientation_valid =
            (openxr_view.state_flags &
                XR_VIEW_STATE_ORIENTATION_VALID_BIT) != 0,
        .position_valid =
            (openxr_view.state_flags &
                XR_VIEW_STATE_POSITION_VALID_BIT) != 0,
    };
    stereo::PatchSettings settings{
        .world_units_per_meter =
            m_world_units_per_meter.load(std::memory_order_acquire),
        .ipd_multiplier =
            m_ipd_multiplier.load(std::memory_order_acquire),
        .head_translation_scale =
            m_head_translation_scale.load(std::memory_order_acquire),
        .apply_fov = true,
    };
    std::array<float, 16> local_pose{};
    std::array<float, 4> fov_scale_bias{};
    if (!stereo::build_eye_local_pose(
            eye_pose, settings, local_pose, fov_scale_bias)) {
        return std::nullopt;
    }

    GpuViewportPatchConstants constants{};
    constants.magic = kViewportPatchConstantsMagic;
    constants.record_word_offset = static_cast<uint32_t>(
        patch.effective_offset / sizeof(uint32_t));
    constants.apply_fov = 1;
    constants.eye = eye & 1U;
    constants.local_pose = local_pose;
    constants.fov_scale_bias = fov_scale_bias;
    return constants;
}

bool VulkanCameraBindingProbe::ensure_gpu_viewport_patch_resources_locked(
    VkDevice device,
    PFN_vkGetDeviceProcAddr get_device_proc_addr) {
    if (device == VK_NULL_HANDLE || get_device_proc_addr == nullptr) {
        return false;
    }
    if (m_gpu_viewport_patch.device != VK_NULL_HANDLE) {
        return m_gpu_viewport_patch.device == device &&
            m_gpu_viewport_patch.descriptor_set_layout != VK_NULL_HANDLE &&
            m_gpu_viewport_patch.pipeline_layout != VK_NULL_HANDLE &&
            m_gpu_viewport_patch.shader_module != VK_NULL_HANDLE &&
            m_gpu_viewport_patch.pipeline != VK_NULL_HANDLE;
    }

    const auto create_descriptor_set_layout =
        reinterpret_cast<PFN_vkCreateDescriptorSetLayout>(
            get_device_proc_addr(device, "vkCreateDescriptorSetLayout"));
    const auto destroy_descriptor_set_layout =
        reinterpret_cast<PFN_vkDestroyDescriptorSetLayout>(
            get_device_proc_addr(device, "vkDestroyDescriptorSetLayout"));
    const auto create_pipeline_layout =
        reinterpret_cast<PFN_vkCreatePipelineLayout>(
            get_device_proc_addr(device, "vkCreatePipelineLayout"));
    const auto destroy_pipeline_layout =
        reinterpret_cast<PFN_vkDestroyPipelineLayout>(
            get_device_proc_addr(device, "vkDestroyPipelineLayout"));
    const auto create_shader_module =
        reinterpret_cast<PFN_vkCreateShaderModule>(
            get_device_proc_addr(device, "vkCreateShaderModule"));
    const auto destroy_shader_module =
        reinterpret_cast<PFN_vkDestroyShaderModule>(
            get_device_proc_addr(device, "vkDestroyShaderModule"));
    const auto create_compute_pipelines =
        reinterpret_cast<PFN_vkCreateComputePipelines>(
            get_device_proc_addr(device, "vkCreateComputePipelines"));
    const auto destroy_pipeline =
        reinterpret_cast<PFN_vkDestroyPipeline>(
            get_device_proc_addr(device, "vkDestroyPipeline"));
    if (create_descriptor_set_layout == nullptr ||
        destroy_descriptor_set_layout == nullptr ||
        create_pipeline_layout == nullptr ||
        destroy_pipeline_layout == nullptr ||
        create_shader_module == nullptr ||
        destroy_shader_module == nullptr ||
        create_compute_pipelines == nullptr ||
        destroy_pipeline == nullptr) {
        return false;
    }

    static_assert(sizeof(GpuViewportPatchConstants) == 96);
    static_assert(
        sizeof(GpuViewportPatchConstants) ==
        kViewportPrivateParametersSize);
    static_assert(kViewportPrivateControlSize == 288);
    GpuViewportPatchResources resources{};
    resources.device = device;
    const auto cleanup = [&]() {
        if (resources.pipeline != VK_NULL_HANDLE) {
            destroy_pipeline(device, resources.pipeline, nullptr);
        }
        if (resources.shader_module != VK_NULL_HANDLE) {
            destroy_shader_module(
                device, resources.shader_module, nullptr);
        }
        if (resources.pipeline_layout != VK_NULL_HANDLE) {
            destroy_pipeline_layout(
                device, resources.pipeline_layout, nullptr);
        }
        if (resources.descriptor_set_layout != VK_NULL_HANDLE) {
            destroy_descriptor_set_layout(
                device, resources.descriptor_set_layout, nullptr);
        }
    };

    std::array<VkDescriptorSetLayoutBinding, 2> bindings{};
    for (uint32_t index{}; index < bindings.size(); ++index) {
        bindings[index].binding = index;
        bindings[index].descriptorType =
            VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        bindings[index].descriptorCount = 1;
        bindings[index].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    }
    VkDescriptorSetLayoutCreateInfo descriptor_info{
        VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    descriptor_info.bindingCount =
        static_cast<uint32_t>(bindings.size());
    descriptor_info.pBindings = bindings.data();
    if (create_descriptor_set_layout(
            device, &descriptor_info, nullptr,
            &resources.descriptor_set_layout) != VK_SUCCESS) {
        cleanup();
        return false;
    }

    VkPushConstantRange push_constant{};
    push_constant.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    push_constant.size = sizeof(uint32_t);
    VkPipelineLayoutCreateInfo layout_info{
        VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    layout_info.setLayoutCount = 1;
    layout_info.pSetLayouts = &resources.descriptor_set_layout;
    layout_info.pushConstantRangeCount = 1;
    layout_info.pPushConstantRanges = &push_constant;
    if (create_pipeline_layout(
            device, &layout_info, nullptr,
            &resources.pipeline_layout) != VK_SUCCESS) {
        cleanup();
        return false;
    }

    VkShaderModuleCreateInfo shader_info{
        VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    shader_info.codeSize =
        shaders::kViewportStereoPatchSpirv.size() *
        sizeof(shaders::kViewportStereoPatchSpirv[0]);
    shader_info.pCode = shaders::kViewportStereoPatchSpirv.data();
    if (create_shader_module(
            device, &shader_info, nullptr,
            &resources.shader_module) != VK_SUCCESS) {
        cleanup();
        return false;
    }

    VkPipelineShaderStageCreateInfo stage_info{
        VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
    stage_info.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    stage_info.module = resources.shader_module;
    stage_info.pName = "main";
    VkComputePipelineCreateInfo pipeline_info{
        VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    pipeline_info.stage = stage_info;
    pipeline_info.layout = resources.pipeline_layout;
    if (create_compute_pipelines(
            device, VK_NULL_HANDLE, 1, &pipeline_info, nullptr,
            &resources.pipeline) != VK_SUCCESS) {
        cleanup();
        return false;
    }

    m_gpu_viewport_patch = resources;
    return true;
}

bool VulkanCameraBindingProbe::ensure_private_buffer_pair_locked(
    VkDevice device,
    VkPhysicalDevice physical_device,
    PFN_vkGetPhysicalDeviceMemoryProperties get_memory_properties,
    PFN_vkGetDeviceProcAddr get_device_proc_addr,
    VkBuffer source_buffer) {
    if (device == VK_NULL_HANDLE || physical_device == VK_NULL_HANDLE ||
        get_memory_properties == nullptr || get_device_proc_addr == nullptr ||
        m_retired_private_source_buffers.contains(source_buffer)) {
        return false;
    }
    if (const auto existing = m_private_buffers.find(source_buffer);
        existing != m_private_buffers.end()) {
        return existing->second.device == device;
    }
    const auto source = m_buffers.find(source_buffer);
    if (source == m_buffers.end() || source->second.size < 4096 ||
        source->second.size != kViewportBufferSize ||
        !source->second.private_clone_supported ||
        (source->second.usage & VK_BUFFER_USAGE_TRANSFER_SRC_BIT) == 0 ||
        !ensure_gpu_viewport_patch_resources_locked(
            device, get_device_proc_addr)) {
        return false;
    }

    const auto create_buffer =
        reinterpret_cast<PFN_vkCreateBuffer>(
            get_device_proc_addr(device, "vkCreateBuffer"));
    const auto destroy_buffer =
        reinterpret_cast<PFN_vkDestroyBuffer>(
            get_device_proc_addr(device, "vkDestroyBuffer"));
    const auto get_requirements =
        reinterpret_cast<PFN_vkGetBufferMemoryRequirements>(
            get_device_proc_addr(device, "vkGetBufferMemoryRequirements"));
    const auto allocate_memory =
        reinterpret_cast<PFN_vkAllocateMemory>(
            get_device_proc_addr(device, "vkAllocateMemory"));
    const auto free_memory =
        reinterpret_cast<PFN_vkFreeMemory>(
            get_device_proc_addr(device, "vkFreeMemory"));
    const auto bind_memory =
        reinterpret_cast<PFN_vkBindBufferMemory>(
            get_device_proc_addr(device, "vkBindBufferMemory"));
    const auto map_memory =
        reinterpret_cast<PFN_vkMapMemory>(
            get_device_proc_addr(device, "vkMapMemory"));
    const auto unmap_memory =
        reinterpret_cast<PFN_vkUnmapMemory>(
            get_device_proc_addr(device, "vkUnmapMemory"));
    const auto create_pool =
        reinterpret_cast<PFN_vkCreateDescriptorPool>(
            get_device_proc_addr(device, "vkCreateDescriptorPool"));
    const auto destroy_pool =
        reinterpret_cast<PFN_vkDestroyDescriptorPool>(
            get_device_proc_addr(device, "vkDestroyDescriptorPool"));
    const auto allocate_sets =
        reinterpret_cast<PFN_vkAllocateDescriptorSets>(
            get_device_proc_addr(device, "vkAllocateDescriptorSets"));
    const auto update_sets =
        reinterpret_cast<PFN_vkUpdateDescriptorSets>(
            get_device_proc_addr(device, "vkUpdateDescriptorSets"));
    if (create_buffer == nullptr || destroy_buffer == nullptr ||
        get_requirements == nullptr || allocate_memory == nullptr ||
        free_memory == nullptr || bind_memory == nullptr ||
        map_memory == nullptr || unmap_memory == nullptr ||
        create_pool == nullptr || destroy_pool == nullptr ||
        allocate_sets == nullptr || update_sets == nullptr) {
        return false;
    }

    VkPhysicalDeviceMemoryProperties memory_properties{};
    get_memory_properties(physical_device, &memory_properties);
    PrivateBufferPair pair{};
    pair.device = device;
    pair.size = source->second.size;
    pair.control_size = kViewportPrivateControlSize;

    const auto cleanup = [&]() {
        if (pair.patch_descriptor_pool != VK_NULL_HANDLE) {
            destroy_pool(
                device, pair.patch_descriptor_pool, nullptr);
        }
        if (pair.control_mapped != nullptr &&
            pair.control_memory != VK_NULL_HANDLE) {
            unmap_memory(device, pair.control_memory);
            pair.control_mapped = nullptr;
        }
        if (pair.control_buffer != VK_NULL_HANDLE) {
            destroy_buffer(device, pair.control_buffer, nullptr);
        }
        if (pair.control_memory != VK_NULL_HANDLE) {
            free_memory(device, pair.control_memory, nullptr);
        }
        for (std::size_t eye{}; eye < pair.buffers.size(); ++eye) {
            if (pair.buffers[eye] != VK_NULL_HANDLE) {
                destroy_buffer(device, pair.buffers[eye], nullptr);
            }
            if (pair.memories[eye] != VK_NULL_HANDLE) {
                free_memory(device, pair.memories[eye], nullptr);
            }
        }
    };

    for (std::size_t eye{}; eye < pair.buffers.size(); ++eye) {
        VkBufferCreateInfo buffer_info{
            VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        buffer_info.size = pair.size;
        buffer_info.usage =
            source->second.usage |
            VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
            VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        buffer_info.sharingMode = source->second.sharing_mode;
        if (buffer_info.sharingMode == VK_SHARING_MODE_CONCURRENT) {
            buffer_info.queueFamilyIndexCount = static_cast<uint32_t>(
                source->second.queue_family_indices.size());
            buffer_info.pQueueFamilyIndices =
                source->second.queue_family_indices.data();
            if (buffer_info.queueFamilyIndexCount < 2) {
                cleanup();
                return false;
            }
        }
        if (create_buffer(
                device, &buffer_info, nullptr,
                &pair.buffers[eye]) != VK_SUCCESS) {
            cleanup();
            return false;
        }

        VkMemoryRequirements requirements{};
        get_requirements(device, pair.buffers[eye], &requirements);
        std::optional<uint32_t> memory_type{};
        for (uint32_t index{}; index < memory_properties.memoryTypeCount;
             ++index) {
            if ((requirements.memoryTypeBits & (1U << index)) != 0 &&
                (memory_properties.memoryTypes[index].propertyFlags &
                    VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) != 0) {
                memory_type = index;
                break;
            }
        }
        if (!memory_type.has_value()) {
            for (uint32_t index{};
                 index < memory_properties.memoryTypeCount; ++index) {
                if ((requirements.memoryTypeBits & (1U << index)) != 0) {
                    memory_type = index;
                    break;
                }
            }
        }
        if (!memory_type.has_value()) {
            cleanup();
            return false;
        }

        VkMemoryAllocateInfo allocation{
            VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        allocation.allocationSize = requirements.size;
        allocation.memoryTypeIndex = *memory_type;
        if (allocate_memory(
                device, &allocation, nullptr,
                &pair.memories[eye]) != VK_SUCCESS ||
            bind_memory(
                device, pair.buffers[eye],
                pair.memories[eye], 0) != VK_SUCCESS) {
            cleanup();
            return false;
        }
    }

    VkBufferCreateInfo control_info{
        VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    control_info.size = pair.control_size;
    control_info.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    control_info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (create_buffer(
            device, &control_info, nullptr,
            &pair.control_buffer) != VK_SUCCESS) {
        cleanup();
        return false;
    }
    VkMemoryRequirements control_requirements{};
    get_requirements(
        device, pair.control_buffer, &control_requirements);
    std::optional<uint32_t> control_memory_type{};
    constexpr auto required_control_properties =
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
        VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    for (uint32_t index{}; index < memory_properties.memoryTypeCount;
         ++index) {
        if ((control_requirements.memoryTypeBits & (1U << index)) != 0 &&
            (memory_properties.memoryTypes[index].propertyFlags &
                required_control_properties) ==
                required_control_properties) {
            control_memory_type = index;
            break;
        }
    }
    if (!control_memory_type.has_value()) {
        cleanup();
        return false;
    }
    VkMemoryAllocateInfo control_allocation{
        VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    control_allocation.allocationSize =
        control_requirements.size;
    control_allocation.memoryTypeIndex = *control_memory_type;
    void* control_mapped{};
    if (allocate_memory(
            device, &control_allocation, nullptr,
            &pair.control_memory) != VK_SUCCESS ||
        bind_memory(
            device, pair.control_buffer,
            pair.control_memory, 0) != VK_SUCCESS ||
        map_memory(
            device, pair.control_memory, 0,
            pair.control_size, 0, &control_mapped) != VK_SUCCESS ||
        control_mapped == nullptr) {
        cleanup();
        return false;
    }
    pair.control_mapped =
        static_cast<std::byte*>(control_mapped);
    std::memset(
        pair.control_mapped, 0,
        static_cast<std::size_t>(pair.control_size));

    VkDescriptorPoolSize pool_size{
        VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
        static_cast<uint32_t>(
            pair.patch_descriptor_sets.size() * 2)};
    VkDescriptorPoolCreateInfo pool_info{
        VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pool_info.maxSets =
        static_cast<uint32_t>(pair.patch_descriptor_sets.size());
    pool_info.poolSizeCount = 1;
    pool_info.pPoolSizes = &pool_size;
    if (create_pool(
            device, &pool_info, nullptr,
            &pair.patch_descriptor_pool) != VK_SUCCESS) {
        cleanup();
        return false;
    }
    std::array<VkDescriptorSetLayout, kViewportPartitionCount>
        patch_layouts{};
    patch_layouts.fill(
        m_gpu_viewport_patch.descriptor_set_layout);
    VkDescriptorSetAllocateInfo set_info{
        VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    set_info.descriptorPool = pair.patch_descriptor_pool;
    set_info.descriptorSetCount =
        static_cast<uint32_t>(patch_layouts.size());
    set_info.pSetLayouts = patch_layouts.data();
    if (allocate_sets(
            device, &set_info,
            pair.patch_descriptor_sets.data()) != VK_SUCCESS) {
        cleanup();
        return false;
    }

    std::array<VkDescriptorBufferInfo,
        kViewportPartitionCount * 2> buffer_infos{};
    std::array<VkWriteDescriptorSet,
        kViewportPartitionCount * 2> writes{};
    for (std::size_t slot{}; slot < pair.buffers.size(); ++slot) {
        const auto viewport_index = slot * 2;
        const auto control_index = viewport_index + 1;
        buffer_infos[viewport_index].buffer = pair.buffers[slot];
        buffer_infos[viewport_index].range = pair.size;
        writes[viewport_index].sType =
            VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[viewport_index].dstSet =
            pair.patch_descriptor_sets[slot];
        writes[viewport_index].dstBinding = 0;
        writes[viewport_index].descriptorCount = 1;
        writes[viewport_index].descriptorType =
            VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        writes[viewport_index].pBufferInfo =
            &buffer_infos[viewport_index];

        buffer_infos[control_index].buffer = pair.control_buffer;
        buffer_infos[control_index].range = pair.control_size;
        writes[control_index].sType =
            VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[control_index].dstSet =
            pair.patch_descriptor_sets[slot];
        writes[control_index].dstBinding = 1;
        writes[control_index].descriptorCount = 1;
        writes[control_index].descriptorType =
            VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        writes[control_index].pBufferInfo =
            &buffer_infos[control_index];
    }
    update_sets(
        device, static_cast<uint32_t>(writes.size()),
        writes.data(), 0, nullptr);

    m_private_buffers.emplace(source_buffer, std::move(pair));
    return true;
}

bool VulkanCameraBindingProbe::record_gpu_viewport_patch_locked(
    VkDevice device,
    PFN_vkGetDeviceProcAddr get_device_proc_addr,
    PFN_vkCmdBindDescriptorSets bind_descriptor_sets,
    VkCommandBuffer command_buffer,
    const PrivateCameraPatch& patch,
    uint32_t buffer_slot) {
    if (device == VK_NULL_HANDLE || get_device_proc_addr == nullptr ||
        bind_descriptor_sets == nullptr ||
        command_buffer == VK_NULL_HANDLE ||
        patch.producer_pipeline == VK_NULL_HANDLE ||
        buffer_slot >= kViewportPartitionCount ||
        m_gpu_viewport_patch.device != device ||
        m_gpu_viewport_patch.pipeline == VK_NULL_HANDLE ||
        m_gpu_viewport_patch.pipeline_layout == VK_NULL_HANDLE) {
        return false;
    }
    const auto private_buffers =
        m_private_buffers.find(patch.source_buffer);
    if (private_buffers == m_private_buffers.end() ||
        private_buffers->second.buffers[buffer_slot] == VK_NULL_HANDLE ||
        private_buffers->second.patch_descriptor_sets[buffer_slot] ==
            VK_NULL_HANDLE ||
        patch.effective_offset > private_buffers->second.size ||
        patch.range >
            private_buffers->second.size - patch.effective_offset) {
        return false;
    }

    const auto pipeline_barrier =
        reinterpret_cast<PFN_vkCmdPipelineBarrier>(
            get_device_proc_addr(device, "vkCmdPipelineBarrier"));
    const auto copy_buffer =
        reinterpret_cast<PFN_vkCmdCopyBuffer>(
            get_device_proc_addr(device, "vkCmdCopyBuffer"));
    const auto bind_pipeline =
        reinterpret_cast<PFN_vkCmdBindPipeline>(
            get_device_proc_addr(device, "vkCmdBindPipeline"));
    const auto push_constants =
        reinterpret_cast<PFN_vkCmdPushConstants>(
            get_device_proc_addr(device, "vkCmdPushConstants"));
    const auto dispatch =
        reinterpret_cast<PFN_vkCmdDispatch>(
            get_device_proc_addr(device, "vkCmdDispatch"));
    if (pipeline_barrier == nullptr || copy_buffer == nullptr ||
        bind_pipeline == nullptr || push_constants == nullptr ||
        dispatch == nullptr) {
        return false;
    }

    std::array<VkBufferMemoryBarrier, 2> transfer_barriers{};
    auto& source_ready = transfer_barriers[0];
    source_ready.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
    source_ready.srcAccessMask =
        VK_ACCESS_HOST_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT |
        VK_ACCESS_TRANSFER_WRITE_BIT;
    source_ready.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    source_ready.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    source_ready.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    source_ready.buffer = patch.source_buffer;
    source_ready.offset = patch.effective_offset;
    source_ready.size = patch.range;

    // A rotating viewport slot can still be read by the previous producer
    // when the next frame reaches its transfer stage. Make that prior read
    // complete before overwriting the private partition; queue order alone
    // permits stage overlap across submissions.
    auto& private_ready = transfer_barriers[1];
    private_ready.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
    private_ready.srcAccessMask =
        VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT |
        VK_ACCESS_TRANSFER_WRITE_BIT;
    private_ready.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    private_ready.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    private_ready.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    private_ready.buffer =
        private_buffers->second.buffers[buffer_slot];
    private_ready.offset = patch.effective_offset;
    private_ready.size = patch.range;
    pipeline_barrier(
        command_buffer,
        VK_PIPELINE_STAGE_HOST_BIT |
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
            VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT,
        0, 0, nullptr,
        static_cast<uint32_t>(transfer_barriers.size()),
        transfer_barriers.data(), 0, nullptr);

    VkBufferCopy copy{};
    copy.srcOffset = patch.effective_offset;
    copy.dstOffset = patch.effective_offset;
    copy.size = patch.range;
    copy_buffer(
        command_buffer,
        patch.source_buffer,
        private_buffers->second.buffers[buffer_slot],
        1, &copy);

    VkBufferMemoryBarrier copy_ready{
        VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
    copy_ready.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    copy_ready.dstAccessMask =
        VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    copy_ready.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    copy_ready.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    copy_ready.buffer = private_buffers->second.buffers[buffer_slot];
    copy_ready.offset = 0;
    copy_ready.size = VK_WHOLE_SIZE;
    pipeline_barrier(
        command_buffer,
        VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
        0, 0, nullptr, 1, &copy_ready, 0, nullptr);

    VkBufferMemoryBarrier control_ready{
        VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
    control_ready.srcAccessMask =
        VK_ACCESS_HOST_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    control_ready.dstAccessMask =
        VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    control_ready.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    control_ready.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    control_ready.buffer = private_buffers->second.control_buffer;
    control_ready.offset = 0;
    control_ready.size = VK_WHOLE_SIZE;
    pipeline_barrier(
        command_buffer,
        VK_PIPELINE_STAGE_HOST_BIT |
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
        0, 0, nullptr, 1, &control_ready, 0, nullptr);

    bind_pipeline(
        command_buffer, VK_PIPELINE_BIND_POINT_COMPUTE,
        m_gpu_viewport_patch.pipeline);
    const auto patch_set =
        private_buffers->second.patch_descriptor_sets[buffer_slot];
    bind_descriptor_sets(
        command_buffer, VK_PIPELINE_BIND_POINT_COMPUTE,
        m_gpu_viewport_patch.pipeline_layout,
        0, 1, &patch_set, 0, nullptr);
    const auto constants_slot = static_cast<uint32_t>(
        patch.effective_offset / patch.range);
    push_constants(
        command_buffer, m_gpu_viewport_patch.pipeline_layout,
        VK_SHADER_STAGE_COMPUTE_BIT, 0,
        sizeof(constants_slot), &constants_slot);
    dispatch(command_buffer, 1, 1, 1);

    VkBufferMemoryBarrier patch_ready{
        VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
    patch_ready.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    patch_ready.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    patch_ready.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    patch_ready.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    patch_ready.buffer = private_buffers->second.buffers[buffer_slot];
    patch_ready.offset = patch.effective_offset;
    patch_ready.size = patch.range;
    pipeline_barrier(
        command_buffer,
        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
        0, 0, nullptr, 1, &patch_ready, 0, nullptr);

    bind_pipeline(
        command_buffer, VK_PIPELINE_BIND_POINT_COMPUTE,
        patch.producer_pipeline);
    return true;
}

VulkanCameraBindingProbe::PrivateDescriptorGeneration*
VulkanCameraBindingProbe::ensure_private_descriptor_generation_locked(
    VkDevice device,
    PFN_vkGetDeviceProcAddr get_device_proc_addr,
    const PrivateCameraPatch& patch) {
    const auto pipeline_layout =
        m_pipeline_layouts.find(patch.pipeline_layout);
    if (pipeline_layout == m_pipeline_layouts.end() ||
        patch.set_index >= pipeline_layout->second.set_layouts.size()) {
        return nullptr;
    }
    const auto set_layout =
        pipeline_layout->second.set_layouts[patch.set_index];
    const auto layout = m_descriptor_layouts.find(set_layout);
    if (layout == m_descriptor_layouts.end() ||
        !layout->second.supported) {
        return nullptr;
    }
    const auto source_descriptors = m_descriptor_sets.find(patch.source_set);
    if (source_descriptors == m_descriptor_sets.end()) {
        return nullptr;
    }
    const VkDescriptorSetLayoutBinding* camera_layout_binding{};
    uint32_t dynamic_descriptor_count{};
    for (std::size_t index{}; index < layout->second.bindings.size();
         ++index) {
        const auto& binding = layout->second.bindings[index];
        if (dynamic_buffer_descriptor_type(binding.descriptorType)) {
            dynamic_descriptor_count += binding.descriptorCount;
        }
        if (binding.binding == patch.binding) {
            camera_layout_binding = &binding;
        }
    }
    if (camera_layout_binding == nullptr ||
        camera_layout_binding->descriptorType != patch.descriptor_type ||
        camera_layout_binding->descriptorCount == 0 ||
        dynamic_descriptor_count != patch.dynamic_offsets.size()) {
        return nullptr;
    }

    std::vector<VkCopyDescriptorSet> copies{};
    copies.reserve(
        layout->second.bindings.size() * kViewportPartitionCount);
    for (std::size_t binding_index{};
         binding_index < layout->second.bindings.size();
         ++binding_index) {
        const auto& binding = layout->second.bindings[binding_index];
        if (binding.descriptorCount == 0 ||
            (binding.descriptorType == VK_DESCRIPTOR_TYPE_SAMPLER &&
                binding.pImmutableSamplers != nullptr)) {
            continue;
        }
        if (binding.descriptorType ==
            VK_DESCRIPTOR_TYPE_INLINE_UNIFORM_BLOCK) {
            return nullptr;
        }
        if (binding.descriptorType == VK_DESCRIPTOR_TYPE_MUTABLE_EXT) {
            return nullptr;
        }
        const auto initialized =
            source_descriptors->second.initialized_elements.find(
                binding.binding);
        const auto partially_bound =
            binding_index < layout->second.binding_flags.size() &&
            (layout->second.binding_flags[binding_index] &
                VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT) != 0;
        if (!partially_bound) {
            if (initialized ==
                source_descriptors->second.initialized_elements.end()) {
                return nullptr;
            }
            for (uint32_t element{}; element < binding.descriptorCount;
                 ++element) {
                if (!initialized->second.contains(element)) {
                    return nullptr;
                }
            }
        }
    }
    const auto generation = m_descriptor_generations[patch.source_set];
    constexpr std::size_t kMaxRetainedGenerationsPerSourceSet = 8;
    const auto retained_generation_count = std::count_if(
        m_private_descriptor_generations.begin(),
        m_private_descriptor_generations.end(),
        [&](const PrivateDescriptorGeneration& existing) {
            return existing.device == device &&
                existing.source_set == patch.source_set;
        });
    for (auto& existing : m_private_descriptor_generations) {
        if (existing.device == device &&
            existing.source_set == patch.source_set &&
            existing.layout == set_layout &&
            existing.source_buffer == patch.source_buffer &&
            existing.source_generation == generation &&
            existing.camera_descriptor_offset ==
                patch.descriptor_offset &&
            existing.camera_range == patch.range &&
            existing.camera_binding == patch.binding &&
            existing.camera_array_element == 0 &&
            existing.camera_descriptor_type == patch.descriptor_type &&
            existing.camera_redirect_valid) {
            return &existing;
        }
    }
    if (retained_generation_count >=
        kMaxRetainedGenerationsPerSourceSet) {
        return nullptr;
    }
    const auto private_buffers =
        m_private_buffers.find(patch.source_buffer);
    if (private_buffers == m_private_buffers.end()) {
        return nullptr;
    }

    const auto create_pool =
        reinterpret_cast<PFN_vkCreateDescriptorPool>(
            get_device_proc_addr(device, "vkCreateDescriptorPool"));
    const auto destroy_pool =
        reinterpret_cast<PFN_vkDestroyDescriptorPool>(
            get_device_proc_addr(device, "vkDestroyDescriptorPool"));
    const auto allocate_sets =
        reinterpret_cast<PFN_vkAllocateDescriptorSets>(
            get_device_proc_addr(device, "vkAllocateDescriptorSets"));
    const auto update_sets =
        reinterpret_cast<PFN_vkUpdateDescriptorSets>(
            get_device_proc_addr(device, "vkUpdateDescriptorSets"));
    if (create_pool == nullptr || destroy_pool == nullptr ||
        allocate_sets == nullptr || update_sets == nullptr) {
        return nullptr;
    }

    std::unordered_map<VkDescriptorType, uint32_t> counts{};
    for (const auto& binding : layout->second.bindings) {
        if (binding.descriptorCount != 0) {
            counts[binding.descriptorType] +=
                binding.descriptorCount * kViewportPartitionCount;
        }
    }
    std::vector<VkDescriptorPoolSize> pool_sizes{};
    pool_sizes.reserve(counts.size());
    for (const auto& [type, count] : counts) {
        pool_sizes.push_back(VkDescriptorPoolSize{type, count});
    }
    if (pool_sizes.empty()) {
        return nullptr;
    }

    PrivateDescriptorGeneration created{};
    created.device = device;
    created.source_set = patch.source_set;
    created.layout = set_layout;
    created.source_buffer = patch.source_buffer;
    created.source_generation = generation;
    created.camera_descriptor_offset = patch.descriptor_offset;
    created.camera_range = patch.range;
    created.camera_binding = patch.binding;
    created.camera_array_element = 0;
    created.camera_descriptor_type = patch.descriptor_type;
    created.camera_redirect_valid = true;
    VkDescriptorPoolCreateInfo pool_info{
        VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pool_info.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
    if ((layout->second.flags &
            VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT) != 0) {
        pool_info.flags |=
            VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT;
    }
    pool_info.maxSets = static_cast<uint32_t>(created.sets.size());
    pool_info.poolSizeCount =
        static_cast<uint32_t>(pool_sizes.size());
    pool_info.pPoolSizes = pool_sizes.data();
    if (create_pool(
            device, &pool_info, nullptr,
            &created.pool) != VK_SUCCESS) {
        return nullptr;
    }

    std::array<VkDescriptorSetLayout, kViewportPartitionCount> layouts{};
    layouts.fill(set_layout);
    VkDescriptorSetAllocateInfo allocate_info{
        VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    allocate_info.descriptorPool = created.pool;
    allocate_info.descriptorSetCount =
        static_cast<uint32_t>(layouts.size());
    allocate_info.pSetLayouts = layouts.data();
    if (allocate_sets(
            device, &allocate_info,
            created.sets.data()) != VK_SUCCESS) {
        destroy_pool(device, created.pool, nullptr);
        return nullptr;
    }

    copies.clear();
    for (std::size_t binding_index{};
         binding_index < layout->second.bindings.size();
         ++binding_index) {
        const auto& binding = layout->second.bindings[binding_index];
        if (binding.descriptorCount == 0 ||
            (binding.descriptorType == VK_DESCRIPTOR_TYPE_SAMPLER &&
                binding.pImmutableSamplers != nullptr)) {
            continue;
        }
        const auto initialized =
            source_descriptors->second.initialized_elements.find(
                binding.binding);
        uint32_t run_start{};
        while (run_start < binding.descriptorCount) {
            while (run_start < binding.descriptorCount &&
                (initialized ==
                    source_descriptors->second.initialized_elements.end() ||
                    !initialized->second.contains(run_start))) {
                ++run_start;
            }
            if (run_start == binding.descriptorCount) {
                break;
            }
            auto run_end = run_start + 1;
            while (run_end < binding.descriptorCount &&
                initialized->second.contains(run_end)) {
                ++run_end;
            }
            for (const auto destination : created.sets) {
                VkCopyDescriptorSet copy{
                    VK_STRUCTURE_TYPE_COPY_DESCRIPTOR_SET};
                copy.srcSet = patch.source_set;
                copy.srcBinding = binding.binding;
                copy.srcArrayElement = run_start;
                copy.dstSet = destination;
                copy.dstBinding = binding.binding;
                copy.dstArrayElement = run_start;
                copy.descriptorCount = run_end - run_start;
                copies.push_back(copy);
            }
            run_start = run_end;
        }
    }
    update_sets(
        device, 0, nullptr, static_cast<uint32_t>(copies.size()),
        copies.data());

    std::array<VkDescriptorBufferInfo, kViewportPartitionCount>
        camera_infos{};
    std::array<VkWriteDescriptorSet, kViewportPartitionCount>
        camera_writes{};
    for (std::size_t slot{}; slot < created.sets.size(); ++slot) {
        camera_infos[slot].buffer =
            private_buffers->second.buffers[slot];
        camera_infos[slot].offset = patch.descriptor_offset;
        camera_infos[slot].range = patch.range;
        camera_writes[slot].sType =
            VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        camera_writes[slot].dstSet = created.sets[slot];
        camera_writes[slot].dstBinding = patch.binding;
        camera_writes[slot].descriptorCount = 1;
        camera_writes[slot].descriptorType = patch.descriptor_type;
        camera_writes[slot].pBufferInfo = &camera_infos[slot];
    }
    update_sets(
        device, static_cast<uint32_t>(camera_writes.size()),
        camera_writes.data(), 0, nullptr);

    m_private_descriptor_generations.push_back(std::move(created));
    return &m_private_descriptor_generations.back();
}

VulkanCameraBindingProbe::PrivateSpassResource*
VulkanCameraBindingProbe::ensure_private_spass_resource_locked(
    VkDevice device,
    VkPhysicalDevice physical_device,
    PFN_vkGetPhysicalDeviceMemoryProperties get_memory_properties,
    PFN_vkGetDeviceProcAddr get_device_proc_addr,
    const PrivateCameraPatch& patch,
    VkPipelineBindPoint bind_point) {
    constexpr auto block_size = PatchedCameraBlockState::kBlockSize;
    if (device == VK_NULL_HANDLE || physical_device == VK_NULL_HANDLE ||
        get_memory_properties == nullptr || get_device_proc_addr == nullptr ||
        patch.candidate.command_buffer == VK_NULL_HANDLE ||
        patch.candidate.command_generation == 0 ||
        patch.pipeline_layout == VK_NULL_HANDLE ||
        patch.source_set == VK_NULL_HANDLE ||
        patch.source_buffer == VK_NULL_HANDLE ||
        patch.range != block_size || patch.bytes.size() != block_size ||
        (bind_point != VK_PIPELINE_BIND_POINT_GRAPHICS &&
            bind_point != VK_PIPELINE_BIND_POINT_COMPUTE)) {
        return nullptr;
    }
    const auto command = m_command_states.find(
        patch.candidate.command_buffer);
    if (command == m_command_states.end() ||
        command->second.generation != patch.candidate.command_generation ||
        (command->second.begin_flags &
            VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT) != 0) {
        return nullptr;
    }
    const auto source_buffer = m_buffers.find(patch.source_buffer);
    if (source_buffer == m_buffers.end() ||
        source_buffer->second.size != kRetailCameraBufferSize ||
        !source_buffer->second.private_clone_supported) {
        return nullptr;
    }
    const auto pipeline_layout = m_pipeline_layouts.find(
        patch.pipeline_layout);
    if (pipeline_layout == m_pipeline_layouts.end() ||
        patch.set_index >= pipeline_layout->second.set_layouts.size()) {
        return nullptr;
    }
    const auto set_layout =
        pipeline_layout->second.set_layouts[patch.set_index];
    const auto layout = m_descriptor_layouts.find(set_layout);
    const auto source_descriptors = m_descriptor_sets.find(patch.source_set);
    if (layout == m_descriptor_layouts.end() ||
        !layout->second.supported ||
        source_descriptors == m_descriptor_sets.end()) {
        return nullptr;
    }
    // Recycled private sets are safe only when every descriptor is concrete.
    // This avoids retaining stale values in partially-bound arrays.
    for (const auto flags : layout->second.binding_flags) {
        if ((flags & (VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT |
                         VK_DESCRIPTOR_BINDING_VARIABLE_DESCRIPTOR_COUNT_BIT)) !=
            0) {
            return nullptr;
        }
    }

    const VkDescriptorSetLayoutBinding* camera_layout_binding{};
    std::vector<std::pair<uint32_t, uint32_t>> dynamic_slots{};
    auto sorted_bindings = layout->second.bindings;
    std::sort(
        sorted_bindings.begin(), sorted_bindings.end(),
        [](const VkDescriptorSetLayoutBinding& left,
           const VkDescriptorSetLayoutBinding& right) {
            return left.binding < right.binding;
        });
    for (const auto& binding : sorted_bindings) {
        if (binding.binding == patch.binding) {
            camera_layout_binding = &binding;
        }
        const auto initialized =
            source_descriptors->second.initialized_elements.find(
                binding.binding);
        const auto immutable_sampler =
            binding.descriptorType == VK_DESCRIPTOR_TYPE_SAMPLER &&
            binding.pImmutableSamplers != nullptr;
        if (!immutable_sampler) {
            if (initialized ==
                source_descriptors->second.initialized_elements.end()) {
                return nullptr;
            }
            for (uint32_t element{}; element < binding.descriptorCount;
                 ++element) {
                if (!initialized->second.contains(element)) {
                    return nullptr;
                }
            }
        }
        if (dynamic_buffer_descriptor_type(binding.descriptorType)) {
            for (uint32_t element{}; element < binding.descriptorCount;
                 ++element) {
                dynamic_slots.emplace_back(binding.binding, element);
            }
        }
    }
    if (camera_layout_binding == nullptr ||
        camera_layout_binding->descriptorType != patch.descriptor_type ||
        patch.candidate.array_element >=
            camera_layout_binding->descriptorCount ||
        dynamic_slots.size() != patch.dynamic_offsets.size()) {
        return nullptr;
    }

    auto private_dynamic_offsets = patch.dynamic_offsets;
    uint32_t camera_dynamic_offset{};
    if (dynamic_buffer_descriptor_type(patch.descriptor_type)) {
        const auto camera_slot = std::ranges::find(
            dynamic_slots,
            std::pair{patch.binding, patch.candidate.array_element});
        if (camera_slot == dynamic_slots.end()) {
            return nullptr;
        }
        const auto index = static_cast<std::size_t>(
            std::distance(dynamic_slots.begin(), camera_slot));
        camera_dynamic_offset = private_dynamic_offsets[index];
        private_dynamic_offsets[index] = 0;
    }

    if (const auto existing = m_private_spass_resources.find(patch.candidate);
        existing != m_private_spass_resources.end()) {
        auto& resource = existing->second;
        if (resource.device != device || resource.bind_point != bind_point ||
            resource.source_set != patch.source_set ||
            resource.layout != set_layout ||
            resource.source_generation !=
                m_descriptor_generations[patch.source_set] ||
            !resource.camera_redirect_valid) {
            return nullptr;
        }
        // The camera offset identifies this resource, but other dynamic
        // bindings in the cloned compute set can change between dispatches.
        // Preserve their current ordering and zero only the redirected camera
        // slot on every bind.
        resource.dynamic_offsets = std::move(private_dynamic_offsets);
        resource.camera_dynamic_offset = camera_dynamic_offset;
        resource.bound_slot = patch.eye & 1U;
        return &resource;
    }

    const auto create_buffer = reinterpret_cast<PFN_vkCreateBuffer>(
        get_device_proc_addr(device, "vkCreateBuffer"));
    const auto destroy_buffer = reinterpret_cast<PFN_vkDestroyBuffer>(
        get_device_proc_addr(device, "vkDestroyBuffer"));
    const auto get_requirements =
        reinterpret_cast<PFN_vkGetBufferMemoryRequirements>(
            get_device_proc_addr(device, "vkGetBufferMemoryRequirements"));
    const auto allocate_memory = reinterpret_cast<PFN_vkAllocateMemory>(
        get_device_proc_addr(device, "vkAllocateMemory"));
    const auto free_memory = reinterpret_cast<PFN_vkFreeMemory>(
        get_device_proc_addr(device, "vkFreeMemory"));
    const auto bind_memory = reinterpret_cast<PFN_vkBindBufferMemory>(
        get_device_proc_addr(device, "vkBindBufferMemory"));
    const auto map_memory = reinterpret_cast<PFN_vkMapMemory>(
        get_device_proc_addr(device, "vkMapMemory"));
    const auto unmap_memory = reinterpret_cast<PFN_vkUnmapMemory>(
        get_device_proc_addr(device, "vkUnmapMemory"));
    const auto create_pool = reinterpret_cast<PFN_vkCreateDescriptorPool>(
        get_device_proc_addr(device, "vkCreateDescriptorPool"));
    const auto destroy_pool = reinterpret_cast<PFN_vkDestroyDescriptorPool>(
        get_device_proc_addr(device, "vkDestroyDescriptorPool"));
    const auto allocate_sets = reinterpret_cast<PFN_vkAllocateDescriptorSets>(
        get_device_proc_addr(device, "vkAllocateDescriptorSets"));
    const auto update_sets = reinterpret_cast<PFN_vkUpdateDescriptorSets>(
        get_device_proc_addr(device, "vkUpdateDescriptorSets"));
    if (create_buffer == nullptr || destroy_buffer == nullptr ||
        get_requirements == nullptr || allocate_memory == nullptr ||
        free_memory == nullptr || bind_memory == nullptr ||
        map_memory == nullptr || unmap_memory == nullptr ||
        create_pool == nullptr || destroy_pool == nullptr ||
        allocate_sets == nullptr || update_sets == nullptr) {
        return nullptr;
    }

    PrivateSpassResource resource{};
    const auto recycled = std::ranges::find_if(
        m_retired_private_spass_resources,
        [&](const PrivateSpassResource& candidate) {
            return candidate.device == device &&
                candidate.layout == set_layout &&
                candidate.pool != VK_NULL_HANDLE &&
                std::ranges::all_of(candidate.sets, [](VkDescriptorSet set) {
                    return set != VK_NULL_HANDLE;
                }) &&
                std::ranges::all_of(candidate.buffers, [](VkBuffer buffer) {
                    return buffer != VK_NULL_HANDLE;
                }) &&
                std::ranges::all_of(candidate.mapped, [](const std::byte* data) {
                    return data != nullptr;
                });
        });
    if (recycled != m_retired_private_spass_resources.end()) {
        resource = std::move(*recycled);
        m_retired_private_spass_resources.erase(recycled);
    } else {
        constexpr std::size_t kMaxPrivateSpassResources = 128;
        if (m_private_spass_resources.size() +
                m_retired_private_spass_resources.size() >=
            kMaxPrivateSpassResources) {
            return nullptr;
        }
        resource.device = device;
        resource.layout = set_layout;
        VkPhysicalDeviceMemoryProperties memory_properties{};
        get_memory_properties(physical_device, &memory_properties);
        const auto cleanup = [&]() {
            if (resource.pool != VK_NULL_HANDLE) {
                destroy_pool(device, resource.pool, nullptr);
                resource.pool = VK_NULL_HANDLE;
            }
            for (std::size_t eye{}; eye < resource.buffers.size(); ++eye) {
                if (resource.mapped[eye] != nullptr &&
                    resource.memories[eye] != VK_NULL_HANDLE) {
                    unmap_memory(device, resource.memories[eye]);
                    resource.mapped[eye] = nullptr;
                }
                if (resource.buffers[eye] != VK_NULL_HANDLE) {
                    destroy_buffer(device, resource.buffers[eye], nullptr);
                    resource.buffers[eye] = VK_NULL_HANDLE;
                }
                if (resource.memories[eye] != VK_NULL_HANDLE) {
                    free_memory(device, resource.memories[eye], nullptr);
                    resource.memories[eye] = VK_NULL_HANDLE;
                }
            }
        };

        const auto private_usage =
            patch.descriptor_type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER ||
                patch.descriptor_type ==
                    VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC
            ? VK_BUFFER_USAGE_STORAGE_BUFFER_BIT
            : VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
        for (std::size_t eye{}; eye < resource.buffers.size(); ++eye) {
            VkBufferCreateInfo buffer_info{
                VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
            buffer_info.size = block_size;
            buffer_info.usage = private_usage;
            buffer_info.sharingMode = source_buffer->second.sharing_mode;
            if (buffer_info.sharingMode == VK_SHARING_MODE_CONCURRENT) {
                if (source_buffer->second.queue_family_indices.size() < 2) {
                    cleanup();
                    return nullptr;
                }
                buffer_info.queueFamilyIndexCount = static_cast<uint32_t>(
                    source_buffer->second.queue_family_indices.size());
                buffer_info.pQueueFamilyIndices =
                    source_buffer->second.queue_family_indices.data();
            }
            if (create_buffer(
                    device, &buffer_info, nullptr,
                    &resource.buffers[eye]) != VK_SUCCESS) {
                cleanup();
                return nullptr;
            }
            VkMemoryRequirements requirements{};
            get_requirements(device, resource.buffers[eye], &requirements);
            std::optional<uint32_t> memory_type{};
            constexpr auto required_properties =
                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
            for (uint32_t index{};
                 index < memory_properties.memoryTypeCount; ++index) {
                if ((requirements.memoryTypeBits & (1U << index)) != 0 &&
                    (memory_properties.memoryTypes[index].propertyFlags &
                        required_properties) == required_properties) {
                    memory_type = index;
                    break;
                }
            }
            if (!memory_type.has_value()) {
                cleanup();
                return nullptr;
            }
            VkMemoryAllocateInfo allocation{
                VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
            allocation.allocationSize = requirements.size;
            allocation.memoryTypeIndex = *memory_type;
            void* mapped{};
            if (allocate_memory(
                    device, &allocation, nullptr,
                    &resource.memories[eye]) != VK_SUCCESS ||
                bind_memory(
                    device, resource.buffers[eye],
                    resource.memories[eye], 0) != VK_SUCCESS ||
                map_memory(
                    device, resource.memories[eye], 0, block_size,
                    0, &mapped) != VK_SUCCESS ||
                mapped == nullptr) {
                cleanup();
                return nullptr;
            }
            resource.mapped[eye] = static_cast<std::byte*>(mapped);
        }

        std::unordered_map<VkDescriptorType, uint32_t> descriptor_counts{};
        for (const auto& binding : layout->second.bindings) {
            if (binding.descriptorCount != 0) {
                descriptor_counts[binding.descriptorType] +=
                    binding.descriptorCount * 2U;
            }
        }
        std::vector<VkDescriptorPoolSize> pool_sizes{};
        pool_sizes.reserve(descriptor_counts.size());
        for (const auto& [type, count] : descriptor_counts) {
            pool_sizes.push_back(VkDescriptorPoolSize{type, count});
        }
        if (pool_sizes.empty()) {
            cleanup();
            return nullptr;
        }
        VkDescriptorPoolCreateInfo pool_info{
            VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        pool_info.maxSets = 2;
        pool_info.poolSizeCount = static_cast<uint32_t>(pool_sizes.size());
        pool_info.pPoolSizes = pool_sizes.data();
        if ((layout->second.flags &
                VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT) !=
            0) {
            pool_info.flags |=
                VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT;
        }
        if (create_pool(
                device, &pool_info, nullptr,
                &resource.pool) != VK_SUCCESS) {
            cleanup();
            return nullptr;
        }
        const std::array layouts{set_layout, set_layout};
        VkDescriptorSetAllocateInfo set_info{
            VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        set_info.descriptorPool = resource.pool;
        set_info.descriptorSetCount = static_cast<uint32_t>(layouts.size());
        set_info.pSetLayouts = layouts.data();
        if (allocate_sets(
                device, &set_info, resource.sets.data()) != VK_SUCCESS) {
            cleanup();
            return nullptr;
        }
    }

    std::vector<VkCopyDescriptorSet> descriptor_copies{};
    descriptor_copies.reserve(layout->second.bindings.size() * 2U);
    for (const auto& binding : layout->second.bindings) {
        if (binding.descriptorCount == 0 ||
            (binding.descriptorType == VK_DESCRIPTOR_TYPE_SAMPLER &&
                binding.pImmutableSamplers != nullptr)) {
            continue;
        }
        for (const auto destination : resource.sets) {
            VkCopyDescriptorSet copy{
                VK_STRUCTURE_TYPE_COPY_DESCRIPTOR_SET};
            copy.srcSet = patch.source_set;
            copy.srcBinding = binding.binding;
            copy.dstSet = destination;
            copy.dstBinding = binding.binding;
            copy.descriptorCount = binding.descriptorCount;
            descriptor_copies.push_back(copy);
        }
    }
    update_sets(
        device, 0, nullptr,
        static_cast<uint32_t>(descriptor_copies.size()),
        descriptor_copies.data());

    std::array<VkDescriptorBufferInfo, 2> camera_infos{};
    std::array<VkWriteDescriptorSet, 2> camera_writes{};
    for (std::size_t eye{}; eye < resource.sets.size(); ++eye) {
        camera_infos[eye].buffer = resource.buffers[eye];
        camera_infos[eye].offset = 0;
        camera_infos[eye].range = block_size;
        camera_writes[eye].sType =
            VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        camera_writes[eye].dstSet = resource.sets[eye];
        camera_writes[eye].dstBinding = patch.binding;
        camera_writes[eye].dstArrayElement =
            patch.candidate.array_element;
        camera_writes[eye].descriptorCount = 1;
        camera_writes[eye].descriptorType = patch.descriptor_type;
        camera_writes[eye].pBufferInfo = &camera_infos[eye];
    }
    update_sets(
        device, static_cast<uint32_t>(camera_writes.size()),
        camera_writes.data(), 0, nullptr);

    resource.device = device;
    resource.candidate = patch.candidate;
    resource.bind_point = bind_point;
    resource.source_set = patch.source_set;
    resource.layout = set_layout;
    resource.source_generation =
        m_descriptor_generations[patch.source_set];
    resource.dynamic_offsets = std::move(private_dynamic_offsets);
    resource.camera_dynamic_offset = camera_dynamic_offset;
    resource.bound_slot = patch.eye & 1U;
    resource.source_snapshot = patch.original_bytes;
    resource.source_snapshot_valid = true;
    resource.camera_redirect_valid = true;
    for (auto* mapped : resource.mapped) {
        std::memcpy(mapped, patch.original_bytes.data(), block_size);
    }
    auto [inserted, success] = m_private_spass_resources.emplace(
        patch.candidate, std::move(resource));
    return success ? &inserted->second : nullptr;
}

bool VulkanCameraBindingProbe::refresh_private_spass_source_locked(
    PrivateSpassResource& resource) {
    constexpr auto block_size = PatchedCameraBlockState::kBlockSize;
    if (!resource.camera_redirect_valid ||
        !command_generation_live_locked(resource.candidate) ||
        resource.source_generation !=
            m_descriptor_generations[resource.source_set]) {
        resource.source_snapshot_valid = false;
        return false;
    }
    const auto buffer = m_buffers.find(resource.candidate.buffer);
    if (buffer == m_buffers.end() ||
        buffer->second.memory == VK_NULL_HANDLE ||
        buffer->second.memory_offset >
            std::numeric_limits<VkDeviceSize>::max() -
                resource.candidate.offset) {
        resource.source_snapshot_valid = false;
        return false;
    }
    const auto memory = m_memories.find(buffer->second.memory);
    if (memory == m_memories.end() ||
        memory->second.mapped_data == nullptr) {
        resource.source_snapshot_valid = false;
        return false;
    }
    const auto memory_offset =
        buffer->second.memory_offset + resource.candidate.offset;
    if (memory_offset < memory->second.mapped_offset ||
        memory_offset - memory->second.mapped_offset >
            memory->second.mapped_size ||
        block_size > memory->second.mapped_size -
                (memory_offset - memory->second.mapped_offset)) {
        resource.source_snapshot_valid = false;
        return false;
    }
    const auto address = reinterpret_cast<std::uintptr_t>(
        memory->second.mapped_data +
        (memory_offset - memory->second.mapped_offset));
    std::array<std::byte, block_size> current{};
    if (!guarded_read(address, current)) {
        resource.source_snapshot_valid = false;
        return false;
    }
    const CameraBlockKey block{
        resource.candidate.buffer, resource.candidate.offset};
    if (const auto previous = m_last_patched_camera_blocks.find(block);
        previous != m_last_patched_camera_blocks.end() &&
        previous->second.patched == current) {
        current = previous->second.original;
    }
    resource.source_snapshot = current;
    resource.source_snapshot_valid = true;
    for (auto* mapped : resource.mapped) {
        if (mapped == nullptr) {
            resource.source_snapshot_valid = false;
            return false;
        }
        std::memcpy(mapped, current.data(), block_size);
    }
    return true;
}

bool VulkanCameraBindingProbe::publish_private_spass_family_locked(
    const std::vector<PrivateCameraPatch>& patches,
    const std::unordered_set<CommandRef, CommandRefHash>& submitted_commands,
    uint32_t& participant_mask) {
    participant_mask = 0;
    if (patches.empty()) {
        return false;
    }
    struct Publication {
        PrivateSpassResource* resource{};
        const PrivateCameraPatch* patch{};
    };
    std::vector<Publication> publications{};
    for (auto& [_, resource] : m_private_spass_resources) {
        if (!resource.camera_redirect_valid ||
            !resource.source_snapshot_valid ||
            !command_generation_live_locked(resource.candidate) ||
            resource.source_generation !=
                m_descriptor_generations[resource.source_set]) {
            continue;
        }
        const auto candidate_info =
            m_frame_camera_candidates.find(resource.candidate);
        if (candidate_info == m_frame_camera_candidates.end()) {
            continue;
        }
        const CommandRef command{
            resource.candidate.command_buffer,
            resource.candidate.command_generation};
        if (candidate_info->second.last_submit_sequence != 0 &&
            !submitted_commands.contains(command)) {
            continue;
        }
        const auto patch = std::ranges::find_if(
            patches, [&](const PrivateCameraPatch& candidate) {
                return candidate.candidate.buffer ==
                        resource.candidate.buffer &&
                    candidate.candidate.offset ==
                        resource.candidate.offset;
            });
        if (patch == patches.end() ||
            resource.source_snapshot != patch->original_bytes ||
            patch->bytes.size() !=
                PatchedCameraBlockState::kBlockSize ||
            !std::ranges::all_of(
                resource.mapped,
                [](const std::byte* mapped) { return mapped != nullptr; })) {
            continue;
        }
        publications.push_back(Publication{&resource, &*patch});
        participant_mask |=
            resource.bind_point == VK_PIPELINE_BIND_POINT_GRAPHICS
            ? 1U
            : resource.bind_point == VK_PIPELINE_BIND_POINT_COMPUTE
                ? 2U
                : 0U;
    }
    if ((participant_mask & 0x3U) != 0x3U) {
        participant_mask = 0;
        return false;
    }
    // A descriptor slot is fixed when Detroit records each draw, but the same
    // executable command can be reused for either sequential eye. Publish the
    // current eye to both private slots so every draw in that recording sees
    // one coherent camera. Vulkan forbids resubmitting a non-simultaneous
    // command while it is still pending, so this cannot race a prior use.
    for (const auto& publication : publications) {
        for (auto* mapped : publication.resource->mapped) {
            std::memcpy(
                mapped, publication.patch->bytes.data(),
                PatchedCameraBlockState::kBlockSize);
        }
    }
    m_adjusted_eye.store(
        publications.front().patch->eye, std::memory_order_release);
    m_adjustment_sequence.fetch_add(1, std::memory_order_release);
    if (!m_logged_private_spass_publish) {
        std::ostringstream stream;
        stream
            << "Detroit verified sequential transaction published OpenXR camera bytes only to private graphics/compute S_PASS buffers"
            << " resources=" << publications.size()
            << " original_game_ubo=untouched";
        log::write(log::Level::Info, stream.str());
        m_logged_private_spass_publish = true;
    }
    return true;
}

void VulkanCameraBindingProbe::mirror_private_viewport_descriptor_updates_locked(
    VkDevice device,
    PFN_vkUpdateDescriptorSets update_descriptor_sets,
    uint32_t write_count,
    const VkWriteDescriptorSet* writes,
    uint32_t copy_count,
    const VkCopyDescriptorSet* copies) {
    if (device == VK_NULL_HANDLE || update_descriptor_sets == nullptr ||
        m_private_descriptor_generations.empty()) {
        return;
    }

    struct UpdatedRange {
        uint32_t binding{};
        uint32_t first_element{};
        uint32_t count{};
    };
    bool mirrored_non_camera{};
    bool invalidated_camera{};
    for (auto& generation : m_private_descriptor_generations) {
        if (generation.device != device ||
            generation.source_set == VK_NULL_HANDLE) {
            continue;
        }

        std::vector<UpdatedRange> non_camera_updates{};
        bool camera_updated{};
        const auto observe = [&](VkDescriptorSet destination,
                                 uint32_t binding,
                                 uint32_t first_element,
                                 uint32_t count) {
            if (destination != generation.source_set || count == 0) {
                return;
            }
            if (binding != generation.camera_binding ||
                generation.camera_array_element < first_element ||
                generation.camera_array_element - first_element >= count) {
                non_camera_updates.push_back(
                    UpdatedRange{binding, first_element, count});
                return;
            }

            camera_updated = true;
            const auto prefix_count =
                generation.camera_array_element - first_element;
            if (prefix_count != 0) {
                non_camera_updates.push_back(
                    UpdatedRange{binding, first_element, prefix_count});
            }
            const auto consumed = prefix_count + 1U;
            if (consumed < count) {
                non_camera_updates.push_back(UpdatedRange{
                    binding,
                    generation.camera_array_element + 1U,
                    count - consumed});
            }
        };
        if (writes != nullptr) {
            for (uint32_t index{}; index < write_count; ++index) {
                observe(
                    writes[index].dstSet, writes[index].dstBinding,
                    writes[index].dstArrayElement,
                    writes[index].descriptorCount);
            }
        }
        if (copies != nullptr) {
            for (uint32_t index{}; index < copy_count; ++index) {
                observe(
                    copies[index].dstSet, copies[index].dstBinding,
                    copies[index].dstArrayElement,
                    copies[index].descriptorCount);
            }
        }
        if (non_camera_updates.empty() && !camera_updated) {
            continue;
        }

        std::vector<VkCopyDescriptorSet> mirror_copies{};
        mirror_copies.reserve(
            non_camera_updates.size() * generation.sets.size());
        for (const auto& update : non_camera_updates) {
            for (const auto destination : generation.sets) {
                VkCopyDescriptorSet copy{
                    VK_STRUCTURE_TYPE_COPY_DESCRIPTOR_SET};
                copy.srcSet = generation.source_set;
                copy.srcBinding = update.binding;
                copy.srcArrayElement = update.first_element;
                copy.dstSet = destination;
                copy.dstBinding = update.binding;
                copy.dstArrayElement = update.first_element;
                copy.descriptorCount = update.count;
                mirror_copies.push_back(copy);
            }
        }
        if (!mirror_copies.empty()) {
            update_descriptor_sets(
                device, 0, nullptr,
                static_cast<uint32_t>(mirror_copies.size()),
                mirror_copies.data());
            mirrored_non_camera = true;
        }

        const auto current_generation =
            m_descriptor_generations[generation.source_set];
        generation.source_generation = current_generation;
        if (!camera_updated) {
            continue;
        }

        const auto descriptors =
            m_descriptor_sets.find(generation.source_set);
        const UniformBinding* camera{};
        if (descriptors != m_descriptor_sets.end()) {
            for (const auto& binding : descriptors->second.uniforms) {
                if (binding.binding == generation.camera_binding &&
                    binding.array_element ==
                        generation.camera_array_element) {
                    camera = &binding;
                    break;
                }
            }
        }
        const auto same_camera =
            generation.camera_redirect_valid && camera != nullptr &&
            camera->buffer == generation.source_buffer &&
            camera->offset == generation.camera_descriptor_offset &&
            camera->range == generation.camera_range &&
            camera->descriptor_type ==
                generation.camera_descriptor_type;
        if (same_camera) {
            continue;
        }

        // The copy/patch commands baked into an existing command buffer still
        // reference the old camera buffer. Point every already-bound clone
        // back at Detroit's live descriptor and disable its control magic;
        // the next command-buffer generation can build a new private route.
        std::vector<VkCopyDescriptorSet> camera_copies{};
        camera_copies.reserve(generation.sets.size());
        for (const auto destination : generation.sets) {
            VkCopyDescriptorSet copy{
                VK_STRUCTURE_TYPE_COPY_DESCRIPTOR_SET};
            copy.srcSet = generation.source_set;
            copy.srcBinding = generation.camera_binding;
            copy.srcArrayElement = generation.camera_array_element;
            copy.dstSet = destination;
            copy.dstBinding = generation.camera_binding;
            copy.dstArrayElement = generation.camera_array_element;
            copy.descriptorCount = 1;
            camera_copies.push_back(copy);
        }
        update_descriptor_sets(
            device, 0, nullptr,
            static_cast<uint32_t>(camera_copies.size()),
            camera_copies.data());
        generation.camera_redirect_valid = false;
        if (const auto buffers =
                m_private_buffers.find(generation.source_buffer);
            buffers != m_private_buffers.end() &&
            buffers->second.control_mapped != nullptr) {
            std::memset(
                buffers->second.control_mapped, 0,
                static_cast<std::size_t>(buffers->second.control_size));
        }
        for (auto& [_, bindings] : m_private_bound_cameras) {
            for (auto& binding : bindings) {
                if (!binding.private_spass &&
                    binding.patch.source_set == generation.source_set &&
                    binding.patch.source_buffer ==
                        generation.source_buffer) {
                    binding.patch.source_buffer = VK_NULL_HANDLE;
                }
            }
        }
        invalidated_camera = true;
    }

    if (mirrored_non_camera &&
        !m_logged_private_viewport_descriptor_refresh) {
        log::write(
            log::Level::Info,
            "Detroit private viewport clone mirrored a live non-camera descriptor update");
        m_logged_private_viewport_descriptor_refresh = true;
    }
    if (invalidated_camera &&
        !m_logged_private_viewport_camera_rewrite) {
        log::write(
            log::Level::Warning,
            "Detroit private viewport redirect fell back to the live game descriptor after its camera binding changed");
        m_logged_private_viewport_camera_rewrite = true;
    }
}

void VulkanCameraBindingProbe::mirror_private_spass_descriptor_updates_locked(
    VkDevice device,
    PFN_vkUpdateDescriptorSets update_descriptor_sets,
    uint32_t write_count,
    const VkWriteDescriptorSet* writes,
    uint32_t copy_count,
    const VkCopyDescriptorSet* copies) {
    if (device == VK_NULL_HANDLE || update_descriptor_sets == nullptr ||
        m_private_spass_resources.empty()) {
        return;
    }
    bool mirrored_non_camera{};
    bool invalidated_camera{};
    for (auto& [_, resource] : m_private_spass_resources) {
        if (resource.device != device ||
            resource.source_set == VK_NULL_HANDLE) {
            continue;
        }
        struct UpdatedRange {
            uint32_t binding{};
            uint32_t first_element{};
            uint32_t count{};
        };
        std::vector<UpdatedRange> non_camera_updates{};
        bool camera_updated{};
        const auto observe = [&](VkDescriptorSet destination,
                                 uint32_t binding,
                                 uint32_t first_element,
                                 uint32_t count) {
            if (destination != resource.source_set || count == 0) {
                return;
            }
            if (binding != resource.candidate.binding ||
                resource.candidate.array_element < first_element ||
                resource.candidate.array_element - first_element >= count) {
                non_camera_updates.push_back(
                    UpdatedRange{binding, first_element, count});
                return;
            }

            camera_updated = true;
            const auto prefix_count =
                resource.candidate.array_element - first_element;
            if (prefix_count != 0) {
                non_camera_updates.push_back(
                    UpdatedRange{binding, first_element, prefix_count});
            }
            const auto consumed = prefix_count + 1U;
            if (consumed < count) {
                non_camera_updates.push_back(UpdatedRange{
                    binding,
                    resource.candidate.array_element + 1U,
                    count - consumed});
            }
        };
        if (writes != nullptr) {
            for (uint32_t index{}; index < write_count; ++index) {
                observe(
                    writes[index].dstSet, writes[index].dstBinding,
                    writes[index].dstArrayElement,
                    writes[index].descriptorCount);
            }
        }
        if (copies != nullptr) {
            for (uint32_t index{}; index < copy_count; ++index) {
                observe(
                    copies[index].dstSet, copies[index].dstBinding,
                    copies[index].dstArrayElement,
                    copies[index].descriptorCount);
            }
        }
        if (non_camera_updates.empty() && !camera_updated) {
            continue;
        }
        std::vector<VkCopyDescriptorSet> mirror_copies{};
        mirror_copies.reserve(non_camera_updates.size() * 2U);
        for (const auto& update : non_camera_updates) {
            for (const auto destination : resource.sets) {
                VkCopyDescriptorSet copy{
                    VK_STRUCTURE_TYPE_COPY_DESCRIPTOR_SET};
                copy.srcSet = resource.source_set;
                copy.srcBinding = update.binding;
                copy.srcArrayElement = update.first_element;
                copy.dstSet = destination;
                copy.dstBinding = update.binding;
                copy.dstArrayElement = update.first_element;
                copy.descriptorCount = update.count;
                mirror_copies.push_back(copy);
            }
        }
        if (!mirror_copies.empty()) {
            update_descriptor_sets(
                device, 0, nullptr,
                static_cast<uint32_t>(mirror_copies.size()),
                mirror_copies.data());
            mirrored_non_camera = true;
        }
        resource.source_generation =
            m_descriptor_generations[resource.source_set];
        if (!camera_updated) {
            continue;
        }

        const auto descriptors = m_descriptor_sets.find(resource.source_set);
        const UniformBinding* camera{};
        if (descriptors != m_descriptor_sets.end()) {
            for (const auto& binding : descriptors->second.uniforms) {
                if (binding.binding == resource.candidate.binding &&
                    binding.array_element ==
                        resource.candidate.array_element &&
                    binding.descriptor_type != VK_DESCRIPTOR_TYPE_MAX_ENUM) {
                    camera = &binding;
                    break;
                }
            }
        }
        const auto offset_valid = camera != nullptr &&
            camera->offset <= std::numeric_limits<VkDeviceSize>::max() -
                resource.camera_dynamic_offset;
        const auto same_camera =
            resource.camera_redirect_valid && offset_valid &&
            camera->buffer == resource.candidate.buffer &&
            camera->offset + resource.camera_dynamic_offset ==
                resource.candidate.offset &&
            camera->range == resource.candidate.range;
        if (same_camera) {
            continue;
        }

        // Existing commands still bind these private sets. If Detroit changes
        // the attributed camera descriptor, copy its live descriptor back so
        // the command remains byte-for-byte equivalent to the game and disable
        // stereo for this recording rather than retaining stale private data.
        std::array<VkCopyDescriptorSet, 2> camera_copies{};
        for (std::size_t eye{}; eye < camera_copies.size(); ++eye) {
            camera_copies[eye].sType =
                VK_STRUCTURE_TYPE_COPY_DESCRIPTOR_SET;
            camera_copies[eye].srcSet = resource.source_set;
            camera_copies[eye].srcBinding = resource.candidate.binding;
            camera_copies[eye].srcArrayElement =
                resource.candidate.array_element;
            camera_copies[eye].dstSet = resource.sets[eye];
            camera_copies[eye].dstBinding = resource.candidate.binding;
            camera_copies[eye].dstArrayElement =
                resource.candidate.array_element;
            camera_copies[eye].descriptorCount = 1;
        }
        update_descriptor_sets(
            device, 0, nullptr,
            static_cast<uint32_t>(camera_copies.size()),
            camera_copies.data());
        resource.camera_redirect_valid = false;
        resource.source_snapshot_valid = false;
        invalidated_camera = true;
    }

    if (mirrored_non_camera &&
        !m_logged_private_spass_descriptor_refresh) {
        log::write(
            log::Level::Info,
            "Detroit private S_PASS clone mirrored a live non-camera descriptor update");
        m_logged_private_spass_descriptor_refresh = true;
    }
    if (invalidated_camera &&
        !m_logged_private_spass_camera_rewrite) {
        log::write(
            log::Level::Warning,
            "Detroit private S_PASS redirect fell back to the live game descriptor after its camera binding changed");
        m_logged_private_spass_camera_rewrite = true;
    }
}

bool VulkanCameraBindingProbe::bind_private_camera_command(
    VkDevice device,
    VkPhysicalDevice physical_device,
    PFN_vkGetPhysicalDeviceMemoryProperties get_memory_properties,
    PFN_vkGetDeviceProcAddr get_device_proc_addr,
    PFN_vkCmdBindDescriptorSets bind_descriptor_sets,
    VkCommandBuffer command_buffer,
    VkPipelineBindPoint pipeline_bind_point) {
    if (!m_enabled.load(std::memory_order_acquire) ||
        !m_synchronized_stereo.load(std::memory_order_acquire) ||
        m_same_frame_stereo.load(std::memory_order_acquire) ||
        bind_descriptor_sets == nullptr ||
        (pipeline_bind_point != VK_PIPELINE_BIND_POINT_GRAPHICS &&
            pipeline_bind_point != VK_PIPELINE_BIND_POINT_COMPUTE)) {
        return false;
    }
    const auto openxr = m_openxr.load(std::memory_order_acquire);
    if (openxr == nullptr) {
        return false;
    }

    std::scoped_lock lock{m_mutex};
    const auto command = m_command_states.find(command_buffer);
    if (command == m_command_states.end() || command->second.generation == 0) {
        return false;
    }
    const auto active_pipeline =
        pipeline_bind_point == VK_PIPELINE_BIND_POINT_GRAPHICS
        ? command->second.pipeline
        : command->second.compute_pipeline;
    const auto viewport_producer =
        pipeline_bind_point == VK_PIPELINE_BIND_POINT_COMPUTE &&
        m_viewport_matrix_producer_pipelines.contains(active_pipeline);
    if (viewport_producer) {
        if (m_recording_patched_compute_commands.contains(command_buffer)) {
            // Only the replay-verified producer dispatch is redirected.
            return false;
        }
        auto patch = prepare_private_viewport_patch_locked(command_buffer);
        if (!patch.has_value()) {
            return false;
        }
        constexpr auto partition_size =
            kViewportBufferSize / kViewportPartitionCount;
        if (patch->range != partition_size ||
            patch->effective_offset % partition_size != 0 ||
            patch->effective_offset / partition_size >=
                kViewportPartitionCount) {
            return false;
        }
        const auto constants_slot = static_cast<uint32_t>(
            patch->effective_offset / partition_size);
        // Detroit rotates three viewport partitions. Give every partition its
        // own backing buffer so frame N+2 cannot overwrite a resource still
        // read by frame N merely because both slots had the same parity.
        const auto buffer_slot = constants_slot;
        if (patch->effective_offset > patch->source_buffer_size ||
            patch->range >
                patch->source_buffer_size - patch->effective_offset ||
            !ensure_private_buffer_pair_locked(
                device, physical_device, get_memory_properties,
                get_device_proc_addr, patch->source_buffer)) {
            if (!m_logged_private_descriptor_fallback) {
                log::write(
                    log::Level::Warning,
                    "Detroit private viewport buffer was unavailable; preserving the original matrix-producer descriptor set");
                m_logged_private_descriptor_fallback = true;
            }
            return false;
        }
        auto* generation = ensure_private_descriptor_generation_locked(
            device, get_device_proc_addr, *patch);
        const auto private_buffers =
            m_private_buffers.find(patch->source_buffer);
        if (generation == nullptr ||
            private_buffers == m_private_buffers.end() ||
            private_buffers->second.buffers[buffer_slot] == VK_NULL_HANDLE ||
            private_buffers->second.control_mapped == nullptr ||
            !record_gpu_viewport_patch_locked(
                device, get_device_proc_addr, bind_descriptor_sets,
                command_buffer, *patch, buffer_slot)) {
            if (!m_logged_private_descriptor_fallback) {
                log::write(
                    log::Level::Warning,
                    "Detroit private GPU viewport copy/patch was rejected; preserving the original matrix-producer set");
                m_logged_private_descriptor_fallback = true;
            }
            return false;
        }

        const auto replacement = generation->sets[buffer_slot];
        bind_descriptor_sets(
            command_buffer, pipeline_bind_point, patch->pipeline_layout,
            patch->set_index, 1, &replacement,
            static_cast<uint32_t>(patch->dynamic_offsets.size()),
            patch->dynamic_offsets.data());
        m_private_bound_cameras[command_buffer].push_back(
            PrivateBoundCamera{
                *patch,
                command->second.generation,
                buffer_slot,
                constants_slot,
                pipeline_bind_point,
                false,
                true});
        m_recording_patched_compute_commands.insert(command_buffer);
        if (!m_logged_private_descriptor_ready) {
            std::ostringstream stream;
            stream
                << "Detroit verified sequential mode redirected the exact normal matrix producer through a synchronized private viewport-control buffer"
                << " set=" << patch->set_index
                << " binding=" << patch->binding
                << " range=" << patch->range
                << " constants_slot=" << constants_slot;
            log::write(log::Level::Info, stream.str());
            m_logged_private_descriptor_ready = true;
        }
        if (!m_logged_viewport_matrix_patch) {
            log::write(
                log::Level::Info,
                "Detroit verified sequential mode stored pose/FOV only in unused fields of private viewport record 0; the replacement producer applies that camera coherently to every perspective world matrix and leaves original game buffers untouched");
            m_logged_viewport_matrix_patch = true;
        }
        return true;
    }

    // The installed Steam build consumes set 0/binding 54 on a graphics
    // producer path distinct from the exact world-mesh shader pipeline. The
    // descriptor shape and live CameraSystem bytes below identify that route;
    // compute remains restricted to its capture-verified pipeline.
    const auto eligible_spass_route =
        pipeline_bind_point == VK_PIPELINE_BIND_POINT_GRAPHICS ||
        m_world_compute_pipelines.contains(active_pipeline);
    if (!eligible_spass_route) {
        return false;
    }
    auto patch = prepare_private_camera_patch_locked(
        command_buffer, pipeline_bind_point);
    if (!patch.has_value()) {
        return false;
    }
    auto* resource = ensure_private_spass_resource_locked(
        device, physical_device, get_memory_properties,
        get_device_proc_addr, *patch, pipeline_bind_point);
    if (resource == nullptr || !resource->camera_redirect_valid ||
        resource->bound_slot >= resource->sets.size() ||
        resource->sets[resource->bound_slot] == VK_NULL_HANDLE) {
        if (!m_logged_private_spass_fallback) {
            log::write(
                log::Level::Warning,
                "Detroit private S_PASS allocation or descriptor clone was rejected; preserving the original world-camera descriptor");
            m_logged_private_spass_fallback = true;
        }
        return false;
    }
    const auto replacement = resource->sets[resource->bound_slot];
    bind_descriptor_sets(
        command_buffer, pipeline_bind_point, patch->pipeline_layout,
        patch->set_index, 1, &replacement,
        static_cast<uint32_t>(resource->dynamic_offsets.size()),
        resource->dynamic_offsets.data());
    auto& private_bindings = m_private_bound_cameras[command_buffer];
    const PrivateBoundCamera active_binding{
        *patch,
        command->second.generation,
        resource->bound_slot,
        0,
        pipeline_bind_point,
        true,
        true};
    const auto reusable = std::ranges::find_if(
        private_bindings, [&](const PrivateBoundCamera& binding) {
            return binding.private_spass && !binding.restore_pending &&
                binding.command_generation == command->second.generation &&
                binding.bind_point == pipeline_bind_point &&
                binding.patch.candidate == patch->candidate;
        });
    if (reusable == private_bindings.end()) {
        private_bindings.push_back(active_binding);
    } else {
        *reusable = active_binding;
    }
    if (!m_logged_private_spass_ready) {
        std::ostringstream stream;
        stream
            << "Detroit verified sequential mode bound a private left/right S_PASS camera block"
            << " bind_point="
            << (pipeline_bind_point == VK_PIPELINE_BIND_POINT_GRAPHICS
                    ? "graphics"
                    : "compute")
            << " set=" << patch->set_index
            << " binding=" << patch->binding
            << " descriptor_slot=" << resource->bound_slot
            << " source_game_ubo=read_only";
        log::write(log::Level::Info, stream.str());
        m_logged_private_spass_ready = true;
    }
    return true;
}

bool VulkanCameraBindingProbe::restore_private_camera_command(
    PFN_vkCmdBindDescriptorSets bind_descriptor_sets,
    VkCommandBuffer command_buffer,
    VkPipelineBindPoint pipeline_bind_point) {
    if (bind_descriptor_sets == nullptr ||
        command_buffer == VK_NULL_HANDLE ||
        (pipeline_bind_point != VK_PIPELINE_BIND_POINT_GRAPHICS &&
            pipeline_bind_point != VK_PIPELINE_BIND_POINT_COMPUTE)) {
        return false;
    }
    std::scoped_lock lock{m_mutex};
    const auto bindings = m_private_bound_cameras.find(command_buffer);
    if (bindings == m_private_bound_cameras.end()) {
        return false;
    }
    const auto command = m_command_states.find(command_buffer);
    if (command == m_command_states.end()) {
        return false;
    }
    const auto binding = std::find_if(
        bindings->second.rbegin(), bindings->second.rend(),
        [&](const PrivateBoundCamera& candidate) {
            return candidate.restore_pending &&
                candidate.bind_point == pipeline_bind_point &&
                candidate.command_generation ==
                    command->second.generation;
        });
    if (binding == bindings->second.rend()) {
        return false;
    }
    const auto& patch = binding->patch;
    bind_descriptor_sets(
        command_buffer,
        pipeline_bind_point,
        patch.pipeline_layout,
        patch.set_index,
        1,
        &patch.source_set,
        static_cast<uint32_t>(patch.dynamic_offsets.size()),
        patch.dynamic_offsets.data());
    binding->restore_pending = false;
    return true;
}

void VulkanCameraBindingProbe::release_private_resources(
    VkDevice device,
    PFN_vkGetDeviceProcAddr get_device_proc_addr) {
    if (device == VK_NULL_HANDLE || get_device_proc_addr == nullptr) {
        return;
    }
    const auto destroy_pool =
        reinterpret_cast<PFN_vkDestroyDescriptorPool>(
            get_device_proc_addr(device, "vkDestroyDescriptorPool"));
    const auto destroy_buffer =
        reinterpret_cast<PFN_vkDestroyBuffer>(
            get_device_proc_addr(device, "vkDestroyBuffer"));
    const auto free_memory =
        reinterpret_cast<PFN_vkFreeMemory>(
            get_device_proc_addr(device, "vkFreeMemory"));
    const auto unmap_memory =
        reinterpret_cast<PFN_vkUnmapMemory>(
            get_device_proc_addr(device, "vkUnmapMemory"));
    const auto destroy_pipeline =
        reinterpret_cast<PFN_vkDestroyPipeline>(
            get_device_proc_addr(device, "vkDestroyPipeline"));
    const auto destroy_shader_module =
        reinterpret_cast<PFN_vkDestroyShaderModule>(
            get_device_proc_addr(device, "vkDestroyShaderModule"));
    const auto destroy_pipeline_layout =
        reinterpret_cast<PFN_vkDestroyPipelineLayout>(
            get_device_proc_addr(device, "vkDestroyPipelineLayout"));
    const auto destroy_descriptor_set_layout =
        reinterpret_cast<PFN_vkDestroyDescriptorSetLayout>(
            get_device_proc_addr(device, "vkDestroyDescriptorSetLayout"));
    std::scoped_lock lock{m_mutex};
    if (destroy_pool != nullptr) {
        for (const auto& generation : m_private_descriptor_generations) {
            if (generation.device == device &&
                generation.pool != VK_NULL_HANDLE) {
                destroy_pool(device, generation.pool, nullptr);
            }
        }
        for (const auto& [_, pair] : m_private_buffers) {
            if (pair.device == device &&
                pair.patch_descriptor_pool != VK_NULL_HANDLE) {
                destroy_pool(
                    device, pair.patch_descriptor_pool, nullptr);
            }
        }
        for (const auto& [_, resource] : m_private_spass_resources) {
            if (resource.device == device &&
                resource.pool != VK_NULL_HANDLE) {
                destroy_pool(device, resource.pool, nullptr);
            }
        }
        for (const auto& resource : m_retired_private_spass_resources) {
            if (resource.device == device &&
                resource.pool != VK_NULL_HANDLE) {
                destroy_pool(device, resource.pool, nullptr);
            }
        }
    }
    if (destroy_buffer != nullptr && free_memory != nullptr) {
        for (const auto& [source, pair] : m_private_buffers) {
            if (pair.device != device) {
                continue;
            }
            if (pair.control_mapped != nullptr &&
                pair.control_memory != VK_NULL_HANDLE &&
                unmap_memory != nullptr) {
                unmap_memory(device, pair.control_memory);
            }
            if (pair.control_buffer != VK_NULL_HANDLE) {
                destroy_buffer(
                    device, pair.control_buffer, nullptr);
            }
            if (pair.control_memory != VK_NULL_HANDLE) {
                free_memory(
                    device, pair.control_memory, nullptr);
            }
            for (std::size_t eye{}; eye < pair.buffers.size(); ++eye) {
                if (pair.buffers[eye] != VK_NULL_HANDLE) {
                    destroy_buffer(device, pair.buffers[eye], nullptr);
                }
                if (pair.memories[eye] != VK_NULL_HANDLE) {
                    free_memory(device, pair.memories[eye], nullptr);
                }
            }
        }
        const auto release_spass_buffers = [&](const auto& resource) {
            if (resource.device != device) {
                return;
            }
            for (std::size_t eye{}; eye < resource.buffers.size(); ++eye) {
                if (resource.mapped[eye] != nullptr &&
                    resource.memories[eye] != VK_NULL_HANDLE &&
                    unmap_memory != nullptr) {
                    unmap_memory(device, resource.memories[eye]);
                }
                if (resource.buffers[eye] != VK_NULL_HANDLE) {
                    destroy_buffer(device, resource.buffers[eye], nullptr);
                }
                if (resource.memories[eye] != VK_NULL_HANDLE) {
                    free_memory(device, resource.memories[eye], nullptr);
                }
            }
        };
        for (const auto& [_, resource] : m_private_spass_resources) {
            release_spass_buffers(resource);
        }
        for (const auto& resource : m_retired_private_spass_resources) {
            release_spass_buffers(resource);
        }
    }
    std::erase_if(
        m_private_descriptor_generations,
        [device](const auto& generation) {
            return generation.device == device;
        });
    std::erase_if(
        m_private_buffers,
        [device](const auto& entry) {
            return entry.second.device == device;
        });
    std::erase_if(
        m_private_spass_resources,
        [device](const auto& entry) {
            return entry.second.device == device;
        });
    std::erase_if(
        m_retired_private_spass_resources,
        [device](const auto& resource) {
            return resource.device == device;
        });
    if (m_gpu_viewport_patch.device == device) {
        if (destroy_pipeline != nullptr &&
            m_gpu_viewport_patch.pipeline != VK_NULL_HANDLE) {
            destroy_pipeline(
                device, m_gpu_viewport_patch.pipeline, nullptr);
        }
        if (destroy_shader_module != nullptr &&
            m_gpu_viewport_patch.shader_module != VK_NULL_HANDLE) {
            destroy_shader_module(
                device, m_gpu_viewport_patch.shader_module, nullptr);
        }
        if (destroy_pipeline_layout != nullptr &&
            m_gpu_viewport_patch.pipeline_layout != VK_NULL_HANDLE) {
            destroy_pipeline_layout(
                device, m_gpu_viewport_patch.pipeline_layout, nullptr);
        }
        if (destroy_descriptor_set_layout != nullptr &&
            m_gpu_viewport_patch.descriptor_set_layout !=
                VK_NULL_HANDLE) {
            destroy_descriptor_set_layout(
                device,
                m_gpu_viewport_patch.descriptor_set_layout, nullptr);
        }
        m_gpu_viewport_patch = {};
    }
}

void VulkanCameraBindingProbe::capture_exact_camera_candidates_locked(
    VkCommandBuffer command_buffer,
    const CommandState& command,
    bool report_graphics_miss) {
    if (!m_synchronized_stereo.load(std::memory_order_relaxed)) {
        return;
    }
    if (command.generation == 0) {
        return;
    }

    const auto capture_bound_state = [&](
        VkPipelineBindPoint bind_point,
        VkPipeline pipeline,
        const auto& descriptor_sets,
        const auto& dynamic_offsets) {
        const auto graphics = bind_point == VK_PIPELINE_BIND_POINT_GRAPHICS;
        if (pipeline == VK_NULL_HANDLE) {
            return;
        }

        const auto verified_pipeline = graphics
            ? m_world_graphics_pipelines.contains(pipeline)
            : m_world_compute_pipelines.contains(pipeline);
        // Compute publication remains SHA-gated. In the installed Steam build,
        // however, the authoritative graphics set 0/binding 54 producer is
        // deliberately separate from the exact world-mesh pipeline. Its exact
        // slot, 4 KiB range, retail buffer size, camera arena, desktop extent,
        // live CameraSystem bytes, and coherent submit family are the bounded
        // fail-closed gate instead.
        if (!graphics && !verified_pipeline) {
            return;
        }

        bool captured_candidate{};
        for (const auto& [set_index, descriptor_set] : descriptor_sets) {
            const auto descriptor_it = m_descriptor_sets.find(descriptor_set);
            if (descriptor_it == m_descriptor_sets.end()) {
                continue;
            }
            for (const auto& uniform : descriptor_it->second.uniforms) {
                const auto exact_shape =
                    uniform_descriptor_type(uniform.descriptor_type) &&
                    retail_camera_binding(
                        bind_point, set_index, uniform.binding) &&
                    uniform.array_element == 0 && uniform.range == 4096;
                if (!exact_shape) {
                    continue;
                }
                const auto tracked_buffer = m_buffers.find(uniform.buffer);
                if (tracked_buffer == m_buffers.end() ||
                    tracked_buffer->second.size !=
                        kRetailCameraBufferSize) {
                    continue;
                }
                VkDeviceSize effective_offset = uniform.offset;
                if (uniform.dynamic) {
                    const auto offsets_it = dynamic_offsets.find(set_index);
                    if (offsets_it == dynamic_offsets.end()) {
                        continue;
                    }
                    const auto offset_it = offsets_it->second.find(
                        dynamic_offset_key(
                            uniform.binding, uniform.array_element));
                    if (offset_it == offsets_it->second.end() ||
                        effective_offset >
                            std::numeric_limits<VkDeviceSize>::max() -
                                offset_it->second) {
                        continue;
                    }
                    effective_offset += offset_it->second;
                }
                const auto partition_offset =
                    effective_offset % kFramePartitionSize;
                if (partition_offset < kCameraArenaBegin ||
                    partition_offset >= kCameraArenaEnd) {
                    continue;
                }

                const CandidateKey key{
                    command_buffer,
                    command.generation,
                    graphics ? command.render_pass : VK_NULL_HANDLE,
                    graphics ? command.framebuffer : VK_NULL_HANDLE,
                    pipeline,
                    descriptor_set,
                    uniform.buffer,
                    effective_offset,
                    uniform.range,
                    set_index,
                    uniform.binding,
                    uniform.array_element,
                };
                const auto [candidate_it, inserted] =
                    m_frame_camera_candidates.try_emplace(key);
                auto& candidate = candidate_it->second;
                candidate.extent =
                    graphics ? command.extent : VkExtent2D{};
                ++candidate.uses;
                candidate.indexed = false;
                candidate.bind_point = bind_point;
                m_candidate_buffers.insert(uniform.buffer);
                if (graphics && inserted) {
                    ++m_exact_world_graphics_candidate_captures;
                }
                captured_candidate = true;
            }
        }
        if (graphics && verified_pipeline && !captured_candidate &&
            report_graphics_miss &&
            pipeline_layout_has_camera_slot_locked(
                command.pipeline_layout,
                VK_PIPELINE_BIND_POINT_GRAPHICS)) {
            std::vector<std::pair<uint32_t, VkDescriptorSet>> sorted_sets{
                descriptor_sets.begin(), descriptor_sets.end()};
            std::ranges::sort(
                sorted_sets,
                {},
                &std::pair<uint32_t, VkDescriptorSet>::first);

            std::size_t rejection_signature{};
            const auto fold = [&](std::uintptr_t value) {
                rejection_signature =
                    hash_combine(rejection_signature, value);
            };
            std::ostringstream stream;
            stream
                << "Detroit verified Steam world draw has no captured set 0/binding 54 S_PASS camera block"
                << " command_buffer=0x" << std::hex
                << handle_value(command_buffer) << std::dec
                << " generation=" << command.generation
                << " exact_world_draws=" << m_exact_world_graphics_draws
                << " captured_graphics_candidates="
                << m_exact_world_graphics_candidate_captures
                << " bound_sets=[";
            bool first = true;
            for (const auto& [set_index, descriptor_set] : sorted_sets) {
                fold(set_index);
                if (!first) {
                    stream << ',';
                }
                first = false;
                stream << set_index << "=0x" << std::hex
                       << handle_value(descriptor_set) << std::dec;
            }
            stream << "] camera_descriptors=[";
            first = true;
            bool steam_slot_present{};
            bool steamless_alias_present{};
            for (const auto& [set_index, descriptor_set] : sorted_sets) {
                if (const auto descriptors = m_descriptor_sets.find(descriptor_set);
                    descriptors != m_descriptor_sets.end()) {
                    for (const auto& uniform : descriptors->second.uniforms) {
                        if (uniform.range != 4096 ||
                            (uniform.binding != 53 &&
                                uniform.binding != 54)) {
                            continue;
                        }
                        if (!first) {
                            stream << ',';
                        }
                        first = false;
                        const auto steam_slot =
                            set_index == 0 && uniform.binding == 54;
                        const auto steamless_alias =
                            set_index == 2 && uniform.binding == 53;
                        steam_slot_present |= steam_slot;
                        steamless_alias_present |= steamless_alias;
                        fold(set_index);
                        fold(uniform.binding);
                        fold(static_cast<std::uintptr_t>(uniform.range));
                        fold(static_cast<std::uintptr_t>(uniform.descriptor_type));
                        fold(uniform.dynamic ? 1U : 0U);
                        stream << "set=" << set_index
                               << " binding=" << uniform.binding
                               << " range=" << uniform.range
                               << " type="
                               << static_cast<uint32_t>(uniform.descriptor_type)
                               << " base=" << uniform.offset;
                        std::optional<uint32_t> dynamic_offset{};
                        if (uniform.dynamic) {
                            stream << " dynamic=";
                            const auto set_offsets =
                                dynamic_offsets.find(set_index);
                            if (set_offsets == dynamic_offsets.end()) {
                                stream << "missing";
                                fold(std::numeric_limits<uint32_t>::max());
                            } else {
                                const auto offset =
                                    set_offsets->second.find(
                                        dynamic_offset_key(
                                            uniform.binding,
                                            uniform.array_element));
                                if (offset == set_offsets->second.end()) {
                                    stream << "missing";
                                    fold(std::numeric_limits<uint32_t>::max());
                                } else {
                                    stream << offset->second;
                                    dynamic_offset = offset->second;
                                    fold(offset->second);
                                }
                            }
                        }
                        if (const auto buffer = m_buffers.find(uniform.buffer);
                            buffer != m_buffers.end()) {
                            stream << " buffer_size="
                                   << buffer->second.size;
                            fold(static_cast<std::uintptr_t>(
                                buffer->second.size));
                        } else {
                            stream << " buffer=untracked";
                            fold(0);
                        }
                        if (steamless_alias) {
                            stream << " verdict=ignored-steamless-auxiliary-alias";
                        } else if (!steam_slot) {
                            stream << " verdict=wrong-steam-slot";
                        } else if (!uniform_descriptor_type(
                                       uniform.descriptor_type)) {
                            stream << " verdict=wrong-descriptor-type";
                        } else if (uniform.array_element != 0) {
                            stream << " verdict=wrong-array-element";
                        } else if (uniform.dynamic && !dynamic_offset) {
                            stream << " verdict=missing-dynamic-offset";
                        } else {
                            auto effective_offset = uniform.offset;
                            if (dynamic_offset &&
                                effective_offset <=
                                    std::numeric_limits<VkDeviceSize>::max() -
                                        *dynamic_offset) {
                                effective_offset += *dynamic_offset;
                            }
                            stream << " effective=" << effective_offset
                                   << " partition_offset="
                                   << (effective_offset % kFramePartitionSize)
                                   << " verdict=buffer-or-camera-arena-mismatch";
                        }
                    }
                }
            }
            fold(steam_slot_present ? 1U : 0U);
            fold(steamless_alias_present ? 1U : 0U);
            stream << "] steam_slot_present=" << steam_slot_present
                   << " steamless_alias_present="
                   << steamless_alias_present;

            const auto changed =
                !m_logged_world_graphics_descriptor_miss ||
                rejection_signature !=
                    m_last_world_graphics_descriptor_miss_signature;
            if (changed && m_world_graphics_descriptor_miss_logs < 4) {
                log::write(log::Level::Warning, stream.str());
                m_logged_world_graphics_descriptor_miss = true;
                ++m_world_graphics_descriptor_miss_logs;
                m_last_world_graphics_descriptor_miss_signature =
                    rejection_signature;
            }
        }
    };

    capture_bound_state(
        VK_PIPELINE_BIND_POINT_GRAPHICS,
        command.pipeline,
        command.descriptor_sets,
        command.dynamic_offsets);
    capture_bound_state(
        VK_PIPELINE_BIND_POINT_COMPUTE,
        command.compute_pipeline,
        command.compute_descriptor_sets,
        command.compute_dynamic_offsets);
}

void VulkanCameraBindingProbe::on_dispatch(
    VkCommandBuffer command_buffer) {
    if (!m_enabled.load(std::memory_order_acquire) ||
        command_buffer == VK_NULL_HANDLE) {
        return;
    }
    std::scoped_lock lock{m_mutex};
    if (const auto command = m_command_states.find(command_buffer);
        command != m_command_states.end()) {
        capture_exact_camera_candidates_locked(
            command_buffer, command->second);
    }
}

void VulkanCameraBindingProbe::on_draw(VkCommandBuffer command_buffer, bool indexed) {
    if (!m_enabled.load(std::memory_order_acquire) || command_buffer == VK_NULL_HANDLE) {
        return;
    }
    const auto exact_sequential_capture =
        m_synchronized_stereo.load(std::memory_order_relaxed);
    const auto diagnostic_sample =
        m_diagnostic_tracing.load(std::memory_order_relaxed) && consume_draw_budget(m_draw_budget);
    if (!exact_sequential_capture && !diagnostic_sample) {
        return;
    }

    std::scoped_lock lock{m_mutex};
    const auto command_it = m_command_states.find(command_buffer);
    if (command_it == m_command_states.end() ||
        command_it->second.pipeline == VK_NULL_HANDLE) {
        return;
    }

    const auto& command = command_it->second;
    if (exact_sequential_capture) {
        // The verified world draw can first appear minutes after startup.
        // Exact retail S_PASS capture must not expire with diagnostic sampling.
        if (m_world_graphics_pipelines.contains(command.pipeline)) {
            ++m_exact_world_graphics_draws;
        }
        // The exact world-mesh layout does not own the retail set 0/binding 54
        // camera descriptor; that producer is captured independently.
        capture_exact_camera_candidates_locked(
            command_buffer, command, false);
    }
    if (!diagnostic_sample) {
        return;
    }
    if (command.render_pass == VK_NULL_HANDLE) {
        return;
    }

    for (const auto& [set_index, descriptor_set] : command.descriptor_sets) {
        const auto descriptor_it = m_descriptor_sets.find(descriptor_set);
        if (descriptor_it == m_descriptor_sets.end()) {
            continue;
        }
        for (const auto& uniform : descriptor_it->second.uniforms) {
            // Camera uniforms are normally compact. Keep larger material or
            // scene tables visible only up to a bounded, useful range.
            if (uniform.range < 64 || uniform.range > 16384) {
                continue;
            }
            VkDeviceSize effective_offset = uniform.offset;
            if (uniform.dynamic) {
                const auto offsets_it = command.dynamic_offsets.find(set_index);
                if (offsets_it == command.dynamic_offsets.end()) {
                    continue;
                }
                const auto offset_it = offsets_it->second.find(dynamic_offset_key(uniform.binding, uniform.array_element));
                if (offset_it == offsets_it->second.end() ||
                    effective_offset > std::numeric_limits<VkDeviceSize>::max() - offset_it->second) {
                    continue;
                }
                effective_offset += offset_it->second;
            }
            const CandidateKey key{
                command_buffer,
                command.generation,
                command.render_pass,
                command.framebuffer,
                command.pipeline,
                descriptor_set,
                uniform.buffer,
                effective_offset,
                uniform.range,
                set_index,
                uniform.binding,
                uniform.array_element,
            };
            // Dynamic UBO offsets can vary per object. Keep a broad enough
            // diagnostic set for a world frame without allowing a long run
            // to retain every material/object binding indefinitely.
            if (!m_candidates.contains(key) && m_candidates.size() >= 4096) {
                continue;
            }
            auto& candidate = m_candidates[key];
            candidate.extent = command.extent;
            ++candidate.uses;
            candidate.indexed = indexed;
            m_candidate_buffers.insert(uniform.buffer);
            ++m_draw_observations;
        }
    }
    if (diagnostic_sample) {
        refresh_traced_upload_sources_locked();
        if (command.push_constant_match) {
            report_push_constant_match_locked(command, *command.push_constant_match);
        }
        for (const auto& inline_match : command.inline_upload_matches) {
            const TransformMatchKey match{
                inline_match.destination,
                inline_match.destination_offset,
                inline_match.kind,
            };
            if (const auto attribution = find_candidate_for_transform_locked(match)) {
                m_transform_matches.insert(match);
                report_attributed_transform_locked(match, *attribution, "vkCmdUpdateBuffer");
            }
        }
    }
}

void VulkanCameraBindingProbe::on_execute_commands(
    VkCommandBuffer command_buffer,
    uint32_t command_buffer_count,
    const VkCommandBuffer* command_buffers) {
    if (!m_enabled.load(std::memory_order_acquire) ||
        command_buffer == VK_NULL_HANDLE || command_buffer_count == 0 ||
        command_buffers == nullptr) {
        return;
    }

    std::scoped_lock lock{m_mutex};
    const auto parent = m_command_states.find(command_buffer);
    if (parent == m_command_states.end() ||
        parent->second.generation == 0) {
        return;
    }
    const CommandRef parent_ref{
        command_buffer, parent->second.generation};
    auto& children = m_executed_commands[parent_ref];
    for (uint32_t index{}; index < command_buffer_count; ++index) {
        const auto child = m_command_states.find(command_buffers[index]);
        if (child == m_command_states.end() ||
            child->second.generation == 0) {
            continue;
        }
        const CommandRef child_ref{
            command_buffers[index], child->second.generation};
        if (std::ranges::find(children, child_ref) == children.end()) {
            children.push_back(child_ref);
        }
        // Detroit records render-list draws in recycled secondary command
        // buffers. Their inheritance framebuffer may be null, so the usable
        // world extent only becomes known at vkCmdExecuteCommands.
        auto inherited = child->second;
        if (inherited.render_pass == VK_NULL_HANDLE) {
            inherited.render_pass = parent->second.render_pass;
        }
        if (inherited.framebuffer == VK_NULL_HANDLE) {
            inherited.framebuffer = parent->second.framebuffer;
        }
        if (inherited.extent.width == 0 || inherited.extent.height == 0) {
            inherited.extent = parent->second.extent;
        }
        capture_exact_camera_candidates_locked(
            command_buffers[index], inherited);
    }
}

void VulkanCameraBindingProbe::on_create_buffer(VkBuffer buffer, const VkBufferCreateInfo* create_info) {
    if (!m_trace_uploads.load(std::memory_order_acquire) || buffer == VK_NULL_HANDLE || create_info == nullptr) {
        return;
    }

    std::scoped_lock lock{m_mutex};
    BufferInfo info{};
    info.size = create_info->size;
    info.usage = create_info->usage;
    info.sharing_mode = create_info->sharingMode;
    info.private_clone_supported =
        create_info->flags == 0 && create_info->pNext == nullptr &&
        (create_info->usage &
            (VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT |
                VK_BUFFER_USAGE_STORAGE_BUFFER_BIT)) != 0 &&
        (create_info->usage &
            VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT) == 0;
    if (create_info->queueFamilyIndexCount != 0 &&
        create_info->pQueueFamilyIndices != nullptr) {
        info.queue_family_indices.assign(
            create_info->pQueueFamilyIndices,
            create_info->pQueueFamilyIndices +
                create_info->queueFamilyIndexCount);
    }
    m_buffers.insert_or_assign(buffer, std::move(info));
    ++m_upload_events;
}

void VulkanCameraBindingProbe::on_destroy_buffer(VkBuffer buffer) {
    if (!m_trace_uploads.load(std::memory_order_acquire) || buffer == VK_NULL_HANDLE) {
        return;
    }

    std::scoped_lock lock{m_mutex};
    if (m_private_buffers.contains(buffer)) {
        // Keep the driver resources alive until device teardown, but never
        // associate them with a recycled game buffer handle.
        m_retired_private_source_buffers.insert(buffer);
    }
    for (auto& [_, resource] : m_private_spass_resources) {
        if (resource.candidate.buffer == buffer) {
            resource.source_snapshot_valid = false;
            resource.camera_redirect_valid = false;
        }
    }
    m_buffers.erase(buffer);
    m_candidate_buffers.erase(buffer);
    m_traced_upload_buffers.erase(buffer);
    std::erase_if(m_candidates, [buffer](const auto& entry) {
        return entry.first.buffer == buffer;
    });
    std::erase_if(m_frame_camera_candidates, [buffer](const auto& entry) {
        return entry.first.buffer == buffer;
    });
    std::erase_if(m_last_patched_camera_blocks, [buffer](const auto& entry) {
        return entry.first.buffer == buffer;
    });
    std::erase_if(m_last_patched_matrices, [buffer](const auto& entry) {
        return entry.first.buffer == buffer;
    });
}

void VulkanCameraBindingProbe::on_allocate_memory(VkDeviceMemory memory, const VkMemoryAllocateInfo* allocate_info) {
    if (!m_trace_uploads.load(std::memory_order_acquire) || memory == VK_NULL_HANDLE || allocate_info == nullptr) {
        return;
    }

    std::scoped_lock lock{m_mutex};
    m_memories[memory].allocation_size = allocate_info->allocationSize;
    ++m_upload_events;
}

void VulkanCameraBindingProbe::on_free_memory(VkDeviceMemory memory) {
    if (!m_trace_uploads.load(std::memory_order_acquire) || memory == VK_NULL_HANDLE) {
        return;
    }

    std::scoped_lock lock{m_mutex};
    m_memories.erase(memory);
    m_dirty_camera_memories.erase(memory);
    for (auto& [_, buffer] : m_buffers) {
        if (buffer.memory == memory) {
            buffer.memory = VK_NULL_HANDLE;
            buffer.memory_offset = 0;
        }
    }
}

void VulkanCameraBindingProbe::on_bind_buffer_memory(VkBuffer buffer, VkDeviceMemory memory, VkDeviceSize memory_offset) {
    if (!m_trace_uploads.load(std::memory_order_acquire) || buffer == VK_NULL_HANDLE || memory == VK_NULL_HANDLE) {
        return;
    }

    std::scoped_lock lock{m_mutex};
    if (const auto buffer_it = m_buffers.find(buffer); buffer_it != m_buffers.end()) {
        buffer_it->second.memory = memory;
        buffer_it->second.memory_offset = memory_offset;
        ++m_upload_events;
    }
}

void VulkanCameraBindingProbe::on_map_memory(
    VkDeviceMemory memory,
    VkDeviceSize offset,
    VkDeviceSize size,
    void* mapped_data) {
    if (!m_trace_uploads.load(std::memory_order_acquire) || memory == VK_NULL_HANDLE || mapped_data == nullptr) {
        return;
    }

    std::scoped_lock lock{m_mutex};
    auto& tracked = m_memories[memory];
    tracked.mapped_data = static_cast<std::byte*>(mapped_data);
    tracked.mapped_offset = offset;
    tracked.mapped_size = size == VK_WHOLE_SIZE && tracked.allocation_size >= offset
        ? tracked.allocation_size - offset
        : size;
    ++m_upload_events;
}

void VulkanCameraBindingProbe::on_unmap_memory(VkDeviceMemory memory) {
    if (!m_trace_uploads.load(std::memory_order_acquire) || memory == VK_NULL_HANDLE) {
        return;
    }

    std::scoped_lock lock{m_mutex};
    const auto memory_it = m_memories.find(memory);
    if (memory_it == m_memories.end()) {
        return;
    }
    if (m_diagnostic_tracing.load(std::memory_order_relaxed)) {
        (void)scan_memory_range_locked(memory, memory_it->second.mapped_offset, memory_it->second.mapped_size, "unmap");
    }
    memory_it->second.mapped_data = nullptr;
    memory_it->second.mapped_offset = 0;
    memory_it->second.mapped_size = 0;
}

void VulkanCameraBindingProbe::on_flush_mapped_memory_ranges(
    uint32_t range_count,
    const VkMappedMemoryRange* ranges) {
    if (!m_trace_uploads.load(std::memory_order_acquire) || range_count == 0 || ranges == nullptr) {
        return;
    }

    std::scoped_lock lock{m_mutex};
    if (!m_diagnostic_tracing.load(std::memory_order_relaxed)) {
        return;
    }
    for (uint32_t index = 0; index < range_count; ++index) {
        const auto& range = ranges[index];
        if (range.memory == VK_NULL_HANDLE) {
            continue;
        }
        const auto memory_it = m_memories.find(range.memory);
        if (memory_it == m_memories.end()) {
            continue;
        }
        const auto size = range.size == VK_WHOLE_SIZE && memory_it->second.allocation_size >= range.offset
            ? memory_it->second.allocation_size - range.offset
            : range.size;
        (void)scan_memory_range_locked(range.memory, range.offset, size, "flush");
        ++m_flush_events;
    }
}

bool VulkanCameraBindingProbe::on_queue_submit(
    VkQueue queue,
    uint32_t submit_count,
    const VkSubmitInfo* submits,
    const std::optional<RendererViewFingerprint>& renderer_snapshot) {
    if (!m_trace_uploads.load(std::memory_order_acquire)) {
        return false;
    }

    // The final renderer snapshot can advance after the previous present but
    // before this submit. Preserve both generations so separately scheduled
    // graphics and deferred-compute consumers can prove the exact snapshot
    // they actually received without falling back to loose camera matching.
    const auto previous_renderer_snapshot =
        renderer_snapshot_fingerprint();
    if (renderer_snapshot && renderer_snapshot->sequence != 0) {
        update_renderer_snapshot_fingerprint(renderer_snapshot);
    }
    const auto current_renderer_snapshot =
        renderer_snapshot_fingerprint();
    const auto distinct_previous_renderer_snapshot =
        previous_renderer_snapshot &&
            (!current_renderer_snapshot ||
                previous_renderer_snapshot->sequence !=
                    current_renderer_snapshot->sequence)
        ? &*previous_renderer_snapshot
        : nullptr;

    const auto submit_eye =
        m_next_eye.load(std::memory_order_acquire) & 1U;
    std::optional<OpenXRStereoView> submit_view{};
    if (m_synchronized_stereo.load(std::memory_order_acquire) &&
        !m_same_frame_stereo.load(std::memory_order_acquire)) {
        const auto openxr = m_openxr.load(std::memory_order_acquire);
        OpenXRStereoView view{};
        if (openxr != nullptr &&
            openxr->stereo_view(submit_eye, view, true)) {
            submit_view = view;
        }
    }

    std::scoped_lock lock{m_mutex};
    if (submit_count == 0 || submits == nullptr) {
        return false;
    }

    // Detroit records world draws in secondary command buffers. Resolve the
    // submitted primary-to-secondary graph so only the camera block consumed
    // by this exact graphics submission is modified.
    std::unordered_set<CommandRef, CommandRefHash> submitted_commands{};
    std::vector<CommandRef> pending_commands{};
    for (uint32_t submit_index{}; submit_index < submit_count; ++submit_index) {
        const auto& submit = submits[submit_index];
        if (submit.pCommandBuffers == nullptr) {
            continue;
        }
        for (uint32_t command_index{};
             command_index < submit.commandBufferCount; ++command_index) {
            const auto command = current_command_ref_locked(
                submit.pCommandBuffers[command_index]);
            if (command.command_buffer != VK_NULL_HANDLE &&
                command.generation != 0) {
                pending_commands.push_back(command);
            }
        }
    }
    while (!pending_commands.empty()) {
        const auto command = pending_commands.back();
        pending_commands.pop_back();
        if (command.command_buffer == VK_NULL_HANDLE ||
            command.generation == 0 ||
            !submitted_commands.insert(command).second) {
            continue;
        }
        if (const auto children = m_executed_commands.find(command);
            children != m_executed_commands.end()) {
            pending_commands.insert(
                pending_commands.end(), children->second.begin(),
                children->second.end());
        }
    }
    const auto submit_sequence = ++m_submit_sequence;
    for (auto& [key, candidate_info] : m_frame_camera_candidates) {
        if (submitted_commands.contains(
                CommandRef{key.command_buffer, key.command_generation})) {
            candidate_info.last_submit_sequence = submit_sequence;
        }
    }
    // Host-coherent private S_PASS buffers are populated before the real
    // vkQueueSubmit call. Refresh only recordings that are pending or part of
    // this submit; touching an older in-flight recording would be a host/device
    // race.
    for (auto& [key, resource] : m_private_spass_resources) {
        const auto candidate = m_frame_camera_candidates.find(key);
        if (candidate == m_frame_camera_candidates.end()) {
            resource.source_snapshot_valid = false;
            continue;
        }
        const CommandRef command{key.command_buffer, key.command_generation};
        if (candidate->second.last_submit_sequence == 0 ||
            submitted_commands.contains(command)) {
            (void)refresh_private_spass_source_locked(resource);
        }
    }

    bool contains_world_camera{};
    if (m_synchronized_stereo.load(std::memory_order_acquire)) {
        if (!m_same_frame_stereo.load(std::memory_order_acquire)) {
            if (queue == VK_NULL_HANDLE) {
                return false;
            }
            // The exact normal matrix producer owns the dominant world path.
            // S_PASS is auxiliary: patch it only when its graphics/compute
            // family is coherent, but do not suppress the verified producer
            // merely because recycled S_PASS command buffers cannot be paired.
            const auto eye = submit_eye;
            struct PendingViewportConstants {
                VkBuffer source_buffer{};
                VkDeviceSize destination_offset{};
                uint32_t frame_partition{};
                GpuViewportPatchConstants constants{};
            };
            std::vector<PendingViewportConstants> pending_viewports{};
            std::unordered_set<uint32_t> active_frame_partitions{};
            for (const auto& command : submitted_commands) {
                const auto command_buffer = command.command_buffer;
                auto private_bindings =
                    m_private_bound_cameras.find(command_buffer);
                if (private_bindings == m_private_bound_cameras.end()) {
                    continue;
                }
                for (auto& binding : private_bindings->second) {
                    if (binding.command_generation != command.generation) {
                        continue;
                    }
                    if (binding.patch.set_index != kViewportProducerSet ||
                        binding.patch.binding !=
                            kViewportProducerBinding) {
                        continue;
                    }
                    if (m_sequential_queue == VK_NULL_HANDLE) {
                        m_sequential_queue = queue;
                    } else if (m_sequential_queue != queue) {
                        for (auto& [_, buffers] : m_private_buffers) {
                            if (buffers.control_mapped != nullptr) {
                                std::memset(
                                    buffers.control_mapped, 0,
                                    static_cast<std::size_t>(
                                        buffers.control_size));
                            }
                        }
                        m_synchronized_stereo.store(
                            false, std::memory_order_release);
                        if (!m_logged_private_queue_mismatch) {
                            log::write(
                                log::Level::Warning,
                                "Detroit verified sequential mode fell back to mono because the viewport producer moved between Vulkan queues");
                            m_logged_private_queue_mismatch = true;
                        }
                        return false;
                    }
                    const auto buffers = m_private_buffers.find(
                        binding.patch.source_buffer);
                    if (buffers == m_private_buffers.end() ||
                        buffers->second.control_mapped == nullptr ||
                        binding.constants_slot >=
                            kViewportPartitionCount) {
                        continue;
                    }
                    const auto destination_offset =
                        binding.constants_slot *
                        kViewportPrivateParametersSize;
                    // Fail closed on every submit. The exact matrix producer
                    // restores this slot only after a fresh OpenXR pose is ready.
                    std::memset(
                        buffers->second.control_mapped +
                            destination_offset,
                        0, sizeof(uint32_t));
                    const auto constants = submit_view.has_value()
                        ? make_gpu_viewport_patch_constants_locked(
                            binding.patch, eye, *submit_view)
                        : std::nullopt;
                    if (!constants.has_value()) {
                        if (!m_logged_private_submit_refresh_failure) {
                            log::write(
                                log::Level::Warning,
                                "Detroit verified sequential frame kept the private viewport copy unchanged because no valid submit-time OpenXR pose was available");
                            m_logged_private_submit_refresh_failure = true;
                        }
                        continue;
                    }
                    pending_viewports.push_back(
                        PendingViewportConstants{
                            binding.patch.source_buffer,
                            destination_offset,
                            binding.constants_slot,
                            *constants,
                        });
                    active_frame_partitions.insert(
                        binding.constants_slot);
                }
            }

            struct PreparedCameraBlock {
                bool graphics{};
                bool compute{};
                uint64_t graphics_submit_sequence{};
                uint64_t compute_submit_sequence{};
                PrivateCameraPatch patch{};
            };
            struct PreparedCameraFamily {
                uint32_t partition{};
                std::vector<PreparedCameraBlock> blocks{};
            };
            std::unordered_map<uint32_t, PreparedCameraFamily>
                prepared_families{};
            bool observed_graphics_camera{};
            bool observed_compute_camera{};
            std::vector<PrivateCameraPatch> prepared_camera_patches{};
            std::size_t newest_candidate_count{};
            std::size_t validated_candidate_count{};
            std::array<std::size_t, 2> exact_candidate_counts{};
            std::array<std::size_t, 2> pending_candidate_counts{};
            std::array<std::size_t, 2> submitted_candidate_counts{};
            struct CandidateRejections {
                std::size_t stale_generation{};
                std::size_t wrong_binding{};
                std::size_t wrong_extent{};
                std::size_t wrong_pipeline{};
                std::size_t wrong_partition{};
                std::size_t byte_validation{};
            } candidate_rejections{};
            const auto coherent_viewport_family =
                active_frame_partitions.size() == 1;
            if (!pending_viewports.empty() &&
                coherent_viewport_family) {
                // Select the newest submitted graphics and compute metadata in
                // each camera-arena partition before reading any 4 KiB block.
                // Detroit can record thousands of dynamic offsets using the
                // same descriptor shape; older offsets are not participants in
                // the frame associated with this viewport submit.
                std::array<std::array<uint64_t, 2>,
                    kViewportPartitionCount> newest_sequences{};
                std::array<std::array<bool, 2>,
                    kViewportPartitionCount> pending_generations{};
                const auto verified_candidate = [this, &candidate_rejections](
                    const CandidateKey& key,
                    const Candidate& candidate_info) {
                    if (!command_generation_live_locked(key)) {
                        ++candidate_rejections.stale_generation;
                        return false;
                    }
                    const auto graphics =
                        candidate_info.bind_point ==
                        VK_PIPELINE_BIND_POINT_GRAPHICS;
                    const auto compute =
                        candidate_info.bind_point ==
                        VK_PIPELINE_BIND_POINT_COMPUTE;
                    if ((!graphics && !compute) ||
                        !retail_camera_binding(
                            candidate_info.bind_point,
                            key.set_index, key.binding)) {
                        ++candidate_rejections.wrong_binding;
                        return false;
                    }
                    // The retail graphics producer can also appear on
                    // auxiliary passes. Exclude a known non-world extent before
                    // ranking submit freshness; otherwise a later shadow
                    // submission masks the slightly earlier desktop S_PASS.
                    // Inherited secondary command buffers legitimately report
                    // 0x0, so they continue to the byte-level camera gate.
                    if (graphics &&
                        candidate_info.extent.width != 0 &&
                        candidate_info.extent.height != 0 &&
                        !desktop_world_extent(candidate_info.extent)) {
                        ++candidate_rejections.wrong_extent;
                        return false;
                    }
                    const auto verified_route = graphics ||
                        m_world_compute_pipelines.contains(key.pipeline);
                    if (!verified_route) {
                        ++candidate_rejections.wrong_pipeline;
                    }
                    return verified_route;
                };
                for (const auto& [key, candidate_info] :
                     m_frame_camera_candidates) {
                    if (!verified_candidate(key, candidate_info)) {
                        continue;
                    }
                    const auto partition = static_cast<uint32_t>(
                        key.offset / kFramePartitionSize);
                    if (partition >= newest_sequences.size()) {
                        ++candidate_rejections.wrong_partition;
                        continue;
                    }
                    const auto participant =
                        candidate_info.bind_point ==
                                VK_PIPELINE_BIND_POINT_GRAPHICS
                            ? 0U
                            : 1U;
                    ++exact_candidate_counts[participant];
                    if (candidate_info.last_submit_sequence == 0) {
                        // Detroit records the current frame's S_PASS command
                        // buffers before their later queue submissions. They
                        // are the only generation that can be patched before
                        // the earlier viewport producer executes.
                        pending_generations[partition][participant] = true;
                        ++pending_candidate_counts[participant];
                    } else {
                        newest_sequences[partition][participant] = std::max(
                            newest_sequences[partition][participant],
                            candidate_info.last_submit_sequence);
                        ++submitted_candidate_counts[participant];
                    }
                }

                uint32_t freshest_candidate_partition =
                    std::numeric_limits<uint32_t>::max();
                uint64_t freshest_candidate_sequence{};
                std::size_t freshest_candidate_partition_count{};
                bool use_pending_generation{};
                for (uint32_t partition{};
                     partition < pending_generations.size(); ++partition) {
                    const auto& pending = pending_generations[partition];
                    if (!pending[0] || !pending[1]) {
                        continue;
                    }
                    freshest_candidate_partition = partition;
                    ++freshest_candidate_partition_count;
                }
                if (freshest_candidate_partition_count == 1) {
                    // A sequence greater than the current submit is used only
                    // for deterministic pairing/logging; these command
                    // buffers have not reached vkQueueSubmit yet.
                    freshest_candidate_sequence = submit_sequence + 1;
                    use_pending_generation = true;
                } else {
                    freshest_candidate_partition =
                        std::numeric_limits<uint32_t>::max();
                    freshest_candidate_partition_count = 0;
                }
                if (!use_pending_generation) {
                    for (uint32_t partition{};
                         partition < newest_sequences.size(); ++partition) {
                        const auto& sequences = newest_sequences[partition];
                        if (sequences[0] == 0 || sequences[1] == 0) {
                            continue;
                        }
                        const auto family_sequence =
                            std::min(sequences[0], sequences[1]);
                        if (family_sequence > freshest_candidate_sequence) {
                            freshest_candidate_sequence = family_sequence;
                            freshest_candidate_partition = partition;
                            freshest_candidate_partition_count = 1;
                        } else if (
                            family_sequence != 0 &&
                            family_sequence == freshest_candidate_sequence) {
                            ++freshest_candidate_partition_count;
                        }
                    }
                }
                const auto unique_freshest_candidate_partition =
                    freshest_candidate_sequence != 0 &&
                    freshest_candidate_partition_count == 1;

                std::unordered_set<CameraBlockKey, CameraBlockKeyHash>
                    validated_graphics_blocks{};
                std::unordered_set<CameraBlockKey, CameraBlockKeyHash>
                    validated_compute_blocks{};
                for (const auto& [key, candidate_info] :
                     m_frame_camera_candidates) {
                    if (!verified_candidate(key, candidate_info)) {
                        continue;
                    }
                    const auto camera_partition =
                        static_cast<uint32_t>(
                            key.offset / kFramePartitionSize);
                    if (camera_partition >= newest_sequences.size()) {
                        ++candidate_rejections.wrong_partition;
                        continue;
                    }
                    if (!unique_freshest_candidate_partition ||
                        camera_partition != freshest_candidate_partition) {
                        continue;
                    }
                    const auto graphics =
                        candidate_info.bind_point ==
                        VK_PIPELINE_BIND_POINT_GRAPHICS;
                    const auto participant = graphics ? 0U : 1U;
                    const auto candidate_sequence = use_pending_generation
                        ? submit_sequence + 1
                        : candidate_info.last_submit_sequence;
                    if ((use_pending_generation &&
                            candidate_info.last_submit_sequence != 0) ||
                        (!use_pending_generation &&
                            (candidate_info.last_submit_sequence == 0 ||
                                candidate_info.last_submit_sequence !=
                                    newest_sequences[camera_partition]
                                        [participant]))) {
                        continue;
                    }
                    const CameraBlockKey block{key.buffer, key.offset};
                    auto& validated_blocks = graphics
                        ? validated_graphics_blocks
                        : validated_compute_blocks;
                    if (!validated_blocks.insert(block).second) {
                        continue;
                    }
                    ++newest_candidate_count;
                    PrivateCameraPatch prepared{};
                    if (!patch_verified_world_camera_block_locked(
                            key, candidate_info, &prepared,
                            submit_view.has_value()
                                ? &*submit_view
                                : nullptr,
                            distinct_previous_renderer_snapshot)) {
                        ++candidate_rejections.byte_validation;
                        continue;
                    }
                    ++validated_candidate_count;
                    prepared.candidate = key;
                    prepared.candidate_info = candidate_info;
                    if (candidate_info.bind_point ==
                        VK_PIPELINE_BIND_POINT_GRAPHICS) {
                        observed_graphics_camera = true;
                    } else if (candidate_info.bind_point ==
                        VK_PIPELINE_BIND_POINT_COMPUTE) {
                        observed_compute_camera = true;
                    }
                    auto& family =
                        prepared_families[camera_partition];
                    family.partition = camera_partition;
                    const auto existing = std::ranges::find_if(
                        family.blocks,
                        [&](const PreparedCameraBlock& candidate) {
                            return candidate.patch.candidate.buffer ==
                                    block.buffer &&
                                candidate.patch.candidate.offset ==
                                    block.offset;
                        });
                    const auto compute =
                        candidate_info.bind_point ==
                        VK_PIPELINE_BIND_POINT_COMPUTE;
                    if (existing == family.blocks.end()) {
                        family.blocks.push_back(
                            PreparedCameraBlock{
                                graphics, compute,
                                graphics
                                    ? candidate_sequence
                                    : 0,
                                compute
                                    ? candidate_sequence
                                    : 0,
                                std::move(prepared)});
                    } else {
                        existing->graphics =
                            existing->graphics || graphics;
                        existing->compute =
                            existing->compute || compute;
                        if (graphics) {
                            existing->graphics_submit_sequence =
                                std::max(
                                    existing->graphics_submit_sequence,
                                    candidate_sequence);
                        }
                        if (compute) {
                            existing->compute_submit_sequence =
                                std::max(
                                    existing->compute_submit_sequence,
                                    candidate_sequence);
                        }
                    }
                    // The strict shader, descriptor, mapped-block, desktop
                    // extent, and live CameraSystem checks above leave one
                    // graphics and one deferred-compute participant. Stop as
                    // soon as that complete pair exists instead of walking
                    // every historical object/pass offset while Detroit's
                    // render queue is held at vkQueueSubmit.
                    if (observed_graphics_camera &&
                        observed_compute_camera) {
                        break;
                    }
                }
            }

            struct CoherentCameraFamily {
                uint32_t partition{};
                VkDeviceSize graphics_offset{};
                VkDeviceSize compute_offset{};
                uint64_t graphics_submit_sequence{};
                uint64_t compute_submit_sequence{};
                double camera_pair_distance{};
                std::vector<PrivateCameraPatch> patches{};
            };
            std::vector<CoherentCameraFamily>
                coherent_camera_families{};
            const auto camera_pair_distance =
                [](const PrivateCameraPatch& graphics,
                   const PrivateCameraPatch& compute)
                    -> std::optional<double> {
                constexpr std::size_t kInverseViewOffset = 192;
                std::array<float, 16> graphics_inverse{};
                std::array<float, 16> compute_inverse{};
                std::memcpy(
                    graphics_inverse.data(),
                    graphics.original_bytes.data() + kInverseViewOffset,
                    sizeof(graphics_inverse));
                std::memcpy(
                    compute_inverse.data(),
                    compute.original_bytes.data() + kInverseViewOffset,
                    sizeof(compute_inverse));
                double distance{};
                for (std::size_t row{}; row < 3; ++row) {
                    for (std::size_t column{}; column < 3; ++column) {
                        const auto index = row * 4 + column;
                        const auto delta = static_cast<double>(
                            graphics_inverse[index] -
                            compute_inverse[index]);
                        if (!std::isfinite(delta)) {
                            return std::nullopt;
                        }
                        distance += delta * delta * 4.0;
                    }
                }
                for (std::size_t index = 12; index < 15; ++index) {
                    const auto delta = static_cast<double>(
                        graphics_inverse[index] -
                        compute_inverse[index]);
                    if (!std::isfinite(delta)) {
                        return std::nullopt;
                    }
                    distance += delta * delta;
                }
                return distance;
            };
            for (auto& [partition, family] : prepared_families) {
                uint64_t newest_graphics_sequence{};
                uint64_t newest_compute_sequence{};
                for (const auto& block : family.blocks) {
                    newest_graphics_sequence = std::max(
                        newest_graphics_sequence,
                        block.graphics_submit_sequence);
                    newest_compute_sequence = std::max(
                        newest_compute_sequence,
                        block.compute_submit_sequence);
                }
                std::vector<std::size_t> graphics_blocks{};
                std::vector<std::size_t> compute_blocks{};
                for (std::size_t index{}; index < family.blocks.size();
                     ++index) {
                    const auto& block = family.blocks[index];
                    if (newest_graphics_sequence != 0 &&
                        block.graphics_submit_sequence ==
                            newest_graphics_sequence) {
                        graphics_blocks.push_back(index);
                    }
                    if (newest_compute_sequence != 0 &&
                        block.compute_submit_sequence ==
                            newest_compute_sequence) {
                        compute_blocks.push_back(index);
                    }
                }
                // Graphics and deferred compute legitimately consume separate
                // snapshots of the same S_PASS layout. Their camera bytes can
                // differ due to pass timing, and Detroit submits these
                // consumers in separate command graphs. Restrict selection to
                // the newest submitted blocks, then resolve same-submit
                // ambiguity only when one graphics/compute pair has a
                // distinctly closest inverse-view pose.
                if (graphics_blocks.empty() || compute_blocks.empty()) {
                    continue;
                }
                double best_distance =
                    std::numeric_limits<double>::infinity();
                double second_distance =
                    std::numeric_limits<double>::infinity();
                std::size_t selected_graphics_index{};
                std::size_t selected_compute_index{};
                for (const auto graphics_index : graphics_blocks) {
                    for (const auto compute_index : compute_blocks) {
                        const auto distance = camera_pair_distance(
                            family.blocks[graphics_index].patch,
                            family.blocks[compute_index].patch);
                        if (!distance.has_value()) {
                            continue;
                        }
                        if (*distance < best_distance) {
                            second_distance = best_distance;
                            best_distance = *distance;
                            selected_graphics_index = graphics_index;
                            selected_compute_index = compute_index;
                        } else if (*distance < second_distance) {
                            second_distance = *distance;
                        }
                    }
                }
                if (!std::isfinite(best_distance)) {
                    continue;
                }
                const auto minimum_separation =
                    std::max(1.0e-6, best_distance * 0.01);
                if (std::isfinite(second_distance) &&
                    second_distance <=
                        best_distance + minimum_separation) {
                    continue;
                }
                CoherentCameraFamily coherent{};
                coherent.partition = partition;
                coherent.graphics_submit_sequence =
                    newest_graphics_sequence;
                coherent.compute_submit_sequence =
                    newest_compute_sequence;
                coherent.camera_pair_distance = best_distance;
                coherent.graphics_offset =
                    family.blocks[selected_graphics_index]
                        .patch.candidate.offset;
                coherent.compute_offset =
                    family.blocks[selected_compute_index]
                        .patch.candidate.offset;
                coherent.patches.push_back(std::move(
                    family.blocks[selected_graphics_index].patch));
                if (selected_compute_index !=
                    selected_graphics_index) {
                    coherent.patches.push_back(std::move(
                        family.blocks[selected_compute_index].patch));
                }
                coherent_camera_families.push_back(
                    std::move(coherent));
            }
            std::size_t selected_family_index{};
            std::size_t freshest_family_count{};
            uint64_t freshest_family_sequence{};
            for (std::size_t index{};
                 index < coherent_camera_families.size(); ++index) {
                const auto& family = coherent_camera_families[index];
                const auto family_sequence = std::min(
                    family.graphics_submit_sequence,
                    family.compute_submit_sequence);
                if (family_sequence > freshest_family_sequence) {
                    freshest_family_sequence = family_sequence;
                    freshest_family_count = 1;
                    selected_family_index = index;
                } else if (
                    family_sequence != 0 &&
                    family_sequence == freshest_family_sequence) {
                    ++freshest_family_count;
                }
            }
            // Detroit's viewport producer and S_PASS arenas rotate
            // independently, so their numeric triple-buffer slots need not
            // match. The complete family with the freshest older participant
            // is the only safe cross-submit correlation. Ties fail closed.
            const auto coherent_spass_family =
                freshest_family_sequence != 0 &&
                freshest_family_count == 1;
            uint32_t selected_camera_partition =
                std::numeric_limits<uint32_t>::max();
            VkDeviceSize selected_graphics_offset =
                VK_WHOLE_SIZE;
            VkDeviceSize selected_compute_offset =
                VK_WHOLE_SIZE;
            uint64_t selected_graphics_submit_sequence{};
            uint64_t selected_compute_submit_sequence{};
            double selected_camera_pair_distance{};
            if (coherent_spass_family) {
                selected_camera_partition =
                    coherent_camera_families[
                        selected_family_index].partition;
                auto& selected =
                    coherent_camera_families[selected_family_index];
                selected_graphics_offset =
                    selected.graphics_offset;
                selected_compute_offset =
                    selected.compute_offset;
                selected_graphics_submit_sequence =
                    selected.graphics_submit_sequence;
                selected_compute_submit_sequence =
                    selected.compute_submit_sequence;
                selected_camera_pair_distance =
                    selected.camera_pair_distance;
                prepared_camera_patches =
                    std::move(selected.patches);
            }
            std::size_t published_viewport_bindings{};
            if (coherent_viewport_family) {
                for (const auto& pending : pending_viewports) {
                    const auto buffers = m_private_buffers.find(
                        pending.source_buffer);
                    if (buffers == m_private_buffers.end() ||
                        buffers->second.control_mapped == nullptr ||
                        pending.destination_offset >
                            buffers->second.control_size ||
                        sizeof(pending.constants) >
                            buffers->second.control_size -
                                pending.destination_offset) {
                        continue;
                    }
                    std::memcpy(
                        buffers->second.control_mapped +
                            pending.destination_offset,
                        &pending.constants,
                        sizeof(pending.constants));
                    ++published_viewport_bindings;
                }
            }
            const auto primary_matrix_committed =
                published_viewport_bindings != 0;
            contains_world_camera = primary_matrix_committed;

            bool camera_family_committed =
                primary_matrix_committed && coherent_spass_family;
            uint32_t private_spass_participants{};
            if (camera_family_committed) {
                camera_family_committed =
                    publish_private_spass_family_locked(
                        prepared_camera_patches,
                        submitted_commands,
                        private_spass_participants);
            }

            if (primary_matrix_committed) {
                if (!m_logged_verified_world_submit_refresh) {
                    std::ostringstream stream;
                    stream
                        << "Detroit verified sequential submit published the private control payload for the exact normal world-matrix producer"
                        << " eye=" << eye
                        << " viewport_bindings="
                        << published_viewport_bindings
                        << " viewport_slot="
                        << (active_frame_partitions.size() == 1
                                ? *active_frame_partitions.begin()
                                : std::numeric_limits<uint32_t>::max())
                        << " participants=verified-matrix-producer"
                        << " original_game_ubo=untouched";
                    log::write(log::Level::Info, stream.str());
                    m_logged_verified_world_submit_refresh = true;
                }
                if (!m_logged_private_submit_refresh) {
                    std::ostringstream stream;
                    stream
                        << "Detroit verified sequential mode refreshed the private matrix-producer control payload at queue submit"
                        << " eye=" << eye;
                    log::write(log::Level::Info, stream.str());
                    m_logged_private_submit_refresh = true;
                }
            }

            if (camera_family_committed) {
                if (!m_logged_cross_submit_spass_recovery) {
                    std::ostringstream stream;
                    stream
                        << "Detroit verified sequential mode also synchronized the auxiliary graphics/deferred-compute S_PASS family"
                        << " unique_camera_blocks="
                        << prepared_camera_patches.size()
                        << " camera_partition="
                        << selected_camera_partition
                        << " graphics_offset="
                        << selected_graphics_offset
                        << " compute_offset="
                        << selected_compute_offset
                        << " graphics_submit_sequence="
                        << selected_graphics_submit_sequence
                        << " compute_submit_sequence="
                        << selected_compute_submit_sequence
                        << " camera_pair_distance="
                        << selected_camera_pair_distance
                        << " private_spass_mask="
                        << private_spass_participants;
                    log::write(
                        log::Level::Info,
                        stream.str());
                    m_logged_cross_submit_spass_recovery = true;
                }
            } else if (!pending_viewports.empty()) {
                auto rejection_signature = std::size_t{};
                const auto fold = [&](std::size_t value) {
                    rejection_signature = hash_combine(
                        rejection_signature,
                        static_cast<std::uintptr_t>(value));
                };
                fold(coherent_camera_families.size());
                fold(prepared_families.size());
                fold(newest_candidate_count);
                fold(validated_candidate_count);
                fold(exact_candidate_counts[0]);
                fold(exact_candidate_counts[1]);
                fold(candidate_rejections.stale_generation);
                fold(candidate_rejections.wrong_binding);
                fold(candidate_rejections.wrong_extent);
                fold(candidate_rejections.wrong_pipeline);
                fold(candidate_rejections.wrong_partition);
                fold(candidate_rejections.byte_validation);
                const auto periodic_log_due =
                    submit_sequence >= m_last_candidate_rejection_log_submit +
                        120;
                if (!m_logged_coherent_spass_missing ||
                    rejection_signature !=
                        m_last_candidate_rejection_signature ||
                    periodic_log_due) {
                    std::ostringstream stream;
                    stream
                        << "Detroit verified sequential auxiliary S_PASS family remained unpatched; the exact normal matrix producer is independent"
                        << " primary_matrix="
                        << (primary_matrix_committed ? "active" : "inactive")
                        << " participants=viewport|"
                        << (observed_graphics_camera
                                ? "graphics"
                                : "missing-graphics")
                        << '|'
                        << (observed_compute_camera
                                ? "compute"
                                : "missing-compute")
                        << " coherent_families="
                        << coherent_camera_families.size()
                        << " structural_partitions="
                        << prepared_families.size()
                        << " newest_candidates="
                        << newest_candidate_count
                        << " validated_candidates="
                        << validated_candidate_count
                        << " exact_graphics="
                        << exact_candidate_counts[0]
                        << " exact_compute="
                        << exact_candidate_counts[1]
                        << " pending_graphics="
                        << pending_candidate_counts[0]
                        << " pending_compute="
                        << pending_candidate_counts[1]
                        << " submitted_graphics="
                        << submitted_candidate_counts[0]
                        << " submitted_compute="
                        << submitted_candidate_counts[1]
                        << " rejected_stale_generation="
                        << candidate_rejections.stale_generation
                        << " rejected_binding="
                        << candidate_rejections.wrong_binding
                        << " rejected_extent="
                        << candidate_rejections.wrong_extent
                        << " rejected_pipeline="
                        << candidate_rejections.wrong_pipeline
                        << " rejected_partition="
                        << candidate_rejections.wrong_partition
                        << " rejected_camera_bytes="
                        << candidate_rejections.byte_validation
                        << " exact_world_draws="
                        << m_exact_world_graphics_draws
                        << " captured_graphics_candidates="
                        << m_exact_world_graphics_candidate_captures
                        << " viewport_slot="
                        << (active_frame_partitions.size() == 1
                                ? *active_frame_partitions.begin()
                                : std::numeric_limits<uint32_t>::max())
                        << " camera_partition="
                        << selected_camera_partition
                        << " auxiliary_spass_committed="
                        << camera_family_committed;
                    log::write(log::Level::Warning, stream.str());
                    m_logged_coherent_spass_missing = true;
                    m_last_candidate_rejection_signature =
                        rejection_signature;
                    m_last_candidate_rejection_log_submit =
                        submit_sequence;
                }
            }
            if (contains_world_camera) {
                std::atomic_thread_fence(std::memory_order_release);
                m_adjusted_eye.store(
                    eye, std::memory_order_release);
                m_adjustment_sequence.fetch_add(
                    1, std::memory_order_release);
                if (!m_logged_private_eye_patch[eye]) {
                    m_logged_private_eye_patch[eye] = true;
                    std::ostringstream stream;
                    stream
                        << "Detroit verified sequential submit-time camera constants are active for eye="
                        << eye;
                    if (m_logged_private_eye_patch[eye ^ 1U]) {
                        stream
                            << "; both alternating eyes have now reached the replay-proven world producer";
                    }
                    log::write(log::Level::Info, stream.str());
                }
            }
        } else {
            // The same-frame replay path still owns Detroit's original UBO.
            for (const auto& [key, candidate_info] :
                 m_frame_camera_candidates) {
                if (candidate_info.bind_point ==
                        VK_PIPELINE_BIND_POINT_GRAPHICS &&
                    submitted_commands.contains(CommandRef{
                        key.command_buffer, key.command_generation}) &&
                    command_generation_live_locked(key) &&
                    m_recording_patched_graphics_commands.contains(
                        key.command_buffer)) {
                    contains_world_camera = true;
                }
            }
        }
    }
    if (!m_diagnostic_tracing.load(std::memory_order_relaxed) ||
        m_upload_scan_budget.load(std::memory_order_relaxed) == 0) {
        return contains_world_camera;
    }

    // Detroit's final camera UBO may be backed by host-coherent memory. Such
    // mappings have no flush notification, but the bytes must be final before
    // vkQueueSubmit hands the recorded work to the GPU. Scan only the exact
    // descriptor ranges observed in a draw--never an entire shared UBO. A
    // shared 64 KiB table contains unrelated transforms that can coincidentally
    // resemble CameraSystem data and must not drive stereo capture.
    std::unordered_set<uint64_t> scanned_ranges{};
    for (const auto& [key, candidate_info] : m_candidates) {
        const auto buffer_it = m_buffers.find(key.buffer);
        if (buffer_it == m_buffers.end() || buffer_it->second.memory == VK_NULL_HANDLE ||
            key.range < sizeof(float) * 16 || key.offset > buffer_it->second.size ||
            key.range > buffer_it->second.size - key.offset ||
            buffer_it->second.memory_offset > std::numeric_limits<VkDeviceSize>::max() - key.offset) {
            continue;
        }
        const auto memory_it = m_memories.find(buffer_it->second.memory);
        if (memory_it == m_memories.end() || memory_it->second.mapped_data == nullptr) {
            continue;
        }
        const auto memory_offset = buffer_it->second.memory_offset + key.offset;
        const auto span_hash = hash_combine(
            hash_combine(handle_value(key.buffer), static_cast<std::uintptr_t>(key.offset)),
            static_cast<std::uintptr_t>(key.range));
        if (!scanned_ranges.insert(static_cast<uint64_t>(span_hash)).second) {
            continue;
        }
        (void)scan_memory_range_locked(
            buffer_it->second.memory,
            memory_offset,
            key.range,
            "queue-submit");
        if (!m_logged_submit_scan) {
            log::write(log::Level::Info,
                "Detroit Vulkan camera-upload bridge is checking mapped final UBOs at queue submit for host-coherent camera updates");
            m_logged_submit_scan = true;
        }
    }

    // The game commonly copies a compact camera payload into a device-local
    // final UBO. Scan the mapped source span at submit time and let the saved
    // copy graph prove whether that source reaches a drawn descriptor range.
    // This remains read-only and only covers sources already linked to a
    // candidate world pass.
    uint32_t copied_source_ranges{};
    for (const auto& route : m_copy_routes) {
        if (!m_traced_upload_buffers.contains(route.source) || route.size < sizeof(float) * 16 ||
            copied_source_ranges >= 64) {
            continue;
        }
        const auto source_it = m_buffers.find(route.source);
        if (source_it == m_buffers.end() || source_it->second.memory == VK_NULL_HANDLE ||
            route.source_offset > source_it->second.size || route.size > source_it->second.size - route.source_offset ||
            source_it->second.memory_offset > std::numeric_limits<VkDeviceSize>::max() - route.source_offset) {
            continue;
        }
        const auto memory_offset = source_it->second.memory_offset + route.source_offset;
        const auto scan_size = std::min<VkDeviceSize>(route.size, 64 * 1024);
        const auto source_hash = hash_combine(
            hash_combine(handle_value(route.source), static_cast<std::uintptr_t>(route.source_offset)),
            static_cast<std::uintptr_t>(scan_size));
        if (!scanned_ranges.insert(static_cast<uint64_t>(source_hash)).second) {
            continue;
        }
        (void)scan_memory_range_locked(
            source_it->second.memory,
            memory_offset,
            scan_size,
            "queue-submit-copy-source");
        ++copied_source_ranges;
    }
    if (copied_source_ranges != 0 && !m_logged_copy_source_scan) {
        log::write(log::Level::Info,
            "Detroit Vulkan camera-upload bridge is checking mapped copy-source ranges feeding final UBO candidates");
        m_logged_copy_source_scan = true;
    }
    return contains_world_camera;
}

void VulkanCameraBindingProbe::on_cmd_copy_buffer(
    VkBuffer source,
    VkBuffer destination,
    uint32_t region_count,
    const VkBufferCopy* regions) {
    if (!m_trace_uploads.load(std::memory_order_acquire) ||
        (!m_diagnostic_tracing.load(std::memory_order_relaxed) &&
            !m_synchronized_stereo.load(std::memory_order_relaxed)) ||
        source == VK_NULL_HANDLE || destination == VK_NULL_HANDLE ||
        region_count == 0 || regions == nullptr) {
        return;
    }

    std::scoped_lock lock{m_mutex};
    constexpr std::size_t kMaxCopyRoutes = 8192;
    for (uint32_t index = 0; index < region_count && m_copy_routes.size() < kMaxCopyRoutes; ++index) {
        const auto& region = regions[index];
        m_copy_routes.insert(CopyRoute{
            source,
            destination,
            region.srcOffset,
            region.dstOffset,
            region.size,
        });
    }
    refresh_traced_upload_sources_locked();
    ++m_copy_events;
}

void VulkanCameraBindingProbe::on_cmd_push_constants(
    VkCommandBuffer command_buffer,
    VkShaderStageFlags stage_flags,
    uint32_t offset,
    uint32_t size,
    const void* values) {
    if (!m_trace_uploads.load(std::memory_order_acquire) || command_buffer == VK_NULL_HANDLE ||
        size < sizeof(float) * 16 || !consume_draw_budget(m_command_payload_scan_budget)) {
        return;
    }

    const auto renderer_view = renderer_snapshot_fingerprint();
    if (!renderer_view) {
        return;
    }
    const auto match = find_renderer_snapshot_matrix(values, size, *renderer_view);
    if (!match) {
        return;
    }

    std::scoped_lock lock{m_mutex};
    auto& command = m_command_states[command_buffer];
    command.push_constant_match = CommandState::PushConstantMatch{
        stage_flags,
        offset,
        size,
        match->first,
        match->second,
    };
    ++m_push_constant_events;
}

void VulkanCameraBindingProbe::on_cmd_update_buffer(
    VkCommandBuffer command_buffer,
    VkBuffer destination,
    VkDeviceSize destination_offset,
    VkDeviceSize data_size,
    const void* data) {
    if (!m_trace_uploads.load(std::memory_order_acquire) || command_buffer == VK_NULL_HANDLE ||
        destination == VK_NULL_HANDLE || data_size < sizeof(float) * 16 ||
        data_size > 65536 || !consume_draw_budget(m_command_payload_scan_budget)) {
        return;
    }

    const auto renderer_view = renderer_snapshot_fingerprint();
    if (!renderer_view) {
        return;
    }
    const auto match = find_renderer_snapshot_matrix(data, static_cast<std::size_t>(data_size), *renderer_view);
    if (!match || destination_offset > std::numeric_limits<VkDeviceSize>::max() - match->first) {
        return;
    }

    std::scoped_lock lock{m_mutex};
    auto& matches = m_command_states[command_buffer].inline_upload_matches;
    if (matches.size() < 32) {
        matches.push_back(CommandState::InlineUploadMatch{
            destination,
            destination_offset + match->first,
            match->second,
        });
    }
    ++m_inline_update_events;
}

bool VulkanCameraBindingProbe::scan_memory_range_locked(
    VkDeviceMemory memory,
    VkDeviceSize range_offset,
    VkDeviceSize range_size,
    const char* source) {
    constexpr VkDeviceSize kMatrixBytes = sizeof(float) * 16;
    if (range_size < kMatrixBytes || range_offset > std::numeric_limits<VkDeviceSize>::max() - range_size) {
        return false;
    }

    const auto memory_it = m_memories.find(memory);
    if (memory_it == m_memories.end() || memory_it->second.mapped_data == nullptr ||
        range_offset < memory_it->second.mapped_offset ||
        range_offset - memory_it->second.mapped_offset > memory_it->second.mapped_size) {
        return false;
    }
    const auto range_end = range_offset + range_size;
    const auto mapped_end = memory_it->second.mapped_offset + memory_it->second.mapped_size;
    if (mapped_end < memory_it->second.mapped_offset || range_end > mapped_end) {
        return false;
    }

    const auto require_renderer_snapshot = m_require_renderer_snapshot_fingerprint.load(std::memory_order_acquire);
    const auto renderer_view = renderer_snapshot_fingerprint();
    if (require_renderer_snapshot && !renderer_view) {
        // This is a deliberate no-op until the final renderer snapshot has
        // been captured. Falling back to loose CameraSystem matching here was
        // the source of the previous unrelated shader candidates.
        return false;
    }

    CameraSnapshot camera{};
    if (!renderer_view) {
        const auto active_camera = m_active_camera_system.load(std::memory_order_acquire);
        if (!read_camera_snapshot(active_camera, camera)) {
            return false;
        }
    }

    bool found{};
    for (const auto& [buffer_handle, buffer] : m_buffers) {
        const bool direct_candidate = m_candidate_buffers.contains(buffer_handle);
        const bool traced_upload_source = m_traced_upload_buffers.contains(buffer_handle);
        if (buffer.memory != memory || (!direct_candidate && !traced_upload_source) ||
            buffer.size < kMatrixBytes || buffer.memory_offset > std::numeric_limits<VkDeviceSize>::max() - buffer.size) {
            continue;
        }
        if (!consume_draw_budget(m_upload_scan_budget)) {
            break;
        }
        const auto buffer_end = buffer.memory_offset + buffer.size;
        const auto begin = std::max(buffer.memory_offset, range_offset);
        const auto end = std::min(buffer_end, range_end);
        if (end <= begin || end - begin < kMatrixBytes) {
            continue;
        }

        // Queue-submit callers already supply an exact descriptor span. Map
        // and flush callers may cover a large shared allocation, so keep the
        // source-side scan bounded until a complete 4x4 transform is proven
        // to route into an exact descriptor range consumed by an observed
        // draw.
        const auto scan_limit = VkDeviceSize{64 * 1024};
        const auto scan_end = std::min(end, begin + scan_limit);
        const auto aligned_begin = (begin + 0xFU) & ~VkDeviceSize{0xFU};
        for (auto cursor = aligned_begin; cursor + kMatrixBytes <= scan_end; cursor += 0x10) {
            const auto relative = cursor - memory_it->second.mapped_offset;
            std::array<float, 16> matrix{};
            if (!guarded_read(reinterpret_cast<std::uintptr_t>(memory_it->second.mapped_data + relative), matrix)) {
                break;
            }
            const auto buffer_offset = cursor - buffer.memory_offset;
            const auto direct_attribution = direct_candidate
                ? find_candidate_for_location_locked(buffer_handle, buffer_offset, kMatrixBytes)
                : std::nullopt;
            const auto kind = renderer_view
                ? classify_renderer_snapshot_transform(matrix, *renderer_view)
                : classify_camera_transform(matrix, camera);
            if (kind == 0) {
                // After an eye is captured the UBO still contains our prior
                // offset rather than the untouched CameraSystem matrix. Treat
                // that exact known state as the same verified world binding so
                // the next submit can restore the base and generate eye two.
                const TransformMatchKey patched_key{buffer_handle, buffer_offset, 1};
                const auto patched = m_last_patched_matrices.find(patched_key);
                if (patched != m_last_patched_matrices.end() &&
                    std::memcmp(patched->second.patched.data(), matrix.data(), sizeof(matrix)) == 0) {
                    if (const auto attribution = find_candidate_for_transform_locked(patched_key)) {
                        apply_stereo_offset_locked(
                            matrix,
                            patched_key.kind,
                            reinterpret_cast<std::uintptr_t>(memory_it->second.mapped_data + relative),
                            patched_key,
                            *attribution);
                        found = true;
                        continue;
                    }
                }
                if (!require_renderer_snapshot && direct_attribution && direct_attribution->candidate.offset == buffer_offset &&
                    direct_attribution->candidate.range <= 256 && std::strcmp(source, "queue-submit") == 0) {
                    report_exact_descriptor_sample_locked(*direct_attribution, matrix, source);
                }
                continue;
            }
            const TransformMatchKey key{buffer_handle, buffer_offset, kind};
            const auto attribution = find_candidate_for_transform_locked(key);
            if (!attribution) {
                ++m_unattributed_transform_observations;
                continue;
            }
            m_transform_matches.insert(key);
            report_attributed_transform_locked(key, *attribution, source);
            apply_stereo_offset_locked(
                matrix,
                kind,
                reinterpret_cast<std::uintptr_t>(memory_it->second.mapped_data + relative),
                key,
                *attribution);
            found = true;
        }
    }
    return found;
}

void VulkanCameraBindingProbe::report_attributed_transform_locked(
    const TransformMatchKey& match,
    const CandidateAttribution& attribution,
    const char* source) {
    if (!m_reported_attributions.insert(attribution_hash(match, attribution)).second) {
        return;
    }

    if (m_logged_transform_match_count >= 16) {
        if (!m_logged_transform_suppressed) {
            log::write(log::Level::Info,
                "Detroit Vulkan camera-upload probe is suppressing further exact transform-attribution logs for this session");
            m_logged_transform_suppressed = true;
        }
        return;
    }

    const auto& key = attribution.candidate;
    std::ostringstream stream;
    stream << "Detroit Vulkan camera-upload probe attributed "
           << (match.kind >= 7 ? "the verified renderer snapshot view" : "an active CameraSystem transform")
           << " source=" << source
           << " transform_buffer=0x" << std::hex << handle_value(match.buffer) << std::dec
           << " transform_offset=" << match.buffer_offset
           << " kind=" << transform_kind_name(match.kind)
           << " route_depth=" << attribution.route_depth
           << " extent=" << attribution.extent.width << 'x' << attribution.extent.height
           << " draws=" << attribution.uses
           << " pass=0x" << std::hex << handle_value(key.render_pass)
           << " framebuffer=0x" << handle_value(key.framebuffer)
           << " pipeline=0x" << handle_value(key.pipeline)
           << " descriptor_buffer=0x" << handle_value(key.buffer) << std::dec
           << " slot=" << key.set_index << ':' << key.binding << '[' << key.array_element << ']'
           << " descriptor_range=" << key.offset << '+' << key.range;
    log::write(log::Level::Info, stream.str());
    ++m_logged_transform_match_count;
}

void VulkanCameraBindingProbe::report_exact_descriptor_sample_locked(
    const CandidateAttribution& attribution,
    const std::array<float, 16>& values,
    const char* source) {
    const auto sample_hash = CandidateKeyHash{}(attribution.candidate);
    if (!m_reported_descriptor_samples.insert(sample_hash).second || m_logged_descriptor_sample_count >= 16) {
        return;
    }

    const auto& key = attribution.candidate;
    std::ostringstream stream;
    stream << std::fixed << std::setprecision(4)
           << "Detroit Vulkan exact descriptor sample"
           << " source=" << source
           << " pass=0x" << std::hex << handle_value(key.render_pass)
           << " pipeline=0x" << handle_value(key.pipeline)
           << " descriptor_buffer=0x" << handle_value(key.buffer) << std::dec
           << " slot=" << key.set_index << ':' << key.binding << '[' << key.array_element << ']'
           << " range=" << key.offset << '+' << key.range
           << " values=";
    for (std::size_t index = 0; index < values.size(); ++index) {
        stream << (index == 0 ? '[' : ',') << values[index];
    }
    stream << ']';
    log::write(log::Level::Info, stream.str());
    ++m_logged_descriptor_sample_count;
}

void VulkanCameraBindingProbe::report_push_constant_match_locked(
    const CommandState& command,
    const CommandState::PushConstantMatch& match) {
    auto report_key = hash_combine(0, handle_value(command.render_pass));
    report_key = hash_combine(report_key, handle_value(command.framebuffer));
    report_key = hash_combine(report_key, handle_value(command.pipeline));
    report_key = hash_combine(report_key, match.offset);
    report_key = hash_combine(report_key, match.matrix_offset);
    report_key = hash_combine(report_key, match.kind);
    if (!m_reported_command_payloads.insert(report_key).second) {
        return;
    }

    std::ostringstream stream;
    stream << "Detroit Vulkan command-payload capture found the verified renderer snapshot view in push constants"
           << " kind=" << transform_kind_name(match.kind)
           << " stage_flags=0x" << std::hex << match.stage_flags
           << " pass=0x" << handle_value(command.render_pass)
           << " framebuffer=0x" << handle_value(command.framebuffer)
           << " pipeline=0x" << handle_value(command.pipeline) << std::dec
           << " extent=" << command.extent.width << 'x' << command.extent.height
           << " push_range=" << match.offset << '+' << match.size
           << " matrix_offset=" << match.matrix_offset;
    log::write(log::Level::Info, stream.str());
}

std::optional<bool>
VulkanCameraBindingProbe::patch_verified_camera_producer_locked(
    const CandidateKey& candidate,
    const std::array<std::byte, PatchedCameraBlockState::kBlockSize>& original,
    const std::array<std::byte, PatchedCameraBlockState::kBlockSize>& patched,
    uint32_t eye) {
    struct Node {
        VkBuffer buffer{};
        VkDeviceSize offset{};
        uint32_t depth{};
    };

    std::array<Node, 64> pending{};
    std::size_t head{};
    std::size_t tail{};
    pending[tail++] = Node{candidate.buffer, candidate.offset, 0};
    bool route_observed{};

    while (head < tail) {
        const auto current = pending[head++];
        if (current.depth >= 4) {
            continue;
        }
        for (const auto& route : m_copy_routes) {
            if (route.destination != current.buffer ||
                !spans_overlap(
                    route.destination_offset, route.size, current.offset,
                    PatchedCameraBlockState::kBlockSize)) {
                continue;
            }
            route_observed = true;
            if (!span_contains(
                    route.destination_offset, route.size, current.offset,
                    PatchedCameraBlockState::kBlockSize)) {
                continue;
            }

            const auto delta = current.offset - route.destination_offset;
            if (route.source_offset >
                std::numeric_limits<VkDeviceSize>::max() - delta) {
                continue;
            }
            const auto source_offset = route.source_offset + delta;
            const auto source_buffer = m_buffers.find(route.source);
            if (source_buffer != m_buffers.end() &&
                source_buffer->second.memory != VK_NULL_HANDLE &&
                source_offset <= source_buffer->second.size &&
                PatchedCameraBlockState::kBlockSize <=
                    source_buffer->second.size - source_offset &&
                source_buffer->second.memory_offset <=
                    std::numeric_limits<VkDeviceSize>::max() -
                        source_offset) {
                const auto memory =
                    m_memories.find(source_buffer->second.memory);
                const auto memory_offset =
                    source_buffer->second.memory_offset + source_offset;
                if (memory != m_memories.end() &&
                    memory->second.mapped_data != nullptr &&
                    memory_offset >= memory->second.mapped_offset &&
                    memory_offset - memory->second.mapped_offset <=
                        memory->second.mapped_size &&
                    PatchedCameraBlockState::kBlockSize <=
                        memory->second.mapped_size -
                            (memory_offset -
                                memory->second.mapped_offset)) {
                    const auto address = reinterpret_cast<std::uintptr_t>(
                        memory->second.mapped_data +
                        (memory_offset - memory->second.mapped_offset));
                    std::array<
                        std::byte,
                        PatchedCameraBlockState::kBlockSize>
                        current_block{};
                    if (!guarded_read(address, current_block)) {
                        return false;
                    }

                    const CameraBlockKey source_key{
                        route.source, source_offset};
                    auto source_original = current_block;
                    if (current_block != original) {
                        const auto previous =
                            m_last_patched_camera_blocks.find(source_key);
                        if (previous ==
                                m_last_patched_camera_blocks.end() ||
                            previous->second.patched != current_block ||
                            previous->second.original != original) {
                            continue;
                        }
                        source_original = previous->second.original;
                    }
                    if (!guarded_write(address, patched)) {
                        (void)guarded_write(address, source_original);
                        return false;
                    }
                    m_dirty_camera_memories.insert(
                        source_buffer->second.memory);
                    m_last_patched_camera_blocks.insert_or_assign(
                        source_key,
                        PatchedCameraBlockState{
                            source_original,
                            patched,
                            {true, true},
                            eye,
                        });
                    if (m_same_frame_stereo.load(
                            std::memory_order_relaxed)) {
                        m_same_frame_camera_dirty = true;
                    }
                    if (!m_logged_camera_producer_route) {
                        std::ostringstream stream;
                        stream
                            << "Detroit Vulkan stereo bridge patched the mapped S_PASS producer"
                            << " source_buffer=0x" << std::hex
                            << handle_value(route.source)
                            << " destination_buffer=0x"
                            << handle_value(candidate.buffer) << std::dec
                            << " source_offset=" << source_offset
                            << " destination_offset=" << candidate.offset
                            << " route_depth=" << (current.depth + 1);
                        log::write(log::Level::Info, stream.str());
                        m_logged_camera_producer_route = true;
                    }
                    return true;
                }
            }

            if (tail >= pending.size()) {
                continue;
            }
            const auto duplicate = std::any_of(
                pending.begin(), pending.begin() + tail,
                [&](const Node& node) {
                    return node.buffer == route.source &&
                        node.offset == source_offset;
                });
            if (!duplicate) {
                pending[tail++] =
                    Node{route.source, source_offset, current.depth + 1};
            }
        }
    }
    return route_observed ? std::optional<bool>{false} : std::nullopt;
}

bool VulkanCameraBindingProbe::patch_verified_world_camera_block_locked(
    const CandidateKey& candidate,
    const Candidate& candidate_info,
    PrivateCameraPatch* private_patch,
    const OpenXRStereoView* submit_view,
    const RendererViewFingerprint* previous_renderer_snapshot) {
    constexpr VkDeviceSize kCameraBlockSize =
        PatchedCameraBlockState::kBlockSize;
    constexpr std::array<std::size_t, 2> kRecordOffsets{0, 640};
    constexpr std::size_t kViewJitteredProjectionOffset = 0;
    constexpr std::size_t kViewProjectionOffset = 64;
    constexpr std::size_t kViewOffset = 128;
    constexpr std::size_t kInverseViewOffset = 192;
    constexpr std::size_t kJitteredProjectionOffset = 256;
    constexpr std::size_t kGlobalJitteredProjectionOffset = 1280;
    constexpr std::size_t kGlobalProjectionOffset = 1408;
    constexpr std::size_t kInverseViewJitteredProjectionOffset = 1536;
    constexpr std::size_t kWorldCameraVectorOffset = 1664;
    constexpr std::size_t kWorldCameraPositionOffset = 1696;

    // The authoritative Steam route is set 0/binding 54 and is separate from
    // the capture-verified world-mesh pipeline. Individual inherited secondary
    // command buffers do not expose a reliable render extent, so the exact
    // slot, 4 KiB layout, retail buffer/arena, exact renderer/live-camera
    // proof, and coherent graphics/compute family remain the sequential gate.
    const auto same_frame_stereo =
        m_same_frame_stereo.load(std::memory_order_acquire);
    const auto sequential_direct =
        private_patch == nullptr && !same_frame_stereo;
    const auto partition_offset =
        candidate.offset % kFramePartitionSize;
    const auto in_camera_arena =
        partition_offset >= kCameraArenaBegin &&
        partition_offset < kCameraArenaEnd;
    const auto sequential_graphics_camera =
        candidate_info.bind_point == VK_PIPELINE_BIND_POINT_GRAPHICS &&
        retail_camera_binding(
            candidate_info.bind_point,
            candidate.set_index,
            candidate.binding) &&
        in_camera_arena;
    const auto sequential_compute_camera =
        candidate_info.bind_point == VK_PIPELINE_BIND_POINT_COMPUTE &&
        candidate.set_index == kRetailComputeCameraSet &&
        candidate.binding == kRetailComputeCameraBinding &&
        in_camera_arena;
    const auto captured_compute_camera =
        sequential_compute_camera &&
        m_world_compute_pipelines.contains(candidate.pipeline);
    const auto retail_profile =
        candidate_info.bind_point == VK_PIPELINE_BIND_POINT_GRAPHICS
            ? sequential_graphics_camera
            : (sequential_direct
                    ? sequential_compute_camera
                    : captured_compute_camera);
    const auto graphics_candidate =
        candidate_info.bind_point == VK_PIPELINE_BIND_POINT_GRAPHICS &&
        retail_profile &&
        candidate.array_element == 0 &&
        candidate.range == kCameraBlockSize;
    const auto compute_candidate =
        candidate_info.bind_point == VK_PIPELINE_BIND_POINT_COMPUTE &&
        retail_profile &&
        candidate.array_element == 0 &&
        candidate.range == kCameraBlockSize;
    if (!m_synchronized_stereo.load(std::memory_order_acquire) ||
        (!graphics_candidate && !compute_candidate)) {
        return false;
    }

    const auto log_unavailable = [&](const char* reason) {
        if (m_logged_camera_block_rejection) {
            return;
        }
        std::ostringstream stream;
        stream << "Detroit Vulkan exact 4 KiB camera block unavailable"
               << " bind_point="
               << (candidate_info.bind_point == VK_PIPELINE_BIND_POINT_COMPUTE
                       ? "compute"
                       : "graphics")
               << " set=" << candidate.set_index
               << " binding=" << candidate.binding
               << " block_offset=" << candidate.offset
               << " extent=" << candidate_info.extent.width << 'x' << candidate_info.extent.height
               << " reason=" << reason;
        log::write(log::Level::Warning, stream.str());
        m_logged_camera_block_rejection = true;
    };

    if (graphics_candidate &&
        candidate_info.extent.width != 0 &&
        candidate_info.extent.height != 0 &&
        !desktop_world_extent(candidate_info.extent)) {
        log_unavailable("non-desktop-world-extent");
        return false;
    }

    const auto buffer_it = m_buffers.find(candidate.buffer);
    if (buffer_it == m_buffers.end() ||
        buffer_it->second.size != kRetailCameraBufferSize ||
        buffer_it->second.memory == VK_NULL_HANDLE ||
        candidate.offset > buffer_it->second.size ||
        kCameraBlockSize > buffer_it->second.size - candidate.offset ||
        buffer_it->second.memory_offset > std::numeric_limits<VkDeviceSize>::max() - candidate.offset) {
        log_unavailable("buffer-not-host-tracked-or-range-invalid");
        return false;
    }
    const auto memory_it = m_memories.find(buffer_it->second.memory);
    if (memory_it == m_memories.end() || memory_it->second.mapped_data == nullptr) {
        log_unavailable("backing-memory-not-mapped");
        return false;
    }

    const auto memory_offset = buffer_it->second.memory_offset + candidate.offset;
    if (memory_offset < memory_it->second.mapped_offset ||
        memory_offset - memory_it->second.mapped_offset > memory_it->second.mapped_size ||
        kCameraBlockSize > memory_it->second.mapped_size - (memory_offset - memory_it->second.mapped_offset)) {
        log_unavailable("camera-block-outside-mapped-span");
        return false;
    }
    const auto block_address = reinterpret_cast<std::uintptr_t>(
        memory_it->second.mapped_data + (memory_offset - memory_it->second.mapped_offset));

    std::array<std::byte, PatchedCameraBlockState::kBlockSize> current_block{};
    if (!guarded_read(block_address, current_block)) {
        log_unavailable("camera-block-read-failed");
        return false;
    }

    const auto block_key = CameraBlockKey{candidate.buffer, candidate.offset};
    const auto eye = m_same_frame_stereo.load(std::memory_order_acquire)
        ? m_same_frame_eye.load(std::memory_order_acquire) & 1U
        : m_next_eye.load(std::memory_order_acquire) & 1U;
    auto original_block = current_block;
    bool current_was_patched{};
    uint32_t current_eye{};
    std::array<bool, 2> current_valid_pairs{};
    if (const auto previous = m_last_patched_camera_blocks.find(block_key);
        previous != m_last_patched_camera_blocks.end() &&
        previous->second.patched == current_block) {
        if (previous->second.eye == eye && private_patch == nullptr) {
            return true;
        }
        original_block = previous->second.original;
        current_was_patched = true;
        current_eye = previous->second.eye;
        current_valid_pairs = previous->second.valid_pairs;
    }

    std::array<std::array<float, 16>, 2> views{};
    std::array<std::array<float, 16>, 2> inverse_views{};
    std::array<std::array<float, 16>, 2> jittered_projections{};
    std::array<bool, 2> valid_pairs{};
    for (std::size_t index = 0; index < valid_pairs.size(); ++index) {
        const auto base = kRecordOffsets[index];
        views[index] = block_read<std::array<float, 16>>(
            original_block, base + kViewOffset);
        inverse_views[index] = block_read<std::array<float, 16>>(
            original_block, base + kInverseViewOffset);
        jittered_projections[index] = block_read<std::array<float, 16>>(
            original_block, base + kJitteredProjectionOffset);
        valid_pairs[index] =
            rigid_row_matrix(views[index]) &&
            rigid_row_matrix(inverse_views[index]) &&
            matrix_near(
                views[index],
                inverse_rigid_row_matrix(inverse_views[index])) &&
            perspective_projection_matrix(jittered_projections[index]);
    }

    if (!valid_pairs[0]) {
        if (!m_logged_camera_block_rejection) {
            std::ostringstream stream;
            stream << std::fixed << std::setprecision(5)
                   << "Detroit Vulkan exact 4 KiB camera block rejected"
                   << " binding=" << candidate.binding
                   << " block_offset=" << candidate.offset
                   << " extent=" << candidate_info.extent.width << 'x' << candidate_info.extent.height
                   << " projection_signature=("
                   << jittered_projections[0][0] << ',' << jittered_projections[0][5] << ','
                   << jittered_projections[0][11] << ',' << jittered_projections[0][14] << ','
                   << jittered_projections[0][15] << ')';
            log::write(log::Level::Warning, stream.str());
            m_logged_camera_block_rejection = true;
        }
        return false;
    }

    if (!same_frame_stereo) {
        CameraSnapshot active_camera{};
        const auto camera_system =
            m_active_camera_system.load(std::memory_order_acquire);
        const auto camera_available =
            read_camera_snapshot(camera_system, active_camera);
        const auto nontrivial_camera =
            camera_available &&
            (std::abs(active_camera.position_x) +
                std::abs(active_camera.position_y) +
                std::abs(active_camera.position_z)) > 0.1f;
        const auto inverse_match = nontrivial_camera
            ? classify_camera_transform(inverse_views[0], active_camera)
            : 0U;
        const auto view_match = nontrivial_camera
            ? classify_camera_transform(views[0], active_camera)
            : 0U;

        struct RendererSnapshotProof {
            const char* source{};
            uint64_t sequence{};
            uint32_t inverse_kind{};
            uint32_t view_kind{};
        };
        std::optional<RendererSnapshotProof> renderer_proof{};
        const auto try_renderer_snapshot = [&renderer_proof, &inverse_views,
                                               &views](
                                               const RendererViewFingerprint* snapshot,
                                               const char* source) {
            if (renderer_proof || snapshot == nullptr ||
                snapshot->sequence == 0) {
                return;
            }
            const auto renderer_inverse_match =
                classify_renderer_snapshot_transform(
                    inverse_views[0], *snapshot);
            const auto renderer_view_match =
                classify_renderer_snapshot_transform(views[0], *snapshot);
            if (renderer_inverse_match != 0 || renderer_view_match != 0) {
                renderer_proof = RendererSnapshotProof{
                    source,
                    snapshot->sequence,
                    renderer_inverse_match,
                    renderer_view_match,
                };
            }
        };
        const auto current_renderer_snapshot =
            renderer_snapshot_fingerprint();
        try_renderer_snapshot(
            current_renderer_snapshot
                ? &*current_renderer_snapshot
                : nullptr,
            "renderer-snapshot-current");
        if (!current_renderer_snapshot ||
            previous_renderer_snapshot == nullptr ||
            current_renderer_snapshot->sequence !=
                previous_renderer_snapshot->sequence) {
            try_renderer_snapshot(
                previous_renderer_snapshot,
                "renderer-snapshot-previous");
        }

        const auto live_camera_proof = nontrivial_camera &&
            (inverse_match != 0 || view_match != 0);
        if (!renderer_proof && !live_camera_proof) {
            if (!m_logged_camera_proof_rejection) {
                std::ostringstream stream;
                stream
                    << "Detroit Vulkan exact 4 KiB camera block failed verified camera proof"
                    << " bind_point="
                    << (candidate_info.bind_point ==
                                VK_PIPELINE_BIND_POINT_COMPUTE
                            ? "compute"
                            : "graphics")
                    << " set=" << candidate.set_index
                    << " binding=" << candidate.binding
                    << " block_offset=" << candidate.offset
                    << " live_camera_ready=" << nontrivial_camera
                    << " live_inverse_kind=" << inverse_match
                    << " live_view_kind=" << view_match
                    << " renderer_current_sequence="
                    << (current_renderer_snapshot
                            ? current_renderer_snapshot->sequence
                            : 0)
                    << " renderer_previous_sequence="
                    << (previous_renderer_snapshot != nullptr
                            ? previous_renderer_snapshot->sequence
                            : 0);
                log::write(log::Level::Warning, stream.str());
                m_logged_camera_proof_rejection = true;
            }
            return false;
        }
        auto& camera_match_logged =
            candidate_info.bind_point == VK_PIPELINE_BIND_POINT_GRAPHICS
            ? m_logged_private_camera_match
            : m_logged_verified_world_camera_match;
        if (!camera_match_logged) {
            std::ostringstream stream;
            stream
                << "Detroit verified sequential mode matched the submitted S_PASS to verified camera proof"
                << " bind_point="
                << (candidate_info.bind_point == VK_PIPELINE_BIND_POINT_COMPUTE
                        ? "compute"
                        : "graphics")
                << " set=" << candidate.set_index
                << " binding=" << candidate.binding
                << " block_offset=" << candidate.offset
                << " partition_offset=" << partition_offset
                << " extent=" << candidate_info.extent.width << 'x'
                << candidate_info.extent.height
                << " proof="
                << (renderer_proof
                        ? renderer_proof->source
                        : "live-camera")
                << " proof_sequence="
                << (renderer_proof ? renderer_proof->sequence : 0)
                << " inverse_kind="
                << (renderer_proof
                        ? renderer_proof->inverse_kind
                        : inverse_match)
                << " view_kind="
                << (renderer_proof
                        ? renderer_proof->view_kind
                        : view_match);
            log::write(log::Level::Info, stream.str());
            camera_match_logged = true;
        }
    }

    const auto original_global_projection = block_read<std::array<float, 16>>(
        original_block, kGlobalProjectionOffset);
    const auto original_global_jittered_projection =
        block_read<std::array<float, 16>>(
            original_block, kGlobalJitteredProjectionOffset);
    if (!perspective_projection_matrix(original_global_projection) ||
        !perspective_projection_matrix(
            original_global_jittered_projection)) {
        log_unavailable("global-projection-invalid");
        return false;
    }

    const auto openxr = m_openxr.load(std::memory_order_acquire);
    if (openxr == nullptr) {
        return false;
    }

    const auto signed_offset = eye == 0
        ? -m_half_ipd_units.load(std::memory_order_acquire)
        : m_half_ipd_units.load(std::memory_order_acquire);
    OpenXRStereoView fetched_openxr_view{};
    const auto has_openxr_view = submit_view != nullptr || openxr->stereo_view(
        eye,
        fetched_openxr_view,
        m_synchronized_stereo.load(std::memory_order_acquire) &&
            !m_same_frame_stereo.load(std::memory_order_acquire));
    const auto& openxr_view = submit_view != nullptr
        ? *submit_view
        : fetched_openxr_view;
    float head_yaw{};
    float head_pitch{};
    const auto has_legacy_rotation =
        !has_openxr_view &&
        openxr->head_rotation_relative(head_yaw, head_pitch);
    if (!has_openxr_view && !has_legacy_rotation) {
        return false;
    }

    auto global_projection = original_global_projection;
    const auto has_openxr_projection =
        has_openxr_view &&
        apply_openxr_fov(global_projection, openxr_view.fov);
    auto global_jittered_projection = global_projection;
    if (has_openxr_projection) {
        global_jittered_projection[8] +=
            original_global_jittered_projection[8] -
            original_global_projection[8];
        global_jittered_projection[9] +=
            original_global_jittered_projection[9] -
            original_global_projection[9];
    } else {
        global_jittered_projection =
            original_global_jittered_projection;
    }

    auto adjusted_inverse_views = inverse_views;
    auto adjusted_views = views;
    auto adjusted_jittered_projections = jittered_projections;
    auto patched_block = original_block;
    for (std::size_t index = 0; index < valid_pairs.size(); ++index) {
        if (!valid_pairs[index]) {
            continue;
        }
        const auto pose_applied = has_openxr_view
            ? apply_openxr_eye_pose(
                adjusted_inverse_views[index],
                openxr_view,
                signed_offset,
                m_world_units_per_meter.load(std::memory_order_acquire),
                m_ipd_multiplier.load(std::memory_order_acquire),
                m_head_translation_scale.load(std::memory_order_acquire))
            : apply_direct_eye_pose(
                adjusted_inverse_views[index],
                head_yaw,
                head_pitch,
                signed_offset);
        if (!pose_applied) {
            return false;
        }
        adjusted_views[index] =
            inverse_rigid_row_matrix(adjusted_inverse_views[index]);
        if (has_openxr_projection) {
            adjusted_jittered_projections[index] = global_projection;
            adjusted_jittered_projections[index][8] +=
                jittered_projections[index][8] -
                original_global_projection[8];
            adjusted_jittered_projections[index][9] +=
                jittered_projections[index][9] -
                original_global_projection[9];
        }

        const auto base = kRecordOffsets[index];
        block_write(patched_block, base + kViewOffset, adjusted_views[index]);
        block_write(
            patched_block,
            base + kInverseViewOffset,
            adjusted_inverse_views[index]);
        block_write(
            patched_block,
            base + kJitteredProjectionOffset,
            adjusted_jittered_projections[index]);
        block_write(
            patched_block,
            base + kViewJitteredProjectionOffset,
            multiply_column_matrices(
                adjusted_jittered_projections[index],
                adjusted_views[index]));
        block_write(
            patched_block,
            base + kViewProjectionOffset,
            multiply_column_matrices(global_projection, adjusted_views[index]));
    }
    block_write(
        patched_block,
        kGlobalJitteredProjectionOffset,
        global_jittered_projection);
    block_write(
        patched_block, kGlobalProjectionOffset, global_projection);

    const auto current_view_jittered_projection =
        block_read<std::array<float, 16>>(
            patched_block, kViewJitteredProjectionOffset);
    std::array<float, 16> inverse_view_jittered_projection{};
    if (!inverse_column_matrix(
            current_view_jittered_projection,
            inverse_view_jittered_projection)) {
        log_unavailable("view-jittered-projection-not-invertible");
        return false;
    }
    block_write(
        patched_block,
        kInverseViewJitteredProjectionOffset,
        inverse_view_jittered_projection);

    const std::array<float, 4> camera_vector{
        adjusted_inverse_views[0][8],
        adjusted_inverse_views[0][9],
        adjusted_inverse_views[0][10],
        0.0f,
    };
    const std::array<float, 4> camera_position{
        adjusted_inverse_views[0][12],
        adjusted_inverse_views[0][13],
        adjusted_inverse_views[0][14],
        1.0f,
    };
    block_write(patched_block, kWorldCameraVectorOffset, camera_vector);
    block_write(patched_block, kWorldCameraPositionOffset, camera_position);

    if (private_patch != nullptr) {
        if (private_patch->source_buffer != VK_NULL_HANDLE) {
            private_patch->eye = eye;
            private_patch->bytes.assign(
                patched_block.begin(), patched_block.end());
            private_patch->expected_bytes = current_block;
            private_patch->original_bytes = original_block;
            private_patch->valid_pairs = valid_pairs;
            private_patch->expected_valid_pairs = current_valid_pairs;
            private_patch->expected_eye = current_eye;
            private_patch->expected_was_patched =
                current_was_patched;
            return true;
        }
        const auto command = m_command_states.find(candidate.command_buffer);
        const auto descriptors = m_descriptor_sets.find(
            candidate.descriptor_set);
        if (command == m_command_states.end() ||
            command->second.generation != candidate.command_generation ||
            descriptors == m_descriptor_sets.end()) {
            return false;
        }
        const auto& command_state = command->second;
        const auto& bound_offsets =
            candidate_info.bind_point == VK_PIPELINE_BIND_POINT_COMPUTE
            ? command_state.compute_dynamic_offsets
            : command_state.dynamic_offsets;
        const auto offsets = bound_offsets.find(candidate.set_index);
        const auto pipeline_layout =
            candidate_info.bind_point == VK_PIPELINE_BIND_POINT_COMPUTE
            ? command_state.compute_pipeline_layout
            : command_state.pipeline_layout;
        if (pipeline_layout == VK_NULL_HANDLE) {
            return false;
        }

        const UniformBinding* camera_binding{};
        std::vector<const UniformBinding*> dynamic_bindings{};
        for (const auto& binding : descriptors->second.uniforms) {
            if (binding.binding == candidate.binding &&
                binding.array_element == candidate.array_element &&
                binding.buffer == candidate.buffer &&
                uniform_descriptor_type(binding.descriptor_type)) {
                camera_binding = &binding;
            }
            if (binding.dynamic) {
                dynamic_bindings.push_back(&binding);
            }
        }
        if (camera_binding == nullptr) {
            return false;
        }
        std::sort(
            dynamic_bindings.begin(), dynamic_bindings.end(),
            [](const UniformBinding* left, const UniformBinding* right) {
                if (left->binding != right->binding) {
                    return left->binding < right->binding;
                }
                return left->array_element < right->array_element;
            });

        std::vector<uint32_t> dynamic_values{};
        dynamic_values.reserve(dynamic_bindings.size());
        for (const auto* binding : dynamic_bindings) {
            if (offsets == bound_offsets.end()) {
                return false;
            }
            const auto value = offsets->second.find(dynamic_offset_key(
                binding->binding, binding->array_element));
            if (value == offsets->second.end()) {
                return false;
            }
            dynamic_values.push_back(value->second);
        }

        private_patch->pipeline_layout = pipeline_layout;
        private_patch->source_set = candidate.descriptor_set;
        private_patch->source_buffer = candidate.buffer;
        private_patch->source_buffer_size = buffer_it->second.size;
        private_patch->descriptor_offset = camera_binding->offset;
        private_patch->effective_offset = candidate.offset;
        private_patch->range = candidate.range;
        private_patch->set_index = candidate.set_index;
        private_patch->binding = candidate.binding;
        private_patch->eye = eye;
        private_patch->descriptor_type =
            camera_binding->descriptor_type;
        private_patch->dynamic_offsets = std::move(dynamic_values);
        private_patch->bytes.assign(
            patched_block.begin(), patched_block.end());
        private_patch->expected_bytes = current_block;
        private_patch->original_bytes = original_block;
        private_patch->valid_pairs = valid_pairs;
        private_patch->expected_valid_pairs = current_valid_pairs;
        private_patch->expected_eye = current_eye;
        private_patch->expected_was_patched = current_was_patched;
        return true;
    }

    if (!guarded_write(block_address, patched_block)) {
        (void)guarded_write(block_address, original_block);
        if (!m_logged_camera_block_write_failed) {
            log::write(log::Level::Warning,
                "Detroit Vulkan sequential bridge could not atomically update the verified S_PASS camera block");
            m_logged_camera_block_write_failed = true;
        }
        return false;
    }
    m_dirty_camera_memories.insert(buffer_it->second.memory);

    m_last_patched_camera_blocks.insert_or_assign(block_key, PatchedCameraBlockState{
        original_block,
        patched_block,
        valid_pairs,
        eye,
    });
    if (!sequential_direct) {
        const auto producer_result =
            patch_verified_camera_producer_locked(
                candidate, original_block, patched_block, eye);
        if (producer_result.has_value() && !*producer_result) {
            (void)guarded_write(block_address, original_block);
            m_dirty_camera_memories.insert(buffer_it->second.memory);
            m_last_patched_camera_blocks.erase(block_key);
            log_unavailable(
                "mapped-producer-validation-failed");
            return false;
        }
    }
    if (m_same_frame_stereo.load(std::memory_order_relaxed)) {
        m_same_frame_camera_dirty = true;
    }
    m_adjusted_eye.store(eye, std::memory_order_release);
    m_adjustment_sequence.fetch_add(1, std::memory_order_release);
    auto& route_logged =
        candidate_info.bind_point == VK_PIPELINE_BIND_POINT_COMPUTE
        ? m_logged_compute_camera_block_route
        : m_logged_camera_block_route;
    if (!route_logged) {
        std::ostringstream stream;
        stream << std::fixed << std::setprecision(5)
               << "Detroit Vulkan sequential bridge patched the correlated final camera block"
               << " buffer=0x" << std::hex << handle_value(candidate.buffer) << std::dec
               << " block_offset=" << candidate.offset
               << " bind_point="
               << (candidate_info.bind_point == VK_PIPELINE_BIND_POINT_COMPUTE
                       ? "compute"
                       : "graphics")
               << " set=" << candidate.set_index
               << " binding=" << candidate.binding
               << " extent=" << candidate_info.extent.width << 'x' << candidate_info.extent.height
               << " camera_copies=" << std::count(valid_pairs.begin(), valid_pairs.end(), true)
               << " position_matrix=view_jittered_projection"
               << " openxr_full_pose=" << has_openxr_view
               << " openxr_projection=" << has_openxr_projection
               << " head_yaw=" << head_yaw
               << " head_pitch=" << head_pitch
               << " half_ipd=" << m_half_ipd_units.load(std::memory_order_relaxed);
        log::write(log::Level::Info, stream.str());
        route_logged = true;
    }
    return true;
}

void VulkanCameraBindingProbe::apply_stereo_offset_locked(
    std::array<float, 16>& matrix,
    uint32_t transform_kind,
    std::uintptr_t matrix_address,
    const TransformMatchKey& match,
    const CandidateAttribution& attribution) {
    if (!m_synchronized_stereo.load(std::memory_order_acquire) ||
        !m_same_frame_stereo.load(std::memory_order_acquire) ||
        transform_kind != 1) {
        return;
    }

    // Keep the first write pass restricted to desktop-sized world targets.
    // Smaller shadows, thumbnails, and UI intermediates remain untouched and
    // immediately fall back to the mono submission path.
    if (attribution.extent.width < 1280 || attribution.extent.height < 720) {
        return;
    }

    const auto eye = m_next_eye.load(std::memory_order_acquire) & 1U;
    auto original = matrix;
    if (const auto previous = m_last_patched_matrices.find(match);
        previous != m_last_patched_matrices.end() &&
        std::memcmp(previous->second.patched.data(), matrix.data(), sizeof(matrix)) == 0) {
        // A repeated scan before the current eye is captured must not stack an
        // offset. Once capture advances to the other eye, reuse the original
        // engine matrix as the base for that eye's replacement.
        if (previous->second.eye == eye) {
            return;
        }
        original = previous->second.original;
    }

    float head_yaw{};
    float head_pitch{};
    const auto openxr = m_openxr.load(std::memory_order_acquire);
    if (openxr == nullptr || !openxr->head_rotation_relative(head_yaw, head_pitch)) {
        return;
    }

    const auto signed_offset = eye == 0
        ? -m_half_ipd_units.load(std::memory_order_acquire)
        : m_half_ipd_units.load(std::memory_order_acquire);
    matrix = original;
    if (!apply_direct_eye_pose(matrix, head_yaw, head_pitch, signed_offset)) {
        if (!m_logged_stereo_pose_rejected) {
            std::ostringstream stream;
            stream << std::fixed << std::setprecision(4)
                   << "Detroit Vulkan sequential bridge rejected a descriptor-attributed transform with an unsafe affine basis"
                   << " transform_buffer=0x" << std::hex << handle_value(match.buffer) << std::dec
                   << " transform_offset=" << match.buffer_offset
                   << " basis_lengths=(" << length(matrix_row(original, 0))
                   << ',' << length(matrix_row(original, 1))
                   << ',' << length(matrix_row(original, 2)) << ')'
                   << " position=(" << original[12] << ',' << original[13] << ',' << original[14] << ')';
            log::write(log::Level::Warning, stream.str());
            m_logged_stereo_pose_rejected = true;
        }
        return;
    }
    if (!guarded_write(matrix_address, matrix)) {
        if (!m_logged_stereo_write_failed) {
            std::ostringstream stream;
            stream << "Detroit Vulkan sequential bridge could not write a verified mapped camera UBO"
                   << " transform_buffer=0x" << std::hex << handle_value(match.buffer) << std::dec
                   << " transform_offset=" << match.buffer_offset
                   << "; stereo capture remains disabled for safety";
            log::write(log::Level::Warning, stream.str());
            m_logged_stereo_write_failed = true;
        }
        return;
    }

    m_last_patched_matrices.insert_or_assign(match, PatchedMatrixState{original, matrix, eye});
    m_adjusted_eye.store(eye, std::memory_order_release);
    m_adjustment_sequence.fetch_add(1, std::memory_order_release);
    if (!m_logged_stereo_route) {
        std::ostringstream stream;
        stream << std::fixed << std::setprecision(5)
               << "Detroit Vulkan synchronized-sequential bridge patched a camera upload only after exact descriptor-range attribution"
               << " transform_buffer=0x" << std::hex << handle_value(match.buffer)
               << " descriptor_buffer=0x" << handle_value(attribution.candidate.buffer) << std::dec
               << " transform_offset=" << match.buffer_offset
               << " descriptor_range=" << attribution.candidate.offset << '+' << attribution.candidate.range
               << " route_depth=" << attribution.route_depth
               << " extent=" << attribution.extent.width << 'x' << attribution.extent.height
               << " kind=" << transform_kind_name(transform_kind)
               << " head_yaw=" << head_yaw
               << " head_pitch=" << head_pitch
               << " half_ipd=" << m_half_ipd_units.load(std::memory_order_relaxed);
        log::write(log::Level::Info, stream.str());
        m_logged_stereo_route = true;
    }
}

std::optional<uint32_t> VulkanCameraBindingProbe::rendered_eye_pending() const noexcept {
    if (!m_synchronized_stereo.load(std::memory_order_acquire)) {
        return std::nullopt;
    }
    const auto sequence = m_adjustment_sequence.load(std::memory_order_acquire);
    if (sequence == 0 || sequence == m_captured_sequence.load(std::memory_order_acquire)) {
        return std::nullopt;
    }
    return m_adjusted_eye.load(std::memory_order_acquire) & 1U;
}

bool VulkanCameraBindingProbe::should_refresh_pose_for_render() const noexcept {
    if (!m_synchronized_stereo.load(std::memory_order_acquire) ||
        m_same_frame_stereo.load(std::memory_order_acquire) ||
        rendered_eye_pending().has_value()) {
        return false;
    }

    // A sequential pair spans two Detroit frames. Freeze one OpenXR pose/FOV
    // snapshot across both eyes, then refresh again when the next left eye
    // starts. Mixing two predictions in one pair causes eye judder and makes
    // temporal reprojection disagree about animated geometry.
    return (m_next_eye.load(std::memory_order_acquire) & 1U) == 0;
}

void VulkanCameraBindingProbe::confirm_eye_captured(uint32_t eye) noexcept {
    const auto sequence = m_adjustment_sequence.load(std::memory_order_acquire);
    if (sequence == 0 || (m_adjusted_eye.load(std::memory_order_acquire) & 1U) != (eye & 1U)) {
        return;
    }
    m_captured_sequence.store(sequence, std::memory_order_release);
    m_next_eye.store((eye ^ 1U) & 1U, std::memory_order_release);
}

void VulkanCameraBindingProbe::on_present() {
    if (!m_enabled.load(std::memory_order_acquire)) {
        return;
    }

    std::scoped_lock lock{m_mutex};
    ++m_present_count;
    const auto diagnostic_tracing = m_diagnostic_tracing.load(std::memory_order_relaxed);
    if (m_synchronized_stereo.load(std::memory_order_relaxed) &&
        m_same_frame_stereo.load(std::memory_order_relaxed) &&
        m_present_count >= 3 && !m_logged_world_position_shader &&
        !m_logged_shader_identity_missing) {
        log::write(
            log::Level::Warning,
            "Detroit Vulkan stereo stayed mono-safe: the retail process did not create the capture-verified world position shader");
        m_logged_shader_identity_missing = true;
    }
    if (diagnostic_tracing && m_trace_uploads.load(std::memory_order_relaxed) &&
        (m_present_count % 60U) == 0U) {
        // The menu reaches the first descriptor bindings before a playable
        // scene exists. Periodically re-sample a bounded later-frame slice so
        // a real world camera binding can still enter the exact correlation
        // set after a load or cutscene transition.
        m_draw_budget.store(1024, std::memory_order_release);
        m_upload_scan_budget.store(2048, std::memory_order_release);
        m_command_payload_scan_budget.store(1024, std::memory_order_release);
    }

    if (diagnostic_tracing && !m_logged_summary && m_present_count >= 3 && !m_candidates.empty()) {
        std::vector<std::pair<CandidateKey, Candidate>> ranked(m_candidates.begin(), m_candidates.end());
        std::sort(ranked.begin(), ranked.end(), [](const auto& left, const auto& right) {
            return left.second.uses > right.second.uses;
        });

        std::ostringstream stream;
        stream << "Detroit Vulkan camera-binding probe ranked " << ranked.size()
               << " compact uniform binding candidate(s) after " << m_present_count
               << " presents (camera=0x" << std::hex
               << m_active_camera_system.load(std::memory_order_relaxed) << std::dec << "):";
        const auto count = std::min<std::size_t>(ranked.size(), 16);
        for (std::size_t index = 0; index < count; ++index) {
            const auto& [key, candidate] = ranked[index];
            stream << " [" << index
                   << " pass=0x" << std::hex << handle_value(key.render_pass)
                   << " framebuffer=0x" << handle_value(key.framebuffer)
                   << " pipeline=0x" << handle_value(key.pipeline)
                   << " set=0x" << handle_value(key.descriptor_set)
                   << " buffer=0x" << handle_value(key.buffer) << std::dec
                   << " " << candidate.extent.width << 'x' << candidate.extent.height
                   << " slot=" << key.set_index << ':' << key.binding << '[' << key.array_element << ']'
                   << " offset=" << key.offset << " range=" << key.range
                   << " draws=" << candidate.uses
                   << " indexed=" << (candidate.indexed ? "true" : "false") << ']';
        }
        log::write(log::Level::Info, stream.str());
        m_logged_summary = true;
    }

    if (diagnostic_tracing && !m_logged_empty && m_present_count >= 120 && m_candidates.empty()) {
        std::ostringstream stream;
        stream << "Detroit Vulkan camera-binding probe saw no compact uniform binding candidates after "
               << m_present_count << " presents (descriptor_updates=" << m_descriptor_updates
               << " descriptor_binds=" << m_descriptor_binds
               << " sampled_draws=" << m_draw_observations
               << "); the next safe step is a narrowly scoped buffer-transfer trace";
        log::write(log::Level::Warning, stream.str());
        m_logged_empty = true;
    }

    if (diagnostic_tracing && !m_logged_no_upload_match && m_trace_uploads.load(std::memory_order_relaxed) &&
        m_present_count >= 180 && m_transform_matches.empty()) {
        std::ostringstream stream;
        const auto snapshot_mode = m_require_renderer_snapshot_fingerprint.load(std::memory_order_relaxed);
        stream << "Detroit Vulkan camera-upload probe has not yet matched "
               << (snapshot_mode ? "the verified renderer snapshot view" : "an active CameraSystem transform")
               << " after " << m_present_count << " presents"
               << " (buffers=" << m_buffers.size()
               << " candidate_buffers=" << m_candidate_buffers.size()
               << " traced_sources=" << m_traced_upload_buffers.size()
               << " camera_like_but_unattributed=" << m_unattributed_transform_observations
               << " upload_events=" << m_upload_events
               << " flushes=" << m_flush_events
               << " copy_commands=" << m_copy_events
               << " copy_routes=" << m_copy_routes.size()
               << " candidate_linked_copies=" << m_copy_routes_to_candidates
               << " push_constant_matches=" << m_push_constant_events
               << " inline_update_matches=" << m_inline_update_events
               << "); candidate data is likely updated through a GPU transfer or a non-flushed coherent mapping";
        log::write(log::Level::Warning, stream.str());
        m_logged_no_upload_match = true;
    }
}

bool VulkanCameraBindingProbe::prepare_same_frame_eye(uint32_t eye) {
    if (!m_same_frame_stereo.load(std::memory_order_acquire) ||
        !m_synchronized_stereo.load(std::memory_order_acquire)) {
        return false;
    }

    std::scoped_lock lock{m_mutex};
    m_same_frame_eye.store(eye & 1U, std::memory_order_release);
    bool patched{};
    for (const auto& [key, candidate_info] : m_frame_camera_candidates) {
        patched =
            patch_verified_world_camera_block_locked(key, candidate_info) ||
            patched;
    }
    return patched;
}

void VulkanCameraBindingProbe::restore_same_frame_camera() {
    std::scoped_lock lock{m_mutex};
    if (!m_same_frame_camera_dirty) {
        return;
    }
    // The viewport producer and both S_PASS consumers form one transaction.
    // Disable every private viewport control record whenever the mapped camera
    // blocks are restored so a failed flush cannot publish a partial eye.
    for (auto& [_, buffers] : m_private_buffers) {
        if (buffers.control_mapped != nullptr &&
            buffers.control_size != 0) {
            std::memset(
                buffers.control_mapped, 0,
                static_cast<std::size_t>(
                    buffers.control_size));
        }
    }
    for (const auto& [key, state] : m_last_patched_camera_blocks) {
        const auto buffer_it = m_buffers.find(key.buffer);
        if (buffer_it == m_buffers.end() ||
            buffer_it->second.memory == VK_NULL_HANDLE ||
            buffer_it->second.memory_offset >
                std::numeric_limits<VkDeviceSize>::max() - key.offset) {
            continue;
        }
        const auto memory_it = m_memories.find(buffer_it->second.memory);
        if (memory_it == m_memories.end() ||
            memory_it->second.mapped_data == nullptr) {
            continue;
        }
        const auto memory_offset =
            buffer_it->second.memory_offset + key.offset;
        if (memory_offset < memory_it->second.mapped_offset ||
            memory_offset - memory_it->second.mapped_offset >
                memory_it->second.mapped_size ||
            PatchedCameraBlockState::kBlockSize >
                memory_it->second.mapped_size -
                    (memory_offset - memory_it->second.mapped_offset)) {
            continue;
        }
        const auto address = reinterpret_cast<std::uintptr_t>(
            memory_it->second.mapped_data +
            (memory_offset - memory_it->second.mapped_offset));
        std::array<std::byte, PatchedCameraBlockState::kBlockSize> current{};
        if (guarded_read(address, current) && current == state.patched) {
            if (guarded_write(address, state.original)) {
                m_dirty_camera_memories.insert(buffer_it->second.memory);
            }
        }
    }
    m_last_patched_camera_blocks.clear();
    m_same_frame_camera_dirty = false;
    m_sequential_queue = VK_NULL_HANDLE;
    m_same_frame_eye.store(0, std::memory_order_release);
}

bool VulkanCameraBindingProbe::flush_camera_writes(
    VkDevice device,
    PFN_vkFlushMappedMemoryRanges flush) {
    std::scoped_lock lock{m_mutex};
    if (m_dirty_camera_memories.empty()) {
        return true;
    }
    if (device == VK_NULL_HANDLE || flush == nullptr) {
        return false;
    }

    std::vector<VkMappedMemoryRange> ranges{};
    ranges.reserve(m_dirty_camera_memories.size());
    for (const auto memory : m_dirty_camera_memories) {
        const auto tracked = m_memories.find(memory);
        if (tracked == m_memories.end() ||
            tracked->second.mapped_data == nullptr ||
            tracked->second.mapped_offset != 0 ||
            tracked->second.mapped_size != tracked->second.allocation_size) {
            return false;
        }
        VkMappedMemoryRange range{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE};
        range.memory = memory;
        range.offset = 0;
        range.size = VK_WHOLE_SIZE;
        ranges.push_back(range);
    }
    if (flush(
            device, static_cast<uint32_t>(ranges.size()),
            ranges.data()) != VK_SUCCESS) {
        return false;
    }
    m_dirty_camera_memories.clear();
    return true;
}

void VulkanCameraBindingProbe::finish_frame() {
    std::scoped_lock lock{m_mutex};
    // Detroit reuses pre-recorded command buffers across presents. Candidate
    // ownership therefore lasts until vkBeginCommandBuffer re-records that
    // command (or the underlying buffer/framebuffer is destroyed). Byte-level
    // S_PASS validation at its correlated queue submit rejects stale offsets.
    std::erase_if(
        m_last_patched_camera_blocks,
        [this](const auto& entry) {
            return std::none_of(
                m_frame_camera_candidates.begin(),
                m_frame_camera_candidates.end(),
                [&](const auto& candidate) {
                    return candidate.first.buffer == entry.first.buffer &&
                        candidate.first.offset == entry.first.offset;
                });
        });
}

void VulkanCameraBindingProbe::reset() {
    std::scoped_lock lock{m_mutex};
    m_descriptor_sets.clear();
    m_descriptor_generations.clear();
    m_descriptor_layouts.clear();
    m_pipeline_layouts.clear();
    m_render_passes.clear();
    m_command_states.clear();
    m_executed_commands.clear();
    m_command_buffer_pools.clear();
    m_pool_command_buffers.clear();
    m_recording_patched_graphics_commands.clear();
    m_recording_patched_compute_commands.clear();
    m_private_bound_cameras.clear();
    m_world_position_shaders.clear();
    m_world_fragment_shaders.clear();
    m_world_compute_shaders.clear();
    m_viewport_matrix_producer_shaders.clear();
    m_verified_matrix_replacement_shaders.clear();
    m_shader_digests.clear();
    m_shader_camera_contracts.clear();
    m_pipeline_fingerprints.clear();
    m_world_graphics_pipelines.clear();
    m_world_compute_pipelines.clear();
    m_viewport_matrix_producer_pipelines.clear();
    m_verified_matrix_replacement_pipelines.clear();
    m_candidates.clear();
    m_frame_camera_candidates.clear();
    m_framebuffer_extents.clear();
    m_buffers.clear();
    m_private_buffers.clear();
    m_retired_private_source_buffers.clear();
    m_private_descriptor_generations.clear();
    m_private_spass_resources.clear();
    m_retired_private_spass_resources.clear();
    m_memories.clear();
    m_dirty_camera_memories.clear();
    m_candidate_buffers.clear();
    m_traced_upload_buffers.clear();
    m_transform_matches.clear();
    m_reported_attributions.clear();
    m_reported_descriptor_samples.clear();
    m_reported_command_payloads.clear();
    m_last_patched_matrices.clear();
    m_last_patched_camera_blocks.clear();
    m_same_frame_camera_dirty = false;
    m_copy_routes.clear();
    m_sequential_queue = VK_NULL_HANDLE;
    m_next_command_generation = 0;
    m_submit_sequence = 0;
    m_present_count = 0;
    m_descriptor_updates = 0;
    m_descriptor_binds = 0;
    m_draw_observations = 0;
    m_upload_events = 0;
    m_flush_events = 0;
    m_copy_events = 0;
    m_copy_routes_to_candidates = 0;
    m_push_constant_events = 0;
    m_inline_update_events = 0;
    m_exact_world_graphics_draws = 0;
    m_exact_world_graphics_candidate_captures = 0;
    m_logged_transform_match_count = 0;
    m_logged_descriptor_sample_count = 0;
    m_unattributed_transform_observations = 0;
    m_logged_summary = false;
    m_logged_empty = false;
    m_logged_no_upload_match = false;
    m_logged_submit_scan = false;
    m_logged_copy_source_scan = false;
    m_logged_transform_suppressed = false;
    m_draw_budget.store(0, std::memory_order_release);
    m_upload_scan_budget.store(0, std::memory_order_release);
    m_command_payload_scan_budget.store(0, std::memory_order_release);
    m_enabled.store(false, std::memory_order_release);
    m_trace_uploads.store(false, std::memory_order_release);
    m_diagnostic_tracing.store(false, std::memory_order_release);
    m_synchronized_stereo.store(false, std::memory_order_release);
    m_same_frame_stereo.store(false, std::memory_order_release);
    m_same_frame_eye.store(0, std::memory_order_release);
    m_require_renderer_snapshot_fingerprint.store(false, std::memory_order_release);
    m_renderer_snapshot_fingerprint_valid.store(false, std::memory_order_release);
    m_renderer_snapshot_source_sequence.store(0, std::memory_order_release);
    m_renderer_snapshot_publish_sequence.store(0, std::memory_order_release);
    for (auto& value : m_renderer_snapshot_view_matrix) {
        value.store(0, std::memory_order_relaxed);
    }
    for (auto& matrix : m_renderer_snapshot_matrices) {
        for (auto& value : matrix) {
            value.store(0, std::memory_order_relaxed);
        }
    }
    for (auto& offset : m_renderer_snapshot_matrix_offsets) {
        offset.store(0, std::memory_order_relaxed);
    }
    m_renderer_snapshot_matrix_count.store(0, std::memory_order_release);
    m_renderer_snapshot_representation.store(
        static_cast<uint32_t>(RendererViewRepresentation::ColumnInverse), std::memory_order_release);
    m_active_camera_system.store(0, std::memory_order_release);
    m_openxr.store(nullptr, std::memory_order_release);
    m_next_eye.store(0, std::memory_order_release);
    m_adjusted_eye.store(0, std::memory_order_release);
    m_adjustment_sequence.store(0, std::memory_order_release);
    m_captured_sequence.store(0, std::memory_order_release);
    m_world_rendering_observed.store(false, std::memory_order_release);
    m_logged_stereo_route = false;
    m_logged_stereo_pose_rejected = false;
    m_logged_stereo_write_failed = false;
    m_logged_camera_block_route = false;
    m_logged_compute_camera_block_route = false;
    m_logged_camera_producer_route = false;
    m_logged_camera_block_rejection = false;
    m_logged_camera_proof_rejection = false;
    m_logged_camera_block_write_failed = false;
    m_logged_world_position_shader = false;
    m_logged_world_fragment_shader = false;
    m_logged_world_compute_shader = false;
    m_logged_verified_matrix_shader_replacement = false;
    m_logged_verified_matrix_shader_missing = false;
    m_logged_shader_identity_missing = false;
    m_logged_world_graphics_pipeline = false;
    m_logged_world_graphics_bind = false;
    m_logged_world_compute_bind = false;
    m_logged_recording_time_camera_patch = false;
    m_logged_private_descriptor_ready = false;
    m_logged_private_spass_ready = false;
    m_logged_private_spass_fallback = false;
    m_logged_private_spass_publish = false;
    m_logged_private_spass_descriptor_refresh = false;
    m_logged_private_spass_camera_rewrite = false;
    m_logged_private_viewport_descriptor_refresh = false;
    m_logged_private_viewport_camera_rewrite = false;
    m_logged_private_descriptor_fallback = false;
    m_logged_private_submit_refresh = false;
    m_logged_private_queue_mismatch = false;
    m_logged_verified_world_submit_refresh = false;
    m_logged_verified_compute_submit_refresh = false;
    m_logged_private_submit_refresh_failure = false;
    m_logged_coherent_spass_missing = false;
    m_logged_cross_submit_spass_recovery = false;
    m_logged_private_camera_match = false;
    m_logged_verified_world_camera_match = false;
    m_logged_viewport_matrix_producer_shader = false;
    m_logged_viewport_matrix_producer_pipeline = false;
    m_logged_viewport_matrix_producer_bind = false;
    m_logged_viewport_matrix_patch = false;
    m_logged_viewport_matrix_rejection = false;
    m_logged_private_eye_patch = {};
    m_logged_world_graphics_descriptor_miss = false;
    m_world_graphics_descriptor_miss_logs = 0;
    m_last_world_graphics_descriptor_miss_signature = 0;
    m_last_candidate_rejection_log_submit = 0;
    m_last_candidate_rejection_signature = 0;
}

} // namespace detroitvr
