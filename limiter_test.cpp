// Optional integration test. Presents real D3D11 frames in its own window.
#include <windows.h>
#include <d3d11.h>
#include <string>
#include <fstream>
#include "dynamic.h"
int WINAPI wWinMain(HINSTANCE instance,HINSTANCE,LPWSTR,int)
{
    DWORD pid = GetCurrentProcessId();
    auto map = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0,
                                  sizeof(LimitState),LimitState::name(pid).c_str());
    auto s = (LimitState*)MapViewOfFile(map,FILE_MAP_WRITE,0,0,sizeof(LimitState));
    if (!s) return 1;
    std::ofstream log("limiter-test.log");
    log<<"Waiting for adapter"<<std::endl;
    for(int i=0;i<1200&&!s->ready;i++) Sleep(100);
    if (!s->ready) return 2;
    Sleep(1600);
    HWND w = CreateWindowW(L"STATIC",L"Glide pacing test - click here and keep focused",WS_OVERLAPPEDWINDOW|WS_VISIBLE,
                            90,90,512,320,nullptr,nullptr,instance,nullptr);
    SetForegroundWindow(w);
    auto deadline=GetTickCount64()+60000;
    while(GetForegroundWindow()!=w && GetTickCount64()<deadline){
        MSG m;
        while(PeekMessage(&m,nullptr,0,0,PM_REMOVE)){TranslateMessage(&m);DispatchMessage(&m);}
        if(!IsWindow(w)) return 6;
        Sleep(50);
    }
    if (GetForegroundWindow()!=w) return 8;
    DXGI_SWAP_CHAIN_DESC desc{};
    desc.BufferDesc.Format=DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.BufferUsage=DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount=2;desc.SampleDesc.Count=1;desc.OutputWindow=w;
    desc.Windowed=TRUE;desc.SwapEffect=DXGI_SWAP_EFFECT_FLIP_DISCARD;
    ID3D11Device* dev{};ID3D11DeviceContext* ctx{};IDXGISwapChain* swap{};
    if(FAILED(D3D11CreateDeviceAndSwapChain(nullptr,D3D_DRIVER_TYPE_HARDWARE,nullptr,0,nullptr,0,
       D3D11_SDK_VERSION,&desc,&swap,&dev,nullptr,&ctx)))return 3;
    ID3D11Texture2D* buf{}; ID3D11RenderTargetView* view{};
    if(FAILED(swap->GetBuffer(0,IID_PPV_ARGS(&buf)))||FAILED(dev->CreateRenderTargetView(buf,nullptr,&view)))return 4;
    bool passed=true;
    for(int cap : {0,35,30,35,0})
    {
        SetWindowTextW(w,cap==30?L"Glide test: 30 FPS":cap==35?L"Glide test: 35 FPS":L"Glide test: release");
        s->target=cap;s->pid=cap?pid:0;
        ULONGLONG start=GetTickCount64(),from=0;
        unsigned frames=0;
        while(IsWindow(w)&&GetTickCount64()-start<5200)
        {
            MSG m;
            while(PeekMessage(&m,nullptr,0,0,PM_REMOVE)){TranslateMessage(&m);DispatchMessage(&m);}
            float c[]={0.01f,0.09f+0.04f*sinf(GetTickCount()*0.002f),0.15f,1};
            ctx->ClearRenderTargetView(view,c);
            if(FAILED(swap->Present(0,0)))return 5;
            if(GetForegroundWindow()!=w) passed=false;
            if(!cap) Sleep(2);
            if(GetTickCount64()-start>2000){
                if(!from)from=GetTickCount64();
                else ++frames;
            }
        }
        double rate=1000.*frames/(GetTickCount64()-from+0.01);
        log<<"requested "<<cap<<" applied "<<s->applied<<" error "<<s->error
           <<" foreground "<<(GetForegroundWindow()==w)<<" submits/s "<<rate<<std::endl;
        if (!IsWindow(w))return 6;
        if(s->applied!=cap || (cap && fabs(rate-cap)>2.0)||(!cap && rate<45))passed=false;
    }
    return passed ? 0:7;
}
