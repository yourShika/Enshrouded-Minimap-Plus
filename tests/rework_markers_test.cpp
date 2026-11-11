// Checks for src/rework/live_map_markers.cpp without the game (docs/pergament-rework.md, 6.6).
// Build (developer prompt, repo root):
//   cl /nologo /O2 /EHsc /W4 /std:c++17 /I src /I tools tests\rework_markers_test.cpp src\rework\live_map_markers.cpp
//      /Fe:build\tests\rework_markers_test.exe
// The exe-file check reads <Enshrouded folder>\enshrouded.exe when present (read-only) and is skipped otherwise.

#include "common/game_process.h"
#include "rework/live_map_markers.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <vector>

namespace
{
    using MinimapMarkers::Category;
    using MinimapMarkers::Layout;
    using MinimapMarkers::ListHeader;
    using MinimapMarkers::MapMarker;

    int g_failures = 0;
    int g_checks = 0;

    void Check(bool ok, const char* message)
    {
        ++g_checks;
        if (!ok)
            ++g_failures;
        std::printf("%s: %s\n", ok ? "PASS" : "FAIL", message);
    }

    template <class T> void Put(std::uint8_t* target, std::size_t offset, T value)
    {
        std::memcpy(target + offset, &value, sizeof(value));
    }

    std::int64_t Fixed(double value)
    {
        return static_cast<std::int64_t>(value * 4294967296.0);
    }

    Layout SyntheticLayout()
    {
        Layout layout;
        layout.stride = 0xA0;
        layout.mainHeader = 0x1000;
        layout.deathHeader = 0x3000;
        layout.extraHeader = 0x2000;
        layout.customAvailable = false;
        return layout;
    }

    void WriteEntry(std::uint8_t* entry, double x, double y, double z, std::uint32_t key, std::uint8_t visibility,
        std::uint32_t entity = 7, std::uint32_t markerId = 0xABCD1234)
    {
        std::memset(entry, 0, 0xA0);
        Put(entry, 0x00, entity);
        Put(entry, 0x08, markerId);
        Put(entry, 0x10, Fixed(x));
        Put(entry, 0x18, Fixed(y));
        Put(entry, 0x20, Fixed(z));
        Put(entry, 0x28, 11.5f);
        Put(entry, 0x2C, 22.5f);
        Put(entry, 0x30, key);
        entry[0x34] = visibility;
    }

    void TestParseEntry()
    {
        const Layout layout = SyntheticLayout();
        std::uint8_t entry[0xA0];
        MapMarker marker;

        WriteEntry(entry, 3641.4, 847.1, 1407.2, 0xB5D01766, MinimapMarkers::Visible, 3825468105u, 0x938AC11A);
        const bool ok = MinimapMarkers::ParseEntry(entry, layout, Category::Death, marker);
        Check(ok && std::fabs(marker.x - 3641.4f) < 0.01f && std::fabs(marker.y - 847.1f) < 0.01f &&
            std::fabs(marker.z - 1407.2f) < 0.01f, "ParseEntry decodes 32.32 fixed point");
        Check(ok && marker.key == 0xB5D01766 && marker.visibility == 2 && marker.entityId == 3825468105u &&
            marker.markerIdHash == 0x938AC11A && marker.extentA == 11.5f && marker.extentB == 22.5f,
            "ParseEntry copies key, visibility, ids and extents");
        Check(ok && marker.category == Category::Death, "ParseEntry passes the category through");

        WriteEntry(entry, -1.0, 0.0, 100.0, 1, 2);
        Check(!MinimapMarkers::ParseEntry(entry, layout, Category::Main, marker), "ParseEntry rejects x < 0");
        WriteEntry(entry, 100.0, 0.0, 10305.0, 1, 2);
        Check(!MinimapMarkers::ParseEntry(entry, layout, Category::Main, marker), "ParseEntry rejects z > 10304");
        WriteEntry(entry, 100.0, 5000.0, 100.0, 1, 2);
        Check(!MinimapMarkers::ParseEntry(entry, layout, Category::Main, marker), "ParseEntry rejects |y| > 4096");
        WriteEntry(entry, 10304.0, -4096.0, 0.0, 1, 3);
        Check(MinimapMarkers::ParseEntry(entry, layout, Category::Main, marker), "ParseEntry accepts the inclusive bounds");
        WriteEntry(entry, 100.0, 0.0, 100.0, 1, 0);
        Check(!MinimapMarkers::ParseEntry(entry, layout, Category::Main, marker), "ParseEntry drops visibility 0 (Hidden)");
        WriteEntry(entry, 100.0, 0.0, 100.0, 1, 4);
        Check(!MinimapMarkers::ParseEntry(entry, layout, Category::Main, marker), "ParseEntry drops visibility > 3");
        WriteEntry(entry, 100.0, 0.0, 100.0, 1, 1);
        Put(entry, 0x28, std::numeric_limits<float>::quiet_NaN());
        Check(MinimapMarkers::ParseEntry(entry, layout, Category::Extra, marker) && marker.extentA == 0.0f &&
            marker.visibility == MinimapMarkers::Hint, "ParseEntry keeps a hint and sanitises a NaN extent");

        Layout tiny = layout;
        tiny.stride = 0x30;
        Check(!MinimapMarkers::ParseEntry(entry, tiny, Category::Main, marker), "ParseEntry refuses a stride smaller than the fields");
    }

