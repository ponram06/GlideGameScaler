#define NOMINMAX
#include <windows.h>
#include <windowsx.h>
#include <algorithm>
#include <atomic>
#include <avrt.h>
#include <chrono>
#include <cmath>
#include <d3d11_1.h>
#include <d3dkmthk.h>
#include <d3dcompiler.h>
#include <dcomp.h>
#include <dwmapi.h>
#include <dxgi1_4.h>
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
#include <winrt/Windows.Foundation.Metadata.h>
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
#include "render_trial.h"
#include "shaders.h"

HWND panel, source;
ULONGLONG armUntil = 0;
bool shortcut = false;
bool test = false, soak = false;
bool testRescue = false;
bool testGuard = false, ecoGuard = true;
atomic<bool> switchedToDwm{};
Ptr<IDXGIAdapter3> telemetryAdapter;
atomic<int> resizeCount{};
unsigned soakTicks = 0;
bool testPixels = false, testHit = false;
atomic<bool> overlayHit{}, layeredOk{};
atomic<HWND> testOutput{};
bool panelSawOverlay = false;
HWND baselineHit{};

wstring gpuName = L"Graphics Adapter", pathName;
wstring statusLine;
fs::path home;

atomic<int> gpu{-1}, frames{}, mixed{}, widthNow{}, heightNow{}, outWidthNow{}, outHeightNow{}, skipped{};
atomic<int> liveGameFps{}, liveOutFps{}, liveFrameMs{};
atomic<bool> flowPausedGpu{}, stopNow{};
atomic<int> cpu{-1}, ram{}, gb{}, freeGbTenths{}, displayHz{60}, availableMB{-1};
atomic<int> commitHeadroom{-1};
atomic<ULONGLONG> lastGpuSample{};
int cpuCores = 0;
bool active = false, integrated = false, singleGpu = false;

thread telemetryThread;
atomic<bool> telemetryStop{};
atomic<bool> panelSleeping{};
winrt::handle telemetryExit;
HICON gameIcon = nullptr;
HICON appIcon = nullptr;
bool inTray = false;
int hoverId = 0, pressedId = 0;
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
    Windows = 4,
    Eco = 5
};
ScaleMode scaleMode = ScaleMode::FSR1;
int defaultTargetFps() { return !integrated && displayHz >= 110 ? 36 : 30; }
bool adaptive = false, sceneryBoost = true, antiShimmer = true, gameBoost = true, showHud = true, autoWatch = false;
int sharpLevel = 1, targetFps = 36;
constexpr int defaultLearning = 2; // Auto
int learning = defaultLearning;

#include <iomanip>
#include "dynamic.h"
#include "gpu_meter.h"
#include "paging.h"
winrt::handle limitMap;
LimitState *limiter = nullptr;
bool dynamicEnabled = false;
ULONGLONG limiterStartingUntil = 0;
bool limiterReady()
{
    return limiter && limiter->ready == 1 && GetTickCount()-DWORD(limiter->heartbeat) < 2500;
}
void startLimiter()
{
    if (!dynamicEnabled || limiterReady() || test) return;
    const auto id = GetCurrentProcessId();
    if (!limiter)
    {
        auto map = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0,
                                      sizeof(LimitState), LimitState::name(id).c_str());
        if (!map) return;
        const bool exists = GetLastError() == ERROR_ALREADY_EXISTS;
        limitMap.attach(map);
        if (exists) return;
        limiter = static_cast<LimitState*>(MapViewOfFile(map, FILE_MAP_WRITE, 0, 0, sizeof(LimitState)));
        if (!limiter) return;
    }
    wchar_t sys[MAX_PATH]{};
    if (!GetSystemDirectoryW(sys, MAX_PATH)) return;
    auto ps = fs::path(sys) / L"WindowsPowerShell/v1.0/powershell.exe";
    auto args = L"-NoProfile -NonInteractive -WindowStyle Hidden -File \"" + (home / L"Dynamic.ps1").wstring()
                + L"\" -OwnerId " + to_wstring(id);
    if (reinterpret_cast<INT_PTR>(ShellExecuteW(panel, L"open", ps.c_str(), args.c_str(), home.c_str(), SW_HIDE)) > 32)
        limiterStartingUntil = GetTickCount64() + 12000;
}
#include "learn.h"
#include "stalls.h"
shared_ptr<StallLog> lastRun;
wstring lastContext;
wstring lastDisplayStats;
fs::path lastModel;
int lastChoice = -1;
#include "profiles.h"
bool hotkeyTarget(const wstring &path, const wstring &selected, bool pinned)
{
    if (path.empty() || (pinned && _wcsicmp(path.c_str(), selected.c_str()))) return false;
    const auto exe = fs::path(path).filename().wstring();
    for (auto name : {L"ChatGPT.exe", L"Codex.exe", L"explorer.exe", L"ApplicationFrameHost.exe",
                      L"chrome.exe", L"msedge.exe", L"firefox.exe", L"Discord.exe", L"steam.exe",
                      L"steamwebhelper.exe", L"WindowsTerminal.exe", L"SearchHost.exe"})
        if (!_wcsicmp(exe.c_str(), name)) return false;
    return true;
}

constexpr bool tightMemory(int freeMiB, int commitMiB)
{
    return (freeMiB >= 0 && freeMiB < 1280) || (commitMiB >= 0 && commitMiB < 1536);
}
#include "game_prep.h"
#include "learning_tests.h"
#include "recorder.h"
#include "ui.h"

DisplaySession displaySession;

