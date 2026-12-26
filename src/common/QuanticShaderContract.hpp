#pragma once

#include <cstddef>
#include <cstdint>
#include <array>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace detroitvr {

inline constexpr std::size_t kRetailOffaxisHbaoBytes = 25468;
enum class QuanticCameraBufferRole { PassCamera, ViewportInput, GeneratedMatrices };
enum class QuanticDisplayShader { Unknown, QuadVertex, CasFragment };
enum class QuanticNeutralShader { Unknown, TriangleVertex, UniformColorFragment };
enum class QuanticSceneColorShader { Unknown, BloomComposite, ViewportGrade, MotionBlurFinish, DepthOfFieldFinish,
    SsrComposite, SsrTileDilation, SsrFilter, SsrResetColor, SsrResetTiles };
// CurrentOnlyReset is OUR separately owned pipeline, never inferred from a
// native shader's layout or supplied as the identity of the original TAA.
enum class QuanticTemporalShader { Unknown, MonoTaa, CurrentOnlyReset, NativeSsrResolve, SsrCurrentOnly, NativeSsrRays,
    NativeSsrMip0, NativeSsrDownsample, StockTaaCurrentColor, StockTaaCurrentColorDepth, StockTaaAreaColor };
constexpr bool stock_current_taa(QuanticTemporalShader s) noexcept {
    return s==QuanticTemporalShader::StockTaaCurrentColor || s==QuanticTemporalShader::StockTaaCurrentColorDepth ||
           s==QuanticTemporalShader::StockTaaAreaColor;
}
enum class QuanticMotionShader { Unknown, ScreenTriangle, VelocityReprojection, RawDepthCopy, AoReduceVertex, AoReduceFragment, SsrDepthFragment };

struct QuanticCameraBindingContract {
    QuanticCameraBufferRole role{};
    uint32_t set{};
    uint32_t binding{};
    uint32_t stride{};
    uint32_t stage{};
    bool operator==(const QuanticCameraBindingContract&) const = default;
};

struct QuanticDepthAlphaSelector {
    uint8_t record_bytes{};
    std::array<uint8_t,4> texture_offsets{}; // zero marks an unused field
    explicit operator bool() const { return record_bytes && texture_offsets[0]; }
};

struct QuanticShaderContract {
    bool parsed{};
    std::vector<QuanticCameraBindingContract> bindings{};
    struct Resource {
        uint32_t set{}, binding{}, type{}, count{};
        bool read_only{};
        bool runtime_array{}; // count comes from the actual descriptor set layout
        bool operator==(const Resource&) const = default;
    };
    bool access_complete{};
    bool external_writes_excluded{}; // No storage or transform feedback writes; not a content proof.
    // Exact audited program, not ABI/name similarity. Zero cannot be replayed.
    uint32_t generated_replay_program{};
    bool indexed_matrix_reader{}; // exact vertex code, not just matching buffer ABI
    bool indexed_position_table{}; // audited B52 row selects read-only set 1/B39
    bool indexed_tangent_table{}; // the audited vertex program also reads B40 from the same row
    bool depth_alpha_vertex{};
    QuanticDepthAlphaSelector depth_alpha_fragment{};
    bool direct_pass_matrix_reader{};
    QuanticDisplayShader display_shader{}; // exact program identity, not pixel coverage
    QuanticNeutralShader neutral_shader{};
    QuanticTemporalShader temporal_shader{};
    QuanticMotionShader motion_shader{};
    QuanticSceneColorShader scene_color_shader{};
    bool occlusion_writer{};
    bool occlusion_preparation{};
    uint32_t occlusion_color_outputs{};
    bool occlusion_downsample{};
    bool occlusion_offaxis{}; // separate private candidate, never native HBAO
    bool occlusion_tile_reduce{};
    bool scene_zone_reflection{};
    uint8_t reflection_cluster_pass{}; // 1..3 finest, 4..6 coarse, 7 counter reset.
    bool scene_zone_vertex{};
    uint32_t scene_zone_writer_slots{}, scene_zone_object_bytes{};
    uint32_t stage{};
    std::string entry;
    std::vector<Resource> resources;
};

// Read-only structural reflection, independent of OpName, build-specific set
// numbers, capture UIDs and shader SSA numbering. This proves ABI only, NOT
// that a descriptor belongs to the main camera or reaches final gl_Position.
// Supply valid module bytes accepted by Vulkan; SPIRV-Reflect is not a validator.
QuanticShaderContract reflect_quantic_camera_contract(std::span<const uint32_t> spirv);

// Unchanged R8 mip-zero contents from the locally captured AO inputs.
bool matches_quantic_ao_noise(std::span<const std::byte> texels);
// Only the validated scratch-replay replacement. Never a native shader pin.
bool matches_quantic_zone_reflection_reset(std::span<const uint32_t> spirv);
// Exact normal packed-mask pairs only. Slot -1 is the b9 reflection reader.
// Neither the old sentinel nor the authored-255 replay control is accepted.
bool matches_quantic_zone_validity_program(std::span<const uint32_t> original,
    std::span<const uint32_t> replacement,int color_slot);
std::optional<std::array<unsigned char,32>> quantic_program_fingerprint(std::span<const uint32_t> words);
bool stock_sharp_focus(std::span<const uint32_t> original,std::span<uint32_t> sharp);
// This variant changes only resolved RGB, not the native depth, flags or contour outputs.
inline constexpr size_t kStockTaaBytes=37236;
using StockTaaColorModule=std::array<uint32_t,37028/sizeof(uint32_t)>;
std::unique_ptr<StockTaaColorModule> stock_taa_current_color(std::span<const uint32_t> original) noexcept;
// Supersampled scenes use a separate compute program with a fractional box filter.
inline constexpr size_t kStockTaaDownsampleBytes=40316;
using StockTaaAreaModule=std::array<uint32_t,32028/sizeof(uint32_t)>;
std::unique_ptr<StockTaaAreaModule> stock_taa_area_color(std::span<const uint32_t> original) noexcept;
// Simulator experiment: make B17 independent of the previous eye's depth.
bool stock_taa_center_depth(StockTaaColorModule& current) noexcept;
struct QuanticZoneVariant {
    std::string_view source_hash, replacement_hash;
    size_t replacement_bytes{};
};
std::optional<QuanticZoneVariant> quantic_zone_variant(size_t source_bytes,
    const std::array<unsigned char,32>& fingerprint,int color_slot) noexcept;

} // namespace detroitvr
