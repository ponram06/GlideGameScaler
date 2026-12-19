#pragma once
#include "policy.h"

inline const wchar_t *modeName(int id)
{
    static constexpr const wchar_t *names[] = {L"FSR", L"Fast Sharp", L"Flow", L"Display", L"Windows", L"Eco"};
    return id >= 0 && id < 6 ? names[id] : L"Unknown";
}

inline fs::path modelFile(const fs::path &folder, const wstring &game)
{
    return folder / (L"learn-" + game + L".ini");
}

struct Training
{
    struct Row
    {
        unsigned second;
        double rate;
        int load, free, reads, battery, mode;
    };
    array<Row, 180> rows{};
    unsigned written = 0;
    mutex gate;
    bool enabled = false, closed = false, valid = true, counterReady = false, exhausted = false;
    int base = 0, selected = 0, target = 30, power = -1, policy = 0;
    fs::path file;
    wstring context;
    tune::Bandit bandit;
    tune::Counter counter;
    tune::Score score;
    tune::Pressure pressure;
    atomic<bool> light{};
    atomic<int> rateTenths{-1};
    unsigned invalid = 0;
    ULONGLONG started = 0;
    LUID luid{};
    UINT sourceId = 0;
    wstring summary;

    static int powerNow()
    {
        SYSTEM_POWER_STATUS p{};
        return GetSystemPowerStatus(&p) && p.ACLineStatus <= 1 ? 1 - p.ACLineStatus : -1;
    }

    // Open the display adapter only to identify the correct VidPn source.
    // The application never opens a device context inside the game.
    bool identify(HWND game)
    {
        D3DKMT_OPENADAPTERFROMGDIDISPLAYNAME a{};
        auto name = DisplaySession::monitorDevice(game);
        if (name.empty() || name.size() >= std::size(a.DeviceName))
            return false;
        wcscpy_s(a.DeviceName, name.c_str());
        if (D3DKMTOpenAdapterFromGdiDisplayName(&a) != 0)
            return false;
        luid = a.AdapterLuid;
        sourceId = a.VidPnSourceId;
        D3DKMT_CLOSEADAPTER close{a.hAdapter};
        D3DKMTCloseAdapter(&close);
        return true;
    }

    bool query(HANDLE proc, ULONG &value) const
    {
        D3DKMT_QUERYSTATISTICS s{};
        s.AdapterLuid = luid;
        s.Type = D3DKMT_QUERYSTATISTICS_PROCESS_VIDPNSOURCE;
        s.hProcess = proc;
        s.QueryProcessVidPnSource.VidPnSourceId = sourceId;
        if (!proc || D3DKMTQueryStatistics(&s) != 0)
            return false;
        value = s.QueryResult.ProcessVidPnSourceInformation.Frame;
        return true;
    }

    void load()
    {
        for (int i = 0; i < 6; ++i)
        {
            wchar_t buf[64]{};
            GetPrivateProfileStringW(context.c_str(), modeName(i), L"", buf, 64, file.c_str());
            int n, points, blocked;
            if (swscanf_s(buf, L"%d,%d,%d", &n, &points, &blocked) == 3 && n >= 0 && n <= 10000 &&
                points >= 0 && points <= 10000 && (blocked == 0 || blocked == 1))
                bandit.modes[i] = {n, points / 10000., blocked == 1};
        }
    }

    bool saveArm()
    {
        const auto &arm = bandit.modes[selected];
        wstring data = to_wstring(arm.runs) + L"," + to_wstring(lround(arm.mean * 10000)) +
                       (arm.blocked ? L",1" : L",0");
        return WritePrivateProfileStringW(context.c_str(), modeName(selected), data.c_str(), file.c_str()) != FALSE;
    }

