#pragma once

#include "QuanticCameraBlocks.hpp"

namespace detroitvr::stereo {

inline constexpr std::size_t kQuanticCameraPacketSize = 0x7B0;

enum class QuanticPacketProjection { Unjittered, Jittered };
enum class QuanticPacketResult { Matched, InvalidExtent, Dirty, Unsupported, Inconsistent, WrongOutput };

// The frontend writes these inputs before lazily rebuilding the cached VP and
// inverse matrices. Native upload/ring frame numbers are a DIFFERENT clock.
// Keep the packet's CPU frame; never select an eye from native-frame parity.
struct QuanticPacketSource {
    uint32_t cpu_frame{};
    AuthoredCamera current{};
    AuthoredCamera previous{};
};

// Exact six source matrices copied by native155F10, in current P/jittered P,
// previous P/jittered P, current V, previous V order. Usable before that packet
// exists, without manufacturing a packet/cache or inferring native ownership.
QuanticPacketResult decode_quantic_renderer_sources(const std::array<Matrix4,6>& sources,
    uint32_t cpu_frame, QuanticPacketSource& output) noexcept;

// Validates named, authored inputs even when the derived cache is dirty. Does
// not change the packet or relax decode_quantic_camera_packet's output checks.
// Matching inputs alone is not provenance: callers must also track the exact
// frontend, copy/append lineage, recording and resource lifetime.
QuanticPacketResult decode_quantic_packet_source(
    std::span<const std::byte> packet, QuanticPacketSource& output) noexcept;
bool same_quantic_packet_source(const QuanticPacketSource& a,
    const QuanticPacketSource& b) noexcept;

// The opcode-5 CPU packet is NOT an S_PASS or a shader-597 viewport record.
// This decoder checks first-eye math only. Neither a numeric match nor these
// value-only functions establish main-camera, frame, descriptor or GPU ownership.
QuanticPacketResult decode_quantic_camera_packet(
    std::span<const std::byte> packet, AuthoredCamera& output) noexcept;

// The branch is supplied from the actual producer flags, not guessed from a
// matrix equality (zero jitter makes the two branches indistinguishable).
QuanticPacketResult match_quantic_packet_pass(
    std::span<const std::byte> packet, std::span<const std::byte> pass,
    QuanticPacketProjection projection) noexcept;

// One explicit record, selected by its CPU append provenance. Does not scan a
// table for similar matrices, and cannot authorize a shader/descriptor rewrite.
QuanticPacketResult match_quantic_packet_viewport(
    std::span<const std::byte> packet, std::span<const std::byte> viewport,
    QuanticPacketProjection projection) noexcept;

} // namespace detroitvr::stereo
