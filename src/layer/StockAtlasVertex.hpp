#pragma once

#include <spirv_reflect.h>
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <vector>

namespace detroitvr::atlas {

enum class LightProgram { None, Billboard, Sprite, Flare, Reflection, Marker, PortalMask };

inline uint64_t program_hash(std::span<const uint32_t> code) noexcept {
    uint64_t hash=14695981039346656037ull;
    for(auto b:std::as_bytes(code)) hash=(hash^uint8_t(b))*1099511628211ull;
    return hash;
}

// Only admit the paired programs from the capture, not a draw size or blend mode.
inline LightProgram light_program(std::span<const uint32_t> code,bool fragment) noexcept {
    const auto n=code.size_bytes();
    if(fragment ? (n!=2520 && n!=1500 && n!=15416 && n!=2964 && n!=1280) :
                  (n!=3272 && n!=3676 && n!=1412 && n!=3512 && n!=3492 && n!=3496 &&
                   n!=3716 && n!=3036 && n!=3256 && n!=3276)) return {};
    const auto hash=program_hash(code);
    // Walking index 361-364 export UV+color to 360. Only 366-369
    // export location 9 for 365's packed depth lookup. Never cross them.
    if(fragment ? hash==0x86903e8235622c9cull :
       (hash==0xe137c904d059ded0ull || hash==0x09abf45c2b0fe201ull ||
        hash==0x4719a001d6e04dedull || hash==0xacc8ee70bd4d5ac2ull)) return LightProgram::Billboard;
    if(fragment ? hash==0x6b4275fe718ac6faull :
       (hash==0xe6be8ac4bdfb6913ull || hash==0xd2ff087805508b4full ||
        hash==0xfb223590acf798caull || hash==0xe7f6bae75a0631ceull)) return LightProgram::Sprite;
    if(hash==(fragment ? 0x91347004693fd282ull : 0x1b5237e6ea1b99e2ull)) return LightProgram::Flare;
    if(hash==(fragment ? 0x6c1d2468de52981cull : 0xb8b9c9e6f065dc82ull)) return LightProgram::Reflection;
    // The static and dynamic table variants have identical instructions
    // after stripping debug names and compacting IDs. Also require the
    // portal stencil state: the stock error material shares these modules.
    if(fragment ? (hash==0x365db3d7032f0ed2ull || hash==0xf0afe64eb5fe82a3ull) :
                  (hash==0x47269a67a1228230ull || hash==0xfcb28cc1d8992831ull))
        return LightProgram::PortalMask;
    return {};
}

// Preserve the original material interface and the depth/alpha implementation.
// Only transform the final position store. Slots 14/15 are vertex *inputs*;
// tangent and bitangent outputs at the same locations are independent.
struct Variant {
    std::vector<uint32_t> code;
    bool matrices{}, positions{};
    LightProgram light{};
};

// Some captured LPV shaders share an if-merge with an enclosing loop's
// continue target. Preserve the original merge, including all phi values.
// A new, empty continue block takes only the original edge to the header.
inline bool separate_continue(std::vector<uint32_t>& code) {
    using U=uint32_t;
    struct Loop { U header,merge,cont; };
    std::vector<Loop> loops;
    std::vector<U> selections;
    U label{};
    for(U i=5;i<code.size();i+=code[i]>>16) {
        const auto op=code[i]&65535,n=code[i]>>16;
        if(op==SpvOpLabel && n==2) label=code[i+1];
        if(op==SpvOpLoopMerge && n>=4) loops.push_back({label,i,code[i+2]});
        if(op==SpvOpSelectionMerge && n==3) selections.push_back(code[i+1]);
    }
    std::vector<std::pair<U,U>> edges;
    for(const auto& [header,where,cont]:loops) {
        if(std::find(selections.begin(),selections.end(),cont)==selections.end()) continue;
        if(!header || !cont || header==cont || edges.size()>=16) return false;
        label=0;
        U branch{},replacement=code[3]++;
        for(U i=5;i<code.size();i+=code[i]>>16) {
            const auto op=code[i]&65535,n=code[i]>>16;
            if(op==SpvOpLabel && n==2) label=code[i+1];
            if(label==header && op==SpvOpPhi)
                for(U j=4;j<n;j+=2) if(code[i+j]==cont) code[i+j]=replacement;
            if(label==cont && op==SpvOpBranch && n==2 && code[i+1]==header) branch=i;
        }
        if(!branch) return false;
        code[where+2]=replacement;
        edges.emplace_back(branch,replacement);
    }
    std::sort(edges.rbegin(),edges.rend());
    for(auto [branch,replacement]:edges)
        code.insert(code.begin()+branch,{(2u<<16)|SpvOpBranch,replacement,(2u<<16)|SpvOpLabel,replacement});
    return true;
}

inline std::optional<Variant> vertex_variant(std::span<const uint32_t> src,bool multiview=false) {
    using U=uint32_t;
    if(src.size()<16 || src[0]!=SpvMagicNumber || src[1]>0x00010600 ||
       src.size()>262144 || !src[3] || src[3]>262144 || src[4]) return {};
    U entry{},firstType{},function{},main{},block{},positionMember{},positionVar{},positionPtr{};
    U scalar{},vec{},vecPtr{},one{},store{};
    U cpos{},markerOutput{},markerLoad{};
    U integer{},predicate{},viewIn{},viewOut{},capEnd=5;
    struct Id {
        U kind{},parent{},literal{},location=~0u,binding=~0u,set=~0u;
    };
    std::vector<Id> ids;
    bool inside{},mainTable{},pass{};
    Variant out;
    const auto valid=[&](U id){return id && id<src[3];};
    // Geometry writes one vec4. Scaleform writes four scalar components,
    // then reads the finished position once to export it for depth testing.
    for(U at=5;at<src.size();) {
        const auto* p=src.data()+at;
        U n=*p>>16,op=*p&65535;
        if(!n || n>src.size()-at) return {};
        if(multiview && op==SpvOpCapability) {
            if(n!=2 || p[1]==SpvCapabilityMultiView || p[1]==SpvCapabilityShaderViewportIndexLayerEXT) return {};
            capEnd=at+n;
        }
        if(op==SpvOpEntryPoint) {
            if(entry || n<4 || p[1]!=SpvExecutionModelVertex || !valid(p[2])) return {};
            entry=at;main=p[2];ids.resize(src[3]);
        }
        if(!entry) {at+=n;continue;}
        if(!firstType && op>=SpvOpTypeVoid && op<=SpvOpTypeForwardPointer) firstType=at;
        switch(op) {
        case SpvOpName:
            if(n==4 && p[2]==0x736f7063u && !p[3] && valid(p[1])) cpos=p[1]; // "cpos"
            break;
        case SpvOpExecutionMode:
            if(n>=3 && p[2]==SpvExecutionModeXfb) return {};
            break;
        case SpvOpDecorate:
            if(n==4 && valid(p[1])) {
                if(multiview && p[2]==SpvDecorationBuiltIn && (p[3]==SpvBuiltInLayer ||
                   p[3]==SpvBuiltInViewportIndex || p[3]==SpvBuiltInViewIndex)) return {};
                auto& v=ids[p[1]];
                if(p[2]==SpvDecorationDescriptorSet) v.set=p[3];
                if(p[2]==SpvDecorationBinding) v.binding=p[3];
                if(p[2]==SpvDecorationLocation) v.location=p[3];
            }
            break;
        case SpvOpMemberDecorate:
            if(multiview && n==5 && p[3]==SpvDecorationBuiltIn && (p[4]==SpvBuiltInLayer ||
               p[4]==SpvBuiltInViewportIndex || p[4]==SpvBuiltInViewIndex)) return {};
            if(n==5 && p[3]==SpvDecorationBuiltIn && p[4]==SpvBuiltInPosition) {
                if(block || !valid(p[1])) return {};
                block=p[1];positionMember=p[2];
            }
            break;
        case SpvOpTypeBool:
            if(n==2) predicate=p[1];
            break;
        case SpvOpTypeInt:
            if(n==4 && p[2]==32 && p[3]) integer=p[1];
            break;
        case SpvOpTypeFloat:
            if(n==3 && p[2]==32) scalar=p[1];
            break;
        case SpvOpTypeVector:
            if(n==4 && p[2]==scalar && p[3]==4) vec=p[1];
            break;
        case SpvOpTypeStruct:
            if(n>1 && p[1]==block &&
               (positionMember>=n-2 || !vec || p[positionMember+2]!=vec)) return {};
            break;
        case SpvOpTypePointer:
            if(multiview && integer && n==4 && p[3]==integer) {
                if(p[2]==SpvStorageClassInput) viewIn=p[1];
                if(p[2]==SpvStorageClassOutput) viewOut=p[1];
            }
            if(n==4 && valid(p[1])) {
                auto& v=ids[p[1]];v.kind=p[2];v.parent=p[3];
                if(v.kind==SpvStorageClassInput && v.parent==vec) vecPtr=p[1];
            }
            break;
        case SpvOpConstant:
            if(n==4 && valid(p[2])) {
                ids[p[2]].kind=SpvOpConstant;
                ids[p[2]].literal=p[3];
                if(p[1]==scalar && p[3]==0x3f800000) one=p[2];
            }
            break;
        case SpvOpVariable:
            if(n>=4 && valid(p[1]) && valid(p[2])) {
                const auto& v=ids[p[2]];
                const auto& type=ids[p[1]];
                if(p[3]==SpvStorageClassOutput && block && type.parent==block) {
                    if(positionVar) return {};
                    positionVar=p[2];
                }
                if(p[2]==cpos && p[3]==SpvStorageClassOutput && type.parent==vec &&
                   v.location<=1) markerOutput=cpos;
                if(p[3]==SpvStorageClassInput && v.location!=~0u && v.location>=14) return {};
                mainTable|=v.set==0 && v.binding==52;
                pass|=v.set==2 && v.binding==53;
                out.matrices|=v.set==1 && v.binding==24;
                out.positions|=v.set==1 && v.binding==39;
            }
            break;
        case SpvOpFunction:
            if(n!=5) return {};
            if(!function) function=at;
            inside=p[2]==main;
            break;
        case SpvOpFunctionEnd: inside=false;break;
        case SpvOpAccessChain:
        case SpvOpInBoundsAccessChain:
            if(n==5 && inside && positionVar && p[3]==positionVar &&
               valid(p[4]) && ids[p[4]].kind==SpvOpConstant && ids[p[4]].literal==positionMember) {
                if(positionPtr || !valid(p[1]) || ids[p[1]].parent!=vec || !valid(p[2])) return {};
                positionPtr=p[2];
            }
            break;
        case SpvOpLoad:
            if(n==4 && inside && positionPtr && markerOutput && p[3]==positionPtr &&
               p[1]==vec && valid(p[2])) markerLoad=p[2];
            break;
        case SpvOpStore:
            if(n==3 && markerOutput && p[1]==markerOutput) {
                if(!inside || store || !markerLoad || p[2]!=markerLoad) return {};
                store=at;
            }
            if(n>=3 && positionPtr && p[1]==positionPtr) {
                if(!inside || store || n!=3 || !valid(p[2])) return {};
                store=at;
            }
            break;
        default:break;
        }
        at+=n;
    }
    out.light=light_program(src,false);
    const bool marker=markerOutput && markerLoad && store && src[store+1]==markerOutput;
    if(marker) out.light=LightProgram::Marker;
    const bool soft=out.light==LightProgram::Billboard;
    const bool particle=soft || out.light==LightProgram::Sprite, flare=out.light==LightProgram::Flare;
    if(multiview && (out.light!=LightProgram::None || capEnd<=5 || capEnd>=entry)) return {};
    // The portal's object MVP already includes the camera; there is no S_PASS.
    const bool geometry=mainTable && (out.light==LightProgram::PortalMask ?
        (out.matrices && !pass && !out.positions) : (pass && (out.matrices || out.positions)));
    if(!store || !entry || !function || !firstType || !(entry<firstType && firstType<function &&
       function<store) || (!marker && !particle && !flare && !geometry) ||
       !valid(vec) || !valid(scalar)) return {};
    auto& dst=out.code;
    dst.reserve(src.size()+120);
    auto emit=[&](SpvOp op,std::initializer_list<U> args) {
        dst.push_back((U(args.size()+1)<<16)|U(op));
        dst.insert(dst.end(),args);
    };
    U next=src[3],xrow=next++,yrow=next++;
    U x=next++,y=next++,z=next++,w=next++,coord=next++,a=next++,b=next++;
    U rightX=next++,rightY=next++,result=next++;
    U cursor{};
    const auto copy=[&](U end){dst.insert(dst.end(),src.begin()+cursor,src.begin()+end);cursor=end;};
    U view{},viewport{},leftIndex{};
    if(multiview) {
        copy(capEnd);
        emit(SpvOpCapability,{SpvCapabilityMultiView});
        emit(SpvOpCapability,{SpvCapabilityShaderViewportIndexLayerEXT});
        auto extension=[&](const char* name) {
            const size_t bytes=std::strlen(name)+1,words=(bytes+3)/4;
            dst.push_back((U(words+1)<<16)|SpvOpExtension);
            dst.resize(dst.size()+words);
            std::memcpy(dst.data()+dst.size()-words,name,bytes);
        };
        if(src[1]<0x10300) extension("SPV_KHR_multiview");
        extension("SPV_EXT_shader_viewport_index_layer");
        view=next++;viewport=next++;leftIndex=next++;
    }
    const U entryAt=U(dst.size())+entry-cursor;
    copy(entry+(src[entry]>>16));
    dst[entryAt]+=(multiview ? 4u : 2u)<<16;
    dst.push_back(xrow);dst.push_back(yrow);
    if(multiview) {dst.push_back(view);dst.push_back(viewport);}
    copy(firstType);
    if(multiview) {
        emit(SpvOpDecorate,{view,SpvDecorationBuiltIn,SpvBuiltInViewIndex});
        emit(SpvOpDecorate,{viewport,SpvDecorationBuiltIn,SpvBuiltInViewportIndex});
    }
    emit(SpvOpDecorate,{xrow,SpvDecorationLocation,14});
    emit(SpvOpDecorate,{yrow,SpvDecorationLocation,15});
    copy(function);
    if(multiview) {
        if(!integer) {integer=next++;emit(SpvOpTypeInt,{integer,32,1});}
        if(!predicate) {predicate=next++;emit(SpvOpTypeBool,{predicate});}
        if(!viewIn) {viewIn=next++;emit(SpvOpTypePointer,{viewIn,SpvStorageClassInput,integer});}
        if(!viewOut) {viewOut=next++;emit(SpvOpTypePointer,{viewOut,SpvStorageClassOutput,integer});}
        emit(SpvOpConstant,{integer,leftIndex,0});
        emit(SpvOpVariable,{viewIn,view,SpvStorageClassInput});
        emit(SpvOpVariable,{viewOut,viewport,SpvStorageClassOutput});
    }
    if(!vecPtr) {vecPtr=next++;emit(SpvOpTypePointer,{vecPtr,SpvStorageClassInput,vec});}
    if(!one) {one=next++;emit(SpvOpConstant,{scalar,one,0x3f800000});}
    U half{},zero{};
    if(particle || marker) {
        half=next++;zero=next++;
        emit(SpvOpConstant,{scalar,half,0x3f000000});
        emit(SpvOpConstant,{scalar,zero,0});
    }
    emit(SpvOpVariable,{vecPtr,xrow,SpvStorageClassInput});
    emit(SpvOpVariable,{vecPtr,yrow,SpvStorageClassInput});
    copy(store);
    const U position=src[store+2];
    // These billboard programs have a separate projection buffer. Read the
    // expanded vertex immediately BEFORE that projection so an authored
    // zoom cannot move a mote relative to the HMD lens. Keep its original
    // Z/W, animation, view transform and proximity fade.
    U xy=position;
    if(particle) {
        if(store<15) return {};
        const auto* mul=src.data()+store-10;
        if(mul[0]!=((5u<<16)|SpvOpMatrixTimesVector) || mul[1]!=vec || mul[2]!=position ||
           !valid(mul[4]) || mul[5]!=((5u<<16)|SpvOpAccessChain) || mul[7]!=positionPtr) return {};
        xy=mul[4];
    }
    emit(SpvOpCompositeExtract,{scalar,x,xy,0});
    emit(SpvOpCompositeExtract,{scalar,y,xy,1});
    emit(SpvOpCompositeExtract,{scalar,z,position,2});
    emit(SpvOpCompositeExtract,{scalar,w,position,3});
    // The last term is an eye translation in view space, NOT a constant
    // NDC offset. It becomes depth-dependent after perspective divide.
    // The lens flare vertex writes W=1 separately, after this store.
    if(marker) emit(SpvOpCompositeConstruct,{vec,coord,x,zero,z,w});
    else emit(SpvOpCompositeConstruct,{vec,coord,x,particle ? zero : y,flare ? one : w,one});
    emit(SpvOpLoad,{vec,a,xrow});
    emit(SpvOpLoad,{vec,b,yrow});
    emit(SpvOpDot,{scalar,rightX,a,coord});
    if(marker) {
        // yrow.x holds 1/zoom - 1 for world prompts, -1 for the reading
        // plane, zero for the left eye. Keep cpos at the original
        // projected location for the depth test, independent of text size.
        const U yz=next++,gain=next++,dz=next++;
        emit(SpvOpCompositeConstruct,{vec,yz,zero,y,z,w});
        emit(SpvOpDot,{scalar,rightY,b,yz});
        emit(SpvOpCompositeExtract,{scalar,gain,b,0});
        emit(SpvOpFMul,{scalar,dz,gain,z});
        const auto raster=[&](U row,U projected) {
            const U t=next++,shift=next++,pixel=next++;
            emit(SpvOpCompositeExtract,{scalar,t,row,2});
            emit(SpvOpFMul,{scalar,shift,t,dz});
            emit(SpvOpFAdd,{scalar,pixel,projected,shift});
            return pixel;
        };
        const U px=raster(a,rightX),py=raster(b,rightY);
        emit(SpvOpCompositeConstruct,{vec,result,px,py,z,w});
    } else {
        // Billboard X uses a spare lane to encode the packed-depth tile.
        // Reusing its zeroed Y for the vertical dot collapses each quad.
        U vertical=coord;
        if(particle) {
            vertical=next++;
            emit(SpvOpCompositeConstruct,{vec,vertical,x,y,w,one});
        }
        emit(SpvOpDot,{scalar,rightY,b,vertical});
        U px=rightX,py=rightY;
        if(multiview) {
            // Keep the game's left clip position bit-for-bit. Select viewport
            // as well as layer so packed FragCoord and depth reads still agree.
            const U eye=next++,left=next++;
            emit(SpvOpLoad,{integer,eye,view});
            emit(SpvOpStore,{viewport,eye});
            emit(SpvOpIEqual,{predicate,left,eye,leftIndex});
            px=next++;py=next++;
            emit(SpvOpSelect,{scalar,px,left,x,rightX});
            emit(SpvOpSelect,{scalar,py,left,y,rightY});
        }
        emit(SpvOpCompositeConstruct,{vec,result,px,py,z,w});
    }
    emit(SpvOpStore,{positionPtr,result});
    if(marker) {
        // Raster X stays local to the eye's viewport. Only cpos.x, consumed
        // by the fragment shader's depth lookup, spans the packed texture.
        const U side=next++,bias=next++,sum=next++,packedX=next++,packed=next++;
        emit(SpvOpCompositeExtract,{scalar,side,a,1});
        emit(SpvOpFMul,{scalar,bias,side,w});
        emit(SpvOpFAdd,{scalar,sum,rightX,bias});
        emit(SpvOpFMul,{scalar,packedX,sum,half});
        emit(SpvOpCompositeConstruct,{vec,packed,packedX,rightY,z,w});
        emit(SpvOpStore,{markerOutput,packed});
    }
    cursor+=3;
    if(soft || flare) {
        // uid 366-369: location 9 addresses the *packed* depth texture for the
        // soft-particle fade. uid 1484: only the base draw may advance the
        // visibility history SSBO (binding 45). The duplicate only reads it.
        const U ptr=soft ? (positionPtr==131 ? 132 : 120) : 123;
        const U value=soft ? (positionPtr==131 ? 134 : 122) : 117;
        U target{};
        for(U i=cursor;i<src.size();i+=src[i]>>16)
            if(src[i]==((3u<<16)|SpvOpStore) && src[i+1]==ptr && src[i+2]==value) target=i;
        if(!target) return {};
        copy(target);
        if(particle) {
            U side=next++,shift=next++,sum=next++,uvX=next++,uv=next++;
            emit(SpvOpCompositeExtract,{scalar,side,a,1});
            emit(SpvOpFMul,{scalar,shift,side,w});
            emit(SpvOpFAdd,{scalar,sum,rightX,shift});
            emit(SpvOpFMul,{scalar,uvX,sum,half});
            emit(SpvOpCompositeConstruct,{vec,uv,uvX,rightY,z,w});
            emit(SpvOpStore,{ptr,uv});
        }
        cursor+=3;
    }
    copy(U(src.size()));
    dst[3]=next;
    if(!separate_continue(dst)) return {};
    return out;
}
} // namespace detroitvr::atlas
