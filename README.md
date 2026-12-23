# GlideGameScaler

Glide is a native Windows 11 x64 scaler for smaller, windowed SDR games. It runs locally and uses Windows capture or display APIs. Compatibility depends on the game and display driver. Protected content, exclusive fullscreen, some launchers and absolute mouse input can cause problems.

## Play

1. Open `bin/Glide.exe`, launch your game in windowed mode and press **F8** during gameplay. **Auto learning is on by default.** Press **F8** again to stop.
2. To open a different game, click **Choose game** or **Change game**. Select a running window, an EXE or a folder. You can also drop the EXE or folder onto Glide.
3. Click **Launch game**, then press **F8** in the game. If Glide already sees the game window, **Start scaling** gives you 30 seconds to switch back to it. Use **Cancel start** or Escape to cancel.

**Advanced** contains scaling modes, learning, target FPS, game settings, Auto Tune, benchmarks and the tray shortcut. Select a game to see its settings. Use Tab and Shift+Tab to move between controls, then Enter or Space to activate one. Settings and recent paths stay in `%LOCALAPPDATA%/GlideGameScaler/profiles.ini`.

For Uncharted 4 and The Lost Legacy, try 1280×720 windowed, 16:9 and Low graphics. Let shaders finish. Try V-Sync if the image tears. Turn scaling off for menus if the cursor is misaligned.

For a sharper 720p picture, an 80% render scale at 16:9 renders about 1024×576 internally. F8 leaves that choice alone. To diagnose slow scenes, look at **Advanced → Learning** after playing. If the game uses nearly all the 3D engine at 20 FPS, it needs roughly 50 ms of GPU work per submission. Reaching 30 FPS requires about 33.3 ms. A limiter can help space frames when there is headroom, but it cannot close that gap.

On integrated GPUs, new profiles for both campaigns start in Display mode. Existing mode choices are preserved. F8 reads the shared display settings and checks the selected game's shader volume. It leaves render scale and shader files untouched. Each executable has its own learning history. When moving from an older build, Lost Legacy runs at a recognized 70% start a separate score history because earlier runs had unknown render scale. The optional Shift-click render test remains exclusive to u4.exe.

## Optional live frame limiter

On a new installation, select a game and turn on **Advanced → Dynamic 30–35 FPS** once. This preference applies to all supported games in Auto. It requires a separate installation of RivaTuner Statistics Server (RTSS, tested with 7.3.5) in its default location. RTSS uses game hooks. Disable this option for protected games or where hooks are prohibited. RTSS can remain running after Glide exits.

Only `bin/Dynamic.ps1` requests elevation for the small GlideLimiter helper. Approve it once per launch, wait for **Auto pacing**, then press F8 in the game. This label indicates helper availability. Check the session log to see when a cap was applied. If the prompt is declined, Glide can still scale. Toggle the option off and on to retry. Benchmarks, Observe, Off and detected native Uncharted sync caps bypass this limiter.

The controller starts at 30 FPS when memory is tight or the selected mode has a history of GPU saturation. Otherwise it starts at 35. After warmup it samples game submissions, falling back to capture when needed. Repeated slow samples, queue stalls or memory pressure can lower the ceiling to 30. System paging alone will not end an active 35 FPS trial while paired game readings stay at or above 33.5 FPS without queue delays. A new 35 FPS trial requires steady delivery near 30 and a clear memory guard. With GPU readings, game load must be at most 85% and predicted total load at 35 must stay at or below 98%. The estimate scales the game's 3D work with FPS and leaves other GPU work in place. Without GPU data, Glide waits longer. Failed probes increase the time between retries. Glide saves the retry setting locally after an eligible session. A cap cannot raise low FPS, and pacing may affect input latency.

**Standby for GPU-limited games.** With Auto, Eco Guard, Display and a working game frame counter, a history of sustained GPU saturation overrides the normal starting cap. Glide initially leaves the existing RTSS profile alone. It requests 30 after five consecutive readings at or above 28.5 FPS, or one above 35. The usual checks then control 35 FPS trials. At 30, fifteen consecutive paired readings in a heavy scene below 25 FPS with game GPU usage of at least 95% return the limiter to standby and restore the prior RTSS limit. An existing user limit still applies. Display scaling and measurement continue throughout.

