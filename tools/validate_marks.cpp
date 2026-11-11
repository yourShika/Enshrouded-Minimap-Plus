// validate_marks: checks the waypoint feed and the altar zones (docs/pins-altars.md, 1.5)
// against the exe file and, with --state, against the running game.
// Read-only: code bytes come from the exe FILE (no image copy of the process); the game is opened
// with PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_VM_READ (tools/common/game_process.h) and only
// targeted reads at --state + decoded offsets are made. No memory scan, nothing is written.
//
// Usage: validate_marks.exe --exe <enshrouded.exe> [--state 0x...] [--samples 20] [--interval-ms 100]
// Exit codes: 0 ok, 1 usage, 2 no game, 3 decode failed, 4 state invalid, 5 read failed.
//
// Build (developer prompt, repo root):
//   cl /nologo /O2 /EHsc /W4 /std:c++17 /I src /I tools tools\validate_marks.cpp src\rework\live_waypoint.cpp
//      src\rework\live_altars.cpp src\rework\live_map_markers.cpp /Fe:build\tools\validate_marks.exe

#include "common/game_process.h"
#include "rework/live_altars.h"
#include "rework/live_map_markers.h"
#include "rework/live_waypoint.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace
{
    struct Options
    {
        std::wstring exePath;
        std::uint64_t state = 0;
        int samples = 20;
        int intervalMs = 100;
    };

    bool ParseOptions(int argc, wchar_t** argv, Options& options)
    {
        for (int i = 1; i < argc; ++i)
        {
            const std::wstring arg = argv[i];
            const bool hasValue = i + 1 < argc;
            if (arg == L"--exe" && hasValue)
                options.exePath = argv[++i];
            else if (arg == L"--state" && hasValue)
                options.state = std::wcstoull(argv[++i], nullptr, 0);
            else if (arg == L"--samples" && hasValue)
                options.samples = (std::max)(1, (std::min)(1000, _wtoi(argv[++i])));
            else if (arg == L"--interval-ms" && hasValue)
                options.intervalMs = (std::max)(20, _wtoi(argv[++i]));
            else
            {
                std::fwprintf(stderr, L"unknown or incomplete argument: %ls\n", arg.c_str());
                return false;
            }
        }
        if (options.exePath.empty())
        {
            std::fwprintf(stderr, L"usage: validate_marks.exe --exe <enshrouded.exe> [--state 0x...] [--samples 20] [--interval-ms 100]\n");
            return false;
        }
        return true;
    }

    bool RemoteRead(std::uint64_t address, void* buffer, std::size_t size, void* user)
    {
        return MinimapTools::ReadRemote(*static_cast<const MinimapTools::GameProcess*>(user), address, buffer, size);
    }

    const char* YesNo(bool value)
    {
        return value ? "yes" : "NO";
    }

    struct Decoded
    {
        MinimapMarkers::Layout markers;
        MinimapWaypoint::Layout waypoint;
        MinimapAltars::Layout altars;
        bool markersOk = false, waypointOk = false, altarsOk = false;
    };

    void DecodeAll(const MinimapImage::ImageView& view, Decoded& decoded)
    {
        std::string failure;
        decoded.markersOk = MinimapMarkers::DecodeLayout(view, decoded.markers, failure);
        if (decoded.markersOk)
        {
            std::printf("markers : %s\n", MinimapMarkers::DescribeLayout(decoded.markers).c_str());
            if (!failure.empty())
                std::printf("          notes: %s\n", failure.c_str());
        }
        else
            std::printf("markers : DecodeLayout FAILED: %s\n", failure.c_str());

        decoded.waypointOk = decoded.markersOk &&
            MinimapWaypoint::DecodeLayout(view, decoded.markers.iterInitRva, decoded.waypoint, failure);
        if (decoded.waypointOk)
        {
            const MinimapWaypoint::Layout& w = decoded.waypoint;
            std::printf("waypoint: %s | iter_init=0x%llX | entity=0x%X | player_pos=0x%X\n",
                MinimapWaypoint::DescribeLayout(w).c_str(), static_cast<unsigned long long>(w.iterInitRva), w.entityOffset,
                w.playerPosOffset);
            const bool expected = w.systemRva == 0x314000 && w.iterInitRva == 0x9C7B80 && w.arrayOffset == 0x4642C0 &&
                w.stride == 0x240 && w.positionOffset == 0x50 && w.flagOffset == 0x68;
            std::printf("          W1-W5 match build 26404966 expectation: %s\n", YesNo(expected));
        }
        else
            std::printf("waypoint: DecodeLayout FAILED: %s\n", decoded.markersOk ? failure.c_str() : "marker layout unavailable");

        decoded.altarsOk = MinimapAltars::DecodeLayout(view, decoded.altars, failure);
        if (decoded.altarsOk)
        {
            const MinimapAltars::Layout& a = decoded.altars;
            std::printf("altars  : %s | id=0x%X\n", MinimapAltars::DescribeLayout(a).c_str(), a.idOffset);
            const bool expected = a.uiBaseNameRva == 0x31A240 && a.updateRva == 0x31CF20 && a.listOffset == 0x44B810 &&
                a.baseStride == 0xBC8 && a.subData == 0x28 && a.subCount == 0x30 && a.subCap == 0x38 &&
                a.elementStride == 0x48 && a.levelOffset == 0x20 && a.positionOffset == 0x28;
            std::printf("          A1-A6 match build 26404966 expectation: %s\n", YesNo(expected));
        }
        else
            std::printf("altars  : DecodeLayout FAILED: %s\n", failure.c_str());
    }

    // Main list via the markers module's own header validation and ParseEntry.
    bool ReadAltarMarkers(const MinimapTools::GameProcess& game, const MinimapMarkers::Layout& layout, std::uint64_t state,
        std::vector<MinimapAltars::MarkerPos>& altars, std::uint32_t& mainCount, std::string& reason)
    {
        altars.clear();
        mainCount = 0;
        const std::uint64_t headerAddress = state + layout.mainHeader;
        MinimapMarkers::ListHeader header{};
        if (!MinimapTools::ReadRemote(game, headerAddress, &header, sizeof(header)))
        {
            reason = "main list header unreadable";
            return false;
        }
        if (!MinimapMarkers::ValidateListHeader(header, headerAddress, reason))
            return false;
        std::vector<std::uint8_t> bytes(static_cast<std::size_t>(header.count) * layout.stride);
        if (!bytes.empty() && !MinimapTools::ReadRemote(game, header.data, bytes.data(), bytes.size()))
        {
            reason = "main list entries unreadable";
            return false;
        }
        mainCount = static_cast<std::uint32_t>(header.count);
        for (std::size_t i = 0; i < header.count; ++i)
        {
            MinimapMarkers::MapMarker marker;
            if (MinimapMarkers::ParseEntry(bytes.data() + i * layout.stride, layout, MinimapMarkers::Category::Main, marker) &&
                marker.key == MinimapAltars::kFlameAltarKey)
                altars.push_back(MinimapAltars::MarkerPos{ marker.x, marker.z });
        }
        return true;
    }
}

