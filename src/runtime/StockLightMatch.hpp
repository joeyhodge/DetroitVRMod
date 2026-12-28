#pragma once
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace detroitvr {

// A diagnostic, never an input to color correction. Compare corresponding
// texture, not two screen coordinates which happen to share an index.
struct StockLightMatch {
    unsigned points{},left_brighter{},right_brighter{};
    uint32_t rows{},columns{};
    bool reliable() const noexcept {
        return points>=8 && std::popcount(rows)>=4 && std::popcount(columns)>=2;
    }
    bool split() const noexcept {
        return reliable() && 4*std::max(left_brighter,right_brighter)>=3*points;
    }

    // Only inspect the horizontal scanlines already copied by gpu::Regions.
    // A vertical disparity cannot be resolved by sampling unpopulated rows.
    template<unsigned Lines>
    static StockLightMatch measure(const std::byte* left,const std::byte* right,
                                   unsigned w,unsigned h,unsigned pitch,
                                   const std::array<float,4>& x,const std::array<float,4>& y,
                                   float maxInvW) noexcept {
        static_assert(Lines==32);
        StockLightMatch out{};
        if(!left || !right || w<128 || w>8192 || h<Lines || h>16384 || pitch<w || pitch>16384 ||
           !(maxInvW>0 && std::isfinite(maxInvW)) || !(x[0]>.4f && x[0]<2.5f) ||
           !(std::abs(x[2])<2) || !std::isfinite(x[3]) || x[1]!=0 || y[0]!=0 ||
           !((std::abs(y[1]-1)+std::abs(y[2])+std::abs(y[3])*maxInvW)*h<1.f)) return out;

        constexpr int radius=6,count=2*radius+1;
        const float bias=.5f*(x[2]+1-x[0])*w+.5f*(x[0]-1);
        // Search the signed physical disparity plus two pixels of raster
        // tolerance. Very close or occluded features may have no match.
        constexpr int search=128;
        const float drift=std::clamp(.5f*w*x[3]*maxInvW,-float(search),float(search));
        const int lo=int(std::floor(std::min(0.f,drift)))-2;
        const int hi=int(std::ceil(std::max(0.f,drift)))+2;
        std::array<int,count> dl,dr;
        for(int i=0;i<count;++i) {
            dl[i]=2*(i-radius);
            dr[i]=int(std::round(dl[i]*x[0]));
        }
        using Row=std::array<uint8_t,8192>;
        Row l,r;
        const auto scan=[&](Row& dst,const std::byte* src) {
            for(unsigned i=0;i<w;++i,src+=4) dst[i]=uint8_t((std::to_integer<int>(src[0])+
                2*std::to_integer<int>(src[1])+std::to_integer<int>(src[2]))/4);
        };
        const auto score=[&](int u,int v,int& difference) {
            // Subtract patch means when searching so an actual exposure
            // step doesn't prevent matching. Retain the signed mean for the vote.
            int sum{},sq{};
            for(int i=0;i<count;++i) {
                const int d=l[u+dl[i]]-r[v+dr[i]];
                sum+=d;sq+=d*d;
            }
            difference=sum;
            return count*sq-sum*sum;
        };
        const int margin=dr.back();
        for(unsigned j=3;j<Lines-3;++j) {
            const size_t offset=4ull*((2*j+1)*h/(2*Lines))*pitch;
            scan(l,left+offset);scan(r,right+offset);
            for(int k=0;k<8;++k) {
                int bestEnergy{},u{};
                for(int p=1;p<=3;++p) {
                    const int a=int(w)*(4*k+p)/32;
                    if(a<dl.back() || a+dl.back()>=int(w)) continue;
                    int sum{},sq{};
                    for(auto d:dl) {const int z=l[a+d];sum+=z;sq+=z*z;}
                    const int energy=count*sq-sum*sum;
                    if(energy>bestEnergy) {bestEnergy=energy;u=a;}
                }
                if(bestEnergy<count*count*16) continue;
                const int mid=int(std::round(x[0]*u+bias));
                const int from=std::max(margin,mid+lo),to=std::min(int(w)-margin-1,mid+hi);
                if(from>to) continue;
                int scores[search+5];
                int best=std::numeric_limits<int>::max(),v{},diff{};
                for(int b=from;b<=to;++b) {
                    int d;
                    const int e=scores[b-from]=score(u,b,d);
                    if(e<best) {best=e;v=b;diff=d;}
                }
                if(best>bestEnergy/4 || best>count*count*100) continue;
                bool unique=true;
                for(int b=from;b<=to;++b)
                    if(std::abs(b-v)>2 && scores[b-from]<=best+best/2) {unique=false;break;}
                if(!unique) continue;
                // Reject a silhouette that matches another surface better
                // when searched back from the right eye.
                const int begin=std::max(dl.back(),int(std::floor((v-bias-hi)/x[0])));
                const int end=std::min(int(w)-dl.back()-1,int(std::ceil((v-bias-lo)/x[0])));
                for(int a=begin;a<=end;++a) {
                    int unused;
                    if(std::abs(a-u)>2 && score(a,v,unused)<=best+best/2) {unique=false;break;}
                }
                if(!unique) continue;
                out.rows|=1u<<j;out.columns|=1u<<k;
                ++out.points;
                out.left_brighter+=diff>=8*count;
                out.right_brighter+=diff<=-8*count;
            }
        }
        return out;
    }
};

} // namespace detroitvr