Even on a first run, the same sustained overload can trigger standby once the heavy scene is detected. `LimiterStandbySamples` counts valid process samples with the helper online and Glide's target and applied limit both zero. They count toward session eligibility separately from `RTSSProfileSamples`. `LimiterHeavyReleases` counts requests to return to standby during sustained overload. Standby avoids applying an extra pacing limit during a slowdown. It cannot shorten the game's GPU rendering time.

On startup, an F8 request in Auto can wait up to 12 seconds for the optional limiter before proceeding without it. Keep the game focused or return to it after the Windows prompt. The pending request expires after 30 seconds.

On an AC/battery switch, Glide pauses cap adjustments for five samples. Five missing frame readings still release the limit. After release, Glide waits for a valid rate of at least 28.5 FPS before asking RTSS to set a cap again. This avoids a profile write while the game is recovering at low FPS. A mixed-power run is excluded from learning. The CSV flags these intervals with `PowerTransition` and the final summary counts positive process readings below half the target in them as `PowerTransitionDips`. Check the power connection if these coincide with freezes. This timing alone cannot establish the cause.

During ordinary Display sessions, Glide checks its GPU memory and process working sets every 15 seconds, extending to 60 seconds during sustained GPU load or reclamation. Frame rates, system memory pressure, page traffic and the direct GPU meter keep their usual sampling intervals. Benchmark and capture modes retain the original memory sampling frequency.

During a 35 FPS trial, a fresh paired reading of at least 95% game GPU use and over 33.3 ms of 3D work per submission returns the ceiling to 30 immediately. Repeated samples at 30 ms or more also count as heavy. This rule uses direct game readings only. The limiter cannot make a GPU-bound frame render faster.

### Reducing excess rendering during 35 FPS trials

In Display mode with Auto, Eco Guard, working direct counters and the dynamic limiter, Glide applies a stricter test to games with measured GPU saturation. It uses the existing one-second measurements. It does not change render scale, resolution, effects or V-Sync.

- Before requesting 35, both the five-reading mean and each of the two newest readings must be at most 27.14 ms of 3D work per submission. This reserves 5% of the 35 FPS budget. A sudden fall of more than 25% in measured work restarts that window so one unusually idle reading cannot trigger a trial.
- During the trial, two consecutive readings with at least 97% game GPU use and at least 27.14 ms of work per submission return the ceiling to 30. A single paired reading of at most 31.5 FPS at 95% game GPU use or higher also ends the trial. The usual checks allow another trial when load eases.
- Reducing a fully delivered 35 FPS to 30 can avoid up to five game submissions per second. Below 30 FPS, neither ceiling reduces the work in each frame. For comparison, 30 FPS requires about 33.33 ms per frame and 35 requires 28.57 ms.

In the final session report, compare `GpuOver30Budget` with `PairedBudgetSamples` and `HeavyOver30Budget` with `HeavyBudgetSamples`. `HeavyBusyMsPerSubmission` is an estimate from paired intervals in sustained slowdowns. `GpuTrialDeferralSamples` and `GpuEarlyReturnsTo30` count controller decisions. They do not measure frames saved, display latency or an FPS gain.

## Memory pressure during play

Before playing, **Advanced → Review background apps** shows visible Chrome and Spotify windows in your Windows session. When available, it lists private resident memory for processes sharing each executable path. The number is an estimate. Closing a window may leave background processes running. Save your work first. Each app requires a separate confirmation and Glide only requests normal window closure. F8 never closes these apps.

When the selected game has focus or the launcher is minimized or in the tray, Glide releases the launcher render resources, skips the running-window scan and suspends the launcher’s system-wide GPU scan. On a calibrated single-engine integrated GPU, it can still check engine saturation with a single total running-time query. F8 starts game-specific telemetry. Glide never purges the system file cache, empties game working sets or deletes shader data.

On integrated graphics Glide draws its launcher panel using CPU software rendering. The panel is released during scaling. Game rendering stays with the game. After three calibrated direct GPU samples in Display mode, available RAM below 1536 MiB lets Glide close its unused system-wide GPU query and release the scratch buffer. `CounterBufferBytesReleased` reports only the buffer capacity, not an increase in system free memory. The fallback query reopens on demand.

