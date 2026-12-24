#include "engine/VulkanDepthProbe.hpp"

#include "common/Log.hpp"

#include <algorithm>
#include <iomanip>
#include <sstream>

namespace detroitvr {

std::size_t VulkanDepthProbe::DirectPassKeyHash::operator()(const DirectPassKey& key) const noexcept {
    const auto render_pass = static_cast<std::uintptr_t>(reinterpret_cast<std::uintptr_t>(key.render_pass));
    const auto framebuffer = static_cast<std::uintptr_t>(reinterpret_cast<std::uintptr_t>(key.framebuffer));
    const auto extent = (static_cast<std::size_t>(key.width) << 32) | key.height;
    return std::hash<std::uintptr_t>{}(render_pass) ^
        (std::hash<std::uintptr_t>{}(framebuffer) << 1) ^
        (std::hash<std::size_t>{}(extent) << 2);
}

void VulkanDepthProbe::on_create_image(VkImage image, const VkImageCreateInfo* create_info) {
    if (image == VK_NULL_HANDLE || create_info == nullptr) {
        return;
    }

    std::scoped_lock lock{m_mutex};
    ++m_dispatch_events;
    m_images[image] = ImageInfo{create_info->extent, create_info->format, create_info->usage, create_info->samples};
}

void VulkanDepthProbe::on_destroy_image(VkImage image) {
    std::scoped_lock lock{m_mutex};
    ++m_dispatch_events;
    m_images.erase(image);
    m_candidates.erase(image);
}

void VulkanDepthProbe::on_create_image_view(VkImageView image_view, const VkImageViewCreateInfo* create_info) {
    if (image_view == VK_NULL_HANDLE || create_info == nullptr || create_info->image == VK_NULL_HANDLE) {
        return;
    }

    std::scoped_lock lock{m_mutex};
    ++m_dispatch_events;
    m_image_views[image_view] = create_info->image;
}

void VulkanDepthProbe::on_destroy_image_view(VkImageView image_view) {
    std::scoped_lock lock{m_mutex};
    ++m_dispatch_events;
    m_image_views.erase(image_view);
}

void VulkanDepthProbe::on_create_render_pass(VkRenderPass render_pass, const VkRenderPassCreateInfo* create_info) {
    if (render_pass == VK_NULL_HANDLE || create_info == nullptr) {
        return;
    }

    RenderPassInfo info{};
    for (uint32_t subpass_index = 0; subpass_index < create_info->subpassCount; ++subpass_index) {
        const auto& subpass = create_info->pSubpasses[subpass_index];
        if (subpass.pDepthStencilAttachment != nullptr &&
            subpass.pDepthStencilAttachment->attachment != VK_ATTACHMENT_UNUSED) {
            const auto attachment = subpass.pDepthStencilAttachment->attachment;
            if (std::find(info.depth_attachment_indices.begin(), info.depth_attachment_indices.end(), attachment) ==
                info.depth_attachment_indices.end()) {
                info.depth_attachment_indices.push_back(attachment);
            }
        }
    }

    if (info.depth_attachment_indices.empty()) {
        return;
    }

    std::scoped_lock lock{m_mutex};
    ++m_dispatch_events;
    m_render_passes[render_pass] = std::move(info);
}

void VulkanDepthProbe::on_destroy_render_pass(VkRenderPass render_pass) {
    std::scoped_lock lock{m_mutex};
    ++m_dispatch_events;
    m_render_passes.erase(render_pass);
}

void VulkanDepthProbe::on_create_framebuffer(VkFramebuffer framebuffer, const VkFramebufferCreateInfo* create_info) {
    if (framebuffer == VK_NULL_HANDLE || create_info == nullptr || create_info->renderPass == VK_NULL_HANDLE) {
        return;
    }

    FramebufferInfo info{};
    info.render_pass = create_info->renderPass;
    info.attachments.assign(create_info->pAttachments, create_info->pAttachments + create_info->attachmentCount);
    std::scoped_lock lock{m_mutex};
    ++m_dispatch_events;
    m_framebuffers[framebuffer] = std::move(info);
}

void VulkanDepthProbe::on_destroy_framebuffer(VkFramebuffer framebuffer) {
    std::scoped_lock lock{m_mutex};
    ++m_dispatch_events;
    m_framebuffers.erase(framebuffer);
}

void VulkanDepthProbe::on_begin_render_pass(const VkRenderPassBeginInfo* begin_info) {
    if (begin_info == nullptr || begin_info->framebuffer == VK_NULL_HANDLE) {
        return;
    }

    std::scoped_lock lock{m_mutex};
    ++m_dispatch_events;
    const auto framebuffer_it = m_framebuffers.find(begin_info->framebuffer);
    if (framebuffer_it == m_framebuffers.end()) {
        return;
    }
    const auto pass_it = m_render_passes.find(framebuffer_it->second.render_pass);
    if (pass_it == m_render_passes.end()) {
        return;
    }

    for (const auto attachment_index : pass_it->second.depth_attachment_indices) {
        if (attachment_index >= framebuffer_it->second.attachments.size()) {
            continue;
        }
        const auto view_it = m_image_views.find(framebuffer_it->second.attachments[attachment_index]);
        if (view_it == m_image_views.end()) {
            continue;
        }
        const auto image_it = m_images.find(view_it->second);
        if (image_it == m_images.end() ||
            (image_it->second.usage & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT) == 0) {
            continue;
        }
        auto& candidate = m_candidates[view_it->second];
        candidate.image = image_it->second;
        ++candidate.observations;
    }
}

void VulkanDepthProbe::on_direct_begin_render_pass(const VkRenderPassBeginInfo* begin_info) {
    if (begin_info == nullptr || begin_info->renderPass == VK_NULL_HANDLE || begin_info->framebuffer == VK_NULL_HANDLE) {
        return;
    }

    std::scoped_lock lock{m_mutex};
    const DirectPassKey key{
        begin_info->renderPass,
        begin_info->framebuffer,
        begin_info->renderArea.extent.width,
        begin_info->renderArea.extent.height,
    };
    ++m_direct_passes[key];

    // This map is constructed only from the narrow image-view and framebuffer
    // callbacks. It never observes allocation or calls Vulkan while a command
    // buffer is recording, keeping it isolated from the retired broad probe.
    if (const auto framebuffer_it = m_framebuffers.find(begin_info->framebuffer);
        framebuffer_it != m_framebuffers.end()) {
        auto& attachment_info = m_direct_attachments[key];
        attachment_info.images.clear();
        attachment_info.images.reserve(framebuffer_it->second.attachments.size());
        attachment_info.writes_desktop_swapchain = false;
        for (const auto view : framebuffer_it->second.attachments) {
            const auto view_it = m_image_views.find(view);
            if (view_it == m_image_views.end()) {
                continue;
            }
            const auto image = view_it->second;
            attachment_info.images.push_back(image);
            attachment_info.writes_desktop_swapchain = attachment_info.writes_desktop_swapchain ||
                m_direct_present_images.contains(image);
        }
        ++attachment_info.observations;
    }

    // Preserve the first few command-recording windows as well as aggregate
    // counts. Aggregate frequency tells us which passes are persistent; the
    // order is what separates a world pass from a late Scaleform UI pass.
    // This is diagnostic-only and intentionally bounded.
    if (m_direct_pass_frame_samples.size() < 3 && m_direct_pass_sequence.size() < 96) {
        m_direct_pass_sequence.push_back(key);
    }
}

void VulkanDepthProbe::on_direct_present_images(const std::vector<VkImage>& images) {
    std::scoped_lock lock{m_mutex};
    m_direct_present_images.clear();
    m_direct_present_images.insert(images.begin(), images.end());
}

void VulkanDepthProbe::on_present() {
    std::scoped_lock lock{m_mutex};
    ++m_present_count;
    if (!m_direct_pass_sequence.empty() && m_direct_pass_frame_samples.size() < 3) {
        m_direct_pass_frame_samples.push_back(std::move(m_direct_pass_sequence));
        m_direct_pass_sequence.clear();
    }
    if (!m_logged_no_dispatch && m_present_count >= 120 && m_dispatch_events == 0) {
        log::write(log::Level::Warning,
            "Detroit Vulkan render probe observed no layer-dispatch commands; this build appears to use direct imports for resources, so no render target was inferred");
        m_logged_no_dispatch = true;
    }
    std::vector<std::pair<DirectPassKey, DirectAttachmentInfo>> new_desktop_targets;
    for (auto& [key, info] : m_direct_attachments) {
        if (info.writes_desktop_swapchain && !info.reported) {
            info.reported = true;
            new_desktop_targets.emplace_back(key, info);
        }
    }
    if (!new_desktop_targets.empty()) {
        std::ostringstream stream;
        stream << "Detroit narrow attachment probe observed new desktop output target(s):";
        for (const auto& [key, info] : new_desktop_targets) {
            stream << " [pass=0x" << std::hex << reinterpret_cast<std::uintptr_t>(key.render_pass)
                   << " framebuffer=0x" << reinterpret_cast<std::uintptr_t>(key.framebuffer) << std::dec
                   << " " << key.width << 'x' << key.height << " attachments=";
            const auto attachment_count = std::min<std::size_t>(info.images.size(), 4);
            for (std::size_t attachment = 0; attachment < attachment_count; ++attachment) {
                if (attachment != 0) {
                    stream << ',';
                }
                stream << "0x" << std::hex << reinterpret_cast<std::uintptr_t>(info.images[attachment]) << std::dec;
            }
            if (info.images.size() > attachment_count) {
                stream << ",...";
            }
            stream << ']';
        }
        log::write(log::Level::Info, stream.str());
    }
    if (!m_logged_direct_passes && m_present_count >= 3 && !m_direct_passes.empty()) {
        std::vector<std::pair<DirectPassKey, uint64_t>> ranked(m_direct_passes.begin(), m_direct_passes.end());
        std::sort(ranked.begin(), ranked.end(), [](const auto& left, const auto& right) {
            return left.second > right.second;
        });
        std::ostringstream stream;
        stream << "Detroit direct render-pass probe ranked " << ranked.size()
               << " pass/framebuffer pairs after " << m_present_count << " presents:";
        const auto count = std::min<std::size_t>(ranked.size(), 16);
        for (std::size_t index = 0; index < count; ++index) {
            const auto& [key, observations] = ranked[index];
            stream << " [" << index
                   << " pass=0x" << std::hex << reinterpret_cast<std::uintptr_t>(key.render_pass)
                   << " framebuffer=0x" << reinterpret_cast<std::uintptr_t>(key.framebuffer) << std::dec
                   << " " << key.width << 'x' << key.height
                   << " uses=" << observations << ']';
        }
        log::write(log::Level::Info, stream.str());
        m_logged_direct_passes = true;
    }
    if (!m_logged_direct_pass_order && m_present_count >= 3 && !m_direct_pass_frame_samples.empty()) {
        std::ostringstream stream;
        stream << "Detroit direct render-pass probe captured "
               << m_direct_pass_frame_samples.size()
               << " present-window recording order sample(s):";
        for (std::size_t frame = 0; frame < m_direct_pass_frame_samples.size(); ++frame) {
            const auto& sequence = m_direct_pass_frame_samples[frame];
            stream << " {window=" << (frame + 1) << " passes=" << sequence.size() << ':';
            const auto count = std::min<std::size_t>(sequence.size(), 32);
            for (std::size_t index = 0; index < count; ++index) {
                const auto& key = sequence[index];
                stream << " [" << index
                       << " pass=0x" << std::hex << reinterpret_cast<std::uintptr_t>(key.render_pass)
                       << " framebuffer=0x" << reinterpret_cast<std::uintptr_t>(key.framebuffer) << std::dec
                       << " " << key.width << 'x' << key.height << ']';
            }
            if (sequence.size() > count) {
                stream << " [truncated]";
            }
            stream << '}';
        }
        log::write(log::Level::Info, stream.str());
        m_logged_direct_pass_order = true;
    }
    if (!m_logged_direct_attachments && m_present_count >= 3 && !m_direct_attachments.empty()) {
        std::vector<std::pair<DirectPassKey, DirectAttachmentInfo>> ranked;
        ranked.reserve(m_direct_attachments.size());
        for (const auto& entry : m_direct_attachments) {
            if (entry.second.writes_desktop_swapchain) {
                ranked.push_back(entry);
            }
        }
        std::sort(ranked.begin(), ranked.end(), [](const auto& left, const auto& right) {
            return left.second.observations > right.second.observations;
        });
        if (!ranked.empty()) {
            std::ostringstream stream;
            stream << "Detroit narrow attachment probe mapped " << ranked.size()
                   << " direct render pass(es) writing a desktop swapchain image:";
            const auto count = std::min<std::size_t>(ranked.size(), 12);
            for (std::size_t index = 0; index < count; ++index) {
                const auto& [key, info] = ranked[index];
                stream << " [" << index
                       << " pass=0x" << std::hex << reinterpret_cast<std::uintptr_t>(key.render_pass)
                       << " framebuffer=0x" << reinterpret_cast<std::uintptr_t>(key.framebuffer) << std::dec
                       << " " << key.width << 'x' << key.height
                       << " attachments=";
                const auto attachment_count = std::min<std::size_t>(info.images.size(), 4);
                for (std::size_t attachment = 0; attachment < attachment_count; ++attachment) {
                    if (attachment != 0) {
                        stream << ',';
                    }
                    stream << "0x" << std::hex << reinterpret_cast<std::uintptr_t>(info.images[attachment]) << std::dec;
                }
                if (info.images.size() > attachment_count) {
                    stream << ",...";
                }
                stream << " uses=" << info.observations << ']';
            }
            log::write(log::Level::Info, stream.str());
            m_logged_direct_attachments = true;
        }
    }
    if (!m_logged_no_direct_attachments && m_present_count >= 120 && !m_direct_attachments.empty() &&
        !m_logged_direct_attachments) {
        log::write(log::Level::Warning,
            "Detroit narrow attachment probe saw framebuffer metadata but no pass wrote a tracked desktop swapchain image; final composition likely uses a transfer or an untracked render path");
        m_logged_no_direct_attachments = true;
    }
    if (m_logged_candidates || m_present_count < 3 || m_candidates.empty()) {
        return;
    }

    std::vector<std::pair<VkImage, Candidate>> ranked(m_candidates.begin(), m_candidates.end());
    std::sort(ranked.begin(), ranked.end(), [](const auto& left, const auto& right) {
        return left.second.observations > right.second.observations;
    });

    std::ostringstream stream;
    stream << "Detroit Vulkan depth probe ranked " << ranked.size()
           << " read-only depth candidates after " << m_present_count << " presents:";
    const auto count = std::min<std::size_t>(ranked.size(), 12);
    for (std::size_t index = 0; index < count; ++index) {
        const auto& [image, candidate] = ranked[index];
        stream << " [" << index
               << " image=0x" << std::hex << reinterpret_cast<std::uintptr_t>(image) << std::dec
               << " " << candidate.image.extent.width << 'x' << candidate.image.extent.height
               << " fmt=" << static_cast<int32_t>(candidate.image.format)
               << " samples=" << static_cast<uint32_t>(candidate.image.samples)
               << " uses=" << candidate.observations << ']';
    }
    log::write(log::Level::Info, stream.str());
    m_logged_candidates = true;
}

void VulkanDepthProbe::reset() {
    std::scoped_lock lock{m_mutex};
    m_images.clear();
    m_image_views.clear();
    m_render_passes.clear();
    m_framebuffers.clear();
    m_candidates.clear();
    m_direct_passes.clear();
    m_direct_attachments.clear();
    m_direct_pass_sequence.clear();
    m_direct_pass_frame_samples.clear();
    m_direct_present_images.clear();
    m_present_count = 0;
    m_dispatch_events = 0;
    m_logged_candidates = false;
    m_logged_no_dispatch = false;
    m_logged_direct_passes = false;
    m_logged_direct_pass_order = false;
    m_logged_direct_attachments = false;
    m_logged_no_direct_attachments = false;
}

} // namespace detroitvr
