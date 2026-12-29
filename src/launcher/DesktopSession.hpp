#pragma once
#include "LauncherModel.hpp"

#include <windows.h>
#include <commdlg.h>
#include <shellapi.h>
#include <tlhelp32.h>

namespace detroitvr::desktop {
inline bool process_running(const wchar_t* name,bool unknown) {
    auto snap=CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS,0);
    if(snap==INVALID_HANDLE_VALUE) return unknown;
    PROCESSENTRY32W p{sizeof(p)};
    bool active=false;
    if(!Process32FirstW(snap,&p)) active=unknown;
    else do {
        if(!_wcsicmp(p.szExeFile,name)) {active=true;break;}
    } while(Process32NextW(snap,&p));
    CloseHandle(snap);
    return active;
}
inline bool game_open() {return process_running(L"DetroitBecomeHuman.exe",true);}

inline fs::path choose_file(HWND owner,bool save,bool sim=false,bool game=false) {
    wchar_t path[4096]{};
    OPENFILENAMEW f{sizeof f};
    f.hwndOwner=owner;
    f.lpstrFile=path;
    f.nMaxFile=DWORD(std::size(path));
    f.lpstrFilter=game ? L"Detroit: Become Human\0DetroitBecomeHuman.exe\0" :
        sim ? L"OpenXR Simulator\0openxr_simulator.json\0" :
        L"DetroitVR preferences\0*.ini\0";
    f.lpstrDefExt=game ? L"exe" : sim ? L"json" : L"ini";
    f.Flags=OFN_NOCHANGEDIR|OFN_PATHMUSTEXIST|OFN_EXPLORER|
        (save ? OFN_OVERWRITEPROMPT : OFN_FILEMUSTEXIST);
    if(save ? GetSaveFileNameW(&f) : GetOpenFileNameW(&f)) return path;
    return {};
}

struct Session {
    HWND window{};
    fs::path root;
    Installation install{};
    fs::path pending_directory;
    bool select_required{};
    Options choice{};
    Profile profile{};
    Report report{};
    std::wstring id;
    std::string status,output;
    bool error{},launch_pending{},playing{},hdr_blocked{};
    Preflight checks{};
    Task task{};
    HANDLE process{},reader{};
    ULONGLONG refresh_at{};
    DWORD session_id{};
    fs::path last_good() const {
        auto tag=std::wstring(install.epic ? L"Last-Epic-" : L"Last-Steam-");
        return root/(tag+std::to_wstring(choice.runtime)+L"-"+id+L".ini");
    }
    void restore_last() {
        bool valid=false;
        const auto saved=Options::read(last_good(),&valid);
        if(!valid || saved.runtime!=choice.runtime) {note("No verified launch saved for this headset yet.",true);return;}
        choice=saved;checks.files=false;
        note("Loaded last successful graphics. Review and Save to apply.");
    }
    ~Session() {
        if(process) CloseHandle(process);
        if(reader) CloseHandle(reader);
    }
    void note(std::string message,bool failure=false) {
        status=std::move(message);
        error=failure;
    }
    void reset() {
        checks={};
        task=Task::Check;
        choice.multiview=false;
        choice.temporary_sdr=hdr_blocked=false;
        id.clear();
        output.clear();
        profile.load(root,choice,{},install.epic);
        note(choice.portable() ? "Detect your headset to edit its profile." :
            "Check the installation before launching.");
        if(!choice.portable() && !profile.writable) note("Unreadable preferences. Original file protected.",true);
    }
    fs::path desktop_file() const {return root/(install.epic ? L"Desktop-Epic.ini" : L"Desktop.ini");}
    void select_install(Installation next) {
        install=std::move(next);
        select_required=false;
        pending_directory.clear();
        std::error_code ec;
        choice=install.epic && !fs::exists(desktop_file(),ec) && !ec ? Options{2,1} : Options::read(desktop_file());
        reset();
        report.refresh(root/L"runs",install.epic);
    }
    void restore() {
        if(auto saved=Installation::read(root/L"Installation.ini")) select_install(*saved);
        else {
            select_required=true;
            note("Unreadable Installation.ini. Select the game again before launching.",true);
        }
    }
    void browse() {
        const auto path=choose_file(window,false,false,true);
        if(path.empty()) return;
        select_required=true;
        checks={};
        if(_wcsicmp(path.filename().c_str(),L"DetroitBecomeHuman.exe") ||
            !Installation{false,path.parent_path()}.valid()) {
            note("Choose DetroitBecomeHuman.exe on a local drive.",true);
            return;
        }
        pending_directory=path.parent_path();
        start(Task::Identify);
    }
    void open(const fs::path& file) {
        if(INT_PTR(ShellExecuteW(window,L"open",file.c_str(),nullptr,nullptr,SW_SHOWNORMAL))<=32)
            note("Windows could not open this location.",true);
    }
    bool save() {
        if(select_required) {note("Choose a game installation first.",true);return false;}
        if(process || game_open()) {note("Close Detroit before changing its profile.",true);return false;}
        if(profile.dirty() && !profile.save()) {
            note("Profile changed or is read-only. Reload before saving.",true);
            return false;
        }
        if(!choice.save(desktop_file()) || !install.save(root/L"Installation.ini")) {
            note("Could not save launch settings. Use a writable folder.",true);return false;
        }
        note("Launch settings saved.");
        return true;
    }
    void exchange(bool exporting) {
        const auto path=choose_file(window,exporting);
        if(path.empty()) return;
        if(exporting) {
            std::error_code ec;
            if(!profile.value.valid() || path.extension()!=L".ini" ||
               (fs::equivalent(path.parent_path(),root,ec) &&
                (_wcsnicmp(path.filename().c_str(),L"Preferences-",12)==0 ||
                 !_wcsicmp(path.filename().c_str(),L"Desktop.ini") || !_wcsicmp(path.filename().c_str(),L"Desktop-Epic.ini") ||
                 !_wcsicmp(path.filename().c_str(),L"Installation.ini")))) {
                note("Export to a separate .ini backup, not a live profile.",true);return;
            }
            if(!preferences::save(path,profile.value)) note("Profile export failed.",true);
            else note("Profile exported.");
        } else {
            if(auto p=preferences::load(path)) {
                profile.value=*p;
                note("Imported for review. Save to apply.");
            } else note("Invalid profile. No changes made.",true);
        }
    }

