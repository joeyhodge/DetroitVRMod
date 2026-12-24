#pragma once

#include <vulkan/vulkan.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace detroitvr {

inline bool private_camera_device_feature(const VkDeviceCreateInfo& info,VkBool32 VkPhysicalDeviceFeatures::*feature) noexcept {
    const VkPhysicalDeviceFeatures* core=info.pEnabledFeatures;
    const auto* node=static_cast<const VkBaseInStructure*>(info.pNext);
    for(unsigned n{};node && n<64;++n,node=node->pNext) {
        if(node->sType==VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2) {
            if(core) return false;
            core=&reinterpret_cast<const VkPhysicalDeviceFeatures2*>(node)->features;
        } else if(node->sType==VK_STRUCTURE_TYPE_DEVICE_GROUP_DEVICE_CREATE_INFO) {
            if(reinterpret_cast<const VkDeviceGroupDeviceCreateInfo*>(node)->physicalDeviceCount>1) return false;
        }
    }
    return !node && core && (core->*feature)==VK_TRUE;
}

class PrivateReflectionCoverage {
public:
    enum class Result { Unavailable, Pending, Partial, Full };
    Result result() const noexcept;
    bool scoped() const noexcept {return bool(m_state);}

    static bool enabled(const VkDeviceCreateInfo& info) noexcept {
        return private_camera_device_feature(info,&VkPhysicalDeviceFeatures::occlusionQueryPrecise);
    }
private:
    struct State;
    std::shared_ptr<State> m_state;
    friend class PrivateCameraGpuBatch;
};

struct PrivateCameraGpuDispatch {
    using SetLoaderData=VkResult(VKAPI_PTR*)(VkDevice,void*);
    VkDevice device{};
    bool independent_blend_enabled{};
    VkPhysicalDeviceMemoryProperties memory_properties{};
    PFN_vkCreateBuffer create_buffer{};
    PFN_vkDestroyBuffer destroy_buffer{};
    PFN_vkGetBufferMemoryRequirements buffer_requirements{};
    PFN_vkAllocateMemory allocate_memory{};
    PFN_vkFreeMemory free_memory{};
    PFN_vkBindBufferMemory bind_memory{};
    PFN_vkMapMemory map_memory{};
    PFN_vkUnmapMemory unmap_memory{};
    PFN_vkFlushMappedMemoryRanges flush_memory{};
    PFN_vkCreateDescriptorPool create_pool{};
    PFN_vkDestroyDescriptorPool destroy_pool{};
    PFN_vkAllocateDescriptorSets allocate_sets{};
    PFN_vkUpdateDescriptorSets update_sets{};
    PFN_vkCreateFence create_fence{};
    PFN_vkDestroyFence destroy_fence{};
    PFN_vkGetFenceStatus fence_status{};
    PFN_vkQueueSubmit queue_submit{};
    VkPhysicalDevice physical_device{};
    PFN_vkGetPhysicalDeviceImageFormatProperties image_format_properties{};
    PFN_vkCreateImage create_image{};
    PFN_vkDestroyImage destroy_image{};
    PFN_vkGetImageMemoryRequirements2 image_requirements{};
    PFN_vkBindImageMemory bind_image{};
    PFN_vkCreateImageView create_image_view{};
    PFN_vkDestroyImageView destroy_image_view{};
    PFN_vkCreateShaderModule create_shader_module{};
    PFN_vkDestroyShaderModule destroy_shader_module{};
    PFN_vkCreateComputePipelines create_compute_pipelines{};
    PFN_vkCreateGraphicsPipelines create_graphics_pipelines{};
    PFN_vkDestroyPipeline destroy_pipeline{};
    PFN_vkCreateRenderPass create_render_pass{};
    PFN_vkDestroyRenderPass destroy_render_pass{};
    PFN_vkCreateFramebuffer create_framebuffer{};
    PFN_vkDestroyFramebuffer destroy_framebuffer{};
    PFN_vkCreateCommandPool create_command_pool{};
    PFN_vkDestroyCommandPool destroy_command_pool{};
    PFN_vkAllocateCommandBuffers allocate_commands{};
    PFN_vkBeginCommandBuffer begin_command{};
    PFN_vkEndCommandBuffer end_command{};
    SetLoaderData set_loader_data{};
    bool layer_dispatch{};
    VkPhysicalDeviceLimits limits{};
    PFN_vkGetDescriptorSetLayoutSupport descriptor_layout_support{};
    PFN_vkCreateDescriptorSetLayout create_descriptor_layout{};
    PFN_vkDestroyDescriptorSetLayout destroy_descriptor_layout{};
    PFN_vkCreatePipelineLayout create_pipeline_layout{};
    PFN_vkDestroyPipelineLayout destroy_pipeline_layout{};
    bool precise_coverage_enabled{};
    PFN_vkCreateQueryPool create_query_pool{};
    PFN_vkDestroyQueryPool destroy_query_pool{};
    PFN_vkGetQueryPoolResults query_results{};

