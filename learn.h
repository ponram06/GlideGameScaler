#pragma once
#include "policy.h"
#include "workload.h"

inline const wchar_t *modeName(int id)
{
    static constexpr const wchar_t *names[] = {L"FSR", L"Fast Sharp", L"Flow", L"Display", L"Windows", L"Eco"};
    return id >= 0 && id < 6 ? names[id] : L"Unknown";
}

inline fs::path modelFile(const fs::path &folder, const wstring &game)
{
    return folder / (L"learn-" + game + L".ini");
}

struct Training
{
    struct Row
    {
        unsigned second;
        tune::Reading rate;
        int load, free, reads, battery, mode;
        tune::Pace pace;
        int gameGpu;
        int requested, applied, limiterError;
        PageTraffic pages;
        bool reclaiming;
        bool directGpu, powerTransition, heavyScene, pauseGuard;
    };
    struct Phase
    {
        tune::Score score;
        unsigned invalid = 0, fallback = 0, silent = 0;
        double processTotal = 0, captureTotal = 0;
        unsigned processCount = 0, captureCount = 0;
    } primary, after;
    // Appending a sample must not read and relocate a whole session's
    // older, potentially paged-out rows. Revisit them only at final save.
    struct SampleLog
    {
        static constexpr size_t block = 256;
        vector<vector<Row>> chunks;
        size_t size() const { return chunks.empty() ? 0 : (chunks.size()-1)*block + chunks.back().size(); }
        const Row &operator[](size_t i) const { return chunks[i/block][i%block]; }
        const Row &back() const { return chunks.back().back(); }
        void push_back(const Row &row)
        {
            if (chunks.empty() || chunks.back().size() == block)
            {
                vector<Row> next;
                next.reserve(block);
                chunks.push_back(std::move(next));
            }
            chunks.back().push_back(row);
        }
    } rows;
    DisplayDrops drops;
    atomic<bool> busyScene{};
    atomic<ULONGLONG> pauseUntil{};
    tune::GamePauses pauses; // owned by the Display worker
    bool switched = false, ratesSaved = false;
    ULONGLONG transition = 0;
    mutex gate;
    bool enabled = false, closed = false, valid = true, counterReady = false, exhausted = false;
    int base = 0, selected = 0, target = 30, power = -1, policy = 0;
    int syncedLimit = 0, renderPercent = 0;
    fs::path renderFile;
    ULONGLONG nextRenderCheck = 0;
    FILETIME renderStamp{};
    int lastRenderPercent = 0;
    bool renderChanged = false;
    void checkRender(ULONGLONG now, bool final)
    {
        if (renderFile.empty() || (!final && now < nextRenderCheck)) return;
        nextRenderCheck = now + 5000;
        WIN32_FILE_ATTRIBUTE_DATA attr{};
        const bool known = GetFileAttributesExW(renderFile.c_str(),GetFileExInfoStandard,&attr) != FALSE;
        if (!final && (!known || CompareFileTime(&attr.ftLastWriteTime,&renderStamp) == 0)) return;
        const auto text = renderTrial::read(renderFile);
        if (!final && text.empty()) return; // retry a concurrent save
        lastRenderPercent = renderTrial::percent(text);
        if (known) renderStamp = attr.ftLastWriteTime;
        if (lastRenderPercent != renderPercent)
        {
            renderChanged = true;
            valid = false;
        }
    }
    Workload workload;
    WorkloadRun online;
    wstring workloadSection;
    atomic<int> pageCut{};
    atomic<unsigned> refits{};
    unsigned priorRuns = 0;
    bool priorSaturated = false, workloadSaved = false;
    bool alreadyFull = false;
    int lastPower = -1;
    unsigned settling = 0, powerDips = 0;
    void observePower(int battery)
    {
        if (battery != power) valid = false;
        if (battery >= 0 && lastPower >= 0 && battery != lastPower) settling = 5;
        else if (settling) --settling;
        if (battery >= 0) lastPower = battery;
    }
    DWORD limitPid = 0;
    DynamicRate pacing;
    bool engaged = false;
    unsigned limitedSamples = 0, standbySamples = 0;
    bool shortWarningSaved = false, scoreSaved = false;
    void engageLimiter(bool tight = false)
    {
        if (!limitPid || !enabled || !limiterReady()) return;
        engaged = true;
        pacing.start(tight || bandit.modes[selected].gpuLimited ||
                     (priorSaturated && selected == int(ScaleMode::Display) && !bandit.modes[selected].runs));
        // A first session can also earn standby after a sustained measured
        // overload. Only previous evidence may start a session in standby.
        pacing.standbyAllowed = policy == 2 && !workloadSection.empty() &&
                                selected == int(ScaleMode::Display) && counterReady;
        if (pacing.standbyAllowed && priorSaturated) pacing.beginStandby();
        limiter->target = pacing.cap;
        limiter->pid = LONG(limitPid);
    }
    void releaseLimiter()
    {
        if (engaged && limiter)
        {
            limiter->pid = 0;
            limiter->target = 0;
        }
        engaged = false;
    }
    fs::path file;
    wstring context;
    tune::Bandit bandit;
    tune::DirectLoad directLoad;
    tune::Counter counter, captureCounter;
    tune::Pressure pressure;
    atomic<bool> light{};
    atomic<int> rateTenths{-1};
    atomic<int> processTenths{-1}, captureTenths{-1};
    atomic<unsigned> processSamples{};
    bool allowRescue = false;
    atomic<int> rescueMode{-1};
    ULONGLONG started = 0;
    LUID luid{};
    UINT sourceId = 0;
    wstring summary;

