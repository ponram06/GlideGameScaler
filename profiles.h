#pragma once
// Game paths stay in LocalAppData. A profile is applied only when a game is selected.

struct Library
{
    fs::path file;
    vector<wstring> recent;
    void open()
    {
        PWSTR folder{};
        if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &folder)))
            return;
        file = fs::path(folder) / L"GlideGameScaler" / L"profiles.ini";
        CoTaskMemFree(folder);
        error_code ec;
        fs::create_directories(file.parent_path(), ec);
        if (ec)
        {
            file.clear();
            return;
        }
        if (!fs::exists(file, ec))
        {
            ofstream init(file, ios::binary);
            init.write("\xff\xfe", 2);
        }
        for (int i = 0; i < 10; ++i)
        {
            wchar_t path[32768]{};
            GetPrivateProfileString(L"Library", to_wstring(i).c_str(), L"", path, 32768, file.c_str());
            if (*path)
                recent.emplace_back(path);
        }
    }
    wstring key() const
    {
        // Store only an identifier in the INI section header, so paths containing brackets work.
        uint64_t id = 14695981039346656037ull;
        for (auto ch : pathName)
            id = (id ^ towlower(ch)) * 1099511628211ull;
        return L"Game" + to_wstring(id);
    }
    void resetDefaults()
    {
        scaleMode = integrated ? ScaleMode::Eco : ScaleMode::FSR1;
        adaptive = false;
        learning = defaultLearning;
        sceneryBoost = !integrated;
        antiShimmer = !integrated;
        sharpLevel = 1;
        targetFps = defaultTargetFps();
        gameBoost = true;
        ecoGuard = integrated;
        showHud = !integrated;
        autoWatch = false;
    }
    void autoTune(const wstring &path)
    {
        const int keepPolicy = learning;
        resetDefaults();
        learning = keepPolicy;
        // Eco keeps presentation buffers close to source size and avoids per-pixel shader passes.
        scaleMode = integrated ? ScaleMode::Eco : ScaleMode::FSR1;
        sceneryBoost = !integrated;
        antiShimmer = !integrated;
        sharpLevel = 1;
        gameBoost = true;
        showHud = !integrated;
        adaptive = false;
        targetFps = integrated ? defaultTargetFps() : (displayHz >= 110 ? 60 : 45);
        if (isUnchartedCollection(path))
        {
            if (integrated) scaleMode = ScaleMode::Display;
            sharpLevel = 1;
            sceneryBoost = !integrated;
            gameBoost = true;
            targetFps = defaultTargetFps();
        }
        save();
    }
    void select(const wstring &path)
    {
        pathName = path;
        resetDefaults();
        // Preserve explicit modes below. New iGPU profiles avoid a second render pass.
        if (integrated && isUnchartedCollection(path)) scaleMode = ScaleMode::Display;
        if (!file.empty())
        {
            int m = GetPrivateProfileInt(key().c_str(), L"ModeV2", -1, file.c_str());
            if (m >= 0 && m <= 5)
                scaleMode = ScaleMode(m);
            adaptive = GetPrivateProfileInt(key().c_str(), L"Resize", 0, file.c_str()) != 0;
            // Older builds wrote Observe even when users changed unrelated settings.
            // Upgrade that default once, retaining deliberate opt-outs and new overrides.
            const int legacy = GetPrivateProfileInt(key().c_str(), L"Learning", defaultLearning, file.c_str());
            const int overrideMode = GetPrivateProfileInt(key().c_str(), L"LearningV2",
                                                          legacy == 0 ? 0 : defaultLearning, file.c_str());
            learning = overrideMode >= 0 && overrideMode <= 2 ? overrideMode : defaultLearning;
            sceneryBoost = GetPrivateProfileInt(key().c_str(), L"Scenery", !integrated, file.c_str()) != 0;
            antiShimmer = GetPrivateProfileInt(key().c_str(), L"AntiShimmer", !integrated, file.c_str()) != 0;
            sharpLevel = clamp<int>(GetPrivateProfileInt(key().c_str(), L"Sharpness", 1, file.c_str()), 0, 2);
            int tf = GetPrivateProfileInt(key().c_str(), L"TargetFps", defaultTargetFps(), file.c_str());
            targetFps = (tf == 30 || tf == 36 || tf == 40 || tf == 45 || tf == 60) ? tf : defaultTargetFps();
            gameBoost = GetPrivateProfileInt(key().c_str(), L"GameBoost", 1, file.c_str()) != 0;
            ecoGuard = GetPrivateProfileInt(key().c_str(), L"EcoGuard", integrated, file.c_str()) != 0;
            showHud = GetPrivateProfileInt(key().c_str(), L"Hud", !integrated, file.c_str()) != 0;
            autoWatch = GetPrivateProfileInt(key().c_str(), L"AutoWatch", 0, file.c_str()) != 0;
        }
        erase_if(recent, [&](const auto &s) { return !_wcsicmp(s.c_str(), path.c_str()); });
        recent.insert(recent.begin(), path);
        if (recent.size() > 10)
            recent.resize(10);
        if (!file.empty())
        {
            for (size_t i = 0; i < recent.size(); ++i)
                WritePrivateProfileString(L"Library", to_wstring(i).c_str(), recent[i].c_str(), file.c_str());
        }
    }
    void save()
    {
        if (file.empty() || pathName.empty())
            return;
        WritePrivateProfileString(key().c_str(), L"ModeV2", to_wstring(int(scaleMode)).c_str(), file.c_str());
        WritePrivateProfileString(key().c_str(), L"Resize", adaptive ? L"1" : L"0", file.c_str());
        WritePrivateProfileString(key().c_str(), L"LearningV2", to_wstring(learning).c_str(), file.c_str());
        WritePrivateProfileString(key().c_str(), L"Scenery", sceneryBoost ? L"1" : L"0", file.c_str());
        WritePrivateProfileString(key().c_str(), L"AntiShimmer", antiShimmer ? L"1" : L"0", file.c_str());
        WritePrivateProfileString(key().c_str(), L"Sharpness", to_wstring(sharpLevel).c_str(), file.c_str());
        WritePrivateProfileString(key().c_str(), L"TargetFps", to_wstring(targetFps).c_str(), file.c_str());
        WritePrivateProfileString(key().c_str(), L"GameBoost", gameBoost ? L"1" : L"0", file.c_str());
        WritePrivateProfileString(key().c_str(), L"EcoGuard", ecoGuard ? L"1" : L"0", file.c_str());
        WritePrivateProfileString(key().c_str(), L"Hud", showHud ? L"1" : L"0", file.c_str());
        WritePrivateProfileString(key().c_str(), L"AutoWatch", autoWatch ? L"1" : L"0", file.c_str());
    }
    void clear()
    {
        if (file.empty())
            return;
        WritePrivateProfileString(L"Library", nullptr, nullptr, file.c_str());
        recent.clear();
        pathName.clear();
        resetDefaults();
    }
} gameLibrary;