    void TestValidateListHeader()
    {
        std::string reason;
        const std::uint64_t at = 0x3002FB7EA70ull;
        Check(MinimapMarkers::ValidateListHeader({ at + 0x28, 61, 1024, 0x7FF6710D0D40ull }, at, reason), "inline data accepted");
        Check(MinimapMarkers::ValidateListHeader({ 0, 0, 1024, 0 }, at, reason), "empty list accepted");
        Check(MinimapMarkers::ValidateListHeader({ 0x200000000ull, 1500, 2048, 0 }, at, reason), "grown data accepted");
        Check(!MinimapMarkers::ValidateListHeader({ 0x200000000ull, 10, 1024, 0 }, at, reason), "foreign data with inline capacity rejected");
        Check(!MinimapMarkers::ValidateListHeader({ at + 0x28, 1025, 1024, 0 }, at, reason), "count > capacity rejected");
        Check(!MinimapMarkers::ValidateListHeader({ 0, 3, 1024, 0 }, at, reason), "null data with count > 0 rejected");
        Check(!MinimapMarkers::ValidateListHeader({ at + 0x28, 0, 0, 0 }, at, reason), "capacity 0 rejected");
        Check(!MinimapMarkers::ValidateListHeader({ 0x200000000ull, 10, 4097, 0 }, at, reason), "capacity > 4096 rejected");
        Check(!MinimapMarkers::ValidateListHeader({ at + 0x2C, 1, 4096, 0 }, at, reason), "misaligned data rejected");
    }

    void TestDecodeLayoutOnExe()
    {
        const wchar_t* path = L"C:\\Program Files (x86)\\Steam\\steamapps\\common\\Enshrouded\\enshrouded.exe";
        if (GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES)
        {
            std::printf("SKIP: enshrouded.exe not present, DecodeLayout file check skipped\n");
            return;
        }
        std::vector<std::uint8_t> storage;
        MinimapImage::ImageView view;
        std::string error;
        if (!MinimapTools::LoadImageFromFile(path, storage, view, error))
        {
            Check(false, ("exe loads: " + error).c_str());
            return;
        }
        Layout layout;
        std::string failure;
        const bool ok = MinimapMarkers::DecodeLayout(view, layout, failure);
        Check(ok, ("DecodeLayout on the exe file " + failure).c_str());
        // Build 26404966 values; another build may legitimately differ.
        const bool expected = layout.clearRva == 0x304470 && layout.iterInitRva == 0x9C7B80 && layout.mainHeader == 0x36EA00 &&
            layout.customHeader == 0x396A28 && layout.deathHeader == 0x3E6A78 && layout.extraHeader == 0x3BEA50 &&
            layout.stride == 0xA0 && layout.customAvailable;
        if (expected)
            Check(true, "DecodeLayout gives the build 26404966 offsets");
        else
            std::printf("INFO: decoded layout differs from build 26404966: %s\n", MinimapMarkers::DescribeLayout(layout).c_str());
        const std::uint8_t prologue[15] = { 0x48, 0x83, 0xEC, 0x38, 0x41, 0xB8, 0x10, 0x00, 0x00, 0x00, 0x48, 0x8D, 0x54, 0x24, 0x20 };
        Check(ok && std::memcmp(layout.clearPrologue, prologue, sizeof(prologue)) == 0, "clear prologue is the 15-byte entry");

        Layout empty;
        MinimapImage::ImageView invalid{};
        Check(!MinimapMarkers::DecodeLayout(invalid, empty, failure) && !failure.empty(), "DecodeLayout fails closed on an empty image");
    }

    // ---- runtime path with a fake iterator init living in this exe ----

    std::vector<std::uint64_t> g_fakeState;      // u64 storage keeps the state 8-aligned
    std::uint64_t g_fakeSystem[4] = { 1, 2, 3, 4 };
    volatile int g_sink = 0;

    __declspec(noinline) void Touch(std::uint64_t* record)
    {
        g_sink += static_cast<int>(record[0] & 1);
    }