    static int powerNow()
    {
        SYSTEM_POWER_STATUS p{};
        return GetSystemPowerStatus(&p) && p.ACLineStatus <= 1 ? 1 - p.ACLineStatus : -1;
    }

    // Open the display adapter only to identify the correct VidPn source.
    // The application never opens a device context inside the game.
    bool identify(HWND game)
    {
        D3DKMT_OPENADAPTERFROMGDIDISPLAYNAME a{};
        auto name = DisplaySession::monitorDevice(game);
        if (name.empty() || name.size() >= std::size(a.DeviceName))
            return false;
        wcscpy_s(a.DeviceName, name.c_str());
        if (D3DKMTOpenAdapterFromGdiDisplayName(&a) != 0)
            return false;
        luid = a.AdapterLuid;
        sourceId = a.VidPnSourceId;
        D3DKMT_CLOSEADAPTER close{a.hAdapter};
        D3DKMTCloseAdapter(&close);
        return true;
    }

    bool query(HANDLE proc, ULONG &value) const
    {
        D3DKMT_QUERYSTATISTICS s{};
        s.AdapterLuid = luid;
        s.Type = D3DKMT_QUERYSTATISTICS_PROCESS_VIDPNSOURCE;
        s.hProcess = proc;
        s.QueryProcessVidPnSource.VidPnSourceId = sourceId;
        if (!proc || D3DKMTQueryStatistics(&s) != 0)
            return false;
        value = s.QueryResult.ProcessVidPnSourceInformation.Frame;
        return true;
    }

    void load()
    {
        for (int i = 0; i < 6; ++i)
        {
            wchar_t buf[64]{};
            GetPrivateProfileStringW(context.c_str(), modeName(i), L"", buf, 64, file.c_str());
            int n, points, blocked, missing = 0, automatic = 0, limited = 0;
            if (swscanf_s(buf, L"%d,%d,%d,%d,%d,%d", &n, &points, &blocked, &missing, &automatic, &limited) >= 3 && n >= 0 && n <= 10000 &&
                points >= 0 && points <= 10000 && (blocked == 0 || blocked == 1))
                bandit.modes[i] = {n, points / 10000., blocked == 1, missing == 1, blocked && automatic == 1, limited == 1};
        }
    }

