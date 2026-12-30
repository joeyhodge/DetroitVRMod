#pragma once

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <optional>
#include <sstream>

namespace detroitvr {

// Keep the submit and upload tail clear before sampling a successor.
inline std::chrono::microseconds native_lead_window(std::chrono::steady_clock::time_point now,
    std::chrono::steady_clock::time_point sampled,std::chrono::steady_clock::time_point expiry,
    std::chrono::steady_clock::time_point successor,std::chrono::steady_clock::duration guard,
    bool lateQueue=false) noexcept {
    using namespace std::chrono;
    if(guard<0us) return {};
    const auto slack=duration_cast<microseconds>(std::min(expiry-guard-16ms,successor-8ms)-now);
    const auto lead=duration_cast<microseconds>(now-sampled-(lateQueue ? 28ms:38ms));
    const auto budget=std::min({lead,slack,lateQueue ? 12'000us:5'000us});
    return budget>=2ms ? budget : 0us;
}

// One immutable overlay update per reporting interval, never per draw.
struct StockPerformance {
    uint32_t pairs_x10{}, queue_p95_ms{}, gap_ms{}, missed{}, upload_us{};
    bool active{};
    std::array<uint16_t,36> history{},gap_history{};
    uint32_t local_mib{},budget_mib{},tick_us{};
    void append(const StockPerformance& previous) noexcept {
        if(!active) return;
        std::copy(previous.history.begin()+1,previous.history.end(),history.begin());
        history.back()=uint16_t(std::min(pairs_x10,65535u));
        std::copy(previous.gap_history.begin()+1,previous.gap_history.end(),gap_history.begin());
        gap_history.back()=uint16_t(std::min(gap_ms,65535u));
    }
    bool operator==(const StockPerformance&) const = default;
};

// Values are microseconds since the common pose sample, not time spent
// waiting on one queue. Zero denotes an unobserved boundary.
struct StockPairTiming {
    using Clock = std::chrono::steady_clock;
    uint64_t schedule{}, left{}, right{}, camera{}, cut{}, pose{};
    int64_t sample{}, finish{};
    char outcome{};
    std::array<int64_t,2> claim{}, queue{}, fence{}, stage{};
    std::array<int64_t,4> progress{};
    int64_t wait{}, waited{}, begun{}, prepared{};

    static int64_t stamp(Clock::time_point t) noexcept {
        return std::chrono::duration_cast<std::chrono::microseconds>(t.time_since_epoch()).count();
    }
};

// Preserve the lead-in AND the recovery even across two-second reports.
// Only the XR worker formats a snapshot, after relinquishing both locks.
class StockBurst {
public:
    using Row = StockPairTiming;
    static constexpr size_t before=8, after=16;
    struct Snapshot {
        std::array<Row,before+1+after> rows;
        size_t count{},trigger{};
        std::string line() const {
            std::ostringstream out;
            out<<"Stock delivery burst v=1 trigger="<<rows[trigger].schedule<<" rows=";
            for(size_t i=0;i<count;++i) {
                const auto& r=rows[i];
                out<<r.schedule<<','<<r.outcome<<','<<r.sample<<','<<r.left<<','<<r.right<<','
                   <<r.camera<<','<<r.cut<<','<<r.pose;
                for(const auto& a:{r.claim,r.queue,r.fence,r.stage})
                    out<<','<<a[0]<<','<<a[1];
                for(auto us:r.progress) out<<','<<us;
                out<<','<<r.wait<<','<<r.waited<<','<<r.begun<<','<<r.prepared<<','<<r.finish<<';';
            }
            return out.str();
        }
    };

