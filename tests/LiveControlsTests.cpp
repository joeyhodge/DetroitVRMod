#include "runtime/LiveControls.hpp"
#include "runtime/StockMotionKeys.hpp"
#include "runtime/StockDeliveryMonitor.hpp"
#include "runtime/StockFraming.hpp"
#include "runtime/StockPreferencesFile.hpp"

#include <cstdlib>
#include <iostream>
#include <limits>

namespace {
void require(bool value,const char* why) {
    if (!value) {std::cerr << "FAILED: " << why << '\n';std::exit(1);}
}

void motion_controls() {
    using namespace detroitvr;
    using C=LiveControls;
    StockMotionKeys keys;
    LiveControls controls;
    controls.configure({},true);
    auto poll=[&](bool menu=false,bool center=false,float x=0,float y=0,float select=0,float back=0) {
        auto mask=keys.sample(menu,center,x,y,select,back);
        return controls.poll({true,false,false,mask},true);
    };
    require(!poll(true).menu_open && !poll().menu_open,"ignore held buttons on first sync");
    require(poll(true).menu_open && poll(true).menu_open,"controller opens menu once");
    poll();
    require(poll(false,false,0,-1).row!=C::Row::Center,"thumbstick advances");
    const auto down=keys.sample(false,false,.9f,-.5f,0,0);
    require(down==C::Down,"one axis per excursion");
    poll();
    require(!poll(false,false,0,0,0,1).menu_open,"trigger back");
    poll();
    require(poll(false,true).recenter && !poll(false,true).recenter,"one motion recenter");
    keys.reset();
    require(!poll(false,true).recenter,"focus return");
    poll();
    require(!keys.sample(true,false,2,0,0,0) && !keys.sample(true,false,0,0,0,0),"invalid axis disarms");
}

void reader_shortcut() {
    using namespace detroitvr;
    using C=LiveControls;
    StockPreferences prefs;
    prefs.shortcuts.tap=StickAction::Reader;
    prefs.current.hud.marker_zoom=1;
    prefs.current.dialogue_zoom=4;
    prefs.current.detail.inspect_zoom=1;
    auto file=preferences::encode(prefs);
    require(file.starts_with("DetroitVR-8 ") && preferences::decode(file)==prefs,"independent dialogue preset");
    const auto bad=file.rfind(" 3\n");
    require(bad!=file.npos,"saved reader setting");
    file.replace(bad,2," 258");
    require(!preferences::decode(file),"validate reader setting before narrowing");
    C c;
    c.configure({},true);
    c.restore(prefs);
    auto poll=[&](uint32_t key=0,bool held=false,uint32_t pad=0) {
        return c.poll({true,false,false,key,held},true,pad,true);
    };
    require(poll().effective_hud().marker_percent()==120,"normal prompt");
    auto read=poll(C::Reader);
    require(read.reader && !read.save_requested && read.effective_hud().marker_percent()==180,
        "reader changes both eyes without rewriting the preset");
    require(poll(C::Reader).reader && poll(0,true).effective_hud().marker_percent()==140,
        "held F6 never repeats and investigation wins");
    require(poll().effective_hud().marker_percent()==180 && !poll(0,false,C::Dialogue).reader,
        "stick reader toggles independently of framing");
    require(poll(C::Reader).reader && !c.poll({},true).reader,"clear transient reader on focus loss");
}
void startup_framing() {
    using namespace detroitvr;
    using C=LiveControls;
    using F=StockFraming;
    StockPreferences p;
    p.current.framing=F::Wide;
    p.current.hud.subtitle_lift=2;
    p.shortcuts.tap=StickAction::Framing;
    p.saved[1]=p.current;
    p.occupied=2;
    const auto explicit_wide=preferences::encode(p);
    require(explicit_wide.starts_with("DetroitVR-11 ") && preferences::decode(explicit_wide)==p,
        "the desktop launcher can explicitly choose Wide at startup");
    auto legacy=explicit_wide;
    legacy.replace(0,12,"DetroitVR-10");
    p.current.framing=F::Full;
    require(preferences::decode(legacy)==p,"old F8 state does not letterbox startup or erase camera slots");
    auto v1=preferences::encode(p);
    require(v1.starts_with("DetroitVR-1 "),"default framing remains backwards compatible");
    const auto framing_field=v1.find(" 0 0 2 ",v1.find('\n'));
    require(framing_field!=v1.npos,"v1 framing field");
    v1[framing_field+1]='1';
    require(preferences::decode(v1)==p,"an old Fitted profile opens Full lens");
    v1[framing_field+1]='9';
    require(!preferences::decode(v1),"migration must not accept invalid framing");
    C c;
    c.configure({},true);
    c.restore(p);
    auto poll=[&](uint32_t key=0,uint32_t pad=0){return c.poll({true,false,false,key},true,pad);};
    require(poll().framing==F::Full,"full lens on first sample");
    auto first=poll(C::Dialogue);
    require(first.framing==F::Fitted && !first.save_requested,"F8 is transient");
    poll();
    require(poll(C::Dialogue).framing==F::Wide,"F8 still cycles");
    poll();
    auto changed=poll(C::Performance);
    require(changed.save_requested && changed.framing==F::Wide && c.preferences().current.framing==F::Full,
        "another setting cannot persist the live reading window");
    C relaunched;
    relaunched.configure({},true);
    relaunched.restore(c.preferences());
    require(relaunched.poll({true},true).framing==F::Full,"restart after F8 and stats opens Full lens");
    auto tap=poll(0,C::Dialogue);
    require(tap.framing==F::Full && !tap.save_requested,"controller framing is transient too");
}

void profiles() {
    using namespace detroitvr;
    using C=LiveControls;
    auto p=StockPreferences{};
    p.current={{.733333f,4.04f,.25f,-2.f},{-3,2,3,3},{-4,2,10,-10},StockFraming::Wide,1};
    p.shortcuts={StickAction::Framing,StickAction::Stats,6};
    p.selected=2;
    p.occupied=2;
    p.saved[1]=p.current;
    p.performance=true;
    const auto contents=preferences::encode(p);
    require(preferences::decode(contents)==p,"lossless preset serialization");
    require(!preferences::decode(contents+" junk") && !preferences::decode(contents.substr(0,50)) &&
        !preferences::decode("DetroitVR-1 257 1 8 0 0 0"+contents.substr(contents.find('\n'))) &&
        !preferences::decode(std::string(4097,' ')) && !preferences::decode("DetroitVR-2"+contents.substr(11)),
        "do not partially import malformed, narrowed or forward version data");
    const auto path=std::filesystem::temp_directory_path()/
        ("DetroitVR-prefs-"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count())+".ini");
    require(!std::filesystem::exists(path) && preferences::save(path,{}) &&
        preferences::save(path,p) && preferences::load(path)==p,"replace previous settings on disk");
    auto bad=p;
    bad.current.layout.distance=std::numeric_limits<float>::quiet_NaN();
    require(!preferences::save(path,bad) && preferences::load(path)==p,"bad update cannot damage good file");
    std::filesystem::remove(path);
    LiveControls c;
    c.configure({},true);
    c.restore(p);
    auto x=c.poll({false},true);
    require(x.restore_framing && x.framing==StockFraming::Wide && x.camera==p.current.camera &&
        !x.performance && !x.save_requested && c.hold_ms()==600,"first update restores comfort without showing unfocused stats");
    require(c.poll({true},true).performance,"stats restore on focus");
    auto pad=[&](uint32_t edge){return c.poll({true},true,edge);};
    auto tap=[&](uint32_t k){pad(0);return c.poll({true,false,false,k},true);};
    require(pad(C::Dialogue).framing==StockFraming::Full && !pad(C::Recenter).performance,
        "tap and hold mapping independent");
    require(tap(C::Menu).menu_open && tap(C::Left).page==C::Page::Profiles,"keyboard always opens");
    tap(C::Down);tap(C::Down);
    require(tap(C::Select).save_requested && c.preferences().occupied==6 &&
        c.preferences().saved[2].framing==StockFraming::Full && c.preferences().current.framing==StockFraming::Wide,
        "slot saves live framing independently of startup choice");
    require(tap(C::NextPage).page==C::Page::Quick && tap(C::Right).page==C::Page::Reading &&
        tap(C::Right).page==C::Page::Camera,"pages wrap");
    tap(C::Down);
    require(tap(C::Right).camera.world==-3,"change scale");
    tap(C::Down);
    require(!tap(C::Right).save_requested,"no repeat at upper travel limit");
    tap(C::Down);tap(C::Down);tap(C::Down);
    require(tap(C::Select).camera==StockCameraTuning{},"camera reset");
    tap(C::NextPage);tap(C::Down);tap(C::Down);tap(C::Down);
    auto loaded=tap(C::Select);
    require(loaded.restore_framing && loaded.camera==p.current.camera && loaded.framing==StockFraming::Full &&
        !loaded.performance && c.preferences().saved[1]==p.saved[1] && c.preferences().current.framing==StockFraming::Wide,
        "load does not overwrite startup framing, controller or other slots");
    tap(C::Down);tap(C::Down);tap(C::Down);tap(C::Down);
    require(tap(C::Select).shortcuts==StockShortcuts{} && pad(C::Recenter).pad_recenter,"recover shortcut defaults");
}

