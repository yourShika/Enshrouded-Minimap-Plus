#pragma once

// Cave detection, step 1 (docs/cave-detect.md): the minimap only writes log lines when the
// player goes underground or into a Hollow Hall ("Hallen der Erloschenen"). Nothing is drawn.
//
// Underground: the player's height against the lowest terrain of the 3x3 height-layer cells
// around them (embervale_height_1280.u16), with timers and a hysteresis band.
// Hollow Hall: the game's own 14 BigDungeon boxes (cave_halls_table.h, generated from the game
// data by tools/cavedata/gen_halls.js) with the game's compare, min <= p < max on int64 32.32.
// The game's own flag (PlayerState+0x34 bit 18) is not read: it is inferred from the fog reveal
// hook going silent (MinimapFog::LocalRevealAge), see InferGameFlag.
//
// No new hook, no new game read, no write. The positions come from PublishPlayerPosition.

#include <cstddef>
#include <cstdint>
#include <limits>
#include "cave_halls_table.h"

namespace MinimapCave
{
    enum class State : std::uint8_t { Unknown = 0, Surface = 1, Underground = 2, Hall = 3 };
    const char* StateName(State state);                     // "unknown", "surface", "underground", "hall"

    struct Params
    {
        float enterDepth = 8.0f, leaveDepth = 2.0f, immediateDepth = 20.0f;   // metres
        std::uint32_t enterMs = 2000, leaveMs = 3000;                        // underground timers
        std::uint32_t hallEnterMs = 500, hallLeaveMs = 1000;                 // box timers
        std::uint32_t sampleIntervalMs = 100;   // Step skips samples closer than this to the last one
        std::uint32_t maxGapMs = 1000;          // a larger gap between samples restarts the timers
        std::uint32_t lostAfterMs = 2000;       // no sample this long: "position lost" line
        float jumpBaseM = 100.0f, jumpSpeedMps = 50.0f;   // jump: distance > base + speed * dt
        std::uint32_t summaryMs = 30000;
    };

    constexpr std::uint32_t kNever = 0xFFFFFFFFu;           // an age for "never happened"
    constexpr std::size_t kLineSize = 768;                  // every line fits (worst case 647 bytes, test 14)

    // World metres <-> the game's signed 32.32 fixed point. WorldToFixed is false for NaN, inf and
    // values outside +-2^31 m (the detector itself only ever sees int64 positions).
    bool WorldToFixed(double metres, std::int64_t& out);
    float FixedToMetres(std::int64_t value);

    struct HeightView { const std::uint16_t* values = nullptr; std::uint32_t size = 0; float worldSize = 0.0f; };
    struct Terrain { bool valid = false; std::uint32_t column = 0, row = 0; float min3 = 0.0f, cell = 0.0f; };
    // Valid only for a 1280 layer of 10240 m and a finite x in [0, 10240), z in (0, 10240] (the
    // cell is MinimapCoords::WorldToTexel's, which flips z: row 0 = north = z 10240);
    // terrain = raw / 16; min3 = lowest of the 3x3 cells around it
    // (neighbours outside the grid are clamped to the edge).
    bool SampleTerrain(const HeightView& view, float worldX, float worldZ, Terrain& out);

    // mask: bit i = CaveHalls::kBoxes[i] holds the point. gameMarker: the first such box (array
    // order, like the game) with the BigDungeon flag and a marker, 0 if none.
    struct BoxHit { std::uint32_t mask = 0; std::uint32_t gameMarker = 0; };
    BoxHit TestBoxes(std::int64_t x, std::int64_t y, std::int64_t z);
    const CaveHalls::Hall* FindHall(std::uint32_t marker);  // nullptr if unknown
    std::uint32_t HallBoxMask(std::uint32_t marker);        // boxes of that hall

    enum class EventKind : std::uint8_t { StateChange, Jump };
    struct Event                                            // POD, no strings
    {
        EventKind kind = EventKind::StateChange;
        State from = State::Unknown, to = State::Unknown;   // Jump: the state before and after its sample
        std::uint32_t tick = 0, heldMs = 0, dtMs = 0;       // heldMs: how long the deciding condition held
        float x = 0.0f, y = 0.0f, z = 0.0f, fromX = 0.0f, fromY = 0.0f, fromZ = 0.0f;
        float depth = 0.0f, distance = 0.0f;                // depth NaN when the terrain is invalid
        Terrain terrain;
        BoxHit boxes;
        std::uint32_t hallMarker = 0, fromHallMarker = 0;
        // The sample's own source (OnPosition fills it; Step leaves it): its channel and whether it
        // carried the local player's entity id. The state line prints these, not the newest sample's.
        std::uint32_t channel = 0;
        bool verified = false;
    };

