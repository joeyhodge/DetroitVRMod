#pragma once

#include <vulkan/vulkan.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace detroitvr {

// Read-only attribution for Detroit's exact retail Output_VR compute path.
// It never rewrites descriptors or renderer resources. A future capture path
// may consume an eye pair only after this probe establishes resource identity,
// ordering, and same-frame coherence without using frame parity.
class VulkanQuanticOutputProbe {
public:
    struct PreparedSubmission;

    void configure(bool enabled) noexcept;

    void on_create_swapchain(
        VkSwapchainKHR swapchain,
        const VkSwapchainCreateInfoKHR* create_info);
    void on_get_swapchain_images(
        VkSwapchainKHR swapchain,
        uint32_t image_count,
        const VkImage* images);
    void on_destroy_swapchain(VkSwapchainKHR swapchain);
    void on_create_image(
        VkImage image,
        const VkImageCreateInfo* create_info);
    void on_destroy_image(VkImage image);
    void on_create_image_view(
        VkImageView image_view,
        const VkImageViewCreateInfo* create_info);
    void on_destroy_image_view(VkImageView image_view);
    void on_create_shader_module(
        VkShaderModule shader_module,
        const VkShaderModuleCreateInfo* create_info);
    void on_destroy_shader_module(VkShaderModule shader_module);
    void on_create_compute_pipelines(
        uint32_t create_info_count,
        const VkComputePipelineCreateInfo* create_infos,
        const VkPipeline* pipelines);
    void on_destroy_pipeline(VkPipeline pipeline);
    void on_create_descriptor_set_layout(
        VkDescriptorSetLayout set_layout,
        const VkDescriptorSetLayoutCreateInfo* create_info);
    void on_destroy_descriptor_set_layout(
        VkDescriptorSetLayout set_layout);
    void on_allocate_descriptor_sets(
        const VkDescriptorSetAllocateInfo* allocate_info,
        const VkDescriptorSet* descriptor_sets);
    void on_free_descriptor_sets(
        uint32_t descriptor_set_count,
        const VkDescriptorSet* descriptor_sets,
        VkResult result);
    void on_reset_descriptor_pool(
        VkDescriptorPool descriptor_pool,
        VkResult result);
    void on_destroy_descriptor_pool(VkDescriptorPool descriptor_pool);
    void on_update_descriptor_sets(
        uint32_t write_count,
        const VkWriteDescriptorSet* writes,
        uint32_t copy_count,
        const VkCopyDescriptorSet* copies);
    void on_begin_command_buffer(VkCommandBuffer command_buffer);
    void on_bind_descriptor_sets(
        VkCommandBuffer command_buffer,
        VkPipelineBindPoint bind_point,
        VkPipelineLayout layout,
        uint32_t first_set,
        uint32_t descriptor_set_count,
        const VkDescriptorSet* descriptor_sets);
    void on_bind_pipeline(
        VkCommandBuffer command_buffer,
        VkPipelineBindPoint bind_point,
        VkPipeline pipeline);
    void on_dispatch(
        VkCommandBuffer command_buffer,
        uint32_t group_count_x,
        uint32_t group_count_y,
        uint32_t group_count_z);
    void on_dispatch_indirect(
        VkCommandBuffer command_buffer,
        VkBuffer parameter_buffer,
        VkDeviceSize parameter_offset);
    void on_execute_commands(
        VkCommandBuffer command_buffer,
        uint32_t command_buffer_count,
        const VkCommandBuffer* command_buffers);
    [[nodiscard]] PreparedSubmission prepare_queue_submit(
        VkQueue queue,
        uint32_t submit_count,
        const VkSubmitInfo* submits,
        bool engine_stereo_coherent);
    void complete_queue_submit(
        PreparedSubmission submission,
        VkResult result,
        bool engine_stereo_coherent);
    void on_present(
        VkExtent2D desktop_extent,
        bool engine_stereo_coherent);

