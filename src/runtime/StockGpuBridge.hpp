#pragma once
#include "runtime/StockGpuAccess.hpp"
#include <memory>
#include <utility>

namespace detroitvr::gpu {
struct Endpoint {
    VkDevice device{};
    uint32_t family{};
    PFN_vkGetDeviceProcAddr resolve{};
    PFN_vkDestroyBuffer destroy{};
    PFN_vkFreeMemory free{};
    PFN_vkDestroySemaphore destroy_sem{};
    VkBuffer buffer{};
    VkDeviceMemory memory{};
    VkSemaphore ready{},returned{};

    template<typename P> P fn(const char* name) const {
        return reinterpret_cast<P>(resolve(device,name));
    }
    bool prepare(VkDeviceSize bytes,VkMemoryRequirements& mem,bool storage) {
        if(!device || !resolve) return false;
        destroy=fn<PFN_vkDestroyBuffer>("vkDestroyBuffer");
        free=fn<PFN_vkFreeMemory>("vkFreeMemory");
        destroy_sem=fn<PFN_vkDestroySemaphore>("vkDestroySemaphore");
        auto create=fn<PFN_vkCreateBuffer>("vkCreateBuffer");
        auto query=fn<PFN_vkGetBufferMemoryRequirements>("vkGetBufferMemoryRequirements");
        if(!create || !query || !destroy || !free || !destroy_sem) return false;
        VkExternalMemoryBufferCreateInfo external{VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO};
        external.handleTypes=handle;
        VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,&external};
        info.size=bytes;
        info.usage=usage | (storage ? VK_BUFFER_USAGE_STORAGE_BUFFER_BIT : 0u);
        if(create(device,&info,nullptr,&buffer)!=VK_SUCCESS) return false;
        query(device,buffer,&mem);
        return true;
    }
    bool bind(VkDeviceSize bytes,uint32_t type,const void* chain) {
        auto alloc=fn<PFN_vkAllocateMemory>("vkAllocateMemory");
        auto bind=fn<PFN_vkBindBufferMemory>("vkBindBufferMemory");
        VkMemoryDedicatedAllocateInfo dedicated{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO,chain};
        dedicated.buffer=buffer;
        VkMemoryAllocateInfo info{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,&dedicated,bytes,type};
        return alloc && bind && alloc(device,&info,nullptr,&memory)==VK_SUCCESS &&
            bind(device,buffer,memory,0)==VK_SUCCESS;
    }
    void release() {
        if(ready) destroy_sem(device,ready,nullptr);
        if(returned) destroy_sem(device,returned,nullptr);
        if(buffer) destroy(device,buffer,nullptr);
        if(memory) free(device,memory,nullptr);
        *this={};
    }
};

// Opaque Win32 imports retain their own reference, not ownership of the NT handle.
struct Handle {
    HANDLE value{};
    ~Handle() { if(value) CloseHandle(value); }
    Handle()=default;
    Handle(const Handle&)=delete;
};

inline bool link_sem(Endpoint& src,Endpoint& dst,VkSemaphore& from,VkSemaphore& to) {
    auto create=src.fn<PFN_vkCreateSemaphore>("vkCreateSemaphore");
    auto peer=dst.fn<PFN_vkCreateSemaphore>("vkCreateSemaphore");
    auto get=src.fn<PFN_vkGetSemaphoreWin32HandleKHR>("vkGetSemaphoreWin32HandleKHR");
    auto put=dst.fn<PFN_vkImportSemaphoreWin32HandleKHR>("vkImportSemaphoreWin32HandleKHR");
    if(!create || !peer || !get || !put) return false;
    VkExportSemaphoreCreateInfo export_info{VK_STRUCTURE_TYPE_EXPORT_SEMAPHORE_CREATE_INFO};
    export_info.handleTypes=sem_handle;
    VkSemaphoreCreateInfo info{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO,&export_info};
    if(create(src.device,&info,nullptr,&from)!=VK_SUCCESS) return false;
    info.pNext=nullptr;
    if(peer(dst.device,&info,nullptr,&to)!=VK_SUCCESS) return false;
    VkSemaphoreGetWin32HandleInfoKHR request{VK_STRUCTURE_TYPE_SEMAPHORE_GET_WIN32_HANDLE_INFO_KHR};
    request.handleType=sem_handle;
    request.semaphore=from;
    Handle h;
    if(get(src.device,&request,&h.value)!=VK_SUCCESS || !h.value) return false;
    VkImportSemaphoreWin32HandleInfoKHR import_info{VK_STRUCTURE_TYPE_IMPORT_SEMAPHORE_WIN32_HANDLE_INFO_KHR};
    import_info.handle=h.value;
    import_info.handleType=sem_handle;
    import_info.semaphore=to;
    return put(dst.device,&import_info)==VK_SUCCESS;
}

