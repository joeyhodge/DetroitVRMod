#pragma once

#include "StockFraming.hpp"
#include "HeadsetIdentity.hpp"
#include <array>
#include <cstdint>

namespace detroitvr {
struct LiveUiLayout {
    float safe_fraction{.82f}, distance{2.f}, width{2.f}, vertical_offset{};
    bool operator==(const LiveUiLayout&) const = default;
};

enum class StickAction : uint8_t { Menu, Recenter, Framing, Stats, Disabled, Reader, Count };

struct StockShortcuts {
    StickAction tap{StickAction::Menu}, hold{StickAction::Recenter};
    uint8_t tenths{8};
    bool operator==(const StockShortcuts&) const = default;
    bool valid() const noexcept {
        return tap<StickAction::Count && hold<StickAction::Count && tenths>=5 && tenths<=15;
    }
};

struct StockDetail {
    // Zero uses the launcher's resolve preset. Overrides are live.
    int8_t sharp{}, stability{}, contrast{}, inspect_zoom{};
    bool operator==(const StockDetail&) const = default;
    constexpr bool valid() const noexcept {
        return sharp>=0 && sharp<=4 && stability>=0 && stability<=3 &&
            contrast>=0 && contrast<=3 && inspect_zoom>=0 && inspect_zoom<=3;
    }
};
static_assert(sizeof(StockDetail)==4);

struct StockPreset {
    LiveUiLayout layout{};
    StockHudTuning hud{};
    StockCameraTuning camera{};
    StockFraming framing{};
    uint8_t boost{};
    StockDetail detail{};
    int8_t dialogue_zoom{3};
    bool operator==(const StockPreset&) const = default;
    bool valid() const noexcept {
        return dialogue_zoom>=0 && dialogue_zoom<=StockHudTuning::zoom_limit &&
            hud.valid() && camera.valid() && detail.valid() && framing<=StockFraming::Wide && boost<=StockHudTuning::scale_limit &&
            layout.safe_fraction>=.5f && layout.safe_fraction<=.95f &&
            layout.distance>=.25f && layout.distance<=10.f &&
            layout.width>=.25f && layout.width<=10.f &&
            layout.vertical_offset>=-5.f && layout.vertical_offset<=5.f;
    }
};

// Global to the launch profile, not a camera slot. These are opt-outs:
// preferences cannot enable features forbidden by the launch configuration.
struct StockRendering {
    bool original_dof{}, unmirrored{}, original_depth{};
    uint8_t eye_scale{100};
    bool operator==(const StockRendering&) const = default;
};

struct StockPreferences {
    StockPreset current{};
    std::array<StockPreset,3> saved{};
    StockShortcuts shortcuts{};
    uint8_t selected{}, occupied{};
    bool performance{};
    StockRendering rendering{};
    bool operator==(const StockPreferences&) const = default;
    bool valid() const noexcept {
        if(!current.valid() || !shortcuts.valid() || selected>=saved.size() || occupied>=8 ||
            !valid_eye_scale(rendering.eye_scale)) return false;
        for(const auto& p:saved) if(!p.valid()) return false;
        return true;
    }
};
} // namespace detroitvr