Display mode lowers Glide's own memory priority during normal play and restores it on exit. This lets Windows favor other processes when reclaiming memory. Glide never empties the game's working set or changes the page file. Session samples grow in blocks of 256 so recording a new interval does not copy old rows back into memory. During reclamation or GPU-heavy scenes, routine Display reports use a 45-second interval. Glide saves the final session on stop.

After a Display session, open **Advanced → Learning → Last session details** for game submission FPS, GPU-heavy scene FPS when available, and sharp drops. A sharp drop is a fall of more than 30% to below 24 FPS from at least 15 FPS across consecutive valid samples at most two seconds apart. Missing readings and power transitions break the comparison. The report records `HeavyProcessFPS`, `SharpDrops`, and three potentially overlapping counts on the falling interval.

- `DropsWithGpu95` requires direct game 3D utilization of at least 95%.
- `DropsWithPagePressure` requires less than 1536 MiB available and at least 2048 pages in or 512 pages out per second.
- `DropsWithStreaming` requires game reads of at least 64 MiB/s and at least 2048 system pages in per second. Cached reads and mapped files can contribute. These counts alone cannot prove a cause.

`PagesInPerSec` and `PagesOutPerSec` in `last-rates.csv` measure system traffic, including memory-mapped files. Blank readings indicate unavailable counters. The `ReclaimGuard` flag requires less than 1,536 MiB available and at least 2,048 pages in or 512 pages out per second in two of the last three samples. If the game also reads at least 64 MiB/s, one such sample activates the guard. Six quiet samples clear it. Glide holds off on 35 FPS trials and defers optional Display log writes under pressure. These readings cannot identify which application caused a page fault.

For shader-based scaling Glide skips redundant full-surface clears and repaints only the black borders when supported. Display mode already bypasses this rendering path.

The helper targets only the foreground executable and attempts to restore its previous numeric profile limit on focus loss, F8 stop or Glide exit. Global settings are left alone. RTSS identifies apps by filename. A profile can remain after use, and forced termination of the helper can leave a limit set. Check the game's RTSS profile if this happens. An existing lower cap, unsupported executable name, or game-specific detection rules can prevent limiting.

After F8 stops, check `last-rates.csv` for `RequestedLimit`, `RTSSProfileLimit` and `LimiterError`. A confirmed profile value only verifies the RTSS setting. Use the game frame rates or PresentMon to check delivery. Error 1 means profile conflict or save failure, 2 means restoration failed, 3 means unsupported target and -1 means helper offline.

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

Glide keeps a local table of scores for each game, GPU, power source, window size, desktop resolution, refresh rate, target and guard configuration. It prefers an eligible mode scoring at least 88/100. If the best score falls short, Auto can test untried modes on later activations. Once all eligible modes have scores it picks the highest. The score rewards consistency up to the target. Rate dips, submission gaps of 65 ms or more and waits for a free output slot reduce it. The running average gives recent sessions more weight. A score is a heuristic, not a percentage improvement.

With Eco Guard enabled, Auto checks available memory and recent integrated GPU load at startup. Under pressure it prefers eligible Display if you selected it. It can also replace a Fast Sharp trial with Windows or Eco. The session log records this as `PressureModeOverride=1`. A missing GPU sample alone never triggers this change.

When Display is already selected and the integrated GPU is saturated at startup, Auto with the pressure guard prefers eligible Display over a composited Windows thumbnail. It leaves manual exclusions in place.

On a single integrated GPU with one 3D engine, Display learning can read the game and engine running times directly about once per second. Glide checks them against Windows performance counters first. Unsupported, inconsistent or reset counters fall back to the usual scan every three seconds, or every six after three saturated readings. The game frame counter still runs about once per second. The last-rates CSV leaves `GameGpu3DPercent` blank between fresh polls or when unavailable.

`DirectGpuSamples` counts successful direct readings. For aligned samples, `Game3DBusyMsPerSubmission` estimates the game's average 3D engine time per submitted frame from GPU use and process FPS. Sustained values above 33.3 ms exceed the 30 FPS budget on that engine. This estimate cannot measure individual frame times, displayed FPS or input latency.

