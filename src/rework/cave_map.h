#pragma once

// Cave map ("Hoehlenmodus"), step 2 (docs/cave-map.md): an auto-map of the player's own trail
// underground and in the Hollow Halls, drawn by the Pergament renderer instead of the surface map.
//
// On top of the step-1 detector (cave_detect.h): the detector's accepted samples (no new game
// read, no hook, no write to the game) feed
//   - a view controller (Auto: evidence for sky or rock adds up until the view switches, see
//     ViewController; a hall or a jump switches at once), overridden by the cave_view_key mode
//     until the next jump or session end (then Auto again),
//   - a recorder: 1 m cells in 2 m height bands, sparse 32x32-cell chunks, bounded (4096 chunks),
//   - stairs (steeper than ~45 degrees) and entrances, a floor reference with a dead band,
//   - a raster around the player: all levels at once (cave_levels.h, 256x512 RGBA8) or the current
//     floor only (256x256 RGBA8: R current floor, G other floors, B underlay),
//   - a per-world trail file (cave_trails/<world>.bin, CRC, atomic replace, .bak/.bad).
// Threads: the game thread only steps the detector; the Update thread runs everything here
// except CopyPresentFrame / CopyRasterIfNewer (present thread, TryAcquire, no allocation) and
// the file I/O (one worker thread).

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "cave_detect.h"

namespace MinimapCaveMap
{
    using MinimapCave::Sample;
    using MinimapCave::State;

    constexpr std::uint32_t kRasterSize = 256;              // texels = metres
    constexpr std::size_t kMaxChunks = 16384;
    constexpr std::size_t kMaxStairs = 512;
    constexpr std::size_t kMaxExits = 256;
    constexpr std::size_t kHistorySize = 256;               // ~25 s of samples for the entrance search
    constexpr std::size_t kPendingSize = 1024;              // ~100 s: a pending mouth's samples for its back-fill
    constexpr std::uint32_t kMaxSprites = 48;
    constexpr int kMinZoom = 5, kMaxZoom = 9, kDefaultZoom = 6;
    constexpr std::size_t kLineSize = 512;
    constexpr float kWorldLimit = 20000.0f;                 // |x|, |z| beyond this are rejected

    // ------------------------------------------------------------------ view (1.1, 1.2)

    enum class ViewMode : std::uint8_t { Auto = 0, Surface = 1, Cave = 2 };
    const char* ViewModeName(ViewMode mode);                // "auto", "surface", "cave"
    ViewMode NextViewMode(ViewMode mode);                   // Auto -> Surface -> Cave -> Auto

    // What the floor plan says about the player's place (CaveUnderlay::Probe). It is only used as
    // evidence for rock: the plan is not complete, so "not in the plan" never means "surface".
    struct PlanEvidence
    {
        bool known = false;                                 // a plan is loaded; without one the other two mean nothing
        bool mapped = false;                                // the player stands on a mapped cave floor
        bool nearRock = false;                              // a mapped cave floor is close by
        bool inside = false;                                // mapped, and the way to the open sky is long (a cellar, deep in a cave)
    };

    struct ViewChange
    {
        bool cave = false;
        std::uint32_t heldMs = 0;                           // since the first evidence for this switch (pauses included)
        char reason[32] = {};                               // "sky 1.2s", "sky near rock 3.9s", "walked out 9.9s",
                                                            // "mapped 1.4s", "deep 5.9s", "hall 0.0s", "jump 0.0s"
    };

    // Pure. Every sample is evidence for open sky, for rock, or for neither ("band"); the time adds
    // up and the view switches when there is enough of it. Band samples let the other two fade slowly, so
    // short spells minutes apart never add up. A pause of the position feed adds nothing and restarts
    // nothing; a jump, or more than 15 m moved over a pause, is judged at once.
    // Ticks are wrap-safe (int32(now - then)).
    class ViewController
    {
    public:
        void Reset();                                       // surface, evidence cleared
        bool Feed(const Sample& sample, const PlanEvidence& plan, ViewChange& change); // true: the auto view switched
        bool Cave() const { return m_cave; }

