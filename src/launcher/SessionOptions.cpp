#include "Session.hpp"
#include <memory>
#include <set>

namespace detroitvr::session {
using namespace desktop;

static bool equal(View a,View b) {
    return a.size()==b.size() && CompareStringOrdinal(a.data(),int(a.size()),b.data(),int(b.size()),TRUE)==CSTR_EQUAL;
}
static bool adaptive(int resolve) {return resolve==4 || resolve==6 || resolve>=8;}

Request parse(std::span<const Wide> args) {
    Request req;
    auto& o=req.options;
    std::set<Wide,Less> seen;
    bool check=false,detect=false,identify=false,find=false,inventory=false,flat=false;
    for(size_t i=0;i<args.size();++i) {
        const auto& key=args[i];
        require(seen.insert(key).second,"Repeated switch: "+utf8(key));
        const auto value=[&]() -> const Wide& {
            require(++i<args.size() && !args[i].empty() && args[i].front()!=L'-',"Expected a value for "+utf8(key));
            return args[i];
        };
        const auto choice=[&](const auto& choices) {
            const auto& v=value();
            for(size_t n=0;n<std::size(choices);++n) if(equal(v,widen(choices[n]))) return int(n);
            throw Failure("Invalid value for "+utf8(key)+": "+utf8(v));
        };
        if(equal(key,L"-Mode")) o.runtime=choice(runtimes);
        else if(equal(key,L"-Stereo")) {
            req.ask=i+1<args.size() && equal(args[i+1],L"Ask");
            if(req.ask) ++i;
            else o.stereo=choice(modes);
        } else if(equal(key,L"-Store")) {
            constexpr const char* stores[]{"Steam","Epic"};
            req.install.epic=choice(stores)==1;
        } else if(equal(key,L"-MonoUI")) {
            constexpr const char* ui[]{"Quad","Projection"};
            o.mono_ui=choice(ui);
        } else if(equal(key,L"-Multiview")) {
            constexpr const char* trials[]{"Off","Audit","On"};
            const int trial=choice(trials);
            req.audit=trial==1;
            o.multiview=trial!=0;
        } else if(equal(key,L"-SimulatorSeconds")) {
            const auto s=utf8(value());
            auto [ptr,ec]=std::from_chars(s.data(),s.data()+s.size(),req.seconds);
            require(ec==std::errc() && ptr==s.data()+s.size() && (req.seconds==0 ||
                (req.seconds>=60 && req.seconds<=7200)),"SimulatorSeconds must be 0 or 60 through 7200.");
        } else if(equal(key,L"-GameDir")) {
            auto path=Path(value()).lexically_normal();
            if(!path.has_filename()) path=path.parent_path();
            req.install.dir=path;
            require(req.install.valid(),"Choose a local game directory.");
        } else if(equal(key,L"-SimulatorManifest")) req.simulator_manifest=value();
        else if(equal(key,L"-ExpectedProfile")) req.expected=value();
        else if(equal(key,L"-Transfer")) o.transfer=choice(transfers);
        else if(equal(key,L"-Resolve")) o.resolve=choice(resolves);
        else if(equal(key,L"-Textures")) o.texture=choice(textures);
        else if(equal(key,L"-BudgetHz")) o.rate=choice(rates);
        else if(equal(key,L"-PerformanceProfile")) o.budget=choice(budgets);
        else if(equal(key,L"-SceneScale")) o.scene=choice(sceneScales);
        else if(equal(key,L"-NativeOutput")) o.output=choice(nativeOutputs);
        else if(equal(key,L"-TemporarySdr")) o.temporary_sdr=true;
        else if(equal(key,L"-FullHud")) o.full_hud=true;
        else if(equal(key,L"-SimulatorG2")) req.g2=true;
        else if(equal(key,L"-SampleAtlas")) req.sample=true;
        else if(equal(key,L"-StartClient")) o.start_client=true;
        else if(equal(key,L"-MotionMenu")) o.motion_menu=true;
        else if(equal(key,L"-MotionPlay")) o.motion_play=true;
        else if(equal(key,L"-CheckOnly")) check=true;
        else if(equal(key,L"-ProbeOnly")) detect=true;
        else if(equal(key,L"-IdentifyOnly")) identify=true;
        else if(equal(key,L"-FindGames")) find=true;
        else if(equal(key,L"-InventoryOnly")) inventory=true;
        else if(equal(key,L"-FlatOnly")) flat=true;
        else throw Failure("Unknown switch: "+utf8(key)+". Use --help.");
    }
    require(check+detect+identify+find+flat<=1,"Choose only one operation.");
    require(!find || seen.size()==1,"Use -FindGames by itself.");
    require(!identify || (seen.size()==2 && !req.install.dir.empty()),"Use -IdentifyOnly with an explicit -GameDir.");
    require(!inventory || (check && req.install.epic),"InventoryOnly needs -Store Epic -CheckOnly.");
    const bool vr_args=seen.contains(L"-Mode") || seen.contains(L"-Stereo");
    require(!flat || (req.install.epic && seen.size()==2+int(o.start_client)+int(!req.install.dir.empty())),
            "FlatOnly needs -Store Epic and no VR options.");
    require(!detect || o.portable(),"ProbeOnly needs OpenXR or SteamVR.");
    require(req.expected.empty() || (o.portable() && valid_headset_id(req.expected)),"Invalid OpenXR headset profile.");
    require(o.valid(),"Edge, Reconstruct and FidelityFX require Native.");
    require(!o.mono_ui || o.stereo==3,"Per-eye UI requires Mono.");
    require(!o.full_hud || o.resolve>=8,"FullHud requires Reconstruct or FidelityFX.");
    require(!o.budget || adaptive(o.resolve),"Select an adaptive resolve for a performance profile.");
    require(!o.output || (o.stereo==1 && !o.scene),"Native output requires Native with game scene scale.");
    require(!o.multiview || (!req.ask && !detect && o.can_multiview() && !o.scene && (!req.audit || req.simulator())),
            "Multiview requires Native at game scale, up to Ultra+ (not 4K), Auto transfer and Balanced or FidelityFX. Audit is simulator-only.");
    require(req.simulator() || !(req.g2 || req.sample || req.seconds || !req.simulator_manifest.empty()),
            "Simulator switches require -Mode Simulator.");
    require(!req.sample || o.stereo==1,"SampleAtlas needs Native.");
    if(o.motion_play) o.motion_menu=true;
    req.task=find ? Task::Find : identify ? Task::Identify : flat ? Task::FlatEpic : detect ? Task::Detect :
        check ? ((inventory || (req.install.epic && !vr_args)) ? Task::EpicInventory : Task::Check) : Task::Launch;
    return req;
}

Wide Request::label() const {
    return (install.epic ? L"Epic-" : L"")+widen(runtimes[options.runtime]);
}

Environment child_environment(const Request& req,const Path& manifest) {
    // Never set variables in the launcher, the store client or the registry.
    std::unique_ptr<wchar_t,decltype(&FreeEnvironmentStringsW)> source(GetEnvironmentStringsW(),FreeEnvironmentStringsW);
    require(bool(source),"Could not read the process environment.");
    constexpr View removed[]{L"XR_RUNTIME_JSON",L"XR_ENABLE_API_LAYERS",L"XR_API_LAYER_PATH",L"VK_ADD_LAYER_PATH",
        L"VK_LOADER_LAYERS_ALLOW",L"VK_DRIVER_FILES",L"VK_ICD_FILENAMES",L"VK_LAYER_PATH",L"VK_INSTANCE_LAYERS",
        L"VK_LOADER_LAYERS_ENABLE",L"VK_LOADER_LAYERS_DISABLE",L"SteamAppId",L"SteamGameId"};
    Environment result;
    for(auto p=source.get();*p;) {
        const View line(p);
        p+=line.size()+1;
        const auto i=line.find(L'=',1); // Preserve Windows' per-drive =C: entries.
        if(i==line.npos) continue;
        const auto key=line.substr(0,i);
        if(equal(key.substr(0,10),L"DETROITVR_") || equal(key.substr(0,6),L"SIMXR_") ||
           std::any_of(std::begin(removed),std::end(removed),[&](View v){return equal(v,key);})) continue;
        result.emplace(key,line.substr(i+1));
    }
    if(req.options.runtime==1) result[L"XR_RUNTIME_JSON"]=manifest.native();
    return result;
}

Wide environment_block(const Environment& vars) {
    Wide block;
    for(const auto& [name,value]:vars) {
        block+=name; block+=L'='; block+=value; block+=L'\0';
    }
    // basic_string supplies the final NUL beyond size().
    block+=L'\0';
    return block;
}

void configure_game(Environment& v,const Request& req,const Path& root,const Path& run,
                    const Path& manifest,const Wide& profile,int game_scale) {
    const auto& o=req.options;
    require(req.task==Task::Launch && !req.ask && o.valid(),"Explicit renderer required for launch.");
    const auto render=widen(modes[o.stereo]);
    const bool native=o.stereo==1;
    if(o.multiview && !req.simulator()) {
        require(o.can_multiview() && !o.scene && !req.audit && game_scale==100,
                "Headset multiview requires Native, 100% game scale, up to Ultra+, Auto and Balanced or FidelityFX.");
        const Wide tier=o.output==0 ? L"1" : o.output==1 ? L"Q" : o.output==2 ? L"U" : widen(nativeOutputs[o.output]);
        v[o.portable() ? L"DETROITVR_OPENXR_MULTIVIEW" : L"DETROITVR_WMR_MULTIVIEW"]=
            o.resolve==9 ? L"F"+tier : tier;
    }
    if(req.install.epic) {
        v[req.simulator() ? L"DETROITVR_EPIC_SIMULATOR" :
          o.portable() ? L"DETROITVR_EPIC_OPENXR" : L"DETROITVR_EPIC_WMR"]=render;
    } else v[L"SteamAppId"]=v[L"SteamGameId"]=L"1222140";
    auto preferences=req.label();
    if(o.portable()) {
        require(valid_headset_id(profile) && (req.expected.empty() || profile==req.expected),
                "Headset or runtime changed. Detect the headset again.");
        preferences=(req.install.epic ? L"Epic-XR-" : L"XR-")+profile;
        v[L"DETROITVR_PROFILE_ID"]=profile;
        v[L"DETROITVR_OPENXR_MODE"]=render;
        if(o.runtime==1) v[L"DETROITVR_STEAMVR"]=L"1";
    } else if(req.simulator()) {
        v[L"XR_RUNTIME_JSON"]=manifest.native();
        v[L"SIMXR_DATA_DIR"]=(run/L"OpenXR-Simulator").native();
        v[L"SIMXR_AUTOMATION_ONLY"]=v[L"DETROITVR_SIMULATOR_STOP"]=v[L"DETROITVR_SIMULATE_WMR_PACING"]=L"1";
        if(native) v[L"DETROITVR_SIMULATOR_TARGETS"]=L"atlas";
        if(req.sample) v[L"DETROITVR_SAMPLE_ATLAS"]=L"1";
        if(o.stereo!=2) v[L"DETROITVR_SIMULATOR_REPEAT"]=native ? L"single" : o.stereo==0 ? L"locked" : L"mono";
        if(o.multiview) v[L"DETROITVR_MULTIVIEW"]=req.audit ? L"1" : L"2";
    } else {
        if(o.stereo!=2) v[native ? L"DETROITVR_WMR_NATIVE" : o.stereo==0 ? L"DETROITVR_WMR_SYNC" : L"DETROITVR_WMR_MONO"]=L"1";
    }
    v[L"DETROITVR_CONFIG"]=(root/L"detroitvr.toml").native();
    v[L"DETROITVR_LOG_PATH"]=(run/L"detroitvr.log").native();
    v[L"DETROITVR_PREFERENCES"]=(root/(L"Preferences-"+preferences+L".ini")).native();
    v[L"VK_LAYER_PATH"]=(root/L"layers").native();
    v[L"VK_INSTANCE_LAYERS"]=v[L"VK_LOADER_LAYERS_ENABLE"]=L"VK_LAYER_DETROIT_VR";
    v[L"VK_LOADER_LAYERS_DISABLE"]=L"~implicit~";
    if(o.motion_menu) v[L"DETROITVR_MOTION_MENU"]=o.motion_play ? L"2" : L"1";
    if(o.mono_ui) v[L"DETROITVR_MONO_UI"]=L"1";
    if(o.scene) v[L"DETROITVR_SCENE_PERCENT"]=widen(sceneScales[o.scene]);
    else if(native && game_scale>100) v[L"DETROITVR_SCENE_PERCENT"]=std::to_wstring(game_scale);
    if(o.output) v[L"DETROITVR_NATIVE_OUTPUT"]=widen(nativeOutputs[o.output]);
    if(!o.transfer) v[L"DETROITVR_GPU_COPY"]=L"1";
    if(o.texture) v[L"DETROITVR_TEXTURES"]=std::to_wstring(o.texture);
    if(adaptive(o.resolve)) {
        v[L"DETROITVR_ADAPTIVE_COLOR"]=L"1";
        if(o.rate) v[L"DETROITVR_BUDGET_HZ"]=widen(rates[o.rate]);
        if(o.budget) v[L"DETROITVR_PERF_PROFILE"]=widen(budgets[o.budget]);
    }
    const std::string_view resolve=resolves[o.resolve];
    if(resolve=="Reproject") v[L"DETROITVR_REPROJECT"]=L"1";
    if(resolve=="Reproject" || resolve=="Clarity") v[L"DETROITVR_CLARITY"]=L"1";
    if(native && resolve!="Off" && resolve!="Temporal") v[L"DETROITVR_EXPAND_TILES"]=L"1";
    if(resolve!="Off" && resolve!="Spatial" && resolve!="Edge") v[L"DETROITVR_STABLE_COLOR"]=L"1";
    if(o.resolve>=7) v[L"DETROITVR_RECONSTRUCTION"]=resolve=="Edge" ? L"1" : L"2";
    if(resolve=="FidelityFX") v[L"DETROITVR_FIDELITYFX"]=L"1";
    if(o.full_hud) v[L"DETROITVR_FULL_HUD"]=L"1";
}
} // namespace detroitvr::session
