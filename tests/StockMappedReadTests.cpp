#include "common/StockMappedRead.hpp"

#include <Windows.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <string_view>

namespace {
using Byte=unsigned char;
constexpr size_t page=4096;
bool check_reads(Byte* mapped) {
    std::array<Byte,page> reference{};
    for(size_t i=0;i<page;++i) reference[i]=Byte(i*17+i/13);
    std::memcpy(mapped,reference.data(),page);
    MemoryBarrier();
    std::array<Byte,page+128> dst;
    for(size_t off=0;off<64;++off) {
        const auto offset=1+(off*13)%64;
        for(const size_t bytes:std::array<size_t,12>{1,4,63,64,255,256,257,319,320,1536,2816,page-off}) {
            dst.fill(0xa7);
            detroitvr::copy_mapped_input(dst.data()+offset,mapped+off,bytes);
            if(std::memcmp(dst.data()+offset,reference.data()+off,bytes) ||
                !std::all_of(dst.begin(),dst.begin()+offset,[](Byte b){return b==0xa7;}) ||
                !std::all_of(dst.begin()+offset+bytes,dst.end(),[](Byte b){return b==0xa7;})) return false;
        }
    }
    return true;
}

// Optional local comparison, not a timing assertion in CI.
using Copy=void (*)(void*,const void*,size_t);
__declspec(noinline) double measure(Copy copy,const Byte* input,size_t n) {
    using Clock=std::chrono::steady_clock;
    std::array<Byte,page> dst{};
    constexpr unsigned repeats=12000;
    const auto start=Clock::now();
    for(unsigned i=0;i<repeats;++i) copy(dst.data(),input+(i%8)*64,n);
    return std::chrono::duration<double,std::micro>(Clock::now()-start).count()/repeats;
}
}

int main(int argc,char** argv) {
    const bool compare=argc>1 && std::string_view(argv[1])=="--compare";
    for(bool wc:{false,true}) {
        auto* region=static_cast<Byte*>(VirtualAlloc(nullptr,page*3,MEM_RESERVE|MEM_COMMIT,
            PAGE_READWRITE|(wc ? PAGE_WRITECOMBINE : 0)));
        if(!region && wc) {std::puts("WC allocation unavailable");continue;}
        DWORD old{};
        if(!region || !VirtualProtect(region,page,PAGE_NOACCESS,&old) ||
            !VirtualProtect(region+2*page,page,PAGE_NOACCESS,&old)) return 1;
        auto* mapped=region+page;
        if(!check_reads(mapped)) return 2;
        if(compare) for(auto bytes:{256,1536,2816}) {
            auto baseline=measure([](void* d,const void* s,size_t n){std::memcpy(d,s,n);},mapped,bytes);
            auto stream=measure(detroitvr::copy_mapped_input,mapped,bytes);
            std::printf("%s %d bytes: memcpy %.3f us; mapped %.3f us\n",wc?"WC":"WB",bytes,baseline,stream);
        }
        if(!VirtualFree(region,0,MEM_RELEASE)) return 3;
    }
    return 0;
}
