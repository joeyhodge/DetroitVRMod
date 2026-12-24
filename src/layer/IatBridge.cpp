#include "layer/IatBridge.hpp"
#include "layer/VulkanDeviceChain.hpp"

#include "common/Log.hpp"

#include <Windows.h>

#include <cstring>
#include <mutex>
#include <sstream>

namespace detroitvr {
namespace {

bool rva_fits(const IMAGE_NT_HEADERS64* headers, DWORD rva, std::size_t size) {
    return headers != nullptr && rva <= headers->OptionalHeader.SizeOfImage &&
           size <= static_cast<std::size_t>(headers->OptionalHeader.SizeOfImage - rva);
}

const IatHookBinding* find_binding(const IatHookBinding* bindings, std::size_t binding_count, const char* import_name) {
    for (std::size_t index = 0; index < binding_count; ++index) {
        if (bindings[index].import_name != nullptr && bindings[index].replacement != nullptr &&
            std::strcmp(bindings[index].import_name, import_name) == 0) {
            return &bindings[index];
        }
    }
    return nullptr;
}

} // namespace

IatBridge& IatBridge::instance() {
    static IatBridge bridge{};
    return bridge;
}

bool IatBridge::install_vulkan_device_hooks(const IatHookBinding* bindings, std::size_t binding_count,
    bool require_present_optional_hooks) {
    static std::mutex install_mutex;
    std::scoped_lock lock{install_mutex};

    if (m_installed.load(std::memory_order_acquire)) {
        return !require_present_optional_hooks || !m_optional_incomplete.load(std::memory_order_acquire);
    }
    if (bindings == nullptr || binding_count == 0) {
        return false;
    }

    auto* base = reinterpret_cast<std::byte*>(GetModuleHandleW(nullptr));
    if (base == nullptr) {
        return false;
    }
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0) {
        return false;
    }
    const auto* headers = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    if (headers->Signature != IMAGE_NT_SIGNATURE || headers->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) {
        return false;
    }
    const auto& import_directory = headers->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (import_directory.VirtualAddress == 0 || !rva_fits(headers, import_directory.VirtualAddress, sizeof(IMAGE_IMPORT_DESCRIPTOR))) {
        return false;
    }

    auto* descriptor = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(base + import_directory.VirtualAddress);
    const auto descriptor_end = reinterpret_cast<std::byte*>(descriptor) + import_directory.Size;
    std::size_t patched_required_count{};
    std::size_t patched_optional_count{};
    std::size_t required_binding_count{};
    std::size_t optional_binding_count{};
    for (std::size_t index = 0; index < binding_count; ++index) {
        if (bindings[index].required) {
            ++required_binding_count;
        } else {
            ++optional_binding_count;
        }
    }
    bool saw_vulkan_import{};

    for (; reinterpret_cast<std::byte*>(descriptor) + sizeof(*descriptor) <= descriptor_end && descriptor->Name != 0; ++descriptor) {
        if (!rva_fits(headers, descriptor->Name, 1) || descriptor->FirstThunk == 0 || descriptor->OriginalFirstThunk == 0) {
            continue;
        }
        const auto* module_name = reinterpret_cast<const char*>(base + descriptor->Name);
        if (_stricmp(module_name, "vulkan-1.dll") != 0) {
            continue;
        }
        saw_vulkan_import = true;

        auto* name_thunk = reinterpret_cast<IMAGE_THUNK_DATA64*>(base + descriptor->OriginalFirstThunk);
        auto* iat_thunk = reinterpret_cast<IMAGE_THUNK_DATA64*>(base + descriptor->FirstThunk);
        for (; name_thunk->u1.AddressOfData != 0 && iat_thunk->u1.Function != 0; ++name_thunk, ++iat_thunk) {
            if (IMAGE_SNAP_BY_ORDINAL64(name_thunk->u1.Ordinal) ||
                !rva_fits(headers, static_cast<DWORD>(name_thunk->u1.AddressOfData), sizeof(IMAGE_IMPORT_BY_NAME))) {
                continue;
            }
            const auto* by_name = reinterpret_cast<const IMAGE_IMPORT_BY_NAME*>(base + name_thunk->u1.AddressOfData);
            const auto* binding = find_binding(bindings, binding_count, reinterpret_cast<const char*>(by_name->Name));
            if (binding == nullptr || reinterpret_cast<void*>(iat_thunk->u1.Function) == binding->replacement) {
                continue;
            }

            DWORD previous_protection{};
            if (!VirtualProtect(&iat_thunk->u1.Function, sizeof(iat_thunk->u1.Function), PAGE_READWRITE, &previous_protection)) {
                if (!binding->required) m_optional_incomplete.store(true, std::memory_order_release);
                log::write(log::Level::Warning, std::string{"Detroit Vulkan IAT hook could not patch "} + reinterpret_cast<const char*>(by_name->Name));
                continue;
            }
            store_original(binding->import_name, reinterpret_cast<void*>(iat_thunk->u1.Function));
            iat_thunk->u1.Function = reinterpret_cast<ULONGLONG>(binding->replacement);
            DWORD ignored{};
            VirtualProtect(&iat_thunk->u1.Function, sizeof(iat_thunk->u1.Function), previous_protection, &ignored);
            if (binding->required) {
                ++patched_required_count;
            } else {
                ++patched_optional_count;
            }
        }
    }

