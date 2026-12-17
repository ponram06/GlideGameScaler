# GlideGameScaler
Native Windows game window upscaling, experimental frame blending and PresentMon benchmarks.

Glide runs locally on Windows 11 x64. The game must render fewer pixels to free up GPU time. Capture and presentation consume some of that time. No FPS gain is guaranteed.

## Play

1. Open bin/Glide.exe as a normal user. Drop a game EXE or folder on the panel, use the picker or launch through your normal launcher. A quoted path also works on the command line. Folder lookup lists up to 100 executables within five subdirectories. Choose only a trusted game executable.
2. Choose windowed SDR at a smaller resolution. Try 1280 × 800 on a 1920 × 1200 panel or 1280 × 720 for a 16:9 game. Start with resizing off.
3. Focus the actual game and press **F8**. Repeat to stop. Alt + Tab also stops scaling. If F8 conflicts with a game control or laptop function key, select the running game EXE, click **Start scaling**, then switch back to that game within 30 seconds. Only the selected executable can trigger this button. The F8 shortcut works on the active game independently of the launcher selection.
4. Prefer a controller or relative mouse input. Windows passes mouse hits through the layered output to the underlying window. Absolute pointer coordinates are not remapped. Stop scaling to use menus. If firing feels delayed, compare in the original window with scaling off.

Recent remembers ten game paths in %LOCALAPPDATA%/GlideGameScaler/profiles.ini. Selecting a game loads its saved mode and resizing choice. The foreground hotkey uses the current panel settings. Clear recent list removes the saved paths. A launch always requires an explicit click.

For Uncharted 4, start at 1280 × 720 with a 16:9 aspect ratio. A 70% render scale gives 896 × 504. For sharper detail, try 80% or 90% and compare frame times. If your character walks slowly while rolls feel normal, check the Slow Walk key in the game controls. Older builds used a shortcut containing Ctrl.

## Which mode to use

| Mode | Behavior |
| --- | --- |
| Windows | Default for integrated graphics. Windows Desktop Window Manager enlarges the live client area. Glide does not copy each frame or run a shader. If the image goes black, press F8 to stop and try Direct3D. |
| Direct3D | Windows Graphics Capture and bilinear scaling. Glide waits for one display queue slot, skips stale frames and presents with sync interval zero. |
| Detail | Direct3D plus a mild, limited sharpening filter. It cannot recover details that the game did not render. |
| Frame blend | Experimental color interpolation. Leave off for low latency or high GPU load. |

All modes preserve the aspect ratio. Compatible windowed D3D11 and D3D12 games can work independently of their renderer. Exclusive fullscreen, protected content, HDR, games that suspend when covered, multi-GPU configurations and anti-cheat policies can prevent correct operation. Follow the game's rules.

**Auto resize** targets resizable, unmaximized windows. The initial budget is 1280 × 800 on adapters with less than 1 GiB dedicated memory, otherwise 1600 × 1000. This heuristic can misclassify adapters. Sustained high 3D use triggers a 10% reduction. Sustained low use with short capture intervals can recover size. Changes are at least eight seconds apart with a 960 × 540 floor. The game may ignore requests or keep an independent render scale. Resizing can hitch. Glide tries to restore the original rectangle on a normal stop.

Windows mode fits the window only once at startup. The three Direct3D modes can adapt while active.

**Frame blend** mixes consecutive captured colors, favoring the older pixel on large differences. It can cause ghosting and uneven cadence. It waits roughly half a capture interval before the current image. At 20 FPS that can cost about 25 ms plus capture and display queues. It skips blends when 3D use reaches 82%, counters are missing or capture timing is unstable. Source stutter can remain.

## Benchmark

With the running game's EXE selected, click **Test game only** or **Test scaling**. The app uses the included PowerShell scripts. Approve Intel PresentMon, return to gameplay within 18 seconds and play for 45 seconds. Only press F8 for the scaling test. Open **Results** for a local report. Windows mode has no independent Glide swap chain, so its displayed FPS stays blank. Mode names describe the requested test. Confirm the scaler stayed active yourself.

