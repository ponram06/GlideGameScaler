#pragma once
#include <charconv>

// A per-game decision stump. The label is a sharp fall in the NEXT valid
// interval. Missing presents and session boundaries never become labels.
struct Workload
{
    static constexpr int cuts[] = {512,1024,2048,3072,4096,6144,8192,12288,16384,24576,32768};
    struct Counts { unsigned samples{}, drops{}; };
    Counts all{}, high[std::size(cuts)]{};
    unsigned runs{}, gpuRuns{};
    struct Point { unsigned second; double fps; int free, in, out; };
    static bool sharp(double before, double after)
    {
        return before >= 15 && before <= 300 && after > 0 && after < before * .70 && after < 24;
    }
    void pair(Point a, Point b)
    {
        if (b.second <= a.second || b.second-a.second > 2 || a.fps < 15 || a.fps > 300 ||
            !(b.fps > 0 && b.fps <= 300) || a.free <= 0 || a.free >= 1536 || a.in < 0 || a.out < 0)
            return;
        bool drop = sharp(a.fps, b.fps);
        ++all.samples;
        all.drops += drop;
        for (size_t i=0; i<std::size(cuts); ++i)
            if (static_cast<long long>(a.in)+a.out >= cuts[i])
            {
                ++high[i].samples;
                high[i].drops += drop;
            }
    }
    int threshold() const
    {
        if (runs < 2 || all.samples < 120 || all.drops < 5) return 0;
        double best = 0;
        int cut = 0;
        for (size_t i=0; i<std::size(cuts); ++i)
        {
            const auto c = high[i];
            // Require support and at least double the base drop rate.
            if (c.samples < 20 || c.drops < 3 ||
                double(c.drops)*all.samples < 2.*all.drops*c.samples) continue;
            double f1 = 2.*c.drops/(double(c.samples)+all.drops);
            if (f1 > best) { best = f1; cut = cuts[i]; }
        }
        return cut;
    }
    bool saturated() const { return runs >= 2 && 4ull*gpuRuns >= 3ull*runs; }
    static bool warn(int cut, int free, PageTraffic p)
    {
        return cut > 0 && free > 0 && free < 1536 && p.in >= 0 && p.out >= 0 &&
               static_cast<long long>(p.in)+p.out >= cut;
    }
    static wstring section(int power, int w, int h)
    {
        return L"Pressure1-" + to_wstring(power) + L"-" + to_wstring(w) + L"x" + to_wstring(h);
    }
    bool save(const fs::path &file, const wstring &sectionName) const
    {
        wostringstream s;
        s << runs << ' ' << gpuRuns << ' ' << all.samples << ' ' << all.drops;
        for (auto c : high) s << ' ' << c.samples << ' ' << c.drops;
        return WritePrivateProfileStringW(sectionName.c_str(), L"Counts", s.str().c_str(), file.c_str()) != FALSE;
    }
    bool load(const fs::path &file, const wstring &sectionName)
    {
        wchar_t buf[512]{};
        GetPrivateProfileStringW(sectionName.c_str(), L"Counts", L"", buf, 512, file.c_str());
        wistringstream s(buf);
        Workload m;
        if (!(s >> m.runs >> m.gpuRuns >> m.all.samples >> m.all.drops) || m.runs > 1000000 ||
            m.gpuRuns > m.runs || m.all.samples > 100000000 || m.all.drops > m.all.samples) return false;
        auto prev = m.all;
        for (auto &c : m.high)
        {
            if (!(s >> c.samples >> c.drops) || c.samples > prev.samples ||
                c.drops > prev.drops || c.drops > c.samples) return false;
            prev = c;
        }
        if (!(s >> ws).eof()) return false;
        *this = m;
        return true;
    }
};

// Label coincidences on the falling interval, separately from the learner's
// prediction for the next interval. Categories can overlap.
struct DisplayDrops
{
    unsigned lastSecond{}, drops{}, saturated{}, pressured{}, streaming{}, heavyCount{};
    double previous{}, heavyTotal{};
    bool add(unsigned second, double fps, int gpu, int freeMiB, PageTraffic pages, int reads, bool heavy)
    {
        const bool drop = second > lastSecond && second - lastSecond <= 2 && Workload::sharp(previous, fps);
        lastSecond = second;
        previous = fps;
        if (heavy && fps > 0 && fps <= 300) { ++heavyCount; heavyTotal += fps; }
        if (drop)
        {
            ++drops;
            saturated += gpu >= 95 && gpu <= 100;
            pressured += ReclaimGuard::pressureNow(freeMiB, pages);
            streaming += ReclaimGuard::streaming(reads, pages);
        }
        return drop;
    }
};

