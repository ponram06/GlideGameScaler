#pragma once
#include <d2d1.h>
#include <d2d1helper.h>
#include <dwrite.h>
#include <wincodec.h>

constexpr int PANEL_W = 560, PANEL_H = 432;
constexpr int TEST_W = 780, TEST_H = 766;
constexpr int fpsOptions[] = {30, 36, 40, 45, 60};
constexpr const wchar_t *modes[] = {L"FSR 1.0", L"Fast Sharp", L"Motion Flow", L"Display", L"Windows", L"Eco"};
bool gameOpen = false;
ULONGLONG launchUntil = 0;
int focusId = 0;

enum HitId
{
    HIT_NONE = 0,
    HIT_PRIMARY = 60, HIT_PICK, HIT_ADVANCED,
    HIT_AUTOTUNE = 1,
    HIT_TRAY = 2,
    HIT_RUNNING = 3,
    HIT_RECENT = 4,
    HIT_EXE = 5,
    HIT_FOLDER = 6,
    HIT_LAUNCH = 7,
    HIT_MODE_BASE = 10, // 10..15
    HIT_SCENERY = 20,
    HIT_SHIMMER = 21,
    HIT_SHARP = 70,
    HIT_BOOST = 23,
    HIT_AUTOWATCH = 24,
    HIT_HUD = 25,
    HIT_GUARD = 26,
    HIT_LEARN = 27,
    HIT_DYNAMIC = 28,
    HIT_MEMORY = 29,
    HIT_TARGET_FPS = 80,
    HIT_ADAPTIVE = 31,
    HIT_START = 40,
    HIT_BENCH_GAME = 50,
    HIT_BENCH_SCALE = 51,
    HIT_BENCH_RESULTS = 52
};

constexpr RECT advancedBox{406, 19, 536, 55}, gameBox{46, 188, 188, 222}, primaryBox{24, 266, 536, 316};

inline int hitTest(int x, int y)
{
    POINT pt{x, y};
    if (PtInRect(&advancedBox, pt)) return HIT_ADVANCED;
    if (!pathName.empty() && PtInRect(&gameBox, pt)) return HIT_PICK;
    if (PtInRect(&primaryBox, pt)) return HIT_PRIMARY;
    return HIT_NONE;
}

inline int popup(HWND w, HMENU menu, RECT anchor, bool right = false)
{
    POINT pt{right ? anchor.right : anchor.left, anchor.bottom + 4};
    ClientToScreen(w, &pt);
    int command = TrackPopupMenu(menu, TPM_RETURNCMD | (right ? TPM_RIGHTALIGN : TPM_LEFTALIGN),
                                 pt.x, pt.y, 0, w, nullptr);
    DestroyMenu(menu);
    return command;
}

inline int pickMenu(HWND w)
{
    auto m = CreatePopupMenu();
    AppendMenu(m, MF_STRING, HIT_RUNNING, L"Running games…");
    AppendMenu(m, MF_STRING, HIT_EXE, L"Choose game EXE…");
    AppendMenu(m, MF_STRING, HIT_FOLDER, L"Choose folder…");
    if (!gameLibrary.recent.empty())
        AppendMenu(m, MF_STRING, HIT_RECENT, L"Recent games…");
    return popup(w, m, pathName.empty() ? primaryBox : gameBox);
}

