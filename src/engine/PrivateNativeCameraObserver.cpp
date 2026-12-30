#include "PrivateNativeCameraObserver.hpp"
#include "NativeCameraOwnership.hpp"
#include "StockDisplayRepeat.hpp"
#include "runtime/StockDisplayLaunch.hpp"
#include "NativeCameraPreparation.hpp"
#include "NativeCameraPreparationCall.hpp"
#include "NativeCameraCullingInput.hpp"
#include "NativeCameraCullingPlan.hpp"
#include "NativeLateEyeFrustum.hpp"
#include "NativeVisibilityLists.hpp"
#include "NativeEyePlacement.hpp"
#include "NativeCameraMathCode.hpp"
#include "NativeCameraFrameExit.hpp"
#include "NativeCameraCallbackLifetime.hpp"
#include "PrivateCameraResources.hpp"
#include "PrivateDepthFootprint.hpp"
#include "runtime/CameraRenderIdentity.hpp"
#include "common/Log.hpp"
#include "common/StockProfile.hpp"
#include "common/QuanticExecutableIdentity.hpp"
#include "common/QuanticGraphicsLayout.hpp"
#include "common/NativeOutput.hpp"

#include <Windows.h>
#include <bcrypt.h>
#include <safetyhook.hpp>
#include <intrin.h>

#include <atomic>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <type_traits>
#include <utility>

