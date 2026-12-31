#include "layer/StockAtlas.hpp"
#include "layer/StockAtlasReflection.hpp"
#include "layer/StockAtlasMarker.hpp"
#include "layer/StockAtlasPortal.hpp"
#include "layer/StockDepthCopy.hpp"
#include "layer/StockGuidePool.hpp"
#include "layer/StockPipelineCache.hpp"
#include "layer/StockPipelineProbe.hpp"
#include "layer/StockPipelineRecipe.hpp"
#include "layer/StockPipelineWork.hpp"
#include "common/QuanticShaderContract.hpp"
#include "layer/LayerState.hpp"
#include "common/Log.hpp"
#include "common/NativeOutput.hpp"
#include "common/StockProfile.hpp"
#include "common/StockNativeTiming.hpp"

#include <chrono>
#include <cstring>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

namespace detroitvr::atlas {
namespace {
constexpr unsigned vertexSlot=15,capacity=4096;
#define ATLAS_API(X) X(CreateBuffer) X(DestroyBuffer) X(GetBufferMemoryRequirements) X(AllocateMemory) \
    X(FreeMemory) X(BindBufferMemory) X(MapMemory) X(UnmapMemory) X(CreateShaderModule) X(DestroyShaderModule) \
    X(CreateGraphicsPipelines) X(DestroyPipeline) X(CmdBindPipeline) X(CmdSetScissor) X(CmdSetViewport) \
    X(CmdBindVertexBuffers) X(CmdPipelineBarrier) X(CmdCopyImageToBuffer) \
    X(CreatePipelineLayout) X(DestroyPipelineLayout) X(CreateRenderPass) X(DestroyRenderPass)
struct Api {
#define FIELD(fn) PFN_vk##fn fn{};
    ATLAS_API(FIELD)
#undef FIELD
    bool load(const DeviceState& dev) {
#define LOAD(fn) fn=reinterpret_cast<PFN_vk##fn>(dev.next_get_device_proc_addr(dev.device,"vk" #fn)); if(!fn) return false;
        ATLAS_API(LOAD)
#undef LOAD
        return true;
    }
};
#undef ATLAS_API
struct Pass {bool z{};uint32_t colors{};VkRenderPass sibling{};};
struct Compiler;
Compiler* compiler{};
void stop_compiler() noexcept;
PipelineCache pipelineCache;
struct Program {
    VkPipeline original{},alternate{};
    mv::Program multiview{};
    bool depth{},color{},blend{},cloth{},scheduled{},published{};
    LightProgram light{};
    PortalRead portal{};
    PortalWrite writer{};
};
struct Record {
    std::optional<VkViewport> viewport;
    std::optional<VkRect2D> scissor;
    Program p;
    PortalStencil stencil;
    Ticket ticket;
    Ticket motionDraw,motionOwner,depthOwner;
    reconstruction::Producer depthPlane,motionPlane;
    bool velocityProgram{},depthProgram{},motionAmbiguous{},rawDraw{};
    int depthSign{};
    uint32_t draws{};
    mv::Count replaced{};
    bool reserved{},oneTime{},wroteDepth{},submitted{};
    int slot=-1;
    void inherit(const Ticket& f,uint32_t n) {
        if(!f || !n) return;
        if(ticket && ticket!=f) {ticket->conflict=true;f->conflict=true;}
        else {ticket=f;draws+=n;}
    }
    void unset() {viewport.reset();scissor.reset();p={};stencil={};velocityProgram=depthProgram=false;}
};
struct State {
    Api api;
    GuidePool guides;
    std::unordered_set<VkShaderModule> velocityModules,rawDepthModules,screenModules;
    std::unordered_set<VkPipeline> velocityPrograms,rawDepthPrograms;
    VkDevice device{};
    uint64_t cloneUs{},pairedUs{};
    uint32_t maxCloneUs{},maxPairedUs{},pairedCount{};
    VkBuffer stream{};
    VkDeviceMemory memory{};
    void* data{};
    // Constant attributes use a zero stride. Append only, so even a pending
    // or resubmitted secondary can never see a rewritten camera value.
    ClipRowIndex<capacity> rows;
    unsigned scenePercent{100};
    std::optional<VkDeviceSize> row(const ClipRows& in) {
        const auto slot=rows.find_or_append(in);
        if(!slot) return {};
        const auto offset=slot->index*sizeof(ClipRows);
        if(slot->appended) std::memcpy(static_cast<std::byte*>(data)+offset,&in,sizeof(in));
        return offset;
    }
    std::unordered_map<VkShaderModule,std::shared_ptr<const Variant>> variants;
    std::unordered_map<VkShaderModule,std::shared_ptr<const Variant>> views;
    std::unordered_map<VkShaderModule,LightProgram> effects;
    std::unordered_map<VkRenderPass,Pass> passes;
    std::unordered_map<VkPipeline,Program> programs;
    static constexpr unsigned slots=16;
    static constexpr VkDeviceSize stride=(DepthGuard::count*sizeof(float)+255)&~VkDeviceSize{255},
                                  base=capacity*sizeof(ClipRows);
    static_assert(sizeof(float)*DepthGuard::count<=stride && base%256==0);
    std::array<bool,slots> occupied{};
    uint32_t sampled{},accepted{},guardNotes{},lastNote=UINT32_MAX;

