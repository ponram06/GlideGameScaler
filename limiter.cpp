// Elevated RTSS SDK adapter. Never loads modules into another process.
// RTSS handles game compatibility and its own application detection rules.
#define NOMINMAX
#include <windows.h>
#include <shlobj.h>
#include <string>
#include <filesystem>
#include <memory>
#include "dynamic.h"

namespace fs = std::filesystem;
struct Profiles
{
    HMODULE lib{};
    void (*load)(LPCSTR){}, (*save)(LPCSTR){}, (*refresh)(){};
    BOOL (*get)(LPCSTR, LPBYTE, DWORD){}, (*set)(LPCSTR, LPBYTE, DWORD){};
    std::string app;
    DWORD original = 0, applied = 0;

    bool open(const fs::path &dir)
    {
        lib = LoadLibraryExW((dir / L"RTSSHooks64.dll").c_str(), nullptr,
                             LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!lib) return false;
        load = (decltype(load))GetProcAddress(lib, "LoadProfile");
        save = (decltype(save))GetProcAddress(lib, "SaveProfile");
        get = (decltype(get))GetProcAddress(lib, "GetProfileProperty");
        set = (decltype(set))GetProcAddress(lib, "SetProfileProperty");
        refresh = (decltype(refresh))GetProcAddress(lib, "UpdateProfiles");
        return load && save && set && get && refresh;
    }
    bool read(DWORD &value)
    {
        if (app.empty()) return false;
        load(app.c_str());
        return get("FramerateLimit", (LPBYTE)&value, sizeof(value)) != FALSE;
    }
    bool write(DWORD value)
    {
        if (app.empty() || !set("FramerateLimit", (LPBYTE)&value, sizeof(value))) return false;
        save(app.c_str());
        refresh();
        load(""); // Discard cached values before checking the saved profile.
        DWORD result{};
        return read(result) && result == value;
    }
    bool change(DWORD value)
    {
        DWORD current{};
        if (!read(current)) return false;
        if (!applied) original = current;
        else if (current != applied) return false; // user changed their limit
        if (original && original < value) return false;
        applied = value;
        return write(value);
    }
    bool restore()
    {
        DWORD current{};
        if (applied && (!read(current) || (current == applied && !write(original)))) return false;
        app.clear();
        applied = original = 0;
        return true;
    }
    ~Profiles() { restore(); if (lib) FreeLibrary(lib); }
};

static std::string foregroundName(DWORD pid)
{
    DWORD front{};
    GetWindowThreadProcessId(GetForegroundWindow(), &front);
    if (!pid || pid != front) return {};
    HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!proc) return {};
    wchar_t buf[32768];
    DWORD size = 32768;
    bool ok = QueryFullProcessImageNameW(proc, 0, buf, &size) != FALSE;
    CloseHandle(proc);
    if (!ok) return {};
    auto file = fs::path(buf).filename().wstring();
    if (file.size() < 5 || file.size() > 200 || _wcsicmp(file.c_str()+file.size()-4, L".exe") ||
        file.front() == L'.' || file.front() == L' ' || file.find(L"..") != file.npos)
        return {};
    for (auto c : file)
        if (!(c < 128 && (iswalnum(c) || wcschr(L" ._()-+",c)))) return {};
    std::string name;
    for(auto c:file) name.push_back(char(c));
    return name;
}

static bool serverReady()
{
    HANDLE map = OpenFileMappingW(FILE_MAP_READ, FALSE, L"RTSSSharedMemoryV2");
    if (!map) return false;
    CloseHandle(map);
    return true;
}

int wmain(int argc, wchar_t **argv)
{
    if (argc != 2) return 2;
    DWORD owner = wcstoul(argv[1], nullptr, 10);
    HANDLE glide = OpenProcess(SYNCHRONIZE, FALSE, owner);
    auto mapping = OpenFileMappingW(FILE_MAP_WRITE, FALSE, LimitState::name(owner).c_str());
    if (!glide || !mapping) return 3;
    auto state = static_cast<LimitState*>(MapViewOfFile(mapping, FILE_MAP_WRITE, 0,0,sizeof(LimitState)));
    if (!state) return 4;
    if (InterlockedCompareExchange(&state->ready, -1, 0) != 0) return 10;
    struct Reset { LimitState *p; ~Reset(){p->ready=0;} } reset{state};
    PWSTR programs{};
    if (FAILED(SHGetKnownFolderPath(FOLDERID_ProgramFilesX86,0,nullptr,&programs))) return 5;
    auto dir = fs::path(programs) / L"RivaTuner Statistics Server";
    CoTaskMemFree(programs);
    Profiles profile;
    if (!profile.open(dir)) return 6;
    if (!serverReady())
    {
        STARTUPINFOW si{sizeof(si)};
        si.dwFlags = STARTF_USESHOWWINDOW;
        si.wShowWindow = SW_HIDE;
        PROCESS_INFORMATION pi{};
        if (!CreateProcessW((dir/L"RTSS.exe").c_str(),nullptr,nullptr,nullptr,FALSE,0,nullptr,dir.c_str(),&si,&pi))
            return 7;
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        for (int i=0;i<100 && !serverReady();++i) Sleep(100);
        if (!serverReady()) return 8;
    }
    DWORD active = 0, refused = 0;
    state->ready = 1;
    while (WaitForSingleObject(glide,150) == WAIT_TIMEOUT)
    {
        state->heartbeat = LONG(GetTickCount());
        DWORD pid = state->pid, cap = state->target, front{};
        GetWindowThreadProcessId(GetForegroundWindow(), &front);
        if (pid != front || (cap != 30 && cap != 35)) pid = 0;
        if (active && active != pid)
        {
            if (!profile.restore()) { state->error = 2; continue; }
            active = 0;
            state->applied = 0;
        }
        if (!pid) { refused = 0; continue; }
        if (pid == refused || (active == pid && profile.applied == cap)) continue;
        if (!active)
        {
            profile.app = foregroundName(pid);
            if (profile.app.empty()) {state->error = 3; continue;}
            active = pid;
        }
        if (!profile.change(cap))
        {
            state->error = 1;
            refused = pid;
            if (profile.restore()) { active = 0; state->applied = 0; }
            continue;
        }
        state->error = 0;
        state->applied = LONG(cap);
    }
    state->ready = -1;
    for (int i=0;i<4 && !profile.restore();++i) Sleep(200);
    return profile.applied ? 9 : 0;
}
