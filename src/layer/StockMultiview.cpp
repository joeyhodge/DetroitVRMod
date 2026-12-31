#include "layer/StockMultiview.hpp"
#include "layer/StockMultiviewCache.hpp"
#include "layer/StockMultiviewGuard.hpp"
#include "layer/LayerState.hpp"
#include "common/Log.hpp"
#include "common/MultiviewSupport.hpp"
#include "common/StockReconstruction.hpp"
#include "common/StockNativeTiming.hpp"

#include <array>
#include <chrono>
#include <cstring>
#include <memory>
#include <mutex>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

namespace detroitvr::mv {
void Request::prepare(VkInstance instance,PFN_vkGetInstanceProcAddr get,VkPhysicalDevice gpu,
                      uint32_t api,VkDeviceCreateInfo& create,uint32_t selectedHeight) noexcept try {
    const auto read=[](const wchar_t* key) {
        wchar_t value[1024]{};
        const auto n=GetEnvironmentVariableW(key,value,DWORD(std::size(value)));
        return n<std::size(value) ? std::wstring(value,n) : std::wstring(L"invalid");
    };
    const auto selected=trial(stock_display_launch.load(std::memory_order_acquire),read);
    if(selected==Trial::Off) return;
    scope=selected;
    mode=1;
    const bool fidelity=read(L"DETROITVR_FIDELITYFX")==L"1";
    largeGuides=selected==Trial::UltraPlus && fidelity;
    quality=selected>=Trial::Wide || fidelity;
    if(!matches_output(scope,selectedHeight)) {reason="requested output not selected";return;}
    Support caps;
    reason=probe(instance,get,gpu,api,caps);
    if(reason) return;
    if(largeGuides && caps.storageRange<3*reconstruction::ultra_plane) {
        reason="storage buffer range too small for Ultra+ guides";
        return;
    }
    bool present=false,on=false,viewport=true,hasCondition=false;
    const VkPhysicalDeviceFeatures* core=create.pEnabledFeatures;
    std::ostringstream chain;
    for(auto* n=static_cast<const VkBaseInStructure*>(create.pNext);n;n=n->pNext) {
        chain<<':'<<n->sType;
        if(n->sType==VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CONDITIONAL_RENDERING_FEATURES_EXT) hasCondition=true;
        if(n->sType==VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2)
            core=&reinterpret_cast<const VkPhysicalDeviceFeatures2*>(n)->features;
        if(n->sType==VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTIVIEW_FEATURES) {
            present=true;on=reinterpret_cast<const VkPhysicalDeviceMultiviewFeatures*>(n)->multiview;
        }
        if(n->sType==VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES) {
            present=true;on=reinterpret_cast<const VkPhysicalDeviceVulkan11Features*>(n)->multiview;
        }
        if(n->sType==VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES) {
            auto f=reinterpret_cast<const VkPhysicalDeviceVulkan12Features*>(n);
            viewport=f->shaderOutputViewportIndex && f->shaderOutputLayer;
        }
    }
    std::ostringstream msg;
    msg<<"Native MV: supported="<<caps.multiview<<" views="<<caps.views
       <<" maxInstance="<<caps.maxInstance<<" chain="<<present<<" original="<<on
       <<" viewportSupport="<<caps.multiViewport<<" enabled="<<(core && core->multiViewport)
       <<" direct="<<bool(create.pEnabledFeatures)<<" pNext"<<chain.str();
    for(unsigned j=0;j<create.queueCreateInfoCount;++j)
        msg<<" family="<<create.pQueueCreateInfos[j].queueFamilyIndex<<":"<<create.pQueueCreateInfos[j].queueCount;
    log::write(log::Level::Info,msg.str());
    if(selected==Trial::Audit) return;
    if(present && !on) {reason="game disabled Vulkan multiview";return;}
    if(!viewport || !core || !core->multiViewport) {reason="game viewport features not enabled";return;}
    // ViewportIndex in the vertex stage keeps the original pixel shader in
    // packed screen coordinates. Never edit an engine-owned feature chain.
    if(caps.budget) budgetQuery=reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties2>(
        get(instance,"vkGetPhysicalDeviceMemoryProperties2"));
    if(quality && !budgetQuery) {reason="quality trial needs a Vulkan memory budget";return;}
    constexpr auto name=VK_EXT_SHADER_VIEWPORT_INDEX_LAYER_EXTENSION_NAME;
    auto queues=reinterpret_cast<PFN_vkGetPhysicalDeviceQueueFamilyProperties>(
        get(instance,"vkGetPhysicalDeviceQueueFamilyProperties"));
    reason="incompatible graphics queue family";
    if(!queues) return;
    uint32_t families{};
    queues(gpu,&families,nullptr);
    if(!families) return;
    std::vector<VkQueueFamilyProperties> types(families);
    queues(gpu,&families,types.data());
    // Scratch and guard buffers are exclusive. An idle lease can change
    // queues within a family but cannot silently cross queue families.
    uint32_t graphics=VK_QUEUE_FAMILY_IGNORED;
    for(unsigned j=0;j<create.queueCreateInfoCount;++j) {
        const auto f=create.pQueueCreateInfos[j].queueFamilyIndex;
        if(f>=families) return;
        if(!(types[f].queueFlags&VK_QUEUE_GRAPHICS_BIT)) continue;
        if(graphics!=VK_QUEUE_FAMILY_IGNORED && graphics!=f) return;
        graphics=f;
    }
    if(graphics==VK_QUEUE_FAMILY_IGNORED) return;
    if((types[graphics].queueFlags&VK_QUEUE_COMPUTE_BIT) && caps.conditional) {
        auto readFeatures=reinterpret_cast<PFN_vkGetPhysicalDeviceFeatures2>(get(instance,"vkGetPhysicalDeviceFeatures2"));
        auto& condition=this->chain.condition;
        VkPhysicalDeviceFeatures2 query{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,&condition};
        if(readFeatures) readFeatures(gpu,&query);
        indirect=condition.conditionalRendering && condition.inheritedConditionalRendering;
    }
    for(unsigned i=0;i<create.enabledExtensionCount;++i) extensions.push_back(create.ppEnabledExtensionNames[i]);
    if(std::none_of(extensions.begin(),extensions.end(),[&](auto n){return std::string_view(n)==name;}))
        extensions.push_back(name);
    const void* next=indirect?this->chain.link(create.pNext,hasCondition):nullptr;
    indirect=next!=nullptr;
    if(indirect) {
        constexpr auto ext=VK_EXT_CONDITIONAL_RENDERING_EXTENSION_NAME;
        if(std::none_of(extensions.begin(),extensions.end(),[&](auto n){return std::string_view(n)==ext;}))
            extensions.push_back(ext);
        create.pNext=next;
    }
    create.ppEnabledExtensionNames=extensions.data();create.enabledExtensionCount=uint32_t(extensions.size());
    if(!present) {
        features.pNext=const_cast<void*>(create.pNext);
        features.multiview=VK_TRUE;
        create.pNext=&features;
    }
    mode=2;
    reason=nullptr;
    maxInstance=caps.maxInstance;
} catch(...) {reason="multiview preparation failed";}
namespace {
struct Framebuffer {
    uint32_t width{},height{},count{};
    std::array<VkImageView,Max> views{};
};
#define MV_CALLS(X) X(CreateRenderPass) X(DestroyRenderPass) X(CreateFramebuffer) X(DestroyFramebuffer) \
    X(CreateImage) X(DestroyImage) X(CreateImageView) X(DestroyImageView) X(BindImageMemory) \
    X(GetImageMemoryRequirements) X(AllocateMemory) X(FreeMemory) X(CmdPipelineBarrier) X(CmdCopyImage) \
    X(CmdBeginRenderPass) X(CmdEndRenderPass) X(CmdBindPipeline) X(CmdSetViewport) X(CmdSetScissor) \
    X(CmdSetDepthBias) X(CmdSetStencilReference) X(CmdSetStencilWriteMask) X(CmdSetStencilCompareMask) \
    X(CmdSetBlendConstants) X(CmdBindVertexBuffers) X(CmdBindIndexBuffer) X(CmdBindDescriptorSets) \
    X(CmdDrawIndexed) X(CmdExecuteCommands)
struct Api {
#define DECLARE(n) PFN_vk##n n{};
    MV_CALLS(DECLARE)
    DVR_MV_GUARD_CALLS(DECLARE)
    DECLARE(CmdBeginConditionalRenderingEXT)
    DECLARE(CmdEndConditionalRenderingEXT)
#undef DECLARE
    bool load(const DeviceState& dev) noexcept {
#define LOAD(n) n=reinterpret_cast<PFN_vk##n>(dev.next_get_device_proc_addr(dev.device,"vk" #n));if(!n) return false;
        MV_CALLS(LOAD)
        return true;
    }
    bool loadGuard(const DeviceState& dev) noexcept {
        DVR_MV_GUARD_CALLS(LOAD)
        LOAD(CmdBeginConditionalRenderingEXT)
        LOAD(CmdEndConditionalRenderingEXT)
#undef LOAD
        return true;
    }
};
#undef MV_CALLS
constexpr unsigned Slots=8;
constexpr unsigned bits(VkDynamicState s) {return 1u<<unsigned(s);}
struct Draw {
    Program program{};
    VkPipelineLayout layout{};
    VkBuffer index{},stream{};
    VkIndexType type{};
    VkDeviceSize indexOffset{},row{};
    VkViewport viewports[2]{};
    VkRect2D clips[2]{};
    VkBuffer vertex[Slots]{};
    VkDeviceSize offsets[Slots]{};
    uint32_t mask{},setCount{},dynamicCount{},ready{};
    VkDescriptorSet descriptors[4]{};
    uint32_t offsetsUBO[16]{};
    VkStencilFaceFlags faces[3]{};
    uint32_t stencils[3][2]{};
    float depth[3]{},blend[4]{};
    Indexed args{};

