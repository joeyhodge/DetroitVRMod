#pragma once

#include "common/PrivateClusterInputs.hpp"
#include "common/StockProfile.hpp"
#include <algorithm>
#include "common/PrivateReflectionOptics.hpp"

#include "PrivateOcclusionFootprint.hpp"
#include "PrivateHbaoProjection.hpp"
#include "PrivateMotionReset.hpp"

#include "PrivateCameraTransaction.hpp"
#include "PrivateDisplayRaster.hpp"
#include "PrivateDisplayGeometry.hpp"
#include "PrivateAttachmentColor.hpp"
#include "PrivateCameraRasterState.hpp"
#include "PrivateDescriptorPages.hpp"
#include "FlatRecorderTiming.hpp"
#include "PrivateReflectionPipelineRecipe.hpp"
#include "PrivateSkinningReach.hpp"
#include "StockTextureUploadFences.hpp"
#include "StockHud.hpp"
#include "StockNativeTargets.hpp"
#include "common/QuanticShaderContract.hpp"
#include "common/PrivateSsrRayConstants.hpp"
#include "common/PrivateSsrFog.hpp"
#include "common/PrivateSssCamera.hpp"
#include "common/PrivateReflectionLens.hpp"

#include <atomic>
#include <list>
#include <map>
#include <bitset>
#include <mutex>
#include <new>
#include <optional>
#include <set>
#include <source_location>
#include <string>
#include <unordered_map>
#include <variant>
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#endif

namespace detroitvr {

struct NativeCameraPass;
struct NativeCameraPreparation;
struct QuanticUploadSlice;
struct NativeCameraViewport;
struct NativeCameraTemporal;

// Camera bytes enter through an observed CPU producer. Stock submit checks
// may temporarily map only exact, unmapped coherent input slices. Display
// vertices enter via a native publication or a guarded Vulkan unmap reader.
class PrivateCameraResources {
    friend class PrivateCameraPackedZone;
    friend class PrivateCameraPackedSubmit;
    friend class StockGeometryLab;
#if defined(_WIN32)
    // The driver hooks can re-enter on their own thread. Keep one recursive
    // ledger lock, but don't have every worker poll it during long submits.
    class LedgerMutex {
        CRITICAL_SECTION section;
        std::atomic_bool stock{};
        // A hint only: every successful acquisition still goes through the
        // recursive critical section. Waiters poll this read-only cache line
        // instead of fighting a worker updating the recursion count.
        alignas(64) std::atomic_bool busy{};
        using Clock=std::chrono::steady_clock;
        alignas(64) unsigned depth{};
        struct Hold {
            const char* name{};
            uint32_t line{};
            uint64_t ns{},calls{},longest{};
        };
        using Sites=std::array<Hold,128>;
        std::unique_ptr<Sites> sites;
        Hold* active{};
        Clock::time_point entered{};
        void acquired() noexcept {
            if(++depth!=1) return;
            busy.store(true,std::memory_order_relaxed);
            if(flat_recorder::enabled.load(std::memory_order_relaxed)) {
                if(!sites) sites.reset(new(std::nothrow) Sites{});
                if(!sites) return;
                entered=Clock::now();
                active=&sites->back();
            }
        }
    public:
        LedgerMutex() {
            if(!InitializeCriticalSectionEx(&section,0,0)) throw std::bad_alloc{};
        }
        ~LedgerMutex() { DeleteCriticalSection(&section); }
        LedgerMutex(const LedgerMutex&)=delete;
        LedgerMutex& operator=(const LedgerMutex&)=delete;
        void stock_recording() noexcept { stock.store(true,std::memory_order_relaxed); }
        void lock() noexcept {
            DVR_RECORD(Wait dvrWait);
            // Try once even when busy: a driver callback can be recursive.
            if(stock.load(std::memory_order_relaxed)) {
                if(try_lock()) return;
                for(unsigned i=1;i<48;++i) {
                    for(unsigned j=0;j<8;++j) YieldProcessor();
                    if(!busy.load(std::memory_order_relaxed) && try_lock()) return;
                }
            }
            DVR_ZONE("Recorder blocking lock");
            EnterCriticalSection(&section); acquired();
        }
        bool try_lock() noexcept {
            if(!TryEnterCriticalSection(&section)) return false;
            acquired();
            return true;
        }
        void identify(std::source_location site) noexcept {
            if(depth!=1 || !active) return;
            for(size_t n=0;n+1<sites->size();++n) {
                auto& s=(*sites)[(site.line()+n)%(sites->size()-1)];
                if(!s.name) { s.name=site.function_name();s.line=site.line(); }
                if(s.name==site.function_name() && s.line==site.line()) {active=&s;return;}
            }
        }
        auto sample() noexcept {
            std::scoped_lock guard(*this);
            if(!sites) return Sites{};
            auto out=*sites;
            for(auto& s:*sites) s.ns=s.longest=s.calls=0;
            return out;
        }
        void unlock() noexcept {
            const bool last=!--depth;
            if(last && active) {
                const auto t=uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now()-entered).count());
                active->ns+=t;++active->calls;
                if(active->longest<t) active->longest=t;
                active=nullptr;
            }
            if(last) busy.store(false,std::memory_order_relaxed);
            if(last) DVR_RECORD(release());
            LeaveCriticalSection(&section);
        }
    };
#else
    using LedgerMutex=std::recursive_mutex;
#endif
public:
    using Lock = std::unique_lock<LedgerMutex>;
    Lock lock(std::source_location site=std::source_location::current()) const {
        flat_recorder::Scope wait(flat_recorder::Phase::ResourceLock);
        Lock guard(m_mutex);
#if defined(_WIN32)
        m_mutex.identify(site);
#endif
        return guard;
    }
#if defined(_WIN32)
    auto sample_holds() const noexcept {return m_mutex.sample();}
