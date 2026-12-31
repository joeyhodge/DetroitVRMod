#pragma once
#include "runtime/StockDisplayLaunch.hpp"

namespace detroitvr::mv {
enum class Trial { Off, Audit, Simulator, Desktop, Quality, Ultra };

// All headset routes use NativeHeadset. Require a separate one-launch opt-in
// for each family; a simulator or WMR flag must not arm a portable launch.
template<class Read> Trial trial(StockDisplayLaunch launch,Read read) {
    const auto sim=read(L"DETROITVR_MULTIVIEW");
    const auto wmr=read(L"DETROITVR_WMR_MULTIVIEW");
    const auto xr=read(L"DETROITVR_OPENXR_MULTIVIEW");
    if(launch==StockDisplayLaunch::NativeFrame && wmr.empty() && xr.empty() && !read(L"SIMXR_DATA_DIR").empty())
        return sim==L"2" ? Trial::Simulator : sim==L"1" ? Trial::Audit : Trial::Off;
    if(launch!=StockDisplayLaunch::NativeHeadset || wmr.empty()==xr.empty() || !sim.empty()) return Trial::Off;
    const auto profile=read(L"DETROITVR_PROFILE_ID");
    const auto portable=read(L"DETROITVR_OPENXR_MODE");
    if(!xr.empty() ? (portable!=L"Native" || !valid_headset_id(profile)) :
                     (!portable.empty() || !profile.empty())) return Trial::Off;
    if(display_launch(read(L"DETROITVR_SIMULATOR_REPEAT"),read(L"DETROITVR_WMR_SYNC"),
            read(L"DETROITVR_SIMULATOR_TARGETS"),read(L"XR_RUNTIME_JSON"),read(L"SIMXR_AUTOMATION_ONLY"),
            read(L"DETROITVR_WMR_NATIVE"),portable,read(L"DETROITVR_STEAMVR"),read(L"DETROITVR_WMR_MONO"))!=launch)
        return Trial::Off;
    if(!read(L"SIMXR_DATA_DIR").empty() || !read(L"DETROITVR_SCENE_PERCENT").empty() ||
       read(L"DETROITVR_GPU_COPY")!=L"1" || read(L"DETROITVR_STABLE_COLOR")!=L"1" ||
       read(L"DETROITVR_EXPAND_TILES")!=L"1" || !read(L"DETROITVR_ADAPTIVE_COLOR").empty() ||
       !read(L"DETROITVR_CLARITY").empty() || !read(L"DETROITVR_REPROJECT").empty() ||
       !read(L"DETROITVR_RECONSTRUCTION").empty() || !read(L"DETROITVR_FIDELITYFX").empty()) return Trial::Off;
    const auto& tag=xr.empty() ? wmr : xr;
    const auto output=read(L"DETROITVR_NATIVE_OUTPUT");
    if(tag==L"1" && output.empty()) return Trial::Desktop;
    if(tag==L"Q" && output==L"1296") return Trial::Quality;
    if(tag==L"U" && output==L"1440") return Trial::Ultra;
    return Trial::Off;
}

constexpr bool within_extent(Trial trial,uint32_t width,uint32_t height) noexcept {
    if(!width || !height || (width&1)) return false;
    if(trial==Trial::Desktop) return width<=1920 && height<=1080;
    if(trial==Trial::Quality) return width==2304 && height==1296;
    if(trial==Trial::Ultra) return width==2560 && height==1440;
    return (trial==Trial::Simulator || trial==Trial::Audit) &&
        ((width<=2560 && height<=1440) || (width==2688 && height==1512) || (width==3072 && height==1728));
}

// The menu runs on another thread. Only publish session-level evidence,
// never inspect command buffers or wait for device work from the UI.
enum class Status : uint8_t { Off, Audit, Fallback, Armed, Recorded, Confirmed };
inline std::atomic<Status> status{Status::Off};
} // namespace detroitvr::mv
