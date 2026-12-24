#include "engine/NativeCameraQueue.hpp"
#include "engine/NativeCameraVisibility.hpp"

#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <glm/gtc/type_ptr.hpp>

using namespace detroitvr;
using Packet = std::array<std::byte,stereo::kQuanticCameraPacketSize>;
#define CHECK(x) do { if (!(x)) { std::cerr << "FAILED line " << __LINE__ << ": " #x "\n"; std::exit(1); } } while (0)
Packet packet_bytes() {
    Packet b{};glm::mat4 p{0};p[0][0]=1.4f;p[1][1]=2.5f;p[2][3]=-1;p[3][2]=.1f;
    auto j=p;j[2][0]=.002f;j[2][1]=-.001f;
    const auto put=[&](size_t at,const glm::mat4& m){std::memcpy(b.data()+at,glm::value_ptr(m),64);};
    for(size_t at:{0x50,0xd0,0x190,0x410,0x490}) put(at,p);
    for(size_t at:{0x110,0x210,0x610,0x710}) put(at,j);
    for(size_t at:{0x290,0x310,0x350,0x3d0,0x510}) put(at,glm::mat4{1});
    put(0x590,glm::inverse(p));put(0x690,glm::inverse(j));
    uint32_t frame=23444;std::memcpy(b.data()+0x28,&frame,4);return b;
}
std::vector<std::byte> records(const Packet& b) {
    std::vector<std::byte> r(800);
    for(size_t i=0;i<2;++i) {
        std::memcpy(r.data()+i*400,b.data()+(i ? 0x410 : 0x610),64);
        std::memcpy(r.data()+i*400+128,b.data()+(i ? 0x490 : 0x710),64);
        std::memcpy(r.data()+i*400+256,b.data()+0x290,64);
    }
    return r;
}
void run(Packet packet,std::vector<std::byte> pair) {
    NativeCameraOwnership o;NativeCameraQueue q;
    o.constructed(1,10);auto frame=o.begin_frame(1,7);auto selection=o.begin_selection(1,20,7);
    CHECK(o.end_selection(1,selection,20,7));
    auto p=o.end_build(o.begin_build(1,100,7),7,packet);CHECK(p);
    CHECK(!o.snapshot_table(1,7,pair));
    // Earlier shadow records remain unowned; no attempt to match their floats.
    auto append=o.begin_viewports(1,7,28,0,p);CHECK(append.token);
    CHECK(!o.snapshot_table(1,7,pair));
    CHECK(o.end_viewports(append,7,30,packet,pair)==NativeCameraOwnership::AppendResult::Owned);
    std::vector<std::byte> table(47*400,std::byte{0xcd});
    std::copy(pair.begin(),pair.end(),table.begin()+28*400);
    auto source=o.snapshot_table(1,7,table);CHECK(source && source->members.size()==1);
    CHECK(source->members[0].first==28 && source->members[0].unjittered()==29 && !source->members[0].auxiliary_camera);
    CHECK(!o.snapshot_table(1,8,table));
    auto wrong=table;wrong[28*400]^=std::byte{1};CHECK(!o.snapshot_table(1,7,wrong));
    q.arena_constructed(30);q.command_created(10,200,30,42);
    CHECK(!q.begin_copy(200,0,p).token);CHECK(!q.begin_table_copy(200,0,source).token);
    auto copy=q.begin_table_copy(200,1,source);CHECK(copy.token);
    std::array<std::byte,40> metadata{};uint32_t count=47;
    std::memcpy(metadata.data()+24,&count,4);
    CHECK(!q.end_table_copy(copy,100000,50000,metadata,wrong,table));
    auto queued=q.end_table_copy(copy,100000,50000,metadata,table,table);CHECK(queued);
    CHECK(queued->command.matches(10,NativeCameraQueue::viewport_opcode));
    CHECK(!queued->command.matches(10,NativeCameraQueue::packet_opcode));
    CHECK(!q.table_command(11,200,30,0,50000,metadata,100000,table));
    CHECK(!q.table_command(10,200,31,0,50000,metadata,100000,table));
    CHECK(!q.table_command(10,200,30,1,50000,metadata,100000,table));
    CHECK(!q.table_command(10,200,30,0,50001,metadata,100000,table));
    CHECK(!q.table_command(10,200,30,0,50000,metadata,100001,table));
    CHECK(q.table_command(10,200,30,0,50000,metadata,100000,table)==queued);
    const auto execution=q.begin_table_execution(10,200,30,0,50000,100000);
    CHECK(execution==queued);
    CHECK(!q.begin_table_execution(10,200,30,2,50000,100000));
    auto work=metadata;uint64_t destination=100000;
    std::memcpy(work.data()+32,&destination,sizeof(destination));
    CHECK(!q.consumed_table(execution,0,metadata,work,table));
    CHECK(q.consumed_table(execution,2,metadata,work,table));
    CHECK(q.table_current(execution));
    work[32]^=std::byte{1};
    CHECK(!q.consumed_table(execution,2,metadata,work,table));
    work[32]^=std::byte{1};
    work[24]^=std::byte{1};
    CHECK(!q.consumed_table(execution,2,metadata,work,table));
    work[24]^=std::byte{1};
    CHECK(!q.consumed_table(execution,2,metadata,work,wrong));
    CHECK(o.end_frame(1,frame,7));CHECK(o.begin_frame(1,7));
    CHECK(!o.snapshot_table(1,7,table));
    CHECK(q.table_command(10,200,30,0,50000,metadata,100000,table)==queued);
    CHECK(q.consumed_table(execution,2,metadata,work,table)); // Frontend advanced, this exact queued copy survived.
    q.overwritten(50004,1);CHECK(!q.table_command(10,200,30,0,50000,metadata,100000,table));
    CHECK(!q.table_current(execution) && !q.consumed_table(execution,2,metadata,work,table));
    CHECK(!q.end_table_copy(copy,100000,50000,metadata,table,table)); // consumed token cannot resurrect a copy
    copy=q.begin_table_copy(200,1,source);
    CHECK(q.end_table_copy(copy,100000,50000,metadata,table,table));
    const auto reused=q.begin_table_execution(10,200,30,0,50000,100000);
    CHECK(reused && reused!=execution && !q.consumed_table(execution,2,metadata,work,table));
    CHECK(q.consumed_table(reused,2,metadata,work,table));
    q.overwritten(100200,1);CHECK(!q.table_command(10,200,30,0,50000,metadata,100000,table));
    copy=q.begin_table_copy(200,1,source);
    CHECK(q.end_table_copy(copy,100000,50000,metadata,table,table));
    q.command_created(10,200,30,5);CHECK(!q.end_table_copy(copy,100000,50000,metadata,table,table));
    CHECK(!q.begin_table_copy(200,1,source).token);
    q.command_created(10,200,30,42);copy=q.begin_table_copy(200,1,source);
    CHECK(q.end_table_copy(copy,100000,50000,metadata,table,table));
    q.arena_retired(30,false);CHECK(!q.table_command(10,200,30,0,50000,metadata,100000,table));
    CHECK(!q.table_current(reused));
    CHECK(!q.end_table_copy(copy,100000,50000,metadata,table,table));
    CHECK(queued->source->bytes==table && queued->source->members[0].packet->bytes==packet);
}
void stock_primary_append(const Packet& packet) {
    NativeCameraOwnership o;NativeCameraQueue q;
    o.constructed(1,10);o.camera_constructed(20);
    const auto frame=o.begin_frame(1,7);
    const auto selection=o.begin_selection(1,20,7);
    CHECK(o.end_selection(1,selection,20,7));
    auto identity=*o.selected(1,7);
    std::memcpy(&identity.cpu_frame,packet.data()+0x28,sizeof(identity.cpu_frame));
    const auto prepared=std::make_shared<NativeCameraPreparation>();
    prepared->source=identity;prepared->source.selection=0;
    prepared->sequence=30;prepared->thread=7;
    auto& state=prepared->state;state.component=44;state.settings=45;
    state.display_camera=NativeDisplayCamera{30,1,31,32,33,34,35,20,36,identity.cpu_frame,37,44};
    for(size_t i{};i<state.packet_sources.size();++i)
        std::memcpy(state.packet_sources[i].data(),packet.data()+state.packet_offsets[i],64);
    NativeCullingSnapshot pre;
    pre.path=NativeCullingSnapshot::Path::PreVisibility;pre.sequence=40;
    pre.selection=identity;pre.component=state.component;pre.settings=state.settings;
    pre.preparation=prepared;
    auto visibility=NativeCameraVisibility::begin(pre);
    CHECK(visibility && !o.stock_display_append(1,7,packet,prepared,*visibility));
    auto main=pre;main.path=NativeCullingSnapshot::Path::MainVisibility;main.sequence=41;main.preceding_previsibility=40;
    CHECK(visibility->finish(main));
    CHECK(!o.stock_display_append(1,8,packet,prepared,*visibility));
    auto changed=packet;changed[0x50]^=std::byte{1};
    CHECK(!o.stock_display_append(1,7,changed,prepared,*visibility));
    const auto stock=o.stock_display_append(1,7,packet,prepared,*visibility);
    CHECK(stock && stock->stock_append_only && !stock->visibility && stock->identity==identity);
    CHECK(o.packet_count()==0 && !o.snapshot_current(100,packet));
    q.arena_constructed(81);q.command_created(10,82,81,NativeCameraQueue::packet_opcode);
    CHECK(!q.begin_copy(82,0,stock).token);
    const auto pair=records(packet);
    auto append=o.begin_viewports(1,7,0,true,stock);
    CHECK(append.token && o.end_viewports(append,7,2,packet,pair)==NativeCameraOwnership::AppendResult::Unattributed);
    append=o.begin_viewports(1,7,2,false,stock);
    auto changed_after=packet;changed_after.back()^=std::byte{1};
    CHECK(append.token && o.end_viewports(append,7,4,changed_after,pair)==NativeCameraOwnership::AppendResult::Unattributed);
    append=o.begin_viewports(1,7,4,false,stock);
    CHECK(append.token && o.end_viewports(append,7,6,packet,pair)==NativeCameraOwnership::AppendResult::Owned);
    std::vector<std::byte> table(6*400);
    std::copy(pair.begin(),pair.end(),table.begin()+4*400);
    const auto owned=o.snapshot_table(1,7,table);
    CHECK(owned && owned->members.size()==1 && owned->members.front().first==4 &&
        owned->members.front().packet->stock_append_only);
    CHECK(o.end_frame(1,frame,7) && o.begin_frame(1,7));
    const auto next=o.begin_selection(1,20,7);
    CHECK(o.end_selection(1,next,20,7) && !o.stock_display_append(1,7,packet,prepared,*visibility));
}
int main(int argc,char** argv) {
    auto packet=packet_bytes();run(packet,records(packet));stock_primary_append(packet);
    NativeCameraOwnership o;o.constructed(1,10);o.begin_frame(1,7);
    auto selection=o.begin_selection(1,20,7);CHECK(o.end_selection(1,selection,20,7));
    auto p=o.end_build(o.begin_build(1,100,7),7,packet);CHECK(p);
    auto a=o.begin_viewports(1,7,0,0,p);auto pair=records(packet);
    std::swap_ranges(pair.begin(),pair.begin()+400,pair.begin()+400);
    using AppendResult=NativeCameraOwnership::AppendResult;
    CHECK(o.end_viewports(a,7,2,packet,pair)==AppendResult::Unattributed);CHECK(!o.snapshot_table(1,7,pair));
    CHECK(o.end_viewports(a,7,2,packet,pair)==AppendResult::Invalid);
    a=o.begin_viewports(1,7,2,0,{});CHECK(a.token);
    CHECK(o.end_viewports(a,7,4,packet,records(packet))==AppendResult::Unattributed);
    auto unknown=std::vector<std::byte>(1600);CHECK(!o.snapshot_table(1,7,unknown));
    a=o.begin_viewports(1,7,4,0,p);CHECK(a.token);
    CHECK(o.end_viewports(a,8,6,packet,pair)==AppendResult::Invalid);
    a=o.begin_viewports(1,7,6,0,p);CHECK(a.token);
    CHECK(o.end_viewports(a,7,9,packet,pair)==AppendResult::Invalid);
    a=o.begin_viewports(1,7,8,0,p);CHECK(a.token);
    CHECK(!o.begin_viewports(1,7,10,0,p).token && !o.healthy()); // nested append is not serialized proof
    if(argc==2) {
        const std::filesystem::path root=argv[1];
        for(const auto frame: {23444,23445,23446}) {
            const auto dir=root/("frame-"+std::to_string(frame));
            std::ifstream in(dir/"packet.bin",std::ios::binary);
            CHECK(in.read(reinterpret_cast<char*>(packet.data()),packet.size()));
            std::ifstream view(dir/"viewport.bin",std::ios::binary);
            pair.resize(800);CHECK(view.read(reinterpret_cast<char*>(pair.data()),pair.size()));
            run(packet,pair);
        }
        std::cout<<"Three real source fixtures traversed simulated ownership/copy/upload boundaries\n";
    }
    std::cout<<"Native viewport ownership tests passed; no live hooks installed\n";
}
