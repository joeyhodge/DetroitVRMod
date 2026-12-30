#pragma once

#include <vulkan/vulkan.h>
#include <array>
#include <cmath>
#include <memory>
#include <cstdint>

namespace detroitvr::reconstruction {
using Matrix=std::array<float,16>;
struct Camera {
    std::array<Matrix,2> world_to_clip{},clip_to_world{};
    // The live projection includes the engine sample offset. Do not add
    // another jitter after culling or use a later xrLocateViews result.
    std::array<float,2> jitter{};
    int y_sign{};
    bool valid() const noexcept {
        if(y_sign!=1 && y_sign!=-1) return false;
        for(float j:jitter) if(!std::isfinite(j) || std::abs(j)>.02f) return false;
        for(int e=0;e<2;e++) for(int c=0;c<4;c++) for(int r=0;r<4;r++) {
            double v=0;
            for(int k=0;k<4;k++) v+=double(world_to_clip[e][4*k+r])*clip_to_world[e][4*c+k];
            if(!std::isfinite(v) || std::abs(v-(r==c))>.025) return false;
        }
        return true;
    }
};
struct alignas(16) Transform {
    std::array<Matrix,2> previous{};
    bool make(const Camera& now,const Camera& old) noexcept {
        if(now.y_sign!=old.y_sign || !now.valid() || !old.valid()) return false;
        for(int e=0;e<2;e++) for(int c=0;c<4;c++) for(int r=0;r<4;r++) {
            double v=0;
            for(int k=0;k<4;k++) v+=double(old.world_to_clip[e][4*k+r])*now.clip_to_world[e][4*c+k];
            if(!std::isfinite(v) || std::abs(v)>1.e5) return false;
            previous[e][4*c+r]=float(v)*(c==1 ? now.y_sign:1)*(r==1 ? old.y_sign:1);
        }
        return true;
    }
};
static_assert(sizeof(Transform)==128);

// A plane is immutable while a recording, frame, or present copy pins it.
// Vulkan resources are owned and freed only by the game device's pool.
struct Plane {
    VkBuffer buffer{};
    VkDeviceSize bytes{};
};
using Pin=std::shared_ptr<const Plane>;
struct Inputs {
    Pin depth,velocity;
    Camera camera;
    bool matches(VkDeviceSize bytes) const noexcept {
        return depth && depth->buffer && depth->bytes==bytes &&
            (!velocity || (velocity->buffer && velocity->bytes==bytes && velocity->buffer!=depth->buffer)) &&
            camera.valid();
    }
};
} // namespace detroitvr::reconstruction
