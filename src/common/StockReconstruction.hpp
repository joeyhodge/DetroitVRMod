#pragma once

#include <vulkan/vulkan.h>
#include <array>
#include <cmath>
#include <memory>
#include <atomic>
#include <mutex>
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
    std::array<float,4> sample_uv{};
    std::array<Matrix,2> sibling{};
    bool make(const Camera& now,const Camera& old,bool stereo=false) noexcept {
        if(now.y_sign!=old.y_sign || !now.valid() || !old.valid()) return false;
        sample_uv={.5f*now.jitter[0],.5f*now.y_sign*now.jitter[1],
                   .5f*old.jitter[0],.5f*old.y_sign*old.jitter[1]};
        for(int e=0;e<2;e++) for(int c=0;c<4;c++) for(int r=0;r<4;r++) {
            double v=0;
            for(int k=0;k<4;k++) v+=double(old.world_to_clip[e][4*k+r])*now.clip_to_world[e][4*c+k];
            if(!std::isfinite(v) || std::abs(v)>1.e5) return false;
            previous[e][4*c+r]=float(v)*(c==1 ? now.y_sign:1)*(r==1 ? old.y_sign:1);
            if(stereo) {
                v=0;
                for(int k=0;k<4;k++) v+=double(now.world_to_clip[1-e][4*k+r])*now.clip_to_world[e][4*c+k];
                if(!std::isfinite(v) || std::abs(v)>1.e5) return false;
                sibling[e][4*c+r]=float(v)*(c==1 ? now.y_sign:1)*(r==1 ? now.y_sign:1);
            }
        }
        return true;
    }
};
static_assert(sizeof(Transform)==272 && offsetof(Transform,sibling)==144);

// A plane is immutable while a recording, frame, or present copy pins it.
// Vulkan resources are owned and freed only by the game device's pool.
struct Plane {
    VkBuffer buffer{};
    VkDeviceSize bytes{};
};
using Pin=std::shared_ptr<const Plane>;
constexpr size_t plane_count=8;
constexpr VkDeviceSize maximum_plane=3072ull*1728*4;
constexpr VkDeviceSize ultra_plane=3200ull*1800*4;
// Keep the existing cap for every other route. A byte count alone cannot
// distinguish Ultra+ from a differently shaped offscreen target.
constexpr bool guide_size(VkDeviceSize bytes,VkExtent2D trial={}) noexcept {
    return (bytes && bytes<=maximum_plane) ||
        (bytes==ultra_plane && trial.width==3200 && trial.height==1800);
}

// The producer command is ONE_TIME_SUBMIT. A reset can retire it, but
// Detroit may also leave that recording untouched across a camera cut.
// A subsequent *game queue* copy fence proves all preceding writes on
// that queue finished. The frame and every GPU reader own separate Pins.
struct Writer {
    explicit Writer(Pin p) noexcept:plane(std::move(p)) {}
    std::atomic<Pin> plane;
    uintptr_t queue{};
};
using Producer=std::shared_ptr<Writer>;
struct FenceBatch {
    std::array<std::weak_ptr<Writer>,plane_count> writers;
    void complete() noexcept {
        for(auto& item:writers) {
            if(auto writer=item.lock()) writer->plane.store({});
            item.reset();
        }
    }
};
struct Producers {
    std::mutex lock;
    std::array<std::weak_ptr<Writer>,plane_count> writers;
    // Called only after a successful queue submit, never on recording.
    void submitted(const Producer& writer,uintptr_t queue) noexcept {
        if(!writer || !queue) return;
        std::scoped_lock guard(lock);
        if(writer->queue) return;
        writer->queue=queue;
        for(auto& item:writers) {
            if(auto old=item.lock();old && old->plane.load()) continue;
            item=writer;
            return;
        }
        // If full, the command reset remains the conservative release.
    }
    FenceBatch before_submit(uintptr_t queue) noexcept {
        FenceBatch batch;
        std::scoped_lock guard(lock);
        size_t index=0;
        for(auto& item:writers) {
            if(auto old=item.lock();old && old->queue==queue && old->plane.load())
                batch.writers[index++]=old;
        }
        return batch;
    }
};
inline Producers producers;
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
