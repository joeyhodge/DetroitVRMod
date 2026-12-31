#pragma once
#include "runtime/StockDisplayLaunch.hpp"

namespace detroitvr::mv {
enum class Trial : uint16_t {
    Off, Audit, Simulator, Desktop, Quality=1296, Ultra=1440, Wide=1512,
    Detail=1620, WidePlus=1728, UltraPlus=1800
};

constexpr uint32_t output_height(Trial scope) noexcept {
    return scope>=Trial::Quality ? static_cast<uint32_t>(scope) : 0;
}

constexpr Trial tier(std::wstring_view output) noexcept {
    if(output.empty()) return Trial::Desktop;
    if(output==L"1296") return Trial::Quality;
    if(output==L"1440") return Trial::Ultra;
    if(output==L"1512") return Trial::Wide;
    if(output==L"1620") return Trial::Detail;
    if(output==L"1728") return Trial::WidePlus;
    if(output==L"1800") return Trial::UltraPlus;
    return Trial::Off;
}

constexpr bool matches_output(Trial scope,uint32_t height) noexcept {
    const auto expected=output_height(scope);
    return !expected || expected==height;
}

// All headset routes use NativeHeadset. Require a separate one-launch opt-in
// for each family; a simulator or WMR flag must not arm a portable launch.
template<class Read> Trial trial(StockDisplayLaunch launch,Read read) {
    const auto sim=read(L"DETROITVR_MULTIVIEW");
    const auto wmr=read(L"DETROITVR_WMR_MULTIVIEW");
    const auto xr=read(L"DETROITVR_OPENXR_MULTIVIEW");
    const auto output=read(L"DETROITVR_NATIVE_OUTPUT");
    const auto scope=tier(output);
    if(scope==Trial::Off) return Trial::Off;
    const bool simulator=launch==StockDisplayLaunch::NativeFrame;
    if(simulator) {
        if(!wmr.empty() || !xr.empty() || read(L"SIMXR_DATA_DIR").empty()) return Trial::Off;
        if(sim==L"1") return Trial::Audit;
        if(sim!=L"2") return Trial::Off;
        if(scope<=Trial::Ultra) return Trial::Simulator;
        if(scope==Trial::Wide || scope==Trial::WidePlus) return scope;
    } else if(launch!=StockDisplayLaunch::NativeHeadset || wmr.empty()==xr.empty() || !sim.empty()) return Trial::Off;

    // A single stale environment variable must not silently change the
    // resolve or arm an unbudgeted high-resolution multiview pipeline.
    if(!read(L"DETROITVR_SCENE_PERCENT").empty() || read(L"DETROITVR_GPU_COPY")!=L"1" ||
       read(L"DETROITVR_STABLE_COLOR")!=L"1" || read(L"DETROITVR_EXPAND_TILES")!=L"1" ||
       !read(L"DETROITVR_CLARITY").empty() || !read(L"DETROITVR_REPROJECT").empty()) return Trial::Off;
    const auto adaptive=read(L"DETROITVR_ADAPTIVE_COLOR");
    const auto reconstruction=read(L"DETROITVR_RECONSTRUCTION");
    const auto fx=read(L"DETROITVR_FIDELITYFX");
    if(fx.empty()) {
        if(!adaptive.empty() || !reconstruction.empty()) return Trial::Off;
    } else if(fx!=L"1" || adaptive!=L"1" || reconstruction!=L"2") return Trial::Off;
    if(simulator) return scope;
    const auto profile=read(L"DETROITVR_PROFILE_ID");
    const auto portable=read(L"DETROITVR_OPENXR_MODE");
    if(!xr.empty() ? (portable!=L"Native" || !valid_headset_id(profile)) :
                     (!portable.empty() || !profile.empty())) return Trial::Off;
    if(display_launch(read(L"DETROITVR_SIMULATOR_REPEAT"),read(L"DETROITVR_WMR_SYNC"),
            read(L"DETROITVR_SIMULATOR_TARGETS"),read(L"XR_RUNTIME_JSON"),read(L"SIMXR_AUTOMATION_ONLY"),
            read(L"DETROITVR_WMR_NATIVE"),portable,read(L"DETROITVR_STEAMVR"),read(L"DETROITVR_WMR_MONO"))!=launch)
        return Trial::Off;
    if(!read(L"SIMXR_DATA_DIR").empty()) return Trial::Off;
    std::wstring_view tag=xr.empty() ? wmr : xr;
    if(tag.starts_with(L"F")!=(fx==L"1")) return Trial::Off;
    if(!fx.empty()) tag.remove_prefix(1);
    const std::wstring_view expected=scope==Trial::Desktop ? L"1" : scope==Trial::Quality ? L"Q" :
        scope==Trial::Ultra ? L"U" : std::wstring_view(output);
    return tag==expected ? scope : Trial::Off;
}

constexpr bool within_extent(Trial trial,uint32_t width,uint32_t height) noexcept {
    if(!width || !height || (width&1)) return false;
    if(trial==Trial::Desktop) return width<=1920 && height<=1080;
    if(auto expected=output_height(trial)) return height==expected && width==expected*16/9;
    return (trial==Trial::Simulator || trial==Trial::Audit) && width<=2560 && height<=1440;
}

// The menu runs on another thread. Only publish session-level evidence,
// never inspect command buffers or wait for device work from the UI.
enum class Status : uint8_t { Off, Audit, Fallback, Armed, Recorded, Confirmed, Cooling };
inline std::atomic<Status> status{Status::Off};
// Only an admitted Ultra+ / FidelityFX trial can request larger depth and
// motion snapshots. Losing the reserve stops new snapshots, not live readers.
inline std::atomic_bool ultraGuides{};
} // namespace detroitvr::mv
