// Checks for src/rework/live_waypoint.cpp and src/rework/live_altars.cpp without the game
// (docs/pins-altars.md, 1.6). The runtime part drives the real marker capture with a fake
// iterator init, like rework_markers_test, and takes about 10 s (it waits out rate limits).
// Build (developer prompt, repo root):
//   cl /nologo /O2 /EHsc /W4 /std:c++17 /I src /I tools tests\rework_marks_test.cpp src\rework\live_waypoint.cpp
//      src\rework\live_altars.cpp src\rework\live_map_markers.cpp /Fe:build\tests\rework_marks_test.exe
// Usage: rework_marks_test.exe [<copy of enshrouded.exe> ...]. Each copy must be a build in
// tools/common/exe_builds.h, and a release run needs a copy of every build there; without
// them the run fails. --no-exe alone skips the exe checks (not enough for a release).

#include "common/exe_builds.h"
#include "rework/live_altars.h"
#include "rework/live_map_markers.h"
#include "rework/live_waypoint.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

namespace
{
    using MinimapAltars::BaseElement;
    using MinimapAltars::MarkerPos;
    using MinimapAltars::Zone;
    using MinimapWaypoint::Filter;
    using MinimapWaypoint::PlayerEntry;

    int g_failures = 0;
    int g_checks = 0;

    void Check(bool ok, const char* message)
    {
        ++g_checks;
        if (!ok)
            ++g_failures;
        std::printf("%s: %s\n", ok ? "PASS" : "FAIL", message);
    }

    void Check(bool ok, const std::string& message)
    {
        Check(ok, message.c_str());
    }

    // reason is bound by reference, so it is read after the call under test has run.
    void CheckReason(bool ok, const char* message, const std::string& reason)
    {
        Check(ok, std::string(message) + " (" + reason + ")");
    }

    template <class T> void Put(std::uint8_t* target, std::size_t offset, T value)
    {
        std::memcpy(target + offset, &value, sizeof(value));
    }

    std::int64_t Fixed(double value)
    {
        return static_cast<std::int64_t>(value * 4294967296.0);
    }

    bool Near(float a, float b, float tolerance = 0.01f)
    {
        return std::fabs(a - b) <= tolerance;
    }

    // ---- synthetic layouts (build 26404966 values) ----

    MinimapWaypoint::Layout WaypointLayout(std::uint32_t arrayOffset = 0x4642C0)
    {
        MinimapWaypoint::Layout layout;
        layout.systemRva = 0x314000;
        layout.iterInitRva = 0x9C7B80;
        layout.arrayOffset = arrayOffset;
        layout.stride = 0x240;
        layout.positionOffset = 0x50;
        layout.flagOffset = 0x68;
        return layout;
    }

    MinimapAltars::Layout AltarLayout(std::uint32_t listOffset = 0x44B810)
    {
        MinimapAltars::Layout layout;
        layout.uiBaseNameRva = 0x31A240;
        layout.updateRva = 0x31CF20;
        layout.listOffset = listOffset;
        layout.baseStride = 0xBC8;
        layout.subData = 0x28;
        layout.subCount = 0x30;
        layout.subCap = 0x38;
        layout.elementStride = 0x48;
        layout.idOffset = 0;
        layout.levelOffset = 0x20;
        layout.positionOffset = 0x28;
        return layout;
    }

    void WritePlayer(std::uint8_t* entry, std::uint32_t id, float px, float pz, int flag, double x, double y, double z)
    {
        std::memset(entry, 0, 0x240);
        Put(entry, 0x00, id);
        Put(entry, 0x10, px);
        Put(entry, 0x14, 800.0f);
        Put(entry, 0x18, pz);
        Put(entry, 0x50, Fixed(x));
        Put(entry, 0x58, Fixed(y));
        Put(entry, 0x60, Fixed(z));
        entry[0x68] = static_cast<std::uint8_t>(flag);
    }

    void WriteElement(std::uint8_t* element, std::uint32_t id, std::uint32_t level, double x, double y, double z)
    {
        std::memset(element, 0, 0x48);
        Put(element, 0x00, id);
        Put(element, 0x20, level);
        Put(element, 0x28, Fixed(x));
        Put(element, 0x30, Fixed(y));
        Put(element, 0x38, Fixed(z));
    }

    // ---- pure: waypoint ----

    void TestParsePlayerEntry()
    {
        const MinimapWaypoint::Layout layout = WaypointLayout();
        std::uint8_t entry[0x240];
        PlayerEntry parsed;

        // Live sample from pid 36676: player (4454.5, 2765.8), waypoint (4361.67, 827.5, 2802.7).
        WritePlayer(entry, 1, 4454.54f, 2765.81f, 1, 4361.67, 827.5, 2802.70);
        Check(MinimapWaypoint::ParsePlayerEntry(entry, layout, parsed) && parsed.set && Near(parsed.x, 4361.67f) &&
            Near(parsed.y, 827.5f) && Near(parsed.z, 2802.70f) && Near(parsed.playerX, 4454.54f) && parsed.entityId == 1,
            "ParsePlayerEntry decodes the live waypoint sample");

        WritePlayer(entry, 1, 4454.5f, 2765.8f, 0, 0.0, 0.0, 0.0);
        Check(MinimapWaypoint::ParsePlayerEntry(entry, layout, parsed) && !parsed.set, "flag 0 with zero position is a valid unset entry");

        WritePlayer(entry, 1, 4454.5f, 2765.8f, 1, 0.0, 0.0, 0.0);
        Check(!MinimapWaypoint::ParsePlayerEntry(entry, layout, parsed), "flag 1 with zero position rejected");
        WritePlayer(entry, 1, 4454.5f, 2765.8f, 1, 0.5, 10.0, 0.9);
        Check(!MinimapWaypoint::ParsePlayerEntry(entry, layout, parsed), "waypoint with x and z below 1 rejected");
        WritePlayer(entry, 1, 4454.5f, 2765.8f, 1, 0.5, 10.0, 300.0);
        Check(MinimapWaypoint::ParsePlayerEntry(entry, layout, parsed) && parsed.set, "waypoint with only x below 1 accepted");
        WritePlayer(entry, 1, 4454.5f, 2765.8f, 1, 10240.5, 10.0, 300.0);
        Check(!MinimapWaypoint::ParsePlayerEntry(entry, layout, parsed), "off-map waypoint x rejected");
        WritePlayer(entry, 1, 4454.5f, 2765.8f, 1, 300.0, 10.0, -1.0);
        Check(!MinimapWaypoint::ParsePlayerEntry(entry, layout, parsed), "off-map waypoint z rejected");
        WritePlayer(entry, 1, 4454.5f, 2765.8f, 1, 300.0, 5000.0, 300.0);
        Check(!MinimapWaypoint::ParsePlayerEntry(entry, layout, parsed), "waypoint |y| > 4096 rejected");
        WritePlayer(entry, 1, 4454.5f, 2765.8f, 2, 300.0, 10.0, 300.0);
        Check(!MinimapWaypoint::ParsePlayerEntry(entry, layout, parsed), "flag 2 rejected");
        WritePlayer(entry, 0, 4454.5f, 2765.8f, 1, 300.0, 10.0, 300.0);
        Check(!MinimapWaypoint::ParsePlayerEntry(entry, layout, parsed), "entity id 0 rejected");
        WritePlayer(entry, 1, 10400.0f, 2765.8f, 0, 0.0, 0.0, 0.0);
        Check(!MinimapWaypoint::ParsePlayerEntry(entry, layout, parsed), "off-map player position rejected");
        WritePlayer(entry, 1, std::numeric_limits<float>::quiet_NaN(), 2765.8f, 0, 0.0, 0.0, 0.0);
        Check(!MinimapWaypoint::ParsePlayerEntry(entry, layout, parsed), "NaN player position rejected");
        WritePlayer(entry, 1, -64.0f, 10304.0f, 1, 10240.0, -4096.0, 10240.0);
        Check(MinimapWaypoint::ParsePlayerEntry(entry, layout, parsed), "inclusive bounds accepted");
        MinimapWaypoint::Layout broken = layout;
        broken.flagOffset = 0x60;                                 // position would overlap the flag
        Check(!MinimapWaypoint::ParsePlayerEntry(entry, broken, parsed), "inconsistent layout rejected");
    }

