#pragma once

// World-map marker lists as the game's own map UI sees them (docs/pergament-rework.md, section 6).
// replicate_map_markers_for_ui fills per-category lists in a UI state singleton every frame and
// clear_map_markers_for_ui empties them at the start of the next one. Hooking the entry of clear
// therefore sees the previous frame's complete lists. Only markers the player has discovered are
// in these lists (Hidden ones are skipped by the game), so drawing them is not cheating.
//
// Every offset is decoded from code bytes. A failed gate turns off only what depends on it: one
// list, all lists (no markers drawn), or the UI state and with it every feature that reads it.

#include <cstdint>
#include <string>
#include <vector>
#include "exe_image.h"

namespace MinimapMarkers
{
    enum class Category : std::uint8_t { Main = 0, Custom = 1, Death = 2, Extra = 3 };
    enum Visibility : std::uint8_t { Hidden = 0, Hint = 1, Visible = 2, Completed = 3 };

    constexpr std::uint32_t kMaxEntriesPerList = 4096;
    constexpr std::uint32_t kCaptureIntervalMs = 100;
    constexpr std::uint32_t kSnapshotMaxAgeMs = 2000;       // == MinimapLive::PlayerStaleMs
    constexpr std::uint32_t kDisableAfterFailures = 50;      // ~5 s of invalid captures
    constexpr std::size_t kPrologueSize = 15;
    constexpr std::uint32_t kCategoryCount = 4;
    constexpr std::uint32_t kInlineEntries = 1024;           // inline buffer behind every list header
    constexpr std::uint32_t kInlineDataOffset = 0x28;        // header + 0x28 = inline buffer

    struct Layout
    {
        std::uint64_t clearRva = 0, replicateRva = 0, customRva = 0, iterInitRva = 0, allocatorRva = 0;
        std::uint32_t clearHeaders[3] = {};                // the lists clear empties (offsets in the UI state)
        std::uint32_t mainHeader = 0, customHeader = 0, deathHeader = 0, extraHeader = 0; // which is which; 0 = unavailable
        std::uint32_t stride = 0;                          // 0xA0; 0 = no list is available
        std::uint32_t positionOffset = 0x10, keyOffset = 0x30, visibilityOffset = 0x34;
        std::uint32_t extentOffset = 0x28, markerIdOffset = 0x08, entityOffset = 0x00;
        std::uint8_t clearPrologue[kPrologueSize] = {};
        bool customAvailable = false;
    };

    struct ListHeader { std::uint64_t data, count, capacity, grow; };
    static_assert(sizeof(ListHeader) == 0x20, "UI marker list header");

    struct MapMarker                                     // own values only, no game pointers
    {
        std::uint32_t key = 0;
        float x = 0.0f, y = 0.0f, z = 0.0f;
        std::uint8_t visibility = 0;
        Category category = Category::Main;
        std::uint32_t entityId = 0, markerIdHash = 0;
        float extentA = 0.0f, extentB = 0.0f;
    };

    struct Snapshot
    {
        std::vector<MapMarker> markers;
        std::uint32_t captureTick = 0;
        std::uint64_t sequence = 0;
        std::uint32_t counts[4] = {};                     // per Category
        bool valid = false;
    };

    // ---- pure (shared with tools/validate_markers.cpp and tests) ----
    // True: the clear hook and the UI state are known. `failure` then names the lists that are
    // unavailable (and why), and may carry a note about the header spacing.
    bool DecodeLayout(const MinimapImage::ImageView& image, Layout& layout, std::string& failure);
    bool ValidateListHeader(const ListHeader& header, std::uint64_t headerAddress, std::string& failure);
    bool ParseEntry(const std::uint8_t* entry, const Layout& layout, Category category, MapMarker& out);

    // List offset of a category (0 when the category is not available in this layout).
    std::uint32_t ListOffset(const Layout& layout, Category category);
    bool HasLists(const Layout& layout);                  // at least one list is available
    const char* CategoryName(Category category);
    // One line: rvas, list offsets, stride, custom flag (for the load log and the validator).
    std::string DescribeLayout(const Layout& layout);

    // ---- in-process runtime ----
    void Initialize(MinimapImage::LogSink log, const Layout& layout, std::uint64_t exeBase);
    void SetCaptureEnabled(bool enabled);
    void SetDebugLogging(bool enabled);                   // periodic 15 s summary from the capture
    void __fastcall ClearEntryHandler(void* ctx, void* rdx, void* r8, void* r9);  // plain entry hook
    bool CopySnapshot(Snapshot& out, std::uint32_t nowMs, std::uint32_t maxAgeMs = kSnapshotMaxAgeMs);
    bool IsAvailable();                                   // main list decoded, capture enabled, not disabled
    void ResetSession();
    // Last UI state (G38UiPlayData) resolved by a capture whose main list validated (all three
    // cleared lists when the main list is unavailable).
    // False when there is none in this session, it is older than maxAgeMs, or capture is disabled.
    // generation changes with every ResetSession (consumers reset their own filters on a change).
    bool GetUiState(std::uint64_t& state, std::uint32_t& generation, std::uint32_t nowMs,
        std::uint32_t maxAgeMs = kSnapshotMaxAgeMs);

    // failures = invalid captures since load (the disable rule counts consecutive ones).
    // lastAttemptTick: the last handler call past the 100 ms limiter (the game cleared its map
    // markers for the UI; 0 = never). lastValidTick: the last capture whose main list validated
    // (0 = none this session).
    struct Status { bool initialized, enabled, disabled; std::uint32_t captures, failures; std::uint64_t sequence; std::uint32_t counts[4];
        std::uint32_t lastAttemptTick, lastValidTick; };
    Status GetStatus();
}
