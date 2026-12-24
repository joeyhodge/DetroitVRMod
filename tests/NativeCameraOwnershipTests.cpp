#include "engine/NativeCameraOwnership.hpp"

#include <cstdlib>
#include <cstring>
#include <iostream>
#include <glm/gtc/type_ptr.hpp>

using namespace detroitvr;
using Bytes = std::array<std::byte, stereo::kQuanticCameraPacketSize>;
#define CHECK(x) do { if (!(x)) { std::cerr << "FAILED line " << __LINE__ << ": " #x "\n"; std::exit(1); } } while (0)
Bytes packet() {
    Bytes b{};
    glm::mat4 p{0}; p[0][0]=1.4f; p[1][1]=2.5f; p[2][3]=-1; p[3][2]=.1f;
    for (size_t offset : {0x50,0x110,0x190,0x210}) std::memcpy(b.data()+offset,glm::value_ptr(p),64);
    glm::mat4 identity{1};
    for (size_t offset : {0x290,0x350,0x3d0}) std::memcpy(b.data()+offset,glm::value_ptr(identity),64);
    b[0x4b]=std::byte{1}; const uint32_t frame=23444; std::memcpy(b.data()+0x28,&frame,4);
    return b;
}
int main() {
    NativeCameraOwnership o; auto b=packet();
    CHECK(!o.begin_frame(1,7)); // never adopt a pointer as an allocation
    o.constructed(1); auto frame=o.begin_frame(1,7); CHECK(frame);
    CHECK(!o.begin_build(1,100,7).token);
    auto selection=o.begin_selection(1,20,7); CHECK(selection);
    CHECK(!o.begin_build(1,100,7).token);
    CHECK(o.end_selection(1,selection,20,7));
    auto build=o.begin_build(1,100,7); CHECK(build.token);
    CHECK(!o.end_build(build,8,b));
    auto s=o.end_build(build,7,b); CHECK(s && s->identity.cpu_frame==23444);
    CHECK(o.lookup(100,b)==s);
    auto changed=b; changed[0x50]=std::byte{0x55}; CHECK(!o.lookup(100,changed));
    auto copy=o.begin_copy(100,200,b); CHECK(copy.token);
    auto padded=b; padded[0x4c]=std::byte{0x55}; padded[0x798]=std::byte{0x66};
    CHECK(!o.end_copy(copy,b,padded,false));
    auto derived=o.end_copy(copy,b,padded,true); CHECK(derived);
    CHECK(derived->producer==s->producer && derived->lineage!=s->lineage);
    auto copying=o.begin_copy(200,300,padded); CHECK(copying.token);
    auto overwritten=o.begin_build(1,300,7); CHECK(overwritten.token);
    CHECK(!o.end_copy(copying,padded,padded,true)); // in-flight destination ABA
    CHECK(o.end_build(overwritten,7,b));
    auto unowned=o.begin_copy(999,300,b); CHECK(!unowned.token && !o.lookup(300,b));
    CHECK(o.end_frame(1,frame,7));
    auto second_selection=o.begin_selection(1,20,7); CHECK(second_selection && second_selection!=selection);
    CHECK(o.end_selection(1,second_selection,20,7));
    auto next=o.begin_build(1,400,7); auto next_packet=o.end_build(next,7,b);
    CHECK(next_packet && next_packet->identity.selection!=s->identity.selection);
    auto pending=o.begin_build(1,500,7); CHECK(pending.token);
    o.constructed(1); CHECK(o.packet_count()==0); CHECK(!o.end_build(pending,7,b)); CHECK(!o.lookup(100,b));
    auto new_frame=o.begin_frame(1,7); CHECK(new_frame && new_frame!=frame);
    auto select=o.begin_selection(1,20,7); CHECK(o.end_selection(1,select,20,7));
    auto fresh=o.begin_build(1,100,7); auto fresh_packet=o.end_build(fresh,7,b);
    CHECK(fresh_packet && fresh_packet->identity.allocation!=s->identity.allocation);
    CHECK(s->bytes==b); // held immutable snapshots outlive lookup retirement
    auto stale=o.begin_build(1,700,7); select=o.begin_selection(1,21,7);
    CHECK(o.end_selection(1,select,21,7)); CHECK(!o.end_build(stale,7,b));
    o.destroyed(1); CHECK(!o.lookup(100,b));
    CHECK(o.packet_count()==0); // pending writes retire with the allocation too
    NativeCameraOwnership overlap;
    overlap.constructed(1);CHECK(overlap.begin_frame(1,7));
    CHECK(!overlap.begin_frame(1,8));CHECK(!overlap.healthy());
    NativeCameraOwnership bounded;
    for (uint64_t i=1;i<=64;++i) bounded.constructed(i);
    CHECK(bounded.healthy()); bounded.constructed(65); CHECK(!bounded.healthy());
    NativeCameraOwnership lifetime;
    lifetime.constructed(10,90); CHECK(lifetime.begin_frame(10,7));
    lifetime.camera_constructed(20);
    const auto birth=lifetime.camera_lifetime(20); CHECK(birth);
    auto choose=[&] {
        auto token=lifetime.begin_selection(10,20,7); CHECK(token);
        CHECK(lifetime.end_selection(10,token,20,7));
        return lifetime.selected(10,7).value();
    };
    const auto first=choose(), second=choose();
    CHECK(first.selection!=second.selection);
    CHECK(first.camera_lifetime==birth && NativeCameraOwnership::same_camera_frame(first,second));
    auto wrong=second; wrong.camera_lifetime++; CHECK(!NativeCameraOwnership::same_camera_frame(first,wrong));
    wrong=second; wrong.frame_scope++; CHECK(!NativeCameraOwnership::same_camera_frame(first,wrong));
    wrong=second; wrong.backend++; CHECK(!NativeCameraOwnership::same_camera_frame(first,wrong));
    wrong=second; wrong.camera_lifetime=0; CHECK(!NativeCameraOwnership::same_camera_frame(wrong,wrong));
    auto pending_camera=lifetime.begin_build(10,900,7); CHECK(pending_camera.token);
    lifetime.camera_destroyed(20);
    CHECK(!lifetime.camera_lifetime(20) && !lifetime.selected(10,7));
    CHECK(!lifetime.end_build(pending_camera,7,b));
    lifetime.camera_constructed(20); CHECK(lifetime.camera_lifetime(20)!=birth);
    const auto reborn=choose(); CHECK(!NativeCameraOwnership::same_camera_frame(first,reborn));
    auto camera_build=lifetime.begin_build(10,900,7); const auto owned=lifetime.end_build(camera_build,7,b);
    CHECK(owned && owned->identity.camera_lifetime==reborn.camera_lifetime);
    lifetime.camera_destroyed(20); CHECK(!lifetime.lookup(900,b));
    CHECK(owned->bytes==b); // retained queued bytes are historical, not a live object
    lifetime.camera_constructed(20);
    auto pending_selection=lifetime.begin_selection(10,20,7); CHECK(pending_selection);
    lifetime.camera_constructed(20);
    CHECK(!lifetime.end_selection(10,pending_selection,20,7));
    o.invalidate(); CHECK(!o.healthy() && !o.begin_frame(1,7));
    std::cout << "Native camera ownership tests passed; no live hooks installed\n";
}
