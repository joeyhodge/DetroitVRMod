#pragma once

#include "runtime/LiveControls.hpp"
#include "runtime/StockFraming.hpp"
#include "runtime/StockDeliveryMonitor.hpp"
#include <vulkan/vulkan_core.h>
#include <atomic>
#include <memory>
#include <span>

namespace detroitvr {

// A snapshot is immutable and shared by both eyes, never a game resource.
class StockSettingsMenu {
public:
    struct Image;
    using Snapshot = std::shared_ptr<const Image>;
    StockSettingsMenu();
    void update(const LiveControls::Update& input, StockFraming framing, StockPerformance metrics={},
        const HeadsetInfo& headset={}) noexcept;
    static bool compact(const Snapshot&) noexcept;
    static LiveControls::Page page(const Snapshot&) noexcept;
    Snapshot snapshot() const noexcept;
    static VkRect2D bounds(VkRect2D scene, bool compact=false) noexcept;
    static bool paint(const Snapshot& menu, std::span<std::byte> staging, unsigned layers,
        VkFormat format, VkExtent2D extent, VkRect2D scene) noexcept;

private:
    struct State;
    const std::shared_ptr<State> m_state;
    std::atomic_bool m_active{};
};

} // namespace detroitvr
