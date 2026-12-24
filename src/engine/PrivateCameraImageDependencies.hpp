#pragma once

#include "PrivateCameraResources.hpp"

namespace detroitvr {

// Resolves memory visibility from ORIGINAL submitted declarations, not command
// order. This deliberately does not equate a bound/synchronized texture with a
// sampled pixel or camera provenance. The image-content resolver consumes these
// facts only after separately proving the shader's output dependency/coverage.
class PrivateCameraImageDependencies {
public:
    using Operation = PrivateCameraImageLineage::Operation;
    using BinaryWait = PrivateCameraResources::SubmitBatch::BinaryWait;
    using Position = PrivateCameraResources::SubmitBatch::Position;
    enum class Encoding { Unspecified, PackedRgb9e5, RawDepthCopy };
    struct Write {
        PrivateCameraResources::ImageSlice image;
        Operation operation;
        VkPipelineStageFlags stages{};
        VkAccessFlags accesses{};
        VkImageLayout layout{};
        uint64_t version{};
        Encoding encoding{};
        uint32_t reset_binding{UINT32_MAX};
        uint64_t reset_transaction{};
        bool paired_stencil_store{};
    };
    struct Read {
        Write source;
        Operation operation, dependency;
        VkPipelineStageFlags stages{};
        VkAccessFlags accesses{};
        uint64_t token{};
        uint32_t set{UINT32_MAX}, binding{UINT32_MAX}, element{UINT32_MAX};
        // Descriptor reflection records potential reads. It does NOT prove
        // which bindless index or branch produced the final pixel.
        bool descriptor_read{};
        // Keep BOTH interpretations. Visibility does not convert the writer's
        // bits into the reader's format or prove a valid color/depth encoding.
        PrivateCameraResources::ImageSlice accessed_image;
        VkDescriptorSet descriptor_set{};
        uint64_t binding_generation{}, descriptor_generation{};
    };
    struct Report {
        uint64_t submission{};
        bool valid{};
        const char* failure{};
        uint64_t failure_execution{}; // ordinal in this submit, never an inferred edge
        uint32_t unknown_raster_passes{};
        std::vector<Write> writes;
        std::vector<Read> reads;
        struct ClusterParents {
            std::array<Operation,2> resets;
            std::array<Operation,3> writers;
            std::array<PrivateCameraResources::BufferSlice,3> cells_list_counter;
        };
        struct ReflectionClusters {
            Operation draw;
            std::array<Operation,3> writers;
            std::array<PrivateCameraResources::BufferSlice,2> inputs;
            BinaryWait handoff;
            // Present only for the effective draw's checked immutable B54.
            std::optional<PrivateCameraImageLineage::Camera> probe_eye;
            std::optional<ClusterParents> parents;
        };
        std::vector<ReflectionClusters> reflection_clusters;
        struct OcclusionChain;
        struct OcclusionRead {
            Operation dispatch, draw;
            PrivateCameraResources::ShaderImageAccess storage, sample;
            BinaryWait handoff;
            std::shared_ptr<const OcclusionChain> chain;
        };
        // Availability evidence only. Do not expose this as a full-content
        // Write or infer that this particular draw took its sampling branch.
        std::vector<OcclusionRead> occlusion;
        struct OcclusionFullDepth {
            Operation dispatch;
            Write source;
            PrivateCameraResources::ShaderImageAccess descriptor;
            BinaryWait handoff;
            std::optional<Read> scene_depth;
        };
        // Graphics -> compute full-resolution depth for HBAO preparation.
        // Does not attest to its second, multi-mip depth operand or eye ownership.
        std::vector<OcclusionFullDepth> occlusion_full_depth;
        struct OcclusionLowDepth {
            Write mip0;
            BinaryWait handoff;
            Operation to_general, mip1_dispatch, to_sample, consumer;
            PrivateCameraResources::ShaderImageAccess mip1, descriptor;
            PrivateCameraResources::BufferSlice constants;
            uint32_t general_levels{}, sampled_levels{};
            // Set only when both branches read the identical raw-depth STORE.
            std::optional<Read> mip0_raw_depth;
            // Raster and uniform proof; eye ownership still comes from the raw-depth root.
            std::optional<PrivateCameraResources::Submission::Mip0Footprint> mip0_footprint;
        };
        // The explicit two-mip route, not a full-content/eye certificate.
        std::vector<OcclusionLowDepth> occlusion_low_depth;
        struct AoNoiseRead {
            Operation upload, layout_ready, read;
            std::optional<BinaryWait> handoff;
        };
        struct OcclusionChain {
            OcclusionFullDepth full;
            OcclusionLowDepth pyramid;
            Operation reduce, filter, tiles_ready, filter_inputs_ready;
            PrivateCameraResources::ShaderImageAccess packed, tiles, reduced, output;
            PrivateCameraResources::ShaderImageAccess prepare_noise, filter_noise;
            std::optional<PrivateOcclusionFootprint::ComputeCoverage> coverage;
            std::optional<std::array<AoNoiseRead,2>> noise_reads;
        };
        // Coverage is separate from resource contents and applied-eye ownership.
        std::vector<std::shared_ptr<const OcclusionChain>> occlusion_chains;
        struct SceneColorEdge {
            QuanticSceneColorShader program{};
            Read input;
            Write output;
            uint32_t required_auxiliary_mask{}, unresolved_auxiliary_mask{};
            std::vector<Read> auxiliary;
            uint64_t transaction{}; // Owned current-only SSR only, not native scene-color passes.
        };
        // These are synchronized operand versions, not evidence of which
        // branch a pixel took or whether this eye owns its inputs.
        std::vector<SceneColorEdge> scene_color;
        struct SsrMipChain {
            struct Level {
                PrivateCameraResources::ImageSlice output;
                Operation writer, visible_to_ray, previous_writer, previous_dependency;
            };
            std::array<Level,10> levels;
            // Ordered B2 (scene color), B5/B6 (GI), B7 (fog). Missing visibility
            // is represented explicitly, not inferred from a bound descriptor.
            std::array<std::optional<Read>,4> roots;
        };
        struct SsrFogStore {
            Write output;
            PrivateCameraImageLineage::Camera eye;
            PrivateSsrFogCamera uploaded;
        };
        std::vector<SsrFogStore> ssr_fog;
        struct SssSnapshotRead {
            Write output;
            Read retained, snapshot;
            PrivateCameraImageLineage::Camera eye;
            std::optional<PrivateSssCamera> camera;
            std::optional<Read> horizontal;
            Operation horizontal_draw;
        };
        // Same submitted preimage for retained pixels and the SSS B5 copy.
        // Does not attest the other sampled inputs or the stencil mask.
        std::vector<SssSnapshotRead> sss_snapshots;
        struct SsrDepthStore {
            Read raw;
            Write reduced;
            PrivateCameraResources::Submission::Mip0Footprint footprint;
        };
        std::vector<SsrDepthStore> ssr_depth;
        struct SsrRayExecution {
            Operation dispatch;
            uint64_t transaction{};
            Read zero_motion;
            PrivateCameraResources::ImageSlice mips, depth, radiance, motion;
            std::optional<Read> depth_read;
            std::optional<Read> raw_depth;
            std::shared_ptr<const SsrMipChain> mip_chain;
            stereo::Matrix4 applied_projection{};
            float depth_far_plane{};
        };
        // Exact submitted clone + private clear. Native depth/mip identities
        // alone do not certify their writers or permit labeling ray outputs.
        std::vector<SsrRayExecution> ssr_rays;
        struct AttachmentColorEdge {
            PrivateAttachmentColor mode{};
            Read load;
            Write store;
        };
        // RGB destination operand only. A source-alpha factor can make it
        // zero, and even additive blending does not attest to pixel values.
        std::vector<AttachmentColorEdge> attachment_color;
        struct VelocityStore {
            Operation begin;
            Write store;
            std::optional<Read> load;
            std::vector<Operation> draws;
            uint32_t attachment{}, color_slot{};
            bool full_neutral{};
        };
        // Exact scope and retention evidence, NOT certification that the
        // listed draws produced correct motion vectors for this eye.
        std::vector<VelocityStore> velocity_stores;
        struct RawDepthCopy { Read sample; Write store; bool full_footprint{}; };
        // This joins the FragDepth draw to its sampled source and STORE, not
        // full-pixel coverage or a same-eye claim on the original scene depth.
        std::vector<RawDepthCopy> raw_depth_copies;
        struct SceneDepthStore {
            Operation begin;
            Write store;
            std::optional<Read> load;
            std::vector<Operation> draws;
            bool full_clear{};
        };
        std::vector<SceneDepthStore> scene_depth_stores;
        std::vector<uint64_t> depth_alpha_proven;
        struct AlphaTraceEvent {
            Operation operation;
            VkDeviceMemory allocation{};
            uint64_t allocation_generation{};
            uintptr_t source{};
            uint64_t source_generation{};
            VkImageLayout old_layout{},new_layout{};
            uint32_t mip{},levels{},family{};
            const char* action{};
            bool complete{};
            const char* following_action{};
            uintptr_t following_resource{};
            VkFence fence{};
        };
        struct DepthAlphaFenceRead {
            Operation draw,copy,ready;
            VkImage image{};
            uint64_t image_generation{};
            uint32_t element{},mip{};
            StockTextureUploadFences::Receipt completion;
        };
        std::optional<DepthAlphaFenceRead> depth_alpha_fence_read;
        struct DepthAlphaVisibilityMiss {
            Operation draw, copy, ready;
            VkImage image{};
            uint64_t image_generation{};
            VkDeviceMemory allocation{};
            uint64_t allocation_generation{};
            VkDeviceSize allocation_offset{},allocation_size{};
            VkFormat format{};
            VkImageUsageFlags usage{};
            VkImageLayout expected{}, tracked{};
            uint32_t element{}, mip{UINT32_MAX}, source_family{VK_QUEUE_FAMILY_IGNORED};
            const char* reason{};
            std::array<AlphaTraceEvent,8> trace{};
            uint32_t trace_count{};
            Operation last_ledger_clear;
            const char* last_ledger_clear_reason{};
            bool trace_capacity_exhausted{};
        };
        std::optional<DepthAlphaVisibilityMiss> depth_alpha_visibility_miss;
        struct WorldLoads {
            struct Attachment {
                PrivateCameraResources::ImageSlice image;
                uint32_t index{};
                VkImageAspectFlags required{}, visible{};
                std::optional<Read> load;
                std::optional<Write> store;
            };
            Operation begin, end;
            std::array<Attachment,6> attachments;
        };
        // Literal attachment reads and stores for the walking MRT scope.
        // Even a complete visibility set is not same-eye or draw coverage.
        std::vector<WorldLoads> world_loads;
        struct SceneZoneAccess {
            enum class Site { WorldLoad, BeforeReflectionLoad, AfterReflectionLoad, ReflectionFetch };
            Site site{};
            Operation operation;
            PrivateCameraResources::ImageSlice image;
            VkImageLayout prior_layout{};
            // Last tracked STORE is not a visibility grant or pixel coverage.
            std::optional<Write> prior;
            std::optional<Read> visible;
            Operation invalidated;
            std::optional<PrivateCameraResources::Submission::Execution::Kind> invalidation_kind;
            std::optional<Write> stored;
        };
        std::vector<SceneZoneAccess> scene_zone;
        // Independent full-mip neutral clears and exact same-format copies.
        // A write alone is never a certificate for either.
        std::vector<Write> neutral_clears;
        struct Copy { Read input; Write output; };
        std::vector<Copy> copies;
        struct MotionSnapshot { Operation draw; uint64_t transaction{}; Read velocity, depth; };
        std::vector<MotionSnapshot> motion_snapshots;
        struct Invalidation { PrivateCameraResources::ImageSlice image; Operation operation; };
        // An empty operation is a submission-start invalidation (e.g. WSI
        // reacquire). Nonempty coordinates preserve same-submit ordering.
        std::vector<Invalidation> unknown;
    };
    Report submitted(const PrivateCameraResources::Submission& submission,bool trace_scene_zone=false,
        std::optional<PrivateCameraImageLineage::Camera> cluster_eye={});
    struct HbaoDepthInputs {
        Write raw, mip0;
        Read authored_depth, mip0_input;
        PrivateCameraResources::Submission::Mip0Footprint footprint;
    };
    // Record-time inputs from submitted graphics only. The subsequent
    // compute submit must still import these same versions via its wait.
    std::optional<HbaoDepthInputs> hbao_depth_inputs(VkQueue graphics,
        const PrivateCameraResources::ImageSlice& raw,const PrivateCameraResources::ImageSlice& pyramid) const;
    // Special-purpose same-submit proof of coverage and Vulkan visibility.
    // Establishing the mip-zero writer's scene/eye ancestry is a separate step.
    static std::optional<Report::SsrMipChain> ssr_mip_chain(const PrivateCameraResources::Submission& submit,
        const Report& report,const Report::SsrRayExecution& ray);
    void reset();
    void retire_alpha_image(VkImage image);
    // Bounded, opt-in submit metadata only; this is not GPU completion proof.
    void enable_alpha_history(bool enabled) { m_alpha_history_enabled=enabled; }
    size_t retained_images() const { return m_images.size(); }

