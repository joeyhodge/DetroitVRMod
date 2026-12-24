#pragma once

#include <vulkan/vulkan.h>

#include <array>
#include <cstddef>
#include <cstring>
#include <span>

namespace detroitvr {

// Only for the pinned display VS, which copies location 0 to gl_Position.
// Missing RGB32.w is 1. This is clip coverage, not upstream scene provenance.
struct PrivateDisplayVertexLayout {
    bool valid{};
    uint32_t binding{};
    static constexpr size_t bytes = 96;

    static PrivateDisplayVertexLayout from(const VkPipelineVertexInputStateCreateInfo* info) noexcept {
        if (!info || info->sType != VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO ||
            info->pNext || info->flags || info->vertexBindingDescriptionCount != 1 ||
            info->vertexAttributeDescriptionCount != 2 || !info->pVertexBindingDescriptions ||
            !info->pVertexAttributeDescriptions) return {};
        const auto& b = info->pVertexBindingDescriptions[0];
        if (b.binding >= 32 || b.stride != 24 || b.inputRate != VK_VERTEX_INPUT_RATE_VERTEX) return {};
        bool position{}, texcoord{};
        for (uint32_t n{}; n < 2; ++n) {
            const auto& a = info->pVertexAttributeDescriptions[n];
            if (a.binding != b.binding || a.format != VK_FORMAT_R32G32B32_SFLOAT) return {};
            if (a.location == 0 && a.offset == 0 && !position) position = true;
            else if (a.location == 8 && a.offset == 12 && !texcoord) texcoord = true;
            else return {};
        }
        return {position && texcoord, b.binding};
    }

    static bool covers_clip(std::span<const std::byte> data) noexcept {
        if (data.size() != bytes) return false;
        constexpr std::array<std::array<float,2>,4> corners{{{-1,-1},{1,-1},{1,1},{-1,1}}};
        std::array<unsigned,4> order{};
        for (size_t n{}; n < 4; ++n) {
            std::array<float,3> p{};
            std::memcpy(p.data(), data.data()+n*24, sizeof(p));
            if (p[2] != 0) return false;
            bool found{};
            for (unsigned c{}; c < 4; ++c) if (p[0] == corners[c][0] && p[1] == corners[c][1]) {
                order[n] = c; found = true; break;
            }
            if (!found) return false;
        }
        const auto step = (order[1]+4-order[0])%4;
        if (step != 1 && step != 3) return false;
        for (unsigned n=1; n<4; ++n) if (order[n] != (order[0]+step*n)%4) return false;
        return true;
    }
};

} // namespace detroitvr