    private:
        struct Evidence                                     // time counted so far and when it began
        {
            std::uint32_t ms = 0, since = 0;
            void Add(std::uint32_t dt, std::uint32_t tick);
            void Sub(std::uint32_t dt) { ms = ms > dt ? ms - dt : 0; }
        };
        void ClearEvidence();
        bool Switch(const char* reason, std::uint32_t since, std::uint32_t tick, ViewChange& change);

        bool m_cave = false, m_have = false;
        std::uint32_t m_lastTick = 0;
        float m_x = 0.0f, m_y = 0.0f, m_z = 0.0f;
        Evidence m_sky, m_rock, m_band;
        float m_bandTravel = 0.0f;                          // m walked in the band
        std::uint32_t m_changes = 0;                        // view changes so far (0..2 is all that matters)
        std::uint32_t m_changeTicks[2] = {};                // the last two, newest first
    };

    // cave_view_key (1.1): parsedVk from KeyNames::Parse. 0, F1, F12, Numpad * and the minimap
    // toggle key are rejected; the fallback is F7, or F6 when F7 is the toggle key. fellBack is
    // set when the result is the fallback for a rejected key.
    std::uint32_t ResolveViewKey(std::uint32_t parsedVk, std::uint32_t toggleVk, bool* fellBack);
    const char* KeyName(std::uint32_t vk);                  // "F7", "Insert", ... "?" when unknown

    // ------------------------------------------------------------------ trail store (2.3)

    struct Chunk                                            // 144 bytes; bit i = cell (cx*32 + (i & 31), cz*32 + (i >> 5))
    {
        std::int16_t cx = 0, cz = 0, band = 0;
        std::uint16_t flags = 0;
        std::uint32_t touch = 0;
        std::uint64_t bits[16] = {};
    };
    struct Stair { float x = 0.0f, z = 0.0f, yLow = 0.0f, yHigh = 0.0f; std::uint32_t touch = 0; };
    enum ExitKind : std::uint8_t { ExitMouth = 0, ExitPortal = 1 };
    struct Exit { float x = 0.0f, y = 0.0f, z = 0.0f; std::uint8_t kind = ExitMouth; std::uint32_t touch = 0; };

    std::uint64_t ChunkKey(int cx, int cz, int band);
    int FloorDiv(int value, int divisor);                   // rounds towards -inf
    int BandOf(float y);                                    // floor(y / 2)
    float BandCentre(int band);                             // (band + 0.5) * 2

    struct WindowRect { bool valid = false; std::int32_t westX = 0, northZ = 0; std::uint32_t size = 0; };

    class TrailStore
    {
    public:
        TrailStore();
        void Clear();

        bool MarkCell(std::int32_t x, std::int32_t z, int band);   // true when the bit was new
        bool TestCell(std::int32_t x, std::int32_t z, int band) const;
        // Same x/z within 5 m and y ranges overlapping with 2 m slack: merged to the union.
        // Returns true when the store changed; merged tells which.
        bool AddStair(float x, float z, float yLow, float yHigh, bool* merged = nullptr);
        bool AddExit(float x, float y, float z, std::uint8_t kind); // false: one within 10 m (3D) exists
        void Merge(const TrailStore& other);                // OR bits, union of the lists

        const std::vector<Chunk>& chunks() const { return m_chunks; }
        const std::vector<Stair>& stairs() const { return m_stairs; }
        const std::vector<Exit>& exits() const { return m_exits; }
        const Chunk* FindChunk(int cx, int cz, int band) const;

        bool Dirty() const { return m_dirty; }
        void SetDirty(bool dirty) { m_dirty = dirty; }
        std::uint64_t Version() const { return m_version; }  // changes inside the window (and merges)
        void SetWindow(const WindowRect& window) { m_window = window; }
        std::uint32_t Evictions() const { return m_evictions; }
        std::size_t MemoryBytes() const;                    // chunks + index + lists (an estimate)

