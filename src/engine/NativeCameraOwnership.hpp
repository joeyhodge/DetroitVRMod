#pragma once

#include "common/QuanticCameraPacket.hpp"

#include <map>
#include <memory>
#include <mutex>

namespace detroitvr {

struct NativeCameraPreparation;
class NativeCameraVisibility;

// CPU provenance only. These tokens cannot authorize a GPU draw or temporal
// reuse. Camera allocation lifetime is observed independently of selection.
class NativeCameraOwnership {
public:
    using Token = uint64_t;
    struct Identity {
        uint64_t frontend{}, allocation{}, frame_scope{}, selection{}, camera{};
        uint32_t cpu_frame{};
        uint64_t backend{};
        uint64_t camera_lifetime{}; // zero for objects whose construction was not observed
        bool operator==(const Identity&) const = default;
    };
    struct Packet {
        Identity identity{};
        Token producer{}, lineage{};
        std::array<std::byte, stereo::kQuanticCameraPacketSize> bytes{};
        std::shared_ptr<const NativeCameraPreparation> preparation;
        std::shared_ptr<const NativeCameraVisibility> visibility;
        bool stock_append_only{};
    };
    using Snapshot = std::shared_ptr<const Packet>;
    struct Build {
        Token token{};
        uint64_t destination{}, thread{};
        Identity identity{};
    };
    struct Copy {
        Token token{};
        uint64_t source{}, destination{};
        Snapshot packet;
    };
    struct Viewports {
        Snapshot packet;
        uint32_t first{};
        bool auxiliary_camera{}; // Native append argument, not a row number.
        std::array<std::byte, 2 * stereo::kQuanticViewportStride> records;
        uint32_t unjittered() const noexcept { return first+1; }
    };
    struct Append {
        Token token{};
        uint64_t thread{};
        Identity identity;
        uint32_t first{};
        bool auxiliary_camera{};
        Snapshot packet;
    };
    struct Table {
        uint64_t frontend{}, allocation{}, frame_scope{}, backend{};
        std::vector<Viewports> members;
        std::vector<std::byte> bytes;
    };
    using TableSnapshot = std::shared_ptr<const Table>;

    void constructed(uint64_t frontend, uint64_t backend = 0);
    void destroyed(uint64_t frontend);
    void camera_constructed(uint64_t camera);
    void camera_destroyed(uint64_t camera);
    Token camera_lifetime(uint64_t camera) const;
    // Same physical source across separate selections/rebuilds of this frame.
    // This is identity only, NOT proof of equal authored matrices or main view.
    static bool same_camera_frame(const Identity& a, const Identity& b);
    Token begin_frame(uint64_t frontend, uint64_t thread);
    // Before selection: obtain an observed frame/allocation and optional camera
    // lifetime for the earlier native preparation callback. No matrix scanning.
    std::optional<Identity> preparation_identity(uint64_t frontend, uint64_t camera,
        uint64_t thread, uint32_t cpu_frame) const;
    bool end_frame(uint64_t frontend, Token frame, uint64_t thread);
    Token begin_selection(uint64_t frontend, uint64_t camera, uint64_t thread);
    bool end_selection(uint64_t frontend, Token selection, uint64_t camera, uint64_t thread);
    Build begin_build(uint64_t frontend, uint64_t destination, uint64_t thread);
    Snapshot end_build(const Build& build, uint64_t thread, std::span<const std::byte> bytes,
        std::shared_ptr<const NativeCameraPreparation> preparation = {},
        std::shared_ptr<const NativeCameraVisibility> visibility = {});
    Copy begin_copy(uint64_t source, uint64_t destination, std::span<const std::byte> source_bytes);
    Snapshot end_copy(const Copy& copy, std::span<const std::byte> source_after,
        std::span<const std::byte> destination_bytes, bool field_copy);
    Snapshot lookup(uint64_t packet, std::span<const std::byte> observed) const;
    Snapshot snapshot_current(uint64_t packet, std::span<const std::byte> observed) const;
    static bool matches_source(const Snapshot& packet, std::span<const std::byte> observed);
    std::optional<Identity> selected(uint64_t frontend,uint64_t thread) const;
    Append begin_viewports(uint64_t frontend, uint64_t thread, uint32_t first,
        bool auxiliary_camera, Snapshot packet);
    // Warm-up only, at the original primary append with live preparation and
    // visibility independently verified. Never fills the packet address map.
    Snapshot stock_display_append(uint64_t frontend,uint64_t thread,std::span<const std::byte> packet,
        std::shared_ptr<const NativeCameraPreparation> preparation,
        const NativeCameraVisibility& visibility);
    // Returning two rows is lifetime evidence, not necessarily camera ownership.
    enum class AppendResult { Invalid, Unattributed, Owned };
    AppendResult end_viewports(const Append& append, uint64_t thread, uint32_t end,
        std::span<const std::byte> packet_after, std::span<const std::byte> records);
    // Captures only explicitly observed append membership. Unknown records
    // remain unowned, not heuristically promoted to the main camera.
    TableSnapshot snapshot_table(uint64_t frontend, uint64_t thread,
        std::span<const std::byte> table) const;
    // A caller holding an immutable snapshot may finish an old queued frame,
    // but a reused CPU address never recovers its old packet without new lineage.
    void forget_packet(uint64_t address);
    void invalidate();
    bool healthy() const;
    size_t packet_count() const;

private:
    struct Frontend {
        uint64_t allocation{}, frame{}, thread{}, selection{}, camera{}, selecting{}, pending_camera{}, backend{};
        uint64_t camera_lifetime{}, pending_lifetime{};
        bool inside_frame{};
        uint64_t append{};
        uint32_t viewport_end{};
        std::vector<Viewports> viewports;
    };
    struct Slot { Token writing{}; Snapshot packet; uint64_t frontend{}; };
    Token next();
    static bool same_source(std::span<const std::byte> a, std::span<const std::byte> b);
    mutable std::recursive_mutex m_mutex;
    uint64_t m_sequence{};
    bool m_failed{};
    std::map<uint64_t, Frontend> m_frontends;
    std::map<uint64_t, Token> m_cameras;
    std::map<uint64_t, Slot> m_packets;
};

} // namespace detroitvr