void rendering_controls() {
    using namespace detroitvr;
    using C=LiveControls;
    StockPreferences p{};
    auto text=preferences::encode(p);
    require(text.starts_with("DetroitVR-1 ") && preferences::decode(text)==p,"old settings are unchanged");
    C c;
    c.configure({},true);
    auto f7=[&] {
        c.poll({true},true);
        return c.poll({true,false,false,C::RenderingMenu},true);
    };
    require(!f7().menu_open,"render shortcut requires an eligible launch profile");
    c.enable_render_page(true);
    const auto direct=f7();
    require(direct.menu_open && direct.page==C::Page::Rendering && direct.row==C::Row::RenderPage &&
        !direct.save_requested && !direct.toggle_dialogue,"F7 opens rendering without changing settings");
    require(c.poll({true,false,false,C::RenderingMenu},true).menu_open && !f7().menu_open,
        "held F7 does not repeat; second press closes");
    auto press=[&](uint32_t edge) {
        c.poll({true},true);
        if(edge==C::Menu) return c.poll({true,false,false,C::Menu},true);
        return c.poll({true},true,edge);
    };
    press(C::Menu);
    require(press(C::Left).page==C::Page::Rendering,"render page accessible from quick settings");
    press(C::Down);
    auto u=press(C::Right);
    require(!u.save_requested && u.route_info==1 && !u.toggle_dialogue,"sync details do not change the route");
    require(press(C::Right).route_info==2 && press(C::Right).route_info==0,"native information wraps to AFR");
    for(auto row:{C::Row::Spectator,C::Row::Focus,C::Row::Temporal}) {
        require(press(C::Down).row==row,"render control order");
        u=press(C::Select);
        require(u.save_requested && u.running==StockRendering{},"restart-only changes");
    }
    auto saved=c.preferences();
    text=preferences::encode(saved);
    require(u.requested==StockRendering{true,true,true} && preferences::decode(text)==saved &&
            text.starts_with("DetroitVR-2 "),"render restart roundtrip");
    text.replace(text.find("render 7"),8,"render 8");
    require(!preferences::decode(text),"reject unrecognized render options");
    c.configure({},true);
    c.restore(saved);
    c.enable_render_page(false);
    require(press(C::Menu).running==saved.rendering,"restored launch profile");
    press(C::Left);
    for(int i=0;i<4;++i) press(C::Down);
    u=press(C::Select);
    require(u.row==C::Row::Temporal && !u.depth_option && !u.save_requested,"WMR cannot enable center depth");
    press(C::Down);
    require(press(C::Right).performance,"live pair stats");
    press(C::Down);
    u=press(C::Select);
    require(u.requested==StockRendering{} && u.running==saved.rendering && u.performance,"pending reset keeps stats and active state");
    press(C::Down);
    require(!press(C::Select).menu_open,"render page close");
    c.configure({},true);
    c.enable_render_page(false,true);
    require(f7().page==C::Page::Rendering && press(C::NextPage).page==C::Page::Headset,"F7, F10 headset page");
    require(press(C::Down).row==C::Row::EyeScale,"target size control");
    u=press(C::Left);
    require(u.save_requested && u.running.eye_scale==100 && u.requested.eye_scale==90,"resize only at next launch");
    auto profile=c.preferences();
    auto encoded=preferences::encode(profile);
    require(encoded.starts_with("DetroitVR-3 ") && preferences::decode(encoded)==profile,"headset settings roundtrip");
    encoded.replace(encoded.find("eyeScale 90"),11,"eyeScale 91");
    require(!preferences::decode(encoded),"invalid scale rejected");
    for(int i=0;i<10;++i) u=press(C::Right);
    require(u.requested.eye_scale==120 && !u.save_requested,"scale ceiling");
    for(int i=0;i<10;++i) u=press(C::Left);
    require(u.requested.eye_scale==60 && !u.save_requested,"scale floor");
    require(press(C::Select).requested.eye_scale==100,"reset XR targets");
    require(press(C::NextPage).page==C::Page::Comfort,"comfort page");
    for(int i=0;i<5;++i) {
        press(C::Down);
        require(press(C::Right).save_requested,"comfort setting persists");
    }
    auto advanced=c.preferences();
    require(advanced.current.camera.damping==1 && advanced.current.hud.inset==1,"live comfort tuning");
    advanced.saved[0]=advanced.current;
    advanced.current={};
    encoded=preferences::encode(advanced);
    require(encoded.starts_with("DetroitVR-4 ") && preferences::decode(encoded)==advanced,"v4 saved slot");
    encoded.replace(encoded.find(" 1 1 1 1 1\n"),10," 4 1 1 1 1");
    require(!preferences::decode(encoded),"invalid up axis");
    auto& h=advanced.saved[0].hud;
    h.marker_relief=-2;
    h.marker_zoom=3;
    h.shared_markers=1;
    encoded=preferences::encode(advanced);
    require(encoded.starts_with("DetroitVR-5 ") && preferences::decode(encoded)==advanced,"v5 prompt preset roundtrip");
    auto invalid=encoded;
    invalid.replace(invalid.rfind(" 3 1\n"),4," 6 1");
    require(!preferences::decode(invalid),"oversized prompt zoom rejected");
    invalid=encoded;
    invalid.replace(invalid.rfind(" 3 1\n"),4," 3 257");
    require(!preferences::decode(invalid),"invalid shared marker flag rejected before narrowing");
    h.native_plane=1;
    const auto plane=preferences::encode(advanced);
    require(plane.starts_with("DetroitVR-7 ") && preferences::decode(plane)==advanced,
            "independent Native plane in a saved slot with shared Sync markers");
    invalid=plane;
    invalid.replace(invalid.rfind(" 1\n"),2," 17");
    require(!preferences::decode(invalid),"reject truncated flag values before bit packing");
    h.native_plane=0;
    require(preferences::encode(advanced)==encoded,"default plane keeps legacy format");
    press(C::Down);
    require(press(C::Select).camera==StockCameraTuning{},"comfort reset");
    require(press(C::NextPage).page==C::Page::Detail,"detail page");
    press(C::Down);
    require(press(C::Right).detail.sharp==1,"live resolve override");
    press(C::Down);press(C::Down);
    require(press(C::Right).detail.contrast==1,"subtitle contrast");
    press(C::Down);
    require(press(C::Right).detail.inspect_zoom==1,"inspection size");
    press(C::Down);
    require(press(C::Right).camera.hud_depth==1,"reading plane");
    require(press(C::NextPage).page==C::Page::Rig,"rig page");
    press(C::Down);
    require(press(C::Left).camera.yaw==-1,"yaw override");
    for(int i=0;i<4;++i) press(C::Down);
    require(press(C::Right).camera.guard==1 && press(C::Right).camera.guard==2 &&
        press(C::Right).camera.guard==3 && press(C::Select).camera.guard==0,"shot guards can be cleared in the headset");
    require(press(C::NextPage).page==C::Page::Cinema && press(C::NextPage).page==C::Page::Hands &&
        press(C::NextPage).page==C::Page::Bindings && press(C::NextPage).page==C::Page::Choices &&
        press(C::NextPage).page==C::Page::Documents && press(C::NextPage).page==C::Page::Advanced &&
        press(C::NextPage).page==C::Page::Quick,"motion and reading pages wrap to quick");
    press(C::NextPage);press(C::NextPage);
    for(int i=0;i<5;++i) press(C::Down);
    auto reset=press(C::Select);
    require(reset.row==C::Row::CameraReset && reset.camera.hud_depth==1 && reset.camera.yaw==-1,
            "camera scale reset preserves the HUD and rig");
    press(C::Down);press(C::Down);
    require(press(C::Left).page==C::Page::Reading,"navigate back to reading");
    for(int i=0;i<7;++i) press(C::Down);
    reset=press(C::Select);
    require(reset.row==C::Row::ResetHud && reset.camera.hud_depth==0 && !reset.detail.inspect_zoom &&
            !reset.detail.contrast && reset.camera.yaw==-1 && reset.detail.sharp==1,
            "reading reset preserves the rig and image controls");
    advanced.saved[0].detail={4,3,2,1};
    auto& rig=advanced.saved[0].camera;
    rig.yaw=-4;rig.lateral=-20;rig.dolly=-10;rig.hud_depth=5;rig.bump=3;
    encoded=preferences::encode(advanced);
    require(encoded.starts_with("DetroitVR-6 ") && preferences::decode(encoded)==advanced,"v6 detail and rig");
    invalid=encoded;
    invalid.replace(invalid.find(" 4 3 2 1\n"),8," 260 3 2 1");
    require(!preferences::decode(invalid),"detail values validated before narrowing");
    StockCameraRequest req;
    req.set(rig);
    require(req.camera()==rig,"publish all fields atomically");
    for(int guard=1;guard<=3;++guard) {
        auto guarded=advanced;
        auto& camera=guarded.current.camera;
        camera.guard=int8_t(guard);
        camera.travel=2;
        camera.hud_depth=5;
        req.set(camera);
        require(req.camera()==camera,"guard reuses spare bits, not travel or HUD depth");
        auto data=preferences::encode(guarded);
        require(data.starts_with("DetroitVR-9 ") && preferences::decode(data)==guarded,"persist shot guard");
        data.replace(data.size()-2,1,"258");
        require(!preferences::decode(data),"guard validated before narrowing");
    }
    req.set(rig);
    rig.yaw=5;
    req.set(rig);
    require(req.camera().yaw==-4,"invalid request does not replace tuning");
    c.configure({},true);
    c.restore(profile);
    c.enable_render_page(false,true);
    require(f7().running.eye_scale==90,"new launch applies target size");
}

