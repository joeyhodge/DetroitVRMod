#include "launcher/Session.hpp"
#include "runtime/StockDisplayLaunch.hpp"
#include "runtime/StockMultiviewLaunch.hpp"
#include <shellapi.h>
#include <iostream>
#include <sstream>

using namespace std::string_literals;
using namespace detroitvr;
using namespace detroitvr::session;
using namespace detroitvr::desktop;

#define CHECK(test) do {if(!(test)) throw std::runtime_error("Check failed at line "+std::to_string(__LINE__)+": " #test);}while(0)
namespace {
struct Scratch {
    Path root;
    Scratch() {
        root=fs::temp_directory_path()/(L"DetroitVR tests & "+std::to_wstring(GetCurrentProcessId())+
            L" \u00f6 "+std::to_wstring(GetTickCount64()));
        CHECK(fs::create_directory(root));
    }
    ~Scratch() {
        std::error_code ec;
        fs::remove_all(root,ec);
    }
    Path dir(const Path& name) const {
        auto path=root/name;
        fs::create_directories(path);
        return path;
    }
};
template<class F> void fails(F action,unsigned status=1) {
    try {action();}
    catch(const Failure& e) {CHECK(e.code==status);return;}
    throw std::runtime_error("Unsafe request succeeded");
}
Request cli(Wide args) {
    int count{};
    auto argv=CommandLineToArgvW((L"Session.exe "+args).c_str(),&count);
    CHECK(argv && count>0);
    std::vector<Wide> list(argv+1,argv+count);
    LocalFree(argv);
    return parse(list);
}
void save(const Path& file,const std::string& data) {
    std::ofstream out(file,std::ios::binary);
    out<<data;
    out.close();
    CHECK(out);
}
void routes(const Scratch& s) {
    for(auto arg:{L"-Invalid",L"-Mode",L"-Mode SteamVR -mode OpenXR",L"-Store Epic -InventoryOnly",
        L"-Store Epic -FlatOnly -CheckOnly",L"-Store Epic -FlatOnly -Mode Simulator",L"-FlatOnly",
        L"-IdentifyOnly",L"-ProbeOnly -CheckOnly",L"-Mode WMR -ProbeOnly",L"-ProbeOnly -FindGames",
        L"-Mode Simulator -ExpectedProfile 1234567890ABCDEF",L"-ExpectedProfile 01",
        L"-ExpectedProfile 1234567890ABCDEFx",L"-FindGames -StartClient",L"-Stereo Mono -NativeOutput 1440",
        L"-Stereo Synced -Resolve Reconstruct",L"-Stereo AFR -Resolve Edge",L"-FullHud",
        L"-Mode Simulator -Stereo Mono -SampleAtlas",L"-Stereo Native -MonoUI Projection",
        L"-SceneScale 120 -NativeOutput 1440 -Stereo Native",L"-Mode Simulator -SimulatorSeconds 59",
        L"-SimulatorG2",L"-SimulatorSeconds 500",L"-Mode Simulator -SimulatorSeconds 7201",
        L"-Mode WMR -Stereo Native -Multiview Audit",L"-Mode OpenXR -Stereo Native -Multiview Audit",
        L"-Mode SteamVR -Stereo Native -Multiview On -Transfer Host",L"-Mode OpenXR -Stereo Mono -Multiview On",
        L"-Mode SteamVR -Stereo Native -Multiview On -Resolve Reconstruct",
        L"-Mode OpenXR -Stereo Native -Multiview On -NativeOutput 2160",
        L"-Mode Simulator -Stereo Native -Multiview On -NativeOutput 1620 -Transfer Host",
        L"-Mode Simulator -Stereo Native -Multiview On -NativeOutput 1800 -Resolve Reconstruct",
        L"-Mode OpenXR -Stereo Native -Multiview On -SceneScale 110",
        L"-Mode OpenXR -Stereo Native -Multiview On -ProbeOnly",
        L"-Mode WMR -Stereo Native -Multiview On -Transfer Host",L"-Mode WMR -Stereo Native -Multiview On -Resolve Edge",
        L"-Mode WMR -Stereo Native -Multiview On -NativeOutput 2160",L"-Mode Simulator -Stereo Native -Multiview On -NativeOutput 2160",
        L"-PerformanceProfile Quality",L"-IdentifyOnly -GameDir relative",L"-GameDir \\\\server\\share"})
        fails([&]{cli(arg);});
    CHECK(cli(L"-Store Epic -CheckOnly").task==Task::EpicInventory);
    CHECK(cli(L"-Store Epic -CheckOnly -InventoryOnly -Mode WMR -Stereo Ask").task==Task::EpicInventory);
    CHECK(cli(L"-Store Epic -Stereo Ask -CheckOnly").task==Task::Check);
    CHECK(cli(L"-Mode simulator -Stereo Native -SampleAtlas -Multiview Audit -SimulatorSeconds 60").audit);
    CHECK(cli(L"-Store Epic -FlatOnly -StartClient").task==Task::FlatEpic);
    CHECK(cli(L"-FindGames").task==Task::Find);
    CHECK(cli(L"").ask);
    const Wide id=L"0123456789ABCDEF";
    SetEnvironmentVariableW(L"xr_runtime_json",L"inherited");
    SetEnvironmentVariableW(L"dEtRoItVr_WmR_NaTiVe",L"stale");
    SetEnvironmentVariableW(L"DetroitVR_OpenXR_Multiview",L"stale");
    SetEnvironmentVariableW(L"simxr_data_dir",L"stale");
    SetEnvironmentVariableW(L"VK_LOADER_LAYERS_ALLOW",L"stale");
    SetEnvironmentVariableW(L"SteamGameId",L"stale");
    for(int rt=0;rt<4;++rt) for(int mode=0;mode<4;++mode) for(bool epic:{false,true}) {
        Options o{rt,mode};
        const Installation game{epic,s.root};
        CHECK(cli(o.args(Task::Identify,{},game)).task==Task::Identify);
        if(epic) CHECK(cli(o.args(Task::FlatEpic,{},game)).task==Task::FlatEpic);
        if(o.portable()) CHECK(cli(o.args(Task::Detect,id,game)).task==Task::Detect);
        for(int resolve=0;resolve<int(std::size(resolves));++resolve) {
            o.resolve=resolve;
            if(!o.valid()) continue;
            const bool recon=resolve>=8,adaptive=resolve==4 || resolve==6 || recon;
            o.full_hud=recon;
            o.mono_ui=mode==3;
            o.texture=2;
            o.temporary_sdr=o.start_client=o.motion_play=o.motion_menu=true;
            o.rate=adaptive ? 5 : 0;
            o.budget=adaptive ? 1 : 0;
            o.output=mode==1 ? 2 : 0;
            o.multiview=o.can_multiview();
            auto req=cli(o.args(Task::Launch,id,game));
            CHECK(req.task==Task::Launch && !req.ask && req.options==o && req.install.dir==game.dir && req.install.epic==epic);
            CHECK(cli(o.args(Task::Check,id,game)).task==Task::Check);
            auto manifest=s.root/(rt==1 ? L"steamxr_win64.json" : L"openxr_simulator.json");
            auto vars=child_environment(req,manifest);
            CHECK(!vars.contains(L"DETROITVR_WMR_NATIVE") && !vars.contains(L"SteamGameID") &&
                  !vars.contains(L"SIMXR_DATA_DIR") && !vars.contains(L"VK_LOADER_LAYERS_ALLOW"));
            CHECK(vars.contains(L"XR_RUNTIME_JSON")==bool(rt==1));
            configure_game(vars,req,s.root,s.root/L"run",manifest,id,100);
            const auto get=[&](const wchar_t* k)->View {
                const auto it=vars.find(k);
                return it==vars.end() ? View{} : View(it->second);
            };
            const auto selected=display_launch(get(L"DETROITVR_SIMULATOR_REPEAT"),get(L"DETROITVR_WMR_SYNC"),
                get(L"DETROITVR_SIMULATOR_TARGETS"),get(L"XR_RUNTIME_JSON"),get(L"SIMXR_AUTOMATION_ONLY"),
                get(L"DETROITVR_WMR_NATIVE"),get(L"DETROITVR_OPENXR_MODE"),get(L"DETROITVR_STEAMVR"),get(L"DETROITVR_WMR_MONO"));
            CHECK(selected!=StockDisplayLaunch::Invalid);
            CHECK((selected==StockDisplayLaunch::Off)==(mode==2));
            CHECK(mono_display(selected)==(mode==3));
            CHECK(single_display(selected)==(mode==1));
            const EpicLaunch edition{get(L"DETROITVR_EPIC_SIMULATOR"),get(L"DETROITVR_EPIC_WMR"),get(L"DETROITVR_EPIC_OPENXR")};
            CHECK(edition.selected()==epic && (get(L"SteamAppId")==L"1222140")==!epic);
            if(epic) CHECK(edition.matches(selected,get(L"XR_RUNTIME_JSON"),get(L"SIMXR_AUTOMATION_ONLY"),
                                           get(L"DETROITVR_OPENXR_MODE"),get(L"DETROITVR_PROFILE_ID")));
            CHECK(get(L"DETROITVR_TEXTURES")==L"2" && get(L"DETROITVR_MOTION_MENU")==L"2");
            CHECK((get(L"DETROITVR_FULL_HUD")==L"1")==recon);
            CHECK((get(L"DETROITVR_FIDELITYFX")==L"1")==bool(resolve==9));
            CHECK((get(L"DETROITVR_EXPAND_TILES")==L"1")==bool(mode==1 && resolve!=2 && resolve!=3));
            CHECK((get(L"DETROITVR_STABLE_COLOR")==L"1")==bool(resolve!=1 && resolve!=3 && resolve!=7));
            CHECK((get(L"DETROITVR_BUDGET_HZ")==L"90")==adaptive);
            CHECK((get(L"DETROITVR_PERF_PROFILE")==L"Quality")==adaptive);
            const View tier=resolve==9 ? L"FU" : L"U";
            CHECK((get(L"DETROITVR_WMR_MULTIVIEW")==tier)==bool(rt==2 && o.multiview));
            CHECK((get(L"DETROITVR_OPENXR_MULTIVIEW")==tier)==bool(rt<2 && o.multiview));
            CHECK((get(L"DETROITVR_MULTIVIEW")==L"2")==bool(rt==3 && o.multiview));
            CHECK(mv::trial(selected,get)==(!o.multiview ? mv::Trial::Off :
                rt==3 ? mv::Trial::Simulator : mv::Trial::Ultra));
            CHECK((get(L"DETROITVR_MONO_UI")==L"1")==bool(mode==3));
            CHECK((get(L"DETROITVR_NATIVE_OUTPUT")==L"1440")==bool(mode==1));
            CHECK(get(L"DETROITVR_PREFERENCES")== (s.root/((epic ? Wide(L"Preferences-Epic-") : L"Preferences-")+
                (o.portable() ? L"XR-"+id : widen(runtimes[rt]))+L".ini")).native());
            if(o.portable()) fails([&]{configure_game(vars,req,s.root,s.root,manifest,L"1111111111111111",100);});
        }
    }
    CHECK(variable(L"XR_RUNTIME_JSON")==L"inherited");
    CHECK(variable(L"DetroitVR_OpenXR_Multiview")==L"stale");
    for(int rt:{0,1,2,3}) for(int tier:{0,1,2,3,4,6,7}) for(int resolve:{0,9}) {
        Options o{rt,1};
        o.output=tier;
        o.resolve=resolve;
        o.multiview=true;
        auto req=cli(o.args(Task::Launch,id));
        CHECK(req.options.multiview);
        auto manifest=s.root/(rt==3 ? L"openxr_simulator.json" : L"steamxr_win64.json");
        auto vars=child_environment(req,manifest);
        if(rt!=3) fails([&]{configure_game(vars,req,s.root,s.root,manifest,id,120);});
        configure_game(vars,req,s.root,s.root,manifest,id,100);
        auto selected=[&](View key={},View value={}) {
            return mv::trial(rt==3 ? StockDisplayLaunch::NativeFrame : StockDisplayLaunch::NativeHeadset,[&](const wchar_t* k)->View {
                if(k==key) return value;
                auto it=vars.find(k);
                return it==vars.end() ? View{} : View(it->second);
            });
        };
        using T=mv::Trial;
        constexpr T expected[]{T::Desktop,T::Quality,T::Ultra,T::Detail,T::UltraPlus,T::Off,T::Wide,T::WidePlus};
        CHECK(selected()==(rt==3 && tier<3 ? T::Simulator : expected[tier]));
        CHECK(selected(L"DETROITVR_NATIVE_OUTPUT",L"2160")==T::Off);
        if(rt==3) {
            if(tier==3 || tier==4) CHECK(selected(L"DETROITVR_GPU_COPY")==T::Off);
            continue;
        }
        for(auto key:{L"SIMXR_DATA_DIR",L"DETROITVR_MULTIVIEW",L"DETROITVR_SCENE_PERCENT",
                      rt==2 ? L"DETROITVR_OPENXR_MULTIVIEW" : L"DETROITVR_WMR_MULTIVIEW"})
            CHECK(selected(key,L"1")==mv::Trial::Off);
        CHECK(selected(L"DETROITVR_RECONSTRUCTION",L"1")==T::Off);
        CHECK(selected(L"DETROITVR_FIDELITYFX",resolve ? L"" : L"1")==T::Off);
        CHECK(selected(L"DETROITVR_ADAPTIVE_COLOR",resolve ? L"" : L"1")==T::Off);
        const auto flag=rt==2 ? L"DETROITVR_WMR_MULTIVIEW" : L"DETROITVR_OPENXR_MULTIVIEW";
        const auto& tag=vars.at(flag);
        CHECK(selected(flag,resolve ? tag.substr(1) : L"F"+tag)==T::Off);
        CHECK(selected(L"DETROITVR_NATIVE_OUTPUT",tier==2 ? L"1296" : L"1440")==T::Off);
        CHECK(selected(L"DETROITVR_NATIVE_OUTPUT",L"1440x")==mv::Trial::Off);
        CHECK(selected(L"DETROITVR_GPU_COPY")==mv::Trial::Off);
        if(rt==2) continue;
        CHECK(selected(L"DETROITVR_OPENXR_MODE",L"Mono")==mv::Trial::Off);
        CHECK(selected(L"DETROITVR_OPENXR_MULTIVIEW")==mv::Trial::Off);
        CHECK(selected(L"DETROITVR_PROFILE_ID",L"abcd")==mv::Trial::Off);
        CHECK(selected(L"XR_RUNTIME_JSON",L"C:\\unrelated.json")==mv::Trial::Off);
        CHECK(selected(L"DETROITVR_STEAMVR",rt==1 ? L"" : L"1")==mv::Trial::Off);
    }
    auto req=cli(L"-Mode Simulator -Stereo Native -Multiview Audit -SampleAtlas -MotionMenu -Transfer Host -Textures FinePlus");
    Environment sample;
    configure_game(sample,req,s.root,s.root,L"openxr_simulator.json",{},120);
    CHECK(sample.at(L"DETROITVR_MULTIVIEW")==L"1" && sample.at(L"DETROITVR_SAMPLE_ATLAS")==L"1");
    CHECK(sample.at(L"DETROITVR_MOTION_MENU")==L"1" && !sample.contains(L"DETROITVR_GPU_COPY"));
    CHECK(sample.at(L"DETROITVR_TEXTURES")==L"4" && sample.at(L"DETROITVR_SCENE_PERCENT")==L"120");
}

void stores(const Scratch& s) {
    const auto lib=s.dir(L"Secondary library"),steam=s.dir(L"Steam/steamapps");
    const auto dir=s.dir(L"Secondary library/steamapps/common/Detroit");
    save(steam/L"libraryfolders.vdf","\"path\" \""+utf8(lib.generic_wstring())+"\"\n");
    const auto acf=lib/L"steamapps/appmanifest_1222140.acf";
    save(acf,"   \"installdir\"    \"Detroit\"\n");
    const auto fake=dir/game_name;
    save(fake,"abc");
    CHECK(digest(fake)=="ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    CHECK(find_steam({steam.parent_path()})==fake);
    fails([&]{identify(fake);});
    fails([&]{check_game(fake,false,false);});
    save(acf,"\"installdir\" \"..\\Detroit\"\n");
    fails([&]{find_steam({steam.parent_path()});});
    fs::create_directory(dir/L".egstore");
    fails([&]{game_path({false,dir});});
    const auto index=s.root/L"Installed.dat",journal=s.root/L"Installations.jsonl";
    const auto path=utf8(dir.generic_wstring());
    save(index,R"({"InstallationList":[{"InstallLocation":")"+path+R"("}]})");
    fails([&]{find_epic(index,journal,{});});
    for(auto name:{L"BigFile_PC.dat",L"BigFile_PC.idx"}) save(dir/name,"x");
    CHECK(find_epic(index,journal,{})==fake);
    const auto row=R"({"installationId":"1","launchExecutable":"DetroitBecomeHuman.exe","dir":")"+path+
                   R"(","platform":"Windows","complete":)";
    save(journal,row+"true}\n");
    CHECK(find_epic(index,journal,dir)==fake);
    for(auto tail:{row+"false}",std::string(R"({"installationId":"1"})"),std::string("invalid")}) {
        save(journal,row+"true}\n"+tail);
        fails([&]{find_epic(index,journal,dir);});
        fails([&]{find_epic(index,journal,{});});
    }
    save(journal,"{}\n");
    CHECK(find_epic({},journal,dir)==fake);
    save(dir/L"BigFile_PC.d01","");
    fails([&]{find_epic(index,journal,dir);});
    const auto file=s.root/L"openxr_simulator.json";
    save(file,R"({"runtime":{"library_path":"fake.dll"}})");
    fails([&]{check_manifest(file,3);});
    save(s.root/L"fake.dll","dummy");
    check_manifest(file,3);
    fails([&]{check_manifest(file,0);});
    const auto vr=s.root/L"steamxr_win64.json";
    save(vr,R"({"runtime":{"library_path":"fake.dll","VALVE_runtime_is_steamvr":true}})");
    fails([&]{check_manifest(vr,1);});
    save(s.dir(L"bin")/L"vrclient_x64.dll","dummy");
    save(vr,R"({"runtime":{"library_path":"bin\\vrclient_x64.dll","VALVE_runtime_is_steamvr":true}})");
    check_manifest(vr,1);
    fails([&]{check_manifest(vr,2);});
}

