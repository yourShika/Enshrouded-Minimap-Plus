#include "pch.h"

#include "menu_labels.h"

#include <atomic>
#include <cmath>
#include <cstring>
#include <cwchar>
#include <mutex>

namespace MenuLabels
{
    const wchar_t* const kFaces[3] = { L"Palatino Linotype", L"Georgia", L"Segoe UI" };

    namespace
    {
        constexpr int kFaceCount = 3;

        std::mutex g_publishMutex;                       // guards g_current only (pointer copy)
        std::shared_ptr<const LabelSet> g_current;
        std::atomic<std::uint32_t> g_version{ 0 };
        std::atomic<std::uint32_t> g_versionCounter{ 0 };
        std::atomic<std::uint32_t> g_requestedHeight{ 0 };

        double NowMs()
        {
            LARGE_INTEGER frequency{}, counter{};
            QueryPerformanceFrequency(&frequency);
            QueryPerformanceCounter(&counter);
            return frequency.QuadPart > 0 ? static_cast<double>(counter.QuadPart) * 1000.0 / static_cast<double>(frequency.QuadPart) : 0.0;
        }

        // GDI objects of one bake. Every font is checked with GetTextFaceW, because GDI
        // silently substitutes another face when the requested one is not installed.
        struct FontCache
        {
            HDC dc = nullptr;
            HFONT fonts[kFontRoleCount][kFaceCount] = {};
            bool tried[kFontRoleCount][kFaceCount] = {};
            std::uint32_t px[kFontRoleCount] = {};

            HFONT Get(int role, int face)
            {
                if (tried[role][face])
                    return fonts[role][face];
                tried[role][face] = true;
                HFONT font = CreateFontW(-static_cast<int>(px[role]), 0, 0, 0, kRoleBold[role] ? FW_BOLD : FW_NORMAL, FALSE, FALSE, FALSE,
                    DEFAULT_CHARSET, OUT_TT_ONLY_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH, kFaces[face]);
                if (font == nullptr)
                    return nullptr;
                const HGDIOBJ old = SelectObject(dc, font);
                wchar_t got[LF_FACESIZE] = {};
                GetTextFaceW(dc, LF_FACESIZE, got);
                SelectObject(dc, old);
                if (_wcsicmp(got, kFaces[face]) != 0)
                {
                    DeleteObject(font);
                    return nullptr;
                }
                fonts[role][face] = font;
                return font;
            }

            ~FontCache()
            {
                for (auto& row : fonts)
                    for (HFONT font : row)
                        if (font != nullptr)
                            DeleteObject(font);
                if (dc != nullptr)
                    DeleteDC(dc);
            }
        };

        bool HasAllGlyphs(HDC dc, const std::wstring& text)
        {
            if (text.empty())
                return true;
            std::vector<WORD> indices(text.size());
            if (GetGlyphIndicesW(dc, text.c_str(), static_cast<int>(text.size()), indices.data(), GGI_MARK_NONEXISTING_GLYPHS) == GDI_ERROR)
                return false;
            for (const WORD index : indices)
                if (index == 0xFFFF)
                    return false;
            return true;
        }
    }

    float ScaleForHeight(std::uint32_t height)
    {
        const float s = static_cast<float>(height) / 1080.0f;
        return s < 0.5f ? 0.5f : (s > 3.0f ? 3.0f : s);
    }

    std::wstring KeyDisplayName(std::uint32_t vk)
    {
        if (vk >= VK_F1 && vk <= VK_F24)
            return L"F" + std::to_wstring(vk - VK_F1 + 1);
        switch (vk)
        {
        case VK_INSERT: return L"Einfg";
        case VK_DELETE: return L"Entf";
        case VK_HOME: return L"Pos1";
        case VK_END: return L"Ende";
        case VK_PRIOR: return L"Bild auf";
        case VK_NEXT: return L"Bild ab";
        case VK_BACK: return L"R\u00FCck";
        case VK_MULTIPLY: return L"Num *";
        default: return L"?";
        }
    }

