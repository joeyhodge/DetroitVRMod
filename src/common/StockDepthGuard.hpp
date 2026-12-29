#pragma once
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <mutex>
#include <optional>
#include <span>

namespace detroitvr::atlas {
// Nine small patches per eye. A close foreground fleck, crosshair or a
// depth clear must not pull the rig back. Units here are physical metres.
struct DepthGuard {
    using Clock=std::chrono::steady_clock;
    static constexpr unsigned patch=4, patches=18, count=patches*patch*patch;
    struct Source {
        uint64_t cut{},pair{};
        Clock::time_point time{};
        float farBias{},numerator{};
    };
    static std::optional<float> clearance(Source s,std::span<const float> data) noexcept {
        if(data.size()!=count || !std::isfinite(s.farBias) ||
           !std::isfinite(s.numerator) || std::abs(s.numerator)<1e-6f) return {};
        float closest=10;
        for(unsigned eye=0;eye<2;++eye) {
            std::array<float,9> zones{};
            unsigned valid=0;
            for(unsigned i=0;i<9;++i) {
                std::array<float,patch*patch> pixels{};
                unsigned n=0;
                for(unsigned k=0;k<patch*patch;++k) {
                    const float z=data[(eye*9+i)*patch*patch+k];
                    if(!(z>0 && z<1) || z==s.farBias) continue;
                    const float d=s.numerator/(z-s.farBias);
                    if(std::isfinite(d) && d>0) pixels[n++]=std::min(d,10.f);
                }
                if(n<9) continue;
                std::sort(pixels.begin(),pixels.begin()+n);
                zones[valid++]=pixels[n/2];
            }
            if(valid<3) return {};
            std::sort(zones.begin(),zones.begin()+valid);
            closest=std::min(closest,zones[2]);
        }
        return closest;
    }
    std::mutex mutex;
    uint64_t shot{},first{},latest{};
    float radius=.060f;
    Clock::time_point last{};
    void reset(uint64_t cut=0,uint64_t firstPair=0) noexcept {
        std::scoped_lock lock(mutex);
        if(cut && shot==cut) return;
        shot=cut;first=firstPair;latest=0;last={};radius=.060f;
    }
    bool accept(Source s,float metres,Clock::time_point now) noexcept {
        std::scoped_lock lock(mutex);
        if(!shot || s.cut!=shot || s.pair<first || s.pair<=latest || s.time>now || s.time<last ||
           now-s.time>std::chrono::milliseconds(180) || !(metres>0 && std::isfinite(metres))) return false;
        // Close fast, reopen slowly so the corrected viewpoint doesn't pump.
        const float target=std::clamp((metres-.055f)*.35f,0.f,.060f);
        const float dt=latest ? std::clamp(std::chrono::duration<float>(s.time-last).count(),0.f,.1f) : 0.f;
        radius=std::min(target,radius+dt*.07f);
        latest=s.pair;last=s.time;
        return true;
    }
    float limit(Clock::time_point now) noexcept {
        std::scoped_lock lock(mutex);
        if(!latest || now<last) return .060f;
        const float age=std::chrono::duration<float>(now-last).count();
        return std::min(.060f,radius+.07f*std::max(0.f,age-.18f));
    }
};
inline DepthGuard depth_guard;
} // namespace detroitvr::atlas