namespace detroitvr {
namespace {
using Bytes = std::array<std::byte, stereo::kQuanticCameraPacketSize>;
std::atomic<PrivateNativeObserverState> observer_state{PrivateNativeObserverState::Unarmed};
struct Region {
    uint32_t rva, size;
    const char* sha;
    stock_layout::Site site;
    consteval Region(uint32_t key,uint32_t bytes,const char* hash)
        :rva(key),size(bytes),sha(hash),site(key) {}
};
// Optional simulator instrumentation. These are outside the normal camera
// hooks and must match both the file identity and the loaded renderer.
constexpr Region display_loop_code[] {
    {0xbd2e40,0x18,"0be34a027490fd4a80dcdd4b8924179894ff2bd5eadd5efd438d5ea7daee9659"},
    {0xbd2f20,0x18,"a851bf7bbfe3439eda7394ab861c99a3e6d6e3324d48cc181d2ed95d6d524da1"},
    {0xbc4630,0x23,"bf983cddad8cd178886b91f4faa0c705750bd8f61a8208b37d6fa5007a493519"},
    {0xbc4660,0x18,"8b2e519467b8ec7b02ac730bce1388a5e6566d83b310618595fd9824f58c20e3"},
    {0x302390,0x16f,"f6005e076145c238db9867d7ae6976b0684243ed6d971fbc51a47303df42c04c"},
    {0xbd2fa0,0x5d,"056b22b8dd4f27351a28669f89b11ae52fb5d913680f72e4895a6e91cc9cea55"},
    {0xbd30a0,0x4d,"63c26b3da17590e159426bbec9394867e3215296b717f8b70a27135872e43a72"},
    {0x1722c0,0x16c,"866d5f1561ba27eecd37a1daff7e4b0a03a603181c2db4d6e40f15adc44388d4"},
    {0x191ce0,0xcd,"fa7889d58947123999121b8da070802ba09075c4b7022cdda59c11ffa5d62d1f"},
    {0x1524d0,0x101,"2f9ef947a45173c17eec40380894073ad251ee6698ab32812b2a5dd99a153299"},
    {0x2ca7b0,0x24c,"7bfb6a0ce01655c18268dd38c213ed154b57c3b15e00dc2f88b2a02a9ee4d8d2"},
    {0x19f750,0x234,"2daa1f4f8769d291112d61b6ad48000923db1fc4039eee6d62b3ed850cfcef98"},
    {0x2c7e80,0x228,"25a7eac278f4eb865635cdec7b5a5551a84737eac643cbfdd474482864a58d7d"},
    {0x191e10,0x103,"3ecadd2156b71745d76623898cc24455fdf56e72b10eeca8963520ba6da1374c"},
};
constexpr Region regions[] {
    {0x2c7440,508,"c330260e33cd39c205de46597216224b34375709ce421809c5db1f6d295fe38c"},
    {0x2cb8e0,1209,"7652517220618008c2d1443c0e197e0c511e35fd0abe028fd58006fb56446b39"},
    {0x2ceb50,174,"a9003d92588954e996fa33910133151b13972069930c0e1d8aca1140f4ad0592"},
    {0x155f10,1541,"2d012dd65f8d0c937c56fd9da96c132b593b001f00428b93fdcfea34f48ac785"},
    {0x2cdce0,1342,"1c1511020d38a5dda1e3857069e89080a0efaedcb7e19e8f27a8dede5ce6e505"},
    {0x2d0530,1798,"806322db5570010fd35f861a4fa56c0036024035edbe49f98dfa1382170621c7"},
    {0x2cf280,950,"3353710d23010cf40ff7ce5ef7b67b390fb16d4c5775a5ab1b8b18d7e1e3999d"},
    {0x2fa950,239,"810f4ef2d2ff7be34f988826958cfd98b8b28c0311208611ac8ad51cd4d635e0"},
    {0x2faa40,204,"6079e3bbaf59c02ac9e09eae145295646c89dc26ccb444f6f8b09e50b1b54f40"},
    {0x2fbed0,343,"caf045d3936e3f99a0fefed4ea0290aaa6140136815ce6213732586777963c06"},
    {0x301600,375,"6905dc180f27e1bf15ffe26a86ee7d59d2c3c785604d464318b0cc9076819927"},
    {0x303660,275,"9ba86c2161fcc78923d445a2e7190ab51ce9b203b5148675e9fc772c013c98e2"},
    {0x2fc5b0,34,"f95ae486be7b9ab697f9d56cd3beb8e87ac8cf53c5ebe45c00daa2822280e0ea"},
    {0x37aed0,1233,"4249aefe18a1ead81303e904912edcafe4d58d62758b5e7180aff6fa2715152b"},
    {0x644ff0,472,"c53a04bcd830af50c5464403579a0014fed6cff47b8174754bde1e5774a32dd0"},
    {0x6451d0,316,"440899e49e0a09f0d7bfa96ede23aa256262d1dbe3d66ca7e26f1a54205b1f37"},
    {0x2cf640,2095,"ed8dfdbf56c4223a1c82c0d96d2065dd8abb85d3738d6489b7eac7a2f9882952"},
    {0x2c9680,261,"d017601baceca0e6f5c295d4d21661f7d6ccfdbc02ca5417070be0d3e654f07f"},
    {0x304380,190,"aeb55cb6d3f3b08eac8491cc1f404bf107eb02ad4a02fade224fb66d7a663589"},
    {0x2ffe60,126,"6e84501b8546e358d39d1d1f4c705e07b3ab8318504faaed405b688d4ebe1b83"},
    {0x3427b0,1635,"4c807fae3b234c0f9f23099bfa6188672567bac34ebfecd449f789472f39cb90"},
    {0x3042d0,167,"bb45fb0b7495ac0ce96885f5cc53e1dca814f30fa7241c2b8aaaa856b414f3c7"},
    {0x169a70,1009,"9f3a53b6a1bbf15e9a54b314e2b02fe07f59914265bbf000983d1782115de4e1"},
    {0x16a070,330,"7df7d374d9c838ca5d679c2fdba5b8a3270db071d0de0a533fe5862733a41995"},
    {0x16abc0,4055,"6f80a77fc4a6809a839af165814040ffd9ae0ae9cd53c1d04e61c1a9774b3396"},
    {0x16a3c0,469,"ad15b12daef0ad03cf96fa890859c9a4275baceb096c3ee7859eb6403bf76407"},
    {0x16a7e0,981,"1340fc86adea115d7d7e964954952a7179152a06f13456c46301a2ede445ef53"},
    {0x2cedd0,1200,"7ee01711778d672ccb72c4485fdaf92b64520a0bd1e69bb38dff6c1605549625"},
    {0x2cbda0,1034,"f3d7010cf400486b4ed5fb7e898f359d3a90fc5ba4a2beb06df5dbb44b569d24"},
    {0x2d7460,173,"958fdf6d5530a36c75070521a83c193ea537106c39642ded3aceb1c4f40add89"},
};
// Separate from the inline boundaries: 33E880 has a nonstandard live-register
// ABI. Observe only the instruction AFTER its original virtual Map returns.
constexpr Region pinnedTemporalRegion{0x33e880,5560,"954e77f9dc2fb19bf052b526809421d9d30d5d7d58d9ce5387d7ef1d1e2fe766"};
constexpr uint64_t kTemporalMapReturn = 0x33f0de;
constexpr uint64_t kTemporalUnmapReturn = 0x33f8ba;
constexpr Region worker_drain_code[]{
    {0x14adc0, 129, "c11c5ab1a251f483d5574667c8a61f27b8bf4d8ec2123f2c20e7fd60ebd1d8f3"},
    {0x14ae50, 302, "41c43dbb0ce6e9d29dc7267c5642db2ebd2aa94b50cec016ffc191912651b4b5"},
    {0x14b0b0, 2084, "b6ae0188ef18b46a4c9dee1309823fe006b56692def78779e0e2ee92062e2788"},
};
constexpr Region late_eye_code[]{
    {0x276a40,1373,"6a0f6622a7887baebaa93884d90dfc4c0d37f85beb98edc11cd986693255afa2"},
    {0x276fa0,5031,"6e0de890d54f0e74e9aa5335641226e4ff4e5ef2b7177fda7b033e9f8630bf19"},
    {0x286090,851,"4409222a3243f6fe7ba0334381f5c8ab3df4dc2019f579d26c626872c7dfc4b3"},
    {0x5fcc70,206,"4e412dd0776936c2ab3272b6ce8040189b3a767438dbff0d23051b59b0ffd0e6"},
};
constexpr std::array<stock_layout::Site,3> late_eye_sites{0x2861d1,0x276f79,0x27737b};
constexpr Region stock_late_eye_code[]{
    {NativeLateEyeFrustum::derived_stock_prepare_rva,15447,"7f6b26e77b8a561a01515909418b97a1efbc40b49e258c64889fb4e98a07f9fd"},
    {NativeLateEyeFrustum::alternate_stock_prepare_rva,1110,"b25698c53371d12f323c0651d8713d37ec409a9f6269eee29ec94cd105df95dd"},
    {0x274750,3677,"4f06e639a816f42ef0ae7a1196743f4c386ff7bdb82f1caa4e4ea3492e277eaf"},
};
constexpr uint64_t kStockLateEyeCopy=0x2824f0;
// After the projection/clip stores, just before the native volume builder.
constexpr uint64_t kStockDerivedCamera=0x26a902;
constexpr Region eye_placement_code[]{
    {0x16bba0,1104,"f453ce259881459e73ba2656dbd1b28985c4e76d84870462bf25584edf89328c"},
    {0x16bff0,256,"50a75fe98a25ed14bc06eb8b0aa1bbd5bf89afbbde1f12cdb8f7989366fb404c"},
};
constexpr std::array<stock_layout::Site,2> eye_placement_sites{0x16bd53,0x16c030};
// Covered by the full 16ABC0 loaded-region pin. Only the desktop route
// installs this callback, before the native mono loop copies its view.
constexpr uint64_t kStockRenderViewReturn=0x16af56;
bool read(uint64_t address, void* output, size_t size) noexcept {
    if (!address || size > UINTPTR_MAX - address) return false;
    __try { std::memcpy(output, reinterpret_cast<void*>(address), size); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool write_eye_field(uint64_t address,const void* input,size_t size) noexcept {
    if(!address || !input || size>UINTPTR_MAX-address) return false;
    __try {std::memcpy(reinterpret_cast<void*>(address),input,size);return true;}
    __except(EXCEPTION_EXECUTE_HANDLER) {return false;}
}
class Hash {
public:
    Hash() {
        if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) >= 0)
            BCryptCreateHash(algorithm, &hash, nullptr, 0, nullptr, 0, 0);
    }
    ~Hash() { if (hash) BCryptDestroyHash(hash); if (algorithm) BCryptCloseAlgorithmProvider(algorithm, 0); }
    bool add(void* bytes, ULONG size) { return hash && BCryptHashData(hash, static_cast<PUCHAR>(bytes), size, 0) >= 0; }
    std::string finish() {
        std::array<unsigned char,32> digest{};
        if (!hash || BCryptFinishHash(hash, digest.data(), static_cast<ULONG>(digest.size()), 0) < 0) return {};
        constexpr char hex[] = "0123456789abcdef";
        std::string result(64, '0');
        for (size_t i{}; i < digest.size(); ++i) {
            result[i*2] = hex[digest[i] >> 4];
            result[i*2+1] = hex[digest[i]&15];
        }
        return result;
    }
    bool matches(const char* expected) { return finish() == expected; }
private:
    BCRYPT_ALG_HANDLE algorithm{};
    BCRYPT_HASH_HANDLE hash{};
};
bool verify(uint64_t base,bool wants_late_eye,bool wants_stock_eye=false,bool epic=false) {
    IMAGE_DOS_HEADER dos{}; IMAGE_NT_HEADERS64 nt{};
    if (!read(base,&dos,sizeof(dos)) || dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew < 0 || dos.e_lfanew > 0x100000 ||
        !read(base+dos.e_lfanew,&nt,sizeof(nt)) || nt.Signature != IMAGE_NT_SIGNATURE ||
        nt.FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64 || nt.OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC ||
        nt.OptionalHeader.SizeOfImage != (epic ? stock_layout::epic_image_size : 0x38c1000) ||
        nt.FileHeader.TimeDateStamp != (epic ? stock_layout::epic_timestamp : 1692212211)) return false;
    wchar_t path[32768]; const auto n = GetModuleFileNameW(nullptr,path,static_cast<DWORD>(std::size(path)));
    if (!n || n >= std::size(path)) return false;
    std::ifstream file(std::filesystem::path(path),std::ios::binary);
    Hash hash; std::array<char,65536> block{};
    uint64_t total{};
    while (file.read(block.data(),block.size()) || file.gcount()) {
        total += file.gcount();
        if (total > 128*1024*1024 || !hash.add(block.data(),static_cast<ULONG>(file.gcount()))) return false;
    }
    const auto digest=hash.finish();
    if (!file.eof() || !total) return false;
    if(epic) {
        if(!wants_late_eye || !wants_stock_eye ||
           !stock_layout::matches_epic(digest,total,nt.OptionalHeader.SizeOfImage,nt.FileHeader.TimeDateStamp)) return false;
        // The two releases use the same object layouts, but even adjacent
        // tables can move independently. Check all code and live slot targets
        // before publishing any Epic address or enabling a callback.
        return stock_layout::verify_epic_regions([&](const auto& p) {
            std::vector<std::byte> bytes(p.size);
            Hash h;
            if(read(base+p.rva,bytes.data(),bytes.size()) && h.add(bytes.data(),p.size) && h.matches(p.sha)) return true;
            log::write(log::Level::Warning,"Epic: renderer block mismatch at "+std::to_string(p.rva));
            return false;
        },[&](const auto& slot) {
            uint64_t target{};
            if(read(base+slot.location,&target,sizeof(target)) && target==base+slot.method) return true;
            log::write(log::Level::Warning,"Epic: renderer slot mismatch at "+std::to_string(slot.location));
            return false;
        });
    }
    if (!known_quantic_executable_hash(digest) || (wants_late_eye && digest!=kQuanticVerifiedSteamHash)) return false;
    for (auto region : regions) {
        std::vector<std::byte> bytes(region.size); Hash region_hash;
        if (!read(base+region.rva,bytes.data(),bytes.size()) || !region_hash.add(bytes.data(),region.size) ||
            !region_hash.matches(region.sha)) return false;
    }
    for (auto region : worker_drain_code) {
        std::vector<std::byte> bytes(region.size);Hash region_hash;
        if (!read(base+region.rva,bytes.data(),bytes.size()) || !region_hash.add(bytes.data(),region.size) ||
            !region_hash.matches(region.sha)) return false;
    }
    if(wants_late_eye) for(auto region:late_eye_code) {
        std::vector<std::byte> bytes(region.size);Hash region_hash;
        if(!read(base+region.rva,bytes.data(),bytes.size()) || !region_hash.add(bytes.data(),region.size) ||
            !region_hash.matches(region.sha)) return false;
    }
    if(wants_stock_eye) for(const auto& region:stock_late_eye_code) {
        std::vector<std::byte> bytes(region.size);Hash region_hash;
        if(!read(base+region.rva,bytes.data(),bytes.size()) || !region_hash.add(bytes.data(),region.size) ||
            !region_hash.matches(region.sha)) return false;
    }
    if(wants_late_eye) for(auto region:eye_placement_code) {
        std::vector<std::byte> bytes(region.size);Hash region_hash;
        if(!read(base+region.rva,bytes.data(),bytes.size()) || !region_hash.add(bytes.data(),region.size) ||
            !region_hash.matches(region.sha)) return false;
    }
    {
        std::array<std::byte,pinnedTemporalRegion.size> bytes; Hash region_hash;
        if (!read(base+pinnedTemporalRegion.rva,bytes.data(),bytes.size()) ||
            !region_hash.add(bytes.data(),static_cast<ULONG>(bytes.size())) ||
            !region_hash.matches(pinnedTemporalRegion.sha)) return false;
    }
    // Verify the complete math closure before installing ANY detours, not
    // just the builder prologue. This adds no loader/worker calls to the allowlist.
    for (const auto& region : native_camera_math_code) {
        std::vector<std::byte> bytes(region.size); Hash region_hash;
        if (!read(base+region.rva,bytes.data(),bytes.size()) || !region_hash.add(bytes.data(),region.size) ||
            !region_hash.matches(region.sha)) return false;
    }
    return true;
}
// Detroit compares its logical framebuffer against the real client size
// every frame. Negotiate only that comparison, not the OS window or input.
void native_output_size(SafetyHookContext& context) noexcept {
    if(!output::state.ready) return;
    const auto selected=output::state.current();
    if(!selected) return;
    uint64_t owner{};
    VkSwapchainKHR chain{};
    VkExtent2D current{},wanted{uint32_t(context.rdx),uint32_t(context.r8)};
    if(!read(context.rcx+0xd08,&owner,sizeof(owner)) || !owner ||
       !read(owner+0x30,&chain,sizeof(chain)) || !read(owner+8,&current,sizeof(current)) ||
       !selected.adjust(chain,current,wanted)) return;
    context.rdx=wanted.width;
    context.r8=wanted.height;
}

// Both callbacks run on Detroit's display-settings owner. A chain is
// normally created after the initial mode calculation. Ask the original
// settings path for a single refresh once the driver has accepted it.
void native_output_scene(uint64_t display,bool refresh) noexcept {
    if(!output::state.ready) return;
    const auto selected=output::state.current();
    if(!selected) return;
    const auto base=reinterpret_cast<uint64_t>(GetModuleHandleW(nullptr));
    uint64_t owner{};
    VkExtent2D client{},world{};
    uint16_t dirty{};
    float scale{},aspect{};
    if(!display || !read(base+stock_layout::rva(0x2a10158),&owner,8) || owner!=display ||
       !read(display+0x1a,&dirty,sizeof(dirty)) || (refresh && dirty) ||
       !read(display+0x11cc,&world,sizeof(world)) ||
       !read(display+0x11dc,&client,sizeof(client)) || !read(display+0x1608,&scale,4) ||
       !read(display+0x11ec,&aspect,4)) return;
    if(!output::same(client,selected.desktop) ||
       (output::same(world,selected.render) && scale==1.f && aspect==16.f/9.f)) return;
    const bool permitted=selected.world(client,world,scale,aspect);
    static std::atomic_uint notes{};
    if(notes.load()<10 && notes.fetch_add(1)<10) try {
        std::ostringstream line;
        line<<"Native output: "<<(refresh?"refresh":"scene")<<" client="<<client.width<<'x'<<client.height
            <<" base="<<world.width<<'x'<<world.height<<" scale="<<scale<<" aspect="<<aspect
            <<" approved="<<permitted;
        log::write(log::Level::Info,line.str());
    } catch(...) {}
    if(permitted && refresh) {
        const uint16_t dimensions=0x10;
        if(output::state.refresh(selected) && write_eye_field(display+0x1a,&dimensions,sizeof(dimensions))) return;
    } else if(permitted) {
        // The following original block computes the depth, color and
        // frontend dimensions. Leave window coordinates and input alone.
        if(write_eye_field(display+0x11cc,&selected.render,sizeof(selected.render))) return;
    }
    if(output::state.withdraw(selected))
        log::write(log::Level::Warning,"Native output: incompatible scene dimensions, using desktop resolution");
}

struct Observer {
    safetyhook::MidHook output_size,output_refresh,output_scene;
    safetyhook::InlineHook display_update, display_views;
    safetyhook::InlineHook target_pool_create,target_pool_resize,target_pool_destroy;
    bool target_lab{};
    unsigned checked_parities{};
    std::mutex target_mutex;
    StockNativeTargets native_targets;
    std::atomic_uint64_t view_batches{}, view_left{};
    struct Applied {
        NativeCameraOwnership::Identity id{};
        uint64_t schedule{};
        uint32_t eye{}, thread{};
        stereo::Matrix4 authored{};
    };
    std::mutex applied_mutex;
    Applied applied;
    bool survey_display{};
    bool repeat_disabled{};
    uint64_t repeats{}, repeated_eyes{};
    NativeCameraOwnership ownership;
    NativeCameraPreparations preparations;
    NativeCameraQueue queue;
    PrivateCameraResources* resources{};
    PrivateNativePoseSampler sample_pose;
    PrivateNativePoseCanceller cancel_pose;
    PrivateNativePoseClaim pose_claimed;
    PrivateNativeLateEyeCompletion late_completed;
    PrivateNativeEarlyEyeProvider early_eye;
    NativeViewportUploadObserver viewport_uploaded;
    StockRenderViewGate stock_render_view;
    bool preflight_stock_visibility{};
    StockMissedTick missed_tick;
    std::atomic_bool placement_quarantined{};
    std::atomic_uint64_t eligible_frames{};
    std::mutex schedule_mutex;
    std::optional<std::pair<NativeCameraOwnership::Identity,CameraRenderPose>> pending_schedule;
    std::array<safetyhook::InlineHook,std::size(regions)> hooks;
    safetyhook::MidHook packet_copy_entry,packet_copy_exit;
    uint64_t packet_copy_return{};
    std::atomic_uint64_t packet_return_checks{};
    safetyhook::MidHook temporal_map_hook;
    std::array<safetyhook::MidHook,late_eye_sites.size()> late_eye_hooks;
    std::array<safetyhook::MidHook,eye_placement_sites.size()> eye_placement_hooks;
    safetyhook::MidHook stock_render_view_hook;
    safetyhook::MidHook stock_late_eye_hook;
    safetyhook::MidHook stock_derived_hook;
    NativeCameraCallbackLifetime lifetime;
    std::atomic_uint64_t constructors{}, frames{}, builds{}, copies{}, rejects{};
    std::atomic_uint64_t arenas{}, queued{}, installs{};
    std::atomic_uint64_t uploads{}, upload_rejects{};
    std::atomic_uint64_t temporal_maps{}, temporal_uploads{}, temporal_rejects{};
    std::atomic_uint64_t viewport_appends{}, viewport_uploads{}, stock_viewport_appends{}, viewport_pair_uploads{};
    std::atomic_uint64_t matrix_mono_batches{}, matrix_stereo_batches{}, unmatched_stock_appends{};
    std::atomic_uint64_t derived_dispatches{},derived_publications{},derived_reprepares{},derived_consumers{};
    enum class ViewportStage : size_t { Frontend, Snapshot, CopyEntered, CopyOwned, CopyPublished, Execute,
        ExecuteOwned, Producer, WorkMatched, MapEntered, MapResolved, UnmapEntered, UnmapVerified, Count };
    std::array<std::atomic_uint64_t,static_cast<size_t>(ViewportStage::Count)> viewport_stages{};
    std::atomic<PrivateCameraResources::UploadRejection> viewport_upload_rejection{};
    std::array<std::atomic_uint64_t,12> viewport_write_reported{};
    void note_viewport(ViewportStage s) noexcept { viewport_stages[static_cast<size_t>(s)].fetch_add(1,std::memory_order_relaxed); }
    static const char* upload_rejection_name(PrivateCameraResources::UploadRejection value) noexcept {
        using R=PrivateCameraResources::UploadRejection;
        switch(value) {
            case R::None: return "none";
            case R::InvalidSource: return "invalid-source";
            case R::UntrackedBuffer: return "untracked-buffer";
            case R::UntrackedMemory: return "untracked-memory";
            case R::StaleSlice: return "stale-slice";
            case R::GpuWrite: return "gpu-write-overlap";
            case R::Unmapped: return "unmapped-memory";
            case R::PointerMismatch: return "mapped-pointer-mismatch";
            case R::Budget: return "snapshot-budget";
        }
        return "unknown";
    }
    void report_viewport_write(const PrivateCameraResources::UploadWriteEvidence& e,uint64_t source) noexcept try {
        if(!e.generation) return;
        const auto key=(e.generation<<1)|uint64_t(e.submit!=0);
        for(auto& slot:viewport_write_reported) {
            uint64_t empty{};
            if(slot.compare_exchange_strong(empty,key,std::memory_order_relaxed)) {
                using C=PrivateCameraResources::TaintChange;
                const auto cause=e.cause==C::Range ? "range" : e.cause==C::ImageBinding ? "live-image" :
                    e.cause==C::IntervalBudget ? "interval-budget" : "unbounded";
                std::ostringstream s;
                s<<"Viewport upload write trace: accepted_before="<<viewport_uploads.load(std::memory_order_relaxed)
                    <<" source="<<source<<" memory="<<e.allocation<<" generation="<<e.generation
                    <<" begin="<<e.begin<<" bytes="<<e.bytes<<" cause="<<cause<<" origin_retained="<<e.trace_available;
                if(!e.trace_available && e.write_bytes)
                    s<<" hazard_begin="<<e.write_begin<<" hazard_bytes="<<e.write_bytes
                     <<" writer_generation="<<e.origin.resource_generation;
                if(e.stock_first) s<<" primary_row="<<*e.stock_first;
                if(e.image_binding.size)
                    s<<" image_offset="<<e.image_binding.offset<<" image_bytes="<<e.image_binding.size
                     <<" tiling="<<e.image_binding.tiling<<" page_only="
                     <<(e.image_binding.offset+e.image_binding.size<=e.begin || e.begin+e.bytes<=e.image_binding.offset);
                if(e.trace_available) {
                    const std::string_view file=e.site.file_name();
                    s<<" write_begin="<<e.write_begin<<" write_bytes="<<e.write_bytes<<" writer=0x"<<std::hex<<e.writer<<std::dec
                        <<" kind="<<(e.origin.kind ? e.origin.kind : "unknown")
                        <<" file="<<file.substr(file.find_last_of("/\\")+1)<<':'<<e.site.line()
                        <<" command="<<e.origin.command<<" recording="<<e.origin.recording<<" event="<<e.origin.event
                        <<" queue="<<e.queue<<" observed_submit="<<e.submit<<" execution="<<e.execution;
                    if(e.origin.set!=UINT32_MAX)
                        s<<" set="<<e.origin.set<<" binding="<<e.origin.binding<<" element="<<e.origin.element
                            <<" shader=0x"<<std::hex<<e.origin.digest;
                }
                log::write(log::Level::Info,s.str());return;
            }
            if(empty==key) return;
        }
    } catch(...) {}
    std::atomic_uint64_t camera_births{}, camera_deaths{};
    std::atomic_uint64_t early_frames{}, early_poses{}, early_scheduled_poses{}, prepared_cameras{}, prepared_packets{}, prepared_culls{};
    std::atomic_uint64_t primary_display_frames{}, primary_display_preparations{};
    std::atomic_uint64_t abandoned_early_frames{};
    std::atomic_uint64_t vertex_uploads{}, early_culling_inputs{}, prepared_previsibility{};
    std::atomic_uint64_t early_culling_environment_rejects{};
    std::atomic_uint64_t original_worker_drains{}, original_worker_rejects{}, busy_late_drops{};
    std::mutex culling_mutex;
    std::map<uint64_t,NativeCullingSnapshot> culling;
    std::map<uint64_t,std::shared_ptr<NativeCameraVisibility>> visibility;
    uint64_t culling_sequence{};
    void cancel(const NativeCameraOwnership::Identity& frame,const CameraRenderPose& pose) {
        {
            std::scoped_lock lock(schedule_mutex);
            if (pending_schedule && same_camera_render_pose(pending_schedule->second,pose)) pending_schedule.reset();
        }
        if (pose.schedule && cancel_pose && cancel_pose(frame,pose)) ++abandoned_early_frames;
    }
    template<class F> auto observe(F&& callback) noexcept -> decltype(callback()) {
        using Result = decltype(callback());
        NativeCameraCallbackLifetime::Lease lease;
        try { lease=lifetime.borrow(); if (lease.owns_lock()) return callback(); }
        catch (...) {
            // Keep the owner borrow through cleanup. Cancelling after rejecting
            // the borrow would either leak the XR reservation or race teardown.
            if (lease.owns_lock()) try {
                decltype(pending_schedule) pending;
                {std::scoped_lock lock(schedule_mutex);pending=std::exchange(pending_schedule,std::nullopt);}
                if (pending) cancel(pending->first,pending->second);
            } catch (...) {}
            ownership.invalidate(); preparations.invalidate(); queue.invalidate(); lifetime.reject();
            observer_state.store(PrivateNativeObserverState::ObservationFailure, std::memory_order_release);
        }
        if constexpr (!std::is_void_v<Result>) return {};
    }
    void report() {
        const auto count = ++frames;
        if (count != 1 && count % 600 != 0) return;
        std::ostringstream s;
        const auto queue_failure=queue.first_failure();
        const bool owner_ok=ownership.healthy(), preparation_ok=preparations.healthy(), queue_ok=queue.healthy();
        s << "Private native camera ownership: constructors=" << constructors << " frames=" << count
          << " packets=" << builds << " copies=" << copies << " rejected=" << rejects
          << " retained_addresses=" << ownership.packet_count()
          << " arenas=" << arenas << " queued=" << queued << " installs=" << installs
          << " retained_commands=" << queue.retained_commands()
          << " pass_uploads=" << uploads << " upload_rejects=" << upload_rejects
          << " temporal_maps=" << temporal_maps << " temporal_uploads=" << temporal_uploads
          << " temporal_rejects=" << temporal_rejects
          << " viewport_appends=" << viewport_appends << " viewport_uploads=" << viewport_uploads
          << " viewport_pair_uploads=" << viewport_pair_uploads
          << " stock_viewport_appends=" << stock_viewport_appends
          << " viewport_upload_rejection=" << upload_rejection_name(viewport_upload_rejection.load(std::memory_order_relaxed))
          << " viewport_stages=";
        for(size_t n{};n<viewport_stages.size();++n)
            s << (n ? ":" : "") << viewport_stages[n].load(std::memory_order_relaxed);
        s
          << " camera_births=" << camera_births << " camera_deaths=" << camera_deaths
          << " early_frames=" << early_frames << " eligible_frames=" << eligible_frames
          << " quarantined=" << placement_quarantined << " early_poses=" << early_poses
          << " early_scheduled_poses=" << early_scheduled_poses
          << " prepared_cameras=" << prepared_cameras << " prepared_packets=" << prepared_packets
          << " matrix_batches_0=" << matrix_mono_batches << " matrix_batches_1=" << matrix_stereo_batches
          << " unmatched_stock_appends=" << unmatched_stock_appends
          << " derived_visibility=" << derived_dispatches << ':' << derived_publications << ':'
          << derived_reprepares << ':' << derived_consumers
          << " prepared_culls=" << prepared_culls
          << " primary_display_frames=" << primary_display_frames
          << " primary_display_preparations=" << primary_display_preparations
          << " abandoned_early_frames=" << abandoned_early_frames
          << " vertex_uploads=" << vertex_uploads
          << " early_culling_inputs=" << early_culling_inputs
          << " prepared_previsibility=" << prepared_previsibility
          << " original_worker_drains=" << original_worker_drains
          << " original_worker_rejects=" << original_worker_rejects
          << " busy_late_drops=" << busy_late_drops
          << " early_culling_environment_rejects=" << early_culling_environment_rejects
          << " healthy=" << (owner_ok && preparation_ok && queue_ok) << " ownership_healthy=" << owner_ok
          << " preparations_healthy=" << preparation_ok << " queue_healthy=" << queue_ok;
        if (!queue_ok) s << " first_queue_failure=" << queue_failure.file_name() << ":" << queue_failure.line();
        // Sampled at the frontend report boundary. Never use these snapshots
        // to authorize a draw on the asynchronous renderer thread.
        if(preflight_stock_visibility) {
            const auto base=reinterpret_cast<uint64_t>(GetModuleHandleW(nullptr));
            uint64_t renderer{},graphics{},vptr{};
            std::array<uint32_t,2> modes{};
            uint32_t setting{};
            if(read(base+stock_layout::rva(0x2a17300),&renderer,8) && read(renderer,&vptr,8) && vptr==base+stock_layout::rva(0x1dfd348) &&
                read(renderer+0x18,modes.data(),sizeof(modes)) && read(base+stock_layout::rva(0x2a10158),&graphics,8) && graphics &&
                read(graphics+0x1238,&setting,4))
                s << " renderer_18=" << modes[0] << " renderer_1c=" << modes[1] << " settings_1208=" << setting;
        }
        s << " eye_admission=not_measured_here";
        log::write(log::Level::Info,s.str());
    }
};
using ViewportStage=Observer::ViewportStage;
std::atomic<Observer*> active{};
#include "StockNativeTargetPool.inl"
struct EarlyFrame {
    NativeCameraOwnership::Identity identity; uint64_t thread{};
    std::optional<NativeDisplayCamera> display_camera;
    mutable std::optional<CameraRenderPose> scheduled_pose;
    bool eligible{};
    mutable bool eye_issued{};
    mutable std::optional<PrivateNativeEyeRequest> eye_request;
    mutable StockInactiveProbe inactive;
};
thread_local const EarlyFrame* early_frame{};
struct EarlyFrameScope {
    const EarlyFrame* previous;
    explicit EarlyFrameScope(const EarlyFrame* frame) : previous(std::exchange(early_frame,frame)) {}
    ~EarlyFrameScope() { early_frame=previous; }
};
struct FrameFailureContext {
    Observer& observer;
    uint64_t frontend{}, token{}, thread{};
    const EarlyFrame* early{};
};
void abort_native_frame(void* opaque) noexcept {
    auto& context=*static_cast<FrameFailureContext*>(opaque);auto& o=context.observer;
    o.observe([&] {
        if(context.early && context.early->scheduled_pose) o.cancel(context.early->identity,*context.early->scheduled_pose);
        o.preparations.retire_frontend(context.frontend);
        if(!o.ownership.end_frame(context.frontend,context.token,context.thread)) ++o.rejects;
    });
}
bool display_frame(uint64_t frontend, uint32_t& cpu_frame) {
    const auto base=reinterpret_cast<uint64_t>(GetModuleHandleW(nullptr));
    uint64_t display{}, actual{};
    return read(base+stock_layout::rva(0x2a10158),&display,8) && display && read(display+0x13f0,&actual,8) &&
        actual==frontend && read(display+0x1638,&cpu_frame,4);
}

// Only the normal gameplay callback owns a render batch. Photo capture and
// multisample resolve also call parts of this path, but are not eye pairs.
thread_local uint64_t display_manager{};
uint64_t display_update(uint64_t manager) {
    DVR_ZONE("Detroit display update");
    auto& o=*active.load(std::memory_order_acquire);
    struct Restore {
        uint64_t previous;
        ~Restore() { display_manager=previous; }
    } restore{display_manager};
    display_manager=restore.previous ? 0 : manager;
    return o.display_update.call<uint64_t>(manager);
}
struct DisplayBatch {
    uint64_t backend{}, extra{}, capture{}, clock{}, time{};
    uint32_t tick{}, owner{}, queue{}, mode{}, samples{}, global_mode{}, targets{};
    uint8_t running{}, screenshot{}, open{}, ending{}, drained{}, ready{}, jobs{}, async{}, deferred{};
    uint8_t hud{};
    uint64_t hud_draw{}, movies{};
    bool sample(uint64_t base,uint64_t frontend,uint64_t settings,uint64_t manager) {
        uint64_t display{}, current{};
        auto get=[](uint64_t address,auto& field) { return read(address,&field,sizeof(field)); };
        uint64_t ui{},vtable{},begin{},end{};
        return manager && frontend && get(base+stock_layout::rva(0x2a171e0),clock) && clock && get(clock+0xf8,time) &&
            get(base+stock_layout::rva(0x2a10158),display) && display && settings==display+0x30 &&
            get(display+0x70,hud) && (!hud || (get(base+stock_layout::rva(0x2a1b090),ui) && ui && get(ui+0x50,movies) &&
                movies && get(movies,vtable) && vtable && get(vtable+0x30,hud_draw) &&
                hud_draw==base+stock_layout::rva(0xbc4860) && get(vtable+0x20,begin) && begin==base+stock_layout::rva(0xbc4630) &&
                get(vtable+0x28,end) && end==base+stock_layout::rva(0xbc4660))) &&
            get(display+0x13f0,current) && current==frontend && get(display+0x1638,tick) &&
            get(display+0x20,backend) && backend && get(frontend,current) && current==backend &&
            get(manager+0x68b,running) && get(manager+0x678,capture) && (!capture || get(capture+0x10a9,screenshot)) &&
            get(settings+0x1208,mode) && get(settings+0x154,samples) && get(display+0x1740,extra) &&
            get(frontend+0x28,targets) && get(base+stock_layout::rva(0x2a17250),global_mode) && get(base+stock_layout::rva(0x23eb937),jobs) &&
            get(backend+0xe8,queue) && get(backend+0x5bc,owner) && get(backend+0xec,open) &&
            get(backend+0xed,ending) && get(backend+0x5c1,drained) && get(backend+0x5dc,ready) &&
            get(backend+0x5b5,async) && get(backend+0x5b6,deferred);
    }
    bool ordinary() const noexcept {
        return tick && tick<UINT32_MAX-1 && owner==GetCurrentThreadId() && running==1 && !screenshot &&
            !extra && (targets>>1)==1 && !mode && global_mode==5 && samples==2 &&
            queue==2 && async==1 && !deferred && open==1 && !ending && !drained && ready==1;
    }
};

// This is the same subframe boundary used by the game's supersampling
// path, but AFTER the entire view and its ordinary post-processing. Emit
// the desktop output events without scheduling a second gameplay job.
// The engine owns the 0x37 drain, camera preparation, 0x36 begin and all
// graphics synchronization. Do not retain an observation lock across it.
uint64_t repeat_display(Observer& o,uint64_t base,uint64_t frontend,uint64_t settings,
    const DisplayBatch& b,StockDisplayRepeat& repeat) {
    DVR_ZONE("Detroit repeat display");
    const auto event=reinterpret_cast<uint64_t(*)(uint64_t,uint32_t,uint8_t*)>(base+stock_layout::rva(0x1722c0));
    const auto refresh=reinterpret_cast<uint64_t(*)(uint64_t,uint8_t,uint8_t)>(base+stock_layout::rva(0x19f750));
    const auto matrices=reinterpret_cast<uint64_t(*)(uint64_t,uint64_t)>(base+stock_layout::rva(0x2c7e80));
    uint8_t zero{};
    event(b.backend,0x11,&zero);
    // The normal UI callbacks run after the outer view returns. Enqueue
    // a complete Scaleform render scope for the first target. Do not run
    // the UI update, input, movie cleanup or frame-completion callbacks.
    if(b.hud) {
        const auto enqueue=reinterpret_cast<uint64_t(*)(uint64_t,uint64_t,uint64_t,uint32_t)>(base+stock_layout::rva(0x302390));
        enqueue(b.backend,base+stock_layout::rva(0xbd2e40),0,0);
        enqueue(b.backend,base+stock_layout::rva(0xbd2fa0),0,0);
        enqueue(b.backend,base+stock_layout::rva(0xbd30a0),0,0);
        enqueue(b.backend,base+stock_layout::rva(0xbd2f20),0,0);
    }
    event(b.backend,0x43,&zero);
    event(b.backend,0x44,&zero);
    {
        StockDisplayRepeat::Scope scope(repeat);
        refresh(display_manager,0,0);
    }
    // Once begun the right render must finish, even when tracking expired.
    matrices(frontend,settings);
    return o.display_views.call<uint64_t>(frontend,settings);
}

uint64_t display_views(uint64_t frontend,uint64_t settings) {
    DVR_ZONE("Detroit display views");
    auto& o=*active.load(std::memory_order_acquire);
    const auto caller=reinterpret_cast<uint64_t>(_ReturnAddress());
    const auto base=reinterpret_cast<uint64_t>(GetModuleHandleW(nullptr));
    const auto result=o.display_views.call<uint64_t>(frontend,settings);
    DisplayBatch b;
    StockDisplayRepeat repeat;
    o.observe([&] {
        const auto n=++o.view_batches;
        if(o.target_lab && (n<=12 || n%301==0)) survey_stock_selectors(o,base);
        const bool valid=caller==base+stock_layout::rva(0x15256b) && b.sample(base,frontend,settings,display_manager);
        Observer::Applied a;
        { std::scoped_lock lock(o.applied_mutex); a=o.applied; }
        const bool match=valid && a.schedule && a.id.frontend==frontend && a.id.cpu_frame==b.tick;
        const bool left=match && !a.eye;
        if(left) ++o.view_left;
        if(n<=3 || n%300==0 || (left && o.view_left.load()<=3)) {
            std::ostringstream s;
            s<<"Display survey batch="<<n<<" outer="<<bool(display_manager)<<" valid="<<valid
             <<" tick="<<b.tick<<" camera="<<a.id.cpu_frame<<" match="<<match<<" left="<<o.view_left.load()
             <<" threads="<<(a.thread==GetCurrentThreadId())<<"/"<<(b.owner==GetCurrentThreadId())
             <<" manager="<<int(b.running)<<"/"<<int(b.screenshot)<<" extra="<<bool(b.extra)
             <<" targets="<<(b.targets>>1)<<" mode="<<b.mode<<"/"<<b.global_mode<<" aa="<<b.samples
             <<" jobs="<<int(b.jobs)<<" backend="<<(b.backend==a.id.backend)<<" queue="<<b.queue<<"/"<<int(b.async)<<"/"<<int(b.deferred)
             <<" open="<<int(b.open)<<" ending="<<int(b.ending)<<" drained="<<int(b.drained)<<" ready="<<int(b.ready);
            uint64_t renderer{};
            std::array<uint64_t,12> slots{};
            s<<" hud="<<int(b.hud)<<"/"<<std::hex<<(b.hud_draw ? b.hud_draw-base : 0)<<std::dec;
            if(b.backend && read(b.backend+0xb0,&renderer,8) && renderer &&
               read(renderer+0x6060,slots.data(),sizeof(slots))) {
                uint64_t primary{};
                read(renderer+0x6010,&primary,8);
                s<<" desktop="<<bool(primary)<<" nativeSlots=";
                for(auto slot:slots) s<<bool(slot);
                if(o.target_lab) {
                    const auto [count,mask]=o.resources->native_target_framebuffers();
                    s<<" framebuffers="<<count<<" bankMask="<<mask;
                }
                s<<" distinct="<<(slots[4] && slots[6] && slots[4]!=slots[6])
                 <<(slots[5] && slots[7] && slots[5]!=slots[7]);
            }
            if(b.movies) {
                s<<" lists=";
                for(int i=0;i<4;++i) {
                    uint32_t count{};
                    if(read(b.movies+0x1b0+40*i,&count,4)) s<<(count>>1)<<":";
                }
            }
            log::write(log::Level::Info,s.str());
        }
        if(!left || !b.ordinary() || a.thread!=b.owner || a.id.backend!=b.backend ||
           o.repeat_disabled || !StockDisplayRepeat::required || StockDisplayRepeat::current) return;
        repeat={a.id,a.schedule,n,a.authored};
    });
    if(!repeat.batch) return result;
    const auto repeated=repeat_display(o,base,frontend,settings,b,repeat);
    o.observe([&] {
        DisplayBatch after;
        const bool valid=after.sample(base,frontend,settings,display_manager) && after.ordinary() &&
            after.tick==b.tick+1 && after.backend==b.backend && b.clock==after.clock && b.time==after.time &&
            after.movies==b.movies;
        Observer::Applied a;
        { std::scoped_lock lock(o.applied_mutex); a=o.applied; }
        const bool right=valid && repeat.matched && repeat.candidates==1 && a.id.cpu_frame==after.tick &&
            a.schedule==repeat.schedule && a.eye==1 && a.thread==after.owner && repeat.publish();
        ++o.repeats;
        if(right) ++o.repeated_eyes;
        if(!valid) o.repeat_disabled=true;
        if(!right || o.repeats<=5 || o.repeats%120==0) {
            std::ostringstream s;
            s<<"Display repeat batch="<<repeat.batch<<" schedule="<<repeat.schedule<<" ticks="<<b.tick<<":"<<after.tick
             <<" clock="<<(b.time==after.time)<<" valid="<<valid<<" selected="<<repeat.candidates<<":"<<repeat.matched
             <<" camera="<<a.id.cpu_frame<<" right="<<right<<" matched="<<o.repeated_eyes<<"/"<<o.repeats;
            log::write(log::Level::Info,s.str());
        }
    });
    return repeated;
}
struct OriginalWorkerScope {
    std::shared_ptr<NativeCameraWorkerDrain> drain;
    std::optional<NativeCameraWorkerDrain::Owner> entry;
    NativeCameraPreparations::Snapshot preparation;
    uint64_t options{};
    NativeLateEyeFrustum late;
    bool in_late{};
    PrivateNativeEyeRequest::Unarmed unarmed{};
    bool returned_unmatched{};
    bool retire_only{};
    bool busy_late_entry{};
    bool locked_main_return{};
    bool locked_late_return{};
    bool cancel_late() const noexcept {return locked_main_return || busy_late_entry;}
    const char* failed_at{};
    void failed(const char* site) noexcept { if(!failed_at) failed_at=site; }
    uint64_t stock_table{};
    uint32_t idle_entries{};
    bool retabled{};
};
thread_local StockVisibilityRun stock_world;
thread_local StockWorldWindow stock_window;
thread_local StockInactiveProbe stock_previous;
thread_local StockColdLoad stock_load;
thread_local OriginalWorkerScope* current_workers{};
constexpr size_t kLateWorkerHook=29;
constexpr uint64_t kLateWorkerReturn=0x2cbf51;
static_assert(regions[kLateWorkerHook].rva==0x2d7460);

std::optional<NativeCameraWorkerDrain::Owner> original_worker_owner(const NativeCameraPreparation& prepared,
    uint64_t options,uint64_t tid) {
    const auto& s=prepared.source;
    const auto base=reinterpret_cast<uint64_t>(GetModuleHandleW(nullptr));
    if(!early_frame || early_frame->thread!=tid || early_frame->identity.frame_scope!=s.frame_scope ||
        !prepared.state.display_camera || early_frame->display_camera!=prepared.state.display_camera) return {};
    const auto& display=*prepared.state.display_camera;
    if(read_native_display_camera(base,s.frontend,display.frame_cameras,read)!=prepared.state.display_camera) return {};
    NativeCameraWorkerDrain::Owner owner;
    owner.frontend=s.frontend;owner.viewport=s.camera;owner.component=prepared.state.component;
    owner.thread=tid;owner.frame_scope=s.frame_scope;owner.camera_lifetime=s.camera_lifetime;owner.cpu_frame=s.cpu_frame;
    uint64_t scene_state{};uint32_t flags{};uint8_t fast{};
    std::array<uint32_t,3> counters{};
    // The scene visibility object is NOT the worker. Its +80 points to the
    // owner drained by 14ADC0/14B0B0 (jobs, holder thread, recursion).
    if(!owner.component || !read(s.camera+0x1a58,&flags,4) || (flags&0x20) ||
        !read(options+0x111,&fast,1) || fast>1 ||
        !read(s.frontend+8,&owner.scene,8) || !owner.scene ||
        !read(owner.scene+0x320,&scene_state,8) || !scene_state ||
        !read(scene_state+0x40,&owner.visibility,8) || !owner.visibility ||
        !read(owner.visibility+0x80,&owner.worker,8) || !owner.worker ||
        !read(owner.worker+0x2c0,counters.data(),sizeof(counters))) return {};
    owner.fast=fast!=0;owner.jobs=counters[0];owner.holding_thread=counters[1];owner.nesting=counters[2];
    return owner;
}
std::optional<NativeCameraWorkerDrain::Owner> returned_worker(OriginalWorkerScope& scope,const char* site,
    bool allow_locked_drop=false) {
    const auto sample=[&]{return original_worker_owner(*scope.preparation,scope.options,GetCurrentThreadId());};
    auto actual=sample();
    const auto& entry=scope.drain->owner();
    // A deferred main return needs fresh observations, not a successful
    // retry at append or outer return after we first observed a busy worker.
    if(scope.locked_main_return || actual==entry || !scope.preparation->state.applied_placement_eye || !early_frame ||
        !early_frame->eye_request || early_frame->eye_request->domain!=CameraLeaseDomain::StockOpenXR) return actual;
    const bool counters=actual && actual->busy_to_idle(entry);
    if(allow_locked_drop && actual && actual->locked_without_jobs(entry))
        return actual; // No spinning on an engine lock while its caller is on the stack.
    bool settled=false;
    if(counters) {
        DVR_ZONE("Stock worker return recheck");
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::microseconds(100);
        settled=scope.drain->settled_for_drop(*actual,[&]() -> decltype(actual) {
            if(std::chrono::steady_clock::now()>=deadline) return {};
            YieldProcessor();
            return sample();
        });
    }
    static std::atomic_uint reports{};
    if(!settled || reports.fetch_add(1,std::memory_order_relaxed)<6) {
        std::ostringstream s;
        s<<"Stock worker return site="<<site<<" frame="<<entry.cpu_frame
         <<" observed="<<bool(actual)<<" countersOnly="<<counters<<" settledForDrop="<<settled
         <<" late="<<scope.late.pending_step();
        if(actual) s<<" sceneChanged="<<(actual->scene!=entry.scene)
            <<" visibilityChanged="<<(actual->visibility!=entry.visibility)
            <<" workerChanged="<<(actual->worker!=entry.worker)<<" fastChanged="<<(actual->fast!=entry.fast)
            <<" jobs="<<actual->jobs<<" holder="<<actual->holding_thread<<" nesting="<<actual->nesting;
        log::write(log::Level::Info,s.str());
    }
    if(settled) {
        scope.retire_only=true;
        return entry;
    }
    return actual;
}
bool worker_boundary(OriginalWorkerScope& scope,NativeCameraWorkerDrain::Boundary boundary) {
    const char* site=boundary==NativeCameraWorkerDrain::Boundary::PreVisibility ? "pre" :
        boundary==NativeCameraWorkerDrain::Boundary::MainVisibility ? "main" :
        boundary==NativeCameraWorkerDrain::Boundary::LateVisibility ? "late" : "append";
    const bool main=boundary==NativeCameraWorkerDrain::Boundary::MainVisibility && scope.late.untouched();
    const bool untouched_busy_late=boundary==NativeCameraWorkerDrain::Boundary::LateVisibility &&
        scope.cancel_late() && scope.late.untouched();
    const auto actual=returned_worker(scope,site,main || untouched_busy_late);
    if(main && actual && actual->locked_without_jobs(scope.drain->owner()) &&
       scope.preparation->state.applied_placement_eye && early_frame && !early_frame->eye_issued &&
       early_frame->eye_request &&
       early_frame->eye_request->identifies_stock_worker(*scope.preparation,scope.drain->owner()) &&
       scope.drain->defer_locked_main(*actual)) {
        scope.locked_main_return=true;
        return true;
    }
    if(untouched_busy_late && actual && !actual->idle() && scope.drain->defer_locked_late(*actual)) {
        scope.locked_late_return=true;
        return true;
    }
    if(scope.drain->completed(boundary,actual && *actual==scope.drain->owner())) return true;
    scope.failed(site);
    return scope.late.reject();
}
LateListState late_list(uint64_t base,uint64_t list,bool stock,NativeLateEyeFrustum::List& out) {
    using State=LateListState;
    using Late=NativeLateEyeFrustum;
    uint64_t table{},target{},descriptor{},workspace{};uint32_t flags{};uint8_t enabled{};
    if(!list || (list&15) || list>UINT64_MAX-0x260 || !read(list+0x249,&enabled,1)) return State::Unsupported;
    if(!enabled) return State::Inactive;
    if(!read(list+0x190,&descriptor,8) || !descriptor || descriptor>UINT64_MAX-0x84 ||
        !read(descriptor+0x80,&flags,4)) return State::Unsupported;
    // 276A40 skips disabled lists before advancing the scratch record index.
    if(flags&0x200) return State::Inactive;
    if(!read(list,&table,8) || !table || table>UINT64_MAX-0x3e0 ||
        !read(table+0x3d8,&target,8)) return State::Unsupported;
    const bool derived=stock && table==base+stock_layout::rva(Late::derived_stock_vtable_rva) &&
        target==base+stock_layout::rva(Late::derived_stock_prepare_rva);
    if((!derived && target!=base+stock_layout::rva(Late::prepare_rva) && (!stock || target!=base+stock_layout::rva(Late::alternate_stock_prepare_rva))) ||
        (target==base+stock_layout::rva(Late::prepare_rva) && !(flags&2)) ||
        !read(list+0x1c8,&workspace,8) || !workspace) return State::Unsupported;
    // Late's state machine compares canonical method keys, never live pointers.
    out={list,workspace,derived ? Late::derived_stock_prepare_rva :
        target==base+stock_layout::rva(Late::prepare_rva) ? Late::prepare_rva : Late::alternate_stock_prepare_rva};
    return State::Selected;
}

bool stock_visibility_ready(Observer& o,uint64_t base,const NativeDisplayCamera& display,
        StockInactiveProbe* probe=nullptr) {
    // Classify the first failing predicate, not the absence of a later XR
    // image. Log transitions only, including the return to a usable world.
    const auto result=[](const char* reason,bool continuing=false,uint32_t entries=0) {
        static thread_local const char* previous{};
        if(previous!=reason) {
            previous=reason;
            static std::atomic_uint32_t reports{};
            if(reports.fetch_add(1,std::memory_order_relaxed)<96)
                log::write(log::Level::Info,std::string("Stock visibility=")+(reason ? reason : "ready")+
                    " entries="+std::to_string(entries));
        }
        if(reason && !continuing) {
            stock_world={};
            if(!entries) stock_window={};
        }
        return !reason || continuing;
    };
    uint64_t scene{},state{},visibility{},active{};
    uint8_t enabled{};
    if(!read(display.frontend+8,&scene,8) || !scene) return result("scene");
    if(!read(scene+0x320,&state,8) || !state || !read(state+0x40,&visibility,8) || !visibility)
        return result("no-visibility");
    if(!read(display.frontend+0x18,&active,8) || active!=display.camera) return result("inactive-camera");
    if(!read(display.camera+0xc1,&enabled,1) || !enabled) return result("disabled-camera");
    uint32_t worker_flags{};
    if(!read(display.camera+0x1a58,&worker_flags,4) || (worker_flags&0x20))
        return result("no-display-worker");
    NativeVisibilityLists selected;
    const bool collected=selected.collect(visibility,true,read,[&](auto object,auto& list) {
        return late_list(base,object,true,list);
    });
    if(!collected) return result(selected.failure ? selected.failure : "invalid-list");
    const StockVisibilityRun::Progress progress{o.prepared_culls.load(std::memory_order_relaxed),
        o.queued.load(std::memory_order_relaxed),o.matrix_mono_batches.load(std::memory_order_relaxed),
        o.matrix_stereo_batches.load(std::memory_order_relaxed)};
    if(probe && !selected.entries) stock_load.empty(display.cpu_frame,progress);
    if(probe && selected.count) stock_load.entered();
    const bool cold=probe && !selected.count && !stock_window.frame && stock_load.needs_sample() &&
        o.constructors.load(std::memory_order_relaxed)==1;
    if(selected.entries && (stock_world.frame || stock_window.frame || cold)) {
        const auto source=o.ownership.preparation_identity(display.frontend,display.camera,
            GetCurrentThreadId(),display.cpu_frame);
        const StockVisibilityRun::Identity key{display.frontend,display.camera,display.component,scene,
            visibility,selected.table,source ? source->camera_lifetime : 0};
        const bool in_world=stock_window.advance(key,source ? source->allocation : 0,display.cpu_frame);
        if(!in_world || !stock_world.adjacent(key,display.cpu_frame)) stock_world={};
        else {
            stock_world.frame=display.cpu_frame;
            if(stock_world.panel_only(progress)) {
                // Stop renewing pose reservations. After the normal WSI
                // drain, the finished pause image can reach the quad.
                result("paused-producers",true,selected.entries);
                return false;
            }
            if(stock_world.continues(key,display.cpu_frame,selected))
                return result("resident-inactive",true,selected.entries);
        }
        uint64_t worker{};
        if(probe && (in_world || cold) && !selected.count && source && visibility<=UINT64_MAX-0x88 &&
            read(visibility+0x80,&worker,8) && worker) {
            *probe={key,source->allocation,source->frame_scope,GetCurrentThreadId(),worker,
                display.cpu_frame,selected.entries,progress};
            const bool observing=stock_load.pending.frame!=0;
            const bool start=cold && stock_load.try_start(stock_previous,*probe);
            if(cold && stock_previous.witnessed) {
                static std::atomic_uint reports{};
                if(start || observing!=(stock_load.pending.frame!=0) || reports++<12) {
                    std::ostringstream line;
                    line<<"Stock cold preflight: queued="<<(progress.queued-stock_previous.before.queued)
                        <<" culls="<<(progress.culls-stock_previous.before.culls)
                        <<" matrices="<<(progress.mono-stock_previous.before.mono)
                        <<" baseline="<<stock_load.baseline<<" samples="<<stock_load.samples<<" start="<<start
                        <<" entries="<<selected.entries<<" menuEntries="<<stock_load.baseline_entries
                        <<" retryRemaining="<<stock_load.remaining;
                    log::write(log::Level::Info,line.str());
                }
            }
            if(start) stock_window={key.frontend,source->allocation,scene,visibility,display.cpu_frame};
            if(stock_previous.permits_next(*probe,stock_window)) {
                stock_world.confirm(key,display.cpu_frame,worker);
                stock_world.panel_only(progress);
                *probe={};
                return result(start ? "loaded-inactive" : "revalidated-inactive",true,selected.entries);
            }
        }
    }
    if(!selected.count && selected.entries && !stock_window.frame)
        return result("cold-inactive",false,selected.entries);
    return result(selected.count ? nullptr : "empty-lists",false,selected.entries);
}
void prepare_late_eye(Observer& o,OriginalWorkerScope& scope,const NativeCameraWorkerDrain::Owner& owner,uint64_t base) {
    using Unarmed=PrivateNativeEyeRequest::Unarmed;
    if(!early_frame || early_frame->eye_issued || !early_frame->eye_request || !o.late_completed ||
        !scope.preparation->state.early_culling_input ||
        !scope.preparation->state.applied_placement_eye || !scope.preparation->state.applied_render_projections ||
        o.placement_quarantined) return;
    const bool stock=uses_stock_native_render(early_frame->eye_request->domain);
    const auto diagnostic=[&](const char* reason) { if(stock) log::write(log::Level::Info,reason); };
    uint64_t active_viewport{};uint8_t enabled{};
    if(!read(owner.frontend+0x18,&active_viewport,8) || active_viewport!=owner.viewport ||
        !read(owner.viewport+0xc1,&enabled,1)) {
        diagnostic("Stock eye probe: late visibility owner did not match.");
        return;
    }
    if(!enabled) { if(stock) scope.unarmed=Unarmed::Inactive;return; }
    NativeVisibilityLists selected;
    if(!selected.collect(owner.visibility,stock,read,[&](auto object,auto& list) {
        return late_list(base,object,stock,list);
    })) {
        if(stock) log::write(log::Level::Info,std::string("Stock eye: late visibility rejected ")+selected.failure+
            " entries="+std::to_string(selected.entries));
        return;
    }
    const auto& request=*early_frame->eye_request;
    if(!selected.count) {
        const StockVisibilityRun::Identity identity{owner.frontend,owner.viewport,owner.component,owner.scene,
            owner.visibility,selected.table,owner.camera_lifetime};
        scope.retabled=stock_world.retabled(identity,owner.cpu_frame,owner.worker,selected);
        if(request.domain!=CameraLeaseDomain::StockOpenXR ||
            (!scope.retabled && !stock_world.continues(identity,owner.cpu_frame,selected))) {
            if(stock) {
                scope.unarmed=Unarmed::Inactive;
                static std::atomic_uint reports{};
                if(reports++<8) {
                    const auto& last=stock_world.owner;
                    std::ostringstream line;
                    line<<"Stock inactive boundary: frame="<<owner.cpu_frame<<" entries="<<selected.entries
                        <<" preflight="<<(stock_world.frame==owner.cpu_frame)<<" sameScene="<<(last.scene==owner.scene)
                        <<" sameCamera="<<(last.viewport==owner.viewport && last.component==owner.component &&
                            last.lifetime==owner.camera_lifetime)
                        <<" sameVisibility="<<(last.visibility==owner.visibility)<<" sameTable="<<(last.table==selected.table)
                        <<" sameWorker="<<(stock_world.worker==owner.worker);
                    log::write(log::Level::Info,line.str());
                }
            }
            return;
        }
        scope.idle_entries=selected.entries;
    }
    scope.stock_table=selected.table;
    const auto& input=*scope.preparation->state.early_culling_input;
    const bool placed=request.domain==CameraLeaseDomain::StockOpenXR ? request.identifies_placement(input) : request.matches(input);
    if(request.eye!=*scope.preparation->state.applied_placement_eye || !placed ||
        !scope.preparation->pose || !same_camera_render_pose(*scope.preparation->pose,*input.pose) ||
        read_native_camera_math_environment(base,read)!=input.environment) {
        diagnostic("Stock eye probe: late visibility preparation did not retain the selected pose and environment.");
        return;
    }
    const auto& eye=request.plan->family()->eyes[request.eye];
    if(*scope.preparation->state.applied_render_projections!=std::array{eye.projection,eye.unjittered_projection}) return;
    NativeCullingScratch scratch;NativeCullingScratch::Call call;
    if(!request.plan->prepare_math(request.eye,scratch) || !scratch.begin(input.unused_first,call)) return;
    // The pure, pinned builder sees only the owned math records. Actor/node
    // identities and the upcoming original list calls are never replaced.
    o.hooks[26].call<uint64_t>(call.unused_first,call.settings,call.component,call.primary_frustum,
        call.aspect,call.vertical_fov,call.native_stereo,call.alternate);
    if(!scratch.complete() || read_native_camera_math_environment(base,read)!=input.environment) return;
    // A planned eye or a drained mono frame cannot own late visibility. The
    // same private camera must actually be published on the primary objects.
    stereo::Matrix4 view{},projection{};
    stereo::QuanticCullingFrustum primary{},component{};
    if(!read(owner.viewport+0x16f0,&view,sizeof(view)) || !read(owner.viewport+0x1730,&projection,sizeof(projection)) ||
        !read(owner.viewport+0x13a0,&primary,sizeof(primary)) || !read(owner.component+0x470,&component,sizeof(component))) {
        diagnostic("Stock eye probe: late visibility publication unreadable.");
        return;
    }
    const bool published=scratch.matches_primary_publication(view,projection,primary,component);
    const auto observed=original_worker_owner(*scope.preparation,scope.options,GetCurrentThreadId());
    if(!published || observed!=owner) {
        if(request.domain==CameraLeaseDomain::StockOpenXR)
            scope.unarmed=PrivateNativeEyeRequest::late_publication(owner,observed,published);
        if(scope.unarmed==Unarmed::None) diagnostic("Stock eye probe: late visibility worker identity changed.");
        else {
            static std::atomic_uint reports{};
            if(reports.fetch_add(1,std::memory_order_relaxed)<12) {
                const auto& expected=*scratch.result();
                std::ostringstream s;
                s<<"Stock eye: skipping late visibility frame="<<owner.cpu_frame<<" eye="<<request.eye
                 <<" busy="<<(observed!=owner)<<" changedView="<<(view!=expected.view)
                 <<" projection="<<(projection!=expected.projection)
                 <<" primary="<<(primary.values!=expected.primary_frustum.values)
                 <<" component="<<(component.values!=expected.component_frustum.values);
                log::write(log::Level::Info,s.str());
            }
        }
        return;
    }
    const NativeLateEyeFrustum::Key key{owner,scope.preparation->sequence,scope.options,
        input.pose->sequence,input.pose->schedule,request.eye};
    const auto lists=std::span(selected.lists).first(selected.count);
    if(scope.idle_entries ? scope.late.begin_inactive_stock(key,scratch) :
        stock ? scope.late.begin_stock(key,lists,scratch) : scope.late.begin(key,lists,scratch)) {
        if(request.domain!=CameraLeaseDomain::StockOpenXR || input.pose->schedule<=4)
            diagnostic("Stock eye probe: original late visibility started with the selected frustum.");
        if(stock && selected.entries>64) {
            static std::atomic_uint reports{};
            if(reports++<4) log::write(log::Level::Info,"Stock eye: late visibility entries="+
                std::to_string(selected.entries)+" active="+std::to_string(selected.count));
        }
    }
}
template<size_t Site> void late_eye_boundary(SafetyHookContext& context) {
    using Late=NativeLateEyeFrustum;
    auto* scope=current_workers;
    if(!scope || !scope->late.active_key()) return;
    auto& o=*active.load(std::memory_order_acquire);
    o.observe([&] {
        auto& late=scope->late;
        const auto key=*late.active_key();
        const bool stock=early_frame && early_frame->eye_request &&
            uses_stock_native_render(early_frame->eye_request->domain);
        const auto base=reinterpret_cast<uint64_t>(GetModuleHandleW(nullptr));
        uint64_t returned{};
        const auto diagnose=[&](std::string_view reason) {
            if(stock) {
                std::ostringstream line;
                line << "Stock eye probe: late visibility site " << Site << " rejected " << reason;
                if(returned>=base) line << " return=0x" << std::hex << returned-base;
                line << " in_dispatch=" << scope->in_late;
                log::write(log::Level::Info,line.str());
            }
        };
        if(GetCurrentThreadId()!=key.owner.thread || !early_frame || !early_frame->eye_request) {
            late.reject();diagnose("thread or request");return;
        }
        // Stock sites only inspect copies already started by the game. An
        // expired XR frame cannot authorize another write or presentation,
        // but it must not interrupt verification of the current worker drain.
        const auto& request=*early_frame->eye_request;
        const auto& p=scope->preparation;
        if(!p || p->sequence!=key.preparation || !p->pose || p->pose->sequence!=key.pose_sequence ||
            p->pose->schedule!=key.schedule || !p->state.early_culling_input ||
            !request.may_observe_late(*p->state.early_culling_input,key.eye)) {
            late.reject();diagnose("placement or lease");return;
        }
        constexpr bool preparer=Site==0 || Site==3 || Site==4;
        const auto list=preparer ? context.rdi : Site==1 ? context.rsi : context.r15;
        auto caller=Late::StockCaller::Other;
        if(stock) {
            // 26A710 saves eight GPRs and allocates 16D8 bytes before caching the projection.
            constexpr std::array<size_t,5> return_slot{0x168,0x118,0xa98,0x258,0x1718};
            if(context.rsp>UINT64_MAX-return_slot[Site]-8 || !read(context.rsp+return_slot[Site],&returned,8)) {
                late.reject();diagnose("native caller read");return;
            }
            if constexpr(preparer) {
                caller=Late::stock_caller(base,returned,stock_layout::epic_active.load(std::memory_order_relaxed));
                if(caller!=Late::StockCaller::Dispatch) {
                    const bool primary=Site==4 ? context.r12==key.owner.viewport+Late::packet_offset :
                        context.rdx==key.owner.viewport+Late::viewport_offset;
                    if(!late.selected(list) || !primary) return;
                    if(caller!=Late::StockCaller::Reprepare || scope->in_late) {
                        late.reject();diagnose("selected list called from another preparation scope");return;
                    }
                }
            } else if constexpr(Site==1) {
                if(returned!=base+stock_layout::rva(Late::stock_list_return) && !late.selected(list)) return;
                if(returned!=base+stock_layout::rva(Late::stock_list_return)) {late.reject();diagnose("list publication caller");return;}
            } else {
                // 276FA0 preserves arg2+13A0 on the stack before acquiring the record's result.
                uint64_t frustum{};
                if(!late.selected(list)) return;
                if(!read(context.rsp+0x70,&frustum,8)) {late.reject();diagnose("consumer frustum read");return;}
                if(frustum!=key.owner.viewport+Late::viewport_offset) return;
                if(returned!=base+stock_layout::rva(Late::stock_consumer_return)) {late.reject();diagnose("list consumer caller");return;}
            }
        }
        Late::List target{};
        if(late_list(base,list,stock,target)!=LateListState::Selected) {late.reject();diagnose("list contract");return;}
        if constexpr(Site==4) {
            // R12 is the viewport packet, RDX is the projection argument for
            // 5FCD40. Neither points at a primary-frustum copy destination.
            const bool dispatch=caller==Late::StockCaller::Dispatch;
            uint64_t record{};
            if(!stock || dispatch!=scope->in_late || target.prepare!=Late::derived_stock_prepare_rva ||
                (!dispatch && !read(list+0x258,&record,8))) {
                late.reject();diagnose("derived camera scope or record");return;
            }
            if(!late.derived_prepared(key,target,caller,context.r12,context.rdx,record,read)) {
                if(!late.missing_append() || !scope->returned_unmatched)
                    diagnose(dispatch ? "derived dispatch inputs" : "derived reprepare inputs");
            } else if(dispatch) ++o.derived_dispatches;
            else ++o.derived_reprepares;
        } else if constexpr(Site==0 || Site==3) {
            constexpr auto expected=Site==3 ? Late::alternate_stock_prepare_rva : Late::prepare_rva;
            if(target.workspace!=context.rsi || target.prepare!=expected || (Site==3 && !stock)) {
                late.reject();diagnose("copy scope or registers");return;
            }
            if(stock && caller==Late::StockCaller::Reprepare) {
                uint64_t record{};Late::Frustum source;
                if(!read(list+0x258,&record,8) || !read(context.rdx,&source,sizeof(source))) {
                    late.reject();diagnose("reprepare record or frustum read");return;
                }
                const auto* pending=late.pending_step();
                if(!late.stock_reprepared(key,target,context.rdx,context.rcx,record,source) &&
                    (!late.missing_append() || !scope->returned_unmatched))
                    diagnose(std::string("reprepare while waiting for ")+pending);
                return;
            }
            if(!scope->in_late) {late.reject();diagnose("dispatch copy outside original traversal");return;}
            if(const auto* eye=late.copy_source(key,target,context.rdx,context.rcx)) {
                if(stock) {
                    Late::Frustum source;
                    if(!read(context.rdx,&source,sizeof(source)) || std::memcmp(&source,eye,sizeof(source))!=0) {
                        late.reject();diagnose("primary frustum bytes");
                    }
                } else context.rdx=reinterpret_cast<uintptr_t>(eye);
            } else diagnose("copy sequence or addresses");
        } else {
            uint64_t record{};Late::Frustum bytes;
            const bool derived=stock && target.prepare==Late::derived_stock_prepare_rva;
            if(!read(list+0x258,&record,8) || !record ||
                (!derived && (target.workspace>UINT64_MAX-Late::workspace_offset ||
                 !read(target.workspace+Late::workspace_offset,&bytes,sizeof(bytes))))) {
                late.reject();diagnose("scratch record read");return;
            }
            if constexpr(Site==1) {
                if(!scope->in_late || context.r15!=record) {late.reject();diagnose("publication scope or registers");return;}
                if(derived) {
                    if(late.derived_published(key,target,record,read)) ++o.derived_publications;
                    else diagnose("derived publication camera or record");
                } else if(!late.published(key,target,record,bytes)) diagnose("publication sequence, record or bytes");
            } else {
                if(scope->in_late) {late.reject();diagnose("consumption scope");return;}
                if(derived) {
                    if(late.derived_consumed(key,target,record,read)) ++o.derived_consumers;
                    else diagnose("derived consumer camera or record");
                } else if(!late.consumed(key,target,record,bytes,stock)) diagnose("consumption sequence, record or bytes");
            }
        }
    });
}
uint64_t late_worker_scope(uint64_t frontend,uint64_t options) {
    auto& o=*active.load(std::memory_order_acquire);
    const auto caller=reinterpret_cast<uint64_t>(_ReturnAddress());
    auto* workers=current_workers;
    bool entered{};
    o.observe([&] {
        if(!workers || !workers->drain) return;
        const auto& expected=workers->drain->owner();
        const auto base=reinterpret_cast<uint64_t>(GetModuleHandleW(nullptr));
        if(caller!=base+stock_layout::rva(kLateWorkerReturn) || frontend!=expected.frontend || options!=workers->options) {
            workers->failed("late-caller");
            workers->drain->reject();return;
        }
        const auto actual=original_worker_owner(*workers->preparation,options,GetCurrentThreadId());
        if(workers->locked_main_return) {
            entered=actual && workers->late.untouched() && early_frame && !early_frame->eye_issued &&
                early_frame->eye_request && early_frame->eye_request->identifies_stock_worker(*workers->preparation,expected) &&
                workers->drain->begin_deferred_late_drop(*actual);
            if(!entered) {
                workers->failed("deferred-late-owner");
                workers->drain->reject();
            }
            return; // Always let Detroit run its late pass with no eye redirects.
        }
        if(actual && !actual->idle() && actual->busy_to_idle(expected) && workers->late.untouched() &&
            workers->preparation->state.applied_placement_eye && early_frame && !early_frame->eye_issued &&
            early_frame->eye_request && early_frame->eye_request->identifies_stock_worker(*workers->preparation,expected)) {
            // The engine owns this call. Never prepare or redirect the late
            // lists on a busy entry, even if the counters immediately clear.
            entered=workers->drain->begin_busy_late_drop(*actual);
            workers->busy_late_entry=entered;
            if(!entered) workers->failed("busy-late-order");
            return;
        }
        entered=workers->drain->begin_late(actual && *actual==expected);
        if(entered) prepare_late_eye(o,*workers,*actual,base);
        else workers->failed(!actual ? "late-unreadable" : *actual==expected ? "late-order" :
            actual->busy_to_idle(expected) ? "late-busy-unowned" : "late-owner");
    });
    if(entered) workers->in_late=true;
    // The engine still owns both lists and does the synchronous frustum copy
    // itself. Only the narrowly armed copy site can select different bytes.
    const auto result=o.hooks[kLateWorkerHook].call<uint64_t>(frontend,options);
    if(entered) workers->in_late=false;
    o.observe([&] {
        if(entered) worker_boundary(*workers,NativeCameraWorkerDrain::Boundary::LateVisibility);
    });
    return result;
}
uint64_t original_worker_scope(uint64_t frontend,uint64_t camera,uint64_t options) {
    auto& o=*active.load(std::memory_order_acquire);
    const auto tid=GetCurrentThreadId();
    OriginalWorkerScope scope;
    auto* previous=std::exchange(current_workers,&scope);
    struct Restore { OriginalWorkerScope* previous; ~Restore(){current_workers=previous;} } restore{previous};
    o.observe([&] {
        if(previous && previous->drain) {
            previous->failed("nested-worker");previous->drain->reject();previous->late.reject();
        }
        if(previous || !options || !early_frame || early_frame->thread!=tid || !early_frame->display_camera ||
            early_frame->identity.frontend!=frontend || early_frame->display_camera->camera!=camera) return;
        scope.preparation=o.preparations.primary(early_frame->identity,*early_frame->display_camera);
        if(!scope.preparation) return;
        scope.options=options;
        const auto owner=original_worker_owner(*scope.preparation,options,tid);
        scope.entry=owner;
        if(owner && owner->valid()) scope.drain=std::make_shared<NativeCameraWorkerDrain>(*owner);
        else ++o.original_worker_rejects;
    });
    NativeCameraFrameExit unwind(&scope,[](void* p) noexcept {
        auto& aborted=*static_cast<OriginalWorkerScope*>(p);
        aborted.late.reject();
        if(const auto& drain=aborted.drain) drain->reject();
    });
    const auto result=o.hooks[28].call<uint64_t>(frontend,camera,options);
    const auto closed=o.observe([&] {
        const bool placed=scope.preparation && scope.preparation->state.applied_placement_eye;
        if(!scope.drain) {
            if(!placed) return false;
            const auto after=original_worker_owner(*scope.preparation,options,tid);
            // With no drain the late hooks never ran. Do not manufacture
            // one: the only allowed recovery is to cancel the whole eye.
            if(scope.entry && after && scope.entry->busy_to_idle(*after) && !scope.late.active_key() &&
                early_frame && !early_frame->eye_issued && early_frame->eye_request &&
                early_frame->eye_request->identifies_stock_worker(*scope.preparation,*after)) {
                static std::atomic_uint reports{};
                if(reports++<5) log::write(log::Level::Info,"Stock eye: busy entry returned idle, dropped placement.");
                return true;
            }
            o.placement_quarantined=true;
            log::write(log::Level::Warning,std::string("Stock eye: quarantined before worker drain; entry=")+
                (!scope.entry ? "unavailable" : scope.entry->idle() ? "idle" : "busy")+
                " return="+(!after ? "unavailable" : after->idle() ? "idle" : "busy")+
                " fast="+std::to_string(scope.entry && scope.entry->fast));
            return false;
        }
        const auto owner=returned_worker(scope,"outer");
        const auto pending_boundary=scope.drain->pending_step();
        if(scope.cancel_late() && placed && owner && !scope.returned_unmatched &&
            early_frame && !early_frame->eye_issued && early_frame->eye_request &&
            early_frame->eye_request->discard_busy_late_stock(*scope.preparation,*scope.drain,*owner,scope.late)) {
            // No receipt or history advancement. Frame exit cancels the
            // reservation; the following frame must qualify independently.
            if(++o.busy_late_drops<=8 || scope.locked_late_return || scope.locked_main_return)
                log::write(log::Level::Info,std::string("Stock eye: ")+
                    (scope.locked_main_return ? "locked main return" : "busy late entry")+
                    " cancelled after idle append and outer returns. lateLocked="+std::to_string(scope.locked_late_return)+" frame="+
                    std::to_string(owner->cpu_frame)+" eye="+std::to_string(early_frame->eye_request->eye));
            return true;
        }
        // At a shot change the engine can consume its own valid visibility
        // records even though our packet attribution failed. The original
        // primary append and the outer worker must BOTH have returned idle.
        // Do not issue an eye, advance history, or clear a real quarantine.
        if(placed && owner && scope.returned_unmatched && early_frame && !early_frame->eye_issued &&
            early_frame->eye_request && early_frame->eye_request->discard_unmatched_stock(
                *scope.preparation,*scope.drain,*owner,scope.late)) {
            const StockVisibilityRun::Identity identity{owner->frontend,owner->viewport,owner->component,
                owner->scene,owner->visibility,scope.stock_table,owner->camera_lifetime};
            NativeVisibilityLists after;
            const auto base=reinterpret_cast<uint64_t>(GetModuleHandleW(nullptr));
            const bool resident=early_frame->eye_request->domain==CameraLeaseDomain::StockOpenXR &&
                after.collect(owner->visibility,true,read,[&](auto object,auto& list) {
                    return late_list(base,object,true,list);
                }) && stock_world.retains_after_drop(identity,owner->cpu_frame,after);
            if(++o.unmatched_stock_appends<=8)
                log::write(log::Level::Info,std::string("Stock eye: dropped unattributed append; retained=")+
                    std::to_string(resident)+" preflight="+std::to_string(stock_world.frame==owner->cpu_frame)+
                    " same_owner="+std::to_string(stock_world.owner==identity)+
                    " idle="+std::to_string(scope.idle_entries)+" after="+std::to_string(after.entries)+
                    " active="+std::to_string(after.count));
            if(!resident) stock_world={};
            return true;
        }
        if(owner && scope.drain->finish(*owner)) {
            ++o.original_worker_drains;
            if(!placed && !owner->fast && o.preflight_stock_visibility && !o.placement_quarantined &&
                early_frame && !early_frame->eligible && !early_frame->scheduled_pose && early_frame->inactive.valid()) {
                NativeVisibilityLists after;
                const auto base=reinterpret_cast<uint64_t>(GetModuleHandleW(nullptr));
                after.collect(owner->visibility,true,read,[&](auto object,auto& list) {
                    return late_list(base,object,true,list);
                });
                early_frame->inactive.observe(*scope.drain,after);
            }
            const auto* key=scope.late.active_key();
            if(key && early_frame && !early_frame->eye_issued && early_frame->eye_request && o.late_completed) {
                const bool stock=uses_stock_native_render(early_frame->eye_request->domain);
                const StockVisibilityRun::Identity identity{owner->frontend,owner->viewport,owner->component,
                    owner->scene,owner->visibility,scope.stock_table,owner->camera_lifetime};
                if(scope.idle_entries) {
                    NativeVisibilityLists check;
                    const auto base=reinterpret_cast<uint64_t>(GetModuleHandleW(nullptr));
                    if(!check.collect(owner->visibility,true,read,[&](auto object,auto& list) {
                        return late_list(base,object,true,list);
                    }) || check.entries!=scope.idle_entries ||
                        !(scope.retabled ? stock_world.retabled(identity,owner->cpu_frame,owner->worker,check)
                                          : stock_world.continues(identity,owner->cpu_frame,check))) {
                        stock_world={};
                        scope.late.reject();
                        // A table transition is a dropped pair, not evidence
                        // for a new camera. The normal worker has drained.
                        return true;
                    }
                }
                const auto* pending=scope.late.pending_step();
                if(!scope.late.finish(*key,true)) {
                    if(stock) log::write(log::Level::Info,std::string("Stock eye probe: worker returned while waiting for ")+pending+".");
                } else if(scope.retire_only) {
                    // No applied-eye receipt may escape a contended boundary.
                    // Frame exit revokes the placement without advancing history.
                    if(early_frame->eye_request->identifies_stock_worker(*scope.preparation,*owner)) {
                        scope.late.reject();
                        return true;
                    }
                } else if(const auto receipt=scope.late.issue(*scope.drain,scope.preparation)) {
                    early_frame->eye_issued=true;
                    const auto& request=*early_frame->eye_request;
                    if(request.matches(*receipt) && o.late_completed(request,*receipt)) {
                        if(request.domain==CameraLeaseDomain::StockOpenXR) {
                            if(!scope.idle_entries)
                                stock_window={owner->frontend,early_frame->identity.allocation,owner->scene,
                                    owner->visibility,owner->cpu_frame};
                            if(scope.retabled) {
                                static std::atomic_uint reports{};
                                if(reports++<12) log::write(log::Level::Info,
                                    "Stock eye: revalidated relocated inactive table after worker drain.");
                            }
                            stock_world.confirm(identity,owner->cpu_frame,owner->worker);
                        }
                        return true;
                    }
                    // A verified native drain can finish after the XR deadline.
                    // Drop that output, not the observer for all later frames.
                    if(request.domain==CameraLeaseDomain::StockOpenXR && request.lease && !request.lease->current() &&
                        request.identifies_placement(*receipt)) return true;
                    if(stock) log::write(log::Level::Info,"Stock eye probe: visibility receipt did not match the active request.");
                } else if(stock) log::write(log::Level::Info,"Stock eye probe: drained visibility did not match the retained preparation.");
            }
            if(placed && early_frame && !early_frame->eye_issued &&
                early_frame->eye_request && early_frame->eye_request->can_drop_unarmed_stock(
                    scope.unarmed,*scope.preparation,*scope.drain,scope.late)) {
                // No late hook ran. Frame exit cancels the unclaimed pair
                // through the usual clean-present drain, not the receipt path.
                static std::atomic_uint reports{};
                if(reports++<6) log::write(log::Level::Info,"Stock eye: unarmed visibility drained; dropping this placement.");
                return true;
            }
            if(placed) o.placement_quarantined=true;
            if(placed && scope.preparation->state.early_culling_input &&
                scope.preparation->state.early_culling_input->stock_render_view)
                log::write(log::Level::Warning,owner->fast ?
                    "Stock eye probe: fast visibility drained, but that branch has no late-eye receipt." :
                    "Stock eye probe: original visibility drained without an applied-eye receipt.");
            return true;
        }
        if(placed && !o.placement_quarantined.exchange(true))
            log::write(log::Level::Warning,std::string("Stock eye: worker did not drain; placement quarantined. owner=")+
                (!owner ? "unavailable" : *owner==scope.drain->owner() ? "unchanged" : "changed")+
                " unmatched="+std::to_string(scope.returned_unmatched)+
                " frame="+std::to_string(scope.drain->owner().cpu_frame)+
                " boundary="+(scope.failed_at ? scope.failed_at : pending_boundary)+
                " late="+scope.late.pending_step()+" busyEntry="+std::to_string(scope.busy_late_entry));
        ++o.original_worker_rejects;
        return false;
    });
    if(closed) unwind.dismiss();
    return result;
}
uint64_t camera_constructor(uint64_t camera) {
    auto& o = *active.load(std::memory_order_acquire);
    // Retire the address before construction, including a constructor that throws.
    o.observe([&] { o.preparations.retire_camera(camera); o.ownership.camera_destroyed(camera); });
    const auto result = o.hooks[22].call<uint64_t>(camera);
    o.observe([&] {
        uint64_t vtable{};
        const auto base = reinterpret_cast<uint64_t>(GetModuleHandleW(nullptr));
        if (result == camera && read(camera,&vtable,8) && vtable == base+stock_layout::rva(0x1da6468)) {
            o.ownership.camera_constructed(camera); ++o.camera_births;
        } else ++o.rejects;
    });
    return result;
}
uint64_t camera_destructor(uint64_t camera) {
    auto& o = *active.load(std::memory_order_acquire);
    o.observe([&] { o.preparations.retire_camera(camera); o.ownership.camera_destroyed(camera); ++o.camera_deaths; });
    return o.hooks[23].call<uint64_t>(camera);
}
uint64_t constructor(uint64_t frontend, uint64_t backend) {
    auto& o = *active.load(std::memory_order_acquire);
    const auto result = o.hooks[0].call<uint64_t>(frontend,backend);
    o.observe([&] { if (result == frontend) {
        o.preparations.retire_frontend(frontend);
        o.ownership.constructed(frontend,backend);
        std::scoped_lock lock(o.culling_mutex); o.culling.erase(frontend);
        if(const auto old=o.visibility.find(frontend);old!=o.visibility.end()) {
            if(!old->second->completed())old->second->reject();
            o.visibility.erase(old);
        }
        ++o.constructors;
    } else ++o.rejects; });
    return result;
}
uint64_t frame(uint64_t frontend, uint64_t cameras, uint64_t flags) {
    auto& o = *active.load(std::memory_order_acquire); const auto tid = GetCurrentThreadId();
    auto token = o.observe([&] { return o.ownership.begin_frame(frontend,tid); });
    o.observe([&] {
        std::scoped_lock lock(o.culling_mutex);
        if(const auto old=o.visibility.find(frontend);old!=o.visibility.end()) {
            if(!old->second->completed())old->second->reject();
            o.visibility.erase(old);
        }
        o.culling.erase(frontend);
    });
    auto early=o.observe([&]() -> std::optional<EarlyFrame> {
        uint32_t cpu_frame{};
        if (!token || !display_frame(frontend,cpu_frame)) {o.preparations.retire_frontend(frontend);return {};}
        const auto identity=o.ownership.preparation_identity(frontend,0,tid,cpu_frame);
        if (!identity || identity->frame_scope!=token) return {};
        const auto base=reinterpret_cast<uint64_t>(GetModuleHandleW(nullptr));
        const auto display=read_native_display_camera(base,frontend,cameras,read);
        CameraRenderPose pose{};
        // No native/resource lock is held across the runtime callback. Never
        // initialize a session here or sample again for a later S_PASS upload.
        StockInactiveProbe probe;
        const bool eligible=display && (!o.preflight_stock_visibility ||
            (o.stock_render_view && !o.placement_quarantined && stock_visibility_ready(o,base,*display,&probe)));
        stock_previous={};
        if(eligible) ++o.eligible_frames;
        const bool sampled=eligible && o.sample_pose && o.sample_pose(*identity,pose);
        const bool located=sampled && valid_camera_render_pose(pose);
        if (pose.schedule) {
            std::scoped_lock lock(o.schedule_mutex);o.pending_schedule=std::pair(*identity,pose);
        }
        const auto cancel=[&] {
            o.cancel(*identity,pose);
        };
        if (!located) cancel();
        bool begun{};
        try { begun=o.preparations.begin_frame(*identity,tid,located ? &pose : nullptr); }
        catch (...) {if (located) cancel();throw;}
        if (!begun) {if (located) cancel();return {};}
        ++o.early_frames; if (located) ++o.early_poses;
        if (located && pose.schedule) ++o.early_scheduled_poses;
        if(display) ++o.primary_display_frames;
        return EarlyFrame{*identity,tid,display,located && pose.schedule ? std::optional(pose) : std::nullopt,
            eligible,false,{},probe};
    });
    EarlyFrameScope scope(early ? &*early : nullptr);
    FrameFailureContext failure{o,frontend,token,tid,early ? &*early : nullptr};
    NativeCameraFrameExit on_unwind(&failure,abort_native_frame);
    auto result = o.hooks[1].call<uint64_t>(frontend,cameras,flags);
    o.observe([&] {
        bool closed{};
        if (early) {
            const auto primary=early->display_camera ? o.preparations.primary(early->identity,*early->display_camera) : nullptr;
            const bool ended=o.preparations.end_frame(early->identity,tid);
            closed=ended && !early->scheduled_pose;
            if (!ended) ++o.rejects;
            // Preparing mono source values does not claim an XR frame. Keep
            // this exact reservation only if the live stream accepted the
            // same preparation; otherwise UI-only Present needs it closed.
            if (early->scheduled_pose && (!ended || !primary || !primary->pose || !primary->state.early_culling_input ||
                !same_camera_render_pose(*primary->pose,*early->scheduled_pose) ||
                !o.pose_claimed || !o.pose_claimed(primary)) && o.cancel_pose) {
                o.cancel(early->identity,*early->scheduled_pose);
            } else if(o.survey_display && ended && early->scheduled_pose && primary && primary->pose &&
                      primary->state.applied_placement_eye && primary->state.stock_bank &&
                      primary->state.early_culling_input && primary->state.early_culling_input->stock_render_view) {
                std::scoped_lock lock(o.applied_mutex);
                o.applied={primary->source,primary->pose->schedule,*primary->state.applied_placement_eye,tid,
                    primary->state.early_culling_input->stock_render_view->authored};
            }
        }
        if (!o.ownership.end_frame(frontend,token,tid)) ++o.rejects;
        else if(closed) {
            if(early->inactive.witnessed) stock_previous=early->inactive;
            if(o.missed_tick) o.missed_tick(early->identity,early->eligible);
        }
        o.report();
    });
    on_unwind.dismiss();
    return result;
}
struct PreparationCallScope {
    NativeCameraPreparationCall call;
    NativeCameraPreparations::Ticket ticket;
    std::optional<NativeDisplayCamera> display;
    std::shared_ptr<const NativeCameraCullingInput> early_culling_input;
    std::optional<std::array<stereo::Matrix4,6>> render_sources_before_culling;
    std::optional<StockNativeRenderView> stock_render_view;
    const char* cull_stage{"entry"};
    std::optional<StockRenderBank> stock_bank;
    std::optional<std::array<stereo::Matrix4,2>> culling_builder_matrices;
    NativeEyePlacement eye_placement;
    std::optional<std::array<stereo::Matrix4,2>> applied_render_projections;
    bool eye_published{};
    uint8_t history_reset_before{};
    PreparationCallScope* previous;
    static thread_local PreparationCallScope* current;
    PreparationCallScope(uint64_t camera,uint64_t settings,uint64_t thread)
        : call(camera,settings,thread),previous(std::exchange(current,this)) {}
    ~PreparationCallScope() {current=previous;}
};
thread_local PreparationCallScope* PreparationCallScope::current{};

bool normal_primary_options(uint64_t base,uint64_t options) {
    // +111 is assigned AFTER preparation, so read its original inputs.
    uint8_t forced{},first{},second{};uint64_t display_flags{},scene_flags{},ptr{};
    return read(options+0x95,&forced,1) && !forced &&
        read(base+stock_layout::rva(0x2a1b0b8),&display_flags,8) && display_flags &&
        read(display_flags+0xf0,&ptr,8) && ptr && read(ptr+0x69,&first,1) && !(first&1) &&
        read(base+stock_layout::rva(0x2a1b090),&scene_flags,8) && scene_flags &&
        read(scene_flags+0x50,&ptr,8) && ptr && read(ptr+0x358,&second,1) && !(second&1);
}

void stock_render_view_return(SafetyHookContext& context) {
    auto* scope=PreparationCallScope::current;
    if(!scope || scope->previous || scope->stock_render_view || !early_frame || !early_frame->scheduled_pose) return;
    auto& o=*active.load(std::memory_order_acquire);
    o.observe([&] {
        if(!o.stock_render_view || o.placement_quarantined || !scope->ticket.sequence || !scope->display ||
            scope->history_reset_before>1 || (scope->history_reset_before && !o.preflight_stock_visibility) ||
            early_frame->eye_issued || early_frame->eye_request || uint32_t(context.r12)!=0) return;
        const auto camera=context.rdi, component=context.r14, options=context.r13;
        const auto tid=GetCurrentThreadId();
        const auto base=reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
        const auto& id=scope->ticket.source;
        uint8_t stereo{}, custom{}, orthographic{};uint32_t frame{}, flags{}, previous_cell{};
        if(!scope->call.render_boundary(camera,options,component,tid) ||
            !scope->display->matches(id.frontend,camera,id.cpu_frame) || scope->display->component!=component ||
            scope->ticket.thread!=tid || early_frame->thread!=tid || id.frame_scope!=early_frame->identity.frame_scope ||
            !display_frame(id.frontend,frame) || frame!=id.cpu_frame ||
            o.ownership.preparation_identity(id.frontend,camera,tid,frame)!=id ||
            read_native_display_camera(base,id.frontend,scope->display->frame_cameras,read)!=scope->display ||
            !read(camera+0x27d9,&stereo,1) || stereo || !read(options+0x83,&custom,1) || custom ||
            !read(component+0x450,&orthographic,1) || orthographic ||
            !normal_primary_options(base,options) ||
            (o.preflight_stock_visibility && !stock_visibility_ready(o,base,*scope->display)) ||
            !read(camera+0x1a58,&flags,4) || (flags&0x20020) ||
            !read(camera+0x1a6c,&previous_cell,4) || previous_cell>=frame) return;
        stereo::Matrix4 authored;
        if(!read(component+0x340,authored.data(),sizeof(authored))) return;
        auto& pose=*early_frame->scheduled_pose;
        const auto previous=pose;
        std::optional<CameraRenderLease> restart;
        const auto turn=o.stock_render_view(id,pose,authored,scope->history_reset_before,restart);
        if(pose.schedule!=previous.schedule) {
            // This must precede even the first native view write. A failed
            // rebind is cancelled with the NEW schedule on frame exit.
            bool owned{};
            {
                std::lock_guard lock(o.schedule_mutex);
                if(o.pending_schedule && o.pending_schedule->first==early_frame->identity &&
                    same_camera_render_pose(o.pending_schedule->second,previous)) {
                    o.pending_schedule->second=pose;
                    owned=true;
                }
            }
            if(!owned || !turn || turn->eye!=0 || !restart ||
                !o.preparations.restart_stock_pose(scope->ticket,previous,pose,*restart)) {
                o.cancel(early_frame->identity,pose);
                return;
            }
        }
        if(!turn || turn->authored!=authored || !turn->matches(pose)) return;
        if(turn->authored!=turn->applied) {
            stereo::Matrix4 stored;
            if(!write_eye_field(component+0x340,turn->applied.data(),sizeof(stored)) ||
                !read(component+0x340,stored.data(),sizeof(stored)) || stored!=turn->applied) {
                if(!write_eye_field(component+0x340,authored.data(),sizeof(authored))) o.placement_quarantined=true;
                return;
            }
        }
        scope->stock_render_view=*turn;
        if(turn->units_per_meter==0)
            log::write(log::Level::Info,"Stock eye probe: selected view at the original render-matrix return.");
    });
}

void retire_unpaired_stock_view(Observer& o,PreparationCallScope& scope,uint64_t camera,uint64_t component) {
    if(!scope.stock_render_view || scope.eye_published) return;
    const auto turn=*std::exchange(scope.stock_render_view,std::nullopt);
    if(turn.authored!=turn.applied) {
        const auto restore_if_owned=[&](uint64_t address) {
            stereo::Matrix4 current, restored;
            return read(address,current.data(),sizeof(current)) &&
                (current!=turn.applied || (write_eye_field(address,turn.authored.data(),sizeof(current)) &&
                    read(address,restored.data(),sizeof(restored)) && restored==turn.authored));
        };
        const bool current=restore_if_owned(camera+NativeCameraPreparedState::camera_offsets[4]);
        const bool previous=restore_if_owned(camera+NativeCameraPreparedState::camera_offsets[5]);
        const bool component_view=restore_if_owned(component+0x340);
        if(!current || !previous || !component_view) o.placement_quarantined=true;
    }
    if(scope.render_sources_before_culling)
        for(const auto index:{4u,5u}) if((*scope.render_sources_before_culling)[index]==turn.applied)
            (*scope.render_sources_before_culling)[index]=turn.authored;
    scope.early_culling_input.reset();
    // A retired camera does not own an XR frame. Join it to a bounded
    // delivery incident by tick and schedule, not by the time of the warning.
    const auto schedule=early_frame && early_frame->scheduled_pose ? early_frame->scheduled_pose->schedule : 0;
    log::write(log::Level::Warning,"Stock eye probe: render view not paired with early culling; retired before packet publication. tick="+
        std::to_string(scope.ticket.source.cpu_frame)+" schedule="+std::to_string(schedule)+
        " eye="+std::to_string(turn.eye)+" history="+std::to_string(scope.history_reset_before)+
        " stage="+scope.cull_stage);
}
void apply_primary_eye(Observer& o, PreparationCallScope& scope, uint64_t base) {
    if(!early_frame || early_frame->eye_issued || early_frame->eye_request ||
        !early_frame->scheduled_pose || !scope.early_culling_input || scope.previous ||
        !o.early_eye || o.placement_quarantined) return;
    scope.cull_stage="primary";
    const auto& i=*scope.early_culling_input;
    uint32_t previous_cell{},flags{};
    if(!normal_primary_options(base,i.settings) ||
        !read(i.source.camera+0x1a6c,&previous_cell,4) || previous_cell>=i.source.cpu_frame ||
        !read(i.source.camera+0x1a58,&flags,4) || (flags&0x20020)) return;
    scope.cull_stage="lease";
    auto request=o.early_eye(i);
    if(!i.pose || !same_camera_render_pose(*early_frame->scheduled_pose,*i.pose) || !request.matches(i)) return;
    scope.cull_stage="math";
    NativeCullingScratch scratch;NativeCullingScratch::Call call;
    if(!request.plan->prepare_math(request.eye,scratch) || !scratch.begin(i.unused_first,call)) return;
    o.hooks[26].call<uint64_t>(call.unused_first,call.settings,call.component,call.primary_frustum,
        call.aspect,call.vertical_fov,call.native_stereo,call.alternate);
    uint32_t frame{};
    if(!scratch.complete() || read_native_camera_math_environment(base,read)!=i.environment || !normal_primary_options(base,i.settings) ||
        !display_frame(i.source.frontend,frame) || frame!=i.source.cpu_frame ||
        o.ownership.preparation_identity(i.source.frontend,i.source.camera,i.thread,frame)!=i.source ||
        !request.lease->current()) return;
    scope.cull_stage="bank";
    const auto& selected=request.plan->family()->eyes[request.eye];
    if((request.domain==CameraLeaseDomain::StockOpenXR)!=request.stock_bank.has_value()) return;
    if(request.stock_bank && (scope.render_sources_before_culling!=request.stock_bank->before ||
        request.stock_bank->after[0]!=selected.unjittered_projection ||
        request.stock_bank->after[1]!=selected.projection)) return;
    scope.cull_stage="publish";
    scope.eye_published=scope.eye_placement.publish({i.source.camera,i.component,i.settings,i.thread,i.preparation,
        i.pose->sequence,i.pose->schedule,i.source.cpu_frame,request.eye},scratch,read,write_eye_field,
        request.stock_bank ? &*request.stock_bank : nullptr);
    if(scope.eye_published) {
        scope.stock_bank=request.stock_bank;
        scope.applied_render_projections=std::array{selected.projection,selected.unjittered_projection};
        early_frame->eye_request.emplace(std::move(request));
    }
    if(scope.eye_placement.restoration_failed()) o.placement_quarantined=true;
}

template<bool Cell> void primary_eye_world_return(SafetyHookContext& context) {
    auto* scope=PreparationCallScope::current;
    if(!scope || !scope->eye_published) return;
    auto& o=*active.load(std::memory_order_acquire);
    o.observe([&] {
        const auto* key=scope->eye_placement.active();
        if(!key) return;
        const auto component=Cell ? context.rsi : context.rdi;
        const auto settings=Cell ? context.rdi : context.rbp;
        if(key->camera!=context.rbx || key->component!=component || key->settings!=settings ||
            key->thread!=GetCurrentThreadId()) {scope->eye_placement.reject();return;}
        if constexpr(Cell) {
            if(const auto* world=scope->eye_placement.cell(*key,context.rsp,context.rax))
                context.rax=reinterpret_cast<uintptr_t>(world);
        } else {
            scope->eye_placement.bounds(*key,context.rsp,context.rax,read,write_eye_field);
        }
    });
}

uint64_t camera_prepare(uint64_t camera, uint64_t settings, uint64_t component, uint8_t mode) {
    auto& o=*active.load(std::memory_order_acquire);
    auto* scope=PreparationCallScope::current;
    o.observe([&] {
        if(!scope || !scope->call.enter(camera,settings,component,GetCurrentThreadId(),mode))
            o.preparations.retire_camera(camera);
    });
    const auto result=o.hooks[24].call<uint64_t>(camera,settings,component,mode);
    o.observe([&] {
        if(scope && !scope->call.returned(camera,settings,component,GetCurrentThreadId()))
            o.preparations.retire_camera(camera);
    });
    return result;
}

uint64_t camera_prepare_culling(uint64_t unused_first,uint64_t settings,uint64_t component,uint64_t frustum,
    float aspect,float fov,uint8_t native_stereo,uint8_t alternate) {
    auto& o=*active.load(std::memory_order_acquire);
    auto* scope=PreparationCallScope::current;
    const auto tid=GetCurrentThreadId();
    const auto caller=reinterpret_cast<uint64_t>(_ReturnAddress());
    const auto base=reinterpret_cast<uint64_t>(GetModuleHandleW(nullptr));
    const auto entered=o.observe([&] {
        // RCX is not the camera. The exact original MONO caller plus the
        // active outer/inner scope owns that identity, not a volatile register.
        if(!scope || caller!=base+stock_layout::rva(0x16b829) ||
            !scope->call.enter_culling(unused_first,settings,component,tid,native_stereo,alternate)) return false;
        const auto camera=scope->call.camera();
        if(!std::isfinite(aspect) || aspect<=0 || !std::isfinite(fov) || fov<=0 ||
            (frustum && frustum!=camera+0x13a0)) return false;
        std::array<stereo::Matrix4,6> sources{};
        for(size_t n{};n<sources.size();++n)
            if(!read(camera+NativeCameraPreparedState::camera_offsets[n],sources[n].data(),64)) return false;
        scope->render_sources_before_culling=sources;
        scope->cull_stage="identity";
        // Capture only the already reserved primary camera, BEFORE any native
        // culling outputs overwrite this component. No pose lookup or engine
        // call is added. Unsupported/diagnostic runs keep the old observer path.
        if (scope->ticket.sequence && scope->display && early_frame && early_frame->thread==tid &&
            early_frame->scheduled_pose && scope->ticket.source.camera==camera &&
            scope->ticket.thread==tid && scope->display->component==component &&
            scope->display->matches(scope->ticket.source.frontend,camera,scope->ticket.source.cpu_frame)) {
            const auto base=reinterpret_cast<uint64_t>(GetModuleHandleW(nullptr));
            const auto environment=read_native_camera_math_environment(base,read);
            if (!environment) {scope->cull_stage="environment";++o.early_culling_environment_rejects;return true;}
            NativeCameraCullingInput input;
            input.source=scope->ticket.source;input.preparation=scope->ticket.sequence;input.thread=tid;
            input.component=component;input.settings=settings;input.primary_frustum=frustum;input.display=*scope->display;
            input.unused_first=unused_first;
            input.culling_return=caller;
            input.pose=std::make_shared<const CameraRenderPose>(*early_frame->scheduled_pose);
            input.renderer_sources=sources;input.original_aspect=aspect;input.original_vertical_fov=fov;
            if(scope->stock_render_view) {
                if(sources[4]!=scope->stock_render_view->applied) {scope->cull_stage="view";return true;}
                input.stock_render_view=scope->stock_render_view;
                input.renderer_sources[4]=scope->stock_render_view->authored;
            }
            input.native_stereo=native_stereo;input.alternate=alternate;
            input.history_reset_before=scope->history_reset_before;
            input.environment=*environment;input.component_far_override=environment->component_far_override;
            scope->cull_stage="input";
            if (read(component,input.component_bytes.data(),input.component_bytes.size()) &&
                read(settings,input.settings_bytes.data(),input.settings_bytes.size()) &&
                valid_native_culling_input(input)) {
                scope->early_culling_input=std::make_shared<const NativeCameraCullingInput>(std::move(input));
                scope->cull_stage="revalidate";
            }
        }
        return true;
    });
    // Fifth/sixth arguments are scalar floats in the original stack slots.
    // Both original callers overwrite RAX/XMM0 after the call; no hidden result.
    const auto result=o.hooks[26].call<uint64_t>(unused_first,settings,component,frustum,aspect,fov,native_stereo,alternate);
    o.observe([&] {
        if(!entered || !scope->call.returned_culling(unused_first,settings,component,GetCurrentThreadId())) return;
        if (scope->early_culling_input) {
            const auto base=reinterpret_cast<uint64_t>(GetModuleHandleW(nullptr));
            const auto environment_after=read_native_camera_math_environment(base,read);
            std::array<std::byte,NativeCullingScratch::settings_size> after{};
            std::array<std::byte,10> near_fields{};
            const auto& input=*scope->early_culling_input;
            if (!environment_after || *environment_after!=input.environment) {
                ++o.early_culling_environment_rejects;
                scope->early_culling_input.reset();
            } else if (!read(settings,after.data(),after.size()) || after!=input.settings_bytes ||
                !read(component+0x192,near_fields.data(),near_fields.size()) ||
                !std::equal(near_fields.begin(),near_fields.end(),input.component_bytes.begin()+0x192))
                scope->early_culling_input.reset();
        }
        apply_primary_eye(o,*scope,base);
        retire_unpaired_stock_view(o,*scope,scope->call.camera(),component);
        std::array<stereo::Matrix4,2> matrices{};
        if(read(component+0x340,matrices[0].data(),64) && read(component+0x300,matrices[1].data(),64))
            scope->culling_builder_matrices=matrices;
    });
    return result;
}

uint64_t camera_prepare_full(uint64_t camera, uint64_t settings, uint32_t requested_frame, uint8_t requested_stereo) {
    auto& o=*active.load(std::memory_order_acquire);
    const auto tid=GetCurrentThreadId();
    uint8_t reset_before{};
    std::optional<NativeDisplayCamera> display_before;
    auto ticket=o.observe([&] {
        uint32_t cpu_frame{}; uint64_t vtable{};
        const auto base=reinterpret_cast<uint64_t>(GetModuleHandleW(nullptr));
        if (!early_frame || early_frame->thread!=tid || !settings || requested_stereo ||
            !display_frame(early_frame->identity.frontend,cpu_frame) || cpu_frame!=early_frame->identity.cpu_frame ||
            requested_frame!=cpu_frame ||
            !read(camera,&vtable,8) || vtable!=base+stock_layout::rva(0x1da6468) ||
            !read(camera+0x27d8,&reset_before,1)) {
            o.preparations.retire_camera(camera); return NativeCameraPreparations::Ticket{};
        }
        const auto identity=o.ownership.preparation_identity(early_frame->identity.frontend,camera,tid,cpu_frame);
        if (!identity) {o.preparations.retire_camera(camera);return NativeCameraPreparations::Ticket{};}
        if(early_frame->display_camera && early_frame->display_camera->camera==camera) {
            const auto current=read_native_display_camera(base,identity->frontend,early_frame->display_camera->frame_cameras,read);
            if(current==early_frame->display_camera) display_before=current;
        }
        return o.preparations.begin_camera(*identity,tid);
    });
    PreparationCallScope scope(ticket.sequence ? camera : 0,settings,tid);
    scope.ticket=ticket;scope.display=display_before;scope.history_reset_before=reset_before;
    const auto result=o.hooks[25].call<uint64_t>(camera,settings,requested_frame,requested_stereo);
    o.observe([&] {
        if (!ticket.sequence) return;
        const auto completed_component=scope.call.component();
        if(scope.stock_render_view && !scope.eye_published && scope.display)
            retire_unpaired_stock_view(o,scope,camera,scope.display->component);
        if(scope.eye_published && !scope.eye_placement.complete()) {
            o.placement_quarantined=true;
            log::write(log::Level::Warning,"Stock eye: quarantined incomplete bounds/cell placement.");
            o.preparations.retire_camera(camera);++o.rejects;return;
        }
        if (!completed_component || !scope.call.culling_complete() || !scope.render_sources_before_culling ||
            !scope.culling_builder_matrices) {
            o.preparations.retire_camera(camera);++o.rejects;return;
        }
        const auto component=*completed_component;
        uint32_t cpu_frame{}, prepared_frame{}; uint64_t vtable{};
        const auto base=reinterpret_cast<uint64_t>(GetModuleHandleW(nullptr));
        NativeCameraPreparedState state; state.component=component; state.settings=settings; state.history_reset_before=reset_before;
        state.render_sources_before_culling=scope.render_sources_before_culling;
        state.culling_builder_matrices=scope.culling_builder_matrices;
        state.early_culling_input=scope.early_culling_input;
        if(scope.eye_placement.complete()) {
            state.applied_placement_eye=scope.eye_placement.active()->eye;
            state.applied_render_projections=scope.applied_render_projections;
            state.stock_bank=scope.stock_bank;
        }
        bool valid=GetCurrentThreadId()==tid && display_frame(ticket.source.frontend,cpu_frame) && cpu_frame==ticket.source.cpu_frame &&
            read(camera+0x27f4,&prepared_frame,4) && prepared_frame==requested_frame &&
            o.ownership.preparation_identity(ticket.source.frontend,camera,tid,cpu_frame)==ticket.source &&
            read(camera,&vtable,8) && vtable==base+stock_layout::rva(0x1da6468);
        if (state.early_culling_input) {
            const auto environment=read_native_camera_math_environment(base,read);
            const bool same=environment && *environment==state.early_culling_input->environment;
            if (!same) ++o.early_culling_environment_rejects;
            valid=valid && same;
        }
        for (size_t n{};valid && n<state.packet_sources.size();++n)
            valid=read(camera+state.camera_offsets[n],state.packet_sources[n].data(),64);
        valid=valid && state.rendering_sources_verified();
        valid=valid && read(camera+0x16f0,state.native_view.data(),64) &&
            read(camera+0x1730,state.native_projection.data(),64) &&
            read(component+0x300,state.component_projection.data(),64) &&
            read(component+0x410,state.alternate_projection.data(),64) &&
            read(component+0x470,state.component_frustum.data(),sizeof(state.component_frustum)) &&
            read(camera+0x13a0,state.primary_frustum.data(),sizeof(state.primary_frustum)) &&
            read(camera+0x27d9,&state.native_stereo,1) && read(camera+0x27d8,&state.history_reset,1);
        valid=valid && state.culling_matrices_published();
        if(valid && display_before) {
            const auto current=read_native_display_camera(base,ticket.source.frontend,display_before->frame_cameras,read);
            if(current==display_before && current->component==component) state.display_camera=current;
        }
        if (valid && o.preparations.complete(ticket,state)) {
            ++o.prepared_cameras;
            if(state.display_camera) ++o.primary_display_preparations;
            if(state.early_culling_input) ++o.early_culling_inputs;
        }
        else {
            if(scope.eye_published) {
                o.placement_quarantined=true;
                log::write(log::Level::Warning,"Stock eye: quarantined unverified camera preparation.");
            }
            o.preparations.retire_camera(camera); ++o.rejects;
        }
    });
    return result;
}
uint64_t selection(uint64_t frontend, uint64_t camera) {
    auto& o = *active.load(std::memory_order_acquire); const auto tid = GetCurrentThreadId();
    auto token = o.observe([&] { return o.ownership.begin_selection(frontend,camera,tid); });
    auto result = o.hooks[2].call<uint64_t>(frontend,camera);
    o.observe([&] { uint64_t selected{};
        if (!read(frontend+0x18,&selected,sizeof(selected)) || selected != camera ||
            !o.ownership.end_selection(frontend,token,selected,tid)) ++o.rejects;
    });
    return result;
}
uint64_t build(uint64_t packet, uint64_t frontend) {
    auto& o = *active.load(std::memory_order_acquire); const auto tid = GetCurrentThreadId();
    auto token = o.observe([&] { return o.ownership.begin_build(frontend,packet,tid); });
    auto result = o.hooks[3].call<uint64_t>(packet,frontend);
    o.observe([&] { Bytes bytes;
        if (!read(packet,bytes.data(),bytes.size())) {++o.rejects;return;}
        const auto prepared=o.preparations.match(token.identity,bytes);
        std::shared_ptr<const NativeCameraVisibility> visibility;
        {
            std::scoped_lock lock(o.culling_mutex);
            if(const auto at=o.visibility.find(frontend);at!=o.visibility.end())visibility=at->second;
        }
        const auto owned=o.ownership.end_build(token,tid,bytes,prepared,std::move(visibility));
        if (owned) {++o.builds; if (owned->preparation) ++o.prepared_packets;}
        else ++o.rejects;
    });
    return result;
}
NativeCameraOwnership::Copy begin_packet_copy(Observer& o,uint64_t destination,uint64_t source) noexcept {
    return o.observe([&] { Bytes bytes;
        if (!read(source,bytes.data(),bytes.size())) { o.ownership.forget_packet(destination); return NativeCameraOwnership::Copy{}; }
        return o.ownership.begin_copy(source,destination,bytes);
    });
}
void finish_packet_copy(Observer& o,const NativeCameraOwnership::Copy& token,bool returned) noexcept {
    o.observe([&] { Bytes after,bytes;
        if (returned && token.token && read(token.source,after.data(),after.size()) &&
            read(token.destination,bytes.data(),bytes.size()) &&
            o.ownership.end_copy(token,after,bytes,true)) ++o.copies;
        else ++o.rejects;
    });
}
uint64_t copy_fields(uint64_t destination,uint64_t source) {
    auto& o = *active.load(std::memory_order_acquire);
    auto token=begin_packet_copy(o,destination,source);
    const auto result=o.hooks[4].call<uint64_t>(destination,source);
    finish_packet_copy(o,token,result==destination);
    return result;
}
// The pinned leaf at +2d0530 preserves R10 even though the x64 ABI doesn't
// require it. +2cc9ac dereferences that value immediately on return. Observe
// both ends in place; a C++ wrapper around the copy loses the caller's state.
constexpr size_t kLeafCopy=5;
struct LeafCopy {
    NativeCameraOwnership::Copy token;
    uint64_t stack{},r10{},caller{};
};
thread_local LeafCopy leaf_copy;
void packet_copy_begin(SafetyHookContext& context) noexcept {
    auto& o=*active.load(std::memory_order_acquire);
    leaf_copy={begin_packet_copy(o,context.rcx,context.rdx),context.rsp,context.r10};
    read(context.rsp,&leaf_copy.caller,sizeof(leaf_copy.caller));
}
void packet_copy_end(SafetyHookContext& context) noexcept {
    auto& o=*active.load(std::memory_order_acquire);
    auto entry=std::exchange(leaf_copy,LeafCopy{});
    // Only push rbp adjusts RSP in this non-recursive, straight-line copy.
    const bool paired=entry.stack==context.rsp+8 && context.rbp==context.rsp &&
        context.rax==context.rcx && entry.r10==context.r10;
    if(entry.caller==o.packet_copy_return && o.packet_return_checks.fetch_add(1,std::memory_order_relaxed)<3)
        o.observe([&]{log::write(log::Level::Info,!paired ? "Native packet copy +2cc9ac: context mismatch" :
            entry.r10 ? "Native packet copy +2cc9ac: paired, nonzero R10 preserved" :
            "Native packet copy +2cc9ac: paired, R10 null on entry");});
    finish_packet_copy(o,entry.token,paired && entry.token.source==context.rdx && entry.token.destination==context.rcx);
}
void reject_visibility_return(void* context) noexcept {
    try {
        const auto& owner=*static_cast<std::shared_ptr<NativeCameraVisibility>*>(context);
        if(owner)owner->reject();
    } catch(...) {}
}
template<size_t Hook, NativeCullingSnapshot::Path Path>
uint64_t observe_cull(uint64_t frontend,uint64_t options) {
    auto& o=*active.load(std::memory_order_acquire);const auto tid=GetCurrentThreadId();
    std::optional<NativeCullingSnapshot> preceding;
    std::shared_ptr<NativeCameraVisibility> visibility;
    o.observe([&] {
        std::scoped_lock lock(o.culling_mutex);
        if(const auto at=o.visibility.find(frontend);at!=o.visibility.end()) {
            if constexpr (Path==NativeCullingSnapshot::Path::MainVisibility) visibility=at->second;
            else {
                if(!at->second->completed())at->second->reject();
                o.visibility.erase(at);
            }
        }
        const auto old=o.culling.find(frontend);
        if (old!=o.culling.end()) {
            if constexpr (Path==NativeCullingSnapshot::Path::MainVisibility) preceding=old->second;
            o.culling.erase(old);
        }
    });
    NativeCameraFrameExit on_unwind(&visibility,reject_visibility_return);
    auto captured=o.observe([&]() -> std::optional<NativeCullingSnapshot> {
        auto selection=o.ownership.selected(frontend,tid);
        if(!selection) return {};
        NativeCullingSnapshot s;s.selection=*selection;s.path=Path;s.settings=options;
        uint64_t component{},display{};uint32_t camera_flags{};uint8_t alternate{};
        const auto base=reinterpret_cast<uint64_t>(GetModuleHandleW(nullptr));
        if(!read(frontend+0x10,&component,8) || !component ||
            !read(base+stock_layout::rva(0x2a10158),&display,8) || !display ||
            !read(display+0x1638,&s.selection.cpu_frame,4) ||
            !read(component+0x470,s.component_frustum.data(),sizeof(s.component_frustum)) ||
            !read(selection->camera+0x13a0,s.primary_frustum.data(),sizeof(s.primary_frustum)) ||
            !read(selection->camera+0x16f0,s.native_view.data(),64) ||
            !read(selection->camera+0x1730,s.native_projection.data(),64) ||
            !read(selection->camera+0x27d8,&s.history_reset_signal,sizeof(s.history_reset_signal)) ||
            !read(selection->camera+0x27d9,&s.native_stereo,1) ||
            !read(selection->camera+0x1a58,&camera_flags,4) ||
            !read(options+0x394,&alternate,1) || !read(options+0x3ae,&s.culling_enabled,1) ||
            !read(options+0x111,&s.fast_path,1) ||
            !read(options+0x1208,&s.previsibility_render_pv,sizeof(s.previsibility_render_pv))) return {};
        s.component=component;
        s.alternate_culling_path=(camera_flags & 0x20)!=0 || alternate!=0;
        const auto prepared=o.preparations.find(s.selection);
        if (prepared && component==prepared->state.component &&
            s.native_view==prepared->state.native_view && s.native_projection==prepared->state.native_projection &&
            s.component_frustum==prepared->state.component_frustum && s.primary_frustum==prepared->state.primary_frustum &&
            s.native_stereo==prepared->state.native_stereo && s.history_reset_signal==prepared->state.history_reset)
            s.preparation=prepared;
        return s;
    });
    const auto result=o.hooks[Hook].template call<uint64_t>(frontend,options);
    o.observe([&] {
        auto current=o.ownership.selected(frontend,tid);
        if(!captured || !current) return;
        auto original=captured->selection;original.cpu_frame=0;
        if(*current!=original) { ++o.rejects; return; }
        // A normal wrapper return is only original-call provenance. Preserve
        // that distinction and reject a camera/frame whose data changed inside
        // the call; neither path issues an applied-private/worker receipt here.
        uint32_t frame_after{};uint64_t component_after{};
        uint32_t camera_flags_after{},render_pv_after{};
        uint8_t stereo_after{},reset_after{},alternate_after{},enabled_after{},fast_after{};
        std::array<float,60> component_frustum{},primary_frustum{};
        std::array<float,16> view{},projection{};
        if (!display_frame(frontend,frame_after) || frame_after!=captured->selection.cpu_frame ||
            !read(frontend+0x10,&component_after,8) || component_after!=captured->component ||
            !read(component_after+0x470,component_frustum.data(),sizeof(component_frustum)) || component_frustum!=captured->component_frustum ||
            !read(current->camera+0x13a0,primary_frustum.data(),sizeof(primary_frustum)) || primary_frustum!=captured->primary_frustum ||
            !read(current->camera+0x16f0,view.data(),64) || view!=captured->native_view ||
            !read(current->camera+0x1730,projection.data(),64) || projection!=captured->native_projection ||
            !read(current->camera+0x27d8,&reset_after,1) || reset_after!=captured->history_reset_signal ||
            !read(current->camera+0x27d9,&stereo_after,1) || stereo_after!=captured->native_stereo ||
            !read(current->camera+0x1a58,&camera_flags_after,4) || !read(options+0x394,&alternate_after,1) ||
            (((camera_flags_after&0x20)!=0 || alternate_after!=0)!=captured->alternate_culling_path) ||
            !read(options+0x3ae,&enabled_after,1) || enabled_after!=captured->culling_enabled ||
            !read(options+0x111,&fast_after,1) || fast_after!=captured->fast_path ||
            !read(options+0x1208,&render_pv_after,sizeof(render_pv_after)) || render_pv_after!=captured->previsibility_render_pv) {
            ++o.rejects;return;
        }
        std::scoped_lock lock(o.culling_mutex);
        if((!o.culling.contains(frontend) && o.culling.size()>=64) || o.culling_sequence==UINT64_MAX) {
            o.ownership.invalidate(); return;
        }
        if constexpr (Path==NativeCullingSnapshot::Path::MainVisibility) {
            if (captured->preparation && preceding && preceding->path==NativeCullingSnapshot::Path::PreVisibility &&
                preceding->selection==captured->selection && preceding->component==captured->component &&
                preceding->settings==options && preceding->preparation==captured->preparation)
                captured->preceding_previsibility=preceding->sequence;
        }
        captured->sequence=++o.culling_sequence;o.culling[frontend]=*captured;
        auto* workers=current_workers;
        if(!workers || !workers->drain || workers->preparation!=captured->preparation || workers->options!=options)
            workers=nullptr;
        if(workers && captured->alternate_culling_path) {
            workers->failed("alternate-cull");
            workers->drain->reject();workers=nullptr;
        }
        if constexpr (Path==NativeCullingSnapshot::Path::PreVisibility) {
            if(workers && !worker_boundary(*workers,NativeCameraWorkerDrain::Boundary::PreVisibility)) workers=nullptr;
            if(auto owner=NativeCameraVisibility::begin(*captured,workers ? workers->drain : nullptr))
                o.visibility[frontend]=std::move(owner);
        } else if(visibility && visibility->finish(*captured)) {
            if(workers) worker_boundary(*workers,NativeCameraWorkerDrain::Boundary::MainVisibility);
            on_unwind.dismiss();
        }
        if (captured->preparation) {
            if constexpr (Path==NativeCullingSnapshot::Path::PreVisibility) ++o.prepared_previsibility;
            else ++o.prepared_culls;
        }
    });
    return result;
}
uint64_t cull(uint64_t frontend,uint64_t options) {
    return observe_cull<6,NativeCullingSnapshot::Path::MainVisibility>(frontend,options);
}
uint64_t previsibility(uint64_t frontend,uint64_t options) {
    return observe_cull<27,NativeCullingSnapshot::Path::PreVisibility>(frontend,options);
}

uint64_t arena_constructor(uint64_t arena) {
    auto& o=*active.load(std::memory_order_acquire);
    const auto result=o.hooks[7].call<uint64_t>(arena);
    o.observe([&] {
        if(result==arena) { o.queue.arena_constructed(arena); ++o.arenas; }
        else o.queue.invalidate();
    });
    return result;
}
void arena_destructor(uint64_t arena) {
    auto& o=*active.load(std::memory_order_acquire);
    o.observe([&] { o.queue.arena_retired(arena,true); });
    o.hooks[8].call<void>(arena);
}
uint64_t arena_reset(uint64_t backend,uint64_t stream) {
    auto& o=*active.load(std::memory_order_acquire);
    // Retire BEFORE the original resets cursors and wakes the next CPU frame.
    // Retiring on return could erase packets newly queued by that woken thread.
    o.observe([&] {
        uint64_t arena{};
        if(read(backend+0xc0,&arena,8)) o.queue.arena_retired(arena,false);
        else o.queue.invalidate();
    });
    return o.hooks[9].call<uint64_t>(backend,stream);
}
uint64_t command_created(uint64_t backend,uint32_t opcode) {
    auto& o=*active.load(std::memory_order_acquire);
    const auto result=o.hooks[10].call<uint64_t>(backend,opcode);
    o.observe([&] {
        if(!NativeCameraQueue::camera_command(opcode)) {
            // The address can be recycled from a camera command; its new payload is unrelated.
            o.queue.command_created(backend,result,0,opcode);
            return;
        }
        uint64_t arena{},owner{};uint32_t written_opcode{},packed{},reader{};
        if(!read(result+0x20,&arena,8) || !read(backend+0xc0,&owner,8) || owner!=arena ||
            !read(result+4,&written_opcode,4) || written_opcode!=opcode ||
            !read(result+0x10,&packed,4) || (packed>>1)!=0 || !read(result+0x18,&reader,4) || reader!=0) {
            o.queue.invalidate();return;
        }
        // Even a non-camera opcode must retire a reused camera command address.
        o.queue.command_created(backend,result,arena,opcode);
    });
    return result;
}
uint64_t arena_packet_copy(uint64_t stream,uint64_t source) {
    auto& o=*active.load(std::memory_order_acquire);
    uint32_t before{};
    auto copy=o.observe([&] {
        Bytes bytes;
        if(!read(stream+0x10,&before,4) || (before>>1)!=0 || !read(source,bytes.data(),bytes.size()))
            return o.queue.begin_copy(stream,UINT32_MAX,{});
        return o.queue.begin_copy(stream,0,o.ownership.snapshot_current(source,bytes));
    });
    const auto result=o.hooks[11].call<uint64_t>(stream,source);
    o.observe([&] {
        uint64_t array{},entry{},arena{};uint32_t after{},capacity{};
        Bytes source_after,bytes;
        if(!copy.token || !read(stream+0x10,&after,4) || (after>>1)!=1 || (before&1)!=(after&1) ||
            !read(stream+0x14,&capacity,4) || capacity<1 || !read(stream+8,&array,8) ||
            !read(array,&entry,8) || entry!=result || !read(stream+0x20,&arena,8) || arena!=copy.command.arena ||
            !read(source,source_after.data(),source_after.size()) || !read(result,bytes.data(),bytes.size())) {
            o.queue.overwritten(result,stereo::kQuanticCameraPacketSize);++o.rejects;return;
        }
        if(o.queue.end_copy(copy,result,source_after,bytes)) ++o.queued;
        else ++o.rejects;
    });
    return result;
}
uint64_t packet_install(uint64_t backend,uint64_t stream) {
    auto& o=*active.load(std::memory_order_acquire);
    uint64_t renderer{};
    auto install=o.observe([&] {
        uint64_t arena{},array{},packet{};uint32_t entry{},packed{};
        Bytes bytes;
        if(!read(backend+0xb0,&renderer,8) || !renderer) { o.queue.invalidate(); return NativeCameraQueue::Install{}; }
        if(!read(stream+0x20,&arena,8) || !read(stream+0x18,&entry,4) || entry!=0 ||
            !read(stream+0x10,&packed,4) || (packed>>1)!=1 || !read(stream+8,&array,8) ||
            !read(array,&packet,8) || !read(packet,bytes.data(),bytes.size()))
            return o.queue.begin_install(backend,renderer,stream,0,UINT32_MAX,0,{});
        return o.queue.begin_install(backend,renderer,stream,arena,entry,packet,bytes);
    });
    const auto result=o.hooks[12].call<uint64_t>(backend,stream);
    o.observe([&] {
        uint64_t selected{},current_renderer{};uint32_t reader{};Bytes bytes;
        if(!install.token || !read(backend+0xb0,&current_renderer,8) || current_renderer!=renderer ||
            !read(renderer+0x280,&selected,8) || selected!=result ||
            !read(stream+0x18,&reader,4) || reader!=1 || !read(result,bytes.data(),bytes.size()) ||
            !o.queue.end_install(install,result,bytes)) { ++o.rejects;return; }
        ++o.installs;
    });
    return result;
}

uint64_t viewport_append(uint64_t frontend,uint64_t packet,uint64_t options,
    uint64_t configuration,uint64_t fifth,uint32_t auxiliary) {
    auto& o=*active.load(std::memory_order_acquire);const auto tid=GetCurrentThreadId();
    const auto caller=reinterpret_cast<uintptr_t>(_ReturnAddress());
    auto append=o.observe([&] {
        Bytes bytes;uint32_t packed{},native_stereo{};
        if(!read(frontend+0x1e4c8,&packed,4) || !read(options+0x1208,&native_stereo,4)) {
            o.ownership.invalidate();return NativeCameraOwnership::Append{};
        }
        NativeCameraOwnership::Snapshot owner;
        if(native_stereo==0 && read(packet,bytes.data(),bytes.size())) {
            owner=o.ownership.snapshot_current(packet,bytes);
            // If the primary append receives an untracked packet address,
            // the original display and visibility can still prove stock
            // rows, never an applied-eye packet.
            const auto* workers=current_workers;
            if(!owner && !auxiliary && workers && workers->drain && workers->preparation && workers->options==options &&
                workers->drain->owner().frontend==frontend &&
                original_worker_owner(*workers->preparation,options,tid)==workers->drain->owner()) {
                std::shared_ptr<const NativeCameraVisibility> visibility;
                {
                    std::scoped_lock lock(o.culling_mutex);
                    if(const auto it=o.visibility.find(frontend);it!=o.visibility.end()) visibility=it->second;
                }
                if(visibility) owner=o.ownership.stock_display_append(frontend,tid,bytes,workers->preparation,*visibility);
            }
        }
        return o.ownership.begin_viewports(frontend,tid,packed>>1,auxiliary!=0,std::move(owner));
    });
    const auto result=o.hooks[16].call<uint64_t>(frontend,packet,options,configuration,fifth,auxiliary);
    o.observe([&] {
        uint32_t packed{},capacity{};uint64_t table{};Bytes after;
        std::array<std::byte,800> records;
        if(!append.token || !read(frontend+0x1e4c8,&packed,4) || (packed>>1)!=append.first+2 ||
            !read(frontend+0x1e4cc,&capacity,4) || capacity<(packed>>1) ||
            !read(frontend+0x1e4c0,&table,8) || !table || table>UINT64_MAX-uint64_t(packed>>1)*400 ||
            !read(packet,after.data(),after.size()) || !read(table+append.first*400,records.data(),records.size())) {
            ++o.rejects;return;
        }
        const auto status=o.ownership.end_viewports(append,tid,packed>>1,after,records);
        const bool owned=status==NativeCameraOwnership::AppendResult::Owned;
        if(owned) {
            ++o.viewport_appends;
            if(append.packet->stock_append_only) ++o.stock_viewport_appends;
        } else {
            ++o.rejects;
            if(status==NativeCameraOwnership::AppendResult::Invalid) return;
        }
        // An unattributed pair can only participate in cancellation after
        // the matching outer worker drains. Never register it as applied.
        auto* workers=current_workers;
        if(owned && !auxiliary && workers && workers->drain && workers->options==options &&
            append.packet->preparation==workers->preparation && append.packet->visibility &&
            append.packet->visibility->matches(append.packet->identity,workers->preparation,after)) {
            if(workers->cancel_late() && (workers->drain->owner().frontend!=frontend ||
                caller!=reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr))+stock_layout::rva(0x2cbf7c))) {
                workers->failed("cancel-append-caller");
                workers->drain->reject();
                return;
            }
            const auto appended=worker_boundary(*workers,NativeCameraWorkerDrain::Boundary::PrimaryAppend);
            if(const auto* key=workers->late.active_key();key && appended) workers->late.appended(*key);
        } else if(!auxiliary && workers && workers->drain && workers->options==options &&
            workers->drain->owner().frontend==frontend && workers->late.active_key() &&
            caller==reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr))+stock_layout::rva(0x2cbf7c) &&
            original_worker_owner(*workers->preparation,options,tid)==workers->drain->owner()) {
            workers->returned_unmatched=true;
            if(workers->idle_entries) workers->late.missed_inactive_append();
            // Distinguish lost provenance from a bad derived cache. Never
            // use this diagnostic to admit an unowned viewport.
            static std::atomic_uint reports{};
            if(reports.fetch_add(1,std::memory_order_relaxed)<12) {
                const auto residual=[&](size_t direct,size_t inverse) {
                    stereo::Matrix4 a{},b{};
                    std::memcpy(a.data(),after.data()+direct,sizeof(a));
                    std::memcpy(b.data(),after.data()+inverse,sizeof(b));
                    double worst{};
                    for(size_t col=0;col<4;++col) for(size_t row=0;row<4;++row) {
                        double d=row==col ? -1.0 : 0.0;
                        for(size_t k=0;k<4;++k) d+=double(a[4*k+row])*b[4*col+k];
                        worst=std::max(worst,std::abs(d));
                    }
                    return worst;
                };
                std::ostringstream os;
                os<<"Stock append mismatch: packet="<<bool(append.packet)
                    <<" prep="<<(append.packet && append.packet->preparation==workers->preparation)
                    <<" visibility="<<bool(append.packet && append.packet->visibility)
                    <<" source="<<NativeCameraOwnership::matches_source(append.packet,after)
                    <<" rows="<<int(stereo::match_quantic_packet_viewport(after,std::span(records).first(400),
                        stereo::QuanticPacketProjection::Jittered))<<':'
                    <<int(stereo::match_quantic_packet_viewport(after,std::span(records).subspan(400),
                        stereo::QuanticPacketProjection::Unjittered))
                    <<" residual="<<residual(0x290,0x510)<<':'<<residual(0x410,0x590)<<':'<<residual(0x610,0x690);
                log::write(log::Level::Info,os.str());
            }
        }
    });
    return result;
}
struct TableScope {
    uint64_t frontend{}, source{}, thread{};
    uint32_t count{};
};
// Return addresses inside the hash-pinned retail functions, not scan results.
constexpr uintptr_t kViewportCopyReturn=0x2c971a;
constexpr uintptr_t kViewportProducerReturn=0x2ffed2;
constexpr uintptr_t kViewportMapReturn=0x34286b;
constexpr uintptr_t kViewportUnmapReturn=0x342991;
thread_local TableScope* current_table{};
template<class T> struct ScopeGuard {
    T*& slot;T* previous;
    ScopeGuard(T*& slot,T& value):slot(slot),previous(slot){slot=&value;}
    ~ScopeGuard(){slot=previous;}
};
uint64_t frontend_table(uint64_t frontend) {
    auto& o=*active.load(std::memory_order_acquire);TableScope scope;
    ScopeGuard guard(current_table,scope);
    o.observe([&] {
        o.note_viewport(ViewportStage::Frontend);
        uint32_t packed{};
        if(!read(frontend+0x1e4c8,&packed,4) || !(packed>>1) || (packed>>1)>512 ||
            !read(frontend+0x1e4c0,&scope.source,8) || !scope.source) return;
        scope.frontend=frontend;scope.thread=GetCurrentThreadId();scope.count=packed>>1;
    });
    return o.hooks[17].call<uint64_t>(frontend);
}
uint64_t table_metadata_copy(uint64_t stream,uint64_t source) {
    auto& o=*active.load(std::memory_order_acquire);
    const auto result=o.hooks[21].call<uint64_t>(stream,source);
    o.observe([&]{o.queue.overwritten(result,40);});return result;
}
uint64_t arena_table_copy(uint64_t stream,uint64_t source,uint32_t count) {
    auto& o=*active.load(std::memory_order_acquire);uint32_t before{};
    const auto caller=reinterpret_cast<uintptr_t>(_ReturnAddress());
    auto copy=o.observe([&] {
        o.note_viewport(ViewportStage::CopyEntered);
        const auto* s=current_table;
        const auto base=reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
        uint64_t current_source{};uint32_t packed{};
        if(caller!=base+stock_layout::rva(kViewportCopyReturn) || !s || !s->frontend || s->thread!=GetCurrentThreadId() ||
            !count || count!=s->count || source!=s->source ||
            !read(s->frontend+0x1e4c0,&current_source,8) || current_source!=source ||
            !read(s->frontend+0x1e4c8,&packed,4) || (packed>>1)!=count ||
            !read(stream+0x10,&before,4) || (before>>1)!=1)
            return o.queue.begin_table_copy(stream,UINT32_MAX,{});
        std::vector<std::byte> rows(uint64_t(count)*400);
        if(!read(source,rows.data(),rows.size())) return o.queue.begin_table_copy(stream,UINT32_MAX,{});
        // The copy consumes this exact source, not the table bytes sampled
        // before the original frontend entered its queue-building work.
        auto table=o.ownership.snapshot_table(s->frontend,s->thread,rows);
        if(table) o.note_viewport(ViewportStage::Snapshot);
        return o.queue.begin_table_copy(stream,1,std::move(table));
    });
    const auto result=o.hooks[18].call<uint64_t>(stream,source,count);
    o.observe([&] {
        if(copy.token) o.note_viewport(ViewportStage::CopyOwned);
        uint64_t array{},destination{},metadata_address{};uint32_t packed{};
        std::array<std::byte,40> metadata;
        if(!read(stream+0x10,&packed,4) || (packed>>1)!=2 || uint32_t(result)!=packed ||
            !read(stream+8,&array,8) || !read(array,&metadata_address,8) || !read(array+8,&destination,8)) {
            o.queue.invalidate();return;
        }
        // The 512-entry limit is for reading a table, not for retiring overlapping copies.
        if(!copy.token || !count || count>512) {o.queue.overwritten(destination,uint64_t(count)*400);return;}
        std::vector<std::byte> after(copy.source->bytes.size()),bytes(after.size());
        uint64_t metadata_source{};
        if((before&1)!=(packed&1) || !read(metadata_address,metadata.data(),metadata.size()) ||
            !read(metadata_address+32,&metadata_source,8) || metadata_source!=source ||
            !read(source,after.data(),after.size()) || !read(destination,bytes.data(),bytes.size()) ||
            !o.queue.end_table_copy(copy,destination,metadata_address,metadata,after,bytes)) {
            o.queue.overwritten(destination,uint64_t(count)*400);++o.rejects;
        } else o.note_viewport(ViewportStage::CopyPublished);
    });return result;
}
struct TableExecute {
    uint64_t backend{},stream{};
    NativeCameraQueue::TableSnapshot table;
};
thread_local TableExecute* current_table_execute{};
uint64_t table_execute(uint64_t backend,uint64_t stream) {
    auto& o=*active.load(std::memory_order_acquire);TableExecute scope;
    ScopeGuard guard(current_table_execute,scope);
    o.observe([&] {
        o.note_viewport(ViewportStage::Execute);
        uint64_t arena{},array{},metadata_address{},destination{};uint32_t packed{},reader{};
        if(!read(stream+0x20,&arena,8) || !read(stream+0x18,&reader,4) || reader!=0 ||
            !read(stream+0x10,&packed,4) || (packed>>1)!=2 || !read(stream+8,&array,8) ||
            !read(array,&metadata_address,8) || !read(array+8,&destination,8)) return;
        scope.backend=backend;scope.stream=stream;
        scope.table=o.queue.begin_table_execution(backend,stream,arena,reader,metadata_address,destination);
        if(scope.table) o.note_viewport(ViewportStage::ExecuteOwned);
    });
    const auto result=o.hooks[19].call<uint64_t>(backend,stream);
    o.observe([&] {
        uint32_t reader{};
        if(scope.table && (!read(stream+0x18,&reader,4) || reader!=2)) {
            o.queue.invalidate();if(o.resources) o.resources->unsupported();
        }
    });return result;
}
struct MatrixScope {
    uint64_t producer{},work{},renderer{},resource{},mapped{};
    NativeCameraQueue::TableSnapshot table;
    std::optional<QuanticUploadSlice> upload;
};
thread_local MatrixScope* current_matrix{};
bool matrix_work_matches(const MatrixScope& scope) {
    std::array<std::byte,40> work;uint64_t table{};
    if(!scope.table || !read(scope.work,work.data(),work.size())) return false;
    std::memcpy(&table,work.data()+32,8);
    return table==scope.table->destination &&
        std::equal(work.begin(),work.begin()+32,scope.table->metadata.begin());
}
void matrix_scope(uint64_t producer,uint64_t work,uint64_t third,uint64_t fourth,uint64_t fifth) {
    auto& o=*active.load(std::memory_order_acquire);MatrixScope scope;
    ScopeGuard guard(current_matrix,scope);
    const auto caller=reinterpret_cast<uintptr_t>(_ReturnAddress());
    o.observe([&] {
        o.note_viewport(ViewportStage::Producer);
        const auto* execution=current_table_execute;
        const auto base=reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
        if(caller!=base+stock_layout::rva(kViewportProducerReturn) || !execution || !execution->table) return;
        const auto& table=execution->table;
        uint64_t renderer{},selected{},arena{},array{},metadata_address{},destination{};
        uint32_t packed{},reader{};
        std::array<std::byte,40> metadata{},native_work{};
        if(!read(execution->backend+0xb0,&renderer,8) || !renderer ||
            !read(renderer+0x260,&selected,8) || !selected || producer!=selected ||
            !read(execution->stream+0x20,&arena,8) || arena!=table->command.arena ||
            !read(execution->stream+0x18,&reader,4) || reader!=2 ||
            !read(execution->stream+0x10,&packed,4) || (packed>>1)!=2 ||
            !read(execution->stream+8,&array,8) || !read(array,&metadata_address,8) ||
            !read(array+8,&destination,8) || metadata_address!=table->metadata_address ||
            destination!=table->destination ||
            !read(metadata_address,metadata.data(),metadata.size()) ||
            !read(work,native_work.data(),native_work.size())) return;
        std::vector<std::byte> bytes(table->source->bytes.size());
        if(!read(destination,bytes.data(),bytes.size()) ||
            !o.queue.consumed_table(table,reader,metadata,native_work,bytes)) return;
        scope.producer=producer;scope.work=work;scope.renderer=renderer;scope.table=table;
        o.note_viewport(ViewportStage::WorkMatched);
        // Command 0x2a: these counts drive the two nonempty-work predicates
        // in 3427B0. Count batches, not eyes, draws or successful GPU submits.
        std::array<uint32_t,2> counts{};
        std::memcpy(counts.data(),native_work.data(),sizeof(counts));
        if(counts[0]) o.matrix_mono_batches.fetch_add(1,std::memory_order_relaxed);
        if(counts[1]) o.matrix_stereo_batches.fetch_add(1,std::memory_order_relaxed);
    });
    o.hooks[20].call<void>(producer,work,third,fourth,fifth);
}

