#include "runtime/OpenXRRuntime.hpp"
#include "runtime/StockAtlasViews.hpp"
#include "runtime/StockMonoUi.hpp"
#include "runtime/StockDisplayLaunch.hpp"
#include "runtime/StockDisplayMode.hpp"
#include "common/Log.hpp"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <thread>
#include <utility>

namespace detroitvr::log {
void write(Level, std::string_view line) {std::clog<<line<<'\n';}
}

namespace detroitvr {
struct OpenXRRuntimeTestHarness {
    // Test-only observability: forward Vulkan commands to the real driver and
    // verify which bytes feed each acquired image, without a GPU readback.
    struct Copy {
        VkDeviceSize offset{};
        VkImage target{};
        uint32_t pitch{};
        VkBuffer source{};
    };
    static inline PFN_vkCmdCopyBufferToImage copy_image;
    static inline PFN_vkCmdBlitImage blit_image;
    static inline std::array<Copy,2> copies;
    static inline unsigned copied,blitted;

    static VKAPI_ATTR void VKAPI_CALL copy(VkCommandBuffer cmd,VkBuffer src,VkImage dst,VkImageLayout layout,
                                         uint32_t count,const VkBufferImageCopy* region) {
        if(count==1 && copied<2)
            copies[copied]={region->bufferOffset,dst,region->bufferRowLength,src};
        copied+=count;
        copy_image(cmd,src,dst,layout,count,region);
    }
    static VKAPI_ATTR void VKAPI_CALL blit(VkCommandBuffer cmd,VkImage src,VkImageLayout sl,VkImage dst,VkImageLayout dl,
                                          uint32_t count,const VkImageBlit* region,VkFilter filter) {
        if(count==1 && blitted<2 && copies[blitted].target==src) {
            auto& eye=copies[blitted];
            eye.target=dst;
            eye.offset+=4*region->srcOffsets[0].x;
        }
        blitted+=count;
        blit_image(cmd,src,sl,dst,dl,count,region,filter);
    }

