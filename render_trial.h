#pragma once

// Narrow opt-in adapter for the observed SDR Uncharted 4 configuration.
// No configuration writes from F8, monitoring, or a normal launch.
namespace renderTrial
{
inline long long freeMiB(const fs::path &dir)
{
    ULARGE_INTEGER free{};
    return GetDiskFreeSpaceExW(dir.c_str(), &free, nullptr, nullptr) ?
           static_cast<long long>(free.QuadPart >> 20) : -1;
}
inline fs::path cacheFolder(const fs::path &root, const fs::path &exe)
{
    return root / L"Naughty Dog" / (isLostLegacy(exe) ? L"TheLostLegacy" : L"Uncharted4") / L"psolibs";
}
inline long long defaultCacheFreeMiB(const fs::path &exe)
{
    PWSTR data = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_ProgramData, KF_FLAG_DONT_VERIFY, nullptr, &data)))
        return -1;
    fs::path folder(data);
    CoTaskMemFree(data);
    return freeMiB(cacheFolder(folder, exe));
}
inline bool supported(const fs::path &exe)
{
    return !_wcsicmp(exe.filename().c_str(), L"u4.exe");
}
inline fs::path settings(const fs::path &exe)
{
    return exe.parent_path() / L"Uncharted4_data" / L"screeninfo.cfg";
}
inline fs::path backup(const fs::path &file)
{
    return file.wstring() + L".glide-trial80";
}
inline string read(const fs::path &file)
{
    DWORD flags = GetFileAttributesW(file.c_str());
    if (flags == INVALID_FILE_ATTRIBUTES || (flags & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)))
        return {};
    ifstream in(file, ios::binary | ios::ate);
    auto n = in.tellg();
    if (n <= 0 || n > 65536) return {};
    string data(size_t(n), '\0');
    if (!in.seekg(0).read(data.data(), data.size()) || in.peek() != EOF) return {};
    for (unsigned char c : data)
        if (!c || c > 127) return {};
    return data;
}

// Match whole unique lines. Preserve every other byte, including line endings.
inline size_t field(const string &text, const string &key, const string &expected)
{
    size_t found = string::npos;
    for (size_t pos = 0; pos < text.size();)
    {
        auto end = text.find('\n', pos);
        auto line = string_view(text).substr(pos, end - pos);
        if (line.ends_with('\r')) line.remove_suffix(1);
        if (line.starts_with(key))
        {
            if (found != string::npos || line.substr(key.size()) != expected) return string::npos;
            found = pos + key.size();
        }
        if (end == string::npos) break;
        pos = end + 1;
    }
    return found;
}
inline int percent(const string &text)
{
    for (auto key : {"FSR2=", "DLSS=", "HDRRendering="})
        if (field(text, key, "0") == string::npos) return 0;
    for (int value : {80, 70})
    {
        const string menu = value == 80 ? "4.000000" : "3.000000";
        if (field(text, "RenderScaleMenuValue=", menu) != string::npos &&
            field(text, "RenderScaleUserValue=", menu) != string::npos &&
            field(text, "PostResizeResolutionScalar=", value == 80 ? "0.800000" : "0.700000") != string::npos)
            return value;
    }
    return 0;
}
inline bool known720Window(const string &current, const string &previous)
{
    const auto windowed = [](const string &s) {
        return field(s, "DisplayMode=", "0") != string::npos &&
               field(s, "AspectRatioMode=", "2") != string::npos;
    };
    const auto standard = [](const string &s) {
        return field(s, "ResolutionWidth=", "1280") != string::npos &&
               field(s, "ResolutionHeight=", "720") != string::npos;
    };
    if (!windowed(current)) return false;
    if (standard(current)) return true;
    // Both campaigns can save the shortened client after a monitor switch.
    // Restrict recovery to observed shapes with a known 720p backup.
    if (!windowed(previous) || !standard(previous)) return false;
    if (field(current, "ResolutionWidth=", "1280") != string::npos)
        return field(current, "ResolutionHeight=", "636") != string::npos ||
               field(current, "ResolutionHeight=", "695") != string::npos;
    return field(current, "ResolutionWidth=", "1920") != string::npos &&
           field(current, "ResolutionHeight=", "1171") != string::npos;
}
inline string convert(string text, bool restoring)
{
    if (percent(text) != (restoring ? 70 : 80)) return {};
    for (auto key : {"RenderScaleMenuValue=", "RenderScaleUserValue="})
        text[field(text, key, restoring ? "3.000000" : "4.000000")] = restoring ? '4' : '3';
    text[field(text, "PostResizeResolutionScalar=", restoring ? "0.700000" : "0.800000") + 2] =
        restoring ? '8' : '7';
    return text;
}
inline bool exchangeScale(const fs::path &file, bool restore)
{
    auto original = read(file);
    auto edited = convert(original, restore);
    auto saved = backup(file);
    if (edited.empty() || (restore && percent(read(saved)) != 80)) return false;
    auto tmp = file.wstring() + L".tmp-" + to_wstring(GetCurrentProcessId());
    winrt::file_handle out{CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr)};
    if (!out) return false;
    DWORD wrote{};
    bool ok = WriteFile(out.get(), edited.data(), DWORD(edited.size()), &wrote, nullptr) &&
              wrote == edited.size() && FlushFileBuffers(out.get());
    out.close();
    bool copied = false;
    if (ok && !restore) ok = copied = !!CopyFileW(file.c_str(), saved.c_str(), TRUE);
    if (!ok || read(file) != original || !ReplaceFileW(file.c_str(), tmp.c_str(), nullptr, 0, nullptr, nullptr))
    {
        DeleteFileW(tmp.c_str());
        if (copied && read(file) == original) DeleteFileW(saved.c_str());
        return false;
    }
    if (restore) DeleteFileW(saved.c_str());
    return true;
}