#endif
    void reset();
    // Stock AFR follows the original GPU writes and final display fetch, not
    // the contents of the game's bindless material textures.
    void enable_stock_sample_filter(uint32_t viewport_slots=1,bool robust_buffers=false,StockMarkerLimits limits={});
    void configure_stock_selector_read(VkDevice device,PFN_vkMapMemory map,PFN_vkUnmapMemory unmap);
    void retire_stock_viewport_uploads(uint64_t frame_scope=0);
    static constexpr bool stock_sample_filter(VkDescriptorType type,uint32_t binding) noexcept {
        return type==VK_DESCRIPTOR_TYPE_SAMPLER || (binding!=0 &&
            (type==VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER || type==VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE));
    }
    bool skip_stock_sample(const VkWriteDescriptorSet& w) const noexcept {
        if(!stock_sample_filter(w.descriptorType,w.dstBinding)) return false;
        return w.descriptorType!=VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER || w.dstBinding>7 ||
            !m_stock_post_sets->could_contain(reinterpret_cast<uintptr_t>(w.dstSet));
    }
    void unsupported(std::source_location site=std::source_location::current());
    bool healthy() const;
    // A failed device ledger won't accept more observations until reset.
    // Hot wrappers can avoid locking it just to forward the original call.
    bool recording_available() const noexcept { return !m_failed.load(std::memory_order_acquire); }
    void enable_draw_journal(bool retain_submits=true);
    void enable_skinning_probe(bool only);
    bool maybe_skinning_set(VkDescriptorSet set) const noexcept {
        return m_skinning_sets.could_contain(reinterpret_cast<uintptr_t>(set));
    }
    bool redundant_descriptor_write(const Lock& guard,const VkWriteDescriptorSet& write,
        bool observation_tables_only=false) const noexcept;
    bool memoized_descriptor_noop(const VkWriteDescriptorSet& write) const noexcept;

    void layout(VkDescriptorSetLayout handle, const VkDescriptorSetLayoutCreateInfo& info);
    void destroy_layout(VkDescriptorSetLayout handle);
    void pipeline_layout(VkPipelineLayout handle, const VkPipelineLayoutCreateInfo& info);
    void destroy_pipeline_layout(VkPipelineLayout handle);
    void shader(VkShaderModule handle, const VkShaderModuleCreateInfo& info);
    void destroy_shader(VkShaderModule handle);
    void pipeline(VkPipeline handle, VkPipelineLayout layout, VkPipelineBindPoint point,
        std::span<const VkPipelineShaderStageCreateInfo> stages, bool supported);
    void destroy_pipeline(VkPipeline handle);
    void bind_pipeline(VkCommandBuffer command,VkPipelineBindPoint point,VkPipeline pipeline);
    void stock_graphics_pipeline(VkCommandBuffer command,VkPipeline pipeline);
    void stock_compute_pipeline(VkCommandBuffer command,VkPipeline pipeline);
    void graphics_raster(VkPipeline pipeline, const VkGraphicsPipelineCreateInfo& info);
    // Called under the resource lock immediately after the grading dispatch.
    bool stock_hud_pending(VkCommandBuffer cb,bool* immediate=nullptr) const noexcept;
    void stock_hud_place(VkCommandBuffer cb,StockHudLens lens) noexcept;
    void stock_prompt_mask_recorded(VkCommandBuffer cb,uint64_t pair) noexcept;
    struct HudSample {
        uint64_t pair{},vs{},fs{};
        VkViewport viewport{};
        VkRect2D scissor{};
        StockHudKind kind{};
        uint32_t raster_flags{};
    };
    std::optional<StockHudDraw> stock_hud_raster(VkCommandBuffer cb,bool indexed,uint32_t count,
        HudSample* sample=nullptr,bool marker_only=false) noexcept;
    void set_viewports(VkCommandBuffer command, uint32_t first, std::span<const VkViewport> values);
    void set_scissors(VkCommandBuffer command, uint32_t first, std::span<const VkRect2D> values);
    void bind_vertices(VkCommandBuffer command, uint32_t first, std::span<const VkBuffer> buffers,
        std::span<const VkDeviceSize> offsets);
    void invalidate_vertex_bindings(VkCommandBuffer command);
    void bind_index(VkCommandBuffer command,VkBuffer buffer,VkDeviceSize offset,VkIndexType type);
    void set_line_width(VkCommandBuffer command,float value);
    void set_depth_bias(VkCommandBuffer command,float constant,float clamp,float slope);
    void set_blend_constants(VkCommandBuffer command,const float* values);
    void set_depth_bounds(VkCommandBuffer command,float minimum,float maximum);
    void set_stencil(VkCommandBuffer command,VkDynamicState state,VkStencilFaceFlags faces,uint32_t value);
    void invalidate_draw_state(VkCommandBuffer command,VkDynamicState state);
    void pool(VkDescriptorPool handle, const VkDescriptorPoolCreateInfo& info);
    void reset_pool(VkDescriptorPool handle, bool destroyed);
    void allocated(const VkDescriptorSetAllocateInfo& info, std::span<const VkDescriptorSet> sets);
    void freed(std::span<const VkDescriptorSet> sets);
    void updated(std::span<const VkWriteDescriptorSet> writes, std::span<const VkCopyDescriptorSet> copies);
    void updated_locked(const Lock& guard,std::span<const VkWriteDescriptorSet> writes,std::span<const VkCopyDescriptorSet> copies);
    void buffer(VkBuffer handle, const VkBufferCreateInfo& info);
    void destroy_buffer(VkBuffer handle);
    void memory(VkDeviceMemory handle, const VkMemoryAllocateInfo& info, VkMemoryPropertyFlags properties = 0);
    void free_memory(VkDeviceMemory handle);
    void bind_memory(VkBuffer buffer, VkDeviceMemory memory, VkDeviceSize offset);
    void image(VkImage image, const VkImageCreateInfo& info);
    const char* native_eye_storage(StockNativeTargets::Binding& storage, uint32_t width, uint32_t height,
                                   uint32_t format) const;
    void survey_native_targets(const StockNativeTargets& bank);
    std::pair<uint64_t,uint32_t> native_target_framebuffers() const;
    void destroy_image(VkImage image);
    void swapchain(VkSwapchainKHR swapchain, const VkSwapchainCreateInfoKHR& info);
    void swapchain_images(VkSwapchainKHR swapchain, std::span<const VkImage> images, VkResult result);
    void destroy_swapchain(VkSwapchainKHR swapchain);
    void configure_image_aliasing(const VkDeviceCreateInfo& info,VkDeviceSize buffer_image_granularity=0);
    bool needs_alias_requirements(VkImage image, VkDeviceMemory memory) const;
    void bind_image_memory(VkImage image, VkDeviceMemory memory, VkDeviceSize offset, VkDeviceSize size,
        bool alias_does_not_require_dedicated_memory = false);
    void image_view(VkImageView view, const VkImageViewCreateInfo& info);
    void destroy_image_view(VkImageView view);
    void sampler(VkSampler sampler, const VkSamplerCreateInfo& info);
    void semaphore(VkSemaphore semaphore, const VkSemaphoreCreateInfo& info);
    void forget_semaphore(VkSemaphore semaphore,bool presenting=false);
    void suspend_binary_sync(std::source_location site=std::source_location::current());
    bool stock_binary_sync_active() const {
        const auto guard=lock();return !m_failed && !m_binary_sync_suspended;
    }
    void destroy_sampler(VkSampler sampler);
    bool sampler_current(VkSampler sampler, uint64_t generation) const;
    void render_pass(VkRenderPass pass, const VkRenderPassCreateInfo& info);
    void destroy_render_pass(VkRenderPass pass);
    void framebuffer(VkFramebuffer framebuffer, const VkFramebufferCreateInfo& info);
    void destroy_framebuffer(VkFramebuffer framebuffer);
    void begin_render_pass(VkCommandBuffer command, const VkRenderPassBeginInfo& info,
        VkSubpassContents contents = VK_SUBPASS_CONTENTS_INLINE);
    void next_subpass(VkCommandBuffer command);
    void end_render_pass(VkCommandBuffer command);
    void mapped(VkDeviceMemory memory, VkDeviceSize offset, VkDeviceSize size, uintptr_t pointer,
        const Lock& held={});
    using HostReader = bool (*)(uintptr_t, void*, size_t) noexcept;
    static constexpr size_t max_scene_color_constants=2816;
    // Called only BEFORE the real unmap, under the wrapper's lock. No candidate
    // is current until unmapped() confirms the matching call has completed.
    void before_unmap(VkDeviceMemory memory,HostReader read,HostReader read_viewport=nullptr,const Lock& held={});
    void unmapped(VkDeviceMemory memory,const Lock& held={});
    void enable_material_uploads();
    bool tracks_material_uploads() const noexcept { return m_material_uploads.load(std::memory_order_relaxed); }
    // Called before any potentially overlapping GPU write is recorded. It
    // invalidates CPU snapshots of all aliases, not just this buffer handle.
    struct WriteOrigin {
        VkCommandBuffer command{};
        uint64_t recording{}, event{}, digest{};
        uint32_t set{UINT32_MAX}, binding{UINT32_MAX}, element{UINT32_MAX};
        const char* kind{};
        uint64_t resource_generation{};
    };
    void gpu_write(VkBuffer buffer, VkDeviceSize offset, VkDeviceSize size,VkCommandBuffer command={},
        const WriteOrigin* origin=nullptr,std::source_location site=std::source_location::current());
    // AFTER forwarding a real transfer/query/fill/update command. Separate from
    // record-time CPU snapshot invalidation: submitted aliases need its order.
    void buffer_write(VkCommandBuffer command, VkBuffer buffer, VkDeviceSize offset, VkDeviceSize size);
    // AFTER a real raw copy; preserve the source interval as well as its write.
    void buffer_copy(VkCommandBuffer command, VkBuffer source, VkBuffer destination, const VkBufferCopy& region);
    void gpu_memory(VkDeviceMemory memory);
    // BEFORE an actual native Map caller writes, including an unowned camera
    // or non-camera producer. Invalidates immutable snapshots of mapped aliases
    // without declaring a GPU write or reading any process memory.
    void cpu_write_pointer(uintptr_t pointer,VkDeviceSize size,uintptr_t native_resource=0,
        std::source_location site=std::source_location::current(),uintptr_t caller_rva=0,uint64_t viewport_copy=0);

    struct Upload {
        uint64_t source{}; // native producer lineage token, not a buffer index
        VkBuffer buffer{};
        VkDeviceSize offset{};
        uintptr_t mapped_pointer{};
        std::span<const std::byte> bytes;
        std::shared_ptr<const NativeCameraPass> native_pass;
        std::shared_ptr<const NativeCameraViewport> native_viewport;
        std::shared_ptr<const NativeCameraTemporal> native_temporal;
    };
    enum class UploadRejection : uint8_t { None, InvalidSource, UntrackedBuffer, UntrackedMemory,
        StaleSlice, GpuWrite, Unmapped, PointerMismatch, Budget };
    enum class TaintChange : uint8_t { Unchanged, Range, ImageBinding, Unbounded, IntervalBudget };
    struct ImageBindingRange {
        VkDeviceSize offset{},size{};
        VkImageTiling tiling{VK_IMAGE_TILING_MAX_ENUM};
    };
    struct UploadWriteEvidence {
        VkDeviceMemory allocation{};
        uint64_t generation{};
        VkDeviceSize begin{}, bytes{}, write_begin{}, write_bytes{};
        TaintChange cause{};
        uintptr_t writer{};
        WriteOrigin origin;
        std::source_location site;
        VkQueue queue{};
        uint64_t submit{}, execution{};
        bool trace_available{};
        std::weak_ptr<const uint64_t> image_lifetime;
        ImageBindingRange image_binding;
        std::optional<uint32_t> stock_first;
    };
    bool cpu_upload(const Upload& upload, UploadRejection* rejection = nullptr,UploadWriteEvidence* evidence=nullptr);
    void enable_viewport_trace();

    // Commands are independently generational. Unknown/reset recordings and
    // layout-disturbed bindings never resolve using a previous handle's state.
    void commands(VkCommandPool pool, VkCommandBufferLevel level, std::span<const VkCommandBuffer> commands);
    void stock_sync_pool(VkCommandPool pool,VkQueueFlags supported_stages);
    void free_commands(std::span<const VkCommandBuffer> commands);
    void reset_command_pool(VkCommandPool pool, bool destroyed);
    void reset_command(VkCommandBuffer command);
    void begin(VkCommandBuffer command, VkResult result, const VkCommandBufferBeginInfo* info = nullptr);
    void conditional_rendering(VkCommandBuffer command);
    void end(VkCommandBuffer command, VkResult result);
    void executed(VkCommandBuffer primary, std::span<const VkCommandBuffer> secondary);
    void bind(VkCommandBuffer command, VkPipelineBindPoint point, VkPipelineLayout layout,
        uint32_t first_set, std::span<const VkDescriptorSet> sets, std::span<const uint32_t> offsets);
    // Stock Vulkan callbacks only. Resolve bind arguments at the draw or
    // dispatch under its normal resource lock, never at GPU submission.
    void stock_bind(VkCommandBuffer, VkPipelineLayout layout, uint32_t first,
        std::span<const VkDescriptorSet> sets, std::span<const uint32_t> offsets,
        VkPipelineBindPoint point=VK_PIPELINE_BIND_POINT_GRAPHICS);
    void stock_vertices(VkCommandBuffer, uint32_t first,
        std::span<const VkBuffer> buffers, std::span<const VkDeviceSize> offsets);
    // Unknown pipelines remain conservative. An exact observed pipeline may
    // preserve storage inputs only with all-member NonWritable proof.
    void potential_shader_writes(VkCommandBuffer command, VkPipelineBindPoint point,const Lock& held={});

    struct Source {
        CameraSourceGeneration generation;
        uint64_t layout_generation{}, pipeline_layout_generation{}, recording_generation{}, producer{};
        VkDescriptorSet set{};
        VkDescriptorSetLayout layout{};
        VkPipelineLayout pipeline_layout{};
        VkBuffer buffer{};
        VkDeviceSize buffer_size{}, offset{}, range{};
        uint32_t set_index{}, binding{}, element{};
        VkDescriptorPoolCreateFlags pool_flags{};
        std::vector<VkDescriptorSetLayoutBinding> bindings;
        std::vector<CameraDescriptorElements> initialized;
        std::vector<uint32_t> dynamic_offsets;
        std::vector<std::byte> bytes;
        std::shared_ptr<const NativeCameraPass> native_pass;
        std::shared_ptr<const NativeCameraViewport> native_viewport;
        std::shared_ptr<const NativeCameraTemporal> native_temporal;
        PrivateCameraDescriptorPlan plan(bool viewport, size_t pass_index) const;
    };
    // Hold lock() across resolve, private clone, the original draw/dispatch,
    // and restoration. The wrappers hold the same lock across actual Vulkan
    // mutations, not just the subsequent metadata notification.
    std::optional<Source> resolve(VkCommandBuffer command, VkPipelineBindPoint point,
        uint32_t set_index, uint32_t binding, uint32_t element, bool mutable_snapshot = false) const;
    // Exact original HBAO and its observed publication, never a mapped scan.
    std::optional<Source> hbao_source(VkCommandBuffer command) const;
    struct CameraSource {
        QuanticCameraBindingContract contract;
        Source source;
        VkPipeline pipeline{};
        uint64_t pipeline_generation{};
    };
    // Exact original binding and native upload; ABI reflection alone still
    // does not prove gl_Position, a complete family, or final image linkage.
    std::vector<CameraSource> camera_sources(VkCommandBuffer command,VkPipelineBindPoint point) const;

    struct CommandPoint {
        VkCommandBuffer command{};
        uint64_t recording{}, order{};
        VkPipeline pipeline{};
        uint64_t pipeline_generation{};
        VkPipelineBindPoint bind_point{};
        bool operator==(const CommandPoint&) const = default;
    };
    struct BoundSet {
        CommandPoint command;
        VkDescriptorSet set{};
        VkDescriptorSetLayout layout{};
        VkPipelineLayout pipeline_layout{};
        VkDescriptorPool pool{};
        uint64_t generation{}, layout_generation{}, pipeline_layout_generation{}, pool_generation{};
        uint32_t index{};
        VkDescriptorPoolCreateFlags pool_flags{};
        std::vector<VkDescriptorSetLayoutBinding> bindings;
        std::vector<CameraDescriptorElements> initialized;
        std::vector<uint32_t> offsets;
        uint64_t allocation_generation{}, binding_generation{};
    };
    std::optional<CommandPoint> command_point(VkCommandBuffer command, VkPipelineBindPoint point) const;
    // Unlike resolve(), this inspects GPU-owned buffer bindings without trying
    // to recover CPU camera bytes. Mutable snapshots require a registered
    // forwarding lease before any private bind; they are not admission proof.
    std::optional<BoundSet> bound_set(VkCommandBuffer command, VkPipelineBindPoint point, uint32_t index,
        bool mutable_snapshot = false) const;
    bool descriptor_current(const BoundSet& snapshot, bool mutable_snapshot = false) const;
    bool register_descriptor_updates(const BoundSet& source, const PrivateCameraDescriptor& clone,
        std::span<const PrivateCameraBufferBinding> replacements);
    bool descriptor_updates_current(const PrivateCameraDescriptorLease& lease, const BoundSet& source) const;

    enum class ShaderCommand { Draw, DrawIndexed, DrawIndirect, DrawIndexedIndirect, Dispatch, DispatchIndirect };
    enum class ReflectionAuxiliary { Unknown, ClearColor, SubsurfaceHorizontal, SubsurfaceComposite, Volumetric };
    struct ShaderBufferAccess {
        VkBuffer buffer{};
        VkDeviceMemory allocation{};
        uint64_t buffer_generation{}, allocation_generation{}, descriptor_generation{};
        VkDeviceSize offset{}, range{}, allocation_offset{};
        uint32_t set{}, binding{}, element{};
        bool read_only{};
        std::optional<QuanticCameraBufferRole> camera_role;
        bool update_after_bind{}; // recorded contents are NOT frozen execution proof
        VkShaderStageFlags stages{};
        VkDescriptorSet descriptor_set{};
        uint64_t binding_generation{};
        VkBufferUsageFlags usage{};
        std::array<uint32_t,4> concurrent_families{};
        uint32_t concurrent_family_count{};
    };
    struct ImageSlice {
        VkImage image{}; VkImageView view{}; VkDeviceMemory allocation{};
        uint64_t image_generation{}, view_generation{}, allocation_generation{};
        VkDeviceSize memory_offset{}, memory_size{};
        VkImageSubresourceRange subresource{};
        VkExtent3D extent{};
        VkFormat format{};
        VkSampleCountFlagBits samples{};
        VkSwapchainKHR swapchain{};
        uint64_t swapchain_generation{}; // observer creation generation, NOT an acquire ticket
        uint32_t swapchain_index{UINT32_MAX};
        // Creation format is resource identity; format above is the accessing
        // view's interpretation (e.g. R32_UINT storage / RGB9E5 sampling).
        VkFormat storage_format{VK_FORMAT_UNDEFINED};
        VkImageUsageFlags usage{};
        VkSharingMode sharing{VK_SHARING_MODE_MAX_ENUM};
        VkComponentMapping components{};
        std::array<uint32_t, 4> concurrent_families{};
        uint32_t concurrent_family_count{};
        VkImageType dimension{VK_IMAGE_TYPE_2D};
    };
    struct BufferSlice {
        VkBuffer buffer{}; VkDeviceMemory allocation{};
        uint64_t buffer_generation{}, allocation_generation{};
        VkDeviceSize offset{}, size{}, memory_offset{};
        bool operator==(const BufferSlice&) const = default;
        // The pinned B28 shader reads two 400-byte rows per viewport.
        // Never rebase the descriptor or compact its shader indices.
        std::optional<BufferSlice> viewport_pair(uint32_t first) const noexcept {
            if(size%400 || size>400*512 || size<800 || first>size/400-2 ||
                offset>UINT64_MAX-size || memory_offset>UINT64_MAX-size) return {};
            auto pair=*this;
            pair.offset+=first*400;pair.memory_offset+=first*400;pair.size=800;
            return pair;
        }
    };
    struct MaterialUploadWord {
        BufferSlice slice;
        uint64_t publication{};
        uintptr_t caller_rva{};
        bool native{};
    };
    static constexpr size_t material_upload_fields=5;
    using MaterialUploadValues=std::array<uint32_t,material_upload_fields>;
    struct NativeMaterialUpload {
        BufferSlice record;
        uint64_t map_generation{};
        uintptr_t pointer{}, caller_rva{};
        std::array<uint64_t,material_upload_fields> versions{};
    };
    std::optional<NativeMaterialUpload> begin_material_upload(VkBuffer buffer,VkDeviceSize offset,VkDeviceSize bytes,
        uintptr_t pointer,uintptr_t caller_rva);
    std::optional<MaterialUploadValues> sample_material_upload(const NativeMaterialUpload&,HostReader read) const;
    void complete_material_upload(const NativeMaterialUpload&,const MaterialUploadValues&);
    std::optional<BufferSlice> current_buffer_slice(VkBuffer buffer,VkDeviceSize offset,VkDeviceSize size) const {
        const auto guard=lock();
        return m_failed ? std::nullopt : buffer_slice(buffer,offset,size);
    }
    std::optional<uint64_t> stock_matrix_host_epoch(const BufferSlice& slice) const;
    struct StockImageConflict {
        const char* reason{};
        uint64_t allocation_generation{}, image_generation{};
        VkDeviceSize buffer_begin{}, buffer_bytes{}, image_begin{}, image_end{}, granularity{};
        ImageBindingRange binding;
        VkExtent3D extent{};
        VkImageUsageFlags usage{};
    };
    VkDeviceSize stock_image_free_prefix(const BufferSlice& slice,StockImageConflict* conflict=nullptr,
        std::span<uint32_t> matrix_selectors={}) const;
    bool filter_stock_matrix_pages(const BufferSlice& slice,std::span<uint32_t> selectors,StockImageConflict& conflict) const {
        if(selectors.empty() || selectors.size()>slice.size/256 || slice.size%256) return false;
        stock_image_free_prefix(slice,&conflict,selectors);
        return std::ranges::any_of(selectors,[](uint32_t i){return i!=UINT32_MAX;});
    }
    bool stock_excludes_image_aliases(const BufferSlice& slice,StockImageConflict* conflict=nullptr) const {
        return slice.size && stock_image_free_prefix(slice,conflict)==slice.size;
    }
    struct DisplayVertices {
        BufferSlice slice;
        uint64_t publication{};
        std::array<std::byte,PrivateDisplayVertexLayout::bytes> bytes{};
        uint64_t write_epoch{};
        uintptr_t mapped_pointer{};
        bool native_unmap{};
    };
    struct ClusterReplacement {
        PrivateCameraImageLineage::Camera camera;
        CommandPoint point;
        VkDescriptorSet original{};
        VkDescriptorSetLayout layout{};
        uint64_t generation{}, bindings{};
        uint8_t pass{};
        PrivateClusterInputs source;
        std::array<PrivateCameraSharedBuffer,3> uploads;
        PrivateCameraDescriptorLease descriptor;
    };
    std::optional<ClusterReplacement> cluster_for_dispatch(VkCommandBuffer command,
        std::array<uint32_t,3> groups,const PrivateCameraImageLineage::Camera& camera,HostReader read) const;
    bool cluster_dispatched(ClusterReplacement replacement);
    struct HbaoUniform {
        CommandPoint dispatch;
        BufferSlice slice;
        VkDescriptorSet descriptor_set{};
        uint64_t binding_generation{}, descriptor_generation{}, map_generation{};
        VkImageView depth_view{}, pyramid_view{};
        uint64_t depth_view_generation{}, pyramid_view_generation{};
        std::array<uint32_t,3> groups{};
        PrivateHbaoProjection::Constants bytes{};
        bool operator==(const HbaoUniform&) const = default;
    };
    struct HbaoReplacement {
        HbaoUniform original;
        uint64_t transaction{};
        PrivateCameraDescriptorLease descriptor;
        PrivateCameraSharedPipeline pipeline;
        PrivateCameraSharedBuffer constants;
        PrivateHbaoProjection::Constants uploaded{};
    };
    bool hbao_dispatched(const CommandPoint& point,HbaoReplacement replacement);
    // Only the exact bound set 0 / B52 slice. Compare against the original
    // submit's witness; matching at recording time alone is insufficient.
    std::optional<HbaoUniform> hbao_uniform_for_dispatch(VkCommandBuffer command,
        std::array<uint32_t,3> groups,HostReader read) const;
    struct DisplayVertexUpload {
        BufferSlice slice;
        uint64_t write_epoch{};
        uintptr_t mapped_pointer{};
    };
    // Native Map/Unmap can complete a write without Vk-unmapping the allocation.
    // An exact Map ticket and unchanged mapping/write epoch are required; this
    // never recovers startup bytes from a late memory scan.
    std::optional<DisplayVertexUpload> begin_vertex_upload(VkBuffer buffer, uintptr_t mapped_pointer) const;
    bool complete_vertex_upload(const DisplayVertexUpload& upload, std::span<const std::byte> bytes);
    // Resolve the allocation interval only while this exact CPU publication
    // still exists. A recycled buffer or newer upload is not the same source.
    std::optional<BufferSlice> source_slice(const Source& source) const;
    struct ShaderImageAccess {
        ImageSlice image;
        VkImageLayout layout{};
        uint64_t descriptor_generation{};
        uint32_t set{}, binding{}, element{};
        bool read_only{}, update_after_bind{};
        VkShaderStageFlags stages{};
        VkDescriptorType type{VK_DESCRIPTOR_TYPE_MAX_ENUM};
        VkDescriptorSet descriptor_set{};
        uint64_t binding_generation{};
        VkSampler sampler{};
        uint64_t sampler_generation{};
        bool sampler_lod_zero{};
        bool sampler_nearest_clamp{};
        bool sampler_linear_clamp{};
        bool sampler_lod_zero_and_one{};
    };
    using ImageAccessList = std::vector<ShaderImageAccess>;
    struct MotionBinding {
        PrivateCameraImageBinding sample;
        BufferSlice history;
        uint64_t contents{}, producer{};
        std::optional<PrivateMotionReset::Constants> reset_constants;
    };
    std::optional<std::vector<ShaderBufferAccess>> buffer_accesses(VkCommandBuffer command, VkPipelineBindPoint point) const;
    enum AttachmentRole : uint32_t { Input = 1, Color = 2, Resolve = 4, DepthStencil = 8, Preserve = 16 };
    struct Attachment {
        ImageSlice image;
        uint32_t index{}, roles{};
        VkImageLayout layout{};
        VkAttachmentDescription description{};
        uint32_t color_slot{UINT32_MAX};
    };
    struct RenderPassScope {
        VkRenderPass render_pass{}; VkFramebuffer framebuffer{};
        uint64_t render_pass_generation{}, framebuffer_generation{};
        uint32_t subpass{}; VkRect2D area{};
        bool single_subpass{};
        std::vector<Attachment> attachments;
        std::vector<VkSubpassDependency> dependencies; // literal declarations, NOT resolved synchronization
        bool has_opaque_alias{};
    };
    struct StockColorTarget {
        // A depth-only pass supplies its bounds but no color generation.
        VkRect2D area{};
        uint64_t generation{},depth{};
    };
    StockColorTarget stock_color_target(VkCommandBuffer cb) const noexcept;
    std::optional<Attachment> stock_guard_depth(VkCommandBuffer cb,VkExtent2D extent) const noexcept;
    std::optional<Attachment> stock_motion_target(VkCommandBuffer cb,VkExtent2D extent,bool raw_depth) const noexcept;
    // Owned creation data for the simple single-subpass MRTs. A template
    // passed to vkCreateGraphicsPipelines need not be the active render pass.
    struct PlainGraphicsPass {
        VkRenderPass handle{};
        uint64_t generation{};
        std::vector<VkAttachmentDescription> attachments;
        std::vector<VkAttachmentReference> colors;
        VkAttachmentReference depth{};
        std::vector<VkSubpassDependency> dependencies;
    };
    std::optional<PlainGraphicsPass> plain_graphics_pass(VkRenderPass pass,uint64_t generation) const;
    std::optional<PlainGraphicsPass> pipeline_graphics_pass(VkPipeline pipeline,uint64_t generation) const;
    bool packed_world_secondary_candidate(VkCommandBuffer command) const;
    bool packed_reflection_tail_candidate(VkCommandBuffer command) const;
    bool defer_packed_world_secondary(VkCommandBuffer command,uint64_t transaction);
    struct PackedWriterSource {
        uint64_t generation{};
        uint32_t slot{};
        VkShaderModule fragment{};
        PlainGraphicsPass pass;
        std::shared_ptr<const std::vector<uint32_t>> fragment_words;
    };
    void enable_packed_writer_sources();
    std::optional<PackedWriterSource> packed_writer_source(VkPipeline pipeline) const;
    bool current_writer_source(VkPipeline native,uint64_t generation,const VkGraphicsPipelineCreateInfo& original,
        VkShaderModule fragment,std::span<const uint32_t> source,uint32_t slot) const;
    struct DrawBindings {
        struct Vertex {uint32_t binding;BufferSlice slice;};
        struct Index {BufferSlice slice;VkIndexType type;};
        struct Set {
            uint32_t index{};
            VkDescriptorSet set{};
            uint64_t allocation{},generation{};
            std::vector<uint32_t> offsets;
        };
        VkPipelineLayout layout{};
        uint64_t layout_generation{};
        PrivateCameraRasterState::Snapshot raster;
        std::vector<Vertex> vertices;
        std::optional<Index> index;
        std::vector<Set> sets;
        bool mutable_descriptors{};
        size_t bytes() const noexcept;
    };
    struct GeneratedDrawRead {
        uint64_t transaction{};
        BufferSlice output;
        std::vector<uint32_t> lanes;
    };
    struct ShaderBufferRejection {
        const char* reason{};
        uint32_t set{}, binding{}, element{UINT32_MAX};
        VkShaderStageFlags stages{};
        uint64_t shader_digest_prefix{};
        VkDescriptorSet requested_set{};
        VkDescriptorSetLayout expected_layout{};
    };
    struct ShaderImageRejection {
        const char* reason{};
        uint32_t set{UINT32_MAX}, binding{UINT32_MAX}, element{UINT32_MAX};
        VkShaderStageFlags stages{};
        uint64_t shader_digest_prefix{};
        VkImageView view{};
        VkImage image{};
        uint64_t view_generation{}, image_generation{};
    };
    struct RecordedCameraCommand {
        // Simulator-only geometry branch. Observe the original index binding
        // at the draw, not at the end of a reused secondary command buffer.
        struct GeometrySource {
            uint64_t vs{},fs{};
            DrawBindings::Index index{};
        };
        uint64_t order{};
        ShaderCommand kind{};
        bool potential_work{}, access_reflected{}, buffer_bindings_complete{};
        bool packed_replay{}; // Effective bindings captured by the private emitter, not an eye proof.
        bool attachment_writes_only{};
        uint64_t packed_world_transaction{};
        std::shared_ptr<const GeneratedDrawRead> packed_generated_read;
        VkPipeline pipeline{};
        uint64_t pipeline_generation{};
        bool display_program{};
        bool stock_grade{},stock_focus{},stock_bloom{};
        PrivateAttachmentColor attachment_color{};
        std::optional<PrivateDisplayRaster> display_raster;
        std::shared_ptr<const DisplayVertices> display_vertices;
        QuanticTemporalShader temporal_program{};
        QuanticMotionShader motion_program{};
        bool occlusion_writer{};
        bool occlusion_preparation{};
        std::shared_ptr<const HbaoReplacement> hbao_replacement;
        uint32_t occlusion_color_outputs{};
        bool occlusion_downsample{};
        bool occlusion_tile_reduce{};
        bool scene_zone_reflection{};
        uint8_t reflection_cluster_pass{};
        std::shared_ptr<const ClusterReplacement> cluster_replacement;
        ReflectionAuxiliary reflection_auxiliary{};
        uint32_t scene_zone_writer_slots{}, scene_zone_object_bytes{};
        struct ZoneBinding {
            VkDescriptorSet set{}; uint64_t generation{}; VkDeviceSize dynamic_offset{}; uint32_t elements{};
        };
        std::array<std::optional<ZoneBinding>,2> zone_bindings;
        // Resolve only the table elements reachable by the indexed draw at submit.
        std::optional<ZoneBinding> position_table,tangent_table;
        struct DepthAlphaTables {
            ZoneBinding materials, textures;
            QuanticDepthAlphaSelector selector;
        };
        std::optional<DepthAlphaTables> depth_alpha;
        std::optional<std::array<uint32_t,3>> dispatch;
        bool inside_render_pass{};
        struct DrawArguments {
            uint32_t vertices{}, instances{}, first_vertex{}, first_instance{};
        };
        std::optional<DrawArguments> draw;
        struct IndexedArguments {
            uint32_t indices{}, instances{}, first_index{};
            int32_t vertex_offset{};
            uint32_t first_instance{};
        };
        struct IndirectArguments {
            VkBuffer buffer{};
            VkDeviceSize offset{};
            uint32_t count{}, stride{};
        };
        struct IndexedIndirectSource {
            BufferSlice arguments;
            uint32_t count{}, stride{};
        };
        // Only retained for exact indexed matrix readers or scene-zone writers.
        std::optional<std::variant<IndexedArguments, IndexedIndirectSource>> indexed;
        std::shared_ptr<const DrawBindings> draw_bindings;
        bool direct_pass_matrix_reader{};
        bool original_matrix_writer{}, original_matrix_reader{};
        uint64_t atlas_schedule{};
        bool walking_probe_draw{};
        struct SkinningWriter {
            VkDescriptorSet set{};
            uint64_t allocation{},binding_generation{};
            uint8_t variant{};
        };
        // Only a possible write footprint. Bindless read coverage is unknown.
        std::optional<SkinningWriter> skinning_writer;
        // Resource identities only: GPU-owned generated output is never read
        // as CPU camera memory. Submit/barrier and index coverage are separate.
        std::vector<ShaderBufferAccess> buffers;
        bool image_bindings_complete{};
        std::shared_ptr<const ImageAccessList> images;
        std::shared_ptr<const RenderPassScope> render_scope;
        // Immutable native input/descriptor versions at the ORIGINAL command.
        // Indirect argument values and generated model indices remain unproven.
        std::vector<std::shared_ptr<const CameraSource>> cameras;
        struct Redirection {
            uint64_t transaction{};
            uint32_t member{};
            std::vector<PrivateCameraBufferBinding> replacements;
            uint32_t set{};
            PrivateCameraDescriptorLease updates;
            std::optional<MotionBinding> motion;
        };
        std::vector<Redirection> redirections;
        std::optional<ShaderImageAccess> original_motion_sample;
        struct GeneratedSeed {
            CommandPoint original;
            BufferSlice source;
            PrivateCameraSharedBuffer destination;
            std::array<uint32_t,3> groups{};
            uint32_t program{};
        };
        // Original dispatch -> GPU copy -> private dispatch, in this recording.
        // Retained tail bytes are current native contents, NOT per-eye history.
        std::optional<GeneratedSeed> generated_seed;
        struct TemporalRedirection {
            uint64_t transaction{};
            uint32_t member{};
            PrivateCameraDescriptorLease descriptor;
            ShaderBufferAccess original_constants;
            PrivateCameraSharedBuffer constants;
            std::array<PrivateCameraSharedImage,3> previous; // color, depth, speed/flags
            // Empty for native reuse; reset records its ACTUAL private pipeline
            // separately from the superseded source pipeline above.
            PrivateCameraSharedPipeline reset_pipeline;
            bool full_reset_outputs{}; // Validated immutable dispatch constants and exact output extents.
        };
        // Actual private descriptor accesses, not the game's superseded history.
        // This is NOT camera membership or a final-image/culling certificate.
        std::optional<TemporalRedirection> temporal_redirection;
        struct UniformWitness {
            BufferSlice constants;
            uint64_t contents{}, producer{};
            uint64_t map_generation{};
            HostReader reader{};
            std::vector<std::byte> mapped_bytes;
        };
        struct SsrReset {
            uint64_t transaction{};
            PrivateCameraSharedPipeline pipeline;
            UniformWitness uniform;
        };
        std::shared_ptr<const SsrReset> ssr_reset;
        struct SsrRay {
            uint64_t transaction{};
            PrivateCameraDescriptorLease descriptor;
            ShaderBufferAccess original_constants;
            UniformWitness native;
            PrivateCameraSharedBuffer constants;
            PrivateCameraSharedImage zero_motion;
            stereo::Matrix4 applied_projection{};
        };
        std::shared_ptr<const SsrRay> ssr_ray;
        struct SsrMipPublication {
            uint32_t mip{};
            UniformWitness uniform;
        };
        std::shared_ptr<const SsrMipPublication> ssr_mip;
        // Only from the actual cloned B52/B53 host uploads in a packed tail.
        std::shared_ptr<const PrivateSsrFogCamera> ssr_fog;
        std::optional<PrivateSssCamera> sss_camera;
        std::shared_ptr<const PrivateReflectionLens> reflection_lens;
        struct ReflectionProbes {
            PrivateCameraImageLineage::Camera camera;
            BufferSlice cluster, probes;
            PrivateCameraSharedBuffer cluster_upload, probe_upload;
        };
        std::shared_ptr<const ReflectionProbes> reflection_probes;
        PrivateReflectionCoverage reflection_coverage;
        struct SceneColorPublication {
            QuanticSceneColorShader program{};
            BufferSlice constants;
            uint64_t contents{}, producer{};
            uint64_t map_generation{};
            HostReader reader{};
            std::vector<std::byte> mapped_bytes;
        };
        // The pinned no-texture triangle only supplies covered zero velocity
        // if both exact source uniform versions survive to original submit.
        std::shared_ptr<const std::array<UniformWitness,2>> neutral_velocity;
        // The raster state alone does not prove that a depth-copy draw covers
        // the whole attachment. Keep both the immutable triangle and its UVs.
        std::optional<UniformWitness> raw_depth_uv;
        std::shared_ptr<const DisplayVertices> ao_mip0_vertices;
        // Exact full-output footprint; not a proof of the upstream world.
        std::optional<SceneColorPublication> scene_color;
        ShaderBufferRejection buffer_rejection;
        ShaderImageRejection image_rejection;
        std::shared_ptr<const GeometrySource> geometry;
    };
    // Only a sampling policy for reflected offscreen attachment-only draws.
    // This never constitutes evidence. Submission resolves tables, indirect
    // arguments, matrix lanes, generations and visibility for retained calls.
    struct StockDepthSamples {
        uint8_t attempts{}, coverage{};
        bool full() const noexcept { return attempts>=4 || coverage>=2; }
        bool limit() const noexcept;
        void observe(const RecordedCameraCommand& call) noexcept;
    };
    struct CameraRecording;
    struct SecondaryExecution {
        uint64_t order{};
        VkCommandBuffer command{};
        uint64_t recording_generation{};
        bool inheritance_complete{};
        const char* inheritance_failure{};
        std::shared_ptr<const RenderPassScope> inherited_scope;
        std::shared_ptr<const CameraRecording> recording;
    };
    struct BufferBarrier {
        VkBufferMemoryBarrier declaration{};
        std::optional<BufferSlice> resource;
    };
    struct ImageBarrier {
        VkImageMemoryBarrier declaration{};
        std::optional<ImageSlice> resource;
    };
    struct BarrierCommand {
        struct Rejection {
            enum class Kind : uint8_t { Memory, Buffer, Image };
            const char* reason{};
            uint32_t index{};
            Kind kind{};
        };
        uint64_t order{};
        VkPipelineStageFlags source_stages{}, destination_stages{};
        VkDependencyFlags flags{};
        bool declarations_complete{}, inside_render_pass{};
        std::shared_ptr<const RenderPassScope> render_scope;
        std::vector<VkMemoryBarrier> memory;
        std::vector<BufferBarrier> buffers;
        std::vector<ImageBarrier> images;
        struct PrivateBuffer {
            VkBufferMemoryBarrier declaration{};
            BufferSlice original;
            PrivateCameraSharedBuffer allocation;
            uint64_t transaction{};
        };
        std::vector<PrivateBuffer> private_buffers;
        Rejection rejection;
    };
    std::optional<BarrierCommand> last_barrier(VkCommandBuffer command) const;
    bool mirrored_barriers(VkCommandBuffer command, uint64_t order, std::span<const BarrierCommand::PrivateBuffer> buffers);
    struct ImageTransfer {
        enum class Kind { Copy, Blit, Resolve };
        uint64_t order{};
        Kind kind{};
        VkImage source{}, destination{};
        VkImageLayout source_layout{}, destination_layout{};
        VkFilter filter{};
        bool resources_complete{};
        // Exact regions, including partial coverage and flipped blit axes.
        std::vector<VkImageCopy> copies;
        std::vector<VkImageBlit> blits;
        std::vector<VkImageResolve> resolves;
        std::vector<std::pair<ImageSlice, ImageSlice>> resources;
    };
    struct RenderPassBoundary {
        enum class Kind { Begin, Next, End };
        uint64_t order{};
        Kind kind{};
        std::shared_ptr<const RenderPassScope> before, after;
        std::vector<VkClearValue> clear_values;
        VkSubpassContents contents{VK_SUBPASS_CONTENTS_INLINE};
    };
    struct ImageMutation {
        enum class Kind { ClearColor, ClearDepthStencil, BufferUpload, Attachments, EventSet, EventReset, EventWait };
        uint64_t order{};
        Kind kind{};
        VkImage destination{};
        VkImageLayout layout{};
        bool resources_complete{};
        std::optional<BufferSlice> source;
        VkBufferUsageFlags upload_source_usage{};
        std::vector<ImageSlice> images;
        std::vector<VkImageSubresourceRange> ranges;
        std::vector<VkBufferImageCopy> regions;
        VkClearValue clear{};
        std::vector<VkClearAttachment> attachments;
        std::vector<VkClearRect> rectangles;
        std::shared_ptr<const RenderPassScope> render_scope;
        VkEvent event{}; // Only a single device signal can provide a local source witness.
        VkPipelineStageFlags event_stages{};
        std::shared_ptr<const BarrierCommand> event_dependency;
    };
    struct CameraRecording {
        uint64_t generation{};
        std::vector<RecordedCameraCommand> calls;
        std::vector<SecondaryExecution> executions;
        std::vector<BarrierCommand> barriers;
        std::vector<ImageTransfer> transfers;
        std::vector<RenderPassBoundary> render_passes;
        struct BufferWrite { uint64_t order{}; std::optional<BufferSlice> resource;
            std::optional<BufferSlice> copy_source; };
        std::vector<BufferWrite> buffer_writes;
        std::vector<ImageMutation> image_mutations;
        struct SkinningAudit {
            uint64_t order{},binding_generation{},set_allocation{};
            VkDescriptorSet set{};
            BufferSlice rows,groups;
            uint64_t row_map{},group_map{};
            uint32_t group_count{},rejected_slot{};
            uint8_t variant{};
        };
        std::optional<SkinningAudit> skinning;
    };
    struct SkinningReadbackSource {
        VkCommandBuffer command{};
        uint64_t recording{};
        CameraRecording::SkinningAudit input;
    };
    std::optional<SkinningReadbackSource> skinning_readback_source(VkCommandBuffer command) const;
    bool capture_skinning_only(VkCommandBuffer command,std::array<uint32_t,3> groups);
    std::optional<std::bitset<1000>> skinning_readback_slots(const SkinningReadbackSource& source) const;
    void pipeline_barrier(VkCommandBuffer command, VkPipelineStageFlags source, VkPipelineStageFlags destination,
        VkDependencyFlags flags, std::span<const VkMemoryBarrier> memory,
        std::span<const VkBufferMemoryBarrier> buffers, std::span<const VkImageMemoryBarrier> images);
    void event_marker(VkCommandBuffer command, VkEvent event, VkPipelineStageFlags stages, bool reset);
    void event_wait(VkCommandBuffer command, std::span<const VkEvent> events, VkPipelineStageFlags source,
        VkPipelineStageFlags destination, std::span<const VkMemoryBarrier> memory,
        std::span<const VkBufferMemoryBarrier> buffers, std::span<const VkImageMemoryBarrier> images);
    void copy_image(VkCommandBuffer command, VkImage source, VkImageLayout source_layout,
        VkImage destination, VkImageLayout destination_layout, std::span<const VkImageCopy> regions);
    void blit_image(VkCommandBuffer command, VkImage source, VkImageLayout source_layout,
        VkImage destination, VkImageLayout destination_layout, std::span<const VkImageBlit> regions, VkFilter filter);
    void resolve_image(VkCommandBuffer command, VkImage source, VkImageLayout source_layout,
        VkImage destination, VkImageLayout destination_layout, std::span<const VkImageResolve> regions);
    void clear_image(VkCommandBuffer command, VkImage image, VkImageLayout layout,
        VkClearValue value, bool depth_stencil, std::span<const VkImageSubresourceRange> ranges);
    void buffer_to_image(VkCommandBuffer command, VkBuffer source, VkImage destination,
        VkImageLayout layout, std::span<const VkBufferImageCopy> regions);
    void clear_attachments(VkCommandBuffer command, std::span<const VkClearAttachment> attachments,
        std::span<const VkClearRect> rectangles);
    struct SubmittedCommand { VkCommandBuffer command{}; std::shared_ptr<const CameraRecording> recording; };
    struct SubmitBatch {
        struct Position {
            VkQueue queue{};
            uint64_t submit{};
            uint32_t family{}, batch{};
            bool operator==(const Position&) const = default;
        };
        struct BinaryWait {
            VkSemaphore semaphore{};
            uint64_t generation{};
            Position signal, wait;
        };
        std::vector<VkSemaphore> waits, signals;
        std::vector<VkPipelineStageFlags> wait_stages;
        std::vector<SubmittedCommand> commands;
        std::vector<BinaryWait> binary_waits;
    };
    struct Submission {
        struct Acquisition {
            VkSwapchainKHR swapchain{};
            uint64_t generation{}, sequence{};
            VkImage image{};
            uint32_t index{};
            bool operator==(const Acquisition&) const = default;
        };
        struct Execution {
            enum class Kind { Shader, Barrier, Transfer, RenderPass, BufferWrite, ImageMutation };
            uint64_t ordinal{};
            uint32_t batch{};
            VkCommandBuffer command{};
            std::shared_ptr<const CameraRecording> recording;
            uint64_t event{};
            Kind kind{};
            size_t index{};
            std::shared_ptr<const RenderPassScope> inherited_scope;
            VkCommandBuffer primary{};
            uint64_t primary_recording{},execute_event{};
            uint32_t primary_index{};
            // Submit-time identity, not read/write visibility or GPU completion.
            bool draw_bindings_current{};
        };
        uint64_t sequence{}; VkQueue queue{}; uint32_t family{};
        size_t retained_recording_bytes{};
        VkFence fence{}; VkResult result{VK_NOT_READY};
        bool recordings_current{};
        struct Replacement {
            uint32_t batch{},slot{};
            VkCommandBuffer original{},actual{};
            PrivateCameraImageLineage::Camera camera;
            bool lifetime_tracked{};
        };
        // Effective command/resource observation, not same-eye provenance.
        std::optional<Replacement> replacement;
        bool legacy_sync{};
        // Copied by LayerState BEFORE the original submission from its actual
        // successful-acquire ledger. No Present-time/last-image inference.
        bool acquisitions_complete{};
        std::vector<Acquisition> acquisitions;
        std::vector<SubmitBatch> batches;
        // Exact flattened original submission order, including repeated
        // secondary executions. An ordinal is NOT a memory-dependency token.
        std::vector<Execution> execution_order;
        struct SkinningObservation {
            uint64_t execution{};
            uint32_t groups{},active_groups{},rows{},required{},possible{},missing_required{},missing_possible{},rejected_slot{};
            uint8_t variant{};
            bool read{},reject_required{},reject_possible{};
        };
        std::optional<SkinningObservation> skinning_observation;
        // AO-only snapshot of an UPDATE_AFTER_BIND read, keyed by the
        // flattened execution ordinal. Never used as general image proof.
        std::map<uint64_t,ShaderImageAccess> submitted_occlusion_samples;
        std::map<uint64_t,std::array<BufferSlice,2>> submitted_skinning_stores;
        using PositionReads=std::vector<ShaderBufferAccess>;
        std::map<uint64_t,PositionReads> submitted_position_reads;
        struct DepthAlphaReads {
            std::vector<BufferSlice> materials;
            ImageAccessList textures;
            std::vector<MaterialUploadWord> uploads;
        };
        std::map<uint64_t,DepthAlphaReads> submitted_depth_alpha;
        // Captured immediately before this original device submit, not at
        // graph evaluation time when a concurrent upload may have completed.
        std::optional<StockTextureUploadFences::Snapshot> alpha_upload_completions;
        struct DepthAlphaMiss {
            uint64_t execution{};
            const char* cause{};
            uint32_t material{UINT32_MAX}, texture{UINT32_MAX};
            BufferSlice word{};
        };
        std::optional<DepthAlphaMiss> depth_alpha_miss;
        struct DownsampleUniform {
            BufferSlice slice;
            std::array<std::byte,32> bytes{};
        };
        // Fresh coherent host bytes immediately before the original submit.
        // An absent witness does not invalidate unrelated capture paths.
        std::map<uint64_t,DownsampleUniform> submitted_downsample_uniforms;
        std::map<uint64_t,DownsampleUniform> submitted_ao_tail_uniforms;
        std::map<uint64_t,HbaoUniform> submitted_hbao_uniforms;
        struct ReflectionClusterInputs : PrivateClusterInputs {
            std::optional<PrivateCameraImageLineage::Camera> applied;
        };
        std::map<uint64_t,ReflectionClusterInputs> submitted_reflection_clusters;
        // Operations whose exact CPU staging range matched one archived
        // R8 AO noise mip. A successful submit and visibility are separate.
        std::vector<uint64_t> submitted_ao_noise_uploads;
        struct Mip0Footprint {
            BufferSlice filter, depth;
            PrivateOcclusionFootprint::DepthProjection projection;
            VkExtent2D source_extent{};
            float far_plane{};
        };
        std::map<uint64_t,Mip0Footprint> submitted_mip0_footprints;
        struct GeneratedWrite {
            uint64_t transaction{}, visibility{};
            BufferSlice output;
            PrivateCameraSharedBuffer viewport;
            std::vector<uint32_t> selectors; // Active lanes only, never seeded tail.
        };
        using GeneratedRead=GeneratedDrawRead;
        // Keyed by flattened execution ordinal; empty if inputs could not be
        // read from coherent, CPU-owned ranges at the original queue submit.
        std::map<uint64_t,GeneratedWrite> submitted_generated_writes;
        std::map<uint64_t,GeneratedRead> submitted_generated_reads;
        struct OriginalViewport {
            std::shared_ptr<const NativeCameraViewport> native;
            uint64_t producer{}, contents_generation{};
            std::optional<uint32_t> stock_first;
        };
        struct OriginalMatrixWrite {
            BufferSlice output;
            OriginalViewport viewport;
            std::vector<uint32_t> selectors;
            std::array<BufferSlice,4> host_inputs;
        };
        struct OriginalMatrixRead {
            BufferSlice input;
            std::vector<uint32_t> lanes;
            std::array<BufferSlice,2> host_inputs;
        };
        // Original, stock matrix production only; never an applied-eye receipt.
        std::map<uint64_t,OriginalMatrixWrite> original_matrix_writes;
        std::map<uint64_t,OriginalMatrixRead> original_matrix_reads;
        const char* original_matrix_rejection{}; // Bounded diagnostic, not admission.
        struct MatrixInputMiss {
            BufferSlice binding;
            uint32_t slot{};
            VkDeviceSize read_bytes{}, mapped_offset{}, mapped_bytes{};
            const char* cause{};
            uint64_t writer_generation{};
            VkDeviceSize conflict_begin{},conflict_end{};
            uint32_t lane{},value{};
            VkDeviceSize limit{};
            const char* hazard{};
        };
        std::optional<MatrixInputMiss> matrix_input_miss;
        struct ViewportRetirement {
            BufferSlice upload;
            uint64_t contents{}, producer{};
            VkDeviceSize begin{}, size{};
            uintptr_t actor{};
            const char* cause{};
            std::source_location site;
        };
        struct ViewportSubmitMiss {
            struct HostAccess {
                VkDeviceMemory allocation{};
                uint64_t generation{}, map_epoch{}, viewport_copy{};
                VkDeviceSize begin{}, size{};
                uintptr_t native_resource{}, caller_rva{};
            };
            BufferSlice descriptor;
            uint64_t execution{}, recorded_contents{}, recorded_producer{}, occupant_contents{};
            VkBuffer recorded_buffer{};
            VkDeviceSize recorded_offset{}, recorded_size{};
            std::optional<ViewportRetirement> retired;
            std::optional<BufferSlice> latest_other_slot;
            uint64_t other_slot_contents{}, other_slot_producer{};
            std::array<HostAccess,4> overlapping_native_maps{};
            size_t map_count{};
            VkMemoryPropertyFlags memory_properties{};
            uint64_t current_map_epoch{};
            bool mapped{}, may_have_gpu_writer{};
        };
        std::optional<ViewportSubmitMiss> viewport_submit_miss;
        enum class ZoneStatus { DrawInputsObserved, Empty, UnknownWriter, UnprovenArguments, UnprovenRows,
            UnprovenObjectDescriptor, UnprovenObjectBytes, SentinelCollision, OtherWrite, IncompleteScope, Budget };
        struct ZoneScope {
            uint64_t begin{}, end{}, rejected_execution{};
            uint64_t image_generation{}, framebuffer_generation{};
            uint32_t color_slot{}, draws{}, rows{}, rejected_element{UINT32_MAX};
            uint32_t rejected_zone{};
            ZoneStatus status{ZoneStatus::Empty};
            std::bitset<255> ids;
        };
        // Diagnostic only: inputs of the visited draws. This neither bounds
        // cross-draw subgroup sources nor authorizes a private recording.
        std::vector<ZoneScope> zone_scopes;
        bool zone_observations_truncated{};
    };
    // Hold lock() across prepare, the ORIGINAL vkQueueSubmit, and completion.
    // This retains submitted metadata, not GPU completion or visibility proof.
    // Only the latest call is retained; callers must not accumulate snapshots.
    std::shared_ptr<Submission> prepare_submission(VkQueue queue, uint32_t family,
        std::span<const VkSubmitInfo> submits, VkFence fence, HostReader read_uniform = nullptr,
        bool observe_zone_writers = false);
    void complete_submission(std::shared_ptr<Submission> submission, VkResult result);
    std::shared_ptr<const Submission> last_submission() const;
    // A bounded, draw-only secondary resolved from the current original
    // vkQueueSubmit, not from an accepted or archived Present window.
    class PendingWorldSecondary {
    public:
        std::span<const RecordedCameraCommand> draws() const noexcept {
            return m_recording ? std::span<const RecordedCameraCommand>(m_recording->calls)
                               : std::span<const RecordedCameraCommand>{};
        }
        const RenderPassScope& scope() const {return *m_scope;}
        explicit operator bool() const noexcept {return bool(m_scope);}
        VkQueue queue() const noexcept {return m_queue;}
        uint32_t family() const noexcept {return m_family;}
        uint64_t submit() const noexcept {return m_submit;}
        uint64_t first() const noexcept {return m_first;}
        const VkCommandBufferInheritanceInfo& inheritance() const noexcept {return m_inheritance;}
    private:
        friend class PrivateCameraResources;
        std::shared_ptr<const CameraRecording> m_recording;
        std::shared_ptr<const RenderPassScope> m_scope;
        std::weak_ptr<const Submission> m_origin;
        VkCommandBufferInheritanceInfo m_inheritance{};
        VkCommandBuffer m_command{};
        VkQueue m_queue{};
        uint32_t m_family{};
        uint64_t m_submit{},m_first{};
    };
    // Hold lock() across issue, preparation, and use. The permit expires on
    // any next prepare/complete; no delayed translation of borrowed state.
    std::optional<PendingWorldSecondary> pending_world_secondary(const Submission& submit,uint64_t first) const;
    bool pending_world_secondary_current(const PendingWorldSecondary& permit) const;
    std::optional<BoundSet> pending_world_set(const PendingWorldSecondary& permit,size_t draw,uint32_t set) const;
    std::optional<GeneratedDrawRead> pending_packed_generated_read(const PendingWorldSecondary& permit,size_t draw,
        uint64_t transaction,const PrivateCameraSharedBuffer& output,HostReader read) const;
    struct WorldPrimaryInput {
        VkCommandBuffer original{};
        uint64_t generation{};
        std::shared_ptr<const CameraRecording> recording;
        std::vector<PendingWorldSecondary> children;
        // Original prefix barriers and begin/end are held by recording. No
        // unsynchronized reinterpretation of their order is permitted.
    };
    std::optional<WorldPrimaryInput> pending_world_primary(const Submission& submit,uint32_t batch,uint32_t slot) const;
    class PendingReflectionPrimary {
    public:
        VkCommandBuffer original() const noexcept {return m_command;}
        const CameraRecording& recording() const noexcept {return *m_recording;}
        VkQueue queue() const noexcept {return m_queue;}
        uint32_t family() const noexcept {return m_family;}
        uint64_t submit_sequence() const noexcept {
            const auto submit=m_origin.lock();
            return submit ? submit->sequence : 0;
        }
    private:
        friend class PrivateCameraResources;
        std::weak_ptr<const Submission> m_origin;
        std::shared_ptr<const CameraRecording> m_recording;
        VkCommandBuffer m_command{};
        VkQueue m_queue{};
        uint32_t m_family{},m_batch{},m_slot{};
    };
    // Recognize only the captured inline envelope, not arbitrary primaries.
    std::optional<PendingReflectionPrimary> pending_reflection_primary(const Submission& submit,
        uint32_t batch,uint32_t slot) const;
    bool pending_reflection_primary_current(const PendingReflectionPrimary& permit) const;
    std::optional<BoundSet> pending_reflection_set(const PendingReflectionPrimary& permit,size_t call,uint32_t set) const;
    struct ReflectionSnapshot {
        VkDescriptorSet set{};
        uint64_t allocation{},version{};
        std::shared_ptr<const ImageAccessList> images;
        std::vector<ShaderBufferAccess> buffers;
    };
    // Observation only. The captured set's layout may never be cloned.
    std::optional<ReflectionSnapshot> pending_reflection_snapshot(const PendingReflectionPrimary& permit) const;
    struct ReflectionOpticsSource {
        PrivateReflectionOptics bytes;
        // Reflection B53, both SSS B53s, and the fog's B52/B53 respectively.
        std::array<BufferSlice,5> slices;
    };
    std::optional<ReflectionOpticsSource> pending_reflection_optics(const PendingReflectionPrimary&,HostReader) const;
    struct ReflectionPipeline {
        PrivateReflectionPipelineRecipe recipe;
        std::shared_ptr<const std::vector<uint32_t>> vertex,fragment;
        PlainGraphicsPass render_pass;
    };
    std::shared_ptr<const ReflectionPipeline> pending_reflection_pipeline(const PendingReflectionPrimary& permit) const;
    bool submission_pending(const Submission& submit) const;
    struct DrawSubmitWindow {
        std::vector<std::shared_ptr<const Submission>> calls;
        // Only for stock WSI: the last signaling render pass on the presenting
        // queue, retained only across proven independent work before Present.
        std::shared_ptr<const Submission> stock_display;
        bool complete{};
        bool journal_enabled{}, retains_submits{}, anchored{}, observer_failed{}, sync_suspended{};
        uint64_t original_submits{}, first_sequence{}, last_sequence{}, matching_submit{};
        bool contains_draw(uint64_t sequence) const noexcept {
            return anchored && complete && first_sequence && first_sequence<=sequence &&
                sequence<=matching_submit && matching_submit<=last_sequence;
        }
        size_t fixed_candidates{}, candidates{};
        struct AcquiredSubmit {
            VkQueue queue{};
            Submission::Acquisition target;
            uint64_t sequence{};
        };
        std::array<AcquiredSubmit,32> acquisition_submits{};
        size_t acquisition_count{};
        struct WalkingDraw {
            VkQueue queue{};
            VkCommandBuffer command{};
            uint64_t submit{}, recording{}, execution{};
            bool fixed_bindings{}, inherited{};
            VkRenderPass render_pass{};
            VkImage depth_image{};
            uint64_t depth_generation{};
        };
        std::optional<WalkingDraw> walking_draw;
        struct DensityDispatch {
            VkCommandBuffer command{};
            uint64_t recording{}, event{};
            VkDescriptorSet attempted_set{};
            VkDescriptorSetLayout expected_layout{};
            const char* bind_failure{};
            ShaderBufferRejection buffers;
            ShaderImageRejection images;
        };
        std::optional<DensityDispatch> density_dispatch;
        uint64_t import_forwards{}, prepare_calls{};
        uint64_t allocated{},begun{},ended{},wait_commands{},unresolved_waits{};
        uint64_t indexed_draws{},indexed_pipelines{},indexed_camera_inputs{},packed_writer_draws{};
        uint32_t stock_taa_native{},stock_taa_current{},stock_taa_depth{},stock_taa_area{};
        // Dispatch observations only. A present interval is not a producer certificate.
        struct TemporalObservation {
            VkQueue queue{};
            uint64_t submit{},execution{},descriptor{},ubo{},offset{};
            std::array<uint64_t,8> inputs{};
            std::array<uint64_t,4> outputs{};
            uint64_t grade{},grade_submit{},focus_in{},focus_out{},grade_in{};
            uint64_t bloom_in{},bloom_out{};
            uint32_t width{},height{},groups_x{},groups_y{},buffers{},images{};
            bool layout{},fixed{},direct_grade{};
            const char* rejection{};
            uint32_t missing{};
        } taa;
        struct RecordingIssue {
            VkCommandBuffer owner{};
            uint64_t generation{};
            const char* reason{};
            std::source_location site{};
        } stale;
        const char* first_rejection{};
        std::source_location observer_failure{}, sync_suspension{};
        size_t descriptor_elements{}, descriptor_pages{}, descriptor_peak_pages{};
        size_t descriptor_sparse_pages{}, descriptor_table_pages{};
        size_t live_buffers{}, peak_buffers{};
        uint64_t storage_taint_walks{},storage_taint_reuses{};
    };
    void note_submit_import_forward();
    // Host submit telemetry, not a cross-queue completion or eye proof.
    DrawSubmitWindow finish_draw_window(VkQueue present_queue,const Submission::Acquisition* target) noexcept;
    // AFTER forwarding the actual command, BEFORE storage-write invalidation.
    // Legacy redirects cannot be recorded as original bindings. This observer
    // does not redirect descriptors or infer execution/submission from a bind.
    void shader_command(VkCommandBuffer command, ShaderCommand kind, bool potential_work, bool original_bindings,
        std::optional<RecordedCameraCommand::DrawArguments> draw = {},
        std::optional<std::array<uint32_t,3>> dispatch = {}, HostReader read_coherent_uniform = nullptr,
        std::optional<RecordedCameraCommand::IndexedArguments> indexed = {},
        std::optional<RecordedCameraCommand::IndirectArguments> indirect = {},const Lock& held={});
    void stock_draw(VkCommandBuffer, ShaderCommand, bool potential_work,
        std::optional<RecordedCameraCommand::DrawArguments> draw = {},
        std::optional<RecordedCameraCommand::IndexedArguments> indexed = {},
        std::optional<RecordedCameraCommand::IndirectArguments> indirect = {},
        HostReader read_coherent_uniform = nullptr,uint64_t atlas_schedule=0);
    std::optional<VkBufferMemoryBarrier> stock_matrix_barrier_probe(VkCommandBuffer command) const;
    std::optional<VkBufferMemoryBarrier> stock_matrix_eye_barrier(VkCommandBuffer command,
        const std::shared_ptr<const NativeCameraPreparation>& preparation,const QuanticUploadSlice& upload,HostReader read) const;
    bool redirected(const CommandPoint& command, std::span<const RecordedCameraCommand::Redirection> changes);
    std::optional<uint32_t> generated_replay(VkCommandBuffer command, const BufferSlice& source) const;
    bool generated_seeded(const CommandPoint& command, const RecordedCameraCommand::GeneratedSeed& seed);
    std::optional<CameraRecording> recorded_camera_commands(VkCommandBuffer command) const;
    // Pre-dispatch snapshot only. Does not append a command or assert execution.
    std::optional<RecordedCameraCommand> temporal_command(VkCommandBuffer command,
        std::array<uint32_t,3> groups,QuanticTemporalShader program=QuanticTemporalShader::MonoTaa) const;
    struct SsrRaySource {
        BoundSet bound;
        ShaderBufferAccess uniform;
        ShaderImageAccess motion;
        RecordedCameraCommand::UniformWitness witness;
        PrivateSsrRayConstants native;
    };
    std::optional<SsrRaySource> ssr_ray_source(VkCommandBuffer command,std::array<uint32_t,3> groups,
        HostReader read=nullptr) const;
    std::optional<CommandPoint> ssr_ray_dispatched(VkCommandBuffer command,std::array<uint32_t,3> groups,
        const SsrRaySource& source,const PrivateCameraDescriptor& descriptor,
        const PrivateCameraSharedBuffer& constants,const PrivateCameraSharedImage& zero_motion,uint64_t transaction,
        const PrivateSsrRayConstants& applied_bytes);
    std::optional<CommandPoint> ssr_dispatched(VkCommandBuffer command,std::array<uint32_t,3> groups,
        const BoundSet& original,const PrivateCameraSharedPipeline& pipeline,uint64_t transaction);
    struct MotionBoundary {
        uint64_t recording{}, order{};
        std::shared_ptr<const RenderPassScope> scope;
    };
    std::optional<MotionBoundary> motion_boundary(VkCommandBuffer command, const VkRenderPassBeginInfo& begin) const;
    bool motion_program_bound(VkCommandBuffer command) const;
    std::optional<ShaderImageAccess> motion_sample(VkCommandBuffer command, const MotionBoundary& boundary,
        const RecordedCameraCommand::DrawArguments& draw) const;
    // Only allocations actually created/bound by PrivateCameraGpuBatch may be
    // registered. Tokens distinguish handle reuse; metadata does not pin GPU
    // storage. The recording owner must retain it before any raw command.
    bool observe_private(const PrivateCameraSharedBuffer& buffer);
    bool observe_private(const PrivateCameraSharedImage& image);
    // AFTER the raw dispatch, with original bindings still tracked here. Emits
    // exactly one command whose resource accesses reflect the bound clone.
    std::optional<CommandPoint> temporal_dispatched(VkCommandBuffer command, std::array<uint32_t,3> groups,
        const BoundSet& original, const PrivateCameraDescriptor& descriptor,
        const PrivateCameraSharedBuffer& constants, const std::array<PrivateCameraSharedImage,3>& previous,
        uint64_t transaction, uint32_t member, const PrivateCameraSharedPipeline& reset_pipeline = {},
        std::span<const std::byte> reset_constants = {});
    // Pure metadata inspection. Bound images/declarations are potential access,
    // NOT evidence that a particular bindless element was sampled or presented.
    std::optional<ImageSlice> image_slice(VkImageView view) const;
    std::optional<ImageSlice> image_slice(VkImage image, VkImageSubresourceRange range) const;
    std::string image_rejection_inventory(VkImage image, VkImageView view,
        uint64_t image_generation, uint64_t view_generation) const noexcept;
    std::string descriptor_rejection_inventory(VkDescriptorSet set,VkDescriptorSetLayout expected) const noexcept;

