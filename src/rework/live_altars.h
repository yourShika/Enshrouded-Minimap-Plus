#pragma once

// Build areas of the player's flame altars.
// The altar markers (main world-map list, key kFlameAltarKey) give the positions; the marker
// extent is NOT the build area. The level comes from the base-info list that ui_base_name fills
// in the same UI state (G38UiPlayData): one element per altar with its NetworkLevel and position.
// Each altar marker is joined to the element at the same position (within 0.5 m) and becomes an
// axis-aligned square zone whose edge follows the level (40/80/120/160 m).
//
// Every offset is decoded from code bytes; any gate failure disables the zones (fail closed).
// Reads run on the present thread once per second, never while the world map is open.
// The module installs no hook and never writes game memory. Altar icons are not affected.

#include <cstdint>
#include <string>
#include <vector>
#include "exe_image.h"

#ifndef MINIMAP_READ_FN
#define MINIMAP_READ_FN
namespace MinimapRead
{
    // All reads of game data go through this, so tools can pass a ReadProcessMemory wrapper.
    using ReadFn = bool (*)(std::uint64_t address, void* buffer, std::size_t size, void* user);

    // In-process reader: SEH-guarded copy (MinimapImage::SafeRead).
    inline bool InProcessRead(std::uint64_t address, void* buffer, std::size_t size, void*)
    {
        return MinimapImage::SafeRead(static_cast<std::uintptr_t>(address), buffer, size);
    }
}
#endif

namespace MinimapAltars
{
    using MinimapRead::ReadFn;
    using MinimapRead::InProcessRead;

    constexpr std::uint32_t kFlameAltarKey = 0xA447CBA3;      // == WORLD_MAP_FLAME_ALTAR in dllmain
    constexpr std::uint32_t kTickIntervalMs = 1000;
    constexpr std::uint32_t kKeepLastGoodMs = 5000;           // after a failed / empty read
    constexpr std::uint32_t kAnyAgeMs = 0x7FFFFFFF;
    constexpr std::uint32_t kDisableAfterFailures = 5;        // consecutive read or validation failures
    constexpr std::uint32_t kMaxZones = 32;
    constexpr std::uint32_t kMaxBases = 64;                   // list count
    constexpr std::uint32_t kMaxBaseCapacity = 4096;          // list capacity
    constexpr std::uint32_t kMaxElements = 0x40;              // per-base element capacity
    constexpr std::uint32_t kInlineElementsOffset = 0x50;     // entry + 0x50 = inline element buffer
    constexpr float kJoinDistance = 0.5f;                     // altar marker vs base element (x/z, m)
    constexpr float kEdgeByLevel[6] = { 0.0f, 40.0f, 80.0f, 120.0f, 160.0f, 160.0f }; // index = level
    constexpr std::size_t kBaseNameScanBytes = 0x200;         // gate A2
    constexpr std::size_t kElementScanBytes = 0x300;          // gates A3-A5
    constexpr std::size_t kUpdateScanBytes = 0x400;           // gate A6

    struct Layout
    {
        std::uint64_t uiBaseNameRva = 0, updateRva = 0;
        std::uint32_t listOffset = 0;                         // base-info list header in the UI state
        std::uint32_t baseStride = 0;                         // base entry size
        std::uint32_t subData = 0, subCount = 0, subCap = 0;  // element sub-list fields in a base entry
        std::uint32_t elementStride = 0;
        std::uint32_t idOffset = 0;                           // u32 net id
        std::uint32_t levelOffset = 0;                        // u32 level (NetworkLevel widened)
        std::uint32_t positionOffset = 0;                     // x/y/z, i64 32.32
    };

    struct ListHeader { std::uint64_t data, count, capacity, grow; };
    static_assert(sizeof(ListHeader) == 0x20, "base-info list header");

    struct BaseElement                                        // own values only, no game pointers
    {
        std::uint32_t id = 0, level = 0;
        float x = 0.0f, y = 0.0f, z = 0.0f;
        std::uint32_t baseIndex = 0;
    };

    struct MarkerPos { float x = 0.0f, z = 0.0f; };

    struct Zone
    {
        float x = 0.0f, z = 0.0f;                             // centre, world units
        float y = 0.0f;                                       // height of the altar (fallback: 0)
        float half = 0.0f;                                    // half edge, world units
        std::uint32_t level = 0, id = 0;
        bool fallback = false;                                // level unknown, fallback edge used
    };

    struct Snapshot
    {
        std::vector<Zone> zones;
        std::uint32_t tick = 0;                               // last successful read
        bool valid = false;
    };

    // ---- pure (shared with tools/validate_marks.cpp and tests) ----
    bool DecodeLayout(const MinimapImage::ImageView& image, Layout& layout, std::string& failure); // gates A1-A6
    std::string DescribeLayout(const Layout& layout);
    // Targeted reads only: list header, each base's sub-header, count * elementStride bytes, header again.
    // `invalid` (optional) counts elements that failed ParseBaseElement and were skipped.
    bool ReadBaseElements(ReadFn read, void* user, std::uint64_t state, const Layout& layout,
        std::vector<BaseElement>& out, std::string& reason, std::uint32_t* bases = nullptr, std::uint32_t* invalid = nullptr);
    bool ParseBaseElement(const std::uint8_t* bytes, const Layout& layout, BaseElement& out);
    float EdgeForLevel(std::uint32_t level);                  // 0 when out of range
    // One zone per altar marker (nearest element within kJoinDistance), at most kMaxZones.
    void BuildZones(const std::vector<BaseElement>& elements, const MarkerPos* altars, std::uint32_t n, float fallbackEdge,
        std::vector<Zone>& out);

    // ---- in-process runtime (present thread) ----
    void Initialize(MinimapImage::LogSink log, const Layout& layout);
    void SetEnabled(bool enabled);                            // show_altar_zones && map_style == pergament
    void SetFallbackEdge(float edge);                         // altar_zone_fallback (0 = off)
    void SetDebugLogging(bool enabled);
    void ResetSession();
    // Call only for frames that show the map, with the game in front. Rate limited to kTickIntervalMs and serialized.
    void Tick(std::uint32_t nowMs);
    // False when the last good read is older than maxAgeMs; kAnyAgeMs: any read of this session.
    bool CopySnapshot(Snapshot& out, std::uint32_t nowMs, std::uint32_t maxAgeMs = kKeepLastGoodMs);
    bool IsReady();                                           // initialized, enabled, not disabled

    struct Status
    {
        bool initialized = false, enabled = false, disabled = false;
        std::uint32_t bases = 0, elements = 0, altars = 0, zones = 0, fallback = 0, reads = 0, failures = 0;
    };
    Status GetStatus();

    void PublishForTest(const Snapshot* snapshot);            // as if Tick had read it; nullptr: as before Initialize
}
