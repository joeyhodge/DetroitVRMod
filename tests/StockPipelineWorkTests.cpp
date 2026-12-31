#include "layer/StockPipelineRecipe.hpp"
#include "layer/StockPipelineWork.hpp"
#include "common/StockNativeTiming.hpp"
#include "runtime/StockAtlasExport.hpp"
#include <cstdio>
#include <cstdlib>
#include <thread>
using namespace detroitvr::atlas::prewarm;
#define CHECK(x) do {if(!(x)){std::fprintf(stderr,"prewarm check failed at %d: %s\n",__LINE__,#x);std::abort();}}while(false)
namespace {
unsigned layouts{},passes{},closed{};
VKAPI_ATTR void VKAPI_CALL destroy(VkDevice,VkPipelineLayout,const VkAllocationCallbacks*) {++layouts;}
struct Api {
    VkResult CreateRenderPass(VkDevice,const VkRenderPassCreateInfo*,const VkAllocationCallbacks*,VkRenderPass* p) const {
        *p=reinterpret_cast<VkRenderPass>(uintptr_t(++passes));return VK_SUCCESS;
    }
    void DestroyRenderPass(VkDevice,VkRenderPass,const VkAllocationCallbacks*) const {++closed;}
};
void pipeline_index() {
    JobIndex<int,8> index;
    auto active=std::make_shared<int>(42);
    auto next=std::make_shared<int>(91);
    for(unsigned i=0;i<8;++i) index.remember(std::to_string(i),active);
    for(unsigned i=0;i<64;++i) index.remember("busy"+std::to_string(i),next);
    CHECK(!index.find("busy0"));
    for(unsigned i=0;i<8;++i) CHECK(index.find(std::to_string(i))==active);
    active.reset();
    CHECK(!index.find("0"));
    index.remember("0",next);
    CHECK(index.find("0")==next);
    for(unsigned i=0;i<64;++i) index.remember("stereo",next);
    CHECK(index.find("stereo")==next && index.find("0")==next);
    next.reset();
    CHECK(!index.find("stereo"));
}
void recipes() {
    Api api;
    PassPool pool;
    VkAttachmentDescription desc[2]{};
    VkAttachmentReference z{1,VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
    VkAttachmentReference color{0,VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription sub{};
    sub.colorAttachmentCount=1;sub.pColorAttachments=&color;sub.pDepthStencilAttachment=&z;
    VkRenderPassCreateInfo ci{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    ci.attachmentCount=2;ci.pAttachments=desc;ci.subpassCount=1;ci.pSubpasses=&sub;
    const auto pass=pool.pin(api,{},ci);
    CHECK(pass && pool.pin(api,{},ci)==pass && passes==1);
    desc[1].format=VK_FORMAT_D32_SFLOAT_S8_UINT;
    const auto separate=pool.pin(api,{},ci);
    CHECK(separate && separate!=pass);
    ci.pNext=&desc;
    CHECK(!pool.pin(api,{},ci));
    {
        auto pin=std::make_shared<Layout>();
        pin->handle=reinterpret_cast<VkPipelineLayout>(uintptr_t(22));pin->destroy=destroy;pin->id=17;
        VkGraphicsPipelineCreateInfo p{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
        VkPipelineShaderStageCreateInfo stages[2]{};
        for(auto& s:stages) {s.pName="main";s.module=reinterpret_cast<VkShaderModule>(uintptr_t(33));}
        stages[0].stage=VK_SHADER_STAGE_VERTEX_BIT;
        stages[1].stage=VK_SHADER_STAGE_FRAGMENT_BIT;
        uint32_t data=42;
        VkSpecializationMapEntry entry{3,0,4};
        VkSpecializationInfo spec{1,&entry,sizeof data,&data};
        stages[1].pSpecializationInfo=&spec;
        p.pStages=stages;p.stageCount=2;
        VkVertexInputAttributeDescription attr{1,0,VK_FORMAT_R32_SFLOAT,4};
        VkVertexInputBindingDescription binding{0,12,VK_VERTEX_INPUT_RATE_VERTEX};
        VkPipelineVertexInputStateCreateInfo vertices{};
        vertices.vertexAttributeDescriptionCount=1;vertices.pVertexAttributeDescriptions=&attr;
        vertices.vertexBindingDescriptionCount=1;vertices.pVertexBindingDescriptions=&binding;
        p.pVertexInputState=&vertices;
        VkPipelineViewportStateCreateInfo viewport{};
        viewport.viewportCount=viewport.scissorCount=1;p.pViewportState=&viewport;
        VkDynamicState states[]={VK_DYNAMIC_STATE_VIEWPORT,VK_DYNAMIC_STATE_SCISSOR};
        VkPipelineDynamicStateCreateInfo dynamic{};
        dynamic.dynamicStateCount=2;dynamic.pDynamicStates=states;p.pDynamicState=&dynamic;
        VkPipelineRasterizationStateCreateInfo raster{};
        p.pRasterizationState=&raster;
        VkPipelineInputAssemblyStateCreateInfo assembly{};p.pInputAssemblyState=&assembly;
        VkSampleMask mask=1;
        VkPipelineMultisampleStateCreateInfo sampling{};
        sampling.pSampleMask=&mask;sampling.rasterizationSamples=VK_SAMPLE_COUNT_1_BIT;
        p.pMultisampleState=&sampling;
        VkPipelineDepthStencilStateCreateInfo depth{};p.pDepthStencilState=&depth;
        VkPipelineColorBlendAttachmentState layer{};
        VkPipelineColorBlendStateCreateInfo blend{};
        blend.attachmentCount=1;blend.pAttachments=&layer;p.pColorBlendState=&blend;
        Recipe first,other;
        CHECK(first.capture(p,0,1,pin,pass));
        CHECK(other.capture(p,0,1,pin,pass));
        const auto key=first.key(3,5,separate);
        CHECK(key==other.key(3,5,separate) && key!=first.key(3,6,separate));
        CHECK(key!=first.key(4,5,separate) && key!=first.key(3,5,{}));
        other.layers[0].blendEnable=VK_TRUE;
        CHECK(key!=other.key(3,5,separate));
        data=99;
        Recipe unequal;
        CHECK(unequal.capture(p,0,1,pin,pass) && key!=unequal.key(3,5,separate));
        depth.pNext=&z;
        CHECK(!Recipe{}.capture(p,0,1,pin,pass));
        depth.pNext=nullptr;
        spec.dataSize=10000;
        CHECK(!Recipe{}.capture(p,0,1,pin,pass));
        spec.dataSize=4;binding.binding=15;
        CHECK(!Recipe{}.capture(p,0,1,pin,pass));
        mask=0;entry={};stages[1]={};layer.blendEnable=VK_TRUE;
        attr={};states[0]=VK_DYNAMIC_STATE_LINE_WIDTH;p={};pin.reset();
        CHECK(layouts==0 && first.key(3,5,separate)==key && first.info.renderPass==pass);
        CHECK(first.info.pStages[1].module==VK_NULL_HANDLE && !first.info.pStages[0].module);
        const auto* copy=first.info.pStages[1].pSpecializationInfo;
        CHECK(copy && copy->pMapEntries[0].constantID==3 && !std::memcmp(copy->pData,"*\0\0\0",4));
        CHECK(*first.info.pMultisampleState->pSampleMask==1 && !first.info.pColorBlendState->pAttachments[0].blendEnable);
        CHECK(first.info.pVertexInputState->pVertexBindingDescriptions[0].binding==0 &&
              first.info.pVertexInputState->pVertexAttributeDescriptions[0].location==1);
    }
    pool.close(api,{});
    CHECK(layouts==1 && closed==2);
}

struct Task {
    Once once;
    std::atomic_bool start{},hold{};
    std::atomic_uint calls{};
    int result{};
    Start run(bool demand) {
        return once.run(demand,[&]{
            ++calls;
            start=true;start.notify_all();
            hold.wait(true);
            result=42;
        });
    }
};
void contention() {
    {
        Queue<Task,4> burst(2);
        auto primary=std::make_shared<Task>(),next=std::make_shared<Task>(),last=std::make_shared<Task>();
        bool helper=true;
        primary->hold=true;
        CHECK(burst.submit(primary,2,&helper) && !helper);
        primary->start.wait(false);
        CHECK(burst.submit(next,2,&helper) && !helper && !next->start);
        CHECK(burst.submit(last,2,&helper) && helper);
        last->start.wait(false);
        primary->hold=false;primary->hold.notify_all();
        burst.stop();
        CHECK(primary->result==42 && next->result==42 && last->result==42);
    }
    Queue<Task,2> queue(1);
    auto first=std::make_shared<Task>(),urgent=std::make_shared<Task>(),abandoned=std::make_shared<Task>();
    first->hold=true;
    CHECK(queue.submit(first));
    first->start.wait(false);
    CHECK(queue.submit(urgent) && queue.submit(abandoned) && !queue.submit(first));
    std::weak_ptr<Task> weak=abandoned;
    abandoned.reset();
    CHECK(weak.expired());
    CHECK(urgent->run(true)==Start::Demand && urgent->result==42);
    CHECK(first->run(false)==Start::Ready); // worker does not block
    std::thread readers[8];
    for(auto& t:readers) t=std::thread([&]{
        const auto status=first->run(true);
        CHECK((status==Start::Joined || status==Start::Ready) && first->result==42);
    });
    first->hold=false;first->hold.notify_all();
    for(auto& t:readers) t.join();
    queue.stop();
    CHECK(!queue.submit(first) && first->calls==1 && urgent->calls==1);
    CHECK(urgent->run(true)==Start::Ready);
}
void simulator_exports() {
    detroitvr::StockAtlasExport writer;
    auto path=std::filesystem::temp_directory_path()/
        ("dvr-export-test-"+std::to_string(GetCurrentProcessId())+"-"+std::to_string(GetTickCount64()));
    CHECK(std::filesystem::create_directory(path));
    std::array<std::byte,4096> source{};
    CHECK(!writer.enqueue(path/"too-big",source.data(),(32u<<20)+1));
    source.fill(std::byte{42});
    CHECK(writer.enqueue(path/"left",source.data(),source.size()));
    source.fill(std::byte{8});
    CHECK(writer.enqueue(path/"right",source.data(),source.size()));
    source.fill(std::byte{0});
    auto totals=writer.close();
    CHECK(totals.saved==2 && !totals.failed && totals.skipped==1);
    for(const auto name:{"left","right"}) {
        std::ifstream f(path/name,std::ios::binary);
        std::string bytes(4096,0);
        CHECK(f.read(bytes.data(),bytes.size()) && bytes==std::string(4096,name[0]=='l'?42:8));
        f.close();
        CHECK(std::filesystem::remove(path/name));
    }
    CHECK(writer.enqueue(path/"missing"/"sample",source.data(),source.size()));
    CHECK(writer.close().failed==1 && !writer.close().failed);
    CHECK(std::filesystem::remove(path));
}
}
int main() {
    using namespace std::chrono_literals;
    detroitvr::native_timing::Transition window;
    const auto t=decltype(window)::Clock::time_point{}+1s;
    CHECK(!window.active(t) && window.backlog(false,t)==8);
    window.mark(t);
    CHECK(window.backlog(false,t+99ms)==3 && window.backlog(true,t+99ms)==32);
    CHECK(!window.active(t+100ms));
    window.mark(t+150ms);
    window.mark(t+120ms); // late delivery from an earlier bind
    CHECK(window.active(t+249ms) && !window.active(t+250ms));
    pipeline_index();recipes();contention();simulator_exports();
}