    std::wstring LabelText(LabelId id, std::uint32_t openVk)
    {
        switch (id)
        {
        case kTitle: return L"Automatisch sammeln";
        case kModeSolo: return L"Solo";
        case kModeHost: return L"Host \u2013 gilt nur f\u00FCr dich";
        case kModeClient: return L"Online-Server \u2013 die Schalter wirken nur in deiner Welt";
        case kModeUnknown: return L"\u2026";
        case kRowLabel0: return L"Alles vom Boden aufsammeln";
        case kRowLabel1: return L"Nur selbst Abgebautes";
        case kRowLabel2: return L"Gegner automatisch pl\u00FCndern";
        case kRowLabel3: return L"Truhen & Beh\u00E4lter leeren";
        case kRowSub0: return L"Pflanzen, Zweige, Steine \u2026";
        case kRowSub1: return L"Erz, Holz und Gestein nach dem Abbauen";
        case kRowSub2: return L"Beute besiegter Gegner";
        case kRowSub3: return L"Keine eigenen Kisten, H\u00E4ndler oder Alt\u00E4re";
        case kStateOn: return L"An";
        case kStateOff: return L"Aus";
        case kStateIncluded: return L"inbegriffen";
        case kStateMissing: return L"Beute-Mod nicht geladen";
        // Hints for rows that can be switched but have no effect right now.
        case kStateStarting: return L"Noch ohne Wirkung \u2013 wird gestartet";
        case kStateConflict: return L"AutolootCoop entfernen";
        case kStateClient: return L"Hier ohne Wirkung \u2013 nur in deiner Welt";
        case kStateNoPlayer: return L"Ohne Wirkung \u2013 Spieler nicht erkannt";
        case kStateWaiting: return L"Ohne Wirkung, bis das Spiel l\u00E4uft";
        case kStateRestart: return L"Wirkt erst nach Neustart des Spiels";
        case kStateUnsafe: return L"Nicht sicher \u2013 deaktiviert";
        case kStateError: return L"Fehler (siehe Log)";
        case kFooterClose: return KeyDisplayName(openVk) + L" Schlie\u00DFen";
        case kFooterSelect: return L"Ausw\u00E4hlen";
        case kFooterToggle: return L"Leertaste Ein/Aus";
        case kFooterDirect: return L"1\u20134 direkt";
        case kFooterNumSelect: return L"Num 8/2 Ausw\u00E4hlen";
        case kFooterNumToggle: return L"Num 5 Ein/Aus";
        case kDigit1: return L"1";
        case kDigit2: return L"2";
        case kDigit3: return L"3";
        case kDigit4: return L"4";
        default: return L"";
        }
    }

    FontRole LabelRole(LabelId id)
    {
        if (id == kTitle)
            return kFontTitle;
        if (id >= kRowLabel0 && id <= kRowLabel3)
            return kFontRow;
        if (id >= kRowSub0 && id <= kRowSub3)
            return kFontSub;
        if (id >= kStateOn && id <= kStateError)
            return kFontState;
        if (id >= kDigit1 && id <= kDigit4)
            return kFontBadge;
        return kFontSmall;                               // mode line and footer
    }

