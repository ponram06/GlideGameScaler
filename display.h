#pragma once

// Zero-overhead native display mode matching and guaranteed restoration.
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

    bool enter(HWND game, int gameW, int gameH)
    {
        restore();
        deviceName = monitorDevice(game);
        const wchar_t *d = deviceName.empty() ? nullptr : deviceName.c_str();
        original = {};
        original.dmSize = sizeof(original);
        if (!EnumDisplaySettingsW(d, ENUM_CURRENT_SETTINGS, &original))
            return false;

        DEVMODEW best{};
        if (!findBestMode(deviceName, gameW, gameH, int(original.dmDisplayFrequency), best))
            return false;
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
            return false;
        active = true;
        targetW = int(best.dmPelsWidth);
        targetH = int(best.dmPelsHeight);
        targetHz = int(best.dmDisplayFrequency);
        return true;
    }

    void restore()
    {
        if (!active)
            return;
        const wchar_t *d = deviceName.empty() ? nullptr : deviceName.c_str();
        ChangeDisplaySettingsExW(d, nullptr, nullptr, 0, nullptr);
        active = false;
        targetW = targetH = targetHz = 0;
    }

    ~DisplaySession() { restore(); }
};
