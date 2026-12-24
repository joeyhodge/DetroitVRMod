#pragma once

#include "engine/QuanticRendererBridgeProbe.hpp"
#include "common/QuanticShaderContract.hpp"

#include <vulkan/vulkan.h>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace detroitvr {

class OpenXRRuntime;
struct OpenXRStereoView;

// Vulkan camera-binding discovery for Detroit's direct-import renderer. It is
// read-only by default; the separate opt-in sequential path can redirect only
// the retail camera producer/consumer blocks that pass exact descriptor,
// extent, live-camera, and coherent-submit correlation checks.
class VulkanCameraBindingProbe {
public:
    void configure(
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
        const std::optional<RendererViewFingerprint>& renderer_snapshot_fingerprint);
    void on_allocate_command_buffers(
        VkCommandPool command_pool,
        uint32_t command_buffer_count,
        const VkCommandBuffer* command_buffers);
    void on_free_command_buffers(
        VkCommandPool command_pool,
        uint32_t command_buffer_count,
        const VkCommandBuffer* command_buffers);
    void on_reset_command_buffer(VkCommandBuffer command_buffer);
    void on_reset_command_pool(VkCommandPool command_pool);
    void on_destroy_command_pool(VkCommandPool command_pool);
    void on_begin_command_buffer(VkCommandBuffer command_buffer, const VkCommandBufferBeginInfo* begin_info);
    void on_update_descriptor_sets(
        VkDevice device,
        PFN_vkUpdateDescriptorSets update_descriptor_sets,
        uint32_t write_count,
        const VkWriteDescriptorSet* writes,
        uint32_t copy_count,
        const VkCopyDescriptorSet* copies);
    void on_create_descriptor_set_layout(
        VkDescriptorSetLayout layout,
        const VkDescriptorSetLayoutCreateInfo* create_info);
    void on_destroy_descriptor_set_layout(VkDescriptorSetLayout layout);
    void on_create_pipeline_layout(
        VkPipelineLayout layout,
        const VkPipelineLayoutCreateInfo* create_info);
    void on_destroy_pipeline_layout(VkPipelineLayout layout);
    void on_create_framebuffer(VkFramebuffer framebuffer, const VkFramebufferCreateInfo* create_info);
    void on_destroy_framebuffer(VkFramebuffer framebuffer);
    void on_create_render_pass(VkRenderPass render_pass, const VkRenderPassCreateInfo* create_info);
    void on_destroy_render_pass(VkRenderPass render_pass);
    void on_begin_render_pass(VkCommandBuffer command_buffer, const VkRenderPassBeginInfo* begin_info);
    void on_bind_descriptor_sets(
        VkCommandBuffer command_buffer,
        VkPipelineBindPoint pipeline_bind_point,
        VkPipelineLayout layout,
        uint32_t first_set,
        uint32_t descriptor_set_count,
        const VkDescriptorSet* descriptor_sets,
        uint32_t dynamic_offset_count,
        const uint32_t* dynamic_offsets);
    void on_bind_pipeline(
        VkCommandBuffer command_buffer,
        VkPipelineBindPoint pipeline_bind_point,
        VkPipeline pipeline);
    bool prepare_verified_matrix_shader_create_info(
        const VkShaderModuleCreateInfo* original,
        VkShaderModuleCreateInfo& replacement) const;
    void on_create_shader_module(
        VkShaderModule shader_module,
        const VkShaderModuleCreateInfo* create_info,
        bool verified_matrix_replacement);
    void on_destroy_shader_module(VkShaderModule shader_module);
    void on_create_graphics_pipelines(
        uint32_t create_info_count,
        const VkGraphicsPipelineCreateInfo* create_infos,
        const VkPipeline* pipelines);
    void on_create_compute_pipelines(
        uint32_t create_info_count,
        const VkComputePipelineCreateInfo* create_infos,
        const VkPipeline* pipelines);
    void on_destroy_pipeline(VkPipeline pipeline);
    bool prepare_recorded_camera_command(
        VkCommandBuffer command_buffer,
        VkPipelineBindPoint pipeline_bind_point);
    bool bind_private_camera_command(
        VkDevice device,
        VkPhysicalDevice physical_device,
        PFN_vkGetPhysicalDeviceMemoryProperties get_memory_properties,
        PFN_vkGetDeviceProcAddr get_device_proc_addr,
        PFN_vkCmdBindDescriptorSets bind_descriptor_sets,
        VkCommandBuffer command_buffer,
        VkPipelineBindPoint pipeline_bind_point);
    bool restore_private_camera_command(
        PFN_vkCmdBindDescriptorSets bind_descriptor_sets,
        VkCommandBuffer command_buffer,
        VkPipelineBindPoint pipeline_bind_point);
    void release_private_resources(
        VkDevice device,
        PFN_vkGetDeviceProcAddr get_device_proc_addr);
    void on_draw(VkCommandBuffer command_buffer, bool indexed);
    void on_dispatch(VkCommandBuffer command_buffer);
    void on_execute_commands(
        VkCommandBuffer command_buffer,
        uint32_t command_buffer_count,
        const VkCommandBuffer* command_buffers);
    void on_create_buffer(VkBuffer buffer, const VkBufferCreateInfo* create_info);
    void on_destroy_buffer(VkBuffer buffer);
    void on_allocate_memory(VkDeviceMemory memory, const VkMemoryAllocateInfo* allocate_info);
    void on_free_memory(VkDeviceMemory memory);
    void on_bind_buffer_memory(VkBuffer buffer, VkDeviceMemory memory, VkDeviceSize memory_offset);
    void on_map_memory(VkDeviceMemory memory, VkDeviceSize offset, VkDeviceSize size, void* mapped_data);
    void on_unmap_memory(VkDeviceMemory memory);
    void on_flush_mapped_memory_ranges(uint32_t range_count, const VkMappedMemoryRange* ranges);
    // Host-coherent uniform buffers are not required to call vkFlush. Inspect
    // only the already-ranked final UBO ranges immediately before submission.
    bool on_queue_submit(
        VkQueue queue,
        uint32_t submit_count,
        const VkSubmitInfo* submits,
        const std::optional<RendererViewFingerprint>& renderer_snapshot_fingerprint);
    void on_cmd_copy_buffer(VkBuffer source, VkBuffer destination, uint32_t region_count, const VkBufferCopy* regions);
    // CPU-provided Vulkan command payloads are a separate, read-only route
    // for renderer data that never appears in mapped UBO memory.
    void on_cmd_push_constants(
        VkCommandBuffer command_buffer,
        VkShaderStageFlags stage_flags,
        uint32_t offset,
        uint32_t size,
        const void* values);
    void on_cmd_update_buffer(
        VkCommandBuffer command_buffer,
        VkBuffer destination,
        VkDeviceSize destination_offset,
        VkDeviceSize data_size,
        const void* data);
    std::optional<uint32_t> rendered_eye_pending() const noexcept;
    bool should_refresh_pose_for_render() const noexcept;
    bool world_rendering_observed() const noexcept {
        return m_world_rendering_observed.load(
            std::memory_order_acquire);
    }
    void confirm_eye_captured(uint32_t eye) noexcept;
    void on_present();
    bool prepare_same_frame_eye(uint32_t eye);
    void restore_same_frame_camera();
    bool flush_camera_writes(
        VkDevice device,
        PFN_vkFlushMappedMemoryRanges flush);
    void finish_frame();
    void reset();

private:
    struct CommandRef {
        VkCommandBuffer command_buffer{};
        uint64_t generation{};

