#include "layer/StockMultiviewCache.hpp"
#include "layer/StockMultiviewGuard.hpp"
#include <glm/packing.hpp>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <vector>

namespace {
using namespace detroitvr::mv;
#define CHECK(condition) do {if(!(condition)){std::fprintf(stderr,"MV line %d: %s\n",__LINE__,#condition);return 1;}} while(false)
#define VK(code) CHECK((code)==VK_SUCCESS)
struct Api {
#define API(name) PFN_vk##name name=vk##name
    API(CreateImage);API(GetImageMemoryRequirements);API(AllocateMemory);API(BindImageMemory);API(CreateImageView);
    API(DestroyImageView);API(DestroyImage);API(FreeMemory);API(CreateRenderPass);API(CreateFramebuffer);API(DestroyFramebuffer);
    API(CmdCopyImage);API(CmdPipelineBarrier);API(CmdBeginRenderPass);API(CmdEndRenderPass);
    API(CmdBindDescriptorSets);API(CmdBindPipeline);
#define GUARD(n) API(n);
    DVR_MV_GUARD_CALLS(GUARD)
#undef GUARD
    PFN_vkCmdBeginConditionalRenderingEXT CmdBeginConditionalRenderingEXT{};
    PFN_vkCmdEndConditionalRenderingEXT CmdEndConditionalRenderingEXT{};
#undef API
} api;

constexpr uint32_t w=64,h=16,pixels=w*h;
constexpr VkDeviceSize color=1024,depth=color+4*pixels,stencil=depth+4*pixels,bytes=stencil+pixels;
struct Fixture {
    VkDevice d{};
    VkQueue q{};
    VkCommandBuffer cb{};
    VkCommandPool pool{};
    VkCommandBuffer alternate{};
    GuardPipeline guard{};
    GuardBuffer checked{};
    VkDeviceMemory memory{};
    VkBuffer buf{},second{};
    std::byte* map{};
    VkPipelineLayout layout{};
    VkPipeline pipeline{};
    VkShaderModule vs{},fs{};
    VkFence fence{};
    Sidecar original[2]{};
    TargetCache cache{};
    VkPhysicalDeviceMemoryProperties memoryProps{};
    Targets targets{};
    bool compact{};
    ~Fixture() {
        if(alternate) vkFreeCommandBuffers(d,pool,1,&alternate);
        guard.release(api,d);checked.release(api,d);
        vkDestroyFence(d,fence,nullptr);
        vkDestroyPipeline(d,pipeline,nullptr);
        vkDestroyPipelineLayout(d,layout,nullptr);
        vkDestroyShaderModule(d,fs,nullptr);vkDestroyShaderModule(d,vs,nullptr);
        cache.release(api);
        vkDestroyRenderPass(d,targets.renderPass,nullptr);
        if(map) vkUnmapMemory(d,memory);
        vkDestroyBuffer(d,second,nullptr);
        vkDestroyBuffer(d,buf,nullptr);
        vkFreeMemory(d,memory,nullptr);
        for(auto& i:original) i.release(api);
    }
    bool module(const char* path,VkShaderModule& out) const {
        std::ifstream file(path,std::ios::binary|std::ios::ate);
        const auto n=std::streamoff(file.tellg());
        if(n<=0 || n%4 || n>1048576) return false;
        std::vector<uint32_t> words(size_t(n)/4);
        file.seekg(0);
        if(!file.read(reinterpret_cast<char*>(words.data()),n)) return false;
        VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,nullptr,0,size_t(n),words.data()};
        return vkCreateShaderModule(d,&info,nullptr,&out)==VK_SUCCESS;
    }
    int setup(const VkPhysicalDeviceMemoryProperties& props,const char* vertex,const char* fragment) {
        api.CmdBeginConditionalRenderingEXT=reinterpret_cast<PFN_vkCmdBeginConditionalRenderingEXT>(
            vkGetDeviceProcAddr(d,"vkCmdBeginConditionalRenderingEXT"));
        api.CmdEndConditionalRenderingEXT=reinterpret_cast<PFN_vkCmdEndConditionalRenderingEXT>(
            vkGetDeviceProcAddr(d,"vkCmdEndConditionalRenderingEXT"));
        CHECK(api.CmdBeginConditionalRenderingEXT && api.CmdEndConditionalRenderingEXT);
        CHECK(guard.create(api,d) && checked.create(api,d,props,guard));
        auto& t=targets;t.size={w,h};
        t.pass.count=2;t.pass.colors=1;t.pass.z=1;t.pass.simple=true;
        t.pass.depth={1,VK_IMAGE_LAYOUT_GENERAL};
        t.pass.refs[0]={0,VK_IMAGE_LAYOUT_GENERAL};
        for(unsigned j=0;j<2;++j) {
            const auto fmt=j?VK_FORMAT_D32_SFLOAT_S8_UINT:(compact?VK_FORMAT_R16G16_SFLOAT:VK_FORMAT_R32_SFLOAT);
            auto& a=t.pass.items[j];
            a.format=fmt;a.samples=VK_SAMPLE_COUNT_1_BIT;
            a.initialLayout=a.finalLayout=VK_IMAGE_LAYOUT_GENERAL;
            a.loadOp=a.stencilLoadOp=VK_ATTACHMENT_LOAD_OP_LOAD;
            a.storeOp=a.stencilStoreOp=VK_ATTACHMENT_STORE_OP_STORE;
            CHECK(original[j].create(api,d,props,t.size,fmt,j!=0,1<<24));
            t.originals[j]=original[j].image;
        }
        CHECK(t.pass.eligible());
        t.renderPass=create_pass(api,d,t.pass);CHECK(t.renderPass);
        memoryProps=props;
        CHECK(cache.attach(api,d,props,cb,t));
        VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bi.size=bytes;bi.usage=VK_BUFFER_USAGE_TRANSFER_DST_BIT|VK_BUFFER_USAGE_VERTEX_BUFFER_BIT|VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
        bi.usage|=VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        VK(vkCreateBuffer(d,&bi,nullptr,&buf));
        VK(vkCreateBuffer(d,&bi,nullptr,&second));
        VkMemoryRequirements req{};vkGetBufferMemoryRequirements(d,buf,&req);
        constexpr auto bits=VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        for(unsigned n=0;n<props.memoryTypeCount;++n) {
            if((req.memoryTypeBits&(1u<<n)) && (props.memoryTypes[n].propertyFlags&bits)==bits) {
                VkMemoryAllocateInfo alloc{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,nullptr,req.size,n};
                VK(vkAllocateMemory(d,&alloc,nullptr,&memory));break;
            }
        }
        CHECK(memory);
        VK(vkBindBufferMemory(d,buf,memory,0));
        VK(vkBindBufferMemory(d,second,memory,0));
        void* data{};VK(vkMapMemory(d,memory,0,bytes,0,&data));map=static_cast<std::byte*>(data);
        const float vertices[]={-.75f,-.5f,.25f,1, -.25f,-.5f,.25f,1, -.25f,.5f,.25f,1, -.75f,.5f,.25f,1};
        const uint16_t indices[]={0,1,2,0,2,3};
        std::memcpy(map,vertices,sizeof vertices);std::memcpy(map+64,indices,sizeof indices);
        VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        VK(vkCreateFence(d,&fi,nullptr,&fence));
        CHECK(module(vertex,vs) && module(fragment,fs));
        VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        VK(vkCreatePipelineLayout(d,&pl,nullptr,&layout));
        VkPipelineShaderStageCreateInfo stages[]{
            {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,nullptr,0,VK_SHADER_STAGE_VERTEX_BIT,vs,"main"},
            {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,nullptr,0,VK_SHADER_STAGE_FRAGMENT_BIT,fs,"main"}};
        VkVertexInputBindingDescription bindings[]={{0,16,VK_VERTEX_INPUT_RATE_VERTEX},{15,0,VK_VERTEX_INPUT_RATE_VERTEX}};
        VkVertexInputAttributeDescription attrs[]={{0,0,VK_FORMAT_R32G32B32A32_SFLOAT,0},
            {14,15,VK_FORMAT_R32G32B32A32_SFLOAT,0},{15,15,VK_FORMAT_R32G32B32A32_SFLOAT,16}};
        VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,nullptr,0,2,bindings,3,attrs};
        VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
        ia.topology=VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
        vp.viewportCount=vp.scissorCount=2;
        VkDynamicState dyn[]={VK_DYNAMIC_STATE_VIEWPORT,VK_DYNAMIC_STATE_SCISSOR};
        VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,nullptr,0,2,dyn};
        VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
        rs.lineWidth=1;
        VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
        ms.rasterizationSamples=VK_SAMPLE_COUNT_1_BIT;
        VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
        ds.depthTestEnable=ds.depthWriteEnable=ds.stencilTestEnable=VK_TRUE;ds.depthCompareOp=VK_COMPARE_OP_LESS;
        ds.front.compareOp=VK_COMPARE_OP_ALWAYS;ds.front.passOp=VK_STENCIL_OP_REPLACE;
        ds.front.writeMask=255;ds.front.reference=7;ds.back=ds.front;
        VkPipelineColorBlendAttachmentState red{};red.colorWriteMask=VK_COLOR_COMPONENT_R_BIT;
        VkPipelineColorBlendStateCreateInfo blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        blend.attachmentCount=1;blend.pAttachments=&red;
        VkGraphicsPipelineCreateInfo g{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
        g.stageCount=2;g.pStages=stages;g.pVertexInputState=&vi;g.pInputAssemblyState=&ia;
        g.pViewportState=&vp;g.pRasterizationState=&rs;g.pMultisampleState=&ms;g.pDepthStencilState=&ds;
        g.pColorBlendState=&blend;g.pDynamicState=&dynamic;g.layout=layout;g.renderPass=t.renderPass;
        VK(vkCreateGraphicsPipelines(d,{},1,&g,nullptr,&pipeline));
        VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,nullptr,pool,
                                      VK_COMMAND_BUFFER_LEVEL_SECONDARY,1};
        VK(vkAllocateCommandBuffers(d,&ai,&alternate));
        VkCommandBufferInheritanceConditionalRenderingInfoEXT inherit{
            VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_CONDITIONAL_RENDERING_INFO_EXT,nullptr,VK_TRUE};
        VkCommandBufferInheritanceInfo second{VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO,&inherit,
                                               t.renderPass,0,t.framebuffer};
        VkCommandBufferBeginInfo start{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,nullptr,
                                        VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT,&second};
        VK(vkBeginCommandBuffer(alternate,&start));
        bind(alternate,192);
        vkCmdDrawIndexed(alternate,6,1,0,0,0);
        VK(vkEndCommandBuffer(alternate));
        return 0;
    }

    void bind(VkCommandBuffer cmd,VkDeviceSize row) {
        vkCmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,pipeline);
        VkViewport views[]={{0,0,w/2,h,0,1},{w/2,0,w/2,h,0,1}};
        VkRect2D clips[]={targets.region(0),targets.region(1)};
        vkCmdSetViewport(cmd,0,2,views);vkCmdSetScissor(cmd,0,2,clips);
        VkDeviceSize offset=0;
        vkCmdBindVertexBuffers(cmd,0,1,&buf,&offset);
        vkCmdBindVertexBuffers(cmd,15,1,&buf,&row);
        vkCmdBindIndexBuffer(cmd,buf,64,VK_INDEX_TYPE_UINT16);
    }
    int run(int displacement,int guarded) {
        const float rows[]={1,0,0,displacement/16.f,0,1,0,0};
        std::memcpy(map+128,rows,sizeof rows);
        const float fallback[]={1,0,0,1.f,0,1,0,0};
        std::memcpy(map+192,fallback,sizeof fallback);
        VkDrawIndexedIndirectCommand indirect[]{ {6,1,0,0,0},{6,guarded==2?3u:2u,0,0,0} };
        std::memcpy(map+256,indirect,20);std::memcpy(map+288,indirect+1,20);
        VK(vkResetCommandBuffer(cb,0));
        const auto old=targets.framebuffer;
        cache.retire(cb);
        CHECK(cache.attach(api,d,memoryProps,cb,targets));
        CHECK(old==targets.framebuffer && cache.allocations==2);
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        VK(vkBeginCommandBuffer(cb,&begin));
        constexpr auto general=VK_IMAGE_LAYOUT_GENERAL,src=VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        VkImageMemoryBarrier bs[2]{};
        for(int j=0;j<2;++j) bs[j]=Targets::barrier(original[j].image,original[j].aspects,1,
            VK_IMAGE_LAYOUT_UNDEFINED,general,0,VK_ACCESS_TRANSFER_WRITE_BIT);
        vkCmdPipelineBarrier(cb,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,0,nullptr,0,nullptr,2,bs);
        VkClearColorValue rgb{};rgb.float32[0]=-1;rgb.float32[1]=.5f;
        VkClearDepthStencilValue z{.75f,2};
        vkCmdClearColorImage(cb,original[0].image,general,&rgb,1,&bs[0].subresourceRange);
        vkCmdClearDepthStencilImage(cb,original[1].image,general,&z,1,&bs[1].subresourceRange);
        IndirectInputs inputs;
        CHECK(!inputs.append(buf,307,256,2,32));
        CHECK(inputs.append(buf,276,256,1,20));
        // The invalid instance in the other source must veto both eyes.
        CHECK(inputs.append(second,308,288,1,0));
        CHECK(inputs.used==2);
        const unsigned slot=guarded?checked.record(api,cb,guard,inputs,1):0;
        targets.record(api,cb,[&](){
            if(guarded) checked.condition(api,cb,slot,true);
            bind(cb,128);
            if(guarded) {
                vkCmdDrawIndexedIndirect(cb,checked.buffer,IndirectInputs::base,1,20);
                api.CmdEndConditionalRenderingEXT(cb);
            } else vkCmdDrawIndexed(cb,6,1,0,0,0);
        });
        if(guarded) {
            checked.condition(api,cb,slot,false);
            targets.record(api,cb,[&]{vkCmdExecuteCommands(cb,1,&alternate);},
                           VK_SUBPASS_CONTENTS_SECONDARY_COMMAND_BUFFERS);
            api.CmdEndConditionalRenderingEXT(cb);
        }
        for(int j=0;j<2;++j) bs[j]=Targets::barrier(original[j].image,original[j].aspects,1,
            general,src,VK_ACCESS_MEMORY_WRITE_BIT,VK_ACCESS_TRANSFER_READ_BIT);
        vkCmdPipelineBarrier(cb,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,0,nullptr,0,nullptr,2,bs);
        auto read=[&](unsigned j,VkImageAspectFlags aspect,VkDeviceSize offset) {
            VkBufferImageCopy cp{offset,0,0,{aspect,0,0,1},{0,0,0},{w,h,1}};
            vkCmdCopyImageToBuffer(cb,original[j].image,src,buf,1,&cp);
        };
        read(0,VK_IMAGE_ASPECT_COLOR_BIT,color);read(1,VK_IMAGE_ASPECT_DEPTH_BIT,depth);read(1,VK_IMAGE_ASPECT_STENCIL_BIT,stencil);
        VkMemoryBarrier host{VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,VK_ACCESS_TRANSFER_WRITE_BIT,VK_ACCESS_HOST_READ_BIT};
        vkCmdPipelineBarrier(cb,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_HOST_BIT,0,1,&host,0,nullptr,0,nullptr);
        VK(vkEndCommandBuffer(cb));
        VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};submit.commandBufferCount=1;submit.pCommandBuffers=&cb;
        VK(vkQueueSubmit(q,1,&submit,fence));
        VK(vkWaitForFences(d,1,&fence,VK_TRUE,5000000000ull));
        VK(vkResetFences(d,1,&fence));
        if(guarded) CHECK(checked.verdicts[slot]==(guarded==2));
        if(guarded==2) displacement=16;
        for(int y=0;y<int(h);++y) for(int x=0;x<int(w);++x) {
            const int i=y*w+x,local=x<32?x:x-32-displacement;
            const bool hit=local>=4 && local<12 && y>=4 && y<12;
            if(compact) {
                const auto rg=glm::unpackHalf2x16(reinterpret_cast<const uint32_t*>(map+color)[i]);
                CHECK(rg.x==(hit?x+.5f:-1.f) && rg.y==.5f);
            } else CHECK(reinterpret_cast<const float*>(map+color)[i]==(hit?x+.5f:-1.f));
            CHECK(reinterpret_cast<const float*>(map+depth)[i]==(hit?.25f:.75f));
            CHECK(static_cast<int>(map[stencil+i])==(hit?7:2));
        }
        return 0;
    }
};
}

int check_mv_gpu(VkDevice d,VkQueue q,VkCommandBuffer cb,VkCommandPool pool,const VkPhysicalDeviceMemoryProperties& props,
                 const char* vertex,const char* fragment) {
    for(bool compact:{false,true}) for(bool narrow:{false,true}) {
        Fixture f{d,q,cb,pool};
        f.compact=compact;
        if(narrow) {
            f.targets.bounds[0]={{3,2},{12,11}};
            f.targets.bounds[1]={{33,3},{29,10}};
        }
        CHECK(f.setup(props,vertex,fragment)==0);
        for(int delta:{8,-2,0,4}) for(int guarded:{0,1,2}) CHECK(f.run(delta,guarded)==0);
        CHECK(f.cache.hits==24 && f.cache.frameHits==12 && !f.cache.evictions && !f.cache.failures && !f.cache.pressure);
        CHECK(f.targets.region(1).offset.x==(narrow?33:32));
        for(unsigned i=0;i<2;++i) CHECK(f.targets.sides[i]->extent.width==64);
    }
    std::puts("Multiview: 48 full and clipped R32/RG16 passes; both eyes, color masks, depth and stencil matched.");
    return 0;
}
