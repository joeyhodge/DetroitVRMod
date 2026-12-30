#pragma once
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <mutex>
#include <optional>
#include <span>

namespace detroitvr::atlas {
// Nine interior patches and two edge rows per eye. A foreground fleck or a
// depth clear must not pull the rig back. Units here are physical metres.
struct DepthGuard {
    using Clock=std::chrono::steady_clock;
    static constexpr unsigned patch=4, perEye=15, patches=2*perEye, count=patches*patch*patch;
    static constexpr std::array<unsigned,5> eighths{2,4,6,1,7};
    struct Vertical {
        float y{},dx{},dy{},z{},nearZ{};
        static Vertical from(const std::array<float,16>& p,const std::array<float,16>& inv,
                             float scale,float inverseNear) noexcept {
            if(!(inverseNear>0 && scale>0 && std::abs(p[0])>.01f && std::abs(p[5])>.01f &&
                 std::abs(std::abs(p[11])-1.f)<.0001f)) return {};
            const float x=inv[1]/p[0],v=inv[5]/p[5];
            return {inv[13]/scale,x,v,(inv[9]-x*p[8]-v*p[9])/p[11],1.f/(scale*inverseNear)};
        }
    };
    struct Source {
        uint64_t cut{},pair{};
        Clock::time_point time{};
        float farBias{},numerator{};
        std::array<Vertical,2> vertical{};
        unsigned stride=1;
    };
    // Infer a horizontal surface only from two distinct downward rows in
    // BOTH eyes. Near-corner clearance is computed for the worse lens.
    // Keep world heights, not incremental offsets (no feedback ratchet).
    struct Floor { float surface{},minimum{}; };
    static std::optional<Floor> floor(const Source& s,std::span<const float> data,int sign) noexcept {
        if((sign!=1 && sign!=-1) || data.size()!=count) return {};
        float low=1e6f,high=-1e6f,bottom=1e6f;
        const float mid=(s.vertical[0].y+s.vertical[1].y)*.5f;
        for(unsigned eye=0;eye<2;++eye) {
            const auto& v=s.vertical[eye];
            if(!(v.nearZ>=.002f && v.nearZ<=.20f && std::isfinite(v.dx) && std::isfinite(v.z) &&
                 std::abs(v.dy)>.25f && std::abs(v.y-mid)<.06f)) return {};
            bottom=std::min(bottom,v.y-mid+v.nearZ*(v.z-std::abs(v.dx)-std::abs(v.dy)));
            const bool top=sign*v.dy>0;
            for(unsigned row:{top ? 0u:2u,top ? 3u:4u}) {
                const float y=sign*(float(eighths[row])*.25f-1.f);
                unsigned support{};
                for(unsigned col=0;col<3;++col) {
                    const float slope=v.dx*(float(col)-1.f)*.5f+v.dy*y+v.z;
                    if(!(slope<-.15f)) continue;
                    const unsigned i=(eye*perEye+row*3+col)*patch*patch;
                    std::array<float,patch*patch> samples{};
                    unsigned n{};
                    for(unsigned k=0;k<patch*patch;++k) {
                        const float z=data[i+k];
                        if(!(z>0 && z<1) || z==s.farBias) continue;
                        const float d=s.numerator/(z-s.farBias);
                        if(d>=v.nearZ && d<.75f) samples[n++]=v.y+slope*d;
                    }
                    if(n<13) continue;
                    std::sort(samples.begin(),samples.begin()+n);
                    if(samples[n-4]-samples[3]>.006f) continue;
                    low=std::min(low,samples[n/2]);high=std::max(high,samples[n/2]);
                    ++support;
                }
                if(support<2 || high-low>.006f) return {};
            }
        }
        if(!(mid>high && mid-low<.35f && bottom<0)) return {};
        const float plane=(low+high)*.5f;
        return Floor{plane,plane-bottom+.010f};
    }
    static std::optional<float> clearance(Source s,std::span<const float> data) noexcept {
        if(data.size()!=count || !std::isfinite(s.farBias) ||
           !std::isfinite(s.numerator) || std::abs(s.numerator)<1e-6f) return {};
        float closest=10;
        std::array<float,2> center{};
        for(unsigned eye=0;eye<2;++eye) {
            std::array<float,9> zones{};
            unsigned valid=0;
            for(unsigned i=0;i<9;++i) {
                std::array<float,patch*patch> pixels{};
                unsigned n=0;
                for(unsigned k=0;k<patch*patch;++k) {
                    const float z=data[(eye*perEye+i)*patch*patch+k];
                    if(!(z>0 && z<1) || z==s.farBias) continue;
                    const float d=s.numerator/(z-s.farBias);
                    if(std::isfinite(d) && d>0) pixels[n++]=std::min(d,10.f);
                }
                if(n<9) continue;
                std::sort(pixels.begin(),pixels.begin()+n);
                zones[valid++]=pixels[n/2];
                if(i==4 && n>=13 && pixels[3]>.85f*pixels[n-4])
                    center[eye]=pixels[n/2];
            }
            if(valid<3) return {};
            std::sort(zones.begin(),zones.begin()+valid);
            closest=std::min(closest,zones[2]);
        }
        // A narrow foreground post can cover only the central patch. Don't
        // ignore it when both eyes independently see a coherent near surface.
        const auto fartherCenter=std::max(center[0],center[1]);
        if(fartherCenter>0 && fartherCenter<.25f &&
           std::min(center[0],center[1])>=.8f*fartherCenter)
            closest=std::min(closest,fartherCenter);
        return closest;
    }
    std::mutex mutex;
    std::atomic_uint floorSamples{},floorConfirmed{},floorLifts{};
    uint64_t shot{},first{},latest{};
    float radius=.060f,previous{};
    Clock::time_point last{};
    std::optional<Floor> candidate,confirmed;
    Clock::time_point confirmation{};
    void reset(uint64_t cut=0,uint64_t firstPair=0) noexcept {
        std::scoped_lock lock(mutex);
        if(cut && shot==cut) return;
        shot=cut;first=firstPair;latest=0;last={};radius=.060f;previous=0;
        candidate.reset();confirmed.reset();confirmation={};
    }
    bool accept(const Source& s,float metres,Clock::time_point now,std::optional<Floor> observed={}) noexcept {
        std::scoped_lock lock(mutex);
        if(!shot || s.cut!=shot || s.pair<first || s.pair<=latest || s.time>now || s.time<last ||
           now-s.time>std::chrono::milliseconds(180) || !(metres>0 && std::isfinite(metres))) return false;
        // Close fast, reopen slowly so the corrected viewpoint doesn't pump.
        const float dt=latest ? std::clamp(std::chrono::duration<float>(s.time-last).count(),0.f,.1f) : 0.f;
        // Account for travel since the source draw, not elapsed time since
        // the last readback. Never extrapolate away from a surface or across
        // a jump, skipped pair, slow frame or camera cut.
        float approach{};
        const bool adjacent=latest && (s.stride==1 || s.stride==3) && s.pair-latest==s.stride;
        if(dt>=.005f && dt<=.060f && adjacent && previous>metres &&
           previous-metres<=2.f*dt) {
            const auto age=std::min(.060f,std::chrono::duration<float>(now-s.time).count());
            approach=std::min(.030f,age*(previous-metres)/dt);
        }
        if(observed) ++floorSamples;
        if(adjacent && s.time-last<=std::chrono::milliseconds(140) && observed && candidate &&
           std::abs(candidate->surface-observed->surface)<.006f) {
            ++floorConfirmed;
            confirmed=observed;
            confirmation=s.time;
        }
        candidate=observed;
        previous=metres;
        const float margin=std::clamp(s.vertical[0].nearZ+.012f,.055f,.20f);
        const float target=std::clamp((metres-approach-margin)*.35f,0.f,.060f);
        radius=std::min(target,radius+dt*.07f);
        latest=s.pair;last=s.time;
        return true;
    }
    std::optional<float> minimum(uint64_t cut,uint64_t pair,Clock::time_point now) noexcept {
        std::scoped_lock lock(mutex);
        if(!confirmed || !shot || shot!=cut || pair<=latest || now<confirmation ||
           now-confirmation>std::chrono::milliseconds(180)) return {};
        return confirmed->minimum;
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
