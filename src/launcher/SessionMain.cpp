#include "Session.hpp"
#include <iostream>

using namespace detroitvr::session;

int wmain(int argc,wchar_t** argv) {
    static_assert(sizeof(void*)==8);
    try {
        if(argc==2 && View(argv[1])==L"--version") {
            std::cout<<"DetroitVRSession "<<DETROITVR_SERIES<<'\n';
            return 0;
        }
        if(argc==2 && (View(argv[1])==L"--help" || View(argv[1])==L"/?")) {
            std::cout<<"DetroitVR "<<DETROITVR_SERIES<<R"(
Use DetroitVRLauncher.exe for graphical setup, or DetroitVRSession.exe:
  -FindGames | -IdentifyOnly -GameDir "D:\Games\Detroit Become Human"
  -Store Steam|Epic [-GameDir "folder"] [-StartClient]
  -Mode OpenXR|WMR|SteamVR|Simulator -Stereo Ask|Native|Synced|AFR|Mono
  -CheckOnly     Check files without starting Detroit or a headset session.
  -ProbeOnly     Query the OpenXR or SteamVR headset without starting Detroit.
  -Store Epic -CheckOnly -InventoryOnly | -Store Epic -FlatOnly
  -Transfer Auto|Host -MonoUI Quad|Projection -Multiview Off|On|Audit
  -Resolve Balanced|Off|Spatial|Temporal|Adaptive|Clarity|Reproject|Edge|Reconstruct|FidelityFX
  -Textures Game|AF8|AF16|Fine|FinePlus -SceneScale Game|110|120|125|150
  -NativeOutput Desktop|1296|1440|1512|1620|1728|1800|2160
  -BudgetHz Auto|45|60|72|80|90|120 -PerformanceProfile Auto|Quality|Performance
  -FullHud -TemporarySdr -MotionMenu -MotionPlay -ExpectedProfile <16 hex digits>
  -SimulatorManifest "path" -SimulatorSeconds 60..7200 -SampleAtlas -SimulatorG2
See Controls.md for mode restrictions. Launches use normal user privileges.
)";
            return 0;
        }
        std::vector<Wide> args(argv+1,argv+argc);
        const auto request=parse(args);
        TOKEN_ELEVATION token{};
        DWORD length{};
        require(GetTokenInformation(GetCurrentProcessToken(),TokenElevation,&token,sizeof token,&length) &&
                !token.TokenIsElevated,"Run normally, not as administrator.");
        Wide name(32768,L'\0');
        auto n=GetModuleFileNameW(nullptr,name.data(),DWORD(name.size()));
        require(n && n<name.size(),"Cannot determine the DetroitVR package folder.");
        name.resize(n);
        return execute(request,Path(name).parent_path());
    } catch(const Failure& e) {
        std::cerr<<e.what()<<'\n';
        return int(e.code);
    } catch(const std::exception& e) {
        std::cerr<<"DetroitVR: "<<e.what()<<'\n';
        return 1;
    }
}
