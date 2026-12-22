#pragma once

// Only integer targets cross the process boundary. No paths or commands.
struct LimitState
{
    volatile LONG pid, target, applied, ready, heartbeat, error;
    static std::wstring name(DWORD id) { return L"Local\\GlidePacing-" + std::to_wstring(id); }
};

// A capped game hides its headroom. Avoid probes while the GPU is full
// or the system is reclaiming pages. Missing frame counters release the profile.
struct DynamicRate
{
    int cap = 35, age = 0, weak = 0, stable = 0, missing = 0, backoff = 0;
    bool probing = false;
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
               bool powerTransition = false, bool aligned = false)
    {
        ++age;
        if (!(fps > 0 && fps <= 300))
        {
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
            // Don't reconfigure RTSS while the laptop changes power states.
            // Missing-counter release above still takes precedence.
            stable = weak = age = 0;
            probing = false;
            return cap;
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
        if (!cap) cap = fps < 32 || reclaiming || !room ? 30 : 35;
        else if (cap == 35 && (overBudget || (age >= 3 && weak >= 2)))
        {
            if (probing && age <= 6 && backoff < 3) ++backoff;
            cap = 30;
            probing = false;
        }
        else if (cap == 30 && room && stable >= (gpu >= 0 ? 5 + backoff * 2 : (10 << backoff)))
        {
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