    static PrivateCameraGpuDispatch load(VkDevice device,
        const VkPhysicalDeviceMemoryProperties& memory_properties,
        PFN_vkGetDeviceProcAddr next, VkPhysicalDevice physical = VK_NULL_HANDLE,
        PFN_vkGetPhysicalDeviceImageFormatProperties image_formats = nullptr);
    bool valid() const noexcept;
    bool images_valid() const noexcept;
    bool compute_valid() const noexcept;
};

struct CameraDescriptorElements {
    uint32_t binding{};
    uint32_t first_element{};
    uint32_t count{};
};

struct PrivateCameraBufferBinding;
struct PrivateCameraImageBinding;

// A CPU update lease, not GPU ownership. The batch keeps the pool until its
// recordings/fences retire. Collection closes this lease under the same lock
// used for forwarding, so an observer can never update a freed private set.
class PrivateCameraDescriptorLease {
public:
    VkDescriptorSet set() const noexcept;
    bool current() const noexcept;
    bool matches(VkDescriptorSet source, VkDescriptorSetLayout layout,
        std::span<const PrivateCameraBufferBinding> replacements) const noexcept;
    bool matches(VkDescriptorSet source, VkDescriptorSetLayout layout,
        std::span<const PrivateCameraBufferBinding> buffers,
        std::span<const PrivateCameraImageBinding> images) const noexcept;
    void invalidate() const noexcept;
    bool copy_from(VkDescriptorSet source, std::span<const CameraDescriptorElements> ranges) const noexcept;
private:
    struct State;
    std::shared_ptr<State> m_state;
    friend class PrivateCameraGpuBatch;
    friend class PrivateCameraSceneZone;
};

struct PrivateCameraDescriptor {
    VkDescriptorSet set{};
    VkBuffer buffer{};
    std::vector<uint32_t> dynamic_offsets{};
    PrivateCameraDescriptorLease updates;
};

// An allocation exported by a private batch, never a borrowed game VkBuffer.
// Consumer descriptor batches retain it independently of the producer recording.
class PrivateCameraSharedBuffer {
public:
    struct Allocation {
        VkDevice device{}; VkBuffer buffer{}; VkDeviceMemory memory{};
        VkDeviceSize size{}, memory_size{}; VkBufferUsageFlags usage{};
    };
    // Actual creation/bind metadata, not a new retention or completion lease.
    std::optional<Allocation> allocation() const noexcept;
    bool same_allocation(const PrivateCameraSharedBuffer& other) const noexcept { return m_state == other.m_state; }
    VkBuffer buffer() const noexcept;
    VkDeviceSize size() const noexcept;
    bool supports(VkDevice device, VkBufferUsageFlags usage) const noexcept;
    // Retained from a host upload; no game memory or GPU content is read.
    std::span<const std::byte> uploaded_bytes() const noexcept;
    explicit operator bool() const noexcept { return buffer() != VK_NULL_HANDLE; }
private:
    struct State;
    std::shared_ptr<State> m_state;
    friend class PrivateCameraGpuBatch;
};

// Unforgeable creation metadata, NOT a GPU-completion or cross-batch lease.
// Only the creating batch owns the pipeline; external capsules cannot keep it
// alive or resurrect it after collection. Code stays immutable in the capsule.
class PrivateCameraSharedPipeline {
public:
    struct Allocation {
        VkDevice device{};
        VkPipeline pipeline{};
        VkPipelineLayout layout{};
        uint64_t generation{};
        VkPipelineBindPoint bind_point{};
        bool operator==(const Allocation&) const = default;
    };
    std::optional<Allocation> allocation() const noexcept;
    std::span<const uint32_t> code() const noexcept;
    bool current() const noexcept;
    explicit operator bool() const noexcept { return current(); }
private:
    struct State;
    std::shared_ptr<State> m_state;
    friend class PrivateCameraGpuBatch;
};

