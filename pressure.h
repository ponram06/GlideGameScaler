#pragma once

// Evaluate once per telemetry interval, outside the capture loop. One slow
// load, a busy GPU alone, or an old GPU reading must not change modes.
struct EcoPressure
{
    enum Reason { None, LowMemory, Backlog, Test };
    unsigned low = 0, blocked = 0;
    constexpr Reason update(int available, int commit, int gpuLoad, unsigned long long gpuAge, unsigned waits)
    {
        bool tight = (available >= 0 && available < 768) || (commit >= 0 && commit < 1024);
        bool saturated = gpuAge <= 4500 && gpuLoad >= 95 && waits >= 2;
        low = tight ? low + 1 : 0;
        blocked = saturated ? blocked + 1 : 0;
        if (low >= 3)
            return LowMemory;
        return blocked >= 3 ? Backlog : None;
    }
    static const char *name(Reason r)
    {
        return r == LowMemory ? "low memory" : r == Backlog ? "output queue" : r == Test ? "test" : "none";
    }
};

static_assert([] {
    EcoPressure p;
    // Reject stale counters, isolated stalls, and unknown memory values.
    for (int i = 0; i < 5; ++i)
        if (p.update(-1, -1, 100, 5000, 4) || p.update(1024, 4000, 100, 0, 1))
            return false;
    if (p.update(700, 4000, 100, 0, 3) || p.update(700, 4000, 100, 0, 2) ||
        p.update(1536, 4000, 40, 0, 0))
        return false;
    if (p.update(1536, 4000, 99, 0, 2) || p.update(1536, 4000, 99, 1000, 4) ||
        p.update(1536, 4000, 99, 2000, 3) != EcoPressure::Backlog)
        return false;
    return !p.update(750, 4000, 0, 0, 0) && !p.update(750, 4000, 0, 0, 0) &&
           p.update(750, 4000, 0, 0, 0) == EcoPressure::LowMemory;
}());
