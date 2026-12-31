#pragma once
#include <windows.h>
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

} // namespace detroitvr::desktop
