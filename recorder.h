#pragma once
struct Recorder
{
    winrt::handle process;
    void start(HWND owner, bool scaled)
    {
        if (process)
        {
            statusLine = L"Recording in progress.";
            return;
        }
        if (pathName.empty())
        {
            statusLine = L"Select the running game EXE first.";
            return;
        }
        auto game = fs::path(pathName).filename().wstring();
        if (!_wcsicmp(game.c_str(),L"Glide.exe"))
            return;
        auto script = home / L"Record.ps1";
        if (!fs::is_regular_file(script) || !fs::is_regular_file(home / L"PresentMon.exe"))
        {
            statusLine = L"Keep Record.ps1 and PresentMon.exe beside Glide.exe.";
            return;
        }
        wstring mode = !scaled                           ? L"check"
                       : scaleMode == ScaleMode::Windows ? L"windows"
                       : scaleMode == ScaleMode::Display ? L"display"
                                                         : L"after";
        wstring label = !scaled                             ? L"Control"
                        : scaleMode == ScaleMode::Eco       ? L"Eco"
                        : scaleMode == ScaleMode::FSR1      ? L"FSR1"
                        : scaleMode == ScaleMode::FastSharp ? L"FastSharp"
                        : scaleMode == ScaleMode::Flow      ? L"Flow"
                        : scaleMode == ScaleMode::Display   ? L"Display"
                                                            : L"Windows";
        auto prompt = wstring(L"Record ") + game +
                      L" for 45 seconds?\n\nAfter approving Intel PresentMon, return to gameplay within 18 seconds. " +
                      (scaled ? L"Press F8 once to start scaling." : L"Leave scaling off during this run.") +
                      L"\n\nA sound marks the start and end. Results stay in the local runs folder.";
        if (MessageBox(owner, prompt.c_str(), L"Local benchmark", MB_OKCANCEL | MB_ICONINFORMATION) != IDOK)
            return;
        wchar_t dir[MAX_PATH];
        GetSystemDirectory(dir, MAX_PATH);
        auto ps = fs::path(dir) / L"WindowsPowerShell" / L"v1.0" / L"powershell.exe";
        wstring args = L"\"" + ps.wstring() + L"\" -NoProfile -NonInteractive -File \"" + script.wstring() +
                       L"\" -Game \"" + game + L"\" -GamePath \"" + pathName + L"\" -ScalerPid " +
                       to_wstring(GetCurrentProcessId()) + L" -Run " + mode + L" -Mode " + label + L" -Seconds 45 -Delay 18";
        STARTUPINFO si{sizeof(si)};
        PROCESS_INFORMATION pi{};
        if (!CreateProcess(ps.c_str(), args.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, home.c_str(),
                           &si, &pi))
        {
            statusLine = L"Recorder unavailable. See the PowerShell steps in README.";
            return;
        }
        CloseHandle(pi.hThread);
        process.attach(pi.hProcess);
        statusLine = L"Recorder started. Return to the game.";
    }
    void poll()
    {
        if (!process || WaitForSingleObject(process.get(), 0) != WAIT_OBJECT_0)
            return;
        DWORD code = 1;
        GetExitCodeProcess(process.get(), &code);
        process.close();
        statusLine = code ? L"Capture failed. Check the game EXE, PowerShell policy and UAC."
                          : L"Capture saved. Open Results to view the report.";
    }
} recorder;