    // Non-leaf on purpose so it has a .pdata entry (the module checks IsFunctionStartInProcess).
    __declspec(noinline) void __fastcall FakeIterInit(void* ctx, void* data, std::uint32_t size)
    {
        auto* record = static_cast<std::uint64_t*>(data);
        record[0] = reinterpret_cast<std::uint64_t>(ctx);
        record[1] = reinterpret_cast<std::uint64_t>(g_fakeState.data());
        if (size != 0x10)
            record[1] = 0;
        Touch(record);
        g_sink += 1;                             // no tail call: keeps a frame and its pdata entry
    }

    std::uint8_t* StateBytes()
    {
        return reinterpret_cast<std::uint8_t*>(g_fakeState.data());
    }

    void WriteList(std::uint32_t offset, std::uint32_t count, std::uint32_t firstKey, std::uint8_t visibility)
    {
        std::uint8_t* header = StateBytes() + offset;
        const std::uint64_t address = reinterpret_cast<std::uint64_t>(header);
        Put(header, 0x00, address + 0x28);
        Put(header, 0x08, static_cast<std::uint64_t>(count));
        Put(header, 0x10, static_cast<std::uint64_t>(1024));
        Put(header, 0x18, static_cast<std::uint64_t>(0));
        for (std::uint32_t i = 0; i < count; ++i)
            WriteEntry(header + 0x28 + i * 0xA0, 1000.0 + i, 50.0, 2000.0 + i, firstKey + i, visibility, 100 + i);
    }

    void WaitForNextCaptureWindow()
    {
        Sleep(MinimapMarkers::kCaptureIntervalMs + 20);
    }

