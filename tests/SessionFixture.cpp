// Stand-in for both process boundaries. Not shipped, no VR or store code.
#include <windows.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string_view>

int wmain(int argc,wchar_t** argv) {
    auto env=[](const wchar_t* key) -> std::wstring_view {
        auto s=_wgetenv(key);
        return s ? s : L"";
    };
    if(env(L"DVR_FIXTURE")==L"probe") {
        if(env(L"DETROITVR_LOG_PATH")!=L"" || env(L"VK_LAYER_PATH")!=L"") return 14;
        if(argc==2 && std::wstring_view(argv[1])==L"--check-native-output") {std::cout<<"scaling available\n";return 0;}
        if(argc==2 && std::wstring_view(argv[1])==L"--steamvr" && env(L"XR_RUNTIME_JSON").empty()) return 15;
        std::cerr<<std::string(12000,'#')<<"\nDVR_PROFILE=0000000000000000\n";
        std::cout<<"OpenXR: test headset\nDVR_PROFILE=0123456789ABCDEF\n";
        return 0;
    }
    if(env(L"DVR_FIXTURE")==L"run") {
        if(argc!=1 || env(L"DETROITVR_SIMULATOR_REPEAT")!=L"single" || env(L"SIMXR_AUTOMATION_ONLY")!=L"1" ||
           env(L"XR_RUNTIME_JSON").empty() || env(L"DETROITVR_WMR_NATIVE")!=L"" || env(L"SteamAppId")!=L"1222140" ||
           env(L"VK_INSTANCE_LAYERS")!=L"VK_LAYER_DETROIT_VR" || env(L"DETROITVR_SCENE_PERCENT")!=L"125") return 16;
        std::ifstream graphics("GraphicOptions.JSON");
        std::string text((std::istreambuf_iterator<char>(graphics)),{});
        if(text.find(R"("HDR":false)")==text.npos || text.find("1.25")==text.npos) return 18;
        std::ofstream log(std::filesystem::path(env(L"DETROITVR_LOG_PATH")));
        log<<"OpenXR runtime selected: Simulator\nOpenXR accepted native atlas projection pair=1 framing=raw resumed=0\n";
        return log ? 0 : 19;
    }
    // Echo only well-formed shortcut requests from PackageTests.
    std::wstring mode,stereo;
    bool epic=false,check=false,inventory=false;
    for(int i=1;i<argc;++i) {
        const std::wstring_view key=argv[i];
        if(key==L"-Mode" && i+1<argc) mode=argv[++i];
        else if(key==L"-Stereo" && i+1<argc) stereo=argv[++i];
        else if(key==L"-Store" && i+1<argc) epic=std::wstring_view(argv[++i])==L"Epic";
        else if(key==L"-CheckOnly") check=true;
        else if(key==L"-InventoryOnly") inventory=true;
        else return 12;
    }
    if(epic && check && inventory) std::wcout<<L"inventory";
    else if(epic && !check && !inventory) std::wcout<<mode<<L"/"<<stereo;
    else if(!epic && check && !inventory) std::wcout<<L"steam-check";
    else std::wcout<<L"unexpected request";
    return 0;
}
