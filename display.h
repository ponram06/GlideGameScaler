#pragma once

// Every output pass overwrites its full centered viewport. A discard
// swap chain still needs the surrounding pixels repainted each frame.
inline UINT letterboxBands(SIZE canvas, LONG width, LONG height, D3D11_RECT (&out)[4])
{
    const LONG x = (canvas.cx - width) / 2, y = (canvas.cy - height) / 2;
    UINT n = 0;
    if (y > 0) out[n++] = {0, 0, canvas.cx, y};
    if (y + height < canvas.cy) out[n++] = {0, y + height, canvas.cx, canvas.cy};
    if (x > 0) out[n++] = {0, y, x, y + height};
    if (x + width < canvas.cx) out[n++] = {x + width, y, canvas.cx, y + height};
    return n;
}
#include <filesystem>
#include <fstream>

// Both campaigns use the same display settings but separate shader stores.
inline bool isLostLegacy(const std::filesystem::path &exe)
{
    auto name = exe.filename().wstring();
    return !_wcsicmp(name.c_str(), L"tll.exe") || !_wcsicmp(name.c_str(), L"tll-l.exe");
}
inline bool isUnchartedCollection(const std::filesystem::path &exe)
{
    auto name = exe.filename().wstring();
    return !_wcsicmp(name.c_str(), L"u4.exe") || !_wcsicmp(name.c_str(), L"u4-l.exe") || isLostLegacy(exe);
}

// A Glide target alone is not a game limiter.
inline int syncedFrameLimit(const std::filesystem::path &exe)
{
    if (!isUnchartedCollection(exe)) return 0;
    auto file = exe.parent_path() / L"Uncharted4_data" / L"screeninfo.cfg";
    std::error_code ec;
    if (!std::filesystem::is_regular_file(file, ec) || std::filesystem::file_size(file, ec) > 65536 || ec)
        return 0;
    std::ifstream input(file);
    std::string line;
    int limit = 0, sync = 0;
    while (std::getline(input, line))
    {
        if (line.starts_with("FPSLimit=")) limit += line == "FPSLimit=1" ? 1 : 2;
        if (line.starts_with("VSync=")) sync += line == "VSync=1" ? 1 : 2;
    }
    return input.eof() && limit == 1 && sync == 1 ? 30 : 0;
}

// Native display mode matching and best-effort restoration.
struct DisplaySession
{
    static bool covers(const RECT &client, const RECT &screen)
    {
        return screen.right > screen.left && screen.bottom > screen.top &&
               EqualRect(&client,&screen);
    }
    bool active = false;
    wstring deviceName;
    DEVMODEW original{};
    int targetW = 0, targetH = 0, targetHz = 0;

    // A windowed game can adopt the desktop minus its title bar on a
    // display change. Only repair this specific shape, never a normal 16:9
    // window or a borderless/fullscreen surface.
    static bool desktopSized(SIZE client, SIZE desktop)
    {
        return desktop.cx >= 1600 && desktop.cy >= 1000 &&
               client.cx == desktop.cx && desktop.cy - client.cy >= 16 &&
               desktop.cy - client.cy <= 80 && client.cy * 16 > client.cx * 9 + 16 * 32;
    }

    static bool ownsWindow(HWND game, DWORD owner)
    {
        DWORD pid = 0;
        return owner && GetWindowThreadProcessId(game, &pid) && pid == owner;
    }

    // Size the client, including the current non-client margins exactly once.
    // A monitor change can change those margins even when the game didn't resize.
    static bool place(HWND game, DWORD owner, POINT pos, SIZE wanted)
    {
        RECT outer{}, client{};
        if (!ownsWindow(game, owner) || IsIconic(game) || IsZoomed(game) ||
            !GetWindowRect(game, &outer) || !GetClientRect(game, &client) ||
            client.right <= 0 || client.bottom <= 0 || wanted.cx <= 0 || wanted.cy <= 0)
            return false;
        auto width = outer.right - outer.left + wanted.cx - client.right;
        auto height = outer.bottom - outer.top + wanted.cy - client.bottom;
        UINT flags = SWP_NOZORDER | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS;
        if (client.right == wanted.cx && client.bottom == wanted.cy) flags |= SWP_NOSIZE;
        return width > 0 && height > 0 &&
               SetWindowPos(game, nullptr, pos.x, pos.y, width, height, flags);
    }