// Like SharedBuffer, this is an identity handle, not a GPU-completion lease.
// Retain in every recording batch (including a history keeper) BEFORE the
// producer retires. An unretained external handle cannot resurrect storage.
class PrivateCameraSharedImage {
public:
    struct Allocation {
        VkDevice device{}; VkImage image{}; VkImageView view{}; VkDeviceMemory memory{};
        VkDeviceSize memory_size{}; VkExtent2D extent{}; VkFormat storage{}, sampled{};
        VkImageUsageFlags usage{};
        bool scene_zone_unknown{};
    };
    std::optional<Allocation> allocation() const noexcept;
    bool same_allocation(const PrivateCameraSharedImage& other) const noexcept { return m_state == other.m_state; }
    VkImage image() const noexcept;
    VkImageView view() const noexcept;
    VkExtent2D extent() const noexcept;
    VkFormat storage_format() const noexcept;
    VkFormat sampled_format() const noexcept;
    explicit operator bool() const noexcept { return image()!=VK_NULL_HANDLE; }
private:
    struct State;
    std::shared_ptr<State> m_state;
    friend class PrivateCameraGpuBatch;
};

struct PrivateCameraImageBinding {
    uint32_t binding{}, element{};
    PrivateCameraSharedImage image;
    VkSampler sampler{}; // original sampler for combined-image descriptors
    VkImageLayout layout{VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
};

struct PrivateCameraBufferBinding {
    uint32_t binding{}, element{};
    VkBuffer buffer{}; // owned here or backed by shared; never a game allocation
    VkDeviceSize range{}; // rebased at zero, including dynamic descriptor offsets
    PrivateCameraSharedBuffer shared; // required for an allocation from another batch
};

// One immutable camera/pose/recording batch, NOT two writable parity slots.
// Source descriptors must be externally synchronized and their layout/live
// generation verified by the caller. Inputs are private CPU snapshots, never
// reads of GPU-written memory. Callbacks must bypass this layer's interceptors.
//
// Camera descriptors are immutable after seal(). An explicitly registered
// update lease may mirror non-camera UPDATE_AFTER_BIND elements. Batches may be shared by secondary
// command buffers on ONE queue: every submission using them passes submit().
// Cross-queue ownership/transfer is intentionally not inferred here.
// Retire only after ALL referencing recordings are reset/freed. Collection
// additionally waits for OUR fences, not application fences that may be reset.
class PrivateCameraSceneZone;
class PrivateCameraPackedZone;
class PrivateReflectionPipelineRecipe;
class PrivateCameraGpuBatch {
    friend class PrivateCameraPackedSubmit;
public:
    explicit PrivateCameraGpuBatch(PrivateCameraGpuDispatch dispatch);
    ~PrivateCameraGpuBatch();
    PrivateCameraGpuBatch(const PrivateCameraGpuBatch&) = delete;
    PrivateCameraGpuBatch& operator=(const PrivateCameraGpuBatch&) = delete;

    VkResult clone(VkDescriptorSet source_set, VkDescriptorSetLayout layout,
        std::span<const VkDescriptorSetLayoutBinding> layout_bindings,
        std::span<const CameraDescriptorElements> initialized_elements,
        uint32_t camera_binding, uint32_t camera_element,
        std::span<const uint32_t> dynamic_offsets,
        std::span<const std::byte> camera_bytes, VkDescriptorPoolCreateFlags source_pool_flags,
        PrivateCameraDescriptor& output);

