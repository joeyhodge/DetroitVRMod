#pragma once

#include <cstdint>

namespace detroitvr {

// Called only after the full direct pass digest, specialization
// and render-stage checks. B39 is world space, not object-local float3.
enum class ClothStream { None, Current, CurrentAndPrevious, Compact, CompactAndPrevious };

constexpr bool cloth_previous(ClothStream stream) {
    return stream==ClothStream::CurrentAndPrevious || stream==ClothStream::CompactAndPrevious;
}

constexpr uint32_t cloth_stride(ClothStream stream) {
    if(stream==ClothStream::None) return 0;
    return (stream==ClothStream::Compact || stream==ClothStream::CompactAndPrevious) ? 24u : 48u;
}

constexpr ClothStream stock_cloth(uint64_t vs) {
    switch(vs) {
    case 0xe59658bdcae0775dull:
    case 0xaae635836e6c1168ull:
    case 0x24c3471f8aaccd93ull:
    case 0x104938b87aa65b47ull:
    case 0xefabd3324620a0e1ull:
    case 0xea5de3f50a2852d9ull:
    case 0x8dc946dc0ed0f286ull:
    case 0xf1d70d6ff6657ca1ull:
    case 0xfddd6d19463dba79ull:
        return ClothStream::Current;
    case 0xb219724f1aef89cbull:
        return ClothStream::Compact;
    case 0xb971f475e149e2baull:
        return ClothStream::CompactAndPrevious;
    case 0x46fc5a5a2ed69b71ull:
    case 0x0f8d105305c06276ull:
    case 0x9e786bb61138199cull:
        return ClothStream::CurrentAndPrevious;
    default:
        return ClothStream::None;
    }
}

} // namespace detroitvr
