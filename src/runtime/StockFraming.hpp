#pragma once

#include <cstdint>

namespace detroitvr {

// Full uses the two located views without fitting a desktop-shaped window.
enum class StockFraming : uint8_t { Full, Fitted, Wide };

// Camera basis in metres. Never adjust a physical OpenXR pose or lens.
struct StockCameraTuning {
    int8_t world{}, travel{}, height{}, forward{};
    constexpr int world_percent() const noexcept {return 100+5*world;}
    constexpr int travel_percent() const noexcept {return 100+10*travel;}
    constexpr bool valid() const noexcept {
        return world>=-4 && world<=5 && travel>=-5 && travel<=2 &&
            height>=-10 && height<=10 && forward>=-10 && forward<=10;
    }
    bool operator==(const StockCameraTuning&) const = default;
};

// One value is latched by the left camera and shared by both eye uploads.
struct StockHudTuning {
    int8_t subtitle_lift{}, hud_scale{}, hint_lift{}, marker_relief{};
    static constexpr int lift_limit=3, scale_limit=2, relief_limit=3;
    constexpr bool valid() const noexcept {
        return subtitle_lift>=-lift_limit && subtitle_lift<=lift_limit &&
            hud_scale>=-scale_limit && hud_scale<=scale_limit &&
            hint_lift>=0 && hint_lift<=lift_limit && marker_relief>=0 && marker_relief<=relief_limit;
    }
    constexpr StockHudTuning reading(bool held,unsigned boost) const noexcept {
        auto effective=*this;
        if(held && valid() && boost<=scale_limit)
            effective.hud_scale=int8_t(hud_scale+int(boost)>scale_limit ? scale_limit : hud_scale+int(boost));
        return effective;
    }
    constexpr int scale_percent() const noexcept {return 100+10*hud_scale;}
    bool operator==(const StockHudTuning&) const = default;
};

constexpr StockFraming next_stock_framing(StockFraming current, bool backwards = false) noexcept {
    switch (current) {
    case StockFraming::Full:   return backwards ? StockFraming::Wide : StockFraming::Fitted;
    case StockFraming::Fitted: return backwards ? StockFraming::Full : StockFraming::Wide;
    case StockFraming::Wide:   return backwards ? StockFraming::Fitted : StockFraming::Full;
    }
    return StockFraming::Full;
}

} // namespace detroitvr
