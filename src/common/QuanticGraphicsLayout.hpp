#pragma once

#include <atomic>
#include <cstdint>
#include <string_view>

namespace detroitvr::stock_layout {

// Separate from the Steam allowlist. Only explicit Epic launches may use
// this profile. Addresses below are relative to the loaded game, not the DLL.
inline constexpr std::string_view epic_digest =
    "dd8ace120dbfec2481097c7ce553162b9d34a05bc0fe92f9509ccb144116bec1";
inline constexpr uint32_t epic_image_size=0x388f000, epic_timestamp=1692210558;
inline constexpr uint64_t epic_file_size=57782272;

struct EpicCode { uint32_t reference,rva,size; const char* sha; };
struct DataSite { uint32_t reference,rva; };
struct VirtualSlot { uint32_t location,method; };
#include "EpicCameraProfile.inl"

constexpr bool matches_epic(std::string_view digest,uint64_t size,uint32_t image,uint32_t timestamp) noexcept {
    return digest==epic_digest && size==epic_file_size && image==epic_image_size && timestamp==epic_timestamp;
}

// Each callback address must belong to a checked block or be an explicit data
// reference. A new constant missing from the profile fails at compile time.
struct Site {
    uint32_t steam,epic;
    consteval Site(uint32_t key):steam(key),epic(0) {
        for(const auto& p:epic_data) if(p.reference==key) {epic=p.rva;return;}
        for(const auto& p:epic_code) if(key>=p.reference && key-p.reference<p.size) {
            epic=p.rva+(key-p.reference);
            return;
        }
        throw "Unmapped renderer site";
    }
};

// Selected once before the observer publishes any callback. No image scanning,
// profile switches, or per-frame table searches.
inline std::atomic_bool epic_active{};
inline uint32_t rva(Site site) noexcept {
    return epic_active.load(std::memory_order_relaxed) ? site.epic : site.steam;
}

template<class CheckCode,class CheckSlot>
bool verify_epic_regions(CheckCode check_code,CheckSlot check_slot) {
    for(const auto& block:epic_code) {
        if(!block.size || block.rva>=epic_image_size || block.size>epic_image_size-block.rva ||
           !check_code(block)) return false;
    }
    for(const auto& slot:epic_slots) {
        if(slot.location>epic_image_size-sizeof(uint64_t) || slot.method>=epic_image_size ||
           !check_slot(slot)) return false;
    }
    return true;
}

} // namespace detroitvr::stock_layout