    struct Stats                                            // since the last ResetStats (each summary)
    {
        std::uint32_t samples = 0, gaps = 0, maxGapMs = 0, jumps = 0;
        bool haveDepth = false;
        float depthMin = 0.0f, depthMax = 0.0f;
        bool haveY = false;                                 // the player's height, every accepted sample
        float yMin = 0.0f, yMax = 0.0f;
    };

    struct Snapshot                                         // last accepted sample and the state
    {
        bool have = false;
        std::uint32_t tick = 0, stateSinceTick = 0;
        State state = State::Unknown;
        std::uint32_t hallMarker = 0;
        float x = 0.0f, y = 0.0f, z = 0.0f, depth = 0.0f;   // depth NaN when the terrain is invalid
        Terrain terrain;
        BoxHit boxes;
        Stats stats;
        std::uint32_t gapCount = 0, lastGapMs = 0;          // gaps > maxGapMs since Reset, the last one
        float lastGapMoved = 0.0f;                          // distance over that gap
        // Cave map (docs/cave-map.md 2.1): every accepted Step bumps the serial (only Reset clears
        // it); the accepted sample was fresh (first, after a gap > maxGapMs, or a jump) / a jump.
        std::uint32_t acceptedSerial = 0;
        bool lastFresh = false, lastJump = false;
    };

    // One accepted detector sample for the cave map (docs/cave-map.md 2.1). POD, no strings.
    enum SampleFlags : std::uint8_t { SampleFresh = 1, SampleJump = 2 };
    struct Sample
    {
        std::uint32_t tick = 0;
        float x = 0.0f, y = 0.0f, z = 0.0f, depth = 0.0f;   // depth NaN without terrain
        State state = State::Unknown;
        std::uint8_t flags = 0;                             // SampleFlags
        std::uint32_t hallMarker = 0;
        float ground = std::numeric_limits<float>::quiet_NaN(); // terrain of the player's own cell, NaN without terrain
    };
    constexpr std::size_t kSampleRingSize = 64;

    // Pure: no allocation, no Windows call, no logging. Ticks are GetTickCount values and every
    // compare is wrap-safe (int32(now - then)).
    class Detector
    {
    public:
        explicit Detector(const Params& params = Params{});
        void Reset();                                       // Unknown, timers and stats cleared
        // Writes 0..2 events (a jump and/or a state change) and returns how many.
        int Step(std::uint32_t tick, std::int64_t fx, std::int64_t fy, std::int64_t fz,
            const HeightView& height, Event (&out)[2]);
        const Snapshot& snapshot() const { return m_snapshot; }
        void ResetStats() { m_snapshot.stats = Stats{}; }
        const Params& params() const { return m_params; }

    private:
        Params m_params;
        Snapshot m_snapshot;
        bool m_have = false;
        std::uint32_t m_lastTick = 0;
        float m_lastX = 0.0f, m_lastY = 0.0f, m_lastZ = 0.0f;
        State m_depthState = State::Unknown;
        bool m_depthTimer = false;
        std::uint32_t m_depthTimerStart = 0;
        bool m_inHall = false;
        std::uint32_t m_hallMarker = 0;
        bool m_hallTimer = false;
        std::uint32_t m_hallTimerStart = 0;
        State m_published = State::Unknown;
    };

    // What the Update thread knows besides the detector (dllmain.cpp fills it).
    struct Context
    {
        bool posValid = false;                              // a position sample exists (any age)
        std::uint32_t posAgeMs = 0, channel = 0;
        const char* channelName = nullptr;                  // nullptr: "ch<n>"
        bool posVerified = false;                           // the sample matched the local player's id
        int fogGate = -1;                                   // -1 fog capture off, 0 gate not decoded, 1 decoded
        std::uint64_t gateRva = 0;                          // MinimapFog::RevealGate (0 = not decoded)
        std::uint32_t gateOffset = 0, gateMask = 0;
        bool revealKnown = false;                           // MinimapFog::LocalRevealAge succeeded
        std::uint32_t revealAgeMs = 0;
        int markers = 0;                                    // 0 off, 1 disabled, 2 ok, 3 stale
        std::uint32_t markerValidAgeMs = kNever, markerHookAgeMs = kNever;
        const char* heightStatus = nullptr;                 // why the height layer is missing (ready line)
    };