    void record(const Row& r) noexcept {
        // An expiry/guard may be followed by cancellation of the ahead
        // schedule and an empty close of the original. Keep the first reason.
        if(!r.schedule || r.finish<=0 || r.schedule==previous[0] || r.schedule==previous[1]) return;
        previous={r.schedule,previous[0]};
        const auto end=r.sample+r.finish;
        const bool slow=r.outcome!='T' || (timely && end-timely>100000);
        // A normal cut can use up the incident quota just before a
        // sustained stall. Keep at most one extra severe gap per cooldown.
        const bool stalled=timely && end-timely>=200000;
        if(r.outcome=='T') timely=end;
        if(!capture.count && slow && (end>=next || (stalled && end>=next_stall))) {
            const auto n=std::min(cursor,before);
            for(size_t i=0;i<n;++i) capture.rows[i]=history[(cursor-n+i)%before];
            capture.trigger=capture.count=n;
            capture.rows[capture.count++]=r;
            next=end+4'000'000;
            if(stalled) next_stall=next;
        } else if(capture.count && !ready()) {
            capture.rows[capture.count++]=r;
        }
        history[cursor++%before]=r;
    }
    void boundary() noexcept {
        cursor=0;
        timely=0;
        sealed=capture.count!=0;
    }
    void drain(std::optional<Snapshot>& out, int64_t now) noexcept {
        if(!capture.count || (!ready() && now-capture.rows[capture.trigger].sample<2'000'000)) return;
        out.emplace(capture);
        capture.count=capture.trigger=0;
        sealed=false;
    }
private:
    bool ready() const noexcept {return sealed || capture.count>capture.trigger+after;}
    Snapshot capture{};
    std::array<Row,before> history{};
    size_t cursor{};
    std::array<uint64_t,2> previous{};
    int64_t timely{},next{},next_stall{};
    bool sealed{};
};

// On the Run needed 27 ms to prepare the first projection after loading.
// Only before first use, and only with a recently displayed panel, let a
// fresher pair take its place before committing to Wait/Begin/End. A slow
// machine must still be able to start: never rearm on another panel or cut.
struct StockFirstProjection {
    using Clock=std::chrono::steady_clock;
    Clock::time_point panel{};
    unsigned deferred{};
    bool uploaded{};

