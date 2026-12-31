#include "launcher/LauncherModel.hpp"
#include "runtime/StockDeliveryMonitor.hpp"
#include <iostream>
#include <chrono>

using namespace detroitvr;
using namespace detroitvr::desktop;
#define CHECK(expr) do { if(!(expr)) { std::cerr<<"line "<<__LINE__<<": " #expr "\n";return 1; } } while(false)

int main() {
    Options rec{2,0};
    rec.start_client=true;
    rec.preset(2);
    CHECK(rec.output==2 && rec.runtime==2 && rec.stereo==1 && rec.texture==0 && !rec.multiview);
    CHECK(rec.args(Task::Find)==L" -FindGames");
    CHECK(rec.args(Task::Launch).find(L" -StartClient")!=std::wstring::npos);
    CHECK(rec.args(Task::Check).find(L"-StartClient")==std::wstring::npos);
    Report exportTest;
    exportTest.observe_session("Accepted panel source: lit=100/144 peak=229 widthM=1.4 frame=20");
    CHECK(exportTest.panelPeak==229);
    auto frame=Interval::parse("Stock XR interval ms=2000 panels=0 newAfrPairs=92 expired=1 darkSample=3 longestGapUs=102300 localUseMiB=1200");
    CHECK(frame && frame->vram_mib==1200);
    exportTest.samples.push_back(*frame);
    CHECK(exportTest.timeline().find("2000,92,102300,1,3,")!=std::string::npos);
    CHECK(!frame->targets && !frame->fences);
    const auto timing=Interval::parse("Stock XR interval ms=2000 panels=0 newAfrPairs=90 returnP95Ms=53 "
        "poseTargets=90 poseAdvance=78 poseLeadUs=360000 poseBaseP50Ms=37 poseLagP50Ms=32 poseEarly=0 "
        "poseStale=2 poseRetry=1 poseFallback=0 tailPaced=15 tailWoke=14 tailWaitUs=19500 "
        "singleFenceN=90 singleFenceUs=987654");
    CHECK(timing && timing->targets==90 && timing->lag_ms==32);
    exportTest.samples.push_back(*timing);
    CHECK(exportTest.timeline().find(",53,90,78,360000,37,32,0,2,1,0,15,14,19500,90,987654\n")!=std::string::npos);
    const auto id=profile_id("OpenXR: A | B\nDVR_PROFILE=0123456789ABCDEF\r\nDone");
    CHECK(id==L"0123456789ABCDEF");
    CHECK(profile_id("DVR_PROFILE=0123456789ABCDEF\nDVR_PROFILE=0123456789ABCDEF").empty());
    CHECK(profile_id("xDVR_PROFILE=0123456789ABCDEF").empty());
    CHECK(profile_id("DVR_PROFILE=0123456789ABCDE/").empty());
    CHECK(Options{}.args(Task::Launch,L"..\\Preferences-XR").empty());
    Preflight checks;
    checks.record(Task::EpicInventory,true);
    CHECK(checks.epic && !checks.files && !checks.headset);
    CHECK(checks.next(false)==Task::Check && checks.next(true)==Task::Check);
    checks.record(Task::Detect,true);
    CHECK(checks.next(true)==Task::Check);
    checks.record(Task::Check,true);
    CHECK(checks.next(true)==Task::Launch);
    checks.record(Task::Detect,false);
    CHECK(checks.next(false)==Task::Launch && checks.next(true)==Task::Detect);
    checks.record(Task::Launch,false);
    CHECK(!checks.files && !checks.headset && !checks.epic);
    const auto dir=fs::temp_directory_path()/("DetroitVR-Desktop-"+std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count()));
    CHECK(fs::create_directory(dir));
    const auto config=dir/L"Desktop.ini";
    const auto install_file=dir/L"Installation.ini";
    CHECK(!Installation::read(install_file)->epic);
    const Installation browsed{true,L"D:\\Games & Apps\\D\u00e9troit [1]"};
    CHECK(browsed.valid() && browsed.save(install_file));
    auto restored=Installation::read(install_file);
    CHECK(restored && restored->epic && restored->dir==browsed.dir);
    Options wmr{2,1};
    CHECK(wmr.args(Task::Identify,{},browsed)==L" -IdentifyOnly -GameDir \"D:\\Games & Apps\\D\u00e9troit [1]\"");
    CHECK(wmr.args(Task::Check,{},browsed).ends_with(L" -CheckOnly -Store Epic"+browsed.folder_arg()));
    CHECK(wmr.args(Task::Launch,{},browsed).ends_with(L" -Store Epic"+browsed.folder_arg()));
    CHECK(wmr.args(Task::Launch,{},Installation{false,browsed.dir}).find(L"Epic")==std::wstring::npos);
    CHECK(wmr.args(Task::FlatEpic,{},browsed)==L" -Store Epic -FlatOnly"+browsed.folder_arg());
    CHECK(wmr.args(Task::FlatEpic).empty());
    for(auto path:{L"..\\Games",L"C:\\",L"\\\\host\\share\\game",L"D:\\game\" -Mode OpenXR",L"D:\\game\r\n",L"D:\\games\\..\\other"}) {
        Installation invalid{true,path};
        CHECK(!invalid.valid() && !invalid.save(install_file) && wmr.args(Task::Launch,{},invalid).empty());
    }
    CHECK(Installation{}.save(install_file) && Installation::read(install_file)->dir.empty());
    std::ofstream(install_file)<<"Steam\nnot a drive\n";
    CHECK(!Installation::read(install_file) && fs::remove(install_file));
    Profile separate;
    separate.load(dir,wmr,{},true);
    CHECK(separate.writable && separate.file==dir/L"Preferences-Epic-WMR.ini");
    CHECK(preferences::accepts_fixed_profile(separate.file.filename().native(),false,true));
    CHECK(!preferences::accepts_fixed_profile(separate.file.filename().native(),false,false));
    CHECK(!preferences::accepts_fixed_profile(L"Preferences-WMR.ini",false,true));
    separate.load(dir,Options{3,1},{},true);
    CHECK(separate.writable && separate.file==dir/L"Preferences-Epic-Simulator.ini");
    CHECK(preferences::accepts_fixed_profile(separate.file.filename().native(),true,false));
    CHECK(!preferences::accepts_fixed_profile(separate.file.filename().native(),true,true));
    CHECK(!preferences::accepts_fixed_profile(separate.file.filename().native(),false,true));
    separate.load(dir,Options{0,1},id,true);
    CHECK(separate.writable && separate.file.filename()==headset_filename(id,true));
    CHECK(preferences::accepts_profile(separate.file.filename().native(),id,false,false,true));
    CHECK(!preferences::accepts_profile(separate.file.filename().native(),id,false,false,false));
    CHECK(!preferences::accepts_profile(headset_filename(id),id,false,false,true));
    CHECK(!preferences::accepts_profile(L"Preferences-Epic-WMR.ini",{},false,true,true));
    CHECK(!preferences::accepts_profile(L"Preferences-OpenXR.ini",{},false,false,true));
    CHECK(!preferences::accepts_profile(separate.file.filename().native(),id,false,true,true));
    CHECK(!preferences::accepts_profile(separate.file.filename().native(),{},false,false,true));
    separate.value.rendering.eye_scale=110;
    CHECK(separate.save());
    separate.load(dir,Options{1,2},id,true);
    CHECK(separate.value.rendering.eye_scale==110);
    separate.load(dir,Options{0,1},id,false);
    CHECK(!separate.existed && separate.value.rendering.eye_scale!=110);
    CHECK(fs::remove(dir/headset_filename(id,true)));
    for(int runtime=0;runtime<4;++runtime) for(int mode=0;mode<int(std::size(modes));++mode) {
        Options sdr{runtime,mode};
        CHECK(sdr.args(Task::Launch,id).find(L"-TemporarySdr")==std::wstring::npos);
        sdr.temporary_sdr=true;
        CHECK(sdr.args(Task::Check).find(L"-TemporarySdr")!=std::wstring::npos);
        CHECK(sdr.args(Task::Launch,id).find(L"-TemporarySdr")!=std::wstring::npos);
        CHECK(sdr.args(Task::Launch,id,Installation{true,{}}).find(L"-TemporarySdr")!=std::wstring::npos);
        for(auto task:{Task::Detect,Task::Find,Task::EpicInventory,Task::FlatEpic,Task::Identify})
            CHECK(sdr.args(task,{},Installation{true,dir}).find(L"-TemporarySdr")==std::wstring::npos);
        CHECK(sdr.save(config) && !Options::read(config).temporary_sdr);
    }
    Options wide{2,1,0,8,0,7};
    wide.budget=1;wide.full_hud=true;
    CHECK(wide.save(config) && Options::read(config)==wide && !wide.can_multiview());
    CHECK(wide.args(Task::Check).find(L"-PerformanceProfile Quality -FullHud -NativeOutput 1728")!=std::wstring::npos);
    wide.select_renderer(0);
    CHECK(wide.args(Task::Check).find(L"-FullHud")==std::wstring::npos &&
        wide.args(Task::Check).find(L"-PerformanceProfile")==std::wstring::npos);
    wide.budget=3;CHECK(!wide.save(config));
    std::ofstream(config)<<"DetroitVR-Desktop-6 2 1 0 8 0 2 0 0 0 1\n";
    auto old=Options::read(config);
    CHECK(old.start_client && old.output==2 && old.resolve==8 && !old.full_hud && !old.budget);
    Options motion{0,1};
    motion.motion_menu=true;
    CHECK(motion.args(Task::Launch,id).find(L"-MotionMenu")!=std::wstring::npos);
    CHECK(motion.args(Task::Detect).find(L"-MotionMenu")==std::wstring::npos);
    CHECK(motion.save(config) && !Options::read(config).motion_menu);
    motion.motion_play=true;
    CHECK(motion.args(Task::Launch,id).find(L"-MotionPlay")!=std::wstring::npos);
    CHECK(motion.args(Task::Launch,id).find(L"-MotionMenu")==std::wstring::npos);
    CHECK(motion.args(Task::Check,id).find(L"-MotionPlay")==std::wstring::npos);
    CHECK(motion.args(Task::Detect,id).find(L"-MotionPlay")==std::wstring::npos);
    CHECK(motion.save(config) && !Options::read(config).motion_play);
    motion.motion_menu=false;
    CHECK(motion.args(Task::Launch,id).find(L"-MotionPlay")==std::wstring::npos);
    Options paired{3,1};
    paired.multiview=true;
    CHECK(paired.save(config) && !Options::read(config).multiview);
    CHECK(paired.args(Task::Check).find(L"-Multiview On")!=std::wstring::npos);
    CHECK(paired.args(Task::Launch).find(L"-Multiview On")!=std::wstring::npos);
    paired.runtime=2;
    CHECK(paired.save(config) && !Options::read(config).multiview);
    CHECK(paired.args(Task::Check).find(L"-Multiview On")!=std::wstring::npos);
    for(int runtime=0;runtime<4;++runtime) for(int mode=0;mode<int(std::size(modes));++mode)
    for(int transfer=0;transfer<2;++transfer) for(int resolve=0;resolve<int(std::size(resolves));++resolve)
    for(int scene=0;scene<int(std::size(sceneScales));++scene)
    for(int output=0;output<int(std::size(nativeOutputs));++output) {
        Options o{runtime,mode,transfer,resolve,scene,output};
        if(resolve>=7 && mode!=1) {
            CHECK(!o.valid() && !o.save(config));
            o.select_renderer(1);
            CHECK(o.valid() && o.resolve==resolve);
            o.select_renderer(mode);
            CHECK(o.valid() && o.resolve==0);
            continue;
        }
        CHECK(o.valid() && o.save(config) && Options::read(config)==o);
        CHECK(o.args(Task::Check).ends_with(L"-CheckOnly"));
        const auto path=L" -Store Epic"+browsed.folder_arg();
        CHECK(o.args(Task::Check,id,browsed)==o.args(Task::Check,id)+path);
        CHECK(o.args(Task::Detect,id,browsed)==(o.portable() ? o.args(Task::Detect,id)+L" -Store Epic" : L""));
        auto expected=o.args(Task::Launch,id);
        auto pos=expected.find(L" -ExpectedProfile");
        CHECK(!expected.empty());
        expected.insert(pos==expected.npos ? expected.size() : pos,path);
        CHECK(o.args(Task::Launch,id,browsed)==expected);
        CHECK(o.args(Task::Launch,{},browsed).empty()==o.portable());
        CHECK(o.args(Task::EpicInventory,id)==L" -Store Epic -CheckOnly");
        CHECK(o.args(Task::Detect).empty()!=o.portable());
        CHECK(o.args(Task::Launch).empty()==o.portable());
        auto args=o.args(Task::Launch,id);
        CHECK(args.find(L"Epic")==args.npos);
        CHECK(args.find(L"Multiview")==args.npos);
        auto test=o;
        test.multiview=true;
        const bool eligible=mode==1 && (output || !scene) && output!=5 &&
            ((runtime==3 && (output<3 || output==6 || output==7)) ||
             (transfer==0 && (resolve==0 || resolve==9)));
        CHECK(test.args(Task::Detect,id).find(L"-Multiview")==args.npos);
        CHECK((test.args(Task::Launch,id).find(L"-Multiview On")!=args.npos)==eligible);
        CHECK((test.args(Task::Check).find(L"-Multiview On")!=args.npos)==eligible);
        CHECK((test.args(Task::Launch,id,browsed).find(L"-Multiview On")!=args.npos)==eligible);
        CHECK((args.find(L"-Stereo Mono ")!=args.npos)==(mode==3));
        CHECK(args.find(L"-MonoUI")==args.npos);
        CHECK(!args.empty() && args.ends_with(id)==o.portable());
        CHECK(args.find(L"-Stereo ")!=args.npos && args.find(L"-Resolve ")!=args.npos);
        CHECK((args.find(L"-Resolve Clarity")!=args.npos)==(resolve==5));
        CHECK((args.find(L"-Resolve Edge")!=args.npos)==(resolve==7));
        CHECK((args.find(L"-Resolve Reconstruct")!=args.npos)==(resolve==8));
        CHECK((args.find(L"-Resolve FidelityFX")!=args.npos)==(resolve==9));
        const bool high=mode==1 && output!=0;
        CHECK(o.large_native()==high);
        CHECK((args.find(L"-NativeOutput ")!=args.npos)==high);
        CHECK((args.find(L"-NativeOutput 1440")!=args.npos)==(high && output==2));
        CHECK((o.args(Task::Check).find(L"-NativeOutput 1296")!=args.npos)==(high && output==1));
        CHECK(o.args(Task::Detect).find(L"-NativeOutput ")==args.npos);
        CHECK((args.find(L"-SceneScale ")!=args.npos)==(scene && !high));
        CHECK(o.args(Task::Detect).find(L"-SceneScale ")==args.npos);
        CHECK((args.find(L"-SceneScale 120")!=args.npos)==(scene==2 && !high));
        CHECK(args.find_first_not_of(L" -0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ")==args.npos);
    }
    Options ultra{2,1,0,6,4,5,0,4,5};
    CHECK(ultra.save(config) && Options::read(config)==ultra);
    auto args=ultra.args(Task::Launch);
    CHECK(args.find(L"-Resolve Reproject -Textures FinePlus -BudgetHz 90 -NativeOutput 2160")!=args.npos);
    ultra.resolve=5;
    CHECK(ultra.args(Task::Check).find(L"-BudgetHz")==args.npos);
    for(auto suffix:{"6 0 0 0","5 0 5 0","4 0 0 7","2 0 0","0 0 0 0 -File bad"}) {
        std::ofstream(config)<<"DetroitVR-Desktop-5 0 1 0 6 0 "<<suffix;
        CHECK(Options::read(config)==Options{});
    }
    std::ofstream(config)<<"DetroitVR-Desktop-1 0 0 0 0 -File test";
    CHECK(Options::read(config)==Options{});
    std::ofstream(config)<<"DetroitVR-Desktop-1 0 1 0 5";
    CHECK((Options::read(config)==Options{0,1,0,5,0}));
    std::ofstream(config)<<"DetroitVR-Desktop-2 0 1 0 5 71";
    CHECK(Options::read(config)==Options{});
    std::ofstream(config)<<"DetroitVR-Desktop-2 0 1 0 5 2";
    CHECK((Options::read(config)==Options{0,1,0,5,2,0}));
    for(auto suffix:{"","-1","3","2 extra"}) {
        std::ofstream(config)<<"DetroitVR-Desktop-3 0 1 0 5 0 "<<suffix;
        CHECK(Options::read(config)==Options{});
    }
    Options experimental{1,3,0,5,0,2,1};
    CHECK(experimental.save(config) && Options::read(config)==experimental);
    CHECK(experimental.args(Task::Launch,id).find(L"-MonoUI Projection")!=std::wstring::npos);
    CHECK(experimental.args(Task::Launch,id).find(L"NativeOutput")==std::wstring::npos);
    experimental.stereo=1;
    CHECK(experimental.args(Task::Launch,id).find(L"MonoUI")==std::wstring::npos);
    std::ofstream(config)<<"DetroitVR-Desktop-3 0 3 0 5 0 0";
    CHECK(Options::read(config)==Options{});
    Options invalid;
    invalid.runtime=-1;
    CHECK(invalid.args(Task::Launch,id).empty() && !invalid.save(config));
    Profile profile;
    profile.load(dir,Options{});
    CHECK(!profile.writable && !profile.save());
    StockPreferences seed{};
    seed.current.hud.hint_lift=2;
    seed.current.camera.hud_depth=4;
    seed.current.detail={2,3,1,2};
    CHECK(preferences::save(dir/L"Preferences-OpenXR.ini",seed));
    profile.load(dir,Options{},id);
    CHECK(!profile.dirty() && profile.value==seed && !profile.existed);
    CHECK(profile.file.filename()==headset_filename(id));
    for(auto which:{Preset::Seated,Preset::Standing,Preset::Cinema,Preset::Close}) {
        apply(profile.value.current,which);
        CHECK(profile.value.valid() && profile.value.current.hud==seed.current.hud);
        CHECK(profile.value.current.framing==StockFraming::Full);
        CHECK(profile.value.current.camera.hud_depth==4 && profile.value.current.detail==seed.current.detail);
    }
    CHECK(profile.dirty() && profile.save() && !profile.dirty());
    CHECK(preferences::save(profile.file,seed));
    CHECK(!profile.save() && preferences::load(profile.file)==seed);
    profile.load(dir,Options{2});
    CHECK(profile.writable && profile.value==StockPreferences{});
    std::ofstream(profile.file)<<"unknown format";
    CHECK(!profile.save());
    profile.load(dir,Options{2});
    CHECK(!profile.writable && !profile.save());
    profile.load(dir,Options{3});
    CHECK(profile.writable && profile.file.filename()==L"Preferences-Simulator.ini");
    auto edge=Interval::parse("Stock XR interval ms=2001 panels=0 newAfrPairs=90 edge2D=90 depthPairs=87 velocityPairs=74 guidedPairs=64 jitterPairs=7");
    CHECK(edge && !edge->hud && !edge->composite && !edge->mirror && !edge->restarts);
    auto regions=Interval::parse("Stock XR interval ms=2000 panels=0 newAfrPairs=110 hudExcluded=60 hudComposite=42 mirrorExcluded=5 coldRestarts=1 fxPairs=92 fxFallback=18 hudPatches=77 dialogueHQ=10");
    CHECK(regions && regions->fx==92 && regions->fx_fallback==18 && regions->patches==77 && regions->reader==10);
    CHECK(regions && regions->hud==60 && regions->composite==42 && regions->mirror==5 && regions->restarts==1);
    if(!edge || edge->edge!=90 || edge->depth!=87 || edge->velocity!=74 || edge->guided!=64 || edge->jitter!=7) return 1;
    auto i=Interval::parse("log Stock XR interval ms=2000 panels=0 newAfrPairs=121 longestGapUs=110000 directResolves=110");
    CHECK(i && i->rate()==60.5f && i->gap_us==110000 && i->direct==110);
    i=Interval::parse("Stock XR interval ms=2003 panels=0 deliveryMaxEndUs=928363 newAfrPairs=50 temporalPairs=47 motionPairs=45 contrastPairs=2\r");
    CHECK(i && i->handoff_us==928363 && i->temporal==47 && i->motion==45 && i->contrast==2);
    CHECK(!Interval::parse("Stock XR interval ms=2000 panels=0 newAfrPairs=121x"));
    CHECK(!Interval::parse("Stock XR interval ms=2000 panels=? newAfrPairs=121"));
    CHECK(!Interval::parse("Stock XR interval ms=1000 panels=1 newAfrPairs=43"));
    CHECK(!Interval::parse("Stock XR interval ms=0 panels=0 newAfrPairs=99"));
    CHECK(!Interval::parse("Stock XR interval ms=5 panels=0 newAfrPairs=4294967296"));
    const std::string base="Native atlas base: pair=122 split=1 conflict=0 depthEye=1110x1250 ";
    const auto raster=SceneRaster::parse(base+"colorEye=1110x1250\r");
    CHECK(raster && raster->width==1110 && raster->height==1250);
    CHECK(!SceneRaster::parse(base+"colorEye=925x1041"));
    CHECK(!SceneRaster::parse("Native atlas base: split=1 conflict=0 depthEye=0x0 colorEye=0x0"));
    CHECK(!SceneRaster::parse("Native atlas base: split=1 conflict=0 depthEye=5x4z colorEye=5x4z"));
    CHECK(!SceneRaster::parse("Native atlas base: split=0 conflict=0 depthEye=10x20 colorEye=10x20"));
    const std::string delivered="Native delivered: pair=900 depthEye=1280x1440 colorEye=1280x1440 ";
    const std::string targets=" xrLeft=1280x1400 xrRight=1280x1400\r";
    const auto full=Delivered::parse(delivered+"tile=1280x1440"+targets);
    CHECK(full && full->world==full->tile && full->tile.width==1280 && full->tile.height==1440);
    CHECK(full->left==full->right && full->left.width==1280 && full->left.height==1400);
    const auto reduced=Delivered::parse(delivered+"tile=925x1041"+targets);
    CHECK(reduced && reduced->world!=reduced->tile);
    CHECK(!Delivered::parse(delivered+"tile=1280x1440 xrLeft=1280x1400"));
    CHECK(!Delivered::parse(delivered+"tile=0x0"+targets));
    CHECK(!Delivered::parse("Native delivered: pair=50 depthEye=800x600 colorEye=700x600 tile=700x600"+targets));
    const auto recorded=dir/L"session";
    CHECK(fs::create_directory(recorded));
    const auto log=recorded/L"detroitvr.log";
    std::ofstream(log)<<"Stock AFR TAA submitted window=1 areaColor=0 \n"
        <<"Stock AFR TAA submitted window=2 areaColor=2bad\n";
    Report report;
    report.refresh(dir);
    CHECK(!report.raster && !report.areaColor);
    std::ofstream(log)<<"Observed Vulkan swapchain 1024x576 format=44 usage=23\n"
        <<"Observed Vulkan swapchain 2560x1440 format=64 usage=23\n"
        <<"OpenXR stereo swapchains created format=50 size=3728x3728\n";
    report.refresh(dir);
    CHECK(report.output.packed_10bit() && report.output.color_space==-1);
    report.observe_session("Observed Vulkan swapchain 2560x1440 format=58 usage=23 colorSpace=1000104008");
    CHECK(report.output.packed_10bit() && report.output.color_space==1000104008);
    report.observe_session("Observed Vulkan swapchain 2560x1440 format=44 usage=23 colorSpace=0");
    report.observe_session("Observed Vulkan swapchain 2560x1440 format=64x usage=23");
    CHECK(report.output.format==44 && !report.output.packed_10bit() && report.output.color_space==0);
    std::ofstream(log)<<base<<"colorEye=1110x1250\nStock AFR TAA submitted window=3 areaColor=1 schedule=1\n";
    report.refresh(dir);
    CHECK(report.raster && report.raster->width==1110 && report.areaColor);
    std::ofstream(log)<<"Native budget: requested=2160 selected=1800 heapMiB=7987 availableMiB=7219\n"
        <<"Observed Vulkan swapchain 3200x1800 format=64 usage=23 colorSpace=0\n"
        <<"Texture filter: original=2 maxLod=31 applied=16 bias=-0.25\n"
        <<"Native MV: paired geometry armed\n"
        <<"Native MV batch: opaque cap=0 cacheErrors=0 peakMiB=100 gpuOk=8 gpuFallback=1 poolCap=0\n"
        <<"Stock XR interval ms=2000 panels=0 newAfrPairs=20\n"
        <<std::string(1100000,' ')<<'\n'<<delivered<<"tile=1280x1440"<<targets<<"\n"
        <<"Native MV batch: opaque cap=1 cacheErrors=0 peakMiB=244 gpuOk=28 gpuFallback=1 poolCap=0\n"
        <<"Native MV batch: depth cap=0 gpuOk=999\n"
        <<"Stock XR interval ms=2000 panels=0 newAfrPairs=75 tileTriples=73 reboundL=1 reboundR=2 reboundBoth=3 "
        <<"flickerL=4 flickerR=5 flickerBoth=6 exposureSplit=7 matchedChecks=10 matchedExposure=2 unmatchedSplits=1\n"
        <<"Stock XR interval ms=2000 panels=0 newAfrPairs=2";
    report.refresh(dir);
    CHECK(report.quality.requested==2160 && report.quality.selected==1800 && report.quality.available_mib==7219);
    CHECK(report.output.packed_10bit() && report.output.color_space==0);
    CHECK(report.quality.sampler==16 && report.quality.bias==-.25f && !report.quality.fallback);
    CHECK(report.delivered && report.samples.size()==1 && report.samples[0].pairs==75);
    const auto& mv=report.multiview;
    auto status=mv;
    status.observe("Native MV: using regular Native: no matching GPU\r");
    CHECK(!status.armed && !status.batch && status.unavailable=="no matching GPU");
    status.observe("Native MV batch: opaque cap=0 cacheErrors=0 peakMiB=100 gpuOk=8 gpuFallback=1 poolCap=0");
    CHECK(!status.batch && !status.passed && !status.armed);
    status.observe("Native MV: paired geometry armed");
    CHECK(status.armed && status.unavailable.empty());
    status.observe("Native MV batch: opaque accepted=1 gpuOk=0 gpuFallback=0 cap=0 cacheErrors=0 peakMiB=80 poolCap=0");
    CHECK(status.recorded && !status.passed);
    status.observe("Native MV: VRAM pause; regular Native epoch=0 freeMiB=414");
    status.observe("Native MV batch: opaque cap=3 cacheErrors=0 peakMiB=360 gpuOk=471 gpuFallback=0 poolCap=0");
    CHECK(status.cooling && !status.armed && !status.passed);
    status.observe("Native MV: paired geometry resumed epoch=1");
    CHECK(!status.cooling && status.armed && !status.passed);
    status.observe("Native MV batch: opaque cap=3 cacheErrors=0 peakMiB=360 gpuOk=471 gpuFallback=0 poolCap=0 accepted=474 epochAccepted=0 epochOk=0");
    CHECK(!status.passed && !status.recorded);
    status.observe("Native MV batch: opaque cap=3 cacheErrors=0 peakMiB=360 gpuOk=472 gpuFallback=0 poolCap=0 epochAccepted=2 epochOk=1");
    CHECK(status.passed==1 && status.recorded);
    CHECK(mv.armed && !mv.audit && mv.batch && mv.passed==28 && mv.fallback==1 && mv.pressure==1 &&
          !mv.errors && !mv.pool && mv.peak==244);
    const auto& sample=report.samples.front();
    CHECK(sample.triples==73 && sample.reboundL==1 && sample.reboundR==2 && sample.reboundBoth==3 &&
          sample.flickerL==4 && sample.flickerR==5 && sample.flickerBoth==6 && sample.split==7);
    CHECK(sample.checks==10 && sample.exposure==2 && sample.unresolved==1);
    std::ofstream(log)<<"Texture filter: original=1 maxLod=31 requested=16 bias=0\n"
        <<"Texture filter: allocation fallback; using stock for affected samplers\n";
    report.refresh(dir);
    CHECK(report.quality.fallback && !report.quality.sampler && !report.quality.requested && !report.delivered);
    CHECK(!report.multiview.batch && !report.multiview.armed);
    CHECK(fs::remove(log) && fs::remove(recorded));
    StockPerformance before{600,10,15,1,80,true},after{200,10,40,1,53,true};
    before.append({});
    after.append(before);
    CHECK(after.history[34]==600 && after.history[35]==200);
    for(auto name:{L"Desktop.ini",L"Preferences-OpenXR.ini",L"Preferences-WMR.ini"}) fs::remove(dir/name);
    fs::remove(dir/headset_filename(id));
    CHECK(fs::remove(dir));
    return 0;
}