    void TestSelectLocalEntry()
    {
        PlayerEntry entries[2];
        entries[0].playerX = 1000.0f;
        entries[0].playerZ = 2000.0f;
        entries[1].playerX = 1500.0f;
        entries[1].playerZ = 2500.0f;
        Check(MinimapWaypoint::SelectLocalEntry(entries, 1, 0.0f, 0.0f, false) == 0, "one entry is always local");
        Check(MinimapWaypoint::SelectLocalEntry(entries, 2, 1501.0f, 2502.0f, true) == 1, "two entries: the one at the camera");
        Check(MinimapWaypoint::SelectLocalEntry(entries, 2, 1504.0f, 2500.0f, true) == 1, "4.0 m is still at the camera");
        Check(MinimapWaypoint::SelectLocalEntry(entries, 2, 1200.0f, 2200.0f, true) == -1, "two entries, none at the camera");
        Check(MinimapWaypoint::SelectLocalEntry(entries, 2, 1501.0f, 2502.0f, false) == -1, "two entries without a camera");
        entries[0].playerX = 1502.0f;
        entries[0].playerZ = 2501.0f;
        Check(MinimapWaypoint::SelectLocalEntry(entries, 2, 1501.0f, 2502.0f, true) == -1, "two entries both at the camera");
        Check(MinimapWaypoint::SelectLocalEntry(entries, 0, 0.0f, 0.0f, true) == -1, "no entries");
    }

    void TestFilter()
    {
        Filter filter;
        std::uint32_t t = 1000;
        MinimapWaypoint::FilterStep(filter, true, true, 100.0f, 5.0f, 200.0f, t);
        Check(!filter.Active(), "one read does not activate");
        MinimapWaypoint::FilterStep(filter, true, true, 100.2f, 5.0f, 200.2f, t += 100);
        Check(filter.Active() && Near(filter.x, 100.2f) && filter.publishTick == t, "two agreeing reads activate");

        MinimapWaypoint::FilterStep(filter, true, true, 900.0f, 5.0f, 900.0f, t += 100);
        Check(filter.Active() && Near(filter.x, 100.2f), "a single jump read does not move it");
        MinimapWaypoint::FilterStep(filter, true, true, 100.2f, 5.0f, 200.2f, t += 100);
        Check(filter.Active() && Near(filter.x, 100.2f), "returning after the jump keeps the position");
        MinimapWaypoint::FilterStep(filter, true, true, 900.0f, 5.0f, 900.0f, t += 100);
        MinimapWaypoint::FilterStep(filter, true, true, 900.1f, 5.0f, 900.1f, t += 100);
        Check(filter.Active() && Near(filter.x, 900.1f), "two agreeing reads move it");

        const std::uint32_t lastGood = t;
        for (int i = 0; i < 4; ++i)
            MinimapWaypoint::FilterStep(filter, true, false, 0.0f, 0.0f, 0.0f, t += 200);
        Check(filter.Active() && Near(filter.x, 900.1f), "4 unset reads keep the position");
        MinimapWaypoint::FilterStep(filter, false, false, 0.0f, 0.0f, 0.0f, t += 200);
        Check(!filter.Active() && t - lastGood >= 500, "5 bad reads and 500 ms clear it");

        Filter quick;
        t = 5000;
        MinimapWaypoint::FilterStep(quick, true, true, 300.0f, 0.0f, 300.0f, t);
        MinimapWaypoint::FilterStep(quick, true, true, 300.0f, 0.0f, 300.0f, t += 10);
        for (int i = 0; i < 5; ++i)
            MinimapWaypoint::FilterStep(quick, false, false, 0.0f, 0.0f, 0.0f, t += 10);
        Check(quick.Active(), "5 bad reads within 500 ms do not clear it");
        for (int i = 0; i < 50; ++i)
            MinimapWaypoint::FilterStep(quick, false, false, 0.0f, 0.0f, 0.0f, t += 10);
        Check(!quick.Active(), "bad reads past 500 ms clear it");

        Filter zero;
        MinimapWaypoint::FilterStep(zero, true, true, 0.2f, 0.0f, 0.3f, 100);
        MinimapWaypoint::FilterStep(zero, true, true, 0.2f, 0.0f, 0.3f, 200);
        Check(!zero.Active(), "a zero position never activates");

        Filter gap;
        MinimapWaypoint::FilterStep(gap, true, true, 400.0f, 0.0f, 400.0f, 100);
        MinimapWaypoint::FilterStep(gap, true, false, 0.0f, 0.0f, 0.0f, 200);
        MinimapWaypoint::FilterStep(gap, true, true, 400.0f, 0.0f, 400.0f, 300);
        Check(!gap.Active(), "agreement needs consecutive reads");
    }

    // ---- pure: altars ----

