#include <windows.h>
#include "common/StockAtlasFrame.hpp"
#include "layer/StockAtlasVertex.hpp"
#include <cstdio>
#include <cstring>
#include <fstream>
#include <vector>

using namespace detroitvr;
using namespace detroitvr::atlas;

namespace {
#define CHECK(x) do { if(!(x)) { std::fprintf(stderr,"marker line %d: %s\n",__LINE__,#x); return 1; } } while(false)
#define VK(x) CHECK((x)==VK_SUCCESS)
constexpr unsigned w=1808,h=1017;
constexpr auto format=VK_FORMAT_R32G32_SFLOAT;
constexpr VkRect2D area{{0,0},{w,h}};
constexpr VkViewport viewport{0,0,w,h,0,1};
enum class Layout { Textured, Solid, Batch };
constexpr int batchIndex=11;
struct Vertex {float x,y,z,w,attrs[8];};
struct Pixel {float x,y;};
constexpr VkDeviceSize vertexOffset=1536,rowsOffset=2048,readOffset=4096;
constexpr VkDeviceSize bytes=readOffset+w*h*sizeof(Pixel);

std::vector<uint32_t> load(const char* file) {
    std::ifstream s(file,std::ios::binary|std::ios::ate);
    const auto n=std::streamoff(s.tellg());
    if(n<=0 || n%4 || n>1024*1024) return {};
    std::vector<uint32_t> code(size_t(n)/4);
    s.seekg(0);
    if(!s.read(reinterpret_cast<char*>(code.data()),n)) return {};
    return code;
}

// One small readback harness shared by the separate and packed draw paths.
// No capture, compositor, transfer hook or exported game asset is needed.
struct MarkerPass {
    VkDevice d;
    VkImage target{};
    VkBuffer buffer{};
    VkDeviceMemory local{},host{};
    VkImageView view{};
    VkRenderPass pass{};
    VkFramebuffer fb{};
    VkDescriptorSetLayout layout{};
    VkDescriptorPool pool{};
    VkDescriptorSet set{};
    VkPipelineLayout pl{};
    VkShaderModule shader[3]{};
    VkPipeline pipeline[2]{};
    VkFence done{};
    std::byte* map{};
    Layout mode{Layout::Textured};
    ~MarkerPass() {
        vkDestroyFence(d,done,nullptr);
        for(auto p:pipeline) vkDestroyPipeline(d,p,nullptr);
        for(auto m:shader) vkDestroyShaderModule(d,m,nullptr);
        vkDestroyPipelineLayout(d,pl,nullptr);
        vkDestroyDescriptorPool(d,pool,nullptr);
        vkDestroyDescriptorSetLayout(d,layout,nullptr);
        vkDestroyFramebuffer(d,fb,nullptr);
        vkDestroyRenderPass(d,pass,nullptr);
        vkDestroyImageView(d,view,nullptr);
        vkDestroyImage(d,target,nullptr);
        vkDestroyBuffer(d,buffer,nullptr);
        if(map) vkUnmapMemory(d,host);
        vkFreeMemory(d,host,nullptr);
        vkFreeMemory(d,local,nullptr);
    }

