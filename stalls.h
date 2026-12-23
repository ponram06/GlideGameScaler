#pragma once
#include <array>
#include <memory>
#include <psapi.h>
#include "pressure.h"

// The worker records timestamps only. The sampler handles process counters
// and checkpoints. A second snapshot can never overwrite a newer final one.
struct StallLog
{
    struct Gap
    {
        SYSTEMTIME time;
        double elapsed, capture, worker, queue, present;
        int gpuPercent, cpuPercent, freeMB, dropped;
        int commitMB, readMBps, workingMB, gpuAgeMs;
    };
    vector<Gap> pending;
    tune::Pace pace;
    fs::path archive;
    bool logError = false;
    unsigned logged = 0;
    mutex events, writer;
    unsigned count = 0;
    double start = 0, lastCapture = 0, lastSubmit = 0, queueWait = 0, presentTime = 0;
    int lastSkipped = 0;
    fs::path directory;
    ScaleMode mode{};
    winrt::handle process;
    Training training;
    DWORD pid = 0;
    atomic<int> displayRate{};
    atomic<int> displayStartW{}, displayStartH{}, displayLastW{}, displayLastH{};
    atomic<unsigned> displayCorrections{};
    atomic<bool> displayMismatch{}, displayOffset{}, displayRestored{};
    atomic<int> readRate{-1}, workingSet{-1};
    // Aggregate whole-session samples even in capture-free Display mode.
    atomic<int> minAvailable{-1}, peakReads{-1}, onBattery{-1}, samples{}, saturated{}, powerChanges{};
    atomic<bool> critical{};
    EcoPressure pressure;
    bool guard = false;
    int windowsRuns = 0;
    double windowsMean = 0;
    atomic<unsigned> longWaits{};
    atomic<EcoPressure::Reason> requested{EcoPressure::None};
    atomic<ULONGLONG> captureMs{};
    atomic<int> glideResident{-1}, glideLocal{-1}, glideShared{-1};
    atomic<int> captureResident{-1}, captureLocal{-1}, captureShared{-1};
    Ptr<IDXGIAdapter3> adapter;
    ULONGLONG openedTick = 0;
    bool slowGpuPoll = false, finished = false;
    GameGpuMeter meter;
    long long gameFreeMiB = -1, shaderFreeMiB = -1;
    atomic<unsigned> directGpuSamples{};
    atomic<size_t> counterBytesReleased{};
    unsigned busyPolls = 0; // owned by telemetry thread
    ULONGLONG lastFootprint = 0;
    bool needFootprint(ULONGLONG now)
    {
        // Display creates no capture surfaces. Only its periodic report
        // consumes these self-memory counters, never the pacing controller.
        if (mode == ScaleMode::Display && !benchmark && lastFootprint &&
            now - lastFootprint < (training.busyScene || reclaiming ? 60000u : 15000u)) return false;
        lastFootprint = now;
        return true;
    }
    unsigned gpuInterval() const
    {
        return mode == ScaleMode::Display && busyPolls >= 3 ? 5900 : 2900;
    }
    ULONGLONG prevBytes = 0, prevTick = 0, lastWrite = 0;
    unsigned pressureSeconds = 0;
    ReclaimGuard reclaim;
    atomic<unsigned> reclaimIntervals{};
    atomic<unsigned> pageWarnings{}, delayedReports{};
    atomic<ULONGLONG> quietUntil{};
    atomic<bool> reclaiming{}, lowerMemoryPriority{};
    bool benchmark = false;
    bool tightStart = false, heapCleaned = false, pressureOverride = false;
    SYSTEMTIME opened{};