        bool operator==(const CommandRef&) const = default;
    };

    struct CommandRefHash {
        std::size_t operator()(const CommandRef& command) const noexcept;
    };

    struct UniformBinding {
        VkBuffer buffer{};
        VkDeviceSize offset{};
        VkDeviceSize range{};
        uint32_t binding{};
        uint32_t array_element{};
        VkDescriptorType descriptor_type{VK_DESCRIPTOR_TYPE_MAX_ENUM};
        bool dynamic{};
    };

    struct DescriptorSetInfo {
        std::vector<UniformBinding> uniforms{};
        std::unordered_map<uint32_t, std::unordered_set<uint32_t>>
            initialized_elements{};
    };

    struct CommandState {
        struct PushConstantMatch {
            VkShaderStageFlags stage_flags{};
            uint32_t offset{};
            uint32_t size{};
            uint32_t matrix_offset{};
            uint32_t kind{};
        };

        struct InlineUploadMatch {
            VkBuffer destination{};
            VkDeviceSize destination_offset{};
            uint32_t kind{};
        };

        uint64_t generation{};
        VkCommandBufferUsageFlags begin_flags{};
        VkRenderPass render_pass{};
        VkFramebuffer framebuffer{};
        VkExtent2D extent{};
        VkPipeline pipeline{};
        VkPipelineLayout pipeline_layout{};
        std::unordered_map<uint32_t, VkDescriptorSet> descriptor_sets{};
        std::unordered_map<uint32_t, std::unordered_map<uint64_t, uint32_t>> dynamic_offsets{};
        VkPipeline compute_pipeline{};
        VkPipelineLayout compute_pipeline_layout{};
        std::unordered_map<uint32_t, VkDescriptorSet> compute_descriptor_sets{};
        std::unordered_map<uint32_t, std::unordered_map<uint64_t, uint32_t>> compute_dynamic_offsets{};
        std::optional<PushConstantMatch> push_constant_match{};
        std::vector<InlineUploadMatch> inline_upload_matches{};
    };