inline bool gameRunning()
{
    winrt::file_handle snapshot{CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0)};
    PROCESSENTRY32W e{sizeof(e)};
    if (!snapshot || !Process32FirstW(snapshot.get(), &e)) return true;
    do
    {
        for (auto name : {L"u4.exe", L"u4-l.exe", L"tll.exe", L"tll-l.exe"})
            if (!_wcsicmp(name, e.szExeFile)) return true;
    } while (Process32NextW(snapshot.get(), &e));
    return GetLastError() != ERROR_NO_MORE_FILES;
}

// A separate waiting process can restore the setting even if Glide exits.
// No polling, capture, game hooks, elevation or active work during play.
inline int run(const fs::path &exe)
{
    auto warn = [](const wchar_t *message) {
        MessageBoxW(nullptr, message, L"Glide | Uncharted render test", MB_OK | MB_ICONWARNING);
        return 1;
    };
    winrt::handle lock{CreateMutexW(nullptr, FALSE, L"Local\\GlideUnchartedScaleTrial")};
    if (!lock || GetLastError() == ERROR_ALREADY_EXISTS)
        return warn(L"A render test is already running.");
    if (!exe.is_absolute() || !supported(exe) || gameRunning())
        return warn(L"Close Uncharted before starting or restoring a render test.");
    auto file = settings(exe);
    if (GetFileAttributesW(backup(file).c_str()) != INVALID_FILE_ATTRIBUTES)
    {
        if (!exchangeScale(file, true))
            return warn(L"Settings changed. Check screeninfo.cfg and its .glide-trial80 backup before retrying.");
        MessageBoxW(nullptr, L"Previous test restored to 80%. Launch normally to play.", L"Glide", MB_OK);
        return 0;
    }
    if (MessageBoxW(nullptr, L"Try 70% render scale for this launch? Fine details may look softer. "
                    L"Glide restores 80% when Uncharted exits. Press F8 in the game as usual.",
                    L"Glide | Uncharted render test", MB_OKCANCEL | MB_ICONINFORMATION) != IDOK) return 0;
    if (gameRunning() || !exchangeScale(file, false))
        return warn(L"Test requires the recognized 80% SDR settings with FSR 2 and DLSS off. Check file access.");
    STARTUPINFOW si{sizeof(si)};
    PROCESS_INFORMATION pi{};
    auto cmd = L"\"" + exe.wstring() + L"\"";
    bool started = CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr,
                                  exe.parent_path().c_str(), &si, &pi) != FALSE;
    if (started)
    {
        CloseHandle(pi.hThread);
        WaitForSingleObject(pi.hProcess, INFINITE);
        CloseHandle(pi.hProcess);
    }
    if (gameRunning() || !exchangeScale(file, true))
        return warn(L"Could not restore automatically. Close the game and Shift-click Launch game to retry. "
                    L"Your original settings are in screeninfo.cfg.glide-trial80.");
    return started ? 0 : warn(L"Launch failed. Restored the original render scale.");
}
}
