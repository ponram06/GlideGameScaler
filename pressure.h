#pragma once

// Evaluate once per telemetry interval, outside the capture loop. One slow
// load, a busy GPU alone, or an old GPU reading must not change modes.
struct EcoPressure
{
    enum Reason { None, LowMemory, Backlog, Test, Recurring };
    unsigned low = 0, blocked = 0;
    unsigned window[12]{}, index = 0, filled = 0;
    // Detect recurring output-side gaps under pressure even when every
    // individual wait is below the emergency 65 ms threshold.
    constexpr bool recurring(unsigned queued, int load, unsigned long long age, bool slow)
    {
        window[index] = load >= 95 && age <= 4500 && slow ? queued : 0;
        index = (index + 1) % 12;
        if (filled < 12) ++filled;
        unsigned total = 0, affected = 0;
        for (auto n : window)
        {
            total += n;
            affected += n > 0;
        }
        return filled == 12 && total >= 5 && affected >= 3 && slow && load >= 95 && age <= 4500;
    }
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
        return r == LowMemory ? "low memory" : r == Backlog ? "output queue" : r == Test ? "test" :
               r == Recurring ? "recurring output gaps" : "none";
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
