#include "layer/StockMultiviewCache.hpp"
#include <cstdio>
#include <map>
#include <set>

using namespace detroitvr::mv;
#define CHECK(x) do {if(!(x)){std::fprintf(stderr,"Cache line %d: %s\n",__LINE__,#x);return 1;}} while(false)
namespace {
template<class T> T handle(uintptr_t n) {return reinterpret_cast<T>(n);}
struct Memory {
    mutable uintptr_t next=1;
    mutable unsigned bytes{},peak{},failView{};
    mutable bool failFrame{},bad{};
    mutable std::map<VkImage,unsigned> images;
    mutable std::map<VkDeviceMemory,unsigned> allocations;
    mutable std::set<VkImageView> views;
    mutable std::map<VkFramebuffer,std::set<VkImageView>> frames;
    VkResult CreateImage(VkDevice,const VkImageCreateInfo* c,const void*,VkImage* h) const {
        *h=handle<VkImage>(next++);
        images[*h]=c->extent.width;
        return VK_SUCCESS;
    }
    void GetImageMemoryRequirements(VkDevice,VkImage h,VkMemoryRequirements* r) const {
        *r={images.at(h),1,1};
    }
    VkResult AllocateMemory(VkDevice,const VkMemoryAllocateInfo* info,const void*,VkDeviceMemory* h) const {
        *h=handle<VkDeviceMemory>(next++);
        bytes+=allocations[*h]=unsigned(info->allocationSize);
        peak=std::max(peak,bytes);
        return VK_SUCCESS;
    }
    VkResult BindImageMemory(VkDevice,VkImage,VkDeviceMemory,VkDeviceSize) const {return VK_SUCCESS;}
    VkResult CreateImageView(VkDevice,const VkImageViewCreateInfo*,const void*,VkImageView* v) const {
        *v=handle<VkImageView>(next++);
        if(failView && !--failView) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
        views.insert(*v);
        return VK_SUCCESS;
    }
    VkResult CreateFramebuffer(VkDevice,const VkFramebufferCreateInfo* f,const void*,VkFramebuffer* h) const {
        if(failFrame) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
        *h=handle<VkFramebuffer>(next++);
        auto& refs=frames[*h];
        for(unsigned i=0;i<f->attachmentCount;++i) {
            auto v=f->pAttachments[i];
            if(!views.contains(v) || !refs.insert(v).second) bad=true;
        }
        return VK_SUCCESS;
    }
    void DestroyFramebuffer(VkDevice,VkFramebuffer h,const void*) const {bad|=!frames.erase(h);}
    void DestroyImageView(VkDevice,VkImageView v,const void*) const {
        for(auto& [_,refs]:frames) bad|=refs.contains(v);
        bad|=!views.erase(v);
    }
    void DestroyImage(VkDevice,VkImage i,const void*) const {bad|=!images.erase(i);}
    void FreeMemory(VkDevice,VkDeviceMemory h,const void*) const {bytes-=allocations.at(h);allocations.erase(h);}
    bool clean() const {
        return !bad && !bytes && frames.empty() && views.empty() && images.empty() && allocations.empty();
    }
};
Targets shape(unsigned size,unsigned colors=1) {
    Targets t;
    t.size={size,2};
    t.renderPass=handle<VkRenderPass>(1+colors);
    auto& p=t.pass;
    p.simple=true;p.count=1+colors;p.colors=colors;p.z=colors;
    for(unsigned j=0;j<p.count;++j) {
        p.items[j].format=j==colors?VK_FORMAT_D32_SFLOAT_S8_UINT:VK_FORMAT_R32_SFLOAT;
        p.items[j].samples=VK_SAMPLE_COUNT_1_BIT;
        p.refs[j].attachment=j;
    }
    return t;
}
}
int main() {
    {
        Targets targets;
        targets.dirty=0;
        auto& pass=targets.pass;
        pass.simple=true;pass.count=5;pass.colors=4;pass.z=1;
        const unsigned mapping[]={3,2,0,4};
        for(unsigned n=0;n<4;++n) pass.refs[n].attachment=mapping[n];
        for(auto& a:pass.items) {
            a.loadOp=a.stencilLoadOp=VK_ATTACHMENT_LOAD_OP_LOAD;
            a.storeOp=a.stencilStoreOp=VK_ATTACHMENT_STORE_OP_STORE;
        }
        targets.include(1u<<2,false);
        CHECK(targets.save(0) && !targets.save(1) && !targets.save(2));
        targets.include(9,false);
        CHECK(targets.save(3) && targets.save(4) && !targets.save(1));
        targets.include(0,true);
        CHECK(targets.save(1));
        pass.items[2].loadOp=VK_ATTACHMENT_LOAD_OP_CLEAR;
        CHECK(targets.save(2));
        ColorPressure policy;
        targets.size={2560,1440};
        CHECK(!policy.blocked(targets));
        for(unsigned n=0;n<8;++n) policy.missed(targets,2);
        policy.missed(targets,68);
        policy.missed(targets,69);
        CHECK(!policy.saturated(targets.pass));
        CHECK(!policy.blocked(targets));
        policy.missed(targets,71);
        CHECK(policy.saturated(targets.pass));
        CHECK(policy.blocked(targets));
        auto z=targets;
        z.pass.colors=0;
        CHECK(!policy.saturated(z.pass));
        CHECK(!policy.blocked(z));
        targets.size={1920,1080};
        CHECK(!policy.blocked(targets));
    }
    {
        auto t=shape(2688);
        t.size.height=1512;
        for(auto& a:t.pass.items) {
            a.loadOp=a.stencilLoadOp=VK_ATTACHMENT_LOAD_OP_LOAD;
            a.storeOp=a.stencilStoreOp=VK_ATTACHMENT_STORE_OP_STORE;
        }
        CHECK(t.copy_weight()==2688ull*1512*18);
        CHECK(t.copy_bound(43) && !t.copy_bound(96));
        CHECK(!t.compact_opaque(17));
        t.pass.items[0].format=VK_FORMAT_R16G16_SFLOAT;
        CHECK(t.copy_bound(17) && t.compact_opaque(17) && !t.compact_opaque(15));
        t.size={1280,720};
        CHECK(t.copy_bound(12) && t.compact_opaque(12) && !t.compact_opaque(11));
        detroitvr::mv::CompactBudget compact;
        CHECK(!compact.fits(0,1) && compact.fits(1,t.copy_weight()));
        compact.spend(1,t.copy_weight());
        CHECK(!compact.fits(1,compact.limit) && compact.fits(1,t.copy_weight()));
        compact.spend(1,t.copy_weight());
        CHECK(!compact.fits(1,1) && compact.fits(2,compact.limit));
        compact.spend(2,compact.limit);
        CHECK(!compact.fits(1,1) && !compact.fits(2,1) && !compact.fits(3,compact.limit+1));
        t.size={3072,1728};
        CHECK(!t.compact_opaque(88));
        t.size={2688,1512};
        t.pass.items[0].loadOp=VK_ATTACHMENT_LOAD_OP_CLEAR;
        CHECK(!t.compact_opaque(17));
        t.pass.items[0].loadOp=VK_ATTACHMENT_LOAD_OP_LOAD;
        VkRect2D rects[]={{{3,4},{11,15}},{{1344,4},{15,15}}};
        CHECK(t.include_scissors(rects));
        rects[0]={{1,1},{9,8}};
        rects[1].extent.width=UINT32_MAX;
        CHECK(!t.include_scissors(rects) && t.region(0).offset.x==3);
        rects[1]={{1343,3},{15,10}};
        CHECK(!t.include_scissors(rects));
        rects[1]={{1349,1511},{17,2}};
        CHECK(!t.include_scissors(rects));
        rects[1]={{1349,8},{17,17}};
        CHECK(t.include_scissors(rects));
        CHECK(t.region(0).offset.x==1 && t.region(1).offset.x==1344);
        CHECK(t.pixels()==13*18+22*21 && !t.copy_bound(1));
        t.dirty=0;
        CHECK(!t.compact_opaque(17));
        CHECK(!t.load(0) && !t.save(0) && t.load(1) && !t.save(1));
        CHECK(t.copy_weight()==5*t.pixels());
    }
    {
        // Depth-only passes at higher resolutions also need enough draws
        // to amortize the copies. Never transfer an unrequested aspect.
        auto t=shape(3200,0);
        t.size.height=1800;
        Sidecar side;
        t.sides[0]=&side;
        auto& a=t.pass.items[0];
        a.loadOp=a.stencilLoadOp=VK_ATTACHMENT_LOAD_OP_LOAD;
        a.storeOp=a.stencilStoreOp=VK_ATTACHMENT_STORE_OP_STORE;
        CHECK(!t.copy_bound(12) && t.copy_bound(12,true) && !t.copy_bound(55,true));
        struct Copies {
            mutable unsigned calls{},count{};
            mutable VkImageCopy left{},right{};
            void CmdCopyImage(VkCommandBuffer,VkImage,VkImageLayout,VkImage,VkImageLayout,
                              uint32_t n,const VkImageCopy* regions) const {
                ++calls;count=n;
                if(n==2) {left=regions[0];right=regions[1];}
            }
        } copies;
        t.transfer(copies,{},0,true);
        CHECK(copies.calls==1 && copies.count==2 && copies.left.srcSubresource.aspectMask==DepthStencil &&
              copies.right.dstSubresource.aspectMask==DepthStencil && copies.right.srcOffset.x==1600 &&
              copies.right.dstSubresource.baseArrayLayer==1 && copies.right.srcSubresource.baseArrayLayer==0);
        a.stencilStoreOp=VK_ATTACHMENT_STORE_OP_DONT_CARE;
        t.transfer(copies,{},0,false);
        CHECK(copies.calls==2 && copies.count==2 && copies.left.srcSubresource.aspectMask==VK_IMAGE_ASPECT_DEPTH_BIT &&
              copies.right.srcSubresource.baseArrayLayer==1 && copies.right.dstSubresource.baseArrayLayer==0);
        a.loadOp=VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        t.transfer(copies,{},0,true);
        CHECK(copies.calls==3 && copies.right.dstSubresource.aspectMask==VK_IMAGE_ASPECT_STENCIL_BIT);
        a.stencilLoadOp=VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        t.transfer(copies,{},0,true);
        CHECK(copies.calls==3);
    }
    {
        RecordingOwners owners;
        auto p=handle<VkCommandPool>(1), q=handle<VkCommandPool>(2);
        auto first=handle<VkCommandBuffer>(1), extra=handle<VkCommandBuffer>(2);
        std::array<VkCommandBuffer,RecordingOwners::capacity-1> secondaries{};
        for(unsigned i=0;i<secondaries.size();++i) secondaries[i]=handle<VkCommandBuffer>(3+i);
        unsigned primary{},secondary{};
        auto retired=[&](VkCommandBuffer,bool isPrimary){++(isPrimary?primary:secondary);};
        owners.add(p,true,{&first,1});
        owners.add(q,false,secondaries);
        owners.add(p,true,{&extra,1});
        CHECK(owners.refused==1 && !owners.tracked(extra,true));
        owners.forget({},first,retired);
        CHECK(primary==1 && !secondary && owners.tracked(first,true));
        owners.reset(q,false,retired);
        CHECK(primary==1 && secondary==secondaries.size() && owners.tracked(secondaries.back(),false));
        owners.reset(q,true,retired);
        CHECK(primary==1 && secondary==2*secondaries.size() && !owners.tracked(secondaries.front(),false));
        owners.add(p,true,{&extra,1});
        CHECK(owners.tracked(extra,true) && owners.refused==1);
        owners.forget(q,first,retired);
        CHECK(primary==1 && owners.tracked(first,true));
        owners.forget(p,first,retired);
        owners.reset(p,true,retired);
        CHECK(primary==3 && !owners.tracked(extra,true) && !owners.tracked(first,true));
    }
    // Simulate 12 bytes of headroom. Image cost equals width for this device.
    Memory gpu;
    auto dev=handle<VkDevice>(1);
    auto a=handle<VkCommandBuffer>(1), b=handle<VkCommandBuffer>(2);
    VkPhysicalDeviceMemoryProperties props{};
    props.memoryTypeCount=1;props.memoryTypes[0].propertyFlags=VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    {
        Memory trialGpu;
        using B=CacheBudget;
        constexpr auto M=B::MiB;
        VkPhysicalDeviceMemoryBudgetPropertiesEXT report{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT};
        B policy;
        props.memoryHeapCount=1;
        props.memoryHeaps[0]={8192*M,VK_MEMORY_HEAP_DEVICE_LOCAL_BIT};
        report.heapBudget[0]=7260*M;
        const auto sample=[&](unsigned freeMiB) {
            report.heapUsage[0]=report.heapBudget[0]-freeMiB*M;
            policy.sample(props,report);
            return policy.ceiling;
        };
        CHECK(sample(1000)==B::base && sample(1300)==B::base && sample(1300)==B::middle && sample(1000)==B::middle);
        CHECK(sample(2010)==B::middle && sample(2010)==B::high && policy.promote(B::base)==B::middle &&
              policy.promote(B::middle)==B::high && sample(1500)==B::high);
        CHECK(sample(1100)==B::middle && sample(800)==B::base);
        CHECK(policy.fits_quality(0));
        sample(799);CHECK(!policy.fits_quality(0) && policy.fits_quality(M));
        sample(512);CHECK(policy.fits_quality(B::base) && !policy.fits_quality(B::base-1));
        sample(511);CHECK(!policy.fits_quality(B::high));
        sample(1312);CHECK(policy.fits_quality(0,true));
        sample(1311);CHECK(!policy.fits_quality(0,true) && policy.fits_quality(M,true));
        sample(1024);CHECK(policy.fits_quality(B::base,true));
        sample(1023);CHECK(!policy.fits_quality(B::high,true));
        policy={};
        CHECK(sample(1400)==B::base && sample(1400)==B::middle && sample(1152)==B::middle);
        CHECK(policy.fits_quality(160*M,true) && !policy.fits_quality(160*M,true,B::middle));
        auto constrained=policy;
        constrained.constrain_growth(160*M,true);
        CHECK(constrained.ceiling==B::base);
        policy.constrain_growth(192*M,true);
        CHECK(policy.ceiling==B::middle);
        {
            using G=QualityGovernor;
            using namespace std::chrono;
            G g;
            G::Clock::time_point now{};
            auto check=[&](unsigned free,unsigned used=0,unsigned step=1) {
                now+=seconds(step);
                sample(free);
                return g.sample(policy,used*M,false,now);
            };
            CHECK(check(7208) && check(790,270) && g.limit==B::base);
            CHECK(check(630,270) && g.limit==G::medium);
            CHECK(check(550,180) && g.limit==G::small);
            // r208 WMR: 414 MiB free, 120 MiB still pinned, then the
            // process budget grew again. One healthy reading isn't enough.
            CHECK(check(414,120) && g.paused() && !g.epoch);
            for(int n=0;n<6;++n) CHECK(check(3197,120) && g.paused() && !g.votes);
            CHECK(check(3197) && check(3197,0,0) && g.votes==1);
            CHECK(check(1055) && !g.votes && g.paused());
            CHECK(check(3197) && check(3197) && check(3197,0,6) && g.votes==1);
            CHECK(check(3197) && check(3197) && g.paused());
            CHECK(check(3197) && g.limit==G::small && g.epoch==1);
            for(int n=0;n<3;++n) CHECK(check(3197,60));
            CHECK(g.limit==G::medium);
            for(int n=0;n<3;++n) CHECK(check(3197,120));
            CHECK(g.limit==B::base);
            CHECK(check(511,270) && g.paused());
            for(int n=0;n<7;++n) CHECK(check(2000) && g.paused());
            CHECK(check(2000) && g.epoch==2 && g.limit==G::small);
            G high;
            sample(1300);
            CHECK(high.sample(policy,0,true,now) && high.limit==G::medium);
            sample(1023);
            CHECK(high.sample(policy,128*M,true,now+1s) && high.paused());
            sample(1500);
            for(int n=0;n<10;++n) CHECK(high.sample(policy,0,true,now+seconds(2+n)) && high.paused());
            policy.heap=1;
            CHECK(!g.sample(policy,0,false,now+20s));
            policy.heap=UINT32_MAX;
            CHECK(!g.sample(policy,0,false,now+21s));
        }
        props.memoryHeapCount=2;props.memoryHeaps[1]=props.memoryHeaps[0];
        CHECK(sample(3000)==B::base && sample(3000)==B::base && policy.heap==UINT32_MAX && !policy.fits_quality(B::base));
        props.memoryHeaps[1].size=214*M;
        report.heapBudget[1]=204*M;report.heapUsage[1]=10*M;
        CHECK(sample(3000)==B::base && sample(3000)==B::high && policy.heap==0 && policy.headroom==3000*M);
        Memory local;
        TargetCache extended(B::middle);
        auto t=shape(unsigned(63*M),0);
        CHECK(!extended.attach(local,dev,props,handle<VkCommandBuffer>(1),t,1) &&
              extended.pressure==1 && !extended.failures && !extended.used);
        TargetCache guarded;
        CHECK(!guarded.attach(local,dev,props,a,t,UINT32_MAX,true));
        CHECK(!guarded.attach(local,dev,props,a,t,1,true) && !guarded.used && local.clean());
        CHECK(guarded.attach(local,dev,props,a,t,0,true) && guarded.attach(local,dev,props,b,t,0,true));
        guarded.retire(b);
        guarded.resize(local,0);
        CHECK(guarded.used==63*M && !local.bad && !guarded.attach(local,dev,props,b,t,0,true));
        guarded.retire(a);
        guarded.resize(local,0);
        CHECK(guarded.used==0 && local.clean());
        // Drop idle copies first. A pause must neither revoke live work
        // nor reuse a sidecar while an old command buffer still owns it.
        {
            TargetCache c(B::base);
            auto sixty=shape(unsigned(60*M),0);
            for(unsigned n=1;n<=4;++n)
                CHECK(c.attach(local,dev,props,handle<VkCommandBuffer>(n),sixty,0,true));
            c.retire(a);c.retire(b);
            c.resize(local,QualityGovernor::small);
            CHECK(c.used==120*M && c.evictions==2 && local.frames.size()==2);
            CHECK(!c.attach(local,dev,props,a,sixty,0,true));
            c.resize(local,0);
            CHECK(c.used==120*M && !c.attach(local,dev,props,b,sixty,0,true));
            c.retire(handle<VkCommandBuffer>(3));c.resize(local,0);
            CHECK(c.used==60*M && !local.bad);
            c.retire(handle<VkCommandBuffer>(4));c.resize(local,0);
            CHECK(local.clean() && !c.used);
            c.resize(local,QualityGovernor::small);
            CHECK(c.attach(local,dev,props,a,sixty,0,true) && c.used==60*M);
            c.retire(a);c.release(local);CHECK(local.clean());
        }
        props.memoryHeapCount=1;report.heapBudget[0]=0;
        policy.sample(props,report);CHECK(policy.headroom==0 && policy.ceiling==B::base);
        // r189's Wide run used four 63 MiB depth leases. Replay seven
        // overlapping recordings, then lower the cap with them still live.
        for(auto cap:{B::base,B::middle,B::high}) {
            TargetCache trial(cap);
            auto depth=shape(unsigned(63*M),0);
            unsigned granted=0;
            for(unsigned n=1;n<=7;++n)
                granted+=trial.attach(trialGpu,dev,props,handle<VkCommandBuffer>(n),depth);
            CHECK(granted==cap/(63*M) && trial.pressure==7-granted && trial.peak<=cap && !trial.failures);
            std::printf("Limit %u MiB: %u leases, %u capacity fallbacks\n",unsigned(cap/M),granted,trial.pressure);
            trial.resize(trialGpu,B::base);
            CHECK(trial.used==granted*63*M && !trial.attach(trialGpu,dev,props,handle<VkCommandBuffer>(8),depth));
            CHECK(trial.attach(trialGpu,dev,props,a,depth));
            for(unsigned n=2;n<=granted;++n) trial.retire(handle<VkCommandBuffer>(n));
            trial.resize(trialGpu,B::base);
            CHECK(trial.used==252*M && trial.evictions==granted-4 && !trialGpu.bad);
            trial.release(trialGpu);CHECK(trialGpu.clean());
        }
    }
    TargetCache c(12);
    const auto acquire=[&](auto owner,Targets& t){return c.attach(gpu,dev,props,owner,t);};
    auto t=shape(4), small=shape(4,0);
    CHECK(acquire(a,t) && c.used==8);
    auto first=t.framebuffer;
    auto z=t.sides[1]->image;
    for(int j=0;j<50;++j) {
        auto denied=shape(4);
        CHECK(!acquire(b,denied) && c.used==8 && gpu.views.size()==2 && !denied.framebuffer);
    }
    CHECK(c.pressure==50 && !c.failures && !c.evictions && c.allocations==2);
    CHECK(acquire(b,small) && small.sides[0]->image!=z && c.used==12);
    CHECK(acquire(a,t) && t.sides[1]->image==z && t.framebuffer==first);
    CHECK(c.frameHits==1);
    c.retire(a);
    auto large=shape(6);
    CHECK(!acquire(a,large) && gpu.frames.contains(first));
    CHECK(acquire(b,t) && t.sides[1]==small.sides[0]);
    c.retire(b);
    CHECK(acquire(a,large) && c.used==12 && !gpu.frames.contains(first) && c.evictions==3);
    c.retire(a);
    auto same=shape(6);
    CHECK(acquire(b,same) && same.framebuffer==large.framebuffer && same.sides==large.sides);
    c.retire(b);
    auto duplicate=shape(4,2);
    CHECK(acquire(a,duplicate) && duplicate.sides[0]!=duplicate.sides[1]);
    CHECK(c.peak==12 && gpu.peak==12 && !gpu.bad);
    c.release(gpu);
    CHECK(gpu.clean() && !c.used);
    // No poisoned framebuffer, dangling views or half-reserved byte budget
    // when either the second view or the final framebuffer fails.
    gpu.failView=2;
    CHECK(!acquire(a,t) && c.failures==1 && gpu.clean() && !c.used);
    gpu.failFrame=true;
    CHECK(!acquire(a,t) && c.failures==2 && gpu.clean() && !c.used);
    gpu.failFrame=false;
    CHECK(acquire(b,t) && c.used==8);
    c.release(gpu);
    CHECK(gpu.clean());
    std::puts("Multiview cache: bounded pressure, retirement, LRU reuse, resize, atomic rollback passed.");
}
