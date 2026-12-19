# GlideGameScaler

Glide is a native Windows 11 x64 scaler for smaller, windowed SDR games. It runs locally and uses Windows capture or display APIs. Compatibility depends on the game and display driver. Protected content, exclusive fullscreen, some launchers and absolute mouse input can cause problems.

## Play

1. Open `bin/Glide.exe`, launch your game in windowed mode and press **F8** during gameplay. **Auto learning is on by default.** Press **F8** again to stop.
2. To open a different game, click **Choose game** or **Change game**. Select a running window, an EXE or a folder. You can also drop the EXE or folder onto Glide.
3. Click **Launch game**, then press **F8** in the game. If Glide already sees the game window, **Start scaling** gives you 30 seconds to switch back to it. Use **Cancel start** or Escape to cancel.

**Advanced** contains scaling modes, learning, target FPS, game settings, Auto Tune, benchmarks and the tray shortcut. Select a game to see its settings. Use Tab and Shift+Tab to move between controls, then Enter or Space to activate one. Settings and recent paths stay in `%LOCALAPPDATA%/GlideGameScaler/profiles.ini`.

For Uncharted 4, try 1280×720 windowed, 16:9 and Low graphics. Let shaders finish. Compare 80% render scale for detail with 70% for speed. Try V-Sync if the image tears. Turn scaling off for menus if the cursor is misaligned.

A lower internal resolution reduces rendering work. External scaling also consumes resources and cannot guarantee an FPS target. Software cannot reconstruct missing detail perfectly. Compare the same checkpoint at the same settings with scaling off before judging changes.

## Offline learning

Press **F8** in a windowed game. Glide looks up the foreground executable and loads its profile, even if you launched the game from a different store. Pick the actual game process through **Change game → Running games** if a launcher starts another EXE. The generic tuner leaves game files and shader caches alone.

No setup is required. New games and profiles using the earlier Observe default start in Auto. Previously disabled learning stays off. **Advanced → Learning** overrides the default for the selected game. Selecting a scaling mode sets the starting choice and leaves the learning preference unchanged.

| Setting | Behavior |
| --- | --- |
| **Auto** (default) | Start with the selected mode. Across later activations, compare it with Eco, Windows and Fast Sharp if the current score falls short. No automatic trials of Display, Flow or FSR unless explicitly selected as the starting mode. |
| **Observe** | Keep the selected mode and score eligible sessions. Try different modes manually to compare them. |
| **Off** | Disable the process frame sampler and learning. Existing resource guards still work. |

Play normally for at least 30 seconds. When scaling stops, Auto saves eligible scores and shows its next choice for the same setup. Repeating similar scenes makes comparisons more useful. **Advanced → Learning → Last session details** shows scores. Choose **Avoid** if a mode looks poor or feels delayed despite a good score. **Reset** forgets only that game's learning. If every candidate is excluded, switch to Observe or reset learning.

This is a small native contextual bandit. No model downloads, network calls or GPU inference are required. Per-game tables in `%LOCALAPPDATA%/GlideGameScaler/learn-Game*.ini` separate GPU name, power source, source and desktop sizes, desktop refresh, target, adaptive sizing and Eco Guard. A score rewards meeting the target and penalizes sustained shortfalls and sharp second-to-second drops. It gives no extra credit for exceeding the target. The model updates a running mean with more weight on recent sessions, tries untested modes and uses an uncertainty bonus among close candidates. It stops exploring when a mode scores at least 95/100. A failed Auto run or Eco handoff excludes that candidate for this setup. The selected profile stays unchanged.

**Measurement limits.** Where available, Glide samples the game's Windows graphics process frame counter about once per second. It may include multiple surfaces or menus, may undercount on some presentation paths, and cannot measure individual frame times, displayed FPS or input lag. It does not count frames produced by Glide. The sampler skips startup and rejects implausible counter deltas. A score requires at least 20 usable intervals, no change of power source and no backend switch. Automatic trials require access to the counter. If unavailable, Glide uses the selected mode. Built-in benchmark runs bypass learning. Use PresentMon for frame-time analysis.

The last sampled run writes up to 180 intervals to `last-rates.csv` beside the profiles. The file contains no keyboard events, images or game paths. An unsampled run can leave an earlier file in place. Check `ProcessCounterAvailable` in `last-session.txt`. Learning cannot identify game scenes, shader compilation or an in-game preset change. Reset the model after major graphics or driver changes.

## Eco Guard

Eco Guard defaults to on for integrated GPUs. Click **Advanced → Game settings → Eco Guard** in Eco mode to save a different preference per game. Glide releases its panel, font and image resources when scaling starts.

If Glide waits at least 65 ms for its output queue twice per sample interval while GPU load is at least 95% for three consecutive samples, it releases the capture pool and Direct3D resources and continues with a Windows thumbnail. The same switch occurs after three samples below 768 MiB available RAM or 1 GiB of commit headroom. Samples are about a second apart. The GPU reading may be up to 4.5 seconds old. This can reduce the scaler's resource use. A game that already saturates the GPU may still stutter.

