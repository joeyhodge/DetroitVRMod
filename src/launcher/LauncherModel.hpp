#pragma once
#include "runtime/StockPreferencesFile.hpp"
#include <charconv>
#include <string_view>
#include <vector>

namespace detroitvr::desktop {
namespace fs=std::filesystem;
inline constexpr const char* runtimes[]{"OpenXR","SteamVR","WMR","Simulator"};
inline constexpr const char* modes[]{"Synced","Native","AFR"};
inline constexpr const char* transfers[]{"Auto","Host"};
inline constexpr const char* resolves[]{"Balanced","Spatial","Temporal","Off","Adaptive","Clarity"};

enum class Task { Check, Detect, Launch };
struct Options {
    int runtime{}, stereo{}, transfer{}, resolve{};
    bool operator==(const Options&) const = default;
    bool portable() const {return runtime<2;}
    bool valid() const {
        return runtime>=0 && runtime<4 && stereo>=0 && stereo<3 && transfer>=0 &&
            transfer<2 && resolve>=0 && resolve<int(std::size(resolves));
    }
    static Options read(const fs::path& file) {
        std::ifstream in(file);
        std::string tag;
        Options state;
        if(!(in>>tag>>state.runtime>>state.stereo>>state.transfer>>state.resolve) ||
           tag!="DetroitVR-Desktop-1" || !state.valid()) return {};
        in>>std::ws;
        return in.eof() ? state : Options{};
    }
    bool save(const fs::path& file) const {
        if(!valid()) return false;
        auto tmp=file;
        tmp+=L".new";
        std::ofstream out(tmp);
        out<<"DetroitVR-Desktop-1 "<<runtime<<' '<<stereo<<' '<<transfer<<' '<<resolve<<'\n';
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
struct Report {
    fs::path log;
    std::vector<Interval> samples;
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
        }
        if(samples.size()>90) samples.erase(samples.begin(),samples.end()-90);
    }
};
} // namespace detroitvr::desktop
