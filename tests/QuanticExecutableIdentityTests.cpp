#include "common/QuanticExecutableIdentity.hpp"
#include "common/QuanticGraphicsLayout.hpp"
#include "runtime/StockDisplayLaunch.hpp"

#include <cstdlib>
#include <iostream>
#include <string>

int main() {
    using namespace detroitvr;
    using namespace stock_layout;
    constexpr auto sim=L"D:\\test\\openxr_simulator.json";
    using R=StockDisplayLaunch;
    static_assert(epic_simulator_route(L"Native",R::NativeFrame,sim,L"1"));
    static_assert(epic_simulator_route(L"Synced",R::Simulator,sim,L"1"));
    static_assert(epic_simulator_route(L"Mono",R::MonoSimulator,sim,L"1"));
    static_assert(epic_simulator_route(L"AFR",R::Off,sim,L"1"));
    static_assert(!epic_simulator_route(L"Synced",R::NativeFrame,sim,L"1"));
    static_assert(!epic_simulator_route(L"Native",R::NativeHeadset,sim,L"1"));
    static_assert(!epic_simulator_route(L"Native",R::Targets,sim,L"1"));
    static_assert(!epic_simulator_route(L"AFR",R::Off,L"",L"1"));
    static_assert(!epic_simulator_route(L"AFR",R::Off,sim,L""));
    constexpr auto id=L"1234567890ABCDEF";
    static_assert(EpicLaunch{L"Native",{}, {}}.matches(R::NativeFrame,sim,L"1",{},{}));
    static_assert(!EpicLaunch{L"Native",L"Native",{}}.matches(R::NativeFrame,sim,L"1",{},{}));
    static_assert(!EpicLaunch{{},L"Native",{}}.matches(R::NativeHeadset,sim,L"1",{},{}));
    static_assert(!EpicLaunch{{},L"Native",{}}.matches(R::NativeHeadset,{},{},L"Native",id));
    static_assert(!EpicLaunch{{},{},L"Native"}.matches(R::NativeHeadset,{},{},L"Native",{}));
    static_assert(!EpicLaunch{{},{},L"AFR"}.matches(R::Off,{},{},L"Mono",id));
    static_assert(!EpicLaunch{}.matches(R::Off,{},{},{},{}));
    static_assert(!epic_runtime_matches(false,true,"OpenXR Simulator Runtime"));
    static_assert(!epic_runtime_matches(true,false,"Windows Mixed Reality Runtime"));
    static_assert(!epic_runtime_matches(false,true,"SteamVR"));
    static_assert(epic_runtime_matches(false,true,"Windows Mixed Reality Runtime"));
    constexpr std::wstring_view modes[]{L"Native",L"Synced",L"Mono",L"AFR"};
    constexpr R headset[]{R::NativeHeadset,R::Headset,R::MonoHeadset,R::Off};
    constexpr R legacy[]{R::NativeHeadset,R::Headset,R::MonoWmr,R::Off};
    for(size_t i=0;i<4;++i) for(size_t j=0;j<4;++j) {
        const bool match=i==j;
        if(EpicLaunch{{},modes[i],{}}.matches(legacy[j],{},{},{},{})!=match ||
           EpicLaunch{{},{},modes[i]}.matches(headset[j],{},{},modes[i],id)!=match ||
           !display_runtime(legacy[j],j==1,j==1,"Windows Mixed Reality Runtime",j==0,{},false,j==2))
            return EXIT_FAILURE;
    }
    static_assert(display_runtime(R::NativeHeadset,false,false,"Windows Mixed Reality Runtime",true));
    static_assert(!display_runtime(R::NativeHeadset,false,false,"OpenXR Simulator Runtime",true));
    static_assert(!display_runtime(R::NativeHeadset,false,false,"SteamVR",true));
    static_assert(!known_quantic_executable_hash(epic_digest));
    static_assert(matches_epic(epic_digest,57782272,0x388f000,1692210558));
    static_assert(!matches_epic(kQuanticVerifiedSteamHash,57782272,0x388f000,1692210558));
    static_assert(!matches_epic(epic_digest,57782271,0x388f000,1692210558));
    static_assert(!matches_epic(epic_digest,57782272,0x38c1000,1692210558));
    static_assert(!matches_epic(epic_digest,57782272,0x388f000,1692212211));
    static_assert(Site(0x2a111f0).epic==0x2a13280 && Site(0x2a12270).epic==0x2a12280);
    static_assert(Site(0x16b829).epic==0x16bec9 && Site(0x34286b).epic==0x342f9b);
    static_assert(Site(0x33f0de).epic==0x33f80e && Site(0x33f8ba).epic==0x33ffea);
    static_assert(Site(0x1dfdba0).epic==0x1dfeb00 && Site(0x1da6468).epic==0x1da7558);
    static_assert(Site(0x2a10158).epic==0x2a111e8 && Site(0x2a17300).epic==0x2a18398);
    static_assert(Site(0x65c350).epic==0x65ca90 && Site(0x191e8e).epic==0x19252e && Site(0x1510f5).epic==0x151795);
    if(rva(0x2a10158)!=0x2a10158) return EXIT_FAILURE;
    const auto accept=[](const auto&){return true;};
    if(!verify_epic_regions(accept,accept)) return EXIT_FAILURE;
    for(const auto& block:epic_code) {
        if(verify_epic_regions([&](const auto& p){return p.rva!=block.rva;},accept)) return EXIT_FAILURE;
    }
    for(const auto& slot:epic_slots) {
        if(verify_epic_regions(accept,[&](const auto& p){return p.location!=slot.location;})) return EXIT_FAILURE;
    }
    epic_active.store(true);
    if(rva(0x2a10158)!=0x2a111e8 || rva(0x2cbf51)!=0x2cc681) return EXIT_FAILURE;
    static_assert(kQuanticExecutableHashes.size() == 2);
    static_assert(known_quantic_executable_hash(kQuanticExecutableHashes[0]));
    static_assert(known_quantic_executable_hash(kQuanticExecutableHashes[1]));
    for (const auto accepted : kQuanticExecutableHashes) {
        for (size_t i{}; i < accepted.size(); ++i) {
            auto changed = std::string(accepted);
            changed[i] = changed[i] == '0' ? '1' : '0';
            if (known_quantic_executable_hash(changed)) return EXIT_FAILURE;
        }
        if (known_quantic_executable_hash(accepted.substr(1)) ||
            known_quantic_executable_hash(std::string(accepted) + "0")) return EXIT_FAILURE;
    }
    if (known_quantic_executable_hash("") || known_quantic_executable_hash(std::string(64, '0')))
        return EXIT_FAILURE;
    std::cout << "Exact native executable identity allowlist passed (no hook/game execution).\n";
    return EXIT_SUCCESS;
}