    bool defer(Clock::time_point now, Clock::time_point expiry) noexcept {
        using namespace std::chrono;
        if(uploaded || deferred>=2 || panel==Clock::time_point{} || now<panel || now-panel>250ms)
            return false;
        const auto margin=deferred==0 ? 32ms : 22ms;
        if(expiry-now>=margin) return false;
        ++deferred;
        return true;
    }
};

// Only accessed under XR frame admission. Keep the last pair transitions
// in memory. Emit a bounded snapshot with the existing interval report.
class StockDeliveryMonitor {
    using Clock=std::chrono::steady_clock;
    struct Record {
        uint64_t id{};
        char stage{};
        uint32_t claim{}, queue{}, finish{};
    };
    std::array<Record,16> history{};
    std::array<Record,16> incident{};
    size_t incident_end{};
    size_t cursor{};
    uint64_t previous{};
    Clock::time_point alert{},last_miss{};
    unsigned misses{},clean{};
    int64_t tail_us{};
    unsigned samples{};
    unsigned lateQueues{};
    Clock::time_point lastLateQueue{};
public:
    static uint32_t ms(int64_t us) noexcept {
        return uint32_t(std::clamp<int64_t>(us,0,86'400'000'000LL)/1000);
    }
    void record(uint64_t id,char stage,int64_t claim,int64_t queue,int64_t finish,
                Clock::time_point now) noexcept {
        if(!id || id==previous) return;
        previous=id;
        // A copy queued in the last 20 ms of our 100 ms pose lifetime can
        // miss even with a fast resolve. Do not blame a transfer that queued
        // early and spent its deadline waiting on the GPU or compositor.
        if((stage=='X' || stage=='G') && queue>=80'000 && queue<=finish+1000) {
            lateQueues=now>=lastLateQueue && now-lastLateQueue<std::chrono::milliseconds(300) ?
                std::min(lateQueues+1,8u):1;
            lastLateQueue=now;
        }
        history[cursor++%history.size()]={id,stage,ms(claim),ms(queue),ms(finish)};
        if(stage=='T') {
            if(++clean>=8) misses=lateQueues=0;
        } else {
            if(!incident_end) {
                incident=history;
                incident_end=cursor;
            }
            clean=0;
            misses=now>=last_miss && now-last_miss<=std::chrono::milliseconds(300) ?
                std::min(misses+1,8u) : 1;
            last_miss=now;
        }
    }
    bool pressure(Clock::time_point now) const noexcept {
        return misses>=2 && now>=last_miss && now-last_miss<std::chrono::milliseconds(500);
    }
    bool late_queue(Clock::time_point now) const noexcept {
        return lateQueues>=2 && now>=lastLateQueue && now-lastLateQueue<std::chrono::milliseconds(400);
    }
    // Estimate when this GPU tends to finish the copy that closes a pair.
    // This only shifts the worker's first short fence wait, never the age limit.
    void observe_fence(int64_t us) noexcept {
        if(us<250 || us>24000) return;
        tail_us=samples ? (7*tail_us+us)/8 : us;
        samples=std::min(samples+1,16u);
    }
    bool fence_calibrated() const noexcept { return samples>=8; }
    std::chrono::microseconds assist_start(Clock::time_point now) const noexcept {
        if(!fence_calibrated()) return std::chrono::microseconds(5000);
        const auto early=pressure(now) ? 2100 : 1400;
        return std::chrono::microseconds(std::clamp<int64_t>(tail_us-early,1500,8000));
    }
    // A single GPU copy can take well over 8 ms. Spending both 1 ms
    // waits at 8 and 9 ms leaves no fence wake at the actual tail. Keep
    // polling/servicing work normally until we are within one scan of it.
    std::chrono::microseconds single_assist(Clock::time_point now,Clock::duration slack) const noexcept {
        using namespace std::chrono;
        if(!fence_calibrated() || slack<=24ms || pressure(now) || late_queue(now))
            return assist_start(now);
        return microseconds(std::clamp<int64_t>(tail_us-750,1500,18000));
    }
    // If the oldest of two outstanding Native frames is nearly done,
    // let the worker release it before we predict the third view. Don't
    // spend a frame interval waiting, and don't pace fast/unknown lanes.
    std::chrono::microseconds tail_window(Clock::time_point now, Clock::time_point sampled,
        int64_t queue_us,Clock::time_point expiry) const noexcept {
        using namespace std::chrono;
        if(!fence_calibrated() || queue_us<32'000 || queue_us>75'000 || tail_us<2500 ||
           now<sampled || expiry-now<20ms) return {};
        const auto elapsed=duration_cast<microseconds>(now-sampled).count()-queue_us;
        if(elapsed<0 || elapsed<tail_us-2300 || elapsed>tail_us+1200) return {};
        return microseconds(std::clamp<int64_t>(tail_us-elapsed+500,600,2000));
    }
    void report(std::ostringstream& out,Clock::time_point now,int64_t gap,uint64_t failed) {
        out<<" assistStartUs="<<assist_start(now).count()<<" pressure="<<pressure(now)
           <<" lateQueuePressure="<<late_queue(now);
        const auto end=incident_end ? incident_end : cursor;
        const auto& records=incident_end ? incident : history;
        incident_end=0;
        if(!cursor || (gap<=100000 && !failed) ||
           (alert!=Clock::time_point{} && now-alert<std::chrono::seconds(4))) return;
        alert=now;
        out<<" pairTrail=";
        for(size_t i=0;i<history.size();++i) {
            const auto& r=records[(end+i)%history.size()];
            if(r.id) out<<r.id<<r.stage<<':'<<r.claim<<':'<<r.queue<<':'<<r.finish<<';';
        }
    }
};
} // namespace detroitvr
