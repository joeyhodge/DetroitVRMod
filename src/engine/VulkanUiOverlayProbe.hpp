#pragma once

#include "runtime/OpenVRVulkanBridge.hpp"

#include <vulkan/vulkan.h>

#include <array>
#include <cstdint>
#include <limits>
#include <mutex>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace detroitvr {

struct UiOverlayFrame {
    uint64_t capture_sequence{};
    uint32_t width{};
    uint32_t height{};
    std::vector<std::uint8_t> rgba{};
    bool composed_menu{};
};

struct UiReadbackRequest {
    VkQueue queue{};
    VkFramebuffer framebuffer{};
    VkImage image{};
    uint64_t generation{};
    bool bottom_up{};
    bool composed_menu{};
};

struct UiRenderPassRedirect {
    VkRenderPassBeginInfo begin{
        VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    std::vector<VkClearValue> clear_values{};
    const VkRenderPassBeginInfo* finalize() noexcept {
        begin.clearValueCount =
            static_cast<uint32_t>(clear_values.size());
        begin.pClearValues =
            clear_values.empty() ? nullptr : clear_values.data();
        return &begin;
    }
};

// Identifies Detroit's exact captured Scaleform shader families, redirects
// their dedicated HDR pass to a transparent target, and exposes completed UI
// frames without stalling the game queue.
class VulkanUiOverlayProbe {
public:
    void configure(bool tracking_enabled, bool hdr_capture_enabled, bool composed_menus=false);
    void menu_image(VkImage image,const VkImageCreateInfo* info);
    void on_create_shader_module(
        VkShaderModule shader_module,
        const VkShaderModuleCreateInfo* create_info);
    void on_destroy_shader_module(VkShaderModule shader_module);
    void on_create_graphics_pipelines(
        uint32_t create_info_count,
        const VkGraphicsPipelineCreateInfo* create_infos,
        const VkPipeline* pipelines);
    void on_destroy_pipeline(VkPipeline pipeline);
    void on_update_descriptor_sets(
        uint32_t write_count,
        const VkWriteDescriptorSet* writes,
        uint32_t copy_count,
        const VkCopyDescriptorSet* copies);
    void on_bind_descriptor_sets(
        VkCommandBuffer command_buffer,
        VkPipelineBindPoint pipeline_bind_point,
        uint32_t first_set,
        uint32_t descriptor_set_count,
        const VkDescriptorSet* descriptor_sets, VkPipelineLayout layout = {}, uint32_t dynamic_offsets = 0);
    void menu_guard(VkCommandBuffer,bool);
    void menu_vertex(VkCommandBuffer, VkBuffer, VkDeviceSize);
    void menu_index(VkCommandBuffer, VkBuffer, VkDeviceSize);
    void menu_viewport(VkCommandBuffer, const VkViewport*);
    void menu_scissor(VkCommandBuffer, const VkRect2D*);
    void on_bind_pipeline(
        VkCommandBuffer command_buffer,
        VkPipelineBindPoint pipeline_bind_point,
        VkPipeline pipeline);
    void on_create_image_view(
        VkImageView image_view,
        const VkImageViewCreateInfo* create_info);
    void on_destroy_image_view(VkImageView image_view);
    void on_create_render_pass(
        const GameVulkanCopyContext& context,
        VkRenderPass render_pass,
        const VkRenderPassCreateInfo* create_info);
    void on_destroy_render_pass(VkRenderPass render_pass);
    void on_create_framebuffer(
        const GameVulkanCopyContext& context,
        VkFramebuffer framebuffer,
        const VkFramebufferCreateInfo* create_info);
    void on_destroy_framebuffer(VkFramebuffer framebuffer);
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
    void on_begin_command_buffer(VkCommandBuffer command_buffer);
    bool redirect_begin_render_pass(
        VkCommandBuffer command_buffer,
        const VkRenderPassBeginInfo* begin_info,
        PFN_vkCmdPipelineBarrier pipeline_barrier,
        UiRenderPassRedirect& redirect, VkSubpassContents contents);
    void on_end_render_pass(VkCommandBuffer command_buffer, bool can_emit = false);
    void on_non_inline_work(VkCommandBuffer command_buffer);
    void on_draw(VkCommandBuffer command_buffer, uint32_t simple_index_count = 0);
    bool is_verified_scaleform_draw(VkCommandBuffer command_buffer);

