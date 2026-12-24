#pragma once

#include <vulkan/vulkan.h>

#include <cstdint>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace detroitvr {

// A read-only Vulkan render-pass observer. It is enabled only for targeted
// capture runs and never alters commands, layouts, images, or synchronization.
class VulkanDepthProbe {
public:
    void on_create_image(VkImage image, const VkImageCreateInfo* create_info);
    void on_destroy_image(VkImage image);
    void on_create_image_view(VkImageView image_view, const VkImageViewCreateInfo* create_info);
    void on_destroy_image_view(VkImageView image_view);
    void on_create_render_pass(VkRenderPass render_pass, const VkRenderPassCreateInfo* create_info);
    void on_destroy_render_pass(VkRenderPass render_pass);
    void on_create_framebuffer(VkFramebuffer framebuffer, const VkFramebufferCreateInfo* create_info);
    void on_destroy_framebuffer(VkFramebuffer framebuffer);
    void on_begin_render_pass(const VkRenderPassBeginInfo* begin_info);
    void on_direct_begin_render_pass(const VkRenderPassBeginInfo* begin_info);
    void on_direct_present_images(const std::vector<VkImage>& images);
    void on_present();
    void reset();

private:
    struct ImageInfo {
        VkExtent3D extent{};
        VkFormat format{VK_FORMAT_UNDEFINED};
        VkImageUsageFlags usage{};
        VkSampleCountFlagBits samples{VK_SAMPLE_COUNT_1_BIT};
    };

    struct RenderPassInfo {
        std::vector<uint32_t> depth_attachment_indices{};
    };

    struct FramebufferInfo {
        VkRenderPass render_pass{};
        std::vector<VkImageView> attachments{};
    };

    struct Candidate {
        ImageInfo image{};
        uint64_t observations{};
    };

    struct DirectPassKey {
        VkRenderPass render_pass{};
        VkFramebuffer framebuffer{};
        uint32_t width{};
        uint32_t height{};

        bool operator==(const DirectPassKey&) const = default;
    };

    struct DirectPassKeyHash {
        std::size_t operator()(const DirectPassKey& key) const noexcept;
    };

    struct DirectAttachmentInfo {
        std::vector<VkImage> images{};
        uint64_t observations{};
        bool writes_desktop_swapchain{};
        bool reported{};
    };

    std::mutex m_mutex{};
    std::unordered_map<VkImage, ImageInfo> m_images{};
    std::unordered_map<VkImageView, VkImage> m_image_views{};
    std::unordered_map<VkRenderPass, RenderPassInfo> m_render_passes{};
    std::unordered_map<VkFramebuffer, FramebufferInfo> m_framebuffers{};
    std::unordered_map<VkImage, Candidate> m_candidates{};
    std::unordered_map<DirectPassKey, uint64_t, DirectPassKeyHash> m_direct_passes{};
    std::unordered_map<DirectPassKey, DirectAttachmentInfo, DirectPassKeyHash> m_direct_attachments{};
    std::vector<DirectPassKey> m_direct_pass_sequence{};
    std::vector<std::vector<DirectPassKey>> m_direct_pass_frame_samples{};
    std::unordered_set<VkImage> m_direct_present_images{};
    uint32_t m_present_count{};
    uint32_t m_dispatch_events{};
    bool m_logged_candidates{};
    bool m_logged_no_dispatch{};
    bool m_logged_direct_passes{};
    bool m_logged_direct_pass_order{};
    bool m_logged_direct_attachments{};
    bool m_logged_no_direct_attachments{};
};

} // namespace detroitvr