    // Uninitialized GPU-owned storage. The caller must record a complete
    // producer/copy and the required dependencies before any consumer reads.
    // This method does NOT map/read game GPU data or claim valid contents.
    VkResult storage(VkDeviceSize size, VkBuffer& output);
    // GPU-seeded UBO: preserve native tail bytes with a transfer, then update
    // only the verified temporal prefix. Never maps an application buffer.
    VkResult uniform_storage(VkDeviceSize size, VkBuffer& output);
    // Immutable host-written UBO with no descriptor set of its own. The
    // consuming clone retains it and binds it alongside the other overrides.
    VkResult upload_uniform(std::span<const std::byte> bytes, VkBuffer& output);
    // Creates a private "main" compute pipeline, not a borrowed game pipeline.
    // The layout/SPIR-V must be caller-validated and compatible. Commands and
    // layout ownership remain with the caller; at most 16 pipelines per batch.
    // Only the temporary shader module is released before recordings retire.
    // Failure leaves output unchanged and never escapes as an exception.
    VkResult compute_pipeline(VkPipelineLayout layout, std::span<const uint32_t> words,
        VkPipeline& output) noexcept;
    // Creation identity, independent of handle reuse and original/native shader
    // identity. Zero means this batch does not currently own that pipeline.
    uint64_t pipeline_generation(VkPipeline pipeline) const noexcept;
    PrivateCameraSharedPipeline share_pipeline(VkPipeline pipeline) const noexcept;
    PrivateCameraSharedBuffer share(VkBuffer buffer);
    // Lifetime-only batch for recorded barriers, which reference buffers even
    // when no descriptor using that buffer has been recorded yet.
    bool retain(std::span<const PrivateCameraSharedBuffer> buffers);
    // Uninitialized, dedicated 2D sampled/transfer storage. Caller must record
    // copies/clears and layout/visibility dependencies; allocation is NOT valid
    // history. This never reads back GPU data or writes original game images.
    VkResult history_image(VkExtent2D extent, VkFormat storage_format,
        VkFormat sampled_format, PrivateCameraSharedImage& output);
    // The walking scene-zone MRT attachment and reflection input share these
    // exact R8 bytes. Creation never initializes the image or authorizes LOAD.
    static constexpr VkImageUsageFlags scene_zone_usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
        VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
        VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    VkResult scene_zone_image(VkExtent2D extent, PrivateCameraSharedImage& output);
    // Cold-only scene-zone backing: R is the native normalized zone, G is
    // validity written by the same fragment. Never accepts a legacy R8 copy.
    static constexpr VkFormat scene_zone_mask_format=VK_FORMAT_R8G8_UNORM;
    static constexpr VkImageUsageFlags scene_zone_mask_usage=VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
        VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    VkResult scene_zone_mask_image(VkExtent2D extent, PrivateCameraSharedImage& output);
    struct ZoneSeed {
        VkImageMemoryBarrier to_clear{},to_color{};
        VkClearColorValue value{};
    };
    bool clear_scene_zone_mask(VkCommandBuffer command,VkQueue queue,
        const PrivateCameraSharedImage& image,PFN_vkCmdPipelineBarrier barrier,PFN_vkCmdClearColorImage clear,
        ZoneSeed* emitted=nullptr);
    // Full private-to-private seed, outside a render pass. The renderer must
    // prove the prior same-eye STORE, matching camera epoch and resting color
    // layout. A fence or allocation alone does not prove those contents.
    // The destination must not have been used and the command must run on
    // the verified graphics queue, under the same external sync as submit.
    // No CPU readback and no copy from Detroit's retained mono image.
    bool copy_scene_zone_history(VkCommandBuffer command, VkQueue queue,
        PrivateCameraGpuBatch& producer, const PrivateCameraSharedImage& previous,
        const PrivateCameraSharedImage& next, PFN_vkCmdPipelineBarrier barrier, PFN_vkCmdCopyImage copy);
    bool retain_images(std::span<const PrivateCameraSharedImage> images);
    // Apply only to a private clone made by THIS unsealed batch. The private
    // UBO clone and image overrides stay in one set; binding a second set
    // would undo the first redirection. Later update leases protect both.
    bool redirect_history_images(const PrivateCameraDescriptor& descriptor,
        std::span<const PrivateCameraImageBinding> replacements);
    // Redirect a producer's input AND output, or multiple generated consumers,
    // in ONE clone. Binding two single-replacement clones of the same set would
    // silently undo the first replacement. Shared producer outputs survive all
    // consumer recordings/fences. This is not camera or synchronization proof.
    VkResult clone_buffers(VkDescriptorSet source_set, VkDescriptorSetLayout layout,
        std::span<const VkDescriptorSetLayoutBinding> layout_bindings,
        std::span<const CameraDescriptorElements> initialized_elements,
        std::span<const uint32_t> dynamic_offsets,
        std::span<const PrivateCameraBufferBinding> replacements,
        VkDescriptorPoolCreateFlags source_pool_flags, PrivateCameraDescriptor& output);

