#include "PrivateCameraRecordingOwner.hpp"

#include <algorithm>
#include <limits>
#include <set>

namespace detroitvr {
namespace {
constexpr size_t kMaxCommands = 8192, kMaxFrames = 64, kMaxMembers = 256;
constexpr size_t kMaxExternalBatches = 64;
template<class T> uint64_t value(T handle) { return reinterpret_cast<uintptr_t>(handle); }
bool valid_source(const CameraRenderReceipt& r) {
    return valid_camera_render_pose(r.pose) && r.eye < 2 && r.pair && r.engine_frame &&
        r.camera_owner && r.camera_generation;
}
bool valid_target(const CameraRenderReceipt& r) {
    return r.swapchain && r.swapchain_generation && r.acquire_sequence && r.image &&
        r.width && r.height && r.format;
}
}

bool PrivateCameraRecordingOwner::Frame::completion_unknown() const {
    return std::any_of(batches.begin(), batches.end(), [](const auto& b) { return b->completion_unknown(); });
}
bool PrivateCameraRecordingOwner::Frame::descriptors_current() const {
    return std::all_of(batches.begin(),batches.end(),[](const auto& b){return b->descriptors_current();});
}
void PrivateCameraRecordingOwner::Frame::abandon_completion() {
    for (auto& b : batches) b->abandon_completion();
}

void PrivateCameraRecordingOwner::invalidate(Command& command) {
    if (command.recording) command.recording->valid = false;
    command.recording.reset();
}
void PrivateCameraRecordingOwner::allocated(VkCommandPool pool, VkCommandBufferLevel level,
    std::span<const VkCommandBuffer> commands) try {
    std::scoped_lock lock(m_mutex);
    if (m_failed) return;
    if (!pool || (level != VK_COMMAND_BUFFER_LEVEL_PRIMARY && level != VK_COMMAND_BUFFER_LEVEL_SECONDARY)) return;
    for (auto cb : commands) {
        if (!cb) continue;
        if (auto it = m_commands.find(cb); it != m_commands.end()) { invalidate(it->second); m_commands.erase(it); }
        if (m_commands.size() < kMaxCommands) m_commands.emplace(cb, Command{pool, level});
    }
    collect_locked();
} catch (...) { bookkeeping_failed(); }
void PrivateCameraRecordingOwner::freed(std::span<const VkCommandBuffer> commands) {
    std::scoped_lock lock(m_mutex);
    for (auto cb : commands) if (auto it = m_commands.find(cb); it != m_commands.end()) {
        invalidate(it->second); m_commands.erase(it);
    }
    collect_locked();
}
void PrivateCameraRecordingOwner::pool_reset(VkCommandPool pool, bool destroyed) {
    std::scoped_lock lock(m_mutex);
    for (auto it = m_commands.begin(); it != m_commands.end();) {
        if (it->second.pool != pool) { ++it; continue; }
        invalidate(it->second);
        if (destroyed) it = m_commands.erase(it); else ++it;
    }
    collect_locked();
}
void PrivateCameraRecordingOwner::reset(VkCommandBuffer cb) {
    std::scoped_lock lock(m_mutex);
    if (auto it = m_commands.find(cb); it != m_commands.end()) invalidate(it->second);
    collect_locked();
}
void PrivateCameraRecordingOwner::began(VkCommandBuffer cb, VkCommandBufferUsageFlags flags, VkResult result) try {
    std::scoped_lock lock(m_mutex);
    if (m_failed) return;
    const auto it = m_commands.find(cb);
    if (it == m_commands.end()) return; // Begin without allocation is not a verified recording.
    invalidate(it->second);
    if (result == VK_SUCCESS && m_generation != std::numeric_limits<uint64_t>::max() &&
        !(flags & ~(VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT | VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT |
            VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT))) {
        it->second.recording = std::make_shared<Recording>();
        it->second.recording->generation = ++m_generation;
        it->second.recording->level = it->second.level;
    }
    collect_locked();
} catch (...) { bookkeeping_failed(); }
void PrivateCameraRecordingOwner::ended(VkCommandBuffer cb, VkResult result) {
    std::scoped_lock lock(m_mutex);
    const auto it = m_commands.find(cb);
    if (it == m_commands.end() || !it->second.recording) return;
    if (result != VK_SUCCESS) it->second.recording->valid = false;
    else it->second.recording->executable = true;
}
void PrivateCameraRecordingOwner::executed(VkCommandBuffer cb, std::span<const VkCommandBuffer> children) try {
    std::scoped_lock lock(m_mutex);
    if (m_failed) return;
    const auto it = m_commands.find(cb);
    if (it == m_commands.end() || !it->second.recording) return;
    auto& parent = *it->second.recording;
    if (!parent.valid || parent.executable || parent.level != VK_COMMAND_BUFFER_LEVEL_PRIMARY ||
        children.size() > kMaxCommands - parent.events.size()) { parent.valid = false; return; }
    for (auto child : children) {
        const auto found = m_commands.find(child);
        if (found == m_commands.end() || !found->second.recording ||
            found->second.level != VK_COMMAND_BUFFER_LEVEL_SECONDARY || !found->second.recording->valid ||
            !found->second.recording->executable) { parent.valid = false; continue; }
        // Retain the EXACT generation, not the handle's next recording.
        parent.events.emplace_back(found->second.recording);
    }
} catch (...) { bookkeeping_failed(); }

bool PrivateCameraRecordingOwner::require_transfer_wait(VkCommandBuffer command) {
    std::scoped_lock lock(m_mutex);
    const auto it=m_commands.find(command);
    if(m_failed || it==m_commands.end() || !it->second.recording ||
        !it->second.recording->valid || it->second.recording->executable) return false;
    it->second.recording->transfer_wait=true;
    m_private_transfers=true;
    return true;
}
VkPipelineStageFlags PrivateCameraRecordingOwner::submission_wait_stages(
    std::span<const VkCommandBuffer> commands) const {
    std::scoped_lock lock(m_mutex);
    if(commands.empty() || !m_private_transfers) return 0;
    constexpr auto transfer=VK_PIPELINE_STAGE_TRANSFER_BIT;
    // Incomplete metadata rejects stereo, but is not permission to submit an
    // already-recorded private transfer outside the application's waits.
    if(m_failed) return transfer;
    for(auto command:commands) {
        const auto it=m_commands.find(command);
        if(it==m_commands.end() || !it->second.recording) return transfer;
        const auto& r=*it->second.recording;
        if(!r.valid || !r.executable || r.level!=VK_COMMAND_BUFFER_LEVEL_PRIMARY || r.transfer_wait) return transfer;
        for(const auto& e:r.events) if(const auto* child=std::get_if<std::shared_ptr<Recording>>(&e)) {
            if(!*child || !(*child)->valid || !(*child)->executable ||
                (*child)->level!=VK_COMMAND_BUFFER_LEVEL_SECONDARY || (*child)->transfer_wait) return transfer;
        }
    }
    return 0;
}

PrivateCameraRecordingOwner::Transaction PrivateCameraRecordingOwner::adopt(
    std::unique_ptr<PrivateCameraGpuBatch> batch, CameraRenderReceipt receipt,
    std::span<const uint32_t> members) {
    std::scoped_lock lock(m_mutex);
    collect_locked();
    if (m_failed || !batch || batch->empty() || !valid_camera_render_pose(receipt.pose) || receipt.eye >= 2 ||
        !receipt.pair || !receipt.engine_frame || !receipt.camera_owner || !receipt.camera_generation ||
        !receipt.swapchain || !receipt.swapchain_generation || !receipt.acquire_sequence || !receipt.image ||
        !receipt.width || !receipt.height || !receipt.format || members.size() < 2 || members.size() > kMaxMembers ||
        m_frames.size() >= kMaxFrames || m_transaction == std::numeric_limits<uint64_t>::max()) {
        if (batch) batch->retire_recordings();
        return 0;
    }
    const std::set<uint32_t> unique(members.begin(), members.end());
    if (unique.size() != members.size()) { batch->retire_recordings(); return 0; }
    receipt.recording_transaction = m_transaction + 1;
    receipt.queue = receipt.submit_sequence = 0;
    auto frame = std::make_shared<Frame>();
    frame->batches.push_back(std::move(batch)); frame->receipt = receipt;
    frame->required.assign(unique.begin(), unique.end());
    for (auto member : members) frame->member_batches.emplace(member, 0);
    frame->submitted_members.reserve(frame->required.size());
    // Allocate the registry node BEFORE seal. An allocation failure must not
    // strand a sealed batch which has never been exposed to a command buffer.
    m_frames.emplace(receipt.recording_transaction, frame);
    if (!frame->batches.front()->seal()) {
        frame->batches.front()->retire_recordings(); m_frames.erase(receipt.recording_transaction); return 0;
    }
    frame->sealed = true;
    return ++m_transaction;
}
PrivateCameraRecordingOwner::Transaction PrivateCameraRecordingOwner::begin_stream(
    CameraRenderReceipt receipt,PrivateCameraImageLineage::EyeState eye_state) try {
    std::scoped_lock lock(m_mutex);
    collect_locked();
    if (m_failed || !valid_source(receipt) || receipt.swapchain || receipt.swapchain_generation ||
        receipt.acquire_sequence || receipt.image || receipt.queue || receipt.submit_sequence ||
        receipt.image_generation || receipt.output_version || receipt.output_execution ||
        receipt.recording_transaction || m_frames.size() >= kMaxFrames ||
        m_transaction == std::numeric_limits<uint64_t>::max() ||
        (eye_state!=PrivateCameraImageLineage::EyeState{} && (!eye_state.valid() ||
            eye_state.session!=receipt.pose.session_epoch || eye_state.space!=receipt.pose.space_epoch))) return 0;
    auto frame = std::make_shared<Frame>();
    receipt.recording_transaction = m_transaction + 1;
    frame->receipt = receipt;
    frame->eye_state = eye_state;
    frame->streaming = true;
    m_frames.emplace(receipt.recording_transaction, std::move(frame));
    return ++m_transaction;
} catch (...) { bookkeeping_failed(); return 0; }

std::optional<CameraRenderReceipt> PrivateCameraRecordingOwner::stream_camera(Transaction transaction) const {
    std::scoped_lock lock(m_mutex);
    const auto it = m_frames.find(transaction);
    if (m_failed || it == m_frames.end() || !it->second->streaming || it->second->sealed ||
        it->second->abandoned || it->second->consumed) return {};
    return it->second->receipt;
}

std::optional<PrivateCameraRecordingOwner::SubmittedEye> PrivateCameraRecordingOwner::submitted_eye(Transaction transaction) const {
    return submitted_eye_impl(transaction,true);
}
std::optional<PrivateCameraRecordingOwner::SubmittedEye> PrivateCameraRecordingOwner::submitted_eye_depth_prefix(Transaction transaction) const {
    return submitted_eye_impl(transaction,false);
}
std::optional<PrivateCameraRecordingOwner::SubmittedEye> PrivateCameraRecordingOwner::submitted_eye_impl(
    Transaction transaction,bool complete) const {
    std::scoped_lock lock(m_mutex);
    const auto it=m_frames.find(transaction);
    if(m_failed || it==m_frames.end()) return {};
    const auto& f=*it->second;const auto& r=f.receipt;
    if(!f.eye_state.valid() || !f.streaming || !f.viewport || !f.direct || f.sealed || f.abandoned || f.consumed ||
        f.unjoined_use || f.producers.empty() || (complete && f.submitted_members!=f.required) ||
        f.completion_unknown() || !f.descriptors_current()) return {};
    return SubmittedEye{{transaction,r.camera_owner,r.pose.sequence,r.engine_frame,r.eye,r.camera_generation,f.eye_state},
        {f.producers.begin(),f.producers.end()}};
}

bool PrivateCameraRecordingOwner::append(Transaction transaction, uint32_t member,
    MemberRoute route, std::unique_ptr<PrivateCameraGpuBatch> batch) {
    return append_batch(transaction,member,route,VK_NULL_HANDLE,std::move(batch));
}

bool PrivateCameraRecordingOwner::append_compute(Transaction transaction,uint32_t member,VkQueue queue,
    std::unique_ptr<PrivateCameraGpuBatch> batch) {
    if(!queue) return false;
    return append_batch(transaction,member,MemberRoute::LifetimeOnly,queue,std::move(batch));
}

bool PrivateCameraRecordingOwner::append_batch(Transaction transaction,uint32_t member,
    MemberRoute route,VkQueue compute_queue,std::unique_ptr<PrivateCameraGpuBatch> batch) try {
    std::scoped_lock lock(m_mutex);
    const auto it = m_frames.find(transaction);
    if (m_failed || it == m_frames.end() || !batch || batch->empty()) return false;
    auto& f = *it->second;
    if (!f.streaming || f.sealed || f.abandoned || f.consumed || f.batches.size() >= kMaxMembers ||
        f.member_batches.contains(member) ||
        (route != MemberRoute::ViewportProducer && route != MemberRoute::DirectPass && route != MemberRoute::GeneratedConsumer &&
            route != MemberRoute::LifetimeOnly)) return false;
    // All allocations precede seal; failure cannot strand newly sealed storage.
    f.batches.reserve(f.batches.size() + 1);
    f.required.reserve(f.required.size() + 1);
    f.submitted_members.reserve(f.required.size() + 1);
    f.member_batches.emplace(member, f.batches.size());
    f.member_routes.emplace(member, route);
    if(compute_queue) f.compute_members.emplace(member,compute_queue);
    if (!batch->seal()) {
        f.member_batches.erase(member); f.member_routes.erase(member); f.compute_members.erase(member);
        batch->retire_recordings(); return false;
    }
    f.batches.push_back(std::move(batch));
    if (route != MemberRoute::LifetimeOnly)
        f.required.insert(std::lower_bound(f.required.begin(), f.required.end(), member), member);
    f.viewport |= route == MemberRoute::ViewportProducer;
    f.direct |= route == MemberRoute::DirectPass;
    return true;
} catch (...) { bookkeeping_failed(); return false; }

bool PrivateCameraRecordingOwner::finish_stream(Transaction transaction, const CameraRenderReceipt& output,
    std::span<const uint32_t> members) try {
    std::scoped_lock lock(m_mutex);
    const auto it = m_frames.find(transaction);
    if (m_failed || it == m_frames.end()) return false;
    auto& f = *it->second;
    const auto& r = f.receipt;
    // Target-only handoff: no newer pose, eye, epoch or camera may replace the
    // sample already used by commands recorded earlier in this stream.
    const bool source_matches = r.pair == output.pair && r.eye == output.eye &&
        r.engine_frame == output.engine_frame && r.camera_owner == output.camera_owner &&
        r.camera_generation == output.camera_generation && r.cadence == output.cadence &&
        r.pose.session_epoch == output.pose.session_epoch && r.pose.space_epoch == output.pose.space_epoch &&
        r.pose.sequence == output.pose.sequence && r.pose.display_time == output.pose.display_time;
    if (!f.streaming || f.eye_state.valid() || f.sealed || f.abandoned || f.consumed || !f.viewport || !f.direct ||
        !valid_target(output) || !source_matches || members.size() != f.required.size() ||
        !std::equal(members.begin(), members.end(), f.required.begin())) return false;
    f.receipt.swapchain = output.swapchain;
    f.receipt.swapchain_generation = output.swapchain_generation;
    f.receipt.acquire_sequence = output.acquire_sequence;
    f.receipt.image = output.image;
    f.receipt.image_index = output.image_index;
    f.receipt.width = output.width;
    f.receipt.height = output.height;
    f.receipt.format = output.format;
    f.sealed = true;
    return true;
} catch (...) { bookkeeping_failed(); return false; }
bool PrivateCameraRecordingOwner::bound(VkCommandBuffer cb, Transaction transaction, uint32_t member) {
    return register_use(cb, transaction, member, UseKind::Bound);
}
bool PrivateCameraRecordingOwner::referenced(VkCommandBuffer cb, Transaction transaction, uint32_t member,
    uint64_t resource_recording, uint64_t resource_event) {
    return register_use(cb, transaction, member, UseKind::Consumed, resource_recording, resource_event);
}
bool PrivateCameraRecordingOwner::auxiliary_referenced(VkCommandBuffer cb, Transaction transaction, uint32_t member,
    uint64_t resource_recording, uint64_t resource_event) {
    if(!resource_recording || !resource_event) return false;
    return register_use(cb, transaction, member, UseKind::Auxiliary, resource_recording, resource_event);
}
bool PrivateCameraRecordingOwner::scene_output(VkCommandBuffer cb, Transaction transaction) {
    return register_use(cb, transaction, 0, UseKind::Output);
}
bool PrivateCameraRecordingOwner::register_use(VkCommandBuffer cb, Transaction transaction,
    uint32_t member, UseKind kind, uint64_t resource_recording, uint64_t resource_event) try {
    std::scoped_lock lock(m_mutex);
    if (m_failed) return false;
    const auto c = m_commands.find(cb);
    const auto f = m_frames.find(transaction);
    if (c == m_commands.end() || !c->second.recording || !c->second.recording->valid ||
        c->second.recording->executable || f == m_frames.end() || f->second->abandoned || f->second->consumed ||
        (kind == UseKind::Output ? !f->second->sealed : kind == UseKind::Bound ? !f->second->member_batches.contains(member) :
         kind == UseKind::Auxiliary ? (!f->second->member_routes.contains(member) || f->second->member_routes.at(member)!=MemberRoute::LifetimeOnly ||
            f->second->compute_members.contains(member)) :
            !std::binary_search(f->second->required.begin(), f->second->required.end(), member))) return false;
    auto& events = c->second.recording->events;
    if (events.size() >= kMaxCommands) return false;
    if (bool(resource_recording) != bool(resource_event)) return false;
    events.emplace_back(Use{f->second, member, kind, cb, resource_recording, resource_event});
    return true;
} catch (...) { bookkeeping_failed(); return false; }
bool PrivateCameraRecordingOwner::accepts(VkCommandBuffer cb, Transaction transaction, uint32_t member) const {
    std::scoped_lock lock(m_mutex);
    const auto c = m_commands.find(cb);
    const auto f = m_frames.find(transaction);
    return !m_failed && c != m_commands.end() && c->second.recording && c->second.recording->valid &&
        !c->second.recording->executable && c->second.recording->events.size() < kMaxCommands &&
        f != m_frames.end() && !f->second->abandoned && !f->second->consumed &&
        std::binary_search(f->second->required.begin(), f->second->required.end(), member);
}
void PrivateCameraRecordingOwner::abandon(Transaction transaction) {
    std::scoped_lock lock(m_mutex);
    if (auto it = m_frames.find(transaction); it != m_frames.end()) it->second->abandoned = true;
    collect_locked();
}

void PrivateCameraRecordingOwner::invalidate_image_outputs() {
    std::scoped_lock lock(m_mutex);
    for (auto& [_, frame] : m_frames) if (!frame->consumed) {
        frame->abandoned = true;
        frame->submitted_images.clear();
    }
}

void PrivateCameraRecordingOwner::submitted(VkQueue queue, std::span<const VkCommandBuffer> roots, VkResult result) {
    submitted_batch(queue, roots, result, nullptr);
}
void PrivateCameraRecordingOwner::submitted_batch(VkQueue queue, std::span<const VkCommandBuffer> roots,
    VkResult result, const OriginalBatch* original) try {
    std::scoped_lock lock(m_mutex);
    if (m_frames.empty()) return;
    if (!queue || m_submit == std::numeric_limits<uint64_t>::max()) {
        for (auto& [_, frame] : m_frames) { frame->abandoned = true; frame->abandon_completion(); }
        return;
    }
    ++m_submit;
    struct Submitted { std::shared_ptr<Frame> frame; std::vector<Use> ordered; bool invalid{}; };
    std::unordered_map<Frame*, Submitted> frames;
    const auto visit = [&](auto&& self, const std::shared_ptr<Recording>& node, bool parent_valid) -> void {
        const bool children_valid = std::all_of(node->events.begin(), node->events.end(), [](const auto& e) {
            const auto* child = std::get_if<std::shared_ptr<Recording>>(&e);
            return !child || ((*child)->valid && (*child)->executable);
        });
        for (const auto& event : node->events) {
            if (const auto* use = std::get_if<Use>(&event)) {
                auto& entry = frames[use->frame.get()]; entry.frame = use->frame;
                entry.invalid |= !parent_valid || !node->valid || !node->executable || !children_valid;
                entry.ordered.push_back(*use);
            } else self(self, std::get<std::shared_ptr<Recording>>(event),
                parent_valid && node->valid && node->executable && children_valid);
        }
    };
    for (auto cb : roots) {
        const auto it = m_commands.find(cb);
        if (it == m_commands.end() || !it->second.recording) continue;
        const auto& node = it->second.recording;
        visit(visit, node, node->level == VK_COMMAND_BUFFER_LEVEL_PRIMARY);
    }
    for (auto& [_, use] : frames) {
        auto& f = *use.frame;
        if (result != VK_SUCCESS) {
            f.abandoned = true; f.abandon_completion(); continue;
        }
        std::set<size_t> chunks;
        bool graphics_use{}, compute_use{}, wrong_compute_queue{};
        for (const auto& event : use.ordered) {
            if(event.kind==UseKind::Output) {graphics_use=true;continue;}
            chunks.insert(f.member_batches.at(event.member));
            if(const auto c=f.compute_members.find(event.member);c!=f.compute_members.end()) {
                compute_use=true;
                wrong_compute_queue|=c->second!=queue;
            } else graphics_use=true;
        }
        // Later appended chunks have never been used by this submission. Do
        // not attach retirement markers to those resources or re-submit work.
        std::vector<PrivateCameraGpuBatch*> submitted_chunks;
        submitted_chunks.reserve(chunks.size());
        for (auto chunk : chunks) {
            submitted_chunks.push_back(f.batches[chunk].get());
            const auto position=std::lower_bound(f.submitted_chunks.begin(),f.submitted_chunks.end(),chunk);
            if (position==f.submitted_chunks.end() || *position!=chunk) f.submitted_chunks.insert(position,chunk);
        }
        if (original && original->tracking) {
            // Keep frames alive until the WHOLE original call has one shared
            // tail marker. Do not add a separate queue submission per batch.
            original->tracking->frames.push_back(use.frame);
            original->tracking->batches.insert(original->tracking->batches.end(),submitted_chunks.begin(),submitted_chunks.end());
        } else if (PrivateCameraGpuBatch::track_submitted(submitted_chunks, queue) != VK_SUCCESS) f.abandoned = true;
        if (use.invalid || wrong_compute_queue || (graphics_use && compute_use) ||
            (graphics_use && f.queue && f.queue != queue) || (original && !original->valid)) f.abandoned = true;
        // Lifetime tracking still runs on the original queue even when the
        // receipt is rejected. Never use the graphics marker to retire compute.
        if(!graphics_use) continue;
        // Retain the queue even for rejected work: Present must not silently
        // treat an unfinished private stream as an unrelated safe mono frame.
        f.queue = queue;
        if (f.abandoned) continue;
        // Match BOTH observers' exact original consumption order. A descriptor
        // bind, unrelated dispatch or repeated CB cannot fill a missing member.
        size_t next_use{};
        for (const auto& event : use.ordered) if (event.kind == UseKind::Consumed || event.kind == UseKind::Auxiliary) {
            if (!original) { f.unjoined_use = true; continue; }
            while (next_use < original->uses.size() &&
                original->uses[next_use].transaction != f.receipt.recording_transaction) ++next_use;
            if (!original->valid || !original->call || next_use == original->uses.size()) { f.abandoned = true; break; }
            const auto& actual = original->uses[next_use++];
            if (!event.resource_recording || !event.resource_event || actual.member != event.member ||
                actual.command != event.command || actual.recording != event.resource_recording ||
                actual.event != event.resource_event || !actual.execution || original->call < f.original_call ||
                (original->call == f.original_call && (original->batch < f.original_batch ||
                    actual.execution < f.original_execution))) { f.abandoned = true; break; }
            f.original_call = original->call; f.original_batch = original->batch;
            f.original_execution = actual.execution;
            if(f.eye_state.valid() && event.kind==UseKind::Consumed) {
                using L=PrivateCameraImageLineage;
                const auto route=f.member_routes.find(actual.member);
                if(route==f.member_routes.end() || route->second==MemberRoute::LifetimeOnly ||
                    f.producers.size()>=L::max_producers ||
                    !f.producers.insert({{actual.member,route->second==MemberRoute::DirectPass ? L::Route::Direct : L::Route::Generated},
                        {value(queue),original->call,value(actual.command),actual.recording,actual.event,actual.execution}}).second) {
                    f.abandoned=true;break;
                }
            }
        }
        if (original && std::any_of(original->uses.begin() + next_use, original->uses.end(), [&](const auto& actual) {
            return actual.transaction == f.receipt.recording_transaction;
        })) f.abandoned = true;
        if (f.abandoned) continue;
        for (const auto& event : use.ordered) {
            if (event.kind == UseKind::Output) {
                // A final output BEFORE the full family cannot become valid
                // merely because missing work arrives later in this submit.
                if (!f.sealed || f.output_submitted || f.submitted_members != f.required) f.abandoned = true;
                else { f.output_submitted = true; f.receipt.queue = value(queue); f.receipt.submit_sequence = m_submit; }
            } else {
                if (f.output_submitted) f.abandoned = true;
                if (event.kind == UseKind::Bound || event.kind == UseKind::Auxiliary) continue;
                const auto pos = std::lower_bound(f.submitted_members.begin(), f.submitted_members.end(), event.member);
                if (pos == f.submitted_members.end() || *pos != event.member) f.submitted_members.insert(pos, event.member);
            }
        }
    }
    collect_locked();
} catch (...) {
    // The application's submission already happened. If bookkeeping cannot
    // finish, no destructor may free storage the GPU might still reference.
    bookkeeping_failed();
}

void PrivateCameraRecordingOwner::bookkeeping_failed() {
    std::scoped_lock lock(m_mutex);
    m_failed = true;
    for (auto& [_, frame] : m_frames) { frame->abandoned = true; frame->abandon_completion(); }
}

std::optional<CameraRenderReceipt> PrivateCameraRecordingOwner::take_receipt(Transaction transaction,
    VkQueue queue, uint64_t swapchain, uint64_t generation, uint64_t acquire, uint64_t image, uint32_t index) {
    std::scoped_lock lock(m_mutex);
    const auto it = m_frames.find(transaction);
    if (it == m_frames.end()) return std::nullopt;
    auto& f = *it->second;
    const auto& r = f.receipt;
    if (!f.sealed || f.abandoned || f.consumed || !f.output_submitted || f.queue != queue || f.submitted_members != f.required ||
        r.swapchain != swapchain || r.swapchain_generation != generation || r.acquire_sequence != acquire ||
        r.image != image || r.image_index != index || f.completion_unknown() || !f.descriptors_current()) return std::nullopt;
    f.consumed = true;
    return r;
}
void PrivateCameraRecordingOwner::collect_locked() {
    collect_external_locked();
    for (auto it = m_frames.begin(); it != m_frames.end();) {
        auto& frame = it->second;
        const bool retire = frame.use_count() == 1 && (frame->abandoned || frame->consumed);
        bool empty = retire;
        for (auto& batch : frame->batches) {
            if (retire) batch->retire_recordings();
            empty &= batch->collect() == VK_SUCCESS && batch->empty();
        }
        if (empty) it = m_frames.erase(it); else ++it;
    }
}
PrivateCameraRecordingOwner::PresentFrame PrivateCameraRecordingOwner::take_present_frame(
    VkQueue queue, uint64_t swapchain, uint64_t generation, uint64_t acquire, uint64_t image, uint32_t index) {
    std::scoped_lock lock(m_mutex);
    Frame* selected{};
    bool ambiguous{};
    for (auto& [_, frame] : m_frames) {
        const auto& r = frame->receipt;
        if (frame->streaming && !frame->sealed && frame->queue == queue && queue) {
            frame->abandoned = true;
            return {PresentStatus::Rejected, {}};
        }
        if ((!generation || !acquire) && r.swapchain == swapchain && r.image == image &&
            r.image_index == index && !frame->consumed) {
            frame->abandoned = true;
            selected = frame.get();
            ambiguous = true;
            continue;
        }
        if (r.swapchain != swapchain || r.swapchain_generation != generation || r.acquire_sequence != acquire ||
            r.image != image || r.image_index != index) continue;
        if (selected) { selected->abandoned = true; frame->abandoned = true; ambiguous = true; }
        selected = frame.get();
    }
    if (!selected) return {};
    auto& f = *selected;
    if (ambiguous || m_failed || !queue || !f.sealed || f.abandoned || f.consumed || !f.output_submitted ||
        f.queue != queue || f.submitted_members != f.required || f.completion_unknown() || !f.descriptors_current()) {
        f.abandoned = true;
        return {PresentStatus::Rejected, {}};
    }
    f.consumed = true;
    return {PresentStatus::Ready, f.receipt};
}
void PrivateCameraRecordingOwner::collect() { std::scoped_lock lock(m_mutex); collect_locked(); }
void PrivateCameraRecordingOwner::collect_external_locked() {
    std::erase_if(m_external_batches,[](const auto& batch) {
        return batch.use_count()==1 && batch->collect()==VK_SUCCESS && batch->empty();
    });
}

bool PrivateCameraRecordingOwner::register_external_batch(
    const std::shared_ptr<PrivateCameraGpuBatch>& batch) noexcept try {
    std::scoped_lock lock(m_mutex);
    if(m_failed || !batch || batch->empty()) return false;
    collect_external_locked();
    for(const auto& entry:m_external_batches) if(entry==batch) return true;
    if(m_external_batches.size()>=kMaxExternalBatches) return false;
    m_external_batches.emplace_back(batch);
    return true;
} catch(...) {return false;}

PrivateCameraRecordingOwner::CompletedFrame PrivateCameraRecordingOwner::completed_frame(Transaction transaction) {
    std::scoped_lock lock(m_mutex);
    const auto it=m_frames.find(transaction);
    if (m_failed || it==m_frames.end()) return {};
    auto& frame=*it->second;
    if (!frame.sealed || frame.abandoned || !frame.output_submitted || !frame.queue ||
        frame.submitted_members!=frame.required || frame.submitted_chunks.empty() ||
        frame.completion_unknown() || !frame.descriptors_current()) return {};
    bool pending{};
    for (auto index:frame.submitted_chunks) {
        if (index>=frame.batches.size()) {frame.abandoned=true;return {};}
        const auto result=frame.batches[index]->poll_submitted();
        if (result==VK_NOT_READY) pending=true;
        else if (result!=VK_SUCCESS) {frame.abandoned=true;return {};}
    }
    return pending ? CompletedFrame{CompletionStatus::Pending,{}} :
        CompletedFrame{CompletionStatus::Complete,frame.receipt};
}
void PrivateCameraRecordingOwner::finish_device_shutdown(VkResult result) {
    std::scoped_lock lock(m_mutex);
    const bool complete=result==VK_SUCCESS || result==VK_ERROR_DEVICE_LOST;
    for (auto& [_, frame] : m_frames) for (auto& batch : frame->batches) {
        if(complete) (void)batch->finish_device_shutdown(result);
        else batch->abandon_completion();
    }
    // Keepers can outlive their original frame and stream. Invalidate their
    // shared children while the device is valid, even with exported leases.
    // If the terminal wait failed, poison before dropping ANY references:
    // destructors must leak rather than poll/destroy through a dead device.
    for (const auto& batch:m_external_batches) {
        if(complete) (void)batch->finish_device_shutdown(result);
        else batch->abandon_completion();
    }
    m_commands.clear();
    m_external_batches.clear();
    m_frames.clear();
    m_original_call = 0; m_original_queue = VK_NULL_HANDLE;
    m_failed = !complete;
    m_private_transfers = false;
}
size_t PrivateCameraRecordingOwner::retained_batches() const {
    std::scoped_lock lock(m_mutex);
    return m_frames.size()+m_external_batches.size();
}
size_t PrivateCameraRecordingOwner::live_recordings() const { std::scoped_lock lock(m_mutex); return m_commands.size(); }
} // namespace detroitvr