    // Refresh frame offsets after a mode change. The non-client margins
    // can change even after the game has received its first resize.
    static bool alignClient(HWND game, DWORD owner, POINT origin, SIZE wanted)
    {
        RECT outer{};
        POINT client{};
        if (!ownsWindow(game,owner) || !GetWindowRect(game,&outer) || !ClientToScreen(game,&client))
            return false;
        return place(game,owner,{outer.left+origin.x-client.x,outer.top+origin.y-client.y},wanted);
    }
    enum class Recovery { Skipped, Corrected, Failed };
    static bool shortened720(SIZE client)
    {
        return client.cx == 1280 && (client.cy == 636 || client.cy == 695);
    }
    static Recovery recoverDesktopSize(HWND game, DWORD owner, RECT desktop)
    {
        RECT c{};
        SIZE screen{desktop.right - desktop.left, desktop.bottom - desktop.top};
        if (!GetClientRect(game, &c) || screen.cx < 1280 || screen.cy < 720 ||
            (!desktopSized({c.right, c.bottom}, screen) && !shortened720({c.right, c.bottom})) ||
            (GetWindowLongW(game, GWL_STYLE) & WS_CAPTION) != WS_CAPTION || IsZoomed(game) || IsIconic(game))
            return Recovery::Skipped;
        POINT pos{desktop.left + (screen.cx - 1280) / 2, desktop.top + (screen.cy - 720) / 2};
        if (!alignClient(game,owner,pos,{1280,720})) return Recovery::Failed;
        int stable = 0;
        for (int i = 0; i < 32; ++i)
        {
            if (!ownsWindow(game, owner) || !GetClientRect(game, &c)) return Recovery::Failed;
            stable = c.right == 1280 && c.bottom == 720 ? stable+1 : 0;
            if (stable >= 4) return Recovery::Corrected;
            Sleep(25);
        }
        return Recovery::Failed;
    }

    static wstring monitorDevice(HWND hwnd)
    {
        HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
        MONITORINFOEXW mi{};
        mi.cbSize = sizeof(mi);
        if (GetMonitorInfoW(mon, &mi))
            return mi.szDevice;
        return {};
    }

    static bool findBestMode(const wstring &dev, int wantW, int wantH, int preferHz, DEVMODEW &outMode)
    {
        if (wantW <= 0 || wantH <= 0)
            return false;
        const wchar_t *d = dev.empty() ? nullptr : dev.c_str();
        DEVMODEW dm{};
        dm.dmSize = sizeof(dm);
        double wantAspect = double(wantW) / double(wantH);
        bool found = false;
        double bestScore = 1e18;

        for (DWORD i = 0; EnumDisplaySettingsW(d, i, &dm); ++i)
        {
            if (dm.dmBitsPerPel < 24 || dm.dmPelsWidth < DWORD(wantW) || dm.dmPelsHeight < DWORD(wantH))
                continue;
            double aspect = double(dm.dmPelsWidth) / double(dm.dmPelsHeight);
            double aspectDiff = abs(aspect - wantAspect);
            double areaDiff = double(dm.dmPelsWidth) * dm.dmPelsHeight - double(wantW) * wantH;
            double hzPenalty = (preferHz > 0 && int(dm.dmDisplayFrequency) == preferHz)
                                   ? 0.0
                                   : abs(int(dm.dmDisplayFrequency) - preferHz) * 5000.0;
            // Prioritize exact/minimal area >= game client, matching aspect ratio and refresh rate.
            double score = areaDiff + aspectDiff * 5e6 + hzPenalty;
            if (score < bestScore)
            {
                bestScore = score;
                outMode = dm;
                found = true;
            }
        }
        return found;
    }

    static bool betterCadence(const DEVMODEW &base, const DEVMODEW &candidate, int cap, int selectedHz)
    {
        const int hz = int(candidate.dmDisplayFrequency);
        return cap > 0 && base.dmDisplayFrequency % cap != 0 && hz >= 90 && hz % cap == 0 &&
               hz <= int(base.dmDisplayFrequency) && hz > selectedHz &&
               candidate.dmPelsWidth == base.dmPelsWidth && candidate.dmPelsHeight == base.dmPelsHeight &&
               candidate.dmBitsPerPel == base.dmBitsPerPel && !(candidate.dmDisplayFlags & DM_INTERLACED);
    }

    // Check an exact cadence at the same size and color depth before switching.
    static void matchCadence(const wchar_t *device, DEVMODEW &best, int cap)
    {
        if (cap <= 0 || best.dmDisplayFrequency % cap == 0) return;
        DEVMODEW candidate{}, pick{};
        candidate.dmSize = sizeof(candidate);
        for (DWORD i = 0; EnumDisplaySettingsW(device, i, &candidate); ++i)
            if (betterCadence(best, candidate, cap, int(pick.dmDisplayFrequency)))
                pick = candidate;
        if (!pick.dmDisplayFrequency) return;
        pick.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT | DM_BITSPERPEL | DM_DISPLAYFREQUENCY;
        if (ChangeDisplaySettingsExW(device, &pick, nullptr, CDS_TEST, nullptr) == DISP_CHANGE_SUCCESSFUL)
            best = pick;
    }

