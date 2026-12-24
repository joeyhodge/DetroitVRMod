#include "fixtures/NativeCullingInputFixture.hpp"
#include "engine/NativeLateEyeFrustum.hpp"
#include "engine/NativeVisibilityLists.hpp"
#include "engine/NativeEyePlacement.hpp"

#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>

using namespace detroitvr;
using namespace detroitvr::stereo;
using namespace detroitvr::testfixtures;
#define CHECK(x) do {if(!(x)){std::cerr<<"FAILED "<<__LINE__<<": " #x "\n";std::exit(1);}}while(0)
namespace {
template<class T,class Buffer> T read(const Buffer& b,size_t at) {T v;std::memcpy(&v,b.data()+at,sizeof(v));return v;}
template<class T> void binary(const std::filesystem::path& p,const T& v) {
    std::ofstream f(p,std::ios::binary);CHECK(f.write(reinterpret_cast<const char*>(&v),sizeof(v)));
}
template<class T> T load(const std::filesystem::path& p) {
    CHECK(std::filesystem::file_size(p)==sizeof(T));T v;std::ifstream f(p,std::ios::binary);
    CHECK(f.read(reinterpret_cast<char*>(&v),sizeof(v)));return v;
}
std::string name(size_t i){return "case-"+std::to_string(1000+i).substr(1);}
void placement_fixture(const NativeCameraCullingInput& input,const NativeCullingScratch& scratch,uint32_t index) {
    using Placement=NativeEyePlacement;
    using Frustum=QuanticCullingFrustum;
    constexpr uint64_t cam=0x100000,comp=0x200000,sp=0x300000;
    std::array<std::byte,0x2800> viewport{};
    std::array<std::byte,0x600> component{};
    std::array<std::byte,0x100> stack{};
    std::fill(viewport.begin(),viewport.end(),std::byte{0x53});
    std::fill(component.begin(),component.end(),std::byte{0x71});
    std::fill(stack.begin(),stack.end(),std::byte{0xca});
    put(component,0x1a8,1.f);
    const auto initial_view=viewport;
    const auto initial_component=component;
    const auto initial_stack=stack;
    const Placement::Key key{cam,comp,0x400000,input.thread,input.preparation,input.pose->sequence,
        input.pose->schedule,input.source.cpu_frame,index};
    const auto bytes=[&](uint64_t address,size_t size) -> std::byte* {
        for(const auto& [base,buffer] : std::array<std::pair<uint64_t,std::span<std::byte>>,3>{{
            {cam,viewport},{comp,component},{sp,stack}}}) {
            if(address>=base && address-base<=buffer.size() && size<=buffer.size()-(address-base))
                return buffer.data()+address-base;
        }
        return nullptr;
    };
    auto read_native=[&](uint64_t address,void* output,size_t size) {
        const auto* data=bytes(address,size);
        if(!data) return false;
        std::memcpy(output,data,size);return true;
    };
    auto write_native=[&](uint64_t address,const void* source,size_t size) {
        auto* data=bytes(address,size);
        if(!data) return false;
        std::memcpy(data,source,size);return true;
    };
    // The stock publish is one transaction with the culling writes. A
    // late failure or a changed bank cannot leave half of a lens installed.
    for(int scenario{};scenario<3;++scenario) {
        auto before=input.renderer_sources;
        for(auto& matrix:before) matrix[0]+=10;
        for(size_t n{};n<6;++n) put(viewport,NativeCameraPreparedState::camera_offsets[n],before[n]);
        auto bank=StockRenderBank::make(before,index,input.renderer_sources[0],input.renderer_sources[1],
            1,key.frame,nullptr);
        bank.after[5][12]+=2.f;
        const auto old=viewport;
        if(scenario==1) bank.before[4][12]+=1;
        Placement placement;
        size_t writes{};
        const auto guarded=[&](uint64_t addr,const void* source,size_t size) {
            ++writes;
            return write_native(addr,source,size) && !(scenario==2 &&
                addr==cam+NativeCameraPreparedState::camera_offsets[5] && source==bank.after[5].data());
        };
        CHECK(placement.publish(key,scratch,read_native,guarded,&bank)==(scenario==0));
        CHECK(!placement.restoration_failed());
        if(scenario==0) {
            auto expected=old;
            put(expected,0x13a0,scratch.result()->primary_frustum);
            for(size_t n{};n<6;++n) put(expected,NativeCameraPreparedState::camera_offsets[n],bank.after[n]);
            CHECK(expected==viewport);
        } else CHECK(viewport==old && component==initial_component && (scenario==2 || !writes));
        viewport=initial_view;component=initial_component;
    }
    for(int failure=0;failure<=4;++failure) {
        viewport=initial_view;component=initial_component;stack=initial_stack;
        Placement placement;
        if(failure==1) {
            auto bad_write=[&](uint64_t addr,const void* source,size_t size) {
                const bool ok=write_native(addr,source,size);
                return ok && !(addr==comp+0x340 && source==scratch.result()->view.data());
            };
            CHECK(!placement.publish(key,scratch,read_native,bad_write) && !placement.restoration_failed());
            CHECK(viewport==initial_view && component==initial_component);
            continue;
        }
        CHECK(placement.publish(key,scratch,read_native,write_native));
        auto expected=initial_component;
        const auto& eye=*scratch.result();
        put(expected,0x19c,eye.vertical_fov);put(expected,0x1a4,eye.aspect);
        put(expected,0x300,eye.projection);put(expected,0x340,eye.view);
        put(expected,0x410,eye.alternate_projection);put(expected,0x470,eye.component_frustum);
        CHECK(component==expected);
        auto expected_view=initial_view;put(expected_view,0x13a0,eye.primary_frustum);
        CHECK(viewport==expected_view);
        if(failure==2) {
            auto wrong=key;++wrong.component;
            CHECK(!placement.bounds(wrong,sp,sp+0x60,read_native,write_native) && stack==initial_stack);
            continue;
        }
        if(failure==3) {
            CHECK(!placement.cell(key,sp,sp+0x30));
            CHECK(!placement.complete());
            continue;
        }
        CHECK(placement.bounds(key,sp,sp+0x60,read_native,write_native));
        auto checked=initial_stack;put(checked,0x60,*scratch.eye_world());
        CHECK(checked==stack);
        const auto* world=placement.cell(key,sp,sp+(failure==4 ? 0x40 : 0x30));
        if(failure==4) {CHECK(!world && !placement.complete());continue;}
        CHECK(world && uintptr_t(world)%16==0 && *world==*scratch.eye_world() && placement.complete());
        CHECK(stack==checked && component==expected && viewport==expected_view);
    }
}
void derived_visibility_fixture(const NativeLateEyeFrustum::Key& key,const NativeCullingScratch& scratch) {
    using Late=NativeLateEyeFrustum;
    using Caller=Late::StockCaller;
    const Late::Lists mixed{{{0x1000000,0x1100000,Late::derived_stock_prepare_rva},
                             {0x1200000,0x1300000,Late::alternate_stock_prepare_rva}}};
    const auto& derived=mixed[0];
    const auto& plain=mixed[1];
    const auto vp=key.owner.viewport,packet=vp+0xd0,projection=vp+0x1730;
    const auto record=key.owner.frontend+Late::scratch_offset,second=record+Late::scratch_stride;
    const auto src=vp+Late::viewport_offset,dst=plain.workspace+Late::workspace_offset;
    const auto& camera=*scratch.result();
    Late private_route;
    CHECK(!private_route.begin(key,mixed,scratch));
    for(int failure=0;failure<=14;++failure) {
        Late route;
        CHECK(route.begin_stock(key,mixed,scratch));
        DerivedCameraReader read(vp,derived.object,scratch);
        read.missing_far=failure==14;
        if(failure==1) {
            CHECK(!route.copy_source(key,derived,src,derived.workspace+Late::workspace_offset));continue;
        }
        if(failure==2) read.cached[0]+=0.25f;
        if(failure==3) read.limits[1]+=1.0f;
        if(failure==4) read.view[12]+=0.065f;
        auto selected=key;
        if(failure==5) selected.eye^=1;
        const bool dispatched=route.derived_prepared(selected,derived,
            failure==6 ? Caller::Other : Caller::Dispatch,packet+(failure==7 ? 16 : 0),
            projection+(failure==8 ? 16 : 0),0,read);
        if((failure>=2 && failure<=8) || failure==14) {CHECK(!dispatched && !route.active_key());continue;}
        CHECK(dispatched);
        if(failure==9) {CHECK(!route.derived_published(key,derived,second,read));continue;}
        if(failure==10) {CHECK(!route.published(key,derived,record,camera.primary_frustum));continue;}
        CHECK(route.derived_published(key,derived,record,read));
        CHECK(route.copy_source(key,plain,src,dst));
        CHECK(route.published(key,plain,second,camera.primary_frustum));
        CHECK(route.appended(key));
        CHECK(route.stock_reprepared(key,plain,src,dst,second,camera.primary_frustum));
        CHECK(route.consumed(key,plain,second,camera.primary_frustum,true));
        if(failure==11) {CHECK(!route.derived_consumed(key,derived,record,read));continue;}
        if(failure==12) {
            CHECK(!route.derived_prepared(key,derived,Caller::Reprepare,packet,projection,second,read));continue;
        }
        CHECK(route.derived_prepared(key,derived,Caller::Reprepare,packet,projection,record,read));
        if(failure==13) {
            read.cached[8]+=0.05f;
            CHECK(!route.derived_consumed(key,derived,record,read));continue;
        }
        CHECK(route.derived_consumed(key,derived,record,read));
        CHECK(route.finish(key,true));
    }
}

void late_eye_fixture(const NativeCameraCullingInput& input,const NativeCullingScratch& scratch,uint32_t eye) {
    using Late=NativeLateEyeFrustum;
    const NativeCameraWorkerDrain::Owner owner{input.source.frontend, input.source.camera, input.component, 0xc00000, 0xd00000, 0xe00000,
        input.source.frame_scope, input.source.camera_lifetime, input.thread, input.source.cpu_frame, 0, 0, 0, false};
    const Late::Key key{owner,input.preparation,0xf00000,input.pose->sequence,input.pose->schedule,eye};
    {
        auto busy=owner; busy.jobs=2;
        CHECK(!busy.valid() && busy.busy_to_idle(owner) && !owner.busy_to_idle(owner));
        CHECK(!busy.busy_to_idle(busy));
        const NativeCameraWorkerDrain drain(owner);
        unsigned samples{};
        CHECK(drain.settled_for_drop(busy,[&] {
            ++samples;
            return std::optional{samples==2 ? busy : owner};
        }));
        CHECK(samples==4 && !drain.drained());
        CHECK(!drain.settled_for_drop(busy,[&]{return std::optional{busy};}));
        CHECK(!drain.settled_for_drop(busy,[]{return std::optional<NativeCameraWorkerDrain::Owner>{};}));
        auto other=owner; ++other.worker;
        CHECK(!busy.busy_to_idle(other));
        samples=0;
        CHECK(!drain.settled_for_drop(busy,[&]{return std::optional{++samples==2 ? other : owner};}));
        CHECK(samples==2);
        CHECK(!drain.settled_for_drop(other,[&]{return std::optional{owner};}));
        other=owner; ++other.camera_lifetime;
        CHECK(!busy.busy_to_idle(other));
        busy.fast=true;
        CHECK(!busy.busy_to_idle(owner));
    }
    derived_visibility_fixture(key,scratch);
    const auto source=owner.viewport+Late::viewport_offset,first=owner.frontend+Late::scratch_offset;
    const Late::Lists lists{{{0x1000000,0x1100000},{0x1200000,0x1300000}}};
    const auto& result=scratch.result()->primary_frustum;
    constexpr uint64_t image=0x140000000;
    static_assert(Late::stock_caller(image,image+Late::stock_dispatch_return)==Late::StockCaller::Dispatch);
    static_assert(Late::stock_caller(image,image+Late::stock_reprepare_return)==Late::StockCaller::Reprepare);
    static_assert(Late::stock_caller(image,image+Late::stock_consumer_return)==Late::StockCaller::Other);
    static_assert(Late::stock_caller(image,image-1)==Late::StockCaller::Other);
    for(size_t count : {size_t{1},size_t{2},Late::max_active_lists}) {
        std::array<Late::List,Late::max_active_lists> mixed{};
        for(size_t i=0;i<count;++i)
            mixed[i]={0x1000000+i*0x200000,0x1100000+i*0x200000,
                i%2 ? Late::prepare_rva : Late::alternate_stock_prepare_rva};
        const auto selected=std::span(mixed).first(count);
        for(int failure{};failure<6;++failure) {
            Late route;
            CHECK(route.begin(key,selected,scratch));
            CHECK(route.selected(mixed[0].object) && !route.selected(0x6000000));
            for(size_t i=0;i<count;++i) {
                const auto& list=mixed[i];
                const auto* owned=route.copy_source(key,list,source,list.workspace+Late::workspace_offset);
                CHECK(owned && owned->values==result.values);
                CHECK(route.published(key,list,first+i*Late::scratch_stride,result));
            }
            const auto dest=mixed[0].workspace+Late::workspace_offset;
            if(failure==1) {CHECK(!route.stock_reprepared(key,mixed[0],source,dest,first,result));continue;}
            CHECK(route.appended(key));
            if(failure==2) {CHECK(!route.consumed(key,mixed[0],first,result,true));continue;}
            if(failure==3) {CHECK(!route.stock_reprepared(key,mixed[0],source,dest,first+Late::scratch_stride,result));continue;}
            if(failure==4) {CHECK(!route.stock_reprepared(key,mixed[0],source+16,dest,first,result));continue;}
            if(failure==5) {
                CHECK(route.stock_reprepared(key,mixed[0],source,dest,first,result));
                CHECK(!route.stock_reprepared(key,mixed[0],source,dest,first,result));continue;
            }
            for(size_t i=count;i-- > 0;) {
                const auto record=first+i*Late::scratch_stride;
                CHECK(route.stock_reprepared(key,mixed[i],source,mixed[i].workspace+Late::workspace_offset,record,result));
                CHECK(route.consumed(key,mixed[i],record,result,true));
            }
            CHECK(route.finish(key,true));
        }
        Late wrong_variant;
        CHECK(wrong_variant.begin(key,selected,scratch));
        auto impostor=mixed[0];impostor.prepare=Late::prepare_rva;
        CHECK(!wrong_variant.copy_source(key,impostor,source,impostor.workspace+Late::workspace_offset));
        if(count>1) {
            Late duplicate;
            mixed[1].object=mixed[0].object;
            CHECK(!duplicate.begin(key,selected,scratch));
        }
    }
    for(int failure{};failure<13;++failure) {
        Late route;
        auto grant=key;
        auto staged=lists;
        if(failure==1) grant.owner.fast=true;
        if(failure==2) staged[1].workspace=staged[0].workspace+16;
        if(failure==3) staged[1].workspace=source-Late::workspace_offset;
        if(failure>=1 && failure<=3) {CHECK(!route.begin(grant,staged,scratch));continue;}
        CHECK(route.begin(grant,staged,scratch));
        if(failure==4) ++grant.pose_sequence;
        const auto* owned=route.copy_source(grant,staged[failure==5],source,
            staged[0].workspace+Late::workspace_offset+(failure==6?16:0));
        if(failure>=4 && failure<=6) {CHECK(!owned && !route.active_key());continue;}
        CHECK(owned && owned!=&result && uintptr_t(owned)%16==0 && owned->values==result.values);
        if(failure==7) {CHECK(!route.appended(grant) && !route.active_key());continue;}
        CHECK(route.published(grant,staged[0],first,*owned));
        CHECK(route.copy_source(grant,staged[1],source,staged[1].workspace+Late::workspace_offset)==owned);
        const auto second=first+Late::scratch_stride;
        if(failure==8) {CHECK(!route.published(grant,staged[1],first,*owned));continue;}
        CHECK(route.published(grant,staged[1],second,*owned));
        if(failure==9) {CHECK(!route.consumed(grant,staged[0],first,*owned));continue;}
        CHECK(route.appended(grant));
        auto overwritten=*owned;overwritten.values[0]+=1.0f;
        if(failure==10) {CHECK(!route.consumed(grant,staged[1],second,overwritten));continue;}
        CHECK(route.consumed(grant,staged[1],second,*owned));
        if(failure==11) {CHECK(!route.consumed(grant,staged[1],second,*owned));continue;}
        CHECK(route.consumed(grant,staged[0],first,*owned));
        CHECK(route.finish(grant,failure==0)==(failure==0));
        CHECK(!route.active_key());
        if(!failure) {
            using Boundary=NativeCameraWorkerDrain::Boundary;
            NativeCameraWorkerDrain drain(owner);
            NativeCameraPreparedState state;
            state.component=input.component;
            state.display_camera=input.display;
            state.early_culling_input=std::make_shared<const NativeCameraCullingInput>(input);
            state.applied_placement_eye=eye;
            state.native_view=scratch.result()->view;
            state.native_projection=scratch.result()->projection;
            state.primary_frustum=result.values;
            state.applied_render_projections=std::array{state.native_projection,state.native_projection};
            const auto create=[&] {
                return std::make_shared<const NativeCameraPreparation>(
                    NativeCameraPreparation{input.source,input.preparation,input.thread,input.pose,state});
            };
            const auto prepared=create();
            CHECK(!route.issue(drain,prepared));
            CHECK(drain.completed(Boundary::PreVisibility,true) && drain.completed(Boundary::MainVisibility,true) &&
                drain.begin_late(true) && drain.completed(Boundary::LateVisibility,true) &&
                drain.completed(Boundary::PrimaryAppend,true) && drain.finish(owner));
            state.applied_placement_eye=eye^1;
            CHECK(!route.issue(drain,create()));
            state.applied_placement_eye=eye;
            state.native_projection[0]+=0.01f;
            CHECK(!route.issue(drain,create()));
            const auto applied_eye=route.issue(drain,prepared);
            CHECK(applied_eye && applied_eye->preparation()==prepared && applied_eye->key()==key &&
                applied_eye->render_projections()==*prepared->state.applied_render_projections);
            CHECK(!route.issue(drain,prepared));
        }
    }
}
void original_code_fixture(const std::filesystem::path& dir,bool emit,const std::filesystem::path& native={}) {
    if(emit) CHECK(std::filesystem::create_directories(dir));
    for(size_t i{};i<32;++i) {
        const auto f=native.empty() ? native_culling_fixture(i) : frozen_native_culling_fixture(native,i);
        NativeCameraCullingPlan plan;CHECK(plan.prepare(f.input,f.mapping));
        for(int convention: {1,2}) {
            if(emit && convention==2) continue;
            NativeCullingScratch scratch;CHECK(plan.prepare_math(i&1,scratch));
            NativeCullingScratch::Call call;CHECK(scratch.begin(f.input.unused_first,call));
            const auto ref=*reinterpret_cast<const uintptr_t*>(call.component+0x148);
            const auto node=*reinterpret_cast<const uintptr_t*>(ref+0x30);
            if(emit) {
                const auto base=(dir/name(i)).string();
                auto c=*reinterpret_cast<const decltype(f.input.component_bytes)*>(call.component);
                auto r=*reinterpret_cast<const std::array<std::byte,0x40>*>(ref);
                put(c,0x148,uintptr_t{0x10002000});put(r,0x30,uintptr_t{0x10003000});
                binary(base+"-input-component.bin",c);binary(base+"-input-reference.bin",r);
                binary(base+"-input-node.bin",*reinterpret_cast<const std::array<std::byte,0x140>*>(node));
                binary(base+"-input-settings.bin",*reinterpret_cast<const decltype(f.input.settings_bytes)*>(call.settings));
                binary(base+"-input-arguments.bin",std::array{call.aspect,call.vertical_fov});
                binary(base+"-input-display-scale.bin",f.input.environment.display_scale);
                binary(base+"-input-unused-first.bin",f.input.unused_first);
                const auto& eye=plan.family()->eyes[i&1];
                binary(base+"-input-eye.bin",std::array{eye.view,eye.inverse_view,eye.projection,eye.unjittered_projection,
                    eye.view_projection,eye.unjittered_view_projection,eye.inverse_view_projection});
                binary(base+"-input-range.bin",std::array{f.input.component_far_override ? 1.0f : 0.0f,f.input.component_far_override.value_or(0.0f)});
            } else {
                const auto base=(dir/(name(i)+"-native-"+std::to_string(convention))).string();
                auto c=load<decltype(f.input.component_bytes)>(base+"-component.bin");
                CHECK(read<uintptr_t>(c,0x148)==0x10002000);put(c,0x148,ref);
                std::memcpy(reinterpret_cast<void*>(call.component),c.data(),c.size());
                const auto primary=load<QuanticCullingFrustum>(base+"-primary.bin");
                std::memcpy(reinterpret_cast<void*>(call.primary_frustum),&primary,sizeof(primary));
                CHECK(scratch.complete());CHECK(scratch.result()->view==read<Matrix4>(c,0x340));
                const auto viewport=load<std::array<std::byte,0x2800>>(base+"-published-viewport.bin");
                CHECK(read<Matrix4>(viewport,0x16f0)==scratch.result()->view);
                CHECK(read<Matrix4>(viewport,0x1730)==scratch.result()->projection);
                CHECK(read<QuanticCullingFrustum>(viewport,0x13a0).values==scratch.result()->primary_frustum.values);
                const auto view=read<Matrix4>(viewport,0x16f0),projection=read<Matrix4>(viewport,0x1730);
                const auto main=read<QuanticCullingFrustum>(c,0x470);
                CHECK(scratch.matches_primary_publication(view,projection,primary,main));
                auto altered=main;altered.values[0]+=1.f;
                CHECK(!scratch.matches_primary_publication(view,projection,primary,altered));
                auto stale_view=view;stale_view[12]+=1.f;
                CHECK(!scratch.matches_primary_publication(stale_view,projection,primary,main));
                placement_fixture(f.input,scratch,static_cast<uint32_t>(i&1));
                late_eye_fixture(f.input,scratch,static_cast<uint32_t>(i&1));
            }
        }
    }
    std::cout<<(emit ? "Emitted 32 early-pose/native-source C++ records" : "Verified 64 full native builder/publication results from early-pose C++ plans")<<"; no live culling applied\n";
}
void delayed_cold_start() {
    StockColdLoad load;
    StockInactiveProbe worker{{1,2,3,4,5,6,7},8,9,10,11,12,6,{100,300,100,0},true};
    const auto tick=[&](uint32_t packets,uint32_t matrices=1,bool drained=true) {
        auto prior=worker;
        prior.witnessed=drained;
        ++worker.frame;++worker.scope;
        ++worker.before.culls;
        worker.before.queued+=packets;
        worker.before.mono+=matrices;
        return load.try_start(prior,worker);
    };
    for(auto matrices:{1u,1u,0u,2u}) CHECK(!tick(17,matrices));
    CHECK(load.baseline==17 && !load.needs_sample());
    for(int i=0;i<5;++i) load.empty(++worker.frame,worker.before);
    CHECK(load.loaded);
    const auto boot=load;
    const auto menu=worker;

    // r89 Interrogation: six menu entries, twenty after load, both initially
    // queue 17 packets. Model the later 10,800 packets / 600 culls as 18/tick.
    worker.entries=20;
    for(int i=0;i<4;++i) CHECK(!tick(17));
    CHECK(load.needs_sample() && load.pending.frame && load.baseline_entries==6);
    const auto waiting=load;
    const auto initial=worker;
    for(int i=0;i<360;++i) CHECK(!tick(17));
    CHECK(!tick(18) && !tick(18) && !tick(18));
    CHECK(tick(18) && !load.needs_sample());

    // Live dialogue changes the table from 20 to 9. Neither the previous
    // table's streak nor the worker spanning the resize is evidence.
    load=waiting;worker=initial;
    CHECK(!tick(18) && !tick(18) && !tick(18));
    const auto before_resize=worker;
    worker.entries=9;
    ++worker.frame;++worker.scope;++worker.before.culls;
    worker.before.queued+=18;++worker.before.mono;
    CHECK(!load.try_start(before_resize,worker));
    CHECK(!tick(18) && !tick(18) && !tick(18));
    CHECK(tick(18) && !load.needs_sample());

    load=waiting;worker=initial;
    CHECK(!tick(18) && !tick(18) && !tick(18));
    CHECK(!tick(18,1,false)); // no reuse of a partial streak across a failed drain
    CHECK(!tick(18) && !tick(18) && !tick(18,0));
    CHECK(tick(18,2) && !load.pending.frame);

    for(unsigned change=0;change<7;++change) {
        load=waiting;worker=initial;
        for(unsigned i=0;i<3;++i) CHECK(!tick(18));
        switch(change) {
        case 0: ++worker.frame;break;
        case 1: ++worker.id.scene;break;
        case 2: ++worker.id.visibility;break;
        case 3: ++worker.allocation;break;
        case 4: worker.entries=menu.entries;break;
        case 5: load.empty(++worker.frame,worker.before);break;
        case 6: load.entered();break;
        }
        for(unsigned i=0;i<6;++i) CHECK(!tick(18));
        CHECK(!load.pending.frame && !load.loaded);
    }

    load=waiting;worker=initial;
    for(unsigned i=0;i<StockColdLoad::retry_limit;++i) CHECK(!tick(17));
    for(unsigned i=0;i<6;++i) CHECK(!tick(18));
    CHECK(!load.needs_sample()); // a larger panel cannot renew the budget

    load=boot;worker=menu;
    for(int i=0;i<4;++i) CHECK(!tick(17));
    CHECK(!load.needs_sample()); // true return to the menu
    for(int i=0;i<6;++i) CHECK(!tick(18));
}
void visibility_lists() {
    constexpr uint64_t owner=0x2000;
    uint64_t table=0x4000;
    std::array<uint64_t,194> objects{};
    uint32_t entries=objects.size(),capacity=entries;
    bool fail_second{};
    const auto fetch=[&](uint64_t address,void* data,size_t size) {
        const uint32_t packed=2*entries+1;
        if(address==owner+0x60 && size==8) std::memcpy(data,&table,8);
        else if(address==owner+0x68 && size==4) std::memcpy(data,&packed,4);
        else if(address==owner+0x6c && size==4) std::memcpy(data,&capacity,4);
        else if(address>=table && size<=sizeof(objects) && address-table<=sizeof(objects)-size &&
            (!fail_second || address-table!=64*8))
            std::memcpy(data,objects.data()+(address-table)/8,size);
        else return false;
        return true;
    };
    const auto select=[](uint64_t object,NativeVisibilityLists::List& list) {
        if(!object) return LateListState::Inactive;
        if(object==UINT64_MAX) return LateListState::Unsupported;
        list={object,object+0x1000};
        return LateListState::Selected;
    };
    NativeVisibilityLists lists;
    CHECK(lists.collect(owner,true,fetch,select) && !lists.count);
    StockVisibilityRun run;
    StockVisibilityRun::Identity identity{1,2,3,4,owner,table,7};
    CHECK(!run.continues(identity,10,lists));
    run.confirm(identity,10);
    CHECK(run.continues(identity,11,lists) && !run.continues(identity,12,lists));
    auto stale=identity; ++stale.lifetime;
    CHECK(!run.continues(stale,11,lists));
    CHECK(run.retains_after_drop(identity,10,lists));
    {
        auto moved=identity;++moved.table;
        auto current=lists;current.table=moved.table;
        auto world=run;world.confirm(identity,10,8);
        CHECK(!world.continues(moved,10,current));
        CHECK(world.retabled(moved,10,8,current));
        CHECK(!world.retabled(moved,11,8,current) && !world.retabled(moved,10,9,current));
        CHECK(!world.retabled(moved,10,8,lists) && !world.retabled(identity,10,8,lists));
        for(auto member:{&StockVisibilityRun::Identity::lifetime,&StockVisibilityRun::Identity::scene,
                &StockVisibilityRun::Identity::visibility,&StockVisibilityRun::Identity::component,
                &StockVisibilityRun::Identity::viewport,&StockVisibilityRun::Identity::frontend}) {
            auto different=moved;++(different.*member);
            CHECK(!world.retabled(different,10,8,current));
        }
        current.count=1;CHECK(!world.retabled(moved,10,8,current));
        current.count=0;current.entries=0;CHECK(!world.retabled(moved,10,8,current));
        current=lists;current.table=moved.table;current.failure="chunk";
        CHECK(!world.retabled(moved,10,8,current));
    }
    {
        using Drain=NativeCameraWorkerDrain;
        using Step=Drain::Boundary;
        const Drain::Owner actual{1,2,3,4,owner,8,9,7,10,11};
        Drain drain(actual);
        StockInactiveProbe seen{identity,13,9,10,8,11,entries,{900,2000,800,0}};
        const StockInactiveProbe next{identity,13,14,10,8,12,entries,{901,2018,801,0}};
        StockWorldWindow window{1,13,4,owner,10};
        CHECK(window.advance(identity,13,11) && window.advance(identity,13,11) && window.advance(identity,13,12));
        CHECK(!seen.observe(drain,lists) && !seen.permits_next(next,window));
        CHECK(drain.completed(Step::PreVisibility,true));
        CHECK(drain.completed(Step::MainVisibility,true));
        CHECK(drain.begin_late(true) && drain.completed(Step::LateVisibility,true));
        CHECK(!seen.observe(drain,lists));
        CHECK(drain.completed(Step::PrimaryAppend,true) && drain.finish(actual));
        CHECK(seen.observe(drain,lists) && seen.permits_next(next,window));
        CHECK(!seen.permits_next(next,{})); // animated menu: no active world
        {
            auto sample=seen;
            const auto step=[&](StockColdLoad& load,uint32_t packets,bool valid=true,uint32_t matrices=1) {
                auto prior=sample;
                prior.witnessed=valid;
                ++sample.frame;++sample.scope;
                ++sample.before.culls;sample.before.mono+=matrices;
                sample.before.queued+=packets;
                return load.try_start(prior,sample);
            };
            StockColdLoad boot;
            for(unsigned n=0;n<5;++n) CHECK(!step(boot,17));
            CHECK(boot.baseline==17 && !boot.loaded && !boot.needs_sample());
            for(unsigned n=0;n<6;++n) CHECK(!step(boot,18)); // no load
            for(unsigned n=0;n<7;++n) {
                ++sample.before.queued;
                boot.empty(++sample.frame,sample.before);
            }
            CHECK(!boot.loaded);
            for(unsigned n=0;n<5;++n) boot.empty(++sample.frame,sample.before);
            CHECK(boot.loaded);
            auto deferred=boot;
            for(unsigned n=0;n<3;++n) CHECK(!step(deferred,18));
            CHECK(!step(deferred,18,true,0) && deferred.matrix_due);
            CHECK(step(deferred,18,true,2) && !deferred.loaded);
            auto shifted=boot;
            CHECK(!step(shifted,18,true,0));
            CHECK(!step(shifted,18,true,2));
            CHECK(!step(shifted,18,true,0));
            CHECK(step(shifted,18,true,2));
            const auto broken_streak=[&](bool gap,uint32_t packets,bool valid,uint32_t matrices) {
                auto broken=boot;
                for(unsigned n=0;n<3;++n) CHECK(!step(broken,18));
                CHECK(!step(broken,18,true,0));
                if(gap) ++sample.frame;
                return !step(broken,packets,valid,matrices) && !broken.samples && !broken.matrix_due && broken.loaded;
            };
            CHECK(broken_streak(true,18,true,2));
            CHECK(broken_streak(false,19,true,2));
            CHECK(broken_streak(false,18,false,2));
            for(unsigned m:{0u,1u,3u}) CHECK(broken_streak(false,18,true,m));
            auto returning=boot;
            for(unsigned n=0;n<5;++n) CHECK(!step(returning,17));
            CHECK(!returning.loaded);
            auto other=boot;
            ++sample.allocation;
            for(unsigned n=0;n<5;++n) CHECK(!step(other,18));
            --sample.allocation;
            for(unsigned n=0;n<6;++n) CHECK(!step(boot,n%2 ? 18 : 19)); // unstable work
            CHECK(!step(boot,0));
            for(unsigned n=0;n<3;++n) CHECK(!step(boot,18));
            CHECK(!step(boot,18,false)); // failed drain breaks the streak
            for(unsigned n=0;n<3;++n) CHECK(!step(boot,18));
            ++sample.frame;
            for(unsigned n=0;n<3;++n) CHECK(!step(boot,18));
            CHECK(step(boot,18) && !boot.loaded);
            CHECK(!step(boot,18));
        }
        auto ended=window;
        CHECK(!ended.advance(identity,13,14) && !ended.frame && !seen.permits_next(next,ended));
        ended=window;CHECK(!ended.advance(identity,14,12) && !ended.frame);
        auto changed_scene=identity;++changed_scene.scene;
        ended=window;CHECK(!ended.advance(changed_scene,13,12) && !ended.frame);
        changed_scene=identity;changed_scene.table=0;
        ended=window;CHECK(!ended.advance(changed_scene,13,12) && !ended.frame);
        auto rejected=next;
        rejected.before=seen.before;
        CHECK(!seen.permits_next(rejected,window));
        for(auto member:{&StockVisibilityRun::Progress::culls,&StockVisibilityRun::Progress::queued,
                &StockVisibilityRun::Progress::mono,&StockVisibilityRun::Progress::stereo}) {
            rejected=next;
            rejected.before.*member=member==&StockVisibilityRun::Progress::stereo ? 1 : seen.before.*member;
            CHECK(!seen.permits_next(rejected,window));
        }
        for(auto member:{&StockInactiveProbe::worker,&StockInactiveProbe::thread,&StockInactiveProbe::allocation}) {
            rejected=next;++(rejected.*member);
            CHECK(!seen.permits_next(rejected,window));
        }
        rejected=next;rejected.scope=seen.scope;CHECK(!seen.permits_next(rejected,window));
        rejected=next;++rejected.frame;CHECK(!seen.permits_next(rejected,window));
        rejected=next;rejected.id=stale;CHECK(!seen.permits_next(rejected,window));
        rejected=next;++rejected.id.table;CHECK(!seen.permits_next(rejected,window));
        rejected=next;rejected.entries=0;CHECK(!seen.permits_next(rejected,window));
        rejected=seen;++rejected.worker;CHECK(!rejected.observe(drain,lists));
        auto changed=lists;
        ++changed.table;CHECK(!seen.observe(drain,changed));
        changed=lists;changed.failure="chunk";CHECK(!seen.observe(drain,changed));
        changed=lists;changed.count=1;CHECK(!seen.observe(drain,changed));
        changed=lists;changed.entries=0;CHECK(!seen.observe(drain,changed) && !seen.permits_next(next,window));
    }
    {
        auto paused=run;
        StockVisibilityRun::Progress progress{9501,169450,3826,0};
        for(unsigned f=10;f<14;++f) {
            paused.frame=f;
            CHECK(!paused.panel_only(progress));
            CHECK(!paused.panel_only(progress)); // repeated preflight is not another frame
        }
        paused.frame=14;
        CHECK(paused.panel_only(progress) && paused.continues(identity,15,lists));
        for(auto member:{&StockVisibilityRun::Progress::culls,&StockVisibilityRun::Progress::queued,
                &StockVisibilityRun::Progress::mono,&StockVisibilityRun::Progress::stereo}) {
            auto resumed=paused;
            ++resumed.frame;
            auto next=progress;
            ++(next.*member);
            CHECK(!resumed.panel_only(next));
        }
        paused.frame=16;
        CHECK(!paused.panel_only(progress));
    }
    CHECK(!run.retains_after_drop(stale,10,lists));
    CHECK(!run.retains_after_drop(identity,11,lists));
    auto replaced=lists; ++replaced.table;
    CHECK(!run.retains_after_drop(identity,10,replaced));
    entries=0;
    CHECK(lists.collect(owner,true,fetch,select) && !run.continues(identity,11,lists));
    CHECK(!run.retains_after_drop(identity,10,lists));
    entries=capacity;
    objects[63]=1;objects[64]=2;objects[193]=3;
    CHECK(lists.collect(owner,true,fetch,select) && lists.count==3 && lists.lists[0].object==1 &&
        lists.lists[1].object==2 && lists.lists[2].object==3);
    CHECK(!run.continues(identity,11,lists));
    CHECK(run.retains_after_drop(identity,10,lists));
    CHECK(!lists.collect(owner,false,fetch,select));
    fail_second=true;
    CHECK(!lists.collect(owner,true,fetch,select) && !lists.count);
    fail_second=false;
    objects[193]=UINT64_MAX;
    CHECK(!lists.collect(owner,true,fetch,select) && !lists.count);
    for(unsigned i{};i<6;++i) objects[70+i]=3+i;
    CHECK(lists.collect(owner,true,fetch,select) && lists.count==8 && lists.lists.back().object==8);
    --capacity;
    CHECK(!lists.collect(owner,true,fetch,select));
    entries=2;
    objects[0]=1;objects[1]=2;
    CHECK(lists.collect(owner,false,fetch,select) && lists.count==2);
    table=UINT64_MAX-7;
    CHECK(!lists.collect(owner,true,fetch,select));
}
void busy_late_drop_tests() {
    using Drain=NativeCameraWorkerDrain;
    using Step=Drain::Boundary;
    const Drain::Owner owner{1,2,3,4,5,6,7,8,9,10};
    auto busy=owner;
    busy.holding_thread=314;busy.nesting=2;
    const auto begin=[&](Drain& d) {
        CHECK(d.completed(Step::PreVisibility,true) && d.completed(Step::MainVisibility,true));
    };
    const auto returning=[&](Drain& d) {
        begin(d);
        CHECK(d.begin_busy_late_drop(busy) && !d.drained());
        CHECK(d.completed(Step::LateVisibility,true) && !d.discard_unmatched_append(owner));
    };
    const auto appended=[&](Drain& d) {
        returning(d);
        CHECK(d.completed(Step::PrimaryAppend,true) && !d.drained());
    };
    Drain early(owner);
    CHECK(!early.begin_busy_late_drop(busy) && !early.discard_busy_late(owner));
    const auto invalid_entry=[&](Drain::Owner entry) {
        Drain d(owner);begin(d);
        CHECK(!d.begin_busy_late_drop(entry) && !d.drained());
    };
    invalid_entry(owner);
    auto other=busy;++other.camera_lifetime;invalid_entry(other);
    other=busy;++other.worker;invalid_entry(other);
    other=busy;++other.cpu_frame;invalid_entry(other);
    other=busy;other.fast=true;invalid_entry(other);

    Drain missing_late(owner);begin(missing_late);
    CHECK(missing_late.begin_busy_late_drop(busy) && !missing_late.completed(Step::PrimaryAppend,true));
    Drain busy_return(owner);begin(busy_return);
    CHECK(busy_return.begin_busy_late_drop(busy) && !busy_return.completed(Step::LateVisibility,false));
    Drain missing_append(owner);returning(missing_append);
    CHECK(!missing_append.discard_busy_late(owner));
    Drain busy_append(owner);returning(busy_append);
    CHECK(!busy_append.completed(Step::PrimaryAppend,false));
    Drain wrong_owner(owner);appended(wrong_owner);
    other=owner;++other.scene;
    CHECK(!wrong_owner.discard_busy_late(other) && !wrong_owner.discard_busy_late(owner));
    Drain busy_outer(owner);appended(busy_outer);
    CHECK(!busy_outer.discard_busy_late(busy) && !busy_outer.discard_busy_late(owner));
    Drain never_issue(owner);appended(never_issue);
    CHECK(!never_issue.finish(owner) && !never_issue.drained());
    Drain drop(owner);appended(drop);
    CHECK(drop.discard_busy_late(owner) && !drop.drained() && !drop.discard_busy_late(owner));
    // The Hostage, r122d schedule 1050. Ownership never changed but the
    // main return had a nested lock and no outstanding visibility jobs.
    auto main_lock=owner;
    main_lock.cpu_frame=5913;main_lock.holding_thread=24280;main_lock.nesting=2;
    auto expected=main_lock;
    expected.holding_thread=expected.nesting=0;
    const auto locked_main=[&](Drain& d) {
        CHECK(d.completed(Step::PreVisibility,true) && d.defer_locked_main(main_lock) && !d.drained());
    };
    for(bool still_locked:{false,true}) {
        Drain d(expected);locked_main(d);
        CHECK(d.begin_deferred_late_drop(still_locked ? main_lock : expected));
        CHECK(still_locked ? d.defer_locked_late(main_lock) : d.completed(Step::LateVisibility,true));
        CHECK(d.completed(Step::PrimaryAppend,true) && d.discard_busy_late(expected));
        CHECK(!d.drained() && !d.discard_busy_late(expected) && !d.finish(expected));
    }
    Drain skip_pre(expected);
    CHECK(!skip_pre.defer_locked_main(main_lock));
    Drain skip_late(expected);locked_main(skip_late);
    CHECK(!skip_late.completed(Step::PrimaryAppend,true));
    Drain cannot_arm(expected);locked_main(cannot_arm);
    CHECK(!cannot_arm.begin_late(true) && !cannot_arm.drained());
    Drain reject_append(expected);locked_main(reject_append);
    CHECK(reject_append.begin_deferred_late_drop(expected) && reject_append.completed(Step::LateVisibility,true) &&
        !reject_append.completed(Step::PrimaryAppend,false) && !reject_append.discard_busy_late(expected));
    for(int i=0;i<7;++i) {
        auto bad=main_lock;
        if(i==0) bad.jobs=1;
        if(i==1) ++bad.worker;
        if(i==2) ++bad.cpu_frame;
        if(i==3) ++bad.camera_lifetime;
        if(i==4) bad.holding_thread=0;
        if(i==5) bad.nesting=0;
        if(i==6) bad.fast=true;
        Drain at_main(expected),at_late(expected);
        CHECK(at_main.completed(Step::PreVisibility,true) && !at_main.defer_locked_main(bad));
        locked_main(at_late);
        CHECK(!at_late.begin_deferred_late_drop(bad) && !at_late.begin_deferred_late_drop(expected));
    }
    // Partners r97, frame 93891: unarmed busy entry, late return with
    // jobs=0 holder=15268 nesting=1, followed by two clean returns.
    auto held=owner;held.holding_thread=15268;held.nesting=1;
    const auto deferred=[&](Drain& d) {
        begin(d);
        CHECK(d.begin_busy_late_drop(busy) && d.defer_locked_late(held) && !d.drained());
    };
    Drain partners(owner);deferred(partners);
    CHECK(partners.completed(Step::PrimaryAppend,true) && partners.discard_busy_late(owner) &&
        !partners.drained() && !partners.discard_busy_late(owner));
    Drain armed(owner);begin(armed);
    CHECK(armed.begin_late(true) && !armed.defer_locked_late(held) && !armed.drained());
    Drain held_no_append(owner);deferred(held_no_append);
    CHECK(!held_no_append.discard_busy_late(owner));
    Drain held_append(owner);deferred(held_append);
    CHECK(!held_append.completed(Step::PrimaryAppend,false) && !held_append.discard_busy_late(owner));
    Drain held_outer(owner);deferred(held_outer);
    CHECK(held_outer.completed(Step::PrimaryAppend,true) && !held_outer.discard_busy_late(held));
    Drain held_issue(owner);deferred(held_issue);
    CHECK(held_issue.completed(Step::PrimaryAppend,true) && !held_issue.finish(owner) && !held_issue.drained());
    for(int i=0;i<5;++i) {
        auto bad=held;
        if(i==0) bad.jobs=1;
        if(i==1) ++bad.worker;
        if(i==2) bad.holding_thread=0;
        if(i==3) bad.nesting=0;
        if(i==4) ++bad.camera_lifetime;
        Drain invalid(owner);begin(invalid);
        CHECK(invalid.begin_busy_late_drop(busy) && !invalid.defer_locked_late(bad) &&
            !invalid.completed(Step::PrimaryAppend,true) && !invalid.discard_busy_late(owner));
    }
    Drain fresh(owner);begin(fresh);
    CHECK(fresh.begin_late(true) && fresh.completed(Step::LateVisibility,true) &&
        fresh.completed(Step::PrimaryAppend,true) && fresh.finish(owner) && fresh.drained());
}
void tests() {
    busy_late_drop_tests();
    delayed_cold_start();
    visibility_lists();
    NativeCameraCullingPlan plan;NativeCullingScratch scratch;
    CHECK(!plan.family() && !plan.input() && !plan.prepare_math(0,scratch));
    for(size_t n{};n<32;++n) {
        auto f=native_culling_fixture(n);const auto original=f.input;
        const auto prepared=plan.prepare(f.input,f.mapping);
        if(!prepared) {
            QuanticPacketSource decoded;PrivateCameraFamily family;std::array<XrFovf,2> fovs;
            const auto decode=decode_quantic_renderer_sources(f.input.renderer_sources,f.input.source.cpu_frame,decoded);
            const auto current=prepare_private_current_family(*f.input.pose,f.mapping,decoded.current,family,fovs);
            std::cerr<<"case="<<n<<" input="<<valid_native_culling_input(f.input)<<" decode="<<int(decode)<<" family="<<int(current);
            for(const auto& e:family.eyes) {
                NativeCullingScratch s;
                std::cerr<<" scratch="<<s.prepare(f.input.component_bytes,f.input.settings_bytes,e,f.input.component_far_override);
                const auto p=glm::make_mat4(e.projection.data()),v=glm::make_mat4(e.view.data()),ivp=glm::make_mat4(e.inverse_view_projection.data());
                const auto inverse_error=p*v*ivp-glm::mat4{1};float maximum{};
                for(size_t i{};i<16;++i) maximum=std::max(maximum,std::abs(glm::value_ptr(inverse_error)[i]));
                std::cerr<<" inverse_error="<<maximum;
            }
            std::cerr<<'\n';
        }
        CHECK(prepared);CHECK(plan.matches(f.input));CHECK(!plan.prepare_math(2,scratch));
        for(uint32_t eye{};eye<2;++eye) {
            const auto& e=plan.family()->eyes[eye];
            auto original=f.input.renderer_sources;
            original[4]=e.view;
            StockRenderBank::History last{7,eye,8,original[0],original[1],f.input.renderer_sources[4]};
            for(size_t scenario{};scenario<5;++scenario) {
                auto previous=last;
                if(scenario==1) previous.eye^=1;
                if(scenario==2) ++previous.cut;
                if(scenario==3) --previous.frame;
                auto bank=StockRenderBank::make(original,eye,e.unjittered_projection,e.projection,
                    7,10,scenario==4 ? nullptr : &previous);
                QuanticPacketSource decoded;
                CHECK(decode_quantic_renderer_sources(bank.after,10,decoded)==QuanticPacketResult::Matched);
                CHECK(decoded.current.view==e.view && decoded.current.projection==e.unjittered_projection);
                CHECK(decoded.previous.view==(scenario ? e.view : last.view));
                CHECK(decoded.previous.projection==(scenario ? e.unjittered_projection : last.projection));
                NativeCameraPreparedState state;
                state.early_culling_input=std::make_shared<const NativeCameraCullingInput>(*plan.input());
                state.applied_placement_eye=eye;
                state.applied_render_projections=std::array{e.projection,e.unjittered_projection};
                state.render_sources_before_culling=bank.before;
                state.packet_sources=bank.after;
                state.stock_bank=bank;
                CHECK(state.rendering_sources_verified());
                state.packet_sources[5][0]+=.05f;
                CHECK(!state.rendering_sources_verified());
            }
        }
        for(uint32_t eye{};eye<2;++eye) CHECK(plan.prepare_math(eye,scratch));
        const auto local=glm::make_mat4(plan.family()->eyes[0].inverse_view_delta.data());
        const auto expected=glm::inverse(local)*glm::make_mat4(f.input.renderer_sources[4].data());
        for(size_t i{};i<16;++i) CHECK(std::abs(plan.family()->eyes[0].view[i]-glm::value_ptr(expected)[i])<0.0001f);
        auto alias=std::make_shared<CameraRenderPose>(*f.input.pose);f.input.pose=alias;
        CHECK(plan.prepare(f.input,f.mapping));alias->relative_poses[0].position.x+=1;
        CHECK(!plan.matches(f.input) && same_camera_render_pose(*plan.input()->pose,*original.pose));
        f.input=original;CHECK(plan.prepare(f.input,f.mapping));
        NativeCameraPreparation native{f.input.source,f.input.preparation,f.input.thread,f.input.pose,{}};
        native.state.component=f.input.component;native.state.settings=f.input.settings;
        const auto& applied=plan.family()->eyes[0];
        native.state.applied_placement_eye=0;native.state.native_view=applied.view;
        native.state.applied_render_projections=std::array{applied.projection,applied.unjittered_projection};
        CHECK(plan.matches_applied_render(native,0) && !plan.matches_applied_render(native,1));
        PrivateSsrRayConstants source{}, reset{};
        const auto& projection=plan.family()->authored.projection;
        put(source,0,projection);
        put(source,256,matrix(glm::inverse(glm::make_mat4(projection.data()))));
        put(source,816,std::array{1920u,1080u});
        put(source,832,std::array{960u,540u});
        put(source,872,std::array{960u,540u});
        put(source,856,1u);put(source,928,1u);
        const bool ray_projection_supported=projection[0]>0.f && projection[5]>0.f;
        CHECK(plan.prepare_ssr_ray_reset(native,0,source,reset)==ray_projection_supported);
        if(ray_projection_supported) CHECK(read<Matrix4>(reset,0)==applied.unjittered_projection);
        CHECK(!plan.prepare_ssr_ray_reset(native,1,source,reset));
        put(source,0,plan.family()->authored_jittered_projection);
        if(plan.family()->authored_jittered_projection != projection)
            CHECK(!plan.prepare_ssr_ray_reset(native,0,source,reset));
        put(source,0,projection);
        (*native.state.applied_render_projections)[1][8]+=.01f;
        CHECK(!plan.matches_applied_render(native,0));
        CHECK(!plan.prepare_ssr_ray_reset(native,0,source,reset));
        native.state.applied_render_projections=std::array{applied.projection,applied.unjittered_projection};
        native.state.native_view[12]+=.01f;
        CHECK(!plan.matches_applied_render(native,0));
        PreparedQuanticFrame frame;frame.identity={f.input.source.cpu_frame,f.input.source.camera_lifetime,f.input.pose->sequence};
        const std::array<uint32_t,2> records{0,1};
        const std::array branches{QuanticProjectionBranch::Jittered,QuanticProjectionBranch::Unjittered};
        for(size_t eye{};eye<2;++eye) {
            const auto& e=plan.family()->eyes[eye];auto& v=frame.eyes[eye].viewport;v.resize(800);
            put(v,0,e.view_projection);put(v,256,e.view);put(v,400,e.unjittered_view_projection);put(v,656,e.view);
        }
        CHECK(plan.matches_viewports(frame,records,branches));
        frame.eyes[0].viewport[3]^=std::byte{0x80};CHECK(!plan.matches_viewports(frame,records,branches));
        frame.eyes[0].viewport[3]^=std::byte{0x80};
        CHECK(!plan.matches_viewports(frame,std::array<uint32_t,2>{0,0},branches));
        for(auto branch:branches) {
            for(size_t eye{};eye<2;++eye) {
                const auto& e=plan.family()->eyes[eye];auto& p=frame.eyes[eye].passes;
                p.assign(1,std::vector<std::byte>(4096));
                const bool jittered=branch==QuanticProjectionBranch::Jittered;
                put(p[0],0,jittered ? e.view_projection : e.unjittered_view_projection);put(p[0],64,e.unjittered_view_projection);
                put(p[0],128,e.view);put(p[0],192,e.inverse_view);put(p[0],256,e.projection);
                put(p[0],1280,jittered ? e.projection : e.unjittered_projection);put(p[0],1408,e.unjittered_projection);
                put(p[0],1536,jittered ? e.inverse_view_projection : matrix(glm::inverse(glm::make_mat4(e.unjittered_view_projection.data()))));
            }
            CHECK(plan.matches_passes(frame,branch));
            frame.eyes[0].passes[0][1536+3]^=std::byte{0x80};CHECK(!plan.matches_passes(frame,branch));
            frame.eyes[0].passes[0][1536+3]^=std::byte{0x80};
            frame.eyes[1].passes.push_back(frame.eyes[1].passes[0]);CHECK(!plan.matches_passes(frame,branch));
        }
        ++frame.identity.pose_sequence;CHECK(!plan.matches_viewports(frame,records,branches));
        plan.reset();CHECK(!plan.prepare_math(0,scratch));
    }
    for(int n{};n<37;++n) {
        auto f=native_culling_fixture();
        auto pose=std::make_shared<CameraRenderPose>(*f.input.pose);f.input.pose=pose;
        switch(n) {
        case 0:f.input.source.camera_lifetime=0;break;case 1:f.input.source.selection=1;break;
        case 2:f.input.source.cpu_frame=0;break;case 3:f.input.source.backend=0;break;
        case 4:f.input.preparation=0;break;case 5:f.input.thread=0;break;case 6:f.input.component=0;break;
        case 7:f.input.settings=0;break;case 8:++f.input.primary_frustum;break;case 9:++f.input.display.camera;break;
        case 10:f.input.pose.reset();break;case 11:pose->schedule=0;break;case 12:pose->space_epoch=0;break;
        case 13:pose->flags=0;break;case 14:f.input.native_stereo=1;break;case 15:f.input.alternate=1;break;
        case 16:f.input.settings_bytes[0x83]=std::byte{1};break;case 17:f.input.component_bytes[0x450]=std::byte{1};break;
        case 18:f.input.component_bytes[0x192]=std::byte{2};break;case 19:f.input.component_far_override=0.01f;break;
        case 20:f.input.original_aspect=0;break;case 21:f.input.original_vertical_fov=std::numeric_limits<float>::quiet_NaN();break;
        case 22:f.input.renderer_sources[1][0]+=1;break;case 23:f.mapping.basis[12]=1;break;
        case 24:f.mapping.world_units_per_meter=0;break;
        case 25:f.input.environment={};break;
        case 26:f.input.environment.display+=8;break;
        case 27:f.input.environment.module=0;break;
        case 28:f.input.environment.identity[0]=2;break;
        case 29:f.input.environment.identity[12]=1;break;
        case 30:f.input.environment.display_scale=0;break;
        case 31:f.input.environment.display_scale=std::numeric_limits<float>::infinity();break;
        case 32:f.input.environment.display=0;break;
        case 33:f.input.environment.component_far_override=37;break;
        case 34:f.input.environment.display=UINT64_MAX-7;break;
        case 35:f.input.environment.module=UINT64_MAX-0xfff;break;
        case 36:++f.input.culling_return;break;
        }
        CHECK(!plan.prepare(f.input,f.mapping) && !plan.family() && !plan.input());
    }
    auto f=native_culling_fixture();f.mapping.projection=CameraProjectionPolicy::PreserveAuthored;
    CHECK(plan.prepare(f.input,f.mapping));
    f.mapping.basis[0]*=2;CHECK(!plan.prepare(f.input,f.mapping));
    std::cout<<"Early native culling plan: owned pose/source/mapping/isolation and GPU-byte rejection checks pass; no visibility/GPU admission\n";
}
}
int main(int argc,char** argv) {
    if(argc==1) tests();
    else if(argc==3 && std::string{argv[1]}=="--emit") original_code_fixture(argv[2],true);
    else if(argc==3 && std::string{argv[1]}=="--verify") original_code_fixture(argv[2],false);
    else if(argc==4 && std::string{argv[1]}=="--emit-native") original_code_fixture(argv[3],true,argv[2]);
    else if(argc==4 && std::string{argv[1]}=="--verify-native") original_code_fixture(argv[3],false,argv[2]);
    else return 2;
}