inline int advancedMenu(HWND w)
{
    auto m = CreatePopupMenu();
    auto sub = [](HMENU parent, const wchar_t *label) {
        auto child = CreatePopupMenu();
        AppendMenu(parent, MF_POPUP, (UINT_PTR)child, label);
        return child;
    };
    auto item = [](HMENU menu, int id, const wchar_t *label, bool on = false) {
        AppendMenu(menu, MF_STRING | (on ? MF_CHECKED : 0), id, label);
    };
    if (!pathName.empty())
    {
        auto mode = sub(m, L"Scaling mode");
        for (int i = 0; i < 6; ++i)
            item(mode, HIT_MODE_BASE + i, modes[i], int(scaleMode) == i);
        item(m, HIT_LEARN, L"Learning…");
        item(m, HIT_DYNAMIC, L"Dynamic 30–35 FPS (Auto, RTSS, all games)", dynamicEnabled);
        auto fps = sub(m, L"Target FPS");
        for (int i = 0; i < int(std::size(fpsOptions)); ++i)
            item(fps, HIT_TARGET_FPS + i, to_wstring(fpsOptions[i]).c_str(), targetFps == fpsOptions[i]);
        auto options = sub(m, L"Game settings");
        if (scaleMode == ScaleMode::Eco)
            item(options, HIT_GUARD, L"Eco Guard", ecoGuard);
        if (scaleMode != ScaleMode::Display)
            item(options, HIT_ADAPTIVE, L"Adaptive window size", adaptive);
        if (scaleMode == ScaleMode::FSR1 || scaleMode == ScaleMode::FastSharp || scaleMode == ScaleMode::Flow)
        {
            item(options, HIT_SCENERY, L"Scenery boost", sceneryBoost);
            if (scaleMode != ScaleMode::Flow)
                item(options, HIT_SHIMMER, L"Anti-shimmer", antiShimmer);
            auto sharp = sub(options, L"Sharpness");
            for (int i = 0; i < 3; ++i)
                item(sharp, HIT_SHARP + i, i == 0 ? L"Low" : i == 1 ? L"Medium" : L"High", sharpLevel == i);
            item(options, HIT_HUD, L"In-game HUD", showHud);
        }
        item(options, HIT_BOOST, L"Power and boost", gameBoost);
        item(options, HIT_AUTOWATCH, L"Auto-Watch", autoWatch);
        item(m, HIT_AUTOTUNE, L"Auto Tune");
        AppendMenu(m, MF_SEPARATOR, 0, nullptr);
    }
    if (!recorder.process) item(m, HIT_MEMORY, L"Review background apps…");
    auto bench = sub(m, L"Benchmark");
    if (!pathName.empty())
    {
        item(bench, HIT_BENCH_GAME, L"Test game only (45 s)");
        item(bench, HIT_BENCH_SCALE, L"Test scaling (45 s)");
    }
    item(bench, HIT_BENCH_RESULTS, L"Results");
    item(m, HIT_TRAY, L"Hide to tray");
    return popup(w, m, advancedBox, true);
}

struct PanelUi
{
    Ptr<ID2D1Factory> d2d;
    Ptr<IDWriteFactory> dwrite;
    Ptr<IWICImagingFactory> wic;
    Ptr<ID2D1HwndRenderTarget> rt;
    Ptr<ID2D1SolidColorBrush> brush;
    Ptr<ID2D1Bitmap> iconBmp, logo;
    Ptr<IDWriteTextFormat> fmtTitle, fmtSub, fmtAction, fmtLabelCenter, fmtBig, fmtSmall, fmtSmallCenter, fmtNote;