void gamepad_shortcuts() {
    using C=detroitvr::LiveControls;
    detroitvr::GamepadShortcut pad, second;
    const auto both=[&](uint64_t t){return pad.poll(t,true,true,false);};
    const auto up=[&](uint64_t t){return pad.poll(t,false,false,false);};
    require(!both(10) && !up(30),"opening with both sticks depressed does nothing");
    require(!pad.poll(50,true,false,false) && !both(110) && !both(150) &&
        pad.poll(180,true,false,false)==C::Dialogue && !both(190) && !up(220),
        "staggered click toggles exactly once on first release; both must release to rearm");
    require(!both(250) && up(290)==C::Dialogue,"direct tap toggles on release");
    require(!both(300) && !both(500) && !both(700) && !both(900) && !both(1099) &&
        both(1100)==C::Recenter && !both(1250) && !up(1270),
        "hold fires recenter once at 800ms and never toggles on release");
    require(!pad.poll(1300,false,true,false) && !both(1470) && !up(1510),
        "holding one stick during normal gameplay cannot start a late chord");
    require(!both(1550) && !pad.poll(1580,true,true,true) && !both(1590) && !up(1600),
        "a trigger or another button cancels the gesture");
    require(!both(1620) && !both(1920) && !up(1930),"a stalled input sample cannot complete a gesture");
    require(!both(1950) && !both(2150) && !both(2350) && !both(2550) && !up(2750),
        "release past the hold limit without an observed hold is not a tap");
    require(!second.poll(2750,false,false,false) && !pad.poll(2780,true,false,false) &&
        !second.poll(2780,false,true,false) && !second.poll(2800,false,false,false) && !up(2800),
        "different controllers cannot combine sticks");
    require(!both(2820),"click before focus loss");
    pad={};
    require(!both(2840) && !up(2860) && !both(2880) && up(2900)==C::Dialogue,
        "reconnect or focus change requires a new neutral sample");
}

