#pragma once
#include "LauncherModel.hpp"

#include <windows.h>
#include <commdlg.h>
#include <shellapi.h>
#include <tlhelp32.h>

namespace detroitvr::desktop {
inline bool game_open() {
    auto snap=CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS,0);
    if(snap==INVALID_HANDLE_VALUE) return true;
    PROCESSENTRY32W p{sizeof(p)};
    bool active=false;
    if(!Process32FirstW(snap,&p)) active=true;
    else do {
        if(!_wcsicmp(p.szExeFile,L"DetroitBecomeHuman.exe")) {active=true;break;}
    } while(Process32NextW(snap,&p));
    CloseHandle(snap);
    return active;
}

inline fs::path choose_file(HWND owner,bool save,bool sim=false) {
    wchar_t path[4096]{};
    OPENFILENAMEW f{sizeof f};
    f.hwndOwner=owner;
    f.lpstrFile=path;
    f.nMaxFile=DWORD(std::size(path));
    f.lpstrFilter=sim ? L"OpenXR Simulator\0openxr_simulator.json\0" :
        L"DetroitVR preferences\0*.ini\0";
    f.lpstrDefExt=sim ? L"json" : L"ini";
    f.Flags=OFN_NOCHANGEDIR|OFN_PATHMUSTEXIST|OFN_EXPLORER|
        (save ? OFN_OVERWRITEPROMPT : OFN_FILEMUSTEXIST);
    if(save ? GetSaveFileNameW(&f) : GetOpenFileNameW(&f)) return path;
    return {};
}

struct Session {
    HWND window{};
    fs::path root;
    Options choice{};
    Profile profile{};
    Report report{};
    std::wstring id;
    std::string status,output;
    bool error{},checked{},launch_pending{},playing{};
    Task task{};
    HANDLE process{},reader{};
    ULONGLONG refresh_at{};
    ~Session() {
        if(process) CloseHandle(process);
        if(reader) CloseHandle(reader);
    }
    void note(std::string message,bool failure=false) {
        status=std::move(message);
        error=failure;
    }
    void reset() {
        checked=false;
        choice.multiview=false;
        id.clear();
        output.clear();
        profile.load(root,choice);
        note(choice.portable() ? "Detect your headset to edit its profile." :
            "Check the installation before launching.");
        if(!choice.portable() && !profile.writable) note("Unreadable preferences. Original file protected.",true);
    }
    void open(const fs::path& file) {
        if(INT_PTR(ShellExecuteW(window,L"open",file.c_str(),nullptr,nullptr,SW_SHOWNORMAL))<=32)
            note("Windows could not open this location.",true);
    }
    bool save() {
        if(process || game_open()) {note("Close Detroit before changing its profile.",true);return false;}
        if(profile.dirty() && !profile.save()) {
            note("Profile changed or is read-only. Reload before saving.",true);
            return false;
        }
        if(!choice.save(root/L"Desktop.ini")) {note("Could not save launch settings. Use a writable folder.",true);return false;}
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
                 !_wcsicmp(path.filename().c_str(),L"Desktop.ini")))) {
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

    // Pass only fixed enumerations and a validated ID to the existing
    // launcher. No shell association, registry edits or execution policy change.
    void start(Task request,bool then_launch=false) {
        if(process || game_open()) {note("Close Detroit before running checks or launching.",true);return;}
        if(request==Task::Launch && (!checked || (choice.portable() && id.empty()))) {
            start(choice.portable() ? Task::Detect : Task::Check,true);
            return;
        }
        const auto args=choice.args(request,id);
        if(args.empty()) {note("Detect your headset again.",true);return;}
        if(request==Task::Launch && !save()) return;
        if(request!=Task::Launch) {
            checked=false;
            output.clear();
        }
        launch_pending=then_launch;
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
        task=request;
        process=pi.hProcess;
        if(!probe) choice.multiview=false;
        note(probe ? "Checking the Steam build and runtime..." : "Session console open. Exit Detroit before switching modes.");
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
        if(task==Task::Launch) {
            report.refresh(root/L"runs");
            checked=false;
            playing=game_open();
            if(!playing) profile.load(root,choice,id);
            ShowWindow(window,SW_RESTORE);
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
        if(task==Task::Detect && (detected!=id || !profile.dirty())) {
            if(profile.dirty()) {
                note("Headset changed. Export or discard your edits, then detect again.",true);return;
            }
            id=detected;
            profile.load(root,choice,id);
        }
        checked=true;
        note(task==Task::Detect ? "Headset detected. Launch will recheck this profile." :
             choice.portable() ? "Files verified. Detect the headset before editing." : "Files and runtime verified. No headset session started.");
        if(!profile.file.empty() && !profile.writable) note("Invalid preferences protected. Using defaults.",true);
        if(launch_pending) start(Task::Launch);
    }
};
} // namespace detroitvr::desktop