        // File load (2.6): a record as stored. Duplicated chunk keys are ORed.
        void AddLoadedChunk(const Chunk& chunk);
        void AddLoadedStair(const Stair& stair);
        void AddLoadedExit(const Exit& exit);

    private:
        Chunk* GetOrCreate(int cx, int cz, int band, bool& created);
        void EvictOldestChunk();
        void BumpIfInWindow(float x, float z);
        void BumpIfChunkInWindow(int cx, int cz);
        // Open-addressing chunk index (linear probing, 2 x kMaxChunks slots of chunk index + 1,
        // 0 = empty): 128 KB, no allocation after the first use, backward-shift deletion.
        std::size_t SlotOf(std::uint64_t key) const;        // the slot holding key, or kIndexSlots
        void IndexInsert(std::uint64_t key, std::uint32_t chunk);
        void IndexErase(std::uint64_t key);

        std::vector<Chunk> m_chunks;
        std::vector<std::uint32_t> m_index;
        std::vector<Stair> m_stairs;
        std::vector<Exit> m_exits;
        std::uint32_t m_touch = 0;
        std::uint64_t m_version = 1;
        std::uint32_t m_evictions = 0;
        bool m_dirty = false;
        WindowRect m_window;
    };

    // ------------------------------------------------------------------ recorder, floors, stairs, entrances (2.2, 2.4)

    // Mode: a forced view mode (Surface/Cave) fell back to Auto; exitKind = the mode before,
    // view.reason = why ("jump"), view.cave = whether the cave view is shown afterwards.
    enum class NoteKind : std::uint8_t { View, Floor, Stair, Exit, Full, Mode };
    struct Note
    {
        NoteKind kind = NoteKind::View;
        ViewChange view;                                    // View, Mode
        float x = 0.0f, y = 0.0f, z = 0.0f;                 // the sample (View, Floor, Mode), the feature (Stair x/z, Exit)
        float from = 0.0f, to = 0.0f;                       // Floor: old, new; Stair: y of the window start, y of the end
        std::uint8_t exitKind = 0;                          // Exit: ExitKind; Mode: the ViewMode before
        std::uint32_t count = 0;                            // stairs / exits after the change
    };
    constexpr int kMaxNotes = 8;

    struct CoreStats { std::uint32_t samples = 0, recorded = 0, cells = 0; };

    // Pure. One session of one world: the view controller, the recorder and its store.
    class Core
    {
    public:
        Core();
        void Reset();                                       // view surface, polyline/floor/history cleared; store cleared
        void ResetView();                                   // detector session reset: view surface, polyline broken; store kept
        void SetMode(ViewMode mode) { m_mode = mode; }
        // A forced mode (Surface/Cave) lasts until a jump: Feed sets it back to Auto on a sample
        // with SampleJump (a Mode note), so a teleport always shows the auto view. Walking never
        // changes it.
        ViewMode Mode() const { return m_mode; }
        // Writes 0..kMaxNotes notes and returns how many (more are dropped).
        int Feed(const Sample& sample, Note* notes, int maxNotes, const PlanEvidence& plan = PlanEvidence{});
        // Re-evaluates the shown view (after a mode change); sets floorY when it becomes shown.
        void Refresh();

        bool AutoCave() const { return m_view.Cave(); }
        bool Shown() const { return m_shown; }
        bool HaveFloor() const { return m_haveFloor; }
        float FloorY() const { return m_floorY; }
        std::uint32_t FloorSerial() const { return m_floorSerial; }
        float LevelY() const { return m_levelY; }           // the player's height, held while airborne (all levels)
        bool HaveSample() const { return m_haveLast; }
        const Sample& LastSample() const { return m_last; }
        bool TailActive() const { return m_line.active && m_lastRecorded; }
        float TailX() const { return m_line.x; }
        float TailZ() const { return m_line.z; }
        TrailStore& store() { return m_store; }
        const TrailStore& store() const { return m_store; }
        CoreStats& stats() { return m_stats; }
        State LastState() const { return m_prevState; }