// A WSI slot owns a lane. Staged eyes pin it independently of the slot
// until the XR fence retires. An abandoned signal is never signalled twice.
struct Lane {
    Endpoint game{},xr{};
    enum class Phase { Fresh, Offered, Returned, Failed };
    Phase phase=Phase::Fresh;
    bool guides{};
    bool storage{};
    Lane()=default;
    Lane(const Lane&)=delete;
    ~Lane() {xr.release();game.release();}

    bool build(VkDeviceSize bytes,const VkPhysicalDeviceMemoryProperties& props,
               const VkPhysicalDeviceMemoryProperties& peer,bool allow_storage=false) {
        storage=allow_storage;
        VkMemoryRequirements a{},b{};
        if(!game.prepare(bytes,a,storage) || !xr.prepare(bytes,b,storage) || a.size!=b.size) return false;
        uint32_t index=0;
        for(;index<props.memoryTypeCount && index<peer.memoryTypeCount;++index) {
            const auto g=props.memoryTypes[index],x=peer.memoryTypes[index];
            if((a.memoryTypeBits&b.memoryTypeBits&(1u<<index)) && g.propertyFlags==x.propertyFlags &&
                g.heapIndex==x.heapIndex && (g.propertyFlags&VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) &&
                !(g.propertyFlags&(VK_MEMORY_PROPERTY_PROTECTED_BIT|VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT))) break;
        }
        if(index>=props.memoryTypeCount || index>=peer.memoryTypeCount) return false;
        VkExportMemoryAllocateInfo out{VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO};
        out.handleTypes=handle;
        if(!game.bind(a.size,index,&out)) return false;
        auto get=game.fn<PFN_vkGetMemoryWin32HandleKHR>("vkGetMemoryWin32HandleKHR");
        VkMemoryGetWin32HandleInfoKHR request{VK_STRUCTURE_TYPE_MEMORY_GET_WIN32_HANDLE_INFO_KHR};
        request.memory=game.memory;
        request.handleType=handle;
        Handle h;
        if(!get || get(game.device,&request,&h.value)!=VK_SUCCESS || !h.value) return false;
        VkImportMemoryWin32HandleInfoKHR in{VK_STRUCTURE_TYPE_IMPORT_MEMORY_WIN32_HANDLE_INFO_KHR};
        in.handleType=handle;
        in.handle=h.value;
        return xr.bind(a.size,index,&in) && link_sem(game,xr,game.ready,xr.ready) &&
            link_sem(xr,game,xr.returned,game.returned);
    }
    static void transfer(const Endpoint& end,PFN_vkCmdPipelineBarrier barrier,VkCommandBuffer cmd,
                         bool acquire,VkAccessFlags access) {
        VkBufferMemoryBarrier b{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
        b.buffer=end.buffer;
        b.size=VK_WHOLE_SIZE;
        b.srcQueueFamilyIndex=acquire ? VK_QUEUE_FAMILY_EXTERNAL : end.family;
        b.dstQueueFamilyIndex=acquire ? end.family : VK_QUEUE_FAMILY_EXTERNAL;
        if(acquire) b.dstAccessMask=access;
        else b.srcAccessMask=access;
        const auto consumer=access==VK_ACCESS_SHADER_READ_BIT ?
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT : VK_PIPELINE_STAGE_TRANSFER_BIT;
        barrier(cmd,acquire ? VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT : consumer,
            acquire ? consumer : VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
            0,0,nullptr,1,&b,0,nullptr);
    }
};

// Detroit can return the very same present image on every eye. Permit a
// stereo pair plus a following producer without overwriting a pinned source.
inline bool reserve(std::shared_ptr<Lane>& current,std::array<std::shared_ptr<Lane>,2>& spares) {
    const auto available=[](const auto& p) {
        return !p || (p.use_count()==1 && p->phase!=Lane::Phase::Failed);
    };
    if(!available(current)) {
        auto next=std::find_if(spares.begin(),spares.end(),available);
        if(next==spares.end()) return false;
        current.swap(*next);
    }
    if(current && current->phase==Lane::Phase::Offered) current.reset();
    return true;
}

struct Handoff {
    std::array<std::shared_ptr<Lane>,2> pins{};
    std::array<VkSemaphore,2> waits{},signals{};
    std::array<VkPipelineStageFlags,2> stages{VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT};
    uint32_t count{};
    bool add(const std::shared_ptr<Lane>& lane) {
        if(!lane) return true;
        if(count==2 || (count && pins[0]==lane) || lane->phase!=Lane::Phase::Offered) return false;
        pins[count]=lane;
        waits[count]=lane->xr.ready;
        signals[count++]=lane->xr.returned;
        return true;
    }
    void attach(VkSubmitInfo& info) const {
        info.waitSemaphoreCount=info.signalSemaphoreCount=count;
        info.pWaitSemaphores=waits.data();
        info.pWaitDstStageMask=stages.data();
        info.pSignalSemaphores=signals.data();
    }
    void finish(bool ok) {
        for(uint32_t i=0;i<count;++i) pins[i]->phase=ok ? Lane::Phase::Returned : Lane::Phase::Failed;
    }
};
} // namespace detroitvr::gpu
