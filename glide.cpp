#define NOMINMAX
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dwmapi.h>
#include <dxgi1_3.h>
#include <filesystem>
#include <fstream>
#include <map>
#include <pdh.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <thread>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>
#include <windows.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>
using namespace winrt;
using namespace winrt::Windows::Graphics::Capture;
using namespace winrt::Windows::Graphics::DirectX;
using namespace std;
namespace fs = std::filesystem;
using winrt::check_hresult;
template <class T> using Ptr = winrt::com_ptr<T>;
HWND panel, source;
ULONGLONG armUntil = 0;
bool shortcut = false;
bool test = false;
bool testPixels = false, testHit = false;
atomic<bool> overlayHit{}, layeredOk{};
atomic<HWND> testOutput{};
bool panelSawOverlay = false;
HWND baselineHit{};
void checkTestOutput(HWND out)
{
    if (!test || !IsWindowVisible(out))
        return;
    testOutput = out;
    LONG_PTR flags = GetWindowLongPtr(out, GWL_EXSTYLE);
    constexpr DWORD required = WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE;
    BYTE alpha = 0;
    DWORD mask = 0;
    layeredOk = (flags & required) == required && GetLayeredWindowAttributes(out, nullptr, &alpha, &mask) &&
                alpha == 255 && (mask & LWA_ALPHA);
    if (baselineHit && WindowFromPoint({400, 296}) == baselineHit)
        overlayHit = true;
}
wstring gpuName, pathName, statusLine = L"Ready   /   Switch to a windowed game and press F8.";
fs::path home;
atomic<int> gpu{-1}, frames{}, mixed{}, widthNow{}, heightNow{};
int cpu = -1, ram = 0, gb = 0;
atomic<bool> stopNow{};
bool active = false, adaptive = false, blend = false, integrated = false;
bool compositor = false;
bool sharp = false;
atomic<int> skipped{};
double milliseconds()
{
    using namespace std::chrono;
    return duration<double, milli>(steady_clock::now().time_since_epoch()).count();
}
thread worker;
wstring errorText;
constexpr UINT done = WM_APP + 1;
PDH_HQUERY query{};
PDH_HCOUNTER counter{};
void sample()
{
    MEMORYSTATUSEX mem{sizeof(mem)};
    GlobalMemoryStatusEx(&mem);
    ram = mem.dwMemoryLoad;
    gb = int(round(mem.ullTotalPhys / 1073741824.));
    static ULARGE_INTEGER prev{}, idlePrev{};
    FILETIME i, k, u;
    GetSystemTimes(&i, &k, &u);
    auto val = [](FILETIME f) { return (uint64_t(f.dwHighDateTime) << 32) + f.dwLowDateTime; };
    auto t = val(k) + val(u);
    if (prev.QuadPart && t > prev.QuadPart)
        cpu = int(100. - 100. * (val(i) - idlePrev.QuadPart) / (t - prev.QuadPart));
    prev.QuadPart = t;
    idlePrev.QuadPart = val(i);
    gpu = -1;
    if (!counter || PdhCollectQueryData(query))
        return;
    DWORD n = 0, count = 0;
    PdhGetFormattedCounterArrayW(counter, PDH_FMT_DOUBLE, &n, &count, nullptr);
    if (!n)
        return;
    vector<BYTE> buf(n);
    auto a = (PDH_FMT_COUNTERVALUE_ITEM_W *)buf.data();
    if (PdhGetFormattedCounterArrayW(counter, PDH_FMT_DOUBLE, &n, &count, a))
        return;
    map<wstring, double> engines;
    for (DWORD j = 0; j < count; j++)
    {
        wstring s = a[j].szName;
        auto pos = s.find(L"luid_");
        if (pos != s.npos && s.find(L"engtype_3D") != s.npos && a[j].FmtValue.CStatus <= 1)
            engines[s.substr(pos)] += a[j].FmtValue.doubleValue;
    }
    for (auto &[s, v] : engines)
        gpu = max(gpu.load(), min(100, int(round(v))));
}
const char shader[] = R"(
Texture2D nowTex:register(t0);
Texture2D lastTex:register(t1);
SamplerState linearClamp:register(s0);
struct V{float4 p:SV_Position;float2 uv:TEXCOORD;};
V vs(uint id:SV_VertexID){
 V v;v.uv=float2((id<<1)&2,id&2);
 v.p=float4(v.uv*float2(2,-2)+float2(-1,1),0,1);return v;
}
float4 scale(V v):SV_Target{return float4(nowTex.Sample(linearClamp,v.uv).rgb,1);}
// Limit the unsharp mask to avoid bright rims and excessive noise in dark areas.
float4 detail(V v):SV_Target{
 float3 c=nowTex.Sample(linearClamp,v.uv).rgb;
 float3 l=nowTex.Sample(linearClamp,v.uv,int2(-1,0)).rgb;
 float3 r=nowTex.Sample(linearClamp,v.uv,int2( 1,0)).rgb;
 float3 t=nowTex.Sample(linearClamp,v.uv,int2(0,-1)).rgb;
 float3 b=nowTex.Sample(linearClamp,v.uv,int2(0, 1)).rgb;
 float3 lo=min(min(l,r),min(t,b)),hi=max(max(l,r),max(t,b));
 float3 limit=min(.045,.2*(hi-lo));
 float3 residual=c-.25*(l+r+t+b);
 return float4(saturate(c+clamp(.48*residual,-limit,limit)),1);
}
float4 midpoint(V v):SV_Target{
 float3 a=lastTex.Sample(linearClamp,v.uv).rgb,b=nowTex.Sample(linearClamp,v.uv).rgb;
 float delta=dot(abs(a-b),float3(.299,.587,.114));
 return float4(lerp(a,b,.5*(1-smoothstep(.12,.32,delta))),1);
}
)";
Ptr<ID3DBlob> compileShader(const char *entry, const char *type)
{
    Ptr<ID3DBlob> code, err;
    check_hresult(D3DCompile(shader, sizeof(shader) - 1, nullptr, nullptr, nullptr, entry, type,
                             D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, code.put(), err.put()));
    return code;
}
RECT client(HWND w)
{
    RECT r{};
    GetClientRect(w, &r);
    MapWindowPoints(w, 0, (POINT *)&r, 2);
    return r;
}
// DWM owns the live surface. This path has no per-frame copies or app presents.
void mirror(HWND game, HWND out, int W, int H)
{
    struct Thumbnail
    {
        HTHUMBNAIL handle{};
        ~Thumbnail()
        {
            if (handle)
                DwmUnregisterThumbnail(handle);
        }
    } thumb;
    check_hresult(DwmRegisterThumbnail(out, game, &thumb.handle));
    int oldW = 0, oldH = 0;
    while (!stopNow && IsWindow(game) && !IsIconic(game) && (test || GetForegroundWindow() == game))
    {
        MSG msg;
        while (PeekMessage(&msg, nullptr, 0, 0, PM_REMOVE))
        {
            TranslateMessage(&msg);
            DispatchMessage(&msg);
        }
        RECT r{};
        if (!GetClientRect(game, &r) || r.right <= 0 || r.bottom <= 0)
            break;
        if (oldW != r.right || oldH != r.bottom)
        {
            widthNow = oldW = r.right;
            heightNow = oldH = r.bottom;
            double scale = min(double(W) / oldW, double(H) / oldH);
            int w = lround(oldW * scale), h = lround(oldH * scale);
            DWM_THUMBNAIL_PROPERTIES p{};
            p.dwFlags = DWM_TNP_RECTDESTINATION | DWM_TNP_VISIBLE | DWM_TNP_SOURCECLIENTAREAONLY | DWM_TNP_OPACITY;
            p.rcDestination = {(W - w) / 2, (H - h) / 2, (W - w) / 2 + w, (H - h) / 2 + h};
            p.fVisible = TRUE;
            p.fSourceClientAreaOnly = TRUE;
            p.opacity = 255;
            check_hresult(DwmUpdateThumbnailProperties(thumb.handle, &p));
            ShowWindow(out, SW_SHOWNOACTIVATE);
            UpdateWindow(out);
            check_hresult(DwmFlush());
        }
        checkTestOutput(out);
        MsgWaitForMultipleObjectsEx(0, nullptr, 32, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
    }
}
void run(HWND game, bool resize, bool interpolate, bool useDwm, bool enhance)
{
    init_apartment(apartment_type::multi_threaded);
    HWND out = nullptr;
    RECT original{}, expected{};
    GetWindowRect(game, &original);
    bool changed = false;
    try
    {
        MONITORINFO mi{sizeof(mi)};
        GetMonitorInfo(MonitorFromWindow(game, MONITOR_DEFAULTTONEAREST), &mi);
        RECT m = mi.rcMonitor;
        int W = m.right - m.left, H = m.bottom - m.top;
        if (test)
        {
            W = 800;
            H = 640;
            m.left = 0;
            m.top = 0;
        }
        auto fit = [&](double factor) {
            RECT c = client(game), r{};
            GetWindowRect(game, &r);
            int w = int((c.right - c.left) * factor / 2) * 2, h = int((c.bottom - c.top) * factor / 2) * 2;
            if (w < 960 || h < 540 || !(GetWindowLong(game, GWL_STYLE) & WS_THICKFRAME) || IsZoomed(game))
                return false;
            int x = w + r.right - r.left - c.right + c.left, y = h + r.bottom - r.top - c.bottom + c.top;
            if (!SetWindowPos(game, nullptr, m.left + (W - x) / 2, m.top + (H - y) / 2, x, y,
                              SWP_NOACTIVATE | SWP_NOZORDER | SWP_ASYNCWINDOWPOS))
                return false;
            // SetWindowPos is asynchronous across process boundaries.
            for (int attempt = 0; attempt < 12 && !stopNow; ++attempt)
            {
                Sleep(10);
                RECT now = client(game);
                if (now.right - now.left != c.right - c.left || now.bottom - now.top != c.bottom - c.top)
                    break;
            }
            GetWindowRect(game, &expected);
            changed = true;
            return true;
        };
        RECT start = client(game);
        if (resize && start.right > start.left && start.bottom > start.top)
        {
            double f = min((integrated ? 1280. : 1600.) / (start.right - start.left),
                           (integrated ? 800. : 1000.) / (start.bottom - start.top));
            if (f < .98)
                fit(f);
        }
        // HTTRANSPARENT alone is scoped to the calling thread. Layered + transparent
        // makes Windows pass mouse input to the game across process boundaries.
        out = CreateWindowEx(WS_EX_NOACTIVATE | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_TRANSPARENT | WS_EX_LAYERED,
                             L"GlideOutput", L"Glide output", WS_POPUP, m.left, m.top, W, H, nullptr, nullptr,
                             GetModuleHandle(nullptr), nullptr);
        if (!out)
            throw_last_error();
        if (!SetLayeredWindowAttributes(out, 0, 255, LWA_ALPHA))
            throw_last_error();
        if (useDwm)
        {
            mirror(game, out, W, H);
        }
        else
        {
            if (!GraphicsCaptureSession::IsSupported())
                throw hresult_error(E_FAIL, L"Windows Graphics Capture unavailable.");
            Ptr<ID3D11Device> d;
            Ptr<ID3D11DeviceContext> ctx;
            check_hresult(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
                                            D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, d.put(),
                                            nullptr, ctx.put()));
            auto dx = d.as<IDXGIDevice1>();
            dx->SetMaximumFrameLatency(1);
            Ptr<::IInspectable> inspect;
            check_hresult(CreateDirect3D11DeviceFromDXGIDevice(dx.get(), inspect.put()));
            auto wd = inspect.as<Direct3D11::IDirect3DDevice>();
            auto factory = get_activation_factory<GraphicsCaptureItem, IGraphicsCaptureItemInterop>();
            GraphicsCaptureItem item{nullptr};
            check_hresult(factory->CreateForWindow(game, guid_of<GraphicsCaptureItem>(), put_abi(item)));
            auto size = item.Size();
            auto pool =
                Direct3D11CaptureFramePool::CreateFreeThreaded(wd, DirectXPixelFormat::B8G8R8A8UIntNormalized, 2, size);
            auto signal = make_shared<winrt::handle>(CreateEvent(nullptr, FALSE, FALSE, nullptr));
            auto rev = pool.FrameArrived(auto_revoke, [signal](auto &&, auto &&) { SetEvent(signal->get()); });
            auto session = pool.CreateCaptureSession(item);
            session.IsCursorCaptureEnabled(false);
            Ptr<IDXGIAdapter> adapter;
            check_hresult(dx->GetAdapter(adapter.put()));
            Ptr<IDXGIFactory2> fac;
            check_hresult(adapter->GetParent(IID_PPV_ARGS(fac.put())));
            DXGI_SWAP_CHAIN_DESC1 desc{};
            desc.Width = W;
            desc.Height = H;
            desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            desc.BufferCount = 2;
            desc.SampleDesc.Count = 1;
            desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
            desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
            desc.Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
            Ptr<IDXGISwapChain1> swap;
            check_hresult(fac->CreateSwapChainForHwnd(d.get(), out, &desc, nullptr, nullptr, swap.put()));
            auto paced = swap.as<IDXGISwapChain2>();
            check_hresult(paced->SetMaximumFrameLatency(1));
            winrt::handle ready{paced->GetFrameLatencyWaitableObject()};
            if (!ready)
                throw hresult_error(E_FAIL, L"Display queue unavailable. Try Windows mode.");
            // DXGI and the overlay share a thread. Keep dispatching window
            // messages while the GPU is busy and allow immediate cancellation.
            auto waitSlot = [&]() {
                const double deadline = milliseconds() + 2000;
                HANDLE h = ready.get();
                while (!stopNow && IsWindow(game) && (test || GetForegroundWindow() == game))
                {
                    auto result = MsgWaitForMultipleObjectsEx(1, &h, 12, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
                    if (result == WAIT_OBJECT_0)
                        return true;
                    if (result == WAIT_FAILED)
                        throw_last_error();
                    MSG m;
                    while (PeekMessage(&m, nullptr, 0, 0, PM_REMOVE))
                    {
                        TranslateMessage(&m);
                        DispatchMessage(&m);
                    }
                    if (milliseconds() > deadline)
                        throw hresult_error(E_FAIL, L"Display stalled. Try Windows mode.");
                }
                return false;
            };
            Ptr<ID3D11Texture2D> back;
            check_hresult(swap->GetBuffer(0, IID_PPV_ARGS(back.put())));
            Ptr<ID3D11RenderTargetView> rt;
            check_hresult(d->CreateRenderTargetView(back.get(), nullptr, rt.put()));
            Ptr<ID3D11VertexShader> vs;
            auto code = compileShader("vs", "vs_4_0");
            check_hresult(d->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, vs.put()));
            Ptr<ID3D11PixelShader> ps[2];
            for (int j = 0; j < (interpolate ? 2 : 1); j++)
            {
                auto p = compileShader(j ? "midpoint" : enhance ? "detail" : "scale", "ps_4_0");
                check_hresult(d->CreatePixelShader(p->GetBufferPointer(), p->GetBufferSize(), nullptr, ps[j].put()));
            }
            D3D11_SAMPLER_DESC sd{};
            sd.Filter = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
            sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
            Ptr<ID3D11SamplerState> sampler;
            check_hresult(d->CreateSamplerState(&sd, sampler.put()));
            auto sm = sampler.get();
            ctx->PSSetSamplers(0, 1, &sm);
            ctx->VSSetShader(vs.get(), nullptr, 0);
            ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            Ptr<ID3D11Texture2D> tex[2];
            Ptr<ID3D11ShaderResourceView> srv[2];
            int w = 0, h = 0, index = 0, high = 0, low = 0;
            bool history = false, visible = false, haveSlot = false;
            auto last = milliseconds(), tick = last, adjust = last;
            double period = 0;
            session.StartCapture();
            while (!stopNow && IsWindow(game) && !IsIconic(game))
            {
                MSG msg;
                while (PeekMessage(&msg, nullptr, 0, 0, PM_REMOVE))
                {
                    TranslateMessage(&msg);
                    DispatchMessage(&msg);
                }
                if (!test && GetForegroundWindow() != game)
                    break;
                if (WaitForSingleObject(signal->get(), 40) != WAIT_OBJECT_0)
                {
                    if (milliseconds() - last > 3000)
                        throw hresult_error(E_FAIL, L"No new frames. Try SDR windowed mode.");
                    continue;
                }
                if (!haveSlot && !waitSlot())
                    break;
                haveSlot = true;
                auto frame = pool.TryGetNextFrame();
                if (!frame)
                    continue;
                // The pool holds two buffers. Prefer the newest one after a stall.
                if (auto newer = pool.TryGetNextFrame())
                {
                    frame.Close();
                    frame = std::move(newer);
                    skipped++;
                }
                auto s = frame.ContentSize();
                if (s.Width < 1 || s.Height < 1)
                    break;
                if (s.Width != size.Width || s.Height != size.Height)
                {
                    frame.Close();
                    size = s;
                    pool.Recreate(wd, DirectXPixelFormat::B8G8R8A8UIntNormalized, 2, size);
                    history = false;
                    continue;
                }
                auto now = milliseconds();
                double dt = double(now - last);
                last = now;
                period = period ? .85 * period + .15 * dt : dt;
                if (resize && now - tick >= 1000)
                {
                    tick = now;
                    high = gpu >= 94 ? high + 1 : 0;
                    low = gpu >= 0 && gpu < 65 && period < 27 ? low + 1 : 0;
                    if (now - adjust >= 8000 && (high >= 4 || low >= 8))
                    {
                        adjust = now;
                        double f = high ? .9 : 1.1;
                        high = low = 0;
                        if ((f < 1 || w * 1.1 <= min(W, integrated ? 1280 : 1600)) && fit(f))
                        {
                            history = false;
                            continue;
                        }
                    }
                }
                RECT bounds{};
                if (FAILED(DwmGetWindowAttribute(game, DWMWA_EXTENDED_FRAME_BOUNDS, &bounds, sizeof bounds)))
                    GetWindowRect(game, &bounds);
                auto c = client(game);
                int x = max(0L, c.left - bounds.left), y = max(0L, c.top - bounds.top);
                int cw = min<int>(c.right - c.left, s.Width - x), ch = min<int>(c.bottom - c.top, s.Height - y);
                if (cw <= 0 || ch <= 0)
                    continue;
                if (cw != w || ch != h)
                {
                    widthNow = w = cw;
                    heightNow = h = ch;
                    history = false;
                    index = 0;
                    D3D11_TEXTURE2D_DESC td{};
                    td.Width = w;
                    td.Height = h;
                    td.MipLevels = td.ArraySize = td.SampleDesc.Count = 1;
                    td.Format = desc.Format;
                    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
                    for (int j = 0; j < (interpolate ? 2 : 1); j++)
                    {
                        srv[j] = nullptr;
                        tex[j] = nullptr;
                        check_hresult(d->CreateTexture2D(&td, nullptr, tex[j].put()));
                        check_hresult(d->CreateShaderResourceView(tex[j].get(), nullptr, srv[j].put()));
                    }
                    float f = min(float(W) / w, float(H) / h);
                    D3D11_VIEWPORT vp{(W - f * w) / 2, (H - f * h) / 2, f * w, f * h, 0, 1};
                    ctx->RSSetViewports(1, &vp);
                }
                Ptr<ID3D11Texture2D> src;
                check_hresult(frame.Surface()
                                  .as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>()
                                  ->GetInterface(IID_PPV_ARGS(src.put())));
                D3D11_BOX box{UINT(x), UINT(y), 0, UINT(x + w), UINT(y + h), 1};
                ctx->CopySubresourceRegion(tex[index].get(), 0, 0, 0, 0, src.get(), 0, &box);
                frame.Close();
                if (!visible)
                {
                    ShowWindow(out, SW_SHOWNOACTIVATE);
                    visible = true;
                }
                auto draw = [&](int mid) {
                    auto target = rt.get();
                    ctx->OMSetRenderTargets(1, &target, nullptr);
                    float black[4] = {0, 0, 0, 1};
                    ctx->ClearRenderTargetView(target, black);
                    ID3D11ShaderResourceView *views[] = {srv[index].get(), srv[1 - index].get()};
                    ctx->PSSetShaderResources(0, 2, views);
                    ctx->PSSetShader(ps[mid].get(), nullptr, 0);
                    ctx->Draw(3, 0);
                    views[0] = views[1] = nullptr;
                    ctx->PSSetShaderResources(0, 2, views);
                    check_hresult(swap->Present(0, 0));
                };
                if (interpolate && history && (test || (gpu >= 0 && gpu < 82)) && dt >= 18 && dt <= 65 &&
                    abs(dt - period) < period * .36)
                {
                    draw(1);
                    mixed++;
                    auto due = now + period * .5;
                    if (!waitSlot())
                        break;
                    double remaining = due - milliseconds();
                    if (remaining > 1)
                        Sleep(DWORD(remaining));
                }
                draw(0);
                checkTestOutput(out);
                haveSlot = false;
                frames++;
                history = true;
                if (interpolate)
                    index ^= 1;
            }
            session.Close();
            rev.revoke();
            pool.Close();
        }
    }
    catch (hresult_error const &e)
    {
        errorText = e.message().c_str();
    }
    catch (...)
    {
        errorText = L"Capture failed.";
    }
    if (out)
        DestroyWindow(out);
    RECT r{};
    if (changed && GetWindowRect(game, &r) && EqualRect(&r, &expected))
        SetWindowPos(game, nullptr, original.left, original.top, original.right - original.left,
                     original.bottom - original.top, SWP_NOZORDER | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
    uninit_apartment();
    PostMessage(panel, done, 0, 0);
}

#include "profiles.h"
#include "recorder.h"
void choose(fs::path p)
{
    error_code ec;
    if (fs::is_directory(p, ec))
    {
        vector<fs::path> files;
        for (fs::recursive_directory_iterator it(p, fs::directory_options::skip_permission_denied, ec), end;
             !ec && it != end && files.size() < 100; it.increment(ec))
        {
            if (it.depth() >= 5)
                it.disable_recursion_pending();
            auto f = it->path();
            if (!_wcsicmp(f.extension().c_str(), L".exe"))
                files.push_back(f);
        }
        if (files.empty())
        {
            statusLine = L"No executable found. Select the game EXE directly.";
            return;
        }
        HMENU menu = CreatePopupMenu();
        for (size_t i = 0; i < files.size(); i++)
            AppendMenu(menu, MF_STRING, i + 1, files[i].lexically_relative(p).c_str());
        POINT pt;
        GetCursorPos(&pt);
        int n = TrackPopupMenu(menu, TPM_RETURNCMD, pt.x, pt.y, 0, panel, nullptr);
        DestroyMenu(menu);
        if (!n)
            return;
        p = files[n - 1];
    }
    if (!_wcsicmp(p.extension().c_str(), L".exe") && fs::is_regular_file(p, ec))
        gameLibrary.select(p.wstring());
    else
        statusLine = L"Select a Windows executable or a game folder.";
}
void browse(bool folder)
{
    Ptr<IFileOpenDialog> dlg;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(dlg.put()))))
        return;
    DWORD flags;
    dlg->GetOptions(&flags);
    dlg->SetOptions(flags | FOS_FORCEFILESYSTEM | (folder ? FOS_PICKFOLDERS : 0));
    COMDLG_FILTERSPEC filter{L"Game executable", L"*.exe"};
    if (!folder)
        dlg->SetFileTypes(1, &filter);
    Ptr<IShellItem> item;
    PWSTR p{};
    if (SUCCEEDED(dlg->Show(panel)) && SUCCEEDED(dlg->GetResult(item.put())) &&
        SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &p)))
    {
        choose(p);
        CoTaskMemFree(p);
    }
}
void begin(HWND g)
{
    armUntil = 0;
    KillTimer(panel, 5);
    widthNow = heightNow = 0;
    source = g;
    stopNow = false;
    active = true;
    frames = 0;
    mixed = 0;
    errorText.clear();
    skipped = 0;
    worker = thread(run, g, adaptive, blend, compositor, sharp);
}
constexpr COLORREF bg = RGB(15, 20, 29), card = RGB(27, 35, 48), mint = RGB(107, 239, 197), ink = RGB(239, 244, 250),
                   muted = RGB(167, 184, 204);