// Share one streaming learner between archive replay and live telemetry.
// An offline limiter on blank trailing samples is normal when the game exits.
// An error during a real frame interval or a later resumption invalidates the run.
struct WorkloadRun
{
    Workload::Point previous{};
    unsigned aligned = 0, full = 0, pairs = 0;
    bool valid = true, offlineTail = false;
    bool add(Workload &fit, Workload::Point p, int load, int error)
    {
        if (!valid) return false;
        if (error == -1 && p.fps < 0) offlineTail = true;
        else if (error || (offlineTail && p.fps >= 0) || p.fps > 300)
        {
            valid = false;
            return false;
        }
        if (!(p.fps > 0)) { previous = {}; return false; }
        const unsigned before = fit.all.samples;
        fit.pair(previous,p);
        previous = p;
        if (load >= 0 && load <= 100)
        {
            ++aligned;
            full += load >= 95;
        }
        return before != fit.all.samples && ++pairs % 60 == 0;
    }
    bool finish(Workload &fit) const
    {
        if (!valid || aligned < 20) return false;
        ++fit.runs;
        fit.gpuRuns += full*5 >= aligned*4;
        return true;
    }
};

// Explicit offline replay only. Runtime F8 never scans old CSVs. Recompute
// from scratch so replaying an unchanged archive cannot double-count a run.
inline bool replayWorkload(const fs::path &model, int power, int w, int h)
{
    Workload fit;
    auto root = model.parent_path() / L"sessions" / model.stem();
    const string size = to_string(w) + "x" + to_string(h);
    for (auto &dir : fs::directory_iterator(root))
    {
        if (!dir.is_directory() || dir.is_symlink()) continue;
        auto summary = dir.path() / "last-session.txt", csv = dir.path() / "last-rates.csv";
        if (!fs::is_regular_file(summary) || !fs::is_regular_file(csv) ||
            fs::file_size(summary)>65536 || fs::file_size(csv)>16777216) continue;
        ifstream info(summary);
        map<string,string> meta;
        string line;
        while (getline(info,line))
        {
            auto pos = line.find('=');
            if (pos!=string::npos) meta[line.substr(0,pos)] = line.substr(pos+1);
        }
        if (meta["ScoreSaved"]!="1" || meta["RatesSaved"]!="1" || meta["End"]!="stopped" ||
            meta["ModeId"]!="3" || meta["PowerChanges"]!="0" || meta["OnBattery"]!=to_string(power) ||
            meta["DisplayStartClient"]!=size || meta["DisplayLastClient"]!=size ||
            meta["DisplaySizeMismatch"]!="0" || meta["DisplayOffsetMismatch"]=="1" ||
            meta["Fallback"]!="none") continue;
        ifstream rows(csv);
        if (!getline(rows,line)) continue;
        constexpr string_view extra = ",CounterPauseGuard";
        const bool withGuard = line.ends_with(extra);
        if (withGuard) line.resize(line.size()-extra.size());
        if (!line.starts_with("Second,ProcessFramesPerSecond,Gpu3DPercent,AvailableMiB,") ||
            !line.ends_with(",PagesInPerSec,PagesOutPerSec,ReclaimGuard,Game3DBusyMsPerSubmission,PowerTransition,HeavyGpuScene") ||
            count(line.begin(),line.end(),',') != 22) continue;
        auto next = fit;
        WorkloadRun run;
        bool ok = true;
        while (getline(rows,line))
        {
            istringstream input(line);
            string v[23];
            for (auto &field : v) if (!getline(input,field,',')) { ok = false; break; }
            string guard;
            if (!ok || (withGuard && (!getline(input,guard) || (guard!="0" && guard!="1"))) ||
                !input.eof() || v[6]!="3" || v[5]!=to_string(power) || v[21]!="0" ||
                (v[16]!="0" && v[16]!="-1"))
                { ok = false; break; }
            const int error = v[16]=="-1" ? -1 : 0;
            if (v[1].empty())
            {
                run.add(next,{0,-1,-1,-1,-1},-1,error);
                continue;
            }
            auto parse = [](const string &s, auto &dest) {
                auto end = s.data()+s.size();
                auto r = from_chars(s.data(),end,dest);
                return r.ec == errc{} && r.ptr == end;
            };
            Workload::Point p{0,0,-1,-1,-1};
            if (!parse(v[0],p.second) || !parse(v[1],p.fps) || !(p.fps>0 && p.fps<=300) ||
                !parse(v[3],p.free) || (!v[17].empty() && !parse(v[17],p.in)) ||
                (!v[18].empty() && !parse(v[18],p.out))) { ok=false; break; }
            int load = -1;
            if (!v[20].empty() && !parse(v[13],load)) { ok=false; break; }
            run.add(next,p,load,error);
        }
        if (!ok || !rows.eof() || !run.finish(next)) continue;
        fit=next;
    }
    return fit.runs && fit.save(model,Workload::section(power,w,h));
}
