#pragma once

// Loot menu text: German label strips rasterised with GDI into one alpha atlas
// (docs/loot-menu.md 4.3 and 4.4). Bake() is pure and runs on the loader thread (it costs
// 12-21 ms with the first font load), never on the present thread. The result is
// published as an immutable LabelSet; the present thread only compares a version number
// and, after a change, copies a shared_ptr under a short lock.
//
// German strings are written as \u escapes so umlauts survive any source encoding.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace MenuLabels
{
    enum LabelId : std::uint16_t
    {
        kTitle = 0,
        kModeSolo, kModeHost, kModeClient, kModeUnknown,
        kRowLabel0, kRowLabel1, kRowLabel2, kRowLabel3,
        kRowSub0, kRowSub1, kRowSub2, kRowSub3,
        kStateOn, kStateOff, kStateIncluded,
        kStateMissing, kStateStarting, kStateConflict, kStateClient, kStateNoPlayer, kStateWaiting, kStateRestart,
        kStateUnsafe, kStateError,
        kFooterClose,                                // "<key> Schliessen" with the configured open key
        kFooterSelect, kFooterToggle, kFooterDirect, // subclass input (arrows drawn as chevrons before kFooterSelect)
        kFooterNumSelect, kFooterNumToggle,          // fallback input (Numpad only)
        kDigit1, kDigit2, kDigit3, kDigit4,          // row badges
        kLabelCount,
        kNoLabel = 0xFFFF,
    };

    enum FontRole : std::uint8_t { kFontTitle = 0, kFontRow, kFontSub, kFontState, kFontSmall, kFontBadge, kFontRoleCount };

    // Font sizes in px at 1080p (docs/loot-menu.md 4.3), multiplied by the scale.
    constexpr float kRoleBasePx[kFontRoleCount] = { 26.0f, 20.0f, 15.0f, 16.0f, 14.0f, 13.0f };
    constexpr bool kRoleBold[kFontRoleCount] = { true, false, false, false, false, true };

    constexpr std::uint32_t kAtlasWidth = 2048;
    constexpr std::uint32_t kAtlasHeight = 1024;
    constexpr std::uint32_t kStripPadX = 2;          // px of empty coverage left and right of the text
    constexpr std::uint32_t kStripPadY = 1;
    constexpr std::uint32_t kAtlasGap = 2;           // px between strips (no bleeding under linear filtering)

    struct LabelRect
    {
        std::uint16_t x = 0, y = 0, w = 0, h = 0;    // atlas px, including padding
        std::uint16_t inkLeft = 0, inkRight = 0;     // first/last column with coverage (relative to x)
        std::uint16_t inkTop = 0, inkBottom = 0;     // first/last row with coverage (relative to y)
        std::uint8_t face = 0;                       // index into kFaces
        bool present = false;                        // rasterised and placed
        bool glyphsOk = false;                       // every character exists in the face used
    };

    struct LabelSet
    {
        std::uint32_t version = 0;                   // set by Publish
        std::uint32_t bakedHeight = 0;               // swapchain height the sizes are for
        float scale = 1.0f;                          // bakedHeight / 1080, clamped (see ScaleForHeight)
        std::uint32_t openVk = 0;                    // key named in kFooterClose
        std::uint32_t atlasWidth = kAtlasWidth, atlasHeight = kAtlasHeight;
        std::uint32_t usedHeight = 0;                // rows of `alpha` that hold strips
        std::vector<std::uint8_t> alpha;             // atlasWidth * usedHeight coverage, row-major
        LabelRect rects[kLabelCount];
        std::uint32_t rolePx[kFontRoleCount] = {};
        wchar_t face[LF_FACESIZE] = {};              // face of the title (the primary face)
        std::uint32_t missingGlyphLabels = 0;        // labels without full glyph coverage in any face
        std::uint32_t fallbackLabels = 0;            // labels baked with a later face than the primary one
        double bakeMs = 0.0;
    };

    extern const wchar_t* const kFaces[3];           // Palatino Linotype, Georgia, Segoe UI

    // UI scale for a swapchain height: height / 1080, clamped to [0.5, 3.0].
    float ScaleForHeight(std::uint32_t height);
    // Label text (fixed German strings; kFooterClose uses KeyDisplayName(openVk)).
    std::wstring LabelText(LabelId id, std::uint32_t openVk);
    FontRole LabelRole(LabelId id);
    // "F9", "Einfg", "Entf", "Pos1", "Ende", "Bild auf", "Bild ab", "Rueck", "Num *"; "?" otherwise.
    std::wstring KeyDisplayName(std::uint32_t vk);

    // Rasterises every label for `height`. Returns nullptr and fills `error` on failure
    // (no DC, no font, atlas full). Thread-safe (own DC per call).
    std::shared_ptr<LabelSet> Bake(std::uint32_t height, std::uint32_t openVk, std::string* error);

    // Published set (one writer: the loader thread). Current() takes a short lock to copy
    // the pointer; call it only when CurrentVersion() changed.
    void Publish(std::shared_ptr<LabelSet> set);
    std::shared_ptr<const LabelSet> Current();
    std::uint32_t CurrentVersion();
    void ResetPublished();                           // Shutdown and tests

    // The present path asks for labels at its swapchain height; the loader thread bakes.
    void RequestHeight(std::uint32_t height);
    std::uint32_t RequestedHeight();
}