    int init(const VkPhysicalDeviceMemoryProperties& props,const char* vert,const char* frag) {
        const auto allocate=[&](VkMemoryRequirements req,VkMemoryPropertyFlags flags,VkDeviceMemory& memory) {
            for(unsigned i=0;i<props.memoryTypeCount;++i) {
                if(!(req.memoryTypeBits&(1u<<i)) || (props.memoryTypes[i].propertyFlags&flags)!=flags) continue;
                VkMemoryAllocateInfo alloc{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,nullptr,req.size,i};
                return vkAllocateMemory(d,&alloc,nullptr,&memory)==VK_SUCCESS;
            }
            return false;
        };
        VkImageCreateInfo image{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        image.imageType=VK_IMAGE_TYPE_2D;image.format=format;image.extent={w,h,1};
        image.mipLevels=image.arrayLayers=1;image.samples=VK_SAMPLE_COUNT_1_BIT;
        image.usage=VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        VK(vkCreateImage(d,&image,nullptr,&target));
        VkMemoryRequirements req{};
        vkGetImageMemoryRequirements(d,target,&req);
        CHECK(allocate(req,0,local));
        VK(vkBindImageMemory(d,target,local,0));
        VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vi.image=target;vi.viewType=VK_IMAGE_VIEW_TYPE_2D;vi.format=format;
        vi.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
        VK(vkCreateImageView(d,&vi,nullptr,&view));
        VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bi.size=bytes;bi.usage=VK_BUFFER_USAGE_VERTEX_BUFFER_BIT|VK_BUFFER_USAGE_INDEX_BUFFER_BIT|
            VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT|VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        VK(vkCreateBuffer(d,&bi,nullptr,&buffer));
        vkGetBufferMemoryRequirements(d,buffer,&req);
        CHECK(allocate(req,VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,host));
        VK(vkBindBufferMemory(d,buffer,host,0));
        void* ptr{};
        VK(vkMapMemory(d,host,0,bytes,0,&ptr));
        map=static_cast<std::byte*>(ptr);
        // The source program negates its second row before exporting cpos.
        const float ubo[24]={0,0,0,0,1,1,1,1,1,0,0,0,0,-1,0,0,0,0,1,0,0,0,0,1};
        const auto uboSize=mode==Layout::Textured ? sizeof ubo : mode==Layout::Batch ? 96*16u : 64u;
        static_assert(96*16<=vertexOffset);
        if(mode==Layout::Textured) std::memcpy(map,ubo,sizeof ubo);
        else {
            std::memset(map,0,uboSize);
            const unsigned offset=mode==Layout::Batch ? batchIndex*64u : 0;
            std::memcpy(map+offset,ubo+8,64);
        }

        VkAttachmentDescription attachment{};
        attachment.format=format;attachment.samples=VK_SAMPLE_COUNT_1_BIT;
        attachment.loadOp=VK_ATTACHMENT_LOAD_OP_CLEAR;attachment.storeOp=VK_ATTACHMENT_STORE_OP_STORE;
        attachment.finalLayout=VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        VkAttachmentReference ref{0,VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
        VkSubpassDescription sub{};
        sub.colorAttachmentCount=1;sub.pColorAttachments=&ref;
        VkSubpassDependency dep{0,VK_SUBPASS_EXTERNAL,VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT,VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,VK_ACCESS_TRANSFER_READ_BIT};
        VkRenderPassCreateInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,nullptr,0,1,&attachment,1,&sub,1,&dep};
        VK(vkCreateRenderPass(d,&rp,nullptr,&pass));
        VkFramebufferCreateInfo frame{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,nullptr,0,pass,1,&view,w,h,1};
        VK(vkCreateFramebuffer(d,&frame,nullptr,&fb));
        VkDescriptorSetLayoutBinding binding{0,VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,1,VK_SHADER_STAGE_VERTEX_BIT};
        VkDescriptorSetLayoutCreateInfo ds{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,nullptr,0,1,&binding};
        VK(vkCreateDescriptorSetLayout(d,&ds,nullptr,&layout));
        VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,1};
        VkDescriptorPoolCreateInfo ps{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,nullptr,0,1,1,&size};
        VK(vkCreateDescriptorPool(d,&ps,nullptr,&pool));
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,nullptr,pool,1,&layout};
        VK(vkAllocateDescriptorSets(d,&ai,&set));
        VkDescriptorBufferInfo info{buffer,0,uboSize};
        VkWriteDescriptorSet update{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,set,0,0,1,VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,nullptr,&info};
        vkUpdateDescriptorSets(d,1,&update,0,nullptr);
        VkPipelineLayoutCreateInfo pc{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,nullptr,0,1,&layout};
        VK(vkCreatePipelineLayout(d,&pc,nullptr,&pl));
        VkFenceCreateInfo fence{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        VK(vkCreateFence(d,&fence,nullptr,&done));

        const auto vs=load(vert),fs=load(frag);
        const auto modified=vertex_variant(vs);
        CHECK(modified && modified->light==LightProgram::Marker && !fs.empty());
        unsigned n{};
        for(const auto* words:{&vs,&modified->code,&fs}) {
            VkShaderModuleCreateInfo sm{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,nullptr,0,words->size()*4,words->data()};
            VK(vkCreateShaderModule(d,&sm,nullptr,&shader[n++]));
        }
        VkVertexInputBindingDescription bv[]={{0,sizeof(Vertex),VK_VERTEX_INPUT_RATE_VERTEX},{15,0,VK_VERTEX_INPUT_RATE_VERTEX}};
        VkVertexInputAttributeDescription attrs[]={{0,0,VK_FORMAT_R32G32B32A32_SFLOAT,0},{1,0,VK_FORMAT_R32G32B32A32_SFLOAT,16},
            {2,0,VK_FORMAT_R32G32_SFLOAT,32},{14,15,VK_FORMAT_R32G32B32A32_SFLOAT,0},{15,15,VK_FORMAT_R32G32B32A32_SFLOAT,16}};
        const auto inputs=mode==Layout::Solid ? 1u : 3u;
        if(mode==Layout::Solid) {attrs[1]=attrs[3];attrs[2]=attrs[4];}
        if(mode==Layout::Batch) attrs[2].format=VK_FORMAT_R32G32B32A32_SFLOAT;
        VkPipelineInputAssemblyStateCreateInfo assembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
        assembly.topology=mode==Layout::Textured ? VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP :
                                                  VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
        vp.viewportCount=vp.scissorCount=1;
        VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
        rs.lineWidth=1;
        VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
        ms.rasterizationSamples=VK_SAMPLE_COUNT_1_BIT;
        VkPipelineColorBlendAttachmentState color{};
        color.colorWriteMask=VK_COLOR_COMPONENT_R_BIT|VK_COLOR_COMPONENT_G_BIT;
        VkPipelineColorBlendStateCreateInfo blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        blend.attachmentCount=1;blend.pAttachments=&color;
        VkDynamicState states[]{VK_DYNAMIC_STATE_VIEWPORT,VK_DYNAMIC_STATE_SCISSOR};
        VkPipelineDynamicStateCreateInfo dyn{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,nullptr,0,2,states};
        for(unsigned packed:{0u,1u}) {
            VkPipelineShaderStageCreateInfo stages[]{
                {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,nullptr,0,VK_SHADER_STAGE_VERTEX_BIT,shader[packed],"main"},
                {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,nullptr,0,VK_SHADER_STAGE_FRAGMENT_BIT,shader[2],"main"}};
            VkPipelineVertexInputStateCreateInfo input{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
                nullptr,0,1+packed,bv,inputs+2*packed,attrs};
            VkGraphicsPipelineCreateInfo g{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
            g.stageCount=2;g.pStages=stages;g.pVertexInputState=&input;g.pInputAssemblyState=&assembly;
            g.pViewportState=&vp;g.pRasterizationState=&rs;g.pMultisampleState=&ms;g.pColorBlendState=&blend;
            g.pDynamicState=&dyn;g.layout=pl;g.renderPass=pass;
            VK(vkCreateGraphicsPipelines(d,VK_NULL_HANDLE,1,&g,nullptr,&pipeline[packed]));
        }
        return 0;
    }

    int draw(VkQueue q,VkCommandBuffer cb,const Tile* tiles,const ClipRows& right,float z,bool packed,
             bool fullscreen=false,bool batch=false) {
        Vertex quad[4]{};
        for(unsigned i=0;i<4;++i) {
            const auto x=475.f+(i&1 ? 10.f:-10.f),y=474.f+(i&2 ? 4.f:-4.f);
            if(fullscreen) quad[i]={i&1 ? 1.f:-1.f,i&2 ? 1.f:-1.f,z,1};
            else quad[i]={4*x/w-1,2*y/h-1,z,1};
            if(mode==Layout::Batch) quad[i].attrs[6]=batchIndex/255.f;
        }
        std::memcpy(map+vertexOffset,quad,sizeof quad);
        constexpr VkDeviceSize indexOffset=vertexOffset+sizeof(quad);
        // Match the solid prompt's six-index quad. Exercise non-zero
        // firstIndex and vertexOffset in both the packed and plain passes.
        batch=batch || mode!=Layout::Textured;
        constexpr uint16_t strip[]{0,1,2,3,4};
        constexpr uint16_t indices[]{0,1,2,3,3,2,4};
        static_assert(indexOffset+sizeof(indices)<=rowsOffset);
        if(batch && mode==Layout::Textured) std::memcpy(map+indexOffset,strip,sizeof(strip));
        else if(batch) std::memcpy(map+indexOffset,indices,sizeof(indices));
        const ClipRows rows[]={{{1,-1,0,0},{0,1,0,0}},right};
        std::memcpy(map+rowsOffset,rows,sizeof rows);
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        VK(vkBeginCommandBuffer(cb,&begin));
        VkClearValue clear{};
        clear.color.float32[0]=-100;
        VkRenderPassBeginInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,nullptr,pass,fb,area,1,&clear};
        vkCmdBeginRenderPass(cb,&rp,VK_SUBPASS_CONTENTS_INLINE);
        vkCmdBindPipeline(cb,VK_PIPELINE_BIND_POINT_GRAPHICS,pipeline[packed]);
        vkCmdBindDescriptorSets(cb,VK_PIPELINE_BIND_POINT_GRAPHICS,pl,0,1,&set,0,nullptr);
        vkCmdBindVertexBuffers(cb,0,1,&buffer,&vertexOffset);
        if(batch) vkCmdBindIndexBuffer(cb,buffer,indexOffset,VK_INDEX_TYPE_UINT16);
        for(unsigned side=0;side<((packed || fullscreen) ? 2u : 1u);++side) {
            const VkDeviceSize at=rowsOffset+side*sizeof(ClipRows);
            if(packed) vkCmdBindVertexBuffers(cb,15,1,&buffer,&at);
            vkCmdSetViewport(cb,0,1,&tiles[side].viewport);
            vkCmdSetScissor(cb,0,1,&tiles[side].scissor);
            if(batch) vkCmdDrawIndexed(cb,mode==Layout::Textured ? 4u : 6u,1,1,-1,0);
            else vkCmdDraw(cb,4,1,0,0);
        }
        vkCmdEndRenderPass(cb);
        VkBufferImageCopy copy{readOffset,0,0,{VK_IMAGE_ASPECT_COLOR_BIT,0,0,1},{},{w,h,1}};
        vkCmdCopyImageToBuffer(cb,target,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,buffer,1,&copy);
        VkMemoryBarrier hostRead{VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,VK_ACCESS_TRANSFER_WRITE_BIT,VK_ACCESS_HOST_READ_BIT};
        vkCmdPipelineBarrier(cb,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_HOST_BIT,0,1,&hostRead,0,nullptr,0,nullptr);
        VK(vkEndCommandBuffer(cb));
        VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        submit.commandBufferCount=1;submit.pCommandBuffers=&cb;
        VK(vkQueueSubmit(q,1,&submit,done));
        VK(vkWaitForFences(d,1,&done,VK_TRUE,UINT64_MAX));
        VK(vkResetFences(d,1,&done));
        return 0;
    }

