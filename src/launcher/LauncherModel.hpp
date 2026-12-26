#pragma once
#include "runtime/StockPreferencesFile.hpp"
#include <charconv>
#include <string_view>
#include <vector>

namespace detroitvr::desktop {
namespace fs=std::filesystem;
inline constexpr const char* runtimes[]{"OpenXR","SteamVR","WMR","Simulator"};
inline constexpr const char* modes[]{"Synced","Native","AFR","Mono"};
inline constexpr const char* transfers[]{"Auto","Host"};
inline constexpr const char* resolves[]{"Balanced","Spatial","Temporal","Off","Adaptive","Clarity"};
inline constexpr const char* sceneScales[]{"Game","110","120","125","150"};
inline constexpr const char* nativeOutputs[]{"Desktop","1296","1440"};

enum class Task { Check, Detect, Launch };
struct Options {
    int runtime{}, stereo{}, transfer{}, resolve{}, scene{}, output{}, mono_ui{};
    bool operator==(const Options&) const = default;
    bool portable() const {return runtime<2;}
    bool large_native() const {return stereo==1 && output!=0;}
    bool valid() const {
        return runtime>=0 && runtime<4 && stereo>=0 && stereo<int(std::size(modes)) && transfer>=0 &&
            mono_ui>=0 && mono_ui<=1 &&
            transfer<2 && resolve>=0 && resolve<int(std::size(resolves)) &&
            scene>=0 && scene<int(std::size(sceneScales)) &&
            output>=0 && output<int(std::size(nativeOutputs));
    }
    static Options read(const fs::path& file) {
        std::ifstream in(file);
        std::string tag;
        Options state;
        if(!(in>>tag>>state.runtime>>state.stereo>>state.transfer>>state.resolve)) return {};
        if(tag!="DetroitVR-Desktop-4" && state.stereo>=3) return {};
        if(tag=="DetroitVR-Desktop-4") {
            if(!(in>>state.scene>>state.output>>state.mono_ui)) return {};
        } else if(tag=="DetroitVR-Desktop-3") {
            if(!(in>>state.scene>>state.output)) return {};
        } else if(tag=="DetroitVR-Desktop-2") {
            if(!(in>>state.scene)) return {};
        } else if(tag!="DetroitVR-Desktop-1") return {};
        if(!state.valid()) return {};
        in>>std::ws;
        return in.eof() ? state : Options{};
    }
    bool save(const fs::path& file) const {
        if(!valid()) return false;
        auto tmp=file;
        tmp+=L".new";
        std::ofstream out(tmp);
        out<<"DetroitVR-Desktop-4 "<<runtime<<' '<<stereo<<' '<<transfer<<' '<<resolve<<' '<<scene<<' '<<output<<' '<<mono_ui<<'\n';
        out.close();
        std::error_code ec;
        if(!out) return false;
        fs::rename(tmp,file,ec);
        return !ec;
    }
    std::wstring args(Task task,std::wstring_view profile={}) const {
        if(!valid() || (task==Task::Detect && !portable()) ||
           (task==Task::Launch && portable() && !valid_headset_id(profile))) return {};
        std::string s=std::string(" -Mode ")+runtimes[runtime]+" -Stereo "+modes[stereo]+
            " -Transfer "+transfers[transfer]+" -Resolve "+resolves[resolve];
        if(task!=Task::Detect) {
            if(stereo==3 && mono_ui) s+=" -MonoUI Projection";
            if(large_native()) s+=" -NativeOutput "+std::string(nativeOutputs[output]);
            else if(scene) s+=" -SceneScale "+std::string(sceneScales[scene]);
        }
        if(task==Task::Detect) s+=" -ProbeOnly";
        if(task==Task::Check) s+=" -CheckOnly";
        std::wstring out(s.begin(),s.end());
        if(task==Task::Launch && portable()) out+=L" -ExpectedProfile "+std::wstring(profile);
        return out;
    }
};

inline std::wstring profile_id(std::string_view output) {
    std::wstring found;
    while(!output.empty()) {
        auto n=output.find('\n');
        auto line=output.substr(0,n);
        if(line.ends_with('\r')) line.remove_suffix(1);
        if(line.starts_with("DVR_PROFILE=")) {
            if(!found.empty() || line.size()!=28) return {};
            found.assign(line.begin()+12,line.end());
            if(!valid_headset_id(found)) return {};
        }
        if(n==output.npos) break;
        output.remove_prefix(n+1);
    }
    return found;
}

// A user may launch the command-line version between editing and saving.
// Refuse to clobber externally edited settings, including newer versions.
struct Profile {
    fs::path file;
    StockPreferences value{}, baseline{};
    bool writable{}, existed{};
    bool dirty() const {return value!=baseline;}
    void load(const fs::path& root,const Options& o,std::wstring_view id={}) {
        *this={};
        if(!o.valid() || (o.portable() && !valid_headset_id(id))) return;
        file=root/(o.portable() ? headset_filename(id) :
            o.runtime==2 ? L"Preferences-WMR.ini" : L"Preferences-Simulator.ini");
        std::error_code ec;
        existed=fs::exists(file,ec);
        if(ec) return;
        if(existed) {
            const auto p=preferences::load(file);
            if(!p) return;
            value=*p;
        } else if(o.portable()) {
            if(auto seed=preferences::load(root/L"Preferences-OpenXR.ini")) value=*seed;
        }
        baseline=value;
        writable=true;
    }
    bool save() {
        std::error_code ec;
        if(!writable || file.empty() || existed!=fs::exists(file,ec) || ec ||
            (existed && preferences::load(file)!=baseline) || !preferences::save(file,value)) return false;
        baseline=value;
        existed=true;
        return true;
    }
};

enum class Preset { Seated, Standing, Cinema, Close, Default };
inline void apply(StockPreset& p,Preset which) {
    // Leave the user's subtitle, prompt and panel adjustments alone.
    p.camera={};
    p.framing=StockFraming::Full;
    switch(which) {
    case Preset::Seated: p.camera.travel=-2; p.camera.height=4; break;
    case Preset::Standing: break;
    case Preset::Cinema: p.camera.damping=2; p.camera.vignette=1; p.framing=StockFraming::Fitted; break;
    case Preset::Close: p.camera.forward=10; p.camera.height=2; break;
    case Preset::Default: p={}; break;
    }
}

struct Interval {
    int ms{},pairs{},gap_us{},queue_ms{},upload_us{},gpu{},host{},direct{};
    float rate() const {return ms>0 ? 1000.f*pairs/ms : 0;}
    static std::optional<Interval> parse(std::string_view line) {
        auto pos=line.find("Stock XR interval ms=");
        if(pos==line.npos) return {};
        line.remove_prefix(pos);
        const auto field=[&](std::string_view key) {
            auto at=line.find(key);
            if(at==line.npos) return 0;
            auto s=line.substr(at+key.size());
            int v{};
            auto result=std::from_chars(s.data(),s.data()+s.size(),v);
            return result.ec==std::errc{} && v>0 ? v : 0;
        };
        Interval i{field(" ms="),field(" newAfrPairs="),field(" longestGapUs="),field(" queueP95Ms="),
            field(" uploadGpuUs="),field(" gpuSources="),field(" hostSources="),field(" directResolves=")};
        if(!i.ms || !i.pairs || field(" panels=")) return {};
        return i;
    }
};
struct SceneRaster {
    int width{},height{};
    bool operator==(const SceneRaster&) const=default;
    // Report an observed size, never the requested percentage or the XR
    // texture extent. Older logs can have stereo but lack these fields.
    static std::optional<SceneRaster> parse(std::string_view line) {
        if(line.find("Native atlas base:")==line.npos || line.find(" split=1 ")==line.npos ||
           line.find(" conflict=0 ")==line.npos) return {};
        const auto token=[&](std::string_view key) -> std::string_view {
            const auto at=line.find(key);
            if(at==line.npos) return {};
            const auto tail=line.substr(at+key.size());
            return tail.substr(0,tail.find_first_of(" \r\n"));
        };
        const auto color=token(" colorEye=");
        if(color.empty() || color!=token(" depthEye=")) return {};
        return dimensions(color);
    }
    static std::optional<SceneRaster> dimensions(std::string_view color) {
        if(color.empty()) return {};
        SceneRaster value{};
        const auto end=color.data()+color.size();
        const auto w=std::from_chars(color.data(),end,value.width);
        if(w.ec!=std::errc{} || w.ptr==end || *w.ptr!='x') return {};
        const auto h=std::from_chars(w.ptr+1,end,value.height);
        if(h.ec!=std::errc{} || h.ptr!=end || value.width<1 || value.width>8192 ||
           value.height<1 || value.height>16384) return {};
        return value;
    }
};
struct Delivered {
    SceneRaster world,tile;
    static std::optional<Delivered> parse(std::string_view line) {
        const auto start=line.find("Native delivered: pair=");
        if(start==line.npos) return {};
        line.remove_prefix(start);
        const auto get=[&](std::string_view key) -> std::optional<SceneRaster> {
            const auto at=line.find(key);
            if(at==line.npos) return {};
            const auto tail=line.substr(at+key.size());
            return SceneRaster::dimensions(tail.substr(0,tail.find_first_of(" \r\n")));
        };
        const auto world=get(" depthEye="), tile=get(" tile=");
        if(!world || world!=get(" colorEye=") || !tile || !get(" xrLeft=") || !get(" xrRight=")) return {};
        return Delivered{*world,*tile};
    }
};
struct Report {
    fs::path log;
    std::vector<Interval> samples;
    std::optional<SceneRaster> raster;
    std::optional<Delivered> delivered;
    bool areaColor{};
    void refresh(const fs::path& dir) {
        *this={};
        std::error_code ec;
        fs::file_time_type latest=fs::file_time_type::min();
        for(fs::directory_iterator it(dir,ec),end;!ec && it!=end;it.increment(ec)) {
            auto candidate=it->path()/L"detroitvr.log";
            std::error_code error;
            const auto time=fs::last_write_time(candidate,error);
            if(!error && time>latest) {log=candidate; latest=time;}
        }
        std::ifstream in(log,std::ios::binary|std::ios::ate);
        if(!in) return;
        auto start=std::max<std::streamoff>(0,std::streamoff(in.tellg())-1024*1024);
        in.seekg(start);
        std::string line;
        if(start) std::getline(in,line);
        while(std::getline(in,line)) if(!in.eof()) {
            if(auto i=Interval::parse(line)) samples.push_back(*i);
            if(auto r=SceneRaster::parse(line)) raster=r;
            if(line.find("Native delivered: pair=")!=line.npos) delivered=Delivered::parse(line);
            constexpr std::string_view key=" areaColor=";
            if(const auto at=line.find(key);at!=line.npos && line.find("Stock AFR TAA submitted window=")!=line.npos) {
                unsigned count{};
                const auto end=line.data()+line.size();
                const auto n=std::from_chars(line.data()+at+key.size(),end,count);
                if(n.ec==std::errc{} && (n.ptr==end || *n.ptr==' ' || *n.ptr=='\r') && count) areaColor=true;
            }
        }
        if(samples.size()>90) samples.erase(samples.begin(),samples.end()-90);
    }
};
} // namespace detroitvr::desktop