    // Legacy untagged runs can contain multiple render scales. Carry over
    // explicit mode exclusions but keep known scale scores independent.
    void loadRenderProfile()
    {
        if (!renderPercent) { load(); return; }
        load();
        const auto unpaced = bandit;
        if (limitPid)
        {
            auto original = context;
            context += L"-dynamic35";
            load();
            context = original;
        }
        auto regular = bandit;
        bandit = {};
        context += L"-render" + to_wstring(renderPercent);
        load();
        for (int i = 0; i < 6; ++i)
            if ((regular.modes[i].blocked && !regular.modes[i].automaticBlock) ||
                (unpaced.modes[i].blocked && !unpaced.modes[i].automaticBlock))
            {
                bandit.modes[i].blocked = true;
                bandit.modes[i].automaticBlock = false;
            }
    }
    bool saveArm() { return saveArm(selected); }
    bool saveArm(int mode)
    {
        const auto &arm = bandit.modes[mode];
        wstring data = to_wstring(arm.runs) + L"," + to_wstring(lround(arm.mean * 10000)) +
                       (arm.blocked ? L",1" : L",0") + (arm.noSignal ? L",1" : L",0") +
                       (arm.automaticBlock ? L",1" : L",0") + (arm.gpuLimited ? L",1" : L",0");
        return WritePrivateProfileStringW(context.c_str(), modeName(mode), data.c_str(), file.c_str()) != FALSE;
    }

    ScaleMode start(HWND game, HANDLE proc, const fs::path &path, int setting, ScaleMode chosen, int fps,
                    bool resizing, bool guard)
    {
        policy = setting;
        file = path;
        base = selected = int(chosen);
        target = fps;
        started = GetTickCount64();
        lastPower = power = powerNow();
        ULONG unused = 0;
        counterReady = identify(game) && query(proc, unused);
        RECT r{};
        if (!GetClientRect(game, &r) || r.right <= 0 || r.bottom <= 0)
            return chosen;
        // Keep desktop size, power state and source dimensions out of other game contexts.
        uint64_t hash = 14695981039346656037ull;
        for (auto c : gpuName)
            hash = (hash ^ c) * 1099511628211ull;
        DEVMODEW display{};
        display.dmSize = sizeof(display);
        EnumDisplaySettingsW(DisplaySession::monitorDevice(game).c_str(), ENUM_CURRENT_SETTINGS, &display);
        context = L"v1-" + to_wstring(hash) + L"-" + to_wstring(power) + L"-" + to_wstring(fps) + L"-" +
                  to_wstring(r.right) + L"x" + to_wstring(r.bottom) + L"-" + to_wstring(display.dmPelsWidth) +
                  L"x" + to_wstring(display.dmPelsHeight) + L"@" + to_wstring(display.dmDisplayFrequency) +
                  (resizing ? L"-resize" : L"-fixed") + (guard ? L"-guard" : L"");
        if (syncedLimit > 0)
            context += L"-sync" + to_wstring(syncedLimit);
        enabled = setting && !path.empty();
        if (enabled)
        {
            rows.chunks.reserve(16);
            if (setting == 2 && guard && (base == int(ScaleMode::Display) || alreadyFull) && power >= 0)
            {
                workloadSection = Workload::section(power,r.right,r.bottom);
                workload.load(file,workloadSection);
                priorRuns = workload.runs;
                priorSaturated = workload.saturated();
                pageCut = workload.threshold();
            }
            loadRenderProfile();
            if (limitPid)
            {
                // Start from known choices, preserving exclusions. Don't let
                // capped scores overwrite measurements from unpaced runs.
                auto previous = bandit;
                context += L"-dynamic35";
                load();
                for (int i = 0; i < 6; ++i)
                    if (previous.modes[i].blocked && !previous.modes[i].automaticBlock)
                    {
                        bandit.modes[i].blocked = true;
                        bandit.modes[i].automaticBlock = false;
                    }
                pacing.backoff = clamp(int(GetPrivateProfileIntW(context.c_str(), L"ProbeBackoff", 0,
                                                                   file.c_str())), 0, 3);
            }
            if (setting == 2)
                selected = nextMode();
            if (selected < 0)
            {
                exhausted = true;
                enabled = false;
                selected = base;
                summary = L"No Auto choices left. Open Advanced → Learning to reset or switch to Observe.";
            }
        }
        return ScaleMode(selected);
    }

    int nextMode() const
    {
        const auto &display = bandit.modes[int(ScaleMode::Display)];
        if (alreadyFull && !display.blocked && !display.noSignal) return int(ScaleMode::Display);
        if (base == int(ScaleMode::Display) && (display.gpuLimited || (!display.runs && priorSaturated)) &&
            !display.blocked && !display.noSignal)
            return base;
        // A native cap in Display mode can leave the game GPU-bound even with
        // no scaler running. Avoid adding untested capture work in that case.
        bool direct = syncedLimit && base == int(ScaleMode::Display);
        return bandit.choose(base, !direct);
    }

