#include "runtime/StockSettingsMenu.hpp"
#include "runtime/StockDisplayMode.hpp"
#include "runtime/StockDisplayLaunch.hpp"
#include "runtime/StockMultiviewLaunch.hpp"

#include <Windows.h>
#include <imgui.h>
#include <array>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <new>
#include <optional>
#include <vector>

namespace detroitvr {
namespace {
using Row = LiveControls::Row;
using Page = LiveControls::Page;
struct Model {
    Row row;
    LiveUiLayout layout;
    StockFraming framing;
    bool hud_controls;
    StockHudTuning hud;
    bool compact{};
    StockPerformance metrics{};
    Page page{};
    uint8_t boost{};
    bool performance{}, held{};
    StockCameraTuning camera{};
    StockShortcuts shortcuts{};
    uint8_t selected{},occupied{};
    StockRendering running{},requested{};
    bool depth_option{};
    uint8_t route_info{};
    HeadsetInfo headset{};
    StockDetail detail{};
    bool reader{};
    int8_t dialogue_zoom{};
    StockMotionOptions hands{};
    LiveControls::Pointer pointer{};
    uint8_t controllers{},tracking{};
    StockExperience experience{};
    bool document{},theater{},manual{};
    int8_t pan_x{},pan_y{};
    mv::Status multiview{};
    bool operator==(const Model&) const = default;
};

constexpr int width = LiveControls::panel_width, height = LiveControls::panel_height;
constexpr auto base = IM_COL32(10, 22, 34, 255);
constexpr auto white = IM_COL32(238, 247, 253, 255);
constexpr auto cyan = IM_COL32(101, 227, 235, 255);
constexpr auto secondary = IM_COL32(173, 201, 219, 255);

void draw_panel(const Model& model) {
    ImGui::SetNextWindowPos({0,0});
    ImGui::SetNextWindowSize({width,height});
    ImGui::Begin("DetroitVR", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs |
        ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove);
    auto* list = ImGui::GetWindowDrawList();
    list->AddRectFilled({0,0}, {width,5}, cyan);
    if(model.compact) {
        const auto& m=model.metrics;
        char line[128];
        std::snprintf(line,sizeof(line),"%u.%u pairs/s   P95 %u ms   Missed %u",
            m.pairs_x10/10,m.pairs_x10%10,m.queue_p95_ms,m.missed);
        list->AddText({24,16},white,m.active ? line : "DETROIT VR    Waiting for a full 3D interval");
        std::snprintf(line,sizeof(line),"Gap %u ms   XR upload %u.%02u ms   F9 hide",
            m.gap_ms,m.upload_us/1000,(m.upload_us/10)%100);
        list->AddText({24,56},m.missed ? IM_COL32(255,193,114,255) : cyan,
            m.active && m.upload_us ? line : "XR GPU timing pending or unavailable    F9 hide");
        ImGui::End();
        return;
    }
    list->AddText({32,23}, cyan, "DETROIT VR");
    const bool synced=stock_synced_sequential.load(std::memory_order_acquire);
    const bool native=single_display(stock_display_launch.load(std::memory_order_acquire));
    const bool mono=stock_mono();
    const char* title=model.page==Page::Quick ? "Quick settings" :
        model.page==Page::Documents ? "Document viewer" :
        model.page==Page::Advanced ? "Scene and controls" :
        model.page==Page::Cinema ? "Cinematic comfort" :
        model.page==Page::Hands ? "Motion controllers" :
        model.page==Page::Bindings ? "Hands / gestures" :
        model.page==Page::Choices ? "Dialogue / face buttons" :
        model.page==Page::Comfort ? "Motion / inset" :
        model.page==Page::Detail ? "Detail / reading" :
        model.page==Page::Rig ? "Rig / motion" :
        model.page==Page::Headset ? "Headset / OpenXR" :
        model.page==Page::Reading ? "Full lens / reading" :
        model.page==Page::Camera ? "Camera / comfort" :
        model.page==Page::Rendering ? (mono ? "Rendering / Mono" : native ? "Rendering / Native" : synced ? "Rendering / Sync seq" : "Rendering   /   AFR") : "Profiles / controller";
    list->AddText({width-32-ImGui::CalcTextSize(title).x,23}, white, title);
    list->AddRectFilled({24,68}, {width-24,70}, IM_COL32(51,77,94,255));
    if(model.hud_controls) {
        const auto step=float(width-48)/int(Page::Count);
        const auto x=24.f+step*int(model.page);
        list->AddRectFilled({x,66},{x+step-3,71},cyan);
    }

    int index{};
    const auto row = [&](Row id, const char* label, const char* value) {
        const float pitch=model.hud_controls ? float(LiveControls::row_pitch) : 55.f;
        const float y = LiveControls::row_top + pitch * index++;
        const bool selected = model.row == id;
        ImGui::SetCursorPos({24,y});
        ImGui::PushStyleColor(ImGuiCol_Text, selected ? base : white);
        ImGui::Selectable(label, selected, 0, {width-48,pitch-5});
        ImGui::PopStyleColor();
        list->AddText({width-44-ImGui::CalcTextSize(value).x,y+(pitch-32)*.5f}, selected ? base : cyan, value);
        if(selected && model.pointer.page==int(model.page)) {
            const float x=model.pointer.side<0 ? 24.f : model.pointer.side>0 ? width-200.f : 200.f;
            const float end=model.pointer.side<0 ? 200.f : model.pointer.side>0 ? width-24.f : width-200.f;
            list->AddRectFilled({x,y+pitch-9},{end,y+pitch-4},IM_COL32(255,155,55,255));
        }
    };
    if(model.page==Page::Documents || model.page==Page::Advanced) {
        const auto& x=model.experience;
        if(!x.valid() || !model.hands.valid()) {ImGui::End();return;}
        if(model.page==Page::Documents) {
            char text[40];
            row(Row::DocumentPage,"  Settings page","< Reader >");
            row(Row::Book,"  Document (F4)",model.document ? "< Open >" : "< Off >");
            std::snprintf(text,sizeof text,"< %d%% >",100+25*x.zoom);
            row(Row::Magnify,"  Zoom (+ / -)",text);
            std::snprintf(text,sizeof text,"< %.1f m >",x.distance*.1f);
            row(Row::BookDistance,"  Distance",text);
            std::snprintf(text,sizeof text,"< %+d cm >",x.height*5);
            row(Row::BookHeight,"  Lift",text);
            row(Row::BookFollow,"  Placement",x.follow ? "< Follow >" : "< Anchored >");
            std::snprintf(text,sizeof text,"< %+d >",model.pan_x);
            row(Row::PanX,"  Read left / right",text);
            std::snprintf(text,sizeof text,"< %+d >",model.pan_y);
            row(Row::PanY,"  Read up / down",text);
            row(Row::BookClose,"  Close settings","Back / B");
        } else {
            constexpr const char* modes[]{"< Manual >","< Steady >","< Comfort >","< Automatic >"};
            constexpr const char* levels[]{"< As launched >","< Performance >","< Balanced >","< Quality >","< Ultra quality >","< Native AA >"};
            constexpr const char* effects[]{"< As launched >","< Water >","< Reflect + FX >"};
            constexpr const char* turns[]{"< Smooth >","< Small step >","< Medium step >","< Large step >"};
            constexpr const char* pointers[]{"< Hidden >","< Inspect >","< Tracked >"};
            row(Row::AdvancedPage,"  Settings page","< Advanced >");
            row(Row::Stabilize,"  Shot comfort",modes[model.manual ? 0 : x.comfort]);
            row(Row::Screen,"  Stereo screen (F3)",model.theater ? "< On >" : "< Off >");
            row(Row::Reconstruction,"  Temporal detail",levels[x.detail]);
            row(Row::Effects,"  Reflection balance",effects[x.reflections]);
            row(Row::Snap,"  Stick turn",turns[model.hands.snap]);
            row(Row::Relative,"  Walk relative to",model.hands.relative ? "< Controller >" : "< Game >");
            row(Row::Aim,"  Aim guide",pointers[x.aim]);
            row(Row::AdvancedClose,"  Close settings","Back / B");
        }
    } else if(model.page==Page::Hands || model.page==Page::Bindings || model.page==Page::Choices) {
        const auto& h=model.hands;
        if(!h.valid()) { ImGui::End();return; }
        char text[40];
        constexpr const char* names[]{"< Off >","< Use / drag >","< Inspect >","< Camera >","< Shift >","< Space >",
            "< 1 >","< 2 >","< 3 >","< 4 >","< Q >","< E >","< S >","< W >","< A >","< D >",
            "< F >","< Tab >","< Choices >"};
        static_assert(std::size(names)==StockMotionOptions::Count);
        if(model.page==Page::Choices) {
            row(Row::ChoicePage,"  Settings page","< Choices >");
            row(Row::ChoiceX,"  X / left",names[h.face[0]]);
            row(Row::ChoiceY,"  Y / up",names[h.face[1]]);
            row(Row::ChoiceA,"  A / down",names[h.face[2]]);
            row(Row::ChoiceB,"  B / right",names[h.face[3]]);
            row(Row::ChoiceReset,"  Reset choice keys","Enter / A");
            row(Row::ChoiceClose,"  Close settings","Back / B");
        } else if(model.page==Page::Hands) {
            row(Row::HandsPage,"  Settings page","< Hands >");
            row(Row::Pointer,"  Menu ray",h.pointer==2 ? "< Left >" : h.pointer ? "< Right >" : "< Stick only >");
            row(Row::SwapSticks,"  Walk stick",h.swap_sticks ? "< Right >" : "< Left >");
            std::snprintf(text,sizeof text,"< %d%% >",h.deadzone*10);
            row(Row::Deadzone,"  Stick deadzone",text);
            std::snprintf(text,sizeof text,"< %d / 5 >",int(h.turn));
            row(Row::TurnSpeed,"  Look speed",h.turn ? text : "< Off >");
            row(Row::Invert,"  Look Y",h.invert ? "< Inverted >" : "< Normal >");
            std::snprintf(text,sizeof text,"< %d%% >",h.haptics*25);
            row(Row::Haptics,"  Vibration",h.haptics ? text : "< Off >");
            row(Row::HandsReset,"  Reset hand settings","Enter / A");
            row(Row::HandsClose,"  Close settings","Back / B");
        } else {
            row(Row::BindPage,"  Settings page","< Bindings >");
            row(Row::TriggerL,"  Left trigger",names[h.bindings[0]]);
            row(Row::TriggerR,"  Right trigger",names[h.bindings[1]]);
            row(Row::GripL,"  Left grip",names[h.bindings[2]]);
            row(Row::GripR,"  Right grip",names[h.bindings[3]]);
            std::snprintf(text,sizeof text,"< %d / 4 >",int(h.drag));
            row(Row::Drag,"  Hand drag gain",h.drag ? text : "< Off >");
            std::snprintf(text,sizeof text,"< %d / 4 >",int(h.pointing));
            row(Row::Pointing,"  Inspect ray gain",h.pointing ? text : "< Off >");
            row(Row::BindReset,"  Reset bindings","Enter / A");
            row(Row::BindClose,"  Close settings","Back / B");
        }
    } else if(model.page==Page::Cinema) {
        const auto& c=model.camera;
        char value[32];
        row(Row::CinemaPage,"  Settings page","< Cinema >");
        std::snprintf(value,sizeof value,"< %d / 3 >",int(c.cinema));
        row(Row::Level,"  Auto-level rig (F5)",c.cinema ? value : "< Off >");
        std::snprintf(value,sizeof value,"< %+d deg >",2*c.pitch);
        row(Row::Pitch,"  Look up / down",value);
        std::snprintf(value,sizeof value,"< %+d cm >",int(c.height));
        row(Row::ShotHeight,"  Height",value);
        std::snprintf(value,sizeof value,"< %+d cm >",int(c.lateral));
        row(Row::ShotSide,"  Side",value);
        std::snprintf(value,sizeof value,"< %+d cm >",int(c.forward));
        row(Row::ShotForward,"  Forward",value);
        row(Row::ShotLimit,"  Shot guard",c.guard==3 ? "< Depth >" : c.guard==2 ? "< Anchor >" :
            c.guard ? "< Soft 6 cm >" : "< Off >");
        row(Row::ShotReset,"  Reset these controls","Enter / A");
        row(Row::CinemaClose,"  Close settings","Back / B");
    } else if(model.page==Page::Detail) {
        const auto& d=model.detail;
        if(!d.valid()) {ImGui::End();return;}
        constexpr const char* sharp[]{"< Preset >","< Off >","< Mild >","< Clarity >","< Strong >"};
        constexpr const char* temporal[]{"< Preset >","< Off >","< Light >","< Smooth >"};
        constexpr const char* levels[]{"< Off >","< Low >","< Mid >","< High >"};
        row(Row::DetailPage,"  Settings page","< Detail >");
        row(Row::Sharp,"  Sharpening",sharp[d.sharp]);
        row(Row::Stability,"  History blend",temporal[d.stability]);
        row(Row::Contrast,"  Subtitle contrast",levels[d.contrast]);
        char text[40];
        std::snprintf(text,sizeof text,"< +%d%% >",20*d.inspect_zoom);
        row(Row::InspectZoom,"  Inspect: extra prompt size",text);
        std::snprintf(text,sizeof text,"< %.1f m >",model.camera.reading_distance());
        row(Row::HudDepth,"  HUD reading plane",text);
        std::snprintf(text,sizeof text,"< %d%% >",100+20*model.dialogue_zoom);
        row(Row::ReaderZoom,model.reader ? "  Dialogue (F6 on)" : "  Dialogue (F6 off)",text);
        row(Row::DetailReset,"  Reset detail","Enter / A");
        row(Row::DetailClose,"  Close settings","Back / B");
    } else if(model.page==Page::Rig) {
        row(Row::RigPage,"  Settings page","< Rig >");
        char text[40];
        std::snprintf(text,sizeof text,"< %d%% >",100+5*model.camera.yaw);
        row(Row::Yaw,"  Head turn gain",text);
        std::snprintf(text,sizeof text,"< %+d cm >",int(model.camera.lateral));
        row(Row::Lateral,"  Side offset",text);
        std::snprintf(text,sizeof text,"< %+.1f m >",model.camera.dolly*.1);
        row(Row::Dolly,"  Camera dolly",text);
        std::snprintf(text,sizeof text,"< %d / 3 >",int(model.camera.bump));
        row(Row::Bump,"  Game camera bump filter",model.camera.guard ? "Guarded" : text);
        row(Row::ShotGuard,"  Shot guard",model.camera.guard==3 ? "< Depth >" : model.camera.guard==2 ? "< Anchor >" :
            model.camera.guard ? "< Soft 6 cm >" : "< Off >");
        row(Row::RigReset,"  Reset rig","Enter / A");
        row(Row::RigClose,"  Close settings","Back / B");
    } else if(model.page==Page::Comfort) {
        const auto level=[](int i) {return i==3 ? "< High >" : i==2 ? "< Mid >" : i==1 ? "< Low >" : "< Off >";};
        row(Row::ComfortPage,"  Settings page","< Comfort >");
        row(Row::Horizon,"  Horizon assist",model.camera.horizon==3 ? "< Cinema Y >" : model.camera.horizon==2 ? "< Z up >" :
            model.camera.horizon==1 ? "< Y up >" : "< Off >");
        row(Row::Damping,"  Game camera damping",level(model.camera.damping));
        row(Row::Vignette,"  Lens vignette",level(model.camera.vignette));
        row(Row::Inset,"  Full lens: HUD inset",level(model.hud.inset));
        row(Row::SubtitleFit,"  Subtitle inset",level(model.hud.subtitle_fit));
        row(Row::ComfortReset,"  Reset comfort","Enter / A");
        row(Row::ComfortClose,"  Close settings","Back / B");
    } else if(model.page==Page::Headset) {
        const auto& h=model.headset;
        const auto& m=model.metrics;
        const auto scale=model.requested.eye_scale;
        char line[128];
        row(Row::HeadsetPage,"  Settings page","< Headset >");
        std::snprintf(line,sizeof line,"< %u%% >",unsigned(scale));
        row(Row::EyeScale,scale==h.scale ? "  XR target scale" : "  XR target scale *",line);
        row(Row::HeadsetStats,"  Pair stats (F9)",model.performance ? "< On >" : "< Off >");
        row(Row::HeadsetClose,"  Close settings","Back / B");
        // CPU panel renderer accepts opaque rectangles, not arbitrary plots.
        if(m.active) {
            const float peak=float(std::max<uint16_t>(600,*std::max_element(m.history.begin(),m.history.end())));
            for(size_t i=0;i<m.history.size();++i) {
                const float x=32.f+19.5f*i;
                list->AddRectFilled({x,254.f-36.f*m.history[i]/peak},{x+16.f,254.f},cyan);
            }
        }
        auto info=[&](float y,const char* text) {
            if(ImGui::CalcTextSize(text).x<=width-66) {
                list->AddText({32,y},secondary,text);
                return;
            }
            const auto available=width-66-ImGui::CalcTextSize("...").x;
            auto len=std::strlen(text);
            while(len && ImGui::CalcTextSize(text,text+len).x>available) --len;
            list->AddText({32,y},secondary,text,text+len);
            list->AddText({32+ImGui::CalcTextSize(text,text+len).x,y},secondary,"...");
        };
        std::snprintf(line,sizeof line,"%s  /  VK enable%s  /  %s",h.runtime.data(),
            h.enable2 ? "2" : "1",h.rgba ? "RGBA" : "BGRA");
        info(262,line);
        info(296,h.model.data());
        std::snprintf(line,sizeof line,"L %ux%u   R %ux%u   %u%%",h.width[0],h.height[0],h.width[1],h.height[1],unsigned(h.scale));
        info(332,line);
        const auto hz=h.refresh_hz_x10 ? h.refresh_hz_x10 : h.predicted_hz_x10;
        std::snprintf(line,sizeof line,"%s %u.%u Hz   %u.%u pairs/s",h.refresh_hz_x10 ? "Display" : "XR cadence",
            hz/10,hz%10,m.pairs_x10/10,m.pairs_x10%10);
        info(368,hz ? line : "Waiting for XR timing");
        std::snprintf(line,sizeof line,"Queue p95 %u ms   Upload %u.%02u ms",m.queue_p95_ms,m.upload_us/1000,(m.upload_us/10)%100);
        if(!m.upload_us) std::snprintf(line,sizeof line,"Queue p95 %u ms   Upload pending",m.queue_p95_ms);
        info(404,m.active ? line : "Waiting for a full 3D interval");
        std::snprintf(line,sizeof line,"Profile: %s",h.profile[0] ? h.profile.data() : "Launcher default");
        if(m.active && m.budget_mib)
            std::snprintf(line,sizeof line,"Local %u / %u MiB    Max tick %u.%u ms",m.local_mib,m.budget_mib,
                m.tick_us/1000,(m.tick_us/100)%10);
        info(440,line);
    } else if(model.page==Page::Rendering) {
        const auto& r=model.requested;
        const auto& m=model.metrics;
        row(Row::RenderPage,"  Settings page","< Rendering >");
        const auto mvState=model.multiview;
        const bool trial=native && mvState!=mv::Status::Off;
        const char* mvLabel=mvState==mv::Status::Confirmed ? "< GPU confirmed >" :
            mvState==mv::Status::Recorded ? "< Recorded >" : mvState==mv::Status::Armed ? "< Armed >" :
            mvState==mv::Status::Cooling ? "< VRAM pause >" :
            mvState==mv::Status::Audit ? "< Audit only >" : "< Native fallback >";
        row(Row::RouteInfo,trial ? "  Native 2.4 / MV" : "  Route status",trial ? mvLabel :
            mono ? "< Mono: centered >" : model.route_info==1 ?
            (synced ? "< Sync seq: active >" : "< Sync seq: off >") :
            model.route_info==2 ? (native ? "< Native: one frame >" : "< Native: off >") :
                (synced || native ? "< AFR: off >" : "< AFR: active >"));
        const auto& active=model.running;
        if(native || mono)
            row(Row::Spectator,r.unmirrored==active.unmirrored ? "  Desktop hold" : "  Desktop hold *",
                r.unmirrored ? "< Off >" : "< On >");
        else
            row(Row::Spectator,r.unmirrored==active.unmirrored ? "  Desktop" : "  Desktop *",
                r.unmirrored ? "< Alternating >" : "< Left eye >");
        row(Row::Focus,r.original_dof==active.original_dof ? "  Depth of field" : "  Depth of field *",
            r.original_dof ? "< Game >" : "< Sharp >");
        row(Row::Temporal,r.original_depth==active.original_depth ? "  Current-color TAA" : "  Current-color TAA *",
            !model.depth_option ? "Game depth" :
            r.original_depth ? "< Game depth >" : "< Center depth >");
        row(Row::PairStats,"  Pair stats (F9)",model.performance ? "< On >" : "< Off >");
        row(Row::RenderReset,"  Reset rendering","Enter / A");
        row(Row::RenderClose,"  Close settings","Back / B");
        char stats[96];
        std::snprintf(stats,sizeof stats,"%u.%u pairs/s  p95 %u ms  Gap %u ms  Missed %u",
            m.pairs_x10/10,m.pairs_x10%10,m.queue_p95_ms,m.gap_ms,m.missed);
        if(ImGui::CalcTextSize(stats).x>width-64)
            std::snprintf(stats,sizeof stats,"Gap %u ms   Missed %u",m.gap_ms,m.missed);
        list->AddText({32,439},secondary,m.active ? stats : "Waiting for a full 3D interval");
        if(m.active) {
            const auto peak=float(std::max<uint16_t>(50,*std::max_element(m.gap_history.begin(),m.gap_history.end())));
            for(size_t i=0;i<m.gap_history.size();++i) {
                const float x=32.f+19.5f*i;
                const auto ms=m.gap_history[i];
                if(ms) list->AddRectFilled({x,429.f-22.f*ms/peak},{x+16.f,429.f},
                    ms>50 ? IM_COL32(255,193,114,255) : cyan);
            }
        }
    } else if(model.page==Page::Camera) {
        char value[32];
        row(Row::CameraPage,"  Settings page","< Camera >");
        std::snprintf(value,sizeof value,"< %d%% >",model.camera.world_percent());
        row(Row::World,"  World scale",value);
        std::snprintf(value,sizeof value,"< %d%% >",model.camera.travel_percent());
        row(Row::Travel,"  Head movement",value);
        std::snprintf(value,sizeof value,"< %+d cm >",int(model.camera.height));
        row(Row::Vertical,"  Camera height",value);
        std::snprintf(value,sizeof value,"< %+d cm >",int(model.camera.forward));
        row(Row::Forward,"  Camera forward",value);
        row(Row::CameraReset,"  Reset camera offsets / scale","Enter / A");
        row(Row::CameraClose,"  Close settings","Back / B");
    } else if(model.page==Page::Profiles) {
        char value[32];
        const auto describe=[](StickAction action) {
            switch(action) {
            case StickAction::Menu: return "< Menu >";
            case StickAction::Recenter: return "< Recenter >";
            case StickAction::Framing: return "< Framing >";
            case StickAction::Stats: return "< Stats >";
            case StickAction::Reader: return "< Dialogue size >";
            case StickAction::Document: return "< Document >";
            default: return "< Off >";
            }
        };
        row(Row::ProfilesPage,"  Settings page","< Profiles >");
        const bool saved=model.selected<3 && (model.occupied & (1u<<model.selected));
        std::snprintf(value,sizeof value,"< %d / 3 >",int(model.selected)+1);
        row(Row::Slot,"  Camera + HUD preset",value);
        row(Row::Save,saved ? "  Replace preset" : "  Save preset","Enter / A");
        row(Row::Load,"  Load preset",saved ? "Enter / A" : "Empty");
        row(Row::Tap,"  L3 + R3 tap",describe(model.shortcuts.tap));
        row(Row::Hold,"  L3 + R3 hold",describe(model.shortcuts.hold));
        std::snprintf(value,sizeof value,"< %.1f s >",model.shortcuts.tenths*.1);
        row(Row::Duration,"  Hold time",value);
        row(Row::KeysReset,"  Reset shortcuts","Enter / A");
        row(Row::ProfilesClose,"  Close settings","Back / B");
    } else if(model.page==Page::Reading) {
        char value[32];
        row(Row::ReadingPage,"  Settings page","< Reading >");
        std::snprintf(value,sizeof value,"< +%d >",int(model.hud.hint_lift));
        row(Row::Hints,"  Hint lift",model.hud.hint_lift ? value : "< Default >");
        std::snprintf(value,sizeof value,"< %s %d >",model.hud.marker_relief<0 ? "Near" : "Far",
            model.hud.marker_relief<0 ? -model.hud.marker_relief : model.hud.marker_relief);
        row(Row::Relief,mono ? "  Stereo preset depth" : "  Marker depth",model.hud.marker_relief ? value : "< Original >");
        std::snprintf(value,sizeof value,"< %d%% >",model.hud.marker_percent());
        row(Row::MarkerZoom,"  Choices + prompts",value);
        if(native)
            row(Row::MarkerInput,"  Native prompts",model.hud.native_plane ? "< HUD plane >" : "< World depth >");
        else
            row(Row::MarkerInput,"  Sync / AFR marker input",model.hud.shared_markers ? "< Shared >" : "< Per eye >");
        std::snprintf(value,sizeof value,"< +%d%% >",model.boost*10);
        row(Row::Boost,model.held ? "  LB / RMB boost (held)" : "  LB / RMB HUD boost",model.boost ? value : "< Off >");
        row(Row::Stats,"  Pair stats (F9)",model.performance ? "< On >" : "< Off >");
        row(Row::ResetHud,"  Reset reading / text","Enter / A");
        row(Row::ReadingClose,"  Close settings","Back / B");
    } else {
        char size[64], distance[32], offset[32];
        std::snprintf(size, sizeof size, "< %.2f m  /  %.0f%% >", model.layout.width, model.layout.safe_fraction*100);
        std::snprintf(distance, sizeof distance, "< %.1f m >", model.layout.distance);
        std::snprintf(offset, sizeof offset, "< %+.2f m >", model.layout.vertical_offset);
        row(Row::Center, "  Recenter view", model.hud_controls ? "Enter / A    < Page >" : "Enter / A");
        row(Row::Framing, "  3D framing", model.framing == StockFraming::Full ? "< Full lens >" :
            model.framing == StockFraming::Fitted ? "< Fitted >" : "< Wide >");
        if(model.hud_controls) {
            char lift[24], scale[24];
            std::snprintf(lift,sizeof lift,"< %+d >",int(model.hud.subtitle_lift));
            std::snprintf(scale,sizeof scale,"< %d%% >",model.hud.scale_percent());
            row(Row::SubtitleLift, "  Full lens: subtitle lift",model.hud.subtitle_lift ? lift : "< Default >");
            row(Row::HudScale, "  Full lens: HUD size",scale);
        }
        row(Row::Size, "  2D panel width / limit", size);
        row(Row::Distance, "  2D panel distance", distance);
        row(Row::Height, "  2D panel height", offset);
        row(Row::Reset, "  Reset 2D panel", "Enter / A");
        row(Row::Close, "  Close settings", "Insert / B");
    }
    list->AddRectFilled({24,479}, {width-24,481}, IM_COL32(51,77,94,255));
    const char* help="Arrows / D-pad: move up/down, adjust left/right";
    if(model.row==Row::Framing) help="F8: this session only. Set startup in launcher.";
    if(model.row==Row::MarkerZoom) help="Zoom around view centre. Enter resets.";
    if(model.page==Page::Detail) help="Color controls need a GPU resolve preset.";
    if(model.row==Row::InspectZoom) help="LB / right mouse. Total zoom capped at 200%.";
    if(model.row==Row::HudDepth) help="Full lens only. Does not move 3D targets.";
    if(model.row==Row::ReaderZoom) help="F6 toggles prompt size. Inspect takes priority.";
    if(model.page==Page::Documents) help="F4: toggle. Turn pages with game controls.";
    if(model.page==Page::Advanced) help="F5: manual tilt. F3: toggle stereo screen.";
    if(model.row==Row::Contrast) help="Only active on a matched subtitle strip.";
    if(model.row==Row::Dolly) help="Offset only. May clip walls. Enter resets.";
    if(model.row==Row::Yaw) help="Near center. 100% keeps 1:1 tracking.";
    if(model.row==Row::Bump) help="Filters short rig movements, not your head.";
    if(model.row==Row::ShotGuard || model.row==Row::ShotLimit) help="Depth: Native only. Falls back to Soft.";
    if(model.row==Row::Relief) help=mono ? "Saved for stereo. No depth offset in Mono." : "Left: nearer. Right: farther. Enter resets.";
    if(model.row==Row::MarkerInput) help=mono ? "One centered marker; no stereo depth offset." :
        native ? "Try HUD plane for doubled prompts. Enter resets." :
        "Try Shared only for doubled prompts.";
    if(model.page==Page::Comfort) help=model.row==Row::Vignette ?
        "Needs GPU resolve. Not applied to menus." : "Enter to reset. Head pose is not filtered.";
    if(model.page==Page::Headset) help=model.requested.eye_scale!=model.headset.scale ?
        "* Restart to apply. Enter resets scale." : "XR targets only. Game resolution unchanged.";
    if(model.page==Page::Rendering) {
        help=model.requested!=model.running ? "* Restart Detroit to apply marked changes." :
            "Desktop, focus and TAA apply at next launch.";
        if(model.row==Row::RouteInfo) help=mono ? "One centered view. Choose at launch." : model.route_info==1 ? "Two passes, one update. Choose at launch." :
            model.route_info==2 ? "Two eye tiles, one frame. Choose at launch." :
            "Adjacent game ticks. Choose at launch.";
        if(native && model.row==Row::RouteInfo && model.multiview!=mv::Status::Off)
            help=model.multiview==mv::Status::Fallback ? "Using Native. See launcher diagnostics." :
                model.multiview==mv::Status::Cooling ? "Native stereo. Will retry after VRAM recovers." :
                model.multiview==mv::Status::Audit ? "Audit only. Using regular Native." :
                "This run: eligible passes only. Launch option.";
        if((native || mono) && model.row==Row::Spectator) help="Hold last image across short gaps.";
    }
    if(model.page==Page::Cinema) help="F5 levels shots. Offsets stay until reset.";
    if(model.page==Page::Choices) help=model.controllers==2 ? "Face buttons or Choices + look stick." :
        "Enable controller play at launch.";
    if(model.page==Page::Hands || model.page==Page::Bindings)
        help=model.tracking==4 ? "Reconnecting tracking spaces..." :
            model.tracking==5 ? "No active poses. Wake controllers." :
            model.controllers==2 ? (model.tracking==3 ? "Game menus: stick or hold grip to aim." :
            model.tracking==1 ? "Waiting for right controller tracking." :
            model.tracking==2 ? "Waiting for left controller tracking." : "Waiting for both tracked controllers.") :
            model.controllers ? "Menu only. Enable play at launch." : "Enable controllers in launcher Graphics.";
    list->AddText({32,496}, white, help);
    list->AddText({32,533}, secondary, model.pointer.page==int(model.page) ?
        "Trigger: minus   /   select   /   plus" : model.controllers && model.hud_controls ?
        "Stick: rows / adjust. First row: turn page." : model.page==Page::Rendering ?
        "F7: close   F10: headset   B: close" : model.hud_controls ?
        "First row: left / right or F10 to turn page" : "Enter / A: select     Backspace / B: close");
    ImGui::End();
}

// This backend accepts only ImGui's plain, single-atlas glyphs and filled
// rectangles. Reject other primitives instead of partially painting a menu.
bool rasterize(const ImDrawData& data, const unsigned char* atlas, int aw, int ah,
               std::vector<uint32_t>& pixels) {
    for (auto* list : data.CmdLists) {
        for (const auto& cmd : list->CmdBuffer) {
            if (!cmd.ElemCount) continue;
            if (cmd.UserCallback || cmd.GetTexID() != 1 || cmd.ElemCount % 6) return false;
            const auto clip = cmd.ClipRect;
            const int l = std::max(0, int(clip.x)), t = std::max(0, int(clip.y));
            const int r = std::min(width, int(clip.z)), b = std::min(height, int(clip.w));
            for (unsigned i = 0; i < cmd.ElemCount; i += 6) {
                const auto* ix = list->IdxBuffer.Data + cmd.IdxOffset + i;
                const auto* v = list->VtxBuffer.Data + cmd.VtxOffset;
                const auto& a = v[ix[0]];
                const auto& c = v[ix[2]];
                if (ix[0] != ix[3] || ix[2] != ix[4] ||
                    v[ix[1]].pos.x != c.pos.x || v[ix[1]].pos.y != a.pos.y ||
                    v[ix[5]].pos.x != a.pos.x || v[ix[5]].pos.y != c.pos.y ||
                    a.col != c.col || (a.col >> 24) != 255) return false;
                const int x0 = std::max(l, int(std::ceil(a.pos.x-.5f)));
                const int y0 = std::max(t, int(std::ceil(a.pos.y-.5f)));
                const int x1 = std::min(r, int(std::ceil(c.pos.x-.5f)));
                const int y1 = std::min(b, int(std::ceil(c.pos.y-.5f)));
                if (x0 >= x1 || y0 >= y1) continue;
                const float du = (c.uv.x-a.uv.x) / (c.pos.x-a.pos.x);
                const float dv = (c.uv.y-a.uv.y) / (c.pos.y-a.pos.y);
                for (int y = y0; y < y1; ++y) {
                    auto* dst = pixels.data() + width*y;
                    if (du == 0 && dv == 0) {
                        std::fill(dst+x0, dst+x1, a.col);
                        continue;
                    }
                    const int sy = std::clamp(int((a.uv.y+(y+.5f-a.pos.y)*dv)*ah), 0, ah-1);
                    for (int x = x0; x < x1; ++x) {
                        const int sx = std::clamp(int((a.uv.x+(x+.5f-a.pos.x)*du)*aw), 0, aw-1);
                        const unsigned alpha = atlas[sy*aw+sx];
                        const auto blend = [&](int shift) {
                            const unsigned fg = (a.col >> shift) & 255, bg = (dst[x] >> shift) & 255;
                            return ((fg*alpha + bg*(255-alpha) + 127)/255) << shift;
                        };
                        dst[x] = 0xff000000u | blend(0) | blend(8) | blend(16);
                    }
                }
            }
        }
    }
    return true;
}
} // namespace

struct StockSettingsMenu::Image {
    std::vector<uint32_t> rgba, bgra;
    bool compact{};
    Page page{Page::Count};
};

namespace {
StockSettingsMenu::Snapshot render(const Model& model) {
    // Private static ImGui core. No shared context, OS backend, ini or log.
    // Serialize only these short worker jobs across possible XR sessions.
    static std::mutex contexts;
    std::scoped_lock lock{contexts};
    const std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> context{
        ImGui::CreateContext(), ImGui::DestroyContext};
    auto& io = ImGui::GetIO();
    io.IniFilename = io.LogFilename = nullptr;
    io.DisplaySize = {width,height};
    ImFontConfig font;
    font.SizePixels = 27;
    io.Fonts->AddFontDefaultVector(&font);
    unsigned char* atlas{};
    int aw{}, ah{};
    io.Fonts->GetTexDataAsAlpha8(&atlas, &aw, &ah);
    if (!atlas || aw <= 0 || ah <= 0) return {};
    io.Fonts->SetTexID(1);
    auto& style = ImGui::GetStyle();
    style.FontSizeBase = font.SizePixels;
    style.AntiAliasedLines = style.AntiAliasedFill = false;
    style.WindowPadding = style.ItemSpacing = {0,0};
    style.SelectableTextAlign = {0.f,.5f};
    style.SelectableRounding = style.FrameBorderSize = 0;
    style.Colors[ImGuiCol_Header] = ImGui::ColorConvertU32ToFloat4(cyan);
    ImGui::NewFrame();
    draw_panel(model);
    ImGui::Render();
    auto result = std::make_shared<StockSettingsMenu::Image>();
    result->compact=model.compact;
    if(!model.compact && model.hud_controls) result->page=model.page;
    result->rgba.assign(width*height,base);
    if (!rasterize(*ImGui::GetDrawData(), atlas, aw, ah, result->rgba)) return {};
    result->bgra.resize(width*height);
    std::transform(result->rgba.begin(), result->rgba.end(), result->bgra.begin(), [](uint32_t v) {
        return (v & 0xff00ff00u) | ((v & 255) << 16) | ((v >> 16) & 255);
    });
    return result;
}
} // namespace

struct StockSettingsMenu::State {
    std::mutex mutex;
    std::optional<Model> requested;
    std::atomic<Snapshot> ready;
    bool running{};
    struct Job { std::shared_ptr<State> state; HMODULE module; };