    unsigned record(const Api& a,VkCommandBuffer cmd,VkBuffer checked,VkDeviceSize& cursor,
                const Draw* previous) const noexcept {
        // Only reuse state inside one uninterrupted inline recording.
        // Pipeline changes can invalidate previously dynamic state.
        const auto* prev=previous && previous->program.handle==program.handle ? previous : nullptr;
        if(!prev) a.CmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,program.handle);
        if(!prev || std::memcmp(viewports,prev->viewports,sizeof viewports))
            a.CmdSetViewport(cmd,0,2,viewports);
        if(!prev || std::memcmp(clips,prev->clips,sizeof clips))
            a.CmdSetScissor(cmd,0,2,clips);
        if((program.dynamic&bits(VK_DYNAMIC_STATE_DEPTH_BIAS)) &&
           (!prev || std::memcmp(depth,prev->depth,sizeof depth)))
            a.CmdSetDepthBias(cmd,depth[0],depth[1],depth[2]);
        if((program.dynamic&bits(VK_DYNAMIC_STATE_BLEND_CONSTANTS)) &&
           (!prev || std::memcmp(blend,prev->blend,sizeof blend))) a.CmdSetBlendConstants(cmd,blend);
        for(unsigned i=0;i<3;++i) {
            if(!(program.dynamic&bits(VkDynamicState(VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK+i)))) continue;
            const auto set=i==0?a.CmdSetStencilCompareMask:i==1?a.CmdSetStencilWriteMask:a.CmdSetStencilReference;
            for(unsigned face=0;face<2;++face)
                if(!prev || stencils[i][face]!=prev->stencils[i][face]) set(cmd,1u<<face,stencils[i][face]);
        }
        // A pipeline switch is not a buffer bind. Only inherit vertex slots
        // actually bound by the prior draw, never unused entries in a tape.
        const auto changed=[&](unsigned b) {
            const auto bit=1u<<b;
            return (program.vertices&bit) && (!previous || !(previous->program.vertices&bit) ||
                vertex[b]!=previous->vertex[b] || offsets[b]!=previous->offsets[b]);
        };
        for(unsigned b=0;b<Slots;) {
            if(!changed(b)) {++b;continue;}
            const unsigned first=b++;
            while(b<Slots && changed(b)) ++b;
            a.CmdBindVertexBuffers(cmd,first,b-first,vertex+first,offsets+first);
        }
        const bool bindStream=!previous || stream!=previous->stream || row!=previous->row;
        if(bindStream) a.CmdBindVertexBuffers(cmd,15,1,&stream,&row);
        const bool bindSets=!previous || layout!=previous->layout || setCount!=previous->setCount ||
           dynamicCount!=previous->dynamicCount ||
           !std::equal(descriptors,descriptors+setCount,previous->descriptors) ||
           !std::equal(offsetsUBO,offsetsUBO+dynamicCount,previous->offsetsUBO);
        if(bindSets)
            a.CmdBindDescriptorSets(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,layout,0,setCount,descriptors,dynamicCount,offsetsUBO);
        const bool bindIndex=!previous || index!=previous->index || indexOffset!=previous->indexOffset || type!=previous->type;
        if(bindIndex)
            a.CmdBindIndexBuffer(cmd,index,indexOffset,type);
        if(args.indirect) {
            a.CmdDrawIndexedIndirect(cmd,checked,cursor,args.count,uint32_t(IndirectInputs::stride));
            cursor+=args.count*IndirectInputs::stride;
        } else a.CmdDrawIndexed(cmd,args.count,args.instances,args.first,args.base,args.start);
        return previous && !prev ? unsigned(!bindSets)+unsigned(!bindIndex)+unsigned(!bindStream) : 0u;
    }
};
struct Tape {
    Pass shape{};
    VkFramebuffer framebuffer{};
    uint32_t epoch{};
    uint64_t schedule{};
    Draw bindings{};
    std::vector<Draw> draws;
    bool valid{true},sealed{},conditional{};
    const char* failure{"unsupported command"};
    void reject(const char* reason) noexcept {valid=false;failure=reason;}
};
struct GuardLease {
    VkCommandBuffer owner{};
    uint32_t epoch{};
    GuardBuffer guard{};
};
struct CachedPass {
    Pass shape{};
    VkRenderPass pass{};
};
struct Pending {
    Pass pass{};
    uint32_t epoch{};
    bool compact{};
    VkRenderPass original{};
    VkFramebuffer framebuffer{};
    Targets targets{};
    IndirectInputs input;
    GuardBuffer* guard{};
    std::vector<VkCommandBuffer> commands;
    std::vector<std::shared_ptr<const Tape>> batches;
};
struct State {
    VkDevice device{};
    Api api{};
    VkPhysicalDeviceMemoryProperties props{};
    bool indirect{};
    bool quality{},largeGuides{},suspended{};
    Trial scope{};
    GuardPipeline pipeline{};
    std::array<GuardLease,GuardPipeline::maxOwners> guards{};
    RecordingOwners owners;
    std::unordered_map<VkBuffer,VkDeviceSize> readable;
    uint32_t passed{},rerouted{};
    uint32_t maxInstance{},accepted{},refused{},notes{};
    uint64_t savedAttachments{},wideBatches{};
    uint64_t multiSource{},repacked{};
    uint64_t boundedCopies{},copyBypass{},avoidedWeight{},depthBatches{},opaqueBatches{};
    uint64_t compactBatches{},compactBytes{},compactHeld{},crossPipelineSaved{},compactSeconds{};
    CompactBudget compact{};
    unsigned samples{};
    TargetCache cache;
    CacheBudget budget;
    QualityGovernor governor;
    uint32_t epochPassed{},epochAccepted{};
    bool announceConfirmation{};
    PFN_vkGetPhysicalDeviceMemoryProperties2 budgetQuery{};
    VkPhysicalDevice gpu{};
    std::chrono::steady_clock::time_point nextBudget{};
    unsigned promotions{},trims{};
    bool cooling() const noexcept {return quality && governor.paused();}
    VkDeviceSize ceiling() const noexcept {
        return quality && governor.limit<CacheBudget::base ? governor.limit : budget.ceiling;
    }
    void suspend(const char* reason) noexcept {
        // Never discard a deferred batch. resize() drops only idle images;
        // retire() frees the remainder when each recording is really over.
        suspended=true;
        ultraGuides=false;
        status=Status::Fallback;
        cache.resize(api,0);
        try {
            std::ostringstream msg;
            msg<<"Native MV: using regular Native: "<<reason<<" (freeMiB="<<(budget.headroom>>20)
               <<" pinnedMiB="<<(cache.used>>20)<<")";
            log::write(log::Level::Info,msg.str());
        } catch(...) {}
    }
    void update_budget(std::chrono::steady_clock::time_point now,bool startup=false) noexcept {
        if(suspended || !budgetQuery || now<nextBudget) return;
        nextBudget=now+std::chrono::seconds(quality ? 1 : 2);
        VkPhysicalDeviceMemoryBudgetPropertiesEXT b{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT};
        VkPhysicalDeviceMemoryProperties2 m{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2,&b};
        budgetQuery(gpu,&m);
        const auto previous=ceiling();
        const auto prior=governor.limit;
        budget.sample(m.memoryProperties,b);
        if(quality) budget.constrain_growth(cache.used,largeGuides);
        if(quality && (budget.heap==UINT32_MAX || !b.heapBudget[budget.heap] ||
           !governor.sample(budget,cache.used,largeGuides,now))) return suspend("unavailable or changed local heap");
        if(startup && quality && !budget.fits_quality(0,largeGuides)) return suspend("insufficient startup VRAM");
        if(ceiling()>previous) pressure.entries={};
        if(cache.capacity()>ceiling()) ++trims;
        cache.resize(api,std::min(ceiling(),std::max(cache.capacity(),CacheBudget::base)));
        if(!quality || prior==governor.limit) return;
        if(cooling()) {
            // Forget admission, not leases or pending executes. A recording
            // spanning this pause can finish but cannot start another batch.
            primaries.clear();
            announceConfirmation=false;
            ultraGuides=false;
            status=Status::Cooling;
        } else if(!prior) {
            epochAccepted=epochPassed=0;
            ultraGuides=largeGuides;
            status=Status::Armed;
        }
        try {
            std::ostringstream msg;
            msg<<"Native MV: "<<(cooling() ? "VRAM pause; regular Native" :
                !prior ? "paired geometry resumed" : "adjusted scratch limit")
               <<" epoch="<<governor.epoch<<" freeMiB="<<(budget.headroom>>20)
               <<" cacheMiB="<<(cache.used>>20)<<" limitMiB="<<(cache.capacity()>>20)
               <<" reserveMiB="<<(CacheBudget::reserve(largeGuides)>>20);
            log::write(log::Level::Info,msg.str());
        } catch(...) {}
    }
    ColorPressure pressure;
    std::vector<CachedPass> privatePasses;
    std::chrono::steady_clock::time_point retry{};
    uint32_t maxAttachUs{},maxRecordUs{};
    std::unordered_map<VkCommandBuffer,std::shared_ptr<Tape>> tapes;
    std::unordered_map<VkCommandBuffer,const char*> skipped;
    std::unordered_map<VkCommandBuffer,Pending> pending;
    std::unordered_set<VkCommandBuffer> primaries;
    std::unordered_map<VkImage,VkImageCreateInfo> images;
    std::unordered_map<VkImageView,VkImageViewCreateInfo> views;
    std::unordered_map<VkFramebuffer,Framebuffer> frames;
    std::unordered_map<VkRenderPass,Pass> passes;
    std::unordered_set<VkRenderPass> noted;
};
std::mutex gate;
State state;
constexpr unsigned maxDraws=8192;
VkRenderPass get_pass(const Pass& p) {
    auto& s=state;
    for(auto& e:s.privatePasses) if(p.compatible(e.shape)) return e.pass;
    if(s.privatePasses.size()>=16) return {};
    // The audited game passes LOAD and STORE every active attachment.
    // Pipeline-only passes may use different ops but remain compatible.
    auto canonical=p;
    for(unsigned j=0;j<p.count;++j) {
        auto& d=canonical.items[j];
        d.loadOp=VK_ATTACHMENT_LOAD_OP_LOAD;
        d.storeOp=VK_ATTACHMENT_STORE_OP_STORE;
        d.stencilLoadOp=j==p.z?VK_ATTACHMENT_LOAD_OP_LOAD:VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        d.stencilStoreOp=j==p.z?VK_ATTACHMENT_STORE_OP_STORE:VK_ATTACHMENT_STORE_OP_DONT_CARE;
    }
    s.privatePasses.push_back({canonical,{}});
    return s.privatePasses.back().pass=create_pass(s.api,s.device,canonical);
}
// The application has guaranteed that this recording is no longer pending.
void retire(VkCommandBuffer cb,bool primary) noexcept {
    state.skipped.erase(cb);
    if(!primary) {state.tapes.erase(cb);return;}
    state.primaries.erase(cb);
    state.pending.erase(cb);
    state.cache.retire(cb);
    if(state.cache.used>state.cache.capacity()) state.cache.resize(state.api,state.cache.capacity());
    for(auto& lease:state.guards) if(lease.owner==cb) {
        auto& g=lease.guard;
        for(unsigned j=0;j<g.slots;++j) {
            if(g.verdicts[j]==0) {
                ++state.passed;
                if(!state.suspended && !state.cooling() && lease.epoch==state.governor.epoch &&
                   ++state.epochPassed==1) {
                    status.store(Status::Confirmed,std::memory_order_relaxed);
                    state.announceConfirmation=true;
                }
            }
            if(g.verdicts[j]==1) ++state.rerouted;
        }
        g.slots=0;
        lease.owner={};
        break;
    }
}
GuardBuffer* guard_for(VkCommandBuffer cb,bool residentOnly) noexcept {
    GuardLease* free{};
    for(auto& l:state.guards) {
        if(l.owner==cb) return &l.guard;
        if(!l.owner && !free && (!residentOnly || l.guard.set)) free=&l;
    }
    if(!free) return nullptr;
    auto& g=free->guard;
    if(!g.set && !g.create(state.api,state.device,state.props,state.pipeline)) {
        g.release(state.api,state.device);
        state.retry=std::chrono::steady_clock::now()+std::chrono::seconds(1);
        return nullptr;
    }
    free->owner=cb;
    free->epoch=state.governor.epoch;
    return &g;
}
bool eligible(VkCommandBuffer cb,const VkRenderPassBeginInfo& b,const Framebuffer& f,const Pass& p,Pending& pending) {
    if(!p.eligible() || b.pNext || b.renderArea.offset.x || b.renderArea.offset.y ||
       !within_extent(state.scope,f.width,f.height) || f.width!=b.renderArea.extent.width || f.height!=b.renderArea.extent.height ||
       f.count!=p.count || p.depth.layout!=VK_IMAGE_LAYOUT_GENERAL) return false;
    pending.framebuffer=b.framebuffer;pending.pass=p;pending.original=b.renderPass;
    pending.epoch=state.governor.epoch;
    auto& t=pending.targets;
    t.pass=p;t.size=b.renderArea.extent;
    for(unsigned k=0;k<p.count;++k) {
        const auto& a=p.items[k];
        const auto v=state.views.find(f.views[k]);
        if(v==state.views.end() || v->second.viewType!=VK_IMAGE_VIEW_TYPE_2D || v->second.format!=a.format) return false;
        const auto image=state.images.find(v->second.image);
        if(image==state.images.end()) return false;
        const auto& i=image->second;
        const auto& r=v->second.subresourceRange;
        if(r.baseArrayLayer || r.baseMipLevel || r.levelCount!=1 || r.layerCount!=1 ||
           r.aspectMask!=(k==p.z?DepthStencil:VK_IMAGE_ASPECT_COLOR_BIT) || i.arrayLayers!=1 ||
           i.format!=a.format || i.extent.width!=f.width || i.extent.height!=f.height ||
           i.samples!=VK_SAMPLE_COUNT_1_BIT || i.tiling!=VK_IMAGE_TILING_OPTIMAL ||
           (i.flags&~(VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT|VK_IMAGE_CREATE_ALIAS_BIT)) ||
           !(i.usage&VK_IMAGE_USAGE_TRANSFER_SRC_BIT) || !(i.usage&VK_IMAGE_USAGE_TRANSFER_DST_BIT) ||
           a.loadOp!=VK_ATTACHMENT_LOAD_OP_LOAD || a.storeOp!=VK_ATTACHMENT_STORE_OP_STORE ||
           (k==p.z && (a.stencilLoadOp!=VK_ATTACHMENT_LOAD_OP_LOAD || a.stencilStoreOp!=VK_ATTACHMENT_STORE_OP_STORE)) ||
           a.initialLayout!=a.finalLayout ||
           (a.finalLayout!=VK_IMAGE_LAYOUT_GENERAL && (k==p.z || a.finalLayout!=VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL))) return false;
        t.originals[k]=v->second.image;
        for(unsigned j=0;j<k;++j) if(t.originals[j]==t.originals[k]) return false;
    }
    return true;
}
void note(const char* event,unsigned draws=0) noexcept try {
    auto& s=state;
    if(s.notes++>=40 && s.notes%1200!=0 && !s.announceConfirmation) return;
    s.announceConfirmation=false;
    std::ostringstream msg;
    msg<<"Native MV batch: "<<event<<" draws="<<draws<<" cacheMiB="<<(s.cache.used>>20)
       <<" limitMiB="<<(s.cache.capacity()>>20)<<" ceilingMiB="<<(s.ceiling()>>20)
       <<" headroomMiB="<<(s.budget.headroom>>20)<<" grow="<<s.promotions<<" trim="<<s.trims
       <<" accepted="<<s.accepted<<" refused="<<s.refused<<" cap="<<s.cache.pressure
       <<" keptPacked="<<s.savedAttachments<<" wideBatches="<<s.wideBatches
       <<" multiSource="<<s.multiSource<<" repacked="<<s.repacked
       <<" stablePacked="<<s.pressure.bypasses
       <<" frameHits="<<s.cache.frameHits<<" clipped="<<s.boundedCopies<<" copyBypass="<<s.copyBypass
       <<" bypassMiB="<<(s.avoidedWeight>>20)<<" depthBatches="<<s.depthBatches<<" opaqueBatches="<<s.opaqueBatches
       <<" compact="<<s.compactBatches<<" compactMiB="<<(s.compactBytes>>20)<<" compactHeld="<<s.compactHeld
       <<" crossPipelineSaved="<<s.crossPipelineSaved<<" compactSeconds="<<s.compactSeconds
       <<" hits="<<s.cache.hits<<" allocations="<<s.cache.allocations<<" evictions="<<s.cache.evictions
       <<" cacheErrors="<<s.cache.failures<<" peakMiB="<<(s.cache.peak>>20)
       <<" maxAttachUs="<<s.maxAttachUs<<" maxRecordUs="<<s.maxRecordUs
       <<" gpuOk="<<s.passed<<" gpuFallback="<<s.rerouted
       <<" epoch="<<s.governor.epoch<<" epochOk="<<s.epochPassed<<" epochAccepted="<<s.epochAccepted
       <<" cooling="<<s.cooling()
       <<" poolCap="<<s.owners.refused
       <<" buffers="<<s.primaries.size()<<":"<<s.tapes.size()<<":"<<s.skipped.size();
    log::write(log::Level::Info,msg.str());
} catch(...) {}
template<class Body> void edit(VkCommandBuffer cb,Body body) noexcept {
    if(!accepting()) return;
    std::scoped_lock lock(gate);
    auto it=state.tapes.find(cb);
    if(it==state.tapes.end() || !it->second->valid || it->second->sealed) return;
    try {body(*it->second);} catch(...) {it->second->valid=false;}
}
}
void open(const DeviceState& dev,const Request& request) noexcept {
    if(!request.mode) return;
    std::scoped_lock lock(gate);
    if(state.device) return;
    state.device=dev.device;state.props=dev.memory_properties;state.maxInstance=request.maxInstance;
    state.gpu=dev.physical_device;state.budgetQuery=request.budgetQuery;
    state.scope=request.scope;
    state.quality=request.quality;
    state.largeGuides=request.largeGuides;
    if(state.scope==Trial::Audit) {
        mode=1;
        status=Status::Audit;
        log::write(log::Level::Info,"Native MV: audit only; original Native renderer");
        return;
    }
    if(request.mode!=2 || !state.api.load(dev)) {
        status=Status::Fallback;
        const auto why=request.reason ? request.reason : "missing device entry points";
        try {log::write(log::Level::Info,std::string("Native MV: using regular Native: ")+why);} catch(...) {}
        return;
    }
    if(state.quality) {
        state.update_budget(std::chrono::steady_clock::now(),true);
        if(state.suspended) return;
    }
    try {
        std::ostringstream msg;
        msg<<"Native MV: packed target=";
        if(auto height=output_height(state.scope)) msg<<height*16/9<<"x"<<height;
        else msg<<(state.scope==Trial::Desktop ? "Desktop" : "Simulator");
        msg<<" qualityGuard="<<state.quality<<" ultraGuides="<<state.largeGuides;
        log::write(log::Level::Info,msg.str());
    } catch(...) {}
    mode=2;
    ultraGuides=state.largeGuides;
    status=Status::Armed;
    state.indirect=enabled() && request.indirect && state.api.loadGuard(dev) &&
                   state.pipeline.create(state.api,dev.device);
    if(enabled()) log::write(log::Level::Info,state.indirect?
        "Native MV: indirect GPU guard ready":"Native MV: direct only");
    log::write(log::Level::Info,"Native MV: paired geometry armed");
}
void close(VkDevice device) noexcept {
    std::scoped_lock lock(gate);
    if(state.device!=device) return;
    mode=0;
    ultraGuides=false;
    status=Status::Off;
    state.pipeline.release(state.api,device);
    for(auto& lease:state.guards) lease.guard.release(state.api,device);
    state.cache.release(state.api);
    for(auto& rp:state.privatePasses) if(rp.pass) state.api.DestroyRenderPass(device,rp.pass,nullptr);
    state=State{};
}
void buffer(VkDevice dev,VkBuffer h,const VkBufferCreateInfo* info) noexcept try {
    std::scoped_lock lock(gate);
    if(state.device!=dev) return;
    state.readable.erase(h);
    if(!info || !(info->usage&VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT)) return;
    if(state.readable.size()<4) {
        std::ostringstream msg;
        msg<<"Native MV input: bytes="<<info->size<<" usage="<<info->usage<<" flags="<<info->flags;
        log::write(log::Level::Info,msg.str());
    }
    if(!info->flags && (info->usage&VK_BUFFER_USAGE_TRANSFER_SRC_BIT))
        state.readable.emplace(h,info->size);
} catch(...) {}
void image(VkDevice dev,VkImage h,const VkImageCreateInfo* info) noexcept try {
    std::scoped_lock lock(gate);
    if(dev!=state.device) return;
    state.images.erase(h);
    if(!info || info->imageType!=VK_IMAGE_TYPE_2D ||
       !(info->usage&(VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT))) return;
    auto i=*info;
    i.pQueueFamilyIndices=nullptr;i.pNext=nullptr;
    state.images.emplace(h,i);
} catch(...) {}
void view(VkDevice dev,VkImageView h,const VkImageViewCreateInfo* info) noexcept try {
    std::scoped_lock lock(gate);
    if(dev!=state.device) return;
    state.views.erase(h);
    if(!info || !state.images.contains(info->image)) return;
    auto v=*info;v.pNext=nullptr;
    state.views.emplace(h,v);
} catch(...) {}
void framebuffer(VkDevice dev,VkFramebuffer h,const VkFramebufferCreateInfo* info) noexcept try {
    std::scoped_lock lock(gate);
    if(dev!=state.device) return;
    state.frames.erase(h);
    if(!info || info->flags || info->layers!=1 || !info->pAttachments || info->attachmentCount>Max) return;
    Framebuffer f{info->width,info->height,info->attachmentCount};
    std::copy_n(info->pAttachments,f.count,f.views.begin());
    state.frames.emplace(h,f);
} catch(...) {}
void pass(VkDevice dev,VkRenderPass h,const VkRenderPassCreateInfo* p) noexcept try {
    std::scoped_lock lock(gate);
    if(dev!=state.device) return;
    state.passes.erase(h);
    if(!p || p->subpassCount!=1 || !p->pSubpasses || !p->pAttachments || p->attachmentCount>Max) return;
    auto& s=p->pSubpasses[0];
    auto z=s.pDepthStencilAttachment;
    if(!z || z->attachment>=p->attachmentCount ||
       p->pAttachments[z->attachment].format!=VK_FORMAT_D32_SFLOAT_S8_UINT || s.colorAttachmentCount>=Max) return;
    Pass r{p->attachmentCount,z->attachment,s.colorAttachmentCount};
    r.depth=*z;
    std::copy_n(p->pAttachments,r.count,r.items.begin());
    if(r.colors) std::copy_n(s.pColorAttachments,r.colors,r.refs.begin());
    r.simple=!p->pNext && !p->flags && !s.flags && !s.inputAttachmentCount && !s.preserveAttachmentCount &&
             !s.pResolveAttachments && s.colorAttachmentCount+1==p->attachmentCount;
    state.passes.emplace(h,r);
} catch(...) {}
void inspect(VkCommandBuffer cb,const VkRenderPassBeginInfo& b,VkSubpassContents contents) noexcept try {
    if(contents!=VK_SUBPASS_CONTENTS_SECONDARY_COMMAND_BUFFERS || b.renderArea.extent.width<960) return;
    std::unique_lock lock(gate);
    auto p=state.passes.find(b.renderPass);
    auto f=state.frames.find(b.framebuffer);
    if(p==state.passes.end()) return;
    // defer() cannot run while paused. Poll on matching world passes
    // only, without a new thread, allocation or wait on the game queue.
    if(state.cooling()) {
        if(!state.suspended && p->second.eligible() && f!=state.frames.end() &&
           within_extent(state.scope,f->second.width,f->second.height))
            state.update_budget(std::chrono::steady_clock::now());
        return;
    }
    if(enabled() && !state.suspended && f!=state.frames.end() && state.primaries.contains(cb)) {
        Pending candidate;
        if(eligible(cb,b,f->second,p->second,candidate)) state.pending.insert_or_assign(cb,std::move(candidate));
    }
    if(state.noted.size()>=40 || !state.noted.insert(b.renderPass).second) return;
    auto& r=p->second;
    std::ostringstream o;
    o<<"Native MV pass: "<<b.renderArea.extent.width<<'x'<<b.renderArea.extent.height
     <<" primary="<<state.primaries.contains(cb)<<" eligible="<<state.pending.contains(cb)
     <<" simple="<<r.simple<<" chain="<<bool(b.pNext)<<" z="<<r.z<<":"<<r.depth.layout<<" colors="<<r.colors;
    for(unsigned a=0;a<r.count;++a) {
        auto& x=r.items[a];
        o<<" ["<<x.format<<" ops="<<x.loadOp<<x.storeOp<<x.stencilLoadOp<<x.stencilStoreOp
         <<" layouts="<<x.initialLayout<<":"<<x.finalLayout;
        if(f!=state.frames.end()) if(auto v=state.views.find(f->second.views[a]);v!=state.views.end()) {
            auto& sub=v->second.subresourceRange;
            o<<" view="<<v->second.format<<":"<<sub.aspectMask<<":"<<sub.baseMipLevel;
            if(auto i=state.images.find(v->second.image);i!=state.images.end()) {
                auto& t=i->second;
                o<<" image="<<t.format<<":"<<t.extent.width<<"x"<<t.extent.height
                 <<":"<<t.mipLevels<<" usage="<<t.usage<<" flags="<<t.flags;
            }
        }
        o<<"]";
    }
    lock.unlock();log::write(log::Level::Info,o.str());
} catch(...) {}
Program candidate(const VkGraphicsPipelineCreateInfo& p) noexcept try {
    if(!enabled() || !p.pDynamicState || !p.pDepthStencilState || !p.pDepthStencilState->depthTestEnable ||
       p.pDepthStencilState->depthBoundsTestEnable || p.subpass || !p.pVertexInputState ||
       !p.pMultisampleState || p.pMultisampleState->rasterizationSamples!=VK_SAMPLE_COUNT_1_BIT ||
       !p.pRasterizationState || p.pRasterizationState->polygonMode!=VK_POLYGON_MODE_FILL ||
       p.pRasterizationState->rasterizerDiscardEnable || !p.pInputAssemblyState ||
       (p.pInputAssemblyState->topology!=VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST &&
        p.pInputAssemblyState->topology!=VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP)) return {};
    Program out{};
    out.layout=p.layout;
    for(unsigned j=0;j<p.pVertexInputState->vertexAttributeDescriptionCount;++j) {
        const auto b=p.pVertexInputState->pVertexAttributeDescriptions[j].binding;
        if(b>=Slots) return {};
        out.vertices|=1u<<b;
    }
    for(unsigned j=0;j<p.pDynamicState->dynamicStateCount;++j) {
        auto d=p.pDynamicState->pDynamicStates[j];
        if(d==VK_DYNAMIC_STATE_VIEWPORT || d==VK_DYNAMIC_STATE_SCISSOR || d==VK_DYNAMIC_STATE_LINE_WIDTH ||
           d==VK_DYNAMIC_STATE_DEPTH_BOUNDS) continue;
        if(d!=VK_DYNAMIC_STATE_DEPTH_BIAS && d!=VK_DYNAMIC_STATE_BLEND_CONSTANTS &&
           d!=VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK && d!=VK_DYNAMIC_STATE_STENCIL_WRITE_MASK &&
           d!=VK_DYNAMIC_STATE_STENCIL_REFERENCE) return {};
        out.dynamic|=bits(d);
    }
    std::scoped_lock lock(gate);
    const auto i=state.passes.find(p.renderPass);
    if(state.suspended || state.cooling() || i==state.passes.end() || !i->second.eligible()) return {};
    // A capacity-limited pass cannot use another two-view clone. Don't
    // compile one on the streaming thread just to reject it at submission.
    // Already-created pairs stay valid; the packed pipeline is always built.
    if(state.pressure.saturated(i->second)) return {};
    const auto& ds=*p.pDepthStencilState;
    const auto writes=[](const VkStencilOpState& face) {
        return face.failOp!=VK_STENCIL_OP_KEEP || face.depthFailOp!=VK_STENCIL_OP_KEEP ||
               face.passOp!=VK_STENCIL_OP_KEEP;
    };
    out.writesDepthStencil=ds.depthWriteEnable || (ds.stencilTestEnable && (writes(ds.front)||writes(ds.back)));
    if(i->second.colors) {
        if(!p.pColorBlendState || p.pColorBlendState->pNext || p.pColorBlendState->logicOpEnable ||
           p.pColorBlendState->attachmentCount!=i->second.colors ||
           !p.pColorBlendState->pAttachments) return {};
        for(unsigned j=0;j<i->second.colors;++j) {
            const auto& target=p.pColorBlendState->pAttachments[j];
            if(target.blendEnable) return {};
            if(target.colorWriteMask) out.colorLocations|=1u<<j;
        }
    }
    out.pass=get_pass(i->second);
    return out;
} catch(...) {return {};}

