#include "runtime/OpenXRRuntime.hpp"
#include "common/Log.hpp"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <thread>

namespace detroitvr::log {
void write(Level, std::string_view line) {std::clog<<line<<'\n';}
}

namespace detroitvr {
struct OpenXRRuntimeTestHarness {
    static void require_legacy_rgba(OpenXRRuntime& r) { r.m_test_legacy_rgba=true; }
    static bool simulator_selected(const OpenXRRuntime& r) {
        PFN_xrVoidFunction get{};
        XrInstanceProperties properties{XR_TYPE_INSTANCE_PROPERTIES};
        return XR_SUCCEEDED(r.m_get_instance_proc_addr(r.m_instance,"xrGetInstanceProperties",&get)) && get &&
            XR_SUCCEEDED(reinterpret_cast<PFN_xrGetInstanceProperties>(get)(r.m_instance,&properties)) &&
            std::string_view(properties.runtimeName).find("Simulator")!=std::string_view::npos;
    }
    static bool projection_submitted(const OpenXRRuntime& r) {
        return r.m_smoke_logged && r.m_swapchains[0].handle && r.m_swapchains[1].handle &&
            r.m_swapchains[0].handle!=r.m_swapchains[1].handle;
    }
    // Replay two completed, private BGRA surfaces. This exercises the
    // sequential uploader and compositor, NOT the live render-receipt gate.
    static bool pair(OpenXRRuntime& r,const std::filesystem::path& path) {
        std::ifstream file(path,std::ios::binary);
        VkExtent2D extent{};
        if(!file.read(reinterpret_cast<char*>(&extent),sizeof(extent)) ||
           !((extent.width==128 && extent.height==64) || (extent.width==512 && extent.height==288) ||
             (extent.width==1920 && extent.height==1080)) ||
           r.m_private_scheduling ||
           r.m_game_scene_capture.mapped || r.m_sequential_scene_logged) return false;
        const auto bytes=size_t(extent.width)*extent.height*4;
        std::array<std::vector<std::byte>,2> images;
        for(auto& eye:images) {
            eye.resize(bytes);
            if(!file.read(reinterpret_cast<char*>(eye.data()),bytes)) return false;
        }
        if(file.peek()!=EOF || images[0]==images[1]) return false;
        constexpr auto format=VK_FORMAT_B8G8R8A8_UNORM;
        if(!r.create_scene_upload(extent,format) || r.m_scene_upload.byte_size!=bytes) return false;
        auto& source=r.m_game_scene_capture;
        source.extent=extent;
        source.format=format;
        source.byte_size=bytes;
        r.m_sequential_scene_bytes=std::move(images);
        r.m_sequential_scene_valid={true,true};
        source.mapped=r.m_sequential_scene_bytes[0].data();
        unsigned accepted{};
        const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(4);
        while(accepted<120 && r.ready() && std::chrono::steady_clock::now()<until) {
            if(r.submit_captured_sequential_scene()) {
                if(!r.m_sequential_scene_logged || r.m_scene_logged || !projection_submitted(r)) break;
                if(++accepted==6) std::cerr<<"Fixture projection active.\n";
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        source.mapped=nullptr;
        std::cerr<<"Fixture projections accepted="<<accepted<<"\n";
        return accepted>=30 && r.m_sequential_scene_logged && !r.m_scene_logged;
    }
    static bool stop_preview(OpenXRRuntime& r) {
        const auto limit=std::chrono::steady_clock::now()+std::chrono::seconds(5);
        std::cerr<<"Waiting for isolated stop request.\n";
        for(;;) {
            {
                std::scoped_lock lock{r.m_frame_call_mutex};
                if(!r.m_stock_worker_active) {
                    if(!r.ready()) return !r.presentation_ready() && !r.m_instance && !r.m_vk_device;
                    // A scheduled callback still owns a pointer to r. Time out
                    // only when it is safe to let the stack runtime go away.
                    if(std::chrono::steady_clock::now()>=limit || r.m_simulator_stop_file.empty() ||
                        !r.start_stock_worker_locked()) return false;
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
    }
    // Feed saved final-display bytes through the exact completed-fence
    // consumer, without manufacturing a game queue or a stereo receipt.
    static bool panel(OpenXRRuntime& r,const std::filesystem::path& path) {
        std::ifstream file(path,std::ios::binary);
        VkExtent2D extent{};
        if(!file.read(reinterpret_cast<char*>(&extent),sizeof(extent)) || !extent.width || !extent.height ||
            extent.width>8192 || extent.height>8192) return false;
        std::vector<uint8_t> pixels(size_t(extent.width)*extent.height*4);
        if(!file.read(reinterpret_cast<char*>(pixels.data()),pixels.size()) || file.peek()!=EOF) return false;
        r.configure_ui_quad(true,false,.82f,2,2,0);
        auto& c=r.m_game_scene_capture;
        c.format=VK_FORMAT_B8G8R8A8_UNORM;c.extent=extent;c.byte_size=pixels.size();
        OpenXRRuntime::StockReadback slot;
        slot.kind=OpenXRRuntime::StockFrameKind::Panel;
        slot.mapped=pixels.data();
        size_t accepted{};
        const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(3);
        for(;;) {
            // Simulate a completed game copy. Use the same XR worker as
            // Present; calling xrEndFrame directly here masks handoff bugs.
            std::unique_lock lock{r.m_frame_call_mutex};
            if(!r.m_stock_worker_active) {
                if(slot.serial && r.m_ui_image_ready && !r.m_ui_upload_dirty &&
                    !r.m_stock_panel_pending && r.m_ui_capture_sequence==slot.serial) ++accepted;
                if(!r.ready() || std::chrono::steady_clock::now()>=until) break;
                slot.queued=std::chrono::steady_clock::now();
                slot.serial=++r.m_stock_serial;
                r.stage_stock_panel_locked(slot);
                if(r.m_stock_display_serial!=slot.serial || !r.start_stock_worker_locked()) return false;
            }
            lock.unlock();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        std::cerr<<"Saved panel "<<path.filename().string()<<" worker uploads="<<accepted<<"\n";
        return accepted>1 && r.m_ui_image_ready && !r.m_ui_upload_dirty &&
            r.m_ui_swapchain.width==extent.width && r.m_ui_swapchain.height==extent.height;
    }
};
}

// Explicit simulator-only test, never invoked by the default CTest suite.
int wmain(int argc,wchar_t** argv) try {
    const bool legacy=argc>2 && std::wstring_view(argv[2])==L"--legacy-rgba";
    const int option=legacy ? 3 : 2;
    const bool pair=argc>option && std::wstring_view(argv[option])==L"--pair";
    if(argc<2 || (pair && argc!=option+2)) {
        std::cerr<<"usage: DetroitVROpenXRTransportSmoke <portable openxr_simulator.json> "
                   "[--legacy-rgba] [--pair matrix.pair | [--test-stop] [width-height-bgra.bin ...]]\n";
        return 2;
    }
    const auto manifest=std::filesystem::canonical(argv[1]);
    if(manifest.filename()!=L"openxr_simulator.json" || !std::filesystem::is_regular_file(manifest) ||
        !SetEnvironmentVariableW(L"XR_RUNTIME_JSON",manifest.c_str())) return 2;
    detroitvr::OpenXRRuntime r;
    if(legacy) detroitvr::OpenXRRuntimeTestHarness::require_legacy_rgba(r);
    if(!r.initialize()) return 1;
    if(!detroitvr::OpenXRRuntimeTestHarness::simulator_selected(r)) {
        r.shutdown();
        std::cerr<<"The selected runtime did not identify itself as a simulator. No frames submitted.\n";
        return 2;
    }
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(12);
    bool submitted{};
    while(r.ready() && std::chrono::steady_clock::now()<deadline) {
        if(r.submit_smoke() && detroitvr::OpenXRRuntimeTestHarness::projection_submitted(r)) {
            submitted=true;break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    if(submitted) std::cerr<<"Simulator accepted DetroitVR's two-view Vulkan projection on distinct swapchains (synthetic pixels).\n";
    bool panels=true;
    const bool stop=argc>option && std::wstring_view(argv[option])==L"--test-stop";
    if(submitted && pair) panels=detroitvr::OpenXRRuntimeTestHarness::pair(r,argv[option+1]);
    for(int i=stop ? option+1 : option;submitted && !pair && i<argc;++i)
        if(!detroitvr::OpenXRRuntimeTestHarness::panel(r,argv[i])) panels=false;
    if(submitted && stop && !detroitvr::OpenXRRuntimeTestHarness::stop_preview(r)) {
        std::cerr<<"Isolated stop test failed.\n";
        panels=false;
    }
    r.shutdown();
    if(!submitted) {
        std::cerr<<"No two-view projection was accepted. Empty frames do not count.\n";
        return 1;
    }
    std::cerr<<"OpenXR shutdown returned.\n";
    return panels ? 0 : 1;
} catch(const std::exception& e) {
    std::cerr<<e.what()<<'\n';
    return 2;
}
