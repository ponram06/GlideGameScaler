#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace tune
{
// The input is a process-wide Windows counter, never a count of Glide's
// generated frames. Reject resets, implausible deltas and delayed polls.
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

struct Score
{
    unsigned count = 0, dips = 0, idle = 0, zeroStreak = 0;
    double total = 0, utility = 0, last = -1;
    void add(double rate, int target)
    {
        if (rate < 0 || rate > 1000 || !std::isfinite(rate))
            return;
        zeroStreak = rate == 0 ? zeroStreak + 1 : 0;
        if (zeroStreak > 1)
        {
            ++idle;
            last = -1;
            return;
        }
        double fraction = std::min(1.0, rate / target);
        const bool dip = last > 0 && rate < 0.65 * std::min(last, double(target));
        dips += dip;
        // Reward reaching the target consistently. No bonus for menu FPS.
        utility += std::max(0.0, fraction - (dip ? 0.35 : 0.0) - (fraction < 0.8 ? 0.12 : 0.0));
        total += rate;
        ++count;
        last = rate;
    }
    bool usable() const { return count >= 20 && total >= 5.0 * count && idle <= count / 5; }
    double reward() const { return count ? utility / count : 0; }
};

struct Arm
{
    int runs = 0;
    double mean = 0;
    bool blocked = false;
    void observe(double reward)
    {
        if (!std::isfinite(reward) || reward < 0 || reward > 1)
            return;
        runs = std::min(runs + 1, 10000);
        mean += (reward - mean) / std::min(runs, 6);
    }
};

// A contextual bandit. Each game, GPU, power source, size and target has
// its own table. A trial lasts one activation, never one frame.
struct Bandit
{
    std::array<Arm, 6> modes{};
    int choose(int base, bool explore) const
    {
        if (!modes[base].runs && !modes[base].blocked)
            return base;
        int best = -1, untried = -1, total = 0;
        // 0 FSR, 1 Fast Sharp, 2 Flow, 3 Display, 4 Windows, 5 Eco.
        // Only the user can introduce a mode switch or frame generation.
        std::array<bool, 6> visited{};
        for (int i : {base, 5, 4, 1})
        {
            const auto &a = modes[i];
            if (a.blocked || visited[i])
                continue;
            visited[i] = true;
            if (!a.runs)
            {
                if (untried < 0)
                    untried = i;
                continue;
            }
            if (best < 0 || a.mean > modes[best].mean)
                best = i;
            total += a.runs;
        }
        if (best < 0)
            return untried;
        if (!explore || modes[best].mean >= 0.95)
            return best;
        if (untried >= 0)
            return untried;
        auto upper = [&](int i) {
            const auto &a = modes[i];
            return a.mean + 0.12 * std::sqrt(std::log(1.0 + total) / a.runs);
        };
        const double floor = modes[best].mean - 0.12;
        for (int i : {5, 4, 1})
            if (!modes[i].blocked && modes[i].runs && modes[i].mean >= floor && upper(i) > upper(best))
                best = i;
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
