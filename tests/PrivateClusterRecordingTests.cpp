#include "engine/PrivateClusterDescriptor.hpp"
#include "FakePrivateCameraGpu.hpp"

#include <filesystem>
#include <fstream>

using namespace camera_gpu_test;
namespace fs=std::filesystem;
namespace {
using R=PrivateCameraResources;
std::map<uintptr_t,std::vector<std::byte>> uploads;
bool read_host(uintptr_t from,void* out,size_t size) noexcept {
    auto it=uploads.upper_bound(from);
    if(it==uploads.begin()) return false;
    --it;
    const auto at=from-it->first;
    if(at>it->second.size() || size>it->second.size()-at) return false;
    std::memcpy(out,it->second.data()+at,size);return true;
}
void load(const fs::path& file,auto& data) {
    std::ifstream f(file,std::ios::binary);
    auto bytes=std::as_writable_bytes(std::span(data));
    require(bool(f.read(reinterpret_cast<char*>(bytes.data()),bytes.size())) && f.peek()==EOF,"load exact fixture bytes");
}
}
void test_cluster_recording(const char* directory,const char* compact,unsigned first) {
    const fs::path dir(directory);
    R r;r.enable_draw_journal();
    const auto cb=handle<VkCommandBuffer>(10);
    const auto queue=handle<VkQueue>(11);
    r.commands(handle<VkCommandPool>(12),VK_COMMAND_BUFFER_LEVEL_PRIMARY,{&cb,1});
    const VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,nullptr,VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    r.begin(cb,VK_SUCCESS,&begin);
    auto api=dispatch(true);api.limits.maxUniformBufferRange=65536;
    const auto pool=handle<VkDescriptorPool>(13);
    r.pool(pool,{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO});
    r.semaphore(handle<VkSemaphore>(14),{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO});
    std::vector<std::unique_ptr<PrivateCameraGpuBatch>> batches;
    PrivateCameraImageLineage::Camera camera{9,2,3,4,1,6,{}};
    constexpr auto stage=VK_SHADER_STAGE_COMPUTE_BIT;
    constexpr auto point=VK_PIPELINE_BIND_POINT_COMPUTE;
    uintptr_t last_grid{};
    for(unsigned step=0;step<3;++step) {
        const uint32_t module=std::array{1260u,1685u,1686u}[step];
        const auto id=std::to_string(first+(step==2 ? 4 : 0));
        const auto base=uint32_t(1000+step*100);
        const auto shader=handle<VkShaderModule>(base);
        const auto pipeline=handle<VkPipeline>(base+1);
        const auto layout=handle<VkDescriptorSetLayout>(base+2);
        const auto pl=handle<VkPipelineLayout>(base+3);
        const auto set=handle<VkDescriptorSet>(base+4);
        const auto code_path=dir/("module-"+std::to_string(module)+".spv");
        std::vector<uint32_t> words(fs::file_size(code_path)/4);load(code_path,words);
        std::vector<VkDescriptorSetLayoutBinding> bindings;
        std::map<uint32_t,VkDescriptorBufferInfo> infos;
        for(auto slot:std::array{29u,44u,45u,46u,52u,53u,54u}) {
            if((!step && slot!=44) || (step==2 && slot==29)) continue;
            const bool ubo=slot>=52;
            const VkDeviceSize size=slot==52 || slot==53 ? 320 : slot==54 ? (step==2 ? 18432 : 57344) :
                slot==29 ? 32768 : slot==46 ? 103680 : slot==44 && step ? 4000016 : 4;
            const auto type=ubo ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            bindings.push_back({slot,type,1,stage,{}});
            auto b=handle<VkBuffer>(base+10+slot);auto mem=handle<VkDeviceMemory>(base+10+slot);
            VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};bi.size=size;
            bi.usage=ubo ? VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT : VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
            r.buffer(b,bi);
            VkMemoryAllocateInfo mi{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};mi.allocationSize=size;
            r.memory(mem,mi,VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
            r.bind_memory(b,mem,0);
            if(slot==52 || slot==53 || (slot==54 && step==2)) {
                const uintptr_t ptr=uintptr_t(base+slot)*0x10000;
                auto& data=uploads[ptr];data.resize(size);
                if(slot==54) load(compact,data); else load(dir/(id+"-b"+std::to_string(slot)+".bin"),data);
                if(slot==53) last_grid=ptr;
                r.mapped(mem,0,size,ptr);
            }
            infos[slot]={b,0,size};
        }
        r.layout(layout,{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,nullptr,0,uint32_t(bindings.size()),bindings.data()});
        r.pipeline_layout(pl,{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,nullptr,0,1,&layout});
        r.allocated({VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,nullptr,pool,1,&layout},{&set,1});
        for(const auto& b:bindings) {
            VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,set,b.binding,0,1,b.descriptorType};
            w.pBufferInfo=&infos.at(b.binding);r.updated({&w,1},{});
        }
        r.shader(shader,{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,nullptr,0,words.size()*4,words.data()});
        VkPipelineShaderStageCreateInfo s{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,nullptr,0,stage,shader,"main"};
        r.pipeline(pipeline,pl,point,{&s,1},true);
        r.bind(cb,point,pl,0,{&set,1},{});r.bind_pipeline(cb,point,pipeline);
        const std::array groups{step ? 270u : 1u,1u,1u};
        auto witness=r.cluster_for_dispatch(cb,groups,camera,read_host);
        if(!step) require(!witness,"do not replace reset");
        else {
            require(witness && witness->pass==3+step,"identified authored dispatch after reset and barrier");
            if(step==2) {
                auto stale=camera;++stale.pose;
                require(!r.cluster_for_dispatch(cb,groups,stale,read_host),"no switching eye lease mid-primary");
            }
            const auto bound=r.bound_set(cb,point,0);
            auto batch=std::make_unique<PrivateCameraGpuBatch>(api);
            stereo::PrivateCameraFamily family{};
            family.authored.projection=reflection_operand<stereo::Matrix4>(witness->source.grid,128);
            auto& e=family.eyes[camera.eye];e.unjittered_projection=family.authored.projection;
            e.unjittered_projection[8]=.12f;
            e.view_delta=e.inverse_view_delta=reflection_operand<stereo::Matrix4>(witness->source.grid,0);
            e.view_delta[12]=.032f;e.inverse_view_delta[12]=-.032f;
            PrivateCameraDescriptor descriptor;
            require(bound && stage_private_cluster_descriptor(*batch,*bound,*witness,family,descriptor) &&
                descriptor.set!=set && batch->seal(),"stage production grid and probe descriptor clone");
            witness->descriptor=descriptor.updates;batches.push_back(std::move(batch));
        }
        r.shader_command(cb,R::ShaderCommand::Dispatch,true,true,{},groups);
        if(witness) require(r.cluster_dispatched(std::move(*witness)),"attach immutable bindings to exact command");
        if(step!=2) {
            VkBufferMemoryBarrier b{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
            b.srcAccessMask=b.dstAccessMask=VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT;
            b.srcQueueFamilyIndex=b.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;b.buffer=infos[44].buffer;b.size=VK_WHOLE_SIZE;
            r.pipeline_barrier(cb,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,0,{},{&b,1},{});
        }
    }
    r.end(cb,VK_SUCCESS);
    VkSubmitInfo info{VK_STRUCTURE_TYPE_SUBMIT_INFO};info.commandBufferCount=1;info.pCommandBuffers=&cb;
    const auto inspect=[&]{return r.prepare_submission(queue,0,{&info,1},VK_NULL_HANDLE,read_host);};
    auto good=inspect();
    require(good && good->submitted_reflection_clusters.size()==3,"all three dispatch witnesses reached submit");
    const auto& actual=good->submitted_reflection_clusters.at(5);
    require(actual.applied==camera && reflection_operand<float>(actual.grid,128+8*4)==.12f &&
        actual.probes.size()==cluster_probe_bytes,"submit uses actual private uploads, not original grid");
    uploads[last_grid].back()^=std::byte{1};
    auto stale=inspect();
    require(stale && !stale->submitted_reflection_clusters.contains(5),"late original ring write suppresses receipt");
    uploads.clear();
    std::cout<<"Verified cluster recording, clone, submit and late-write rejection.\n";
}
