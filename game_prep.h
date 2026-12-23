#pragma once
#include <psapi.h>

// Interactive only. F8, Auto-Watch and the telemetry thread never send
// window messages to background apps or try to evict their working sets.
namespace prep
{
struct Window
{
    HWND handle{};
    DWORD pid{};
};
struct App
{
    wstring path, name;
    vector<Window> windows;
    unsigned measured = 0;
    unsigned long long resident = 0;
};

inline const wchar_t *label(const wchar_t *exe)
{
    if (!_wcsicmp(exe, L"chrome.exe")) return L"Google Chrome";
    if (!_wcsicmp(exe, L"Spotify.exe")) return L"Spotify";
    return nullptr;
}

inline bool mainWindow(HWND hwnd, DWORD pid)
{
    DWORD owner{};
    return GetWindowThreadProcessId(hwnd,&owner) && pid == owner && IsWindowVisible(hwnd) &&
           !GetWindow(hwnd,GW_OWNER) && !(GetWindowLongPtrW(hwnd,GWL_EXSTYLE) & WS_EX_TOOLWINDOW) &&
           GetWindowTextLengthW(hwnd) > 0;
}

inline wstring imagePath(HANDLE process)
{
    wchar_t file[32768];
    DWORD size = DWORD(std::size(file));
    if (process && QueryFullProcessImageNameW(process,0,file,&size)) return wstring(file,size);
    return {};
}

inline vector<App> inventory(const wstring &game)
{
    vector<Window> visible;
    EnumWindows([](HWND h, LPARAM data) -> BOOL {
        DWORD pid{};
        GetWindowThreadProcessId(h,&pid);
        if (pid && pid != GetCurrentProcessId() && mainWindow(h,pid))
        {
            try { reinterpret_cast<vector<Window> *>(data)->push_back({h,pid}); }
            catch (...) { return FALSE; }
        }
        return TRUE;
    },reinterpret_cast<LPARAM>(&visible));
    vector<App> apps;
    winrt::file_handle snapshot{CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS,0)};
    PROCESSENTRY32W e{sizeof(e)};
    DWORD session{};
    if (!snapshot || !ProcessIdToSessionId(GetCurrentProcessId(),&session) ||
        !Process32FirstW(snapshot.get(),&e)) return {};
    do
    {
        const auto name = label(e.szExeFile);
        DWORD sid{};
        if (!name || !ProcessIdToSessionId(e.th32ProcessID,&sid) || sid != session) continue;
        winrt::handle proc{OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION,FALSE,e.th32ProcessID)};
        auto path = imagePath(proc.get());
        if (path.empty() || !_wcsicmp(path.c_str(),game.c_str()) ||
            _wcsicmp(fs::path(path).filename().c_str(),e.szExeFile)) continue;
        auto match = find_if(apps.begin(),apps.end(),[&](const auto &a){
            return !_wcsicmp(path.c_str(),a.path.c_str());
        });
        App &a = match == apps.end() ? apps.emplace_back(App{path,name}) : *match;
        for (auto w : visible) if (w.pid == e.th32ProcessID) a.windows.push_back(w);
        PROCESS_MEMORY_COUNTERS_EX2 mem{sizeof(mem)};
        if (K32GetProcessMemoryInfo(proc.get(),reinterpret_cast<PROCESS_MEMORY_COUNTERS *>(&mem),sizeof(mem)))
        {
            ++a.measured;
            a.resident += mem.PrivateWorkingSetSize;
        }
    } while (Process32NextW(snapshot.get(),&e));
    erase_if(apps, [](const auto &a){ return a.windows.empty(); });
    sort(apps.begin(),apps.end(),[](const auto &a,const auto &b){ return a.resident > b.resident; });
    return apps;
}

inline wstring review(HWND panel, const wstring &game)
{
    auto apps = inventory(game);
    if (apps.empty()) return L"No Chrome or Spotify windows to review.";
    HMENU m = CreatePopupMenu();
    if (!m) return L"Cannot open memory review.";
    MEMORYSTATUSEX ms{sizeof(ms)};
    if (GlobalMemoryStatusEx(&ms))
        AppendMenuW(m,MF_STRING|MF_GRAYED,0,(to_wstring(ms.ullAvailPhys>>20)+L" MiB available").c_str());
    AppendMenuW(m,MF_SEPARATOR,0,nullptr);
    for (size_t i=0; i<apps.size(); ++i)
    {
        const auto &a = apps[i];
        auto title = a.name + L"   /   " + to_wstring(a.windows.size()) + L" window(s)";
        if (a.measured && a.resident) title += L"   /   " + to_wstring(a.resident>>20) + L" MiB private RAM";
        AppendMenuW(m,MF_STRING,i+1,title.c_str());
    }
    POINT at{32,90};
    ClientToScreen(panel,&at);
    const unsigned pick = TrackPopupMenu(m,TPM_RETURNCMD,at.x,at.y,0,panel,nullptr);
    DestroyMenu(m);
    if (!pick || pick > apps.size()) return L"Background apps unchanged.";
    const auto &app = apps[pick-1];
    auto msg = L"Request a normal close for " + to_wstring(app.windows.size()) +
               L" window(s) of " + app.name + L"?\n\n" + app.path +
               L"\n\nSave any work first. Playback or downloads may stop. The app may stay in the tray. "
               L"Glide never forces a process to exit.";
    if (MessageBoxW(panel,msg.c_str(),L"Review background apps",
                    MB_YESNO|MB_ICONWARNING|MB_DEFBUTTON2) != IDYES)
        return L"Background apps unchanged.";
    unsigned sent = 0;
    for (auto w : app.windows)
    {
        winrt::handle proc{OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION|SYNCHRONIZE,FALSE,w.pid)};
        if (!proc || _wcsicmp(imagePath(proc.get()).c_str(),app.path.c_str()) ||
            !mainWindow(w.handle,w.pid) || WaitForSingleObject(proc.get(),0) != WAIT_TIMEOUT) continue;
        sent += !!PostMessageW(w.handle,WM_CLOSE,0,0);
    }
    return sent ? L"Close requested. Check for save prompts and remaining windows."
                : L"No close request sent. The selected windows changed or are unavailable.";
}
}
