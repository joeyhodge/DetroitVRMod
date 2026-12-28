#include "common/QuanticGraphicsLayout.hpp"
#include "QuanticUploadSlice.hpp"

#include <cstring>
#include <limits>

namespace detroitvr {
namespace {
template <class T> T get(std::span<const std::byte> bytes, size_t offset) noexcept {
    T value{};
    std::memcpy(&value, bytes.data() + offset, sizeof(value));
    return value;
}
bool interval(uint64_t offset, uint64_t size, uint64_t extent) noexcept {
    return size != 0 && offset <= extent && size <= extent - offset;
}
bool header(std::span<const std::byte> bytes, uint64_t base) noexcept {
    return bytes.size() == kQuanticNativeBufferSnapshotSize && base != 0 &&
        base <= UINT64_MAX - stock_layout::rva(0x1dfdba0) && get<uint64_t>(bytes, 0) == base + stock_layout::rva(0x1dfdba0);
}
bool vk_buffer(std::span<const std::byte> bytes) noexcept {
    // VkBufferCreateInfo embedded at +0x138 in this exact x64 executable.
    return get<uint32_t>(bytes, 0x138) == 12 && get<uint64_t>(bytes, 0x140) == 0 &&
        get<uint64_t>(bytes, 0x100) != 0 && get<uint64_t>(bytes, 0x150) != 0;
}
}

QuanticUploadResult resolve_quantic_upload_slice(uint64_t image_base,
    uint64_t resource_address, std::span<const std::byte> resource,
    uint64_t storage_address, std::span<const std::byte> storage,
    uint64_t observed_mapped_pointer, uint64_t written_size, QuanticUploadSlice& output) noexcept {
    if (!resource_address || !observed_mapped_pointer || !header(resource, image_base) ||
        get<uint8_t>(resource, 0x179) != 1 || !get<uint64_t>(resource, 0xE0))
        return QuanticUploadResult::InvalidSnapshot;
    const auto flags = get<uint32_t>(resource, 0x38);
    // Map's deferred upload branch has a different ownership contract. Never
    // mistake its temporary CPU staging pointer for the shader-visible buffer.
    if ((flags & 0x1C) == 0 && (flags & 0x42) == 2)
        return QuanticUploadResult::Unsupported;
    QuanticUploadSlice result{};
    result.resource = resource_address;
    result.owner = get<uint64_t>(resource, 0xE0);
    result.capacity = get<uint32_t>(resource, 0xF4);
    result.written_size = written_size;
    result.native_frame = get<uint32_t>(resource, 0x118);
    if (!interval(0, written_size, result.capacity)) return QuanticUploadResult::InvalidRange;
    if (flags & 0x10) {
        result.kind = QuanticUploadKind::Transient;
        if (!storage_address || storage_address == resource_address ||
            storage_address != get<uint64_t>(resource, 0x1D8) || !header(storage, image_base) ||
            get<uint64_t>(storage, 0xE0) != result.owner || !vk_buffer(storage))
            return QuanticUploadResult::WrongStorage;
        if (observed_mapped_pointer != get<uint64_t>(resource, 0x1C8))
            return QuanticUploadResult::InvalidSnapshot;
        result.storage = storage_address;
        result.buffer = get<uint64_t>(storage, 0x100);
        result.buffer_size = get<uint64_t>(storage, 0x150);
        result.offset = get<uint32_t>(resource, 0x1D0);
        if (get<uint32_t>(resource, 0x1D4) < result.capacity ||
            !interval(result.offset, get<uint32_t>(resource, 0x1D4), result.buffer_size))
            return QuanticUploadResult::InvalidRange;
    } else {
        if (storage_address || !storage.empty()) return QuanticUploadResult::WrongStorage;
        if (!vk_buffer(resource)) return QuanticUploadResult::InvalidSnapshot;
        result.storage = resource_address;
        result.buffer = get<uint64_t>(resource, 0x100);
        result.buffer_size = get<uint64_t>(resource, 0x150);
        result.ring_index = get<uint32_t>(resource, 0x114);
        result.ring_stride = get<uint32_t>(resource, 0xF8);
        if (flags & 0xC) {
            result.kind = QuanticUploadKind::Rotating;
            const uint32_t count = (flags & 4) ? 3 : 4; // Native Map branch priority.
            if (result.ring_index >= count || result.ring_stride < result.capacity)
                return QuanticUploadResult::InvalidRange;
        } else {
            result.kind = QuanticUploadKind::Direct;
            if (result.ring_index != 0) return QuanticUploadResult::Unsupported;
        }
        result.offset = uint64_t{result.ring_index} * result.ring_stride;
    }
    if (!interval(result.offset, result.capacity, result.buffer_size))
        return QuanticUploadResult::InvalidRange;
    output = result;
    return QuanticUploadResult::Resolved;
}

bool quantic_upload_matches_descriptor(const QuanticUploadSlice& upload, uint64_t buffer,
    uint64_t descriptor_offset, uint64_t dynamic_offset, uint64_t descriptor_range) noexcept {
    if (!upload.buffer || buffer != upload.buffer || descriptor_offset > UINT64_MAX - dynamic_offset)
        return false;
    const auto offset = descriptor_offset + dynamic_offset;
    return upload.written_size && upload.written_size <= upload.capacity &&
        offset == upload.offset && descriptor_range == upload.capacity &&
        interval(offset, descriptor_range, upload.buffer_size);
}

bool quantic_viewport_upload_matches(std::span<const std::byte> table,
    std::span<const std::byte> uploaded) noexcept {
    if (table.empty() || table.size() != uploaded.size() || table.size() % 400 || table.size() > 400 * 512)
        return false;
    for (size_t at = 0; at < table.size(); at += 400) {
        if (std::memcmp(table.data() + at, uploaded.data() + at, 384) != 0 ||
            get<uint32_t>(uploaded, at + 384) != get<uint8_t>(table, at + 384) ||
            get<uint64_t>(uploaded, at + 388) != 0 || get<uint32_t>(uploaded, at + 396) != 0)
            return false;
    }
    return true;
}

} // namespace detroitvr
