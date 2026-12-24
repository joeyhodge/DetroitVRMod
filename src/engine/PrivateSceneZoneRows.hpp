#pragma once

#include <cstdint>

namespace detroitvr::PrivateSceneZoneRows {
inline constexpr uint32_t count=32, row_bytes=48, object_zone_offset=272, unknown=255;

// This inventory covers a command's own reachable rows. Vulkan subgroup
// broadcast can span commands; the inventory is not a reservation of 255.
constexpr bool add(uint32_t& rows,uint32_t indices,uint32_t instances,uint32_t first,uint32_t draw) noexcept {
    if(!indices || !instances) return true;
    const auto start=uint64_t(first)+draw;
    if(start>=count || instances>count-start) return false;
    const uint64_t mask=(uint64_t{1}<<instances)-1;
    rows|=static_cast<uint32_t>(mask<<start);
    return true;
}
}
