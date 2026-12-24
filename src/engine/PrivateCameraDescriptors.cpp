#include "PrivateCameraResources.hpp"

#include <algorithm>
#include <set>

namespace detroitvr {

std::optional<PrivateCameraResources::CommandPoint> PrivateCameraResources::command_point(
    VkCommandBuffer command, VkPipelineBindPoint point) const {
    std::scoped_lock lock(m_mutex);
    const auto c = m_commands.find(command);
    const auto* p = bound_pipeline(command, point);
    if (m_failed || c == m_commands.end() || !c->second.recording || !p || c->second.order == UINT64_MAX) return {};
    return CommandPoint{command, c->second.generation, c->second.order + 1,
        c->second.pipelines.at(point).first, p->generation, point};
}

std::optional<PrivateCameraResources::BoundSet> PrivateCameraResources::bound_set(
    VkCommandBuffer command, VkPipelineBindPoint point, uint32_t index, bool mutable_snapshot) const try {
    std::scoped_lock lock(m_mutex);
    const auto cp = command_point(command, point);
    if (!cp) return {};
    const auto& c = m_commands.at(command);
    const auto bound = c.sets.find({point, index});
    if (bound == c.sets.end()) return {};
    const auto s = m_sets.find(bound->second.set);
    const auto* l = s == m_sets.end() ? nullptr : set_layout(s->second);
    const auto* p = bound_pipeline(command, point);
    if (!l || l->observation_only() || (!mutable_snapshot && !l->cloneable) || !p ||
        s->second.binding_generation != bound->second.set_generation ||
        p->layout != bound->second.layout || p->layout_generation != bound->second.layout_generation) return {};
    BoundSet result{*cp, bound->second.set, s->second.layout, bound->second.layout, s->second.pool,
        s->second.generation, l->generation, p->layout_generation, s->second.pool_generation,
        index, m_pools.at(s->second.pool).flags, l->bindings, {}, bound->second.offsets};
    result.allocation_generation=s->second.allocation_generation;result.binding_generation=s->second.binding_generation;
    s->second.elements.visit([&](auto key,const Element& e) {
        if (!e.initialized) return true;
        if (!result.initialized.empty() && result.initialized.back().binding == key.first &&
            result.initialized.back().first_element + result.initialized.back().count == key.second)
            ++result.initialized.back().count;
        else result.initialized.push_back({key.first, key.second, 1});
        return true;
    });
    return descriptor_current(result,mutable_snapshot) ? std::optional(std::move(result)) : std::nullopt;
} catch (...) { return {}; }

bool PrivateCameraResources::descriptor_current(const BoundSet& snapshot, bool mutable_snapshot) const try {
    std::scoped_lock lock(m_mutex);
    const auto s = m_sets.find(snapshot.set);
    if (m_failed || s == m_sets.end() || s->second.generation != snapshot.generation ||
        s->second.allocation_generation!=snapshot.allocation_generation || s->second.binding_generation!=snapshot.binding_generation ||
        s->second.pool != snapshot.pool || s->second.pool_generation != snapshot.pool_generation ||
        s->second.layout != snapshot.layout || s->second.layout_generation != snapshot.layout_generation) return false;
    const auto* layout = set_layout(s->second);
    const auto pl = m_pipeline_layouts.find(snapshot.pipeline_layout);
    if (!layout || layout->observation_only() || (!mutable_snapshot && !layout->cloneable) || pl == m_pipeline_layouts.end() ||
        pl->second.generation != snapshot.pipeline_layout_generation || snapshot.index >= pl->second.sets.size() ||
        pl->second.sets[snapshot.index] != std::pair(snapshot.layout, snapshot.layout_generation)) return false;
    for (const auto& [_, flags] : layout->binding_flags) if (!mutable_snapshot)
        if (flags & (VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT | VK_DESCRIPTOR_BINDING_UPDATE_UNUSED_WHILE_PENDING_BIT)) return false;
    return s->second.elements.visit([&](auto,const Element& e) {
        if (!e.initialized) return true;
        if (e.type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER || e.type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER ||
            e.type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC || e.type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC) {
            const auto b = m_buffers.find(e.buffer.buffer);
            if (b == m_buffers.end() || !b->second.valid || b->second.generation != e.buffer_generation) return false;
            const auto m = m_memories.find(b->second.memory);
            if (m == m_memories.end() || !m->second.valid || m->second.generation != b->second.allocation_generation) return false;
        } else if (e.type == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER || e.type == VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE ||
            e.type == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE || e.type == VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT) {
            const auto image = image_slice(e.image.imageView);
            if (!image || image->view_generation != e.view_generation) return false;
            if (e.sampler_generation && !sampler_current(e.image.sampler,e.sampler_generation)) return false;
        } else if (e.type != VK_DESCRIPTOR_TYPE_SAMPLER) return false;
        return true;
    });
} catch (...) { return false; }

void PrivateCameraResources::invalidate_descriptor_updates(VkDescriptorSet set) {
    const auto it=m_descriptor_mirrors.find(set);if (it==m_descriptor_mirrors.end()) return;
    for (auto& mirror:it->second) mirror.lease.invalidate();
    m_descriptor_mirror_count-=it->second.size();m_descriptor_mirrors.erase(it);
}
void PrivateCameraResources::collect_descriptor_updates() {
    for (auto it=m_descriptor_mirrors.begin();it!=m_descriptor_mirrors.end();) {
        auto& mirrors=it->second;const auto before=mirrors.size();
        std::erase_if(mirrors,[](const auto& mirror){return !mirror.lease.set();});
        m_descriptor_mirror_count-=before-mirrors.size();
        if (mirrors.empty()) it=m_descriptor_mirrors.erase(it);else ++it;
    }
}
bool PrivateCameraResources::protected_descriptors_current(const DescriptorMirror& mirror,const Set& source) const {
    if (source.allocation_generation!=mirror.allocation || source.layout_generation!=mirror.layout ||
        source.pool_generation!=mirror.pool || !set_layout(source)) return false;
    for (const auto& [key,expected]:mirror.protected_elements) {
        const auto it=source.elements.find(key);if (!it) return false;
        const auto& actual=*it;
        if (!actual.initialized || actual.type!=expected.type || actual.buffer_generation!=expected.buffer_generation ||
            actual.buffer.buffer!=expected.buffer.buffer || actual.buffer.offset!=expected.buffer.offset ||
            actual.buffer.range!=expected.buffer.range) return false;
        const auto b=m_buffers.find(actual.buffer.buffer);
        if (b==m_buffers.end() || !b->second.valid || b->second.generation!=actual.buffer_generation) return false;
        const auto m=m_memories.find(b->second.memory);
        if (m==m_memories.end() || !m->second.valid || m->second.generation!=b->second.allocation_generation) return false;
    }
    return true;
}
bool PrivateCameraResources::register_descriptor_updates(const BoundSet& source,const PrivateCameraDescriptor& clone,
    std::span<const PrivateCameraBufferBinding> replacements) try {
    auto guard=lock();collect_descriptor_updates();
    if (!descriptor_current(source,true) || !clone.set || clone.set==source.set || clone.updates.set()!=clone.set ||
        !clone.updates.current() || !clone.updates.matches(source.set,source.layout,replacements) ||
        replacements.empty() || replacements.size()>128 || m_descriptor_mirror_count>=2048) return false;
    const auto& set=m_sets.at(source.set);
    DescriptorMirror mirror{set.allocation_generation,set.generation,set.layout_generation,set.pool_generation,clone.updates};
    for (const auto& r:replacements) {
        const auto key=std::pair(r.binding,r.element);const auto e=set.elements.find(key);
        if (!e || !e->initialized || !r.shared || r.shared.buffer()!=r.buffer ||
            r.buffer==e->buffer.buffer || !r.range || r.range>r.shared.size() ||
            (e->type!=VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER && e->type!=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER &&
                e->type!=VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC && e->type!=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC) ||
            !mirror.protected_elements.emplace(key,*e).second) return false;
    }
    auto& mirrors=m_descriptor_mirrors[source.set];
    if (std::any_of(mirrors.begin(),mirrors.end(),[&](const auto& v){return v.lease.set()==clone.set;})) return false;
    mirrors.push_back(std::move(mirror));++m_descriptor_mirror_count;return true;
} catch (...) { clone.updates.invalidate();return false; }
bool PrivateCameraResources::descriptor_updates_current(const PrivateCameraDescriptorLease& lease,const BoundSet& source) const try {
    std::scoped_lock lock(m_mutex);
    if (!lease.current() || !descriptor_current(source,true)) return false;
    const auto mirrors=m_descriptor_mirrors.find(source.set);if (mirrors==m_descriptor_mirrors.end()) return false;
    return std::any_of(mirrors->second.begin(),mirrors->second.end(),[&](const auto& v) {
        return v.lease.set()==lease.set() && v.lease.current() && v.contents==source.generation &&
            protected_descriptors_current(v,m_sets.at(source.set));
    });
} catch (...) { return false; }
void PrivateCameraResources::forward_descriptor_updates(const std::map<VkDescriptorSet,DescriptorChange>& changes) {
    for (const auto& [handle,change]:changes) {
        const auto it=m_descriptor_mirrors.find(handle);const auto src=m_sets.find(handle);
        if (it==m_descriptor_mirrors.end()) continue;
        if (src==m_sets.end()) {invalidate_descriptor_updates(handle);continue;}
        for (auto& mirror:it->second) {
            if (!mirror.lease.set()) continue;
            if (change.unsupported || !protected_descriptors_current(mirror,src->second)) mirror.lease.invalidate();
            const auto* layout=set_layout(src->second);
            if (!layout || change.unsupported || src->second.allocation_generation!=mirror.allocation) continue;
            std::vector<CameraDescriptorElements> ranges;
            for (auto key:change.keys) {
                if (mirror.protected_elements.contains(key)) continue;
                if (!ranges.empty() && ranges.back().binding==key.first &&
                    ranges.back().first_element+ranges.back().count==key.second) ++ranges.back().count;
                else ranges.push_back({key.first,key.second,1});
            }
            // Preserve non-camera updates even for a rejected camera receipt.
            // Rejection cannot undo private draws already recorded by Vulkan.
            if (ranges.empty() || mirror.lease.copy_from(handle,ranges)) mirror.contents=src->second.generation;
            else mirror.lease.invalidate();
        }
    }
}

std::optional<std::vector<PrivateCameraResources::ShaderBufferAccess>> PrivateCameraResources::buffer_accesses(
    VkCommandBuffer command, VkPipelineBindPoint point) const try {
    std::scoped_lock lock(m_mutex);
    if (!command_point(command, point)) return {};
    return shader_buffer_accesses(command, point);
} catch (...) { return {}; }

bool PrivateCameraResources::redirected(const CommandPoint& point,
    std::span<const RecordedCameraCommand::Redirection> changes) try {
    std::scoped_lock lock(m_mutex);
    const auto c = m_commands.find(point.command);
    if (m_failed || c == m_commands.end() || !c->second.recording || c->second.generation != point.recording ||
        c->second.order != point.order || c->second.camera_recording.calls.empty() || changes.empty() || changes.size() > 8) return false;
    auto& call = c->second.camera_recording.calls.back();
    if (call.order != point.order || call.pipeline != point.pipeline || call.pipeline_generation != point.pipeline_generation ||
        !call.potential_work || !call.redirections.empty()) return false;
    std::set<uint32_t> sets;
    std::optional<ShaderImageAccess> original_motion;
    std::shared_ptr<ImageAccessList> actual_images;
    size_t bytes = changes.size() * sizeof(RecordedCameraCommand::Redirection);
    for (const auto& change : changes) {
        if (!change.transaction || !change.updates.current() || !sets.insert(change.set).second ||
            change.replacements.empty() || change.replacements.size() > 128) return false;
        std::set<std::pair<uint32_t,uint32_t>> unique;
        for (const auto& r : change.replacements) {
            if (!r.shared || r.buffer != r.shared.buffer() || !r.range || r.range > r.shared.size() ||
                !unique.emplace(r.binding,r.element).second) return false;
            if (std::none_of(call.buffers.begin(), call.buffers.end(), [&](const auto& b) {
                return b.set == change.set && b.binding == r.binding && b.element == r.element && b.range == r.range;
            })) return false;
        }
        if(change.motion) {
            const auto& r=change.motion->sample;
            if(original_motion || changes.size()!=1 || change.set || r.binding || r.element ||
                call.motion_program!=QuanticMotionShader::VelocityReprojection || call.kind!=ShaderCommand::Draw ||
                !call.images || call.images->size()!=2 || r.layout!=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) return false;
            const auto source=bound_set(point.command,point.bind_point,change.set,false);
            const auto image=image_slice(r.image.view());
            if(!source || !image || image->image!=r.image.image() || image->format!=VK_FORMAT_R16G16_SFLOAT ||
                !change.updates.matches(source->set,source->layout,change.replacements,{&r,1})) return false;
            if(change.motion->reset_constants) {
                if(change.replacements.size()!=2 ||
                    std::none_of(change.replacements.begin(),change.replacements.end(),[](const auto& b) {
                        return b.binding==53 && !b.element && b.range==PrivateMotionReset::bytes;
                    }) || change.motion->reset_constants!=PrivateMotionReset::prepare(image->extent.width,image->extent.height))
                    return false;
            } else {
                const auto history=resolve(point.command,point.bind_point,0,53,0);
                if(change.replacements.size()!=1 || !history || history->generation.contents!=change.motion->contents ||
                    history->producer!=change.motion->producer || source_slice(*history)!=std::optional(change.motion->history))
                    return false;
            }
            actual_images=std::make_shared<ImageAccessList>(*call.images);
            for(auto& i:*actual_images) {
                if(i.descriptor_set!=source->set || i.set || i.element || i.binding>1 || i.update_after_bind) return false;
                if(!i.binding) {
                    if(original_motion || i.sampler!=r.sampler || image->image==i.image.image ||
                        image->extent.width!=i.image.extent.width || image->extent.height!=i.image.extent.height) return false;
                    original_motion=i;
                    i.image=*image;i.layout=r.layout;
                }
                i.descriptor_set=change.updates.set();
            }
            if(!original_motion) return false;
            bytes+=actual_images->size()*sizeof(ShaderImageAccess);
        }
        bytes += change.replacements.size() * sizeof(PrivateCameraBufferBinding);
    }
    constexpr size_t limit = 32 * 1024 * 1024;
    if (bytes > limit - m_recorded_bytes) { unsupported(); return false; }
    call.redirections.assign(changes.begin(), changes.end());
    if(original_motion) {
        call.original_motion_sample=std::move(original_motion);
        call.images=std::move(actual_images);
    }
    c->second.camera_bytes += bytes; m_recorded_bytes += bytes;
    return true;
} catch (...) { unsupported(); return false; }

} // namespace detroitvr
