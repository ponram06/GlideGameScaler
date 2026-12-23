#pragma once
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>

namespace tune
{
// Display has no scaler presents. Observe the game's monotonically increasing
// Windows counter during existing window checks. These are lower bounds on
// time without new submissions, never physical frame times.
struct GamePauses
{
    uint32_t last = 0;
    double observed = -1, since = -1, worst = 0;
    unsigned polls = 0, pauses = 0, severe = 0, expensive = 0;
    bool advancing = false, seenAdvance = false, disabled = false;
    bool sample(double now, uint32_t value, double cost)
    {
        if (disabled) return false;
        ++polls;
        if (cost > .35 && ++expensive >= 3)
        {
            disabled = true;
            return false;
        }
        if (observed < 0 || now <= observed || now-observed > 100 || value < last)
        {
            advancing = false;
            since = now;
        }
        else if (value != last)
        {
            advancing = seenAdvance = true;
            since = now;
        }
        const double wait = now - since;
        if (advancing)
        {
            if (wait >= 125 && observed-since < 125) ++pauses;
            if (wait >= 500 && observed-since < 500) ++severe;
            worst = std::max(worst,wait);
        }
        observed = now;
        last = value;
        return advancing && wait >= 125;
    }
};

// Keep independent snapshots for game presents and successfully submitted
// source frames. Neither counter includes Glide-generated intermediates.
struct Counter
{
    uint64_t tick = 0;
    uint32_t frames = 0;
    double read(uint64_t now, uint32_t current)
    {
        const auto ms = now - tick;
        const auto delta = current - frames;
        const bool valid = tick && ms >= 700 && ms <= 1800 && current >= frames && delta <= ms;
        tick = now;
        frames = current;
        return valid ? 1000.0 * delta / ms : -1.0;
    }
};

struct Pace
{
    unsigned gaps = 0, queued = 0, severe = 0;
    void observe(double incoming, double submit, double wait)
    {
        // One event per source frame. Do not blame upstream stalls on the queue.
        gaps += submit >= 65;
        queued += submit >= 65 && incoming < 65 && wait >= 20;
        severe += submit >= 100;
    }
    double penalty() const
    {
        return std::min(.50, .10 * gaps + .07 * queued + .15 * severe);
    }
};

struct Reading
{
    double process, capture, effective;
    bool fallback;
};

inline Reading measure(double process, double capture, bool capturing)
{
    // A non-advancing process counter is not evidence of zero game FPS.
    // Capture throughput limits what the scaler can deliver even if the
    // process counter includes additional swap chains.
    if (!(process > 0 && process <= 1000)) process = -1;
    if (!capturing || !(capture >= 0 && capture <= 1000)) capture = -1;
    bool fallback = process < 0 && capture > 0;
    double rate = process;
    if (capturing && capture >= 0)
        rate = process < 0 ? capture : std::min(process, capture);
    return {process, capture, rate, fallback};
}

struct Score
{
    unsigned count = 0, dips = 0, idle = 0, zeroStreak = 0;
    unsigned gaps = 0, queued = 0;
    unsigned lowSamples = 0, lowRun = 0, longestLow = 0;
    double total = 0, utility = 0, last = -1;
    void add(double rate, int target, Pace pace = {})
    {
        if (rate < 0 || rate > 1000 || !std::isfinite(rate))
            return;
        zeroStreak = rate == 0 ? zeroStreak + 1 : 0;
        if (zeroStreak > 1)
        {
            ++idle;
            lowRun = 0;
            last = -1;
            return;
        }
        double fraction = std::min(1.0, rate / target);
        lowRun = fraction < .90 ? lowRun + 1 : 0;
        lowSamples += lowRun > 0;
        longestLow = std::max(longestLow, lowRun);
        const bool dip = last > 0 && rate < 0.65 * std::min(last, double(target));
        dips += dip;
        gaps += pace.gaps;
        queued += pace.queued;
        utility += std::max(0.0, fraction - (dip ? 0.35 : 0.0) - (fraction < 0.8 ? 0.12 : 0.0)
                                  - pace.penalty() - (lowRun >= 3 ? .12 : 0.0));
        total += rate;
        ++count;
        last = rate;
    }
    bool usable() const { return count >= 20 && total >= 5.0 * count && idle <= count / 5; }
    double reward() const { return count ? utility / count : 0; }
};

// Count only independent per-game GPU polls paired with valid frame rates.
// Never infer game pressure from a busy browser or a repeated PDH sample.
struct DirectLoad
{
    unsigned polls = 0, saturated = 0, slow = 0;
    unsigned recent = 0, length = 0, lastSecond = 0, scenes = 0;
    bool inScene = false;
    void resetWindow()
    {
        recent = length = 0;
        inScene = false;
    }
    void add(int gameGpu, double fps, int target, unsigned second = 0, bool direct = false)
    {
        const bool valid = gameGpu >= 0 && gameGpu <= 100 && fps > 0 && fps <= 1000 && target > 0;
        if (!valid || !direct || second <= lastSecond || second - lastSecond > 2) resetWindow();
        if (!valid) return;
        ++polls;
        const bool stressed = gameGpu >= 95 && fps < .90 * target;
        saturated += gameGpu >= 95;
        slow += stressed;
        if (!direct) return;
        // A long easy section must not mask sustained misses. Only aligned
        // one-second readings qualify. Allow for integer timestamp rounding.
        lastSecond = second;
        recent = ((recent << 1) | unsigned(stressed)) & 1023u;
        length = std::min(10u, length + 1);
        if (!inScene && length == 10 && std::popcount(recent) >= 8)
        {
            inScene = true;
            ++scenes;
        }
        if ((recent & 15u) == 0) inScene = false;
    }
    bool constrained() const
    {
        return scenes || (polls >= 5 && saturated * 5 >= polls * 4 && slow >= 2 && slow * 5 >= polls);
    }
};

struct Arm
{
    int runs = 0;
    double mean = 0;
    bool blocked = false;
    bool noSignal = false;
    bool automaticBlock = false;
    bool gpuLimited = false;
    void observe(double reward)
    {
        if (!std::isfinite(reward) || reward < 0 || reward > 1)
            return;
        runs = std::min(runs + 1, 10000);
        noSignal = false;
        // A successful manual retest clears a scaler failure, never a user exclusion.
        if (automaticBlock) blocked = automaticBlock = false;
        mean += (reward - mean) / std::min(runs, 6);
    }
};

// A contextual bandit. Each game, GPU, power source, size and target has
// its own table. A trial lasts one activation, never one frame.
struct Bandit
{
    std::array<Arm, 6> modes{};
    // Display must already be the user's selected mode. Don't start an
    // expensive trial on a busy GPU or override an explicit exclusion.
    int underPressure(int base, int choice, bool tight, bool busy) const
    {
        if ((!tight && !busy) || choice < 0 || choice == 3) return choice;
        auto eligible = [&](int i) { return !modes[i].blocked && !modes[i].noSignal; };
        // Windows also needs a composited thumbnail. Prefer the user's
        // capture-free Display path when the iGPU is already saturated.
        if (choice == 4) return busy && base == 3 && eligible(3) ? 3 : choice;
        if (base == 3 && eligible(3)) return 3;
        if (eligible(4) && (tight || choice == 1)) return 4;
        if (choice == 1 && eligible(5)) return 5;
        return choice;
    }
    int choose(int base, bool explore) const
    {
        if (!modes[base].runs && !modes[base].blocked && !modes[base].noSignal)
            return base;
        int best = -1, untried = -1, unmeasured = -1;
        // 0 FSR, 1 Fast Sharp, 2 Flow, 3 Display, 4 Windows, 5 Eco.
        // Only the user can introduce a mode switch or frame generation.
        std::array<bool, 6> visited{};
        for (int i : {base, 5, 4, 1})
        {
            const auto &a = modes[i];
            if (a.blocked || visited[i])
                continue;
            visited[i] = true;
            if (a.noSignal)
            {
                if (unmeasured < 0) unmeasured = i;
                continue;
            }
            if (!a.runs)
            {
                if (untried < 0)
                    untried = i;
                continue;
            }
            if (best < 0 || a.mean > modes[best].mean)
                best = i;
        }
        if (best < 0)
            return untried >= 0 ? untried : unmeasured;
        // Keep a good measured mode. Try an alternative only when needed.
        // Never repeatedly explore lower-scoring modes in a long-running profile.
        if (!explore || modes[best].mean >= 0.88)
            return best;
        return untried >= 0 ? untried : best;
    }