    struct ReflectionSet {VkDescriptorSet set{}; VkPipelineLayout layout{};};
    // Image order: b4[0..127], then b5..b9. Buffer order: b24,b25,b52,b53,b54.
    // Borrowed descriptors must stay alive and refer to validated, effective
    // slices. Does not copy or alter the native descriptor set.
    VkResult reflection_descriptor_set(std::span<const VkDescriptorImageInfo,133> images,
        std::span<const VkDescriptorBufferInfo,5> buffers,ReflectionSet& output) noexcept;

    bool seal() noexcept;
    // Owned, one-shot commands. The renderer supplies a verified queue family
    // and must keep borrowed objects and every recorded dependency valid.
    // The pool and all commands retire with this batch, never with the game pool.
    VkCommandBuffer begin_owned(VkQueue queue,uint32_t queue_family,
        const VkCommandBufferInheritanceInfo* inheritance=nullptr) noexcept;
    bool end_owned(VkCommandBuffer command) noexcept;
    bool recording_owned(VkCommandBuffer command) const noexcept;
    // Only for self-contained work on the same externally synchronized queue.
    // Primaries execute once in allocation order. This is not an eye receipt.
    VkResult submit_owned(VkQueue queue) noexcept;
    // Same external queue lock as the game submission. Preserves the game's
    // fence and all semaphore/command/pNext payloads. No queue/device idle.
    VkResult submit(VkQueue queue, uint32_t count, const VkSubmitInfo* submits, VkFence game_fence);
    // Multiple immutable batches can share one game submission. After that
    // submission succeeds, record a completion marker without resubmitting it.
    // Caller holds the SAME queue lock; on any failure the batch stays pinned.
    VkResult track_submitted(VkQueue queue);
    // Share one marker across all chunks touched by ONE original submission.
    static VkResult track_submitted(std::span<PrivateCameraGpuBatch*> batches, VkQueue queue);
    void abandon_completion() noexcept;
    void retire_recordings() noexcept;
    // Poll real submission markers WITHOUT retiring descriptors or history
    // storage. A sealed recording alone is NOT a completed GPU submission.
    VkResult poll_submitted();
    VkResult collect();
    // Terminal device teardown only: submitters/recorders are stopped and this
    // is the actual result of vkDeviceWaitIdle on m_api.device. Frees children
    // BEFORE vkDestroyDevice, including an untrackable/lost-device submission.
    VkResult finish_device_shutdown(VkResult device_wait_idle_result);
    bool empty() const noexcept { return m_resources.empty() && m_borrowed.empty() && m_images.empty() &&
        m_pipelines.empty() && m_render_scopes.empty() && !m_owned_pool && m_fences.empty() && m_shared_fences.empty() &&
        !m_reflection_coverage.scoped(); }
    bool completion_unknown() const noexcept { return m_completion_unknown; }
    bool descriptors_current() const noexcept;

private:
    friend class PrivateCameraSceneZone;
    friend class PrivateCameraPackedZone;
    friend struct PrivateCameraCoverageTestAccess;
    struct RenderScope {VkRenderPass pass{};VkFramebuffer framebuffer{};uint64_t generation{};};
    VkResult packed_render_scope(const VkRenderPassCreateInfo& pass,const VkFramebufferCreateInfo* framebuffer,
        RenderScope& output);
    bool owns_render_scope(const RenderScope& scope) const noexcept;
    bool owns_draw_descriptor(const PrivateCameraDescriptor& descriptor,VkDescriptorSet source,
        VkDescriptorSetLayout layout,std::span<const uint32_t> original_offsets,
        std::span<const PrivateCameraBufferBinding> buffers) const noexcept;
    void destroy_render_scopes() noexcept;
    std::pair<VkQueryPool,PrivateReflectionCoverage> reflection_query(VkCommandBuffer command,VkExtent2D extent);
    void accept_reflection_query(VkCommandBuffer command,const PrivateReflectionCoverage& coverage) noexcept;
    void destroy_reflection_query() noexcept;
    bool tag_scene_zone_unknown(const PrivateCameraSharedImage& image);
    VkResult graphics_fragment_pipeline(const VkGraphicsPipelineCreateInfo& original,
        VkShaderModule native_fragment, std::span<const uint32_t> words, VkPipeline& output) noexcept;
    VkResult reflection_pipeline(const PrivateReflectionPipelineRecipe& recipe,VkPipelineLayout layout,VkRenderPass pass,
        std::span<const uint32_t> vertex,std::span<const uint32_t> fragment,VkPipeline& output) noexcept;
    VkResult create_private_pipeline(VkPipelineLayout layout, std::span<const uint32_t> words,
        const VkGraphicsPipelineCreateInfo* graphics, VkShaderModule native_fragment, VkPipeline& output) noexcept;
    bool clear_scene_zone_unknown(VkCommandBuffer command, VkQueue queue,
        const PrivateCameraSharedImage& image, PFN_vkCmdPipelineBarrier barrier, PFN_vkCmdClearColorImage clear);
    bool clear_scene_zone_impl(VkCommandBuffer command,VkQueue queue,const PrivateCameraSharedImage& image,
        PFN_vkCmdPipelineBarrier barrier,PFN_vkCmdClearColorImage clear,bool mask,ZoneSeed* emitted=nullptr);
    bool copy_scene_zone_impl(VkCommandBuffer command, VkQueue queue, PrivateCameraGpuBatch& producer,
        const PrivateCameraSharedImage& previous, const PrivateCameraSharedImage& next,
        PFN_vkCmdPipelineBarrier barrier, PFN_vkCmdCopyImage copy, bool paired);
    enum class ImageRoute { History, LegacyZone, PackedZone };
    bool redirect_images_impl(const PrivateCameraDescriptor& descriptor,
        std::span<const PrivateCameraImageBinding> replacements, ImageRoute route);
    struct Resource {
        VkBuffer buffer{};
        VkDeviceMemory memory{};
        VkDescriptorPool pool{};
        VkDeviceSize size{};
        VkDeviceSize memory_size{};
        VkBufferUsageFlags usage{};
        PrivateCameraSharedBuffer shared;
        PrivateCameraDescriptorLease updates;
        VkDescriptorSetLayout descriptor_layout{};
        VkPipelineLayout pipeline_layout{};
        std::shared_ptr<const std::vector<std::byte>> uploaded;
    };
    void destroy(Resource& resource) noexcept;
    void destroy_compute_pipelines() noexcept;
    VkResult image_2d(VkExtent2D extent, VkFormat storage, VkFormat sampled,
        VkImageUsageFlags usage, PrivateCameraSharedImage& output);
    VkResult gpu_buffer(VkDeviceSize size, VkBufferUsageFlags usage, VkBuffer& output);
    VkResult host_buffer(std::span<const std::byte> bytes, VkBufferUsageFlags usage, Resource& output);
    VkResult poll();
    bool claim_queue(VkQueue queue);
    VkResult submit_impl(VkQueue queue, uint32_t count, const VkSubmitInfo* submits, VkFence game_fence);
    void destroy_recording_pool() noexcept;
    bool owns_command(VkCommandBuffer command,VkCommandBufferLevel level,bool ended) const noexcept;
    VkResult track_submitted_impl(VkQueue queue,bool packed_prefix);

