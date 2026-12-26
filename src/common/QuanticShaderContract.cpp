#include "QuanticShaderContract.hpp"
#include "shaders/generated/QuanticAoColorReaders.hpp"
#include "shaders/generated/QuanticIndexedMatrixReaders.hpp"
#include "shaders/generated/QuanticZoneWriterPins.hpp"
#include "shaders/generated/QuanticZoneValidityPins.hpp"

#include <algorithm>
#include <array>
#include <initializer_list>
#include <new>
#include <unordered_map>
#include <unordered_set>
#include <spirv_reflect.h>
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <bcrypt.h>
#pragma comment(lib, "bcrypt.lib")

namespace detroitvr {
namespace {
using Block = SpvReflectBlockVariable;

bool byte_digest(std::span<const std::byte> bytes, std::array<unsigned char,32>& digest) {
    BCRYPT_ALG_HANDLE algorithm{};
    if (BCryptOpenAlgorithmProvider(&algorithm,BCRYPT_SHA256_ALGORITHM,nullptr,0)<0) return false;
    const auto status=BCryptHash(algorithm,nullptr,0,
        reinterpret_cast<PUCHAR>(const_cast<std::byte*>(bytes.data())),static_cast<ULONG>(bytes.size()),
        digest.data(),static_cast<ULONG>(digest.size()));
    BCryptCloseAlgorithmProvider(algorithm,0);
    return status>=0;
}
bool program_digest(std::span<const uint32_t> words, std::array<unsigned char,32>& digest) {
    return byte_digest(std::as_bytes(words),digest);
}
bool program_hash(std::span<const uint32_t> words, const std::array<unsigned char,32>& expected) {
    std::array<unsigned char,32> digest{};
    return program_digest(words,digest) && digest==expected;
}
template<class Pin>
const Pin* program_pin(std::span<const uint32_t> words,std::span<const Pin> pins) {
    const auto end=pins.end();
    auto it=std::lower_bound(pins.begin(),end,words.size_bytes(),
        [](const auto& pin,size_t bytes){return pin.bytes<bytes;});
    if(it==end || it->bytes!=words.size_bytes()) return nullptr;
    std::array<unsigned char,32> digest;
    if(!program_digest(words,digest)) return nullptr;
    char hex[64];
    constexpr char alphabet[]="0123456789abcdef";
    for(size_t n{};n<digest.size();++n) {
        hex[2*n]=alphabet[digest[n]>>4];
        hex[2*n+1]=alphabet[digest[n]&15];
    }
    for(;it!=end && it->bytes==words.size_bytes();++it)
        if(it->sha256==std::string_view(hex,sizeof(hex))) return &*it;
    return nullptr;
}
template<class Pin,class Get>
uint32_t program_role(std::span<const uint32_t> words,std::span<const Pin> pins,Get role) {
    const auto* pin=program_pin(words,pins);
    return pin ? role(*pin) : 0;
}
uint32_t occlusion_color_outputs(std::span<const uint32_t> words) {
    return program_role(words,std::span<const QuanticAoReaderPin>(kQuanticAoReaderPins),
        [](const auto& pin){return pin.outputs;});
}
QuanticDepthAlphaSelector depth_alpha_selector(std::span<const uint32_t> words) {
    struct Pin { size_t bytes; std::string_view sha256; QuanticDepthAlphaSelector selector; };
    // Each entry was audited from the B52 row to all B12 samples in the fragment.
    constexpr Pin pins[]{
        {3708,"66bd77fbdd48e0f82d2d98318ce4ba9b9873ef2026b506202c73e236384f5580",{48,{32}}},
        {3708,"bd8f3f864ce4932064e57be01e4dd4472c1ff2203c88536d087cab5664f4b9ac",{48,{32}}},
        {3836,"0a02f8ad68d6ccfab5d8b82263257d2dc5a04b3c954d5dd824f48762cf55da51",{48,{40}}},
        {3836,"a051177acf0769ccf4943d3f8a15c59d438a6c8d6718c5ecf6a962cb69d8769c",{48,{40}}},
        {3836,"b399f9f83a767d34eb72322dbd59138fe914c420694612ea4c1146b9edc3b081",{48,{36}}},
        {3836,"2bac4750f1604aa6fccc566494cc3261fafc1bb3e6c3d41bd9a1b7f247980248",{48,{36}}},
        {3836,"0007c1e5240904571e7367218e936ae6271e5cb830814f71bb8cc54bb17e2b96",{48,{36}}},
        {3836,"6bbddb39eec6508eb0cb1b806adbb2a1b53dea971e57db82d7068b6120c3025d",{48,{36}}},
        {3836,"7354ecf0b86193e3202a697463d0fd6c17e697918c897062cfdb94805fb837ab",{48,{40}}},
        {3836,"8d643ac0cca2cd43e8598f668caf6eb47d50082e9cc97bf25e653c98cf3559e4",{48,{36}}},
        {3836,"e56d2d4044b21ebd66c373be08a95fb116bc10c5fed9602dd45a275b14c8c5f0",{48,{36}}},
        {3836,"e6ab7568095d6c9a0a5755589cfc9762c9612b82040861eafb18b9d3f0ea1d49",{48,{40}}},
        {3836,"fc23e71030d37a495d238f7f732bd5fafdb7f32639fd650c17797e01e185f5f3",{48,{40}}},
        {3848,"202c0ed32c808cc1cc28f35a5594b25ec6f50f96d645fa2d82e7833784171f32",{48,{40}}},
        {3892,"36c34163f88a30504074db499158de8c43ee57e910b4d12efd8205f1edbec999",{48,{36}}},
        {3892,"6a73126bf1bc7ecc5e29fe524ebb9b7c17099a31b6393cde4b7d650f856e801a",{48,{40}}},
        {3892,"d617a3e47875fc2e8c39b926a45eda709d72b47ef31112e2cf81f6a3dbbde68a",{48,{40}}},
        {3916,"2e0e4d8adfae69b5b6208a4e02e42296725d2de489d2c5862ab482485d0fbc49",{48,{32}}},
        {3916,"5295c4942f7a1d7e3e717f063d84e29fd9c6eefdf54653e6e99a31a23512e3e8",{48,{32}}},
        {3916,"cc9c5a7c9ff7598424b1b030923dfd33715c007d3b5fd41a3ddb734ac14446a9",{48,{36}}},
        {3996,"1ed0b38b1e6e86d3a6c1e745f5b7ed9e3dfa383b3fc7247e44d75f5bf0d25c82",{64,{44}}},
        {3996,"adad9d96f5ba421a20aa0e5318ad76a588fcd321e2ba93a2337619b8969fd41c",{64,{36}}},
        {4032,"8b766a0f94a2994a751703d357bc20e79cc891378bec38252284f95443bf572e",{48,{36}}},
        {4044,"c22c59f89071901c759c536f8febd853d05389fcdd487b9dd3d45b8ce893a6dc",{48,{36}}},
        {4044,"c9949031b8e9acc7bace488246987d1759ea3355636cbc54b2446baf604e514b",{48,{36}}},
        {4092,"f505b6cdcc890929390bb444f5970ff47203e61c7526020085086880a4ca277a",{48,{36}}},
        {4104,"87da6ffd38b9a4338e2f93836879bd907f9a0b4da381a18e6c9eb575fd3668c3",{48,{36}}},
        {4212,"37e30aa67c3d55f129257481b060b814bfd1d9ac1897d390a7358ce2d08daf59",{48,{32}}},
        {4308,"f727b2ced784364bfaaebb2acc5348234eb6150f6f86becc50e071637359dd21",{64,{32,44}}},
        {4372,"2d4e8c7e96e7d6fa33d9f42e9a5848787b1b53234b9a33627a2f354f6d5f2ad7",{48,{36}}},
        {4372,"40883083e0358d077dbadeccbcb6ead319bb0d448cf6693c58945601d59f730b",{48,{36}}},
        {4396,"41ea88b95724b5cd4dc861929adef93ecfd6681da55b11e320885672da81aca9",{48,{36}}},
        {4396,"81e2f06889fb38a7016b5dbc9022b2be6b332797c28639a6d739996445ed5e54",{48,{36}}},
        {4412,"34a715752d12e6470435e6bc58fb9dbf722ee92dabb42314c837dbd6164a5b73",{48,{36}}},
        {5136,"fbaacc4ab42bca919db6ebf08c3c1328a007cdcbc652b5e8183fae81f80e5d67",{64,{36,40,44,48}}},
    };
    const auto* pin=program_pin(words,std::span<const Pin>(pins));
    return pin ? pin->selector : QuanticDepthAlphaSelector{};
}
uint32_t depth_geometry_tables(std::span<const uint32_t> words) {
    struct Pin { size_t bytes; std::string_view sha256; uint32_t tables; };
    // Position (B39) and, where present, normal/tangent (B40) come from
    // members 5 and 7 of the same B52 row published at Location 23.
    constexpr Pin pins[]{
        {12332,"e3c7461e8f5e604ff9bf3b4a1a8191bbdeba2508db4c07abd48481715728d343",1},
        {13148,"fddd6d19463dba79402f0107c6295a56f722f92a6e380748770ea4f053d20c94",1},
        {14000,"227f05f66319da7f8d3f19b2d5bee9153da339b647e08948a959bfa0040206cf",2},
        {14032,"a23b6528980e2e84f4babe46a5825e87809d9bf886b557687d98338daa4a865a",2},
        {15672,"cc460e025caef1427990152abb85110692a921c315561fa78324126750bcc98d",2},
        {15704,"2df9d4eee8a6e0c47fd5656757f9096678c914c67c79f1a80242a3d07d57286d",2},
        {15816,"82a4cb8457727ba82da894cba41baf6d4117723a251481767eb78aab1189ac78",2},
        {15864,"5bae5ca16bb3d15067214aefca6301e3bdfecbf1d194e12ac562ac35a1bf66fd",2},
        {15976,"6b1f6ac0dc367f9dcd109686aae99fdd40c1cde482a535573fa9850ad235f294",2},
    };
    return program_role(words,std::span<const Pin>(pins),[](const auto& pin){return pin.tables;});
}
uint32_t generated_replay_program(std::span<const uint32_t> words) {
    // Audited 256-byte producer; no main-camera or index-coverage inference.
    return words.size_bytes()==8164 && program_hash(words, {
        0xa0,0xe1,0x76,0x9d,0x21,0x95,0x79,0x64,0xa9,0x3e,0x1c,0xe7,0x47,0xfb,0x9a,0x1e,
        0x9e,0xb0,0x1b,0xc8,0x58,0xe7,0x8f,0x00,0x61,0x97,0x5f,0x0e,0x01,0xab,0x0f,0x81}) ? 1u : 0u;
}
QuanticDisplayShader display_shader(std::span<const uint32_t> words) {
    // Walking capture's final display pair. Fragment InputTex is scalar set 0,
    // binding 0. Vertex positions still come from a vertex buffer: recognizing
    // these programs does NOT prove fullscreen coverage or scene provenance.
    if (words.size_bytes()==2032 && program_hash(words, {
        0xa3,0x9a,0x61,0x47,0x03,0xdb,0xb5,0x9d,0x42,0x2d,0xb6,0xb9,0x17,0x73,0xd4,0xfd,
        0x04,0x46,0xa1,0x89,0xdc,0x43,0x3b,0xae,0x29,0x18,0x5e,0xed,0xe6,0x37,0x05,0x93}))
        return QuanticDisplayShader::QuadVertex;
    if (words.size_bytes()==14320 && program_hash(words, {
        0x86,0xdf,0xaa,0x13,0xfc,0x54,0xcf,0x32,0x75,0xa9,0x93,0xb1,0x7f,0x09,0x26,0x3b,
        0x53,0x95,0x5e,0x25,0xb9,0xa7,0x3f,0x53,0xb7,0x0b,0x18,0xa3,0x8b,0xe6,0x0d,0x23}))
        return QuanticDisplayShader::CasFragment;
    return QuanticDisplayShader::Unknown;
}
bool matches_matrix_reader(std::span<const uint32_t> words,std::span<const QuanticIndexedMatrixPin> pins) {
    const auto end=pins.end();
    auto it=std::lower_bound(pins.begin(),end,words.size_bytes(),
        [](const auto& pin,size_t bytes){return pin.bytes<bytes;});
    if(it==end || it->bytes!=words.size_bytes()) return false;
    std::array<unsigned char,32> digest;
    if(!program_digest(words,digest)) return false;
    char hex[64];
    constexpr char alphabet[]="0123456789abcdef";
    for(size_t n{};n<digest.size();++n) {
        hex[2*n]=alphabet[digest[n]>>4];
        hex[2*n+1]=alphabet[digest[n]&15];
    }
    for(;it!=end && it->bytes==words.size_bytes();++it)
        if(it->sha256==std::string_view(hex,sizeof(hex))) return true;
    return false;
}

// Reflect's aggregate NON_WRITABLE flag means ANY descendant is decorated.
// Only the variable or ALL leaves being NonWritable permits retaining a CPU
// snapshot through this shader. Missing/grouped/unsupported proof is writable.
struct StorageAccess {
    struct Node { bool structure{}; std::vector<uint32_t> children; };
    std::unordered_map<uint32_t,Node> types;
    std::unordered_map<uint32_t,uint32_t> variables;
    std::unordered_set<uint32_t> readonly_variables;
    std::unordered_set<uint64_t> readonly_members;
    mutable uint32_t visits{};
    bool logical{true};
    bool untracked_writes{};
    explicit StorageAccess(std::span<const uint32_t> words) {
        for(size_t i=5;i<words.size();i+=words[i]>>16) {
            const auto* w=words.data()+i;const auto n=w[0]>>16;const auto op=w[0]&65535;
            if(op==SpvOpMemoryModel && n>=3 && w[1]!=SpvAddressingModelLogical) logical=false;
            if(((op==SpvOpExecutionMode || op==SpvOpExecutionModeId) && n>=3 && w[2]==SpvExecutionModeXfb) ||
                op==SpvOpImageWrite || op==SpvOpImageTexelPointer || op==SpvOpUntypedVariableKHR ||
                (op==SpvOpCapability && n==2 && w[1]==SpvCapabilityBindlessTextureNV)) untracked_writes=true;
            if(op==SpvOpTypePointer && n==4) {
                if(w[2]==SpvStorageClassPhysicalStorageBuffer) logical=false;
                types[w[1]]={false,{w[3]}};
            } else if((op==SpvOpTypeArray && n==4) || (op==SpvOpTypeRuntimeArray && n==3)) {
                types[w[1]]={false,{w[2]}};
            } else if(op==SpvOpTypeStruct && n>=2) types[w[1]]={true,{w+2,w+n}};
            else if(op==SpvOpVariable && n>=4) variables[w[2]]=w[1];
            else if(op==SpvOpDecorate && n==3 && w[2]==SpvDecorationNonWritable) readonly_variables.insert(w[1]);
            else if(op==SpvOpMemberDecorate && n==4 && w[3]==SpvDecorationNonWritable)
                readonly_members.insert((uint64_t(w[1])<<32)|w[2]);
        }
    }
    bool readonly_type(uint32_t id,unsigned depth=0) const {
        if(depth>=32 || ++visits>65536) return false;
        const auto t=types.find(id);
        if(t==types.end() || t->second.children.empty()) return false;
        for(size_t i=0;i<t->second.children.size();++i)
            if(!(t->second.structure && readonly_members.contains((uint64_t(id)<<32)|i)) &&
                !readonly_type(t->second.children[i],depth+1)) return false;
        return true;
    }
    bool readonly_variable(uint32_t id) const {
        const auto v=variables.find(id);
        return logical && (readonly_variables.contains(id) || (v!=variables.end() && readonly_type(v->second)));
    }
};

// Reflect 1.4.350 omits MatrixStride on arrays of matrices. Read that explicit
// member decoration as well; do not infer matrix packing from ArrayStride.
struct MatrixLayout {
    struct Member { uint32_t stride{}; bool column{}; bool row{}; bool conflicting{}; };
    std::unordered_map<uint64_t, Member> members;
    explicit MatrixLayout(std::span<const uint32_t> words) {
        for (std::size_t i = 5; i < words.size(); i += words[i] >> 16) {
            const auto count = words[i] >> 16;
            if ((words[i] & 65535) != SpvOpMemberDecorate || count < 4) continue;
            const auto decoration = words[i + 3];
            if (decoration != SpvDecorationMatrixStride && decoration != SpvDecorationColMajor &&
                decoration != SpvDecorationRowMajor) continue;
            auto& m = members[(uint64_t{words[i + 1]} << 32) | words[i + 2]];
            if (decoration == SpvDecorationMatrixStride) {
                if (count != 5 || (m.stride && m.stride != words[i + 4])) m.conflicting = true;
                else m.stride = words[i + 4];
            } else if (decoration == SpvDecorationColMajor) m.column = true;
            else m.row = true;
        }
    }
    bool packed_column(const Block& parent, uint32_t member) const {
        if (!parent.type_description) return false;
        const auto* t = parent.type_description->struct_type_description;
        if (!t) t = parent.type_description;
        const auto it = members.find((uint64_t{t->id} << 32) | member);
        return it != members.end() && !it->second.conflicting && it->second.stride == 16 &&
            it->second.column && !it->second.row;
    }
};

bool type(const Block& b, SpvReflectTypeFlags flags) {
    return b.type_description && (b.type_description->type_flags & flags) == flags;
}
bool array(const Block& b, uint32_t count, uint32_t stride) {
    if (!b.type_description) return false;
    // Runtime arrays live on the type, not BlockVariable::array in Reflect.
    const auto& a = b.type_description->traits.array;
    return a.dims_count == 1 && a.dims[0] == count && a.stride == stride &&
        a.spec_constant_op_ids[0] == UINT32_MAX;
}
bool mat4(const Block& parent, uint32_t member, const MatrixLayout& layout, uint32_t array_count = 0) {
    const auto& b = parent.members[member];
    return type(b, SPV_REFLECT_TYPE_FLAG_FLOAT | SPV_REFLECT_TYPE_FLAG_MATRIX) &&
        b.numeric.scalar.width == 32 && b.numeric.matrix.column_count == 4 &&
        b.numeric.matrix.row_count == 4 && layout.packed_column(parent, member) &&
        (b.decoration_flags & SPV_REFLECT_DECORATION_COLUMN_MAJOR) &&
        !(b.decoration_flags & SPV_REFLECT_DECORATION_ROW_MAJOR) &&
        (array_count == 0 ? b.array.dims_count == 0 : array(b, array_count, 64));
}
bool vec4(const Block& b, bool floating, uint32_t array_count = 0) {
    return type(b, SPV_REFLECT_TYPE_FLAG_VECTOR | (floating ? SPV_REFLECT_TYPE_FLAG_FLOAT : SPV_REFLECT_TYPE_FLAG_INT)) &&
        b.numeric.scalar.width == 32 && b.numeric.vector.component_count == 4 &&
        (floating || b.numeric.scalar.signedness == 0) &&
        (array_count == 0 ? b.array.dims_count == 0 : array(b, array_count, 16));
}
bool matrices(const Block& b, uint32_t count, const MatrixLayout& layout) {
    if (!type(b, SPV_REFLECT_TYPE_FLAG_STRUCT) || b.member_count != count || b.members == nullptr) return false;
    for (uint32_t i{}; i < count; ++i) {
        if (b.members[i].offset != i * 64 || !mat4(b, i, layout)) return false;
    }
    return true;
}
bool pass_camera(const Block& root, const MatrixLayout& layout) {
    if (root.member_count != 1 || root.members == nullptr || root.members[0].offset != 0) return false;
    const auto& pass = root.members[0];
    if (!type(pass, SPV_REFLECT_TYPE_FLAG_STRUCT) || pass.array.dims_count != 0 || pass.member_count == 0 ||
        pass.members == nullptr || pass.members[0].offset != 0) return false;
    const auto& eye = pass.members[0];
    if (!type(eye, SPV_REFLECT_TYPE_FLAG_STRUCT) || eye.array.dims_count != 0 || eye.member_count < 7 ||
        eye.members == nullptr) return false;
    constexpr std::array<uint32_t, 7> offsets{0, 640, 1280, 1408, 1536, 1664, 1696};
    for (uint32_t i{}; i < offsets.size(); ++i) {
        const auto& m = eye.members[i];
        if (m.offset != offsets[i]) return false;
        if (i < 2) {
            if (!array(m, 2, 320) || !matrices(m, 5, layout)) return false;
        } else if (i < 5) {
            if (!mat4(eye, i, layout, 2)) return false;
        } else if (!vec4(m, true, 2)) return false;
    }
    return true;
}
bool viewport(const Block& root, const MatrixLayout& layout) {
    if (root.member_count != 1 || root.members == nullptr || root.members[0].offset != 0) return false;
    const auto& records = root.members[0];
    if (!array(records, SPV_REFLECT_ARRAY_DIM_RUNTIME, 400) || records.member_count != 4 || !records.members) return false;
    for (uint32_t i{}; i < 3; ++i) {
        if (records.members[i].offset != i * 128 || !mat4(records, i, layout, 2)) return false;
    }
    return records.members[3].offset == 384 && vec4(records.members[3], false);
}
bool generated(const Block& root, const MatrixLayout& layout) {
    return root.member_count == 1 && root.members && root.members[0].offset == 0 &&
        array(root.members[0], SPV_REFLECT_ARRAY_DIM_RUNTIME, 256) && matrices(root.members[0], 4, layout);
}
}

bool matches_quantic_zone_reflection_reset(std::span<const uint32_t> spirv) {
    return spirv.size_bytes()==15416 && program_hash(spirv,{
        0x28,0x4b,0x2a,0x7e,0xf2,0x85,0xe5,0x84,0x2d,0x6c,0x1c,0xd3,0x77,0xd6,0x6a,0x27,
        0x1b,0x4b,0xcc,0x07,0x4b,0x35,0xab,0x85,0xd9,0x06,0x07,0x3f,0xb0,0x41,0x5b,0x8e});
}

std::optional<std::array<unsigned char,32>> quantic_program_fingerprint(std::span<const uint32_t> words) {
    std::array<unsigned char,32> digest{};
    if(words.empty() || words.size_bytes()>8*1024*1024 || !program_digest(words,digest)) return {};
    return digest;
}

static bool native_taa(std::span<const uint32_t> words) {
    return words.size_bytes()==kStockTaaBytes && program_hash(words,{
        0x2b,0xf3,0xe7,0x26,0x5a,0x62,0x3c,0x04,0x28,0xf4,0x65,0x2f,0xed,0x69,0x6f,0xb2,
        0x70,0xf4,0xec,0x84,0x58,0xf9,0x1f,0xf0,0xa1,0x2f,0x90,0x50,0x55,0x57,0x29,0x94});
}

static bool current_color_taa(std::span<const uint32_t> words) {
    return words.size_bytes()==sizeof(StockTaaColorModule) && program_hash(words,{
        0x26,0x67,0x44,0x7c,0x23,0x45,0xdf,0x2e,0xa0,0x4b,0x69,0xe3,0xb1,0x8f,0xa4,0xa1,
        0x79,0x53,0xc6,0x3c,0x3c,0xba,0x88,0xea,0xdf,0x50,0xff,0xb4,0xd9,0x3f,0x06,0xc7});
}

static bool current_depth_taa(std::span<const uint32_t> words) {
    return words.size_bytes()==sizeof(StockTaaColorModule) && program_hash(words,{
        0x30,0x80,0x1d,0x33,0x62,0x09,0xfe,0x86,0xd9,0x3d,0x7e,0xaf,0xc4,0x35,0xe8,0x48,
        0xca,0x08,0x26,0x3a,0x27,0x3e,0x55,0xce,0xbb,0xc4,0x78,0x29,0x8e,0xcd,0xed,0x1e});
}

bool stock_taa_center_depth(StockTaaColorModule& current) noexcept {
    constexpr size_t at=0x6930/4;
    constexpr uint32_t store[]={ (7u<<16)|SpvOpCompositeConstruct,129,1989,1978,177,177,177 };
    if(!current_color_taa(current) || !std::ranges::equal(store,std::span(current).subspan(at,7))) return false;
    // %1978 mixes clamped previous depth with %2430 (center depth).
    // Keep the current viewport predicate, store coordinates and format.
    current[at+3]=2430;
    if(current_depth_taa(current)) return true;
    current[at+3]=store[3];
    return false;
}

std::unique_ptr<StockTaaColorModule> stock_taa_current_color(std::span<const uint32_t> original) noexcept {
    // The two Nov 18/20 captures use the identical 1:1, single-view program (495).
    if(!native_taa(original)) return {};
    constexpr size_t split=0x571c/4, merge=0x8a68/4, pack=0x8b64/4;
    constexpr uint32_t old_continue=2653, new_merge=6229;
    constexpr std::array edges{0x553cu/4,0x5550u/4,0x56a4u/4,0x56acu/4};
    constexpr uint32_t phi[]={ (7u<<16)|SpvOpPhi,30,6122,2232,2191,2126,2110 };
    if(original[3]!=new_merge || original[0x53f4/4]!=((4u<<16)|SpvOpLoopMerge) ||
       original[0x53fc/4]!=old_continue || original[split]!=((5u<<16)|SpvOpIAdd) ||
       !std::ranges::all_of(edges,[&](auto i){return original[i]==old_continue;}) ||
       !std::ranges::equal(phi,original.subspan(merge,7)) ||
       original[pack]!=((9u<<16)|SpvOpVectorShuffle) || original[pack+4]!=5266) return {};
    auto out=std::unique_ptr<StockTaaColorModule>(new(std::nothrow) StockTaaColorModule);
    if(!out) return {};
    // The archived selection merge doubles as its enclosing loop's continue
    // target. Give the merge its own label; keep the back edge and Phi inputs.
    constexpr uint32_t jump[]={ (2u<<16)|SpvOpBranch,old_continue,(2u<<16)|SpvOpLabel,old_continue };
    auto dest=std::copy_n(original.begin(),split,out->begin());
    (*out)[3]=new_merge+1;
    for(const auto i:edges) (*out)[i]=new_merge;
    dest=std::ranges::copy(jump,dest).out;
    dest=std::copy(original.begin()+split,original.begin()+merge,dest);
    // Both branches already fetch the unfiltered center of CurrColorTex (B1).
    // Use those linear HDR samples instead of the history mix / 3x3 fallback.
    // Omit the inverse tone map: it expects compressed, not linear, color.
    constexpr uint32_t color[]={ (7u<<16)|SpvOpPhi,30,5266,2139,2191,5208,2110 };
    static_assert(kStockTaaBytes/4+std::size(jump)+std::size(color)-(pack-merge)==std::tuple_size_v<StockTaaColorModule>);
    dest=std::ranges::copy(color,dest).out;
    std::copy(original.begin()+pack,original.end(),dest);
    if(!current_color_taa(*out)) return {};
    return out;
}

static bool current_area_taa(std::span<const uint32_t> words) {
    return words.size_bytes()==sizeof(StockTaaAreaModule) && program_hash(words,{
        0x72,0xef,0xc5,0x81,0x90,0xee,0x11,0x25,0xc6,0x0b,0xef,0xc3,0xb2,0x06,0x72,0xa6,
        0x94,0xe7,0xd0,0x09,0xde,0x5a,0x57,0xa5,0xe3,0xdb,0x53,0xf2,0x87,0xde,0x8a,0x4e});
}

std::unique_ptr<StockTaaAreaModule> stock_taa_area_color(std::span<const uint32_t> original) noexcept {
    // Capture 497, not the 1:1 or upsampling program. Keep the engine's exact
    // pixel coverage (up to 3x3 texels) rather than picking one source texel.
    if(original.size_bytes()!=kStockTaaDownsampleBytes || !program_hash(original,{
        0xb8,0x31,0xd3,0x45,0x14,0x57,0xf6,0xa3,0xf8,0xb6,0x02,0x9d,0x10,0x53,0x7f,0x15,
        0x76,0x38,0x78,0x70,0x71,0x90,0x54,0xcd,0x31,0x86,0x26,0x1d,0xa9,0xb8,0x0a,0x68})) return {};
    constexpr size_t select=0x70c0/4, area=0x70dc/4, mix=0x76f0/4, pack=0x976c/4;
    constexpr uint32_t average[]={ (5u<<16)|SpvOpFDiv,30,4715,6582,4714 };
    if(original[3]!=6815 || original[select]!=((3u<<16)|SpvOpSelectionMerge) ||
       original[area+1]!=2324 || original[pack]!=((9u<<16)|SpvOpVectorShuffle) ||
       original[pack+4]!=5789 || !std::ranges::equal(average,original.subspan(mix-5,5))) return {};
    auto out=std::unique_ptr<StockTaaAreaModule>(new(std::nothrow) StockTaaAreaModule);
    if(!out) return {};
    auto dest=out->begin();
    size_t cursor=0;
    const auto copy_to=[&](size_t end) {
        dest=std::ranges::copy(original.subspan(cursor,end-cursor),dest).out;
        cursor=end;
    };
    // The archived compiler reuses three inner merge blocks as outer loop
    // continue targets. Split each before its increment, preserving Phi edges.
    const auto split=[&](size_t end,uint32_t id,uint32_t fresh,std::initializer_list<size_t> edges) {
        auto first=dest;
        const auto start=cursor;
        copy_to(end);
        for(const auto i:edges) {
            if(i<start || i>=end || original[i]!=id) return false;
            first[i-start]=fresh;
        }
        const uint32_t jump[]={ (2u<<16)|SpvOpBranch,id,(2u<<16)|SpvOpLabel,id };
        dest=std::ranges::copy(jump,dest).out;
        return true;
    };
    if(!split(0x5874/4,2848,6815,{0x5694/4,0x56a8/4,0x57fc/4,0x5804/4})) return {};
    (*out)[3]=6818;
    copy_to(select);
    *dest++=(2u<<16)|SpvOpBranch;
    *dest++=2324;
    cursor=area;
    if(!split(0x7350/4,4727,6816,{0x71e4/4,0x71fc/4,0x734c/4}) ||
       !split(0x7618/4,4668,6817,{0x7474/4,0x748c/4,0x7614/4})) return {};
    copy_to(mix);
    // %4715 is the current linear HDR average. Skip the history blend, soft
    // fallback and inverse tone map. Leave all four storage writes intact.
    static_assert(kStockTaaDownsampleBytes/4+3*4+2-(area-select)-(pack-mix)==std::tuple_size_v<StockTaaAreaModule>);
    auto hdr=dest;
    cursor=pack;
    copy_to(original.size());
    hdr[4]=4715;
    if(!current_area_taa(*out)) return {};
    return out;
}

static bool stock_dof_finish(std::span<const uint32_t> words) {
    return words.size_bytes()==8004 && program_hash(words, {
        0x61,0xf1,0x10,0xa7,0xb0,0x27,0xe5,0x45,0xf1,0xc6,0x0c,0x1d,0x37,0x55,0x5f,0x05,
        0x9a,0x4b,0xab,0xc7,0x98,0x0e,0x8c,0x65,0xd0,0x06,0x17,0x0c,0x1e,0xb3,0x82,0xa2});
}

bool stock_sharp_focus(std::span<const uint32_t> original,std::span<uint32_t> sharp) {
    if(sharp.size()!=original.size() || original.data()==sharp.data()) return false;
    const bool variant=original.size_bytes()==8056;
    if(variant) {
        if(!program_hash(original,{
            0xb4,0x50,0xb0,0xde,0x35,0x70,0x40,0xf7,0x95,0xd0,0x15,0x17,0x6d,0x44,0xa4,0x57,
            0xf3,0x10,0xd9,0xf5,0xb7,0x03,0x01,0x94,0x5c,0x04,0x31,0xbe,0xe3,0x3a,0x96,0x4e})) return false;
    } else if(!stock_dof_finish(original)) return false;
    // Walking module 49 / cutscene 461: %352 is the full-resolution scene
    // times the original exposure. %803 includes near and far blur. Change
    // only the three RGB extracts feeding the final RGBA16F imageStore.
    // Cutscene variant 462 has the same operation with IDs 367 and 823.
    const size_t first=(variant ? 0x1f08 : 0x1ed4)/sizeof(uint32_t);
    for(unsigned i=0;i<3;++i) {
        const auto* op=original.data()+first+5*i;
        if(op[0]!=((5u<<16)|SpvOpCompositeExtract) || op[1]!=(variant ? 8u : 6u) ||
            op[2]!=(variant ? 449u : 434u)+i || op[3]!=(variant ? 823u : 803u) || op[4]!=i) return false;
    }
    std::copy(original.begin(),original.end(),sharp.begin());
    for(unsigned i=0;i<3;++i) sharp[first+5*i+3]=variant ? 367 : 352;
    return true;
}

bool matches_quantic_zone_validity_program(std::span<const uint32_t> original,
    std::span<const uint32_t> replacement,int color_slot) {
    if(color_slot!=-1 && color_slot!=1 && color_slot!=4 && color_slot!=5) return false;
    const auto end=std::end(kQuanticZoneValidityPins);
    auto first=std::lower_bound(std::begin(kQuanticZoneValidityPins),end,original.size_bytes(),
        [](const auto& pin,size_t bytes){return pin.original_bytes<bytes;});
    const auto encode=[](std::span<const uint32_t> words,std::array<char,64>& hex) {
        std::array<unsigned char,32> bytes;
        if(!program_digest(words,bytes)) return false;
        constexpr char digits[]="0123456789abcdef";
        for(size_t i{};i<bytes.size();++i) {
            hex[2*i]=digits[bytes[i]>>4];hex[2*i+1]=digits[bytes[i]&15];
        }
        return true;
    };
    if(first==end || first->original_bytes!=original.size_bytes()) return false;
    std::array<char,64> hash;
    if(!encode(original,hash)) return false;
    for(;first!=end && first->original_bytes==original.size_bytes();++first) {
        if(first->slot!=color_slot || first->replacement_bytes!=replacement.size_bytes() ||
            first->original!=std::string_view(hash.data(),hash.size())) continue;
        std::array<char,64> patched;
        return encode(replacement,patched) && first->replacement==std::string_view(patched.data(),patched.size());
    }
    return false;
}

std::optional<QuanticZoneVariant> quantic_zone_variant(size_t bytes,
    const std::array<unsigned char,32>& fingerprint,int color_slot) noexcept {
    const auto end=std::end(kQuanticZoneValidityPins);
    auto pin=std::lower_bound(std::begin(kQuanticZoneValidityPins),end,bytes,
        [](const auto& value,size_t size){return value.original_bytes<size;});
    std::array<char,64> hex;
    constexpr std::string_view digits="0123456789abcdef";
    for(size_t i{};i<fingerprint.size();++i) {
        hex[2*i]=digits[fingerprint[i]>>4];hex[2*i+1]=digits[fingerprint[i]&15];
    }
    for(;pin!=end && pin->original_bytes==bytes;++pin)
        if(pin->slot==color_slot && pin->original==std::string_view(hex.data(),hex.size()))
            return QuanticZoneVariant{pin->original,pin->replacement,pin->replacement_bytes};
    return {};
}

bool matches_quantic_ao_noise(std::span<const std::byte> texels) {
    constexpr std::array<unsigned char,32> prepare{
        0xe2,0x97,0x3e,0x5b,0x45,0x85,0x4c,0xc5,0xad,0xa4,0xb1,0x49,0x12,0xc6,0x0a,0x81,
        0x15,0xb5,0x5e,0xc4,0xf6,0xc9,0x25,0x16,0x01,0x19,0x32,0x41,0x62,0x31,0x9f,0x3c};
    constexpr std::array<unsigned char,32> filter{
        0x53,0x69,0xc5,0xdf,0xa6,0xf1,0x08,0xeb,0x71,0x9c,0xad,0xe8,0x15,0xae,0x14,0x5a,
        0xde,0xde,0x13,0x08,0x83,0x23,0x56,0xf8,0x19,0x9e,0x1b,0x8e,0x7d,0x72,0x77,0xa0};
    if(texels.size()!=256 && texels.size()!=1024) return false;
    std::array<unsigned char,32> digest;
    return byte_digest(texels,digest) && digest==(texels.size()==256 ? prepare : filter);
}

QuanticShaderContract reflect_quantic_camera_contract(std::span<const uint32_t> spirv) {
    QuanticShaderContract result;
    if (spirv.size() < 5 || spirv.size() > 2 * 1024 * 1024 || spirv[0] != SpvMagicNumber ||
        spirv[3] == 0 || spirv[3] > 1024 * 1024 || spirv[4] != 0) return result;
    for (std::size_t cursor = 5; cursor < spirv.size();) {
        const auto count = spirv[cursor] >> SpvWordCountShift;
        if (count == 0 || count > spirv.size() - cursor) return result;
        cursor += count;
    }
    SpvReflectShaderModule module{};
    if (spvReflectCreateShaderModule(spirv.size_bytes(), spirv.data(), &module) != SPV_REFLECT_RESULT_SUCCESS) return result;
    struct Destroy { SpvReflectShaderModule* module; ~Destroy() { spvReflectDestroyShaderModule(module); } } destroy{&module};
    if (module.entry_point_count != 1) return result;
    result.parsed = true;
    const StorageAccess access{spirv};
    result.access_complete=access.logical && module.descriptor_binding_count<=4096;
    result.stage=static_cast<uint32_t>(module.shader_stage);
    if(module.entry_point_name) result.entry=module.entry_point_name;
    const MatrixLayout layout{spirv};
    for (uint32_t i{}; i < module.descriptor_binding_count; ++i) {
        const auto& b = module.descriptor_bindings[i];
        const bool storage=b.descriptor_type==SPV_REFLECT_DESCRIPTOR_TYPE_STORAGE_BUFFER ||
            b.descriptor_type==SPV_REFLECT_DESCRIPTOR_TYPE_STORAGE_IMAGE ||
            b.descriptor_type==SPV_REFLECT_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER;
        const bool runtime=b.count==0 && b.array.dims_count==1 && b.array.dims[0]==SPV_REFLECT_ARRAY_DIM_RUNTIME;
        if(b.set>=32 || (!b.count && !runtime) || b.count>65536 || b.descriptor_type>SPV_REFLECT_DESCRIPTOR_TYPE_INPUT_ATTACHMENT)
            result.access_complete=false;
        result.resources.push_back({b.set,b.binding,static_cast<uint32_t>(b.descriptor_type),b.count,
            !storage || access.readonly_variable(b.spirv_id),runtime});
        if (b.count != 1 || b.array.dims_count != 0 || b.set >= 8) continue;
        const auto add = [&](QuanticCameraBufferRole role, uint32_t stride) {
            result.bindings.push_back({role, b.set, b.binding, stride, static_cast<uint32_t>(module.shader_stage)});
        };
        if (b.descriptor_type == SPV_REFLECT_DESCRIPTOR_TYPE_UNIFORM_BUFFER && pass_camera(b.block, layout)) {
            add(QuanticCameraBufferRole::PassCamera, 1728);
        } else if (b.descriptor_type == SPV_REFLECT_DESCRIPTOR_TYPE_STORAGE_BUFFER) {
            if (viewport(b.block, layout)) add(QuanticCameraBufferRole::ViewportInput, 400);
            if (generated(b.block, layout)) add(QuanticCameraBufferRole::GeneratedMatrices, 256);
        }
    }
    result.external_writes_excluded=result.access_complete && !access.untracked_writes &&
        std::all_of(result.resources.begin(),result.resources.end(),[](const auto& r){return r.read_only;});
    if (result.access_complete && result.stage==SPV_REFLECT_SHADER_STAGE_COMPUTE_BIT)
        result.generated_replay_program=generated_replay_program(spirv);
    if (result.access_complete && result.stage==SPV_REFLECT_SHADER_STAGE_VERTEX_BIT) {
        result.scene_zone_vertex=program_role(spirv,std::span<const QuanticZoneWriterPin>(kQuanticZoneVertexPins),
            [](const auto& pin){return pin.slots;})!=0;
        result.indexed_matrix_reader=matches_matrix_reader(spirv,kQuanticIndexedMatrixPins);
        const auto tables=depth_geometry_tables(spirv);
        result.depth_alpha_vertex=tables!=0;
        result.indexed_tangent_table=tables==2 || (spirv.size_bytes()==16000 && program_hash(spirv,{
            0x58,0x7a,0xf5,0x7b,0xc0,0xbd,0x37,0x19,0x6a,0x86,0xfe,0x44,0xc6,0x89,0xae,0x7c,
            0x34,0xc3,0x10,0x55,0x86,0xa6,0xa5,0x58,0xba,0xbb,0x23,0x65,0xf0,0x91,0x3a,0x46}));
        // All pinned variants select B39 using the subgroup-first B52 row.
        result.indexed_position_table=tables!=0 || result.indexed_tangent_table || (spirv.size_bytes()==12204 && program_hash(spirv,{
            0x5e,0xae,0x39,0xf4,0x1e,0xef,0x58,0xf7,0x76,0x39,0x0b,0x01,0x6b,0xc8,0x57,0x7b,
            0x38,0x48,0x52,0xa7,0xf1,0x05,0x9c,0x39,0x59,0x7e,0xa3,0xf3,0x45,0xeb,0xba,0x05})) ||
            (spirv.size_bytes()==13300 && program_hash(spirv,{
                0xef,0xab,0xd3,0x32,0x46,0x20,0xa0,0xe1,0xbb,0xf9,0xb5,0x39,0x7b,0xb8,0x99,0x39,
                0x48,0x2c,0x0f,0xff,0x29,0x9a,0xa8,0x38,0xbe,0xdf,0x3a,0x81,0x82,0xe6,0x31,0x9a}));
        result.direct_pass_matrix_reader=matches_matrix_reader(spirv,kQuanticDirectMatrixPins) &&
            std::any_of(result.bindings.begin(),result.bindings.end(),[](const auto& b) {
                return b.role==QuanticCameraBufferRole::PassCamera && b.set==2 && b.binding==53;
            });
    }
    if (result.access_complete) result.display_shader=display_shader(spirv);
    if (result.access_complete && result.stage==SPV_REFLECT_SHADER_STAGE_VERTEX_BIT &&
        spirv.size_bytes()==2032 && program_hash(spirv,{
            0xa3,0x9a,0x61,0x47,0x03,0xdb,0xb5,0x9d,0x42,0x2d,0xb6,0xb9,0x17,0x73,0xd4,0xfd,
            0x04,0x46,0xa1,0x89,0xdc,0x43,0x3b,0xae,0x29,0x18,0x5e,0xed,0xe6,0x37,0x05,0x93}))
        result.motion_shader=QuanticMotionShader::ScreenTriangle;
    if (result.access_complete && result.stage==SPV_REFLECT_SHADER_STAGE_FRAGMENT_BIT) {
        result.depth_alpha_fragment=depth_alpha_selector(spirv);
        const auto zone=program_role(spirv,std::span<const QuanticZoneWriterPin>(kQuanticZoneFragmentPins),
            [](const auto& pin){return pin.slots|(pin.object_bytes<<8);});
        result.scene_zone_writer_slots=zone&0xff;
        result.scene_zone_object_bytes=zone>>8;
        result.occlusion_color_outputs=occlusion_color_outputs(spirv);
        result.scene_zone_reflection=spirv.size_bytes()==15416 && program_hash(spirv,{
            0x90,0x00,0x9b,0x20,0x37,0xc8,0xb7,0xbd,0xe2,0xb5,0x23,0xcf,0xdd,0x0d,0xfa,0x4a,
            0x83,0x54,0x8c,0x27,0xaa,0x72,0x5d,0xed,0xe1,0xe4,0x08,0x08,0xc0,0x4e,0x9a,0x47});
        if (spirv.size_bytes()==10428 && program_hash(spirv,{
            0x12,0x46,0x1f,0xc7,0x33,0x0b,0xfa,0xc7,0xf2,0xb8,0xfb,0x2b,0xd7,0x30,0x3d,0x59,
            0x0a,0x87,0xe4,0x94,0x9b,0xd6,0x1d,0x40,0xfc,0x83,0x3a,0xde,0xa0,0xc6,0x8c,0xaf}))
            result.motion_shader=QuanticMotionShader::VelocityReprojection;
        if (spirv.size_bytes()==908 && program_hash(spirv,{
            0xeb,0x91,0x3b,0xc1,0x0b,0xff,0xa5,0x8f,0x01,0xd7,0xfd,0x81,0x6a,0xb8,0x70,0xf2,
            0x81,0x9f,0x1b,0xa8,0x21,0xa9,0xd3,0x20,0xb1,0x58,0xec,0x24,0x37,0x3b,0xd7,0xb0}))
            result.motion_shader=QuanticMotionShader::RawDepthCopy;
    }
    if(result.access_complete && result.stage==SPV_REFLECT_SHADER_STAGE_VERTEX_BIT && spirv.size_bytes()==2544 && program_hash(spirv,{
        0x3d,0x27,0x08,0x0d,0x93,0xea,0xc6,0x4f,0x1c,0x2f,0x01,0xdf,0xac,0x1f,0x7c,0x04,
        0x65,0xc7,0x23,0x82,0xef,0xb4,0xa7,0x2b,0xd8,0xc1,0xbd,0xd5,0x13,0x3f,0x16,0xe4}))
        result.motion_shader=QuanticMotionShader::AoReduceVertex;
    if(result.access_complete && result.stage==SPV_REFLECT_SHADER_STAGE_FRAGMENT_BIT && spirv.size_bytes()==2248 && program_hash(spirv,{
        0x60,0x49,0xea,0xa0,0x27,0x9c,0x33,0x45,0xbe,0x2f,0x80,0x51,0x17,0x1d,0xf1,0x47,
        0x70,0xe1,0xd9,0x5f,0x6b,0xb0,0x54,0x19,0xcc,0x36,0x6f,0x99,0xa2,0xcb,0xba,0x52}))
        result.motion_shader=QuanticMotionShader::AoReduceFragment;
    if(result.access_complete && result.stage==SPV_REFLECT_SHADER_STAGE_FRAGMENT_BIT && spirv.size_bytes()==2328 && program_hash(spirv,{
        0xfd,0xd4,0x4f,0x38,0x4e,0x6e,0xf8,0x83,0xfb,0x3e,0x00,0xec,0x58,0x63,0x3e,0xaf,
        0x31,0x87,0x08,0xc2,0x07,0x16,0x41,0xcb,0x2a,0x15,0xb9,0x7e,0xb2,0xdb,0x77,0x5e}))
        result.motion_shader=QuanticMotionShader::SsrDepthFragment;
    if(result.access_complete && result.stage==SPV_REFLECT_SHADER_STAGE_VERTEX_BIT && spirv.size_bytes()==1560 && program_hash(spirv,{
        0xd0,0x7c,0xb8,0x36,0x1a,0xca,0x25,0xc2,0x4f,0x91,0xa2,0xec,0x83,0xdd,0x7c,0xec,
        0xed,0xbb,0x79,0x4a,0x03,0x7f,0x8c,0x41,0x68,0x78,0x14,0x00,0x44,0x0e,0x6d,0xb7}))
        result.neutral_shader=QuanticNeutralShader::TriangleVertex;
    if(result.access_complete && result.stage==SPV_REFLECT_SHADER_STAGE_FRAGMENT_BIT && spirv.size_bytes()==1028 && program_hash(spirv,{
        0x3c,0xec,0x27,0x36,0x70,0x05,0xf4,0xa9,0xed,0xc6,0xe4,0x36,0x2d,0x56,0xa9,0x1f,
        0x11,0xd9,0xb4,0x63,0x5f,0x93,0x36,0xcc,0x4d,0xd2,0xca,0xb7,0xe6,0x2a,0x61,0xaf}))
        result.neutral_shader=QuanticNeutralShader::UniformColorFragment;
    if (result.access_complete && result.stage==SPV_REFLECT_SHADER_STAGE_COMPUTE_BIT) {
        if(spirv.size_bytes()==65132 && program_hash(spirv,{
            0x77,0xd7,0x89,0x0b,0xf2,0x40,0xac,0xf4,0x1a,0x88,0xf2,0xe0,0x38,0x8d,0x81,0x57,
            0x05,0x31,0xdc,0x0e,0xcb,0x3d,0x0e,0xc8,0xa8,0xce,0x5e,0x51,0x9d,0x08,0xaf,0x0d})) result.reflection_cluster_pass=1;
        if(spirv.size_bytes()==33564 && program_hash(spirv,{
            0x2c,0x46,0xeb,0xfa,0x88,0x54,0xf3,0x78,0xc2,0x50,0xda,0x88,0xe5,0x11,0x6c,0xbd,
            0x66,0x92,0xbd,0x55,0x69,0x55,0x6a,0x1b,0xc5,0x2b,0x6c,0x85,0x00,0x4d,0x58,0x5d})) result.reflection_cluster_pass=2;
        if(spirv.size_bytes()==32716 && program_hash(spirv,{
            0x26,0x84,0xc6,0xa7,0x5d,0x1e,0xd2,0x24,0xdf,0xff,0xc6,0xa2,0x69,0x50,0x77,0x4b,
            0x63,0xf2,0xd8,0x5f,0x3c,0x8d,0x0c,0xbd,0x74,0x48,0x13,0xc4,0x4c,0xf9,0xc3,0x7f})) result.reflection_cluster_pass=3;
        if(spirv.size_bytes()==32876 && program_hash(spirv,{
            0x15,0x07,0xdd,0x4e,0x0d,0x08,0x66,0xa3,0x61,0x0b,0x5e,0x88,0x0d,0xa2,0x9f,0x12,
            0x16,0x36,0xdb,0x50,0xcd,0x5a,0x94,0x6a,0xa2,0xea,0xe8,0x99,0xa8,0x7c,0xd6,0x73})) result.reflection_cluster_pass=4;
        if(spirv.size_bytes()==26260 && program_hash(spirv,{
            0x61,0x78,0x2a,0x4c,0x2d,0x0d,0xe3,0xf1,0xe9,0x84,0xfc,0x74,0xfd,0x74,0xf2,0xcd,
            0xf8,0x03,0x42,0xd5,0xb4,0x11,0x4a,0xe8,0x2e,0x09,0xa6,0x38,0x01,0x18,0x9f,0xf2})) result.reflection_cluster_pass=5;
        if(spirv.size_bytes()==25348 && program_hash(spirv,{
            0xe1,0x0a,0x42,0x85,0x40,0x6a,0x75,0x9c,0xc8,0x3c,0x38,0xa4,0x80,0xbe,0xae,0x22,
            0xa7,0x22,0x53,0x4e,0x1a,0x39,0x7a,0xba,0x35,0x86,0x8d,0x07,0x0c,0xbc,0xc4,0x8a})) result.reflection_cluster_pass=6;
        if(spirv.size_bytes()==840 && program_hash(spirv,{
            0x2c,0x6a,0x28,0x84,0x8c,0x3e,0xa9,0x94,0x65,0x96,0xec,0xde,0x8a,0x94,0xf0,0x8e,
            0x5d,0xda,0x0b,0x09,0xf7,0x32,0xf5,0x8f,0x10,0x45,0xa5,0x3e,0xfc,0xa5,0xc3,0xdb})) result.reflection_cluster_pass=7;
        // Walking capture's OutOcclusion producer. Identify the original
        // shader only; this does not establish full-pixel or per-eye coverage.
        result.occlusion_writer=spirv.size_bytes()==5056 && program_hash(spirv, {
            0xb2,0xf4,0x18,0x37,0x16,0x22,0xf1,0x33,0xcf,0x31,0xb3,0x24,0x8c,0x38,0x26,0x92,
            0x53,0xfd,0x23,0x14,0x7a,0xba,0x33,0xdf,0x9a,0x6b,0xd3,0x67,0x24,0x9f,0xf3,0x24});
        result.occlusion_preparation=spirv.size_bytes()==26256 && program_hash(spirv, {
            0x81,0x2c,0xa4,0x04,0xdb,0x9b,0xb6,0x7c,0x49,0x55,0x87,0x2b,0xd4,0xa6,0x66,0xba,
            0x28,0xc3,0x94,0x49,0x01,0x9f,0xcb,0x20,0xc5,0x72,0x78,0xfc,0xaa,0xd7,0xe3,0x11});
        result.occlusion_downsample=spirv.size_bytes()==4276 && program_hash(spirv, {
            0xd0,0x1e,0x96,0xe6,0xab,0xeb,0xb8,0xa2,0x23,0xee,0x6d,0x8d,0x7f,0xbc,0xfe,0xb9,
            0xe2,0x34,0x4f,0x04,0xe2,0xeb,0x85,0x69,0x49,0x8b,0x27,0x0a,0xc7,0x2a,0xa3,0xd2});
        result.occlusion_offaxis=spirv.size_bytes()==kRetailOffaxisHbaoBytes && program_hash(spirv, {
            0xaa,0xdb,0x9f,0x29,0x18,0x66,0xc2,0x0f,0xb1,0x9a,0x42,0xd9,0x5a,0x09,0xeb,0x79,
            0x8d,0x66,0xe3,0x9e,0xee,0xbf,0xf9,0x4c,0x18,0x88,0x29,0x95,0x4e,0x81,0x5a,0xef});
        result.occlusion_tile_reduce=spirv.size_bytes()==3612 && program_hash(spirv, {
            0xc7,0x9b,0x26,0xbd,0x35,0x82,0x05,0xdb,0x24,0xa4,0xbd,0xdb,0xaa,0xf0,0xdf,0x94,
            0x06,0xdb,0x44,0x9a,0x66,0x79,0x6b,0xa3,0x71,0xf8,0xa4,0xd0,0x22,0x1e,0x02,0xd4});
        if(result.occlusion_tile_reduce) result.scene_color_shader=QuanticSceneColorShader::SsrTileDilation;
        if(spirv.size_bytes()==18860 && program_hash(spirv,{
            0x9e,0xee,0x95,0x36,0xd2,0x93,0x7c,0x50,0x54,0xcd,0xfc,0x4d,0x90,0x83,0xf7,0x23,
            0xc5,0xc9,0x40,0x8a,0xf3,0x1b,0xce,0x2e,0x6a,0xd1,0x3f,0x28,0x85,0xc3,0x10,0xbb}))
            result.scene_color_shader=QuanticSceneColorShader::SsrFilter;
        if (spirv.size_bytes()==3488 && program_hash(spirv, {
            0x53,0x14,0x1b,0x68,0x7f,0x13,0x8a,0xc6,0xae,0x7f,0xdf,0x7a,0x90,0x13,0x5c,0x27,
            0xdd,0xfd,0x4e,0x5a,0xe8,0x4c,0x2b,0x96,0x1e,0xf6,0x2d,0xe2,0xe8,0xe0,0xec,0x2f}))
            result.scene_color_shader=QuanticSceneColorShader::BloomComposite;
        if (spirv.size_bytes()==18848 && program_hash(spirv, {
            0xec,0x06,0xf5,0x7c,0x96,0xcf,0x83,0x58,0xc8,0x12,0x63,0x56,0xbf,0xe5,0x85,0x49,
            0xf4,0x5d,0x28,0xfd,0xa3,0xa0,0xd1,0x66,0xe6,0x35,0xf9,0xa3,0xa0,0x59,0x7e,0x88}))
            result.scene_color_shader=QuanticSceneColorShader::ViewportGrade;
        if (spirv.size_bytes()==9112 && program_hash(spirv, {
            0x07,0x47,0x59,0xd3,0xe9,0x00,0x65,0x74,0xbd,0x4c,0xf3,0x1d,0xfd,0x97,0x3a,0x8c,
            0xce,0x52,0x91,0x16,0xa9,0xe7,0xf6,0x45,0xfc,0xd1,0xd9,0xfe,0x2d,0x02,0xad,0x0a}))
            result.scene_color_shader=QuanticSceneColorShader::MotionBlurFinish;
        if (stock_dof_finish(spirv))
            result.scene_color_shader=QuanticSceneColorShader::DepthOfFieldFinish;
        if (spirv.size_bytes()==12592 && program_hash(spirv, {
            0x72,0xc0,0xbb,0x9e,0xc6,0xbc,0x8e,0x48,0xe0,0x96,0x17,0x0c,0x40,0x3d,0xbc,0x04,
            0x72,0x7b,0xe0,0x53,0xd8,0xf2,0x20,0x56,0xe4,0x96,0x5b,0x22,0x4a,0xe2,0x5f,0x2a}))
            result.scene_color_shader=QuanticSceneColorShader::SsrComposite;
        if (spirv.size_bytes()==16408 && program_hash(spirv, {
            0x89,0xb0,0xcc,0x8a,0xe4,0xc0,0x78,0x49,0x8f,0x61,0x17,0xc1,0x82,0xe6,0x7a,0xf3,
            0x80,0x1f,0xcf,0x12,0xe2,0x3b,0x20,0xda,0x51,0xde,0x8d,0xb7,0x0a,0xd0,0x10,0xa0}))
            result.temporal_shader=QuanticTemporalShader::NativeSsrResolve;
        if (spirv.size_bytes()==63088 && program_hash(spirv, {
            0x20,0x22,0x1d,0xfe,0x0e,0x88,0xb6,0x41,0x1b,0x07,0x76,0xe6,0x8d,0x75,0x43,0x73,
            0x65,0xfc,0x33,0x5c,0x3b,0xaa,0x7e,0xb0,0xe5,0xc9,0x71,0x35,0x03,0x22,0xc0,0xa5}))
            result.temporal_shader=QuanticTemporalShader::NativeSsrRays;
        if (spirv.size_bytes()==12984 && program_hash(spirv, {
            0xf0,0x19,0x29,0xd2,0x6d,0x30,0xda,0x29,0x3e,0xf5,0xcc,0x76,0xdc,0x2a,0x85,0xb6,
            0x1b,0x50,0xe0,0x01,0x29,0xe6,0x35,0xd1,0x57,0x5e,0x40,0x63,0xd9,0xbe,0x5e,0x34}))
            result.temporal_shader=QuanticTemporalShader::NativeSsrMip0;
        if (spirv.size_bytes()==6684 && program_hash(spirv, {
            0x8c,0xc8,0xf4,0x1e,0x0f,0xcb,0x11,0x97,0x2c,0x49,0x41,0xe5,0xd5,0x4a,0x44,0x05,
            0x2f,0xd7,0x7a,0xc9,0x20,0x1d,0x37,0x9d,0x09,0x22,0x1a,0x23,0xa7,0xd9,0x00,0x00}))
            result.temporal_shader=QuanticTemporalShader::NativeSsrDownsample;
    }
    if (result.access_complete && result.stage==SPV_REFLECT_SHADER_STAGE_COMPUTE_BIT) {
        if(native_taa(spirv)) result.temporal_shader=QuanticTemporalShader::MonoTaa;
        else if(current_color_taa(spirv)) result.temporal_shader=QuanticTemporalShader::StockTaaCurrentColor;
        else if(current_depth_taa(spirv)) result.temporal_shader=QuanticTemporalShader::StockTaaCurrentColorDepth;
        else if(current_area_taa(spirv)) result.temporal_shader=QuanticTemporalShader::StockTaaAreaColor;
    }
    return result;
}

} // namespace detroitvr
