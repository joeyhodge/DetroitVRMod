#include "PrivateCameraConsumers.hpp"

#include <algorithm>
#include <map>
#include <set>

namespace detroitvr {
namespace {
bool overlap(VkDeviceSize a, VkDeviceSize as, VkDeviceSize b, VkDeviceSize bs) {
    return a <= b ? b-a < as : a-b < bs;
}
bool same_set(const PrivateCameraResources::BoundSet& a, const PrivateCameraResources::BoundSet& b) {
    return a.set==b.set && a.allocation_generation==b.allocation_generation && a.binding_generation==b.binding_generation &&
        a.layout==b.layout && a.layout_generation==b.layout_generation &&
        a.pool==b.pool && a.pool_generation==b.pool_generation && a.pipeline_layout==b.pipeline_layout &&
        a.pipeline_layout_generation==b.pipeline_layout_generation && a.index==b.index && a.offsets==b.offsets;
}
}

bool PrivateCameraConsumers::activate(PrivateCameraRecordingOwner& owner, PrivateCameraGpuDispatch api, uint64_t transaction, std::span<const Route> routes) try {
    std::scoped_lock lock(m_mutex);
    if (m_transaction || !api.valid() || !owner.stream_camera(transaction)) return false;
    m_api=api;m_transaction=transaction;
    if (extend_locked(owner,routes)) return true;
    reject(owner);return false;
} catch (...) { std::scoped_lock lock(m_mutex);owner.abandon(transaction);reject(owner);return false; }

bool PrivateCameraConsumers::extend_locked(PrivateCameraRecordingOwner& owner, std::span<const Route> routes) {
    if (routes.empty() || routes.size()>256 || !owner.stream_camera(m_transaction) ||
        m_lifetime_member<=m_next_member || UINT32_MAX-m_lifetime_member>=256) return false;
    auto prepared=m_routes;
    auto lifetimes=m_route_lifetimes;
    for (size_t i{}; i<routes.size(); ++i) {
        const auto& r=routes[i]; const auto& b=r.original;
        if (!b.buffer || !b.allocation || !b.buffer_generation || !b.allocation_generation || !b.size ||
            !r.replacement || r.replacement.size()!=b.size || r.replacement.buffer()==b.buffer ||
            b.memory_offset>UINT64_MAX-b.size || b.offset>UINT64_MAX-b.size) return false;
        if (!r.replacement.supports(m_api.device,r.role==QuanticCameraBufferRole::PassCamera ?
            VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT : VK_BUFFER_USAGE_STORAGE_BUFFER_BIT)) return false;
        if (r.role==QuanticCameraBufferRole::GeneratedMatrices) {
            if (!r.writer || !r.writer_generation || r.contents || r.producer || b.size%256) return false;
        } else if (r.role==QuanticCameraBufferRole::PassCamera || r.role==QuanticCameraBufferRole::ViewportInput) {
            if (!r.contents || !r.producer || r.writer || r.writer_generation) return false;
        } else return false;
        for (size_t j{}; j<i; ++j) {
            const auto& other=routes[j].original;
            if ((other.allocation==b.allocation && other.allocation_generation==b.allocation_generation &&
                    overlap(b.memory_offset,b.size,other.memory_offset,other.size)) ||
                routes[j].replacement.buffer()==r.replacement.buffer()) return false;
        }
        size_t replace=prepared.size();
        for (size_t j{};j<prepared.size();++j) {
            const auto& old=prepared[j];const auto& other=old.original;
            if (old.replacement.buffer()==r.replacement.buffer()) return false;
            if (other.buffer==b.buffer && other.buffer_generation!=b.buffer_generation) return false;
            if (other.allocation!=b.allocation || other.allocation_generation!=b.allocation_generation ||
                !overlap(b.memory_offset,b.size,other.memory_offset,other.size)) continue;
            // A new CPU publication of the SAME native interval supersedes
            // future binds only. Never replace an in-flight generated output.
            if (r.role==QuanticCameraBufferRole::GeneratedMatrices || r.role!=old.role ||
                b.buffer!=other.buffer || b.buffer_generation!=other.buffer_generation ||
                b.offset!=other.offset || b.size!=other.size || b.memory_offset!=other.memory_offset ||
                r.contents<=old.contents) return false;
            replace=j;
        }
        if (replace==prepared.size()) {
            if (prepared.size()>=256) return false;
            prepared.push_back(r);lifetimes.push_back(m_lifetime_member);
        } else {prepared[replace]=r;lifetimes[replace]=m_lifetime_member;}
    }
    std::vector<PrivateCameraSharedBuffer> buffers;buffers.reserve(routes.size());
    for (const auto& r:routes) buffers.push_back(r.replacement);
    auto lifetime=std::make_unique<PrivateCameraGpuBatch>(m_api);
    if (!lifetime->retain(buffers) || !owner.append(m_transaction,m_lifetime_member,
        PrivateCameraRecordingOwner::MemberRoute::LifetimeOnly,std::move(lifetime))) return false;
    m_routes=std::move(prepared);m_route_lifetimes=std::move(lifetimes);--m_lifetime_member;return true;
}
bool PrivateCameraConsumers::extend(PrivateCameraRecordingOwner& owner, uint64_t transaction, std::span<const Route> routes) try {
    std::scoped_lock lock(m_mutex);
    if (!m_transaction || transaction!=m_transaction) return false;
    if (extend_locked(owner,routes)) return true;
    reject(owner);return false;
} catch (...) { std::scoped_lock lock(m_mutex);reject(owner);return false; }

std::optional<std::vector<PrivateCameraImageLineage::Member>> PrivateCameraConsumers::finish(
    PrivateCameraRecordingOwner& owner, uint64_t transaction) try {
    std::scoped_lock lock(m_mutex);
    if (!m_transaction || transaction!=m_transaction) return {};
    std::vector<PrivateCameraImageLineage::Member> members;
    bool viewport{},direct{},generated{};
    for (const auto& c:m_cache) if(c.consumed) {
        using M=PrivateCameraRecordingOwner::MemberRoute;
        viewport|=c.viewport;direct|=c.direct;generated|=c.generated;
        members.push_back({c.member,c.route==M::DirectPass ? PrivateCameraImageLineage::Route::Direct : PrivateCameraImageLineage::Route::Generated});
    }
    for(const auto& packed:owner.accepted_packed_world_members(transaction)) {
        direct|=packed.route==PrivateCameraImageLineage::Route::Direct;
        generated|=packed.route==PrivateCameraImageLineage::Route::Generated;
        members.push_back(packed);
    }
    if (!owner.stream_camera(transaction) || !viewport || !direct || !generated) {reject(owner);return {};}
    m_transaction=0;m_routes.clear();m_cache.clear();m_route_lifetimes.clear();m_generated_written.clear();m_next_member=0;m_lifetime_member=UINT32_MAX;
    return members;
} catch (...) { std::scoped_lock lock(m_mutex);reject(owner);return {}; }
void PrivateCameraConsumers::reject(PrivateCameraRecordingOwner& owner) {
    if (m_transaction) owner.abandon(m_transaction);
    m_transaction=0;m_routes.clear();m_cache.clear();m_route_lifetimes.clear();m_generated_written.clear();m_next_member=0;m_lifetime_member=UINT32_MAX;
}
void PrivateCameraConsumers::reset(PrivateCameraRecordingOwner& owner) { std::scoped_lock lock(m_mutex);reject(owner); }
bool PrivateCameraConsumers::active() const { std::scoped_lock lock(m_mutex);return m_transaction!=0; }

bool PrivateCameraConsumers::mirror_barriers(PrivateCameraResources& resources, PrivateCameraRecordingOwner& owner,
    VkCommandBuffer command, PFN_vkCmdPipelineBarrier next) {
    std::scoped_lock lock(m_mutex);
    if (!m_transaction) return true;
    const auto fail=[&] { reject(owner);return false; };
    try {
        const auto original=resources.last_barrier(command);
        if (!original || !original->declarations_complete || !original->private_buffers.empty() || !next) return fail();
        std::vector<VkBufferMemoryBarrier> barriers;
        std::vector<PrivateCameraResources::BarrierCommand::PrivateBuffer> changes;
        std::set<uint32_t> lifetimes;
        for (const auto& b:original->buffers) {
            if (!b.resource) return fail();
            const auto& source=*b.resource;
            for (size_t i{};i<m_routes.size();++i) {
                const auto& route=m_routes[i];
                const auto& r=route.original;
                if (source.allocation!=r.allocation || source.allocation_generation!=r.allocation_generation ||
                    !overlap(source.memory_offset,source.size,r.memory_offset,r.size)) continue;
                if (source.buffer!=r.buffer || source.buffer_generation!=r.buffer_generation || !route.replacement ||
                    original->inside_render_pass || b.declaration.pNext ||
                    b.declaration.srcQueueFamilyIndex!=VK_QUEUE_FAMILY_IGNORED ||
                    b.declaration.dstQueueFamilyIndex!=VK_QUEUE_FAMILY_IGNORED || barriers.size()>=256) return fail();
                const auto start=std::max(source.memory_offset,r.memory_offset);
                const auto end=std::min(source.memory_offset+source.size,r.memory_offset+r.size);
                auto private_barrier=b.declaration;
                private_barrier.buffer=route.replacement.buffer();private_barrier.offset=start-r.memory_offset;
                private_barrier.size=end-start;
                auto covered=source;covered.offset+=start-source.memory_offset;covered.memory_offset=start;covered.size=end-start;
                barriers.push_back(private_barrier);changes.push_back({private_barrier,covered,route.replacement,m_transaction});
                lifetimes.insert(m_route_lifetimes[i]);
            }
        }
        if (barriers.empty()) return true; // Global memory barriers already cover the private buffers.
        for (const auto member:lifetimes) if (!owner.bound(command,m_transaction,member)) return fail();
        next(command,original->source_stages,original->destination_stages,original->flags,
            0,nullptr,static_cast<uint32_t>(barriers.size()),barriers.data(),0,nullptr);
        // The extra barrier has actually been recorded, with the original
        // stage/access scope. This is not yet an end-to-end visibility proof.
        if (!resources.mirrored_barriers(command,original->order,changes)) return fail();
        return true;
    } catch (...) { return fail(); }
}

PrivateCameraConsumers::Scope::Scope(PrivateCameraConsumers& parent, PrivateCameraResources& resources,
    PrivateCameraRecordingOwner& owner, std::unique_lock<std::mutex> lock,
    PrivateCameraResources::CommandPoint point, PFN_vkCmdBindDescriptorSets next)
    : m_parent(parent),m_resources(resources),m_owner(owner),m_lock(std::move(lock)),m_point(point),m_next(next) {}

std::unique_ptr<PrivateCameraConsumers::Scope> PrivateCameraConsumers::before(PrivateCameraResources& resources,
    PrivateCameraRecordingOwner& owner, VkCommandBuffer command,
    VkPipelineBindPoint point, PFN_vkCmdBindDescriptorSets next,
    const std::optional<PrivateCameraResources::MotionBinding>& motion) try {
    return before_locked(resources,owner,command,point,next,std::unique_lock(m_mutex),false,motion);
} catch (...) { std::scoped_lock lock(m_mutex);reject(owner);return {}; }

std::unique_ptr<PrivateCameraConsumers::Scope> PrivateCameraConsumers::before_locked(PrivateCameraResources& resources,
    PrivateCameraRecordingOwner& owner, VkCommandBuffer command, VkPipelineBindPoint point,
    PFN_vkCmdBindDescriptorSets next, std::unique_lock<std::mutex> lock, bool defer_bind,
    const std::optional<PrivateCameraResources::MotionBinding>& motion) {
    if (!m_transaction) return {};
    const auto cp=resources.command_point(command,point);
    const auto buffers=resources.buffer_accesses(command,point);
    if (!cp || !buffers || !next || !m_api.valid()) { reject(owner);return {}; }
    auto scope=std::unique_ptr<Scope>(new Scope(*this,resources,owner,std::move(lock),*cp,next));
    struct Group { PrivateCameraResources::BoundSet source; std::vector<size_t> routes;
        std::vector<PrivateCameraBufferBinding> replacements; bool viewport{},direct{},generated{}; };
    try {
        std::map<uint32_t,Group> groups;
        for (const auto& b : *buffers) for (size_t i{};i<m_routes.size();++i) {
            const auto& route=m_routes[i];const auto& src=route.original;
            if (b.allocation!=src.allocation || b.allocation_generation!=src.allocation_generation ||
                !overlap(b.allocation_offset,b.range,src.memory_offset,src.size)) continue;
            if (b.buffer!=src.buffer || b.buffer_generation!=src.buffer_generation || b.offset!=src.offset || b.range!=src.size ||
                !b.camera_role || *b.camera_role!=route.role) { reject(owner);return {}; }
            if (!b.read_only && (route.role!=QuanticCameraBufferRole::GeneratedMatrices || point!=VK_PIPELINE_BIND_POINT_COMPUTE ||
                cp->pipeline!=route.writer || cp->pipeline_generation!=route.writer_generation)) { reject(owner);return {}; }
            if (route.role!=QuanticCameraBufferRole::GeneratedMatrices) {
                const auto cpu=resources.resolve(command,point,b.set,b.binding,b.element,true);
                if (!b.read_only || !cpu || cpu->generation.contents!=route.contents || cpu->producer!=route.producer) { reject(owner);return {}; }
            }
            auto [it,inserted]=groups.try_emplace(b.set);auto& g=it->second;
            if (inserted) {
                auto bound=resources.bound_set(command,point,b.set,true);
                if (!bound) { reject(owner);return {}; }
                g.source=std::move(*bound);
            }
            g.routes.push_back(i);
            g.replacements.push_back({b.binding,b.element,route.replacement.buffer(),b.range,route.replacement});
            g.viewport|=route.role==QuanticCameraBufferRole::ViewportInput || !b.read_only;
            g.direct|=route.role==QuanticCameraBufferRole::PassCamera;
            g.generated|=route.role==QuanticCameraBufferRole::GeneratedMatrices && b.read_only;
        }
        if (groups.empty() && !motion) { scope->m_recorded=true;return {}; }
        const bool feedback=point==VK_PIPELINE_BIND_POINT_GRAPHICS && resources.motion_program_bound(command);
        if(feedback!=motion.has_value() || (motion && (groups.size()!=1 || !groups.contains(0) ||
            !groups.at(0).direct || groups.at(0).replacements.size()!=1 || groups.at(0).replacements.front().binding!=54 ||
            !resources.descriptor_current(groups.at(0).source,false)))) {reject(owner);return {};}
        if (groups.size()>8) { reject(owner);return {}; }
        for (auto& [index,g] : groups) {
            const auto cached=std::find_if(m_cache.begin(),m_cache.end(),[&](const auto& c) {
                if (motion || c.motion || !same_set(c.source,g.source) || c.routes!=g.routes ||
                    c.replacements.size()!=g.replacements.size()) return false;
                if (!resources.descriptor_updates_current(c.descriptor.updates,g.source)) return false;
                for (size_t n{};n<c.replacements.size();++n)
                    if (c.replacements[n].binding!=g.replacements[n].binding || c.replacements[n].element!=g.replacements[n].element ||
                        c.replacements[n].buffer!=g.replacements[n].buffer || c.replacements[n].range!=g.replacements[n].range) return false;
                return true;
            });
            size_t cache_index{};
            if (cached==m_cache.end()) {
                if (m_cache.size()>=256 || m_next_member>=m_lifetime_member) { reject(owner);return {}; }
                m_cache.reserve(m_cache.size()+1);
                auto batch=std::make_unique<PrivateCameraGpuBatch>(m_api);
                if(motion && motion->reset_constants) {
                    VkBuffer buffer{};
                    if(batch->upload_uniform(*motion->reset_constants,buffer)!=VK_SUCCESS) {reject(owner);return {};}
                    auto owned=batch->share(buffer);
                    if(!owned || !resources.observe_private(owned)) {reject(owner);return {};}
                    g.replacements.push_back({53,0,buffer,PrivateMotionReset::bytes,std::move(owned)});
                }
                PrivateCameraDescriptor descriptor;
                const auto& s=g.source;
                const auto route=g.viewport ? PrivateCameraRecordingOwner::MemberRoute::ViewportProducer :
                    g.direct ? PrivateCameraRecordingOwner::MemberRoute::DirectPass : PrivateCameraRecordingOwner::MemberRoute::GeneratedConsumer;
                if (batch->clone_buffers(s.set,s.layout,s.bindings,s.initialized,s.offsets,g.replacements,s.pool_flags,descriptor)!=VK_SUCCESS ||
                    (motion ? !batch->redirect_history_images(descriptor,{&motion->sample,1}) :
                        !resources.register_descriptor_updates(s,descriptor,g.replacements)) ||
                    !owner.append(m_transaction,m_next_member,route,std::move(batch))) { reject(owner);return {}; }
                cache_index=m_cache.size();
                m_cache.push_back({s,g.routes,g.replacements,std::move(descriptor),m_next_member++,route,false,g.viewport,g.direct,
                    g.generated,motion.has_value()});
            } else cache_index=static_cast<size_t>(cached-m_cache.begin());
            const auto& c=m_cache[cache_index];
            scope->m_bindings.push_back({g.source,c.descriptor,{m_transaction,c.member,c.replacements,index,c.descriptor.updates,motion}});
        }
        // Retention for EVERY group precedes the first Vulkan bind.
        for (const auto& b:scope->m_bindings)
            if ((b.change.motion
                    ? !resources.descriptor_current(b.source,false) ||
                        !b.clone.updates.matches(b.source.set,b.source.layout,b.change.replacements,{&b.change.motion->sample,1})
                    : !resources.descriptor_updates_current(b.clone.updates,b.source)) ||
                !owner.bound(command,m_transaction,b.change.member)) { reject(owner);return {}; }
        if (!defer_bind) scope->bind();
        return scope;
    } catch (...) { reject(owner);return {}; }
}

void PrivateCameraConsumers::Scope::bind() {
    m_bound=true;
    for (const auto& b:m_bindings)
        m_next(m_point.command,m_point.bind_point,b.source.pipeline_layout,b.source.index,1,&b.clone.set,
            static_cast<uint32_t>(b.clone.dynamic_offsets.size()),b.clone.dynamic_offsets.data());
}

bool PrivateCameraConsumers::dispatch_generated(PrivateCameraResources& resources, PrivateCameraRecordingOwner& owner,
    VkCommandBuffer command, std::array<uint32_t,3> groups, PFN_vkCmdDispatch dispatch,
    PFN_vkCmdBindDescriptorSets bind, PFN_vkCmdCopyBuffer copy, PFN_vkCmdPipelineBarrier barrier) {
    bool original_recorded{};
    try {
        std::unique_lock lock(m_mutex);
        if (!m_transaction) return false;
        const auto cp=resources.command_point(command,VK_PIPELINE_BIND_POINT_COMPUTE);
        if (!cp) {reject(owner);return false;}
        const Route* route{};
        for (const auto& r:m_routes) if (r.role==QuanticCameraBufferRole::GeneratedMatrices && r.writer==cp->pipeline) {
            if (route || r.writer_generation!=cp->pipeline_generation) {reject(owner);return false;}
            route=&r;
        }
        if (!route) return false;
        const auto program=resources.generated_replay(command,route->original);
        if (!program || !dispatch || !bind || !copy || !barrier || !groups[0] || groups[1]!=1 || groups[2]!=1 ||
            cp->order>UINT64_MAX-5 ||
            std::find(m_generated_written.begin(),m_generated_written.end(),route->replacement.buffer())!=m_generated_written.end() ||
            !route->replacement.supports(m_api.device,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT|VK_BUFFER_USAGE_TRANSFER_DST_BIT) ||
            !resources.observe_private(route->replacement)) {
            reject(owner);return false;
        }
        const auto accesses=resources.buffer_accesses(command,VK_PIPELINE_BIND_POINT_COMPUTE);
        bool private_viewport{};
        if (accesses) for (const auto& b:*accesses) if (b.camera_role==QuanticCameraBufferRole::ViewportInput) {
            const PrivateCameraResources::BufferSlice source{b.buffer,b.allocation,b.buffer_generation,
                b.allocation_generation,b.offset,b.range,b.allocation_offset};
            private_viewport=std::any_of(m_routes.begin(),m_routes.end(),[&](const auto& r){
                return r.role==QuanticCameraBufferRole::ViewportInput && r.original==source;
            });
        }
        if (!private_viewport) {reject(owner);return false;}
        const PrivateCameraResources::RecordedCameraCommand::GeneratedSeed seed{
            *cp,route->original,route->replacement,groups,*program};
        // A second full seed could overwrite private records generated by the
        // first dispatch. Partial/multi-dispatch writers need separate proof.
        m_generated_written.push_back(route->replacement.buffer());
        // Build/retain ALL clones before recording even the first copy. The
        // scope holds this lock until original bindings have been restored.
        auto scope=before_locked(resources,owner,command,VK_PIPELINE_BIND_POINT_COMPUTE,bind,std::move(lock),true);
        if (!scope) return false;
        if (!owner.require_transfer_wait(command)) return false;
        dispatch(command,groups[0],groups[1],groups[2]);
        original_recorded=true;
        resources.shader_command(command,PrivateCameraResources::ShaderCommand::Dispatch,true,true,{},groups);
        resources.potential_shader_writes(command,VK_PIPELINE_BIND_POINT_COMPUTE);
        const auto next=resources.command_point(command,VK_PIPELINE_BIND_POINT_COMPUTE);
        if (!next || next->recording!=cp->recording || next->order!=cp->order+1 ||
            next->pipeline!=cp->pipeline || next->pipeline_generation!=cp->pipeline_generation) return true;
        scope->m_seed=seed;

        VkBufferMemoryBarrier source{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
        source.srcAccessMask=VK_ACCESS_MEMORY_WRITE_BIT;source.dstAccessMask=VK_ACCESS_TRANSFER_READ_BIT;
        source.srcQueueFamilyIndex=source.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
        source.buffer=seed.source.buffer;source.offset=seed.source.offset;source.size=seed.source.size;
        VkBufferMemoryBarrier destination=source;
        destination.buffer=seed.destination.buffer();destination.offset=0;
        destination.srcAccessMask=VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT;
        destination.dstAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;
        const VkBufferMemoryBarrier before_copy[]{source,destination};
        // ALL_COMMANDS also covers preserved slots written earlier on this
        // queue and previous uses of this private allocation. No queue idle.
        barrier(command,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,
            0,nullptr,2,before_copy,0,nullptr);
        resources.pipeline_barrier(command,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,
            {},before_copy,{});
        const VkBufferCopy region{seed.source.offset,0,seed.source.size};
        copy(command,seed.source.buffer,seed.destination.buffer(),1,&region);
        resources.buffer_copy(command,seed.source.buffer,seed.destination.buffer(),region);

        source.srcAccessMask=VK_ACCESS_TRANSFER_READ_BIT;
        source.dstAccessMask=VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT;
        destination.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;
        destination.dstAccessMask=VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT;
        const VkBufferMemoryBarrier after_copy[]{source,destination};
        barrier(command,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,0,
            0,nullptr,2,after_copy,0,nullptr);
        resources.pipeline_barrier(command,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,0,
            {},after_copy,{});
        const auto replacement=resources.command_point(command,VK_PIPELINE_BIND_POINT_COMPUTE);
        if(!replacement || replacement->recording!=cp->recording || replacement->order!=cp->order+4 ||
            replacement->pipeline!=cp->pipeline || replacement->pipeline_generation!=cp->pipeline_generation)
            return true;
        scope->m_point=*replacement;
        scope->bind();
        dispatch(command,groups[0],groups[1],groups[2]);
        resources.shader_command(command,PrivateCameraResources::ShaderCommand::Dispatch,true,true,{},groups);
        destination.srcAccessMask=VK_ACCESS_SHADER_WRITE_BIT;
        destination.dstAccessMask=VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT;
        barrier(command,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,0,
            0,nullptr,1,&destination,0,nullptr);
        if(scope->recorded())
            resources.pipeline_barrier(command,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,0,
                {},{&destination,1},{});
        return true;
    } catch (...) {
        std::scoped_lock lock(m_mutex);reject(owner);
        return original_recorded;
    }
}

void PrivateCameraConsumers::reject_generated_indirect(PrivateCameraResources& resources,
    PrivateCameraRecordingOwner& owner,VkCommandBuffer command) {
    std::scoped_lock lock(m_mutex);
    if (!m_transaction) return;
    const auto cp=resources.command_point(command,VK_PIPELINE_BIND_POINT_COMPUTE);
    if (!cp || std::any_of(m_routes.begin(),m_routes.end(),[&](const auto& r){
        return r.role==QuanticCameraBufferRole::GeneratedMatrices && r.writer==cp->pipeline;
    })) reject(owner);
}

bool PrivateCameraConsumers::Scope::recorded() {
    if (!m_bound || m_recorded || !m_parent.m_transaction) return false;
    std::vector<PrivateCameraResources::RecordedCameraCommand::Redirection> changes;
    try {
        if (m_seed && !m_resources.generated_seeded(m_point,*m_seed)) return false;
        for (const auto& b:m_bindings) changes.push_back(b.change);
        if (!m_resources.redirected(m_point,changes)) return false;
        for (const auto& b:m_bindings)
            if (!m_owner.referenced(m_point.command,b.change.transaction,b.change.member,
                m_point.recording,m_point.order)) return false;
        for (const auto& b:m_bindings) {
            const auto it=std::find_if(m_parent.m_cache.begin(),m_parent.m_cache.end(),[&](const auto& c){return c.member==b.change.member;});
            if (it==m_parent.m_cache.end()) return false;
            it->consumed=true;
        }
        m_recorded=true;return true;
    } catch (...) { return false; }
}
PrivateCameraConsumers::Scope::~Scope() {
    if (m_bound) for (const auto& b:m_bindings)
        m_next(m_point.command,m_point.bind_point,b.source.pipeline_layout,b.source.index,1,&b.source.set,
            static_cast<uint32_t>(b.source.offsets.size()),b.source.offsets.data());
    if (!m_recorded) m_parent.reject(m_owner);
}

} // namespace detroitvr
