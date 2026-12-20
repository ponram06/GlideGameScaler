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

// A Glide target alone is not a game limiter.
inline int syncedFrameLimit(const std::filesystem::path &exe)
{
    auto name = exe.filename().wstring();
    if (_wcsicmp(name.c_str(), L"u4.exe") && _wcsicmp(name.c_str(), L"u4-l.exe")) return 0;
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
    bool active = false;
    wstring deviceName;
    DEVMODEW original{};
    int targetW = 0, targetH = 0, targetHz = 0;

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
        if (ChangeDisplaySettingsExW(d, &previous, nullptr, 0, nullptr) != DISP_CHANGE_SUCCESSFUL &&
            ChangeDisplaySettingsExW(d, nullptr, nullptr, 0, nullptr) != DISP_CHANGE_SUCCESSFUL)
            return false;
        active = false;
        targetW = targetH = targetHz = 0;
        DEVMODEW current{};
        current.dmSize = sizeof(current);
        return EnumDisplaySettingsW(d, ENUM_CURRENT_SETTINGS, &current) &&
               current.dmPelsWidth == previous.dmPelsWidth && current.dmPelsHeight == previous.dmPelsHeight &&
               current.dmDisplayFrequency == previous.dmDisplayFrequency;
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
            if (!dx && !dy && r.left == before.left && r.top == before.top)
            {
                if (++stable >= 6)
                    return true;
                continue;
            }
            stable = 0;
            if (step % 4 == 0)
                SetWindowPos(game, nullptr, before.left, before.top, r.right - r.left + dx, r.bottom - r.top + dy,
                             SWP_NOZORDER | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
        }
        return false;
    }

    ~DisplaySession() { restore(); }
};
