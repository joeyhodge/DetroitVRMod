#pragma once
#include "runtime/StockLightMatch.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace detroitvr {

// Reuse the 4 KiB already sampled from each pinned readback. A stable
// screen-space grid permits L-to-L / R-to-R checks, not a parallax test.
struct StockEyeContinuity {
    static constexpr unsigned side=32;
    using Grid=std::array<std::byte,side*side*4>;
    using Tiles=std::array<int,64>;
    using Views=std::array<Tiles,2>;
    struct Lighting {
        bool multiple{}, distinct{}, unknown{}, clipped{}, unverified{};
        bool projected{};
        StockLightMatch match{};
    };
    struct Stats {
        unsigned triples{},left{},right{},both{},crop_changes{},max_delta{};
        unsigned oscillating_left{},oscillating_right{},oscillating_both{},exposure_split{};
        unsigned multiple_ibl{}, distinct_ibl{}, unknown_ibl{}, clipped_ibl{}, unverified_ibl{};
        unsigned split_multiple_ibl{}, split_clipped_ibl{};
        unsigned reprojected_ibl{},matched_checks{},matched_points{},matched_exposure{},unmatched_splits{};
    };
    struct Frame {
        uint64_t cut{},tick{};
        uint32_t width{},height{},crop_w{},crop_h{};
        int32_t x{},y{};
        uint32_t tick_stride{2};
        Lighting lighting{};
    };
    Frame last{};
    Views prior{},middle{};
    std::array<uint64_t,2> up{},down{};
    bool primed{};

    static void sample(Grid& grid,const std::byte* pixels,uint32_t w,uint32_t h,uint32_t pitch=0) noexcept {
        for(unsigned j=0;j<side;++j) {
            const size_t row=size_t((2*j+1)*h/(2*side))*(pitch ? pitch : w);
            for(unsigned i=0;i<side;++i) {
                const size_t col=(2*i+1)*w/(2*side);
                std::memcpy(grid.data()+4*(side*j+i),pixels+4*(row+col),4);
            }
        }
    }
    // Signed B - R from the existing pre-overlay grid, not a scene classifier.
    static int blue_bias(const Grid& grid,bool bgra) noexcept {
        int total{};
        for(size_t i=0;i<grid.size();i+=4)
            total+=std::to_integer<int>(grid[i])-std::to_integer<int>(grid[i+2]);
        return (bgra ? total : -total)/int(side*side);
    }
    static Tiles measure(const Grid& grid) noexcept {
        Tiles result{};
        for(unsigned j=0;j<side;++j) for(unsigned i=0;i<side;++i) {
            auto* p=grid.data()+4*(side*j+i);
            result[(j/4)*8+i/4]+=std::to_integer<int>(p[0])+2*std::to_integer<int>(p[1])+std::to_integer<int>(p[2]);
        }
        for(auto& t:result) t/=64;
        return result;
    }
    static bool broad_difference(const Views& next) noexcept {
        // Disparity moves objects between tiles. Flag only a broad signed
        // difference, not absolute pixel differences at silhouettes.
        unsigned brighter_left{},brighter_right{};
        for(unsigned j=1;j<7;++j) for(unsigned i=1;i<7;++i) {
            const auto k=j*8+i;
            const int diff=next[0][k]-next[1][k];
            brighter_left+=diff>=8;
            brighter_right+=diff<=-8;
        }
        return brighter_left>=27 || brighter_right>=27;
    }
    void observe(Frame now,const Grid& left,const Grid& right,Stats& stats) noexcept {
        const bool adjacent=now.cut && last.cut==now.cut && last.tick && now.tick>last.tick &&
            now.tick_stride==last.tick_stride && now.tick-last.tick==now.tick_stride &&
            now.width==last.width && now.height==last.height;
        const bool crop=last.x==now.x && last.y==now.y && last.crop_w==now.crop_w && last.crop_h==now.crop_h;
        if(adjacent && !crop) ++stats.crop_changes;
        const Views next{measure(left),measure(right)};
        const bool split=broad_difference(next);
        stats.exposure_split+=split;
        // Join the pre-overlay samples to this accepted camera's ticket,
        // not to an occasional atlas log line from a nearby frame.
        const auto& light=now.lighting;
        stats.multiple_ibl+=light.multiple;
        stats.distinct_ibl+=light.distinct;
        stats.unknown_ibl+=light.unknown;
        stats.clipped_ibl+=light.clipped;
        stats.unverified_ibl+=light.unverified;
        stats.split_multiple_ibl+=split && light.multiple;
        stats.split_clipped_ibl+=split && light.clipped;
        stats.reprojected_ibl+=light.projected;
        stats.matched_checks+=light.match.reliable();
        stats.matched_points+=light.match.points;
        stats.matched_exposure+=light.match.split();
        stats.unmatched_splits+=split && !light.match.reliable();
        std::array<uint64_t,2> now_up{},now_down{};
        if(adjacent && crop && primed) {
            ++stats.triples;
            bool hit[2]{};
            // Exclude the outer frame (letterbox, prompts). Count only a
            // step that immediately returns to its previous brightness.
            for(unsigned e=0;e<2;++e) for(unsigned j=1;j<7;++j) for(unsigned i=1;i<7;++i) {
                const auto k=j*8+i;
                const int delta=middle[e][k]-prior[e][k];
                const int residual=next[e][k]-prior[e][k];
                if(residual < -8 || residual > 8) continue;
                const unsigned magnitude=delta<0 ? -delta : delta;
                if(magnitude>stats.max_delta) stats.max_delta=magnitude;
                hit[e]|=magnitude>=40;
                // A-B-A-B in the same tile over four adjacent pairs can
                // be distracting well below the single-flash threshold.
                if(residual>=-4 && residual<=4 && magnitude>=12)
                    (delta>0 ? now_up : now_down)[e]|=uint64_t{1}<<k;
            }
            if(hit[0] && hit[1]) ++stats.both;
            else if(hit[0]) ++stats.left;
            else if(hit[1]) ++stats.right;
            const auto alternates=[&](unsigned e) {return (now_up[e]&down[e]) || (now_down[e]&up[e]);};
            if(alternates(0) && alternates(1)) ++stats.oscillating_both;
            else if(alternates(0)) ++stats.oscillating_left;
            else if(alternates(1)) ++stats.oscillating_right;
        }
        up=now_up;down=now_down;
        primed=adjacent && crop;
        last=now;
        prior=middle;
        middle=next;
    }
};
} // namespace detroitvr