bool inherit(const VkCommandBufferBeginInfo& info) noexcept {
    if(!(info.flags&VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT) || info.pNext ||
       !info.pInheritanceInfo || info.pInheritanceInfo->pNext || info.pInheritanceInfo->subpass) return false;
    std::scoped_lock lock(gate);
    auto i=state.passes.find(info.pInheritanceInfo->renderPass);
    return !state.suspended && !state.cooling() && state.indirect && i!=state.passes.end() && i->second.eligible();
}
void begin(VkCommandBuffer cb,const VkCommandBufferBeginInfo& info,bool conditional) noexcept try {
    std::scoped_lock lock(gate);
    const bool primary=state.owners.tracked(cb,true);
    if(!primary && !state.owners.tracked(cb,false)) return;
    retire(cb,primary);
    if(state.suspended || state.cooling()) return;
    const auto skip=[&](const char* msg) {
        state.skipped.emplace(cb,msg);
    };
    if(info.pNext) return skip("begin chain");
    if(primary) {
        if(!(info.flags&VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT)) state.primaries.insert(cb);
        return;
    }
    if(!(info.flags&VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT)) return;
    auto inherit=info.pInheritanceInfo;
    if(!inherit || !inherit->renderPass) return skip("no inheritance");
    if(inherit->pNext || inherit->subpass) return skip("inheritance chain");
    // Inheritance describes which primary queries would be permitted, not
    // which are active. An actual query disqualifies the recording in reject().
    auto p=state.passes.find(inherit->renderPass);
    if(p==state.passes.end()) return skip("unknown inherited pass");
    if(!p->second.eligible()) return skip("unsupported inherited pass");
    auto tape=std::make_shared<Tape>();
    tape->epoch=state.governor.epoch;
    tape->conditional=conditional;
    tape->shape=p->second;tape->framebuffer=inherit->framebuffer;
    state.tapes.emplace(cb,std::move(tape));
} catch(...) {}
void allocated(VkDevice dev,VkCommandPool pool,VkCommandBufferLevel level,
               std::span<const VkCommandBuffer> commands) noexcept try {
    std::scoped_lock lock(gate);
    if(dev==state.device && !state.suspended) state.owners.add(pool,level==VK_COMMAND_BUFFER_LEVEL_PRIMARY,commands);
} catch(...) {}
void reset_pool(VkDevice dev,VkCommandPool pool,bool destroy) noexcept {
    std::scoped_lock lock(gate);
    if(dev==state.device) state.owners.reset(pool,destroy,retire);
}
void forget(VkDevice dev,VkCommandPool pool,std::span<const VkCommandBuffer> commands) noexcept {
    std::scoped_lock lock(gate);
    if(dev!=state.device) return;
    for(auto cb:commands) state.owners.forget(pool,cb,retire);
}
void finish(VkCommandBuffer cb,VkResult r) noexcept {
    edit(cb,[&](Tape& t) {t.sealed=true;t.valid=r==VK_SUCCESS;});
}
void reject(VkCommandBuffer cb,const char* reason,bool excludePrimary) noexcept {
    if(!enabled()) return;
    std::scoped_lock lock(gate);
    if(auto i=state.tapes.find(cb);i!=state.tapes.end() && i->second->valid && !i->second->sealed)
        i->second->reject(reason);
    if(excludePrimary) state.primaries.erase(cb);
    if(auto p=state.pending.find(cb);p!=state.pending.end()) {
        auto& v=p->second.commands;
        if(!v.empty()) state.api.CmdExecuteCommands(cb,uint32_t(v.size()),v.data());
        state.pending.erase(p);
    }
}
void index(VkCommandBuffer cb,VkBuffer b,VkDeviceSize off,VkIndexType type) noexcept {
    edit(cb,[&](Tape& t){auto& v=t.bindings;v.index=b;v.indexOffset=off;v.type=type;});
}
void vertices(VkCommandBuffer cb,uint32_t first,uint32_t n,const VkBuffer* buffers,const VkDeviceSize* off) noexcept {
    edit(cb,[&](Tape& t) {
        if(!buffers || !off || first>=Slots || n>Slots-first) {t.valid=false;return;}
        auto& v=t.bindings;
        for(unsigned j=0;j<n;++j) {
            if(!buffers[j]) {t.valid=false;return;}
            v.mask|=1u<<(first+j);v.vertex[first+j]=buffers[j];v.offsets[first+j]=off[j];
        }
    });
}
void sets(VkCommandBuffer cb,VkPipelineBindPoint point,VkPipelineLayout layout,uint32_t first,
          uint32_t n,const VkDescriptorSet* sets,uint32_t count,const uint32_t* offsets) noexcept {
    edit(cb,[&](Tape& t){
        auto& v=t.bindings;
        if(point!=VK_PIPELINE_BIND_POINT_GRAPHICS || first || n!=3 || !sets ||
           !sets[0] || !sets[1] || !sets[2] || !offsets || (count!=2 && count!=7)) {
            t.reject("descriptor shape");return;
        }
        v.setCount=n;v.dynamicCount=count;v.layout=layout;
        std::copy_n(sets,n,v.descriptors);std::copy_n(offsets,count,v.offsetsUBO);
    });
}
void stencil(VkCommandBuffer cb,VkDynamicState s,VkStencilFaceFlags faces,uint32_t value) noexcept {
    edit(cb,[&](Tape& t) {
        auto& v=t.bindings;
        auto k=unsigned(s)-unsigned(VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK);
        if(k>=3) {t.valid=false;return;}
        v.faces[k]|=faces;
        for(unsigned j=0;j<2;++j) if(faces&(1u<<j)) v.stencils[k][j]=value;
        if(v.faces[k]==VK_STENCIL_FACE_FRONT_AND_BACK) v.ready|=bits(s);
    });
}
void bias(VkCommandBuffer cb,float a,float b,float c) noexcept {
    edit(cb,[&](Tape& t){
        auto& v=t.bindings;v.ready|=bits(VK_DYNAMIC_STATE_DEPTH_BIAS);
        v.depth[0]=a;v.depth[1]=b;v.depth[2]=c;
    });
}
void blend(VkCommandBuffer cb,const float* values) noexcept {
    edit(cb,[&](Tape& t){
        t.bindings.ready|=bits(VK_DYNAMIC_STATE_BLEND_CONSTANTS);std::copy_n(values,4,t.bindings.blend);
    });
}
void draw(VkCommandBuffer cb,const Program& p,VkBuffer stream,VkDeviceSize row,const VkViewport* vp,
          const VkRect2D* sc,uint64_t schedule,const Indexed& args) noexcept {
    edit(cb,[&](Tape& t){
        auto& b=t.bindings;
        if(!p.handle || !stream || !schedule || (t.schedule && schedule!=t.schedule))
            return t.reject("unpaired program");
        if(!b.index || (p.vertices&~b.mask)) return t.reject("missing input");
        if(!b.setCount || b.layout!=p.layout) return t.reject("layout");
        if(p.dynamic&~b.ready) return t.reject("dynamic state");
        if(!args.count || (!args.indirect && (!args.instances || args.start>state.maxInstance ||
           args.instances-1>state.maxInstance-args.start)) || t.draws.size()>=maxDraws)
            return t.reject("draw limits");
        if(args.indirect && (!t.conditional || !state.readable.contains(args.indirect)))
            return t.reject("unreadable indirect");
        t.schedule=schedule;
        b.program=p;b.stream=stream;b.row=row;b.args=args;
        std::copy_n(vp,2,b.viewports);std::copy_n(sc,2,b.clips);
        t.draws.push_back(b);
    });
}

