#include "Session.hpp"
#include "common/QuanticExecutableIdentity.hpp"
#include "common/QuanticGraphicsLayout.hpp"
#include <bcrypt.h>
#include <memory>
#include <sstream>

namespace detroitvr::session {
std::string utf8(View text) {
    if(text.empty()) return {};
    const int n=WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,text.data(),int(text.size()),nullptr,0,nullptr,nullptr);
    std::string result(n,'\0');
    require(n && WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,text.data(),int(text.size()),result.data(),n,nullptr,nullptr)==n,
            "Invalid Unicode path.");
    return result;
}
Wide widen(std::string_view text) {
    if(text.empty()) return {};
    const int n=MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,text.data(),int(text.size()),nullptr,0);
    Wide result(n,L'\0');
    require(n && MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,text.data(),int(text.size()),result.data(),n)==n,
            "Expected UTF-8 text.");
    return result;
}
Wide variable(const wchar_t* name) {
    const auto n=GetEnvironmentVariableW(name,nullptr,0);
    if(!n) return {};
    Wide s(n,L'\0');
    const auto size=GetEnvironmentVariableW(name,s.data(),n);
    require(size && size<n,"Environment changed during startup.");
    s.resize(size);
    return s;
}
static Wide registry(HKEY hive,const wchar_t* key,const wchar_t* name) {
    DWORD bytes{};
    if(RegGetValueW(hive,key,name,RRF_RT_REG_SZ,nullptr,nullptr,&bytes) || !bytes || bytes>131072) return {};
    Wide s(bytes/sizeof(wchar_t),L'\0');
    if(RegGetValueW(hive,key,name,RRF_RT_REG_SZ,nullptr,s.data(),&bytes)) return {};
    s.resize(wcslen(s.c_str()));
    return s;
}
static bool regular(const Path& file) {
    const DWORD attributes=GetFileAttributesW(file.c_str());
    return attributes!=INVALID_FILE_ATTRIBUTES && !(attributes&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT));
}
static void needed(const Path& file) {
    require(regular(file) && fs::file_size(file)>0,"Missing, linked or incomplete file: "+utf8(file.native()));
}
std::string read_file(const Path& file,size_t limit) {
    const auto n=fs::file_size(file);
    require(n<=limit,"File exceeds size limit: "+utf8(file.native()));
    std::ifstream in(file,std::ios::binary);
    std::string data(size_t(n),'\0');
    require(in.read(data.data(),data.size()) && in.peek()==EOF && !in.bad(),"Cannot read a stable copy of "+utf8(file.native()));
    return data;
}
void write_new(const Path& file,const std::string& data) {
    Handle out(CreateFileW(file.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr));
    require(bool(out),"Cannot create "+utf8(file.native())+". Extract the package into a writable directory.");
    DWORD n{};
    if(!WriteFile(out.value,data.data(),DWORD(data.size()),&n,nullptr) || n!=data.size() || !FlushFileBuffers(out.value)) {
        out.close();
        DeleteFileW(file.c_str()); // Only the file just created with CREATE_NEW.
        throw Failure("Cannot save "+utf8(file.native()));
    }
}
std::string digest(const Path& file) {
    struct Hash {
        BCRYPT_ALG_HANDLE algorithm{};
        BCRYPT_HASH_HANDLE hash{};
        ~Hash() {
            if(hash) BCryptDestroyHash(hash);
            if(algorithm) BCryptCloseAlgorithmProvider(algorithm,0);
        }
    } state;
    require(BCryptOpenAlgorithmProvider(&state.algorithm,BCRYPT_SHA256_ALGORITHM,nullptr,0)>=0 &&
            BCryptCreateHash(state.algorithm,&state.hash,nullptr,0,nullptr,0,0)>=0,"SHA-256 unavailable.");
    Handle in(CreateFileW(file.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,FILE_FLAG_SEQUENTIAL_SCAN,nullptr));
    require(bool(in),"Cannot read "+utf8(file.native()));
    std::vector<UCHAR> buffer(128*1024);
    for(;;) {
        DWORD count{};
        require(ReadFile(in.value,buffer.data(),DWORD(buffer.size()),&count,nullptr),"File read failed during SHA-256 check.");
        if(!count) break;
        require(BCryptHashData(state.hash,buffer.data(),count,0)>=0,"SHA-256 update failed.");
    }
    UCHAR bytes[32]{};
    require(BCryptFinishHash(state.hash,bytes,sizeof bytes,0)>=0,"SHA-256 failed.");
    constexpr char hex[]="0123456789abcdef";
    std::string result;
    for(auto b:bytes) {result+=hex[b>>4];result+=hex[b&15];}
    return result;
}
Json::Value json(std::string_view source) {
    if(source.starts_with("\xef\xbb\xbf")) source.remove_prefix(3);
    require(!source.empty() && source.find('\0')==source.npos &&
            MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,source.data(),int(source.size()),nullptr,0)>0,
            "Expected a UTF-8 JSON file.");
    Json::CharReaderBuilder options;
    Json::CharReaderBuilder::strictMode(&options.settings_);
    options["stackLimit"]=96;
    options["collectComments"]=false;
    options["skipBom"]=false;
    std::unique_ptr<Json::CharReader> reader(options.newCharReader());
    Json::Value value;
    std::string errors;
    require(reader->parse(source.data(),source.data()+source.size(),&value,&errors) && value.isObject(),
            "Invalid or ambiguous JSON object.");
    return value;
}
static Json::Value document(const Path& path) {
    try {return json(read_file(path,4*1024*1024));}
    catch(const std::exception& e) {throw Failure(utf8(path.native())+": "+e.what());}
}
static Wide field(const Json::Value& v) {
    if(!v.isString()) return {};
    auto s=widen(v.asString());
    require(s.find(L'\0')==s.npos,"Invalid path in manifest.");
    return s;
}
static Path local(Path path) {
    path=path.lexically_normal();
    if(!path.has_filename()) path=path.parent_path();
    if(path.empty() || !desktop::Installation{false,path}.valid()) return {};
    const auto type=GetDriveTypeW(path.root_path().c_str());
    if(type!=DRIVE_FIXED && type!=DRIVE_REMOVABLE) return {};
    return path;
}
static std::vector<std::pair<Wide,Wide>> values(const Path& file) {
    std::vector<std::pair<Wide,Wide>> result;
    if(!regular(file)) return result;
    std::istringstream lines(read_file(file,4*1024*1024));
    for(std::string line;std::getline(lines,line);) {
        const auto a=line.find('"'),b=line.find('"',a+1),c=line.find('"',b+1),d=line.find('"',c+1);
        if(a==line.npos || b==line.npos || c==line.npos || d==line.npos) continue;
        auto value=widen(line.substr(c+1,d-c-1));
        for(size_t i=0;(i=value.find(L"\\\\",i))!=value.npos;++i) value.erase(i,1);
        result.emplace_back(widen(line.substr(a+1,b-a-1)),value);
    }
    return result;
}
static Path steam_root() {
    return registry(HKEY_CURRENT_USER,L"Software\\Valve\\Steam",L"SteamPath");
}
Path find_steam(const std::vector<Path>& roots) {
    for(auto root:roots) {
        root=local(root);
        if(root.empty()) continue;
        std::vector<Path> libraries{root};
        for(const auto& [key,value]:values(root/L"steamapps/libraryfolders.vdf")) {
            if(_wcsicmp(key.c_str(),L"path") && (key.empty() || key.find_first_not_of(L"0123456789")!=key.npos)) continue;
            auto lib=local(value);
            if(!lib.empty()) libraries.push_back(lib);
        }
        for(const auto& lib:libraries) {
            const auto apps=lib/L"steamapps";
            for(const auto& [key,value]:values(apps/L"appmanifest_1222140.acf")) {
                if(_wcsicmp(key.c_str(),L"installdir") || value.empty() || value==L"." || value==L".." ||
                   value.find_first_of(L":/\\")!=value.npos) continue;
                auto folder=local(apps/L"common"/value);
                if(!folder.empty() && regular(folder/game_name) && !fs::exists(folder/L".egstore")) return folder/game_name;
            }
        }
    }
    throw Failure("Steam game not found. Browse to DetroitBecomeHuman.exe in the Steam installation.");
}
Path find_epic(const Path& index,const Path& journal,const Path& manual) {
    const auto selected=local(manual);
    require(manual.empty() || !selected.empty(),"Select a local Epic folder.");
    auto matches=[&](const Path& path) {return !selected.empty() && !_wcsicmp(path.c_str(),selected.c_str());};
    std::vector<Path> locations;
    bool seen=false,listed=false;
    if(!journal.empty() && fs::exists(journal)) {
        // Every subsequent event supersedes the old installation, even a
        // tombstone with only the id. Never rediscover it via the legacy index.
        std::map<Wide,Path,Less> latest;
        try {
            std::istringstream rows(read_file(journal,32*1024*1024));
            for(std::string line;std::getline(rows,line);) {
                if(line.find_first_not_of(" \t\r")==line.npos) continue;
                const auto row=json(line);
                auto id=field(row["installationId"]);
                if(!id.empty()) latest.erase(id);
                if(_wcsicmp(field(row["launchExecutable"]).c_str(),game_name)) continue;
                require(!id.empty(),"Missing installation ID.");
                seen=true;
                auto folder=local(field(row["dir"]));
                listed|=matches(folder);
                if(!folder.empty() && row["complete"].isBool() && row["complete"].asBool() &&
                   !_wcsicmp(field(row["platform"]).c_str(),L"Windows")) latest.emplace(id,folder);
            }
        } catch(const std::exception&) {throw Failure("Epic journal unreadable. Let the launcher finish and retry.");}
        for(auto& [id,folder]:latest) locations.push_back(folder);
    }
    if(!selected.empty() && !listed) locations={selected};
    else if(!seen) {
        require(!index.empty() && fs::exists(index),"Epic installation list missing. Finish installing or browse to the game.");
        const auto data=document(index);
        for(const auto& entry:data["InstallationList"]) locations.push_back(local(field(entry["InstallLocation"])));
    }
    Path result;
    for(const auto& dir:locations) {
        if(dir.empty() || (!selected.empty() && !matches(dir)) || !regular(dir/game_name)) continue;
        require(result.empty(),"Multiple Epic installations. Browse to the one to use.");
        require(!(GetFileAttributesW(dir.c_str())&FILE_ATTRIBUTE_REPARSE_POINT),"Epic directory is a link.");
        result=dir;
    }
    require(!result.empty(),"No complete Epic installation found. Wait for installation to finish.");
    for(auto name:{game_name,L"BigFile_PC.dat",L"BigFile_PC.idx"}) needed(result/name);
    for(const auto& file:fs::directory_iterator(result)) {
        auto name=file.path().filename().wstring();
        if(name.size()==14 && !_wcsnicmp(name.c_str(),L"BigFile_PC.d",12) &&
           (!_wcsicmp(name.c_str()+12,L"ep") || name.find_first_not_of(L"0123456789",12)==name.npos)) needed(file.path());
    }
    return result/game_name;
}
static Path location(const wchar_t* var,const Path& suffix) {
    auto root=Path(variable(var));
    return root.is_absolute() ? root/suffix : Path{};
}
Path game_path(const desktop::Installation& install) {
    if(install.epic) return find_epic(location(L"ProgramData",L"Epic/UnrealEngineLauncher/LauncherInstalled.dat"),
        location(L"LOCALAPPDATA",L"com.epicgames.eglv2/installations.jsonl"),install.dir);
    Path dir=install.dir.empty() ? Path(variable(L"DETROITVR_GAME_DIR")) : install.dir;
    if(dir.empty()) return find_steam({steam_root(),registry(HKEY_LOCAL_MACHINE,
        L"SOFTWARE\\WOW6432Node\\Valve\\Steam",L"InstallPath"),location(L"ProgramFiles(x86)",L"Steam")});
    dir=local(dir);
    require(!dir.empty(),"Select a local Steam game folder.");
    require(!fs::exists(dir/L".egstore"),"The Steam path points to Epic. Choose Epic instead.");
    return dir/game_name;
}
std::string identify(const Path& exe) {
    require(!local(exe.parent_path()).empty() && regular(exe) && fs::file_size(exe)<=128ull*1024*1024,
            "Choose the original local DetroitBecomeHuman.exe.");
    const auto hash=digest(exe);
    if(hash==kQuanticVerifiedSteamHash) return "Steam";
    if(hash==stock_layout::epic_digest) return "Epic";
    throw Failure("Unsupported Detroit executable. Verify the game's original files.");
}
void check_game(const Path& exe,bool epic,bool flat) {
    if(epic) {
        if(!flat) require(regular(exe.parent_path()/L"GraphicOptions.JSON"),"Run Epic flat first. Finish shader compilation, set graphics, then exit.");
        needed(exe.parent_path()/L"BigFile_PC.dep");
        for(int n=1;n<=26;++n) needed(exe.parent_path()/(Wide(L"BigFile_PC.d")+(n<10 ? L"0" : L"")+std::to_wstring(n)));
    }
    require(identify(exe)==(epic ? "Epic" : "Steam"),"The selected edition does not match this executable.");
}
void check_package(const Path& root) {
    const auto layers=root/L"layers";
    const auto layer=document(layers/L"DetroitVRLayer.json")["layer"];
    require(layer["name"]=="VK_LAYER_DETROIT_VR" && layer["library_path"]==".\\DetroitVRLayer.dll",
            "Invalid DetroitVR layer manifest. Extract the complete package.");
    for(const auto& f:{root/L"detroitvr.toml",layers/L"DetroitVRLayer.dll",layers/L"openxr_loader.dll",root/helper_name}) needed(f);
    require(digest(root/L"detroitvr.toml")==DETROITVR_PROFILE_SHA256,"Unexpected base profile. Extract the complete matching package.");
}