struct PassScope {
    PassScope* previous{};
    uint64_t renderer{}, packet{}, options{}, resource{}, mapped{};
    uint32_t flags{}, option{};
    NativeCameraQueue::Snapshot owner;
    std::optional<QuanticUploadSlice> upload;
};
thread_local PassScope* current_pass{};
struct PassGuard {
    explicit PassGuard(PassScope& scope) { scope.previous=current_pass;current_pass=&scope; }
    ~PassGuard() { current_pass=current_pass->previous; }
};
bool buffer_slice(uint64_t resource,uint64_t pointer,QuanticUploadSlice& result,uint64_t size=4096) {
    std::array<std::byte,kQuanticNativeBufferSnapshotSize> bytes{},storage{};
    uint64_t backing{};uint32_t flags{};
    if(!read(resource,bytes.data(),bytes.size())) return false;
    std::memcpy(&flags,bytes.data()+0x38,4);
    if(flags&0x10) {
        std::memcpy(&backing,bytes.data()+0x1d8,8);
        if(!read(backing,storage.data(),storage.size())) return false;
    }
    const auto base=reinterpret_cast<uint64_t>(GetModuleHandleW(nullptr));
    return resolve_quantic_upload_slice(base,resource,bytes,backing,
        backing ? std::span<const std::byte>(storage) : std::span<const std::byte>{},pointer,size,result)==QuanticUploadResult::Resolved;
}
struct NativeTaaMap {
    NativeCameraTemporal proof{};
    uint64_t holder{}, options{}, resource{}, mapped{}, stack{};
    std::array<std::byte,kQuanticNativeBufferSnapshotSize> object{}, storage{};
    bool rejected{}, unmapping{};
};
thread_local NativeTaaMap pending_native_taa;

