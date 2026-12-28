#pragma once

#include "common/QuanticGraphicsLayout.hpp"
#include "common/PrivateCameraFamily.hpp"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace detroitvr {

// Inputs read by the pinned MONO builder outside its private records. This is
// a value snapshot, not a module/object lifetime lease or native-call authority.
struct NativeCameraMathEnvironment {
    uint64_t module{}, display{}, device{};
    float display_scale{};
    // Pinned1E4126 compares a QWORD source to zero, not a boolean byte.
    uint64_t reverse_depth_source{};
    std::optional<float> component_far_override;
    stereo::Matrix4 identity{};

    bool operator==(const NativeCameraMathEnvironment&) const = default;
    bool valid() const noexcept {
        constexpr stereo::Matrix4 expected{1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};
        return module>=0x10000 && module<=UINT64_MAX-0x38c1000 && module%0x1000==0 &&
            display>=0x10000 && display<=UINT64_MAX-0x1398 && display%8==0 &&
            std::isfinite(display_scale) && display_scale>0 && identity==expected &&
            (!component_far_override || (std::isfinite(*component_far_override) && *component_far_override>0));
    }
    uint32_t projection_convention() const noexcept {
        return valid() ? (device && reverse_depth_source ? 2u : 1u) : 0u;
    }
};

// No loaders, scans or engine calls. A second DISPLAY pointer read catches a
// replacement during this bounded sample; callers must also compare samples
// before/after the original call. This does not claim to detect an ABA change.
template<class Reader>
std::optional<NativeCameraMathEnvironment> read_native_camera_math_environment(uint64_t base, Reader&& reader) {
    NativeCameraMathEnvironment value;value.module=base;
    const auto read=[&](uint64_t object,uint64_t offset,auto& output) {
        return object && offset<=UINT64_MAX-object && sizeof(output)<=UINT64_MAX-(object+offset) &&
            reader(object+offset,&output,sizeof(output));
    };
    uint8_t far_enabled{};uint64_t display_after{};
    if (base<0x10000 || base>UINT64_MAX-0x38c1000 || base%0x1000 ||
        !read(base,stock_layout::rva(0x2a10158),value.display) || value.display<0x10000 || value.display%8 ||
        !read(value.display,0x20,value.device) || !read(value.display,0x1394,value.display_scale) ||
        !read(base,stock_layout::rva(0x2a17300),value.reverse_depth_source) || !read(base,stock_layout::rva(0x2b1efc0),value.identity) ||
        !read(base,stock_layout::rva(0x2a10161),far_enabled)) return {};
    if (far_enabled) {
        float distance{};
        if (!read(base,stock_layout::rva(0x2a10188),distance)) return {};
        value.component_far_override=distance;
    }
    if (!read(base,stock_layout::rva(0x2a10158),display_after) || display_after!=value.display || !value.valid()) return {};
    return value;
}

} // namespace detroitvr