    // The game's dungeon flag as the fog shows it: n/a without the fog hook, the decoded gate or a
    // local reveal object; 1 when the position is fresh (<= 500 ms) and the reveal silent for
    // >= 1000 ms; 0 when the reveal ran in the last 500 ms; ? otherwise (both stale: pause, loading).
    enum class GameFlag : std::uint8_t { NotAvailable, Off, On, Unknown };
    GameFlag InferGameFlag(const Context& ctx);
    const char* GameFlagName(GameFlag flag);                // "n/a", "0", "1", "?"
    // "world", "outside" (shroud level 15), "off_map", or "n/a" without the shroud layer.
    const char* ZoneAt(float worldX, float worldZ);

    // ---- line formatting (pure apart from ZoneAt's layer; Service uses these) ----
    // pos= of a state line is the event's own sample (channel, id, its age at nowMs); game_flag and
    // markers are the values at nowMs (the line is written up to 500 ms after the sample).
    // In the hidden corner (zone=outside, every Hollow Hall) depth is marked "corner terrain": the
    // height layer there is the corner's terrain, not the hall's floor.
    std::size_t FormatStateLine(char* out, std::size_t size, const Event& event, std::uint32_t nowMs,
        const Context& ctx, std::uint32_t suppressed);
    std::size_t FormatJumpLine(char* out, std::size_t size, const Event& event);
    std::size_t FormatSummaryLine(char* out, std::size_t size, const Snapshot& snap, std::uint32_t nowMs,
        const Context& ctx, std::uint32_t flag1Ms, std::uint32_t suppressed, std::uint32_t dropped);
    std::size_t FormatLostLine(char* out, std::size_t size, const Snapshot& snap, std::uint32_t ageMs,
        const Context& ctx);
    std::size_t FormatBackLine(char* out, std::size_t size, std::uint32_t gapMs, float movedM, State state);
    std::size_t FormatFlagLine(char* out, std::size_t size, GameFlag from, GameFlag to, const Context& ctx,
        State state, const BoxHit& boxes);
    std::size_t FormatReadyLine(char* out, std::size_t size, const Context& ctx);

    // ---- in-process runtime ----
    void SetEnabled(bool enabled);                          // cave_detect_log; off: Service returns at once
    bool IsEnabled();
    // cave_map (docs/cave-map.md 2.1): the detector steps while the log or the map is on. Turning
    // either on resets the session only when the detector was not stepping before.
    void SetMapEnabled(bool enabled);
    bool IsMapEnabled();
    // Once, before the first OnPosition that should use it; the arrays must stay valid for the
    // process (dllmain's layers are loaded once and never freed). Release stores.
    void SetHeightLayer(const std::uint16_t* values, std::uint32_t size, float worldSize);
    bool HasHeightLayer();
    void SetShroudLevels(const std::uint8_t* level, std::uint32_t size);
    // Game thread (PublishPlayerPosition, every frame): no allocation, no logging, never blocks.
    // One relaxed load and a tick compare, and at 10 Hz one Step under TryAcquire (skipped on
    // contention). Events go to a 16-entry ring (log on); an overflow is counted as dropped.
    // With the map on, every accepted Step also pushes one Sample into a 64-entry ring.
    void OnPosition(std::uint32_t tick, std::int64_t x, std::int64_t y, std::int64_t z,
        std::uint32_t channel, std::uint32_t playerId);
    // Any host thread (world change, Deactivate, Unload): detector, ring and the lines' state.
    void ResetSession();
    // Update thread only: ready, state, jump, lost/back, game_flag and summary lines with their
    // rate limits (a lost line at most once per 5 s, a longer gap gets it late; back only after a
    // written lost line). Formats into a char[kLineSize] and calls sink once per line.
    void Service(std::uint32_t nowMs, const Context& ctx, void (*sink)(const char* line));
    // For tests: the detector snapshot as Service sees it.
    Snapshot CopySnapshot();
    // Update thread (cave map): copies and clears the sample ring (oldest first); `dropped` gets
    // the samples lost to a full ring since the last drain.
    std::size_t DrainSamples(Sample* out, std::size_t max, std::uint32_t& dropped);
    // Bumped by every ResetSession: the cave map resets its view when it changes.
    std::uint32_t SessionGeneration();
}
