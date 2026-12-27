#include "runtime/OpenXRVulkan.hpp"
#include "runtime/SimulatorSync.hpp"
#include "runtime/StockDisplayLaunch.hpp"

#include <array>
#include <iostream>

using namespace detroitvr;
using namespace detroitvr::xr_vk;

static_assert(binding(false,false)==Binding::None);
static_assert(binding(true,false)==Binding::Enable);
static_assert(binding(false,true)==Binding::Enable2);
static_assert(binding(true,true)==Binding::Enable2);
static_assert(transfer_format(VK_FORMAT_B8G8R8A8_UNORM,VK_FORMAT_R8G8B8A8_SRGB)==VK_FORMAT_B8G8R8A8_SRGB);
static_assert(transfer_format(VK_FORMAT_B8G8R8A8_UNORM,VK_FORMAT_B8G8R8A8_SRGB)==VK_FORMAT_B8G8R8A8_SRGB);
static_assert(transfer_format(VK_FORMAT_R8G8B8A8_SRGB,VK_FORMAT_B8G8R8A8_UNORM)==VK_FORMAT_R8G8B8A8_UNORM);
static_assert(transfer_format(VK_FORMAT_D32_SFLOAT,VK_FORMAT_R8G8B8A8_SRGB)==VK_FORMAT_UNDEFINED);

static_assert(instance_version(XR_MAKE_VERSION(1,0,0),XR_MAKE_VERSION(1,4,0),VK_API_VERSION_1_3)==VK_API_VERSION_1_1);
static_assert(instance_version(XR_MAKE_VERSION(1,0,1),XR_MAKE_VERSION(1,0,50),VK_API_VERSION_1_2)==VK_API_VERSION_1_0);
static_assert(instance_version(XR_MAKE_VERSION(1,2,0),XR_MAKE_VERSION(1,3,0),VK_API_VERSION_1_2)==VK_API_VERSION_1_2);
static_assert(!instance_version(XR_MAKE_VERSION(1,2,0),XR_MAKE_VERSION(1,3,0),VK_API_VERSION_1_1));
static_assert(!instance_version(XR_MAKE_VERSION(1,1,0),XR_MAKE_VERSION(1,0,0),VK_API_VERSION_1_3));

