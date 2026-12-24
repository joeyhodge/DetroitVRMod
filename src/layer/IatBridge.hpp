#pragma once

#include <cstddef>
#include <atomic>

namespace detroitvr {

struct IatHookBinding {
    const char* import_name{};
    void* replacement{};
    // Presentation imports are mandatory. Diagnostic commands are optional:
    // direct-import layouts vary and an absent optional command must not
    // disable Detroit's known-good presentation bridge.
    bool required{true};
};

// Detroit imports its Vulkan device functions directly from vulkan-1.dll. The
// loader attaches the layer for instance/device creation, but this narrow
// bridge makes the already-imported presentation calls observable as well.
class IatBridge {
public:
    static IatBridge& instance();

    bool install_vulkan_device_hooks(const IatHookBinding* bindings, std::size_t binding_count,
        bool require_present_optional_hooks = false);
    void* original(const char* import_name) const;

private:
    void store_original(const char* import_name, void* value);

    std::atomic_bool m_installed{};
    std::atomic_bool m_optional_incomplete{};
    std::atomic<void*> m_get_device_queue{};
    std::atomic<void*> m_create_swapchain{};
    std::atomic<void*> m_destroy_swapchain{};
    std::atomic<void*> m_get_swapchain_images{};
    std::atomic<void*> m_acquire_next_image{};
    std::atomic<void*> m_queue_present{};
    std::atomic<void*> m_create_image{};
    std::atomic<void*> m_destroy_image{};
    std::atomic<void*> m_create_image_view{};
    std::atomic<void*> m_create_sampler{};
    std::atomic<void*> m_create_semaphore{};
    std::atomic<void*> m_destroy_semaphore{};
    std::atomic<void*> m_destroy_sampler{};
    std::atomic<void*> m_destroy_image_view{};
    std::atomic<void*> m_create_render_pass{};
    std::atomic<void*> m_destroy_render_pass{};
    std::atomic<void*> m_create_framebuffer{};
    std::atomic<void*> m_destroy_framebuffer{};
    std::atomic<void*> m_allocate_command_buffers{};
    std::atomic<void*> m_free_command_buffers{};
    std::atomic<void*> m_reset_command_buffer{};
    std::atomic<void*> m_reset_command_pool{};
    std::atomic<void*> m_destroy_command_pool{};
    std::atomic<void*> m_end_command_buffer{};
    std::atomic<void*> m_destroy_device{};
    std::atomic<void*> m_begin_command_buffer{};
    std::atomic<void*> m_cmd_begin_render_pass{};
    std::atomic<void*> m_cmd_pipeline_barrier{};
    std::atomic<void*> m_cmd_wait_events{};
    std::atomic<void*> m_cmd_set_event{},m_cmd_reset_event{};
    std::atomic<void*> m_cmd_copy_image{};
    std::atomic<void*> m_cmd_clear_color_image{};
    std::atomic<void*> m_cmd_clear_depth_stencil_image{};
    std::atomic<void*> m_cmd_copy_buffer_to_image{};
    std::atomic<void*> m_cmd_clear_attachments{};
    std::atomic<void*> m_cmd_begin_query{};
    std::atomic<void*> m_cmd_end_query{};
    std::atomic<void*> m_cmd_end_conditional_rendering{};
    std::atomic<void*> m_cmd_begin_conditional_rendering{};
    std::atomic<void*> m_cmd_blit_image{};
    std::atomic<void*> m_cmd_resolve_image{};
    std::atomic<void*> m_cmd_next_subpass{};
    std::atomic<void*> m_cmd_end_render_pass{};

    std::atomic<void*> m_create_shader_module{};
    std::atomic<void*> m_destroy_shader_module{};
    std::atomic<void*> m_create_graphics_pipelines{};
    std::atomic<void*> m_create_compute_pipelines{};
    std::atomic<void*> m_destroy_pipeline{};
    std::atomic<void*> m_create_descriptor_set_layout{};
    std::atomic<void*> m_destroy_descriptor_set_layout{};
    std::atomic<void*> m_allocate_descriptor_sets{};
    std::atomic<void*> m_free_descriptor_sets{};
    std::atomic<void*> m_reset_descriptor_pool{};
    std::atomic<void*> m_destroy_descriptor_pool{};
    std::atomic<void*> m_create_pipeline_layout{};
    std::atomic<void*> m_destroy_pipeline_layout{};
    std::atomic<void*> m_update_descriptor_sets{};
    std::atomic<void*> m_cmd_bind_descriptor_sets{};
    std::atomic<void*> m_cmd_bind_pipeline{};
    std::atomic<void*> m_cmd_set_viewport{};
    std::atomic<void*> m_cmd_bind_vertex_buffers{};
    std::atomic<void*> m_cmd_bind_vertex_buffers2{};
    std::atomic<void*> m_cmd_bind_vertex_buffers2_ext{};
    std::atomic<void*> m_cmd_set_scissor{};
    std::atomic<void*> m_cmd_draw{};
    std::atomic<void*> m_cmd_draw_indexed{};
    std::atomic<void*> m_cmd_draw_indirect{};
    std::atomic<void*> m_cmd_draw_indexed_indirect{};
    std::atomic<void*> m_cmd_dispatch{};
    std::atomic<void*> m_cmd_dispatch_indirect{};
    std::atomic<void*> m_cmd_execute_commands{};
    std::atomic<void*> m_create_buffer{};
    std::atomic<void*> m_destroy_buffer{};
    std::atomic<void*> m_allocate_memory{};
    std::atomic<void*> m_free_memory{};
    std::atomic<void*> m_bind_buffer_memory{};
    std::atomic<void*> m_map_memory{};
    std::atomic<void*> m_unmap_memory{};
    std::atomic<void*> m_flush_mapped_memory_ranges{};
    std::atomic<void*> m_queue_submit{};
    std::atomic<void*> m_cmd_copy_buffer{};
    std::atomic<void*> m_cmd_push_constants{};
    std::atomic<void*> m_cmd_update_buffer{};
    std::atomic<void*> m_create_descriptor_pool{};
    std::atomic<void*> m_bind_image_memory{};
    std::atomic<void*> m_cmd_copy_query_pool_results{};
    std::atomic<void*> m_cmd_fill_buffer{};
    std::atomic<void*> m_cmd_copy_image_to_buffer{};
};

} // namespace detroitvr
