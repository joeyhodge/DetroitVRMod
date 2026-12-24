#include "PrivateCameraGpuBatch.hpp"
#include "PrivateQueryInheritance.hpp"
#include "PrivateReflectionPipelineRecipe.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <limits>
#include <map>
#include <mutex>

namespace detroitvr {
namespace {

constexpr std::size_t kMaxResources = 256;
constexpr std::size_t kMaxBytes = 8 * 1024 * 1024;
constexpr size_t kReflectionProbeBytes = 128 * 272;
constexpr std::size_t kMaxSubmissions = 256;
constexpr std::size_t kMaxOwnedCommands = 256;
constexpr VkDeviceSize kMaxImageBytes = 512ULL * 1024 * 1024;
constexpr size_t kMaxHistoryImages = 16;
constexpr size_t kMaxComputePipelines = 16;

uint64_t issue_pipeline_generation() noexcept {
    static std::atomic<uint64_t> issued{};
    auto previous = issued.load(std::memory_order_relaxed);
    for (;;) {
        if (previous == std::numeric_limits<uint64_t>::max()) return 0;
        if (issued.compare_exchange_weak(previous, previous + 1, std::memory_order_relaxed))
            return previous + 1;
    }
}

bool dynamic(VkDescriptorType type) {
    return type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC ||
        type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC;
}

bool buffer_descriptor(VkDescriptorType type) {
    return dynamic(type) || type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER ||
        type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
}

} // namespace

PrivateCameraGpuDispatch PrivateCameraGpuDispatch::load(VkDevice device,
    const VkPhysicalDeviceMemoryProperties& properties, PFN_vkGetDeviceProcAddr next,
    VkPhysicalDevice physical, PFN_vkGetPhysicalDeviceImageFormatProperties image_formats) {
    PrivateCameraGpuDispatch api{};
    api.device = device;
    api.memory_properties = properties;
    api.physical_device=physical;api.image_format_properties=image_formats;
    if (next == nullptr || device == VK_NULL_HANDLE) {
        return api;
    }
#define LOAD(member, name) api.member = reinterpret_cast<PFN_##name>(next(device, #name))
    LOAD(create_buffer, vkCreateBuffer);
    LOAD(destroy_buffer, vkDestroyBuffer);
    LOAD(buffer_requirements, vkGetBufferMemoryRequirements);
    LOAD(allocate_memory, vkAllocateMemory);
    LOAD(free_memory, vkFreeMemory);
    LOAD(bind_memory, vkBindBufferMemory);
    LOAD(map_memory, vkMapMemory);
    LOAD(unmap_memory, vkUnmapMemory);
    LOAD(flush_memory, vkFlushMappedMemoryRanges);
    LOAD(create_pool, vkCreateDescriptorPool);
    LOAD(destroy_pool, vkDestroyDescriptorPool);
    LOAD(allocate_sets, vkAllocateDescriptorSets);
    LOAD(update_sets, vkUpdateDescriptorSets);
    LOAD(create_fence, vkCreateFence);
    LOAD(destroy_fence, vkDestroyFence);
    LOAD(fence_status, vkGetFenceStatus);
    LOAD(queue_submit, vkQueueSubmit);
    LOAD(create_image, vkCreateImage);
    LOAD(destroy_image, vkDestroyImage);
    LOAD(image_requirements, vkGetImageMemoryRequirements2);
    LOAD(bind_image, vkBindImageMemory);
    LOAD(create_image_view, vkCreateImageView);
    LOAD(destroy_image_view, vkDestroyImageView);
    LOAD(create_shader_module, vkCreateShaderModule);
    LOAD(destroy_shader_module, vkDestroyShaderModule);
    LOAD(create_compute_pipelines, vkCreateComputePipelines);
    LOAD(create_graphics_pipelines, vkCreateGraphicsPipelines);
    LOAD(destroy_pipeline, vkDestroyPipeline);
    LOAD(create_render_pass, vkCreateRenderPass);
    LOAD(destroy_render_pass, vkDestroyRenderPass);
    LOAD(create_framebuffer, vkCreateFramebuffer);
    LOAD(destroy_framebuffer, vkDestroyFramebuffer);
    LOAD(create_command_pool, vkCreateCommandPool);
    LOAD(destroy_command_pool, vkDestroyCommandPool);
    LOAD(allocate_commands, vkAllocateCommandBuffers);
    LOAD(begin_command, vkBeginCommandBuffer);
    LOAD(end_command, vkEndCommandBuffer);
    LOAD(descriptor_layout_support, vkGetDescriptorSetLayoutSupport);
    if(!api.descriptor_layout_support) LOAD(descriptor_layout_support, vkGetDescriptorSetLayoutSupportKHR);
    LOAD(create_descriptor_layout, vkCreateDescriptorSetLayout);
    LOAD(destroy_descriptor_layout, vkDestroyDescriptorSetLayout);
    LOAD(create_pipeline_layout, vkCreatePipelineLayout);
    LOAD(destroy_pipeline_layout, vkDestroyPipelineLayout);
    LOAD(create_query_pool, vkCreateQueryPool);
    LOAD(destroy_query_pool, vkDestroyQueryPool);
    LOAD(query_results, vkGetQueryPoolResults);
#undef LOAD
    return api;
}

bool PrivateCameraGpuDispatch::images_valid() const noexcept {
    return valid() && physical_device && image_format_properties && create_image && destroy_image &&
        image_requirements && bind_image && create_image_view && destroy_image_view;
}

bool PrivateCameraGpuDispatch::valid() const noexcept {
    return device != VK_NULL_HANDLE && memory_properties.memoryTypeCount > 0 &&
        memory_properties.memoryTypeCount <= VK_MAX_MEMORY_TYPES &&
        create_buffer && destroy_buffer && buffer_requirements && allocate_memory && free_memory &&
        bind_memory && map_memory && unmap_memory && flush_memory && create_pool && destroy_pool &&
        allocate_sets && update_sets && create_fence && destroy_fence && fence_status && queue_submit;
}

bool PrivateCameraGpuDispatch::compute_valid() const noexcept {
    return valid() && create_shader_module && destroy_shader_module &&
        create_compute_pipelines && destroy_pipeline;
}

PrivateCameraGpuBatch::PrivateCameraGpuBatch(PrivateCameraGpuDispatch dispatch) : m_api{dispatch} {}

struct PrivateCameraDescriptorLease::State {
    PrivateCameraGpuDispatch api;
    mutable std::mutex mutex;
    VkDescriptorSet set{};
    VkDescriptorSet source{};
    VkDescriptorSetLayout layout{};
    std::map<uint32_t,uint32_t> descriptor_counts;
    std::vector<PrivateCameraBufferBinding> protected_bindings;
    std::map<uint32_t,VkDescriptorType> descriptor_types;
    std::vector<CameraDescriptorElements> initialized;
    std::vector<std::pair<uint32_t,uint32_t>> protected_images;
    std::vector<PrivateCameraImageBinding> image_bindings;
    std::vector<uint32_t> original_offsets,private_offsets;
    bool valid{true};
};
VkDescriptorSet PrivateCameraDescriptorLease::set() const noexcept {
    if (!m_state) return {};
    std::scoped_lock lock(m_state->mutex); return m_state->set;
}
bool PrivateCameraDescriptorLease::current() const noexcept {
    if (!m_state) return false;
    std::scoped_lock lock(m_state->mutex); return m_state->set && m_state->valid;
}
bool PrivateCameraDescriptorLease::matches(VkDescriptorSet source,VkDescriptorSetLayout layout,
    std::span<const PrivateCameraBufferBinding> replacements) const noexcept {
    return matches(source,layout,replacements,{});
}
bool PrivateCameraDescriptorLease::matches(VkDescriptorSet source,VkDescriptorSetLayout layout,
    std::span<const PrivateCameraBufferBinding> replacements,
    std::span<const PrivateCameraImageBinding> images) const noexcept {
    if (!m_state) return false;
    std::scoped_lock lock(m_state->mutex);
    if (!m_state->valid || !m_state->set || images.size()!=m_state->image_bindings.size() ||
        m_state->source!=source || m_state->layout!=layout ||
        replacements.size()!=m_state->protected_bindings.size()) return false;
    for (const auto& image:images) {
        if (!image.image || std::count_if(images.begin(),images.end(),[&](const auto& other) {
            return other.binding==image.binding && other.element==image.element;
        })!=1 || std::none_of(m_state->image_bindings.begin(),m_state->image_bindings.end(),[&](const auto& actual) {
            return actual.binding==image.binding && actual.element==image.element && actual.sampler==image.sampler &&
                actual.layout==image.layout && actual.image.same_allocation(image.image);
        })) return false;
    }
    return std::all_of(replacements.begin(),replacements.end(),[&](const auto& replacement) {
        return std::count_if(replacements.begin(),replacements.end(),[&](const auto& other) {
            return other.binding==replacement.binding && other.element==replacement.element;
        })==1 && std::any_of(m_state->protected_bindings.begin(),m_state->protected_bindings.end(),[&](const auto& actual) {
            return actual.binding==replacement.binding && actual.element==replacement.element &&
                actual.buffer==replacement.buffer && actual.range==replacement.range;
        });
    });
}
void PrivateCameraDescriptorLease::invalidate() const noexcept {
    if (m_state) { std::scoped_lock lock(m_state->mutex); m_state->valid=false; }
}
bool PrivateCameraDescriptorLease::copy_from(VkDescriptorSet source,
    std::span<const CameraDescriptorElements> ranges) const noexcept try {
    if (!m_state || !source || ranges.empty() || ranges.size()>2048) return false;
    std::vector<VkCopyDescriptorSet> copies; copies.reserve(ranges.size());
    std::scoped_lock lock(m_state->mutex);
    if (!m_state->set || source!=m_state->source || source==m_state->set) return false;
    for (const auto& r : ranges) {
        const auto binding=m_state->descriptor_counts.find(r.binding);
        // The observer splits rollover writes by binding; a lease never permits
        // a copy to spill into another (possibly protected) binding.
        if (binding==m_state->descriptor_counts.end() || !r.count || r.first_element>=binding->second ||
            r.count>binding->second-r.first_element) return false;
        for (const auto& protected_binding:m_state->protected_bindings)
            if (protected_binding.binding==r.binding && protected_binding.element>=r.first_element &&
                protected_binding.element<r.first_element+r.count) return false;
        for (const auto& [binding,element]:m_state->protected_images)
            if(binding==r.binding && element>=r.first_element && element-r.first_element<r.count) return false;
        VkCopyDescriptorSet c{VK_STRUCTURE_TYPE_COPY_DESCRIPTOR_SET};
        c.srcSet=source;c.dstSet=m_state->set;c.srcBinding=c.dstBinding=r.binding;
        c.srcArrayElement=c.dstArrayElement=r.first_element;c.descriptorCount=r.count;
        copies.push_back(c);
    }
    m_state->api.update_sets(m_state->api.device,0,nullptr,static_cast<uint32_t>(copies.size()),copies.data());
    return true;
} catch (...) { invalidate(); return false; }

struct PrivateCameraSharedBuffer::State {
    PrivateCameraGpuDispatch api;
    std::atomic<VkBuffer> buffer{};
    VkDeviceMemory memory{};
    VkDeviceSize size{};
    VkDeviceSize memory_size{};
    VkBufferUsageFlags usage{};
    std::shared_ptr<const std::vector<std::byte>> uploaded;
    std::atomic_bool completion_unknown{};
    std::mutex lifetime_mutex;
    uint32_t owners{1};
    std::atomic<VkQueue> queue{};
    bool retain_owner() noexcept {
        std::scoped_lock lock(lifetime_mutex);
        if (!owners || owners==UINT32_MAX || !buffer.load() || completion_unknown.load()) return false;
        ++owners;return true;
    }
    void release_owner() noexcept {
        std::scoped_lock lock(lifetime_mutex);
        if (owners && --owners==0 && !completion_unknown.load()) destroy_locked();
    }
    void destroy() noexcept {
        std::scoped_lock lock(lifetime_mutex);
        destroy_locked();
    }
    void destroy_locked() noexcept {
        if (auto handle=buffer.exchange(VK_NULL_HANDLE)) api.destroy_buffer(api.device, handle, nullptr);
        if (memory) api.free_memory(api.device, memory, nullptr);
        buffer = {}; memory = {};
    }
    ~State() { if (!completion_unknown.load()) destroy(); }
};
VkBuffer PrivateCameraSharedBuffer::buffer() const noexcept { return m_state ? m_state->buffer.load() : VK_NULL_HANDLE; }
VkDeviceSize PrivateCameraSharedBuffer::size() const noexcept { return m_state ? m_state->size : 0; }
std::span<const std::byte> PrivateCameraSharedBuffer::uploaded_bytes() const noexcept {
    return m_state && m_state->uploaded && buffer() && !m_state->completion_unknown ?
        std::span<const std::byte>{*m_state->uploaded} : std::span<const std::byte>{};
}
bool PrivateCameraSharedBuffer::supports(VkDevice device, VkBufferUsageFlags usage) const noexcept {
    return buffer() && m_state->api.device==device && (m_state->usage & usage)==usage;
}
std::optional<PrivateCameraSharedBuffer::Allocation> PrivateCameraSharedBuffer::allocation() const noexcept {
    if (!m_state) return {};
    std::scoped_lock lock(m_state->lifetime_mutex);
    if (!m_state->owners || !m_state->buffer || !m_state->memory || m_state->completion_unknown) return {};
    return Allocation{m_state->api.device,m_state->buffer.load(),m_state->memory,m_state->size,m_state->memory_size,m_state->usage};
}

struct PrivateCameraSharedPipeline::State {
    VkDevice device{};
    std::atomic<VkPipeline> pipeline{};
    VkPipelineLayout layout{};
    uint64_t generation{};
    VkPipelineBindPoint bind_point{};
    std::vector<uint32_t> words;
};

std::optional<PrivateCameraSharedPipeline::Allocation> PrivateCameraSharedPipeline::allocation() const noexcept {
    if (!m_state) return {};
    const auto pipeline = m_state->pipeline.load();
    if (!pipeline) return {};
    return Allocation{m_state->device, pipeline, m_state->layout, m_state->generation, m_state->bind_point};
}

std::span<const uint32_t> PrivateCameraSharedPipeline::code() const noexcept {
    return m_state ? std::span<const uint32_t>{m_state->words} : std::span<const uint32_t>{};
}

bool PrivateCameraSharedPipeline::current() const noexcept {
    return m_state && m_state->pipeline.load() != VK_NULL_HANDLE;
}

struct PrivateCameraSharedImage::State {
    PrivateCameraGpuDispatch api;
    std::atomic<VkImage> image{};
    std::atomic<VkImageView> view{};
    VkDeviceMemory memory{};
    VkDeviceSize bytes{};
    VkExtent2D extent{};
    VkFormat storage{}, sampled{};
    VkImageUsageFlags usage{};
    bool scene_zone_unknown{};
    std::atomic_bool completion_unknown{};
    std::atomic<VkQueue> queue{};
    std::mutex mutex;
    uint32_t owners{1};
    bool retain() {
        std::scoped_lock lock(mutex);
        if(!owners || owners==UINT32_MAX || !image || completion_unknown) return false;
        ++owners; return true;
    }
    void destroy_locked() {
        if(auto v=view.exchange(VK_NULL_HANDLE)) api.destroy_image_view(api.device,v,nullptr);
        if(auto i=image.exchange(VK_NULL_HANDLE)) api.destroy_image(api.device,i,nullptr);
        if(memory) api.free_memory(api.device,memory,nullptr);
        memory={};
    }
    void release() {
        std::scoped_lock lock(mutex);
        if(owners && --owners==0 && !completion_unknown) destroy_locked();
    }
    void destroy() { std::scoped_lock lock(mutex); destroy_locked(); }
    ~State() { if(!completion_unknown) destroy(); }
};
VkImage PrivateCameraSharedImage::image() const noexcept { return m_state ? m_state->image.load() : VK_NULL_HANDLE; }
VkImageView PrivateCameraSharedImage::view() const noexcept { return m_state ? m_state->view.load() : VK_NULL_HANDLE; }
VkExtent2D PrivateCameraSharedImage::extent() const noexcept { return m_state ? m_state->extent : VkExtent2D{}; }
VkFormat PrivateCameraSharedImage::storage_format() const noexcept { return m_state ? m_state->storage : VK_FORMAT_UNDEFINED; }
VkFormat PrivateCameraSharedImage::sampled_format() const noexcept { return m_state ? m_state->sampled : VK_FORMAT_UNDEFINED; }
std::optional<PrivateCameraSharedImage::Allocation> PrivateCameraSharedImage::allocation() const noexcept {
    if (!m_state) return {};
    std::scoped_lock lock(m_state->mutex);
    if (!m_state->owners || !m_state->image || !m_state->view || !m_state->memory || m_state->completion_unknown) return {};
    return Allocation{m_state->api.device,m_state->image.load(),m_state->view.load(),m_state->memory,
        m_state->bytes,m_state->extent,m_state->storage,m_state->sampled,m_state->usage,m_state->scene_zone_unknown};
}

VkResult PrivateCameraGpuBatch::history_image(VkExtent2D extent, VkFormat storage,
    VkFormat sampled, PrivateCameraSharedImage& output) {
    const auto supported=[](VkFormat format) {
        return format==VK_FORMAT_R8_UINT || format==VK_FORMAT_R16_UINT || format==VK_FORMAT_R16_SFLOAT ||
            format==VK_FORMAT_R32_UINT || format==VK_FORMAT_E5B9G9R9_UFLOAT_PACK32 ||
            format==VK_FORMAT_R8G8B8A8_UNORM || format==VK_FORMAT_R16G16B16A16_SFLOAT ||
            format==VK_FORMAT_R16G16_SFLOAT;
    };
    if(!supported(storage) || !supported(sampled) || (storage!=sampled &&
        !(storage==VK_FORMAT_R32_UINT && sampled==VK_FORMAT_E5B9G9R9_UFLOAT_PACK32))) return VK_ERROR_FORMAT_NOT_SUPPORTED;
    return image_2d(extent,storage,sampled,
        VK_IMAGE_USAGE_SAMPLED_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT,output);
}

VkResult PrivateCameraGpuBatch::scene_zone_image(VkExtent2D extent,PrivateCameraSharedImage& output) try {
    if(m_images.size()>=kMaxHistoryImages) return VK_ERROR_INITIALIZATION_FAILED;
    m_unseeded_zones.reserve(m_unseeded_zones.size()+1);
    const auto result=image_2d(extent,VK_FORMAT_R8_UNORM,VK_FORMAT_R8_UNORM,scene_zone_usage,output);
    if(result==VK_SUCCESS) m_unseeded_zones.push_back(output);
    return result;
} catch (...) { return VK_ERROR_OUT_OF_HOST_MEMORY; }

VkResult PrivateCameraGpuBatch::scene_zone_mask_image(VkExtent2D extent,PrivateCameraSharedImage& output) try {
    if(m_images.size()>=kMaxHistoryImages) return VK_ERROR_INITIALIZATION_FAILED;
    m_unseeded_zones.reserve(m_unseeded_zones.size()+1);
    const auto result=image_2d(extent,scene_zone_mask_format,scene_zone_mask_format,scene_zone_mask_usage,output);
    if(result==VK_SUCCESS) m_unseeded_zones.push_back(output);
    return result;
} catch (...) {return VK_ERROR_OUT_OF_HOST_MEMORY;}

VkResult PrivateCameraGpuBatch::packed_render_scope(const VkRenderPassCreateInfo& pass,
    const VkFramebufferCreateInfo* framebuffer,RenderScope& output) try {
    if(!m_api.images_valid() || !m_api.create_render_pass || !m_api.destroy_render_pass ||
        (framebuffer && (!m_api.create_framebuffer || !m_api.destroy_framebuffer)) || m_sealed || m_retired ||
        m_failed || m_completion_unknown || m_render_scopes.size()>=16) return VK_ERROR_INITIALIZATION_FAILED;
    m_render_scopes.reserve(m_render_scopes.size()+1);
    RenderScope result;
    result.generation=issue_pipeline_generation();
    if(!result.generation) return VK_ERROR_TOO_MANY_OBJECTS;
    const auto created=m_api.create_render_pass(m_api.device,&pass,nullptr,&result.pass);
    if(created!=VK_SUCCESS) return created;
    if(!result.pass) return VK_ERROR_INITIALIZATION_FAILED;
    if(framebuffer) {
        auto info=*framebuffer;info.renderPass=result.pass;
        const auto status=m_api.create_framebuffer(m_api.device,&info,nullptr,&result.framebuffer);
        if(status!=VK_SUCCESS || !result.framebuffer) {
            m_api.destroy_render_pass(m_api.device,result.pass,nullptr);
            return status==VK_SUCCESS ? VK_ERROR_INITIALIZATION_FAILED : status;
        }
    }
    m_render_scopes.push_back(result);output=result;
    return VK_SUCCESS;
} catch(...) {return VK_ERROR_OUT_OF_HOST_MEMORY;}

bool PrivateCameraGpuBatch::owns_render_scope(const RenderScope& scope) const noexcept {
    return scope.pass && scope.generation && !m_retired && !m_failed && !m_completion_unknown &&
        std::any_of(m_render_scopes.begin(),m_render_scopes.end(),[&](const auto& owned) {
            return owned.generation==scope.generation && owned.pass==scope.pass && owned.framebuffer==scope.framebuffer;
        });
}

void PrivateCameraGpuBatch::destroy_render_scopes() noexcept {
    for(const auto& scope:m_render_scopes) {
        if(scope.framebuffer) m_api.destroy_framebuffer(m_api.device,scope.framebuffer,nullptr);
        m_api.destroy_render_pass(m_api.device,scope.pass,nullptr);
    }
    m_render_scopes.clear();
}

VkResult PrivateCameraGpuBatch::image_2d(VkExtent2D extent,VkFormat storage,VkFormat sampled,
    VkImageUsageFlags usage,PrivateCameraSharedImage& output) try {
    if(!m_api.images_valid() || m_sealed || m_failed || m_retired || !extent.width || !extent.height ||
        m_images.size()>=kMaxHistoryImages) return VK_ERROR_INITIALIZATION_FAILED;
    VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    info.flags=storage==sampled ? 0 : VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
    info.imageType=VK_IMAGE_TYPE_2D;info.format=storage;info.extent={extent.width,extent.height,1};
    info.mipLevels=info.arrayLayers=1;info.samples=VK_SAMPLE_COUNT_1_BIT;info.tiling=VK_IMAGE_TILING_OPTIMAL;
    info.usage=usage;
    info.sharingMode=VK_SHARING_MODE_EXCLUSIVE;info.initialLayout=VK_IMAGE_LAYOUT_UNDEFINED;
    VkDeviceSize max_resource_size=std::numeric_limits<VkDeviceSize>::max();
    for(auto format:{storage,sampled}) {
        VkImageFormatProperties properties{};
        const auto result=m_api.image_format_properties(m_api.physical_device,format,info.imageType,info.tiling,
            info.usage,info.flags,&properties);
        if(result!=VK_SUCCESS) return result;
        if(extent.width>properties.maxExtent.width || extent.height>properties.maxExtent.height ||
            !properties.maxExtent.depth || !properties.maxMipLevels || !properties.maxArrayLayers ||
            !(properties.sampleCounts&VK_SAMPLE_COUNT_1_BIT)) return VK_ERROR_FORMAT_NOT_SUPPORTED;
        max_resource_size=std::min(max_resource_size,properties.maxResourceSize);
        if(storage==sampled) break;
    }
    m_images.reserve(m_images.size()+1);
    auto state=std::make_shared<PrivateCameraSharedImage::State>();state->api=m_api;
    state->extent=extent;state->storage=storage;state->sampled=sampled;state->usage=usage;
    VkImage image{};auto result=m_api.create_image(m_api.device,&info,nullptr,&image);
    if(result!=VK_SUCCESS) return result;
    state->image=image;
    VkMemoryDedicatedRequirements dedicated{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS};
    VkMemoryRequirements2 requirements{VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2,&dedicated};
    VkImageMemoryRequirementsInfo2 query{VK_STRUCTURE_TYPE_IMAGE_MEMORY_REQUIREMENTS_INFO_2};query.image=image;
    m_api.image_requirements(m_api.device,&query,&requirements);
    const auto& memory=requirements.memoryRequirements;
    if(!memory.size || memory.size>max_resource_size || memory.size>kMaxImageBytes-m_image_bytes)
        return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    uint32_t type=UINT32_MAX;
    for(uint32_t i=0;i<m_api.memory_properties.memoryTypeCount;++i)
        if((memory.memoryTypeBits&(1U<<i)) && (m_api.memory_properties.memoryTypes[i].propertyFlags&VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) {type=i;break;}
    if(type==UINT32_MAX) return VK_ERROR_FEATURE_NOT_PRESENT;
    VkMemoryDedicatedAllocateInfo only{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};only.image=image;
    VkMemoryAllocateInfo allocation{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,&only};
    allocation.allocationSize=memory.size;allocation.memoryTypeIndex=type;
    result=m_api.allocate_memory(m_api.device,&allocation,nullptr,&state->memory);
    if(result!=VK_SUCCESS) return result;
    result=m_api.bind_image(m_api.device,image,state->memory,0);if(result!=VK_SUCCESS) return result;
    VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    view.image=image;view.viewType=VK_IMAGE_VIEW_TYPE_2D;view.format=sampled;
    view.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
    VkImageView handle{};result=m_api.create_image_view(m_api.device,&view,nullptr,&handle);
    if(result!=VK_SUCCESS) return result;
    state->view=handle;state->bytes=memory.size;
    PrivateCameraSharedImage prepared;prepared.m_state=std::move(state);
    m_images.push_back(prepared);m_image_bytes+=memory.size;output=std::move(prepared);return VK_SUCCESS;
} catch (...) { return VK_ERROR_OUT_OF_HOST_MEMORY; }

bool PrivateCameraGpuBatch::copy_scene_zone_history(VkCommandBuffer command,VkQueue queue,
    PrivateCameraGpuBatch& producer,const PrivateCameraSharedImage& previous,const PrivateCameraSharedImage& next,
    PFN_vkCmdPipelineBarrier barrier,PFN_vkCmdCopyImage copy) {
    return copy_scene_zone_impl(command,queue,producer,previous,next,barrier,copy,false);
}

bool PrivateCameraGpuBatch::copy_scene_zone_impl(VkCommandBuffer command,VkQueue queue,
    PrivateCameraGpuBatch& producer,const PrivateCameraSharedImage& previous,const PrivateCameraSharedImage& next,
    PFN_vkCmdPipelineBarrier barrier,PFN_vkCmdCopyImage copy,bool paired) {
    if(!command || !queue || !barrier || !copy || &producer==this || m_sealed || m_failed || m_retired ||
        m_completion_unknown || producer.m_queue!=queue || (m_queue && m_queue!=queue) ||
        producer.m_api.device!=m_api.device) return false;
    const auto src=previous.allocation(),dst=next.allocation();
    if(!src || !dst || src->usage!=scene_zone_usage || dst->usage!=scene_zone_usage ||
        src->storage!=VK_FORMAT_R8_UNORM || dst->storage!=VK_FORMAT_R8_UNORM ||
        src->device!=m_api.device || dst->device!=m_api.device || src->scene_zone_unknown!=paired ||
        dst->scene_zone_unknown!=paired ||
        src->image==dst->image || src->memory==dst->memory ||
        src->extent.width!=dst->extent.width || src->extent.height!=dst->extent.height ||
        previous.m_state->queue!=queue ||
        std::none_of(producer.m_images.begin(),producer.m_images.end(),[&](const auto& i){return i.same_allocation(previous);}))
        return false;
    const auto fresh=std::find_if(m_unseeded_zones.begin(),m_unseeded_zones.end(),
        [&](const auto& i){return i.same_allocation(next);});
    if(fresh==m_unseeded_zones.end() || producer.poll_submitted()!=VK_SUCCESS ||
        !retain_images({&previous,1}) || !claim_queue(queue)) return false;
    m_unseeded_zones.erase(fresh);
    {
        std::scoped_lock lock(next.m_state->mutex);
        next.m_state->scene_zone_unknown=paired;
    }

    constexpr auto color=VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    constexpr auto from=VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,to=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    constexpr auto attachment=VK_ACCESS_COLOR_ATTACHMENT_READ_BIT|VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    const auto transition=[](VkImage image,VkImageLayout old_layout,VkImageLayout new_layout,
        VkAccessFlags src_access,VkAccessFlags dst_access) {
        VkImageMemoryBarrier info{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        info.image=image;info.oldLayout=old_layout;info.newLayout=new_layout;
        info.srcAccessMask=src_access;info.dstAccessMask=dst_access;
        info.srcQueueFamilyIndex=info.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
        info.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
        return info;
    };
    const VkImageMemoryBarrier before[]{
        transition(src->image,color,from,attachment,VK_ACCESS_TRANSFER_READ_BIT),
        transition(dst->image,VK_IMAGE_LAYOUT_UNDEFINED,to,0,VK_ACCESS_TRANSFER_WRITE_BIT)};
    barrier(command,VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,
        0,0,nullptr,0,nullptr,2,before);
    VkImageCopy region{};
    region.srcSubresource=region.dstSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,1};
    region.extent={dst->extent.width,dst->extent.height,1};
    copy(command,src->image,from,dst->image,to,1,&region);
    const VkImageMemoryBarrier after[]{
        transition(src->image,from,color,VK_ACCESS_TRANSFER_READ_BIT,attachment),
        transition(dst->image,to,color,VK_ACCESS_TRANSFER_WRITE_BIT,attachment)};
    barrier(command,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
        0,0,nullptr,0,nullptr,2,after);
    return true;
}

bool PrivateCameraGpuBatch::tag_scene_zone_unknown(const PrivateCameraSharedImage& image) {
    const auto target=image.allocation();
    if(m_sealed || m_retired || m_failed || m_completion_unknown || !target ||
        target->storage!=VK_FORMAT_R8_UNORM || target->usage!=scene_zone_usage ||
        std::none_of(m_unseeded_zones.begin(),m_unseeded_zones.end(),
            [&](const auto& i){return i.same_allocation(image);})) return false;
    std::scoped_lock lock(image.m_state->mutex);
    image.m_state->scene_zone_unknown=true;
    return true;
}

bool PrivateCameraGpuBatch::clear_scene_zone_unknown(VkCommandBuffer command,VkQueue queue,
    const PrivateCameraSharedImage& image,PFN_vkCmdPipelineBarrier barrier,PFN_vkCmdClearColorImage clear) {
    return clear_scene_zone_impl(command,queue,image,barrier,clear,false);
}
bool PrivateCameraGpuBatch::clear_scene_zone_mask(VkCommandBuffer command,VkQueue queue,
    const PrivateCameraSharedImage& image,PFN_vkCmdPipelineBarrier barrier,PFN_vkCmdClearColorImage clear,ZoneSeed* emitted) {
    return clear_scene_zone_impl(command,queue,image,barrier,clear,true,emitted);
}
bool PrivateCameraGpuBatch::clear_scene_zone_impl(VkCommandBuffer command,VkQueue queue,
    const PrivateCameraSharedImage& image,PFN_vkCmdPipelineBarrier barrier,PFN_vkCmdClearColorImage clear,bool mask,ZoneSeed* emitted) {
    if(!command || !queue || !barrier || !clear || m_sealed || m_retired || m_failed || m_completion_unknown) return false;
    const auto fresh=std::find_if(m_unseeded_zones.begin(),m_unseeded_zones.end(),
        [&](const auto& next){return image.same_allocation(next);});
    const auto a=image.allocation();
    const auto format=mask ? scene_zone_mask_format : VK_FORMAT_R8_UNORM;
    if(fresh==m_unseeded_zones.end() || !a || a->storage!=format || a->sampled!=format ||
        a->usage!=(mask ? scene_zone_mask_usage : scene_zone_usage) || a->scene_zone_unknown==mask ||
        !claim_queue(queue)) return false;
    m_unseeded_zones.erase(fresh);
    VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.image=a->image;b.srcQueueFamilyIndex=b.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
    b.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
    b.oldLayout=VK_IMAGE_LAYOUT_UNDEFINED;b.newLayout=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    b.dstAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;
    if(emitted) emitted->to_clear=b;
    barrier(command,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,0,nullptr,0,nullptr,1,&b);
    VkClearColorValue value{};
    // The packed representation initializes G to invalid without reserving
    // any R value. Leave the inaccessible legacy sentinel path unchanged.
    if(!mask) value.float32[0]=1.f;
    clear(command,a->image,b.newLayout,&value,1,&b.subresourceRange);
    b.oldLayout=b.newLayout;b.newLayout=VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    b.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;
    b.dstAccessMask=VK_ACCESS_COLOR_ATTACHMENT_READ_BIT|VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    if(emitted) {emitted->to_color=b;emitted->value=value;}
    barrier(command,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
        0,0,nullptr,0,nullptr,1,&b);
    return true;
}

bool PrivateCameraGpuBatch::retain_images(std::span<const PrivateCameraSharedImage> images) try {
    if(!m_api.images_valid() || m_sealed || m_failed || m_retired || images.empty() || images.size()>kMaxHistoryImages) return false;
    std::vector<PrivateCameraSharedImage> added;VkDeviceSize bytes{};
    for(const auto& image:images) {
        if(!image.m_state || !image || image.m_state->api.device!=m_api.device || image.m_state->completion_unknown) return false;
        if(std::any_of(m_images.begin(),m_images.end(),[&](const auto& v){return v.m_state==image.m_state;}) ||
            std::any_of(added.begin(),added.end(),[&](const auto& v){return v.m_state==image.m_state;})) continue;
        if(m_images.size()+added.size()>=kMaxHistoryImages || image.m_state->bytes>kMaxImageBytes-m_image_bytes-bytes) return false;
        added.push_back(image);bytes+=image.m_state->bytes;
    }
    m_images.reserve(m_images.size()+added.size());size_t pinned{};
    for(const auto& image:added) {
        if(!image.m_state->retain()) {for(size_t i=0;i<pinned;++i) added[i].m_state->release();return false;}
        ++pinned;
    }
    m_images.insert(m_images.end(),added.begin(),added.end());m_image_bytes+=bytes;return true;
} catch (...) { return false; }

bool PrivateCameraGpuBatch::redirect_history_images(const PrivateCameraDescriptor& descriptor,
    std::span<const PrivateCameraImageBinding> replacements) {
    return redirect_images_impl(descriptor,replacements,ImageRoute::History);
}

bool PrivateCameraGpuBatch::redirect_images_impl(const PrivateCameraDescriptor& descriptor,
    std::span<const PrivateCameraImageBinding> replacements,ImageRoute route) try {
    if(!m_api.images_valid() || m_sealed || m_failed || m_retired || replacements.empty() || replacements.size()>kMaxHistoryImages) return false;
    auto resource=std::find_if(m_resources.begin(),m_resources.end(),[&](const auto& r){
        return r.updates.m_state && r.updates.m_state==descriptor.updates.m_state;});
    if(resource==m_resources.end()) return false;
    auto& state=*resource->updates.m_state;
    std::scoped_lock lock(state.mutex);
    if(!state.valid || !state.set || state.set!=descriptor.set || !state.protected_images.empty()) return false;
    std::vector<PrivateCameraSharedImage> images;
    std::vector<VkDescriptorImageInfo> infos;infos.reserve(replacements.size());
    std::vector<VkWriteDescriptorSet> writes;
    std::vector<std::pair<uint32_t,uint32_t>> protected_images;
    for(const auto& r:replacements) {
        const auto image=r.image.allocation();
        if(!image || (image->storage==scene_zone_mask_format)!=(route==ImageRoute::PackedZone) ||
            image->scene_zone_unknown!=(route==ImageRoute::LegacyZone) ||
            (route!=ImageRoute::History && (replacements.size()!=1 || r.binding!=9 || r.element ||
                r.layout!=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL))) return false;
        const auto type=state.descriptor_types.find(r.binding);const auto key=std::pair(r.binding,r.element);
        if(type==state.descriptor_types.end() ||
            (type->second!=VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER && type->second!=VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE) ||
            (type->second==VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER && !r.sampler) ||
            (r.layout!=VK_IMAGE_LAYOUT_GENERAL && r.layout!=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) ||
            std::find(protected_images.begin(),protected_images.end(),key)!=protected_images.end() ||
            std::none_of(state.initialized.begin(),state.initialized.end(),[&](const auto& e){
                return e.binding==r.binding && r.element>=e.first_element && r.element-e.first_element<e.count;})) return false;
        images.push_back(r.image);protected_images.push_back(key);
        infos.push_back({r.sampler,r.image.view(),r.layout});
        VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};w.dstSet=state.set;
        w.dstBinding=r.binding;w.dstArrayElement=r.element;w.descriptorCount=1;w.descriptorType=type->second;
        w.pImageInfo=&infos.back();writes.push_back(w);
    }
    if(!retain_images(images)) return false;
    state.image_bindings.assign(replacements.begin(),replacements.end());
    state.protected_images=std::move(protected_images);
    m_api.update_sets(m_api.device,static_cast<uint32_t>(writes.size()),writes.data(),0,nullptr);
    return true;
} catch (...) { return false; }

struct PrivateCameraGpuBatch::Completion {
    PrivateCameraGpuDispatch api;
    VkFence fence{};
    bool completed{};
    ~Completion() {
        // An untracked/failed marker is only freed by terminal device teardown.
        if (completed && fence) api.destroy_fence(api.device, fence, nullptr);
    }
    VkResult poll() {
        if (completed) return VK_SUCCESS;
        const auto result = api.fence_status(api.device, fence);
        completed = result == VK_SUCCESS;
        return result;
    }
    void shutdown() { completed = true; }
};

struct PrivateReflectionCoverage::State {
    mutable std::mutex mutex;
    VkDevice device{};
    VkQueryPool pool{};
    VkCommandBuffer command{};
    VkFence marker{};
    PFN_vkGetFenceStatus fence_status{};
    PFN_vkGetQueryPoolResults query_results{};
    uint64_t pixels{};
    bool accepted{};
    Result status{Result::Unavailable};

