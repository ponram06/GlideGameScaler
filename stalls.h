#pragma once
#include <array>

// The capture timestamps belong to Windows Graphics Capture. Neither they nor
// the return from Present describe photons on screen or a physical mouse event.
struct StallLog
{
    struct Gap
    {
        double elapsed, capture, worker, queue, present;
        int gpuPercent, cpuPercent, freeMB, dropped;
    };
    std::array<Gap, 256> ring{};
    unsigned count = 0;
    double start = 0, lastCapture = 0, lastSubmit = 0, queueWait = 0, presentTime = 0;
    int lastSkipped = 0;

    void submitted(double capture, double now, int discarded)
    {
        if (!start)
            start = now;
        double incoming = lastCapture > 0 && capture > lastCapture ? capture - lastCapture : 0;
        double gap = lastSubmit > 0 ? now - lastSubmit : 0;
        if (gap >= 100 || incoming >= 100 || queueWait >= 100 || presentTime >= 100)
        {
            ring[count++ % ring.size()] = {now - start, incoming,           gap,
                                           queueWait,   presentTime,        gpu.load(),
                                           cpu.load(),  availableMB.load(), discarded - lastSkipped};
        }
        lastSubmit = now;
        lastCapture = capture;
        lastSkipped = discarded;
        queueWait = presentTime = 0;
    }

    void save(const fs::path &directory, ScaleMode mode) const
    {
        if (!count || directory.empty())
            return;
        ofstream log(directory / L"last-stalls.csv", ios::trunc);
        log << "ModeId,ElapsedMs,CaptureGapMs,SubmitGapMs,QueueWaitMs,PresentCallMs,Gpu3DPercent,CpuPercent,"
               "AvailableMB,StaleDiscarded\n";
        log << fixed << setprecision(2);
        for (unsigned i = count > ring.size() ? count - unsigned(ring.size()) : 0; i < count; ++i)
        {
            const auto &s = ring[i % ring.size()];
            log << int(mode) << ',' << s.elapsed << ',' << s.capture << ',' << s.worker << ',' << s.queue << ','
                << s.present << ',' << s.gpuPercent << ',' << s.cpuPercent << ',' << s.freeMB << ',' << s.dropped
                << '\n';
        }
    }
};