    void TestParseBaseElement()
    {
        const MinimapAltars::Layout layout = AltarLayout();
        std::uint8_t element[0x48];
        BaseElement parsed;
        WriteElement(element, 0x401, 3, 3746.25, 842.0, 1429.25);
        Check(MinimapAltars::ParseBaseElement(element, layout, parsed) && parsed.id == 0x401 && parsed.level == 3 &&
            Near(parsed.x, 3746.25f) && Near(parsed.y, 842.0f) && Near(parsed.z, 1429.25f), "ParseBaseElement decodes the live element");
        WriteElement(element, 0, 3, 3746.25, 842.0, 1429.25);
        Check(!MinimapAltars::ParseBaseElement(element, layout, parsed), "element id 0 rejected");
        WriteElement(element, 1, 0, 3746.25, 842.0, 1429.25);
        Check(!MinimapAltars::ParseBaseElement(element, layout, parsed), "level 0 rejected");
        WriteElement(element, 1, 6, 3746.25, 842.0, 1429.25);
        Check(!MinimapAltars::ParseBaseElement(element, layout, parsed), "level 6 rejected");
        WriteElement(element, 1, 5, 3746.25, 842.0, 1429.25);
        Check(MinimapAltars::ParseBaseElement(element, layout, parsed), "level 5 accepted");
        WriteElement(element, 1, 1, -0.5, 842.0, 1429.25);
        Check(!MinimapAltars::ParseBaseElement(element, layout, parsed), "x < 0 rejected");
        WriteElement(element, 1, 1, 100.0, 842.0, 10241.0);
        Check(!MinimapAltars::ParseBaseElement(element, layout, parsed), "z > 10240 rejected");
        WriteElement(element, 1, 1, 100.0, 4097.0, 100.0);
        Check(!MinimapAltars::ParseBaseElement(element, layout, parsed), "|y| > 4096 rejected");
        WriteElement(element, 1, 1, 0.0, -4096.0, 10240.0);
        Check(MinimapAltars::ParseBaseElement(element, layout, parsed), "inclusive bounds accepted");

        const float expected[7] = { 0.0f, 40.0f, 80.0f, 120.0f, 160.0f, 160.0f, 0.0f };
        bool edges = true;
        for (std::uint32_t level = 0; level <= 6; ++level)
            edges = edges && MinimapAltars::EdgeForLevel(level) == expected[level];
        Check(edges && MinimapAltars::EdgeForLevel(0xFFFFFFFFu) == 0.0f, "EdgeForLevel 0..6 = 0/40/80/120/160/160/0");
    }

    void TestBuildZones()
    {
        std::vector<BaseElement> elements(2);
        elements[0].id = 0x401; elements[0].level = 3; elements[0].x = 3746.25f; elements[0].z = 1429.25f;
        elements[1].id = 0x402; elements[1].level = 1; elements[1].x = 3309.75f; elements[1].z = 2430.75f;
        std::vector<Zone> zones;

        const MarkerPos exact[2] = { { 3746.25f, 1429.25f }, { 3309.75f, 2430.75f } };
        MinimapAltars::BuildZones(elements, exact, 2, 0.0f, zones);
        Check(zones.size() == 2 && Near(zones[0].half, 60.0f) && zones[0].level == 3 && zones[0].id == 0x401 &&
            Near(zones[1].half, 20.0f) && zones[1].id == 0x402 && !zones[0].fallback, "exact positions join (L3 = 120 m, L1 = 40 m)");

        const MarkerPos nearby[1] = { { 3746.25f + 0.3f, 1429.25f - 0.35f } };
        MinimapAltars::BuildZones(elements, nearby, 1, 0.0f, zones);
        Check(zones.size() == 1 && zones[0].id == 0x401 && Near(zones[0].x, 3746.25f), "join within 0.5 m uses the element position");

        const MarkerPos miss[1] = { { 3746.25f + 0.6f, 1429.25f } };
        MinimapAltars::BuildZones(elements, miss, 1, 0.0f, zones);
        Check(zones.empty(), "a miss at 0.6 m gives no zone without fallback");
        MinimapAltars::BuildZones(elements, miss, 1, 80.0f, zones);
        Check(zones.size() == 1 && zones[0].fallback && Near(zones[0].half, 40.0f) && zones[0].level == 0 &&
            Near(zones[0].x, 3746.85f), "a miss with fallback 80 gives a fallback zone at the marker");
        MinimapAltars::BuildZones(elements, miss, 1, -5.0f, zones);
        Check(zones.empty(), "a negative fallback is off");

        std::vector<BaseElement> two = elements;
        two.push_back(elements[0]);
        two.back().id = 0x499;
        two.back().level = 4;
        two.back().x += 0.4f;
        MinimapAltars::BuildZones(two, exact, 1, 0.0f, zones);
        Check(zones.size() == 1 && zones[0].id == 0x401, "the nearest element wins");

        const MarkerPos dup[2] = { { 3746.25f, 1429.25f }, { 3746.30f, 1429.20f } };
        MinimapAltars::BuildZones(elements, dup, 2, 0.0f, zones);
        Check(zones.size() == 1, "duplicate markers of one altar give one zone");

        Check([&]
        {
            MinimapAltars::BuildZones(elements, nullptr, 3, 80.0f, zones);
            return zones.empty();
        }(), "no markers, no zones (elements without a marker are dropped)");

        std::vector<MarkerPos> many;
        for (int i = 0; i < 40; ++i)
            many.push_back(MarkerPos{ 100.0f + 50.0f * static_cast<float>(i), 500.0f });
        MinimapAltars::BuildZones(elements, many.data(), static_cast<std::uint32_t>(many.size()), 40.0f, zones);
        Check(zones.size() == MinimapAltars::kMaxZones, "at most 32 zones");
    }

    // ---- readers through a fake ReadFn ----

    struct FakeMemory
    {
        std::uint64_t base = 0x200000000000ull;
        std::vector<std::uint8_t> bytes;
        std::uint64_t watchAddress = 0;                          // header whose second read is altered
        int watchReads = 0;
        std::uint64_t secondCount = 0;
        bool alterSecond = false;
        int reads = 0;

        std::uint8_t* At(std::uint64_t address) { return bytes.data() + (address - base); }
    };

    bool FakeRead(std::uint64_t address, void* buffer, std::size_t size, void* user)
    {
        FakeMemory& memory = *static_cast<FakeMemory*>(user);
        ++memory.reads;
        if (address < memory.base || address - memory.base > memory.bytes.size() || size > memory.bytes.size() - (address - memory.base))
            return false;
        std::memcpy(buffer, memory.bytes.data() + (address - memory.base), size);
        if (address == memory.watchAddress && ++memory.watchReads == 2 && memory.alterSecond)
            std::memcpy(static_cast<std::uint8_t*>(buffer) + 8, &memory.secondCount, sizeof(memory.secondCount));
        return true;
    }

    constexpr std::uint32_t kFakeArray = 0x1000;
    constexpr std::uint32_t kFakeList = 0x3000;

    void WritePlayerArray(std::uint8_t* state, std::uint64_t stateAddress, std::uint64_t grow, std::uint32_t count)
    {
        std::uint8_t* header = state + kFakeArray;
        const std::uint64_t data = stateAddress + kFakeArray + 0x30;
        Put(header, 0x00, data);
        Put(header, 0x08, static_cast<std::uint64_t>(count));
        Put(header, 0x10, static_cast<std::uint64_t>(16));
        Put(header, 0x18, grow);
    }

