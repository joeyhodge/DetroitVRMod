#pragma once
#include "runtime/StockPreferencesFile.hpp"
#include <algorithm>
#include <charconv>
#include <string_view>
#include <vector>

namespace detroitvr::desktop {
namespace fs=std::filesystem;
inline constexpr const char* runtimes[]{"OpenXR","SteamVR","WMR","Simulator"};
inline constexpr const char* modes[]{"Synced","Native","AFR","Mono"};
inline constexpr const char* transfers[]{"Auto","Host"};
inline constexpr const char* resolves[]{"Balanced","Spatial","Temporal","Off","Adaptive","Clarity","Reproject","Edge","Reconstruct","FidelityFX"};
inline constexpr const char* sceneScales[]{"Game","110","120","125","150"};
inline constexpr const char* nativeOutputs[]{"Desktop","1296","1440","1620","1800","2160","1512","1728"};
inline constexpr const char* perEye[]{"Desktop","1152 x 1296","1280 x 1440","1440 x 1620","1600 x 1800","1920 x 2160",
    "1344 x 1512","1536 x 1728"};
inline constexpr const char* budgets[]{"Auto","Quality","Performance"};
static_assert(std::size(nativeOutputs)==std::size(perEye));
inline constexpr const char* textures[]{"Game","AF8","AF16","Fine","FinePlus"};
inline constexpr const char* rates[]{"Auto","45","60","72","80","90","120"};

enum class Task { Check, Detect, Launch, EpicInventory, Identify, FlatEpic, Find };

// DetroitVRSession reports these separately from a missing runtime or failed probe.
inline constexpr unsigned hdr_blocked_exit=42, restore_failed_exit=43;

// Never treat a successful folder lookup or file inventory as launch approval.
struct Preflight {
    bool files{}, headset{}, epic{};
    Task next(bool portable) const {
        if(!files) return Task::Check;
        return portable && !headset ? Task::Detect : Task::Launch;
    }
    void record(Task task,bool success) {
        if(task==Task::Check) files=success;
        if(task==Task::Detect) headset=success;
        if(task==Task::EpicInventory) epic=success;
        if(task==Task::Launch || task==Task::Identify || task==Task::FlatEpic) *this={};
    }
};

struct Installation {
    bool epic{};
    fs::path dir; // Empty means discover this edition, never the other one.
    bool valid() const {
        if(dir.empty()) return true;
        const auto& path=dir.native();
        return path.size()>3 && path.size()<4096 && dir.is_absolute() &&
            dir.root_name().native().size()==2 && path[1]==L':' && dir.has_filename() &&
            path.find_first_of(L"\"<>|*?",2)==path.npos && path.find(L':',2)==path.npos &&
            std::none_of(path.begin(),path.end(),[](auto c){return c<32;}) && dir.lexically_normal()==dir;
    }
    std::wstring folder_arg() const {
        return dir.empty() || !valid() ? L"" : L" -GameDir \""+dir.wstring()+L"\"";
    }
    static std::optional<Installation> read(const fs::path& file) {
        std::error_code ec;
        if(!fs::exists(file,ec) && !ec) return Installation{};
        if(fs::file_size(file,ec)>16384 || ec) return {};
        std::ifstream in(file);
        std::string store,path;
        if(!std::getline(in,store) || !std::getline(in,path) || in.peek()!=EOF ||
            (store!="Steam" && store!="Epic")) return {};
        try {
            Installation value{store=="Epic",fs::path(std::u8string(path.begin(),path.end()))};
            if(value.valid()) return value;
        } catch(const fs::filesystem_error&) {}
        return {};
    }
    bool save(const fs::path& file) const {
        if(!valid()) return false;
        const auto path=dir.u8string();
        auto tmp=file;
        tmp+=L".new";
        std::ofstream out(tmp);
        out<<(epic ? "Epic\n" : "Steam\n");
        out.write(reinterpret_cast<const char*>(path.data()),path.size())<<'\n';
        out.close();
        std::error_code ec;
        if(!out) return false;
        fs::rename(tmp,file,ec);
        return !ec;
    }
};

struct Options {
    int runtime{}, stereo{}, transfer{}, resolve{}, scene{}, output{}, mono_ui{}, texture{}, rate{};
    // A trial applies to one launch on one runtime, never to Desktop.ini.
    bool multiview{};
    bool start_client{};
    bool motion_menu{};
    bool motion_play{};
    bool temporary_sdr{};
    int budget{};
    bool full_hud{};
    void select_renderer(int index) {
        stereo=index;
        if(stereo!=1 && resolve>=7) resolve=0;
    }
    void preset(unsigned index) {
        if(index>2) return;
        const auto keep_client=start_client;
        *this=Options{runtime,1};
        start_client=keep_client;
        output=int(index);
    }
    bool can_multiview() const {
        if(!valid() || stereo!=1 || output==5 || (!large_native() && scene)) return false;
        // Keep the original simulator comparison modes. The new large
        // targets must use the same transfer and resolve as the headset.
        if(runtime==3 && (output<=2 || output>=6)) return true;
        return !transfer && (resolve==0 || resolve==9);
    }
    bool operator==(const Options&) const = default;
    bool portable() const {return runtime<2;}
    bool large_native() const {return stereo==1 && output!=0;}
    bool valid() const {
        return runtime>=0 && runtime<4 && stereo>=0 && stereo<int(std::size(modes)) && transfer>=0 &&
            mono_ui>=0 && mono_ui<=1 &&
            texture>=0 && texture<int(std::size(textures)) && rate>=0 && rate<int(std::size(rates)) &&
            transfer<2 && resolve>=0 && resolve<int(std::size(resolves)) && (resolve<7 || stereo==1) &&
            scene>=0 && scene<int(std::size(sceneScales)) &&
            output>=0 && output<int(std::size(nativeOutputs)) && budget>=0 && budget<int(std::size(budgets));
    }
    static Options read(const fs::path& file,bool* accepted=nullptr) {
        if(accepted) *accepted=false;
        std::ifstream in(file);
        std::string tag;
        Options state;
        if(!(in>>tag>>state.runtime>>state.stereo>>state.transfer>>state.resolve)) return {};
        const bool v7=tag=="DetroitVR-Desktop-7";
        const bool v6=v7 || tag=="DetroitVR-Desktop-6";
        const bool v5=v6 || tag=="DetroitVR-Desktop-5";
        if(!v5 && (state.resolve>5 || (tag!="DetroitVR-Desktop-4" && state.stereo>=3))) return {};
        if(v5) {
            if(!(in>>state.scene>>state.output>>state.mono_ui>>state.texture>>state.rate)) return {};
            if(v6 && !(in>>state.start_client)) return {};
            if(v7 && !(in>>state.budget>>state.full_hud)) return {};
        } else if(tag=="DetroitVR-Desktop-4") {
            if(!(in>>state.scene>>state.output>>state.mono_ui)) return {};
        } else if(tag=="DetroitVR-Desktop-3") {
            if(!(in>>state.scene>>state.output)) return {};
        } else if(tag=="DetroitVR-Desktop-2") {
            if(!(in>>state.scene)) return {};
        } else if(tag!="DetroitVR-Desktop-1") return {};
        if(!state.valid() || (!v5 && state.output>2) || (!v7 && state.output>5)) return {};
        in>>std::ws;
        if(!in.eof()) return {};
        if(accepted) *accepted=true;
        return state;
    }
    bool save(const fs::path& file) const {
        if(!valid()) return false;
        auto tmp=file;
        tmp+=L".new";
        std::ofstream out(tmp);
        out<<"DetroitVR-Desktop-7 "<<runtime<<' '<<stereo<<' '<<transfer<<' '<<resolve<<' '<<scene<<' '<<output<<' '<<mono_ui
           <<' '<<texture<<' '<<rate<<' '<<start_client<<' '<<budget<<' '<<full_hud<<'\n';
        out.close();
        std::error_code ec;
        if(!out) return false;
        fs::rename(tmp,file,ec);
        return !ec;
    }
    std::wstring args(Task task,std::wstring_view profile={},const Installation& install={}) const {
        if(task==Task::Find) return L" -FindGames";
        if(task==Task::EpicInventory) return L" -Store Epic -CheckOnly";
        if(!install.valid()) return {};
        if(task==Task::Identify) return install.dir.empty() ? L"" : L" -IdentifyOnly"+install.folder_arg();
        if(task==Task::FlatEpic) return install.epic ? L" -Store Epic -FlatOnly"+install.folder_arg()+
            (start_client ? L" -StartClient" : L"") : L"";
        if(!valid() || (task==Task::Detect && !portable()) ||
           (task==Task::Launch && portable() && !valid_headset_id(profile))) return {};
        std::string s=std::string(" -Mode ")+runtimes[runtime]+" -Stereo "+modes[stereo]+
            " -Transfer "+transfers[transfer]+" -Resolve "+resolves[resolve];
        if(task!=Task::Detect) {
            if(temporary_sdr) s+=" -TemporarySdr";
            if(stereo==3 && mono_ui) s+=" -MonoUI Projection";
            if(texture) s+=" -Textures "+std::string(textures[texture]);
            if(rate && (resolve==4 || resolve==6 || resolve>=8)) s+=" -BudgetHz "+std::string(rates[rate]);
            if(budget && (resolve==4 || resolve==6 || resolve>=8)) s+=" -PerformanceProfile "+std::string(budgets[budget]);
            if(full_hud && resolve>=8) s+=" -FullHud";
            if(large_native()) s+=" -NativeOutput "+std::string(nativeOutputs[output]);
            else if(scene) s+=" -SceneScale "+std::string(sceneScales[scene]);
            if(multiview && can_multiview()) s+=" -Multiview On";
        }
        if(task==Task::Detect) s+=" -ProbeOnly";
        if(task==Task::Check) s+=" -CheckOnly";
        std::wstring out(s.begin(),s.end());
        if(install.epic) out+=L" -Store Epic";
        if(task==Task::Launch && start_client) out+=L" -StartClient";
        if(task==Task::Launch && motion_menu) out+=motion_play ? L" -MotionPlay" : L" -MotionMenu";
        if(task!=Task::Detect) out+=install.folder_arg();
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
    void load(const fs::path& root,const Options& o,std::wstring_view id={},bool epic=false) {
        *this={};
        if(!o.valid() || (o.portable() && !valid_headset_id(id))) return;
        file=root/(o.portable() ? headset_filename(id,epic) : preferences::fixed_profile(epic,o.runtime==3));
        std::error_code ec;
        existed=fs::exists(file,ec);
        if(ec) return;
        if(existed) {
            const auto p=preferences::load(file);
            if(!p) return;
            value=*p;
        } else if(o.portable() && !epic) {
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
    // Camera presets must not silently opt a player into letterboxing.
    p.camera.reset_camera();
    switch(which) {
    case Preset::Seated: p.camera.travel=-2; p.camera.height=4; break;
    case Preset::Standing: break;
    case Preset::Cinema: p.camera.damping=2; p.camera.vignette=1; break;
    case Preset::Close: p.camera.forward=10; p.camera.height=2; break;
    case Preset::Default: p={}; break;
    }
}

// Session logs are read while the game may still be appending to them.
// Accept a full numeric token only, not a prefix of a damaged field.
template<class T=int>
inline std::optional<T> metric(std::string_view line,std::string_view key) {
    auto at=line.find(key);
    if(at==line.npos) return {};
    auto s=line.substr(at+key.size());
    s=s.substr(0,s.find_first_of(" \r\n"));
    T value{};
    const auto end=s.data()+s.size();
    const auto result=std::from_chars(s.data(),end,value);
    if(result.ec!=std::errc{} || result.ptr!=end) return {};
    return value;
}

struct Quality {
    int requested{}, selected{}, available_mib{};
    float sampler{}, bias{};
    bool fallback{};
    void observe(std::string_view line) {
        if(line.find("Native budget:")!=line.npos) {
            const auto request=metric(line," requested="), actual=metric(line," selected=");
            const auto free=metric(line," availableMiB=");
            if(request && actual && free && *request>=*actual && *request<=2160 && *actual>=1440 && *free>=0) {
                requested=*request;selected=*actual;available_mib=*free;
            }
        } else if(line.find("Texture filter:")!=line.npos) {
            if(line.find("using stock")!=line.npos) fallback=true;
            const auto level=metric<float>(line," applied="), offset=metric<float>(line," bias=");
            // A request in an old log does not establish a successful creation.
            if(level && offset && *level>=1 && *level<=16 && *level>=sampler && *offset>=-.5f && *offset<=0) {
                sampler=*level;bias=*offset;
            }
        }
    }
};

struct MultiviewReport {
    bool armed{},audit{},batch{},recorded{},cooling{};
    std::string unavailable;
    unsigned passed{},fallback{},peak{},pressure{},errors{},pool{};
    void observe(std::string_view line) {
        constexpr std::string_view reason="Native MV: using regular Native: ";
        if(auto at=line.find(reason);at!=line.npos) {
            *this={};
            line.remove_prefix(at+reason.size());
            unavailable=line.substr(0,std::min<size_t>(line.find_first_of("\r\n"),160));
            return;
        }
        if(line.find("Native MV: VRAM pause;")!=line.npos) {*this={};cooling=true;return;}
        if(line.find("Native MV: paired geometry armed")!=line.npos ||
           line.find("Native MV: paired geometry resumed")!=line.npos) {*this={};armed=true;}
        if(line.find("Native MV: audit only;")!=line.npos) {*this={};audit=true;}
        // In-flight batches may retire after the device switched to packed Native.
        if(!unavailable.empty() || cooling || line.find("Native MV batch:")==line.npos) return;
        if(metric<unsigned>(line," cooling=").value_or(0)) {*this={};cooling=true;return;}
        // Don't report pre-pause GPU evidence as proof of a successful recovery.
        const auto ok=metric<unsigned>(line," gpuOk="),alt=metric<unsigned>(line," gpuFallback=");
        const auto bytes=metric<unsigned>(line," peakMiB="),cap=metric<unsigned>(line," cap=");
        const auto failed=metric<unsigned>(line," cacheErrors="),limit=metric<unsigned>(line," poolCap=");
        if(!ok || !alt || !bytes || !cap || !failed || !limit) return;
        batch=true;passed=metric<unsigned>(line," epochOk=").value_or(*ok);
        fallback=*alt;peak=*bytes;pressure=*cap;errors=*failed;pool=*limit;
        recorded=metric<unsigned>(line," epochAccepted=").value_or(metric<unsigned>(line," accepted=").value_or(0))>0;
    }
};

struct Interval {
    int ms{},pairs{},gap_us{},queue_ms{},upload_us{},gpu{},host{},direct{};
    int handoff_us{},temporal{},motion{},contrast{};
    int triples{},reboundL{},reboundR{},reboundBoth{},flickerL{},flickerR{},flickerBoth{},split{};
    int checks{},exposure{},unresolved{};
    int expired{},dark{},late{},miss{},skip{},cut{},spectator{},cost_us{},vram_mib{};
    int returned_ms{},targets{},advanced{},advance_us{},base_ms{},lag_ms{},ahead{};
    int stale{},retry{},fallback{},paced{},woke{},paced_us{},fences{},fence_us{};
    int edge{},depth{},velocity{},guided{},jitter{};
    int hud{},composite{},mirror{},restarts{};
    int fx{},fx_fallback{},patches{},reader{};
    float rate() const {return ms>0 ? 1000.f*pairs/ms : 0;}
    static std::optional<Interval> parse(std::string_view line) {
        auto pos=line.find("Stock XR interval ms=");
        if(pos==line.npos) return {};
        line.remove_prefix(pos);
        if(metric(line," panels=")!=0) return {};
        const auto field=[&](std::string_view key) {return std::max(0,metric(line,key).value_or(0));};
        Interval i{field(" ms="),field(" newAfrPairs="),field(" longestGapUs="),field(" queueP95Ms="),
            field(" uploadGpuUs="),field(" gpuSources="),field(" hostSources="),field(" directResolves="),
            field(" deliveryMaxEndUs="),field(" temporalPairs="),field(" motionPairs="),field(" contrastPairs="),
            field(" tileTriples="),field(" reboundL="),field(" reboundR="),field(" reboundBoth="),
            field(" flickerL="),field(" flickerR="),field(" flickerBoth="),field(" exposureSplit="),
            field(" matchedChecks="),field(" matchedExposure="),field(" unmatchedSplits=")};
        i.expired=field(" expired="); i.dark=field(" darkSample="); i.late=field(" latePairs=");
        i.miss=field(" gapMiss="); i.skip=field(" renderSkips="); i.cut=field(" cutRestart=");
        i.spectator=field(" spectatorMiss="); i.cost_us=field(" maxTickUs=");
        i.vram_mib=field(" localUseMiB=");
        i.edge=field(" edge2D="); i.depth=field(" depthPairs=");
        i.velocity=field(" velocityPairs="); i.guided=field(" guidedPairs="); i.jitter=field(" jitterPairs=");
        i.hud=field(" hudExcluded="); i.composite=field(" hudComposite=");
        i.fx=field(" fxPairs="); i.fx_fallback=field(" fxFallback=");
        i.patches=field(" hudPatches="); i.reader=field(" dialogueHQ=");
        i.mirror=field(" mirrorExcluded="); i.restarts=field(" coldRestarts=");
        i.returned_ms=field(" returnP95Ms=");
        i.targets=field(" poseTargets=");i.advanced=field(" poseAdvance=");
        i.advance_us=field(" poseLeadUs=");i.base_ms=field(" poseBaseP50Ms=");
        i.lag_ms=field(" poseLagP50Ms=");i.ahead=field(" poseEarly=");
        i.stale=field(" poseStale=");i.retry=field(" poseRetry=");i.fallback=field(" poseFallback=");
        i.paced=field(" tailPaced=");i.woke=field(" tailWoke=");i.paced_us=field(" tailWaitUs=");
        i.fences=field(" singleFenceN=");i.fence_us=field(" singleFenceUs=");
        if(!metric(line," unmatchedSplits=")) i.unresolved=i.split;
        if(!i.ms || !i.pairs) return {};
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
    SceneRaster world,tile,left,right;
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
        const auto left=get(" xrLeft="),right=get(" xrRight=");
        if(!world || world!=get(" colorEye=") || !tile || !left || !right) return {};
        return Delivered{*world,*tile,*left,*right};
    }
};
struct GameOutput {
    int format{-1},color_space{-1};
    // VkFormat packed UNORM, not evidence of a particular transfer function.
    bool packed_10bit() const {return format==58 || format==64;}
    void observe(std::string_view line) {
        if(line.find("Observed Vulkan swapchain ")==line.npos) return;
        if(auto value=metric(line," format=");value && *value>0) {
            format=*value;
            color_space=metric(line," colorSpace=").value_or(-1);
        }
    }
};
struct Report {
    fs::path log;
    std::vector<Interval> samples;
    std::optional<SceneRaster> raster;
    std::optional<Delivered> delivered;
    Quality quality;
    MultiviewReport multiview;
    GameOutput output;
    bool areaColor{};
    int panelPeak{-1},panelCount{};
    void observe_session(std::string_view line) {
        output.observe(line);
        quality.observe(line);
        multiview.observe(line);
        if(line.find("Accepted panel source:")==line.npos) return;
        if(auto peak=metric(line," peak=");peak && *peak>=0 && *peak<=255) {
            ++panelCount; panelPeak=std::max(panelPeak,*peak);
        }
    }
    std::string timeline() const {
        // Export only aggregate numbers. No absolute paths or device IDs.
        std::ostringstream csv;
        csv<<"interval_ms,fresh_pairs,max_gap_us,expired,dark_samples,late,gap_misses,render_skips,cut_restarts,spectator_misses,max_tick_us,queue_p95_ms,upload_us,max_xr_handoff_us,local_use_mib"
              ",return_p95_ms,pose_targets,adjusted_targets,lead_sum_us,base_lag_p50_ms,lag_p50_ms,early_targets"
              ",stale_locates,retries,fallbacks,tail_paced,tail_woke,tail_wait_sum_us,single_fences,single_fence_sum_us\n";
        for(const auto& s:samples)
            csv<<s.ms<<','<<s.pairs<<','<<s.gap_us<<','<<s.expired<<','<<s.dark<<','<<s.late<<','<<s.miss<<','
               <<s.skip<<','<<s.cut<<','<<s.spectator<<','<<s.cost_us<<','<<s.queue_ms<<','<<s.upload_us<<','
               <<s.handoff_us<<','<<s.vram_mib<<','<<s.returned_ms<<','<<s.targets<<','<<s.advanced<<','
               <<s.advance_us<<','<<s.base_ms<<','<<s.lag_ms<<','<<s.ahead<<','<<s.stale<<','<<s.retry<<','
               <<s.fallback<<','<<s.paced<<','<<s.woke<<','<<s.paced_us<<','<<s.fences<<','<<s.fence_us<<'\n';
        return csv.str();
    }
    void refresh(const fs::path& dir,bool epic=false) {
        *this={};
        std::error_code ec;
        fs::file_time_type latest=fs::file_time_type::min();
        for(fs::directory_iterator it(dir,ec),end;!ec && it!=end;it.increment(ec)) {
            if(it->path().filename().wstring().starts_with(L"Epic-")!=epic) continue;
            auto candidate=it->path()/L"detroitvr.log";
            std::error_code error;
            const auto time=fs::last_write_time(candidate,error);
            if(!error && time>latest) {log=candidate; latest=time;}
        }
        std::ifstream in(log,std::ios::binary|std::ios::ate);
        if(!in) return;
        auto start=std::max<std::streamoff>(0,std::streamoff(in.tellg())-1024*1024);
        std::string line;
        // Capability checks and sampler creation usually precede the first
        // chapter. Retain that bounded prefix even on a long playthrough.
        if(start) {
            in.seekg(0);
            const auto end=std::min<std::streamoff>(start,256*1024);
            while(in && in.tellg()<end && std::getline(in,line) && !in.eof()) {
                observe_session(line);
            }
            in.clear();
        }
        in.seekg(start);
        if(start) std::getline(in,line);
        while(std::getline(in,line)) if(!in.eof()) {
            observe_session(line);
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
