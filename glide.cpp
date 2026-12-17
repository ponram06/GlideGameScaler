#define NOMINMAX
#include <windows.h>
#include <windowsx.h>
#include <algorithm>
#include <atomic>
#include <avrt.h>
#include <chrono>
#include <cmath>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dcomp.h>
#include <dwmapi.h>
#include <dxgi1_3.h>
#include <filesystem>
#include <fstream>
#include <map>
#include <mmsystem.h>
#include <mutex>
#include <pdh.h>
#include <powrprof.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <sstream>
#include <thread>
#include <tlhelp32.h>
#include <vector>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>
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

#include "display.h"
#include "shaders.h"

HWND panel, source;
ULONGLONG armUntil = 0;
bool shortcut = false;
bool test = false;
bool testPixels = false, testHit = false;
atomic<bool> overlayHit{}, layeredOk{};
atomic<HWND> testOutput{};
bool panelSawOverlay = false;
HWND baselineHit{};

wstring gpuName = L"Graphics Adapter", pathName;
wstring statusLine = L"Ready   /   Focus any windowed game and press F8.";
fs::path home;

atomic<int> gpu{-1}, frames{}, mixed{}, widthNow{}, heightNow{}, outWidthNow{}, outHeightNow{}, skipped{};
atomic<int> liveGameFps{}, liveOutFps{}, liveFrameMs{};
atomic<bool> flowPausedGpu{}, stopNow{};
int cpu = -1, ram = 0, gb = 0, freeGbTenths = 0, displayHz = 60, cpuCores = 0;
bool active = false, integrated = false;

static constexpr int kHistCap = 60;
vector<int> cpuHist, gpuHist;
HICON gameIcon = nullptr;
bool inTray = false;
int hoverId = 0;
bool trackingMouse = false;
bool manualPauseUntilSwitch = false;
int autoWatchStreak = 0;

// Safety power scheme restoration handle for unexpected exits.
GUID savedPowerScheme{};
bool hasSavedPowerScheme = false;
void restoreSavedPowerScheme()
{
    if (hasSavedPowerScheme)
    {
        PowerSetActiveScheme(nullptr, &savedPowerScheme);
        hasSavedPowerScheme = false;
    }
}

// Profile-controlled settings (declared before profiles.h / recorder.h)
enum class ScaleMode : int
{
    FSR1 = 0,
    FastSharp = 1,
    Flow = 2,
    Display = 3,
    Windows = 4
};
ScaleMode scaleMode = ScaleMode::FSR1;
int defaultTargetFps() { return displayHz >= 110 ? 36 : 30; }
bool adaptive = false, sceneryBoost = true, gameBoost = true, showHud = true, autoWatch = false;
int sharpLevel = 1, targetFps = 36;

#include "profiles.h"
#include "recorder.h"

DisplaySession displaySession;

void loadGameIcon(const wstring &exePath)
{
    if (gameIcon)
    {
        DestroyIcon(gameIcon);
        gameIcon = nullptr;
    }
    if (exePath.empty())
        return;
    SHFILEINFOW sfi{};
    if (SHGetFileInfoW(exePath.c_str(), 0, &sfi, sizeof(sfi), SHGFI_ICON | SHGFI_LARGEICON))
        gameIcon = sfi.hIcon;
}

void checkTestOutput(HWND out)
{
    if (!test || !IsWindowVisible(out))
        return;
    testOutput = out;
    LONG_PTR flags = GetWindowLongPtr(out, GWL_EXSTYLE);
    constexpr DWORD required = WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE;
    if ((flags & WS_EX_NOREDIRECTIONBITMAP) != 0)
    {
        layeredOk = (flags & required) == required;
    }
    else
    {
        BYTE alpha = 0;
        DWORD mask = 0;
        layeredOk = (flags & required) == required && GetLayeredWindowAttributes(out, nullptr, &alpha, &mask) &&
                    alpha == 255 && (mask & LWA_ALPHA);
    }
    if (baselineHit && WindowFromPoint({400, 296}) == baselineHit)
        overlayHit = true;
}

double milliseconds()
{
    using namespace std::chrono;
    return duration<double, milli>(steady_clock::now().time_since_epoch()).count();
}

void sleepUntilMs(double targetMs)
{
    double rem = targetMs - milliseconds();
    if (rem <= 0.2)
        return;
    if (rem > 2.0)
        Sleep(DWORD(rem - 1.5));
    while (milliseconds() < targetMs && !stopNow)
        YieldProcessor();
}

thread worker;
wstring errorText;
constexpr UINT doneMsg = WM_APP + 1;
constexpr UINT trayMsg = WM_APP + 2;
PDH_HQUERY query{};
PDH_HCOUNTER counter{};