The switch may briefly expose the source window. Windows scaling has different presentation timing and can feel worse for shooting. If that happens, stop with **F8**, turn **Eco Guard** off and restart Eco. Glide only tries the switch once per activation. Starting scaling while the built-in recorder is running keeps the selected mode fixed for comparison.

## Modes

| Mode | How it works |
| --- | --- |
| **Eco** | Integrated GPU default. Windows Graphics Capture copies the client directly into a double-buffered surface near source resolution. DirectComposition scales it to the display with aspect-preserving bars. No custom pixel shaders, history textures, HUD or frame generation. |
| **Fast Sharp** | One pass with a five-tap Catmull-Rom approximation, neighboring samples for adaptive sharpening and optional color adjustment. |
| **FSR 1.0** | Two spatial passes inspired by EASU and RCAS. This is a custom implementation. It has no access to engine motion vectors. |
| **Motion Flow** | Experimental coarse-to-fine block matching and warping. Adds delay and can produce artifacts. Flow and luma passes pause at high GPU load, low RAM or unstable frame cadence. Prefer Eco for shooting. |
| **Windows** | DWM thumbnail scaling. Useful if capture fails. No separate output swap chain to measure. |
| **Display** | Temporarily switches the display to a supported resolution that fits the game. Attempts to restore on exit. May change refresh rate or leave borders. Avoid if mode changes disrupt the game. |

**Adaptive sizing** is opt-in. Glide can attempt an initial fit, then adjust resizable windows after sustained load. Capture modes use capture timing. Windows mode can adjust using process rates when learning is enabled and available. Display mode and Eco's emergency handoff do not dynamically resize. Fixed-size windows may ignore requests. Glide stops retrying rejected resizes and limits recovery to the original size. The target guides resizing and does not cap the game.

**Live tuning** uses rules independently of the mode ranking. Sustained GPU pressure and low game rates can temporarily simplify shader processing. Recovery requires headroom. Glide cannot force a game to change internal settings or guarantee support for every renderer, storefront, anti-cheat or protected window.

**Power & Boost** keeps the display awake and contains a hidden gameplay cursor in the source client when possible. On an integrated GPU Glide avoids timer, process priority, GPU priority and power-plan boosts. On discrete GPUs it can temporarily raise scheduling priority and request the high performance scheme. Glide releases its panel rendering resources while scaling. It never closes unrelated programs or flushes their memory.

**HUD** shows capture and submission rates for shader modes. Neither rate proves how many unique frames reached the monitor. Anti-Shimmer uses a clamped prior frame. Scenery Boost adjusts color and contrast. Effects may be bypassed when overloaded.

## Optional Uncharted 4 graphics preset

With the game closed, use the following commands from the Glide folder. Replace the example path with the directory containing u4.exe. The first command applies a custom profile with lower texture, shadow, reflection and ambient occlusion settings. The second command undoes it. These are alternatives.

~~~powershell
.\bin\Uncharted.ps1 -GameFolder 'D:\Games\Uncharted' -Action Apply
.\bin\Uncharted.ps1 -GameFolder 'D:\Games\Uncharted' -Action Restore
~~~

This opt-in script backs up the original screeninfo.cfg alongside it as screeninfo.cfg.glide-original. Restore changes only the graphics preset and five quality fields, preserving later changes to brightness, resolution, render scale and other preferences. It refuses missing or duplicate entries and does not edit save files. The integer settings are version-dependent. Confirm the values in the Graphics menu after launch. Lower quality can make textures softer. No driver, power-plan or registry changes are needed for this profile.

### Uncharted SDR image settings

Use **Clarity** for an 80% render scale, or **Smooth** for 70% if the game slows down. Both set in-game brightness to 60 and enable V-Sync to address horizontal tearing. Moving from 70% to 80% increases the internal pixel count by about 31%. V-Sync may increase input latency. Leave FSR 2, DLSS and HDR off for these profiles. Check the Display menu after launch because game versions can interpret configuration values differently.

Close Uncharted and choose one command. The separate **RestoreVisuals** option restores just the five visual settings from the first visual backup, leaving graphics quality, window placement and resolution alone.

~~~powershell
.\bin\Uncharted.ps1 -GameFolder 'D:\Games\Uncharted' -Action Clarity
.\bin\Uncharted.ps1 -GameFolder 'D:\Games\Uncharted' -Action Smooth
.\bin\Uncharted.ps1 -GameFolder 'D:\Games\Uncharted' -Action RestoreVisuals
~~~

## Diagnose a freeze

Look in `%LOCALAPPDATA%/GlideGameScaler`. Frame diagnostics are available for FSR (0), Fast Sharp (1), Flow (2) and Eco (5). Display and Windows modes have no capture timestamps.

