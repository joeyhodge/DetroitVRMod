#pragma once

#include "HeadsetIdentity.hpp"

#include <atomic>
#include <chrono>
#include <string_view>

namespace detroitvr {

// Read once while installing the renderer callbacks. The runtime must also
// identify itself before the first headset frame: a launcher name isn't proof.
enum class StockDisplayLaunch { Off, Survey, Simulator, Targets, Headset, Geometry, Atlas, NativeFrame, NativeHeadset,
                                MonoSimulator, MonoHeadset, MonoWmr, Invalid };
inline std::atomic<StockDisplayLaunch> stock_display_launch{StockDisplayLaunch::Off};

constexpr bool single_display(StockDisplayLaunch launch) noexcept {
    return launch==StockDisplayLaunch::NativeFrame || launch==StockDisplayLaunch::NativeHeadset;
}

constexpr bool mono_display(StockDisplayLaunch launch) noexcept {
    return launch==StockDisplayLaunch::MonoSimulator || launch==StockDisplayLaunch::MonoHeadset ||
           launch==StockDisplayLaunch::MonoWmr;
}
inline bool stock_mono() noexcept {
    return mono_display(stock_display_launch.load(std::memory_order_acquire));
}
// Only the producer schedule is shared. Mono has neither atlas draws nor a
// second camera lease, and is never a fallback for a missing stereo eye.
inline bool stock_single_source() noexcept {
    const auto route=stock_display_launch.load(std::memory_order_acquire);
    return single_display(route) || mono_display(route);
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
        std::wstring_view native_headset={},std::wstring_view openxr_mode={},std::wstring_view steamvr={},
        std::wstring_view mono_wmr={}) {
    using Route=StockDisplayLaunch;
    if(!mono_wmr.empty())
        return mono_wmr==L"1" && repeat.empty() && headset.empty() && targets.empty() && manifest.empty() &&
            automation.empty() && native_headset.empty() && openxr_mode.empty() && steamvr.empty() ?
            Route::MonoWmr : Route::Invalid;
    // Portable launches follow the active PC runtime. Never turn an isolated
    // experiment or a legacy WMR-only request into a generic headset launch.
    if(!steamvr.empty() && (steamvr!=L"1" || openxr_mode.empty() ||
        !manifest.ends_with(L"\\steamxr_win64.json"))) return Route::Invalid;
    if(!openxr_mode.empty()) {
        if(!repeat.empty() || !targets.empty() || (steamvr.empty() && !manifest.empty()) || !automation.empty() ||
           !headset.empty() || !native_headset.empty()) return Route::Invalid;
        if(openxr_mode==L"Native") return Route::NativeHeadset;
        if(openxr_mode==L"Mono") return Route::MonoHeadset;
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
    if(repeat==L"mono" && targets.empty()) return Route::MonoSimulator;
    if(repeat==L"survey" && targets.empty()) return Route::Survey;
    if(repeat!=L"locked") return Route::Invalid;
    if(targets==L"geometry") return Route::Geometry;
    if(targets==L"atlas") return Route::Atlas;
    return targets.empty() ? Route::Simulator : targets==L"1" ? Route::Targets : Route::Invalid;
}

constexpr bool epic_simulator_route(std::wstring_view renderer,StockDisplayLaunch route,
                                     std::wstring_view manifest,std::wstring_view automation) noexcept {
    if(automation!=L"1" || !manifest.ends_with(L"\\openxr_simulator.json")) return false;
    using Route=StockDisplayLaunch;
    return (renderer==L"Native" && route==Route::NativeFrame) ||
           (renderer==L"Synced" && route==Route::Simulator) ||
           (renderer==L"Mono" && route==Route::MonoSimulator) ||
           (renderer==L"AFR" && route==Route::Off);
}

// display_launch has already checked the underlying repeat/manifest flags.
// Independently match the requested edition and renderer. In particular the
// AFR route is Off, not proof by itself that a valid launch was requested.
struct EpicLaunch {
    std::wstring_view simulator,wmr,openxr;
    constexpr bool selected() const noexcept {
        return !simulator.empty() || !wmr.empty() || !openxr.empty();
    }
    constexpr bool matches(StockDisplayLaunch route,std::wstring_view manifest,
                           std::wstring_view automation,std::wstring_view portable,
                           std::wstring_view profile) const noexcept {
        using Route=StockDisplayLaunch;
        if(int(!simulator.empty())+int(!wmr.empty())+int(!openxr.empty())!=1) return false;
        if(!openxr.empty()) return valid_headset_id(profile) && portable==openxr &&
            route!=Route::Invalid && route==display_launch({},{},{},{},{},{},openxr);
        if(!portable.empty() || !profile.empty()) return false;
        if(!simulator.empty()) return epic_simulator_route(simulator,route,manifest,automation);
        return manifest.empty() && automation.empty() && (
            (wmr==L"Native" && route==Route::NativeHeadset) ||
            (wmr==L"Synced" && route==Route::Headset) ||
            (wmr==L"Mono" && route==Route::MonoWmr) ||
            (wmr==L"AFR" && route==Route::Off));
    }
};

constexpr bool epic_runtime_matches(bool simulator,bool wmr,std::string_view name) noexcept {
    if(simulator) return !wmr && name=="OpenXR Simulator Runtime";
    return !wmr || name=="Windows Mixed Reality Runtime";
}

constexpr bool display_runtime(StockDisplayLaunch route,bool synced,bool wmr_requested,std::string_view name,
                               bool native_requested=false,std::wstring_view openxr_mode={},bool steamvr=false,
                               bool mono_wmr=false) {
    using Route=StockDisplayLaunch;
    if(mono_wmr || route==Route::MonoWmr)
        return mono_wmr && route==Route::MonoWmr && !synced && !wmr_requested && !native_requested &&
            !steamvr && openxr_mode.empty() && name=="Windows Mixed Reality Runtime";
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
    if(route==Route::NativeFrame || route==Route::MonoSimulator) return !synced && name=="OpenXR Simulator Runtime";
    if(route==Route::Simulator || route==Route::Targets || route==Route::Geometry || route==Route::Atlas)
        return synced && name=="OpenXR Simulator Runtime";
    return !synced && (route==Route::Off || (route==Route::Survey && name=="OpenXR Simulator Runtime"));
}
} // namespace detroitvr
