#pragma once

#include <array>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <span>

namespace detroitvr {
// Pinned shader 195 passes clip XYZ/W through and computes UV as
// input * b52[0].xy + b52[0].zw + b52[2].xy * b52[1].xy.
struct PrivateDepthFootprint {
    static constexpr size_t buffer_bytes=80;
    static constexpr size_t constants_bytes=96;
    static bool triangle(std::span<const std::byte> bytes) noexcept {
        constexpr std::array<float,18> captured{
            -1,3,0,1,0,2, 3,-1,0,1,2,0, -1,-1,0,1,0,0
        };
        return bytes.size()>=sizeof(captured) && std::memcmp(bytes.data(),captured.data(),sizeof(captured))==0;
    }
    static bool identity_uv(std::span<const std::byte> bytes) noexcept {
        if(bytes.size()!=constants_bytes) return false;
        std::array<float,10> values{};
        std::memcpy(values.data(),bytes.data(),sizeof(values));
        return values[0]==1 && values[1]==1 && values[2]==0 && values[3]==0 &&
            values[4]==0 && values[5]==0 &&
            // Avoid 0 * NaN (tail b52 fields are otherwise not consumed).
            std::isfinite(values[8]) && std::isfinite(values[9]);
    }
};
}