- **last-session.txt** gives local timestamps, source process ID, frame counts, last status, and an error or exit code if observed. A game exiting after the scaler stops can leave the exit code unobserved. An active status left after an interruption does not establish what crashed.
- **MinAvailableMiB**, **PeakGameReadMiBps**, **OnBattery** (1 on battery, 0 on AC), **PowerChanges** and **GpuAtLeast95Samples** out of **GpuSamples** summarize pressure even in Display mode. These are periodic system observations. Repeated GPU readings can include the same sample, and the counts cannot identify an individual dropped frame.
- **last-stalls.csv** holds the most recent 256 events from a session with gaps of 65 ms or more. A session with no such gaps leaves the prior file intact. Match SessionStart to Started before comparing. Glide checkpoints changed diagnostics at most once every 15 seconds and again on stop. A crash can lose the latest entries.
- **Fallback** records the handoff reason. **CapturePhaseMs** is the time from session start to handoff, or zero if no switch occurred. Frame counters freeze at handoff. Never divide those counts by total session duration to estimate FPS. Windows mode has no capture timestamps.
- **EcoWorkingSetMiB** and **EcoGpuLocalMiB** show the last capture sample. Compare with **GlideWorkingSetMiB** and **GlideGpuLocalMiB** for the latest sample. GPU figures are Glide's DXGI segment usage on the primary adapter. Local and nonlocal segments are driver-defined. On integrated graphics these figures can overlap physical RAM. Do not add the counters. A negative value means unavailable.
- When a benchmark finishes, Glide requests transparent Windows file compression on its own raw frame CSV if it is at least 128 KiB. Unsupported drives keep the original CSV. The normal scaling loop does not scan drives, purge shader caches or delete recordings.
- **GameReadMBps** and **GameWorkingSetMB** are sampled process read throughput and resident memory. Reads can include cached I/O. **CommitHeadroomMB** measures available commit space for Glide. A negative value indicates an unavailable sample. Eco without automatic resizing refreshes GPU load roughly every three seconds. GpuSampleAgeMs records the age of that reading.
- Capture modes stop and return to the original window after three consecutive samples with less than 320 MiB of available RAM or 512 MiB of commit headroom. This releases the scaler's resources and cannot guarantee protection from an out-of-memory crash.

- **CaptureGapMs** measures the separation between Windows capture timestamps. Missed frames and discarded stale captures can widen this gap.
- **SubmitGapMs** measures time between submissions of source frames. **QueueWaitMs** and **PresentCallMs** help identify delays waiting for or submitting output.
- **AvailableMB**, **Gpu3DPercent** and **CpuPercent** come from periodic samples. A low memory reading alone cannot identify the cause of a stall. Use PresentMon to check game and display timing.

## Benchmark

Select the running game, open **Advanced → Benchmark** and choose **Test game only** or **Test scaling**. Only the pinned Intel PresentMon recorder requests elevation, in `bin/Record.ps1`. Approve the prompt, return to gameplay within 18 seconds, then play for 45 seconds. For the scaled run ensure scaling is active after returning. Use the same route, settings, power source and actions. **Results** opens `bin/runs/index.html`. Per-run CSVs stay local.

~~~powershell
.\bin\Record.ps1 -Run check -Game u4.exe -Mode Control
.\bin\Record.ps1 -Run after -Game u4.exe -Mode Eco
~~~

The report separates game presents from displayed output, lists the worst gaps and counts stalls. The Direct2D settings panel can produce idle events every 800 ms. Control runs exclude Glide. Scaled runs discard chains dominated by those idle ticks. An output-only run leaves game FPS blank. Review the raw trace if multiple swap chains are active. Input estimates concern the originating process. They cannot measure physical click-to-screen latency through the scaler. GPU, memory, page-in, disk and CPU counters are best effort and may be unavailable on localized systems.

## Build and test

Use Visual Studio 2022 Build Tools with x64 MSVC and PowerShell. Run `./build.ps1` to fetch pinned Windows SDK NuGet packages and PresentMon 2.6.1 on first build. Run `./test.ps1` on an unlocked desktop for visible output, click-through and shader smoke tests. Display switching is excluded. Use `./test.ps1 -Soak` to exercise repeated capture-pool resizing and deliberate pauses in the test panel. Its diagnostics stay separate under bin/runs/self-test. This tests the scaler and does not measure game performance. Run `./package.ps1` for a portable archive.

## Design references

- [AMD FidelityFX Super Resolution 1.0](https://gpuopen.com/manuals/fidelityfx_sdk/techniques/super-resolution-1/)
- [Magpie](https://github.com/Blinue/Magpie)
- [Windows DirectComposition](https://learn.microsoft.com/en-us/windows/win32/directcomp/directcomposition-portal)
- [Intel PresentMon](https://github.com/GameTechDev/PresentMon/blob/v2.6.1/README-ConsoleApplication.md)
