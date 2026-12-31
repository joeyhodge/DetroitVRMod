#include "layer/StockMultiviewCache.hpp"
#include "layer/StockMultiviewGuard.hpp"
#include "layer/StockGuidePool.hpp"
#include "common/NativeOutput.hpp"
#include "runtime/StockEyeResolve.hpp"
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

// Test-only control for the previous two-region-per-aspect copy, using the
// same images, memory types, timestamps, indirect guard and shaders.
VKAPI_ATTR void VKAPI_CALL split_copy(VkCommandBuffer cb,VkImage src,VkImageLayout from,
        VkImage dst,VkImageLayout to,uint32_t n,const VkImageCopy* p) {
    if(n!=2 || p[0].srcSubresource.aspectMask!=DepthStencil)
        return vkCmdCopyImage(cb,src,from,dst,to,n,p);
    VkImageCopy split[]{p[0],p[1],p[0],p[1]};
    for(unsigned i=0;i<4;++i)
        split[i].srcSubresource.aspectMask=split[i].dstSubresource.aspectMask=
            i<2 ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_STENCIL_BIT;
    vkCmdCopyImage(cb,src,from,dst,to,4,split);
}

struct Fixture {
    VkDevice d{};
    VkQueue q{};
    VkCommandBuffer cb{};
    VkCommandPool pool{};
    uint32_t w=64,h=16;
    const char* reference{};
    uint32_t timestampBits{};
    float timestampPeriod{};
    VkQueryPool timer{};
    double renderUs{};
    uint32_t pixels=w*h;
    // The resolve consumes packed color, depth and motion from offset zero.
    // Keep vertex/index/indirect data clear of its entire output range.
    VkDeviceSize color=reference ? 0ull : 1024ull, depth=color+4*pixels, stencil=depth+4*pixels;
    VkDeviceSize base=reference ? 12ull*pixels : 0ull, bytes=reference ? base+1024 : stencil+pixels;
    VkShaderModule regularVS{};
    VkRenderPass regularPass{};
    VkPipeline regular{};
    VkFramebuffer regularFrame{};
    VkImageView packedViews[2]{};
    detroitvr::gpu::Resolve resolve{};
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
    detroitvr::atlas::GuidePool guides{};
    detroitvr::reconstruction::Pin depthGuide,motionGuide;
    Targets targets{};
    bool compact{};
    ~Fixture() {
        depthGuide.reset();motionGuide.reset();
        for(auto& e:guides.entries) guides.free(api,d,e);
        if(alternate) vkFreeCommandBuffers(d,pool,1,&alternate);
        if(resolve.device) resolve.release();
        vkDestroyQueryPool(d,timer,nullptr);
        vkDestroyPipeline(d,regular,nullptr);
        vkDestroyShaderModule(d,regularVS,nullptr);
        vkDestroyFramebuffer(d,regularFrame,nullptr);
        for(auto view:packedViews) vkDestroyImageView(d,view,nullptr);
        vkDestroyRenderPass(d,regularPass,nullptr);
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
            const auto fmt=j?VK_FORMAT_D32_SFLOAT_S8_UINT:reference?VK_FORMAT_R8G8B8A8_UNORM:
                           compact?VK_FORMAT_R16G16_SFLOAT:VK_FORMAT_R32_SFLOAT;
            auto& a=t.pass.items[j];
            a.format=fmt;a.samples=VK_SAMPLE_COUNT_1_BIT;
            a.initialLayout=a.finalLayout=VK_IMAGE_LAYOUT_GENERAL;
            a.loadOp=a.stencilLoadOp=VK_ATTACHMENT_LOAD_OP_LOAD;
            a.storeOp=a.stencilStoreOp=VK_ATTACHMENT_STORE_OP_STORE;
            CHECK(original[j].create(api,d,props,t.size,fmt,j!=0,1<<27));
            t.originals[j]=original[j].image;
        }
        CHECK(t.pass.eligible());
        t.renderPass=create_pass(api,d,t.pass);CHECK(t.renderPass);
        memoryProps=props;
        if(reference && h==1800) {
            constexpr auto plane=detroitvr::reconstruction::ultra_plane;
            guides.props=props;
            CHECK(!guides.acquire(api,d,plane) && !guides.acquire(api,d,plane,{2880,2000}));
            depthGuide=guides.acquire(api,d,plane,t.size);
            motionGuide=guides.acquire(api,d,plane,t.size);
            CHECK(depthGuide && motionGuide && depthGuide!=motionGuide);
            // A third pair must not displace either in-flight pair or grow
            // the 128 MiB snapshot pool to fit six 1800p planes.
            std::array<detroitvr::reconstruction::Pin,3> pinned;
            for(auto& pin:pinned) {
                pin=guides.acquire(api,d,plane,t.size);
                CHECK(pin && pin!=depthGuide && pin!=motionGuide);
            }
            CHECK(!guides.acquire(api,d,plane,t.size));
            auto idle=pinned[0]->buffer;
            pinned[0].reset();
            auto recycled=guides.acquire(api,d,plane,t.size);
            CHECK(recycled && recycled->buffer==idle && !guides.acquire(api,d,plane));
        }
        CHECK(cache.attach(api,d,props,cb,t));
        VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bi.size=bytes;bi.usage=VK_BUFFER_USAGE_TRANSFER_DST_BIT|VK_BUFFER_USAGE_VERTEX_BUFFER_BIT|VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
        bi.usage|=VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        if(reference) bi.usage|=VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
        VK(vkCreateBuffer(d,&bi,nullptr,&buf));
        VK(vkCreateBuffer(d,&bi,nullptr,&second));
        VkMemoryRequirements req{};vkGetBufferMemoryRequirements(d,buf,&req);
        constexpr auto bits=VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        for(bool cached:{true,false}) for(unsigned n=0;!memory && n<props.memoryTypeCount;++n) {
            const auto flags=props.memoryTypes[n].propertyFlags;
            if((req.memoryTypeBits&(1u<<n)) && (flags&bits)==bits && (!cached || (flags&VK_MEMORY_PROPERTY_HOST_CACHED_BIT))) {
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
        std::memcpy(map+base,vertices,sizeof vertices);std::memcpy(map+base+64,indices,sizeof indices);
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
        if(reference) {
            // Compare with regular Native's two viewport draws on the original
            // packed attachments, using the non-multiview shader variant.
            CHECK(module(reference,regularVS));
            VkSubpassDescription sub{};
            sub.colorAttachmentCount=1;sub.pColorAttachments=t.pass.refs.data();sub.pDepthStencilAttachment=&t.pass.depth;
            VkRenderPassCreateInfo ci{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,nullptr,0,2,t.pass.items.data(),1,&sub};
            VK(vkCreateRenderPass(d,&ci,nullptr,&regularPass));
            for(unsigned j=0;j<2;++j) {
                VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
                view.image=original[j].image;view.viewType=VK_IMAGE_VIEW_TYPE_2D;
                view.format=original[j].format;
                view.subresourceRange={original[j].aspects,0,1,0,1};
                VK(vkCreateImageView(d,&view,nullptr,&packedViews[j]));
            }
            VkFramebufferCreateInfo fb{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,nullptr,0,regularPass,2,packedViews,w,h,1};
            VK(vkCreateFramebuffer(d,&fb,nullptr,&regularFrame));
            g.renderPass=regularPass;
            stages[0].module=regularVS;
            vp.viewportCount=vp.scissorCount=1;
            VK(vkCreateGraphicsPipelines(d,{},1,&g,nullptr,&regular));
            CHECK(resolve.prepare(d,vkGetDeviceProcAddr,props,4*pixels,true,6*pixels,true));
            CHECK(resolve.fidelity && resolve.fx_requested && resolve.previous);
            if(timestampBits && timestampBits<=64) {
                VkQueryPoolCreateInfo qi{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,nullptr,0,VK_QUERY_TYPE_TIMESTAMP,2};
                VK(vkCreateQueryPool(d,&qi,nullptr,&timer));
            }
        }
        VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,nullptr,pool,
                                      VK_COMMAND_BUFFER_LEVEL_SECONDARY,1};
        VK(vkAllocateCommandBuffers(d,&ai,&alternate));
        return recordAlternate();
    }
    int recordAlternate() {
        const auto& t=targets;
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

    int recover() {
        using namespace std::chrono_literals;
        // Feed the WMR budget dip to a small GPU fixture, never put the
        // user's machine under real VRAM pressure. Both recordings reference
        // the old framebuffer. Neither can survive its retirement.
        QualityGovernor governor;
        CacheBudget report;
        report.heap=0;
        auto now=QualityGovernor::Clock::time_point{};
        auto observe=[&](unsigned freeMiB) {
            report.headroom=freeMiB*CacheBudget::MiB;
            now+=1s;
            if(!governor.sample(report,cache.used,false,now)) return false;
            cache.resize(api,governor.limit);
            return true;
        };
        const auto pinned=cache.used;
        CHECK(pinned && observe(414) && governor.paused() && cache.used==pinned);
        CHECK(observe(3197) && !governor.votes && cache.used==pinned);
        VK(vkResetCommandBuffer(cb,0));
        VK(vkResetCommandBuffer(alternate,0));
        cache.retire(cb);
        cache.resize(api,0);
        CHECK(!cache.used && cache.evictions==2);
        for(int n=0;n<3;++n) CHECK(observe(3197) && governor.paused());
        CHECK(observe(3197) && governor.limit==QualityGovernor::small && governor.epoch==1);
        CHECK(!cache.attach(api,d,memoryProps,cb,targets,UINT32_MAX,false,true));
        CHECK(cache.allocations==2 && !cache.pressure && !cache.failures);
        CHECK(cache.attach(api,d,memoryProps,cb,targets) && cache.allocations==4);
        CHECK(recordAlternate()==0);
        CHECK(run(8,1)==0);
        CHECK(run(-2,2)==0);
        std::puts("Quality MV: guarded pair and fallback passed after VRAM recovery");
        return 0;
    }

    void bind(VkCommandBuffer cmd,VkDeviceSize row,int eye=-1) {
        vkCmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,eye<0 ? pipeline : regular);
        const float half=w*.5f;
        VkViewport views[]={{0,0,half,float(h),0,1},{half,0,half,float(h),0,1}};
        VkRect2D clips[]={targets.region(0),targets.region(1)};
        vkCmdSetViewport(cmd,0,eye<0 ? 2 : 1,views+(eye==1));
        vkCmdSetScissor(cmd,0,eye<0 ? 2 : 1,clips+(eye==1));
        VkDeviceSize offset=base;
        row+=base;
        vkCmdBindVertexBuffers(cmd,0,1,&buf,&offset);
        vkCmdBindVertexBuffers(cmd,15,1,&buf,&row);
        vkCmdBindIndexBuffer(cmd,buf,base+64,VK_INDEX_TYPE_UINT16);
    }
    int run(int displacement,int guarded,bool packed=false) {
        const float rows[]={1,0,0,displacement/16.f,0,1,0,0};
        const float identity[]={1,0,0,0,0,1,0,0};
        std::memcpy(map+base+128,rows,sizeof rows);
        std::memcpy(map+base+160,identity,sizeof identity);
        const float fallback[]={1,0,0,1.f,0,1,0,0};
        std::memcpy(map+base+192,fallback,sizeof fallback);
        VkDrawIndexedIndirectCommand indirect[]{ {6,1,0,0,0},{6,guarded==2?3u:2u,0,0,0} };
        std::memcpy(map+base+256,indirect,20);std::memcpy(map+base+288,indirect+1,20);
        VK(vkResetCommandBuffer(cb,0));
        const auto old=targets.framebuffer;
        const auto allocated=cache.allocations;
        cache.retire(cb);
        CHECK(cache.attach(api,d,memoryProps,cb,targets,UINT32_MAX,false,true));
        CHECK(old==targets.framebuffer && cache.allocations==allocated);
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        VK(vkBeginCommandBuffer(cb,&begin));
        if(timer) {
            vkCmdResetQueryPool(cb,timer,0,2);
            vkCmdWriteTimestamp(cb,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,timer,0);
        }
        constexpr auto general=VK_IMAGE_LAYOUT_GENERAL,src=VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        VkImageMemoryBarrier bs[2]{};
        for(int j=0;j<2;++j) bs[j]=Targets::barrier(original[j].image,original[j].aspects,1,
            VK_IMAGE_LAYOUT_UNDEFINED,general,0,VK_ACCESS_TRANSFER_WRITE_BIT);
        vkCmdPipelineBarrier(cb,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,0,nullptr,0,nullptr,2,bs);
        VkClearColorValue rgb{};rgb.float32[0]=-1;rgb.float32[1]=.5f;
        if(reference) {rgb.float32[0]=0;rgb.float32[3]=1;}
        VkClearDepthStencilValue z{.75f,2};
        vkCmdClearColorImage(cb,original[0].image,general,&rgb,1,&bs[0].subresourceRange);
        vkCmdClearDepthStencilImage(cb,original[1].image,general,&z,1,&bs[1].subresourceRange);
        IndirectInputs inputs;
        CHECK(!inputs.append(buf,base+307,base+256,2,32));
        CHECK(inputs.append(buf,base+276,base+256,1,20));
        // The invalid instance in the other source must veto both eyes.
        CHECK(inputs.append(second,base+308,base+288,1,0));
        CHECK(inputs.used==2);
        const unsigned slot=guarded?checked.record(api,cb,guard,inputs,1):0;
        if(packed) {
            VkMemoryBarrier order{VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,VK_ACCESS_TRANSFER_WRITE_BIT,
                VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT};
            vkCmdPipelineBarrier(cb,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT,
                                 0,1,&order,0,nullptr,0,nullptr);
            VkRenderPassBeginInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,nullptr,regularPass,regularFrame,{{0,0},{w,h}}};
            vkCmdBeginRenderPass(cb,&rp,VK_SUBPASS_CONTENTS_INLINE);
            bind(cb,160,0);vkCmdDrawIndexed(cb,6,1,0,0,0);
            bind(cb,128,1);vkCmdDrawIndexed(cb,6,1,0,0,0);
            vkCmdEndRenderPass(cb);
        } else targets.record(api,cb,[&](){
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
        if(timer) vkCmdWriteTimestamp(cb,VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,timer,1);
        for(int j=0;j<2;++j) bs[j]=Targets::barrier(original[j].image,original[j].aspects,1,
            general,src,VK_ACCESS_MEMORY_WRITE_BIT,VK_ACCESS_TRANSFER_READ_BIT);
        vkCmdPipelineBarrier(cb,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,0,nullptr,0,nullptr,2,bs);
        auto read=[&](unsigned j,VkImageAspectFlags aspect,VkDeviceSize offset) {
            VkBufferImageCopy cp{offset,0,0,{aspect,0,0,1},{0,0,0},{w,h,1}};
            vkCmdCopyImageToBuffer(cb,original[j].image,src,buf,1,&cp);
        };
        read(0,VK_IMAGE_ASPECT_COLOR_BIT,color);
        if(depthGuide) {
            VkBufferImageCopy cp{0,0,0,{VK_IMAGE_ASPECT_DEPTH_BIT,0,0,1},{0,0,0},{w,h,1}};
            vkCmdCopyImageToBuffer(cb,original[1].image,src,depthGuide->buffer,1,&cp);
            vkCmdFillBuffer(cb,motionGuide->buffer,0,motionGuide->bytes,0);
            VkMemoryBarrier order{VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,VK_ACCESS_TRANSFER_WRITE_BIT,
                                  VK_ACCESS_TRANSFER_READ_BIT};
            vkCmdPipelineBarrier(cb,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,
                                 0,1,&order,0,nullptr,0,nullptr);
            VkBufferCopy copy{0,depth,depthGuide->bytes};
            vkCmdCopyBuffer(cb,depthGuide->buffer,buf,1,&copy);
        } else read(1,VK_IMAGE_ASPECT_DEPTH_BIT,depth);
        read(1,VK_IMAGE_ASPECT_STENCIL_BIT,stencil);
        VkMemoryBarrier host{VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,VK_ACCESS_TRANSFER_WRITE_BIT,VK_ACCESS_HOST_READ_BIT};
        vkCmdPipelineBarrier(cb,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_HOST_BIT,0,1,&host,0,nullptr,0,nullptr);
        CHECK(submit()==0);
        if(timer) {
            uint64_t ts[2]{};
            VK(vkGetQueryPoolResults(d,timer,0,2,sizeof(ts),ts,sizeof(uint64_t),VK_QUERY_RESULT_64_BIT));
            renderUs=double((ts[1]-ts[0]) & (UINT64_MAX>>(64-timestampBits)))*timestampPeriod/1000.;
        }
        if(guarded) CHECK(checked.verdicts[slot]==(guarded==2));
        if(guarded==2) displacement=16;
        for(int y=0;y<int(h);++y) for(int x=0;x<int(w);++x) {
            const int half=int(w)/2,i=y*w+x,local=x<half?x:x-half-displacement*half/32;
            const bool hit=local>=half/8 && local<3*half/8 && y>=int(h)/4 && y<3*int(h)/4;
            if(reference) {
                const auto rgba=reinterpret_cast<const uint32_t*>(map)[i];
                CHECK((rgba&255u)==(hit?255u:0u) && (rgba>>24)==255u);
            } else if(compact) {
                const auto rg=glm::unpackHalf2x16(reinterpret_cast<const uint32_t*>(map+color)[i]);
                CHECK(rg.x==(hit?x+.5f:-1.f) && rg.y==.5f);
            } else CHECK(reinterpret_cast<const float*>(map+color)[i]==(hit?x+.5f:-1.f));
            CHECK(reinterpret_cast<const float*>(map+depth)[i]==(hit?.25f:.75f));
            CHECK(static_cast<int>(map[stencil+i])==(hit?7:2));
        }
        return 0;
    }
    int compare(bool includeSplit) {
        using namespace detroitvr;
        reconstruction::Camera camera;
        camera.y_sign=-1;
        for(unsigned e=0;e<2;++e) for(unsigned k:{0,5,10,15})
            camera.world_to_clip[e][k]=camera.clip_to_world[e][k]=1;
        std::vector<uint32_t> expected(2*pixels);
        double median[3]{};
        for(unsigned route=0;route<(includeSplit ? 3u : 2u);++route) {
            api.CmdCopyImage=route==2 ? split_copy : vkCmdCopyImage;
            resolve.history={};
            gpu::Shot shot{1,1,1,1,1,1,1,1,1,10'000'000};
            std::array<double,3> times{};
            for(unsigned n=0;n<=times.size();++n) {
                CHECK(run(8,route!=0,route==0)==0);
                if(n) times[n-1]=renderUs;
                auto job=gpu::Shape::make({w,h},{{},{w,h}},true,w,true);
                CHECK(job.extend(h,6*pixels,true));
                job.guidance=2;
                job.native_light=1;
                job.reuse=resolve.history.begin(shot,job,&camera,&job);
                CHECK(bool(job.reuse)==(n!=0));
                VK(vkResetCommandBuffer(cb,0));
                VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
                VK(vkBeginCommandBuffer(cb,&begin));
                // Use the actual packed color and D32 results, with stationary
                // motion in place of the stencil plane we just verified.
                const auto order=[&](VkPipelineStageFlags dst,VkAccessFlags access) {
                    VkMemoryBarrier b{VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,VK_ACCESS_TRANSFER_WRITE_BIT,access};
                    vkCmdPipelineBarrier(cb,VK_PIPELINE_STAGE_TRANSFER_BIT,dst,0,1,&b,0,nullptr,0,nullptr);
                };
                order(VK_PIPELINE_STAGE_TRANSFER_BIT,VK_ACCESS_TRANSFER_WRITE_BIT);
                if(motionGuide) {
                    VkBufferCopy motion{0,stencil,motionGuide->bytes};
                    vkCmdCopyBuffer(cb,motionGuide->buffer,buf,1,&motion);
                } else vkCmdFillBuffer(cb,buf,stencil,4*pixels,0);
                order(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_ACCESS_SHADER_READ_BIT);
                resolve.record(cb,{buf,{}},{},true,job,true);
                CHECK(resolve.fx_dispatched==(n!=0));
                VkBufferCopy copy{0,0,base};
                vkCmdCopyBuffer(cb,resolve.result,buf,1,&copy);
                order(VK_PIPELINE_STAGE_HOST_BIT,VK_ACCESS_HOST_READ_BIT);
                CHECK(submit()==0);
                resolve.history.delivered(shot.schedule,shot.first,true);
                ++shot.schedule;++shot.first;++shot.last;shot.display+=16'000'000;
                if(n==times.size()) for(unsigned eye=0;eye<2;++eye) {
                    const auto data=reinterpret_cast<const uint32_t*>(map)+eye*job.spacing();
                    const auto middle=data+(h/2)*w;
                    CHECK((middle[w/4]&255u)==(eye?0u:255u) && (middle[w/2]&255u)==(eye?255u:0u));
                    if(!route) std::copy_n(data,pixels,expected.data()+eye*pixels);
                    else CHECK(std::equal(data,data+pixels,expected.data()+eye*pixels));
                }
            }
            std::sort(times.begin(),times.end());
            median[route]=times[1];
        }
        api.CmdCopyImage=vkCmdCopyImage;
        std::printf("Quality MV: %ux%u packed + FidelityFX, %u eye pixels matched",w,h,pixels*2);
        if(timer) {
            std::printf("; GPU us (packed/MV): %.1f/%.1f",median[0],median[1]);
            if(includeSplit) std::printf("; previous split %.1f",median[2]);
        }
        std::puts("");
        return 0;
    }
    int submit() {
        VK(vkEndCommandBuffer(cb));
        VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};submit.commandBufferCount=1;submit.pCommandBuffers=&cb;
        VK(vkQueueSubmit(q,1,&submit,fence));
        VK(vkWaitForFences(d,1,&fence,VK_TRUE,5000000000ull));
        VK(vkResetFences(d,1,&fence));
        return 0;
    }
};
}

int check_mv_gpu(VkDevice d,VkQueue q,VkCommandBuffer cb,VkCommandPool pool,const VkPhysicalDeviceMemoryProperties& props,
                 const char* vertex,const char* fragment,const char* reference,uint32_t timestampBits,float period) {
    if(reference) {
        // Full size sweeps are manual: don't reserve headset-scale GPU
        // buffers in a normal test or on a low-memory CI worker.
        wchar_t opt[2]{};
        const bool large=GetEnvironmentVariableW(L"DETROITVR_TEST_MV_LARGE",opt,2)==1 && opt[0]==L'1';
        for(unsigned height:{144,1080,1296,1440,1512,1620,1728,1800}) {
            if(!large && height>144) break;
            const auto extent=height<=1080 ? VkExtent2D{height*16/9,height} : detroitvr::output::size(height);
            Fixture f{d,q,cb,pool,extent.width,extent.height,reference,timestampBits,period};
            CHECK(f.setup(props,vertex,fragment)==0);
            CHECK(f.compare(large)==0);
            CHECK(f.run(8,2)==0); // both eyes take the original draws on guard failure
            if(height==144) CHECK(f.recover()==0);
        }
        return 0;
    }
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
