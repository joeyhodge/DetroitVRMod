#pragma once

#include <vulkan/vulkan.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <mutex>

namespace detroitvr::output {

// This is the size of the final graded, side-by-side surface, not the
// resolution of Detroit's temporary scene attachments or the XR swapchains.
constexpr VkExtent2D size(unsigned height) noexcept {
    switch(height) {
    case 1296: return {2304,1296};
    case 1440: return {2560,1440};
    case 1512: return {2688,1512};
    case 1620: return {2880,1620};
    case 1728: return {3072,1728};
    case 1800: return {3200,1800};
    case 2160: return {3840,2160};
    default: return {};
    }
}

// Keep the negotiated size stable for the life of the device. Estimates
// reserve room for streaming, the eye bridge and desktop composition; a
// budget is not a guarantee that a later allocation will succeed.
constexpr unsigned affordable(unsigned request,uint64_t heap,uint64_t available,
                              const VkPhysicalDeviceLimits& limits) noexcept {
    if(!size(request).width) return 0;
    if(request<=1440) return request;
    constexpr uint64_t mib=1024ull*1024;
    struct Tier {unsigned height,capacity,free;};
    const bool wide=request==1512 || request==1728;
    for(auto tier:{Tier{2160,10240,6656},Tier{1800,7168,4864},Tier{1728,7168,4608},
                   Tier{1620,6144,3840},Tier{1512,6144,3456}}) {
        if(wide!=(tier.height==1512 || tier.height==1728)) continue;
        const auto e=size(tier.height);
        if(request>=tier.height && heap>=tier.capacity*mib && available>=tier.free*mib &&
           limits.maxImageDimension2D>=e.width && limits.maxFramebufferWidth>=e.width &&
           limits.maxFramebufferHeight>=e.height && limits.maxViewportDimensions[0]>=e.width &&
           limits.maxViewportDimensions[1]>=e.height && limits.maxStorageBufferRange>=8ull*e.width*e.height)
            return tier.height;
    }
    return 1440;
}

constexpr bool eligible(VkExtent2D desktop,VkExtent2D target) noexcept {
    // No logo/splash, minimised window, undefined WSI size or downscaling
    // an already larger desktop render. Only the tested landscape family.
    return desktop.width>=1280 && desktop.height>=720 &&
           target.width>desktop.width && target.height>desktop.height &&
           desktop.width*10>=desktop.height*16 && desktop.width<=desktop.height*2;
}

constexpr std::array instance_extensions{
    VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME,VK_EXT_SURFACE_MAINTENANCE_1_EXTENSION_NAME};

constexpr bool supported(VkExtent2D target,const VkSurfacePresentScalingCapabilitiesEXT& c) noexcept {
    return target.width && target.height &&
        (c.supportedPresentScaling&VK_PRESENT_SCALING_ASPECT_RATIO_STRETCH_BIT_EXT) &&
        (c.supportedPresentGravityX&VK_PRESENT_GRAVITY_CENTERED_BIT_EXT) &&
        (c.supportedPresentGravityY&VK_PRESENT_GRAVITY_CENTERED_BIT_EXT) &&
        c.minScaledImageExtent.width<=target.width && c.maxScaledImageExtent.width>=target.width &&
        c.minScaledImageExtent.height<=target.height && c.maxScaledImageExtent.height>=target.height;
}

constexpr VkSwapchainPresentScalingCreateInfoEXT presentation(const void* next) noexcept {
    return {VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_SCALING_CREATE_INFO_EXT,next,
        VK_PRESENT_SCALING_ASPECT_RATIO_STRETCH_BIT_EXT,VK_PRESENT_GRAVITY_CENTERED_BIT_EXT,
        VK_PRESENT_GRAVITY_CENTERED_BIT_EXT};
}

inline constexpr bool same(VkExtent2D a,VkExtent2D b) noexcept {
    return a.width==b.width && a.height==b.height;
}

// Only one active display on the Steam renderer. Do not change a resize
// request, a minimised window, or a second swapchain's dimensions.
struct Display {
    VkDevice device{};
    VkSurfaceKHR surface{};
    VkSwapchainKHR swapchain{};
    VkExtent2D desktop{},render{};
    explicit operator bool() const noexcept {return device && surface && swapchain;}
    bool matches(VkDevice d,VkSurfaceKHR s,VkExtent2D e) const noexcept {
        return device==d && surface==s && same(e,render) && render.width!=0;
    }
    bool adjust(VkSwapchainKHR chain,VkExtent2D current,VkExtent2D& requested) const noexcept {
        if(!*this || swapchain!=chain || !same(current,render) || !same(requested,desktop)) return false;
        requested=render;
        return true;
    }
    // Detroit clamps the world to its desktop mode *before* applying
    // resolution scaling. Never redirect other aspects, preview cameras
    // or a resolution change in progress.
    bool world(VkExtent2D client,VkExtent2D base,float scale,float aspect) const noexcept {
        if(!*this || !same(client,desktop) || !eligible(desktop,render) ||
           scale!=1.f || aspect!=16.f/9.f || base.width>=render.width || base.height>=render.height) return false;
        const auto w=std::min(desktop.width,desktop.height*16/9);
        const auto h=std::min(desktop.height,desktop.width*9/16);
        return base.width+1>=w && base.width<=w+1 && base.height+1>=h && base.height<=h+1;
    }
};

// No Vulkan/driver/engine calls under this lock. The renderer takes a
// snapshot at its normal resize comparison, not once per draw.
struct State {
    std::atomic_bool ready{};
    std::mutex guard;
    Display offer,live;
    uint64_t since{};
    unsigned recreations{},refreshes{};
    bool disabled{};
    bool advertise(Display info,uint64_t now) {
        std::scoped_lock lock(guard);
        if(!ready || disabled || !info.device || !info.surface || !eligible(info.desktop,info.render) ||
           (live && (live.device!=info.device || live.surface!=info.surface))) return false;
        if(now-since>=2000) {since=now;recreations=0;}
        if(recreations>=5) {disabled=true;offer={};return false;}
        offer=info;
        return true;
    }
    Display pending() {
        std::scoped_lock lock(guard);
        return offer;
    }
    void created(Display d,VkSwapchainKHR chain) {
        std::scoped_lock lock(guard);
        if(chain && offer.matches(d.device,d.surface,d.render) && same(d.desktop,offer.desktop)) {
            live=d; live.swapchain=chain; ++recreations; refreshes=0;
            offer={};
        }
    }
    bool refresh(const Display& d) {
        std::scoped_lock lock(guard);
        return live && live.swapchain==d.swapchain && ++refreshes<=3;
    }
    // An unsupported scene must not leave a high-res WSI chain active
    // with a low-res world. Let the engine's next size check recreate it.
    bool withdraw(const Display& d) {
        std::scoped_lock lock(guard);
        if(!live || live.swapchain!=d.swapchain || live.device!=d.device) return false;
        disabled=true;
        offer={};
        live={};
        return true;
    }
    void destroyed(VkDevice d,VkSwapchainKHR chain) {
        std::scoped_lock lock(guard);
        if(live.device==d && live.swapchain==chain) live={};
    }
    Display current() {
        std::scoped_lock lock(guard);
        return live;
    }
};
inline State state;

} // namespace detroitvr::output