    bool enter(HWND game, int gameW, int gameH, int cap)
    {
        if (!restore())
            return false;
        deviceName = monitorDevice(game);
        const wchar_t *d = deviceName.empty() ? nullptr : deviceName.c_str();
        original = {};
        original.dmSize = sizeof(original);
        if (!EnumDisplaySettingsW(d, ENUM_CURRENT_SETTINGS, &original))
            return false;

        DEVMODEW best{};
        if (!findBestMode(deviceName, gameW, gameH, int(original.dmDisplayFrequency), best))
            return false;
        const auto normal = best;
        matchCadence(d, best, cap);
        if (best.dmPelsWidth == original.dmPelsWidth && best.dmPelsHeight == original.dmPelsHeight &&
            best.dmDisplayFrequency == original.dmDisplayFrequency)
        {
            // Already at optimal native mode; no switch required.
            targetW = int(best.dmPelsWidth);
            targetH = int(best.dmPelsHeight);
            targetHz = int(best.dmDisplayFrequency);
            return true;
        }
        best.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT | DM_DISPLAYFREQUENCY | DM_BITSPERPEL;
        if (ChangeDisplaySettingsExW(d, &best, nullptr, CDS_FULLSCREEN, nullptr) != DISP_CHANGE_SUCCESSFUL)
        {
            if (normal.dmDisplayFrequency == best.dmDisplayFrequency) return false;
            best = normal;
            best.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT | DM_BITSPERPEL | DM_DISPLAYFREQUENCY;
            if (ChangeDisplaySettingsExW(d, &best, nullptr, CDS_FULLSCREEN, nullptr) != DISP_CHANGE_SUCCESSFUL)
                return false;
        }
        active = true;
        targetW = int(best.dmPelsWidth);
        targetH = int(best.dmPelsHeight);
        targetHz = int(best.dmDisplayFrequency);
        return true;
    }

    bool restore()
    {
        if (!active)
            return true;
        const wchar_t *d = deviceName.empty() ? nullptr : deviceName.c_str();
        auto previous = original;
        previous.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT | DM_DISPLAYFREQUENCY | DM_BITSPERPEL;
        // A secure desktop prompt can temporarily prevent mode restoration.
        // Keep the original mode until a readback confirms it. Do not fall
        // back to the registry default, which can be a different mode.
        for (int attempt = 0; attempt < 5; ++attempt)
        {
            if (attempt) Sleep(150 * attempt);
            DEVMODEW current{};
            current.dmSize = sizeof(current);
            if (EnumDisplaySettingsW(d, ENUM_CURRENT_SETTINGS, &current))
            {
                if (current.dmPelsWidth == previous.dmPelsWidth && current.dmPelsHeight == previous.dmPelsHeight &&
                    current.dmDisplayFrequency == previous.dmDisplayFrequency && current.dmBitsPerPel == previous.dmBitsPerPel)
                {
                    active = false;
                    targetW = targetH = targetHz = 0;
                    return true;
                }
                // Never overwrite a different mode chosen outside Glide.
                if (current.dmPelsWidth != DWORD(targetW) || current.dmPelsHeight != DWORD(targetH) ||
                    current.dmDisplayFrequency != DWORD(targetHz))
                {
                    active = false;
                    return false;
                }
            }
            if (attempt < 4)
                ChangeDisplaySettingsExW(d, &previous, nullptr, 0, nullptr);
        }
        return false;
    }

    // WM_DISPLAYCHANGE can resize the game again after the driver has
    // returned. Wait for a stable client size, without blocking on its UI.
    static bool restoreWindow(HWND game, DWORD owner, RECT before, RECT client)
    {
        unsigned stable = 0;
        for (int step = 0; step < 24; ++step)
        {
            Sleep(60);
            DWORD pid = 0;
            RECT r{}, c{};
            if (!GetWindowThreadProcessId(game, &pid) || pid != owner)
                return true; // Game exited or the window handle was recycled.
            if (IsIconic(game) || IsZoomed(game) || !GetWindowRect(game, &r) || !GetClientRect(game, &c))
                return false;
            const int dx = client.right - c.right, dy = client.bottom - c.bottom;
            if (!dx && !dy && abs(r.left - before.left) <= 2 && abs(r.top - before.top) <= 2)
            {
                if (++stable >= 6 && step >= 11)
                    return true;
                continue;
            }
            stable = 0;
            if (step % 4 == 0)
                place(game, owner, {before.left, before.top}, {client.right, client.bottom});
        }
        return false;
    }

    ~DisplaySession() { restore(); }
};
