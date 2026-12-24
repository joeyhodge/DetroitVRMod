#pragma once

#include "HeadsetIdentity.hpp"

#include <atomic>
#include <chrono>
#include <string_view>

namespace detroitvr {

// Read once while installing the renderer callbacks. The runtime must also
// identify itself before the first headset frame: a launcher name isn't proof.
enum class StockDisplayLaunch { Off, Survey, Simulator, Targets, Headset, Geometry, Atlas, NativeFrame, NativeHeadset, Invalid };
inline std::atomic<StockDisplayLaunch> stock_display_launch{StockDisplayLaunch::Off};

constexpr bool single_display(StockDisplayLaunch launch) noexcept {
    return launch==StockDisplayLaunch::NativeFrame || launch==StockDisplayLaunch::NativeHeadset;
}

// Scope the wider journal to a single sampled camera. Expire even if the
// next camera callback never arrives (pause, device reset, aborted frame).
class StockGeometryWindow {
    using Clock=std::chrono::steady_clock;
    inline static std::atomic<Clock::rep> until{};
public:
    static void arm(bool sample) noexcept {
        until.store(sample ? (Clock::now()+std::chrono::milliseconds(120)).time_since_epoch().count() : 0,
            std::memory_order_relaxed);
    }
    static bool active() noexcept {
        const auto end=until.load(std::memory_order_relaxed);
        return end && Clock::now().time_since_epoch().count()<end &&
            stock_display_launch.load(std::memory_order_relaxed)==StockDisplayLaunch::Geometry;
    }
};

constexpr StockDisplayLaunch display_launch(std::wstring_view repeat,std::wstring_view headset,
        std::wstring_view targets,std::wstring_view manifest,std::wstring_view automation,
        std::wstring_view native_headset={},std::wstring_view openxr_mode={},std::wstring_view steamvr={}) {
    using Route=StockDisplayLaunch;
    // Portable launches follow the active PC runtime. Never turn an isolated
    // experiment or a legacy WMR-only request into a generic headset launch.
    if(!steamvr.empty() && (steamvr!=L"1" || openxr_mode.empty() ||
        !manifest.ends_with(L"\\steamxr_win64.json"))) return Route::Invalid;
    if(!openxr_mode.empty()) {
        if(!repeat.empty() || !targets.empty() || (steamvr.empty() && !manifest.empty()) || !automation.empty() ||
           !headset.empty() || !native_headset.empty()) return Route::Invalid;
        if(openxr_mode==L"Native") return Route::NativeHeadset;
        if(openxr_mode==L"Synced") return Route::Headset;
        if(openxr_mode==L"AFR") return Route::Off; // no display repeat
        return Route::Invalid;
    }
    if(!native_headset.empty())
        return native_headset==L"1" && repeat.empty() && headset.empty() && targets.empty() &&
            manifest.empty() && automation.empty() ? Route::NativeHeadset : Route::Invalid;
    if(!headset.empty()) {
        return headset==L"1" && repeat.empty() && targets.empty() && manifest.empty() && automation.empty()
            ? Route::Headset : Route::Invalid;
    }
    if(repeat.empty() && targets.empty()) return Route::Off;
    if(automation!=L"1" || !manifest.ends_with(L"\\openxr_simulator.json")) return Route::Invalid;
    if(repeat==L"single" && targets==L"atlas") return Route::NativeFrame;
    if(repeat==L"survey" && targets.empty()) return Route::Survey;
    if(repeat!=L"locked") return Route::Invalid;
    if(targets==L"geometry") return Route::Geometry;
    if(targets==L"atlas") return Route::Atlas;
    return targets.empty() ? Route::Simulator : targets==L"1" ? Route::Targets : Route::Invalid;
}

constexpr bool display_runtime(StockDisplayLaunch route,bool synced,bool wmr_requested,std::string_view name,
                               bool native_requested=false,std::wstring_view openxr_mode={},bool steamvr=false) {
    using Route=StockDisplayLaunch;
    if(steamvr && (openxr_mode.empty() || !is_steamvr(name))) return false;
    if(!openxr_mode.empty()) {
        if(name.empty() || name=="OpenXR Simulator Runtime" || native_requested || wmr_requested ||
           route==Route::Invalid) return false;
        return route==display_launch({},{},{},{},{},{},openxr_mode) && synced==(route==Route::Headset);
    }
    if(native_requested || route==Route::NativeHeadset)
        return native_requested && route==Route::NativeHeadset && !synced && !wmr_requested &&
            name=="Windows Mixed Reality Runtime";
    if(wmr_requested || route==Route::Headset)
        return wmr_requested && route==Route::Headset && synced && name=="Windows Mixed Reality Runtime";
    if(route==Route::NativeFrame) return !synced && name=="OpenXR Simulator Runtime";
    if(route==Route::Simulator || route==Route::Targets || route==Route::Geometry || route==Route::Atlas)
        return synced && name=="OpenXR Simulator Runtime";
    return !synced && (route==Route::Off || (route==Route::Survey && name=="OpenXR Simulator Runtime"));
}
} // namespace detroitvr
