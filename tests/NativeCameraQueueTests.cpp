#include "engine/NativeCameraQueue.hpp"

#include <cstdlib>
#include <cstring>
#include <iostream>
#include <glm/gtc/type_ptr.hpp>

using namespace detroitvr;
using Bytes = std::array<std::byte,stereo::kQuanticCameraPacketSize>;
#define CHECK(x) do { if (!(x)) { std::cerr << "FAILED line " << __LINE__ << ": " #x "\n"; std::exit(1); } } while (0)
Bytes source_bytes() {
    Bytes b{}; glm::mat4 p{0};p[0][0]=1.4f;p[1][1]=2.5f;p[2][3]=-1;p[3][2]=.1f;
    for(size_t at:{0x50,0x110,0x190,0x210}) std::memcpy(b.data()+at,glm::value_ptr(p),64);
    glm::mat4 world{1};
    for(size_t at:{0x290,0x350,0x3d0}) std::memcpy(b.data()+at,glm::value_ptr(world),64);
    b[0x4b]=std::byte{1};const uint32_t frame=23444;std::memcpy(b.data()+0x28,&frame,4);
    return b;
}
int main() {
    NativeCameraOwnership o;auto b=source_bytes();
    o.constructed(1,10);auto f=o.begin_frame(1,7);auto s=o.begin_selection(1,20,7);
    CHECK(o.end_selection(1,s,20,7));
    auto build=o.begin_build(1,100,7);auto p=o.end_build(build,7,b);CHECK(p && p->identity.backend==10);
    auto lazy=b;lazy[0x790]=std::byte{99};
    CHECK(o.lookup(100,lazy)==p);
    auto current=o.snapshot_current(100,lazy);CHECK(current && current->bytes==lazy && p->bytes==b);
    auto changed=b;changed[0x50]^=std::byte{1};CHECK(!o.snapshot_current(100,changed));
    NativeCameraQueue q;
    q.command_created(10,200,30,5);CHECK(!q.begin_copy(200,0,p).token);
    q.arena_constructed(30);q.command_created(10,200,30,5);
    auto copy=q.begin_copy(200,0,p);CHECK(copy.token);
    auto queued=q.end_copy(copy,3000,b,b);CHECK(queued);
    CHECK(!q.installed(400,3000,b)); // packet bytes alone do not install it
    CHECK(!q.begin_install(11,400,200,30,0,3000,b).token);
    CHECK(!q.begin_install(10,400,200,31,0,3000,b).token);
    CHECK(!q.begin_install(10,400,200,30,1,3000,b).token);
    auto install=q.begin_install(10,400,200,30,0,3000,b);CHECK(install.token);
    CHECK(!q.installed(400,3000,b));CHECK(!q.end_install(install,3001,b));
    CHECK(q.end_install(install,3000,b));CHECK(q.installed(400,3000,lazy)==queued);
    q.overwritten(0,0);
    CHECK(q.healthy() && q.installed(400,3000,b)==queued);
    CHECK(!q.installed(400,3000,changed));
    CHECK(o.end_frame(1,f,7));CHECK(o.begin_frame(1,7));
    CHECK(!o.lookup(100,b));CHECK(q.installed(400,3000,b)==queued); // owned queue copy survives frontend reuse
    q.arena_retired(30,false);CHECK(!q.installed(400,3000,b));CHECK(!q.end_install(install,3000,b));
    CHECK(q.retained_commands()==0);
    q.command_created(10,200,30,5);copy=q.begin_copy(200,0,current);
    auto newer=q.end_copy(copy,3000,lazy,lazy);CHECK(newer && newer->command.epoch!=queued->command.epoch);
    install=q.begin_install(10,400,200,30,0,3000,lazy);CHECK(q.end_install(install,3000,lazy));
    CHECK(q.installed(400,3000,lazy)==newer);
    q.command_created(10,200,30,42);CHECK(!q.installed(400,3000,lazy)); // non-camera reuse
    q.command_created(10,200,30,5);auto old=q.begin_copy(200,0,p);
    auto pending=q.begin_copy(200,0,current);CHECK(!q.end_copy(old,3000,b,b));
    CHECK(q.end_copy(pending,3000,lazy,lazy));
    install=q.begin_install(10,400,200,30,0,3000,lazy);
    q.overwritten(3010,32);CHECK(!q.end_install(install,3000,lazy));CHECK(!q.installed(400,3000,lazy));
    q.command_created(10,200,30,5);copy=q.begin_copy(200,0,p);
    q.arena_constructed(30);CHECK(!q.end_copy(copy,3000,b,b));
    q.command_created(10,200,30,5);copy=q.begin_copy(200,0,p);newer=q.end_copy(copy,3000,b,b);
    CHECK(newer && newer->command.allocation!=queued->command.allocation);
    install=q.begin_install(10,400,200,30,0,3000,b);CHECK(q.end_install(install,3000,b));
    auto wrong=q.begin_install(10,400,999,30,0,3000,b);CHECK(!wrong.token && !q.installed(400,3000,b));
    q.arena_retired(30,true);q.command_created(10,200,30,5);CHECK(!q.begin_copy(200,0,p).token);
    CHECK(queued->packet->bytes==b); // immutable snapshots, no borrowed arena memory
    q.arena_constructed(30);q.command_created(11,200,30,5);CHECK(!q.begin_copy(200,0,p).token);
    q.command_created(10,200,30,5);copy=q.begin_copy(200,0,p);
    CHECK(!q.end_copy(copy,3000,changed,b));CHECK(!q.begin_install(10,400,200,30,0,3000,b).token);
    auto padded=b;padded[0x4c]=std::byte{1};CHECK(!q.end_copy(copy,3000,b,padded)); // raw copy has no skipped padding
    CHECK(q.end_copy(copy,3000,b,b));
    CHECK(!q.begin_copy(200,0,{}).token);CHECK(!q.begin_install(10,400,200,30,0,3000,b).token);
    CHECK(NativeCameraQueue::camera_command(5) && NativeCameraQueue::camera_command(42));
    CHECK(!NativeCameraQueue::camera_command(77));
    copy=q.begin_copy(200,0,p);CHECK(q.end_copy(copy,3000,b,b));
    install=q.begin_install(10,400,200,30,0,3000,b);CHECK(q.end_install(install,3000,b));
    q.command_created(10,201,0,77);CHECK(q.installed(400,3000,b));
    q.command_created(10,200,0,77);CHECK(!q.installed(400,3000,b) && !q.end_install(install,3000,b));
    CHECK(!q.end_copy(copy,3000,b,b) && q.healthy());
    q.command_created(10,200,30,5);copy=q.begin_copy(200,0,p);CHECK(q.end_copy(copy,3000,b,b));
    q.overwritten(1000,513ull*400);CHECK(!q.begin_install(10,400,200,30,0,3000,b).token && q.healthy());
    q.overwritten(0,1);CHECK(!q.healthy());
    auto cause=q.first_failure();CHECK(cause.line()!=0);
    q.invalidate();CHECK(q.first_failure().line()==cause.line());
    NativeCameraQueue bounded;
    for(uint64_t i=1;i<=64;++i) bounded.arena_constructed(i);
    CHECK(bounded.healthy());bounded.arena_constructed(65);CHECK(!bounded.healthy());
    q.invalidate();CHECK(!q.healthy());CHECK(!q.begin_copy(200,0,p).token);
    std::cout<<"Native camera queue lifecycle/copy/install tests passed; no live hooks installed\n";
}
