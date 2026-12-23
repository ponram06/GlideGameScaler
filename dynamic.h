#pragma once

// Only integer targets cross the process boundary. No paths or commands.
struct LimitState
{
    volatile LONG pid, target, applied, ready, heartbeat, error;
    static std::wstring name(DWORD id) { return L"Local\\GlidePacing-" + std::to_wstring(id); }
};

// Operate only on paired process submissions and 3D engine intervals.
// This estimates busy time per submission, not display time or input latency.
struct RenderBudget
{
    static constexpr double targetMs = 1000. / 30;
    static constexpr double trialMs = .95 * 1000. / 35;
    double costs[5]{};
    unsigned length = 0, cursor = 0, full = 0;
    unsigned intervals = 0, slow = 0, heavy = 0, heavySlow = 0;
    double heavyTotalMs = 0;
    void reset()
    {
        length = cursor = full = 0;
    }
    void sample(double fps, int gpu, bool paired, bool heavyScene)
    {
        if (!paired || gpu < 0 || gpu > 100 || !(fps > 0 && fps <= 300))
        {
            reset();
            return;
        }
        const double ms = 10. * gpu / fps;
        ++intervals;
        slow += ms > targetMs;
        if (heavyScene)
        {
            ++heavy;
            heavySlow += ms > targetMs;
            heavyTotalMs += ms;
        }
        // A sharp fall in GPU work can be a loading transition. Don't
        // mistake a partially idle interval for newly available capacity.
        if (length && ms < .75 * costs[(cursor+4)%5]) reset();
        costs[cursor] = ms;
        cursor = (cursor+1)%5;
        if (length < 5) ++length;
        full = gpu >= 97 && ms >= trialMs ? full + 1 : 0;
    }
    bool room() const
    {
        if (length != 5) return false;
        double sum = 0;
        for (double cost : costs) sum += cost;
        // Cheap earlier frames can hide a scene that is getting heavier.
        return sum <= 5 * trialMs && costs[(cursor+4)%5] <= trialMs &&
               costs[(cursor+3)%5] <= trialMs;
    }
};

// A capped game hides its headroom. Avoid probes while the GPU is full
// or the system is reclaiming pages. Missing frame counters release the profile.
struct DynamicRate
{
    int cap = 35, age = 0, weak = 0, stable = 0, missing = 0, backoff = 0;
    bool probing = false;
    bool protectGpu = false;
    bool standbyAllowed = false, standby = false;
    unsigned slowRun = 0, recovery = 0, releases = 0;
    void beginStandby()
    {
        standby = true;
        cap = stable = weak = age = 0;
        probing = false;
        recovery = slowRun = 0;
    }
    RenderBudget budget;
    unsigned deferredTrials = 0, earlyReturns = 0;
    void start(bool constrained)
    {
        if (constrained) cap = 30;
    }
    // Estimate the extra 3D time needed at 35, leaving existing background
    // work in place. Keep a small margin for sampling noise and scene changes.
    static bool canRaise(double fps, int game, int total)
    {
        if (game < 0) game = total;
        if (game < 0) return true; // slower, FPS-only path
        if (total < game) total = game;
        return fps > 0 && game <= 85 &&
               total + game * (fps < 35 ? (35 - fps) / fps : 0.) <= 98;
    }
    int update(double fps, int gpu, unsigned delays, bool reclaiming = false, int total = -1,
               bool powerTransition = false, bool aligned = false, bool heavyScene = false)
    {
        ++age;
        budget.sample(fps,gpu,aligned && !powerTransition,heavyScene);
        if (!(fps > 0 && fps <= 300))
        {
            slowRun = recovery = 0;
            stable = weak = 0;
            if (++missing >= 5)
            {
                cap = age = 0;
                probing = false;
            }
            return cap;
        }
        missing = 0;
        if (powerTransition)
        {
            slowRun = recovery = 0;
            // Don't reconfigure RTSS while the laptop changes power states.
            // Missing-counter release above still takes precedence.
            stable = weak = age = 0;
            probing = false;
            return cap;
        }
        // Do not keep applying an extra profile while the game runs well
        // below both ceilings. A zero target restores the user's RTSS limit.
        if (standby)
        {
            recovery = fps >= 28.5 ? recovery + 1 : 0;
            // A brief pan or transition can produce a few fast seconds.
            // Avoid a profile write unless recovery lasts or FPS exceeds 35.
            if (fps <= 35 && recovery < 5) return 0;
            standby = false;
            recovery = 0;
            weak = stable = age = 0;
            return cap = 30;
        }
        slowRun = standbyAllowed && aligned && cap == 30 && heavyScene &&
                  gpu >= 95 && gpu <= 100 && fps < 25 ? slowRun + 1 : 0;
        if (slowRun >= 15)
        {
            ++releases;
            beginStandby();
            return 0;
        }
        // A loading pause can end with just one or two submitted frames.
        // Do not rewrite the RTSS profile on that first partial interval.
        // A 30 FPS ceiling cannot help until the game gets close to it.
        if (!cap && fps < 28.5)
        {
            weak = stable = age = 0;
            return 0;
        }
        // At 30 ms per frame, 35 FPS needs 105% of this engine.
        const bool strained = aligned && cap == 35 && gpu >= 95 && gpu >= 3 * fps;
        const bool overBudget = strained && gpu > (100. / 30) * fps;
        // Paging is system-wide. Hold a proven 35 FPS while the game
        // actually delivers it, but still prohibit new probes under pressure.
        const bool holding = aligned && cap == 35 && fps >= 33.5 && !delays;
        bool heavy = fps < cap - 3 || delays >= 2 || (reclaiming && !holding) || strained;
        weak = heavy ? weak + 1 : 0;
        const bool room = canRaise(fps, gpu, total);
        stable = fps >= cap - 1.5 && !delays && !reclaiming && (cap == 35 || room) ? stable + 1 : 0;
        // At the bottom of a trial there is little benefit to waiting a
        // second time for saturation. Require a direct, paired reading.
        const bool reserve = protectGpu && aligned && cap == 35 &&
                             (budget.full >= 2 || (gpu >= 95 && gpu <= 100 && fps <= 31.5));
        if (!cap) cap = fps < 32 || reclaiming || !room || protectGpu ? 30 : 35;
        else if (cap == 35 && (reserve || overBudget || (age >= 3 && weak >= 2)))
        {
            if (reserve && !overBudget && !(age >= 3 && weak >= 2)) ++earlyReturns;
            if (probing && age <= 6 && backoff < 3) ++backoff;
            cap = 30;
            probing = false;
        }
        else if (cap == 30 && room && stable >= (gpu >= 0 ? 5 + backoff * 2 : (10 << backoff)))
        {
            if (protectGpu && !budget.room())
            {
                ++deferredTrials;
                return cap;
            }
            cap = 35;
            probing = true;
        }
        else
        {
            if (cap == 35 && stable >= 6) { probing = false; backoff = 0; }
            return cap;
        }
        weak = stable = age = 0;
        return cap;
    }
};
