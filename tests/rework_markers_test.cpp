// Checks for src/rework/live_map_markers.cpp without the game (docs/pergament-rework.md, 6.6).
// Build (developer prompt, repo root):
//   cl /nologo /O2 /EHsc /W4 /std:c++17 /I src /I tools tests\rework_markers_test.cpp src\rework\live_map_markers.cpp
//      /Fe:build\tests\rework_markers_test.exe
// Usage: rework_markers_test.exe [<copy of enshrouded.exe> ...]. Each copy must be a build in
// tools/common/exe_builds.h, and a release run needs a copy of every build there; without
// them the run fails. --no-exe alone skips the exe checks (not enough for a release).

#include "common/exe_builds.h"
#include "rework/camera_iterators.h"
#include "rework/live_map_markers.h"
#include "rework/local_player_layout.h"

#include <algorithm>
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
        layout.clearHeaders[0] = layout.mainHeader;
        layout.clearHeaders[1] = layout.deathHeader;
        layout.clearHeaders[2] = layout.extraHeader;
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

    // ---- exe copies ----

    struct Exe
    {
        std::vector<std::uint8_t> storage;
        MinimapImage::ImageView view;
        const ExeBuilds::Build* build = nullptr;

        std::uint8_t Byte(std::uint64_t rva) const { return storage[static_cast<std::size_t>(rva)]; }
    };

    std::vector<std::uint64_t> Find(const Exe& exe, std::uint64_t start, const char* pattern)
    {
        std::uint64_t found[16] = {};
        const std::size_t count = MinimapImage::FindPatternRvas(exe.view, start, 0xA00, pattern, found, 16);
        return std::vector<std::uint64_t>(found, found + (std::min)(count, std::size_t{ 16 }));
    }

    // One change to the image. The UI state must still decode, and exactly the lists in `want`
    // (Main, Death, Extra, Custom) with their right offsets; the others are off and noted.
    void CheckLists(Exe& exe, const char* name, std::uint64_t rva, const std::vector<std::uint8_t>& bytes, const char* want)
    {
        const ExeBuilds::Patch patch(exe.storage, rva, bytes);
        const ExeBuilds::Build& build = *exe.build;
        Layout l;
        std::string notes;
        const bool ok = MinimapMarkers::DecodeLayout(exe.view, l, notes);
        const auto as = [want](char list, std::uint32_t offset, std::uint32_t expected)
        {
            return offset == (std::strchr(want, list) != nullptr ? expected : 0u);
        };
        const bool same = ok && l.clearRva == build.clear && l.iterInitRva == build.iterInit && as('M', l.mainHeader, build.mainList) &&
            as('D', l.deathHeader, build.deathList) && as('E', l.extraHeader, build.extraList) &&
            as('C', l.customHeader, build.customList) && l.customAvailable == (l.customHeader != 0) &&
            notes.empty() == (std::strlen(want) == 4);
        Check(same, (std::string(name) + ": lists " + (*want != 0 ? want : "none") + (notes.empty() ? "" : " | " + notes)).c_str());
    }

    // The whole decode fails: clear hook, iterator init or the three cleared lists.
    void CheckRefused(Exe& exe, const char* name, std::uint64_t rva, const std::vector<std::uint8_t>& bytes)
    {
        const ExeBuilds::Patch patch(exe.storage, rva, bytes);
        Layout l;
        std::string failure;
        const bool ok = MinimapMarkers::DecodeLayout(exe.view, l, failure);
        Check(!ok && !failure.empty(), (std::string(name) + ": refused | " + failure).c_str());
    }

    // An instruction with a disp32 in the part of custom_map_markers_ui that the decoder reads.
    // 0 = not exactly one.
    std::uint64_t FindCustom(const Exe& exe, std::vector<std::uint8_t> code, std::uint32_t disp)
    {
        const std::vector<std::uint8_t> bytes = ExeBuilds::U32(disp);
        code.insert(code.end(), bytes.begin(), bytes.end());
        const auto begin = exe.storage.begin() + static_cast<std::ptrdiff_t>(exe.build->custom), end = begin + 0x200;
        const auto found = std::search(begin, end, code.begin(), code.end());
        if (found == end || std::search(found + 1, end, code.begin(), code.end()) != end)
            return 0;
        return static_cast<std::uint64_t>(found - exe.storage.begin());
    }

    // rel32 of a call at callRva to target.
    std::vector<std::uint8_t> Rel32(std::uint64_t callRva, std::uint64_t target)
    {
        return ExeBuilds::U32(static_cast<std::uint32_t>(target - (callRva + 5)));
    }

    void TestListDrift(Exe& exe)
    {
        using ExeBuilds::U32;
        const ExeBuilds::Build& build = *exe.build;
        const std::uint64_t replicate = build.replicate;
        const std::vector<std::uint64_t> joins = Find(exe, replicate, "49 0F 44 C9 48 03 4D ?? E8");
        const std::vector<std::uint64_t> deaths = Find(exe, replicate, "75 07 B9 ?? ?? ?? ?? EB ??");
        const std::vector<std::uint64_t> extras = Find(exe, replicate, "41 B9 ?? ?? ?? ??");
        const std::vector<std::uint64_t> noise = Find(exe, replicate, "48 8B 55 88 E8 ?? ?? ?? ?? 80 38 00");
        const std::vector<std::uint64_t> keys = Find(exe, replicate, "69 C2 93 01 00 01 89 46 30");
        const std::vector<std::uint64_t> visibilities = Find(exe, replicate, "0F B6 08 88 4E 34");
        const std::vector<std::uint64_t> customs = Find(exe, build.custom, "48 8D B7 ?? ?? ?? ??");
        const std::vector<std::uint64_t> shifts = Find(exe, build.allocator, "48 8D 0C 80 48 8B 03 48 C1 E1 05");
        const std::uint32_t customList = build.customList;
        const std::vector<std::uint64_t> others = Find(exe, build.custom, "48 8D 9F ?? ?? ?? ?? 89 87");   // lea rbx,[rdi+another object]
        const std::vector<std::uint64_t> fills = Find(exe, build.custom, "48 8B 46 08 4C 8D 04 80 ?? ?? 49 C1 E0 05 4C 03 06");
        const std::uint64_t reset = FindCustom(exe, { 0x4C, 0x89, 0xBF }, customList + 8);
        const std::uint64_t load = FindCustom(exe, { 0x48, 0x8B, 0x97 }, customList + 8);
        const std::uint64_t capacity = FindCustom(exe, { 0x48, 0x3B, 0x97 }, customList + 0x10);
        std::uint64_t mainSelect = 0;
        for (std::uint64_t rva = deaths.size() == 1 ? deaths[0] + 9 : 0; joins.size() == 1 && rva != 0 && rva < joins[0]; ++rva)
        {
            std::uint32_t imm = 0;
            if (exe.Byte(rva) == 0xB9 && exe.view.ReadRva(rva + 1, imm) && imm == build.mainList)
                mainSelect = rva;
        }
        if (mainSelect == 0 || extras.size() != 2 || noise.size() != 1 || keys.size() != 1 || visibilities.size() != 1 ||
            customs.size() != 1 || shifts.empty() || others.empty() || others[0] <= customs[0] || fills.empty() ||
            reset == 0 || load == 0 || capacity == 0)
        {
            Check(false, "every drift site is found");
            return;
        }
        const std::uint64_t join = joins[0], death = deaths[0];

        CheckLists(exe, "unchanged", replicate, { exe.Byte(replicate) }, "MDEC");
        // What broke build 27054636: operand bytes that look like `mov ecx,imm32` / `mov r9d,imm32`.
        CheckLists(exe, "B9 inside a rel32", noise[0] + 5, { 0xF1, 0x49, 0xB9, 0x00 }, "MDEC");
        CheckLists(exe, "41 B9 inside a rel32", noise[0] + 5, { 0xF1, 0x41, 0xB9, 0x00 }, "MDEC");

        CheckLists(exe, "death select + 8", death + 3, U32(build.deathList + 8), "C");
        CheckLists(exe, "death select jumps past the join", death + 8, { static_cast<std::uint8_t>(exe.Byte(death + 8) + 1) }, "C");
        CheckLists(exe, "death select = main", death + 3, U32(build.mainList), "EC");
        CheckLists(exe, "death select = extra", death + 3, U32(build.extraList), "MC");
        CheckLists(exe, "main select + 8", mainSelect + 1, U32(build.mainList + 8), "DEC");
        CheckLists(exe, "main select = extra", mainSelect + 1, U32(build.extraList), "DC");
        CheckLists(exe, "main select = death", mainSelect + 1, U32(build.deathList), "EC");
        CheckLists(exe, "main select into r9d", mainSelect - 1, { 0x41 }, "DC");
        CheckLists(exe, "first extra select + 8", extras[0] + 2, U32(build.extraList + 8), "MDC");
        CheckLists(exe, "second extra select = death", extras[1] + 2, U32(build.deathList), "MDC");
        CheckLists(exe, "no cmove", join, { 0x0F, 0x1F, 0x40, 0x00 }, "");
        CheckLists(exe, "cmovne instead of cmove", join + 2, { 0x45 }, "");
        CheckLists(exe, "allocator call into a function", join + 9, Rel32(join + 8, build.allocator + 4), "");
        CheckLists(exe, "another allocator", join + 9, Rel32(join + 8, build.clear), "");
        CheckLists(exe, "another allocator stride", shifts[0] + 10, { 0x06 }, "MDE");
        CheckLists(exe, "key store at +34h", keys[0] + 8, { 0x34 }, "");
        CheckLists(exe, "visibility store at +35h", visibilities[0] + 5, { 0x35 }, "");

        // The custom lea must name the list that the function empties, checks and fills.
        const std::uint64_t custom = customs[0];
        const auto copy = [&exe](std::uint64_t begin, std::uint64_t end)
        {
            return std::vector<std::uint8_t>(exe.storage.begin() + static_cast<std::ptrdiff_t>(begin),
                exe.storage.begin() + static_cast<std::ptrdiff_t>(end));
        };
        CheckLists(exe, "custom list = main", custom + 3, U32(build.mainList), "MDE");
        CheckLists(exe, "custom list + 8", custom + 3, U32(customList + 8), "MDE");
        CheckLists(exe, "custom list = the other object", custom + 3, copy(others[0] + 3, others[0] + 7), "MDE");
        std::vector<std::uint8_t> swapped = copy(custom + 2, others[0] + 3);
        std::swap(swapped.front(), swapped.back());
        CheckLists(exe, "rsi and rbx swapped in the two leas", custom + 2, swapped, "MDE");
        for (const std::uint32_t bit : { 0x8u, 0x800u, 0x80000u })
            CheckLists(exe, "one wrong bit in the custom list", custom + 3, U32(customList ^ bit), "MDE");
        CheckLists(exe, "count reset of another list", reset + 3, U32(customList + 0x10), "MDE");
        CheckLists(exe, "count load of another list", load + 3, U32(customList + 0x10), "MDE");
        CheckLists(exe, "capacity compare of another list", capacity + 3, U32(customList + 8), "MDE");
        CheckLists(exe, "two count resets", others[0], copy(reset, reset + 7), "MDE");
        CheckLists(exe, "another custom entry size", fills[0] + 13, { 0x06 }, "MDE");
        CheckLists(exe, "custom entries of another list", fills[0] + 16, { 0x03 }, "MDE");
        CheckLists(exe, "custom count of another list", fills[0] + 2, { 0x43 }, "MDE");

        // The branches mean what their marker type says: the tombstone and big-dungeon GUIDs, which
        // are neighbours in .rdata.
        const std::uint8_t types[32] = {
            0xA5, 0x1B, 0x04, 0x8D, 0xF7, 0x4A, 0xC4, 0x46, 0xB7, 0x6B, 0x37, 0x51, 0xC8, 0xD5, 0xA4, 0xD8,
            0xB4, 0xC7, 0x40, 0xAD, 0x9C, 0x76, 0xC0, 0x4F, 0xB2, 0x98, 0xB3, 0x78, 0x7A, 0x45, 0xF8, 0x7A };
        const auto found = std::search(exe.storage.begin(), exe.storage.end(), std::begin(types), std::end(types));
        Check(found != exe.storage.end(), "the big-dungeon and tombstone GUIDs are found");
        if (found != exe.storage.end())
        {
            const auto guids = static_cast<std::uint64_t>(found - exe.storage.begin());
            CheckLists(exe, "another tombstone GUID", guids + 31, { 0x00 }, "C");
            CheckLists(exe, "another big-dungeon GUID", guids, { 0x00 }, "MDC");
        }

        const std::uint64_t clear = build.clear, camera = build.camera;
        CheckRefused(exe, "another clear store", clear + 0x1C, { 0x8B });
        CheckRefused(exe, "clear empties one list twice", clear + 0x25, U32(build.mainList + 8));
        CheckRefused(exe, "clear calls another iterator init", clear + 0x10, Rel32(clear + 0x0F, build.iterNext));
        CheckRefused(exe, "the camera calls another iterator init", camera + 0x21, Rel32(camera + 0x20, build.allocator));
    }

    void TestCameraOnExe(Exe& exe)
    {
        const ExeBuilds::Build& build = *exe.build;
        const std::uint64_t camera = build.camera;
        CameraIterators::Targets targets;
        const auto iterators = [&](std::uint64_t rva, const std::vector<std::uint8_t>& bytes)
        {
            const ExeBuilds::Patch patch(exe.storage, rva, bytes);
            return CameraIterators::Decode(exe.view, camera, targets) || targets.init != 0 || targets.next != 0;
        };
        Check(CameraIterators::Decode(exe.view, camera, targets) && targets.init == build.iterInit && targets.next == build.iterNext,
            "camera iterator calls");
        Check(!CameraIterators::Decode(exe.view, 0, targets) && targets.init == 0 && targets.next == 0, "no camera system, no iterators");
        Check(!CameraIterators::Decode(exe.view, camera + 4, targets), "the camera system must be a function start");
        Check(!iterators(camera + 0x2F, { 0x70 }), "iter_next must use the record of iter_init");
        Check(!iterators(camera + 0x14, { 0x60 }), "another record size is refused");
        Check(!iterators(camera + 0x21, Rel32(camera + 0x20, build.iterInit + 4)), "iter_init must be a function start");
        Check(!iterators(camera + 0x34, Rel32(camera + 0x33, build.iterNext + 4)), "iter_next must be a function start");
        Check(!iterators(camera + 0x34, Rel32(camera + 0x33, build.iterInit)), "iter_init and iter_next must differ");
        Check(!iterators(camera + 0x39, { 0xC9 }), "the result of iter_next must be tested");

        LocalPlayerLayout::Layout local;
        const auto filter = [&](std::uint64_t rva, const std::vector<std::uint8_t>& bytes)
        {
            const ExeBuilds::Patch patch(exe.storage, rva, bytes);
            return LocalPlayerLayout::Decode(exe.view, camera, local);
        };
        Check(LocalPlayerLayout::Decode(exe.view, camera, local) && local.entityList == build.entityList &&
            local.entityIdHelper == build.entityIdHelper, "local player filter");
        Check(!filter(camera + 0xE4, { 0x70 }), "another LocalPlayerData slot is refused");
        Check(!filter(build.entityIdHelper + 2, { 0x0C }), "another entity index is refused");
        Check(!filter(build.entityIdHelper + 34, { 0x91 }), "another entity entry size is refused");
        Check(filter(build.entityIdHelper + 28, ExeBuilds::U32(build.entityList + 8)) && local.entityList == build.entityList + 8,
            "a moved entity list is followed");
    }

    const ExeBuilds::Build* TestExe(const wchar_t* path)
    {
        Exe exe;
        std::string error;
        if (!MinimapTools::LoadImageFromFile(path, exe.storage, exe.view, error))
        {
            Check(false, ("exe loads: " + error).c_str());
            return nullptr;
        }
        exe.build = ExeBuilds::Find(exe.view);
        std::printf("--- exe build %s\n", ExeBuilds::Name(exe.build));
        Layout layout;
        std::string notes;
        const bool ok = MinimapMarkers::DecodeLayout(exe.view, layout, notes);
        Check(ok && notes.empty(), ("DecodeLayout without notes " + notes).c_str());
        Check(ExeBuilds::MarkersMatch(exe.build, layout), MinimapMarkers::DescribeLayout(layout).c_str());
        const std::uint8_t prologue[15] = { 0x48, 0x83, 0xEC, 0x38, 0x41, 0xB8, 0x10, 0x00, 0x00, 0x00, 0x48, 0x8D, 0x54, 0x24, 0x20 };
        Check(ok && std::memcmp(layout.clearPrologue, prologue, sizeof(prologue)) == 0, "clear prologue is the 15-byte entry");
        if (exe.build == nullptr)
            return nullptr;
        TestListDrift(exe);
        TestCameraOnExe(exe);
        return exe.build;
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
            Check(false, "the fake iterator init has a primary pdata entry (else the runtime checks can't run)");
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
        const MinimapMarkers::Status firstStatus = MinimapMarkers::GetStatus();
        Check(firstStatus.lastAttemptTick != 0 && firstStatus.lastValidTick == firstStatus.lastAttemptTick,
            "status: a valid capture sets the attempt and the valid tick");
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
        const std::uint32_t validTick = MinimapMarkers::GetStatus().lastValidTick;

        // Main invalid -> invalid snapshot immediately, disabled after kDisableAfterFailures.
        Put(StateBytes() + layout.mainHeader, 0x08, static_cast<std::uint64_t>(2000));
        WaitForNextCaptureWindow();
        MinimapMarkers::ClearEntryHandler(context, nullptr, nullptr, nullptr);
        Check(!MinimapMarkers::CopySnapshot(snapshot, GetTickCount()), "invalid main list publishes no POIs");
        const MinimapMarkers::Status invalidStatus = MinimapMarkers::GetStatus();
        Check(validTick != 0 && invalidStatus.lastValidTick == validTick && invalidStatus.lastAttemptTick != validTick &&
            static_cast<std::int32_t>(invalidStatus.lastAttemptTick - validTick) >= 100,
            "status: an invalid capture moves the attempt tick only");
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
        Check(MinimapMarkers::GetStatus().lastValidTick == 0, "status: no valid tick after ResetSession");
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

    // Lists that did not decode: the UI state and the other lists keep working.
    void TestRuntimePartialLayouts()
    {
        const auto exeBase = reinterpret_cast<std::uint64_t>(GetModuleHandleW(nullptr));
        const std::uint64_t initRva = reinterpret_cast<std::uint64_t>(&FakeIterInit) - exeBase;
        if (!MinimapImage::IsFunctionStartInProcess(initRva))
        {
            Check(false, "partial layouts: the fake iterator init has a primary pdata entry");
            return;
        }
        constexpr std::uint32_t customHeader = 0x5000;
        g_fakeState.assign(0x8000 / 8, 0);
        Layout full = SyntheticLayout();
        full.iterInitRva = initRva;
        WriteList(full.mainHeader, 3, 0x100, MinimapMarkers::Visible);
        WriteList(full.extraHeader, 1, 0x4ECE72CC, MinimapMarkers::Hint);
        WriteList(full.deathHeader, 2, 0x1AD8F96E, MinimapMarkers::Visible);
        WriteList(customHeader, 4, 0x700, MinimapMarkers::Visible);
        std::uint64_t context[2] = { reinterpret_cast<std::uint64_t>(g_fakeSystem), 27 };
        static std::vector<std::string> logs;
        MinimapMarkers::Snapshot snapshot;
        std::uint64_t state = 0;
        std::uint32_t generation = 0;
        const auto capture = [&]
        {
            WaitForNextCaptureWindow();
            MinimapMarkers::ClearEntryHandler(context, nullptr, nullptr, nullptr);
        };
        const auto start = [&](const Layout& layout)
        {
            MinimapMarkers::ResetSession();
            MinimapMarkers::Initialize([](const char* message) { logs.emplace_back(message); }, layout, exeBase);
            MinimapMarkers::SetCaptureEnabled(true);
            capture();
        };
        const auto haveState = [&]
        {
            return MinimapMarkers::GetUiState(state, generation, GetTickCount()) &&
                state == reinterpret_cast<std::uint64_t>(g_fakeState.data());
        };

        Layout layout = full;                                     // no list at all
        layout.mainHeader = layout.deathHeader = layout.extraHeader = layout.stride = 0;
        Check(!MinimapMarkers::HasLists(layout) && MinimapMarkers::HasLists(full), "HasLists");
        start(layout);
        Check(haveState(), "no lists: the UI state is still published (waypoint feed)");
        Check(!MinimapMarkers::CopySnapshot(snapshot, GetTickCount()) && snapshot.markers.empty(), "no lists: no markers");
        Check(!MinimapMarkers::IsAvailable() && MinimapMarkers::GetStatus().initialized && !MinimapMarkers::GetStatus().disabled,
            "no lists: the marker list is unavailable, the capture is not");
        for (std::uint32_t i = 0; i <= MinimapMarkers::kDisableAfterFailures; ++i)
            capture();
        Check(haveState() && !MinimapMarkers::GetStatus().disabled, "no lists: that is not a failure (51 captures)");
        const std::uint32_t failuresBefore = MinimapMarkers::GetStatus().failures;
        for (const std::uint32_t header : full.clearHeaders)
        {
            Put(StateBytes() + header, 0x08, static_cast<std::uint64_t>(2000));
            MinimapMarkers::ResetSession();
            capture();
            Check(!haveState(), "no lists: every cleared list must look right before the state is published");
            Put(StateBytes() + header, 0x08, static_cast<std::uint64_t>(1));
        }
        Check(MinimapMarkers::GetStatus().failures == failuresBefore + 3, "no lists: a wrong state counts as a failure");
        WriteList(full.mainHeader, 3, 0x100, MinimapMarkers::Visible);
        WriteList(full.deathHeader, 2, 0x1AD8F96E, MinimapMarkers::Visible);

        layout = full;
        layout.mainHeader = 0;
        layout.customHeader = customHeader;
        layout.customAvailable = true;
        start(layout);
        Check(haveState() && MinimapMarkers::CopySnapshot(snapshot, GetTickCount()) && snapshot.counts[0] == 0 &&
            snapshot.counts[1] == 4 && snapshot.counts[2] == 2 && snapshot.counts[3] == 1 && !MinimapMarkers::IsAvailable(),
            "no main list: custom pins, deaths and big dungeons stay");

        layout = full;
        layout.extraHeader = 0;
        logs.clear();
        start(layout);
        Check(MinimapMarkers::CopySnapshot(snapshot, GetTickCount()) && snapshot.counts[0] == 3 && snapshot.counts[2] == 2 &&
            snapshot.counts[3] == 0 && snapshot.markers.size() == 5 && MinimapMarkers::IsAvailable(), "no extra list: main and deaths stay");
        Check(logs.empty(), "a list that did not decode is not reported by the capture");

        layout = full;
        layout.clearHeaders[2] = 0;
        start(layout);
        Check(!MinimapMarkers::GetStatus().initialized && !haveState(), "a layout without the three cleared lists is refused");
        MinimapMarkers::SetCaptureEnabled(false);
        MinimapMarkers::ResetSession();
    }
}

int wmain(int argc, wchar_t** argv)
{
    TestParseEntry();
    TestValidateListHeader();
    Layout none;
    std::string failure;
    Check(!MinimapMarkers::DecodeLayout(MinimapImage::ImageView{}, none, failure) && !failure.empty(),
        "DecodeLayout fails closed on an empty image");
    if (ExeBuilds::NoExe(argc, argv))
        std::printf("SKIP (--no-exe): the exe checks did not run; not enough for a release\n");
    else
    {
        std::vector<const ExeBuilds::Build*> seen;
        for (int i = 1; i < argc; ++i)
            seen.push_back(TestExe(argv[i]));
        const std::string missing = ExeBuilds::Missing(seen);
        Check(missing.empty(), ("an exe copy of every build in exe_builds.h (--no-exe runs without them); missing: " + missing).c_str());
    }
    TestRuntime();
    TestRuntimePartialLayouts();
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
