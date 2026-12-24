#pragma once

#include "PrivateCameraResources.hpp"
#include "PrivateCameraImageLineage.hpp"

#include <functional>

namespace detroitvr {

// Object and command recipes for a separately owned recording. The original
// resources are borrowed: the recorder must keep them alive and must never
// submit these recipes in place of an incompletely captured native frame.
class PrivateCameraPackedZone {
public:
    using Resources=PrivateCameraResources;
    using Pass=Resources::PlainGraphicsPass;
    using Scope=Resources::RenderPassScope;
    using Camera=PrivateCameraImageLineage::Camera;
    struct Eye {
        Camera camera;
        VkQueue queue{};
        uint64_t projection_revision{};
        bool operator==(const Eye&) const = default;
    };
    class Template;
    class Writer {
    public:
        Writer()=default;
        explicit operator bool() const noexcept {return m_pipeline.current();}
    private:
        friend class Template;
        friend class PrivateCameraPackedZone;
        VkPipeline m_native{};
        uint64_t m_generation{};
        std::shared_ptr<PrivateCameraGpuBatch> m_cache;
        PrivateCameraSharedPipeline m_pipeline;
        PrivateCameraGpuBatch::RenderScope m_template;
    };
    class Template {
    public:
        PrivateCameraSharedPipeline writer(PrivateCameraGpuBatch& cache,const VkGraphicsPipelineCreateInfo& original,VkShaderModule fragment,
            std::span<const uint32_t> source,std::span<const uint32_t> replacement) const;
        // Issue at native pipeline creation, from that invocation's original
        // VkGraphicsPipelineCreateInfo and live stage modules.
        Writer pair_writer(const Resources& resources,std::shared_ptr<PrivateCameraGpuBatch> cache,
            VkPipeline native,uint64_t generation,const VkGraphicsPipelineCreateInfo& original,VkShaderModule fragment,
            std::span<const uint32_t> source,std::span<const uint32_t> replacement) const;
        bool current() const noexcept;
    private:
        friend class PrivateCameraPackedZone;
        Pass m_native;
        uint32_t m_slot{};
        std::shared_ptr<PrivateCameraGpuBatch> m_owner;
        PrivateCameraGpuBatch::RenderScope m_private;
    };
    // At native pipeline creation (before the original stage module dies).
    // Compile into bounded device-cache batches, separate from per-eye
    // framebuffer storage; never compile writers while recording an eye.
    static std::unique_ptr<Template> prepare_template(std::shared_ptr<PrivateCameraGpuBatch> owner,
        const Pass& native,uint32_t slot);

