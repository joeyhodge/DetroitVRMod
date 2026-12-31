#pragma once
#include <vulkan/vulkan.h>
#include <algorithm>
#include <array>
#include <cstdint>

namespace detroitvr::mv {
constexpr unsigned Max=5;
// Only charge a batch after it obtains all its recording leases. A pair
// of smaller passes can now share the old single-pass transfer budget.
struct CompactBudget {
    uint64_t epoch{},weight{};
    unsigned batches{};
    static constexpr uint64_t limit=72ull<<20;
    bool fits(uint64_t schedule,uint64_t bytes) const noexcept {
        return schedule && schedule>=epoch && bytes && bytes<=limit &&
            (schedule>epoch || (batches<2 && weight<=limit-bytes));
    }
    void spend(uint64_t schedule,uint64_t bytes) noexcept {
        if(schedule!=epoch) {epoch=schedule;weight=0;batches=0;}
        weight+=bytes;++batches;
    }
};
constexpr VkImageAspectFlags DepthStencil=VK_IMAGE_ASPECT_DEPTH_BIT|VK_IMAGE_ASPECT_STENCIL_BIT;
struct Pass {
    unsigned count{},z{},colors{};
    std::array<VkAttachmentDescription,Max> items{};
    std::array<VkAttachmentReference,Max> refs{};
    VkAttachmentReference depth{};
    bool simple{};

    bool compatible(const Pass& other) const noexcept {
        if(!simple || !other.simple || count!=other.count || z!=other.z || colors!=other.colors) return false;
        for(unsigned k=0;k<count;++k) if(items[k].format!=other.items[k].format) return false;
        for(unsigned k=0;k<colors;++k) if(refs[k].attachment!=other.refs[k].attachment) return false;
        return true;
    }
    bool eligible() const noexcept {
        if(!simple || count>Max || z>=count || colors+1!=count ||
           items[z].format!=VK_FORMAT_D32_SFLOAT_S8_UINT) return false;
        unsigned used=1u<<z;
        for(unsigned k=0;k<colors;++k) {
            const auto a=refs[k].attachment;
            if(a>=count || (used&(1u<<a))) return false;
            used|=1u<<a;
        }
        for(unsigned k=0;k<count;++k) {
            if(items[k].flags || items[k].samples!=VK_SAMPLE_COUNT_1_BIT) return false;
        }
        return true;
    }
};

// This is an array of packed-width layers, not the final desktop surface.
// Eye 0 writes the left half of layer 0, eye 1 the right half of layer 1.
// Preserving FragCoord means materials can still read packed screen textures.
struct Sidecar {
    VkDevice d{};
    VkImage image{};
    VkDeviceMemory memory{};
    VkImageView view{};
    VkDeviceSize bytes{};
    VkExtent2D extent{};
    VkFormat format{};
    VkImageAspectFlags aspects{};