    // Compare the raster footprint AND the unzoomed depth fetch position.
    int measure(bool packed,unsigned eye,float x,float y,float width,float height,float lookupX,float lookupY) const {
        const auto* pixels=reinterpret_cast<const Pixel*>(map+readOffset);
        unsigned xmin=w,ymin=h,xmax{},ymax{},count{};
        double sumX{},sumY{};
        const unsigned begin=packed ? eye*w/2:0,end=packed ? begin+w/2:w;
        for(unsigned j=0;j<h;++j) for(unsigned i=begin;i<end;++i) {
            auto p=pixels[j*w+i];
            if(p.x==-100) continue;
            CHECK(std::isfinite(p.x) && std::isfinite(p.y));
            xmin=std::min(xmin,i);xmax=std::max(xmax,i);
            ymin=std::min(ymin,j);ymax=std::max(ymax,j);
            sumX+=(p.x+1)*w*.5;sumY+=(p.y+1)*h*.5;++count;
        }
        CHECK(count && count==(xmax-xmin+1)*(ymax-ymin+1));
        CHECK(std::abs((xmax-xmin+1)-width)<1.01f && std::abs((ymax-ymin+1)-height)<1.01f);
        CHECK(std::abs((xmin+xmax+1)*.5f-begin-x)<.55f && std::abs((ymin+ymax+1)*.5f-y)<.55f);
        CHECK(std::abs(sumX/count-begin-lookupX)<.56 && std::abs(sumY/count-lookupY)<.56);
        return 0;
    }
};
} // namespace