    bool captures() const { return selected != int(ScaleMode::Display) && selected != int(ScaleMode::Windows); }

    void poll(HANDLE proc, int load, int free, int reads, int battery, bool handoff, unsigned submitted,
              tune::Pace pace, int gameGpu, PageTraffic traffic, bool reclaiming, bool directGpu)
    {
        if (!enabled) return;
        lock_guard<mutex> lock(gate);
        if (closed) return;
        const auto now = GetTickCount64();
        observePower(battery);
        checkRender(now, false);
        if (handoff && !switched)
        {
            switched = true;
            transition = now;
            counter = {};
            pressure = {};
            light = false;
        }
        ULONG value = 0;
        double process = -1;
        if (counterReady && query(proc, value))
            process = counter.read(now, value);
        else
            counter = {};
        const bool captureMode = captures() && !handoff;
        const auto source = captureCounter.read(now, submitted);
        if (now - (handoff ? transition : started) < 4000)
            return;
        record(unsigned((now - started) / 1000), process, source, captureMode, load, free, reads,
               battery, handoff, pace, gameGpu, traffic, reclaiming, directGpu, now < pauseUntil.load());
    }

    void record(unsigned second, double process, double source, bool captureMode, int load, int free,
                int reads, int battery, bool handoff, tune::Pace pace, int gameGpu = -1,
                PageTraffic traffic = {}, bool reclaiming = false, bool directGpu = false, bool paused = false)
    {
        auto r = tune::measure(process, source, captureMode);
        auto &part = handoff ? after : primary;
        auto &s = part.score;
        // Do not infer a process FPS from capture, or count a stuck counter
        // as repeated zero-FPS gameplay. Preserve single real dropouts as dips.
        if (r.process > 0)
        {
            ++processSamples;
            ++part.processCount;
            part.processTotal += r.process;
        }
        if (r.capture >= 0)
        {
            ++part.captureCount;
            part.captureTotal += r.capture;
        }
        part.silent = !captureMode && r.process < 0 ? part.silent + 1 : 0;
        if (r.fallback) ++part.fallback;
        if (r.effective < 0)
        {
            ++part.invalid;
            if (!captureMode && process == 0 && s.last > 0)
                s.add(0, target);
            else
                s.lowRun = 0;
        }
        else
            s.add(r.effective, target, pace);
        auto tenths = [](double v) { return v < 0 ? -1 : int(lround(v * 10)); };
        processTenths = tenths(r.process);
        rateTenths = tenths(r.effective);
        captureTenths = tenths(r.capture);
        if (settling && r.process > 0 && r.process < target * .5) ++powerDips;
        if (!settling && selected == int(ScaleMode::Display) && !handoff)
            directLoad.add(gameGpu, r.process, target, second, directGpu);
        else
            directLoad.resetWindow();
        const bool display = selected == int(ScaleMode::Display) && !handoff && !settling;
        const bool drop = drops.add(second, display ? r.process : -1, directGpu ? gameGpu : -1,
                                    free, traffic, reads, directLoad.inScene);
        busyScene = drop || directLoad.inScene || paused;
        int requested = 0, applied = 0, error = 0;
        if (engaged)
        {
            if (!limiterReady()) { error = -1; releaseLimiter(); }
            else
            {
                requested = limiter->target;
                applied = limiter->applied;
                error = limiter->error;
                if (applied && !error) ++limitedSamples;
                // Record the cap that was active during this sample before
                // requesting the next one. Never wait in the renderer.
                if (!error && requested == applied)
                {
                    if (pacing.standby && !applied && r.process > 0) ++standbySamples;
                    // No extra GPU queries. Only protect Display sessions with
                    // measured saturation on this machine or in this session.
                    pacing.protectGpu = directGpu && !handoff && selected == int(ScaleMode::Display) &&
                        !workloadSection.empty() &&
                        (priorSaturated || bandit.modes[selected].gpuLimited || directLoad.constrained());
                    const bool burst = display && !workloadSection.empty() &&
                        (Workload::warn(pageCut.load(),free,traffic) || ReclaimGuard::streaming(reads,traffic));
                    limiter->target = pacing.update(r.process > 0 ? r.process : r.effective,
                                                   gameGpu >= 0 ? gameGpu : load, pace.queued,
                                                   reclaiming || directLoad.inScene || burst, load,
                                                   settling != 0 || paused, directGpu && r.process > 0 && gameGpu >= 0,
                                                   directLoad.inScene);
                }
                else
                {
                    pacing.budget.reset();
                    pacing.slowRun = pacing.recovery = 0;
                }
            }
        }
        if (!workloadSection.empty() && selected == int(ScaleMode::Display) && !handoff)
        {
            if (settling || battery != power || !valid) online.valid = false;
            Workload::Point p{second, r.process > 0 ? round(r.process*100.)/100. : -1.,
                              free, traffic.in, traffic.out};
            if (online.add(workload,p,directGpu ? gameGpu : -1,error))
            {
                pageCut = workload.threshold();
                ++refits;
            }
        }
        rows.push_back({second, r, load, free, reads, battery, handoff ? int(ScaleMode::Windows) : selected,
                        pace, gameGpu, requested, applied, error, traffic, reclaiming, directGpu, settling != 0,
                        directLoad.inScene, paused});
        light = pressure.update(r.effective, target, load, free);
        if (allowRescue && valid && !handoff && rescueMode < 0)
            rescueMode = bandit.rescue(selected, s, part.invalid, part.silent);
    }