    template<class Api> void release(const Api& a) noexcept {
        if(view) a.DestroyImageView(d,view,nullptr);
        if(image) a.DestroyImage(d,image,nullptr);
        if(memory) a.FreeMemory(d,memory,nullptr);
        *this={};
    }
    template<class Api> bool prepare(const Api& a,VkDevice dev,VkExtent2D size,VkFormat fmt,
                                     bool depth,VkMemoryRequirements& req) noexcept {
        d=dev;extent=size;format=fmt;
        aspects=depth?DepthStencil:VK_IMAGE_ASPECT_COLOR_BIT;
        VkImageCreateInfo i{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        i.imageType=VK_IMAGE_TYPE_2D;i.format=fmt;i.extent={size.width,size.height,1};
        i.mipLevels=1;i.arrayLayers=2;i.samples=VK_SAMPLE_COUNT_1_BIT;
        i.usage=VK_IMAGE_USAGE_TRANSFER_SRC_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT|
            (depth?VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT:VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);
        VkImage created{};
        if(a.CreateImage(dev,&i,nullptr,&created)!=VK_SUCCESS) return false;
        image=created;
        a.GetImageMemoryRequirements(dev,image,&req);
        bytes=req.size;
        return bytes!=0;
    }
    template<class Api> bool bind(const Api& a,const VkPhysicalDeviceMemoryProperties& props,
                                  const VkMemoryRequirements& req) noexcept {
        for(unsigned n=0;n<props.memoryTypeCount;++n) {
            const auto flags=props.memoryTypes[n].propertyFlags;
            if(!(req.memoryTypeBits&(1u<<n)) || !(flags&VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) ||
               (flags&(VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT|VK_MEMORY_PROPERTY_PROTECTED_BIT))) continue;
            VkMemoryDedicatedAllocateInfo dedicated{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO,nullptr,image};
            VkMemoryAllocateInfo alloc{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,&dedicated,bytes,n};
            VkDeviceMemory allocation{};
            if(a.AllocateMemory(d,&alloc,nullptr,&allocation)!=VK_SUCCESS) return false;
            memory=allocation;
            if(a.BindImageMemory(d,image,memory,0)!=VK_SUCCESS) return false;
            VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
            vi.image=image;vi.format=format;vi.viewType=VK_IMAGE_VIEW_TYPE_2D_ARRAY;
            vi.subresourceRange={aspects,0,1,0,2};
            VkImageView created{};
            if(a.CreateImageView(d,&vi,nullptr,&created)!=VK_SUCCESS) return false;
            view=created;
            return true;
        }
        return false;
    }
    template<class Api> bool create(const Api& a,VkDevice dev,const VkPhysicalDeviceMemoryProperties& props,
                                   VkExtent2D size,VkFormat fmt,bool depth,VkDeviceSize budget) noexcept {
        VkMemoryRequirements req{};
        return prepare(a,dev,size,fmt,depth,req) && bytes<=budget && bind(a,props,req);
    }
};
using Images=std::array<VkImage,Max>;
using Clears=std::array<VkClearValue,Max>;
using Sides=std::array<const Sidecar*,Max>;

template<class Api> inline VkRenderPass create_pass(const Api& api,VkDevice device,const Pass& p) noexcept {
    if(!p.eligible()) return {};
    auto items=p.items;
    auto refs=p.refs;
    auto z=p.depth;
    constexpr auto ds=VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    constexpr auto col=VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    z.layout=ds;
    for(unsigned k=0;k<p.colors;++k) refs[k].layout=col;
    for(unsigned k=0;k<p.count;++k) {
        auto& item=items[k];
        item.initialLayout=item.finalLayout=k==p.z?ds:col;
        item.storeOp=VK_ATTACHMENT_STORE_OP_STORE;
        if(k==p.z) item.stencilStoreOp=VK_ATTACHMENT_STORE_OP_STORE;
    }
    VkSubpassDescription sub{};
    sub.colorAttachmentCount=p.colors;sub.pColorAttachments=refs.data();sub.pDepthStencilAttachment=&z;
    constexpr uint32_t both=3;
    VkRenderPassMultiviewCreateInfo mv{VK_STRUCTURE_TYPE_RENDER_PASS_MULTIVIEW_CREATE_INFO};
    mv.subpassCount=1;mv.pViewMasks=&both;mv.correlationMaskCount=1;mv.pCorrelationMasks=&both;
    VkRenderPassCreateInfo ci{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,&mv,0,p.count,items.data(),1,&sub};
    VkRenderPass out{};
    return api.CreateRenderPass(device,&ci,nullptr,&out)==VK_SUCCESS?out:VK_NULL_HANDLE;
}
template<class Api> inline VkFramebuffer create_frame(const Api& api,VkDevice dev,VkRenderPass pass,
                                                      const Sides& sides,unsigned count) noexcept {
    std::array<VkImageView,Max> views{};
    for(unsigned i=0;i<count;++i) views[i]=sides[i]->view;
    const auto size=sides[0]->extent;
    VkFramebufferCreateInfo info{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,nullptr,0,pass,count,views.data(),size.width,size.height,1};
    VkFramebuffer out{};
    return api.CreateFramebuffer(dev,&info,nullptr,&out)==VK_SUCCESS?out:VK_NULL_HANDLE;
}

struct Targets {
    Pass pass{};
    VkRenderPass renderPass{};
    VkFramebuffer framebuffer{};
    Sides sides{};
    Images originals{};
    Clears clear{};
    VkExtent2D size{};
    // Preserve the atlas viewport, including its floating-point raster
    // origin. Moving it even by an integral tile can break depth equality
    // with a packed pass. Narrow only the transfer regions of LOAD passes.
    std::array<VkRect2D,2> bounds{};
    bool include_scissors(const VkRect2D* clips) noexcept {
        if(!clips || (size.width&1) || size.width>INT32_MAX || size.height>INT32_MAX) return false;
        for(unsigned e=0;e<2;++e) {
            const auto& c=clips[e];
            if(!c.extent.width || !c.extent.height || c.offset.x<int32_t(e*size.width/2) || c.offset.y<0 ||
               uint64_t(c.offset.x)+c.extent.width>(e+1)*size.width/2 ||
               uint64_t(c.offset.y)+c.extent.height>size.height) return false;
        }
        for(unsigned e=0;e<2;++e) {
            const auto& c=clips[e];
            auto& b=bounds[e];
            if(!b.extent.width) { b=c;continue; }
            const auto right=std::max(b.offset.x+b.extent.width,c.offset.x+c.extent.width);
            const auto bottom=std::max(b.offset.y+b.extent.height,c.offset.y+c.extent.height);
            b.offset.x=std::min(b.offset.x,c.offset.x);
            b.offset.y=std::min(b.offset.y,c.offset.y);
            b.extent={right-b.offset.x,bottom-b.offset.y};
        }
        return true;
    }
    VkRect2D region(unsigned eye) const noexcept {
        if(bounds[eye].extent.width) return bounds[eye];
        return {{int32_t(eye*size.width/2),0},{size.width/2,size.height}};
    }
    uint64_t pixels() const noexcept {
        uint64_t total{};
        for(unsigned eye:{0u,1u}) {
            const auto extent=region(eye).extent;
            total+=uint64_t(extent.width)*extent.height;
        }
        return total;
    }
    // Color locations are not attachment indices. A pass may reorder both
    // the colors and the depth attachment. Only skip proven load-only data.
    unsigned dirty=~0u;
    void include(unsigned colorLocations,bool writesDepthStencil) noexcept {
        if(writesDepthStencil) dirty|=1u<<pass.z;
        for(unsigned j=0;j<pass.colors;++j)
            if(colorLocations&(1u<<j)) dirty|=1u<<pass.refs[j].attachment;
    }

