#pragma once

#include "common/PrivateProjectionPath.hpp"

#include <compare>
#include <cstddef>

#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <vector>

namespace detroitvr {

class PrivateCameraImageGraph;
// Per-render-transaction data lineage, not a Vulkan synchronization validator.
// Feed in ACTUAL executed/submitted operations in dependency order. The live
// adapter must first resolve command generations, descriptors and barriers.
// Unknown access, aliases, discarded contents and cross-queue edges reject.
class PrivateCameraImageLineage {
public:
    using Version = uint64_t;
    enum class Kind { Buffer, Image };
    enum class Route { Generated, Direct };
    struct EyeState {
        uint64_t session{}, space{}, cut{}, applied_culling{}, history_epoch{}, eye_sequence{};
        bool valid() const noexcept {
            return session && space && cut && applied_culling && history_epoch && eye_sequence;
        }
        bool operator==(const EyeState&) const = default;
    };
    struct Resource {
        uint64_t handle{}, generation{}, allocation{}, allocation_generation{}, offset{}, size{};
        Kind kind{};
        uint32_t width{}, height{}, format{};
        // WSI images have no application VkDeviceMemory binding. Preserve
        // their actual owner instead of inventing an allocation/byte extent.
        uint64_t swapchain{}, swapchain_generation{};
        uint32_t image_index{};
        bool operator==(const Resource&) const = default;
    };
    struct Operation {
        uint64_t queue{}, submit{}, command{}, recording{}, event{};
        // Only the adapter's flattened ORIGINAL submission may supply this.
        // Local command event counters cannot order distinct/repeated buffers.
        uint64_t execution{};
        auto operator<=>(const Operation&) const = default;
    };
    struct Camera {
        uint64_t transaction{}, source{}, pose{}, frame{};
        uint32_t eye{};
        uint64_t source_generation{};
        EyeState eye_state;
        bool operator==(const Camera&) const = default;
    };
    struct Member { uint32_t id{}; Route route{}; auto operator<=>(const Member&) const = default; };
    // Same member ID may execute many times. Bindings and lifetime-only
    // users do not supply producer evidence.
    struct Producer {
        Member member;
        Operation operation;
        auto operator<=>(const Producer&) const = default;
    };
    static constexpr std::size_t max_producers=4096;
    static constexpr std::size_t max_samples=512;
    struct SampleBinding {
        uint64_t descriptor_set{}, binding_generation{}, descriptor_generation{}, view{}, view_generation{};
        uint32_t set{}, binding{}, element{};
        bool valid() const noexcept {
            return descriptor_set && binding_generation && descriptor_generation && view && view_generation;
        }
        auto operator<=>(const SampleBinding&) const = default;
    };
    struct ImageSample {
        Operation writer, reader;
        uint64_t image{}, generation{}, observed_version{}, dependency{};
        SampleBinding binding;
        bool eye_owned{}, certified_independent{};
        auto operator<=>(const ImageSample&) const = default;
    };
    struct OcclusionUse {
        Operation preparation, filter, reader;
        uint64_t image{}, generation{}, semaphore{}, semaphore_generation{};
        SampleBinding binding;
        auto operator<=>(const OcclusionUse&) const = default;
    };
    struct Read {
        Version version{};
        // Nonzero token issued by the adapter's verified memory-dependency
        // chain. A later submit number alone must never set this field.
        uint64_t dependency{};
        // Supply this only for an actual executed sampled descriptor. LOADs
        // and buffer dependencies deliberately do not use this field.
        std::optional<SampleBinding> sample;
        // Render-pass output is stored later than its sampling draw.
        std::optional<Operation> sample_reader;
    };
    struct Target {
        uint64_t swapchain{}, generation{}, acquire{}, image{};
        uint32_t index{};
        uint64_t resource_generation{}; // observer WSI creation generation, not acquisition epoch
        bool operator==(const Target&) const = default;
    };
    struct Link {
        Camera camera;
        Target target;
        Resource resource;
        Operation operation;
        Version version{};
        uint64_t visibility_dependency{};
        std::vector<Member> members;
        std::vector<Producer> producers;
        std::vector<ImageSample> samples;
        std::vector<OcclusionUse> occlusion;
        PrivateProjectionPath projection_path;
    };
    bool begin(Camera camera, std::span<const Member> complete_members);
    // Register exact resources/subresources and allocations. Unsupported
    // partial image coverage must invalidate, not inherit a full-image label.
    bool resource(Resource resource);
    void destroy(uint64_t handle);
    void invalidate(uint64_t handle);
    // A known clear/static texture carries no camera dependency. It is NOT a
    // scene output. World producers supply their exact member; composites
    // propagate ALL sampled camera-dependent inputs and attachment LOAD input.
    // For a pass STORE use the exact contributing draw operations, not the
    // store's own coordinates or other draws that merely touched the target.
    // observed_version must come from the original write report. Independently
    // certified contents need positive evidence; no producer is not proof.
    Version write(uint64_t destination, Operation operation, std::span<const Read> reads,
        std::optional<Member> producer = {}, std::span<const Producer> contributing_draws = {},
        Version observed_version = 0, bool certified_independent = false);
    bool acquire(Target target);
    std::optional<Link> finish(uint64_t image, Read visible_contents, Operation present_dependency);
    bool healthy() const { return m_healthy; }
private:
    friend class PrivateCameraImageGraph;
    // The graph issuer has verified the actual Vulkan present waits for this
    // store. Present is not another command-buffer execution.
    std::optional<Link> finish_presented(uint64_t image, Read visible, Operation store);
    struct Contents {
        Resource resource;
        Operation operation;
        std::set<Producer> producers;
        std::set<ImageSample> samples;
        Version version{}, observed_version{};
        bool certified_independent{};
    };
    uint64_t m_sequence{};
    Camera m_camera{};
    std::map<uint32_t,Route> m_required;
    std::map<uint64_t,Resource> m_resources;
    std::map<uint64_t,Contents> m_contents;
    std::optional<Target> m_target;
    bool m_healthy{}, m_finished{};
};

} // namespace detroitvr