    bool before_queue_submit(
        const GameVulkanCopyContext& context,
        PFN_vkQueueSubmit queue_submit,
        uint32_t submit_count,
        const VkSubmitInfo* submits,
        VkFence fence, UiReadbackRequest& request);
    void after_queue_submit(
        PFN_vkQueueSubmit queue_submit,
        VkResult original_result, const UiReadbackRequest& request);
    std::optional<UiOverlayFrame> consume_overlay();
    std::optional<UiOverlayFrame> consume_present_overlay(VkSwapchainKHR swapchain,uint64_t generation);
    void release_device(VkDevice device);
    void reset();

private:
#ifdef DETROITVR_TESTING
    friend struct VulkanUiOverlayTestHarness;
#endif
    struct ImageViewInfo {
        VkImage image{};
        VkFormat format{VK_FORMAT_UNDEFINED};
        bool copyable{};
    };

    struct FramebufferInfo {
        bool copyable_color{};
        uint64_t generation{};
        VkImage color_image{};
        VkFormat color_format{VK_FORMAT_UNDEFINED};
        VkExtent2D extent{};
        bool ui_signature{};
        bool imageless{};
        VkFramebufferCreateFlags create_flags{};
        uint32_t layers{1};
        std::vector<VkImageView> attachments{};
        VkDevice device{};
        VkRenderPass original_render_pass{};
        VkImage private_color_image{};
        VkDeviceMemory private_color_memory{};
        VkImageView private_color_view{};
        VkImage private_depth_image{};
        VkDeviceMemory private_depth_memory{};
        VkImageView private_depth_view{};
        VkFramebuffer private_framebuffer{};
        uint32_t queue_family{
            std::numeric_limits<uint32_t>::max()};
        PFN_vkDestroyImage destroy_image{};
        PFN_vkFreeMemory free_memory{};
        PFN_vkDestroyImageView destroy_image_view{};
        PFN_vkDestroyFramebuffer destroy_framebuffer{};
    };

    struct PassKey {
        uint32_t ordinal{};
        VkRenderPass pass{};
        VkFramebuffer framebuffer{};
        bool operator==(const PassKey&) const = default;
    };
    struct PassLedger {
        PassKey active{}, candidate{};
        uint32_t ordinal{}, draws{}, verified{}, candidate_draws{};
        bool invalid{}, has_other_draws{};
        void begin(VkRenderPass pass,VkFramebuffer fb,bool eligible);
        uint64_t draw_shape{}, candidate_shape{};
        void draw(bool scaleform, uint32_t shader_pair = 0, uint32_t simple_index_count = 0);
        bool reviewed_bottom_up_menu(VkExtent2D extent) const;
        void end();
        bool complete() const {return !invalid && !active.ordinal && candidate.ordinal;}
    };
    struct CommandInfo {
        uint32_t guard_depth{};
        struct MenuDraw {
            VkPipelineLayout layout{};
            VkDescriptorSet set{};
            VkBuffer index{},vertex{};
            VkDeviceSize index_offset{},vertex_offset{};
            VkPipeline pipeline{};
            uint32_t indices{};
        };
        struct Menu {
            bool active{},bad{},viewport{},scissor{},eligible{},mirrored{},composed{};
            unsigned binds{},known{};
            const char* reason{};
            void reject(const char* why) {bad=true;if(!reason) reason=why;}
            MenuDraw next;
            std::vector<MenuDraw> draws;
            VkClearValue depth_clear{};
            VkFramebuffer framebuffer{};
            uint64_t generation{};
            unsigned dynamic_mask{};
        } menu;
        PassLedger passes;
        VkImage color_image{};
        VkFormat color_format{VK_FORMAT_UNDEFINED};
        VkExtent2D extent{};
        uint32_t total_draws{};
        uint32_t scaleform_draws{};
        bool ui_signature{};
        bool redirected{};
        bool observation_only{};
        VkFramebuffer source_framebuffer{};
        VkImage redirected_color_image{};
        VkImageView redirected_color_view{};
        VkPipeline graphics_pipeline{};
        std::unordered_map<uint32_t, VkDescriptorSet> descriptor_sets{};
    };

