#pragma once

#include "StereoCameraMath.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <span>

namespace detroitvr {

using PrivateSsrRayConstants = std::array<std::byte, 1008>;

// Shader 696, set 0 binding 52. The native shader still indexes lane zero;
// the caller selects the applied eye, and must also supply zero motion at B10.
// This is a value transform only, not proof of which eye produced B0/B2.
inline bool prepare_private_ssr_ray_reset(std::span<const std::byte> native,
    const stereo::Matrix4& authored, const stereo::Matrix4& applied,
    PrivateSsrRayConstants& output) noexcept {
    if (native.size() != output.size()) return false;
    using stereo::Matrix4;
    const auto read = [&]<typename T>(size_t offset) {
        T value{};
        std::memcpy(&value, native.data() + offset, sizeof(value));
        return value;
    };
    const auto get_u32 = [&](size_t offset) { return read.template operator()<uint32_t>(offset); };
    const auto pair = [&](size_t offset) { return read.template operator()<std::array<uint32_t,2>>(offset); };
    if (get_u32(984) != 0 || get_u32(928) != 1 || get_u32(856) != 1 || get_u32(972) != 0 ||
        pair(808) != std::array{0u,0u} || pair(816) != std::array{1920u,1080u} ||
        pair(832) != std::array{960u,540u} || pair(872) != std::array{960u,540u}) return false;

    const auto p = read.template operator()<Matrix4>(0);
    const auto inv = read.template operator()<Matrix4>(256);
    const auto lateral = [](size_t i) { return i == 0 || i == 5 || i == 8 || i == 9; };
    const auto perspective = [&](const Matrix4& m) {
        for (size_t i = 0; i < m.size(); ++i) {
            if (!std::isfinite(m[i])) return false;
            if (!lateral(i) && i != 10 && i != 11 && i != 14 && m[i] != 0.f) return false;
        }
        return m[0] > 0.0001f && m[5] > 0.0001f && m[10] >= 0.f &&
            m[11] == -1.f && m[14] > 0.0001f;
    };
    if (!perspective(p) || !perspective(authored) || !perspective(applied)) return false;
    // Compare the native block with the owner's camera, not with whichever
    // matrix was found first. Don't tolerate a change of depth convention.
    const auto close = [](float a, float b) {
        return std::isfinite(a) && std::isfinite(b) &&
            std::abs(a - b) <= 2e-6f * std::max({1.f, std::abs(a), std::abs(b)});
    };
    for (size_t i = 0; i < p.size(); ++i) {
        if (!close(p[i], authored[i])) return false;
        if (!lateral(i) && authored[i] != applied[i]) return false;
    }
    // Column-major inverse of the observed off-axis reversed-Z perspective.
    const auto inverse = [](const Matrix4& m) {
        return Matrix4{1.f/m[0],0,0,0, 0,1.f/m[5],0,0,
            0,0,0,1.f/m[14], m[8]/m[0],m[9]/m[5],-1,m[10]/m[14]};
    };
    const auto expected = inverse(p);
    const auto applied_inv = inverse(applied);
    for (size_t i = 0; i < p.size(); ++i)
        if (!close(inv[i], expected[i]) || !std::isfinite(applied_inv[i])) return false;

    PrivateSsrRayConstants next{};
    std::ranges::copy(native, next.begin());
    const auto write = [&](size_t offset, const Matrix4& m) {
        std::memcpy(next.data() + offset, m.data(), sizeof(m));
    };
    write(0, applied);
    write(128, applied);
    write(256, applied_inv);
    write(384, applied_inv);
    write(512, Matrix4{1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1});
    write(640, applied);
    // Motion stays enabled: the native shader gates B17 writes on this flag.
    output = next;
    return true;
}

} // namespace detroitvr