bool temporal_owner_current(Observer& o,const NativeTaaMap& map) {
    uint64_t resource{},packet{},options{};uint32_t stereo{};Bytes bytes;
    return o.resources && o.resources->healthy() && o.ownership.healthy() && o.queue.healthy() && map.proof.owner &&
        read(map.holder+8,&resource,8) && resource==map.resource &&
        read(map.proof.renderer+0x280,&packet,8) && packet==map.proof.packet &&
        read(map.proof.renderer+0x2c8,&options,8) && options==map.options &&
        read(options+0x1208,&stereo,4) && !stereo && read(packet,bytes.data(),bytes.size()) &&
        o.queue.installed(map.proof.renderer,packet,bytes)==map.proof.owner;
}

bool temporal_buffer_current(const NativeTaaMap& map,bool mapped) {
    std::array<std::byte,kQuanticNativeBufferSnapshotSize> object{},storage{};
    if (!read(map.resource,object.data(),object.size()) || object[0x179]!=(mapped ? std::byte{1} : std::byte{0})) return false;
    // Native 6451D0 only clears +179 after its flush. Compare every other
    // object byte, including vtable, native owner, VkBuffer, ring and frame.
    object[0x179]=std::byte{1};
    if (object!=map.object) return false;
    return map.proof.upload.storage==map.resource ||
        (read(map.proof.upload.storage,storage.data(),storage.size()) && storage==map.storage);
}

