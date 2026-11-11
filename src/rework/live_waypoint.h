#pragma once

// Marked waypoint of the local player (docs/pins-altars.md, section 1.3).
// The ECS system player_waypoints_ui copies every player's PlayerWaypoint into the UI player
// array of the same UI state (G38UiPlayData) that the world-map marker capture resolves
// (MinimapMarkers::GetUiState). This module reads that array on the present thread, at most
// every 100 ms and only while the minimap is drawn in the world (never while the world map is
// open), filters the transient per-frame zeroing with a small hysteresis and publishes one point.
//
// Every offset is decoded from code bytes; any gate or read failure draws nothing (fail closed).
// The module installs no hook and never writes game memory.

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

namespace MinimapWaypoint
{
    using MinimapRead::ReadFn;
    using MinimapRead::InProcessRead;

    constexpr std::uint32_t kTickIntervalMs = 100;
    constexpr std::uint32_t kMaxPlayers = 16;                 // header count
    constexpr std::uint32_t kMaxCapacity = 64;                // header capacity
    constexpr float kLocalMatchDistance = 4.0f;               // player entry vs camera (x/z, m)
    constexpr float kAgreeDistance = 0.5f;                    // two reads agree (x/z, m)
    constexpr std::uint32_t kClearAfterBadReads = 5;
    constexpr std::uint32_t kClearAfterMs = 500;
    constexpr std::uint32_t kWaypointMaxAgeMs = 2000;         // CopyWaypoint: last published read
    constexpr std::uint32_t kNoStateLogAfterMs = 5000;
    constexpr std::uint32_t kDisableAfterFailures = 30;       // consecutive ReadPlayers failures
    constexpr std::uint32_t kAmbiguousLogAfterReads = 10;     // consecutive ambiguous selections
    constexpr std::size_t kSystemScanBytes = 0x200;

    struct Layout
    {
        std::uint64_t systemRva = 0;                          // player_waypoints_ui
        std::uint64_t iterInitRva = 0;                        // shared with the markers layout
        std::uint32_t arrayOffset = 0;                        // UI player array header in the UI state
        std::uint32_t stride = 0;                             // entry size
        std::uint32_t positionOffset = 0;                     // waypoint x/y/z, i64 32.32
        std::uint32_t flagOffset = 0;                         // u8 set flag
        std::uint32_t entityOffset = 0;                       // u32 entity id (not code-gated)
        std::uint32_t playerPosOffset = 0x10;                 // float3 player position (not code-gated)
    };

    struct ArrayHeader { std::uint64_t data, count, capacity, grow; };
    static_assert(sizeof(ArrayHeader) == 0x20, "UI player array header");

    struct PlayerEntry                                        // own values only, no game pointers
    {
        std::uint32_t entityId = 0;
        float playerX = 0.0f, playerY = 0.0f, playerZ = 0.0f;
        bool set = false;
        float x = 0.0f, y = 0.0f, z = 0.0f;                   // waypoint (valid when set)
    };

    // Hysteresis over the 100 ms reads.
    struct Filter
    {
        bool active = false;                                  // published
        float x = 0.0f, y = 0.0f, z = 0.0f;                   // published position
        std::uint32_t publishTick = 0;                        // last read that (re)published
        bool hasCandidate = false;                            // previous good read, waiting for agreement
        float cx = 0.0f, cy = 0.0f, cz = 0.0f;
        std::uint32_t badReads = 0;                           // consecutive bad / unset / zero reads
        std::uint32_t lastGoodTick = 0;
        bool Active() const { return active; }
    };

    struct Waypoint { float x = 0.0f, y = 0.0f, z = 0.0f; bool valid = false; };

    // ---- pure (shared with tools/validate_marks.cpp and tests) ----
    // Gates W1-W5 of docs/pins-altars.md. expectedIterInitRva comes from MinimapMarkers::Layout.
    bool DecodeLayout(const MinimapImage::ImageView& image, std::uint64_t expectedIterInitRva, Layout& layout,
        std::string& failure);
    std::string DescribeLayout(const Layout& layout);
    bool ParsePlayerEntry(const std::uint8_t* bytes, const Layout& layout, PlayerEntry& out);
    // Reads the header, every entry's bytes [0, flagOffset + 1) and the header again (must be unchanged).
    // exeBase/exeSize bound the header's grow function pointer.
    bool ReadPlayers(ReadFn read, void* user, std::uint64_t state, const Layout& layout, std::uint64_t exeBase,
        std::uint64_t exeSize, std::vector<PlayerEntry>& out, std::string& reason);
    // 0 when n == 1; otherwise the unique entry within kLocalMatchDistance of the camera; else -1.
    int SelectLocalEntry(const PlayerEntry* entries, std::uint32_t n, float camX, float camZ, bool camValid);
    void FilterStep(Filter& filter, bool readOk, bool set, float x, float y, float z, std::uint32_t now);

    // ---- in-process runtime (present thread) ----
    void Initialize(MinimapImage::LogSink log, const Layout& layout, std::uint64_t exeBase, std::uint64_t exeSize);
    void SetEnabled(bool enabled);                            // show_waypoints
    void SetDebugLogging(bool enabled);                       // 15 s status line
    void ResetSession();                                      // filter, runtime disable, once-logs
    // Call only after ShouldDrawMinimapInWorld(). Rate limited to kTickIntervalMs and serialized.
    void Tick(std::uint32_t nowMs, float camX, float camZ, bool camValid);
    bool CopyWaypoint(Waypoint& out, std::uint32_t nowMs);
    bool IsReady();                                           // initialized, enabled, not disabled

    struct Status
    {
        bool initialized = false, enabled = false, disabled = false, active = false;
        std::uint32_t reads = 0, bad = 0, failures = 0, entries = 0;
        int local = -1;
        bool set = false;
        float x = 0.0f, z = 0.0f;
    };
    Status GetStatus();
}