    [[nodiscard]] bool unlabelled_pair_proven() const noexcept;
    void reset();

    // Public value types keep the read-only evidence formatting testable; all
    // ownership and mutation remain private to the probe.
    enum class ShaderKind : uint8_t {
        OutputVrBasic,
        OutputVrFog,
        StereoMatrices,
    };

    struct ImageViewInfo {
        VkImage image{};
        VkImageViewType type{VK_IMAGE_VIEW_TYPE_MAX_ENUM};
        VkFormat format{VK_FORMAT_UNDEFINED};
        VkImageSubresourceRange range{};
    };

    struct ImageInfo {
        VkImageType type{VK_IMAGE_TYPE_MAX_ENUM};
        VkFormat format{VK_FORMAT_UNDEFINED};
        VkExtent3D extent{};
        uint32_t mip_levels{};
        uint32_t array_layers{};
        VkSampleCountFlagBits samples{};
        VkImageTiling tiling{VK_IMAGE_TILING_MAX_ENUM};
        VkImageUsageFlags usage{};
    };

    struct DescriptorImage {
        VkDescriptorType type{VK_DESCRIPTOR_TYPE_MAX_ENUM};
        VkSampler sampler{};
        VkImageView view{};
        VkImageLayout layout{VK_IMAGE_LAYOUT_UNDEFINED};
        uint64_t update_serial{};
    };

    struct DescriptorSetState {
        std::unordered_map<uint64_t, DescriptorImage> images{};
        bool reliable{true};
    };

    struct SwapchainInfo {
        ImageInfo image{};
        std::unordered_set<VkImage> images{};
    };

    struct DescriptorBindingInfo {
        VkDescriptorType type{VK_DESCRIPTOR_TYPE_MAX_ENUM};
        uint32_t count{};
        VkShaderStageFlags stages{};
        VkDescriptorBindingFlags flags{};
        bool immutable_samplers{};
    };

    struct DescriptorSetLayoutInfo {
        std::unordered_map<uint32_t, DescriptorBindingInfo> bindings{};
        std::optional<uint32_t> variable_binding{};
        bool reliable{true};
    };

    struct DescriptorOwner {
        VkDescriptorPool pool{};
        std::shared_ptr<const DescriptorSetLayoutInfo> layout{};
        uint32_t variable_count{};
    };

    struct PipelineInfo {
        ShaderKind kind{};
        VkPipelineLayout layout{};
        VkShaderModule module{};
    };

    struct OutputImage {
        DescriptorImage descriptor{};
        ImageViewInfo view{};
        ImageInfo image{};
        VkDescriptorBindingFlags binding_flags{};
        bool resolved{};
    };

    struct DescriptorSpan {
        VkDescriptorType type{VK_DESCRIPTOR_TYPE_MAX_ENUM};
        std::vector<uint64_t> keys{};
    };

    struct DispatchInfo {
        ShaderKind kind{};
        VkPipeline pipeline{};
        VkPipelineLayout pipeline_layout{};
        VkPipelineLayout descriptor_layout{};
        VkDescriptorSet descriptor_set{};
        OutputImage color{};
        OutputImage packed_vr{};
        uint32_t groups_x{};
        uint32_t groups_y{};
        uint32_t groups_z{};
        VkBuffer indirect_buffer{};
        VkDeviceSize indirect_offset{};
        bool indirect{};
        bool exact_layout{};
    };

    struct CommandReference {
        VkCommandBuffer command_buffer{};
        uint64_t generation{};
    };

    struct CommandEvent {
        enum class Type : uint8_t {
            Dispatch,
            Execute,
        };

        Type type{};
        DispatchInfo dispatch{};
        CommandReference child{};
    };

    struct CommandState {
        uint64_t generation{};
        VkPipeline compute_pipeline{};
        VkPipelineLayout descriptor_layout{};
        std::unordered_map<uint32_t, VkDescriptorSet> compute_sets{};
        std::vector<CommandEvent> events{};
        bool overflow{};
    };

