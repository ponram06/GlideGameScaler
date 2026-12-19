#pragma once

// Only integer targets cross the process boundary. No paths or commands.
struct LimitState
{
    volatile LONG pid, target, applied, ready, heartbeat, error;
    static std::wstring name(DWORD id) { return L"Local\\GlidePacing-" + std::to_wstring(id); }
};

// Fast reduction, slow recovery. A cap hides headroom, so periodically
// probe one step higher even if measured GPU utilization is stuck at 100%.
struct DynamicRate
{
    int cap = 40, age = 0, weak = 0, stable = 0, missing = 0;
    int update(double fps, int gpu, unsigned delays)
    {
        ++age;
        if (!(fps > 0 && fps <= 300))
        {
            stable = weak = 0;
            if (++missing >= 5) cap = 40;
            return cap;
        }
        missing = 0;
        bool heavy = fps < cap - 3 || delays >= 2;
        weak = heavy ? weak + 1 : 0;
        stable = fps >= cap - 1.5 && !delays ? stable + 1 : 0;
        if (age >= 4 && weak >= 2 && cap > 30)
            cap = fps < 32 ? 30 : cap - 5;
        else if (cap < 40 && stable >= (gpu >= 0 && gpu < 90 ? 4 : 9) && age >= 6)
            cap += 5;
        else
            return cap;
        weak = stable = age = 0;
        return cap;
    }
};