    // Two bases (L3 altars at the live positions), inline elements at entry + 0x50.
    void WriteBaseList(std::uint8_t* state, std::uint64_t stateAddress, std::uint32_t levelA, std::uint32_t levelB)
    {
        std::uint8_t* header = state + kFakeList;
        const std::uint64_t data = stateAddress + kFakeList + 0x28;
        Put(header, 0x00, data);
        Put(header, 0x08, static_cast<std::uint64_t>(2));
        Put(header, 0x10, static_cast<std::uint64_t>(4));
        Put(header, 0x18, static_cast<std::uint64_t>(0x7FF796F78BA0ull));
        const double pos[2][3] = { { 3746.25, 842.0, 1429.25 }, { 3309.75, 814.0, 2430.75 } };
        const std::uint32_t levels[2] = { levelA, levelB };
        for (int i = 0; i < 2; ++i)
        {
            std::uint8_t* entry = state + kFakeList + 0x28 + i * 0xBC8;
            const std::uint64_t entryAddress = data + i * 0xBC8;
            Put(entry, 0x28, entryAddress + 0x50);
            Put(entry, 0x30, static_cast<std::uint64_t>(1));
            Put(entry, 0x38, static_cast<std::uint64_t>(0x20));
            Put(entry, 0x40, static_cast<std::uint64_t>(0x7FF796F78BA0ull));
            WriteElement(entry + 0x50, 0x401 + i, levels[i], pos[i][0], pos[i][1], pos[i][2]);
        }
    }

    void TestReaders()
    {
        FakeMemory memory;
        memory.bytes.assign(0x6000, 0);
        std::uint8_t* state = memory.bytes.data();
        const std::uint64_t exeBase = 0x7FF796C80000ull, exeSize = 0x2A3F000;
        const MinimapWaypoint::Layout wl = WaypointLayout(kFakeArray);
        const MinimapAltars::Layout al = AltarLayout(kFakeList);

        WritePlayerArray(state, memory.base, exeBase + 0x2F8BA0, 1);
        WritePlayer(state + kFakeArray + 0x30, 1, 4454.5f, 2765.8f, 1, 4361.67, 827.5, 2802.7);
        std::vector<PlayerEntry> players;
        std::string reason;
        Check(MinimapWaypoint::ReadPlayers(FakeRead, &memory, memory.base, wl, exeBase, exeSize, players, reason) &&
            players.size() == 1 && players[0].set && Near(players[0].x, 4361.67f), "ReadPlayers reads one entry");

        memory.watchAddress = memory.base + kFakeArray;
        memory.watchReads = 0;
        memory.alterSecond = true;
        memory.secondCount = 2;
        CheckReason(!MinimapWaypoint::ReadPlayers(FakeRead, &memory, memory.base, wl, exeBase, exeSize, players, reason) && players.empty(),
            "ReadPlayers fails when the header changes between the two reads", reason);
        memory.alterSecond = false;

        WritePlayerArray(state, memory.base, 0x12345678, 1);
        CheckReason(!MinimapWaypoint::ReadPlayers(FakeRead, &memory, memory.base, wl, exeBase, exeSize, players, reason),
            "ReadPlayers rejects a grow function outside the exe", reason);
        WritePlayerArray(state, memory.base, exeBase + 0x2F8BA0, 17);
        Put(state + kFakeArray, 0x10, static_cast<std::uint64_t>(64));
        Check(!MinimapWaypoint::ReadPlayers(FakeRead, &memory, memory.base, wl, exeBase, exeSize, players, reason),
            "ReadPlayers rejects count > 16");
        WritePlayerArray(state, memory.base, exeBase + 0x2F8BA0, 3);
        Put(state + kFakeArray, 0x10, static_cast<std::uint64_t>(2));
        Check(!MinimapWaypoint::ReadPlayers(FakeRead, &memory, memory.base, wl, exeBase, exeSize, players, reason),
            "ReadPlayers rejects count > capacity");
        WritePlayerArray(state, memory.base, exeBase + 0x2F8BA0, 1);
        Put(state + kFakeArray, 0x00, memory.base + kFakeArray + 0x34);
        Check(!MinimapWaypoint::ReadPlayers(FakeRead, &memory, memory.base, wl, exeBase, exeSize, players, reason),
            "ReadPlayers rejects misaligned data");
        WritePlayerArray(state, memory.base, exeBase + 0x2F8BA0, 0);
        Check(!MinimapWaypoint::ReadPlayers(FakeRead, &memory, memory.base, wl, exeBase, exeSize, players, reason) &&
            reason == "no player entries", "ReadPlayers reports an empty array");
        WritePlayerArray(state, memory.base, exeBase + 0x2F8BA0, 2);
        WritePlayer(state + kFakeArray + 0x30 + 0x240, 0, 1.0f, 1.0f, 0, 0, 0, 0);
        CheckReason(!MinimapWaypoint::ReadPlayers(FakeRead, &memory, memory.base, wl, exeBase, exeSize, players, reason),
            "ReadPlayers fails on an implausible entry", reason);
        Check(!MinimapWaypoint::ReadPlayers(FakeRead, &memory, 0x1234, wl, exeBase, exeSize, players, reason),
            "ReadPlayers rejects an implausible state");
        Check(!MinimapWaypoint::ReadPlayers(nullptr, &memory, memory.base, wl, exeBase, exeSize, players, reason),
            "ReadPlayers rejects a null reader");

        WriteBaseList(state, memory.base, 3, 3);
        std::vector<BaseElement> elements;
        std::uint32_t bases = 0, invalid = 0;
        Check(MinimapAltars::ReadBaseElements(FakeRead, &memory, memory.base, al, elements, reason, &bases, &invalid) &&
            bases == 2 && elements.size() == 2 && invalid == 0 && elements[0].level == 3 && elements[1].baseIndex == 1 &&
            Near(elements[1].x, 3309.75f), "ReadBaseElements reads two bases with one element each");

        const int readsBefore = memory.reads;
        MinimapAltars::ReadBaseElements(FakeRead, &memory, memory.base, al, elements, reason);
        Check(memory.reads - readsBefore == 6, "ReadBaseElements makes only targeted reads (header, 2 x (sub + elements), header)");

        memory.watchAddress = memory.base + kFakeList;
        memory.watchReads = 0;
        memory.alterSecond = true;
        memory.secondCount = 1;
        CheckReason(!MinimapAltars::ReadBaseElements(FakeRead, &memory, memory.base, al, elements, reason) && elements.empty(),
            "ReadBaseElements fails when the header changes between the two reads", reason);
        memory.alterSecond = false;

        WriteBaseList(state, memory.base, 3, 9);
        Check(MinimapAltars::ReadBaseElements(FakeRead, &memory, memory.base, al, elements, reason, &bases, &invalid) &&
            elements.size() == 1 && invalid == 1, "an invalid element is skipped");
        WriteBaseList(state, memory.base, 0, 9);
        CheckReason(!MinimapAltars::ReadBaseElements(FakeRead, &memory, memory.base, al, elements, reason),
            "all elements invalid fails", reason);

        WriteBaseList(state, memory.base, 3, 3);
        Put(state + kFakeList + 0x28 + 0x28, 0x30 - 0x28, static_cast<std::uint64_t>(0x41));
        Put(state + kFakeList + 0x28 + 0x28, 0x38 - 0x28, static_cast<std::uint64_t>(0x41));
        Check(!MinimapAltars::ReadBaseElements(FakeRead, &memory, memory.base, al, elements, reason),
            "element capacity > 0x40 rejected");
        WriteBaseList(state, memory.base, 3, 3);
        Put(state + kFakeList + 0x28, 0x28, static_cast<std::uint64_t>(0x1234));
        Check(!MinimapAltars::ReadBaseElements(FakeRead, &memory, memory.base, al, elements, reason),
            "implausible element data rejected");
        WriteBaseList(state, memory.base, 3, 3);
        Put(state + kFakeList, 0x08, static_cast<std::uint64_t>(65));
        Put(state + kFakeList, 0x10, static_cast<std::uint64_t>(100));
        Check(!MinimapAltars::ReadBaseElements(FakeRead, &memory, memory.base, al, elements, reason), "base count > 64 rejected");
        WriteBaseList(state, memory.base, 3, 3);
        Put(state + kFakeList, 0x08, static_cast<std::uint64_t>(0));
        Check(MinimapAltars::ReadBaseElements(FakeRead, &memory, memory.base, al, elements, reason, &bases) && elements.empty() &&
            bases == 0, "an empty base list is a valid read");
        WriteBaseList(state, memory.base, 3, 3);
        Put(state + kFakeList, 0x00, static_cast<std::uint64_t>(memory.base + 0x5FF0));
        Check(!MinimapAltars::ReadBaseElements(FakeRead, &memory, memory.base, al, elements, reason), "unreadable base entries fail");
    }