    struct ScaleformPipelineInfo {
        bool textured{};
        uint32_t shader_pair{};
        VkPipelineLayout menu_layout{};
        unsigned dynamic_mask{};
    };

    struct SampledImageInfo {
        VkSampler sampler{};
        VkImageView image_view{};
        VkImageLayout layout{VK_IMAGE_LAYOUT_UNDEFINED};
    };

    struct RenderPassInfo {
        bool ui_signature{};
        bool ui_compatible{};
        bool depth_discardable{};
        PFN_vkGetDeviceProcAddr get_proc{};
        VkDevice device{};
        VkRenderPass redirected{};
        PFN_vkDestroyRenderPass destroy_render_pass{};
    };

    struct ReadbackSlot {
        uint64_t sequence{};
        uint64_t submitted_at{};
        bool bottom_up{};
        bool composed_menu{};
        VkImage source{};
        VkBuffer buffer{};
        VkDeviceMemory memory{};
        void* mapped{};
        VkBuffer hdr_buffer{};
        VkDeviceMemory hdr_memory{};
        VkBuffer rgba_buffer{};
        VkDeviceMemory rgba_memory{};
        VkDescriptorSet descriptor_set{};
        VkCommandBuffer command_buffer{};
        VkFence fence{};
        bool pending{};
    };

    struct AsyncReadback {
        VkDevice device{};
        VkQueue queue{};
        uint32_t queue_family{};
        VkExtent2D extent{};
        VkDeviceSize byte_size{};
        VkDeviceSize hdr_byte_size{};
        PFN_vkDestroyBuffer destroy_buffer{};
        PFN_vkDestroyDescriptorPool destroy_descriptor_pool{};
        PFN_vkDestroyDescriptorSetLayout destroy_descriptor_set_layout{};
        PFN_vkDestroyPipelineLayout destroy_pipeline_layout{};
        PFN_vkDestroyShaderModule destroy_shader_module{};
        PFN_vkDestroyPipeline destroy_pipeline{};
        PFN_vkFreeMemory free_memory{};
        PFN_vkUnmapMemory unmap_memory{};
        PFN_vkDestroyCommandPool destroy_command_pool{};
        PFN_vkDestroyFence destroy_fence{};
        PFN_vkResetFences reset_fences{};
        PFN_vkGetFenceStatus get_fence_status{};
        PFN_vkResetCommandBuffer reset_command_buffer{};
        PFN_vkBeginCommandBuffer begin_command_buffer{};
        PFN_vkEndCommandBuffer end_command_buffer{};
        PFN_vkCmdPipelineBarrier cmd_pipeline_barrier{};
        PFN_vkCmdCopyImageToBuffer cmd_copy_image_to_buffer{};
        PFN_vkCmdCopyBuffer cmd_copy_buffer{};
        PFN_vkCmdBindPipeline cmd_bind_pipeline{};
        PFN_vkCmdBindDescriptorSets cmd_bind_descriptor_sets{};
        PFN_vkCmdPushConstants cmd_push_constants{};
        PFN_vkCmdDispatch cmd_dispatch{};
        PFN_vkUpdateDescriptorSets update_descriptor_sets{};
        PFN_vkDeviceWaitIdle device_wait_idle{};
        VkCommandPool command_pool{};
        VkDescriptorSetLayout descriptor_set_layout{};
        VkPipelineLayout pipeline_layout{};
        VkShaderModule shader_module{};
        VkPipeline pipeline{};
        VkDescriptorPool descriptor_pool{};
        std::array<ReadbackSlot, 3> slots{};
        std::size_t next_slot{};
    };