bool defer(VkCommandBuffer cb,std::span<const VkCommandBuffer> children) noexcept {
    std::scoped_lock lock(gate);
    auto& s=state;
    auto i=s.pending.find(cb);
    if(i==s.pending.end()) return false;
    auto& batch=i->second;
    // If a second execute turns up, flush the first while still inside the
    // game's pass. A replacement is only allowed for the entire pass.
    const auto fallback=[&](const char* reason) {
        if(!batch.commands.empty()) s.api.CmdExecuteCommands(cb,uint32_t(batch.commands.size()),batch.commands.data());
        s.pending.erase(i);++s.refused;
        note(reason);
        return false;
    };
    if(s.suspended || s.cooling() || batch.epoch!=s.governor.epoch) return fallback("VRAM reserve");
    if(!batch.commands.empty() || children.empty() || children.size()>128) return fallback("multiple executes");
    try {
        if(s.samples<22 && (s.samples<12 || s.notes%120==0)) {
            std::ostringstream line;
            bool world=false;
            line<<"Native MV candidates: colors="<<batch.pass.colors;
            for(auto child:children) {
                auto r=s.tapes.find(child);
                if(r==s.tapes.end()) {line<<" -";continue;}
                auto& t=*r->second;
                line<<' '<<t.draws.size();
                if(!t.valid) line<<':'<<t.failure;
                world|=t.schedule!=0 || (children.size()>2 && std::string_view(t.failure)!="not atlas");
            }
            if(world) {++s.samples;log::write(log::Level::Info,line.str());}
        }
        size_t count{};
        uint64_t schedule{};
        bool conditional=true;
        auto& target=batch.targets;
        target.bounds={};
        target.dirty=0;
        target.renderPass=get_pass(batch.pass);
        for(auto child:children) {
            auto r=s.tapes.find(child);
            if(r==s.tapes.end()) {
                auto why=s.skipped.find(child);
                if(why!=s.skipped.end()) return fallback(why->second);
                return fallback(s.primaries.contains(child)?"primary child":"unknown secondary");
            }
            auto& t=*r->second;
            if(t.epoch!=s.governor.epoch) return fallback("pre-pause secondary");
            if(!t.valid) return fallback(t.failure);
            conditional&=t.conditional;
            if(!t.sealed || !batch.pass.compatible(t.shape) ||
               (t.framebuffer && t.framebuffer!=batch.framebuffer)) return fallback("incomplete secondary");
            if(t.draws.empty()) return fallback("empty secondary");
            if(schedule && schedule!=t.schedule) return fallback("mixed schedule");
            schedule=t.schedule;
            for(auto& draw:t.draws) {
                target.include(draw.program.colorLocations,draw.program.writesDepthStencil);
                if(!target.include_scissors(draw.clips)) return fallback("unverified scissor");
                auto& args=draw.args;
                if(args.indirect) {
                    auto src=s.readable.find(args.indirect);
                    if(src==s.readable.end() || !batch.input.append(args.indirect,src->second,args.offset,
                                                                  args.count,args.stride))
                        return fallback("indirect range");
                }
                if(draw.program.pass!=target.renderPass || draw.viewports[0].width!=target.size.width/2.f ||
                   draw.viewports[0].x!=0 || draw.viewports[1].x!=target.size.width/2.f ||
                   std::abs(draw.viewports[0].height)!=target.size.height) return fallback("incompatible raster");
            }
            count+=t.draws.size();
            batch.batches.push_back(r->second);
        }
        // Moving packed attachments is not worthwhile for tiny overlay passes.
        if(count<12 || count>maxDraws) return fallback("draw budget");
        const auto start=std::chrono::steady_clock::now();
        if(start<s.retry) return fallback("allocation cooldown");
        s.update_budget(start);
        if(s.suspended || s.cooling()) return fallback("VRAM reserve");
        const bool bound=target.copy_bound(count,s.quality);
        if(bound && target.compact_opaque(count)) {
            batch.compact=s.compact.fits(schedule,target.copy_weight()) && s.ceiling()>=CacheBudget::middle;
            if(!batch.compact) ++s.compactHeld;
        }
        if(bound && !batch.compact) {
            ++s.copyBypass;
            s.avoidedWeight+=target.copy_weight();
            return fallback("copy budget");
        }
        if(s.pressure.blocked(target)) return fallback("steady packed color");
        const bool residentOnly=native_timing::transition.active(start);
        if(batch.input.used) {
            if(!conditional || !s.indirect) return fallback("guard unsupported");
            batch.guard=guard_for(cb,residentOnly);
            if(residentOnly && !batch.guard) {
                ++native_timing::cutPacked;
                return fallback("cut: cold guard");
            }
            if(!batch.guard || !batch.guard->available()) return fallback("guard slots");
        }
        batch.commands.reserve(children.size());
        const auto errors=s.cache.failures;
        const auto pressure=s.cache.pressure;
        bool attached=s.cache.attach(s.api,s.device,s.props,cb,target,s.budget.heap,s.quality,residentOnly);
        if(!attached && residentOnly) {
            ++native_timing::cutPacked;
            return fallback("cut: cold targets");
        }
        if(!attached && s.cache.pressure!=pressure && s.cache.capacity()<s.ceiling()) {
            s.cache.resize(s.api,std::min(s.ceiling(),s.budget.promote(s.cache.capacity())));
            ++s.promotions;
            s.pressure.entries={};
            s.cache.pressure=pressure; // count only passes actually kept on the packed route
            attached=s.cache.attach(s.api,s.device,s.props,cb,target,s.budget.heap,s.quality);
        }
        const auto us=std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now()-start).count();
        s.maxAttachUs=std::max(s.maxAttachUs,uint32_t(us));
        if(!attached) {
            if(s.cache.pressure!=pressure) s.pressure.missed(target,schedule);
            if(errors!=s.cache.failures) {
                if(s.quality) s.suspend("scratch allocation failed");
                else s.retry=std::chrono::steady_clock::now()+std::chrono::seconds(1);
            }
            return fallback("target");
        }
        batch.commands.assign(children.begin(),children.end());
        if(batch.compact) {
            s.compact.spend(schedule,target.copy_weight());
            if(s.compact.batches==2) ++s.compactSeconds;
        }
        return true;
    } catch(...) {return fallback("allocation");}
}
Count end(VkCommandBuffer cb) noexcept {
    Pending batch;
    {
        std::scoped_lock lock(gate);
        auto i=state.pending.find(cb);
        if(i==state.pending.end()) return {};
        batch=std::move(i->second);
        state.pending.erase(i);
    }
    if(batch.commands.empty()) return {};
    unsigned count{},saved{};
    auto& a=state.api;
    auto g=batch.guard;
    const auto start=std::chrono::steady_clock::now();
    const unsigned slot=g?g->record(a,cb,state.pipeline,batch.input,state.maxInstance):0;
    batch.targets.record(a,cb,[&](){
        if(g) g->condition(a,cb,slot,true);
        VkDeviceSize cursor=IndirectInputs::base;
        const Draw* previous{};
        for(auto& tape:batch.batches) for(auto& draw:tape->draws) {
            saved+=draw.record(a,cb,g?g->buffer:VK_NULL_HANDLE,cursor,previous);
            previous=&draw;++count;
        }
        if(g) a.CmdEndConditionalRenderingEXT(cb);
    });
    if(g) {
        // The inverse GPU condition keeps the *entire* original stereo batch
        // in its original order if even one indirect instance is out of range.
        g->condition(a,cb,slot,false);
        VkRenderPassBeginInfo begin{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,nullptr,batch.original,
                                    batch.framebuffer,{{0,0},batch.targets.size}};
        a.CmdBeginRenderPass(cb,&begin,VK_SUBPASS_CONTENTS_SECONDARY_COMMAND_BUFFERS);
        a.CmdExecuteCommands(cb,uint32_t(batch.commands.size()),batch.commands.data());
        a.CmdEndRenderPass(cb);
        a.CmdEndConditionalRenderingEXT(cb);
    }
    {
        std::scoped_lock lock(gate);
        const auto us=std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now()-start).count();
        state.maxRecordUs=std::max(state.maxRecordUs,uint32_t(us));
        for(unsigned k=0;k<batch.pass.count;++k)
            state.savedAttachments+=!batch.targets.save(k);
        state.wideBatches+=batch.pass.colors>2;
        state.boundedCopies+=batch.targets.pixels()<uint64_t(batch.targets.size.width)*batch.targets.size.height;
        ++(batch.pass.colors ? state.opaqueBatches:state.depthBatches);
        if(batch.compact) {
            ++state.compactBatches;
            state.compactBytes+=batch.targets.copy_weight();
        }
        state.multiSource+=batch.input.used>1;
        state.crossPipelineSaved+=saved;
        state.repacked+=batch.input.repacked;
        ++state.accepted;
        if(!state.suspended && !state.cooling() && batch.epoch==state.governor.epoch &&
           ++state.epochAccepted==1) status.store(Status::Recorded,std::memory_order_relaxed);
        note(batch.pass.colors?"opaque":"depth",count);
    }
    return {1,batch.pass.colors?0u:count,batch.pass.colors?count:0u};
}
} // namespace detroitvr::mv
