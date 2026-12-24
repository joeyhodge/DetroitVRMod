#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>

namespace detroitvr {

// Only for the pinned velocity-reprojection fragment (S_MOTION_INFO b53).
// The shader reads the first matrix and the extent reciprocals at 136/140.
struct PrivateMotionReset {
    static constexpr size_t bytes=144;
    using Constants=std::array<std::byte,bytes>;
    static std::optional<Constants> prepare(uint32_t width,uint32_t height) noexcept {
        if(!width || !height || width>65535 || height>65535) return {};
        Constants out{};
        constexpr std::array<float,16> identity{1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};
        const std::array<float,4> extent{float(width),float(height),1.0f/float(width),1.0f/float(height)};
        std::memcpy(out.data(),identity.data(),sizeof(identity));
        std::memcpy(out.data()+128,extent.data(),sizeof(extent));
        return out;
    }
    static bool reset_pass(std::span<std::byte> pass) noexcept {
        // Current and previous camera matrices must already match. Remove
        // the old frame's clip jitter delta, not current camera jitter.
        if(pass.size()!=4096 || std::memcmp(pass.data(),pass.data()+640,5*64)!=0) return false;
        std::memset(pass.data()+1816,0,2*sizeof(float));
        return true;
    }
};
}
