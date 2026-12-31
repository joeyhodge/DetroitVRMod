#include "Session.hpp"
#include "ProcessStatus.hpp"
#include "common/QuanticExecutableIdentity.hpp"
#include "common/QuanticGraphicsLayout.hpp"
#include <conio.h>
#include <shellapi.h>
#include <cmath>
#include <iostream>
#include <format>

namespace detroitvr::session {
namespace {
Handle spawn(const Path& exe,Wide args,const Environment& vars,STARTUPINFOW* capture=nullptr) {
    Wide command=L"\""+exe.wstring()+L"\""+args;
    auto block=environment_block(vars);
    PROCESS_INFORMATION pi{};
    STARTUPINFOW normal{sizeof normal};
    if(!CreateProcessW(exe.c_str(),command.data(),nullptr,nullptr,capture!=nullptr,
        CREATE_UNICODE_ENVIRONMENT|(capture ? CREATE_NO_WINDOW : 0),block.data(),
        exe.parent_path().c_str(),capture ? capture : &normal,&pi)) {
        const auto code=GetLastError();
        throw Failure(std::format("Could not start {} (Windows error {}).",utf8(exe.filename().native()),code));
    }
    CloseHandle(pi.hThread);
    return Handle(pi.hProcess);
}
struct Pipe {
    Handle reader,writer;
    std::string bytes;
    explicit Pipe(SECURITY_ATTRIBUTES& sa) {
        require(CreatePipe(&reader.value,&writer.value,&sa,0) && SetHandleInformation(reader.value,HANDLE_FLAG_INHERIT,0),
                "Cannot create the preflight output pipe.");
    }
    void drain() {
        DWORD available{},n{};
        char buffer[4096];
        // Snapshot available bytes to keep a timeout even with a chatty runtime.
        if(!PeekNamedPipe(reader.value,nullptr,0,nullptr,&available,nullptr)) return;
        while(available && ReadFile(reader.value,buffer,std::min<DWORD>(sizeof buffer,available),&n,nullptr) && n) {
            require(bytes.size()+n<=65536,"Preflight produced too much output.");
            bytes.append(buffer,n);
            available-=n;
        }
    }
};

void ensure_client(const Request& req) {
    const bool epic=req.install.epic;
    const auto client=epic ? L"EpicGamesLauncher.exe" : L"steam.exe";
    require(!desktop::game_open(),"Close the existing Detroit session first.");
    if(desktop::process_running(client,false)) return;
    if(req.options.start_client) {
        std::cout<<"Opening the store client. Complete sign-in there if necessary."<<std::endl;
        const auto uri=epic ? L"com.epicgames.launcher://" : L"steam://open/main";
        require(INT_PTR(ShellExecuteW(nullptr,L"open",uri,nullptr,nullptr,SW_SHOW))>32,"Open your store client manually and retry.");
        for(unsigned n=1;n<=30;++n) {
            Sleep(1000);
            require(!desktop::game_open(),"Detroit is already running. No second launch.");
            if(n>=5 && desktop::process_running(client,false)) return;
        }
    }
    throw Failure(epic ? "Start the Epic Games Launcher, sign in and retry." : "Start Steam, sign in and retry.");
}
Path make_run(const Path& root,const Request& req) {
    SYSTEMTIME t{};
    GetLocalTime(&t);
    const auto folder=std::format(L"{}-{}-{:04}{:02}{:02}-{:02}{:02}{:02}-{:03}-{}",req.label(),
        widen(desktop::modes[req.options.stereo]),t.wYear,t.wMonth,t.wDay,t.wHour,t.wMinute,t.wSecond,
        t.wMilliseconds,GetCurrentProcessId());
    const auto runs=root/L"runs",run=runs/folder;
    fs::create_directories(runs);
    require(!(GetFileAttributesW(runs.c_str())&FILE_ATTRIBUTE_REPARSE_POINT) && fs::create_directory(run),
            "Cannot create the session directory. Extract into a writable folder.");
    if(req.simulator()) {
        const auto data=run/L"OpenXR-Simulator";
        require(fs::create_directory(data),"Simulator directory already exists.");
        if(req.g2) write_new(data/L"settings.json",R"({"render_width":2472,"render_height":2416})");
    }
    return run;
}
bool stop_pressed() {
    DWORD mode{};
    if(!GetConsoleMode(GetStdHandle(STD_INPUT_HANDLE),&mode) || !_kbhit()) return false;
    auto key=_getch();
    return key=='s' || key=='S';
}
void supervise(const Request& req,HANDLE process,const Path& run,const Path& folder,FILETIME start) {
    Monitor monitor(req);
    const auto log=run/L"detroitvr.log",stop=run/L"OpenXR-Simulator"/L"stop-stock-xr.request";
    bool stopping=false,warned=false;
    const auto began=GetTickCount64();
    for(;;) {
        const DWORD wait=WaitForSingleObject(process,750);
        require(wait==WAIT_OBJECT_0 || wait==WAIT_TIMEOUT,"Could not wait for Detroit.");
        monitor.drain(log,wait==WAIT_OBJECT_0);
        if(wait==WAIT_OBJECT_0) break;
        const auto elapsed=GetTickCount64()-began;
        if(req.simulator() && !stopping && !monitor.stopped()) {
            std::error_code ec;
            bool requested=fs::exists(stop,ec);
            if(!requested && ((req.seconds && elapsed>=req.seconds*1000ull) || stop_pressed())) {
                Handle file(CreateFileW(stop.c_str(),GENERIC_WRITE,FILE_SHARE_READ,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr));
                requested=bool(file) || GetLastError()==ERROR_FILE_EXISTS;
                if(!requested) std::cerr<<"Cannot create the simulator stop request.\n";
            }
            if(requested) {
                stopping=true;
                std::cout<<"Simulator stop requested. Waiting for DetroitVR..."<<std::endl;
            }
        }
        if(!monitor.confirmed() && !warned && elapsed>=90000) {
            warned=true;
            std::cerr<<"Runtime not yet confirmed. Do not launch a second copy.\n";
        }
    }
    DWORD status{};
    require(GetExitCodeProcess(process,&status)!=0,"Cannot get the Detroit exit status.");
    monitor.check_exit(status,folder,start);
}
} // namespace

std::string probe(const Path& helper,const Environment& vars,bool steamvr,bool output_only) {
    SECURITY_ATTRIBUTES sa{sizeof sa,nullptr,TRUE};
    Pipe out(sa),err(sa);
    Handle empty(CreateFileW(L"NUL",GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_WRITE,&sa,OPEN_EXISTING,0,nullptr));
    require(bool(empty),"Cannot initialize preflight input.");
    STARTUPINFOW si{sizeof si};
    si.dwFlags=STARTF_USESTDHANDLES;
    si.hStdInput=empty.value;
    si.hStdOutput=out.writer.value;
    si.hStdError=err.writer.value;
    auto child=spawn(helper,output_only ? L" --check-native-output" : steamvr ? L" --steamvr" : L"",vars,&si);
    out.writer.close();err.writer.close();empty.close();
    const auto start=GetTickCount64();
    try {
        for(;;) {
            const auto wait=WaitForSingleObject(child.value,20);
            out.drain(); err.drain();
            if(wait==WAIT_OBJECT_0) break;
            require(wait==WAIT_TIMEOUT && GetTickCount64()-start<45000,"Preflight timed out. No game started.");
        }
    } catch(...) {
        // The isolated helper is ours. Never terminate the game or the runtime.
        TerminateProcess(child.value,1);
        WaitForSingleObject(child.value,3000);
        throw;
    }
    DWORD code{};
    require(GetExitCodeProcess(child.value,&code) && !code,
        std::string(output_only ? "Vulkan scaling unavailable. Select Desktop output. " : "OpenXR preflight failed. ")+err.bytes);
    // The probe writes CRLF. Streaming it through another Windows text-mode
    // stdout unchanged would send CR CR LF and break the GUI profile parser.
    for(size_t at=0;(at=out.bytes.find("\r\n",at))!=std::string::npos;++at) out.bytes.erase(at,1);
    if(!output_only) require(!desktop::profile_id(out.bytes).empty(),"Missing or invalid headset profile. Detect the headset again.");
    return out.bytes;
}

// Called only after the executable, profile, runtime and client checks. The
// test target calls this with an inert child to exercise the actual Win32
// lifetime and rollback code without a store client, game or VR session.
void run_session(const Request& req,const Path& exe,const Environment& vars,const GraphicsPlan& plan,const Path& run,
                 Handle verified_image) {
    std::cout<<"Log: "<<utf8((run/L"detroitvr.log").native())<<"\n"
             <<"Insert: settings. F7 then F10: headset. F8: framing. Ctrl+Alt+R: recenter.\n"
             <<(req.simulator() ? "Press S here to stop the simulator. Wait for confirmation, then quit Detroit." :
                                   "Check the runtime preview before wearing the headset. Stop if the image flashes.")<<std::endl;
    plan.apply(run);
    std::exception_ptr failure;
    try {
        FILETIME start{};
        GetSystemTimeAsFileTime(&start);
        auto child=spawn(exe,L"",vars);
        verified_image.close();
        try {
            supervise(req,child.value,run,exe.parent_path(),start);
        } catch(...) {
            // A diagnostics error must not abandon the temporary settings
            // transaction while Detroit is still using the file.
            if(plan.edits() && WaitForSingleObject(child.value,0)==WAIT_TIMEOUT) {
                std::cerr<<"Monitor stopped. Waiting for Detroit to exit before restoring graphics.\n";
                WaitForSingleObject(child.value,INFINITE);
            }
            throw;
        }
    } catch(...) { failure=std::current_exception(); }
    if(plan.edits()) {
        try {
            require(!desktop::game_open(),"Detroit is still running. Check settings after closing it.");
            plan.restore();
        } catch(const std::exception& e) {
            if(failure) {
                try {std::rethrow_exception(failure);} catch(const std::exception& earlier) {std::cerr<<earlier.what()<<'\n';}
            }
            throw Failure(std::format("Could not restore graphics: {} Backup: {}",e.what(),
                          utf8((run/L"GraphicOptions.before.json").native())),desktop::restore_failed_exit);
        }
    }
    if(failure) std::rethrow_exception(failure);
}

int execute(const Request& input,const Path& root) {
    Request req=input;
    auto& o=req.options;
    const bool epic=req.install.epic,flat=req.task==Task::FlatEpic;
    if(req.task==Task::Find) {
        int result=0;
        for(bool edition:{false,true}) {
            try {
                if(identify(game_path({edition,{}}))==(edition ? "Epic" : "Steam")) result+=edition ? 2 : 1;
            } catch(const std::exception&) {} // Discovery is best effort. Explicit checks give the precise error.
        }
        std::cout<<"DVR_INSTALLS="<<result<<'\n';
        return 0;
    }
    if(req.task==Task::Identify) {
        const auto store=identify(req.install.dir/game_name);
        std::cout<<"DVR_STORE="<<store<<'\n';
        return 0;
    }
    Path exe;
    GraphicsPlan plan;
    if(req.task!=Task::Detect) {
        exe=game_path(req.install);
        if(req.task==Task::EpicInventory) {
            const auto sha=digest(exe);
            std::cout<<"Epic game files found. Executable SHA-256: "<<sha<<'\n'
                     <<"Matches Steam bytes: "<<(sha==kQuanticVerifiedSteamHash ? "yes" : "no")<<'\n'
                     <<"Matches Epic rendering profile: "<<(sha==stock_layout::epic_digest ? "yes" : "no")<<'\n'
                     <<"File inventory only. No game or headset started.\n";
            return 0;
        }
        check_game(exe,epic,flat);
        std::cout<<(epic ? "Epic: " : "Steam: ")<<utf8(exe.native())<<'\n';
        if(!flat) {
            plan=graphics(exe.parent_path()/L"GraphicOptions.JSON",o);
            std::cout<<(plan.sdr ? "Detroit HDR: off for one launch only.\n" :
                        plan.hdr ? "Detroit HDR: off.\n" : "No saved HDR setting. Verify HDR is off in Detroit.\n");
            if(o.scene) std::cout<<"Scene scale: "<<desktop::sceneScales[o.scene]<<"% at launch only.\n";
        }
    }
    Path manifest;
    Wide profile;
    if(!flat) {
        check_package(root);
        manifest=runtime_manifest(req);
        std::cout<<"OpenXR: "<<utf8(manifest.native())<<'\n';
        if(o.output || (o.multiview && !req.simulator()))
            require(plan.scale==1.,"Set resolution scaling in Detroit to 100% for this Native output or headset multiview.");
        if(o.output) std::cout<<probe(root/helper_name,child_environment(req,manifest),false,true);
        if(req.task==Task::Check) {
            std::cout<<"Files and launch setup checked. No headset session or game started.\n";
            return 0;
        }
        while(req.ask && req.task==Task::Launch) {
            std::cout<<"1 Native (two tiles)  2 Synced (sequential)  3 AFR (alternating)  4 Mono (tracked)  Q Cancel\nChoose: "<<std::flush;
            std::string answer;
            if(!std::getline(std::cin,answer) || answer=="Q" || answer=="q") return 0;
            constexpr int indices[]{1,0,2,3};
            if(answer.size()!=1 || answer[0]<'1' || answer[0]>'4') continue;
            o.stereo=indices[answer[0]-'1'];
            req.ask=false;
        }
        if(o.portable()) {
            const auto report=probe(root/helper_name,child_environment(req,manifest),o.runtime==1,false);
            profile=desktop::profile_id(report);
            std::cout<<report;
            require(req.expected.empty() || req.expected==profile,"Headset changed. Detect the headset again.");
        }
        if(req.task==Task::Detect) {
            std::cout<<"Headset detected. No game or headset session started.\n";
            return 0;
        }
    }
    require(flat || req.task==Task::Launch,"Unexpected session operation.");
    ensure_client(req);
    Handle guard(CreateMutexW(nullptr,FALSE,L"Local\\DetroitVR-GraphicsSession"));
    const DWORD cause=GetLastError();
    require(guard && cause!=ERROR_ALREADY_EXISTS,"Another DetroitVR session is active. Wait for it to finish restoring settings.");
    require(!desktop::game_open(),"Detroit is already running. No second launch.");
    if(epic) require(game_path(req.install)==exe,"Epic installation changed during setup. Check it again.");
    // Pin the checked executable until CreateProcess has consumed it.
    Handle image(CreateFileW(exe.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr));
    require(bool(image),"Cannot lock the game image for verification.");
    check_game(exe,epic,flat);
    auto vars=child_environment(req,manifest);
    if(flat) {
        auto child=spawn(exe,L"",vars);
        return 0;
    }
    require(runtime_manifest(req)==manifest,"OpenXR runtime changed during setup. Retry.");
    const auto run=make_run(root,req);
    configure_game(vars,req,root,run,manifest,profile,int(std::lround(plan.scale.value_or(1.)*100)));
    std::cout<<"DetroitVR / "<<utf8(req.label())<<" / "<<desktop::modes[o.stereo]<<'\n';
    run_session(req,exe,vars,plan,run,std::move(image));
    return 0;
}
} // namespace detroitvr::session
