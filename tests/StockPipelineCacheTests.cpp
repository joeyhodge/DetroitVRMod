#include "layer/StockPipelineCache.hpp"
#include "layer/StockPipelineProbe.hpp"
#include <cstdio>
#include <thread>

using namespace detroitvr::atlas;
#define CHECK(x) do {if(!(x)){std::fprintf(stderr,"cache check failed at %d: %s\n",__LINE__,#x);return 1;}}while(false)
namespace {
std::vector<uint8_t> blob;
unsigned cold,warm,destroyed;
bool reject{},truncate{};
bool canProbe{};
VKAPI_ATTR void VKAPI_CALL readFeatures(VkPhysicalDevice,VkPhysicalDeviceFeatures2* info) {
    auto* p=static_cast<VkPhysicalDevicePipelineCreationCacheControlFeatures*>(info->pNext);
    p->pipelineCreationCacheControl=canProbe ? VK_TRUE:VK_FALSE;
}
VKAPI_ATTR VkResult VKAPI_CALL extensions(VkPhysicalDevice,const char*,uint32_t* count,VkExtensionProperties* out) {
    if(out) *out={VK_EXT_PIPELINE_CREATION_CACHE_CONTROL_EXTENSION_NAME,3};
    *count=1;
    return VK_SUCCESS;
}
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL instanceFunction(VkInstance,const char* name) {
    if(!std::strcmp(name,"vkGetPhysicalDeviceFeatures2")) return reinterpret_cast<PFN_vkVoidFunction>(readFeatures);
    if(!std::strcmp(name,"vkEnumerateDeviceExtensionProperties")) return reinterpret_cast<PFN_vkVoidFunction>(extensions);
    return nullptr;
}
VKAPI_ATTR VkResult VKAPI_CALL create(VkDevice,const VkPipelineCacheCreateInfo* info,
                                     const VkAllocationCallbacks*,VkPipelineCache* dest) {
    if(info->flags) return VK_ERROR_UNKNOWN;
    if(info->initialDataSize) {
        ++warm;
        if(reject || info->initialDataSize!=blob.size() ||
           std::memcmp(info->pInitialData,blob.data(),blob.size())) return VK_ERROR_INITIALIZATION_FAILED;
    } else ++cold;
    *dest=reinterpret_cast<VkPipelineCache>(uintptr_t(42));
    return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL get(VkDevice,VkPipelineCache,size_t* n,void* data) {
    if(data && *n>=blob.size()) std::memcpy(data,blob.data(),blob.size());
    *n=blob.size();
    return data && truncate ? VK_INCOMPLETE:VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL destroy(VkDevice,VkPipelineCache,const VkAllocationCallbacks*) {++destroyed;}
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL load(VkDevice,const char* name) {
    if(!std::strcmp(name,"vkCreatePipelineCache")) return reinterpret_cast<PFN_vkVoidFunction>(create);
    if(!std::strcmp(name,"vkGetPipelineCacheData")) return reinterpret_cast<PFN_vkVoidFunction>(get);
    if(!std::strcmp(name,"vkDestroyPipelineCache")) return reinterpret_cast<PFN_vkVoidFunction>(destroy);
    return nullptr;
}
}
int main() {
    {
        const auto host=reinterpret_cast<VkInstance>(uintptr_t(1));
        const auto gpu=reinterpret_cast<VkPhysicalDevice>(uintptr_t(2));
        ProbeFeature probe;
        VkPhysicalDeviceMultiviewFeatures mv{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTIVIEW_FEATURES};
        VkDeviceCreateInfo device{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,&mv};
        const char* names[]{"VK_KHR_swapchain",VK_EXT_PIPELINE_CREATION_CACHE_CONTROL_EXTENSION_NAME};
        device.ppEnabledExtensionNames=names;device.enabledExtensionCount=1;
        const auto prepare=[&] {return probe.prepare(host,instanceFunction,gpu,VK_API_VERSION_1_1,device);};
        CHECK(!prepare() && device.pNext==&mv && device.ppEnabledExtensionNames==names);
        canProbe=true;
        CHECK(prepare() && device.enabledExtensionCount==2 && device.pNext==&probe.feature);
        CHECK(probe.feature.pNext==&mv && mv.pNext==nullptr && !std::strcmp(device.ppEnabledExtensionNames[1],names[1]));
        VkPhysicalDeviceVulkan13Features existing{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
        device.pNext=&existing;
        CHECK(!prepare() && device.pNext==&existing);
        existing.pipelineCreationCacheControl=true;
        CHECK(prepare() && device.pNext==&existing);
        ProbeFeature other;
        device.pNext=&mv;
        CHECK(other.prepare(host,instanceFunction,gpu,VK_API_VERSION_1_1,device) && device.enabledExtensionCount==2);
    }
    {
        struct Driver {
            unsigned mask{};
            mutable unsigned attempts{},destroyed{};
            bool backfill{};
            VkResult CreateGraphicsPipelines(VkDevice,VkPipelineCache key,uint32_t n,
                    const VkGraphicsPipelineCreateInfo* ci,const void*,VkPipeline* out) const {
                ++attempts;
                if(backfill && attempts==2) {
                    if(!key || n!=1 || ci[0].flags!=0 || ci[0].subpass!=2) return VK_ERROR_UNKNOWN;
                    out[0]=reinterpret_cast<VkPipeline>(uintptr_t(2));
                    return VK_SUCCESS;
                }
                for(unsigned i=0;i<n;++i) {
                    if(bool(key)!=bool(ci[i].flags&VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT))
                        return VK_ERROR_UNKNOWN;
                    if(!key || (mask&(1<<i))) out[i]=reinterpret_cast<VkPipeline>(uintptr_t(ci[i].subpass));
                }
                if(mask==5) return VK_ERROR_DEVICE_LOST;
                return !key || mask==3 ? VK_SUCCESS:VK_PIPELINE_COMPILE_REQUIRED;
            }
            void DestroyPipeline(VkDevice,VkPipeline,const void*) const {++destroyed;}
        };
        VkGraphicsPipelineCreateInfo one{},two{};
        one.subpass=1;two.subpass=2;
        const auto key=reinterpret_cast<VkPipelineCache>(uintptr_t(1));
        {
            Driver api{1};
            api.backfill=true;
            WarmPipelines w;
            const auto status=w.probe(api,{},key,one,&two);
            VkPipeline second{};
            CHECK(w.complete(api,{},status,one,&two,second,key) && second && api.attempts==2);
        }
        for(unsigned mask:{0u,1u,2u,3u,5u}) {
            const Driver api{mask};
            WarmPipelines w;
            const auto status=w.probe(api,{},key,one,&two);
            CHECK(w.ready==(mask&1)+((mask>>1)&1));
            CHECK(!one.flags && !two.flags);
            if(!mask) {CHECK(status==VK_PIPELINE_COMPILE_REQUIRED && api.attempts==1);continue;}
            VkPipeline both{};
            auto packed=w.complete(api,{},status,one,&two,both);
            if(mask==5) {CHECK(!packed && !both && api.attempts==1 && api.destroyed==1);continue;}
            CHECK(uintptr_t(packed)==1 && uintptr_t(both)==2 && api.attempts==(mask==3 ? 1:2));
        }
        WarmPipelines w;
        const Driver api{3};
        VkPipeline both{};
        const auto status=w.probe(api,{},key,one,nullptr);
        CHECK(w.ready==1 && w.complete(api,{},status,one,nullptr,both) && !both && api.attempts==1);
    }
    VkPhysicalDeviceProperties p{};
    p.vendorID=5;p.deviceID=2;p.driverVersion=3;p.pipelineCacheUUID[1]=17;
    VkPipelineCacheHeaderVersionOne h{};
    h.headerSize=sizeof h;h.headerVersion=VK_PIPELINE_CACHE_HEADER_VERSION_ONE;
    h.vendorID=p.vendorID;h.deviceID=p.deviceID;
    std::memcpy(h.pipelineCacheUUID,p.pipelineCacheUUID,VK_UUID_SIZE);
    blob.resize(sizeof h+23,72);
    std::memcpy(blob.data(),&h,sizeof h);
    const auto file=std::filesystem::temp_directory_path()/
        ("DetroitVRCacheTest-"+std::to_string(GetCurrentProcessId())+"-"+std::to_string(GetTickCount64())+".bin");
    PipelineCache cache;
    const auto d=reinterpret_cast<VkDevice>(uintptr_t(1));
    cache.open(d,load,p,file);CHECK(cache.handle && cold==1 && !cache.loaded);
    {
        std::jthread a([&]{for(int j=0;j<100;++j) cache.used();});
        std::jthread b([&]{for(int j=0;j<100;++j) cache.used();});
    }
    cache.close();CHECK(destroyed==1 && PipelineSeed::load(file,p)==blob);
    cache.open(d,load,p,file);CHECK(warm==1 && cache.loaded==blob.size());
    for(int i=0;i<64;++i) {
        CHECK(cache.try_begin());
        cache.probed(0,2,25,100);
    }
    CHECK(!cache.expensive && cache.missing==128 && !cache.ready && !cache.try_begin(2099));
    for(int i=0;i<275;++i) {
        CHECK(cache.try_begin(2100));
        cache.probed(1,1,i%32==0 ? 12000:15,2100);
    }
    CHECK(cache.ready==275 && cache.cooldowns==1);
    for(int i=0;i<8;++i) {
        CHECK(cache.try_begin(2101));
        cache.probed(2,2,11000,2101,false,true);
    }
    CHECK(cache.ready==291 && cache.cooldowns==1);
    for(int i=0;i<5;++i) {
        CHECK(cache.try_begin(2200));
        cache.probed(1,1,9000,2200);
    }
    CHECK(cache.cooldowns==2 && !cache.try_begin(4199) && cache.try_begin(4200));
    cache.probed(1,1,2,4200);
    CHECK(cache.try_begin(4220));
    cache.probed(0,1,50,4220,true);
    CHECK(!cache.try_begin(4221)); // Still owned across probe -> private fill.
    cache.filled(true);
    CHECK(cache.try_begin(4222));
    cache.finish(false,0);
    cache.flush();CHECK(cache.persisted==blob.size());
    cache.close();
    cache.open(d,load,p,file);CHECK(!cache.expensive && !cache.missing);
    CHECK(cache.try_begin() && !cache.try_begin());
    cache.finish(false,9000);
    for(unsigned i=0;i<4;++i) {
        CHECK(cache.try_begin());
        cache.finish(true,4100);
    }
    CHECK(!cache.try_begin() && cache.serviced==4 && cache.bypassed==2 && cache.expensive);
    truncate=true;cache.used();cache.flush();CHECK(!cache.persisted);cache.close();
    CHECK(PipelineSeed::load(file,p)==blob);
    reject=true;cache.open(d,load,p,file);
    CHECK(cache.handle && !cache.loaded && warm==3 && cold==2 && cache.try_begin());
    cache.finish(false,0);cache.close();
    auto other=p;other.driverVersion++;
    CHECK(PipelineSeed::load(file,other).empty());
    other=p;other.pipelineCacheUUID[1]++;CHECK(PipelineSeed::load(file,other).empty());
    other=p;other.vendorID++;CHECK(PipelineSeed::load(file,other).empty());
    other=p;other.deviceID++;CHECK(PipelineSeed::load(file,other).empty());
    std::fstream io(file,std::ios::binary|std::ios::in|std::ios::out);
    io.seekp(-1,std::ios::end).put('x');io.close();
    CHECK(PipelineSeed::load(file,p).empty());
    std::filesystem::resize_file(file,8);CHECK(PipelineSeed::load(file,p).empty());
    CHECK(std::filesystem::remove(file));
    std::puts("Pipeline cache: warm, cold, partial, concurrent use, driver rejection and corruption passed.");
}
