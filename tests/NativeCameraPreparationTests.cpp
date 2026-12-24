#include "engine/NativeCameraPreparation.hpp"
#include "engine/NativeCameraPreparationCall.hpp"
#include "engine/NativeCameraCallbackLifetime.hpp"
#include "engine/NativeCameraFrameExit.hpp"
#include "engine/NativeCameraQueue.hpp"
#include "engine/NativeCameraVisibility.hpp"
#include "runtime/CameraRenderIdentity.hpp"
#include "fixtures/NativeCullingInputFixture.hpp"

#include <cstdlib>
#include <algorithm>
#include <fstream>
#include <iostream>
#include <limits>
#include <thread>
#include <atomic>
#include <future>
#include <chrono>
#include <string>
#include <glm/gtc/type_ptr.hpp>

using namespace detroitvr;
using Identity=NativeCameraOwnership::Identity;
using Bytes=std::array<std::byte,stereo::kQuanticCameraPacketSize>;
#define CHECK(x) do {if(!(x)) {std::cerr<<"FAILED "<<__LINE__<<": " #x "\n";std::exit(1);}} while(0)
CameraRenderPose pose() {
    std::array<XrView,2> views{};
    for (size_t i{};i<2;++i) {
        views[i].type=XR_TYPE_VIEW; views[i].pose.orientation.w=1;
        views[i].pose.position.x=i==0 ? -.032f : .032f;
        views[i].fov={-.8f,.8f,.7f,-.7f};
    }
    CameraRenderPose result;
    CHECK(make_camera_render_pose(1,1,1,123456,XR_VIEW_STATE_POSITION_VALID_BIT|XR_VIEW_STATE_ORIENTATION_VALID_BIT,
        views,XrPosef{{0,0,0,1},{0,0,0}},result));
    return result;
}
Bytes packet() {
    Bytes result{};glm::mat4 p{0};p[0][0]=1.4f;p[1][1]=2.5f;p[2][3]=-1;p[3][2]=.1f;
    for (size_t at:{0x50,0x110,0x190,0x210}) std::memcpy(result.data()+at,glm::value_ptr(p),64);
    glm::mat4 identity{1}; for (size_t at:{0x290,0x350,0x3d0}) std::memcpy(result.data()+at,glm::value_ptr(identity),64);
    const uint32_t frame=23444;std::memcpy(result.data()+0x28,&frame,4);result[0x4b]=std::byte{1};
    return result;
}
NativeCameraPreparedState state(const Bytes& bytes) {
    NativeCameraPreparedState s;s.component=300;s.settings=400;
    for (size_t n{};n<s.packet_sources.size();++n) std::memcpy(s.packet_sources[n].data(),bytes.data()+s.packet_offsets[n],64);
    // Deliberately distinct culling view: matching +16F0 instead of the true
    // +1D0 packet producer would reject the right source or accept a wrong one.
    s.native_view=s.packet_sources[4];s.native_view[12]=11;
    s.native_projection=s.component_projection=s.packet_sources[0];s.alternate_projection=s.component_projection;
    s.component_frustum[0]=1;s.primary_frustum[0]=2;
    return s;
}
struct DisplayMemory {
    static constexpr uint64_t base=0x140000000, display=0x200000000, frontend=0x200010000,
        layer_ref=0x200020000, layer=0x200021000, list_ref=0x200022000, list=0x200023000,
        viewport_ref=0x200024000, camera=0x200025000, other_ref=0x200028000, other=0x200029000,
        layers=0x200032000, viewports=0x200033000, frame_array=0x200034000, frame_values=0x200035000,
        component_ref=0x200036000, component=0x200037000, other_component_ref=0x200038000, other_component=0x200039000;
    std::map<uint64_t,std::vector<std::byte>> regions;
    uint64_t unreadable{};
    std::vector<uint64_t> reads;
    DisplayMemory() {
        regions[base+0x2a10158].resize(8);
        for(auto address:{display,frontend,layer_ref,layer,list_ref,list,viewport_ref,camera,
            other_ref,other,layers,viewports,frame_array,frame_values,component_ref,component,other_component_ref,other_component})
            regions[address].resize(address==camera || address==other ? 0x2800 : address==display ? 0x2000 : 0x1000);
        put(base+0x2a10158,display);put(display+0x13f0,frontend);put(display+0x1638,uint32_t{77});
        put(display+0x13f8,layer_ref);put(layer_ref+0x30,layer);put(layer+0x6f,uint8_t{1});
        put(layer+0x40,list_ref);put(list_ref+0x30,list);put(list+0x40,uint8_t{1});
        put(list_ref,uint32_t{0x20000000}); // Original 2C7D42/2C7D62 cached-pointer branch.
        array(frontend+0x20,layers,{0x300000000,layer});
        // Disabled entry comes first: selecting the first pointer is wrong.
        array(list+0x30,viewports,{other_ref,viewport_ref});
        put(viewport_ref+0x30,camera);put(other_ref+0x30,other);
        put(camera,base+0x1da6468);put(other,base+0x1da6468);
        put(camera+0x1a58,uint32_t{1});put(other+0x1a58,uint32_t{0});
        put(camera+0x1a80,component_ref);put(other+0x1a80,other_component_ref);
        put(component_ref,uint32_t{0x20300012});put(component_ref+0x30,component);
        put(other_component_ref,uint32_t{0x20300012});put(other_component_ref+0x30,other_component);
        array(frame_array,frame_values,{other,camera});
    }
    template<class T> void put(uint64_t address,T value) {
        auto it=regions.upper_bound(address);CHECK(it!=regions.begin());--it;
        CHECK(address-it->first<=it->second.size() && sizeof(T)<=it->second.size()-(address-it->first));
        std::memcpy(it->second.data()+address-it->first,&value,sizeof(T));
    }
    void array(uint64_t header,uint64_t data,std::initializer_list<uint64_t> values) {
        put(header,data);put(header+8,uint32_t(values.size()*2+1));put(header+12,uint32_t(values.size()));
        for(auto value:values) {put(data,value);data+=8;}
    }
    std::optional<NativeDisplayCamera> observe(uint64_t image=base) {
        return read_native_display_camera(image,frontend,frame_array,[&](uint64_t address,void* out,size_t size) {
            reads.push_back(address);
            if(unreadable && address<=unreadable && unreadable-address<size) return false;
            auto it=regions.upper_bound(address);if(it==regions.begin()) return false;--it;
            if(address-it->first>it->second.size() || size>it->second.size()-(address-it->first)) return false;
            std::memcpy(out,it->second.data()+address-it->first,size);return true;
        });
    }
};
void primary_display_tests() {
    using M=DisplayMemory;
    M memory;const auto original=memory.regions;
    const auto observed=memory.observe();CHECK(observed);
    CHECK(observed->display==M::display && observed->layer_reference==M::layer_ref && observed->layer==M::layer &&
        observed->list_reference==M::list_ref && observed->list==M::list && observed->viewport_reference==M::viewport_ref &&
        observed->frame_cameras==M::frame_array && observed->matches(M::frontend,M::camera,77) &&
        observed->component_reference==M::component_ref && observed->component==M::component);
    CHECK(memory.regions==original); // No loader, mutation, or native call.
    CHECK(!observed->matches(M::frontend,M::other,77));CHECK(!observed->matches(M::frontend,M::camera,78));
    for(unsigned bad=0;bad<27;++bad) {
        M m;
        switch(bad) {
        case 0:m.put(M::display+0x13f0,M::frontend+8);break;
        case 1:m.put(M::display+0x13f8,uint64_t{});break;
        case 2:m.unreadable=M::layer_ref+0x30;break;
        case 3:m.put(M::layer_ref+0x30,uint64_t{});break;
        case 4:m.put(M::layer+0x6f,uint8_t{});break;
        case 5:m.put(M::list_ref,uint32_t{});break;
        case 6:m.put(M::list+0x40,uint8_t{});break;
        case 7:m.array(M::frontend+0x20,M::layers,{M::layer,M::layer});break;
        case 8:m.array(M::frontend+0x20,M::layers,{uint64_t{123}});break;
        case 9:m.put(M::list+0x38,uint32_t{514});m.put(M::list+0x3c,uint32_t{257});break;
        case 10:m.put(M::list+0x3c,uint32_t{1});break;
        case 11:m.put(M::viewport_ref+0x30,uint64_t{});break;
        case 12:m.put(M::camera+0x1a58,uint32_t{});break;
        case 13:m.put(M::camera+0x1a58,uint32_t{0x20001});break;
        case 14:m.put(M::other+0x1a58,uint32_t{1});break;
        case 15:m.put(M::camera,uint64_t{0x140010000});break;
        case 16:m.array(M::frame_array,M::frame_values,{M::other});break;
        case 17:m.array(M::frame_array,M::frame_values,{M::camera,M::camera});break;
        case 18:m.unreadable=M::camera+0x1a58;break;
        case 19:m.put(M::frame_array,UINT64_MAX-4);break;
        case 20:m.put(M::camera+0x1a80,uint64_t{});break;
        case 21:m.unreadable=M::camera+0x1a80;break;
        case 22:m.put(M::component_ref,uint32_t{});break;
        case 23:m.put(M::component_ref+0x30,uint64_t{});break;
        case 24:m.unreadable=M::component_ref+0x30;break;
        case 25:m.put(M::other+0x1a58,uint32_t{1});m.put(M::other_component_ref,uint32_t{});break;
        case 26:m.put(M::other+0x1a58,uint32_t{1});m.unreadable=M::other+0x1a80;break;
        }
        CHECK(!m.observe());
    }
    CHECK(!memory.observe(UINT64_MAX-1));
    M placeholder;placeholder.put(M::other+0x1a58,uint32_t{0x22dd});placeholder.put(M::other+0x1a80,uint64_t{});
    CHECK(placeholder.observe()==observed);
    placeholder.array(M::list+0x30,M::viewports,{M::viewport_ref,M::other_ref});
    CHECK(placeholder.observe()==observed);
    placeholder.put(M::component_ref+0x30,M::other_component);
    CHECK(placeholder.observe() && placeholder.observe()!=observed); // Same viewport, different component.
    // These are direct +30 dereferences in the pinned constructor/collector,
    // not the conditional resolver used for the layer's viewport-list resource.
    for(uint32_t layer_flags:{0u,0x200000u,0x20000000u,0x20200000u})
        for(uint32_t viewport_flags:{0u,0x200000u,0x20000000u,0x20200000u}) {
            M m;m.put(M::layer_ref,layer_flags);m.put(M::viewport_ref,viewport_flags);
            const auto before=m.regions;CHECK(m.observe());CHECK(m.regions==before);
        }
    for(uint32_t list_flags:{0u,0x200000u}) {
        M m;m.put(M::list_ref,list_flags);CHECK(!m.observe());
        CHECK(std::find(m.reads.begin(),m.reads.end(),M::list_ref+0x30)==m.reads.end());
    }
    M additional_flags;additional_flags.put(M::list_ref,uint32_t{0x20200000});CHECK(additional_flags.observe());
    M other_frame;other_frame.put(M::display+0x1638,uint32_t{78});
    CHECK(other_frame.observe()!=observed); // Rechecking after preparation detects a changed frame.
    std::cout<<"Native primary-display roots, unique viewport membership, bounded/resident reads and rejection tests passed\n";
}
void display_original_cases(const char* path) {
    using M=DisplayMemory;
    std::ifstream input(path);std::string header;CHECK(input>>header);CHECK(header=="DetroitNativeDisplay1");
    unsigned role{},cache{},reference{},resolved{};uint32_t flags{};size_t count{};
    while(input>>role) {
        CHECK(input>>flags>>cache>>reference>>resolved);
        CHECK(count<32 && role<3 && cache<=1 && reference<=1 && resolved<=1);
        M m;const auto ref=role==0 ? M::layer_ref : role==1 ? M::list_ref : M::viewport_ref;
        m.put(ref,flags);
        if(!cache) m.put(ref+0x30,uint64_t{});
        if(!reference) {
            CHECK(role!=2);
            m.put(role==0 ? M::display+0x13f8 : M::layer+0x40,uint64_t{});
        }
        CHECK(bool(m.observe())==bool(resolved));++count;
    }
    CHECK(input.eof() && count==32);
    std::cout<<"Original native reference/C++ primary-display comparisons="<<count<<"\n";
}
void worker_drain_tests() {
    using Drain=NativeCameraWorkerDrain;
    using Point=Drain::Boundary;
    for(bool fast:{false,true}) {
        for(unsigned failure{};failure<17;++failure) {
            Drain::Owner owner{1,2,3,4,5,6,7,8,9,100,0,0,0,fast};
            if(failure==1) owner.holding_thread=321;
            Drain drain(owner);
            CHECK(!drain.drained());
            if(failure==2) drain.completed(Point::PrimaryAppend,true);
            drain.completed(Point::PreVisibility,failure!=3);
            if(failure==4) drain.completed(Point::PreVisibility,true);
            if((!fast && failure!=5) || (fast && failure==5))
                drain.completed(Point::MainVisibility,true);
            if(!fast || (fast && failure>=12)) {
                if(failure==12) drain.completed(Point::LateVisibility,true);
                if(failure!=13) drain.begin_late(failure!=14);
                if(failure!=15) drain.completed(Point::LateVisibility,failure!=16);
            }
            if(failure!=6) drain.completed(Point::PrimaryAppend,failure!=7);
            CHECK(!drain.drained()); // Even the primary append still runs inside the root.
            if(failure==8) ++owner.worker;
            if(failure==9) ++owner.camera_lifetime;
            if(failure==10) ++owner.nesting;
            if(failure==11) drain.reject();
            CHECK(drain.finish(owner)==(failure==0));
            CHECK(drain.drained()==(failure==0));
            drain.reject();
            CHECK(!drain.drained() && !drain.finish(owner));
        }
    }
}
void callback_lifetime_tests() {
    worker_drain_tests();
    NativeCameraCallbackLifetime gate;
    CHECK(!gate.borrow().owns_lock());CHECK(gate.start());CHECK(!gate.start());
    auto borrowed=gate.borrow();CHECK(borrowed.owns_lock());
    std::promise<void> retiring;
    std::atomic_bool owner_alive{true};
    auto stop=std::async(std::launch::async,[&] {
        gate.reject();retiring.set_value();
        auto drained=gate.retire();
        owner_alive=false;
    });
    retiring.get_future().wait();
    CHECK(!gate.borrow().owns_lock());CHECK(!gate.start());
    CHECK(stop.wait_for(std::chrono::milliseconds(20))==std::future_status::timeout);
    CHECK(owner_alive.load());
    borrowed.unlock();stop.get();CHECK(!owner_alive.load());CHECK(!gate.borrow().owns_lock());
    // A failed observation may retire access from inside its own lease, but
    // must leave draining to the outside owner (no recursive exclusive lock).
    NativeCameraCallbackLifetime failed;CHECK(failed.start());
    {auto lease=failed.borrow();CHECK(lease.owns_lock());failed.reject();CHECK(!failed.borrow().owns_lock());}
    CHECK(failed.retire().owns_lock());CHECK(!failed.start());
}
void outer_preparation_tests() {
    for(uint8_t mode:{uint8_t{0},uint8_t{1}}) {
        NativeCameraPreparationCall call(20,400,7);
        CHECK(call.enter(20,400,300,7,mode));
        CHECK(!call.component());
        CHECK(call.returned(20,400,300,7) && call.component()==300);
    }
    for(unsigned scenario{};scenario<14;++scenario) {
        NativeCameraPreparationCall call(20,400,7);
        CHECK(!call.culling_complete());
        if(scenario!=1)CHECK(call.enter(20,400,300,7,0));
        if(scenario==2)CHECK(call.returned(20,400,300,7));
        uint64_t camera=20,settings=400,component=300,thread=7;
        uint8_t stereo{},alternate{};
        if(scenario==3)component=0;
        if(scenario==4)settings=401;
        if(scenario==5)component=301;
        if(scenario==6)thread=8;
        if(scenario==7)stereo=1;
        if(scenario==8)alternate=1;
        if(scenario==9)CHECK(!call.returned_culling(camera,settings,component,thread));
        const bool entered=call.enter_culling(camera,settings,component,thread,stereo,alternate);
        CHECK(entered==(scenario==0 || scenario>=10));
        if(scenario==10)CHECK(!call.enter_culling(camera,settings,component,thread,stereo,alternate));
        if(scenario==11)thread=8;
        const bool returned=call.returned_culling(camera,settings,component,thread);
        CHECK(returned==(scenario==0 || scenario>=12));
        if(scenario==12)CHECK(!call.returned_culling(camera,settings,component,thread));
        if(scenario==13)CHECK(!call.enter_culling(camera,settings,component,thread,stereo,alternate));
        CHECK(call.culling_complete()==(scenario==0));
        if(scenario==0) {
            CHECK(!call.component());
            CHECK(call.returned(20,400,300,7) && call.component()==300);
        }
    }
    // Actual native calls leave an unrelated volatile value in RCX. It must
    // never replace the viewport identity owned by the enclosing call.
    for(uint64_t first:{uint64_t{},uint64_t{1},UINT64_MAX,uint64_t{400+0x1210}}) {
        NativeCameraPreparationCall call(20,400,7);
        CHECK(call.enter(20,400,300,7,0) && call.camera()==20);
        CHECK(call.enter_culling(first,400,300,7,0,0));
        CHECK(call.returned_culling(first,400,300,7) && call.culling_complete() && call.camera()==20);
        CHECK(call.returned(20,400,300,7));
    }
    for(unsigned scenario{};scenario<13;++scenario) {
        NativeCameraPreparationCall call(scenario==1 ? 0 : 20,400,7);
        CHECK(!call.component());
        auto camera=uint64_t{20},settings=uint64_t{400},component=uint64_t{300},thread=uint64_t{7};
        uint8_t mode{};
        switch(scenario) {
        case 2: camera=21; break;
        case 3: settings=401; break;
        case 4: component=0; break;
        case 5: thread=8; break;
        case 6: mode=2; break;
        case 7: CHECK(!call.returned(camera,settings,component,thread)); break;
        }
        const bool entered=call.enter(camera,settings,component,thread,mode);
        CHECK(entered==(scenario==0 || scenario>=8));
        CHECK(!call.component());
        if(scenario==8)CHECK(!call.enter(camera,settings,component,thread,mode));
        if(scenario==9)component=301;
        if(scenario==10)thread=8;
        if(scenario==11)camera=21;
        const bool returned=call.returned(camera,settings,component,thread);
        CHECK(returned==(scenario==0 || scenario==12));
        if(scenario==12)CHECK(!call.returned(camera,settings,component,thread));
        CHECK(call.component().has_value()==(scenario==0));
    }
    NativeCameraPreparations journal;
    Identity frame{};frame.frontend=1;frame.allocation=2;frame.frame_scope=3;frame.backend=4;frame.cpu_frame=23444;
    auto owner=frame;owner.camera=20;owner.camera_lifetime=21;
    auto bytes=packet();auto native=state(bytes);
    CHECK(journal.begin_frame(frame,7,nullptr));
    auto ticket=journal.begin_camera(owner,7);CHECK(ticket.sequence);
    NativeCameraPreparationCall call(owner.camera,native.settings,7);
    CHECK(call.enter(owner.camera,native.settings,native.component,7,0));
    CHECK(!journal.find(owner));
    CHECK(call.returned(owner.camera,native.settings,native.component,7));
    CHECK(call.component()==native.component && !journal.find(owner));
    // Original bounds work after the inner matrix builder changes this payload.
    native.primary_frustum[3]=73;
    const auto completed=journal.complete(ticket,native);
    CHECK(completed && completed->state.primary_frustum[3]==73);
    native.primary_frustum[3]=99;
    CHECK(completed->state.primary_frustum[3]==73 && journal.end_frame(frame,7));
    frame.frame_scope++;owner.frame_scope=frame.frame_scope;
    CHECK(journal.begin_frame(frame,7,nullptr));
    native.render_sources_before_culling=native.packet_sources;
    native.culling_builder_matrices=std::array{native.native_view,native.native_projection};
    CHECK(native.rendering_sources_unchanged() && native.culling_matrices_published());
    ticket=journal.begin_camera(owner,7);CHECK(ticket.sequence);
    const auto split=journal.complete(ticket,native);
    CHECK(split && split->state.rendering_sources_unchanged() && split->state.culling_matrices_published());
    for(size_t n{};n<native.packet_sources.size();++n) {
        auto changed=native;changed.packet_sources[n][12]+=1;
        CHECK(!changed.rendering_sources_unchanged());
        ticket=journal.begin_camera(owner,7);CHECK(ticket.sequence);
        CHECK(!journal.complete(ticket,changed));
    }
    for(size_t n{};n<2;++n) {
        auto changed=native;(*changed.culling_builder_matrices)[n][12]+=1;
        CHECK(!changed.culling_matrices_published());
        ticket=journal.begin_camera(owner,7);CHECK(ticket.sequence);
        CHECK(!journal.complete(ticket,changed));
    }
    (*native.render_sources_before_culling)[0][0]+=3;
    CHECK(split->state.rendering_sources_unchanged()); // Snapshot owns its pre-culling source copy.
    CHECK(journal.end_frame(frame,7));
    std::cout<<"Outer preparation preserves actual inner component and publishes only completed late state\n";
}
void native_visibility_handoff_tests() {
    NativeCameraOwnership ownership;ownership.constructed(1,4);ownership.camera_constructed(20);
    const auto frame=ownership.begin_frame(1,7);CHECK(frame);
    auto source=*ownership.preparation_identity(1,20,7,23444);
    auto root=source;root.camera=root.camera_lifetime=0;
    NativeCameraPreparations journal;CHECK(journal.begin_frame(root,7,nullptr));
    const auto bytes=packet();const auto native=state(bytes);
    const auto ticket=journal.begin_camera(source,7);const auto p=journal.complete(ticket,native);CHECK(p);
    CHECK(journal.end_frame(root,7) && ownership.end_frame(1,frame,7));
    const auto selection=ownership.begin_selection(1,20,7);CHECK(ownership.end_selection(1,selection,20,7));
    const auto build=ownership.begin_build(1,100,7);
    auto identity=build.identity;identity.cpu_frame=23444;
    const auto snapshot=[&](bool fast) {
        NativeCullingSnapshot s;s.selection=identity;s.sequence=900;s.path=NativeCullingSnapshot::Path::PreVisibility;
        s.preparation=p;s.component=native.component;s.settings=native.settings;s.fast_path=fast ? 1 : 0;
        s.native_view=native.native_view;s.native_projection=native.native_projection;
        s.component_frustum=native.component_frustum;s.primary_frustum=native.primary_frustum;
        return s;
    };
    auto pre=snapshot(false);auto visibility=NativeCameraVisibility::begin(pre);CHECK(visibility);
    CHECK(visibility->owns(identity,p,bytes) && !visibility->completed() && !visibility->matches(identity,p,bytes));
    const auto built=ownership.end_build(build,7,bytes,p,visibility);
    CHECK(built && built->visibility==visibility);
    auto copy=ownership.begin_copy(100,200,bytes);const auto copied=ownership.end_copy(copy,bytes,bytes,true);
    CHECK(copied && copied->visibility==visibility && !copied->visibility->completed());
    auto main=pre;main.path=NativeCullingSnapshot::Path::MainVisibility;main.sequence=901;main.preceding_previsibility=900;
    CHECK(visibility->finish(main) && copied->visibility->matches(copied->identity,p,copied->bytes));
    CHECK(ownership.begin_frame(1,7) && copied->visibility->completed()); // Queued old frame remains owned.
    CHECK(!visibility->finish(main) && !copied->visibility->completed()); // Duplicate completion poisons, not promotes.
    auto fast=NativeCameraVisibility::begin(snapshot(true));CHECK(fast && fast->matches(identity,p,bytes));
    fast->reject();CHECK(!fast->owns(identity,p,bytes) && !fast->completed());
    for(int scenario{};scenario<11;++scenario) {
        auto bad=pre;
        switch(scenario) {
        case 0:bad.sequence=0;break;case 1:bad.selection.selection=0;break;
        case 2:++bad.selection.frame_scope;break;case 3:++bad.selection.camera_lifetime;break;
        case 4:bad.component=0;break;case 5:++bad.settings;break;case 6:bad.native_stereo=1;break;
        case 7:bad.native_view[0]+=1;break;case 8:bad.preparation.reset();break;
        case 9:bad.preceding_previsibility=123;break;case 10:bad.path=NativeCullingSnapshot::Path::MainVisibility;break;
        }
        CHECK(!NativeCameraVisibility::begin(bad));
    }
    for(int scenario{};scenario<10;++scenario) {
        auto owner=NativeCameraVisibility::begin(pre);auto bad=main;
        switch(scenario) {
        case 0:bad.preceding_previsibility=899;break;case 1:bad.sequence=900;break;
        case 2:++bad.selection.selection;break;case 3:bad.fast_path=1;break;
        case 4:bad.previsibility_render_pv=0x100;break;case 5:++bad.selection.cpu_frame;break;
        case 6:bad.preparation=std::make_shared<const NativeCameraPreparation>(*p);break;
        case 7:bad.component_frustum[0]=std::numeric_limits<float>::quiet_NaN();break;
        case 8:bad.culling_enabled=1;break;case 9:bad.alternate_culling_path=true;break;
        }
        CHECK(!owner->finish(bad) && !owner->completed() && !owner->owns(identity,p,bytes));
    }
    for(unsigned iteration{};iteration<64;++iteration) {
        auto owner=NativeCameraVisibility::begin(pre);
        std::promise<void> start;auto signal=start.get_future().share();
        bool observed_valid=true;
        std::thread recording([&] {
            signal.wait();
            for(unsigned i{};i<32;++i) {
                const auto snapshot=owner->completed();
                if(snapshot && (snapshot->selection!=identity || snapshot->preparation!=p || snapshot->sequence!=main.sequence))
                    observed_valid=false;
            }
        });
        std::thread cancel([&] {signal.wait();owner->reject();});
        start.set_value();owner->finish(main);recording.join();cancel.join();
        CHECK(observed_valid && !owner->completed() && !owner->owns(identity,p,bytes));
    }
}
void early_culling_input_tests() {
    using namespace detroitvr::testfixtures;
    for(int scenario{};scenario<26;++scenario) {
        auto fixture=native_culling_fixture();auto& input=fixture.input;
        auto mutable_pose=std::make_shared<CameraRenderPose>(*input.pose);input.pose=mutable_pose;
        NativeCameraPreparations journal;
        auto frame=input.source;frame.camera=frame.camera_lifetime=0;
        CHECK(journal.begin_frame(frame,input.thread,input.pose.get()));
        const auto ticket=journal.begin_camera(input.source,input.thread);CHECK(ticket.sequence);
        input.preparation=ticket.sequence;
        NativeCameraPreparedState state;state.component=input.component;state.settings=input.settings;
        state.packet_sources=input.renderer_sources;state.render_sources_before_culling=state.packet_sources;
        state.native_view=state.packet_sources[4];state.native_view[12]+=2;
        state.native_projection=state.component_projection=state.alternate_projection=state.packet_sources[0];
        state.culling_builder_matrices=std::array{state.native_view,state.native_projection};state.display_camera=input.display;
        switch(scenario) {
        case 1:++input.source.frame_scope;break;case 2:++input.source.backend;break;case 3:++input.source.camera_lifetime;break;
        case 4:++input.preparation;break;case 5:++input.thread;break;case 6:++input.component;break;case 7:++input.settings;break;
        case 8:++input.display.list;break;case 9:++mutable_pose->schedule;break;case 10:++mutable_pose->session_epoch;break;
        case 11:++mutable_pose->space_epoch;break;case 12:++mutable_pose->sequence;break;case 13:mutable_pose->display_time+=1;break;
        case 14:mutable_pose->relative_poses[0].position.x+=1;break;case 15:input.renderer_sources[4][12]+=1;break;
        case 16:state.display_camera.reset();break;case 17:state.render_sources_before_culling.reset();break;
        case 18:state.culling_builder_matrices.reset();break;case 19:input.pose.reset();break;
        case 20:mutable_pose->schedule=0;break;case 21:input.settings_bytes[0x83]=std::byte{1};break;
        case 22:input.component_far_override=0.01f;break;case 23:++input.primary_frustum;break;
        case 24:++input.display.component_reference;break;case 25:++state.component;break;
        }
        auto alias=std::make_shared<NativeCameraCullingInput>(input);state.early_culling_input=alias;
        const auto completed=journal.complete(ticket,state);
        CHECK(bool(completed)==(scenario==0));
        if(completed) {
            CHECK(completed->state.early_culling_input.get()!=alias.get());
            const auto retained=*completed->state.early_culling_input;
            alias->component_bytes[0]^=std::byte{1};alias->settings_bytes[0]^=std::byte{1};
            alias->renderer_sources[0][0]+=1;mutable_pose->relative_poses[0].position.x+=1;
            CHECK(completed->state.early_culling_input->component_bytes==retained.component_bytes);
            CHECK(completed->state.early_culling_input->settings_bytes==retained.settings_bytes);
            CHECK(completed->state.early_culling_input->renderer_sources==retained.renderer_sources);
            CHECK(completed->state.early_culling_input->pose==completed->pose);
            CHECK(!same_camera_render_pose(*mutable_pose,*completed->pose));
        }
        CHECK(journal.end_frame(frame,ticket.thread));
    }
    std::cout<<"Early culling input: full outer identity/pose/source checks and deep-copy ownership pass\n";
}
void stock_render_source_tests() {
    for(int variant{};variant<6;++variant) {
        auto input=detroitvr::testfixtures::native_culling_fixture().input;
        auto scheduled=pose();
        scheduled.schedule=7;
        for(auto& p:scheduled.relative_poses) p={{0,0.08715574f,0,0.9961947f},{0,0,0}};
        input.pose=std::make_shared<const CameraRenderPose>(scheduled);
        input.stock_render_view=StockNativeRenderView::yaw(input.renderer_sources[4],scheduled);
        CHECK(input.stock_render_view && input.stock_render_view->applied!=input.stock_render_view->authored);
        NativeCameraPreparations journal;
        auto frame=input.source;frame.camera=frame.camera_lifetime=0;
        CHECK(journal.begin_frame(frame,input.thread,input.pose.get()));
        const auto ticket=journal.begin_camera(input.source,input.thread);CHECK(ticket.sequence);
        input.preparation=ticket.sequence;
        NativeCameraPreparedState state;
        state.component=input.component;state.settings=input.settings;state.display_camera=input.display;
        state.packet_sources=input.renderer_sources;state.packet_sources[4]=input.stock_render_view->applied;
        state.native_view=state.packet_sources[4];state.native_projection=state.packet_sources[0];
        state.culling_builder_matrices=std::array{state.native_view,state.native_projection};
        state.applied_placement_eye=0;
        if(variant==1) state.packet_sources[4]=input.stock_render_view->authored;
        if(variant==2) state.packet_sources[1][0]+=0.25f;
        if(variant==3) state.applied_placement_eye.reset();
        if(variant==4) input.stock_render_view.reset();
        if(variant==5) input.stock_render_view->applied[12]+=0.25f;
        state.render_sources_before_culling=state.packet_sources;
        state.early_culling_input=std::make_shared<NativeCameraCullingInput>(input);
        const auto complete=journal.complete(ticket,state);
        CHECK(bool(complete)==(variant==0));
        if(complete) {
            auto selected=input.source;selected.selection=1;
            auto bytes=packet();
            for(size_t i=0;i<state.packet_sources.size();++i)
                std::memcpy(bytes.data()+state.packet_offsets[i],state.packet_sources[i].data(),64);
            CHECK(complete->matches(selected,bytes));
            std::memcpy(bytes.data()+state.packet_offsets[4],input.renderer_sources[4].data(),64);
            CHECK(!complete->matches(selected,bytes));
        }
        CHECK(journal.end_frame(frame,ticket.thread));
    }
}
void frame_exit_tests() {
    const auto abort=[](void* p) noexcept {++*static_cast<unsigned*>(p);};
    unsigned cancelled{};
    {NativeCameraFrameExit guard(&cancelled,abort);CHECK(guard.dismiss() && !guard.dismiss());}
    CHECK(cancelled==0);
    {NativeCameraFrameExit guard(&cancelled,abort);}
    CHECK(cancelled==1);
    try {NativeCameraFrameExit guard(&cancelled,abort);throw 42;}
    catch(int value) {CHECK(value==42);}
    CHECK(cancelled==2);
    const auto early_return=[&] {NativeCameraFrameExit guard(&cancelled,abort);return;};
    early_return();CHECK(cancelled==3);
    std::cout<<"Native frame exit abandons once on early return/C++ unwind, never on normal finalization\n";
}
int main(int argc,char** argv) {
    CHECK(argc<=2);if(argc==2) display_original_cases(argv[1]);
    primary_display_tests();
    callback_lifetime_tests();
    outer_preparation_tests();
    early_culling_input_tests();
    stock_render_source_tests();
    native_visibility_handoff_tests();
    frame_exit_tests();
    auto bytes=packet();auto native=state(bytes);auto xr=pose();
    NativeCameraOwnership ownership;ownership.constructed(1,10);ownership.camera_constructed(20);
    CHECK(!ownership.preparation_identity(1,20,7,23444));
    const auto frame_token=ownership.begin_frame(1,7);CHECK(frame_token);
    auto frame=ownership.preparation_identity(1,0,7,23444).value();
    auto source=ownership.preparation_identity(1,20,7,23444).value();
    CHECK(source.selection==0 && source.camera_lifetime);
    CHECK(!ownership.preparation_identity(1,99,7,23444));CHECK(!ownership.preparation_identity(1,20,8,23444));
    NativeCameraPreparations journal;CHECK(journal.begin_frame(frame,7,&xr));
    xr.sequence=90;xr.relative_poses[0].position.x=900;
    auto ticket=journal.begin_camera(source,7);CHECK(ticket.sequence);
    auto prepared=journal.complete(ticket,native);CHECK(prepared);
    CHECK(prepared->pose->sequence==1 && prepared->pose->relative_poses[0].position.x!=900);
    CHECK(prepared->state.native_view!=prepared->state.packet_sources[4]);
    CHECK(prepared->state.component_frustum!=prepared->state.primary_frustum);
    auto display_state=native;
    display_state.display_camera=NativeDisplayCamera{1,source.frontend,2,3,4,5,6,source.camera,7,source.cpu_frame,
        8,display_state.component};
    auto display_ticket=journal.begin_camera(source,7);
    auto primary=journal.complete(display_ticket,display_state);CHECK(primary && primary->state.display_camera);
    CHECK(journal.primary(frame,*display_state.display_camera)==primary);
    auto wrong_display=*display_state.display_camera; ++wrong_display.list;
    CHECK(!journal.primary(frame,wrong_display));
    auto wrong_frame=frame; ++wrong_frame.frame_scope;
    CHECK(!journal.primary(wrong_frame,*display_state.display_camera));
    display_ticket=journal.begin_camera(source,7);++display_state.display_camera->cpu_frame;
    CHECK(!journal.complete(display_ticket,display_state));CHECK(!journal.find(source));
    CHECK(!journal.primary(frame,*primary->state.display_camera));
    ticket=journal.begin_camera(source,7);prepared=journal.complete(ticket,native);CHECK(prepared);
    CHECK(journal.match(source,bytes)==prepared);
    for (auto offset:native.packet_offsets) {
        auto changed=bytes;changed[offset]^=std::byte{1};CHECK(!journal.match(source,changed));
    }
    auto changed=bytes;changed[0x28]^=std::byte{1};CHECK(!journal.match(source,changed));
    auto lazy=bytes;lazy[0x4b]=std::byte{0};lazy[0x610]^=std::byte{1};CHECK(journal.match(source,lazy)==prepared);
    for (int field=0;field<6;++field) {
        auto wrong=source;
        switch(field) {case 0:++wrong.allocation;break;case 1:++wrong.frame_scope;break;case 2:++wrong.camera;break;
        case 3:++wrong.camera_lifetime;break;case 4:++wrong.backend;break;case 5:++wrong.frontend;break;}
        CHECK(!journal.match(wrong,bytes));
    }
    const auto selection=ownership.begin_selection(1,20,7);CHECK(ownership.end_selection(1,selection,20,7));
    auto build=ownership.begin_build(1,100,7);auto owned=ownership.end_build(build,7,bytes,journal.match(build.identity,bytes));
    CHECK(owned && owned->preparation==prepared && owned->identity.selection!=prepared->source.selection);
    NativeCameraQueue queue;queue.arena_constructed(30);queue.command_created(10,200,30,5);
    auto copy=queue.begin_copy(200,0,owned);auto queued=queue.end_copy(copy,3000,bytes,bytes);CHECK(queued);
    auto install=queue.begin_install(10,400,200,30,0,3000,bytes);CHECK(queue.end_install(install,3000,bytes));
    CHECK(queue.installed(400,3000,bytes)->packet->preparation==prepared);
    CHECK(journal.end_frame(frame,7));CHECK(ownership.end_frame(1,frame_token,7));
    CHECK(!ownership.preparation_identity(1,20,7,23444));
    CHECK(journal.find(owned->identity)==prepared); // queued/late packet, not a new native preparation
    CHECK(!journal.complete(ticket,native));
    // New frame may reuse the exact addresses and byte values, not its pose.
    CHECK(ownership.begin_frame(1,7));frame=ownership.preparation_identity(1,0,7,23444).value();
    source=ownership.preparation_identity(1,20,7,23444).value();
    CHECK(journal.begin_frame(frame,7,nullptr));CHECK(!journal.find(owned->identity));
    CHECK(queued->packet->preparation->pose->sequence==1);
    ticket=journal.begin_camera(source,7);auto flat=journal.complete(ticket,native);CHECK(flat && !flat->pose);
    // A read-only snapshot must not upgrade an unprepared build to admission.
    auto choose=ownership.begin_selection(1,20,7);CHECK(ownership.end_selection(1,choose,20,7));
    build=ownership.begin_build(1,100,7);auto no_context=ownership.end_build(build,7,bytes,prepared);
    CHECK(no_context && !no_context->preparation);
    // Destruction/reconstruction while preparation is in flight cannot revive it.
    ticket=journal.begin_camera(source,7);journal.retire_camera(20);ownership.camera_destroyed(20);
    CHECK(!journal.complete(ticket,native));CHECK(!journal.match(source,bytes));
    ownership.camera_constructed(20);source=ownership.preparation_identity(1,20,7,23444).value();
    CHECK(source.camera_lifetime!=prepared->source.camera_lifetime);
    ticket=journal.begin_camera(source,7);CHECK(journal.complete(ticket,native));
    CHECK(!journal.find(prepared->source));CHECK(prepared->pose->sequence==1);
    // Invalid post-call read consumes the pending ticket and cannot fall back.
    ticket=journal.begin_camera(source,7);auto bad=native;bad.packet_sources[0][0]=std::numeric_limits<float>::quiet_NaN();
    CHECK(!journal.complete(ticket,bad));CHECK(!journal.complete(ticket,native));CHECK(!journal.find(source));
    ticket=journal.begin_camera(source,7);bad=native;bad.native_stereo=1;CHECK(!journal.complete(ticket,bad));
    ticket=journal.begin_camera(source,7);bad=native;bad.primary_frustum[0]=std::numeric_limits<float>::infinity();
    CHECK(!journal.complete(ticket,bad));
    // Nested/wrong-thread preparation invalidates this frame, never samples anew.
    ticket=journal.begin_camera(source,7);CHECK(ticket.sequence);CHECK(!journal.begin_camera(source,8).sequence);
    CHECK(!journal.complete(ticket,native));CHECK(!journal.end_frame(frame,7));
    ++frame.frame_scope;source.frame_scope=frame.frame_scope;
    xr=pose();CHECK(journal.begin_frame(frame,7,&xr));
    ticket=journal.begin_camera(source,7);auto mismatched=ticket;++mismatched.source.camera_lifetime;
    CHECK(!journal.complete(mismatched,native));CHECK(journal.complete(ticket,native));
    CHECK(journal.end_frame(frame,7));CHECK(!journal.begin_frame(frame,7,&xr));
    ++frame.frame_scope;source.frame_scope=frame.frame_scope;xr.sequence=0;CHECK(!journal.begin_frame(frame,7,&xr));
    CHECK(journal.retained_preparations()==0);
    // Bounded producer count; no silent eviction of a still-referenced camera.
    NativeCameraPreparations bounded;CHECK(bounded.begin_frame(frame,7,nullptr));
    for (uint64_t n=1;n<=256;++n) {source.camera=n;source.camera_lifetime=n;ticket=bounded.begin_camera(source,7);CHECK(bounded.complete(ticket,native));}
    source.camera=257;source.camera_lifetime=257;CHECK(!bounded.begin_camera(source,7).sequence);
    CHECK(bounded.retained_preparations()==0 && !bounded.healthy());
    // Concurrent reads retain immutable old data while native address lookup retires.
    NativeCameraPreparations concurrent;CHECK(concurrent.begin_frame(frame,7,nullptr));
    ticket=concurrent.begin_camera(source,7);CHECK(concurrent.complete(ticket,native));
    std::atomic_bool start{};
    std::thread reader([&] {while(!start.load()) {} for(int n=0;n<1000;++n) {auto p=concurrent.find(source);if(p) CHECK(p->matches(source,bytes));}});
    start=true;concurrent.retire_frontend(frame.frontend);reader.join();CHECK(!concurrent.find(source));
    CHECK(prepared->state.packet_sources==native.packet_sources);
    std::cout<<"Native early frame/preparation, immutable pose, packet/queue lifetime, and rejection tests passed\n";
}
