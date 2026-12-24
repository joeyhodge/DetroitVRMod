#include "engine/NativeCullingScratch.hpp"

#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <type_traits>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/type_ptr.hpp>

using namespace detroitvr;
using namespace detroitvr::stereo;
#define CHECK(x) do { if (!(x)) { std::cerr << "FAILED line " << __LINE__ << ": " #x "\n"; std::exit(1); } } while (0)

namespace {
constexpr size_t case_count=32;
template<class T, class Buffer> T read(const Buffer& b, size_t offset) {
    T value; std::memcpy(&value,b.data()+offset,sizeof(value)); return value;
}
template<class Buffer, class T> void put(Buffer& b, size_t offset, const T& value) {
    std::memcpy(b.data()+offset,&value,sizeof(value));
}
template<class T> void store(uintptr_t address, size_t offset, const T& value) {
    std::memcpy(reinterpret_cast<void*>(address+offset),&value,sizeof(value));
}
Matrix4 save(const glm::mat4& value) {
    Matrix4 m; std::memcpy(m.data(),glm::value_ptr(value),sizeof(m)); return m;
}
struct Fixture {
    std::array<std::byte,NativeCullingScratch::component_size> component{};
    std::array<std::byte,NativeCullingScratch::settings_size> settings{};
    PrivateEyeCamera eye;
    std::optional<float> far_override;
};
Fixture fixture(size_t index) {
    Fixture f;
    f.component.fill(std::byte{0x5a}); f.settings.fill(std::byte{0x96});
    f.component[0x192]=std::byte{static_cast<uint8_t>((index>>1)&1)};
    f.component[0x450]=std::byte{};
    f.settings[0x83]=std::byte{};
    f.settings[0x85]=std::byte{static_cast<uint8_t>(index&1)};
    put(f.component,0x194,0.2f); put(f.component,0x198,333.0f);
    put(f.component,0x1c8,1.0f); put(f.component,0x1ec,1.0f); put(f.component,0x56c,1.0f);
    for (auto offset : {0x1f0,0x1f4,0x1f8,0x1fc,0x3ec,0x3f0}) put(f.component,offset,0.25f);
    if (index&4) f.far_override=37.0f;
    glm::mat4 projection{0};
    projection[0][0]=(index&8) ? -1.5f : 1.5f;
    projection[1][1]=(index&16) ? -1.8f : 1.8f;
    projection[2][3]=-1; projection[2][2]=0.00001f; projection[3][2]=0.1f;
    auto world=glm::translate(glm::mat4{1},glm::vec3{3+float(index)*0.1f,1.7f,-4});
    world=glm::rotate(world,float(index)*0.013f,glm::vec3{0,1,0});
    world=glm::rotate(world,float(index)*-0.009f,glm::vec3{1,0,0});
    world=glm::rotate(world,float(index)*0.005f,glm::vec3{0,0,1});
    auto local=glm::translate(glm::mat4{1},glm::vec3{0.1f,0.03f,-0.08f});
    local=glm::rotate(local,0.12f,glm::vec3{0,1,0});
    PrivateCameraFamily family;
    const std::array poses{glm::translate(local,glm::vec3{-0.032f,0,0}),
        glm::translate(local,glm::vec3{0.032f,0,0})};
    CHECK(prepare_private_camera_family({save(glm::inverse(world)),save(projection),{0.004f,-0.003f}},
        {save(poses[0]),save(poses[1])},
        {FieldOfView{-0.8f,1.0f,-0.7f,0.85f},FieldOfView{-1.0f,0.8f,-0.7f,0.85f}},family));
    f.eye=family.eyes[index&1];
    return f;
}
NativeCullingScratch::Call begin(NativeCullingScratch& scratch, const Fixture& f) {
    CHECK(scratch.prepare(f.component,f.settings,f.eye,f.far_override));
    NativeCullingScratch::Call call;
    CHECK(scratch.begin(0x10006000,call));
    CHECK(call.unused_first==0x10006000 && call.native_stereo==0 && call.alternate==0);
    for (auto p : {call.settings,call.component,call.primary_frustum}) CHECK(p && p%16==0);
    const auto ref=*reinterpret_cast<const uintptr_t*>(call.component+0x148);
    CHECK(ref && ref%16==0 && *reinterpret_cast<const uint32_t*>(ref)==(1<<21));
    const auto node=*reinterpret_cast<const uintptr_t*>(ref+0x30);
    CHECK(node && node%16==0 && *reinterpret_cast<const uint32_t*>(node+0x120)==2);
    CHECK(std::memcmp(reinterpret_cast<const void*>(node+0x80),f.eye.inverse_view.data(),64)==0);
    for (auto offset : {0x1f0,0x1f4,0x1f8,0x1fc,0x3ec,0x3f0})
        CHECK(*reinterpret_cast<const float*>(call.component+offset)==0);
    CHECK(*reinterpret_cast<const float*>(call.component+0x1a8)==1);
    return call;
}
// Synthetic outputs test rejection/state handling only. The separate offline
// oracle executes the entire unmodified original builder on C++-emitted inputs.
void synthetic_outputs(const NativeCullingScratch::Call& call, const Fixture& f, bool narrow=false) {
    glm::mat4 p{0};
    p[1][1]=1/std::tan(call.vertical_fov*0.5f); p[0][0]=p[1][1]/call.aspect;
    if (narrow) { p[0][0]*=2; p[1][1]*=2; }
    p[2][3]=-1; p[2][2]=0.00001f; p[3][2]=0.1f;
    const auto projection=save(p);
    const auto custom=f.component[0x192]==std::byte{1};
    const float near=custom ? 0.2f : 0.1f, far=custom ? 333.0f : 10000.0f;
    QuanticCullingFrustum component,primary;
    CHECK(prepare_quantic_culling_frustum(projection,f.eye.inverse_view,near,f.far_override.value_or(far),component));
    CHECK(prepare_quantic_culling_frustum(projection,f.eye.inverse_view,near,far,primary));
    store(call.component,0x19c,call.vertical_fov); store(call.component,0x1a4,call.aspect);
    store(call.component,0x340,f.eye.view); store(call.component,0x300,projection); store(call.component,0x410,projection);
    store(call.component,0x470,component); store(call.component,0x3d8,uint8_t{});
    store(call.primary_frustum,0,primary);
}
template<class T> void binary(const std::filesystem::path& p, const T& value) {
    std::ofstream file(p,std::ios::binary);
    CHECK(file.write(reinterpret_cast<const char*>(&value),sizeof(value)));
}
template<class T> T load(const std::filesystem::path& p) {
    CHECK(std::filesystem::file_size(p)==sizeof(T)); T value;
    std::ifstream file(p,std::ios::binary);
    CHECK(file.read(reinterpret_cast<char*>(&value),sizeof(value))); return value;
}
std::string name(size_t index) {
    return "case-"+std::to_string(1000+index).substr(1);
}
void emit(const std::filesystem::path& directory) {
    CHECK(std::filesystem::create_directories(directory));
    for (size_t index{}; index<case_count; ++index) {
        const auto f=fixture(index); NativeCullingScratch scratch; const auto call=begin(scratch,f);
        const auto base=directory/name(index);
        auto component=*reinterpret_cast<const decltype(f.component)*>(call.component);
        const auto ref=*reinterpret_cast<const uintptr_t*>(call.component+0x148);
        auto reference=*reinterpret_cast<const std::array<std::byte,0x40>*>(ref);
        const auto node=*reinterpret_cast<const uintptr_t*>(ref+0x30);
        // Only serialized pointers relocate; the C++ self-referential records
        // have already been checked at their real host addresses above.
        put(component,0x148,uintptr_t{0x10002000}); put(reference,0x30,uintptr_t{0x10003000});
        binary(base.string()+"-input-component.bin",component);
        binary(base.string()+"-input-reference.bin",reference);
        binary(base.string()+"-input-node.bin",*reinterpret_cast<const std::array<std::byte,0x140>*>(node));
        binary(base.string()+"-input-settings.bin",*reinterpret_cast<const decltype(f.settings)*>(call.settings));
        binary(base.string()+"-input-arguments.bin",std::array{call.aspect,call.vertical_fov});
        binary(base.string()+"-input-eye.bin",std::array{f.eye.view,f.eye.inverse_view,f.eye.projection,
            f.eye.unjittered_projection,f.eye.view_projection,f.eye.unjittered_view_projection,f.eye.inverse_view_projection});
        binary(base.string()+"-input-range.bin",std::array{f.far_override ? 1.0f : 0.0f,f.far_override.value_or(0.0f)});
    }
    std::cout << "Emitted " << case_count << " C++ private input records; no engine code invoked\n";
}
void verify(const std::filesystem::path& directory) {
    size_t count{};
    for (size_t index{}; index<case_count; ++index) for (int convention : {1,2}) {
        const auto f=fixture(index); NativeCullingScratch scratch; const auto call=begin(scratch,f);
        const auto base=directory/(name(index)+"-native-"+std::to_string(convention));
        auto component=load<decltype(f.component)>(base.string()+"-component.bin");
        CHECK(read<uintptr_t>(component,0x148)==0x10002000);
        put(component,0x148,*reinterpret_cast<const uintptr_t*>(call.component+0x148));
        std::memcpy(reinterpret_cast<void*>(call.component),component.data(),component.size());
        store(call.primary_frustum,0,load<QuanticCullingFrustum>(base.string()+"-primary.bin"));
        CHECK(scratch.complete());
        CHECK(scratch.result() && scratch.state()==NativeCullingScratch::State::Validated);
        const auto viewport=load<std::array<std::byte,0x2800>>(base.string()+"-published-viewport.bin");
        CHECK(read<Matrix4>(viewport,0x16f0)==scratch.result()->view);
        CHECK(read<Matrix4>(viewport,0x1730)==scratch.result()->projection);
        CHECK(read<QuanticCullingFrustum>(viewport,0x13a0).values==scratch.result()->primary_frustum.values);
        const auto position=read<std::array<float,4>>(viewport,0x1390);
        CHECK(std::equal(position.begin(),position.end(),scratch.result()->primary_frustum.values.begin()+24));
        CHECK(f.component==fixture(index).component && f.settings==fixture(index).settings);
        ++count;
    }
    std::cout << "Validated " << count << " complete original-code outputs using C++ private inputs; no applied live visibility\n";
}
void tests() {
    static_assert(!std::is_copy_constructible_v<NativeCullingScratch> && !std::is_move_constructible_v<NativeCullingScratch>);
    NativeCullingScratch scratch;
    CHECK(!scratch.result() && !scratch.complete());
    NativeCullingScratch::Call untouched{123};
    CHECK(!scratch.begin(0x10006000,untouched) && untouched.unused_first==123);
    for (size_t index{}; index<case_count; ++index) {
        const auto f=fixture(index), original=f; const auto call=begin(scratch,f);
        CHECK(!scratch.result() && !scratch.reset());
        CHECK(!scratch.prepare(f.component,f.settings,f.eye,f.far_override));
        CHECK(!scratch.begin(0x10006000,untouched) && untouched.unused_first==123);
        synthetic_outputs(call,f); CHECK(scratch.complete());
        CHECK(scratch.result() && !scratch.complete());
        const auto retained=*scratch.result();
        store(call.component,0x340,save(glm::mat4{1}));
        CHECK(scratch.result()->view==retained.view && scratch.result()->primary_frustum.values==retained.primary_frustum.values);
        CHECK(f.component==original.component && f.settings==original.settings);
        CHECK(scratch.reset() && !scratch.result());
    }
    for (int mode{}; mode<17; ++mode) {
        auto f=fixture(2);
        switch(mode) {
        case 0: f.component[0x192]=std::byte{2}; break;
        case 1: f.component[0x450]=std::byte{1}; break;
        case 2: put(f.component,0x194,0.0f); break;
        case 3: put(f.component,0x198,0.1f); break;
        case 4: put(f.component,0x194,std::numeric_limits<float>::quiet_NaN()); break;
        case 5: f.far_override=0.1f; break;
        case 6: f.far_override=std::numeric_limits<float>::infinity(); break;
        case 7: f.eye.view[0]*=1.1f; break;
        case 8: f.eye.inverse_view[12]+=0.1f; break;
        case 9: f.eye.projection[2]=0.1f; break;
        case 10: f.eye.unjittered_projection[11]=1; break;
        case 11: f.eye.inverse_view_projection[0]=std::numeric_limits<float>::quiet_NaN(); break;
        case 12: f.eye.view_projection[0]+=1; break;
        case 13: f.eye.unjittered_view_projection[4]+=1; break;
        case 14: f.component={}; break; // Valid range flag but a truncated input span.
        case 15: f.settings={}; break;
        case 16: f.settings[0x83]=std::byte{1}; break;
        }
        CHECK(!scratch.prepare(std::span{f.component}.first(mode==14 ? 0x5ff : 0x600),
            std::span{f.settings}.first(mode==15 ? 0x8f : 0x90),f.eye,f.far_override));
        CHECK(!scratch.result());
    }
    for (int mode{}; mode<14; ++mode) {
        const auto f=fixture(3); const auto call=begin(scratch,f);
        if (mode!=0) synthetic_outputs(call,f,mode==12);
        const auto ref=*reinterpret_cast<const uintptr_t*>(call.component+0x148);
        const auto node=*reinterpret_cast<const uintptr_t*>(ref+0x30);
        switch(mode) {
        case 1: store(call.component,0x340,save(glm::mat4{1})); break;
        case 2: store(call.component,0x470,1.0f); break;
        case 3: store(call.primary_frustum,0,1.0f); break;
        case 4: store(call.component,0x19c,0.5f); break;
        case 5: store(call.component,0x1a4,0.5f); break;
        case 6: store(call.component,0x100,uint8_t{1}); break;
        case 7: store(call.settings,0x85,uint8_t{0}); break;
        case 8: store(ref,0,uint32_t{}); break;
        case 9: store(node,0x120,uint32_t{}); break;
        case 10: store(call.component,0x3d8,uint8_t{1}); break;
        case 11: store(call.component,0x470+57*4,30.0f); break;
        case 13: store(call.component,0x1e4,std::numeric_limits<float>::quiet_NaN()); break;
        }
        CHECK(!scratch.complete() && !scratch.result());
        CHECK(scratch.state()==NativeCullingScratch::State::Rejected);
        CHECK(scratch.reset());
    }
    const auto f=fixture(0);
    CHECK(scratch.prepare(f.component,f.settings,f.eye));
    CHECK(scratch.begin(0,untouched));
    CHECK(untouched.unused_first==0 && scratch.state()==NativeCullingScratch::State::AwaitingMath);
    std::cout << "Native culling scratch state/isolation/coverage rejection tests passed\n";
}
} // namespace

int main(int argc, char** argv) {
    if (argc==1) tests();
    else if (argc==3 && std::string{argv[1]}=="--emit") emit(argv[2]);
    else if (argc==3 && std::string{argv[1]}=="--verify") verify(argv[2]);
    else { std::cerr << "Expected --emit DIRECTORY or --verify DIRECTORY\n"; return 2; }
}
