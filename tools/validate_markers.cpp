// validate_markers: checks the world-map marker module against the exe or the running game.
// Read-only: the game is opened with PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_VM_READ
// (tools/common/game_process.h). Nothing is written, injected, suspended or closed.
//
// Usage: validate_markers.exe [--exe <enshrouded.exe>] [--samples 20] [--interval-ms 50] [--state 0x...]
// Exit codes: 0 ok, 2 no game, 3 decode failed, 4 state not found.
//
// Build (developer prompt, repo root):
//   cl /nologo /O2 /EHsc /W4 /std:c++17 /I src /I tools tools\validate_markers.cpp src\rework\live_map_markers.cpp
//      /Fe:build\tools\validate_markers.exe

#include "common/exe_builds.h"
#include "rework/live_map_markers.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace
{
    using MinimapMarkers::Category;
    using MinimapMarkers::Layout;
    using MinimapMarkers::ListHeader;
    using MinimapMarkers::MapMarker;

    constexpr Category kCategories[] = { Category::Main, Category::Custom, Category::Death, Category::Extra };

    struct Options
    {
        std::wstring exePath;
        int samples = 20;
        int intervalMs = 50;
        std::uint64_t state = 0;
    };

    struct ListSample
    {
        bool ok = false;
        ListHeader header{};
        std::vector<std::uint8_t> bytes;
    };

    bool ParseOptions(int argc, wchar_t** argv, Options& options)
    {
        for (int i = 1; i < argc; ++i)
        {
            const std::wstring arg = argv[i];
            const bool hasValue = i + 1 < argc;
            if (arg == L"--exe" && hasValue)
                options.exePath = argv[++i];
            else if (arg == L"--samples" && hasValue)
                options.samples = (std::max)(1, _wtoi(argv[++i]));
            else if (arg == L"--interval-ms" && hasValue)
                options.intervalMs = (std::max)(0, _wtoi(argv[++i]));
            else if (arg == L"--state" && hasValue)
                options.state = std::wcstoull(argv[++i], nullptr, 0);
            else
            {
                std::fwprintf(stderr, L"unknown or incomplete argument: %ls\n", arg.c_str());
                return false;
            }
        }
        return true;
    }

    void PrintLayout(const MinimapImage::ImageView& view, const Layout& layout, const std::string& notes)
    {
        std::printf("layout: %s\n", MinimapMarkers::DescribeLayout(layout).c_str());
        std::printf("  entry offsets: entity=0x%X markerId=0x%X position=0x%X extent=0x%X key=0x%X visibility=0x%X\n",
            layout.entityOffset, layout.markerIdOffset, layout.positionOffset, layout.extentOffset, layout.keyOffset,
            layout.visibilityOffset);
        std::printf("  clear prologue:");
        for (std::uint8_t byte : layout.clearPrologue)
            std::printf(" %02X", byte);
        std::printf("\n");
        if (!notes.empty())
            std::printf("  notes: %s\n", notes.c_str());
        const ExeBuilds::Build* build = ExeBuilds::Find(view);
        std::printf("  build %s, values match: %s\n", ExeBuilds::Name(build), ExeBuilds::MarkersMatch(build, layout) ? "yes" : "NO");
    }

    bool ReadHeader(const MinimapTools::GameProcess& game, std::uint64_t address, ListHeader& header)
    {
        return MinimapTools::ReadRemote(game, address, &header, sizeof(header));
    }

    // All available lists at state + offset pass the module's own header validation.
    bool StateLooksValid(const MinimapTools::GameProcess& game, const Layout& layout, std::uint64_t state, int& inlineLists)
    {
        inlineLists = 0;
        if (!MinimapImage::IsPlausibleUserPointer(state))
            return false;
        for (const Category category : kCategories)
        {
            const std::uint32_t offset = MinimapMarkers::ListOffset(layout, category);
            if (offset == 0)
                continue;
            ListHeader header{};
            std::string reason;
            if (!ReadHeader(game, state + offset, header) || !MinimapMarkers::ValidateListHeader(header, state + offset, reason))
                return false;
            if (header.data == state + offset + MinimapMarkers::kInlineDataOffset)
                ++inlineLists;
        }
        return true;
    }

    std::vector<std::uint64_t> FindUiStates(const MinimapTools::GameProcess& game, const Layout& layout)
    {
        // Self-referential inline list headers: data == &header + 0x28, capacity 1024, count <= 1024.
        std::set<std::uint64_t> headers;
        const auto regions = MinimapTools::EnumerateRegions(game, true);
        std::uint64_t totalBytes = 0;
        for (const auto& region : regions)
            totalBytes += region.size;
        std::printf("scan: %zu private RW regions, %.2f GiB\n", regions.size(), static_cast<double>(totalBytes) / (1ull << 30));
        MinimapTools::ForEachRegionChunk(game, regions, [&](std::uint64_t address, const std::uint8_t* bytes, std::size_t length)
        {
            for (std::size_t i = 0; i + sizeof(ListHeader) <= length; i += 8)
            {
                std::uint64_t data = 0;
                std::memcpy(&data, bytes + i, sizeof(data));
                if (data != address + i + MinimapMarkers::kInlineDataOffset)
                    continue;
                std::uint64_t count = 0, capacity = 0;
                std::memcpy(&count, bytes + i + 8, sizeof(count));
                std::memcpy(&capacity, bytes + i + 0x10, sizeof(capacity));
                if (capacity == MinimapMarkers::kInlineEntries && count <= MinimapMarkers::kInlineEntries)
                    headers.insert(address + i);
            }
        });
        std::printf("scan: %zu self-referential 1024-entry list headers\n", headers.size());

        std::set<std::uint64_t> states;
        for (const std::uint64_t header : headers)
        {
            for (const Category category : kCategories)
            {
                const std::uint32_t offset = MinimapMarkers::ListOffset(layout, category);
                if (offset == 0 || header < offset)
                    continue;
                const std::uint64_t state = header - offset;
                int inlineLists = 0;
                if (states.count(state) == 0 && StateLooksValid(game, layout, state, inlineLists))
                {
                    states.insert(state);
                    std::printf("state candidate 0x%llX (found via %s list, %d inline lists)\n",
                        static_cast<unsigned long long>(state), MinimapMarkers::CategoryName(category), inlineLists);
                }
            }
        }
        return std::vector<std::uint64_t>(states.begin(), states.end());
    }

    ListSample SampleList(const MinimapTools::GameProcess& game, const Layout& layout, std::uint64_t headerAddress)
    {
        ListSample sample;
        std::string reason;
        if (!ReadHeader(game, headerAddress, sample.header) ||
            !MinimapMarkers::ValidateListHeader(sample.header, headerAddress, reason))
            return sample;
        sample.bytes.resize(static_cast<std::size_t>(sample.header.count) * layout.stride);
        if (!sample.bytes.empty() && !MinimapTools::ReadRemote(game, sample.header.data, sample.bytes.data(), sample.bytes.size()))
            return sample;
        sample.ok = true;
        return sample;
    }

    int DecodeOnly(const Options& options)
    {
        std::vector<std::uint8_t> storage;
        MinimapImage::ImageView view;
        std::string error;
        if (!MinimapTools::LoadImageFromFile(options.exePath.c_str(), storage, view, error))
        {
            std::printf("exe load failed: %s\n", error.c_str());
            return 3;
        }
        Layout layout;
        std::string failure;
        if (!MinimapMarkers::DecodeLayout(view, layout, failure))
        {
            std::printf("DecodeLayout failed: %s\n", failure.c_str());
            return 3;
        }
        std::printf("source: exe file\n");
        PrintLayout(view, layout, failure);
        return MinimapMarkers::HasLists(layout) ? 0 : 3;
    }
}

