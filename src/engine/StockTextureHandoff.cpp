#include "StockTextureHandoff.hpp"
#include "StockTextureUpload.hpp"

#include <algorithm>

namespace detroitvr {
namespace {
using R=PrivateCameraResources;
using K=R::Submission::Execution::Kind;
using E=R::Submission::Execution;
constexpr auto wait_stage=VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
constexpr auto transfer=VK_PIPELINE_STAGE_TRANSFER_BIT;
constexpr auto tw=VK_ACCESS_TRANSFER_WRITE_BIT;
constexpr auto sr=VK_ACCESS_SHADER_READ_BIT;
constexpr uint32_t max_mips=16;

bool zero(VkOffset3D x) {return !x.x && !x.y && !x.z;}
bool equal_extent(VkExtent3D a,VkExtent3D b) {return a.width==b.width && a.height==b.height && a.depth==b.depth;}
bool simple(const E& e) {return e.recording && e.command && e.event && !e.inherited_scope && !e.execute_event;}
bool exact_mip(const R::ImageSlice& a,const VkImageSubresourceLayers& r,uint32_t mip) {
    return a.subresource.aspectMask==VK_IMAGE_ASPECT_COLOR_BIT && r.aspectMask==a.subresource.aspectMask &&
        r.mipLevel==mip && a.subresource.baseMipLevel==mip && a.subresource.levelCount==1 &&
        !r.baseArrayLayer && r.layerCount==1 && !a.subresource.baseArrayLayer && a.subresource.layerCount==1;
}
const R::ImageSlice* barrier(const E& e,VkImageLayout old_layout,VkImageLayout new_layout,
    VkPipelineStageFlags src,VkPipelineStageFlags dst,VkAccessFlags from,VkAccessFlags to) {
    if(!simple(e) || e.kind!=K::Barrier || e.index>=e.recording->barriers.size()) return nullptr;
    const auto& b=e.recording->barriers[e.index];
    if(b.order!=e.event || !b.declarations_complete || b.flags || b.inside_render_pass || !b.memory.empty() ||
        !b.buffers.empty() || b.images.size()!=1 || b.source_stages!=src || b.destination_stages!=dst) return nullptr;
    const auto& i=b.images.front();
    const auto& d=i.declaration;const auto& r=d.subresourceRange;
    if(!i.resource || d.pNext || d.image!=i.resource->image || d.srcQueueFamilyIndex!=VK_QUEUE_FAMILY_IGNORED ||
        d.dstQueueFamilyIndex!=VK_QUEUE_FAMILY_IGNORED || d.oldLayout!=old_layout || d.newLayout!=new_layout ||
        d.srcAccessMask!=from || d.dstAccessMask!=to || r.aspectMask!=VK_IMAGE_ASPECT_COLOR_BIT || r.baseMipLevel ||
        r.baseArrayLayer || r.levelCount!=VK_REMAINING_MIP_LEVELS || r.layerCount!=VK_REMAINING_ARRAY_LAYERS) return nullptr;
    return &*i.resource;
}
bool one_primary(const R::Submission& s) {
    return s.batches.size()==1 && s.batches[0].commands.size()==1 && s.batches[0].waits.empty() && s.batches[0].signals.empty();
}
bool family(const R::ImageSlice& i,uint32_t family) {
    const auto families=std::span(i.concurrent_families).first(i.concurrent_family_count);
    return std::ranges::find(families,family)!=families.end();
}
bool full_chain(const R::ImageSlice& i) {
    return !i.subresource.baseMipLevel && i.subresource.levelCount>=2 && i.subresource.levelCount<=max_mips;
}
bool same_chain(const R::ImageSlice& a,const R::ImageSlice& b) {
    return a.subresource.levelCount==b.subresource.levelCount && equal_extent(a.extent,b.extent);
}
}

bool StockTextureHandoff::texture(const R::ImageSlice& i) {
    return i.image && i.image_generation && i.allocation && i.allocation_generation && i.memory_size &&
        i.memory_size<=UINT64_MAX-i.memory_offset && !i.swapchain && i.dimension==VK_IMAGE_TYPE_2D &&
        i.samples==VK_SAMPLE_COUNT_1_BIT && i.extent.width && i.extent.height && i.extent.depth==1 &&
        i.subresource.aspectMask==VK_IMAGE_ASPECT_COLOR_BIT && !i.subresource.baseArrayLayer && i.subresource.layerCount==1 &&
        i.usage==(VK_IMAGE_USAGE_TRANSFER_SRC_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT|VK_IMAGE_USAGE_SAMPLED_BIT) &&
        i.sharing==VK_SHARING_MODE_CONCURRENT && i.concurrent_family_count>=2 && i.concurrent_family_count<=i.concurrent_families.size() &&
        i.storage_format==i.format && (i.format==VK_FORMAT_BC1_RGB_SRGB_BLOCK || i.format==VK_FORMAT_BC1_RGB_UNORM_BLOCK ||
            i.format==VK_FORMAT_BC3_SRGB_BLOCK || i.format==VK_FORMAT_BC3_UNORM_BLOCK || i.format==VK_FORMAT_BC4_UNORM_BLOCK);
}
bool StockTextureHandoff::same(const R::ImageSlice& a,const R::ImageSlice& b) {
    return a.image==b.image && a.image_generation==b.image_generation && a.allocation==b.allocation &&
        a.allocation_generation==b.allocation_generation && a.memory_offset==b.memory_offset && a.memory_size==b.memory_size &&
        a.storage_format==b.storage_format;
}
std::optional<StockTextureHandoff::Ticket> StockTextureHandoff::seed(const R::Submission& s) {
    if(!one_primary(s) || s.execution_order.size()!=2) return {};
    const auto* image=barrier(s.execution_order[0],VK_IMAGE_LAYOUT_UNDEFINED,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,transfer,transfer,tw,tw);
    const auto& e=s.execution_order[1];
    if(!image || !texture(*image) || !full_chain(*image) || !family(*image,s.family) || !simple(e) || e.kind!=K::ImageMutation ||
        e.command!=s.execution_order[0].command || e.index>=e.recording->image_mutations.size()) return {};
    const auto& m=e.recording->image_mutations[e.index];
    const auto count=m.regions.size();
    if(m.order!=e.event || !m.resources_complete || !m.source || !m.source->buffer || !m.source->allocation ||
        !m.source->buffer_generation || !m.source->allocation_generation || m.source->allocation==image->allocation ||
        !(m.upload_source_usage&VK_BUFFER_USAGE_TRANSFER_SRC_BIT) ||
        m.layout!=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL || m.destination!=image->image ||
        !count || count>=image->subresource.levelCount || m.images.size()!=count ||
        m.kind!=R::ImageMutation::Kind::BufferUpload) return {};
    // The game may seed more than mip zero. Require the exact prefix, not
    // merely the same texture or region count, before authorizing a handoff.
    uint32_t seen{};
    for(size_t n{};n<count;++n) {
        const auto& region=m.regions[n];
        const auto& slice=m.images[n];
        const auto mip=region.imageSubresource.mipLevel;
        if(mip>=count || (seen&(1u<<mip)) || !same(*image,slice) ||
            !exact_mip(slice,region.imageSubresource,mip) || !zero(region.imageOffset)) return {};
        const VkExtent3D extent{std::max(1u,image->extent.width>>mip),std::max(1u,image->extent.height>>mip),1};
        if(!equal_extent(extent,slice.extent) || !equal_extent(extent,region.imageExtent) ||
            !stock_texture_upload_fits(image->storage_format,region,extent,m.source->size)) return {};
        seen|=1u<<mip;
    }
    return Ticket{*image,s.queue,static_cast<uint32_t>(count)};
}
std::optional<R::ImageSlice> StockTextureHandoff::release(const R::Submission& s) {
    if(!one_primary(s) || s.execution_order.size()!=1) return {};
    const auto* i=barrier(s.execution_order.front(),VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
        transfer,wait_stage,tw,sr);
    if(!i || !texture(*i) || !family(*i,s.family) || !full_chain(*i)) return {};
    return *i;
}
const R::ImageSlice* StockTextureHandoff::stitch(const R::Submission& s,size_t at,uint32_t seed_mips) {
    const auto& steps=s.execution_order;
    if(!at) return nullptr;
    const auto& e=steps[at];
    if(e.kind!=K::Transfer || !simple(e) || e.index>=e.recording->transfers.size()) return nullptr;
    const auto& previous=steps[at-1];
    if(previous.command!=e.command || previous.recording!=e.recording || previous.batch!=e.batch) return nullptr;
    const auto* i=barrier(steps[at-1],VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        wait_stage,transfer,sr,tw);
    // This dependency protects the transition and copy; a subsequent
    // sampled-layout release is checked independently by the image ledger.
    if(!i || !texture(*i) || !family(*i,s.family) || !full_chain(*i) ||
        !seed_mips || seed_mips>=i->subresource.levelCount) return nullptr;
    const auto& t=e.recording->transfers[e.index];
    if(t.order!=e.event || !t.resources_complete || t.kind!=R::ImageTransfer::Kind::Copy || t.source==t.destination ||
        t.destination!=i->image || t.source_layout!=VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL ||
        t.destination_layout!=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL || t.resources.size()!=t.copies.size() ||
        t.copies.size()!=i->subresource.levelCount-seed_mips) return nullptr;
    for(uint32_t n{};n<t.copies.size();++n) {
        const auto& [old,mip]=t.resources[n];const auto& r=t.copies[n];
        if(!texture(old) || !family(old,s.family) || old.image!=t.source || old.storage_format!=i->storage_format || !same(*i,mip) ||
            (old.allocation==i->allocation && (old.allocation_generation!=i->allocation_generation ||
                (old.memory_offset<i->memory_offset+i->memory_size && i->memory_offset<old.memory_offset+old.memory_size))) ||
            !exact_mip(old,r.srcSubresource,n) || !exact_mip(mip,r.dstSubresource,n+seed_mips) || !zero(r.srcOffset) ||
            !zero(r.dstOffset) || !equal_extent(old.extent,r.extent) || !equal_extent(mip.extent,r.extent)) return nullptr;
    }
    return i;
}

void StockTextureHandoff::Plan::use_synchronization(R::Submission& submit) noexcept {
    if(headers.empty()) return;
    for(size_t n{};n<synchronization.size();++n) {
        auto& b=submit.batches[n];auto& changed=synchronization[n];
        b.waits=std::move(changed.waits);b.wait_stages=std::move(changed.wait_stages);b.signals=std::move(changed.signals);
    }
}

StockTextureHandoff::Plan StockTextureHandoff::prepare(const R::Submission* s,VkQueue queue,
    std::span<const VkSubmitInfo> app,const std::function<VkSemaphore()>& create) try {
    Plan plan;
    ++m_counters.submits;
    if(m_poisoned || !queue) return plan;
    const bool understood=s && s->recordings_current && !s->replacement && s->queue==queue && s->batches.size()==app.size();
    if(!m_wait_free.contains(queue) && m_wait_free.size()>=32) {m_poisoned=true;return {};}
    auto& independent=m_wait_free.try_emplace(queue,true).first->second;
    independent &= understood && std::ranges::none_of(app,[](const auto& b){return b.pNext || b.waitSemaphoreCount;});
    if(understood && independent) independent &= std::ranges::none_of(s->execution_order,[](const auto& e) {
        if(e.kind!=K::ImageMutation) return false;
        return !e.recording || e.index>=e.recording->image_mutations.size() ||
            e.recording->image_mutations[e.index].kind==R::ImageMutation::Kind::EventWait;
    });
    if(!understood) {++m_counters.unknown;return plan;}
    if(!independent) ++m_counters.nonindependent;
    if(auto ticket=seed(*s)) {
        ++m_counters.seed_matches;
        if(independent) plan.seed=std::move(ticket); else ++m_counters.seed_blocked;
    }

    const auto header_copy=[&] {
        if(!plan.headers.empty()) return;
        plan.headers.assign(app.begin(),app.end());plan.synchronization.resize(app.size());
        for(size_t n{};n<app.size();++n) {
            auto& b=plan.synchronization[n];const auto& a=s->batches[n];
            b.waits=a.waits;b.signals=a.signals;b.wait_stages=a.wait_stages;
        }
    };
    if(auto i=release(*s)) {
        ++m_counters.release_matches;
        if(!independent || m_owned_count>=m_owned.size()) ++m_counters.release_blocked;
        else {
        const auto old=m_tickets.find(i->image);
        if(old!=m_tickets.end() && old->second.producer==queue && !old->second.signal &&
            same(old->second.image,*i) && same_chain(old->second.image,*i)) {
            header_copy();
            if(const auto signal=create()) {
                m_owned[m_owned_count++]=signal;
                plan.release=Ticket{*i,queue,old->second.seed_mips,signal};plan.synchronization[0].signals.push_back(signal);
                ++m_counters.signals_planned;
            } else plan.headers.clear();
        } else ++m_counters.missing_seed;
        }
    }
    if(!plan.release && !m_tickets.empty()) for(size_t n{};n<s->execution_order.size();++n) {
        const auto& e=s->execution_order[n];
        if(e.kind!=K::Transfer || !e.recording || e.index>=e.recording->transfers.size() ||
            e.batch>=app.size() || app[e.batch].pNext) continue;
        const auto old=m_tickets.find(e.recording->transfers[e.index].destination);
        if(old==m_tickets.end() || !old->second.signal || old->second.producer==queue ||
            !m_wait_free.contains(old->second.producer) || !m_wait_free.at(old->second.producer) ||
            std::ranges::find(plan.used,old->second.signal)!=plan.used.end()) continue;
        const auto* i=stitch(*s,n,old->second.seed_mips);
        if(!i || !same(old->second.image,*i) || !same_chain(old->second.image,*i)) continue;
        header_copy();auto& b=plan.synchronization[e.batch];
        if(b.waits.size()>=256) continue;
        b.waits.push_back(old->second.signal);b.wait_stages.push_back(wait_stage);plan.used.push_back(old->second.signal);
        ++m_counters.waits_planned;
    }
    if(!plan.release && plan.used.empty()) plan.headers.clear();
    if(!plan.used.empty()) independent=false;
    for(size_t n{};n<plan.headers.size();++n) {
        auto& h=plan.headers[n];const auto& b=plan.synchronization[n];
        h.waitSemaphoreCount=static_cast<uint32_t>(b.waits.size());h.pWaitSemaphores=b.waits.data();h.pWaitDstStageMask=b.wait_stages.data();
        h.signalSemaphoreCount=static_cast<uint32_t>(b.signals.size());h.pSignalSemaphores=b.signals.data();
    }
    return plan;
} catch(...) {m_poisoned=true;return {};}

void StockTextureHandoff::complete(const Plan& plan,bool accepted) noexcept try {
    if(!accepted) {++m_counters.failed;m_poisoned=true;return;}
    m_counters.accepted_waits+=plan.used.size();
    if(plan.seed && (m_tickets.size()<4096 || m_tickets.contains(plan.seed->image.image)))
        m_tickets[plan.seed->image.image]=*plan.seed;
    if(plan.release) m_tickets.at(plan.release->image.image)=*plan.release;
    if(!plan.used.empty()) std::erase_if(m_tickets,[&](const auto& entry) {
        return std::ranges::find(plan.used,entry.second.signal)!=plan.used.end();
    });
} catch(...) {m_poisoned=true;}

void StockTextureHandoff::unrelated_queue_operation(VkQueue queue) try {
    if(!m_wait_free.contains(queue) && m_wait_free.size()>=32) {m_poisoned=true;return;}
    m_wait_free[queue]=false;
} catch(...) {m_poisoned=true;}

void StockTextureHandoff::retire(const std::function<void(VkSemaphore)>& destroy) noexcept {
    for(size_t n{};n<m_owned_count;++n) if(destroy) destroy(m_owned[n]);
    m_owned_count=0;m_tickets.clear();m_wait_free.clear();m_poisoned=false;m_counters={};
}
} // namespace detroitvr