    if (!saw_vulkan_import) {
        log::write(log::Level::Warning, "Detroit Vulkan IAT bridge did not find vulkan-1.dll in the main executable");
        return false;
    }
    if (patched_required_count != required_binding_count) {
        std::ostringstream stream;
        stream << "Detroit Vulkan IAT bridge patched " << patched_required_count << '/' << required_binding_count
               << " required direct imports";
        if (optional_binding_count != 0) {
            stream << " and " << patched_optional_count << '/' << optional_binding_count
                   << " optional diagnostic commands";
        }
        log::write(log::Level::Warning, stream.str());
        return false;
    }

    m_installed.store(true, std::memory_order_release);
    std::ostringstream stream;
    stream << "Detroit Vulkan IAT bridge installed for " << patched_required_count
           << " required direct presentation imports";
    if (optional_binding_count != 0) {
        stream << " plus " << patched_optional_count << '/' << optional_binding_count
               << " optional diagnostic commands";
    }
    log::write(log::Level::Info, stream.str());
    // A missing optional import is fine (it can be obtained through GDPA).
    // An EXISTING import we failed to wrap is a hole in lifetime observation.
    return !require_present_optional_hooks || !m_optional_incomplete.load(std::memory_order_acquire);
}

void* IatBridge::original(const char* import_name) const {
    if (VulkanDeviceChain::active() || import_name == nullptr) {
        return nullptr;
    }
    // Detroit updates bindless textures millions of times per second. Do
    // not walk the entire import list on every descriptor update.
    if (std::strcmp(import_name, "vkUpdateDescriptorSets") == 0) {
        return m_update_descriptor_sets.load(std::memory_order_acquire);
    }
    // Resolve the commands on every draw before cold object-lifetime calls.
    if (std::strcmp(import_name, "vkCmdBindDescriptorSets") == 0) {
        return m_cmd_bind_descriptor_sets.load(std::memory_order_acquire);
    }
    if (std::strcmp(import_name, "vkCmdBindPipeline") == 0) {
        return m_cmd_bind_pipeline.load(std::memory_order_acquire);
    }
    if (std::strcmp(import_name, "vkCmdSetViewport") == 0) {
        return m_cmd_set_viewport.load(std::memory_order_acquire);
    }
    if (std::strcmp(import_name, "vkCmdBindVertexBuffers") == 0) {
        return m_cmd_bind_vertex_buffers.load(std::memory_order_acquire);
    }
    if (std::strcmp(import_name, "vkCmdBindVertexBuffers2") == 0) {
        return m_cmd_bind_vertex_buffers2.load(std::memory_order_acquire);
    }
    if (std::strcmp(import_name, "vkCmdBindVertexBuffers2EXT") == 0) {
        return m_cmd_bind_vertex_buffers2_ext.load(std::memory_order_acquire);
    }
    if (std::strcmp(import_name, "vkCmdSetScissor") == 0) {
        return m_cmd_set_scissor.load(std::memory_order_acquire);
    }
    if (std::strcmp(import_name, "vkCmdDraw") == 0) {
        return m_cmd_draw.load(std::memory_order_acquire);
    }
    if (std::strcmp(import_name, "vkCmdDrawIndexed") == 0) {
        return m_cmd_draw_indexed.load(std::memory_order_acquire);
    }
    if (std::strcmp(import_name, "vkCmdDrawIndirect") == 0) {
        return m_cmd_draw_indirect.load(std::memory_order_acquire);
    }
    if (std::strcmp(import_name, "vkCmdDrawIndexedIndirect") == 0) {
        return m_cmd_draw_indexed_indirect.load(std::memory_order_acquire);
    }
    if (std::strcmp(import_name, "vkCmdDispatch") == 0) {
        return m_cmd_dispatch.load(std::memory_order_acquire);
    }
    if (std::strcmp(import_name, "vkCmdDispatchIndirect") == 0) {
        return m_cmd_dispatch_indirect.load(std::memory_order_acquire);
    }
    if (std::strcmp(import_name, "vkGetDeviceQueue") == 0) {
        return m_get_device_queue.load(std::memory_order_acquire);
    }
    if (std::strcmp(import_name, "vkCreateSwapchainKHR") == 0) {
        return m_create_swapchain.load(std::memory_order_acquire);
    }
    if (std::strcmp(import_name, "vkDestroySwapchainKHR") == 0) {
        return m_destroy_swapchain.load(std::memory_order_acquire);
    }
    if (std::strcmp(import_name, "vkGetSwapchainImagesKHR") == 0) {
        return m_get_swapchain_images.load(std::memory_order_acquire);
    }
    if (std::strcmp(import_name, "vkAcquireNextImageKHR") == 0) {
        return m_acquire_next_image.load(std::memory_order_acquire);
    }
    if (std::strcmp(import_name, "vkQueuePresentKHR") == 0) {
        return m_queue_present.load(std::memory_order_acquire);
    }
    if (std::strcmp(import_name, "vkCreateImage") == 0) {
        return m_create_image.load(std::memory_order_acquire);
    }
    if (std::strcmp(import_name, "vkDestroyImage") == 0) {
        return m_destroy_image.load(std::memory_order_acquire);
    }
    if (std::strcmp(import_name, "vkCreateImageView") == 0) {
        return m_create_image_view.load(std::memory_order_acquire);
    }
    if (std::strcmp(import_name, "vkCreateSampler") == 0) {
        return m_create_sampler.load(std::memory_order_acquire);
    }
    if (std::strcmp(import_name, "vkCreateSemaphore") == 0) {
        return m_create_semaphore.load(std::memory_order_acquire);
    }
    if (std::strcmp(import_name, "vkDestroySemaphore") == 0) {
        return m_destroy_semaphore.load(std::memory_order_acquire);
    }
    if (std::strcmp(import_name, "vkDestroySampler") == 0) {
        return m_destroy_sampler.load(std::memory_order_acquire);
    }
    if (std::strcmp(import_name, "vkDestroyImageView") == 0) {
        return m_destroy_image_view.load(std::memory_order_acquire);
    }
    if (std::strcmp(import_name, "vkCreateRenderPass") == 0) {
        return m_create_render_pass.load(std::memory_order_acquire);
    }
    if (std::strcmp(import_name, "vkDestroyRenderPass") == 0) {
        return m_destroy_render_pass.load(std::memory_order_acquire);
    }
    if (std::strcmp(import_name, "vkCreateFramebuffer") == 0) {
        return m_create_framebuffer.load(std::memory_order_acquire);
    }
    if (std::strcmp(import_name, "vkDestroyFramebuffer") == 0) {
        return m_destroy_framebuffer.load(std::memory_order_acquire);
    }
    if (std::strcmp(import_name, "vkAllocateCommandBuffers") == 0) {
        return m_allocate_command_buffers.load(std::memory_order_acquire);
    }
    if (std::strcmp(import_name, "vkFreeCommandBuffers") == 0) {
        return m_free_command_buffers.load(std::memory_order_acquire);
    }
    if (std::strcmp(import_name, "vkResetCommandBuffer") == 0) {
        return m_reset_command_buffer.load(std::memory_order_acquire);
    }
    if (std::strcmp(import_name, "vkResetCommandPool") == 0) {
        return m_reset_command_pool.load(std::memory_order_acquire);
    }
    if (std::strcmp(import_name, "vkDestroyCommandPool") == 0) {
        return m_destroy_command_pool.load(std::memory_order_acquire);
    }
    if (std::strcmp(import_name, "vkEndCommandBuffer") == 0) {
        return m_end_command_buffer.load(std::memory_order_acquire);
    }
    if (std::strcmp(import_name, "vkDestroyDevice") == 0) {
        return m_destroy_device.load(std::memory_order_acquire);
    }
    if (std::strcmp(import_name, "vkBeginCommandBuffer") == 0) {
        return m_begin_command_buffer.load(std::memory_order_acquire);
    }
    if (std::strcmp(import_name, "vkCmdPipelineBarrier") == 0) {
        return m_cmd_pipeline_barrier.load(std::memory_order_acquire);
    }
    if (std::strcmp(import_name,"vkCmdSetEvent")==0) return m_cmd_set_event.load(std::memory_order_acquire);
    if (std::strcmp(import_name,"vkCmdResetEvent")==0) return m_cmd_reset_event.load(std::memory_order_acquire);
    if (std::strcmp(import_name, "vkCmdWaitEvents") == 0) {
        return m_cmd_wait_events.load(std::memory_order_acquire);
    }
    if (std::strcmp(import_name, "vkCmdCopyImage") == 0) {
        return m_cmd_copy_image.load(std::memory_order_acquire);
    }
    if (std::strcmp(import_name, "vkCmdClearColorImage") == 0) {
        return m_cmd_clear_color_image.load(std::memory_order_acquire);
    }
    if (std::strcmp(import_name, "vkCmdClearDepthStencilImage") == 0) {
        return m_cmd_clear_depth_stencil_image.load(std::memory_order_acquire);
    }
    if (std::strcmp(import_name, "vkCmdCopyBufferToImage") == 0) {
        return m_cmd_copy_buffer_to_image.load(std::memory_order_acquire);
    }
    if (std::strcmp(import_name, "vkCmdClearAttachments") == 0) {
        return m_cmd_clear_attachments.load(std::memory_order_acquire);
    }
    if (std::strcmp(import_name, "vkCmdBeginQuery") == 0) {
        return m_cmd_begin_query.load(std::memory_order_acquire);
    }
    if (std::strcmp(import_name, "vkCmdEndQuery") == 0) {
        return m_cmd_end_query.load(std::memory_order_acquire);
    }
    if (std::strcmp(import_name, "vkCmdEndConditionalRenderingEXT") == 0) {
        return m_cmd_end_conditional_rendering.load(std::memory_order_acquire);
    }
    if (std::strcmp(import_name, "vkCmdBeginConditionalRenderingEXT") == 0) {
        return m_cmd_begin_conditional_rendering.load(std::memory_order_acquire);
    }
    if (std::strcmp(import_name, "vkCmdBlitImage") == 0) {
        return m_cmd_blit_image.load(std::memory_order_acquire);
    }
    if (std::strcmp(import_name, "vkCmdResolveImage") == 0) {
        return m_cmd_resolve_image.load(std::memory_order_acquire);
    }
    if (std::strcmp(import_name, "vkCmdNextSubpass") == 0) {
        return m_cmd_next_subpass.load(std::memory_order_acquire);
    }
    if (std::strcmp(import_name, "vkCmdEndRenderPass") == 0) {
        return m_cmd_end_render_pass.load(std::memory_order_acquire);
    }
    if (std::strcmp(import_name, "vkCmdBeginRenderPass") == 0) {
        return m_cmd_begin_render_pass.load(std::memory_order_acquire);
    }
    if (std::strcmp(import_name, "vkCreateShaderModule") == 0) {
        return m_create_shader_module.load(std::memory_order_acquire);
    }
    if (std::strcmp(import_name, "vkDestroyShaderModule") == 0) {
        return m_destroy_shader_module.load(std::memory_order_acquire);
    }
    if (std::strcmp(import_name, "vkCreateGraphicsPipelines") == 0) {
        return m_create_graphics_pipelines.load(std::memory_order_acquire);
    }
    if (std::strcmp(import_name, "vkCreateComputePipelines") == 0) {
        return m_create_compute_pipelines.load(std::memory_order_acquire);
    }
    if (std::strcmp(import_name, "vkDestroyPipeline") == 0) {
        return m_destroy_pipeline.load(std::memory_order_acquire);
    }
    if (std::strcmp(import_name, "vkCreateDescriptorSetLayout") == 0) {
        return m_create_descriptor_set_layout.load(std::memory_order_acquire);
    }
    if (std::strcmp(import_name, "vkDestroyDescriptorSetLayout") == 0) {
        return m_destroy_descriptor_set_layout.load(std::memory_order_acquire);
    }
    if (std::strcmp(import_name, "vkAllocateDescriptorSets") == 0) {
        return m_allocate_descriptor_sets.load(std::memory_order_acquire);
    }
    if (std::strcmp(import_name, "vkFreeDescriptorSets") == 0) {
        return m_free_descriptor_sets.load(std::memory_order_acquire);
    }
    if (std::strcmp(import_name, "vkResetDescriptorPool") == 0) {
        return m_reset_descriptor_pool.load(std::memory_order_acquire);
    }
    if (std::strcmp(import_name, "vkDestroyDescriptorPool") == 0) {
        return m_destroy_descriptor_pool.load(std::memory_order_acquire);
    }
    if (std::strcmp(import_name, "vkCreatePipelineLayout") == 0) {
        return m_create_pipeline_layout.load(std::memory_order_acquire);
    }
    if (std::strcmp(import_name, "vkDestroyPipelineLayout") == 0) {
        return m_destroy_pipeline_layout.load(std::memory_order_acquire);
    }
    if (std::strcmp(import_name, "vkCmdExecuteCommands") == 0) {
        return m_cmd_execute_commands.load(std::memory_order_acquire);
    }
    if (std::strcmp(import_name, "vkCreateBuffer") == 0) {
        return m_create_buffer.load(std::memory_order_acquire);
    }
    if (std::strcmp(import_name, "vkDestroyBuffer") == 0) {
        return m_destroy_buffer.load(std::memory_order_acquire);
    }
    if (std::strcmp(import_name, "vkAllocateMemory") == 0) {
        return m_allocate_memory.load(std::memory_order_acquire);
    }
    if (std::strcmp(import_name, "vkFreeMemory") == 0) {
        return m_free_memory.load(std::memory_order_acquire);
    }
    if (std::strcmp(import_name, "vkBindBufferMemory") == 0) {
        return m_bind_buffer_memory.load(std::memory_order_acquire);
    }
    if (std::strcmp(import_name, "vkMapMemory") == 0) {
        return m_map_memory.load(std::memory_order_acquire);
    }
    if (std::strcmp(import_name, "vkUnmapMemory") == 0) {
        return m_unmap_memory.load(std::memory_order_acquire);
    }
    if (std::strcmp(import_name, "vkFlushMappedMemoryRanges") == 0) {
        return m_flush_mapped_memory_ranges.load(std::memory_order_acquire);
    }
    if (std::strcmp(import_name, "vkQueueSubmit") == 0) {
        return m_queue_submit.load(std::memory_order_acquire);
    }
    if (std::strcmp(import_name, "vkCmdCopyBuffer") == 0) {
        return m_cmd_copy_buffer.load(std::memory_order_acquire);
    }
    if (std::strcmp(import_name, "vkCmdPushConstants") == 0) {
        return m_cmd_push_constants.load(std::memory_order_acquire);
    }
    if (std::strcmp(import_name, "vkCmdUpdateBuffer") == 0) {
        return m_cmd_update_buffer.load(std::memory_order_acquire);
    }
    if (std::strcmp(import_name, "vkCreateDescriptorPool") == 0) {
        return m_create_descriptor_pool.load(std::memory_order_acquire);
    }
    if (std::strcmp(import_name, "vkBindImageMemory") == 0) {
        return m_bind_image_memory.load(std::memory_order_acquire);
    }
    if (std::strcmp(import_name, "vkCmdCopyQueryPoolResults") == 0) {
        return m_cmd_copy_query_pool_results.load(std::memory_order_acquire);
    }
    if (std::strcmp(import_name, "vkCmdFillBuffer") == 0) {
        return m_cmd_fill_buffer.load(std::memory_order_acquire);
    }
    if (std::strcmp(import_name, "vkCmdCopyImageToBuffer") == 0) {
        return m_cmd_copy_image_to_buffer.load(std::memory_order_acquire);
    }
    return nullptr;
}