const std::string original="\xef\xbb\xbf" R"({"GRAPHIC_OPTIONS":{"VIDEO_OPTIONS":{"HDR":true, "RESOLUTION_SCALING":1.000,"VSYNC":false},"OTHER":1.000}})" "\r\n";
std::string edit(std::string value,std::string key,std::string replacement) {
    return value.replace(value.find(key),key.size(),replacement);
}
void transaction(const Scratch& s) {
    const auto file=s.root/L"GraphicOptions.JSON";
    Options o;
    CHECK(!graphics(file,o).edits());
    o.scene=2;
    fails([&]{graphics(file,o);});
    save(file,original);
    fails([&]{graphics(file,o);},42);
    o.temporary_sdr=true;
    auto plan=graphics(file,o);
    CHECK(plan.new_scale=="1.20" && plan.sdr && read_file(file,65536)==original);
    save(file,original+" ");
    fails([&]{plan.apply(s.root);});
    for(auto bad:{"{}"s,edit(original,"true","1"),edit(original,"1.000","2.1"),edit(original,"OTHER","HDR"),
                  edit(original,"OTHER","RESOLUTION_SCALING"),edit(original,"VSYNC","HDR"),original+"extra"}) {
        save(file,bad);
        fails([&]{graphics(file,o);});
    }
    auto late=edit(edit(original,"\"HDR\":true,",""),"\"VSYNC\":","\"HDR\":true,\"VSYNC\":");
    save(file,late);
    const auto both=graphics(file,o);
    both.apply(s.dir(L"reversed"));
    CHECK(read_file(file,65536)==edit(edit(late,"true","false"),"1.000","1.20"));
    both.restore();
    CHECK(read_file(file,65536)==late);
    save(file,original);
    plan.apply(s.dir(L"first"));
    const auto during=edit(edit(original,"true","false"),"1.000","1.20");
    CHECK(read_file(file,65536)==during && read_file(s.root/L"first/GraphicOptions.before.json",65536)==original);
    CHECK(!graphics(file,o).edits());
    plan.restore();
    CHECK(read_file(file,65536)==original);
    fails([&]{plan.apply(s.dir(L"first"));});
    plan.apply(s.dir(L"second"));
    save(file,edit(edit(during,"1.20","1.5"),"VSYNC\":false","VSYNC\":true"));
    plan.restore();
    CHECK(read_file(file,65536)==edit(edit(original,"1.000","1.5"),"VSYNC\":false","VSYNC\":true"));
    save(file,edit(during,"\"HDR\":false,",""));
    fails([&]{plan.restore();});
    CHECK(graphics(file,{}).scale==1.);
    save(file,original);
}
void live_fixture(const Scratch& s,const Path& fixture) {
    auto req=cli(L"-Mode Simulator -Stereo Native -SceneScale 125 -TemporarySdr");
    auto vars=child_environment(req,{});
    vars[L"DVR_FIXTURE"]=L"probe";
    CHECK(profile_id(probe(fixture,vars,false,false))==L"0123456789ABCDEF");
    fails([&]{probe(fixture,vars,true,false);});
    CHECK(probe(fixture,vars,true,true)=="scaling available\n");
    const auto child=s.dir(L"bin test")/L"Stand in.exe";
    fs::copy_file(fixture,child);
    const auto file=child.parent_path()/L"GraphicOptions.JSON";
    save(file,original);
    auto plan=graphics(file,req.options);
    auto dir=s.dir(L"inert run");
    vars[L"DVR_FIXTURE"]=L"run";
    configure_game(vars,req,s.root,dir,s.root/L"openxr_simulator.json",{},100);
    run_session(req,child,vars,plan,dir);
    CHECK(read_file(file,65536)==original);
    fails([&]{run_session(req,s.root/L"does not exist.exe",vars,plan,s.dir(L"spawn fail"));});
    CHECK(read_file(file,65536)==original);
    vars[L"DETROITVR_SCENE_PERCENT"]=L"110";
    fails([&]{run_session(req,child,vars,plan,s.dir(L"child fail"));});
    CHECK(read_file(file,65536)==original);
}
struct ConsoleCapture {
    std::ostringstream out;
    std::streambuf* prev=std::cout.rdbuf(out.rdbuf());
    ~ConsoleCapture() {std::cout.rdbuf(prev);}
    std::string take() {auto value=out.str();out.str("");return value;}
};
void diagnostics() {
    ConsoleCapture log;
    const auto req=cli(L"-Mode Simulator -Stereo Native");
    Monitor m(req);
    auto notice=[&](std::string_view entry) {
        m.line(entry);
        return log.take();
    };
    const std::string dark="Stock XR interval ms=2001 panels=0 recovery=0 newAfrPairs=59 darkSample=59 equalRgbSample=59";
    const auto lit=edit(edit(dark,"darkSample=59","darkSample=0"),"equalRgbSample=59","equalRgbSample=0");
    CHECK(notice(dark).starts_with("Dark opening"));
    CHECK(notice(dark).empty() && notice(dark).empty());
    CHECK(notice(dark).starts_with("Dark eye samples"));
    CHECK(notice(lit).starts_with("Both eyes"));
    CHECK(notice(dark).starts_with("Dark eye samples"));
    // A mixed interval can legitimately report the first lit pair after a
    // fade. The panel pause must not also become a world-delivery warning.
    const auto mixed=notice(edit(lit,"panels=0","panels=5")+" longestGapUs=1500000");
    CHECK(mixed.starts_with("Both eyes") && mixed.find("Delivery warning")==std::string::npos);
    CHECK(notice("Stock XR interval ms=2001 panels=59 recovery=0 newAfrPairs=0 longestGapUs=1500000").empty());
    CHECK(notice(lit+" longestGapUs=1037547 deliveryMaxEndUs=928363").find("1038 ms; max post-upload XR handoff 928 ms")!=std::string::npos);
    CHECK(!m.failed());
    CHECK(notice("Stock AFR recorder stopped: test").find("Tracked rendering stopped")!=std::string::npos && m.failed());
    Monitor spare(req);
    spare.line(lit+" longestGapUs=1037547 deliveryMaxEndUs=2500");
    CHECK(log.take().find("handoff")==std::string::npos);
    Monitor counters(req);
    counters.line("Native MV: using regular Native: missing device entry points");
    CHECK(log.take().find("missing device entry points")!=std::string::npos && !counters.failed());
    counters.line("Observed Vulkan swapchain 1080x800 format=64 colorSpace=0");
    CHECK(log.take().find("10-bit")!=std::string::npos);
    counters.line("Observed Vulkan swapchain 1080x800 format=64 colorSpace=0");
    CHECK(log.take().empty());
    counters.line("Observed Vulkan swapchain 1080x800 format=44 colorSpace=0");
    counters.line("Observed Vulkan swapchain 1080x800 format=58 colorSpace=0");
    CHECK(log.take().find("10-bit")!=std::string::npos);
    const auto mv="Native MV batch: gpuOk=28 cap=24 poolCap=1 cacheErrors=0"s;
    counters.line(mv);
    const auto msg=log.take();
    CHECK(msg.find("28 guarded")!=msg.npos && msg.find("24 batches")!=msg.npos && msg.find("tracking limit")!=msg.npos);
    counters.line(mv);
    CHECK(log.take().empty());
    counters.line(edit(mv,"cacheErrors=0","cacheErrors=1"));
    CHECK(log.take().find("allocation failed")!=std::string::npos);
    counters.line(lit);
    log.take();
    counters.line(lit+" exposureSplit=10 unmatchedSplits=0");
    CHECK(log.take().empty());
    const auto lights=lit+" reboundR=1 flickerBoth=2 exposureSplit=10";
    counters.line(lights);
    const auto light=log.take();
    CHECK(light.find("right 1")!=light.npos && light.find("both 2")!=light.npos && light.find("10 samples")!=light.npos);
    counters.line(lights);
    CHECK(log.take().empty());
    counters.line(lit+" matchedExposure=2 unmatchedSplits=0");
    CHECK(log.take().find("2 samples")!=std::string::npos);
    Monitor mono(cli(L"-Mode Simulator -Stereo Mono"));
    mono.line(edit(dark,"darkSample=59","darkSample=0")+" longestGapUs=170000 menuOpens=1 menuRequested=1 menuPairs=57 rmbPairs=4");
    const auto controls=log.take();
    CHECK(controls.find("Centered source")!=controls.npos && controls.find("Quick settings")!=controls.npos &&
          controls.find("Right-click")!=controls.npos && controls.find("170 ms")!=controls.npos && controls.find("stereo")==controls.npos);
}
void monitor(const Scratch& s) {
    auto req=cli(L"-Mode Simulator -Stereo Native");
    Monitor m(req);
    const auto log=s.root/L"session.log";
    save(log,"OpenXR runtime selected: Sim");
    m.drain(log,false);
    CHECK(!m.confirmed());
    std::ofstream(log,std::ios::app)<<"ulator\nOpenXR accepted native atlas projection pair=1 framing=raw resumed=0";
    m.drain(log,true);
    CHECK(m.confirmed() && m.paired() && !m.failed());
    FILETIME now{};
    GetSystemTimeAsFileTime(&now);
    m.check_exit(0,s.root,now);
    fails([&]{m.check_exit(0xc0000005,s.root,now);});
    save(s.root/L"ef30af05-5dbe-4ad2-9392-616fe8d73f8d.dmp","fixture");
    fails([&]{m.check_exit(0,s.root,{});});
    m.line("Isolated simulator stopped");
    CHECK(m.stopped());
    m.line("Observed Vulkan swapchain 2560x1440 format=64 usage=1");
    CHECK(!m.failed());
    m.line("Stock log overflow:");
    m.line("Private native camera ownership: x quarantined=1");
    CHECK(m.failed());
    for(auto issue:{"Stock AFR recorder stopped:","OpenXR refused:","Stock eye: quarantined",
        "Stock eye probe: original visibility drained without an applied-eye receipt","OpenXR runtime selected: SteamVR"}) {
        Monitor other(req);
        other.line(issue);
        CHECK(other.failed());
    }
}
} // namespace

int wmain(int argc,wchar_t** argv) {
    try {
        CHECK(argc==2 && !_wcsicmp(Path(argv[1]).filename().c_str(),L"DetroitVRSessionFixture.exe"));
        Scratch s;
        routes(s);
        stores(s);
        transaction(s);
        monitor(s);
        diagnostics();
        live_fixture(s,argv[1]);
        return 0;
    } catch(const std::exception& e) {std::cerr<<e.what()<<'\n';return 1;}
}
