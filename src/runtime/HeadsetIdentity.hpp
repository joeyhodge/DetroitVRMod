#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <string>
#include <string_view>

namespace detroitvr {

constexpr bool is_steamvr(std::string_view name) noexcept {
    return name=="SteamVR" || name.starts_with("SteamVR/") || name.starts_with("SteamVR ");
}

// This ID groups identical runtime/model combinations, not individual devices.
// Do not use a transient XrSystemId, driver version, serial or raw path component.
inline std::string headset_id(std::string_view runtime, uint32_t vendor, std::string_view model) {
    if(runtime.empty() || model.empty()) return {};
    uint64_t id=14695981039346656037ull;
    const auto mix=[&](uint8_t v) { id=(id^v)*1099511628211ull; };
    for(auto c:runtime) mix(uint8_t(c));
    mix(0);
    for(int i=0;i<4;++i) mix(uint8_t(vendor>>(8*i)));
    for(auto c:model) mix(uint8_t(c));
    std::string out(16,'0');
    for(auto& c:out) {c="0123456789ABCDEF"[id>>60];id<<=4;}
    return out;
}

constexpr bool valid_headset_id(std::wstring_view id) noexcept {
    return id.size()==16 && id.find_first_not_of(L"0123456789ABCDEF")==id.npos;
}

inline std::wstring headset_filename(std::wstring_view id,bool epic=false) {
    if(!valid_headset_id(id)) return {};
    return std::wstring(epic ? L"Preferences-Epic-XR-" : L"Preferences-XR-")+std::wstring(id)+L".ini";
}

constexpr bool valid_eye_scale(int percent) noexcept {
    return percent>=60 && percent<=120 && percent%10==0;
}

constexpr uint32_t scaled_dimension(uint32_t recommended, uint32_t limit, unsigned percent) noexcept {
    if(!recommended || !limit || !valid_eye_scale(percent)) return 0;
    return uint32_t(std::clamp<uint64_t>((uint64_t(recommended)*percent+50)/100,1,limit));
}

// Fixed size to keep copying an ImGui snapshot allocation-free. The device
// can report a name longer than the visible field; never use it as a format.
struct HeadsetInfo {
    std::array<char,64> runtime{}, model{};
    std::array<char,17> profile{};
    std::array<uint32_t,2> width{}, height{};
    uint32_t predicted_hz_x10{}, refresh_hz_x10{};
    uint8_t scale{100};
    bool enable2{}, rgba{};
    bool operator==(const HeadsetInfo&) const = default;
    template<size_t N>
    static void label(std::array<char,N>& target, std::string_view text) noexcept {
        size_t i=0;
        for(unsigned char c:text.substr(0,N-1)) target[i++]=c>=32 && c<127 ? char(c) : '?';
        target[i]=0;
    }
};
} // namespace detroitvr
