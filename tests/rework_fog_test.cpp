// rework_fog_test: MinimapFog without the game (docs/pergament-rework.md, 5.6).
// Build (developer prompt, repo root):
//   cl /nologo /O2 /EHsc /W4 /std:c++17 /I src /I tools tests\rework_fog_test.cpp src\rework\live_fog.cpp /Fe:build\tools\rework_fog_test.exe
// Usage: rework_fog_test.exe [<copy of enshrouded.exe> ...]. Each copy must be a build in
// tools/common/exe_builds.h, and a release run needs a copy of every build there; without
// them the run fails. --no-exe alone skips the exe checks (not enough for a release).

#include "common/exe_builds.h"
#include "rework/live_fog.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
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

    const ExeBuilds::Build* TestResolveOnExe(const wchar_t* path)
    {
        std::vector<std::uint8_t> storage;
        MinimapImage::ImageView view;
        std::string error;
        if (!MinimapTools::LoadImageFromFile(path, storage, view, error))
        {
            Check(false, "LoadImageFromFile(enshrouded.exe)");
            return nullptr;
        }
        const ExeBuilds::Build* build = ExeBuilds::Find(view);
        std::printf("exe build %s\n", ExeBuilds::Name(build));
        MinimapFog::HookPlan plan;
        std::string failure;
        const bool ok = MinimapFog::ResolveHookPlan(view, plan, failure);
        if (!ok)
            std::printf("resolve failure: %s\n", failure.c_str());
        Check(ok, "ResolveHookPlan on the exe file");
        Check(ExeBuilds::FogMatches(build, plan), "system, call and reveal of this build");
        const std::uint8_t expected[15] = { 0x40, 0x53, 0x56, 0x57, 0x41, 0x56, 0x41, 0x57, 0x48, 0x81, 0xEC, 0x80, 0x00, 0x00, 0x00 };
        Check(std::memcmp(plan.prologue, expected, sizeof(expected)) == 0, "prologue bytes");

        // Every change at the call or the reveal function must fail closed.
        const auto refused = [&](std::uint64_t rva, const std::vector<std::uint8_t>& bytes, const char* what)
        {
            const ExeBuilds::Patch patch(storage, rva, bytes);
            MinimapFog::HookPlan changed;
            std::string reason;
            Check(!MinimapFog::ResolveHookPlan(view, changed, reason) && !reason.empty() && changed.revealRva == 0, what);
        };
        if (build != nullptr)
        {
            const auto rel32 = [&](std::uint64_t target) { return ExeBuilds::U32(static_cast<std::uint32_t>(target - (build->fogCall + 5))); };
            refused(build->fogCall - 1, { 0x11 }, "another range load before the call");
            refused(build->fogCall, { 0xE9 }, "a jump instead of the call");
            refused(build->fogCall + 1, rel32(build->reveal + 2), "a call into the reveal function");
            refused(build->fogCall + 1, rel32(build->iterNext), "a call of another function");
            refused(build->fogCall + 5, { 0xF3, 0x0F, 0x10, 0x10, 0xE8 }, "a second call that looks the same");
            refused(build->reveal + 1, { 0x55 }, "another push in the reveal prologue");
            refused(build->reveal + 11, ExeBuilds::U32(0x10), "a reveal frame that is too small");
            refused(build->reveal + 18, { 0x10 }, "another tile field in the reveal function");
        }

        // The dungeon gate in fog_of_war (docs/cave-detect.md): decoded, never read.
        MinimapFog::RevealGate gate;
        std::string gateFailure;
        const bool gateOk = ok && MinimapFog::DecodeRevealGate(view, plan, gate, gateFailure);
        if (!gateOk)
            std::printf("gate failure: %s\n", gateFailure.c_str());
        Check(gateOk && build != nullptr && gate.rva == build->fogGate, "dungeon gate of this build");
        Check(gate.recordSlot == 0x30 && gate.flagOffset == 0x34 && gate.mask == 0x40000u, "gate record slot 0x30, offset 0x34, bit 18");
        if (gateOk && build != nullptr)
        {
            const auto gateRefused = [&](std::uint64_t rva, const std::vector<std::uint8_t>& bytes, const char* what)
            {
                const ExeBuilds::Patch patch(storage, rva, bytes);
                MinimapFog::HookPlan stillPlan;
                std::string reason;
                const bool hookStill = MinimapFog::ResolveHookPlan(view, stillPlan, reason);
                MinimapFog::RevealGate changed;
                reason.clear();
                const bool refusedGate = !MinimapFog::DecodeRevealGate(view, stillPlan, changed, reason) && !reason.empty() &&
                    changed.rva == 0;
                Check(hookStill && ExeBuilds::FogMatches(build, stillPlan) && refusedGate, what);
            };
            const std::size_t fixed[] = { 0, 1, 2, 3, 5, 6, 12 };
            for (std::size_t offset : fixed)
            {
                const std::uint8_t* original = view.At(build->fogGate + offset, 1);
                const std::uint8_t changedByte = static_cast<std::uint8_t>(original != nullptr ? *original ^ 0x01 : 0);
                char what[96];
                std::snprintf(what, sizeof(what), "a changed gate byte at +%zu fails the gate, not the fog hook", offset);
                gateRefused(build->fogGate + offset, { changedByte }, what);
            }
            gateRefused(build->fogGate + 8, ExeBuilds::U32(0x40001u), "a gate mask with two bits");
            gateRefused(build->fogGate + 8, ExeBuilds::U32(0u), "a gate mask of zero");
            const std::uint8_t* jump = view.At(build->fogGate + 13, 1);
            gateRefused(build->fogGate + 13, { static_cast<std::uint8_t>(jump != nullptr ? *jump + 1 : 0) },
                "a gate jump that does not land after the reveal call");
            gateRefused(build->fogCall - 0x20, { 0x48, 0x8B, 0x44, 0x24, 0x30, 0xF7, 0x40, 0x34, 0x00, 0x00, 0x04, 0x00, 0x75, 0x0F },
                "a second gate pattern before the reveal call");
        }
        MinimapFog::RevealGate noPlan;
        Check(!MinimapFog::DecodeRevealGate(view, MinimapFog::HookPlan{}, noPlan, gateFailure) && !gateFailure.empty() &&
            noPlan.rva == 0, "no gate without a hook plan");

        // A view without the system name must fail closed with a reason.
        std::vector<std::uint8_t> blank(0x2000, 0);
        MinimapImage::ImageView empty{ blank.data(), blank.size(), 0x140000000ull };
        Check(!MinimapFog::ResolveHookPlan(empty, plan, failure) && !failure.empty() && plan.revealRva == 0,
            "ResolveHookPlan fails closed on an image without fog_of_war");
        return build;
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

    bool AllZero(const std::vector<std::uint8_t>& mask)
    {
        return std::all_of(mask.begin(), mask.end(), [](std::uint8_t value) { return value == 0; });
    }

    // A read that a session change overtakes must never publish the old world. The reset lands
    // at a different point of the read each round, while a third thread keeps copying the mask
    // like the present thread does.
    void TestSessionChangeDuringRead(FakeFog& fog, const float (&position)[2])
    {
        std::vector<std::uint8_t> mask;
        std::uint64_t version = 0;
        std::atomic<bool> stop{ false };
        std::thread present([&] {
            std::vector<std::uint8_t> copy;
            std::uint64_t seen = 0;
            while (!stop.load())
            {
                MinimapFog::CopyMaskIfNewer(copy, seen);
                MinimapFog::SampleRevealed(3746.0f, 1430.0f);
                SwitchToThread();
            }
        });
        bool clean = true;
        int discarded = 0, published = 0;
        for (int round = 0; round < 200; ++round)
        {
            MinimapFog::ResetSession();
            MinimapFog::CopyMaskIfNewer(mask, version);
            const std::uint64_t before = version;
            MinimapFog::RevealEntryHandler(fog.object, const_cast<float*>(position), nullptr, nullptr);
            std::atomic<bool> started{ false };
            bool attempted = false;
            std::thread reader([&] {
                started.store(true);
                attempted = MinimapFog::Tick(GetTickCount());
            });
            while (!started.load())
                SwitchToThread();
            for (volatile int spin = 0; spin < round * 30000; spin = spin + 1)
            {
            }
            MinimapFog::ResetSession();                          // the new world has no candidate yet
            reader.join();
            MinimapFog::CopyMaskIfNewer(mask, version);
            // One version for the reset, one more if the read published before it.
            published += version == before + 2 ? 1 : 0;
            discarded += attempted && version == before + 1 ? 1 : 0;
            clean = clean && AllZero(mask) && !MinimapFog::IsLive() && MinimapFog::GetStatus().object == 0 &&
                MinimapFog::SampleRevealed(3746.0f, 1430.0f) == 0.0f;
        }
        stop.store(true);
        present.join();
        std::printf("session change: %d reads published before the reset, %d of 200 overtaken by it\n", published, discarded);
        Check(clean, "a session change before, during or after a read always leaves smoke");
    }

    // The other way round: reads that start while ResetSession runs. One that already sees the
    // new session must not still find the old world's object. A thread keeps starting reads (every
    // reset lets the next one start at once); the gap between two steps of the reset is a few
    // instructions long, so it takes many rounds (ResetSession in the old order fails every run).
    void TestReadDuringSessionChange(FakeFog& fog, const float (&position)[2])
    {
        constexpr int kRounds = 10000;
        std::vector<std::uint8_t> mask;
        std::uint64_t version = 0;
        std::atomic<int> round{ 0 }, done{ 0 };
        std::atomic<bool> stop{ false };
        std::thread reader([&] {
            for (int seen = 0; !stop.load();)
            {
                const int now = round.load();
                if (now == seen)
                    continue;
                seen = now;
                // Rate limited until the reset clears it, so this starts a read at that moment.
                for (int i = 0; i < 4000 && !MinimapFog::Tick(GetTickCount()); ++i)
                {
                }
                done.store(seen);
            }
        });
        int kept = 0;
        for (int i = 1; i <= kRounds; ++i)
        {
            MinimapFog::ResetSession();
            MinimapFog::RevealEntryHandler(fog.object, const_cast<float*>(position), nullptr, nullptr);
            round.store(i);
            for (volatile int spin = 0; spin < (i % 96) * 2; spin = spin + 1)
            {
            }
            MinimapFog::ResetSession();                          // the new world has no candidate yet
            while (done.load() != i)
                SwitchToThread();
            MinimapFog::CopyMaskIfNewer(mask, version);
            kept += !AllZero(mask) || MinimapFog::IsLive() ? 1 : 0;
        }
        stop.store(true);
        reader.join();
        std::printf("read during a session change: %d of %d rounds kept the old world\n", kept, kRounds);
        Check(kept == 0, "a read that starts during a session change never shows the old world");
    }

    std::atomic<int> g_workerCalls{ 0 };
    std::atomic<bool> g_workerBlocked{ false };
    void CountingTick(std::uint32_t nowMs)
    {
        ++g_workerCalls;
        while (g_workerBlocked.load())
            Sleep(1);
        MinimapFog::Tick(nowMs);
    }

    template <typename Condition>
    bool WaitFor(Condition condition, DWORD timeoutMs = 10000)
    {
        const DWORD start = GetTickCount();
        while (!condition())
        {
            if (GetTickCount() - start > timeoutMs)
                return false;
            Sleep(5);
        }
        return true;
    }

    void TestWorker(FakeFog& fog, const float (&position)[2])
    {
        MinimapFog::ResetSession();
        std::vector<std::uint8_t> mask;
        std::uint64_t version = 0;
        MinimapFog::CopyMaskIfNewer(mask, version);
        Check(MinimapFog::StopWorker(), "stopping without a worker is fine");

        // Runs only while a refresh is wanted.
        MinimapFog::RequestRefresh(GetTickCount() - MinimapFog::kWantedMs - 500);
        Check(MinimapFog::StartWorker(&CountingTick) && MinimapFog::StartWorker(&CountingTick), "the worker starts once");
        Sleep(600);
        Check(g_workerCalls.load() == 0, "the worker reads nothing while the minimap is not drawn");
        const auto keepAlive = [&] {
            MinimapFog::RequestRefresh(GetTickCount());
            MinimapFog::RevealEntryHandler(fog.object, const_cast<float*>(position), nullptr, nullptr);
        };
        Check(WaitFor([&] { keepAlive(); return MinimapFog::IsLive(); }), "the worker reads once the minimap is drawn");
        Check(MinimapFog::CopyMaskIfNewer(mask, version) && mask[1101u * 1280u + 468u] == 255, "the worker's read reaches the reader");

        // A stuck worker does not freeze the fog or the reader: another driver reads.
        g_workerBlocked.store(true);
        const int calls = g_workerCalls.load();
        Check(WaitFor([&] { keepAlive(); return g_workerCalls.load() > calls; }), "the worker is stuck in its tick");
        fog.Reveal(600, 1000, 200);
        bool stepped = false;
        Check(WaitFor([&] { keepAlive(); stepped = stepped || MinimapFog::TickIfOverdue(GetTickCount()); return stepped; }) &&
            MinimapFog::CopyMaskIfNewer(mask, version) && mask[1000u * 1280u + 600u] == 200,
            "with a stuck worker the present thread refreshes the fog after one second");
        Check(!MinimapFog::StopWorker(50), "a stuck worker is not waited for forever");
        Check(!MinimapFog::StartWorker(&CountingTick), "no second worker while the first has not exited");
        g_workerBlocked.store(false);
        Check(MinimapFog::StopWorker() && MinimapFog::StartWorker(), "a worker that has exited can be replaced");
        Check(MinimapFog::StopWorker() && MinimapFog::StopWorker(), "the worker stops and stopping again is fine");

        MinimapFog::ResetSession();
        MinimapFog::RevealEntryHandler(fog.object, const_cast<float*>(position), nullptr, nullptr);
        Check(!MinimapFog::TickIfOverdue(GetTickCount()), "a session reset leaves the next read to the worker and Update");
        const std::uint32_t now = GetTickCount();
        Check(MinimapFog::Tick(now) && !MinimapFog::TickIfOverdue(now + 1000) && MinimapFog::TickIfOverdue(now + 1001),
            "the present thread reads only when nothing has tried for more than one second");
    }

    void TestRows()
    {
        std::vector<std::uint8_t> a(1280u * 1280u, 0), b = a;
        Check(MinimapFog::ChangedTileRows(a.data(), b.data()) == 0, "equal tiles: no changed row");
        b[0] = 1;                                                // first byte of tile row 0
        b[40960u * 7u - 1u] = 1;                                 // last byte of tile row 6
        b[b.size() - 1u] = 1;                                    // last byte of tile row 39
        Check(MinimapFog::ChangedTileRows(a.data(), b.data()) == ((1ull << 0) | (1ull << 6) | (1ull << 39)),
            "changed bytes mark exactly their tile rows");
        // The claim behind the row-wise copy: de-tiling keeps every byte inside its tile row.
        std::vector<std::uint8_t> tiles(1280u * 1280u), linear(tiles.size());
        for (std::size_t i = 0; i < tiles.size(); ++i)
            tiles[i] = static_cast<std::uint8_t>(i / 40960u + 1u);
        MinimapFog::DetileMask(tiles.data(), 40, 40, linear.data());
        Check(tiles == linear, "a tile row covers exactly the same 32 mask rows");
        Check(MinimapFog::WorkerWaitMs(false, 0) == 250 && MinimapFog::WorkerWaitMs(true, 0) == 250 &&
            MinimapFog::WorkerWaitMs(true, 100) == 150 && MinimapFog::WorkerWaitMs(true, 249) == 16 &&
            MinimapFog::WorkerWaitMs(true, 250) == 16 && MinimapFog::WorkerWaitMs(true, 0xFFFFFFFFu) == 16,
            "the worker sleeps until the next allowed read, never less than 16 ms");
    }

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
        std::uint32_t revealAge = 0;
        Check(!MinimapFog::LocalRevealAge(GetTickCount(), revealAge), "no reveal age while capture is disabled");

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
        const std::uint32_t revealNow = GetTickCount();
        Check(MinimapFog::LocalRevealAge(revealNow, revealAge) && revealAge < 1000, "reveal age of the published object");
        Check(MinimapFog::LocalRevealAge(revealNow + 5000, revealAge) && revealAge >= 5000 && revealAge < 6000,
            "the reveal age grows while the handler is silent");

        // Unchanged content does not bump the version; the rate limit holds reads to 250 ms.
        const std::uint32_t base = GetTickCount();
        MinimapFog::RevealEntryHandler(fog.object, const_cast<float*>(position), nullptr, nullptr);
        MinimapFog::Tick(base + 300);
        Check(!MinimapFog::CopyMaskIfNewer(mask, version), "identical read keeps the version");
        fog.Reveal(500, 1100, 128);
        MinimapFog::Tick(base + 350);
        Check(!MinimapFog::CopyMaskIfNewer(mask, version), "rate limited inside 250 ms");
        MinimapFog::Tick(base + 600);
        MinimapFog::RowRange rows;
        Check(MinimapFog::CopyMaskIfNewer(mask, version, &rows) && mask[1100u * 1280u + 500u] == 128, "growth is published");
        Check(rows.first == 1088 && rows.end == 1120, "only the changed tile row (1088..1119) is reported");

        // A reader that missed versions gets every row that changed since its own.
        std::vector<std::uint8_t> late = mask;
        std::uint64_t lateVersion = version;
        fog.Reveal(10, 70, 9);                                   // tile row 2
        MinimapFog::Tick(base + 601 + 250);
        Check(MinimapFog::CopyMaskIfNewer(mask, version, &rows) && rows.first == 64 && rows.end == 96, "tile row 2 changed");
        fog.Reveal(10, 200, 9);                                  // tile row 6
        MinimapFog::Tick(base + 601 + 500);
        std::fill(late.begin() + 300 * 1280, late.begin() + 301 * 1280, static_cast<std::uint8_t>(77)); // outside: stays
        Check(MinimapFog::CopyMaskIfNewer(late, lateVersion, &rows) && rows.first == 64 && rows.end == 224 &&
            late[70u * 1280u + 10u] == 9 && late[200u * 1280u + 10u] == 9 && late[300u * 1280u] == 77,
            "a reader two versions behind gets tile rows 2 and 6, and no other row is copied");
        Check(MinimapFog::CopyMaskIfNewer(mask, version, &rows) && rows.first == 192 && rows.end == 224 && version == lateVersion,
            "the up-to-date reader gets tile row 6 only");
        std::vector<std::uint8_t> fresh;
        std::uint64_t freshVersion = 0;
        Check(MinimapFog::CopyMaskIfNewer(fresh, freshVersion, &rows) && rows.first == 0 && rows.end == 1280 && fresh == mask,
            "a new reader gets the whole mask, equal to the row-by-row copy");
        Check(!MinimapFog::CopyMaskIfNewer(mask, version, &rows) && rows.first == rows.end, "no change reports no rows");
        Check(MinimapFog::Tick(base + 601 + 750) && !MinimapFog::Tick(base + 601 + 800), "Tick tells a read from a rate-limited call");

        // Corrupt layout: three failures -> zero mask, one log line, object rejected.
        fog.Header().tilesX = 41;
        g_logLines.clear();
        MinimapFog::Tick(base + 1700);
        MinimapFog::Tick(base + 2000);
        Check(MinimapFog::GetStatus().consecutiveFailures == 2, "two failures counted");
        MinimapFog::Tick(base + 2300);
        Check(MinimapFog::CopyMaskIfNewer(mask, version), "zero mask published after 3 failures");
        allZero = true;
        for (std::uint8_t value : mask)
            allZero = allZero && value == 0;
        Check(allZero, "failure mask is all smoke");
        Check(LogContains("[Minimap] live fog unavailable: tilesX 41 is not 40") && g_logLines.size() == 1,
            "one unavailable log line with the reason");
        fog.Header().tilesX = 40;
        MinimapFog::RevealEntryHandler(fog.object, const_cast<float*>(position), nullptr, nullptr);
        MinimapFog::Tick(base + 2600);
        Check(!MinimapFog::CopyMaskIfNewer(mask, version), "rejected object stays ignored for the session");

        // Session reset: candidates dropped, zero mask, version++, object accepted again.
        MinimapFog::ResetSession();
        const std::uint64_t before = version;
        Check(MinimapFog::CopyMaskIfNewer(mask, version) && version == before + 1, "reset bumps the version");
        Check(!MinimapFog::LocalRevealAge(GetTickCount(), revealAge), "no reveal age after a session reset");
        MinimapFog::RevealEntryHandler(fog.object, const_cast<float*>(position), nullptr, nullptr);
        Check(MinimapFog::LocalRevealAge(GetTickCount(), revealAge) && revealAge < 1000,
            "before the first read, the reveal age of the only candidate");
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
        Check(!MinimapFog::LocalRevealAge(GetTickCount(), revealAge), "no reveal age with two objects and none read");
        Check(!MinimapFog::IsLive(), "ambiguous -> nothing read");

        // Off-map reveal positions and junk pointers never become candidates.
        MinimapFog::ResetSession();
        const float offMap[2] = { 20000.0f, 1430.0f };
        MinimapFog::RevealEntryHandler(fog.object, const_cast<float*>(offMap), nullptr, nullptr);
        MinimapFog::RevealEntryHandler(reinterpret_cast<void*>(0x1234), const_cast<float*>(position), nullptr, nullptr);
        MinimapFog::RevealEntryHandler(fog.object, reinterpret_cast<void*>(0x10), nullptr, nullptr);
        MinimapFog::Tick(GetTickCount());
        Check(MinimapFog::GetStatus().candidates == 0 && !MinimapFog::IsLive(), "invalid handler input ignored");

        TestSessionChangeDuringRead(fog, position);
        TestReadDuringSessionChange(fog, position);
        TestWorker(fog, position);

        MinimapFog::SetCaptureEnabled(false);
        MinimapFog::ResetSession();
    }
}

int wmain(int argc, wchar_t** argv)
{
    TestDetile();
    TestRows();
    TestValidateHeader();
    TestShellcode();
    if (ExeBuilds::NoExe(argc, argv))
        std::printf("SKIP (--no-exe): the exe checks did not run; not enough for a release\n");
    else
    {
        std::vector<const ExeBuilds::Build*> seen;
        for (int i = 1; i < argc; ++i)
            seen.push_back(TestResolveOnExe(argv[i]));
        const std::string missing = ExeBuilds::Missing(seen);
        Check(missing.empty(), ("an exe copy of every build in exe_builds.h (--no-exe runs without them); missing: " + missing).c_str());
    }
    TestRuntime();
    if (g_failures == 0)
        std::printf("rework_fog_test: all checks passed\n");
    else
        std::printf("rework_fog_test: %d check(s) failed\n", g_failures);
    return g_failures == 0 ? 0 : 1;
}