    static std::unique_ptr<PrivateCameraPackedZone> prepare(std::shared_ptr<PrivateCameraGpuBatch> owner,
        const Eye& eye,const Resources::ImageSlice& native_zone);
    bool add_scope(const Eye& eye,const Scope& native,const Pass& active,const Template& pipeline_template);
    bool prepare_reflection(const Eye& eye,const Resources::RecordedCameraCommand& native_call,
        const Resources::BoundSet& native_set,const Pass& pipeline_template,
        const VkGraphicsPipelineCreateInfo& pipeline,VkShaderModule fragment,
        std::span<const uint32_t> source,std::span<const uint32_t> replacement,
        std::span<const PrivateCameraBufferBinding> camera_buffers);
    struct ReflectionCommands {
        PFN_vkCmdBindPipeline pipeline{};
        PFN_vkCmdBindDescriptorSets descriptors{};
        PFN_vkCmdDraw draw{};
        PFN_vkCmdBeginRenderPass begin{};
        PFN_vkCmdEndRenderPass end{};
        PFN_vkCmdPipelineBarrier barrier{};
        PrivateCameraRasterState::Snapshot::Commands raster;
        PFN_vkCmdBindVertexBuffers vertices{};
    };
    // Only on a separate recording at the verified original b9 draw.
    bool record_reflection(const Eye& eye,VkCommandBuffer private_command,const Resources::BoundSet& original,
        const Scope& scope,const VkRenderPassBeginInfo& begin,const ReflectionCommands& api);
    struct MixedCommands : ReflectionCommands {
        PFN_vkCmdDispatch dispatch{};
        PFN_vkCmdCopyImage copy{};
        PFN_vkCmdResetQueryPool reset_query{};
        PFN_vkCmdBeginQuery begin_query{};
        PFN_vkCmdEndQuery end_query{};
    };
    struct AuxiliaryUniforms;
    // Records a separate primary, leaving the original slot and submit untouched.
    VkCommandBuffer record_pending_reflection_primary(const Eye& eye,Resources& resources,
        const Resources::PendingReflectionPrimary& original,const MixedCommands& api,
        const AuxiliaryUniforms* auxiliary=nullptr,Resources::CameraRecording* executed=nullptr) noexcept;
    // Start a separate one-shot primary with only the cold mask clear. It
    // must precede any packed-world primary in submission order.
    bool record_seed(const Eye& eye,uint32_t queue_family,PFN_vkCmdPipelineBarrier barrier,PFN_vkCmdClearColorImage clear);
    // The native journal still supplies draw state, completeness and barriers.
    // This only translates and records the owned primary/secondary boundary.
    VkCommandBuffer begin_writer_secondary(const Eye& eye,const Scope& actual,uint32_t queue_family,
        const VkCommandBufferInheritanceInfo& native) noexcept;
    struct EyeBuffer {
        uint32_t set{};
        Resources::BufferSlice original;
        PrivateCameraBufferBinding replacement;
    };
    bool bind_pending_reflection_optics(const Eye&,const Resources&,const Resources::PendingReflectionPrimary&,
        const stereo::PrivateCameraFamily&,Resources::HostReader,std::vector<EyeBuffer>& reflection,
        std::vector<EyeBuffer>& auxiliary) noexcept;
    struct AuxiliaryUniforms {
        Eye eye;
        // Caller owns applied camera provenance. These are exact source slice
        // routes, not authorization to label a frame or present to OpenXR.
        std::span<const EyeBuffer> buffers;
    };
    // Legal shadow layout for the observed native hybrid set. No authority to
    // run it before all camera/image provenance and live submission gates pass.
    bool prepare_pending_reflection(const Eye& eye,const Resources& resources,const Resources::PendingReflectionPrimary& permit,
        std::span<const uint32_t> replacement,std::span<const EyeBuffer> eye_uniforms);
    class WriterSet {
    public:
        WriterSet()=default;
    private:
        friend class PrivateCameraPackedZone;
        Eye m_eye;
        uint64_t m_submit{},m_execution{},m_generation{},m_allocation{};
        uint32_t m_index{};
        PrivateCameraDescriptor m_descriptor;
    };
    std::optional<WriterSet> clone_pending_writer_set(const Eye& eye,const Resources& resources,
        const Resources::PendingWorldSecondary& native,size_t draw,uint32_t index,
        std::span<const PrivateCameraBufferBinding> replacements) noexcept;
    struct WriterDraw {
        uint64_t execution{};
        Writer pipeline;
        std::vector<EyeBuffer> buffers;
        std::vector<WriterSet> modified_sets;
        std::shared_ptr<const Resources::GeneratedDrawRead> generated;
    };
    struct ResolvedWorldBinding {
        PrivateCameraSharedBuffer buffer;
        std::shared_ptr<const Resources::GeneratedDrawRead> generated;
    };
    using WorldBindingResolver=std::function<std::optional<ResolvedWorldBinding>(
        const Resources::PendingWorldSecondary&,size_t,const Resources::ShaderBufferAccess&)>;
    bool bind_pending_world(const Eye&,const Resources&,const Resources::Submission&,uint32_t batch,uint32_t slot,
        std::vector<std::vector<WriterDraw>>&,const WorldBindingResolver&) noexcept;
    struct DrawCommands {
        PFN_vkCmdBindPipeline pipeline{};
        PFN_vkCmdBindDescriptorSets descriptors{};
        PFN_vkCmdBindVertexBuffers vertices{};
        PFN_vkCmdBindIndexBuffer index{};
        PFN_vkCmdDraw draw{};
        PFN_vkCmdDrawIndexed indexed{};
        PFN_vkCmdDrawIndexedIndirect indirect{};
        PrivateCameraRasterState::Snapshot::Commands raster;
    };
    // Translate the complete draw-only secondary while the original submit
    // is pending. Returns an executable private secondary, never submits it.
    // A group submit owner must keep game resources, caches and the eye batch
    // alive, and retire them against that submit's completion.
    VkCommandBuffer record_pending_writer_secondary(const Eye& eye,Resources& resources,
        const Resources::PendingWorldSecondary& native,std::span<const WriterDraw> routes,const DrawCommands& api,
        Resources::CameraRecording* executed=nullptr) noexcept;
    struct WriterCommands {
        PFN_vkCmdBeginRenderPass begin{};
        PFN_vkCmdExecuteCommands execute{};
        PFN_vkCmdEndRenderPass end{};
        PFN_vkCmdPipelineBarrier barrier{};
    };
    struct SubmitCommands {
        DrawCommands draw;
        WriterCommands writer;
        MixedCommands reflection;
        PFN_vkCmdClearColorImage clear{};
    };
    class SubmitSlot {
        friend class PrivateCameraPackedZone;
        friend class PrivateCameraPackedSubmit;
    public:
        VkCommandBuffer command() const noexcept {return m_replacement;}
    private:
        const PrivateCameraPackedZone* m_owner{};
        Eye m_eye;
        uint64_t m_submit{};
        uint32_t m_batch{},m_slot{};
        VkCommandBuffer m_native{},m_replacement{};
        std::shared_ptr<const Resources::CameraRecording> m_executed;
    };
    // Translate only the exact pending primary and all its inherited
    // children. The first world slot includes the cold seed in its primary.
    std::optional<SubmitSlot> record_submit_world(const Eye&,Resources&,const Resources::Submission&,
        uint32_t batch,uint32_t slot,std::span<const std::vector<WriterDraw>> children,const SubmitCommands&) noexcept;
    std::optional<SubmitSlot> record_submit_reflection(const Eye&,Resources&,const Resources::Submission&,
        uint32_t batch,uint32_t slot,std::span<const uint32_t> replacement,std::span<const EyeBuffer> uniforms,
        std::span<const EyeBuffer> auxiliary,const SubmitCommands&) noexcept;
    bool record_writer_pass(const Eye& eye,const Scope& actual,VkCommandBuffer primary,const VkRenderPassBeginInfo& native,
        std::span<const VkCommandBuffer> children,const WriterCommands& api,VkImageMemoryBarrier* emitted=nullptr);
    const PrivateCameraSharedImage& image() const noexcept {return m_image;}
    std::optional<VkRenderPassBeginInfo> begin(const Eye& eye,const Scope& actual,
        const VkRenderPassBeginInfo& native) const;
    std::optional<VkCommandBufferInheritanceInfo> inherit(const Eye& eye,const Scope& actual,
        const VkCommandBufferInheritanceInfo& native) const;
private:
    friend class PrivateCameraPackedSubmit;
    bool commit_submit_slot(const SubmitSlot& slot) noexcept;
    bool submit_slot_current(const SubmitSlot& slot) const noexcept;
    struct ReplaySet {
        uint32_t index{};
        VkDescriptorSet set{};
        std::vector<uint32_t> offsets;
    };
    bool journal_draw(Resources& resources,Resources::RecordedCameraCommand& call,VkPipeline pipeline,
        uint64_t generation,VkPipelineLayout layout,std::span<const ReplaySet> sets,std::span<const EyeBuffer> buffers,
        const PrivateCameraImageBinding* image=nullptr) const;
    struct Instance {
        VkRenderPass native_pass{}, native_template{};
        VkFramebuffer native_fb{};
        uint64_t native_pass_generation{},native_fb_generation{};
        PrivateCameraGpuBatch::RenderScope replacement;
        std::shared_ptr<PrivateCameraGpuBatch> template_owner;
        PrivateCameraGpuBatch::RenderScope paired_template;
    };
    const Instance* scope(const Eye& eye,const Scope& actual) const noexcept;
    Eye m_eye;
    Resources::ImageSlice m_zone;
    std::shared_ptr<PrivateCameraGpuBatch> m_owner;
    PrivateCameraSharedImage m_image;
    std::array<Instance,3> m_scopes;
    struct Reflection {
        Resources::BoundSet native;
        std::shared_ptr<const Scope> scope;
        std::shared_ptr<const Resources::DrawBindings> fixed;
        PrivateCameraDescriptor descriptor;
        PrivateCameraSharedPipeline pipeline;
        PrivateCameraImageBinding image;
        std::vector<PrivateCameraBufferBinding> buffers;
        std::vector<EyeBuffer> eye_uniforms;
        PrivateCameraGpuBatch::ReflectionSet static_set;
        VkDescriptorSet captured_set{};
        uint64_t captured_allocation{},captured_version{};
        bool coverage_eligible{};
    };
    std::optional<Reflection> m_read;
    struct VerifiedProbeUploads {
        uint64_t submit{};
        VkCommandBuffer command{};
        uint64_t recording{};
        std::array<PrivateCameraSharedBuffer,2> uploads;
    };
    std::optional<VerifiedProbeUploads> m_verified_probes;
    struct WriterChild {VkCommandBuffer command;size_t slot;};
    std::vector<WriterChild> m_writer_children;
    std::vector<std::pair<uint64_t,uint64_t>> m_replayed_secondaries;
    std::vector<std::shared_ptr<PrivateCameraGpuBatch>> m_writer_caches;
    struct WriterDescriptor {
        Resources::BoundSet source;
        PrivateCameraDescriptor descriptor;
    };
    std::vector<WriterDescriptor> m_writer_descriptors;
    VkCommandBuffer m_world{};
    size_t m_next_writer{};
    bool m_seeded{},m_reflected{},m_mixed_recorded{},m_live_slots{},m_execution_failed{};
    uint64_t m_last_slot_submit{};
    VkCommandBuffer m_pending_primary{};
};

} // namespace detroitvr
