#pragma once

// These are system-wide rates. Mapped files also cause page reads, so
// never attribute a spike to the game or the swap file from this alone.
struct PageTraffic
{
    int in = -1, out = -1; // pages per second, -1 when unavailable
};

struct PageMonitor
{
    PDH_HQUERY handle{};
    PDH_HCOUNTER reads{}, writes{};
    ULONGLONG last{};

    PageMonitor()
    {
        if (PdhOpenQueryW(nullptr, 0, &handle) != ERROR_SUCCESS) return;
        PdhAddEnglishCounterW(handle, LR"(\Memory\Pages Input/sec)", 0, &reads);
        PdhAddEnglishCounterW(handle, LR"(\Memory\Pages Output/sec)", 0, &writes);
    }
    ~PageMonitor() { if (handle) PdhCloseQuery(handle); }
    PageMonitor(const PageMonitor &) = delete;
    PageMonitor &operator=(const PageMonitor &) = delete;

    PageTraffic sample()
    {
        if (!handle || PdhCollectQueryData(handle) != ERROR_SUCCESS)
        {
            last = 0;
            return {};
        }
        const auto now = GetTickCount64();
        const bool fresh = last && now - last <= 2500;
        last = now;
        if (!fresh) return {};
        auto rate = [](PDH_HCOUNTER c) {
            PDH_FMT_COUNTERVALUE v{};
            if (!c || PdhGetFormattedCounterValue(c, PDH_FMT_DOUBLE, nullptr, &v) != ERROR_SUCCESS ||
                v.CStatus > 1 || !(v.doubleValue >= 0 && v.doubleValue < INT_MAX)) return -1;
            return int(v.doubleValue + .5);
        };
        return {rate(reads), rate(writes)};
    }
};

struct ReclaimGuard
{
    static bool pressureNow(int freeMiB, PageTraffic pages)
    {
        return freeMiB >= 0 && freeMiB < 1536 && (pages.in >= 2048 || pages.out >= 512);
    }
    static bool streaming(int reads, PageTraffic pages)
    {
        // Mapped asset reads can compete with reporting I/O even when
        // physical memory is plentiful. This is not proof of a pagefile hit.
        return reads >= 64 && pages.in >= 2048;
    }
    unsigned recent = 0, quiet = 0;
    bool active = false;
    bool update(int freeMiB, PageTraffic pages, int gameReadsMiB = -1)
    {
        // Usually wait for two intervals. A large game read coinciding with
        // low RAM and substantial page traffic can precede a stall by <1 s.
        const bool pressure = pressureNow(freeMiB, pages);
        recent = ((recent << 1) | unsigned(pressure)) & 7;
        if (pressure) quiet = 0;
        else if (quiet < 6) ++quiet;
        if ((recent & (recent - 1)) || (pressure && gameReadsMiB >= 64)) active = true;
        if (quiet >= 6) active = false;
        return active;
    }
};

// Let Windows prefer the game's pages over new background allocations in
// Glide. Never flush a working set, change the page file, or touch game memory.
struct BackgroundPages
{
    MEMORY_PRIORITY_INFORMATION original{};
    bool changed = false;
    void enter()
    {
        auto self = GetCurrentProcess();
        if (changed || !GetProcessInformation(self, ProcessMemoryPriority, &original, sizeof(original)) ||
            original.MemoryPriority <= MEMORY_PRIORITY_BELOW_NORMAL) return;
        MEMORY_PRIORITY_INFORMATION low{MEMORY_PRIORITY_BELOW_NORMAL};
        changed = SetProcessInformation(self, ProcessMemoryPriority, &low, sizeof(low)) != FALSE;
    }
    ~BackgroundPages()
    {
        if (changed)
            SetProcessInformation(GetCurrentProcess(), ProcessMemoryPriority, &original, sizeof(original));
    }
};