void temporal_map_return(SafetyHookContext& context) {
    auto& o=*active.load(std::memory_order_acquire);
    o.observe([&] {
        if (pending_native_taa.resource) {
            pending_native_taa.rejected=true;++o.temporal_rejects;return;
        }
        if (!o.resources || !o.resources->healthy() || !o.ownership.healthy() || !o.queue.healthy()) return;
        NativeTaaMap map;Bytes bytes;uint32_t stereo{};
        map.proof.renderer=context.r15;map.holder=context.r12;map.mapped=context.rax;map.stack=context.rsp;
        const auto base=reinterpret_cast<uint64_t>(GetModuleHandleW(nullptr));
        map.proof.map_return=base+stock_layout::rva(kTemporalMapReturn);
        if (!map.proof.renderer || !map.holder || !map.mapped || !map.stack ||
            !read(map.holder+8,&map.resource,8) || !map.resource ||
            !read(map.proof.renderer+0x280,&map.proof.packet,8) || !map.proof.packet ||
            !read(map.proof.renderer+0x2c8,&map.options,8) || !map.options ||
            !read(map.options+0x1208,&stereo,4) || stereo ||
            !read(map.proof.packet,bytes.data(),bytes.size()) ||
            !(map.proof.owner=o.queue.installed(map.proof.renderer,map.proof.packet,bytes)) ||
            !buffer_slice(map.resource,map.mapped,map.proof.upload,496) || map.proof.upload.capacity<496 ||
            map.proof.upload.written_size!=496 ||
            !read(map.resource,map.object.data(),map.object.size()) ||
            (map.proof.upload.storage!=map.resource &&
                !read(map.proof.upload.storage,map.storage.data(),map.storage.size())) ||
            !temporal_owner_current(o,map) || !temporal_buffer_current(map,true)) {
            ++o.temporal_rejects;return;
        }
        pending_native_taa=std::move(map);++o.temporal_maps;
    });
}