void loadGameIcon(const wstring &exePath)
{
    if (gameIcon)
    {
        DestroyIcon(gameIcon);
        gameIcon = nullptr;
    }
    if (!exePath.empty())
    {
        SHFILEINFOW sfi{};
        if (SHGetFileInfoW(exePath.c_str(), 0, &sfi, sizeof(sfi), SHGFI_ICON | SHGFI_LARGEICON))
            gameIcon = sfi.hIcon;
    }
    panelUi.refreshIcon();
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
vector<BYTE> gpuCounterBuffer;
bool gpuCounterReleased = false;

// Owned by the sampler after startup. A calibrated direct meter needs
// neither the system-wide wildcard query nor its per-process scratch space.
void openGpuQuery()
{
    if (PdhOpenQuery(nullptr, 0, &query) == ERROR_SUCCESS)
        PdhAddEnglishCounter(query, LR"(\GPU Engine(*)\Utilization Percentage)", 0, &counter);
    gpuCounterReleased = false;
}
size_t releaseGpuQuery()
{
    if (!query || PdhCloseQuery(query) != ERROR_SUCCESS) return 0;
    query = nullptr;
    counter = nullptr;
    gpuCounterReleased = true;
    const auto bytes = gpuCounterBuffer.capacity();
    vector<BYTE>().swap(gpuCounterBuffer);
    return bytes;
}

int sample(bool updateGpu = true, DWORD gamePid = 0)
{
    MEMORYSTATUSEX mem{sizeof(mem)};
    if (!GlobalMemoryStatusEx(&mem))
        return -1;
    commitHeadroom = int(mem.ullAvailPageFile >> 20);
    ram = int(mem.dwMemoryLoad);
    availableMB = int(mem.ullAvailPhys >> 20);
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

    if (!updateGpu)
        return -1;
    if (gpuCounterReleased) openGpuQuery();
    int busiest = -1, gameBusy = -1;
    const wstring prefix = L"pid_" + to_wstring(gamePid) + L"_";
    if (counter && !PdhCollectQueryData(query))
    {
        DWORD n = 0, count = 0;
        PdhGetFormattedCounterArrayW(counter, PDH_FMT_DOUBLE, &n, &count, nullptr);
        if (n)
        {
            auto &buf = gpuCounterBuffer;
            buf.resize(n);
            auto a = (PDH_FMT_COUNTERVALUE_ITEM_W *)buf.data();
            if (!PdhGetFormattedCounterArrayW(counter, PDH_FMT_DOUBLE, &n, &count, a))
            {
                // Reuse the counter buffer. Usually only one or two physical
                // 3D engines are present, even with hundreds of processes.
                struct Engine { wstring_view key; double total, game; bool found; };
                static vector<Engine> engines;
                engines.clear();
                for (DWORD j = 0; j < count; j++)
                {
                    if (!a[j].szName)
                        continue;
                    wstring_view s = a[j].szName;
                    auto pos = s.find(L"luid_");
                    if (pos == s.npos || a[j].FmtValue.CStatus > 1 ||
                        (s.find(L"engtype_3D") == s.npos && s.find(L"engtype_3d") == s.npos)) continue;
                    const auto key = s.substr(pos);
                    auto it = find_if(engines.begin(), engines.end(), [&](auto &e){ return e.key == key; });
                    auto &engine = it == engines.end() ? engines.emplace_back(Engine{key,0,0,false}) : *it;
                    engine.total += a[j].FmtValue.doubleValue;
                    if (gamePid && s.starts_with(prefix))
                    {
                        engine.game += a[j].FmtValue.doubleValue;
                        engine.found = true;
                    }
                }
                for (const auto &e : engines)
                {
                    busiest = max(busiest, min(100, int(round(e.total))));
                    if (e.found) gameBusy = max(gameBusy, min(100, int(round(e.game))));
                }
            }
        }
    }

    gpu = busiest;
    lastGpuSample = GetTickCount64();
    return gameBusy;
}

void telemetryLoop()
{
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    PageMonitor memory;
    GameGpuMeter idleMeter;
    DXGI_ADAPTER_DESC1 desc{};
    if (integrated && singleGpu && telemetryAdapter && SUCCEEDED(telemetryAdapter->GetDesc1(&desc)))
        idleMeter.init(desc.AdapterLuid);
    while (!telemetryStop)
    {
        auto session = monitored.load();
        try
        {
            int gameGpu = -1, total = -1;
            bool directGpu = false;
            if (!session && panelSleeping.load())
            {
                // Retain the F8 saturation guard with a single node query on
                // calibrated hardware. Never scan all processes for a hidden UI.
                if (query) releaseGpuQuery();
                const int load = idleMeter.calibrated ? idleMeter.systemLoad() : -1;
                if (load >= 0 || GetTickCount64() - lastGpuSample.load() > 3500)
                {
                    gpu = load;
                    lastGpuSample = load >= 0 ? GetTickCount64() : 0;
                }
                sample(false);
            }
            else if (session && session->meter.enabled)
            {
                auto &meter = session->meter;
                const bool ready = meter.read(session->process.get(), gameGpu, total);
                if (ready && meter.calibrated)
                {
                    sample(false);
                    gpu = total;
                    lastGpuSample = GetTickCount64();
                    ++session->directGpuSamples;
                    if (query && availableMB >= 0 && availableMB < 1536 &&
                        session->directGpuSamples >= 3)
                        session->counterBytesReleased = releaseGpuQuery();
                    directGpu = true;
                }
                else
                {
                    // Two consecutive PDH collections give a matching interval.
                    const int reference = sample(true, session->pid);
                    if (ready) meter.calibrate(gameGpu, total, reference, gpu.load());
                    gameGpu = reference;
                }
            }
            else
            {
                const bool poll = !session || !session->slowGpuPoll ||
                                  GetTickCount64() - lastGpuSample.load() >= session->gpuInterval();
                gameGpu = sample(poll, session ? session->pid : 0);
                if (!session && idleMeter.enabled)
                {
                    const int load = idleMeter.systemLoad(), reference = gpu.load();
                    if (load >= 0 && reference >= 15)
                        idleMeter.calibrated = abs(load-reference) <= 8;
                }
            }
            if (session)
            {
                session->samplePressure(gameGpu, memory.sample(), directGpu);
                session->checkpoint();
            }
        }
        catch (...)
        {
            gpu = -1;
        }
        if (telemetryExit) WaitForSingleObject(telemetryExit.get(), 1000);
        else Sleep(1000);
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

// Scoped process, power plan, GPU priority, MMCSS, timer, and cursor containment guard.
struct BoostGuard
{
    bool timerSet = false;
    DWORD oldSelfPriority = NORMAL_PRIORITY_CLASS;
    HANDLE mmcssTask = nullptr;
    winrt::handle gameProc;
    DWORD oldGamePriority = NORMAL_PRIORITY_CLASS;
    bool boostedGame = false;
    bool clippedCursor = false, boostedSelf = false;
    RECT ownedClip{};
    bool execStateSet = false;

    void enter(HWND game, bool boostGameFlag)
    {
        oldSelfPriority = GetPriorityClass(GetCurrentProcess());
        if (!boostGameFlag || test)
            return;
        timerSet = !integrated && (timeBeginPeriod(1) == TIMERR_NOERROR);
        if (!integrated)
        {
            boostedSelf = SetPriorityClass(GetCurrentProcess(), ABOVE_NORMAL_PRIORITY_CLASS) != FALSE;
            DWORD taskIdx = 0;
            mmcssTask = AvSetMmThreadCharacteristicsW(L"Games", &taskIdx);
        }

        if (boostGameFlag && !test)
        {
            execStateSet = (SetThreadExecutionState(ES_CONTINUOUS | ES_DISPLAY_REQUIRED | ES_SYSTEM_REQUIRED) != 0);
            // Only switch system power plan when on discrete GPU; on shared-TDP laptops,
            // boosting all CPU threads can starve the integrated GPU and cause thermal drops.
            if (!integrated)
            {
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
            }

            DWORD pid = 0;
            GetWindowThreadProcessId(game, &pid);
            if (!integrated && pid && pid != GetCurrentProcessId())
            {
                gameProc.attach(OpenProcess(PROCESS_SET_INFORMATION | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
                if (gameProc)
                {

                    if (!integrated)
                    {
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
            if (!GetClipCursor(&curClip))
                return;
            if (clippedCursor && !EqualRect(&curClip, &ownedClip))
                clippedCursor = false;
            if (EqualRect(&curClip, &c))
                return;
            RECT desktop{GetSystemMetrics(SM_XVIRTUALSCREEN), GetSystemMetrics(SM_YVIRTUALSCREEN)};
            desktop.right = desktop.left + GetSystemMetrics(SM_CXVIRTUALSCREEN);
            desktop.bottom = desktop.top + GetSystemMetrics(SM_CYVIRTUALSCREEN);
            // Respect existing game restrictions, including aim-mode recentering.
            if ((clippedCursor || EqualRect(&curClip, &desktop)) && ClipCursor(&c))
            {
                ownedClip = c;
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
            RECT current{};
            if (GetClipCursor(&current) && EqualRect(&current, &ownedClip))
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
        if (boostedSelf)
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
            auto f =
                CreateFont(-14, 0, 0, 0, 600, 0, 0, 0, DEFAULT_CHARSET, 0, 0, NONANTIALIASED_QUALITY, 0, L"Segoe UI");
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
        if (memDc)
            DeleteDC(memDc);
        if (dib)
            DeleteObject(dib);
    }
};

template<class Fit>
void mirror(HWND game, HWND out, int W, int H, BoostGuard &boost, StallLog &log, bool resize, Fit &fit)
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
    auto lastAdjust = GetTickCount64(), lastCheck = lastAdjust;
    int recovery = 0;
    while (!stopNow && IsWindow(game) && !IsIconic(game) && (test || GetForegroundWindow() == game))
    {
        if (log.training.rescueMode >= 0) break;
        if (!test && log.critical)
        {
            errorText = L"Scaling paused due to critical memory pressure.";
            break;
        }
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
        const auto now = GetTickCount64();
        if (resize && log.training.enabled && now - lastCheck >= 1000)
        {
            lastCheck = now;
            const int load = gpu.load(), rate = log.training.rateTenths.load();
            recovery = rate > log.training.target * 12 && load >= 0 && load < 78 && availableMB >= 1536 ?
                       recovery + 1 : 0;
            if (now - lastAdjust >= 10000 && (log.training.light || recovery >= 5))
            {
                if (log.training.light)
                    fit(0.90);
                else if (oldW * 1.08 <= min(W, integrated ? 1280 : 1600))
                    fit(1.08);
                lastAdjust = now;
                recovery = 0;
            }
        }
        checkTestOutput(out);
        // DWM controls frame updates. Only poll for changes to focus, size and cursor state.
        MsgWaitForMultipleObjectsEx(0, nullptr, 40, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
    }
}

void run(HWND game, ScaleMode mode, bool resize, bool scenery, bool deShimmer, int sharpLvl, int tgtFps, bool boostFlag,
         bool hudFlag)
{
    bool apartment = false;
    HRESULT failure = S_OK;
    HWND out = nullptr;
    RECT original{}, expected{}, originalClient{};
    const bool haveOriginal = GetWindowRect(game, &original) && GetClientRect(game, &originalClient) &&
                              originalClient.right > 0 && originalClient.bottom > 0;
    bool restoreDisplayWindow = false;
    bool changed = false;
    auto log = monitored.load();
    StallLog &stalls = *log;
    BoostGuard boost;
    try
    {
        init_apartment(apartment_type::multi_threaded);
        apartment = true;
        boost.enter(game, boostFlag);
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

        bool resizeRefused = false;
        auto fit = [&](double factor) {
            if (resizeRefused || !haveOriginal)
                return false;
            RECT c = clientRectScreen(game), r{};
            GetWindowRect(game, &r);
            int w = int((c.right - c.left) * factor / 2) * 2;
            int h = int((c.bottom - c.top) * factor / 2) * 2;
            if (w < 896 || h < 504 || w > originalClient.right || h > originalClient.bottom ||
                !(GetWindowLong(game, GWL_STYLE) & WS_THICKFRAME) || IsZoomed(game))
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
            RECT actual = clientRectScreen(game);
            resizeRefused = actual.right - actual.left == c.right - c.left &&
                            actual.bottom - actual.top == c.bottom - c.top;
            GetWindowRect(game, &expected);
            changed = true;
            return !resizeRefused;
        };

        RECT start = clientRectScreen(game);
        if (resize && mode != ScaleMode::Display && start.right > start.left && start.bottom > start.top)
        {
            double f = min((integrated ? 1280. : 1600.) / (start.right - start.left),
                           (integrated ? 800. : 1000.) / (start.bottom - start.top));
            if (f < .98)
                fit(f);
        }

        auto useDwm = [&]() {
            out = CreateWindowEx(
                WS_EX_NOACTIVATE | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_TRANSPARENT | WS_EX_LAYERED, L"GlideOutput",
                L"Glide output", WS_POPUP, m.left, m.top, W, H, nullptr, nullptr, GetModuleHandle(nullptr), nullptr);
            if (!out || !SetLayeredWindowAttributes(out, 0, 255, LWA_ALPHA))
                throw_last_error();
            mirror(game, out, W, H, boost, stalls, resize && mode == ScaleMode::Windows, fit);
        };

        if (mode == ScaleMode::Display)
        {
            BackgroundPages background;
            if (!test && !stalls.benchmark) background.enter();
            stalls.lowerMemoryPriority = background.changed;
            // Check client geometry without capturing or submitting game frames.
            RECT c = clientRectScreen(game);
            int cw = max<int>(640, c.right - c.left);
            int ch = max<int>(480, c.bottom - c.top);
            widthNow = cw;
            heightNow = ch;
            POINT placement{};
            bool exact = false;
            if (!test && stalls.training.alreadyFull)
            {
                // Native-sized window. Never create another full-screen
                // surface or reposition a game which already covers its screen.
                if (!haveOriginal || !DisplaySession::covers(c,m))
                    throw hresult_error(E_FAIL,L"Game size changed. Press F8 again once it settles.");
                stalls.displayStartW = outWidthNow = cw;
                stalls.displayStartH = outHeightNow = ch;
                DEVMODEW dm{ };
                dm.dmSize = sizeof(dm);
                if (EnumDisplaySettingsW(DisplaySession::monitorDevice(game).c_str(),ENUM_CURRENT_SETTINGS,&dm))
                    stalls.displayRate = int(dm.dmDisplayFrequency);
            }
            else if (!test)
            {
                if (!haveOriginal || IsZoomed(game) || IsIconic(game))
                    throw hresult_error(E_FAIL, L"Use a non-maximized game window for Display mode.");
                stalls.displayStartW = originalClient.right;
                stalls.displayStartH = originalClient.bottom;
                if (!displaySession.enter(game, cw, ch, stalls.training.syncedLimit))
                    throw hresult_error(E_FAIL, L"No matching display mode for this window size.");
                restoreDisplayWindow = true;
                stalls.displayRate = displaySession.targetHz;
                outWidthNow = displaySession.targetW;
                outHeightNow = displaySession.targetH;
                exact = originalClient.right == displaySession.targetW && originalClient.bottom == displaySession.targetH;
                DEVMODEW dm{};
                dm.dmSize = sizeof(dm);
                if (EnumDisplaySettingsW(displaySession.deviceName.c_str(),ENUM_CURRENT_SETTINGS,&dm))
                {
                    m.left = dm.dmPosition.x;
                    m.top = dm.dmPosition.y;
                }
                placement = {m.left + (displaySession.targetW-originalClient.right)/2,
                             m.top + (displaySession.targetH-originalClient.bottom)/2};
                RECT cr = clientRectScreen(game);
                SIZE size{cr.right-cr.left,cr.bottom-cr.top};
                if (exact) size = {originalClient.right,originalClient.bottom};
                if (!DisplaySession::alignClient(game,stalls.pid,placement,size))
                    throw hresult_error(E_FAIL, L"Could not position the game. Check windowed mode.");
                if (exact && (cr.right-cr.left != size.cx || cr.bottom-cr.top != size.cy))
                    ++stalls.displayCorrections;
            }
            double graceUntil = milliseconds() + 500.0;
            double nextCheck = 0;
            double nextProgress = graceUntil + 3500;
            auto &train = stalls.training;
            const bool watch = !test && !stalls.benchmark && train.enabled && train.counterReady;
            unsigned retries = 0;
            const int previousPriority = GetThreadPriority(GetCurrentThread());
            const bool lowered = !test && previousPriority == THREAD_PRIORITY_NORMAL &&
                                 SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
            while (!stopNow && IsWindow(game) && !IsIconic(game) &&
                   (test || milliseconds() < graceUntil || GetForegroundWindow() == game))
            {
                const double now = milliseconds();
                if (watch && train.processSamples.load() && !train.pauses.disabled && now >= nextProgress)
                {
                    // No new timer, thread, hook or capture surface.
                    nextProgress = now + 35;
                    ULONG value{};
                    if (!train.query(stalls.process.get(),value))
                        train.pauses.disabled = true;
                    else
                    {
                        const double sampled = milliseconds();
                        if (train.pauses.sample(sampled,value,sampled-now))
                            train.pauseUntil = GetTickCount64() + 3000;
                    }
                }
                if (!test && now >= nextCheck)
                {
                    RECT current{};
                    if (!DisplaySession::ownsWindow(game, stalls.pid)) break;
                    const bool settling = now < graceUntil + 1500;
                    nextCheck = now + (settling ? 250 : 1000);
                    if (GetClientRect(game, &current) && current.right > 0 && current.bottom > 0)
                    {
                        stalls.displayLastW = current.right;
                        stalls.displayLastH = current.bottom;
                        const bool mismatch = current.right != originalClient.right ||
                                              current.bottom != originalClient.bottom;
                        if (stalls.training.alreadyFull && !DisplaySession::covers(clientRectScreen(game),m))
                        {
                            stalls.displayMismatch = true;
                            errorText = L"Game left fullscreen. Press F8 again for the new size.";
                            break;
                        }
                        // Only correct a driver resize during mode entry. Later
                        // manual resizes are observed without fighting the user.
                        POINT origin{};
                        const bool shifted = exact && ClientToScreen(game,&origin) &&
                            (abs(origin.x-placement.x)>1 || abs(origin.y-placement.y)>1);
                        if ((mismatch || shifted) && exact && settling && retries < 2 && now >= graceUntil)
                        {
                            ++retries;
                            if (DisplaySession::alignClient(game, stalls.pid, placement, {originalClient.right, originalClient.bottom}))
                                ++stalls.displayCorrections;
                        }
                        if (mismatch && !settling) stalls.displayMismatch = true;
                        if (shifted && !settling) stalls.displayOffset = true;
                        if ((mismatch || shifted) && !settling && retries == 2 && now < graceUntil + 2500)
                        {
                            errorText = L"Game rejected the fullscreen fit. Restored windowed mode.";
                            break;
                        }
                    }
                }
                MSG msg;
                while (PeekMessage(&msg, nullptr, 0, 0, PM_REMOVE))
                {
                    TranslateMessage(&msg);
                    DispatchMessage(&msg);
                }
                // Wake on messages without requesting a high-resolution timer.
                MsgWaitForMultipleObjectsEx(0, nullptr, 40, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
            }
            if (lowered) SetThreadPriority(GetCurrentThread(), previousPriority);
        }
        else if (mode == ScaleMode::Windows)
            useDwm();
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
            auto clearContext = ctx.try_as<ID3D11DeviceContext1>();
            auto dx = d.as<IDXGIDevice1>();
            // Frame latency is set on the waitable swap chain below.
            if (!integrated && boostFlag)
                dx->SetGPUThreadPriority(1);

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
            if (winrt::Windows::Foundation::Metadata::ApiInformation::IsPropertyPresent(
                    L"Windows.Graphics.Capture.GraphicsCaptureSession", L"IsBorderRequired"))
            {
                if (auto s3 = session.try_as<IGraphicsCaptureSession3>())
                {
                    try
                    {
                        s3.IsBorderRequired(false);
                    }
                    catch (const hresult_error &)
                    {
                    } // Keep the system capture border if required.
                }
            }
            if (winrt::Windows::Foundation::Metadata::ApiInformation::IsPropertyPresent(
                    L"Windows.Graphics.Capture.GraphicsCaptureSession", L"MinUpdateInterval"))
            {
                if (auto s5 = session.try_as<IGraphicsCaptureSession5>())
                {
                    // Leave room for uneven game delivery on high-refresh panels. This is a
                    // capture interval, not an instruction to generate or repeat frames.
                    try
                    {
                        s5.MinUpdateInterval(winrt::Windows::Foundation::TimeSpan{10000});
                    }
                    catch (const hresult_error &)
                    {
                    } // Some drivers only support the OS default.
                }
            }

            Ptr<IDXGIAdapter> adapter;
            check_hresult(dx->GetAdapter(adapter.put()));
            Ptr<IDXGIFactory2> fac;
            check_hresult(adapter->GetParent(IID_PPV_ARGS(fac.put())));

            bool isFlow = (mode == ScaleMode::Flow);
            bool isFsr1 = (mode == ScaleMode::FSR1);
            const bool eco = mode == ScaleMode::Eco;
            bool useAntiShimmer = deShimmer && !isFlow && !eco;
            hudFlag = hudFlag && !eco;
            // The composition surface includes black bars at source resolution.
            // Copy the client directly, then let DWM stretch the surface to the monitor.
            auto canvas = [&](int cw, int ch) {
                const double ratio = max(double(cw) / W, double(ch) / H);
                return SIZE{max<LONG>(cw, lround(W * ratio)), max<LONG>(ch, lround(H * ratio))};
            };
            RECT initial = clientRectScreen(game);
            auto dims =
                eco ? canvas(max(1L, initial.right - initial.left), max(1L, initial.bottom - initial.top)) : SIZE{W, H};

            DXGI_SWAP_CHAIN_DESC1 desc{};
            desc.Width = dims.cx;
            desc.Height = dims.cy;
            desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            desc.BufferCount = (eco || integrated) ? 2 : 3;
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
            auto commitCanvas = [&]() {
                D2D_MATRIX_3X2_F transform = {float(W) / dims.cx, 0, 0, float(H) / dims.cy, 0, 0};
                check_hresult(dcompVisual->SetTransform(transform));
                check_hresult(dcomp->Commit());
            };
            commitCanvas();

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
            auto clearBars = [&](int width, int height) {
                constexpr float black[4] = {0, 0, 0, 1};
                D3D11_RECT bars[4];
                const UINT count = letterboxBands(dims, width, height, bars);
                if (!count) return;
                if (clearContext) clearContext->ClearView(rt.get(), black, bars, count);
                else ctx->ClearRenderTargetView(rt.get(), black);
            };

            Ptr<ID3D11VertexShader> vs;
            Ptr<ID3D11PixelShader> psEasu, psRcas, psFastSharp, psScale, psAntiShimmer, psLuma, psCoarse, psFine,
                psWarp, psHud;
            Ptr<ID3D11Buffer> cbuf;
            HudRenderer hud;
            if (!eco)
            {
                auto vsCode = compileShader("vsMain", "vs_5_0");
                check_hresult(
                    d->CreateVertexShader(vsCode->GetBufferPointer(), vsCode->GetBufferSize(), nullptr, vs.put()));

                auto makePs = [&](const char *entry) {
                    Ptr<ID3D11PixelShader> ps;
                    auto code = compileShader(entry, "ps_5_0");
                    check_hresult(
                        d->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, ps.put()));
                    return ps;
                };

                psScale = makePs("psScale");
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
                if (useAntiShimmer)
                    psAntiShimmer = makePs("psAntiShimmer");
                if (hudFlag && !test)
                    psHud = makePs("psHud");

                D3D11_BUFFER_DESC cbd{};
                cbd.ByteWidth = sizeof(ShaderParams);
                cbd.Usage = D3D11_USAGE_DEFAULT;
                cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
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

                if (hudFlag && !test)
                    hud.init(d.get());
            }

            Ptr<ID3D11Texture2D> srcTex[2], stableTex, easuTex, luma4[2], luma8[2], flowCoarse, flowFine, warpTex;
            Ptr<ID3D11ShaderResourceView> srcSrv[2], stableSrv, easuSrv, luma4Srv[2], luma8Srv[2], flowCoarseSrv,
                flowFineSrv, warpSrv;
            Ptr<ID3D11RenderTargetView> stableRtv, easuRtv, luma4Rtv[2], luma8Rtv[2], flowCoarseRtv, flowFineRtv,
                warpRtv;

            int w = 0, h = 0, vpW = W, vpH = H, vpX = 0, vpY = 0;
            int w4 = 0, h4 = 0, w8 = 0, h8 = 0;
            int index = 0, high = 0, low = 0;
            bool history = false, visible = false, haveSlot = false, lightFallback = false;
            bool flowHistory = false;
            double recoverAfter = 0;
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

            int cropX = 0, cropY = 0, cachedW = 0, cachedH = 0;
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
                if (stalls.training.rescueMode >= 0)
                    break;
                if (!test && stalls.critical)
                {
                    errorText = L"Scaling paused to release memory. Press F8 after memory recovers.";
                    break;
                }
                if (testGuard && frames >= 12 && GetTickCount64() - stalls.openedTick >= 1700)
                    stalls.requested = EcoPressure::Test;
                if (stalls.requested != EcoPressure::None)
                    break;
                boost.updateCursorClip(game, W, H, boostFlag);

                HANDLE sig = signal->get();
                DWORD waitRes = MsgWaitForMultipleObjectsEx(1, &sig, 32, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
                if (waitRes == WAIT_FAILED)
                    throw_last_error();
                if (waitRes == WAIT_OBJECT_0 + 1)
                    continue;
                if (waitRes != WAIT_OBJECT_0)
                {
                    if (milliseconds() - last > 8000)
                        throw hresult_error(E_FAIL, L"No new frames. Try SDR windowed mode.");
                    continue;
                }
                auto waitStart = milliseconds();
                if (!haveSlot && !waitSlot())
                    break;
                stalls.queueWait += milliseconds() - waitStart;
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
                const double captured = frame.SystemRelativeTime().count() / 10000.0;
                auto s = frame.ContentSize();
                if (s.Width < 1 || s.Height < 1)
                    break;
                if (s.Width != size.Width || s.Height != size.Height)
                {
                    frame.Close();
                    size = s;
                    cachedW = cachedH = 0;
                    pool.Recreate(wd, DirectXPixelFormat::B8G8R8A8UIntNormalized, 2, size);
                    if (soak)
                        ++resizeCount;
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
                    high = ((period > targetMs * 1.12 || stalls.training.light) && gpu >= 88 && dt < 100) ? high + 1 : 0;
                    low = (period < targetMs * 0.80 && gpu >= 0 && gpu < 78 && availableMB >= 1536) ? low + 1 : 0;
                    if (now - adjust >= 5000.0 && (high >= 3 || low >= 5))
                    {
                        adjust = now;
                        double f = high ? 0.90 : 1.08;
                        high = low = 0;
                        if ((f < 1.0 || w * 1.08 <= min(W, integrated ? 1280 : 1600)) && fit(f))
                        {
                            frame.Close();
                            history = false;
                            continue;
                        }
                    }
                }

                // Window movement alone does not change the crop relative to the captured surface.
                RECT client{};
                if (!GetClientRect(game, &client) || client.right <= 0 || client.bottom <= 0)
                {
                    frame.Close();
                    continue;
                }
                if (client.right != cachedW || client.bottom != cachedH)
                {
                    RECT bounds{};
                    if (FAILED(DwmGetWindowAttribute(game, DWMWA_EXTENDED_FRAME_BOUNDS, &bounds, sizeof bounds)) &&
                        !GetWindowRect(game, &bounds))
                    {
                        frame.Close();
                        break;
                    }
                    auto c = clientRectScreen(game);
                    cropX = max(0L, c.left - bounds.left);
                    cropY = max(0L, c.top - bounds.top);
                    cachedW = client.right;
                    cachedH = client.bottom;
                }
                const int x = cropX, y = cropY;
                int cw = min(cachedW, s.Width - x), ch = min(cachedH, s.Height - y);
                if (cw <= 0 || ch <= 0)
                {
                    cachedW = cachedH = 0;
                    frame.Close();
                    continue;
                }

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

                    if (eco)
                    {
                        auto next = canvas(w, h);
                        if (next.cx != dims.cx || next.cy != dims.cy)
                        {
                            rt = nullptr;
                            back = nullptr;
                            check_hresult(swap->ResizeBuffers(0, next.cx, next.cy, DXGI_FORMAT_UNKNOWN, desc.Flags));
                            check_hresult(swap->GetBuffer(0, IID_PPV_ARGS(back.put())));
                            check_hresult(d->CreateRenderTargetView(back.get(), nullptr, rt.put()));
                            dims = next;
                            commitCanvas();
                        }
                    }
                    else
                        for (int j = 0; j < ((isFlow || useAntiShimmer) ? 2 : 1); j++)
                            makeRtTex(w, h, desc.Format, srcTex[j], srcSrv[j], nullptr);

                    if (useAntiShimmer)
                        makeRtTex(w, h, desc.Format, stableTex, stableSrv, &stableRtv);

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
                if (eco)
                {
                    clearBars(w, h);
                    ctx->CopySubresourceRegion(back.get(), 0, (dims.cx - w) / 2, (dims.cy - h) / 2, 0, src.get(), 0,
                                               &box);
                    frame.Close();
                    auto submitStart = milliseconds();
                    check_hresult(swap->Present(0, 0));
                    stalls.presentTime = milliseconds() - submitStart;
                    stalls.submitted(captured, milliseconds(), skipped);
                    if (!visible)
                    {
                        ShowWindow(out, SW_SHOWNOACTIVATE);
                        visible = true;
                    }
                    checkTestOutput(out);
                    haveSlot = false;
                    frames++;
                    srcCountTick++;
                    outCountTick++;
                    continue;
                }
                ctx->CopySubresourceRegion(srcTex[index].get(), 0, 0, 0, 0, src.get(), 0, &box);
                frame.Close();

                if (!visible)
                {
                    ShowWindow(out, SW_SHOWNOACTIVATE);
                    visible = true;
                }

                // Automatic overload protection: if game hits a severe frame-time stall (>85 ms),
                // drop to lightweight 1-pass bilinear scaling until cadence recovers (<55 ms).
                if (!test)
                {
                    const bool strained =
                        (availableMB >= 0 && availableMB < 1024) || (gpu >= 95 && period > targetMs * 1.15);
                    if (dt > 100 || period > 62 || strained || stalls.training.light)
                    {
                        lightFallback = true;
                        recoverAfter = now + 1800;
                    }
                    else if (now >= recoverAfter && period < targetMs * 1.08 && availableMB >= 1280)
                        lightFallback = false;
                }
                else
                {
                    lightFallback = false;
                }

                auto drawHud = [&]() {
                    if (!hudFlag || test || !psHud)
                        return;
                    wstringstream ss;
                    const wchar_t *mName = lightFallback ? L"LIGHT"
                                           : isFsr1      ? L"FSR1"
                                           : isFlow      ? (flowPausedGpu ? L"FLOW (PAUSED)" : L"FLOW")
                                                         : L"FAST";
                    ss << mName << L"   " << liveGameFps.load() << L"->" << liveOutFps.load() << L" FPS   "
                       << liveFrameMs.load() << L"ms";
                    if (gpu >= 0)
                        ss << L"   GPU " << gpu.load() << L"%";
                    hud.updateAndDraw(ctx.get(), psHud.get(), ss.str());
                };

                auto presentInput = [&](ID3D11ShaderResourceView *inputSrv) {
                    clearBars(vpW, vpH);
                    if (lightFallback)
                    {
                        auto target = rt.get();
                        ctx->OMSetRenderTargets(1, &target, nullptr);
                        D3D11_VIEWPORT vp{float(vpX), float(vpY), float(vpW), float(vpH), 0.0f, 1.0f};
                        ctx->RSSetViewports(1, &vp);
                        setParams(w, h, vpW, vpH);
                        ctx->PSSetShaderResources(0, 1, &inputSrv);
                        ctx->PSSetShader(psScale.get(), nullptr, 0);
                        ctx->Draw(3, 0);
                        clearSrvs();
                    }
                    else if (isFsr1)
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
                        D3D11_VIEWPORT vp{float(vpX), float(vpY), float(vpW), float(vpH), 0.0f, 1.0f};
                        ctx->RSSetViewports(1, &vp);
                        setParams(w, h, vpW, vpH);
                        ctx->PSSetShaderResources(0, 1, &inputSrv);
                        ctx->PSSetShader(psFastSharp.get(), nullptr, 0);
                        ctx->Draw(3, 0);
                        clearSrvs();
                    }
                    drawHud();
                    auto submitStart = milliseconds();
                    check_hresult(swap->Present(0, 0));
                    stalls.presentTime += milliseconds() - submitStart;
                    outCountTick++;
                };

                const int load = gpu.load();
                const bool headroom = test || (!lightFallback && availableMB >= 1536 && load >= 0 &&
                                               load < (flowHistory ? 88 : 80) && period <= 45 && dt < 70);
                flowPausedGpu = isFlow && !headroom;
                if (isFlow && headroom)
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

                    if (history && flowHistory && dt >= 16.0 && dt <= 70.0 && abs(dt - period) < period * 0.40)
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
                        waitStart = milliseconds();
                        if (!waitSlot())
                            break;
                        stalls.queueWait += milliseconds() - waitStart;
                        sleepUntilMs(due);
                    }
                }

                flowHistory = isFlow && headroom;
                ID3D11ShaderResourceView *activeSrcSrv = srcSrv[index].get();
                if (useAntiShimmer && history && !lightFallback)
                {
                    auto stRt = stableRtv.get();
                    D3D11_VIEWPORT vpSt{0.0f, 0.0f, float(w), float(h), 0.0f, 1.0f};
                    ctx->RSSetViewports(1, &vpSt);
                    ctx->OMSetRenderTargets(1, &stRt, nullptr);
                    setParams(w, h, w, h);
                    ID3D11ShaderResourceView *shSrvs[] = {srcSrv[index].get(), srcSrv[1 - index].get()};
                    ctx->PSSetShaderResources(0, 2, shSrvs);
                    ctx->PSSetShader(psAntiShimmer.get(), nullptr, 0);
                    ctx->Draw(3, 0);
                    clearSrvs();
                    activeSrcSrv = stableSrv.get();
                }

                presentInput(activeSrcSrv);
                stalls.submitted(captured, milliseconds(), skipped);
                checkTestOutput(out);
                haveSlot = false;
                frames++;
                srcCountTick++;
                history = true;
                if (isFlow || useAntiShimmer)
                    index ^= 1;
            }
            session.Close();
            rev.revoke();
            pool.Close();
        }
        // Leave the D3D scope first so the swap chain, capture pool and device
        // are gone before creating the thumbnail. Switch only once per F8 session.
        if (stalls.requested != EcoPressure::None && stalls.training.rescueMode < 0 && !stopNow && !stalls.critical &&
            IsWindow(game) && !IsIconic(game) && (test || GetForegroundWindow() == game))
        {
            DestroyWindow(out);
            out = nullptr;
            stalls.captureMs = max<ULONGLONG>(1, GetTickCount64() - stalls.openedTick);
            switchedToDwm = true;
            liveGameFps = liveOutFps = liveFrameMs = 0;
            if (testGuard)
                overlayHit = false;
            useDwm();
        }
    }
    catch (hresult_error const &e)
    {
        failure = e.code();
        errorText = e.message().c_str();
    }
    catch (...)
    {
        failure = E_FAIL;
        errorText = L"Scaling failed.";
    }

    boost.releaseCursorClip();
    // Cleanup failures and memory stops are not evidence that a mode is broken.
    const bool interrupted = stalls.critical || (FAILED(failure) && (stopNow || !IsWindow(game)));
    if (!displaySession.restore())
        errorText = L"Check your desktop resolution and refresh rate. Windows could not restore the original mode.";
    else if (restoreDisplayWindow)
    {
        if (!DisplaySession::restoreWindow(game, stalls.pid, original, originalClient))
            errorText = L"Desktop restored. Check the game's window size before restarting scaling.";
        else if (DisplaySession::ownsWindow(game, stalls.pid))
            stalls.displayRestored = true;
    }
    if (out)
        DestroyWindow(out);
    RECT r{};
    if (changed && GetWindowRect(game, &r) && EqualRect(&r, &expected))
        SetWindowPos(game, nullptr, original.left, original.top, original.right - original.left,
                     original.bottom - original.top, SWP_NOZORDER | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
    monitored.store(nullptr);
    stalls.training.finish(SUCCEEDED(failure) && !stalls.critical && errorText.empty(),
                           switchedToDwm.load(), stalls.directory,
                           interrupted || stalls.displayMismatch || stalls.displayOffset ||
                           (SUCCEEDED(failure) && !errorText.empty()));
    stalls.checkpoint(FAILED(failure) ? "scaler error" : stalls.critical ? "memory guard" : "stopped", failure);
    if (apartment)
        uninit_apartment();
    PostMessage(panel, doneMsg, 0, 0);
}

bool isUtilityExe(const wstring &filenameLower)
{
    static const wchar_t *skip[] = {L"unins",   L"crash",  L"redist",   L"dxsetup", L"vcredist", L"prereq",
                                    L"cleanup", L"contig", L"reporter", L"touchup", L"activat",  L"unitycrash"};
    for (auto *k : skip)
        if (filenameLower.find(k) != wstring::npos)
            return true;
    return false;
}

void refreshGameOpen();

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
        launchUntil = 0;
        loadGameIcon(p.wstring());
        manualPauseUntilSwitch = false;
        statusLine.clear();
        refreshGameOpen();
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

wstring processPath(HWND game)
{
    DWORD id = 0;
    GetWindowThreadProcessId(game, &id);
    winrt::handle p{OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, id)};
    wchar_t buf[32768];
    DWORD length = std::size(buf);
    if (!p || !QueryFullProcessImageNameW(p.get(), 0, buf, &length))
        return {};
    return wstring(buf, length);
}

// One-shot window repair without activating the game or changing the monitor.
// Use the same guarded recovery as Auto. Never edit a running game's files.
int repairWindow(const fs::path &exe)
{
    if (!exe.is_absolute() || !isUnchartedCollection(exe)) return 2;
    const auto cfg = renderTrial::settings(exe);
    if (!renderTrial::known720Window(renderTrial::read(cfg),
            renderTrial::read(cfg.wstring() + L".glide-original"))) return 3;
    struct Match { const fs::path &exe; HWND window{}; unsigned count{}; } match{exe};
    EnumWindows([](HWND w, LPARAM p) -> BOOL {
        auto &m = *reinterpret_cast<Match *>(p);
        if (!IsWindowVisible(w) || GetWindow(w, GW_OWNER) || IsIconic(w) || IsZoomed(w) ||
            (GetWindowLongW(w,GWL_STYLE) & WS_CAPTION) != WS_CAPTION) return TRUE;
        RECT c{};
        if (GetClientRect(w,&c) && c.right >= 1280 && c.bottom >= 600 &&
            !_wcsicmp(processPath(w).c_str(),m.exe.c_str()))
        {
            m.window = w;
            ++m.count;
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&match));
    if (match.count != 1) return 4;
    DWORD pid{};
    MONITORINFO mi{sizeof(mi)};
    if (!GetWindowThreadProcessId(match.window,&pid) ||
        !GetMonitorInfoW(MonitorFromWindow(match.window,MONITOR_DEFAULTTONULL),&mi) ||
        mi.rcMonitor.right-mi.rcMonitor.left <= 1280 || mi.rcMonitor.bottom-mi.rcMonitor.top <= 720 ||
        _wcsicmp(processPath(match.window).c_str(),exe.c_str())) return 5;
    auto result = DisplaySession::recoverDesktopSize(match.window,pid,mi.rcMonitor);
    RECT c{};
    if (result == DisplaySession::Recovery::Failed || !DisplaySession::ownsWindow(match.window,pid) ||
        !GetClientRect(match.window,&c) || c.right != 1280 || c.bottom != 720) return 6;
    return 0;
}

// Only scan while the panel is visible. Match the full image path so
// different games with identically named launchers cannot share an action.
bool selectedWindowOpen()
{
    if (pathName.empty()) return false;
    bool found = false;
    EnumWindows([](HWND h, LPARAM data) -> BOOL {
        if (h != panel && IsWindowVisible(h) && !GetWindow(h, GW_OWNER) &&
            !_wcsicmp(processPath(h).c_str(), pathName.c_str()))
        {
            *reinterpret_cast<bool *>(data) = true;
            return FALSE;
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&found));
    return found;
}

void refreshGameOpen()
{
    gameOpen = !test && !active && !inTray && selectedWindowOpen();
    if (gameOpen) launchUntil = 0;
}

void begin(HWND g, int rescue = -1)
{
    if (!test && (pathName.empty() || g != GetForegroundWindow() ||
                  _wcsicmp(processPath(g).c_str(), pathName.c_str())))
    {
        statusLine = L"Focus the selected game and press F8.";
        return;
    }
    // The elevation prompt can take focus while the display is switching.
    // Queue the original request on the existing foreground-game timer.
    // A missing or declined helper must not block ordinary scaling.
    if (!test && rescue < 0 && !recorder.process && dynamicEnabled && learning == 2 &&
        !limiterReady() && GetTickCount64() < limiterStartingUntil)
    {
        if (!armUntil)
        {
            armUntil = GetTickCount64() + 30000;
            SetTimer(panel, 5, 150, nullptr);
        }
        return;
    }
    armUntil = 0;
    KillTimer(panel, 5);
    widthNow = heightNow = outWidthNow = outHeightNow = 0;
    liveGameFps = liveOutFps = liveFrameMs = 0;
    flowPausedGpu = false;
    source = g;
    stopNow = false;
    active = true;
    switchedToDwm = false;
    if (!test)
        panelUi.shutdown(); // Recreate the UI lazily on the first paint after scaling.
    frames = 0;
    mixed = 0;
    errorText.clear();
    skipped = 0;
    try
    {
        auto log = make_shared<StallLog>();
        lastRun = log;
        auto dir = test ? fs::path{} : gameLibrary.file.parent_path();
        if (soak || testGuard || testRescue)
        {
            dir = home / "runs" / (testRescue ? "rescue-test" : soak ? "self-test" : "guard-test");
            fs::create_directories(dir);
        }
        bool benchmark = !!recorder.process;
        if (!test && !benchmark && rescue < 0)
        {
            // Release unused Glide heap pages after retiring the UI and prior session.
            // Never evict game pages or run a periodic working-set trim.
            MEMORYSTATUSEX mem{sizeof(mem)};
            if (GlobalMemoryStatusEx(&mem))
                log->tightStart = tightMemory(int(mem.ullAvailPhys >> 20), int(mem.ullAvailPageFile >> 20));
            HEAP_OPTIMIZE_RESOURCES_INFORMATION opt{HEAP_OPTIMIZE_RESOURCES_CURRENT_VERSION, 0};
            log->heapCleaned = !!HeapSetInformation(nullptr, HeapOptimizeResources, &opt, sizeof(opt));
        }
        bool identified = !test && !pathName.empty() && !_wcsicmp(processPath(g).c_str(), pathName.c_str());
        log->attachGame(g, (identified && learning && !benchmark) || soak);
        if (identified)
            log->training.syncedLimit = syncedFrameLimit(pathName);
        // Read both campaigns. Only the explicit U4 trial can edit the shared file.
        if (identified && isUnchartedCollection(pathName))
        {
            const auto cfg = renderTrial::settings(pathName);
            const auto settings = renderTrial::read(cfg);
            log->training.renderPercent = renderTrial::percent(settings);
            if (!settings.empty()) log->training.renderFile = cfg;
            if (integrated && !benchmark && rescue < 0 && learning == 2 && ecoGuard &&
                scaleMode == ScaleMode::Display && renderTrial::known720Window(
                    settings, renderTrial::read(cfg.wstring() + L".glide-original")))
            {
                MONITORINFO mi{sizeof(mi)};
                if (GetMonitorInfoW(MonitorFromWindow(g, MONITOR_DEFAULTTONEAREST), &mi))
                {
                    auto result = DisplaySession::recoverDesktopSize(g, log->pid, mi.rcMonitor);
                    if (result == DisplaySession::Recovery::Failed || GetForegroundWindow() != g)
                    {
                        statusLine = L"Set Uncharted to 1280x720 windowed and press F8 again.";
                        active = false;
                        manualPauseUntilSwitch = true;
                        return;
                    }
                    if (result == DisplaySession::Recovery::Corrected) ++log->displayCorrections;
                }
            }
            log->gameFreeMiB = renderTrial::freeMiB(fs::path(pathName).parent_path());
            log->shaderFreeMiB = renderTrial::defaultCacheFreeMiB(pathName);
        }
        if (identified && dynamicEnabled && learning == 2 && !benchmark && !log->training.syncedLimit &&
            limiterReady())
            log->training.limitPid = log->pid;
        auto chosen = scaleMode;
        if ((identified && learning && !benchmark) || soak || testRescue)
        {
            try
            {
                auto path = !dir.empty() && !test ? modelFile(dir, gameLibrary.key()) : fs::path{};
                // Give the test panel an isolated, fresh model for each run.
                if (soak || testRescue)
                {
                    static const auto testStart = GetTickCount64();
                    path = modelFile(dir, L"panel-" + to_wstring(GetCurrentProcessId()) + L"-" +
                                          to_wstring(testStart));
                }
                MONITORINFO monitor{sizeof(monitor)};
                log->training.alreadyFull = !test && rescue < 0 && integrated && learning == 2 &&
                    ecoGuard && !adaptive && (scaleMode == ScaleMode::Eco || scaleMode == ScaleMode::Display) &&
                    GetMonitorInfoW(MonitorFromWindow(g,MONITOR_DEFAULTTONULL),&monitor) &&
                    DisplaySession::covers(clientRectScreen(g),monitor.rcMonitor);
                chosen = log->training.start(g, testRescue ? nullptr : log->process.get(), path, learning, scaleMode,
                                             targetFps, adaptive, ecoGuard);
                auto &training = log->training;
                training.allowRescue = training.enabled && (!test || testRescue) && rescue < 0 && learning == 2;
                if (rescue >= 0 && rescue < 6 && training.enabled && !training.bandit.modes[rescue].blocked)
                {
                    training.selected = rescue;
                    chosen = ScaleMode(rescue);
                }
            }
            catch (...) { log->training.enabled = false; }
        }
        if (log->training.exhausted)
        {
            statusLine = log->training.summary;
            active = false;
            lastRun.reset();
            InvalidateRect(panel, nullptr, FALSE);
            manualPauseUntilSwitch = true;
            return;
        }
        // Avoid allocating capture surfaces only to tear them down seconds later.
        auto &t = log->training;
        if (!test && rescue < 0 && t.enabled && learning == 2 && ecoGuard)
        {
            const bool busy = integrated && gpu.load() >= 95 && GetTickCount64() - lastGpuSample.load() <= 3500;
            const int lean = t.bandit.underPressure(t.base, t.selected, log->tightStart, busy);
            if (lean != t.selected)
            {
                chosen = ScaleMode(lean);
                t.selected = lean;
                log->pressureOverride = true;
            }
            if ((log->tightStart || log->pressureOverride) && !t.captures()) t.allowRescue = false;
        }
        if (chosen != ScaleMode::Display) t.alreadyFull = false;
        // Keep measured runs on the explicitly selected backend.
        log->open(dir, chosen, adaptive, !test && ecoGuard && !benchmark && rescue < 0, telemetryAdapter.get());
        log->benchmark = benchmark;
        if (!test && !benchmark && chosen == ScaleMode::Display && integrated &&
            singleGpu && t.enabled && t.counterReady)
            log->meter.init(t.luid);
        log->training.engageLimiter(log->tightStart);
        monitored.store(log);
        worker = thread(run, g, chosen, adaptive, sceneryBoost, antiShimmer, sharpLevel, targetFps, gameBoost, showHud);
    }
    catch (...)
    {
        if (lastRun) lastRun->training.releaseLimiter();
        monitored.store(nullptr);
        active = false;
        manualPauseUntilSwitch = true;
        statusLine = L"Could not allocate the scaler. Close unused apps and retry.";
        if (test)
            DestroyWindow(panel);
    }
}

void tuningMenu(HWND w)
{
    if (pathName.empty() || gameLibrary.file.empty())
    {
        statusLine = L"Select a game to set its learning preferences.";
        return;
    }
    auto model = modelFile(gameLibrary.file.parent_path(), gameLibrary.key());
    bool haveLast = model == lastModel && lastChoice >= 0 && !lastContext.empty();
    HMENU menu = CreatePopupMenu();
    const wchar_t *options[] = {L"Off — use my settings", L"Observe — learn with my selected mode",
                                L"Auto — compare modes across sessions"};
    for (int i = 0; i < 3; ++i)
        AppendMenu(menu, MF_STRING | (learning == i ? MF_CHECKED : 0), 1 + i, options[i]);
    AppendMenu(menu, MF_SEPARATOR, 0, nullptr);
    if (haveLast)
    {
        wstring avoid = wstring(L"Avoid ") + modeName(lastChoice) + L" in Auto for this setup";
        AppendMenu(menu, MF_STRING, 4, avoid.c_str());
        AppendMenu(menu, MF_STRING, 5, L"Last session details");
    }
    AppendMenu(menu, MF_STRING, 6, L"Reset this game's learning...");
    POINT pt;
    GetCursorPos(&pt);
    int command = TrackPopupMenu(menu, TPM_RETURNCMD, pt.x, pt.y, 0, w, nullptr);
    DestroyMenu(menu);
    if (command >= 1 && command <= 3)
    {
        learning = command - 1;
        gameLibrary.save();
        statusLine = learning == 2 ? L"Auto tries Eco, Windows or Fast Sharp between runs. Observe locks your mode."
                   : learning ? L"Observe uses your mode. Play for at least 25 seconds, then stop with F8."
                              : L"Learning is off. The existing safety guards remain active.";
    }
    if (command == 4 && haveLast)
    {
        Training data;
        data.context = lastContext;
        data.file = model;
        data.selected = lastChoice;
        data.load();
        data.bandit.modes[lastChoice].blocked = true;
        data.bandit.modes[lastChoice].automaticBlock = false;
        statusLine = data.saveArm() ? L"Auto will avoid this mode. Reset learning to allow it again."
                                    : L"Could not update the local model.";
    }
    if (command == 5 && haveLast)
    {
        Training data;
        data.context = lastContext;
        data.file = model;
        data.load();
        wstring body = L"Last mode: " + wstring(modeName(lastChoice)) + L"\n\n" + lastDisplayStats;
        for (int i = 0; i < 6; ++i)
        {
            auto &a = data.bandit.modes[i];
            if (a.runs || a.blocked || a.noSignal)
                body += wstring(modeName(i)) + L"     " + to_wstring(a.runs) + L" runs     " +
                        (a.runs ? to_wstring(lround(100 * a.mean)) + L"/100" : L"Unscored") +
                        (a.automaticBlock ? L"     Scaler failed" : a.blocked ? L"     Avoid" :
                         a.noSignal ? L"     Counter unavailable" : L"") + L"\n";
        }
        body += L"\nScores consider process rate, capture throughput when available, dips and output gaps. They do not measure "
                L"displayed FPS, visual quality or input latency.\n\nLocal samples\n" +
                (model.parent_path() / L"last-rates.csv").wstring();
        MessageBox(w, body.c_str(), L"Local learning for the last setup", MB_OK | MB_ICONINFORMATION);
    }
    if (command == 6 && MessageBox(w, L"Forget all learned scores for this game? Your settings stay unchanged.",
                                    L"Reset learning", MB_YESNO | MB_DEFBUTTON2) == IDYES)
    {
        error_code ec;
        fs::remove(model, ec);
        if (!ec && lastModel == model)
            lastChoice = -1;
        statusLine = ec ? L"Could not reset this profile." : L"This game's learning history has been reset.";
    }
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
        nid.hIcon = appIcon;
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

LRESULT CALLBACK proc(HWND w, UINT msg, WPARAM a, LPARAM b)
{
    switch (msg)
    {
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT:
        if (!test && (active || (panelSleeping && GetForegroundWindow() != w)))
            ValidateRect(w, nullptr);
        else
            panelUi.render(w);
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
        if (active)
        {
            DragFinish((HDROP)a);
            return 0;
        }
        armUntil = 0;
        KillTimer(w, 5);
        wchar_t file[32768];
        if (DragQueryFile((HDROP)a, 0, file, 32768))
            choose(file);
        DragFinish((HDROP)a);
        InvalidateRect(w, nullptr, FALSE);
        return 0;
    }
    case WM_KEYDOWN:
        if (active || test || (b & (1LL << 30))) return 0;
        if (a == VK_TAB)
        {
            const int tab[] = {HIT_PRIMARY, HIT_ADVANCED, HIT_PICK};
            const int count = pathName.empty() ? 2 : 3;
            int i = 0;
            while (i < count && tab[i] != focusId) ++i;
            bool back = GetKeyState(VK_SHIFT) < 0;
            focusId = tab[i == count ? (back ? count-1 : 0) : (i + (back ? count-1 : 1)) % count];
            InvalidateRect(w, nullptr, FALSE);
            return 0;
        }
        if (a == VK_ESCAPE && armUntil)
            return SendMessage(w, WM_COMMAND, HIT_PRIMARY, 0);
        if ((a == VK_RETURN || a == VK_SPACE) && focusId)
            return SendMessage(w, WM_COMMAND, focusId, 0);
        break;
    case WM_LBUTTONDOWN:
        if (!active)
        {
            focusId = 0;
            pressedId = hitTest(GET_X_LPARAM(b), GET_Y_LPARAM(b));
            if (pressedId) SetCapture(w);
            InvalidateRect(w, nullptr, FALSE);
        }
        return 0;
    case WM_CAPTURECHANGED:
        pressedId = 0;
        return 0;
    case WM_LBUTTONUP: {
        int id = hitTest(GET_X_LPARAM(b), GET_Y_LPARAM(b));
        bool clicked = id && id == pressedId;
        if (GetCapture() == w) ReleaseCapture();
        if (clicked) return SendMessage(w, WM_COMMAND, id, 0);
        return 0;
    }
    case WM_COMMAND: {
        int id = LOWORD(a);
        if (active || test || !id) return 0;
        if (id == HIT_PRIMARY)
        {
            if (armUntil) id = HIT_START;
            else if (pathName.empty()) id = HIT_PICK;
            else
            {
                bool wasOpen = gameOpen;
                refreshGameOpen();
                if (wasOpen && !gameOpen)
                {
                    statusLine = L"The game window closed. Launch the game again to continue.";
                    InvalidateRect(w, nullptr, FALSE);
                    return 0;
                }
                id = gameOpen ? HIT_START : HIT_LAUNCH;
            }
        }
        if (id == HIT_PICK) id = pickMenu(w);
        else if (id == HIT_ADVANCED) id = advancedMenu(w);
        if (!id || active) return 0;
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
                statusLine.clear();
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
        case HIT_MEMORY:
            if (!recorder.process)
            {
                try { statusLine = prep::review(w,pathName); }
                catch (...) { statusLine = L"Background window review unavailable."; }
            }
            break;
        case HIT_AUTOTUNE:
            gameLibrary.autoTune(pathName);
            statusLine = L"Auto Tune applied a hardware preset. Verify performance in your game.";
            break;
        case HIT_LEARN:
            tuningMenu(w);
            break;
        case HIT_DYNAMIC:
            if (!gameLibrary.file.empty() && WritePrivateProfileStringW(L"Library", L"Dynamic",
                    dynamicEnabled ? L"0" : L"1", gameLibrary.file.c_str()))
            {
                dynamicEnabled = !dynamicEnabled;
                if (dynamicEnabled) startLimiter();
                statusLine = dynamicEnabled ? L"Dynamic 30–35 enabled for Auto. Approve the RTSS helper if prompted."
                                            : L"Dynamic limits off.";
            }
            else statusLine = L"Could not save the dynamic limiter setting.";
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
                gameOpen = false;
                focusId = 0;
                statusLine.clear();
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
            if (GetTickCount64() < launchUntil)
                break;
            if (pathName.empty())
                browse(false);
            else if ((GetKeyState(VK_SHIFT) & 0x8000) && renderTrial::supported(pathName))
            {
                auto args = L"--render-trial \"" + pathName + L"\"";
                if ((INT_PTR)ShellExecute(w, L"open", (home / L"Glide.exe").c_str(), args.c_str(),
                                          home.c_str(), SW_SHOWNORMAL) <= 32)
                    statusLine = L"Could not start the render test.";
                else
                {
                    launchUntil = GetTickCount64() + 8000;
                    statusLine.clear();
                }
            }
            else if ((INT_PTR)ShellExecute(w, L"open", pathName.c_str(), nullptr,
                                           fs::path(pathName).parent_path().c_str(), SW_SHOWNORMAL) <= 32)
                statusLine = L"Launch failed. Open through your launcher, then press F8.";
            else
            {
                launchUntil = GetTickCount64() + 8000;
                statusLine.clear();
            }
            break;
        case HIT_SCENERY:
            sceneryBoost = !sceneryBoost;
            gameLibrary.save();
            break;
        case HIT_GUARD:
            ecoGuard = !ecoGuard;
            gameLibrary.save();
            statusLine = ecoGuard ? L"Eco can switch to Windows scaling after sustained stalls or low memory."
                                  : L"Eco will stay in capture mode. Critical memory protection stays on.";
            break;
        case HIT_SHIMMER:
            antiShimmer = !antiShimmer;
            gameLibrary.save();
            break;
        case HIT_SHARP: case HIT_SHARP+1: case HIT_SHARP+2:
            sharpLevel = id - HIT_SHARP;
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
        case HIT_TARGET_FPS: case HIT_TARGET_FPS+1: case HIT_TARGET_FPS+2:
        case HIT_TARGET_FPS+3: case HIT_TARGET_FPS+4:
            targetFps = fpsOptions[id - HIT_TARGET_FPS];
            gameLibrary.save();
            break;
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
            if (id >= HIT_MODE_BASE && id <= HIT_MODE_BASE + 5)
            {
                scaleMode = ScaleMode(id - HIT_MODE_BASE);
                gameLibrary.save();
                statusLine = learning == 2 ? L"Starting mode saved. Auto can choose another mode on later runs."
                           : scaleMode == ScaleMode::Flow ? L"Motion Flow active when GPU < 88%."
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
            // Wait for the panel to own the test point before overlaying it.
            if (WindowFromPoint({400, 296}) != w)
                return 0;
            KillTimer(w, 4);
            baselineHit = w;
            begin(w);
            return 0;
        }
        if (soak && a == 8)
        {
            // Exercise real surface recreation, then leave a quiet interval to check gap logging.
            if (++soakTicks % 4 == 0)
            {
                KillTimer(w, 2);
                SetTimer(w, 9, 280, nullptr);
            }
            else
            {
                RECT rect{0, 0, TEST_W + ((soakTicks % 4 == 2) ? 140 : 0), TEST_H};
                AdjustWindowRect(&rect, GetWindowLong(w, GWL_STYLE), FALSE);
                SetWindowPos(w, nullptr, 0, 0, rect.right - rect.left, rect.bottom - rect.top,
                             SWP_NOMOVE | SWP_NOACTIVATE | SWP_NOZORDER);
            }
            return 0;
        }
        if (soak && a == 9)
        {
            KillTimer(w, 9);
            SetTimer(w, 2, 40, nullptr);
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
            if (a == 7 && !active)
            {
                wofstream log(home / L"test.log");
                log << L"Test panel did not own the click-through point before capture. Visible "
                    << IsWindowVisible(w) << L", minimized " << IsIconic(w) << endl;
                DestroyWindow(w);
            }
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
        if (a == 1 && !active && !test)
        {
            const HWND front = GetForegroundWindow();
            const bool gameFocused = front && front != w && !pathName.empty() &&
                                     !_wcsicmp(processPath(front).c_str(),pathName.c_str());
            bool sleepPanel = inTray || IsIconic(w) || gameFocused;
            if (panelSleeping.exchange(sleepPanel) != sleepPanel)
            {
                if (sleepPanel) panelUi.shutdown();
                else InvalidateRect(w,nullptr,FALSE);
            }
        }
        if (a == 1 && !active && !test && !panelSleeping)
        {
            static ULONGLONG nextScan = 0;
            if (GetTickCount64() >= nextScan)
            {
                refreshGameOpen();
                nextScan = GetTickCount64() + 2000;
            }
        }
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
        // Never waste GPU Direct2D repaints on the hidden panel while scaling is active.
        if (!active && !panelSleeping && !IsIconic(w) && !inTray)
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
        // F8 can be used without the launcher. Do not train one game's
        // profile on a different foreground process.
        auto actual = processPath(g);
        bool different = _wcsicmp(actual.c_str(), pathName.c_str()) != 0;
        if (!hotkeyTarget(actual, pathName, recorder.process || (different && selectedWindowOpen())) ||
            g != GetForegroundWindow())
        {
            statusLine = L"Focus your game or select a different running game in Glide.";
            InvalidateRect(panel, nullptr, FALSE);
            return 0;
        }
        if (different)
            choose(actual);
        begin(g);
        return 0;
    }
    case doneMsg:
        worker.join();
        active = false;
        if (lastRun && lastRun->training.rescueMode >= 0 && !stopNow && !switchedToDwm &&
            errorText.empty() && !recorder.process && IsWindow(source) && !IsIconic(source) &&
            (testRescue || (!test && source == GetForegroundWindow() && !pathName.empty() &&
                            !_wcsicmp(processPath(source).c_str(), pathName.c_str()))))
        {
            if (testRescue)
            {
                testPixels = testHit = overlayHit = layeredOk = false;
                testOutput = nullptr;
            }
            begin(source, lastRun->training.rescueMode.load());
            return 0;
        }
        refreshGameOpen();
        lastChoice = -1;
        if (lastRun && lastRun->training.enabled)
        {
            lastModel = lastRun->training.file;
            lastContext = lastRun->training.context;
            lastChoice = switchedToDwm ? int(ScaleMode::Windows) : lastRun->training.selected;
            lastDisplayStats.clear();
            const auto &t = lastRun->training;
            if (lastChoice == int(ScaleMode::Display) && t.primary.processCount)
            {
                const auto &d = t.drops;
                wostringstream stats;
                stats << fixed << setprecision(1) << L"Game FPS     " << t.primary.processTotal / t.primary.processCount;
                if (d.heavyCount) stats << L"     GPU-heavy scenes     " << d.heavyTotal / d.heavyCount;
                if (t.renderChanged)
                    stats << L"\nRender scale changed or could not be verified. Learning skipped.";
                else if (t.renderPercent) stats << L"\nConfigured render scale     " << t.renderPercent << L"%";
                if (t.standbySamples)
                    stats << L"\nLimiter samples     " << t.standbySamples << L" standby     "
                          << t.limitedSamples << L" capped";
                stats << L"\nSharp FPS drops     " << d.drops;
                if (t.pauses.seenAdvance)
                {
                    stats << L"\nGame counter pauses ≥125 ms     " << t.pauses.pauses
                          << L"     ≥500 ms     " << t.pauses.severe;
                    if (t.pauses.disabled) stats << L"  (partial)";
                }
                if (d.drops)
                {
                    if (t.directLoad.polls && lastRun->directGpuSamples)
                        stats << L"\nWith game GPU at 95% or higher     " << d.saturated;
                    stats << L"\nWith low RAM and page traffic     " << d.pressured
                          << L"\nWith heavy game reads and page traffic     " << d.streaming
                          << L"\nCounts can overlap. Timing alone cannot establish a cause.";
                }
                lastDisplayStats = stats.str() + L"\n\n";
            }
        }
        if (!errorText.empty())
        {
            manualPauseUntilSwitch = true;
            statusLine = errorText;
        }
        else if (switchedToDwm)
            statusLine = L"Switched to Windows. " + (lastRun ? lastRun->training.summary : wstring{});
        else if (lastRun && !lastRun->training.summary.empty())
            statusLine = lastRun->training.summary;
        else if (!test && learning && lastRun && lastRun->training.policy && !lastRun->training.counterReady)
            statusLine = L"Scaling stopped. Windows frame counters unavailable for this game. No score saved.";
        else if (lastRun && lastRun->mode == ScaleMode::Windows)
            statusLine = L"Windows scaling stopped.";
        else if (lastRun && lastRun->mode == ScaleMode::Display)
            statusLine = L"Native display mode restored.";
        else
            statusLine = L"Stopped   /   " + to_wstring(frames) + L" source, " + to_wstring(mixed) + L" flow, " +
                         to_wstring(skipped) + L" stale skipped";
        lastRun.reset();
        if (!inTray)
            InvalidateRect(w, nullptr, FALSE);
        if (test)
        {
            wofstream log(home / L"test.log");
            log << L"Visible marker " << testPixels << L", underlying window hit " << testHit << L", panel saw overlay "
                << panelSawOverlay << L", output-thread hit " << overlayHit << L", layered " << layeredOk << endl;
            if (soak)
                log << L"Capture pool resizes " << resizeCount.load() << endl;
            // Keep the diagnostic readable in the default Windows stream locale.
            auto diagnostic = statusLine;
            replace(diagnostic.begin(), diagnostic.end(), L'•', L'|');
            log << diagnostic << L"  " << widthNow << L"x" << heightNow << L" GPU " << gpu << endl;
            DestroyWindow(w);
        }
        return 0;
    case WM_DESTROY:
        if (inTray)
            toggleTray(w, false);
        panelUi.shutdown();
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
            bool fail =
                test && (!testPixels || !testHit || !overlayHit || !layeredOk || panelSawOverlay ||
                         (scaleMode == ScaleMode::Windows ? widthNow < 1 : (needFrames && frames < 5)) ||
                         (needFlow && mixed < 1) || (testGuard && !switchedToDwm) ||
                         (soak && (resizeCount < 8 || frames < 100)) ||
                         (testRescue && (frames < 100 || statusLine.find(L"capture fallback") == wstring::npos)) ||
                         !errorText.empty());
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
    if (argStr == L"--repair-window")
    {
        int result = 1;
        try { if (argc == 3) result = repairWindow(argv[2]); } catch (...) {}
        LocalFree(argv);
        uninit_apartment();
        return result;
    }
    if (argStr == L"--train-history")
    {
        int result = 1;
        try
        {
            gameLibrary.open();
            if (argc == 5 && !gameLibrary.file.empty())
            {
                pathName = argv[2];
                const int w = _wtoi(argv[3]), h = _wtoi(argv[4]);
                if (fs::path(pathName).is_absolute() && w > 0 && h > 0)
                {
                    const auto model = modelFile(gameLibrary.file.parent_path(),gameLibrary.key());
                    for (int power : {0,1})
                        if (replayWorkload(model,power,w,h)) result = 0;
                }
            }
        }
        catch (...) {}
        LocalFree(argv);
        uninit_apartment();
        return result;
    }
    if (argStr == L"--render-trial" && argc == 3)
    {
        fs::path game(argv[2]);
        LocalFree(argv);
        int result = renderTrial::run(game);
        uninit_apartment();
        return result;
    }
    if (argStr == L"--test-learning")
    {
        if (argv)
            LocalFree(argv);
        const auto path = home / "runs" / ("policy-test-" + to_string(GetCurrentProcessId()) + "-" +
                                            to_string(GetTickCount64()));
        int result = 1;
        try { result = testLearning(path); } catch (...) {}
        uninit_apartment();
        return result;
    }
    soak = argStr == L"--test-soak";
    testRescue = argStr == L"--test-rescue";
    testGuard = argStr == L"--test-guard";
    if (argStr == L"--test-eco" || soak || testGuard)
    {
        scaleMode = ScaleMode::Eco;
        test = true;
    }
    else if (argStr == L"--test-dwm" || testRescue)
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
        telemetryAdapter = ad.try_as<IDXGIAdapter3>();
        DXGI_ADAPTER_DESC1 info{};
        ad->GetDesc1(&info);
        gpuName = info.Description;
        integrated = info.DedicatedVideoMemory < 1024ULL * 1024 * 1024;
        for (UINT i = 1; integrated; ++i)
        {
            Ptr<IDXGIAdapter1> extra;
            auto hr = f->EnumAdapters1(i, extra.put());
            if (hr == DXGI_ERROR_NOT_FOUND) { singleGpu = true; break; }
            if (FAILED(hr) || FAILED(extra->GetDesc1(&info)) || !(info.Flags & DXGI_ADAPTER_FLAG_SOFTWARE))
                break;
        }
    }

    if (!test)
    {
        gameLibrary.resetDefaults();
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

    openGpuQuery();
    sample();

    WNDCLASS wc{};
    wc.hInstance = instance;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.lpfnWndProc = outputProc;
    wc.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH);
    wc.lpszClassName = L"GlideOutput";
    RegisterClass(&wc);
    wc.lpfnWndProc = proc;
    appIcon = wc.hIcon = LoadIcon(instance, MAKEINTRESOURCE(101));
    wc.lpszClassName = L"GlidePanel";
    RegisterClass(&wc);

    DWORD style = WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    RECT r{0, 0, test ? TEST_W : PANEL_W, test ? TEST_H : PANEL_H};
    AdjustWindowRect(&r, style, FALSE);
    panel =
        CreateWindowEx(WS_EX_ACCEPTFILES, wc.lpszClassName, L"Glide  /  Intelligent Game Scaler", style, CW_USEDEFAULT,
                       CW_USEDEFAULT, r.right - r.left, r.bottom - r.top, nullptr, nullptr, instance, nullptr);
    if (!panel)
    {
        if (argv)
            LocalFree(argv);
        return 2;
    }
    try
    {
        telemetryExit.attach(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        telemetryThread = thread(telemetryLoop);
    }
    catch (...)
    {
        DestroyWindow(panel);
        if (query)
            PdhCloseQuery(query);
        if (argv)
            LocalFree(argv);
        uninit_apartment();
        return 2;
    }
    BOOL dark = TRUE;
    DwmSetWindowAttribute(panel, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof dark);
    DWORD corner = 2; // DWMWCP_ROUND
    DwmSetWindowAttribute(panel, 33 /* DWMWA_WINDOW_CORNER_PREFERENCE */, &corner, sizeof corner);

    shortcut = !test && RegisterHotKey(panel, 1, MOD_NOREPEAT, VK_F8);
    if (shortcut && !gameLibrary.file.empty())
    {
        dynamicEnabled = GetPrivateProfileIntW(L"Library", L"Dynamic", 0, gameLibrary.file.c_str()) == 1;
        startLimiter();
    }
    if (!test && !shortcut)
        statusLine = L"F8 hotkey busy (close older Glide or use Start scaling).";
    refreshGameOpen();
    ShowWindow(panel, test ? SW_SHOWNOACTIVATE : SW_SHOW);
    if (test)
        SetWindowPos(panel, HWND_TOPMOST, 150, 40, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    UpdateWindow(panel);
    SetTimer(panel, 1, 800, nullptr);

    if (test)
    {
        SetTimer(panel, 2, 40, nullptr);
        SetTimer(panel, 3, testRescue ? 56000 : soak ? 35000 : testGuard ? 5500 : 2500, nullptr);
        SetTimer(panel, 7, testRescue ? 62000 : soak ? 40000 : 10000, nullptr);
        if (soak)
            SetTimer(panel, 8, 1200, nullptr);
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
    telemetryStop = true;
    if (telemetryExit) SetEvent(telemetryExit.get());
    if (telemetryThread.joinable())
        telemetryThread.join();
    if (query)
        PdhCloseQuery(query);
    uninit_apartment();
    return int(msg.wParam);
}