using Route=StockDisplayLaunch;
constexpr bool portable_routes() {
    for(auto name: {"SteamVR/OpenXR","Oculus","Windows Mixed Reality Runtime","Other runtime"}) {
        for(std::wstring_view mode: {L"Native",L"Synced",L"AFR",L"Mono"}) {
            const auto route=display_launch({},{},{},{},{},{},mode);
            const bool sync=mode==L"Synced";
            if(route!=(sync ? Route::Headset : mode==L"Native" ? Route::NativeHeadset :
                       mode==L"Mono" ? Route::MonoHeadset : Route::Off) ||
               !display_runtime(route,sync,false,name,false,mode) ||
                display_runtime(route,!sync,false,name,false,mode) ||
                display_runtime(route,sync,true,name,false,mode) ||
                display_runtime(route,sync,false,"OpenXR Simulator Runtime",false,mode) ||
                display_runtime(route,sync,false,"",false,mode)) return false;
        }
    }
    return true;
}
static_assert(portable_routes());
constexpr auto valve=L"C:\\Steam\\steamapps\\common\\SteamVR\\steamxr_win64.json";
static_assert(display_launch({},{},{},valve,{},{},L"Native",L"1")==Route::NativeHeadset);
static_assert(display_launch({},{},{},valve,{},{},L"Mono",L"1")==Route::MonoHeadset);
static_assert(display_launch(L"mono",{},{},L"C:\\openxr_simulator.json",L"1")==Route::MonoSimulator);
static_assert(display_launch(L"mono",{},L"atlas",L"C:\\openxr_simulator.json",L"1")==Route::Invalid);
static_assert(display_launch({},{},{},{},{},{},{},{},L"1")==Route::MonoWmr);
static_assert(display_launch({},{},{},{},{},{},L"Mono",{},L"1")==Route::Invalid);
static_assert(display_runtime(Route::MonoWmr,false,false,"Windows Mixed Reality Runtime",false,{},false,true));
static_assert(!display_runtime(Route::MonoWmr,false,false,"SteamVR/OpenXR",false,{},false,true));
static_assert(!display_runtime(Route::MonoHeadset,false,false,"OpenXR Simulator Runtime",false,L"Mono"));
static_assert(!display_runtime(Route::MonoSimulator,true,false,"OpenXR Simulator Runtime"));
static_assert(!single_display(Route::MonoHeadset) && mono_display(Route::MonoHeadset));
static_assert(display_launch({},{},{},valve,{},{},L"Synced",L"1")==Route::Headset);
static_assert(display_launch({},{},{},valve,{},{},L"AFR",L"1")==Route::Off);
static_assert(display_launch({},{},{},valve,{},{},L"AFR")==Route::Invalid);
static_assert(display_launch({},{},{},{},{},{},L"AFR",L"1")==Route::Invalid);
static_assert(display_launch({},L"1",{},valve,{},{},L"Synced",L"1")==Route::Invalid);
static_assert(display_launch({},{},{},valve,L"1",{},L"AFR",L"1")==Route::Invalid);
static_assert(display_launch({},{},{},L"C:\\openxr_simulator.json",{},{},L"AFR",L"1")==Route::Invalid);
static_assert(display_runtime(Route::Off,false,false,"SteamVR/OpenXR",false,L"AFR",true));
static_assert(!display_runtime(Route::Off,false,false,"Windows Mixed Reality Runtime",false,L"AFR",true));
static_assert(!display_runtime(Route::Off,false,false,"SteamVRFake",false,L"AFR",true));
static_assert(!display_runtime(Route::Off,false,false,"SteamVR/OpenXR",false,{},true));
static_assert(scaled_dimension(1440,8192,80)==1152 && scaled_dimension(1440,1599,120)==1599);
static_assert(!scaled_dimension(0,2048,100) && !scaled_dimension(100,0,100));
static_assert(!scaled_dimension(1440,8192,101) && !scaled_dimension(1440,8192,0));
static_assert(display_launch({},{},{},{},{},{},L"NotNative")==Route::Invalid);
static_assert(display_launch({},L"1",{},{},{},{},L"Synced")==Route::Invalid);
static_assert(display_launch({},{},{},{},{},L"1",L"Native")==Route::Invalid);
static_assert(display_launch({},{},{},L"sim.json",{},{},L"AFR")==Route::Invalid);
static_assert(!display_runtime(Route::NativeHeadset,false,false,"SteamVR/OpenXR",true));
static_assert(!display_runtime(Route::Headset,true,false,"SteamVR/OpenXR",false,L"Native"));

