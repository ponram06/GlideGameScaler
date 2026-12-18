# GlideGameScaler

Native Windows 11 game upscaler, optical-flow frame generator, latency-focused pacer, and PresentMon benchmark suite.

Glide runs 100% locally on Windows 11 x64 (DirectX 11/12 & integrated or discrete GPUs). To raise FPS on a GPU-bound system, the game must render fewer internal pixels (lower windowed resolution or lower render scale). Glide then scales and sharpens the image cleanly while prioritizing frame pacing and input responsiveness.

## Play

1. Open `bin/Glide.exe` as a normal user. Select a game by:
   - Clicking **Running ▾** to pick an active game window directly (great when launched through Steam, Epic, or PlayStation Launcher),
   - Dropping a game EXE or folder onto the panel, or using **Select EXE** / **Open folder** (scans up to 120 EXEs, filtering out crash reporters/installers and sorting main game executables first).
2. Click **Auto Tune** to apply hardware-aware defaults, and optionally enable **Auto-Watch** so scaling engages automatically whenever your selected game comes into focus (or use **Hide to Tray** to keep Glide running quietly).
3. Set the game to **Windowed SDR** at a smaller resolution (for Uncharted 4 on a 1920×1200 panel, start with `1280×720` Windowed, `80%` Render Scale, FSR 2 Off, V-Sync Off).
4. Focus the game and press **F8** to start/stop scaling (`Alt + Tab` also stops scaling). If F8 conflicts with a game or laptop key, click **Start scaling** and switch to the game within 30 seconds.
5. Per-game settings are saved in `%LOCALAPPDATA%/GlideGameScaler/profiles.ini`.

## Scaling & Smoothness Modes

| Mode | Behavior |
| --- | --- |
| **FSR 1.0** | Default GPU mode. Uses DirectComposition (`WS_EX_NOREDIRECTIONBITMAP`, triple-buffered waitable swap chain) + WGC (`MinUpdateInterval = 1ms` to unlock >60 FPS on Windows 11 24H2, borderless capture) + AMD FidelityFX Super Resolution 1.0 (**EASU** + **RCAS**). |
| **Fast Sharp** | Ultra-lightweight 1-pass 5-tap Catmull-Rom bicubic upscaling + Contrast-Adaptive Sharpening via DirectComposition. Minimal GPU bandwidth cost. |
| **Motion Flow** | 2-level coarse-to-fine GPU block-matching Optical Flow (`1/8` → `1/4` luma SAD search) + bidirectional motion-compensated interpolation with occlusion rejection. Automatically pauses synthesis when GPU 3D load reaches 88% so it never tanks base FPS. |
| **Display** | Zero-overhead native display resolution switch (`ChangeDisplaySettingsExW` matching the game window's size & refresh rate) and automatic restore on `F8` / `Alt + Tab` / exit. Zero capture copy, zero overlay, zero mouse lag, and direct Independent Flip. |
| **Windows** | DWM live thumbnail compositor fallback if Windows Graphics Capture fails on a title. |

## Visual & Latency Controls

- **Scenery Boost**: Adds perceptual vibrance (boosting muted foliage/sky tones while protecting saturated hues), subtle dark-shadow detail lift, and a clip-free midtone S-curve directly in the final shader pass with near-zero overhead.
- **Anti-Shimmer**: Lightweight 3×3 neighborhood-clamped temporal stability filter that reduces foliage/grass/wire shimmering at 720p/800p without out-of-range ghosting.
- **Sharpness (Low / Med / High)**: Tunes RCAS / CAS sharpening strength.
- **Boost**: Enables 1 ms timer precision (`timeBeginPeriod(1)`), MMCSS `"Games"` scheduling, EcoQoS/power-throttling disable (`ProcessPowerThrottling`), temporary High Performance power plan while active (restored on exit), elevated GPU/process priority for Glide, `ABOVE_NORMAL_PRIORITY_CLASS` for the game, and smart cursor containment while the 3D camera cursor is hidden so mouse clicks do not escape a smaller window onto the desktop behind the overlay.
- **Auto-Watch**: Automatically starts scaling after ~1.6 s whenever the selected game enters the foreground, and stops cleanly on `Alt + Tab`.
- **In-Game HUD**: Optional top-left translucent pill showing active mode, live Game FPS, Output FPS, frame interval (ms), and GPU 3D %.
- **Adapt window size to hold Target FPS**: Adjusts resizable game windows only when both frame time misses the selected Target FPS (`30 / 36 / 40 / 45 / 60`) and GPU 3D load is ≥ 88%, recovering when headroom returns.

## Benchmark (Intel PresentMon)

With the running game's EXE selected, click **Test game only** or **Test scaling**. Approve Intel PresentMon (the only step that requests elevation), return to gameplay within 18 seconds, and play for 45 seconds. Open **Results** for the local HTML comparison report (`bin/runs/index.html`).

Command-line usage from PowerShell in this directory:

~~~powershell
.\bin\Record.ps1 -Run before -Game u4.exe
.\bin\Record.ps1 -Run after -Mode FSR1 -Game u4.exe
.\bin\Record.ps1 -Run display -Mode Display -Game u4.exe
~~~

- **FSR 1.0 / Fast Sharp / Motion Flow**: Measures both the game's present rate and Glide's displayed swap chain output (`DisplayFPS`, `DisplayP99Ms`).
- **Display**: Measures the game's native output directly (`DisplayFPS`, `DisplayP99Ms`) with no overlay process.
- **Windows**: DWM compositor owns the output, so independent display output is left blank.

## Build and Test

Requires Visual Studio 2022 Build Tools (x64 MSVC) and PowerShell. Run `.\build.ps1` (first run downloads pinned Windows SDK NuGet packages and Intel PresentMon 2.6.1 into `.sdk/` and `bin/`).

Run `.\test.ps1` to verify all four overlay/shader modes (`--test-dwm`, `--test-fast`, `--test-fsr`, `--test-flow`) for visible pixel output, shader compilation, DirectComposition click-through (`WindowFromPoint`), and frame/flow generation:

~~~powershell
.\test.ps1
.\package.ps1
~~~

## Design References

- [AMD FidelityFX Super Resolution 1.0 (EASU & RCAS)](https://gpuopen.com/manuals/fidelityfx_sdk/techniques/super-resolution-1/)
- [Magpie](https://github.com/Blinue/Magpie) & [Windows DirectComposition](https://learn.microsoft.com/en-us/windows/win32/directcomp/directcomposition-portal)
- [Intel PresentMon](https://github.com/GameTechDev/PresentMon/blob/v2.6.1/README-ConsoleApplication.md)