void settings_controls() {
    using C=detroitvr::LiveControls;
    C controls;
    controls.configure({});
    auto press=[&](uint32_t k=0, uint32_t pad=0){return controls.poll({true,false,false,k},true,pad);};
    auto tap=[&](uint32_t k){press();return press(k);};
    require(!press(C::Menu).menu_open, "Insert already held at focus cannot open");
    auto opened=tap(C::Menu);
    require(opened.menu_open && opened.row==C::Row::Center && press(C::Menu).menu_open,
        "Insert opens once, focused on recenter");
    require(!tap(C::Menu).menu_open && !tap(C::Select).recenter,"closed ignores Enter");
    opened=press(0,C::Dialogue);
    require(opened.menu_open && !opened.toggle_dialogue,"stick tap is not also a framing toggle");
    require(press(0,C::Down).row==C::Row::Framing && press(0,C::Right).toggle_dialogue,
        "D-pad selects and changes framing");
    using S=detroitvr::StockFraming;
    const auto previous=press(0,C::Left);
    const auto forward=tap(C::Dialogue);
    require(previous.toggle_dialogue && previous.reverse_framing &&
        forward.toggle_dialogue && !forward.reverse_framing,"Left reverses; F8 always advances");
    require(next_stock_framing(S::Full)==S::Fitted && next_stock_framing(S::Fitted)==S::Wide &&
        next_stock_framing(S::Wide)==S::Full && next_stock_framing(S::Full,true)==S::Wide &&
        next_stock_framing(S::Wide,true)==S::Fitted && next_stock_framing(S::Fitted,true)==S::Full,
        "framing cycles through all three choices in both directions");
    tap(C::Down);
    auto changed=tap(C::Left);
    require(changed.layout_changed && changed.layout.width<2 && !press(C::Left).layout_changed,
        "change panel size once with no repeat");
    tap(C::Down);
    require(tap(C::Right).layout.distance>2,"distance");
    tap(C::Down);
    require(tap(C::Left).layout.vertical_offset<0,"height");
    tap(C::Down);
    require(press(0,C::Select).layout==detroitvr::LiveUiLayout{},"reset only panel layout");
    tap(C::Down);
    require(!tap(C::Select).menu_open, "close row");
    press(0,C::Dialogue);
    require(!press(0,C::Dialogue).menu_open,"tap again closes");
    tap(C::Menu);
    auto centered=press(0,C::Select);
    require(centered.recenter && !centered.menu_open && !press().recenter,"one menu recenter and close");
    tap(C::Menu);
    require(!press(0,C::Recenter).menu_open, "hold closes with no tap");
    tap(C::Menu);
    require(!controls.poll({},true).menu_open && !press(C::Menu).menu_open,
        "focus loss closes and must release");
    tap(C::Menu);
    require(!tap(C::Back).menu_open,"Back closes");
    require(!controls.poll({true,false,false,C::Menu},false).menu_open,"opt-out");
    controls.configure({},true);
    press();
    require(press(0,C::Dialogue).menu_open && press(0,C::Down).row==C::Row::Framing &&
        press(0,C::Down).row==C::Row::SubtitleLift,"stick tap and D-pad reach the full lens controls");
    const auto higher=press(0,C::Right);
    require(higher.hud_controls && higher.hud_changed && !higher.layout_changed &&
        !higher.toggle_dialogue && higher.hud.subtitle_lift==1,"raise subtitles independently");
    for(int i=0;i<6;++i) tap(C::Right);
    require(!tap(C::Right).hud_changed && press().hud.subtitle_lift==3,"bounded subtitle lift");
    for(int i=0;i<10;++i) tap(C::Left);
    require(press().hud.subtitle_lift==-3 && tap(C::Select).hud.subtitle_lift==0,
        "lower limit and Enter restores default height");
    require(tap(C::Down).row==C::Row::HudScale,"size is a separate row");
    for(int i=0;i<4;++i) press(0,C::Right);
    require(press().hud.scale_percent()==120 && !press(0,C::Right).hud_changed,"bounded HUD enlargement");
    for(int i=0;i<6;++i) press(0,C::Left);
    require(press().hud.scale_percent()==80 && !controls.poll({},true).menu_open &&
        press().hud.scale_percent()==80,"focus loss closes menu without losing the HUD setting");
    press(0,C::Dialogue);
    for(int i=0;i<3;++i) press(0,C::Down);
    const auto restored=press(0,C::Select);
    require(restored.hud_changed && restored.hud.scale_percent()==100 && !restored.layout_changed &&
        restored.menu_open,"A resets only the selected HUD row");
    detroitvr::GamepadShortcut pad;
    require(!pad.navigation(C::Select,false) && !pad.navigation(0,false) &&
        pad.navigation(C::Select,false)==C::Select && !pad.navigation(C::Select,false),
        "new controller and held A do not activate");
    pad.navigation(0,false);
    require(!pad.navigation(C::Down|C::Select,false) && !pad.navigation(C::Select,false),
        "ambiguous input waits for neutral");
    pad.navigation(0,false);
    require(!pad.navigation(C::Down,true),"ignore chords while another control is active");
}
}

