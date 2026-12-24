#pragma once

#include "layer/StockGeometryLab.hpp"
#include "layer/StockGeometryContract.hpp"
#include "layer/LayerState.hpp"

#include "common/StockGeometryWriter.hpp"
#include <bitset>
#include <numeric>
#include <stdexcept>

namespace detroitvr {
namespace {
using namespace geometry;
using Access=PrivateCameraResources::ShaderBufferAccess;
using Slice=PrivateCameraResources::BufferSlice;
using Command=PrivateCameraResources::RecordedCameraCommand;
using Submission=PrivateCameraResources::Submission;

namespace program {
#include "StockGeometryPrograms.inc"
}

#define LAB_FUNCTIONS(X) \
    X(CreateBuffer) X(DestroyBuffer) X(GetBufferMemoryRequirements) X(BindBufferMemory) \
    X(AllocateMemory) X(FreeMemory) X(MapMemory) X(UnmapMemory) \
    X(CreateImage) X(DestroyImage) X(GetImageMemoryRequirements) X(BindImageMemory) \
    X(CreateImageView) X(DestroyImageView) X(CreateRenderPass) X(DestroyRenderPass) \
    X(CreateFramebuffer) X(DestroyFramebuffer) X(CreateFence) X(DestroyFence) X(GetFenceStatus) X(ResetFences) \
    X(CreateCommandPool) X(DestroyCommandPool) X(AllocateCommandBuffers) X(ResetCommandPool) \
    X(BeginCommandBuffer) X(EndCommandBuffer) X(CreateShaderModule) X(DestroyShaderModule) \
    X(CreateDescriptorSetLayout) X(DestroyDescriptorSetLayout) X(CreatePipelineLayout) X(DestroyPipelineLayout) \
    X(CreateDescriptorPool) X(DestroyDescriptorPool) X(AllocateDescriptorSets) X(UpdateDescriptorSets) X(ResetDescriptorPool) \
    X(CreateComputePipelines) X(CreateGraphicsPipelines) X(DestroyPipeline) \
    X(CmdPipelineBarrier) X(CmdDispatch) X(CmdBindDescriptorSets) X(CmdBindPipeline) X(CmdBeginRenderPass) \
    X(CmdNextSubpass) X(CmdEndRenderPass) X(CmdSetViewport) X(CmdBindIndexBuffer) X(CmdDrawIndexed) X(CmdPushConstants) X(CmdCopyImageToBuffer)

struct Api {
#define MEMBER(x) PFN_vk##x x{};
    LAB_FUNCTIONS(MEMBER)
#undef MEMBER
    bool load(const DeviceState& state) {
#define LOAD(x) x=reinterpret_cast<PFN_vk##x>(state.next_get_device_proc_addr(state.device,"vk" #x)); if(!x) return false;
        LAB_FUNCTIONS(LOAD)
#undef LOAD
        return true;
    }
};
#undef LAB_FUNCTIONS

void check(VkResult result,const char* step) {
    if(result!=VK_SUCCESS) throw std::runtime_error(std::string(step)+" VkResult="+std::to_string(result));
}

struct Buffer {
    VkBuffer handle{};
    VkDeviceMemory memory{};
    std::byte* map{};
    VkDeviceSize size{};
    VkDescriptorBufferInfo info(VkDeviceSize bytes=0) const {return {handle,0,bytes ? bytes : size};}
    std::span<const std::byte> contents() const {return {map,size_t(size)};}
};
struct Target {
    VkImage image{};
    VkDeviceMemory memory{};
    VkImageView view[2]{};
    Buffer readback;
    std::span<const uint32_t> pixels() const {
        return {reinterpret_cast<const uint32_t*>(readback.map),size_t(readback.size/4)};
    }
};
struct Draw {
    Slice indices;
    VkIndexType type{};
    Command::IndexedArguments args;
    VkDescriptorBufferInfo positions;
    uint32_t lane{},vertexBase{},tag{};
    VkDescriptorBufferInfo passData{},normals{},previous{},material{};
    uint32_t normalBase{},normalStride{},previousBase{};
    uint32_t clothStride{};
};
// Comparison only. Never bind a descriptor from an earlier draw or submit.
struct MotionStream {
    Slice indices,positions;
    VkIndexType type;
    uint32_t first,count;
    int32_t offset;
    uint32_t lane,base,stride;
    bool operator==(const MotionStream&) const = default;
};
struct Source {
    uint64_t pair{},submit{},ordinal{};
    uint32_t first{};
    Slice original;
    Inputs inputs;
    Camera::Packed rows;
    VkDescriptorBufferInfo model[2]{};
    std::array<stereo::Matrix4,2> lenses{};
    bool continued{};
};

constexpr VkShaderStageFlags cs=VK_SHADER_STAGE_COMPUTE_BIT,vs=VK_SHADER_STAGE_VERTEX_BIT;
constexpr auto storage=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
constexpr auto uniform=VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
constexpr auto compute=VK_PIPELINE_BIND_POINT_COMPUTE,graphics=VK_PIPELINE_BIND_POINT_GRAPHICS;
constexpr VkExtent2D extent{width*2,height};
constexpr VkImageAspectFlags aspects[]={VK_IMAGE_ASPECT_COLOR_BIT,VK_IMAGE_ASPECT_DEPTH_BIT,VK_IMAGE_ASPECT_COLOR_BIT};
constexpr VkFormat formats[]={VK_FORMAT_R8G8B8A8_UNORM,VK_FORMAT_D32_SFLOAT,VK_FORMAT_R16G16_SFLOAT};
constexpr unsigned attachmentCount=std::size(formats),maxBatches=12;

struct LabGpu {
    Api api;
    VkDevice device{};
    VkPhysicalDeviceMemoryProperties memory{};
    VkCommandPool pool{};
    VkCommandBuffer commands[maxBatches+2]{};
    VkDescriptorPool descriptors{};
    VkDescriptorSetLayout layouts[2]{};
    VkPipelineLayout pipelines[2]{};
    VkShaderModule shaders[4]{};
    VkPipeline matrix[2]{},raster[3]{};
    VkRenderPass pass[2]{};
    VkFramebuffer fb[2]{};
    Target targets[attachmentCount];
    Buffer objects,selectors,counts,camera[3],out[3],lenses;
    VkFence completion{};
    VkQueue owner{};
    uint32_t family{},readers{},usedReaders{},unknownReaders{};
    uint32_t biasedDraws{};
    uint32_t clothReads{},clothDraws{},clothMotion{},clothUnmatched{},clothMissing{};
    uint32_t compactCloth{},sharedStageDraws{};
    uint32_t extraReaders{},extraMotion{},matchedSurfaces{},matchedShared{},unresolvedMatrix{};
    std::vector<MotionStream> motionStreams;
    uint64_t unknownVS{};
    std::bitset<max_lanes> usedLanes;
    bool inFlight{},failed{},measured{},assembled{},sealed{},triangleLimit{};
    uint32_t draws{},triangles{},age{},batches{},normalDraws{},velocityDraws{},missingPass{},missingInput{};
    uint64_t drawSequence{},lastPair{};
    Source live;