    struct CandidateKey {
        VkCommandBuffer command_buffer{};
        uint64_t command_generation{};
        VkRenderPass render_pass{};
        VkFramebuffer framebuffer{};
        VkPipeline pipeline{};
        VkDescriptorSet descriptor_set{};
        VkBuffer buffer{};
        VkDeviceSize offset{};
        VkDeviceSize range{};
        uint32_t set_index{};
        uint32_t binding{};
        uint32_t array_element{};

        bool operator==(const CandidateKey&) const = default;
    };

    struct CandidateKeyHash {
        std::size_t operator()(const CandidateKey& key) const noexcept;
    };

    struct Candidate {
        VkExtent2D extent{};
        uint64_t uses{};
        uint64_t last_submit_sequence{};
        bool indexed{};
        VkPipelineBindPoint bind_point{VK_PIPELINE_BIND_POINT_GRAPHICS};
    };

    struct BufferInfo {
        VkDeviceSize size{};
        VkBufferUsageFlags usage{};
        VkSharingMode sharing_mode{VK_SHARING_MODE_EXCLUSIVE};
        std::vector<uint32_t> queue_family_indices{};
        bool private_clone_supported{};
        VkDeviceMemory memory{};
        VkDeviceSize memory_offset{};
    };

    struct DescriptorLayoutInfo {
        VkDescriptorSetLayoutCreateFlags flags{};
        std::vector<VkDescriptorSetLayoutBinding> bindings{};
        std::vector<VkDescriptorBindingFlags> binding_flags{};
        std::string fingerprint{};
        bool supported{};
    };

    struct PipelineLayoutInfo {
        std::vector<VkDescriptorSetLayout> set_layouts{};
        std::string fingerprint{};
    };

    struct RenderPassInfo {
        std::string fingerprint{};
        uint32_t subpass_count{};
    };

    struct PipelineFingerprintInfo {
        std::string fingerprint{};
        std::vector<std::pair<VkShaderStageFlagBits, std::string>> stages{};
        std::string layout_fingerprint{};
        std::string render_pass_fingerprint{};
        bool replay_world_graphics{};
        bool replay_world_compute{};
        bool replay_viewport_producer{};
        // ABI evidence only. Never use a layout match alone to enable writes.
        std::vector<QuanticCameraBindingContract> camera_bindings{};
    };

    struct PrivateBufferPair {
        VkDevice device{};
        VkDeviceSize size{};
        std::array<VkBuffer, 3> buffers{};
        std::array<VkDeviceMemory, 3> memories{};
        VkBuffer control_buffer{};
        VkDeviceMemory control_memory{};
        std::byte* control_mapped{};
        VkDeviceSize control_size{};
        VkDescriptorPool patch_descriptor_pool{};
        std::array<VkDescriptorSet, 3> patch_descriptor_sets{};
    };

    struct GpuViewportPatchResources {
        VkDevice device{};
        VkDescriptorSetLayout descriptor_set_layout{};
        VkPipelineLayout pipeline_layout{};
        VkShaderModule shader_module{};
        VkPipeline pipeline{};
    };

    struct GpuViewportPatchConstants {
        uint32_t magic{};
        uint32_t record_word_offset{};
        uint32_t apply_fov{};
        uint32_t eye{};
        std::array<float, 16> local_pose{};
        std::array<float, 4> fov_scale_bias{};
    };

