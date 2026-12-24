#pragma once

#include <vulkan/vulkan.h>
#include <openxr/openxr.h>

#include <algorithm>
#include <cstring>
#include <span>
#include <string_view>
#include <vector>

namespace detroitvr::xr_vk {

enum class Binding { None, Enable, Enable2 };

constexpr Binding binding(bool enable, bool enable2) noexcept {
    return enable2 ? Binding::Enable2 : enable ? Binding::Enable : Binding::None;
}

// XrVersion uses a different bit layout from VkApplicationInfo::apiVersion.
// Keep 1.1 when supported, but honor the runtime's declared major/minor range.
constexpr uint32_t instance_version(XrVersion minimum, XrVersion maximum, uint32_t loader) noexcept {
    constexpr auto minor_mask = ~XrVersion{0xffffffff};
    minimum &= minor_mask;
    maximum &= minor_mask;
    const auto available = XR_MAKE_VERSION(VK_API_VERSION_MAJOR(loader),VK_API_VERSION_MINOR(loader),0);
    const auto lowest = std::max<XrVersion>(minimum,XR_MAKE_VERSION(1,0,0));
    const auto highest = std::min<XrVersion>(maximum,available);
    if (highest < lowest) return 0;
    const auto selected = std::clamp<XrVersion>(XR_MAKE_VERSION(1,1,0),lowest,highest);
    return VK_MAKE_API_VERSION(0,XR_VERSION_MAJOR(selected),XR_VERSION_MINOR(selected),0);
}

// XR_KHR_vulkan_enable (unlike enable2) gives the application two space-
// separated lists. Keep storage alive through the corresponding vkCreate*.
class ExtensionList {
    std::vector<char> storage;
    std::vector<const char*> names;
public:
    ExtensionList() = default;
    ExtensionList(const ExtensionList&) = delete;
    ExtensionList& operator=(const ExtensionList&) = delete;

    template<class Query>
    bool read(Query query) {
        names.clear();
        uint32_t size{};
        if (XR_FAILED(query(0,&size,nullptr)) || size > 65536) return false;
        if (!size) return true;
        storage.assign(size,'\1');
        uint32_t written{};
        if (XR_FAILED(query(size,&written,storage.data())) || !written || written>size ||
            storage[written-1] || std::memchr(storage.data(),0,written-1)) return false;
        for (auto& c : storage) if (c==' ') c=0;
        for (size_t i=0; i+1<written;) {
            if (!storage[i]) { ++i; continue; }
            const char* name=storage.data()+i;
            const std::string_view token{name};
            if (token.size()>=VK_MAX_EXTENSION_NAME_SIZE || !token.starts_with("VK_")) return false;
            if (std::find(names.begin(),names.end(),token)==names.end()) names.push_back(name);
            i+=token.size()+1;
        }
        return true;
    }
    template<class Info>
    void apply(Info& info) const noexcept {
        info.enabledExtensionCount=static_cast<uint32_t>(names.size());
        info.ppEnabledExtensionNames=names.empty() ? nullptr : names.data();
    }
};

inline VkFormat color_format(std::span<const int64_t> formats) noexcept {
    for (const auto f : {VK_FORMAT_B8G8R8A8_SRGB, VK_FORMAT_B8G8R8A8_UNORM,
                         VK_FORMAT_R8G8B8A8_SRGB, VK_FORMAT_R8G8B8A8_UNORM}) {
        if (std::find(formats.begin(),formats.end(),int64_t(f))!=formats.end()) return f;
    }
    // All CPU staging and channel conversion paths require four 8-bit channels.
    return VK_FORMAT_UNDEFINED;
}

// Buffer-to-image copies preserve byte order. The blit must see the game's
// channel order but the runtime's transfer function on both sides.
constexpr VkFormat transfer_format(VkFormat game, VkFormat target) noexcept {
    const bool srgb=target==VK_FORMAT_B8G8R8A8_SRGB || target==VK_FORMAT_R8G8B8A8_SRGB;
    if(!srgb && target!=VK_FORMAT_B8G8R8A8_UNORM && target!=VK_FORMAT_R8G8B8A8_UNORM)
        return VK_FORMAT_UNDEFINED;
    switch(game) {
    case VK_FORMAT_B8G8R8A8_SRGB:
    case VK_FORMAT_B8G8R8A8_UNORM:
        return srgb ? VK_FORMAT_B8G8R8A8_SRGB : VK_FORMAT_B8G8R8A8_UNORM;
    case VK_FORMAT_R8G8B8A8_SRGB:
    case VK_FORMAT_R8G8B8A8_UNORM:
        return srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM;
    default: return VK_FORMAT_UNDEFINED;
    }
}

} // namespace detroitvr::xr_vk
