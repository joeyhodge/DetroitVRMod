#pragma once

#include "layer/StockAtlasVertex.hpp"

namespace detroitvr::atlas {

// Walking 1716/1717: the shader uses CsFrag for both scene texture reads
// and inverse projection. Keep all reads in atlas space, including depth,
// normals, scene zone and GI. Only the projection operand becomes eye-local.
// The IDs below belong to the pinned binaries, never to a similar program.
inline std::optional<Variant> reflection_variant(std::span<const uint32_t> src,bool fragment) {
    using U=uint32_t;
    if(light_program(src,fragment)!=LightProgram::Reflection || src[0]!=SpvMagicNumber ||
       !src[3] || src[3]>65536) return {};
    Variant result{};
    result.light=LightProgram::Reflection;
    auto& dst=result.code;
    dst.reserve(src.size()+210);
    dst.assign(src.begin(),src.begin()+5);
    auto emit=[&](SpvOp op,std::initializer_list<U> args) {
        dst.push_back((U(args.size()+1)<<16)|U(op));
        dst.insert(dst.end(),args);
    };
    U next=src[3];
    const U input=fragment ? 951 : next++;
    const U scale=next++,origin=next++,vsScale=next++,vsOrigin=next++;
    U shift{};
    bool entry{},decorated{},vars{},passed{},ray{},probe{};
    for(size_t at=5;at<src.size();) {
        const auto* p=src.data()+at;
        const auto n=p[0]>>16,op=p[0]&65535;
        if(!n || n>src.size()-at) return {};
        at+=n;
        if(op==SpvOpEntryPoint) {
            if(entry || n<5 || p[2]!=4 || p[1]!=(fragment ? SpvExecutionModelFragment : SpvExecutionModelVertex)) return {};
            dst.push_back(p[0]+((fragment ? 2u : 4u)<<16));
            dst.insert(dst.end(),p+1,p+n);
            dst.insert(dst.end(),{scale,origin});
            if(!fragment) dst.insert(dst.end(),{vsScale,vsOrigin});
            entry=true;
            continue;
        }
        if(op==SpvOpTypeVoid) {
            if(!entry || decorated) return {};
            if(!fragment) {
                emit(SpvOpDecorate,{vsScale,SpvDecorationLocation,14});
                emit(SpvOpDecorate,{vsOrigin,SpvDecorationLocation,15});
            }
            emit(SpvOpDecorate,{scale,SpvDecorationLocation,9});
            emit(SpvOpDecorate,{origin,SpvDecorationLocation,10});
            emit(SpvOpDecorate,{scale,SpvDecorationFlat});
            emit(SpvOpDecorate,{origin,SpvDecorationFlat});
            decorated=true;
        }
        if(op==SpvOpFunction && !vars) {
            if(!decorated || n!=5 || p[2]!=4) return {};
            if(fragment) {
                emit(SpvOpVariable,{input,scale,SpvStorageClassInput});
                emit(SpvOpVariable,{input,origin,SpvStorageClassInput});
            } else {
                emit(SpvOpTypePointer,{input,SpvStorageClassInput,14});
                emit(SpvOpVariable,{input,vsScale,SpvStorageClassInput});
                emit(SpvOpVariable,{input,vsOrigin,SpvStorageClassInput});
                emit(SpvOpVariable,{47,scale,SpvStorageClassOutput});
                emit(SpvOpVariable,{47,origin,SpvStorageClassOutput});
            }
            vars=true;
        }
        if(!fragment && op==SpvOpStore && n==3 && p[1]==29 && p[2]==37) {
            const U a=next++,b=next++;
            emit(SpvOpLoad,{14,a,vsScale});
            emit(SpvOpLoad,{14,b,vsOrigin});
            emit(SpvOpStore,{scale,a});
            emit(SpvOpStore,{origin,b});
            passed=true;
        }
        if(fragment && op==SpvOpCompositeConstruct && n==7 && p[1]==24 && p[2]==969 &&
           p[3]==967 && p[4]==968 && p[5]==264 && p[6]==264) {
            // x on the full quad is [-1,0) or [0,1]. Undo the tile first,
            // then express the right ray in the stock inverse lens.
            const U right=next++,twice=next++,lx=next++,rx=next++,v=next++,o=next++;
            emit(SpvOpFOrdGreaterThanEqual,{52,right,967,126});
            emit(SpvOpFMul,{6,twice,967,389});
            emit(SpvOpFAdd,{6,lx,twice,264});
            emit(SpvOpFSub,{6,rx,twice,264});
            emit(SpvOpLoad,{24,v,scale});
            emit(SpvOpLoad,{24,o,origin});
            auto correct=[&](U index,U r,U l) {
                const U s=next++,b=next++,prod=next++,sum=next++,coord=next++;
                emit(SpvOpCompositeExtract,{6,s,v,index});
                emit(SpvOpCompositeExtract,{6,b,v,index+2});
                emit(SpvOpFMul,{6,prod,r,s});
                emit(SpvOpFAdd,{6,sum,prod,b});
                emit(SpvOpSelect,{6,coord,right,sum,l});
                return coord;
            };
            const U x=correct(0,rx,lx),y=correct(1,968,968);
            const U mask=next++;
            emit(SpvOpSelect,{6,mask,right,264,126});
            shift=next++;
            emit(SpvOpVectorTimesScalar,{24,shift,o,mask});
            emit(SpvOpCompositeConstruct,{24,969,x,y,264,264});
            ray=true;
            continue;
        }
        if(fragment && ray && op==SpvOpCompositeConstruct && n==7 && p[1]==24 && p[2]==1389 &&
           p[3]==1386 && p[4]==1387 && p[5]==1388 && p[6]==264) {
            // Cluster/probe lookup takes a position in the base camera.
            // The eye-local reflection vector still normalizes %975.
            const U position=next++;
            emit(SpvOpCompositeConstruct,{24,position,1386,1387,1388,264});
            emit(SpvOpFAdd,{24,1389,position,shift});
            probe=true;
            continue;
        }
        dst.insert(dst.end(),p,p+n);
    }
    if(!vars || (fragment ? !probe : !passed)) return {};
    dst[3]=next;
    if(!separate_continue(dst)) return {};
    return result;
}

} // namespace detroitvr::atlas