private:
    void shader_command_locked(VkCommandBuffer,ShaderCommand,bool,bool,
        std::optional<RecordedCameraCommand::DrawArguments>,std::optional<std::array<uint32_t,3>>,HostReader,
        std::optional<RecordedCameraCommand::IndexedArguments>,std::optional<RecordedCameraCommand::IndirectArguments>,
        bool* attachment_only=nullptr,uint64_t atlas_schedule=0);
    void potential_shader_writes_locked(VkCommandBuffer,VkPipelineBindPoint);
    struct Layout { uint64_t generation{}; bool valid{}, cloneable{true}, reflection_metadata{}, cluster_metadata{}, world_metadata{},
        compact_world_metadata{}, depth_geometry_metadata{};
        uint8_t position_mask{};
        bool stock_taa{},stock_focus{},stock_strip{};
        VkDescriptorSetLayoutCreateFlags flags{};
        size_t dynamic_offsets{};
        std::vector<VkDescriptorSetLayoutBinding> bindings;
        std::map<uint32_t,VkDescriptorBindingFlags> binding_flags;
        // One-based index; zero falls back to the full binding search.
        std::array<uint8_t,64> fast_index{};
        std::array<uint16_t,64> fast_dynamic_base{};
        uint64_t fast_uab{};
        std::string diagnostic_declaration;
        bool observation_only() const { return reflection_metadata || cluster_metadata || world_metadata || compact_world_metadata; }
        bool observes_position_geometry() const { return world_metadata || depth_geometry_metadata; }
        bool observes_position_slot(uint32_t slot) const {
            return valid && (position_mask & (slot==39 ? 1u : slot==40 ? 2u : 0u));
        }
    };
    struct PipelineLayout { uint64_t generation{}; std::vector<std::pair<VkDescriptorSetLayout, uint64_t>> sets; bool plain_draw{}; };
    using SetLayoutIdentity = std::pair<VkDescriptorSetLayout,uint64_t>;
    bool identical_observed_set_layouts(const SetLayoutIdentity&,const SetLayoutIdentity&) const;
    bool observed_layout_compatible(VkPipelineLayout,uint64_t,VkPipelineLayout,uint64_t,uint32_t set) const;
    struct Shader {
        uint64_t generation{};
        QuanticShaderContract contract;
        uint64_t digest_prefix{};
        uint8_t walking_probe_stage{};
        uint8_t skinning_variant{};
        std::optional<std::array<unsigned char,32>> zone_fingerprint;
        std::shared_ptr<const std::vector<uint32_t>> reflection_code;
        std::shared_ptr<const std::vector<uint32_t>> packed_writer_code;
        uint32_t reflection_auxiliary_pin{};
    };
    struct Pipeline {
        uint64_t generation{},layout_generation{};
        VkPipelineLayout layout{};
        VkPipelineBindPoint point{};
        std::array<uint64_t,6> shader_digest_prefixes{};
        // Diagnostics only. Never use a prefix to authorize a replacement.
        bool stock_focus() const noexcept {
            const auto prefix=shader_digest_prefixes[5]; // compute stage
            return prefix==0x61f110a7b027e545ull || prefix==0xb450b0de357040f7ull ||
                prefix==0x130a3c414893f5aeull || prefix==0xece82c20e5c7aaafull;
        }
        uint8_t skinning_variant{};
        VkRenderPass graphics_pass{};
        uint64_t graphics_pass_generation{};
        std::pair<VkShaderModule,uint64_t> writer_vertex,writer_fragment;
        std::pair<VkShaderModule,uint64_t> reflection_vertex,reflection_fragment;
        std::shared_ptr<const ReflectionPipeline> reflection_recipe;
        ReflectionAuxiliary reflection_auxiliary{};
        bool valid{};
        bool attachment_writes_only{};
        uint32_t generated_replay_program{};
        bool walking_probe_pipeline{};
        bool indexed_matrix_reader{};
        bool indexed_position_table{}, indexed_tangent_table{};
        QuanticDepthAlphaSelector depth_alpha{};
        bool direct_pass_matrix_reader{};
        bool display_program{};
        bool neutral_velocity_program{};
        StockHudKind stock_hud_kind{};
        uint32_t stock_hud_flags{};
        StockPromptClip prompt_clip{};
        PrivateDisplayRasterPipeline display_raster;
        PrivateCameraRasterState::Pipeline replay_raster;
        PrivateAttachmentColor attachment_color{};
        PrivateDisplayVertexLayout display_vertices;
        QuanticTemporalShader temporal_program{};
        QuanticSceneColorShader scene_color_program{};
        QuanticMotionShader motion_program{};
        bool occlusion_writer{};
        bool occlusion_preparation{};
        bool occlusion_downsample{};
        bool occlusion_tile_reduce{};
        bool scene_zone_reflection{};
        uint8_t reflection_cluster_pass{};
        uint32_t scene_zone_writer_slots{}, scene_zone_object_bytes{};
        std::vector<QuanticShaderContract::Resource> resources;
        uint32_t occlusion_color_outputs{};
        std::map<std::pair<uint32_t,uint32_t>, VkShaderStageFlags> resource_stages;
        std::vector<QuanticCameraBindingContract> cameras;
    };
    struct Pool {
        uint64_t generation{}; VkDescriptorPoolCreateFlags flags{}; bool valid{};
        std::set<VkDescriptorSet> members;
    };
    struct RejectedCandidateSet {
        VkDescriptorPool pool{};
        VkDescriptorSetLayout layout{};
        uint64_t layout_generation{};
        VkDescriptorPoolCreateFlags pool_flags{};
        bool pool_seen{}, pool_valid{};
        std::array<VkStructureType,4> allocation_chain{};
        const char* reason{};
    };
    struct Element { bool initialized{}; VkDescriptorType type{}; VkDescriptorBufferInfo buffer{}; uint64_t buffer_generation{};
        VkDescriptorImageInfo image{}; uint64_t view_generation{}, sampler_generation{}; };
    // The stock path sees hundreds of thousands of buffer descriptors per
    // frame. Own the bytes at update time, not the application's pointer.
    // Each binding lives either here or in the ordinary sparse pages.
    class DescriptorElements {
        using Pages=PrivateDescriptorPages<Element>;
        using Key=std::pair<uint32_t,uint32_t>;
        struct Range {
            uint32_t binding{};
            size_t written{},occupied{};
            uint64_t last_epoch{},uniform_generation{};
            uint32_t last_first{},last_count{};
            std::vector<VkDescriptorBufferInfo> values;
            std::vector<uint64_t> generations;
            std::vector<uint32_t> masks;
            mutable std::unique_ptr<std::map<uint32_t,Element>> selected;
        };
        const PrivateCameraResources* owner{};
        Pages entries;
        std::vector<Range> ranges;
        Element resolve(const Range&,uint32_t offset) const;
        template<class Visitor>
        bool visit_range(const Range& r,Visitor& visitor) const {
            for(uint32_t p{};p<r.masks.size();++p) for(auto bits=r.masks[p];bits;bits&=bits-1) {
                const uint32_t i=p*Pages::width+std::countr_zero(bits);
                if(!visitor(Key{r.binding,i},resolve(r,i))) return false;
            }
            flat_recorder::count(flat_recorder::Phase::DescriptorResolved,r.written);
            return true;
        }
    public:
        size_t size() const;
        size_t page_count() const;
        size_t table_pages() const;
        size_t sparse_pages() const {return entries.page_count();}
        bool expand(uint32_t binding,size_t& sparse,size_t& tables);
        void clear() {ranges.clear();entries.clear();}
        bool defer(const PrivateCameraResources&,const VkWriteDescriptorSet&,uint64_t generation,size_t& tables);
        const Element* find(Key key) const;
        Pages::Put put(Key key,const Element& value,bool allow_page) {
            return entries.put(key,value,allow_page);
        }
        template<class Make>
        bool put_range(uint32_t binding,uint32_t first,uint32_t count,size_t budget,Make make) {
            return entries.put_range(binding,first,count,budget,make);
        }
        template<class Visitor>
        bool visit(Visitor&& visitor) const {
            // Merge in binding order without turning a read into a permanent
            // expansion of every material table owned by this descriptor set.
            if(ranges.empty()) return entries.visit(visitor);
            auto next=ranges.begin();
            if(!entries.visit([&](Key key,const Element& e) {
                while(next!=ranges.end() && next->binding<key.first)
                    if(!visit_range(*next++,visitor)) return false;
                return visitor(key,e);
            })) return false;
            while(next!=ranges.end()) if(!visit_range(*next++,visitor)) return false;
            return true;
        }
        template<class Visitor>
        bool visit_binding(uint32_t binding,Visitor&& visitor) const {
            for(const auto& r:ranges) if(r.binding==binding) return visit_range(r,visitor);
            return entries.visit_binding(binding,visitor);
        }
        template<class Visitor>
        bool visit_required_prefix(uint32_t binding,uint32_t count,Visitor&& visitor,uint32_t& missing) const {
            for(const auto& r:ranges) if(r.binding==binding) {
                for(uint32_t i{};i<count;++i) {
                    if(i>=r.values.size() || !(r.masks[i/Pages::width]&(1u<<(i%Pages::width)))) {
                        missing=i;return false;
                    }
                    if(!visitor(i,resolve(r,i))) return false;
                }
                return true;
            }
            return entries.visit_required_prefix(binding,count,visitor,missing);
        }
        template<class Visitor>
        bool visit_dense_prefix(uint32_t binding,uint32_t count,Visitor&& visitor,uint32_t* missing=nullptr) const {
            for(const auto& r:ranges) if(r.binding==binding) {
                for(uint32_t i{};i<count;++i) {
                    if(i>=r.values.size() || !(r.masks[i/Pages::width]&(1u<<(i%Pages::width)))) {
                        if(missing) *missing=i;
                        return false;
                    }
                }
                for(uint32_t i{};i<count;++i) if(!visitor(i,resolve(r,i))) return false;
                return true;
            }
            return entries.visit_dense_prefix(binding,count,visitor,missing);
        }
    };
    struct Set {
        uint64_t generation{}, pool_generation{}, layout_generation{};
        uint64_t allocation_generation{}, binding_generation{};
        VkDescriptorPool pool{}; VkDescriptorSetLayout layout{};
        DescriptorElements elements;
        std::set<uint32_t> storage_buffer_bindings;
        // Compare whole, contiguous native ranges before expanding them into
        // individual pages. A cache hit still advances the set generation.
        struct BufferTable {
            uint64_t epoch{};
            uint32_t binding{}, first{};
            std::vector<VkDescriptorBufferInfo> values;
        };
        std::array<BufferTable,4> tables;
        BufferTable& table(uint32_t binding) { return tables[binding%tables.size()]; }
        struct TaintStamp {uint64_t contents{},buffer_epoch{},pipeline{};uint32_t index{};};
        std::array<TaintStamp,4> taint_stamps{};
        uint32_t next_taint_stamp{};
    };
    using DescriptorKey = std::pair<uint32_t, uint32_t>;
    struct DescriptorChange { std::set<DescriptorKey> keys; bool unsupported{}; };
    struct DescriptorMirror {
        uint64_t allocation{}, contents{}, layout{}, pool{};
        PrivateCameraDescriptorLease lease;
        std::map<DescriptorKey, Element> protected_elements;
    };
    void invalidate_descriptor_updates(VkDescriptorSet set);
    void collect_descriptor_updates();
    void forward_descriptor_updates(const std::map<VkDescriptorSet, DescriptorChange>& changes);
    bool protected_descriptors_current(const DescriptorMirror& mirror, const Set& source) const;
    struct Buffer { uint64_t generation{}; VkDeviceSize size{}, memory_offset{}; VkBufferUsageFlags usage{};
        VkDeviceMemory memory{}; uint64_t allocation_generation{}; bool valid{}; uint64_t write_epoch{};
        std::array<uint32_t,4> concurrent_families{}; uint32_t concurrent_family_count{}; };
    struct Memory { uint64_t generation{}; VkDeviceSize size{}, map_offset{}, map_size{}; uintptr_t pointer{};
        size_t snapshot_count{}, viewport_snapshots{}, mapped_index{SIZE_MAX};
        bool valid{}, gpu_written{}; VkMemoryPropertyFlags properties{}; uint64_t map_generation{};
        VkImage dedicated_image{}; VkBuffer dedicated_buffer{}; uint64_t dedicated_generation{};
        struct Write { VkDeviceSize begin, end; };
        std::vector<VkBuffer> display_vertex_candidates;
        std::vector<Write> buffer_writes;
        std::unordered_map<uint64_t,std::vector<Write>> live_writers;
        struct ImageAlias {
            VkDeviceSize begin{},end{};
            uint64_t generation{};
            ImageBindingRange binding;
            // Created lazily only for an observed viewport overlap.
            std::shared_ptr<const uint64_t> lifetime;
        };
        std::map<VkImage,ImageAlias> image_aliases;
        bool unknown_write{},unbounded_image_binding{};
        uint64_t image_binding_epoch{};
        TaintChange taint(VkDeviceSize begin,VkDeviceSize bytes,uint64_t owner=0);
        const Write* overlapping_write(VkDeviceSize begin,VkDeviceSize bytes,uint64_t* owner=nullptr) const noexcept;
        bool may_write(VkDeviceSize begin,VkDeviceSize bytes) const noexcept;
    };
    struct Image { uint64_t generation{}, allocation_generation{}; VkDeviceMemory memory{};
        VkDeviceSize memory_offset{}, memory_size{}; VkImageCreateInfo info{}; bool valid{};
        std::array<VkStructureType,4> creation_chain{};
        const char* invalid_reason{};
        bool opaque_alias{};
        VkDeviceMemory cpu_alias_memory{};
        uint64_t cpu_alias_allocation{};
        VkSwapchainKHR swapchain{}; uint64_t swapchain_generation{};
        std::array<uint32_t, 4> concurrent_families{}; uint32_t concurrent_family_count{}; };
    struct Swapchain { uint64_t generation{}; VkImageCreateInfo image_info{}; bool valid{}; std::vector<VkImage> images; };
    struct View {
        uint64_t generation{}, image_generation{}; VkImageViewCreateInfo info{}; bool valid{};
        std::array<VkStructureType,4> creation_chain{};
        mutable uint64_t slice_epoch{};
        mutable std::optional<ImageSlice> ordinary_slice;
    };
    struct Subpass {
        struct Reference {VkAttachmentReference ref;uint32_t role{},color_slot{UINT32_MAX};};
        std::vector<Reference> attachments;
        bool plain{};
        uint32_t declared_colors{};
    };
    struct RenderPass { uint64_t generation{}; bool valid{}; std::vector<VkAttachmentDescription> attachments;
        std::vector<Subpass> subpasses; std::vector<VkSubpassDependency> dependencies; };
    struct Framebuffer { uint64_t generation{}, render_pass_generation{}; VkRenderPass render_pass{};
        std::list<VkFramebuffer>::iterator recent;
        uint32_t width{}, height{}, layers{}; bool valid{}; std::vector<std::pair<VkImageView, uint64_t>> views; };
    struct Snapshot { VkDeviceMemory memory{}; uint64_t allocation{}, contents{}, producer{};
        VkDeviceSize offset{}; std::vector<std::byte> bytes; std::shared_ptr<const NativeCameraPass> native_pass;
        std::shared_ptr<const NativeCameraViewport> native_viewport;
        std::shared_ptr<const NativeCameraTemporal> native_temporal;
        VkBuffer buffer{}; uint64_t buffer_generation{}; VkDeviceSize buffer_offset{};
        uint64_t map_generation{}, sealed_unmap{};
        std::optional<uint32_t> stock_first; };
    struct Bound { VkDescriptorSet set{}; uint64_t set_generation{}, layout_generation{};
        VkPipelineLayout layout{}; std::vector<uint32_t> offsets; const char* failure{}; VkDescriptorSet attempted_set{}; };
    // Begin assigns a slot under the ledger. End publishes its release.
    // Vulkan externally synchronizes recording of this specific command
    // buffer, even when a different thread records its next command.
    // The second Scaleform render can use a different glyph target.
    struct GlyphImage {
        VkImage handle{};
        uint64_t generation{};
        VkExtent2D extent{};
    };
    struct StripTicket {
        uint64_t pair{};
        VkExtent2D glyph{},target{};
    } m_stock_strip;
    struct Command;
    struct alignas(64) StockBinds {
        struct Raster {
            std::optional<VkViewport> viewport;
            std::optional<VkRect2D> scissor;
        };
        struct PipelineStep {
            VkPipeline pipeline{};
            uint64_t ceiling{};
            Raster after;
        };
        struct Descriptors {
            VkPipelineLayout layout{};
            uint64_t ceiling{};
            uint32_t first{},count{},dynamic_count{};
            std::array<VkDescriptorSet,8> sets{};
            std::array<uint32_t,32> offsets{};
        };
        struct Vertex {VkBuffer buffer{}; VkDeviceSize offset{}; uint64_t ceiling{};};
        std::atomic<VkCommandBuffer> owner{};
        Command* narrow{};
        VkPipeline resolved{};
        uint64_t resolved_generation{};
        uint64_t elided_indexed{},elided_readers{},elided_writers{};
        VkPipeline pipeline{};
        uint64_t pipeline_ceiling{};
        std::array<PipelineStep,8> prior{};
        unsigned prior_count{};
        unsigned count{};
        uint32_t vertex_mask{};
        std::array<Descriptors,16> descriptors{};
        // Compute bindings are independent of the graphics bind point.
        VkPipeline compute{};
        uint64_t compute_ceiling{};
        unsigned compute_count{};
        std::array<Descriptors,4> compute_descriptors{};
        std::array<Vertex,32> vertices{};
        // Dynamic state on opposite sides of a bind is not interchangeable.
        std::array<Raster,2> raster{};
        void invalidate_bindings() noexcept {
            count=prior_count=0;vertex_mask=0;pipeline=resolved=VK_NULL_HANDLE;raster={};
            compute=VK_NULL_HANDLE;compute_count=0;
            resolved_generation=0;
        }
        void clear() noexcept {
            invalidate_bindings();
            narrow=nullptr;
            elided_indexed=elided_readers=elided_writers=0;
        }
    };
    using BindSlots=std::array<StockBinds,1024>;
    std::unique_ptr<BindSlots> m_bind_slots;
    StockBinds* bind_slot(VkCommandBuffer cb) const noexcept;
    struct StockRasterHint {
        VkPipeline handle{};
        uint64_t instance{},epoch{},generation{};
        bool reader{},writer{};
        StockHudKind hud_candidate{};
    };
    std::atomic_uint64_t m_stock_raster_epoch{1};
    StockRasterHint raster_hint(VkPipeline pipeline,const Pipeline* publish=nullptr) const noexcept;
    StockRasterHint bound_raster_hint(const StockBinds& slot) const noexcept;
    bool stock_attachment_only(VkCommandBuffer,ShaderCommand,bool) noexcept;
    struct Command { VkCommandPool pool{}; VkCommandBufferLevel level{}; uint64_t generation{};
        struct {
            VkImage graded{};
            uint64_t generation{};
            StockHudLens lens{};
            VkExtent2D size{};
            VkRect2D area{};
            StockBinds::Raster raster{};
            GlyphImage glyph{};
            StockPromptScope prompt{};
            bool pending{},active{},strip{};
        } hud;
        std::atomic_bool recording{}, executable{};
        bool cleared_for_begin{};
        std::map<std::pair<VkPipelineBindPoint, uint32_t>, Bound> sets;
        std::map<VkPipelineBindPoint,std::pair<VkPipeline,uint64_t>> pipelines;
        PrivateDisplayRasterCommands display_raster;
        PrivateCameraRasterState replay_raster;
        std::optional<DrawBindings::Index> index;
        struct VertexBinding { VkBuffer buffer{}; uint64_t generation{}; VkDeviceSize offset{}; };
        std::map<uint32_t,VertexBinding> vertices;
        CameraRecording camera_recording;
        std::vector<std::shared_ptr<const CameraSource>> camera_sources;
        std::shared_ptr<const RenderPassScope> render_scope;
        std::shared_ptr<const CameraRecording> cached_recording;
        const CameraRecording& recorded() const {
            return cached_recording ? *cached_recording : camera_recording;
        }
        // Only executable buffers reach execution/submit. Transfer their vectors
        // once; reset starts a new generation without mutating retained readers.
        const std::shared_ptr<const CameraRecording>& freeze_recording() {
            if(!cached_recording)
                cached_recording=std::make_shared<const CameraRecording>(std::move(camera_recording));
            return cached_recording;
        }
        const char* scope_failure{};
        bool inside_render_pass{}; // unsupported scope is not the same as being outside a pass
        bool conditional_scope_seen{}, replay_inheritance{}, replay_primary{}, reflection_seen{};
        uint64_t order{};
        VkCommandBufferUsageFlags flags{};
        uint64_t next_packed_world_transaction{};
        VkRenderPass inherited_pass{}; VkFramebuffer inherited_framebuffer{};
        uint64_t inherited_pass_generation{}, inherited_framebuffer_generation{};
        uint8_t stock_call_hint{};
        StockDepthSamples depth_samples{};
        StockBinds* stock_binds{};
        bool compute_pending() const noexcept {
            return stock_binds && (stock_binds->compute || stock_binds->compute_count);
        }
        bool inherited_without_stock_depth{}, inherited_offscreen{};
        // A null inheritance framebuffer is resolved by the executing
        // primary. An abbreviated recording requires this check *each* time.
        bool deferred_framebuffer{}, requires_offscreen{};
        uint32_t inherited_subpass{};
        VkBool32 inherited_occlusion{}; VkQueryControlFlags inherited_query_flags{};
        size_t camera_bytes{}, secondary_bytes{}; };
    void clear_recording(Command& command);
    void retire_stock_binds(Command& command) noexcept;
    void apply_stock_pipeline(Command& command);
    void apply_stock_compute(Command& command);
    void bind_pipeline_locked(Command& command,VkPipelineBindPoint point,VkPipeline handle,uint64_t ceiling);
    void apply_stock_binds(Command& command,bool vertices=true);
    void bind_locked(Command& command,VkPipelineBindPoint point,VkPipelineLayout layout,uint32_t first,
        std::span<const VkDescriptorSet> sets,std::span<const uint32_t> offsets,uint64_t ceiling);
    bool charge_event(Command& command, size_t bytes);
    void describe_barrier(BarrierCommand& event,const Command& command,VkPipelineStageFlags source,VkPipelineStageFlags destination,
        VkDependencyFlags flags,std::span<const VkMemoryBarrier> memory,std::span<const VkBufferMemoryBarrier> buffers,
        std::span<const VkImageMemoryBarrier> images) const;
    void render_boundary(Command& command, RenderPassBoundary boundary);
    void transfer(Command& command, ImageTransfer transfer);
    std::optional<BufferSlice> buffer_slice(VkBuffer buffer, VkDeviceSize offset, VkDeviceSize size) const;
    uintptr_t coherent_uniform_pointer(const BufferSlice& slice, uint64_t map_generation) const;
    bool recording_current(const Command& command,VkCommandBuffer owner={},DrawSubmitWindow::RecordingIssue* issue=nullptr) const;
    std::optional<BoundSet> pending_draw_set(VkCommandBuffer command,uint64_t recording,
        const RecordedCameraCommand& call,uint32_t index) const;
    std::shared_ptr<const DrawBindings> snapshot_draw_bindings(const Command& command,const Pipeline& pipeline,
        const RecordedCameraCommand& call) const;
    bool draw_bindings_current(const RecordedCameraCommand& call) const;
    std::optional<ShaderImageAccess> current_occlusion_sample(const ImageAccessList& recorded) const;
    bool display_vertices_current(const DisplayVertices& vertices) const;
    std::optional<Submission::DownsampleUniform> occlusion_uniform(
        const RecordedCameraCommand& call, HostReader read) const;
    bool ao_noise_upload(const ImageMutation& event,HostReader read,size_t& remaining) const;
    std::optional<HbaoUniform> hbao_uniform(const CommandPoint& dispatch,const ShaderBufferAccess& binding,
        const ImageAccessList& images,std::array<uint32_t,3> groups,HostReader read) const;
    std::optional<BufferSlice> submit_uniform(const ShaderBufferAccess& access,
        std::span<std::byte> bytes,HostReader read) const;
    std::optional<Submission::Mip0Footprint> mip0_footprint(
        const RecordedCameraCommand& call,HostReader read) const;
    bool order_submission(Submission& submission, size_t& bytes, HostReader read_uniform, bool stock = true) const;
    std::shared_ptr<Submission> effective_submission(const Submission& original,uint32_t batch,uint32_t slot,
        SubmittedCommand replacement,HostReader read_uniform) const;
    bool read_generated_bytes(const BufferSlice& source,std::span<std::byte> bytes,HostReader read,
        Submission::MatrixInputMiss* miss=nullptr,bool stock_indices=false) const;
    struct MaterialField {
        BufferSlice slice;
        uint64_t version{}, pending_map{}, publication{};
        uintptr_t caller_rva{};
        uint32_t value{};
        bool native{};
    };
    using MaterialFields=std::map<VkDeviceSize,MaterialField>;
    void watch_material_record(const BufferSlice&);
    void invalidate_material_words(VkDeviceMemory,VkDeviceSize,VkDeviceSize);
    void retire_material_words(VkDeviceMemory,VkBuffer,VkDeviceSize,VkDeviceSize);
    void sample_material_unmap(VkDeviceMemory,HostReader);
    void seal_material_unmap(VkDeviceMemory);
    const MaterialField* current_material_word(const BufferSlice&) const;
    bool read_material_word(const BufferSlice&,uint32_t&,MaterialUploadWord&) const;
    enum class ViewportComparison { Unreadable, Changed, Match };
    ViewportComparison compare_viewport_bytes(const BufferSlice&,std::span<const std::byte>,HostReader) const;
    void watch_stock_matrix_inputs(const RecordedCameraCommand& call,HostReader read);
    bool read_sealed_matrix_input(const BufferSlice&,std::span<std::byte>,HostReader) const;
    bool read_reflection_probe_bytes(const BufferSlice&,std::span<std::byte>,HostReader) const;
    std::optional<RecordedCameraCommand::ZoneBinding> zone_binding(VkCommandBuffer command,uint32_t set,
        uint32_t binding) const;
    std::optional<BufferSlice> zone_buffer(const RecordedCameraCommand::ZoneBinding& bound,uint32_t binding,
        uint32_t element,VkDeviceSize offset,VkDeviceSize bytes) const;
    void observe_zone_scopes(Submission& submission,HostReader read) const;
    void capture_skinning_audit(Command& command,const Pipeline& pipeline,const RecordedCameraCommand& call);
    std::optional<RecordedCameraCommand::SkinningWriter> skinning_writer(
        const Command& command,const Pipeline& pipeline,const RecordedCameraCommand& call) const;
    std::optional<std::array<BufferSlice,2>> skinning_stores(const RecordedCameraCommand& call) const;
    void sample_skinning_audit(Submission& submission,HostReader read);
    std::optional<BufferSlice> generated_binding(const RecordedCameraCommand& call,uint32_t set,uint32_t binding,
        VkShaderStageFlags stage,VkBufferUsageFlags usage) const;
    std::optional<Submission::GeneratedWrite> generated_write(const RecordedCameraCommand& call,
        uint64_t visibility,HostReader read) const;
    std::optional<Submission::GeneratedRead> generated_read(const RecordedCameraCommand& call,HostReader read,
        const PrivateCameraSharedBuffer* private_output=nullptr,uint64_t transaction=0) const;
    std::optional<std::vector<uint32_t>> generated_selectors(const RecordedCameraCommand& call,
        std::array<uint32_t,3> groups,VkDeviceSize viewport_bytes,VkDeviceSize output_bytes,HostReader read,
        const char** rejection=nullptr,std::optional<Submission::MatrixInputMiss>* input_miss=nullptr,bool stock=false) const;
    std::optional<std::vector<uint32_t>> generated_lanes(const RecordedCameraCommand& call,
        const BufferSlice& input,HostReader read,bool sparse=false,
        std::optional<std::bitset<32>> rows_at_submit={}) const;
    std::optional<BufferSlice> original_matrix_binding(const ShaderBufferAccess& access,
        const RecordedCameraCommand::ZoneBinding* geometry_table=nullptr) const;
    std::optional<Submission::OriginalViewport> original_viewport_at_submit(const BufferSlice& descriptor,
        HostReader read,BufferSlice& upload,const char** rejection,const RecordedCameraCommand& call,
        std::optional<Submission::ViewportSubmitMiss>* miss) const;
    std::optional<Submission::OriginalMatrixWrite> original_matrix_write(const RecordedCameraCommand& call,HostReader read,
        const char** rejection,std::optional<Submission::ViewportSubmitMiss>* miss,
        std::optional<Submission::MatrixInputMiss>* input_miss) const;
    std::optional<Submission::OriginalMatrixRead> original_matrix_read(const RecordedCameraCommand& call,
        HostReader read,std::optional<std::bitset<32>> rows_at_submit) const;
    const Pipeline* bound_pipeline(VkCommandBuffer command,VkPipelineBindPoint point) const;
    const Pipeline* bound_pipeline(const Command& command,VkPipelineBindPoint point) const;
    enum class BufferObservation { Full, Writes, StockMatrixConsumer };
    std::optional<std::vector<ShaderBufferAccess>> shader_buffer_accesses(VkCommandBuffer command,VkPipelineBindPoint point,
        ShaderBufferRejection* rejection=nullptr,
        std::optional<RecordedCameraCommand::ZoneBinding>* position_table=nullptr,
        std::optional<RecordedCameraCommand::ZoneBinding>* tangent_table=nullptr,
        bool defer_depth_alpha=false,BufferObservation observation=BufferObservation::Full) const;
    std::optional<std::vector<ShaderBufferAccess>> resolved_buffer_accesses(const Command&,const Pipeline&,
        ShaderBufferRejection*,std::optional<RecordedCameraCommand::ZoneBinding>*,
        std::optional<RecordedCameraCommand::ZoneBinding>*,bool,BufferObservation) const;
    std::optional<std::bitset<32>> indexed_rows(const RecordedCameraCommand& call,HostReader read) const;
    std::optional<Submission::PositionReads> submitted_position_reads(const RecordedCameraCommand& call,
        HostReader read,std::optional<std::bitset<32>>& row_mask) const;
    std::optional<RecordedCameraCommand::DepthAlphaTables> depth_alpha_tables(VkCommandBuffer command) const;
    std::optional<Submission::DepthAlphaReads> submitted_depth_alpha(const RecordedCameraCommand& call,
        HostReader read,Submission::DepthAlphaMiss& miss) const;
    std::optional<ShaderBufferAccess> selected_position_slot(const RecordedCameraCommand::ZoneBinding& table,
        uint32_t binding,uint32_t element) const;
    std::shared_ptr<const ImageAccessList> shader_image_accesses(VkCommandBuffer command,VkPipelineBindPoint point,
        ShaderImageRejection* rejection=nullptr,bool defer_depth_alpha=false,bool writes_only=false) const;
    std::shared_ptr<const RenderPassScope> render_scope(VkFramebuffer framebuffer, VkRenderPass pass,
        uint32_t subpass, VkRect2D area, const char** failure=nullptr, bool observe=false) const;
    std::optional<ImageSlice> observed_image_slice(VkImage handle, VkImageSubresourceRange range, bool observe) const;
    std::optional<ImageSlice> observed_image_slice_locked(VkImage handle,VkImageSubresourceRange range,bool observe) const;
    std::optional<ImageSlice> observed_image_slice(VkImageView handle, bool observe) const;
    const ImageSlice* descriptor_image_slice(VkImageView handle,uint64_t generation) const;
    const Layout* set_layout(const Set& set) const;
    std::optional<std::vector<std::pair<uint32_t, uint32_t>>> elements(
        const Layout& layout, uint32_t binding, uint32_t first, uint32_t count) const;
    uint64_t next();
    void erase_set(VkDescriptorSet set);
    void clear_elements(Set& set);
    void put_element(VkDescriptorSet handle,Set& set,std::pair<uint32_t,uint32_t> key,const Element& element);
    Element describe_descriptor(const VkWriteDescriptorSet& write,VkDescriptorType type,size_t index) const;
    void invalidate_memory(VkDeviceMemory memory,VkDeviceSize offset,VkDeviceSize size,const char* cause,
        uintptr_t actor=0,std::source_location site=std::source_location::current(),bool remapping=false);
    void watch_stock_mapping(const Memory& memory,VkDeviceSize offset,VkDeviceSize bytes);
    // Negative filter only. Keep old address bits until the entire ledger resets.
    PrivateSkinningReach::SetFilter m_stock_write_pages;
    std::atomic_bool m_filter_stock_writes{};
    mutable LedgerMutex m_mutex;
    std::atomic_bool m_failed{};
    bool m_dedicated_image_aliasing{};
    VkDeviceSize m_buffer_image_granularity{};
    bool m_viewport_trace{};
    struct TaintTrace {
        UploadWriteEvidence evidence;
        uint64_t serial{};
    };
    std::vector<TaintTrace> m_viewport_writes;
    std::vector<Submission::ViewportRetirement> m_viewport_retirements;
    size_t m_viewport_retirement_cursor{};
    std::vector<Submission::ViewportSubmitMiss::HostAccess> m_native_map_history;
    size_t m_native_map_cursor{};
    uint64_t m_viewport_write_serial{};
    std::multimap<uint64_t,size_t> m_viewport_pending_writes;
    using MemoryTable=std::unordered_map<VkDeviceMemory,Memory>;
    void trace_write(MemoryTable::const_iterator allocation,VkDeviceSize begin,
        VkDeviceSize size,TaintChange cause,uintptr_t resource,const WriteOrigin& origin,std::source_location site);
    void trace_write_submission(const Submission& submission);
    std::source_location m_observer_failure{}, m_sync_suspension{};
    void note_draw_rejection(const char* reason);
    bool m_draw_journal{};
    bool m_retain_draw_submits{};
    bool m_capture_packed_writers{};
    size_t m_packed_writer_bytes{};
    std::atomic_uint64_t m_generation{};
    std::atomic_uint64_t m_image_epoch{};
    inline static std::atomic_uint64_t next_descriptor_instance{};
    const uint64_t m_descriptor_instance=++next_descriptor_instance;
    std::atomic_uint64_t m_descriptor_lifetime_epoch{};
    using DescriptorSlotEpochs=std::array<std::atomic_uint64_t,4096>;
    const std::unique_ptr<DescriptorSlotEpochs> m_descriptor_slot_epochs=std::make_unique<DescriptorSlotEpochs>();
    struct CachedImageAccess {
        std::weak_ptr<const ImageAccessList> list;
        size_t bytes{};
    };
    mutable std::map<std::vector<uint64_t>, CachedImageAccess> m_image_access_cache;
    mutable size_t m_image_access_cache_bytes{};
    bool m_stock_sample_filter{},m_stock_robust_buffers{};
    uint32_t m_stock_viewport_slots{1};
    StockMarkerLimits m_stock_marker_limits{};
    VkDevice m_stock_read_device{};
    PFN_vkMapMemory m_stock_read_map{};
    PFN_vkUnmapMemory m_stock_read_unmap{};
    std::shared_ptr<const Submission> m_last_submission;
    std::weak_ptr<const Submission> m_pending_submission;
    DrawSubmitWindow m_draw_window;
    // Independent secondary completions never wait for the resource ledger.
    // Only diagnostic counts are shared; this mutex never nests the ledger.
    struct CompletedDraws { uint64_t ended{},indexed{},readers{},writers{}; };
    std::mutex m_completed_mutex;
    CompletedDraws m_completed;
    VkQueue m_stock_present_queue{};
    void interrupt_stock_signal(VkSemaphore semaphore) noexcept;
    void track_stock_display(const std::shared_ptr<Submission>& submission);
    size_t m_draw_window_bytes{};
    bool m_draw_window_started{},m_draw_window_failed{};
    size_t m_snapshot_bytes{};
    size_t m_element_count{}, m_descriptor_pages{}, m_descriptor_peak_pages{};
    size_t m_descriptor_sparse_pages{}, m_descriptor_table_pages{};
    std::atomic_uint64_t m_buffer_binding_epoch{};
    std::chrono::steady_clock::time_point m_next_skinning_audit{};
    PrivateSkinningReach::SetFilter m_skinning_sets;
    const std::unique_ptr<PrivateSkinningReach::SetFilter> m_stock_post_sets=std::make_unique<PrivateSkinningReach::SetFilter>();
    bool m_skinning_probe{},m_skinning_only{};
    unsigned m_skinning_audits{};
    size_t m_recorded_bytes{}, m_recorded_calls{};
    // One owner for the executable secondary plus one per live primary
    // execution edge. External submit snapshots have their own byte cap.
    struct SecondaryCharge {size_t bytes{}, owners{};};
    std::unordered_map<const CameraRecording*,SecondaryCharge> m_secondary_charges;
    std::unordered_map<VkDescriptorSetLayout, Layout> m_layouts;
    std::unordered_map<VkPipelineLayout, PipelineLayout> m_pipeline_layouts;
    std::map<VkShaderModule,Shader> m_shaders;
    std::unordered_map<VkPipeline,Pipeline> m_pipelines;
    std::map<VkDescriptorPool, Pool> m_pools;
    std::unordered_map<VkDescriptorSet, Set> m_sets;
    std::map<VkDescriptorSet, RejectedCandidateSet> m_rejected_candidate_sets;
    std::map<VkDescriptorSet, std::vector<DescriptorMirror>> m_descriptor_mirrors;
    size_t m_descriptor_mirror_count{};
    std::unordered_map<VkBuffer, Buffer> m_buffers;
    size_t m_peak_buffers{};
    MemoryTable m_memories;
    // Nodes survive rehash. Unlink before erase so pointer-write checks can
    // walk only live mappings without a per-Map tree allocation or lookup.
    std::vector<std::pair<VkDeviceMemory,Memory*>> m_mapped_memories;
    void unlink_mapping(Memory& memory) noexcept;
    std::atomic_bool m_material_uploads{};
    size_t m_material_word_count{};
    std::map<VkDeviceMemory,MaterialFields> m_material_fields;
    struct MatrixInputWatch {BufferSlice binding;std::vector<std::byte> bytes;uint64_t map_epoch{};};
    std::map<VkDeviceMemory,std::vector<MatrixInputWatch>> m_stock_matrix_watches;
    std::map<VkBuffer,std::shared_ptr<const DisplayVertices>> m_display_vertices;
    std::unordered_map<VkImage, Image> m_images;
    std::map<VkSwapchainKHR, Swapchain> m_swapchains;
    std::unordered_map<VkImageView, View> m_views;
    struct PrivateBuffer { PrivateCameraSharedBuffer owner; BufferSlice slice; };
    struct PrivateImage { PrivateCameraSharedImage owner; ImageSlice slice; };
    std::map<VkBuffer,PrivateBuffer> m_private_buffers;
    std::map<VkImage,PrivateImage> m_private_images;
    struct Sampler {
        uint64_t generation{};
        bool lod_zero{}, nearest_clamp{}, lod_zero_and_one{}, linear_clamp{}, ssr_lod{};
        uint32_t references{1};
    };
    std::map<VkSampler, Sampler> m_samplers;
    struct Semaphore {
        uint64_t generation{};
        std::optional<SubmitBatch::Position> signal;
    };
    std::map<VkSemaphore, Semaphore> m_binary_semaphores;
    bool m_binary_sync_suspended{};
    std::map<VkRenderPass, RenderPass> m_render_passes;
    void forget_framebuffer(VkFramebuffer);
    mutable std::list<VkFramebuffer> m_recent_framebuffers;
    std::unordered_map<VkFramebuffer, Framebuffer> m_framebuffers;
    std::array<StockNativeTargets::Binding,StockNativeTargets::count> m_survey_bank{};
    uint64_t m_survey_framebuffers{};
    uint32_t m_survey_attachments{};
    std::unordered_map<VkCommandBuffer, Command> m_commands;
    std::map<VkCommandPool,std::set<VkCommandBuffer>> m_command_members;
    std::map<VkCommandPool,VkQueueFlags> m_stock_sync_pools;
    std::vector<Snapshot> m_snapshots;
};

} // namespace detroitvr