    bool updateArm(int mode, const Phase &part, bool good, bool pressureExit)
    {
        auto &arm = bandit.modes[mode];
        if (!valid) return false;
        if (!good)
        {
            if (policy == 2 && !arm.blocked)
            {
                arm.blocked = arm.automaticBlock = true;
                saveArm(mode);
            }
            return false;
        }
        auto &s = part.score;
        if (!s.usable() || part.invalid > s.count / 5)
        {
            // A short run can contain a complete ten-reading GPU window.
            // It may set the warning, but never change the score or clear it.
            if (mode == int(ScaleMode::Display) && policy == 2 && directLoad.scenes &&
                part.processCount >= 10 && s.count < 20 && part.invalid == 0 &&
                !arm.blocked && !arm.noSignal && !arm.gpuLimited)
            {
                arm.gpuLimited = true;
                shortWarningSaved = saveArm(mode);
                if (!shortWarningSaved) arm.gpuLimited = false;
                summary = shortWarningSaved ? L"GPU slowdown recorded. Score unchanged for this short run."
                                            : L"Could not save local learning data.";
            }
            // An unsupported monitor path must not trap Auto in an endless
            // first trial. Preserve any previous scores and manual exclusions.
            if (policy == 2 && part.silent >= 20 && part.processCount < 5)
            {
                arm.noSignal = true;
                saveArm(mode);
            }
            return false;
        }
        arm.observe(pressureExit ? min(.70, s.reward()) : s.reward());
        if (mode == int(ScaleMode::Display) && directLoad.polls >= 5)
            arm.gpuLimited = directLoad.constrained();
        if (saveArm(mode)) return true;
        summary = L"Could not save local learning data.";
        return false;
    }