int wmain(int argc, wchar_t** argv)
{
    Options options;
    if (!ParseOptions(argc, argv, options))
        return 1;
    SetPriorityClass(GetCurrentProcess(), BELOW_NORMAL_PRIORITY_CLASS);

    std::vector<std::uint8_t> storage;
    MinimapImage::ImageView view;
    std::string error;
    if (!MinimapTools::LoadImageFromFile(options.exePath.c_str(), storage, view, error))
    {
        std::printf("exe load failed: %s\n", error.c_str());
        return 3;
    }
    std::printf("source: exe file (preferred base 0x%llX, size 0x%zX)\n", static_cast<unsigned long long>(view.runtimeBase), view.size);
    Decoded decoded;
    DecodeAll(view, decoded);
    const bool decodeOk = decoded.markersOk && decoded.waypointOk && decoded.altarsOk;
    if (options.state == 0)
        return decodeOk ? 0 : 3;
    if (!decoded.markersOk || (!decoded.waypointOk && !decoded.altarsOk))
        return 3;

    MinimapTools::GameProcess game;
    if (!MinimapTools::OpenGameProcess(L"enshrouded.exe", game, error))
    {
        std::printf("game: %s\n", error.c_str());
        return 2;
    }
    std::printf("game: pid=%lu base=0x%llX size=0x%zX (read-only, no image copy)\n", game.pid,
        static_cast<unsigned long long>(game.imageBase), game.imageSize);

    // The state belongs to one game process: verify the main list header before anything else.
    const std::uint64_t state = options.state;
    MinimapMarkers::ListHeader mainHeader{};
    const std::uint64_t mainAddress = state + decoded.markers.mainHeader;
    if (!MinimapImage::IsPlausibleUserPointer(state) || !MinimapTools::ReadRemote(game, mainAddress, &mainHeader, sizeof(mainHeader)) ||
        mainHeader.data != mainAddress + MinimapMarkers::kInlineDataOffset || mainHeader.capacity != MinimapMarkers::kInlineEntries)
    {
        std::printf("state 0x%llX invalid (game restarted?)\n", static_cast<unsigned long long>(state));
        MinimapTools::CloseGameProcess(game);
        return 4;
    }
    std::printf("state 0x%llX verified (main list inline, capacity 1024, count %llu)\n",
        static_cast<unsigned long long>(state), static_cast<unsigned long long>(mainHeader.count));

    MinimapWaypoint::Filter filter;
    std::vector<MinimapWaypoint::PlayerEntry> players;
    std::vector<MinimapAltars::MarkerPos> altars, bestAltars;
    std::vector<MinimapAltars::BaseElement> elements, lastElements;
    std::uint32_t playerReads = 0, playerFailures = 0, baseReads = 0, baseFailures = 0, markerReads = 0, bestMain = 0;
    std::uint32_t lastBases = 0, lastInvalid = 0;
    bool haveElements = false;
    for (int s = 0; s < options.samples; ++s)
    {
        const std::uint32_t now = GetTickCount();
        std::printf("sample %2d:", s);
        if (decoded.waypointOk)
        {
            std::string reason;
            const bool ok = MinimapWaypoint::ReadPlayers(RemoteRead, &game, state, decoded.waypoint, game.imageBase, game.imageSize,
                players, reason);
            ++playerReads;
            if (!ok)
            {
                ++playerFailures;
                std::printf(" players FAILED (%s)", reason.c_str());
                MinimapWaypoint::FilterStep(filter, false, false, 0.0f, 0.0f, 0.0f, now);
            }
            else
            {
                const int local = MinimapWaypoint::SelectLocalEntry(players.data(), static_cast<std::uint32_t>(players.size()), 0.0f, 0.0f, false);
                std::printf(" entries=%zu local=%d", players.size(), local);
                for (const MinimapWaypoint::PlayerEntry& p : players)
                {
                    std::printf(" | id=%u player=(%.1f, %.1f) flag=%d", p.entityId, p.playerX, p.playerZ, p.set ? 1 : 0);
                    if (p.set)
                        std::printf(" wp=(%.1f, %.1f, %.1f)", p.x, p.y, p.z);
                }
                const MinimapWaypoint::PlayerEntry* chosen = local >= 0 ? &players[static_cast<std::size_t>(local)] : nullptr;
                if (chosen != nullptr)
                    MinimapWaypoint::FilterStep(filter, true, chosen->set, chosen->x, chosen->y, chosen->z, now);
                else
                    MinimapWaypoint::FilterStep(filter, false, false, 0.0f, 0.0f, 0.0f, now);
            }
        }
        if (decoded.altarsOk)
        {
            std::string reason;
            std::uint32_t mainCount = 0;
            if (ReadAltarMarkers(game, decoded.markers, state, altars, mainCount, reason))
            {
                ++markerReads;
                if (mainCount >= bestMain)
                {
                    bestMain = mainCount;
                    bestAltars = altars;
                }
            }
            std::uint32_t bases = 0, invalid = 0;
            const bool ok = MinimapAltars::ReadBaseElements(RemoteRead, &game, state, decoded.altars, elements, reason, &bases, &invalid);
            ++baseReads;
            if (!ok)
            {
                ++baseFailures;
                std::printf(" | bases FAILED (%s)", reason.c_str());
            }
            else
            {
                haveElements = true;
                lastElements = elements;
                lastBases = bases;
                lastInvalid = invalid;
                std::printf(" | bases=%u elements=%zu altar_markers=%zu", bases, elements.size(), altars.size());
            }
        }
        std::printf(" | filter active=%d\n", filter.Active() ? 1 : 0);
        if (s + 1 < options.samples)
            Sleep(static_cast<DWORD>(options.intervalMs));
    }
    MinimapTools::CloseGameProcess(game);

    std::printf("\n");
    if (decoded.waypointOk)
    {
        std::printf("waypoint: reads=%u failures=%u | filtered active=%d", playerReads, playerFailures, filter.Active() ? 1 : 0);
        if (filter.Active())
            std::printf(" pos=(%.2f, %.2f, %.2f)", filter.x, filter.y, filter.z);
        std::printf("\n");
    }
    if (decoded.altarsOk)
    {
        std::printf("altars: base reads=%u failures=%u | marker reads=%u | main=%u | altar markers=%zu | bases=%u | invalid elements=%u\n",
            baseReads, baseFailures, markerReads, bestMain, bestAltars.size(), lastBases, lastInvalid);
        for (const MinimapAltars::MarkerPos& m : bestAltars)
            std::printf("  altar marker (%.2f, %.2f)\n", m.x, m.z);
        for (const MinimapAltars::BaseElement& e : lastElements)
            std::printf("  base %u element id=0x%X level=%u pos=(%.2f, %.2f, %.2f)\n", e.baseIndex, e.id, e.level, e.x, e.y, e.z);
        std::vector<MinimapAltars::Zone> zones;
        MinimapAltars::BuildZones(lastElements, bestAltars.data(), static_cast<std::uint32_t>(bestAltars.size()), 0.0f, zones);
        for (const MinimapAltars::Zone& z : zones)
            std::printf("  zone centre=(%.2f, %.2f) edge=%.0f level=%u id=0x%X%s\n", z.x, z.z, z.half * 2.0f, z.level, z.id,
                z.fallback ? " (fallback)" : "");
        std::printf("  zones=%zu\n", zones.size());
    }
    const bool playersFailed = decoded.waypointOk && playerFailures == playerReads;
    const bool basesFailed = decoded.altarsOk && (!haveElements || markerReads == 0);
    if (playersFailed || basesFailed)
        return 5;
    return decodeOk ? 0 : 3;
}
