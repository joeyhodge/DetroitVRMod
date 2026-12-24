#pragma once

#include "PrivateCameraResources.hpp"
#include "PrivateHbaoProjection.hpp"

namespace detroitvr {
class PrivateCameraRecordingOwner;

struct PrivateHbaoResources {
    PrivateCameraResources::BoundSet original;
    PrivateCameraResources::Source publication;
    std::optional<PrivateCameraResources::HbaoUniform> live_uniform;
    PrivateHbaoProjection::Constants uploaded_constants{};
    PrivateCameraDescriptor descriptor;
    PrivateCameraSharedBuffer constants;
    PrivateCameraSharedPipeline pipeline;
    std::unique_ptr<PrivateCameraGpuBatch> batch;
};

// Build an owned shader+UBO clone, but do not bind/dispatch it. The caller
// must join an applied-eye receipt, this exact B52 publication, output
// visibility and a retirement reference before recording any commands.
VkResult prepare_private_hbao_resources(PrivateCameraResources& resources, PrivateCameraGpuDispatch api,
    VkCommandBuffer command, std::span<const uint32_t> code, std::span<const float,16> authored,
    std::span<const float,16> applied, PrivateHbaoResources& output) noexcept;

struct PrivateHbaoCommands {
    PFN_vkCmdBindPipeline pipeline{};
    PFN_vkCmdBindDescriptorSets bind{};
    PFN_vkCmdDispatch dispatch{};
};
enum class PrivateHbaoRecord { NotRecorded, Recorded, Unobserved };
// Returns Unobserved if the dispatch occurred but metadata was lost. The
// caller must never forward the original again in that case.
PrivateHbaoRecord record_private_hbao(PrivateHbaoResources& prepared,PrivateCameraResources& resources,
    PrivateCameraRecordingOwner& owner,uint64_t transaction,VkQueue compute,
    const PrivateHbaoCommands& api) noexcept;

// Record-time preparation only. Ownership is still required from the native
// eye and the depth graph; the submit witness must equal live_uniform.
VkResult prepare_private_hbao_resources(PrivateCameraResources& resources, PrivateCameraGpuDispatch api,
    VkCommandBuffer command, std::array<uint32_t,3> groups, PrivateCameraResources::HostReader read,
    std::span<const uint32_t> code, std::span<const float,16> authored,
    std::span<const float,16> applied, PrivateHbaoResources& output) noexcept;

} // namespace detroitvr