    void read_completed() noexcept {
        uint64_t value[2]{};
        const auto r=query_results(device,pool,0,1,sizeof(value),value,sizeof(value),
            VK_QUERY_RESULT_64_BIT|VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);
        status=r==VK_SUCCESS && value[1] && value[0]<=pixels ?
            (value[0]==pixels ? Result::Full : Result::Partial) : Result::Unavailable;
        marker={};
    }
    void invalidate() noexcept {
        std::scoped_lock lock(mutex);
        marker={};status=Result::Unavailable;
    }
};

PrivateReflectionCoverage::Result PrivateReflectionCoverage::result() const noexcept {
    if(!m_state) return Result::Unavailable;
    auto& state=*m_state;
    std::scoped_lock lock(state.mutex);
    if(state.marker) {
        const auto ready=state.fence_status(state.device,state.marker);
        if(ready==VK_SUCCESS) state.read_completed();
        else if(ready!=VK_NOT_READY) {state.marker={};state.status=Result::Unavailable;}
    }
    return state.status;
}

std::pair<VkQueryPool,PrivateReflectionCoverage> PrivateCameraGpuBatch::reflection_query(
    VkCommandBuffer command,VkExtent2D extent) {
    if(!m_api.precise_coverage_enabled || !m_api.create_query_pool || !m_api.destroy_query_pool ||
        !m_api.query_results || !m_api.fence_status || !recording_owned(command) ||
        !extent.width || !extent.height || m_reflection_coverage.scoped() || m_failed || m_retired ||
        m_completion_unknown) return {};
    auto state=std::make_shared<PrivateReflectionCoverage::State>();
    VkQueryPoolCreateInfo info{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
    info.queryType=VK_QUERY_TYPE_OCCLUSION;info.queryCount=1;
    if(m_api.create_query_pool(m_api.device,&info,nullptr,&state->pool)!=VK_SUCCESS || !state->pool) return {};
    state->command=command;state->device=m_api.device;
    state->query_results=m_api.query_results;state->fence_status=m_api.fence_status;
    state->pixels=uint64_t(extent.width)*extent.height;
    m_reflection_coverage.m_state=std::move(state);
    return {m_reflection_coverage.m_state->pool,m_reflection_coverage};
}

void PrivateCameraGpuBatch::accept_reflection_query(VkCommandBuffer command,const PrivateReflectionCoverage& coverage) noexcept {
    if(!coverage.m_state || coverage.m_state!=m_reflection_coverage.m_state || m_fences.empty() ||
        m_failed || m_retired || m_completion_unknown) return;
    auto& state=*m_reflection_coverage.m_state;
    std::scoped_lock lock(state.mutex);
    if(state.command!=command || state.accepted || state.marker || !state.pool) return;
    state.accepted=true;
    state.marker=m_fences.back();
    state.status=PrivateReflectionCoverage::Result::Pending;
}

void PrivateCameraGpuBatch::destroy_reflection_query() noexcept {
    if(auto state=std::move(m_reflection_coverage.m_state)) {
        std::scoped_lock lock(state->mutex);
        state->marker={};state->status=PrivateReflectionCoverage::Result::Unavailable;
        m_api.destroy_query_pool(m_api.device,state->pool,nullptr);
        state->pool={};
    }
}

PrivateCameraGpuBatch::~PrivateCameraGpuBatch() {
    // Owner must retain a sealed batch until collect() succeeds, or call
    // finish_device_shutdown() before destroying the device. If it violates
    // that contract, leak rather than free resources still used by the GPU.
    (void)collect();
    // A shared_ptr alone is not a completion fence. If an owner drops a live
    // batch, prevent the last borrower from freeing an in-flight allocation.
    if (!empty()) {
        for (auto& r : m_resources) if (r.updates.m_state) {
            std::scoped_lock lock(r.updates.m_state->mutex);
            r.updates.m_state->valid=false;r.updates.m_state->set={};
        }
        for (auto& r : m_resources) if (r.shared.m_state) {
            r.shared.m_state->completion_unknown = true;r.shared.m_state->release_owner();
        }
        for (auto& r : m_borrowed) if (r.m_state) {
            r.m_state->completion_unknown = true;r.m_state->release_owner();
        }
        for(auto& image:m_images) {image.m_state->completion_unknown=true;image.m_state->release();}
        // A capsule is metadata, not ownership. Invalidate it even when this
        // contract-violating drop must leak a GPU-in-use pipeline.
        for (auto& pipeline : m_pipelines) pipeline.m_state->pipeline = VK_NULL_HANDLE;
        if(m_reflection_coverage.m_state) m_reflection_coverage.m_state->invalidate();
    }
}

void PrivateCameraGpuBatch::destroy(Resource& r) noexcept {
    if (r.updates.m_state) {
        std::scoped_lock lock(r.updates.m_state->mutex);
        r.updates.m_state->valid=false;r.updates.m_state->set={};
        if (r.pool) m_api.destroy_pool(m_api.device,r.pool,nullptr);
    } else if (r.pool) m_api.destroy_pool(m_api.device, r.pool, nullptr);
    if(r.pipeline_layout) m_api.destroy_pipeline_layout(m_api.device,r.pipeline_layout,nullptr);
    if(r.descriptor_layout) m_api.destroy_descriptor_layout(m_api.device,r.descriptor_layout,nullptr);
    if (!r.shared.m_state) {
        if (r.buffer) m_api.destroy_buffer(m_api.device, r.buffer, nullptr);
        if (r.memory) m_api.free_memory(m_api.device, r.memory, nullptr);
    } else r.shared.m_state->release_owner();
    r = {};
}

void PrivateCameraGpuBatch::destroy_compute_pipelines() noexcept {
    for (const auto& owned : m_pipelines)
        if (const auto pipeline = owned.m_state->pipeline.exchange(VK_NULL_HANDLE))
            m_api.destroy_pipeline(m_api.device, pipeline, nullptr);
    m_pipelines.clear();
}

VkResult PrivateCameraGpuBatch::clone(VkDescriptorSet source_set, VkDescriptorSetLayout layout,
    std::span<const VkDescriptorSetLayoutBinding> layout_bindings,
    std::span<const CameraDescriptorElements> initialized_elements,
    uint32_t camera_binding, uint32_t camera_element,
    std::span<const uint32_t> dynamic_offsets, std::span<const std::byte> camera_bytes,
    VkDescriptorPoolCreateFlags source_pool_flags, PrivateCameraDescriptor& output) {
    const auto reject = [this](VkResult result) { m_failed = true; return result; };
    if (!m_api.valid() || m_sealed || m_retired || m_failed || source_set == VK_NULL_HANDLE ||
        layout == VK_NULL_HANDLE || camera_bytes.empty() || camera_bytes.size() % 4 != 0 ||
        camera_bytes.size() > kMaxBytes - m_bytes || m_resources.size() >= kMaxResources ||
        layout_bindings.empty() || layout_bindings.size() > 128 || initialized_elements.size() > 2048) {
        return reject(VK_ERROR_INITIALIZATION_FAILED);
    }
    if (source_pool_flags & ~(VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT |
        VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT)) return reject(VK_ERROR_FEATURE_NOT_PRESENT);
    std::map<uint32_t, VkDescriptorSetLayoutBinding> bindings;
    std::map<VkDescriptorType, uint32_t> counts;
    std::size_t dynamic_count{};
    std::size_t descriptor_count{};
    for (const auto& binding : layout_bindings) {
        if (!bindings.emplace(binding.binding, binding).second || binding.descriptorCount == 0 ||
            binding.descriptorCount > 65536 || binding.pImmutableSamplers != nullptr ||
            binding.descriptorType > VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT ||
            binding.descriptorType < VK_DESCRIPTOR_TYPE_SAMPLER) {
            return reject(VK_ERROR_FEATURE_NOT_PRESENT);
        }
        counts[binding.descriptorType] += binding.descriptorCount;
        descriptor_count += binding.descriptorCount;
        if (descriptor_count > 65536) return reject(VK_ERROR_FEATURE_NOT_PRESENT);
        if (dynamic(binding.descriptorType)) dynamic_count += binding.descriptorCount;
    }
    const auto camera = bindings.find(camera_binding);
    if (camera == bindings.end() || camera_element >= camera->second.descriptorCount ||
        !buffer_descriptor(camera->second.descriptorType) || dynamic_count != dynamic_offsets.size()) {
        return reject(VK_ERROR_INITIALIZATION_FAILED);
    }
    if ((camera->second.descriptorType == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER ||
         camera->second.descriptorType == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC) && camera_bytes.size() > 16384) {
        // Portable minimum maxUniformBufferRange. The captured S_PASS is 4096.
        return reject(VK_ERROR_FEATURE_NOT_PRESENT);
    }
    std::map<uint32_t, std::vector<std::pair<uint32_t, uint32_t>>> intervals;
    bool camera_initialized{};
    for (const auto& elements : initialized_elements) {
        const auto binding = bindings.find(elements.binding);
        if (binding == bindings.end() || elements.count == 0 ||
            elements.first_element >= binding->second.descriptorCount ||
            elements.count > binding->second.descriptorCount - elements.first_element) {
            return reject(VK_ERROR_INITIALIZATION_FAILED);
        }
        auto& prior = intervals[elements.binding];
        const auto end = elements.first_element + elements.count;
        for (const auto& [first, last] : prior) {
            if (elements.first_element < last && first < end) {
                return reject(VK_ERROR_INITIALIZATION_FAILED);
            }
        }
        prior.emplace_back(elements.first_element, end);
        camera_initialized |= elements.binding == camera_binding &&
            camera_element >= elements.first_element && camera_element < end;
    }
    if (!camera_initialized) return reject(VK_ERROR_INITIALIZATION_FAILED);

    PrivateCameraDescriptor prepared{};
    prepared.dynamic_offsets.assign(dynamic_offsets.begin(), dynamic_offsets.end());
    std::size_t index{};
    for (const auto& [number, binding] : bindings) {
        if (dynamic(binding.descriptorType)) {
            if (number == camera_binding) prepared.dynamic_offsets[index + camera_element] = 0;
            index += binding.descriptorCount;
        }
    }
    // Finish all growing CPU containers before owning any Vulkan allocation.
    // A C++ allocation failure must not orphan a partially built GPU clone.
    m_resources.reserve(m_resources.size() + 1);
    std::vector<VkDescriptorPoolSize> sizes;
    sizes.reserve(counts.size());
    for (const auto& [type, count] : counts) sizes.push_back({type, count});
    std::vector<VkCopyDescriptorSet> copies;
    copies.reserve(initialized_elements.size());
    for (const auto& elements : initialized_elements) {
        VkCopyDescriptorSet copy{VK_STRUCTURE_TYPE_COPY_DESCRIPTOR_SET};
        copy.srcSet = source_set;
        copy.srcBinding = copy.dstBinding = elements.binding;
        copy.srcArrayElement = copy.dstArrayElement = elements.first_element;
        copy.descriptorCount = elements.count;
        copies.push_back(copy);
    }
    Resource resource{};
    const auto fail = [&](VkResult result) { destroy(resource); return reject(result); };
    const bool uniform = camera->second.descriptorType == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER ||
        camera->second.descriptorType == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
    auto result=host_buffer(camera_bytes,uniform ? VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT : VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,resource);
    if(result!=VK_SUCCESS) return fail(result);

    VkDescriptorPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    // Copy rules depend on the SOURCE POOL, even when the layout itself has
    // no update-after-bind bindings. VUID-VkCopyDescriptorSet-srcSet-01920.
    pool_info.flags = source_pool_flags & VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT;
    pool_info.maxSets = 1;
    pool_info.poolSizeCount = static_cast<uint32_t>(sizes.size());
    pool_info.pPoolSizes = sizes.data();
    result = m_api.create_pool(m_api.device, &pool_info, nullptr, &resource.pool);
    if (result != VK_SUCCESS) return fail(result);
    VkDescriptorSetAllocateInfo set_info{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    set_info.descriptorPool = resource.pool;
    set_info.descriptorSetCount = 1;
    set_info.pSetLayouts = &layout;
    result = m_api.allocate_sets(m_api.device, &set_info, &prepared.set);
    if (result != VK_SUCCESS) return fail(result);
    try { resource.updates.m_state=std::make_shared<PrivateCameraDescriptorLease::State>(); }
    catch (...) { return fail(VK_ERROR_OUT_OF_HOST_MEMORY); }
    resource.updates.m_state->api=m_api;resource.updates.m_state->set=prepared.set;
    resource.updates.m_state->source=source_set;resource.updates.m_state->layout=layout;
    try {
        resource.updates.m_state->protected_bindings.push_back({camera_binding,camera_element,resource.buffer,camera_bytes.size(),{}});
        for (const auto& [number,binding]:bindings) {
            resource.updates.m_state->descriptor_counts.emplace(number,binding.descriptorCount);
            resource.updates.m_state->descriptor_types.emplace(number,binding.descriptorType);
        }
        resource.updates.m_state->initialized.assign(initialized_elements.begin(),initialized_elements.end());
    }
    catch (...) {return fail(VK_ERROR_OUT_OF_HOST_MEMORY);}
    prepared.updates=resource.updates;
    for (auto& copy : copies) copy.dstSet = prepared.set;
    // Vulkan processes writes BEFORE copies in one call. Copy originals first
    // in a separate call, then redirect the camera, or the copy undoes it.
    m_api.update_sets(m_api.device, 0, nullptr, static_cast<uint32_t>(copies.size()), copies.data());
    VkDescriptorBufferInfo camera_info{resource.buffer, 0, camera_bytes.size()};
    VkWriteDescriptorSet write_info{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    write_info.dstSet = prepared.set;
    write_info.dstBinding = camera_binding;
    write_info.dstArrayElement = camera_element;
    write_info.descriptorCount = 1;
    write_info.descriptorType = camera->second.descriptorType;
    write_info.pBufferInfo = &camera_info;
    m_api.update_sets(m_api.device, 1, &write_info, 0, nullptr);
    prepared.buffer = resource.buffer;
    m_resources.push_back(resource);
    m_bytes += camera_bytes.size();
    output = std::move(prepared);
    return VK_SUCCESS;
}

VkResult PrivateCameraGpuBatch::host_buffer(std::span<const std::byte> camera_bytes, VkBufferUsageFlags usage,
    Resource& resource) {
    // Keep only the host-upload shapes consumed by eye verification.
    if(usage==VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT &&
        (camera_bytes.size()==48 || camera_bytes.size()==192 || camera_bytes.size()==560 ||
        camera_bytes.size()==320 || camera_bytes.size()==128*144 || camera_bytes.size()==1840 || camera_bytes.size()==4096 || camera_bytes.size()==kReflectionProbeBytes)) {
        resource.uploaded=std::make_shared<const std::vector<std::byte>>(camera_bytes.begin(),camera_bytes.end());
        camera_bytes=*resource.uploaded;
    }
    VkBufferCreateInfo buffer_info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    buffer_info.size = camera_bytes.size();
    buffer_info.usage = usage | VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    buffer_info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    resource.size = buffer_info.size; resource.usage = buffer_info.usage;
    auto result = m_api.create_buffer(m_api.device, &buffer_info, nullptr, &resource.buffer);
    if (result != VK_SUCCESS) return result;
    VkMemoryRequirements requirements{};
    m_api.buffer_requirements(m_api.device, resource.buffer, &requirements);
    uint32_t memory_type = UINT32_MAX;
    for (uint32_t i{}; i < m_api.memory_properties.memoryTypeCount; ++i) {
        const auto flags = m_api.memory_properties.memoryTypes[i].propertyFlags;
        if ((requirements.memoryTypeBits & (1U << i)) && (flags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)) {
            if (memory_type == UINT32_MAX || (flags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) memory_type = i;
            if (flags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) break;
        }
    }
    if (memory_type == UINT32_MAX || requirements.size < camera_bytes.size()) {
        return VK_ERROR_FEATURE_NOT_PRESENT;
    }
    VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    allocate.allocationSize = requirements.size;
    resource.memory_size = requirements.size;
    allocate.memoryTypeIndex = memory_type;
    result = m_api.allocate_memory(m_api.device, &allocate, nullptr, &resource.memory);
    if (result != VK_SUCCESS) return result;
    result = m_api.bind_memory(m_api.device, resource.buffer, resource.memory, 0);
    if (result != VK_SUCCESS) return result;
    void* mapped{};
    result = m_api.map_memory(m_api.device, resource.memory, 0, VK_WHOLE_SIZE, 0, &mapped);
    if (result != VK_SUCCESS) return result;
    if(!mapped) {m_api.unmap_memory(m_api.device,resource.memory);return VK_ERROR_MEMORY_MAP_FAILED;}
    std::memcpy(mapped, camera_bytes.data(), camera_bytes.size());
    if (!(m_api.memory_properties.memoryTypes[memory_type].propertyFlags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) {
        // Flush the whole allocation from zero: valid for every atom size and
        // for a buffer size that is not an atom-size multiple.
        VkMappedMemoryRange range{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE};
        range.memory = resource.memory;
        range.size = VK_WHOLE_SIZE;
        result = m_api.flush_memory(m_api.device, 1, &range);
    }
    m_api.unmap_memory(m_api.device, resource.memory);
    if (result != VK_SUCCESS) return result;
    return VK_SUCCESS;
}

VkResult PrivateCameraGpuBatch::upload_uniform(std::span<const std::byte> bytes,VkBuffer& output) {
    // The compact compute and full graphics probe arrays exceed the portable minimum.
    const bool large_probe=(bytes.size()==kReflectionProbeBytes || bytes.size()==128*144) && bytes.size()<=m_api.limits.maxUniformBufferRange;
    if(!m_api.valid() || m_sealed || m_retired || m_failed || bytes.empty() || (bytes.size()>16384 && !large_probe) ||
        bytes.size()%4 || bytes.size()>kMaxBytes-m_bytes || m_resources.size()>=kMaxResources)
        return VK_ERROR_INITIALIZATION_FAILED;
    m_resources.reserve(m_resources.size()+1);
    Resource resource;
    const auto result=host_buffer(bytes,VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,resource);
    if(result!=VK_SUCCESS) {destroy(resource);return result;}
    m_resources.push_back(resource);m_bytes+=bytes.size();output=resource.buffer;
    return VK_SUCCESS;
}

VkResult PrivateCameraGpuBatch::storage(VkDeviceSize size, VkBuffer& output) {
    return gpu_buffer(size,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,output);
}
VkResult PrivateCameraGpuBatch::uniform_storage(VkDeviceSize size, VkBuffer& output) {
    if(size>16384) return VK_ERROR_INITIALIZATION_FAILED; // Vulkan's minimum maxUniformBufferRange
    return gpu_buffer(size,VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,output);
}

VkResult PrivateCameraGpuBatch::compute_pipeline(VkPipelineLayout layout,
    std::span<const uint32_t> words,VkPipeline& output) noexcept {
    return create_private_pipeline(layout,words,nullptr,{},output);
}

VkResult PrivateCameraGpuBatch::graphics_fragment_pipeline(const VkGraphicsPipelineCreateInfo& original,
    VkShaderModule native_fragment,std::span<const uint32_t> words,VkPipeline& output) noexcept {
    if(original.sType!=VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO || original.pNext || original.flags ||
        original.subpass || original.basePipelineHandle || !original.renderPass ||
        original.stageCount!=2 || !original.pStages || !native_fragment) return VK_ERROR_INITIALIZATION_FAILED;
    bool vertex{}, fragment{};
    for(uint32_t i{};i<original.stageCount;++i) {
        const auto& stage=original.pStages[i];
        if(stage.sType!=VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO || stage.flags || stage.pNext ||
            stage.pSpecializationInfo || !stage.module || !stage.pName || std::strcmp(stage.pName,"main"))
            return VK_ERROR_INITIALIZATION_FAILED;
        if(stage.stage==VK_SHADER_STAGE_VERTEX_BIT) vertex=true;
        else if(stage.stage==VK_SHADER_STAGE_FRAGMENT_BIT && stage.module==native_fragment) fragment=true;
        else return VK_ERROR_INITIALIZATION_FAILED;
    }
    if(!vertex || !fragment) return VK_ERROR_INITIALIZATION_FAILED;
    return create_private_pipeline(original.layout,words,&original,native_fragment,output);
}

VkResult PrivateCameraGpuBatch::reflection_pipeline(const PrivateReflectionPipelineRecipe& recipe,VkPipelineLayout layout,
    VkRenderPass pass,std::span<const uint32_t> vertex,std::span<const uint32_t> fragment,VkPipeline& output) noexcept {
    if(m_failed || m_sealed || m_retired || m_completion_unknown || !m_api.valid() || !m_api.create_shader_module ||
        !m_api.destroy_shader_module || !layout || !pass || vertex.size()!=353 || vertex[0]!=0x07230203u)
        return VK_ERROR_INITIALIZATION_FAILED;
    VkShaderModule module{};
    VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    info.codeSize=vertex.size_bytes();info.pCode=vertex.data();
    const auto result=m_api.create_shader_module(m_api.device,&info,nullptr,&module);
    if(result!=VK_SUCCESS) return result;
    if(!module) return VK_ERROR_INITIALIZATION_FAILED;
    const auto created=recipe.with_info(layout,pass,module,VK_NULL_HANDLE,[&](const VkGraphicsPipelineCreateInfo& graphics){
        // The empty fragment slot is populated with our own module before the driver is called.
        return create_private_pipeline(layout,fragment,&graphics,VK_NULL_HANDLE,output);
    });
    m_api.destroy_shader_module(m_api.device,module,nullptr);
    return created;
}

VkResult PrivateCameraGpuBatch::create_private_pipeline(VkPipelineLayout layout,std::span<const uint32_t> words,
    const VkGraphicsPipelineCreateInfo* graphics,VkShaderModule native_fragment,VkPipeline& output) noexcept try {
    if ((graphics ? (!m_api.valid() || !m_api.create_graphics_pipelines || !m_api.create_shader_module ||
            !m_api.destroy_shader_module || !m_api.destroy_pipeline) : !m_api.compute_valid()) ||
        m_sealed || m_retired || m_failed || m_completion_unknown ||
        !layout || words.size() < 5 || words.size() > std::numeric_limits<size_t>::max() / sizeof(uint32_t) ||
        words[0] != 0x07230203U || !words[3] || words[4]) return VK_ERROR_INITIALIZATION_FAILED;
    if (m_pipelines.size() >= kMaxComputePipelines) return VK_ERROR_OUT_OF_HOST_MEMORY;
    // Reserve before Vulkan creates anything: bookkeeping cannot orphan a
    // successfully created pipeline on a host allocation failure.
    m_pipelines.reserve(m_pipelines.size() + 1);
    PrivateCameraSharedPipeline prepared;
    prepared.m_state = std::make_shared<PrivateCameraSharedPipeline::State>();
    auto& state = *prepared.m_state;
    state.device = m_api.device;
    state.layout = layout;
    state.bind_point=graphics ? VK_PIPELINE_BIND_POINT_GRAPHICS : VK_PIPELINE_BIND_POINT_COMPUTE;
    state.words.assign(words.begin(), words.end());
    struct Pending {
        const PrivateCameraGpuDispatch& api;
        VkShaderModule shader{};
        VkPipeline pipeline{};
        ~Pending() {
            // vkCreateComputePipelines can return non-null outputs on failure.
            if (pipeline) api.destroy_pipeline(api.device, pipeline, nullptr);
            if (shader) api.destroy_shader_module(api.device, shader, nullptr);
        }
    } pending{m_api};
    VkShaderModuleCreateInfo shader_info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    shader_info.codeSize = state.words.size() * sizeof(uint32_t);
    shader_info.pCode = state.words.data();
    VkShaderModule shader{};
    auto result = m_api.create_shader_module(m_api.device, &shader_info, nullptr, &shader);
    if (result != VK_SUCCESS) return result; // Failed module outputs are undefined.
    pending.shader = shader;
    if (!shader) return VK_ERROR_INITIALIZATION_FAILED;
    VkComputePipelineCreateInfo info{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    info.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    info.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    info.stage.module = shader;
    info.stage.pName = "main";
    info.layout = layout;
    info.basePipelineIndex = -1;
    if(graphics) {
        VkPipelineShaderStageCreateInfo stages[]{graphics->pStages[0],graphics->pStages[1]};
        for(auto& stage:stages)
            if(stage.stage==VK_SHADER_STAGE_FRAGMENT_BIT && stage.module==native_fragment) stage.module=shader;
        auto clone=*graphics;clone.pStages=stages;clone.basePipelineIndex=-1;
        result=m_api.create_graphics_pipelines(m_api.device,VK_NULL_HANDLE,1,&clone,nullptr,&pending.pipeline);
    } else {
        result=m_api.create_compute_pipelines(m_api.device,VK_NULL_HANDLE,1,&info,nullptr,&pending.pipeline);
    }
    if (result != VK_SUCCESS) return result;
    if (!pending.pipeline) return VK_ERROR_INITIALIZATION_FAILED;
    const auto generation = issue_pipeline_generation();
    if (!generation) return VK_ERROR_TOO_MANY_OBJECTS;
    state.generation = generation;
    state.pipeline = pending.pipeline;
    m_pipelines.push_back(prepared);
    output = pending.pipeline;
    pending.pipeline = VK_NULL_HANDLE;
    return VK_SUCCESS;
} catch (...) { return VK_ERROR_OUT_OF_HOST_MEMORY; }

uint64_t PrivateCameraGpuBatch::pipeline_generation(VkPipeline pipeline) const noexcept {
    const auto allocation = share_pipeline(pipeline).allocation();
    return allocation ? allocation->generation : 0;
}

PrivateCameraSharedPipeline PrivateCameraGpuBatch::share_pipeline(VkPipeline pipeline) const noexcept {
    if (!pipeline) return {};
    const auto owned = std::find_if(m_pipelines.begin(), m_pipelines.end(),
        [pipeline](const auto& value) { return value.m_state->pipeline.load() == pipeline; });
    return owned == m_pipelines.end() ? PrivateCameraSharedPipeline{} : *owned;
}

VkResult PrivateCameraGpuBatch::gpu_buffer(VkDeviceSize size, VkBufferUsageFlags usage, VkBuffer& output) {
    const auto reject = [this](VkResult r) { m_failed = true; return r; };
    if (!m_api.valid() || m_sealed || m_retired || m_failed || !size || size%4 ||
        size > kMaxBytes-m_bytes || m_resources.size() >= kMaxResources) return reject(VK_ERROR_INITIALIZATION_FAILED);
    m_resources.reserve(m_resources.size()+1);
    Resource r;
    r.size = size;
    r.usage = usage | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    const auto fail = [&](VkResult result) { destroy(r); return reject(result); };
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO}; bi.size = size; bi.usage = r.usage;
    bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    auto result = m_api.create_buffer(m_api.device,&bi,nullptr,&r.buffer);
    if (result != VK_SUCCESS) return fail(result);
    VkMemoryRequirements req{}; m_api.buffer_requirements(m_api.device,r.buffer,&req);
    uint32_t selected = UINT32_MAX;
    for (uint32_t i=0;i<m_api.memory_properties.memoryTypeCount;++i) if (req.memoryTypeBits & (1u<<i)) {
        if (selected == UINT32_MAX) selected = i;
        if (m_api.memory_properties.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) { selected=i; break; }
    }
    if (selected == UINT32_MAX || req.size < size) return fail(VK_ERROR_FEATURE_NOT_PRESENT);
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO}; ai.allocationSize=req.size; ai.memoryTypeIndex=selected;
    r.memory_size=req.size;
    result=m_api.allocate_memory(m_api.device,&ai,nullptr,&r.memory);
    if (result != VK_SUCCESS) return fail(result);
    result=m_api.bind_memory(m_api.device,r.buffer,r.memory,0);
    if (result != VK_SUCCESS) return fail(result);
    m_resources.push_back(r); m_bytes+=static_cast<size_t>(size); output=r.buffer;
    return VK_SUCCESS;
}

PrivateCameraSharedBuffer PrivateCameraGpuBatch::share(VkBuffer buffer) {
    if (m_sealed || m_failed || m_retired || !buffer) return {};
    const auto r = std::find_if(m_resources.begin(), m_resources.end(),
        [&](const auto& r) { return r.buffer == buffer; });
    if (r == m_resources.end() || !r->memory || !r->size) return {};
    if (!r->shared.m_state) {
        auto state = std::make_shared<PrivateCameraSharedBuffer::State>();
        state->api = m_api; state->buffer = r->buffer; state->memory = r->memory;
        state->size = r->size; state->memory_size = r->memory_size; state->usage = r->usage;
        state->uploaded=r->uploaded;
        r->shared.m_state = std::move(state);
    }
    return r->shared;
}

bool PrivateCameraGpuBatch::retain(std::span<const PrivateCameraSharedBuffer> buffers) {
    if (!m_api.valid() || m_sealed || m_failed || m_retired || buffers.empty() || buffers.size()>kMaxResources) return false;
    std::vector<PrivateCameraSharedBuffer> added;
    size_t bytes{};
    for (const auto& b:buffers) {
        if (!b.m_state || b.m_state->api.device!=m_api.device || !b || b.m_state->completion_unknown.load()) return false;
        if (std::any_of(m_borrowed.begin(),m_borrowed.end(),[&](const auto& p){return p.m_state==b.m_state;}) ||
            std::any_of(added.begin(),added.end(),[&](const auto& p){return p.m_state==b.m_state;})) continue;
        if (b.size()>kMaxBytes-m_borrowed_bytes-bytes || m_borrowed.size()+added.size()>=kMaxResources) return false;
        added.push_back(b);bytes+=static_cast<size_t>(b.size());
    }
    m_borrowed.reserve(m_borrowed.size()+added.size());
    size_t pinned{};
    for (const auto& b:added) {
        if (!b.m_state->retain_owner()) {
            for (size_t i{};i<pinned;++i) added[i].m_state->release_owner();
            return false;
        }
        ++pinned;
    }
    m_borrowed.insert(m_borrowed.end(),added.begin(),added.end());m_borrowed_bytes+=bytes;
    return true;
}

VkResult PrivateCameraGpuBatch::clone_buffers(VkDescriptorSet source, VkDescriptorSetLayout layout,
    std::span<const VkDescriptorSetLayoutBinding> layout_bindings,
    std::span<const CameraDescriptorElements> initialized, std::span<const uint32_t> offsets,
    std::span<const PrivateCameraBufferBinding> replacements,
    VkDescriptorPoolCreateFlags flags, PrivateCameraDescriptor& output) {
    const auto reject = [this](VkResult r) { m_failed=true; return r; };
    if (!m_api.valid() || m_sealed || m_retired || m_failed || !source || !layout ||
        m_resources.size()>=kMaxResources || layout_bindings.empty() || layout_bindings.size()>128 ||
        initialized.size()>2048 || replacements.empty() || replacements.size()>128 ||
        (flags & ~(VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT | VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT)))
        return reject(VK_ERROR_INITIALIZATION_FAILED);
    std::map<uint32_t,VkDescriptorSetLayoutBinding> bindings;
    std::map<VkDescriptorType,uint32_t> counts;
    size_t total{}, dynamic_count{};
    for (const auto& b : layout_bindings) {
        total+=b.descriptorCount;
        if (!bindings.emplace(b.binding,b).second || !b.descriptorCount || total>65536 || b.pImmutableSamplers ||
            b.descriptorType<VK_DESCRIPTOR_TYPE_SAMPLER || b.descriptorType>VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT)
            return reject(VK_ERROR_FEATURE_NOT_PRESENT);
        counts[b.descriptorType]+=b.descriptorCount;
        if (dynamic(b.descriptorType)) dynamic_count+=b.descriptorCount;
    }
    if (dynamic_count!=offsets.size()) return reject(VK_ERROR_INITIALIZATION_FAILED);
    std::map<uint32_t,std::vector<std::pair<uint32_t,uint32_t>>> ranges;
    std::vector<VkCopyDescriptorSet> copies; copies.reserve(initialized.size());
    for (const auto& e : initialized) {
        const auto b=bindings.find(e.binding);
        if (b==bindings.end() || !e.count || e.first_element>=b->second.descriptorCount ||
            e.count>b->second.descriptorCount-e.first_element) return reject(VK_ERROR_INITIALIZATION_FAILED);
        const auto end=e.first_element+e.count;
        for (const auto& [first,last] : ranges[e.binding])
            if (first<end && e.first_element<last) return reject(VK_ERROR_INITIALIZATION_FAILED);
        ranges[e.binding].emplace_back(e.first_element,end);
        VkCopyDescriptorSet c{VK_STRUCTURE_TYPE_COPY_DESCRIPTOR_SET}; c.srcSet=source;
        c.srcBinding=c.dstBinding=e.binding; c.srcArrayElement=c.dstArrayElement=e.first_element;
        c.descriptorCount=e.count; copies.push_back(c);
    }
    PrivateCameraDescriptor prepared; prepared.dynamic_offsets.assign(offsets.begin(),offsets.end());
    std::map<std::pair<uint32_t,uint32_t>,bool> unique;
    std::vector<VkDescriptorBufferInfo> infos; infos.reserve(replacements.size());
    std::vector<VkWriteDescriptorSet> writes; writes.reserve(replacements.size());
    std::vector<PrivateCameraSharedBuffer> retained;
    size_t retained_bytes{};
    for (const auto& r : replacements) {
        const auto b=bindings.find(r.binding);
        const auto owned=std::find_if(m_resources.begin(),m_resources.end(),[&](const auto& x){return x.buffer==r.buffer && r.buffer;});
        const auto shared = r.shared.m_state;
        if (shared && (!shared->buffer || shared->buffer != r.buffer || shared->api.device != m_api.device ||
            shared->completion_unknown.load())) return reject(VK_ERROR_INITIALIZATION_FAILED);
        const auto size = owned != m_resources.end() ? owned->size : shared ? shared->size : 0;
        const auto usage = owned != m_resources.end() ? owned->usage : shared ? shared->usage : 0;
        if (b==bindings.end() || !buffer_descriptor(b->second.descriptorType) || r.element>=b->second.descriptorCount ||
            !unique.emplace(std::pair(r.binding,r.element),true).second || !r.range ||
            r.range>size || !std::any_of(ranges[r.binding].begin(),ranges[r.binding].end(),
                [&](const auto& v){return r.element>=v.first && r.element<v.second;})) return reject(VK_ERROR_INITIALIZATION_FAILED);
        const bool uniform=b->second.descriptorType==VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER ||
            b->second.descriptorType==VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
        if (!(usage & (uniform ? VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT : VK_BUFFER_USAGE_STORAGE_BUFFER_BIT)) ||
            (uniform && r.range>16384 && !(r.binding==54 && !r.element && r.range==128*144 &&
                r.range<=m_api.limits.maxUniformBufferRange))) return reject(VK_ERROR_FEATURE_NOT_PRESENT);
        if (owned == m_resources.end() &&
            std::none_of(m_borrowed.begin(), m_borrowed.end(), [&](const auto& p) { return p.m_state == shared; }) &&
            std::none_of(retained.begin(), retained.end(), [&](const auto& p) { return p.m_state == shared; })) {
            if (size > kMaxBytes - m_borrowed_bytes - retained_bytes ||
                m_borrowed.size() + retained.size() >= kMaxResources) return reject(VK_ERROR_OUT_OF_HOST_MEMORY);
            retained.push_back(r.shared); retained_bytes += static_cast<size_t>(size);
        }
        if (dynamic(b->second.descriptorType)) {
            size_t at{};
            for (const auto& [number,v] : bindings) if (number<r.binding && dynamic(v.descriptorType)) at+=v.descriptorCount;
            prepared.dynamic_offsets[at+r.element]=0;
        }
        infos.push_back({r.buffer,0,r.range});
        VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}; w.dstBinding=r.binding;
        w.dstArrayElement=r.element; w.descriptorCount=1; w.descriptorType=b->second.descriptorType;
        w.pBufferInfo=&infos.back(); writes.push_back(w);
    }
    m_resources.reserve(m_resources.size()+1);
    m_borrowed.reserve(m_borrowed.size()+retained.size());
    struct BorrowedOwners {
        const std::vector<PrivateCameraSharedBuffer>& buffers;
        size_t count{};
        ~BorrowedOwners() { for (size_t i{};i<count;++i) buffers[i].m_state->release_owner(); }
    } pins{retained};
    // Pin before creating ANY descriptor containing the shared VkBuffer.
    // Metadata tokens alone must not resurrect an allocation retired by its
    // last GPU owner while this clone was being validated.
    for (const auto& buffer : retained) {
        if (!buffer.m_state->retain_owner()) return reject(VK_ERROR_INITIALIZATION_FAILED);
        ++pins.count;
    }
    std::vector<VkDescriptorPoolSize> sizes; sizes.reserve(counts.size());
    for (const auto& [type,count] : counts) sizes.push_back({type,count});
    Resource resource;
    const auto fail=[&](VkResult r){destroy(resource);return reject(r);};
    VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pi.flags=flags & VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT; pi.maxSets=1;
    pi.poolSizeCount=static_cast<uint32_t>(sizes.size()); pi.pPoolSizes=sizes.data();
    auto result=m_api.create_pool(m_api.device,&pi,nullptr,&resource.pool);
    if (result!=VK_SUCCESS) return fail(result);
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool=resource.pool; ai.descriptorSetCount=1; ai.pSetLayouts=&layout;
    result=m_api.allocate_sets(m_api.device,&ai,&prepared.set);
    if (result!=VK_SUCCESS) return fail(result);
    try { resource.updates.m_state=std::make_shared<PrivateCameraDescriptorLease::State>(); }
    catch (...) { return fail(VK_ERROR_OUT_OF_HOST_MEMORY); }
    resource.updates.m_state->api=m_api;resource.updates.m_state->set=prepared.set;
    resource.updates.m_state->source=source;resource.updates.m_state->layout=layout;
    try {
        resource.updates.m_state->original_offsets.assign(offsets.begin(),offsets.end());
        resource.updates.m_state->private_offsets=prepared.dynamic_offsets;
        for (const auto& r:replacements) resource.updates.m_state->protected_bindings.push_back({r.binding,r.element,r.buffer,r.range,{}});
        for (const auto& [number,binding]:bindings) {
            resource.updates.m_state->descriptor_counts.emplace(number,binding.descriptorCount);
            resource.updates.m_state->descriptor_types.emplace(number,binding.descriptorType);
        }
        resource.updates.m_state->initialized.assign(initialized.begin(),initialized.end());
    }
    catch (...) {return fail(VK_ERROR_OUT_OF_HOST_MEMORY);}
    prepared.updates=resource.updates;
    for (auto& c : copies) c.dstSet=prepared.set;
    for (auto& w : writes) w.dstSet=prepared.set;
    m_api.update_sets(m_api.device,0,nullptr,static_cast<uint32_t>(copies.size()),copies.data());
    m_api.update_sets(m_api.device,static_cast<uint32_t>(writes.size()),writes.data(),0,nullptr);
    m_resources.push_back(resource);
    m_borrowed.insert(m_borrowed.end(), retained.begin(), retained.end());
    pins.count=0;
    m_borrowed_bytes += retained_bytes;
    output=std::move(prepared); return VK_SUCCESS;
}

VkResult PrivateCameraGpuBatch::reflection_descriptor_set(std::span<const VkDescriptorImageInfo,133> images,
    std::span<const VkDescriptorBufferInfo,5> buffers,ReflectionSet& output) noexcept try {
    constexpr uint32_t slots[]{4,5,6,7,8,9,24,25,52,53,54};
    const auto& l=m_api.limits;
    if(!m_api.valid() || m_failed || m_retired || m_sealed || m_resources.size()>=kMaxResources ||
        !m_api.descriptor_layout_support || !m_api.create_descriptor_layout || !m_api.destroy_descriptor_layout ||
        !m_api.create_pipeline_layout || !m_api.destroy_pipeline_layout || !l.maxBoundDescriptorSets ||
        l.maxPerStageDescriptorSamplers<images.size() || l.maxDescriptorSetSamplers<images.size() ||
        l.maxPerStageDescriptorSampledImages<images.size() || l.maxDescriptorSetSampledImages<images.size() ||
        l.maxPerStageDescriptorStorageBuffers<2 || l.maxDescriptorSetStorageBuffers<2 ||
        l.maxPerStageDescriptorUniformBuffers<3 || l.maxDescriptorSetUniformBuffers<3 ||
        l.maxPerStageResources<images.size()+buffers.size()) return VK_ERROR_FEATURE_NOT_PRESENT;
    for(const auto& i:images)
        if(!i.imageView || !i.sampler || (i.imageLayout!=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL &&
            i.imageLayout!=VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL &&
            i.imageLayout!=VK_IMAGE_LAYOUT_GENERAL)) return VK_ERROR_INITIALIZATION_FAILED;
    for(size_t n{};n<buffers.size();++n) {
        const auto& b=buffers[n];const auto alignment=n<2 ? l.minStorageBufferOffsetAlignment : l.minUniformBufferOffsetAlignment;
        const auto limit=n<2 ? l.maxStorageBufferRange : l.maxUniformBufferRange;
        if(!b.buffer || !b.range || b.range>limit || !alignment || b.offset%alignment ||
            b.range>UINT64_MAX-b.offset) return VK_ERROR_INITIALIZATION_FAILED;
    }
    std::array<VkDescriptorSetLayoutBinding,std::size(slots)> bindings{};
    for(size_t n{};n<bindings.size();++n) bindings[n]={slots[n],n<6 ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER :
        n<8 ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER : VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
        n==0 ? 128u : 1u,VK_SHADER_STAGE_FRAGMENT_BIT,nullptr};
    VkDescriptorSetLayoutCreateInfo layout{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    layout.bindingCount=uint32_t(bindings.size());layout.pBindings=bindings.data();
    VkDescriptorSetLayoutSupport support{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_SUPPORT};
    m_api.descriptor_layout_support(m_api.device,&layout,&support);
    if(!support.supported) return VK_ERROR_FEATURE_NOT_PRESENT;
    m_resources.reserve(m_resources.size()+1);
    Resource resource;
    const auto fail=[&](VkResult result){destroy(resource); return result;};
    auto result=m_api.create_descriptor_layout(m_api.device,&layout,nullptr,&resource.descriptor_layout);
    if(result!=VK_SUCCESS) return fail(result);
    VkPipelineLayoutCreateInfo pipeline{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pipeline.setLayoutCount=1;pipeline.pSetLayouts=&resource.descriptor_layout;
    result=m_api.create_pipeline_layout(m_api.device,&pipeline,nullptr,&resource.pipeline_layout);
    if(result!=VK_SUCCESS) return fail(result);
    constexpr VkDescriptorPoolSize sizes[]{{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,133},
        {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,2},{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,3}};
    VkDescriptorPoolCreateInfo pool{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pool.maxSets=1;pool.poolSizeCount=uint32_t(std::size(sizes));pool.pPoolSizes=sizes;
    result=m_api.create_pool(m_api.device,&pool,nullptr,&resource.pool);
    if(result!=VK_SUCCESS) return fail(result);
    VkDescriptorSetAllocateInfo allocate{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    allocate.descriptorPool=resource.pool;allocate.descriptorSetCount=1;allocate.pSetLayouts=&resource.descriptor_layout;
    VkDescriptorSet set{};
    result=m_api.allocate_sets(m_api.device,&allocate,&set);
    if(result!=VK_SUCCESS) return fail(result);
    std::array<VkWriteDescriptorSet,std::size(slots)> writes{};
    size_t image{},buffer{};
    for(size_t n{};n<writes.size();++n) {
        auto& w=writes[n];w.sType=VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;w.dstSet=set;w.dstBinding=slots[n];
        w.descriptorType=bindings[n].descriptorType;w.descriptorCount=bindings[n].descriptorCount;
        if(n<6) {w.pImageInfo=images.data()+image;image+=w.descriptorCount;}
        else w.pBufferInfo=buffers.data()+buffer++;
    }
    m_api.update_sets(m_api.device,uint32_t(writes.size()),writes.data(),0,nullptr);
    m_resources.push_back(resource);output={set,resource.pipeline_layout};
    return VK_SUCCESS;
} catch(...) {return VK_ERROR_OUT_OF_HOST_MEMORY;}

bool PrivateCameraGpuBatch::seal() noexcept {
    if (!m_api.valid() || m_failed || m_sealed || m_retired || empty() ||
        (m_packed_recording && !m_packed_closed) ||
        std::any_of(m_owned_commands.begin(),m_owned_commands.end(),[](const auto& c){return !c.ended;})) return false;
    m_sealed = true;
    return true;
}

bool PrivateCameraGpuBatch::owns_draw_descriptor(const PrivateCameraDescriptor& descriptor,VkDescriptorSet source,
    VkDescriptorSetLayout layout,std::span<const uint32_t> original_offsets,
    std::span<const PrivateCameraBufferBinding> buffers) const noexcept {
    if(m_retired || m_failed || m_completion_unknown || !descriptor.set || buffers.empty() ||
        !descriptor.updates.matches(source,layout,buffers)) return false;
    const auto& state=descriptor.updates.m_state;
    if(!std::any_of(m_resources.begin(),m_resources.end(),[&](const auto& r){return r.updates.m_state==state;})) return false;
    std::scoped_lock lock(state->mutex);
    return state->valid && state->set==descriptor.set && state->private_offsets==descriptor.dynamic_offsets &&
        std::ranges::equal(state->original_offsets,original_offsets);
}

VkCommandBuffer PrivateCameraGpuBatch::begin_owned(VkQueue queue,uint32_t family,
    const VkCommandBufferInheritanceInfo* inheritance) noexcept try {
    if(m_failed || m_sealed || m_retired || m_completion_unknown || !queue ||
        (m_queue && m_queue!=queue) || family==VK_QUEUE_FAMILY_IGNORED ||
        (m_owned_pool && m_owned_family!=family) || m_owned_commands.size()>=kMaxOwnedCommands ||
        !m_api.valid() || !m_api.create_command_pool || !m_api.destroy_command_pool ||
        !m_api.allocate_commands || !m_api.begin_command || !m_api.end_command ||
        (m_api.layer_dispatch && !m_api.set_loader_data) ||
        (inheritance && (inheritance->sType!=VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO ||
            inheritance->pNext || !inheritance->renderPass || inheritance->subpass ||
            !supported_query_inheritance(*inheritance))))
        return {};
    const auto fail=[&]() -> VkCommandBuffer {m_failed=true;return {};};
    m_owned_commands.reserve(m_owned_commands.size()+1);
    if(!m_owned_pool) {
        VkCommandPoolCreateInfo pool{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        pool.flags=VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;pool.queueFamilyIndex=family;
        if(m_api.create_command_pool(m_api.device,&pool,nullptr,&m_owned_pool)!=VK_SUCCESS || !m_owned_pool) return fail();
        m_queue=queue;m_owned_family=family;
    }
    VkCommandBufferAllocateInfo allocate{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    allocate.commandPool=m_owned_pool;
    allocate.level=inheritance ? VK_COMMAND_BUFFER_LEVEL_SECONDARY : VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    allocate.commandBufferCount=1;
    VkCommandBuffer command{};
    if(m_api.allocate_commands(m_api.device,&allocate,&command)!=VK_SUCCESS || !command) return fail();
    if(m_api.layer_dispatch && m_api.set_loader_data(m_api.device,command)!=VK_SUCCESS) return fail();
    m_owned_commands.push_back({command,allocate.level});
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags=VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if(inheritance) begin.flags|=VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT;
    begin.pInheritanceInfo=inheritance;
    if(m_api.begin_command(command,&begin)!=VK_SUCCESS) return fail();
    return command;
} catch (...) {m_failed=true;return {};}

bool PrivateCameraGpuBatch::recording_owned(VkCommandBuffer command) const noexcept {
    return !m_failed && !m_sealed && !m_retired && !m_completion_unknown && command &&
        std::any_of(m_owned_commands.begin(),m_owned_commands.end(),[&](const auto& c){return c.command==command && !c.ended;});
}

bool PrivateCameraGpuBatch::owns_command(VkCommandBuffer command,VkCommandBufferLevel level,bool ended) const noexcept {
    return !m_failed && !m_sealed && !m_retired && !m_completion_unknown && command &&
        std::any_of(m_owned_commands.begin(),m_owned_commands.end(),[&](const auto& c){
            return c.command==command && c.level==level && c.ended==ended;
        });
}

bool PrivateCameraGpuBatch::end_owned(VkCommandBuffer command) noexcept {
    if(!recording_owned(command)) return false;
    for(auto& c:m_owned_commands) if(c.command==command) {
        if(m_api.end_command(command)!=VK_SUCCESS) {m_failed=true;return false;}
        c.ended=true;
        return true;
    }
    return false;
}

VkResult PrivateCameraGpuBatch::submit_owned(VkQueue queue) noexcept try {
    if(!m_owned_pool || !m_sealed || m_retired || m_failed || m_owned_attempted ||
        queue!=m_queue || !descriptors_current()) return VK_ERROR_INITIALIZATION_FAILED;
    std::array<VkCommandBuffer,kMaxOwnedCommands> primary{};
    uint32_t count{};
    for(const auto& c:m_owned_commands) if(c.level==VK_COMMAND_BUFFER_LEVEL_PRIMARY) primary[count++]=c.command;
    if(!count) return VK_ERROR_INITIALIZATION_FAILED;
    VkSubmitInfo info{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    info.commandBufferCount=count;info.pCommandBuffers=primary.data();
    m_owned_attempted=true;
    return submit_impl(queue,1,&info,VK_NULL_HANDLE);
} catch (...) {return VK_ERROR_OUT_OF_HOST_MEMORY;}

void PrivateCameraGpuBatch::destroy_recording_pool() noexcept {
    if(m_owned_pool) m_api.destroy_command_pool(m_api.device,m_owned_pool,nullptr);
    m_owned_pool={};
    m_owned_commands.clear();
}

bool PrivateCameraGpuBatch::descriptors_current() const noexcept {
    for (const auto& r:m_resources) if (r.pool && !r.updates.current()) return false;
    for (const auto& image:m_images)
        if (!image || !image.view() || image.m_state->completion_unknown) return false;
    return true;
}

bool PrivateCameraGpuBatch::claim_queue(VkQueue queue) {
    if (!queue || (m_queue && m_queue!=queue)) return false;
    const auto claim=[&](const PrivateCameraSharedBuffer& b) {
        if (!b.m_state) return true;
        VkQueue old{};
        return !b.m_state->completion_unknown.load() &&
            (b.m_state->queue.compare_exchange_strong(old,queue) || old==queue);
    };
    for (const auto& r:m_resources) if (!claim(r.shared)) return false;
    for (const auto& r:m_borrowed) if (!claim(r)) return false;
    for(const auto& image:m_images) {
        VkQueue old{};const auto& s=image.m_state;
        if(!s || !s->image || s->completion_unknown ||
            !(s->queue.compare_exchange_strong(old,queue) || old==queue)) return false;
    }
    return true;
}

VkResult PrivateCameraGpuBatch::submit(VkQueue queue, uint32_t count,
    const VkSubmitInfo* submits, VkFence game_fence) {
    if(m_owned_pool) return VK_ERROR_INITIALIZATION_FAILED;
    return submit_impl(queue,count,submits,game_fence);
}

VkResult PrivateCameraGpuBatch::submit_impl(VkQueue queue, uint32_t count,
    const VkSubmitInfo* submits, VkFence game_fence) {
    if (!m_sealed || m_failed || m_retired || m_completion_unknown || queue == VK_NULL_HANDLE ||
        !claim_queue(queue) ||
        (count != 0 && submits == nullptr)) {
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    const auto prior = poll();
    if (prior != VK_SUCCESS && prior != VK_NOT_READY) return prior;
    if (m_fences.size() + m_shared_fences.size() >= kMaxSubmissions) return VK_ERROR_OUT_OF_HOST_MEMORY;
    // Reserve before any GPU work so an allocation failure cannot lose the
    // handle protecting a successful submission.
    m_fences.reserve(m_fences.size() + 1);
    VkFenceCreateInfo info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkFence fence{};
    auto result = m_api.create_fence(m_api.device, &info, nullptr, &fence);
    if (result != VK_SUCCESS) return result;
    m_fences.push_back(fence);
    m_queue = queue;
    result = m_api.queue_submit(queue, count, submits, game_fence ? game_fence : fence);
    if (result != VK_SUCCESS) {
        // Submission failure does not grant permission to reclaim resources
        // referenced by earlier successful submissions (or device-lost work).
        abandon_completion();
        return result;
    }
    if (game_fence) {
        result = m_api.queue_submit(queue, 0, nullptr, fence);
        if (result != VK_SUCCESS) {
            abandon_completion();
            // The game submission succeeded. Do not manufacture a game
            // failure because our retirement marker could not be submitted.
            return VK_SUCCESS;
        }
    }
    return VK_SUCCESS;
}

VkResult PrivateCameraGpuBatch::track_submitted(VkQueue queue) {
    return track_submitted_impl(queue,false);
}

VkResult PrivateCameraGpuBatch::track_submitted_impl(VkQueue queue,bool packed_prefix) {
    // Work has ALREADY been submitted; even allocation/argument failure must
    // retain the resource, unlike submit() failures detected before execution.
    const auto fail = [&](VkResult result) { abandon_completion(); return result; };
    if ((!m_sealed && !(packed_prefix && m_packed_recording && m_owned_pool &&
        std::all_of(m_owned_commands.begin(),m_owned_commands.end(),[](const auto& c){return c.ended;}))) ||
        m_failed || m_retired || m_completion_unknown || queue == VK_NULL_HANDLE ||
        !claim_queue(queue))
        return fail(VK_ERROR_INITIALIZATION_FAILED);
    const auto prior = poll();
    if (prior != VK_SUCCESS && prior != VK_NOT_READY) return fail(prior);
    if (m_fences.size() + m_shared_fences.size() >= kMaxSubmissions) return fail(VK_ERROR_OUT_OF_HOST_MEMORY);
    try { m_fences.reserve(m_fences.size() + 1); }
    catch (...) { return fail(VK_ERROR_OUT_OF_HOST_MEMORY); }
    VkFenceCreateInfo info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkFence fence{};
    auto result = m_api.create_fence(m_api.device, &info, nullptr, &fence);
    if (result != VK_SUCCESS) return fail(result);
    m_fences.push_back(fence);
    m_queue = queue;
    result = m_api.queue_submit(queue, 0, nullptr, fence);
    return result == VK_SUCCESS ? result : fail(result);
}

VkResult PrivateCameraGpuBatch::track_submitted(std::span<PrivateCameraGpuBatch*> batches, VkQueue queue) {
    if (batches.empty()) return VK_SUCCESS;
    const auto fail = [&](VkResult result) {
        for (auto* b : batches) if (b) b->abandon_completion();
        return result;
    };
    try {
        if (!batches.front()) return fail(VK_ERROR_INITIALIZATION_FAILED);
        const auto& api = batches.front()->m_api;
        for (size_t i = 0; i < batches.size(); ++i) {
            auto* b = batches[i];
            if (!b || !b->m_api.valid() || b->m_api.device != api.device || !b->m_sealed ||
                b->m_failed || b->m_retired || b->m_completion_unknown || !queue || !b->claim_queue(queue) ||
                std::find(batches.begin(), batches.begin() + i, b) != batches.begin() + i)
                return fail(VK_ERROR_INITIALIZATION_FAILED);
            const auto polled = b->poll();
            if (polled != VK_SUCCESS && polled != VK_NOT_READY) return fail(polled);
            if (b->m_shared_fences.size() + b->m_fences.size() >= kMaxSubmissions) return fail(VK_ERROR_OUT_OF_HOST_MEMORY);
            b->m_shared_fences.reserve(b->m_shared_fences.size() + 1);
        }
        auto completion = std::make_shared<Completion>(); completion->api = api;
        VkFenceCreateInfo info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        const auto created = api.create_fence(api.device, &info, nullptr, &completion->fence);
        if (created != VK_SUCCESS) return fail(created);
        for (auto* b : batches) { b->m_shared_fences.push_back(completion); b->m_queue = queue; }
        const auto submitted = api.queue_submit(queue, 0, nullptr, completion->fence);
        return submitted == VK_SUCCESS ? submitted : fail(submitted);
    } catch (...) { return fail(VK_ERROR_OUT_OF_HOST_MEMORY); }
}

void PrivateCameraGpuBatch::retire_recordings() noexcept { m_retired = true; }

void PrivateCameraGpuBatch::abandon_completion() noexcept {
    m_completion_unknown=true;
    if(m_reflection_coverage.m_state) m_reflection_coverage.m_state->invalidate();
    for (auto& r:m_resources) if(r.shared.m_state) r.shared.m_state->completion_unknown=true;
    for (auto& r:m_borrowed) r.m_state->completion_unknown=true;
    for(auto& image:m_images) image.m_state->completion_unknown=true;
    for(const auto& keeper:m_packed_keepers) keeper->abandon_completion();
}

VkResult PrivateCameraGpuBatch::poll() {
    if (m_completion_unknown) return VK_ERROR_DEVICE_LOST;
    bool pending{};
    for (auto it = m_shared_fences.begin(); it != m_shared_fences.end();) {
        const auto result = (*it)->poll();
        if (result == VK_SUCCESS) { it = m_shared_fences.erase(it); continue; }
        if (result == VK_NOT_READY) { pending = true; ++it; continue; }
        abandon_completion(); return result;
    }
    for (auto it = m_fences.begin(); it != m_fences.end();) {
        const auto result = m_api.fence_status(m_api.device, *it);
        if (result == VK_SUCCESS) {
            // Bound outstanding work, not total lifetime submissions of a
            // reusable recording. Camera resources remain alive until retired.
            if(auto& state=m_reflection_coverage.m_state) {
                std::scoped_lock lock(state->mutex);
                if(state->marker==*it) state->read_completed();
            }
            m_api.destroy_fence(m_api.device, *it, nullptr);
            it = m_fences.erase(it);
            continue;
        }
        if (result == VK_NOT_READY) { pending = true; ++it; continue; }
        if (result != VK_SUCCESS) {
            abandon_completion();
            return result;
        }
    }
    return pending ? VK_NOT_READY : VK_SUCCESS;
}

VkResult PrivateCameraGpuBatch::poll_submitted() {
    if (m_completion_unknown) return VK_ERROR_DEVICE_LOST;
    if (!m_sealed || m_failed || m_retired || empty()) return VK_ERROR_INITIALIZATION_FAILED;
    if (!m_queue) return VK_NOT_READY;
    return poll();
}

VkResult PrivateCameraGpuBatch::collect() {
    if (empty()) return VK_SUCCESS;
    if (m_sealed && !m_retired) {
        // Keep recordings alive, but still reap completed markers and surface
        // device-loss errors before a caller can select this frame as history.
        const auto result=poll();
        return result==VK_SUCCESS ? VK_NOT_READY : result;
    }
    const auto result = poll();
    if (result != VK_SUCCESS) return result;
    for (const auto fence : m_fences) m_api.destroy_fence(m_api.device, fence, nullptr);
    m_fences.clear();
    destroy_recording_pool();
    destroy_reflection_query();
    destroy_compute_pipelines();
    destroy_render_scopes();
    m_packed_keepers.clear();
    for (auto& resource : m_resources) destroy(resource);
    m_resources.clear();
    for (auto& resource : m_borrowed) resource.m_state->release_owner();
    m_borrowed.clear(); m_borrowed_bytes = 0;
    m_unseeded_zones.clear();
    for(auto& image:m_images) image.m_state->release();
    m_images.clear();m_image_bytes=0;
    m_bytes = 0;
    m_retired = true;
    return VK_SUCCESS;
}

VkResult PrivateCameraGpuBatch::finish_device_shutdown(VkResult completion) {
    if (completion != VK_SUCCESS && completion != VK_ERROR_DEVICE_LOST) return completion;
    if (!m_api.valid()) return VK_ERROR_INITIALIZATION_FAILED;
    m_retired = true;
    destroy_reflection_query();
    for (auto& fence : m_shared_fences) fence->shutdown();
    m_shared_fences.clear();
    for (const auto fence : m_fences) m_api.destroy_fence(m_api.device, fence, nullptr);
    m_fences.clear();
    destroy_recording_pool();
    destroy_compute_pipelines();
    destroy_render_scopes();
    for(const auto& keeper:m_packed_keepers) (void)keeper->finish_device_shutdown(completion);
    m_packed_keepers.clear();
    // Terminal device teardown may happen while external history/consumer
    // handles still exist. Invalidate them and destroy shared children once.
    for (auto& resource : m_resources) if (resource.shared.m_state) resource.shared.m_state->destroy();
    for (auto& resource : m_borrowed) if (resource.m_state) resource.m_state->destroy();
    for(auto& image:m_images) image.m_state->destroy();
    for (auto& resource : m_resources) destroy(resource);
    m_resources.clear();
    for (auto& resource : m_borrowed) resource.m_state->release_owner();
    m_borrowed.clear(); m_borrowed_bytes = 0;
    m_unseeded_zones.clear();
    for(auto& image:m_images) image.m_state->release();
    m_images.clear();m_image_bytes=0;
    m_bytes = 0;
    return VK_SUCCESS;
}

} // namespace detroitvr
