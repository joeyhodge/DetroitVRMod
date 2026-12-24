#pragma once

#include "NativeCameraOwnership.hpp"
#include <source_location>

namespace detroitvr {

// Causal CPU handoff for camera packets and viewport tables. Arena lifetimes and
// command creation must have been observed; an address/value match cannot
// create an epoch. This never supplies GPU, camera-lifetime or culling proof.
class NativeCameraQueue {
public:
    using Token = uint64_t;
    static constexpr uint32_t packet_opcode=5, viewport_opcode=42;
    struct Command {
        uint64_t backend{}, stream{}, arena{}, allocation{}, epoch{}, generation{};
        uint32_t opcode{};
        bool operator==(const Command&) const = default;
        bool matches(uint64_t owner,uint32_t operation) const noexcept {
            return owner && backend==owner && stream && arena && allocation && epoch && generation && opcode==operation;
        }
    };
    struct Copy {
        Token token{};
        Command command;
        NativeCameraOwnership::Snapshot packet;
    };
    struct Queued {
        Command command;
        uint64_t destination{}, copy{};
        NativeCameraOwnership::Snapshot packet;
    };
    using Snapshot = std::shared_ptr<const Queued>;
    struct Install {
        uint64_t token{}, renderer{};
        Snapshot queued;
    };
    struct TableCopy {
        Token token{};
        Command command;
        NativeCameraOwnership::TableSnapshot source;
    };
    struct QueuedTable {
        Command command;
        uint64_t destination{}, metadata_address{}, copy{};
        std::array<std::byte,40> metadata;
        NativeCameraOwnership::TableSnapshot source;
    };
    using TableSnapshot = std::shared_ptr<const QueuedTable>;

    void arena_constructed(uint64_t arena);
    void arena_retired(uint64_t arena, bool destroyed);
    void command_created(uint64_t backend, uint64_t stream, uint64_t arena, uint32_t opcode);
    Copy begin_copy(uint64_t stream, uint32_t entry, NativeCameraOwnership::Snapshot packet);
    Snapshot end_copy(const Copy& copy, uint64_t destination,
        std::span<const std::byte> source_after, std::span<const std::byte> destination_bytes);
    // Any raw copy at the same address, including an unowned camera, retires
    // the previous packet. Never resurrect its last matching byte snapshot.
    void overwritten(uint64_t destination, uint64_t bytes);
    Install begin_install(uint64_t backend, uint64_t renderer, uint64_t stream,
        uint64_t arena, uint32_t entry, uint64_t packet, std::span<const std::byte> bytes);
    bool end_install(const Install& install, uint64_t packet, std::span<const std::byte> bytes);
    Snapshot installed(uint64_t renderer, uint64_t packet, std::span<const std::byte> bytes) const;
    TableCopy begin_table_copy(uint64_t stream, uint32_t entry, NativeCameraOwnership::TableSnapshot source);
    TableSnapshot end_table_copy(const TableCopy& copy, uint64_t destination, uint64_t metadata_address,
        std::span<const std::byte> metadata, std::span<const std::byte> source_after,
        std::span<const std::byte> destination_bytes);
    TableSnapshot table_command(uint64_t backend, uint64_t stream, uint64_t arena, uint32_t reader,
        uint64_t metadata_address, std::span<const std::byte> metadata, uint64_t destination,
        std::span<const std::byte> destination_bytes) const;
    TableSnapshot begin_table_execution(uint64_t backend, uint64_t stream, uint64_t arena, uint32_t reader,
        uint64_t metadata_address,uint64_t destination) const;
    bool consumed_table(const TableSnapshot& table,uint32_t reader,std::span<const std::byte> metadata,
        std::span<const std::byte> work,std::span<const std::byte> destination_bytes) const;
    bool table_current(const TableSnapshot& table) const;
    static constexpr bool camera_command(uint32_t opcode) { return opcode==packet_opcode || opcode==viewport_opcode; }
    void invalidate(std::source_location site=std::source_location::current());
    std::source_location first_failure() const;
    bool healthy() const;
    size_t retained_commands() const;

private:
    struct Arena { uint64_t allocation{}, epoch{}; };
    struct Stream { Command identity; uint64_t writing{}; Snapshot packet; TableSnapshot table; };
    struct Selection { uint64_t writing{}; Snapshot queued; };
    Token next();
    bool current(const Command& command) const;
    bool retained(const Snapshot& packet) const;
    bool retained_table(const TableSnapshot& table) const;
    void retire_stream(uint64_t stream);
    mutable std::recursive_mutex m_mutex;
    uint64_t m_sequence{};
    bool m_failed{};
    std::source_location m_failure{};
    std::map<uint64_t,Arena> m_arenas;
    std::map<uint64_t,Stream> m_streams;
    std::map<uint64_t,Selection> m_installed;
};

} // namespace detroitvr
