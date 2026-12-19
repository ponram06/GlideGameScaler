#pragma once
#include <d2d1.h>
#include <d2d1helper.h>
#include <dwrite.h>
#include <wincodec.h>

constexpr int PANEL_W = 780, PANEL_H = 766;

enum HitId
{
    HIT_NONE = 0,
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
    HIT_SHARP = 22,
    HIT_BOOST = 23,
    HIT_AUTOWATCH = 24,
    HIT_HUD = 25,
    HIT_GUARD = 26,
    HIT_LEARN = 27,
    HIT_TARGET_FPS = 30,
    HIT_ADAPTIVE = 31,
    HIT_START = 40,
    HIT_BENCH_GAME = 50,
    HIT_BENCH_SCALE = 51,
    HIT_BENCH_RESULTS = 52
};

struct HitBox
{
    int id;
    RECT rc;
};

inline const vector<HitBox> &layoutHits()
{
    static const vector<HitBox> boxes = [] {
        vector<HitBox> v;
        v.push_back({HIT_AUTOTUNE, {504, 18, 628, 50}});
        v.push_back({HIT_TRAY, {638, 18, 754, 50}});

        v.push_back({HIT_RUNNING, {542, 180, 638, 208}});
        v.push_back({HIT_RECENT, {648, 180, 738, 208}});

        v.push_back({HIT_EXE, {42, 228, 260, 266}});
        v.push_back({HIT_FOLDER, {284, 228, 502, 266}});
        v.push_back({HIT_LAUNCH, {526, 228, 744, 266}});

        for (int i = 0; i < 6; ++i)
        {
            int x = 26 + 122 * i;
            v.push_back({HIT_MODE_BASE + i, {x, 306, x + 117, 356}});
        }

        // Row 1: Visuals (3 pills)
        v.push_back({HIT_GUARD, {26, 396, 262, 430}});
        v.push_back({HIT_SCENERY, {26, 396, 262, 430}});
        v.push_back({HIT_SHIMMER, {270, 396, 510, 430}});
        v.push_back({HIT_SHARP, {518, 396, 754, 430}});

        // Row 2: Performance & Automation (3 pills)
        v.push_back({HIT_BOOST, {26, 438, 262, 472}});
        v.push_back({HIT_AUTOWATCH, {270, 438, 510, 472}});
        v.push_back({HIT_HUD, {518, 438, 754, 472}});

        // Row 3: Adaptive Resolution
        v.push_back({HIT_LEARN, {26, 484, 253, 516}});
        v.push_back({HIT_TARGET_FPS, {494, 484, 638, 516}});
        v.push_back({HIT_ADAPTIVE, {648, 484, 754, 516}});

        // Activation Card Start Button
        v.push_back({HIT_START, {562, 539, 736, 573}});

        // Benchmark Row
        for (int i = 0; i < 3; ++i)
        {
            int x = 26 + 247 * i;
            v.push_back({HIT_BENCH_GAME + i, {x, 646, x + 234, 686}});
        }
        return v;
    }();
    return boxes;
}

inline bool effectSupported(int id)
{
    if (id == HIT_GUARD)
        return scaleMode == ScaleMode::Eco;
    if (id != HIT_HUD && id != HIT_SHARP && id != HIT_SHIMMER && id != HIT_SCENERY)
        return true;
    if (id == HIT_SHIMMER && scaleMode == ScaleMode::Flow)
        return false;
    return scaleMode == ScaleMode::FSR1 || scaleMode == ScaleMode::FastSharp || scaleMode == ScaleMode::Flow;
}

inline int hitTest(int x, int y)
{
    POINT pt{x, y};
    for (const auto &b : layoutHits())
        if (PtInRect(&b.rc, pt) && effectSupported(b.id))
            return b.id;
    return HIT_NONE;
}

