#pragma once

// Live fog of war (explored area) of the local player, read from the game's own
// FogOfWar object (docs/pergament-rework.md, section 5). The object pointer is the
// rcx argument of the reveal function that the named ECS system "fog_of_war" calls
// every frame; the mod hooks that function's entry and reads the tiled 1280x1280
// mask at most four times per second. Every failure shows smoke (all unexplored).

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

    // ---- pure (shared with tools/validate_fog.cpp and tests) ----
    bool ResolveHookPlan(const MinimapImage::ImageView& image, HookPlan& plan, std::string& failure);
    bool ValidateHeader(const FogObjectHeader& header, std::string& failure);
    // outLinear must hold (tilesX*32)*(tilesY*32) bytes; row 0 = north.
    void DetileMask(const std::uint8_t* tiles, std::uint32_t tilesX, std::uint32_t tilesY, std::uint8_t* outLinear);

    // ---- in-process runtime ----
    void Initialize(MinimapImage::LogSink log);
    void SetCaptureEnabled(bool enabled);
    // Periodic status lines (every 15 s) only while the host's debug_logging is on.
    void SetDebugLogging(bool enabled);
    // Installed by integration with BuildEntryHookShellcodeSaveXmm at plan.revealRva.
    void __fastcall RevealEntryHandler(void* fogOfWar, void* positionXZ, void* r8, void* r9);
    void SetLocalPlayerPosition(float worldX, float worldZ, std::uint32_t tick);
    void Tick(std::uint32_t nowMs);                          // Update + present threads; rate-limited, serialized
    // Copies the published mask (kMaskSize^2 bytes) when its version differs from inOutVersion.
    bool CopyMaskIfNewer(std::vector<std::uint8_t>& out, std::uint64_t& inOutVersion);
    float SampleRevealed(float worldX, float worldZ);       // 0..1 bilinear; 0 when not live (classic path)
    bool IsLive();                                          // a validated read in the last 2 s
    void ResetSession();                                    // drop candidates, publish zero mask, version++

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