int wmain(int argc, wchar_t** argv)
{
    Options options;
    if (!ParseOptions(argc, argv, options))
        return 1;
    if (!options.exePath.empty())
        return DecodeOnly(options);

    MinimapTools::GameProcess game;
    std::string error;
    if (!MinimapTools::OpenGameProcess(L"enshrouded.exe", game, error))
    {
        std::printf("game: %s\n", error.c_str());
        return 2;
    }
    if (!MinimapTools::CopyMainImage(game))
    {
        std::printf("game: main image copy failed\n");
        MinimapTools::CloseGameProcess(game);
        return 2;
    }
    std::printf("source: live image pid=%lu base=0x%llX size=0x%zX\n", game.pid,
        static_cast<unsigned long long>(game.imageBase), game.imageSize);

    Layout layout;
    std::string failure;
    if (!MinimapMarkers::DecodeLayout(MinimapTools::ImageViewOf(game), layout, failure))
    {
        std::printf("DecodeLayout failed: %s\n", failure.c_str());
        MinimapTools::CloseGameProcess(game);
        return 3;
    }
    PrintLayout(MinimapTools::ImageViewOf(game), layout, failure);
    if (!MinimapMarkers::HasLists(layout))
    {
        MinimapTools::CloseGameProcess(game);
        return 3;
    }

    std::vector<std::uint64_t> states;
    if (options.state != 0)
    {
        int inlineLists = 0;
        if (StateLooksValid(game, layout, options.state, inlineLists))
            states.push_back(options.state);
        std::printf("state 0x%llX given: %s\n", static_cast<unsigned long long>(options.state), states.empty() ? "rejected" : "valid");
    }
    else
        states = FindUiStates(game, layout);
    if (states.empty())
    {
        std::printf("UI state not found\n");
        MinimapTools::CloseGameProcess(game);
        return 4;
    }
    if (states.size() != 1)
        std::printf("warning: %zu UI state candidates (expected 1); sampling the first\n", states.size());
    const std::uint64_t state = states.front();
    std::printf("ui state: 0x%llX\n", static_cast<unsigned long long>(state));

    // The lists are rebuilt every frame, so an external read sometimes sees a partial list.
    // Sample repeatedly and keep the most frequent count per list.
    std::vector<ListSample> samples[MinimapMarkers::kCategoryCount];
    for (int s = 0; s < options.samples; ++s)
    {
        for (const Category category : kCategories)
        {
            const std::uint32_t offset = MinimapMarkers::ListOffset(layout, category);
            if (offset != 0)
                samples[static_cast<int>(category)].push_back(SampleList(game, layout, state + offset));
        }
        if (options.intervalMs > 0 && s + 1 < options.samples)
            Sleep(static_cast<DWORD>(options.intervalMs));
    }
    MinimapTools::CloseGameProcess(game);

    std::vector<MapMarker> markers;
    std::uint32_t counts[MinimapMarkers::kCategoryCount] = {};
    std::uint32_t rejected[MinimapMarkers::kCategoryCount] = {};
    for (const Category category : kCategories)
    {
        const int index = static_cast<int>(category);
        if (samples[index].empty())
        {
            std::printf("list %-6s: not available in this layout\n", MinimapMarkers::CategoryName(category));
            continue;
        }
        std::map<std::uint64_t, int> histogram;
        int invalid = 0;
        for (const ListSample& sample : samples[index])
        {
            if (sample.ok)
                ++histogram[sample.header.count];
            else
                ++invalid;
        }
        std::printf("list %-6s: samples", MinimapMarkers::CategoryName(category));
        for (const auto& entry : histogram)
            std::printf(" count%llu x%d", static_cast<unsigned long long>(entry.first), entry.second);
        std::printf(" invalid x%d\n", invalid);
        if (histogram.empty())
            continue;
        const auto modal = std::max_element(histogram.begin(), histogram.end(),
            [](const auto& a, const auto& b) { return a.second < b.second; });
        const ListSample* chosen = nullptr;
        for (const ListSample& sample : samples[index])
        {
            if (sample.ok && sample.header.count == modal->first)
                chosen = &sample;
        }
        std::printf("  header data=0x%llX count=%llu capacity=%llu grow=0x%llX\n",
            static_cast<unsigned long long>(chosen->header.data), static_cast<unsigned long long>(chosen->header.count),
            static_cast<unsigned long long>(chosen->header.capacity), static_cast<unsigned long long>(chosen->header.grow));
        for (std::size_t i = 0; i < chosen->header.count; ++i)
        {
            MapMarker marker;
            if (MinimapMarkers::ParseEntry(chosen->bytes.data() + i * layout.stride, layout, category, marker))
            {
                markers.push_back(marker);
                ++counts[index];
            }
            else
                ++rejected[index];
        }
    }

    std::printf("counts: main=%u custom=%u death=%u extra=%u total=%zu | rejected: main=%u custom=%u death=%u extra=%u\n",
        counts[0], counts[1], counts[2], counts[3], markers.size(), rejected[0], rejected[1], rejected[2], rejected[3]);
    for (const Category category : kCategories)
    {
        std::uint32_t visibility[4] = {};
        for (const MapMarker& marker : markers)
        {
            if (marker.category == category)
                ++visibility[marker.visibility & 3];
        }
        std::printf("visibility %-6s: hint=%u visible=%u completed=%u\n", MinimapMarkers::CategoryName(category),
            visibility[MinimapMarkers::Hint], visibility[MinimapMarkers::Visible], visibility[MinimapMarkers::Completed]);
    }

    int indices[MinimapMarkers::kCategoryCount] = {};
    for (const MapMarker& marker : markers)
    {
        const int index = static_cast<int>(marker.category);
        std::printf("%s %d key=0x%08X vis=%u pos=(%.1f, %.1f, %.1f) id=0x%08X ent=%u\n",
            MinimapMarkers::CategoryName(marker.category), indices[index]++, marker.key, marker.visibility,
            marker.x, marker.y, marker.z, marker.markerIdHash, marker.entityId);
    }

    std::map<std::uint32_t, int> keys;
    for (const MapMarker& marker : markers)
        ++keys[marker.key];
    std::printf("distinct keys: %zu\n", keys.size());
    for (const auto& entry : keys)
        std::printf("  key=0x%08X x%d\n", entry.first, entry.second);
    return 0;
}