    // One opportunity to abandon a persistently poor trial. Only switch
    // between windowed backends. Never change monitor timing mid-game.
    int rescue(int current, const Score &score, unsigned invalid, unsigned silent) const
    {
        if (current != 1 && current != 4 && current != 5) return -1;
        const bool blind = current == 4 && score.count < 6 && silent >= 20;
        if (!blind && (!score.usable() || invalid > score.count / 5 || score.reward() >= .88))
            return -1;
        int best = -1;
        for (int i : {5, 4, 1})
        {
            const auto &a = modes[i];
            if (i == current || a.blocked || a.noSignal) continue;
            // Repeated queue waits justify switching Fast Sharp to a measured
            // lighter mode even if the score difference is under 12 points.
            const bool backlog = current == 1 && i == 5 && score.queued >= score.count &&
                                 score.lowSamples * 4 >= score.count;
            if (!blind && (!a.runs || a.mean < score.reward() + (backlog ? .05 : .12))) continue;
            if (best < 0 || a.mean > modes[best].mean) best = i;
        }
        return best;
    }
};

// A bad sample alone cannot start a quality downgrade. Require sustained
// GPU pressure. Demand sustained headroom for a return to full effects.
struct Pressure
{
    int hot = 0, cool = 0;
    bool light = false;
    bool update(double rate, int target, int load, int memory)
    {
        bool slow = rate >= 5 && rate < 0.88 * target && load >= 92;
        hot = slow ? std::min(3, hot + 1) : 0;
        cool = rate >= 0.96 * target && load >= 0 && load <= 88 && memory >= 1280
                   ? std::min(5, cool + 1) : 0;
        if (hot == 3)
            light = true;
        if (cool == 5 || rate < 0 || load < 0)
            light = false;
        return light;
    }
};
}
