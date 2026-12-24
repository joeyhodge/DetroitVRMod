#pragma once

#include <vulkan/vulkan_core.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <span>

namespace detroitvr {

inline VkImage camera_present_image(std::span<const VkImage> images, uint32_t present_index) noexcept {
    return present_index < images.size() ? images[present_index] : VK_NULL_HANDLE;
}

struct CameraSwapchainAcquisition {
    uint64_t swapchain_generation{}, acquire_sequence{};
    VkImage image{};
    uint32_t image_index{};
    bool operator==(const CameraSwapchainAcquisition&) const = default;
};

// Metadata only; the layer's mutex protects this object. Neither an acquire
// ticket nor a present proves camera consumption or GPU completion.
class CameraSwapchainIdentity {
public:
    static constexpr size_t kMaxImages = 64;

    void created(uint64_t generation) noexcept {
        *this = {};
        m_generation = generation;
        m_valid = generation != 0;
    }

    bool images(std::span<const VkImage> images, VkResult result) noexcept {
        if (!m_valid) return false;
        if (result != VK_SUCCESS) return false; // VK_INCOMPLETE is not a full image inventory.
        if (images.empty() || images.size() > kMaxImages) { invalidate(); return false; }
        for (size_t i{}; i < images.size(); ++i) {
            if (!images[i] || std::find(images.begin(), images.begin() + i, images[i]) != images.begin() + i) {
                invalidate(); return false;
            }
        }
        if (m_count && (m_count != images.size() || !std::equal(images.begin(), images.end(), m_images.begin()))) {
            invalidate(); return false; // A swapchain's image handles cannot silently change.
        }
        std::copy(images.begin(), images.end(), m_images.begin());
        m_count = static_cast<uint32_t>(images.size());
        return true;
    }

    bool acquired(uint32_t index, uint64_t sequence, VkResult result) noexcept {
        if (result != VK_SUCCESS && result != VK_SUBOPTIMAL_KHR) return false;
        if (!m_valid || !m_count || index >= m_count || !sequence || sequence <= m_last_acquire || m_tickets[index]) {
            invalidate(); return false;
        }
        m_tickets[index] = sequence;
        m_last_acquire = sequence;
        return true;
    }

    std::optional<CameraSwapchainAcquisition> lookup(uint32_t index) const noexcept {
        if (!m_valid || index >= m_count || !m_tickets[index]) return {};
        return CameraSwapchainAcquisition{m_generation, m_tickets[index], m_images[index], index};
    }

    void begin_present(uint32_t index) noexcept {
        // Retire before forwarding present, not after: another thread can
        // reacquire the image as soon as the presentation engine releases it.
        if (index < m_count) m_tickets[index] = 0;
    }
    void invalidate() noexcept { m_valid = false; m_tickets.fill(0); }
    uint64_t generation() const noexcept {return m_valid ? m_generation : 0;}

private:
    std::array<VkImage, kMaxImages> m_images{};
    std::array<uint64_t, kMaxImages> m_tickets{};
    uint64_t m_generation{}, m_last_acquire{};
    uint32_t m_count{};
    bool m_valid{};
};

} // namespace detroitvr