    std::shared_ptr<LabelSet> Bake(std::uint32_t height, std::uint32_t openVk, std::string* error)
    {
        const auto fail = [&](const char* why) -> std::shared_ptr<LabelSet>
        {
            if (error != nullptr)
                *error = why;
            return nullptr;
        };
        if (height == 0 || height > 16384)
            return fail("invalid height");

        const double t0 = NowMs();
        std::shared_ptr<LabelSet> set;
        try { set = std::make_shared<LabelSet>(); set->alpha.assign(static_cast<std::size_t>(kAtlasWidth) * kAtlasHeight, 0); }
        catch (...) { return fail("out of memory"); }
        set->bakedHeight = height;
        set->scale = ScaleForHeight(height);
        set->openVk = openVk;

        FontCache cache;
        cache.dc = CreateCompatibleDC(nullptr);
        if (cache.dc == nullptr)
            return fail("CreateCompatibleDC failed");
        for (int role = 0; role < kFontRoleCount; ++role)
        {
            const long px = std::lround(kRoleBasePx[role] * set->scale);
            cache.px[role] = static_cast<std::uint32_t>(px < 6 ? 6 : px);
            set->rolePx[role] = cache.px[role];
        }

        std::uint32_t shelfX = 0, shelfY = 0, shelfH = 0;
        bool anyFace = false;
        for (std::uint16_t id = 0; id < kLabelCount; ++id)
        {
            const std::wstring text = LabelText(static_cast<LabelId>(id), openVk);
            const int role = LabelRole(static_cast<LabelId>(id));
            LabelRect& rect = set->rects[id];

            // First face with every glyph; otherwise the first face that exists at all.
            int chosen = -1, firstAvailable = -1;
            for (int face = 0; face < kFaceCount && chosen < 0; ++face)
            {
                const HFONT font = cache.Get(role, face);
                if (font == nullptr)
                    continue;
                if (firstAvailable < 0)
                    firstAvailable = face;
                const HGDIOBJ old = SelectObject(cache.dc, font);
                const bool ok = HasAllGlyphs(cache.dc, text);
                SelectObject(cache.dc, old);
                if (ok)
                    chosen = face;
            }
            rect.glyphsOk = chosen >= 0;
            if (chosen < 0)
            {
                chosen = firstAvailable;
                ++set->missingGlyphLabels;
            }
            if (chosen < 0)
                continue;                                // no face at all for this role: label stays absent
            anyFace = true;
            if (chosen > 0)
                ++set->fallbackLabels;
            rect.face = static_cast<std::uint8_t>(chosen);
            if (id == kTitle)
                wcsncpy_s(set->face, kFaces[chosen], _TRUNCATE);

            const HGDIOBJ oldFont = SelectObject(cache.dc, cache.Get(role, chosen));
            SIZE extent{};
            TEXTMETRICW metrics{};
            GetTextExtentPoint32W(cache.dc, text.c_str(), static_cast<int>(text.size()), &extent);
            GetTextMetricsW(cache.dc, &metrics);
            const std::uint32_t w = static_cast<std::uint32_t>(extent.cx > 0 ? extent.cx : 0) + 2 * kStripPadX + static_cast<std::uint32_t>(metrics.tmOverhang);
            const std::uint32_t h = static_cast<std::uint32_t>(metrics.tmHeight > 0 ? metrics.tmHeight : 0) + 2 * kStripPadY;
            if (w <= 2 * kStripPadX || h <= 2 * kStripPadY || w > kAtlasWidth || h > 256)
            {
                SelectObject(cache.dc, oldFont);
                continue;
            }
            if (shelfX + w > kAtlasWidth)
            {
                shelfY += shelfH + kAtlasGap;
                shelfX = 0;
                shelfH = 0;
            }
            if (shelfY + h > kAtlasHeight)
            {
                SelectObject(cache.dc, oldFont);
                return fail("label atlas full");
            }

            BITMAPINFO info{};
            info.bmiHeader.biSize = sizeof(info.bmiHeader);
            info.bmiHeader.biWidth = static_cast<LONG>(w);
            info.bmiHeader.biHeight = -static_cast<LONG>(h);
            info.bmiHeader.biPlanes = 1;
            info.bmiHeader.biBitCount = 32;
            info.bmiHeader.biCompression = BI_RGB;
            void* bits = nullptr;
            const HBITMAP bitmap = CreateDIBSection(cache.dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
            if (bitmap == nullptr || bits == nullptr)
            {
                SelectObject(cache.dc, oldFont);
                return fail("CreateDIBSection failed");
            }
            const HGDIOBJ oldBitmap = SelectObject(cache.dc, bitmap);
            std::memset(bits, 0, static_cast<std::size_t>(w) * h * 4u);
            SetBkMode(cache.dc, TRANSPARENT);
            SetTextColor(cache.dc, RGB(255, 255, 255));
            SetTextAlign(cache.dc, TA_LEFT | TA_TOP | TA_NOUPDATECP);
            const BOOL drawn = ExtTextOutW(cache.dc, static_cast<int>(kStripPadX), static_cast<int>(kStripPadY), 0, nullptr,
                text.c_str(), static_cast<UINT>(text.size()), nullptr);
            GdiFlush();

            // Grey-scale antialiasing: the green channel is the coverage.
            const std::uint8_t* px = static_cast<const std::uint8_t*>(bits);
            std::uint32_t inkL = w, inkR = 0, inkT = h, inkB = 0;
            for (std::uint32_t y = 0; y < h; ++y)
                for (std::uint32_t x = 0; x < w; ++x)
                {
                    const std::uint8_t a = px[(static_cast<std::size_t>(y) * w + x) * 4u + 1u];
                    set->alpha[(static_cast<std::size_t>(shelfY) + y) * kAtlasWidth + shelfX + x] = a;
                    if (a > 24)
                    {
                        inkL = x < inkL ? x : inkL;
                        inkR = x > inkR ? x : inkR;
                        inkT = y < inkT ? y : inkT;
                        inkB = y > inkB ? y : inkB;
                    }
                }
            SelectObject(cache.dc, oldBitmap);
            DeleteObject(bitmap);
            SelectObject(cache.dc, oldFont);

            rect.x = static_cast<std::uint16_t>(shelfX);
            rect.y = static_cast<std::uint16_t>(shelfY);
            rect.w = static_cast<std::uint16_t>(w);
            rect.h = static_cast<std::uint16_t>(h);
            rect.present = drawn != FALSE && inkR >= inkL;
            rect.inkLeft = static_cast<std::uint16_t>(rect.present ? inkL : 0);
            rect.inkRight = static_cast<std::uint16_t>(rect.present ? inkR : 0);
            rect.inkTop = static_cast<std::uint16_t>(rect.present ? inkT : 0);
            rect.inkBottom = static_cast<std::uint16_t>(rect.present ? inkB : 0);
            shelfX += w + kAtlasGap;
            shelfH = h > shelfH ? h : shelfH;
        }
        if (!anyFace)
            return fail("no usable font (Palatino Linotype, Georgia, Segoe UI)");

        set->usedHeight = shelfY + shelfH;
        if (set->usedHeight == 0)
            return fail("no label rasterised");
        set->alpha.resize(static_cast<std::size_t>(kAtlasWidth) * set->usedHeight);
        set->bakeMs = NowMs() - t0;
        return set;
    }

    void Publish(std::shared_ptr<LabelSet> set)
    {
        if (set == nullptr)
            return;
        set->version = g_versionCounter.fetch_add(1) + 1;
        const std::uint32_t version = set->version;
        {
            std::lock_guard<std::mutex> lock(g_publishMutex);
            g_current = std::move(set);
        }
        g_version.store(version);
    }

    std::shared_ptr<const LabelSet> Current()
    {
        std::lock_guard<std::mutex> lock(g_publishMutex);
        return g_current;
    }

    std::uint32_t CurrentVersion()
    {
        return g_version.load();
    }

    void ResetPublished()
    {
        std::shared_ptr<const LabelSet> old;
        {
            std::lock_guard<std::mutex> lock(g_publishMutex);
            old.swap(g_current);
        }
        g_version.store(0);
        g_requestedHeight.store(0);
    }

    void RequestHeight(std::uint32_t height)
    {
        g_requestedHeight.store(height);
    }

    std::uint32_t RequestedHeight()
    {
        return g_requestedHeight.load();
    }
}