    // ---- exe gates ----

    // Where `pattern` (found once) starts in the function; 0 and a failed check otherwise.
    std::uint64_t Site(const MinimapImage::ImageView& view, std::uint64_t function, const char* pattern)
    {
        std::uint64_t found = 0;
        const bool once = MinimapImage::FindPatternRvas(view, function, 0x400, pattern, &found, 1) == 1;
        if (!once)
            Check(false, std::string("drift site ") + pattern);
        return once ? found : 0;
    }

    const ExeBuilds::Build* TestGatesOnExe(const wchar_t* path)
    {
        std::vector<std::uint8_t> storage;
        MinimapImage::ImageView view;
        std::string error;
        if (!MinimapTools::LoadImageFromFile(path, storage, view, error))
        {
            Check(false, "exe loads: " + error);
            return nullptr;
        }
        const ExeBuilds::Build* build = ExeBuilds::Find(view);
        std::printf("--- exe build %s\n", ExeBuilds::Name(build));
        MinimapMarkers::Layout markers;
        std::string failure;
        const bool markersOk = MinimapMarkers::DecodeLayout(view, markers, failure);
        Check(markersOk && markers.mainHeader != 0, "markers DecodeLayout on the exe file " + failure);
        MinimapWaypoint::Layout wl;
        const bool waypointOk = markersOk && MinimapWaypoint::DecodeLayout(view, markers.iterInitRva, wl, failure);
        CheckReason(waypointOk, "waypoint DecodeLayout (W1-W5) on the exe file", failure);
        Check(ExeBuilds::WaypointMatches(build, wl), MinimapWaypoint::DescribeLayout(wl));

        MinimapWaypoint::Layout wrong;
        Check(!MinimapWaypoint::DecodeLayout(view, markers.iterInitRva + 0x10, wrong, failure) && !failure.empty(),
            "W2 refuses a different iterator init");

        MinimapAltars::Layout al;
        const bool altarsOk = MinimapAltars::DecodeLayout(view, al, failure);
        CheckReason(altarsOk, "altar DecodeLayout (A1-A6) on the exe file", failure);
        Check(ExeBuilds::AltarsMatch(build, al), MinimapAltars::DescribeLayout(al));

        MinimapImage::ImageView invalid{};
        Check(!MinimapWaypoint::DecodeLayout(invalid, markers.iterInitRva, wrong, failure) &&
            !MinimapAltars::DecodeLayout(invalid, al, failure), "both DecodeLayouts fail closed on an empty image");
        if (build == nullptr || !waypointOk || !altarsOk)
            return build;

        // One change per gate: each must fail closed and leave an empty layout.
        const auto waypointRefused = [&](std::uint64_t rva, const std::vector<std::uint8_t>& bytes, const char* what)
        {
            const ExeBuilds::Patch patch(storage, rva, bytes);
            MinimapWaypoint::Layout changed;
            CheckReason(!MinimapWaypoint::DecodeLayout(view, build->iterInit, changed, failure) && !failure.empty() &&
                changed.systemRva == 0, what, failure);
        };
        const std::uint64_t system = build->waypoints;
        const std::uint64_t load = Site(view, system, "49 8B 9D ?? ?? ?? ??");
        const std::uint64_t compare = Site(view, system, "49 3B AD ?? ?? ?? ??");
        const std::uint64_t step = Site(view, system, "48 81 C6 ?? ?? ?? ??");
        const std::uint64_t copy = Site(view, system, "80 7C 31 ?? 00 74 ?? 0F 10 4A 08 F2 0F 10 42 18 0F 11 4C 31 ?? F2 0F 11 44 31 ??");
        const std::uint64_t set = Site(view, system, "C6 44 31 ?? 01");
        Check(load != 0 && compare != 0 && step != 0 && copy != 0 && set != 0, "every waypoint gate site is found");
        if (load != 0 && compare != 0 && step != 0 && copy != 0 && set != 0)
        {
            waypointRefused(system + 0x2D, { 0x48 }, "W2 refuses another state slot");
            waypointRefused(load + 3, ExeBuilds::U32(build->playerArray + 0x10), "W3 refuses a load that is not the counted array");
            waypointRefused(compare + 3, ExeBuilds::U32(build->playerArray + 0x10), "W3 refuses another loop count");
            waypointRefused(step + 3, ExeBuilds::U32(0x7C), "W4 refuses a tiny entry stride");
            waypointRefused(copy + 3, { 0x69 }, "W5 refuses two different flags");
            waypointRefused(copy + 10, { 0x10 }, "W5 refuses another source position");
            waypointRefused(copy + 26, { 0x68 }, "W5 refuses a split position");
            waypointRefused(set + 3, { 0x69 }, "W5 refuses a store to another flag");
        }

        const auto altarsRefused = [&](std::uint64_t rva, const std::vector<std::uint8_t>& bytes, const char* what)
        {
            const ExeBuilds::Patch patch(storage, rva, bytes);
            MinimapAltars::Layout changed;
            CheckReason(!MinimapAltars::DecodeLayout(view, changed, failure) && !failure.empty() && changed.uiBaseNameRva == 0, what, failure);
        };
        const std::uint64_t name = build->uiBaseName;
        const std::uint64_t access = Site(view, name, "4D 3B BD ?? ?? ?? ?? 0F 83 ?? ?? ?? ?? 4D 8B B5 ?? ?? ?? ?? 48 69 F0 ?? ?? ?? ??");
        const std::uint64_t grow = Site(view, name, "49 8B 54 36 ?? 49 8D 3C 36 48 FF C2 4C 8D 47 ??");
        const std::uint64_t address = Site(view, name, "48 8B 47 ?? 48 8D 0C C0 48 8B 47 ?? 48 8D 1C C8");
        const std::uint64_t level = Site(view, name, "8B 08 89 0B 48 8B 45 ?? 0F B7 08 89 4B ??");
        const std::uint64_t position = Site(view, name, "0F 10 00 0F 11 43 ?? F2 0F 10 48 10 F2 0F 11 4B ??");
        Check(access != 0 && grow != 0 && address != 0 && level != 0 && position != 0, "every altar gate site is found");
        if (access != 0 && grow != 0 && address != 0 && level != 0 && position != 0)
        {
            altarsRefused(access + 3, ExeBuilds::U32(build->baseList + 0x10), "A2 refuses a bound that is not the list's count");
            altarsRefused(access + 23, ExeBuilds::U32(0xBD0), "A6 refuses a stride only one system uses");
            altarsRefused(access + 23, ExeBuilds::U32(0x80), "A2 refuses a tiny base stride");
            altarsRefused(grow + 15, { 0x40 }, "A3 refuses another capacity offset");
            altarsRefused(address + 7, { 0x80 }, "A3 refuses another element stride");
            altarsRefused(address + 11, { 0x20 }, "A3 refuses another element pointer");
            altarsRefused(level + 8, { 0x0F, 0xB6 }, "A4 refuses a level that is not 16 bits wide");
            altarsRefused(position + 16, { 0x40 }, "A5 refuses a split position");
        }
        return build;
    }

