#pragma once
#include <chrono>

// One 3D engine on one GPU. Avoid enumerating every process's GPU counters
// each second. Never guess which engine a hybrid or multi-node game uses.
struct GameGpuMeter
{
    LUID luid{};
    UINT node = 0;
    bool enabled = false, calibrated = false;
    struct Snapshot { long long time, game, total; } previous{};

    void init(LUID id)
    {
        luid = id;
        D3DKMT_QUERYSTATISTICS stats{};
        stats.AdapterLuid = id;
        stats.Type = D3DKMT_QUERYSTATISTICS_ADAPTER;
        if (D3DKMTQueryStatistics(&stats)) return;
        const auto count = stats.QueryResult.AdapterInformation.NodeCount;
        if (!count || count > 64) return;
        D3DKMT_OPENADAPTERFROMLUID open{};
        open.AdapterLuid = id;
        if (D3DKMTOpenAdapterFromLuid(&open)) return;
        unsigned engines = 0;
        for (UINT i = 0; i < count; ++i)
        {
            D3DKMT_NODEMETADATA meta{i};
            D3DKMT_QUERYADAPTERINFO q{open.hAdapter, KMTQAITYPE_NODEMETADATA, &meta, sizeof(meta)};
            if (D3DKMTQueryAdapterInfo(&q)) { engines = 0; break; }
            if (meta.NodeData.EngineType == DXGK_ENGINE_TYPE_3D)
            {
                node = i;
                ++engines;
            }
        }
        D3DKMT_CLOSEADAPTER close{open.hAdapter};
        D3DKMTCloseAdapter(&close);
        enabled = engines == 1;
    }

    // Windows GPU running-time deltas in 100 ns ticks. Cross-check units
    // and attribution against PDH before relying on a driver's counters.
    static bool delta(Snapshot a, Snapshot b, int &game, int &total)
    {
        const auto dt = b.time - a.time;
        if (dt < 5000000 || dt > 25000000 || b.game < a.game || b.total < a.total) return false;
        const auto dg = b.game - a.game, du = b.total - a.total;
        if (du > dt * 11 / 10 || dg > du + dt / 20) return false;
        game = int(std::min(100LL, (dg * 100 + dt / 2) / dt));
        total = std::max(game, int(std::min(100LL, (du * 100 + dt / 2) / dt)));
        return true;
    }

    bool readNode(Snapshot &next)
    {
        D3DKMT_QUERYSTATISTICS s{};
        s.AdapterLuid = luid;
        s.Type = D3DKMT_QUERYSTATISTICS_NODE;
        s.QueryNode.NodeId = node;
        if (D3DKMTQueryStatistics(&s)) return enabled = false;
        next.total = s.QueryResult.NodeInformation.GlobalInformation.RunningTime.QuadPart;
        using Tick = std::chrono::duration<long long, std::ratio<1, 10000000>>;
        next.time = std::chrono::duration_cast<Tick>(std::chrono::steady_clock::now().time_since_epoch()).count();
        return true;
    }

    bool read(HANDLE proc, int &game, int &total)
    {
        D3DKMT_QUERYSTATISTICS s{};
        s.AdapterLuid = luid;
        s.Type = D3DKMT_QUERYSTATISTICS_PROCESS_NODE;
        s.hProcess = proc;
        s.QueryProcessNode.NodeId = node;
        if (D3DKMTQueryStatistics(&s)) return enabled = false;
        Snapshot next{};
        next.game = s.QueryResult.ProcessNodeInformation.RunningTime.QuadPart;
        if (!readNode(next)) return false;
        bool ready = previous.time != 0;
        if (ready && !delta(previous, next, game, total)) return enabled = false;
        previous = next;
        return ready;
    }

    // Launcher guard only. Never attribute this whole-engine reading to the game.
    int systemLoad()
    {
        Snapshot next{};
        if (!enabled || !readNode(next)) return -1;
        int ignored, result;
        const bool ok = previous.time && delta(previous,next,ignored,result);
        previous = next;
        return ok ? result : -1;
    }

    void calibrate(int game, int total, int referenceGame, int referenceTotal)
    {
        calibrated = referenceGame >= 15 && referenceTotal >= 0 &&
                     std::abs(game - referenceGame) <= 8 && std::abs(total - referenceTotal) <= 8;
        enabled = calibrated;
    }
};