    private:
        struct Polyline { bool active = false; float x = 0.0f, y = 0.0f, z = 0.0f; std::uint32_t hall = 0; };
        struct Point { float x, y, z; std::uint32_t tick; };
        // Steps 4-6 of 2.2 for one sample: 1 marked (new point), 0 skipped (< 1 m), -1 invalid.
        int TrailStep(Polyline& line, const Sample& s, bool forceBreak, bool& broke);
        void MarkSegment(float ax, float ay, float az, float bx, float by, float bz);
        void AddNote(Note* notes, int maxNotes, int& count, const Note& note);
        // airborne: the player moves up or down faster than a walk (a fall, a jump, a glide):
        // floor_y is not moved then, only once the player has landed.
        void UpdateFloor(const Sample& s, bool airborne, Note* notes, int maxNotes, int& count);
        void UpdateStairs(const Sample& s, bool broke, Note* notes, int maxNotes, int& count);
        void AddExitNote(float x, float y, float z, std::uint8_t kind, Note* notes, int maxNotes, int& count);
        bool FindMouth(const Sample& s);
        void CommitMouth(Note* notes, int maxNotes, int& count);
        void ApplyShown(float y);

        ViewController m_view;
        ViewMode m_mode = ViewMode::Auto;
        bool m_shown = false;
        TrailStore m_store;
        Polyline m_line;
        bool m_lastRecorded = false;
        bool m_prevEligible = false;
        bool m_havePrev = false;
        State m_prevState = State::Unknown;
        bool m_haveLast = false;
        Sample m_last;
        Sample m_history[kHistorySize];
        std::size_t m_historyStart = 0, m_historyCount = 0;
        Point m_stairWindow[64];
        std::size_t m_stairCount = 0;
        bool m_haveFloor = false;
        float m_floorY = 0.0f;
        float m_levelY = 0.0f;
        bool m_haveRecorded = false;                        // the previous recorded sample (vertical speed)
        float m_recordedY = 0.0f;
        std::uint32_t m_recordedTick = 0;
        bool m_floorTimer = false;
        std::uint32_t m_floorTimerStart = 0;
        std::uint32_t m_floorSerial = 0;
        std::uint32_t m_lastEvictions = 0;
        // The entrance candidate (2.4): found on surface -> underground while the auto view is on
        // the surface, committed (exit + back-fill) only when the auto view enters the cave. Its
        // samples from the mouth on (the history at the candidate, then every sample while it is
        // pending, at most kPendingSize) are kept for the back-fill: the history alone may have
        // lost the mouth by the time the view enters.
        bool m_mouthPending = false;
        Sample m_mouth;
        Sample m_pending[kPendingSize];
        std::size_t m_pendingCount = 0;
        CoreStats m_stats;
    };

    // ------------------------------------------------------------------ raster (3.2), underlay hook (3.6)

    struct RasterWindow
    {
        std::int32_t westX = 0, northZ = 0;                 // texel (col, row) = cell (westX + col, northZ - 1 - row)
        std::uint32_t size = kRasterSize;
        float floorY = 0.0f, floorHalf = 3.5f;
    };

    // Of every cell of a window the nearest floor at or below a reference height ([0], 0 = none) and
    // the nearest one above it ([1], 0x7FFF = none), as height in 0.5 m units + 1. The floors at a rock
    // wall once more by themselves: a wall must not vanish because its floor is not the nearest one.
    struct LevelPlanes
    {
        static constexpr std::uint16_t kNone[2] = { 0, 0x7FFF };   // farther away than any floor, also signed
        std::uint16_t* floor[2] = {};                       // size * size values each
        std::uint16_t* wall[2] = {};
    };