struct PanelUi
{
    Ptr<ID2D1Factory> d2d;
    Ptr<IDWriteFactory> dwrite;
    Ptr<IWICImagingFactory> wic;
    Ptr<ID2D1HwndRenderTarget> rt;
    Ptr<ID2D1SolidColorBrush> brush;
    Ptr<ID2D1Bitmap> iconBmp, logo;
    Ptr<IDWriteTextFormat> fmtTitle, fmtSub, fmtLabel, fmtLabelCenter, fmtBig, fmtSmall, fmtSmallCenter, fmtSmallRight;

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
        makeFmt(14.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING, fmtLabel);
        makeFmt(14.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER, fmtLabelCenter);
        makeFmt(23.0f, DWRITE_FONT_WEIGHT_BOLD, DWRITE_TEXT_ALIGNMENT_TRAILING, fmtBig);
        makeFmt(12.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING, fmtSmall);
        makeFmt(12.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER, fmtSmallCenter);
        makeFmt(12.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_TRAILING, fmtSmallRight);
    }

    void ensureTarget(HWND hwnd)
    {
        initFactories();
        if (rt)
            return;
        RECT rc{0, 0, PANEL_W, PANEL_H};
        D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties();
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
        logo = nullptr;
        iconBmp = nullptr;
        brush = nullptr;
        rt = nullptr;
    }

    void shutdown()
    {
        discard();
        fmtTitle = fmtSub = fmtLabel = fmtLabelCenter = fmtBig = fmtSmall = fmtSmallCenter = fmtSmallRight = nullptr;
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

    void drawSparkline(float sx, float sy, float sw, float sh, const vector<int> &hist, uint32_t rgb, float fillAlpha)
    {
        if (hist.size() < 2)
            return;
        Ptr<ID2D1PathGeometry> geo, area;
        if (FAILED(d2d->CreatePathGeometry(geo.put())) || FAILED(d2d->CreatePathGeometry(area.put())))
            return;
        Ptr<ID2D1GeometrySink> sink, aSink;
        if (FAILED(geo->Open(sink.put())) || FAILED(area->Open(aSink.put())))
            return;

        int n = int(hist.size());
        auto ptAt = [&](int k) {
            float px = sx + 12.0f + (sw - 24.0f) * k / float(max(1, kHistCap - 1));
            float py = sy + sh - 10.0f - (sh - 34.0f) * clamp(hist[k], 0, 100) / 100.0f;
            return D2D1::Point2F(px, py);
        };
        D2D1_POINT_2F p0 = ptAt(0);
        sink->BeginFigure(p0, D2D1_FIGURE_BEGIN_HOLLOW);
        aSink->BeginFigure(D2D1::Point2F(p0.x, sy + sh - 10.0f), D2D1_FIGURE_BEGIN_FILLED);
        aSink->AddLine(p0);
        for (int k = 1; k < n; ++k)
        {
            auto p = ptAt(k);
            sink->AddLine(p);
            aSink->AddLine(p);
        }
        aSink->AddLine(D2D1::Point2F(ptAt(n - 1).x, sy + sh - 10.0f));
        sink->EndFigure(D2D1_FIGURE_END_OPEN);
        aSink->EndFigure(D2D1_FIGURE_END_CLOSED);
        sink->Close();
        aSink->Close();

        brush->SetColor(col(rgb, fillAlpha));
        rt->FillGeometry(area.get(), brush.get());
        brush->SetColor(col(rgb, 0.95f));
        rt->DrawGeometry(geo.get(), brush.get(), 1.8f);
    }

    void render(HWND w)
    {
        PAINTSTRUCT ps;
        BeginPaint(w, &ps);
        try
        {
            ensureTarget(w);
            rt->BeginDraw();

            constexpr uint32_t cBg = 0x0C111A, cCard = 0x161E2C, cCardHov = 0x222E44, cCardHi = 0x1E2D40,
                               cMint = 0x6BEFC5, cMintHov = 0x8EF7D6, cCyan = 0x60B9FF, cAmber = 0xFFB86C,
                               cInk = 0xF0F4FA, cMuted = 0x9FB2C9, cBorder = 0x283449;

            rt->Clear(col(cBg));

            // Subtle ambient top glow
            {
                D2D1_GRADIENT_STOP stops[2] = {{0.0f, col(0x16263A, 0.55f)}, {1.0f, col(cBg, 0.0f)}};
                Ptr<ID2D1GradientStopCollection> sc;
                Ptr<ID2D1LinearGradientBrush> lg;
                if (SUCCEEDED(rt->CreateGradientStopCollection(stops, 2, sc.put())) &&
                    SUCCEEDED(rt->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties({0, 0}, {0, 180}),
                                                            sc.get(), lg.put())))
                {
                    rt->FillRectangle(D2D1::RectF(0, 0, float(PANEL_W), 180.0f), lg.get());
                }
            }

            // Header
            if (logo)
                rt->DrawBitmap(logo.get(), D2D1::RectF(26, 14, 62, 50));
            text(70, 10, 100, 42, L"Glide", fmtTitle.get(), cInk);
            text(170, 18, 320, 28,
                 recorder.process ? L"BENCHMARK ACTIVE"
                 : integrated     ? L"INTEGRATED GPU  •  LOCAL"
                                  : L"DISCRETE GPU  •  LOCAL",
                 fmtSmall.get(), cMint);

            roundBox(504, 18, 124, 32, 9, hoverId == HIT_AUTOTUNE ? cCardHi : cCard, cBorder);
            text(504, 18, 124, 32, L"Auto Tune", fmtSmallCenter.get(), cMint);
            roundBox(638, 18, 116, 32, 9, hoverId == HIT_TRAY ? cCardHov : cCard, cBorder);
            text(638, 18, 116, 32, L"Hide to Tray", fmtSmallCenter.get(), cMuted);

            wstring freeStr = to_wstring(freeGbTenths / 10) + L"." + to_wstring(freeGbTenths % 10) + L" GB free";
            text(28, 54, 726, 22,
                 gpuName + L"  •  " + to_wstring(cpuCores) + L" threads  •  " + to_wstring(gb) + L" GB (" + freeStr +
                     L")  •  " + to_wstring(GetSystemMetrics(SM_CXSCREEN)) + L"×" +
                     to_wstring(GetSystemMetrics(SM_CYSCREEN)) + L" @ " + to_wstring(displayHz) + L"Hz",
                 fmtSub.get(), freeGbTenths < 15 ? cAmber : cMuted);

            // Telemetry cards + Sparkline
            int vals[] = {cpu, gpu.load(), ram};
            const wchar_t *keys[] = {L"CPU", L"GPU 3D", L"RAM"};
            for (int i = 0; i < 3; i++)
            {
                float x = 26.0f + 166.0f * i;
                roundBox(x, 86, 156, 68, 12, cCard, cBorder);
                text(x + 14, 96, 72, 22, keys[i], fmtSmall.get(), cMuted);
                text(x + 76, 91, 66, 32, vals[i] < 0 ? L"—" : to_wstring(vals[i]) + L"%", fmtBig.get(), cInk);
                roundBox(x + 14, 136, 128, 6, 3, cBg);
                if (vals[i] > 0)
                    roundBox(x + 14, 136, 128.0f * vals[i] / 100.0f, 6, 3,
                             vals[i] > 90 ? cAmber : (i == 0 ? cCyan : cMint));
            }

            {
                float sx = 524, sy = 86, sw = 230, sh = 68;
                roundBox(sx, sy, sw, sh, 12, cCard, cBorder);
                text(sx + 12, sy + 5, 110, 18, L"LOAD TREND", fmtSmall.get(), cMuted);
                text(sx + 122, sy + 5, 96, 18, L"CPU  /  GPU", fmtSmallRight.get(), cMint);
                vector<int> cSnap, gSnap;
                {
                    lock_guard<mutex> lk(histMutex);
                    cSnap = cpuHist;
                    gSnap = gpuHist;
                }
                drawSparkline(sx, sy, sw, sh, cSnap, cCyan, 0.14f);
                drawSparkline(sx, sy, sw, sh, gSnap, cMint, 0.18f);
            }

            // Game Library Card
            roundBox(26, 166, 728, 112, 14, cCard, cBorder);
            if (iconBmp)
            {
                rt->DrawBitmap(iconBmp.get(), D2D1::RectF(42, 178, 78, 214));
            }
            else
            {
                roundBox(42, 178, 36, 36, 9, cCardHi, cBorder);
                text(42, 178, 36, 36, L"G", fmtLabelCenter.get(), cMint);
            }

            text(90, 175, 440, 24,
                 pathName.empty() ? L"No game selected — pick Running, EXE, or drop folder"
                                  : fs::path(pathName).filename().wstring(),
                 fmtLabel.get(), cInk);
            text(90, 198, 440, 18,
                 pathName.empty() ? L"Supports DirectX 11/12 windowed games"
                                  : fs::path(pathName).parent_path().wstring(),
                 fmtSub.get(), cMuted);

            roundBox(542, 180, 96, 28, 8, hoverId == HIT_RUNNING ? cCardHi : cBg, cBorder);
            text(542, 180, 96, 28, L"Running ▾", fmtSmallCenter.get(), cMint);
            roundBox(648, 180, 90, 28, 8, hoverId == HIT_RECENT ? cCardHi : cBg, cBorder);
            text(648, 180, 90, 28, L"Recent ▾", fmtSmallCenter.get(), cMint);

            const wchar_t *names[] = {L"Select EXE", L"Open folder", L"Launch game"};
            for (int i = 0; i < 3; i++)
            {
                float x = 42.0f + i * 242.0f;
                bool isLaunch = (i == 2);
                bool hov = (hoverId == HIT_EXE + i);
                roundBox(x, 228, 218, 38, 10, isLaunch ? (hov ? cMintHov : cMint) : (hov ? cCardHov : cBg),
                         isLaunch ? 0 : cBorder);
                text(x, 228, 218, 38, names[i], fmtLabelCenter.get(), isLaunch ? cBg : cInk);
            }

            // Scaling & Smoothness Engine
            text(28, 284, 600, 20, L"SCALING & SMOOTHNESS ENGINE", fmtSmall.get(), cMuted);
            const wchar_t *modes[] = {L"FSR 1.0", L"Fast Sharp", L"Motion Flow", L"Display", L"Windows", L"Eco"};
            const wchar_t *subModes[] = {L"EASU + RCAS", L"1-Pass CAS", L"Optical Flow",
                                         L"Mode switch", L"DWM",        L"Low overhead"};
            int selected = int(scaleMode);
            for (int i = 0; i < 6; ++i)
            {
                float x = 26.0f + 122.0f * i;
                bool sel = (i == selected);
                bool hov = (hoverId == HIT_MODE_BASE + i);
                roundBox(x, 306, 117, 50, 10, sel ? (hov ? cMintHov : cMint) : (hov ? cCardHov : cCard),
                         sel ? 0 : cBorder);
                text(x, 310, 117, 22, modes[i], fmtLabelCenter.get(), sel ? cBg : cInk);
                text(x, 332, 117, 18, subModes[i], fmtSmallCenter.get(), sel ? 0x162A28 : cMuted);
            }
            const wchar_t *modeDesc[] = {
                L"Two-pass spatial scaling with edge reconstruction and sharpening.",
                L"1-pass Catmull-Rom + CAS via DirectComposition: fast sharpness with minimal integrated-GPU "
                L"bandwidth.",
                L"Experimental interpolation. Pauses under load. Can add input delay.",
                L"Temporarily changes the display mode. No capture or overlay.",
                L"Windows DWM live thumbnail compositor fallback if capture is blocked.",
                ecoGuard ? L"Switch to Windows scaling if the output queue keeps stalling or RAM runs low."
                         : L"Direct copy at source size. Windows scales the image. No effects or generated frames."};
            text(28, 364, 726, 22, modeDesc[selected], fmtSub.get(), cMuted);

            // Visuals & Optimization Controls (2 rows of 3 pills)
            const wchar_t *sharpNames[] = {L"Sharpness: Low", L"Sharpness: Med", L"Sharpness: High"};
            struct Pill
            {
                int id;
                float x, y, w;
                wstring txt;
                bool on;
            };
            Pill pills[] = {
                {HIT_SCENERY, 26, 396, 236, wstring(L"Scenery Boost: ") + (sceneryBoost ? L"ON" : L"OFF"),
                 sceneryBoost},
                {HIT_SHIMMER, 270, 396, 240, wstring(L"Anti-Shimmer: ") + (antiShimmer ? L"ON" : L"OFF"), antiShimmer},
                {HIT_SHARP, 518, 396, 236, sharpNames[sharpLevel], true},
                {HIT_BOOST, 26, 438, 236, wstring(L"Power & Boost: ") + (gameBoost ? L"ON" : L"OFF"), gameBoost},
                {HIT_AUTOWATCH, 270, 438, 240, wstring(L"Auto-Watch: ") + (autoWatch ? L"ON" : L"OFF"), autoWatch},
                {HIT_HUD, 518, 438, 236, wstring(L"In-Game HUD: ") + (showHud ? L"ON" : L"OFF"), showHud},
            };
            if (scaleMode == ScaleMode::Eco)
                pills[0] = {HIT_GUARD, 26, 396, 236, ecoGuard ? L"Eco Guard  /  ON" : L"Eco Guard  /  OFF", ecoGuard};
            for (auto &pl : pills)
            {
                if (!effectSupported(pl.id))
                {
                    pl.on = false;
                    pl.txt = pl.txt.substr(0, pl.txt.find(L':')) + L"  /  N/A";
                }
                bool hov = (hoverId == pl.id);
                roundBox(pl.x, pl.y, pl.w, 34, 9, hov ? cCardHov : (pl.on ? cCardHi : cCard), pl.on ? cMint : cBorder);
                text(pl.x, pl.y, pl.w, 34, pl.txt, fmtSmallCenter.get(), pl.on ? cMint : cMuted);
            }

            // Adaptive Resolution Row
            roundBox(26, 484, 227, 32, 9, hoverId == HIT_LEARN ? cCardHov : cCard, learning ? cMint : cBorder);
            text(26, 484, 227, 32, learning == 2 ? L"Learning  /  Auto  ▾" :
                 learning ? L"Learning  /  Observe  ▾" : L"Learning  /  Off  ▾",
                 fmtLabelCenter.get(), learning ? cMint : cMuted);
            text(267, 484, 216, 32, L"Adaptive window size", fmtLabel.get(), cInk);
            roundBox(494, 484, 144, 32, 9, hoverId == HIT_TARGET_FPS ? cCardHov : cCard, cBorder);
            text(494, 484, 144, 32, L"Target: " + to_wstring(targetFps) + L" FPS", fmtSmallCenter.get(), cMint);
            roundBox(648, 484, 106, 32, 9,
                     adaptive ? (hoverId == HIT_ADAPTIVE ? cMintHov : cMint)
                              : (hoverId == HIT_ADAPTIVE ? cCardHov : cCard),
                     adaptive ? 0 : cBorder);
            text(648, 484, 106, 32, adaptive ? L"ON" : L"OFF", fmtLabelCenter.get(), adaptive ? cBg : cMuted);

            // Activation Card
            roundBox(26, 528, 728, 78, 14, cCard, cBorder);
            text(44, 536, 500, 28,
                 shortcut ? L"F8     Toggle scaling in active game" : L"Hotkey busy   /   Use Start scaling",
                 fmtLabel.get(), cMint);
            roundBox(562, 539, 174, 34, 10, hoverId == HIT_START ? cMintHov : cMint);
            text(562, 539, 174, 34, armUntil ? L"Cancel start" : L"Start scaling", fmtLabelCenter.get(), cBg);

            wstring fn = pathName.empty() ? L"" : fs::path(pathName).filename().wstring();
            for (auto &ch : fn)
                ch = towlower(ch);
            text(44, 574, 692, 22,
                 (fn == L"u4.exe" || fn == L"u4-l.exe" || fn == L"tll.exe")
                     ? L"Uncharted  •  1280×720 windowed, 80% for detail or 70% for speed. Enable V-Sync for tearing."
                     : L"Use Windowed SDR smaller than screen. Alt + Tab or F8 restores cleanly.",
                 fmtSub.get(), cMuted);

            // Benchmark Row
            text(28, 620, 600, 20, L"BENCHMARK    /    45 SECONDS (INTEL PRESENTMON)", fmtSmall.get(), cMuted);
            const wchar_t *actions[] = {L"Test game only", L"Test scaling", L"Results"};
            for (int i = 0; i < 3; ++i)
            {
                float x = 26.0f + 247.0f * i;
                bool hov = (hoverId == HIT_BENCH_GAME + i);
                roundBox(x, 646, 234, 40, 10, hov ? cCardHov : cCard, cBorder);
                text(x, 646, 234, 40, actions[i], fmtLabelCenter.get(), cMint);
            }

            // Live Status Footer
            roundBox(26, 702, 728, 44, 12, cCard, active ? cMint : cBorder);
            wstring foot = statusLine;
            if (active)
            {
                foot = L"ACTIVE  •  " + to_wstring(widthNow) + L"×" + to_wstring(heightNow) + L" → " +
                       to_wstring(outWidthNow) + L"×" + to_wstring(outHeightNow);
                if (liveGameFps > 0)
                    foot += L"  •  Capture " + to_wstring(liveGameFps) + L" / Out " + to_wstring(liveOutFps) +
                            L" FPS (" + to_wstring(liveFrameMs) + L" ms)";
            }
            else if (freeGbTenths < 16 && statusLine.find(L"Ready") == 0)
            {
                foot = L"Low free RAM (" + freeStr + L") — try Eco, lower textures and close unused apps.";
            }
            text(42, 702, 696, 44, foot, fmtLabel.get(), active ? cMint : (freeGbTenths < 15 ? cAmber : cMuted));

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
