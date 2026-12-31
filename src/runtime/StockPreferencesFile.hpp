#pragma once

#include "StockPreferences.hpp"
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <limits>
#include <locale>
#include <optional>
#include <sstream>
#include <string_view>

namespace detroitvr::preferences {

constexpr const wchar_t* fixed_profile(bool epic,bool simulator) noexcept {
    if(epic) return simulator ? L"Preferences-Epic-Simulator.ini" : L"Preferences-Epic-WMR.ini";
    return simulator ? L"Preferences-Simulator.ini" : L"Preferences-WMR.ini";
}

constexpr bool accepts_fixed_profile(std::wstring_view name,bool epic_sim,bool epic_wmr) noexcept {
    if(epic_sim || epic_wmr) return epic_sim!=epic_wmr && name==fixed_profile(true,epic_sim);
    return name==fixed_profile(false,false) || name==fixed_profile(false,true) || name==L"Preferences-OpenXR.ini";
}

inline bool accepts_profile(std::wstring_view name,std::wstring_view id,bool epic_sim,bool epic_wmr,bool epic_xr) {
    if(epic_xr && (epic_sim || epic_wmr)) return false;
    if(id.empty()) return !epic_xr && accepts_fixed_profile(name,epic_sim,epic_wmr);
    return !epic_sim && !epic_wmr && valid_headset_id(id) && name==headset_filename(id,epic_xr);
}

// A single bounded versioned record. Reject, rather than clamp or partially
// apply, truncated profiles or values from incompatible versions.
inline std::optional<StockPreferences> decode(const std::string& text) {
    if(text.empty() || text.size()>4096) return {};
    std::istringstream in(text);
    in.imbue(std::locale::classic());
    std::string version;
    StockPreferences p;
    int tap,hold,tenths,selected,occupied,stats;
    if(!(in>>version>>tap>>hold>>tenths>>selected>>occupied>>stats)) return {};
    const bool v13=version=="DetroitVR-13";
    const bool v12=v13 || version=="DetroitVR-12";
    const bool v11=v12 || version=="DetroitVR-11";
    const bool v10=v11 || version=="DetroitVR-10";
    const bool v9=v10 || version=="DetroitVR-9";
    const bool v8=v9 || version=="DetroitVR-8";
    const bool v7=v8 || version=="DetroitVR-7";
    const bool v6=v7 || version=="DetroitVR-6";
    const bool v5=v6 || version=="DetroitVR-5";
    const bool v4=v5 || version=="DetroitVR-4";
    if((version!="DetroitVR-1" && version!="DetroitVR-2" && version!="DetroitVR-3" && !v4) ||
        tap<0 || tap>=int(StickAction::Count) || hold<0 || hold>=int(StickAction::Count) ||
        tenths<5 || tenths>15 || selected<0 || selected>2 || occupied<0 || occupied>=8 ||
        (stats!=0 && stats!=1)) return {};
    if(!v8 && (tap>=int(StickAction::Reader) || hold>=int(StickAction::Reader))) return {};
    if(!v13 && (tap>=int(StickAction::Document) || hold>=int(StickAction::Document))) return {};
    p.shortcuts={StickAction(tap),StickAction(hold),uint8_t(tenths)};
    p.selected=uint8_t(selected);
    p.occupied=uint8_t(occupied);
    p.performance=stats!=0;
    if(version!="DetroitVR-1") {
        std::string tag;
        int mask{};
        if(!(in>>tag>>mask) || tag!="render" || mask<0 || mask>7) return {};
        p.rendering={bool(mask&1),bool(mask&2),bool(mask&4)};
        if(version=="DetroitVR-3" || v4) {
            int percent{};
            if(!(in>>tag>>percent) || tag!="eyeScale" || !valid_eye_scale(percent)) return {};
            p.rendering.eye_scale=uint8_t(percent);
        }
    }
    if(v10) {
        std::string tag;
        if(!(in>>tag) || tag!="hands") return {};
        auto& m=p.motion;
        for(auto* value:{&m.pointer,&m.swap_sticks,&m.deadzone,&m.turn,&m.invert,&m.drag,&m.pointing,&m.haptics,
                         &m.bindings[0],&m.bindings[1],&m.bindings[2],&m.bindings[3]}) {
            int field;
            if(!(in>>field) || field<0 || field>127) return {};
            *value=int8_t(field);
        }
        if(v12) {
            if(!(in>>tag) || tag!="face") return {};
            for(auto& b:m.face) {
                int value;
                if(!(in>>value) || value<0 || value>=StockMotionOptions::Choices) return {};
                b=int8_t(value);
            }
        } else {
            for(auto b:m.bindings) if(b>StockMotionOptions::Space) return {};
        }
        if(v13) {
            auto& x=p.experience;
            if(!(in>>tag) || tag!="experience") return {};
            for(auto* a:{&x.zoom,&x.distance,&x.height,&x.follow,&x.comfort,&x.detail,&x.reflections,&x.aim,&m.snap,&m.relative}) {
                int value;
                if(!(in>>value) || value<-127 || value>127) return {};
                *a=int8_t(value);
            }
            if(!x.valid()) return {};
        }
        if(!m.valid()) return {};
    }
    auto read=[&](StockPreset& s) {
        auto& l=s.layout;
        int f,b;
        if(!(in>>l.safe_fraction>>l.distance>>l.width>>l.vertical_offset>>f>>b) ||
            f<0 || f>2 || b<0 || b>2) return false;
        s.framing=StockFraming(f);
        s.boost=uint8_t(b);
        for(auto* value:{&s.hud.subtitle_lift,&s.hud.hud_scale,&s.hud.hint_lift,&s.hud.marker_relief,
                         &s.camera.world,&s.camera.travel,&s.camera.height,&s.camera.forward}) {
            int field;
            if(!(in>>field) || field<-127 || field>127) return false;
            *value=int8_t(field);
        }
        if(!v5 && s.hud.marker_relief<0) return false;
        if(v4) {
            for(auto* value:{&s.camera.horizon,&s.camera.damping,&s.camera.vignette,&s.hud.inset,&s.hud.subtitle_fit}) {
                int field;
                if(!(in>>field) || field<0 || field>3) return false;
                *value=int8_t(field);
            }
        }
        if(v5) {
            int zoom,shared;
            if(!(in>>zoom>>shared) || zoom<0 || zoom>StockHudTuning::zoom_limit || shared<0 || shared>1) return false;
            s.hud.marker_zoom=int8_t(zoom);
            s.hud.shared_markers=int8_t(shared);
        }
        if(v6) {
            for(auto* value:{&s.camera.yaw,&s.camera.lateral,&s.camera.dolly,&s.camera.hud_depth,&s.camera.bump,
                             &s.detail.sharp,&s.detail.stability,&s.detail.contrast,&s.detail.inspect_zoom}) {
                int field;
                if(!(in>>field) || field<-127 || field>127) return false;
                *value=int8_t(field);
            }
        }
        if(v7) {
            int plane;
            if(!(in>>plane) || plane<0 || plane>1) return false;
            s.hud.native_plane=int8_t(plane);
        }
        if(v8) {
            int zoom;
            if(!(in>>zoom) || zoom<0 || zoom>StockHudTuning::zoom_limit) return false;
            s.dialogue_zoom=int8_t(zoom);
        }
        if(v9) {
            int guard;
            if(!(in>>guard) || guard<0 || guard>3) return false;
            s.camera.guard=int8_t(guard);
        }
        if(v10) {
            int amount,trim;
            if(!(in>>amount>>trim) || amount<0 || amount>3 || trim<-6 || trim>6) return false;
            s.camera.cinema=int8_t(amount);
            s.camera.pitch=int8_t(trim);
        }
        return s.valid();
    };
    if(!read(p.current)) return {};
    for(auto& s:p.saved) if(!read(s)) return {};
    in>>std::ws;
    if(!in.eof() || !p.valid()) return {};
    // Earlier versions auto-saved the last F8 press, even on a black panel.
    // Only a new desktop preference explicitly requests a cropped startup.
    // Keep the user's named slots intact, including their reading views.
    if(!v11) p.current.framing=StockFraming::Full;
    return p;
}

inline std::string encode(const StockPreferences& p) {
    if(!p.valid()) return {};
    std::ostringstream out;
    out.imbue(std::locale::classic());
    const auto r=p.rendering;
    const int mask=int(r.original_dof)+2*int(r.unmirrored)+4*int(r.original_depth);
    const auto extended=[](const StockPreset& s) {
        return s.camera.horizon || s.camera.damping || s.camera.vignette || s.hud.inset || s.hud.subtitle_fit;
    };
    const auto markers=[](const StockPreset& s) {
        return s.hud.marker_zoom || s.hud.shared_markers || s.hud.marker_relief<0;
    };
    const auto extra=[](const StockPreset& s) {
        return s.camera.yaw || s.camera.lateral || s.camera.dolly || s.camera.hud_depth ||
               s.camera.bump || s.detail!=StockDetail{};
    };
    const auto plane=[](const StockPreset& s) {return s.hud.native_plane!=0;};
    const auto reader=[](const StockPreset& s){return s.dialogue_zoom!=StockPreset{}.dialogue_zoom;};
    const auto guarded=[](const StockPreset& s){return s.camera.guard!=0;};
    const auto cinema=[](const StockPreset& s){return s.camera.cinema || s.camera.pitch;};
    const bool v13=p.experience!=StockExperience{} || p.motion.snap || p.motion.relative ||
        p.shortcuts.tap==StickAction::Document || p.shortcuts.hold==StickAction::Document;
    const bool v12=v13 || p.motion.face!=StockMotionOptions{}.face ||
        std::any_of(p.motion.bindings.begin(),p.motion.bindings.end(),[](auto b){return b>StockMotionOptions::Space;});
    const bool v11=v12 || p.current.framing!=StockFraming::Full;
    const bool v10=v11 || p.motion!=StockMotionOptions{} || cinema(p.current) || std::any_of(p.saved.begin(),p.saved.end(),cinema);
    const bool v9=v10 || guarded(p.current) || std::any_of(p.saved.begin(),p.saved.end(),guarded);
    const bool v8=v9 || p.shortcuts.tap==StickAction::Reader || p.shortcuts.hold==StickAction::Reader ||
        reader(p.current) || std::any_of(p.saved.begin(),p.saved.end(),reader);
    const bool v7=v8 || plane(p.current) || std::any_of(p.saved.begin(),p.saved.end(),plane);
    const bool v6=v7 || extra(p.current) || std::any_of(p.saved.begin(),p.saved.end(),extra);
    const bool v5=v6 || markers(p.current) || std::any_of(p.saved.begin(),p.saved.end(),markers);
    const bool v4=v5 || extended(p.current) || std::any_of(p.saved.begin(),p.saved.end(),extended);
    const bool scaled=v4 || r.eye_scale!=100;
    out<<std::setprecision(std::numeric_limits<float>::max_digits10)
       <<(v13 ? "DetroitVR-13 " : v12 ? "DetroitVR-12 " : v11 ? "DetroitVR-11 " : v10 ? "DetroitVR-10 " : v9 ? "DetroitVR-9 " : v8 ? "DetroitVR-8 " : v7 ? "DetroitVR-7 " :
            v6 ? "DetroitVR-6 " : v5 ? "DetroitVR-5 " :
            v4 ? "DetroitVR-4 " : scaled ? "DetroitVR-3 " : mask ? "DetroitVR-2 " : "DetroitVR-1 ")
       <<int(p.shortcuts.tap)<<' '<<int(p.shortcuts.hold)<<' '<<int(p.shortcuts.tenths)
       <<' '<<int(p.selected)<<' '<<int(p.occupied)<<' '<<int(p.performance)<<'\n';
    if(mask || scaled) out<<"render "<<mask<<'\n';
    if(scaled) out<<"eyeScale "<<int(r.eye_scale)<<'\n';
    if(v10) {
        const auto& m=p.motion;
        out<<"hands";
        for(auto v:{m.pointer,m.swap_sticks,m.deadzone,m.turn,m.invert,m.drag,m.pointing,m.haptics})
            out<<' '<<int(v);
        for(auto v:m.bindings) out<<' '<<int(v);
        if(v12) {
            out<<"\nface";
            for(auto v:m.face) out<<' '<<int(v);
        }
        if(v13) {
            const auto& x=p.experience;
            out<<"\nexperience";
            for(auto v:{x.zoom,x.distance,x.height,x.follow,x.comfort,x.detail,x.reflections,x.aim,m.snap,m.relative})
                out<<' '<<int(v);
        }
        out<<'\n';
    }
    auto write=[&](const StockPreset& s) {
        const auto& l=s.layout;
        out<<l.safe_fraction<<' '<<l.distance<<' '<<l.width<<' '<<l.vertical_offset<<' '<<int(s.framing)
           <<' '<<int(s.boost)<<' '<<int(s.hud.subtitle_lift)<<' '<<int(s.hud.hud_scale)
           <<' '<<int(s.hud.hint_lift)<<' '<<int(s.hud.marker_relief)
           <<' '<<int(s.camera.world)<<' '<<int(s.camera.travel)<<' '<<int(s.camera.height)
           <<' '<<int(s.camera.forward);
        if(v4) out<<' '<<int(s.camera.horizon)<<' '<<int(s.camera.damping)<<' '<<int(s.camera.vignette)
                  <<' '<<int(s.hud.inset)<<' '<<int(s.hud.subtitle_fit);
        if(v5) out<<' '<<int(s.hud.marker_zoom)<<' '<<int(s.hud.shared_markers);
        if(v6) out<<' '<<int(s.camera.yaw)<<' '<<int(s.camera.lateral)<<' '<<int(s.camera.dolly)
                  <<' '<<int(s.camera.hud_depth)<<' '<<int(s.camera.bump)<<' '<<int(s.detail.sharp)
                  <<' '<<int(s.detail.stability)<<' '<<int(s.detail.contrast)<<' '<<int(s.detail.inspect_zoom);
        if(v7) out<<' '<<int(s.hud.native_plane);
        if(v8) out<<' '<<int(s.dialogue_zoom);
        if(v9) out<<' '<<int(s.camera.guard);
        if(v10) out<<' '<<int(s.camera.cinema)<<' '<<int(s.camera.pitch);
        out<<'\n';
    };
    write(p.current);
    for(const auto& s:p.saved) write(s);
    return out.str();
}

inline std::optional<StockPreferences> load(const std::filesystem::path& file) noexcept try {
    std::ifstream input(file,std::ios::binary);
    char data[4097];
    input.read(data,sizeof data);
    if(input.bad() || !input.eof()) return {};
    return decode({data,size_t(input.gcount())});
} catch(...) {return {};}

inline bool save(const std::filesystem::path& file,const StockPreferences& p) noexcept try {
    auto text=encode(p);
    if(file.empty() || text.empty()) return false;
    auto temp=file;
    temp+=".tmp";
    std::ofstream output(temp,std::ios::binary|std::ios::trunc);
    output<<text;
    output.close();
    if(!output) return false;
    std::filesystem::rename(temp,file);
    return true;
} catch(...) {return false;}

} // namespace detroitvr::preferences
