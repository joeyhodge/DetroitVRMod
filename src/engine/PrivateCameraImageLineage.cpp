#include "PrivateCameraImageLineage.hpp"

#include <algorithm>
#include <limits>

namespace detroitvr {
namespace {
bool valid(const PrivateCameraImageLineage::Operation& op) {
    return op.queue && op.submit && op.command && op.recording && op.event;
}
bool before(const PrivateCameraImageLineage::Operation& a,const PrivateCameraImageLineage::Operation& b) {
    if (!valid(a) || !valid(b) || a.queue!=b.queue || a.submit>b.submit) return false;
    if (a.submit<b.submit) return true;
    if (a.execution || b.execution)
        return a.execution && b.execution && a.execution<b.execution;
    // Different commands in one submit need an adapter-proven order, not a
    // comparison between unrelated per-command event numbers. Refuse for now.
    return a.command==b.command && a.recording==b.recording && a.event<b.event;
}
bool overlap(const PrivateCameraImageLineage::Resource& a,const PrivateCameraImageLineage::Resource& b) {
    if (a.swapchain || b.swapchain)
        return a.handle==b.handle && a.generation==b.generation;
    if (a.allocation!=b.allocation || a.allocation_generation!=b.allocation_generation) return false;
    return a.offset>=b.offset ? a.offset-b.offset<b.size : b.offset-a.offset<a.size;
}
}
bool PrivateCameraImageLineage::begin(Camera camera,std::span<const Member> members) {
    m_healthy=false; m_finished=false; m_target.reset(); m_resources.clear(); m_contents.clear(); m_required.clear();
    if (!camera.transaction || !camera.source || !camera.source_generation || !camera.pose || camera.eye>1 ||
        !camera.eye_state.valid() || members.empty() || members.size()>256) return false;
    bool generated=false,direct=false;
    for (const auto& member:members) {
        if (member.route!=Route::Generated && member.route!=Route::Direct) return false;
        if (!m_required.emplace(member.id,member.route).second) return false;
        generated |= member.route==Route::Generated; direct |= member.route==Route::Direct;
    }
    if (!generated || !direct) return false;
    m_camera=camera; m_healthy=true; return true;
}
bool PrivateCameraImageLineage::resource(Resource resource) {
    const bool backing = resource.swapchain ?
        resource.kind==Kind::Image && resource.swapchain_generation && !resource.allocation &&
            !resource.allocation_generation && !resource.offset && !resource.size :
        resource.allocation && resource.allocation_generation && resource.size &&
            resource.offset<=UINT64_MAX-resource.size && !resource.swapchain_generation && !resource.image_index;
    if (!m_healthy || m_finished || !resource.handle || !resource.generation || !backing ||
        (resource.kind!=Kind::Buffer && resource.kind!=Kind::Image) ||
        (resource.kind==Kind::Image && (!resource.width || !resource.height || !resource.format))) return false;
    if (!m_resources.contains(resource.handle) && m_resources.size()>=4096) { m_healthy=false; return false; }
    // Registering a reused handle without an observed destruction is unknown.
    if (const auto old=m_resources.find(resource.handle);old!=m_resources.end()) {
        if (old->second==resource) return true;
        m_healthy=false; return false;
    }
    m_resources[resource.handle]=resource; return true;
}
void PrivateCameraImageLineage::invalidate(uint64_t handle) {
    const auto it=m_resources.find(handle);
    if (it==m_resources.end()) { m_healthy=false; return; }
    std::erase_if(m_contents,[&](const auto& p){return overlap(it->second,p.second.resource);});
}
void PrivateCameraImageLineage::destroy(uint64_t handle) {
    invalidate(handle); m_resources.erase(handle);
    if (m_target && m_target->image==handle) m_target.reset();
}
PrivateCameraImageLineage::Version PrivateCameraImageLineage::write(
    uint64_t destination,Operation operation,std::span<const Read> reads,std::optional<Member> producer,
    std::span<const Producer> contributing_draws,Version observed_version,bool certified_independent) {
    if (!m_healthy || m_finished) return 0;
    const auto destination_resource=m_resources.find(destination);
    auto reject=[&]() -> Version { invalidate(destination); return 0; };
    if (destination_resource==m_resources.end() || !valid(operation) || reads.size()>256 ||
        contributing_draws.size()>max_producers || m_sequence==UINT64_MAX) return reject();
    Contents contents{destination_resource->second,operation};
    if(certified_independent && (producer || !contributing_draws.empty() || !observed_version)) return reject();
    if (const auto old=m_contents.find(destination);old!=m_contents.end() && !before(old->second.operation,operation)) return reject();
    for (const auto& read:reads) {
        const auto source=std::find_if(m_contents.begin(),m_contents.end(),[&](const auto& p){return p.second.version==read.version;});
        if (!read.version || !read.dependency || source==m_contents.end() || !before(source->second.operation,operation)) return reject();
        for(const auto& p:source->second.producers) {
            contents.producers.insert(p);
            if(contents.producers.size()>max_producers) return reject();
        }
        for(const auto& sample:source->second.samples) {
            contents.samples.insert(sample);
            if(contents.samples.size()>max_samples) return reject();
        }
        if(certified_independent && !source->second.certified_independent) return reject();
        if(read.sample_reader && !read.sample) return reject();
        if(read.sample) {
            const auto& parent=source->second;
            const auto& reader=read.sample_reader ? *read.sample_reader : operation;
            if(!read.sample->valid() || !parent.observed_version || parent.resource.kind!=Kind::Image ||
                !before(parent.operation,reader) ||
                (reader!=operation && (!reader.execution || !operation.execution ||
                    reader.submit!=operation.submit || !before(reader,operation)))) return reject();
            contents.samples.insert({parent.operation,reader,parent.resource.handle,parent.resource.generation,
                parent.observed_version,read.dependency,*read.sample,!parent.producers.empty(),parent.certified_independent});
            if(contents.samples.size()>max_samples) return reject();
        }
    }
    const auto add=[&](const Producer& p) {
        const auto found=m_required.find(p.member.id);
        if(found==m_required.end() || found->second!=p.member.route) return false;
        contents.producers.insert(p);
        return contents.producers.size()<=max_producers;
    };
    if(producer && !add({*producer,operation})) return reject();
    for(const auto& draw:contributing_draws)
        if(!draw.operation.execution || !operation.execution || draw.operation.submit!=operation.submit ||
            !before(draw.operation,operation) || !add(draw)) return reject();
    // Resolve all reads BEFORE invalidating aliases (attachment LOAD / blend).
    invalidate(destination);
    contents.version=++m_sequence;
    contents.observed_version=observed_version;
    contents.certified_independent=certified_independent;
    m_contents[destination]=std::move(contents);
    return m_sequence;
}
bool PrivateCameraImageLineage::acquire(Target target) {
    if (!m_healthy || m_finished || m_target || !target.swapchain || !target.generation || !target.acquire || !target.image) return false;
    const auto resource=m_resources.find(target.image);
    if (resource==m_resources.end() || resource->second.kind!=Kind::Image) return false;
    const auto& image=resource->second;
    if (image.swapchain && (image.swapchain!=target.swapchain || image.swapchain_generation!=target.resource_generation ||
        image.image_index!=target.index)) return false;
    if (!image.swapchain && target.resource_generation) return false;
    // A new acquisition cannot inherit pixels from an earlier acquisition.
    invalidate(target.image); m_target=target; return true;
}
std::optional<PrivateCameraImageLineage::Link> PrivateCameraImageLineage::finish(
    uint64_t image,Read visible,Operation present_dependency) {
    const auto c=m_contents.find(image);
    if(c==m_contents.end() || !before(c->second.operation,present_dependency)) return {};
    return finish_presented(image,visible,c->second.operation);
}

std::optional<PrivateCameraImageLineage::Link> PrivateCameraImageLineage::finish_presented(
    uint64_t image,Read visible,Operation store) {
    if (!m_healthy || m_finished || !m_target || image!=m_target->image) return {};
    const auto c=m_contents.find(image);
    if (c==m_contents.end() || !visible.version || !visible.dependency || c->second.version!=visible.version ||
        c->second.operation!=store) return {};
    for (const auto& [id,route]:m_required) {
        const Member member{id,route};
        const auto first=c->second.producers.lower_bound({member,{}});
        if(first==c->second.producers.end() || first->member!=member) return {};
    }
    m_finished=true;
    Link link{m_camera,*m_target,c->second.resource,c->second.operation,visible.version,visible.dependency};
    for (const auto& [id,route]:m_required) link.members.push_back({id,route});
    link.producers.assign(c->second.producers.begin(),c->second.producers.end());
    link.samples.assign(c->second.samples.begin(),c->second.samples.end());
    return link;
}

} // namespace detroitvr