The session summary reports `GameGpuPolls`, `GameGpuSaturated`, `GameGpuSlow`, `GameGpuHeavyScenes` and `GameGpuLimited`. A slow GPU sample requires both at least 95% game 3D use and less than 90% of the target FPS. Two checks can flag a GPU limit.

- A sustained slowdown starts with eight slow samples in ten consecutive direct readings. Four consecutive readings outside that condition end the slowdown. Missing readings, power transitions and gaps break the window. The CSV marks active periods as `HeavyGpuScene`. Dynamic pacing waits for recovery before trying 35 FPS again.
- The session-wide check requires at least five fresh game polls, 80% at or above 95% GPU use and at least two slow samples accounting for 20% or more of all polls. This also works on the slower fallback counter.

If either check succeeds during a scored Display run, Auto keeps eligible Display on the next activation with the same setup. A later scored Display session with at least five polls can clear that preference. Manual exclusions still take precedence. A GPU-bound game can still fall below the target.

Auto can switch once during an activation between Eco, Windows and Fast Sharp. After at least 20 usable intervals, a poor trial can yield to a previously measured mode scoring at least 12 points higher. For Fast Sharp to Eco the margin falls to five points when queue gaps average at least one per interval and at least a quarter of samples fall below 90% of target. Windows scaling with a missing counter can yield to a capture mode after 20 silent intervals. Glide does not introduce Display mode or change monitor timing mid-session. Automatic switches can briefly expose the source window.

Memory stops and cleanup errors no longer exclude a mode. A scaler failure can still exclude one. A successful scored Observe run clears new automatic exclusions. Manual Avoid choices and older exclusions with unknown origin remain in place until reset. An unmeasurable mode keeps its older scores but yields to measurable options.

### Learning from earlier Display sessions

The CPU updates the paging model in memory during a session and recalculates its threshold every 60 eligible pairs. `LiveThresholdUpdates` counts those recalculations, including cases where the threshold stays unchanged. Only an eligible completed session persists the result. Both live and offline training tolerate a disconnected helper on trailing blank readings after the last measured frame. A helper error on a measured interval or a return to gameplay after a disconnect still disqualifies the run.

With Auto and Eco Guard enabled, Glide keeps paging statistics for each executable, power source and game window size. It updates the counts after a scored Display run with at least 20 paired game GPU measurements. If three quarters of at least two runs spent 80% of those measurements at 95% GPU use or above, a fresh Display profile can start conservatively at 30 when the dynamic limiter is available. The normal 35 FPS headroom test still applies. Render-scale scores stay separate.

The optional offline replay reads local archived sessions and rebuilds the counts from scratch. Close the game first. Run the following in PowerShell from the repository root with the actual game path and window dimensions.

```powershell
$game = 'D:\Games\Example\game.exe'
$process = Start-Process .\bin\Glide.exe -ArgumentList ('--train-history "' + $game + '" 1280 720') -Wait -PassThru
$process.ExitCode
```

Exit code 0 means at least one power profile was saved. Code 1 means no compatible history or an error. Running the same replay again replaces the counts. It leaves mode scores alone. Interrupted, mismatched, mixed-power and unscored runs are excluded. F8 reads the small local profile without scanning CSV files during play.

When available RAM is below 1536 MiB, the learner compares page input plus output against the next process FPS reading. It looks for a fall of more than 30% to below 24 FPS from at least 15 FPS. It ignores missing readings and gaps longer than two seconds. After at least 120 eligible pairs and five drops across two or more runs, it picks the threshold with the highest F1 score among those covering at least 20 samples, three drops and twice the overall drop rate. These Windows counters include mapped files. They cannot identify the process responsible for a stall.

Warnings, immediate page pressure and streaming bursts postpone optional memory queries and periodic disk reports for 2.2 seconds. The first and final reports always run, with a 60-second maximum interval for periodic reports. In Auto Display with Eco Guard, warnings and streaming also hold off new 35 FPS trials. Check `PriorWorkloadRuns`, `PriorGpuSaturated`, `LearnedPageThreshold` (pages per second, zero if inactive), `PageWarnings`, `DeferredCheckpointPolls` and `WorkloadSaved` in the session report. A warning does not prove that a stall was prevented.