    // ---- runtime through the real marker capture ----

    std::vector<std::uint64_t> g_fakeState;      // u64 storage keeps the state 8-aligned
    std::uint64_t g_fakeSystem[4] = { 1, 2, 3, 4 };
    volatile int g_sink = 0;
    std::vector<std::string> g_logs;

    __declspec(noinline) void Touch(std::uint64_t* record)
    {
        g_sink += static_cast<int>(record[0] & 1);
    }

    // Non-leaf on purpose so it has a .pdata entry (the marker module checks IsFunctionStartInProcess).
    __declspec(noinline) void __fastcall FakeIterInit(void* ctx, void* data, std::uint32_t size)
    {
        auto* record = static_cast<std::uint64_t*>(data);
        record[0] = reinterpret_cast<std::uint64_t>(ctx);
        record[1] = reinterpret_cast<std::uint64_t>(g_fakeState.data());
        if (size != 0x10)
            record[1] = 0;
        Touch(record);
        g_sink += 1;
    }

    std::uint8_t* StateBytes()
    {
        return reinterpret_cast<std::uint8_t*>(g_fakeState.data());
    }

    std::uint64_t StateAddress()
    {
        return reinterpret_cast<std::uint64_t>(g_fakeState.data());
    }

    constexpr std::uint32_t kMainHeader = 0x1000, kExtraHeader = 0x2000, kDeathHeader = 0x2800;
    constexpr std::uint32_t kRuntimeArray = 0x8000, kRuntimeList = 0xA000;

    void WriteMarker(std::uint8_t* entry, double x, double z, std::uint32_t key)
    {
        std::memset(entry, 0, 0xA0);
        Put(entry, 0x00, static_cast<std::uint32_t>(7));
        Put(entry, 0x10, Fixed(x));
        Put(entry, 0x18, Fixed(800.0));
        Put(entry, 0x20, Fixed(z));
        Put(entry, 0x28, 20.0f);
        Put(entry, 0x2C, 20.0f);
        Put(entry, 0x30, key);
        entry[0x34] = MinimapMarkers::Visible;
    }

    void WriteMarkerList(std::uint32_t offset, std::uint32_t count, bool altars)
    {
        std::uint8_t* header = StateBytes() + offset;
        Put(header, 0x00, StateAddress() + offset + 0x28);
        Put(header, 0x08, static_cast<std::uint64_t>(count));
        Put(header, 0x10, static_cast<std::uint64_t>(1024));
        Put(header, 0x18, static_cast<std::uint64_t>(0));
        for (std::uint32_t i = 0; i < count; ++i)
        {
            if (altars && i == 0)
                WriteMarker(header + 0x28, 3746.25, 1429.25, MinimapAltars::kFlameAltarKey);
            else if (altars && i == 1)
                WriteMarker(header + 0x28 + 0xA0, 3309.75, 2430.75, MinimapAltars::kFlameAltarKey);
            else
                WriteMarker(header + 0x28 + i * 0xA0, 1000.0 + i, 2000.0, 0x100 + i);
        }
    }

    void Capture(std::uint64_t* context)
    {
        Sleep(MinimapMarkers::kCaptureIntervalMs + 15);
        MinimapMarkers::ClearEntryHandler(context, nullptr, nullptr, nullptr);
    }

    bool Logged(const char* prefix)
    {
        for (const std::string& line : g_logs)
        {
            if (line.find(prefix) == 0)
                return true;
        }
        return false;
    }