    struct SubmittedDispatch {
        DispatchInfo dispatch{};
        VkQueue queue{};
        uint64_t submit_serial{};
        uint32_t order{};
        uint64_t stereo_epoch{};
        bool stereo_matrices_preceded{};
    };

    struct PreparedSubmission {
        std::vector<SubmittedDispatch> output_dispatches{};
        VkQueue queue{};
        uint64_t submit_serial{};
        uint64_t frame_serial{};
        uint64_t final_stereo_epoch{};
        uint32_t stereo_matrix_dispatches{};
        bool overflow{};
        bool valid{};
    };

private:

    static constexpr uint32_t kColorBinding = 16;
    static constexpr uint32_t kPackedVrBinding = 20;
    static constexpr std::size_t kMaximumCommandEvents = 128;
    static constexpr std::size_t kMaximumFrameDispatches = 512;

    static uint64_t descriptor_key(uint32_t binding, uint32_t array_element) noexcept;
    std::optional<DescriptorImage> descriptor_image_locked(
        VkDescriptorSet descriptor_set,
        uint32_t binding,
        uint32_t array_element) const;
    std::optional<DescriptorSpan> descriptor_span_locked(
        VkDescriptorSet descriptor_set,
        uint32_t binding,
        uint32_t array_element,
        uint32_t descriptor_count) const;
    OutputImage resolve_output_locked(
        VkDescriptorSet descriptor_set,
        uint32_t binding) const;
    void record_dispatch_locked(
        VkCommandBuffer command_buffer,
        uint32_t group_count_x,
        uint32_t group_count_y,
        uint32_t group_count_z,
        bool indirect,
        VkBuffer indirect_buffer,
        VkDeviceSize indirect_offset);
    void collect_command_locked(
        const CommandReference& command,
        PreparedSubmission& submission,
        uint32_t& order,
        uint64_t& stereo_epoch,
        std::unordered_set<VkCommandBuffer>& recursion_stack,
        uint32_t depth);
    void log_frame_locked(
        VkExtent2D desktop_extent,
        bool engine_stereo_coherent);
    void clear_frame_locked();

    std::atomic_bool m_enabled{};
    std::atomic_bool m_unlabelled_pair_proven{};
    std::mutex m_mutex{};
    std::unordered_map<VkImage, ImageInfo> m_images{};
    std::unordered_map<VkSwapchainKHR, SwapchainInfo> m_swapchains{};
    std::unordered_map<VkImage, VkSwapchainKHR> m_swapchain_image_owners{};
    std::unordered_map<VkImageView, ImageViewInfo> m_image_views{};
    std::unordered_map<VkShaderModule, ShaderKind> m_shader_modules{};
    std::unordered_map<VkPipeline, PipelineInfo> m_pipelines{};
    std::unordered_map<
        VkDescriptorSetLayout,
        std::shared_ptr<const DescriptorSetLayoutInfo>>
        m_descriptor_layouts{};
    std::unordered_map<VkDescriptorSet, DescriptorSetState> m_descriptor_sets{};
    std::unordered_map<VkDescriptorSet, DescriptorOwner>
        m_descriptor_owners{};
    std::unordered_map<VkCommandBuffer, CommandState> m_commands{};
    std::vector<SubmittedDispatch> m_frame_output_dispatches{};
    std::unordered_map<VkQueue, uint64_t> m_frame_stereo_epoch_by_queue{};
    uint32_t m_frame_stereo_matrix_dispatches{};
    uint64_t m_descriptor_update_serial{};
    uint64_t m_command_generation{};
    uint64_t m_submit_serial{};
    uint64_t m_stereo_sequence_serial{};
    uint64_t m_frame_serial{};
    uint64_t m_active_empty_frames{};
    uint64_t m_last_summary_signature{};
    uint32_t m_detailed_log_budget{8};
    bool m_output_shader_seen{};
    bool m_stereo_shader_seen{};
    bool m_frame_overflow{};
};

} // namespace detroitvr
