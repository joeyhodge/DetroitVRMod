#pragma once

#include "StockPreferences.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace detroitvr {

// Input-only state. No XR, Vulkan, file IO or synthesized game input here.
class LiveControls {
public:
    enum Key : uint32_t {
        Recenter = 1U << 0, Smaller = 1U << 1, Larger = 1U << 2,
        Farther = 1U << 3, Nearer = 1U << 4,
        Higher = 1U << 5, Lower = 1U << 6, ResetLayout = 1U << 7, Dialogue = 1U << 8,
        Menu = 1U << 9, Up = 1U << 10, Down = 1U << 11, Left = 1U << 12,
        Right = 1U << 13, Select = 1U << 14, Back = 1U << 15, Performance = 1U << 16,
        NextPage = 1U << 17, RenderingMenu = 1U << 18, Reader = 1U << 19, MotionCenter = 1U << 20,
        PointClick = 1U << 21, CinemaToggle = 1U << 22, Document = 1U << 23,
        Theater = 1U << 24, ZoomIn = 1U << 25, ZoomOut = 1U << 26
    };
    enum class Page { Quick, Reading, Camera, Profiles, Rendering, Headset, Comfort, Detail, Rig,
        Cinema, Hands, Bindings, Choices, Documents, Advanced, Count };
    enum class Row { Center, Framing, SubtitleLift, HudScale, Size, Distance, Height, Reset, Close, Count,
        ReadingPage, Hints, Relief, MarkerZoom, MarkerInput, Boost, Stats, ResetHud, ReadingClose,
        CameraPage, World, Travel, Vertical, Forward, CameraReset, CameraClose,
        ProfilesPage, Slot, Save, Load, Tap, Hold, Duration, KeysReset, ProfilesClose,
        RenderPage, RouteInfo, Spectator, Focus, Temporal, PairStats, RenderReset, RenderClose,
        HeadsetPage, EyeScale, HeadsetStats, HeadsetClose,
        ComfortPage, Horizon, Damping, Vignette, Inset, SubtitleFit, ComfortReset, ComfortClose,
        DetailPage, Sharp, Stability, Contrast, InspectZoom, HudDepth, ReaderZoom, DetailReset, DetailClose,
        RigPage, Yaw, Lateral, Dolly, Bump, ShotGuard, RigReset, RigClose,
        CinemaPage, Level, Pitch, ShotHeight, ShotSide, ShotForward, ShotLimit, ShotReset, CinemaClose,
        HandsPage, Pointer, SwapSticks, Deadzone, TurnSpeed, Invert, Haptics, HandsReset, HandsClose,
        BindPage, TriggerL, TriggerR, GripL, GripR, Drag, Pointing, BindReset, BindClose,
        ChoicePage, ChoiceX, ChoiceY, ChoiceA, ChoiceB, ChoiceReset, ChoiceClose,
        DocumentPage, Book, Magnify, BookDistance, BookHeight, BookFollow, PanX, PanY, BookClose,
        AdvancedPage, Stabilize, Screen, Reconstruction, Effects, Snap, Relative, Aim, AdvancedClose };
    static constexpr Row first_row(Page p) noexcept {
        if(p==Page::Documents) return Row::DocumentPage;
        if(p==Page::Advanced) return Row::AdvancedPage;
        if(p==Page::Choices) return Row::ChoicePage;
        if(p==Page::Hands) return Row::HandsPage;
        if(p==Page::Bindings) return Row::BindPage;
        if(p==Page::Cinema) return Row::CinemaPage;
        if(p==Page::Detail) return Row::DetailPage;
        if(p==Page::Rig) return Row::RigPage;
        if(p==Page::Comfort) return Row::ComfortPage;
        if(p==Page::Headset) return Row::HeadsetPage;
        return p==Page::Quick ? Row::Center : p==Page::Reading ? Row::ReadingPage :
               p==Page::Camera ? Row::CameraPage : p==Page::Rendering ? Row::RenderPage : Row::ProfilesPage;
    }
    static constexpr Row last_row(Page p) noexcept {
        if(p==Page::Documents) return Row::BookClose;
        if(p==Page::Advanced) return Row::AdvancedClose;
        if(p==Page::Choices) return Row::ChoiceClose;
        if(p==Page::Hands) return Row::HandsClose;
        if(p==Page::Bindings) return Row::BindClose;
        if(p==Page::Cinema) return Row::CinemaClose;
        if(p==Page::Detail) return Row::DetailClose;
        if(p==Page::Rig) return Row::RigClose;
        if(p==Page::Comfort) return Row::ComfortClose;
        if(p==Page::Headset) return Row::HeadsetClose;
        return p==Page::Quick ? Row::Close : p==Page::Reading ? Row::ReadingClose :
               p==Page::Camera ? Row::CameraClose : p==Page::Rendering ? Row::RenderClose : Row::ProfilesClose;
    }
    // Quantize the ray to the exact painted hit region. A moving hand must
    // not re-rasterize and upload an entire settings image on every frame.
    struct Pointer {
        int8_t page{-1}, row{-1}, side{};
        bool operator==(const Pointer&) const = default;
    };
    static constexpr int panel_width=768, panel_height=576, row_top=82, row_pitch=44;
    static Pointer target(Page page,float u,float v) noexcept {
        const float x=panel_width*u,y=panel_height*v;
        if(page>=Page::Count || !(x>=24 && x<panel_width-24 && y>=row_top && y<477)) return {};
        const int index=int(y-row_top)/row_pitch;
        if(index>int(last_row(page))-int(first_row(page)) || y-row_top-index*row_pitch>=row_pitch-5) return {};
        return {int8_t(page),int8_t(index),int8_t(x<200 ? -1 : x>=panel_width-200 ? 1 : 0)};
    }
    struct Input {
        bool foreground{}, control{}, alt{}; uint32_t keys{}; bool inspect{};
        Pointer pointer{};
        uint8_t controllers{},tracking{};
        bool game_panel{};
    };
    struct Update {
        bool recenter{}, layout_changed{};
        LiveUiLayout layout;
        bool toggle_dialogue{}, menu_open{}, menu_action{};
        Row row{};
        bool reverse_framing{};
        bool hud_controls{}, hud_changed{};
        StockHudTuning hud{};
        bool performance{};
        Page page{};
        uint8_t read_boost{};
        bool inspect{};
        StockCameraTuning camera{};
        StockShortcuts shortcuts{};
        uint8_t selected{}, occupied{};
        bool restore_framing{}, save_requested{}, pad_recenter{};
        StockFraming framing{};
        StockRendering running{}, requested{};
        StockDetail detail{};
        bool depth_option{};
        uint8_t route_info{};
        bool reader{};
        int8_t dialogue_zoom{3};
        StockMotionOptions motion{};
        Pointer pointer{};
        uint8_t controllers{},tracking{};
        bool foreground{};
        StockExperience experience{};
        bool document{}, theater{}, manual_comfort{};
        int8_t pan_x{}, pan_y{};
        StockHudTuning effective_hud() const noexcept {
            // No reliable semantic dialogue flag: switch the whole prompt,
            // never a glyph in isolation from its ring or its occlusion test.
            auto tuned=hud.reading(inspect,read_boost,detail.inspect_zoom);
            if(reader && !inspect) tuned.marker_zoom=dialogue_zoom;
            return tuned;
        }
    };