    void TestRuntime()
    {
        const auto exeBase = reinterpret_cast<std::uint64_t>(GetModuleHandleW(nullptr));
        const std::uint64_t exeSize = MinimapImage::ImageSizeFromHeaders(reinterpret_cast<const std::uint8_t*>(exeBase));
        const std::uint64_t initRva = reinterpret_cast<std::uint64_t>(&FakeIterInit) - exeBase;
        if (!MinimapImage::IsFunctionStartInProcess(initRva))
        {
            Check(false, "the fake iterator init has a primary pdata entry (else the runtime checks can't run)");
            return;
        }

        g_fakeState.assign(0x10000 / 8, 0);
        WriteMarkerList(kMainHeader, 4, true);
        WriteMarkerList(kExtraHeader, 0, false);
        WriteMarkerList(kDeathHeader, 0, false);
        const std::uint64_t grow = reinterpret_cast<std::uint64_t>(&Touch);
        {
            std::uint8_t* header = StateBytes() + kRuntimeArray;
            Put(header, 0x00, StateAddress() + kRuntimeArray + 0x30);
            Put(header, 0x08, static_cast<std::uint64_t>(1));
            Put(header, 0x10, static_cast<std::uint64_t>(16));
            Put(header, 0x18, grow);
            WritePlayer(header + 0x30, 1, 3312.4f, 2430.9f, 1, 4361.67, 827.5, 2802.7);
        }
        WriteBaseList(StateBytes() + (kRuntimeList - kFakeList), StateAddress() + (kRuntimeList - kFakeList), 3, 3);

        MinimapMarkers::Layout markers;
        markers.stride = 0xA0;
        markers.mainHeader = kMainHeader;
        markers.extraHeader = kExtraHeader;
        markers.deathHeader = kDeathHeader;
        markers.clearHeaders[0] = kMainHeader;
        markers.clearHeaders[1] = kDeathHeader;
        markers.clearHeaders[2] = kExtraHeader;
        markers.iterInitRva = initRva;
        const auto sink = [](const char* message) { g_logs.emplace_back(message); };
        MinimapMarkers::Initialize(sink, markers, exeBase);
        MinimapMarkers::SetCaptureEnabled(true);
        std::uint64_t context[2] = { reinterpret_cast<std::uint64_t>(g_fakeSystem), 27 };

        std::uint64_t uiState = 0;
        std::uint32_t generation = 0;
        Check(!MinimapMarkers::GetUiState(uiState, generation, GetTickCount()), "GetUiState false before the first capture");
        Capture(context);
        Check(MinimapMarkers::GetUiState(uiState, generation, GetTickCount()) && uiState == StateAddress(),
            "GetUiState returns the captured state");

        // Waypoint feed.
        MinimapWaypoint::Waypoint waypoint;
        MinimapWaypoint::Initialize(sink, WaypointLayout(kRuntimeArray), exeBase, exeSize);
        std::uint32_t now = GetTickCount();
        MinimapWaypoint::Tick(now, 3312.4f, 2430.9f, true);
        Check(!MinimapWaypoint::CopyWaypoint(waypoint, now), "no waypoint while disabled (show_waypoints off)");
        MinimapWaypoint::SetEnabled(true);
        MinimapWaypoint::SetDebugLogging(true);
        MinimapWaypoint::Tick(now, 3312.4f, 2430.9f, true);
        Check(!MinimapWaypoint::CopyWaypoint(waypoint, now), "one read does not publish");
        MinimapWaypoint::Tick(now + 50, 3312.4f, 2430.9f, true);
        Check(MinimapWaypoint::GetStatus().reads == 1, "Tick is rate limited to 100 ms");
        MinimapWaypoint::Tick(now += 100, 3312.4f, 2430.9f, true);
        Check(MinimapWaypoint::CopyWaypoint(waypoint, now) && waypoint.valid && Near(waypoint.x, 4361.67f) && Near(waypoint.z, 2802.7f),
            "two agreeing reads publish the waypoint");
        Check(!MinimapWaypoint::CopyWaypoint(waypoint, now + MinimapWaypoint::kWaypointMaxAgeMs + 1), "a stale waypoint is not drawn");
        Check(Logged("[Minimap] waypoint | valid=0 | entries=1 | local=0 | set=1 | pos=(4361.7, 2802.7) | reads=1 | bad=0"), "debug line has the documented format");

        // Transient zeroing (flag 0, position 0) for 3 reads keeps it; the real clear removes it.
        std::uint8_t* entry = StateBytes() + kRuntimeArray + 0x30;
        entry[0x68] = 0;
        for (int i = 0; i < 3; ++i)
            MinimapWaypoint::Tick(now += 100, 3312.4f, 2430.9f, true);
        Check(MinimapWaypoint::CopyWaypoint(waypoint, now) && Near(waypoint.x, 4361.67f), "short unset windows keep the waypoint");
        for (int i = 0; i < 3; ++i)
            MinimapWaypoint::Tick(now += 100, 3312.4f, 2430.9f, true);
        Check(!MinimapWaypoint::CopyWaypoint(waypoint, now), "an unset waypoint clears after 5 reads and 500 ms");

        // Two players, none at the camera: ambiguous, nothing drawn.
        entry[0x68] = 1;
        {
            std::uint8_t* header = StateBytes() + kRuntimeArray;
            Put(header, 0x08, static_cast<std::uint64_t>(2));
            WritePlayer(header + 0x30 + 0x240, 2, 100.0f, 100.0f, 1, 200.0, 0.0, 200.0);
        }
        Capture(context);
        now = GetTickCount();
        for (int i = 0; i < 12; ++i)
            MinimapWaypoint::Tick(now += 100, 5000.0f, 5000.0f, true);
        Check(!MinimapWaypoint::CopyWaypoint(waypoint, now) && MinimapWaypoint::GetStatus().local == -1,
            "two entries, none at the camera: nothing drawn");
        Check(Logged("[Minimap] waypoint feed ambiguous: 2 player entries, none at the camera; not drawn"), "ambiguity is logged once");
        MinimapWaypoint::Tick(now += 100, 100.5f, 99.0f, true);
        MinimapWaypoint::Tick(now += 100, 100.5f, 99.0f, true);
        Check(MinimapWaypoint::CopyWaypoint(waypoint, now) && Near(waypoint.x, 200.0f), "the entry at the camera is selected");

        // Persistent read failures disable the feed until ResetSession.
        Put(StateBytes() + kRuntimeArray, 0x18, static_cast<std::uint64_t>(0x10));   // grow outside the exe
        for (std::uint32_t i = 0; i < MinimapWaypoint::kDisableAfterFailures; ++i)
        {
            Capture(context);
            MinimapWaypoint::Tick(GetTickCount(), 100.5f, 99.0f, true);
        }
        Check(!MinimapWaypoint::IsReady() && MinimapWaypoint::GetStatus().disabled && !MinimapWaypoint::CopyWaypoint(waypoint, GetTickCount()),
            "30 consecutive read failures disable the feed");
        Check(Logged("[Minimap] waypoint feed disabled: player array grow function"), "the disable is logged with its reason");
        Put(StateBytes() + kRuntimeArray, 0x18, grow);
        MinimapWaypoint::ResetSession();
        Check(MinimapWaypoint::IsReady(), "ResetSession re-enables the feed");

        // Altar zones.
        MinimapAltars::Snapshot zones;
        MinimapAltars::Initialize(sink, AltarLayout(kRuntimeList));
        MinimapAltars::SetEnabled(true);
        MinimapAltars::SetDebugLogging(true);
        Capture(context);
        now = GetTickCount();
        MinimapAltars::Tick(now);
        Check(MinimapAltars::CopySnapshot(zones, now) && zones.zones.size() == 2 && Near(zones.zones[0].half, 60.0f) &&
            Near(zones.zones[1].half, 60.0f) && zones.zones[0].level == 3, "two L3 altars give two 120 m zones");
        Check(Logged("[Minimap] altar zones | bases=2 | elements=2 | altars=2 | zones=2 | levels=3,3 | fallback=0"),
            "altar debug line has the documented format");
        MinimapAltars::Tick(now + 500);
        Check(MinimapAltars::GetStatus().reads == 1, "altar Tick is rate limited to 1 s");

        // An upgrade grows the zone on the next read.
        std::uint8_t* listEntry0 = StateBytes() + kRuntimeList + 0x28;
        Put(listEntry0 + 0x50, 0x20, static_cast<std::uint32_t>(4));
        Sleep(MinimapAltars::kTickIntervalMs);
        Capture(context);
        now = GetTickCount();
        MinimapAltars::Tick(now);
        Check(MinimapAltars::CopySnapshot(zones, now) && zones.zones.size() == 2 && Near(zones.zones[0].half, 80.0f) &&
            zones.zones[0].level == 4, "the upgraded altar grows to 160 m");

        // A transiently missing element keeps the last level (carry), not the fallback.
        MinimapAltars::SetFallbackEdge(40.0f);
        Put(listEntry0, 0x30, static_cast<std::uint64_t>(0));
        Sleep(MinimapAltars::kTickIntervalMs);
        Capture(context);
        now = GetTickCount();
        MinimapAltars::Tick(now);
        Check(MinimapAltars::CopySnapshot(zones, now) && zones.zones.size() == 2 && Near(zones.zones[0].half, 80.0f) &&
            !zones.zones[0].fallback, "a missing element keeps the last level for 5 s");
        Put(listEntry0, 0x30, static_cast<std::uint64_t>(1));
        MinimapAltars::SetFallbackEdge(0.0f);

        // Read failures: last good zones stay for 5 s, then 5 failures disable the zones.
        Put(StateBytes() + kRuntimeList, 0x08, static_cast<std::uint64_t>(500));
        const std::uint32_t lastGood = now;
        for (std::uint32_t i = 0; i < MinimapAltars::kDisableAfterFailures - 1; ++i)
        {
            Sleep(MinimapAltars::kTickIntervalMs);
            Capture(context);
            MinimapAltars::Tick(GetTickCount());
        }
        Check(MinimapAltars::CopySnapshot(zones, lastGood + 4000) && zones.zones.size() == 2, "last good zones stay after failed reads");
        Check(!MinimapAltars::CopySnapshot(zones, lastGood + MinimapAltars::kKeepLastGoodMs + 1), "and expire after 5 s");
        Sleep(MinimapAltars::kTickIntervalMs);
        Capture(context);
        MinimapAltars::Tick(GetTickCount());
        Check(!MinimapAltars::IsReady() && !MinimapAltars::CopySnapshot(zones, GetTickCount()), "5 consecutive failures disable the zones");
        Check(Logged("[Minimap] altar zones disabled: base list count 500"), "the altar disable is logged with its reason");

        // Session reset: GetUiState is gone until the next capture, both feeds re-arm.
        MinimapMarkers::ResetSession();
        MinimapAltars::ResetSession();
        Check(!MinimapMarkers::GetUiState(uiState, generation, GetTickCount()) && uiState == 0, "GetUiState is false after ResetSession");
        Check(MinimapAltars::IsReady(), "altar ResetSession re-enables the zones");

        // No UI state for over 5 s: logged once, nothing drawn.
        now = GetTickCount();
        MinimapWaypoint::Tick(now += 200, 100.5f, 99.0f, true);
        MinimapWaypoint::Tick(now += 5200, 100.5f, 99.0f, true);
        Check(!MinimapWaypoint::CopyWaypoint(waypoint, now) &&
            Logged("[Minimap] waypoint feed disabled: no ui state (marker capture inactive)"), "missing ui state is logged once");

        MinimapWaypoint::SetEnabled(false);
        MinimapAltars::SetEnabled(false);
        MinimapMarkers::SetCaptureEnabled(false);
        Check(!MinimapWaypoint::IsReady() && !MinimapAltars::IsReady(), "SetEnabled(false) stops both feeds");
    }

