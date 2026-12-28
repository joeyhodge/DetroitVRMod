#pragma once

#include "common/QuanticGraphicsLayout.hpp"
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace detroitvr {

// Native primary-display membership, not final-image or culling proof. The
// object called "camera" by our ownership journal is the engine's VIEWPORT;
// its CAMERA component is separate. GetCurrentCamera returns that component
// for whichever viewport the renderer most recently selected, not this owner.
struct NativeDisplayCamera {
    uint64_t display{}, frontend{}, layer_reference{}, layer{}, list_reference{}, list{};
    uint64_t viewport_reference{}, camera{}, frame_cameras{};
    uint32_t cpu_frame{};
    uint64_t component_reference{}, component{};
    bool operator==(const NativeDisplayCamera&) const = default;
    bool matches(uint64_t source_frontend,uint64_t source_camera,uint32_t source_frame) const {
        return display && layer_reference && layer && list_reference && list && viewport_reference && frame_cameras &&
            component_reference && component &&
            frontend && camera && frontend==source_frontend && camera==source_camera && cpu_frame==source_frame;
    }
};

// Read only. Never calls a native resource loader, chooses the first viewport,
// or uses equal matrices/texture dimensions as ownership. Pinned 14F7B0 owns
// display+13F8; 157740 selects its list; 2C7C80 collects list viewports into
// 2CB8E0's argument. More than one camera-bearing primary viewport is unsupported.
template<class Reader>
std::optional<NativeDisplayCamera> read_native_display_camera(
    uint64_t base, uint64_t frontend, uint64_t frame_cameras, Reader&& reader) {
    constexpr size_t limit=256;
    const auto read=[&](uint64_t object,uint64_t offset,auto& value) {
        return object && offset<=UINT64_MAX-object && sizeof(value)<=UINT64_MAX-(object+offset) &&
            reader(object+offset,&value,sizeof(value));
    };
    const auto cached=[&](uint64_t reference,uint64_t& object) {
        return read(reference,0x30,object) && object;
    };
    const auto resident=[&](uint64_t reference,uint64_t& object) {
        uint32_t flags{};
        // Both the list (2C7D42) and component (2CBBFC) use +30 only when bit 29
        // is set. A stale cached pointer is not proof of residency.
        return read(reference,0,flags) && (flags&0x20000000u) && cached(reference,object);
    };
    const auto array=[&](uint64_t owner,uint64_t offset,std::array<uint64_t,limit>& entries,uint32_t& count) {
        uint64_t data{};uint32_t packed{},capacity{};
        if(offset>UINT64_MAX-12 || !read(owner,offset,data) || !read(owner,offset+8,packed) ||
            !read(owner,offset+12,capacity)) return false;
        count=packed>>1;
        return count && count<=limit && count<=capacity && data &&
            uint64_t(count)*8<=UINT64_MAX-data && reader(data,entries.data(),size_t(count)*8);
    };
    NativeDisplayCamera found;found.frontend=frontend;found.frame_cameras=frame_cameras;
    uint64_t actual{};uint8_t primary{},active{};
    if(!base || !frontend || !frame_cameras || !read(base,stock_layout::rva(0x2a10158),found.display) ||
        !read(found.display,0x13f0,actual) || actual!=frontend ||
        !read(found.display,0x1638,found.cpu_frame) ||
        !read(found.display,0x13f8,found.layer_reference) || !cached(found.layer_reference,found.layer) ||
        !read(found.layer,0x6f,primary) || primary!=1 ||
        !read(found.layer,0x40,found.list_reference) || !resident(found.list_reference,found.list) ||
        !read(found.list,0x40,active) || active!=1) return {};
    std::array<uint64_t,limit> entries{};uint32_t count{};
    if(!array(frontend,0x20,entries,count)) return {};
    size_t memberships{};
    for(uint32_t i{};i<count;++i) memberships+=entries[i]==found.layer;
    if(memberships!=1 || !array(found.list,0x30,entries,count)) return {};
    for(uint32_t i{};i<count;++i) {
        uint64_t viewport{},vtable{};uint32_t flags{};
        // 14FBEF and 2C7DAA use direct cached layer/viewport references; they
        // do not share the conditional viewport-list resolver's flag test.
        if(!cached(entries[i],viewport) || !read(viewport,0x1a58,flags)) return {};
        if(!(flags&1) || (flags&0x20000)) continue; // Original enabled / skip-render predicates.
        uint64_t component_reference{},component{};
        if(!read(viewport,0,vtable) || base>UINT64_MAX-stock_layout::rva(0x1da6468) || vtable!=base+stock_layout::rva(0x1da6468) ||
            !read(viewport,0x1a80,component_reference)) return {};
        // Pinned 2CBBEC..2CBBF6 skips preparation and the render-packet path
        // for a literal null reference. Nonresident or unreadable is not null.
        if(!component_reference) continue;
        if(found.camera || !resident(component_reference,component)) return {};
        found.component_reference=component_reference;found.component=component;
        found.viewport_reference=entries[i];found.camera=viewport;
    }
    if(!found.camera || !array(frame_cameras,0,entries,count)) return {};
    memberships=0;
    for(uint32_t i{};i<count;++i) memberships+=entries[i]==found.camera;
    if(memberships!=1) return {};
    return found;
}

} // namespace detroitvr
