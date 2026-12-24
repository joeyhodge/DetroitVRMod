#include "NativeCameraOwnership.hpp"
#include "NativeCameraPreparation.hpp"
#include "NativeCameraVisibility.hpp"

#include <algorithm>
#include <limits>

namespace detroitvr {
namespace {
constexpr size_t kFrontends = 64, kPackets = 2048;
bool extent(std::span<const std::byte> b) { return b.size() == stereo::kQuanticCameraPacketSize; }
}

NativeCameraOwnership::Token NativeCameraOwnership::next() {
    if (m_failed || m_sequence == UINT64_MAX) { m_failed = true; return 0; }
    return ++m_sequence;
}
void NativeCameraOwnership::invalidate() { std::scoped_lock lock(m_mutex); m_failed = true; }
bool NativeCameraOwnership::healthy() const { std::scoped_lock lock(m_mutex); return !m_failed; }
size_t NativeCameraOwnership::packet_count() const { std::scoped_lock lock(m_mutex); return m_packets.size(); }

void NativeCameraOwnership::constructed(uint64_t address, uint64_t backend) {
    std::scoped_lock lock(m_mutex);
    if (!address || (!m_frontends.contains(address) && m_frontends.size() >= kFrontends)) { invalidate(); return; }
    destroyed(address);
    m_frontends[address].allocation = next();
    m_frontends[address].backend = backend;
}
void NativeCameraOwnership::destroyed(uint64_t address) {
    std::scoped_lock lock(m_mutex);
    m_frontends.erase(address);
    std::erase_if(m_packets, [address](const auto& item) {
        return item.second.frontend == address;
    });
}
void NativeCameraOwnership::camera_constructed(uint64_t address) {
    std::scoped_lock lock(m_mutex);
    camera_destroyed(address);
    if (m_failed || !address || m_cameras.size() >= 4096) { invalidate(); return; }
    m_cameras[address] = next();
}
void NativeCameraOwnership::camera_destroyed(uint64_t address) {
    std::scoped_lock lock(m_mutex);
    m_cameras.erase(address);
    for (auto& [unused, v] : m_frontends) {
        if (v.camera == address || v.pending_camera == address) {
            v.selection = v.camera = v.camera_lifetime = 0;
            v.selecting = v.pending_camera = v.pending_lifetime = 0;
            // No in-progress build/append can survive this invalidated selection.
        }
    }
    std::erase_if(m_packets, [address](const auto& p) {
        return p.second.packet && p.second.packet->identity.camera == address;
    });
}
NativeCameraOwnership::Token NativeCameraOwnership::camera_lifetime(uint64_t address) const {
    std::scoped_lock lock(m_mutex);
    const auto c = m_cameras.find(address);
    return !m_failed && c != m_cameras.end() ? c->second : 0;
}
bool NativeCameraOwnership::same_camera_frame(const Identity& a, const Identity& b) {
    return a.frontend && a.allocation && a.frame_scope && a.camera && a.camera_lifetime && a.backend &&
        a.frontend == b.frontend && a.allocation == b.allocation && a.frame_scope == b.frame_scope &&
        a.camera == b.camera && a.camera_lifetime == b.camera_lifetime && a.cpu_frame == b.cpu_frame &&
        a.backend == b.backend;
}
NativeCameraOwnership::Token NativeCameraOwnership::begin_frame(uint64_t address, uint64_t thread) {
    std::scoped_lock lock(m_mutex);
    const auto f = m_frontends.find(address);
    if (m_failed || !thread || f == m_frontends.end()) return 0;
    if (f->second.inside_frame || f->second.selecting || f->second.append) { invalidate(); return 0; }
    auto& v = f->second;
    v.frame = next(); v.thread = thread; v.selection = v.camera = v.camera_lifetime = 0; v.inside_frame = true;
    v.append = 0; v.viewport_end = 0; v.viewports.clear();
    // Old snapshots already held by a queue are immutable. Address lookup is
    // retired here; subsequent render-thread installs need observed copies.
    std::erase_if(m_packets, [address](const auto& p) {
        return p.second.frontend == address;
    });
    return v.frame;
}
bool NativeCameraOwnership::end_frame(uint64_t address, Token frame, uint64_t thread) {
    std::scoped_lock lock(m_mutex);
    const auto f = m_frontends.find(address);
    if (m_failed || f == m_frontends.end() || !frame || f->second.frame != frame ||
        !f->second.inside_frame || f->second.thread != thread || f->second.selecting) return false;
    f->second.inside_frame = false;
    return true;
}
std::optional<NativeCameraOwnership::Identity> NativeCameraOwnership::preparation_identity(
    uint64_t address, uint64_t camera, uint64_t thread, uint32_t cpu_frame) const {
    std::scoped_lock lock(m_mutex);
    const auto f=m_frontends.find(address);
    if (m_failed || !thread || f==m_frontends.end() || !f->second.inside_frame ||
        !f->second.frame || f->second.thread!=thread || f->second.selecting) return {};
    const auto& v=f->second;
    Identity result{address,v.allocation,v.frame,0,camera,cpu_frame,v.backend,camera_lifetime(camera)};
    if (camera && !result.camera_lifetime) return {};
    return result;
}
NativeCameraOwnership::Token NativeCameraOwnership::begin_selection(uint64_t address, uint64_t camera, uint64_t thread) {
    std::scoped_lock lock(m_mutex);
    const auto f = m_frontends.find(address);
    if (m_failed || !camera || !thread || f == m_frontends.end() || !f->second.frame) return 0;
    if (f->second.selecting || f->second.thread != thread) { invalidate(); return 0; }
    auto& v = f->second;
    v.selection = v.camera = v.camera_lifetime = 0; v.pending_camera = camera;
    v.pending_lifetime = camera_lifetime(camera); v.selecting = next();
    return v.selecting;
}
bool NativeCameraOwnership::end_selection(uint64_t address, Token selection, uint64_t camera, uint64_t thread) {
    std::scoped_lock lock(m_mutex);
    const auto f = m_frontends.find(address);
    if (m_failed || f == m_frontends.end() || !selection || f->second.selecting != selection ||
        f->second.pending_camera != camera || f->second.thread != thread ||
        f->second.pending_lifetime != camera_lifetime(camera)) return false;
    auto& v = f->second;
    v.camera = camera; v.camera_lifetime = v.pending_lifetime; v.selection = selection;
    v.selecting = v.pending_camera = v.pending_lifetime = 0;
    return true;
}
NativeCameraOwnership::Build NativeCameraOwnership::begin_build(uint64_t address, uint64_t destination, uint64_t thread) {
    std::scoped_lock lock(m_mutex);
    if (!destination) return {};
    // Even an unowned write retires a previously owned value at this address.
    m_packets.erase(destination);
    const auto f = m_frontends.find(address);
    if (m_failed || f == m_frontends.end() || !f->second.selection || f->second.selecting ||
        f->second.thread != thread || m_packets.size() >= kPackets) return {};
    const auto& v = f->second;
    Build b{next(), destination, thread, {address, v.allocation, v.frame, v.selection, v.camera}};
    b.identity.backend = v.backend;
    b.identity.camera_lifetime = v.camera_lifetime;
    m_packets[destination] = {b.token, {}, address};
    return b;
}
NativeCameraOwnership::Snapshot NativeCameraOwnership::end_build(
    const Build& b, uint64_t thread, std::span<const std::byte> bytes,
    std::shared_ptr<const NativeCameraPreparation> preparation,
    std::shared_ptr<const NativeCameraVisibility> visibility) {
    std::scoped_lock lock(m_mutex);
    const auto f = m_frontends.find(b.identity.frontend);
    const auto p = m_packets.find(b.destination);
    stereo::QuanticPacketSource decoded;
    if (m_failed || !b.token || b.thread != thread || p == m_packets.end() || p->second.writing != b.token ||
        f == m_frontends.end() || f->second.allocation != b.identity.allocation || f->second.frame != b.identity.frame_scope ||
        f->second.selection != b.identity.selection || f->second.selecting ||
        camera_lifetime(b.identity.camera) != b.identity.camera_lifetime ||
        stereo::decode_quantic_packet_source(bytes, decoded) != stereo::QuanticPacketResult::Matched) return {};
    auto result = std::make_shared<Packet>();
    result->identity = b.identity; result->identity.cpu_frame = decoded.cpu_frame;
    if (preparation && preparation->matches(result->identity,bytes)) result->preparation=std::move(preparation);
    if(result->preparation && visibility && visibility->owns(result->identity,result->preparation,bytes))
        result->visibility=std::move(visibility);
    result->producer = b.token; result->lineage = b.token;
    std::copy(bytes.begin(), bytes.end(), result->bytes.begin());
    p->second = {0, result, b.identity.frontend};
    return result;
}
bool NativeCameraOwnership::same_source(std::span<const std::byte> a, std::span<const std::byte> b) {
    stereo::QuanticPacketSource x, y;
    if (stereo::decode_quantic_packet_source(a, x) != stereo::QuanticPacketResult::Matched ||
        stereo::decode_quantic_packet_source(b, y) != stereo::QuanticPacketResult::Matched) return false;
    // Ownership uses byte identity, not the tolerances used for matrix math.
    // The lazy cache may change; authored inputs and CPU frame must not.
    if (!std::equal(a.begin()+0x20,a.begin()+0x4b,b.begin()+0x20)) return false;
    for (size_t at : {0x50,0x110,0x190,0x210,0x290,0x2d0,0x350,0x3d0})
        if (!std::equal(a.begin()+at,a.begin()+at+64,b.begin()+at)) return false;
    return true;
}
NativeCameraOwnership::Snapshot NativeCameraOwnership::lookup(uint64_t address, std::span<const std::byte> bytes) const {
    std::scoped_lock lock(m_mutex);
    const auto p = m_packets.find(address);
    // The engine may update lazy derived cache fields after construction. Match
    // named authored inputs only AFTER a causal producer/copy at this address.
    if (m_failed || p == m_packets.end() || p->second.writing || !p->second.packet ||
        !same_source(p->second.packet->bytes, bytes)) return {};
    return p->second.packet;
}
NativeCameraOwnership::Copy NativeCameraOwnership::begin_copy(
    uint64_t source, uint64_t destination, std::span<const std::byte> bytes) {
    std::scoped_lock lock(m_mutex);
    auto packet = lookup(source, bytes);
    if (!destination) return {};
    m_packets.erase(destination);
    if (!packet || m_packets.size() >= kPackets) return {};
    // Snapshot the current bytes, including the engine's lazy cache updates.
    auto current = std::make_shared<Packet>(*packet);
    std::copy(bytes.begin(), bytes.end(), current->bytes.begin());
    Copy copy{next(), source, destination, current};
    m_packets[destination] = {copy.token, {}, current->identity.frontend};
    return copy;
}
NativeCameraOwnership::Snapshot NativeCameraOwnership::snapshot_current(
    uint64_t address, std::span<const std::byte> bytes) const {
    std::scoped_lock lock(m_mutex);
    const auto owned = lookup(address, bytes);
    if (!owned) return {};
    auto result = std::make_shared<Packet>(*owned);
    std::copy(bytes.begin(), bytes.end(), result->bytes.begin());
    return result;
}
bool NativeCameraOwnership::matches_source(const Snapshot& packet, std::span<const std::byte> bytes) {
    return packet && same_source(packet->bytes, bytes);
}
NativeCameraOwnership::Snapshot NativeCameraOwnership::end_copy(const Copy& copy,
    std::span<const std::byte> source_after, std::span<const std::byte> bytes, bool field_copy) {
    std::scoped_lock lock(m_mutex);
    const auto p = m_packets.find(copy.destination);
    if (m_failed || !copy.token || !copy.packet || p == m_packets.end() || p->second.writing != copy.token ||
        !extent(bytes) || !extent(source_after) || !std::equal(source_after.begin(), source_after.end(), copy.packet->bytes.begin())) return {};
    // Verified native copy operators omit padding at 0x4c and 0x798. A raw
    // arena copy must match ALL bytes instead. No float-tolerance copy proof.
    for (size_t i{}; i < bytes.size(); ++i) {
        if (field_copy && ((i >= 0x4c && i < 0x50) || (i >= 0x798 && i < 0x7a0))) continue;
        if (bytes[i] != source_after[i]) return {};
    }
    auto result = std::make_shared<Packet>(*copy.packet);
    result->lineage = copy.token;
    std::copy(bytes.begin(), bytes.end(), result->bytes.begin());
    p->second = {0, result, result->identity.frontend};
    return result;
}
void NativeCameraOwnership::forget_packet(uint64_t address) { std::scoped_lock lock(m_mutex); m_packets.erase(address); }

std::optional<NativeCameraOwnership::Identity> NativeCameraOwnership::selected(uint64_t address,uint64_t thread) const {
    std::scoped_lock lock(m_mutex);
    const auto f=m_frontends.find(address);
    if(m_failed || f==m_frontends.end() || !f->second.selection || f->second.selecting || f->second.thread!=thread) return {};
    const auto& v=f->second;
    return Identity{address,v.allocation,v.frame,v.selection,v.camera,0,v.backend,v.camera_lifetime};
}

NativeCameraOwnership::Append NativeCameraOwnership::begin_viewports(
    uint64_t address, uint64_t thread, uint32_t first, bool auxiliary_camera, Snapshot packet) {
    std::scoped_lock lock(m_mutex);
    const auto f=m_frontends.find(address);
    if(m_failed || f==m_frontends.end() || !f->second.frame || f->second.thread!=thread) return {};
    auto& v=f->second;
    if(v.append || first<v.viewport_end || first>510) { invalidate(); return {}; }
    // Observe the range even if this append has no owned packet. It must not
    // resurrect an old owner when the frontend table grows or reallocates.
    v.viewport_end=first+2; v.append=next();
    Identity identity{address,v.allocation,v.frame,v.selection,v.camera,0,v.backend,v.camera_lifetime};
    if(packet) {
        identity.cpu_frame=packet->identity.cpu_frame;
        if(!packet->producer || !packet->lineage || packet->identity!=identity || v.selecting ||
            (auxiliary_camera && packet->stock_append_only)) packet.reset();
    }
    return {v.append,thread,identity,first,auxiliary_camera,std::move(packet)};
}
NativeCameraOwnership::Snapshot NativeCameraOwnership::stock_display_append(
    uint64_t address,uint64_t thread,std::span<const std::byte> bytes,
    std::shared_ptr<const NativeCameraPreparation> preparation,const NativeCameraVisibility& visibility) {
    std::scoped_lock lock(m_mutex);
    const auto f=m_frontends.find(address);
    if(m_failed || f==m_frontends.end() || !f->second.inside_frame || f->second.thread!=thread ||
        !f->second.selection || f->second.selecting || f->second.append || !preparation ||
        preparation->thread!=thread || preparation->state.native_stereo ||
        preparation->state.applied_placement_eye || preparation->state.early_culling_input ||
        !preparation->state.display_camera) return {};
    const auto& v=f->second;
    Identity id{address,v.allocation,v.frame,v.selection,v.camera,preparation->source.cpu_frame,
        v.backend,v.camera_lifetime};
    stereo::QuanticPacketSource decoded;
    const auto& display=*preparation->state.display_camera;
    if(!display.matches(id.frontend,id.camera,id.cpu_frame) || display.component!=preparation->state.component ||
        camera_lifetime(id.camera)!=id.camera_lifetime ||
        stereo::decode_quantic_packet_source(bytes,decoded)!=stereo::QuanticPacketResult::Matched ||
        !visibility.matches(id,preparation,bytes)) return {};
    const auto token=next();
    if(!token) return {};
    auto result=std::make_shared<Packet>();
    result->identity=id;result->producer=token;result->lineage=token;
    result->preparation=std::move(preparation);result->stock_append_only=true;
    std::copy(bytes.begin(),bytes.end(),result->bytes.begin());
    return result;
}
NativeCameraOwnership::AppendResult NativeCameraOwnership::end_viewports(const Append& a, uint64_t thread, uint32_t end,
    std::span<const std::byte> packet_after, std::span<const std::byte> records) {
    std::scoped_lock lock(m_mutex);
    const auto f=m_frontends.find(a.identity.frontend);
    if(m_failed || !a.token || f==m_frontends.end() || f->second.append!=a.token) return AppendResult::Invalid;
    auto& v=f->second; v.append=0;
    if(thread!=a.thread || v.thread!=thread || v.allocation!=a.identity.allocation ||
        v.frame!=a.identity.frame_scope || v.selection!=a.identity.selection || v.selecting ||
        end!=a.first+2 || records.size()!=2*stereo::kQuanticViewportStride ||
        packet_after.size()!=stereo::kQuanticCameraPacketSize) return AppendResult::Invalid;
    if(!a.packet || !matches_source(a.packet,packet_after) ||
        (a.packet->stock_append_only && !std::equal(packet_after.begin(),packet_after.end(),a.packet->bytes.begin())))
        return AppendResult::Unattributed;
    // The original 0x2CF640 appends jittered, then unjittered. This is producer
    // order, not a guessed branch when jitter happens to be zero.
    for(size_t i=0;i<2;++i)
        if(stereo::match_quantic_packet_viewport(packet_after,records.subspan(i*400,400),
            i==0 ? stereo::QuanticPacketProjection::Jittered : stereo::QuanticPacketProjection::Unjittered)
            !=stereo::QuanticPacketResult::Matched) return AppendResult::Unattributed;
    auto packet=std::make_shared<Packet>(*a.packet);
    std::copy(packet_after.begin(),packet_after.end(),packet->bytes.begin());
    Viewports result{std::move(packet),a.first,a.auxiliary_camera};
    std::copy(records.begin(),records.end(),result.records.begin());
    v.viewports.push_back(std::move(result));return AppendResult::Owned;
}
NativeCameraOwnership::TableSnapshot NativeCameraOwnership::snapshot_table(
    uint64_t address,uint64_t thread,std::span<const std::byte> bytes) const {
    std::scoped_lock lock(m_mutex);
    const auto f=m_frontends.find(address);
    if(m_failed || f==m_frontends.end() || f->second.thread!=thread || f->second.append ||
        bytes.empty() || bytes.size()%400 || bytes.size()>512*400 ||
        bytes.size()/400<f->second.viewport_end || f->second.viewports.empty()) return {};
    const auto& v=f->second;
    for(const auto& member:v.viewports)
        if(!std::equal(member.records.begin(),member.records.end(),bytes.begin()+member.first*400)) return {};
    return std::make_shared<Table>(Table{address,v.allocation,v.frame,v.backend,v.viewports,{bytes.begin(),bytes.end()}});
}

} // namespace detroitvr
