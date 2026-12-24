#include "layer/FlatSkinningReadback.hpp"

#include <Windows.h>

#include <fstream>

namespace detroitvr {
void FlatSkinningReadback::initialize(VkDevice device, PFN_vkGetDeviceProcAddr get,
    const VkPhysicalDeviceMemoryProperties& memory,const VkDeviceCreateInfo& create,PrivateCameraResources& resources) noexcept try {
    wchar_t flag[2]{},path[4096]{};
    if(!device || !get || GetEnvironmentVariableW(L"DETROITVR_TRACE_SKINNING_GPU",flag,2)!=1 || flag[0]!=L'1') return;
    const auto n=GetEnvironmentVariableW(L"DETROITVR_SCENE_ZONE_TRACE",path,DWORD(std::size(path)));
    if(!n || n>=std::size(path)) return;
    // Ordinary, single-device queues only. Never put an unprotected
    // allocation in a protected command buffer or one with a device mask.
    for(uint32_t i{};i<create.queueCreateInfoCount;++i)
        if(create.pQueueCreateInfos[i].flags) return;
    const auto* node=static_cast<const VkBaseInStructure*>(create.pNext);
    for(unsigned i{};node && i<128;++i,node=node->pNext) {
        if(node->sType==VK_STRUCTURE_TYPE_DEVICE_GROUP_DEVICE_CREATE_INFO &&
            reinterpret_cast<const VkDeviceGroupDeviceCreateInfo*>(node)->physicalDeviceCount>1) return;
        if(node->sType==VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROTECTED_MEMORY_FEATURES &&
            reinterpret_cast<const VkPhysicalDeviceProtectedMemoryFeatures*>(node)->protectedMemory) return;
        if(node->sType==VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES &&
            reinterpret_cast<const VkPhysicalDeviceVulkan11Features*>(node)->protectedMemory) return;
    }
    if(node) return;
#define LOAD(var,name) var=reinterpret_cast<PFN_##name>(get(device,#name));if(!var) return
    LOAD(m_api.create_buffer,vkCreateBuffer);LOAD(m_api.destroy_buffer,vkDestroyBuffer);
    LOAD(m_api.buffer_requirements,vkGetBufferMemoryRequirements);
    LOAD(m_api.allocate_memory,vkAllocateMemory);LOAD(m_api.free_memory,vkFreeMemory);
    LOAD(m_api.bind_memory,vkBindBufferMemory);LOAD(m_api.map_memory,vkMapMemory);LOAD(m_api.unmap_memory,vkUnmapMemory);
    LOAD(m_api.create_fence,vkCreateFence);LOAD(m_api.destroy_fence,vkDestroyFence);LOAD(m_api.fence_status,vkGetFenceStatus);
    LOAD(m_api.update_sets,vkUpdateDescriptorSets);
    LOAD(m_api.queue_submit,vkQueueSubmit);LOAD(m_barrier,vkCmdPipelineBarrier);LOAD(m_copy,vkCmdCopyBuffer);
    LOAD(m_device_idle,vkDeviceWaitIdle);
#undef LOAD
    const auto dir=std::filesystem::path(path).parent_path();
    m_arm=dir/L"skinning-readback.arm";m_output=dir/L"skinning-readback.jsonl";
    m_device=device;m_memory=memory;m_next_check={};m_next_copy={};m_used=0;m_armed=false;
    const bool only=GetEnvironmentVariableW(L"DETROITVR_TRACE_SKINNING_ONLY",flag,2)==1 && flag[0]==L'1' &&
        !flat_recorder::enabled.load(std::memory_order_relaxed);
    resources.enable_skinning_probe(only);
    m_resources=&resources;
    if(only) m_only_device.store(device,std::memory_order_release);
    m_active.store(true,std::memory_order_relaxed);
    report({},"ready");
} catch(...) {}

bool FlatSkinningReadback::forward_unrelated(VkDevice device,uint32_t writes,const VkWriteDescriptorSet* write,
    uint32_t copies,const VkCopyDescriptorSet* copy) const noexcept {
    if(!only(device) || (writes && !write) || copies) return false;
    for(uint32_t i{};i<writes;++i)
        if(m_resources->maybe_skinning_set(write[i].dstSet)) return false;
    m_api.update_sets(device,writes,write,copies,copy);
    return true;
}

bool FlatSkinningReadback::want_copy() const noexcept {
    return m_armed && m_used<m_slots.size() && std::chrono::steady_clock::now()>=m_next_copy;
}

bool FlatSkinningReadback::allocate(Slot& slot) noexcept {
    VkBufferCreateInfo buffer{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    buffer.size=flat_skinning::capacity;buffer.usage=VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    buffer.sharingMode=VK_SHARING_MODE_EXCLUSIVE;
    if(m_api.create_buffer(m_device,&buffer,nullptr,&slot.buffer)!=VK_SUCCESS) return false;
    VkMemoryRequirements req{};
    m_api.buffer_requirements(m_device,slot.buffer,&req);
    VkMemoryAllocateInfo info{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    info.allocationSize=req.size;
    for(;info.memoryTypeIndex<m_memory.memoryTypeCount;++info.memoryTypeIndex) {
        constexpr auto required=VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        if((req.memoryTypeBits&(1u<<info.memoryTypeIndex)) &&
            (m_memory.memoryTypes[info.memoryTypeIndex].propertyFlags&required)==required) break;
    }
    if(info.memoryTypeIndex>=m_memory.memoryTypeCount ||
        m_api.allocate_memory(m_device,&info,nullptr,&slot.memory)!=VK_SUCCESS ||
        m_api.bind_memory(m_device,slot.buffer,slot.memory,0)!=VK_SUCCESS) return false;
    const VkFenceCreateInfo fence{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    return m_api.create_fence(m_device,&fence,nullptr,&slot.fence)==VK_SUCCESS;
}

void FlatSkinningReadback::release(Slot& slot) noexcept {
    if(slot.fence) m_api.destroy_fence(m_device,slot.fence,nullptr);
    if(slot.buffer) m_api.destroy_buffer(m_device,slot.buffer,nullptr);
    if(slot.memory) m_api.free_memory(m_device,slot.memory,nullptr);
    slot={};
}

void FlatSkinningReadback::record(PrivateCameraResources& resources,VkCommandBuffer command) noexcept try {
    const auto source=resources.skinning_readback_source(command);
    if(!source) return;
    const auto& i=source->input;
    const auto group_bytes=VkDeviceSize(i.group_count)*sizeof(PrivateSkinningReach::Group);
    flat_skinning::Copy copy{{i.rows.buffer,i.rows.offset,i.rows.size},{i.groups.buffer,i.groups.offset,group_bytes},i.group_count};
    if(!copy.valid() || i.groups.size<group_bytes) return;
    auto& slot=m_slots[m_used++];
    slot.source=source;slot.copy=copy;
    m_next_copy=std::chrono::steady_clock::now()+std::chrono::seconds(1);
    if(!allocate(slot) || !copy.record(command,slot.buffer,m_barrier,m_copy)) {
        report(slot,"staging-unavailable");
        release(slot);
        return;
    }
    report(slot,"recorded");
} catch(...) {}

void FlatSkinningReadback::submitted(PrivateCameraResources& resources,VkQueue queue,
    std::span<const VkSubmitInfo> submits,VkResult result,uint64_t sequence) noexcept try {
    for(auto& slot:m_slots) {
        if(!slot.source || slot.issued) continue;
        const auto cmd=slot.source->command;
        unsigned occurrences{};bool ordinary=true;
        for(const auto& batch:submits) {
            if(!batch.pCommandBuffers) continue;
            for(uint32_t i{};i<batch.commandBufferCount;++i) if(batch.pCommandBuffers[i]==cmd) {
                ++occurrences;
                ordinary&=batch.sType==VK_STRUCTURE_TYPE_SUBMIT_INFO && !batch.pNext;
            }
        }
        if(!occurrences || result!=VK_SUCCESS) continue;
        slot.issued=true;
        slot.sequence=sequence;
        if(ordinary && occurrences==1) slot.descriptors=resources.skinning_readback_slots(*slot.source);
        // Never borrow Detroit's completion fence. The empty trailing submit
        // fences the original work on this queue and does not block the host.
        slot.fenced=m_api.queue_submit(queue,0,nullptr,slot.fence)==VK_SUCCESS;
        if(!slot.fenced) report(slot,"fence-submit-failed");
        else report(slot,slot.descriptors ? "submitted" : "submission-unverified");
    }
} catch(...) {}

void FlatSkinningReadback::poll() noexcept {
    for(auto& slot:m_slots) {
        if(!slot.fenced) continue;
        const auto status=m_api.fence_status(m_device,slot.fence);
        if(status==VK_NOT_READY) continue;
        if(status!=VK_SUCCESS) {report(slot,"fence-status-failed");slot.fenced=false;continue;}
        if(slot.descriptors) {
            void* data{};
            if(m_api.map_memory(m_device,slot.memory,0,flat_skinning::capacity,0,&data)==VK_SUCCESS) {
                const std::span<const std::byte> bytes{static_cast<const std::byte*>(data),flat_skinning::capacity};
                const auto reach=slot.copy.decode(bytes);
                report(slot,reach ? "gpu-inputs-read" : "gpu-inputs-outside-contract",reach ? &*reach : nullptr,bytes);
                m_api.unmap_memory(m_device,slot.memory);
            } else report(slot,"map-failed");
        }
        release(slot);
    }
}

void FlatSkinningReadback::present() noexcept {
    poll();
    if(m_used==m_slots.size() || std::chrono::steady_clock::now()<m_next_check) return;
    m_next_check=std::chrono::steady_clock::now()+std::chrono::milliseconds(500);
    std::error_code ec;
    const bool armed=std::filesystem::is_regular_file(m_arm,ec);
    if(armed && !m_armed) report({},"armed");
    m_armed=armed;
}

void FlatSkinningReadback::shutdown() noexcept {
    if(!m_active.exchange(false)) return;
    m_only_device.store({},std::memory_order_release);
    bool pending{};
    for(const auto& slot:m_slots) pending|=slot.buffer!=VK_NULL_HANDLE;
    if(!pending) return;
    // The only blocking wait is at device teardown for an outstanding probe.
    const auto result=m_device_idle(m_device);
    if(result==VK_SUCCESS) poll();
    if(result==VK_SUCCESS || result==VK_ERROR_DEVICE_LOST)
        for(auto& slot:m_slots) release(slot);
}

void FlatSkinningReadback::report(const Slot& slot,const char* status,const PrivateSkinningReach::Result* reach,
    std::span<const std::byte> bytes) noexcept try {
    std::ofstream file(m_output,std::ios::app);
    file<<"{\"status\":\""<<status<<"\",\"pid\":"<<GetCurrentProcessId();
    if(slot.source) {
        const auto& source=*slot.source;
        file<<",\"submit\":"<<slot.sequence<<",\"command\":"<<reinterpret_cast<uintptr_t>(source.command)
            <<",\"recording\":"<<source.recording<<",\"event\":"<<source.input.order
            <<",\"shader\":"<<(489+int(source.input.variant))<<",\"rejectedB25\":"<<source.input.rejected_slot
            <<",\"groups\":"<<slot.copy.count<<",\"groupBytes\":"<<slot.copy.groups.size<<",\"rowBytes\":"<<slot.copy.rows.size;
        if(bytes.size()==flat_skinning::capacity) {
            // Save only the two bound ranges, not the padded allocation.
            const auto name="skinning-"+std::to_string(source.recording)+"-"+std::to_string(source.input.order)+".bin";
            std::ofstream blob(m_output.parent_path()/name,std::ios::binary|std::ios::trunc);
            if(blob.write(reinterpret_cast<const char*>(bytes.data()),slot.copy.rows.size).write(
                reinterpret_cast<const char*>(bytes.data()+flat_skinning::max_rows),slot.copy.groups.size).flush())
                file<<",\"rawInputs\":\""<<name<<"\"";
        }
        if(reach && slot.descriptors) {
            const auto list=[&](const char* name,const std::bitset<1000>& slots) {
                file<<",\""<<name<<"\":[";
                bool first=true;
                for(unsigned i{};i<slots.size();++i) if(slots.test(i)) {if(!first) file<<',';first=false;file<<i;}
                file<<']';
            };
            file<<",\"activeGroups\":"<<reach->active_groups<<",\"rows\":"<<reach->rows;
            list("requiredB25",reach->required_b25);list("possibleB25",reach->possible_b25);
            list("untrackedRequiredB25",reach->required_b25 & ~*slot.descriptors);
            list("untrackedPossibleB25",reach->possible_b25 & ~*slot.descriptors);
        }
    }
    file<<"}\n";
} catch(...) {}
}