struct NativeVertexMap {
    uint64_t resource{}, mapped{};
    QuanticUploadSlice native;
    PrivateCameraResources::DisplayVertexUpload upload;
};
thread_local std::array<NativeVertexMap,8> vertex_maps{};
struct NativeMaterialMap {
    QuanticUploadSlice native;
    PrivateCameraResources::NativeMaterialUpload upload;
};
thread_local std::array<NativeMaterialMap,8> material_maps{};

uint64_t pass_scope(uint64_t first,uint64_t renderer,uint32_t flags) {
    auto& o=*active.load(std::memory_order_acquire);PassScope scope;PassGuard guard(scope);
    o.observe([&] {
        if(!o.resources || !o.resources->healthy() || !o.ownership.healthy()) return;
        unsigned depth{};
        for(auto* prior=scope.previous;prior;prior=prior->previous)
            if(++depth>=8) { o.queue.invalidate();o.resources->unsupported();return; }
        scope.renderer=renderer;scope.flags=flags;Bytes bytes;
        if(!read(renderer+0x280,&scope.packet,8) || !read(renderer+0x2c8,&scope.options,8) ||
            !read(scope.options+0x154,&scope.option,4) || !read(scope.packet,bytes.data(),bytes.size())) return;
        scope.owner=o.queue.installed(renderer,scope.packet,bytes);
    });
    return o.hooks[13].call<uint64_t>(first,renderer,flags);
}
bool has_applied_stock_view(const NativeCameraOwnership::Table& table) {
    return std::ranges::any_of(table.members,[](const auto& row) {
        const auto p=row.packet ? row.packet->preparation : nullptr;
        return !row.auxiliary_camera && p && p->pose && p->pose->schedule && p->state.applied_placement_eye &&
            p->state.early_culling_input && p->state.early_culling_input->stock_render_view.has_value();
    });
}
uint64_t native_map(uint64_t resource) {
    auto& o=*active.load(std::memory_order_acquire);
    const auto caller=reinterpret_cast<uintptr_t>(_ReturnAddress());
    static const auto image=reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    const auto rva=caller>=image && caller-image<0x1800000 ? caller-image : 0;
    o.observe([&] {
        // Do not overwrite an older outstanding TAA Map with a nested or stale
        // Map. Keep its slot latched until that exact caller's Unmap finishes.
        if (pending_native_taa.resource) pending_native_taa.rejected=true;
    });
    const auto result=o.hooks[14].call<uint64_t>(resource);
    o.observe([&] {
        if (!o.resources && o.viewport_uploaded && rva==stock_layout::rva(kViewportMapReturn)) {
            auto* m=current_matrix;
            uint64_t selected{};
            if(m && m->table && !m->resource &&
                std::ranges::any_of(m->table->source->members,[](const auto& row) {
                    return !row.auxiliary_camera && row.packet && row.packet->preparation &&
                        row.packet->preparation->state.applied_placement_eye.has_value();
                }) && read(m->producer+0x10,&selected,8) && selected==resource) {
                QuanticUploadSlice slice;
                if(buffer_slice(resource,result,slice,m->table->source->bytes.size())) {
                    m->resource=resource;m->mapped=result;m->upload=slice;
                }
            }
        }
        if(!o.resources) return;
        uint32_t capacity{};
        if(!read(resource+0xf4,&capacity,4)) { o.resources->unsupported();return; }
        auto* matrix=rva==stock_layout::rva(kViewportMapReturn) ? current_matrix : nullptr;
        uint64_t selected_matrix{};
        const bool matrix_selected=!matrix || !matrix->table || read(matrix->producer+0x10,&selected_matrix,8);
        // Native buffers often remain Vk-mapped across many different camera
        // writes. Every new Map invalidates the old snapshot, not only owned
        // S_PASS writes, and does so BEFORE returning control to the writer.
        if(result && capacity) {
            const auto copy=matrix && matrix->table && matrix_selected && selected_matrix==resource ? matrix->table->copy : 0;
            o.resources->cpu_write_pointer(result,capacity,resource,std::source_location::current(),rva,copy);
        }
        if(result && rva && (capacity==48 || capacity==64) && o.resources->tracks_material_uploads()) {
            const auto old=std::ranges::find_if(material_maps,[&](const auto& v){return v.native.resource==resource;});
            if(old!=material_maps.end()) *old={};
            else if(const auto free=std::ranges::find_if(material_maps,[](const auto& v){return !v.native.resource;});
                free!=material_maps.end()) {
                QuanticUploadSlice slice;
                if(buffer_slice(resource,result,slice,capacity) && slice.kind==QuanticUploadKind::Rotating &&
                    slice.ring_stride==capacity && slice.buffer_size==uint64_t(capacity)*4) {
                    if(const auto upload=o.resources->begin_material_upload(reinterpret_cast<VkBuffer>(slice.buffer),
                        slice.offset,capacity,result,rva)) *free={slice,*upload};
                }
            }
        }
        if (capacity==PrivateDisplayVertexLayout::bytes || capacity==PrivateDepthFootprint::buffer_bytes) {
            const auto old=std::find_if(vertex_maps.begin(),vertex_maps.end(),[&](const auto& v){return v.resource==resource;});
            if (old!=vertex_maps.end()) {*old={};return;}
            QuanticUploadSlice slice;
            if (buffer_slice(resource,result,slice,capacity) && slice.kind==QuanticUploadKind::Direct &&
                !slice.offset && slice.buffer_size==capacity) {
                if (const auto upload=o.resources->begin_vertex_upload(reinterpret_cast<VkBuffer>(slice.buffer),result)) {
                    const auto free=std::find_if(vertex_maps.begin(),vertex_maps.end(),[](const auto& v){return !v.resource;});
                    if (free!=vertex_maps.end()) *free={resource,result,slice,*upload};
                }
            }
        }
        if(auto* m=matrix;m && m->table && o.resources->healthy() &&
            (!o.preflight_stock_visibility || has_applied_stock_view(*m->table->source))) {
            if(!matrix_selected) {o.resources->unsupported();return;}
            if(selected_matrix==resource) {
                o.note_viewport(ViewportStage::MapEntered);
                if(m->resource) {m->table.reset();++o.upload_rejects;return;}
                m->resource=resource;m->mapped=result;
                QuanticUploadSlice slice;
                if(buffer_slice(resource,result,slice,m->table->source->bytes.size())) {
                    m->upload=slice;o.note_viewport(ViewportStage::MapResolved);
                }
                else ++o.upload_rejects;
                return;
            }
        }
        auto* s=current_pass;
        if(o.preflight_stock_visibility || !s || !s->owner || !o.resources->healthy()) return;
        const auto base=reinterpret_cast<uint64_t>(GetModuleHandleW(nullptr));
        int32_t slot{};uint64_t selected{};
        if(!read(base+stock_layout::rva(0x23eb94c),&slot,4) || slot<0 || slot>=0x108 ||
            !read(base+stock_layout::rva(0x2a111f0)+(uint64_t(slot)*2+((s->flags&3) ? 1 : 0))*8,&selected,8) ||
            selected!=resource) return;
        if(s->resource) { s->owner.reset();++o.upload_rejects;return; }
        s->resource=resource;s->mapped=result;
        QuanticUploadSlice slice;
        if(buffer_slice(resource,result,slice)) s->upload=slice;
        else ++o.upload_rejects;
    });
    return result;
}
void native_unmap(uint64_t resource) {
    auto& o=*active.load(std::memory_order_acquire);
    const auto caller=reinterpret_cast<uint64_t>(_ReturnAddress());
    const auto caller_stack=reinterpret_cast<uint64_t>(_AddressOfReturnAddress())+sizeof(uint64_t);
    // Pending map slots are thread-local. Borrow the observer only for a
    // matching publication, still releasing it before forwarding Unmap.
    const auto temporal=pending_native_taa.resource!=resource ? std::optional<NativeTaaMap>{} :
        o.observe([&]() -> std::optional<NativeTaaMap> {
        auto& map=pending_native_taa;
        if (!map.resource || map.resource!=resource) return {};
        // RSP is unchanged between the pinned virtual Map and Unmap calls.
        // A nested invocation of the same function must not consume this slot.
        if (map.stack!=caller_stack) {map.rejected=true;++o.temporal_rejects;return {};}
        const auto base=reinterpret_cast<uint64_t>(GetModuleHandleW(nullptr));
        QuanticUploadSlice slice;
        if (map.rejected || map.unmapping || caller!=base+stock_layout::rva(kTemporalUnmapReturn) ||
            map.proof.map_return!=base+stock_layout::rva(kTemporalMapReturn) || !temporal_owner_current(o,map) ||
            !temporal_buffer_current(map,true) || !buffer_slice(resource,map.mapped,slice,496) || slice!=map.proof.upload ||
            !read(map.mapped,map.proof.constants.data(),map.proof.constants.size())) {
            map={};++o.temporal_rejects;return {};
        }
        map.proof.unmap_return=caller;map.unmapping=true;
        return map;
    });
    struct Vertices { NativeVertexMap map; std::array<std::byte,PrivateDisplayVertexLayout::bytes> bytes; };
    const auto vslot=std::ranges::find(vertex_maps,resource,&NativeVertexMap::resource);
    const auto vertex=vslot==vertex_maps.end() ? std::optional<Vertices>{} : o.observe([&]() -> std::optional<Vertices> {
        const auto map=std::exchange(*vslot,NativeVertexMap{});
        QuanticUploadSlice actual;Vertices completed{map};
        const auto size=map.upload.slice.size;
        if (!o.resources || size>completed.bytes.size() || !buffer_slice(resource,map.mapped,actual,size) ||
            actual!=map.native || !read(map.mapped,completed.bytes.data(),size_t(size))) return {};
        return completed;
    });
    struct Material { NativeMaterialMap map; PrivateCameraResources::MaterialUploadValues words; };
    const auto mslot=std::ranges::find_if(material_maps,[&](const auto& v){return v.native.resource==resource;});
    const auto material=mslot==material_maps.end() ? std::optional<Material>{} : o.observe([&]() -> std::optional<Material> {
        const auto entry=std::exchange(*mslot,NativeMaterialMap{});
        QuanticUploadSlice actual;
        if(!o.resources || !buffer_slice(resource,entry.upload.pointer,actual,entry.native.capacity) ||
            actual!=entry.native) return {};
        const auto read_word=[](uintptr_t pointer,void* out,size_t bytes) noexcept {
            return bytes==sizeof(uint32_t) && read(pointer,out,bytes);
        };
        if(const auto words=o.resources->sample_material_upload(entry.upload,read_word))
            return Material{entry,*words};
        return {};
    });
    NativeCameraQueue::TableSnapshot desktop_table;
    QuanticUploadSlice desktop_slice;
    StockViewportPublication publication;
    if(current_matrix || current_pass) o.observe([&] {
        if(auto* m=current_matrix;(o.resources || o.viewport_uploaded) && m && m->table && m->resource==resource && m->upload) {
            o.note_viewport(ViewportStage::UnmapEntered);
            const auto expected=m->upload;m->upload.reset();
            QuanticUploadSlice slice;uint64_t selected{};
            std::vector<std::byte> bytes(m->table->source->bytes.size()),source(bytes.size());
            const auto base=reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
            if(caller!=base+stock_layout::rva(kViewportUnmapReturn) || !o.queue.table_current(m->table) ||
                !matrix_work_matches(*m) || !read(m->producer+0x10,&selected,8) || selected!=resource ||
                !buffer_slice(resource,m->mapped,slice,bytes.size()) || slice!=*expected ||
                !read(m->table->destination,source.data(),source.size()) || source!=m->table->source->bytes ||
                !read(m->mapped,bytes.data(),bytes.size()) || !quantic_viewport_upload_matches(source,bytes)) {
                ++o.upload_rejects;return;
            }
            o.note_viewport(ViewportStage::UnmapVerified);
            if(o.viewport_uploaded) {desktop_table=m->table;desktop_slice=slice;}
            if(!o.resources) return;
            auto proof=std::make_shared<NativeCameraViewport>(NativeCameraViewport{m->table,slice,m->renderer,m->producer});
            PrivateCameraResources::UploadRejection rejection{};
            PrivateCameraResources::UploadWriteEvidence write;
            publication.accepted=o.resources->cpu_upload({m->table->copy,reinterpret_cast<VkBuffer>(slice.buffer),slice.offset,
                static_cast<uintptr_t>(m->mapped),bytes,{},std::move(proof)},&rejection,&write);
            publication.allocation_generation=write.generation;
            publication.begin=write.begin;
            publication.conflict=write.image_lifetime;
            if(publication.accepted) {
                ++o.viewport_uploads;
                if(write.stock_first) ++o.viewport_pair_uploads;
            }
            else {
                o.viewport_upload_rejection.store(rejection,std::memory_order_relaxed);++o.upload_rejects;
                o.report_viewport_write(write,m->table->copy);
            }
            return;
        }
        auto* s=current_pass;
        if(!o.resources || !s || s->resource!=resource || !s->owner || !s->upload || !o.ownership.healthy()) return;
        auto expected=s->upload;s->upload.reset(); // one publication per native Map
        QuanticUploadSlice slice;Bytes packet;std::array<std::byte,4096> pass;
        uint64_t selected{},options{};uint32_t option{},native_stereo{};
        if(!buffer_slice(resource,s->mapped,slice) || slice!=*expected ||
            !read(s->renderer+0x280,&selected,8) || selected!=s->packet ||
            !read(s->renderer+0x2c8,&options,8) || options!=s->options ||
            !read(options+0x154,&option,4) || option!=s->option ||
            !read(options+0x1208,&native_stereo,4) || native_stereo!=0 ||
            !read(s->packet,packet.data(),packet.size()) || !read(s->mapped,pass.data(),pass.size()) ||
            o.queue.installed(s->renderer,s->packet,packet)!=s->owner) { ++o.upload_rejects;return; }
        const auto projection=(option==2 || option==3) && (s->flags&0x10)
            ? stereo::QuanticPacketProjection::Jittered : stereo::QuanticPacketProjection::Unjittered;
        if(stereo::match_quantic_packet_pass(packet,pass,projection)!=stereo::QuanticPacketResult::Matched) {
            ++o.upload_rejects;return;
        }
        auto proof=std::make_shared<NativeCameraPass>(NativeCameraPass{s->owner,slice,packet,projection});
        if(o.resources->cpu_upload({s->owner->copy,reinterpret_cast<VkBuffer>(slice.buffer),slice.offset,
                static_cast<uintptr_t>(s->mapped),pass,std::move(proof)})) ++o.uploads;
        else ++o.upload_rejects;
    });
    o.hooks[15].call<void>(resource);
    if(desktop_table) o.observe([&] {
        uint8_t mapped{};
        if(o.viewport_uploaded && o.queue.table_current(desktop_table) && read(resource+0x179,&mapped,1) && !mapped)
            o.viewport_uploaded(*desktop_table->source,desktop_slice,publication);
    });
    if(material) o.observe([&] {
        uint64_t vtable{},buffer{},owner{};
        uint8_t mapped{};
        uint32_t capacity{},ring{},stride{};
        const auto base=reinterpret_cast<uint64_t>(GetModuleHandleW(nullptr));
        const auto& map=material->map;
        if(o.resources && read(resource,&vtable,8) && vtable==base+stock_layout::rva(0x1dfdba0) &&
            read(resource+0x179,&mapped,1) && !mapped && read(resource+0x100,&buffer,8) && buffer==map.native.buffer &&
            read(resource+0xe0,&owner,8) && owner==map.native.owner && read(resource+0xf4,&capacity,4) &&
            capacity==map.native.capacity && read(resource+0x114,&ring,4) && ring==map.native.ring_index &&
            read(resource+0xf8,&stride,4) && stride==map.native.ring_stride)
            o.resources->complete_material_upload(map.upload,material->words);
    });
    if (temporal) o.observe([&] {
        const auto pending=std::exchange(pending_native_taa,NativeTaaMap{});
        if (pending.rejected || !pending.unmapping || pending.stack!=temporal->stack ||
            pending.resource!=resource || pending.proof.owner!=temporal->proof.owner ||
            !temporal_owner_current(o,*temporal) || !temporal_buffer_current(*temporal,false)) {
            ++o.temporal_rejects;return;
        }
        auto proof=std::make_shared<NativeCameraTemporal>(temporal->proof);
        if (o.resources->cpu_upload({proof->owner->copy,reinterpret_cast<VkBuffer>(proof->upload.buffer),proof->upload.offset,
                static_cast<uintptr_t>(temporal->mapped),proof->constants,{},{},proof})) ++o.temporal_uploads;
        else ++o.temporal_rejects;
    });
    if (vertex) o.observe([&] {
        uint64_t vtable{}, buffer{}, owner{}; uint8_t mapped{}; uint32_t capacity{};
        const auto base=reinterpret_cast<uint64_t>(GetModuleHandleW(nullptr));
        // The original direct Unmap must have completed, including its flush.
        // No owner borrow is held across that engine call or a later teardown.
        if (o.resources && read(resource,&vtable,8) && vtable==base+stock_layout::rva(0x1dfdba0) &&
            read(resource+0x179,&mapped,1) && !mapped && read(resource+0x100,&buffer,8) &&
            buffer==vertex->map.native.buffer && read(resource+0xe0,&owner,8) && owner==vertex->map.native.owner &&
            read(resource+0xf4,&capacity,4) && capacity==vertex->bytes.size() &&
            o.resources->complete_vertex_upload(vertex->map.upload,
                std::span(vertex->bytes).first(size_t(vertex->map.upload.slice.size)))) ++o.vertex_uploads;
    });
}
}

