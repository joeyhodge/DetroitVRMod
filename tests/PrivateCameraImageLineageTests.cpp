#include "engine/PrivateCameraImageLineage.hpp"
#include <cstdlib>
#include <iostream>
using L=detroitvr::PrivateCameraImageLineage;
#define CHECK(x) do { if (!(x)) { std::cerr << "FAILED line " << __LINE__ << ": " #x "\n"; std::exit(1); } } while (0)
L::Operation op(uint64_t event) { return {1,1,10,1,event}; }
L::Resource resource(uint64_t id) { return {id,1,id,1,0,4096,L::Kind::Image,1920,1080,44}; }
L setup() {
    L g; const L::Member members[]{{0,L::Route::Generated},{1,L::Route::Direct}};
    CHECK(g.begin({1,2,3,4,0,5,{1,2,3,4,5,6}},members));
    for(uint64_t i=1;i<=5;++i) CHECK(g.resource(resource(i)));
    CHECK(g.acquire({10,1,9,5,0})); return g;
}
int main() {
    auto g=setup();
    auto models=g.write(1,op(1),{},L::Member{0,L::Route::Generated}); CHECK(models);
    auto pass=g.write(2,op(2),{},L::Member{1,L::Route::Direct}); CHECK(pass);
    L::Read both[]{{models,10},{pass,11}};
    auto world=g.write(3,op(3),both); CHECK(world);
    L::Read color[]{{world,12}};
    auto final=g.write(5,op(4),color); CHECK(final);
    CHECK(!g.finish(4,{final,13},op(5))); CHECK(!g.finish(5,{world,13},op(5)));
    CHECK(!g.finish(5,{final,0},op(5))); // event order is not a memory dependency
    auto link=g.finish(5,{final,13},op(5)); CHECK(link && link->camera.eye==0 && link->target.acquire==9 && link->visibility_dependency==13);
    CHECK(link->producers.size()==2 && link->producers[0].operation==op(1) &&
        link->producers[1].operation==op(2) && link->camera.eye_state.applied_culling==4);
    CHECK(!g.finish(5,{final,13},op(6))); CHECK(!g.write(5,op(7),{}));
    for(unsigned scenario{};scenario<5;++scenario) {
        auto graph=setup();
        auto seed=op(1);seed.execution=1;
        const L::Member generated{0,L::Route::Generated},direct{1,L::Route::Direct};
        const auto generated_buffer=graph.write(1,seed,{},generated); CHECK(generated_buffer);
        auto draw=op(2);draw.execution=2;
        auto again=op(2);again.execution=3;
        auto store=op(3);store.execution=4;
        if(scenario==1) again.submit++;
        if(scenario==2) again.execution=store.execution;
        if(scenario==3) again.queue++;
        if(scenario==4) again.execution=0;
        const L::Producer draws[]{{direct,draw},{direct,again}};
        const L::Read feeds[]{{generated_buffer,29}};
        const auto result=graph.write(5,store,feeds,{},draws);
        CHECK(bool(result)==(scenario==0));
        if(result) {
            auto present=op(4);present.execution=5;
            const auto link=graph.finish(5,{result,30},present);
            CHECK(link && link->producers.size()==3 && link->producers[1].operation==draw &&
                link->producers[2].operation==again);
        }
    }
    for(unsigned scenario{};scenario<4;++scenario) {
        auto graph=setup();auto seed=op(1);seed.execution=1;
        auto direct=op(2);direct.execution=2;
        auto draw=op(3);draw.execution=3;
        auto store=op(4);store.execution=4;
        const auto value=graph.write(1,seed,{},L::Member{0,L::Route::Generated},{},23);CHECK(value);
        if(scenario==1) draw.execution=1;
        if(scenario==2) draw.execution=5;
        if(scenario==3) draw.submit=2;
        L::Read sample{value,10,L::SampleBinding{1,2,3,4,5,0,0,0},draw};
        const L::Producer drawn{{1,L::Route::Direct},direct};
        const auto final=graph.write(5,store,{&sample,1},{},{&drawn,1});
        CHECK(bool(final)==(scenario==0));
        if(final) {
            auto presented=op(5);presented.execution=5;
            const auto link=graph.finish(5,{final,30},presented);
            CHECK(link && link->samples.size()==1 && link->samples[0].reader==draw && link->operation==store);
        }
    }
    for(unsigned scenario{};scenario<5;++scenario) {
        auto graph=setup();const L::Member generated{0,L::Route::Generated},direct{1,L::Route::Direct};
        const auto scene=graph.write(1,op(1),{},generated,{},scenario==1 ? 0 : 11,scenario==2);
        if(scenario==2) {CHECK(!scene);continue;}
        CHECK(scene);
        const auto lut=graph.write(2,op(2),{}, {}, {},12,true);CHECK(lut);
        L::Read inputs[]{{scene,4,L::SampleBinding{1,2,3,4,5,0,0,0}},{lut,5,L::SampleBinding{1,2,3,8,9,0,1,0}}};
        if(scenario==3) inputs[1].sample->view_generation=0;
        if(scenario==4) {
            const L::Read used_eye[]{{scene,42}};
            CHECK(!graph.write(4,op(3),used_eye,{}, {},13,true)); // A reprocessed eye image is not static.
        }
        const auto final=graph.write(5,op(3),inputs,direct);
        CHECK(bool(final)==(scenario==0 || scenario==4));
        if(final) {
            const auto link=graph.finish(5,{final,25},op(4));
            CHECK(link && link->samples.size()==2 && link->samples.front().eye_owned &&
                link->samples.front().observed_version==11 && link->samples.back().certified_independent &&
                link->samples.back().reader==op(3) && link->samples.back().dependency==5);
        }
    }
    // Menu/clear after the scene must erase, not inherit, camera ownership.
    g=setup(); models=g.write(1,op(1),{},L::Member{0,L::Route::Generated});
    pass=g.write(2,op(2),{},L::Member{1,L::Route::Direct});
    both[0].version=models;both[1].version=pass;
    world=g.write(5,op(3),both); CHECK(world);
    final=g.write(5,op(4),{}); CHECK(final && !g.finish(5,{final,13},op(5)));
    // UI overlay with an explicit LOAD input preserves complete world lineage.
    g=setup(); models=g.write(1,op(1),{},L::Member{0,L::Route::Generated});
    pass=g.write(2,op(2),{},L::Member{1,L::Route::Direct}); both[0].version=models;both[1].version=pass;
    world=g.write(5,op(3),both); auto atlas=g.write(4,op(4),{});
    const L::Read overlay[]{{world,100},{atlas,101}};final=g.write(5,op(5),overlay);
    CHECK(final && g.finish(5,{final,13},op(6)));
    // An alias write or discard invalidates the exact previous content ticket.
    g=setup();auto alias=resource(9);alias.allocation=1;CHECK(g.resource(alias));
    models=g.write(1,op(1),{},L::Member{0,L::Route::Generated});CHECK(g.write(9,op(2),{}));
    const L::Read stale[]{{models,10}};CHECK(!g.write(3,op(3),stale));
    g=setup(); models=g.write(1,op(1),{},L::Member{0,L::Route::Generated});
    L::Read no_dependency[]{{models,0}};CHECK(!g.write(5,op(2),no_dependency));
    no_dependency[0].dependency=1;auto cross=op(3);cross.queue=2;CHECK(!g.write(5,cross,no_dependency));
    auto wrong_recording=op(3);wrong_recording.recording=2;CHECK(!g.write(5,wrong_recording,no_dependency));
    g=setup();auto reused=resource(1);reused.generation=2;CHECK(!g.resource(reused) && !g.healthy());
    for (unsigned scenario{};scenario<5;++scenario) {
        g=setup();auto producer=op(1);producer.execution=1;
        models=g.write(1,producer,{},L::Member{0,L::Route::Generated});CHECK(models);
        auto direct=op(1);direct.command=20;direct.execution=2;
        pass=g.write(2,direct,{},L::Member{1,L::Route::Direct});CHECK(pass);
        L::Read sources[]{{models,10},{pass,11}};
        auto composite=op(1);composite.command=30;composite.execution=3;
        if(scenario==1) composite.execution=2;
        if(scenario==2) composite.execution=0;
        if(scenario==3) composite.queue=2;
        if(scenario==4) sources[0].dependency=0;
        world=g.write(5,composite,sources);
        CHECK(bool(world)==(scenario==0)); // Ordered execution alone never supplies visibility.
        if(world) {auto present=op(2);present.command=30;present.execution=4;CHECK(g.finish(5,{world,20},present));}
    }
    for (unsigned scenario{};scenario<7;++scenario) {
        g=setup();
        auto wsi=resource(20);wsi.allocation=wsi.allocation_generation=wsi.size=0;
        wsi.swapchain=30;wsi.swapchain_generation=40;wsi.image_index=2;
        if (scenario==1) wsi.allocation=20;
        if (scenario==2) wsi.swapchain_generation=0;
        CHECK(g.resource(wsi)==(scenario!=1 && scenario!=2));
        if (scenario==1 || scenario==2) continue;
        L h;const L::Member family[]{{0,L::Route::Generated},{1,L::Route::Direct}};
        CHECK(h.begin({1,2,3,4,0,5,{1,2,3,4,5,6}},family));CHECK(h.resource(wsi));
        auto second=wsi;second.handle=21;second.image_index=3;CHECK(h.resource(second));
        L::Target acquired{30,100,200,20,2,40}; // Runtime and resource generations deliberately differ.
        if(scenario==3) ++acquired.resource_generation;
        if(scenario==4) ++acquired.index;
        if(scenario==5) ++acquired.swapchain;
        CHECK(h.acquire(acquired)==(scenario==0 || scenario==6));
        if(scenario!=0 && scenario!=6) continue;
        auto a=h.write(20,op(1),{},family[0]);CHECK(a);
        const L::Read prior[]{{a,10}};
        auto b=h.write(20,op(2),prior,family[1]);CHECK(b);
        CHECK(h.write(21,op(3),{})); // Unbound WSI images must not all alias allocation zero.
        if(scenario==6) h.invalidate(20);
        auto link=h.finish(20,{b,20},op(4));CHECK(bool(link)==(scenario==0));
        if(link) CHECK(link->members.size()==2 && link->camera.source_generation==5);
    }
    std::cout<<"Image lineage execution order and real WSI backing tests passed; adapter visibility still required\n";
}