### Reading the counters

During Display play with learning enabled, the existing window worker also checks the game's Windows frame counter about every 40 ms once progress is confirmed. At stop, `GameCounterPauses125` and `GameCounterPauses500` count intervals of at least 125 ms and 500 ms with no observed progress. A long pause counts once in each category. `LongestCounterPauseMs` is the longest uninterrupted observation. These are lower bounds on counter inactivity. They cannot establish displayed frame times or the cause of a freeze.

Counter resets and sampling gaps above 100 ms restart observation. A failed query or three queries taking more than 0.35 ms disable the extra checks. `GameCounterWatchStopped` indicates incomplete coverage. Counts are omitted if progress was never observed. `CounterPauseGuard` in `last-rates.csv` flags intervals during and up to three seconds after a detected pause. Glide defers optional diagnostics and holds limiter changes during that window. Five missing readings can still release the cap. Older archives remain readable.

Glide samples once per second after warmup. Built-in benchmarks bypass the learner. Each scored phase needs at least 20 usable intervals with stable power. Menus, multiple surfaces, shader compilation and different scenes can skew results.

| Field | Meaning |
| --- | --- |
| ProcessFramesPerSecond | Windows per-process frame counter. Missing or non-advancing readings are blank. |
| CaptureFPS | Submitted source frames per second, excluding discarded captures and generated intermediate frames. Available only in capture modes. |
| EffectiveFPS | Lower of the two rates when both are available, or the usable rate. Used for scoring. |
| Source | Indicates which measurement was used. A capture fallback never fills the game counter column. |
| SubmitGaps65, QueueGaps, SubmitGaps100 | Scaler submission and queue gaps in capture modes. Zeros in Display and Windows do not imply smooth gameplay. |

These readings cannot establish physical display FPS or input latency. Use PresentMon for frame-time analysis. The game settings, shader cache and driver files remain untouched by the learner.

## Eco Guard

Eco Guard defaults to on for integrated GPUs. Click **Advanced → Game settings → Eco Guard** in Eco mode to save a different preference per game. Glide releases its panel, font and image resources when scaling starts.

If Glide waits at least 65 ms for its output queue twice per sample interval while GPU load is at least 95% for three consecutive samples, it releases the capture pool and Direct3D resources and continues with a Windows thumbnail. The same switch occurs after three samples below 768 MiB available RAM or 1 GiB of commit headroom. Samples are about a second apart. The GPU reading may be up to 4.5 seconds old. This can reduce the scaler's resource use. A game that already saturates the GPU may still stutter.

With Auto and Eco Guard enabled, Eco and Fast Sharp can also hand off after 30 seconds if a rolling 12-sample window contains at least five queue-related gaps across three or more samples while GPU load is high and delivery is below 96% of target. The new trigger requires a submission interval of at least 65 ms with an incoming gap below 65 ms and a queue wait of at least 20 ms. An isolated loading pause cannot trigger this rule. Known excluded or unmeasurable Windows modes are skipped. Each phase is scored separately after warmup.

The switch may briefly expose the source window. Windows scaling has different presentation timing and can feel worse for shooting. If that happens, stop with **F8**, choose **Observe**, turn **Eco Guard** off and restart Eco. Glide only tries the switch once per activation. Starting scaling while the built-in recorder is running keeps the selected mode fixed for comparison.

## Modes

On an integrated GPU with Auto, Eco Guard and a fixed window size, a game already covering its monitor exactly can use Display directly from the Eco or Display preset. Glide avoids another capture surface, leaves the display timing and window position alone and keeps learning. This respects blocked and unmeasurable Display profiles. `NativePassthrough=1` records this path. If the game leaves fullscreen, press F8 again once it settles. This does not guarantee Windows selected independent flip.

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

### Window size checks

On integrated GPUs with Auto, Eco Guard and Display selected, F8 checks the window before choosing a learning profile. Both Uncharted campaigns can recover a shortened 1280×636 or 1280×695 client or a desktop-sized window. If the saved settings are already wrong, the recognized 1280×636, 1280×695 and 1920×1171 configurations require a 1280×720 windowed 16:9 backup in `screeninfo.cfg.glide-original`. Glide waits for the corrected size to settle and skips maximized, minimized, borderless and benchmark windows. It leaves render scale alone. The game itself may save its new window size.