void IatBridge::store_original(const char* import_name, void* value) {
    if (import_name == nullptr || value == nullptr) {
        return;
    }
    if (std::strcmp(import_name, "vkGetDeviceQueue") == 0) {
        m_get_device_queue.store(value, std::memory_order_release);
    } else if (std::strcmp(import_name, "vkCreateSwapchainKHR") == 0) {
        m_create_swapchain.store(value, std::memory_order_release);
    } else if (std::strcmp(import_name, "vkDestroySwapchainKHR") == 0) {
        m_destroy_swapchain.store(value, std::memory_order_release);
    } else if (std::strcmp(import_name, "vkGetSwapchainImagesKHR") == 0) {
        m_get_swapchain_images.store(value, std::memory_order_release);
    } else if (std::strcmp(import_name, "vkAcquireNextImageKHR") == 0) {
        m_acquire_next_image.store(value, std::memory_order_release);
    } else if (std::strcmp(import_name, "vkQueuePresentKHR") == 0) {
        m_queue_present.store(value, std::memory_order_release);
    } else if (std::strcmp(import_name, "vkCreateImage") == 0) {
        m_create_image.store(value, std::memory_order_release);
    } else if (std::strcmp(import_name, "vkDestroyImage") == 0) {
        m_destroy_image.store(value, std::memory_order_release);
    } else if (std::strcmp(import_name, "vkCreateImageView") == 0) {
        m_create_image_view.store(value, std::memory_order_release);
    } else if (std::strcmp(import_name, "vkCreateSampler") == 0) {
        m_create_sampler.store(value, std::memory_order_release);
    } else if (std::strcmp(import_name, "vkCreateSemaphore") == 0) {
        m_create_semaphore.store(value, std::memory_order_release);
    } else if (std::strcmp(import_name, "vkDestroySemaphore") == 0) {
        m_destroy_semaphore.store(value, std::memory_order_release);
    } else if (std::strcmp(import_name, "vkDestroySampler") == 0) {
        m_destroy_sampler.store(value, std::memory_order_release);
    } else if (std::strcmp(import_name, "vkDestroyImageView") == 0) {
        m_destroy_image_view.store(value, std::memory_order_release);
    } else if (std::strcmp(import_name, "vkCreateRenderPass") == 0) {
        m_create_render_pass.store(value, std::memory_order_release);
    } else if (std::strcmp(import_name, "vkDestroyRenderPass") == 0) {
        m_destroy_render_pass.store(value, std::memory_order_release);
    } else if (std::strcmp(import_name, "vkCreateFramebuffer") == 0) {
        m_create_framebuffer.store(value, std::memory_order_release);
    } else if (std::strcmp(import_name, "vkDestroyFramebuffer") == 0) {
        m_destroy_framebuffer.store(value, std::memory_order_release);
    } else if (std::strcmp(import_name, "vkAllocateCommandBuffers") == 0) {
        m_allocate_command_buffers.store(value, std::memory_order_release);
    } else if (std::strcmp(import_name, "vkFreeCommandBuffers") == 0) {
        m_free_command_buffers.store(value, std::memory_order_release);
    } else if (std::strcmp(import_name, "vkResetCommandBuffer") == 0) {
        m_reset_command_buffer.store(value, std::memory_order_release);
    } else if (std::strcmp(import_name, "vkResetCommandPool") == 0) {
        m_reset_command_pool.store(value, std::memory_order_release);
    } else if (std::strcmp(import_name, "vkDestroyCommandPool") == 0) {
        m_destroy_command_pool.store(value, std::memory_order_release);
    } else if (std::strcmp(import_name, "vkEndCommandBuffer") == 0) {
        m_end_command_buffer.store(value, std::memory_order_release);
    } else if (std::strcmp(import_name, "vkDestroyDevice") == 0) {
        m_destroy_device.store(value, std::memory_order_release);
    } else if (std::strcmp(import_name, "vkBeginCommandBuffer") == 0) {
        m_begin_command_buffer.store(value, std::memory_order_release);
    } else if (std::strcmp(import_name, "vkCmdPipelineBarrier") == 0) {
        m_cmd_pipeline_barrier.store(value, std::memory_order_release);
    } else if (std::strcmp(import_name,"vkCmdSetEvent")==0) {
        m_cmd_set_event.store(value,std::memory_order_release);
    } else if (std::strcmp(import_name,"vkCmdResetEvent")==0) {
        m_cmd_reset_event.store(value,std::memory_order_release);
    } else if (std::strcmp(import_name, "vkCmdWaitEvents") == 0) {
        m_cmd_wait_events.store(value, std::memory_order_release);
    } else if (std::strcmp(import_name, "vkCmdCopyImage") == 0) {
        m_cmd_copy_image.store(value, std::memory_order_release);
    } else if (std::strcmp(import_name, "vkCmdClearColorImage") == 0) {
        m_cmd_clear_color_image.store(value, std::memory_order_release);
    } else if (std::strcmp(import_name, "vkCmdClearDepthStencilImage") == 0) {
        m_cmd_clear_depth_stencil_image.store(value, std::memory_order_release);
    } else if (std::strcmp(import_name, "vkCmdCopyBufferToImage") == 0) {
        m_cmd_copy_buffer_to_image.store(value, std::memory_order_release);
    } else if (std::strcmp(import_name, "vkCmdClearAttachments") == 0) {
        m_cmd_clear_attachments.store(value, std::memory_order_release);
    } else if (std::strcmp(import_name, "vkCmdBeginQuery") == 0) {
        m_cmd_begin_query.store(value, std::memory_order_release);
    } else if (std::strcmp(import_name, "vkCmdEndQuery") == 0) {
        m_cmd_end_query.store(value, std::memory_order_release);
    } else if (std::strcmp(import_name, "vkCmdEndConditionalRenderingEXT") == 0) {
        m_cmd_end_conditional_rendering.store(value, std::memory_order_release);
    } else if (std::strcmp(import_name, "vkCmdBeginConditionalRenderingEXT") == 0) {
        m_cmd_begin_conditional_rendering.store(value, std::memory_order_release);
    } else if (std::strcmp(import_name, "vkCmdBlitImage") == 0) {
        m_cmd_blit_image.store(value, std::memory_order_release);
    } else if (std::strcmp(import_name, "vkCmdResolveImage") == 0) {
        m_cmd_resolve_image.store(value, std::memory_order_release);
    } else if (std::strcmp(import_name, "vkCmdNextSubpass") == 0) {
        m_cmd_next_subpass.store(value, std::memory_order_release);
    } else if (std::strcmp(import_name, "vkCmdEndRenderPass") == 0) {
        m_cmd_end_render_pass.store(value, std::memory_order_release);
    } else if (std::strcmp(import_name, "vkCmdBeginRenderPass") == 0) {
        m_cmd_begin_render_pass.store(value, std::memory_order_release);
    } else if (std::strcmp(import_name, "vkCreateShaderModule") == 0) {
        m_create_shader_module.store(value, std::memory_order_release);
    } else if (std::strcmp(import_name, "vkDestroyShaderModule") == 0) {
        m_destroy_shader_module.store(value, std::memory_order_release);
    } else if (std::strcmp(import_name, "vkCreateGraphicsPipelines") == 0) {
        m_create_graphics_pipelines.store(value, std::memory_order_release);
    } else if (std::strcmp(import_name, "vkCreateComputePipelines") == 0) {
        m_create_compute_pipelines.store(value, std::memory_order_release);
    } else if (std::strcmp(import_name, "vkDestroyPipeline") == 0) {
        m_destroy_pipeline.store(value, std::memory_order_release);
    } else if (std::strcmp(import_name, "vkCreateDescriptorSetLayout") == 0) {
        m_create_descriptor_set_layout.store(value, std::memory_order_release);
    } else if (std::strcmp(import_name, "vkDestroyDescriptorSetLayout") == 0) {
        m_destroy_descriptor_set_layout.store(value, std::memory_order_release);
    } else if (std::strcmp(import_name, "vkAllocateDescriptorSets") == 0) {
        m_allocate_descriptor_sets.store(value, std::memory_order_release);
    } else if (std::strcmp(import_name, "vkFreeDescriptorSets") == 0) {
        m_free_descriptor_sets.store(value, std::memory_order_release);
    } else if (std::strcmp(import_name, "vkResetDescriptorPool") == 0) {
        m_reset_descriptor_pool.store(value, std::memory_order_release);
    } else if (std::strcmp(import_name, "vkDestroyDescriptorPool") == 0) {
        m_destroy_descriptor_pool.store(value, std::memory_order_release);
    } else if (std::strcmp(import_name, "vkCreatePipelineLayout") == 0) {
        m_create_pipeline_layout.store(value, std::memory_order_release);
    } else if (std::strcmp(import_name, "vkDestroyPipelineLayout") == 0) {
        m_destroy_pipeline_layout.store(value, std::memory_order_release);
    } else if (std::strcmp(import_name, "vkUpdateDescriptorSets") == 0) {
        m_update_descriptor_sets.store(value, std::memory_order_release);
    } else if (std::strcmp(import_name, "vkCmdBindDescriptorSets") == 0) {
        m_cmd_bind_descriptor_sets.store(value, std::memory_order_release);
    } else if (std::strcmp(import_name, "vkCmdBindPipeline") == 0) {
        m_cmd_bind_pipeline.store(value, std::memory_order_release);
    } else if (std::strcmp(import_name, "vkCmdSetViewport") == 0) {
        m_cmd_set_viewport.store(value, std::memory_order_release);
    } else if (std::strcmp(import_name, "vkCmdBindVertexBuffers") == 0) {
        m_cmd_bind_vertex_buffers.store(value, std::memory_order_release);
    } else if (std::strcmp(import_name, "vkCmdBindVertexBuffers2") == 0) {
        m_cmd_bind_vertex_buffers2.store(value, std::memory_order_release);
    } else if (std::strcmp(import_name, "vkCmdBindVertexBuffers2EXT") == 0) {
        m_cmd_bind_vertex_buffers2_ext.store(value, std::memory_order_release);
    } else if (std::strcmp(import_name, "vkCmdSetScissor") == 0) {
        m_cmd_set_scissor.store(value, std::memory_order_release);
    } else if (std::strcmp(import_name, "vkCmdDraw") == 0) {
        m_cmd_draw.store(value, std::memory_order_release);
    } else if (std::strcmp(import_name, "vkCmdDrawIndexed") == 0) {
        m_cmd_draw_indexed.store(value, std::memory_order_release);
    } else if (std::strcmp(import_name, "vkCmdDrawIndirect") == 0) {
        m_cmd_draw_indirect.store(value, std::memory_order_release);
    } else if (std::strcmp(import_name, "vkCmdDrawIndexedIndirect") == 0) {
        m_cmd_draw_indexed_indirect.store(value, std::memory_order_release);
    } else if (std::strcmp(import_name, "vkCmdDispatch") == 0) {
        m_cmd_dispatch.store(value, std::memory_order_release);
    } else if (std::strcmp(import_name, "vkCmdDispatchIndirect") == 0) {
        m_cmd_dispatch_indirect.store(value, std::memory_order_release);
    } else if (std::strcmp(import_name, "vkCmdExecuteCommands") == 0) {
        m_cmd_execute_commands.store(value, std::memory_order_release);
    } else if (std::strcmp(import_name, "vkCreateBuffer") == 0) {
        m_create_buffer.store(value, std::memory_order_release);
    } else if (std::strcmp(import_name, "vkDestroyBuffer") == 0) {
        m_destroy_buffer.store(value, std::memory_order_release);
    } else if (std::strcmp(import_name, "vkAllocateMemory") == 0) {
        m_allocate_memory.store(value, std::memory_order_release);
    } else if (std::strcmp(import_name, "vkFreeMemory") == 0) {
        m_free_memory.store(value, std::memory_order_release);
    } else if (std::strcmp(import_name, "vkBindBufferMemory") == 0) {
        m_bind_buffer_memory.store(value, std::memory_order_release);
    } else if (std::strcmp(import_name, "vkMapMemory") == 0) {
        m_map_memory.store(value, std::memory_order_release);
    } else if (std::strcmp(import_name, "vkUnmapMemory") == 0) {
        m_unmap_memory.store(value, std::memory_order_release);
    } else if (std::strcmp(import_name, "vkFlushMappedMemoryRanges") == 0) {
        m_flush_mapped_memory_ranges.store(value, std::memory_order_release);
    } else if (std::strcmp(import_name, "vkQueueSubmit") == 0) {
        m_queue_submit.store(value, std::memory_order_release);
    } else if (std::strcmp(import_name, "vkCmdCopyBuffer") == 0) {
        m_cmd_copy_buffer.store(value, std::memory_order_release);
    } else if (std::strcmp(import_name, "vkCmdPushConstants") == 0) {
        m_cmd_push_constants.store(value, std::memory_order_release);
    } else if (std::strcmp(import_name, "vkCmdUpdateBuffer") == 0) {
        m_cmd_update_buffer.store(value, std::memory_order_release);
    } else if (std::strcmp(import_name, "vkCreateDescriptorPool") == 0) {
        m_create_descriptor_pool.store(value, std::memory_order_release);
    } else if (std::strcmp(import_name, "vkBindImageMemory") == 0) {
        m_bind_image_memory.store(value, std::memory_order_release);
    } else if (std::strcmp(import_name, "vkCmdCopyQueryPoolResults") == 0) {
        m_cmd_copy_query_pool_results.store(value, std::memory_order_release);
    } else if (std::strcmp(import_name, "vkCmdFillBuffer") == 0) {
        m_cmd_fill_buffer.store(value, std::memory_order_release);
    } else if (std::strcmp(import_name, "vkCmdCopyImageToBuffer") == 0) {
        m_cmd_copy_image_to_buffer.store(value, std::memory_order_release);
    }
}

} // namespace detroitvr
