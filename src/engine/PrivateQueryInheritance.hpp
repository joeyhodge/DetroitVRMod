#pragma once

#include <vulkan/vulkan.h>

namespace detroitvr {
// The walking writer permits an inherited precise occlusion query. This is a
// permission carried by the secondary, not evidence that any query was active.
inline bool supported_query_inheritance(const VkCommandBufferInheritanceInfo& info) {
    return !info.pNext && !info.pipelineStatistics &&
        ((info.occlusionQueryEnable == VK_FALSE && !info.queryFlags) ||
         (info.occlusionQueryEnable == VK_TRUE && !(info.queryFlags & ~VK_QUERY_CONTROL_PRECISE_BIT)));
}
}