#define CHECK(condition) do { if(!(condition)) { std::cerr << "Failed at line " << __LINE__ << '\n'; return 1; } } while(false)
int main() {
    SimulatorSync sync;
    using Sync=SimulatorSync::Route;
    constexpr auto sim="OpenXR Simulator Runtime";
    unsigned lists=0,queries=0;
    bool advertised=false,feature=false;
    const auto enumerate=[&](uint32_t* n,VkExtensionProperties* p) {
        ++lists;
        *n=1;
        if(p) *p=advertised ? VkExtensionProperties{VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME,1} :
                              VkExtensionProperties{"VK_OTHER",1};
        return VK_SUCCESS;
    };
    const auto query=[&](VkPhysicalDeviceFeatures2* p) {
        ++queries;
        if(p->pNext==&sync.timeline && feature) sync.timeline.timelineSemaphore=VK_TRUE;
    };
    for(auto runtime:{"SteamVR/OpenXR","Windows Mixed Reality Runtime","Oculus","Simulator"})
        CHECK(sync.probe(runtime,false,VK_API_VERSION_1_1,enumerate,query)==Sync::Unchanged);
    CHECK(sync.probe(sim,true,VK_API_VERSION_1_2,enumerate,query)==Sync::Cpu);
    CHECK(sync.probe(sim,false,VK_API_VERSION_1_0,enumerate,query)==Sync::Cpu);
    CHECK(!lists && !queries);
    CHECK(sync.probe(sim,false,VK_API_VERSION_1_1,enumerate,query)==Sync::Cpu && !queries && lists==2);
    advertised=true;
    CHECK(sync.probe(sim,false,VK_API_VERSION_1_1,enumerate,query)==Sync::Cpu && queries==1);
    feature=true;
    CHECK(sync.probe(sim,false,VK_API_VERSION_1_1,enumerate,query)==Sync::Extension && lists==6);
    CHECK(sync.probe(sim,false,VK_API_VERSION_1_2,enumerate,query)==Sync::Core && lists==6);
    feature=false;
    CHECK(sync.probe(sim,false,VK_API_VERSION_1_3,enumerate,query)==Sync::Cpu && !sync.timeline.timelineSemaphore);
    auto key=headset_id("SteamVR/OpenXR",42,"One");
    CHECK(key.size()==16 && key==headset_id("SteamVR/OpenXR",42,"One"));
    CHECK(key!=headset_id("SteamVR/OpenXR",42,"Two") && key!=headset_id("Vendor",42,"One") &&
        key!=headset_id("SteamVR/OpenXR",43,"One"));
    CHECK(headset_id("Vendor",42,"").empty());
    CHECK(headset_filename(L"0123456789ABCDEF")==L"Preferences-XR-0123456789ABCDEF.ini");
    CHECK(headset_filename(L"..\\3456789ABCDEF").empty() && headset_filename(L"0123456789abcdef").empty());
    const std::array<int64_t,3> choices{VK_FORMAT_D32_SFLOAT,VK_FORMAT_R8G8B8A8_UNORM,VK_FORMAT_B8G8R8A8_SRGB};
    CHECK(color_format(choices)==VK_FORMAT_B8G8R8A8_SRGB);
    CHECK(color_format(std::span(choices).first(2))==VK_FORMAT_R8G8B8A8_UNORM);
    CHECK(color_format(std::span(choices).first(1))==VK_FORMAT_UNDEFINED);
    CHECK(color_format({})==VK_FORMAT_UNDEFINED);

    ExtensionList list;
    const auto feed=[&](std::string_view bytes) {
        return list.read([&](uint32_t capacity,uint32_t* count,char* out) {
            *count=static_cast<uint32_t>(bytes.size());
            if(capacity) {
                if(!out || capacity<*count) return XR_ERROR_SIZE_INSUFFICIENT;
                std::memcpy(out,bytes.data(),*count);
            } else if(out) return XR_ERROR_VALIDATION_FAILURE;
            return XR_SUCCESS;
        });
    };
    using namespace std::string_view_literals;
    VkInstanceCreateInfo instance{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    CHECK(feed(" VK_KHR_surface  VK_KHR_win32_surface VK_KHR_surface \0"sv));
    list.apply(instance);
    CHECK(instance.enabledExtensionCount==2);
    CHECK(instance.ppEnabledExtensionNames[0]=="VK_KHR_surface"sv);
    CHECK(instance.ppEnabledExtensionNames[1]=="VK_KHR_win32_surface"sv);
    VkDeviceCreateInfo device{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    CHECK(feed("VK_KHR_swapchain\0"sv));
    list.apply(device);
    CHECK(device.enabledExtensionCount==1 && device.ppEnabledExtensionNames[0]=="VK_KHR_swapchain"sv);
    CHECK(feed("\0"sv));
    list.apply(device);
    CHECK(!device.enabledExtensionCount && !device.ppEnabledExtensionNames);
    CHECK(feed({}));
    CHECK(!feed("VK_truncated"sv));
    CHECK(!feed("VK_good\0VK_bad\0"sv));
    CHECK(!feed("XR_wrong\0"sv));
    CHECK(!list.read([](uint32_t,uint32_t*,char*){return XR_ERROR_RUNTIME_FAILURE;}));
    CHECK(!list.read([](uint32_t n,uint32_t* count,char*){*count=n+1;return XR_SUCCESS;}));
    return 0;
}
