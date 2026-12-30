#include "PrivateCameraResources.hpp"
#include "StockGeometryReader.hpp"
#include "StockClothReader.hpp"
#include "StockGeometrySteam.hpp"
#include "runtime/StockDisplayMode.hpp"
#include "runtime/StockDisplayLaunch.hpp"
#include "PrivateNativeCameraObserver.hpp"
#include "PrivateQueryInheritance.hpp"
#include "PrivateSkinningReach.hpp"
#include "common/PrivateReflectionProbeOwnership.hpp"
#include "common/PrivateSsrProducerConstants.hpp"
#include "PrivateDepthFootprint.hpp"
#include "common/PrivateTemporalResetConstants.hpp"
#include "common/QuanticSceneColorCoverage.hpp"
#include "shaders/generated/PrivateTemporalResetSpirv.hpp"
#include "shaders/generated/PrivateSsrResetSpirv.hpp"

#include <algorithm>
#include <cmath>
#include <string_view>
#include <limits>
#include <sstream>
#include <utility>

namespace detroitvr {
namespace {
// An unrecognized vertex reader remains evidence-only, even when its
// descriptor layout happens to match a supported deformation stream.
bool geometry_candidate(const auto& pipeline) {
    if(stock_display_launch.load(std::memory_order_relaxed)!=StockDisplayLaunch::Geometry) return false;
    const auto table=pipeline.resource_stages.find({1,39});
    return table!=pipeline.resource_stages.end() && (table->second&VK_SHADER_STAGE_VERTEX_BIT);
}

constexpr size_t kObjects = 16384, kSnapshots = 2048, kSnapshotBytes = 16 * 1024 * 1024;
constexpr size_t kStockFramebuffers = 4 * kObjects;
// Chapter streaming can overlap the outgoing and incoming buffer inventories
// (Jericho train). Bound the stock handle metadata, not total creations.
constexpr size_t kStockBuffers = 4 * kObjects;
constexpr size_t kRecordedBytes = 32 * 1024 * 1024, kRecordedCalls = 32768;
constexpr size_t kImageAccessBytes = 64 * 1024 * 1024, kImageAccessVersions = 4096;
// Independent budgets: sparse pages own full Elements; stock tables own
// 32 buffer infos and at most 32 generation stamps per page. Charge holes
// in the table extent too, not just pages containing an initialized slot.
constexpr size_t kDescriptorPages = 65536;
constexpr size_t kDescriptorTablePages = 262144;
constexpr size_t kMaterialWords=16384, kMaterialWordsPerUnmap=4096;
constexpr auto material_usage=VK_BUFFER_USAGE_STORAGE_BUFFER_BIT|VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
constexpr auto host_coherent=VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
constexpr PrivateCameraResources::MaterialUploadValues material_words(VkDeviceSize bytes) {
    if(bytes==48) return {32,36,40};
    if(bytes==64) return {32,36,40,44,48};
    return {};
}
std::array<VkStructureType,4> diagnostic_chain(const void* next) {
    std::array<VkStructureType,4> nodes;
    nodes.fill(VK_STRUCTURE_TYPE_MAX_ENUM);
    auto* base=static_cast<const VkBaseInStructure*>(next);
    for(auto& type:nodes) {
        if(!base) break;
        type=base->sType;
        base=base->pNext;
    }
    return nodes;
}
void print_diagnostic_chain(std::ostream& out,const std::array<VkStructureType,4>& nodes) {
    bool first=true;
    for(const auto type:nodes) {
        if(type==VK_STRUCTURE_TYPE_MAX_ENUM) break;
        if(!first) out<<',';
        out<<type;first=false;
    }
    if(first) out<<"none";
}

std::string describe_candidate_layout(const VkDescriptorSetLayoutCreateInfo& info) {
    if(!info.pBindings || info.bindingCount>128) return {};
    // Interfaces of the captured density and octree compute bindings.
    constexpr uint64_t density=(1ull<<5)|(1ull<<16)|(1ull<<17)|(1ull<<24)|(1ull<<52)|(1ull<<53)|(1ull<<54);
    constexpr uint64_t octree=(1ull<<12)|(1ull<<13)|(1ull<<14)|(1ull<<19)|(1ull<<25)|(1ull<<26)|(1ull<<33)|(1ull<<54)|(1ull<<58);
    uint64_t mask{};
    for(uint32_t n{};n<info.bindingCount;++n) {
        const auto number=info.pBindings[n].binding;
        if(number<64) mask|=1ull<<number;
    }
    if((mask&density)!=density && (mask&octree)!=octree) return {};
    std::ostringstream out;
    out<<"flags=0x"<<std::hex<<info.flags<<std::dec<<" chain=";
    print_diagnostic_chain(out,diagnostic_chain(info.pNext));
    const auto* flags=static_cast<const VkDescriptorSetLayoutBindingFlagsCreateInfo*>(info.pNext);
    if(flags && (flags->sType!=VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO ||
        flags->bindingCount!=info.bindingCount || !flags->pBindingFlags)) flags=nullptr;
    out<<" bindings=";
    for(uint32_t n{};n<info.bindingCount;++n) {
        const auto& b=info.pBindings[n];
        if(n) out<<',';
        out<<b.binding<<':'<<b.descriptorType<<':'<<b.descriptorCount<<':'<<std::hex<<b.stageFlags<<':'
            <<(flags ? flags->pBindingFlags[n] : 0)<<std::dec<<(b.pImmutableSamplers ? ":immutable" : "");
    }
    return out.str();
}
bool dynamic(VkDescriptorType t) {
    return t == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC || t == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC;
}
bool buffer_type(VkDescriptorType t) {
    return t == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER || t == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER || dynamic(t);
}
bool image_type(VkDescriptorType t) {
    return t == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER || t == VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE ||
        t == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE || t == VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT;
}
bool interval(VkDeviceSize total, VkDeviceSize offset, VkDeviceSize size) {
    return size && offset < total && size <= total - offset;
}
const char* alias_mismatch(const VkImageCreateInfo& owner, const VkImageCreateInfo& alias, bool same_families) {
    // Narrow subset of VUID-vkBindImageMemory-memory-02629. Exclusive images
    // have no queue-family list to compare. A shared allocation is not shared eye history.
    if (owner.format != alias.format) return "parent-image-alias-format";
    if (owner.flags != alias.flags || !(owner.flags & VK_IMAGE_CREATE_ALIAS_BIT)) return "parent-image-alias-flags";
    if (owner.imageType != VK_IMAGE_TYPE_2D || owner.imageType != alias.imageType) return "parent-image-alias-type";
    if (owner.usage != alias.usage) return "parent-image-alias-usage";
    if (owner.mipLevels != alias.mipLevels || owner.samples != alias.samples ||
        owner.tiling != alias.tiling || owner.initialLayout != alias.initialLayout) return "parent-image-alias-layout-or-sampling";
    if (!same_families)
        return "parent-image-alias-sharing-mode";
    if (alias.extent.width > owner.extent.width || alias.extent.height > owner.extent.height ||
        alias.extent.depth > owner.extent.depth || alias.arrayLayers > owner.arrayLayers) return "parent-image-alias-extent-or-layers";
    return nullptr;
}
bool observed_color_alias(const VkImageCreateInfo& owner,const VkImageCreateInfo& alias,bool same_families) {
    if(owner.flags!=VK_IMAGE_CREATE_ALIAS_BIT || owner.tiling!=VK_IMAGE_TILING_OPTIMAL ||
        owner.samples!=VK_SAMPLE_COUNT_1_BIT || owner.mipLevels!=1 || owner.arrayLayers!=1 ||
        owner.extent.width!=alias.extent.width || owner.extent.height!=alias.extent.height ||
        !(owner.usage&VK_IMAGE_USAGE_STORAGE_BIT) || !(alias.usage&VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)) return false;
    // The retail renderer uses three cross-format bindings (archived images
    // 935, 1033, 1047). A successful bind and driver memory requirements let
    // the observer revoke overlapping proof, not reinterpret the pixels.
    auto comparable=alias;
    if(owner.format==VK_FORMAT_B8G8R8A8_UNORM && alias.format==VK_FORMAT_B8G8R8A8_SRGB &&
        owner.usage==(alias.usage|VK_IMAGE_USAGE_STORAGE_BIT) && !(alias.usage&VK_IMAGE_USAGE_STORAGE_BIT))
        comparable.usage=owner.usage;
    else if(owner.format==VK_FORMAT_B8G8R8A8_UNORM && alias.format==VK_FORMAT_R32_UINT &&
        alias.flags==(owner.flags|VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT))
        comparable.flags=owner.flags;
    else if(owner.format!=VK_FORMAT_R16G16B16A16_SFLOAT || alias.format!=VK_FORMAT_R32G32_SINT)
        return false;
    comparable.format=owner.format;
    return !alias_mismatch(owner,comparable,same_families);
}
}

// Observers must never throw through the Vulkan ABI or replace game results.
#define OBSERVE try { auto guard = lock(); if (m_failed) return;
#define OBSERVED } catch (...) { unsupported(); }

namespace {
size_t descriptor_memo_index(VkDescriptorSet set,uint32_t binding,uint32_t element) noexcept {
    auto h=uint64_t(reinterpret_cast<uintptr_t>(set))>>4;
    h^=(uint64_t(binding)<<32)|element;
    h=(h^(h>>30))*0xbf58476d1ce4e5b9ull;
    return size_t(h^(h>>32))&4095;
}
struct DescriptorMemoEntry {
    uint64_t instance{}, lifetime{}, resource{}, slot{};
    VkDescriptorSet set{};
    uint32_t binding{}, element{};
    VkDescriptorType type{};
    // type tags the payload. Don't reserve two payloads for each of
    // 4096 entries on every recording thread.
    union {
        VkDescriptorImageInfo image{};
        VkDescriptorBufferInfo buffer;
    };
};
DescriptorMemoEntry& descriptor_memo(size_t index) noexcept {
    thread_local std::array<DescriptorMemoEntry,4096> memo{};
    return memo[index];
}
}

uint64_t PrivateCameraResources::next() {
    // Only ledger owners allocate IDs. Recording threads only sample the
    // high-water mark, never an object or a pointer into the resource maps.
    const auto value=m_generation.load(std::memory_order_relaxed);
    if (value == std::numeric_limits<uint64_t>::max()) { unsupported(); return 0; }
    m_generation.store(value+1,std::memory_order_release);
    return value+1;
}
void PrivateCameraResources::reset() {
    auto guard = lock();
    m_filter_stock_writes=false;
    m_stock_write_pages.reset();
    ++m_descriptor_lifetime_epoch;
    for (auto& [_, mirrors] : m_descriptor_mirrors) for (auto& mirror : mirrors) mirror.lease.invalidate();
    m_descriptor_mirrors.clear();m_descriptor_mirror_count=0;
    m_layouts.clear(); m_pipeline_layouts.clear(); m_pools.clear(); m_sets.clear();
    m_rejected_candidate_sets.clear();
    m_stock_raster_epoch.fetch_add(1,std::memory_order_release);
    m_shaders.clear();m_pipelines.clear();
    for(auto& [_,cmd]:m_commands) retire_stock_binds(cmd);
    m_mapped_memories.clear();
    m_buffers.clear(); m_memories.clear(); m_commands.clear(); m_snapshots.clear();m_stock_sync_pools.clear();
    m_peak_buffers=0;
    m_command_members.clear();
    m_material_fields.clear();m_material_word_count=0;m_material_uploads=false;
    m_stock_matrix_watches.clear();
    m_display_vertices.clear();
    m_images.clear(); m_views.clear(); m_samplers.clear(); m_render_passes.clear(); m_framebuffers.clear();
    m_survey_bank={};m_survey_framebuffers=0;m_survey_attachments=0;
    m_recent_framebuffers.clear();
    m_dedicated_image_aliasing = false;
    m_buffer_image_granularity=0;
    m_viewport_trace=false;m_viewport_writes.clear();m_viewport_pending_writes.clear();m_viewport_write_serial=0;
    m_viewport_retirements.clear();m_viewport_retirement_cursor=0;
    m_native_map_history.clear();m_native_map_cursor=0;
    m_binary_semaphores.clear();
    m_private_buffers.clear(); m_private_images.clear();
    m_swapchains.clear();
    m_image_access_cache.clear(); m_image_access_cache_bytes=0; m_image_epoch=next();
    m_last_submission.reset();
    m_pending_submission.reset();
    m_draw_journal=false;m_retain_draw_submits=false;m_capture_packed_writers=false;m_packed_writer_bytes=0;
    m_observer_failure={};
    m_draw_window={};m_stock_present_queue={};m_draw_window_bytes=0;m_draw_window_started=m_draw_window_failed=false;
    {std::scoped_lock completed(m_completed_mutex);m_completed={};}
    m_secondary_charges.clear();
    m_snapshot_bytes = m_element_count = m_recorded_bytes = m_recorded_calls = 0;
    m_descriptor_pages=m_descriptor_peak_pages=0;
    m_descriptor_sparse_pages=m_descriptor_table_pages=0;
    m_buffer_binding_epoch=next();
    m_next_skinning_audit={};m_skinning_audits=0;
    m_skinning_probe=m_skinning_only=false;m_skinning_sets.reset();
    m_stock_post_sets->reset();
    m_stock_strip={};
    m_stock_sample_filter=m_stock_robust_buffers=false;m_stock_viewport_slots=1;
    m_stock_marker_limits={};
    m_stock_read_device=VK_NULL_HANDLE;m_stock_read_map=nullptr;m_stock_read_unmap=nullptr;
    m_failed = m_generation == std::numeric_limits<uint64_t>::max();
    // Never recycle a token retained by a caller across device recreation.
}
void PrivateCameraResources::enable_stock_sample_filter(uint32_t viewport_slots,bool robust_buffers,StockMarkerLimits limits) OBSERVE
    if(m_sets.empty() && m_commands.empty()) {
        if(!m_bind_slots) m_bind_slots=std::make_unique<BindSlots>();
#if defined(_WIN32)
        // Most stock operations are short. Avoid a kernel wakeup for every
        // contended draw but bound the spin during a long submission.
        m_mutex.stock_recording();
#endif
        m_stock_sample_filter=true;m_stock_viewport_slots=std::clamp(viewport_slots,1u,2u);
        m_stock_robust_buffers=robust_buffers;
        m_stock_marker_limits=limits;
    }
OBSERVED
void PrivateCameraResources::configure_stock_selector_read(VkDevice device,PFN_vkMapMemory map,PFN_vkUnmapMemory unmap) OBSERVE
    if(m_stock_sample_filter && device && map && unmap && m_memories.empty()) {
        m_stock_read_device=device;m_stock_read_map=map;m_stock_read_unmap=unmap;
        // Direct selector reads leave only display vertices and CPU
        // publications to invalidate on a native Map. Traces need all maps.
        m_filter_stock_writes=!m_viewport_trace && !m_material_uploads && m_stock_matrix_watches.empty();
    }
OBSERVED
void PrivateCameraResources::retire_stock_viewport_uploads(uint64_t frame_scope) OBSERVE
    if(!m_stock_sample_filter) return;
    std::erase_if(m_snapshots,[&](const auto& old) {
        if(!old.native_viewport || (frame_scope && (!old.native_viewport->owner || !old.native_viewport->owner->source ||
            old.native_viewport->owner->source->frame_scope!=frame_scope))) return false;
        if(const auto m=m_memories.find(old.memory);m!=m_memories.end() && m->second.generation==old.allocation) {
            --m->second.snapshot_count;
            --m->second.viewport_snapshots;
        }
        m_snapshot_bytes-=old.bytes.size();
        return true;
    });
OBSERVED
void PrivateCameraResources::enable_viewport_trace() OBSERVE
    m_stock_raster_epoch.fetch_add(1,std::memory_order_release);
    m_filter_stock_writes=false;
    m_native_map_history.reserve(4096);
    m_viewport_trace=true;
OBSERVED
void PrivateCameraResources::enable_material_uploads() OBSERVE
    m_stock_raster_epoch.fetch_add(1,std::memory_order_release);
    m_filter_stock_writes=false;
    m_material_uploads=true;
OBSERVED
void PrivateCameraResources::enable_draw_journal(bool retain_submits) OBSERVE
    if(m_commands.empty() && m_pipelines.empty()) {m_draw_journal=true;m_retain_draw_submits=retain_submits;}
OBSERVED
void PrivateCameraResources::enable_skinning_probe(bool only) OBSERVE
    if(m_commands.empty() && m_sets.empty()) {m_skinning_probe=true;m_skinning_only=only;}
OBSERVED
void PrivateCameraResources::enable_packed_writer_sources() OBSERVE
    if(m_draw_journal && m_shaders.empty() && m_pipelines.empty()) m_capture_packed_writers=true;
OBSERVED
void PrivateCameraResources::unsupported(std::source_location site) {
    auto guard = lock();
    if (m_failed) return;
    ++m_descriptor_lifetime_epoch;
    m_observer_failure=site;
    for (auto& [_, mirrors] : m_descriptor_mirrors) for (auto& mirror : mirrors) mirror.lease.invalidate();
    m_failed.store(true,std::memory_order_release);
}
bool PrivateCameraResources::healthy() const { std::scoped_lock guard(m_mutex); return !m_failed; }

void PrivateCameraResources::shader(VkShaderModule h,const VkShaderModuleCreateInfo& info) OBSERVE
    if(m_skinning_only && !std::ranges::any_of(PrivateSkinningReach::pins,[&](const auto& pin){return pin.bytes==info.codeSize;})) return;
    if(!h || m_shaders.size()>=kObjects) {unsupported();return;}
    Shader shader{next()};
    if(!info.pNext && !info.flags && info.pCode && info.codeSize%4==0 && info.codeSize<=8*1024*1024) {
        // Reflection reads only this call's immutable SPIR-V. Keep the shared
        // recorder available to the loading-screen thread while it runs.
        const bool parallel=m_stock_sample_filter;
        if(parallel) guard.unlock();
        shader.contract=reflect_quantic_camera_contract({info.pCode,info.codeSize/4});
        if(parallel) {
            guard.lock();
            if(m_failed || !m_stock_sample_filter) return;
            if(m_shaders.size()>=kObjects) {unsupported();return;}
        }
        if(m_draw_journal && shader.contract.access_complete)
            if(const auto digest=quantic_program_fingerprint({info.pCode,info.codeSize/4})) {
                for(size_t n{};n<8;++n) shader.digest_prefix=(shader.digest_prefix<<8)|(*digest)[n];
                if(shader.contract.stage==VK_SHADER_STAGE_VERTEX_BIT &&
                   stock_display_launch.load(std::memory_order_relaxed)==StockDisplayLaunch::Geometry) {
                    if(!shader.contract.indexed_matrix_reader && stock_geometry_steam_module(info.codeSize,*digest))
                        shader.contract.indexed_matrix_reader=true;
                    if(!shader.contract.direct_pass_matrix_reader &&
                       stock_geometry_pin(kStockHallwayClothPins,info.codeSize,*digest) &&
                       std::ranges::any_of(shader.contract.bindings,[](const auto& b) {
                           return b.role==QuanticCameraBufferRole::PassCamera && b.set==2 && b.binding==53;
                       })) shader.contract.direct_pass_matrix_reader=true;
                }
            }
        if((m_skinning_probe || m_draw_journal) &&
            shader.contract.stage==VK_SHADER_STAGE_COMPUTE_BIT) {
            constexpr std::string_view hex="0123456789abcdef";
            for(size_t i{};i<PrivateSkinningReach::pins.size();++i) {
                const auto& pin=PrivateSkinningReach::pins[i];
                if(info.codeSize!=pin.bytes) continue;
                const auto digest=quantic_program_fingerprint({info.pCode,info.codeSize/4});
                if(!digest) break;
                bool matches=true;
                for(size_t n{};n<digest->size() && matches;++n)
                    matches=pin.hash[n*2]==hex[(*digest)[n]>>4] && pin.hash[n*2+1]==hex[(*digest)[n]&15];
                if(matches) shader.skinning_variant=static_cast<uint8_t>(i+1);
            }
        }
        // Diagnostic only: November 18 walking capture, event 153475. Never
        // use a shader match or argument tuple as eye/camera admission.
        if(m_draw_journal && (info.codeSize==13848 || info.codeSize==43700)) {
            constexpr std::array<unsigned char,32> vertex{0x40,0xb1,0x65,0x3c,0xc6,0x00,0xac,0x52,0xc1,0xef,0x9b,0x3e,0x6c,0x9a,0x14,0x1f,0xa1,0x5b,0x04,0xca,0xf7,0x66,0xc4,0x13,0xac,0x49,0x04,0xd3,0xaf,0xe9,0x28,0xf6};
            constexpr std::array<unsigned char,32> fragment{0x81,0x3f,0x14,0x38,0x9d,0xbc,0x13,0x73,0xc4,0xa7,0xc0,0xfc,0x8a,0xdd,0xb7,0x26,0x85,0x56,0x58,0x8a,0xf3,0xfd,0x7f,0x74,0x65,0xe4,0x08,0x10,0xc9,0x5f,0x52,0x36};
            const auto hash=quantic_program_fingerprint({info.pCode,info.codeSize/4});
            if(info.codeSize==13848 && hash==vertex) shader.walking_probe_stage=1;
            if(info.codeSize==43700 && hash==fragment) shader.walking_probe_stage=2;
        }
        if(m_draw_journal && shader.contract.scene_zone_writer_slots)
            shader.zone_fingerprint=quantic_program_fingerprint({info.pCode,info.codeSize/4});
        if(m_capture_packed_writers && shader.zone_fingerprint && !m_shaders.contains(h) &&
            info.codeSize<=32*1024*1024-m_packed_writer_bytes) {
            for(const int slot:{1,4,5}) if(quantic_zone_variant(info.codeSize,*shader.zone_fingerprint,slot)) {
                shader.packed_writer_code=std::make_shared<const std::vector<uint32_t>>(info.pCode,info.pCode+info.codeSize/4);
                m_packed_writer_bytes+=info.codeSize;
                break;
            }
        }
        if(m_draw_journal && shader.contract.scene_zone_reflection)
            shader.reflection_code=std::make_shared<const std::vector<uint32_t>>(info.pCode, info.pCode+info.codeSize/4);
        if(m_draw_journal && info.codeSize==1412 && shader.contract.stage==VK_SHADER_STAGE_VERTEX_BIT &&
            shader.contract.access_complete && shader.contract.resources.empty()) {
            constexpr std::array<unsigned char,32> vertex_hash{0xf4,0xbf,0x6c,0x15,0x12,0xef,0x66,0x59,
                0xcf,0xd1,0x6b,0x46,0x56,0x58,0xa0,0x3a,0x80,0x1f,0x33,0x56,0xf8,0xa1,0x53,0x6e,
                0x9b,0x5c,0xfa,0x21,0x19,0x82,0xa2,0x07};
            if(quantic_program_fingerprint({info.pCode,info.codeSize/4})==vertex_hash)
                shader.reflection_code=std::make_shared<const std::vector<uint32_t>>(info.pCode, info.pCode+info.codeSize/4);
        }
        if(m_draw_journal && shader.contract.access_complete) {
            struct Pin {size_t bytes;std::string_view hex;};
            constexpr Pin pins[]{
                {1560,"d07cb8361aca25c24f91a2ec83dd7cecedbb794a037f8c4168781400440e6db7"},
                {1028,"3cec27367005f4a9edc6e4362d56a91f11d9b4635f9336cc4dd2cab7e62a61af"},
                {2032,"a39a614703dbb59d422db6b91773d4fd0446a189dc433bae29185eede6370593"},
                {6460,"e02eeed00cce76aea11dd2dcaab21516bbfe8f4b3b1199b65d66aef713fe9af0"},
                {6416,"09cb93a98e2a387ae31eb17ad2ecc90d56b6ab6ff2d914fefebe1052bff44e39"},
                {14816,"a73c36d98fea89910b44153556a4cc19954e35f282e60e5dce582a9f9e47abf7"}};
            for(uint32_t i{};i<std::size(pins);++i) if(info.codeSize==pins[i].bytes) {
                const auto digest=quantic_program_fingerprint({info.pCode,info.codeSize/4});
                constexpr std::string_view hex="0123456789abcdef";
                if(digest) {
                    bool match=true;
                    for(size_t j{};j<digest->size() && match;++j)
                        match=pins[i].hex[2*j]==hex[(*digest)[j]>>4] && pins[i].hex[2*j+1]==hex[(*digest)[j]&15];
                    if(match) shader.reflection_auxiliary_pin=i+1;
                }
                break;
            }
        }
    }
    m_shaders[h]=std::move(shader);
OBSERVED
void PrivateCameraResources::destroy_shader(VkShaderModule h) OBSERVE
    if(const auto found=m_shaders.find(h);found!=m_shaders.end() && found->second.packed_writer_code)
        m_packed_writer_bytes-=found->second.packed_writer_code->size()*sizeof(uint32_t);
    m_shaders.erase(h); // pipelines own compiled contracts, not module handles
OBSERVED
void PrivateCameraResources::pipeline(VkPipeline h,VkPipelineLayout layout,VkPipelineBindPoint point,
    std::span<const VkPipelineShaderStageCreateInfo> stages,bool supported) OBSERVE
    if(!h || m_pipelines.size()>=kObjects) {unsupported();return;}
    Pipeline p{next(),0,layout,point};
    const auto l=m_pipeline_layouts.find(layout);
    p.valid=supported && l!=m_pipeline_layouts.end() && !stages.empty() && stages.size()<=6;
    if(l!=m_pipeline_layouts.end()) p.layout_generation=l->second.generation;
    uint32_t mask{},tail_vertex{},tail_fragment{},tail_compute{};
    uint8_t walking_stages{};
    bool display_vertex{}, display_fragment{}, neutral_vertex{},neutral_fragment{},unspecialized=true;
    bool motion_vertex{}, ao_reduce_vertex{}, zone_vertex{}, external_writes_excluded=true;
    bool depth_alpha_vertex{};
    QuanticDepthAlphaSelector depth_alpha_fragment{};
    QuanticMotionShader motion_fragment{};
    for(const auto& stage:stages) {
        const auto s=m_shaders.find(stage.module);
        if(stage.pNext || stage.flags || !stage.pName || !stage.stage || (stage.stage & (stage.stage-1)) ||
            (mask & stage.stage) || s==m_shaders.end() || !s->second.contract.parsed || !s->second.contract.access_complete ||
            s->second.contract.entry!=stage.pName || s->second.contract.stage!=stage.stage) {p.valid=false;continue;}
        mask |= stage.stage;
        const auto stage_index=std::countr_zero(static_cast<uint32_t>(stage.stage));
        if(stage_index<p.shader_digest_prefixes.size()) p.shader_digest_prefixes[stage_index]=s->second.digest_prefix;
        const auto& c=s->second.contract;
        unspecialized &= stage.pSpecializationInfo==nullptr;
        external_writes_excluded &= c.external_writes_excluded;
        if((stage.stage==VK_SHADER_STAGE_VERTEX_BIT && s->second.walking_probe_stage==1) ||
           (stage.stage==VK_SHADER_STAGE_FRAGMENT_BIT && s->second.walking_probe_stage==2))
            walking_stages|=s->second.walking_probe_stage;
        if(stage.stage==VK_SHADER_STAGE_VERTEX_BIT) tail_vertex=s->second.reflection_auxiliary_pin;
        if(stage.stage==VK_SHADER_STAGE_FRAGMENT_BIT) tail_fragment=s->second.reflection_auxiliary_pin;
        if(stage.stage==VK_SHADER_STAGE_COMPUTE_BIT) tail_compute=s->second.reflection_auxiliary_pin;
        if(stage.stage==VK_SHADER_STAGE_VERTEX_BIT && s->second.reflection_code)
            p.reflection_vertex={stage.module,s->second.generation};
        p.indexed_matrix_reader |= stage.stage==VK_SHADER_STAGE_VERTEX_BIT && c.indexed_matrix_reader;
        p.indexed_position_table |= stage.stage==VK_SHADER_STAGE_VERTEX_BIT && c.indexed_position_table;
        p.indexed_tangent_table |= stage.stage==VK_SHADER_STAGE_VERTEX_BIT && c.indexed_tangent_table;
        depth_alpha_vertex |= stage.stage==VK_SHADER_STAGE_VERTEX_BIT && c.depth_alpha_vertex;
        if(stage.stage==VK_SHADER_STAGE_FRAGMENT_BIT) depth_alpha_fragment=c.depth_alpha_fragment;
        p.direct_pass_matrix_reader |= stage.stage==VK_SHADER_STAGE_VERTEX_BIT && c.direct_pass_matrix_reader;
        display_vertex |= stage.stage==VK_SHADER_STAGE_VERTEX_BIT && c.display_shader==QuanticDisplayShader::QuadVertex;
        display_fragment |= stage.stage==VK_SHADER_STAGE_FRAGMENT_BIT && c.display_shader==QuanticDisplayShader::CasFragment;
        neutral_vertex |= stage.stage==VK_SHADER_STAGE_VERTEX_BIT && c.neutral_shader==QuanticNeutralShader::TriangleVertex;
        neutral_fragment |= stage.stage==VK_SHADER_STAGE_FRAGMENT_BIT && c.neutral_shader==QuanticNeutralShader::UniformColorFragment;
        motion_vertex |= stage.stage==VK_SHADER_STAGE_VERTEX_BIT && c.motion_shader==QuanticMotionShader::ScreenTriangle;
        ao_reduce_vertex |= stage.stage==VK_SHADER_STAGE_VERTEX_BIT && c.motion_shader==QuanticMotionShader::AoReduceVertex;
        zone_vertex |= stage.stage==VK_SHADER_STAGE_VERTEX_BIT && c.scene_zone_vertex;
        if(stage.stage==VK_SHADER_STAGE_VERTEX_BIT && c.scene_zone_vertex) p.writer_vertex={stage.module,s->second.generation};
        if (stage.stage==VK_SHADER_STAGE_FRAGMENT_BIT) {
            motion_fragment=c.motion_shader;
            p.occlusion_color_outputs=c.occlusion_color_outputs;
            p.scene_zone_reflection=c.scene_zone_reflection && !stage.pSpecializationInfo;
            if(p.scene_zone_reflection) p.reflection_fragment={stage.module,s->second.generation};
            p.scene_zone_writer_slots=c.scene_zone_writer_slots;
            p.scene_zone_object_bytes=c.scene_zone_object_bytes;
            if(c.scene_zone_writer_slots) p.writer_fragment={stage.module,s->second.generation};
        }
        if (stages.size()==1 && !stage.pSpecializationInfo) {
            p.generated_replay_program=c.generated_replay_program;
            p.temporal_program=c.temporal_shader;
            p.scene_color_program=c.scene_color_shader;
            p.occlusion_writer=c.occlusion_writer;
            p.occlusion_preparation=c.occlusion_preparation;
            p.occlusion_downsample=c.occlusion_downsample;
            p.occlusion_tile_reduce=c.occlusion_tile_reduce;
            p.reflection_cluster_pass=c.reflection_cluster_pass;
            p.skinning_variant=s->second.skinning_variant;
        }
        p.cameras.insert(p.cameras.end(),c.bindings.begin(),c.bindings.end());
        for(const auto& r:c.resources) {
            p.resource_stages[{r.set,r.binding}] |= stage.stage;
            const auto old=std::find_if(p.resources.begin(),p.resources.end(),[&](const auto& v){return v.set==r.set && v.binding==r.binding;});
            if(old==p.resources.end()) p.resources.push_back(r);
            else {p.valid &= old->type==r.type;old->count=std::max(old->count,r.count);
                old->runtime_array |= r.runtime_array;old->read_only &= r.read_only;}
        }
    }
    p.valid &= point==VK_PIPELINE_BIND_POINT_COMPUTE ? mask==VK_SHADER_STAGE_COMPUTE_BIT :
        point==VK_PIPELINE_BIND_POINT_GRAPHICS && (mask & VK_SHADER_STAGE_VERTEX_BIT) && !(mask & ~VK_SHADER_STAGE_ALL_GRAPHICS);
    p.attachment_writes_only=p.valid && unspecialized && external_writes_excluded &&
        point==VK_PIPELINE_BIND_POINT_GRAPHICS && !(mask & ~(VK_SHADER_STAGE_VERTEX_BIT|VK_SHADER_STAGE_FRAGMENT_BIT));
    if(p.attachment_writes_only && stages.size()==2 && depth_alpha_vertex && depth_alpha_fragment) {
        const auto material=p.resource_stages.find({1,34});
        const auto texture=p.resource_stages.find({1,12});
        if(material!=p.resource_stages.end() && texture!=p.resource_stages.end() &&
            material->second==VK_SHADER_STAGE_FRAGMENT_BIT && texture->second==VK_SHADER_STAGE_FRAGMENT_BIT)
            p.depth_alpha=depth_alpha_fragment;
    }
    if(p.valid && unspecialized) {
        if(stages.size()==1 && tail_compute==6) p.reflection_auxiliary=ReflectionAuxiliary::Volumetric;
        if(stages.size()==2) {
            if(tail_vertex==1 && tail_fragment==2) p.reflection_auxiliary=ReflectionAuxiliary::ClearColor;
            if(tail_vertex==3 && tail_fragment==4) p.reflection_auxiliary=ReflectionAuxiliary::SubsurfaceHorizontal;
            if(tail_vertex==3 && tail_fragment==5) p.reflection_auxiliary=ReflectionAuxiliary::SubsurfaceComposite;
        }
    }
    p.walking_probe_pipeline=p.valid && unspecialized && stages.size()==2 && walking_stages==3;
    p.display_program=p.valid && unspecialized && stages.size()==2 && display_vertex && display_fragment;
    p.indexed_matrix_reader &= p.valid && unspecialized &&
        !(mask & ~(VK_SHADER_STAGE_VERTEX_BIT|VK_SHADER_STAGE_FRAGMENT_BIT));
    if(p.indexed_position_table) {
        const auto slot=p.resource_stages.find({1,39});
        const auto tangent=p.resource_stages.find({1,40});
        p.indexed_position_table=p.valid && unspecialized && !(mask & ~(VK_SHADER_STAGE_VERTEX_BIT|VK_SHADER_STAGE_FRAGMENT_BIT)) &&
            slot!=p.resource_stages.end() && slot->second==VK_SHADER_STAGE_VERTEX_BIT &&
            (!p.indexed_tangent_table || (tangent!=p.resource_stages.end() && tangent->second==VK_SHADER_STAGE_VERTEX_BIT));
    }
    p.direct_pass_matrix_reader &= p.valid && unspecialized &&
        !(mask & ~(VK_SHADER_STAGE_VERTEX_BIT|VK_SHADER_STAGE_FRAGMENT_BIT));
    if(p.direct_pass_matrix_reader && stock_cloth(p.shader_digest_prefixes[0])!=ClothStream::None &&
       stock_display_launch.load(std::memory_order_relaxed)==StockDisplayLaunch::Geometry)
        p.indexed_position_table=true;
    p.neutral_velocity_program=p.valid && unspecialized && stages.size()==2 && neutral_vertex && neutral_fragment;
    if(!p.valid || !unspecialized || mask!=(VK_SHADER_STAGE_VERTEX_BIT|VK_SHADER_STAGE_FRAGMENT_BIT))
        p.occlusion_color_outputs=0;
    if(!p.valid || !unspecialized || !zone_vertex || mask!=(VK_SHADER_STAGE_VERTEX_BIT|VK_SHADER_STAGE_FRAGMENT_BIT) ||
        std::any_of(p.resources.begin(),p.resources.end(),[](const auto& r) {
            return r.type==VK_DESCRIPTOR_TYPE_STORAGE_IMAGE && !r.read_only;
        }))
        p.scene_zone_writer_slots=0;
    if(p.valid && unspecialized && stages.size()==2 &&
        ((motion_fragment==QuanticMotionShader::AoReduceFragment ||
            motion_fragment==QuanticMotionShader::SsrDepthFragment) ? ao_reduce_vertex : motion_vertex)) p.motion_program=motion_fragment;
    if(m_pipelines.contains(h)) m_stock_raster_epoch.fetch_add(1,std::memory_order_release);
    auto& stored=m_pipelines[h];
    stored=std::move(p);
    if(m_stock_sample_filter && m_draw_journal && !m_retain_draw_submits && !m_viewport_trace &&
        !m_material_uploads && stored.attachment_writes_only && !stored.display_program)
        raster_hint(h,&stored);
OBSERVED
void PrivateCameraResources::destroy_pipeline(VkPipeline h) OBSERVE
    m_stock_raster_epoch.fetch_add(1,std::memory_order_release);
    m_pipelines.erase(h);
OBSERVED
bool PrivateCameraResources::current_writer_source(VkPipeline native,uint64_t generation,
    const VkGraphicsPipelineCreateInfo& original,VkShaderModule fragment,std::span<const uint32_t> source,uint32_t slot) const {
    const auto guard=lock();
    const auto p=m_pipelines.find(native);
    if(m_failed || !generation || slot>=32 || p==m_pipelines.end() || !p->second.valid ||
        p->second.generation!=generation || p->second.layout!=original.layout || p->second.graphics_pass!=original.renderPass ||
        !(p->second.scene_zone_writer_slots&(1u<<slot)) || p->second.writer_fragment.first!=fragment ||
        original.stageCount!=2 || !original.pStages) return false;
    VkShaderStageFlags stages{};
    for(const auto& stage:std::span(original.pStages,original.stageCount)) {
        const auto& pin=stage.stage==VK_SHADER_STAGE_VERTEX_BIT ? p->second.writer_vertex : p->second.writer_fragment;
        const auto s=m_shaders.find(stage.module);
        if(!stage.pName || std::string_view(stage.pName)!="main" || stage.pNext || stage.flags || stage.pSpecializationInfo ||
            (stage.stage!=VK_SHADER_STAGE_VERTEX_BIT && stage.stage!=VK_SHADER_STAGE_FRAGMENT_BIT) ||
            (stages&stage.stage) || stage.module!=pin.first || s==m_shaders.end() || pin.second!=s->second.generation) return false;
        stages|=stage.stage;
    }
    const auto& fingerprint=m_shaders.at(fragment).zone_fingerprint;
    return fingerprint && quantic_program_fingerprint(source)==fingerprint;
}
void PrivateCameraResources::graphics_raster(VkPipeline handle, const VkGraphicsPipelineCreateInfo& info) OBSERVE
    const auto p=m_pipelines.find(handle);
    if (p!=m_pipelines.end() && p->second.point==VK_PIPELINE_BIND_POINT_GRAPHICS) {
        if(m_draw_journal) p->second.replay_raster=PrivateCameraRasterState::Pipeline::describe(info);
        const auto pass=m_render_passes.find(info.renderPass);
        if(!info.pNext && !info.subpass && pass!=m_render_passes.end() && pass->second.valid) {
            p->second.graphics_pass=info.renderPass;p->second.graphics_pass_generation=pass->second.generation;
            if(m_stock_sample_filter && p->second.valid) {
                const auto& shader=p->second.shader_digest_prefixes;
                const auto native=single_display(stock_display_launch.load(std::memory_order_relaxed));
                const auto kind=stock_hud_kind(shader[0],shader[4],native);
                const auto clip=native && kind==StockHudKind::Marker ? stock_prompt_clip(info) : StockPromptClip::None;
                if(kind!=StockHudKind::None && stock_hud_pipeline(info,
                    stock_prompt_clip_matches(clip,shader[0],shader[4]))) {
                    p->second.stock_hud_kind=kind;
                    p->second.prompt_clip=clip;
                } else if(kind!=StockHudKind::None && info.pDepthStencilState && info.pColorBlendState) {
                    const auto& ds=*info.pDepthStencilState;
                    const auto& c=*info.pColorBlendState;
                    const auto* a=c.attachmentCount==1 ? c.pAttachments : nullptr;
                    p->second.stock_hud_flags=unsigned(ds.depthTestEnable!=0) | (unsigned(ds.depthWriteEnable!=0)<<1) |
                        (unsigned(ds.stencilTestEnable!=0)<<2) | (unsigned(a && a->blendEnable)<<3) |
                        (unsigned(a ? a->colorWriteMask : 0)<<4);
                    if(ds.stencilTestEnable)
                        p->second.stock_hud_flags|=(unsigned(ds.front.compareOp)<<8)|(unsigned(ds.front.passOp)<<12);
                }
            }
        }
        auto& reflection=p->second;
        if(m_draw_journal && reflection.valid && reflection.scene_zone_reflection && info.stageCount==2 && info.pStages &&
            info.layout==reflection.layout && reflection.graphics_pass_generation &&
            std::all_of(info.pStages,info.pStages+2,[&](const auto& stage){
                return stage.sType==VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO && !stage.pNext && !stage.flags &&
                    !stage.pSpecializationInfo && stage.pName && std::string_view(stage.pName)=="main" &&
                    (stage.stage==VK_SHADER_STAGE_VERTEX_BIT ? stage.module==reflection.reflection_vertex.first :
                        stage.stage==VK_SHADER_STAGE_FRAGMENT_BIT && stage.module==reflection.reflection_fragment.first);
            }) && info.pStages[0].stage!=info.pStages[1].stage) {
            const auto vertex=m_shaders.find(reflection.reflection_vertex.first);
            const auto fragment=m_shaders.find(reflection.reflection_fragment.first);
            if(vertex!=m_shaders.end() && vertex->second.generation==reflection.reflection_vertex.second &&
                vertex->second.reflection_code && fragment!=m_shaders.end() &&
                fragment->second.generation==reflection.reflection_fragment.second && fragment->second.reflection_code) {
                const auto recipe=PrivateReflectionPipelineRecipe::capture(info);
                auto declaration=plain_graphics_pass(info.renderPass,reflection.graphics_pass_generation);
                if(recipe && declaration)
                    reflection.reflection_recipe=std::make_shared<const ReflectionPipeline>(ReflectionPipeline{
                        *recipe,vertex->second.reflection_code,fragment->second.reflection_code,std::move(*declaration)});
            }
        }
        const bool motion=p->second.motion_program!=QuanticMotionShader::Unknown;
        p->second.display_raster=PrivateDisplayRasterPipeline::from(info,(p->second.neutral_velocity_program ||
            motion) ? VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN,
            p->second.motion_program==QuanticMotionShader::RawDepthCopy,
            p->second.motion_program==QuanticMotionShader::AoReduceFragment ||
            p->second.motion_program==QuanticMotionShader::SsrDepthFragment);
        if(motion) {
            const auto* v=info.pVertexInputState;
            if(!v || v->sType!=VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO || v->pNext || v->flags ||
                v->vertexBindingDescriptionCount!=1 || !v->pVertexBindingDescriptions ||
                v->vertexAttributeDescriptionCount!=2 || !v->pVertexAttributeDescriptions ||
                v->pVertexBindingDescriptions[0].binding || v->pVertexBindingDescriptions[0].stride!=24 ||
                v->pVertexBindingDescriptions[0].inputRate!=VK_VERTEX_INPUT_RATE_VERTEX) p->second.display_raster.valid=false;
            else {
                uint32_t mask{};
                for(const auto& a:std::span(v->pVertexAttributeDescriptions,2)) {
                    if(!a.binding && !a.location && !a.offset && a.format==VK_FORMAT_R32G32B32A32_SFLOAT) mask|=1;
                    if(!a.binding && a.location==8 && a.offset==16 && a.format==VK_FORMAT_R32G32_SFLOAT) mask|=2;
                }
                p->second.display_raster.valid &= mask==3;
            }
        }
        p->second.attachment_color=private_attachment_color(info);
        p->second.occlusion_color_outputs=private_ao_color_locations(info,p->second.occlusion_color_outputs);
        if(p->second.scene_zone_writer_slots) {
            // Do not certify blending, logic ops, or extension/dynamic color state.
            const auto* color=info.pColorBlendState;
            const auto* dyn=info.pDynamicState;
            const bool static_writes=!dyn || (!dyn->pNext && !dyn->flags &&
                (!dyn->dynamicStateCount || dyn->pDynamicStates) &&
                std::all_of(std::span(dyn->pDynamicStates,dyn->dynamicStateCount).begin(),
                    std::span(dyn->pDynamicStates,dyn->dynamicStateCount).end(),[](auto state) {
                    return state>=VK_DYNAMIC_STATE_VIEWPORT && state<=VK_DYNAMIC_STATE_STENCIL_REFERENCE;
                }));
            uint32_t slots{};
            if(!info.pNext && static_writes && color && !color->pNext && !color->flags && !color->logicOpEnable &&
                color->pAttachments && color->attachmentCount<=32)
                for(uint32_t i{};i<color->attachmentCount;++i) {
                    const auto& a=color->pAttachments[i];
                    if(!a.blendEnable && (a.colorWriteMask&VK_COLOR_COMPONENT_R_BIT)) slots|=1u<<i;
                }
            p->second.scene_zone_writer_slots &= slots;
        }
        p->second.display_vertices=PrivateDisplayVertexLayout::from(info.pVertexInputState);
    }
OBSERVED
void PrivateCameraResources::bind_vertices(VkCommandBuffer cb, uint32_t first,
    std::span<const VkBuffer> buffers, std::span<const VkDeviceSize> offsets) OBSERVE
    const auto c=m_commands.find(cb); if (c==m_commands.end() || !c->second.recording) return;
    if(c->second.stock_binds) apply_stock_binds(c->second);
    auto& bindings=c->second.vertices;
    if (buffers.empty() || buffers.size()!=offsets.size() || first>=32 || buffers.size()>32-first) {
        bindings.clear(); return;
    }
    for (size_t n{}; n<buffers.size(); ++n) {
        const auto b=m_buffers.find(buffers[n]); const auto index=first+static_cast<uint32_t>(n);
        if (b==m_buffers.end() || !b->second.valid || offsets[n]>=b->second.size ||
            !(b->second.usage & VK_BUFFER_USAGE_VERTEX_BUFFER_BIT)) bindings.erase(index);
        else bindings[index]={buffers[n],b->second.generation,offsets[n]};
    }
OBSERVED
void PrivateCameraResources::invalidate_vertex_bindings(VkCommandBuffer cb) OBSERVE
    if(const auto c=m_commands.find(cb);c!=m_commands.end()) {
        if(c->second.stock_binds) c->second.stock_binds->vertex_mask=0;
        c->second.vertices.clear();
    }
OBSERVED
void PrivateCameraResources::set_viewports(VkCommandBuffer cb, uint32_t first, std::span<const VkViewport> values) {
    if(auto* slot=bind_slot(cb);cb && slot && !first && values.size()==1 &&
        slot->owner.load(std::memory_order_acquire)==cb) {
        slot->raster[slot->pipeline!=VK_NULL_HANDLE].viewport=values[0];
        return;
    }
    OBSERVE
    const auto c=m_commands.find(cb); if (c==m_commands.end() || !c->second.recording) return;
    apply_stock_pipeline(c->second);
    if(c->second.hud.active) {
        auto& viewport=c->second.hud.raster.viewport;
        if(!first && values.size()==1) viewport=values.front();
        else viewport.reset();
    }
    if (!values.empty()) c->second.display_raster.viewport_after_bind=true;
    if (!first && !values.empty()) {
        c->second.display_raster.viewport=values.front();
    }
    if(m_draw_journal) {
        auto& viewport=c->second.replay_raster.viewports;
        if(first>=viewport.size() || values.empty() || values.size()>viewport.size()-first) viewport={};
        else for(size_t n{};n<values.size();++n) viewport[first+n]=values[n];
    }
    OBSERVED
}
void PrivateCameraResources::set_scissors(VkCommandBuffer cb, uint32_t first, std::span<const VkRect2D> values) {
    if(auto* slot=bind_slot(cb);cb && slot && !first && values.size()==1 &&
        slot->owner.load(std::memory_order_acquire)==cb) {
        slot->raster[slot->pipeline!=VK_NULL_HANDLE].scissor=values[0];
        return;
    }
    OBSERVE
    const auto c=m_commands.find(cb); if (c==m_commands.end() || !c->second.recording) return;
    apply_stock_pipeline(c->second);
    if(c->second.hud.active) {
        auto& scissor=c->second.hud.raster.scissor;
        if(!first && values.size()==1) scissor=values.front();
        else scissor.reset();
    }
    if (!values.empty()) c->second.display_raster.scissor_after_bind=true;
    if (!first && !values.empty()) {
        c->second.display_raster.scissor=values.front();
    }
    if(m_draw_journal) {
        auto& scissor=c->second.replay_raster.scissors;
        if(first>=scissor.size() || values.empty() || values.size()>scissor.size()-first) scissor={};
        else for(size_t n{};n<values.size();++n) scissor[first+n]=values[n];
    }
    OBSERVED
}
void PrivateCameraResources::bind_index(VkCommandBuffer cb,VkBuffer buffer,VkDeviceSize offset,VkIndexType type) OBSERVE
    const auto c=m_commands.find(cb);
    if(!m_draw_journal || c==m_commands.end() || !c->second.recording) return;
    c->second.index.reset();
    const auto b=m_buffers.find(buffer);
    const unsigned element=type==VK_INDEX_TYPE_UINT16 ? 2 : type==VK_INDEX_TYPE_UINT32 ? 4 :
        type==VK_INDEX_TYPE_UINT8_EXT ? 1 : 0;
    if(!element || b==m_buffers.end() || !(b->second.usage&VK_BUFFER_USAGE_INDEX_BUFFER_BIT)) return;
    if(const auto slice=buffer_slice(buffer,offset,VK_WHOLE_SIZE);
        slice && slice->size>=element && slice->memory_offset%element==0)
        c->second.index=DrawBindings::Index{*slice,type};
OBSERVED
void PrivateCameraResources::set_line_width(VkCommandBuffer cb,float value) OBSERVE
    if(const auto c=m_commands.find(cb);m_draw_journal && c!=m_commands.end() && c->second.recording)
        c->second.replay_raster.values.line_width=value;
OBSERVED
void PrivateCameraResources::set_depth_bias(VkCommandBuffer cb,float constant,float clamp,float slope) OBSERVE
    if(const auto c=m_commands.find(cb);m_draw_journal && c!=m_commands.end() && c->second.recording)
        c->second.replay_raster.values.depth_bias=std::array{constant,clamp,slope};
OBSERVED
void PrivateCameraResources::set_blend_constants(VkCommandBuffer cb,const float* values) OBSERVE
    if(const auto c=m_commands.find(cb);m_draw_journal && c!=m_commands.end() && c->second.recording) {
        auto& blend=c->second.replay_raster.values.blend_constants;
        if(values) blend=std::array{values[0],values[1],values[2],values[3]};else blend.reset();
    }
OBSERVED
void PrivateCameraResources::set_depth_bounds(VkCommandBuffer cb,float minimum,float maximum) OBSERVE
    if(const auto c=m_commands.find(cb);m_draw_journal && c!=m_commands.end() && c->second.recording)
        c->second.replay_raster.values.depth_bounds=std::array{minimum,maximum};
OBSERVED
void PrivateCameraResources::set_stencil(VkCommandBuffer cb,VkDynamicState state,VkStencilFaceFlags faces,uint32_t value) OBSERVE
    if(const auto c=m_commands.find(cb);m_draw_journal && c!=m_commands.end() && c->second.recording)
        c->second.replay_raster.stencil(state,faces,value);
OBSERVED
void PrivateCameraResources::invalidate_draw_state(VkCommandBuffer cb,VkDynamicState state) OBSERVE
    if(const auto c=m_commands.find(cb);m_draw_journal && c!=m_commands.end() && c->second.recording) {
        if(c->second.hud.active) c->second.hud.active=false;
        if(state==VK_DYNAMIC_STATE_MAX_ENUM) c->second.index.reset();
        else if(uint32_t(state)<PrivateCameraRasterState::state_count) {
            PrivateCameraRasterState::Pipeline overwrite;overwrite.valid=true;
            overwrite.dynamic.set();overwrite.dynamic.reset(size_t(state));
            c->second.replay_raster.bound(overwrite);
        }
    }
OBSERVED
void PrivateCameraResources::bind_pipeline(VkCommandBuffer command,VkPipelineBindPoint point,VkPipeline pipeline) OBSERVE
    const auto c=m_commands.find(command);if(c==m_commands.end() || !c->second.recording) return;
    if(point==VK_PIPELINE_BIND_POINT_GRAPHICS) apply_stock_pipeline(c->second);
    if(point==VK_PIPELINE_BIND_POINT_COMPUTE) apply_stock_compute(c->second);
    bind_pipeline_locked(c->second,point,pipeline,UINT64_MAX);
OBSERVED
void PrivateCameraResources::stock_compute_pipeline(VkCommandBuffer cb,VkPipeline pipeline) {
    auto* slot=bind_slot(cb);
    if(!cb || !pipeline || !slot || slot->owner.load(std::memory_order_acquire)!=cb || !slot->narrow)
        return bind_pipeline(cb,VK_PIPELINE_BIND_POINT_COMPUTE,pipeline);
    // No dynamic graphics raster state depends on a compute pipeline.
    slot->compute=pipeline;
    slot->compute_ceiling=m_generation.load(std::memory_order_acquire);
}
void PrivateCameraResources::apply_stock_compute(Command& command) {
    auto* slot=command.stock_binds;
    if(!slot) return;
    constexpr auto point=VK_PIPELINE_BIND_POINT_COMPUTE;
    if(slot->compute)
        bind_pipeline_locked(command,point,std::exchange(slot->compute,VK_NULL_HANDLE),slot->compute_ceiling);
    for(const auto& b:std::span(slot->compute_descriptors).first(slot->compute_count))
        bind_locked(command,point,b.layout,b.first,std::span(b.sets).first(b.count),
            std::span(b.offsets).first(b.dynamic_count),b.ceiling);
    slot->compute_count=0;
}
void PrivateCameraResources::stock_graphics_pipeline(VkCommandBuffer cb,VkPipeline pipeline) {
    auto* slot=bind_slot(cb);
    if(!cb || !pipeline || !slot || slot->owner.load(std::memory_order_acquire)!=cb)
        return bind_pipeline(cb,VK_PIPELINE_BIND_POINT_GRAPHICS,pipeline);
    // Consecutive offscreen draws often change pipelines without needing a
    // descriptor read. Queue each intervening raster transition in order.
    if(slot->pipeline) {
        if(!slot->narrow || slot->prior_count==slot->prior.size())
            return bind_pipeline(cb,VK_PIPELINE_BIND_POINT_GRAPHICS,pipeline);
        slot->prior[slot->prior_count++]={slot->pipeline,slot->pipeline_ceiling,slot->raster[1]};
        slot->raster[1]={};
    }
    slot->pipeline=pipeline;
    slot->pipeline_ceiling=m_generation.load(std::memory_order_acquire);
}
void PrivateCameraResources::apply_stock_pipeline(Command& command) {
    auto* slot=command.stock_binds;
    if(!slot) return;
    const auto apply=[&](StockBinds::Raster& r) {
        if(command.hud.active) {
            if(r.viewport) command.hud.raster.viewport=r.viewport;
            if(r.scissor) command.hud.raster.scissor=r.scissor;
        }
        if(r.viewport) {
            command.display_raster.viewport_after_bind=true;
            command.display_raster.viewport=*r.viewport;
            r.viewport.reset();
        }
        if(r.scissor) {
            command.display_raster.scissor_after_bind=true;
            command.display_raster.scissor=*r.scissor;
            r.scissor.reset();
        }
    };
    apply(slot->raster[0]);
    for(auto& step:std::span(slot->prior).first(slot->prior_count)) {
        bind_pipeline_locked(command,VK_PIPELINE_BIND_POINT_GRAPHICS,step.pipeline,step.ceiling);
        apply(step.after);
    }
    slot->prior_count=0;
    if(slot->pipeline) {
        bind_pipeline_locked(command,VK_PIPELINE_BIND_POINT_GRAPHICS,
            std::exchange(slot->pipeline,VK_NULL_HANDLE),slot->pipeline_ceiling);
        apply(slot->raster[1]);
    }
}
void PrivateCameraResources::bind_pipeline_locked(Command& command,VkPipelineBindPoint point,VkPipeline pipeline,
    uint64_t ceiling) {
    const auto p=m_pipelines.find(pipeline);
    const auto* current=p==m_pipelines.end() || p->second.generation>ceiling ? nullptr : &p->second;
    command.pipelines[point]={pipeline,current ? current->generation : 0};
    if (point==VK_PIPELINE_BIND_POINT_GRAPHICS) {
        if(auto* slot=command.stock_binds) {
            slot->resolved=pipeline;
            slot->resolved_generation=current ? current->generation : 0;
        }
        command.display_raster.bound(current ? &current->display_raster : nullptr);
        if(command.hud.active && (!current || !current->replay_raster.valid ||
            !current->replay_raster.dynamic[VK_DYNAMIC_STATE_VIEWPORT] ||
            !current->replay_raster.dynamic[VK_DYNAMIC_STATE_SCISSOR]))
            command.hud.raster={};
        if(m_draw_journal && (!m_stock_sample_filter || m_viewport_trace))
            command.replay_raster.bound(current ? current->replay_raster : PrivateCameraRasterState::Pipeline{});
    }
}
const PrivateCameraResources::Pipeline* PrivateCameraResources::bound_pipeline(VkCommandBuffer command,VkPipelineBindPoint point) const {
    const auto c=m_commands.find(command);
    return c==m_commands.end() ? nullptr : bound_pipeline(c->second,point);
}
const PrivateCameraResources::Pipeline* PrivateCameraResources::bound_pipeline(const Command& command,VkPipelineBindPoint point) const {
    if(!command.recording) return nullptr;
    // A pre-dispatch query must not see the previous dispatch's bindings.
    if(point==VK_PIPELINE_BIND_POINT_COMPUTE && command.compute_pending()) return nullptr;
    const auto bound=command.pipelines.find(point);if(bound==command.pipelines.end()) return nullptr;
    const auto p=m_pipelines.find(bound->second.first);
    if(p==m_pipelines.end() || !p->second.valid || p->second.generation!=bound->second.second || p->second.point!=point) return nullptr;
    const auto l=m_pipeline_layouts.find(p->second.layout);
    return l!=m_pipeline_layouts.end() && l->second.generation==p->second.layout_generation ? &p->second : nullptr;
}

void PrivateCameraResources::layout(VkDescriptorSetLayout h, const VkDescriptorSetLayoutCreateInfo& info) OBSERVE
    if (!h || m_layouts.size() >= kObjects) { unsupported(); return; }
    Layout l; l.generation = next(); l.flags=info.flags;
    if(m_draw_journal) l.diagnostic_declaration=describe_candidate_layout(info);
    l.valid = !(info.flags & ~VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT) &&
        info.bindingCount <= 128 && (!info.bindingCount || info.pBindings);
    if(info.pNext) {
        const auto* f=static_cast<const VkDescriptorSetLayoutBindingFlagsCreateInfo*>(info.pNext);
        l.valid &= f->sType==VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO && !f->pNext &&
            (!f->bindingCount || (f->bindingCount==info.bindingCount && f->pBindingFlags));
        if(l.valid) for(uint32_t i=0;i<f->bindingCount;++i) {
            const auto flags=f->pBindingFlags[i];
            l.valid &= !(flags & ~VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT) &&
                (!flags || ((info.flags & VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT) && !dynamic(info.pBindings[i].descriptorType)));
            l.binding_flags.emplace(info.pBindings[i].binding,flags);l.cloneable &= !flags;
        }
    }
    if (l.valid) {
        if (info.bindingCount) l.bindings.assign(info.pBindings, info.pBindings + info.bindingCount);
        std::sort(l.bindings.begin(), l.bindings.end(), [](const auto& a, const auto& b) { return a.binding < b.binding; });
        size_t count{};
        for (size_t i = 0; i < l.bindings.size(); ++i) {
            auto& b = l.bindings[i]; count += b.descriptorCount;
            l.valid &= count <= 65536 && !b.pImmutableSamplers &&
                b.descriptorType >= VK_DESCRIPTOR_TYPE_SAMPLER && b.descriptorType <= VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT &&
                (!i || b.binding != l.bindings[i - 1].binding);
            b.pImmutableSamplers = nullptr; // unsupported layouts never keep an application pointer
        }
        if(l.valid && !l.cloneable && std::ranges::any_of(l.bindings,[](const auto& b){return dynamic(b.descriptorType);})) {
            // These archive-backed native layouts mix UAB and dynamic bindings.
            // Observe the game's successful objects without recreating them.
            constexpr uint32_t slots[]{2,3,4,5,6,7,8,9,24,25,52,53,54};
            constexpr uint32_t counts[]{8000,200,128,1,1,1,1,1,1,1,1,1,1};
            l.reflection_metadata=l.bindings.size()==std::size(slots);
            for(size_t n{};l.reflection_metadata && n<std::size(slots);++n) {
                const auto& b=l.bindings[n];
                const auto type=n<8 ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER :
                    n<10 ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER : VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
                l.reflection_metadata=b.binding==slots[n] && b.descriptorCount==counts[n] && b.descriptorType==type &&
                    l.binding_flags.at(b.binding)==(n<10 ? VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT : 0);
            }
            constexpr uint32_t cluster_slots[]{24,25,26,27,28,29,44,45};
            constexpr uint32_t cluster_counts[]{1,1000,40,16,400,1,1,1};
            l.cluster_metadata=l.bindings.size()==std::size(cluster_slots);
            for(size_t n{};l.cluster_metadata && n<std::size(cluster_slots);++n) {
                const auto& b=l.bindings[n];
                const bool dynamic_slot=n==0 || n==5;
                const auto type=dynamic_slot ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
                l.cluster_metadata=b.binding==cluster_slots[n] && b.descriptorCount==cluster_counts[n] &&
                    b.descriptorType==type && b.stageFlags==VK_SHADER_STAGE_ALL &&
                    l.binding_flags.at(b.binding)==(dynamic_slot ? 0 : VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT);
            }
            // Set 1 at captured draw 61549. Preserve this stock table's
            // bindings without creating or cloning its mixed UAB layout.
            constexpr uint32_t world_slots[]{12,13,14,17,18,19,24,25,26,33,34,35,39,40,54,58,59,60,61};
            constexpr uint32_t world_counts[]{8000,200,128,64,2,32,1,500,300,3000,5000,4000,2000,1500,1,1,1,1,1};
            const auto matches_world=[&](std::span<const uint32_t> slots,std::span<const uint32_t> counts,size_t mutable_count) {
                if(l.bindings.size()!=slots.size()) return false;
                for(size_t n{};n<slots.size();++n) {
                    const auto& b=l.bindings[n];
                    const auto type=n<6 ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER :
                        n<mutable_count ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER : VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
                    if(b.binding!=slots[n] || b.descriptorCount!=counts[n] || b.descriptorType!=type ||
                        b.stageFlags!=VK_SHADER_STAGE_ALL ||
                        l.binding_flags.at(b.binding)!=(n<mutable_count ? VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT : 0)) return false;
                }
                return true;
            };
            l.world_metadata=matches_world(world_slots,world_counts,14);
            // GFXReconstruct event 45020, layout 124716. It omits the
            // vertex/index tables. Never use it for indexed-position replay.
            constexpr uint32_t compact_slots[]{12,13,14,17,18,19,24,25,26,33,34,35,54,58,59,60,61};
            constexpr uint32_t compact_counts[]{8000,200,128,64,2,32,1,500,300,3000,5000,4000,1,1,1,1,1};
            l.compact_world_metadata=matches_world(compact_slots,compact_counts,12);
            l.valid=l.observation_only();
        }
        // GFXReconstruct layouts 3294/3298 and their optional sampler variants
        // are the five core slots of a separate depth geometry table, not the
        // compact reflection layout above (which has no B39/B40 at all).
        if(l.valid && l.flags==VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT &&
            l.bindings.size()>=5 && l.bindings.size()<=7) {
            unsigned core{}, optional{};
            l.depth_geometry_metadata=std::ranges::all_of(l.bindings,[&](const auto& b) {
                uint32_t count{}; unsigned bit{};
                switch(b.binding) {
                case 12: count=8000;bit=1;break;
                case 24: count=1;bit=2;break;
                case 34: count=5000;bit=4;break;
                case 39: count=2000;bit=8;break;
                case 40: count=1500;bit=16;break;
                case 14: count=128;optional|=1;break;
                case 17: count=64;optional|=2;break;
                case 18: count=2;optional|=4;break;
                default: return false;
                }
                core|=bit;
                const auto f=l.binding_flags.find(b.binding);
                return b.descriptorCount==count && b.stageFlags==VK_SHADER_STAGE_ALL &&
                    b.descriptorType==(b.binding<24 ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER) &&
                    f!=l.binding_flags.end() && f->second==VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT;
            }) && core==31 && (optional==0 || optional==2 || optional==4 || optional==3);
        }
    }
    for(const auto& binding:l.bindings) {
        if(dynamic(binding.descriptorType)) l.dynamic_offsets+=binding.descriptorCount;
        // Immutable per layout generation. Both draw and submit validate the
        // selected table shape; never cache the selected descriptor or index.
        if(!l.valid || binding.descriptorType!=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER ||
           !(binding.stageFlags&VK_SHADER_STAGE_VERTEX_BIT)) continue;
        const auto f=l.binding_flags.find(binding.binding);
        if(f==l.binding_flags.end() || f->second!=VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT) continue;
        if(binding.binding==39 && binding.descriptorCount==2000) l.position_mask|=1;
        if(binding.binding==40 && binding.descriptorCount==1500) l.position_mask|=2;
        if(binding.binding==34 && binding.descriptorCount==5000) l.position_mask|=4;
    }
    if(l.valid && m_stock_sample_filter) {
        size_t dynamic_base{};
        for(size_t i{};i<l.bindings.size() && i<UINT8_MAX;++i) {
            const auto key=l.bindings[i].binding;
            const auto base=dynamic_base;
            if(dynamic(l.bindings[i].descriptorType)) dynamic_base+=l.bindings[i].descriptorCount;
            if(key>=l.fast_index.size()) continue;
            l.fast_index[key]=static_cast<uint8_t>(i+1);
            // A valid recorded bind cannot contain more than 4096 offsets.
            l.fast_dynamic_base[key]=static_cast<uint16_t>(std::min<size_t>(base,UINT16_MAX));
            const auto flags=l.binding_flags.find(key);
            if(flags!=l.binding_flags.end() && flags->second==VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT)
                l.fast_uab|=uint64_t{1}<<key;
        }
        // The capture also has an unused B9. Do not mirror material tables
        // merely because they share a binding number with a TAA sampler.
        const auto single=[&](unsigned binding,VkDescriptorType type) {
            const auto ix=l.fast_index[binding];
            if(!ix || (l.fast_uab & (uint64_t{1}<<binding))) return false;
            const auto& b=l.bindings[ix-1];
            return b.descriptorCount==1 && b.descriptorType==type && (b.stageFlags&VK_SHADER_STAGE_COMPUTE_BIT);
        };
        l.stock_taa=l.bindings.size()<=16 && (single(52,VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC) ||
            single(52,VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER));
        for(unsigned n=0;l.stock_taa && n<8;++n) l.stock_taa=single(n,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER);
        for(unsigned n=16;l.stock_taa && n<20;++n) l.stock_taa=single(n,VK_DESCRIPTOR_TYPE_STORAGE_IMAGE);
        l.stock_focus=!l.stock_taa && l.bindings.size()<=10 &&
            single(52,VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC) && single(16,VK_DESCRIPTOR_TYPE_STORAGE_IMAGE);
        for(unsigned n=0;l.stock_focus && n<6;++n) l.stock_focus=single(n,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER);
        // Both Scaleform subtitle variants sample B2 on compact layouts.
        if(stock_synced_sequential && (l.bindings.size()==3 || l.bindings.size()==4) && l.fast_index[2]) {
            const auto& b=l.bindings[l.fast_index[2]-1];
            const auto flags=l.binding_flags.find(2);
            l.stock_strip=b.descriptorCount==1 && b.descriptorType==VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER &&
                (b.stageFlags&VK_SHADER_STAGE_FRAGMENT_BIT) && (flags==l.binding_flags.end() || !flags->second);
        }
    }
    if(m_layouts.contains(h)) ++m_descriptor_lifetime_epoch;
    m_layouts[h] = std::move(l);
OBSERVED
void PrivateCameraResources::destroy_layout(VkDescriptorSetLayout h) OBSERVE
    ++m_descriptor_lifetime_epoch;
    for (const auto& [set, source] : m_sets) if (source.layout==h) invalidate_descriptor_updates(set);
    m_layouts.erase(h);
OBSERVED
void PrivateCameraResources::pipeline_layout(VkPipelineLayout h, const VkPipelineLayoutCreateInfo& info) OBSERVE
    if (!h || m_pipeline_layouts.size() >= kObjects) { unsupported(); return; }
    PipelineLayout p; p.generation = next();
    if (!info.pNext && !info.flags && info.setLayoutCount <= 32 && (!info.setLayoutCount || info.pSetLayouts)) {
        p.plain_draw=!info.pushConstantRangeCount;
        for (uint32_t i = 0; i < info.setLayoutCount; ++i) {
            const auto l = m_layouts.find(info.pSetLayouts[i]);
            p.sets.emplace_back(info.pSetLayouts[i], l == m_layouts.end() || !l->second.valid ? 0 : l->second.generation);
        }
    }
    if(m_pipeline_layouts.contains(h)) m_stock_raster_epoch.fetch_add(1,std::memory_order_release);
    m_pipeline_layouts[h] = std::move(p);
OBSERVED
void PrivateCameraResources::destroy_pipeline_layout(VkPipelineLayout h) OBSERVE
    m_stock_raster_epoch.fetch_add(1,std::memory_order_release);
    m_pipeline_layouts.erase(h);
OBSERVED
void PrivateCameraResources::pool(VkDescriptorPool h, const VkDescriptorPoolCreateInfo& info) OBSERVE
    if (!h || m_pools.size() >= kObjects) { unsupported(); return; }
    reset_pool(h, true);
    m_pools[h] = {next(), info.flags, !info.pNext && !(info.flags & ~(VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT |
        VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT))};
OBSERVED
void PrivateCameraResources::reset_pool(VkDescriptorPool h, bool destroyed) OBSERVE
    if(!m_rejected_candidate_sets.empty())
        std::erase_if(m_rejected_candidate_sets,[&](const auto& allocation){return allocation.second.pool==h;});
    // Reset belongs to one thread's pool. Do not scan unrelated workers'
    // material tables under the recording lock on every pool reset.
    const auto p=m_pools.find(h);
    if(p==m_pools.end()) return;
    for(auto handle:p->second.members) {
        const auto it=m_sets.find(handle);
        if(it==m_sets.end() || it->second.pool!=h) {unsupported();return;}
        invalidate_descriptor_updates(handle);
        clear_elements(it->second);
        m_sets.erase(it);
    }
    if(destroyed) m_pools.erase(p);
    else {p->second.members.clear();p->second.generation=next();}
OBSERVED
const PrivateCameraResources::Layout* PrivateCameraResources::set_layout(const Set& s) const {
    const auto p = m_pools.find(s.pool);
    const auto l = m_layouts.find(s.layout);
    if (p == m_pools.end() || !p->second.valid || p->second.generation != s.pool_generation ||
        l == m_layouts.end() || !l->second.valid || l->second.generation != s.layout_generation) return nullptr;
    return &l->second;
}
void PrivateCameraResources::allocated(const VkDescriptorSetAllocateInfo& info, std::span<const VkDescriptorSet> sets) OBSERVE
    if (info.descriptorSetCount != sets.size() || sets.size() > kObjects - m_sets.size() || !info.pSetLayouts) {
        unsupported(); return;
    }
    const auto p = m_pools.find(info.descriptorPool);
    for (size_t i = 0; i < sets.size(); ++i) {
        erase_set(sets[i]);
        const auto l = m_layouts.find(info.pSetLayouts[i]);
        const auto why=info.pNext ? "allocation-chain" : p==m_pools.end() ? "pool-unseen" :
            !p->second.valid ? "pool-unsupported" : l==m_layouts.end() ? "layout-unseen" :
            !l->second.valid ? "layout-unsupported" : nullptr;
        if(why) {
            if(l!=m_layouts.end() && !l->second.diagnostic_declaration.empty() && m_rejected_candidate_sets.size()<128)
                m_rejected_candidate_sets.emplace(sets[i],RejectedCandidateSet{info.descriptorPool,info.pSetLayouts[i],
                    l->second.generation,p==m_pools.end() ? 0u : p->second.flags,p!=m_pools.end(),
                    p!=m_pools.end() && p->second.valid,diagnostic_chain(info.pNext),why});
            continue;
        }
        if(m_skinning_only && !l->second.cluster_metadata) continue;
        Set s; s.generation = next(); s.pool_generation = p->second.generation;
        s.allocation_generation=s.binding_generation=s.generation;
        s.layout_generation = l->second.generation; s.pool = info.descriptorPool; s.layout = info.pSetLayouts[i];
        m_sets.emplace(sets[i], std::move(s));
        p->second.members.insert(sets[i]);
        if(m_skinning_only) m_skinning_sets.add(reinterpret_cast<uintptr_t>(sets[i]));
        if(l->second.stock_taa || l->second.stock_focus || l->second.stock_strip)
            m_stock_post_sets->add(reinterpret_cast<uintptr_t>(sets[i]));
    }
OBSERVED
void PrivateCameraResources::freed(std::span<const VkDescriptorSet> sets) OBSERVE
    for (auto s : sets) erase_set(s);
OBSERVED
void PrivateCameraResources::clear_elements(Set& set) {
    ++m_descriptor_lifetime_epoch;
    m_element_count -= set.elements.size();
    m_descriptor_pages -= set.elements.page_count();
    m_descriptor_sparse_pages -= set.elements.sparse_pages();
    m_descriptor_table_pages -= set.elements.table_pages();
    set.elements.clear();
    set.storage_buffer_bindings.clear();
    for(auto& table:set.tables) table.epoch=0;
}
void PrivateCameraResources::erase_set(VkDescriptorSet set) {
    if(!m_rejected_candidate_sets.empty()) m_rejected_candidate_sets.erase(set);
    invalidate_descriptor_updates(set);
    if(const auto it=m_sets.find(set);it!=m_sets.end()) {
        if(const auto pool=m_pools.find(it->second.pool);pool!=m_pools.end()) pool->second.members.erase(set);
        clear_elements(it->second);
        m_sets.erase(it);
    }
}
size_t PrivateCameraResources::DescriptorElements::size() const {
    size_t n=entries.size();
    for(const auto& r:ranges) n+=r.written;
    return n;
}
size_t PrivateCameraResources::DescriptorElements::page_count() const {
    size_t n=entries.page_count();
    for(const auto& r:ranges) n+=r.occupied;
    return n;
}
size_t PrivateCameraResources::DescriptorElements::table_pages() const {
    size_t n{};
    for(const auto& r:ranges) n+=r.masks.size();
    return n;
}
bool PrivateCameraResources::DescriptorElements::defer(const PrivateCameraResources& resources,
    const VkWriteDescriptorSet& w,uint64_t generation,size_t& tables) {
    const auto first=w.dstArrayElement, count=w.descriptorCount;
    auto it=std::lower_bound(ranges.begin(),ranges.end(),w.dstBinding,
        [](const Range& r,uint32_t binding){return r.binding<binding;});
    const bool fresh=it==ranges.end() || it->binding!=w.dstBinding;
    if(fresh && entries.has_binding(w.dstBinding)) return false;
    const auto epoch=resources.m_buffer_binding_epoch.load(std::memory_order_relaxed);
    const bool same_span=!fresh && it->last_first==first && it->last_count==count;
    if(same_span && epoch && it->last_epoch==epoch &&
        !std::memcmp(it->values.data()+first,w.pBufferInfo,count*sizeof(VkDescriptorBufferInfo))) {
        flat_recorder::count(flat_recorder::Phase::DescriptorCached,count);
        return true;
    }
    constexpr auto width=Pages::width;
    const auto end=first+count;
    const uint32_t begin_page=first/width,end_page=1+(end-1)/width;
    const size_t allocated=fresh ? 0 : it->masks.size();
    const size_t growth=end_page>allocated ? end_page-allocated : 0;
    // A changed publication of the same span replaces bytes, not occupancy.
    // In particular a partial last page does not imply other live lanes.
    size_t extra=same_span ? 0 : end_page-begin_page;
    if(!fresh && !same_span) for(uint32_t p=begin_page;p<end_page && p<it->masks.size();++p)
        extra-=it->masks[p]!=0;
    // Bound the dense vectors even if a single write starts at a very high
    // array element. Sparse outliers use the ordinary ledger.
    if(growth>kDescriptorTablePages-tables || end_page>2*(extra+(fresh?0:it->occupied))+4) return false;
    if(fresh) it=ranges.emplace(it);
    owner=&resources;
    it->binding=w.dstBinding;
    it->selected.reset();
    if(growth) {
        it->values.resize(end_page*width);
        it->masks.resize(end_page);
        tables+=growth;
    }
    // Detroit republishes changing prefixes of live tables. Preserve the
    // original generation of every untouched lane, including the last page.
    std::memcpy(it->values.data()+first,w.pBufferInfo,count*sizeof(VkDescriptorBufferInfo));
    // Whole-table writes have a single buffer lifetime. Split into
    // per-lane stamps only when an update leaves earlier lanes alive.
    if(fresh || (same_span && it->written==count) || (!first && end>=allocated*width)) {
        it->uniform_generation=generation;
        it->generations.clear();
    } else {
        it->generations.resize(it->values.size(),it->uniform_generation);
        it->uniform_generation=0;
        std::fill_n(it->generations.data()+first,count,generation);
    }
    it->last_epoch=epoch;
    if(same_span) return true;
    it->last_first=first;
    it->last_count=count;
    it->occupied+=extra;
    for(uint32_t p=begin_page;p<end_page;++p) {
        const uint32_t lo=p==begin_page ? first%width : 0;
        const uint32_t hi=p==end_page-1 ? (end-1)%width+1 : width;
        const uint32_t mask=(UINT32_MAX>>((width-hi)+lo))<<lo;
        it->written+=std::popcount(mask&~it->masks[p]);
        it->masks[p]|=mask;
    }
    return true;
}
PrivateCameraResources::Element PrivateCameraResources::DescriptorElements::resolve(
    const Range& r,uint32_t index) const {
    Element result;
    result.type=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    result.buffer=r.values[index];
    // Buffer creation and descriptor writes share a monotonic serial under
    // the ledger lock. A recycled handle cannot initialize an old slot.
    const auto b=owner->m_buffers.find(result.buffer.buffer);
    const auto generation=r.uniform_generation ? r.uniform_generation : r.generations[index];
    if(b!=owner->m_buffers.end() && b->second.valid && b->second.generation<generation) {
        result.initialized=true;
        result.buffer_generation=b->second.generation;
    }
    return result;
}
const PrivateCameraResources::Element* PrivateCameraResources::DescriptorElements::find(Key key) const {
    for(const auto& r:ranges) if(r.binding==key.first) {
        const uint32_t index=key.second;
        if(index>=r.values.size() || !(r.masks[index/Pages::width]&(1u<<(index%Pages::width)))) return nullptr;
        if(!r.selected) r.selected=std::make_unique<std::map<uint32_t,Element>>();
        auto [it,inserted]=r.selected->try_emplace(index);
        if(inserted) {
            it->second=resolve(r,index);
            flat_recorder::count(flat_recorder::Phase::DescriptorResolved,1);
        }
        return &it->second;
    }
    return entries.find(key);
}
bool PrivateCameraResources::DescriptorElements::expand(uint32_t binding,size_t& sparse,size_t& tables) {
    for(auto it=ranges.begin();it!=ranges.end();++it) if(it->binding==binding) {
        // Copies and mixed writes can require materialization. Transfer
        // the charge once, before inserting the overriding element.
        if(it->occupied>kDescriptorPages-sparse) return false;
        for(uint32_t p{};p<it->masks.size();++p) for(auto bits=it->masks[p];bits;bits&=bits-1) {
            const uint32_t i=p*Pages::width+std::countr_zero(bits);
            entries.put({binding,i},resolve(*it,i),true);
        }
        flat_recorder::count(flat_recorder::Phase::DescriptorResolved,it->written);
        tables-=it->masks.size();
        sparse+=it->occupied;
        ranges.erase(it);
        break;
    }
    return true;
}
void PrivateCameraResources::put_element(VkDescriptorSet handle,Set& set,std::pair<uint32_t,uint32_t> key,const Element& element) {
    auto& cached=set.table(key.first);
    if(cached.binding==key.first) cached.epoch=0;
    (*m_descriptor_slot_epochs)[descriptor_memo_index(handle,key.first,key.second)].fetch_add(1,std::memory_order_release);
    using Put=PrivateDescriptorPages<Element>::Put;
    const auto before=set.elements.size();
    if(!set.elements.expand(key.first,m_descriptor_sparse_pages,m_descriptor_table_pages)) {unsupported();return;}
    const auto result=set.elements.put(key,element,m_descriptor_sparse_pages<kDescriptorPages);
    if (result==Put::Full) { unsupported(); return; }
    m_element_count+=set.elements.size()-before;
    if (result==Put::NewPage) {
        ++m_descriptor_sparse_pages;
        m_descriptor_peak_pages=std::max(m_descriptor_peak_pages,++m_descriptor_pages);
    }
    if (element.initialized &&
        (element.type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER || element.type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC))
        set.storage_buffer_bindings.insert(key.first);
    if(m_material_uploads && key.first==34 && element.initialized &&
        element.type==VK_DESCRIPTOR_TYPE_STORAGE_BUFFER && material_words(element.buffer.range)[0])
        if(const auto* layout=set_layout(set);layout && layout->observes_position_geometry())
            if(const auto slice=buffer_slice(element.buffer.buffer,element.buffer.offset,element.buffer.range);
               slice && slice->buffer_generation==element.buffer_generation) watch_material_record(*slice);
}
PrivateCameraResources::Element PrivateCameraResources::describe_descriptor(
    const VkWriteDescriptorSet& write,VkDescriptorType type,size_t index) const {
    Element e;e.type=type;e.initialized=e.type==write.descriptorType;
    if(!e.initialized) return e;
    if(buffer_type(e.type)) {
        e.buffer=write.pBufferInfo[index];
        const auto b=m_buffers.find(e.buffer.buffer);
        e.initialized=b!=m_buffers.end() && b->second.valid;
        if(e.initialized) e.buffer_generation=b->second.generation;
    } else if(image_type(e.type)) {
        e.image=write.pImageInfo[index];
        const auto view=m_views.find(e.image.imageView);
        e.initialized=view!=m_views.end() && view->second.valid;
        if(e.initialized) e.view_generation=view->second.generation;
        if(e.type==VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER) {
            const auto sampler=m_samplers.find(e.image.sampler);
            if(sampler!=m_samplers.end()) e.sampler_generation=sampler->second.generation;
        }
    } else if(e.type==VK_DESCRIPTOR_TYPE_SAMPLER) {
        e.image.sampler=write.pImageInfo[index].sampler;
    }
    return e;
}

bool PrivateCameraResources::redundant_descriptor_write(const Lock& guard,const VkWriteDescriptorSet& w,
    bool observation_tables_only) const noexcept try {
    if(w.sType!=VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET || w.pNext || w.descriptorCount!=1 ||
        (!buffer_type(w.descriptorType) && !image_type(w.descriptorType)) ||
        (buffer_type(w.descriptorType) ? !w.pBufferInfo : !w.pImageInfo)) return false;
    if(!guard.owns_lock() || guard.mutex()!=&m_mutex) return false;
    if(m_failed || m_descriptor_mirrors.contains(w.dstSet)) return false;
    const auto set=m_sets.find(w.dstSet);
    if(set==m_sets.end()) return false;
    const auto* layout=set_layout(set->second);
    if(!layout || (observation_tables_only && !layout->observation_only())) return false;
    const auto flags=layout->binding_flags.find(w.dstBinding);
    if(flags==layout->binding_flags.end() || flags->second!=VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT) return false;
    const auto* old=set->second.elements.find({w.dstBinding,w.dstArrayElement});
    if(!old || !old->initialized || old->type!=w.descriptorType) return false;
    const auto e=describe_descriptor(w,w.descriptorType,0);
    if(!e.initialized) return false;
    const bool buffer=buffer_type(e.type);
    if(buffer) {
        if(e.buffer.buffer!=old->buffer.buffer || e.buffer.offset!=old->buffer.offset ||
            e.buffer.range!=old->buffer.range || e.buffer_generation!=old->buffer_generation ||
            !buffer_slice(e.buffer.buffer,e.buffer.offset,e.buffer.range)) return false;
    } else {
        if(e.image.imageView!=old->image.imageView || e.image.imageLayout!=old->image.imageLayout ||
            e.view_generation!=old->view_generation || e.sampler_generation!=old->sampler_generation) return false;
        // describe_descriptor resolved the current sampler under this same lock.
        if(e.type==VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER && !e.sampler_generation) return false;
        if(e.image.sampler!=old->image.sampler || !descriptor_image_slice(e.image.imageView,e.view_generation)) return false;
    }
    if(layout->observation_only() && !m_binary_sync_suspended) {
        const auto index=descriptor_memo_index(w.dstSet,w.dstBinding,w.dstArrayElement);
        const auto resource=(buffer ? m_buffer_binding_epoch : m_image_epoch).load(std::memory_order_relaxed);
        auto& memo=descriptor_memo(index);
        memo={m_descriptor_instance,m_descriptor_lifetime_epoch.load(std::memory_order_relaxed),
            resource,(*m_descriptor_slot_epochs)[index].load(std::memory_order_relaxed),
            w.dstSet,w.dstBinding,w.dstArrayElement,w.descriptorType};
        if(buffer) memo.buffer=e.buffer;
        else memo.image=e.image;
    }
    return true;
} catch(...) {return false;}

bool PrivateCameraResources::memoized_descriptor_noop(const VkWriteDescriptorSet& w) const noexcept {
    if(w.sType!=VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET || w.pNext || w.descriptorCount!=1) return false;
    const bool buffer=buffer_type(w.descriptorType);
    if(buffer ? !w.pBufferInfo : !image_type(w.descriptorType) || !w.pImageInfo) return false;
    const auto index=descriptor_memo_index(w.dstSet,w.dstBinding,w.dstArrayElement);
    const auto& cached=descriptor_memo(index);
    // Only previously verified observation-only UAB slots qualify. The real
    // driver write still happens; only a redundant recorder update is skipped.
    if(cached.instance!=m_descriptor_instance || cached.set!=w.dstSet || cached.binding!=w.dstBinding ||
        cached.element!=w.dstArrayElement || cached.type!=w.descriptorType ||
        cached.slot!=(*m_descriptor_slot_epochs)[index].load(std::memory_order_acquire) ||
        cached.resource!=(buffer ? m_buffer_binding_epoch : m_image_epoch).load(std::memory_order_acquire) ||
        cached.lifetime!=m_descriptor_lifetime_epoch.load(std::memory_order_acquire)) return false;
    if(buffer) {
        const auto& data=*w.pBufferInfo;
        return cached.buffer.buffer==data.buffer && cached.buffer.offset==data.offset && cached.buffer.range==data.range;
    }
    const auto& image=*w.pImageInfo;
    return cached.image.imageLayout==image.imageLayout && cached.image.imageView==image.imageView &&
        cached.image.sampler==image.sampler;
}

std::optional<std::vector<std::pair<uint32_t, uint32_t>>> PrivateCameraResources::elements(
    const Layout& layout, uint32_t binding, uint32_t first, uint32_t count) const {
    if (!count || count > 65536) return {};
    const auto& bs = layout.bindings;
    auto b = std::find_if(bs.begin(), bs.end(), [&](const auto& v) { return v.binding == binding; });
    if (b == bs.end() || first >= b->descriptorCount) return {};
    const auto type = b->descriptorType;
    const auto stages = b->stageFlags;
    const auto flags = layout.binding_flags.contains(binding) ? layout.binding_flags.at(binding) : 0;
    std::vector<std::pair<uint32_t, uint32_t>> out; out.reserve(count);
    for (; b != bs.end() && count; ++b) {
        if (!b->descriptorCount) continue;
        const auto next_flags=layout.binding_flags.contains(b->binding) ? layout.binding_flags.at(b->binding) : 0;
        if (b->descriptorType != type || b->stageFlags != stages || next_flags!=flags) return {};
        for (; first < b->descriptorCount && count; ++first, --count) out.emplace_back(b->binding, first);
        first = 0;
    }
    return count ? std::nullopt : std::optional(std::move(out));
}
void PrivateCameraResources::updated(std::span<const VkWriteDescriptorSet> writes, std::span<const VkCopyDescriptorSet> copies) OBSERVE
    updated_locked(guard,writes,copies);
OBSERVED
void PrivateCameraResources::updated_locked(const Lock& guard,std::span<const VkWriteDescriptorSet> writes,
    std::span<const VkCopyDescriptorSet> copies) try {
    if(!guard.owns_lock() || guard.mutex()!=&m_mutex || m_failed) return;
    flat_recorder::Scope timing(flat_recorder::Phase::DescriptorUpdates);
    flat_recorder::count(flat_recorder::Phase::DescriptorWrites,writes.size());
    if (writes.size() > 65536 || copies.size() > 65536) { unsupported(); return; }
    // MSVC allocates even an empty tree's sentinel. Stock AFR doesn't
    // clone sets; keep the ordered change log lazy inside the ledger lock.
    std::optional<std::map<VkDescriptorSet,DescriptorChange>> changes;
    const auto changed=[&](VkDescriptorSet handle,Set& set,const Layout* l,const auto& keys,bool supported) {
        // Allocation identity survives UAB writes; ordinary writes still
        // invalidate an earlier bind even when the new value is identical.
        bool mutable_only=supported && l && keys.has_value();
        if (mutable_only) for (auto key:*keys)
            mutable_only &= l->binding_flags.contains(key.first) &&
                l->binding_flags.at(key.first)==VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT;
        if (!mutable_only) set.binding_generation=set.generation;
        if (m_descriptor_mirrors.contains(handle)) {
            if(!changes) changes.emplace();
            auto& change=(*changes)[handle];change.unsupported |= !mutable_only;
            if (keys) change.keys.insert(keys->begin(),keys->end());
        }
    };
    // A write batch cannot create/free sets. Reuse only the lookup while
    // holding the ledger, not descriptor contents or their version.
    VkDescriptorSet last{};
    Set* destination{};
    const Layout* l{};
    bool mirrored{};
    for (const auto& w : writes) {
        if(!destination || w.dstSet!=last) {
            const auto s=m_sets.find(w.dstSet);
            if(s==m_sets.end()) continue;
            last=w.dstSet;
            destination=&s->second;
            l=set_layout(*destination);
            mirrored=!m_descriptor_mirrors.empty() && m_descriptor_mirrors.contains(w.dstSet);
        }
        auto& dst=*destination; dst.generation = next();
        // No key vector or per-slot layout scan for an ordinary in-binding
        // write. Copies, rollover, extensions and mirrors use the full path.
        if(l && w.sType==VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET && !w.pNext && w.descriptorCount &&
            !mirrored &&
            (buffer_type(w.descriptorType) ? w.pBufferInfo!=nullptr :
                (image_type(w.descriptorType) || w.descriptorType==VK_DESCRIPTOR_TYPE_SAMPLER) && w.pImageInfo)) {
            const auto fast=w.dstBinding<l->fast_index.size() ? l->fast_index[w.dstBinding] : 0;
            const auto b=fast ? l->bindings.begin()+(fast-1) :
                std::lower_bound(l->bindings.begin(),l->bindings.end(),w.dstBinding,
                [](const auto& v,uint32_t binding){return v.binding<binding;});
            if(b!=l->bindings.end() && b->binding==w.dstBinding && b->descriptorType==w.descriptorType &&
                w.dstArrayElement<b->descriptorCount && w.descriptorCount<=b->descriptorCount-w.dstArrayElement) {
                if(fast) {
                    if(!(l->fast_uab&(uint64_t{1}<<w.dstBinding))) dst.binding_generation=dst.generation;
                } else {
                    const auto flags=l->binding_flags.find(w.dstBinding);
                    if(flags==l->binding_flags.end() || flags->second!=VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT)
                        dst.binding_generation=dst.generation;
                }
                if(l->reflection_metadata && w.dstBinding<4) continue;
                // Mixed batches also contain Detroit's large bindless material
                // tables. Keep generation changes but don't mirror slots that
                // the stock camera and terminal-display proofs never sample.
                if(m_stock_sample_filter && !m_viewport_trace &&
                    stock_sample_filter(w.descriptorType,w.dstBinding) &&
                    !(l->stock_taa && w.dstBinding<8) && !((l->stock_focus || l->stock_strip) && w.dstBinding==2)) continue;
                if(m_stock_sample_filter && !m_material_uploads && !m_viewport_trace &&
                    w.descriptorType==VK_DESCRIPTOR_TYPE_STORAGE_BUFFER && (w.descriptorCount>1 || b->descriptorCount>=16)) {
                    // This only elides recorder expansion, never the driver
                    // update. Partial writes, copies and buffer reuse miss.
                    flat_recorder::Scope tables(flat_recorder::Phase::DescriptorTables);
                    auto& table=dst.table(w.dstBinding);
                    const bool cache=w.descriptorCount>=32 && w.descriptorCount<=8192;
                    const auto epoch=m_buffer_binding_epoch.load(std::memory_order_relaxed);
                    if(cache && epoch && table.epoch==epoch && table.binding==w.dstBinding &&
                        table.first==w.dstArrayElement && table.values.size()==w.descriptorCount &&
                        !std::memcmp(table.values.data(),w.pBufferInfo,table.values.size()*sizeof(VkDescriptorBufferInfo))) {
                        flat_recorder::count(flat_recorder::Phase::DescriptorCached,w.descriptorCount);
                        continue;
                    }
                    if(table.binding==w.dstBinding || cache) table.epoch=0;
                    const auto old_size=dst.elements.size(),old_pages=dst.elements.page_count();
                    bool storage{};
                    // Invalidate the thread-local no-op cache once for a table,
                    // rather than hashing and atomically bumping every slot.
                    if(w.descriptorCount==1)
                        (*m_descriptor_slot_epochs)[descriptor_memo_index(w.dstSet,w.dstBinding,w.dstArrayElement)]
                            .fetch_add(1,std::memory_order_release);
                    else m_descriptor_lifetime_epoch.fetch_add(1,std::memory_order_release);
                    if(b->descriptorCount>=16 && dst.elements.defer(*this,w,dst.generation,m_descriptor_table_pages)) {
                        m_element_count+=dst.elements.size()-old_size;
                        m_descriptor_pages+=dst.elements.page_count()-old_pages;
                        m_descriptor_peak_pages=std::max(m_descriptor_peak_pages,m_descriptor_pages);
                        dst.storage_buffer_bindings.insert(w.dstBinding);
                        flat_recorder::count(flat_recorder::Phase::DescriptorDeferred,w.descriptorCount);
                        continue;
                    }
                    flat_recorder::count(flat_recorder::Phase::DescriptorExpanded,w.descriptorCount);
                    // Adjacent descriptors often name different ranges of a
                    // single arena. Only its handle/generation can be reused;
                    // offset and range must always come from the current slot.
                    Element previous{};
                    if(!dst.elements.expand(w.dstBinding,m_descriptor_sparse_pages,m_descriptor_table_pages)) {unsupported();return;}
                    const bool complete=dst.elements.put_range(w.dstBinding,w.dstArrayElement,w.descriptorCount,
                        kDescriptorPages-m_descriptor_sparse_pages,[&](uint32_t i) {
                            const auto& info=w.pBufferInfo[i];
                            if(!i || previous.buffer.buffer!=info.buffer) {
                                previous=describe_descriptor(w,w.descriptorType,i);
                                storage|=previous.initialized;
                            } else previous.buffer=info;
                            return previous;
                        });
                    m_element_count+=dst.elements.size()-old_size;
                    m_descriptor_sparse_pages+=dst.elements.page_count()-old_pages;
                    m_descriptor_pages+=dst.elements.page_count()-old_pages;
                    m_descriptor_peak_pages=std::max(m_descriptor_peak_pages,m_descriptor_pages);
                    if(!complete) {unsupported();return;}
                    if(storage) dst.storage_buffer_bindings.insert(w.dstBinding);
                    if(cache) {
                        table.values.assign(w.pBufferInfo,w.pBufferInfo+w.descriptorCount);
                        table.first=w.dstArrayElement;
                        table.binding=w.dstBinding;
                        table.epoch=epoch;
                    }
                    continue;
                }
                for(uint32_t i{};i<w.descriptorCount;++i) {
                    put_element(w.dstSet,dst,{w.dstBinding,w.dstArrayElement+i},describe_descriptor(w,b->descriptorType,i));
                    if(m_failed) return;
                }
                continue;
            }
        }
        flat_recorder::Scope rollover(flat_recorder::Phase::DescriptorRollover);
        const auto keys = l ? elements(*l, w.dstBinding, w.dstArrayElement, w.descriptorCount) : std::nullopt;
        changed(w.dstSet,dst,l,keys,!w.pNext);
        if (w.descriptorType == VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER) {
            // Buffer-view aliases need their own lifetime/write tracking. Never
            // claim CPU provenance while an untracked storage view can write it.
            unsupported(); return;
        }
        if (w.pNext || !keys || (buffer_type(w.descriptorType) && !w.pBufferInfo) ||
            ((image_type(w.descriptorType) || w.descriptorType==VK_DESCRIPTOR_TYPE_SAMPLER) && !w.pImageInfo)) {
            changed(w.dstSet,dst,l,keys,false);clear_elements(dst);continue;
        }
        // elements() only permits rollover to bindings with the same descriptor type.
        const auto layout_binding=std::lower_bound(l->bindings.begin(),l->bindings.end(),w.dstBinding,
            [](const auto& b,uint32_t binding){return b.binding<binding;});
        for (size_t i = 0; i < keys->size(); ++i) {
            // The pinned reflection shaders never read these two large tables.
            if(l->reflection_metadata && (*keys)[i].first<4) continue;
            put_element(w.dstSet,dst,(*keys)[i],describe_descriptor(w,layout_binding->descriptorType,i));
            if (m_failed) return;
        }
    }
    // Vulkan performs all writes, then copies in array order. Undefined source
    // descriptors stay undefined; a copy never manufactures initialized data.
    for (const auto& c : copies) {
        flat_recorder::Scope copy_timing(flat_recorder::Phase::DescriptorCopies);
        const auto src = m_sets.find(c.srcSet), dst = m_sets.find(c.dstSet);
        if (dst == m_sets.end()) continue;
        dst->second.generation = next();
        const auto* sl = src == m_sets.end() ? nullptr : set_layout(src->second);
        const auto* dl = set_layout(dst->second);
        const auto sk = sl ? elements(*sl, c.srcBinding, c.srcArrayElement, c.descriptorCount) : std::nullopt;
        const auto dk = dl ? elements(*dl, c.dstBinding, c.dstArrayElement, c.descriptorCount) : std::nullopt;
        changed(c.dstSet,dst->second,dl,dk,!c.pNext && sk.has_value());
        if (c.pNext || !sk || !dk) { clear_elements(dst->second); continue; }
        std::vector<Element> saved; saved.reserve(sk->size());
        for (auto key : *sk) {
            const auto e = src->second.elements.find(key);
            saved.push_back(e ? *e : Element{});
        }
        for (size_t i = 0; i < dk->size(); ++i) {
            if(dl->reflection_metadata && (*dk)[i].first<4) continue;
            const auto b = std::find_if(dl->bindings.begin(), dl->bindings.end(), [&](const auto& v) { return v.binding == (*dk)[i].first; });
            if (saved[i].type != b->descriptorType) saved[i] = {};
            put_element(c.dstSet,dst->second,(*dk)[i],saved[i]);
            if (m_failed) return;
        }
    }
    // AFTER the real Vulkan call and its entire ordered writes/copies. The
    // wrapper holds lock() across both; no interleaving can expose stale clones.
    if (m_failed) unsupported();else if(changes) forward_descriptor_updates(*changes);
OBSERVED
void PrivateCameraResources::buffer(VkBuffer h, const VkBufferCreateInfo& info) OBSERVE
    const auto capacity=m_stock_sample_filter ? kStockBuffers : kObjects;
    if (!h || m_buffers.size() >= capacity) { unsupported(); return; }
    // A duplicate creation is not evidence that a previous writer finished.
    if(const auto old=m_buffers.find(h);old!=m_buffers.end()) {
        if(const auto m=m_memories.find(old->second.memory);m!=m_memories.end() &&
            m->second.generation==old->second.allocation_generation &&
            m->second.live_writers.contains(old->second.generation)) m->second.taint(0,VK_WHOLE_SIZE);
    }
    destroy_buffer(h);
    Buffer b; b.generation = m_buffer_binding_epoch = next(); b.size = info.size; b.usage = info.usage;
    b.valid = !info.pNext && !info.flags && info.size;
    if(info.sharingMode==VK_SHARING_MODE_CONCURRENT && info.pQueueFamilyIndices &&
        info.queueFamilyIndexCount>=2 && info.queueFamilyIndexCount<=b.concurrent_families.size()) {
        b.concurrent_family_count=info.queueFamilyIndexCount;
        std::copy_n(info.pQueueFamilyIndices,b.concurrent_family_count,b.concurrent_families.begin());
    }
    m_buffers[h] = b;
    m_peak_buffers=std::max(m_peak_buffers,m_buffers.size());
OBSERVED
void PrivateCameraResources::destroy_buffer(VkBuffer h) OBSERVE
    const auto b = m_buffers.find(h);
    if (b != m_buffers.end()) {
        m_buffer_binding_epoch=next();
        if(const auto m=m_memories.find(b->second.memory);m!=m_memories.end())
            std::erase(m->second.display_vertex_candidates,h);
        invalidate_memory(b->second.memory,b->second.memory_offset,b->second.size,"buffer-destroy",
            reinterpret_cast<uintptr_t>(h));
        retire_material_words(b->second.memory,h,b->second.memory_offset,b->second.size);
        // vkDestroyBuffer requires completion of every submitted reference
        // (VUID-vkDestroyBuffer-buffer-00922). Never retire another alias,
        // a replacement allocation, or restore an old CPU publication.
        if(const auto m=m_memories.find(b->second.memory);m!=m_memories.end() &&
           m->second.generation==b->second.allocation_generation)
            m->second.live_writers.erase(b->second.generation);
        m_buffers.erase(b);
    }
    m_display_vertices.erase(h);
OBSERVED
void PrivateCameraResources::image(VkImage h, const VkImageCreateInfo& info) OBSERVE
    m_image_epoch=next();
    if (!h || m_images.size() >= kObjects) { unsupported(); return; }
    Image i; i.generation = next(); i.info = info;
    if(m_draw_journal) i.creation_chain=diagnostic_chain(info.pNext);
    // The SSR lookup volumes are separately bound, ordinary sampled 3D images.
    // Inventory the view and its memory; 3D slices are still not 2D lineage nodes.
    constexpr VkImageUsageFlags lookup_usage=VK_IMAGE_USAGE_TRANSFER_SRC_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT|
        VK_IMAGE_USAGE_SAMPLED_BIT;
    const bool lookup_volume=info.tiling==VK_IMAGE_TILING_OPTIMAL && info.flags==VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT &&
        info.usage==lookup_usage && (info.format==VK_FORMAT_R8_UNORM || info.format==VK_FORMAT_R8G8_UNORM ||
            info.format==VK_FORMAT_B8G8R8A8_UNORM);
    // Captured volumetric compute surfaces. Their allocation can taint an
    // overlapping 2D receipt, but their contents are not certified here.
    const bool storage_volume=info.tiling==VK_IMAGE_TILING_OPTIMAL && info.mipLevels==1 &&
        (info.flags & ~VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT)==VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT &&
        info.usage==(lookup_usage|VK_IMAGE_USAGE_STORAGE_BIT) &&
        (info.format==VK_FORMAT_B10G11R11_UFLOAT_PACK32 || info.format==VK_FORMAT_R16_SFLOAT ||
            info.format==VK_FORMAT_R32_UINT);
    const bool fog_volume=info.format==VK_FORMAT_R16G16B16A16_SFLOAT && info.extent.depth>1 && info.mipLevels==1;
    const bool volume=info.imageType==VK_IMAGE_TYPE_3D && info.extent.depth && info.arrayLayers==1 &&
        info.samples==VK_SAMPLE_COUNT_1_BIT && (fog_volume || lookup_volume || storage_volume);
    i.valid = !info.pNext && (volume || (info.imageType == VK_IMAGE_TYPE_2D && info.extent.depth==1)) &&
        info.extent.width && info.extent.height && info.mipLevels && info.mipLevels <= 32 && info.arrayLayers &&
        !(info.flags & (VK_IMAGE_CREATE_SPARSE_BINDING_BIT | VK_IMAGE_CREATE_SPARSE_RESIDENCY_BIT |
            VK_IMAGE_CREATE_SPARSE_ALIASED_BIT | VK_IMAGE_CREATE_DISJOINT_BIT | VK_IMAGE_CREATE_PROTECTED_BIT));
    i.info.pNext = nullptr; i.info.pQueueFamilyIndices = nullptr; // never retain app pointers
    if (i.valid && info.sharingMode == VK_SHARING_MODE_CONCURRENT && info.pQueueFamilyIndices &&
        info.queueFamilyIndexCount >= 2 && info.queueFamilyIndexCount <= i.concurrent_families.size()) {
        std::copy_n(info.pQueueFamilyIndices, info.queueFamilyIndexCount, i.concurrent_families.begin());
        const auto end = i.concurrent_families.begin() + info.queueFamilyIndexCount;
        std::sort(i.concurrent_families.begin(), end);
        if (std::adjacent_find(i.concurrent_families.begin(), end) == end)
            i.concurrent_family_count = info.queueFamilyIndexCount;
    }
    m_images[h] = i;
OBSERVED
const char* PrivateCameraResources::native_eye_storage(StockNativeTargets::Binding& b,
        uint32_t width,uint32_t height,uint32_t format) const {
    auto guard=lock();
    const auto handle=reinterpret_cast<VkImage>(b.image);
    const auto image=m_images.find(handle);
    const auto view=m_views.find(reinterpret_cast<VkImageView>(b.view));
    if(!recording_available() || !handle || image==m_images.end()) return "image-unobserved";
    const auto& i=image->second;
    constexpr auto usage=VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|VK_IMAGE_USAGE_SAMPLED_BIT;
    if(!i.valid || i.opaque_alias || (i.info.flags&VK_IMAGE_CREATE_ALIAS_BIT) || i.swapchain ||
       i.info.imageType!=VK_IMAGE_TYPE_2D || i.info.tiling!=VK_IMAGE_TILING_OPTIMAL ||
       i.info.extent.width!=width || i.info.extent.height!=height || i.info.extent.depth!=1 ||
       i.info.format!=format || i.info.samples!=VK_SAMPLE_COUNT_1_BIT || i.info.mipLevels!=1 ||
       i.info.arrayLayers!=1 || (i.info.usage&usage)!=usage) return i.invalid_reason ? i.invalid_reason : "image-shape";
    if(!b.view || view==m_views.end()) return "view-unobserved";
    const auto& v=view->second;
    const auto& range=v.info.subresourceRange;
    if(!v.valid || v.image_generation!=i.generation || v.info.image!=handle ||
       v.info.format!=format || v.info.viewType!=VK_IMAGE_VIEW_TYPE_2D ||
       range.aspectMask!=VK_IMAGE_ASPECT_COLOR_BIT || range.baseMipLevel || range.baseArrayLayer ||
       range.levelCount!=1 || range.layerCount!=1) return "view-mismatch";
    const auto memory=m_memories.find(i.memory);
    if(!i.memory || memory==m_memories.end()) return "binding-unobserved";
    const auto& m=memory->second;
    if(!m.valid || m.generation!=i.allocation_generation || !i.memory_size ||
       !interval(m.size,i.memory_offset,i.memory_size) || m.dedicated_buffer ||
       (m.dedicated_image && m.dedicated_image!=handle)) return "binding-mismatch";
    const auto overlaps=[&](const auto& other,VkDeviceSize size) {
        if(other.memory!=i.memory || other.allocation_generation!=m.generation) return false;
        return !size || !interval(m.size,other.memory_offset,size) ||
            (other.memory_offset<i.memory_offset+i.memory_size && i.memory_offset<other.memory_offset+size);
    };
    for(const auto& [other,info]:m_images)
        if(other!=handle && overlaps(info,info.memory_size)) return "overlapping-image";
    for(const auto& [_,buffer]:m_buffers)
        if(overlaps(buffer,buffer.size)) return "overlapping-buffer";
    const StockNativeTargets::Binding observed{b.image,b.view,reinterpret_cast<uint64_t>(i.memory),
        i.memory_offset,i.memory_size,i.generation,v.generation,m.generation};
    if(b.image_generation && observed!=b) return "generation-changed";
    b=observed;
    return nullptr;
}
void PrivateCameraResources::survey_native_targets(const StockNativeTargets& bank) {
    auto guard=lock();
    m_survey_bank=bank.storage;
    m_survey_framebuffers=0;
    m_survey_attachments=0;
}
std::pair<uint64_t,uint32_t> PrivateCameraResources::native_target_framebuffers() const {
    auto guard=lock();
    return {m_survey_framebuffers,m_survey_attachments};
}
void PrivateCameraResources::interrupt_stock_signal(VkSemaphore h) noexcept {
    auto& display=m_draw_window.stock_display;
    if(h && display && std::ranges::any_of(display->batches,[&](const auto& batch) {
        return std::ranges::find(batch.signals,h)!=batch.signals.end();
    })) display.reset();
}
void PrivateCameraResources::semaphore(VkSemaphore h, const VkSemaphoreCreateInfo& info) OBSERVE
    interrupt_stock_signal(h);
    m_binary_semaphores.erase(h);
    if (h && !m_binary_sync_suspended && m_binary_semaphores.size() < 4096 &&
        info.sType == VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO && !info.pNext && !info.flags)
        m_binary_semaphores.emplace(h, Semaphore{next()});
OBSERVED
void PrivateCameraResources::forget_semaphore(VkSemaphore h,bool presenting) {
    auto guard = lock();
    // The current present consumes its own waits. Acquire and destruction
    // invalidate a retained signal even when its handle is later recycled.
    if(!presenting) interrupt_stock_signal(h);
    m_binary_semaphores.erase(h);
}
void PrivateCameraResources::suspend_binary_sync(std::source_location site) {
    auto guard = lock();
    if(!m_binary_sync_suspended) {
        m_sync_suspension=site;
        ++m_descriptor_lifetime_epoch;
    }
    m_binary_sync_suspended = true;
    m_binary_semaphores.clear();
}
void PrivateCameraResources::destroy_image(VkImage h) OBSERVE
    m_image_epoch=next();
    if(const auto i=m_images.find(h);i!=m_images.end() && i->second.cpu_alias_memory) {
        const auto m=m_memories.find(i->second.cpu_alias_memory);
        if(m!=m_memories.end() && m->second.generation==i->second.cpu_alias_allocation) {
            const auto alias=m->second.image_aliases.find(h);
            if(alias!=m->second.image_aliases.end() && alias->second.generation==i->second.generation)
                m->second.image_aliases.erase(alias);
        }
    }
    m_images.erase(h); // existing views retain old generations and cannot follow ABA reuse
OBSERVED
void PrivateCameraResources::configure_image_aliasing(const VkDeviceCreateInfo& info,VkDeviceSize buffer_image_granularity) {
    auto guard = lock();
    m_dedicated_image_aliasing = false;
    m_buffer_image_granularity=std::has_single_bit(buffer_image_granularity) ? buffer_image_granularity : 0;
    if (!info.ppEnabledExtensionNames) return;
    const auto enabled = [&](std::string_view wanted) {
        return std::any_of(info.ppEnabledExtensionNames, info.ppEnabledExtensionNames + info.enabledExtensionCount,
            [&](const char* name) { return name && wanted == name; });
    };
    if (!enabled(VK_NV_DEDICATED_ALLOCATION_IMAGE_ALIASING_EXTENSION_NAME) ||
        !enabled(VK_KHR_GET_MEMORY_REQUIREMENTS_2_EXTENSION_NAME) ||
        !enabled(VK_KHR_DEDICATED_ALLOCATION_EXTENSION_NAME)) return;
    for (auto p = static_cast<const VkBaseInStructure*>(info.pNext); p; p = p->pNext) {
        if (p->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEDICATED_ALLOCATION_IMAGE_ALIASING_FEATURES_NV) {
            m_dedicated_image_aliasing = reinterpret_cast<const VkPhysicalDeviceDedicatedAllocationImageAliasingFeaturesNV*>(p)
                ->dedicatedAllocationImageAliasing == VK_TRUE;
            return;
        }
    }
}
bool PrivateCameraResources::needs_alias_requirements(VkImage image, VkDeviceMemory memory) const {
    const auto guard = lock();
    const auto m = m_memories.find(memory);
    return m_dedicated_image_aliasing && m != m_memories.end() && m->second.valid &&
        m->second.dedicated_image && m->second.dedicated_image != image;
}
void PrivateCameraResources::bind_image_memory(VkImage h, VkDeviceMemory memory, VkDeviceSize offset, VkDeviceSize size,
    bool alias_does_not_require_dedicated_memory) OBSERVE
    m_image_epoch=next();
    const auto i = m_images.find(h); const auto m = m_memories.find(memory);
    if(m!=m_memories.end()) m->second.image_binding_epoch=m_image_epoch.load(std::memory_order_relaxed);
    // A live image binding can be written through its opaque range, including
    // optimal/linear alias pages. Do not carry it past a real image destroy.
    // Each live image owns at most one entry, already bounded by kObjects.
    // A busy texture heap must not permanently taint disjoint matrix buffers
    // merely because more than 256 images share the same allocation.
    if(m_buffer_image_granularity && i!=m_images.end() && !i->second.cpu_alias_memory &&
        m!=m_memories.end() && m->second.valid && !m->second.image_aliases.contains(h) &&
        !m->second.dedicated_buffer && interval(m->second.size,offset,size)) {
        // These intervals are queried against buffers. Only a linear/non-linear
        // pair shares a bufferImageGranularity page. Keep unknown images strict.
        const auto& image=i->second;
        const auto granularity=image.valid && image.info.tiling==VK_IMAGE_TILING_LINEAR
            ? VkDeviceSize{1} : m_buffer_image_granularity;
        const auto mask=granularity-1;
        const auto begin=offset&~mask;
        const auto last=(offset+size-1)&~mask;
        const auto end=last+std::min(granularity,m->second.size-last);
        m->second.gpu_written=true; // Preserve the strict policy of legacy readers.
        m->second.image_aliases.emplace(h,Memory::ImageAlias{begin,end,image.generation,{offset,size,image.info.tiling}});
        i->second.cpu_alias_memory=memory;i->second.cpu_alias_allocation=m->second.generation;
        trace_write(m,begin,end-begin,TaintChange::ImageBinding,reinterpret_cast<uintptr_t>(h),
            WriteOrigin{.kind="live-image-alias",.resource_generation=i->second.generation},std::source_location::current());
        invalidate_memory(memory,begin,end-begin,"image-bind",reinterpret_cast<uintptr_t>(h));
    } else if(m!=m_memories.end()) {
        m->second.unbounded_image_binding=true;
        const auto change=m->second.taint(0,VK_WHOLE_SIZE);
        trace_write(m,0,VK_WHOLE_SIZE,change,reinterpret_cast<uintptr_t>(h),
            WriteOrigin{.kind="image-binding-unbounded"},std::source_location::current());
        invalidate_memory(memory,0,VK_WHOLE_SIZE,"image-bind-unbounded",reinterpret_cast<uintptr_t>(h));
    }
    if (i == m_images.end()) return;
    auto& image = i->second;
    const auto reject = [&](const char* reason) { image.valid = false; image.invalid_reason = reason; };
    if (!image.valid) return;
    if (image.memory) return reject("parent-image-bound-more-than-once");
    if (m == m_memories.end() || !m->second.valid) return reject("parent-image-allocation-untracked-or-invalid");
    if (!interval(m->second.size, offset, size)) return reject("parent-image-binding-range");
    if (m->second.dedicated_buffer) return reject("parent-image-buffer-dedication");
    if (const auto owner_handle = m->second.dedicated_image) {
        if (offset) return reject("parent-image-dedicated-offset");
        const auto owner = m_images.find(owner_handle);
        if (owner == m_images.end() || !owner->second.valid || owner->second.generation != m->second.dedicated_generation)
            return reject("parent-image-dedication-generation");
        if (owner_handle != h) {
            if (!m_dedicated_image_aliasing) return reject("parent-image-alias-feature-disabled");
            const auto& original=owner->second;
            const bool same_families=original.info.sharingMode==image.info.sharingMode &&
                (image.info.sharingMode==VK_SHARING_MODE_EXCLUSIVE ||
                    (image.info.sharingMode==VK_SHARING_MODE_CONCURRENT && original.concurrent_family_count>=2 &&
                        original.concurrent_family_count==image.concurrent_family_count &&
                        original.concurrent_families==image.concurrent_families));
            if (const auto reason = alias_mismatch(original.info, image.info, same_families)) {
                if(!alias_does_not_require_dedicated_memory || !observed_color_alias(original.info,image.info,same_families))
                    return reject(reason);
                image.opaque_alias=true;
                image.invalid_reason=reason;
            }
            if (!alias_does_not_require_dedicated_memory) return reject("parent-image-alias-requirements-not-proven");
        }
    }
    i->second.memory = memory; i->second.allocation_generation = m->second.generation;
    i->second.memory_offset = offset; i->second.memory_size = size;
OBSERVED
void PrivateCameraResources::image_view(VkImageView h, const VkImageViewCreateInfo& info) OBSERVE
    m_image_epoch=next();
    if (!h || m_views.size() >= kObjects) { unsupported(); return; }
    View v; v.generation = next(); v.info = info;
    if(m_draw_journal) v.creation_chain=diagnostic_chain(info.pNext);
    const auto i = m_images.find(info.image);
    if(i!=m_images.end()) v.image_generation=i->second.generation;
    v.valid = !info.pNext && !info.flags && i != m_images.end() && i->second.valid;
    if (v.valid) {
        auto& r = v.info.subresourceRange;
        const auto& image = i->second.info;
        v.valid = (image.imageType!=VK_IMAGE_TYPE_3D ||
            (info.viewType==VK_IMAGE_VIEW_TYPE_3D && info.format==image.format && r.aspectMask==VK_IMAGE_ASPECT_COLOR_BIT)) &&
            r.baseMipLevel < image.mipLevels && r.baseArrayLayer < image.arrayLayers && r.aspectMask;
        if (v.valid) {
            if (r.levelCount == VK_REMAINING_MIP_LEVELS) r.levelCount = image.mipLevels - r.baseMipLevel;
            if (r.layerCount == VK_REMAINING_ARRAY_LAYERS) r.layerCount = image.arrayLayers - r.baseArrayLayer;
            v.valid = r.levelCount && r.layerCount && r.levelCount <= image.mipLevels - r.baseMipLevel &&
                r.layerCount <= image.arrayLayers - r.baseArrayLayer;
        }
    }
    v.info.pNext = nullptr; m_views[h] = v;
OBSERVED
void PrivateCameraResources::destroy_image_view(VkImageView h) OBSERVE
    m_image_epoch=next();
    m_views.erase(h);
OBSERVED
std::string PrivateCameraResources::image_rejection_inventory(VkImage image,VkImageView view,
    uint64_t image_generation,uint64_t view_generation) const noexcept try {
    auto guard=lock();
    if(!m_draw_journal || (!image && !view)) return {};
    std::ostringstream out;
    if(view) {
        const auto v=m_views.find(view);
        if(v==m_views.end() || (view_generation && v->second.generation!=view_generation)) return " view_inventory=retired";
        const auto& info=v->second.info;
        out<<" view_gen="<<v->second.generation<<" view_valid="<<v->second.valid
            <<" view_type="<<info.viewType<<" view_format="<<info.format<<" view_flags=0x"<<std::hex<<info.flags<<std::dec
            <<" view_aspect="<<info.subresourceRange.aspectMask
            <<" view_mips="<<info.subresourceRange.baseMipLevel<<'+'<<info.subresourceRange.levelCount
            <<" view_layers="<<info.subresourceRange.baseArrayLayer<<'+'<<info.subresourceRange.layerCount<<" view_chain=";
        print_diagnostic_chain(out,v->second.creation_chain);
        image=info.image;
        image_generation=v->second.image_generation;
    }
    if(image) {
        const auto i=m_images.find(image);
        if(i==m_images.end() || (image_generation && i->second.generation!=image_generation)) {
            out<<" image_inventory=retired";return out.str();
        }
        const auto& entry=i->second;const auto& info=entry.info;
        out<<" image_gen="<<entry.generation<<" image_valid="<<entry.valid<<" image_type="<<info.imageType
            <<" image_format="<<info.format<<" image_flags=0x"<<std::hex<<info.flags<<" image_usage=0x"<<info.usage<<std::dec
            <<" tiling="<<info.tiling<<" samples="<<info.samples<<" extent="<<info.extent.width<<'x'<<info.extent.height<<'x'<<info.extent.depth
            <<" mips="<<info.mipLevels<<" layers="<<info.arrayLayers<<" image_chain=";
        print_diagnostic_chain(out,entry.creation_chain);
        out<<" memory="<<entry.memory<<" alloc_gen="<<entry.allocation_generation
            <<" offset="<<entry.memory_offset<<" bytes="<<entry.memory_size;
        if(entry.invalid_reason) out<<" image_detail="<<entry.invalid_reason;
    }
    return out.str();
} catch(...) {return {};}

std::string PrivateCameraResources::descriptor_rejection_inventory(VkDescriptorSet set,VkDescriptorSetLayout expected) const noexcept try {
    auto guard=lock();
    if(!m_draw_journal || !set || !expected) return {};
    const auto expected_layout=m_layouts.find(expected);
    const auto rejected=m_rejected_candidate_sets.find(set);
    if(rejected==m_rejected_candidate_sets.end() &&
        (expected_layout==m_layouts.end() || expected_layout->second.diagnostic_declaration.empty())) return {};
    std::ostringstream out;
    out<<" attempted_descriptor_set="<<set<<" expected_layout="<<expected;
    const auto description=[&](const char* label,const VkDescriptorSetLayout h,uint64_t generation) {
        const auto layout=m_layouts.find(h);
        if(layout!=m_layouts.end() && (!generation || layout->second.generation==generation) &&
            !layout->second.diagnostic_declaration.empty())
            out<<' '<<label<<"_layout_valid="<<layout->second.valid
                <<' '<<label<<"_layout={"<<layout->second.diagnostic_declaration<<'}';
    };
    description("expected",expected,0);
    if(rejected==m_rejected_candidate_sets.end()) {
        out<<" rejected_allocation=not-in-journal";
    } else {
        const auto& r=rejected->second;
        out<<" rejected_allocation="<<r.reason<<" actual_layout="<<r.layout<<" pool="<<r.pool
            <<" pool_seen="<<r.pool_seen<<" pool_valid="<<r.pool_valid<<" pool_flags=0x"<<std::hex<<r.pool_flags<<std::dec
            <<" allocation_chain=";
        print_diagnostic_chain(out,r.allocation_chain);
        if(r.layout!=expected) description("actual",r.layout,r.layout_generation);
    }
    return out.str();
} catch(...) {return {};}

void PrivateCameraResources::sampler(VkSampler h,const VkSamplerCreateInfo& info) OBSERVE
    if (!h) {unsupported();return;}
    // Vulkan may share a handle for identical live samplers. Raising AF can
    // make previously distinct create requests identical. Keep the generation
    // used by recorded descriptors until the last matching destroy.
    if (auto s=m_samplers.find(h);s!=m_samplers.end()) {
        if (s->second.references==UINT32_MAX) {unsupported();return;}
        ++s->second.references;
        return;
    }
    if (m_samplers.size()>=kObjects) {unsupported();return;}
    m_image_epoch=next();
    // The exact TAA color shader samples LOD zero. Only this original clamp
    // permits its full-mip view to be replaced by initialized mip-zero history.
    const bool explicit_lod=!info.pNext && !info.flags && !info.unnormalizedCoordinates &&
        !info.anisotropyEnable && !info.compareEnable && info.mipLodBias==0 && info.minLod==0;
    const bool clamp=info.mipmapMode==VK_SAMPLER_MIPMAP_MODE_NEAREST &&
        info.addressModeU==VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE &&
        info.addressModeV==VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    m_samplers[h]={next(),explicit_lod && info.maxLod==0,
        clamp && info.minFilter==VK_FILTER_NEAREST && info.magFilter==VK_FILTER_NEAREST,
        explicit_lod && info.maxLod>=1 && std::isfinite(info.maxLod),
        clamp && info.minFilter==VK_FILTER_LINEAR && info.magFilter==VK_FILTER_LINEAR,
        explicit_lod && std::isfinite(info.maxLod) && info.maxLod>=9.f &&
            info.addressModeU==VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE && info.addressModeV==VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE &&
            info.minFilter==VK_FILTER_LINEAR && info.magFilter==VK_FILTER_LINEAR &&
            info.mipmapMode==VK_SAMPLER_MIPMAP_MODE_LINEAR};
OBSERVED
void PrivateCameraResources::destroy_sampler(VkSampler h) OBSERVE
    const auto s=m_samplers.find(h);
    if (s==m_samplers.end() || --s->second.references!=0) return;
    m_image_epoch=next();m_samplers.erase(s);
OBSERVED
bool PrivateCameraResources::sampler_current(VkSampler h,uint64_t generation) const {
    auto guard=lock();const auto s=m_samplers.find(h);
    return !m_failed && generation && s!=m_samplers.end() && s->second.generation==generation;
}
std::optional<PrivateCameraResources::ImageSlice> PrivateCameraResources::image_slice(VkImageView h) const try {
    return observed_image_slice(h,false);
} catch (...) { return {}; }
std::optional<PrivateCameraResources::ImageSlice> PrivateCameraResources::observed_image_slice(VkImageView h,bool observe) const try {
    std::scoped_lock guard(m_mutex);
    if (m_failed) return {};
    const auto v = m_views.find(h);
    if (v == m_views.end()) {
        for (const auto& [_, image]:m_private_images)
            if (image.slice.view==h && image.owner) return image.slice;
        return {};
    }
    if (!v->second.valid) return {};
    const auto i = m_images.find(v->second.info.image);
    if (i == m_images.end() || !i->second.valid || i->second.generation != v->second.image_generation) return {};
    const auto& range = v->second.info.subresourceRange;
    auto out = observed_image_slice(v->second.info.image, range,observe); if (!out) return {};
    out->view = h; out->view_generation = v->second.generation; out->format = v->second.info.format;
    out->components=v->second.info.components;
    return out;
} catch (...) { return {}; }
const PrivateCameraResources::ImageSlice* PrivateCameraResources::descriptor_image_slice(VkImageView h,uint64_t generation) const {
    // Used only while holding the resource lock. Epoch changes retire both
    // successful lookups and failures before the same view can be reused.
    const auto v=m_views.find(h);
    if(v==m_views.end() || !v->second.valid || v->second.generation!=generation) return nullptr;
    auto& view=v->second;
    if(view.slice_epoch!=m_image_epoch || !view.slice_epoch) {
        view.ordinary_slice=observed_image_slice(h,false);
        view.slice_epoch=m_image_epoch;
    }
    return view.ordinary_slice ? &*view.ordinary_slice : nullptr;
}
void PrivateCameraResources::render_pass(VkRenderPass h, const VkRenderPassCreateInfo& info) OBSERVE
    if (!h || m_render_passes.size() >= kObjects) { unsupported(); return; }
    RenderPass p; p.generation = next();
    p.valid = !info.pNext && !info.flags && info.attachmentCount <= 64 &&
        (!info.attachmentCount || info.pAttachments) && info.subpassCount && info.subpassCount <= 64 &&
        info.pSubpasses && info.dependencyCount <= 256 && (!info.dependencyCount || info.pDependencies);
    if (p.valid) {
        if (info.attachmentCount) p.attachments.assign(info.pAttachments, info.pAttachments + info.attachmentCount);
        if (info.dependencyCount) p.dependencies.assign(info.pDependencies, info.pDependencies + info.dependencyCount);
        for (uint32_t n{}; n < info.subpassCount; ++n) {
            const auto& s = info.pSubpasses[n]; Subpass sub;
            sub.plain=!s.pResolveAttachments && !s.inputAttachmentCount && !s.preserveAttachmentCount;
            sub.declared_colors=s.colorAttachmentCount;
            p.valid &= !s.flags && s.pipelineBindPoint == VK_PIPELINE_BIND_POINT_GRAPHICS &&
                s.colorAttachmentCount <= 64 && s.inputAttachmentCount <= 64 &&
                s.preserveAttachmentCount <= 64 && (!s.preserveAttachmentCount || s.pPreserveAttachments);
            const auto add = [&](const VkAttachmentReference* refs, uint32_t count, uint32_t role) {
                if (count && !refs) { p.valid = false; return; }
                if (count > 64) { p.valid = false; return; }
                for (uint32_t a{}; a < count; ++a) if (refs[a].attachment != VK_ATTACHMENT_UNUSED) {
                    if (refs[a].attachment >= p.attachments.size()) { p.valid = false; continue; }
                    sub.attachments.emplace_back(refs[a], role, role==Color ? a : UINT32_MAX);
                }
            };
            add(s.pColorAttachments, s.colorAttachmentCount, Color);
            if (s.pResolveAttachments) add(s.pResolveAttachments, s.colorAttachmentCount, Resolve);
            add(s.pInputAttachments, s.inputAttachmentCount, Input);
            if (s.pDepthStencilAttachment) add(s.pDepthStencilAttachment, 1, DepthStencil);
            if (s.pPreserveAttachments && s.preserveAttachmentCount <= 64) {
                for (uint32_t a{}; a < s.preserveAttachmentCount; ++a) {
                    const auto index = s.pPreserveAttachments[a];
                    if (index >= p.attachments.size()) {p.valid = false; continue;}
                    sub.attachments.emplace_back(VkAttachmentReference{index, VK_IMAGE_LAYOUT_UNDEFINED}, Preserve);
                }
            }
            p.subpasses.push_back(std::move(sub));
        }
    }
    m_render_passes[h] = std::move(p);
OBSERVED

std::optional<PrivateCameraResources::PlainGraphicsPass> PrivateCameraResources::plain_graphics_pass(
    VkRenderPass pass,uint64_t generation) const try {
    auto guard=lock();
    const auto found=m_render_passes.find(pass);
    if(m_failed || !generation || found==m_render_passes.end() || !found->second.valid ||
        found->second.generation!=generation || found->second.subpasses.size()!=1) return {};
    const auto& rp=found->second;const auto& sub=rp.subpasses.front();
    if(!sub.plain || !sub.declared_colors || sub.declared_colors>6 ||
        rp.attachments.size()!=sub.declared_colors+1 || sub.attachments.size()!=rp.attachments.size()) return {};
    PlainGraphicsPass desc{pass,generation,rp.attachments,{}, {},rp.dependencies};
    uint32_t used{};
    bool depth{};
    for(const auto& a:sub.attachments) {
        if(a.ref.attachment>=rp.attachments.size() || (used&(1u<<a.ref.attachment))) return {};
        used|=1u<<a.ref.attachment;
        if(a.role==Color && a.color_slot==desc.colors.size()) desc.colors.push_back(a.ref);
        else if(a.role==DepthStencil && !depth) {desc.depth=a.ref;depth=true;}
        else return {};
    }
    return depth && desc.colors.size()==sub.declared_colors ? std::optional(std::move(desc)) : std::nullopt;
} catch(...) {return {};}

std::optional<PrivateCameraResources::PlainGraphicsPass> PrivateCameraResources::pipeline_graphics_pass(
    VkPipeline pipeline,uint64_t generation) const try {
    auto guard=lock();
    const auto p=m_pipelines.find(pipeline);
    if(!generation || p==m_pipelines.end() || !p->second.valid || p->second.generation!=generation ||
        p->second.point!=VK_PIPELINE_BIND_POINT_GRAPHICS) return {};
    return plain_graphics_pass(p->second.graphics_pass,p->second.graphics_pass_generation);
} catch(...) {return {};}

std::optional<PrivateCameraResources::PackedWriterSource> PrivateCameraResources::packed_writer_source(VkPipeline native) const try {
    const auto guard=lock();
    const auto p=m_pipelines.find(native);
    if(m_failed || p==m_pipelines.end() || !p->second.scene_zone_writer_slots) return {};
    const auto gen=p->second.generation;
    const auto s=m_shaders.find(p->second.writer_fragment.first);
    if(s==m_shaders.end() || s->second.generation!=p->second.writer_fragment.second || !s->second.packed_writer_code) return {};
    auto pass=pipeline_graphics_pass(native,gen);
    if(!pass || (pass->colors.size()!=2 && pass->colors.size()!=5 && pass->colors.size()!=6)) return {};
    const auto slot=uint32_t(pass->colors.size()-1);
    if(!(p->second.scene_zone_writer_slots&(1u<<slot))) return {};
    return PackedWriterSource{gen,slot,s->first,std::move(*pass),s->second.packed_writer_code};
} catch(...) {return {};}

void PrivateCameraResources::destroy_render_pass(VkRenderPass h) OBSERVE
    m_render_passes.erase(h);
OBSERVED
void PrivateCameraResources::forget_framebuffer(VkFramebuffer h) {
    const auto it=m_framebuffers.find(h);
    if(it==m_framebuffers.end()) return;
    m_recent_framebuffers.erase(it->second.recent);
    m_framebuffers.erase(it);
}
void PrivateCameraResources::framebuffer(VkFramebuffer h, const VkFramebufferCreateInfo& info) OBSERVE
    if (!h) { unsupported(); return; }
    // A hit here establishes an attachment, not a draw or a completed store.
    // Also count views created independently of the target's default view.
    if(m_survey_bank.front().image && info.pAttachments && !(info.flags&VK_FRAMEBUFFER_CREATE_IMAGELESS_BIT)) {
        ++m_survey_framebuffers;
        for(uint32_t a=0;a<info.attachmentCount;++a) {
            const auto view=m_views.find(info.pAttachments[a]);
            if(view==m_views.end()) continue;
            for(unsigned slot=0;slot<m_survey_bank.size();++slot) {
                const auto& b=m_survey_bank[slot];
                if(view->second.info.image==reinterpret_cast<VkImage>(b.image) &&
                   view->second.image_generation==b.image_generation) m_survey_attachments|=1u<<slot;
            }
        }
    }
    Framebuffer f; f.generation = next(); f.render_pass = info.renderPass;
    f.width = info.width; f.height = info.height; f.layers = info.layers;
    const auto p = m_render_passes.find(info.renderPass);
    f.valid = !info.pNext && !info.flags && f.width && f.height && f.layers && info.attachmentCount <= 64 &&
        (!info.attachmentCount || info.pAttachments) && p != m_render_passes.end() && p->second.valid &&
        p->second.attachments.size() == info.attachmentCount;
    if (f.valid) {
        f.render_pass_generation = p->second.generation;
        for (uint32_t i{}; i < info.attachmentCount; ++i) {
            const auto v = m_views.find(info.pAttachments[i]);
            f.views.emplace_back(info.pAttachments[i], v == m_views.end() ? 0 : v->second.generation);
        }
    }
    forget_framebuffer(h);
    if(m_stock_sample_filter && (!f.valid || std::ranges::any_of(f.views,[](const auto& v){return !v.second;}))) {
        // An unknown or imageless framebuffer cannot prove a concrete store.
        return;
    }
    const auto capacity=m_stock_sample_filter ? kStockFramebuffers : kObjects;
    if(m_framebuffers.size()>=capacity) {
        if(!m_stock_sample_filter) { unsupported(); return; }
        // A chapter can build more than one cache of offscreen targets
        // before presenting again. Give live single-attachment WSI targets
        // another turn. Bound the walk even for a cache full of WSI aliases.
        for(unsigned n=0;n<64;++n) {
            const auto& oldest=m_framebuffers.at(m_recent_framebuffers.front());
            if(oldest.views.size()!=1) break;
            const auto [handle,generation]=oldest.views.front();
            const auto view=m_views.find(handle);
            if(view==m_views.end() || !view->second.valid || view->second.generation!=generation) break;
            const auto image=m_images.find(view->second.info.image);
            if(image==m_images.end() || !image->second.valid || !image->second.swapchain ||
                image->second.generation!=view->second.image_generation) break;
            m_recent_framebuffers.splice(m_recent_framebuffers.end(),m_recent_framebuffers,oldest.recent);
        }
        forget_framebuffer(m_recent_framebuffers.front());
    }
    f.recent=m_recent_framebuffers.insert(m_recent_framebuffers.end(),h);
    m_framebuffers.emplace(h,std::move(f));
OBSERVED
void PrivateCameraResources::destroy_framebuffer(VkFramebuffer h) OBSERVE
    forget_framebuffer(h);
OBSERVED
std::shared_ptr<const PrivateCameraResources::RenderPassScope> PrivateCameraResources::render_scope(
    VkFramebuffer framebuffer, VkRenderPass pass, uint32_t subpass, VkRect2D area, const char** failure, bool observe) const {
    if(failure) *failure=nullptr;
    const auto reject=[&](const char* reason)->std::shared_ptr<const RenderPassScope> {
        if(failure) *failure=reason;
        return {};
    };
    const auto f = m_framebuffers.find(framebuffer); const auto p = m_render_passes.find(pass);
    if(f==m_framebuffers.end() || !f->second.valid) return reject("parent-framebuffer-untracked-or-invalid");
    if(m_stock_sample_filter)
        m_recent_framebuffers.splice(m_recent_framebuffers.end(),m_recent_framebuffers,f->second.recent);
    if(p==m_render_passes.end() || !p->second.valid) return reject("parent-active-pass-untracked-or-invalid");
    const auto creation=m_render_passes.find(f->second.render_pass);
    if(creation==m_render_passes.end() || creation->second.generation!=f->second.render_pass_generation)
        return reject("parent-framebuffer-creation-pass-generation");
    if(f->second.render_pass!=pass) {
        // Detroit reuses an ordinary framebuffer for different load/store operations.
        // Compare its attachment wiring, but take all operations from the active pass.
        const auto& a=creation->second; const auto& b=p->second;
        if(!a.valid || a.subpasses.size()!=1 || b.subpasses.size()!=1 || !a.subpasses[0].plain || !b.subpasses[0].plain ||
            a.subpasses[0].declared_colors!=b.subpasses[0].declared_colors || a.attachments.size()!=b.attachments.size() ||
            a.dependencies.size()!=b.dependencies.size()) return reject("parent-incompatible-render-passes");
        for(size_t i=0;i<a.attachments.size();++i) {
            const auto& x=a.attachments[i]; const auto& y=b.attachments[i];
            if(x.format!=y.format || x.samples!=y.samples || x.flags!=y.flags) return reject("parent-incompatible-attachment");
        }
        const auto& ar=a.subpasses[0].attachments; const auto& br=b.subpasses[0].attachments;
        if(ar.size()!=br.size()) return reject("parent-incompatible-attachment-wiring");
        for(size_t i=0;i<ar.size();++i)
            if(ar[i].role!=br[i].role || ar[i].color_slot!=br[i].color_slot || ar[i].ref.attachment!=br[i].ref.attachment)
                return reject("parent-incompatible-attachment-wiring");
        for(size_t i=0;i<a.dependencies.size();++i) {
            const auto& x=a.dependencies[i]; const auto& y=b.dependencies[i];
            if(x.srcSubpass!=y.srcSubpass || x.dstSubpass!=y.dstSubpass || x.srcStageMask!=y.srcStageMask ||
                x.dstStageMask!=y.dstStageMask || x.srcAccessMask!=y.srcAccessMask || x.dstAccessMask!=y.dstAccessMask ||
                x.dependencyFlags!=y.dependencyFlags) return reject("parent-incompatible-dependencies");
        }
    }
    if (subpass >= p->second.subpasses.size() || !area.extent.width || !area.extent.height || area.offset.x < 0 || area.offset.y < 0 ||
        uint64_t(area.offset.x) + area.extent.width > f->second.width ||
        uint64_t(area.offset.y) + area.extent.height > f->second.height) return reject("parent-render-area-or-subpass");
    auto out = std::make_shared<RenderPassScope>();
    out->framebuffer = framebuffer; out->render_pass = pass; out->framebuffer_generation = f->second.generation;
    out->render_pass_generation = p->second.generation; out->subpass = subpass; out->area = area;
    out->single_subpass = p->second.subpasses.size()==1;
    out->dependencies = p->second.dependencies;
    for (const auto& [ref, role, color_slot] : p->second.subpasses[subpass].attachments) {
        const auto& [view, generation] = f->second.views.at(ref.attachment);
        const auto image = observed_image_slice(view,observe && role==Color);
        if (!image) {
            const auto v=m_views.find(view);
            if(v==m_views.end()) return reject("parent-attachment-view-untracked");
            const auto i=m_images.find(v->second.info.image);
            if(i==m_images.end()) return reject("parent-attachment-image-untracked");
            if(!i->second.valid || i->second.opaque_alias)
                return reject(i->second.invalid_reason ? i->second.invalid_reason : "parent-image-creation-unsupported");
            if(!v->second.valid || v->second.image_generation!=i->second.generation)
                return reject("parent-attachment-view-invalid-or-stale");
            if(!i->second.swapchain && !i->second.memory) return reject("parent-attachment-no-memory-binding");
            return reject("parent-attachment-storage-or-range-unresolved");
        }
        if (image->view_generation != generation) return reject("parent-attachment-view-generation");
        if (image->subresource.levelCount != 1 || image->subresource.layerCount < f->second.layers)
            return reject("parent-attachment-subresources");
        const auto& desc = p->second.attachments[ref.attachment];
        if (image->format != desc.format || image->samples != desc.samples ||
            image->extent.width < f->second.width || image->extent.height < f->second.height) return reject("parent-attachment-format-samples-or-extent");
        // Separate references may describe feedback reads and writes of the
        // same attachment. Preserve both instead of treating either as a copy.
        auto slice = *image; slice.subresource.layerCount = f->second.layers;
        out->has_opaque_alias |= slice.storage_format==VK_FORMAT_UNDEFINED;
        out->attachments.push_back({slice, ref.attachment, role, ref.layout, desc,color_slot});
    }
    return out;
}
namespace {
bool motion_slice(const PrivateCameraResources::ImageSlice& i, VkFormat format, VkImageAspectFlagBits aspect) {
    const auto& r=i.subresource;
    return i.image && i.allocation && i.memory_size && !i.swapchain && i.format==format &&
        i.storage_format==format && i.samples==VK_SAMPLE_COUNT_1_BIT &&
        (i.sharing==VK_SHARING_MODE_EXCLUSIVE || i.sharing==VK_SHARING_MODE_CONCURRENT) &&
        r.aspectMask==aspect && !r.baseMipLevel && r.levelCount==1 && !r.baseArrayLayer && r.layerCount==1;
}
bool same_motion_storage(const PrivateCameraResources::ImageSlice& a, const PrivateCameraResources::ImageSlice& b) {
    return a.image==b.image && a.image_generation==b.image_generation && a.allocation==b.allocation &&
        a.allocation_generation==b.allocation_generation && a.memory_offset==b.memory_offset &&
        a.memory_size==b.memory_size && a.extent.width==b.extent.width && a.extent.height==b.extent.height;
}
bool motion_alias(const PrivateCameraResources::ImageSlice& a, const PrivateCameraResources::ImageSlice& b) {
    return a.image==b.image || (a.allocation==b.allocation && a.allocation_generation==b.allocation_generation &&
        (a.memory_offset>=b.memory_offset ? a.memory_offset-b.memory_offset<b.memory_size :
            b.memory_offset-a.memory_offset<a.memory_size));
}
bool identity_swizzle(const VkComponentMapping& m) {
    return (m.r==VK_COMPONENT_SWIZZLE_IDENTITY || m.r==VK_COMPONENT_SWIZZLE_R) &&
        (m.g==VK_COMPONENT_SWIZZLE_IDENTITY || m.g==VK_COMPONENT_SWIZZLE_G) &&
        (m.b==VK_COMPONENT_SWIZZLE_IDENTITY || m.b==VK_COMPONENT_SWIZZLE_B) &&
        (m.a==VK_COMPONENT_SWIZZLE_IDENTITY || m.a==VK_COMPONENT_SWIZZLE_A);
}
}

std::optional<PrivateCameraResources::MotionBoundary> PrivateCameraResources::motion_boundary(
    VkCommandBuffer cb, const VkRenderPassBeginInfo& begin) const try {
    std::scoped_lock guard(m_mutex);
    const auto c=m_commands.find(cb);
    if(m_failed || c==m_commands.end() || !c->second.recording || c->second.level!=VK_COMMAND_BUFFER_LEVEL_PRIMARY ||
        c->second.inside_render_pass || c->second.conditional_scope_seen || c->second.order>UINT64_MAX-5 ||
        begin.sType!=VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO || begin.pNext || begin.clearValueCount) return {};
    const auto last=last_barrier(cb);
    constexpr auto stages=VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT|VK_PIPELINE_STAGE_VERTEX_INPUT_BIT|
        VK_PIPELINE_STAGE_VERTEX_SHADER_BIT|VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT|VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    if(!last || !last->declarations_complete || last->inside_render_pass || last->flags ||
        !last->buffers.empty() || !last->memory.empty() || last->images.size()!=1 ||
        last->source_stages!=stages || last->destination_stages!=stages) return {};
    const auto scope=render_scope(begin.framebuffer,begin.renderPass,0,begin.renderArea);
    if(!scope || !scope->single_subpass || scope->attachments.size()!=1 || !scope->dependencies.empty() ||
        m_render_passes.at(begin.renderPass).attachments.size()!=1) return {};
    const auto& a=scope->attachments.front();
    const auto& i=a.image;const auto& d=a.description;
    const auto& b=last->images.front();const auto& v=b.declaration;
    constexpr auto color=VK_ACCESS_COLOR_ATTACHMENT_READ_BIT|VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    constexpr auto usage=VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT|VK_IMAGE_USAGE_SAMPLED_BIT;
    if(a.index || a.color_slot || a.roles!=Color || a.layout!=VK_IMAGE_LAYOUT_GENERAL || d.flags ||
        d.initialLayout!=VK_IMAGE_LAYOUT_GENERAL || d.finalLayout!=VK_IMAGE_LAYOUT_GENERAL ||
        d.loadOp!=VK_ATTACHMENT_LOAD_OP_LOAD || d.storeOp!=VK_ATTACHMENT_STORE_OP_STORE ||
        !motion_slice(i,VK_FORMAT_R16G16_SFLOAT,VK_IMAGE_ASPECT_COLOR_BIT) || (i.usage&usage)!=usage ||
        begin.renderArea.offset.x || begin.renderArea.offset.y || begin.renderArea.extent.width!=i.extent.width ||
        begin.renderArea.extent.height!=i.extent.height || !b.resource ||
        !motion_slice(*b.resource,VK_FORMAT_R16G16_SFLOAT,VK_IMAGE_ASPECT_COLOR_BIT) ||
        !same_motion_storage(*b.resource,i) || v.pNext || v.image!=i.image ||
        v.srcAccessMask!=color || v.dstAccessMask!=(color|VK_ACCESS_SHADER_READ_BIT) ||
        v.oldLayout!=VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL || v.newLayout!=VK_IMAGE_LAYOUT_GENERAL ||
        v.srcQueueFamilyIndex!=VK_QUEUE_FAMILY_IGNORED || v.dstQueueFamilyIndex!=VK_QUEUE_FAMILY_IGNORED) return {};
    return MotionBoundary{c->second.generation,last->order,scope};
} catch(...) {return {};}

bool PrivateCameraResources::motion_program_bound(VkCommandBuffer cb) const {
    std::scoped_lock guard(m_mutex);
    const auto* p=bound_pipeline(cb,VK_PIPELINE_BIND_POINT_GRAPHICS);
    return p && p->motion_program==QuanticMotionShader::VelocityReprojection;
}

std::optional<PrivateCameraResources::ShaderImageAccess> PrivateCameraResources::motion_sample(VkCommandBuffer cb,
    const MotionBoundary& boundary,const RecordedCameraCommand::DrawArguments& draw) const try {
    std::scoped_lock guard(m_mutex);
    constexpr auto point=VK_PIPELINE_BIND_POINT_GRAPHICS;
    const auto c=m_commands.find(cb);const auto* p=bound_pipeline(cb,point);
    if(m_failed || !p || p->motion_program!=QuanticMotionShader::VelocityReprojection || c==m_commands.end() ||
        !c->second.recording || c->second.conditional_scope_seen || c->second.generation!=boundary.recording ||
        c->second.order!=boundary.order+4 || !boundary.scope || !c->second.render_scope ||
        draw.vertices!=3 || draw.instances!=1 || draw.first_vertex || draw.first_instance) return {};
    const auto& scope=*c->second.render_scope;
    if(scope.render_pass_generation!=boundary.scope->render_pass_generation ||
        scope.framebuffer_generation!=boundary.scope->framebuffer_generation || scope.subpass ||
        scope.attachments.size()!=1) return {};
    const auto& attachment=scope.attachments.front().image;
    const auto raster=c->second.display_raster.snapshot(p->display_raster);
    const auto images=shader_image_accesses(cb,point);
    const auto buffers=shader_buffer_accesses(cb,point);
    const auto set=bound_set(cb,point,0,false);
    if(!raster || !raster->covers_extent(attachment.extent) || !images || images->size()!=2 ||
        !buffers || buffers->size()!=3 || !set || set->bindings.size()!=5 || set->offsets.size()!=3) return {};
    for(const auto [binding,range]:std::array<std::pair<uint32_t,VkDeviceSize>,3>{{{52,96},{53,144},{54,4096}}}) {
        if(std::count_if(buffers->begin(),buffers->end(),[&](const auto& b) {
            return b.set==0 && b.binding==binding && !b.element && b.range==range && b.read_only &&
                !b.update_after_bind && b.descriptor_set==set->set &&
                (binding!=54 || b.camera_role==QuanticCameraBufferRole::PassCamera);
        })!=1 || std::count_if(set->bindings.begin(),set->bindings.end(),[&](const auto& b) {
            return b.binding==binding && b.descriptorType==VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC && b.descriptorCount==1;
        })!=1) return {};
    }
    const ShaderImageAccess* velocity{};
    for(const auto& i:*images) {
        if(i.set || i.element || !i.read_only || i.update_after_bind || i.descriptor_set!=set->set ||
            i.stages!=VK_SHADER_STAGE_FRAGMENT_BIT || i.type!=VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER ||
            !i.sampler || !sampler_current(i.sampler,i.sampler_generation) || !i.sampler_lod_zero || !i.sampler_nearest_clamp ||
            i.image.extent.width!=attachment.extent.width || i.image.extent.height!=attachment.extent.height) return {};
        if(i.binding==0) {
            if(velocity || i.layout!=VK_IMAGE_LAYOUT_GENERAL ||
                !motion_slice(i.image,VK_FORMAT_R16G16_SFLOAT,VK_IMAGE_ASPECT_COLOR_BIT) ||
                !identity_swizzle(i.image.components) || !same_motion_storage(i.image,attachment)) return {};
            velocity=&i;
        } else if(i.binding!=1 || i.layout!=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL ||
            !motion_slice(i.image,VK_FORMAT_D32_SFLOAT,VK_IMAGE_ASPECT_DEPTH_BIT) ||
            motion_alias(i.image,attachment)) return {};
    }
    return velocity ? std::optional(*velocity) : std::nullopt;
} catch(...) {return {};}

void PrivateCameraResources::begin_render_pass(VkCommandBuffer cb, const VkRenderPassBeginInfo& info,
    VkSubpassContents contents) OBSERVE
    const auto c = m_commands.find(cb); if (c == m_commands.end() || !c->second.recording) return;
    auto& command = c->second;
    if (command.inside_render_pass) { unsupported(); return; }
    command.inside_render_pass = true;
    if (info.clearValueCount > 64 || (info.clearValueCount && !info.pClearValues)) {unsupported(); return;}
    command.scope_failure=info.pNext ? "parent-render-pass-begin-extension" : nullptr;
    command.render_scope = info.pNext ? nullptr : render_scope(info.framebuffer, info.renderPass, 0, info.renderArea,&command.scope_failure,true);
    auto& hud=command.hud;
    if(hud.lens.pair) {
        const bool previous_strip=std::exchange(hud.strip,false);
        hud.active=false;
        if(command.render_scope && command.render_scope->single_subpass &&
            contents==VK_SUBPASS_CONTENTS_INLINE && !command.conditional_scope_seen &&
            command.render_scope->attachments.size()==2 && !info.renderArea.offset.x && !info.renderArea.offset.y) {
            const auto& a=command.render_scope->attachments;
            const auto& color=a[0].image;
            const auto size=info.renderArea.extent;
            if(a[0].roles==Color && a[1].roles==DepthStencil && !color.swapchain &&
                a[0].description.storeOp==VK_ATTACHMENT_STORE_OP_STORE) {
                if(color.image==hud.graded && color.image_generation==hud.generation &&
                    color.format==VK_FORMAT_R16G16B16A16_SFLOAT && !color.subresource.baseMipLevel &&
                    a[1].image.format==VK_FORMAT_D32_SFLOAT_S8_UINT &&
                    a[0].description.loadOp==VK_ATTACHMENT_LOAD_OP_LOAD &&
                    size.width==hud.size.width && size.height==hud.size.height) {
                    // Consume any deferred binds from the previous pass first.
                    // Only accept viewport/scissor commands set in this pass.
                    apply_stock_pipeline(command);
                    hud.active=true;
                    hud.prompt.begin(a[1].description,info);
                    hud.area=info.renderArea;
                    hud.raster={};
                    hud.strip=previous_strip;
                } else if(color.format==VK_FORMAT_R8G8B8A8_UNORM &&
                    size.width>=hud.size.width/2 && size.width<=hud.size.width &&
                    size.height>0 && size.height<=hud.size.height/4) {
                    // Never move the offscreen glyphs themselves.
                    hud.glyph={color.image,color.image_generation,size};
                    hud.strip=true;
                }
            }
        }
    }
    if (command.render_scope) {
        const auto bytes = sizeof(RenderPassScope) + command.render_scope->attachments.size() * sizeof(Attachment) +
            command.render_scope->dependencies.size() * sizeof(VkSubpassDependency);
        if (bytes > kRecordedBytes - m_recorded_bytes) { unsupported(); return; }
        m_recorded_bytes += bytes; command.camera_bytes += bytes;
    }
    RenderPassBoundary event; event.kind = RenderPassBoundary::Kind::Begin; event.after = command.render_scope;
    event.contents = contents;
    if (info.clearValueCount) event.clear_values.assign(info.pClearValues, info.pClearValues + info.clearValueCount);
    render_boundary(command, std::move(event));
OBSERVED
void PrivateCameraResources::next_subpass(VkCommandBuffer cb) OBSERVE
    const auto c = m_commands.find(cb); if (c == m_commands.end() || !c->second.recording) return;
    if (!c->second.inside_render_pass) {unsupported(); return;}
    auto& command = c->second; const auto prior = command.render_scope;
    command.hud.active=command.hud.strip=false;
    command.render_scope = prior ? render_scope(prior->framebuffer, prior->render_pass, prior->subpass + 1, prior->area,&command.scope_failure,true) : nullptr;
    if (command.render_scope && (command.render_scope->render_pass_generation != prior->render_pass_generation ||
        command.render_scope->framebuffer_generation != prior->framebuffer_generation)) command.render_scope.reset();
    if (command.render_scope) {
        const auto bytes = sizeof(RenderPassScope) + command.render_scope->attachments.size() * sizeof(Attachment) +
            command.render_scope->dependencies.size() * sizeof(VkSubpassDependency);
        if (bytes > kRecordedBytes - m_recorded_bytes) { unsupported(); return; }
        m_recorded_bytes += bytes; command.camera_bytes += bytes;
    }
    render_boundary(command, {0, RenderPassBoundary::Kind::Next, prior, command.render_scope});
OBSERVED
void PrivateCameraResources::end_render_pass(VkCommandBuffer cb) OBSERVE
    const auto c = m_commands.find(cb);
    if (c != m_commands.end() && c->second.recording) {
        auto& command = c->second;
        if (!command.inside_render_pass) {unsupported(); return;}
        render_boundary(command, {0, RenderPassBoundary::Kind::End, command.render_scope, nullptr});
        if(command.hud.active) command.hud.active=command.hud.strip=false;
        command.render_scope.reset(); command.inside_render_pass = false;
    }
OBSERVED
void PrivateCameraResources::memory(VkDeviceMemory h, const VkMemoryAllocateInfo& info, VkMemoryPropertyFlags properties) OBSERVE
    if (!h || m_memories.size() >= kObjects) { unsupported(); return; }
    free_memory(h);
    Memory m; m.generation = next(); m.size = info.allocationSize;
    m.valid = !info.pNext && info.allocationSize;
    if (info.pNext && info.allocationSize) {
        const auto* ext=static_cast<const VkBaseInStructure*>(info.pNext);
        if (ext->sType==VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO && !ext->pNext) {
            const auto& d=*static_cast<const VkMemoryDedicatedAllocateInfo*>(info.pNext);
            if (d.image && !d.buffer) {
                const auto i=m_images.find(d.image);
                if(i!=m_images.end() && i->second.valid) {
                    m.valid=true; m.dedicated_image=d.image; m.dedicated_generation=i->second.generation;
                }
            } else if (d.buffer && !d.image) {
                const auto b=m_buffers.find(d.buffer);
                if(b!=m_buffers.end() && b->second.valid) {
                    m.valid=true; m.dedicated_buffer=d.buffer; m.dedicated_generation=b->second.generation;
                }
            }
        }
    }
    m.properties=properties;
    m_memories.emplace(h,std::move(m));
OBSERVED
void PrivateCameraResources::unlink_mapping(Memory& memory) noexcept {
    if(memory.mapped_index==SIZE_MAX) return;
    auto& slot=m_mapped_memories[memory.mapped_index];
    slot=m_mapped_memories.back();
    slot.second->mapped_index=memory.mapped_index;
    m_mapped_memories.pop_back();
    memory.mapped_index=SIZE_MAX;
    memory.pointer=0;
}
void PrivateCameraResources::free_memory(VkDeviceMemory h) OBSERVE
    m_image_epoch=next();
    m_buffer_binding_epoch=m_image_epoch.load(std::memory_order_relaxed);
    invalidate_memory(h,0,VK_WHOLE_SIZE,"allocation-free");
    if(auto it=m_memories.find(h);it!=m_memories.end()) {
        unlink_mapping(it->second);
        m_memories.erase(it);
    }
    if(const auto words=m_material_fields.find(h);words!=m_material_fields.end()) {
        m_material_word_count-=words->second.size();m_material_fields.erase(words);
    }
    m_stock_matrix_watches.erase(h);
OBSERVED
void PrivateCameraResources::bind_memory(VkBuffer h, VkDeviceMemory memory, VkDeviceSize offset) OBSERVE
    const auto b = m_buffers.find(h); const auto m = m_memories.find(memory);
    if (b == m_buffers.end()) return;
    auto& out = b->second;
    if (!out.valid || out.memory || m == m_memories.end() || !m->second.valid || !interval(m->second.size, offset, out.size) ||
        m->second.dedicated_image || (m->second.dedicated_buffer && (offset || m->second.dedicated_buffer!=h ||
            m->second.dedicated_generation!=out.generation))) {
        m_buffer_binding_epoch=next();
        out.valid = false; return;
    }
    m_buffer_binding_epoch=next();
    out.memory = memory; out.memory_offset = offset; out.allocation_generation = m->second.generation;
    // The captured 48/64-byte materials use four rotating records and can be
    // uploaded before their first descriptor write. No other size is inferred.
    if(m_material_uploads && (out.size==4*48 || out.size==4*64) &&
        (out.usage&~VK_BUFFER_USAGE_TRANSFER_DST_BIT)==material_usage) {
        const auto stride=out.size/4;
        for(VkDeviceSize at{};at<out.size;at+=stride)
            if(const auto slice=buffer_slice(h,at,stride)) watch_material_record(*slice);
    }
    if ((out.size==PrivateDisplayVertexLayout::bytes || out.size==PrivateDepthFootprint::buffer_bytes) &&
        (out.usage & VK_BUFFER_USAGE_VERTEX_BUFFER_BIT)) {
        auto& candidates=m->second.display_vertex_candidates;
        if (candidates.size()<64) {
            watch_stock_mapping(m->second,offset,out.size);
            candidates.push_back(h);out.write_epoch=next();
        }
    }
OBSERVED
// The layer already holds this ledger across the driver call to exclude
// temporary selector maps. Other callers must still acquire it here.
void PrivateCameraResources::mapped(VkDeviceMemory h, VkDeviceSize offset, VkDeviceSize size, uintptr_t pointer,
    const Lock& held) try {
    const auto guard=held.owns_lock() && held.mutex()==&m_mutex ? Lock{} : lock();
    if(m_failed) return;
    const auto it = m_memories.find(h); if (it == m_memories.end()) return;
    auto& m = it->second;
    if (size == VK_WHOLE_SIZE && offset < m.size) size = m.size - offset;
    if (!pointer || !interval(m.size, offset, size) || size > UINTPTR_MAX - pointer) {
        invalidate_memory(h,0,VK_WHOLE_SIZE,"invalid-vulkan-map");
        m.valid=false;unlink_mapping(m);m_image_epoch=next();
        m_buffer_binding_epoch=m_image_epoch.load(std::memory_order_relaxed);return;
    }
    constexpr auto coherent=VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    // Keep only native viewport candidates across a valid coherent remap;
    // the stock submit path must prove their bytes in the new map epoch.
    if(!m_material_fields.empty()) invalidate_material_words(h,offset,size);
    if(m.snapshot_count || !m.display_vertex_candidates.empty() || !m_stock_matrix_watches.empty() ||
        !m_material_fields.empty())
        invalidate_memory(h,0,VK_WHOLE_SIZE,"vulkan-map",0,std::source_location::current(),
            m.valid && (m.properties&coherent)==coherent);
    m.map_offset = offset; m.map_size = size; m.pointer = pointer;
    if(m_filter_stock_writes) {
        if(m.snapshot_count) for(const auto& s:m_snapshots)
            if(s.memory==h) watch_stock_mapping(m,s.offset,s.bytes.size());
        for(const auto buffer:m.display_vertex_candidates) {
            const auto& b=m_buffers.at(buffer);
            watch_stock_mapping(m,b.memory_offset,b.size);
        }
    }
    if(m.mapped_index==SIZE_MAX) {
        m_mapped_memories.emplace_back(h,&m);
        m.mapped_index=m_mapped_memories.size()-1;
    }
    // A CPU map changes snapshot provenance, not an image's binding.
    m.map_generation=next();
OBSERVED
void PrivateCameraResources::before_unmap(VkDeviceMemory h,HostReader read,HostReader read_viewport,
    const Lock& held) try {
    const auto guard=held.owns_lock() && held.mutex()==&m_mutex ? Lock{} : lock();
    if(m_failed) return;
    const auto mi=m_memories.find(h);
    if(mi==m_memories.end()) return;
    if(read_viewport && !m_material_fields.empty()) sample_material_unmap(h,read_viewport);
    const auto& m=mi->second;
    if(read_viewport) if(const auto watch=m_stock_matrix_watches.find(h);watch!=m_stock_matrix_watches.end()) {
        for(auto& target:watch->second)
            target.map_epoch=read_generated_bytes(target.binding,target.bytes,read_viewport) ? m.map_generation : 0;
    }
    // The stock ledger can compare the exact B28 range when the dispatch
    // consumes it. Do not rescan a write-combined viewport table on every
    // unrelated map/unmap of the same large allocation.
    if(read_viewport && !m_stock_read_device && m.viewport_snapshots) for(auto& s:m_snapshots) {
        if(s.memory!=h || s.allocation!=m.generation || !s.native_viewport || !s.contents) continue;
        const BufferSlice range{s.buffer,h,s.buffer_generation,s.allocation,s.buffer_offset,s.bytes.size(),s.offset};
        const auto checked=s.stock_first ? range.viewport_pair(*s.stock_first) : std::optional{range};
        if(!checked) {s.contents=0;continue;}
        const auto result=compare_viewport_bytes(*checked,
            std::span(s.bytes).subspan(checked->offset-range.offset,checked->size),read_viewport);
        s.sealed_unmap=result==ViewportComparison::Match ? m.map_generation : 0;
        if(result==ViewportComparison::Changed) s.contents=0;
    }
    if(m.display_vertex_candidates.empty() || m.display_vertex_candidates.size()>64) return;
    constexpr auto required=VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    if (!read || !m.valid || !m.pointer || m.gpu_written || (m.properties & required)!=required) return;
    for (const auto handle:m.display_vertex_candidates) {
        m_display_vertices.erase(handle);
        const auto slice=buffer_slice(handle,0,m_buffers.at(handle).size);
        if (!slice || slice->allocation_generation!=m.generation || slice->memory_offset<m.map_offset ||
            !interval(m.map_size,slice->memory_offset-m.map_offset,slice->size)) continue;
        DisplayVertices publication{*slice,next()};
        publication.write_epoch=m_buffers.at(handle).write_epoch;
        if (read(m.pointer+slice->memory_offset-m.map_offset,publication.bytes.data(),size_t(slice->size)))
            m_display_vertices[handle]=std::make_shared<const DisplayVertices>(std::move(publication));
    }
OBSERVED
void PrivateCameraResources::unmapped(VkDeviceMemory h,const Lock& held) try {
    const auto guard=held.owns_lock() && held.mutex()==&m_mutex ? Lock{} : lock();
    if(m_failed) return;
    if(!m_material_fields.empty()) seal_material_unmap(h);
    if (const auto it=m_memories.find(h);it!=m_memories.end()) unlink_mapping(it->second);
OBSERVED

void PrivateCameraResources::watch_material_record(const BufferSlice& record) {
    const auto offsets=material_words(record.size);
    if(!m_material_uploads || !offsets[0] || record.offset%4) return;
    const auto buffer=m_buffers.find(record.buffer);
    const auto memory=m_memories.find(record.allocation);
    if(buffer==m_buffers.end() || memory==m_memories.end() ||
        (buffer->second.usage&~VK_BUFFER_USAGE_TRANSFER_DST_BIT)!=material_usage ||
        (memory->second.properties&host_coherent)!=host_coherent) return;
    for(const auto offset:offsets) if(offset && m_material_word_count<kMaterialWords) {
        auto word=record;word.offset+=offset;word.memory_offset+=offset;word.size=sizeof(uint32_t);
        auto& bank=m_material_fields[word.allocation];
        if(!bank.contains(word.memory_offset)) {
            bank.emplace(word.memory_offset,MaterialField{word,next()});
            ++m_material_word_count;
        }
    }
}

void PrivateCameraResources::invalidate_material_words(VkDeviceMemory memory,VkDeviceSize offset,VkDeviceSize bytes) {
    const auto bank=m_material_fields.find(memory);
    if(bank==m_material_fields.end() || !bytes) return;
    auto word=bank->second.lower_bound(offset>3 ? offset-3 : 0);
    uint64_t epoch{};
    for(;word!=bank->second.end() && (bytes==VK_WHOLE_SIZE || word->first<offset || word->first-offset<bytes);++word) {
        if(!epoch) epoch=next();
        word->second.version=epoch;word->second.publication=word->second.pending_map=0;
    }
}

void PrivateCameraResources::retire_material_words(VkDeviceMemory memory,VkBuffer buffer,VkDeviceSize offset,VkDeviceSize bytes) {
    const auto bank=m_material_fields.find(memory);
    if(bank==m_material_fields.end()) return;
    auto word=bank->second.lower_bound(offset);
    while(word!=bank->second.end() && word->first-offset<bytes) {
        if(word->second.slice.buffer==buffer) {word=bank->second.erase(word);--m_material_word_count;}
        else ++word;
    }
    if(bank->second.empty()) m_material_fields.erase(bank);
}

void PrivateCameraResources::sample_material_unmap(VkDeviceMemory memory,HostReader read) {
    if(!read) return;
    const auto bank=m_material_fields.find(memory);
    const auto mi=m_memories.find(memory);
    if(bank==m_material_fields.end() || mi==m_memories.end()) return;
    const auto& m=mi->second;
    if(!m.valid || !m.pointer || !m.map_generation || (m.properties&host_coherent)!=host_coherent) return;
    auto word=bank->second.lower_bound(m.map_offset);
    size_t sampled{};
    for(;word!=bank->second.end() && word->first-m.map_offset<m.map_size;++word) {
        auto& e=word->second;
        e.pending_map=0;
        if(!interval(m.map_size,word->first-m.map_offset,sizeof(e.value)) ||
            e.slice.allocation_generation!=m.generation || m.may_write(word->first,sizeof(e.value)) ||
            sampled>=kMaterialWordsPerUnmap) continue;
        ++sampled;
        if(read(m.pointer+word->first-m.map_offset,&e.value,sizeof(e.value))) e.pending_map=m.map_generation;
        else e.publication=0;
    }
}

void PrivateCameraResources::seal_material_unmap(VkDeviceMemory memory) {
    const auto bank=m_material_fields.find(memory);
    const auto mi=m_memories.find(memory);
    if(bank==m_material_fields.end() || mi==m_memories.end() || !mi->second.pointer) return;
    const auto& m=mi->second;
    uint64_t publication{};
    for(auto word=bank->second.lower_bound(m.map_offset);
        word!=bank->second.end() && word->first-m.map_offset<m.map_size;++word) {
        auto& e=word->second;
        if(e.pending_map!=m.map_generation || e.slice.allocation_generation!=m.generation) continue;
        if(!publication) publication=next();
        e.publication=publication;e.pending_map=0;e.native=false;e.caller_rva=0;
    }
}

const PrivateCameraResources::MaterialField* PrivateCameraResources::current_material_word(const BufferSlice& slice) const {
    const auto bank=m_material_fields.find(slice.allocation);
    const auto memory=m_memories.find(slice.allocation);
    if(bank==m_material_fields.end() || memory==m_memories.end() || !memory->second.valid ||
        memory->second.generation!=slice.allocation_generation ||
        memory->second.may_write(slice.memory_offset,slice.size)) return nullptr;
    const auto word=bank->second.find(slice.memory_offset);
    if(word==bank->second.end() || word->second.slice!=slice ||
        buffer_slice(slice.buffer,slice.offset,slice.size)!=std::optional(slice)) return nullptr;
    return &word->second;
}

bool PrivateCameraResources::read_material_word(const BufferSlice& slice,uint32_t& value,MaterialUploadWord& witness) const {
    const auto* word=current_material_word(slice);
    if(!word || !word->publication || word->pending_map) return false;
    value=word->value;
    witness={slice,word->publication,word->caller_rva,word->native};
    return true;
}

std::optional<PrivateCameraResources::NativeMaterialUpload> PrivateCameraResources::begin_material_upload(
    VkBuffer buffer,VkDeviceSize offset,VkDeviceSize bytes,uintptr_t pointer,uintptr_t caller_rva) try {
    auto guard=lock();
    const auto offsets=material_words(bytes);
    if(m_failed || !m_material_uploads || !offsets[0] || !caller_rva || offset%bytes) return {};
    const auto b=m_buffers.find(buffer);
    if(b==m_buffers.end() || b->second.size!=bytes*4 ||
        (b->second.usage&~VK_BUFFER_USAGE_TRANSFER_DST_BIT)!=material_usage) return {};
    const auto record=buffer_slice(buffer,offset,bytes);
    if(!record) return {};
    const auto mi=m_memories.find(record->allocation);
    if(mi==m_memories.end()) return {};
    const auto& m=mi->second;
    if(!m.valid || !m.pointer || !m.map_generation || (m.properties&host_coherent)!=host_coherent ||
        record->memory_offset<m.map_offset || !interval(m.map_size,record->memory_offset-m.map_offset,record->size) ||
        pointer!=m.pointer+record->memory_offset-m.map_offset) return {};
    watch_material_record(*record);
    invalidate_material_words(record->allocation,record->memory_offset,record->size);
    NativeMaterialUpload ticket{*record,m.map_generation,pointer,caller_rva};
    for(size_t n{};n<offsets.size() && offsets[n];++n) {
        auto word=*record;word.offset+=offsets[n];word.memory_offset+=offsets[n];word.size=sizeof(uint32_t);
        const auto* now=current_material_word(word);
        if(!now) return {};
        ticket.versions[n]=now->version;
    }
    return ticket;
} catch(...) {return {};}

std::optional<PrivateCameraResources::MaterialUploadValues> PrivateCameraResources::sample_material_upload(
    const NativeMaterialUpload& u,HostReader read) const try {
    auto guard=lock();
    if(m_failed || !read) return {};
    const auto mi=m_memories.find(u.record.allocation);
    if(mi==m_memories.end()) return {};
    const auto& m=mi->second;
    if(m.map_generation!=u.map_generation || !m.pointer || u.record.memory_offset<m.map_offset ||
        u.pointer!=m.pointer+u.record.memory_offset-m.map_offset) return {};
    MaterialUploadValues values{};
    const auto offsets=material_words(u.record.size);
    if(!offsets[0]) return {};
    for(size_t n{};n<offsets.size() && offsets[n];++n) {
        auto word=u.record;word.offset+=offsets[n];word.memory_offset+=offsets[n];word.size=sizeof(uint32_t);
        const auto* now=current_material_word(word);
        if(!now || now->version!=u.versions[n] ||
            !read_generated_bytes(word,std::as_writable_bytes(std::span(&values[n],1)),read)) return {};
    }
    return values;
} catch(...) {return {};}

void PrivateCameraResources::complete_material_upload(const NativeMaterialUpload& u,
    const MaterialUploadValues& values) OBSERVE
    const auto mi=m_memories.find(u.record.allocation);
    if(mi==m_memories.end() || mi->second.map_generation!=u.map_generation) return;
    const auto offsets=material_words(u.record.size);
    if(!offsets[0]) return;
    std::array<MaterialField*,material_upload_fields> words{};
    for(size_t n{};n<offsets.size() && offsets[n];++n) {
        auto word=u.record;word.offset+=offsets[n];word.memory_offset+=offsets[n];word.size=sizeof(uint32_t);
        const auto* now=current_material_word(word);
        if(!now || now->version!=u.versions[n]) return;
        words[n]=&m_material_fields.at(word.allocation).at(word.memory_offset);
    }
    const auto publication=next();
    for(size_t n{};n<words.size() && words[n];++n) {
        auto& word=*words[n];word.value=values[n];word.publication=publication;
        word.pending_map=0;word.native=true;word.caller_rva=u.caller_rva;
    }
OBSERVED

void PrivateCameraResources::invalidate_memory(VkDeviceMemory h,VkDeviceSize offset,VkDeviceSize size,const char* cause,
    uintptr_t actor,std::source_location site,bool remapping) {
    if(!remapping) invalidate_material_words(h,offset,size);
    if(const auto watches=m_stock_matrix_watches.find(h);watches!=m_stock_matrix_watches.end())
        for(auto& w:watches->second) {
            const auto begin=w.binding.memory_offset;
            if(size==VK_WHOLE_SIZE || (begin>=offset ? begin-offset<size : offset-begin<w.bytes.size())) w.map_epoch=0;
        }
    const auto mem=m_memories.find(h);
    if(mem==m_memories.end()) return;
    auto& m=mem->second;
    for (const auto handle:m.display_vertex_candidates) {
        auto& b=m_buffers.at(handle);
        if (size==VK_WHOLE_SIZE || (b.memory_offset>=offset ? b.memory_offset-offset<size : offset-b.memory_offset<b.size)) {
            b.write_epoch=next();m_display_vertices.erase(handle);
        }
    }
    if(!m.snapshot_count) return;
    for (auto s = m_snapshots.begin(); s != m_snapshots.end();) {
        const bool overlaps = size == VK_WHOLE_SIZE || (s->offset >= offset ? s->offset - offset < size : offset - s->offset < s->bytes.size());
        if(s->memory!=h || !overlaps) {++s;continue;}
        if(remapping && s->native_viewport && s->contents) {++s;continue;}
        if(m_viewport_trace && s->native_viewport) {
            constexpr size_t capacity=512;
            const Submission::ViewportRetirement retired{{s->buffer,h,s->buffer_generation,s->allocation,
                s->buffer_offset,s->bytes.size(),s->offset},s->contents,s->producer,offset,size,actor,cause,site};
            if(m_viewport_retirements.size()<capacity) m_viewport_retirements.push_back(retired);
            else m_viewport_retirements[m_viewport_retirement_cursor]=retired;
            m_viewport_retirement_cursor=(m_viewport_retirement_cursor+1)%capacity;
        }
        --m.snapshot_count;
        if(s->native_viewport) --m.viewport_snapshots;
        m_snapshot_bytes-=s->bytes.size();s=m_snapshots.erase(s);
    }
}
std::optional<PrivateCameraResources::DisplayVertexUpload> PrivateCameraResources::begin_vertex_upload(
    VkBuffer handle, uintptr_t pointer) const try {
    std::scoped_lock lock(m_mutex);
    if (m_failed || !pointer) return {};
    const auto b=m_buffers.find(handle);
    if (b==m_buffers.end() || !b->second.write_epoch ||
        (b->second.size!=PrivateDisplayVertexLayout::bytes && b->second.size!=PrivateDepthFootprint::buffer_bytes) ||
        !(b->second.usage & VK_BUFFER_USAGE_VERTEX_BUFFER_BIT)) return {};
    const auto slice=buffer_slice(handle,0,b->second.size);
    if (!slice) return {};
    const auto mi=m_memories.find(slice->allocation);
    if (mi==m_memories.end()) return {};
    const auto& m=mi->second;
    constexpr auto required=VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    if (!m.valid || !m.pointer || m.gpu_written || (m.properties & required)!=required ||
        slice->memory_offset<m.map_offset || !interval(m.map_size,slice->memory_offset-m.map_offset,slice->size) ||
        pointer!=m.pointer+slice->memory_offset-m.map_offset) return {};
    return DisplayVertexUpload{*slice,b->second.write_epoch,pointer};
} catch (...) {return {};}

bool PrivateCameraResources::complete_vertex_upload(const DisplayVertexUpload& upload,
    std::span<const std::byte> bytes) try {
    auto guard=lock();
    const auto current=begin_vertex_upload(upload.slice.buffer,upload.mapped_pointer);
    if (!current || current->slice!=upload.slice || current->write_epoch!=upload.write_epoch ||
        bytes.size()!=current->slice.size || m_display_vertices.contains(upload.slice.buffer)) return false;
    DisplayVertices publication{upload.slice,next()};
    std::copy(bytes.begin(),bytes.end(),publication.bytes.begin());
    publication.write_epoch=upload.write_epoch;publication.mapped_pointer=upload.mapped_pointer;publication.native_unmap=true;
    m_display_vertices[upload.slice.buffer]=std::make_shared<const DisplayVertices>(std::move(publication));
    return !m_failed;
} catch (...) {unsupported();return false;}
PrivateCameraResources::TaintChange PrivateCameraResources::Memory::taint(VkDeviceSize begin,VkDeviceSize bytes,uint64_t owner) {
    constexpr size_t limit=64;
    gpu_written=true;
    if(unknown_write) return TaintChange::Unchanged;
    if(!interval(size,begin,bytes)) {unknown_write=true;buffer_writes.clear();return TaintChange::Unbounded;}
    auto end=begin+bytes;
    auto& writes=owner ? live_writers[owner] : buffer_writes;
    const auto first=std::lower_bound(writes.begin(),writes.end(),begin,
        [](const auto& a,VkDeviceSize at){return a.end<at;});
    if(first!=writes.end() && first->begin<=end) {
        if(first->begin<=begin && end<=first->end) return TaintChange::Unchanged;
        begin=std::min(begin,first->begin);
        auto last=first;
        do {end=std::max(end,last->end);++last;} while(last!=writes.end() && last->begin<=end);
        *first={begin,end};writes.erase(std::next(first),last);
    } else if(writes.size()<limit) writes.insert(first,{begin,end});
    else if(owner) {
        // Never discard a possible GPU writer. Charge the smallest hole to
        // its neighbours rather than poisoning every unrelated suballocation.
        std::array<Write,limit+1> ranges;
        auto out=std::copy(writes.begin(),first,ranges.begin());
        *out++={begin,end};
        std::copy(first,writes.end(),out);
        size_t join=0;
        for(size_t n=1;n<limit;++n)
            if(ranges[n+1].begin-ranges[n].end<ranges[join+1].begin-ranges[join].end) join=n;
        ranges[join].end=ranges[join+1].end;
        std::copy_n(ranges.begin(),join+1,writes.begin());
        std::copy(ranges.begin()+join+2,ranges.end(),writes.begin()+join+1);
    } else {unknown_write=true;buffer_writes.clear();return TaintChange::IntervalBudget;}
    return TaintChange::Range;
}
const PrivateCameraResources::Memory::Write* PrivateCameraResources::Memory::overlapping_write(
    VkDeviceSize begin,VkDeviceSize bytes,uint64_t* owner) const noexcept {
    const auto find=[&](const auto& writes) -> const Write* {
        if(writes.empty() || writes.front().begin>=begin+bytes || writes.back().end<=begin) return nullptr;
        const auto at=std::lower_bound(writes.begin(),writes.end(),begin,
            [](const auto& a,VkDeviceSize x){return a.end<=x;});
        return at!=writes.end() && at->begin<begin+bytes ? &*at : nullptr;
    };
    if(owner) *owner=0;
    if(const auto* w=find(buffer_writes)) return w;
    for(const auto& [id,writes]:live_writers) if(const auto* w=find(writes)) {
        if(owner) *owner=id;
        return w;
    }
    return nullptr;
}
bool PrivateCameraResources::Memory::may_write(VkDeviceSize begin,VkDeviceSize bytes) const noexcept {
    if(!gpu_written) return false;
    if(unknown_write || !interval(size,begin,bytes)) return true;
    return overlapping_write(begin,bytes) ||
        std::ranges::any_of(image_aliases,[&](const auto& i) {return i.second.begin<begin+bytes && begin<i.second.end;});
}

void PrivateCameraResources::trace_write(MemoryTable::const_iterator allocation,
    VkDeviceSize begin,VkDeviceSize size,TaintChange change,uintptr_t resource,const WriteOrigin& origin,
    std::source_location site) {
    if(!m_viewport_trace || change==TaintChange::Unchanged || m_viewport_writes.size()>=8192 ||
        (!allocation->second.pointer && !(allocation->second.properties&VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT))) return;
    UploadWriteEvidence e;
    e.trace_available=true;e.allocation=allocation->first;e.generation=allocation->second.generation;
    e.write_begin=begin;e.write_bytes=size;e.cause=change;e.writer=resource;e.origin=origin;e.site=site;
    const auto n=m_viewport_writes.size();
    m_viewport_writes.push_back({e,++m_viewport_write_serial});
    if(origin.command && origin.recording) m_viewport_pending_writes.emplace(origin.recording,n);
}

void PrivateCameraResources::gpu_write(VkBuffer h, VkDeviceSize offset, VkDeviceSize size,
    VkCommandBuffer command,const WriteOrigin* source,std::source_location site) OBSERVE
    const auto it = m_buffers.find(h); if (it == m_buffers.end()) return;
    const auto& b = it->second;
    const auto allocation=m_memories.find(b.memory);
    const auto taint=[&](VkDeviceSize begin,VkDeviceSize bytes) {
        if(allocation==m_memories.end()) return;
        auto& m=allocation->second;
        const bool scoped=m_stock_sample_filter && !m_viewport_trace && b.valid && m.valid &&
            m.generation==b.allocation_generation && (m.properties&VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT);
        const auto change=m.taint(begin,bytes,scoped ? b.generation : 0);
        if(!m_viewport_trace || change==TaintChange::Unchanged) return;
        WriteOrigin o=source ? *source : WriteOrigin{.command=command,.kind="buffer-command"};
        if(!source && command) if(const auto r=m_commands.find(command);r!=m_commands.end()) o.recording=r->second.generation;
        trace_write(allocation,begin,bytes,change,reinterpret_cast<uintptr_t>(h),o,site);
    };
    // A recorded write can still execute after a later CPU upload. Unmap,
    // resetting a command pool, and a new frame never retire its footprint.
    if (offset >= b.size || (size != VK_WHOLE_SIZE && !interval(b.size, offset, size))) {
        taint(0,VK_WHOLE_SIZE);
        invalidate_memory(b.memory,0,VK_WHOLE_SIZE,"gpu-buffer-unbounded",reinterpret_cast<uintptr_t>(h),site);return;
    }
    const auto bytes=size==VK_WHOLE_SIZE ? b.size-offset : size;
    const auto begin=b.memory_offset+offset;
    taint(begin,bytes);
    invalidate_memory(b.memory,begin,bytes,source && source->kind ? source->kind : "gpu-buffer",
        reinterpret_cast<uintptr_t>(h),site);
OBSERVED
void PrivateCameraResources::gpu_memory(VkDeviceMemory memory) OBSERVE
    if(auto m=m_memories.find(memory);m!=m_memories.end()) {
        const auto change=m->second.taint(0,VK_WHOLE_SIZE);
        trace_write(m,0,VK_WHOLE_SIZE,change,0,WriteOrigin{.kind="allocation-taint"},std::source_location::current());
    }
    invalidate_memory(memory,0,VK_WHOLE_SIZE,"gpu-allocation");
OBSERVED
bool PrivateCameraResources::cpu_upload(const Upload& u,UploadRejection* rejection,UploadWriteEvidence* evidence) try {
    auto guard = lock();
    const auto reject=[&](UploadRejection reason){if(rejection) *rejection=reason;return false;};
    if(rejection) *rejection=UploadRejection::None;
    if(evidence) *evidence={};
    if (m_failed || !u.source || u.bytes.empty() || u.bytes.size() > 400 * 512) return reject(UploadRejection::InvalidSource);
    const auto bi = m_buffers.find(u.buffer); if (bi == m_buffers.end()) return reject(UploadRejection::UntrackedBuffer);
    const auto& b = bi->second;
    const auto mi = m_memories.find(b.memory); if (mi == m_memories.end()) return reject(UploadRejection::UntrackedMemory);
    const auto& m = mi->second;
    if (!b.valid || !m.valid || b.allocation_generation != m.generation ||
        !interval(b.size,u.offset,u.bytes.size())) return reject(UploadRejection::StaleSlice);
    const auto offset = b.memory_offset + u.offset;
    if(!m.pointer) return reject(UploadRejection::Unmapped);
    if (offset < m.map_offset || !interval(m.map_size, offset - m.map_offset, u.bytes.size()) ||
        u.mapped_pointer != m.pointer + offset - m.map_offset) return reject(UploadRejection::PointerMismatch);
    const bool hazard=u.native_viewport ? m.may_write(offset,u.bytes.size()) : m.gpu_written;
    std::optional<uint32_t> stock_first;
    // Some tables include many auxiliary viewports. A live image page on
    // one of those rows must not certify OR retire an unrelated applied pair.
    // Keep unknown writes and all actual buffer-write conflicts fail-closed.
    if(hazard && m_stock_sample_filter && u.native_viewport && !u.native_pass && !u.native_temporal &&
        !m.unknown_write && !m.unbounded_image_binding && !m.overlapping_write(offset,u.bytes.size()) &&
        !m.image_aliases.empty() && u.bytes.size()%400==0) {
        const auto& queued=u.native_viewport->owner;
        if(queued && queued->copy==u.source && queued->source && queued->source->bytes.size()==u.bytes.size() &&
            queued->source->members.size()<=256 && quantic_viewport_upload_matches(queued->source->bytes,u.bytes)) {
            for(const auto& row:queued->source->members) {
                if(row.auxiliary_camera || !row.packet || row.packet->stock_append_only ||
                    !row.packet->preparation || !row.packet->preparation->state.stock_bank) continue;
                if(stock_first || row.first>=u.bytes.size()/400 || row.unjittered()>=u.bytes.size()/400 ||
                    !std::equal(row.records.begin(),row.records.end(),queued->source->bytes.begin()+row.first*400)) {
                    stock_first.reset();break;
                }
                stock_first=row.first;
            }
            if(evidence) evidence->stock_first=stock_first;
            if(stock_first && m.may_write(offset+*stock_first*400,800)) stock_first.reset();
        }
    }
    if(hazard && !stock_first) {
        if(evidence && (m_viewport_trace || m_stock_sample_filter) && u.native_viewport) {
            evidence->allocation=b.memory;evidence->generation=m.generation;
            evidence->cause=m.unknown_write ? TaintChange::Unbounded : TaintChange::Range;
            if(!m_viewport_trace && !m.unknown_write) {
                // Stock keeps the hazard union, not an unbounded event log.
                if(const auto* w=m.overlapping_write(offset,u.bytes.size(),&evidence->origin.resource_generation)) {
                    evidence->write_begin=w->begin;evidence->write_bytes=w->end-w->begin;
                }
                if(!evidence->write_bytes) for(auto& [image,w]:mi->second.image_aliases) {
                    if(w.begin<offset+u.bytes.size() && offset<w.end) {
                        evidence->cause=TaintChange::ImageBinding;
                        evidence->write_begin=w.begin;evidence->write_bytes=w.end-w.begin;
                        evidence->writer=reinterpret_cast<uintptr_t>(image);
                        evidence->origin.resource_generation=w.generation;
                        evidence->image_binding=w.binding;
                        if(!w.lifetime) w.lifetime=std::make_shared<const uint64_t>(w.generation);
                        evidence->image_lifetime=w.lifetime;
                        break;
                    }
                }
            }
            for(const auto& t:m_viewport_writes) {
                const auto& w=t.evidence;
                if(w.allocation!=b.memory || w.generation!=m.generation) continue;
                if(m.unknown_write) {
                    if(w.cause==TaintChange::Range || w.cause==TaintChange::ImageBinding) continue;
                } else {
                    if(w.write_begin>=offset+u.bytes.size() || offset>=w.write_begin+w.write_bytes) continue;
                    if(w.cause==TaintChange::ImageBinding) {
                        const auto alias=m.image_aliases.find(reinterpret_cast<VkImage>(w.writer));
                        if(alias==m.image_aliases.end() || alias->second.generation!=w.origin.resource_generation) continue;
                    } else if(w.cause!=TaintChange::Range) continue;
                }
                *evidence=w;
                if(w.cause==TaintChange::ImageBinding)
                    evidence->image_binding=m.image_aliases.at(reinterpret_cast<VkImage>(w.writer)).binding;
                break;
            }
            evidence->begin=offset;evidence->bytes=u.bytes.size();
        }
        return reject(UploadRejection::GpuWrite);
    }
    invalidate_memory(b.memory,offset,u.bytes.size(),"cpu-publication",reinterpret_cast<uintptr_t>(u.buffer));
    if(m_stock_sample_filter && u.native_viewport) {
        // Adjacent stock eyes can overlap, but unrelated old ring slots must
        // not trigger unmap-time reads on the shared backing heap.
        if(m_stock_viewport_slots==1) retire_stock_viewport_uploads();
        else {
            if(u.native_viewport->owner && u.native_viewport->owner->source)
                retire_stock_viewport_uploads(u.native_viewport->owner->source->frame_scope);
            if(std::count_if(m_snapshots.begin(),m_snapshots.end(),[](const auto& s){return bool(s.native_viewport);})>=2) {
                const auto first=std::find_if(m_snapshots.begin(),m_snapshots.end(),[](const auto& s){return bool(s.native_viewport);});
                if(first->native_viewport->owner && first->native_viewport->owner->source)
                    retire_stock_viewport_uploads(first->native_viewport->owner->source->frame_scope);
                else retire_stock_viewport_uploads();
            }
        }
    }
    if (m_snapshots.size() >= kSnapshots || u.bytes.size() > kSnapshotBytes - m_snapshot_bytes) {
        unsupported();return reject(UploadRejection::Budget);
    }
    Snapshot s{b.memory,m.generation,next(),u.source,offset,{u.bytes.begin(),u.bytes.end()},
        u.native_pass,u.native_viewport,u.native_temporal,u.buffer,b.generation,u.offset,m.map_generation,0,stock_first};
    watch_stock_mapping(m,offset,u.bytes.size());
    m_snapshots.push_back(std::move(s)); m_snapshot_bytes += u.bytes.size();
    ++mi->second.snapshot_count;
    if(u.native_viewport) ++mi->second.viewport_snapshots;
    if(evidence && u.native_viewport && m_stock_sample_filter) {
        evidence->generation=m.generation;
        evidence->begin=offset;
    }
    return !m_failed;
} catch (...) { if(rejection) *rejection=UploadRejection::Budget;unsupported(); return false; }

std::optional<PrivateCameraResources::BufferSlice> PrivateCameraResources::source_slice(const Source& source) const {
    std::scoped_lock guard(m_mutex);
    if (m_failed || !source.generation.contents || !source.producer) return {};
    const auto slice=buffer_slice(source.buffer,source.offset,source.range);
    if (!slice || slice->buffer_generation!=source.generation.buffer ||
        slice->allocation_generation!=source.generation.allocation) return {};
    const auto map=m_memories.find(slice->allocation);
    if(map==m_memories.end()) return {};
    for (const auto& s:m_snapshots) if (s.memory==slice->allocation && s.allocation==slice->allocation_generation &&
        !s.stock_first && s.contents==source.generation.contents && s.producer==source.producer &&
        (!s.native_viewport || s.map_generation==map->second.map_generation) &&
        s.offset==slice->memory_offset && s.bytes.size()==slice->size) return slice;
    return {};
}

uintptr_t PrivateCameraResources::coherent_uniform_pointer(const BufferSlice& s,uint64_t map_generation) const {
    if(!s.size || s.size>max_scene_color_constants || !map_generation) return 0;
    const auto it=m_memories.find(s.allocation);
    if(it==m_memories.end()) return 0;
    const auto& m=it->second;
    constexpr auto flags=VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    if(!m.valid || !m.pointer || m.gpu_written || (m.properties&flags)!=flags ||
        m.generation!=s.allocation_generation || m.map_generation!=map_generation ||
        s.memory_offset<m.map_offset || !interval(m.map_size,s.memory_offset-m.map_offset,s.size)) return 0;
    return m.pointer+(s.memory_offset-m.map_offset);
}

void PrivateCameraResources::watch_stock_mapping(const Memory& m,VkDeviceSize offset,VkDeviceSize bytes) {
    if(!m_filter_stock_writes || !m.pointer) return;
    const auto begin=std::max(offset,m.map_offset);
    const auto end=std::min(offset+bytes,m.map_offset+m.map_size);
    if(begin>=end) return;
    const auto first=(m.pointer+(begin-m.map_offset))>>12;
    const auto last=(m.pointer+(end-m.map_offset)-1)>>12;
    for(auto page=first;page<=last;++page)
        if(!m_stock_write_pages.could_contain(page)) m_stock_write_pages.add(page);
}

void PrivateCameraResources::cpu_write_pointer(uintptr_t pointer,VkDeviceSize size,uintptr_t native_resource,
    std::source_location site,uintptr_t caller_rva,uint64_t viewport_copy) try {
    // Thousands of unrelated per-object maps race for this lock each frame.
    // Probe every touched page, not just the first. Larger/invalid writes and
    // hash collisions still go through the exact allocation and alias check.
    if(m_filter_stock_writes.load(std::memory_order_acquire) && pointer && size && size<=65536 && size<=UINTPTR_MAX-pointer) {
        const auto last=(pointer+size-1)>>12;
        auto page=pointer>>12;
        while(page<=last && !m_stock_write_pages.could_contain(page)) ++page;
        if(page>last) return;
    }
    auto guard=lock();
    if(m_failed) return;
    flat_recorder::Scope timing(flat_recorder::Phase::NativeMappedWrites);
    if (!pointer || !size || size>UINTPTR_MAX-pointer) { unsupported(); return; }
    for (const auto& [handle,mapped]:m_mapped_memories) {
        const auto& m=*mapped;
        if (!m.pointer || !m.map_size) continue;
        const auto first=std::max(pointer,m.pointer);
        const auto last=std::min(pointer+size,m.pointer+m.map_size);
        if(first>=last) continue;
        const auto begin=m.map_offset+first-m.pointer;
        const auto bytes=last-first;
        if(m_viewport_trace && native_resource) {
            constexpr size_t capacity=4096;
            const Submission::ViewportSubmitMiss::HostAccess event{handle,m.generation,m.map_generation,
                viewport_copy,begin,bytes,native_resource,caller_rva};
            if(m_native_map_history.size()<capacity) m_native_map_history.push_back(event);
            else m_native_map_history[m_native_map_cursor]=event;
            m_native_map_cursor=(m_native_map_cursor+1)%capacity;
        }
        invalidate_memory(handle,begin,bytes,"native-map",native_resource,site);
    }
OBSERVED

void PrivateCameraResources::commands(VkCommandPool pool, VkCommandBufferLevel level, std::span<const VkCommandBuffer> cs) OBSERVE
    if (!pool || cs.size() > kObjects - m_commands.size()) { unsupported(); return; }
    if(m_draw_journal) m_draw_window.allocated+=cs.size();
    for(auto c:cs) {
        if(const auto it=m_commands.find(c);it!=m_commands.end()) {
            auto& command=it->second;
            if(command.pool && command.pool!=pool) {
                auto& old=m_command_members.at(command.pool);
                old.erase(c);
                if(old.empty()) m_command_members.erase(command.pool);
            }
            clear_recording(command);
            m_commands.erase(it);
        }
        auto& command=m_commands[c];
        command.pool=pool;command.level=level;
        m_command_members[pool].insert(c);
    }
OBSERVED
void PrivateCameraResources::stock_sync_pool(VkCommandPool pool,VkQueueFlags flags) OBSERVE
    if(pool && (m_stock_sync_pools.contains(pool) || m_stock_sync_pools.size()<256)) m_stock_sync_pools[pool]=flags;
OBSERVED
void PrivateCameraResources::free_commands(std::span<const VkCommandBuffer> cs) OBSERVE
    for(auto c:cs) if(const auto it=m_commands.find(c);it!=m_commands.end()) {
        auto& members=m_command_members.at(it->second.pool);
        members.erase(c);
        if(members.empty()) m_command_members.erase(it->second.pool);
        clear_recording(it->second);
        m_commands.erase(it);
    }
OBSERVED
void PrivateCameraResources::clear_recording(Command& command) {
    retire_stock_binds(command);
    const auto& recorded=command.recorded();
    // Remember just a bounded size hint, never resources or pointers into
    // the frozen recording. Pool reset can be followed by another reset.
    if(m_stock_sample_filter && recorded.generation)
        command.stock_call_hint=static_cast<uint8_t>(std::min<size_t>(recorded.calls.size(),32));
    command.inherited_without_stock_depth=false;
    command.inherited_offscreen=false;
    command.deferred_framebuffer=command.requires_offscreen=false;
    command.depth_samples={};
    const auto release=[&](const CameraRecording& r,size_t bytes) {
        m_recorded_bytes-=bytes;
        m_recorded_calls-=r.calls.size()+r.executions.size()+r.barriers.size()+r.transfers.size()+
            r.render_passes.size()+r.buffer_writes.size()+r.image_mutations.size();
    };
    // The pool may reset a child before or after any of its parents. Its
    // immutable allocation remains charged until the last ledger owner goes.
    const auto drop_secondary=[&](const CameraRecording& r) {
        const auto it=m_secondary_charges.find(&r);
        if(it==m_secondary_charges.end() || !it->second.owners) {unsupported();return;}
        if(--it->second.owners==0) {
            release(r,it->second.bytes);
            m_secondary_charges.erase(it);
        }
    };
    for(const auto& edge:recorded.executions) if(edge.recording) drop_secondary(*edge.recording);
    if(command.level==VK_COMMAND_BUFFER_LEVEL_SECONDARY && command.cached_recording)
        drop_secondary(recorded);
    else release(recorded,command.camera_bytes);
    command.camera_recording={};command.camera_sources.clear();command.camera_bytes=command.secondary_bytes=0;
    command.render_scope.reset();
    command.inside_render_pass=command.conditional_scope_seen=command.replay_inheritance=false;
    command.replay_primary=command.reflection_seen=false;
    command.cached_recording.reset(); command.order=0; command.flags=0;
    command.inherited_pass={}; command.inherited_framebuffer={}; command.inherited_subpass=0;
    command.inherited_occlusion=VK_FALSE; command.inherited_query_flags=0;
    command.inherited_pass_generation=command.inherited_framebuffer_generation=0;
    command.next_packed_world_transaction=0;
    command.recording=command.executable=false;command.sets.clear();command.pipelines.clear();
    command.display_raster={};
    command.hud={};
    command.replay_raster={};command.index.reset();
    command.vertices.clear();
    command.cleared_for_begin=true;
}
void PrivateCameraResources::reset_command_pool(VkCommandPool p, bool destroyed) OBSERVE
    if(destroyed) m_stock_sync_pools.erase(p);
    const auto members=m_command_members.find(p);
    if(members==m_command_members.end()) return;
    for(auto handle:members->second) {
        const auto c=m_commands.find(handle);
        if(c==m_commands.end() || c->second.pool!=p) {unsupported();return;}
        clear_recording(c->second);
        if(destroyed) m_commands.erase(c);
    }
    if(destroyed) m_command_members.erase(members);
OBSERVED
void PrivateCameraResources::reset_command(VkCommandBuffer cb) try {
    // The stock journal's sealed CPU vectors can be large. Drop all
    // ledger references and charges atomically, but destroy the snapshot
    // after unlocking. Parents and pending submissions keep their own pins.
    std::shared_ptr<const CameraRecording> retired;
    auto guard=lock();
    if(m_failed) return;
    if (const auto c=m_commands.find(cb);c!=m_commands.end()) {
        if(m_stock_sample_filter && !m_viewport_trace && m_draw_journal && !m_retain_draw_submits &&
            !m_material_uploads && !m_skinning_only)
            retired=c->second.cached_recording;
        clear_recording(c->second); c->second.generation=next();
    }
OBSERVED
void PrivateCameraResources::begin(VkCommandBuffer c, VkResult result, const VkCommandBufferBeginInfo* info) OBSERVE
    const auto it = m_commands.find(c); if (it == m_commands.end()) return;
    // Explicit pool/command reset has already retired the recording and
    // its charges. Implicit reset on a new Begin still takes the full path.
    if(!it->second.cleared_for_begin) clear_recording(it->second);
    it->second.cleared_for_begin=false;
    it->second.generation = next(); it->second.recording = result == VK_SUCCESS;
    if(m_draw_journal && result==VK_SUCCESS) ++m_draw_window.begun;
    it->second.camera_recording.generation=it->second.generation;
    auto& command=it->second;
    if(command.recording && m_stock_sample_filter && !m_viewport_trace && c) {
        // Only Begin assigns a slot; a saturated probe uses the locked observer.
        auto* slot=bind_slot(c);
        if(slot && !slot->owner.load(std::memory_order_relaxed)) {
            slot->clear();
            command.stock_binds=slot;
            if(m_draw_journal &&
                !m_retain_draw_submits && !m_material_uploads && !m_skinning_only)
                slot->narrow=&command;
            slot->owner.store(c,std::memory_order_release);
        }
    }
    if (info) command.flags=info->flags;
    command.replay_primary=command.level==VK_COMMAND_BUFFER_LEVEL_PRIMARY && info &&
        info->sType==VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO && !info->pNext &&
        !(info->flags & ~(VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT | VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT));
    if (command.level==VK_COMMAND_BUFFER_LEVEL_SECONDARY && info && info->pInheritanceInfo &&
        info->pInheritanceInfo->pNext) command.conditional_scope_seen=true;
    if (command.level==VK_COMMAND_BUFFER_LEVEL_SECONDARY && info && !info->pNext &&
        (info->flags & VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT) && info->pInheritanceInfo && !info->pInheritanceInfo->pNext) {
        const auto& inherit=*info->pInheritanceInfo;
        command.replay_inheritance=info->sType==VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO &&
            inherit.sType==VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO && supported_query_inheritance(inherit) &&
            !(info->flags & ~(VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT |
                VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT | VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT));
        command.inherited_pass=inherit.renderPass; command.inherited_framebuffer=inherit.framebuffer;
        command.inherited_subpass=inherit.subpass;
        command.inherited_occlusion=inherit.occlusionQueryEnable; command.inherited_query_flags=inherit.queryFlags;
        if (const auto p=m_render_passes.find(inherit.renderPass);p!=m_render_passes.end() && p->second.valid) {
            command.inherited_pass_generation=p->second.generation;
            command.deferred_framebuffer=command.stock_binds && command.stock_binds->narrow &&
                !inherit.framebuffer && !p->second.attachments.empty() &&
                std::ranges::any_of(p->second.attachments,[](const auto& a) {
                    return a.format==VK_FORMAT_D32_SFLOAT_S8_UINT || a.format==VK_FORMAT_D32_SFLOAT ||
                        a.format==VK_FORMAT_D16_UNORM || a.format==VK_FORMAT_D24_UNORM_S8_UINT;
                });
            // execute() verifies this exact pass generation. Without a
            // D32/S8 attachment none of these reads can witness a stock eye.
            command.inherited_without_stock_depth=m_stock_sample_filter &&
                std::ranges::none_of(p->second.attachments,[](const auto& a) {
                    return a.format==VK_FORMAT_D32_SFLOAT_S8_UINT;
                });
        }
        if (const auto f=m_framebuffers.find(inherit.framebuffer);f!=m_framebuffers.end() && f->second.valid) {
            command.inherited_framebuffer_generation=f->second.generation;
            if(m_stock_sample_filter && !f->second.views.empty())
                command.inherited_offscreen=std::ranges::all_of(f->second.views,[&](const auto& pair) {
                    const auto view=m_views.find(pair.first);
                    if(view==m_views.end() || view->second.generation!=pair.second || !view->second.valid) return false;
                    const auto image=m_images.find(view->second.info.image);
                    return image!=m_images.end() && image->second.valid && !image->second.swapchain &&
                        image->second.generation==view->second.image_generation;
                });
            if(m_stock_sample_filter)
                m_recent_framebuffers.splice(m_recent_framebuffers.end(),m_recent_framebuffers,f->second.recent);
        }
    }
OBSERVED
void PrivateCameraResources::conditional_rendering(VkCommandBuffer cb) OBSERVE
    // The predicate value and inheritance aren't journaled. Retain no proof
    // from this recording, including commands issued after scope end.
    const auto c=m_commands.find(cb);
    if(c!=m_commands.end() && c->second.recording) c->second.conditional_scope_seen=true;
OBSERVED
void PrivateCameraResources::executed(VkCommandBuffer primary, std::span<const VkCommandBuffer> secondary) OBSERVE
    const auto p=m_commands.find(primary);
    if (p==m_commands.end() || !p->second.recording) return;
    if (p->second.level!=VK_COMMAND_BUFFER_LEVEL_PRIMARY || secondary.size()>4096) {unsupported();return;}
    auto& parent=p->second;
    for (const auto handle:secondary) {
        if (m_recorded_calls>=kRecordedCalls || parent.order==UINT64_MAX) {unsupported();return;}
        SecondaryExecution event; event.order=++parent.order; event.command=handle;
        constexpr size_t bytes=sizeof(SecondaryExecution);
        if (bytes>kRecordedBytes-m_recorded_bytes) {unsupported();return;}
        if (const auto c=m_commands.find(handle);c!=m_commands.end() && c->second.executable &&
            c->second.level==VK_COMMAND_BUFFER_LEVEL_SECONDARY) {
            auto& child=c->second;event.recording_generation=child.generation;
            // The recorder owns only the new edge. The submit walk below
            // still budgets the entire secondary each time it executes.
            event.recording=child.freeze_recording();
            auto charge=m_secondary_charges.try_emplace(event.recording.get(),SecondaryCharge{child.camera_bytes,1}).first;
            ++charge->second.owners;
            parent.secondary_bytes+=child.camera_bytes;
            if (child.flags & VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT) {
                const auto& scope=parent.render_scope;
                if (!parent.inside_render_pass) event.inheritance_failure="secondary-no-parent-pass";
                else if (!scope) event.inheritance_failure=parent.scope_failure ? parent.scope_failure : "secondary-unresolved-parent-attachments";
                else if (child.inherited_pass!=scope->render_pass) event.inheritance_failure="secondary-pass-handle";
                else if (child.inherited_pass_generation!=scope->render_pass_generation) event.inheritance_failure="secondary-pass-generation";
                else if (child.inherited_subpass!=scope->subpass) event.inheritance_failure="secondary-subpass";
                else if (child.inherited_framebuffer && (child.inherited_framebuffer!=scope->framebuffer ||
                    child.inherited_framebuffer_generation!=scope->framebuffer_generation)) event.inheritance_failure="secondary-framebuffer";
                else if(child.requires_offscreen && (scope->attachments.empty() ||
                    std::ranges::any_of(scope->attachments,[](const auto& a) {
                        return !a.image.image || !a.image.image_generation || a.image.swapchain;
                    }))) event.inheritance_failure="secondary-requires-offscreen";
                event.inheritance_complete=!event.inheritance_failure;
                if (event.inheritance_complete) event.inherited_scope=scope;
            } else {
                event.inheritance_complete=!parent.inside_render_pass;
                if(!event.inheritance_complete) event.inheritance_failure="secondary-missing-continue";
            }
        }
        parent.camera_recording.executions.push_back(std::move(event));++m_recorded_calls;
        parent.camera_bytes+=bytes;m_recorded_bytes+=bytes;
    }
    // Secondary execution does not preserve these primary command states.
    if(parent.stock_binds) parent.stock_binds->invalidate_bindings();
    parent.sets.clear(); parent.pipelines.clear(); parent.display_raster={}; parent.vertices.clear();
    parent.replay_raster={};parent.index.reset();
OBSERVED
void PrivateCameraResources::end(VkCommandBuffer c, VkResult result) try {
    // End is externally synchronized with recording, execution and reset of
    // this child. The slot pins its map node until End returns. No descriptor,
    // command map, recording charge or immutable submission is modified here.
    if(c && result==VK_SUCCESS && !m_failed.load(std::memory_order_acquire)) {
        auto* slot=bind_slot(c);
        if(slot && slot->owner.load(std::memory_order_acquire)==c && slot->narrow) {
            auto& cmd=*slot->narrow;
            if(cmd.level==VK_COMMAND_BUFFER_LEVEL_SECONDARY && cmd.recording && !cmd.inside_render_pass) {
                std::scoped_lock completed(m_completed_mutex);
                ++m_completed.ended;
                m_completed.indexed+=slot->elided_indexed;
                m_completed.readers+=slot->elided_readers;
                m_completed.writers+=slot->elided_writers;
                cmd.stock_binds=nullptr;
                slot->narrow=nullptr;
                cmd.recording=false;
                cmd.executable.store(true,std::memory_order_release);
                slot->owner.store(VK_NULL_HANDLE,std::memory_order_release);
                return;
            }
        }
    }
    auto guard=lock();
    if(m_failed) return;
    if (const auto it = m_commands.find(c); it != m_commands.end()) {
        retire_stock_binds(it->second);
        it->second.executable=it->second.recording && !it->second.inside_render_pass && result==VK_SUCCESS;it->second.recording=false;
        if(m_draw_journal && it->second.executable) ++m_draw_window.ended;
        if(!it->second.executable) clear_recording(it->second);
    }
OBSERVED
bool PrivateCameraResources::identical_observed_set_layouts(const SetLayoutIdentity& a,const SetLayoutIdentity& b) const {
    const auto left=m_layouts.find(a.first);
    if(!a.second || !b.second || left==m_layouts.end() ||
        left->second.generation!=a.second || !left->second.valid) return false;
    if(a==b) return true;
    const auto right=m_layouts.find(b.first);
    if(right==m_layouts.end() || right->second.generation!=b.second || !right->second.valid) return false;
    const auto& l=left->second;const auto& r=right->second;
    if(l.flags!=r.flags || l.bindings.size()!=r.bindings.size()) return false;
    const auto flags=[](const Layout& layout,uint32_t binding) {
        const auto it=layout.binding_flags.find(binding);
        return it==layout.binding_flags.end() ? VkDescriptorBindingFlags{} : it->second;
    };
    for(size_t i=0;i<l.bindings.size();++i) {
        const auto& x=l.bindings[i];const auto& y=r.bindings[i];
        if(x.binding!=y.binding || x.descriptorCount!=y.descriptorCount || x.descriptorType!=y.descriptorType ||
            x.stageFlags!=y.stageFlags || flags(l,x.binding)!=flags(r,y.binding)) return false;
    }
    return true;
}

bool PrivateCameraResources::observed_layout_compatible(VkPipelineLayout a,uint64_t a_generation,
    VkPipelineLayout b,uint64_t b_generation,uint32_t set) const {
    if(a==b) return a_generation && a_generation==b_generation;
    const auto left=m_pipeline_layouts.find(a),right=m_pipeline_layouts.find(b);
    if(left==m_pipeline_layouts.end() || right==m_pipeline_layouts.end() ||
        left->second.generation!=a_generation || right->second.generation!=b_generation) return false;
    const auto& l=left->second;const auto& r=right->second;
    // Only push-free, ordinary layouts have a complete definition here.
    if(!l.plain_draw || !r.plain_draw || set>=l.sets.size() || set>=r.sets.size()) return false;
    for(uint32_t i=0;i<=set;++i)
        if(!identical_observed_set_layouts(l.sets[i],r.sets[i])) return false;
    return true;
}

PrivateCameraResources::StockBinds* PrivateCameraResources::bind_slot(VkCommandBuffer cb) const noexcept {
    if(!m_bind_slots || !cb) return nullptr;
    // An arena of equally spaced handles can collide in both of a fixed
    // pair of buckets. Use independent high bits for the home and odd step.
    static_assert(std::tuple_size_v<BindSlots> == 1024);
    const auto hash=(uint64_t(reinterpret_cast<uintptr_t>(cb))>>4)*0x9e3779b97f4a7c15ull;
    const auto index=hash>>54;
    auto& home=(*m_bind_slots)[index];
    const auto owner=home.owner.load(std::memory_order_acquire);
    if(owner==cb) return &home;
    auto* available=owner ? nullptr : &home;
    const auto step=(hash>>44)|1ull;
    for(unsigned i=1;i<4;++i) {
        auto& slot=(*m_bind_slots)[(index+i*step)%m_bind_slots->size()];
        const auto held=slot.owner.load(std::memory_order_acquire);
        if(held==cb) return &slot;
        // A later owner must stay put after an earlier neighbour retires.
        if(!held && !available) available=&slot;
    }
    // A busy slot rather than nullptr selects immediate HUD recording.
    return available ? available : &home;
}
void PrivateCameraResources::retire_stock_binds(Command& command) noexcept {
    if(auto* slot=std::exchange(command.stock_binds,nullptr)) {
        m_draw_window.indexed_draws+=slot->elided_indexed;
        m_draw_window.indexed_pipelines+=slot->elided_indexed;
        m_draw_window.indexed_camera_inputs+=slot->elided_readers;
        m_draw_window.packed_writer_draws+=slot->elided_writers;
        slot->narrow=nullptr;
        slot->owner.store(VK_NULL_HANDLE,std::memory_order_release);
    }
}
void PrivateCameraResources::stock_vertices(VkCommandBuffer cb,uint32_t first,
    std::span<const VkBuffer> buffers,std::span<const VkDeviceSize> offsets) {
    auto* slot=bind_slot(cb);
    if(!cb || !slot || slot->owner.load(std::memory_order_acquire)!=cb || buffers.empty() ||
        buffers.size()!=offsets.size() || first>=32 || buffers.size()>32-first)
        return bind_vertices(cb,first,buffers,offsets);
    const auto ceiling=m_generation.load(std::memory_order_acquire);
    for(size_t n{};n<buffers.size();++n) {
        slot->vertices[first+n]={buffers[n],offsets[n],ceiling};
        slot->vertex_mask|=1u<<(first+n);
    }
}
void PrivateCameraResources::stock_bind(VkCommandBuffer cb,VkPipelineLayout pipeline,uint32_t first,
    std::span<const VkDescriptorSet> sets,std::span<const uint32_t> offsets,VkPipelineBindPoint point) {
    auto* slot=bind_slot(cb);
    const bool compute=point==VK_PIPELINE_BIND_POINT_COMPUTE;
    if(!cb || !slot || slot->owner.load(std::memory_order_acquire)!=cb ||
        (compute ? !slot->narrow : point!=VK_PIPELINE_BIND_POINT_GRAPHICS) ||
        sets.size()>slot->descriptors.front().sets.size() ||
        offsets.size()>slot->descriptors.front().offsets.size())
        return bind(cb,point,pipeline,first,sets,offsets);
    auto& count=compute ? slot->compute_count : slot->count;
    const std::span<StockBinds::Descriptors> descriptors=compute ?
        std::span<StockBinds::Descriptors>(slot->compute_descriptors) : std::span<StockBinds::Descriptors>(slot->descriptors);
    const auto ceiling=m_generation.load(std::memory_order_acquire);
    if(!compute && slot->narrow && count && !sets.empty()) {
        // An identical layout/range at the same generation disturbs the
        // same neighbours. Only the last set handles and offsets survive.
        const auto& previous=descriptors[count-1];
        if(previous.layout==pipeline && previous.first==first && previous.count==sets.size() &&
            previous.ceiling==ceiling) --count;
    }
    if(count==descriptors.size())
        return bind(cb,point,pipeline,first,sets,offsets);
    auto& b=descriptors[count++];
    b.ceiling=ceiling;
    b.layout=pipeline;b.first=first;b.count=uint32_t(sets.size());b.dynamic_count=uint32_t(offsets.size());
    std::copy(sets.begin(),sets.end(),b.sets.begin());
    std::copy(offsets.begin(),offsets.end(),b.offsets.begin());
}
void PrivateCameraResources::apply_stock_binds(Command& cmd,bool vertices) {
    auto& slot=*cmd.stock_binds;
    apply_stock_pipeline(cmd);
    // Vertex slots are independent; descriptor binds can disturb higher
    // sets, so replay those in order. Never resolve a replacement handle.
    for(auto mask=vertices ? slot.vertex_mask : 0u;mask;mask&=mask-1) {
        const uint32_t index=std::countr_zero(mask);
        const auto& v=slot.vertices[index];
        const auto b=m_buffers.find(v.buffer);
        if(b==m_buffers.end() || b->second.generation>v.ceiling || !b->second.valid ||
            v.offset>=b->second.size || !(b->second.usage&VK_BUFFER_USAGE_VERTEX_BUFFER_BIT))
            cmd.vertices.erase(index);
        else cmd.vertices[index]={v.buffer,b->second.generation,v.offset};
    }
    for(const auto& b:std::span(slot.descriptors).first(slot.count))
        bind_locked(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,b.layout,b.first,std::span(b.sets).first(b.count),
            std::span(b.offsets).first(b.dynamic_count),b.ceiling);
    slot.count=0;
    if(vertices) slot.vertex_mask=0;
}
void PrivateCameraResources::bind(VkCommandBuffer cb, VkPipelineBindPoint point, VkPipelineLayout pipeline,
    uint32_t first, std::span<const VkDescriptorSet> sets, std::span<const uint32_t> offsets) OBSERVE
    const auto ci = m_commands.find(cb); if (ci == m_commands.end() || !ci->second.recording) return;
    auto& cmd = ci->second;
    if(cmd.stock_binds && point==VK_PIPELINE_BIND_POINT_GRAPHICS) apply_stock_binds(cmd);
    if(cmd.stock_binds && point==VK_PIPELINE_BIND_POINT_COMPUTE) apply_stock_compute(cmd);
    bind_locked(cmd,point,pipeline,first,sets,offsets,UINT64_MAX);
OBSERVED
void PrivateCameraResources::bind_locked(Command& cmd,VkPipelineBindPoint point,VkPipelineLayout pipeline,
    uint32_t first,std::span<const VkDescriptorSet> sets,std::span<const uint32_t> offsets,uint64_t ceiling) {
    const auto discard=[&] {std::erase_if(cmd.sets,[&](const auto& entry){return entry.first.first==point;});};
    const auto p = m_pipeline_layouts.find(pipeline);
    if (p == m_pipeline_layouts.end() || p->second.generation>ceiling || sets.size() > 32 || first > 32 - sets.size() ||
        first + sets.size() > p->second.sets.size() || offsets.size() > 4096) { discard(); return; }
    if(sets.empty()) return;
    const auto end=first+static_cast<uint32_t>(sets.size());
    const auto compatible=[&](const Bound& old,uint32_t index) {
        return observed_layout_compatible(old.layout,old.layout_generation,pipeline,p->second.generation,index);
    };
    const auto poison=[&](const char* why,VkDescriptorSet attempted=VK_NULL_HANDLE) {
        return Bound{VK_NULL_HANDLE,0,p->second.generation,pipeline,{},why,attempted};
    };
    const auto reject_range=[&](const char* why) {
        for(uint32_t i=first;i<end;++i) cmd.sets[{point,i}]=poison(why,sets[i-first]);
    };
    // A higher set survives a lower rebind unless a replaced set's previous
    // layout was incompatible for that set number. Keep the old higher layout
    // identity: in particular it is not suddenly usable with the new layout.
    bool disturb_higher=false;
    for(uint32_t i=first;i<end && !disturb_higher;++i) {
        const auto old=cmd.sets.find({point,i});
        disturb_higher=old!=cmd.sets.end() && !compatible(old->second,i);
    }
    for(auto& [key,old]:cmd.sets) if(key.first==point) {
        const auto i=key.second;
        if((i<first && !compatible(old,i)) || (i>=end && disturb_higher)) {
            // Vulkan associates a disturbed (poison) set with the disturbing
            // layout. A later rebind must not treat it as never bound.
            old=poison(i<first ? "set-disturbed-by-higher-incompatible-bind" : "set-disturbed-by-lower-incompatible-bind");
        }
    }
    size_t consumed{};
    for (size_t i = 0; i < sets.size(); ++i) {
        const auto key = std::pair(point, first + static_cast<uint32_t>(i));
        const auto s = m_sets.find(sets[i]);
        const auto* l = s == m_sets.end() ? nullptr : set_layout(s->second);
        if(s==m_sets.end()) {reject_range("bind-set-allocation-untracked");return;}
        if(!l) {reject_range("bind-set-layout-untracked");return;}
        // set_layout already validated this allocation and generation.
        const SetLayoutIdentity actual{s->second.layout,s->second.layout_generation};
        if(!l->valid || (p->second.sets[first+i]!=actual &&
            !identical_observed_set_layouts(p->second.sets[first+i],actual))) {
            reject_range("bind-set-layout-mismatch");return;
        }
        const size_t n=l->dynamic_offsets;
        if (n > offsets.size() - consumed) { reject_range("bind-set-offsets-short"); return; }
        auto& bound=cmd.sets[key];
        bound.set=sets[i];
        // A new allocation or ordinary write invalidates a queued bind.
        // Keep the handle for conservative storage-write invalidation, but
        // never let the changed set serve as evidence. UAB keeps its ID.
        bound.set_generation=s->second.binding_generation<=ceiling ? s->second.binding_generation : 0;
        bound.layout_generation=p->second.generation;
        bound.layout=pipeline;
        bound.failure=nullptr;
        bound.attempted_set=VK_NULL_HANDLE;
        if(n) bound.offsets.assign(offsets.begin()+consumed,offsets.begin()+consumed+n);
        else bound.offsets.clear();
        consumed += n;
    }
    if (consumed != offsets.size()) reject_range("bind-set-offsets-extra");
}
void PrivateCameraResources::potential_shader_writes(VkCommandBuffer cb, VkPipelineBindPoint point,const Lock& held) try {
    const auto guard=held.owns_lock() && held.mutex()==&m_mutex ? Lock{} : lock();
    if(m_failed) return;
    potential_shader_writes_locked(cb,point);
OBSERVED
void PrivateCameraResources::potential_shader_writes_locked(VkCommandBuffer cb,VkPipelineBindPoint point) {
    if(m_skinning_only) return; // GPU readback, not CPU provenance.
    flat_recorder::Scope timing(flat_recorder::Phase::ShaderWrites);
    const auto ci = m_commands.find(cb); if (ci == m_commands.end()) return;
    if(point==VK_PIPELINE_BIND_POINT_COMPUTE && ci->second.stock_binds) apply_stock_compute(ci->second);
    const auto* pipeline=bound_pipeline(cb,point);
    if(pipeline && pipeline->attachment_writes_only) return;
    for (const auto& [key, bound] : ci->second.sets) {
        if (key.first != point) continue;
        const auto s = m_sets.find(bound.set); if (s == m_sets.end()) continue;
        auto& set = s->second;
        if(set.storage_buffer_bindings.empty()) continue;
        const bool reflected=pipeline && observed_layout_compatible(bound.layout,bound.layout_generation,
            pipeline->layout,pipeline->layout_generation,key.second);
        const uint64_t program=reflected ? pipeline->generation : 0;
        const uint32_t index=reflected ? key.second : 0;
        const uint32_t set_index=key.second;
        const auto* layout=reflected ? set_layout(set) : nullptr;
        const auto buffer_epoch=m_buffer_binding_epoch.load(std::memory_order_relaxed);
        // GPU taint is monotonic for each allocation lifetime: after the
        // first walk neither CPU snapshots nor vertex uploads can appear in
        // the invalidated ranges. Writes, layout changes and buffer ABA miss.
        if(std::ranges::any_of(set.taint_stamps,[&](const auto& stamp) {
            return stamp.contents==set.generation && stamp.buffer_epoch==buffer_epoch &&
                stamp.pipeline==program && stamp.index==index;
        })) {
            if(m_draw_journal) ++m_draw_window.storage_taint_reuses;
            continue;
        }
        if(m_draw_journal) ++m_draw_window.storage_taint_walks;
        // Walk only bindings that have held a storage buffer. put_element is
        // shared by writes and copies; recheck elements in case of overwrite.
        for (const auto binding : set.storage_buffer_bindings) {
            const QuanticShaderContract::Resource* resource{};
            if (reflected) {
                const auto found = std::find_if(pipeline->resources.begin(), pipeline->resources.end(),
                    [&](const auto& r) { return r.set == key.second && r.binding == binding; });
                if (found == pipeline->resources.end()) continue;
                resource = &*found;
            }
            if (resource && resource->type==VK_DESCRIPTOR_TYPE_STORAGE_BUFFER && resource->read_only &&
                (resource->runtime_array || (layout && std::ranges::any_of(layout->bindings,[&](const auto& b) {
                    return b.binding==binding && b.descriptorCount<=resource->count;
                })))) continue;
            const auto flag=layout ? layout->binding_flags.find(binding) : decltype(layout->binding_flags)::const_iterator{};
            const bool fixed_storage_range=layout && (flag==layout->binding_flags.end() || !flag->second) &&
                resource && resource->type==VK_DESCRIPTOR_TYPE_STORAGE_BUFFER && !resource->read_only;
            if(!set.elements.visit_binding(binding,[&](auto key,const Element& e) {
                if (!e.initialized || (e.type != VK_DESCRIPTOR_TYPE_STORAGE_BUFFER &&
                    e.type != VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC)) return true;
                if (resource && resource->type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER && resource->read_only &&
                    key.second < resource->count) return true;
                // A reflected, fixed storage descriptor can write only its
                // bound range, not the adjacent uploads in the backing buffer.
                const auto slice=fixed_storage_range && e.type==VK_DESCRIPTOR_TYPE_STORAGE_BUFFER ?
                    buffer_slice(e.buffer.buffer,e.buffer.offset,e.buffer.range) : std::nullopt;
                const bool exact=slice && slice->buffer_generation==e.buffer_generation;
                const auto offset=exact ? slice->offset : VkDeviceSize{};
                const auto size=exact ? slice->size : VK_WHOLE_SIZE;
                if(m_viewport_trace) {
                    const auto stages=resource ? pipeline->resource_stages.at({set_index,binding}) : VkShaderStageFlags{};
                    const auto stage=std::countr_zero(static_cast<uint32_t>(stages));
                    const WriteOrigin origin{cb,ci->second.generation,ci->second.order+1,
                        pipeline && stage<pipeline->shader_digest_prefixes.size() ? pipeline->shader_digest_prefixes[stage] : 0,
                        set_index,binding,key.second,resource && !resource->read_only ? "reflected-storage" : "conservative-storage"};
                    gpu_write(e.buffer.buffer,offset,size,cb,&origin);
                } else gpu_write(e.buffer.buffer,offset,size);
                return !m_failed;
            })) return;
        }
        set.taint_stamps[set.next_taint_stamp]={set.generation,buffer_epoch,program,index};
        set.next_taint_stamp=(set.next_taint_stamp+1)%set.taint_stamps.size();
    }
}

std::vector<PrivateCameraResources::CameraSource> PrivateCameraResources::camera_sources(
    VkCommandBuffer cb,VkPipelineBindPoint point) const try {
    std::scoped_lock guard(m_mutex);std::vector<CameraSource> result;
    if(m_failed) return result;
    const auto* pipeline=bound_pipeline(cb,point);if(!pipeline) return result;
    for(const auto& camera:pipeline->cameras) {
        if(camera.role==QuanticCameraBufferRole::GeneratedMatrices) continue; // GPU output is NOT a CPU camera block
        const auto access=std::find_if(pipeline->resources.begin(),pipeline->resources.end(),[&](const auto& r){
            return r.set==camera.set && r.binding==camera.binding;
        });
        if(access==pipeline->resources.end() || !access->read_only) continue;
        auto source=resolve(cb,point,camera.set,camera.binding,0);
        if(!source || source->pipeline_layout!=pipeline->layout || source->pipeline_layout_generation!=pipeline->layout_generation) continue;
        if(camera.role==QuanticCameraBufferRole::PassCamera && !source->native_pass) continue;
        if(camera.role==QuanticCameraBufferRole::ViewportInput && !source->native_viewport) continue;
        result.push_back({camera,std::move(*source),m_commands.at(cb).pipelines.at(point).first,pipeline->generation});
    }
    return result;
} catch(...) { return {}; }

std::optional<std::vector<PrivateCameraResources::ShaderBufferAccess>> PrivateCameraResources::shader_buffer_accesses(
    VkCommandBuffer cb,VkPipelineBindPoint point,ShaderBufferRejection* rejection,
    std::optional<RecordedCameraCommand::ZoneBinding>* position_table,
    std::optional<RecordedCameraCommand::ZoneBinding>* tangent_table,bool defer_depth_alpha,
    BufferObservation observation) const {
    const auto c=m_commands.find(cb);
    if(c==m_commands.end()) return {};
    const auto* pipeline=bound_pipeline(c->second,point);if(!pipeline) return {};
    return resolved_buffer_accesses(c->second,*pipeline,rejection,position_table,tangent_table,defer_depth_alpha,observation);
}

// Inputs are valid only for this locked call. The descriptor contents and
// dynamic offsets still come from the command after its ordered bind flush.
std::optional<std::vector<PrivateCameraResources::ShaderBufferAccess>> PrivateCameraResources::resolved_buffer_accesses(
    const Command& command,const Pipeline& resolved,ShaderBufferRejection* rejection,
    std::optional<RecordedCameraCommand::ZoneBinding>* position_table,
    std::optional<RecordedCameraCommand::ZoneBinding>* tangent_table,bool defer_depth_alpha,
    BufferObservation observation) const {
    flat_recorder::Scope timing(flat_recorder::Phase::ShaderBuffers);
    const auto* pipeline=&resolved;
    const auto point=resolved.point;
    std::vector<ShaderBufferAccess> result;
    // The stock position reader normally consumes B52 and B24. The
    // position/tangent tables are resolved later from the actual lanes.
    const bool lab=observation==BufferObservation::StockMatrixConsumer &&
        stock_display_launch.load(std::memory_order_relaxed)==StockDisplayLaunch::Geometry;
    const auto reader=lab && pipeline->indexed_matrix_reader ?
        stock_reader(pipeline->shader_digest_prefixes[0]) : StockReader::Unknown;
    if(observation==BufferObservation::StockMatrixConsumer) result.reserve(lab ? 3 : 2);
    // Large arrays can name different slices of the same arena. These
    // pointers are local to the locked walk, never reused across a mutation.
    VkBuffer previous_buffer{};
    const Buffer* buffer{};
    VkDeviceMemory previous_memory{};
    const Memory* memory{};
    // A single locked resource walk often resolves several consecutive
    // bindings on the same set. Never cache a set across calls or writes.
    auto bound=command.sets.end();
    auto si=m_sets.end();
    const Layout* layout{};
    for(const auto& resource:pipeline->resources) {
        if(!buffer_type(static_cast<VkDescriptorType>(resource.type))) continue;
        if(resource.read_only && observation!=BufferObservation::Full) {
            const auto set=resource.set, binding=resource.binding;
            if(observation!=BufferObservation::StockMatrixConsumer ||
                !((!set && binding==52) || (lab && set==2 && binding==53) || (set==1 && (binding==24 ||
                    (binding==39 && position_table) || (binding==40 && tangent_table))))) continue;
        }
        if(defer_depth_alpha && resource.set==1 && resource.binding==34) continue;
        const auto reject=[&](const char* reason,uint32_t element=UINT32_MAX) {
            if(rejection) {
                const auto stage=pipeline->resource_stages.at({resource.set,resource.binding});
                const auto index=std::countr_zero(static_cast<uint32_t>(stage));
                *rejection={reason,resource.set,resource.binding,element,stage,
                    index<pipeline->shader_digest_prefixes.size() ? pipeline->shader_digest_prefixes[index] : 0};
            }
            return std::nullopt;
        };
        if(bound==command.sets.end() || bound->first.second!=resource.set) {
            bound=command.sets.find({point,resource.set});
            if(bound==command.sets.end()) return reject("unbound-set");
            if(!bound->second.set) {
                reject(bound->second.failure ? bound->second.failure : "disturbed-set");
                if(rejection && bound->second.attempted_set) {
                    rejection->requested_set=bound->second.attempted_set;
                    if(const auto layout=m_pipeline_layouts.find(pipeline->layout);layout!=m_pipeline_layouts.end() &&
                        layout->second.generation==pipeline->layout_generation && resource.set<layout->second.sets.size())
                        rejection->expected_layout=layout->second.sets[resource.set].first;
                }
                return {};
            }
            if(!observed_layout_compatible(bound->second.layout,bound->second.layout_generation,
                pipeline->layout,pipeline->layout_generation,resource.set))
                return reject("pipeline-layout-mismatch");
            si=m_sets.find(bound->second.set);
            if(si==m_sets.end()) return reject("untracked-set");
            if(si->second.binding_generation!=bound->second.set_generation) return reject("stale-set-binding");
            layout=set_layout(si->second);if(!layout) return reject("untracked-set-layout");
        }
        const auto fast=resource.binding<layout->fast_index.size() ? layout->fast_index[resource.binding] : 0;
        const auto lb=fast ? layout->bindings.begin()+(fast-1) :
            std::find_if(layout->bindings.begin(),layout->bindings.end(),[&](const auto& b){return b.binding==resource.binding;});
        if(lb==layout->bindings.end() || !lb->descriptorCount || resource.count>lb->descriptorCount)
            return reject("descriptor-layout-range");
        const auto count=resource.runtime_array ? lb->descriptorCount : resource.count;
        const auto stages=pipeline->resource_stages.at({resource.set,resource.binding});
        const auto flags=fast ? layout->binding_flags.end() : layout->binding_flags.find(resource.binding);
        const bool update_after_bind=fast ? (layout->fast_uab & (uint64_t{1}<<resource.binding))!=0 :
            flags!=layout->binding_flags.end() && (flags->second & VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT);
        auto* deferred=resource.binding==39 ? position_table :
            resource.binding==40 && (pipeline->indexed_tangent_table || stock_normal_words(reader)) ? tangent_table : nullptr;
        if(deferred && (pipeline->indexed_position_table || reader!=StockReader::Unknown) &&
            layout->observes_position_slot(resource.binding) &&
            resource.set==1 && resource.runtime_array && resource.read_only &&
            resource.type==VK_DESCRIPTOR_TYPE_STORAGE_BUFFER && lb->descriptorType==resource.type &&
            stages==VK_SHADER_STAGE_VERTEX_BIT && update_after_bind) {
            *deferred=RecordedCameraCommand::ZoneBinding{bound->second.set,si->second.binding_generation,0,count};
            continue;
        }
        const bool is_dynamic=dynamic(lb->descriptorType);
        size_t dynamic_base{};
        if(is_dynamic && fast) dynamic_base=layout->fast_dynamic_base[resource.binding];
        else if(is_dynamic) for(const auto& slot:layout->bindings) {
            if(slot.binding>=resource.binding) break;
            if(dynamic(slot.descriptorType)) dynamic_base+=slot.descriptorCount;
        }
        std::optional<QuanticCameraBufferRole> camera_role;
        bool conflicting_role=false;
        for(const auto& camera:pipeline->cameras) if(camera.set==resource.set && camera.binding==resource.binding) {
            conflicting_role |= camera_role.has_value() && camera_role!=camera.role;
            camera_role=camera.role;
        }
        uint32_t missing=UINT32_MAX;
        const bool complete=si->second.elements.visit_required_prefix(resource.binding,count,[&](uint32_t element,const Element& e) {
            const auto fail=[&](const char* reason) {reject(reason,element);return false;};
            if(!e.initialized) return fail("uninitialized-descriptor");
            const bool compatible=e.type==resource.type ||
                (e.type==VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC && resource.type==VK_DESCRIPTOR_TYPE_STORAGE_BUFFER) ||
                (e.type==VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC && resource.type==VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER);
            if(!compatible) return fail("descriptor-type-mismatch");
            if(!buffer || previous_buffer!=e.buffer.buffer) {
                const auto found=m_buffers.find(e.buffer.buffer);
                if(found==m_buffers.end()) return fail("untracked-buffer");
                buffer=&found->second;previous_buffer=e.buffer.buffer;
            }
            const auto& b=*buffer;
            if(!b.valid) return fail("invalid-buffer");
            if(b.generation!=e.buffer_generation) return fail("stale-buffer");
            if(!memory || previous_memory!=b.memory) {
                const auto found=m_memories.find(b.memory);
                if(found==m_memories.end()) return fail("buffer-allocation-unproven");
                memory=&found->second;previous_memory=b.memory;
            }
            if(!memory->valid || memory->generation!=b.allocation_generation)
                return fail("buffer-allocation-unproven");
            uint64_t offset=e.buffer.offset,range=e.buffer.range;
            const uint64_t delta=is_dynamic ? bound->second.offsets.at(dynamic_base+element) : 0;
            if(offset>=b.size || delta>b.size-offset) return fail("descriptor-offset");
            if(range==VK_WHOLE_SIZE) {if(delta) return fail("dynamic-whole-size");range=b.size-offset;}
            offset+=delta;if(!interval(b.size,offset,range)) return fail("descriptor-range");
            ShaderBufferAccess a{e.buffer.buffer,b.memory,b.generation,b.allocation_generation,si->second.generation,
                offset,range,b.memory_offset+offset,resource.set,resource.binding,element,resource.read_only};
            a.stages = stages;
            a.descriptor_set=bound->second.set; a.binding_generation=si->second.binding_generation;
            a.usage=b.usage;
            a.concurrent_families=b.concurrent_families;
            a.concurrent_family_count=b.concurrent_family_count;
            a.update_after_bind=update_after_bind;
            if(conflicting_role) return fail("conflicting-camera-role");
            a.camera_role=camera_role;
            result.push_back(std::move(a));
            return true;
        },missing);
        if(!complete) {
            if(missing!=UINT32_MAX) reject("uninitialized-descriptor",missing);
            return {};
        }
    }
    return result;
}

std::optional<PrivateCameraResources::RecordedCameraCommand::DepthAlphaTables>
PrivateCameraResources::depth_alpha_tables(VkCommandBuffer cb) const {
    constexpr auto point=VK_PIPELINE_BIND_POINT_GRAPHICS;
    const auto* pipeline=bound_pipeline(cb,point);
    if(!pipeline || !pipeline->depth_alpha) return {};
    const auto& sets=m_commands.at(cb).sets;
    const auto bound=sets.find({point,1});
    if(bound==sets.end() || !bound->second.set ||
        !observed_layout_compatible(bound->second.layout,bound->second.layout_generation,
            pipeline->layout,pipeline->layout_generation,1)) return {};
    const auto set=m_sets.find(bound->second.set);
    if(set==m_sets.end() || set->second.binding_generation!=bound->second.set_generation) return {};
    const auto* layout=set_layout(set->second);
    if(!layout || !layout->observes_position_geometry()) return {};
    const auto table=[&](uint32_t slot,VkDescriptorType type,uint32_t count) {
        const auto flags=layout->binding_flags.find(slot);
        return flags!=layout->binding_flags.end() && flags->second==VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT &&
            std::ranges::any_of(layout->bindings,[&](const auto& b) {
                return b.binding==slot && b.descriptorType==type && b.descriptorCount==count;
            }) && std::ranges::any_of(pipeline->resources,[&](const auto& r) {
                return r.set==1 && r.binding==slot && r.type==type && r.runtime_array && r.read_only;
            });
    };
    if(!table(34,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,5000) ||
        !table(12,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,8000)) return {};
    const auto gen=set->second.binding_generation;
    return RecordedCameraCommand::DepthAlphaTables{{bound->second.set,gen,0,5000},
        {bound->second.set,gen,0,8000},pipeline->depth_alpha};
}

std::optional<PrivateCameraResources::RecordedCameraCommand::ZoneBinding> PrivateCameraResources::zone_binding(
    VkCommandBuffer cb,uint32_t index,uint32_t binding) const {
    constexpr auto point=VK_PIPELINE_BIND_POINT_GRAPHICS;
    const auto* pipeline=bound_pipeline(cb,point);
    if(!pipeline) return {};
    const auto& state=m_commands.at(cb);
    const auto bound=state.sets.find({point,index});
    if(bound==state.sets.end() || bound->second.layout!=pipeline->layout ||
        bound->second.layout_generation!=pipeline->layout_generation) return {};
    const auto set=m_sets.find(bound->second.set);
    if(set==m_sets.end() || set->second.binding_generation!=bound->second.set_generation) return {};
    const auto* layout=set_layout(set->second);
    if(!layout) return {};
    const auto usage=index==0 ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    const auto resource=std::find_if(pipeline->resources.begin(),pipeline->resources.end(),
        [&](const auto& r){return r.set==index && r.binding==binding;});
    if(resource==pipeline->resources.end() || resource->type!=usage || !resource->read_only ||
        !(pipeline->resource_stages.at({index,binding})&VK_SHADER_STAGE_FRAGMENT_BIT)) return {};
    size_t dynamic_index{};
    for(const auto& b:layout->bindings) {
        if(b.binding==binding) {
            if(!b.descriptorCount || (!index && b.descriptorCount!=1)) return {};
            VkDeviceSize delta{};
            if(!index && b.descriptorType==VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC) {
                if(dynamic_index>=bound->second.offsets.size()) return {};
                delta=bound->second.offsets[dynamic_index];
            } else if(b.descriptorType!=usage) return {};
            const auto flags=layout->binding_flags.find(binding);
            if(flags!=layout->binding_flags.end() && (flags->second&~VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT)) return {};
            const auto elements=resource->runtime_array ? b.descriptorCount : std::min(resource->count,b.descriptorCount);
            return RecordedCameraCommand::ZoneBinding{bound->second.set,set->second.binding_generation,delta,elements};
        }
        if(dynamic(b.descriptorType)) dynamic_index+=b.descriptorCount;
    }
    return {};
}

std::optional<PrivateCameraResources::Source> PrivateCameraResources::hbao_source(VkCommandBuffer cb) const try {
    std::scoped_lock guard(m_mutex);
    constexpr auto point=VK_PIPELINE_BIND_POINT_COMPUTE;
    const auto* pipeline=bound_pipeline(cb,point);
    if(m_failed || !pipeline || !pipeline->occlusion_preparation) return {};
    const auto& command=m_commands.at(cb);
    if(command.inside_render_pass || command.conditional_scope_seen ||
        command.level!=VK_COMMAND_BUFFER_LEVEL_PRIMARY) return {};
    const auto source=resolve(cb,point,0,52,0);
    const auto buffers=shader_buffer_accesses(cb,point);
    const auto images=shader_image_accesses(cb,point);
    if(!source || !source->producer || !buffers || buffers->size()!=1 || !images || images->size()!=5 ||
        source->pipeline_layout!=pipeline->layout || source->pipeline_layout_generation!=pipeline->layout_generation)
        return {};
    const auto& b=buffers->front();
    if(!b.read_only || b.update_after_bind || b.binding!=52 || b.element || b.set ||
        b.descriptor_set!=source->set || b.descriptor_generation!=source->generation.descriptor ||
        b.offset!=source->offset || b.range!=source->range) return {};
    constexpr std::array slots{0u,2u,3u,16u,17u};
    constexpr std::array formats{VK_FORMAT_D32_SFLOAT,VK_FORMAT_R32_SFLOAT,VK_FORMAT_R8_UNORM,
        VK_FORMAT_R16_UINT,VK_FORMAT_R8_UINT};
    for(size_t n{};n<slots.size();++n) {
        const auto i=std::find_if(images->begin(),images->end(),[&](const auto& desc) {return desc.binding==slots[n];});
        const bool read=n<3;
        if(i==images->end() || i->set || i->element || i->update_after_bind || i->stages!=VK_SHADER_STAGE_COMPUTE_BIT ||
            i->descriptor_set!=source->set || i->descriptor_generation!=source->generation.descriptor ||
            !i->image.allocation || i->image.swapchain || i->image.format!=formats[n] || i->read_only!=read ||
            i->layout!=(read ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_GENERAL) ||
            i->type!=(read ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE) ||
            (read && !sampler_current(i->sampler,i->sampler_generation))) return {};
    }
    return source;
} catch(...) {return {};}

bool PrivateCameraResources::cluster_dispatched(ClusterReplacement w) try {
    const auto guard=lock();
    const auto it=m_commands.find(w.point.command);
    if(m_failed || !w.camera.transaction || it==m_commands.end() || it->second.generation!=w.point.recording ||
        it->second.order!=w.point.order || it->second.camera_recording.calls.empty()) return false;
    auto& call=it->second.camera_recording.calls.back();
    if(call.order!=w.point.order || call.pipeline!=w.point.pipeline || call.pipeline_generation!=w.point.pipeline_generation ||
        call.reflection_cluster_pass!=w.pass || !call.redirections.empty() || !call.buffer_bindings_complete ||
        !call.image_bindings_complete || call.cluster_replacement) return false;
    std::array<PrivateCameraBufferBinding,3> bindings{};
    const size_t count=w.source.probes.empty() ? 2 : 3;
    for(size_t n=0;n<count;++n) {
        if(!w.uploads[n] || w.uploads[n].size()!=(n==2 ? cluster_probe_bytes : 320)) return false;
        bindings[n]={uint32_t(52+n),0,w.uploads[n].buffer(),w.uploads[n].size(),{}};
    }
    if(!w.descriptor.matches(w.original,w.layout,std::span(bindings).first(count),{})) return false;
    const auto cost=sizeof(w)+w.source.probes.size();
    if(cost>kRecordedBytes-m_recorded_bytes) return false;
    call.cluster_replacement=std::make_shared<const ClusterReplacement>(std::move(w));
    m_recorded_bytes+=cost;it->second.camera_bytes+=cost;
    return true;
} catch(...) {return false;}

bool PrivateCameraResources::hbao_dispatched(const CommandPoint& point,HbaoReplacement replacement) try {
    const auto guard=lock();
    auto it=m_commands.find(point.command);
    if(m_failed || it==m_commands.end() || !replacement.transaction || point!=replacement.original.dispatch ||
        it->second.generation!=point.recording || it->second.order!=point.order ||
        it->second.camera_recording.calls.empty()) return false;
    auto& c=it->second;
    auto& call=c.camera_recording.calls.back();
    const auto pipeline=replacement.pipeline.allocation();
    const auto layout=m_pipelines.find(call.pipeline);
    const PrivateCameraBufferBinding b52{52,0,replacement.constants.buffer(),PrivateHbaoProjection::constants_bytes,{}};
    if(!call.occlusion_preparation || call.kind!=ShaderCommand::Dispatch || call.order!=point.order ||
        call.dispatch!=replacement.original.groups || !call.access_reflected || !call.potential_work ||
        !call.redirections.empty() || call.hbao_replacement || !pipeline || layout==m_pipelines.end() ||
        pipeline->layout!=layout->second.layout || !replacement.constants ||
        !replacement.descriptor.matches(replacement.original.descriptor_set,
            m_sets.at(replacement.original.descriptor_set).layout,{&b52,1},{})) return false;
    if(sizeof(HbaoReplacement)>kRecordedBytes-m_recorded_bytes) return false;
    call.hbao_replacement=std::make_shared<const HbaoReplacement>(std::move(replacement));
    m_recorded_bytes+=sizeof(HbaoReplacement);
    c.camera_bytes+=sizeof(HbaoReplacement);
    return true;
} catch(...) {return false;}

std::shared_ptr<const PrivateCameraResources::ImageAccessList> PrivateCameraResources::shader_image_accesses(
    VkCommandBuffer cb, VkPipelineBindPoint point, ShaderImageRejection* rejection,bool defer_depth_alpha,bool writes_only) const {
    flat_recorder::Scope timing(flat_recorder::Phase::ShaderImages);
    const auto* pipeline = bound_pipeline(cb, point); if (!pipeline) return {};
    const auto reject=[&](const char* reason,uint32_t set=UINT32_MAX,uint32_t binding=UINT32_MAX,
        uint32_t element=UINT32_MAX,VkImageView view=VK_NULL_HANDLE,VkImage image=VK_NULL_HANDLE)
        -> std::shared_ptr<const ImageAccessList> {
        if(rejection) {
            const auto stages=pipeline->resource_stages.find({set,binding});
            *rejection={reason,set,binding,element,0,0,view,image};
            if(view) if(const auto v=m_views.find(view);v!=m_views.end())
                rejection->view_generation=v->second.generation;
            if(image) if(const auto i=m_images.find(image);i!=m_images.end())
                rejection->image_generation=i->second.generation;
            if(stages!=pipeline->resource_stages.end()) {
                rejection->stages=stages->second;
                const auto index=std::countr_zero(static_cast<uint32_t>(stages->second));
                if(index<pipeline->shader_digest_prefixes.size())
                    rejection->shader_digest_prefix=pipeline->shader_digest_prefixes[index];
            }
        }
        return {};
    };
    const auto& command=m_commands.at(cb);
    const bool observed_taa=pipeline->temporal_program==QuanticTemporalShader::MonoTaa ||
        stock_current_taa(pipeline->temporal_program);
    const bool observed_ssr=pipeline->scene_color_program==QuanticSceneColorShader::SsrComposite;
    const bool focus=m_stock_sample_filter && !writes_only && pipeline->stock_focus();
    std::vector<uint64_t> key{m_image_epoch,observed_taa,observed_ssr,focus};
    const auto skip_sample=[&](const auto& r,VkDescriptorType type) {
        if(focus && r.read_only) return r.binding!=2;
        return r.read_only && (writes_only || (m_stock_sample_filter && !observed_taa && stock_sample_filter(type,r.binding)));
    };
    for (const auto& r : pipeline->resources) {
        if(defer_depth_alpha && r.set==1 && r.binding==12) continue;
        const auto type=static_cast<VkDescriptorType>(r.type);
        if(skip_sample(r,type)) continue;
        if (type==VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER || type==VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER)
            return reject("texel-buffer-view-untracked",r.set,r.binding);
        if (!image_type(type)) continue;
        const auto& sets=command.sets;
        const auto bound=sets.find({point,r.set});
        if (bound==sets.end()) return reject("image-set-unbound",r.set,r.binding);
        if (!bound->second.set) return reject(bound->second.failure ? bound->second.failure : "image-set-disturbed",r.set,r.binding);
        if (!observed_layout_compatible(bound->second.layout,bound->second.layout_generation,
            pipeline->layout,pipeline->layout_generation,r.set)) return reject("image-set-incompatible",r.set,r.binding);
        const auto set=m_sets.find(bound->second.set);
        if (set==m_sets.end() || set->second.binding_generation!=bound->second.set_generation)
            return reject("image-set-generation",r.set,r.binding);
        if (!set_layout(set->second)) return reject("image-set-layout-untracked",r.set,r.binding);
        key.insert(key.end(),{r.set,r.binding,r.type,r.count,r.runtime_array,r.read_only,set->second.generation,
            pipeline->resource_stages.at({r.set,r.binding})});
        if (key.size()>8192) return reject("image-key-budget",r.set,r.binding);
    }
    if (const auto cached=m_image_access_cache.find(key);cached!=m_image_access_cache.end()) {
        if (auto retained=cached->second.list.lock()) return retained;
        m_image_access_cache_bytes-=cached->second.bytes;
        m_image_access_cache.erase(cached);
    }
    // Charge expired entries until space is needed. A cache miss no longer
    // walks every version (and locks every live weak pointer) at each draw.
    bool swept=false;
    const auto room_for=[&](size_t bytes) {
        const auto fits=[&] {
            return m_image_access_cache.size()<kImageAccessVersions && bytes<=kImageAccessBytes-m_image_access_cache_bytes;
        };
        if(fits()) return true;
        if(swept) return false;
        swept=true;
        for(auto it=m_image_access_cache.begin();it!=m_image_access_cache.end();) {
            if(!it->second.list.expired()) {++it;continue;}
            m_image_access_cache_bytes-=it->second.bytes;
            it=m_image_access_cache.erase(it);
        }
        return fits();
    };
    if (!room_for(sizeof(ImageAccessList))) return reject("image-cache-budget");
    std::vector<ShaderImageAccess> result;
    for (const auto& resource : pipeline->resources) {
        if(defer_depth_alpha && resource.set==1 && resource.binding==12) continue;
        const auto type = static_cast<VkDescriptorType>(resource.type);
        if(skip_sample(resource,type)) continue;
        if (!image_type(type)) continue;
        // Set identity and layout were checked while building the cache key.
        const auto bound = command.sets.find({point, resource.set});
        const auto set = m_sets.find(bound->second.set);
        const auto* layout = set_layout(set->second);
        const auto binding = std::find_if(layout->bindings.begin(), layout->bindings.end(),
            [&](const auto& b) { return b.binding == resource.binding; });
        if (binding == layout->bindings.end() || !binding->descriptorCount || resource.count > binding->descriptorCount)
            return reject("image-binding-count",resource.set,resource.binding);
        const auto count = resource.runtime_array ? binding->descriptorCount : resource.count;
        if (count > 65536 - result.size()) return reject("image-binding-budget",resource.set,resource.binding);
        if (!room_for((result.size()+count)*sizeof(ShaderImageAccess)+sizeof(ImageAccessList)))
            return reject("image-cache-budget",resource.set,resource.binding);
        const auto flags = layout->binding_flags.find(resource.binding);
        const bool mutable_binding = flags != layout->binding_flags.end() &&
            (flags->second & VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT);
        const auto stages=pipeline->resource_stages.at({resource.set,resource.binding});
        uint32_t missing=UINT32_MAX;
        if(!set->second.elements.visit_dense_prefix(resource.binding,count,[&](uint32_t n,const Element& e) {
            const auto view_reject=[&](const char* reason,VkImage image=VK_NULL_HANDLE) {
                reject(reason,resource.set,resource.binding,n,e.image.imageView,image);
                return false;
            };
            if(e.type!=type) return view_reject("image-descriptor-type");
            const auto* image=e.initialized ? descriptor_image_slice(e.image.imageView,e.view_generation) : nullptr;
            std::optional<ImageSlice> observed_alias;
            const bool alias_fetch=observed_taa && resource.binding==1 && resource.read_only &&
                type==VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            const bool alias_store=observed_ssr && resource.binding==16 && !resource.read_only &&
                type==VK_DESCRIPTOR_TYPE_STORAGE_IMAGE && e.image.imageLayout==VK_IMAGE_LAYOUT_GENERAL;
            if(!image && e.initialized && !mutable_binding && resource.set==0 && count==1 && (alias_fetch || alias_store)) {
                // These pinned passes touch the same packed color alias. Its
                // footprint can invalidate overlapping storage, not prove pixels.
                observed_alias=observed_image_slice(e.image.imageView,true);
                if(observed_alias && observed_alias->view_generation==e.view_generation &&
                    observed_alias->storage_format==VK_FORMAT_UNDEFINED &&
                    observed_alias->format==(alias_store ? VK_FORMAT_R32_UINT : VK_FORMAT_E5B9G9R9_UFLOAT_PACK32))
                    image=&*observed_alias;
            }
            if(!image) {
                if(!rejection) return false;
                if(!e.image.imageView) return view_reject("image-view-null");
                const auto view=m_views.find(e.image.imageView);
                if(view==m_views.end()) return view_reject("image-view-untracked");
                const auto parent=view->second.info.image;
                const auto source=m_images.find(parent);
                if(!e.initialized && !view->second.valid)
                    return view_reject(source!=m_images.end() && source->second.invalid_reason ?
                        source->second.invalid_reason : "image-view-unsupported",parent);
                if(!e.initialized) return view_reject("image-descriptor-invalid-at-write",parent);
                if(view->second.generation!=e.view_generation) return view_reject("image-view-generation",parent);
                if(!view->second.valid) return view_reject("image-view-unsupported",parent);
                if(source==m_images.end() || source->second.generation!=view->second.image_generation)
                    return view_reject("image-parent-generation",parent);
                if(source->second.invalid_reason) return view_reject(source->second.invalid_reason,parent);
                return view_reject("image-slice-unproven",parent);
            }
            result.push_back({*image, e.image.imageLayout, set->second.generation,
                resource.set, resource.binding, n, resource.read_only, mutable_binding,
                stages, type,
                bound->second.set, set->second.binding_generation, e.image.sampler});
            const auto sampler=m_samplers.find(e.image.sampler);
            if (sampler!=m_samplers.end() && sampler->second.generation==e.sampler_generation) {
                result.back().sampler_generation=sampler->second.generation;
                result.back().sampler_lod_zero=sampler->second.lod_zero;
                result.back().sampler_nearest_clamp=sampler->second.nearest_clamp;
                result.back().sampler_linear_clamp=sampler->second.linear_clamp;
                result.back().sampler_lod_zero_and_one=sampler->second.lod_zero_and_one;
            }
            return true;
        },rejection ? &missing : nullptr)) {
            if(missing!=UINT32_MAX) return reject("image-descriptor-unwritten",resource.set,resource.binding,missing);
            return {};
        }
    }
    const auto bytes=sizeof(ImageAccessList)+result.size()*sizeof(ShaderImageAccess);
    auto owned=std::make_shared<const ImageAccessList>(std::move(result));
    if (m_image_access_cache.try_emplace(std::move(key), CachedImageAccess{owned,bytes}).second)
        m_image_access_cache_bytes+=bytes;
    return owned;
}

void PrivateCameraResources::shader_command(VkCommandBuffer cb,ShaderCommand kind,bool potential_work,bool original_bindings,
    std::optional<RecordedCameraCommand::DrawArguments> draw,
    std::optional<std::array<uint32_t,3>> dispatch, HostReader read_coherent_uniform,
    std::optional<RecordedCameraCommand::IndexedArguments> indexed,
    std::optional<RecordedCameraCommand::IndirectArguments> indirect,const Lock& held) try {
    const auto guard=held.owns_lock() && held.mutex()==&m_mutex ? Lock{} : lock();
    if(m_failed) return;
    shader_command_locked(cb,kind,potential_work,original_bindings,draw,dispatch,read_coherent_uniform,indexed,indirect);
OBSERVED

PrivateCameraResources::StockRasterHint PrivateCameraResources::raster_hint(
    VkPipeline pipeline,const Pipeline* publish) const noexcept {
    static thread_local std::array<StockRasterHint,2048> cache{};
    // Hash the upper bits too: non-dispatchable handles need not be pointers.
    const auto key=uint64_t(reinterpret_cast<uintptr_t>(pipeline))*0x9e3779b97f4a7c15ull;
    // Do not repeat every shared-table collision in the worker's cache.
    auto& local=cache[((key >> 53) ^ (key >> 30)) & (cache.size()-1)];
    const auto epoch=m_stock_raster_epoch.load(std::memory_order_acquire);
    const auto matches=[&](const StockRasterHint& h) {
        return h.instance==m_descriptor_instance && h.handle==pipeline && h.epoch==epoch;
    };
    if(matches(local) && (!publish || local.generation==publish->generation)) return local;

    // Pipeline compilation, secondary recording and submission run on
    // different threads. Share only the immutable classification, never
    // command state or pointers into the ledger. Two frequently alternating
    // pipelines can share a hash. A busy bucket still takes the checked path.
    struct Bucket {
        std::atomic_flag busy{};
        StockRasterHint current{},previous{};
    };
    static std::array<Bucket,8192> shared{};
    auto& slot=shared[key >> 51];
    if(publish) {
        // The raster description may not have arrived yet. Only shader identity
        // is immutable here; a match still needs the full raster check.
        const auto& shader=publish->shader_digest_prefixes;
        const bool cloth=publish->direct_pass_matrix_reader && stock_cloth(shader[0])!=ClothStream::None &&
            stock_display_launch.load(std::memory_order_relaxed)==StockDisplayLaunch::Geometry;
        local={pipeline,m_descriptor_instance,epoch,publish->generation,
            publish->indexed_matrix_reader || cloth || geometry_candidate(*publish),
            publish->scene_zone_writer_slots!=0,stock_hud_kind(shader[0],shader[4],
                single_display(stock_display_launch.load(std::memory_order_relaxed)))};
        if(!slot.busy.test_and_set(std::memory_order_acquire)) {
            if(!matches(slot.current)) slot.previous=slot.current;
            slot.current=local;
            slot.busy.clear(std::memory_order_release);
        }
        return local;
    }
    if(slot.busy.test_and_set(std::memory_order_acquire)) return {};
    const auto candidate=matches(slot.current) ? slot.current : slot.previous;
    slot.busy.clear(std::memory_order_release);
    if(!matches(candidate) || epoch!=m_stock_raster_epoch.load(std::memory_order_acquire)) return {};
    local=candidate;
    return local;
}

PrivateCameraResources::StockRasterHint PrivateCameraResources::bound_raster_hint(
    const StockBinds& slot) const noexcept {
    const auto handle=slot.pipeline ? slot.pipeline : slot.resolved;
    if(!handle) return {};
    const auto hint=raster_hint(handle);
    if(!hint.handle || (slot.pipeline ? hint.generation>slot.pipeline_ceiling :
            hint.generation!=slot.resolved_generation)) return {};
    return hint;
}

bool PrivateCameraResources::stock_hud_pending(VkCommandBuffer cb,bool* immediate) const noexcept try {
    if(immediate) *immediate=false;
    const auto* slot=bind_slot(cb);
    if(!cb || !slot) return false;
    if(slot->owner.load(std::memory_order_acquire)==cb)
        return slot->narrow && slot->narrow->hud.pending;
    // Bind slots are an optimization. A colliding primary records immediately
    // and owns its own grade and viewport, never those of the slot's owner.
    const auto guard=lock();
    const auto it=m_commands.find(cb);
    if(it==m_commands.end() || !it->second.recording || !it->second.hud.pending) return false;
    if(immediate) *immediate=true;
    return true;
} catch(...) {return false;}

void PrivateCameraResources::stock_hud_place(VkCommandBuffer cb,StockHudLens lens) noexcept try {
    const auto guard=lock();
    const auto it=m_commands.find(cb);
    if(it==m_commands.end() || !it->second.recording || !it->second.hud.pending) return;
    auto& hud=it->second.hud;
    hud.pending=false;
    hud.lens=lens;
    if(!lens.eye || lens.pair!=m_stock_strip.pair) m_stock_strip={};
} catch(...) {}

std::optional<PrivateCameraResources::Attachment> PrivateCameraResources::stock_guard_depth(
    VkCommandBuffer cb,VkExtent2D size) const noexcept try {
    const auto guard=lock();
    const auto it=m_commands.find(cb);
    if(m_failed || it==m_commands.end()) return {};
    const auto& cmd=it->second;
    const auto& scope=cmd.render_scope;
    if(!cmd.recording || cmd.level!=VK_COMMAND_BUFFER_LEVEL_PRIMARY || cmd.conditional_scope_seen ||
       !cmd.inside_render_pass || !scope || !scope->single_subpass || scope->has_opaque_alias ||
       scope->area.offset.x || scope->area.offset.y || scope->area.extent.width!=size.width ||
       scope->area.extent.height!=size.height) return {};
    for(const auto& a:scope->attachments) {
        const auto& i=a.image;
        if(a.roles==DepthStencil && i.image_generation && !i.swapchain && i.image &&
           i.samples==VK_SAMPLE_COUNT_1_BIT && i.subresource.layerCount==1 && !i.subresource.baseArrayLayer &&
           !i.subresource.baseMipLevel && i.subresource.levelCount==1 && i.extent.width>=size.width &&
           i.extent.height>=size.height && i.storage_format==VK_FORMAT_D32_SFLOAT_S8_UINT &&
           i.format==i.storage_format && (i.subresource.aspectMask&VK_IMAGE_ASPECT_DEPTH_BIT))
            return a;
    }
    return {};
} catch(...) {return {};}

std::optional<PrivateCameraResources::Attachment> PrivateCameraResources::stock_motion_target(
    VkCommandBuffer cb,VkExtent2D size,bool raw_depth) const noexcept try {
    const auto guard=lock();
    const auto it=m_commands.find(cb);
    if(m_failed || it==m_commands.end()) return {};
    const auto& cmd=it->second;
    const auto& scope=cmd.render_scope;
    if(!cmd.recording || cmd.level!=VK_COMMAND_BUFFER_LEVEL_PRIMARY || cmd.conditional_scope_seen ||
       !cmd.inside_render_pass || !scope || !scope->single_subpass || scope->has_opaque_alias ||
       scope->area.offset.x || scope->area.offset.y || scope->area.extent.width!=size.width ||
       scope->area.extent.height!=size.height || scope->attachments.size()!=1) return {};
    const auto& a=scope->attachments.front();
    const auto& i=a.image;
    const auto layout=raw_depth ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_GENERAL;
    if((raw_depth ? a.roles!=DepthStencil : (a.roles!=Color || a.color_slot)) ||
       !i.image_generation || i.swapchain || !i.image ||
       i.samples!=VK_SAMPLE_COUNT_1_BIT || i.subresource.layerCount!=1 || i.subresource.baseArrayLayer ||
       i.subresource.baseMipLevel || i.subresource.levelCount!=1 || i.extent.width!=size.width ||
       i.extent.height!=size.height || i.storage_format!=(raw_depth ? VK_FORMAT_D32_SFLOAT : VK_FORMAT_R16G16_SFLOAT) ||
       i.format!=i.storage_format || i.subresource.aspectMask!=(raw_depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT) ||
       a.layout!=layout || a.description.finalLayout!=layout || a.description.loadOp!=VK_ATTACHMENT_LOAD_OP_LOAD ||
       a.description.storeOp!=VK_ATTACHMENT_STORE_OP_STORE || a.description.flags) return {};
    return a;
} catch(...) {return {};}

PrivateCameraResources::StockColorTarget PrivateCameraResources::stock_color_target(
    VkCommandBuffer cb) const noexcept try {
    const auto guard=lock();
    const auto entry=m_commands.find(cb);
    if(m_failed || entry==m_commands.end()) return {};
    const auto& cmd=entry->second;
    const auto& scope=cmd.render_scope;
    if(!cmd.recording || cmd.level!=VK_COMMAND_BUFFER_LEVEL_PRIMARY || cmd.conditional_scope_seen ||
       !cmd.inside_render_pass || !scope || !scope->single_subpass) return {};
    uint64_t depth{};
    for(const auto& a:scope->attachments)
        if(a.roles==DepthStencil && !scope->has_opaque_alias && a.image.image_generation &&
           a.image.format==VK_FORMAT_D32_SFLOAT_S8_UINT && !a.image.swapchain &&
           a.image.samples==VK_SAMPLE_COUNT_1_BIT && a.image.subresource.layerCount==1 &&
           !a.image.subresource.baseArrayLayer && !a.image.subresource.baseMipLevel)
            depth=a.image.image_generation;
    for(const auto& a:scope->attachments) {
        if(a.roles!=Color || a.color_slot!=0) continue;
        if(!a.image.image_generation || a.image.swapchain || a.image.samples!=VK_SAMPLE_COUNT_1_BIT ||
           a.image.subresource.layerCount!=1) return {};
        return {scope->area,a.image.image_generation,depth};
    }
    // A depth-only aperture can share the same scissor correction, but
    // must never become evidence for a color-producing reflection draw.
    for(const auto& a:scope->attachments)
        if(a.roles==DepthStencil && a.image.image_generation && !a.image.swapchain &&
           a.image.samples==VK_SAMPLE_COUNT_1_BIT && a.image.subresource.layerCount==1)
            return {scope->area,0,depth};
    return {};
} catch(...) {return {};}

// Set only after the layer has recorded the mask in both tiles. An
// unmodified mask must never authorize a split of its colour draw.
void PrivateCameraResources::stock_prompt_mask_recorded(VkCommandBuffer cb,uint64_t pair) noexcept try {
    const auto guard=lock();
    const auto it=m_commands.find(cb);
    if(it==m_commands.end() || !it->second.recording) return;
    auto& h=it->second.hud;
    if(h.active && h.prompt.local && pair && h.lens.pair==pair) h.prompt.paired=true;
} catch(...) {}

std::optional<StockHudDraw> PrivateCameraResources::stock_hud_raster(
    VkCommandBuffer cb,bool indexed,uint32_t count,HudSample* sample,bool marker_only) noexcept try {
    if(sample) *sample={};
    // As in stock_attachment_only, avoid the shared lock on unrelated draws.
    auto* slot=bind_slot(cb);
    if(!cb || !slot || !count) return {};
    const auto mode=stock_display_launch.load(std::memory_order_relaxed);
    const bool packed=mode==StockDisplayLaunch::Atlas || single_display(mode);
    marker_only|=!indexed && count!=6;
    if(marker_only && (!packed || count<3)) return {};
    Command* recording{};
    if(slot->owner.load(std::memory_order_acquire)==cb) {
        recording=slot->narrow;
        if(!recording || !recording->hud.active || (!sample && !indexed && !recording->hud.strip && !packed)) return {};
        // On a headset retain the fast rejection path for unrelated draws.
        // Periodically sample unknown programs too, without GPU readback.
        if(sample && mode==StockDisplayLaunch::NativeHeadset && (recording->hud.lens.pair&31u)) sample=nullptr;
        const auto hint=bound_raster_hint(*slot);
        if(marker_only && hint.handle && hint.hud_candidate!=StockHudKind::Marker) return {};
        if(!sample && hint.handle && hint.hud_candidate!=(indexed ? StockHudKind::Screen : StockHudKind::Strip) &&
            !(!indexed && hint.hud_candidate==StockHudKind::CachedStrip && recording->hud.lens.eye==1) &&
            !((indexed || packed) && hint.hud_candidate==StockHudKind::Marker &&
                (packed || recording->hud.lens.tuning.adjust_markers()))) return {};
    }
    const auto guard=lock();
    if(!recording) {
        const auto it=m_commands.find(cb);
        if(it==m_commands.end() || !it->second.recording || !it->second.hud.active) return {};
        recording=&it->second;
    }
    auto& command=*recording;
    if(m_failed || command.conditional_scope_seen || !command.inside_render_pass) return {};
    apply_stock_pipeline(command);
    const auto& h=command.hud;
    if(!h.raster.viewport || !h.raster.scissor) return {};
    const auto* pipeline=bound_pipeline(cb,VK_PIPELINE_BIND_POINT_GRAPHICS);
    if(!pipeline) return {};
    const auto kind=pipeline->stock_hud_kind;
    if(marker_only && kind!=StockHudKind::Marker) return {};
    if(sample) *sample={h.lens.pair,pipeline->shader_digest_prefixes[0],pipeline->shader_digest_prefixes[4],
        *h.raster.viewport,*h.raster.scissor,kind,pipeline->stock_hud_flags};
    const auto phase=pipeline->prompt_clip;
    if(phase!=StockPromptClip::None) {
        const auto& v=*h.raster.viewport;
        const auto& s=*h.raster.scissor;
        const bool whole=single_display(mode) && indexed && !marker_only && !h.lens.eye &&
           !v.x && !v.y && v.width==h.size.width && v.height==h.size.height &&
           !s.offset.x && !s.offset.y && s.extent.width==h.size.width && s.extent.height==h.size.height;
        const bool admit=command.hud.prompt.admit(phase,whole,count);
        if(sample) sample->raster_flags|=(uint32_t(phase)<<16)|(uint32_t(h.prompt.local)<<18)|(uint32_t(h.prompt.paired)<<19);
        if(!admit) return {};
    }
    const bool cached=kind==StockHudKind::CachedStrip;
    if((kind==StockHudKind::Strip || cached) && (indexed || count!=6 || !h.strip)) return {};
    if(!indexed && (kind==StockHudKind::Screen || (kind==StockHudKind::Marker && !packed))) return {};
    auto draw=stock_hud_draw(h.lens,cached ? StockHudKind::Strip : kind,h.area,*h.raster.viewport,
        *h.raster.scissor,packed,m_stock_marker_limits);
    if(draw) draw->prompt_mask=phase==StockPromptClip::Mask;
    if(draw && !draw->clip && !draw->eye && packed)
        draw->clip=StockHudDraw::Clip{*h.raster.scissor,*h.raster.scissor};
    if(!draw || draw->kind!=StockHudKind::Strip) return draw;
    if(!stock_synced_sequential) return cached ? std::nullopt : draw;
    if(cached && (h.lens.eye!=1 || h.lens.pair!=m_stock_strip.pair ||
        h.glyph.extent.width!=m_stock_strip.glyph.width || h.glyph.extent.height!=m_stock_strip.glyph.height ||
        h.size.width!=m_stock_strip.target.width || h.size.height!=m_stock_strip.target.height)) return {};

    // The cached draw uses the result of the filter, not the first eye's
    // unfiltered texture. Verify its own immediately preceding attachment.
    if(command.stock_binds) apply_stock_binds(command,false);
    const auto samples_glyph=[&] {
        if(!h.glyph.handle || !h.glyph.generation) return false;
        const auto bound=command.sets.find({VK_PIPELINE_BIND_POINT_GRAPHICS,0});
        if(bound==command.sets.end() || !bound->second.set ||
           !observed_layout_compatible(bound->second.layout,bound->second.layout_generation,
                pipeline->layout,pipeline->layout_generation,0)) return false;
        const auto s=m_sets.find(bound->second.set);
        if(s==m_sets.end() || s->second.binding_generation!=bound->second.set_generation) return false;
        const auto* layout=set_layout(s->second);
        if(!layout || !layout->stock_strip) return false;
        const auto* e=s->second.elements.find({2,0});
        if(!e || !e->initialized || e->type!=VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER) return false;
        const auto v=m_views.find(e->image.imageView);
        if(v==m_views.end() || !v->second.valid || v->second.generation!=e->view_generation ||
           v->second.info.image!=h.glyph.handle || v->second.image_generation!=h.glyph.generation) return false;
        const auto live=m_images.find(h.glyph.handle);
        return live!=m_images.end() && live->second.generation==h.glyph.generation;
    };
    if(cached && !samples_glyph()) return {};
    if(!h.lens.eye && samples_glyph()) m_stock_strip={h.lens.pair,h.glyph.extent,h.size};
    else m_stock_strip={};
    return draw;
} catch(...) {return {};}

bool PrivateCameraResources::StockDepthSamples::limit() const noexcept {
    return full() && (attempts>=64 || !StockGeometryWindow::active());
}
void PrivateCameraResources::StockDepthSamples::observe(const RecordedCameraCommand& call) noexcept {
    if(limit() || !call.potential_work || !call.attachment_writes_only || !call.original_matrix_reader) return;
    ++attempts;
    if(!call.indexed || (!call.buffer_bindings_complete && !call.position_table)) return;
    // A resolved direct draw needs one sample. Keep a second candidate
    // when the instance rows or position table won't be known until submit.
    bool rows=false,matrices=false,mutable_matrices=false;
    for(const auto& b:call.buffers) {
        if(!b.binding_generation || b.element || !b.read_only || b.stages!=VK_SHADER_STAGE_VERTEX_BIT) continue;
        if(b.set==0 && b.binding==52 && b.range==32*48 && !b.update_after_bind &&
            (b.usage&VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT)) rows=true;
        if(b.set==1 && b.binding==24 && b.range && b.range%256==0 &&
            b.camera_role==QuanticCameraBufferRole::GeneratedMatrices && (b.usage&VK_BUFFER_USAGE_STORAGE_BUFFER_BIT)) {
            matrices=true;
            mutable_matrices=b.update_after_bind;
        }
    }
    if(!rows || !matrices) return;
    if(const auto* direct=std::get_if<RecordedCameraCommand::IndexedArguments>(&*call.indexed)) {
        if(!direct->indices || !direct->instances || direct->first_instance>=32 ||
            direct->instances>32-direct->first_instance) return;
        // B24 can still change after recording even without a position table.
        if(call.buffer_bindings_complete && !mutable_matrices) {coverage=2;return;}
    }
    ++coverage;
}

bool PrivateCameraResources::stock_attachment_only(VkCommandBuffer cb,ShaderCommand kind,bool work) noexcept {
    auto* slot=bind_slot(cb);
    if(!cb || !slot || slot->owner.load(std::memory_order_acquire)!=cb || !slot->narrow) return false;
    // The recording thread owns this command until End. The node address
    // survives command-map rehash; no shared descriptor or pipeline lookup.
    auto& cmd=*slot->narrow;
    if(cmd.conditional_scope_seen || cmd.next_packed_world_transaction || cmd.order==UINT64_MAX) return false;
    const bool primary=cmd.level==VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    if(primary) {
        // Resolve the current subpass every time. Never carry an offscreen
        // decision into the display pass of the same primary.
        const auto& scope=cmd.render_scope;
        if(!scope || scope->attachments.empty() || !std::ranges::all_of(scope->attachments,[](const auto& a) {
            return a.image.image && a.image.image_generation && !a.image.swapchain;
        })) return false;
    } else if((!cmd.inherited_offscreen && !cmd.deferred_framebuffer) || cmd.render_scope) return false;
    const auto hint=bound_raster_hint(*slot);
    if(!hint.handle) return false;
    const bool indexed=kind==ShaderCommand::DrawIndexed || kind==ShaderCommand::DrawIndexedIndirect;
    if(indexed && hint.reader) {
        if(primary) {
            if(std::ranges::any_of(cmd.render_scope->attachments,[](const auto& a) {
                return a.roles==DepthStencil && a.image.format==VK_FORMAT_D32_SFLOAT_S8_UINT;
            })) return false;
        } else if(!cmd.inherited_without_stock_depth && !cmd.depth_samples.limit()) return false;
    }
    if(work && kind==ShaderCommand::DrawIndexed) {
        ++slot->elided_indexed;
        slot->elided_readers+=hint.reader;
        slot->elided_writers+=hint.writer;
    }
    if(cmd.deferred_framebuffer) cmd.requires_offscreen=true;
    flat_recorder::count(flat_recorder::Phase::FastDraw,1);
    ++cmd.order;
    return true;
}

void PrivateCameraResources::stock_draw(VkCommandBuffer cb,ShaderCommand kind,bool potential_work,
    std::optional<RecordedCameraCommand::DrawArguments> draw,
    std::optional<RecordedCameraCommand::IndexedArguments> indexed,
    std::optional<RecordedCameraCommand::IndirectArguments> indirect,HostReader read,uint64_t atlas_schedule) try {
    // Unlike dispatch (which inserts a matrix barrier here), these draws
    // have no intervening work between the read snapshot and invalidation.
    if(kind!=ShaderCommand::Dispatch && kind!=ShaderCommand::DispatchIndirect &&
        stock_attachment_only(cb,kind,potential_work)) return;
    DVR_COST(Draw);
    // Only the recording worker owns the mutable child. Reserve fresh
    // storage before taking the ledger; never recycle a frozen snapshot.
    if(auto* slot=bind_slot(cb);cb && slot && slot->owner.load(std::memory_order_acquire)==cb && slot->narrow) {
        auto& cmd=*slot->narrow;
        if(cmd.level==VK_COMMAND_BUFFER_LEVEL_SECONDARY && cmd.stock_call_hint>1 &&
            cmd.camera_recording.calls.empty())
            cmd.camera_recording.calls.reserve(cmd.stock_call_hint);
    }
    auto guard=lock();
    if(m_failed) return;
    if(kind==ShaderCommand::Dispatch || kind==ShaderCommand::DispatchIndirect) {unsupported();return;}
    bool attachment_only{};
    shader_command_locked(cb,kind,potential_work,true,draw,{},read,indexed,indirect,&attachment_only,atlas_schedule);
    if(!m_failed && !attachment_only) potential_shader_writes_locked(cb,VK_PIPELINE_BIND_POINT_GRAPHICS);
OBSERVED

void PrivateCameraResources::shader_command_locked(VkCommandBuffer cb,ShaderCommand kind,bool potential_work,bool original_bindings,
    std::optional<RecordedCameraCommand::DrawArguments> draw,
    std::optional<std::array<uint32_t,3>> dispatch, HostReader read_coherent_uniform,
    std::optional<RecordedCameraCommand::IndexedArguments> indexed,
    std::optional<RecordedCameraCommand::IndirectArguments> indirect,bool* attachment_only,uint64_t atlas_schedule) {
    if(m_skinning_only) return; // Never generate a scene/eye receipt from a filtered ledger.
    flat_recorder::Scope timing(flat_recorder::Phase::ShaderRecord);
    const auto c=m_commands.find(cb);if(c==m_commands.end() || !c->second.recording) return;
    if(!original_bindings || m_recorded_calls>=kRecordedCalls) {unsupported();return;}
    auto& command=c->second;
    const auto point=kind==ShaderCommand::Dispatch || kind==ShaderCommand::DispatchIndirect ?
        VK_PIPELINE_BIND_POINT_COMPUTE : VK_PIPELINE_BIND_POINT_GRAPHICS;
    if(command.stock_binds && point==VK_PIPELINE_BIND_POINT_GRAPHICS) apply_stock_pipeline(command);
    if(command.stock_binds && point==VK_PIPELINE_BIND_POINT_COMPUTE) apply_stock_compute(command);
    if (command.order==UINT64_MAX) {unsupported();return;}
    const auto* pipeline=bound_pipeline(command,point);
    const bool stock_only=m_stock_sample_filter && !m_viewport_trace;
    const bool cloth=stock_only && pipeline && pipeline->direct_pass_matrix_reader &&
        !command.conditional_scope_seen && stock_cloth(pipeline->shader_digest_prefixes[0])!=ClothStream::None &&
        stock_display_launch.load(std::memory_order_relaxed)==StockDisplayLaunch::Geometry;
    const bool census=stock_only && pipeline && !pipeline->indexed_matrix_reader && !cloth &&
        StockGeometryWindow::active() && geometry_candidate(*pipeline);
    // Same proof as potential_shader_writes_locked. This bypasses only its
    // repeated lookups, not the draw record or any possible storage write.
    if(attachment_only && stock_only && pipeline && pipeline->attachment_writes_only && !pipeline->display_program)
        *attachment_only=true;
    bool sample_depth=false;
    if(stock_only && m_draw_journal && !m_retain_draw_submits && !m_material_uploads &&
        pipeline && pipeline->attachment_writes_only && !pipeline->display_program &&
        !command.conditional_scope_seen && !command.next_packed_world_transaction) {
        const bool indexed_draw=kind==ShaderCommand::DrawIndexed || kind==ShaderCommand::DrawIndexedIndirect;
        // The narrow journal verifies the matrix consumer and the WSI store.
        // Keep every possible storage writer and display draw. The positive
        // matrix proof samples up to 32 reads per submission. Spread those
        // candidates across secondaries; never infer a read from a skipped draw.
        // A reflected attachment-only draw on a known offscreen target has
        // no other effect on that proof. The driver already received it.
        const auto& scope=command.render_scope;
        const bool depth=scope ? std::ranges::any_of(scope->attachments,[](const auto& a) {
            return a.roles==DepthStencil && a.image.format==VK_FORMAT_D32_SFLOAT_S8_UINT;
        }) : !command.inherited_without_stock_depth;
        const bool offscreen=scope ? !scope->attachments.empty() && std::ranges::all_of(scope->attachments,[](const auto& a) {
                return a.image.image && a.image.image_generation && !a.image.swapchain;
            }) : command.inherited_offscreen || command.deferred_framebuffer;
        const bool budgeted=offscreen && !scope && command.stock_binds && command.stock_binds->narrow &&
            command.level==VK_COMMAND_BUFFER_LEVEL_SECONDARY;
        if(offscreen && command.stock_binds && command.stock_binds->narrow) {
            const auto handle=command.pipelines.at(point).first;
            raster_hint(handle,pipeline);
        }
        if(offscreen && (!indexed_draw || (!pipeline->indexed_matrix_reader && !cloth && !census) || !depth ||
            (budgeted && command.depth_samples.limit()))) {
            if(kind==ShaderCommand::DrawIndexed && potential_work) {
                ++m_draw_window.indexed_draws;
                ++m_draw_window.indexed_pipelines;
                m_draw_window.indexed_camera_inputs+=pipeline->indexed_matrix_reader;
                m_draw_window.packed_writer_draws+=pipeline->scene_zone_writer_slots!=0;
            }
            if(command.deferred_framebuffer) command.requires_offscreen=true;
            flat_recorder::count(flat_recorder::Phase::SkippedDraw,1);
            DVR_RECORD(classify_draw(detroitvr::profile::record::Kind::Elided));
            ++command.order;
            return;
        }
        sample_depth=budgeted;
    }
#ifdef DETROITVR_PROFILE
    if(stock_only && point==VK_PIPELINE_BIND_POINT_GRAPHICS && pipeline) {
        using K=detroitvr::profile::record::Kind;
        DVR_RECORD(classify_draw(pipeline->display_program ? K::Display : !pipeline->attachment_writes_only ?
            K::Storage : pipeline->indexed_matrix_reader ? K::Matrix : K::Draw));
    }
#endif
    if(stock_only && point==VK_PIPELINE_BIND_POINT_GRAPHICS && flat_recorder::enabled.load(std::memory_order_relaxed)) {
        using P=flat_recorder::Phase;
        flat_recorder::count(!pipeline ? P::UnknownDraw : !pipeline->attachment_writes_only ? P::StorageDraw :
            pipeline->indexed_matrix_reader ? P::DepthDraw : P::OtherDraw,1);
    }
    if(command.stock_binds && point==VK_PIPELINE_BIND_POINT_GRAPHICS)
        apply_stock_binds(command,!stock_only || (pipeline && pipeline->display_program));
    auto& calls=command.camera_recording.calls;
    if(stock_only && command.stock_call_hint>1 && calls.empty())
        calls.reserve(command.stock_call_hint);
    // These draws only inspect the locked descriptor snapshot. Build them
    // in place instead of moving the whole private replay record per mesh.
    // Leave calls which can invoke a host reader unpublished until complete.
    const bool in_place=stock_only && point==VK_PIPELINE_BIND_POINT_GRAPHICS && pipeline &&
        pipeline->attachment_writes_only && !pipeline->display_program;
    std::optional<RecordedCameraCommand> pending;
    auto& call=in_place ? calls.emplace_back() : pending.emplace();
    call.order=++command.order;call.kind=kind;call.potential_work=potential_work;call.access_reflected=pipeline!=nullptr;
    const auto append=[&](size_t extra) {
        const auto bytes=sizeof(RecordedCameraCommand)+call.buffers.size()*sizeof(ShaderBufferAccess)+extra;
        if(bytes>kRecordedBytes-m_recorded_bytes) {
            if(in_place) calls.pop_back();
            unsupported();return;
        }
        if(!in_place) calls.push_back(std::move(call));
        ++m_recorded_calls;
        command.camera_bytes+=bytes;m_recorded_bytes+=bytes;
    };
    if(point==VK_PIPELINE_BIND_POINT_GRAPHICS)
        call.packed_world_transaction=std::exchange(command.next_packed_world_transaction,0);
    if(potential_work) call.atlas_schedule=atlas_schedule;
    call.inside_render_pass=command.inside_render_pass;
    if (kind==ShaderCommand::Draw) call.draw=draw;
    if (kind==ShaderCommand::Dispatch) call.dispatch=dispatch;
    if (point == VK_PIPELINE_BIND_POINT_GRAPHICS) call.render_scope = command.render_scope;
    if(m_draw_journal && kind==ShaderCommand::DrawIndexed && potential_work) {
        ++m_draw_window.indexed_draws;
        if(pipeline) {
            ++m_draw_window.indexed_pipelines;
            m_draw_window.indexed_camera_inputs+=pipeline->indexed_matrix_reader;
            m_draw_window.packed_writer_draws+=pipeline->scene_zone_writer_slots!=0;
        }
    }
    if(pipeline) {
        if(m_draw_journal && kind==ShaderCommand::DrawIndexed && indexed && pipeline->walking_probe_pipeline)
            call.walking_probe_draw=indexed->indices==672 && indexed->instances==1 && !indexed->first_index &&
                !indexed->vertex_offset && !indexed->first_instance;
        call.pipeline=command.pipelines.at(point).first;call.pipeline_generation=pipeline->generation;
        call.attachment_writes_only=pipeline->attachment_writes_only && !command.conditional_scope_seen;
        call.direct_pass_matrix_reader=pipeline->direct_pass_matrix_reader && !command.conditional_scope_seen;
        if(!command.conditional_scope_seen && original_bindings) {
            call.original_matrix_writer=pipeline->generated_replay_program==1 && kind==ShaderCommand::Dispatch &&
                !call.inside_render_pass;
            call.original_matrix_reader=pipeline->indexed_matrix_reader &&
                (kind==ShaderCommand::DrawIndexed || kind==ShaderCommand::DrawIndexedIndirect);
            if(stock_only && call.original_matrix_reader) {
                // Match the submit-time witness filter early. Keep the draw
                // and all its writes even when we don't need B52/B24.
                if(call.render_scope)
                    call.original_matrix_reader=std::ranges::any_of(call.render_scope->attachments,[](const auto& a) {
                        return a.roles==DepthStencil && a.image.format==VK_FORMAT_D32_SFLOAT_S8_UINT;
                    });
                else if(command.inherited_without_stock_depth) call.original_matrix_reader=false;
            }
        }
        if(!stock_only && potential_work && pipeline->scene_zone_writer_slots && !command.conditional_scope_seen) {
            call.scene_zone_writer_slots=pipeline->scene_zone_writer_slots;
            call.scene_zone_object_bytes=pipeline->scene_zone_object_bytes;
            call.zone_bindings={zone_binding(cb,0,52),zone_binding(cb,1,33)};
        }
        if((call.original_matrix_reader || cloth || census || (!stock_only && (pipeline->indexed_matrix_reader ||
            pipeline->indexed_position_table || call.scene_zone_writer_slots))) &&
           potential_work && !command.conditional_scope_seen) {
            if(kind==ShaderCommand::DrawIndexed && indexed && !indirect)
                call.indexed=*indexed;
            if(kind==ShaderCommand::DrawIndexedIndirect && indirect && !indexed &&
                indirect->count && indirect->count<=32 && !(indirect->offset%4) &&
                (indirect->count==1 || (indirect->stride>=sizeof(VkDrawIndexedIndirectCommand) && !(indirect->stride%4)))) {
                const auto b=m_buffers.find(indirect->buffer);
                constexpr auto argument_size=sizeof(VkDrawIndexedIndirectCommand);
                const auto size=VkDeviceSize(indirect->count-1)*indirect->stride+argument_size;
                if(b!=m_buffers.end() && (b->second.usage&VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT) && size<=4096)
                    if(const auto range=buffer_slice(indirect->buffer,indirect->offset,size))
                        call.indexed=RecordedCameraCommand::IndexedIndirectSource{*range,indirect->count,indirect->stride};
            }
        }
        call.display_program=pipeline->display_program;
        call.attachment_color=pipeline->attachment_color;
        if (call.display_program) {
            call.display_raster=command.display_raster.snapshot(pipeline->display_raster);
            if (pipeline->display_vertices.valid && kind==ShaderCommand::Draw && draw &&
                draw->vertices==4 && draw->instances==1 && !draw->first_vertex && !draw->first_instance) {
                const auto binding=command.vertices.find(pipeline->display_vertices.binding);
                if (binding!=command.vertices.end() && !binding->second.offset) {
                    const auto publication=m_display_vertices.find(binding->second.buffer);
                    if (publication!=m_display_vertices.end() &&
                        publication->second->slice.size==PrivateDisplayVertexLayout::bytes &&
                        publication->second->slice.buffer_generation==binding->second.generation &&
                        display_vertices_current(*publication->second)) call.display_vertices=publication->second;
                }
            }
        }
        if(stock_only) {
            if(potential_work) {
                if(kind==ShaderCommand::Dispatch) {
                    call.skinning_writer=skinning_writer(command,*pipeline,call);
                    if(!command.conditional_scope_seen && !call.inside_render_pass &&
                       (pipeline->temporal_program==QuanticTemporalShader::MonoTaa ||
                        stock_current_taa(pipeline->temporal_program)))
                        call.temporal_program=pipeline->temporal_program;
                }
                const bool taa=stock_current_taa(call.temporal_program) ||
                    call.temporal_program==QuanticTemporalShader::MonoTaa;
                call.stock_grade=kind==ShaderCommand::Dispatch && !command.conditional_scope_seen &&
                    pipeline->scene_color_program==QuanticSceneColorShader::ViewportGrade;
                call.stock_focus=kind==ShaderCommand::Dispatch && !command.conditional_scope_seen && pipeline->stock_focus();
                call.stock_bloom=kind==ShaderCommand::Dispatch && !command.conditional_scope_seen &&
                    pipeline->scene_color_program==QuanticSceneColorShader::BloomComposite;
                const auto observation=(call.display_program || call.original_matrix_writer || taa) ? BufferObservation::Full :
                    (call.original_matrix_reader || cloth) && call.indexed ? BufferObservation::StockMatrixConsumer : BufferObservation::Writes;
                if((observation==BufferObservation::StockMatrixConsumer || (census && call.indexed)) && command.index &&
                   stock_display_launch.load(std::memory_order_relaxed)==StockDisplayLaunch::Geometry) {
                    call.geometry=std::make_shared<RecordedCameraCommand::GeometrySource>(
                        pipeline->shader_digest_prefixes[0],pipeline->shader_digest_prefixes[4],*command.index);
                }
                if(observation==BufferObservation::Writes && call.attachment_writes_only) {
                    call.buffer_bindings_complete=true;
                } else if(!call.skinning_writer) {
                    std::optional<RecordedCameraCommand::ZoneBinding> pos,tan;
                    const bool geometry=observation==BufferObservation::StockMatrixConsumer &&
                        (pipeline->indexed_position_table ||
                            (call.geometry && stock_reader(call.geometry->vs)!=StockReader::Unknown));
                    if(auto buffers=resolved_buffer_accesses(command,*pipeline,&call.buffer_rejection,geometry ? &pos : nullptr,
                            geometry ? &tan : nullptr,false,observation)) {
                        call.buffers=std::move(*buffers);call.position_table=pos;call.tangent_table=tan;
                        call.buffer_bindings_complete=!pos && !tan;
                    }
                }
                if(call.attachment_writes_only && !call.display_program) {
                    static const auto no_images=std::make_shared<const ImageAccessList>();
                    call.images=no_images;call.image_bindings_complete=true;
                } else if(auto images=shader_image_accesses(cb,point,&call.image_rejection,false,
                    !call.display_program && !call.original_matrix_writer && !taa && !call.stock_grade &&
                    !call.stock_focus && !call.stock_bloom)) {
                    call.images=std::move(images);call.image_bindings_complete=true;
                }
                if(kind==ShaderCommand::Dispatch && pipeline->scene_color_program==QuanticSceneColorShader::ViewportGrade) {
                    command.hud={};
                    if(command.replay_primary && !command.conditional_scope_seen && !call.inside_render_pass &&
                        call.images && m_draw_journal && !m_retain_draw_submits && !m_material_uploads) {
                        for(const auto& a:*call.images) {
                            const auto& i=a.image;
                            if(a.set || a.binding!=16 || a.element || a.read_only || a.update_after_bind ||
                                a.type!=VK_DESCRIPTOR_TYPE_STORAGE_IMAGE || !i.image || !i.image_generation ||
                                i.format!=VK_FORMAT_R16G16B16A16_SFLOAT || i.samples!=VK_SAMPLE_COUNT_1_BIT ||
                                i.subresource.baseMipLevel || i.subresource.baseArrayLayer || i.subresource.layerCount!=1) continue;
                            command.hud.graded=i.image;
                            command.hud.generation=i.image_generation;
                            command.hud.size={i.extent.width,i.extent.height};
                            command.hud.pending=true;
                            break;
                        }
                    }
                }
            }
            if(sample_depth) command.depth_samples.observe(call);
            watch_stock_matrix_inputs(call,read_coherent_uniform);
            append(0);
            return;
        }
        call.temporal_program=pipeline->temporal_program;
        call.motion_program=pipeline->motion_program;
        call.occlusion_writer=pipeline->occlusion_writer && !command.conditional_scope_seen;
        call.occlusion_preparation=pipeline->occlusion_preparation && !command.conditional_scope_seen;
        if(!command.conditional_scope_seen && command.inside_render_pass &&
            (kind==ShaderCommand::Draw || kind==ShaderCommand::DrawIndexed))
            call.occlusion_color_outputs=pipeline->occlusion_color_outputs;
        if(!command.conditional_scope_seen && (kind==ShaderCommand::Draw || kind==ShaderCommand::DrawIndexed))
            call.scene_zone_reflection=pipeline->scene_zone_reflection;
        if(call.scene_zone_reflection) command.reflection_seen=true;
        call.reflection_auxiliary=pipeline->reflection_auxiliary;
        call.draw_bindings=snapshot_draw_bindings(command,*pipeline,call);
        call.occlusion_downsample=pipeline->occlusion_downsample && !command.conditional_scope_seen;
        call.occlusion_tile_reduce=pipeline->occlusion_tile_reduce && !command.conditional_scope_seen;
        if(!command.conditional_scope_seen && !command.inside_render_pass && kind==ShaderCommand::Dispatch) {
            const auto pass=pipeline->reflection_cluster_pass;
            if(pass && pass<=7 && dispatch==std::array{pass==7 ? 1u : pass>=4 ? 270u : 1080u,1u,1u})
                call.reflection_cluster_pass=pass;
        }
        const bool half_depth=call.motion_program==QuanticMotionShader::AoReduceFragment ||
            call.motion_program==QuanticMotionShader::SsrDepthFragment;
        if(call.motion_program==QuanticMotionShader::RawDepthCopy || half_depth)
            call.display_raster=command.display_raster.snapshot(pipeline->display_raster);
        if(potential_work && kind==ShaderCommand::Dispatch)
            call.skinning_writer=skinning_writer(command,*pipeline,call);
        // Retain the input walk when it was requested for diagnostics; the
        // image graph only needs the original dispatch's writable intervals.
        if(original_bindings && call.indexed && call.attachment_writes_only)
            call.depth_alpha=depth_alpha_tables(cb);
        if(potential_work && (!call.skinning_writer || m_skinning_probe ||
            flat_recorder::detailed_skinning_audit.load(std::memory_order_relaxed))) {
            std::optional<RecordedCameraCommand::ZoneBinding> position,tangent;
            const bool candidates=pipeline->indexed_position_table && call.indexed;
            if(auto buffers=shader_buffer_accesses(cb,point,m_draw_journal ? &call.buffer_rejection : nullptr,
                    candidates ? &position : nullptr,candidates ? &tangent : nullptr,bool(call.depth_alpha))) {
                call.buffers=std::move(*buffers);call.buffer_bindings_complete=!position && !tangent && !call.depth_alpha;
                call.position_table=position;
                call.tangent_table=tangent;
                if(call.depth_alpha) call.buffer_rejection={"depth-material-submit-read",1,34,UINT32_MAX};
                else if(position) call.buffer_rejection={"position-table-submit-read",1,39,UINT32_MAX};
            }
        }
        if(pipeline->skinning_variant && !command.camera_recording.skinning &&
            call.buffer_rejection.reason && call.buffer_rejection.set==0 && call.buffer_rejection.binding==25 &&
            call.buffer_rejection.element!=UINT32_MAX && call.dispatch && !command.conditional_scope_seen)
            capture_skinning_audit(command,*pipeline,call);
        if (potential_work) if (auto images = shader_image_accesses(cb, point,m_draw_journal ? &call.image_rejection : nullptr,
                bool(call.depth_alpha))) {
            call.images=std::move(images);call.image_bindings_complete=!call.depth_alpha;
            if(call.depth_alpha) call.image_rejection={"depth-alpha-submit-read",1,12,UINT32_MAX};
        }
        if(m_draw_journal && potential_work && point==VK_PIPELINE_BIND_POINT_COMPUTE && !m_draw_window.density_dispatch &&
            pipeline->shader_digest_prefixes[std::countr_zero(uint32_t{VK_SHADER_STAGE_COMPUTE_BIT})]==0x9f9f0707ba971fccull) {
            // Preserve the density binding even when an earlier command keeps
            // the whole submit out of the proof graph. This is not execution evidence.
            auto& density=m_draw_window.density_dispatch.emplace();
            density.command=cb;density.recording=command.generation;density.event=call.order;
            density.buffers=call.buffer_rejection;density.images=call.image_rejection;
            if(const auto bound=command.sets.find({point,0});bound!=command.sets.end()) {
                density.attempted_set=bound->second.set ? bound->second.set : bound->second.attempted_set;
                density.bind_failure=bound->second.failure;
            } else density.bind_failure="unbound-set";
            if(const auto layout=m_pipeline_layouts.find(pipeline->layout);layout!=m_pipeline_layouts.end() &&
                layout->second.generation==pipeline->layout_generation && !layout->second.sets.empty())
                density.expected_layout=layout->second.sets[0].first;
        }
        if(half_depth && call.render_scope && call.display_raster &&
            kind==ShaderCommand::Draw && draw && draw->vertices==3 && draw->instances==1 &&
            !draw->first_vertex && !draw->first_instance && !command.conditional_scope_seen && potential_work) {
            const auto vertex=command.vertices.find(0);
            if(vertex!=command.vertices.end() && !vertex->second.offset) {
                const auto pub=m_display_vertices.find(vertex->second.buffer);
                if(pub!=m_display_vertices.end() && pub->second->slice.buffer_generation==vertex->second.generation &&
                    pub->second->slice.size==PrivateDepthFootprint::buffer_bytes &&
                    PrivateDepthFootprint::triangle(pub->second->bytes) && display_vertices_current(*pub->second))
                    call.ao_mip0_vertices=pub->second;
            }
        }
        if(call.motion_program==QuanticMotionShader::RawDepthCopy && call.display_raster && call.render_scope &&
            call.render_scope->attachments.size()==1 && call.display_raster->viewport.height>0 &&
            call.display_raster->covers_extent(call.render_scope->attachments.front().image.extent) &&
            kind==ShaderCommand::Draw && draw && draw->vertices==3 && draw->instances==1 &&
            !draw->first_vertex && !draw->first_instance && !command.conditional_scope_seen && potential_work &&
            call.buffer_bindings_complete && call.buffers.size()==1) {
            const auto vertex=command.vertices.find(0);
            const auto& b=call.buffers.front();
            const auto uv=[&]() -> std::optional<RecordedCameraCommand::UniformWitness> {
                if(b.set || b.binding!=52 || b.element || b.range!=PrivateDepthFootprint::constants_bytes ||
                    !b.read_only || b.update_after_bind || b.stages!=VK_SHADER_STAGE_VERTEX_BIT) return {};
                const auto slice=buffer_slice(b.buffer,b.offset,b.range);
                if(!slice) return {};
                RecordedCameraCommand::UniformWitness out;out.constants=*slice;
                const auto source=resolve(cb,point,0,52,0);
                if(source && source_slice(*source)==slice && source->set==b.descriptor_set &&
                    PrivateDepthFootprint::identity_uv(source->bytes)) {
                    out.contents=source->generation.contents;out.producer=source->producer;
                    return out;
                }
                const auto mem=m_memories.find(slice->allocation);
                if(mem==m_memories.end() || !read_coherent_uniform) return {};
                const auto pointer=coherent_uniform_pointer(*slice,mem->second.map_generation);
                if(!pointer) return {};
                out.mapped_bytes.resize(PrivateDepthFootprint::constants_bytes);
                if(!read_coherent_uniform(pointer,out.mapped_bytes.data(),out.mapped_bytes.size()) ||
                    !PrivateDepthFootprint::identity_uv(out.mapped_bytes)) return {};
                out.map_generation=mem->second.map_generation;out.reader=read_coherent_uniform;
                return out;
            };
            if(vertex!=command.vertices.end() && !vertex->second.offset) {
                const auto pub=m_display_vertices.find(vertex->second.buffer);
                if(pub!=m_display_vertices.end() && pub->second->slice.buffer_generation==vertex->second.generation &&
                    pub->second->slice.size==PrivateDepthFootprint::buffer_bytes &&
                    PrivateDepthFootprint::triangle(pub->second->bytes) && display_vertices_current(*pub->second)) {
                    if(auto witness=uv()) {
                        call.display_vertices=pub->second;
                        call.raw_depth_uv=std::move(witness);
                    }
                }
            }
        }
        if(pipeline->neutral_velocity_program && !command.conditional_scope_seen && potential_work && kind==ShaderCommand::Draw && draw &&
            draw->vertices==3 && draw->instances==1 && !draw->first_vertex && !draw->first_instance &&
            call.buffers.size()==2 && call.buffer_bindings_complete && call.images && call.images->empty()) {
            auto raster=command.display_raster.snapshot(pipeline->display_raster);
            using Witness=RecordedCameraCommand::UniformWitness;
            std::array<Witness,2> witnesses;
            const auto check=[&](uint32_t index) {
                const auto stage=index ? VK_SHADER_STAGE_FRAGMENT_BIT : VK_SHADER_STAGE_VERTEX_BIT;
                const auto binding=52u+index;
                const auto b=std::find_if(call.buffers.begin(),call.buffers.end(),[&](const auto& v) {
                    return !v.set && v.binding==binding && !v.element && v.stages==stage && v.read_only &&
                        !v.update_after_bind && (v.usage&VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
                });
                if(b==call.buffers.end()) return false;
                const auto slice=buffer_slice(b->buffer,b->offset,b->range);
                if(!slice || slice->size<(index ? 8u : 4u) || slice->size>128) return false;
                const auto mem=m_memories.find(slice->allocation);
                if(mem==m_memories.end() || !mem->second.valid || mem->second.gpu_written) return false;
                const auto value_ok=[&](std::span<const std::byte> bytes) {
                    if(index) return std::all_of(bytes.begin(),bytes.begin()+8,[](auto b){return b==std::byte{};});
                    float z{};
                    std::memcpy(&z,bytes.data(),sizeof(z));
                    return std::isfinite(z) && z>=0 && z<=1;
                };
                auto& w=witnesses[index];
                w.constants=*slice;
                const auto source=resolve(cb,point,0,binding,0);
                if(source && source_slice(*source)==slice && source->set==b->descriptor_set &&
                    source->bytes.size()==slice->size && value_ok(source->bytes)) {
                    w.contents=source->generation.contents;w.producer=source->producer;return true;
                }
                const auto ptr=coherent_uniform_pointer(*slice,mem->second.map_generation);
                if(!ptr || !read_coherent_uniform) return false;
                w.mapped_bytes.resize(size_t(slice->size));
                if(!read_coherent_uniform(ptr,w.mapped_bytes.data(),w.mapped_bytes.size()) || !value_ok(w.mapped_bytes)) return false;
                w.map_generation=mem->second.map_generation;w.reader=read_coherent_uniform;
                return true;
            };
            if(raster && check(0) && check(1)) {
                call.neutral_velocity=std::make_shared<const std::array<Witness,2>>(std::move(witnesses));
                call.display_raster=raster;
            }
        }
        const bool mip_base=call.temporal_program==QuanticTemporalShader::NativeSsrMip0;
        if((mip_base || call.temporal_program==QuanticTemporalShader::NativeSsrDownsample) &&
            kind==ShaderCommand::Dispatch && call.dispatch && call.images && call.buffer_bindings_complete &&
            call.buffers.size()==1 && !call.inside_render_pass && !command.conditional_scope_seen &&
            command.level==VK_COMMAND_BUFFER_LEVEL_PRIMARY) {
            const auto& b=call.buffers.front();
            const auto out_slot=mip_base ? 18u : 16u;
            const auto out=std::find_if(call.images->begin(),call.images->end(),[&](const auto& i) {
                return !i.set && !i.element && i.binding==out_slot && !i.read_only && !i.update_after_bind &&
                    i.stages==VK_SHADER_STAGE_COMPUTE_BIT && i.type==VK_DESCRIPTOR_TYPE_STORAGE_IMAGE &&
                    i.layout==VK_IMAGE_LAYOUT_GENERAL && i.image.format==VK_FORMAT_R32_UINT &&
                    i.image.storage_format==VK_FORMAT_R32_UINT && i.image.subresource.levelCount==1 &&
                    i.image.subresource.aspectMask==VK_IMAGE_ASPECT_COLOR_BIT && !i.image.subresource.baseArrayLayer &&
                    i.image.subresource.layerCount==1 && i.image.samples==VK_SAMPLE_COUNT_1_BIT && i.image.extent.depth==1 &&
                    i.descriptor_set==b.descriptor_set && i.binding_generation==b.binding_generation &&
                    i.image.view_generation && i.image.image_generation && i.image.allocation_generation && i.image.memory_size;
            });
            const auto sampler_ok=[&] {
                if(mip_base) return true;
                const auto input=std::find_if(call.images->begin(),call.images->end(),[](const auto& i) {
                    return !i.set && !i.element && !i.binding && i.read_only && !i.update_after_bind &&
                        i.type==VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER && i.layout==VK_IMAGE_LAYOUT_GENERAL &&
                        i.image.format==VK_FORMAT_E5B9G9R9_UFLOAT_PACK32 && i.image.subresource.levelCount==10 &&
                        !i.image.subresource.baseMipLevel;
                });
                if(input==call.images->end()) return false;
                const auto sampler=m_samplers.find(input->sampler);
                return sampler!=m_samplers.end() && sampler->second.generation==input->sampler_generation &&
                    sampler->second.ssr_lod && input->image.image==out->image.image;
            };
            if(out!=call.images->end() && sampler_ok() && !b.set && !b.element && b.binding==52 &&
                b.read_only && !b.update_after_bind && b.stages==VK_SHADER_STAGE_COMPUTE_BIT &&
                b.range==(mip_base ? 560u : 64u) && b.allocation!=out->image.allocation) {
                RecordedCameraCommand::UniformWitness witness;
                const auto slice=buffer_slice(b.buffer,b.offset,b.range);
                const auto source=resolve(cb,point,0,52,0);
                std::optional<uint32_t> mip;
                if(slice && source && source_slice(*source)==slice && source->set==b.descriptor_set) {
                    mip=private_ssr_mip_footprint(mip_base,source->bytes,*call.dispatch);
                    witness.contents=source->generation.contents;witness.producer=source->producer;
                } else if(slice && read_coherent_uniform) {
                    witness.mapped_bytes.resize(size_t(b.range));
                    if(submit_uniform(b,witness.mapped_bytes,read_coherent_uniform)==slice) {
                        mip=private_ssr_mip_footprint(mip_base,witness.mapped_bytes,*call.dispatch);
                        witness.map_generation=m_memories.at(slice->allocation).map_generation;witness.reader=read_coherent_uniform;
                    }
                }
                if(mip && *mip==out->image.subresource.baseMipLevel && out->image.extent.width==(960u>>*mip) &&
                    out->image.extent.height==(540u>>*mip)) {
                    witness.constants=*slice;
                    call.ssr_mip=std::make_shared<const RecordedCameraCommand::SsrMipPublication>(
                        RecordedCameraCommand::SsrMipPublication{*mip,std::move(witness)});
                }
            }
        }
        const auto color=pipeline->scene_color_program;
        if(color!=QuanticSceneColorShader::Unknown && kind==ShaderCommand::Dispatch &&
            call.dispatch && !call.inside_render_pass &&
            call.images && call.buffer_bindings_complete) {
            const auto bound_image=[&](uint32_t binding,bool read_only,VkDescriptorType type,
                VkFormat view_format,VkFormat storage_format)->const ShaderImageAccess* {
                const ShaderImageAccess* result{};
                for(const auto& i:*call.images) if(!i.set && i.binding==binding) {
                    const auto& r=i.image.subresource;
                    const auto c=i.image.components;
                    const auto identity=[](VkComponentSwizzle swizzle,VkComponentSwizzle channel) {
                        return swizzle==VK_COMPONENT_SWIZZLE_IDENTITY || swizzle==channel;
                    };
                    if(result || i.element || i.read_only!=read_only || i.type!=type || i.update_after_bind ||
                        i.stages!=VK_SHADER_STAGE_COMPUTE_BIT || !i.image.image || !i.image.allocation ||
                        !i.image.image_generation || !i.image.allocation_generation || !i.image.memory_size ||
                        i.image.swapchain || i.image.format!=view_format || i.image.storage_format!=storage_format ||
                        !identity(c.r,VK_COMPONENT_SWIZZLE_R) || !identity(c.g,VK_COMPONENT_SWIZZLE_G) ||
                        !identity(c.b,VK_COMPONENT_SWIZZLE_B) || !identity(c.a,VK_COMPONENT_SWIZZLE_A) ||
                        r.aspectMask!=VK_IMAGE_ASPECT_COLOR_BIT || r.baseMipLevel || !r.levelCount ||
                        (r.levelCount!=1 && !(read_only && color==QuanticSceneColorShader::MotionBlurFinish)) ||
                        r.baseArrayLayer || r.layerCount!=1 || i.image.extent.depth!=1 ||
                        i.image.samples!=VK_SAMPLE_COUNT_1_BIT ||
                        (!read_only && i.layout!=VK_IMAGE_LAYOUT_GENERAL)) return nullptr;
                    result=&i;
                }
                return result;
            };
            constexpr auto hdr=VK_FORMAT_R16G16B16A16_SFLOAT;
            const bool packed=color==QuanticSceneColorShader::MotionBlurFinish;
            const bool ssr=color==QuanticSceneColorShader::SsrComposite;
            const bool tiles=color==QuanticSceneColorShader::SsrTileDilation;
            const bool ssr_filter=color==QuanticSceneColorShader::SsrFilter;
            const auto primary_format=tiles ? VK_FORMAT_R8_UINT : hdr;
            const auto in=bound_image(quantic_scene_color_binding(color),true,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                packed ? VK_FORMAT_E5B9G9R9_UFLOAT_PACK32 : primary_format,packed ? VK_FORMAT_R32_UINT : primary_format);
            const auto output_format=ssr ? VK_FORMAT_R32_UINT : primary_format;
            const auto out=bound_image(16,false,VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,output_format,output_format);
            const auto ibl=ssr ? bound_image(3,true,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                VK_FORMAT_E5B9G9R9_UFLOAT_PACK32,VK_FORMAT_R32_UINT) : nullptr;
            const auto footprint=[&](uint32_t slot,VkFormat format,uint32_t width,uint32_t height) {
                const auto bound=bound_image(slot,true,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,format,format);
                return bound && bound->image.extent.width==width && bound->image.extent.height==height;
            };
            const bool filter_inputs=!ssr_filter || (footprint(1,VK_FORMAT_R32_UINT,1920,1080) &&
                footprint(2,VK_FORMAT_R8_UINT,120,68) && footprint(3,VK_FORMAT_B8G8R8A8_SRGB,1920,1080));
            if(in && out && filter_inputs && (!ssr || (ibl && ibl->image.extent.width==out->image.extent.width &&
                ibl->image.extent.height==out->image.extent.height)) && in->image.image!=out->image.image &&
                in->image.extent.width==out->image.extent.width && in->image.extent.height==out->image.extent.height &&
                std::count_if(call.images->begin(),call.images->end(),[](const auto& i){return !i.read_only;})==1 &&
                // Reject in-place or allocation-aliasing inputs, even for a
                // secondary LUT. Coverage alone cannot justify such a pass.
                std::none_of(call.images->begin(),call.images->end(),[&](const auto& i) {
                    if(!i.read_only) return false;
                    if(!i.image.allocation || !i.image.allocation_generation || !i.image.memory_size) return true;
                    if(i.image.allocation!=out->image.allocation) return false;
                    const auto a=i.image.memory_offset,b=out->image.memory_offset;
                    return a>=b ? a-b<out->image.memory_size : b-a<i.image.memory_size;
                })) {
                const auto uniform=std::find_if(call.buffers.begin(),call.buffers.end(),[](const auto& b) {
                    return !b.set && b.binding==52 && !b.element && b.read_only && !b.update_after_bind &&
                        b.stages==VK_SHADER_STAGE_COMPUTE_BIT && (b.usage&VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
                });
                const auto coverage=[&](std::span<const std::byte> bytes) {
                    return quantic_full_scene_color_dispatch(color,bytes,out->image.extent.width,
                        out->image.extent.height,*call.dispatch);
                };
                if(uniform!=call.buffers.end() && uniform->allocation!=out->image.allocation) {
                    const auto constants=resolve(cb,point,0,52,0);
                    const auto slice=buffer_slice(uniform->buffer,uniform->offset,uniform->range);
                    if(slice && constants && source_slice(*constants)==slice && constants->set==uniform->descriptor_set) {
                        if(coverage(constants->bytes))
                            call.scene_color=RecordedCameraCommand::SceneColorPublication{color,*slice,
                                constants->generation.contents,constants->producer};
                    } else if(slice && read_coherent_uniform && slice->size<=max_scene_color_constants) {
                        const auto m=m_memories.find(slice->allocation);
                        if(m!=m_memories.end())
                            if(const auto ptr=coherent_uniform_pointer(*slice,m->second.map_generation)) {
                                std::array<std::byte,max_scene_color_constants> bytes;
                                if(read_coherent_uniform(ptr,bytes.data(),size_t(slice->size)) &&
                                    coverage(std::span(bytes).first(size_t(slice->size)))) {
                                    auto& p=call.scene_color.emplace();
                                    p.program=color;p.constants=*slice;p.map_generation=m->second.map_generation;
                                    p.reader=read_coherent_uniform;
                                    p.mapped_bytes.assign(bytes.begin(),bytes.begin()+size_t(slice->size));
                                }
                            }
                    }
                }
            }
        }
    }
    if(potential_work && call.access_reflected) for(auto& source:camera_sources(cb,point)) {
        auto cached=std::find_if(command.camera_sources.begin(),command.camera_sources.end(),[&](const auto& old){
            const auto& a=old->source;const auto& b=source.source;
            return old->contract==source.contract && old->pipeline==source.pipeline && old->pipeline_generation==source.pipeline_generation &&
                a.generation==b.generation && a.producer==b.producer && a.set==b.set && a.buffer==b.buffer &&
                a.offset==b.offset && a.range==b.range && a.dynamic_offsets==b.dynamic_offsets;
        });
        if(cached==command.camera_sources.end()) {
            const auto& s=source.source;
            const size_t bytes=sizeof(CameraSource)+s.bytes.size()+s.bindings.size()*sizeof(VkDescriptorSetLayoutBinding)+
                s.initialized.size()*sizeof(CameraDescriptorElements)+s.dynamic_offsets.size()*sizeof(uint32_t);
            if(bytes>kRecordedBytes-m_recorded_bytes) {unsupported();return;}
            auto owned=std::make_shared<const CameraSource>(std::move(source));
            command.camera_sources.push_back(owned);call.cameras.push_back(std::move(owned));
            command.camera_bytes+=bytes;m_recorded_bytes+=bytes;
        } else call.cameras.push_back(*cached);
    }
    watch_stock_matrix_inputs(call,read_coherent_uniform);
    size_t neutral_bytes{};
    if(call.neutral_velocity) {
        neutral_bytes=sizeof(*call.neutral_velocity);
        for(const auto& w:*call.neutral_velocity) neutral_bytes+=w.mapped_bytes.size();
    }
    append(neutral_bytes+call.cameras.size()*sizeof(std::shared_ptr<const CameraSource>)+
        (call.scene_color ? call.scene_color->mapped_bytes.size() : 0)+
        (call.ssr_mip ? sizeof(*call.ssr_mip)+call.ssr_mip->uniform.mapped_bytes.size() : 0)+
        (call.raw_depth_uv ? call.raw_depth_uv->mapped_bytes.size() : 0)+
        (call.draw_bindings ? call.draw_bindings->bytes() : 0));
}

std::optional<PrivateCameraResources::CameraRecording> PrivateCameraResources::recorded_camera_commands(VkCommandBuffer cb) const try {
    std::scoped_lock guard(m_mutex);const auto c=m_commands.find(cb);
    if(m_failed || c==m_commands.end() || !c->second.executable) return {};
    const auto& recorded=c->second.recorded();
    for (const auto& use : recorded.executions) {
        const auto child=m_commands.find(use.command);
        if (!use.recording || child==m_commands.end() || !child->second.executable ||
            child->second.generation!=use.recording_generation) return {};
    }
    return recorded;
} catch(...) { return {}; }

std::optional<PrivateCameraResources::RecordedCameraCommand> PrivateCameraResources::temporal_command(
    VkCommandBuffer cb,std::array<uint32_t,3> groups,QuanticTemporalShader program) const try {
    std::scoped_lock guard(m_mutex);
    const auto command=m_commands.find(cb);
    const auto* pipeline=bound_pipeline(cb,VK_PIPELINE_BIND_POINT_COMPUTE);
    if(m_failed || !pipeline || pipeline->temporal_program!=program ||
        command==m_commands.end() || !command->second.recording || command->second.order==UINT64_MAX) return {};
    RecordedCameraCommand c;c.order=command->second.order+1;c.kind=ShaderCommand::Dispatch;
    c.potential_work=groups[0] && groups[1] && groups[2];c.dispatch=groups;c.access_reflected=true;
    c.pipeline=command->second.pipelines.at(VK_PIPELINE_BIND_POINT_COMPUTE).first;c.pipeline_generation=pipeline->generation;
    c.temporal_program=pipeline->temporal_program;c.inside_render_pass=command->second.inside_render_pass;
    if(auto buffers=shader_buffer_accesses(cb,VK_PIPELINE_BIND_POINT_COMPUTE)) {c.buffers=std::move(*buffers);c.buffer_bindings_complete=true;}
    c.images=shader_image_accesses(cb,VK_PIPELINE_BIND_POINT_COMPUTE);c.image_bindings_complete=c.images!=nullptr;
    return c;
} catch(...) {return {};}

std::optional<PrivateCameraResources::SsrRaySource> PrivateCameraResources::ssr_ray_source(
    VkCommandBuffer cb,std::array<uint32_t,3> groups,HostReader read) const try {
    const auto guard=lock();
    constexpr auto compute=VK_PIPELINE_BIND_POINT_COMPUTE;
    const auto call=temporal_command(cb,groups,QuanticTemporalShader::NativeSsrRays);
    auto bound=bound_set(cb,compute,0);
    if(!call || !bound || groups!=std::array{120u,68u,1u} || !call->buffer_bindings_complete ||
        !call->image_bindings_complete || call->inside_render_pass || !call->images ||
        call->buffers.size()!=1 || call->images->size()!=9) return {};
    const auto& cmd=m_commands.at(cb);
    if(cmd.conditional_scope_seen || cmd.level!=VK_COMMAND_BUFFER_LEVEL_PRIMARY) return {};
    const auto& b=call->buffers.front();
    if(b.set || b.element || b.binding!=52 || b.update_after_bind || !b.read_only ||
        b.descriptor_set!=bound->set || b.binding_generation!=bound->binding_generation ||
        b.stages!=VK_SHADER_STAGE_COMPUTE_BIT || b.range!=PrivateSsrRayConstants{}.size()) return {};
    SsrRaySource result;
    uint32_t slots{};
    const auto identity=[](VkComponentSwizzle actual,VkComponentSwizzle component) {
        return actual==VK_COMPONENT_SWIZZLE_IDENTITY || actual==component;
    };
    const auto overlap=[](const ImageSlice& a,const ImageSlice& b) {
        return a.image==b.image || (a.allocation==b.allocation &&
            (a.memory_offset>=b.memory_offset ? a.memory_offset-b.memory_offset<b.memory_size :
                b.memory_offset-a.memory_offset<a.memory_size));
    };
    for(const auto& a:*call->images) {
        const auto& i=a.image;
        const auto& r=i.subresource;
        if(a.binding>=32 || (slots&(1u<<a.binding)) || a.set || a.element || a.update_after_bind ||
            a.descriptor_set!=bound->set || a.binding_generation!=b.binding_generation ||
            a.stages!=VK_SHADER_STAGE_COMPUTE_BIT || !i.image || !i.view || !i.allocation ||
            !i.view_generation || !i.image_generation || !i.allocation_generation || !i.memory_size ||
            i.swapchain || i.extent.depth!=1 || i.samples!=VK_SAMPLE_COUNT_1_BIT ||
            r.aspectMask!=VK_IMAGE_ASPECT_COLOR_BIT || r.baseMipLevel || r.baseArrayLayer || r.layerCount!=1 ||
            r.levelCount!=(a.binding==0 ? 10u : 1u) ||
            !identity(i.components.r,VK_COMPONENT_SWIZZLE_R) || !identity(i.components.g,VK_COMPONENT_SWIZZLE_G) ||
            !identity(i.components.b,VK_COMPONENT_SWIZZLE_B) || !identity(i.components.a,VK_COMPONENT_SWIZZLE_A)) return {};
        slots|=1u<<a.binding;
        if(a.binding<16) {
            if(!a.read_only || a.type!=VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER ||
                !sampler_current(a.sampler,a.sampler_generation) ||
                (a.layout!=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL && a.layout!=VK_IMAGE_LAYOUT_GENERAL)) return {};
        } else if(a.read_only || a.type!=VK_DESCRIPTOR_TYPE_STORAGE_IMAGE || a.layout!=VK_IMAGE_LAYOUT_GENERAL ||
            i.allocation==b.allocation || std::any_of(call->images->begin(),call->images->end(),[&](const auto& other){
                return a.binding!=other.binding && overlap(i,other.image);
            })) return {};
        switch(a.binding) {
        case 0:
            if(i.storage_format!=VK_FORMAT_R32_UINT || i.format!=VK_FORMAT_E5B9G9R9_UFLOAT_PACK32 ||
                i.extent.width!=960 || i.extent.height!=540) return {};
            break;
        case 2: case 16: case 17: {
            const auto format=a.binding==2 ? VK_FORMAT_R16_SFLOAT :
                a.binding==16 ? VK_FORMAT_R16G16B16A16_SFLOAT : VK_FORMAT_R16G16_SFLOAT;
            if(i.format!=format || i.storage_format!=format || i.extent.width!=960 || i.extent.height!=540) return {};
            break;
        }
        case 10:
            if(i.format!=VK_FORMAT_R16G16_SFLOAT || i.storage_format!=i.format ||
                i.extent.width!=1920 || i.extent.height!=1080 || !a.sampler_lod_zero || !a.sampler_nearest_clamp) return {};
            result.motion=a;
            break;
        }
    }
    if(slots!=0x3046fu) return {};
    const auto slice=buffer_slice(b.buffer,b.offset,b.range);
    if(!slice) return {};
    result.bound=std::move(*bound);result.uniform=b;result.witness.constants=*slice;
    const auto source=resolve(cb,compute,0,52,0);
    if(source && source->set==b.descriptor_set && source_slice(*source)==slice &&
        source->bytes.size()==result.native.size()) {
        std::ranges::copy(source->bytes,result.native.begin());
        result.witness.contents=source->generation.contents;result.witness.producer=source->producer;
    } else {
        if(submit_uniform(b,result.native,read)!=slice) return {};
        result.witness.reader=read;
        result.witness.map_generation=m_memories.at(slice->allocation).map_generation;
        result.witness.mapped_bytes.assign(result.native.begin(),result.native.end());
    }
    return result;
} catch(...) {return {};}

std::optional<PrivateCameraResources::CommandPoint> PrivateCameraResources::ssr_ray_dispatched(
    VkCommandBuffer cb,std::array<uint32_t,3> groups,const SsrRaySource& source,const PrivateCameraDescriptor& descriptor,
    const PrivateCameraSharedBuffer& constants,const PrivateCameraSharedImage& zero_motion,uint64_t transaction,
    const PrivateSsrRayConstants& applied_bytes) try {
    const auto guard=lock();
    auto live=ssr_ray_source(cb,groups,source.witness.reader);
    if(!live || !transaction || live->bound.command.recording!=source.bound.command.recording ||
        live->bound.command.pipeline!=source.bound.command.pipeline ||
        live->bound.command.pipeline_generation!=source.bound.command.pipeline_generation ||
        live->bound.set!=source.bound.set || live->bound.generation!=source.bound.generation ||
        live->bound.offsets!=source.bound.offsets || live->native!=source.native ||
        live->witness.constants!=source.witness.constants ||
        live->witness.contents!=source.witness.contents || live->witness.producer!=source.witness.producer ||
        live->witness.map_generation!=source.witness.map_generation || constants.size()!=source.native.size() ||
        !descriptor.set || descriptor.set!=descriptor.updates.set() || !observe_private(constants) ||
        !observe_private(zero_motion)) return {};
    const auto motion=image_slice(zero_motion.view());
    const auto private_ubo=buffer_slice(constants.buffer(),0,source.native.size());
    const auto allocation=constants.allocation();
    const PrivateCameraBufferBinding buffer{52,0,constants.buffer(),source.native.size(),{}};
    const PrivateCameraImageBinding image{10,0,zero_motion,live->motion.sampler,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    if(!allocation || !private_ubo || !motion || motion->format!=VK_FORMAT_R16G16_SFLOAT ||
        motion->extent.width!=1 || motion->extent.height!=1 ||
        !descriptor.updates.matches(live->bound.set,live->bound.layout,{&buffer,1},{&image,1})) return {};
    auto call=temporal_command(cb,groups,QuanticTemporalShader::NativeSsrRays);
    if(!call || !call->images) return {};
    const auto version=next(),binding=next();
    if(m_failed) return {};
    auto& uniform=call->buffers.front();
    uniform.buffer=private_ubo->buffer;uniform.allocation=private_ubo->allocation;
    uniform.buffer_generation=private_ubo->buffer_generation;uniform.allocation_generation=private_ubo->allocation_generation;
    uniform.offset=uniform.allocation_offset=0;uniform.usage=allocation->usage;
    uniform.descriptor_set=descriptor.set;uniform.descriptor_generation=version;uniform.binding_generation=binding;
    auto images=std::make_shared<ImageAccessList>(*call->images);
    for(auto& i:*images) {
        i.descriptor_set=descriptor.set;i.descriptor_generation=version;i.binding_generation=binding;
        if(i.binding==10) {i.image=*motion;i.layout=image.layout;}
    }
    call->images=std::move(images);
    stereo::Matrix4 projection{};
    std::memcpy(projection.data(),applied_bytes.data(),sizeof(projection));
    call->ssr_ray=std::make_shared<const RecordedCameraCommand::SsrRay>(RecordedCameraCommand::SsrRay{
        transaction,descriptor.updates,live->uniform,std::move(live->witness),constants,zero_motion,projection});
    auto& command=m_commands.at(cb);
    if(!charge_event(command,sizeof(RecordedCameraCommand)+sizeof(RecordedCameraCommand::SsrRay)+
        source.native.size()+sizeof(ShaderBufferAccess)+call->images->size()*sizeof(ShaderImageAccess))) return {};
    call->order=command.order;
    command.camera_recording.calls.push_back(std::move(*call));
    return live->bound.command;
} catch(...) {unsupported();return {};}

std::optional<PrivateCameraResources::CommandPoint> PrivateCameraResources::ssr_dispatched(
    VkCommandBuffer cb,std::array<uint32_t,3> groups,const BoundSet& original,
    const PrivateCameraSharedPipeline& replacement,uint64_t transaction) try {
    const auto guard=lock();
    constexpr auto compute=VK_PIPELINE_BIND_POINT_COMPUTE;
    const auto point=command_point(cb,compute);
    const auto actual=replacement.allocation();
    auto call=temporal_command(cb,groups,QuanticTemporalShader::NativeSsrResolve);
    const auto code=replacement.code();
    if(!transaction || !point || *point!=original.command || !actual || actual->layout!=original.pipeline_layout ||
        !std::ranges::equal(code,shaders::kPrivateSsrResetSpirv) || original.index || !descriptor_current(original) ||
        !call || !call->potential_work || !call->buffer_bindings_complete || !call->image_bindings_complete ||
        call->inside_render_pass || call->buffers.size()!=1 || !call->images) return {};
    const auto& b=call->buffers.front();
    const auto source=resolve(cb,compute,0,52,0);
    if(!source || b.set || b.binding!=52 || b.element || b.update_after_bind || !b.read_only ||
        b.range!=112 || b.descriptor_set!=original.set || source->set!=original.set ||
        source->bytes.size()!=112 || source->buffer!=b.buffer || source->offset!=b.offset) return {};
    const auto slice=source_slice(*source);
    if(!slice || slice!=buffer_slice(b.buffer,b.offset,b.range)) return {};
    // First live milestone uses only the replay-verified 1920x1080 route.
    std::array<float,2> viewport{};
    std::array<int32_t,2> origin{};
    int32_t fringe{};float exposure{};
    std::memcpy(viewport.data(),source->bytes.data(),8);
    std::memcpy(origin.data(),source->bytes.data()+32,8);
    std::memcpy(&fringe,source->bytes.data()+48,4);
    std::memcpy(&exposure,source->bytes.data()+84,4);
    if(viewport!=std::array{960.0f,540.0f} || origin!=std::array<int32_t,2>{} ||
        fringe || !std::isfinite(exposure) || exposure<=0 || groups!=std::array{120u,68u,1u}) return {};
    auto operands=std::make_shared<ImageAccessList>();
    uint32_t seen{};
    for(const auto& i:*call->images) {
        if(i.set || i.element || i.update_after_bind || i.descriptor_set!=original.set ||
            i.stages!=VK_SHADER_STAGE_COMPUTE_BIT || i.binding>=32) return {};
        const auto flag=1u<<i.binding;
        if(seen&flag) return {};
        seen|=flag;
        const auto& image=i.image;
        VkFormat format{};
        switch(i.binding) {
        case 0: format=VK_FORMAT_R16G16B16A16_UINT;break;
        case 4: case 16: format=VK_FORMAT_R16G16B16A16_SFLOAT;break;
        case 5: format=VK_FORMAT_R16G16_SFLOAT;break;
        case 19: format=VK_FORMAT_R8_UINT;break;
        case 1: case 3: case 6: if(!i.read_only) return {};continue;
        default: return {};
        }
        const bool read=i.binding<16;
        const auto& range=image.subresource;
        const auto identity=[](VkComponentSwizzle value,VkComponentSwizzle channel) {
            return value==VK_COMPONENT_SWIZZLE_IDENTITY || value==channel;
        };
        if(!image.image || !image.view || !image.allocation || !image.memory_size || !image.image_generation ||
            !image.view_generation || !image.allocation_generation || image.format!=format ||
            image.storage_format!=(i.binding==0 ? VK_FORMAT_R16G16B16A16_SFLOAT : format) ||
            image.swapchain || image.samples!=VK_SAMPLE_COUNT_1_BIT || image.extent.depth!=1 ||
            range.aspectMask!=VK_IMAGE_ASPECT_COLOR_BIT || range.baseMipLevel || range.levelCount!=1 ||
            range.baseArrayLayer || range.layerCount!=1 || i.read_only!=read ||
            !identity(image.components.r,VK_COMPONENT_SWIZZLE_R) || !identity(image.components.g,VK_COMPONENT_SWIZZLE_G) ||
            !identity(image.components.b,VK_COMPONENT_SWIZZLE_B) || !identity(image.components.a,VK_COMPONENT_SWIZZLE_A) ||
            (read ? i.type!=VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER ||
                (i.layout!=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL && i.layout!=VK_IMAGE_LAYOUT_GENERAL) ||
                !sampler_current(i.sampler,i.sampler_generation) :
                i.type!=VK_DESCRIPTOR_TYPE_STORAGE_IMAGE || i.layout!=VK_IMAGE_LAYOUT_GENERAL)) return {};
        if(i.binding==4 ? (!image.extent.width || !image.extent.height) :
            i.binding==19 ? (image.extent.width!=120 || image.extent.height!=68) :
                            (image.extent.width!=960 || image.extent.height!=540)) return {};
        operands->push_back(i);
    }
    constexpr uint32_t slots=(1u<<0)|(1u<<1)|(1u<<3)|(1u<<4)|(1u<<5)|(1u<<6)|(1u<<16)|(1u<<19);
    if(seen!=slots || operands->size()!=5) return {};
    const auto overlap=[](const auto& a,const auto& b) {
        return a.image==b.image || (a.allocation==b.allocation &&
            (a.memory_offset>=b.memory_offset ? a.memory_offset-b.memory_offset<b.memory_size :
                b.memory_offset-a.memory_offset<a.memory_size));
    };
    for(const auto& dst:*operands) if(!dst.read_only) {
        if(dst.image.allocation==b.allocation ||
            std::any_of(operands->begin(),operands->end(),[&](const auto& other) {
                return other.binding!=dst.binding && overlap(other.image,dst.image);
            })) return {};
    }
    call->images=std::move(operands);
    call->temporal_program=QuanticTemporalShader::SsrCurrentOnly;
    call->ssr_reset=std::make_shared<const RecordedCameraCommand::SsrReset>(RecordedCameraCommand::SsrReset{
        transaction,replacement,{*slice,source->generation.contents,source->producer}});
    auto& command=m_commands.at(cb);
    if(!charge_event(command,sizeof(RecordedCameraCommand)+sizeof(RecordedCameraCommand::SsrReset)+
        sizeof(ShaderBufferAccess)+call->images->size()*sizeof(ShaderImageAccess))) return {};
    call->order=command.order;
    command.camera_recording.calls.push_back(std::move(*call));
    return point;
} catch(...) {unsupported();return {};}

bool PrivateCameraResources::observe_private(const PrivateCameraSharedBuffer& buffer) try {
    auto guard=lock();if(m_failed) return false;
    std::erase_if(m_private_buffers,[](const auto& item){return !item.second.owner;});
    const auto a=buffer.allocation();
    if(!a || !a->device || !a->size || a->memory_size<a->size || m_buffers.contains(a->buffer) || m_memories.contains(a->memory)) return false;
    const auto found=m_private_buffers.find(a->buffer);
    if(found!=m_private_buffers.end()) return found->second.owner.same_allocation(buffer);
    if(m_private_buffers.size()>=kObjects) return false;
    const BufferSlice slice{a->buffer,a->memory,next(),next(),0,a->size,0};
    if(m_failed) return false;
    m_private_buffers.emplace(a->buffer,PrivateBuffer{buffer,slice});return true;
} catch(...) {return false;}

bool PrivateCameraResources::observe_private(const PrivateCameraSharedImage& image) try {
    auto guard=lock();if(m_failed) return false;
    std::erase_if(m_private_images,[](const auto& item){return !item.second.owner;});
    const auto a=image.allocation();
    if(!a || !a->device || !a->memory_size || !a->extent.width || !a->extent.height || !a->usage ||
        m_images.contains(a->image) || m_views.contains(a->view) || m_memories.contains(a->memory)) return false;
    const auto found=m_private_images.find(a->image);
    if(found!=m_private_images.end()) return found->second.owner.same_allocation(image);
    if(m_private_images.size()>=kObjects) return false;
    ImageSlice slice;slice.image=a->image;slice.view=a->view;slice.allocation=a->memory;
    slice.image_generation=next();slice.view_generation=next();slice.allocation_generation=next();
    slice.memory_size=a->memory_size;slice.subresource={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
    slice.extent={a->extent.width,a->extent.height,1};slice.format=a->sampled;slice.storage_format=a->storage;
    slice.samples=VK_SAMPLE_COUNT_1_BIT;slice.sharing=VK_SHARING_MODE_EXCLUSIVE;
    slice.usage=a->usage;
    if(m_failed) return false;
    m_private_images.emplace(a->image,PrivateImage{image,slice});return true;
} catch(...) {return false;}

std::optional<PrivateCameraResources::CommandPoint> PrivateCameraResources::temporal_dispatched(
    VkCommandBuffer cb,std::array<uint32_t,3> groups,const BoundSet& original,
    const PrivateCameraDescriptor& descriptor,const PrivateCameraSharedBuffer& constants,
    const std::array<PrivateCameraSharedImage,3>& previous,uint64_t transaction,uint32_t member,
    const PrivateCameraSharedPipeline& reset_pipeline,std::span<const std::byte> reset_constants) try {
    auto guard=lock();
    const auto point=command_point(cb,VK_PIPELINE_BIND_POINT_COMPUTE);
    auto call=temporal_command(cb,groups);
    const auto allocation=constants.allocation();
    if(!transaction || !point || !call || !allocation || !descriptor.set || descriptor.set!=descriptor.updates.set() ||
        !descriptor_current(original) || original.command.command!=cb || original.command.recording!=point->recording ||
        original.command.pipeline!=point->pipeline || original.command.pipeline_generation!=point->pipeline_generation ||
        !call->potential_work || !call->buffer_bindings_complete || !call->image_bindings_complete || call->inside_render_pass ||
        call->buffers.size()!=1 || !call->images || call->images->size()!=12 || original.index) return {};
    auto& uniform=call->buffers.front();const auto seed=uniform;
    if(uniform.descriptor_set!=original.set || uniform.binding!=52 || uniform.set || uniform.element || !uniform.read_only ||
        uniform.update_after_bind || uniform.range!=496 || constants.size()!=496 || !observe_private(constants)) return {};
    const auto private_uniform=buffer_slice(constants.buffer(),0,496);if(!private_uniform) return {};
    auto images=std::make_shared<ImageAccessList>(*call->images);
    constexpr uint32_t bindings[]{2,0,7};
    std::array<PrivateCameraImageBinding,3> overrides;
    const auto reset=reset_pipeline.allocation();
    if(reset) {
        const auto code=reset_pipeline.code();
        if(reset->layout!=original.pipeline_layout ||
            !std::equal(code.begin(),code.end(),std::begin(shaders::kPrivateTemporalResetSpirv),std::end(shaders::kPrivateTemporalResetSpirv)) ||
            std::any_of(previous.begin(),previous.end(),[](const auto& p){return bool(p);})) return {};
        PrivateTemporalResetDimensions dimensions;
        dimensions.groups=groups;
        uint32_t seen{};
        for(const auto& i:*images) {
            PrivateTemporalResetExtent* target{};
            switch(i.binding) {
            case 1: target=&dimensions.color; break;
            case 3: target=&dimensions.depth; break;
            case 4: target=&dimensions.motion; break;
            case 5: target=&dimensions.luminance; break;
            case 6: target=&dimensions.flags; break;
            case 16: target=&dimensions.color_output; break;
            case 17: target=&dimensions.depth_output; break;
            case 18: target=&dimensions.speed_output; break;
            case 19: target=&dimensions.contours_output; break;
            }
            if(!target) continue;
            const auto bit=1u<<i.binding;
            if((seen&bit) || i.set || i.element || i.update_after_bind ||
                i.stages!=VK_SHADER_STAGE_COMPUTE_BIT || i.read_only!=(i.binding<16) ||
                (i.binding>=16 && (i.type!=VK_DESCRIPTOR_TYPE_STORAGE_IMAGE || i.layout!=VK_IMAGE_LAYOUT_GENERAL))) return {};
            seen|=bit;
            *target={i.image.extent.width,i.image.extent.height};
        }
        if(!validate_private_temporal_reset_constants(reset_constants,dimensions)) return {};
        std::erase_if(*images,[](const auto& i){return i.binding==0 || i.binding==2 || i.binding==7;});
        if(images->size()!=9) return {};
        call->temporal_program=QuanticTemporalShader::CurrentOnlyReset;
    } else for(size_t n{};n<3;++n) {
        const auto input=std::find_if(images->begin(),images->end(),[&](const auto& a){return !a.set && a.binding==bindings[n] && !a.element;});
        if(input==images->end() || !input->read_only || input->update_after_bind || !observe_private(previous[n])) return {};
        const auto identity=image_slice(previous[n].view());
        if(!identity || identity->format!=input->image.format || identity->extent.width!=input->image.extent.width ||
            identity->extent.height!=input->image.extent.height || !input->sampler_lod_zero) return {};
        overrides[n]={bindings[n],0,previous[n],input->sampler,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        input->image=*identity;input->layout=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    }
    const PrivateCameraBufferBinding replacement{52,0,constants.buffer(),496,{}};
    if(!descriptor.updates.matches(original.set,original.layout,{&replacement,1},
        reset ? std::span<const PrivateCameraImageBinding>{} : std::span<const PrivateCameraImageBinding>{overrides})) return {};
    const auto version=next(), binding_version=next();if(m_failed) return {};
    uniform.buffer=private_uniform->buffer;uniform.allocation=private_uniform->allocation;
    uniform.buffer_generation=private_uniform->buffer_generation;uniform.allocation_generation=private_uniform->allocation_generation;
    uniform.offset=uniform.allocation_offset=0;uniform.usage=allocation->usage;
    uniform.descriptor_set=descriptor.set;uniform.descriptor_generation=version;uniform.binding_generation=binding_version;
    for(auto& image:*images) {
        if(image.descriptor_set!=original.set || image.update_after_bind) return {};
        image.descriptor_set=descriptor.set;image.descriptor_generation=version;image.binding_generation=binding_version;
    }
    call->images=std::move(images);
    call->temporal_redirection=RecordedCameraCommand::TemporalRedirection{transaction,member,descriptor.updates,seed,constants,previous,reset_pipeline,bool(reset)};
    auto& command=m_commands.at(cb);
    const auto bytes=sizeof(RecordedCameraCommand)+sizeof(ShaderBufferAccess)+call->images->size()*sizeof(ShaderImageAccess);
    if(!charge_event(command,bytes)) return {};
    call->order=command.order;command.camera_recording.calls.push_back(std::move(*call));
    return point;
} catch(...) {unsupported();return {};}

std::optional<PrivateCameraResources::Source> PrivateCameraResources::resolve(VkCommandBuffer cb,
    VkPipelineBindPoint point, uint32_t index, uint32_t binding, uint32_t element, bool mutable_snapshot) const try {
    std::scoped_lock guard(m_mutex);
    if (m_failed) return {};
    const auto c = m_commands.find(cb); if (c == m_commands.end() || !c->second.recording) return {};
    if(point==VK_PIPELINE_BIND_POINT_COMPUTE && c->second.compute_pending()) return {};
    const auto bound = c->second.sets.find({point, index}); if (bound == c->second.sets.end()) return {};
    const auto& bind = bound->second;
    const auto s = m_sets.find(bind.set); if (s == m_sets.end() || s->second.binding_generation != bind.set_generation) return {};
    const auto& set = s->second;
    const auto* layout = set_layout(set);
    if (!layout || layout->observation_only() || (!mutable_snapshot && !layout->cloneable)) return {};
    const auto p = m_pipeline_layouts.find(bind.layout);
    if (p == m_pipeline_layouts.end() || p->second.generation != bind.layout_generation ||
        index>=p->second.sets.size() || p->second.sets[index]!=std::pair(set.layout,set.layout_generation)) return {};
    const auto e = set.elements.find({binding, element});
    if (!e || !e->initialized || !buffer_type(e->type)) return {};
    const auto bi = m_buffers.find(e->buffer.buffer);
    if (bi == m_buffers.end() || !bi->second.valid || bi->second.generation != e->buffer_generation) return {};
    const auto& b = bi->second;
    const auto mi = m_memories.find(b.memory);
    if (mi == m_memories.end() || !mi->second.valid || mi->second.generation != b.allocation_generation) return {};
    uint64_t offset = e->buffer.offset, range = e->buffer.range, delta{};
    size_t dynamic_index{};
    for (const auto& lb : layout->bindings) if (dynamic(lb.descriptorType)) {
        if (lb.binding == binding) delta = bind.offsets.at(dynamic_index + element);
        dynamic_index += lb.descriptorCount;
    }
    if (offset >= b.size || delta > b.size - offset) return {};
    if (range == VK_WHOLE_SIZE) { if (delta) return {}; range = b.size - offset; }
    offset += delta;
    if (!interval(b.size, offset, range)) return {};
    const auto absolute = b.memory_offset + offset;
    const auto snap = std::find_if(m_snapshots.begin(), m_snapshots.end(), [&](const auto& v) {
        return v.memory==b.memory && v.allocation==b.allocation_generation && v.contents &&
            (!v.native_viewport || v.map_generation==mi->second.map_generation) && v.offset==absolute && v.bytes.size()==range;
    });
    if (snap == m_snapshots.end() || snap->stock_first) return {}; // require the complete, exact native write interval
    if(snap->native_viewport ? mi->second.may_write(absolute,range) : mi->second.gpu_written) return {};
    Source out;
    out.generation = {set.generation, set.pool_generation, b.generation, b.allocation_generation, snap->contents};
    out.layout_generation = set.layout_generation; out.pipeline_layout_generation = bind.layout_generation;
    out.recording_generation = c->second.generation; out.producer = snap->producer;
    out.native_pass = snap->native_pass;
    out.native_viewport = snap->native_viewport;
    out.native_temporal = snap->native_temporal;
    out.set = bind.set; out.layout = set.layout; out.pipeline_layout = bind.layout; out.buffer = e->buffer.buffer;
    out.buffer_size = b.size; out.offset = offset; out.range = range; out.set_index = index; out.binding = binding; out.element = element;
    out.pool_flags = m_pools.at(set.pool).flags; out.bindings = layout->bindings; out.dynamic_offsets = bind.offsets; out.bytes = snap->bytes;
    set.elements.visit([&](auto key,const Element& v) {
        if (!v.initialized) return true;
        if (!out.initialized.empty() && out.initialized.back().binding == key.first &&
            out.initialized.back().first_element + out.initialized.back().count == key.second) ++out.initialized.back().count;
        else out.initialized.push_back({key.first, key.second, 1});
        return true;
    });
    return out;
} catch (...) { return {}; }

PrivateCameraDescriptorPlan PrivateCameraResources::Source::plan(bool viewport, size_t pass_index) const {
    return {generation, buffer_size, offset, range, set, layout, pipeline_layout, set_index, binding, element,
        viewport, pass_index, pool_flags, bindings, initialized, dynamic_offsets};
}

#undef OBSERVE
#undef OBSERVED
} // namespace detroitvr