    static void CALLBACK build(PTP_CALLBACK_INSTANCE callback, void* argument) noexcept {
        std::unique_ptr<Job> job{static_cast<Job*>(argument)};
        FreeLibraryWhenCallbackReturns(callback, job->module);
        auto& state = *job->state;
        std::unique_lock guard{state.mutex};
        while (state.requested) {
            const Model model = *state.requested;
            guard.unlock();
            Snapshot result;
            try { result = render(model); } catch (...) { /* Leave game pixels untouched. */ }
            guard.lock();
            if (state.requested != model) continue; // Input changed while drawing.
            state.ready.store(std::move(result));
            break;
        }
        state.running = false;
    }
};

StockSettingsMenu::StockSettingsMenu() : m_state(std::make_shared<State>()) {}

void StockSettingsMenu::update(const LiveControls::Update& input, StockFraming framing,StockPerformance metrics,
    const HeadsetInfo& headset) noexcept {
    const bool active=input.menu_open || input.performance;
    if (!active && !m_active.load()) return;
    auto& state = *m_state;
    std::lock_guard guard{state.mutex};
    if (!active) {
        m_active.store(false);
        state.requested.reset();
        state.ready.store({});
        return;
    }
    const Model next{input.row, input.layout, framing, input.hud_controls, input.hud,
        !input.menu_open, input.menu_open && input.page!=Page::Rendering && input.page!=Page::Headset ? StockPerformance{} : metrics,
        input.page,input.read_boost,input.performance,input.menu_open && input.page==Page::Reading && input.inspect,
        input.camera,input.shortcuts,input.selected,input.occupied,
        input.running,input.requested,input.depth_option,input.route_info,headset,input.detail,input.reader,input.dialogue_zoom,
        input.motion,input.pointer,input.controllers,
        input.page==Page::Hands || input.page==Page::Bindings ? input.tracking : uint8_t{},
        input.experience,input.document,input.theater,input.manual_comfort,input.pan_x,input.pan_y,
        input.page==Page::Rendering ? mv::status.load(std::memory_order_relaxed) : mv::Status::Off};
    if (state.requested == next) return;
    state.requested = next;
    m_active.store(true);
    if (state.running) return;
    static int anchor;
    auto job = std::unique_ptr<State::Job>(new(std::nothrow) State::Job{m_state,{}});
    if (!job || !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
            reinterpret_cast<LPCWSTR>(&anchor), &job->module)) return;
    state.running = true;
    if (TrySubmitThreadpoolCallback(State::build, job.get(), nullptr)) {
        job.release();
    } else {
        state.running = false;
        FreeLibrary(job->module);
    }
}

