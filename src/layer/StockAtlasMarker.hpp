#pragma once
#include "layer/StockAtlasVertex.hpp"
#include <bit>

namespace detroitvr::atlas {

// These Scaleform programs multiply finished alpha by 1 or fExtra.z after
// sampling scene depth. At the motel the occluded branch can leave choices
// almost invisible against the player. Only lift positive partial depth
// fades. Authored zero, texture cutouts and animated style alpha stay intact.
inline constexpr float marker_occluded_floor=.72f;
inline std::optional<Variant> marker_coverage_variant(std::span<const uint32_t> src) {
    using U=uint32_t;
    struct Program {
        uint64_t hash;
        U predicate,fadePtr,fade;
        U one{},alpha{},mask{},out{};
    } p{};
    switch(src.size_bytes()) {
    case 2288: p={0xe866e94977cc4a01ull,75,77,84,80,17,28,29};break; // glyph
    case 2416: p={0xf81e7b060d6d0539ull,81,83,89,21,33,30,34};break; // edge
    case 2524: p={0x649a9b0be27771bcull,85,87,93};break; // modulated texture
    case 2216: p={0x14736bc38d30f15cull,73,75,82};break; // texture
    case 2108: p={0xfba67b85f06f4bd8ull,69,71,78};break; // solid
    default:return {};
    }
    if(src[0]!=SpvMagicNumber || !src[3] || src[3]>65536 || program_hash(src)!=p.hash) return {};
    size_t function{},edge{},fade{};
    for(size_t i=5;i<src.size();) {
        const U n=src[i]>>16, op=src[i]&65535;
        if(!n || n>src.size()-i) return {};
        if(op==SpvOpFunction) function=i;
        if(p.mask && n==5 && op==SpvOpFMul && src[i+1]==6 && src[i+2]==p.out &&
           src[i+3]==p.alpha && src[i+4]==p.mask) edge=i;
        if(n==3 && op==SpvOpStore && src[i+1]==p.fadePtr && src[i+2]==p.fade) fade=i;
        i+=n;
    }
    if(!function || fade<=function || (p.mask && !(function<edge && edge<fade))) return {};
    Variant result{};
    result.light=LightProgram::Marker;
    auto& dst=result.code;
    dst.reserve(src.size()+44);
    dst.assign(src.begin(),src.begin()+function);
    const U id=src[3];
    dst[3]+=6+(edge ? 3 : 0);
    dst.insert(dst.end(),{
        (4u<<16)|SpvOpConstant,6,id,0,
        (4u<<16)|SpvOpConstant,6,id+1,std::bit_cast<U>(marker_occluded_floor)});
    size_t pos=function;
    if(edge) {
        // Keep the existing half-width stroke correction: a + a*(1-a).
        dst.insert(dst.end(),src.begin()+pos,src.begin()+edge);
        dst.insert(dst.end(),{
            (5u<<16)|SpvOpFSub,6,id+6,p.one,p.mask,
            (5u<<16)|SpvOpFMul,6,id+7,p.mask,id+6,
            (5u<<16)|SpvOpFAdd,6,id+8,p.mask,id+7,
            src[edge],6,p.out,p.alpha,id+8});
        pos=edge+5;
    }
    dst.insert(dst.end(),src.begin()+pos,src.begin()+fade);
    dst.insert(dst.end(),{
        (5u<<16)|SpvOpFOrdGreaterThan,p.predicate,id+2,p.fade,id,
        (5u<<16)|SpvOpFOrdLessThan,p.predicate,id+3,p.fade,id+1,
        (5u<<16)|SpvOpLogicalAnd,p.predicate,id+4,id+2,id+3,
        (6u<<16)|SpvOpSelect,6,id+5,id+4,id+1,p.fade,
        src[fade],p.fadePtr,id+5});
    dst.insert(dst.end(),src.begin()+fade+3,src.end());
    return result;
}

} // namespace detroitvr::atlas
