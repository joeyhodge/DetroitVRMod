#pragma once
#include "layer/StockAtlasVertex.hpp"

namespace detroitvr::atlas {

// Captured 249422 and 225636: texture alpha and interpolated edge coverage,
// respectively. Lift partially covered strokes at half horizontal resolution
// without changing the style alpha, fade, occlusion test, or texture footprint.
inline std::optional<Variant> marker_coverage_variant(std::span<const uint32_t> src) {
    using U=uint32_t;
    const bool glyph=src.size_bytes()==2288;
    if(!glyph && src.size_bytes()!=2416) return {};
    if(program_hash(src)!=(glyph ? 0xe866e94977cc4a01ull : 0xf81e7b060d6d0539ull) ||
       src[0]!=SpvMagicNumber || !src[3] || src[3]>65536) return {};
    const U one=glyph ? 80 : 21, alpha=glyph ? 17 : 33, mask=glyph ? 28 : 30, out=glyph ? 29 : 34;
    for(size_t i=5;i<src.size();) {
        const U n=src[i]>>16;
        if(!n || n>src.size()-i) return {};
        if(n==5 && (src[i]&65535)==SpvOpFMul && src[i+1]==6 && src[i+2]==out &&
           src[i+3]==alpha && src[i+4]==mask) {
            Variant result{};
            result.light=LightProgram::Marker;
            auto& dst=result.code;
            const U id=src[3];
            dst.reserve(src.size()+15);
            dst.assign(src.begin(),src.begin()+i);
            dst[3]+=3;
            // a + a*(1-a) preserves zero and full coverage.
            dst.insert(dst.end(),{
                (5u<<16)|SpvOpFSub,6,id,one,mask,
                (5u<<16)|SpvOpFMul,6,id+1,mask,id,
                (5u<<16)|SpvOpFAdd,6,id+2,mask,id+1,
                src[i],6,out,alpha,id+2});
            dst.insert(dst.end(),src.begin()+i+n,src.end());
            return result;
        }
        i+=n;
    }
    return {};
}

} // namespace detroitvr::atlas