    class CaveUnderlay
    {
    public:
        virtual ~CaveUnderlay() = default;
        virtual const char* Name() const = 0;
        // Update thread, inside Rasterize. Fill plane[size*size] (row 0 north, texel = 1 m cell of the
        // window) with 0 = unknown/rock .. 255 = walkable floor at window.floorY +- floorHalf.
        // Return false to leave B = 0. Must not allocate per call and must stay < 0.5 ms.
        virtual bool Fill(const RasterWindow& window, std::uint8_t* plane) = 0;
        // Rasterize calls this one. trailRgba: the raster being built (size*size*4; R = the current
        // floor, its trail cells at 255; G = other floors; B and A not yet written), for a provider that
        // masks its plan with the trail already walked. Same rules as Fill. Default: Fill(window, plane).
        virtual bool FillWithTrail(const RasterWindow& window, const std::uint8_t* trailRgba, std::uint8_t* plane)
        {
            (void)trailRgba;
            return Fill(window, plane);
        }
        // Update thread, inside RasterizeLevels: every plane, around window.floorY. trail: what was
        // walked, for a provider that shows only the plan near it. Return false to draw the trail alone.
        // Must not allocate.
        virtual bool FillLevels(const RasterWindow& window, const TrailStore& trail, const LevelPlanes& planes)
        {
            (void)window; (void)trail; (void)planes;
            return false;
        }
        // Update thread, once per sample: what the plan says about the player's place. Must not allocate.
        virtual PlanEvidence Probe(float x, float y, float z) const
        {
            (void)x; (void)y; (void)z;
            return PlanEvidence{};
        }
        // True when the underlay changed and the raster must be rebuilt.
        virtual bool Changed() { return false; }
        // Short state for the ready line (" | layout=<status>"); static text.
        virtual const char* Status() const { return "on"; }
    };
    // nullptr default. Any thread except from inside Update (takes the runtime lock): after it returns
    // no Update uses the previous underlay any more.
    void SetUnderlay(CaveUnderlay* underlay);

    // Pure. rgba: size*size*4, scratch: 2*size*size (size 8..1024). Returns 1 when the underlay
    // filled B, 0 without, -1 when it threw (B = 0; the caller turns it off for the session).
    int Rasterize(const TrailStore& store, const RasterWindow& window, CaveUnderlay* underlay, std::uint8_t* rgba, std::uint8_t* scratch);

    // ------------------------------------------------------------------ sprites (1.3)

    enum SpriteKind : std::uint8_t { SpriteUp = 0, SpriteDown = 1, SpriteExit = 2, SpritePortal = 3 };
    struct Sprite { float x = 0.0f, z = 0.0f; std::uint8_t kind = 0; float yLow = 0.0f, yHigh = 0.0f; };   // yLow = yHigh for an exit
    // A stair that touches the floor: "up" when |yLow - floorY| <= 3.5 and yHigh > floorY + 3.5,
    // "down" when |yHigh - floorY| <= 3.5 and yLow < floorY - 3.5; otherwise -1 (hidden).
    int ClassifyStair(const Stair& stair, float floorY);
    // Stairs (up/down) and exits inside the window, the nearest to (px, pz) first when more than max.
    std::uint32_t BuildSprites(const TrailStore& store, const RasterWindow& window, float px, float pz, Sprite* out, std::uint32_t max);

    // ------------------------------------------------------------------ file format (2.6)

    // Version 2 has the layout of version 1, only more chunks. A trail that fits is still written as
    // version 1, which 1.0.0 reads; 1.0.0 reports version 2 as a newer mod and leaves the file alone.
    constexpr std::uint32_t kFileVersion = 2;
    constexpr std::size_t kMaxChunksV1 = 4096;
    constexpr std::uint32_t kHeaderSize = 64;
    constexpr std::uint32_t kChunkRecord = 136, kStairRecord = 16, kExitRecord = 16;
    constexpr std::size_t kMaxFileBytes = 4u * 1024u * 1024u;
    std::size_t FileSize(std::size_t chunks, std::size_t stairs, std::size_t exits);
    void Serialize(const TrailStore& store, const std::string& key, std::vector<std::uint8_t>& out);
    enum class ParseStatus : std::uint8_t { Ok, Invalid, Newer };
    // error: "crc mismatch (stored 0x.., computed 0x..)", "size 1234 (want 5678)", "version 3 (newer mod)", ...
    ParseStatus Parse(const std::uint8_t* data, std::size_t size, const std::string& key, TrailStore& out, std::string& error);

