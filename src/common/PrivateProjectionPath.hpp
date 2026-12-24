#pragma once

#include <cstdint>

namespace detroitvr {

// Diagnostic provenance copied from the selected submitted graph. An operation
// is the flattened execution ordinal inside one particular queue submission.
struct PrivateProjectionPath {
    struct Point {
        uint64_t queue{}, submit{}, execution{};
        bool present() const noexcept { return queue && submit && execution; }
    };
    Point coarse_probe, fine_probe, reflection_draw, ssr_ray;
    uint64_t reflection_store{};
    bool complete() const noexcept {
        return reflection_store && coarse_probe.present() && fine_probe.present() &&
            reflection_draw.present() && ssr_ray.present();
    }
};

} // namespace detroitvr