    // Build 27054636 with the old decoder: no marker list, but the UI state and the player array
    // are known. The marked point must still work.
    void TestWaypointWithoutMarkerLists()
    {
        const auto exeBase = reinterpret_cast<std::uint64_t>(GetModuleHandleW(nullptr));
        const std::uint64_t exeSize = MinimapImage::ImageSizeFromHeaders(reinterpret_cast<const std::uint8_t*>(exeBase));
        MinimapMarkers::Layout markers;
        markers.iterInitRva = reinterpret_cast<std::uint64_t>(&FakeIterInit) - exeBase;
        markers.clearHeaders[0] = kMainHeader;
        markers.clearHeaders[1] = kDeathHeader;
        markers.clearHeaders[2] = kExtraHeader;
        if (!MinimapImage::IsFunctionStartInProcess(markers.iterInitRva))
        {
            Check(false, "waypoint without lists: the fake iterator init has a primary pdata entry");
            return;
        }
        g_fakeState.assign(0x10000 / 8, 0);
        WriteMarkerList(kMainHeader, 4, true);
        WriteMarkerList(kExtraHeader, 0, false);
        WriteMarkerList(kDeathHeader, 0, false);
        std::uint8_t* header = StateBytes() + kRuntimeArray;
        Put(header, 0x00, StateAddress() + kRuntimeArray + 0x30);
        Put(header, 0x08, static_cast<std::uint64_t>(1));
        Put(header, 0x10, static_cast<std::uint64_t>(16));
        Put(header, 0x18, reinterpret_cast<std::uint64_t>(&Touch));
        WritePlayer(header + 0x30, 1, 3312.4f, 2430.9f, 1, 4361.67, 827.5, 2802.7);

        const auto sink = [](const char* message) { g_logs.emplace_back(message); };
        MinimapMarkers::ResetSession();
        MinimapWaypoint::ResetSession();
        MinimapMarkers::Initialize(sink, markers, exeBase);
        MinimapMarkers::SetCaptureEnabled(true);
        MinimapWaypoint::Initialize(sink, WaypointLayout(kRuntimeArray), exeBase, exeSize);
        MinimapWaypoint::SetEnabled(true);
        std::uint64_t context[2] = { reinterpret_cast<std::uint64_t>(g_fakeSystem), 27 };
        Capture(context);
        std::uint32_t now = GetTickCount();
        MinimapWaypoint::Tick(now, 3312.4f, 2430.9f, true);
        MinimapWaypoint::Tick(now += 100, 3312.4f, 2430.9f, true);
        MinimapWaypoint::Waypoint waypoint;
        MinimapMarkers::Snapshot snapshot;
        Check(MinimapWaypoint::CopyWaypoint(waypoint, now) && Near(waypoint.x, 4361.67f) &&
            !MinimapMarkers::CopySnapshot(snapshot, now), "the waypoint works without any marker list");
        MinimapWaypoint::SetEnabled(false);
        MinimapMarkers::SetCaptureEnabled(false);
    }
}

int wmain(int argc, wchar_t** argv)
{
    TestParsePlayerEntry();
    TestSelectLocalEntry();
    TestFilter();
    TestParseBaseElement();
    TestBuildZones();
    TestReaders();
    if (ExeBuilds::NoExe(argc, argv))
        std::printf("SKIP (--no-exe): the exe checks did not run; not enough for a release\n");
    else
    {
        std::vector<const ExeBuilds::Build*> seen;
        for (int i = 1; i < argc; ++i)
            seen.push_back(TestGatesOnExe(argv[i]));
        const std::string missing = ExeBuilds::Missing(seen);
        Check(missing.empty(), ("an exe copy of every build in exe_builds.h (--no-exe runs without them); missing: " + missing).c_str());
    }
    TestRuntime();
    TestWaypointWithoutMarkerLists();
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
