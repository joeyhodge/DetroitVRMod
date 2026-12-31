#pragma once
#include "DesktopSession.hpp"
#include <imgui.h>
#include <cstdio>

namespace detroitvr::desktop {
namespace ui=ImGui;
inline constexpr ImU32 text=IM_COL32(235,242,249,255), muted=IM_COL32(156,176,194,255);
inline constexpr ImU32 tile=IM_COL32(29,41,55,255), hover=IM_COL32(39,58,73,255);
inline constexpr ImU32 sea=IM_COL32(98,232,218,255), selected=IM_COL32(23,58,66,255);
inline constexpr ImU32 rule=IM_COL32(50,69,86,255), navy=IM_COL32(11,19,29,255);
inline constexpr ImU32 gold=IM_COL32(255,191,107,255);

inline void style(float scale) {
    auto& s=ui::GetStyle();
    s=ImGuiStyle{};
    s.FontSizeBase=17;
    s.FontScaleDpi=scale;
    s.FramePadding={12,7};
    s.WindowPadding={0,0};
    s.ItemSpacing={10,10};
    s.ItemInnerSpacing={9,5};
    s.FrameRounding=s.PopupRounding=s.GrabRounding=5;
    s.ScrollbarSize=10;
    s.WindowBorderSize=0;
    s.ScaleAllSizes(scale);
    auto set=[&](ImGuiCol id,ImU32 c){s.Colors[id]=ui::ColorConvertU32ToFloat4(c);};
    set(ImGuiCol_Text,text);set(ImGuiCol_TextDisabled,muted);
    set(ImGuiCol_WindowBg,IM_COL32(17,27,39,255));set(ImGuiCol_ChildBg,0);
    set(ImGuiCol_PopupBg,navy);set(ImGuiCol_Border,rule);set(ImGuiCol_Separator,rule);
    set(ImGuiCol_Button,tile);set(ImGuiCol_ButtonHovered,hover);set(ImGuiCol_ButtonActive,selected);
    set(ImGuiCol_FrameBg,tile);set(ImGuiCol_FrameBgHovered,hover);set(ImGuiCol_FrameBgActive,selected);
    set(ImGuiCol_SliderGrab,IM_COL32(32,101,112,255));set(ImGuiCol_SliderGrabActive,IM_COL32(39,113,121,255));set(ImGuiCol_CheckMark,sea);
    set(ImGuiCol_Header,selected);set(ImGuiCol_HeaderHovered,hover);set(ImGuiCol_HeaderActive,selected);
    set(ImGuiCol_PlotHistogram,sea);set(ImGuiCol_PlotLines,sea);set(ImGuiCol_NavCursor,sea);
}

struct Panel {
    Session& app;
    ImFont* bold{};
    float u{1};
    int page{};
    static constexpr const char* pages[]{"Launch","Graphics","Camera","HUD & text","Profiles","Diagnostics"};
    static constexpr const char* names[]{"Synced","Native","AFR","Mono"};
    static_assert(std::size(names)==std::size(modes));
    static constexpr const char* runtime_labels[]{"System OpenXR","SteamVR / OpenXR","Windows Mixed Reality","OpenXR Simulator"};
    void label(const char* s,float size=14,ImU32 color=muted) {
        ui::PushFont(bold,size);ui::PushStyleColor(ImGuiCol_Text,color);
        ui::TextUnformatted(s);ui::PopStyleColor();ui::PopFont();
    }
    void hint(const char* s) {
        ui::PushStyleColor(ImGuiCol_Text,muted);ui::PushTextWrapPos(0);
        ui::TextUnformatted(s);ui::PopTextWrapPos();ui::PopStyleColor();
    }
    void space(float h=4) {ui::Dummy({1,h*u});}
    float available() const {return ui::GetContentRegionAvail().x;}
    void at(float x,float y) const {ui::SetCursorPos({x*u,y*u});}
    bool primary(const char* title,float w,float h=42) {
        ui::PushStyleColor(ImGuiCol_Button,sea);ui::PushStyleColor(ImGuiCol_Text,navy);
        ui::PushStyleColor(ImGuiCol_ButtonHovered,IM_COL32(148,248,231,255));
        ui::PushStyleColor(ImGuiCol_ButtonActive,IM_COL32(63,192,187,255));
        ui::PushFont(bold,17);
        const bool pressed=ui::Button(title,{w*u,h*u});
        ui::PopFont();ui::PopStyleColor(4);
        return pressed;
    }
    void icon(ImDrawList* dl,ImVec2 p,int mode,ImU32 ink) {
        // Each diagram shows a game update, rather than a hardware promise.
        auto box=[&](float x,float y,float w,float h,ImU32 c) {
            dl->AddRect({p.x+x*u,p.y+y*u},{p.x+(x+w)*u,p.y+(y+h)*u},c,3*u,0,1.7f*u);
        };
        if(mode==0) {box(9,0,29,19,muted);dl->AddRectFilled({p.x,p.y+6*u},{p.x+31*u,p.y+29*u},tile);box(0,7,29,20,ink);}
        if(mode==1) {box(0,3,40,22,ink);dl->AddLine({p.x+20*u,p.y+4*u},{p.x+20*u,p.y+24*u},ink,1.7f*u);}
        if(mode==2) {box(0,3,17,22,ink);box(23,3,17,22,muted);}
        if(mode==3) {box(0,3,40,22,ink);dl->AddCircleFilled({p.x+20*u,p.y+14*u},4*u,ink);}
    }
    void sidebar(float height) {
        const auto p=ui::GetWindowPos();
        auto dl=ui::GetWindowDrawList();
        dl->AddRectFilled(p,{p.x+207*u,p.y+height},navy);
        dl->AddLine({p.x+207*u,p.y},{p.x+207*u,p.y+height},rule);
        const auto pt=[&](float x,float y) {return ImVec2{p.x+x*u,p.y+y*u};};
        dl->AddTriangle(pt(23,32),pt(54,32),pt(38.5f,59),sea,2.7f*u);
        dl->AddTriangleFilled(pt(32,37),pt(45,37),pt(38.5f,48),IM_COL32(71,158,189,255));
        at(66,29);label("DETROIT",23,text);ui::SameLine(0,3*u);label("VR",23,sea);
        at(68,56);label(app.select_required ? "SELECT GAME" :
            app.install.epic ? "EPIC    /    PC XR" : "STEAM    /    PC XR",12);
        at(25,105);label("WORKSPACE",13);
        for(int i=0;i<int(std::size(pages));i++) {
            float y=136+47.f*i;
            at(13,y);
            ui::PushID(i);
            bool clicked=ui::InvisibleButton("nav",{181*u,41*u},ImGuiButtonFlags_EnableNav);
            ui::PopID();
            if(clicked) page=i;
            const bool on=i==page;
            if(on || ui::IsItemHovered()) dl->AddRectFilled(pt(13,y),pt(194,y+41),on ? selected : tile,5*u);
            if(on) dl->AddRectFilled(pt(13,y+9),pt(16,y+32),sea,1*u);
            char num[4];
            std::snprintf(num,sizeof num,"%02d",i+1);
            at(26,y+13);label(num,13,on ? sea : muted);
            at(58,y+10);label(pages[i],17,on ? text : muted);
        }
        if(height/u>550) {
            at(24,height/u-117);label("INSERT",14,sea);
            at(24,height/u-95);label("In-headset settings",15);
            dl->AddLine(pt(24,height/u-58),pt(182,height/u-58),rule);
            at(24,height/u-40);label(DETROITVR_SERIES "   /   WINDOWS X64",12);
        }
    }
    void sdr_option() {
        if(app.hdr_blocked) label("DETROIT HDR DETECTED",14,gold);
        ui::Checkbox("Use SDR for this launch",&app.choice.temporary_sdr);
        if(app.choice.temporary_sdr)
            hint("Temporarily turns off HDR in Detroit only. Keep the console open until the game exits to restore it.");
        else if(app.hdr_blocked)
            hint("10-bit game output can leave the headset black. Turn HDR off in Detroit or use SDR once.");
        else ui::SetItemTooltip("For games with HDR enabled. Windows HDR and your headset settings stay unchanged.");
    }
    void launch() {
        auto& c=app.choice;
        const float select_w=available()-166*u;
        label("GAME INSTALLATION");
        ui::BeginDisabled(app.profile.dirty());
        ui::SetNextItemWidth(select_w);
        const char* edition=app.select_required ? "Select installation" :
            app.install.epic ? (app.install.dir.empty() ? "Epic Games   /   Automatic" : "Epic Games   /   Selected folder") :
                               (app.install.dir.empty() ? "Steam   /   Automatic" : "Steam   /   Selected folder");
        if(ui::BeginCombo("##edition",edition)) {
            for(bool epic:{false,true}) {
                const bool current=!app.select_required && app.install.epic==epic && app.install.dir.empty();
                if(ui::Selectable(epic ? "Epic Games   /   Automatic" : "Steam   /   Automatic",current) && !current)
                    app.select_install({epic,{}});
            }
            ui::EndCombo();
        }
        ui::SameLine();
        if(ui::Button("Browse...",{155*u,0})) app.browse();
        ui::SetItemTooltip("Select DetroitBecomeHuman.exe. The file identifies Steam or Epic.");
        if(ui::Button("Find installed games")) app.start(Task::Find);
        ui::SameLine();ui::Checkbox("Start client on launch",&app.choice.start_client);
        ui::SetItemTooltip("Open Steam or Epic if needed. You handle sign-in. No client starts during checks.");
        ui::EndDisabled();
        if(app.select_required) {hint("Select a store above or browse to the original executable.");return;}
        if(app.hdr_blocked || c.temporary_sdr) sdr_option();
        if(!app.install.dir.empty()) {
            const auto dir=app.install.dir.u8string();
            hint(reinterpret_cast<const char*>(dir.c_str()));
        }
        const bool epic=app.install.epic;
        label("OPENXR RUNTIME");
        ui::BeginDisabled(app.profile.dirty());
        ui::SetNextItemWidth(select_w);
        if(ui::Combo("##runtime",&c.runtime,runtime_labels,int(std::size(runtime_labels)))) app.reset();
        ui::EndDisabled();
        ui::SameLine();
        if(ui::Button(c.portable() ? "Detect headset" : "Check files",{155*u,0}))
            app.start(c.portable() ? Task::Detect : Task::Check);
        if(c.runtime==3) {
            if(ui::Button("Choose manifest...")) {
                auto path=choose_file(app.window,false,true);
                if(path.filename()==L"openxr_simulator.json") {
                    SetEnvironmentVariableW(L"DETROITVR_SIMULATOR_MANIFEST",path.c_str());
                    app.reset();
                }
            }
            ui::SameLine();hint("Isolated to this launcher process.");
        } else if(!app.id.empty() && app.checks.headset) {
            auto pos=app.output.find("OpenXR: ");
            while(pos!=std::string::npos) {
                const auto end=app.output.find('\n',pos);
                auto line=app.output.substr(pos,end-pos);
                if(line.find(" | ")!=std::string::npos) {hint(line.c_str()+8);break;}
                pos=app.output.find("OpenXR: ",pos+1);
            }
        } else hint(epic && c.runtime==2 ? "Start Mixed Reality Portal first. Try Native with Desktop output." :
            c.runtime==1 ? "Use SteamVR for this run only. The Windows default stays unchanged." :
            c.runtime==2 ? "Original WMR path. Start Mixed Reality Portal first." :
            "Uses the active PC runtime. Detection does not start Detroit.");
        space(6);label("RENDERING METHOD");
        const float w=(available()-3*ui::GetStyle().ItemSpacing.x)/4;
        auto dl=ui::GetWindowDrawList();
        for(int i=0;i<int(std::size(names));++i) {
            if(i) ui::SameLine();
            auto p=ui::GetCursorScreenPos();
            const ImVec2 end{p.x+w,p.y+118*u};
            if(ui::InvisibleButton(names[i],{w,118*u},ImGuiButtonFlags_EnableNav)) c.select_renderer(i);
            bool on=c.stereo==i;
            const ImU32 ink=on ? sea : muted;
            dl->AddRectFilled(p,end,on ? selected : ui::IsItemHovered() ? hover : tile,8*u);
            dl->AddRect(p,end,on ? sea : rule,8*u,0,1.2f*u);
            icon(dl,{p.x+15*u,p.y+15*u},i,ink);
            const ImVec2 dot{end.x-21*u,p.y+22*u};
            dl->AddCircle(dot,6*u,ink,20,1.3f*u);
            if(on) dl->AddCircleFilled(dot,3*u,ink);
            ui::PushFont(bold,w/u<196 ? 16 : 19);
            dl->AddText({p.x+15*u,p.y+57*u},text,names[i]);
            ui::PopFont();
            ui::PushFont(nullptr,15);
            dl->AddText({p.x+15*u,p.y+84*u},ink,
                i==0 ? "Sequential" : i==1 ? "Two tiles" : i==2 ? "Alternating" : "One view");
            ui::PopFont();
        }
        hint(c.stereo==0 ? "Two passes from one game update. Start here for an unfamiliar headset." :
            c.stereo==1 && c.multiview ? "Multiview requested for this launch only. Other passes keep the usual Native path." :
            c.stereo==1 ? "Both eyes share a frame. Each gets half the source width." :
            c.stereo==3 ? "Experimental. One head-tracked view, no binocular depth. UI options in Graphics." :
            "One eye per update. Moving subjects can differ slightly between eyes.");
        space(3);ui::Separator();space(0);
        label("OUTPUT");
        auto& framing=app.profile.value.current.framing;
        if(app.profile.writable && framing!=StockFraming::Full) {
            ui::AlignTextToFramePadding();
            ui::TextColored(ui::ColorConvertU32ToFloat4(gold),"3D starts letterboxed: %s",
                framing==StockFraming::Fitted ? "Fitted" : "Wide");
            ui::SameLine();
            if(ui::Button("Use Full lens")) framing=StockFraming::Full;
        }
        ui::Text("%s transfer     /     %s resolve     /     %u%% XR scale",transfers[c.transfer],resolves[c.resolve],
            unsigned(app.profile.value.rendering.eye_scale));
        if(c.large_native()) ui::Text("Native output request: %sp   /   %s per eye",nativeOutputs[c.output],
            perEye[c.output]);
        else if(c.scene) ui::TextColored({1.f,.75f,.42f,1.f},"Temporary scene scale: %s%%   /   Keep launch console open",sceneScales[c.scene]);
        if(ui::Button("Adjust graphics")) page=1;
        ui::SameLine();
        if(ui::Button("Check files only")) app.start(Task::Check);
        if(epic) {
            ui::SameLine();
            if(ui::Button("Launch flat (Epic)") && !game_open()) app.start(Task::FlatEpic);
        } else if(app.install.dir.empty()) {
            ui::SameLine();
            if(ui::Button("Launch flat via Steam") && !game_open()) app.open(L"steam://rungameid/1222140");
        }
        if(app.profile.dirty()) hint("Save or reload this profile before switching runtimes.");
        else if(!app.report.samples.empty()) {
            const auto& last=app.report.samples.back();
            space(1);label("LAST WORLD INTERVAL");
            ui::Text("%.1f pairs/s      %d ms queue p95      %.1f ms longest gap",last.rate(),last.queue_ms,last.gap_us*.001);
        }
    }
    bool can_edit() {
        if(app.profile.writable) return true;
        if(app.profile.file.empty()) {
            hint("Connect the headset to load the right settings. Existing headset profiles stay separate.");
            if(ui::Button("Detect headset")) app.start(Task::Detect);
        } else hint("Profile is unreadable or from a newer launcher. Move it to a backup before editing.");
        return false;
    }
    void graphics() {
        auto& c=app.choice;
        label("NATIVE PRESETS");
        const auto preset=[&](const char* title,unsigned index) {
            if(ui::Button(title)) {
                c.preset(index);
                if(index==2 && app.profile.writable) {
                    app.profile.value.current.hud.marker_zoom=2;
                    app.profile.value.rendering.eye_scale=100;
                }
                app.note(index==2 && !app.profile.writable ?
                    "Applied Ultra graphics. Detect headset first to also set 140% prompts." :
                    "Preset applied. Review changes and Save.");
            }
        };
        preset("Desktop",0);ui::SameLine();preset("Quality",1);ui::SameLine();preset("Reverb G2 / Ultra",2);
        ui::SetItemTooltip("Native 1440p, Auto, Balanced, game filters. Loaded headset: 100% XR and 140% prompts.");
        if(!c.portable() || !app.id.empty()) {
            ui::SameLine();if(ui::Button("Last successful")) app.restore_last();
            ui::SetItemTooltip("Restore launch settings for this runtime after a completed run with world frames.");
        }
        space();
        label("SCENE DETAIL");
        if(c.stereo==3) {
            constexpr const char* compositions[]{"Runtime quads","Per-eye projection (test)"};
            ui::SetNextItemWidth(260*u);ui::Combo("Mono UI",&c.mono_ui,compositions,2);
            hint("Menus and settings only. Subtitles and prompts stay in the centered game view.");
        }
        sdr_option();
        scene_resolution();
        transfer_and_quality();
    }
    void scene_resolution() {
        auto& c=app.choice;
        if(c.stereo==1) {
            constexpr const char* outputs[]{"Balanced  /  Desktop","Quality  /  2304 x 1296","Ultra  /  2560 x 1440",
                "Detail  /  2880 x 1620","Ultra+  /  3200 x 1800","4K test  /  3840 x 2160",
                "Wide  /  2688 x 1512","Wide+  /  3072 x 1728"};
            static_assert(std::size(outputs)==std::size(nativeOutputs));
            ui::SetNextItemWidth(260*u);ui::Combo("Native output",&c.output,outputs,int(std::size(outputs)));
            if(c.large_native()) {
                ui::Text("Requested per eye: %s",perEye[c.output]);
                if(c.output>=6) hint("Wide prioritizes horizontal detail under adaptive load. Use Reconstruct or FidelityFX. Camera FOV stays unchanged.");
                if(c.output>2) hint("Experimental. The startup memory check may select a lower tier. Return to Ultra if motion stutters.");
                hint("Needs 100% resolution scaling in Detroit. Desktop size stays the same. Check Diagnostics for actual resolution.");
            }
        }
        ui::BeginDisabled(c.large_native());
        constexpr const char* scales[]{"Game setting","110%","120%","125%","150%  /  Heavy"};
        static_assert(std::size(scales)==std::size(sceneScales));
        int game=0;
        ui::SetNextItemWidth(200*u);ui::Combo("Scene scale",c.large_native()?&game:&c.scene,scales,int(std::size(scales)));
        ui::EndDisabled();
        if(!c.large_native()) hint(c.scene ? "Renders more samples before downscaling. Temporarily edits GraphicOptions.JSON. Keep the console open until Detroit exits to restore the scale." :
            "Uses Detroit's own render resolution. Try 110% or 120% to reduce shimmer on distant edges at higher GPU cost.");
        ui::Checkbox("OpenXR controllers for settings",&c.motion_menu);
        if(c.motion_menu) {
            ui::Checkbox("Also control Detroit (experimental)",&c.motion_play);
            hint(c.motion_play ?
                "One launch. Sends keys and mouse to focused Detroit. Game menus: move a stick or hold right grip to aim. Right trigger clicks, left goes back. Right stick click opens settings." :
                "DetroitVR settings only. Click right stick to open, left to recenter. Aim and trigger to select. No game input.");
        } else c.motion_play=false;
        if(c.stereo==1) {
            ui::BeginDisabled(!c.can_multiview());
            ui::Checkbox("Native 2.4  /  Vulkan multiview (test)",&c.multiview);
            ui::EndDisabled();
            if(!c.can_multiview())
                hint("Use Game scale, Auto transfer, Balanced or FidelityFX, and any Native output except 4K.");
            else if(c.output>2 || c.resolve==9)
                hint("One launch. Use 100% game scale. Low VRAM pauses multiview; regular Native continues.");
            else hint("One launch. Use 100% game scaling. Unsupported devices and passes keep regular Native.");
            if(c.portable() && app.checks.headset) {
                const auto pos=app.output.find("Multiview GPU: ");
                if(pos!=std::string::npos) hint(app.output.substr(pos,app.output.find_first_of("\r\n",pos)-pos).c_str());
            }
        }
    }
    void transfer_and_quality() {
        auto& c=app.choice;
        space();ui::Separator();space();
        label("TRANSFER AND RESOLVE");
        ui::SetNextItemWidth(200*u);ui::Combo("Eye transfer",&c.transfer,transfers,2);
        ui::SetNextItemWidth(200*u);ui::Combo("Color resolve",&c.resolve,resolves,c.stereo==1 ? int(std::size(resolves)) : 7);
        if(c.resolve==4 || c.resolve==6 || c.resolve>=8) {
            ui::SetNextItemWidth(200*u);ui::Combo("GPU budget",&c.budget,budgets,int(std::size(budgets)));
            if(c.resolve>=8) {
                ui::Checkbox("Full-resolution HUD regions",&c.full_hud);
                if(c.full_hud) hint("Uses extra GPU time for current-frame text on reduced world frames. Requires compatible eye buffers.");
            }
            ui::SetNextItemWidth(200*u);ui::Combo("Budget reference (Hz)",&c.rate,rates,int(std::size(rates)));
            hint("Controls GPU time available for filtering. Does not change the headset refresh rate.");
        }
        constexpr const char* quality[]{"Game filters","8x anisotropy","16x anisotropy","16x  /  -0.25 mip","16x  /  -0.50 mip"};
        static_assert(std::size(quality)==std::size(textures));
        ui::SetNextItemWidth(200*u);ui::Combo("Distance detail",&c.texture,quality,int(std::size(quality)));
        if(c.texture) hint("Only bounded repeat samplers already using AF. Leave at Game filters if the panel darkens.");
        hint(c.transfer ? "Compatibility path. Both eyes go through host memory." :
            "Prefers shared GPU buffers with automatic fallback to host memory.");
        hint(c.resolve==9 ? "Experimental: AMD FSR2 kernels with DetroitVR history. Needs Auto transfer, motion and depth. Otherwise uses Reconstruct." :
            c.resolve==7 ? "Native: reconstruct both dimensions with edge-aware filtering. No history." :
            c.resolve==8 ? "Native test: depth-guided reconstruction on direct GPU transfers. Falls back to spatial filtering." :
            c.resolve==0 ? "Same-eye stabilization and Native width reconstruction." :
            c.resolve==1 ? "Native width reconstruction only. No effect on other modes." :
            c.resolve==2 ? "Same-eye stabilization only. History resets at camera cuts." :
            c.resolve==4 ? "Adaptive sheds history under sustained XR upload pressure." :
            c.resolve==6 ? "Experimental eye-local motion filtering and Clarity. Steps down under sustained upload pressure." :
            c.resolve==5 ? "Balanced plus eye-local detail enhancement for distant scenery. Does not change the game resolution." :
            "No filtering or vignette. Use for a comparison.");
        space();ui::Separator();space();
        label("HEADSET QUALITY");
        if(!can_edit()) return;
        auto& p=app.profile.value;
        auto& r=p.rendering;
        const auto preset=[&](const char* name,uint8_t percent) {
            if(ui::Button(name)) {r.eye_scale=percent; r.original_dof=false; c.transfer=0; c.resolve=0;}
        };
        preset("Compact  80%",80);ui::SameLine();preset("Balanced  100%",100);
        ui::SameLine();preset("Detail  110%",110);
        int scale=r.eye_scale/10;
        char percent[16];std::snprintf(percent,sizeof percent,"%d%%%%",r.eye_scale);
        ui::SetNextItemWidth(255*u);
        if(ui::SliderInt("XR target scale",&scale,6,12,percent,ImGuiSliderFlags_NoInput)) r.eye_scale=uint8_t(scale*10);
        ui::Checkbox("Use original depth of field",&r.original_dof);
        ui::Checkbox("Disable stable spectator output",&r.unmirrored);
        ui::Checkbox("Show pair statistics in headset",&p.performance);
        hint("XR scale leaves desktop resolution alone. 100% avoids an extra resize where supported. F7, then F10 shows live timing in VR.");
        auto& d=p.current.detail;
        ui::BeginDisabled(c.resolve==1 || c.resolve==3 || c.resolve==7);
        int sharp=d.sharp, history=d.stability;
        ui::SetNextItemWidth(205*u);
        if(ui::Combo("Sharpening",&sharp,"Use preset\0Off\0Mild\0Clarity\0Strong\0")) d.sharp=int8_t(sharp);
        ui::SetNextItemWidth(205*u);
        if(ui::Combo("History blend",&history,"Use preset\0Off\0Light\0Smooth\0")) d.stability=int8_t(history);
        ui::EndDisabled();
        hint("Use preset follows Color resolve. Strong can increase shimmer; Smooth can leave trails during movement.");
    }
    void slider(const char* name,int8_t& v,int lo,int hi,int base=0,int step=1,const char* fmt="%d") {
        int n=v;
        char display[32];
        std::snprintf(display,sizeof display,fmt,base+int(v)*step);
        ui::SetNextItemWidth(260*u);
        if(ui::SliderInt(name,&n,lo,hi,display,ImGuiSliderFlags_NoInput)) v=int8_t(n);
    }
    void camera() {
        if(!can_edit()) return;
        auto& p=app.profile.value.current;
        auto& cam=p.camera;
        label("CAMERA STARTING POINTS");
        const char* presets[]{"Seated","Standing","Cinema","Close-up"};
        for(int i=0;i<4;i++) {
            if(i) ui::SameLine();
            if(ui::Button(presets[i])) apply(p,Preset(i));
        }
        hint("Cinema adds damping and a light vignette without changing framing. Close-up moves the camera 10 cm forward.");
        slider("World scale",cam.world,-4,5,100,5,"%d%%%%");
        slider("Head translation",cam.travel,-5,2,100,10,"%d%%%%");
        slider("Vertical offset",cam.height,-10,10,0,1,"%+d cm");
        slider("Forward offset",cam.forward,-10,10,0,1,"%+d cm");
        slider("Side offset",cam.lateral,-20,20,0,1,"%+d cm");
        slider("Dolly",cam.dolly,-10,15,0,10,"%+d cm");
        hint("Dolly adds to forward offset. It does not move the actor or test for collisions. Start at zero.");
        space();label("MOTION COMFORT");
        slider("Yaw assist",cam.yaw,-4,4,0,5,"%+d%%%%");
        slider("Game camera bump filter",cam.bump,0,3);
        int guard=cam.guard;
        ui::SetNextItemWidth(260*u);
        if(ui::Combo("Shot guard",&guard,"Off\0Soft 6 cm\0Anchor\0Depth (Native)\0")) cam.guard=int8_t(guard);
        hint("Anchor removes lean. Depth tightens Soft near geometry when Native depth is available. Both preserve head turns and stereo. Not a collision guarantee.");
        int axis=cam.horizon;
        ui::SetNextItemWidth(260*u);
        if(ui::Combo("Horizon assist",&axis,"Off\0Y up\0Z up\0Cinema Y\0")) cam.horizon=int8_t(axis);
        slider("Cinematic leveling (F5)",cam.cinema,0,3);
        slider("Pitch trim",cam.pitch,-6,6,0,2,"%+d deg");
        hint("F5 reduces authored roll and pitch until toggled off. Pitch trim and offsets apply to all 3D shots, not headset tracking.");
        slider("Game camera damping",cam.damping,0,3);
        slider("Vignette",cam.vignette,0,3);
        hint("Yaw assist adds a small turn near center. Damping and bump filtering affect the game rig, not head tracking. Vignette needs a temporal preset.");
        if(ui::Button("Reset camera")) cam.reset_camera();
    }
    void hud() {
        if(!can_edit()) return;
        auto& p=app.profile.value.current;
        auto& h=p.hud;
        label("READING & INVESTIGATION");
        int framing=int(p.framing);
        ui::SetNextItemWidth(260*u);
        if(ui::Combo("Startup 3D framing",&framing,"Full lens\0Fitted\0Wide\0")) p.framing=StockFraming(framing);
        hint(framing ? "Starts letterboxed. HUD adjustments below affect Full lens only." :
            "Full lens fills the headset in 3D. F8 only changes the current session.");
        if(available()>=690*u) {
            const auto origin=ui::GetCursorScreenPos();
            const float side=185*u;
            const float x=origin.x+available()-side-20*u,y=origin.y+14*u;
            const auto center=ImVec2{x+side*.5f,y+side*.5f};
            const auto hud=stock_hud_bounds(h,false),sub=stock_hud_bounds(h,true);
            auto dl=ui::GetWindowDrawList();
            dl->AddRectFilled({x,y},{x+side,y+side},navy,9*u);
            dl->AddCircle(center,.47f*side,rule,52);
            dl->AddLine({x+9*u,center.y},{x+side-9*u,center.y},rule);
            const float dx=hud.half_width*side*.5f,dy=hud.half_height*side*.5f;
            const auto bottom=center.y+dy-hud.lift*side*.5f,top=bottom-2*dy;
            dl->AddRect({center.x-dx,top},{center.x+dx,bottom},muted);
            dl->AddRectFilled({center.x+dx*.42f,top+4*u},{center.x+dx-4*u,top+10*u},sea);
            dl->AddRectFilled({center.x-dx+4*u,bottom-10*u},{center.x-dx*.46f,bottom-4*u},sea);
            const float baseline=center.y+(.82f*sub.half_height-sub.lift)*side*.5f;
            dl->AddLine({center.x-sub.half_width*.34f*side,baseline},
                        {center.x+sub.half_width*.34f*side,baseline},gold,3*u);
            ui::PushFont(nullptr,14);
            dl->AddText({x,y+side+8*u},muted,"Full lens / 90 degree guide");
            dl->AddText({x,y+side+29*u},sea,"HUD");
            dl->AddText({x+52*u,y+side+29*u},gold,"Subtitles");
            ui::PopFont();
        }
        slider("Subtitle lift",h.subtitle_lift,-3,3,0,1,"%+d");
        slider("Subtitle inset",h.subtitle_fit,0,3);
        slider("Subtitle contrast",p.detail.contrast,0,3);
        slider("HUD plane",p.camera.hud_depth,-1,5,200,20,"%d cm");
        slider("HUD scale",h.hud_scale,-2,2,100,10,"%d%%%%");
        slider("HUD inset",h.inset,0,3);
        slider("Hint lift",h.hint_lift,0,3);
        slider("Marker depth: near / far",h.marker_relief,-3,3,0,1,"%+d");
        slider("Choices + prompts",h.marker_zoom,0,StockHudTuning::zoom_limit,100,20,"%d%%%%");
        if(app.choice.stereo==1) {
            bool plane=h.native_plane!=0;
            if(ui::Checkbox("Native prompts on HUD plane",&plane)) h.native_plane=int8_t(plane);
            hint("Try for double vision on a single prompt. Uses HUD plane distance. Leave off for world depth.");
        } else if(app.choice.stereo!=3) {
            bool shared=h.shared_markers!=0;
            if(ui::Checkbox("Shared marker input (Synced / AFR)",&shared)) h.shared_markers=int8_t(shared);
            hint("For doubled prompts drawn at the same position in both eyes. Leave off for correctly projected markers.");
        }
        int8_t boost=int8_t(p.boost);
        slider("LB / right-click boost",boost,0,2,0,10,"+%d%%%%");
        slider("Inspect: extra prompt size",p.detail.inspect_zoom,0,3,0,20,"+%d%%%%");
        slider("Dialogue size (F7)",p.dialogue_zoom,0,5,100,20,"%d%%%%");
        hint("F7 toggles dialogue size for the entire prompt. Investigation overrides it until released.");
        hint("Prompt zoom caps at 200%. Contrast needs a temporal preset and a matched subtitle strip in both eyes.");
        p.boost=uint8_t(boost);
        space();label("2D PANEL");
        auto& l=p.layout;
        ui::PushItemWidth(260*u);
        ui::SliderFloat("Safe fraction",&l.safe_fraction,.5f,.95f,"%.2f",ImGuiSliderFlags_AlwaysClamp);
        ui::SliderFloat("Width",&l.width,.25f,10,"%.2f m",ImGuiSliderFlags_AlwaysClamp);
        ui::SliderFloat("Distance",&l.distance,.25f,10,"%.2f m",ImGuiSliderFlags_AlwaysClamp);
        ui::SliderFloat("Vertical offset",&l.vertical_offset,-5,5,"%+.2f m",ImGuiSliderFlags_AlwaysClamp);
        ui::PopItemWidth();
        if(ui::Button("Reset HUD and panel")) {
            h={};p.boost=0;l={};p.camera.hud_depth=0;p.detail.inspect_zoom=p.detail.contrast=0;
            p.dialogue_zoom=StockPreset{}.dialogue_zoom;
        }
    }
    void profiles() {
        if(!can_edit()) return;
        auto& p=app.profile.value;
        label("ACTIVE PROFILE");
        auto name=app.profile.file.filename().string();
        ui::TextUnformatted(name.c_str());
        if(ui::Button("Import...")) app.exchange(false);
        ui::SameLine();if(ui::Button("Export...")) app.exchange(true);
        ui::SameLine();if(ui::Button("Reload saved settings")) {
            app.profile.load(app.root,app.choice,app.id,app.install.epic);
            app.note("Reloaded profile.");
        }
        space();label("CAMERA & HUD SLOTS");
        hint("Save a setup for walking, movies or inspection. Load a slot in VR from Profiles.");
        for(int i=0;i<3;++i) {
            ui::PushID(i);
            ui::AlignTextToFramePadding();
            const bool occupied=(p.occupied & (1<<i))!=0;
            ui::Text("Slot  %d",i+1);ui::SameLine(92*u);
            ui::BeginDisabled(!occupied);
            if(ui::Button("Load",{96*u,0})) {p.selected=uint8_t(i);p.current=p.saved[i];}
            ui::EndDisabled();ui::SameLine();
            if(ui::Button(occupied ? "Replace" : "Store",{96*u,0})) {
                p.selected=uint8_t(i);p.saved[i]=p.current;p.occupied|=uint8_t(1<<i);
            }
            ui::SameLine();ui::TextDisabled("%s",occupied ? "Saved" : "Empty");
            ui::PopID();
        }
        space();label("CONTROLLER    /    L3 + R3");
        auto action=[&](const char* key,StickAction& a) {
            int n=int(a);ui::SetNextItemWidth(220*u);
            if(ui::Combo(key,&n,"Menu\0Recenter\0Framing\0Stats\0Disabled\0Dialogue size\0Document viewer\0")) a=StickAction(n);
        };
        action("Tap",p.shortcuts.tap);action("Hold",p.shortcuts.hold);
        int ms=p.shortcuts.tenths;
        char hold[20];std::snprintf(hold,sizeof hold,"%d ms",ms*100);
        ui::SetNextItemWidth(220*u);
        if(ui::SliderInt("Hold time",&ms,5,15,hold,ImGuiSliderFlags_NoInput)) p.shortcuts.tenths=uint8_t(ms);
        space();label("READING, SCENE AND CONTROLLERS");
        auto combo=[&](const char* name,int8_t& field,const char* options) {
            int n=field;ui::SetNextItemWidth(220*u);
            if(ui::Combo(name,&n,options)) field=int8_t(n);
        };
        auto& x=p.experience;
        combo("Shot comfort",x.comfort,"Manual\0Steady\0Comfort\0Automatic\0");
        combo("Temporal detail",x.detail,"As launched\0Performance\0Balanced\0Quality\0Ultra quality\0Native AA\0");
        combo("Reflection balance",x.reflections,"As launched\0Water\0Reflect + FX\0");
        combo("Reader placement",x.follow,"Anchored\0Follow headset\0");
        int zoom=x.zoom;
        char text[16];std::snprintf(text,sizeof text,"%d%%",100+25*zoom);
        ui::SetNextItemWidth(220*u);
        if(ui::SliderInt("Document zoom",&zoom,0,12,text,ImGuiSliderFlags_NoInput)) x.zoom=int8_t(zoom);
        hint("F4 magnifies a document. F3 opens a stereo screen. Change position in VR under Documents.");
        combo("Stick turn",p.motion.snap,"Smooth\0Small step\0Medium step\0Large step\0");
        combo("Walking reference",p.motion.relative,"Game\0Controller\0");
        combo("Aim guide",x.aim,"Hidden\0Inspect\0Tracked\0");
        hint("Hand options need OpenXR gameplay controls. The aim guide shows orientation, not a game hit test.");
    }
    void diagnostics() {
        auto& report=app.report;
        label("MOST RECENT SESSION");
        if(ui::Button("Refresh")) report.refresh(app.root/L"runs",app.install.epic);
        if(!report.log.empty()) {
            ui::SameLine();if(ui::Button("Open log")) app.open(report.log);
            ui::SameLine();if(ui::Button("Session folder")) app.open(report.log.parent_path());
            const auto file=report.log.parent_path().filename().u8string();
            hint(reinterpret_cast<const char*>(file.c_str()));
        }
        if(report.output.format>0) {
            ui::Text("Last game output: Vulkan format %d",report.output.format);
            if(report.output.color_space>=0) {
                ui::SameLine();ui::Text(" /  Color space %d",report.output.color_space);
            }
            if(report.output.packed_10bit()) {
                label("UNSUPPORTED 10-BIT GAME OUTPUT",14,gold);
                hint("Disable HDR in Detroit or select Graphics > Use SDR for this launch. Headset detection alone does not test image delivery.");
            }
        }
        if(report.panelCount) {
            ui::Text("Menu: %d source checks   /   peak channel %d of 255",report.panelCount,report.panelPeak);
            if(report.panelPeak<=12) hint("Only dark panel samples. A loading fade can do this; check again at the menu.");
        }
        if(!report.samples.empty() && ui::Button("Copy timing CSV")) {
            ui::SetClipboardText(report.timeline().c_str());app.note("Recent gameplay timings copied, without IDs or paths.");
        }
        const auto& q=report.quality;
        if(q.requested) {
            ui::Text("Native startup: %dp requested   /   %dp selected   /   %d MiB free",q.requested,q.selected,q.available_mib);
            if(q.requested>q.selected) hint("Device limits or available memory reduced the requested tier.");
        }
        if(q.sampler) ui::Text("Confirmed texture sampler: %.1fx   /   Mip bias %.2f",q.sampler,q.bias);
        if(q.fallback) hint("Some filters could not be applied. Affected samplers kept the game settings.");
        const auto& mv=report.multiview;
        if(!mv.unavailable.empty()) {
            ui::TextWrapped("Regular Native (multiview unavailable): %s",mv.unavailable.c_str());
        } else if(mv.cooling) {
            hint("Multiview paused for VRAM. Regular Native stereo continues while memory recovers.");
        } else if(mv.batch) {
            if(mv.passed) hint("Multiview confirmed by GPU on eligible batches. Other passes keep Native.");
            else if(mv.recorded) hint("Multiview recorded. No guarded GPU passes confirmed in this sample.");
            else hint("Multiview armed. No eligible batch recorded in this sample.");
            ui::Text("Guard: %u passed since arm   /   %u lifetime fallbacks   /   Peak %u MiB",mv.passed,mv.fallback,mv.peak);
            if(mv.pressure || mv.pool || mv.errors)
                ui::TextColored(ui::ColorConvertU32ToFloat4(gold),"Cache pressure %u    Tracking limit %u    Allocation failures %u",mv.pressure,mv.pool,mv.errors);
        } else if(mv.audit) hint("Multiview audit only. Rendering stayed on regular Native.");
        else if(mv.armed) hint("Multiview armed. No completed GPU guard counts in this log sample.");
        if(report.samples.empty()) hint("No complete 3D intervals in the latest log tail.");
        else {
            float samples[90]{},peak=60;
            int n=0;
            int64_t elapsed{},pairs{};
            int64_t triples{},reboundL{},reboundR{},reboundBoth{},flickerL{},flickerR{},flickerBoth{},split{};
            int64_t checks{},exposure{},unresolved{};
            int longest{},handoff{};
            for(const auto& i:report.samples) {
                samples[n++]=i.rate();peak=std::max(peak,i.rate());
                elapsed+=i.ms;pairs+=i.pairs;
                triples+=i.triples;split+=i.split;
                checks+=i.checks;exposure+=i.exposure;unresolved+=i.unresolved;
                reboundL+=i.reboundL;reboundR+=i.reboundR;reboundBoth+=i.reboundBoth;
                flickerL+=i.flickerL;flickerR+=i.flickerR;flickerBoth+=i.flickerBoth;
                longest=std::max(longest,i.gap_us);handoff=std::max(handoff,i.handoff_us);
            }
            ui::PlotHistogram("##pairs",samples,n,0,"Fresh pairs / second",0,peak*1.1f,{-1,102*u});
            ui::Text("Chart: %.1f pairs/s over %.1f s    Max gap %.1f ms    Max XR handoff %.1f ms",
                1000.0*pairs/elapsed,elapsed*.001,longest*.001,handoff*.001);
            if(triples || split || checks) {
                ui::Text("Brightness: %lld triplets   /   %lld screen differences (%lld inconclusive)",triples,split,unresolved);
                if(checks) ui::Text("Stereo lighting: %lld differences in %lld matched views",exposure,checks);
                ui::Text("Left / right / both:   reversals %lld / %lld / %lld     alternating %lld / %lld / %lld",
                    reboundL,reboundR,reboundBoth,flickerL,flickerR,flickerBoth);
                hint("Sampled before overlays, not inside the headset. Camera movement can also trigger these counts.");
            }
            const auto& s=report.samples.back();
            int64_t dark{},expired{},stalls{};
            for(const auto& item:report.samples) {
                dark+=item.dark;expired+=item.expired;stalls+=item.gap_us>100000;
            }
            ui::Text("Expired %lld   /   dark samples %lld   /   intervals over 100 ms gap %lld",expired,dark,stalls);
            if(s.vram_mib) ui::Text("Device-local usage %d MiB",s.vram_mib);
            ui::Text("Last 3D interval:  %.1f pairs/s     Queue p95 %d ms     Longest gap %.1f ms",s.rate(),s.queue_ms,s.gap_us*.001);
            ui::Text("GPU sources %d      Host sources %d      Direct resolves %d",s.gpu,s.host,s.direct);
            if(s.edge) {
                ui::Text("Edge %d     Depth %d     Velocity %d     History %d",s.edge,s.depth,s.velocity,s.guided);
                ui::Text("HUD %d     Composited %d     Reader %d     Mirrors %d",s.hud,s.composite,s.reader,s.mirror);
                if(s.patches) ui::Text("Full-resolution HUD patches per eye: %d",s.patches);
                if(s.fx || s.fx_fallback)
                    ui::Text("FidelityFX pairs %d     Fallback %d",s.fx,s.fx_fallback);
                hint("Last 3D sample. History may be rejected on individual pixels, camera cuts or missing depth.");
            }
            if(s.restarts) ui::Text("Fresh camera reservations after an idle gap: %d",s.restarts);
            if(s.targets) {
                ui::Text("Pose target lag p50: %d ms before / %d ms after    Adjusted %d of %d",
                    s.base_ms,s.lag_ms,s.advanced,s.targets);
                hint("Compared with the runtime's display target, not physical headset latency.");
            }
            if(report.delivered) {
                const auto& d=*report.delivered;
                ui::Text("Native per eye: %d x %d rendered  /  %d x %d sent to XR resolve",
                    d.world.width,d.world.height,d.tile.width,d.tile.height);
                if(d.tile.width<d.world.width || d.tile.height<d.world.height)
                    hint("The game reduced the scene before the XR copy.");
                ui::Text("Submitted XR rects: %d x %d left   /   %d x %d right",
                    d.left.width,d.left.height,d.right.width,d.right.height);
            } else if(report.raster) ui::Text("Native scene per eye: %d x %d   /   Last matching depth and color",
                report.raster->width,report.raster->height);
            if(report.areaColor) ui::TextUnformatted("Current-frame area filter observed on the GPU queue.");
            if(s.upload_us) ui::Text("Upload: %.2f ms",s.upload_us*.001);
            if(s.temporal || s.motion || s.contrast)
                ui::Text("History blends %d     Motion filter %d     Subtitle contrast %d",s.temporal,s.motion,s.contrast);
            hint("Up to 90 recent world intervals. Pauses and panels excluded. Not a headset refresh measurement.");
        }
        space();ui::Separator();space();
        label("LAUNCH CHECK");
        ui::BeginDisabled(app.playing || app.process);
        if(ui::Button("Check installation")) app.start(Task::Check);
        ui::SameLine();
        if(ui::Button("Epic inventory")) app.start(Task::EpicInventory);
        if(app.choice.portable()) {
            ui::SameLine();
            if(ui::Button("Detect headset")) app.start(Task::Detect);
        }
        ui::EndDisabled();
        if(app.task==Task::EpicInventory) hint("Epic inventory only. This does not switch the game used for VR.");
        if(!app.output.empty()) {
            ui::PushTextWrapPos(0);ui::TextUnformatted(app.output.c_str());ui::PopTextWrapPos();
        }
    }
    void draw() {
        auto size=ui::GetIO().DisplaySize;
        ui::SetNextWindowPos({0,0});ui::SetNextWindowSize(size);
        ui::Begin("Detroit VR",nullptr,ImGuiWindowFlags_NoDecoration|ImGuiWindowFlags_NoSavedSettings|ImGuiWindowFlags_NoMove);
        sidebar(size.y);
        at(238,25);label(pages[page],32,text);
        auto dl=ui::GetWindowDrawList();
        const bool epic=page==5 && app.task==Task::EpicInventory;
        auto badge=app.process ? (app.task==Task::Launch ? "SESSION ACTIVE" : "CHECKING") :
            app.profile.dirty() ? "UNSAVED CHANGES" : epic ? "EPIC FILES ONLY" :
            app.checks.files ? (app.install.epic ? "EPIC CHECKED" : "STEAM CHECKED") :
            app.checks.headset ? "HEADSET FOUND" : "PRE-LAUNCH";
        const auto ink=app.profile.dirty() ? gold : sea;
        ui::PushFont(bold,14);
        const float x=size.x-32*u-ui::CalcTextSize(badge).x;
        dl->AddCircleFilled({x-13*u,44*u},4*u,ink);
        dl->AddText({x,36*u},ink,badge);
        ui::PopFont();
        at(238,78);ui::Separator();
        at(238,100);
        ui::PushID(page);
        ui::BeginChild("page",{-30*u,-106*u});
        ui::PushID(page);
        ui::BeginDisabled((app.process || app.playing) && page!=5);
        const auto previous=app.choice;
        switch(page) {
        case 0: launch();break;case 1: graphics();break;case 2: camera();break;
        case 3: hud();break;case 4: profiles();break;case 5: diagnostics();break;
        }
        if(app.choice.multiview && !app.choice.can_multiview()) app.choice.multiview=false;
        if(previous!=app.choice) app.checks.files=false;
        ui::EndDisabled();ui::PopID();
        ui::EndChild();ui::PopID();
        at(238,size.y/u-93);ui::Separator();
        at(238,size.y/u-75);
        ui::BeginChild("message",{-335*u,64*u});
        ui::PushStyleColor(ImGuiCol_Text,app.error ? gold : muted);ui::PushTextWrapPos(0);
        ui::TextUnformatted(app.playing ? "Detroit is running. Close the game before editing." : app.status.c_str());
        ui::PopTextWrapPos();ui::PopStyleColor();ui::EndChild();
        at(size.x/u-313,size.y/u-69);
        ui::BeginDisabled(app.process || app.playing || app.select_required);
        if(ui::Button("Save",{88*u,42*u})) app.save();
        ui::SameLine();
        if(epic) {
            if(primary("Back to Launch",185)) page=0;
        } else if(primary(app.choice.runtime==3 ? "Start simulator" : "Launch VR   >",185)) app.start(Task::Launch);
        ui::EndDisabled();
        ui::End();
    }
};
} // namespace detroitvr::desktop
