#pragma once

// Deterministic policy fixtures. No synthetic observations enter a real profile or FPS report.
inline int testLearning(const fs::path &dir)
{
    using namespace tune;
    fs::create_directories(dir);
#define VERIFY(condition) do { if (!(condition)) return __LINE__; } while (false)
    {
        VERIFY(prep::label(L"CHROME.EXE") && prep::label(L"Spotify.exe"));
        VERIFY(!prep::label(L"glide.exe") && !prep::label(L"chrome.exe.tmp") && !prep::label(L"tll.exe"));
        const RECT secondary{-1920,20,0,1100};
        VERIFY(DisplaySession::covers(secondary,secondary));
        VERIFY(!DisplaySession::covers({0,0,1920,1080},secondary));
        VERIFY(!DisplaySession::covers({-1920,20,-1,1100},secondary));
        VERIFY(!DisplaySession::covers({},{}));
        Training native;
        native.base = int(ScaleMode::Eco);
        native.alreadyFull = true;
        VERIFY(native.nextMode()==int(ScaleMode::Display));
        native.bandit.modes[int(ScaleMode::Display)].blocked = true;
        VERIFY(native.nextMode()==int(ScaleMode::Eco));
        GamePauses watch;
        for (int i=0;i<20;++i) VERIFY(!watch.sample(i*40,0,.01));
        VERIFY(!watch.pauses && !watch.seenAdvance);
        VERIFY(!watch.sample(800,1,.01));
        VERIFY(watch.seenAdvance);
        for (int i=1;i<=14;++i) VERIFY(watch.sample(800+40*i,1,.01)==(i>=4));
        VERIFY(watch.pauses==1 && watch.severe==1 && watch.worst==560);
        VERIFY(!watch.sample(1400,2,.01));
        VERIFY(!watch.sample(1950,2,.01)); // sampling stopped
        VERIFY(!watch.sample(1990,1,.01)); // game counter restarted
        VERIFY(!watch.advancing && watch.seenAdvance);
        for (int i=0;i<3;++i) watch.sample(2030+40*i,4+i,1.);
        VERIFY(watch.disabled && watch.pauses==1 && watch.severe==1);
    }
    {
        Workload fit;
        fit.runs = fit.gpuRuns = 2;
        fit.pair({1,30,900,40000,0},{4,5,900,2,0});
        fit.pair({1,30,900,40000,0},{2,0,900,2,0});
        fit.pair({1,30,2100,40000,0},{2,5,900,2,0});
        VERIFY(!fit.all.samples && !fit.threshold());
        for (int i=0;i<200;++i)
            fit.pair({1,30,900,i<30?14000:10000,0},{2,i<6?10.:30.,900,0,0});
        VERIFY(fit.all.samples==200 && fit.all.drops==6 && fit.threshold()==12288 && fit.saturated());
        auto file = dir / L"memory-test.ini";
        auto key = Workload::section(0,1280,720);
        VERIFY(fit.save(file,key));
        Workload copy;
        VERIFY(!copy.load(file,Workload::section(1,1280,720)));
        VERIFY(!copy.load(file,Workload::section(0,1920,1080)));
        VERIFY(copy.load(file,key) && copy.threshold()==12288 && copy.saturated());
        VERIFY(!Workload::warn(0,900,{40000,0}) && !Workload::warn(12288,900,{-1,20000}));
        VERIFY(!Workload::warn(12288,1800,{40000,0}) && Workload::warn(12288,900,{12000,288}));
        auto archive = dir / "sessions" / file.stem() / "one";
        fs::create_directories(archive);
        ofstream(archive/"last-session.txt") << "ScoreSaved=1\nRatesSaved=1\nEnd=stopped\nModeId=3\nPowerChanges=0\n"
            "OnBattery=0\nDisplayStartClient=1280x720\nDisplayLastClient=1280x720\nDisplaySizeMismatch=0\nFallback=none\n";
        ofstream rate(archive/"last-rates.csv");
        rate << "Second,ProcessFramesPerSecond,Gpu3DPercent,AvailableMiB,GameReadMiBps,OnBattery,ModeId,"
                "CaptureFPS,EffectiveFPS,Source,SubmitGaps65,QueueGaps,SubmitGaps100,GameGpu3DPercent,"
                "RequestedLimit,RTSSProfileLimit,LimiterError,PagesInPerSec,PagesOutPerSec,ReclaimGuard,"
                "Game3DBusyMsPerSubmission,PowerTransition,HeavyGpuScene\n";
        for(int i=0;i<25;++i) rate << i << ",20,99,900,5,0,3,,20,process,0,0,0,99,30,30,0,512,0,0,49.50,0,0\n";
        rate.close();
        VERIFY(!replayWorkload(file,1,1280,720));
        VERIFY(replayWorkload(file,0,1280,720) && replayWorkload(file,0,1280,720));
        VERIFY(copy.load(file,key) && copy.runs==1 && copy.gpuRuns==1 && copy.all.samples==24);
        ofstream(archive/"last-rates.csv",ios::app) << "25,,0,1000,0,0,3,,,unavailable,0,0,0,,0,0,-1,0,0,0,,0,0\n";
        VERIFY(replayWorkload(file,0,1280,720));
        VERIFY(copy.load(file,key) && copy.runs==1 && copy.all.samples==24);
        ofstream(archive/"last-rates.csv",ios::app) << "26,20,99,900,5,0,3,,20,process,0,0,0,99,30,30,0,512,0,0,49.50,0,0\n";
        VERIFY(!replayWorkload(file,0,1280,720));
        Training live;
        live.enabled = true;
        live.workloadSection = key;
        live.selected = 3;
        live.power = 0;
        live.target = 30;
        live.workload = fit;
        for(unsigned i=1; i<=61; ++i)
            live.record(i,22,-1,false,99,910,4,0,false,{},99,{5,0},false,true);
        VERIFY(live.refits == 1 && live.online.aligned == 61 && live.pageCut == 12288);
        live.file = dir / L"test-new-header.ini";
        live.finish(true,false,dir);
        VERIFY(live.ratesSaved);
        fs::copy_file(dir / "last-rates.csv", archive / "last-rates.csv", fs::copy_options::overwrite_existing);
        VERIFY(replayWorkload(file,0,1280,720));
        VERIFY(copy.load(file,key) && copy.runs==1 && copy.all.samples==60);
        ofstream(archive/"last-session.txt",ios::app) << "DisplaySizeMismatch=1\n";
        VERIFY(!replayWorkload(file,0,1280,720));
    }
    // Test profile selection as used by F8, isolated from the user's library.
    VERIFY(!hotkeyTarget(L"ChatGPT.EXE", L"", false));
    VERIFY(!hotkeyTarget(L"", L"u4.exe", false));
    VERIFY(!hotkeyTarget(L"B/u4.exe", L"A/u4.exe", true));
    VERIFY(hotkeyTarget(L"A/U4.exe", L"A/u4.exe", true));
    VERIFY(hotkeyTarget(L"B/game.exe", L"A/u4.exe", false));
    VERIFY(tightMemory(750, 7000) && tightMemory(2000, 1000));
    VERIFY(!tightMemory(-1, -1) && !tightMemory(1280, 1536));
    D3D11_RECT bars[4];
    VERIFY(letterboxBands({1920,1200},1920,1200,bars) == 0);
    VERIFY(letterboxBands({1920,1200},1920,1080,bars) == 2);
    VERIFY(bars[0].bottom == 60 && bars[1].top == 1140);
    // Odd sizes must cover every outside pixel once, with no overlap.
    for (int w = 1; w <= 9; ++w)
        for (int h = 1; h <= 7; ++h)
        {
            UINT n = letterboxBands({9,7},w,h,bars);
            for (LONG x = 0; x < 9; ++x)
                for (LONG y = 0; y < 7; ++y)
                {
                    int hits = 0;
                    for (UINT j = 0; j < n; ++j) hits += !!PtInRect(&bars[j], POINT{x,y});
                    const auto l = (9-w)/2, t = (7-h)/2;
                    VERIFY(hits == int(x < l || x >= l+w || y < t || y >= t+h));
                }
        }
    ReclaimGuard reclaim;
    VERIFY(!reclaim.update(900, {}));
    VERIFY(!reclaim.update(900, {9000, 0}));
    VERIFY(!reclaim.update(900, {0, 0}));
    VERIFY(reclaim.update(900, {0, 700}));
    for (int i=0;i<5;++i) VERIFY(reclaim.update(1900, {4000, 3000}));
    VERIFY(!reclaim.update(1900, {4000, 3000}));
    ReclaimGuard streaming;
    VERIFY(!streaming.update(1200, {10, 0}, 160));
    VERIFY(!streaming.update(2300, {9000, 0}, 160));
    VERIFY(!streaming.update(1200, {9000, 0}, -1));
    streaming = {};
    VERIFY(streaming.update(1200, {3700, 0}, 178));
    for (int i = 0; i < 5; ++i) VERIFY(streaming.update(1700, {0, 0}));
    VERIFY(!streaming.update(1700, {0, 0}));
    {
        DisplayDrops counts;
        VERIFY(!counts.add(1,30,97,1500,{0,0},0,false));
        VERIFY(counts.add(2,17,100,1300,{33222,0},176,true));
        VERIFY(!counts.add(3,31,100,1800,{0,0},0,false));
        VERIFY(!counts.add(6,15,100,1800,{0,0},0,false));
        VERIFY(!counts.add(7,28,100,1800,{0,0},0,false));
        VERIFY(!counts.add(8,-1,100,1800,{0,0},0,false));
        VERIFY(!counts.add(9,13,100,1800,{0,0},0,true));
        VERIFY(!counts.add(10,30,100,1800,{0,0},0,false));
        VERIFY(counts.add(11,19,-1,1800,{2500,0},70,false));
        VERIFY(counts.drops==2 && counts.saturated==1 && counts.pressured==1 && counts.streaming==2);
        VERIFY(counts.heavyCount==2 && counts.heavyTotal==30);
        Training::SampleLog saved;
        for (unsigned i=0;i<5000;++i) saved.push_back({i});
        const auto first = &saved[0];
        for (unsigned i=5000;i<10000;++i) saved.push_back({i});
        VERIFY(saved.size()==10000 && saved.back().second==9999 && &saved[0]==first);
        for (unsigned i=0;i<10000;++i) VERIFY(saved[i].second==i);
    }
    int gameUse = -1, totalUse = -1;
    GameGpuMeter::Snapshot baseTick{100, 200, 500};
    VERIFY(GameGpuMeter::delta(baseTick, {10000100, 7500200, 9800500}, gameUse, totalUse));
    VERIFY(gameUse == 75 && totalUse == 98);
    VERIFY(!GameGpuMeter::delta(baseTick, {10000100, 100, 9800500}, gameUse, totalUse));
    VERIFY(!GameGpuMeter::delta(baseTick, {10000100, 9700200, 5000500}, gameUse, totalUse));
    VERIFY(!GameGpuMeter::delta(baseTick, {30000100, 9700200, 9800500}, gameUse, totalUse));
    GameGpuMeter meter;
    meter.calibrate(98, 100, 97, 99);
    VERIFY(meter.enabled && meter.calibrated);
    meter.calibrate(10, 10, 99, 100);
    VERIFY(!meter.enabled && !meter.calibrated);
    meter.calibrate(0, 0, -1, -1);
    VERIFY(!meter.enabled);
    VERIFY(!DynamicRate::canRaise(28.6, 83, 83));
    VERIFY(DynamicRate::canRaise(30, 83, 83));
    VERIFY(!DynamicRate::canRaise(30, 72, 89));
    VERIFY(DynamicRate::canRaise(30, 72, 80));
    DynamicRate guarded;
    {
        DynamicRate scene;
        scene.start(true);
        scene.protectGpu = true;
        for (int i=0;i<3;++i) VERIFY(scene.update(30,75,0,false,75,false,true)==30);
        VERIFY(scene.update(29.56,82,0,false,82,false,true)==30);
        VERIFY(scene.update(31,84,0,false,84,false,true)==30);
        VERIFY(scene.deferredTrials==1);
        VERIFY(scene.update(30,78,0,false,78,false,true)==35);
        VERIFY(scene.update(30,98,0,false,98,false,true)==30 && scene.earlyReturns==1);
    }
    {
        DynamicRate learned;
        learned.start(true);
        learned.protectGpu = true;
        // The game is just inside the instantaneous limit, but five
        // consecutive samples would leave under 5% 3D capacity at 35.
        for (int i=0; i<6; ++i) VERIFY(learned.update(30,83,0,false,83,false,true)==30);
        VERIFY(learned.deferredTrials==2);
        // A loading transition must not make a 35 FPS probe look cheap.
        VERIFY(learned.update(30,47,0,false,47,false,true)==30);
        for (int i=0; i<3; ++i) VERIFY(learned.update(30,78,0,false,78,false,true)==30);
        VERIFY(learned.update(30,78,0,false,78,false,true)==35);
        VERIFY(learned.update(35,98,0,false,98,false,true)==35);
        VERIFY(learned.update(35,91,0,false,91,false,true)==35);
        VERIFY(learned.update(35,98,0,false,98,false,true)==35);
        VERIFY(learned.update(34,99,0,false,99,false,true)==30);
        VERIFY(learned.earlyReturns==1);
        for (int i=0; i<20; ++i) VERIFY(learned.update(21,100,0,false,100,false,true,true)==30);
        VERIFY(learned.budget.heavy==20 && learned.budget.heavySlow==20);
        VERIFY(learned.budget.slow==20 && learned.budget.intervals==35);
        VERIFY(learned.update(30,80,0,false,80,true,true)==30 && !learned.budget.length);
        for (int i=0; i<5; ++i) learned.update(-1,0,0);
        VERIFY(learned.cap==0 && learned.update(36,50,0,false,50,false,true)==30);
    }
    DynamicRate holding;
    for(int i=0;i<8;++i) VERIFY(holding.update(34.5,99,0,true,100,false,true)==35);
    VERIFY(holding.update(24,100,0,true,100,false,true)==30);
    DynamicRate sudden;
    VERIFY(sudden.update(35, 99, 0, false, 99, false, true) == 35);
    VERIFY(sudden.update(26, 99, 0, false, 99, false, true) == 30);
    DynamicRate edge;
    VERIFY(edge.update(35, 98, 0, false, 98, false, true) == 35);
    VERIFY(edge.update(32, 98, 0, false, 98, false, true) == 35);
    VERIFY(edge.update(32, 99, 0, false, 99, false, true) == 30);
    DynamicRate stale;
    VERIFY(stale.update(20, 100, 0, false, 100) == 35);
    VERIFY(stale.update(20, 60, 0, false, 100, false, true) == 35);
    guarded.start(true);
    for (int i=0;i<100;++i) VERIFY(guarded.update(30, 98, 0) == 30);
    for (int i=0;i<10;++i) VERIFY(guarded.update(30, 70, 0, true) == 30);
    for (int i=0;i<5;++i) guarded.update(30, 78, 0);
    VERIFY(guarded.cap == 35);
    VERIFY(guarded.update(32, 95, 0, true) == 35);
    for (int i=0;i<2;++i) guarded.update(31, 95, 0, true);
    VERIFY(guarded.cap == 30);
    DynamicRate dynamic;
    VERIFY(dynamic.update(14, 100, 3) == 35);
    for(int i=0;i<3;++i) dynamic.update(35, 90, 0);
    VERIFY(dynamic.update(23, 99, 0) == 35);
    VERIFY(dynamic.update(26, 99, 0) == 30);
    for(int i=0;i<10;++i) dynamic.update(30, 100, 0);
    VERIFY(dynamic.cap == 30);
    for(int i=0;i<5;++i) dynamic.update(30, 82, 0);
    VERIFY(dynamic.cap == 35);
    for(int i=0;i<3;++i) dynamic.update(25, 100, 0);
    VERIFY(dynamic.cap == 30 && dynamic.backoff == 1);
    for(int i=0;i<10;++i) dynamic.update(30, 100, 0);
    VERIFY(dynamic.cap == 30);
    for(int i=0;i<5;++i) dynamic.update(-1, 100, 0);
    VERIFY(dynamic.cap == 0 && dynamic.update(40, 60, 0) == 35);
    DynamicRate afterPause;
    afterPause.start(true);
    for (int i = 0; i < 5; ++i) afterPause.update(-1, 0, 0);
    VERIFY(afterPause.update(1.97, 13, 0) == 0);
    VERIFY(afterPause.update(14.76, 91, 0) == 0);
    VERIFY(afterPause.update(28, 100, 0) == 0);
    VERIFY(afterPause.update(29, 96, 0) == 30);
    LimitState mock{};
    mock.ready = 1;
    mock.heartbeat = LONG(GetTickCount());
    limiter = &mock;
    Training paced;
    paced.enabled = true;
    paced.limitPid = 500;
    paced.target = 30;
    paced.engageLimiter();
    VERIFY(mock.pid == 500 && mock.target == 35);
    mock.applied = 35;
    for(int i=0;i<3;++i) paced.record(i,24,-1,false,100,1800,0,0,false,{});
    VERIFY(mock.target == 30 && paced.rows.back().applied == 35);
    mock.applied = 30;
    for(int i=0;i<8;++i) paced.record(i,30,-1,false,98,1800,0,0,false,{},75);
    VERIFY(mock.target == 30);
    for(int i=0;i<5;++i) paced.record(i,30,-1,false,75,1800,0,0,false,{});
    VERIFY(mock.target == 35 && paced.rows.back().applied == 30);
    paced.finish(true,false,{});
    VERIFY(!mock.pid && !mock.target);
    {
        Training first;
        first.enabled = first.counterReady = true;
        first.policy = 2;
        first.selected = int(ScaleMode::Display);
        first.power = 0;
        first.limitPid = 503;
        first.workloadSection = L"new-game";
        first.engageLimiter(true);
        VERIFY(mock.target==30 && !first.pacing.standby);
        mock.applied = 30;
        for (unsigned i=1;i<24;++i)
            first.record(i,19,-1,false,99,1750,0,0,false,{},99,{0,0},false,true);
        VERIFY(mock.target==30 && first.directLoad.inScene);
        first.record(24,19,-1,false,99,1750,0,0,false,{},99,{0,0},false,true);
        VERIFY(!mock.target && first.pacing.standby && first.pacing.releases==1);
        first.finish(true,false,{});
    }
    {
        Training low;
        low.enabled = low.counterReady = low.priorSaturated = true;
        low.policy = 2;
        low.selected = int(ScaleMode::Display);
        low.power = 0;
        low.file = modelFile(dir,L"standby");
        low.context = low.workloadSection = L"standby-fixture";
        low.limitPid = 502;
        mock.applied = 0;
        low.engageLimiter();
        VERIFY(mock.target == 0 && mock.pid == 502 && low.pacing.standby);
        low.record(1,39,-1,false,75,1700,0,0,false,{},75,{0,0},false,true,true);
        VERIFY(low.busyScene && low.rows.back().pauseGuard && !low.rows.back().powerTransition);
        VERIFY(!mock.target && low.pacing.standby);
        for (unsigned i=2;i<=40;++i)
            low.record(i,18,-1,false,99,1700,0,0,false,{},99,{0,0},false,true);
        VERIFY(mock.target==0 && low.standbySamples==40 && !low.limitedSamples);
        low.finish(true,false,dir);
        VERIFY(low.scoreSaved && low.workloadSaved && !mock.pid);
        DynamicRate relief;
        relief.standbyAllowed = true;
        relief.start(true);
        for(int i=0;i<14;++i) VERIFY(relief.update(20,99,0,false,99,false,true,true)==30);
        VERIFY(relief.update(19,99,0,false,99,false,false,true)==30 && !relief.slowRun);
        for(int i=0;i<15;++i) relief.update(20,99,0,false,99,false,true,true);
        VERIFY(!relief.cap && relief.standby && relief.releases==1);
        VERIFY(!relief.update(29,99,0) && !relief.update(30,99,0));
        VERIFY(!relief.update(-1,0,0) && !relief.recovery);
        VERIFY(!relief.update(29,99,0) && !relief.update(30,99,0));
        VERIFY(!relief.update(32,99,0) && !relief.update(30,99,0));
        VERIFY(relief.update(29,98,0)==30 && !relief.standby);
        relief.beginStandby();
        VERIFY(relief.update(38,100,0)==30);
    }
    {
        Training stream;
        stream.enabled = true;
        stream.selected = int(ScaleMode::Display);
        stream.power = 0;
        stream.limitPid = 501;
        stream.priorSaturated = true;
        stream.workloadSection = L"fixture";
        stream.pageCut = 12288;
        stream.engageLimiter(true);
        mock.applied = 30;
        for (unsigned i=1;i<=15;++i)
        {
            const bool reading = i==5, warning = i==10;
            stream.record(i,30,-1,false,75,warning?1300:1900,reading?100:0,0,false,{},75,
                          {reading?3000:warning?12500:0,0},false,true);
            VERIFY(mock.target == (i==15 ? 35 : 30));
        }
        stream.finish(true,false,{});
    }
    limiter = nullptr;
    DynamicRate transition;
    for (int i = 0; i < 5; ++i) VERIFY(transition.update(2, 99, 0, false, 100, true) == 35);
    for (int i = 0; i < 5; ++i) transition.update(-1, 99, 0, false, 100, true);
    VERIFY(transition.cap == 0);
    Training unplug;
    unplug.enabled = true;
    unplug.selected = 3;
    unplug.lastPower = unplug.power = 0;
    for (int i = 0; i < 6; ++i)
    {
        unplug.observePower(1);
        unplug.record(i, i < 2 ? 2 : 25, -1, false, 100, 1400, 0, 1, false, {}, 100, {}, false, true);
    }
    VERIFY(!unplug.valid && unplug.powerDips == 2 && unplug.directLoad.polls == 1);
    VERIFY(unplug.rows[4].powerTransition && !unplug.rows[5].powerTransition);
    unplug.finish(true, false, dir);
    VERIFY(unplug.ratesSaved);
    {
        ifstream check(dir / L"last-rates.csv");
        string line;
        VERIFY(getline(check, line) && line.ends_with("Game3DBusyMsPerSubmission,PowerTransition,HeavyGpuScene,CounterPauseGuard"));
        for (int i = 0; i < 6; ++i) VERIFY(getline(check, line));
        VERIFY(line.ends_with(",40.00,0,0,0"));
    }
    Library library;
    library.file = dir / L"profiles.ini";
    integrated = true;
    library.select(L"A\\tll.exe");
    VERIFY(scaleMode == ScaleMode::Display && learning == 2 && !adaptive);
    scaleMode = ScaleMode::Windows;
    library.save();
    library.select(L"A\\tll.exe");
    VERIFY(scaleMode == ScaleMode::Windows);
    library.select(L"A\\u4.exe");
    VERIFY(scaleMode == ScaleMode::Display);
    {
        StallLog monitor;
        monitor.mode = ScaleMode::Display;
        VERIFY(monitor.needFootprint(1000) && !monitor.needFootprint(15999));
        VERIFY(monitor.needFootprint(16000));
        monitor.training.busyScene = true;
        VERIFY(!monitor.needFootprint(31000) && monitor.needFootprint(76000));
        monitor.training.busyScene = false;
        monitor.lastFootprint = 16000;
        monitor.benchmark = true;
        VERIFY(monitor.needFootprint(17000));
        monitor.benchmark = false;
        monitor.mode = ScaleMode::Eco;
        VERIFY(monitor.needFootprint(18000));
    }
    library.select(L"A\\game.exe");
    VERIFY(learning == 2 && scaleMode == ScaleMode::Eco && targetFps == 30 && ecoGuard && !autoWatch);
    auto section = library.key();
    VERIFY(WritePrivateProfileString(section.c_str(), L"Learning", L"1", library.file.c_str()));
    VERIFY(WritePrivateProfileString(section.c_str(), L"ModeV2", L"3", library.file.c_str()));
    library.select(L"A\\game.exe");
    VERIFY(learning == 2 && scaleMode == ScaleMode::Display);
    learning = 1;
    library.save();
    library.select(L"B\\game.exe");
    VERIFY(learning == 2 && scaleMode == ScaleMode::Eco);
    library.autoTune(pathName);
    VERIFY(learning == 2);
    library.select(L"A\\game.exe");
    VERIFY(learning == 1 && scaleMode == ScaleMode::Display);
    learning = 0;
    library.save();
    library.select(L"B\\game.exe");
    VERIFY(learning == 2);
    library.select(L"A\\game.exe");
    VERIFY(learning == 0);
    Counter c;
    VERIFY(c.read(100, 15) < 0);
    VERIFY(c.read(1100, 45) == 30);
    VERIFY(c.read(2100, 2) < 0);
    VERIFY(c.read(5100, 99) < 0);
    VERIFY(c.read(6100, 99) == 0);
    Score steady, uneven, idle;
    for (int n = 0; n < 20; ++n)
    {
        VERIFY(!steady.usable());
        steady.add(30, 30);
        uneven.add(n % 2 ? 14 : 46, 30);
        idle.add(0, 30);
    }
    VERIFY(steady.usable() && !idle.usable() && steady.reward() > uneven.reward() && uneven.dips == 10);
    Score sustained, scattered;
    for (int i = 0; i < 30; ++i)
    {
        sustained.add(i < 10 ? 24 : 30, 30);
        scattered.add(i % 3 == 0 ? 24 : 30, 30);
    }
    VERIFY(sustained.lowSamples == 10 && sustained.longestLow == 10);
    VERIFY(scattered.longestLow == 1 && sustained.reward() < scattered.reward());
    auto cfg = dir / L"Uncharted4_data" / L"screeninfo.cfg";
    fs::create_directories(cfg.parent_path());
    const string detail = "FSR2=0\r\nDLSS=0\r\nHDRRendering=0\r\nRenderScaleMenuValue=4.000000\r\n"
                          "RenderScaleUserValue=4.000000\r\nVSync=1\r\nPostResizeResolutionScalar=0.800000";
    VERIFY(renderTrial::supported(dir / "U4.exe") && !renderTrial::supported(dir / "game.exe"));
    VERIFY(isUnchartedCollection(dir / "TLL.exe") && isLostLegacy(dir / "TLL-L.exe"));
    VERIFY(!isUnchartedCollection(dir / "other-tll.exe") && !renderTrial::supported(dir / "tll.exe"));
    VERIFY(renderTrial::cacheFolder(dir, "tll.exe") == dir / "Naughty Dog" / "TheLostLegacy" / "psolibs");
    VERIFY(renderTrial::cacheFolder(dir, "u4.exe") == dir / "Naughty Dog" / "Uncharted4" / "psolibs");
    VERIFY(renderTrial::percent(detail) == 80);
    VERIFY(renderTrial::percent(detail + "\nFSR2=0") == 0);
    VERIFY(renderTrial::convert("FSR2=1\n" + detail, false).empty());
    VERIFY(renderTrial::convert("bad data", false).empty());
    VERIFY(renderTrial::freeMiB(dir) >= 0);
    ofstream(cfg, ios::binary) << detail;
    Training mixedScale;
    mixedScale.renderFile = cfg;
    mixedScale.renderPercent = 80;
    mixedScale.enabled = true;
    mixedScale.file = modelFile(dir,L"mixed");
    mixedScale.context = L"mixed-scale";
    mixedScale.loadRenderProfile();
    VERIFY(mixedScale.context == L"mixed-scale-render80");
    mixedScale.checkRender(1,false);
    VERIFY(mixedScale.lastRenderPercent==80 && !mixedScale.renderChanged);
    for (int i=0;i<30;++i) mixedScale.record(i,30,-1,false,99,1800,0,0,false,{});
    VERIFY(renderTrial::exchangeScale(cfg, false));
    mixedScale.finish(true,false,dir);
    VERIFY(mixedScale.renderChanged && mixedScale.lastRenderPercent==70 &&
           !mixedScale.scoreSaved && !mixedScale.workloadSaved && mixedScale.ratesSaved);
    auto reduced = renderTrial::read(cfg);
    VERIFY(renderTrial::percent(reduced) == 70);
    VERIFY(renderTrial::percent(renderTrial::read(renderTrial::settings(dir / "tll.exe"))) == 70);
    VERIFY(renderTrial::read(renderTrial::backup(cfg)) == detail);
    VERIFY(!renderTrial::exchangeScale(cfg, false));
    ofstream(cfg, ios::binary | ios::app) << "\r\nWindowX=12";
    VERIFY(renderTrial::exchangeScale(cfg, true));
    VERIFY(renderTrial::read(cfg) == detail + "\r\nWindowX=12");
    VERIFY(!fs::exists(renderTrial::backup(cfg)));
    VERIFY(renderTrial::exchangeScale(cfg, false));
    ofstream(cfg) << "FSR2=1\n";
    VERIFY(!renderTrial::exchangeScale(cfg, true) && fs::exists(renderTrial::backup(cfg)));
    ofstream(cfg) << "VSync=1\nFPSLimit=1\n";
    VERIFY(syncedFrameLimit(dir / "u4.exe") == 30);
    VERIFY(syncedFrameLimit(dir / "tll.exe") == 30);
    VERIFY(!syncedFrameLimit(dir / "other.exe"));
    ofstream(cfg) << "VSync=0\nFPSLimit=1\n";
    VERIFY(!syncedFrameLimit(dir / "u4.exe"));
    ofstream(cfg) << "VSync=1\nFPSLimit=0\n";
    VERIFY(!syncedFrameLimit(dir / "u4.exe"));
    VERIFY(!syncedFrameLimit(dir / "tll.exe"));
    DEVMODEW desktop{}, candidate{};
    const string normal720 = "DisplayMode=0\nAspectRatioMode=2\nResolutionWidth=1280\nResolutionHeight=720\n";
    const string desktop1171 = "DisplayMode=0\nAspectRatioMode=2\nResolutionWidth=1920\nResolutionHeight=1171\n";
    VERIFY(renderTrial::known720Window(normal720, ""));
    VERIFY(renderTrial::known720Window(desktop1171, normal720));
    VERIFY(!renderTrial::known720Window(desktop1171, ""));
    VERIFY(!renderTrial::known720Window("DisplayMode=1\n" + desktop1171, normal720));
    const string clipped = "DisplayMode=0\nAspectRatioMode=2\nResolutionWidth=1280\nResolutionHeight=";
    VERIFY(renderTrial::known720Window(clipped+"636",normal720));
    VERIFY(renderTrial::known720Window(clipped+"695",normal720));
    VERIFY(!renderTrial::known720Window(clipped+"636",""));
    VERIFY(!renderTrial::known720Window(clipped+"640",normal720));
    VERIFY(!renderTrial::known720Window(clipped+"636\nResolutionHeight=720",normal720));
    VERIFY(!DisplaySession::shortened720({1280,640}));
    VERIFY(!DisplaySession::shortened720({1024,636}));
    VERIFY(DisplaySession::desktopSized({1920,1171},{1920,1200}));
    VERIFY(!DisplaySession::desktopSized({1920,1080},{1920,1200}));
    VERIFY(!DisplaySession::desktopSized({1920,1200},{1920,1200}));
    VERIFY(!DisplaySession::desktopSized({1600,900},{1920,1200}));
    // Exercise real non-client margins without showing a window or switching monitors.
    // The real desktop may already be at 720p. Permit the hidden fixture
    // to emulate a larger desktop without changing the user's video mode.
    WNDCLASSW geometry{};
    geometry.hInstance = GetModuleHandleW(nullptr);
    geometry.lpszClassName = L"GlideHiddenGeometryFixture";
    geometry.lpfnWndProc = [](HWND w, UINT msg, WPARAM wp, LPARAM lp) -> LRESULT {
        if (msg == WM_GETMINMAXINFO)
        {
            reinterpret_cast<MINMAXINFO *>(lp)->ptMaxTrackSize = {4096, 4096};
            return 0;
        }
        return DefWindowProcW(w, msg, wp, lp);
    };
    VERIFY(RegisterClassW(&geometry));
    HWND fixture = CreateWindowExW(0, geometry.lpszClassName, L"Glide geometry test", WS_OVERLAPPEDWINDOW,
                                   60, 60, 920, 620, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    VERIFY(fixture && !IsWindowVisible(fixture));
    DWORD owner = GetCurrentProcessId();
    RECT oldOuter{}, oldClient{}, checkClient{};
    VERIFY(GetWindowRect(fixture, &oldOuter) && GetClientRect(fixture, &oldClient));
    VERIFY(!DisplaySession::place(fixture, owner + 1, {0,0}, {1920,1171}));
    VERIFY(DisplaySession::place(fixture, owner, {-100,0}, {1920,1171}));
    VERIFY(GetClientRect(fixture, &checkClient) && checkClient.right == 1920 && checkClient.bottom == 1171);
    VERIFY(DisplaySession::recoverDesktopSize(fixture, owner, {0,0,1920,1200}) == DisplaySession::Recovery::Corrected);
    VERIFY(GetClientRect(fixture, &checkClient) && checkClient.right == 1280 && checkClient.bottom == 720);
    VERIFY(DisplaySession::recoverDesktopSize(fixture, owner, {0,0,1920,1200}) == DisplaySession::Recovery::Skipped);
    for (int height : {636,695})
    {
        VERIFY(DisplaySession::place(fixture,owner,{200,160},{1280,height}));
        VERIFY(DisplaySession::recoverDesktopSize(fixture,owner,{0,0,1920,1200}) == DisplaySession::Recovery::Corrected);
        POINT point{};
        VERIFY(ClientToScreen(fixture,&point) && point.x == 320 && point.y == 240);
        VERIFY(GetClientRect(fixture,&checkClient) && checkClient.right == 1280 && checkClient.bottom == 720);
        VERIFY(DisplaySession::alignClient(fixture,owner,{0,0},{1280,720}));
        point = {};
        VERIFY(ClientToScreen(fixture,&point) && !point.x && !point.y);
    }
    VERIFY(DisplaySession::restoreWindow(fixture, owner, oldOuter, oldClient));
    VERIFY(GetClientRect(fixture, &checkClient) && EqualRect(&oldClient, &checkClient));
    VERIFY(!IsWindowVisible(fixture) && DestroyWindow(fixture));
    VERIFY(UnregisterClassW(geometry.lpszClassName, geometry.hInstance));
    desktop.dmDisplayFrequency = 144;
    desktop.dmPelsWidth = 1280;
    desktop.dmPelsHeight = 720;
    desktop.dmBitsPerPel = 32;
    candidate = desktop;
    candidate.dmDisplayFrequency = 120;
    VERIFY(DisplaySession::betterCadence(desktop, candidate, 30, 0));
    VERIFY(!DisplaySession::betterCadence(desktop, candidate, 0, 0));
    candidate.dmPelsWidth = 1024;
    VERIFY(!DisplaySession::betterCadence(desktop, candidate, 30, 0));
    candidate.dmPelsWidth = 1280;
    candidate.dmDisplayFrequency = 60;
    VERIFY(!DisplaySession::betterCadence(desktop, candidate, 30, 0));
    Pressure stress;
    VERIFY(!stress.update(22, 30, 100, 2000));
    VERIFY(!stress.update(22, 30, 100, 2000));
    VERIFY(stress.update(22, 30, 100, 2000));
    for (int n = 0; n < 4; ++n)
        VERIFY(stress.update(31, 30, 60, 2000));
    VERIFY(!stress.update(31, 30, 60, 2000));
    Bandit b;
    VERIFY(b.choose(3, true) == 3);
    b.modes[3].observe(.68);
    VERIFY(b.choose(3, true) == 5);
    b.modes[5].observe(.45);
    VERIFY(b.choose(3, true) == 4);
    b.modes[4].observe(.96);
    VERIFY(b.choose(3, true) == 4);
    b.modes[4].blocked = true;
    VERIFY(b.choose(3, true) == 1);
    b.modes[1].observe(.1);
    VERIFY(b.choose(3, true) == 3);
    VERIFY(b.choose(5, true) == 5); // Cannot explore Display, FSR or Flow.
    b.modes[1].blocked = b.modes[5].blocked = true;
    VERIFY(b.choose(5, true) == -1);

    Training t;
    t.enabled = t.counterReady = true;
    t.policy = 1;
    t.base = t.selected = 5;
    t.context = L"fixture-AC";
    t.file = modelFile(dir, L"first");
    t.primary.score = steady;
    t.finish(true, false, dir);
    Training copy;
    copy.context = t.context;
    copy.file = t.file;
    copy.load();
    VERIFY(copy.bandit.modes[5].runs == 1 && copy.bandit.modes[5].mean == 1);
    Training scaleTest;
    scaleTest.file = t.file;
    scaleTest.context = t.context;
    scaleTest.renderPercent = 70;
    scaleTest.limitPid = 123;
    VERIFY(WritePrivateProfileStringW(L"fixture-AC-dynamic35", L"Fast Sharp", L"1,7200,1,0,0,0", t.file.c_str()));
    scaleTest.loadRenderProfile();
    VERIFY(scaleTest.context == L"fixture-AC-render70");
    VERIFY(scaleTest.bandit.modes[1].blocked && !scaleTest.bandit.modes[5].runs);
    Training trial;
    trial.enabled = trial.counterReady = true;
    trial.policy = 2;
    trial.base = trial.selected = 3;
    trial.context = t.context;
    trial.file = modelFile(dir, L"auto");
    trial.primary.score = uneven;
    trial.finish(true, false, dir);
    VERIFY(trial.summary.find(L"Next: Eco") != wstring::npos);
    Training replay;
    replay.context = trial.context;
    replay.file = trial.file;
    replay.load();
    VERIFY(replay.bandit.choose(3, true) == 5);
    replay.base = 3;
    replay.syncedLimit = 30;
    VERIFY(replay.nextMode() == 3);
    // A slow game at GPU saturation must not trigger capture experiments.
    // Cached system readings and unrelated busy applications do not count.
    Training direct;
    direct.context = trial.context;
    direct.file = modelFile(dir, L"direct");
    direct.base = direct.selected = 3;
    direct.enabled = true;
    direct.policy = 2;
    direct.target = 30;
    for (unsigned i = 0; i < 30; ++i)
        direct.record(i, 21, -1, false, 100, 2200, 2, 0, false, {}, i % 6 ? -1 : 99);
    VERIFY(direct.directLoad.polls == 5 && direct.directLoad.constrained());
    direct.finish(true, false, dir);
    Training heavy;
    heavy.context = direct.context;
    heavy.file = direct.file;
    heavy.base = heavy.selected = 3;
    heavy.enabled = true;
    heavy.policy = 2;
    heavy.load();
    VERIFY(heavy.nextMode() == 3 && heavy.bandit.modes[3].gpuLimited);
    heavy.bandit.modes[3].blocked = true;
    VERIFY(heavy.nextMode() != 3);
    heavy.bandit.modes[3].blocked = false;
    for (unsigned i = 0; i < 30; ++i)
        heavy.record(i, 24, -1, false, 100, 2200, 2, 0, false, {}, i % 3 ? -1 : 40);
    heavy.finish(true, false, dir);
    VERIFY(!heavy.bandit.modes[3].gpuLimited && heavy.nextMode() == 5);
    for (unsigned n : {8u, 12u})
    {
        Training brief;
        brief.enabled = brief.counterReady = true;
        brief.policy = 2;
        brief.base = brief.selected = 3;
        brief.context = L"short-" + to_wstring(n);
        brief.file = modelFile(dir, L"short");
        brief.bandit.modes[3].observe(.8);
        VERIFY(brief.saveArm());
        for (unsigned i = 1; i <= n; ++i)
            brief.record(i, 14, -1, false, 100, 1350, 3, 0, false, {}, 99, {}, false, true);
        brief.finish(true, false, dir);
        VERIFY(!brief.scoreSaved && brief.shortWarningSaved == (n == 12));
        Training reload;
        reload.file = brief.file;
        reload.context = brief.context;
        reload.load();
        const auto &arm = reload.bandit.modes[3];
        VERIFY(arm.runs == 1 && arm.mean == .8 && arm.gpuLimited == (n == 12));
    }
    Training sections;
    sections.enabled = sections.counterReady = true;
    sections.policy = 2;
    sections.target = 30;
    sections.selected = sections.base = 3;
    sections.file = modelFile(dir, L"sections");
    sections.context = L"isolated";
    for (unsigned i = 1; i <= 40; ++i)
    {
        bool slow = i > 20 && i <= 30 && i != 24 && i != 27;
        sections.record(i, slow ? 21 : 30, -1, false, 100, 1800, 3, 0, false, {}, slow ? 98 : 70, {}, false, true);
        if (i == 30) VERIFY(sections.directLoad.inScene && sections.rows.back().heavyScene);
        if (i == 34) VERIFY(!sections.directLoad.inScene);
    }
    VERIFY(sections.directLoad.scenes == 1 && sections.directLoad.constrained());
    sections.finish(true, false, dir);
    VERIFY(sections.bandit.modes[3].gpuLimited && sections.nextMode() == 3);
    DirectLoad split;
    for (unsigned i = 1; i <= 50; ++i) split.add(50, 30, 30, i, true);
    for (unsigned i = 51; i <= 56; ++i) split.add(99, 21, 30, i, true);
    split.add(-1, 21, 30, 57, false);
    for (unsigned i = 58; i <= 63; ++i) split.add(99, 21, 30, i, true);
    for (unsigned i = 70; i <= 75; ++i) split.add(99, 21, 30, i, true);
    for (unsigned i = 76; i <= 85; ++i) split.add(99, 21, 30, i, false);
    VERIFY(!split.scenes && !split.constrained());
    StallLog polling;
    polling.mode = ScaleMode::Display;
    polling.busyPolls = 3;
    VERIFY(polling.gpuInterval() == 5900);
    polling.mode = ScaleMode::Eco;
    VERIFY(polling.gpuInterval() == 2900);
    Training other;
    other.context = L"fixture-battery";
    other.file = t.file;
    other.load();
    VERIFY(!other.bandit.modes[5].runs);
    other.context = t.context;
    other.file = modelFile(dir, L"second");
    other.load();
    VERIFY(!other.bandit.modes[5].runs);
    other.counterReady = other.enabled = true;
    other.primary.score = steady;
    other.finish(true, true, dir);
    VERIFY(fs::exists(other.file));
    Training failed;
    failed.context = t.context;
    failed.file = other.file;
    failed.counterReady = failed.enabled = true;
    failed.policy = 2;
    failed.base = 5;
    failed.selected = 4;
    failed.finish(false, false, dir);
    other.load();
    VERIFY(other.bandit.modes[4].blocked && !other.bandit.modes[4].runs);
    VERIFY(other.bandit.modes[4].automaticBlock);
    other.bandit.modes[4].observe(.9);
    VERIFY(!other.bandit.modes[4].blocked);
    Training interrupted;
    interrupted.file = modelFile(dir, L"interrupted");
    interrupted.context = t.context;
    interrupted.enabled = true;
    interrupted.base = interrupted.selected = 3;
    interrupted.policy = 2;
    interrupted.bandit.modes[3] = {6, .9446};
    interrupted.finish(false, false, dir, true);
    VERIFY(!interrupted.bandit.modes[3].blocked && interrupted.nextMode() == 3);
    Bandit congested;
    congested.modes[3] = {6, .9446, true};
    congested.modes[5] = {1, .70};
    congested.modes[4].noSignal = true;
    congested.modes[1] = {1, .6205};
    congested.modes[3].observe(.96);
    VERIFY(congested.modes[3].blocked);
    VERIFY(congested.underPressure(3, 1, false, true) == 5);
    congested.modes[3].blocked = false;
    VERIFY(congested.choose(3, true) == 3);
    VERIFY(congested.underPressure(3, 1, true, false) == 3);
    VERIFY(congested.underPressure(3, 4, false, true) == 3);
    VERIFY(congested.underPressure(3, 4, true, false) == 4);
    VERIFY(congested.underPressure(5, 4, false, true) == 4);
    congested.modes[3].blocked = true;
    VERIFY(congested.underPressure(3, 4, false, true) == 4);
    congested.modes[3].blocked = false;
    VERIFY(congested.underPressure(5, 1, false, true) == 5);
    VERIFY(congested.underPressure(5, 1, false, false) == 1);
    Score congestedScore;
    congestedScore.count = 1696;
    congestedScore.utility = .6205 * 1696;
    congestedScore.total = 28.66 * 1696;
    congestedScore.lowSamples = 692;
    congestedScore.queued = 2657;
    VERIFY(congested.rescue(1, congestedScore, 0, 0) == 5);
    congestedScore.queued = 0;
    VERIFY(congested.rescue(1, congestedScore, 0, 0) == -1);
    VERIFY(measure(0, 25, true).fallback && measure(0, 25, true).process < 0);
    VERIFY(measure(-1, 26, true).effective == 26);
    VERIFY(measure(58, 27, true).effective == 27);
    VERIFY(measure(23, 29, true).effective == 23);
    VERIFY(measure(0, 27, false).effective < 0);
    VERIFY(measure(59, 0, true).effective == 0);
    Pace stall, upstream;
    stall.observe(41.7, 69.5, 52);
    upstream.observe(111, 111, 0);
    VERIFY(stall.gaps == 1 && stall.queued == 1 && !upstream.queued && upstream.severe == 1);
    EcoPressure recurring, isolated;
    for (int i = 0; i < 11; ++i)
    {
        VERIFY(!recurring.recurring(i%2, 99, 1500, true));
        VERIFY(!isolated.recurring(i == 2 ? 10 : 0, 100, 120, true));
    }
    VERIFY(recurring.recurring(0, 99, 100, true));
    VERIFY(!isolated.recurring(0, 100, 120, true));
    VERIFY(!recurring.recurring(1, 99, 5000, true));
    Bandit live;
    live.modes[5].observe(.94);
    VERIFY(live.rescue(4, uneven, 0, 0) == 5);
    VERIFY(live.rescue(4, steady, 0, 0) == -1);
    VERIFY(live.rescue(3, uneven, 0, 0) == -1);
    VERIFY(live.rescue(4, {}, 19, 19) == -1);
    VERIFY(live.rescue(4, {}, 20, 20) == 5);
    live.modes[5].blocked = true;
    VERIFY(live.rescue(4, uneven, 0, 0) == -1);
    Training fall;
    fall.file = modelFile(dir, L"fallback");
    fall.context = t.context;
    fall.enabled = true;
    fall.policy = 2;
    fall.base = 3;
    fall.selected = 5;
    VERIFY(WritePrivateProfileStringW(fall.context.c_str(), L"Display", L"1,8945,0", fall.file.c_str()));
    fall.load();
    VERIFY(fall.bandit.choose(3, true) == 3);
    for (int i = 0; i < 300; ++i)
        fall.record(i, 0, 30, true, 100, 2200, 4, 0, false, stall);
    VERIFY(fall.primary.fallback == 300 && !fall.processSamples && fall.rows.size() == 300);
    VERIFY(fall.primary.score.reward() < steady.reward());
    for (int i = 300; i < 330; ++i)
        fall.record(i, 26, 0, false, 80, 2200, 4, 0, true, {});
    fall.finish(true, true, dir);
    VERIFY(fall.ratesSaved && fall.after.score.count == 30);
    Training resume;
    resume.file = fall.file;
    resume.context = fall.context;
    resume.load();
    VERIFY(resume.bandit.modes[4].runs == 1 && resume.bandit.modes[5].runs == 1);
    VERIFY(resume.bandit.choose(3, true) == 3);
    resume.enabled = true;
    resume.policy = 2;
    resume.base = resume.selected = 4;
    for (int i = 0; i < 25; ++i)
        resume.record(i, 0, 0, false, 100, 2200, 4, 0, false, {});
    resume.finish(true, false, dir);
    resume.load();
    VERIFY(resume.bandit.modes[4].noSignal && resume.bandit.choose(4, true) != 4);
    // Check rollover using only private fixture data.
    StallLog history;
    history.open(dir, ScaleMode::Eco, false, false, nullptr);
    for (int i = 1; i <= 601; ++i)
    {
        history.submitted(i*80., i*80., 0);
        if (i == 301) history.checkpoint();
    }
    history.checkpoint("stopped");
    VERIFY(history.logged == 600 && !history.logError);
    ifstream log(history.archive / "last-stalls.csv");
    string row;
    int records = 0;
    while (getline(log, row)) ++records;
    VERIFY(records == 601);
#undef VERIFY
    return 0;
}