void sample()
{
    MEMORYSTATUSEX mem{sizeof(mem)};
    GlobalMemoryStatusEx(&mem);
    ram = int(mem.dwMemoryLoad);
    gb = int(round(mem.ullTotalPhys / 1073741824.0));
    freeGbTenths = int(round(mem.ullAvailPhys / 107374182.4));

    static ULARGE_INTEGER prev{}, idlePrev{};
    FILETIME i, k, u;
    GetSystemTimes(&i, &k, &u);
    auto val = [](FILETIME f) { return (uint64_t(f.dwHighDateTime) << 32) + f.dwLowDateTime; };
    auto t = val(k) + val(u);
    if (prev.QuadPart && t > prev.QuadPart)
        cpu = clamp(int(100.0 - 100.0 * (val(i) - idlePrev.QuadPart) / (t - prev.QuadPart)), 0, 100);
    prev.QuadPart = t;
    idlePrev.QuadPart = val(i);

    gpu = -1;
    if (counter && !PdhCollectQueryData(query))
    {
        DWORD n = 0, count = 0;
        PdhGetFormattedCounterArrayW(counter, PDH_FMT_DOUBLE, &n, &count, nullptr);
        if (n)
        {
            vector<BYTE> buf(n);
            auto a = (PDH_FMT_COUNTERVALUE_ITEM_W *)buf.data();
            if (!PdhGetFormattedCounterArrayW(counter, PDH_FMT_DOUBLE, &n, &count, a))
            {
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
        }
    }

    if (cpu >= 0)
    {
        cpuHist.push_back(cpu);
        if (cpuHist.size() > kHistCap)
            cpuHist.erase(cpuHist.begin());
    }
    if (gpu >= 0)
    {
        gpuHist.push_back(gpu.load());
        if (gpuHist.size() > kHistCap)
            gpuHist.erase(gpuHist.begin());
    }
}

Ptr<ID3DBlob> compileShader(const char *entry, const char *type)
{
    Ptr<ID3DBlob> code, err;
    HRESULT hr = D3DCompile(kGlideShaders, strlen(kGlideShaders), "glide_shaders.hlsl", nullptr, nullptr, entry, type,
                            D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, code.put(), err.put());
    if (FAILED(hr))
    {
        if (err)
        {
            string msg((const char *)err->GetBufferPointer(), err->GetBufferSize());
            wstring wmsg(msg.begin(), msg.end());
            throw hresult_error(hr, wmsg);
        }
        check_hresult(hr);
    }
    return code;
}

RECT clientRectScreen(HWND w)
{
    RECT r{};
    GetClientRect(w, &r);
    MapWindowPoints(w, nullptr, (POINT *)&r, 2);
    return r;
}

// Scoped process, EcoQoS, power plan, GPU priority, MMCSS, timer, and cursor containment guard.
struct BoostGuard
{
    bool timerSet = false;
    DWORD oldSelfPriority = NORMAL_PRIORITY_CLASS;
    HANDLE mmcssTask = nullptr;
    winrt::handle gameProc;
    DWORD oldGamePriority = NORMAL_PRIORITY_CLASS;
    bool boostedGame = false;
    bool clippedCursor = false;
    bool execStateSet = false;

    static void disableEcoQos(HANDLE proc)
    {
        PROCESS_POWER_THROTTLING_STATE pts{};
        pts.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
        pts.ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED;
        pts.StateMask = 0;
        SetProcessInformation(proc, ProcessPowerThrottling, &pts, sizeof(pts));
    }

    void enter(HWND game, bool boostGameFlag)
    {
        timerSet = (timeBeginPeriod(1) == TIMERR_NOERROR);
        oldSelfPriority = GetPriorityClass(GetCurrentProcess());
        SetPriorityClass(GetCurrentProcess(), HIGH_PRIORITY_CLASS);
        disableEcoQos(GetCurrentProcess());
        DWORD taskIdx = 0;
        mmcssTask = AvSetMmThreadCharacteristicsW(L"Games", &taskIdx);

        if (boostGameFlag && !test)
        {
            execStateSet = (SetThreadExecutionState(ES_CONTINUOUS | ES_DISPLAY_REQUIRED | ES_SYSTEM_REQUIRED) != 0);
            GUID *curGuid = nullptr;
            if (PowerGetActiveScheme(nullptr, &curGuid) == ERROR_SUCCESS && curGuid)
            {
                if (*curGuid != GUID_MIN_POWER_SAVINGS)
                {
                    savedPowerScheme = *curGuid;
                    if (PowerSetActiveScheme(nullptr, &GUID_MIN_POWER_SAVINGS) == ERROR_SUCCESS)
                        hasSavedPowerScheme = true;
                }
                LocalFree(curGuid);
            }

            DWORD pid = 0;
            GetWindowThreadProcessId(game, &pid);
            if (pid && pid != GetCurrentProcessId())
            {
                gameProc.attach(OpenProcess(PROCESS_SET_INFORMATION | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
                if (gameProc)
                {
                    disableEcoQos(gameProc.get());
                    oldGamePriority = GetPriorityClass(gameProc.get());
                    if (oldGamePriority == NORMAL_PRIORITY_CLASS || oldGamePriority == BELOW_NORMAL_PRIORITY_CLASS)
                    {
                        if (SetPriorityClass(gameProc.get(), ABOVE_NORMAL_PRIORITY_CLASS))
                            boostedGame = true;
                    }
                }
            }
        }
    }

    void updateCursorClip(HWND game, int monW, int monH, bool allowClip)
    {
        if (!allowClip || test)
        {
            releaseCursorClip();
            return;
        }
        RECT c = clientRectScreen(game);
        int cw = c.right - c.left, ch = c.bottom - c.top;
        if (cw <= 0 || ch <= 0 || (cw >= monW && ch >= monH))
        {
            releaseCursorClip();
            return;
        }
        CURSORINFO ci{sizeof(ci)};
        if (GetCursorInfo(&ci) && !(ci.flags & CURSOR_SHOWING) && GetForegroundWindow() == game)
        {
            RECT curClip{};
            GetClipCursor(&curClip);
            if (curClip.left < c.left || curClip.right > c.right || curClip.top < c.top || curClip.bottom > c.bottom)
            {
                if (ClipCursor(&c))
                    clippedCursor = true;
            }
        }
        else
        {
            releaseCursorClip();
        }
    }

    void releaseCursorClip()
    {
        if (clippedCursor)
        {
            ClipCursor(nullptr);
            clippedCursor = false;
        }
    }

    ~BoostGuard()
    {
        releaseCursorClip();
        if (boostedGame && gameProc)
            SetPriorityClass(gameProc.get(), oldGamePriority);
        restoreSavedPowerScheme();
        if (execStateSet)
            SetThreadExecutionState(ES_CONTINUOUS);
        if (mmcssTask)
            AvRevertMmThreadCharacteristics(mmcssTask);
        SetPriorityClass(GetCurrentProcess(), oldSelfPriority);
        if (timerSet)
            timeEndPeriod(1);
    }
};

// Lightweight 340x28 GDI -> RGBA texture HUD badge renderer.
struct HudRenderer
{
    static constexpr int W = 340, H = 28;
    Ptr<ID3D11Texture2D> tex;
    Ptr<ID3D11ShaderResourceView> srv;
    Ptr<ID3D11BlendState> blendState;
    HDC memDc = nullptr;
    HBITMAP dib = nullptr;
    void *bits = nullptr;
    ULONGLONG lastDraw = 0;

    void init(ID3D11Device *d)
    {
        D3D11_TEXTURE2D_DESC td{};
        td.Width = W;
        td.Height = H;
        td.MipLevels = td.ArraySize = td.SampleDesc.Count = 1;
        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        check_hresult(d->CreateTexture2D(&td, nullptr, tex.put()));
        check_hresult(d->CreateShaderResourceView(tex.get(), nullptr, srv.put()));

        D3D11_BLEND_DESC bd{};
        bd.RenderTarget[0].BlendEnable = TRUE;
        bd.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA;
        bd.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
        bd.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
        bd.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
        bd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
        bd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
        bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        check_hresult(d->CreateBlendState(&bd, blendState.put()));

        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth = W;
        bi.bmiHeader.biHeight = -H;
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        bi.bmiHeader.biCompression = BI_RGB;
        HDC screen = GetDC(nullptr);
        memDc = CreateCompatibleDC(screen);
        dib = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
        ReleaseDC(nullptr, screen);
        if (memDc && dib)
            SelectObject(memDc, dib);
    }

    void updateAndDraw(ID3D11DeviceContext *ctx, ID3D11PixelShader *psHud, const wstring &text)
    {
        if (!tex || !bits)
            return;
        ULONGLONG now = GetTickCount64();
        if (now - lastDraw >= 350)
        {
            lastDraw = now;
            uint32_t *px = (uint32_t *)bits;
            for (int y = 0; y < H; ++y)
                for (int x = 0; x < W; ++x)
                    px[y * W + x] = (x == 0 || y == 0 || x == W - 1 || y == H - 1) ? 0xD034455A : 0xCC101620;

            SetBkMode(memDc, TRANSPARENT);
            SetTextColor(memDc, RGB(107, 239, 197));
            auto f = CreateFont(-14, 0, 0, 0, 600, 0, 0, 0, DEFAULT_CHARSET, 0, 0, NONANTIALIASED_QUALITY, 0,
                                L"Segoe UI");
            auto old = SelectObject(memDc, f);
            RECT rc{10, 4, W - 8, H - 3};
            DrawTextW(memDc, text.c_str(), -1, &rc, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
            SelectObject(memDc, old);
            DeleteObject(f);

            for (int i = 0; i < W * H; ++i)
            {
                if ((px[i] & 0x00FFFFFF) != 0x00101620 && (px[i] & 0x00FFFFFF) != 0x0034455A)
                    px[i] |= 0xFF000000;
            }
            ctx->UpdateSubresource(tex.get(), 0, nullptr, bits, W * 4, 0);
        }
        D3D11_VIEWPORT vp{14.0f, 14.0f, float(W), float(H), 0.0f, 1.0f};
        ctx->RSSetViewports(1, &vp);
        ID3D11ShaderResourceView *sv = srv.get();
        ctx->PSSetShaderResources(0, 1, &sv);
        ctx->PSSetShader(psHud, nullptr, 0);
        float bf[4] = {0, 0, 0, 0};
        ctx->OMSetBlendState(blendState.get(), bf, 0xFFFFFFFF);
        ctx->Draw(3, 0);
        ctx->OMSetBlendState(nullptr, bf, 0xFFFFFFFF);
        sv = nullptr;
        ctx->PSSetShaderResources(0, 1, &sv);
    }

    ~HudRenderer()
    {
        if (dib)
            DeleteObject(dib);
        if (memDc)
            DeleteDC(memDc);
    }
};

void mirror(HWND game, HWND out, int W, int H, BoostGuard &boost)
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
            outWidthNow = w;
            outHeightNow = h;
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
        boost.updateCursorClip(game, W, H, gameBoost);
        checkTestOutput(out);
        MsgWaitForMultipleObjectsEx(0, nullptr, 16, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
    }
}

void run(HWND game, ScaleMode mode, bool resize, bool scenery, int sharpLvl, int tgtFps, bool boostFlag, bool hudFlag)
{
    init_apartment(apartment_type::multi_threaded);
    HWND out = nullptr;
    RECT original{}, expected{};
    GetWindowRect(game, &original);
    bool changed = false;
    BoostGuard boost;
    boost.enter(game, boostFlag);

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
            RECT c = clientRectScreen(game), r{};
            GetWindowRect(game, &r);
            int w = int((c.right - c.left) * factor / 2) * 2;
            int h = int((c.bottom - c.top) * factor / 2) * 2;
            if (w < 896 || h < 504 || !(GetWindowLong(game, GWL_STYLE) & WS_THICKFRAME) || IsZoomed(game))
                return false;
            int x = w + r.right - r.left - c.right + c.left;
            int y = h + r.bottom - r.top - c.bottom + c.top;
            if (!SetWindowPos(game, nullptr, m.left + (W - x) / 2, m.top + (H - y) / 2, x, y,
                              SWP_NOACTIVATE | SWP_NOZORDER | SWP_ASYNCWINDOWPOS))
                return false;
            for (int attempt = 0; attempt < 12 && !stopNow; ++attempt)
            {
                Sleep(10);
                RECT now = clientRectScreen(game);
                if (now.right - now.left != c.right - c.left || now.bottom - now.top != c.bottom - c.top)
                    break;
            }
            GetWindowRect(game, &expected);
            changed = true;
            return true;
        };

        RECT start = clientRectScreen(game);
        if (resize && start.right > start.left && start.bottom > start.top)
        {
            double f = min((integrated ? 1280. : 1600.) / (start.right - start.left),
                           (integrated ? 800. : 1000.) / (start.bottom - start.top));
            if (f < .98)
                fit(f);
        }

        if (mode == ScaleMode::Display)
        {
            RECT c = clientRectScreen(game);
            int cw = max<int>(640, c.right - c.left);
            int ch = max<int>(480, c.bottom - c.top);
            widthNow = cw;
            heightNow = ch;
            if (!test)
            {
                if (!displaySession.enter(game, cw, ch))
                    throw hresult_error(E_FAIL, L"No matching display mode for this window size.");
                outWidthNow = displaySession.targetW;
                outHeightNow = displaySession.targetH;
                RECT wr{};
                GetWindowRect(game, &wr);
                RECT cr = clientRectScreen(game);
                int borderL = cr.left - wr.left;
                int borderT = cr.top - wr.top;
                int posX = (cw == displaySession.targetW && ch == displaySession.targetH)
                               ? -borderL
                               : (displaySession.targetW - (wr.right - wr.left)) / 2;
                int posY = (cw == displaySession.targetW && ch == displaySession.targetH)
                               ? -borderT
                               : (displaySession.targetH - (wr.bottom - wr.top)) / 2;
                SetWindowPos(game, nullptr, posX, posY, 0, 0,
                             SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
                GetWindowRect(game, &expected);
                changed = true;
            }
            double graceUntil = milliseconds() + 500.0;
            while (!stopNow && IsWindow(game) && !IsIconic(game) &&
                   (test || milliseconds() < graceUntil || GetForegroundWindow() == game))
            {
                MSG msg;
                while (PeekMessage(&msg, nullptr, 0, 0, PM_REMOVE))
                {
                    TranslateMessage(&msg);
                    DispatchMessage(&msg);
                }
                frames++;
                Sleep(16);
            }
            displaySession.restore();
        }
        else if (mode == ScaleMode::Windows)
        {
            out = CreateWindowEx(WS_EX_NOACTIVATE | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_TRANSPARENT |
                                     WS_EX_LAYERED,
                                 L"GlideOutput", L"Glide output", WS_POPUP, m.left, m.top, W, H, nullptr, nullptr,
                                 GetModuleHandle(nullptr), nullptr);
            if (!out)
                throw_last_error();
            if (!SetLayeredWindowAttributes(out, 0, 255, LWA_ALPHA))
                throw_last_error();
            mirror(game, out, W, H, boost);
        }
        else
        {
            if (!GraphicsCaptureSession::IsSupported())
                throw hresult_error(E_FAIL, L"Windows Graphics Capture unavailable.");

            out = CreateWindowEx(WS_EX_NOACTIVATE | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_TRANSPARENT |
                                     WS_EX_LAYERED | WS_EX_NOREDIRECTIONBITMAP,
                                 L"GlideOutput", L"Glide output", WS_POPUP, m.left, m.top, W, H, nullptr, nullptr,
                                 GetModuleHandle(nullptr), nullptr);
            if (!out)
                throw_last_error();

            Ptr<ID3D11Device> d;
            Ptr<ID3D11DeviceContext> ctx;
            check_hresult(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
                                            D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, d.put(),
                                            nullptr, ctx.put()));
            auto dx = d.as<IDXGIDevice1>();
            dx->SetMaximumFrameLatency(1);
            dx->SetGPUThreadPriority(5);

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

            bool isFlow = (mode == ScaleMode::Flow);
            bool isFsr1 = (mode == ScaleMode::FSR1);

            DXGI_SWAP_CHAIN_DESC1 desc{};
            desc.Width = W;
            desc.Height = H;
            desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            desc.BufferCount = 2;
            desc.SampleDesc.Count = 1;
            desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
            desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
            desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
            desc.Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;

            Ptr<IDXGISwapChain1> swap;
            check_hresult(fac->CreateSwapChainForComposition(d.get(), &desc, nullptr, swap.put()));
            auto paced = swap.as<IDXGISwapChain2>();
            check_hresult(paced->SetMaximumFrameLatency(1));
            winrt::handle ready{paced->GetFrameLatencyWaitableObject()};
            if (!ready)
                throw hresult_error(E_FAIL, L"Display queue unavailable. Try Windows mode.");

            Ptr<IDCompositionDevice> dcomp;
            check_hresult(DCompositionCreateDevice(dx.get(), IID_PPV_ARGS(dcomp.put())));
            Ptr<IDCompositionTarget> dcompTarget;
            check_hresult(dcomp->CreateTargetForHwnd(out, TRUE, dcompTarget.put()));
            Ptr<IDCompositionVisual> dcompVisual;
            check_hresult(dcomp->CreateVisual(dcompVisual.put()));
            check_hresult(dcompVisual->SetContent(swap.get()));
            check_hresult(dcompTarget->SetRoot(dcompVisual.get()));
            check_hresult(dcomp->Commit());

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
                    MSG msg;
                    while (PeekMessage(&msg, nullptr, 0, 0, PM_REMOVE))
                    {
                        TranslateMessage(&msg);
                        DispatchMessage(&msg);
                    }
                    if (milliseconds() > deadline)
                        throw hresult_error(E_FAIL, L"Display stalled. Try Display or Windows mode.");
                }
                return false;
            };

            Ptr<ID3D11Texture2D> back;
            check_hresult(swap->GetBuffer(0, IID_PPV_ARGS(back.put())));
            Ptr<ID3D11RenderTargetView> rt;
            check_hresult(d->CreateRenderTargetView(back.get(), nullptr, rt.put()));

            Ptr<ID3D11VertexShader> vs;
            auto vsCode = compileShader("vsMain", "vs_5_0");
            check_hresult(
                d->CreateVertexShader(vsCode->GetBufferPointer(), vsCode->GetBufferSize(), nullptr, vs.put()));

            auto makePs = [&](const char *entry) {
                Ptr<ID3D11PixelShader> ps;
                auto code = compileShader(entry, "ps_5_0");
                check_hresult(d->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, ps.put()));
                return ps;
            };

            Ptr<ID3D11PixelShader> psEasu, psRcas, psFastSharp, psLuma, psCoarse, psFine, psWarp, psHud;
            if (isFsr1)
            {
                psEasu = makePs("psEasu");
                psRcas = makePs("psRcas");
            }
            else if (isFlow)
            {
                psFastSharp = makePs("psFastSharp");
                psLuma = makePs("psLumaDown");
                psCoarse = makePs("psFlowCoarse");
                psFine = makePs("psFlowFine");
                psWarp = makePs("psFlowWarp");
            }
            else
            {
                psFastSharp = makePs("psFastSharp");
            }
            if (hudFlag && !test)
                psHud = makePs("psHud");

            D3D11_BUFFER_DESC cbd{};
            cbd.ByteWidth = sizeof(ShaderParams);
            cbd.Usage = D3D11_USAGE_DEFAULT;
            cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
            Ptr<ID3D11Buffer> cbuf;
            check_hresult(d->CreateBuffer(&cbd, nullptr, cbuf.put()));

            D3D11_SAMPLER_DESC sd{};
            sd.Filter = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
            sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
            Ptr<ID3D11SamplerState> samLin;
            check_hresult(d->CreateSamplerState(&sd, samLin.put()));
            sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
            Ptr<ID3D11SamplerState> samPt;
            check_hresult(d->CreateSamplerState(&sd, samPt.put()));
            ID3D11SamplerState *sams[] = {samLin.get(), samPt.get()};
            ctx->PSSetSamplers(0, 2, sams);
            ID3D11Buffer *cbs[] = {cbuf.get()};
            ctx->PSSetConstantBuffers(0, 1, cbs);
            ctx->VSSetShader(vs.get(), nullptr, 0);
            ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

            HudRenderer hud;
            if (hudFlag && !test)
                hud.init(d.get());

            Ptr<ID3D11Texture2D> srcTex[2], easuTex, luma4[2], luma8[2], flowCoarse, flowFine, warpTex;
            Ptr<ID3D11ShaderResourceView> srcSrv[2], easuSrv, luma4Srv[2], luma8Srv[2], flowCoarseSrv, flowFineSrv,
                warpSrv;
            Ptr<ID3D11RenderTargetView> easuRtv, luma4Rtv[2], luma8Rtv[2], flowCoarseRtv, flowFineRtv, warpRtv;

            int w = 0, h = 0, vpW = W, vpH = H, vpX = 0, vpY = 0;
            int w4 = 0, h4 = 0, w8 = 0, h8 = 0;
            int index = 0, high = 0, low = 0;
            bool history = false, visible = false, haveSlot = false;
            auto last = milliseconds(), tick = last, adjust = last, fpsTick = last;
            double period = 0, targetMs = 1000.0 / max(15, tgtFps);
            int srcCountTick = 0, outCountTick = 0;
            float sharpVal = sharpLvl == 0 ? 0.35f : sharpLvl == 2 ? 0.90f : 0.65f;
            float clarityVal = scenery ? 1.0f : 0.0f;

            auto makeRtTex = [&](int tw, int th, DXGI_FORMAT fmt, Ptr<ID3D11Texture2D> &t,
                                 Ptr<ID3D11ShaderResourceView> &srv, Ptr<ID3D11RenderTargetView> *rtv) {
                t = nullptr;
                srv = nullptr;
                if (rtv)
                    *rtv = nullptr;
                D3D11_TEXTURE2D_DESC td{};
                td.Width = tw;
                td.Height = th;
                td.MipLevels = td.ArraySize = td.SampleDesc.Count = 1;
                td.Format = fmt;
                td.BindFlags = D3D11_BIND_SHADER_RESOURCE | (rtv ? D3D11_BIND_RENDER_TARGET : 0);
                check_hresult(d->CreateTexture2D(&td, nullptr, t.put()));
                check_hresult(d->CreateShaderResourceView(t.get(), nullptr, srv.put()));
                if (rtv)
                    check_hresult(d->CreateRenderTargetView(t.get(), nullptr, rtv->put()));
            };

            auto setParams = [&](int iw, int ih, int ow, int oh) {
                ShaderParams sp{};
                sp.inW = float(iw);
                sp.inH = float(ih);
                sp.outW = float(ow);
                sp.outH = float(oh);
                sp.invInW = 1.0f / max(1, iw);
                sp.invInH = 1.0f / max(1, ih);
                sp.invOutW = 1.0f / max(1, ow);
                sp.invOutH = 1.0f / max(1, oh);
                sp.sharpness = sharpVal;
                sp.clarity = clarityVal;
                ctx->UpdateSubresource(cbuf.get(), 0, nullptr, &sp, 0, 0);
            };

            auto clearSrvs = [&]() {
                ID3D11ShaderResourceView *nulls[3] = {nullptr, nullptr, nullptr};
                ctx->PSSetShaderResources(0, 3, nulls);
            };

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
                boost.updateCursorClip(game, W, H, boostFlag);

                HANDLE sig = signal->get();
                DWORD waitRes = MsgWaitForMultipleObjectsEx(1, &sig, 32, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
                if (waitRes == WAIT_OBJECT_0 + 1)
                    continue;
                if (waitRes != WAIT_OBJECT_0)
                {
                    if (milliseconds() - last > 3500)
                        throw hresult_error(E_FAIL, L"No new frames. Try SDR windowed mode.");
                    continue;
                }
                if (!haveSlot && !waitSlot())
                    break;
                haveSlot = true;

                auto frame = pool.TryGetNextFrame();
                if (!frame)
                    continue;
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
                double dt = now - last;
                last = now;
                period = period ? .85 * period + .15 * dt : dt;
                liveFrameMs = int(round(period));

                if (now - fpsTick >= 500.0)
                {
                    double elapsedSec = (now - fpsTick) / 1000.0;
                    liveGameFps = int(round(srcCountTick / elapsedSec));
                    liveOutFps = int(round(outCountTick / elapsedSec));
                    srcCountTick = outCountTick = 0;
                    fpsTick = now;
                }

                if (resize && now - tick >= 1000.0)
                {
                    tick = now;
                    high = (period > targetMs * 1.12 && (gpu < 0 || gpu >= 88)) ? high + 1 : 0;
                    low = (period < targetMs * 0.80 && gpu >= 0 && gpu < 78) ? low + 1 : 0;
                    if (now - adjust >= 5000.0 && (high >= 3 || low >= 5))
                    {
                        adjust = now;
                        double f = high ? 0.90 : 1.08;
                        high = low = 0;
                        if ((f < 1.0 || w * 1.08 <= min(W, integrated ? 1280 : 1600)) && fit(f))
                        {
                            history = false;
                            continue;
                        }
                    }
                }

                RECT bounds{};
                if (FAILED(DwmGetWindowAttribute(game, DWMWA_EXTENDED_FRAME_BOUNDS, &bounds, sizeof bounds)))
                    GetWindowRect(game, &bounds);
                auto c = clientRectScreen(game);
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
                    float scale = min(float(W) / w, float(H) / h);
                    outWidthNow = vpW = max(1, int(lround(w * scale)));
                    outHeightNow = vpH = max(1, int(lround(h * scale)));
                    vpX = (W - vpW) / 2;
                    vpY = (H - vpH) / 2;

                    for (int j = 0; j < (isFlow ? 2 : 1); j++)
                        makeRtTex(w, h, desc.Format, srcTex[j], srcSrv[j], nullptr);

                    if (isFsr1)
                        makeRtTex(vpW, vpH, desc.Format, easuTex, easuSrv, &easuRtv);

                    if (isFlow)
                    {
                        w4 = max(8, w / 4);
                        h4 = max(8, h / 4);
                        w8 = max(4, w / 8);
                        h8 = max(4, h / 8);
                        for (int j = 0; j < 2; j++)
                        {
                            makeRtTex(w4, h4, DXGI_FORMAT_R16_FLOAT, luma4[j], luma4Srv[j], &luma4Rtv[j]);
                            makeRtTex(w8, h8, DXGI_FORMAT_R16_FLOAT, luma8[j], luma8Srv[j], &luma8Rtv[j]);
                        }
                        makeRtTex(w8, h8, DXGI_FORMAT_R16G16_FLOAT, flowCoarse, flowCoarseSrv, &flowCoarseRtv);
                        makeRtTex(w4, h4, DXGI_FORMAT_R16G16_FLOAT, flowFine, flowFineSrv, &flowFineRtv);
                        makeRtTex(w, h, desc.Format, warpTex, warpSrv, &warpRtv);
                    }
                }

                Ptr<ID3D11Texture2D> src;
                check_hresult(frame.Surface()
                                  .as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>()
                                  ->GetInterface(IID_PPV_ARGS(src.put())));
                D3D11_BOX box{UINT(x), UINT(y), 0, UINT(x + w), UINT(y + h), 1};
                ctx->CopySubresourceRegion(srcTex[index].get(), 0, 0, 0, 0, src.get(), 0, &box);
                frame.Close();

                if (!visible)
                {
                    ShowWindow(out, SW_SHOWNOACTIVATE);
                    visible = true;
                }

                auto drawHud = [&]() {
                    if (!hudFlag || test || !psHud)
                        return;
                    wstringstream ss;
                    const wchar_t *mName = isFsr1 ? L"FSR1" : isFlow ? (flowPausedGpu ? L"FLOW (PAUSED)" : L"FLOW") : L"FAST";
                    ss << mName << L"   " << liveGameFps.load() << L"->" << liveOutFps.load() << L" FPS   "
                       << liveFrameMs.load() << L"ms";
                    if (gpu >= 0)
                        ss << L"   GPU " << gpu.load() << L"%";
                    hud.updateAndDraw(ctx.get(), psHud.get(), ss.str());
                };

                auto presentInput = [&](ID3D11ShaderResourceView *inputSrv) {
                    if (isFsr1)
                    {
                        auto eRt = easuRtv.get();
                        D3D11_VIEWPORT vp1{0.0f, 0.0f, float(vpW), float(vpH), 0.0f, 1.0f};
                        ctx->RSSetViewports(1, &vp1);
                        ctx->OMSetRenderTargets(1, &eRt, nullptr);
                        setParams(w, h, vpW, vpH);
                        ctx->PSSetShaderResources(0, 1, &inputSrv);
                        ctx->PSSetShader(psEasu.get(), nullptr, 0);
                        ctx->Draw(3, 0);
                        clearSrvs();

                        auto target = rt.get();
                        ctx->OMSetRenderTargets(1, &target, nullptr);
                        float black[4] = {0, 0, 0, 1};
                        ctx->ClearRenderTargetView(target, black);
                        D3D11_VIEWPORT vp2{float(vpX), float(vpY), float(vpW), float(vpH), 0.0f, 1.0f};
                        ctx->RSSetViewports(1, &vp2);
                        ID3D11ShaderResourceView *eSv = easuSrv.get();
                        ctx->PSSetShaderResources(0, 1, &eSv);
                        ctx->PSSetShader(psRcas.get(), nullptr, 0);
                        ctx->Draw(3, 0);
                        clearSrvs();
                    }
                    else
                    {
                        auto target = rt.get();
                        ctx->OMSetRenderTargets(1, &target, nullptr);
                        float black[4] = {0, 0, 0, 1};
                        ctx->ClearRenderTargetView(target, black);
                        D3D11_VIEWPORT vp{float(vpX), float(vpY), float(vpW), float(vpH), 0.0f, 1.0f};
                        ctx->RSSetViewports(1, &vp);
                        setParams(w, h, vpW, vpH);
                        ctx->PSSetShaderResources(0, 1, &inputSrv);
                        ctx->PSSetShader(psFastSharp.get(), nullptr, 0);
                        ctx->Draw(3, 0);
                        clearSrvs();
                    }
                    drawHud();
                    check_hresult(swap->Present(0, 0));
                    outCountTick++;
                };

                if (isFlow)
                {
                    auto l4Rt = luma4Rtv[index].get();
                    D3D11_VIEWPORT vp4{0.0f, 0.0f, float(w4), float(h4), 0.0f, 1.0f};
                    ctx->RSSetViewports(1, &vp4);
                    ctx->OMSetRenderTargets(1, &l4Rt, nullptr);
                    setParams(w, h, w4, h4);
                    ID3D11ShaderResourceView *svSrc = srcSrv[index].get();
                    ctx->PSSetShaderResources(0, 1, &svSrc);
                    ctx->PSSetShader(psLuma.get(), nullptr, 0);
                    ctx->Draw(3, 0);
                    clearSrvs();

                    auto l8Rt = luma8Rtv[index].get();
                    D3D11_VIEWPORT vp8{0.0f, 0.0f, float(w8), float(h8), 0.0f, 1.0f};
                    ctx->RSSetViewports(1, &vp8);
                    ctx->OMSetRenderTargets(1, &l8Rt, nullptr);
                    setParams(w4, h4, w8, h8);
                    ID3D11ShaderResourceView *svL4 = luma4Srv[index].get();
                    ctx->PSSetShaderResources(0, 1, &svL4);
                    ctx->PSSetShader(psLuma.get(), nullptr, 0);
                    ctx->Draw(3, 0);
                    clearSrvs();

                    bool headroom = test || (gpu >= 0 && gpu < 88);
                    flowPausedGpu = !headroom;
                    if (history && headroom && dt >= 16.0 && dt <= 70.0 && abs(dt - period) < period * 0.40)
                    {
                        auto fcRt = flowCoarseRtv.get();
                        ctx->RSSetViewports(1, &vp8);
                        ctx->OMSetRenderTargets(1, &fcRt, nullptr);
                        setParams(w8, h8, w8, h8);
                        ID3D11ShaderResourceView *cSrvs[] = {luma8Srv[index].get(), luma8Srv[1 - index].get()};
                        ctx->PSSetShaderResources(0, 2, cSrvs);
                        ctx->PSSetShader(psCoarse.get(), nullptr, 0);
                        ctx->Draw(3, 0);
                        clearSrvs();

                        auto ffRt = flowFineRtv.get();
                        ctx->RSSetViewports(1, &vp4);
                        ctx->OMSetRenderTargets(1, &ffRt, nullptr);
                        setParams(w4, h4, w8, h8);
                        ID3D11ShaderResourceView *fSrvs[] = {luma4Srv[index].get(), luma4Srv[1 - index].get(),
                                                             flowCoarseSrv.get()};
                        ctx->PSSetShaderResources(0, 3, fSrvs);
                        ctx->PSSetShader(psFine.get(), nullptr, 0);
                        ctx->Draw(3, 0);
                        clearSrvs();

                        auto wRt = warpRtv.get();
                        D3D11_VIEWPORT vpW0{0.0f, 0.0f, float(w), float(h), 0.0f, 1.0f};
                        ctx->RSSetViewports(1, &vpW0);
                        ctx->OMSetRenderTargets(1, &wRt, nullptr);
                        setParams(w, h, w, h);
                        ID3D11ShaderResourceView *wSrvs[] = {srcSrv[index].get(), srcSrv[1 - index].get(),
                                                             flowFineSrv.get()};
                        ctx->PSSetShaderResources(0, 3, wSrvs);
                        ctx->PSSetShader(psWarp.get(), nullptr, 0);
                        ctx->Draw(3, 0);
                        clearSrvs();

                        presentInput(warpSrv.get());
                        mixed++;
                        auto due = now + period * 0.5;
                        if (!waitSlot())
                            break;
                        sleepUntilMs(due);
                    }
                }

                presentInput(srcSrv[index].get());
                checkTestOutput(out);
                haveSlot = false;
                frames++;
                srcCountTick++;
                history = true;
                if (isFlow)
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
        errorText = L"Scaling failed.";
    }

    displaySession.restore();
    if (out)
        DestroyWindow(out);
    RECT r{};
    if (changed && GetWindowRect(game, &r) && EqualRect(&r, &expected))
        SetWindowPos(game, nullptr, original.left, original.top, original.right - original.left,
                     original.bottom - original.top, SWP_NOZORDER | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
    uninit_apartment();
    PostMessage(panel, doneMsg, 0, 0);
}