    struct PrivateDescriptorGeneration {
        VkDevice device{};
        VkDescriptorSet source_set{};
        VkDescriptorSetLayout layout{};
        VkBuffer source_buffer{};
        uint64_t source_generation{};
        VkDeviceSize camera_descriptor_offset{};
        VkDeviceSize camera_range{};
        uint32_t camera_binding{};
        uint32_t camera_array_element{};
        VkDescriptorType camera_descriptor_type{
            VK_DESCRIPTOR_TYPE_MAX_ENUM};
        VkDescriptorPool pool{};
        std::array<VkDescriptorSet, 3> sets{};
        bool camera_redirect_valid{};
    };

    struct PrivateCameraPatch {
        CandidateKey candidate{};
        Candidate candidate_info{};
        VkPipelineLayout pipeline_layout{};
        VkPipeline producer_pipeline{};
        VkDescriptorSet source_set{};
        VkBuffer source_buffer{};
        VkDeviceSize source_buffer_size{};
        VkDeviceSize descriptor_offset{};
        VkDeviceSize effective_offset{};
        VkDeviceSize range{};
        uint32_t set_index{};
        uint32_t binding{};
        uint32_t eye{};
        VkDescriptorType descriptor_type{VK_DESCRIPTOR_TYPE_MAX_ENUM};
        std::vector<uint32_t> dynamic_offsets{};
        std::vector<std::byte> bytes{};
        std::array<std::byte, 4096> expected_bytes{};
        std::array<std::byte, 4096> original_bytes{};
        std::array<bool, 2> valid_pairs{};
        std::array<bool, 2> expected_valid_pairs{};
        uint32_t expected_eye{};
        bool expected_was_patched{};
    };

    struct PrivateBoundCamera {
        PrivateCameraPatch patch{};
        uint64_t command_generation{};
        uint32_t buffer_slot{};
        uint32_t constants_slot{};
        VkPipelineBindPoint bind_point{VK_PIPELINE_BIND_POINT_MAX_ENUM};
        bool private_spass{};
        bool restore_pending{};
    };

    struct PrivateSpassResource {
        VkDevice device{};
        CandidateKey candidate{};
        VkPipelineBindPoint bind_point{VK_PIPELINE_BIND_POINT_MAX_ENUM};
        VkDescriptorSet source_set{};
        VkDescriptorSetLayout layout{};
        uint64_t source_generation{};
        VkDescriptorPool pool{};
        std::array<VkDescriptorSet, 2> sets{};
        std::array<VkBuffer, 2> buffers{};
        std::array<VkDeviceMemory, 2> memories{};
        std::array<std::byte*, 2> mapped{};
        std::vector<uint32_t> dynamic_offsets{};
        uint32_t camera_dynamic_offset{};
        uint32_t bound_slot{};
        std::array<std::byte, 4096> source_snapshot{};
        bool source_snapshot_valid{};
        bool camera_redirect_valid{};
    };

    struct MemoryInfo {
        VkDeviceSize allocation_size{};
        std::byte* mapped_data{};
        VkDeviceSize mapped_offset{};
        VkDeviceSize mapped_size{};
    };

    struct TransformMatchKey {
        VkBuffer buffer{};
        VkDeviceSize buffer_offset{};
        uint32_t kind{};

        bool operator==(const TransformMatchKey&) const = default;
    };

    struct TransformMatchKeyHash {
        std::size_t operator()(const TransformMatchKey& key) const noexcept;
    };

    struct CopyRoute {
        VkBuffer source{};
        VkBuffer destination{};
        VkDeviceSize source_offset{};
        VkDeviceSize destination_offset{};
        VkDeviceSize size{};

        bool operator==(const CopyRoute&) const = default;
    };

    struct CopyRouteHash {
        std::size_t operator()(const CopyRoute& route) const noexcept;
    };

    struct PatchedMatrixState {
        std::array<float, 16> original{};
        std::array<float, 16> patched{};
        uint32_t eye{};
    };

    // Detroit repeats its inverse/direct camera pair in a single 4 KiB
    // dynamic UBO block. Keep all verified copies coherent.
    struct CameraBlockKey {
        VkBuffer buffer{};
        VkDeviceSize offset{};

