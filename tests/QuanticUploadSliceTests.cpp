#include "common/QuanticUploadSlice.hpp"

#include <array>
#include <cstdlib>
#include <cstring>
#include <iostream>

using namespace detroitvr;
namespace {
using Bytes = std::array<std::byte, kQuanticNativeBufferSnapshotSize>;
constexpr uint64_t base = 0x140000000, object = 0x40000000, owner = 0x50000000;
template <class T> void put(Bytes& b, size_t at, T value) { std::memcpy(b.data() + at, &value, sizeof(value)); }
void require(bool value, const char* message) { if (!value) { std::cerr << message << '\n'; std::exit(1); } }
Bytes make(uint32_t flags, uint32_t capacity, uint64_t size) {
    Bytes b{};
    put(b, 0, base + 0x1DFDBA0); put(b, 0x38, flags); put(b, 0xE0, owner);
    put(b, 0xF4, capacity); put(b, 0xF8, capacity); put(b, 0x100, uint64_t{0xABCDEF});
    put(b, 0x138, uint32_t{12}); put(b, 0x150, size); put(b, 0x179, uint8_t{1});
    return b;
}
}
int main() {
    QuanticUploadSlice out{};
    auto view = make(4, 18800, 56400);
    for (uint32_t ring = 0; ring < 3; ++ring) {
        put(view, 0x114, ring);
        require(resolve_quantic_upload_slice(base, object, view, 0, {}, 0x90000000, 17600, out) ==
            QuanticUploadResult::Resolved, "viewport rotating slice");
        require(out.offset == ring * 18800 && out.capacity == 18800 && out.written_size == 17600,
            "active count is not capacity or physical allocation size");
        require(quantic_upload_matches_descriptor(out, out.buffer, 0, out.offset, 18800), "effective dynamic slice");
        require(!quantic_upload_matches_descriptor(out, out.buffer, 0, 0, 56400), "reject whole backing buffer");
        require(!quantic_upload_matches_descriptor(out, out.buffer, out.offset, 0, 17600), "reject shortened descriptor");
    }
    const auto saved = out;
    put(view, 0x114, uint32_t{3});
    require(resolve_quantic_upload_slice(base, object, view, 0, {}, 1, 17600, out) ==
        QuanticUploadResult::InvalidRange && out.offset == saved.offset, "invalid ring is atomic");
    put(view, 0x38, uint32_t{8}); put(view, 0x150, uint64_t{75200});
    require(resolve_quantic_upload_slice(base, object, view, 0, {}, 1, 17600, out) ==
        QuanticUploadResult::Resolved && out.offset == 56400, "four-slot native rotation");
    put(view, 0x38, uint32_t{12});
    require(resolve_quantic_upload_slice(base, object, view, 0, {}, 1, 17600, out) ==
        QuanticUploadResult::InvalidRange, "native bit4 priority, not independent rings");
    auto pass = make(0x10, 4096, 0); // No VkBuffer required on the transient resource.
    auto storage = make(0, 0x2000000, 0x2000000);
    put(pass, 0x100, uint64_t{}); put(pass, 0x1D8, object + 0x1000);
    put(pass, 0x1C8, uint64_t{0x90003000}); put(pass, 0x1D0, uint32_t{12688064});
    put(pass, 0x1D4, uint32_t{4352});
    require(resolve_quantic_upload_slice(base, object, pass, object + 0x1000, storage, 0x90003000, 4096, out) ==
        QuanticUploadResult::Resolved, "transient backing resource");
    require(out.storage != out.resource && out.buffer == 0xABCDEF && out.offset == 12688064,
        "native handle is not VkBuffer; transient is not offset zero");
    require(quantic_upload_matches_descriptor(out, out.buffer, 12688064, 0, 4096), "transient descriptor");
    require(!quantic_upload_matches_descriptor(out, out.buffer, 12688064, 0, 4352), "padding is not descriptor range");
    require(!quantic_upload_matches_descriptor(out, out.buffer, UINT64_MAX - 1, 4, 4096), "overflow");
    require(resolve_quantic_upload_slice(base, object, pass, object + 0x2000, storage, 0x90003000, 4096, out) ==
        QuanticUploadResult::WrongStorage, "wrong backing identity");
    require(resolve_quantic_upload_slice(base, object, pass, object + 0x1000, storage, 0x90003001, 4096, out) ==
        QuanticUploadResult::InvalidSnapshot, "Map pointer changed");
    put(storage, 0xE0, owner + 1);
    require(resolve_quantic_upload_slice(base, object, pass, object + 0x1000, storage, 0x90003000, 4096, out) ==
        QuanticUploadResult::WrongStorage, "cross-device storage");
    put(pass, 0x38, uint32_t{2});
    require(resolve_quantic_upload_slice(base, object, pass, 0, {}, 1, 4096, out) ==
        QuanticUploadResult::Unsupported, "deferred upload is a different route");
    put(pass, 0x38, uint32_t{0x10}); put(pass, 0x179, uint8_t{});
    require(resolve_quantic_upload_slice(base, object, pass, 0, {}, 1, 4096, out) ==
        QuanticUploadResult::InvalidSnapshot, "after Unmap is too late");
    require(resolve_quantic_upload_slice(base, object, std::span{view}.first(0x100), 0, {}, 1, 1, out) ==
        QuanticUploadResult::InvalidSnapshot, "truncated snapshot");
    std::array<std::byte, 800> table{}, uploaded{};
    for (size_t i = 0; i < table.size(); ++i) table[i] = std::byte(i % 256);
    for (size_t at = 0; at < table.size(); at += 400) {
        std::memcpy(uploaded.data() + at, table.data() + at, 384);
        uploaded[at + 384] = table[at + 384];
    }
    require(quantic_viewport_upload_matches(table, uploaded), "original table-to-upload packing");
    require(!quantic_viewport_upload_matches(table, table), "tail is not an unchanged 400-byte memcpy");
    for (const size_t at : {size_t{0}, size_t{383}, size_t{384}, size_t{388}, size_t{395}, size_t{799}}) {
        uploaded[at] ^= std::byte{1};
        require(!quantic_viewport_upload_matches(table, uploaded), "matrix, widened flag or tail corruption");
        uploaded[at] ^= std::byte{1};
    }
    require(!quantic_viewport_upload_matches({}, {}) &&
        !quantic_viewport_upload_matches(std::span{table}.first(799), std::span{uploaded}.first(799)),
        "empty or partial viewport records are not proof");
    std::cout << "Native upload slice tests passed (no live ownership or stereo claim).\n";
}
