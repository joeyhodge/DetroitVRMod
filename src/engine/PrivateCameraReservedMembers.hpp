#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace detroitvr::PrivateCameraReservedMembers {
inline constexpr uint32_t temporal=0x80000000u;
inline constexpr uint32_t motion=0x80000001u;
inline constexpr uint32_t hbao=0x80000002u;
inline constexpr uint32_t ssr_filter=0x80000003u;
inline constexpr uint32_t ssr_ray=0x80000004u;
inline constexpr uint32_t packed_direct=0x80000005u;
inline constexpr uint32_t packed_generated=0x80000006u;
// One primary per applied family; each pinned cluster pass gets its own compute fence.
inline constexpr uint32_t cluster_first=0x80000007u;
static_assert(cluster_first>packed_generated && cluster_first+5u>cluster_first);
static_assert([] {
    constexpr std::array ids{temporal,motion,hbao,ssr_filter,ssr_ray,packed_direct,packed_generated};
    for(std::size_t i{};i<ids.size();++i)
        for(std::size_t j{};j<i;++j) if(ids[i]==ids[j]) return false;
    return true;
}());
}
