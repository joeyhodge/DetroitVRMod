#include "engine/NativeCameraMathEnvironment.hpp"

#include <array>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <limits>
#include <map>
#include <vector>

using namespace detroitvr;
#define CHECK(x) do {if(!(x)){std::cerr<<"FAILED "<<__LINE__<<": " #x "\n";std::exit(1);}}while(0)
namespace {
struct Memory {
    static constexpr uint64_t base=0x140000000,display=0x30000000;
    std::map<uint64_t,std::vector<std::byte>> bytes;
    uint64_t unreadable{};
    bool replace_display{},throw_read{};
    unsigned pointer_reads{};
    template<class T> void put(uint64_t at,const T& value) {
        auto& b=bytes[at];b.resize(sizeof(value));std::memcpy(b.data(),&value,sizeof(value));
    }
    Memory() {
        put(base+0x2a10158,display);put(display+0x20,uint64_t{1});put(display+0x1394,1.0f);
        put(base+0x2a17300,uint64_t{1});put(base+0x2a10161,uint8_t{});
        put(base+0x2b1efc0,stereo::Matrix4{1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1});
    }
    bool read(uint64_t at,void* out,size_t size) {
        if(throw_read) throw 1;
        if(at==unreadable) return false;
        if(at==base+0x2a10158 && ++pointer_reads==2 && replace_display) put(at,display+8);
        const auto it=bytes.find(at);
        if(it==bytes.end() || size!=it->second.size()) return false;
        std::memcpy(out,it->second.data(),size);return true;
    }
    auto sample(uint64_t module=base) {
        return read_native_camera_math_environment(module,[&](auto at,auto out,auto size){return read(at,out,size);});
    }
};
}
int main() {
    CHECK(!NativeCameraMathEnvironment{}.valid());
    for(uint64_t device:{0u,1u}) for(uint64_t reverse:{uint64_t{},uint64_t{1},uint64_t{32},uint64_t{256},uint64_t{0x1122334400}}) for(float scale:{0.5f,1.0f,1.7f}) {
        Memory m;m.put(m.display+0x20,device);m.put(m.base+0x2a17300,reverse);m.put(m.display+0x1394,scale);
        const auto environment=m.sample();CHECK(environment && environment->valid());
        CHECK(environment->projection_convention()==(device && reverse ? 2u : 1u));
        CHECK(environment->display_scale==scale && !environment->component_far_override);
        auto changed=*environment;changed.device+=1;CHECK(changed!=*environment);
        changed=*environment;changed.identity[4]=0.1f;CHECK(!changed.valid());
        // Disabled far control deliberately has no readable distance slot.
        m.put(m.base+0x2a10161,uint8_t{1});m.put(m.base+0x2a10188,37.0f);
        const auto far=m.sample();CHECK(far && far->component_far_override==37 && *far!=*environment);
    }
    for(auto address:{Memory::base+0x2a10158,Memory::display+0x20,Memory::display+0x1394,
                     Memory::base+0x2a17300,Memory::base+0x2a10161,Memory::base+0x2b1efc0}) {
        Memory m;m.unreadable=address;CHECK(!m.sample());
    }
    for(int scenario{};scenario<15;++scenario) {
        Memory m;
        switch(scenario) {
        case 0:m.put(m.base+0x2a10158,uint64_t{});break;
        case 1:m.put(m.base+0x2a10158,m.display+1);break;
        case 2:m.put(m.display+0x1394,0.0f);break;
        case 3:m.put(m.display+0x1394,-1.0f);break;
        case 4:m.put(m.display+0x1394,std::numeric_limits<float>::infinity());break;
        case 5:m.put(m.display+0x1394,std::numeric_limits<float>::quiet_NaN());break;
        case 6:m.put(m.base+0x2b1efc0,stereo::Matrix4{std::numeric_limits<float>::quiet_NaN()});break;
        case 7:m.put(m.base+0x2a10161,uint8_t{2});m.unreadable=m.base+0x2a10188;break;
        case 8:m.put(m.base+0x2a10161,uint8_t{1});break;
        case 9:m.put(m.base+0x2a10161,uint8_t{1});m.put(m.base+0x2a10188,-1.0f);break;
        case 10:m.put(m.base+0x2a10161,uint8_t{1});m.put(m.base+0x2a10188,std::numeric_limits<float>::infinity());break;
        case 11:m.put(m.base+0x2b1efc0,stereo::Matrix4{});break;
        case 12:m.replace_display=true;break;
        case 13:CHECK(!m.sample(UINT64_MAX-0xfff));continue;
        case 14:CHECK(!m.sample(m.base+1));continue;
        }
        CHECK(!m.sample());
    }
    Memory m;m.throw_read=true;bool caught{};
    try {m.sample();} catch(int){caught=true;}
    CHECK(caught); // The observer owns exception/lease cancellation, not this reader.
    std::cout<<"Native camera math environment: bounded sampling, projection modes, non-unit scales and rejection checks pass; not native application\n";
}