    void initFactories()
    {
        if (!d2d)
            check_hresult(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, d2d.put()));
        if (!dwrite)
            check_hresult(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                              reinterpret_cast<IUnknown **>(dwrite.put())));
        if (!wic)
            CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(wic.put()));

        auto makeFmt = [&](float size, DWRITE_FONT_WEIGHT w, DWRITE_TEXT_ALIGNMENT align, Ptr<IDWriteTextFormat> &out) {
            if (out)
                return;
            check_hresult(dwrite->CreateTextFormat(L"Segoe UI", nullptr, w, DWRITE_FONT_STYLE_NORMAL,
                                                   DWRITE_FONT_STRETCH_NORMAL, size, L"en-us", out.put()));
            out->SetTextAlignment(align);
            out->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
            Ptr<IDWriteInlineObject> ellipsis;
            if (SUCCEEDED(dwrite->CreateEllipsisTrimmingSign(out.get(), ellipsis.put())))
                out->SetTrimming(&trim, ellipsis.get());
            out->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        };
        makeFmt(30.0f, DWRITE_FONT_WEIGHT_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING, fmtTitle);
        makeFmt(13.0f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING, fmtSub);
        makeFmt(17.f, DWRITE_FONT_WEIGHT_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER, fmtAction);
        makeFmt(14.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER, fmtLabelCenter);
        makeFmt(25.0f, DWRITE_FONT_WEIGHT_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING, fmtBig);
        makeFmt(12.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING, fmtSmall);
        makeFmt(14.f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER, fmtSmallCenter);
        makeFmt(13.f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_CENTER, fmtNote);
        fmtNote->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
    }

    void ensureTarget(HWND hwnd)
    {
        initFactories();
        if (rt)
            return;
        RECT rc{0, 0, test ? TEST_W : PANEL_W, test ? TEST_H : PANEL_H};
        D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties();
        // Keep launcher graphics off a shared GPU. Display mode releases
        // the panel entirely, so no CPU rasterization runs during scaling.
        if (integrated && !test) props.type = D2D1_RENDER_TARGET_TYPE_SOFTWARE;
        props.dpiX = 96.0f;
        props.dpiY = 96.0f;
        D2D1_HWND_RENDER_TARGET_PROPERTIES hprops =
            D2D1::HwndRenderTargetProperties(hwnd, D2D1::SizeU(rc.right, rc.bottom));
        check_hresult(d2d->CreateHwndRenderTarget(props, hprops, rt.put()));
        rt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_CLEARTYPE);
        check_hresult(rt->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1), brush.put()));
        iconBitmap(appIcon, logo);
        refreshIcon();
    }

    void refreshIcon()
    {
        iconBitmap(gameIcon, iconBmp);
    }

    void iconBitmap(HICON icon, Ptr<ID2D1Bitmap> &bitmap)
    {
        bitmap = nullptr;
        if (!rt || !wic || !icon)
            return;
        Ptr<IWICBitmap> wb;
        if (FAILED(wic->CreateBitmapFromHICON(icon, wb.put())))
            return;
        Ptr<IWICFormatConverter> conv;
        if (FAILED(wic->CreateFormatConverter(conv.put())))
            return;
        if (FAILED(conv->Initialize(wb.get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0.0,
                                    WICBitmapPaletteTypeCustom)))
            return;
        rt->CreateBitmapFromWicBitmap(conv.get(), nullptr, bitmap.put());
    }

    void discard()
    {
        vista = nullptr;
        logo = nullptr;
        iconBmp = nullptr;
        brush = nullptr;
        rt = nullptr;
    }

    void shutdown()
    {
        discard();
        fmtTitle = fmtSub = fmtAction = fmtLabelCenter = fmtBig = fmtSmall = fmtSmallCenter = fmtNote = nullptr;
        wic = nullptr;
        dwrite = nullptr;
        d2d = nullptr;
    }

    static D2D1_COLOR_F col(uint32_t rgb, float a = 1.0f)
    {
        return D2D1::ColorF(((rgb >> 16) & 0xFF) / 255.0f, ((rgb >> 8) & 0xFF) / 255.0f, (rgb & 0xFF) / 255.0f, a);
    }

    void roundBox(float x, float y, float w, float h, float r, uint32_t fill, uint32_t stroke = 0, float a = 1.0f)
    {
        D2D1_ROUNDED_RECT rr{D2D1::RectF(x, y, x + w, y + h), r, r};
        brush->SetColor(col(fill, a));
        rt->FillRoundedRectangle(rr, brush.get());
        if (stroke)
        {
            brush->SetColor(col(stroke, 1.0f));
            rt->DrawRoundedRectangle(rr, brush.get(), 1.0f);
        }
    }

    void text(float x, float y, float w, float h, const wstring &s, IDWriteTextFormat *fmt, uint32_t rgb)
    {
        brush->SetColor(col(rgb));
        rt->DrawTextW(s.c_str(), UINT32(s.size()), fmt, D2D1::RectF(x, y, x + w, y + h), brush.get());
    }

    // Paint the static landscape once per panel surface. Scaling releases the bitmap.
    Ptr<ID2D1Bitmap> vista;
    void landscape()
    {
        if (vista) return;
        constexpr int W = 512, H = 172;
        vector<UINT32> pixels(W * H);
        auto mix = [](unsigned a, unsigned b, float t) {
            t = clamp(t, 0.f, 1.f);
            unsigned c = 0;
            for (int k : {0, 8, 16})
                c |= unsigned((1-t)*((a>>k)&255) + t*((b>>k)&255)) << k;
            return c;
        };
        auto hash = [](unsigned n) {
            n ^= n >> 16; n *= 0x7feb352d; n ^= n >> 15;
            return n;
        };
        for (int x = 0; x < W; ++x)
        {
            const float f = float(x);
            float peak = 112 - max(0.f, 53 - abs(f-352)*.86f) - max(0.f, 44 - abs(f-491)*.74f);
            peak += 3*sin(f*.27f) + 1.6f*sin(f*.73f) + hash(x)%3;
            float shore = 126 - max(0.f, (f-424)*.58f) - max(0.f, (362-f)*.34f) + 2*sin(f*.17f);
            for (int y = 0; y < H; ++y)
            {
                const float dx = f-414, dy = float(y-63);
                const float d = sqrtf(dx*dx + dy*dy);
                unsigned n = hash(x+W*y);
                unsigned c = mix(0x172444, 0x47CBC5, y/118.f);
                c = mix(c, 0x82F5CF, .55f - d/163);
                if (y < 70 && n%269 == 0) c = 0xA9ECE9;
                if (d < 34 && (y < 67 || y%6 > (y-67)/9))
                    c = mix(c, mix(0xEDFFE1, 0x70FFCA, (y-30)/72.f), 34-d);
                if (y > 87 + 9*sin(f*.072f) + 8*sin(f*.14f) + hash(x)%4)
                    c = 0x34869A;
                if (y > peak)
                    c = mix(0x245576, 0x203452, (y-60)/62.f);
                if (y > shore)
                    c = 0x142845;
                if (y >= 124)
                {
                    float shine = 1 - abs(dx + float(hash(y)%33)-16) / (16 + .5f*(y-124));
                    c = mix(0x206179, 0x101D34, (y-124)/50.f);
                    if (hash(y)%3) c = mix(c, 0x75F5D7, shine*.76f);
                    if (hash(y*W+x/13)%13 == 0) c = mix(c, 0x83C5E5, .18f);
                }
                if (y > 145 - abs(f-401)*.22f + 2*sin(f*.08f))
                    c = 0x10223B;
                if (y > 186 - abs(f-395)*.48f + 2*cos(f*.11f))
                    c = 0x091526;
                pixels[y*W+x] = c;
            }
        }
        for (int x=240; x<W; x+=3+hash(x)%8)
        {
            int base = int(193 - abs(x-395)*.48f);
            int h = 10 + hash(x*3)%28;
            for (int i=0; i<h; ++i)
            {
                int y = base - h + i, half = (i*3/4 + i%8)/5;
                if (y>=H) continue;
                for (int j=max(0,x-half); j<=min(W-1,x+half); ++j)
                    pixels[y*W+j] = 0x091526;
            }
        }
        for (int y=0; y<H; ++y)
            for (int x=0; x<W; ++x)
            {
                auto &p = pixels[y*W+x];
                float t = clamp((x-165.f)/226.f, 0.f, 1.f);
                p = 0xff000000 | mix(0x172337, p, t*t*(3-2*t));
                int u = max(0, max(15-x, x-W+16)), v = max(0, max(15-y, y-H+16));
                if (u*u+v*v > 225) p = 0;
            }
        auto props = D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,
                                                            D2D1_ALPHA_MODE_PREMULTIPLIED));
        check_hresult(rt->CreateBitmap({W,H}, pixels.data(), W*4, props, vista.put()));
    }

    void render(HWND w)
    {
        PAINTSTRUCT ps;
        BeginPaint(w, &ps);
        try
        {
            ensureTarget(w);
            rt->BeginDraw();

            constexpr unsigned bg=0x0D131F, ink=0xF4F7FE, mint=0x64EAC4, muted=0xA9BBD3, border=0x30425A;
            rt->Clear(col(bg));
            auto hot = [](int id) { return hoverId == id || focusId == id; };
            auto line = [&](float x,float y,float u,float v,unsigned c,float width=1.5f) {
                brush->SetColor(col(c));
                rt->DrawLine({x,y},{u,v},brush.get(),width);
            };
            auto dot = [&](float x,float y,float r,unsigned c) {
                brush->SetColor(col(c));
                rt->FillEllipse({{x,y},r,r},brush.get());
            };
            if (logo) rt->DrawBitmap(logo.get(), {24,18,60,54});
            text(68,14,110,44,L"Glide",fmtTitle.get(),ink);
            roundBox(406,19,130,36,10,hot(HIT_ADVANCED)?0x23364D:0x151F30,focusId==HIT_ADVANCED?mint:border);
            for(int i=0;i<3;++i)
            {
                float y=31.f+i*6;
                line(421,y,438,y,muted);
                dot(i==1?433:426,y,2.6f,ink);
            }
            text(445,19,81,36,L"Advanced",fmtLabelCenter.get(),ink);

            bool selected = !pathName.empty();
            auto name = fs::path(pathName).stem().wstring();
            if (!_wcsicmp(name.c_str(),L"u4") || !_wcsicmp(name.c_str(),L"u4-l"))
                name = L"Uncharted 4";
            else if (isLostLegacy(pathName))
                name = L"The Lost Legacy";
            landscape();
            rt->DrawBitmap(vista.get(), {24,74,536,246});
            roundBox(24,74,512,172,16,0,border,0.f);
            bool pending = armUntil != 0;
            dot(51,101,4,recorder.process ? 0xFFBA75 : mint);
            text(64,89,252,24,recorder.process ? L"BENCHMARK ACTIVE" : pending ? L"WAITING FOR GAME" :
                 gameOpen ? L"GAME OPEN" : selected ? L"SELECTED GAME" : L"QUICK START",fmtSmall.get(),mint);
            bool icon = selected && iconBmp;
            if (icon) rt->DrawBitmap(iconBmp.get(), {46,121,78,153});
            text(icon?88.f:46.f,115,icon?250.f:295.f,42,selected?name:L"Ready to play?",fmtBig.get(),ink);
            wstring info = selected ? wstring(modes[int(scaleMode)]) + L"   /   " +
                (dynamicEnabled && learning == 2 ? wstring(limiterReady() ? L"Auto pacing" : L"RTSS offline")
                                                  : to_wstring(targetFps) + L" FPS target") +
                L"   /   " + (learning==2?L"Auto learning":learning?L"Observe mode":L"Learning off")
                : L"Select a game or drop its folder here.";
            text(46,153,324,25,info,fmtSub.get(),0xC2D5EE);
            if (selected)
            {
                roundBox(46,188,142,34,9,hot(HIT_PICK)?0x354A63:0x23354C,focusId==HIT_PICK?mint:0x3C536F);
                text(52,188,108,34,L"Change game",fmtLabelCenter.get(),ink);
                line(163,203,168,208,ink); line(168,208,173,203,ink);
            }
            else
                text(46,188,287,34,shortcut ? L"Already playing? Press F8 in the game." : L"F8 is busy. Pick your game below.",fmtSub.get(),mint);
            wstring action = pending? L"Cancel start" : !selected? L"Choose game" :
                             gameOpen? L"Start scaling" : launchUntil > GetTickCount64()? L"Launching…" : L"Launch game";
            if(focusId==HIT_PRIMARY) roundBox(21,263,518,56,15,bg,ink);
            roundBox(24,266,512,50,12,hot(HIT_PRIMARY)?0x98F9D9:mint);
            text(24,266,512,50,action,fmtAction.get(),0x062C29);
            wstring help;
            if (pending) help = L"Switch to your game within 30 seconds. Alt+Tab stops scaling.";
            else if (!selected) help = L"Choose a running game, an EXE or a folder.";
            else if (!shortcut) help = L"F8 is busy. Open the game, then click Start scaling and switch back.";
            else if (!gameOpen && renderTrial::supported(pathName))
                help = L"Press F8 in game. Shift-click Launch game for a one-time 70% test.";
            else if (autoWatch) help = L"Auto-Watch starts scaling when you switch to the game. F8 stops it.";
            else help = L"Use windowed mode. Press F8 in the game to start or stop scaling.";
            text(22,325,516,27,help,fmtSmallCenter.get(),ink);
            wstring note = statusLine;
            if (note.empty())
                note = freeGbTenths < 16 ? L"Low RAM. Use Advanced → Review background apps." :
                       gpuName + L"   •   " + to_wstring(gb.load()) + L" GB RAM";
            text(18,349,524,38,note,fmtNote.get(),freeGbTenths<16?0xFFBB79:muted);
            line(24,393,536,393,0x243147,1);
            int load[] = {cpu.load(),gpu.load(),ram.load()};
            const wchar_t *label[] = {L"CPU",L"GPU",L"RAM"};
            for (int i=0;i<3;++i)
            {
                float x=24+i*180.f;
                text(x,395,42,34,label[i],fmtSmall.get(),muted);
                roundBox(x+45,410,60,5,2.5f,0x263449);
                if (load[i]>0) roundBox(x+45,410,.6f*min(load[i],100),5,2.5f,load[i]>=95?0xFFBA75:mint);
                text(x+109,395,44,34,load[i]<0?L"—":to_wstring(load[i])+L"%",fmtSmallCenter.get(),ink);
            }

            // Test pixel marker centered so 780x766 -> 800x640 maps center near (400, 296).
            if (test)
            {
                brush->SetColor(col(0xD03594));
                rt->FillRectangle(D2D1::RectF(340, 320, 440, 390), brush.get());
            }

            HRESULT hr = rt->EndDraw();
            if (hr == D2DERR_RECREATE_TARGET)
                discard();
        }
        catch (...)
        {
            discard();
        }
        EndPaint(w, &ps);
    }
} panelUi;