    std::unordered_map<VkCommandBuffer,Record> recordings;
    std::unordered_map<VkCommandPool,std::unordered_set<VkCommandBuffer>> pools;
    uint64_t retired{},slowClones{};
    // Only called on a successful implicit/explicit reset or release.
    // The owner can no longer be pending; never read on a ring wrap or
    // at present time. Unsubmitted command buffers just return their slot.
    void discard(VkCommandBuffer cb,bool erase=true) noexcept {
        if(auto it=recordings.find(cb);it!=recordings.end()) {
            const auto& rec=it->second;
            if(rec.slot>=0) {
                occupied[rec.slot]=false;
                if(rec.submitted && rec.ticket && !rec.ticket->conflict) {
                    std::array<float,DepthGuard::count> pixels;
                    std::memcpy(pixels.data(),static_cast<std::byte*>(data)+base+rec.slot*stride,sizeof(pixels));
                    auto source=rec.ticket->guard;
                    if(auto d=DepthGuard::clearance(source,pixels)) {
                        const auto sign=rec.ticket->depthConflict ? 0 : rec.ticket->worldSign.load();
                        accepted+=depth_guard.accept(source,*d,Frame::Clock::now(),DepthGuard::floor(source,pixels,sign));
                    }
                }
            }
            if(erase) recordings.erase(it);
            else it->second={};
            ++retired;
        }
    }
    void dispose(const Program& p) noexcept {
        if(p.scheduled) return; // Private handles owned by a shared compilation.
        if(p.alternate) api.DestroyPipeline(device,p.alternate,nullptr);
        if(p.multiview.handle) api.DestroyPipeline(device,p.multiview.handle,nullptr);
    }
    uint32_t created{},refused{},failures{},modules{},depthPasses{},missNotes{},maskNotes{};
} state;
std::atomic_bool acquireGuides{};
std::mutex gate;
void clear() {
    auto& s=state;
    stop_compiler();
    pipelineCache.close();
    acquireGuides=false;
    for(auto& entry:s.guides.entries) s.guides.free(s.api,s.device,entry);
    for(auto& [_,p]:s.programs) s.dispose(p);
    if(s.data) s.api.UnmapMemory(s.device,s.memory);
    if(s.stream) s.api.DestroyBuffer(s.device,s.stream,nullptr);
    if(s.memory) s.api.FreeMemory(s.device,s.memory,nullptr);
    s=State{};
}
bool setup(const DeviceState& dev) {
    auto& s=state;
    if(!s.api.load(dev)) return false;
    s.device=dev.device;
    wchar_t trial[2]{};
    s.guides.props=dev.memory_properties;
    acquireGuides=GetEnvironmentVariableW(L"DETROITVR_RECONSTRUCTION",trial,2)==1 && trial[0]=='2' &&
        GetEnvironmentVariableW(L"DETROITVR_GPU_COPY",nullptr,0)!=0;
    wchar_t scale[4]{};
    if(GetEnvironmentVariableW(L"DETROITVR_SCENE_PERCENT",scale,4)==3 &&
       scale[0]>=L'1' && scale[0]<=L'2' && scale[1]>=L'0' && scale[1]<=L'9' &&
       scale[2]>=L'0' && scale[2]<=L'9') {
        const unsigned value=(scale[0]-L'0')*100+(scale[1]-L'0')*10+(scale[2]-L'0');
        if(value>100 && value<=200) s.scenePercent=value;
    }
    VkBufferCreateInfo b{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    b.size=State::base+State::slots*State::stride;
    b.usage=VK_BUFFER_USAGE_VERTEX_BUFFER_BIT|VK_BUFFER_USAGE_TRANSFER_DST_BIT;

    if(s.api.CreateBuffer(s.device,&b,nullptr,&s.stream)!=VK_SUCCESS) return false;
    VkMemoryRequirements req{};
    s.api.GetBufferMemoryRequirements(s.device,s.stream,&req);
    auto& m=dev.memory_properties;
    constexpr auto bits=VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    for(uint32_t i=0;i<m.memoryTypeCount;i++) {
        if(!(req.memoryTypeBits&(1u<<i)) || (m.memoryTypes[i].propertyFlags&bits)!=bits) continue;
        VkMemoryAllocateInfo a{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        a.allocationSize=req.size;a.memoryTypeIndex=i;
        if(s.api.AllocateMemory(s.device,&a,nullptr,&s.memory)!=VK_SUCCESS) return false;
        return s.api.BindBufferMemory(s.device,s.stream,s.memory,0)==VK_SUCCESS &&
            s.api.MapMemory(s.device,s.memory,0,req.size,0,&s.data)==VK_SUCCESS;
    }
    return false;
}

VkPipeline clone(const VkGraphicsPipelineCreateInfo& src,uint32_t vs,const Variant& vertex,const Variant* fragment,
                 mv::Program* paired=nullptr,const Variant* stereo=nullptr,bool worker=false) {
    const auto* input=src.pVertexInputState;
    const auto* viewport=src.pViewportState;
    const auto* dyn=src.pDynamicState;
    if(!input || input->pNext || input->vertexBindingDescriptionCount>15 ||
       input->vertexAttributeDescriptionCount>14 || !dyn || !viewport ||
       viewport->viewportCount!=1 || viewport->scissorCount!=1 ||
       (src.flags&(VK_PIPELINE_CREATE_LIBRARY_BIT_KHR|VK_PIPELINE_CREATE_DERIVATIVE_BIT)) ||
       src.pNext || src.stageCount>2 || src.pStages[vs].pSpecializationInfo) return {};
    bool vp{},sc{};
    for(uint32_t i=0;i<dyn->dynamicStateCount;++i) {
        auto d=dyn->pDynamicStates[i];
        vp|=d==VK_DYNAMIC_STATE_VIEWPORT;
        sc|=d==VK_DYNAMIC_STATE_SCISSOR;
        if(d==VK_DYNAMIC_STATE_VERTEX_INPUT_EXT || d==VK_DYNAMIC_STATE_VERTEX_INPUT_BINDING_STRIDE) return {};
    }
    if(!vp || !sc) return {};
    VkVertexInputAttributeDescription attrs[16]{};
    VkVertexInputBindingDescription binds[16]{};
    auto vi=*input;
    for(uint32_t j=0;j<vi.vertexAttributeDescriptionCount;++j) {
        attrs[j]=vi.pVertexAttributeDescriptions[j];
        if(attrs[j].location>=14) return {};
    }
    for(uint32_t j=0;j<vi.vertexBindingDescriptionCount;++j) {
        binds[j]=vi.pVertexBindingDescriptions[j];
        if(binds[j].binding==vertexSlot) return {};
    }
    attrs[vi.vertexAttributeDescriptionCount++]={14,vertexSlot,VK_FORMAT_R32G32B32A32_SFLOAT,0};
    attrs[vi.vertexAttributeDescriptionCount++]={15,vertexSlot,VK_FORMAT_R32G32B32A32_SFLOAT,16};
    binds[vi.vertexBindingDescriptionCount++]={vertexSlot,0,VK_VERTEX_INPUT_RATE_VERTEX};
    vi.pVertexBindingDescriptions=binds;
    vi.pVertexAttributeDescriptions=attrs;

    auto& s=state;
    VkShaderModule module{};
    VkShaderModuleCreateInfo code{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    code.codeSize=vertex.code.size()*4;code.pCode=vertex.code.data();
    if(s.api.CreateShaderModule(s.device,&code,nullptr,&module)!=VK_SUCCESS) return {};
    VkPipelineShaderStageCreateInfo stages[2]{};
    std::copy_n(src.pStages,src.stageCount,stages);
    stages[vs].module=module;
    VkShaderModule pixel{};
    if(fragment) {
        code.codeSize=fragment->code.size()*4;code.pCode=fragment->code.data();
        if(s.api.CreateShaderModule(s.device,&code,nullptr,&pixel)!=VK_SUCCESS) {
            s.api.DestroyShaderModule(s.device,module,nullptr);
            return {};
        }
        stages[1-vs].module=pixel;
    }
    auto ci=src;
    ci.pStages=stages;ci.pVertexInputState=&vi;
    ci.flags=0;ci.basePipelineHandle={};ci.basePipelineIndex=-1;
    VkPipeline result{};
    VkShaderModule viewModule{};
    if(paired && paired->pass && stereo) {
        code.codeSize=stereo->code.size()*4;code.pCode=stereo->code.data();
        if(s.api.CreateShaderModule(s.device,&code,nullptr,&viewModule)!=VK_SUCCESS) viewModule={};
    }
    using CompileClock=std::chrono::steady_clock;
    const auto compile=[&](const VkGraphicsPipelineCreateInfo* both) {
        auto cache=pipelineCache.try_begin();
        if(!cache) ++native_timing::bypasses;
        bool filling=false;
        const auto begin=CompileClock::now();
        const auto us=[&] {
            return std::chrono::duration_cast<std::chrono::microseconds>(CompileClock::now()-begin).count();
        };
        if(cache && pipelineCache.onlyReady) {
            WarmPipelines warm;
            const auto status=warm.probe(s.api,s.device,cache,ci,both);
            const auto requested=both ? 2u:1u;
            native_timing::hits+=warm.ready;
            native_timing::misses+=requested-warm.ready;
            filling=worker && status==VK_PIPELINE_COMPILE_REQUIRED && warm.ready<requested;
            pipelineCache.probed(warm.ready,requested,us(),GetTickCount64(),filling,worker);
            if(warm.ready || status!=VK_PIPELINE_COMPILE_REQUIRED) {
                VkPipeline unused{};
                result=warm.complete(s.api,s.device,status,ci,both,both ? paired->handle:unused,
                                     filling ? cache : VK_NULL_HANDLE);
                if(filling) {
                    const bool ok=result && (!both || paired->handle);
                    native_timing::fills+=unsigned(ok);
                    pipelineCache.filled(ok);
                }
                return;
            }
            if(!filling) cache={};
        }
        if(both) result=mv::create_pair(s.api,s.device,ci,*both,paired->handle,cache);
        else if(s.api.CreateGraphicsPipelines(s.device,cache,1,&ci,nullptr,&result)!=VK_SUCCESS) {
            if(result) s.api.DestroyPipeline(s.device,result,nullptr);
            result={};
        }
        if(filling) {
            if(result) native_timing::fills+=1u+unsigned(both && paired->handle);
            pipelineCache.filled(bool(result));
        } else if(cache) pipelineCache.finish(bool(result),us());
    };
    if(viewModule) {
        auto doubleViewport=*viewport;
        doubleViewport.viewportCount=doubleViewport.scissorCount=2;
        doubleViewport.pViewports=nullptr;doubleViewport.pScissors=nullptr;
        VkPipelineShaderStageCreateInfo viewStages[2]{stages[0],stages[1]};
        viewStages[vs].module=viewModule;
        auto both=ci;
        both.renderPass=paired->pass;both.pViewportState=&doubleViewport;both.pStages=viewStages;
        DVR_ZONE("Native paired pipeline compile");
        compile(&both);
        s.api.DestroyShaderModule(s.device,viewModule,nullptr);
    } else {
        DVR_ZONE("Native packed pipeline compile");
        compile(nullptr);
    }
    if(pixel) s.api.DestroyShaderModule(s.device,pixel,nullptr);
    s.api.DestroyShaderModule(s.device,module,nullptr);
    return result;
}

struct Job {
    prewarm::Once once;
    std::unique_ptr<prewarm::Recipe> recipe;
    std::shared_ptr<const prewarm::Layout> layout;
    std::shared_ptr<const Variant> vertex,pixel,stereo;
    unsigned vs{};
    VkRenderPass paired{};
    VkPipeline result{},both{};

    ~Job() {
        if(result) state.api.DestroyPipeline(state.device,result,nullptr);
        if(both) state.api.DestroyPipeline(state.device,both,nullptr);
    }
    prewarm::Start run(bool demand) noexcept {
        using Clock=std::chrono::steady_clock;
        const auto start=Clock::now();
        const auto status=once.run(demand,[&]() noexcept {
            mv::Program views{};
            if(paired && mv::accepting()) views.pass=paired;
            result=clone(recipe->info,vs,*vertex,pixel.get(),&views,stereo.get(),!demand);
            both=views.handle;
            layout=std::move(recipe->layout);
            vertex.reset();pixel.reset();stereo.reset();recipe.reset();
            const auto elapsed=Clock::now()-start;
            if(!demand) native_timing::worker.record(elapsed);
            if(elapsed>=std::chrono::milliseconds(10)) ++native_timing::slow;
            if(result) ++native_timing::completed;
            else ++native_timing::failed;
        });
        if(demand) {
            const auto finished=Clock::now();
            native_timing::firstBind.record(finished-start,1);
            if(finished-start>=std::chrono::milliseconds(35)) native_timing::transition.mark(finished);
            if(status==prewarm::Start::Demand) ++native_timing::claimed;
            else if(status==prewarm::Start::Joined) ++native_timing::joined;
            else ++native_timing::ready;
        }
        return status;
    }
};

// Registry operations hold gate. Only Job::run and final resource releases
// happen on the workers. No original handles or app pointers cross that line.
struct Compiler {
    struct Module {uint64_t id{};std::shared_ptr<const Variant> pixel;};
    uint64_t next{};
    std::atomic_size_t bytes{};
    std::unordered_map<VkShaderModule,Module> modules;
    std::unordered_map<VkPipelineLayout,std::shared_ptr<prewarm::Layout>> layouts;
    prewarm::PassPool passes;
    std::unordered_map<VkPipeline,std::shared_ptr<Job>> jobs;
    prewarm::JobIndex<Job> index;
    prewarm::Queue<Job> queue{2};

    void remember(VkShaderModule h,const VkShaderModuleCreateInfo* ci,bool vertex) noexcept try {
        modules.erase(h);
        if(!ci || ci->flags || ci->pNext || !ci->pCode || ci->codeSize%4) return;
        if(vertex) {modules[h].id=++next;return;}
        // Retain only ordinary fragment modules, up to a fixed resident
        // budget (including shaders queued after their original was freed).
        const size_t size=ci->codeSize;
        if(size<24 || size>(512u<<10) || bytes.load()+size>(96u<<20)) return;
        const auto* code=ci->pCode;
        if(code[0]!=0x07230203) return;
        for(size_t i=5;i<size/4;) {
            const unsigned words=code[i]>>16;
            if(!words || words>size/4-i) return;
            if((code[i]&65535)==15 && words>=4 && code[i+1]==4) { // OpEntryPoint Fragment
                auto v=std::make_unique<Variant>();
                v->code.assign(code,code+size/4);
                bytes+=size;
                std::shared_ptr<const Variant> keep(v.release(),[this,size](const Variant* p){
                    delete p;bytes-=size;
                });
                modules[h]={++next,std::move(keep)};
                return;
            }
            i+=words;
        }
    } catch(...) {}

    bool schedule(Program prog,const VkGraphicsPipelineCreateInfo& ci,unsigned vs,
                  const std::shared_ptr<const Variant>& vertex,
                  const std::shared_ptr<const Variant>& stereo) noexcept try {
        const auto pass=state.passes.find(ci.renderPass);
        if(pass==state.passes.end() || !pass->second.sibling) {++native_timing::noPass;return false;}
        const auto l=layouts.find(ci.layout);
        if(l==layouts.end()) {++native_timing::noLayout;return false;}
        const auto v=modules.find(ci.pStages[vs].module);
        const auto f=ci.stageCount==2 ? modules.find(ci.pStages[1-vs].module) : modules.end();
        if(v==modules.end() || (ci.stageCount==2 && (f==modules.end() || !f->second.pixel))) {
            ++native_timing::noModule;return false;
        }
        auto recipe=std::make_unique<prewarm::Recipe>();
        if(!recipe->capture(ci,vs,pass->second.colors,l->second,pass->second.sibling)) {
            ++native_timing::otherSync;return false;
        }
        auto key=recipe->key(v->second.id,f==modules.end()?0:f->second.id,prog.multiview.pass);
        auto task=index.find(key);
        const bool shared=bool(task);
        if(!task) {
            task=std::make_shared<Job>();
            task->recipe=std::move(recipe);
            task->vs=vs;
            task->vertex=vertex;
            if(f!=modules.end()) task->pixel=f->second.pixel;
            task->paired=prog.multiview.pass;
            if(task->paired) task->stereo=stereo;
            index.remember(std::move(key),task);
        }
        prog.scheduled=true;
        if(!jobs.emplace(prog.original,task).second) return false;
        try {
            if(!state.programs.emplace(prog.original,prog).second) {jobs.erase(prog.original);return false;}
        } catch(...) {jobs.erase(prog.original);throw;}
        // Never put an idle delay in front of a possible first bind. Back
        // off the helper instead while Detroit is creating its own pipelines.
        const auto backlog=native_timing::transition.backlog(native_timing::originals.load()!=0,
                                                            std::chrono::steady_clock::now());
        bool helper=false;
        if(!shared && !queue.submit(task,backlog,&helper)) {
            state.programs.erase(prog.original);
            jobs.erase(prog.original);
            ++native_timing::otherSync;
            return false;
        }
        if(helper) ++native_timing::helpers;
        if(helper && backlog<8) ++native_timing::cutHelpers;
        if(shared) ++native_timing::coalesced;
        else ++native_timing::queued;
        return true;
    } catch(...) {return false;}
};
void stop_compiler() noexcept {
    if(!compiler) return;
    compiler->queue.stop();
    compiler->jobs.clear();
    compiler->passes.close(state.api,state.device);
    delete compiler;
    compiler=nullptr;
}
} // namespace

void open(const DeviceState& dev,PFN_vkGetPhysicalDeviceProperties properties,bool useProbe) noexcept try {
    std::scoped_lock guard(gate);
    if(state.device) return;
    if(!setup(dev)) {
        clear();
        log::write(log::Level::Warning,"Native atlas: no compatible vertex stream; stock only");
        return;
    }
    log::write(log::Level::Info,"Native atlas: private vertex stream ready; scenePercent="+std::to_string(state.scenePercent));
    wchar_t opt[2]{};
    if(GetEnvironmentVariableW(L"DETROITVR_PIPELINE_WORKERS",opt,2)!=1 || opt[0]!=L'0')
        compiler=new(std::nothrow) Compiler;
    if(properties && dev.physical_device) {
        VkPhysicalDeviceProperties p{};
        properties(dev.physical_device,&p);
        std::filesystem::path path;
        wchar_t root[MAX_PATH]{};
        const auto n=GetEnvironmentVariableW(L"LOCALAPPDATA",root,MAX_PATH);
        if(n && n<MAX_PATH && std::filesystem::path(root).is_absolute())
            path=std::filesystem::path(root)/L"DetroitVR"/L"Cache"/L"native-v2.cache";
        pipelineCache.open(dev.device,dev.next_get_device_proc_addr,p,std::move(path));
        pipelineCache.onlyReady=useProbe && pipelineCache.loaded;
        log::write(log::Level::Info,"Native pipeline cache: ready="+std::to_string(bool(pipelineCache.handle))+
            " prewarmBytes="+std::to_string(pipelineCache.loaded)+" probe="+std::to_string(pipelineCache.onlyReady));
    }
} catch(...) {}
void shutdown(VkDevice d) noexcept {
    std::scoped_lock guard(gate);
    if(d==state.device) {
        Recorder::active.store({});Recorder::probing=false;
        depth_guard.reset();clear();
    }
}
void layout(VkDevice d,VkPipelineLayout h,const VkPipelineLayoutCreateInfo* ci) noexcept try {
    std::scoped_lock guard(gate);
    if(!compiler || d!=state.device) return;
    compiler->layouts.erase(h);
    if(!ci || ci->pNext || ci->flags || compiler->layouts.size()>=4096) return;
    auto pin=std::make_shared<prewarm::Layout>();
    pin->id=++compiler->next;
    pin->device=d;
    pin->destroy=state.api.DestroyPipelineLayout;
    VkPipelineLayout copy{};
    if(state.api.CreatePipelineLayout(d,ci,nullptr,&copy)!=VK_SUCCESS) return;
    pin->handle=copy;
    compiler->layouts[h]=std::move(pin);
} catch(...) {}
void pass(VkDevice d,VkRenderPass h,const VkRenderPassCreateInfo* p) noexcept try {
    std::scoped_lock guard(gate);
    if(d!=state.device) return;
    state.passes.erase(h);
    if(!p || p->subpassCount!=1 || !p->pSubpasses || !p->pAttachments) return;
    auto& sub=p->pSubpasses[0];
    auto z=sub.pDepthStencilAttachment;
    if(!z || z->attachment>=p->attachmentCount || p->pAttachments[z->attachment].format!=VK_FORMAT_D32_SFLOAT_S8_UINT) return;
    state.passes[h]={true,sub.colorAttachmentCount};
    ++state.depthPasses;
    if(compiler) state.passes[h].sibling=compiler->passes.pin(state.api,d,*p);
} catch(...) {}
void module(VkDevice d,VkShaderModule h,const VkShaderModuleCreateInfo* info) noexcept try {
    auto guide=QuanticMotionShader::Unknown;
    std::shared_ptr<const Variant> v;
    std::shared_ptr<const Variant> pair;
    LightProgram fx{};
    if(info && !info->flags && !info->pNext && info->pCode && !(info->codeSize%4)) {
        const std::span<const uint32_t> words{info->pCode,info->codeSize/4};
        if(acquireGuides && (info->codeSize==10428 || info->codeSize==908 || info->codeSize==2032))
            guide=reflect_quantic_camera_contract(words).motion_shader;
        fx=light_program(words,true);
        auto adjusted=marker_coverage_variant(words);
        if(!adjusted) adjusted=fx==LightProgram::Reflection || light_program(words,false)==LightProgram::Reflection ?
            reflection_variant(words,fx==LightProgram::Reflection) : vertex_variant(words);
        if(adjusted && mv::tracking() && adjusted->light==LightProgram::None) {
            if(auto stereo=vertex_variant(words,true)) pair=std::make_shared<Variant>(std::move(*stereo));
        }
        if(adjusted) v=std::make_shared<Variant>(std::move(*adjusted));
    }
    std::scoped_lock guard(gate);
    if(d!=state.device) return;
    if(compiler) compiler->remember(h,info,v && v->light==LightProgram::None);
    if(v) {state.variants[h]=std::move(v);++state.modules;}
    else state.variants.erase(h);
    if(guide==QuanticMotionShader::VelocityReprojection) state.velocityModules.insert(h); else state.velocityModules.erase(h);
    if(guide==QuanticMotionShader::RawDepthCopy) state.rawDepthModules.insert(h); else state.rawDepthModules.erase(h);
    if(guide==QuanticMotionShader::ScreenTriangle) state.screenModules.insert(h); else state.screenModules.erase(h);
    if(pair) state.views[h]=std::move(pair);else state.views.erase(h);
    if(fx!=LightProgram::None) state.effects[h]=fx;
    else state.effects.erase(h);
} catch(...) {}
void pipeline(VkDevice d,VkPipeline h,const VkGraphicsPipelineCreateInfo* p) noexcept try {
    std::unique_lock guard(gate);
    auto& s=state;
    if(d!=s.device) return;
    if(auto node=s.programs.extract(h);node) s.dispose(node.mapped());
    if(compiler) compiler->jobs.erase(h);
    s.velocityPrograms.erase(h);
    s.rawDepthPrograms.erase(h);
    if(!p || !p->pStages) return;
    unsigned vs=0;
    while(vs<p->stageCount && p->pStages[vs].stage!=VK_SHADER_STAGE_VERTEX_BIT) ++vs;
    if(vs==p->stageCount) return;
    const bool triangle=p->stageCount==2 && !p->pNext && !p->pStages[1-vs].pSpecializationInfo &&
       !p->pStages[vs].pSpecializationInfo && p->pStages[1-vs].stage==VK_SHADER_STAGE_FRAGMENT_BIT &&
       s.screenModules.contains(p->pStages[vs].module) && p->pInputAssemblyState &&
       p->pInputAssemblyState->topology==VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    if(triangle && s.rawDepthModules.contains(p->pStages[1-vs].module) && p->pDepthStencilState &&
       p->pDepthStencilState->depthTestEnable && p->pDepthStencilState->depthWriteEnable &&
       !p->pDepthStencilState->stencilTestEnable && !p->pDepthStencilState->depthBoundsTestEnable &&
       p->pDepthStencilState->depthCompareOp==VK_COMPARE_OP_ALWAYS) s.rawDepthPrograms.insert(h);
    if(triangle &&
       s.velocityModules.contains(p->pStages[1-vs].module) && p->pColorBlendState &&
       p->pColorBlendState->attachmentCount==1 && p->pColorBlendState->pAttachments &&
       !p->pColorBlendState->pAttachments[0].blendEnable &&
       (p->pColorBlendState->pAttachments[0].colorWriteMask&3)==3) s.velocityPrograms.insert(h);
    auto entry=s.variants.find(p->pStages[vs].module);
    if(entry==s.variants.end()) {++s.refused;return;}
    auto vertex=entry->second;
    std::shared_ptr<const Variant> pair;
    if(mv::accepting()) if(auto i=s.views.find(p->pStages[vs].module);i!=s.views.end()) pair=i->second;
    std::shared_ptr<const Variant> fragment;
    Program prog{};
    prog.original=h;
    prog.light=vertex->light;
    if(prog.light==LightProgram::Marker) {
        // The exact VS/FS pair and the live graded attachment are checked
        // by stock_hud_raster at draw time, not inferred from cpos alone.
        if(!stock_hud_pipeline(*p,single()) || p->pStages[1-vs].stage!=VK_SHADER_STAGE_FRAGMENT_BIT) return;
        const auto fs=s.variants.find(p->pStages[1-vs].module);
        if(fs!=s.variants.end() && fs->second->light==LightProgram::Marker)
            fragment=fs->second;
    } else if(prog.light!=LightProgram::None) {
        if(p->stageCount!=2 || p->pStages[1-vs].stage!=VK_SHADER_STAGE_FRAGMENT_BIT) return;
        auto fs=s.effects.find(p->pStages[1-vs].module);
        if(fs==s.effects.end() || fs->second!=prog.light) return;
        if(prog.light==LightProgram::Reflection) {
            auto replacement=s.variants.find(fs->first);
            if(replacement==s.variants.end() || p->pStages[1-vs].pSpecializationInfo) return;
            fragment=replacement->second;
            if(s.passes.contains(p->renderPass)) prog.portal=PortalRead::inspect(*p);
        }
        if(prog.light==LightProgram::PortalMask) {
            // The aperture must follow the room's geometry, not the full
            // desktop. Stencil-only work is not evidence of world coverage.
            const bool depthPass=s.passes.contains(p->renderPass);
            const bool silhouette=depthPass && portal_mask_pipeline(*p);
            if(!silhouette || p->pStages[1-vs].pSpecializationInfo) {
                if(s.maskNotes<4) {
                    ++s.maskNotes;
                    guard.unlock();
                    log::write(log::Level::Info,!depthPass ? "Native portal pair: stock (render pass)" :
                        !silhouette ? "Native portal pair: stock (raster state)" :
                                      "Native portal pair: stock (specialization)");
                }
                return;
            }
            prog.writer=PortalWrite::inspect(*p);
        } else prog.color=true;
    } else {
        const auto it=s.passes.find(p->renderPass);
        if(it==s.passes.end() || !p->pDepthStencilState || !p->pDepthStencilState->depthTestEnable) return;
        prog.depth=p->pDepthStencilState->depthWriteEnable!=0;
        prog.color=it->second.colors!=0;prog.cloth=!vertex->matrices;
        if(p->pDepthStencilState->stencilTestEnable)
            prog.portal=PortalRead::inspect(*p,PortalRead::Reader::Geometry);
    }
    if(prog.color && p->pColorBlendState && p->pColorBlendState->attachmentCount &&
       p->pColorBlendState->pAttachments)
        prog.blend=p->pColorBlendState->pAttachments[0].blendEnable!=0;
    guard.unlock();
    using Clock=std::chrono::steady_clock;
    const auto start=Clock::now();
    if(pair && !fragment && !prog.blend && prog.light==LightProgram::None)
        prog.multiview=mv::candidate(*p);
    if(prog.light==LightProgram::None && !fragment) {
        guard.lock();
        if(compiler && compiler->schedule(prog,*p,vs,vertex,pair)) return;
        guard.unlock();
    }
    prog.alternate=clone(*p,vs,*vertex,fragment.get(),&prog.multiview,pair.get());

    // Never lose stereo placement just because an optional coverage shader
    // was rejected. Keep the same per-eye vertex path with stock shading.
    if(!prog.alternate && fragment && prog.light==LightProgram::Marker) {
        fragment.reset();
        prog.alternate=clone(*p,vs,*vertex,nullptr);
    }
    const auto done=Clock::now();
    guard.lock();
    // Never publish a partly built pipeline or leak either half if indexing fails.
    if(prog.alternate) {
        try {
            if(!s.programs.emplace(h,prog).second) {s.dispose(prog);return;}
        } catch(...) {s.dispose(prog);throw;}
    } else s.dispose(prog);
    {
        const auto us=[](auto span){return uint32_t(std::chrono::duration_cast<std::chrono::microseconds>(span).count());};
        const auto t=us(done-start);
        (prog.multiview.handle ? native_timing::multiview:native_timing::packed).record(done-start);
        s.slowClones+=t>=10000;
        if(prog.multiview.handle) {
            s.pairedUs+=t;s.maxPairedUs=std::max(s.maxPairedUs,t);++s.pairedCount;
        } else {
            s.cloneUs+=t;s.maxCloneUs=std::max(s.maxCloneUs,t);
        }
    }
    if(prog.alternate) ++s.created;
    else ++s.failures;

    if(fragment || prog.light==LightProgram::PortalMask || (s.created+s.failures)%1000==1) {
        std::ostringstream msg;
        msg<<"Native atlas pipelines: modules="<<s.modules<<" created="<<s.created
            <<" failed="<<s.failures<<" other="<<s.refused<<" depthPasses="<<s.depthPasses
            <<" reflection="<<bool(fragment && prog.alternate && prog.light==LightProgram::Reflection)
            <<" portalMask="<<bool(prog.alternate && prog.light==LightProgram::PortalMask)
            <<" markerCoverage="<<bool(fragment && prog.alternate && prog.light==LightProgram::Marker);
        msg<<" live="<<s.programs.size()<<" recordings="<<s.recordings.size()
                       <<" retired="<<s.retired<<" pools="<<s.pools.size()
                       <<" over10ms="<<s.slowClones<<" paired="<<s.pairedCount
                       <<" singleUs="<<s.cloneUs<<" batchUs="<<s.pairedUs
                       <<" maxSingleUs="<<s.maxCloneUs<<" maxBatchUs="<<s.maxPairedUs
                       <<" persistedBytes="<<pipelineCache.persisted.load()
                       <<" privateCalls="<<pipelineCache.serviced.load()<<" defaultCalls="<<pipelineCache.bypassed.load()
                       <<" privateBackoff="<<pipelineCache.expensive.load()
                       <<" warmReady="<<pipelineCache.ready.load()<<" needsCompile="<<pipelineCache.missing.load()
                       <<" warmPauses="<<pipelineCache.cooldowns.load();
        guard.unlock();
        log::write(log::Level::Info,msg.str());
    }
} catch(...) {}
void allocated(VkDevice d,VkCommandPool pool,std::span<const VkCommandBuffer> handles) noexcept try {
    std::scoped_lock guard(gate);
    if(d!=state.device) return;
    auto& entries=state.pools[pool];
    for(auto h:handles) {state.discard(h);entries.insert(h);}
} catch(...) {}
void released(VkDevice d,VkCommandPool pool,std::span<const VkCommandBuffer> handles) noexcept {
    std::scoped_lock guard(gate);
    if(d!=state.device) return;
    const auto it=state.pools.find(pool);
    for(auto h:handles) {
        state.discard(h);
        if(it!=state.pools.end()) it->second.erase(h);
    }
}
void reset_pool(VkDevice d,VkCommandPool pool,bool destroy) noexcept {
    std::scoped_lock guard(gate);
    if(d!=state.device) return;
    if(auto it=state.pools.find(pool);it!=state.pools.end()) {
        for(auto h:it->second) state.discard(h);
        if(destroy) state.pools.erase(it);
    }
}
void reset(VkCommandBuffer cb) noexcept {
    std::scoped_lock guard(gate);
    state.discard(cb);
}
void begin(VkCommandBuffer cb,VkCommandBufferUsageFlags flags) noexcept try {
    std::scoped_lock guard(gate);
    state.discard(cb,false);
    state.recordings[cb].oneTime=(flags&VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT)!=0 &&
                                 !(flags&VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT);
} catch(...) {}
void reserve_vertex_input(VkCommandBuffer cb,uint32_t first,uint32_t count) noexcept {
    if(first>vertexSlot || vertexSlot-first>=count) return;
    std::scoped_lock guard(gate);
    if(auto i=state.recordings.find(cb);i!=state.recordings.end()) i->second.reserved=true;
}
void viewport(VkCommandBuffer cb,const VkViewport* v) noexcept {
    std::scoped_lock guard(gate);
    if(auto i=state.recordings.find(cb);i!=state.recordings.end()) {
        i->second.viewport.reset();
        if(v) i->second.viewport=*v;
    }
}
void scissor(VkCommandBuffer cb,const VkRect2D* c) noexcept {
    std::scoped_lock guard(gate);
    if(auto i=state.recordings.find(cb);i!=state.recordings.end()) {
        i->second.scissor.reset();
        if(c) i->second.scissor=*c;
    }
}
void stencil(VkCommandBuffer cb,VkDynamicState which,VkStencilFaceFlags faces,uint32_t value) noexcept {
    std::scoped_lock guard(gate);
    if(auto it=state.recordings.find(cb);it!=state.recordings.end()) it->second.stencil.set(which,faces,value);
}
void bind(VkCommandBuffer cb,VkPipeline p) noexcept {
    std::unique_lock guard(gate);
    if(compiler) {
        const auto it=state.programs.find(p);
        if(it!=state.programs.end() && it->second.scheduled && !it->second.published) {
            auto job=compiler->jobs.find(p)->second;
            guard.unlock();
            job->run(true);
            guard.lock();
            const auto owner=compiler->jobs.find(p);
            if(owner!=compiler->jobs.end() && owner->second==job) {
                auto& prog=state.programs.find(p)->second;
                prog.alternate=job->result;
                prog.multiview.handle=job->both;
                prog.published=true;
            }
        }
    }
    if(auto i=state.recordings.find(cb);i!=state.recordings.end()) {
        const auto it=state.programs.find(p);
        i->second.p=it==state.programs.end() ? Program{} : it->second;
        i->second.velocityProgram=state.velocityPrograms.contains(p);
        i->second.depthProgram=state.rawDepthPrograms.contains(p);
    }
}
void motion_triangle(VkCommandBuffer cb) noexcept {
    if(!acquireGuides.load(std::memory_order_relaxed)) return;
    std::scoped_lock guard(gate);
    const auto i=state.recordings.find(cb);
    if(i==state.recordings.end() || (!i->second.velocityProgram && !i->second.depthProgram)) return;
    auto& r=i->second;
    auto f=Recorder::active.load();
    if(!f || !f->valid() || !r.viewport || !r.scissor) return;
    auto& v=*r.viewport;auto& c=*r.scissor;
    if(v.x!=0 || std::min(v.y,v.y+v.height)!=0 || v.width!=f->size.width ||
        std::abs(v.height)!=f->size.height || c.offset.x || c.offset.y ||
        c.extent.width!=f->size.width || c.extent.height!=f->size.height) return;
    if(r.motionDraw) r.motionAmbiguous=true;
    r.rawDraw=r.depthProgram;
    r.motionDraw=std::move(f);
}
void executed(VkCommandBuffer cb,std::span<const VkCommandBuffer> seconds) noexcept {
    std::scoped_lock guard(gate);
    auto& db=state.recordings;
    auto i=db.find(cb);
    if(i==db.end()) return;
    i->second.unset();
    for(auto h:seconds) if(auto j=db.find(h);j!=db.end()) {
        i->second.inherit(j->second.ticket,j->second.draws);
        i->second.wroteDepth|=j->second.wroteDepth;
        if(j->second.depthSign) i->second.depthSign=j->second.depthSign;
        if(j->second.motionDraw) {
            i->second.motionAmbiguous|=j->second.motionAmbiguous || bool(i->second.motionDraw);
            i->second.motionDraw=j->second.motionDraw;
            i->second.rawDraw=j->second.rawDraw;
        }
    }
}
void replaced(VkCommandBuffer cb,mv::Count n) noexcept {
    if(!n.passes) return;
    std::scoped_lock guard(gate);
    if(auto i=state.recordings.find(cb);i!=state.recordings.end()) {
        auto& c=i->second.replaced;
        c.passes+=n.passes;c.depth+=n.depth;c.opaque+=n.opaque;
    }
}
static void sample_guides(VkCommandBuffer cb,bool probing) {
    Ticket f;
    bool depth{};
    {
        std::scoped_lock guard(gate);
        auto i=state.recordings.find(cb);
        if(i==state.recordings.end()) return;
        auto& r=i->second;
        f=std::exchange(r.motionDraw,{});
        const bool ambiguous=std::exchange(r.motionAmbiguous,false);
        // Several partial geometry passes write D32/S8. Only the verified
        // full-size D32 copy feeds camera velocity, not the last writer.
        depth=std::exchange(r.rawDraw,false);
        if(!probing) r.wroteDepth=false;
        if(!r.oneTime || ambiguous || (depth ? bool(r.depthPlane) : bool(r.motionPlane))) return;
        if(!f || !f->valid() || (f->size.width&1u)) return;
    }
    auto& db=LayerState::instance().private_camera_resources();
    const auto target=db.stock_motion_target(cb,f->size,depth);
    if(!target) return;
    if(!(target->image.usage&VK_IMAGE_USAGE_TRANSFER_SRC_BIT) ||
       (target->image.usage&VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT)) {++f->guideUnsupported;return;}
    std::scoped_lock guard(gate);
    auto i=state.recordings.find(cb);
    if(i==state.recordings.end() || !f->valid()) return;
    auto& r=i->second;
    auto plane=state.guides.acquire(state.api,state.device,4ull*f->size.width*f->size.height,
                                   mv::ultraGuides.load() ? f->size : VkExtent2D{});
    if(!plane) {++f->guideBusy;return;}
    auto writer=std::make_shared<reconstruction::Writer>(plane);
    if(depth) {++f->depthCopies;r.depthPlane=writer;r.depthOwner=f;}
    else {++f->velocityCopies;r.motionPlane=writer;r.motionOwner=f;}
    GuidePool::snapshot(state.api,cb,target->image.image,f->size,plane->buffer,depth);
}
void sample_depth(VkCommandBuffer cb) noexcept try {
    const bool probing=Recorder::probing.load(std::memory_order_relaxed);
    if(acquireGuides.load(std::memory_order_relaxed)) sample_guides(cb,probing);
    if(!probing) return;
    auto& s=state;
    Ticket f;
    bool oneTime{};
    {
        std::scoped_lock guard(gate);
        const auto it=s.recordings.find(cb);
        if(it==s.recordings.end() || !std::exchange(it->second.wroteDepth,false)) return;
        f=it->second.ticket;
        oneTime=it->second.oneTime;
        if(!f || !f->guard.cut || f->pair%3 || f->sampled || !f->valid()) return;
    }
    // Do not hold the atlas mutex across a resource-ledger lookup.
    const auto tile=f->depthEye.read();
    if(tile.width<128 || tile.height<128) return;
    const auto z=LayerState::instance().private_camera_resources().stock_guard_depth(cb,{2*tile.width,tile.height});
    if(!z) return;
    std::unique_lock guard(gate);
    auto it=s.recordings.find(cb);
    if(it==s.recordings.end() || it->second.ticket!=f || it->second.slot>=0) return;
    const auto& image=z->image;
    const auto& desc=z->description;
    const bool ready=oneTime && (image.usage&VK_IMAGE_USAGE_TRANSFER_SRC_BIT) &&
        !(image.usage&VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT) &&
        desc.storeOp==VK_ATTACHMENT_STORE_OP_STORE && desc.finalLayout==VK_IMAGE_LAYOUT_GENERAL;
    if(s.guardNotes<4 || (ready && s.sampled%300==1 && s.lastNote!=s.sampled)) {
        ++s.guardNotes;
        s.lastNote=s.sampled;
        std::ostringstream msg;
        msg<<"Native depth guard: usable="<<ready<<" once="<<oneTime<<" usage="<<image.usage
           <<" store="<<desc.storeOp<<" final="<<desc.finalLayout<<" samples="<<s.sampled
           <<" accepted="<<s.accepted<<" radius="<<depth_guard.limit(Frame::Clock::now())
           <<" floorSamples="<<depth_guard.floorSamples.load()<<" floorConfirmed="<<depth_guard.floorConfirmed.load()
           <<" floorLifts="<<depth_guard.floorLifts.load();
        log::write(log::Level::Info,msg.str());
    }
    if(!ready) return;
    auto free=std::find(s.occupied.begin(),s.occupied.end(),false);
    if(free==s.occupied.end() || f->sampled.exchange(true)) return;
    *free=true;
    const auto slot=it->second.slot=int(free-s.occupied.begin());
    ++s.sampled;
    const VkDeviceSize base=State::base+slot*State::stride;
    const auto api=s.api; const auto stream=s.stream;
    guard.unlock();

    record_depth_copy(cb,image.image,tile,stream,base,api.CmdPipelineBarrier,api.CmdCopyImageToBuffer);
} catch(...) {}
void submitted(VkQueue queue,std::span<const VkSubmitInfo> info) noexcept {
    std::scoped_lock guard(gate);
    auto& db=state.recordings;
    for(auto& sub:info) for(unsigned n=0;n<sub.commandBufferCount;++n) {
        if(auto i=db.find(sub.pCommandBuffers[n]);i!=db.end()) {
            auto& rec=i->second;
            const auto id=reinterpret_cast<uintptr_t>(queue);
            if(rec.depthOwner && rec.depthPlane) {
                auto& f=*rec.depthOwner;
                if(f.fullDepth.exchange(rec.depthPlane->plane.load()) || f.velocityQueue) f.depthConflict=true;
                f.depthQueue=id;
                reconstruction::producers.submitted(rec.depthPlane,id);
                rec.depthOwner.reset();
            }
            if(rec.motionOwner && rec.motionPlane) {
                auto& f=*rec.motionOwner;
                if(f.velocity.exchange(rec.motionPlane->plane.load())) f.velocityConflict=true;
                f.velocityQueue=reinterpret_cast<uintptr_t>(queue);
                reconstruction::producers.submitted(rec.motionPlane,id);
                rec.motionOwner.reset();
            }
            if(!rec.ticket) continue;
            i->second.submitted=true;
            auto& frame=*i->second.ticket;
            if(rec.depthSign) {
                if(auto last=frame.worldSign.exchange(rec.depthSign);last && last!=rec.depthSign)
                    frame.depthConflict=true;
            }
            if(frame.graphics && frame.graphics!=id) frame.conflict=true;
            frame.graphics=id;
            frame.submitted+=i->second.draws;
            if(auto& n=i->second.replaced;n.passes) {
                frame.mvPasses+=n.passes;frame.mvDepth+=n.depth;frame.mvOpaque+=n.opaque;
            }
        }
    }
}
std::optional<Raster> resolve(VkCommandBuffer cb,const StockHudDraw* marker) noexcept try {
    auto f=Recorder::active.load();
    if(!f || !f->valid()) return {};
    std::unique_lock guard(gate);
    auto i=state.recordings.find(cb);
    if(i==state.recordings.end()) return {};
    auto& r=i->second;
    if((r.p.light==LightProgram::Marker)!=bool(marker)) return {};
    if(marker && (marker->pair!=f->pair || marker->eye || marker->kind!=StockHudKind::Marker ||
                  !f->color || !f->marker)) return {};
    if(!r.p.original || !r.viewport || !r.scissor) return {};
    auto tiles=split_scene(*r.viewport,*r.scissor,f->size,state.scenePercent);
    if(!tiles) {
        const auto& v=*r.viewport;
        if(state.missNotes<4 && r.p.depth &&
           ((state.scenePercent>100 && std::abs(v.height)>f->size.height) ||
            (v.width>=1280 && output::state.ready)) && std::abs(v.width/std::abs(v.height)-16.f/9.f)<.04f) {
            ++state.missNotes;
            std::ostringstream msg;
            msg<<"Native atlas skipped depth viewport "<<v.x<<':'<<v.y<<' '<<v.width<<'x'<<v.height
               <<" display="<<f->size.width<<'x'<<f->size.height<<" scenePercent="<<state.scenePercent;
            log::write(log::Level::Warning,msg.str());
        }
        return {};
    }
    auto rows=f->rows;
    std::optional<VkDeviceSize> left;
    const bool fullscreen=r.p.light==LightProgram::Reflection;
    if(marker) {
        left=state.row({{1,-1,0,0},{0,1,0,0}});
        if(!left) {++f->missed;return {};}
        rows=*f->marker;
        adjust_marker_tiles(*f,*tiles,rows,marker->limits);
    } else if(fullscreen) {
        // Both eyes sample depth and normals in full atlas coordinates.
        rows=f->probe;
    } else if(r.p.light==LightProgram::Billboard || r.p.light==LightProgram::Sprite) {
        left=state.row(f->particles[0]);
        if(!left) {++f->missed;return {};}
        rows=f->particles[1];
        ++f->billboards;
        if(r.p.light==LightProgram::Sprite) ++f->sprites;
    } else if(r.p.light==LightProgram::Flare) {
        // Screen-aligned light halo at infinity, no view-space translation.
        rows.x[3]=rows.y[3]=0;
        ++f->flares;
    }
    const auto offset=state.row(rows);
    if(!r.p.alternate || !offset || r.reserved) {++f->missed;return {};}
    r.inherit(f,1);
    if(f->conflict) return {};
    ++f->recorded;
    if(r.p.light==LightProgram::PortalMask) ++f->portalMasks;
    if(marker) {
        ++f->markers;
        if(!marker->prompt_mask) f->text_clips.add(stock_regions::Coverage::measure(f->size,*tiles,true));
    }
    if(r.p.color) ++f->color;
    if(r.p.depth) ++f->depth;
    if(r.p.light==LightProgram::None) {
        if(r.p.depth) {
            const auto& v=tiles->front().viewport;
            f->depthEye.observe(v);
            if(v.x==0 && std::min(v.y,v.y+v.height)==0 && v.minDepth==0 && v.maxDepth==1) {
                r.wroteDepth=true;
                if(v.width*2==f->size.width && std::abs(v.height)==f->size.height) r.depthSign=v.height<0 ? -1:1;
            }
        }
        if(r.p.color) f->colorEye.observe(tiles->front().viewport);
    }
    if(r.p.blend) ++f->alpha;
    if(r.p.blend && (r.p.light==LightProgram::Billboard || r.p.light==LightProgram::Sprite ||
       r.p.light==LightProgram::Flare) && !scissor_covers(*r.viewport,*r.scissor,true)) {
        const auto& v=tiles->front().viewport;
        if(v.x==0 && v.width*2==f->size.width && std::abs(v.height)==f->size.height &&
           std::min(v.y,v.y+v.height)==0)
            f->light_clips.add(stock_regions::Coverage::measure(f->size,*tiles,true));
    }
    if(r.p.cloth) ++f->cloth;
    Raster raster{cb,r.p.original,r.p.alternate,*r.viewport,*r.scissor,*tiles,*offset,left,f->schedule,fullscreen};
    raster.multiview=r.p.multiview;raster.stream=state.stream;
    if(r.p.light==LightProgram::PortalMask) {
        const auto writes=r.p.writer.bits(r.stencil);
        guard.unlock();
        const auto target=LayerState::instance().private_camera_resources().stock_color_target(cb);
        f->note_mask(target.depth);
        if(!scissor_covers(raster.v,raster.c,true)) {
            project_aperture(raster.v,raster.c,target.area,f->rows,f->maxInvW,raster.tiles);
            if(target.depth) expand_portal(raster.v,raster.c,target.area,f->clipDelta,*tiles,raster.tiles);
            f->remember_mask(target.depth,writes,raster.c,raster.tiles);
        }
    } else if(fullscreen) {
        // Never nest the atlas gate and the resource ledger. Copy dynamic
        // state before dropping the gate; a worker can rehash recordings.
        const auto portal=r.p.portal;
        const auto values=r.stencil;
        const bool aperture=portal.aperture(values);
        guard.unlock();
        const auto target=LayerState::instance().private_camera_resources().stock_color_target(cb);
        auto clip=reflection_clip(raster.v,raster.c,target.area,raster.tiles,
            aperture && target.generation ? &f->rows : nullptr,f->maxInvW);
        const bool linked=aperture && target.generation && target.depth &&
            target.depth!=UINT64_MAX && f->apertureDepth==target.depth;
        if(linked && (clip==ReflectionClip::Paired || clip==ReflectionClip::Projected) &&
           expand_portal(raster.v,raster.c,target.area,f->clipDelta,*tiles,raster.tiles))
            clip=ReflectionClip::Projected;
        const bool shared=linked && (clip==ReflectionClip::Paired || clip==ReflectionClip::Projected) &&
            f->match_mask(target.depth,portal.required_bits(values),raster.c,target.area,*tiles,raster.tiles);
        if(clip!=ReflectionClip::Full && single_display(stock_display_launch.load(std::memory_order_relaxed))) {
            // Include headset runs. Keep distinct outcomes and sample later
            // shots too: an opening reflection can predate the mirror by minutes.
            static std::atomic_uint clipNotes[6]{};
            const auto outcome=clip==ReflectionClip::Projected ? 0 : clip==ReflectionClip::Paired ? 1 : 2;
            auto& notes=clipNotes[outcome*2+unsigned(aperture)];
            const auto n=notes.fetch_add(1,std::memory_order_relaxed);
            if(n<4 || (n<36000 && n%1200==0)) {
                std::ostringstream note;
                note<<"Native reflection: pair="<<f->pair<<" target="<<target.generation
                    <<" projected="<<(clip==ReflectionClip::Projected)<<" aperture="<<aperture
                    <<" linkedMask="<<linked<<" sharedClip="<<shared<<" depth="<<target.depth
                    <<" verifiedClip="<<(clip!=ReflectionClip::Unverified)
                    <<" test="<<portal.compare<<':'<<values.mask[0].value_or(portal.mask)
                    <<':'<<values.ref[0].value_or(portal.ref)<<" invNear="<<f->maxInvW
                    <<" viewport="<<raster.v.x<<':'<<raster.v.y<<':'<<raster.v.width<<':'<<raster.v.height;
                const auto rect=[&](const VkRect2D& c) {
                    note<<c.offset.x<<':'<<c.offset.y<<':'<<c.extent.width<<':'<<c.extent.height;
                };
                note<<" original=";rect(raster.c);note<<" area=";rect(target.area);
                note<<" left=";rect(raster.tiles[0].scissor);note<<" right=";rect(raster.tiles[1].scissor);
                log::write(log::Level::Info,note.str());
            }
        }
        if(clip==ReflectionClip::Paired || clip==ReflectionClip::Projected) {
            if(linked && target.area.offset.x==0 && target.area.offset.y==0 &&
               target.area.extent.width==f->size.width && target.area.extent.height==f->size.height)
                f->reflection_regions.observe(f->size,raster.tiles,true);
            // Same fullscreen variant and probe constants, disjoint scissors.
            raster.left=raster.offset;
            raster.fullscreen=false;
        }
        f->observe_ibl(target.generation,clip);
    } else if(r.p.light==LightProgram::None && r.p.portal.compare==VK_COMPARE_OP_EQUAL &&
              !scissor_covers(raster.v,raster.c,true) && f->apertureDepth) {
        // The mirror's depth and material passes cannot stay at the flat
        // scissor while its mask and lighting move. Never borrow a mask
        // from another attachment or from another viewport on this frame.
        const auto bits=r.p.portal.required_bits(r.stencil);
        if(bits) {
            guard.unlock();
            const auto target=LayerState::instance().private_camera_resources().stock_color_target(cb);
            ++f->portalWorld;
            if(f->match_mask(target.depth,bits,raster.c,target.area,*tiles,raster.tiles))
                ++f->portalMatched;
        }
    }
    return raster;
} catch(...) {return {};}
void Raster::select(unsigned eye) const noexcept {
    auto& api=state.api;
    if(eye || left) {
        api.CmdBindPipeline(command,VK_PIPELINE_BIND_POINT_GRAPHICS,alternate);
        api.CmdBindVertexBuffers(command,vertexSlot,1,&state.stream,eye ? &offset : &*left);
    }
    if(fullscreen) return;
    api.CmdSetViewport(command,0,1,&tiles[eye].viewport);
    api.CmdSetScissor(command,0,1,&tiles[eye].scissor);
}
void Raster::restore() const noexcept {
    auto& api=state.api;
    api.CmdBindPipeline(command,VK_PIPELINE_BIND_POINT_GRAPHICS,original);
    api.CmdSetViewport(command,0,1,&v);
    api.CmdSetScissor(command,0,1,&c);
}
} // namespace detroitvr::atlas