    static UiOverlayFrame build_redirected_overlay_locked(
        const AsyncReadback& readback,
        const ReadbackSlot& slot);
    bool create_private_framebuffer_locked(
        const GameVulkanCopyContext& context,
        FramebufferInfo& framebuffer,
        const VkFramebufferCreateInfo* create_info,
        VkRenderPass redirected_render_pass);
    bool prime_framebuffer_locked(
        const GameVulkanCopyContext& context,
        FramebufferInfo& framebuffer, VkRenderPass submitted_pass);
    void destroy_private_framebuffer_locked(
        FramebufferInfo& framebuffer);
    bool ensure_async_readback_locked(
        const GameVulkanCopyContext& context,
        VkExtent2D extent);
    bool submit_async_readback_locked(
        PFN_vkQueueSubmit queue_submit,
        VkImage image, bool bottom_up = false,bool composed_menu=false);
    void collect_completed_readbacks_locked();
    bool pending_source_locked(VkImage image) const;
    void collect_retired_targets_locked();
    void destroy_async_readback_locked();
    void invalidate_command_buffer_locked(VkCommandBuffer command_buffer);

    std::mutex m_mutex{};
    bool m_enabled{};
    bool m_hdr_capture_enabled{};
    bool m_logged_render_pass{};
    bool m_logged_framebuffer{};
    bool m_logged_framebuffer_failure{};
    bool m_logged_command_boundary{};
    bool m_logged_submit_shape{};
    bool m_logged_embedded_pass{};
    std::array<bool, 2> m_logged_reviewed_menu{};
    bool m_logged_readback_warmup{};
    bool m_logged_readback_failure{};
    bool m_logged_boundary{};
    bool m_logged_blocked{};
    bool m_logged_overlay_metrics{};
    bool m_logged_overlay_rejection{};
    bool m_logged_scaleform_pipeline{};
    bool m_logged_scaleform_submit{};
    bool m_logged_untextured_scaleform{};
    bool m_logged_descriptor_overflow{};
    std::unordered_map<VkImageView, ImageViewInfo> m_image_views{};
    std::unordered_map<VkRenderPass, RenderPassInfo> m_render_passes{};
    std::unordered_map<VkFramebuffer, FramebufferInfo> m_framebuffers{};
    std::unordered_map<VkCommandBuffer, CommandInfo> m_commands{};
    std::unordered_map<VkCommandBuffer, VkCommandPool>
        m_command_buffer_pools{};
    std::unordered_map<VkCommandPool, std::unordered_set<VkCommandBuffer>>
        m_pool_command_buffers{};
    std::unordered_map<VkShaderModule, uint32_t> m_scaleform_shader_kinds{};
    std::unordered_map<VkPipeline, ScaleformPipelineInfo>
        m_scaleform_pipelines{};
    std::unordered_map<VkDescriptorSet, SampledImageInfo>
        m_scaleform_sampled_images{};
    std::unordered_set<VkImageView> m_logged_sampled_image_views{};
    AsyncReadback m_async_readback{};
    std::vector<FramebufferInfo> m_retired_targets;
    uint64_t m_framebuffer_generation{};
    uint64_t m_last_readback_submit_tick{};
    uint64_t m_composed_readback_tick{};
    VkImage m_composed_readback_source{};
    std::unordered_map<VkImage,VkExtent2D> m_menu_images;
    bool m_compose_menus{},m_menu_live{},m_menu_seen{},m_logged_controls_fallback{};
    std::array<uint64_t,8> m_unrecognized_menu_shapes{};
    std::array<uint64_t,24> m_menu_gate_samples{};
    unsigned m_missing_presents{};
    VkSwapchainKHR m_menu_swapchain{};
    uint64_t m_menu_swapchain_generation{};
    std::optional<UiOverlayFrame> consume_locked();
    uint64_t m_readback_sequence{}, m_published_sequence{};
    UiOverlayFrame m_accumulated_overlay{};
    bool m_overlay_clear_requested{};
};

} // namespace detroitvr