bool isUtilityExe(const wstring &filenameLower)
{
    static const wchar_t *skip[] = {L"unins",   L"crash",    L"redist",   L"dxsetup", L"vcredist", L"prereq",
                                    L"cleanup", L"contig",   L"reporter", L"touchup", L"activat",  L"unitycrash"};
    for (auto *k : skip)
        if (filenameLower.find(k) != wstring::npos)
            return true;
    return false;
}

void choose(fs::path p)
{
    error_code ec;
    if (fs::is_directory(p, ec))
    {
        vector<fs::path> mainFiles, allFiles;
        for (fs::recursive_directory_iterator it(p, fs::directory_options::skip_permission_denied, ec), end;
             !ec && it != end && allFiles.size() < 120; it.increment(ec))
        {
            if (it.depth() >= 5)
                it.disable_recursion_pending();
            auto f = it->path();
            if (!_wcsicmp(f.extension().c_str(), L".exe"))
            {
                allFiles.push_back(f);
                wstring fn = f.filename().wstring();
                for (auto &ch : fn)
                    ch = towlower(ch);
                if (!isUtilityExe(fn))
                    mainFiles.push_back(f);
            }
        }
        auto &files = mainFiles.empty() ? allFiles : mainFiles;
        if (files.empty())
        {
            statusLine = L"No executable found. Select the game EXE directly.";
            return;
        }
        // Sort shallowest paths and largest executables first so main game EXEs appear at top.
        sort(files.begin(), files.end(), [&](const fs::path &a, const fs::path &b) {
            auto da = distance(a.begin(), a.end()), db = distance(b.begin(), b.end());
            if (da != db)
                return da < db;
            error_code e1, e2;
            return fs::file_size(a, e1) > fs::file_size(b, e2);
        });
        if (files.size() > 30)
            files.resize(30);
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
    {
        gameLibrary.select(p.wstring());
        loadGameIcon(p.wstring());
        manualPauseUntilSwitch = false;
        statusLine = L"Profile loaded for " + p.filename().wstring() + L". Press F8 in game.";
    }
    else
        statusLine = L"Select a Windows executable or a game folder.";
}

void pickRunningGame()
{
    struct RunningItem
    {
        wstring title;
        wstring exePath;
    };
    vector<RunningItem> items;
    struct Ctx
    {
        vector<RunningItem> *list;
        DWORD selfPid;
    } ctx{&items, GetCurrentProcessId()};

    EnumWindows(
        [](HWND w, LPARAM lp) -> BOOL {
            auto *c = (Ctx *)lp;
            if (!IsWindowVisible(w) || IsIconic(w) || GetWindow(w, GW_OWNER))
                return TRUE;
            wchar_t title[256]{};
            if (!GetWindowTextW(w, title, 256) || !*title)
                return TRUE;
            DWORD pid = 0;
            GetWindowThreadProcessId(w, &pid);
            if (!pid || pid == c->selfPid)
                return TRUE;
            winrt::handle p{OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)};
            if (!p)
                return TRUE;
            wchar_t exe[32768]{};
            DWORD len = 32768;
            if (!QueryFullProcessImageNameW(p.get(), 0, exe, &len))
                return TRUE;
            fs::path ep(exe);
            auto fn = ep.filename().wstring();
            if (!_wcsicmp(fn.c_str(), L"ApplicationFrameHost.exe") || !_wcsicmp(fn.c_str(), L"TextInputHost.exe") ||
                !_wcsicmp(fn.c_str(), L"explorer.exe"))
                return TRUE;
            for (auto &ex : *c->list)
                if (!_wcsicmp(ex.exePath.c_str(), exe))
                    return TRUE;
            c->list->push_back({wstring(title) + L"  (" + fn + L")", exe});
            return TRUE;
        },
        (LPARAM)&ctx);

    if (items.empty())
    {
        statusLine = L"No active desktop windows found. Open your game first.";
        return;
    }
    HMENU menu = CreatePopupMenu();
    for (size_t i = 0; i < items.size(); ++i)
        AppendMenu(menu, MF_STRING, i + 1, items[i].title.c_str());
    POINT pt;
    GetCursorPos(&pt);
    int n = TrackPopupMenu(menu, TPM_RETURNCMD, pt.x, pt.y, 0, panel, nullptr);
    DestroyMenu(menu);
    if (n > 0 && size_t(n) <= items.size())
        choose(items[n - 1].exePath);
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
    widthNow = heightNow = outWidthNow = outHeightNow = 0;
    liveGameFps = liveOutFps = liveFrameMs = 0;
    flowPausedGpu = false;
    source = g;
    stopNow = false;
    active = true;
    frames = 0;
    mixed = 0;
    errorText.clear();
    skipped = 0;
    worker = thread(run, g, scaleMode, adaptive, sceneryBoost, sharpLevel, targetFps, gameBoost, showHud);
}