    void configure(LiveUiLayout layout, bool hud_controls=false) noexcept {
        const auto finite = [](float x, float fallback) { return std::isfinite(x) ? x : fallback; };
        m_default = {std::clamp(finite(layout.safe_fraction,.82f),.5f,.95f),
            std::clamp(finite(layout.distance,2.f),.25f,10.f),
            std::clamp(finite(layout.width,2.f),.25f,10.f),
            std::clamp(finite(layout.vertical_offset,0.f),-5.f,5.f)};
        m_layout = m_default; m_previous = 0; m_armed = false;
        m_hud_controls=hud_controls;
        m_hud={};
        m_menu = false;
        m_performance = false;
        m_page=Page::Quick;
        m_boost=0;
        m_reader=false;
        m_document=m_theater=m_manual_comfort=false;
        m_pan_x=m_pan_y=0;
        m_preferences={};
        m_framing=StockFraming::Full;
        m_preferences.current.layout=m_default;
        m_restore=false;
        m_render_page=m_depth_option=m_headset_page=false;
        m_running={};
        m_route_info=0;
        m_last_level=2;
        m_pointer={};
        m_pointing=false;
    }

    // Call after restore, once, before the first device/shader is created.
    void enable_render_page(bool depth_option,bool headset_page=false) noexcept {
        m_render_page=true;
        m_headset_page=headset_page;
        m_depth_option=depth_option;
        m_running=m_preferences.rendering;
    }
    void restore(const StockPreferences& value) noexcept {
        if(!value.valid()) return;
        m_preferences=value;
        m_performance=value.performance;
        restore_slot(value.current);
    }
    const StockPreferences& preferences() const noexcept {return m_preferences;}
    uint64_t hold_ms() const noexcept {return 100u*m_preferences.shortcuts.tenths;}