StockSettingsMenu::Snapshot StockSettingsMenu::snapshot() const noexcept {
    return m_active.load() ? m_state->ready.load() : Snapshot{};
}

bool StockSettingsMenu::compact(const Snapshot& image) noexcept { return image && image->compact; }
LiveControls::Page StockSettingsMenu::page(const Snapshot& image) noexcept {return image ? image->page : Page::Count;}

VkRect2D StockSettingsMenu::bounds(VkRect2D scene,bool compact) noexcept {
    const auto w=scene.extent.width,h=scene.extent.height;
    const unsigned scale=w>=width*4 && h>=height*3 ? 4 : w>=width && h>=height ? 2 : 1;
    const unsigned pw=width*scale/2,ph=(compact ? 96 : height)*scale/2;
    if(w<pw || h<ph || scene.offset.x<0 || scene.offset.y<0 ||
        w>uint32_t(INT32_MAX-scene.offset.x) || h>uint32_t(INT32_MAX-scene.offset.y)) return {};
    return {{scene.offset.x+int32_t((w-pw)/2),scene.offset.y+int32_t((h-ph)/(compact ? 6 : 2))},{pw,ph}};
}

bool StockSettingsMenu::paint(const Snapshot& menu, std::span<std::byte> staging, unsigned layers,
                              VkFormat format, VkExtent2D extent, VkRect2D scene) noexcept {
    if (!menu || !layers || layers > 2 || !extent.width || !extent.height ||
        staging.size()/layers/4/extent.width != extent.height ||
        staging.size() != size_t(extent.width)*extent.height*4*layers ||
        scene.offset.x < 0 || scene.offset.y < 0 || scene.extent.width > extent.width ||
        scene.extent.height > extent.height || uint32_t(scene.offset.x) > extent.width-scene.extent.width ||
        uint32_t(scene.offset.y) > extent.height-scene.extent.height) return false;
    const bool bgra = format == VK_FORMAT_B8G8R8A8_UNORM || format == VK_FORMAT_B8G8R8A8_SRGB;
    if (!bgra && format != VK_FORMAT_R8G8B8A8_UNORM && format != VK_FORMAT_R8G8B8A8_SRGB) return false;
    const auto* pixels = (bgra ? menu->bgra : menu->rgba).data();
    const auto rect=bounds(scene,menu->compact);
    const auto pw=rect.extent.width,ph=rect.extent.height;
    if(!pw) return false;
    const auto scale=2*pw/width;
    const unsigned x=rect.offset.x,y=rect.offset.y;
    // Only write opaque rows. In particular, never read from a mapped
    // write-combined upload, or read/modify the game's source readback.
    std::array<uint32_t, width*2> scaled;
    for (unsigned row = 0; row < ph; ++row) {
        const auto* source = pixels + row*2/scale*width;
        if (scale != 2) {
            for (unsigned i = 0; i < pw; ++i) scaled[i] = source[i*2/scale];
            source = scaled.data();
        }
        const size_t index = (size_t(y+row)*extent.width+x)*4;
        for (unsigned layer = 0; layer < layers; ++layer)
            std::memcpy(staging.data() + layer*(staging.size()/layers) + index, source, pw*4);
    }
    return true;
}

} // namespace detroitvr