void toggleTray(HWND w, bool hide)
{
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = w;
    nid.uID = 1;
    if (hide && !inTray)
    {
        nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
        nid.uCallbackMessage = trayMsg;
        nid.hIcon = LoadIcon(nullptr, IDI_APPLICATION);
        wcscpy_s(nid.szTip, L"Glide Game Scaler (F8 to toggle)");
        if (Shell_NotifyIconW(NIM_ADD, &nid))
        {
            inTray = true;
            ShowWindow(w, SW_HIDE);
        }
    }
    else if (!hide && inTray)
    {
        Shell_NotifyIconW(NIM_DELETE, &nid);
        inTray = false;
        ShowWindow(w, SW_SHOW);
        SetForegroundWindow(w);
    }
}

constexpr int PANEL_W = 760, PANEL_H = 780;
constexpr COLORREF bg = RGB(13, 18, 27), card = RGB(24, 32, 46), cardHover = RGB(36, 48, 68),
                   cardHi = RGB(33, 47, 67), mint = RGB(107, 239, 197), mintHover = RGB(138, 246, 212),
                   cyan = RGB(96, 185, 255), amber = RGB(255, 184, 108), ink = RGB(240, 244, 250),
                   muted = RGB(160, 178, 200), borderCol = RGB(42, 54, 74);