    static VkImageMemoryBarrier barrier(VkImage h,VkImageAspectFlags aspects,unsigned layers,
                                        VkImageLayout from,VkImageLayout to,VkAccessFlags src,VkAccessFlags dst) noexcept {
        return {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,nullptr,src,dst,from,to,
                VK_QUEUE_FAMILY_IGNORED,VK_QUEUE_FAMILY_IGNORED,h,{aspects,0,1,0,layers}};
    }
    bool load(unsigned k) const noexcept {
        // No input attachments or blending are admitted. An unwritten
        // LOAD/STORE color plane stays intact in the original framebuffer.
        if(k!=pass.z && !(dirty&(1u<<k)) && pass.items[k].loadOp==VK_ATTACHMENT_LOAD_OP_LOAD) return false;
        return pass.items[k].loadOp==VK_ATTACHMENT_LOAD_OP_LOAD ||
               (k==pass.z && pass.items[k].stencilLoadOp==VK_ATTACHMENT_LOAD_OP_LOAD);
    }
    bool save(unsigned k) const noexcept {
        if(!(dirty&(1u<<k)) && pass.items[k].loadOp==VK_ATTACHMENT_LOAD_OP_LOAD &&
           (k!=pass.z || pass.items[k].stencilLoadOp==VK_ATTACHMENT_LOAD_OP_LOAD)) return false;
        return pass.items[k].storeOp==VK_ATTACHMENT_STORE_OP_STORE ||
               (k==pass.z && pass.items[k].stencilStoreOp==VK_ATTACHMENT_STORE_OP_STORE);
    }
    // Admission estimate, not measured traffic. Charge D32+S8 separately
    // from the nominal four bytes for each active color attachment.
    uint64_t copy_weight() const noexcept {
        unsigned bytes=0;
        for(unsigned k=0;k<pass.count;++k)
            bytes+=(k==pass.z ? 5u:4u)*(unsigned(load(k))+unsigned(save(k)));
        return pixels()*bytes;
    }
    bool copy_bound(size_t recorded,bool includeDepth=false) const noexcept {
        // Never move several full color surfaces for a handful of draws.
        // Recorded draw calls, not untrusted indirect instance counts.
        return (pass.colors || includeDepth) && copy_weight()>(uint64_t(recorded)<<20);
    }
    // One fully verified opaque target, never a deferred MRT, UI or alpha
    // pass. Limit both total bytes and bytes per recorded indexed draw.
    bool compact_opaque(size_t recorded) const noexcept {
        if(recorded<12 || (recorded<16 && copy_weight()>(24ull<<20)) ||
           !pass.eligible() || pass.colors!=1 || !pixels() ||
           pixels()>2688ull*1512 || copy_weight()>CompactBudget::limit) return false;
        const auto i=pass.refs[0].attachment;
        const auto format=pass.items[i].format;
        if(format!=VK_FORMAT_R16G16_SFLOAT) return false;
        for(unsigned k=0;k<pass.count;++k) {
            const auto& a=pass.items[k];
            if(a.loadOp!=VK_ATTACHMENT_LOAD_OP_LOAD || a.storeOp!=VK_ATTACHMENT_STORE_OP_STORE) return false;
        }
        return save(i) && load(i) && copy_weight()<=recorded*(9ull<<19);
    }
    template<class Api> void transfer(const Api& a,VkCommandBuffer cb,unsigned k,bool unpack) const noexcept {
        const auto& item=pass.items[k];
        const auto& side=*sides[k];
        // Both images have the same format. Transfer depth + stencil in
        // one image region per eye when both operations are requested.
        VkImageAspectFlags aspects{};
        if(unpack ? item.loadOp==VK_ATTACHMENT_LOAD_OP_LOAD : item.storeOp==VK_ATTACHMENT_STORE_OP_STORE)
            aspects|=k==pass.z?VK_IMAGE_ASPECT_DEPTH_BIT:VK_IMAGE_ASPECT_COLOR_BIT;
        if(k==pass.z && (unpack ? item.stencilLoadOp==VK_ATTACHMENT_LOAD_OP_LOAD :
                                  item.stencilStoreOp==VK_ATTACHMENT_STORE_OP_STORE))
            aspects|=VK_IMAGE_ASPECT_STENCIL_BIT;
        if(!aspects) return;
        std::array<VkImageCopy,2> copies{};
        for(unsigned eye:{0u,1u}) {
            auto& c=copies[eye];
            const auto r=region(eye);
            c.srcOffset=c.dstOffset={r.offset.x,r.offset.y,0};
            c.srcSubresource={aspects,0,unpack?0:eye,1};
            c.dstSubresource={aspects,0,unpack?eye:0,1};
            c.extent={r.extent.width,r.extent.height,1};
        }
        a.CmdCopyImage(cb,unpack?originals[k]:side.image,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
              unpack?side.image:originals[k],VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,2,copies.data());
    }