NativeCameraOwnership::Snapshot private_native_camera_snapshot(uint64_t packet,std::span<const std::byte> bytes) {
    auto* observer=active.load(std::memory_order_acquire);
    return observer ? observer->observe([&]{return observer->ownership.lookup(packet,bytes);}) : NativeCameraOwnership::Snapshot{};
}
NativeCameraQueue::Snapshot private_native_installed_camera(uint64_t renderer,uint64_t packet,std::span<const std::byte> bytes) {
    auto* observer=active.load(std::memory_order_acquire);
    return observer ? observer->observe([&] {
        return observer->ownership.healthy() ? observer->queue.installed(renderer,packet,bytes) : NativeCameraQueue::Snapshot{};
    }) : NativeCameraQueue::Snapshot{};
}
std::optional<NativeCullingSnapshot> private_native_culling_snapshot(const NativeCameraOwnership::Identity& selection) {
    auto* observer=active.load(std::memory_order_acquire);
    if(!observer) return {};
    return observer->observe([&]() -> std::optional<NativeCullingSnapshot> {
        if(!observer->ownership.healthy()) return {};
        std::scoped_lock lock(observer->culling_mutex);
        const auto it=observer->culling.find(selection.frontend);
        return it==observer->culling.end() || it->second.selection!=selection
            ? std::optional<NativeCullingSnapshot>{} : it->second;
    });
}