    PrivateCameraGpuDispatch m_api{};
    std::vector<Resource> m_resources{};
    PrivateReflectionCoverage m_reflection_coverage;
    std::vector<PrivateCameraSharedBuffer> m_borrowed;
    size_t m_borrowed_bytes{};
    std::vector<PrivateCameraSharedImage> m_images;
    std::vector<PrivateCameraSharedImage> m_unseeded_zones;
    VkDeviceSize m_image_bytes{};
    std::vector<PrivateCameraSharedPipeline> m_pipelines;
    std::vector<RenderScope> m_render_scopes;
    std::vector<VkFence> m_fences{};
    struct Completion;
    std::vector<std::shared_ptr<Completion>> m_shared_fences{};
    std::vector<std::shared_ptr<PrivateCameraGpuBatch>> m_packed_keepers;
    std::size_t m_bytes{};
    VkQueue m_queue{};
    struct OwnedCommand {VkCommandBuffer command; VkCommandBufferLevel level; bool ended{};};
    std::vector<OwnedCommand> m_owned_commands;
    VkCommandPool m_owned_pool{};
    uint32_t m_owned_family{VK_QUEUE_FAMILY_IGNORED};
    bool m_owned_attempted{};
    bool m_packed_recording{},m_packed_closed{};
    bool m_sealed{};
    bool m_retired{};
    bool m_failed{};
    bool m_completion_unknown{};
};

} // namespace detroitvr