    // Called immediately after the original, now empty, load/store pass.
    // All resources and draws have been checked before skipping its secondaries.
    template<class Api,class Draw> void record(const Api& a,VkCommandBuffer cb,Draw draw,
                                              VkSubpassContents contents=VK_SUBPASS_CONTENTS_INLINE) const noexcept {
        constexpr auto src=VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,dst=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        constexpr auto tr=VK_ACCESS_TRANSFER_READ_BIT,tw=VK_ACCESS_TRANSFER_WRITE_BIT;
        constexpr auto rw=VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT;
        constexpr auto all=VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,copy=VK_PIPELINE_STAGE_TRANSFER_BIT;
        std::array<VkImageMemoryBarrier,2*Max> bs{};
        unsigned n=0;
        const auto flush=[&](VkPipelineStageFlags before,VkPipelineStageFlags after) {
            if(n) a.CmdPipelineBarrier(cb,before,after,0,0,nullptr,0,nullptr,n,bs.data());
            n=0;
        };
        auto layout=[&](unsigned k) {return k==pass.z?VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL:
                                                      VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;};
        for(unsigned k=0;k<pass.count;++k) {
            auto& s=*sides[k];
            if(!load(k)) continue;
            bs[n++]=barrier(originals[k],s.aspects,1,pass.items[k].finalLayout,src,rw,tr);
            bs[n++]=barrier(s.image,s.aspects,2,VK_IMAGE_LAYOUT_UNDEFINED,dst,0,tw);
        }
        flush(all,copy);
        for(unsigned k=0;k<pass.count;++k) {
            auto& s=*sides[k];
            if(load(k)) {
                transfer(a,cb,k,true);
                // A read-only depth binding may still refer to the packed
                // image while the multiview framebuffer is active.
                bs[n++]=barrier(originals[k],s.aspects,1,src,pass.items[k].finalLayout,tr,rw);
            }
            bs[n++]=barrier(s.image,s.aspects,2,load(k)?dst:VK_IMAGE_LAYOUT_UNDEFINED,layout(k),load(k)?tw:0,rw);
        }
        flush(all,all);
        VkRenderPassBeginInfo begin{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,nullptr,renderPass,framebuffer,
                                    {{0,0},size},pass.count,clear.data()};
        a.CmdBeginRenderPass(cb,&begin,contents);
        draw();
        a.CmdEndRenderPass(cb);
        for(unsigned k=0;k<pass.count;++k) {
            auto& s=*sides[k];
            auto orig=pass.items[k].finalLayout;
            if(save(k)) {
                bs[n++]=barrier(s.image,s.aspects,2,layout(k),src,rw,tr);
                bs[n++]=barrier(originals[k],s.aspects,1,orig,dst,rw,tw);
            }
        }
        flush(all,copy);
        for(unsigned k=0;k<pass.count;++k) if(save(k)) {
            transfer(a,cb,k,false);
            bs[n++]=barrier(originals[k],sides[k]->aspects,1,dst,pass.items[k].finalLayout,tw,rw);
        }
        flush(copy,all);
    }
};
} // namespace detroitvr::mv