    void finish(bool good, bool handoff, const fs::path &folder, bool interrupted = false) noexcept
    {
        try
        {
            lock_guard<mutex> lock(gate);
            closed = true;
            releaseLimiter();
            if (folder.empty() || !enabled) return;
            if (interrupted) valid = false;
            checkRender(GetTickCount64(), true);
            if (renderChanged)
                summary = L"Render scale changed or could not be verified. Run excluded from learning.";
            else if (limitPid && limitedSamples + standbySamples < 5)
            {
                valid = false;
                summary = L"Too few confirmed RTSS samples. Pacing history unchanged.";
            }
            if (limitPid && valid && good && limitedSamples >= 20 && primary.score.usable())
                WritePrivateProfileStringW(context.c_str(), L"ProbeBackoff", to_wstring(pacing.backoff).c_str(), file.c_str());
            // Score the two sides independently. A failed thumbnail does not
            // invalidate the measurements from the completed capture phase.
            bool saved = updateArm(selected, primary, good || handoff, handoff);
            bool savedAfter = handoff && updateArm(int(ScaleMode::Windows), after, good, false);
            scoreSaved = saved || savedAfter;
            if ((saved || savedAfter) && summary.empty())
            {
                auto &part = savedAfter ? after : primary;
                int id = savedAfter ? int(ScaleMode::Windows) : selected;
                auto &s = part.score;
                const bool useProcess = (savedAfter || !captures()) && part.processCount;
                const auto rounded = lround(10 * (useProcess ? part.processTotal / part.processCount : s.total / s.count));
                summary = wstring(modeName(id)) + L"  /  " + to_wstring(rounded / 10) + L"." +
                          to_wstring(rounded % 10) +
                          (useProcess ? L" process FPS" : L" effective FPS");
                if (renderPercent) summary += L" at " + to_wstring(renderPercent) + L"%";
                if (part.fallback) summary += L" (capture fallback)";
                if (policy == 2)
                {
                    int next = nextMode();
                    if (directLoad.constrained()) summary += L"  •  Game GPU saturated";
                    if (next >= 0) summary += L"  •  Next: " + wstring(modeName(next));
                }
            }
            else if (summary.empty())
                summary = powerDips ? L"FPS fell during a power switch. Check the charger connection."
                        : !valid ? L"Run excluded from learning after interruption or power change."
                        : !processSamples.load() && !primary.fallback && primary.invalid >= 20 ?
                          L"No reliable frame counter. Auto will prefer a measurable mode."
                        : L"No score yet. Learning needs 20 valid samples after warmup.";
            const auto tmp = folder / L"last-rates.tmp";
            ofstream log(tmp, ios::trunc);
            log << "Second,ProcessFramesPerSecond,Gpu3DPercent,AvailableMiB,GameReadMiBps,OnBattery,ModeId,"
                   "CaptureFPS,EffectiveFPS,Source,SubmitGaps65,QueueGaps,SubmitGaps100,GameGpu3DPercent,"
                   "RequestedLimit,RTSSProfileLimit,LimiterError,PagesInPerSec,PagesOutPerSec,ReclaimGuard,"
                   "Game3DBusyMsPerSubmission,PowerTransition,HeavyGpuScene,CounterPauseGuard\n"
                << fixed << setprecision(2);
            for (size_t i = 0; i < rows.size(); ++i)
            {
                const auto &s = rows[i];
                log << s.second << ',';
                if (s.rate.process >= 0) log << s.rate.process;
                log << ',' << s.load << ',' << s.free << ',' << s.reads << ',' << s.battery << ',' << s.mode << ',';
                if (s.rate.capture >= 0) log << s.rate.capture;
                log << ',';
                if (s.rate.effective >= 0) log << s.rate.effective;
                log << ',' << (s.rate.fallback ? "capture" : s.rate.process < 0 ? "unavailable" :
                               s.rate.capture >= 0 ? "min(process|capture)" : "process")
                    << ',' << s.pace.gaps << ',' << s.pace.queued << ',' << s.pace.severe << ',';
                if (s.gameGpu >= 0) log << s.gameGpu;
                log << ',' << s.requested << ',' << s.applied << ',' << s.limiterError << ',';
                if (s.pages.in >= 0) log << s.pages.in;
                log << ',';
                if (s.pages.out >= 0) log << s.pages.out;
                log << ',' << s.reclaiming << ',';
                // Only pair matching one-second intervals. Fallback PDH
                // readings can span several frame-counter samples.
                if (s.directGpu && s.rate.process > 0 && s.gameGpu >= 0)
                    log << 10.0 * s.gameGpu / s.rate.process;
                log << ',' << s.powerTransition << ',' << s.heavyScene << ',' << s.pauseGuard << '\n';
            }
            log.close();
            if (log)
                ratesSaved = MoveFileExW(tmp.c_str(), (folder / L"last-rates.csv").c_str(),
                                         MOVEFILE_REPLACE_EXISTING) != FALSE;
            if (ratesSaved && scoreSaved && valid && good && !handoff && !workloadSection.empty() &&
                selected == int(ScaleMode::Display) && online.finish(workload))
                workloadSaved = workload.save(file,workloadSection);
        }
        catch (...) {} // Optional diagnostics must never prevent restoration.
    }
};
