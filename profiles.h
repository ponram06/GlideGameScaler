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
    void select(const wstring &path)
    {
        pathName = path;
        if (file.empty())
            return;
        int mode = GetPrivateProfileInt(key().c_str(), L"Mode", integrated ? 0 : 1, file.c_str());
        compositor = mode == 0;
        blend = mode == 2;
        sharp = mode == 3;
        adaptive = GetPrivateProfileInt(key().c_str(), L"Resize", 0, file.c_str()) != 0;
        erase_if(recent, [&](const auto &s) { return !_wcsicmp(s.c_str(), path.c_str()); });
        recent.insert(recent.begin(), path);
        if (recent.size() > 10)
            recent.resize(10);
        for (size_t i = 0; i < recent.size(); ++i)
            WritePrivateProfileString(L"Library", to_wstring(i).c_str(), recent[i].c_str(), file.c_str());
    }
    void save()
    {
        if (file.empty() || pathName.empty())
            return;
        WritePrivateProfileString(key().c_str(), L"Mode",
                                  compositor ? L"0"
                                  : blend    ? L"2"
                                  : sharp    ? L"3"
                                             : L"1",
                                  file.c_str());
        WritePrivateProfileString(key().c_str(), L"Resize", adaptive ? L"1" : L"0", file.c_str());
    }
    void clear()
    {
        if (file.empty())
            return;
        WritePrivateProfileString(L"Library", nullptr, nullptr, file.c_str());
        recent.clear();
        pathName.clear();
        compositor = integrated;
        sharp = blend = adaptive = false;
    }
} gameLibrary;