        bool operator==(const CameraBlockKey&) const = default;
    };

    struct CameraBlockKeyHash {
        std::size_t operator()(const CameraBlockKey& key) const noexcept;
    };

    struct PatchedCameraBlockState {
        static constexpr std::size_t kBlockSize = 4096;
        std::array<std::byte, kBlockSize> original{};
        std::array<std::byte, kBlockSize> patched{};
        std::array<bool, 2> valid_pairs{};
        uint32_t eye{};
    };

    // A transform is useful only when its complete 4x4 span reaches the
    // exact descriptor range consumed by an observed draw. Buffer identity
    // alone is too broad because Detroit shares large UBOs between passes.
    struct CandidateAttribution {
        CandidateKey candidate{};
        uint32_t route_depth{};
        VkExtent2D extent{};
        uint64_t uses{};
    };

    static bool uniform_descriptor_type(VkDescriptorType type) noexcept;
    static bool dynamic_buffer_descriptor_type(VkDescriptorType type) noexcept;
    static bool tracked_buffer_descriptor_type(VkDescriptorType type) noexcept;
    static uint64_t dynamic_offset_key(uint32_t binding, uint32_t array_element) noexcept;
    static bool consume_draw_budget(std::atomic_uint32_t& budget) noexcept;
    static bool span_contains(VkDeviceSize begin, VkDeviceSize size, VkDeviceSize offset, VkDeviceSize bytes) noexcept;
    static bool spans_overlap(VkDeviceSize left_offset, VkDeviceSize left_size, VkDeviceSize right_offset, VkDeviceSize right_size) noexcept;
    static std::size_t attribution_hash(const TransformMatchKey& match, const CandidateAttribution& attribution) noexcept;
    void invalidate_command_buffer_locked(VkCommandBuffer command_buffer);
    CommandRef current_command_ref_locked(VkCommandBuffer command_buffer) const noexcept;
    bool command_generation_live_locked(const CandidateKey& key) const noexcept;
    bool pipeline_layout_has_camera_slot_locked(
        VkPipelineLayout layout,
        VkPipelineBindPoint bind_point) const;
    void update_renderer_snapshot_fingerprint(const std::optional<RendererViewFingerprint>& fingerprint) noexcept;
    std::optional<RendererViewFingerprint> renderer_snapshot_fingerprint() const noexcept;
    void refresh_traced_upload_sources_locked();
    bool copy_route_touches_candidate_locked(const CopyRoute& route) const;
    std::optional<CandidateAttribution> find_candidate_for_location_locked(
        VkBuffer buffer,
        VkDeviceSize offset,
        VkDeviceSize bytes) const;
    std::optional<CandidateAttribution> find_candidate_for_transform_locked(const TransformMatchKey& match) const;
    void capture_exact_camera_candidates_locked(
        VkCommandBuffer command_buffer,
        const CommandState& command,
        bool report_graphics_miss = false);
    bool scan_memory_range_locked(
        VkDeviceMemory memory,
        VkDeviceSize range_offset,
        VkDeviceSize range_size,
        const char* source);
    void report_attributed_transform_locked(
        const TransformMatchKey& match,
        const CandidateAttribution& attribution,
        const char* source);
    void report_exact_descriptor_sample_locked(
        const CandidateAttribution& attribution,
        const std::array<float, 16>& values,
        const char* source);
    void report_push_constant_match_locked(
        const CommandState& command,
        const CommandState::PushConstantMatch& match);
    bool patch_verified_world_camera_block_locked(
        const CandidateKey& candidate,
        const Candidate& candidate_info,
        PrivateCameraPatch* private_patch = nullptr,
        const OpenXRStereoView* submit_view = nullptr,
        const RendererViewFingerprint* previous_renderer_snapshot = nullptr);
    std::optional<PrivateCameraPatch> prepare_private_camera_patch_locked(
        VkCommandBuffer command_buffer,
        VkPipelineBindPoint pipeline_bind_point);
    std::optional<PrivateCameraPatch> prepare_private_viewport_patch_locked(
        VkCommandBuffer command_buffer);
    std::optional<GpuViewportPatchConstants>
    make_gpu_viewport_patch_constants_locked(
        const PrivateCameraPatch& patch,
        uint32_t eye,
        const OpenXRStereoView& submit_view) const;
    bool ensure_gpu_viewport_patch_resources_locked(
        VkDevice device,
        PFN_vkGetDeviceProcAddr get_device_proc_addr);
    bool ensure_private_buffer_pair_locked(
        VkDevice device,
        VkPhysicalDevice physical_device,
        PFN_vkGetPhysicalDeviceMemoryProperties get_memory_properties,
        PFN_vkGetDeviceProcAddr get_device_proc_addr,
        VkBuffer source_buffer);
    bool record_gpu_viewport_patch_locked(
        VkDevice device,
        PFN_vkGetDeviceProcAddr get_device_proc_addr,
        PFN_vkCmdBindDescriptorSets bind_descriptor_sets,
        VkCommandBuffer command_buffer,
        const PrivateCameraPatch& patch,
        uint32_t buffer_slot);
    PrivateDescriptorGeneration* ensure_private_descriptor_generation_locked(
        VkDevice device,
        PFN_vkGetDeviceProcAddr get_device_proc_addr,
        const PrivateCameraPatch& patch);
    PrivateSpassResource* ensure_private_spass_resource_locked(
        VkDevice device,
        VkPhysicalDevice physical_device,
        PFN_vkGetPhysicalDeviceMemoryProperties get_memory_properties,
        PFN_vkGetDeviceProcAddr get_device_proc_addr,
        const PrivateCameraPatch& patch,
        VkPipelineBindPoint bind_point);
    bool refresh_private_spass_source_locked(
        PrivateSpassResource& resource);
    bool publish_private_spass_family_locked(
        const std::vector<PrivateCameraPatch>& patches,
        const std::unordered_set<CommandRef, CommandRefHash>&
            submitted_commands,
        uint32_t& participant_mask);
    void mirror_private_viewport_descriptor_updates_locked(
        VkDevice device,
        PFN_vkUpdateDescriptorSets update_descriptor_sets,
        uint32_t write_count,
        const VkWriteDescriptorSet* writes,
        uint32_t copy_count,
        const VkCopyDescriptorSet* copies);
    void mirror_private_spass_descriptor_updates_locked(
        VkDevice device,
        PFN_vkUpdateDescriptorSets update_descriptor_sets,
        uint32_t write_count,
        const VkWriteDescriptorSet* writes,
        uint32_t copy_count,
        const VkCopyDescriptorSet* copies);
    std::optional<bool> patch_verified_camera_producer_locked(
        const CandidateKey& candidate,
        const std::array<std::byte, PatchedCameraBlockState::kBlockSize>& original,
        const std::array<std::byte, PatchedCameraBlockState::kBlockSize>& patched,
        uint32_t eye);
    void apply_stereo_offset_locked(
        std::array<float, 16>& matrix,
        uint32_t transform_kind,
        std::uintptr_t matrix_address,
        const TransformMatchKey& match,
        const CandidateAttribution& attribution);