    // Folder operations (I/O worker; tests call them directly). dir: the cave_trails folder.
    struct LoadOutcome
    {
        enum class Kind : std::uint8_t { Missing, Loaded, Corrupt, Newer, ReadError } kind = Kind::Missing;
        std::string reason;                                 // Corrupt / Newer / ReadError
        bool keptBad = false;                               // the bad file was renamed to <key>.bad
        bool usedBak = false;                               // <key>.bak was loaded instead
        std::string bakReason;                              // why .bak was not used (when it existed)
        std::uint64_t bytes = 0;                            // of the file that was loaded
        TrailStore store;
    };
    void LoadWorld(const std::wstring& dir, const std::string& key, LoadOutcome& out);
    // Before the first version 2 file of a world: copies its version 1 file to v1\<key>.bin, which is
    // never overwritten; without that copy nothing is saved.
    // Writes <key>.bin.tmp, flushes, ReplaceFileW (keeps .bak) or MoveFileExW. Creates the folder.
    // When ReplaceFileW fails after it moved <key>.bin to <key>.bak (error 1177), the .tmp is moved
    // to <key>.bin (success), else the .bak back to <key>.bin: a <key>.bin always exists afterwards.
    bool SaveWorld(const std::wstring& dir, const std::string& key, const std::vector<std::uint8_t>& bytes, std::string& error);
    // Tests: replaces ReplaceFileW (nullptr = the real one). Same arguments and result, error in GetLastError.
    using ReplaceHook = int (*)(const wchar_t* bin, const wchar_t* tmp, const wchar_t* bak);
    void SetReplaceHookForTest(ReplaceHook hook);

    // ------------------------------------------------------------------ world key (2.5)

    enum class KeySource : std::uint8_t { None, Config, Log, Online, Default };
    const char* KeySourceName(KeySource source);            // "none", "config", "log", "online", "default"
    // cave_world: lower case, [a-z0-9_-] kept, everything else '_', max 32. "" and "auto": "" (automatic).
    std::string SanitizeWorldKey(const std::string& value);
    // From the game log: the newest "[play] Load local save Slot: '<n>" after the newest "left
    // session" pattern -> "local-<n>"; else "online" when the newest join pattern is Client_Online.
    KeySource WorldKeyFromLog(const char* text, std::size_t size, std::string& key);
    // The automatic key on the Update thread (dllmain ServiceCaveWorldKey): the log tail first; after
    // 60 s online without a key one full read of the log (readFull, once), else "default".
    // Returns None while it waits (then key is empty). wait.Reset() at every session end.
    struct WorldKeyWait
    {
        std::uint32_t onlineSince = 0;                      // 0 = not waiting
        bool fullRead = false;
        void Reset() { onlineSince = 0; fullRead = false; }
    };
    using FullLogReader = bool (*)(void* ctx, std::string& text);
    KeySource ResolveWorldKey(const char* tail, std::size_t size, std::uint32_t now, WorldKeyWait& wait, FullLogReader readFull, void* ctx,
        std::string& key);