enum HitId
{
    HIT_NONE = 0,
    HIT_AUTOTUNE = 1,
    HIT_TRAY = 2,
    HIT_RUNNING = 3,
    HIT_RECENT = 4,
    HIT_EXE = 5,
    HIT_FOLDER = 6,
    HIT_LAUNCH = 7,
    HIT_MODE_BASE = 10, // 10..14
    HIT_SCENERY = 20,
    HIT_SHARP = 21,
    HIT_BOOST = 22,
    HIT_AUTOWATCH = 23,
    HIT_HUD = 24,
    HIT_TARGET_FPS = 30,
    HIT_ADAPTIVE = 31,
    HIT_START = 40,
    HIT_BENCH_GAME = 50,
    HIT_BENCH_SCALE = 51,
    HIT_BENCH_RESULTS = 52
};

struct HitBox
{
    int id;
    RECT rc;
};

const vector<HitBox> &layoutHits()
{
    static const vector<HitBox> boxes = [] {
        vector<HitBox> v;
        v.push_back({HIT_AUTOTUNE, {484, 20, 124, 52}});
        v.push_back({HIT_TRAY, {618, 20, 116, 52}});

        v.push_back({HIT_RUNNING, {522, 184, 618, 212}});
        v.push_back({HIT_RECENT, {628, 184, 718, 212}});

        v.push_back({HIT_EXE, {42, 232, 254, 270}});
        v.push_back({HIT_FOLDER, {274, 232, 486, 270}});
        v.push_back({HIT_LAUNCH, {506, 232, 718, 270}});

        for (int i = 0; i < 5; ++i)
        {
            int x = 26 + 143 * i;
            v.push_back({HIT_MODE_BASE + i, {x, 314, x + 135, 364}});
        }

        v.push_back({HIT_SCENERY, {26, 404, 174, 438}});
        v.push_back({HIT_SHARP, {182, 404, 304, 438}});
        v.push_back({HIT_BOOST, {312, 404, 456, 438}});
        v.push_back({HIT_AUTOWATCH, {464, 404, 608, 438}});
        v.push_back({HIT_HUD, {616, 404, 734, 438}});

        v.push_back({HIT_TARGET_FPS, {474, 456, 618, 488}});
        v.push_back({HIT_ADAPTIVE, {628, 456, 734, 488}});

        v.push_back({HIT_START, {542, 513, 716, 547}});

        for (int i = 0; i < 3; ++i)
        {
            int x = 26 + 240 * i;
            v.push_back({HIT_BENCH_GAME + i, {x, 624, x + 228, 664}});
        }
        return v;
    }();
    return boxes;
}