    // Pad actions are already edges, not held keys. A stick tap is the old
    // dialogue shortcut only when the caller hasn't opted into the menu.
    Update poll(Input input, bool enable_menu = false, uint32_t pad_edges = 0, bool native = false) noexcept {
        Update out{false,false,m_layout};
        out.foreground=input.foreground;
        out.controllers=input.controllers;
        out.tracking=input.tracking;
        out.motion=m_preferences.motion;
        out.experience=m_preferences.experience;
        if(!input.foreground || !enable_menu || input.game_panel) m_document=m_theater=false;
        out.manual_comfort=m_manual_comfort;
        out.document=m_document;
        out.theater=m_theater;
        out.pan_x=m_pan_x;out.pan_y=m_pan_y;
        out.hud_controls=m_hud_controls;
        out.hud=m_hud;
        out.inspect=input.foreground && input.inspect;
        if(!enable_menu || !input.foreground) m_reader=false;
        out.reader=m_reader;
        out.dialogue_zoom=m_preferences.current.dialogue_zoom;
        out.read_boost=m_boost;
        out.camera=m_preferences.current.camera;
        out.detail=m_preferences.current.detail;
        out.shortcuts=m_preferences.shortcuts;
        out.framing=m_framing;
        out.performance=m_performance && enable_menu && input.foreground;
        out.selected=m_preferences.selected;
        out.occupied=m_preferences.occupied;
        out.requested=m_preferences.rendering;
        out.running=m_running;
        out.depth_option=m_depth_option;
        if(enable_menu && m_restore) {
            out.restore_framing=out.layout_changed=out.hud_changed=true;
            m_restore=false;
        }
        if (!enable_menu || !input.foreground) m_menu = false;
        if (!input.foreground) { m_armed = false; m_previous = input.keys; return out; }
        // Initial focus and focus return require all shortcuts/modifiers up.
        if (!m_armed) {
            if (!input.keys && !input.control && !input.alt) m_armed = true;
            m_previous = input.keys; return out;
        }
        auto pressed = input.keys & ~m_previous;
        m_previous = input.keys;
        const auto plain = !input.control && !input.alt ? pressed :
            input.controllers && !input.alt ? pressed&(Menu|MotionCenter) : 0u;
        if(enable_menu && (plain & Performance)) m_performance=!m_performance;
        out.performance=enable_menu && m_performance;
        out.toggle_dialogue = (plain & Dialogue) != 0;
        if (!input.control || !input.alt) pressed = 0; // Ctrl alone is Detroit's camera switch.
        if(enable_menu && (plain & MotionCenter)) pressed |= Recenter;
        const auto prior=m_preferences;
        if (enable_menu) {
            if(m_hud_controls && (plain & CinemaToggle)) {
                m_manual_comfort=true;
                auto& level=m_preferences.current.camera.cinema;
                if(level) { m_last_level=level;level=0; }
                else level=m_last_level;
            }
            const bool tap=pad_edges & Dialogue;
            const bool hold=pad_edges & Recenter;
            const auto action=tap==hold ? StickAction::Disabled :
                tap ? out.shortcuts.tap : out.shortcuts.hold;
            out.pad_recenter=action==StickAction::Recenter;
            auto& x=m_preferences.experience;
            const auto book=[&] {m_document=!m_document;m_theater=false;m_pan_x=m_pan_y=0;};
            const auto theater=[&] {m_theater=!m_theater;m_document=false;};
            if(m_hud_controls && ((plain & Document) || action==StickAction::Document)) book();
            else if(m_hud_controls && (plain & Theater)) theater();
            if(m_document && !m_menu) x.zoom=int8_t(std::clamp(x.zoom+int(bool(plain&ZoomIn))-int(bool(plain&ZoomOut)),0,12));
            if(action==StickAction::Framing) out.toggle_dialogue=true;
            if(action==StickAction::Stats) m_performance=!m_performance;
            if(m_hud_controls && ((plain & Reader) || action==StickAction::Reader)) {
                m_reader=!m_reader;
                out.hud_changed=true;
            }
            const auto nav = plain | pad_edges;
            if (out.pad_recenter || (pressed & Recenter)) {
                m_menu = false;
            } else if (m_render_page && m_hud_controls && (plain & RenderingMenu)) {
                m_menu = !m_menu || m_page!=Page::Rendering;
                m_page=Page::Rendering;
                m_row=Row::RenderPage;
                m_route_info=0;
            } else if ((plain & Menu) || action==StickAction::Menu) {
                m_menu = !m_menu;
                m_row = Row::Center;
                m_page=Page::Quick;
                m_route_info=0;
            } else if (m_menu && (nav & Back)) {
                m_menu = false;
            } else if (m_menu) {
                const auto first=first_row(m_page);
                const auto last=last_row(m_page);
                const int count=int(last)-int(first)+1;
                const int move = int(bool(nav & Down)) - int(bool(nav & Up));
                int step = int(bool(nav & Right)) - int(bool(nav & Left));
                bool activate = (nav & Select) != 0;
                const auto pointer=input.pointer;
                const bool hit=m_hud_controls && pointer.page==int(m_page) &&
                    pointer.row>=0 && pointer.row<count && pointer.side>=-1 && pointer.side<=1;
                if(!hit || move || step || activate || (nav&NextPage)) m_pointing=false;
                else if(pointer!=m_pointer || (nav&PointClick)) m_pointing=true;
                m_pointer=pointer;
                if(m_pointing) {
                    m_row=Row(int(first)+pointer.row);
                    out.pointer=pointer;
                    if(nav&PointClick) {
                        step=pointer.side;
                        activate=!step;
                    }
                }
                if (m_hud_controls && ((nav & NextPage) || (m_row==first && (step || (activate && m_page!=Page::Quick))))) {
                    const int pages=m_headset_page ? int(Page::Count) :
                        m_render_page ? int(Page::Headset) : int(Page::Rendering);
                    m_page=Page((int(m_page)+pages+(step<0 ? -1 : 1))%pages);
                    m_row=first_row(m_page);
                    out.pointer={};
                } else if (move) {
                    m_row = Row(int(first)+(int(m_row)-int(first)+count+move)%count);
                    if(!m_hud_controls && (m_row==Row::SubtitleLift || m_row==Row::HudScale))
                        m_row=move>0 ? Row::Size : Row::Framing;
                } else if (step || activate) {
                    out.menu_action = true;
                    auto& camera=m_preferences.current.camera;
                    auto& detail=m_preferences.current.detail;
                    auto& keys=m_preferences.shortcuts;
                    auto& hands=m_preferences.motion;
                    const auto cycle=[&](int v,int n) {return (v+n+(step<0 ? -1 : 1))%n;};
                    const auto change=[&](int8_t& v,int min,int max) {
                        v=int8_t(activate ? 0 : std::clamp(v+step,min,max));
                    };
                    switch (m_row) {
                    case Row::Book: book();break;
                    case Row::Screen: theater();break;
                    case Row::Magnify: x.zoom=int8_t(activate ? 4 : std::clamp(x.zoom+step,0,12));break;
                    case Row::BookDistance: x.distance=int8_t(activate ? 12 : std::clamp(x.distance+step,7,30));break;
                    case Row::BookHeight: change(x.height,-6,6);break;
                    case Row::BookFollow: x.follow=!x.follow;break;
                    case Row::PanX: change(m_pan_x,-10,10);break;
                    case Row::PanY: change(m_pan_y,-10,10);break;
                    case Row::Stabilize: x.comfort=int8_t(cycle(m_manual_comfort ? 0 : x.comfort,4));m_manual_comfort=false;break;
                    case Row::Reconstruction: x.detail=int8_t(cycle(x.detail,6));break;
                    case Row::Effects: x.reflections=int8_t(cycle(x.reflections,3));break;
                    case Row::Snap: hands.snap=int8_t(cycle(hands.snap,4));break;
                    case Row::Relative: hands.relative=!hands.relative;break;
                    case Row::Aim: x.aim=int8_t(cycle(x.aim,3));break;
                    case Row::Level: change(camera.cinema,0,3);m_manual_comfort=true;break;
                    case Row::Pitch: change(camera.pitch,-6,6); break;
                    case Row::ShotHeight: change(camera.height,-10,10); break;
                    case Row::ShotSide: change(camera.lateral,-20,20); break;
                    case Row::ShotForward: change(camera.forward,-10,10); break;
                    case Row::ShotLimit: change(camera.guard,0,3); break;
                    case Row::ShotReset:
                        if(activate) {
                            camera.cinema=camera.pitch=camera.height=camera.lateral=camera.forward=camera.guard=0;
                            m_manual_comfort=true;
                        }
                        break;
                    case Row::Pointer: hands.pointer=int8_t(cycle(hands.pointer,3)); break;
                    case Row::SwapSticks: hands.swap_sticks=!hands.swap_sticks; break;
                    case Row::Deadzone: hands.deadzone=int8_t(activate ? 3 : std::clamp(hands.deadzone+step,1,6)); break;
                    case Row::TurnSpeed: hands.turn=int8_t(activate ? 2 : std::clamp(hands.turn+step,0,5)); break;
                    case Row::Invert: hands.invert=!hands.invert; break;
                    case Row::Haptics: change(hands.haptics,0,4); break;
                    case Row::TriggerL: case Row::TriggerR: case Row::GripL: case Row::GripR: {
                        auto& binding=hands.bindings[int(m_row)-int(Row::TriggerL)];
                        binding=int8_t(cycle(binding,StockMotionOptions::Count));
                        break;
                    }
                    case Row::Drag: change(hands.drag,0,4); break;
                    case Row::Pointing: change(hands.pointing,0,4); break;
                    case Row::ChoiceX: case Row::ChoiceY: case Row::ChoiceA: case Row::ChoiceB: {
                        auto& key=hands.face[int(m_row)-int(Row::ChoiceX)];
                        do {key=int8_t(cycle(key,StockMotionOptions::Choices));}
                        while(key!=StockMotionOptions::Disabled && key<StockMotionOptions::Space);
                        break;
                    }
                    case Row::ChoiceReset:
                        if(activate) hands.face=StockMotionOptions{}.face;
                        break;
                    case Row::HandsReset:
                        if(activate) {
                            hands.pointer=1;hands.swap_sticks=hands.invert=0;
                            hands.deadzone=3;hands.turn=hands.haptics=2;
                            hands.snap=hands.relative=x.aim=0;
                        }
                        break;
                    case Row::BindReset:
                        if(activate) {hands.bindings=StockMotionOptions{}.bindings;hands.drag=hands.pointing=2;}
                        break;
                    case Row::Center:
                        if (activate) { pressed |= Recenter; m_menu = false; }
                        break;
                    case Row::Framing:
                        out.toggle_dialogue = true;
                        out.reverse_framing = step < 0;
                        break;
                    case Row::SubtitleLift:
                        m_hud.subtitle_lift=activate ? 0 : static_cast<int8_t>(std::clamp(
                            m_hud.subtitle_lift+step,-StockHudTuning::lift_limit,StockHudTuning::lift_limit));
                        break;
                    case Row::HudScale:
                        m_hud.hud_scale=activate ? 0 : static_cast<int8_t>(std::clamp(
                            m_hud.hud_scale+step,-StockHudTuning::scale_limit,StockHudTuning::scale_limit));
                        break;
                    case Row::Size: if (step) pressed |= step > 0 ? Larger : Smaller; break;
                    case Row::Distance: if (step) pressed |= step > 0 ? Farther : Nearer; break;
                    case Row::Height: if (step) pressed |= step > 0 ? Higher : Lower; break;
                    case Row::Reset: if (activate) pressed |= ResetLayout; break;
                    case Row::Hints:
                        m_hud.hint_lift=int8_t(activate ? 0 : std::clamp(m_hud.hint_lift+step,0,StockHudTuning::lift_limit));
                        break;
                    case Row::Relief:
                        change(m_hud.marker_relief,-StockHudTuning::relief_limit,StockHudTuning::relief_limit);
                        break;
                    case Row::MarkerZoom: change(m_hud.marker_zoom,0,StockHudTuning::zoom_limit); break;
                    case Row::MarkerInput:
                        if(native) m_hud.native_plane=int8_t(!activate && step>0);
                        else m_hud.shared_markers=int8_t(!activate && step>0);
                        break;
                    case Row::Boost:
                        m_boost=uint8_t(activate ? 0 : std::clamp(m_boost+step,0,StockHudTuning::scale_limit));
                        break;
                    case Row::Stats: m_performance=!m_performance; break;
                    case Row::RouteInfo: m_route_info=uint8_t(cycle(m_route_info,3)); break;
                    case Row::Spectator: m_preferences.rendering.unmirrored=!m_preferences.rendering.unmirrored; break;
                    case Row::Focus: m_preferences.rendering.original_dof=!m_preferences.rendering.original_dof; break;
                    case Row::Temporal:
                        if(m_depth_option) m_preferences.rendering.original_depth=!m_preferences.rendering.original_depth;
                        break;
                    case Row::EyeScale:
                        m_preferences.rendering.eye_scale=uint8_t(activate ? 100 : std::clamp(
                            int(m_preferences.rendering.eye_scale)+step*10,60,120));
                        break;
                    case Row::HeadsetStats:
                    case Row::PairStats: m_performance=!m_performance; break;
                    case Row::RenderReset: if(activate) m_preferences.rendering={}; break;
                    case Row::ResetHud:
                        if(activate) {
                            m_hud={};m_boost=0;m_reader=false;
                            m_preferences.current.dialogue_zoom=StockPreset{}.dialogue_zoom;
                            detail.inspect_zoom=detail.contrast=camera.hud_depth=0;
                        }
                        break;
                    case Row::Horizon: change(camera.horizon,0,3); break;
                    case Row::Damping: change(camera.damping,0,3); break;
                    case Row::Vignette: change(camera.vignette,0,3); break;
                    case Row::Sharp: change(detail.sharp,0,4); break;
                    case Row::Stability: change(detail.stability,0,3); break;
                    case Row::Contrast: change(detail.contrast,0,3); break;
                    case Row::InspectZoom: change(detail.inspect_zoom,0,3); break;
                    case Row::HudDepth: change(camera.hud_depth,-1,5); break;
                    case Row::ReaderZoom:
                        if(activate) m_preferences.current.dialogue_zoom=StockPreset{}.dialogue_zoom;
                        else change(m_preferences.current.dialogue_zoom,0,StockHudTuning::zoom_limit);
                        break;
                    case Row::DetailReset: if(activate) {
                        detail={};camera.hud_depth=0;m_reader=false;
                        m_preferences.current.dialogue_zoom=StockPreset{}.dialogue_zoom;
                    } break;
                    case Row::Yaw: change(camera.yaw,-4,4); break;
                    case Row::Lateral: change(camera.lateral,-20,20); break;
                    case Row::Dolly: change(camera.dolly,-10,15); break;
                    case Row::Bump: change(camera.bump,0,3); break;
                    case Row::ShotGuard: change(camera.guard,0,3); break;
                    case Row::RigReset: if(activate) camera.yaw=camera.lateral=camera.dolly=camera.bump=camera.guard=0; break;
                    case Row::Inset: change(m_hud.inset,0,3); break;
                    case Row::SubtitleFit: change(m_hud.subtitle_fit,0,3); break;
                    case Row::ComfortReset:
                        if(activate) {
                            camera.horizon=camera.damping=camera.vignette=0;
                            m_hud.inset=m_hud.subtitle_fit=0;
                        }
                        break;
                    case Row::World: change(camera.world,-4,5); break;
                    case Row::Travel: change(camera.travel,-5,2); break;
                    case Row::Vertical: change(camera.height,-10,10); break;
                    case Row::Forward: change(camera.forward,-10,10); break;
                    case Row::CameraReset:
                        if(activate) camera.world=camera.travel=camera.height=camera.forward=0;
                        break;
                    case Row::Slot: m_preferences.selected=uint8_t(cycle(out.selected,3)); break;
                    case Row::Save:
                        if(activate) {
                            m_preferences.saved[out.selected]=m_preferences.current;
                            m_preferences.saved[out.selected].framing=m_framing;
                            m_preferences.occupied|=uint8_t(1u<<out.selected);
                        }
                        break;
                    case Row::Load:
                        if(activate && (out.occupied & (1u<<out.selected))) {
                            restore_slot(m_preferences.saved[out.selected]);
                            out.restore_framing=true;
                            out.toggle_dialogue=false;
                            m_restore=false;
                        }
                        break;
                    case Row::Tap: keys.tap=StickAction(cycle(int(keys.tap),int(StickAction::Count))); break;
                    case Row::Hold: keys.hold=StickAction(cycle(int(keys.hold),int(StickAction::Count))); break;
                    case Row::Duration: keys.tenths=uint8_t(activate ? 8 : std::clamp(keys.tenths+step,5,15)); break;
                    case Row::KeysReset: if(activate) keys={}; break;
                    case Row::CinemaClose:
                    case Row::HandsClose:
                    case Row::BindClose:
                    case Row::ChoiceClose:
                    case Row::DetailClose:
                    case Row::BookClose:
                    case Row::AdvancedClose:
                    case Row::RigClose:
                    case Row::ComfortClose:
                    case Row::HeadsetClose:
                    case Row::RenderClose:
                    case Row::ProfilesClose:
                    case Row::CameraClose:
                    case Row::ReadingClose:
                    case Row::Close: if (activate) m_menu = false; break;
                    default: break;
                    }
                }
            }
            out.menu_open = m_menu;
            if(!m_menu) {m_pointer={};m_pointing=false;}
            out.row = m_row;
            out.page=m_page;
            out.performance=m_performance;
        }
        out.recenter = (pressed & Recenter) != 0;
        if (pressed & ResetLayout) m_layout = m_default;
        else {
            if (const auto step = int(bool(pressed & Larger)) - int(bool(pressed & Smaller)); step) {
                const float factor = step > 0 ? 1.05f : 1.f/1.05f;
                // Adjust the angular cap too: width alone may already be FOV-limited.
                m_layout.width = std::clamp(m_layout.width * factor,.25f,10.f);
                m_layout.safe_fraction = std::clamp(m_layout.safe_fraction * factor,.5f,.95f);
            }
            m_layout.distance = std::clamp(m_layout.distance + .1f *
                (int(bool(pressed & Farther)) - int(bool(pressed & Nearer))),.25f,10.f);
            m_layout.vertical_offset = std::clamp(m_layout.vertical_offset + .05f *
                (int(bool(pressed & Higher)) - int(bool(pressed & Lower))),-5.f,5.f);
        }
        out.layout_changed |= m_layout != out.layout;
        out.layout = m_layout;
        out.hud_changed|=m_hud!=out.hud || m_boost!=out.read_boost;
        out.read_boost=m_boost;
        out.hud=m_hud;
        auto& preset=m_preferences.current;
        preset.layout=m_layout;
        preset.hud=m_hud;
        preset.boost=m_boost;
        if(out.toggle_dialogue) m_framing=next_stock_framing(m_framing,out.reverse_framing);
        m_preferences.performance=m_performance;
        out.framing=m_framing;
        out.camera=preset.camera;
        out.detail=preset.detail;
        out.reader=m_reader;
        out.dialogue_zoom=preset.dialogue_zoom;
        out.shortcuts=m_preferences.shortcuts;
        out.selected=m_preferences.selected;
        out.occupied=m_preferences.occupied;
        out.save_requested=enable_menu && prior!=m_preferences;
        out.requested=m_preferences.rendering;
        out.route_info=m_route_info;
        out.motion=m_preferences.motion;
        out.experience=m_preferences.experience;
        out.document=m_document;
        out.theater=m_theater;
        out.manual_comfort=m_manual_comfort;
        out.pan_x=m_pan_x;out.pan_y=m_pan_y;
        return out;
    }
private:
    int8_t m_last_level{2};
    Pointer m_pointer{};
    bool m_pointing{};
    LiveUiLayout m_default{}, m_layout{};
    StockHudTuning m_hud{};
    bool m_hud_controls{};
    uint32_t m_previous{};
    bool m_armed{};
    bool m_menu{};
    bool m_performance{},m_reader{};
    bool m_document{},m_theater{},m_manual_comfort{};
    int8_t m_pan_x{},m_pan_y{};
    Row m_row{};
    Page m_page{};
    uint8_t m_boost{};
    StockPreferences m_preferences{};
    // F8, controller shortcuts and in-session slot loads never rewrite the
    // launcher's startup choice, even when another setting is auto-saved.
    StockFraming m_framing{StockFraming::Full};
    bool m_restore{};
    bool m_render_page{},m_depth_option{},m_headset_page{};
    StockRendering m_running{};
    uint8_t m_route_info{};
    void restore_slot(const StockPreset& s) noexcept {
        const auto startup=m_preferences.current.framing;
        m_framing=s.framing;
        m_preferences.current=s;
        m_preferences.current.framing=startup;
        m_layout=s.layout;
        m_hud=s.hud;
        m_boost=s.boost;
        m_restore=true;
    }
};