    // ------------------------------------------------------------------ log lines (5.2), pure
    // layout: the underlay's Status() ("full", "near", "off", "unavailable", ...), "none" without an underlay.
    std::size_t FormatReadyLine(char* out, std::size_t size, const char* world, KeySource source, const char* file, const char* key,
        int zoom, ViewMode mode, const char* renderer, const char* layout);
    std::size_t FormatWorldLine(char* out, std::size_t size, const char* world, KeySource source);
    std::size_t FormatViewLine(char* out, std::size_t size, const ViewChange& change, ViewMode mode, bool haveFloor, float floorY,
        float x, float y, float z, std::size_t chunks);
    std::size_t FormatModeLine(char* out, std::size_t size, ViewMode mode, const char* key);
    // A forced mode fell back to Auto by itself: "[Minimap] cave view mode=auto (was cave) | reason=jump | view=surface".
    std::size_t FormatModeAutoLine(char* out, std::size_t size, ViewMode was, const char* reason, bool caveShown);
    std::size_t FormatFileLine(char* out, std::size_t size, const char* world, const LoadOutcome& outcome);
    std::string DescribeLoaded(const LoadOutcome& outcome);  // "loaded 312 chunks, 14 stairs, 3 exits (43.1 KB)", "new", ...
    std::size_t FormatSavedLine(char* out, std::size_t size, const char* world, std::size_t chunks, std::size_t stairs, std::size_t exits,
        std::uint64_t bytes, bool first);
    std::size_t FormatSaveFailedLine(char* out, std::size_t size, const char* world, const char* reason);
    // Session end: a dirty trail that could not be saved, or a save whose result did not arrive in time.
    std::size_t FormatSaveSkippedLine(char* out, std::size_t size, const char* world, const char* reason);
    std::size_t FormatSaveUnconfirmedLine(char* out, std::size_t size, const char* world, std::uint32_t waitedMs);
    // A load that failed with a read error (sharing violation, ...) is tried again.
    std::size_t FormatReadRetryLine(char* out, std::size_t size, const char* world, const char* reason, std::uint32_t attempt,
        std::uint32_t attempts, std::uint32_t delayMs);
    // cave_map_save switched on during the session: the file was loaded and merged now.
    std::size_t FormatSavingOnLine(char* out, std::size_t size, const char* world, const char* file);
    std::size_t FormatFullLine(char* out, std::size_t size, const char* world);
    std::size_t FormatOffLine(char* out, std::size_t size, const char* reason);
    std::size_t FormatKeyLine(char* out, std::size_t size, const char* raw, std::uint32_t fallbackVk);
    std::size_t FormatFloorLine(char* out, std::size_t size, float floorY, float wasY, float x, float y, float z);
    std::size_t FormatStairLine(char* out, std::size_t size, float x, float z, float yFrom, float yTo, std::uint32_t stairs);
    std::size_t FormatExitLine(char* out, std::size_t size, std::uint8_t kind, float x, float y, float z, std::uint32_t exits);
    struct Summary
    {
        std::uint32_t viewSeconds = 0, samples = 0, recorded = 0, cells = 0, chunks = 0, rasterBuilds = 0, uploads = 0, dropped = 0;
        double rasterMaxMs = 0.0, updateMaxMs = 0.0, updateMeanMs = 0.0;
    };
    std::size_t FormatSummaryLine(char* out, std::size_t size, const Summary& summary);

    // ------------------------------------------------------------------ in-process runtime

    using LogSink = void (*)(const char* line);

    struct Config
    {
        bool enabled = true;                                // cave_map
        bool pergament = true;                              // map_style (classic: no cave view)
        bool save = true;                                   // cave_map_save
        bool allLevels = true;                              // cave_levels: all (true) or current
        bool trace = false;                                 // cave_trace (cave_trace.h)
        bool log = true;                                    // cave_detect_log (floor/stair/exit/summary lines)
        bool debug = false;                                 // debug_logging (later saves)
        std::string world;                                  // sanitised cave_world ("" = automatic)
        std::uint32_t viewKey = 0x76;                       // resolved cave_view_key (VK_F7)
    };
    // Any host thread (RefreshMinimapConfig). Switches MinimapCave::SetMapEnabled.
    void SetConfig(const Config& config);
    bool IsActive();                                        // enabled, pergament, not broken

