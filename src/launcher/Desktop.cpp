#include "DesktopPanel.hpp"
#include <backends/imgui_impl_dx11.h>
#include <backends/imgui_impl_win32.h>
#include <d3d11.h>
#include <dwmapi.h>
#include <wrl/client.h>

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND,UINT,WPARAM,LPARAM);

namespace detroitvr::desktop {
using Microsoft::WRL::ComPtr;
struct Graphics {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<IDXGISwapChain> swap;
    ComPtr<ID3D11RenderTargetView> view;
    bool create(HWND hwnd,bool preview) {
        DXGI_SWAP_CHAIN_DESC desc{};
        desc.BufferCount=2;
        desc.BufferDesc.Format=DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.BufferUsage=DXGI_USAGE_RENDER_TARGET_OUTPUT;
        desc.OutputWindow=hwnd;
        desc.SampleDesc.Count=1;
        desc.Windowed=TRUE;
        desc.SwapEffect=DXGI_SWAP_EFFECT_FLIP_DISCARD;
        auto init=[&](D3D_DRIVER_TYPE type) {
            return SUCCEEDED(D3D11CreateDeviceAndSwapChain(nullptr,type,nullptr,0,nullptr,0,
                D3D11_SDK_VERSION,&desc,&swap,&device,nullptr,&context));
        };
        if((preview || !init(D3D_DRIVER_TYPE_HARDWARE)) && !init(D3D_DRIVER_TYPE_WARP)) return false;
        return target();
    }
    bool target() {
        ComPtr<ID3D11Texture2D> back;
        return SUCCEEDED(swap->GetBuffer(0,IID_PPV_ARGS(&back))) &&
            SUCCEEDED(device->CreateRenderTargetView(back.Get(),nullptr,&view));
    }
    bool resize() {
        context->OMSetRenderTargets(0,nullptr,nullptr);
        view.Reset();
        return SUCCEEDED(swap->ResizeBuffers(0,0,0,DXGI_FORMAT_UNKNOWN,0)) && target();
    }
    void render() {
        constexpr float bg[]{.06f,.10f,.14f,1.f};
        context->OMSetRenderTargets(1,view.GetAddressOf(),nullptr);
        context->ClearRenderTargetView(view.Get(),bg);
        ImGui_ImplDX11_RenderDrawData(ui::GetDrawData());
    }
    // --preview renders only this launcher's own hidden WARP surface.
    bool preview(int page) {
        ComPtr<ID3D11Texture2D> back,copy;
        if(FAILED(swap->GetBuffer(0,IID_PPV_ARGS(&back)))) return false;
        D3D11_TEXTURE2D_DESC d{};
        back->GetDesc(&d);
        d.BindFlags=d.MiscFlags=0;
        d.Usage=D3D11_USAGE_STAGING;
        d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
        if(FAILED(device->CreateTexture2D(&d,nullptr,&copy))) return false;
        context->CopyResource(copy.Get(),back.Get());
        D3D11_MAPPED_SUBRESOURCE buffer{};
        if(FAILED(context->Map(copy.Get(),0,D3D11_MAP_READ,0,&buffer))) return false;
        BITMAPFILEHEADER header{};
        BITMAPINFOHEADER info{sizeof info};
        header.bfType=0x4d42;header.bfOffBits=sizeof header+sizeof info;
        header.bfSize=header.bfOffBits+d.Width*d.Height*4;
        info.biWidth=LONG(d.Width); info.biHeight=-LONG(d.Height);
        info.biPlanes=1;info.biBitCount=32;
        std::ofstream file("Desktop-"+std::to_string(page)+".bmp",std::ios::binary);
        file.write(reinterpret_cast<const char*>(&header),sizeof header);
        file.write(reinterpret_cast<const char*>(&info),sizeof info);
        for(UINT y=0;y<d.Height;++y)
            file.write(static_cast<const char*>(buffer.pData)+buffer.RowPitch*y,d.Width*4);
        context->Unmap(copy.Get(),0);
        return file.good();
    }
};

static bool resized{},dpi_changed{};
static Session* running{};
static LRESULT CALLBACK events(HWND hwnd,UINT msg,WPARAM w,LPARAM l) {
    if(ImGui_ImplWin32_WndProcHandler(hwnd,msg,w,l)) return 1;
    switch(msg) {
    case WM_GETMINMAXINFO: {
        auto* bounds=reinterpret_cast<MINMAXINFO*>(l);
        const auto dpi=GetDpiForWindow(hwnd);
        bounds->ptMinTrackSize={MulDiv(885,dpi,96),MulDiv(588,dpi,96)};
        return 0;
    }
    case WM_SIZE: if(w!=SIZE_MINIMIZED) resized=true;return 0;
    case WM_DPICHANGED: {
        const auto& r=*reinterpret_cast<RECT*>(l);
        SetWindowPos(hwnd,nullptr,r.left,r.top,r.right-r.left,r.bottom-r.top,SWP_NOZORDER|SWP_NOACTIVATE);
        dpi_changed=true;
        return 0;
    }
    case WM_CLOSE:
        if(running && running->profile.dirty() && MessageBoxW(hwnd,
            L"Discard your unsaved profile changes?",L"DetroitVR",MB_YESNO|MB_DEFBUTTON2|MB_ICONQUESTION)!=IDYES)
            return 0;
        PostQuitMessage(0);return 0;
    case WM_DESTROY: PostQuitMessage(0);return 0;
    }
    return DefWindowProcW(hwnd,msg,w,l);
}

static fs::path package_root() {
    wchar_t filename[32768]{};
    auto count=GetModuleFileNameW(nullptr,filename,DWORD(std::size(filename)));
    if(!count || count>=std::size(filename)) return {};
    return fs::path(filename).parent_path();
}

// Run the exact GUI preflight path without creating a window or starting XR.
static int check(Task task) {
    Session app;
    app.root=package_root();
    if(app.root.empty()) return 5;
    if(task!=Task::EpicInventory) app.restore();
    app.start(task);
    while(app.process) {
        app.poll();
        Sleep(20);
    }
    auto text=app.output+app.status+"\r\n";
    DWORD sent{};
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE),text.data(),DWORD(text.size()),&sent,nullptr);
    return (task==Task::EpicInventory ? app.checks.epic : app.checks.files) ? 0 : 1;
}

