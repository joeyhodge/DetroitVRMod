#pragma once

#include <cstdint>

namespace detroitvr {

// Only dispatch here AFTER the complete indexed-matrix SPIR-V digest,
// pipeline stages and specialization state have been checked. These keys
// distinguish row formats in Steam frame 9501 and the walking shader export.
enum class StockReader {
    Unknown, Position, PreviousPosition, Normal, Tangent, PreviousTangent,
    BiasedPosition, BiasedPreviousPosition, BiasedNormal, BiasedTangent, BiasedPreviousTangent
};

constexpr StockReader stock_reader(uint64_t vs) {
    switch(vs) {
    case 0x0b5c31c28f149a47ull:
    case 0x982326b253067a95ull:
    case 0x994f8480adaa1e5cull:
    case 0xff42117318750931ull:
    case 0x5eae39f41eef58f7ull:
    case 0xe3c7461e8f5e604full:
    case 0x5d2063ff2a08da84ull: // VS 514: previous MVP, but the current position
    case 0x5f4c99fec7fde2eeull:
        return StockReader::Position;
    case 0xcb2bb66c6c424ff9ull:
    case 0xd086bee06fc7f953ull:
        return StockReader::PreviousPosition;
    case 0xa23b6528980e2e84ull:
    case 0x4c887e18b89589e4ull:
    case 0x3311258e04ddece5ull:
    case 0x40b1653cc600ac52ull:
    case 0x36f45d66b9e34ca6ull:
    case 0x7b4681d15c86ce8bull:
    case 0xf36530c02cdb3312ull:
    case 0x227f05f66319da7full:
    case 0xe86f28d2d114b315ull:
    case 0x52530f025bcb540bull:
        return StockReader::Normal;
    case 0x2df9d4eee8a6e0c4ull:
    case 0x15b990112caf86dcull:
    case 0x5bae5ca16bb3d150ull:
    case 0x4064e531181c1fcaull:
    case 0xcc460e025caef142ull:
    case 0x587af57bc0bd3719ull:
    case 0xee127cd690000c38ull:
    case 0x82a4cb8457727ba8ull:
    case 0x4d911d897fd7750full:
    case 0x3cda488e9854998cull:
    case 0xdafedf380603e9bdull:
    case 0x0d01766017f66830ull:
    case 0x7fb34a895589a72aull:
    case 0xaae2411e193f251bull:
    case 0xa25b522240254a01ull:
    case 0x0de35dcab1a424a2ull:
    case 0x25c2b2d6cd6e79e9ull:
    case 0x47d44119c7705d70ull:
    case 0x63e7f6b6758ca9d9ull:
    case 0x6513a65a61ffd905ull:
    case 0x6b1f6ac0dc367f9dull:
    case 0x85152dfb2c03268cull:
    case 0x89973fd490addf11ull:
    case 0xaa73e5c2072fbe80ull:
    case 0xe77edc649719c1f9ull:
    case 0xfcd318f1f38b5393ull:
    case 0x49eb44353d190935ull:
    case 0x8007029bf776a190ull:
    case 0xaa2368e170d7f2dfull:
    case 0x0380dc06910b1659ull:
    case 0x827ddd9a818672fcull:
    case 0x97398be5fddcaec7ull:
    case 0xe951d387d9f00ee5ull:
    case 0x2113fc21e1254371ull:
    case 0x19ccf258dcbf9401ull:
    case 0x1b76d720648743c7ull:
    case 0x04a59287d98a449bull:
    case 0x914415bec7f44742ull:
    case 0x4fe4320ef9e42890ull:
    case 0x313db1baeba2b50eull:
    case 0xc8e864ca5f334f42ull:
    case 0x54585b405f13bdf9ull:
    case 0x3bae3bac30e88d7eull:
    case 0x3cf60627ae2b6d31ull:
    case 0x6e563c98d81dcaffull:
    case 0x92d58e5f4017e962ull:
    case 0x1fe218d1619d06beull:
    case 0x7c29e288434091d5ull:
        return StockReader::Tangent;
    case 0xcfba1185f9858699ull:
    case 0x09267d47c0d4828bull:
    case 0x4e2795e0057ad9b1ull:
        return StockReader::PreviousTangent;
    // These B34 programs read precisely S_MATERIAL[0]._fDepthBias at +16.
    // Other material layouts use unrelated constants and stay excluded.
    case 0x42f6d74b02efc603ull:
    case 0x635d28fe90872995ull:
        return StockReader::BiasedPosition;
    case 0xb2b61652f27ddd1bull:
    case 0x3007d3bdff4f8475ull:
        return StockReader::BiasedPreviousPosition;
    case 0x36ef77d343880fb6ull:
    case 0x58af5dee34409b55ull:
    case 0xde4bf1552d3ed175ull:
        return StockReader::BiasedNormal;
    case 0x088829de9f3feaeeull:
    case 0x10ed2ce263685941ull:
    case 0x727af7186cb90fc1ull:
    case 0xa08044af912c0f5cull:
    case 0x7d333a9c4ee94945ull:
    case 0x922c3d4564a9a4b0ull:
    case 0x7b403cfb70ce96adull:
    case 0xebc7a1b3c35244baull:
        return StockReader::BiasedTangent;
    case 0x6216a14898ea6d48ull:
        return StockReader::BiasedPreviousTangent;
    default:
        return StockReader::Unknown;
    }
}

constexpr uint32_t stock_normal_words(StockReader reader) {
    if(reader==StockReader::Tangent || reader==StockReader::PreviousTangent ||
       reader==StockReader::BiasedTangent || reader==StockReader::BiasedPreviousTangent) return 2;
    return reader==StockReader::Normal || reader==StockReader::BiasedNormal ? 1u : 0u;
}

constexpr bool stock_previous_position(StockReader reader) {
    return reader==StockReader::PreviousPosition || reader==StockReader::PreviousTangent ||
        reader==StockReader::BiasedPreviousPosition || reader==StockReader::BiasedPreviousTangent;
}

constexpr bool stock_depth_bias(StockReader reader) {
    return reader==StockReader::BiasedPosition || reader==StockReader::BiasedPreviousPosition ||
        reader==StockReader::BiasedNormal || reader==StockReader::BiasedTangent ||
        reader==StockReader::BiasedPreviousTangent;
}

} // namespace detroitvr