int check_marker_gpu(VkDevice d,VkQueue q,VkCommandBuffer cb,const VkPhysicalDeviceMemoryProperties& props,
                     const char* vert,const char* frag,const char* option) {
    MarkerPass test{d};
    if(!std::strcmp(option,"--solid")) test.mode=Layout::Solid;
    else if(!std::strcmp(option,"--batch")) test.mode=Layout::Batch;
    else CHECK(!*option);
    CHECK(!test.init(props,vert,frag));
    // Zen Garden: raw 20x8 label in a 904x1017 tile. Use independent
    // frustum geometry to predict the location, not the patched shader rows.
    Frame f;
    f.pair=1;
    stereo::PrivateCameraFamily rig{};
    float left[2],bottom[2];
    for(unsigned i=0;i<2;++i) {
        auto& e=rig.eyes[i];
        const auto dx=i ? -.034f:.034f;
        e.view_delta={1,0,0,0,0,1,0,0,0,0,1,0,dx,0,0,1};
        e.inverse_view_delta=e.view_delta;e.inverse_view_delta[12]=-dx;
        left[i]=std::tan(i ? -.78205f:-.858143f);
        bottom[i]=std::tan(i ? -.808761f:-.81283f);
        const float r=std::tan(i ? .861411f:.78226f),t=std::tan(i ? .815369f:.811794f);
        const float sx=r-left[i],sy=t-bottom[i];
        e.projection={2/sx,0,0,0,0,2/sy,0,0,(r+left[i])/sx,(t+bottom[i])/sy,0,-1,0,0,.03f,0};
        f.lenses[i]={f.pair,i,(dx/2-left[i])/sx,t/sy,sx,sy};
    }
    auto& a=f.lenses[0];
    for(auto& lens:f.lenses) {
        lens.common_x=std::min(a.span_x,f.lenses[1].span_x);
        lens.common_y=std::min(a.span_y,f.lenses[1].span_y);
        lens.tuning.shared_markers=1; // Must not override Native projection.
    }
    const auto transform=other_eye(rig,0);
    CHECK(transform);
    for(int step:{0,2,3,5}) {
        const float zoom=1+.2f*step;
        for(auto& lens:f.lenses) lens.tuning.marker_zoom=int8_t(step);
        for(bool plane:{false,true}) for(float distance:{.8f,2.f,8.f,100.f}) {
            for(auto& lens:f.lenses) lens.tuning.native_plane=int8_t(plane);
            const auto rows=marker_rows(rig,*transform);
            auto tiles=split_viewport(viewport,area,area.extent);
            CHECK(rows && tiles);
            auto right=*rows;
            adjust_marker_tiles(f,*tiles,right);
            CHECK(!test.draw(q,cb,tiles->data(),right,.03f/distance,true));
            for(unsigned eye:{0u,1u}) {
                auto& lens=f.lenses[eye];
                const float x=(left[0]+475.f*a.span_x/904-left[eye]-eye*.068f/distance)*904/lens.span_x;
                const float y=(bottom[0]+474.f*a.span_y/h-bottom[eye])*h/lens.span_y;
                const float dw=(475.f-904*a.center_x)*a.span_x/lens.span_x;
                const float dh=(474.f-h*(1-a.center_y))*a.span_y/lens.span_y;
                const float rasterX=plane ? lens.center_x*904+zoom*dw : x+(zoom-1)*dw;
                const float rasterY=plane ? (1-lens.center_y)*h+zoom*dh : y+(zoom-1)*dh;
                CHECK(!test.measure(true,eye,rasterX,rasterY,
                    20*zoom*a.span_x/lens.span_x,8*zoom*a.span_y/lens.span_y,x,y));
            }
        }
        for(auto& lens:f.lenses) {
            // Identical inputs in two separately recorded command buffers.
            auto plan=stock_hud_draw(lens,StockHudKind::Marker,area,viewport,area);
            CHECK(plan);
            Tile tile{plan->adjusted,area};
            CHECK(!test.draw(q,cb,&tile,{},.015f,false));
            const float sx=zoom*lens.common_x/lens.span_x,sy=zoom*lens.common_y/lens.span_y;
            CHECK(!test.measure(false,lens.eye,w*lens.center_x+(950.f-.5f*w)*sx,
                h*(1-lens.center_y)+(474.f-.5f*h)*sy,40*sx,8*sy,950,474));
        }
    }
    std::puts("Marker raster and depth coordinates: 32 world + 32 HUD plane + 8 Shared eye checks passed");
    // A central subpanel would straddle the atlas seam if drawn only once.
    // Use a nonzero first index and vertex offset for each masked draw.
    f.size=area.extent;
    const VkRect2D clip{{860,421},{290,81}};
    const auto panel=stock_hud_draw(f.lenses[0],StockHudKind::Screen,area,viewport,clip,true);
    CHECK(panel);
    const auto packed=pack_hud(f,*panel);
    CHECK(packed && !test.draw(q,cb,packed->tiles.data(),{},.5f,false,true,true));
    for(unsigned i=0;i<2;++i) {
        const auto& [v,c]=packed->tiles[i];
        const float x=c.offset.x+.5f*c.extent.width,y=c.offset.y+.5f*c.extent.height;
        const auto begin=i*(w/2);
        CHECK(c.extent.width>32 && c.extent.height>8);
        CHECK(!test.measure(true,i,x-begin,y,float(c.extent.width),float(c.extent.height),
            (x-v.x)/v.width*w-begin,(y-v.y)/v.height*h));
    }
    std::puts("Clipped indexed HUD subpanel: both eye masks and source coordinates passed");
    // Reuse the identity shader to export the fullscreen IBL lookup.
    // Only the scissor moves, so samples must retain their atlas coordinates.
    for(const int x:{0,602,1608}) {
        const VkRect2D clip{{x,114},{200,64}};
        auto tiles=split_viewport(viewport,clip,area.extent);
        CHECK(tiles && reflection_clip(viewport,clip,area,*tiles)==ReflectionClip::Paired);
        CHECK(!test.draw(q,cb,tiles->data(),{},.5f,false,true));
        for(unsigned eye:{0u,1u})
            CHECK(!test.measure(true,eye,x*.5f+50,146,100,64,x*.5f+50,146));
    }
    std::puts("Reflection scissor and full-width sampling: 6 eye checks passed");
    // A shifted aperture, bounded from infinity through the near plane.
    // Width 1808: bias -1/4 translates 113px, T/W sweeps another 113px.
    {
        const VkRect2D clip{{602,114},{200,64}};
        const ClipRows shift{{1,0,-.25f,-.0625f},{0,1,0,0}};
        auto tiles=split_viewport(viewport,clip,area.extent);
        CHECK(tiles && reflection_clip(viewport,clip,area,*tiles,&shift,4)==ReflectionClip::Projected);
        CHECK(!test.draw(q,cb,tiles->data(),{},.5f,false,true));
        CHECK(!test.measure(true,0,351,146,100,64,351,146));
        CHECK(!test.measure(true,1,181.5f,146,213,64,181.5f,146));
    }
    std::puts("Projected reflection retains packed coordinates in both eyes");
    // A vertical lens shift expands only the right eye's lower boundary:
    // ceil(800 + 1017/32) = 832. Flipping the viewport flips the fetch Y
    // coordinate, not the scissor, which is always in framebuffer space.
    for(bool flipped:{false,true}) {
        auto v=viewport;
        if(flipped) {v.y=v.height;v.height=-v.height;}
        const VkRect2D clip{{0,0},{w,800}};
        const ClipRows shift{{1,0,0,0},{0,1,flipped ? -.0625f : .0625f,0}};
        auto tiles=split_viewport(v,clip,area.extent);
        CHECK(tiles && !scissor_covers(v,clip,true));
        CHECK(reflection_clip(v,clip,area,*tiles,&shift,10)==ReflectionClip::Projected);
        CHECK(!test.draw(q,cb,tiles->data(),{},.5f,false,true));
        for(unsigned eye:{0u,1u}) {
            const float y=eye ? 416.f : 400.f;
            CHECK(!test.measure(true,eye,452,y,904,2*y,452,flipped ? h-y : y));
        }
    }
    std::puts("Bottom-only reflection clip: upright and inverted eye coordinates passed");
    return 0;
}