For exact Display mode switches, Glide checks both the size and position of the game picture during the first two seconds. It recalculates borders and retries at most twice. If the game still rejects the fit after both retries, Glide exits scaling and attempts to restore the desktop and window. Later manual changes are recorded and excluded from scoring. The session log includes `DisplayStartClient` (after any preflight repair), `DisplayLastClient`, `DisplayCorrections`, `DisplaySizeMismatch`, `DisplayOffsetMismatch` and `DisplayRestoreVerified`. Client size measures the game window's drawing area. The game's internal render resolution can differ.

For a one-time repair while the game is paused and Glide scaling is off, run `bin\Glide.exe --repair-window "D:\Games\Uncharted\tll.exe"` with the real executable path. This requires a single matching window on a desktop larger than 1280×720. It checks the same settings and exits with code 0 only when the client measures 1280×720. It does not switch monitor modes or edit game files.

Auto may remember a GPU warning after 10–19 valid Display readings with a complete heavy scene and no invalid readings. This can keep the next run on Display and start dynamic pacing at 30. Short runs cannot change a mode's score or clear an existing warning. Check `ShortGpuWarningSaved` and `ScoreSaved` separately from `RatesSaved`.

### One-launch render test

With the game closed, select `u4.exe` in Glide. **Shift-click Launch game** and confirm the one-time 70% test. Press **F8** as usual and replay a section you know. A normal launch leaves the scale alone. The test supports the observed 80% SDR configuration with FSR 2 and DLSS off. At 1280×720 the expected internal size changes from 1024×576 to 896×504. That is 23.4% fewer internal pixels. Fine details can soften. This does not predict a specific FPS increase or latency change.

Glide saves `screeninfo.cfg.glide-trial80` alongside the game settings, edits only the three scale fields and waits for the game process to exit before restoring them. Use the normal launcher if the game requires a store client. A failed launch triggers restoration. If interrupted, close Uncharted and Shift-click Launch game again to recover. The helper refuses to overwrite unexpected scale values. Keep the backup until you have confirmed the in-game settings.

The two campaigns share their settings file. Glide now uses separate score histories for known 70% and 80% scales and carries forward explicit exclusions from the old untagged profile. It checks the settings timestamp every five seconds while learning and rereads the file on change and at stop. A detected change or loss of a known scale keeps the diagnostic log but excludes the run from learning. Compare `ConfiguredRenderPercent` at F8 with `FinalRenderPercent` and `RenderScaleChangedOrUnverified` at stop. Zero percent means unknown. These values describe saved settings and cannot verify live rendering. F8 never edits this file.

`GameVolumeFreeMiBAtStart` and `DefaultShaderVolumeFreeMiBAtStart` record space available on the game and default shader cache volumes at activation. A value of -1 means unavailable. Custom cache locations are not detected. Glide never deletes shaders.

### Graphics quality

With the game closed, use the following commands from the Glide folder. Replace the example path with the directory containing u4.exe. The first command applies a custom profile with lower texture, shadow, reflection and ambient occlusion settings. The second command undoes it. These are alternatives.

~~~powershell
.\bin\Uncharted.ps1 -GameFolder 'D:\Games\Uncharted' -Action Apply
.\bin\Uncharted.ps1 -GameFolder 'D:\Games\Uncharted' -Action Restore
~~~

This opt-in script backs up the original screeninfo.cfg alongside it as screeninfo.cfg.glide-original. Restore changes only the graphics preset and five quality fields, preserving later changes to brightness, resolution, render scale and other preferences. It refuses missing or duplicate entries and does not edit save files. The integer settings are version-dependent. Confirm the values in the Graphics menu after launch. Lower quality can make textures softer. No driver, power-plan or registry changes are needed for this profile.

### Uncharted 4 frame pacing

Close the game before using either command. **Pace30** changes only the native `FPSLimit` switch to 1 and saves the original in `screeninfo.cfg.glide-pacing`. **RestorePacing** restores that switch alone. Check the game's 30 FPS option if your build uses different settings.

