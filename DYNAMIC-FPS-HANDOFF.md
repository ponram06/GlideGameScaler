# Dynamic FPS handoff

Work in progress, based on main at 225825e. The shipped Glide app still uses
its previous F8 behavior. This branch does not enable dynamic limits yet.

## Current state

- On the test PC, RestorePacing changed Uncharted's FPSLimit from 1 to 0
  while the game was closed. VSync remained 1 and the render scale remained
  0.8. This local change is separate from the Git branch.
- dynamic.h defines a proposed 40 / 35 / 30 FPS controller and shared state.
  It lowers the target after sustained load and probes higher after recovery.
  A cap cannot raise a game running below 30 FPS.
- limiter.cpp builds a separate adapter for the installed RivaTuner Statistics
  Server (RTSS). bin/Dynamic.ps1 checks the RTSS signatures and requests
  elevation for GlideLimiter.exe. Keep Glide and games unelevated.
  build.ps1 and package.ps1 include the helper. No RTSS binaries are included.
- The D3D11 test (limiter_test.cpp) and adapter ran on Windows with RTSS
  7.3.5. The adapter connected, but the test recorded foreground 0 and
  applied 0 at every step, including requests for 40, 30 and 35. It exited
  with code 7. The foreground guard blocked the test. No gameplay FPS,
  latency, quality or stability improvements were verified.

## Next steps in order

1. Build limiter_test.cpp as bin/GlidePacingTest.exe with the build.ps1
   compiler environment, Windows subsystem and d3d11.lib and user32.lib.
   Start it with bin as the working directory. Pass its process ID to
   bin/Dynamic.ps1 -OwnerId. Have the test wait for focus with a timeout
   before sampling. Keep its window foreground for the 26-second sequence.
   Check limiter-test.log for actual submission rates within 2 FPS of each
   request and verify the original RTSS profile after release. Preserve the
   foreground guard. Test focus loss, manual profile edits, exit and crashes.
2. Test DynamicRate with sustained slowdowns, isolated stalls, missing
   counters and recovery. Check for oscillation when a cap hides headroom.
   Review elevated adapter security, failure recovery and profile cleanup
   before shipping. Do not override existing lower limits or game protections.
3. In glide.cpp create the owner mapping, start the optional helper once
   per session, check its heartbeat and pass only the identified game PID
   on F8. Skip benchmarks, existing native caps and unsupported games.
   In learn.h feed measured game submissions and GPU/queue data into
   DynamicRate, separate learning contexts, and release on stop or error.
   Show requested and applied limits separately in the UI and logs.
   Fall back to normal scaling when the adapter cannot run.
4. Rebuild, test and package. Compare identical gameplay with and without
   limiting at fixed visual settings, including a heavy scene and shooting.
   Record submitted and displayed FPS, long frame counts, frame time
   percentiles, GPU load and input latency if available. Check DX11 and DX12.
   No universal compatibility or latency guarantee is possible.