void arm_private_native_camera_observer(PrivateCameraResources* resources, PrivateNativePoseSampler sample_pose,
    PrivateNativePoseCanceller cancel_pose, PrivateNativePoseClaim pose_claimed,
    PrivateNativeLateEyeCompletion late_completed, PrivateNativeEarlyEyeProvider early_eye,
    NativeViewportUploadObserver viewport_uploaded, StockRenderViewGate stock_render_view,
    bool preflight_stock_visibility,StockMissedTick missed_tick) {
    static std::once_flag once;
    std::call_once(once,[resources,sample_pose=std::move(sample_pose),cancel_pose=std::move(cancel_pose),
        pose_claimed=std::move(pose_claimed),late_completed=std::move(late_completed),
        early_eye=std::move(early_eye),viewport_uploaded=std::move(viewport_uploaded),stock_render_view=std::move(stock_render_view),
        preflight_stock_visibility,missed_tick=std::move(missed_tick)] {
        try {
            const auto base = reinterpret_cast<uint64_t>(GetModuleHandleW(nullptr));
            const auto option=[](const wchar_t* name) {
                wchar_t value[1024]{};
                const auto len=GetEnvironmentVariableW(name,value,1024);
                return len>=1024 ? std::wstring(L"invalid") : std::wstring(value,len);
            };
            const auto launch=display_launch(option(L"DETROITVR_SIMULATOR_REPEAT"),option(L"DETROITVR_WMR_SYNC"),
                option(L"DETROITVR_SIMULATOR_TARGETS"),option(L"XR_RUNTIME_JSON"),option(L"SIMXR_AUTOMATION_ONLY"),
                option(L"DETROITVR_WMR_NATIVE"),option(L"DETROITVR_OPENXR_MODE"),option(L"DETROITVR_STEAMVR"),
                option(L"DETROITVR_WMR_MONO"));
            const auto epic_sim=option(L"DETROITVR_EPIC_SIMULATOR");
            const auto epic_wmr=option(L"DETROITVR_EPIC_WMR");
            const auto epic_xr=option(L"DETROITVR_EPIC_OPENXR");
            const EpicLaunch edition{epic_sim,epic_wmr,epic_xr};
            const bool epic=edition.selected();
            const bool wants_late_eye=early_eye && late_completed;
            if(epic && !edition.matches(launch,option(L"XR_RUNTIME_JSON"),option(L"SIMXR_AUTOMATION_ONLY"),
                                         option(L"DETROITVR_OPENXR_MODE"),option(L"DETROITVR_PROFILE_ID"))) {
                observer_state.store(PrivateNativeObserverState::IdentityMismatch,std::memory_order_release);
                log::write(log::Level::Warning,"Epic: inconsistent renderer, runtime or headset profile; not armed");return;
            }
            const bool install_late_eye=wants_late_eye && verify(base,true,bool(stock_render_view),epic);
            if (!install_late_eye && (epic || !verify(base,false))) {
                observer_state.store(PrivateNativeObserverState::IdentityMismatch, std::memory_order_release);
                log::write(log::Level::Warning,"Private native camera observer refused: EXE/loaded region identity mismatch"); return;
            }
            if(epic) {
                stock_layout::epic_active.store(true,std::memory_order_release);
                log::write(log::Level::Info,std::string("Epic: verified International_RETAIL_20230908_ camera, culling, display, temporal and HUD profile ")+
                    (!epic_sim.empty() ? "(simulator)" : !epic_wmr.empty() ? "(WMR)" : "(OpenXR)"));
            }
            observer_state.store(PrivateNativeObserverState::HookFailure, std::memory_order_release);
            auto candidate = std::make_unique<Observer>();
            candidate->resources = resources;
            candidate->sample_pose = sample_pose;
            candidate->cancel_pose = cancel_pose;
            candidate->pose_claimed = pose_claimed;
            candidate->viewport_uploaded = viewport_uploaded;
            candidate->preflight_stock_visibility=preflight_stock_visibility;
            candidate->missed_tick=missed_tick;
            if(mono_display(launch)) {
                if(!install_late_eye || !preflight_stock_visibility || !stock_render_view || !resources ||
                   !option(L"DETROITVR_NATIVE_OUTPUT").empty()) {
                    log::write(log::Level::Warning,"Mono: single-view camera prerequisites not met");return;
                }
                StockDisplayRepeat::required.store(false,std::memory_order_release);
            } else if(launch!=StockDisplayLaunch::Off) {
                if(launch==StockDisplayLaunch::Invalid || !install_late_eye || !preflight_stock_visibility ||
                   !stock_render_view || !resources) {
                    log::write(log::Level::Warning,"Display loop: invalid runtime or unverified stock route; not armed");
                    return;
                }
                // Epic verifies the entire closure, including display and
                // output-size blocks, in one pass before profile selection.
                if(!epic) for(auto region:display_loop_code) {
                    std::vector<std::byte> bytes(region.size);
                    Hash digest;
                    if(!read(base+region.rva,bytes.data(),bytes.size()) || !digest.add(bytes.data(),region.size) ||
                        !digest.matches(region.sha)) {
                        log::write(log::Level::Warning,"Display loop: unexpected renderer; not armed"); return;
                    }
                }
                auto update=safetyhook::InlineHook::create(reinterpret_cast<void*>(base+stock_layout::rva(0x191ce0)),
                    reinterpret_cast<void*>(display_update),safetyhook::InlineHook::StartDisabled);
                auto views=safetyhook::InlineHook::create(reinterpret_cast<void*>(base+stock_layout::rva(0x2ca7b0)),
                    reinterpret_cast<void*>(display_views),safetyhook::InlineHook::StartDisabled);
                if(!update || !views) { log::write(log::Level::Warning,"Display loop: unavailable");return; }
                candidate->display_update=std::move(*update);
                candidate->display_views=std::move(*views);
                candidate->survey_display=true;
                if(single_display(launch) && GetEnvironmentVariableW(L"DETROITVR_NATIVE_OUTPUT",nullptr,0)) {
                    constexpr Region compare{0x65c350,177,"c916cf1d01870ae257bfb240e4a79f137a877fc704603e24e26c1ec00b13354f"};
                    constexpr Region scene{0x150eb0,704,"dcb02973fcf1d31950137973e7df791f8f96b3d0ceb4bc2a6adc67c8e943608a"};
                    std::array<std::byte,compare.size> bytes;
                    std::array<std::byte,scene.size> scene_bytes;
                    Hash digest,scene_digest;
                    // Epic's full size/refresh/scene blocks were verified by verify_epic_regions.
                    if(epic || (read(base+compare.rva,bytes.data(),bytes.size()) && digest.add(bytes.data(),compare.size) &&
                       digest.matches(compare.sha) && read(base+scene.rva,scene_bytes.data(),scene.size) &&
                       scene_digest.add(scene_bytes.data(),scene.size) && scene_digest.matches(scene.sha))) {
                        auto hook=safetyhook::MidHook::create(reinterpret_cast<void*>(base+stock_layout::rva(compare.site)),
                            native_output_size,safetyhook::MidHook::StartDisabled);
                        auto refresh=safetyhook::MidHook::create(reinterpret_cast<void*>(base+stock_layout::rva(0x191e8e)),
                            [](SafetyHookContext& c){native_output_scene(c.rcx,true);},safetyhook::MidHook::StartDisabled);
                        auto compute=safetyhook::MidHook::create(reinterpret_cast<void*>(base+stock_layout::rva(0x1510f5)),
                            [](SafetyHookContext& c){native_output_scene(c.rsi,false);},safetyhook::MidHook::StartDisabled);
                        if(hook && refresh && compute) {
                            candidate->output_size=std::move(*hook);
                            candidate->output_refresh=std::move(*refresh);
                            candidate->output_scene=std::move(*compute);
                        }
                    }
                }
                if(launch==StockDisplayLaunch::Targets && !prepare_target_lab(*candidate,base)) {
                    log::write(log::Level::Warning,"Native targets: renderer not verified; not armed");
                    return;
                }
                StockDisplayRepeat::required.store(launch!=StockDisplayLaunch::Survey &&
                    !single_display(launch),std::memory_order_release);
            }
            if(wants_late_eye && !install_late_eye) {
                log::write(log::Level::Warning,"Private native eye write sites unverified; retaining read-only camera observation");
            }
            if(install_late_eye) {
                candidate->late_completed=late_completed;
                candidate->early_eye=early_eye;
                if(stock_render_view) {
                    auto hook=safetyhook::MidHook::create(reinterpret_cast<void*>(base+stock_layout::rva(kStockRenderViewReturn)),
                        stock_render_view_return,safetyhook::MidHook::StartDisabled);
                    if(!hook) {log::write(log::Level::Warning,"Stock render-view hook creation failed");return;}
                    auto late_hook=safetyhook::MidHook::create(reinterpret_cast<void*>(base+stock_layout::rva(kStockLateEyeCopy)),
                        late_eye_boundary<3>,safetyhook::MidHook::StartDisabled);
                    if(!late_hook) {log::write(log::Level::Warning,"Stock late visibility hook creation failed");return;}
                    auto derived_hook=safetyhook::MidHook::create(reinterpret_cast<void*>(base+stock_layout::rva(kStockDerivedCamera)),
                        late_eye_boundary<4>,safetyhook::MidHook::StartDisabled);
                    if(!derived_hook) {log::write(log::Level::Warning,"Stock derived camera hook creation failed");return;}
                    candidate->stock_derived_hook=std::move(*derived_hook);
                    candidate->stock_render_view_hook=std::move(*hook);
                    candidate->stock_late_eye_hook=std::move(*late_hook);
                    candidate->stock_render_view=stock_render_view;
                }
                const std::array callbacks{late_eye_boundary<0>,late_eye_boundary<1>,late_eye_boundary<2>};
                for(size_t n{};n<callbacks.size();++n) {
                    auto hook=safetyhook::MidHook::create(reinterpret_cast<void*>(base+stock_layout::rva(late_eye_sites[n])),
                        callbacks[n],safetyhook::MidHook::StartDisabled);
                    if(!hook) {log::write(log::Level::Warning,"Private native late-eye copy hook creation failed");return;}
                    candidate->late_eye_hooks[n]=std::move(*hook);
                }
                const std::array placement_callbacks{primary_eye_world_return<false>,primary_eye_world_return<true>};
                for(size_t n{};n<placement_callbacks.size();++n) {
                    auto hook=safetyhook::MidHook::create(reinterpret_cast<void*>(base+stock_layout::rva(eye_placement_sites[n])),
                        placement_callbacks[n],safetyhook::MidHook::StartDisabled);
                    if(!hook) {log::write(log::Level::Warning,"Private native eye placement hook creation failed");return;}
                    candidate->eye_placement_hooks[n]=std::move(*hook);
                }
            }
            const std::array<void*,std::size(regions)> targets{reinterpret_cast<void*>(constructor),reinterpret_cast<void*>(frame),
                reinterpret_cast<void*>(selection),reinterpret_cast<void*>(build),reinterpret_cast<void*>(copy_fields),nullptr,
                reinterpret_cast<void*>(cull),reinterpret_cast<void*>(arena_constructor),reinterpret_cast<void*>(arena_destructor),
                reinterpret_cast<void*>(arena_reset),reinterpret_cast<void*>(command_created),reinterpret_cast<void*>(arena_packet_copy),
                reinterpret_cast<void*>(packet_install),reinterpret_cast<void*>(pass_scope),reinterpret_cast<void*>(native_map),
                reinterpret_cast<void*>(native_unmap),reinterpret_cast<void*>(viewport_append),reinterpret_cast<void*>(frontend_table),
                reinterpret_cast<void*>(arena_table_copy),reinterpret_cast<void*>(table_execute),reinterpret_cast<void*>(matrix_scope),
                reinterpret_cast<void*>(table_metadata_copy),reinterpret_cast<void*>(camera_constructor),
                reinterpret_cast<void*>(camera_destructor),reinterpret_cast<void*>(camera_prepare),
                reinterpret_cast<void*>(camera_prepare_full),reinterpret_cast<void*>(camera_prepare_culling),
                reinterpret_cast<void*>(previsibility),reinterpret_cast<void*>(original_worker_scope),
                reinterpret_cast<void*>(late_worker_scope)};
            for (size_t i{}; i < targets.size(); ++i) {
                if(i==kLeafCopy) continue;
                auto hook = safetyhook::InlineHook::create(reinterpret_cast<void*>(base+stock_layout::rva(regions[i].site)),targets[i],safetyhook::InlineHook::StartDisabled);
                if (!hook) { log::write(log::Level::Warning,"Private native camera observer refused: trampoline creation failed"); return; }
                candidate->hooks[i] = std::move(*hook);
            }
            const auto leaf=base+stock_layout::rva(regions[kLeafCopy].site);
            auto entry=safetyhook::MidHook::create(reinterpret_cast<void*>(leaf),packet_copy_begin,safetyhook::MidHook::StartDisabled);
            auto exit=safetyhook::MidHook::create(reinterpret_cast<void*>(leaf+regions[kLeafCopy].size-2),
                packet_copy_end,safetyhook::MidHook::StartDisabled);
            if(!entry || !exit) {
                log::write(log::Level::Warning,"Private native packet-copy observer creation failed");return;
            }
            // A near jump covers pop rbp; ret and alignment bytes only. Never
            // allow a wider redirect to consume the neighboring function.
            const auto& tail=exit->original_bytes();
            if(tail.size()<5 || tail.size()>12 || tail[0]!=0x5d || tail[1]!=0xc3 ||
                !std::all_of(tail.begin()+2,tail.end(),[](uint8_t byte){return byte==0xcc;})) {
                log::write(log::Level::Warning,"Private native packet-copy epilogue boundary mismatch");return;
            }
            candidate->packet_copy_return=base+stock_layout::rva(0x2cc9ac);
            candidate->packet_copy_entry=std::move(*entry);
            candidate->packet_copy_exit=std::move(*exit);
            auto temporal_hook=safetyhook::MidHook::create(reinterpret_cast<void*>(base+stock_layout::rva(kTemporalMapReturn)),
                temporal_map_return,safetyhook::MidHook::StartDisabled);
            if (!temporal_hook) { log::write(log::Level::Warning,"Private native camera observer refused: temporal mid-hook creation failed"); return; }
            candidate->temporal_map_hook=std::move(*temporal_hook);
            HMODULE module{};
            if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                    reinterpret_cast<LPCWSTR>(&arm_private_native_camera_observer), &module)) {
                log::write(log::Level::Warning,"Private native camera observer refused: could not retain hook callback module"); return;
            }
            // Keep every published trampoline process-lifetime, even on partial
            // enable failure. Pin callbacks too: Vulkan instance teardown must
            // not unload this DLL while native detours still refer to its code.
            auto* observer = candidate.release(); active.store(observer,std::memory_order_release);
            if(!observer->packet_copy_exit.enable() || !observer->packet_copy_entry.enable()) {
                log::write(log::Level::Warning,"Private native packet-copy observer inactive after enable failure");return;
            }
            for (size_t i{};i<observer->hooks.size();++i) if (i!=kLeafCopy && !observer->hooks[i].enable()) {
                log::write(log::Level::Warning,"Private native camera observer inactive: hook enable failed; passthrough trampolines retained"); return;
            }
            if (!observer->temporal_map_hook.enable()) {
                log::write(log::Level::Warning,"Private native camera observer inactive: temporal mid-hook enable failed; passthrough trampolines retained"); return;
            }
            if(install_late_eye) for(auto& hook:observer->late_eye_hooks) if(!hook.enable()) {
                log::write(log::Level::Warning,"Private native late-eye hooks inactive after enable failure");return;
            }
            if(install_late_eye) for(auto& hook:observer->eye_placement_hooks) if(!hook.enable()) {
                log::write(log::Level::Warning,"Private native eye placement hooks inactive after enable failure");return;
            }
            if(observer->stock_render_view && (!observer->stock_derived_hook.enable() ||
                !observer->stock_late_eye_hook.enable() || !observer->stock_render_view_hook.enable())) {
                log::write(log::Level::Warning,"Stock render-view hook inactive after enable failure");return;
            }
            if(observer->survey_display && (!observer->display_update.enable() || !observer->display_views.enable())) {
                log::write(log::Level::Warning,"Display loop inactive after enable failure");return;
            }
            if(observer->target_lab) {
                if(observer->target_pool_destroy.enable() && observer->target_pool_resize.enable() &&
                   observer->target_pool_create.enable())
                    log::write(log::Level::Info,"Native targets: armed for simulator allocation only");
                else {
                    log::write(log::Level::Warning,"Native targets: unavailable; allocation disabled");return;
                }
            }
            if (!observer->lifetime.start()) return;
            if(observer->output_size && observer->output_size.enable() &&
               observer->output_scene.enable() && observer->output_refresh.enable())
                output::state.ready.store(true,std::memory_order_release);
            else if(single_display(launch) && GetEnvironmentVariableW(L"DETROITVR_NATIVE_OUTPUT",nullptr,0))
                log::write(log::Level::Warning,"Native output: display size callbacks unavailable; keeping Desktop");
            stock_display_launch.store(launch,std::memory_order_release);
            if(mono_display(launch)) log::write(log::Level::Info,"Mono: centered camera armed; no atlas or display repeat");
            if(observer->survey_display) log::write(log::Level::Info,launch==StockDisplayLaunch::Headset ?
                "Display loop: OpenXR synced-sequential armed" : launch==StockDisplayLaunch::NativeHeadset ?
                "Display loop: OpenXR single-frame atlas; no repeat" : launch==StockDisplayLaunch::NativeFrame ?
                "Display loop: single-frame atlas; no repeat" : StockDisplayRepeat::required ?
                "Display loop: simulator synced-sequential armed" : "Display loop: simulator survey armed");
            observer_state.store(PrivateNativeObserverState::Observing, std::memory_order_release);
            log::write(log::Level::Info,install_late_eye
                ? "Private native camera observer armed with guarded late frustum copies; stereo not admitted"
                : "Private native camera observer armed (30 pinned read-only boundaries); original worker drains and native TAA uploads observed; stereo disabled");
        } catch (...) {
            observer_state.store(PrivateNativeObserverState::HookFailure, std::memory_order_release);
            log::write(log::Level::Warning,"Private native camera observer setup failed; stereo remains disabled");
        }
    });
}

void stop_private_native_camera_observer() {
    output::state.ready.store(false,std::memory_order_release);
    if (auto* observer=active.load(std::memory_order_acquire)) {
        auto drained=observer->lifetime.retire();
        observer->sample_pose={};
        observer->cancel_pose={};
        observer->pose_claimed={};
        observer->late_completed={};
        observer->early_eye={};
        observer->viewport_uploaded={};
        observer->stock_render_view={};
        observer->pending_schedule.reset();
        {
            std::scoped_lock lock(observer->culling_mutex);
            for(auto& [unused,owner]:observer->visibility)if(!owner->completed())owner->reject();
            observer->visibility.clear();observer->culling.clear();
        }
        observer->resources=nullptr;
        // Do not remove hooks: an original call can still be in flight. It
        // can return through the retained trampoline, but cannot borrow again.
    }
    observer_state.store(PrivateNativeObserverState::Stopped, std::memory_order_release);
}

PrivateNativeObserverState private_native_observer_state() noexcept {
    return observer_state.load(std::memory_order_acquire);
}
const char* private_native_observer_state_name(PrivateNativeObserverState state) noexcept {
    switch (state) {
    case PrivateNativeObserverState::Unarmed: return "unarmed";
    case PrivateNativeObserverState::IdentityMismatch: return "unsupported-executable-or-modified-code";
    case PrivateNativeObserverState::HookFailure: return "hook-installation-failed";
    case PrivateNativeObserverState::Observing: return "read-only-observer-active-not-native-admission";
    case PrivateNativeObserverState::ObservationFailure: return "observation-invalidated";
    case PrivateNativeObserverState::Stopped: return "stopped";
    }
    return "invalid";
}

} // namespace detroitvr
