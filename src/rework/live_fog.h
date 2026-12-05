#pragma once

// Live fog of war (explored area) of the local player, read from the game's own
// FogOfWar object (docs/pergament-rework.md, section 5). The object pointer is the
// rcx argument of the reveal function that the named ECS system "fog_of_war" calls
// every frame; the mod hooks that function's entry and reads the tiled 1280x1280
// mask at most four times per second. Every failure shows smoke (all unexplored).
// The reads run on the fog worker and on Update, not on the present thread
// (docs/minimap-performance.md).

#include <cstdint>
#include <string>
#include <vector>
#include "exe_image.h"

namespace MinimapFog
{
    constexpr std::uint32_t kMaskSize = 1280;               // == MinimapCoords::kLayerSize
    constexpr std::uint32_t kTileSize = 32;
    constexpr std::uint32_t kTilesPerAxis = 40;
    constexpr float kExpectedWorldSize = 10240.0f;
    constexpr std::uint32_t kRefreshIntervalMs = 250;        // at most 4 reads per second
    constexpr std::uint32_t kReadOverdueMs = 1000;           // no read attempt for longer: the present thread steps in
    constexpr std::uint32_t kWantedMs = 1000;                // the worker reads only this long after RequestRefresh
    constexpr std::uint32_t kCandidateStaleMs = 3000;        // handler silent longer -> candidate dropped
    constexpr std::uint32_t kMaxCandidates = 4;
    constexpr float kLocalMatchDistance = 64.0f;             // reveal position vs camera position (world units)
    constexpr std::size_t kSystemScanBytes = 0x200;
    constexpr std::size_t kPrologueSize = 15;
    constexpr std::uint8_t kObjectSignature[16] = {
        0x00, 0x00, 0x20, 0x46, 0x00, 0x00, 0x20, 0x46, 0x28, 0x00, 0x00, 0x00, 0x28, 0x00, 0x00, 0x00 };

    struct FogObjectHeader                                   // raw copy of the first 0x48 bytes
    {
        float sizeX, sizeZ;
        std::uint32_t tilesX, tilesY;
        std::uint64_t allocator, tiles, tileCount, dirtyBits, dirtyBitCount, allocator2;
        std::uint32_t dirtyCount, padding;
    };
    static_assert(sizeof(FogObjectHeader) == 0x48, "FogOfWar header size");

    struct HookPlan
    {
        std::uint64_t systemRva = 0;   // fog_of_war
        std::uint64_t callRva = 0;     // E8 of the reveal call
        std::uint64_t revealRva = 0;   // hook target
        std::uint8_t prologue[kPrologueSize] = {};
    };

    // The fog system skips the reveal call while the player's dungeon flag is set:
    // "mov rax, [rsp+slot]; test dword [rax+offset], mask; jne <after the reveal call>".
    // Only decoded (the minimap never reads the flag); the cave log infers it from the reveal
    // going silent (LocalRevealAge, docs/cave-detect.md).
    struct RevealGate
    {
        std::uint64_t rva = 0;          // the mov
        std::uint8_t recordSlot = 0;    // rsp displacement of the record pointer
        std::uint8_t flagOffset = 0;    // field tested in that record
        std::uint32_t mask = 0;         // single bit
    };

    // ---- pure (shared with tools/validate_fog.cpp and tests) ----
    bool ResolveHookPlan(const MinimapImage::ImageView& image, HookPlan& plan, std::string& failure);
    // Needs a resolved plan. Exactly one gate pattern between plan.systemRva and plan.callRva, a
    // single-bit mask and a jne that lands right after the reveal call.
    bool DecodeRevealGate(const MinimapImage::ImageView& image, const HookPlan& plan, RevealGate& gate, std::string& failure);
    bool ValidateHeader(const FogObjectHeader& header, std::string& failure);
    // outLinear must hold (tilesX*32)*(tilesY*32) bytes; row 0 = north.
    void DetileMask(const std::uint8_t* tiles, std::uint32_t tilesX, std::uint32_t tilesY, std::uint8_t* outLinear);
    // Bit r is set when tile row r (kTileSize mask rows, 0 = north) differs. Both buffers hold
    // all kTilesPerAxis^2 tiles.
    std::uint64_t ChangedTileRows(const std::uint8_t* tiles, const std::uint8_t* previous);
    // How long the worker sleeps: until the next read is allowed, or one interval while idle.
    std::uint32_t WorkerWaitMs(bool wanted, std::uint32_t attemptAgeMs);

    struct RowRange { std::uint32_t first = 0, end = 0; };   // mask rows [first, end)

    // ---- in-process runtime ----
    void Initialize(MinimapImage::LogSink log);
    void SetCaptureEnabled(bool enabled);
    // Periodic status lines (every 15 s) only while the host's debug_logging is on.
    void SetDebugLogging(bool enabled);
    // Installed by integration with BuildEntryHookShellcodeSaveXmm at plan.revealRva.
    void __fastcall RevealEntryHandler(void* fogOfWar, void* positionXZ, void* r8, void* r9);
    void SetLocalPlayerPosition(float worldX, float worldZ, std::uint32_t tick);
    // Worker + Update thread; rate-limited and serialized (a second caller returns at once).
    // True when this call went past the rate limit (it read, or looked for an object to read).
    bool Tick(std::uint32_t nowMs);
    // Present thread, every visible frame: two atomic loads. Reads itself only when neither the
    // worker nor Update has tried for kReadOverdueMs, so a missing worker cannot freeze the fog.
    bool TickIfOverdue(std::uint32_t nowMs);
    // Present thread, every visible frame: keeps the worker reading for another kWantedMs.
    void RequestRefresh(std::uint32_t nowMs);
    // Host thread. Pins this module and starts the worker, which calls tick (null = Tick) while
    // a refresh is wanted. False: no worker (Update and TickIfOverdue still refresh the mask).
    bool StartWorker(void (*tick)(std::uint32_t nowMs) = nullptr);
    // Host thread. False when the worker did not stop in time: it is left to finish, nothing it
    // uses is freed, and no second worker starts before it has exited.
    bool StopWorker(std::uint32_t timeoutMs = 5000);
    // Brings out (the caller's copy as of inOutVersion; 0 = none) up to the published version
    // and returns true when that changed it. Only tile rows that changed since then are copied;
    // changed receives the mask rows that span them.
    bool CopyMaskIfNewer(std::vector<std::uint8_t>& out, std::uint64_t& inOutVersion, RowRange* changed = nullptr);
    float SampleRevealed(float worldX, float worldZ);       // 0..1 bilinear; 0 when not live (classic path)
    bool IsLive();                                          // a validated read in the last 2 s
    void ResetSession();                                    // drop candidates, publish zero mask, version++
    // Update thread (never the game thread): how long ago the reveal handler last ran for the
    // local FogOfWar, i.e. the published object, or the only candidate before the first read.
    // False when capture is off or no such object is known this session.
    bool LocalRevealAge(std::uint32_t nowMs, std::uint32_t& ageMs);

    struct Status
    {
        bool enabled = false, live = false;
        std::uint64_t object = 0;
        std::uint32_t handlerCalls = 0, candidates = 0, lastReadTick = 0, consecutiveFailures = 0;
        std::uint64_t version = 0;
        std::uint32_t revealedPixels = 0;                   // value > 0
    };
    Status GetStatus();
}
