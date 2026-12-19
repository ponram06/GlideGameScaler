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
    std::array<Gap, 256> ring{};
    mutex events, writer;
    unsigned count = 0, written = 0;
    double start = 0, lastCapture = 0, lastSubmit = 0, queueWait = 0, presentTime = 0;
    int lastSkipped = 0;
    fs::path directory;
    ScaleMode mode{};
    winrt::handle process;
    Training training;
    DWORD pid = 0;
    atomic<int> readRate{-1}, workingSet{-1};
    // Aggregate whole-session samples even in capture-free Display mode.
    atomic<int> minAvailable{-1}, peakReads{-1}, onBattery{-1}, samples{}, saturated{}, powerChanges{};
    atomic<bool> critical{};
    EcoPressure pressure;
    bool guard = false;
    atomic<unsigned> longWaits{};
    atomic<EcoPressure::Reason> requested{EcoPressure::None};
    atomic<ULONGLONG> captureMs{};
    atomic<int> glideResident{-1}, glideLocal{-1}, glideShared{-1};
    atomic<int> captureResident{-1}, captureLocal{-1}, captureShared{-1};
    Ptr<IDXGIAdapter3> adapter;
    ULONGLONG openedTick = 0;
    bool slowGpuPoll = false, finished = false;
    ULONGLONG prevBytes = 0, prevTick = 0, lastWrite = 0;
    unsigned pressureSeconds = 0;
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
        guard = protect && selected == ScaleMode::Eco;
        if (gpuAdapter)
            adapter.copy_from(gpuAdapter);
        directory = dir;
        mode = selected;
        slowGpuPoll = mode == ScaleMode::Eco && !resize;
    }

    // Only called by the telemetry thread. Brief dips do not stop scaling.
    void samplePressure()
    {
        const auto now = GetTickCount64();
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
        if (mode == ScaleMode::Eco && frames > 0 && !captureMs.load())
        {
            captureResident = glideResident.load();
            captureLocal = glideLocal.load();
            captureShared = glideShared.load();
        }
        if (process)
        {
            IO_COUNTERS io{};
            if (GetProcessIoCounters(process.get(), &io))
            {
                if (prevTick && now > prevTick && io.ReadTransferCount >= prevBytes)
                    readRate = int((io.ReadTransferCount - prevBytes) * 1000.0 / ((now - prevTick) * 1048576.0));
                prevTick = now;
                prevBytes = io.ReadTransferCount;
            }
            PROCESS_MEMORY_COUNTERS mem{};
            if (K32GetProcessMemoryInfo(process.get(), &mem, sizeof(mem)))
                workingSet = int(mem.WorkingSetSize >> 20);
        }
        const int physical = availableMB.load(), commit = commitHeadroom.load();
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
        training.poll(process.get(), gpu.load(), physical, readRate.load(), onBattery.load(), captureMs.load() != 0);
        const bool danger = (physical >= 0 && physical < 320) || (commit >= 0 && commit < 512);
        pressureSeconds = danger ? pressureSeconds + 1 : 0;
        if (pressureSeconds >= 3)
            critical = true;
        if (guard && requested == EcoPressure::None)
        {
            auto age = now - lastGpuSample.load();
            auto reason = pressure.update(physical, commit, gpu.load(), age, longWaits.exchange(0));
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
            ring[count++ % ring.size()] = {time,
                                           now - start,
                                           incoming,
                                           gap,
                                           queueWait,
                                           presentTime,
                                           gpu.load(),
                                           cpu.load(),
                                           availableMB.load(),
                                           discarded - lastSkipped,
                                           commitHeadroom.load(),
                                           readRate.load(),
                                           workingSet.load(),
                                           age};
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
            if (finished || (!reason && lastWrite && tick - lastWrite < 15000))
                return;
            if (reason)
                finished = true;
            unsigned total;
            decltype(ring) snapshot;
            {
                lock_guard<mutex> lock(events);
                total = count;
                if (total != written)
                    snapshot = ring;
            }
            if (total != written)
            {
                const auto tmp = directory / L"last-stalls.tmp";
                ofstream log(tmp, ios::trunc);
                log << "ModeId,ElapsedMs,CaptureGapMs,SubmitGapMs,QueueWaitMs,PresentCallMs,Gpu3DPercent,CpuPercent,"
                       "AvailableMB,StaleDiscarded,CommitHeadroomMB,GameReadMBps,GameWorkingSetMB,GpuSampleAgeMs,"
                       "LocalTime,SessionStart\n";
                log << fixed << setprecision(2);
                for (unsigned i = total > snapshot.size() ? total - unsigned(snapshot.size()) : 0; i < total; ++i)
                {
                    const auto &s = snapshot[i % snapshot.size()];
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
                if (log &&
                    MoveFileExW(tmp.c_str(), (directory / L"last-stalls.csv").c_str(), MOVEFILE_REPLACE_EXISTING))
                    written = total;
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
                   << "\nProcessCounterAvailable=" << int(training.counterReady)
                   << "\nLastProcessRateTenths=" << training.rateTenths.load()
                   << "\nGlideWorkingSetMiB=" << glideResident.load()
                   << "\nGlideGpuLocalMiB=" << glideLocal.load() << "\nGlideGpuNonLocalMiB=" << glideShared.load()
                   << "\nEcoWorkingSetMiB=" << captureResident.load()
                   << "\nEcoGpuLocalMiB=" << captureLocal.load() << "\nEcoGpuNonLocalMiB=" << captureShared.load()
                   << "\nFallback=" << (captureMs.load() ? EcoPressure::name(requested.load()) : "none")
                   << "\nCapturePhaseMs=" << captureMs.load()
                   << "\nEnd=" << (reason ? reason : "active");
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
            lastWrite = tick;
        }
        catch (...)
        {
        } // An unwritable diagnostics folder must not end gameplay.
    }
};
atomic<shared_ptr<StallLog>> monitored;