    ScaleMode start(HWND game, HANDLE proc, const fs::path &path, int setting, ScaleMode chosen, int fps,
                    bool resizing, bool guard)
    {
        policy = setting;
        file = path;
        base = selected = int(chosen);
        target = fps;
        started = GetTickCount64();
        power = powerNow();
        ULONG unused = 0;
        counterReady = identify(game) && query(proc, unused);
        RECT r{};
        if (!counterReady || !GetClientRect(game, &r) || r.right <= 0 || r.bottom <= 0)
            return chosen;
        // Keep desktop size, power state and source dimensions out of other game contexts.
        uint64_t hash = 14695981039346656037ull;
        for (auto c : gpuName)
            hash = (hash ^ c) * 1099511628211ull;
        DEVMODEW display{};
        display.dmSize = sizeof(display);
        EnumDisplaySettingsW(DisplaySession::monitorDevice(game).c_str(), ENUM_CURRENT_SETTINGS, &display);
        context = L"v1-" + to_wstring(hash) + L"-" + to_wstring(power) + L"-" + to_wstring(fps) + L"-" +
                  to_wstring(r.right) + L"x" + to_wstring(r.bottom) + L"-" + to_wstring(display.dmPelsWidth) +
                  L"x" + to_wstring(display.dmPelsHeight) + L"@" + to_wstring(display.dmDisplayFrequency) +
                  (resizing ? L"-resize" : L"-fixed") + (guard ? L"-guard" : L"");
        enabled = setting && !path.empty();
        if (enabled)
        {
            load();
            if (setting == 2)
                selected = bandit.choose(base, true);
            if (selected < 0)
            {
                exhausted = true;
                enabled = false;
                selected = base;
                summary = L"No Auto choices left. Open Advanced → Learning to reset or switch to Observe.";
            }
        }
        return ScaleMode(selected);
    }

    void poll(HANDLE proc, int load, int free, int reads, int battery, bool handoff)
    {
        if (!counterReady)
            return;
        lock_guard<mutex> lock(gate);
        if (closed)
            return;
        const auto now = GetTickCount64();
        if (battery != power)
            valid = false;
        ULONG value = 0;
        if (!query(proc, value))
        {
            ++invalid;
            counter = {};
            light = false;
            rateTenths = -1;
            return;
        }
        double rate = counter.read(now, value);
        if (now - started < 4000)
            return;
        if (rate < 0)
            ++invalid;
        rateTenths = rate < 0 ? -1 : int(lround(rate * 10));
        rows[written++ % rows.size()] = {unsigned((now - started) / 1000), rate, load, free, reads, battery,
                                         handoff ? int(ScaleMode::Windows) : selected};
        score.add(rate, target);
        if (enabled)
            light = pressure.update(rate, target, load, free);
    }

    void finish(bool good, bool handoff, const fs::path &folder) noexcept
    {
        try
        {
            lock_guard<mutex> lock(gate);
            closed = true;
            if (!counterReady || folder.empty())
                return;
            bool usable = good && valid && !handoff && score.usable() && invalid <= score.count / 5;
            if (enabled && usable)
            {
                bandit.modes[selected].observe(score.reward());
                int best = bandit.choose(base, false);
                if (saveArm())
                {
                    summary = wstring(modeName(selected)) + L"  /  " +
                              to_wstring(lround(score.total / score.count)) + L" process frames/s  •  " +
                              to_wstring(score.dips) + L" rate dips  •  " +
                              (best < 0 || !bandit.modes[best].runs ? wstring(L"Learning") :
                               L"Best so far: " + wstring(modeName(best)));
                    if (policy == 2)
                    {
                        int next = bandit.choose(base, true);
                        if (next >= 0)
                            summary += L"  •  Next: " + wstring(modeName(next));
                    }
                }
                else
                    summary = L"Could not save local learning data.";
            }
            else if (enabled && (!good || handoff) && policy == 2)
            {
                bandit.modes[selected].blocked = true;
                saveArm();
            }
            else if (enabled && !usable && !handoff)
                summary = !valid ? L"Power source changed. Run excluded from learning."
                                 : L"No score yet. Learning needs 20 valid samples after warmup.";
            const auto tmp = folder / L"last-rates.tmp";
            ofstream log(tmp, ios::trunc);
            log << "Second,ProcessFramesPerSecond,Gpu3DPercent,AvailableMiB,GameReadMiBps,OnBattery,ModeId\n"
                << fixed << setprecision(2);
            for (unsigned i = written > rows.size() ? written - unsigned(rows.size()) : 0; i < written; ++i)
            {
                auto &s = rows[i % rows.size()];
                log << s.second << ',';
                if (s.rate >= 0)
                    log << s.rate;
                log << ',' << s.load << ',' << s.free << ',' << s.reads << ',' << s.battery << ',' << s.mode << '\n';
            }
            log.close();
            if (log)
                MoveFileExW(tmp.c_str(), (folder / L"last-rates.csv").c_str(), MOVEFILE_REPLACE_EXISTING);
        }
        catch (...) {} // Optional diagnostics must never prevent restoration.
    }
};
