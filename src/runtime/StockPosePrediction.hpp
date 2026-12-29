#pragma once

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <limits>
#include <ostream>

namespace detroitvr {

// Learn how far the eventual WaitFrame target lands beyond the display
// tick at camera claim. Wall time to EndFrame is NOT a prediction error.
struct StockPosePrediction {
    using Clock=std::chrono::steady_clock;
    struct Target {
        int64_t base{}, advance{};
        int64_t time() const noexcept {return base+advance;}
    };
    std::array<int64_t,12> deltas{};
    size_t cursor{},count{};
    Clock::time_point last{},retry{};
    uint64_t space{},shot{};
    int64_t lead{};

    void reset() noexcept {
        cursor=count=0;last={};space=shot=0;lead=0;
    }
    void reject(Clock::time_point now) noexcept {
        reset();retry=now+std::chrono::seconds(2);
    }
    bool recent(Clock::time_point now) const noexcept {
        return count && now>=last && now-last<std::chrono::milliseconds(100);
    }
    static bool stale(Clock::duration elapsed,int64_t period) noexcept {
        return elapsed>=std::max(std::chrono::nanoseconds(25'000'000),
            std::chrono::nanoseconds(2*std::clamp<int64_t>(period,0,25'000'000)));
    }
    Target target(int64_t base,int64_t period,uint64_t epoch,Clock::time_point now) const noexcept {
        if(!recent(now) || !epoch || epoch!=space || period<4'000'000 || period>25'000'000 ||
           base<=0 || base>std::numeric_limits<int64_t>::max()-lead) return {base};
        return {base,std::min(lead,period/2)};
    }
    void observe(int64_t delta,int64_t period,uint64_t epoch,uint64_t cut,Clock::time_point now) noexcept {
        if(!recent(now) || space!=epoch || shot!=cut) reset();
        if(!epoch || !cut || period<4'000'000 || period>25'000'000 ||
            delta<=0 || delta>100'000'000 || now<retry) {reset();return;}
        last=now;space=epoch;shot=cut;
        deltas[cursor]=delta;
        cursor=(cursor+1)%deltas.size();
        count=std::min(count+1,deltas.size());
        if(count<deltas.size()) return;
        // A hitch cannot increase the lead. Require sustained headroom,
        // ramp up slowly and fall immediately if delivery gets quicker.
        const auto floor=*std::min_element(deltas.begin(),deltas.end());
        lead=std::clamp<int64_t>(floor-2'000'000,0,std::min<int64_t>({lead+500'000,period/2,6'000'000}));
    }
};

struct StockPoseReport {
    struct Distribution {
        std::array<uint16_t,102> ms{};
        unsigned count{};
        void add(int64_t ns) noexcept {
            ++ms[std::clamp<int64_t>(ns/1'000'000,0,101)];++count;
        }
        unsigned percentile(unsigned p) const noexcept {
            unsigned n{};
            for(unsigned i=0;i<ms.size();++i) if((n+=ms[i])*100>=p*count) return i;
            return 0;
        }
    } base,remaining;
    unsigned adjusted{},early{},stale{},retries{},invalid{},samples{},unavailable{};
    int64_t lead_us{},max_angle_mdeg{},max_offset_um{};
    void delivered(StockPosePrediction::Target t,int64_t display) noexcept {
        base.add(display-t.base);
        remaining.add(display-t.time());
        early+=display<t.time();
        adjusted+=t.advance>0;
        lead_us+=t.advance/1000;
    }
    // Same physical eye, reference space and target time. Quaternion signs
    // are interchangeable. Never turn an audit reading into a camera pose.
    template<class Pose> bool compare(const Pose& a,const Pose& b) noexcept {
        const auto& q=a.orientation;
        const auto& r=b.orientation;
        const auto dot=[](auto p,auto v) {
            return double(p.x)*v.x+double(p.y)*v.y+double(p.z)*v.z+double(p.w)*v.w;
        };
        const double norms=dot(q,q)*dot(r,r);
        const auto d=std::abs(dot(q,r));
        const double mm=1000*std::hypot(double(a.position.x)-b.position.x,
            double(a.position.y)-b.position.y,double(a.position.z)-b.position.z);
        if(!(norms>.9 && norms<1.1 && mm<10'000 && std::isfinite(d))) return false;
        ++samples;
        const double angle=std::acos(std::min(1.,d/std::sqrt(norms)))*114591.559026;
        max_angle_mdeg=std::max<int64_t>(max_angle_mdeg,std::llround(angle));
        max_offset_um=std::max<int64_t>(max_offset_um,std::llround(mm*1000));
        return true;
    }
    void print(std::ostream& out) const {
        out<<" poseTargets="<<base.count<<" poseAdvance="<<adjusted<<" poseLeadUs="<<lead_us
           <<" poseBaseP50Ms="<<base.percentile(50)<<" poseBaseP95Ms="<<base.percentile(95)
           <<" poseLagP50Ms="<<remaining.percentile(50)<<" poseLagP95Ms="<<remaining.percentile(95)
           <<" poseEarly="<<early<<" poseStale="<<stale<<" poseRetry="<<retries<<" poseFallback="<<invalid
           <<" poseAudits="<<samples<<" poseAuditMiss="<<unavailable
           <<" poseMaxMdeg="<<max_angle_mdeg<<" poseMaxUm="<<max_offset_um;
    }
};
} // namespace detroitvr
