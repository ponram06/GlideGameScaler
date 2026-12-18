# GlideGameScaler

Glide is a native Windows 11 x64 scaler for smaller, windowed SDR games. It runs locally and uses Windows capture or display APIs. Compatibility depends on the game and display driver. Protected content, exclusive fullscreen, some launchers and absolute mouse input can cause problems.

## Play

1. Open `bin/Glide.exe` as a normal user. Select a running game, choose an EXE or folder, or drop it onto the panel. For a launcher, pick the actual game window once it opens.
2. Click **Auto Tune** for a hardware preset. Existing per-game choices take precedence at startup. On an integrated GPU start with **Eco**. For Uncharted 4 try Windowed 1280×720, 16:9, 70% render scale (896×504), Low graphics, FSR 2 and V-Sync off. Let shaders finish. If detail is poor, compare 80% in the same scene. That raises the pixel count by about 31%.
3. Focus the game and press **F8** once. Press it again or switch apps to stop. **Start scaling** gives you 30 seconds to focus the selected game. Auto-Watch starts when your chosen game stays in front. F8 stops Auto-Watch until you switch away. Turn scaling off to interact with menus if the cursor is misaligned.
4. Settings and recent paths stay in `%LOCALAPPDATA%/GlideGameScaler/profiles.ini`. Switching modes does not edit the game's configuration.

A lower internal resolution reduces rendering work. External scaling also consumes resources and cannot guarantee an FPS target. Software cannot reconstruct missing detail perfectly. Compare the same checkpoint at the same settings with scaling off before judging changes.

## Modes

| Mode | How it works |
| --- | --- |
| **Eco** | Integrated GPU default. Windows Graphics Capture copies the client directly into a double-buffered surface near source resolution. DirectComposition scales it to the display with aspect-preserving bars. No custom pixel shaders, history textures, HUD or frame generation. |
| **Fast Sharp** | One pass with a five-tap Catmull-Rom approximation, neighboring samples for adaptive sharpening and optional color adjustment. |
| **FSR 1.0** | Two spatial passes inspired by EASU and RCAS. This is a custom implementation. It has no access to engine motion vectors. |
| **Motion Flow** | Experimental coarse-to-fine block matching and warping. Adds delay and can produce artifacts. Flow and luma passes pause at high GPU load, low RAM or unstable frame cadence. Prefer Eco for shooting. |
| **Windows** | DWM thumbnail scaling. Useful if capture fails. No separate output swap chain to measure. |
| **Display** | Temporarily switches the display to a supported resolution that fits the game. Attempts to restore on exit. May change refresh rate or leave borders. Avoid if mode changes disrupt the game. |

**Adaptive sizing** is opt-in. Glide can attempt an initial fit and adjust resizable game windows in capture modes after sustained load. Downward adjustments require a measured busy GPU. Fixed-size windows may ignore requests. The target guides resizing and does not cap the game.

**Power & Boost** keeps the display awake and contains a hidden gameplay cursor in the source client when possible. On an integrated GPU Glide avoids timer, process priority, GPU priority and power-plan boosts. On discrete GPUs it can temporarily raise scheduling priority and request the high performance scheme. Glide releases its panel rendering resources while scaling. It never closes unrelated programs or flushes their memory.

**HUD** shows capture and submission rates for shader modes. Neither rate proves how many unique frames reached the monitor. Anti-Shimmer uses a clamped prior frame. Scenery Boost adjusts color and contrast. Effects may be bypassed when overloaded.

## Diagnose a freeze

The last capture session with a gap of at least 100 ms saves up to 256 events in `%LOCALAPPDATA%/GlideGameScaler/last-stalls.csv` after scaling stops. The log contains timing and resource counters only. It stays unchanged after a session without long gaps. Mode IDs are 0 for FSR, 1 for Fast Sharp, 2 for Flow and 5 for Eco.

- **CaptureGapMs** measures the separation between Windows capture timestamps. Missed frames and discarded stale captures can widen this gap.
- **SubmitGapMs** measures time between submissions of source frames. **QueueWaitMs** and **PresentCallMs** help identify delays waiting for or submitting output.
- **AvailableMB**, **Gpu3DPercent** and **CpuPercent** come from periodic samples. A low memory reading alone cannot identify the cause of a stall. Use PresentMon to check game and display timing.

## Benchmark

Select the running game and choose **Test game only** or **Test scaling**. Only the pinned Intel PresentMon recorder requests elevation, in `bin/Record.ps1`. Approve the prompt, return to gameplay within 18 seconds, then play for 45 seconds. For the scaled run ensure scaling is active after returning. Use the same route, settings, power source and actions. **Results** opens `bin/runs/index.html`. Per-run CSVs stay local.

~~~powershell
.\bin\Record.ps1 -Run check -Game u4.exe -Mode Control
.\bin\Record.ps1 -Run after -Game u4.exe -Mode Eco
~~~

The report separates game presents from displayed output, lists the worst gaps and counts stalls. The Direct2D settings panel can produce idle events every 800 ms. Control runs exclude Glide. Scaled runs discard chains dominated by those idle ticks. An output-only run leaves game FPS blank. Review the raw trace if multiple swap chains are active. Input estimates concern the originating process. They cannot measure physical click-to-screen latency through the scaler. GPU, memory, page-in, disk and CPU counters are best effort and may be unavailable on localized systems.

## Build and test

Use Visual Studio 2022 Build Tools with x64 MSVC and PowerShell. Run `./build.ps1` to fetch pinned Windows SDK NuGet packages and PresentMon 2.6.1 on first build. Run `./test.ps1` on an unlocked desktop for visible output, click-through and shader smoke tests. Display switching is excluded. Run `./package.ps1` for a portable archive.

## Design references

- [AMD FidelityFX Super Resolution 1.0](https://gpuopen.com/manuals/fidelityfx_sdk/techniques/super-resolution-1/)
- [Magpie](https://github.com/Blinue/Magpie)
- [Windows DirectComposition](https://learn.microsoft.com/en-us/windows/win32/directcomp/directcomposition-portal)
- [Intel PresentMon](https://github.com/GameTechDev/PresentMon/blob/v2.6.1/README-ConsoleApplication.md)