// One instance per controller. Both sticks must be clicked together; never
// turn a missed sample, a reconnect or the end of a hold into a tap.
class GamepadShortcut {
public:
    uint32_t navigation(uint32_t keys, bool other) noexcept {
        // One action per release, including after connecting with a held button.
        const bool edge = m_neutral && !other && keys && !(keys & (keys - 1));
        m_neutral = !keys && !other;
        return edge ? keys : 0;
    }
    uint32_t poll(uint64_t now_ms, bool left, bool right, bool other, uint64_t hold_ms=800) noexcept {
        if (now_ms - m_sample > 250) m_neutral = false;
        if (other || now_ms - m_sample > 250) m_state = State::Blocked;
        m_sample = now_ms;
        if (other) return 0;
        if (!left || !right) {
            const bool tap = m_state == State::Both && now_ms - m_start < hold_ms;
            if (!left && !right) m_state = State::Ready;
            else if (m_state == State::Ready) {
                m_start = now_ms;
                m_state = left ? State::Left : State::Right;
            } else if (m_state != (left ? State::Left : State::Right)) {
                m_state = State::Blocked;
            }
            return tap ? LiveControls::Dialogue : 0u;
        }
        if (m_state == State::Blocked) return 0;
        if (m_state != State::Both) {
            if (m_state != State::Ready && now_ms - m_start > 150) {
                m_state = State::Blocked;
                return 0;
            }
            m_state = State::Both;
            m_start = now_ms;
        } else if (now_ms - m_start >= hold_ms) {
            m_state = State::Blocked;
            return LiveControls::Recenter;
        }
        return 0;
    }
private:
    enum class State { Blocked, Ready, Left, Right, Both };
    State m_state{State::Blocked};
    uint64_t m_start{}, m_sample{};
    bool m_neutral{};
};

} // namespace detroitvr