~~~powershell
.\bin\Uncharted.ps1 -GameFolder 'D:\Games\Uncharted' -Action Pace30
.\bin\Uncharted.ps1 -GameFolder 'D:\Games\Uncharted' -Action RestorePacing
~~~

In Display mode, when Uncharted 4 has both the limiter and V-Sync enabled, Glide checks for a compatible refresh rate divisible by 30. For example, 120 Hz gives four refresh intervals per 30 FPS frame. Glide keeps the same resolution and color depth, checks driver support and tries to restore the original display on exit. It won't drop below 90 Hz to find a match. The cap limits peaks and cannot raise a slow scene to 30 FPS. This mode uses a separate learning history and avoids adding untested capture work. The game setting persists when Glide is closed.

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
- **last-stalls.csv** stores gaps of 65 ms or more throughout the session. Glide writes batches roughly every 15 seconds and on stop. A crash can lose recent rows. Check StallLogError for missed writes.
- **last-rates.csv** contains every sampled interval on normal completion with learning enabled. Check RatesSaved before associating this file with a run. ProcessCounterAvailable only describes the initial API query. ProcessSamples counts advancing readings. Final summary rates average sampled intervals after warmup. Below90PercentTarget and LongestLowSampleRun track low samples and the longest consecutive stretch. The score penalizes the third and later consecutive samples below 90% of target. ConfiguredSyncCap records the detected game setting and DisplayModeHz records the requested display mode after a successful switch.
- **sessions/** retains completed diagnostics by local profile and start time. Auto recovery can produce two folders. Guard handoffs share a folder with separate mode IDs and AfterSwitch fields. These local files contain no screenshots or input events. They accumulate until you remove them.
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

Recordings started from Glide match the selected executable path and filter by process ID. Display, Windows and control runs record only that game PID. Capture runs also filter the scaler by PID. `Game3DPercent` reports the average of the game's busiest 3D engine at each sample. `System3DPercent` includes other processes. `PresentP95Ms` is the 95th percentile submission interval. `Slowest1PctFPS` converts the mean of the longest 1% of valid submission intervals to FPS, rounding the sample count up. It requires at least 100 intervals. A blank means unavailable.

## Build and test

For an offline policy and storage check without opening the game or switching the display, run `Start-Process .\bin\Glide.exe -ArgumentList '--test-learning' -WindowStyle Hidden -Wait -PassThru` in PowerShell and check for exit code 0. The tests use an isolated directory and never benchmark gameplay.

Use Visual Studio 2022 Build Tools with x64 MSVC and PowerShell. Run `./build.ps1` to fetch pinned Windows SDK NuGet packages and PresentMon 2.6.1 on first build. Run `./test.ps1` on an unlocked desktop for visible output, click-through and shader smoke tests. Display switching is excluded. Use `./test.ps1 -Soak` to exercise repeated capture-pool resizing and deliberate pauses in the test panel. This also runs a Windows-to-Eco recovery test with the process counter disabled. Diagnostics stay separate under bin/runs/self-test and bin/runs/rescue-test. This tests the scaler and does not measure game performance. Run `./package.ps1` for a portable archive.

## Design references

- [Microsoft DXGI flip model and DirectFlip conditions](https://learn.microsoft.com/en-us/windows/win32/direct3ddxgi/for-best-performance--use-dxgi-flip-model)
- [Microsoft on page input, mapped files and memory pressure](https://learn.microsoft.com/en-us/troubleshoot/windows-client/performance/how-to-determine-the-appropriate-page-file-size-for-64-bit-versions-of-windows)
- [AMD guidance on the input rates needed for frame generation](https://gpuopen.com/fidelityfx-super-resolution-3/)

- [AMD FidelityFX Super Resolution 1.0](https://gpuopen.com/manuals/fidelityfx_sdk/techniques/super-resolution-1/)
- [Magpie](https://github.com/Blinue/Magpie)
- [Windows DirectComposition](https://learn.microsoft.com/en-us/windows/win32/directcomp/directcomposition-portal)
- [Intel PresentMon](https://github.com/GameTechDev/PresentMon/blob/v2.6.1/README-ConsoleApplication.md)
