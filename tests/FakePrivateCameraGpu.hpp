#pragma once

#include "engine/PrivateCameraGpuBatch.hpp"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <map>
#include <string>
#include <vector>

using namespace detroitvr;
namespace camera_gpu_test {
void require(bool ok, const char* why) {
    if (!ok) { std::cerr << "FAILED: " << why << '\n'; std::exit(1); }
}
template<class T> T handle(uintptr_t n) { return reinterpret_cast<T>(n); }
struct Fake {
    uintptr_t next{100};
    std::map<VkBuffer, VkDeviceSize> buffers;
    std::map<VkDeviceMemory, std::vector<std::byte>> memories;
    std::map<VkFence, VkResult> fences;
    std::map<VkDescriptorSet, std::map<std::pair<uint32_t, uint32_t>, VkDescriptorBufferInfo>> descriptors;
    std::map<VkBuffer, VkBufferUsageFlags> usages;
    std::map<VkBuffer, VkDeviceMemory> buffer_memory;
    std::vector<std::string> operations;
    VkResult flush_result{VK_SUCCESS};
    uint32_t submit_calls{}, fail_submit{};
    VkFence game_fence{};
    VkDescriptorPoolCreateFlags pool_flags{};
} fake;

VKAPI_ATTR VkResult VKAPI_CALL create_buffer(VkDevice, const VkBufferCreateInfo* info,
    const VkAllocationCallbacks*, VkBuffer* result) {
    *result = handle<VkBuffer>(++fake.next); fake.buffers[*result] = info->size;
    fake.usages[*result] = info->usage; return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL destroy_buffer(VkDevice, VkBuffer buffer, const VkAllocationCallbacks*) {
    fake.buffers.erase(buffer);fake.buffer_memory.erase(buffer);
}
VKAPI_ATTR void VKAPI_CALL requirements(VkDevice, VkBuffer buffer, VkMemoryRequirements* req) {
    *req = {fake.buffers.at(buffer) + 64, 64, 1};
}
VKAPI_ATTR VkResult VKAPI_CALL allocate(VkDevice, const VkMemoryAllocateInfo* info,
    const VkAllocationCallbacks*, VkDeviceMemory* result) {
    *result = handle<VkDeviceMemory>(++fake.next); fake.memories[*result].resize(info->allocationSize); return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL free_memory(VkDevice, VkDeviceMemory memory, const VkAllocationCallbacks*) { fake.memories.erase(memory); }
VKAPI_ATTR VkResult VKAPI_CALL bind_memory(VkDevice, VkBuffer buffer, VkDeviceMemory memory, VkDeviceSize offset) {
    require(offset == 0, "private buffer offset zero");fake.buffer_memory[buffer]=memory;return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL map_memory(VkDevice, VkDeviceMemory memory, VkDeviceSize offset,
    VkDeviceSize size, VkMemoryMapFlags, void** out) {
    require(offset == 0 && size == VK_WHOLE_SIZE, "whole allocation mapped");
    *out = fake.memories.at(memory).data(); return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL unmap(VkDevice, VkDeviceMemory) { fake.operations.push_back("unmap"); }
VKAPI_ATTR VkResult VKAPI_CALL flush(VkDevice, uint32_t count, const VkMappedMemoryRange* ranges) {
    require(count == 1 && ranges[0].offset == 0 && ranges[0].size == VK_WHOLE_SIZE, "noncoherent whole-atom flush");
    fake.operations.push_back("flush"); return fake.flush_result;
}
VKAPI_ATTR VkResult VKAPI_CALL create_pool(VkDevice, const VkDescriptorPoolCreateInfo* info,
    const VkAllocationCallbacks*, VkDescriptorPool* out) {
    fake.pool_flags = info->flags; *out = handle<VkDescriptorPool>(++fake.next); return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL destroy_pool(VkDevice, VkDescriptorPool, const VkAllocationCallbacks*) { fake.operations.push_back("destroy-pool"); }
VKAPI_ATTR VkResult VKAPI_CALL allocate_sets(VkDevice, const VkDescriptorSetAllocateInfo*, VkDescriptorSet* out) {
    *out = handle<VkDescriptorSet>(++fake.next); return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL update_sets(VkDevice, uint32_t writes, const VkWriteDescriptorSet* write,
    uint32_t copies, const VkCopyDescriptorSet* copy) {
    require(!(writes && copies), "copy originals and redirect in distinct calls");
    if (copies) {
        fake.operations.push_back("copy");
        require(copy[0].srcSet != copy[0].dstSet, "original set never rewritten");
        for (uint32_t c{}; c < copies; ++c) for (uint32_t e{}; e < copy[c].descriptorCount; ++e) {
            const auto src = fake.descriptors.find(copy[c].srcSet);
            if (src == fake.descriptors.end()) continue;
            const auto value = src->second.find({copy[c].srcBinding, copy[c].srcArrayElement + e});
            if (value != src->second.end())
                fake.descriptors[copy[c].dstSet][{copy[c].dstBinding, copy[c].dstArrayElement + e}] = value->second;
        }
    }
    if (writes) {
        require(!fake.operations.empty() && fake.operations.back() == "copy", "copy precedes redirect");
        require(write[0].pBufferInfo->offset == 0, "camera descriptor rebased");
        fake.operations.push_back("redirect");
        for (uint32_t w{}; w < writes; ++w) for (uint32_t e{}; e < write[w].descriptorCount; ++e)
            fake.descriptors[write[w].dstSet][{write[w].dstBinding, write[w].dstArrayElement + e}] = write[w].pBufferInfo[e];
    }
}
VKAPI_ATTR VkResult VKAPI_CALL create_fence(VkDevice, const VkFenceCreateInfo*,
    const VkAllocationCallbacks*, VkFence* out) {
    *out = handle<VkFence>(++fake.next); fake.fences[*out] = VK_NOT_READY; return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL destroy_fence(VkDevice, VkFence fence, const VkAllocationCallbacks*) {
    require(fake.fences.at(fence) == VK_SUCCESS, "never destroy a pending completion fence");
    fake.fences.erase(fence);
}
VKAPI_ATTR VkResult VKAPI_CALL fence_status(VkDevice, VkFence fence) { return fake.fences.at(fence); }
VKAPI_ATTR VkResult VKAPI_CALL submit(VkQueue, uint32_t count, const VkSubmitInfo*, VkFence fence) {
    ++fake.submit_calls;
    if (fake.fail_submit == fake.submit_calls) return VK_ERROR_DEVICE_LOST;
    if (count != 0 && fake.game_fence) require(fence == fake.game_fence, "application fence preserved");
    return VK_SUCCESS;
}
PrivateCameraGpuDispatch dispatch(bool coherent) {
    PrivateCameraGpuDispatch d{};
    d.device = handle<VkDevice>(1);
    d.memory_properties.memoryTypeCount = 1;
    d.memory_properties.memoryTypes[0].propertyFlags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
        (coherent ? VK_MEMORY_PROPERTY_HOST_COHERENT_BIT : 0);
    d.create_buffer = create_buffer; d.destroy_buffer = destroy_buffer; d.buffer_requirements = requirements;
    d.allocate_memory = allocate; d.free_memory = free_memory; d.bind_memory = bind_memory;
    d.map_memory = map_memory; d.unmap_memory = unmap; d.flush_memory = flush;
    d.create_pool = create_pool; d.destroy_pool = destroy_pool; d.allocate_sets = allocate_sets; d.update_sets = update_sets;
    d.create_fence = create_fence; d.destroy_fence = destroy_fence; d.fence_status = fence_status; d.queue_submit = submit;
    return d;
}
const std::array<VkDescriptorSetLayoutBinding, 3> layout{{
    {53, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 2, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
    {2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
    {70, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
}};
const std::array<CameraDescriptorElements, 3> elements{{{2, 0, 1}, {53, 0, 2}, {70, 0, 1}}};
const std::array<uint32_t, 3> offsets{256, 512, 768};
const std::array<std::byte, 1728> bytes{};
VkResult clone(PrivateCameraGpuBatch& batch, PrivateCameraDescriptor& out) {
    return batch.clone(handle<VkDescriptorSet>(3), handle<VkDescriptorSetLayout>(4), layout,
        elements, 53, 1, offsets, bytes, 0, out);
}
void signal_all() { for (auto& [fence, result] : fake.fences) result = VK_SUCCESS; }
}