    void release(Buffer& b) const {
        if(b.map) api.UnmapMemory(device,b.memory);
        if(b.handle) api.DestroyBuffer(device,b.handle,nullptr);
        if(b.memory) api.FreeMemory(device,b.memory,nullptr);
    }
    void release() {
        if(device) {
            if(pool) api.DestroyCommandPool(device,pool,nullptr);
            if(descriptors) api.DestroyDescriptorPool(device,descriptors,nullptr);
            for(auto f:fb) if(f) api.DestroyFramebuffer(device,f,nullptr);
            for(auto p:raster) if(p) api.DestroyPipeline(device,p,nullptr);
            for(auto p:pass) if(p) api.DestroyRenderPass(device,p,nullptr);
            for(auto& t:targets) {
                for(auto v:t.view) if(v) api.DestroyImageView(device,v,nullptr);
                if(t.image) api.DestroyImage(device,t.image,nullptr);
                if(t.memory) api.FreeMemory(device,t.memory,nullptr);
                release(t.readback);
            }
            for(auto p:matrix) if(p) api.DestroyPipeline(device,p,nullptr);
            for(auto p:pipelines) if(p) api.DestroyPipelineLayout(device,p,nullptr);
            for(auto l:layouts) if(l) api.DestroyDescriptorSetLayout(device,l,nullptr);
            for(auto s:shaders) if(s) api.DestroyShaderModule(device,s,nullptr);
            if(completion) api.DestroyFence(device,completion,nullptr);
            for(auto& b:out) release(b);
            for(auto& b:camera) release(b);
            release(objects);release(selectors);release(counts);release(lenses);
        }
        *this={};
    }
    void allocate(VkMemoryRequirements r,VkMemoryPropertyFlags flags,VkDeviceMemory& result) {
        for(uint32_t i=0;i<memory.memoryTypeCount;++i) {
            const auto f=memory.memoryTypes[i].propertyFlags;
            if((r.memoryTypeBits&(1u<<i)) && (f&flags)==flags &&
                    !(f&(VK_MEMORY_PROPERTY_PROTECTED_BIT|VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT))) {
                VkMemoryAllocateInfo a{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,nullptr,r.size,i};
                check(api.AllocateMemory(device,&a,nullptr,&result),"allocation");
                return;
            }
        }
        throw std::runtime_error("memory type unavailable");
    }
    void create(Buffer& b,VkDeviceSize size,VkBufferUsageFlags usage) {
        b.size=size;
        VkBufferCreateInfo c{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        c.size=size;c.usage=usage;
        check(api.CreateBuffer(device,&c,nullptr,&b.handle),"buffer");
        VkMemoryRequirements r;
        api.GetBufferMemoryRequirements(device,b.handle,&r);
        // Scattered comparisons on a write-combined mapping stall the
        // render thread. Decline this lab on devices without cached memory.
        allocate(r,VK_MEMORY_PROPERTY_HOST_COHERENT_BIT|VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|
            VK_MEMORY_PROPERTY_HOST_CACHED_BIT,b.memory);
        check(api.BindBufferMemory(device,b.handle,b.memory,0),"bind");
        void* ptr{};
        check(api.MapMemory(device,b.memory,0,size,0,&ptr),"map");
        b.map=static_cast<std::byte*>(ptr);
    }
    void layout(uint32_t i,std::span<const VkDescriptorSetLayoutBinding> bindings) {
        VkDescriptorSetLayoutCreateInfo sl{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        sl.bindingCount=uint32_t(bindings.size());sl.pBindings=bindings.data();
        check(api.CreateDescriptorSetLayout(device,&sl,nullptr,&layouts[i]),"descriptor layout");
        VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        VkPushConstantRange pc{vs,0,36};
        pl.setLayoutCount=1;pl.pSetLayouts=layouts+i;
        if(i) {pl.pushConstantRangeCount=1;pl.pPushConstantRanges=&pc;}
        check(api.CreatePipelineLayout(device,&pl,nullptr,&pipelines[i]),"pipeline layout");
    }
    VkDescriptorSet set(unsigned i) {
        VkDescriptorSetAllocateInfo a{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,nullptr,descriptors,1,layouts+i};
        VkDescriptorSet s{};
        check(api.AllocateDescriptorSets(device,&a,&s),"set");
        return s;
    }
    VkPipelineShaderStageCreateInfo stage(unsigned slot,VkShaderStageFlagBits bit,std::span<const uint32_t> words) {
        VkShaderModuleCreateInfo m{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        m.codeSize=words.size_bytes();m.pCode=words.data();
        check(api.CreateShaderModule(device,&m,nullptr,&shaders[slot]),"shader");
        return {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,nullptr,0,bit,shaders[slot],"main"};
    }
    void create_targets() {
        VkAttachmentDescription descriptions[attachmentCount]{};
        VkImageView views[2][attachmentCount]{};
        for(unsigned i=0;i<attachmentCount;++i) {
            auto& t=targets[i];
            VkImageCreateInfo im{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
            im.imageType=VK_IMAGE_TYPE_2D;im.format=formats[i];im.extent={extent.width,extent.height,1};
            im.mipLevels=1;im.arrayLayers=2;im.samples=VK_SAMPLE_COUNT_1_BIT;
            im.usage=VK_IMAGE_USAGE_TRANSFER_SRC_BIT|(i==1 ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT :
                                                        VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);
            check(api.CreateImage(device,&im,nullptr,&t.image),"image");
            VkMemoryRequirements r;
            api.GetImageMemoryRequirements(device,t.image,&r);
            allocate(r,VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,t.memory);
            check(api.BindImageMemory(device,t.image,t.memory,0),"bind image");
            VkImageViewCreateInfo v{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
            v.image=t.image;v.viewType=VK_IMAGE_VIEW_TYPE_2D;v.format=im.format;v.subresourceRange={aspects[i],0,1,0,1};
            for(unsigned layer=0;layer<2;++layer) {
                v.subresourceRange.baseArrayLayer=layer;
                check(api.CreateImageView(device,&v,nullptr,&t.view[layer]),"view");
                views[layer][i]=t.view[layer];
            }
            descriptions[i]={0,im.format,im.samples,VK_ATTACHMENT_LOAD_OP_CLEAR,VK_ATTACHMENT_STORE_OP_STORE,
                VK_ATTACHMENT_LOAD_OP_DONT_CARE,VK_ATTACHMENT_STORE_OP_DONT_CARE,
                VK_IMAGE_LAYOUT_UNDEFINED,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL};
            create(t.readback,extent.width*extent.height*8,VK_BUFFER_USAGE_TRANSFER_DST_BIT);
        }
        // Split output locations without requiring independentBlend on the
        // game's device. An equal-depth material must not erase deform motion.
        constexpr VkAttachmentReference unused{VK_ATTACHMENT_UNUSED,VK_IMAGE_LAYOUT_UNDEFINED};
        VkAttachmentReference motion[]={unused,{2,VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL}};
        VkAttachmentReference color[]={{0,VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL},unused};
        VkAttachmentReference depth{1,VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
        uint32_t keep[]={0,2};
        VkSubpassDescription sub[2]{};
        for(unsigned i=0;i<2;++i) {
            sub[i].pipelineBindPoint=graphics;
            sub[i].colorAttachmentCount=2;
            sub[i].pColorAttachments=i ? color : motion;
            sub[i].pDepthStencilAttachment=&depth;
            sub[i].preserveAttachmentCount=1;
            sub[i].pPreserveAttachments=&keep[i];
        }
        constexpr auto stages=VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT|VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT|
            VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
        constexpr auto writes=VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT|VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        constexpr auto access=writes|VK_ACCESS_COLOR_ATTACHMENT_READ_BIT|VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT;
        constexpr auto next=stages|VK_PIPELINE_STAGE_TRANSFER_BIT;
        constexpr auto reads=access|VK_ACCESS_TRANSFER_READ_BIT;
        VkSubpassDependency dep[]={{VK_SUBPASS_EXTERNAL,0,stages,stages,writes,access,0},
            {VK_SUBPASS_EXTERNAL,1,stages,stages,writes,access,0},
            {0,1,stages,stages,writes,access,VK_DEPENDENCY_BY_REGION_BIT},
            {0,VK_SUBPASS_EXTERNAL,stages,next,writes,reads,0},
            {1,VK_SUBPASS_EXTERNAL,stages,next,access,reads,0}};
        VkRenderPassCreateInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,nullptr,0,attachmentCount,descriptions,
            uint32_t(std::size(sub)),sub,uint32_t(std::size(dep)),dep};
        check(api.CreateRenderPass(device,&rp,nullptr,&pass[0]),"clear pass");
        for(auto& a:descriptions) {
            a.loadOp=VK_ATTACHMENT_LOAD_OP_LOAD;
            a.initialLayout=a.finalLayout;
        }
        check(api.CreateRenderPass(device,&rp,nullptr,&pass[1]),"continue pass");
        for(unsigned layer=0;layer<2;++layer) {
            VkFramebufferCreateInfo f{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,nullptr,0,pass[0],attachmentCount,views[layer],
                extent.width,extent.height,1};
            check(api.CreateFramebuffer(device,&f,nullptr,&fb[layer]),"framebuffer");
        }
    }
    void create_raster() {
        create_targets();
        const VkDescriptorSetLayoutBinding desc[]={{0,storage,1,vs},{1,storage,1,vs},{2,storage,1,vs},
            {3,storage,1,vs},{4,uniform,1,vs},{5,uniform,1,vs},{6,storage,1,vs}};
        layout(1,desc);
        VkPipelineShaderStageCreateInfo stages[]={
            stage(2,VK_SHADER_STAGE_VERTEX_BIT,program::vert),stage(3,VK_SHADER_STAGE_FRAGMENT_BIT,program::frag)};
        VkSpecializationMapEntry e{0,0,4};
        VkSpecializationInfo spec{1,&e,4,&width};
        stages[1].pSpecializationInfo=&spec;
        VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
        ia.topology=VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        VkRect2D rect{{},extent};
        VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
        vp.viewportCount=1;vp.scissorCount=1;vp.pScissors=&rect;
        VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
        rs.lineWidth=1;
        VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
        ms.rasterizationSamples=VK_SAMPLE_COUNT_1_BIT;
        VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
        ds.depthTestEnable=ds.depthWriteEnable=VK_TRUE;ds.depthCompareOp=VK_COMPARE_OP_GREATER;
        VkPipelineColorBlendAttachmentState ca[2]{};
        for(auto& a:ca) a.colorWriteMask=15;
        VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        cb.attachmentCount=2;cb.pAttachments=ca;
        VkDynamicState dynamic=VK_DYNAMIC_STATE_VIEWPORT;
        VkPipelineDynamicStateCreateInfo dy{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,nullptr,0,1,&dynamic};
        VkGraphicsPipelineCreateInfo p{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
        p.stageCount=2;p.pStages=stages;p.pVertexInputState=&vi;p.pInputAssemblyState=&ia;p.pViewportState=&vp;
        p.pRasterizationState=&rs;p.pMultisampleState=&ms;p.pDepthStencilState=&ds;p.pColorBlendState=&cb;
        p.pDynamicState=&dy;p.layout=pipelines[1];p.renderPass=pass[0];
        // Reverse Z: either kind of surface replaces a farther one. Only
        // explicit previous positions win ties, even across later submits.
        check(api.CreateGraphicsPipelines(device,VK_NULL_HANDLE,1,&p,nullptr,&raster[0]),"depth and rigid motion");
        ds.depthCompareOp=VK_COMPARE_OP_GREATER_OR_EQUAL;
        check(api.CreateGraphicsPipelines(device,VK_NULL_HANDLE,1,&p,nullptr,&raster[1]),"depth and deform motion");
        p.subpass=1;
        ds.depthWriteEnable=VK_FALSE;ds.depthCompareOp=VK_COMPARE_OP_EQUAL;
        check(api.CreateGraphicsPipelines(device,VK_NULL_HANDLE,1,&p,nullptr,&raster[2]),"surface");
    }

    void open(const DeviceState& dev,const Submission& s) {
        if(!dev.next_get_device_proc_addr || !dev.set_loader_data || !api.load(dev))
            throw std::runtime_error("missing device entry");
        device=dev.device;memory=dev.memory_properties;owner=s.queue;family=s.family;
        VkCommandPoolCreateInfo p{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        p.queueFamilyIndex=s.family;
        check(api.CreateCommandPool(device,&p,nullptr,&pool),"pool");
        VkCommandBufferAllocateInfo c{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,nullptr,pool,VK_COMMAND_BUFFER_LEVEL_PRIMARY,maxBatches+2};
        check(api.AllocateCommandBuffers(device,&c,commands),"commands");
        for(auto cmd:commands) check(dev.set_loader_data(device,cmd),"loader");
        VkFenceCreateInfo f{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        check(api.CreateFence(device,&f,nullptr,&completion),"fence");
        VkDescriptorPoolSize sizes[]={{storage,15*max_draws+18},{uniform,6*max_draws+3}};
        VkDescriptorPoolCreateInfo d{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,nullptr,0,3*max_draws+3,2,sizes};
        check(api.CreateDescriptorPool(device,&d,nullptr,&descriptors),"descriptors");
        create(objects,max_lanes*4,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
        create(selectors,max_lanes*4,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
        create(counts,16,VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
        create(lenses,sizeof(live.lenses),VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
        for(unsigned i=0;i<3;++i) {
            create(camera[i],sizeof(Camera::Packed),VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
            create(out[i],max_lanes*(i ? 256 : 512),VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
        }
        const VkDescriptorSetLayoutBinding matrixBindings[]={
            {24,storage,1,cs},{25,storage,1,cs},{26,storage,1,cs},{27,storage,1,cs},
            {28,storage,1,cs},{44,storage,1,cs},{52,uniform,1,cs}};
        layout(0,matrixBindings);
        for(unsigned i=0;i<2;++i) {
            VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
            ci.layout=pipelines[0];
            ci.stage=i ? stage(i,VK_SHADER_STAGE_COMPUTE_BIT,program::matrix597)
                       : stage(i,VK_SHADER_STAGE_COMPUTE_BIT,program::matrix598);
            check(api.CreateComputePipelines(device,VK_NULL_HANDLE,1,&ci,nullptr,&matrix[i]),"compute");
        }
        create_raster();
    }
    void begin(VkCommandBuffer cmd) {
        VkCommandBufferBeginInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,nullptr,VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
        check(api.BeginCommandBuffer(cmd,&info),"begin commands");
        VkMemoryBarrier read{VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,VK_ACCESS_MEMORY_WRITE_BIT,
            VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_INDEX_READ_BIT|VK_ACCESS_UNIFORM_READ_BIT};
        api.CmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT|
            VK_PIPELINE_STAGE_VERTEX_INPUT_BIT|VK_PIPELINE_STAGE_VERTEX_SHADER_BIT,0,1,&read,0,nullptr,0,nullptr);
    }
    void finish(VkCommandBuffer cmd) {
        // Finish all borrowed reads before the game can recycle these buffers.
        // Publication to the host is private; never wait the game queue idle.
        VkMemoryBarrier host{VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,VK_ACCESS_SHADER_WRITE_BIT|
            VK_ACCESS_TRANSFER_WRITE_BIT,VK_ACCESS_HOST_READ_BIT};
        api.CmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT|
            VK_PIPELINE_STAGE_HOST_BIT,0,1,&host,0,nullptr,0,nullptr);
        check(api.EndCommandBuffer(cmd),"end commands");
    }
    void dispatch(VkCommandBuffer cmd) {
        std::memcpy(lenses.map,live.lenses.data(),sizeof(live.lenses));
        const uint32_t n=uint32_t(live.inputs.models.size());
        std::memcpy(objects.map,live.inputs.models.data(),n*4);
        std::memcpy(selectors.map,live.inputs.selectors.data(),n*4);
        std::memset(counts.map,0,16);
        std::memcpy(counts.map,&n,4);
        for(unsigned i=0;i<3;++i) {
            const auto rows=i ? mono(live.rows,i-1) : live.rows;
            std::memcpy(camera[i].map,rows.data(),rows.size());
            auto desc=set(0);
            VkDescriptorBufferInfo buffers[]={objects.info(n*4),selectors.info(n*4),live.model[0],live.model[1],
                camera[i].info(),out[i].info(n*(i ? 256 : 512)),counts.info()};
            constexpr unsigned slots[]={24,25,26,27,28,44,52};
            VkWriteDescriptorSet writes[7]{};
            for(unsigned j=0;j<7;++j)
                writes[j]={VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,desc,slots[j],0,1,
                    j==6 ? uniform : storage,nullptr,&buffers[j]};
            api.UpdateDescriptorSets(device,7,writes,0,nullptr);
            api.CmdBindPipeline(cmd,compute,matrix[i!=0]);
            api.CmdBindDescriptorSets(cmd,compute,pipelines[0],0,1,&desc,0,nullptr);
            api.CmdDispatch(cmd,(n+63)/64,1,1);
        }
    }
    void paint(VkCommandBuffer cmd,std::span<const Draw> jobs) {
        if(jobs.empty() || batches>=maxBatches || jobs.size()>max_draws-draws)
            throw std::runtime_error("invalid batch");
        VkMemoryBarrier ready{VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,VK_ACCESS_SHADER_WRITE_BIT,VK_ACCESS_SHADER_READ_BIT};
        api.CmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_PIPELINE_STAGE_VERTEX_SHADER_BIT,
            0,1,&ready,0,nullptr,0,nullptr);
        // Only the first batch clears. Each subsequent submission reads its
        // own live inputs and retains the preceding private depth & surfaces.
        VkClearValue clear[attachmentCount]{};
        VkRenderPassBeginInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,nullptr,pass[batches!=0],fb[0],
            {{},extent},attachmentCount,clear};
        std::vector<std::array<VkDescriptorSet,3>> sets(jobs.size());
        for(size_t j=0;j<jobs.size();++j) {
            const auto& d=jobs[j];
            if(!d.passData.buffer || d.passData.range<4044 || !d.positions.buffer ||
                (d.normalStride && !d.normals.buffer) || (d.material.buffer && d.material.range!=32) ||
                (d.clothStride ? ((d.clothStride!=24 && d.clothStride!=48) || d.normalStride || d.material.buffer ||
                    d.positions.range<d.clothStride || (d.previous.buffer && d.previous.range<d.clothStride))
                    : !live.inputs.contains(d.lane)))
                throw std::runtime_error("geometry descriptor contract");
            if(!d.clothStride) usedLanes.set(d.lane);
            normalDraws+=d.normalStride!=0;
            velocityDraws+=d.previous.buffer!=VK_NULL_HANDLE;
            biasedDraws+=d.material.buffer!=VK_NULL_HANDLE;
            clothDraws+=d.clothStride!=0;
            compactCloth+=d.clothStride==24;
            clothMotion+=d.clothStride && d.previous.buffer;
            for(unsigned i=0;i<3;++i) {
                auto desc=sets[j][i]=set(1);
                const VkDescriptorBufferInfo data[]={d.clothStride ? camera[i].info(384) :
                    out[i].info(live.inputs.models.size()*(i ? 256 : 512)),d.positions,
                    d.normalStride ? d.normals : d.positions,d.previous.buffer ? d.previous : d.positions,
                    d.passData,lenses.info(),d.material.buffer ? d.material : out[i].info(32)};
                VkWriteDescriptorSet bindings[std::size(data)]{};
                for(unsigned b=0;b<std::size(data);++b) bindings[b]={VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,
                    desc,b,0,1,(b==4 || b==5) ? uniform : storage,nullptr,&data[b]};
                api.UpdateDescriptorSets(device,uint32_t(std::size(bindings)),bindings,0,nullptr);
            }
        }
        // Keep origins identical: moving one reference viewport changes
        // fixed-point rasterization. Both layers use the same two depth tests.
        for(unsigned layer=0;layer<2;++layer) {
            rp.framebuffer=fb[layer];
            api.CmdBeginRenderPass(cmd,&rp,VK_SUBPASS_CONTENTS_INLINE);
            const VkViewport viewport{0,0,float(extent.width),float(height),0,1};
            api.CmdSetViewport(cmd,0,1,&viewport);
            for(unsigned sub=0;sub<2;++sub) {
                if(sub) api.CmdNextSubpass(cmd,VK_SUBPASS_CONTENTS_INLINE);
                VkPipeline bound{};
                for(unsigned i=layer;i<=(layer ? 2u : 0u);++i) for(size_t j=0;j<jobs.size();++j) {
                    const auto& d=jobs[j];
                    const auto pipeline=raster[sub ? 2 : unsigned(d.previous.buffer!=VK_NULL_HANDLE)];
                    if(bound!=pipeline) {
                        api.CmdBindPipeline(cmd,graphics,pipeline);
                        bound=pipeline;
                    }
                    const auto selector=d.clothStride ? 0u : live.inputs.selectors[d.lane];
                    const auto reset=live.rows[selector*Camera::stride+384]!=std::byte{};
                    const uint32_t constants[]={d.lane,d.vertexBase,i,d.tag,d.normalBase,d.normalStride,
                        d.previous.buffer ? d.previousBase : d.vertexBase,uint32_t(live.continued && !reset),
                        d.clothStride ? (d.clothStride==24 ? 3u : 2u) : uint32_t(d.material.buffer!=VK_NULL_HANDLE)};
                    api.CmdBindDescriptorSets(cmd,graphics,pipelines[1],0,1,&sets[j][i],0,nullptr);
                    api.CmdBindIndexBuffer(cmd,d.indices.buffer,d.indices.offset,d.type);
                    api.CmdPushConstants(cmd,pipelines[1],vs,0,sizeof(constants),constants);
                    api.CmdDrawIndexed(cmd,d.args.indices,i ? 1 : 2,d.args.first_index,d.args.vertex_offset,i ? i-1 : 0);
                }
            }
            api.CmdEndRenderPass(cmd);
        }
        ++batches;
        draws+=uint32_t(jobs.size());
    }
    void readback(VkCommandBuffer cmd) {
        if(!batches) return;
        for(unsigned i=0;i<attachmentCount;++i) {
            VkBufferImageCopy region{};
            region.imageSubresource={aspects[i],0,0,2};
            region.imageExtent={extent.width,extent.height,1};
            api.CmdCopyImageToBuffer(cmd,targets[i].image,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,targets[i].readback.handle,1,&region);
        }
    }
    // No game waits or semaphores. This single private fence retires every
    // diagnostic command buffer in queue order, including the matrix writer.
    void seal(PFN_vkQueueSubmit send) {
        if(sealed || !assembled) return;
        auto cmd=commands[maxBatches+1];
        begin(cmd);
        readback(cmd);
        finish(cmd);
        VkSubmitInfo s{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        s.commandBufferCount=1;s.pCommandBuffers=&cmd;
        check(send(owner,1,&s,completion),"readback");
        inFlight=sealed=true;
        assembled=false;
    }
    std::vector<uint32_t> pair_pixels() const {
        std::vector<uint32_t> pixels{width,height};
        pixels.reserve(2+2*width*height);
        const auto rgba=targets[0].pixels();
        for(size_t eye=0;eye<2;++eye) for(size_t y=0;y<height;++y) for(size_t x=0;x<width;++x) {
            const auto c=rgba[y*extent.width+eye*width+x];
            pixels.push_back(0xff000000u|((c&255u)<<16)|(c&0xff00u)|((c>>16)&255u));
        }
        return pixels;
    }
    void report() {
        if(!live.pair || measured || !sealed || inFlight) return;
        const auto start=std::chrono::steady_clock::now();
        measured=true;
        if(!live.submit) return; // The standalone fixture is not a live receipt.
        const auto c=compare(live.inputs,out[0].contents(),out[1].contents(),out[2].contents());
        std::ostringstream line;
        line<<"Native lab completed pair="<<live.pair<<" source="<<live.submit<<':'<<live.ordinal<<" reader="<<drawSequence
            <<" active="<<live.inputs.count<<" fields="<<c.fields<<" mismatched="<<c.unequal
            <<" distinctMVP="<<c.distinct<<" draws="<<draws<<" triangles="<<triangles
            <<" batches="<<batches<<" normals="<<normalDraws<<" previousB39="<<velocityDraws
            <<" biasedB34="<<biasedDraws
            <<" clothReads="<<clothReads<<" clothDraws="<<clothDraws<<" clothPrev="<<clothMotion
            <<" clothUnmatched="<<clothUnmatched<<" clothMissing="<<clothMissing
            <<" compactCloth="<<compactCloth<<" sharedStageDraws="<<sharedStageDraws
            <<" extraReaders="<<extraReaders<<" extraMotion="<<extraMotion<<" matchedSurfaces="<<matchedSurfaces
            <<" matchedShared="<<matchedShared<<" unresolvedMatrix="<<unresolvedMatrix
            <<" missingPass="<<missingPass<<" missingInput="<<missingInput
            <<" readers="<<readers<<" usedReaders="<<usedReaders<<" usedLanes="<<usedLanes.count()
            <<" unknownReaders="<<unknownReaders<<" unknownVS="<<std::hex<<unknownVS<<std::dec
            <<" budgetHit="<<(draws>=max_draws || batches>=maxBatches || triangleLimit);
        std::vector<uint32_t> pixels;
        if(batches) {
            const auto z=coverage(targets[0].pixels(),targets[1].pixels(),targets[2].pixels());
            line<<" covered="<<z.pixels[0]<<':'<<z.pixels[1]<<" cross="<<z.stereo
                <<" depthDiff="<<z.differentDepth[0]<<':'<<z.differentDepth[1]
                <<" colorDiff="<<z.differentSurface[0]<<':'<<z.differentSurface[1]
                <<" velocityDiff="<<z.differentMotion[0]<<':'<<z.differentMotion[1]
                <<" moving="<<z.moving[0]<<':'<<z.moving[1]<<" nonfinite="<<z.invalid
                <<" geometryMatch="<<(z.ok() && c.ok());
            if(c.ok() && z.ok()) pixels=pair_pixels();
        }
        line<<" verifyUs="<<std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now()-start).count();
        if(pixels.empty() || !log::queue_geometry(live.pair,std::move(pixels),line.str()))
            log::write(log::Level::Info,line.str()+" transportFixture=0");
    }
    void poll() {
        if(!device || failed || !live.pair || measured) return;
        if(age<100) ++age;
        if(inFlight) {
            auto status=api.GetFenceStatus(device,completion);
            if(status==VK_NOT_READY) return;
            check(status,"lab completion");
            inFlight=false;
        }
        report();
    }
    void reset(Source&& src) {
        if(assembled || inFlight) throw std::runtime_error("in-flight recycle");
        report();
        check(api.ResetCommandPool(device,pool,0),"reset commands");
        check(api.ResetDescriptorPool(device,descriptors,0),"reset sets");
        check(api.ResetFences(device,1,&completion),"reset fences");
        live=std::move(src);
        measured=assembled=sealed=triangleLimit=false;
        draws=triangles=age=batches=normalDraws=velocityDraws=missingPass=missingInput=0;
        readers=usedReaders=unknownReaders=biasedDraws=0;
        clothReads=clothDraws=clothMotion=clothUnmatched=clothMissing=0;
        compactCloth=sharedStageDraws=0;
        extraReaders=extraMotion=matchedSurfaces=matchedShared=unresolvedMatrix=0;
        motionStreams.clear();
        unknownVS=0;
        usedLanes.reset();
        drawSequence=0;
        lastPair=live.pair;
    }
    void disable(const char* why) noexcept {
        failed=true;
        try {log::write(log::Level::Warning,std::string("Native lab stopped, reference retained: ")+why);}
        catch(...) {}
    }
};
LabGpu gpu;

} // namespace
} // namespace detroitvr
