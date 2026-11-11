// rework_fog_test: MinimapFog without the game (docs/pergament-rework.md, 5.6).
// Build (developer prompt, repo root):
//   cl /nologo /O2 /EHsc /W4 /std:c++17 /I src /I tools tests\rework_fog_test.cpp src\rework\live_fog.cpp /Fe:build\tools\rework_fog_test.exe

#include "common/game_process.h"
#include "rework/live_fog.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace
{
    int g_failures = 0;
    std::vector<std::string> g_logLines;

    void Check(bool condition, const char* what)
    {
        if (!condition)
        {
            ++g_failures;
            std::printf("FAIL: %s\n", what);
        }
    }

    void CaptureLog(const char* message)
    {
        g_logLines.emplace_back(message);
    }

    bool LogContains(const char* text)
    {
        for (const std::string& line : g_logLines)
            if (line.find(text) != std::string::npos)
                return true;
        return false;
    }

    std::uint8_t Encode(std::uint32_t tile, std::uint32_t row, std::uint32_t column)
    {
        return static_cast<std::uint8_t>(tile * 7u + row * 37u + column * 3u + (tile >> 3));
    }

    void TestDetile()
    {
        constexpr std::uint32_t tiles = MinimapFog::kTilesPerAxis;
        constexpr std::uint32_t size = MinimapFog::kMaskSize;
        std::vector<std::uint8_t> tiled(static_cast<std::size_t>(tiles) * tiles * 1024);
        for (std::uint32_t tile = 0; tile < tiles * tiles; ++tile)
            for (std::uint32_t row = 0; row < 32; ++row)
                for (std::uint32_t column = 0; column < 32; ++column)
                    tiled[tile * 1024 + row * 32 + column] = Encode(tile, row, column);

        std::vector<std::uint8_t> linear(static_cast<std::size_t>(size) * size, 0xCD);
        MinimapFog::DetileMask(tiled.data(), tiles, tiles, linear.data());
        std::size_t mismatches = 0;
        for (std::uint32_t y = 0; y < size; ++y)
            for (std::uint32_t x = 0; x < size; ++x)
            {
                // value(x,y) = tiles[((y>>5)*tilesX + (x>>5))*1024 + ((y&31)<<5) + (x&31)]
                const std::uint8_t expected = tiled[((y >> 5) * tiles + (x >> 5)) * 1024 + ((y & 31) << 5) + (x & 31)];
                mismatches += linear[static_cast<std::size_t>(y) * size + x] != expected ? 1 : 0;
            }
        Check(mismatches == 0, "DetileMask matches the tile formula for every pixel");
        Check(linear[0] == Encode(0, 0, 0), "corner (0,0) = tile 0");
        Check(linear[1279] == Encode(39, 0, 31), "corner (1279,0) = tile 39");
        Check(linear[1279u * size] == Encode(39u * 40u, 31, 0), "corner (0,1279) = tile 1560");
        Check(linear[1279u * size + 1279u] == Encode(1599, 31, 31), "corner (1279,1279) = tile 1599");
    }

    MinimapFog::FogObjectHeader GoodHeader()
    {
        MinimapFog::FogObjectHeader header{};
        header.sizeX = 10240.0f;
        header.sizeZ = 10240.0f;
        header.tilesX = 40;
        header.tilesY = 40;
        header.allocator = 0x10029AF7C68ull;
        header.tiles = 0x3004F24CB40ull;
        header.tileCount = 1600;
        header.dirtyBits = 0x3004F3DCB70ull;
        header.dirtyBitCount = 1600;
        return header;
    }

    void TestValidateHeader()
    {
        std::string failure;
        Check(MinimapFog::ValidateHeader(GoodHeader(), failure), "good header passes");
        const auto bad = [&](void (*mutate)(MinimapFog::FogObjectHeader&), const char* what)
        {
            MinimapFog::FogObjectHeader header = GoodHeader();
            mutate(header);
            std::string reason;
            const bool rejected = !MinimapFog::ValidateHeader(header, reason) && !reason.empty();
            Check(rejected, what);
        };
        bad([](MinimapFog::FogObjectHeader& h) { h.sizeX = 10000.0f; }, "sizeX 10000 rejected");
        bad([](MinimapFog::FogObjectHeader& h) { h.sizeX = std::nanf(""); }, "sizeX NaN rejected");
        bad([](MinimapFog::FogObjectHeader& h) { h.sizeZ = 10241.0f; }, "sizeZ 10241 rejected");
        bad([](MinimapFog::FogObjectHeader& h) { h.tilesX = 41; }, "tilesX 41 rejected");
        bad([](MinimapFog::FogObjectHeader& h) { h.tilesY = 32; }, "tilesY 32 rejected");
        bad([](MinimapFog::FogObjectHeader& h) { h.tileCount = 1601; }, "tileCount 1601 rejected");
        bad([](MinimapFog::FogObjectHeader& h) { h.dirtyBitCount = 1599; }, "dirty bit count mismatch rejected");
        bad([](MinimapFog::FogObjectHeader& h) { h.tiles = 0; }, "null tiles rejected");
        bad([](MinimapFog::FogObjectHeader& h) { h.tiles = 0x3004F24CB43ull; }, "misaligned tiles rejected");
        bad([](MinimapFog::FogObjectHeader& h) { h.tiles = 0xFFFF800000000000ull; }, "kernel tiles pointer rejected");
        bad([](MinimapFog::FogObjectHeader& h) { h.dirtyBits = 0; }, "null dirty bits rejected");
    }

    void TestShellcode()
    {
        const std::uint8_t prologue[15] = { 0x40, 0x53, 0x56, 0x57, 0x41, 0x56, 0x41, 0x57, 0x48, 0x81, 0xEC, 0x80, 0x00, 0x00, 0x00 };
        const auto code = MinimapImage::BuildEntryHookShellcodeSaveXmm(prologue, sizeof(prologue));
        Check(code.size() == 126, "save-xmm stub is 126 bytes with 15 stolen bytes");
        Check(MinimapImage::kSaveXmmHandlerImmOffset == 49 && code.size() > 50 && code[47] == 0x48 && code[48] == 0xB8,
            "handler imm64 at offset 49 (after mov rax)");
        Check(code.size() >= 121 && std::memcmp(code.data() + 106, prologue, sizeof(prologue)) == 0, "stolen bytes at 106");
        Check(code.size() == 126 && code[121] == 0xE9, "jmp rel32 at 121");
    }

    void TestResolveOnExe()
    {
        const wchar_t* path = L"C:\\Program Files (x86)\\Steam\\steamapps\\common\\Enshrouded\\enshrouded.exe";
        if (GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES)
        {
            std::printf("skip: %ls not found\n", path);
            return;
        }
        std::vector<std::uint8_t> storage;
        MinimapImage::ImageView view;
        std::string error;
        if (!MinimapTools::LoadImageFromFile(path, storage, view, error))
        {
            Check(false, "LoadImageFromFile(enshrouded.exe)");
            return;
        }
        MinimapFog::HookPlan plan;
        std::string failure;
        const bool ok = MinimapFog::ResolveHookPlan(view, plan, failure);
        if (!ok)
            std::printf("resolve failure: %s\n", failure.c_str());
        Check(ok, "ResolveHookPlan on the exe file");
        Check(plan.revealRva == 0x3A2780, "reveal = 0x3A2780 (build 26404966)");
        Check(plan.systemRva == 0x30C670 && plan.callRva == 0x30C734, "fog_of_war 0x30C670, E8 at 0x30C734");
        const std::uint8_t expected[15] = { 0x40, 0x53, 0x56, 0x57, 0x41, 0x56, 0x41, 0x57, 0x48, 0x81, 0xEC, 0x80, 0x00, 0x00, 0x00 };
        Check(std::memcmp(plan.prologue, expected, sizeof(expected)) == 0, "prologue bytes");

        // A view without the system name must fail closed with a reason.
        std::vector<std::uint8_t> blank(0x2000, 0);
        MinimapImage::ImageView empty{ blank.data(), blank.size(), 0x140000000ull };
        Check(!MinimapFog::ResolveHookPlan(empty, plan, failure) && !failure.empty() && plan.revealRva == 0,
            "ResolveHookPlan fails closed on an image without fog_of_war");
    }

    // Fake FogOfWar in our own memory, laid out like the game's (tiles at obj+0x98).
    struct FakeFog
    {
        std::vector<std::uint8_t> storage;
        std::uint8_t* object = nullptr;
        std::uint64_t dirty[25] = {};

        FakeFog()
        {
            storage.assign(0x100 + 1600 * 1024, 0);
            object = storage.data() + 0x10; // 16-byte aligned like a heap block
            MinimapFog::FogObjectHeader header = GoodHeader();
            header.tiles = reinterpret_cast<std::uint64_t>(object + 0x98);
            header.dirtyBits = reinterpret_cast<std::uint64_t>(dirty);
            std::memcpy(object, &header, sizeof(header));
        }

        MinimapFog::FogObjectHeader& Header() { return *reinterpret_cast<MinimapFog::FogObjectHeader*>(object); }

        void Reveal(std::uint32_t x, std::uint32_t y, std::uint8_t value)
        {
            object[0x98 + ((y >> 5) * 40 + (x >> 5)) * 1024 + ((y & 31) << 5) + (x & 31)] = value;
        }
    };

    void TestRuntime()
    {
        MinimapFog::Initialize(&CaptureLog);
        std::vector<std::uint8_t> mask;
        std::uint64_t version = 0;
        Check(MinimapFog::CopyMaskIfNewer(mask, version), "first copy delivers the initial mask (version 0 -> 1)");
        Check(version == 1 && mask.size() == 1280u * 1280u, "initial version 1, 1280^2 bytes");
        bool allZero = true;
        for (std::uint8_t value : mask)
            allZero = allZero && value == 0;
        Check(allZero, "initial mask is all smoke");
        Check(!MinimapFog::CopyMaskIfNewer(mask, version), "no copy when the version is unchanged");
        Check(MinimapFog::SampleRevealed(3746.0f, 1430.0f) == 0.0f && !MinimapFog::IsLive(), "not live before any read");

        // Player pixel from the investigation: (3746, 1430) -> (468, 1101).
        FakeFog fog;
        for (std::uint32_t y = 1090; y < 1112; ++y)
            for (std::uint32_t x = 456; x < 480; ++x)
                fog.Reveal(x, y, 255);
        const float position[2] = { 3746.0f, 1430.0f };

        // Disabled: the handler ignores calls.
        MinimapFog::RevealEntryHandler(fog.object, const_cast<float*>(position), nullptr, nullptr);
        MinimapFog::Tick(GetTickCount());
        Check(MinimapFog::GetStatus().handlerCalls == 0, "handler ignores calls while capture is disabled");

        MinimapFog::SetCaptureEnabled(true);
        MinimapFog::RevealEntryHandler(fog.object, const_cast<float*>(position), nullptr, nullptr);
        MinimapFog::SetLocalPlayerPosition(3748.0f, 1428.0f, GetTickCount());
        MinimapFog::Tick(GetTickCount());
        Check(MinimapFog::IsLive(), "live after a validated read");
        Check(MinimapFog::CopyMaskIfNewer(mask, version) && version == 2, "new mask published (version 2)");
        Check(mask[1101u * 1280u + 468u] == 255 && mask[178u * 1280u + 468u] == 0, "north-up: (468,1101) revealed, flipped row not");
        Check(MinimapFog::SampleRevealed(3746.0f, 1430.0f) > 0.99f, "SampleRevealed at the player is 1");
        Check(MinimapFog::SampleRevealed(3746.0f, 8810.0f) == 0.0f, "SampleRevealed with z flipped is 0");
        const MinimapFog::Status status = MinimapFog::GetStatus();
        Check(status.object == reinterpret_cast<std::uint64_t>(fog.object) && status.revealedPixels == 22u * 24u,
            "status reports the object and the revealed pixel count");

        // Unchanged content does not bump the version; the rate limit holds reads to 250 ms.
        const std::uint32_t base = GetTickCount();
        MinimapFog::RevealEntryHandler(fog.object, const_cast<float*>(position), nullptr, nullptr);
        MinimapFog::Tick(base + 300);
        Check(!MinimapFog::CopyMaskIfNewer(mask, version), "identical read keeps the version");
        fog.Reveal(500, 1100, 128);
        MinimapFog::Tick(base + 350);
        Check(!MinimapFog::CopyMaskIfNewer(mask, version), "rate limited inside 250 ms");
        MinimapFog::Tick(base + 600);
        Check(MinimapFog::CopyMaskIfNewer(mask, version) && mask[1100u * 1280u + 500u] == 128, "growth is published");

        // Corrupt layout: three failures -> zero mask, one log line, object rejected.
        fog.Header().tilesX = 41;
        g_logLines.clear();
        MinimapFog::Tick(base + 900);
        MinimapFog::Tick(base + 1200);
        Check(MinimapFog::GetStatus().consecutiveFailures == 2, "two failures counted");
        MinimapFog::Tick(base + 1500);
        Check(MinimapFog::CopyMaskIfNewer(mask, version), "zero mask published after 3 failures");
        allZero = true;
        for (std::uint8_t value : mask)
            allZero = allZero && value == 0;
        Check(allZero, "failure mask is all smoke");
        Check(LogContains("[Minimap] live fog unavailable: tilesX 41 is not 40") && g_logLines.size() == 1,
            "one unavailable log line with the reason");
        fog.Header().tilesX = 40;
        MinimapFog::RevealEntryHandler(fog.object, const_cast<float*>(position), nullptr, nullptr);
        MinimapFog::Tick(base + 1800);
        Check(!MinimapFog::CopyMaskIfNewer(mask, version), "rejected object stays ignored for the session");

        // Session reset: candidates dropped, zero mask, version++, object accepted again.
        MinimapFog::ResetSession();
        const std::uint64_t before = version;
        Check(MinimapFog::CopyMaskIfNewer(mask, version) && version == before + 1, "reset bumps the version");
        MinimapFog::RevealEntryHandler(fog.object, const_cast<float*>(position), nullptr, nullptr);
        MinimapFog::SetLocalPlayerPosition(3748.0f, 1428.0f, GetTickCount());
        MinimapFog::Tick(GetTickCount());
        Check(MinimapFog::CopyMaskIfNewer(mask, version) && mask[1101u * 1280u + 468u] == 255, "object accepted again after reset");

        // Two players: the camera position picks the local one; without it, keep the earlier choice.
        FakeFog other;
        other.Reveal(100, 100, 255);
        const float otherPosition[2] = { 804.0f, 9436.0f };
        MinimapFog::ResetSession();
        MinimapFog::CopyMaskIfNewer(mask, version);
        MinimapFog::RevealEntryHandler(other.object, const_cast<float*>(otherPosition), nullptr, nullptr);
        MinimapFog::RevealEntryHandler(fog.object, const_cast<float*>(position), nullptr, nullptr);
        MinimapFog::SetLocalPlayerPosition(3750.0f, 1425.0f, GetTickCount());
        MinimapFog::Tick(GetTickCount());
        Check(MinimapFog::CopyMaskIfNewer(mask, version) && mask[1101u * 1280u + 468u] == 255 && mask[100u * 1280u + 100u] == 0,
            "camera position selects the local FogOfWar");

        MinimapFog::ResetSession();
        MinimapFog::CopyMaskIfNewer(mask, version);
        g_logLines.clear();
        MinimapFog::RevealEntryHandler(other.object, const_cast<float*>(otherPosition), nullptr, nullptr);
        MinimapFog::RevealEntryHandler(fog.object, const_cast<float*>(position), nullptr, nullptr);
        MinimapFog::Tick(GetTickCount());
        Check(LogContains("[Minimap] live fog ambiguous: 2 FogOfWar objects; showing unexplored"), "ambiguity logged");
        Check(!MinimapFog::IsLive(), "ambiguous -> nothing read");

        // Off-map reveal positions and junk pointers never become candidates.
        MinimapFog::ResetSession();
        const float offMap[2] = { 20000.0f, 1430.0f };
        MinimapFog::RevealEntryHandler(fog.object, const_cast<float*>(offMap), nullptr, nullptr);
        MinimapFog::RevealEntryHandler(reinterpret_cast<void*>(0x1234), const_cast<float*>(position), nullptr, nullptr);
        MinimapFog::RevealEntryHandler(fog.object, reinterpret_cast<void*>(0x10), nullptr, nullptr);
        MinimapFog::Tick(GetTickCount());
        Check(MinimapFog::GetStatus().candidates == 0 && !MinimapFog::IsLive(), "invalid handler input ignored");

        MinimapFog::SetCaptureEnabled(false);
        MinimapFog::ResetSession();
    }
}

int main()
{
    TestDetile();
    TestValidateHeader();
    TestShellcode();
    TestResolveOnExe();
    TestRuntime();
    if (g_failures == 0)
        std::printf("rework_fog_test: all checks passed\n");
    else
        std::printf("rework_fog_test: %d check(s) failed\n", g_failures);
    return g_failures == 0 ? 0 : 1;
}