### Command line

Open PowerShell in this directory. Load a repeatable checkpoint and allow shader compilation to finish. Use the actual game process name. Run the following commands separately.

~~~powershell
.\bin\Record.ps1 -Run before -Game u4.exe
.\bin\Record.ps1 -Run after -Game u4.exe
.\bin\Record.ps1 -Run windows -Game u4.exe
~~~

Only the Intel PresentMon recorder requests administrator rights for ETW. Approve its prompt or use an existing administrator PowerShell. Return to the game immediately. The delay is 12 seconds and the capture is 60 seconds. For the second run set the lower resolution and press F8 after returning to gameplay, within the delay. Repeat the same path and camera movement. Keep other settings and background load comparable. Repeat both runs to assess variability. For an extra control try the game's own upscaler alone.

Files stay under bin/runs. Each run includes raw PresentMon data, available GPU samples and a summary for the most active swap chain per executable. Blank means unavailable. PresentFPS uses mean present interval as a proxy for game throughput with built-in generation off. DisplayFPS uses positive display durations. Compare the baseline game row with the scaled Glide row. Check timestamps for gaps, menus or partial runs. Never add the two rows. Mean and p99 intervals are milliseconds. System3DPercent averages the busiest 3D engine across processes. ClickEstMs is a software estimate for eligible baseline mouse clicks. External measurement is needed to establish actual input-to-panel delay through the overlay.

ProcessInputEstimateMs averages valid MsAllInputToPhotonLatency samples for that process only. With a scaler, game input events and the final displayed image belong to different processes. Do not interpret either row as final input latency. MeanGpuBusyMs describes GPU work per frame for that swap chain. Check SpanSeconds before comparing rates, especially if scaling stopped early.

For a control run use **-Run check** with the same settings and scaling off. Compare DisplayP99Ms on the visible output. Higher values indicate longer gaps among the slowest frames. When Glide covers the game, the source application's display metrics only describe its underlying window. For after runs the report trims buffered game events to the observed Glide presentation interval. If the game exits, the recorder marks that run incomplete and skips reporting.

## Build and test

Use Visual Studio 2022 Build Tools with x64 MSVC and PowerShell 7. Run **./build.ps1** from this directory. Setup fetches pinned Windows SDK NuGet packages and Intel PresentMon. Subsequent launches are offline. PresentMon's license is in bin.

~~~powershell
(Start-Process .\bin\Glide.exe -ArgumentList '--test' -Wait -PassThru).ExitCode
Get-Content .\bin\test.log
~~~

This briefly captures Glide's own visible test panel and exercises both shader passes regardless of GPU load. Exit zero indicates successful capture and blend submissions. This test does not measure game performance. Run **./test.ps1** for all four mode checks and **./package.ps1** to create the portable ZIP from an explicit file list.

The interactive checks use an on-screen colored marker and compare Windows hit testing at that location before and after scaling. Leave the test windows unobstructed. These tests do not send clicks or measure input latency. They require an unlocked Windows desktop.

## Design references

- [Magpie](https://github.com/Blinue/Magpie) and [Microsoft's capture examples](https://github.com/microsoft/Windows.UI.Composition-Win32-Samples) informed the external window approach.
- [AMD FSR](https://gpuopen.com/manuals/fidelityfx_sdk/techniques/super-resolution-interpolation/) can use engine data unavailable from a captured color surface. Prefer a game's native temporal upscaler when available. This prototype has no FSR, optical flow, ONNX or DirectML pass. Additional GPU work needs measured headroom.
- [Intel PresentMon console metrics](https://github.com/GameTechDev/PresentMon/blob/v2.6.1/README-ConsoleApplication.md) provide process-level event data.
- [Windows layered window behavior](https://learn.microsoft.com/en-us/windows/win32/winmsg/window-features#layered-windows) describes mouse pass-through.
