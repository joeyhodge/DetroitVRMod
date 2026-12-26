#pragma once

#include <cstdint>

namespace detroitvr {

// Full uses the two located views without fitting a desktop-shaped window.
enum class StockFraming : uint8_t { Full, Fitted, Wide };

// Camera basis in metres. Never adjust a physical OpenXR pose or lens.
struct StockCameraTuning {
    int8_t world{}, travel{}, height{}, forward{};
    // Authored rig only. 1 = Y up, 2 = Z up. Never filter the headset.
    int8_t horizon{}, damping{}, vignette{};
    constexpr int world_percent() const noexcept {return 100+5*world;}
    constexpr int travel_percent() const noexcept {return 100+10*travel;}
    constexpr bool valid() const noexcept {
        return world>=-4 && world<=5 && travel>=-5 && travel<=2 &&
            height>=-10 && height<=10 && forward>=-10 && forward<=10 &&
            horizon>=0 && horizon<=2 && damping>=0 && damping<=3 && vignette>=0 && vignette<=3;
    }
    bool operator==(const StockCameraTuning&) const = default;
};

// One value is latched by the left camera and shared by both eye uploads.
struct StockHudTuning {
    int8_t subtitle_lift{}, hud_scale{}, hint_lift{}, marker_relief{}, inset{}, subtitle_fit{};
    // Published as a single lock-free word with the current pair.
    int8_t marker_zoom{}, shared_markers{};
    static constexpr int lift_limit=3, scale_limit=2, relief_limit=3, zoom_limit=5;
    constexpr bool valid() const noexcept {
        return subtitle_lift>=-lift_limit && subtitle_lift<=lift_limit &&
            hud_scale>=-scale_limit && hud_scale<=scale_limit &&
            hint_lift>=0 && hint_lift<=lift_limit && marker_relief>=-relief_limit && marker_relief<=relief_limit &&
            inset>=0 && inset<=3 && subtitle_fit>=0 && subtitle_fit<=3 &&
            marker_zoom>=0 && marker_zoom<=zoom_limit && shared_markers>=0 && shared_markers<=1;
    }
    constexpr StockHudTuning reading(bool held,unsigned boost) const noexcept {
        auto effective=*this;
        if(held && valid() && boost<=scale_limit)
            effective.hud_scale=int8_t(hud_scale+int(boost)>scale_limit ? scale_limit : hud_scale+int(boost));
        return effective;
    }
    constexpr int scale_percent() const noexcept {return 100+10*hud_scale;}
    constexpr int marker_percent() const noexcept {return 100+20*marker_zoom;}
    constexpr bool adjust_markers() const noexcept {return marker_relief || marker_zoom || shared_markers;}
    bool operator==(const StockHudTuning&) const = default;
};

// Half angles in tangent space. The launcher preview and the two live
// viewports use the same math; only the runtime supplies the actual lenses.
struct StockHudBounds {
    float half_width,half_height,lift;
};
constexpr StockHudBounds stock_hud_bounds(StockHudTuning t,bool subtitle) noexcept {
    const float w=subtitle ? .92f*(1.f-.05f*t.subtitle_fit) :
        .68f*t.scale_percent()*.01f*(1.f-.05f*t.inset);
    const float h=w*9.f/16.f;
    return {w,h,subtitle ? .82f*h-.215f+.035f*t.subtitle_lift : .035f+.03f*t.hint_lift};
}

constexpr StockFraming next_stock_framing(StockFraming current, bool backwards = false) noexcept {
    switch (current) {
    case StockFraming::Full:   return backwards ? StockFraming::Wide : StockFraming::Fitted;
    case StockFraming::Fitted: return backwards ? StockFraming::Full : StockFraming::Wide;
    case StockFraming::Wide:   return backwards ? StockFraming::Fitted : StockFraming::Full;
    }
    return StockFraming::Full;
}

} // namespace detroitvr
