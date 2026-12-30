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
        CHECK(!t.load(0) && !t.save(0) && t.load(1) && !t.save(1));
        CHECK(t.copy_weight()==5*t.pixels());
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