    std::atomic_bool m_enabled{};
    std::atomic_bool m_trace_uploads{};
    std::atomic_bool m_diagnostic_tracing{};
    std::atomic_bool m_synchronized_stereo{};
    std::atomic_bool m_same_frame_stereo{};
    std::atomic_uint32_t m_same_frame_eye{};
    std::atomic_bool m_require_renderer_snapshot_fingerprint{};
    std::atomic_bool m_renderer_snapshot_fingerprint_valid{};
    std::atomic_uint64_t m_renderer_snapshot_source_sequence{};
    std::atomic_uint64_t m_renderer_snapshot_publish_sequence{};
    std::array<std::atomic_uint32_t, 16> m_renderer_snapshot_view_matrix{};
    std::array<std::array<std::atomic_uint32_t, 16>, kRendererSnapshotMatrixCount> m_renderer_snapshot_matrices{};
    std::array<std::atomic_uint32_t, kRendererSnapshotMatrixCount> m_renderer_snapshot_matrix_offsets{};
    std::atomic_uint32_t m_renderer_snapshot_matrix_count{};
    std::atomic_uint32_t m_renderer_snapshot_representation{
        static_cast<uint32_t>(RendererViewRepresentation::ColumnInverse)};
    std::atomic_uintptr_t m_active_camera_system{};
    std::atomic<OpenXRRuntime*> m_openxr{};
    std::atomic<float> m_half_ipd_units{0.032f};
    std::atomic<float> m_world_units_per_meter{1.0f};
    std::atomic<float> m_ipd_multiplier{1.0f};
    std::atomic<float> m_head_translation_scale{1.0f};
    std::atomic_uint32_t m_next_eye{};
    std::atomic_uint32_t m_adjusted_eye{};
    std::atomic_uint64_t m_adjustment_sequence{};
    std::atomic_uint64_t m_captured_sequence{};
    std::atomic_bool m_world_rendering_observed{};
    std::atomic_uint32_t m_draw_budget{};
    std::atomic_uint32_t m_upload_scan_budget{};
    std::atomic_uint32_t m_command_payload_scan_budget{};
    std::mutex m_mutex{};
    std::unordered_map<VkDescriptorSet, DescriptorSetInfo> m_descriptor_sets{};
    std::unordered_map<VkDescriptorSet, uint64_t> m_descriptor_generations{};
    std::unordered_map<VkDescriptorSetLayout, DescriptorLayoutInfo>
        m_descriptor_layouts{};
    std::unordered_map<VkPipelineLayout, PipelineLayoutInfo>
        m_pipeline_layouts{};
    std::unordered_map<VkRenderPass, RenderPassInfo> m_render_passes{};
    std::unordered_map<VkCommandBuffer, CommandState> m_command_states{};
    std::unordered_map<CommandRef, std::vector<CommandRef>, CommandRefHash>
        m_executed_commands{};
    std::unordered_map<VkCommandBuffer, VkCommandPool> m_command_buffer_pools{};
    std::unordered_map<VkCommandPool, std::unordered_set<VkCommandBuffer>>
        m_pool_command_buffers{};
    std::unordered_set<VkCommandBuffer> m_recording_patched_graphics_commands{};
    std::unordered_set<VkCommandBuffer> m_recording_patched_compute_commands{};
    std::unordered_map<VkCommandBuffer, std::vector<PrivateBoundCamera>>
        m_private_bound_cameras{};
    std::unordered_set<VkShaderModule> m_world_position_shaders{};
    std::unordered_set<VkShaderModule> m_world_fragment_shaders{};
    std::unordered_set<VkShaderModule> m_world_compute_shaders{};
    std::unordered_set<VkShaderModule> m_viewport_matrix_producer_shaders{};
    std::unordered_set<VkShaderModule>
        m_verified_matrix_replacement_shaders{};
    std::unordered_map<VkShaderModule, std::string> m_shader_digests{};
    std::unordered_map<VkShaderModule, QuanticShaderContract> m_shader_camera_contracts{};
    std::unordered_map<VkPipeline, PipelineFingerprintInfo>
        m_pipeline_fingerprints{};
    std::unordered_set<VkPipeline> m_world_graphics_pipelines{};
    std::unordered_set<VkPipeline> m_world_compute_pipelines{};
    std::unordered_set<VkPipeline> m_viewport_matrix_producer_pipelines{};
    std::unordered_set<VkPipeline>
        m_verified_matrix_replacement_pipelines{};
    std::unordered_map<CandidateKey, Candidate, CandidateKeyHash> m_candidates{};
    std::unordered_map<CandidateKey, Candidate, CandidateKeyHash> m_frame_camera_candidates{};
    std::unordered_map<VkFramebuffer, VkExtent2D> m_framebuffer_extents{};
    std::unordered_map<VkBuffer, BufferInfo> m_buffers{};
    std::unordered_map<VkBuffer, PrivateBufferPair> m_private_buffers{};
    GpuViewportPatchResources m_gpu_viewport_patch{};
    std::unordered_set<VkBuffer> m_retired_private_source_buffers{};
    std::vector<PrivateDescriptorGeneration> m_private_descriptor_generations{};
    std::unordered_map<CandidateKey, PrivateSpassResource, CandidateKeyHash>
        m_private_spass_resources{};
    std::vector<PrivateSpassResource> m_retired_private_spass_resources{};
    std::unordered_map<VkDeviceMemory, MemoryInfo> m_memories{};
    std::unordered_set<VkDeviceMemory> m_dirty_camera_memories{};
    std::unordered_set<VkBuffer> m_candidate_buffers{};
    std::unordered_set<VkBuffer> m_traced_upload_buffers{};
    std::unordered_set<TransformMatchKey, TransformMatchKeyHash> m_transform_matches{};
    std::unordered_set<std::size_t> m_reported_attributions{};
    std::unordered_set<std::size_t> m_reported_descriptor_samples{};
    std::unordered_set<std::size_t> m_reported_command_payloads{};
    std::unordered_map<TransformMatchKey, PatchedMatrixState, TransformMatchKeyHash> m_last_patched_matrices{};
    std::unordered_map<CameraBlockKey, PatchedCameraBlockState, CameraBlockKeyHash> m_last_patched_camera_blocks{};
    bool m_same_frame_camera_dirty{};
    VkQueue m_sequential_queue{};
    std::unordered_set<CopyRoute, CopyRouteHash> m_copy_routes{};
    uint64_t m_next_command_generation{};
    uint64_t m_submit_sequence{};
    uint32_t m_present_count{};
    uint32_t m_descriptor_updates{};
    uint32_t m_descriptor_binds{};
    uint32_t m_draw_observations{};
    uint32_t m_upload_events{};
    uint32_t m_flush_events{};
    uint32_t m_copy_events{};
    uint32_t m_copy_routes_to_candidates{};
    uint32_t m_push_constant_events{};
    uint32_t m_inline_update_events{};
    uint64_t m_exact_world_graphics_draws{};
    uint64_t m_exact_world_graphics_candidate_captures{};
    uint32_t m_logged_transform_match_count{};
    uint32_t m_logged_descriptor_sample_count{};
    uint32_t m_unattributed_transform_observations{};
    bool m_logged_summary{};
    bool m_logged_empty{};
    bool m_logged_no_upload_match{};
    bool m_logged_submit_scan{};
    bool m_logged_copy_source_scan{};
    bool m_logged_transform_suppressed{};
    bool m_logged_stereo_route{};
    bool m_logged_stereo_pose_rejected{};
    bool m_logged_stereo_write_failed{};
    bool m_logged_camera_block_route{};
    bool m_logged_compute_camera_block_route{};
    bool m_logged_camera_producer_route{};
    bool m_logged_camera_block_rejection{};
    bool m_logged_camera_proof_rejection{};
    bool m_logged_camera_block_write_failed{};
    bool m_logged_world_position_shader{};
    bool m_logged_world_fragment_shader{};
    bool m_logged_world_compute_shader{};
    bool m_logged_viewport_matrix_producer_shader{};
    bool m_logged_verified_matrix_shader_replacement{};
    bool m_logged_verified_matrix_shader_missing{};
    bool m_logged_viewport_matrix_producer_pipeline{};
    bool m_logged_viewport_matrix_producer_bind{};
    bool m_logged_viewport_matrix_patch{};
    bool m_logged_viewport_matrix_rejection{};
    bool m_logged_shader_identity_missing{};
    bool m_logged_world_graphics_pipeline{};
    bool m_logged_world_graphics_bind{};
    bool m_logged_world_compute_bind{};
    bool m_logged_recording_time_camera_patch{};
    bool m_logged_private_descriptor_ready{};
    bool m_logged_private_spass_ready{};
    bool m_logged_private_spass_fallback{};
    bool m_logged_private_spass_publish{};
    bool m_logged_private_spass_descriptor_refresh{};
    bool m_logged_private_spass_camera_rewrite{};
    bool m_logged_private_viewport_descriptor_refresh{};
    bool m_logged_private_viewport_camera_rewrite{};
    bool m_logged_private_descriptor_fallback{};
    bool m_logged_private_submit_refresh{};
    bool m_logged_private_queue_mismatch{};
    bool m_logged_verified_world_submit_refresh{};
    bool m_logged_verified_compute_submit_refresh{};
    bool m_logged_private_submit_refresh_failure{};
    bool m_logged_coherent_spass_missing{};
    bool m_logged_cross_submit_spass_recovery{};
    bool m_logged_private_camera_match{};
    bool m_logged_verified_world_camera_match{};
    std::array<bool, 2> m_logged_private_eye_patch{};
    bool m_logged_world_graphics_descriptor_miss{};
    uint32_t m_world_graphics_descriptor_miss_logs{};
    std::size_t m_last_world_graphics_descriptor_miss_signature{};
    uint64_t m_last_candidate_rejection_log_submit{};
    std::size_t m_last_candidate_rejection_signature{};
};

} // namespace detroitvr
