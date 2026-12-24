#include "FakePrivateCameraGpu.hpp"

#include <new>
#include <utility>

using namespace camera_gpu_test;

namespace detroitvr {
struct PrivateCameraCoverageTestAccess {
    static auto start(PrivateCameraGpuBatch& batch,VkCommandBuffer command,VkExtent2D extent) {
        return batch.reflection_query(command,extent);
    }
    static void accept(PrivateCameraGpuBatch& batch,VkCommandBuffer command,const PrivateReflectionCoverage& receipt) {
        batch.accept_reflection_query(command,receipt);
    }
};
}

namespace {
// Exercise each host allocation in compute_pipeline without a production hook.
unsigned fail_allocation{};
}

void* operator new(std::size_t size) {
    if (fail_allocation && --fail_allocation == 0) throw std::bad_alloc{};
    if (auto* memory = std::malloc(size ? size : 1)) return memory;
    throw std::bad_alloc{};
}
void operator delete(void* memory) noexcept { std::free(memory); }
void operator delete(void* memory, std::size_t) noexcept { std::free(memory); }

namespace {
struct CoverageFake {
    VkQueryPool pool{};
    uint64_t samples{}, availability{1};
    VkResult result{VK_SUCCESS};
    unsigned reads{}, destroys{};
} coverage;

VKAPI_ATTR VkResult VKAPI_CALL create_queries(VkDevice,const VkQueryPoolCreateInfo* info,
    const VkAllocationCallbacks*,VkQueryPool* out) {
    require(!coverage.pool && info->queryType==VK_QUERY_TYPE_OCCLUSION && info->queryCount==1,"one private query");
    *out=coverage.pool=handle<VkQueryPool>(++fake.next);
    return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL destroy_queries(VkDevice,VkQueryPool pool,const VkAllocationCallbacks*) {
    require(pool && pool==coverage.pool,"destroy only the private query pool, once");
    coverage.pool={};++coverage.destroys;
}
VKAPI_ATTR VkResult VKAPI_CALL query_results(VkDevice,VkQueryPool pool,uint32_t first,uint32_t count,
    size_t size,void* data,VkDeviceSize stride,VkQueryResultFlags flags) {
    require(pool && pool==coverage.pool && !first && count==1 && size==16 && stride==16 &&
        flags==(VK_QUERY_RESULT_64_BIT|VK_QUERY_RESULT_WITH_AVAILABILITY_BIT),"coverage query never waits or asks for partial results");
    require(fake.fences.size()==1 && fake.fences.begin()->second==VK_SUCCESS,"no read before the submitted reset/query finishes");
    auto* values=static_cast<uint64_t*>(data);
    values[0]=coverage.samples;values[1]=coverage.availability;++coverage.reads;
    return coverage.result;
}

PrivateCameraGpuDispatch coverage_dispatch(bool precise) {
    auto api=dispatch(true);
    api.precise_coverage_enabled=precise;
    api.create_query_pool=create_queries;api.destroy_query_pool=destroy_queries;api.query_results=query_results;
    api.create_command_pool=[](VkDevice,const VkCommandPoolCreateInfo*,const VkAllocationCallbacks*,VkCommandPool* out) {
        *out=handle<VkCommandPool>(++fake.next);return VK_SUCCESS;
    };
    api.destroy_command_pool=[](VkDevice,VkCommandPool,const VkAllocationCallbacks*) {};
    api.allocate_commands=[](VkDevice,const VkCommandBufferAllocateInfo*,VkCommandBuffer* out) {
        *out=handle<VkCommandBuffer>(++fake.next);return VK_SUCCESS;
    };
    api.begin_command=[](VkCommandBuffer,const VkCommandBufferBeginInfo*) {return VK_SUCCESS;};
    api.end_command=[](VkCommandBuffer) {return VK_SUCCESS;};
    return api;
}

void reflection_coverage_tests() {
    using Receipt=PrivateReflectionCoverage;
    using Result=Receipt::Result;
    using Access=PrivateCameraCoverageTestAccess;
    VkDeviceCreateInfo info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    VkPhysicalDeviceFeatures core{};
    VkPhysicalDeviceFeatures2 features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    VkDeviceGroupDeviceCreateInfo group{VK_STRUCTURE_TYPE_DEVICE_GROUP_DEVICE_CREATE_INFO};
    require(!Receipt::enabled(info),"unset feature cannot issue precise queries");
    core.occlusionQueryPrecise=VK_TRUE;info.pEnabledFeatures=&core;
    require(Receipt::enabled(info),"enabled core feature");
    info.pNext=&features;features.features.occlusionQueryPrecise=VK_TRUE;
    require(!Receipt::enabled(info),"conflicting core feature sources");
    info.pEnabledFeatures=nullptr;
    require(Receipt::enabled(info),"enabled features2 feature");
    features.pNext=&group;group.physicalDeviceCount=2;
    require(!Receipt::enabled(info),"reject multi-device results");

    const auto queue=handle<VkQueue>(9);
    for(unsigned scenario{};scenario<8;++scenario) {
        fake={};coverage={};
        PrivateCameraGpuBatch batch{coverage_dispatch(scenario!=0)};
        const auto command=batch.begin_owned(queue,0);
        require(command && !Access::start(batch,command,{0,100}).first,"zero area is not coverage evidence");
        const auto [pool,receipt]=Access::start(batch,command,{200,100});
        require(bool(pool)==(scenario!=0) && bool(pool)==receipt.scoped(),"explicit precise feature gates query allocation");
        require(!Access::start(batch,command,{200,100}).first && receipt.result()==Result::Unavailable && !coverage.reads,
            "no duplicate query or speculative read before native submission");
        require(batch.end_owned(command) && batch.seal(),"finish private draw recording");
        if(scenario>1) {
            if(scenario==7) fake.fail_submit=1;
            const auto marked=batch.track_submitted(queue);
            require((marked==VK_SUCCESS)==(scenario!=7),"completion marker submission status");
            Access::accept(batch,handle<VkCommandBuffer>(7),receipt);
            require(receipt.result()==Result::Unavailable,"foreign command cannot arm an otherwise valid query");
            Access::accept(batch,command,receipt);
            require(receipt.result()==(scenario==7 ? Result::Unavailable : Result::Pending) && !coverage.reads,
                "a failed or still pending completion marker never reads the pool");
            coverage.samples=scenario==3 ? 10000 : scenario==4 ? 20001 : 20000;
            if(scenario==5) coverage.availability=0;
            if(scenario==6) coverage.result=VK_NOT_READY;
            signal_all();
            if(scenario!=7) {
                if(scenario==2) require(batch.poll_submitted()==VK_SUCCESS && fake.fences.empty(),"cache before marker is reaped");
                const auto expected=scenario==2 ? Result::Full : scenario==3 ? Result::Partial : Result::Unavailable;
                require(receipt.result()==expected && receipt.result()==expected && coverage.reads==1,
                    "cache one exact availability-qualified result");
                Access::accept(batch,command,receipt);
                require(receipt.result()==expected && coverage.reads==1,"cannot attach a completed receipt to another marker");
            }
        }
        batch.retire_recordings();
        require((scenario==7 ? batch.finish_device_shutdown(VK_SUCCESS) : batch.collect())==VK_SUCCESS,
            "retire query only with known completion");
        require(receipt.result()==Result::Unavailable && coverage.destroys==(scenario!=0),"retirement invalidates all receipt copies");
    }
    fake={};
}

// Self-contained empty compute shader; no captured code or runtime fixtures.
constexpr std::array<uint32_t, 35> compute_words{{
    0x07230203, 0x00010000, 0, 6, 0,
    0x00020011, 1,
    0x0003000e, 0, 1,
    0x0005000f, 5, 4, 0x6e69616d, 0,
    0x00060010, 4, 17, 1, 1, 1,
    0x00020013, 1,
    0x00030021, 2, 1,
    0x00050036, 1, 4, 0, 2,
    0x000200f8, 5,
    0x000100fd,
    0x00010038,
}};

struct ComputeFake {
    std::array<VkShaderModule, 32> shaders{};
    std::array<VkPipeline, 32> pipelines{};
    VkResult shader_result{VK_SUCCESS}, pipeline_result{VK_SUCCESS};
    bool null_shader{}, null_pipeline{}, partial_pipeline{};
    bool throw_shader{}, throw_pipeline{}, throw_after_pipeline{};
    bool device_alive{true};
    VkPipeline reuse{};
    uint32_t shader_calls{}, pipeline_calls{}, shader_destroys{}, pipeline_destroys{}, loads{};
    const uint32_t* actual_code{};
} compute;

VKAPI_ATTR VkResult VKAPI_CALL create_shader(VkDevice device, const VkShaderModuleCreateInfo* info,
    const VkAllocationCallbacks* allocator, VkShaderModule* out) {
    ++compute.shader_calls;
    require(device == handle<VkDevice>(1) && !allocator && info &&
        info->sType == VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO && !info->pNext && !info->flags &&
        info->codeSize == compute_words.size() * sizeof(uint32_t) &&
        std::equal(compute_words.begin(), compute_words.end(), info->pCode), "actual SPIR-V passed unchanged");
    compute.actual_code = info->pCode;
    if (compute.throw_shader) throw std::bad_alloc{};
    if (compute.shader_result != VK_SUCCESS || compute.null_shader) return compute.shader_result;
    *out = handle<VkShaderModule>(++fake.next);
    *std::find(compute.shaders.begin(), compute.shaders.end(), VK_NULL_HANDLE) = *out;
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL destroy_shader(VkDevice device, VkShaderModule shader, const VkAllocationCallbacks* allocator) {
    const auto found = std::find(compute.shaders.begin(), compute.shaders.end(), shader);
    require(compute.device_alive && device == handle<VkDevice>(1) && !allocator && shader &&
        found != compute.shaders.end(), "destroy owned temporary module exactly once before device");
    *found = VK_NULL_HANDLE;
    ++compute.shader_destroys;
}

VKAPI_ATTR VkResult VKAPI_CALL create_compute(VkDevice device, VkPipelineCache cache, uint32_t count,
    const VkComputePipelineCreateInfo* info, const VkAllocationCallbacks* allocator, VkPipeline* out) {
    ++compute.pipeline_calls;
    require(device == handle<VkDevice>(1) && !allocator && !cache && count == 1 && info &&
        info->sType == VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO && !info->pNext && !info->flags &&
        info->layout == handle<VkPipelineLayout>(4) && !info->basePipelineHandle && info->basePipelineIndex == -1 &&
        info->stage.sType == VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO && !info->stage.pNext &&
        !info->stage.flags && info->stage.stage == VK_SHADER_STAGE_COMPUTE_BIT &&
        !info->stage.pSpecializationInfo && std::strcmp(info->stage.pName, "main") == 0 &&
        info->stage.module && std::find(compute.shaders.begin(), compute.shaders.end(), info->stage.module) != compute.shaders.end(),
        "private main compute pipeline uses caller layout and live temporary module");
    if (compute.throw_pipeline) throw std::bad_alloc{};
    if (!compute.null_pipeline && (compute.pipeline_result == VK_SUCCESS || compute.partial_pipeline)) {
        *out = compute.reuse ? compute.reuse : handle<VkPipeline>(++fake.next);
        require(std::find(compute.pipelines.begin(), compute.pipelines.end(), *out) == compute.pipelines.end(),
            "reuse only a destroyed pipeline handle");
        *std::find(compute.pipelines.begin(), compute.pipelines.end(), VK_NULL_HANDLE) = *out;
    }
    if (compute.throw_after_pipeline) throw std::bad_alloc{};
    return compute.pipeline_result;
}

VKAPI_ATTR void VKAPI_CALL destroy_compute(VkDevice device, VkPipeline pipeline, const VkAllocationCallbacks* allocator) {
    const auto found = std::find(compute.pipelines.begin(), compute.pipelines.end(), pipeline);
    require(compute.device_alive && device == handle<VkDevice>(1) && !allocator && pipeline &&
        found != compute.pipelines.end(), "destroy owned pipeline exactly once before device");
    *found = VK_NULL_HANDLE;
    ++compute.pipeline_destroys;
}

PrivateCameraGpuDispatch compute_dispatch() {
    auto api = dispatch(true);
    api.create_shader_module = create_shader;
    api.destroy_shader_module = destroy_shader;
    api.create_compute_pipelines = create_compute;
    api.destroy_pipeline = destroy_compute;
    return api;
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL compute_proc(VkDevice device, const char* name) {
    require(device == handle<VkDevice>(1) && std::strcmp(name, "vkCmdBindPipeline") != 0,
        "object dispatch leaves command PFNs to parent");
#define COMPUTE_PROC(symbol, callback) \
    if (std::strcmp(name, #symbol) == 0) { ++compute.loads; return reinterpret_cast<PFN_vkVoidFunction>(callback); }
    COMPUTE_PROC(vkCreateShaderModule, create_shader)
    COMPUTE_PROC(vkDestroyShaderModule, destroy_shader)
    COMPUTE_PROC(vkCreateComputePipelines, create_compute)
    COMPUTE_PROC(vkDestroyPipeline, destroy_compute)
#undef COMPUTE_PROC
    return nullptr;
}

VkResult pipeline(PrivateCameraGpuBatch& batch, VkPipeline& out) {
    return batch.compute_pipeline(handle<VkPipelineLayout>(4), compute_words, out);
}

void compute_pipeline_tests() {
    static_assert(noexcept(std::declval<PrivateCameraGpuBatch&>().compute_pipeline(
        VkPipelineLayout{}, std::span<const uint32_t>{}, std::declval<VkPipeline&>())));
    fake = {}; compute = {};
    require(dispatch(true).valid() && !dispatch(true).compute_valid(), "optional compute PFNs preserve buffer contract");
    for (unsigned missing{}; missing < 5; ++missing) {
        auto api = compute_dispatch();
        if (missing == 0) api.create_shader_module = nullptr;
        if (missing == 1) api.destroy_shader_module = nullptr;
        if (missing == 2) api.create_compute_pipelines = nullptr;
        if (missing == 3) api.destroy_pipeline = nullptr;
        if (missing == 4) api.create_buffer = nullptr;
        require(!api.compute_valid() && (api.valid() == (missing < 4)), "explicit compute capability requires all ownership and base PFNs");
        PrivateCameraGpuBatch batch{api}; VkPipeline out = handle<VkPipeline>(7);
        require(pipeline(batch, out) == VK_ERROR_INITIALIZATION_FAILED && out == handle<VkPipeline>(7) && batch.empty(),
            "missing capability fails before creation");
    }
    const auto loaded = PrivateCameraGpuDispatch::load(handle<VkDevice>(1), dispatch(true).memory_properties, compute_proc);
    require(compute.loads == 4 && loaded.create_shader_module == create_shader && loaded.destroy_shader_module == destroy_shader &&
        loaded.create_compute_pipelines == create_compute && loaded.destroy_pipeline == destroy_compute &&
        !compute.shader_calls && !compute.pipeline_calls, "load only resolves optional PFNs; no device-init creation");
    PrivateCameraSharedPipeline empty;
    require(!empty && !empty.current() && !empty.allocation() && empty.code().empty(), "default capsule cannot claim code or allocation");

    for (unsigned invalid{}; invalid < 9; ++invalid) {
        fake = {}; compute = {};
        PrivateCameraGpuBatch batch{compute_dispatch()};
        auto words = compute_words;
        std::span<const uint32_t> code = words;
        auto layout = handle<VkPipelineLayout>(4);
        if (invalid == 0) layout = VK_NULL_HANDLE;
        if (invalid == 1) code = {};
        if (invalid == 2) code = code.first(4);
        if (invalid == 3) words[0] = 0;
        if (invalid == 4) words[3] = 0;
        if (invalid == 5) words[4] = 1;
        if (invalid == 6) batch.retire_recordings();
        if (invalid == 7) batch.abandon_completion();
        if (invalid == 8) { VkBuffer unused{}; require(batch.storage(3, unused) != VK_SUCCESS, "poisoned batch setup"); }
        VkPipeline out = handle<VkPipeline>(7);
        require(batch.compute_pipeline(layout, code, out) == VK_ERROR_INITIALIZATION_FAILED && out == handle<VkPipeline>(7) &&
            !compute.shader_calls && !compute.pipeline_calls && batch.empty() && !batch.pipeline_generation(out) && !batch.share_pipeline(out),
            "invalid code/layout or batch state cannot allocate or publish pipeline metadata");
    }
    for (unsigned allocation = 1; allocation <= 3; ++allocation) {
        fake = {}; compute = {};
        PrivateCameraGpuBatch batch{compute_dispatch()}; VkPipeline out = handle<VkPipeline>(7);
        fail_allocation = allocation;
        const auto result = pipeline(batch, out);
        require(!fail_allocation && result == VK_ERROR_OUT_OF_HOST_MEMORY && out == handle<VkPipeline>(7) && batch.empty() &&
            !compute.shader_calls && !compute.pipeline_calls && !compute.shader_destroys && !compute.pipeline_destroys,
            "reserve/state/SPIR-V-copy allocation failures are noexcept and happen before Vulkan creation");
    }
    for (unsigned failure{}; failure < 10; ++failure) {
        fake = {}; compute = {};
        PrivateCameraGpuBatch batch{compute_dispatch()}; VkPipeline out = handle<VkPipeline>(7);
        VkResult expected = VK_ERROR_OUT_OF_HOST_MEMORY;
        if (failure == 0) compute.shader_result = expected;
        if (failure == 1) compute.shader_result = expected = VK_ERROR_OUT_OF_DEVICE_MEMORY;
        if (failure == 2) compute.pipeline_result = expected;
        if (failure == 3) { compute.pipeline_result = expected = VK_ERROR_DEVICE_LOST; compute.partial_pipeline = true; }
        if (failure == 4) { compute.pipeline_result = expected; compute.partial_pipeline = true; }
        if (failure == 5) { compute.null_shader = true; expected = VK_ERROR_INITIALIZATION_FAILED; }
        if (failure == 6) { compute.null_pipeline = true; expected = VK_ERROR_INITIALIZATION_FAILED; }
        if (failure == 7) compute.throw_shader = true;
        if (failure == 8) compute.throw_pipeline = true;
        if (failure == 9) compute.throw_after_pipeline = true;
        require(pipeline(batch, out) == expected && out == handle<VkPipeline>(7) && batch.empty() &&
            !batch.pipeline_generation(out) && !batch.share_pipeline(out), "Vulkan and exception failures never publish output or metadata");
        require(compute.shader_destroys == ((failure < 2 || failure == 5 || failure == 7) ? 0u : 1u) &&
            compute.pipeline_destroys == ((failure == 3 || failure == 4 || failure == 9) ? 1u : 0u),
            "exact temporary-module and partial-pipeline failure destroy counts");
        require(batch.finish_device_shutdown(VK_SUCCESS) == VK_SUCCESS, "failed construction shutdown");
        require(compute.pipeline_destroys == ((failure == 3 || failure == 4 || failure == 9) ? 1u : 0u),
            "failed pipeline is not destroyed twice at shutdown");
    }

    fake = {}; compute = {};
    {
        PrivateCameraGpuBatch batch{compute_dispatch()}, other{compute_dispatch()};
        VkPipeline out{}; auto supplied = compute_words;
        require(batch.compute_pipeline(handle<VkPipelineLayout>(4), supplied, out) == VK_SUCCESS && !batch.empty() &&
            compute.shader_destroys == 1 && !compute.pipeline_destroys, "pipeline-only batch owns object after temporary module destruction");
        const auto capsule = batch.share_pipeline(out);
        const auto metadata = capsule.allocation(); const auto generation = batch.pipeline_generation(out);
        supplied[1] = 0;
        require(capsule.current() && capsule && metadata && metadata->device == handle<VkDevice>(1) && metadata->pipeline == out &&
            metadata->layout == handle<VkPipelineLayout>(4) && metadata->generation == generation && generation &&
            capsule.code().data() == compute.actual_code && capsule.code().size() == compute_words.size() &&
            std::equal(compute_words.begin(), compute_words.end(), capsule.code().begin()),
            "unforgeable capsule exposes exact immutable creation snapshot, layout and generation");
        require(!other.share_pipeline(out) && !other.pipeline_generation(out) && !batch.share_pipeline(VK_NULL_HANDLE) &&
            !batch.pipeline_generation(handle<VkPipeline>(999)), "foreign/null/unknown pipelines cannot acquire creation metadata");
        require(batch.seal() && batch.poll_submitted() == VK_NOT_READY && batch.collect() == VK_NOT_READY,
            "sealed but unsubmitted recording is not GPU completion");
        VkPipeline unchanged = handle<VkPipeline>(7);
        require(pipeline(batch, unchanged) == VK_ERROR_INITIALIZATION_FAILED && unchanged == handle<VkPipeline>(7) &&
            compute.shader_calls == 1 && batch.pipeline_generation(out) == generation, "sealed batch refuses new pipelines without changing existing generation");
        VkSubmitInfo info{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        require(batch.submit(handle<VkQueue>(9), 1, &info, VK_NULL_HANDLE) == VK_SUCCESS &&
            batch.track_submitted(handle<VkQueue>(9)) == VK_SUCCESS, "pipeline-only batch accepts real submission markers");
        fake.fences.begin()->second = VK_SUCCESS;
        batch.retire_recordings();
        require(batch.collect() == VK_NOT_READY && capsule.current() && !compute.pipeline_destroys,
            "ALL submissions must complete after ALL recordings retire");
        signal_all();
        require(batch.collect() == VK_SUCCESS && batch.empty() && compute.pipeline_destroys == 1 && !capsule && !capsule.allocation() &&
            !batch.pipeline_generation(out) && !batch.share_pipeline(out), "collection invalidates retained capsule and destroys pipeline once");
        require(batch.collect() == VK_SUCCESS && batch.finish_device_shutdown(VK_SUCCESS) == VK_SUCCESS && compute.pipeline_destroys == 1,
            "repeated collection/shutdown does not double-destroy");
    }
    fake = {}; compute = {};
    {
        PrivateCameraGpuBatch batch{compute_dispatch()}; VkPipeline first{}, second{};
        require(pipeline(batch, first) == VK_SUCCESS && pipeline(batch, second) == VK_SUCCESS && first != second &&
            batch.pipeline_generation(first) && batch.pipeline_generation(first) != batch.pipeline_generation(second),
            "each owned pipeline has an independent creation token");
        const auto old = batch.share_pipeline(first); const auto generation = batch.pipeline_generation(first);
        require(batch.collect() == VK_SUCCESS && !old, "unsealed construction collection invalidates capsule");
        compute.reuse = first;
        PrivateCameraGpuBatch replacement{compute_dispatch()}; VkPipeline reused{};
        require(pipeline(replacement, reused) == VK_SUCCESS && reused == first && replacement.pipeline_generation(reused) &&
            replacement.pipeline_generation(reused) != generation && !old.allocation(), "reused handle cannot resurrect old capsule or generation");
        require(replacement.collect() == VK_SUCCESS && compute.pipeline_destroys == 3, "reused handle destroyed once per actual object");
    }
    fake = {}; compute = {};
    {
        PrivateCameraGpuBatch batch{compute_dispatch()};
        std::array<VkPipeline, 16> pipelines{};
        for (auto& owned : pipelines) require(pipeline(batch, owned) == VK_SUCCESS, "bounded pipeline capacity");
        VkPipeline out = handle<VkPipeline>(7);
        require(pipeline(batch, out) == VK_ERROR_OUT_OF_HOST_MEMORY && out == handle<VkPipeline>(7) && compute.shader_calls == 16 &&
            compute.shader_destroys == 16 && !compute.pipeline_destroys, "seventeenth pipeline rejected before Vulkan allocation");
        require(batch.seal(), "capacity rejection does not invalidate existing owned pipelines");
        signal_all();
        batch.retire_recordings(); require(batch.collect() == VK_SUCCESS && compute.pipeline_destroys == 16, "bounded pipeline cleanup count");
    }
    fake = {}; compute = {};
    {
        PrivateCameraGpuBatch first{compute_dispatch()}, second{compute_dispatch()}; VkPipeline a{}, b{};
        require(pipeline(first, a) == VK_SUCCESS && pipeline(second, b) == VK_SUCCESS && first.seal() && second.seal(),
            "pipeline batches sharing completion setup");
        const auto ca = first.share_pipeline(a), cb = second.share_pipeline(b);
        std::array<PrivateCameraGpuBatch*, 2> batches{&first, &second};
        require(PrivateCameraGpuBatch::track_submitted(batches, handle<VkQueue>(9)) == VK_SUCCESS &&
            second.track_submitted(handle<VkQueue>(9)) == VK_SUCCESS, "shared completion plus second recording reuse");
        first.retire_recordings();
        require(first.collect() == VK_NOT_READY && !compute.pipeline_destroys, "shared fence pins pipeline");
        fake.fences.begin()->second = VK_SUCCESS;
        require(first.collect() == VK_SUCCESS && !ca && cb.current() && compute.pipeline_destroys == 1,
            "one retired batch cannot release another batch's pipeline");
        signal_all();
        require(second.collect() == VK_NOT_READY && cb.current() && compute.pipeline_destroys == 1 &&
            second.poll_submitted() == VK_SUCCESS, "even completed GPU work cannot release a live reusable recording");
        second.retire_recordings();
        require(second.collect() == VK_SUCCESS && !cb && compute.pipeline_destroys == 2 && fake.fences.empty(),
            "shared markers and both pipeline owners retire exactly once");
    }
    fake = {}; compute = {};
    {
        PrivateCameraGpuBatch batch{compute_dispatch()}; VkPipeline out{}; VkBuffer buffer{}; PrivateCameraDescriptor descriptor;
        require(clone(batch, descriptor) == VK_SUCCESS && batch.storage(512, buffer) == VK_SUCCESS && pipeline(batch, out) == VK_SUCCESS &&
            batch.seal() && batch.track_submitted(handle<VkQueue>(9)) == VK_SUCCESS, "mixed pipeline/buffer/descriptor batch setup");
        const auto capsule = batch.share_pipeline(out);
        batch.retire_recordings();
        require(batch.collect() == VK_NOT_READY && capsule && !fake.buffers.empty() && !compute.pipeline_destroys,
            "all resource types remain owned under the same pending fence");
        signal_all();
        require(batch.collect() == VK_SUCCESS && batch.empty() && !capsule && fake.buffers.empty() && fake.memories.empty() &&
            compute.pipeline_destroys == 1, "existing buffer/descriptor collection and pipeline collection share the same retirement");
    }

    for (unsigned scenario{}; scenario < 4; ++scenario) {
        fake = {}; compute = {};
        PrivateCameraGpuBatch batch{compute_dispatch()}; VkPipeline out{};
        require(pipeline(batch, out) == VK_SUCCESS && batch.seal(), "pipeline terminal ownership setup");
        const auto capsule = batch.share_pipeline(out);
        if (scenario == 0) fake.fail_submit = 1;
        const auto tracked = batch.track_submitted(handle<VkQueue>(9));
        if (scenario == 0) require(tracked != VK_SUCCESS && batch.completion_unknown(), "failed marker pins pipeline");
        else require(tracked == VK_SUCCESS, "pending marker protects pipeline");
        if (scenario == 1) fake.fences.begin()->second = VK_ERROR_DEVICE_LOST;
        if (scenario == 2) batch.abandon_completion();
        if (scenario == 0 || scenario == 2) signal_all();
        batch.retire_recordings();
        require(batch.collect() != VK_SUCCESS && capsule.current() && !compute.pipeline_destroys,
            "pending/unknown completion never authorizes pipeline destruction");
        require(batch.finish_device_shutdown(VK_TIMEOUT) == VK_TIMEOUT && capsule.current() && !compute.pipeline_destroys,
            "nonterminal wait result cannot destroy pipelines");
        signal_all(); // Existing fake fence destruction requires its terminal signal.
        require(batch.finish_device_shutdown(scenario == 1 ? VK_ERROR_DEVICE_LOST : VK_SUCCESS) == VK_SUCCESS &&
            batch.empty() && !capsule.current() && !capsule.allocation() && compute.pipeline_destroys == 1,
            "terminal idle/device loss invalidates capsules and destroys pipelines before device");
        compute.device_alive = false;
    }
    fake = {}; compute = {};
    {
        PrivateCameraSharedPipeline capsule;
        {
            PrivateCameraGpuBatch batch{compute_dispatch()}; VkPipeline out{};
            require(pipeline(batch, out) == VK_SUCCESS, "unsealed destructor setup");
            capsule = batch.share_pipeline(out);
        }
        require(!capsule && !capsule.allocation() && compute.pipeline_destroys == 1, "external capsule does not extend unsealed batch lifetime");
    }
    for (const bool submitted : {false, true}) {
        fake = {}; compute = {};
        PrivateCameraSharedPipeline capsule;
        {
            PrivateCameraGpuBatch batch{compute_dispatch()}; VkPipeline out{};
            require(pipeline(batch, out) == VK_SUCCESS && batch.seal(), "premature destructor setup");
            capsule = batch.share_pipeline(out);
            if (submitted) require(batch.track_submitted(handle<VkQueue>(9)) == VK_SUCCESS, "pending destructor marker");
        }
        require(!capsule && !capsule.allocation() && !compute.pipeline_destroys,
            "premature sealed-batch destruction invalidates metadata but leaks rather than frees pending/recorded pipeline");
    }
    fake = {}; compute = {};
}
} // namespace

int main() {
    reflection_coverage_tests();
    compute_pipeline_tests();
    for(const size_t size:{48u,192u,560u,4096u}) {
        fake={};
        PrivateCameraGpuBatch batch{dispatch(true)};
        std::vector<std::byte> bytes(size,std::byte{0x37});
        VkBuffer fog{},output{};
        require(batch.upload_uniform(bytes,fog)==VK_SUCCESS && batch.storage(size,output)==VK_SUCCESS,
            "allocate uniform and GPU-written buffer");
        const auto owned=batch.share(fog);
        bytes.front()=std::byte{0x53};
        require(owned.uploaded_bytes().size()==size && owned.uploaded_bytes().front()==std::byte{0x37},
            "immutable snapshot of the actual uploaded fog bytes");
        require(batch.share(output).uploaded_bytes().empty(),"GPU storage is not host-upload evidence");
        batch.retire_recordings();
        require(batch.collect()==VK_SUCCESS && owned.uploaded_bytes().empty(),"retired uniform cannot attest an upload");
    }
    for (unsigned scenario{}; scenario < 9; ++scenario) {
        fake = {};
        PrivateCameraGpuBatch batch{dispatch(true)}, other{dispatch(true)};
        PrivateCameraDescriptor input, combined;
        const VkDescriptorBufferInfo original{handle<VkBuffer>(77), 192, 64};
        fake.descriptors[handle<VkDescriptorSet>(3)][{70,0}] = original;
        require(clone(batch, input) == VK_SUCCESS, "private camera input");
        VkBuffer generated{};
        require((scenario == 4 ? other : batch).storage(4096, generated) == VK_SUCCESS,
            "private generated output allocated without CPU map");
        require(fake.usages.at(generated) == (VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
            VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT), "GPU output/copy usages");
        std::vector<PrivateCameraBufferBinding> replacement{{53, 1, input.buffer, bytes.size()}, {2, 0, generated, 4096}};
        if (scenario == 1) replacement.push_back(replacement[0]);
        if (scenario == 2) replacement[1].buffer = handle<VkBuffer>(7);
        if (scenario == 3) replacement[1].range = 4097;
        if (scenario == 5) replacement[1].binding = 70; // STORAGE is not a UBO
        if (scenario == 6) replacement[1].range = 0;
        if (scenario == 7) replacement[0].element = 2;
        if (scenario == 8) require(batch.seal(), "seal rejects later descriptors");
        const auto before = fake.operations.size();
        const auto result = batch.clone_buffers(handle<VkDescriptorSet>(3), handle<VkDescriptorSetLayout>(4),
            layout, elements, offsets, replacement, 0, combined);
        require((result == VK_SUCCESS) == (scenario == 0), "compound clone rejects ambiguous/unowned/oversize/wrong-type bindings");
        if (scenario == 0) {
            const auto& descriptors = fake.descriptors.at(combined.set);
            require(descriptors.at({53,1}).buffer == input.buffer && descriptors.at({2,0}).buffer == generated,
                "ONE descriptor retains both private camera input and generated output");
            require(combined.dynamic_offsets == std::vector<uint32_t>{0,512,0}, "only replaced dynamic elements rebased");
            require(descriptors.at({70,0}).buffer == original.buffer && descriptors.at({70,0}).offset == original.offset &&
                fake.descriptors.at(handle<VkDescriptorSet>(3)).size() == 1, "unrelated original descriptor copied without rewriting source");
            require(batch.seal(), "seal complete producer clone");
            require(batch.track_submitted(handle<VkQueue>(9)) == VK_SUCCESS, "track private producer completion");
            batch.retire_recordings();
            require(batch.collect() == VK_NOT_READY && fake.buffers.count(generated), "output survives pending GPU work");
            signal_all(); require(batch.collect() == VK_SUCCESS, "all producer resources retired together");
        } else {
            require(!combined.set && fake.operations.size() == before, "bad compound clone performs no descriptor write");
            batch.retire_recordings(); require(batch.collect() == VK_SUCCESS, "rejected construction cleanup");
        }
    }
    fake = {};
    {
        PrivateCameraGpuBatch batch{dispatch(true)};
        VkBuffer unchanged = handle<VkBuffer>(7);
        require(batch.storage(3, unchanged) != VK_SUCCESS && unchanged == handle<VkBuffer>(7) && fake.buffers.empty(),
            "unaligned storage rejected without changing output or allocating");
    }
    for (const bool coherent : {false, true}) {
        fake = {};
        PrivateCameraGpuBatch batch{dispatch(coherent)};
        PrivateCameraDescriptor out;
        require(clone(batch, out) == VK_SUCCESS, "immutable clone created");
        require(out.dynamic_offsets == std::vector<uint32_t>{256, 512, 0}, "binding/array dynamic rebase order");
        require((std::find(fake.operations.begin(), fake.operations.end(), "flush") != fake.operations.end()) != coherent,
            "noncoherent flushed; coherent avoids redundant flush");
        require(batch.seal(), "batch sealed");
        require(batch.collect() == VK_NOT_READY && !fake.buffers.empty(), "recording reference prevents early destroy");
        VkSubmitInfo info{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        fake.game_fence = handle<VkFence>(8);
        require(batch.submit(handle<VkQueue>(9), 1, &info, fake.game_fence) == VK_SUCCESS && fake.submit_calls == 2,
            "own tail fence when game supplies a fence");
        require(batch.submit(handle<VkQueue>(9), 1, &info, fake.game_fence) == VK_SUCCESS, "shared immutable batch second submit");
        batch.retire_recordings();
        require(batch.collect() == VK_NOT_READY && !fake.buffers.empty(), "recording retired but GPU still pending");
        fake.fences.begin()->second = VK_SUCCESS;
        require(batch.collect() == VK_NOT_READY, "first completed submit not enough for shared resources");
        signal_all();
        require(batch.collect() == VK_SUCCESS && batch.empty() && fake.buffers.empty() && fake.memories.empty(),
            "collect only after every submission completes");
    }
    fake = {};
    {
        PrivateCameraGpuBatch batch{dispatch(false)};
        fake.flush_result = VK_ERROR_MEMORY_MAP_FAILED;
        PrivateCameraDescriptor out;
        require(clone(batch, out) != VK_SUCCESS && fake.buffers.empty() && fake.memories.empty() && !batch.seal(),
            "flush failure destroys only unsubmitted construction and rejects seal");
    }
    fake = {};
    {
        PrivateCameraGpuBatch batch{dispatch(true)};
        PrivateCameraDescriptor out;
        require(clone(batch, out) == VK_SUCCESS && batch.seal(), "sealed setup");
        const auto calls = fake.operations.size();
        require(clone(batch, out) != VK_SUCCESS && fake.operations.size() == calls, "never update a sealed descriptor");
        batch.retire_recordings(); require(batch.collect() == VK_SUCCESS, "unsubmitted retirement");
    }
    fake = {};
    {
        PrivateCameraGpuBatch batch{dispatch(true)};
        PrivateCameraDescriptor out;
        require(batch.clone(handle<VkDescriptorSet>(3), handle<VkDescriptorSetLayout>(4), layout, elements,
            53, 2, offsets, bytes, 0, out) != VK_SUCCESS && fake.buffers.empty(), "array bounds before allocation");
    }
    fake = {};
    {
        PrivateCameraGpuBatch batch{dispatch(true)};
        PrivateCameraDescriptor out;
        require(clone(batch, out) == VK_SUCCESS && batch.seal(), "queue test setup");
        VkSubmitInfo info{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        require(batch.submit(handle<VkQueue>(9), 1, &info, VK_NULL_HANDLE) == VK_SUCCESS && fake.submit_calls == 1,
            "own fence on original submit when no game fence");
        require(batch.submit(handle<VkQueue>(10), 1, &info, VK_NULL_HANDLE) != VK_SUCCESS && fake.submit_calls == 1,
            "no invented cross-queue ownership");
        signal_all(); batch.retire_recordings(); require(batch.collect() == VK_SUCCESS, "queue test cleanup");
    }
    fake = {};
    {
        PrivateCameraGpuBatch batch{dispatch(true)};
        PrivateCameraDescriptor out;
        require(clone(batch, out) == VK_SUCCESS && batch.seal(), "failed marker setup");
        fake.fail_submit = 2; fake.game_fence = handle<VkFence>(8);
        VkSubmitInfo info{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        require(batch.submit(handle<VkQueue>(9), 1, &info, fake.game_fence) == VK_SUCCESS && batch.completion_unknown(),
            "marker failure does not rewrite successful game result");
        signal_all(); batch.retire_recordings();
        require(batch.collect() != VK_SUCCESS && !fake.buffers.empty(), "unknown completion pins resources until device destruction");
        require(batch.finish_device_shutdown(VK_TIMEOUT) == VK_TIMEOUT && !batch.empty(), "no cleanup without terminal completion");
        require(batch.finish_device_shutdown(VK_ERROR_DEVICE_LOST) == VK_SUCCESS && batch.empty(),
            "owner destroys children before destroying a lost device");
    }
    // The explicit terminal owner released the previously pinned resources.
    fake = {};
    {
        PrivateCameraGpuBatch batch{dispatch(true)};
        PrivateCameraDescriptor out;
        require(clone(batch, out) == VK_SUCCESS && batch.seal(), "shared submit marker setup");
        require(batch.track_submitted(handle<VkQueue>(9)) == VK_SUCCESS && fake.submit_calls == 1,
            "track already submitted work without replaying the game submission");
        batch.retire_recordings();
        require(batch.collect() == VK_NOT_READY, "marker still pending");
        signal_all(); require(batch.collect() == VK_SUCCESS, "marker cleanup");
    }
    fake = {};
    {
        PrivateCameraGpuBatch batch{dispatch(true)};
        PrivateCameraDescriptor out;
        require(clone(batch, out) == VK_SUCCESS && batch.seal(), "failed shared marker setup");
        fake.fail_submit = 1;
        require(batch.track_submitted(handle<VkQueue>(9)) != VK_SUCCESS && batch.completion_unknown(),
            "failed marker pins already submitted work");
        signal_all(); batch.retire_recordings(); require(batch.collect() != VK_SUCCESS, "never infer completion");
        require(batch.finish_device_shutdown(VK_SUCCESS) == VK_SUCCESS && batch.empty(), "terminal idle permits cleanup of failed marker");
    }
    fake = {};
    {
        PrivateCameraGpuBatch batch{dispatch(true)};
        PrivateCameraDescriptor out;
        require(clone(batch, out) == VK_SUCCESS && batch.seal(), "long-lived recording setup");
        for (unsigned i{}; i < 1024; ++i) {
            signal_all();
            require(batch.track_submitted(handle<VkQueue>(9)) == VK_SUCCESS && fake.fences.size() == 1,
                "completed markers pruned without a lifetime submission limit or queue wait");
            require(!fake.buffers.empty(), "pruning fences does not retire recording resources");
        }
        batch.retire_recordings();
        require(batch.collect() == VK_NOT_READY, "final marker still protects reused recording");
        signal_all(); require(batch.collect() == VK_SUCCESS && batch.empty(), "long-lived recording cleanup");
    }
    fake = {};
    {
        PrivateCameraGpuBatch batch{dispatch(true)};
        PrivateCameraDescriptor out;
        require(clone(batch, out) == VK_SUCCESS && batch.seal(), "outstanding limit setup");
        for (unsigned i{}; i < 256; ++i)
            require(batch.track_submitted(handle<VkQueue>(9)) == VK_SUCCESS, "bounded outstanding marker");
        require(batch.track_submitted(handle<VkQueue>(9)) != VK_SUCCESS &&
            batch.completion_unknown() && fake.fences.size() == 256 && fake.submit_calls == 256,
            "untrackable already-submitted work pins resources without unbounded allocations");
        signal_all(); batch.retire_recordings();
        require(batch.collect() != VK_SUCCESS && !fake.buffers.empty(), "old markers cannot certify untracked submission");
        require(batch.finish_device_shutdown(VK_SUCCESS) == VK_SUCCESS && batch.empty(), "terminal owner handles bounded failure");
    }
    fake = {};
    {
        PrivateCameraGpuBatch batch{dispatch(true)};
        PrivateCameraDescriptor out;
        require(batch.clone(handle<VkDescriptorSet>(3), handle<VkDescriptorSetLayout>(4), layout,
            elements, 53, 1, offsets, bytes, VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT |
                VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT, out) == VK_SUCCESS &&
            fake.pool_flags == VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT,
            "source POOL update-after-bind copy compatibility, independent of layout flags");
    }
    fake = {};
    for (unsigned scenario{}; scenario < 4; ++scenario) {
        fake = {};
        PrivateCameraGpuBatch a{dispatch(true)}, b{dispatch(true)}, later{dispatch(true)};
        PrivateCameraDescriptor da, db, dl;
        require(clone(a, da) == VK_SUCCESS && a.seal() && clone(b, db) == VK_SUCCESS && b.seal() &&
            clone(later, dl) == VK_SUCCESS && later.seal(), "shared completion setup");
        std::array<PrivateCameraGpuBatch*, 2> batches{&a, &b};
        if (scenario == 1) fake.fail_submit = 1;
        if (scenario == 2) batches[1] = &a;
        const auto result = PrivateCameraGpuBatch::track_submitted(batches, handle<VkQueue>(9));
        require((result == VK_SUCCESS) == (scenario == 0 || scenario == 3), "shared completion failure is fail-closed");
        require(fake.submit_calls == (scenario == 2 ? 0u : 1u), "ONE retirement submit for two used chunks");
        later.retire_recordings();
        require(later.collect() == VK_SUCCESS && later.empty(), "unused later chunk needs no GPU marker");
        if (scenario == 0 || scenario == 3) {
            a.retire_recordings();
            require(a.collect() == VK_NOT_READY, "shared marker protects first chunk");
            if (scenario == 3) require(PrivateCameraGpuBatch::track_submitted(std::span(batches).subspan(1), handle<VkQueue>(9)) == VK_SUCCESS,
                "only second chunk reused in another submission");
            signal_all();
            require(a.collect() == VK_SUCCESS && !fake.fences.empty(), "first retirement does not destroy second chunk's shared fence");
            b.retire_recordings();
            require(b.collect() == VK_SUCCESS && fake.fences.empty(), "shared fence destroyed exactly once after last reference");
        } else {
            a.retire_recordings(); b.retire_recordings(); signal_all();
            require(a.collect() != VK_SUCCESS, "failed shared marker cannot certify already-submitted work");
            a.finish_device_shutdown(VK_ERROR_DEVICE_LOST); b.finish_device_shutdown(VK_ERROR_DEVICE_LOST);
        }
        require(fake.buffers.empty() && fake.fences.empty(), "shared completion resources cleaned up");
    }
    for (unsigned scenario{};scenario<10;++scenario) {
        fake={};
        auto producer=std::make_unique<PrivateCameraGpuBatch>(dispatch(true));
        auto api=dispatch(true);
        if (scenario==1) api.device=handle<VkDevice>(900);
        PrivateCameraGpuBatch consumer{api};
        VkBuffer buffer{};
        require(producer->storage(512,buffer)==VK_SUCCESS,"shared generated allocation");
        const auto shared=producer->share(buffer);
        require(shared && shared.buffer()==buffer && shared.size()==512,"export private allocation with identity");
        std::array<VkDescriptorSetLayoutBinding,1> one{{{44,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr}}};
        std::array<CameraDescriptorElements,1> initialized{{{44,0,1}}};
        std::array<PrivateCameraBufferBinding,1> replaced{{{44,0,buffer,512,shared}}};
        if (scenario==2) replaced[0].buffer=handle<VkBuffer>(999);
        if (scenario==3) replaced[0].range=516;
        if (scenario==4) {
            producer->retire_recordings();require(producer->collect()==VK_SUCCESS && !shared,"metadata token cannot keep retired GPU storage alive");
        }
        const auto count=fake.operations.size();PrivateCameraDescriptor redirected;
        const auto cloned=consumer.clone_buffers(handle<VkDescriptorSet>(3),handle<VkDescriptorSetLayout>(4),
            one,initialized,{},replaced,0,redirected);
        if (scenario>=1 && scenario<=4) {
            require(cloned!=VK_SUCCESS && !redirected.set && count==fake.operations.size(),"foreign/stale/oversized token rejected before descriptor writes");
            continue;
        }
        require(cloned==VK_SUCCESS && fake.descriptors[redirected.set][{44,0}].buffer==buffer,"consumer retains actual private producer output");
        if (scenario==9) {
            PrivateCameraDescriptor another;
            require(consumer.clone_buffers(handle<VkDescriptorSet>(3),handle<VkDescriptorSetLayout>(4),
                one,initialized,{},replaced,0,another)==VK_SUCCESS,"one batch may reference shared buffer in several clones");
        }
        require(producer->seal() && consumer.seal(),"seal both private owners");
        require(producer->track_submitted(handle<VkQueue>(9))==VK_SUCCESS,"producer completion marker");
        if (scenario==7) fake.fail_submit=2;
        const auto queued=consumer.track_submitted(handle<VkQueue>(scenario==6 ? 10 : 9));
        if (scenario==6 || scenario==7) {
            require(queued!=VK_SUCCESS && consumer.completion_unknown(),"wrong queue or marker failure poisons shared output");
            signal_all();producer->retire_recordings();producer->collect();
            require(fake.buffers.count(buffer),"producer completion alone cannot release untracked consumer output");
            require(consumer.finish_device_shutdown(VK_SUCCESS)==VK_SUCCESS && !shared,"terminal device completion releases poisoned allocation");
            continue;
        }
        require(queued==VK_SUCCESS,"consumer completion marker");
        if (scenario==8) {
            producer.reset();
            require(fake.buffers.count(buffer),"destroying incomplete producer owner never frees GPU-in-use shared allocation");
            signal_all();require(consumer.finish_device_shutdown(VK_SUCCESS)==VK_SUCCESS && !shared,"surviving owner can release at terminal shutdown");
            continue;
        }
        if (scenario==5) {
            consumer.retire_recordings();
            require(consumer.collect()==VK_NOT_READY,"recording reset alone does not complete GPU work");
        }
        // Producer completed first; consumer's own fence is still pending.
        fake.fences.begin()->second=VK_SUCCESS;producer->retire_recordings();
        require(producer->collect()==VK_SUCCESS && fake.buffers.count(buffer),"later consumer keeps output alive beyond producer retirement");
        consumer.retire_recordings();require(consumer.collect()==VK_NOT_READY,"consumer fence protects shared allocation");
        signal_all();require(consumer.collect()==VK_SUCCESS && fake.buffers.empty() && fake.memories.empty() && !shared,
            "last completed GPU owner releases once even with external metadata tokens");
        require(consumer.finish_device_shutdown(VK_SUCCESS)==VK_SUCCESS && producer->finish_device_shutdown(VK_SUCCESS)==VK_SUCCESS,
            "terminal cleanup after normal retirement is idempotent");
    }
    std::cout << "Private GPU camera resources, compute pipeline capsules/generations, descriptor ordering and fence retirement tests passed\n";
}