    // Only for SteamVR's isolated null driver. No game, camera receipts,
    // monitor, or headset is required. This tests transport, not gameplay.
    static bool valve(OpenXRRuntime& r,std::wstring_view mode,unsigned scale) {
        wchar_t manifest[1024]{};
        const auto n=GetEnvironmentVariableW(L"XR_RUNTIME_JSON",manifest,DWORD(std::size(manifest)));
        if(!n || n>=std::size(manifest) || !std::filesystem::path(manifest).is_absolute() ||
           !GetEnvironmentVariableW(L"VR_PATHREG_OVERRIDE",nullptr,0) ||
           !GetEnvironmentVariableW(L"VR_CONFIG_PATH",nullptr,0) ||
           !GetEnvironmentVariableW(L"VR_LOG_PATH",nullptr,0) || !valid_eye_scale(scale)) return false;
        const auto launch=display_launch({},{},{},manifest,{},{},mode,L"1");
        if(launch==StockDisplayLaunch::Invalid ||
           !SetEnvironmentVariableW(L"DETROITVR_OPENXR_MODE",std::wstring(mode).c_str()) ||
           !SetEnvironmentVariableW(L"DETROITVR_STEAMVR",L"1")) return false;
        stock_display_launch.store(launch);
        stock_synced_sequential.store(mode==L"Synced");
        r.m_headset.scale=uint8_t(scale);
        if(!r.load_openxr_loader() || !r.load_vulkan_loader() || !r.create_instance()) return false;
        if(std::string_view(r.m_headset.model.data())!="SteamVR/OpenXR : null" || !r.m_pair_pacing) {
            std::cerr<<"Not the expected isolated SteamVR null driver. No session created.\n";
            return false;
        }
        if(!r.create_vulkan_device() || !r.create_session() || !r.create_swapchains() ||
           r.m_headset.scale!=scale || r.m_swapchains[0].handle==r.m_swapchains[1].handle) return false;
        return stock_upload(r,mode,scale,false);
    }
    // Same uploader as the live stock path; synthetic colors do not issue a
    // camera receipt. Only the isolated simulator exercises the resolve here.
    static bool stock_upload(OpenXRRuntime& r,std::wstring_view mode,unsigned scale,bool resolve) {
        if(!r.m_pair_pacing || !r.m_swapchains[0].handle || !r.m_swapchains[1].handle ||
           r.m_swapchains[0].handle==r.m_swapchains[1].handle) return false;
        const bool packed=single_display(stock_display_launch.load());
        const bool mono=stock_mono();
        if(mono!=(mode==L"Mono") || (mono && !r.m_mono_project_ui)) return false;
        const bool g2=resolve && packed && GetEnvironmentVariableW(L"DETROITVR_TEST_G2",nullptr,0);
        const bool edge=g2 && GetEnvironmentVariableW(L"DETROITVR_RECONSTRUCTION",nullptr,0);
        const uint32_t width=g2 ? 1280:640,height=g2 ? 1440:360;
        if(g2) for(auto& sc:r.m_swapchains) if(sc.width!=2472 || sc.height!=2416) return false;
        const VkExtent2D extent{packed ? width*2 : width,height};
        if(!r.create_scene_upload(extent,VK_FORMAT_B8G8R8A8_UNORM)) return false;
        auto& upload=r.m_scene_upload;
        if(resolve && (!r.m_resolve.pipeline || !r.m_resolve.temporal || r.m_resolve.expand!=packed)) return false;
        const auto expanded=resolve && packed ? std::min({2*width,r.m_swapchains[0].width,r.m_swapchains[1].width}) : width;
        if(resolve && packed && expanded<=width) return false;
        auto* pixels=static_cast<uint32_t*>(upload.mapped);
        for(unsigned i=0;i<2;++i) {
            auto& eye=upload.stock[i];
            eye.scene={{},extent};
            eye.paired_atlas=packed;
            eye.centered_mono=mono;
            eye.schedule=eye.pair=1;
            for(unsigned y=0;y<height;++y)
                std::fill_n(pixels+y*extent.width+i*width*(packed ? 1 : height),width,i ? 0xff0e3124u : 0xff24310eu);
        }
        copy_image=std::exchange(r.m_vk_cmd_copy_buffer_to_image,copy);
        blit_image=std::exchange(r.m_vk_cmd_blit_image,blit);
        // Exercise the real controls and menu snapshot on the active runtime,
        // not OS keyboard events. Timing should only run on the Headset page.
        LiveControls controls;
        controls.configure({},true);
        StockPreferences settings;
        settings.rendering.eye_scale=uint8_t(scale);
        controls.restore(settings);
        controls.enable_render_page(false,true);
        auto input=[&](uint32_t keys) {
            auto update=controls.poll({true,false,false,keys},true);
            if(update.toggle_dialogue) r.cycle_stock_framing(update.reverse_framing);
            r.update_stock_menu(update);
            return update.page;
        };
        input(0);
        if(resolve) {
            // Reproduce two F8 presses before the first pair, then reload the
            // settings on the same runtime so a stale Wide request is observable.
            input(LiveControls::Dialogue);
            input(0);
            input(LiveControls::Dialogue);
            if(r.m_stock_camera.load().framing!=StockFraming::Wide) return false;
            const auto saved=controls.preferences();
            controls.configure({},true);
            controls.restore(saved);
            controls.enable_render_page(false,true);
            input(0);
            if(r.m_stock_camera.load().framing!=StockFraming::Full) return false;
            std::cerr<<"Simulator framing: Wide -> Full lens on reload\n";
        }
        if(input(LiveControls::RenderingMenu)!=LiveControls::Page::Rendering || r.m_performance_requested) return false;
        input(0);
        if(input(LiveControls::NextPage)!=LiveControls::Page::Headset || !r.m_performance_requested) return false;
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(15);
        unsigned accepted{};
        unsigned both_hands{};
        unsigned pointers{};
        unsigned documents{},screens{},guided{};
        bool restoredMenu{};
        const bool panels=resolve && packed && !r.m_motion.mode();
        while(accepted<60 && r.ready() && std::chrono::steady_clock::now()<deadline) {
            if(!r.poll_events()) return false;
            if(!r.m_session_running) {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
                continue;
            }
            XrFrameState frame{XR_TYPE_FRAME_STATE};
            XrFrameWaitInfo wait{XR_TYPE_FRAME_WAIT_INFO};
            XrFrameBeginInfo begin{XR_TYPE_FRAME_BEGIN_INFO};
            if(XR_FAILED(r.m_wait_frame(r.m_session,&wait,&frame)) ||
               XR_FAILED(r.m_begin_frame(r.m_session,&begin))) return false;
            r.observe_display_clock(frame);
            LiveControls::Input motion{};
            r.stock_motion_input(motion);
            if(motion.tracking==3) ++both_hands;
            input(0);
            // Exercise real panel submission and the return to projection.
            if(panels) {
                if(accepted==12) {input(LiveControls::Back);input(0);input(LiveControls::Document);}
                if(accepted==20) input(LiveControls::Theater);
                if(accepted==28) {input(LiveControls::Theater);input(0);}
                if(accepted==36) input(LiveControls::RenderingMenu);
            }
            XrFrameEndInfo end{XR_TYPE_FRAME_END_INFO};
            end.displayTime=frame.predictedDisplayTime;
            end.environmentBlendMode=r.m_environment_blend_mode;
            std::array<XrView,2> views{{{XR_TYPE_VIEW},{XR_TYPE_VIEW}}};
            XrViewLocateInfo locate{XR_TYPE_VIEW_LOCATE_INFO};
            locate.viewConfigurationType=XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
            locate.displayTime=end.displayTime;
            locate.space=r.m_local_space;
            XrViewState state{XR_TYPE_VIEW_STATE};
            uint32_t count{};
            constexpr auto valid=XR_VIEW_STATE_ORIENTATION_VALID_BIT|XR_VIEW_STATE_POSITION_VALID_BIT;
            if(!frame.shouldRender || XR_FAILED(r.m_locate_views(r.m_session,&locate,&state,2,&count,views.data())) ||
               count!=2 || (state.viewStateFlags&valid)!=valid) {
                if(XR_FAILED(r.m_end_frame(r.m_session,&end))) return false;
                continue;
            }
            if(packed && !atlas::parallel_render_views(views)) {
                r.m_end_frame(r.m_session,&end);
                std::cerr<<"Incompatible native eye basis.\n";
                return false;
            }
            CameraRenderPose center{};
            std::optional<StockMonoProjection> optics;
            if(mono) {
                if(!make_camera_render_pose(1,1,accepted+1,end.displayTime,state.viewStateFlags,views,
                    {{0,0,0,1},{}},center) || !(optics=StockMonoProjection::prepare(center))) return false;
            }
            XrSwapchainImageAcquireInfo acquire{XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
            std::array<uint32_t,2> indices{};
            for(unsigned i=0;i<2;++i) {
                const auto& sc=r.m_swapchains[i];
                if(XR_FAILED(r.m_acquire_swapchain_image(sc.handle,&acquire,&indices[i])) ||
                   indices[i]>=sc.images.size() || !r.wait_for_swapchain_image(sc.handle,"stock smoke")) return false;
            }
            std::array<XrExtent2Di,2> written{};
            copied=blitted=0;
            const uint64_t sequence=accepted+1;
            const uint64_t tick=(packed || mono) ? sequence : 2*sequence-1;
            if(resolve) for(unsigned eye=0;eye<2;++eye) {
                const auto source=tick+(packed || mono ? 0 : eye);
                upload.stock[eye].shot={1,1,1,1,1,1,sequence,source,source,frame.predictedDisplayTime};
            }
            if(!r.upload_sequential_scene_to_swapchains(indices,true,written)) return false;
            bool matched=copied==2 && (blitted==0 || blitted==2) && (scale==100 || blitted==2);
            std::array<XrCompositionLayerProjectionView,2> projections{};
            for(unsigned i=0;i<2;++i) {
                const auto& sc=r.m_swapchains[i];
                const auto& op=copies[i];
                const auto offset=mono ? 0 : resolve ? i*r.m_resolve.output_bytes : i*4ull*width*(packed ? 1 : height);
                matched &= op.offset==offset && op.source==(resolve ? r.m_resolve.result : upload.buffer) &&
                    op.target==sc.images[indices[i]].image && (blitted || op.pitch==(resolve ? 0u : extent.width)) &&
                    written[i].width==int32_t(blitted ? sc.width : expanded) &&
                    written[i].height==int32_t(blitted || edge ? sc.height : height);
                XrSwapchainImageReleaseInfo release{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
                if(XR_FAILED(r.m_release_swapchain_image(sc.handle,&release))) return false;
                auto& view=projections[i];
                view.type=XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW;
                view.pose=views[i].pose;
                view.fov=views[i].fov;
                view.subImage.swapchain=sc.handle;
                view.subImage.imageRect.extent=written[i];
                if(mono) {
                    view.pose=center.views[i].pose;
                    matched &= optics->crop(i,written[i],view.subImage.imageRect,view.fov);
                }
            }
            XrCompositionLayerProjection layer{XR_TYPE_COMPOSITION_LAYER_PROJECTION};
            layer.space=r.m_local_space;
            layer.viewCount=2;
            layer.views=projections.data();
            const XrCompositionLayerBaseHeader* layers[5]{reinterpret_cast<const XrCompositionLayerBaseHeader*>(&layer),nullptr};
            end.layerCount=matched ? 1 : 0;
            end.layers=layers;
            XrCompositionLayerQuad quad{XR_TYPE_COMPOSITION_LAYER_QUAD};
            StockMonoUi panel;
            if(resolve && (mono || r.m_motion.mode())) {
                if(!accepted) {
                    r.m_ui_quad_enabled=true;
                    r.m_ui_width=1280;r.m_ui_height=720;
                    r.m_ui_rgba.resize(1280*720*4);
                }
                const auto menu=r.m_stock_menu.snapshot();
                if(!menu || !r.upload_ui_overlay(menu) || !r.make_settings_quad(views,quad)) return false;
                const auto cursor=r.m_uploaded_reticle;
                if(cursor.radius) {
                    if(cursor.x<0 || cursor.y<0 || uint32_t(cursor.x)>=r.m_ui_width ||
                       uint32_t(cursor.y)>=r.m_ui_height) return false;
                    const auto at=(size_t(cursor.y)*r.m_ui_width+cursor.x)*4;
                    const auto* src=static_cast<const uint8_t*>(r.m_ui_upload.mapped);
                    if(src[at]!=255 || src[at+1]!=255 || src[at+2]!=255 || src[at+3]!=255) return false;
                    ++pointers;
                }
                if(mono && accepted>=30) {
                    if(!panel.project(quad,views,r.m_local_space,r.m_view_space,r.m_ui_width,r.m_ui_height)) return false;
                    layers[1]=reinterpret_cast<const XrCompositionLayerBaseHeader*>(&panel.layer);
                } else layers[1]=reinterpret_cast<const XrCompositionLayerBaseHeader*>(&quad);
                if(matched) end.layerCount=2;
            }
            std::array<XrCompositionLayerQuad,4> extras{};
            if(panels && accepted>=12 && accepted<28) {
                if(!r.extra_layers(layer,end,layers,extras,true)) return false;
                if(accepted<20 && end.layerCount==1 && extras[0].eyeVisibility==XR_EYE_VISIBILITY_BOTH) ++documents;
                if(accepted>=20 && end.layerCount==2 && extras[0].eyeVisibility==XR_EYE_VISIBILITY_LEFT &&
                   extras[1].eyeVisibility==XR_EYE_VISIBILITY_RIGHT) ++screens;
            }
            if(panels && accepted>=28 && accepted<36) {
                // Deterministic hand poses, real swapchain uploads, composition
                // and rejection of stale poses. Never send host input.
                if(accepted==28) {
                    r.m_ui_quad_enabled=true;
                    r.m_ui_width=1280;r.m_ui_height=720;
                    r.m_ui_rgba.resize(1280*720*4);
                }
                auto& actions=r.m_motion;
                auto& f=actions.guide;
                f.head=views[0].pose;
                f.head_valid=true;f.time=end.displayTime;f.epoch=r.m_private_space_epoch;
                for(unsigned i=0;i<2;++i) {
                    f.hands[i].aim=f.head;
                    f.hands[i].aim.position.x+=i ? .22f:-.22f;
                    f.hands[i].aim.position.y-=.18f;
                    f.hands[i].aimed=true;
                }
                actions.playing=true;
                actions.presented(motion::Content::World,end.displayTime);
                auto x=r.m_experience.load();x.aim=2;r.m_experience.store(x);
                if(actions.guide_frame(f.time+71'000'000,2) || actions.guide_frame(f.time,1) ||
                   !r.extra_layers(layer,end,layers,extras,accepted==28) ||
                   end.layerCount!=std::min(5u,r.m_layer_limit) || !r.m_uploaded_guide) {
                    std::cerr<<"Guide mismatch: frame="<<accepted<<" submitted="<<end.layerCount
                             <<" cap="<<r.m_layer_limit<<" uploaded="<<r.m_uploaded_guide<<"\n";
                    return false;
                }
                ++guided;
                actions.playing=false;
                actions.presented(motion::Content::None,end.displayTime);
            }
            // The ImGui snapshot is produced by a worker, not the input poll.
            if(panels && accepted>=36 && !restoredMenu)
                if(auto menu=r.m_stock_menu.snapshot())
                    restoredMenu=r.upload_ui_overlay(menu) && !r.m_uploaded_guide;
            const auto result=r.m_end_frame(r.m_session,&end);
            if(result!=XR_SUCCESS || !matched) {
                std::cerr<<"Transfer match="<<matched<<" xrEndFrame="<<result<<"\n";
                return false;
            }
            if(resolve && r.m_motion.mode()) r.controller_surface(true,end.displayTime,&quad);
            if(resolve) r.m_resolve.history.delivered(sequence,tick,true);
            ++accepted;
        }
        if(panels) {
            std::cerr<<"Simulator optional layers: documents="<<documents<<" stereoScreens="<<screens<<" guidePairs="<<guided<<"\n";
            if(documents!=8 || screens!=8 || guided!=8 || !restoredMenu) return false;
        }
        const bool snapshot=bool(r.m_stock_menu.snapshot());
        if(r.m_motion.mode())
            std::cerr<<"Controller mode="<<int(r.m_motion.mode())<<" trackedHandPairs="<<both_hands
                     <<" settingsPointers="<<pointers<<"\n";
        const auto timers=r.m_stock_outcomes.gpu_upload_samples;
        input(LiveControls::Back);
        if(resolve) {
            const auto& o=r.m_stock_outcomes;
            const bool clarity=GetEnvironmentVariableW(L"DETROITVR_CLARITY",nullptr,0)!=0;
            const bool motion=GetEnvironmentVariableW(L"DETROITVR_REPROJECT",nullptr,0)!=0;
            std::cerr<<"Simulator stock: resolved="<<o.resolved<<" temporal="<<o.blended<<" reconstructed="<<o.wide_tiles
                <<" clarity="<<r.m_resolve.history.layout.clarity<<" motion="<<r.m_resolve.history.layout.motion<<"\n";
            if(r.m_resolve.history.layout.motion!=uint32_t(motion)) return false;
            if(r.m_resolve.history.layout.clarity!=uint32_t(clarity)) return false;
            if(o.resolved!=accepted || o.wide_tiles!=(packed ? accepted : 0)) return false;
            // Synthetic host colors deliberately have no certified geometry.
            if(edge ? (o.edge_pairs!=accepted || o.blended || o.guided_pairs) : !o.blended) return false;
            if(g2) std::cerr<<"G2 tile=1280x1440 output=2472x"<<(edge ? 2416 : 1440)
                           <<" edge2D="<<o.edge_pairs<<" guided="<<o.guided_pairs<<"\n";
        }
        std::cerr<<(resolve ? "Simulator stock: " : "SteamVR null: ")
                 <<(mono ? "Mono" : packed ? "Native" : mode==L"AFR" ? "AFR" : "Synced")<<" accepted="<<accepted
                 <<" scale="<<scale<<"% "<<(blitted ? "blit" : "direct")<<" cadence_x10="<<r.m_predicted_hz.load()
                 <<" display_x10="<<r.m_refresh_hz.load()<<" headsetPage="<<snapshot<<" gpuTimings="<<timers<<"\n";
        return accepted==60 && r.m_predicted_hz.load()!=0 && snapshot && !r.m_stock_menu.snapshot() &&
            !r.m_performance_requested && (!r.m_upload_timing.pool || timers>0);
    }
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
        unsigned inputs{},points{},clicks{},overlays{},presses{};
        LiveControls::Update controls{};
        controls.foreground=true;
        const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(3);
        for(;;) {
            // Simulate a completed game copy. Use the same XR worker as
            // Present; calling xrEndFrame directly here masks handoff bugs.
            std::unique_lock lock{r.m_frame_call_mutex};
            if(!r.m_stock_worker_active) {
                if(slot.serial && r.m_ui_image_ready && !r.m_ui_upload_dirty &&
                    !r.m_stock_panel_pending && r.m_ui_capture_sequence==slot.serial) {
                    ++accepted;
                    overlays+=r.m_uploaded_reticle.radius>0;
                    presses+=r.m_uploaded_reticle.pressed;
                }
                if(r.m_motion.mode()) {
                    const auto sample=r.m_motion.take_activity();
                    inputs+=sample.panels;
                    points+=sample.moves;
                    clicks+=sample.clicks;
                    if(sample.world || sample.blocked) return false;
                    r.update_stock_menu(controls);
                }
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
        if(r.m_motion.mode()==2) {
            std::cerr<<"Simulated panel inputs="<<inputs<<" moves="<<points<<" clicks="<<clicks
                     <<" reticles="<<overlays<<" pressed="<<presses<<"\n";
            if(!inputs || (points && !overlays) || (clicks && !presses)) return false;
        }
        return accepted>1 && r.m_ui_image_ready && !r.m_ui_upload_dirty &&
            r.m_ui_swapchain.width==extent.width && r.m_ui_swapchain.height==extent.height;
    }
};
}

// Explicit virtual-headset tests, never invoked by the default CTest suite.
int wmain(int argc,wchar_t** argv) try {
    if(argc==4 && std::wstring_view(argv[1])==L"--steamvr-test") {
        detroitvr::OpenXRRuntime r;
        const auto ok=detroitvr::OpenXRRuntimeTestHarness::valve(r,argv[2],std::stoul(argv[3]));
        r.shutdown();
        return ok ? 0 : 1;
    }
    const bool legacy=argc>2 && std::wstring_view(argv[2])==L"--legacy-rgba";
    const int option=legacy ? 3 : 2;
    const bool pair=argc>option && std::wstring_view(argv[option])==L"--pair";
    const bool resolve=argc>option && std::wstring_view(argv[option])==L"--stock-resolve";
    if(argc<2 || ((pair || resolve) && argc!=option+2)) {
        std::cerr<<"usage: DetroitVROpenXRTransportSmoke <portable openxr_simulator.json> "
                   "[--legacy-rgba] [--stock-resolve Native|Synced|AFR|Mono | --pair matrix.pair | [--test-stop] [width-height-bgra.bin ...]]\n";
        return 2;
    }
    const auto manifest=std::filesystem::canonical(argv[1]);
    if(manifest.filename()!=L"openxr_simulator.json" || !std::filesystem::is_regular_file(manifest) ||
        !SetEnvironmentVariableW(L"XR_RUNTIME_JSON",manifest.c_str())) return 2;
    detroitvr::OpenXRRuntime r;
    if(legacy) detroitvr::OpenXRRuntimeTestHarness::require_legacy_rgba(r);
    if(resolve) {
        const std::wstring_view mode=argv[option+1];
        if((mode!=L"Native" && mode!=L"Synced" && mode!=L"AFR" && mode!=L"Mono") ||
           !GetEnvironmentVariableW(L"SIMXR_DATA_DIR",nullptr,0) ||
           !SetEnvironmentVariableW(L"SIMXR_AUTOMATION_ONLY",L"1") ||
           !SetEnvironmentVariableW(L"DETROITVR_SIMULATE_WMR_PACING",L"1") ||
           !SetEnvironmentVariableW(L"DETROITVR_GPU_COPY",L"1") ||
           !SetEnvironmentVariableW(L"DETROITVR_STABLE_COLOR",L"1")) return 2;
        if(mode==L"Native" && !SetEnvironmentVariableW(L"DETROITVR_EXPAND_TILES",L"1")) return 2;
        if(mode==L"Mono" && (!SetEnvironmentVariableW(L"DETROITVR_SIMULATOR_REPEAT",L"mono") ||
            !SetEnvironmentVariableW(L"DETROITVR_MONO_UI",L"1"))) return 2;
        using Route=detroitvr::StockDisplayLaunch;
        detroitvr::stock_display_launch.store(mode==L"Native" ? Route::NativeFrame :
            mode==L"Mono" ? Route::MonoSimulator : mode==L"Synced" ? Route::Simulator : Route::Off);
        detroitvr::stock_synced_sequential.store(mode==L"Synced");
    }
    if(!r.initialize()) return 1;
    if(!detroitvr::OpenXRRuntimeTestHarness::simulator_selected(r)) {
        r.shutdown();
        std::cerr<<"The selected runtime did not identify itself as a simulator. No frames submitted.\n";
        return 2;
    }
    if(resolve) {
        const bool ok=detroitvr::OpenXRRuntimeTestHarness::stock_upload(r,argv[option+1],100,true);
        r.shutdown();
        return ok ? 0 : 1;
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