    void attachGame(HWND game, bool wantCounter)
    {
        GetWindowThreadProcessId(game, &pid);
        if (pid && wantCounter)
            process.attach(OpenProcess(PROCESS_QUERY_INFORMATION | SYNCHRONIZE, FALSE, pid));
        if (pid && !process)
            process.attach(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, pid));
    }

    void open(const fs::path &dir, ScaleMode selected, bool resize, bool protect, IDXGIAdapter3 *gpuAdapter)
    {
        GetLocalTime(&opened);
        openedTick = GetTickCount64();
        const auto &windows = training.bandit.modes[int(ScaleMode::Windows)];
        windowsRuns = windows.runs;
        windowsMean = windows.mean;
        guard = protect && !windows.blocked && !windows.noSignal &&
                (selected == ScaleMode::Eco || (training.policy == 2 && selected == ScaleMode::FastSharp));
        if (gpuAdapter)
            adapter.copy_from(gpuAdapter);
        directory = dir;
        if (selected != ScaleMode::Display) pending.reserve(512);
        if (!dir.empty())
        {
            wchar_t name[96]{};
            swprintf_s(name, L"%04u%02u%02u-%02u%02u%02u-%03u-%lu", unsigned(opened.wYear),
                       unsigned(opened.wMonth), unsigned(opened.wDay), unsigned(opened.wHour),
                       unsigned(opened.wMinute), unsigned(opened.wSecond), unsigned(opened.wMilliseconds), pid);
            archive = dir / L"sessions" / (training.enabled ? training.file.stem() : fs::path(L"manual")) / name;
        }
        mode = selected;
        slowGpuPoll = mode == ScaleMode::Display || (mode == ScaleMode::Eco && !resize);
    }

    // Only called by the telemetry thread. Brief dips do not stop scaling.
    void samplePressure(int gameGpu, PageTraffic traffic = {}, bool directGpu = false)
    {
        const auto now = GetTickCount64();
        if (gameGpu >= 0) busyPolls = gameGpu >= 95 ? min(3u, busyPolls + 1) : 0;
        const int physical = availableMB.load(), commit = commitHeadroom.load();
        int freshReads = -1;
        if (process)
        {
            IO_COUNTERS io{};
            if (GetProcessIoCounters(process.get(), &io))
            {
                if (prevTick && now > prevTick && now - prevTick <= 2500 && io.ReadTransferCount >= prevBytes)
                    freshReads = int((io.ReadTransferCount - prevBytes) * 1000.0 / ((now - prevTick) * 1048576.0));
                prevTick = now;
                prevBytes = io.ReadTransferCount;
            }
        }
        readRate = freshReads;
        const bool limited = reclaim.update(physical, traffic, freshReads);
        reclaiming = limited;
        if (limited) ++reclaimIntervals;
        if (mode == ScaleMode::Display && !benchmark)
        {
            const bool early = Workload::warn(training.pageCut, physical, traffic);
            if (early) ++pageWarnings;
            if (early || now < training.pauseUntil.load() ||
                ReclaimGuard::pressureNow(physical,traffic) || ReclaimGuard::streaming(freshReads,traffic))
                quietUntil = now + 2200;
        }
        const bool footprint = now >= quietUntil.load() && needFootprint(now);
        if (footprint)
        {
            PROCESS_MEMORY_COUNTERS self{};
            if (K32GetProcessMemoryInfo(GetCurrentProcess(), &self, sizeof(self)))
                glideResident = int(self.WorkingSetSize >> 20);
            if (adapter)
            {
                auto usage = [&](DXGI_MEMORY_SEGMENT_GROUP group) {
                    DXGI_QUERY_VIDEO_MEMORY_INFO info{};
                    return SUCCEEDED(adapter->QueryVideoMemoryInfo(0, group, &info)) ? int(info.CurrentUsage >> 20) : -1;
                };
                glideLocal = usage(DXGI_MEMORY_SEGMENT_GROUP_LOCAL);
                glideShared = usage(DXGI_MEMORY_SEGMENT_GROUP_NON_LOCAL);
            }
        }
        if (mode == ScaleMode::Eco && frames > 0 && !captureMs.load())
        {
            captureResident = glideResident.load();
            captureLocal = glideLocal.load();
            captureShared = glideShared.load();
        }
        if (process && footprint)
        {
            PROCESS_MEMORY_COUNTERS mem{};
            if (K32GetProcessMemoryInfo(process.get(), &mem, sizeof(mem)))
                workingSet = int(mem.WorkingSetSize >> 20);
        }
        if (physical >= 0 && (minAvailable < 0 || physical < minAvailable))
            minAvailable = physical;
        peakReads = max(peakReads.load(), readRate.load());
        SYSTEM_POWER_STATUS power{};
        if (GetSystemPowerStatus(&power) && power.ACLineStatus <= 1)
        {
            int battery = power.ACLineStatus == 0;
            const int previous = onBattery.exchange(battery);
            if (previous >= 0 && previous != battery)
                ++powerChanges;
        }
        if (gpu >= 0)
        {
            ++samples;
            if (gpu >= 95)
                ++saturated;
        }
        tune::Pace interval;
        {
            lock_guard<mutex> lock(events);
            interval = pace;
            pace = {};
        }
        training.poll(process.get(), gpu.load(), physical, readRate.load(), onBattery.load(),
                      captureMs.load() != 0, unsigned(frames.load()), interval, gameGpu, traffic, limited, directGpu);
        const bool danger = (physical >= 0 && physical < 320) || (commit >= 0 && commit < 512);
        pressureSeconds = danger ? pressureSeconds + 1 : 0;
        if (pressureSeconds >= 3)
            critical = true;
        if (guard && requested == EcoPressure::None)
        {
            auto age = now - lastGpuSample.load();
            auto reason = pressure.update(physical, commit, gpu.load(), age, longWaits.exchange(0));
            const int rate = training.rateTenths.load();
            const bool slow = rate > 0 && rate < training.target * 9.6;
            if (reason == EcoPressure::None && training.policy == 2 && now - openedTick >= 5000 &&
                pressure.recurring(interval.queued, gpu.load(), age, slow) && now - openedTick >= 30000 &&
                (!windowsRuns || windowsMean > double(rate) / (10 * training.target)))
                reason = EcoPressure::Recurring;
            if (reason != EcoPressure::None)
                requested = reason;
        }
    }

    void submitted(double capture, double now, int discarded)
    {
        if (guard && queueWait >= 65)
            ++longWaits;
        if (!start)
            start = now;
        const double incoming = lastCapture > 0 && capture > lastCapture ? capture - lastCapture : 0;
        const double gap = lastSubmit > 0 ? now - lastSubmit : 0;
        if (gap >= 65 || incoming >= 65 || queueWait >= 65 || presentTime >= 65)
        {
            SYSTEMTIME time{};
            GetLocalTime(&time);
            const auto sampled = lastGpuSample.load();
            int age = sampled ? int(GetTickCount64() - sampled) : -1;
            lock_guard<mutex> lock(events);
            pace.observe(incoming, gap, queueWait);
            ++count;
            if (!directory.empty() && pending.size() < 4096)
                pending.push_back({time, now - start, incoming, gap, queueWait, presentTime, gpu.load(),
                                   cpu.load(), availableMB.load(), discarded - lastSkipped, commitHeadroom.load(),
                                   readRate.load(), workingSet.load(), age});
        }
        lastSubmit = now;
        lastCapture = capture;
        lastSkipped = discarded;
        queueWait = presentTime = 0;
    }

    static void stamp(ostream &out, const SYSTEMTIME &t)
    {
        char date[48];
        sprintf_s(date, "%04d-%02d-%02d %02d:%02d:%02d.%03d", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond,
                  t.wMilliseconds);
        out << date;
    }

    void checkpoint(const char *reason = nullptr, HRESULT failure = S_OK) noexcept
    {
        if (directory.empty())
            return;
        try
        {
            lock_guard<mutex> serial(writer);
            const auto tick = GetTickCount64();
            // Display has no capture events to drain. Defer optional periodic
            // disk writes during reclamation, but always save the final report.
            const bool defer = mode == ScaleMode::Display && !benchmark && (reclaiming || training.busyScene);
            if (finished || (!reason && lastWrite && tick - lastWrite < (defer ? 45000u : 15000u)))
                return;
            if (!reason && lastWrite && tick < quietUntil.load() && tick - lastWrite < 60000u)
            {
                ++delayedReports;
                return;
            }
            if (reason)
                finished = true;
            unsigned total;
            vector<Gap> snapshot;
            if (mode != ScaleMode::Display) snapshot.reserve(512);
            {
                lock_guard<mutex> lock(events);
                total = count;
                pending.swap(snapshot);
            }
            if (!lastWrite || !snapshot.empty())
            {
                ofstream log(directory / L"last-stalls.csv", lastWrite ? ios::app : ios::trunc);
                if (!lastWrite) log << "ModeId,ElapsedMs,CaptureGapMs,SubmitGapMs,QueueWaitMs,PresentCallMs,Gpu3DPercent,CpuPercent,"
                       "AvailableMB,StaleDiscarded,CommitHeadroomMB,GameReadMBps,GameWorkingSetMB,GpuSampleAgeMs,"
                       "LocalTime,SessionStart\n";
                log << fixed << setprecision(2);
                for (const auto &s : snapshot)
                {
                    log << int(mode) << ',' << s.elapsed << ',' << s.capture << ',' << s.worker << ',' << s.queue << ','
                        << s.present << ',' << s.gpuPercent << ',' << s.cpuPercent << ',' << s.freeMB << ','
                        << s.dropped << ',' << s.commitMB << ',' << s.readMBps << ',' << s.workingMB << ','
                        << s.gpuAgeMs << ',';
                    stamp(log, s.time);
                    log << ',';
                    stamp(log, opened);
                    log << '\n';
                }
                log.close();
                if (!log) logError = true;
                else logged += unsigned(snapshot.size());
            }
            SYSTEMTIME now{};
            GetLocalTime(&now);
            const auto tmp = directory / L"last-session.tmp";
            ofstream status(tmp, ios::trunc);
            status << "Started=";
            stamp(status, opened);
            status << "\nUpdated=";
            stamp(status, now);
            status << "\nGamePID=" << pid << "\nModeId=" << int(mode) << "\nEvents=" << total
                   << "\nSourceFrames=" << frames.load() << "\nStaleDropped=" << skipped.load()
                   << "\nAvailableMB=" << availableMB.load() << "\nCommitHeadroomMB=" << commitHeadroom.load()
                   << "\nMinAvailableMiB=" << minAvailable.load() << "\nPeakGameReadMiBps=" << peakReads.load()
                   << "\nOnBattery=" << onBattery.load() << "\nPowerChanges=" << powerChanges.load()
                   << "\nGpuSamples=" << samples.load() << "\nGpuAtLeast95Samples=" << saturated.load()
                   << "\nDirectGpuSamples=" << directGpuSamples.load()
                   << "\nProcessCounterAvailable=" << int(training.counterReady)
                   << "\nProcessSamples=" << training.processSamples.load()
                   << "\nLastProcessRateTenths=" << training.processTenths.load()
                   << "\nLastCaptureRateTenths=" << training.captureTenths.load()
                   << "\nLastEffectiveRateTenths=" << training.rateTenths.load()
                   << "\nStallLogError=" << int(logError || logged != total)
                   << "\nSessionDurationMs=" << (tick - openedTick)
                   << "\nConfiguredSyncCap=" << training.syncedLimit
                   << "\nConfiguredRenderPercent=" << training.renderPercent
                   << "\nGameVolumeFreeMiBAtStart=" << gameFreeMiB
                   << "\nDefaultShaderVolumeFreeMiBAtStart=" << shaderFreeMiB
                   << "\nDynamicRequested=" << int(training.limitPid != 0)
                   << "\nDisplayModeHz=" << displayRate.load()
                   << "\nNativePassthrough=" << int(training.alreadyFull)
                   << "\nDisplayStartClient=" << displayStartW.load() << 'x' << displayStartH.load()
                   << "\nDisplayLastClient=" << displayLastW.load() << 'x' << displayLastH.load()
                   << "\nDisplayCorrections=" << displayCorrections.load()
                   << "\nDisplaySizeMismatch=" << int(displayMismatch.load())
                   << "\nDisplayOffsetMismatch=" << int(displayOffset.load())
                   << "\nDisplayRestoreVerified=" << int(displayRestored.load())
                   << "\nGlideWorkingSetMiB=" << glideResident.load()
                   << "\nGlideGpuLocalMiB=" << glideLocal.load() << "\nGlideGpuNonLocalMiB=" << glideShared.load()
                   << "\nEcoWorkingSetMiB=" << captureResident.load()
                   << "\nEcoGpuLocalMiB=" << captureLocal.load() << "\nEcoGpuNonLocalMiB=" << captureShared.load()
                   << "\nMemoryTightAtStart=" << tightStart << "\nHeapOptimizeSucceeded=" << heapCleaned
                   << "\nPressureModeOverride=" << pressureOverride
                   << "\nGlideMemoryPriorityLowered=" << lowerMemoryPriority.load()
                   << "\nReclaimIntervals=" << reclaimIntervals.load()
                   << "\nPriorWorkloadRuns=" << training.priorRuns
                   << "\nPriorGpuSaturated=" << training.priorSaturated
                   << "\nLearnedPageThreshold=" << training.pageCut.load()
                   << "\nLiveThresholdUpdates=" << training.refits.load()
                   << "\nCounterBufferBytesReleased=" << counterBytesReleased.load()
                   << "\nPageWarnings=" << pageWarnings.load()
                   << "\nDeferredCheckpointPolls=" << delayedReports.load()
                   << "\nFallback=" << (captureMs.load() ? EcoPressure::name(requested.load()) : "none")
                   << "\nCapturePhaseMs=" << captureMs.load()
                   << "\nEnd=" << (reason ? reason : "active");
            if (reason && training.enabled)
            {
                auto writePhase = [&](const char *prefix, const Training::Phase &p) {
                    status << fixed << setprecision(2)
                           << '\n' << prefix << "CaptureFallbackSamples=" << p.fallback
                           << '\n' << prefix << "SubmitGaps65=" << p.score.gaps
                           << '\n' << prefix << "Below90PercentTarget=" << p.score.lowSamples
                           << '\n' << prefix << "LongestLowSampleRun=" << p.score.longestLow
                           << '\n' << prefix << "QueueGaps=" << p.score.queued;
                    if (p.processCount)
                        status << '\n' << prefix << "ProcessFPS=" << p.processTotal / p.processCount;
                    if (p.captureCount)
                        status << '\n' << prefix << "CaptureFPS=" << p.captureTotal / p.captureCount;
                    if (p.score.count)
                        status << '\n' << prefix << "EffectiveFPS=" << p.score.total / p.score.count;
                };
                writePhase("", training.primary);
                if (!training.renderFile.empty())
                    status << "\nFinalRenderPercent=" << training.lastRenderPercent
                           << "\nRenderScaleChangedOrUnverified=" << training.renderChanged;
                status << "\nWorkloadSaved=" << training.workloadSaved;
                status << "\nPowerTransitionDips=" << training.powerDips;
                if (training.limitPid)
                {
                    const auto &p = training.pacing;
                    status << "\nRTSSProfileSamples=" << training.limitedSamples
                           << "\nLimiterStandbySamples=" << training.standbySamples
                           << "\nLimiterHeavyReleases=" << p.releases
                           << "\nProbeBackoff=" << p.backoff
                           << "\nPairedBudgetSamples=" << p.budget.intervals
                           << "\nGpuOver30Budget=" << p.budget.slow
                           << "\nHeavyBudgetSamples=" << p.budget.heavy
                           << "\nHeavyOver30Budget=" << p.budget.heavySlow
                           << "\nGpuTrialDeferralSamples=" << p.deferredTrials
                           << "\nGpuEarlyReturnsTo30=" << p.earlyReturns;
                    if (p.budget.heavy)
                        status << fixed << setprecision(2) << "\nHeavyBusyMsPerSubmission="
                               << p.budget.heavyTotalMs / p.budget.heavy;
                }
                if (mode == ScaleMode::Display)
                {
                    const auto &d = training.drops;
                    const auto &p = training.pauses;
                    status << "\nGameCounterPolls=" << p.polls << "\nGameCounterWatchStopped=" << p.disabled
                           << "\nGameCounterProgressSeen=" << p.seenAdvance;
                    if (p.seenAdvance)
                        status << "\nGameCounterPauses125=" << p.pauses << "\nGameCounterPauses500=" << p.severe
                               << "\nLongestCounterPauseMs=" << unsigned(p.worst);
                    status << "\nSharpDrops=" << d.drops
                           << "\nDropsWithGpu95=" << d.saturated
                           << "\nDropsWithPagePressure=" << d.pressured
                           << "\nDropsWithStreaming=" << d.streaming;
                    if (d.heavyCount) status << fixed << setprecision(2) << "\nHeavyProcessFPS="
                                             << d.heavyTotal / d.heavyCount;
                    status << "\nGameGpuPolls=" << training.directLoad.polls
                           << "\nGameGpuSaturated=" << training.directLoad.saturated
                           << "\nGameGpuSlow=" << training.directLoad.slow
                           << "\nGameGpuHeavyScenes=" << training.directLoad.scenes
                           << "\nGameGpuLimited=" << training.directLoad.constrained();
                }
                if (captureMs) writePhase("AfterSwitch", training.after);
                status << "\nRatesSaved=" << int(training.ratesSaved)
                       << "\nScoreSaved=" << int(training.scoreSaved)
                       << "\nShortGpuWarningSaved=" << int(training.shortWarningSaved);
            }
            if (FAILED(failure))
                status << "\nHRESULT=0x" << hex << DWORD(failure) << dec;
            DWORD code = 0;
            if (process && WaitForSingleObject(process.get(), 0) == WAIT_OBJECT_0 &&
                GetExitCodeProcess(process.get(), &code))
                status << "\nGameExitCode=0x" << hex << code;
            else
                status << "\nGameExitCode=unobserved";
            status << '\n';
            status.close();
            if (status)
                MoveFileExW(tmp.c_str(), (directory / L"last-session.txt").c_str(), MOVEFILE_REPLACE_EXISTING);
            if (reason)
            {
                error_code ec;
                if (fs::create_directories(archive, ec))
                    for (const auto *name : {L"last-session.txt", L"last-stalls.csv", L"last-rates.csv"})
                    {
                        if (wcscmp(name, L"last-rates.csv") == 0 && !training.ratesSaved) continue;
                        fs::copy_file(directory / name, archive / name, ec);
                    }
            }
            lastWrite = tick;
        }
        catch (...)
        {
        } // An unwritable diagnostics folder must not end gameplay.
    }
};
atomic<shared_ptr<StallLog>> monitored;
