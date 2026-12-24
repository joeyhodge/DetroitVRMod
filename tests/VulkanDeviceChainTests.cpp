#include "layer/VulkanDeviceChain.hpp"
#include "layer/PrivateQueueSubmitForward.hpp"
#include "layer/PrivateCommandForward.hpp"
#include <cstdio>
#include <thread>
#include <type_traits>

using namespace detroitvr;
namespace {
template<int Id>
VKAPI_ATTR void VKAPI_CALL update(VkDevice,uint32_t,const VkWriteDescriptorSet*,uint32_t,const VkCopyDescriptorSet*) {
    // Give each simulated entry a distinct body even with linker ICF.
    static volatile int called{};
    called=Id;
}
bool stock_sample_chain() {
    constexpr auto loader=update<1>,ours=update<2>,driver=update<3>,overlay=update<4>;
    return stock_sample_chain_starts_here(loader,loader,ours,ours,driver) &&
        !stock_sample_chain_starts_here(overlay,loader,ours,ours,driver) &&
        !stock_sample_chain_starts_here(loader,loader,overlay,ours,driver) &&
        !stock_sample_chain_starts_here(loader,loader,nullptr,ours,driver) &&
        !stock_sample_chain_starts_here(nullptr,nullptr,ours,ours,driver) &&
        !stock_sample_chain_starts_here(loader,loader,ours,ours,nullptr) &&
        !stock_sample_chain_starts_here(loader,loader,ours,ours,ours) &&
        !stock_sample_chain_starts_here(loader,loader,ours,ours,loader);
}
int outer_calls{},next_calls{};
bool observed_nested{},isolated{};
VKAPI_ATTR void VKAPI_CALL nested(VkDevice) {observed_nested=VulkanDeviceChain::active();}
VKAPI_ATTR VkResult VKAPI_CALL shader(VkDevice device,const VkShaderModuleCreateInfo*,
    const VkAllocationCallbacks*,VkShaderModule*) {
    if(!VulkanDeviceChain::active()) {++outer_calls;return VK_NOT_READY;}
    VulkanDeviceEntry<nested>::call(device);
    std::thread worker([]{isolated=!VulkanDeviceChain::active();});worker.join();
    if(!VulkanDeviceChain::active()) return VK_ERROR_INITIALIZATION_FAILED;
    ++next_calls;return VK_SUCCESS;
}
static_assert(std::is_same_v<decltype(&VulkanDeviceEntry<shader>::call),PFN_vkCreateShaderModule>);
using Life=PrivateCommandForward<shader>;
bool again{},different{},mask_error{};
int lower{};
VKAPI_ATTR VkResult VKAPI_CALL saved_shader(VkDevice d,const VkShaderModuleCreateInfo* i,
    const VkAllocationCallbacks* a,VkShaderModule* s) {
    auto next=+[](VkDevice,const VkShaderModuleCreateInfo*,const VkAllocationCallbacks*,VkShaderModule*) {
        ++lower;return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    };
    const auto result=again ? Life::downstream(next,different ? VkDevice(123) : d,i,a,s) : next(d,i,a,s);
    return mask_error ? VK_SUCCESS : result;
}
bool lifecycle() {
    for(int n=0;n<4;++n) {
        again=n!=0;different=n==2;mask_error=n==3;lower=0;int rejects{};
        const auto result=Life::imported(saved_shader,[&]{++rejects;},nullptr,nullptr,nullptr,nullptr);
        if(Life::active || lower!=1 || rejects!=(n>=2 ? 1 : 0) ||
            result!=(mask_error ? VK_SUCCESS : VK_ERROR_OUT_OF_DEVICE_MEMORY)) return false;
    }
    return true;
}

int observed_native{},observed_shadow{},rejected{},driver_draws{},case_id{};
VKAPI_ATTR void VKAPI_CALL world_driver(VkCommandBuffer,uint32_t,uint32_t,uint32_t,uint32_t) {++driver_draws;}
using DrawRoute=PrivateCommandForward<world_driver>;
int wrappers{},chain_draws{};
VKAPI_ATTR void VKAPI_CALL checked_driver(VkCommandBuffer,uint32_t,uint32_t,uint32_t,uint32_t) {
    if(VulkanDeviceChain::active()) ++chain_draws;
}
VKAPI_ATTR void VKAPI_CALL checked_wrapper(VkCommandBuffer c,uint32_t n,uint32_t i,uint32_t f,uint32_t a) {
    ++wrappers;
    using Route=PrivateCommandForward<checked_wrapper>;
    if(Route::active) Route::downstream(checked_driver,c,n,i,f,a);
    else checked_driver(c,n,i,f,a);
}
VKAPI_ATTR void VKAPI_CALL checked_app(VkCommandBuffer c,uint32_t n,uint32_t i,uint32_t f,uint32_t a) {
    using Entry=VulkanDeviceEntry<checked_wrapper>;
    Entry::call(case_id==1 ? VkCommandBuffer(321) : c,case_id==2 ? n+1 : n,i,f,a);
    if(case_id==3) Entry::call(c,n,i,f,a);
}
VKAPI_ATTR VkResult VKAPI_CALL reset_driver(VkCommandBuffer,VkCommandBufferResetFlags) {
    ++chain_draws;
    return VulkanDeviceChain::active() ? VK_ERROR_OUT_OF_DEVICE_MEMORY : VK_ERROR_DEVICE_LOST;
}
VKAPI_ATTR VkResult VKAPI_CALL reset_wrapper(VkCommandBuffer c,VkCommandBufferResetFlags flags) {
    ++wrappers;
    return PrivateCommandForward<reset_wrapper>::downstream(reset_driver,c,flags);
}
VKAPI_ATTR VkResult VKAPI_CALL reset_outer(VkCommandBuffer c,VkCommandBufferResetFlags flags) {
    const auto result=VulkanDeviceEntry<reset_wrapper>::call(c,case_id==1 ? 1u : flags);
    return case_id==2 ? VK_SUCCESS : result;
}
bool cached_reset() {
    using Route=PrivateCommandForward<reset_wrapper>;
    for(case_id=0;case_id<3;++case_id) {
        chain_draws=wrappers=rejected=0;
        auto result=Route::imported(reset_outer,[]{++rejected;},VkCommandBuffer(1),0,reset_driver);
        if(result!=(case_id==2 ? VK_SUCCESS : VK_ERROR_OUT_OF_DEVICE_MEMORY) ||
            rejected!=(case_id!=0) || chain_draws!=1 || wrappers!=(case_id==1) || Route::active) return false;
    }
    return true;
}
bool cached_draw() {
    using Route=PrivateCommandForward<checked_wrapper>;
    for(case_id=0;case_id<=4;++case_id) {
        wrappers=chain_draws=rejected=0;
        Route::record_import(checked_app,[](auto emit,bool) {emit(VkCommandBuffer(123),3,1,0,0);},
            []{++rejected;},case_id==4 ? nullptr : checked_driver);
        if(Route::active || Route::outer || chain_draws!=1+(case_id==3) ||
            wrappers!=(case_id!=0) || rejected!=(case_id>0 && case_id<4)) return false;
    }
    VulkanDeviceEntry<checked_wrapper>::call({},3,1,0,0);
    return wrappers==2 && chain_draws==2 && !VulkanDeviceChain::active();
}
void world_body(PFN_vkCmdDraw fn,bool metadata_only) {
    if(metadata_only) ++observed_shadow; else ++observed_native;
    fn({},3,1,0,0);
}
VKAPI_ATTR void VKAPI_CALL world_app(VkCommandBuffer c,uint32_t n,uint32_t i,uint32_t f,uint32_t a) {
    if(!case_id) return world_driver(c,n,i,f,a);
    const auto callback=[&]{DrawRoute::observe_callback(world_driver,world_body,[]{++rejected;},
        c,case_id==2 ? 42u : n,i,f,a);};
    callback();
    if(case_id==3) callback();
}
bool world_import() {
    if(!cached_draw() || !cached_reset()) return false;
    for(case_id=0;case_id<4;++case_id) {
        observed_native=observed_shadow=rejected=driver_draws=0;
        DrawRoute::observe_import(world_app,world_body,[]{++rejected;},{},3,1,0,0);
        if(DrawRoute::active || driver_draws!=(case_id==3?2:1) || observed_shadow!=(case_id==0) ||
            observed_native!=(case_id==1 || case_id==3) || bool(rejected)!=(case_id>=2)) return false;
    }
    int refusals{},observations{};
    for(case_id=0;case_id<4;++case_id) {
        observed_native=observed_shadow=rejected=driver_draws=0;
        DrawRoute::record_import(world_app,world_body,[]{++rejected;});
        if(DrawRoute::active || DrawRoute::outer || observed_native!=1 || observed_shadow ||
            driver_draws!=(case_id==3?2:1) || bool(rejected)!=(case_id>=2)) return false;
    }
    auto via=[&](auto fn,bool meta) {
        if(meta) ++observations;
        return fn({},nullptr,nullptr,nullptr);
    };
    auto failure=+[](VkDevice,const VkShaderModuleCreateInfo*,const VkAllocationCallbacks*,VkShaderModule*) {
        return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    };
    return Life::observe_import(failure,via,[&]{++refusals;},{},nullptr,nullptr,nullptr)==VK_ERROR_OUT_OF_DEVICE_MEMORY &&
        observations==1 && !refusals && !Life::active;
}
using Forward=PrivateQueueSubmitForward;
enum class Path {Bypass, Callback, Changed, Repeated, MaskError};
Path path{};
int imports{},native_calls{},substituted{};
bool wrong_args{};
VkResult api_result{};
VkSubmitInfo native{VK_STRUCTURE_TYPE_SUBMIT_INFO},replacement{VK_STRUCTURE_TYPE_SUBMIT_INFO};
const Forward::Args args{reinterpret_cast<VkQueue>(1),1,&native,reinterpret_cast<VkFence>(2)};
VKAPI_ATTR VkResult VKAPI_CALL driver(VkQueue queue,uint32_t count,const VkSubmitInfo* p,VkFence fence) {
    ++native_calls;substituted+=p==&replacement;
    wrong_args|=queue!=args.queue || count!=1 || !p || fence!=args.fence;
    return api_result;
}
VKAPI_ATTR VkResult VKAPI_CALL imported(VkQueue q,uint32_t n,const VkSubmitInfo* p,VkFence f) {
    ++imports;
    wrong_args|=!Forward::active() || p!=&native;
    if(path==Path::Bypass) return driver(q,n,p,f);
    VkSubmitInfo other=native;
    const Forward::Args input{q,n,path==Path::Changed ? &other : p,f};
    const auto r=Forward::downstream(input,driver);
    if(path==Path::Repeated) return Forward::downstream(input,driver);
    return path==Path::MaskError ? VK_SUCCESS : r;
}
bool check_submit(Path scenario,VkResult result,bool standalone=false) {
    path=scenario;api_result=result;imports=native_calls=substituted=0;wrong_args=false;
    int device_calls{};
    auto on_device=[&](PFN_vkQueueSubmit fn) {
        ++device_calls;
        return fn(args.queue,args.count,&replacement,args.fence);
    };
    const auto out=Forward::submit(args,standalone ? nullptr : imported,driver,on_device);
    const bool transformed=standalone || (path!=Path::Bypass && path!=Path::Changed);
    const bool coherent=standalone || path==Path::Bypass || path==Path::Callback;
    const int expected_device_calls=transformed ? 1 : 0;
    return !wrong_args && !Forward::active() && imports==(standalone ? 0 : 1) &&
        native_calls==(path==Path::Repeated ? 2 : 1) && device_calls==expected_device_calls &&
        substituted==expected_device_calls && out.execution==result && out.consistent==coherent &&
        out.application==(path==Path::MaskError ? VK_SUCCESS : result);
}

bool proc_cache() {
    VulkanNextProcCache<PFN_vkQueueSubmit> cache;
    const auto d = reinterpret_cast<VkDevice>(1), other = reinterpret_cast<VkDevice>(2);
    unsigned lookups{};
    const auto next = [&] { ++lookups; return &driver; };
    const auto replaced = [&] { ++lookups; return &imported; };
    const auto absent = [&] { ++lookups; return PFN_vkQueueSubmit{}; };
    return cache.find(d,1,"vkQueueSubmit",next)==&driver &&
        cache.find(d,1,"vkQueueSubmit",next)==&driver && lookups==1 &&
        cache.find(d,1,"vkQueueSubmitAlias",replaced)==&imported && lookups==2 &&
        cache.find(other,1,"vkQueueSubmitAlias",next)==&driver && lookups==3 &&
        cache.find(other,2,"vkQueueSubmitAlias",absent)==nullptr && lookups==4 &&
        cache.find(other,2,"vkQueueSubmitAlias",replaced)==&imported &&
        cache.find(other,2,"vkQueueSubmitAlias",replaced)==&imported && lookups==5;
}
}
int main() {
    if(!stock_sample_chain()) return 6;
    if(!proc_cache()) return 5;
    if(!world_import() || !lifecycle()) return 4;
    if(VulkanDeviceEntry<shader>::call({},nullptr,nullptr,nullptr)!=VK_SUCCESS ||
        !observed_nested || !isolated || next_calls!=1 || outer_calls || VulkanDeviceChain::active()) return 1;
    if(shader({},nullptr,nullptr,nullptr)!=VK_NOT_READY || outer_calls!=1) return 2;
    if(!check_submit(Path::Bypass,VK_SUCCESS) || !check_submit(Path::Bypass,VK_ERROR_DEVICE_LOST) ||
        !check_submit(Path::Callback,VK_SUCCESS) || !check_submit(Path::Callback,VK_ERROR_DEVICE_LOST) ||
        !check_submit(Path::Changed,VK_SUCCESS) || !check_submit(Path::Repeated,VK_SUCCESS) ||
        !check_submit(Path::MaskError,VK_ERROR_DEVICE_LOST) || !check_submit(Path::Callback,VK_SUCCESS,true)) return 3;
    std::puts("Loader callback remained downstream; nested, thread and direct-entry checks passed.");
}