void paint(HWND w)
{
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(w, &ps);
    HDC h = CreateCompatibleDC(dc);
    auto bmp = CreateCompatibleBitmap(dc, 660, 660);
    auto prev = SelectObject(h, bmp);
    SetBkMode(h, TRANSPARENT);
    auto box = [&](int x, int y, int a, int b, COLORREF color) {
        auto brush = CreateSolidBrush(color);
        auto old = SelectObject(h, brush);
        auto pen = SelectObject(h, GetStockObject(NULL_PEN));
        RoundRect(h, x, y, x + a, y + b, 14, 14);
        SelectObject(h, old);
        SelectObject(h, pen);
        DeleteObject(brush);
    };
    auto label = [&](int x, int y, int width, wstring s, int size = 16, COLORREF color = ink, bool bold = false) {
        auto f = CreateFont(-size, 0, 0, 0, bold ? 600 : 400, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0,
                            L"Segoe UI");
        auto old = SelectObject(h, f);
        SetTextColor(h, color);
        RECT r{x, y, x + width, y + size + 9};
        DrawText(h, s.c_str(), -1, &r, DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
        SelectObject(h, old);
        DeleteObject(f);
    };
    box(-10, -10, 690, 690, bg);
    label(26, 17, 150, L"Glide", 32, ink, true);
    label(428, 28, 210,
          recorder.process ? L"BENCHMARK   /   ACTIVE"
          : integrated     ? L"INTEGRATED   /   LOCAL"
                           : L"HARDWARE   /   LOCAL",
          14, mint, true);
    label(28, 61, 610,
          gpuName + L"    /    " + to_wstring(gb) + L" GB RAM    /    " + to_wstring(GetSystemMetrics(SM_CXSCREEN)) +
              L" × " + to_wstring(GetSystemMetrics(SM_CYSCREEN)),
          16, muted);
    int vals[] = {cpu, gpu.load(), ram};
    const wchar_t *keys[] = {L"CPU", L"GPU  3D", L"RAM"};
    for (int i = 0; i < 3; i++)
    {
        int x = 26 + 206 * i;
        box(x, 100, 196, 70, card);
        label(x + 16, 120, 90, keys[i], 15, muted, true);
        label(x + 108, 113, 86, vals[i] < 0 ? L"—" : to_wstring(vals[i]) + L"%", 24, ink, true);
        box(x + 16, 154, 164, 5, bg);
        if (vals[i] > 0)
            box(x + 16, 154, 164 * vals[i] / 100, 5, vals[i] > 90 ? RGB(255, 184, 112) : mint);
    }
    label(28, 189, 490, pathName.empty() ? L"Drop a game EXE or folder here." : fs::path(pathName).filename().wstring(),
          16);
    label(540, 189, 100, L"Recent  ▾", 16, mint, true);
    const wchar_t *names[] = {L"Select EXE", L"Open folder", L"Launch game"};
    for (int i = 0; i < 3; i++)
    {
        int x = 26 + i * 206;
        box(x, 222, 196, 42, i == 2 ? mint : card);
        label(x + 45, 232, 145, names[i], 16, i == 2 ? bg : ink, true);
    }
    label(28, 284, 570, L"SCALING MODE", 14, muted, true);
    const wchar_t *modes[] = {L"Windows", L"Direct3D", L"Detail", L"Frame blend"};
    const wchar_t *actions[] = {L"Test game only", L"Test scaling", L"Results"};
    int selected = compositor ? 0 : blend ? 3 : sharp ? 2 : 1;
    for (int i = 0; i < 4; ++i)
    {
        int x = 26 + 154 * i;
        box(x, 310, 146, 40, i == selected ? mint : card);
        label(x + (i == 3 ? 25 : i == 2 ? 51 : 37), 319, 125, modes[i], 16, i == selected ? bg : ink, true);
    }
    for (int i = 0; i < 3; ++i)
    {
        int x = 26 + 206 * i;
        box(x, 548, 196, 40, card);
        label(x + 36, 557, 156, actions[i], 16, mint, true);
    }
    label(28, 361, 608,
          compositor ? L"Uses the Windows compositor. Switch to Direct3D if the picture freezes."
          : sharp    ? L"Mild edge sharpening. Raise the game's render scale for more actual detail."
          : blend    ? L"Experimental. Adds delay and ghosting. Pauses under heavy GPU load."
                     : L"Uses the latest captured image and limits the display queue to one frame.",
          15, muted);
    label(28, 397, 510, compositor ? L"Fit resizable windows once at startup" : L"Adapt window size to GPU load", 17);
    box(548, 394, 84, 30, adaptive ? mint : card);
    label(573, 397, 50, adaptive ? L"ON" : L"OFF", 15, adaptive ? bg : muted, true);
    box(26, 440, 608, 68, card);
    label(42, 448, 375,
          shortcut ? L"F8     Toggle scaling in the active game" : L"Shortcut busy   /   Use Start scaling", 18, mint,
          true);
    box(450, 445, 171, 30, mint);
    label(472, 449, 145, armUntil ? L"Cancel start" : L"Start scaling", 16, bg, true);
    label(42, 477, 580,
          fs::path(pathName).filename() == L"u4.exe"
              ? L"Uncharted 4   /   1280 × 720 windowed. Try 80–90% for clearer detail."
              : L"Use a smaller game window. Alt + Tab stops scaling.",
          15, muted);
    label(28, 520, 590, L"BENCHMARK    /    45 SECONDS", 14, muted, true);
    label(28, 610, 604, active ? L"Scaling   /   " + to_wstring(widthNow) + L" × " + to_wstring(heightNow) : statusLine,
          15, muted);
    if (test)
        box(285, 278, 90, 55, RGB(208, 53, 148));
    BitBlt(dc, 0, 0, 660, 660, h, 0, 0, SRCCOPY);
    SelectObject(h, prev);
    DeleteObject(bmp);
    DeleteDC(h);
    EndPaint(w, &ps);
}
LRESULT CALLBACK proc(HWND w, UINT msg, WPARAM a, LPARAM b)
{
    switch (msg)
    {
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT:
        paint(w);
        return 0;
    case WM_DROPFILES: {
        armUntil = 0;
        KillTimer(w, 5);
        wchar_t file[32768];
        if (DragQueryFile((HDROP)a, 0, file, 32768))
            choose(file);
        DragFinish((HDROP)a);
        InvalidateRect(w, nullptr, FALSE);
        return 0;
    }
    case WM_LBUTTONUP: {
        int x = LOWORD(b), y = HIWORD(b);
        if (active || x < 26 || x >= 634)
            return 0;
        if (y >= 440 && y < 477 && x >= 444)
        {
            if (armUntil)
            {
                armUntil = 0;
                KillTimer(w, 5);
                statusLine = L"Start cancelled.";
            }
            else if (pathName.empty())
            {
                statusLine = L"Select the running game EXE first.";
            }
            else
            {
                armUntil = GetTickCount64() + 30000;
                SetTimer(w, 5, 150, nullptr);
                statusLine = L"Switch to " + fs::path(pathName).filename().wstring() +
                             L" within 30 seconds. Alt + Tab stops scaling.";
            }
            InvalidateRect(w, nullptr, FALSE);
            return 0;
        }
        if (armUntil)
        {
            armUntil = 0;
            KillTimer(w, 5);
            statusLine = L"Start cancelled.";
        }
        if (y >= 183 && y < 218 && x > 516)
        {
            HMENU menu = CreatePopupMenu();
            for (size_t i = 0; i < gameLibrary.recent.size(); ++i)
                AppendMenu(menu, MF_STRING, i + 1, gameLibrary.recent[i].c_str());
            AppendMenu(menu, MF_STRING, 100, L"Clear recent list");
            POINT pt;
            GetCursorPos(&pt);
            int n = TrackPopupMenu(menu, TPM_RETURNCMD, pt.x, pt.y, 0, w, nullptr);
            DestroyMenu(menu);
            if (n == 100)
                gameLibrary.clear();
            else if (n)
                choose(gameLibrary.recent[n - 1]);
        }
        if (y >= 222 && y < 264 && x >= 26 && x < 634)
        {
            int i = (x - 26) / 206;
            if (i < 2)
                browse(i == 1);
            else if (pathName.empty())
                browse(false);
            else if ((INT_PTR)ShellExecute(w, L"open", pathName.c_str(), nullptr,
                                           fs::path(pathName).parent_path().c_str(), SW_SHOWNORMAL) <= 32)
                statusLine = L"Launch failed. Open through the game launcher instead.";
        }
        int segment = (x - 26) / 206;
        if (y >= 310 && y < 350)
        {
            int mode = (x - 26) / 154;
            compositor = mode == 0;
            sharp = mode == 2;
            blend = mode == 3;
            gameLibrary.save();
            statusLine = blend ? L"Use only if you have GPU headroom and can tolerate extra delay."
                               : L"Mode selected. Press F8 in the game.";
        }
        if (y >= 394 && y < 424)
        {
            adaptive = !adaptive;
            gameLibrary.save();
        }
        if (y >= 548 && y < 588)
        {
            if (segment < 2)
                recorder.start(w, segment == 1);
            else
            {
                error_code ec;
                fs::create_directories(home / L"runs", ec);
                auto page = home / L"runs" / L"index.html";
                if (fs::is_regular_file(page, ec))
                    ShellExecute(w, L"open", page.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
                else
                    statusLine = L"No results yet. Start the game and choose Test game only.";
            }
        }
        InvalidateRect(w, nullptr, FALSE);
        return 0;
    }
    case WM_TIMER:
        if (a == 5)
        {
            if (!armUntil || GetTickCount64() >= armUntil || active)
            {
                if (armUntil)
                    statusLine = L"Timed out. Select the running game's EXE, or use F8 in game.";
                armUntil = 0;
                KillTimer(w, 5);
                return 0;
            }
            auto g = GetForegroundWindow();
            DWORD pid = 0;
            if (!g || g == w || !GetWindowThreadProcessId(g, &pid) || pid == GetCurrentProcessId())
                return 0;
            winrt::handle process{OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)};
            DWORD count = 32768;
            wchar_t exe[32768];
            if (process && QueryFullProcessImageName(process.get(), 0, exe, &count) &&
                !_wcsicmp(exe, pathName.c_str()) && g == GetForegroundWindow())
                begin(g);
            return 0;
        }
        if (test && a == 4)
        {
            KillTimer(w, 4);
            baselineHit = WindowFromPoint({400, 296});
            begin(w);
            return 0;
        }
        if (test && a == 2)
        {
            if (GetTickCount64() % 100 < 50)
                statusLine = L"Capture test";
            else
                statusLine = L"Frame test";
            InvalidateRect(w, nullptr, FALSE);
            return 0;
        }
        if (test && (a == 3 || a == 7))
        {
            if (a == 3 &&
                (!testPixels || !testHit || !overlayHit || (!compositor && frames < 5) || (blend && mixed < 1)))
                return 0;
            stopNow = true;
            return 0;
        }
        if (test && a == 6)
        {
            // An opaque marker at source (330,305) should land at (400,296)
            // in the 800x640 letterboxed output. The uncovered panel marker
            // is deliberately offset. No input events are sent.
            POINT point{400, 296};
            HDC desktop = GetDC(nullptr);
            COLORREF pixel = GetPixel(desktop, point.x, point.y);
            ReleaseDC(nullptr, desktop);
            if (abs(int(GetRValue(pixel)) - 208) < 25 && abs(int(GetGValue(pixel)) - 53) < 25 &&
                abs(int(GetBValue(pixel)) - 148) < 25)
            {
                testPixels = true;
                auto hit = WindowFromPoint(point);
                if (hit == testOutput)
                    panelSawOverlay = true;
                if (baselineHit && hit == baselineHit)
                    testHit = true;
            }
            return 0;
        }
        sample();
        recorder.poll();
        if (!IsIconic(w) && !active)
            InvalidateRect(w, nullptr, FALSE);
        return 0;
    case WM_HOTKEY: {
        if (active)
        {
            stopNow = true;
            return 0;
        }
        HWND g = GetForegroundWindow();
        DWORD pid = 0;
        GetWindowThreadProcessId(g, &pid);
        if (!g || pid == GetCurrentProcessId() || g == GetShellWindow() || g == GetDesktopWindow())
        {
            statusLine = L"Focus the game first, then press F8.";
            return 0;
        }
        begin(g);
        return 0;
    }
    case done:
        worker.join();
        active = false;
        statusLine = errorText.empty()
                         ? (compositor ? L"Windows scaling stopped."
                                       : L"Stopped   /   " + to_wstring(frames) + L" source, " + to_wstring(mixed) +
                                             L" blends, " + to_wstring(skipped) + L" stale frames skipped")
                         : errorText;
        if (test)
        {
            wofstream log(home / L"test.log");
            log << L"Visible marker " << testPixels << L", underlying window hit " << testHit << L", panel saw overlay "
                << panelSawOverlay << L", output-thread hit " << overlayHit << L", layered " << layeredOk << endl;
            log << statusLine << L"  " << widthNow << L"x" << heightNow << L" GPU " << gpu << endl;
            DestroyWindow(w);
        }
        return 0;
    case WM_DESTROY:
        stopNow = true;
        if (worker.joinable())
            worker.join();
        PostQuitMessage(test && (!testPixels || !testHit || !overlayHit || !layeredOk || panelSawOverlay ||
                                 (compositor ? widthNow < 1 : (frames < 5 || (blend && mixed < 1))) ||
                                 !errorText.empty())
                            ? 1
                            : 0);
        return 0;
    }
    return DefWindowProc(w, msg, a, b);
}
LRESULT CALLBACK outputProc(HWND w, UINT msg, WPARAM a, LPARAM b)
{
    if (msg == WM_NCHITTEST)
        return HTTRANSPARENT;
    if (msg == WM_MOUSEACTIVATE)
        return MA_NOACTIVATE;
    if (msg == WM_CLOSE)
    {
        stopNow = true;
        return 0;
    }
    return DefWindowProc(w, msg, a, b);
}
int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, LPWSTR args, int)
{
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    init_apartment(apartment_type::single_threaded);
    wchar_t exe[32768];
    GetModuleFileName(nullptr, exe, 32768);
    home = fs::path(exe).parent_path();
    compositor = wstring(args) == L"--test-dwm";
    sharp = wstring(args) == L"--test-detail";
    test = sharp || compositor || wstring(args) == L"--test" || wstring(args) == L"--test-scale";
    Ptr<IDXGIFactory1> f;
    Ptr<IDXGIAdapter1> ad;
    if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(f.put()))) && SUCCEEDED(f->EnumAdapters1(0, ad.put())))
    {
        DXGI_ADAPTER_DESC1 info{};
        ad->GetDesc1(&info);
        gpuName = info.Description;
        integrated = info.DedicatedVideoMemory < 1024ULL * 1024 * 1024;
    }
    if (!test)
        compositor = integrated;
    if (!test)
    {
        gameLibrary.open();
        if (!gameLibrary.recent.empty() && !*args)
        {
            auto recent = gameLibrary.recent.front();
            error_code ec;
            if (fs::is_regular_file(recent, ec) && !_wcsicmp(fs::path(recent).extension().c_str(), L".exe"))
                gameLibrary.select(recent);
        }
    }
    PdhOpenQuery(nullptr, 0, &query);
    PdhAddEnglishCounter(query, LR"(\GPU Engine(*)\Utilization Percentage)", 0, &counter);
    sample();
    WNDCLASS wc{};
    wc.hInstance = instance;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.lpfnWndProc = outputProc;
    wc.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH);
    wc.lpszClassName = L"GlideOutput";
    RegisterClass(&wc);
    wc.lpfnWndProc = proc;
    wc.lpszClassName = L"GlidePanel";
    RegisterClass(&wc);
    DWORD style = WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    RECT r{0, 0, 660, 660};
    AdjustWindowRect(&r, style, FALSE);
    panel = CreateWindowEx(WS_EX_ACCEPTFILES, wc.lpszClassName, L"Glide  /  Local game scaler", style, CW_USEDEFAULT,
                           CW_USEDEFAULT, r.right - r.left, r.bottom - r.top, nullptr, nullptr, instance, nullptr);
    if (!panel)
        return 2;
    if (test)
        SetWindowPos(panel, HWND_TOPMOST, 180, 60, 0, 0, SWP_NOSIZE);
    BOOL dark = TRUE;
    DwmSetWindowAttribute(panel, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof dark);
    shortcut = !test && RegisterHotKey(panel, 1, MOD_NOREPEAT, VK_F8);
    if (!test && !shortcut)
        statusLine = L"Hotkey unavailable. Close other Glide instances and restart.";
    ShowWindow(panel, SW_SHOW);
    UpdateWindow(panel);
    SetTimer(panel, 1, 1000, nullptr);
    if (test)
    {
        blend = wstring(args) == L"--test";
        SetTimer(panel, 2, 40, nullptr);
        SetTimer(panel, 3, 3500, nullptr);
        SetTimer(panel, 7, 12000, nullptr);
        SetTimer(panel, 4, 500, nullptr);
        SetTimer(panel, 6, 300, nullptr);
    }
    else if (*args)
    {
        int n;
        auto v = CommandLineToArgvW(GetCommandLineW(), &n);
        if (n > 1)
            choose(v[1]);
        LocalFree(v);
    }
    MSG msg;
    while (GetMessage(&msg, nullptr, 0, 0) > 0)
    {
        TranslateMessage(&msg);
        DispatchMessage(&msg);
    }
    if (query)
        PdhCloseQuery(query);
    uninit_apartment();
    return int(msg.wParam);
}
