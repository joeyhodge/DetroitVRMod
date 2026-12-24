#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

namespace detroitvr {

inline constexpr size_t kQuanticNativeBufferSnapshotSize = 0x1E0;

enum class QuanticUploadKind { Direct, Rotating, Transient };
enum class QuanticUploadResult { Resolved, InvalidSnapshot, Unsupported, WrongStorage, InvalidRange };

// Values decoded from a snapshot taken DURING the original Map/Unmap scope.
// Native object addresses, VkBuffer handles and CPU pointers are distinct.
// This is not a lifetime token or an authorization to modify a descriptor.
struct QuanticUploadSlice {
    QuanticUploadKind kind{};
    uint64_t resource{}, storage{}, owner{}, buffer{};
    uint64_t buffer_size{}, offset{}, capacity{}, written_size{};
    uint32_t ring_index{}, ring_stride{}, native_frame{};
    bool operator==(const QuanticUploadSlice&) const = default;
};

// For a transient resource, storage must be the object at resource+0x1D8;
// otherwise no second snapshot is accepted. The caller supplies the actual
// return from the original Map call and exact producer write extent. No engine
// function is invoked, pointer scanned, or game memory written by this helper.
QuanticUploadResult resolve_quantic_upload_slice(
    uint64_t image_base, uint64_t resource_address, std::span<const std::byte> resource,
    uint64_t storage_address, std::span<const std::byte> storage,
    uint64_t observed_mapped_pointer, uint64_t written_size,
    QuanticUploadSlice& output) noexcept;

// Compare a descriptor's effective interval, not just its buffer handle. Range
// must already be resolved from VK_WHOLE_SIZE by the Vulkan lifetime registry.
// A successful comparison still needs producer, generation and submit proof.
bool quantic_upload_matches_descriptor(const QuanticUploadSlice& upload,
    uint64_t buffer, uint64_t descriptor_offset, uint64_t dynamic_offset,
    uint64_t descriptor_range) noexcept;

// Original 3427B0 copies 384 bytes per record, widens the byte at +384 to
// uint32, then clears the final 12 bytes. This validates the observed producer
// output, not camera meaning, ownership, or a complete graphics dependency.
bool quantic_viewport_upload_matches(std::span<const std::byte> table,
    std::span<const std::byte> uploaded) noexcept;

} // namespace detroitvr