    void TestRuntime()
    {
        const auto exeBase = reinterpret_cast<std::uint64_t>(GetModuleHandleW(nullptr));
        const std::uint64_t initRva = reinterpret_cast<std::uint64_t>(&FakeIterInit) - exeBase;
        if (!MinimapImage::IsFunctionStartInProcess(initRva))
        {
            std::printf("SKIP: fake iterator init has no primary pdata entry; runtime checks skipped\n");
            return;
        }

        MinimapMarkers::Snapshot snapshot;
        Check(!MinimapMarkers::IsAvailable(), "not available before Initialize");
        Check(!MinimapMarkers::CopySnapshot(snapshot, GetTickCount()), "no snapshot before the first capture");

        g_fakeState.assign(0x4000 / 8, 0);
        Layout layout = SyntheticLayout();
        layout.iterInitRva = initRva;
        WriteList(layout.mainHeader, 3, 0x100, MinimapMarkers::Visible);
        WriteList(layout.extraHeader, 1, 0x4ECE72CC, MinimapMarkers::Hint);
        WriteList(layout.deathHeader, 0, 0, 0);

        static std::vector<std::string> logs;
        MinimapMarkers::Initialize([](const char* message) { logs.emplace_back(message); }, layout, exeBase);
        std::uint64_t context[2] = { reinterpret_cast<std::uint64_t>(g_fakeSystem), 27 };

        MinimapMarkers::ClearEntryHandler(context, nullptr, nullptr, nullptr);
        Check(!MinimapMarkers::CopySnapshot(snapshot, GetTickCount()), "capture disabled until SetCaptureEnabled(true)");

        MinimapMarkers::SetCaptureEnabled(true);
        Check(MinimapMarkers::IsAvailable(), "available after Initialize + enable");
        MinimapMarkers::ClearEntryHandler(context, nullptr, nullptr, nullptr);
        Check(MinimapMarkers::CopySnapshot(snapshot, GetTickCount()) && snapshot.valid, "valid snapshot after a capture");
        Check(snapshot.markers.size() == 4 && snapshot.counts[0] == 3 && snapshot.counts[2] == 0 && snapshot.counts[3] == 1,
            "snapshot holds main 3, death 0, extra 1");
        Check(snapshot.markers.size() == 4 && snapshot.markers[0].key == 0x100 && snapshot.markers[3].category == Category::Extra &&
            snapshot.markers[3].visibility == MinimapMarkers::Hint, "main entries first, extra entry tagged");
        Check(context[1] == 27, "the game's iterator context is not modified");
        MinimapMarkers::Snapshot early;
        Check(MinimapMarkers::CopySnapshot(early, snapshot.captureTick - 5), "a capture newer than the caller's tick still counts");
        const std::uint64_t firstSequence = snapshot.sequence;

        WriteList(layout.mainHeader, 5, 0x200, MinimapMarkers::Completed);
        MinimapMarkers::ClearEntryHandler(context, nullptr, nullptr, nullptr);
        MinimapMarkers::CopySnapshot(snapshot, GetTickCount());
        Check(snapshot.sequence == firstSequence && snapshot.counts[0] == 3, "a second entry within 100 ms is rate limited");

        WaitForNextCaptureWindow();
        MinimapMarkers::ClearEntryHandler(context, nullptr, nullptr, nullptr);
        MinimapMarkers::CopySnapshot(snapshot, GetTickCount());
        Check(snapshot.sequence > firstSequence && snapshot.counts[0] == 5 && snapshot.markers[0].visibility == 3,
            "the next window captures the rebuilt list");

        Check(!MinimapMarkers::CopySnapshot(snapshot, GetTickCount() + 5000), "snapshot older than maxAgeMs is refused");

        // A broken secondary list is skipped, main stays valid.
        Put(StateBytes() + layout.deathHeader, 0x10, static_cast<std::uint64_t>(0));
        WaitForNextCaptureWindow();
        MinimapMarkers::ClearEntryHandler(context, nullptr, nullptr, nullptr);
        Check(MinimapMarkers::CopySnapshot(snapshot, GetTickCount()) && snapshot.counts[0] == 5,
            "a broken death list does not hide main markers");
        WriteList(layout.deathHeader, 0, 0, 0);

        // Main invalid -> invalid snapshot immediately, disabled after kDisableAfterFailures.
        Put(StateBytes() + layout.mainHeader, 0x08, static_cast<std::uint64_t>(2000));
        WaitForNextCaptureWindow();
        MinimapMarkers::ClearEntryHandler(context, nullptr, nullptr, nullptr);
        Check(!MinimapMarkers::CopySnapshot(snapshot, GetTickCount()), "invalid main list publishes no POIs");
        Check(MinimapMarkers::IsAvailable(), "one failure does not disable capture");
        for (std::uint32_t i = 1; i < MinimapMarkers::kDisableAfterFailures; ++i)
        {
            WaitForNextCaptureWindow();
            MinimapMarkers::ClearEntryHandler(context, nullptr, nullptr, nullptr);
        }
        Check(!MinimapMarkers::IsAvailable() && MinimapMarkers::GetStatus().disabled, "disabled after 50 invalid captures");
        bool logged = false;
        for (const std::string& line : logs)
            logged = logged || line.find("[Minimap] world-map marker capture disabled: ") == 0;
        Check(logged, "disable is logged with the [Minimap] prefix");

        // ResetSession re-arms for the next world and clears the snapshot.
        WriteList(layout.mainHeader, 2, 0x300, MinimapMarkers::Visible);
        MinimapMarkers::ResetSession();
        Check(MinimapMarkers::IsAvailable() && !MinimapMarkers::CopySnapshot(snapshot, GetTickCount()),
            "ResetSession clears the snapshot and re-arms capture");
        std::uint64_t uiState = 1;
        std::uint32_t uiGeneration = 0;
        Check(!MinimapMarkers::GetUiState(uiState, uiGeneration, GetTickCount()) && uiState == 0,
            "GetUiState is false after ResetSession");
        WaitForNextCaptureWindow();
        MinimapMarkers::ClearEntryHandler(context, nullptr, nullptr, nullptr);
        Check(MinimapMarkers::CopySnapshot(snapshot, GetTickCount()) && snapshot.counts[0] == 2, "capture works after ResetSession");
        Check(MinimapMarkers::GetUiState(uiState, uiGeneration, GetTickCount()) &&
            uiState == reinterpret_cast<std::uint64_t>(g_fakeState.data()), "GetUiState returns the state of the last valid capture");
        {
            // A reset pairs the new generation with no state: the previous session's pointer is gone at once,
            // and a capture tick from before the reset cannot make it current again.
            const std::uint32_t before = uiGeneration;
            MinimapMarkers::ResetSession();
            std::uint64_t afterState = 1;
            std::uint32_t afterGeneration = before;
            Check(!MinimapMarkers::GetUiState(afterState, afterGeneration, GetTickCount()) && afterState == 0 &&
                afterGeneration == before + 1, "ResetSession bumps the generation and drops the UI state together");
            WaitForNextCaptureWindow();
            MinimapMarkers::ClearEntryHandler(context, nullptr, nullptr, nullptr);
            Check(MinimapMarkers::GetUiState(afterState, afterGeneration, GetTickCount()) && afterGeneration == before + 1,
                "a capture after the reset publishes under the new generation");
        }

        // An unreadable UI state fails closed instead of faulting.
        g_fakeState.clear();
        g_fakeState.shrink_to_fit();
        WaitForNextCaptureWindow();
        MinimapMarkers::ClearEntryHandler(context, nullptr, nullptr, nullptr);
        Check(!MinimapMarkers::CopySnapshot(snapshot, GetTickCount()), "null UI state publishes no POIs");
        MinimapMarkers::SetCaptureEnabled(false);
        Check(!MinimapMarkers::IsAvailable(), "SetCaptureEnabled(false) makes the module unavailable");
    }
}

int main()
{
    TestParseEntry();
    TestValidateListHeader();
    TestDecodeLayoutOnExe();
    TestRuntime();
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
