#include "NativeCameraQueue.hpp"

#include <algorithm>
#include <cstring>

namespace detroitvr {

NativeCameraQueue::Token NativeCameraQueue::next() {
    if (m_failed || m_sequence==UINT64_MAX) { invalidate(); return 0; }
    return ++m_sequence;
}
void NativeCameraQueue::invalidate(std::source_location site) {
    std::scoped_lock lock(m_mutex);
    if (!m_failed) m_failure=site;
    m_failed=true;
}
std::source_location NativeCameraQueue::first_failure() const { std::scoped_lock lock(m_mutex); return m_failure; }
bool NativeCameraQueue::healthy() const { std::scoped_lock lock(m_mutex); return !m_failed; }
size_t NativeCameraQueue::retained_commands() const { std::scoped_lock lock(m_mutex); return m_streams.size(); }

void NativeCameraQueue::arena_constructed(uint64_t address) {
    std::scoped_lock lock(m_mutex);
    if (!address || (!m_arenas.contains(address) && m_arenas.size()>=64)) { invalidate(); return; }
    arena_retired(address,true);
    const auto token=next(); m_arenas[address]={token,token};
}
void NativeCameraQueue::arena_retired(uint64_t address, bool destroyed) {
    std::scoped_lock lock(m_mutex);
    const auto arena=m_arenas.find(address);
    if (arena==m_arenas.end()) return;
    std::erase_if(m_installed,[&](const auto& p){return p.second.queued && p.second.queued->command.arena==address;});
    std::erase_if(m_streams,[&](const auto& p){return p.second.identity.arena==address;});
    if (destroyed) m_arenas.erase(arena);
    else arena->second.epoch=next();
}
void NativeCameraQueue::retire_stream(uint64_t stream) {
    std::erase_if(m_installed,[&](const auto& p){return p.second.queued && p.second.queued->command.stream==stream;});
    m_streams.erase(stream);
}
void NativeCameraQueue::command_created(uint64_t backend, uint64_t stream, uint64_t address, uint32_t opcode) {
    std::scoped_lock lock(m_mutex);
    retire_stream(stream);
    const auto arena=m_arenas.find(address);
    if (m_failed || !backend || !stream || !camera_command(opcode) || arena==m_arenas.end()) return;
    if (m_streams.size()>=1024) { invalidate(); return; }
    const auto& a=arena->second;
    m_streams[stream]={{backend,stream,address,a.allocation,a.epoch,next(),opcode}};
}
bool NativeCameraQueue::current(const Command& c) const {
    const auto a=m_arenas.find(c.arena); const auto s=m_streams.find(c.stream);
    return !m_failed && c.generation && a!=m_arenas.end() && a->second.allocation==c.allocation &&
        a->second.epoch==c.epoch && s!=m_streams.end() && s->second.identity==c;
}
bool NativeCameraQueue::retained(const Snapshot& packet) const {
    if (!packet || !current(packet->command)) return false;
    const auto& s=m_streams.at(packet->command.stream);
    return !s.writing && s.packet==packet;
}
NativeCameraQueue::Copy NativeCameraQueue::begin_copy(
    uint64_t stream, uint32_t entry, NativeCameraOwnership::Snapshot packet) {
    std::scoped_lock lock(m_mutex);
    const auto s=m_streams.find(stream);
    if (s==m_streams.end()) return {};
    auto& value=s->second;
    // A second/unsupported writer removes the old selection, even on failure.
    value.packet.reset(); value.writing=0;
    if (!current(value.identity) || value.identity.opcode!=packet_opcode || entry!=0 || !packet || packet->stock_append_only ||
        !packet->producer || !packet->lineage ||
        packet->identity.backend!=value.identity.backend) return {};
    value.writing=next();
    return {value.writing,value.identity,std::move(packet)};
}
void NativeCameraQueue::overwritten(uint64_t address, uint64_t bytes) {
    std::scoped_lock lock(m_mutex);
    if (!bytes) return;
    if (!address || address>UINT64_MAX-bytes) { invalidate(); return; }
    for (auto& [stream,s]:m_streams) if (s.packet) {
        const auto p=s.packet->destination;
        const auto overlap=p>=address ? p-address<bytes : address-p<stereo::kQuanticCameraPacketSize;
        if (overlap) s.packet.reset();
    }
    for(auto& [stream,s]:m_streams) if(s.table) {
        const auto overlaps=[&](uint64_t p,uint64_t length) {
            return p>=address ? p-address<bytes : address-p<length;
        };
        if(overlaps(s.table->destination,s.table->source->bytes.size()) || overlaps(s.table->metadata_address,40))
            s.table.reset();
    }
    std::erase_if(m_installed,[&](const auto& p){return p.second.queued && !retained(p.second.queued);});
}
NativeCameraQueue::Snapshot NativeCameraQueue::end_copy(const Copy& c, uint64_t destination,
    std::span<const std::byte> source_after, std::span<const std::byte> bytes) {
    std::scoped_lock lock(m_mutex);
    overwritten(destination,stereo::kQuanticCameraPacketSize);
    if (!current(c.command) || !c.token || !c.packet ||
        m_streams.at(c.command.stream).writing!=c.token ||
        bytes.size()!=stereo::kQuanticCameraPacketSize || source_after.size()!=bytes.size() ||
        !std::equal(bytes.begin(),bytes.end(),c.packet->bytes.begin()) ||
        !std::equal(source_after.begin(),source_after.end(),c.packet->bytes.begin())) return {};
    auto result=std::make_shared<Queued>(Queued{c.command,destination,c.token,c.packet});
    auto& s=m_streams.at(c.command.stream);s.packet=result;s.writing=0;
    return result;
}
NativeCameraQueue::Install NativeCameraQueue::begin_install(uint64_t backend, uint64_t renderer,
    uint64_t stream, uint64_t arena, uint32_t entry, uint64_t packet, std::span<const std::byte> bytes) {
    std::scoped_lock lock(m_mutex);
    m_installed.erase(renderer);
    const auto s=m_streams.find(stream);
    if (!renderer || s==m_streams.end() || !current(s->second.identity) || s->second.writing || entry!=0 ||
        s->second.identity.backend!=backend || s->second.identity.arena!=arena || !s->second.packet ||
        s->second.packet->destination!=packet || !NativeCameraOwnership::matches_source(s->second.packet->packet,bytes)) return {};
    if (m_installed.size()>=64) { invalidate(); return {}; }
    Install result{next(),renderer,s->second.packet};
    m_installed[renderer]={result.token,result.queued}; return result;
}
bool NativeCameraQueue::end_install(const Install& install,uint64_t packet,std::span<const std::byte> bytes) {
    std::scoped_lock lock(m_mutex);
    const auto s=m_installed.find(install.renderer);
    if (!install.token || !retained(install.queued) || packet!=install.queued->destination ||
        s==m_installed.end() || s->second.writing!=install.token || s->second.queued!=install.queued ||
        !NativeCameraOwnership::matches_source(install.queued->packet,bytes)) return false;
    s->second.writing=0; return true;
}
NativeCameraQueue::Snapshot NativeCameraQueue::installed(
    uint64_t renderer,uint64_t address,std::span<const std::byte> bytes) const {
    std::scoped_lock lock(m_mutex);
    const auto s=m_installed.find(renderer);
    if (s==m_installed.end() || s->second.writing || !retained(s->second.queued) ||
        s->second.queued->destination!=address || !NativeCameraOwnership::matches_source(s->second.queued->packet,bytes)) return {};
    return s->second.queued;
}

NativeCameraQueue::TableCopy NativeCameraQueue::begin_table_copy(
    uint64_t stream,uint32_t entry,NativeCameraOwnership::TableSnapshot source) {
    std::scoped_lock lock(m_mutex);
    const auto s=m_streams.find(stream);
    if(s==m_streams.end()) return {};
    auto& v=s->second;v.table.reset();v.writing=0;
    if(!current(v.identity) || v.identity.opcode!=viewport_opcode || entry!=1 || !source || source->backend!=v.identity.backend ||
        !source->allocation || !source->frame_scope || source->members.empty() || source->bytes.empty() ||
        source->bytes.size()%400 || source->bytes.size()>512*400) return {};
    v.writing=next();return {v.writing,v.identity,std::move(source)};
}
NativeCameraQueue::TableSnapshot NativeCameraQueue::end_table_copy(const TableCopy& copy,
    uint64_t destination,uint64_t metadata_address,std::span<const std::byte> metadata,
    std::span<const std::byte> source_after,std::span<const std::byte> bytes) {
    std::scoped_lock lock(m_mutex);
    if(!copy.source) return {};
    overwritten(destination,copy.source->bytes.size());
    uint32_t count{};
    if(metadata.size()==40) std::memcpy(&count,metadata.data()+24,4);
    if(!copy.token || !current(copy.command) || m_streams.at(copy.command.stream).writing!=copy.token ||
        !metadata_address || metadata_address>UINT64_MAX-40 || metadata.size()!=40 ||
        count!=copy.source->bytes.size()/400 || source_after.size()!=copy.source->bytes.size() ||
        bytes.size()!=source_after.size() || !std::equal(bytes.begin(),bytes.end(),copy.source->bytes.begin()) ||
        !std::equal(source_after.begin(),source_after.end(),copy.source->bytes.begin())) return {};
    auto result=std::make_shared<QueuedTable>();
    result->command=copy.command;result->destination=destination;result->metadata_address=metadata_address;
    result->copy=copy.token;result->source=copy.source;
    std::copy(metadata.begin(),metadata.end(),result->metadata.begin());
    auto& s=m_streams.at(copy.command.stream);s.table=result;s.writing=0;return result;
}
NativeCameraQueue::TableSnapshot NativeCameraQueue::table_command(uint64_t backend,uint64_t stream,
    uint64_t arena,uint32_t reader,uint64_t metadata_address,std::span<const std::byte> metadata,
    uint64_t destination,std::span<const std::byte> bytes) const {
    std::scoped_lock lock(m_mutex);
    const auto table=begin_table_execution(backend,stream,arena,reader,metadata_address,destination);
    if(!table || metadata.size()!=40 || bytes.size()!=table->source->bytes.size() ||
        !std::equal(metadata.begin(),metadata.end(),table->metadata.begin()) ||
        !std::equal(bytes.begin(),bytes.end(),table->source->bytes.begin())) return {};
    return table;
}

bool NativeCameraQueue::retained_table(const TableSnapshot& table) const {
    if(!table || !table->source || !current(table->command)) return false;
    const auto& stream=m_streams.at(table->command.stream);
    return !stream.writing && stream.table==table;
}

NativeCameraQueue::TableSnapshot NativeCameraQueue::begin_table_execution(uint64_t backend,uint64_t stream,
    uint64_t arena,uint32_t reader,uint64_t metadata_address,uint64_t destination) const {
    std::scoped_lock lock(m_mutex);
    const auto s=m_streams.find(stream);
    if(s==m_streams.end() || reader!=0 || !retained_table(s->second.table)) return {};
    const auto& table=s->second.table;
    if(!table->command.matches(backend,viewport_opcode) || table->command.arena!=arena ||
        table->metadata_address!=metadata_address || table->destination!=destination) return {};
    return table;
}

bool NativeCameraQueue::consumed_table(const TableSnapshot& table,uint32_t reader,std::span<const std::byte> metadata,
    std::span<const std::byte> work,std::span<const std::byte> bytes) const {
    std::scoped_lock lock(m_mutex);
    if(reader!=2 || !retained_table(table) || metadata.size()!=40 || work.size()!=40 ||
        bytes.size()!=table->source->bytes.size()) return false;
    uint64_t destination{};
    std::memcpy(&destination,work.data()+32,sizeof(destination));
    // The original consumer copies metadata[0..31], then installs the
    // arena table pointer in the stack work record instead of metadata[32].
    return destination==table->destination &&
        std::equal(metadata.begin(),metadata.end(),table->metadata.begin()) &&
        std::equal(work.begin(),work.begin()+32,table->metadata.begin()) &&
        std::equal(bytes.begin(),bytes.end(),table->source->bytes.begin());
}

bool NativeCameraQueue::table_current(const TableSnapshot& table) const {
    std::scoped_lock lock(m_mutex);
    return retained_table(table);
}

} // namespace detroitvr
