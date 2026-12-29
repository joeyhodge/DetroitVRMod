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
    int8_t yaw{}, lateral{}, dolly{}, hud_depth{}, bump{};
    int8_t guard{}; // 0 off, 1 soft, 2 authored midpoint, 3 depth-limited soft
    int8_t cinema{}, pitch{}; // authored tilt reduction, manual 2-degree trim
    constexpr float reading_distance() const noexcept {return 2.f+.2f*hud_depth;}
    // HUD depth travels with the stereo pair, but belongs to HUD settings.
    constexpr void reset_camera() noexcept {
        const auto depth=hud_depth;
        *this={};
        hud_depth=depth;
    }
    constexpr bool smooth_rig() const noexcept {return cinema || damping || (bump && !guard);}
    constexpr int world_percent() const noexcept {return 100+5*world;}
    constexpr int travel_percent() const noexcept {return 100+10*travel;}
    constexpr bool valid() const noexcept {
        return world>=-4 && world<=5 && travel>=-5 && travel<=2 &&
            height>=-10 && height<=10 && forward>=-10 && forward<=10 &&
            horizon>=0 && horizon<=3 && damping>=0 && damping<=3 && vignette>=0 && vignette<=3 &&
            yaw>=-4 && yaw<=4 && lateral>=-20 && lateral<=20 && dolly>=-10 && dolly<=15 &&
            hud_depth>=-1 && hud_depth<=5 && bump>=0 && bump<=3 && guard>=0 && guard<=3 &&
            cinema>=0 && cinema<=3 && pitch>=-6 && pitch<=6;
    }
    bool operator==(const StockCameraTuning&) const = default;
};

// One atomic publication per camera request, even while switching presets.
struct StockCameraRequest {
    uint8_t scale{0x54},comfort{},aim{0x14};
    // Height and forward each fit in five bits. Keep trim and cinema on
    // this same 64-bit publication, not a second load between the eyes.
    uint8_t height{10},forward{10+32*6};
    int8_t lateral{},dolly{};
    StockFraming framing{StockFraming::Full};
    constexpr void set(const StockCameraTuning& c) noexcept {
        if(!c.valid()) return;
        // Travel and HUD depth each occupy three bits. Keep the guard in
        // the spare high bits so it cannot change between eye reservations.
        scale=uint8_t(c.world+4+16*(c.travel+5)+128*(c.guard&1));
        comfort=uint8_t(c.horizon+4*c.damping+16*c.vignette+64*c.bump);
        aim=uint8_t(c.yaw+4+16*(c.hud_depth+1)+128*(c.guard>>1));
        const auto trim=unsigned(c.pitch+6);
        height=uint8_t((c.height+10)|(c.cinema<<5)|((trim>>3)<<7));
        forward=uint8_t((c.forward+10)|((trim&7)<<5));
        lateral=c.lateral;dolly=c.dolly;
    }
    constexpr StockCameraTuning camera() const noexcept {
        return {int8_t((scale&15)-4),int8_t(((scale>>4)&7)-5),int8_t((height&31)-10),int8_t((forward&31)-10),
            int8_t(comfort&3),int8_t((comfort>>2)&3),int8_t((comfort>>4)&3),
            int8_t((aim&15)-4),lateral,dolly,int8_t(((aim>>4)&7)-1),int8_t(comfort>>6),
            int8_t((scale>>7)|((aim>>6)&2)),int8_t((height>>5)&3),
            int8_t(int(((height>>7)<<3)|(forward>>5))-6)};
    }
    bool operator==(const StockCameraRequest&) const = default;
};
static_assert(sizeof(StockCameraRequest)==8 && StockCameraRequest{}.camera()==StockCameraTuning{});

// One value is latched by the left camera and shared by both eye uploads.
struct StockHudTuning {
    int8_t subtitle_lift{}, hud_scale{}, hint_lift{}, marker_relief{}, inset{}, subtitle_fit{};
    // Published as a single lock-free word with the current pair.
    int8_t marker_zoom{};
    // Separate opt-ins: a shared input in AFR/Sync says nothing about the
    // depth of a Native marker. Keep the pair's publication one word.
    int8_t shared_markers:4{}, native_plane:4{};
    static constexpr int lift_limit=3, scale_limit=2, relief_limit=3, zoom_limit=5;
    constexpr bool valid() const noexcept {
        return subtitle_lift>=-lift_limit && subtitle_lift<=lift_limit &&
            hud_scale>=-scale_limit && hud_scale<=scale_limit &&
            hint_lift>=0 && hint_lift<=lift_limit && marker_relief>=-relief_limit && marker_relief<=relief_limit &&
            inset>=0 && inset<=3 && subtitle_fit>=0 && subtitle_fit<=3 &&
            marker_zoom>=0 && marker_zoom<=zoom_limit && shared_markers>=0 && shared_markers<=1 &&
            native_plane>=0 && native_plane<=1;
    }
    constexpr StockHudTuning reading(bool held,unsigned boost,int prompt=0) const noexcept {
        auto effective=*this;
        if(held && valid() && boost<=scale_limit)
            effective.hud_scale=int8_t(hud_scale+int(boost)>scale_limit ? scale_limit : hud_scale+int(boost));
        if(held && valid() && prompt>0 && prompt<=3)
            effective.marker_zoom=int8_t(marker_zoom+prompt>zoom_limit ? zoom_limit : marker_zoom+prompt);
        return effective;
    }
    constexpr int scale_percent() const noexcept {return 100+10*hud_scale;}
    constexpr int marker_percent() const noexcept {return 100+20*marker_zoom;}
    constexpr bool adjust_markers() const noexcept {return marker_relief || marker_zoom || shared_markers;}
    bool operator==(const StockHudTuning&) const = default;
};
static_assert(sizeof(StockHudTuning)==8);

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