    // Use -File and a single quoted, validated local directory. No shell,
    // registry edits or execution policy change. The script rechecks the EXE.
    void start(Task request,bool then_launch=false) {
        if(process || game_open()) {note("Close Detroit before running checks or launching.",true);return;}
        if(select_required && request!=Task::Identify && request!=Task::EpicInventory && request!=Task::Find) {
            note("Choose a game installation first.",true);return;
        }
        if(request==Task::Launch) {
            const auto step=checks.next(choice.portable());
            if(step!=Task::Launch) {start(step,true);return;}
        }
        if((request==Task::Launch || request==Task::FlatEpic) && !choice.start_client &&
           !process_running(install.epic ? L"EpicGamesLauncher.exe" : L"steam.exe",false)) {
            note(install.epic ? "Open Epic Games Launcher or select Start client on launch." :
                                "Open Steam or select Start client on launch.",true);
            return;
        }
        const auto args=choice.args(request,id,request==Task::Identify ? Installation{false,pending_directory} : install);
        if(args.empty()) {note("Select the game and headset again.",true);return;}
        if(request==Task::Launch && !save()) return;
        checks.record(request,false);
        if(request!=Task::Launch) output.clear();
        launch_pending=then_launch && (request==Task::Check || request==Task::Detect);
        wchar_t system[MAX_PATH]{};
        if(!GetSystemDirectoryW(system,MAX_PATH)) {note("Cannot locate Windows PowerShell.",true);return;}
        const auto ps=(fs::path(system)/L"WindowsPowerShell/v1.0/powershell.exe").wstring();
        auto cmd=L"\""+ps+L"\" -NoLogo -NoProfile -File \""+(root/L"Launch.ps1").wstring()+L"\""+args;
        STARTUPINFOW si{sizeof si};
        PROCESS_INFORMATION pi{};
        const bool probe=request!=Task::Launch;
        HANDLE writer{},empty{};
        if(probe) {
            SECURITY_ATTRIBUTES sa{sizeof sa,nullptr,TRUE};
            if(!CreatePipe(&reader,&writer,&sa,0) || !SetHandleInformation(reader,HANDLE_FLAG_INHERIT,0)) {
                if(reader) CloseHandle(reader);
                reader=nullptr;
                if(writer) CloseHandle(writer);
                note("Could not create check output pipe.",true);return;
            }
            empty=CreateFileW(L"NUL",GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_WRITE,&sa,OPEN_EXISTING,0,nullptr);
            si.dwFlags=STARTF_USESTDHANDLES;
            si.hStdInput=empty;
            si.hStdOutput=si.hStdError=writer;
        }
        const bool ok=CreateProcessW(ps.c_str(),cmd.data(),nullptr,nullptr,probe,
            probe ? CREATE_NO_WINDOW : CREATE_NEW_CONSOLE,nullptr,root.c_str(),&si,&pi);
        if(writer) CloseHandle(writer);
        if(empty && empty!=INVALID_HANDLE_VALUE) CloseHandle(empty);
        if(!ok) {
            if(reader) CloseHandle(reader);
            reader=nullptr;
            note("Unable to start Windows PowerShell. Check the package.",true);return;
        }
        CloseHandle(pi.hThread);
        session_id=pi.dwProcessId;
        task=request;
        process=pi.hProcess;
        if(!probe) { choice.multiview=choice.temporary_sdr=false; choice.motion_menu=choice.motion_play=false; }
        note(request==Task::Identify ? "Identifying the selected edition..." :
             request==Task::FlatEpic ? "Checking Epic before starting without VR..." :
             request==Task::EpicInventory ? "Checking Epic files only. No game will start." :
             request==Task::Detect ? "Detecting the OpenXR headset..." :
             probe ? "Checking the selected game and runtime..." : "Session console open. Exit Detroit before switching modes.");
        if(!probe) ShowWindow(window,SW_MINIMIZE);
    }
    void poll() {
        const auto now=GetTickCount64();
        if(now>=refresh_at) {
            playing=game_open();
            refresh_at=now+2000;
        }
        if(!process) return;
        const bool finished=WaitForSingleObject(process,0)==WAIT_OBJECT_0;
        if(reader) {
            DWORD available{},read{};
            char bytes[2048];
            while(PeekNamedPipe(reader,nullptr,0,nullptr,&available,nullptr) && available &&
                  ReadFile(reader,bytes,std::min<DWORD>(sizeof bytes,available),&read,nullptr) && read) {
                if(output.size()<32768) output.append(bytes,read);
            }
        }
        if(!finished) return;
        DWORD result{};
        if(!GetExitCodeProcess(process,&result)) result=1;
        CloseHandle(process);
        process=nullptr;
        if(reader) {CloseHandle(reader);reader=nullptr;}
        if(task==Task::Check || task==Task::Launch) {
            hdr_blocked=result==hdr_blocked_exit;
            if(hdr_blocked) {
                if(task==Task::Launch) ShowWindow(window,SW_RESTORE);
                note("Detroit HDR is on. Turn it off in-game or select Graphics > Use SDR for this launch.",true);
                return;
            }
        }
        if(task==Task::Launch) {
            report.refresh(root/L"runs",install.epic);
            const bool current=report.log.parent_path().filename().wstring().ends_with(L"-"+std::to_wstring(session_id));
            playing=game_open();
            if(!playing) profile.load(root,choice,id,install.epic);
            ShowWindow(window,SW_RESTORE);
            if(result==restore_failed_exit) {
                note("Check graphics before playing again. See GraphicOptions.before.json in the session folder.",true);
                return;
            }
            if(current && report.output.packed_10bit()) {
                note("Detroit ended on unsupported 10-bit output. Check HDR in Detroit and see Diagnostics.",true);
                return;
            }
            if(current && !result && !report.samples.empty()) choice.save(last_good());
            note(result ? "Session stopped with an error. See Diagnostics or run the .cmd." : "Session finished.",result!=0);
            return;
        }
        auto detected=profile_id(output);
        if(result || (task==Task::Detect && detected.empty())) {
            if(launch_script_block(output)!=ScriptBlock::None) {
                note("PowerShell blocked Launch.ps1 before the check ran. See Diagnostics.",true);return;
            }
            note("Check failed. See Diagnostics for the original message.",true);return;
        }
        if(task==Task::Find) {
            const auto match=[&](std::string_view expected) {
                return output.starts_with(expected) && output.find_first_not_of("\r\n",expected.size())==output.npos;
            };
            if(match("DVR_INSTALLS=1") || match("DVR_INSTALLS=2")) {
                select_install({output[13]=='2',{}});
                note(install.epic ? "Epic detected. Check files to verify readiness." :
                                    "Steam detected. Check files to verify readiness.");
            } else if(match("DVR_INSTALLS=3")) note("Both editions detected. Choose your edition above.");
            else note("No verified automatic match. Browse to DetroitBecomeHuman.exe.",true);
            return;
        }
        if(task==Task::FlatEpic) {
            playing=game_open();
            note("Epic flat launch requested. Close Detroit before launching VR.");
            return;
        }
        if(task==Task::Identify) {
            auto result_line=output;
            while(!result_line.empty() && (result_line.back()=='\r' || result_line.back()=='\n')) result_line.pop_back();
            if(result_line!="DVR_STORE=Epic" && result_line!="DVR_STORE=Steam") {
                note("Could not identify this copy. Select the original executable.",true);return;
            }
            select_install({result_line=="DVR_STORE=Epic",pending_directory});
            note(install.epic ? "Epic build identified. Check files before launching." :
                                "Steam build identified. Check files before launching.");
            return;
        }
        if(task==Task::Detect && (detected!=id || !profile.dirty())) {
            if(profile.dirty()) {
                note("Headset changed. Export or discard your edits, then detect again.",true);return;
            }
            id=detected;
            profile.load(root,choice,id,install.epic);
        }
        checks.record(task,true);
        if(task==Task::EpicInventory) {
            note("Epic inventory complete. See the profile match below. No game started.");
            return;
        }
        note(task==Task::Detect ? "Headset detected. Launch will recheck this profile." :
             choice.portable() && !checks.headset ? "Game files verified. Detect the headset before editing." :
             install.epic ? "Epic build and launch setup verified. No game started." :
             "Steam files and runtime verified. No headset session started.");
        if(!profile.file.empty() && !profile.writable) note("Invalid preferences protected. Using defaults.",true);
        if(launch_pending) start(Task::Launch);
    }
};
} // namespace detroitvr::desktop
