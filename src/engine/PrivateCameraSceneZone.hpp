#pragma once

#include "PrivateCameraImageDependencies.hpp"

namespace detroitvr {

// The 255 encoding is not global. The renderer must supply ALL possible
// authored values for its sealed writer schedule, after resolving the actual
// descriptors and uploads. Incomplete/writable source sets are not evidence.
// This recorder does not itself issue that live proof or rewrite framebuffers.
class PrivateCameraSceneZone {
public:
    using Camera=PrivateCameraImageLineage::Camera;
    using Resources=PrivateCameraResources;
    using Dependencies=PrivateCameraImageDependencies;
    struct Context {
        Camera camera;
        VkQueue queue{};
        uint64_t projection_revision{};
        bool operator==(const Context&) const = default;
    };
    struct WriterInventory {
        Context frame;
        std::span<const uint32_t> possible_zone_ids; // exact shader uint inputs, before R8 conversion
    };
    struct Commands {
        PFN_vkCmdPipelineBarrier barrier{};
        PFN_vkCmdClearColorImage clear{};
        PFN_vkCmdCopyImage copy{};
        PFN_vkCmdBindPipeline bind_pipeline{};
        PFN_vkCmdBindDescriptorSets bind_set{};
        PFN_vkCmdDraw draw{};
    };
    enum class Seed { Rejected, Cold, Reused };

    // Called with the exact original fragment module/creation state still
    // alive. Keep the native render pass, layout, and borrowed descriptors
    // alive through all recordings using the private counterpart.
    static std::unique_ptr<PrivateCameraSceneZone> prepare(std::shared_ptr<PrivateCameraGpuBatch> batch,
        const Context& frame,const WriterInventory& writers,const Resources::ImageSlice& native_zone,
        const Resources::RecordedCameraCommand& native_call,const Resources::BoundSet& native_set,
        const VkGraphicsPipelineCreateInfo& native_pipeline,VkShaderModule native_fragment,
        std::span<const uint32_t> replacement,std::span<const PrivateCameraBufferBinding> buffers);

    const PrivateCameraSharedImage& image() const { return m_zone.image; }
    bool can_reuse(const PrivateCameraSceneZone& previous) const;
    // Before the exact first attachment LOAD, outside any render pass.
    // The renderer owns the graphics queue and tracks the added transfer
    // scope and batch lifetime in its normal submit/command retirement path.
    Seed seed(VkCommandBuffer command,const Context& current,const PrivateCameraSceneZone* previous,const Commands& api);
    // Call only at the original b9 draw, with all attachment rewrites and
    // layout transitions already in place. Restores both original bindings.
    bool reflect(const Context& current,const Resources::BoundSet& actual,const Commands& api);
    // Resolve the actual private b9 descriptor read from its original submit.
    bool confirm_reflection(const Context& current,const Dependencies::Report& report);
    // Called only with a journal of executed private passes; never with
    // the original native report. A STORE version alone is not completion.
    bool publish(const Context& current,const Dependencies::Report& report);

private:
    PrivateCameraSceneZone() = default;
    Context m_frame;
    Resources::BoundSet m_original;
    PrivateCameraImageBinding m_zone;
    PrivateCameraDescriptor m_clone;
    PrivateCameraSharedPipeline m_pipeline;
    std::vector<PrivateCameraBufferBinding> m_buffers;
    std::shared_ptr<PrivateCameraGpuBatch> m_batch;
    Seed m_seed{Seed::Rejected};
    bool m_drawn{};
    Dependencies::Operation m_read;
    uint64_t m_read_image_generation{},m_read_allocation_generation{};
    uint64_t m_store_version{};
};

} // namespace detroitvr
