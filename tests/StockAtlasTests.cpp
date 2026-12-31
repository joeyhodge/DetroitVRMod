#include "common/StockAtlasFrame.hpp"
#include "common/NativeOutput.hpp"
#include "common/MultiviewSupport.hpp"
#include "common/StockTextureQuality.hpp"
#include "runtime/StockEyeContinuity.hpp"
#include "layer/StockAtlasReflection.hpp"
#include "layer/StockAtlasMarker.hpp"
#include "layer/StockAtlasPortal.hpp"
#include "layer/StockMultiview.hpp"
#include "layer/StockMultiviewGuard.hpp"
#include "layer/StockGuidePool.hpp"
#include <filesystem>
#include <fstream>
#include <iostream>

using namespace detroitvr;
using namespace detroitvr::atlas;
namespace fs=std::filesystem;
#define CHECK(v) do { if(!(v)) {std::cerr<<"Atlas check failed: "<<#v<<" line "<<__LINE__<<"\n";return 1;} } while(false)

static std::vector<uint32_t> read_spv(const fs::path& file) {
    const auto bytes=fs::file_size(file);
    if(bytes%4 || bytes>1024*1024) return {};
    std::vector<uint32_t> words(bytes/4);
    if(!std::ifstream(file,std::ios::binary).read(reinterpret_cast<char*>(words.data()),bytes)) return {};
    return words;
}
int main(int argc,char** argv) {
    {
        using Route=StockDisplayLaunch;
        using Trial=mv::Trial;
        static_assert(reconstruction::guide_size(reconstruction::maximum_plane));
        static_assert(!reconstruction::guide_size(0) && !reconstruction::guide_size(reconstruction::ultra_plane));
        static_assert(!reconstruction::guide_size(reconstruction::ultra_plane,{2880,2000}));
        static_assert(reconstruction::guide_size(reconstruction::ultra_plane,{3200,1800}));
        static_assert(!reconstruction::guide_size(3840ull*2160*4,{3840,2160}));
        mv::Support support{};
        CHECK(mv::probe({},nullptr,{},VK_API_VERSION_1_1,support)!=nullptr);
        support={2,2,4096,true,true,true};
        CHECK(!support.unavailable());
        for(auto field:{&mv::Support::views,&mv::Support::viewports}) {
            auto limited=support;
            limited.*field=1;
            CHECK(limited.unavailable()!=nullptr);
        }
        for(auto field:{&mv::Support::multiview,&mv::Support::multiViewport,&mv::Support::viewportIndex}) {
            auto limited=support;
            limited.*field=false;
            CHECK(limited.unavailable()!=nullptr);
        }
        const auto wmr=[](std::wstring_view key) -> std::wstring_view {
            return key==L"DETROITVR_WMR_NATIVE" || key==L"DETROITVR_WMR_MULTIVIEW" ||
                   key==L"DETROITVR_GPU_COPY" || key==L"DETROITVR_STABLE_COLOR" ||
                   key==L"DETROITVR_EXPAND_TILES" ? L"1" : L"";
        };
        CHECK(mv::trial(Route::NativeHeadset,wmr)==Trial::Desktop);
        for(auto route:{Route::NativeFrame,Route::Atlas,Route::Headset,Route::MonoWmr,Route::Off,Route::Invalid})
            CHECK(mv::trial(route,wmr)==Trial::Off);
        for(auto key:{L"DETROITVR_WMR_NATIVE",L"DETROITVR_WMR_MULTIVIEW",L"DETROITVR_MULTIVIEW",
                      L"DETROITVR_OPENXR_MULTIVIEW",L"DETROITVR_NATIVE_OUTPUT",L"DETROITVR_SCENE_PERCENT",L"DETROITVR_OPENXR_MODE",
                      L"SIMXR_DATA_DIR",L"XR_RUNTIME_JSON",L"DETROITVR_GPU_COPY",L"DETROITVR_EXPAND_TILES",
                      L"DETROITVR_STABLE_COLOR",L"DETROITVR_ADAPTIVE_COLOR",L"DETROITVR_CLARITY",L"DETROITVR_REPROJECT"}) {
            const auto changed=[&](std::wstring_view k){return k==key ? (!wmr(k).empty() ? L"" : L"?") : wmr(k);};
            CHECK(mv::trial(Route::NativeHeadset,changed)==Trial::Off);
        }
        for(std::wstring_view level:{L"1",L"2",L"?"}) {
            const auto sim=[&](std::wstring_view k) {
                return k==L"DETROITVR_MULTIVIEW" ? level : k==L"SIMXR_DATA_DIR" ? L"?" : L"";
            };
            CHECK(mv::trial(Route::NativeFrame,sim)==(level==L"1" ? Trial::Audit : level==L"2" ? Trial::Simulator : Trial::Off));
            CHECK(mv::trial(Route::NativeHeadset,sim)==Trial::Off);
        }
        CHECK(mv::within_extent(Trial::Desktop,1850,1041) && mv::within_extent(Trial::Desktop,1920,1080));
        CHECK(!mv::within_extent(Trial::Desktop,1922,1080) && !mv::within_extent(Trial::Desktop,1920,1081));
        CHECK(!mv::within_extent(Trial::Desktop,1919,1080) && !mv::within_extent(Trial::Desktop,0,1080));
        CHECK(mv::within_extent(Trial::Simulator,2560,1440) && !mv::within_extent(Trial::Simulator,2880,1620));
        CHECK(!mv::within_extent(Trial::Simulator,2688,1512) && !mv::within_extent(Trial::Simulator,3200,1800));
        CHECK(mv::tier(L"2160")==Trial::Off && mv::tier(L"1800p")==Trial::Off);
        for(auto scope:{Trial::Quality,Trial::Ultra,Trial::Wide,Trial::Detail,Trial::WidePlus,Trial::UltraPlus}) {
            const auto h=mv::output_height(scope);
            const auto dims=output::size(h);
            CHECK(mv::matches_output(scope,h) && !mv::matches_output(scope,0) && !mv::matches_output(scope,h-1));
            CHECK(mv::within_extent(scope,dims.width,dims.height));
            CHECK(!mv::within_extent(scope,dims.width-2,h) && !mv::within_extent(scope,dims.width,h+1));
        }
        CHECK(!mv::within_extent(Trial::Ultra,2688,1512) && !mv::within_extent(Trial::Simulator,3072,1440));
        for(std::wstring_view tag:{L"Q",L"U"}) {
            const auto high=[&](std::wstring_view k){
                if(k==L"DETROITVR_NATIVE_OUTPUT") return std::wstring_view(tag==L"Q" ? L"1296" : L"1440");
                return k==L"DETROITVR_WMR_MULTIVIEW" ? tag : wmr(k);
            };
            const auto scope=mv::trial(Route::NativeHeadset,high);
            CHECK(scope==(tag==L"Q" ? Trial::Quality : Trial::Ultra));
            CHECK(mv::within_extent(scope,2560,1440)==(tag==L"U"));
            CHECK(mv::within_extent(scope,2304,1296)==(tag==L"Q"));
            CHECK(!mv::within_extent(scope,1920,1080) && !mv::within_extent(scope,2880,1620));
            CHECK(mv::trial(Route::NativeHeadset,[&](std::wstring_view k){
                return k==L"DETROITVR_NATIVE_OUTPUT" ? L"?" : high(k);
            })==Trial::Off);
        }
    }
    {
        struct Driver {
            VkPipeline base=reinterpret_cast<VkPipeline>(uintptr_t(1));
            VkPipeline stereo=reinterpret_cast<VkPipeline>(uintptr_t(2));
            unsigned mask{};
            mutable unsigned calls{},released{};
            VkResult CreateGraphicsPipelines(VkDevice,VkPipelineCache,uint32_t count,
                const VkGraphicsPipelineCreateInfo*,const void*,VkPipeline* out) const {
                ++calls;
                if(count==1) {
                    out[0]=base;
                    return VK_SUCCESS;
                }
                if(mask&1) out[0]=base;
                if(mask&2) out[1]=stereo;
                if(mask==4) return VK_ERROR_DEVICE_LOST;
                return mask==3?VK_SUCCESS:VK_ERROR_OUT_OF_DEVICE_MEMORY;
            }
            void DestroyPipeline(VkDevice,VkPipeline p,const void*) const {released+=p==stereo?1:100;}
        };
        for(unsigned mask=0;mask<=4;++mask) {
            Driver d;d.mask=mask;
            auto paired=d.stereo;
            auto fallback=mv::create_pair(d,{},{},{},paired);
            CHECK(fallback==(mask==4?VK_NULL_HANDLE:d.base));
            CHECK(paired==(mask==3?d.stereo:VK_NULL_HANDLE));
            CHECK(d.calls==((mask==0 || mask==2)?2:1) && d.released==(mask==2?1:0));
        }
    }
    {
        VkPhysicalDeviceDedicatedAllocationImageAliasingFeaturesNV tail{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEDICATED_ALLOCATION_IMAGE_ALIASING_FEATURES_NV};
        VkPhysicalDeviceConditionalRenderingFeaturesEXT cond{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CONDITIONAL_RENDERING_FEATURES_EXT,&tail,VK_TRUE,VK_FALSE};
        VkPhysicalDeviceDescriptorIndexingFeatures indexing{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_FEATURES,&cond};
        indexing.runtimeDescriptorArray=VK_TRUE;
        VkLayerDeviceCreateInfo loader{VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO,&indexing};
        VkLayerDeviceCreateInfo link{VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO,&loader};
        VkPhysicalDeviceSwapchainMaintenance1FeaturesEXT scale{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SWAPCHAIN_MAINTENANCE_1_FEATURES_EXT,&link,VK_TRUE};
        mv::ConditionChain chain;
        chain.condition.conditionalRendering=chain.condition.inheritedConditionalRendering=VK_TRUE;
        CHECK(chain.link(&scale,true)==&chain.scale);
        CHECK(chain.scale.pNext==&chain.loaders[1] && chain.loaders[1].pNext==&chain.loaders[0]);
        CHECK(chain.loaders[0].pNext==&chain.indexing && chain.indexing.pNext==&chain.condition);
        CHECK(chain.indexing.runtimeDescriptorArray && chain.condition.pNext==&tail);
        CHECK(!cond.inheritedConditionalRendering && loader.pNext==&indexing && indexing.pNext==&cond);
        VkBaseInStructure unknown{VK_STRUCTURE_TYPE_APPLICATION_INFO,reinterpret_cast<const VkBaseInStructure*>(&cond)};
        CHECK(!mv::ConditionChain{}.link(&unknown,true));
        cond.inheritedConditionalRendering=VK_TRUE;
        CHECK(mv::ConditionChain{}.link(&unknown,true)==&unknown);
        mv::IndirectInputs inputs;
        auto a=reinterpret_cast<VkBuffer>(uintptr_t(1)), b=reinterpret_cast<VkBuffer>(uintptr_t(2));
        CHECK(!inputs.append(a,64,UINT64_MAX-3,1,32));
        CHECK(!inputs.append(a,64,0,0,32));
        CHECK(!inputs.append(a,64,0,2,16) && !inputs.append(a,64,0,2,21));
        CHECK(!inputs.append(a,64,0,2,0xfffffffcu));
        CHECK(!inputs.append(a,63,12,2,32));
        CHECK(inputs.append(a,64,12,2,32));
        CHECK(inputs.regions.size()==2 && inputs.regions[1].srcOffset==44 &&
              inputs.regions[1].dstOffset==mv::IndirectInputs::base+20);
        CHECK(inputs.append(b,64,0,1,0) && inputs.append(b,64,24,2,20));
        CHECK(inputs.used==2 && inputs.repacked && inputs.runs[1].source==b &&
              inputs.runs[1].first==2 && inputs.runs[1].count==3);
        for(unsigned k=2;k<32;++k) CHECK(inputs.append((k&1)?b:a,64,0,1,32));
        CHECK(!inputs.append(a,64,0,1,32) && inputs.used==32 && inputs.regions.size()==35);
        CHECK(inputs.append(b,64,0,1,32) && inputs.runs[31].count==2);
    }
    if((argc==4 || argc==5) && std::string_view(argv[1])=="--multiview") {
        const auto convert=[](const fs::path& in,const fs::path& output) {
            auto words=read_spv(in);
            auto mv=vertex_variant(words,true);
            if(!mv) return false;
            if(!vertex_variant(words) || vertex_variant(mv->code,true)) throw std::runtime_error("unexpected variant");
            std::ofstream file(output,std::ios::binary);
            file.exceptions(std::ios::badbit|std::ios::failbit);
            file.write(reinterpret_cast<const char*>(mv->code.data()),mv->code.size()*4);
            return true;
        };
        if(fs::is_regular_file(argv[2])) {
            CHECK(convert(argv[2],argv[3]));
            if(argc==5) {
                const auto packed=vertex_variant(read_spv(argv[2]));
                CHECK(packed);
                std::ofstream file(argv[4],std::ios::binary);
                file.exceptions(std::ios::badbit|std::ios::failbit);
                file.write(reinterpret_cast<const char*>(packed->code.data()),packed->code.size()*4);
            }
            return 0;
        }
        fs::create_directories(argv[3]);
        unsigned count=0;
        for(const auto& file:fs::directory_iterator(argv[2])) {
            if(file.path().extension()==".spv" && convert(file.path(),fs::path(argv[3])/file.path().filename())) ++count;
        }
        std::cout<<"Multiview geometry variants: "<<count<<"\n";
        CHECK(count);
        return 0;
    }
    {
        ClipRowIndex<12> index;
        for(unsigned i=0;i<12;++i) {
            const auto fresh=index.find_or_append({{float(i)}});
            CHECK(fresh && fresh->index==i && fresh->appended);
        }
        for(unsigned i=0;i<1000;++i) {
            const auto hit=index.find_or_append({{float(i%4)}});
            CHECK(hit && !hit->appended && hit->index==i%4);
        }
        CHECK(!index.find_or_append({{12}}));
        CHECK(!index.find_or_append({{NAN}}));
        ClipRowIndex<3> eps;
        CHECK(eps.find_or_append({})->index==0);
        CHECK(eps.find_or_append({{1.5e-6f}})->index==1);
        CHECK(eps.find_or_append({{.8e-6f}})->index==0);
        CHECK(eps.find_or_append({{1.5e-6f}})->index==1);
    }
    {
        const uint64_t mib=1024*1024;
        VkPhysicalDeviceLimits l{};
        l.maxImageDimension2D=l.maxFramebufferWidth=l.maxFramebufferHeight=4096;
        l.maxViewportDimensions[0]=l.maxViewportDimensions[1]=4096;
        l.maxStorageBufferRange=128*1024*1024;
        CHECK(output::affordable(2160,10240*mib,6656*mib,l)==2160);
        CHECK(output::size(1512).width==2688 && output::size(1728).width==3072);
        CHECK(output::affordable(1728,8192*mib,5000*mib,l)==1728);
        CHECK(output::affordable(1728,8192*mib,3800*mib,l)==1512);
        CHECK(output::affordable(1512,8192*mib,3000*mib,l)==1440);
        CHECK(output::affordable(2160,8192*mib,7000*mib,l)==1800);
        CHECK(output::affordable(1800,8192*mib,4200*mib,l)==1620);
        CHECK(output::affordable(1620,8192*mib,7000*mib,l)==1620);
        CHECK(output::affordable(1800,8192*mib,0,l)==1440);
        l.maxViewportDimensions[0]=3000;
        CHECK(output::affordable(2160,16384*mib,9000*mib,l)==1620);
        l.maxStorageBufferRange=32*1024*1024;
        CHECK(output::affordable(2160,16384*mib,9000*mib,l)==1440);
        CHECK(output::affordable(1296,0,0,l)==1296 && !output::affordable(1700,0,0,l));
    }
    {
        VkSamplerCreateInfo src{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        src.minFilter=src.magFilter=VK_FILTER_LINEAR;
        src.mipmapMode=VK_SAMPLER_MIPMAP_MODE_LINEAR;
        StockTextureQuality filter{2,16.f,2.f};
        for(unsigned preset=1;preset<=4;++preset) {
            StockTextureQuality mode{preset,16.f,2.f};
            for(float lod:{6.f,9.f,31.f,VK_LOD_CLAMP_NONE,std::numeric_limits<float>::max()}) {
                src.maxLod=lod;
                src.anisotropyEnable=VK_FALSE;
                src.maxAnisotropy=4.f;
                CHECK(!mode.apply(src));
                src.anisotropyEnable=VK_TRUE;
                src.maxAnisotropy=1.f;
                CHECK(!mode.apply(src));
                src.maxAnisotropy=2.f;
                CHECK(bool(mode.apply(src))==(lod==9.f));
            }
        }
        src.maxLod=9;
        const auto high=filter.apply(src);
        CHECK(high && high->anisotropyEnable && high->maxAnisotropy==16 && !high->mipLodBias);
        CHECK(src.maxAnisotropy==2 && !filter.apply(*high));
        filter.preset=1;
        CHECK(!filter.apply(*high) && filter.apply(src)->maxAnisotropy==8);
        filter={4,4.f,.125f};
        CHECK(filter.apply(src)->maxAnisotropy==4 && filter.apply(src)->mipLodBias==-.125f);
        for(unsigned i=0;i<8;++i) {
            auto copy=src;
            switch(i) {
            case 0:copy.compareEnable=1;break;
            case 1:copy.addressModeV=VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;break;
            case 2:copy.maxLod=2;break;
            case 3:copy.minLod=1;break;
            case 4:copy.mipLodBias=.125f;break;
            case 5:copy.minFilter=VK_FILTER_NEAREST;break;
            case 6:copy.pNext=&src;break;
            case 7:filter.max_anisotropy=1;break;
            }
            CHECK(!filter.apply(copy));
        }
    }
    {
        constexpr auto high=output::size(1440);
        constexpr VkExtent2D physical{1904,1041};
        static_assert(output::same(high,{2560,1440}) && output::same(output::size(1296),{2304,1296}));
        static_assert(output::size(2160).width==3840 && output::size(2000).width==0);
        static_assert(output::eligible(physical,high) && output::eligible({1920,1017},high));
        static_assert(!output::eligible({0,0},high) && !output::eligible({1024,576},high) &&
                      !output::eligible({~0u,~0u},high) && !output::eligible({1080,1920},high) &&
                      !output::eligible({3440,1440},high) && !output::eligible(high,high));
        VkSurfacePresentScalingCapabilitiesEXT caps{VK_STRUCTURE_TYPE_SURFACE_PRESENT_SCALING_CAPABILITIES_EXT};
        caps.minScaledImageExtent={32,32}; caps.maxScaledImageExtent=high;
        caps.supportedPresentGravityX=caps.supportedPresentGravityY=VK_PRESENT_GRAVITY_CENTERED_BIT_EXT;
        CHECK(!output::supported(high,caps));
        caps.supportedPresentScaling=VK_PRESENT_SCALING_ASPECT_RATIO_STRETCH_BIT_EXT;
        CHECK(output::supported(high,caps));
        CHECK(output::presentation(&caps).pNext==&caps);
        --caps.maxScaledImageExtent.width;
        CHECK(!output::supported(high,caps) && output::supported(output::size(1296),caps));
        caps.supportedPresentGravityY=0;
        CHECK(!output::supported(output::size(1296),caps));
        const auto dev=reinterpret_cast<VkDevice>(1);
        const auto surf=reinterpret_cast<VkSurfaceKHR>(2);
        const auto swap=reinterpret_cast<VkSwapchainKHR>(3);
        const auto other=reinterpret_cast<VkSwapchainKHR>(4);
        output::State session;
        const output::Display d{dev,surf,{},physical,high};
        CHECK(!session.advertise(d,2000));
        session.ready=true;
        CHECK(session.advertise(d,2000) && !session.current());
        CHECK(!session.pending().matches(dev,surf,physical));
        session.created(d,swap);
        auto selected=session.current();
        CHECK(!session.pending().surface);
        CHECK(!session.advertise({dev,reinterpret_cast<VkSurfaceKHR>(5),{},physical,high},2001));
        CHECK(session.refresh(selected) && session.refresh(selected) && session.refresh(selected));
        CHECK(!session.refresh(selected));
        auto request=physical;
        CHECK(!selected.adjust(other,high,request) && output::same(request,physical));
        CHECK(!selected.adjust(swap,physical,request));
        CHECK(selected.adjust(swap,high,request) && output::same(request,high));
        CHECK(!selected.adjust(swap,high,request));
        CHECK(selected.world(physical,{1850,1041},1.f,16.f/9.f));
        CHECK(!selected.world(physical,{1850,1041},1.2f,16.f/9.f));
        CHECK(!selected.world(physical,{1850,1041},1.f,1.6f));
        CHECK(!selected.world(physical,{1280,720},1.f,16.f/9.f));
        CHECK(!selected.world({1920,1080},{1850,1041},1.f,16.f/9.f));
        session.destroyed(dev,other);
        CHECK(session.current());
        session.destroyed(dev,swap);
        CHECK(!session.current());
        for(unsigned i=0;i<5;++i) {
            CHECK(session.advertise(d,5000+20*i));
            session.created(d,swap);
            session.destroyed(dev,swap);
        }
        CHECK(!session.advertise(d,5200) && !session.advertise(d,8500));
        output::State rollback;
        rollback.ready=true;
        CHECK(rollback.advertise(d,3000));
        rollback.created(d,other);
        CHECK(!rollback.withdraw(selected) && rollback.refresh(rollback.current()));
        CHECK(rollback.withdraw(rollback.current()) && !rollback.current());
        CHECK(!rollback.advertise(d,9000));
    }
    {
        using namespace std::chrono;
        DepthGuard guard;
        const auto now=DepthGuard::Clock::now();
        DepthGuard::Source camera{5,40,now,0,.03f};
        std::array<float,DepthGuard::count> z{};
        CHECK(!guard.clearance(camera,z));
        z.fill(.03f);
        std::fill_n(z.begin(),32,.75f);
        CHECK(guard.clearance(camera,z).value()==1.f);
        std::fill_n(z.begin()+4*16,16,.375f);
        std::fill_n(z.begin(),16,.03f);
        CHECK(guard.clearance(camera,z).value()==1.f);
        std::fill_n(z.begin()+(DepthGuard::perEye+4)*16,16,.375f);
        CHECK(std::abs(*guard.clearance(camera,z)-.08f)<1e-6f);
        z.fill(.03f);
        std::fill_n(z.begin(),48,.75f);
        CHECK(guard.clearance(camera,z).value()<.055f);
        guard.reset(5);
        CHECK(guard.accept(camera,.04f,now));
        CHECK(!guard.accept(camera,2.f,now));
        CHECK(guard.limit(now)==0);
        camera.pair++;
        CHECK(!guard.accept(camera,1.f,now+milliseconds(181)));
        camera.time+=milliseconds(21);
        CHECK(guard.accept(camera,1.f,now+milliseconds(22)));
        CHECK(guard.limit(now+milliseconds(23))<.002f);
        CHECK(guard.limit(now+seconds(2))==.060f);
        guard.reset(6);
        camera.pair++;
        CHECK(!guard.accept(camera,.02f,now+milliseconds(30)));
        CHECK(guard.limit(now+milliseconds(30))==.060f);
        guard.reset(7,80);
        CHECK(guard.accept({7,80,now},.15f,now+30ms));
        CHECK(guard.accept({7,81,now+20ms},.13f,now+50ms));
        CHECK(std::abs(guard.limit(now+50ms)-.01575f)<.00001f);
        guard.reset(8,82);
        CHECK(guard.accept({8,82,now+40ms},.13f,now+70ms));
        CHECK(std::abs(guard.limit(now+70ms)-.02625f)<.00001f);
        camera.farBias=1;camera.numerator=-.03f;
        z.fill(.7f);
        CHECK(std::abs(*guard.clearance(camera,z)-.1f)<1e-6f);
        z.fill(NAN);CHECK(!guard.clearance(camera,z));
        camera={9,90,now,0,.05f};
        camera.stride=3;
        const std::array<float,16> viewInv{1,0,0,0,0,1,0,0,0,0,1,0,0,204.5f,0,1};
        const std::array<float,16> projection{1,0,0,0,0,1,0,0,0,0,0,-1,0,0,5,0};
        camera.vertical.fill(DepthGuard::Vertical::from(projection,viewInv,100,.2f));
        z.fill(.02f);
        for(unsigned eye=0;eye<2;++eye) {
            const auto begin=z.begin()+eye*DepthGuard::perEye*16;
            std::fill_n(begin,48,.05f*.50f/.045f);
            std::fill_n(begin+9*16,48,.05f*.75f/.045f);
        }
        CHECK(!guard.floor(camera,z,0) && !guard.floor(camera,z,-1));
        auto observed=guard.floor(camera,z,1);
        CHECK(observed && std::abs(observed->surface-2.f)<1e-5f && std::abs(observed->minimum-2.060f)<1e-5f);
        guard.reset(9,90);
        CHECK(guard.accept(camera,.15f,now+30ms,observed));
        CHECK(!guard.minimum(9,91,now+32ms));
        camera.time+=50ms;camera.pair+=3;
        CHECK(guard.accept(camera,.13f,now+80ms,observed));
        CHECK(std::abs(guard.limit(now+80ms)-(.13f-.012f-.062f)*.35f)<1e-5f);
        CHECK(guard.minimum(9,94,now+80ms) && !guard.minimum(9,93,now+80ms));
        CHECK(!guard.minimum(10,94,now+80ms) && !guard.minimum(9,94,now+260ms));
        std::fill_n(z.begin()+DepthGuard::perEye*16,48,.2f);
        CHECK(!guard.floor(camera,z,1));
        guard.reset(10);CHECK(!guard.minimum(9,94,now+81ms));
    }
    stereo::PrivateCameraFamily f{};
    for(int i=0;i<2;++i) {
        auto& e=f.eyes[i];
        e.projection={i ? .98f : 1.15f,0,0,0,0,i ? .88f : 1.07f,0,0,i ? .27f : -.19f,i ? .13f : .08f,0,-1,0,0,.03f,0};
        const float offset=i ? -.032f : .032f;
        e.view_delta={1,0,0,0,0,1,0,0,0,0,1,0,offset,0,0,1};
        e.inverse_view_delta=e.view_delta;e.inverse_view_delta[12]=-offset;
    }
    for(int i=0;i<2;++i) {
        auto rows=other_eye(f,i);
        CHECK(rows);
        for(float distance:{.12f,.5f,2.f,21.f,2500.f}) {
            const auto point=glm::vec4{.35f,.2f,-distance,1};
            auto project=[&](int index) {
                auto& e=f.eyes[index];
                return glm::make_mat4(e.projection.data())*(glm::make_mat4(e.view_delta.data())*point);
            };
            auto a=project(i),b=project(1-i);
            glm::vec4 vertex{a.x,a.y,a.w,1};
            CHECK(std::abs(glm::dot(glm::make_vec4(rows->x.data()),vertex)-b.x)<1.e-6f*(1+distance));
            CHECK(std::abs(glm::dot(glm::make_vec4(rows->y.data()),vertex)-b.y)<1.e-6f*(1+distance));
            CHECK(a.z==b.z && a.w==b.w);
            if(!i) {
                // Scaleform can scale every component of clip position. Both
                // the marker projection and packed depth UV must be invariant.
                const auto marker=marker_rows(f,*rows);
                CHECK(marker && marker->x[1]==1);
                const glm::vec4 pos=a*.13f; // already at the cpos store
                const float mx=glm::dot(glm::make_vec4(marker->x.data()),glm::vec4{pos.x,0,pos.z,pos.w});
                const float my=glm::dot(glm::make_vec4(marker->y.data()),pos);
                CHECK(std::abs(mx/pos.w-b.x/b.w)<1.e-5f && std::abs(my/pos.w-b.y/b.w)<1.e-5f);
                const float uv=(.5f*(mx+pos.w)/pos.w+1)*.5f;
                CHECK(std::abs(uv-(.75f+.25f*b.x/b.w))<1.e-5f);
                // The right-hand view ray is local to the second lens.
                // Probe and cluster coordinates are in the first lens.
                const auto light=probe_rows(f,*rows);
                const float x=(b.x/b.w+1)*.5f;
                const float u=(2*x-1)*light.x[0]+light.x[2],v=b.y/b.w*light.x[1]+light.x[3];
                auto ray=glm::inverse(glm::make_mat4(f.eyes[0].projection.data()))*glm::vec4{u,v,1,1};
                const auto right=glm::make_mat4(f.eyes[1].view_delta.data())*point;
                const auto left=glm::make_mat4(f.eyes[0].view_delta.data())*point;
                CHECK(glm::length(glm::vec3(ray)*distance-glm::vec3(right))<1e-6f*(1+distance));
                CHECK(glm::length(glm::vec3(ray)*distance+glm::vec3(glm::make_vec4(light.y.data()))-
                    glm::vec3(left))<1e-6f*(1+distance));
            }
        }
    }
    {
        const auto rows=billboard_rows(f,*other_eye(f,0));
        for(float distance:{.2f,3.f,90.f}) for(float top:{-.12f,.12f}) {
            const glm::vec4 world{.08f,top,-distance,1};
            auto clip=[&](unsigned eye) {
                auto& e=f.eyes[eye];
                return glm::make_mat4(e.projection.data())*glm::make_mat4(e.view_delta.data())*world;
            };
            const auto base=glm::make_mat4(f.eyes[0].view_delta.data())*world;
            for(unsigned i=0;i<2;++i) {
                const auto& b=rows[i];
                const float x=b.x[0]*base.x+b.x[2]*clip(0).w+b.x[3];
                const float y=b.y[1]*base.y+b.y[2]*clip(0).w+b.y[3];
                CHECK(std::abs(x-clip(i).x)<.00001f && std::abs(y-clip(i).y)<.00001f);
                CHECK(b.x[1]==(i ? 1.f : -1.f));
            }
        }
    }
    auto bad=f;bad.eyes[0].projection[14]=0;CHECK(!marker_rows(bad,*other_eye(f,0)));
    {
        // Zen Garden 904x1017 per eye. The measured dialogue went from
        // y=542.5 to 538.5; every surrounding surface moved DOWN by 4 px.
        // Use actual lens angles, not a fixed correction for this headset.
        auto garden=f;
        for(unsigned i=0;i<2;++i) {
            const float u=std::tan(i ? .815369f : .811794f);
            const float d=std::tan(i ? -.808761f : -.81283f);
            auto& p=garden.eyes[i].projection;
            p[5]=2.f/(u-d);p[9]=(u+d)/(u-d);
        }
        auto marker=marker_rows(garden,*other_eye(garden,0));
        CHECK(marker);
        const float y=1-2*543.f/1017.f;
        const float right=marker->y[1]*y+marker->y[3];
        CHECK(std::abs(.5f*(y-right)*1017-3.91f)<.05f);
    }
    bad=f;bad.eyes[0].view_delta[14]=.01f;CHECK(!other_eye(bad,1));
    bad=f;bad.eyes[1].view_delta[4]=.1f;CHECK(!other_eye(bad,0));
    bad=f;bad.eyes[0].projection[5]=NAN;CHECK(!other_eye(bad,1));
    VkViewport vp{0,1041,1850,-1041,0,1};VkRect2D sc{{0,0},{1850,1041}};
    auto tiles=split_viewport(vp,sc,{1904,1041});
    CHECK(tiles && (*tiles)[1].viewport.x==925 && (*tiles)[1].viewport.height==-1041);
    CHECK((*tiles)[0].scissor.extent.width==925 && (*tiles)[1].scissor.offset.x==925);
    sc={{300,12},{800,550}};tiles=split_viewport(vp,sc,{1904,1041});
    CHECK(tiles && (*tiles)[1].scissor.offset.x==1075 && (*tiles)[1].scissor.extent.width==400);
    {
        const VkRect2D full{{0,0},{1850,1041}};
        CHECK(reflection_clip(vp,sc,{},*tiles)==ReflectionClip::Unverified);
        CHECK(reflection_clip(vp,sc,{{0,0},{1100,1041}},*tiles)==ReflectionClip::Unverified);
        CHECK((*tiles)[0].viewport.width==925);
        CHECK(reflection_clip(vp,sc,full,*tiles)==ReflectionClip::Paired);
        for(unsigned eye=0;eye<2;++eye) {
            const auto& tile=(*tiles)[eye];
            CHECK(tile.viewport.x==0 && tile.viewport.width==1850 && tile.viewport.height==-1041);
            CHECK(tile.scissor.offset.x==150+925*eye && tile.scissor.offset.y==12 &&
                  tile.scissor.extent.width==400 && tile.scissor.extent.height==550);
        }
        CHECK(reflection_clip(vp,full,{},*tiles)==ReflectionClip::Full);
        CHECK(reflection_clip(vp,{{0,8},{1904,800}},full,*tiles)==ReflectionClip::Full);
        // The mask and its IBL pass must reconstruct the same rows. Without a
        // verified aperture, a full-width quad retains Detroit's vertical clip.
        for(auto v:{vp,VkViewport{0,0,1850,1041,0,1}}) {
            const VkRect2D bottom{{0,0},{1850,800}};
            CHECK(scissor_covers(v,full,true));
            CHECK(scissor_covers(v,{{0,0},{1904,1060}},true));
            CHECK(!scissor_covers(v,bottom,true));
            CHECK(!scissor_covers(v,{{0,1},{1850,1040}},true));
            CHECK(!scissor_covers(v,{{0,0},{1850,1040}},true));
            ClipRows vertical{{1,0,0,0},{0,1,v.height<0 ? -.04f : .04f,0}};
            auto mask=split_viewport(v,bottom,full.extent);
            CHECK(mask);
            auto light=*mask;
            CHECK(reflection_clip(v,bottom,full,light)==ReflectionClip::Full);
            CHECK(project_aperture(v,bottom,full,vertical,10,*mask));
            CHECK(reflection_clip(v,bottom,full,light,&vertical,10)==ReflectionClip::Projected);
            CHECK(light.front().scissor.extent.height==800 && light.back().scissor.offset.y==0 &&
                  light.back().scissor.extent.height==821 &&
                  mask->back().scissor.extent.height==light.back().scissor.extent.height);
        }
        const VkViewport high{0,0,2560,1440,0,1};
        const VkRect2D edge{{2161,100},{399,900}};
        auto corner=split_viewport(high,edge,{2560,1440});
        CHECK(corner && reflection_clip(high,edge,{{0,0},{2560,1440}},*corner)==ReflectionClip::Paired);
        CHECK((*corner)[0].scissor.offset.x==1080 && (*corner)[1].scissor.offset.x==2360 &&
              (*corner)[1].scissor.extent.width==200 && (*corner)[0].viewport.width==2560);
        {
            // Motel, pair 13065. The recorded right lighting rectangle ended
            // at 1811; simply halving the scene scissor starts at 1859.
            const VkRect2D sink{{1159,608},{458,395}},extent{{0,0},{2560,1440}};
            const auto base=split_viewport(high,sink,extent.extent);
            CHECK(base && (*base)[1].scissor.offset.x==1859);
            auto write=*base;
            write[0].scissor={{579,608},{448,395}};
            write[1].scissor={{1280,608},{531,395}};
            std::array<stereo::Matrix4,2> delta{};
            for(auto& e:delta) e={1,0,0,0,0,1,0,0,0,0,1,0,-.6f,0,0,1};
            CHECK(expand_portal(high,sink,extent,delta,*base,write));
            CHECK(write[1].scissor.offset.x==1280 && write[1].scissor.extent.width>=809);
            Frame shot{};
            shot.note_mask(5196);
            shot.remember_mask(5196,4,sink,write);
            auto scene=*base;
            auto other=*base;
            other[1].viewport.height=-1440;
            CHECK(!shot.match_mask(5196,4,sink,extent,other,scene));
            CHECK(!shot.match_mask(5195,4,sink,extent,*base,scene));
            CHECK(!shot.match_mask(5196,0,sink,extent,*base,scene));
            CHECK(scene[1].scissor.offset.x==1859);
            CHECK(shot.match_mask(5196,4,sink,extent,*base,scene));
            for(int eye=0;eye<2;++eye) {
                const auto& c=scene[eye].scissor;
                CHECK(c.offset.x==write[eye].scissor.offset.x && c.extent.width==write[eye].scissor.extent.width);
                CHECK(c.offset.x>=1280*eye && c.offset.x+int(c.extent.width)<=1280*(eye+1));
            }
        }
        // The Hostage, elevator cut. At infinity the other lens is already
        // 224 px left of the copied box; eye translation moves it farther.
        const VkRect2D aperture{{776,455},{33,19}};
        ClipRows shift{{1,0,-.485025f,-.0577753f},{0,1,0,0}};
        auto projected=split_viewport(vp,aperture,full.extent);
        CHECK(projected && reflection_clip(vp,aperture,full,*projected,&shift,100)==ReflectionClip::Projected);
        CHECK(projected->front().scissor.offset.x==388 && projected->front().scissor.extent.width==17);
        {
            auto mask=split_viewport(vp,aperture,full.extent);
            CHECK(mask);
            std::array<stereo::Matrix4,2> deltas{};
            for(auto& p:deltas) p={1,0,0,0,0,1,0,0,0,0,1,0,.4f,-.12f,0,1};
            auto shifted=*mask;
            CHECK(expand_portal(vp,aperture,full,deltas,*mask,shifted));
            for(unsigned i=0;i<2;++i) {
                const auto& c=shifted[i].scissor;
                CHECK(c.offset.x>=int(925*i) && c.offset.x+int(c.extent.width)<=int(925*(i+1)));
                CHECK(c.extent.width>180 && c.extent.height>50);
            }
            deltas[1][15]=-1;
            auto untrusted=*mask;
            CHECK(!expand_portal(vp,aperture,full,deltas,*mask,untrusted));
            CHECK(untrusted[0].scissor.extent.width==mask->front().scissor.extent.width);
            deltas[1][15]=1;deltas[1][11]=-2;
            CHECK(expand_portal(vp,aperture,full,deltas,*mask,untrusted));
            CHECK(untrusted[1].scissor.offset.x>=925 &&
                untrusted[1].scissor.offset.x+untrusted[1].scissor.extent.width<=1850);
            Frame frame{};
            frame.note_mask(0);frame.note_mask(12);frame.note_mask(12);
            CHECK(frame.apertureDepth==12);
            frame.remember_mask(12,4,aperture,shifted);
            auto reader=*mask;
            auto different=aperture;
            ++different.offset.x;
            CHECK(!frame.match_mask(12,4,different,full,*mask,reader));
            CHECK(!frame.match_mask(12,8,aperture,full,*mask,reader));
            CHECK(!frame.match_mask(12,4,aperture,{},*mask,reader));
            CHECK(reader[1].scissor.extent.width==mask->back().scissor.extent.width);
            CHECK(frame.match_mask(12,4,aperture,full,*mask,reader));
            CHECK(reader[1].scissor.extent.width==shifted[1].scissor.extent.width);
            frame.note_mask(7);
            CHECK(frame.apertureDepth==UINT64_MAX);
            CHECK(!frame.match_mask(12,4,aperture,full,*mask,reader));
        }
        const auto& r=projected->back();
        CHECK(r.viewport.x==0 && r.viewport.width==1850 && r.scissor.offset.x==925 &&
              r.scissor.extent.width==181 && r.scissor.offset.y==455 && r.scissor.extent.height==19);
        for(double inv:{0.,.4,2.,5.,100.}) for(double x:{776.,808.999}) {
            const double pixel=.5*x+462.5*(shift.x[2]+shift.x[3]*inv);
            CHECK(pixel<0 || (pixel>=0 && pixel<r.scissor.extent.width));
        }
        // Off-center negative-height viewport, vertical disparity and
        // nonidentical lens scales. Check containment at both depth ends.
        const VkViewport off{11,1045,1851,-1041,0,1};
        const VkRect2D region{{11,4},{1851,1041}};
        shift={{1.1f,0,.125f,.03f},{0,.97f,.04f,.01f}};
        auto odd=split_viewport(off,aperture,{1904,1060});
        CHECK(odd && project_aperture(off,aperture,region,shift,4,*odd));
        const auto rect=odd->back().scissor;
        for(double inv:{0.,4.}) for(double x:{776.,809.}) for(double y:{455.,474.}) {
            const double u=937+462.5*(1+(2*(x-11)/1851-1)*1.1+.125+.03*inv);
            const double v=1045-520.5*(1+(2*(1045-y)/1041-1)*.97+.04+.01*inv);
            CHECK(u>=rect.offset.x && u<=rect.offset.x+rect.extent.width &&
                  v>=rect.offset.y && v<=rect.offset.y+rect.extent.height);
        }
        CHECK(!project_aperture(off,aperture,{},shift,4,*odd));
        shift.x[3]=NAN;
        CHECK(!project_aperture(off,aperture,region,shift,4,*odd));
        CHECK(odd->back().scissor.offset.x==rect.offset.x && odd->back().scissor.extent.width==rect.extent.width);
        std::array<float,16> p{};
        CHECK(!inverse_near(p));
        p[11]=-1;p[14]=.125f;
        CHECK(inverse_near(p)==8);
        p[10]=-1;p[14]=-.125f;
        CHECK(inverse_near(p)==8);
        Frame evidence;
        evidence.observe_ibl(17,ReflectionClip::Full);
        evidence.observe_ibl(17,ReflectionClip::Paired);
        CHECK(evidence.reflections==2 && !evidence.distinctIblImage && evidence.pairedIblClip);
        evidence.observe_ibl(0,ReflectionClip::Unverified);
        CHECK(evidence.unknownIblImage && !evidence.distinctIblImage && evidence.unknownIblClip);
        evidence.observe_ibl(31,ReflectionClip::Full);
        CHECK(evidence.firstIblImage==17 && evidence.distinctIblImage);
        evidence.observe_ibl(31,ReflectionClip::Projected);
        CHECK(evidence.projectedIbl && evidence.pairedIblClip);
    }
    {
        VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
        ds.stencilTestEnable=true;
        ds.front.compareOp=ds.back.compareOp=VK_COMPARE_OP_EQUAL;
        VkDynamicState dyn[]{VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK,VK_DYNAMIC_STATE_STENCIL_REFERENCE};
        VkPipelineDynamicStateCreateInfo d{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
        d.dynamicStateCount=2;d.pDynamicStates=dyn;
        VkGraphicsPipelineCreateInfo p{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
        p.pDepthStencilState=&ds;p.pDynamicState=&d;
        PortalStencil current;
        auto policy=PortalRead::inspect(p);
        CHECK(!policy.aperture(current));
        current.set(dyn[0],VK_STENCIL_FACE_FRONT_AND_BACK,0x81);
        current.set(dyn[1],VK_STENCIL_FACE_FRONT_BIT,1);
        CHECK(!policy.aperture(current));
        current.set(dyn[1],VK_STENCIL_FACE_BACK_BIT,1);
        CHECK(policy.aperture(current));
        CHECK(!policy.required_bits(current));
        auto stencil=current;
        stencil.set(dyn[0],VK_STENCIL_FACE_FRONT_AND_BACK,1);
        CHECK(policy.required_bits(stencil)==1);
        {
            using enum PortalRead::Reader;
            auto geom=ds;
            auto draw=p;
            draw.pDepthStencilState=&geom;
            CHECK(!PortalRead::inspect(draw,Geometry).required_bits(stencil));
            geom.depthTestEnable=geom.depthWriteEnable=VK_TRUE;
            CHECK(!PortalRead::inspect(draw,Lighting).required_bits(stencil));
            CHECK(PortalRead::inspect(draw,Geometry).required_bits(stencil)==1);
            geom.back.passOp=VK_STENCIL_OP_REPLACE;
            CHECK(!PortalRead::inspect(draw,Geometry).required_bits(stencil));
            geom.back=geom.front;
            geom.depthBoundsTestEnable=VK_TRUE;
            CHECK(!PortalRead::inspect(draw,Geometry).required_bits(stencil));
        }
        PortalWrite writer{true,true};
        stencil.set(VK_DYNAMIC_STATE_STENCIL_WRITE_MASK,VK_STENCIL_FACE_FRONT_BIT,1);
        CHECK(!writer.bits(stencil));
        stencil.set(VK_DYNAMIC_STATE_STENCIL_WRITE_MASK,VK_STENCIL_FACE_BACK_BIT,3);
        CHECK(writer.bits(stencil)==1);
        current.set(dyn[0],VK_STENCIL_FACE_FRONT_AND_BACK,0x80);
        CHECK(!policy.aperture(current));
        ds.front.compareOp=ds.back.compareOp=VK_COMPARE_OP_NOT_EQUAL;
        CHECK(PortalRead::inspect(p).aperture(current));
        ds.front.failOp=VK_STENCIL_OP_REPLACE;
        CHECK(!PortalRead::inspect(p).aperture(current));
        ds.front=ds.back;dyn[0]=VK_DYNAMIC_STATE_STENCIL_OP;
        CHECK(!PortalRead::inspect(p).aperture(current));
        d.dynamicStateCount=0;
        ds.front.compareMask=ds.back.compareMask=1;
        CHECK(PortalRead::inspect(p).aperture({}));
        ds.depthWriteEnable=true;
        CHECK(!PortalRead::inspect(p).aperture({}));
    }
    {
        using Monitor=StockEyeContinuity;
        constexpr unsigned width=512,height=129,pitch=1056;
        std::vector<std::byte> source(4*pitch*height);
        auto* l=source.data()+12;
        auto* r=l+width*4;
        const auto run=[&](int step,float y=0.f) {
            for(unsigned j=0;j<32;++j) {
                const size_t row=(2*j+1)*height/64*pitch;
                unsigned noise=317*j+49;
                for(unsigned i=0;i<width;++i) {
                    noise=noise*1664525+1013904223;
                    const unsigned disparity=96+8*(j%4);
                    const auto value=40+(noise>>25);
                    for(int c=0;c<3;++c) {
                        l[4*(row+i)+c]=std::byte(value);
                        if(i>=disparity) r[4*(row+i-disparity)+c]=std::byte(value+step);
                    }
                }
            }
            return StockLightMatch::measure<32>(l,r,width,height,pitch,{1,0,-.375f,-.05f},{0,1,y,0},10.f);
        };
        auto m=run(0);
        CHECK(m.reliable() && !m.split() && m.points>80);
        m=run(20);
        CHECK(m.split() && m.right_brighter>=80);
        m=run(-12);
        CHECK(m.split() && m.left_brighter>=80);
        CHECK(!run(0,.02f).reliable());
        std::fill(source.begin(),source.end(),std::byte{90});
        CHECK(!StockLightMatch::measure<32>(l,r,width,height,pitch,{1,0,0,-.05f},{0,1,0,0},10.f).reliable());
        Monitor monitor;
        Monitor::Frame candidate{1,1,1024,height,width,height,0,0,1};
        Monitor::Stats stats;
        Monitor::Grid a{},b{};
        b.fill(std::byte{30});
        monitor.observe(candidate,a,b,stats);
        candidate.lighting.match=m;candidate.lighting.projected=true;
        monitor.observe(candidate,a,a,stats);
        candidate.lighting.match=run(0);
        monitor.observe(candidate,a,b,stats);
        CHECK(stats.exposure_split==2 && stats.unmatched_splits==1 && stats.matched_checks==2 &&
              stats.matched_exposure==1 && stats.reprojected_ibl==2);
    }
    vp.width=vp.height=1024;CHECK(!split_viewport(vp,sc,{1904,1041}));
    {
        const VkExtent2D display{1920,1017};
        const VkViewport scene{0,1220,2170,-1220,0,1};
        const VkRect2D full{{0,0},{2170,1220}};
        CHECK(!split_scene(scene,full,display,100));
        CHECK(!split_scene(scene,full,display,110));
        CHECK(!split_scene(scene,full,display,150));
        auto scaled=split_scene(scene,full,display,120);
        CHECK(scaled && (*scaled)[0].viewport.width==1085 && (*scaled)[1].viewport.x==1085);
        CHECK((*scaled)[0].scissor.extent.width==1085 && (*scaled)[1].scissor.offset.x==1085);
        CHECK((*scaled)[1].viewport.height==-1220);
        auto centred=split_scene({67,0,2170,1220,0,1},{{0,0},{2304,1220}},display,120);
        CHECK(centred && (*centred)[0].viewport.x==67 && (*centred)[1].viewport.x==1152);
        auto standard=split_scene({56,0,1808,1017,0,1},{{0,0},display},display,120);
        CHECK(standard && (*standard)[0].viewport.width==904 && (*standard)[1].viewport.x==960);
        CHECK(!split_scene({0,0,2048,2048,0,1},full,display,120));
        CHECK(!split_scene({0,0,2560,1440,0,1},full,display,120));
        CHECK(!split_scene({180,0,2170,1220,0,1},full,display,120));
        CHECK(!split_scene({0,0,NAN,1220,0,1},full,display,120));
        CHECK(!split_scene(scene,full,{},120));
        CHECK(!split_scene(scene,{},display,120));
        CHECK(!split_scene(scene,full,display,201));
        Frame raster;
        raster.depthEye.observe((*scaled)[0].viewport);
        raster.depthEye.observe((*standard)[1].viewport);
        CHECK(raster.depthEye.read().width==1085 && raster.depthEye.read().height==1220 &&
              !raster.colorEye.read().width);
    }
    {
        VkVertexInputBindingDescription xyz{0,12,VK_VERTEX_INPUT_RATE_VERTEX};
        VkVertexInputAttributeDescription pos{0,0,VK_FORMAT_R32G32B32_SFLOAT,0};
        VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        vi.vertexBindingDescriptionCount=vi.vertexAttributeDescriptionCount=1;
        vi.pVertexBindingDescriptions=&xyz;vi.pVertexAttributeDescriptions=&pos;
        VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
        ia.topology=VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
        VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
        ds.depthTestEnable=ds.stencilTestEnable=VK_TRUE;
        ds.depthCompareOp=VK_COMPARE_OP_GREATER_OR_EQUAL;
        ds.front.compareOp=VK_COMPARE_OP_ALWAYS;ds.front.passOp=VK_STENCIL_OP_REPLACE;
        ds.back=ds.front;
        VkDynamicState dyn[]={VK_DYNAMIC_STATE_VIEWPORT,VK_DYNAMIC_STATE_SCISSOR,VK_DYNAMIC_STATE_DEPTH_BIAS,
                              VK_DYNAMIC_STATE_BLEND_CONSTANTS,VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK,
                              VK_DYNAMIC_STATE_STENCIL_WRITE_MASK,VK_DYNAMIC_STATE_STENCIL_REFERENCE};
        VkPipelineDynamicStateCreateInfo state{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
        state.pDynamicStates=dyn;state.dynamicStateCount=uint32_t(std::size(dyn));
        VkGraphicsPipelineCreateInfo p{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
        p.pVertexInputState=&vi;p.pInputAssemblyState=&ia;p.pRasterizationState=&rs;
        p.pDepthStencilState=&ds;p.pDynamicState=&state;
        CHECK(portal_mask_pipeline(p));
        ds.depthWriteEnable=VK_TRUE;CHECK(portal_mask_pipeline(p));
        ds.back.depthFailOp=VK_STENCIL_OP_REPLACE;CHECK(!portal_mask_pipeline(p));
        ds.back=ds.front;ds.front.passOp=VK_STENCIL_OP_KEEP;CHECK(!portal_mask_pipeline(p));
        ds.front=ds.back;ds.stencilTestEnable=VK_FALSE;CHECK(!portal_mask_pipeline(p));
        ds.stencilTestEnable=VK_TRUE;ds.depthCompareOp=VK_COMPARE_OP_LESS;CHECK(!portal_mask_pipeline(p));
        ds.depthCompareOp=VK_COMPARE_OP_GREATER_OR_EQUAL;rs.cullMode=VK_CULL_MODE_BACK_BIT;
        CHECK(!portal_mask_pipeline(p));
        rs.cullMode=VK_CULL_MODE_NONE;xyz.stride=16;CHECK(!portal_mask_pipeline(p));
        xyz.stride=12;CHECK(portal_mask_pipeline(p));
        dyn[3]=VK_DYNAMIC_STATE_STENCIL_OP;CHECK(!portal_mask_pipeline(p));
        CHECK(!portal_mask_pipeline({}));
    }
    CHECK(!vertex_variant({}));
    CHECK(!marker_coverage_variant({}));
    CHECK(!marker_coverage_variant(std::vector<uint32_t>(2288/4,0)));
    // A command buffer may retire after the user toggles Depth off and
    // back on during the very same shot. Do not reapply the old limit.
    Recorder::publish(1,7,1,53,{1904,1041},&f,{},1);
    {
        const auto fresh=Recorder::find(1,7,1,53);
        CHECK(fresh && !fresh->conflict && !fresh->distinctIblImage && !fresh->unknownIblClip);
        CHECK(!fresh->depthEye.read().width && !fresh->colorEye.read().height);
        const auto key=stock_regions::bounds(952,1041,24,13,48,33);
        const auto nearKey=stock_regions::bounds(952,1041,40,14,58,32);
        const auto farKey=stock_regions::bounds(952,1041,884,901,906,944);
        const stock_regions::Pair mirror{key,nearKey};
        const stock_regions::Clips invalid{{{key,0},{nearKey,farKey},{farKey,key}}};
        CHECK(stock_regions::with_effects(mirror,invalid)==mirror);
        fresh->light_clips.add({nearKey,key});
        auto mask=stock_regions::with_effects(mirror,fresh->light_clips.read());
        CHECK(mask[0]==stock_regions::unite(key,nearKey) && mask[1]==mask[0]);
        fresh->text_clips.add({key,key});
        fresh->depthEye.observe(VkViewport{0,0,952,1041,0,1});
        fresh->colorEye.observe(VkViewport{952,0,952,1041,0,1});
        CHECK(fresh->text_clips.read()[0][1]==key && fresh->depthEye.read().width==952 &&
              fresh->colorEye.read().height==1041 && !fresh->conflict && !fresh->graphics);
    }
    auto delayed=Recorder::active.load()->guard;
    CHECK(Recorder::probing && depth_guard.accept(delayed,.04f,Frame::Clock::now()));
    Recorder::publish(2,8,1,54,{1904,1041},&f);
    CHECK(!Recorder::probing && depth_guard.limit(Frame::Clock::now())==.060f);
    Recorder::publish(3,9,1,55,{1904,1041},&f,{},1);
    CHECK(!depth_guard.accept(delayed,.04f,Frame::Clock::now()));
    auto first=Recorder::find(3,9,1,55);
    CHECK(first && Recorder::active.load()==first && !Recorder::find(3,9,2,55));
    Recorder::publish(4,10,1,56,{1904,1041},&f);
    Recorder::disarm(3,55);
    Recorder::disarm(4,55);
    CHECK(Recorder::active.load() && Recorder::active.load()->tick==56);
    Recorder::disarm(4,56);
    CHECK(!Recorder::active.load() && Recorder::find(3,9,1,55)==first);
    Recorder::publish(5,17,1,57,{1904,1041},&f);
    CHECK(!Recorder::find(3,9,1,55));
    Recorder::disarm(5,57);
    // Two 32-pixel regions, plus padding which must never reach either sample grid.
    std::array<std::byte,72*32*4> pixels{};
    for(size_t y=0;y<32;++y) for(size_t x=0;x<64;++x)
        pixels[4*(y*72+x)]=std::byte((x<32 ? 16 : 144)+y);
    for(unsigned eye=0;eye<2;++eye) {
        StockEyeContinuity::Grid grid;
        StockEyeContinuity::sample(grid,pixels.data()+eye*32*4,32,32,72);
        for(size_t i=0;i<32*32;++i) CHECK(grid[4*i]==std::byte(16+128*eye+i/32));
    }
    Frame frame;
    frame.pair=9;frame.size={1904,1041};
    frame.depth=1;frame.color=1;frame.graphics=1;frame.recorded=2;
    frame.submitted=1;CHECK(!frame.paired());
    frame.submitted=2;CHECK(frame.paired());
    {
        frame.worldSign=-1;
        for(auto* m:{&frame.camera.world_to_clip,&frame.camera.clip_to_world})
            for(auto& eye:*m) for(int n=0;n<4;++n) eye[n*5]=1.f;
        auto plane=[](uintptr_t b) {
            return std::make_shared<reconstruction::Plane>(
                reconstruction::Plane{reinterpret_cast<VkBuffer>(b),64});
        };
        frame.fullDepth=plane(1);frame.velocity=plane(2);
        frame.depthQueue=2;frame.velocityQueue=1;
        CHECK(!frame.take_planes(1).depth && !frame.take_planes(2).depth);
        frame.depthQueue=1;frame.depthConflict=true;
        CHECK(!frame.take_planes(1).depth);
        frame.depthConflict=false;
        auto both=frame.take_planes(1);
        CHECK(both.matches(64) && both.velocity && both.camera.y_sign==-1 && !both.matches(32));
        CHECK(!frame.take_planes(1).matches(64));
        frame.fullDepth=plane(1);frame.velocity=plane(2);frame.velocityQueue=2;
        auto z=frame.take_planes(1);
        CHECK(z.matches(64) && !z.velocity);
        // A hallway cut left one-time command buffers recorded indefinitely.
        // Only a successful, later fence on the same queue can shorten the pin.
        reconstruction::Producers producers;
        const auto writer=[&](int i) {return std::make_shared<reconstruction::Writer>(plane(i));};
        auto w=writer(12),other=writer(13),later=writer(14),unsubmitted=writer(15);
        producers.submitted(w,1);producers.submitted(other,2);
        auto fence=producers.before_submit(1);
        auto lateFence=producers.before_submit(1);
        producers.submitted(later,1);
        auto reader=w->plane.load();
        CHECK(reader && w->plane.load());
        fence.complete();
        CHECK(!w->plane.load() && reader->bytes==64 && other->plane.load() && later->plane.load() && unsubmitted->plane.load());
        w=writer(12);producers.submitted(w,1);
        lateFence.complete();
        CHECK(w->plane.load() && later->plane.load());
        producers.before_submit(1).complete();
        CHECK(!w->plane.load() && !later->plane.load() && other->plane.load());
        for(unsigned pass=0;pass<16;++pass) {
            std::array<reconstruction::Producer,7> locked;
            for(auto& item:locked) {item=writer(40);producers.submitted(item,1);}
            producers.before_submit(1).complete();
            for(auto& item:locked) CHECK(!item->plane.load());
        }
        CHECK(other->plane.load());
        producers.before_submit(2).complete();
        CHECK(!other->plane.load() && unsubmitted->plane.load());
        for(bool depth:{true,false}) {
            std::vector<VkImageMemoryBarrier> barriers;
            VkImageLayout layout{};
            VkBufferImageCopy region{};
            const auto barrier=[&](VkCommandBuffer,auto,auto,auto,auto,auto,auto,auto,
                                   unsigned count,const VkImageMemoryBarrier* b) {
                if(count==1 && b) barriers.push_back(*b);
            };
            const auto copy=[&](VkCommandBuffer,VkImage,VkImageLayout l,VkBuffer,
                                unsigned count,const VkBufferImageCopy* r) {
                if(barriers.size()==1 && count==1 && r) {layout=l;region=*r;}
            };
            struct Api {decltype(barrier) CmdPipelineBarrier;decltype(copy) CmdCopyImageToBuffer;};
            GuidePool::snapshot(Api{barrier,copy},{},{},{2560,1440},{},depth);
            CHECK(barriers.size()==2 && region.imageExtent.width==2560 && region.imageExtent.height==1440);
            CHECK(barriers[0].oldLayout==(depth ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_GENERAL));
            CHECK(layout==(depth ? VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL : VK_IMAGE_LAYOUT_GENERAL));
            CHECK(barriers[0].newLayout==layout && barriers[1].oldLayout==layout &&
                  barriers[1].newLayout==barriers[0].oldLayout);
            CHECK(region.imageSubresource.aspectMask==(depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT));
            for(const auto& b:barriers) CHECK(b.subresourceRange.aspectMask==region.imageSubresource.aspectMask);
        }
    }
    frame.submitted=3;CHECK(!frame.paired());
    frame.submitted=2;frame.missed=1;CHECK(!frame.paired());
    frame.lenses[0]={9,0,.60f,.50f,2.4f,2.1f};
    frame.lenses[1]={9,1,.40f,.50f,2.4f,2.1f};
    {
        VkViewport v{0,0,1850,1041,0,1};
        VkRect2D area{{0,0},{1850,1041}};
        CHECK(!stock_hud_draw(frame.lenses[0],StockHudKind::Marker,area,v,area));
        auto m=stock_hud_draw(frame.lenses[0],StockHudKind::Marker,area,v,area,true);
        CHECK(m && m->adjusted.x==0);
        m->clip=StockHudDraw::Clip{area,area};
        CHECK(!pack_hud(frame,*m)); // Never duplicate a marker as an ordinary screen draw.
        std::array<Tile,2> tiles{};
        for(int i=0;i<2;++i) {
            tiles[i].viewport={float(i*1280),0,1280,1440,0,1};
            tiles[i].scissor={{i*1280+200,50},{160,80}};
        }
        frame.screen_regions.observe({2560,1440},tiles,true);
        auto both=frame.screen_regions.read();
        CHECK(both[0] && both[0]==both[1]);
        stock_regions::Patches clips;
        clips.add({0,both[1]});
        clips.add(both);clips.add(both);
        CHECK(clips.read()[0]==both && !clips.read()[1][0]);
        auto exclusion=stock_regions::rect(both[0],1280,1440);
        CHECK(exclusion.offset.y<=1310 && exclusion.offset.y>1290 && exclusion.offset.y+exclusion.extent.height>=1390);
        tiles[0].scissor.offset.x=0;
        tiles[1].scissor.offset.x=12;
        frame.screen_regions.observe({2560,1440},tiles,true);
        CHECK(both==frame.screen_regions.read());
        tiles[1].scissor.offset.x=1280;
        frame.screen_regions.observe({2560,1440},tiles,true);
        CHECK(!stock_regions::rect(frame.screen_regions.read()[0],1280,1440).offset.x);
        CHECK(stock_hud_kind(0x2ec882adc667363fULL,0xe7b640a029214777ULL)==StockHudKind::Marker);
        CHECK(stock_hud_kind(0x88f62a3735e712bcULL,0xa811efadd5240e65ULL)==StockHudKind::Marker);
        CHECK(stock_hud_kind(0x9abc4e22cc8090f5ULL,0xa811efadd5240e65ULL,true)==StockHudKind::Marker);
        CHECK(stock_hud_kind(0x61907940ec5a83b2ULL,0x65b097fbf02c5a5dULL,true)==StockHudKind::Marker);
        CHECK(stock_hud_kind(0x9abc4e22cc8090f5ULL,0xa811efadd5240e65ULL,false)==StockHudKind::None);
        CHECK(stock_hud_kind(0x61907940ec5a83b2ULL,0x65b097fbf02c5a5dULL,false)==StockHudKind::None);
        CHECK(stock_hud_kind(0x61907940ec5a83b2ULL,0xa811efadd5240e65ULL,true)==StockHudKind::None);
        CHECK(stock_hud_kind(0xaf9cf193f0083624ULL,0xa811efadd5240e65ULL,true)==StockHudKind::Marker);
        CHECK(stock_hud_kind(0xaf9cf193f0083624ULL,0xa811efadd5240e65ULL,false)==StockHudKind::None);
        CHECK(stock_hud_kind(0xfebb1b398220f414ULL,0x1182ed43c4ae365cULL,true)==StockHudKind::None);
        CHECK(stock_hud_kind(0x61907940ec5a83b2ULL,0x1182ed43c4ae365cULL,true)==StockHudKind::None);
        CHECK(stock_hud_kind(0x9abc4e22cc8090f5ULL,0xebbdf6b56011355eULL,true)==StockHudKind::None);
        VkPipelineDepthStencilStateCreateInfo inert{};
        inert.stencilTestEnable=true;
        inert.front.compareOp=inert.back.compareOp=VK_COMPARE_OP_ALWAYS;
        CHECK(stock_inert_stencil(inert));
        inert.front.passOp=VK_STENCIL_OP_REPLACE;
        CHECK(!stock_inert_stencil(inert));
        inert.front.passOp=VK_STENCIL_OP_KEEP;
        inert.back.compareOp=VK_COMPARE_OP_EQUAL;
        CHECK(!stock_inert_stencil(inert));
        {
            VkPipelineDepthStencilStateCreateInfo z{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
            z.stencilTestEnable=VK_TRUE;
            z.front.compareOp=VK_COMPARE_OP_EQUAL;z.front.passOp=VK_STENCIL_OP_INCREMENT_AND_CLAMP;
            z.back=z.front;
            VkPipelineColorBlendAttachmentState blend{};blend.blendEnable=VK_TRUE;
            VkPipelineColorBlendStateCreateInfo color{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
            color.attachmentCount=1;color.pAttachments=&blend;
            VkGraphicsPipelineCreateInfo p{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
            p.pDepthStencilState=&z;p.pColorBlendState=&color;
            const auto mask=stock_prompt_clip(p);
            CHECK(mask==StockPromptClip::Mask && !stock_inert_stencil(z));
            CHECK(stock_prompt_clip_matches(mask,0x61907940ec5a83b2ULL,0x65b097fbf02c5a5dULL));
            CHECK(!stock_prompt_clip_matches(mask,0x758a0c02bd1b4b5dULL,0x073260b4288a68c7ULL));
            VkPipelineShaderStageCreateInfo stages[2]{};
            VkPipelineViewportStateCreateInfo view{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
            view.viewportCount=view.scissorCount=1;
            VkDynamicState states[]{VK_DYNAMIC_STATE_VIEWPORT,VK_DYNAMIC_STATE_SCISSOR,VK_DYNAMIC_STATE_STENCIL_REFERENCE};
            VkPipelineDynamicStateCreateInfo dyn{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
            dyn.dynamicStateCount=3;dyn.pDynamicStates=states;
            p.stageCount=2;p.pStages=stages;p.pViewportState=&view;p.pDynamicState=&dyn;
            CHECK(stock_hud_pipeline(p,true) && !stock_hud_pipeline(p));
            blend.blendEnable=VK_FALSE;
            CHECK(stock_hud_pipeline(p,true) && !stock_hud_pipeline(p));
            z.back.failOp=VK_STENCIL_OP_REPLACE;
            CHECK(stock_prompt_clip(p)==StockPromptClip::None && !stock_hud_pipeline(p,true));
            z.back=z.front;blend.colorWriteMask=15;
            CHECK(stock_prompt_clip(p)==StockPromptClip::None);
            z.front.compareOp=VK_COMPARE_OP_LESS_OR_EQUAL;z.front.passOp=VK_STENCIL_OP_KEEP;z.back=z.front;
            const auto ink=stock_prompt_clip(p);
            CHECK(ink==StockPromptClip::Ink && stock_prompt_clip_matches(ink,0x758a0c02bd1b4b5dULL,0x073260b4288a68c7ULL));
            CHECK(!stock_hud_pipeline(p,true));
            blend.blendEnable=VK_TRUE;
            CHECK(stock_hud_pipeline(p,true) && !stock_hud_pipeline(p));
            CHECK(stock_prompt_clip_matches(ink,0x04475d06f03601fbULL,0x41cc8a48b6524096ULL));
            CHECK(stock_prompt_clip_matches(ink,0x268980017befdd97ULL,0xc9ae00974ca4d372ULL));
            CHECK(!stock_prompt_clip_matches(ink,0x04475d06f03601fbULL,0xc9ae00974ca4d372ULL));
            CHECK(!stock_prompt_clip_matches(ink,0x61907940ec5a83b2ULL,0x65b097fbf02c5a5dULL));
            z.depthWriteEnable=true;
            CHECK(stock_prompt_clip(p)==StockPromptClip::None);
            StockPromptScope scope;
            VkAttachmentDescription attachment{};
            VkClearValue clear[2]{};
            VkRenderPassBeginInfo pass{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
            pass.clearValueCount=2;pass.pClearValues=clear;
            scope.begin(attachment,pass);
            CHECK(!scope.admit(mask,true,6));
            attachment.stencilLoadOp=VK_ATTACHMENT_LOAD_OP_CLEAR;
            attachment.stencilStoreOp=VK_ATTACHMENT_STORE_OP_DONT_CARE;
            scope.begin(attachment,pass);
            CHECK(!scope.admit(ink,true,396) && !scope.admit(mask,false,6));
            CHECK(scope.admit(mask,true,6) && !scope.admit(ink,true,396));
            scope.paired=true;
            CHECK(scope.admit(ink,true,396) && !scope.admit(ink,false,396));
            CHECK(!scope.admit(mask,true,9) && !scope.admit(ink,true,396));
            scope.paired=true;scope.begin(attachment,pass);
            CHECK(!scope.admit(ink,true,396));
            clear[1].depthStencil.stencil=1;scope.begin(attachment,pass);
            CHECK(!scope.admit(mask,true,6));
            VkClearAttachment a{VK_IMAGE_ASPECT_STENCIL_BIT};
            VkClearRect rect{{{0,0},{2560,1440}},0,1};
            scope.clear({2560,1440},a,rect);
            CHECK(scope.admit(mask,true,6) && !scope.paired);
            scope.paired=true;
            a.aspectMask=VK_IMAGE_ASPECT_COLOR_BIT;
            scope.clear({2560,1440},a,rect);
            CHECK(scope.admit(ink,true,30));
            a.aspectMask=VK_IMAGE_ASPECT_STENCIL_BIT;
            scope.clear({2560,1440},a,rect);
            CHECK(!scope.admit(ink,true,30));
            scope.clear({2560,1441},a,rect);
            CHECK(!scope.admit(mask,true,6));
            attachment.stencilStoreOp=VK_ATTACHMENT_STORE_OP_STORE;
            scope.begin(attachment,pass);scope.clear({2560,1440},a,rect);
            CHECK(!scope.admit(mask,true,6));
        }
        CHECK(stock_hud_kind(0x2ec882adc667363fULL,0xa811efadd5240e65ULL)==StockHudKind::None);
        auto divided=split_viewport(v,area,frame.size);
        CHECK(divided);
        const auto src=*divided;
        auto before=frame.lenses;
        auto& l=frame.lenses[0];
        auto& r=frame.lenses[1];
        l.span_x=2.15f;r.span_x=2.17f;
        l.center_y=.53f;r.center_y=.48f;
        l.ipd=r.ipd=.068f;
        l.tuning.marker_zoom=r.tuning.marker_zoom=2;
        l.tuning.shared_markers=r.tuning.shared_markers=1; // must not override Native
        const ClipRows original{{1,1,-1.12f,-.4f},{0,1,.02f,.1f}};
        auto adjusted=original;
        adjust_marker_tiles(frame,*divided,adjusted);
        for(unsigned i=0;i<2;++i) {
            const auto& lens=frame.lenses[i];
            const auto& a=src[i].viewport;
            const auto& t=(*divided)[i];
            const auto& b=t.viewport;
            CHECK(std::abs(b.width-1.4f*a.width)<.001f && std::abs(b.height-1.4f*a.height)<.001f);
            CHECK(std::abs(b.x+lens.center_x*b.width-a.x-lens.center_x*a.width)<.001f);
            CHECK(std::abs(b.y+(1-lens.center_y)*b.height-a.y-(1-lens.center_y)*a.height)<.001f);
            CHECK(t.scissor.offset.x==int(925*i) && t.scissor.extent.width==925);
        }
        const auto zoomed=*divided;
        VkPhysicalDeviceLimits hw{};
        hw.maxViewportDimensions[0]=hw.maxViewportDimensions[1]=16384;
        hw.viewportBoundsRange[0]=-32768;hw.viewportBoundsRange[1]=32767;
        const auto limits=StockMarkerLimits::from(hw);
        const VkViewport uhd{0,0,3840,2160,0,1};
        auto full=l;
        full.tuning.marker_zoom=3;
        full.tuning.shared_markers=0;
        CHECK(std::abs(stock_marker_viewport(full,uhd,false,limits).width-6144)<.001f);
        CHECK(stock_marker_viewport(full,uhd,false).width<=4096);
        auto limited=src;
        auto restricted=original;
        adjust_marker_tiles(frame,limited,restricted,{1110,4096});
        CHECK(limited[0].viewport.width==1110 && limited[1].viewport.width==1110);
        CHECK(std::abs(restricted.y[0]-(1.f/1.2f-1.f))<1.e-6f);
        // The right raster and occlusion locations are different at nonzero
        // zoom. Reconstruct both axes for unequal lenses and several depths.
        for(int step=0;step<=StockHudTuning::zoom_limit;++step) {
            l.tuning.marker_zoom=r.tuning.marker_zoom=int8_t(step);
            auto pair=src;
            const ClipRows proj{{.98f,1,-1.12f,-.16f},{0,1.003f,.02f,-.008f}};
            auto data=proj;
            adjust_marker_tiles(frame,pair,data);
            CHECK(data.x==proj.x && data.y[1]==proj.y[1] && data.y[2]==proj.y[2] && data.y[3]==proj.y[3]);
            for(float z:{.00001f,.012f,.035f,.2f}) for(int axis=0;axis<2;++axis) {
                const auto& row=axis ? proj.y : proj.x;
                const auto raster=[&](unsigned i,float ndc) {
                    const auto& a=src[i].viewport;
                    const auto& b=pair[i].viewport;
                    return axis ? ((b.y-a.y)*2+(1+ndc)*b.height)/a.height-1 :
                                  ((b.x-a.x)*2+(1+ndc)*b.width)/a.width-1;
                };
                const float base=.056f;
                const float right=row[axis]*base+row[2]*z+row[3];
                const float rx=raster(1,right+data.y[0]*row[2]*z);
                CHECK(std::abs(rx-row[axis]*raster(0,base)-(row[2]*z+row[3]))<1.e-5f);
            }
        }
        l.tuning.marker_zoom=r.tuning.marker_zoom=2;
        for(int direction:{-1,1}) {
            *divided=src;
            l.tuning.marker_relief=r.tuning.marker_relief=int8_t(direction);
            adjusted=original;
            adjust_marker_tiles(frame,*divided,adjusted);
            const float dx0=((*divided)[0].viewport.x-zoomed[0].viewport.x)*l.span_x;
            const float dx1=((*divided)[1].viewport.x-zoomed[1].viewport.x)*r.span_x;
            CHECK(dx0*direction<0 && dx1*direction>0 && std::abs(dx0+dx1)<.001f);
        }
        *divided=src;
        r.pair++;
        adjusted=original;
        adjust_marker_tiles(frame,*divided,adjusted);
        CHECK((*divided)[0].viewport.width==925 && (*divided)[1].viewport.width==925);
        frame.lenses=before;
    }
    {
        // Scaleform subpanel in a graded, odd-width render surface. The
        // original scissor is not a screen rectangle in either eye anymore.
        VkViewport v{0,0,1851,1041,0,1};
        VkRect2D area{{0,0},{1851,1041}}, mask{{744,451},{375,116}};
        auto& a=frame.lenses[0];
        CHECK(!stock_hud_draw(a,StockHudKind::Screen,area,v,mask));
        CHECK(!stock_hud_draw(a,StockHudKind::Strip,area,v,mask,true));
        CHECK(!stock_hud_draw(a,StockHudKind::None,area,v,mask,true));
        CHECK(!stock_hud_draw(a,StockHudKind::Screen,area,v,{{1800,0},{52,200}},true));
        CHECK(!stock_hud_draw(a,StockHudKind::Screen,area,v,{{0,0},{0,120}},true));
        CHECK(!stock_hud_draw(a,StockHudKind::Screen,area,v,{{0,-1},{320,99}},true));
        auto panel=stock_hud_draw(a,StockHudKind::Screen,area,v,mask,true);
        CHECK(panel && panel->clip && panel->clip->original.offset.x==744);
        auto packed=pack_hud(frame,*panel);
        CHECK(packed);
        for(int i=0;i<2;++i) {
            const auto& [vp,sc]=packed->tiles[i];
            CHECK(sc.offset.x>=i*926 && sc.offset.x+sc.extent.width<=i*926+925);
            CHECK(sc.offset.x==int(std::floor(vp.x+744.f/1851*vp.width)));
            CHECK(sc.offset.y==int(std::floor(vp.y+451.f/1041*vp.height)));
            CHECK(sc.offset.x+sc.extent.width==int(std::ceil(vp.x+1119.f/1851*vp.width)));
            CHECK(sc.offset.y+sc.extent.height==int(std::ceil(vp.y+567.f/1041*vp.height)));
        }
    }
    for(auto kind:{StockHudKind::Screen,StockHudKind::Strip}) {
        VkViewport viewport{0,0,1850,1041,0,1};
        VkRect2D area{{0,0},{1850,1041}},clip=area;
        if(kind==StockHudKind::Strip) clip.extent.height=160;
        auto panel=stock_hud_draw(frame.lenses[0],kind,area,viewport,clip);
        CHECK(panel);
        if(!panel->clip) panel->clip=StockHudDraw::Clip{clip,clip};
        auto packed=pack_hud(frame,*panel);
        CHECK(packed && packed->right.eye==1);
        for(int i=0;i<2;++i) {
            const auto& t=packed->tiles[i];
            CHECK(t.scissor.extent.width==925 && t.scissor.offset.x==925*i);
            CHECK(t.viewport.x>=925*i && t.viewport.x+t.viewport.width<=925*(i+1));
            CHECK(std::abs((t.viewport.x+.5f*t.viewport.width)/925-i-frame.lenses[i].center_x)<1e-5f);
            CHECK(t.scissor.offset.y==panel->clip->adjusted.offset.y);
            CHECK(t.scissor.extent.height==panel->clip->adjusted.extent.height);
        }
        panel->pair++;
        CHECK(!pack_hud(frame,*panel));
    }
    if(argc>=3) {
        fs::create_directories(argv[2]);
        uint32_t total{},success{},direct{},markers{},coverage{},portalVertex{},portalFragment{};
        for(const auto& file:fs::directory_iterator(argv[1])) {
            if(file.path().extension()!=".spv")continue;
            if(argc==4 && !fs::exists(fs::path(argv[3])/file.path().filename()) &&
               fs::file_size(file.path())!=1412 && fs::file_size(file.path())!=15416)continue;
            const auto src=read_spv(file.path());++total;
            const bool fragment=light_program(src,true)==LightProgram::Reflection;
            auto v=marker_coverage_variant(src);
            const bool coverage_shader=v.has_value();
            if(v) {
                ++coverage;
                const bool strokes=src.size()*4==2288 || src.size()*4==2416;
                const auto& code=v->code;
                CHECK(code[3]==src[3]+(strokes ? 9 : 6) && code.size()==src.size()+(strokes ? 44 : 29));
                // Only replace the occluded store; leave the other branch and
                // the final alpha multiply intact.
                bool conditional{};
                for(size_t i=5;i<code.size();i+=code[i]>>16) {
                    CHECK(code[i]>>16);
                    if((code[i]&65535)!=SpvOpSelect || code[i+2]!=src[3]+5) continue;
                    CHECK(!conditional && i>=15 && i+9<code.size());
                    CHECK((code[i-15]&65535)==SpvOpFOrdGreaterThan && code[i-12]==code[i+5]);
                    CHECK((code[i-10]&65535)==SpvOpFOrdLessThan && code[i-7]==code[i+5]);
                    CHECK((code[i-5]&65535)==SpvOpLogicalAnd && code[i+3]==code[i-3]);
                    CHECK((code[i+6]&65535)==SpvOpStore && code[i+8]==code[i+2]);
                    const size_t tail=code.size()-i-9;
                    CHECK(std::equal(code.end()-tail,code.end(),src.end()-tail));
                    conditional=true;
                }
                CHECK(conditional);
                auto other=src;
                other.back()^=1;
                CHECK(!marker_coverage_variant(other));
            } else v=fragment || light_program(src,false)==LightProgram::Reflection ?
                reflection_variant(src,fragment) : vertex_variant(src);
            const bool maskFS=light_program(src,true)==LightProgram::PortalMask;
            if(maskFS || light_program(src,false)==LightProgram::PortalMask) {
                if(maskFS) {
                    ++portalFragment;
                    CHECK(!v);
                } else {
                    ++portalVertex;
                    CHECK(v && v->light==LightProgram::PortalMask && v->matrices && !v->positions);
                }
                // Only change generator metadata. A valid but unrecognized
                // module without S_PASS must not bypass the geometry gate.
                auto other=src;other[2]^=1;
                CHECK(light_program(other,maskFS)==LightProgram::None && !vertex_variant(other));
            }
            if(!v) continue;
            if(v->light==LightProgram::Billboard || v->light==LightProgram::Sprite) {
                // Validate data flow on the real capture as well as row math.
                uint32_t y{},vertical{}; bool dot{};
                for(size_t i=5;i<v->code.size();i+=v->code[i]>>16) {
                    const auto* op=v->code.data()+i;
                    if((op[0]&65535)==SpvOpCompositeExtract && op[2]>=src[3] && op[4]==1 && !y) y=op[2];
                    if((op[0]&65535)==SpvOpCompositeConstruct && (op[0]>>16)==7 && y && op[4]==y)
                        vertical=op[2];
                    if((op[0]&65535)==SpvOpDot && vertical && op[4]==vertical) dot=true;
                }
                CHECK(dot);
            }
            CHECK(!vertex_variant(v->code));
            CHECK(!reflection_variant(v->code,fragment));
            CHECK(!marker_coverage_variant(v->code));
            ++success;direct+=!v->matrices;
            markers+=v->light==LightProgram::Marker && !coverage_shader;
            std::ofstream dst(fs::path(argv[2])/file.path().filename(),std::ios::binary);
            CHECK(dst.write(reinterpret_cast<const char*>(v->code.data()),v->code.size()*4));
        }
        std::cout<<"Modules="<<total<<" variants="<<success<<" direct="<<direct<<" markers="<<markers
                 <<" coverage="<<coverage<<" portalVS="<<portalVertex<<" portalFS="<<portalFragment<<"\n";
        CHECK(success);
    }
    std::cout<<"Atlas clip and tile checks passed.\n";
}