    // Present and Update threads: one cave_view_key press. Ignored (one line per session and
    // reason) while the map is off or classic.
    // A forced mode falls back to Auto by itself at the next jump (Update) and at every session
    // end (ResetSession, a world change, a detector session reset), with one line each.
    void OnViewKey(LogSink sink);
    ViewMode Mode();
    bool IsViewShown();                                     // active and (mode Cave or (Auto and the auto view))

    // Update thread (PollGameSessionLog): the world key from the game log or the fallback.
    void NoteWorldKey(const std::string& key, KeySource source);
    // The same world has another key (cave_worlds.h): the trail so far goes into that one.
    void MergeIntoWorld(const std::string& key);
    bool HasWorldKey();

    struct UpdateContext
    {
        int zoomStep = kDefaultZoom;
        const char* renderer = "pending";                   // "cave", "unavailable", "classic", "pending"
        bool levels = false;                                // the renderer can draw all levels (cave_levels.h)
    };
    // Update thread, every Update (500 ms). Throws only std::bad_alloc and similar (the caller turns
    // the map off with SetBroken). Every lock is scoped and nothing allocates while the publish or
    // I/O lock is held, so an exception never leaves a lock held.
    void Update(std::uint32_t nowMs, const UpdateContext& context, LogSink sink);
    void SetBroken(const char* reason, LogSink sink);       // off for the process, one line
    bool IsBroken();
    // World change, Deactivate, Unload (any host thread): saves when dirty (waits <= timeoutMs for
    // the worker), then clears the session (store, view, key).
    void ResetSession(std::uint32_t timeoutMs, LogSink sink);
    // Joins the I/O worker (never from DllMain) and frees the runtime and the published raster
    // (about 1 MB; the next Update creates them again). false: the worker was still busy after
    // timeoutMs (a save running); the caller logs it.
    bool Shutdown(std::uint32_t timeoutMs);

    // Present thread. TryAcquire: on contention false (keep the last copy).
    struct PresentFrame
    {
        bool viewShown = false;
        ViewMode mode = ViewMode::Auto;                     // Mode() while active (the forced-view badge), else Auto
        bool raster = false;                                // a raster was published this session
        std::uint64_t rasterVersion = 0;                    // of the published raster
        std::uint64_t firstVersion = 0;                     // the first raster version of this session: a renderer
                                                            // copy older than this is from an earlier session
        std::int32_t westX = 0, northZ = 0;
        std::uint32_t size = 0;
        bool tail = false;
        float tailX = 0.0f, tailZ = 0.0f;
        bool underlay = false;
        std::uint32_t spriteCount = 0;
        Sprite sprites[kMaxSprites];
    };
    bool CopyPresentFrame(PresentFrame& out);
    struct PublishedRaster
    {
        const std::uint8_t* rgba = nullptr;
        std::uint32_t size = 0;                             // texels per side of one layer
        bool levels = false;                                // two layers on top of each other (cave_levels.h)
        std::uint64_t version = 0;
        std::int32_t westX = 0, northZ = 0;
        float floorY = 0.0f;                                // the current floor, or the reference height of the levels
    };
    // Calls sink(ctx, raster) once when the published raster is newer than `version` (then version =
    // the published one). The sink runs under the shared publish lock and must copy.
    using RasterSink = void (*)(void* ctx, const PublishedRaster& raster);
    bool CopyRasterIfNewer(std::uint64_t& version, RasterSink sink, void* ctx);
    void NoteUpload();                                      // summary counter (present thread)

    // The cave_trails folder itself. Without a call: next to the DLL. Before the first Update.
    void SetStorageDirectory(const std::wstring& dir);

    // Tests.
    std::wstring StorageDirectory();                         // "" when it cannot be found
    void InjectForTest(const Sample* samples, std::size_t count);   // bypasses the detector ring
    void SetViewModeForTest(ViewMode mode);
    void ResetBrokenForTest();                              // undoes SetBroken (tests run several runtime cases)
    std::uint64_t PublishedRasterVersion();
    void WaitIdleForTest(std::uint32_t timeoutMs);
}