void check_manifest(const Path& file,int runtime) {
    require(file.is_absolute() && fs::is_regular_file(file),"Missing OpenXR runtime manifest.");
    const bool sim=!_wcsicmp(file.filename().c_str(),L"openxr_simulator.json");
    require(sim==(runtime==3) && (!sim || file.filename()==L"openxr_simulator.json"),
            "Use the exact openxr_simulator.json manifest only in Simulator mode.");
    if(runtime==2) {
        wchar_t system[MAX_PATH]{};
        const auto n=GetSystemDirectoryW(system,MAX_PATH);
        require(n && n<MAX_PATH && !_wcsicmp(file.c_str(),(Path(system)/L"MixedRealityRuntime.json").make_preferred().c_str()),
                "WMR is not active. Select System OpenXR for a different runtime.");
    }
    const auto provider=document(file)["runtime"];
    Path library(field(provider["library_path"]));
    require(!library.empty(),"Missing OpenXR runtime library path.");
    if(runtime==1) require(provider["VALVE_runtime_is_steamvr"]==true &&
        !_wcsicmp(library.make_preferred().c_str(),L"bin\\vrclient_x64.dll"),"Invalid SteamVR runtime.");
    if(library.is_relative()) library=file.parent_path()/library;
    require(fs::is_regular_file(library),"Missing OpenXR runtime library: "+utf8(library.native()));
}
Path runtime_manifest(const Request& req) {
    Path manifest;
    if(req.simulator()) {
        manifest=req.simulator_manifest.empty() ? Path(variable(L"DETROITVR_SIMULATOR_MANIFEST")) : req.simulator_manifest;
        require(!manifest.empty(),"Set DETROITVR_SIMULATOR_MANIFEST to openxr_simulator.json.");
        manifest=fs::absolute(manifest);
    } else if(req.options.runtime==1) {
        const auto file=location(L"LOCALAPPDATA",L"openvr/openvrpaths.vrpath");
        std::vector<Path> roots;
        if(regular(file)) {
            const auto registration=document(file);
            for(const auto& row:registration["runtime"]) roots.emplace_back(field(row));
        }
        const auto steam=steam_root();
        if(!steam.empty()) roots.push_back(steam/L"steamapps/common/SteamVR");
        for(auto& dir:roots) {
            if(!dir.is_absolute()) continue;
            auto candidate=dir/L"steamxr_win64.json";
            try {check_manifest(candidate,1);return candidate.make_preferred();}
            catch(const std::exception&) {}
        }
        throw Failure("SteamVR OpenXR manifest not found. Install and start SteamVR once.");
    } else {
        manifest=registry(HKEY_LOCAL_MACHINE,L"SOFTWARE\\Khronos\\OpenXR\\1",L"ActiveRuntime");
        require(!manifest.empty(),"No active 64-bit PC OpenXR runtime. Select one in your VR software.");
    }
    manifest.make_preferred();
    check_manifest(manifest,req.options.runtime);
    return manifest;
}
} // namespace detroitvr::session
