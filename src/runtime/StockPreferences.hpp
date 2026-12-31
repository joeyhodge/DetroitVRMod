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

enum class StickAction : uint8_t { Menu, Recenter, Framing, Stats, Disabled, Reader, Document, Count };

// Shared across camera slots. Opening a document, cinema screen or pointer
// is transient; only the user's tuning is serialized.
struct StockExperience {
    int8_t zoom{4}, distance{12}, height{}, follow{};
    int8_t comfort{}, detail{}, reflections{}, aim{};
    bool operator==(const StockExperience&) const = default;
    constexpr bool valid() const noexcept {
        return zoom>=0 && zoom<=12 && distance>=7 && distance<=30 && height>=-6 && height<=6 &&
            follow>=0 && follow<=1 && comfort>=0 && comfort<=3 && detail>=0 && detail<=5 &&
            reflections>=0 && reflections<=2 && aim>=0 && aim<=2;
    }
};
static_assert(sizeof(StockExperience)==8);

struct StockShortcuts {
    StickAction tap{StickAction::Menu}, hold{StickAction::Recenter};
    uint8_t tenths{8};
    bool operator==(const StockShortcuts&) const = default;
    bool valid() const noexcept {
        return tap<StickAction::Count && hold<StickAction::Count && tenths>=5 && tenths<=15;
    }
};

// User mappings are saved, permission to control Detroit is not. Inputs are
// indexed by physical control so moving the aim hand never swaps bindings.
struct StockMotionOptions {
    enum Binding : int8_t { Disabled, Use, Inspect, Switch, Focus, Space,
        One, Two, Three, Four, Q, E, S, W, A, D, F, Tab, Choices, Count };
    enum Button { LeftTrigger, RightTrigger, LeftGrip, RightGrip };
    int8_t pointer{1}; // off, right, left (settings only)
    int8_t swap_sticks{}, deadzone{3}, turn{2}, invert{};
    int8_t drag{2}, pointing{2}, haptics{2};
    std::array<int8_t,4> bindings{Switch,Use,Focus,Inspect};
    // Physical order on Touch / HP: left X,Y, right A,B.
    std::array<int8_t,4> face{One,Two,Four,Three};
    int8_t snap{}, relative{};
    bool operator==(const StockMotionOptions&) const = default;
    constexpr bool valid() const noexcept {
        if(snap<0 || snap>3 || relative<0 || relative>1 ||
           pointer<0 || pointer>2 || swap_sticks<0 || swap_sticks>1 || invert<0 || invert>1 ||
           deadzone<1 || deadzone>6 || turn<0 || turn>5 || drag<0 || drag>4 ||
           pointing<0 || pointing>4 || haptics<0 || haptics>4) return false;
        for(auto b:bindings) if(b<Disabled || b>=Count) return false;
        for(auto b:face) if(b!=Disabled && (b<Space || b>=Choices)) return false;
        return true;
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
    StockMotionOptions motion{};
    StockExperience experience{};
    bool operator==(const StockPreferences&) const = default;
    bool valid() const noexcept {
        if(!current.valid() || !shortcuts.valid() || !motion.valid() || !experience.valid() || selected>=saved.size() || occupied>=8 ||
            !valid_eye_scale(rendering.eye_scale)) return false;
        for(const auto& p:saved) if(!p.valid()) return false;
        return true;
    }
};
} // namespace detroitvr