int hitTest(int x, int y)
{
    POINT pt{x, y};
    for (const auto &b : layoutHits())
        if (PtInRect(&b.rc, pt))
            return b.id;
    return HIT_NONE;
}

void paint(HWND w)
{
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(w, &ps);
    HDC h = CreateCompatibleDC(dc);
    auto bmp = CreateCompatibleBitmap(dc, PANEL_W, PANEL_H);
    auto prev = SelectObject(h, bmp);
    SetBkMode(h, TRANSPARENT);

    auto box = [&](int x, int y, int a, int b, COLORREF color, int radius = 12, COLORREF stroke = 0) {
        auto brush = CreateSolidBrush(color);
        auto old = SelectObject(h, brush);
        HPEN pen = stroke ? CreatePen(PS_SOLID, 1, stroke) : (HPEN)GetStockObject(NULL_PEN);
        auto oldPen = SelectObject(h, pen);
        RoundRect(h, x, y, x + a, y + b, radius, radius);
        SelectObject(h, old);
        SelectObject(h, oldPen);
        if (stroke)
            DeleteObject(pen);
        DeleteObject(brush);
    };
    auto label = [&](int x, int y, int width, wstring s, int size = 15, COLORREF color = ink, bool bold = false,
                     UINT align = DT_LEFT) {
        auto f = CreateFont(-size, 0, 0, 0, bold ? 600 : 400, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0,
                            L"Segoe UI");
        auto old = SelectObject(h, f);
        SetTextColor(h, color);
        RECT r{x, y, x + width, y + size + 10};
        DrawText(h, s.c_str(), -1, &r, DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX | align);
        SelectObject(h, old);
        DeleteObject(f);
    };

    box(-10, -10, PANEL_W + 20, PANEL_H + 20, bg, 0);
    label(26, 14, 180, L"Glide", 32, ink, true);
    label(132, 26, 330,
          recorder.process ? L"BENCHMARK ACTIVE"
          : integrated     ? L"INTEL / INTEGRATED GPU  •  LOCAL"
                           : L"DISCRETE GPU  •  LOCAL",
          13, mint, true);

    box(484, 20, 124, 32, hoverId == HIT_AUTOTUNE ? cardHi : card, 9, borderCol);
    label(484, 26, 124, L"Auto Tune", 14, mint, true, DT_CENTER);
    box(618, 20, 116, 32, hoverId == HIT_TRAY ? cardHover : card, 9, borderCol);
    label(618, 26, 116, L"Hide to Tray", 14, muted, true, DT_CENTER);

    wstring freeStr = to_wstring(freeGbTenths / 10) + L"." + to_wstring(freeGbTenths % 10) + L" GB free";
    label(28, 56, 706,
          gpuName + L"  •  " + to_wstring(cpuCores) + L" threads  •  " + to_wstring(gb) + L" GB (" + freeStr +
              L")  •  " + to_wstring(GetSystemMetrics(SM_CXSCREEN)) + L"×" + to_wstring(GetSystemMetrics(SM_CYSCREEN)) +
              L" @ " + to_wstring(displayHz) + L"Hz",
          14, freeGbTenths < 15 ? amber : muted);

    // 3 Metric Cards + 60-sample Live Sparkline Card
    int vals[] = {cpu, gpu.load(), ram};
    const wchar_t *keys[] = {L"CPU", L"GPU 3D", L"RAM"};
    for (int i = 0; i < 3; i++)
    {
        int x = 26 + 162 * i;
        box(x, 88, 152, 68, card, 12, borderCol);
        label(x + 14, 102, 70, keys[i], 13, muted, true);
        label(x + 76, 97, 64, vals[i] < 0 ? L"—" : to_wstring(vals[i]) + L"%", 22, ink, true, DT_RIGHT);
        box(x + 14, 140, 124, 5, bg, 4);
        if (vals[i] > 0)
            box(x + 14, 140, 124 * vals[i] / 100, 5, vals[i] > 90 ? amber : (i == 0 ? cyan : mint), 4);
    }

    // Live CPU/GPU Sparkline
    {
        int sx = 512, sy = 88, sw = 222, sh = 68;
        box(sx, sy, sw, sh, card, 12, borderCol);
        label(sx + 12, sy + 7, 110, L"LOAD TREND", 11, muted, true);
        label(sx + 120, sy + 7, 90, L"CPU  /  GPU", 11, mint, true, DT_RIGHT);
        auto drawSeries = [&](const vector<int> &hist, COLORREF col) {
            if (hist.size() < 2)
                return;
            HPEN pen = CreatePen(PS_SOLID, 2, col);
            auto oldP = SelectObject(h, pen);
            int n = int(hist.size());
            for (int k = 0; k < n; ++k)
            {
                int px = sx + 12 + (sw - 24) * k / max(1, kHistCap - 1);
                int py = sy + sh - 10 - (sh - 32) * clamp(hist[k], 0, 100) / 100;
                if (k == 0)
                    MoveToEx(h, px, py, nullptr);
                else
                    LineTo(h, px, py);
            }
            SelectObject(h, oldP);
            DeleteObject(pen);
        };
        drawSeries(cpuHist, cyan);
        drawSeries(gpuHist, mint);
    }

    // Game Library Card
    box(26, 170, 708, 112, card, 14, borderCol);
    if (gameIcon)
        DrawIconEx(h, 42, 184, gameIcon, 34, 34, 0, nullptr, DI_NORMAL);
    else
    {
        box(42, 184, 34, 34, cardHi, 8);
        label(42, 190, 34, L"G", 18, mint, true, DT_CENTER);
    }

    label(88, 182, 420,
          pathName.empty() ? L"No game selected — pick Running, EXE, or drop folder"
                           : fs::path(pathName).filename().wstring(),
          16, ink, true);
    label(88, 204, 420,
          pathName.empty() ? L"Supports any DX11/DX12 windowed game"
                           : fs::path(pathName).parent_path().wstring(),
          12, muted);

    box(522, 184, 96, 28, hoverId == HIT_RUNNING ? cardHi : bg, 8, borderCol);
    label(522, 189, 96, L"Running ▾", 14, mint, true, DT_CENTER);
    box(628, 184, 90, 28, hoverId == HIT_RECENT ? cardHi : bg, 8, borderCol);
    label(628, 189, 90, L"Recent ▾", 14, mint, true, DT_CENTER);

    const wchar_t *names[] = {L"Select EXE", L"Open folder", L"Launch game"};
    for (int i = 0; i < 3; i++)
    {
        int x = 42 + i * 232;
        bool isLaunch = (i == 2);
        bool hov = (hoverId == HIT_EXE + i);
        box(x, 232, 212, 38, isLaunch ? (hov ? mintHover : mint) : (hov ? cardHover : bg), 10,
            isLaunch ? 0 : borderCol);
        label(x, 241, 212, names[i], 15, isLaunch ? bg : ink, true, DT_CENTER);
    }

    // Scaling Mode Selector (5 cards)
    label(28, 294, 600, L"SCALING & SMOOTHNESS ENGINE", 12, muted, true);
    const wchar_t *modes[] = {L"FSR 1.0", L"Fast Sharp", L"Motion Flow", L"Display", L"Windows"};
    const wchar_t *subModes[] = {L"EASU + RCAS", L"1-Pass CAS", L"Optical Flow", L"0-Lag Native", L"DWM Fallback"};
    int selected = int(scaleMode);
    for (int i = 0; i < 5; ++i)
    {
        int x = 26 + 143 * i;
        bool sel = (i == selected);
        bool hov = (hoverId == HIT_MODE_BASE + i);
        box(x, 314, 135, 50, sel ? (hov ? mintHover : mint) : (hov ? cardHover : card), 10, sel ? 0 : borderCol);
        label(x, 320, 135, modes[i], 15, sel ? bg : ink, true, DT_CENTER);
        label(x, 341, 135, subModes[i], 12, sel ? RGB(20, 40, 38) : muted, false, DT_CENTER);
    }
    const wchar_t *modeDesc[] = {
        L"AMD FSR 1.0 (EASU + RCAS) via DirectComposition: crisp edges & textures with zero GDI redirection lag.",
        L"1-pass Catmull-Rom + CAS via DirectComposition: fast sharpness with minimal integrated-GPU bandwidth.",
        L"2-level GPU Optical Flow interpolation + CAS. Auto-pauses if GPU >= 88% so base FPS never drops.",
        L"Native hardware display switch (1280×720/800 @ 144Hz): zero capture overhead & zero mouse lag.",
        L"Windows DWM live thumbnail compositor fallback if capture is blocked."};
    label(28, 372, 706, modeDesc[selected], 13, muted);

    // Visual & Optimization Pills
    const wchar_t *sharpNames[] = {L"Sharp: Low", L"Sharp: Med", L"Sharp: High"};
    struct Pill
    {
        int id, x, y, w;
        wstring text;
        bool on;
    };
    Pill pills[] = {
        {HIT_SCENERY, 26, 404, 148, wstring(L"Scenery: ") + (sceneryBoost ? L"ON" : L"OFF"), sceneryBoost},
        {HIT_SHARP, 182, 404, 122, sharpNames[sharpLevel], true},
        {HIT_BOOST, 312, 404, 144, wstring(L"Boost: ") + (gameBoost ? L"ON" : L"OFF"), gameBoost},
        {HIT_AUTOWATCH, 464, 404, 144, wstring(L"Auto-Watch: ") + (autoWatch ? L"ON" : L"OFF"), autoWatch},
        {HIT_HUD, 616, 404, 118, wstring(L"HUD: ") + (showHud ? L"ON" : L"OFF"), showHud},
    };
    for (auto &pl : pills)
    {
        bool hov = (hoverId == pl.id);
        box(pl.x, pl.y, pl.w, 34, hov ? cardHover : (pl.on ? cardHi : card), 9, pl.on ? mint : borderCol);
        label(pl.x, pl.y + 7, pl.w, pl.text, 13, pl.on ? mint : muted, true, DT_CENTER);
    }

    // Adaptive Resolution Row
    label(28, 462, 430, L"Adapt game window size automatically to hold Target FPS", 15, ink);
    box(474, 456, 144, 32, hoverId == HIT_TARGET_FPS ? cardHover : card, 9, borderCol);
    label(474, 462, 144, L"Target: " + to_wstring(targetFps) + L" FPS", 14, mint, true, DT_CENTER);
    box(628, 456, 106, 32, adaptive ? (hoverId == HIT_ADAPTIVE ? mintHover : mint) : (hoverId == HIT_ADAPTIVE ? cardHover : card),
        9, adaptive ? 0 : borderCol);
    label(628, 462, 106, adaptive ? L"ON" : L"OFF", 14, adaptive ? bg : muted, true, DT_CENTER);

    // Hotkey / Start Scaling Card
    box(26, 504, 708, 76, card, 14, borderCol);
    label(44, 514, 480,
          shortcut ? L"F8     Toggle scaling in active game" : L"Hotkey busy   /   Use Start scaling", 17, mint, true);
    box(542, 513, 174, 34, hoverId == HIT_START ? mintHover : mint, 10);
    label(542, 520, 174, armUntil ? L"Cancel start" : L"Start scaling", 15, bg, true, DT_CENTER);

    wstring fn = pathName.empty() ? L"" : fs::path(pathName).filename().wstring();
    for (auto &ch : fn)
        ch = towlower(ch);
    label(44, 551, 672,
          (fn == L"u4.exe" || fn == L"u4-l.exe" || fn == L"tll.exe")
              ? L"Uncharted tip: Windowed 1280×720, 80% Render Scale, FSR2 Off, V-Sync Off (try FSR 1.0 or Display)."
              : L"Use Windowed SDR smaller than screen. Alt + Tab or F8 restores cleanly.",
          13, muted);

    // Benchmark Row
    label(28, 598, 600, L"BENCHMARK    /    45 SECONDS (INTEL PRESENTMON)", 12, muted, true);
    const wchar_t *actions[] = {L"Test game only", L"Test scaling", L"Results"};
    for (int i = 0; i < 3; ++i)
    {
        int x = 26 + 240 * i;
        bool hov = (hoverId == HIT_BENCH_GAME + i);
        box(x, 624, 228, 40, hov ? cardHover : card, 10, borderCol);
        label(x, 634, 228, actions[i], 15, mint, true, DT_CENTER);
    }

    // Status Footer
    box(26, 684, 708, 46, card, 12, active ? mint : borderCol);
    wstring foot = statusLine;
    if (active)
    {
        foot = L"ACTIVE  •  " + to_wstring(widthNow) + L"×" + to_wstring(heightNow) + L" → " +
               to_wstring(outWidthNow) + L"×" + to_wstring(outHeightNow);
        if (liveGameFps > 0)
            foot += L"  •  Game " + to_wstring(liveGameFps) + L" / Out " + to_wstring(liveOutFps) + L" FPS (" +
                    to_wstring(liveFrameMs) + L" ms)";
    }
    else if (freeGbTenths < 15 && statusLine.find(L"Ready") == 0)
    {
        foot = L"Low free RAM (" + freeStr + L") — close unused apps so Uncharted doesn't page-stutter.";
    }
    label(42, 696, 676, foot, 14, active ? mint : (freeGbTenths < 15 ? amber : muted), active);

    // Test pixel marker centered so 760x780 -> 800x640 maps center to (400, 295).
    if (test)
        box(330, 325, 100, 70, RGB(208, 53, 148), 0);

    BitBlt(dc, 0, 0, PANEL_W, PANEL_H, h, 0, 0, SRCCOPY);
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
    case WM_SETCURSOR:
        if (LOWORD(b) == HTCLIENT && hoverId != HIT_NONE)
        {
            SetCursor(LoadCursor(nullptr, IDC_HAND));
            return TRUE;
        }
        break;
    case WM_MOUSEMOVE: {
        if (!trackingMouse)
        {
            TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, w, 0};
            TrackMouseEvent(&tme);
            trackingMouse = true;
        }
        int id = hitTest(GET_X_LPARAM(b), GET_Y_LPARAM(b));
        if (id != hoverId)
        {
            hoverId = id;
            InvalidateRect(w, nullptr, FALSE);
        }
        return 0;
    }
    case WM_MOUSELEAVE:
        trackingMouse = false;
        if (hoverId != HIT_NONE)
        {
            hoverId = HIT_NONE;
            InvalidateRect(w, nullptr, FALSE);
        }
        return 0;
    case trayMsg:
        if (b == WM_LBUTTONDBLCLK || b == WM_LBUTTONUP)
            toggleTray(w, false);
        else if (b == WM_RBUTTONUP)
        {
            HMENU m = CreatePopupMenu();
            AppendMenu(m, MF_STRING, 1, L"Open Glide");
            AppendMenu(m, MF_STRING, 2, L"Exit Glide");
            POINT pt;
            GetCursorPos(&pt);
            SetForegroundWindow(w);
            int cmd = TrackPopupMenu(m, TPM_RETURNCMD, pt.x, pt.y, 0, w, nullptr);
            DestroyMenu(m);
            if (cmd == 1)
                toggleTray(w, false);
            else if (cmd == 2)
                DestroyWindow(w);
        }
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
        int id = hitTest(GET_X_LPARAM(b), GET_Y_LPARAM(b));
        if (active || id == HIT_NONE)
            return 0;
        if (id == HIT_START)
        {
            manualPauseUntilSwitch = false;
            if (armUntil)
            {
                armUntil = 0;
                KillTimer(w, 5);
                statusLine = L"Start cancelled.";
            }
            else if (pathName.empty())
            {
                statusLine = L"Select or pick the running game EXE first.";
            }
            else
            {
                armUntil = GetTickCount64() + 30000;
                SetTimer(w, 5, 150, nullptr);
                statusLine = L"Switch to " + fs::path(pathName).filename().wstring() +
                             L" within 30s. F8 or Alt+Tab stops.";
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
        switch (id)
        {
        case HIT_AUTOTUNE:
            gameLibrary.autoTune(pathName);
            statusLine = L"Auto Tune applied optimal preset for your GPU and display.";
            break;
        case HIT_TRAY:
            toggleTray(w, true);
            return 0;
        case HIT_RUNNING:
            pickRunningGame();
            break;
        case HIT_RECENT: {
            HMENU menu = CreatePopupMenu();
            for (size_t i = 0; i < gameLibrary.recent.size(); ++i)
                AppendMenu(menu, MF_STRING, i + 1, gameLibrary.recent[i].c_str());
            AppendMenu(menu, MF_STRING, 100, L"Clear recent list");
            POINT pt;
            GetCursorPos(&pt);
            int n = TrackPopupMenu(menu, TPM_RETURNCMD, pt.x, pt.y, 0, w, nullptr);
            DestroyMenu(menu);
            if (n == 100)
            {
                gameLibrary.clear();
                loadGameIcon(L"");
            }
            else if (n)
                choose(gameLibrary.recent[n - 1]);
            break;
        }
        case HIT_EXE:
            browse(false);
            break;
        case HIT_FOLDER:
            browse(true);
            break;
        case HIT_LAUNCH:
            if (pathName.empty())
                browse(false);
            else if ((INT_PTR)ShellExecute(w, L"open", pathName.c_str(), nullptr,
                                           fs::path(pathName).parent_path().c_str(), SW_SHOWNORMAL) <= 32)
                statusLine = L"Launch failed. Open through your launcher, then press F8.";
            break;
        case HIT_SCENERY:
            sceneryBoost = !sceneryBoost;
            gameLibrary.save();
            break;
        case HIT_SHARP:
            sharpLevel = (sharpLevel + 1) % 3;
            gameLibrary.save();
            break;
        case HIT_BOOST:
            gameBoost = !gameBoost;
            gameLibrary.save();
            break;
        case HIT_AUTOWATCH:
            autoWatch = !autoWatch;
            manualPauseUntilSwitch = false;
            gameLibrary.save();
            statusLine = autoWatch ? L"Auto-Watch ON: scaling starts automatically when you focus the selected game."
                                   : L"Auto-Watch OFF: press F8 or Start scaling.";
            break;
        case HIT_HUD:
            showHud = !showHud;
            gameLibrary.save();
            break;
        case HIT_TARGET_FPS: {
            const int opts[] = {30, 36, 40, 45, 60};
            int next = 36;
            for (int i = 0; i < 5; ++i)
                if (opts[i] == targetFps)
                    next = opts[(i + 1) % 5];
            targetFps = next;
            gameLibrary.save();
            break;
        }
        case HIT_ADAPTIVE:
            adaptive = !adaptive;
            gameLibrary.save();
            break;
        case HIT_BENCH_GAME:
            recorder.start(w, false);
            break;
        case HIT_BENCH_SCALE:
            recorder.start(w, true);
            break;
        case HIT_BENCH_RESULTS: {
            error_code ec;
            fs::create_directories(home / L"runs", ec);
            auto page = home / L"runs" / L"index.html";
            if (fs::is_regular_file(page, ec))
                ShellExecute(w, L"open", page.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            else
                statusLine = L"No results yet. Start the game and choose Test game only.";
            break;
        }
        default:
            if (id >= HIT_MODE_BASE && id <= HIT_MODE_BASE + 4)
            {
                scaleMode = ScaleMode(id - HIT_MODE_BASE);
                gameLibrary.save();
                statusLine = scaleMode == ScaleMode::Flow
                                 ? L"Motion Flow active when GPU < 88%."
                                 : L"Mode selected. Focus game and press F8.";
            }
            break;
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
                    statusLine = L"Timed out. Select the running game EXE, or press F8 in game.";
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
            statusLine = (GetTickCount64() % 100 < 50) ? L"Capture test" : L"Frame test";
            InvalidateRect(w, nullptr, FALSE);
            return 0;
        }
        if (test && (a == 3 || a == 7))
        {
            bool needFrames = (scaleMode != ScaleMode::Windows && scaleMode != ScaleMode::Display);
            bool needFlow = (scaleMode == ScaleMode::Flow);
            if (a == 3 &&
                (!testPixels || !testHit || !overlayHit || (needFrames && frames < 5) || (needFlow && mixed < 1)))
                return 0;
            stopNow = true;
            return 0;
        }
        if (test && a == 6)
        {
            POINT point{400, 296};
            HDC desktop = GetDC(nullptr);
            COLORREF pixel = GetPixel(desktop, point.x, point.y);
            ReleaseDC(nullptr, desktop);
            if (abs(int(GetRValue(pixel)) - 208) < 40 && abs(int(GetGValue(pixel)) - 53) < 40 &&
                abs(int(GetBValue(pixel)) - 148) < 40)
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
        // Auto-Watch: engage automatically once selected game stays focused for ~1.6s.
        if (autoWatch && !active && !test && !pathName.empty() && !armUntil)
        {
            HWND g = GetForegroundWindow();
            DWORD pid = 0;
            bool match = false;
            if (g && g != w && GetWindowThreadProcessId(g, &pid) && pid != GetCurrentProcessId())
            {
                winrt::handle p{OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)};
                DWORD cnt = 32768;
                wchar_t exe[32768];
                if (p && QueryFullProcessImageName(p.get(), 0, exe, &cnt) && !_wcsicmp(exe, pathName.c_str()))
                    match = true;
            }
            if (!match)
            {
                autoWatchStreak = 0;
                manualPauseUntilSwitch = false;
            }
            else if (!manualPauseUntilSwitch && ++autoWatchStreak >= 2)
            {
                autoWatchStreak = 0;
                begin(g);
            }
        }
        if (!IsIconic(w) && !inTray)
            InvalidateRect(w, nullptr, FALSE);
        return 0;
    case WM_HOTKEY: {
        if (active)
        {
            manualPauseUntilSwitch = true;
            stopNow = true;
            return 0;
        }
        manualPauseUntilSwitch = false;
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
    case doneMsg:
        worker.join();
        active = false;
        if (!errorText.empty())
            statusLine = errorText;
        else if (scaleMode == ScaleMode::Windows)
            statusLine = L"Windows scaling stopped.";
        else if (scaleMode == ScaleMode::Display)
            statusLine = L"Native display mode restored.";
        else
            statusLine = L"Stopped   /   " + to_wstring(frames) + L" source, " + to_wstring(mixed) + L" flow, " +
                         to_wstring(skipped) + L" stale skipped";
        if (!inTray)
            InvalidateRect(w, nullptr, FALSE);
        if (test)
        {
            wofstream log(home / L"test.log");
            log << L"Visible marker " << testPixels << L", underlying window hit " << testHit
                << L", panel saw overlay " << panelSawOverlay << L", output-thread hit " << overlayHit
                << L", layered " << layeredOk << endl;
            log << statusLine << L"  " << widthNow << L"x" << heightNow << L" GPU " << gpu << endl;
            DestroyWindow(w);
        }
        return 0;
    case WM_DESTROY:
        if (inTray)
            toggleTray(w, false);
        if (gameIcon)
        {
            DestroyIcon(gameIcon);
            gameIcon = nullptr;
        }
        stopNow = true;
        if (worker.joinable())
            worker.join();
        displaySession.restore();
        restoreSavedPowerScheme();
        {
            bool needFrames = (scaleMode != ScaleMode::Windows && scaleMode != ScaleMode::Display);
            bool needFlow = (scaleMode == ScaleMode::Flow);
            bool fail = test && (!testPixels || !testHit || !overlayHit || !layeredOk || panelSawOverlay ||
                                 (scaleMode == ScaleMode::Windows ? widthNow < 1
                                                                  : (needFrames && frames < 5)) ||
                                 (needFlow && mixed < 1) || !errorText.empty());
            PostQuitMessage(fail ? 1 : 0);
        }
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

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, LPWSTR, int)
{
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    init_apartment(apartment_type::single_threaded);
    atexit([]() {
        displaySession.restore();
        restoreSavedPowerScheme();
    });

    wchar_t exe[32768];
    GetModuleFileName(nullptr, exe, 32768);
    home = fs::path(exe).parent_path();

    int argc = 0;
    LPWSTR *argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    wstring argStr = (argc > 1 && argv[1]) ? argv[1] : L"";
    if (argStr == L"--test-dwm")
    {
        scaleMode = ScaleMode::Windows;
        test = true;
    }
    else if (argStr == L"--test-fsr")
    {
        scaleMode = ScaleMode::FSR1;
        test = true;
    }
    else if (argStr == L"--test-fast")
    {
        scaleMode = ScaleMode::FastSharp;
        test = true;
    }
    else if (argStr == L"--test-flow" || argStr == L"--test")
    {
        scaleMode = ScaleMode::Flow;
        test = true;
    }

    SYSTEM_INFO sys{};
    GetSystemInfo(&sys);
    cpuCores = int(sys.dwNumberOfProcessors);

    DEVMODEW curDm{};
    curDm.dmSize = sizeof(curDm);
    if (EnumDisplaySettingsW(nullptr, ENUM_CURRENT_SETTINGS, &curDm) && curDm.dmDisplayFrequency > 0)
        displayHz = int(curDm.dmDisplayFrequency);
    targetFps = defaultTargetFps();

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
    {
        scaleMode = ScaleMode::FSR1;
        gameLibrary.open();
        if (!gameLibrary.recent.empty() && argc <= 1)
        {
            auto recent = gameLibrary.recent.front();
            error_code ec;
            if (fs::is_regular_file(recent, ec) && !_wcsicmp(fs::path(recent).extension().c_str(), L".exe"))
            {
                gameLibrary.select(recent);
                loadGameIcon(recent);
            }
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
    RECT r{0, 0, PANEL_W, PANEL_H};
    AdjustWindowRect(&r, style, FALSE);
    panel = CreateWindowEx(WS_EX_ACCEPTFILES, wc.lpszClassName, L"Glide  /  Intelligent Game Scaler", style,
                           CW_USEDEFAULT, CW_USEDEFAULT, r.right - r.left, r.bottom - r.top, nullptr, nullptr,
                           instance, nullptr);
    if (!panel)
    {
        if (argv)
            LocalFree(argv);
        return 2;
    }
    if (test)
    {
        SetWindowPos(panel, HWND_TOPMOST, 150, 40, 0, 0, SWP_NOSIZE);
        SetForegroundWindow(panel);
    }
    BOOL dark = TRUE;
    DwmSetWindowAttribute(panel, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof dark);

    shortcut = !test && RegisterHotKey(panel, 1, MOD_NOREPEAT, VK_F8);
    if (!test && !shortcut)
        statusLine = L"F8 hotkey busy (close older Glide or use Start scaling).";
    ShowWindow(panel, SW_SHOW);
    UpdateWindow(panel);
    SetTimer(panel, 1, 800, nullptr);

    if (test)
    {
        SetTimer(panel, 2, 40, nullptr);
        SetTimer(panel, 3, 2500, nullptr);
        SetTimer(panel, 7, 10000, nullptr);
        SetTimer(panel, 4, 400, nullptr);
        SetTimer(panel, 6, 250, nullptr);
    }
    else if (argc > 1 && argv[1])
    {
        choose(argv[1]);
    }
    if (argv)
        LocalFree(argv);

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