static int run(HINSTANCE instance,bool preview) {
    ImGui_ImplWin32_EnableDpiAwareness();
    constexpr auto name=L"DetroitVRLaunchWindow";
    if(!preview) {
        if(auto prior=FindWindowW(name,nullptr)) {
            ShowWindow(prior,SW_RESTORE);SetForegroundWindow(prior);return 0;
        }
    }
    WNDCLASSW wc{};
    wc.hInstance=instance;
    wc.lpszClassName=preview ? L"DetroitVRPreviewWindow" : name;
    wc.lpfnWndProc=events;
    wc.hCursor=LoadCursorW(nullptr,IDC_ARROW);
    if(!RegisterClassW(&wc)) return 1;
    RECT area{};
    SystemParametersInfoW(SPI_GETWORKAREA,0,&area,0);
    auto dpi=preview ? 96u : GetDpiForSystem();
    RECT bounds{0,0,MulDiv(1040,dpi,96),MulDiv(708,dpi,96)};
    AdjustWindowRectExForDpi(&bounds,WS_OVERLAPPEDWINDOW,FALSE,0,dpi);
    const int width=std::min<long>(bounds.right-bounds.left,area.right-area.left);
    const int height=std::min<long>(bounds.bottom-bounds.top,area.bottom-area.top);
    auto hw=CreateWindowExW(0,wc.lpszClassName,L"DetroitVR   /   Launch console",WS_OVERLAPPEDWINDOW,
        (area.left+area.right-width)/2,(area.top+area.bottom-height)/2,width,height,nullptr,nullptr,instance,nullptr);
    if(!hw) return 2;
    BOOL dark=TRUE;
    DwmSetWindowAttribute(hw,20,&dark,sizeof dark);
    Graphics gfx;
    if(!gfx.create(hw,preview)) return 3;
    IMGUI_CHECKVERSION();
    ui::CreateContext();
    auto& io=ui::GetIO();
    io.IniFilename=io.LogFilename=nullptr;
    io.ConfigFlags|=ImGuiConfigFlags_NavEnableKeyboard;
    char fonts[MAX_PATH]{};
    GetWindowsDirectoryA(fonts,MAX_PATH);
    auto font=[&](const char* file) {
        auto path=std::string(fonts)+"\\Fonts\\"+file;
        return fs::exists(path) ? io.Fonts->AddFontFromFileTTF(path.c_str(),17) : nullptr;
    };
    if(!font("segoeui.ttf")) io.Fonts->AddFontDefault();
    auto bold=font("seguisb.ttf");
    if(!ImGui_ImplWin32_Init(hw) || !ImGui_ImplDX11_Init(gfx.device.Get(),gfx.context.Get())) return 4;
    Session app;
    app.window=hw;
    app.root=package_root();
    if(app.root.empty()) return 5;
    Panel panel{app,bold,dpi/96.f};
    style(panel.u);
    if(!preview) {
        app.restore();
        running=&app;
        ShowWindow(hw,SW_SHOW);
    } else {
        app.status="Detect your headset to edit its profile.";
        app.profile.writable=true;
        app.profile.file="Preferences-OpenXR.ini";
    }
    resized=false;
    int code=0,frame=0;
    ULONGLONG active_until=GetTickCount64()+300;
    bool done=false;
    while(!done) {
        MSG msg{};
        while(PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)) {
            active_until=GetTickCount64()+180;
            if(msg.message==WM_QUIT) {done=true;break;}
            TranslateMessage(&msg);DispatchMessageW(&msg);
        }
        if(done) break;
        if(!preview) {
            app.poll();
            if(IsIconic(hw)) {MsgWaitForMultipleObjectsEx(0,nullptr,350,QS_ALLINPUT,MWMO_INPUTAVAILABLE);continue;}
            if(dpi_changed) {panel.u=GetDpiForWindow(hw)/96.f;style(panel.u);dpi_changed=false;}
        }
        if(resized) {
            resized=false;
            if(!gfx.resize()) {code=6;break;}
        }
        ImGui_ImplDX11_NewFrame();ImGui_ImplWin32_NewFrame();
        if(preview) {io.ConfigFlags|=ImGuiConfigFlags_NoMouse|ImGuiConfigFlags_NoKeyboard;panel.page=frame/3;}
        ui::NewFrame();
        panel.draw();
        ui::Render();
        gfx.render();
        if(preview) {
            if(++frame%3==0 && !gfx.preview(panel.page)) {code=7;break;}
            if(frame==3*int(std::size(Panel::pages))) break;
        } else {
            if(FAILED(gfx.swap->Present(1,0))) {code=8;break;}
            const bool active=GetForegroundWindow()==hw && GetTickCount64()<active_until;
            MsgWaitForMultipleObjectsEx(0,nullptr,active ? 10 : 250,QS_ALLINPUT,MWMO_INPUTAVAILABLE);
        }
    }
    running=nullptr;
    ImGui_ImplDX11_Shutdown();ImGui_ImplWin32_Shutdown();
    ui::DestroyContext();DestroyWindow(hw);UnregisterClassW(wc.lpszClassName,instance);
    return code;
}
} // namespace detroitvr::desktop

int WINAPI wWinMain(HINSTANCE instance,HINSTANCE,PWSTR cmd,int) {
    const bool preview=!wcscmp(cmd,L"--preview");
    if(!wcscmp(cmd,L"--check")) return detroitvr::desktop::check(detroitvr::desktop::Task::Check);
    if(!wcscmp(cmd,L"--check-epic")) return detroitvr::desktop::check(detroitvr::desktop::Task::EpicInventory);
    if(*cmd && !preview) return 64;
    int result=1;
    try {result=detroitvr::desktop::run(instance,preview);} catch(...) {result=9;}
    if(result && !preview) MessageBoxW(nullptr,L"Launcher unavailable. Start-OpenXR.cmd and the other shortcuts still work.",
        L"DetroitVR",MB_OK|MB_ICONERROR);
    return result;
}