    // Exact walking-pass framebuffer recipe. This does NOT allocate a
    // framebuffer, retain native attachments, or authorize uninitialized LOAD.
    // Keep native views/render pass alive through retirement of all resulting
    // recordings. A matching secondary must be recorded against the private
    // framebuffer too; patching only the primary is not supported.
    struct SceneZoneFramebuffer {
        VkRenderPass render_pass{};
        VkFramebuffer original{};
        uint64_t render_pass_generation{}, framebuffer_generation{};
        VkExtent2D extent{};
        uint32_t attachment_count{}, zone_index{};
        std::array<VkImageView,7> views{};
        Report::SceneZoneAccess::Site site{};
        VkFramebufferCreateInfo create_info() const noexcept;
        std::optional<VkCommandBufferInheritanceInfo> inheritance(
            const VkCommandBufferInheritanceInfo& source,VkFramebuffer replacement) const noexcept;
    };
    static std::optional<SceneZoneFramebuffer> scene_zone_framebuffer(
        const PrivateCameraResources::RenderPassScope& scope,const VkFramebufferCreateInfo& original,
        const PrivateCameraResources::ImageSlice& original_zone,const PrivateCameraSharedImage& replacement);
    // Match the actual pinned reflection draw and replace only its set 0,
    // binding 9. The caller retains the image and original sampler in the
    // combined private set; this is not shader execution or eye admission.
    static std::optional<PrivateCameraImageBinding> scene_zone_sample(
        const PrivateCameraResources::RecordedCameraCommand& call,
        const PrivateCameraResources::ImageSlice& original_zone,const PrivateCameraSharedImage& replacement);
    static std::optional<PrivateCameraImageBinding> packed_scene_zone_sample(
        const PrivateCameraResources::RecordedCameraCommand& call,
        const PrivateCameraResources::ImageSlice& original_zone,const PrivateCameraSharedImage& replacement);

private:
    struct ClusterWrites {
        Position position;
        std::array<Operation,3> writers{};
        std::array<PrivateCameraResources::ShaderBufferAccess,3> outputs;
        PrivateCameraResources::Submission::ReflectionClusterInputs inputs;
        uint32_t passes{}, barriers{}, probe_count{};
        std::optional<Report::ClusterParents> parents;
        std::vector<BinaryWait> imports;
        std::optional<PrivateCameraImageLineage::Camera> eye;
    };
    std::optional<ClusterWrites> m_clusters;
    void cluster_execution(const PrivateCameraResources::Submission&,const PrivateCameraResources::Submission::Execution&,
        Operation,Report&,const std::optional<PrivateCameraImageLineage::Camera>& cluster_eye);
    void cluster_waits(const PrivateCameraResources::Submission&,uint32_t);
    static std::optional<PrivateCameraImageBinding> scene_zone_sample_impl(
        const PrivateCameraResources::RecordedCameraCommand& call,
        const PrivateCameraResources::ImageSlice& original_zone,const PrivateCameraSharedImage& replacement,bool packed);
    struct Grant { Operation operation; VkPipelineStageFlags stages{}; VkAccessFlags accesses{}; uint64_t token{}; };
    struct OcclusionWrite {
        Operation dispatch;
        Position position;
        PrivateCameraResources::ShaderImageAccess storage;
        std::optional<BinaryWait> handoff;
        std::shared_ptr<const Report::OcclusionChain> chain;
    };
    struct AoNoiseUpload {
        Operation upload, layout_ready;
        Position upload_position, layout_position;
        bool local_visible{};
        std::optional<BinaryWait> handoff;
    };
    struct State { PrivateCameraResources::ImageSlice image; std::optional<Write> write;
        VkImageLayout layout{VK_IMAGE_LAYOUT_UNDEFINED}; std::vector<Grant> grants;
        std::optional<OcclusionWrite> occlusion;
        Position write_position, layout_position;
        std::optional<BinaryWait> depth_wait;
        std::optional<Report::OcclusionLowDepth> pyramid;
        std::optional<Read> ao_depth_source;
        std::optional<PrivateCameraResources::Submission::Mip0Footprint> mip0_footprint;
        bool full_raw_depth{};
        bool scene_zone_world{};
        std::optional<AoNoiseUpload> noise;
        Operation last_unknown;
        std::optional<PrivateCameraResources::Submission::Execution::Kind> last_unknown_kind;
    };
    Report::SceneZoneAccess scene_zone_access(Report::SceneZoneAccess::Site site,
        const PrivateCameraResources::ImageSlice& image,Operation op) const;
    std::optional<Report::AoNoiseRead> ao_noise_read(
        const PrivateCameraResources::ShaderImageAccess& sample,Operation op) const;
    static bool occlusion_image(const PrivateCameraResources::ImageSlice& image);
    void accept_waits(const PrivateCameraResources::Submission& submit, uint32_t batch);
    void occlusion_full_depth(const PrivateCameraResources::RecordedCameraCommand& call, Operation dispatch, Report& report);
    void occlusion_low_depth(const PrivateCameraResources::RecordedCameraCommand& call, Operation dispatch, Report& report);
    std::shared_ptr<const Report::OcclusionChain> occlusion_chain(const PrivateCameraResources::Submission& submit,
        Operation filter, const PrivateCameraResources::ShaderImageAccess& output, const Report& report) const;
    std::optional<Report::OcclusionLowDepth> downsample(const PrivateCameraResources::RecordedCameraCommand& call,
        const PrivateCameraResources::ShaderImageAccess& output, Operation dispatch,
        const PrivateCameraResources::Submission::DownsampleUniform& uniform) const;
    static bool same(const PrivateCameraResources::ImageSlice& a, const PrivateCameraResources::ImageSlice& b);
    static bool supported(const PrivateCameraResources::ImageSlice& image);
    State* state(const PrivateCameraResources::ImageSlice& image);
    void clear_images(bool keep_alpha=false,const char* reason="unspecified") noexcept;
    template<class Visit>
    bool visit_overlapping(const PrivateCameraResources::ImageSlice& image, Visit&& visit);
    void unknown(const PrivateCameraResources::ImageSlice& image, Report& report, Operation operation = {},
        bool exact_higher_mips = false, bool observe_alpha = true);
    static constexpr uint32_t max_alpha_mips=16;
    struct AlphaMip {
        VkImageLayout layout{VK_IMAGE_LAYOUT_UNDEFINED};
        Operation upload, ready, transfer_ready, preserved;
        Position position;
        bool fragment_visible{}, transfer_visible{};
    };
    struct AlphaTexture {
        PrivateCameraResources::ImageSlice image;
        std::array<AlphaMip,max_alpha_mips> mips;
    };
    AlphaTexture* alpha_texture(const PrivateCameraResources::ImageSlice&,bool create);
    void erase_alpha_texture(VkImage image);
    void invalidate_alpha(const PrivateCameraResources::ImageSlice&,bool aliases_only=false,bool forget_layout=false);
    void alpha_barrier(const PrivateCameraResources::BarrierCommand&,const PrivateCameraResources::ImageBarrier&,
        Operation,Position);
    void alpha_upload(const PrivateCameraResources::ImageMutation&,Operation);
    void alpha_copy(const PrivateCameraResources::ImageTransfer&,Operation,Position);
    void observe_alpha_submit(const PrivateCameraResources::Submission&);
    void trace_alpha(const PrivateCameraResources::ImageSlice&,const Report::AlphaTraceEvent&);
    void trace_unresolved_alpha(VkImage,const Report::AlphaTraceEvent&);
    void fill_alpha_history(Report::DepthAlphaVisibilityMiss&) const;
    bool alpha_handoff(const PrivateCameraResources::ImageSlice&,Position,Position,VkPipelineStageFlags) const;
    bool keep_alpha_after_rejection(const PrivateCameraResources::Submission&,uint64_t failed_execution);
    bool alpha_texture_visible(const PrivateCameraResources::ShaderImageAccess&,Operation,
        const std::optional<StockTextureUploadFences::Snapshot>&,Report::DepthAlphaVisibilityMiss&,
        std::optional<Report::DepthAlphaFenceRead>&) const;
    void write(const PrivateCameraResources::ImageSlice& image, Operation op,
        VkPipelineStageFlags stages, VkAccessFlags access, VkImageLayout layout, Report& report,
        Encoding encoding = Encoding::Unspecified);
    enum class SubmitSample { None, Occlusion, DepthAlpha };
    void read(const PrivateCameraResources::ImageSlice& image, Operation op,
        VkPipelineStageFlags stages, VkAccessFlags access, VkImageLayout layout, Report& report,
        const PrivateCameraResources::ShaderImageAccess* descriptor = nullptr, SubmitSample snapshot = SubmitSample::None);
    void grant(State& state, Operation op, VkPipelineStageFlags source_stages,
        VkAccessFlags source_access, VkPipelineStageFlags destination_stages, VkAccessFlags destination_access);
    void barriers(const PrivateCameraResources::BarrierCommand& event, Operation op, Report& report);
    void render_pass(const PrivateCameraResources::RenderPassBoundary& event, Operation op, Report& report);
    uint64_t m_sequence{}, m_submit{};
    VkQueue m_queue{};
    bool m_previous_legacy_sync{};
    bool m_trace_scene_zone{};
    std::optional<PrivateCameraResources::Submission::Execution::Kind> m_trace_kind;
    Position m_position{};
    std::map<VkImage,State> m_images;
    using AllocationKey=std::pair<VkDeviceMemory,uint64_t>;
    std::map<VkImage,AlphaTexture> m_alpha_textures;
    struct AlphaHistory {
        uint64_t generation{};
        VkDeviceMemory allocation{};
        uint64_t allocation_generation{};
        VkDeviceSize allocation_offset{},allocation_size{};
        VkFormat format{VK_FORMAT_UNDEFINED};
        std::array<Report::AlphaTraceEvent,8> entries{};
        uint32_t next{}, count{};
    };
    bool m_alpha_history_enabled{},m_alpha_history_exhausted{};
    std::map<VkImage,AlphaHistory> m_alpha_history;
    Operation m_alpha_history_clear, m_alpha_current_operation;
    VkFence m_alpha_current_fence{};
    uint32_t m_alpha_current_family{VK_QUEUE_FAMILY_IGNORED};
    const char* m_alpha_history_clear_reason{};
    std::map<AllocationKey,std::set<VkImage,std::less<VkImage>>> m_alpha_allocations;
    struct AlphaWait { BinaryWait edge; VkPipelineStageFlags stages; };
    std::vector<AlphaWait> m_alpha_waits;
    struct ImageInterval {
        VkImage image{};
        VkDeviceSize first{}, last{}, prefix_last{};
    };
    struct ImageIntervals {
        using Slice=PrivateCameraResources::ImageSlice;
        std::vector<ImageInterval> ranges;
        void insert(const Slice& image);
        void erase(const Slice& image);
        void update_prefix(size_t from) noexcept;
    };
    std::map<AllocationKey,ImageIntervals> m_image_allocations;
    std::set<VkImage,std::less<VkImage>> m_swapchain_images;
    std::map<VkImage,PrivateCameraResources::Submission::Acquisition> m_acquisitions;
};

} // namespace detroitvr