int main() {
    {
        using namespace std::chrono_literals;
        using C=detroitvr::LiveControls;
        C c;
        c.configure({});
        c.poll({true},true);
        require(c.poll({true,false,false,C::Performance},true).performance &&
            c.poll({true,false,false,C::Performance},true).performance,"F9 toggles only on the rising edge");
        c.poll({true},true);
        require(!c.poll({true,false,false,C::Performance},true).performance,"F9 hides stats independently");
        detroitvr::StockDeliveryMonitor m;
        auto t=std::chrono::steady_clock::now();
        require(m.assist_start(t)==5ms,"cold startup");
        for(int i=0;i<8;++i) m.observe_fence(6500);
        m.observe_fence(90000);
        require(m.assist_start(t)==5100us,"ignore outlier fence");
        m.record(1,'G',70000,92000,0,t);
        m.record(1,'X',0,0,0,t);
        require(!m.pressure(t),"same schedule counted once");
        m.record(2,'X',0,0,0,t+50ms);
        require(m.assist_start(t+51ms)==4400us && !m.pressure(t+551ms),"bursts advance assist temporarily");
        for(int i=3;i<=25;++i) m.record(i,'T',0,0,0,t+150ms);
        require(!m.pressure(t+150ms),"timely pairs restore the normal budget");
        std::ostringstream a,b;
        m.report(a,t+2s,130000,2);
        m.report(b,t+3s,130000,2);
        require(a.str().find("1G:70:92:0")!=std::string::npos && b.str().find("pairTrail=")==std::string::npos,
            "keep the first incident until reporting, throttle snapshots");
    }
    {
        detroitvr::StockBurst m;
        std::optional<detroitvr::StockBurst::Snapshot> out;
        detroitvr::StockPairTiming r;
        r.outcome='T';r.finish=50000;
        auto push=[&](int64_t dt) { ++r.schedule;r.sample+=dt;m.record(r);m.record(r); };
        for(int i=0;i<10;++i) push(50000);
        push(100001);
        for(int i=0;i<15;++i) push(50000);
        m.drain(out,r.sample);
        require(!out,"keep the post-trigger tail");
        push(50000);m.drain(out,r.sample);
        require(out && out->count==25 && out->rows[0].schedule==3 &&
            out->line().find("trigger=11 ")!=std::string::npos,"timely gap retained across ring wrap");
        out.reset();m.boundary();push(5000000);
        r.outcome='X';push(50000);m.boundary();m.drain(out,r.sample);
        require(out && out->count==2 && out->trigger==1,"a panel is not itself a gap and seals the incident");
        out.reset();push(5000000);m.drain(out,r.sample+2000000);
        require(out && out->count==1 && out->trigger==0,"stalled recovery times out");
        out.reset();m.boundary();
        r.outcome='G';push(5000000);
        const auto guard=r;
        r.outcome='A';push(1);
        auto closed=guard;closed.outcome='C';m.record(closed);
        m.boundary();m.drain(out,r.sample);
        require(out && out->count==2 && out->rows[0].outcome=='G' &&
            out->rows[1].outcome=='A',"empty close cannot double-count a guarded schedule");
        out.reset();m.boundary();
        r.outcome='T';push(50000);
        r.outcome='G';push(199999);
        push(1);m.boundary();m.drain(out,r.sample);
        require(out && out->count==3 && out->trigger==2 && out->rows[0].outcome=='T',
            "bypass the cut cooldown at 200 ms but not before");
        out.reset();r.outcome='T';push(50000);push(300000);
        m.boundary();m.drain(out,r.sample);
        require(!out,"bound severe stall diagnostics too");
    }
    motion_controls();
    reader_shortcut();
    startup_framing();
    gamepad_shortcuts();
    profiles();
    rendering_controls();
    {
        using C=detroitvr::LiveControls;
        C c;
        c.configure({},true);
        auto tap=[&](uint32_t k){ c.poll({true},true);return c.poll({true,false,false,k},true); };
        tap(C::Menu);
        require(tap(C::Right).page==C::Page::Reading,"first row changes page");
        tap(C::Down);
        require(tap(C::Right).hud.hint_lift==1,"lift is independent");
        tap(C::Down);
        require(tap(C::Right).hud.marker_relief==1,"marker relief opt-in");
        tap(C::Select);
        require(tap(C::Left).hud.marker_relief==-1,"inverse marker shift available");
        tap(C::Down);
        require(tap(C::Right).hud.marker_percent()==120,"choice text size");
        for(int i=0;i<4;++i) tap(C::Right);
        require(tap(C::Right).hud.marker_percent()==200 && tap(C::Select).hud.marker_percent()==100,
                "choice zoom bounded and reset without changing depth");
        tap(C::Down);
        require(tap(C::Right).hud.shared_markers==1,"shared marker input opt-in");
        const auto nativeTap=[&](uint32_t k) {
            c.poll({true},true,0,true);
            return c.poll({true,false,false,k},true,0,true);
        };
        const auto plane=nativeTap(C::Right);
        require(plane.hud.native_plane && plane.hud.shared_markers && plane.hud_changed,
                "Native HUD plane is independent of shared input");
        require(!nativeTap(C::Select).hud.native_plane && c.preferences().current.hud.shared_markers,
                "reset only the current route");
        tap(C::Down);
        auto x=tap(C::Right);
        require(x.read_boost==1 && x.hud.hud_scale==0 && x.hud.reading(true,x.read_boost).hud_scale==1 &&
            x.hud.reading(false,x.read_boost)==x.hud,"hold boost changes prompts without changing user settings");
        tap(C::Down);
        require(tap(C::Select).performance,"stats toggle from the controller menu");
        tap(C::Down);
        auto reset=tap(C::Select);
        require(reset.read_boost==0 && reset.hud==detroitvr::StockHudTuning{},"reset reading");
        require(tap(C::Back).performance && !tap(C::Performance).performance,"stats separate from settings");
    }
    settings_controls();
    using C=detroitvr::LiveControls;
    C controls;controls.configure({.82f,2.f,2.f,0.f});
    const auto key=[&](uint32_t keys) {return controls.poll({true,true,true,keys});};
    require(!key(C::Recenter).recenter,"held shortcut at startup is ignored");
    controls.poll({true,false,false,0});
    const auto dialogue=[&]{return controls.poll({true,false,false,C::Dialogue}).toggle_dialogue;};
    require(dialogue() && !dialogue(),"F8 alone toggles exactly once, without Detroit's camera key");
    controls.poll({false,false,false,0});
    require(!dialogue(),"held F8 is ignored after focus loss");
    controls.poll({true,false,false,0});
    require(!key(C::Dialogue).toggle_dialogue,"modified F8 is not a shortcut");
    controls.poll({true,false,false,0});
    require(!controls.poll({true,false,false,C::Recenter}).recenter,"bare R is not a shortcut");
    require(!key(C::Recenter).recenter,"adding modifiers to a held key is ignored");
    key(0);
    require(key(C::Recenter).recenter && !key(C::Recenter).recenter,"recenter fires on a rising edge only");
    key(0);require(key(C::Recenter).recenter,"released key may request another recenter");
    controls.poll({false,false,false,0});
    require(!key(C::Recenter).recenter,"focus return with a held shortcut cannot fire");
    key(0);require(!key(C::Recenter).recenter,"all modifiers must also release after focus loss");
    controls.poll({true,false,false,0});key(0);
    const auto smaller=key(C::Smaller);
    require(smaller.layout_changed && smaller.layout.width<2 && smaller.layout.safe_fraction<.82f,
        "smaller changes width and the actual FOV fit limit");
    require(!key(C::Smaller).layout_changed,"held layout shortcut does not autorepeat");
    key(0);auto restored=key(C::Larger);
    require(std::abs(restored.layout.width-2)<1e-5f && std::abs(restored.layout.safe_fraction-.82f)<1e-5f,
        "opposite size steps restore the unclamped layout");
    key(0);auto moved=key(C::Farther|C::Higher|C::Recenter);
    require(moved.recenter && moved.layout_changed && moved.layout.distance>2 && moved.layout.vertical_offset>0,
        "distance, vertical offset and recenter are independent actions");
    key(0);auto reset=key(C::ResetLayout|C::Larger|C::Farther);
    require(reset.layout_changed && reset.layout.width==2 && reset.layout.distance==2 && reset.layout.vertical_offset==0,
        "reset restores configured defaults and takes precedence over adjustment");
    key(0);require(!key(C::Smaller|C::Larger|C::Farther|C::Nearer|C::Higher|C::Lower).layout_changed,
        "opposite simultaneous actions cancel");
    for (unsigned i=0;i<600;++i) {key(0);moved=key(C::Larger|C::Farther|C::Higher);}
    require(moved.layout.width==10 && moved.layout.safe_fraction==.95f && moved.layout.distance==10 && moved.layout.vertical_offset==5,
        "upper limits remain bounded");
    require(!key(C::Larger|C::Farther|C::Higher).layout_changed,"held keys at upper bounds are quiet");
    for (unsigned i=0;i<600;++i) {key(0);moved=key(C::Smaller|C::Nearer|C::Lower);}
    require(moved.layout.width==.25f && moved.layout.safe_fraction==.5f && moved.layout.distance==.25f && moved.layout.vertical_offset==-5,
        "lower limits remain bounded");
    controls.configure({std::numeric_limits<float>::quiet_NaN(),std::numeric_limits<float>::infinity(),-2,20});
    auto sanitized=controls.poll({true,false,false,0}).layout;
    require(sanitized.safe_fraction==.82f && sanitized.distance==2 && sanitized.width==.25f && sanitized.vertical_offset==5,
        "invalid defaults cannot propagate nonfinite or out-of-range layout values");
    controls.poll({false,false,false,0});
    for(unsigned i=0;i<100;++i) require(!key(C::Recenter|C::Smaller).recenter,"inactive input cannot rearm without release");
    std::cout << "Live controls focus, edge, persistence and layout bounds tests passed\n";
}
