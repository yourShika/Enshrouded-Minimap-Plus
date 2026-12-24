// cave_levels_test: all cave levels in one picture (src\rework\cave_levels.*, docs/cave-map.md 3.2)
// without the game or a GPU. On the shipped floor plan (assets\embervale_caves.bin): both levels per
// cell against a slow reference, the current level at full brightness and the others darker, no jump
// while the player climbs through the levels and the raster is rebuilt, the time of a rebuild. On
// small stores: the trail, stairs and exits, the smoothed height, the near mask, the runtime with
// and without a renderer that can draw the levels. Ends with a picture drawn by the CPU copy of the
// shader (cave_shade.h): <output folder>\levels.ppm.
// Usage: cave_levels_test.exe <repo root> <output folder> [folder with trail files]

#include "best_time.h"
#include "cave_shade.h"
#include "rework/cave_layout.h"
#include "rework/cave_levels.h"

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

namespace
{
    namespace CL = MinimapCaveLayout;
    namespace CM = MinimapCaveMap;

    constexpr int kSize = static_cast<int>(CM::kRasterSize);
    constexpr std::size_t kTexels = static_cast<std::size_t>(kSize) * kSize;

    int g_checks = 0, g_failures = 0;

    void Check(bool condition, const std::string& what)
    {
        ++g_checks;
        if (!condition)
        {
            ++g_failures;
            std::printf("FAIL: %s\n", what.c_str());
        }
    }

    std::vector<std::uint8_t> ReadFile(const std::filesystem::path& path)
    {
        std::ifstream in(path, std::ios::binary);
        return { std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
    }

    struct Raster
    {
        CM::RasterWindow window;
        std::vector<std::uint8_t> rgba = std::vector<std::uint8_t>(kTexels * 4 * CM::kLevelLayers);
        std::vector<std::uint16_t> planes = std::vector<std::uint16_t>(kTexels * CM::kLevelPlanes);

        int Build(const CM::TrailStore& store, int west, int north, float height, CM::CaveUnderlay* plan)
        {
            window = CM::RasterWindow{};
            window.westX = west;
            window.northZ = north;
            window.size = CM::kRasterSize;
            window.floorY = CM::LevelReference(height);
            return CM::RasterizeLevels(store, window, plan, rgba.data(), planes.data());
        }
        const std::uint8_t* Texel(int layer, std::size_t i) const { return rgba.data() + (layer * kTexels + i) * 4; }
        float Weight(std::uint8_t code, float height) const
        {
            return CM::LevelWeight(window.floorY + (static_cast<float>(code) - 128.0f) * 0.5f - height);
        }
        // What the shader makes of one texel: the brighter floor, or the brighter wall where no floor is.
        void Look(std::size_t i, float height, float& floor, float& wall, float& trail) const
        {
            floor = wall = trail = 0.0f;
            for (int k = 0; k < 2; ++k)
            {
                const std::uint8_t* t = Texel(k, i);
                float& target = t[1] == CM::kLevelFloor ? floor : wall;
                if (t[1] != 0)
                    target = (std::max)(target, Weight(t[2], height));
                if (t[0] == 255)
                    trail = (std::max)(trail, Weight(t[3], height));
            }
            if (floor > 0.0f)
                wall = 0.0f;
        }
    };

    struct Place { int west = 0, north = 0; float y = 0.0f; };

    std::vector<std::uint8_t> g_planFile;
    CL::Reader g_plan;
    std::unique_ptr<CL::Provider> g_provider;
    std::vector<Place> g_places;                           // the 24 windows with the most floor strands

    void FindPlaces()
    {
        std::vector<int> strands(320 * 320);
        for (int z = 0; z < 320; ++z)
            for (int x = 0; x < 320; ++x)
            {
                const std::uint8_t* chunk = g_plan.Chunk(x, z);
                strands[z * 320 + x] = chunk != nullptr ? chunk[4] | (chunk[5] << 8) : 0;
            }
        std::vector<std::pair<int, int>> windows;
        for (int z = 0; z + 8 <= 320; z += 2)
            for (int x = 0; x + 8 <= 320; x += 2)
            {
                int sum = 0;
                for (int i = 0; i < 64; ++i)
                    sum += strands[(z + i / 8) * 320 + x + i % 8];
                windows.push_back({ sum, z * 320 + x });
            }
        std::sort(windows.rbegin(), windows.rend());
        for (std::size_t n = 0; g_places.size() < 24 && n < windows.size(); n += 3)
        {
            Place place;
            place.west = windows[n].second % 320 * 32 + 5;
            place.north = (windows[n].second / 320 + 8) * 32 - 7;
            std::uint16_t entries[32];
            for (int i = 0; i < 3721; ++i)
                if (g_plan.CellEntries(place.west + 98 + i % 61, place.north - 158 + i / 61, entries, 32) > 0)
                {
                    place.y = static_cast<float>(CL::EntryHeight(entries[0])) * 0.5f;
                    g_places.push_back(place);
                    break;
                }
        }
        Check(g_places.size() == 24, "plan: 24 dense windows");
    }

    // A walk over the plan of a window: every third row of floors, so that every level has a trail.
    void WalkPlan(CM::TrailStore& store, const Place& place)
    {
        std::uint16_t entries[32];
        for (int row = 40; row < kSize - 40; row += 16)
            for (int col = 40; col < kSize - 40; ++col)
            {
                const int x = place.west + col, z = place.north - 1 - row, n = g_plan.CellEntries(x, z, entries, 32);
                for (int i = 0; i < n; ++i)
                    store.MarkCell(x, z, CM::BandOf(static_cast<float>(CL::EntryHeight(entries[i])) * 0.5f));
            }
    }

    void TestWeight()
    {
        std::printf("level weight\n");
        bool full = true, darker = true;
        float slope = 0.0f;
        for (int i = 0; i <= 1000; ++i)
        {
            const float d = static_cast<float>(i) * 0.1f, w = CM::LevelWeight(d);
            full = full && (d > 2.5f || w == 1.0f);
            darker = darker && w >= 0.25f && w <= 1.0f && CM::LevelWeight(-d) == w && (d < 6.0f || w <= 0.41f) && CM::LevelWeight(d + 0.1f) <= w;
            slope = (std::max)(slope, w - CM::LevelWeight(d + 0.1f));
        }
        Check(full, "weight: 1 up to 2.5 m above or below the player");
        Check(darker, "weight: falls with the distance, at most 0.41 from 6 m on, never below 0.25");
        std::printf("  %.2f at 4 m, %.2f at 6 m, %.2f at 20 m, %.2f at 60 m; steepest %.3f per 0.1 m\n", CM::LevelWeight(4.0f),
            CM::LevelWeight(6.0f), CM::LevelWeight(20.0f), CM::LevelWeight(60.0f), slope);
        Check(slope <= 0.05f, "weight: at most 0.05 per 0.1 m");
        bool valid = false;
        Check(CM::ParseLevels(" Current ", &valid) == false && valid, "cave_levels: current");
        Check(CM::ParseLevels("all", &valid) && valid && CM::ParseLevels("", &valid) && valid, "cave_levels: all, also when empty");
        Check(CM::ParseLevels("both", &valid) && !valid, "cave_levels: an unknown value is all and reported");
    }

    void TestPlanLevels()
    {
        std::printf("levels of the real plan\n");
        Raster raster;
        const CM::TrailStore none;
        long long wrong = 0, floors = 0, both = 0, bright = 0, dark = 0, notFull = 0, notDark = 0, wallWrong = 0, walls = 0;
        std::vector<std::uint16_t> cells(kTexels * 32);
        std::vector<int> counts(kTexels);
        for (const Place& place : g_places)
        {
            Check(raster.Build(none, place.west, place.north, place.y, g_provider.get()) == 1, "plan: a raster with floors");
            const int ref = static_cast<int>(raster.window.floorY * 2.0f);
            for (std::size_t i = 0; i < kTexels; ++i)
                counts[i] = g_plan.CellEntries(place.west + static_cast<int>(i % kSize), place.north - 1 - static_cast<int>(i / kSize), &cells[i * 32], 32);
            for (std::size_t i = 0; i < kTexels; ++i)
            {
                // the reference: every height of the cell, one by one
                int below = -1, above = 100000;
                for (int k = 0; k < counts[i]; ++k)
                {
                    const int h = static_cast<int>(CL::EntryHeight(cells[i * 32 + k]));
                    if (h <= ref) below = (std::max)(below, h);
                    else above = (std::min)(above, h);
                }
                const std::uint8_t* low = raster.Texel(0, i);
                const std::uint8_t* high = raster.Texel(1, i);
                const int codeLow = (std::max)(128 + below - ref, 1), codeHigh = (std::min)(128 + above - ref, 255);
                wrong += (low[1] == CM::kLevelFloor) != (below >= 0) || (below >= 0 && low[2] != codeLow);
                wrong += (high[1] == CM::kLevelFloor) != (above < 100000) || (above < 100000 && high[2] != codeHigh);
                if (counts[i] == 0)
                {
                    // a wall exactly where a neighbour is an edge floor
                    bool edge = false;
                    const int col = static_cast<int>(i % kSize), row = static_cast<int>(i / kSize);
                    for (int n = 0; n < 9; ++n)
                    {
                        const int c = col + n % 3 - 1, r = row + n / 3 - 1;
                        if (c >= 0 && r >= 0 && c < kSize && r < kSize)
                            for (int k = 0; k < counts[r * kSize + c]; ++k)
                                edge = edge || CL::EntryEdge(cells[(static_cast<std::size_t>(r) * kSize + c) * 32 + k]);
                    }
                    walls += edge;
                    wallWrong += edge != (low[1] == CM::kLevelWall || high[1] == CM::kLevelWall);
                    continue;
                }
                ++floors;
                both += below >= 0 && above < 100000;
                float floor = 0.0f, wall = 0.0f, trail = 0.0f, nearest = 1e9f;
                raster.Look(i, place.y, floor, wall, trail);
                for (int k = 0; k < counts[i]; ++k)
                    nearest = (std::min)(nearest, std::fabs(static_cast<float>(CL::EntryHeight(cells[i * 32 + k])) * 0.5f - place.y));
                if (nearest <= 2.5f) { ++bright; notFull += floor < 1.0f; }
                if (nearest >= 6.0f) { ++dark; notDark += !(floor >= 0.25f && floor <= 0.41f); }
            }
        }
        std::printf("  24 windows, %lld cells with a floor, %lld of them with one below and one above, %lld wall cells\n", floors, both, walls);
        std::printf("  current level (within 2.5 m): %lld cells, %lld not at full brightness; other levels (6 m and more): %lld cells, %lld not at 0.25 to 0.41\n",
            bright, notFull, dark, notDark);
        Check(wrong == 0, "plan: the nearest floor below and above in every cell, " + std::to_string(wrong) + " wrong");
        Check(walls > 0 && wallWrong == 0, "plan: walls exactly next to edge floors of any level, " + std::to_string(wallWrong) + " wrong");
        Check(bright > 10000 && notFull == 0, "plan: the current level is at full brightness");
        Check(dark > 10000 && notDark == 0, "plan: the other levels are darker and still visible");
    }

    // The player rises and falls 24 m in steps of 0.1 m, the raster is rebuilt like the runtime does it.
    void TestNoJumps()
    {
        std::printf("climbing through the levels\n");
        Raster raster;
        float largest[3] = {};
        int rebuilds = 0;
        for (const Place& place : g_places)
        {
            CM::TrailStore store;
            WalkPlan(store, place);
            std::vector<float> before(kTexels * 3), now(kTexels * 3);
            const auto look = [&](std::vector<float>& out, float y) {
                for (std::size_t i = 0; i < kTexels; ++i)
                    raster.Look(i, y, out[i * 3], out[i * 3 + 1], out[i * 3 + 2]);
            };
            raster.Build(store, place.west, place.north, place.y, g_provider.get());
            look(before, place.y);
            for (int step = 1; step <= 240; ++step)
            {
                const float y = place.y + static_cast<float>(step <= 160 ? step : 320 - step) * 0.1f * (place.west % 2 != 0 ? 1.0f : -1.0f);
                if (std::fabs(y - raster.window.floorY) > CM::kLevelRebuild)
                {
                    raster.Build(store, place.west, place.north, y, g_provider.get());
                    ++rebuilds;
                }
                look(now, y);
                for (std::size_t i = 0; i < now.size(); ++i)
                    largest[i % 3] = (std::max)(largest[i % 3], std::fabs(now[i] - before[i]));
                before.swap(now);
            }
        }
        std::printf("  24 windows, 240 steps each, %d rebuilds: largest change of a cell per 0.1 m: floors %.3f, walls %.3f, trail %.3f\n",
            rebuilds, largest[0], largest[1], largest[2]);
        Check(rebuilds > 100, "climb: the raster was rebuilt on the way");
        Check(largest[0] > 0.0f && largest[0] <= 0.05f, "climb: floors never change by more than 0.05 per 0.1 m");
        Check(largest[1] > 0.0f && largest[1] <= 0.05f, "climb: walls never change by more than 0.05 per 0.1 m");
        Check(largest[2] > 0.0f && largest[2] <= 0.05f, "climb: the trail never changes by more than 0.05 per 0.1 m");
    }

    void TestTime()
    {
        std::printf("time of a rebuild\n");
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_LOWEST);
        constexpr double kLimit = 2.0;
        Raster raster;
        double worst[2] = {};
        for (const Place& place : g_places)
        {
            CM::TrailStore store;
            WalkPlan(store, place);
            for (int mode = 0; mode < 2; ++mode)
            {
                g_provider->SetMode(mode == 0 ? CL::Mode::Full : CL::Mode::Near);
                const double median = BestTime(kLimit, [&] {
                    double times[15];
                    for (double& t : times)
                    {
                        const auto start = std::chrono::steady_clock::now();
                        raster.Build(store, place.west, place.north, place.y, g_provider.get());
                        t = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
                    }
                    std::sort(times, times + 15);
                    return times[7];
                });
                worst[mode] = (std::max)(worst[mode], median);
            }
        }
        g_provider->SetMode(CL::Mode::Full);
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_NORMAL);
        std::printf("  densest 24 windows with a trail on every level, median of 15, worst window: full %.2f ms, near %.2f ms\n", worst[0], worst[1]);
        Check(worst[0] <= kLimit, "time: a rebuild takes at most 2 ms (cave_layout=full)");
        Check(worst[1] <= kLimit, "time: a rebuild takes at most 2 ms (cave_layout=near)");
    }

    void TestTrail()
    {
        std::printf("trail without a plan\n");
        CM::TrailStore store;
        for (int x = 0; x < 20; ++x)
        {
            store.MarkCell(1000 + x, 1000, CM::BandOf(100.0f));      // the current level
            store.MarkCell(1010, 990 + x, CM::BandOf(80.0f));        // 20 m below, crossing
            store.MarkCell(1000 + x, 1005, CM::BandOf(120.0f));      // 20 m above
        }
        Raster raster;
        Check(raster.Build(store, 900, 1128, 100.7f, nullptr) == 0, "trail: no plan");
        const auto at = [&](int layer, int x, int z) { return raster.Texel(layer, static_cast<std::size_t>(1128 - 1 - z) * kSize + (x - 900)); };
        Check(raster.window.floorY == 100.5f, "reference: in steps of 0.5 m");
        const auto isCell = [&](const std::uint8_t* t, float middle) {
            return t[0] == 255 && t[3] == static_cast<int>(128 + (middle - 100.5f) * 2.0f);
        };
        Check(at(0, 1003, 1000)[0] == 0 && isCell(at(1, 1003, 1000), 101.0f), "trail: the walked cell with the middle of its band, above the reference");
        Check(isCell(at(0, 1010, 995), 81.0f) && isCell(at(0, 1010, 1000), 81.0f) && isCell(at(1, 1010, 1000), 101.0f), "trail: a crossing keeps both levels");
        Check(isCell(at(1, 1003, 1005), 121.0f), "trail: a level above");
        Check(at(1, 1003, 1001)[0] == 217 && at(1, 1003, 1002)[0] == 90 && at(1, 1003, 1002)[3] == 129, "trail: a soft rim with the height of its cell");
        const auto shade = [&](float x, float z) { return CaveShade::Shade(raster.rgba.data(), raster.window, 100.7f, x, z).r; };
        std::printf("  red on the current trail %.0f, 20 m below %.0f, 20 m above %.0f, rock %.0f\n", shade(1003.5f, 1000.5f), shade(1010.5f, 992.5f),
            shade(1003.5f, 1005.5f), shade(960.5f, 960.5f));
        Check(shade(1003.5f, 1000.5f) > 180.0f && shade(1010.5f, 992.5f) < 110.0f && shade(1010.5f, 992.5f) > shade(960.5f, 960.5f) + 30.0f,
            "trail: the current level bright, the other one dark but above the rock");
        Check(shade(1010.5f, 1000.5f) > 180.0f, "trail: at a crossing the current level is on top");
    }

    void TestNear()
    {
        std::printf("near mask\n");
        const Place& place = g_places.front();
        Raster full, masked;
        CM::TrailStore store;
        g_provider->SetMode(CL::Mode::Near);
        masked.Build(store, place.west, place.north, place.y, g_provider.get());
        const auto floorsOf = [](const Raster& r) {
            long long n = 0;
            for (std::size_t i = 0; i < kTexels; ++i)
                n += (r.Texel(0, i)[1] == CM::kLevelFloor) + (r.Texel(1, i)[1] == CM::kLevelFloor);
            return n;
        };
        Check(floorsOf(masked) == 0, "near: nothing walked, nothing shown");
        const int x = place.west + 128, z = place.north - 128, half = static_cast<int>(CL::kNearRadius);
        store.MarkCell(x, z, CM::BandOf(place.y));
        masked.Build(store, place.west, place.north, place.y, g_provider.get());
        g_provider->SetMode(CL::Mode::Full);
        full.Build(store, place.west, place.north, place.y, g_provider.get());
        long long outside = 0, missing = 0, wrongLevel = 0, shown = 0;
        std::uint16_t entries[32];
        for (std::size_t i = 0; i < kTexels; ++i)
        {
            const int dx = place.west + static_cast<int>(i % kSize) - x, dz = place.north - 1 - static_cast<int>(i / kSize) - z;
            const float d = std::hypot(static_cast<float>(dx), static_cast<float>(dz));
            const int n = g_plan.CellEntries(x + dx, z + dz, entries, 32);
            bool same = false;
            for (int k = 0; k < n; ++k)
                same = same || CM::BandOf(static_cast<float>(CL::EntryHeight(entries[k])) * 0.5f) == CM::BandOf(place.y);
            bool any = false;
            for (int layer = 0; layer < 2; ++layer)
                if (masked.Texel(layer, i)[1] == CM::kLevelFloor)
                {
                    any = true;
                    wrongLevel += std::fabs(masked.window.floorY + (masked.Texel(layer, i)[2] - 128) * 0.5f - place.y) > 4.0f;
                }
            shown += any;
            outside += any && d > half + 8;
            missing += !any && same && d < half - 8;
        }
        std::printf("  one walked cell: %lld of %lld floors shown\n", shown, floorsOf(full));
        Check(shown > 0 && outside == 0 && missing == 0 && wrongLevel == 0, "near: the plan around a walked cell on its own level only");
    }

    void TestSprites()
    {
        std::printf("stairs and exits\n");
        CM::TrailStore store;
        store.AddStair(1000.0f, 1000.0f, 90.0f, 100.0f);
        store.AddStair(1020.0f, 1000.0f, 140.0f, 150.0f);
        store.AddExit(1030.0f, 100.0f, 1000.0f, CM::ExitMouth);
        CM::RasterWindow window;
        window.westX = 900;
        window.northZ = 1128;
        window.size = CM::kRasterSize;
        CM::Sprite sprites[CM::kMaxSprites];
        Check(CM::BuildLevelSprites(store, window, 1000.0f, 100.0f, 1000.0f, sprites, CM::kMaxSprites) == 3, "sprites: the stairs and exits of every level");
        std::uint8_t kind = 0;
        Check(CM::SpriteLook(sprites[0], 91.0f, &kind) == 1.0f && kind == CM::SpriteUp, "sprites: up at the lower end");
        Check(CM::SpriteLook(sprites[0], 100.0f, &kind) == 1.0f && kind == CM::SpriteDown, "sprites: down at the upper end");
        Check(CM::SpriteLook(sprites[1], 100.0f, &kind) < 0.35f && kind == CM::SpriteUp, "sprites: a stair 40 m above is dark");
        Check(CM::SpriteLook(sprites[2], 101.0f, &kind) == 1.0f && kind == CM::SpriteExit, "sprites: an exit of the current level is bright");
        Check(CM::BuildLevelSprites(store, window, 1012.0f, 100.0f, 1000.0f, sprites, 1) == 1 && sprites[0].x == 1000.0f,
            "sprites: with too many, a stair of the current level comes before a nearer one far above");
    }

    void TestHeight()
    {
        std::printf("smoothed height\n");
        CM::HeightFollower follower;
        double t = 0.0;
        float y = 100.0f, shown = 0.0f;
        const auto run = [&](double ms, float speed) {
            for (const double end = t + ms; t < end; t += 10.0, y += speed * 0.01f)
                shown = follower.Feed(t, y);
        };
        run(500.0, 0.0f);
        Check(shown == 100.0f, "height: the first value at once");
        run(3000.0, 3.0f);
        std::printf("  climbing at 3 m/s it stays %.2f m behind\n", y - shown);
        Check(y - shown > 0.8f && y - shown < 1.3f, "height: a climb follows with about 0.35 s");
        run(2000.0, 0.0f);
        Check(std::fabs(y - shown) < 0.05f, "height: then arrives");
        const float before = shown;
        run(900.0, -15.0f);
        std::printf("  a fall of %.1f m moves it by %.2f m\n", before - y, before - shown);
        Check(before - shown < 1.6f, "height: held during a fall");
        run(2500.0, 0.0f);
        Check(std::fabs(y - shown) < 0.05f, "height: follows after landing");
        Check(follower.Feed(t + 5000.0, 7.0f) == 7.0f, "height: starts anew after a pause");
    }

    struct Published { bool any = false, levels = false; float floorY = 0.0f; std::vector<std::uint8_t> rgba; };
    void TakeRaster(void* ctx, const CM::PublishedRaster& raster)
    {
        Published& out = *static_cast<Published*>(ctx);
        out.any = true;
        out.levels = raster.levels;
        out.floorY = raster.floorY;
        out.rgba.assign(raster.rgba, raster.rgba + static_cast<std::size_t>(raster.size) * raster.size * 4 * (raster.levels ? 2 : 1));
    }
    void NoLog(const char*) {}

    CM::Sample UndergroundSample(float x, float y, float z, std::uint32_t tick)
    {
        CM::Sample s;
        s.x = x; s.y = y; s.z = z;
        s.tick = tick;
        s.state = MinimapCave::State::Underground;
        s.depth = 30.0f;
        s.ground = y + 30.0f;
        s.flags = MinimapCave::SampleFresh;
        return s;
    }

    void TestRuntime()
    {
        std::printf("runtime\n");
        CM::Config config;
        config.save = false;
        config.pergament = true;
        CM::SetConfig(config);
        std::uint64_t version = 0;
        std::uint32_t tick = 1000;
        Published raster;
        CM::UpdateContext ctx;
        ctx.renderer = "cave";
        const auto stay = [&](float y, bool levels) {
            ctx.levels = levels;
            for (int i = 0; i < 40; ++i, tick += 100)
            {
                const CM::Sample sample = UndergroundSample(1000.0f + static_cast<float>(i % 2), y, 1000.0f, tick);
                CM::InjectForTest(&sample, 1);
                CM::Update(tick, ctx, &NoLog);
            }
            raster.any = false;
            CM::CopyRasterIfNewer(version, &TakeRaster, &raster);
        };
        stay(500.0f, true);
        Check(raster.any && raster.levels && raster.floorY == 500.0f, "runtime: the raster has all levels when the renderer can draw them");
        stay(501.0f, true);
        Check(std::fabs(raster.floorY - 501.0f) <= CM::kLevelRebuild, "runtime: 1 m higher the reference is near enough");
        stay(504.0f, true);
        Check(raster.any && raster.floorY == 504.0f, "runtime: 4 m higher it follows");
        stay(504.0f, false);
        Check(raster.any && !raster.levels, "runtime: a renderer without the pipeline gets the current floor");
        config.allLevels = false;
        CM::SetConfig(config);
        stay(504.0f, true);
        Check(!raster.levels, "runtime: cave_levels=current keeps the current floor");
        config.allLevels = true;
        CM::SetConfig(config);
        stay(504.0f, true);
        Check(raster.any && raster.levels, "runtime: and back");
        CM::ResetSession(0, &NoLog);
        CM::Shutdown(1000);
    }

    // Three discs side by side at the place with the most to see on two levels: the player on the
    // lower level, half way, on the upper one. 2 px per m.
    void DrawPicture(const std::string& path, const std::string& trails)
    {
        std::printf("picture\n");
        CM::TrailStore store;
        if (!trails.empty())
            for (const auto& entry : std::filesystem::directory_iterator(trails))
                if (entry.path().extension() == ".bin")
                {
                    const std::vector<std::uint8_t> bytes = ReadFile(entry.path());
                    CM::TrailStore loaded;
                    std::string error;
                    if (CM::Parse(bytes.data(), bytes.size(), entry.path().stem().string(), loaded, error) == CM::ParseStatus::Ok)
                        store.Merge(loaded);
                }
        // The place: a walked chunk (else a dense window) with many floors at its height and many 8 to 30 m off.
        struct Best { long long score = -1; float x = 0, z = 0, y = 0, other = 0; } best;
        const auto rate = [&](float x, float z, float y) {
            std::uint16_t entries[32];
            long long here = 0, others = 0, histogram[61] = {};
            for (int i = 0; i < 64 * 64; ++i)
            {
                const int n = g_plan.CellEntries(static_cast<int>(x) + (i % 64 - 32) * 2, static_cast<int>(z) + (i / 64 - 32) * 2, entries, 32);
                for (int k = 0; k < n; ++k)
                {
                    const float d = static_cast<float>(CL::EntryHeight(entries[k])) * 0.5f - y;
                    here += std::fabs(d) <= 2.5f;
                    if (std::fabs(d) >= 8.0f && std::fabs(d) <= 30.0f)
                    {
                        ++others;
                        ++histogram[static_cast<int>(d) + 30];
                    }
                }
            }
            const long long score = (std::min)(here, others);
            if (score > best.score)
                best = { score, x, z, y, y + static_cast<float>(std::max_element(histogram, histogram + 61) - histogram) - 30.0f };
        };
        if (!store.chunks().empty())
            for (const CM::Chunk& chunk : store.chunks())
                rate(static_cast<float>(chunk.cx * 32 + 16), static_cast<float>(chunk.cz * 32 + 16), static_cast<float>(chunk.band * 2 + 1));
        else
            for (const Place& place : g_places)
                rate(static_cast<float>(place.west + 128), static_cast<float>(place.north - 128), place.y);
        constexpr int kRadius = 200, kGap = 20, kWidth = 3 * (2 * kRadius + kGap), kHeight = 2 * kRadius;
        constexpr float kMetres = 0.5f;
        std::vector<std::uint8_t> image(static_cast<std::size_t>(kWidth) * kHeight * 3, 255);
        Raster raster;
        for (int n = 0; n < 3; ++n)
        {
            const float y = best.y + (best.other - best.y) * static_cast<float>(n) * 0.5f;
            raster.Build(store, static_cast<int>(best.x) - 128, static_cast<int>(best.z) + 128, y, g_provider.get());
            for (int py = 0; py < kHeight; ++py)
                for (int px = 0; px < 2 * kRadius; ++px)
                {
                    const float sx = static_cast<float>(px - kRadius) + 0.5f, sy = static_cast<float>(py - kRadius) + 0.5f;
                    if (sx * sx + sy * sy > static_cast<float>(kRadius * kRadius))
                        continue;
                    const CaveShade::Colour c = CaveShade::Shade(raster.rgba.data(), raster.window, y, best.x + sx * kMetres, best.z - sy * kMetres);
                    std::uint8_t* out = &image[(static_cast<std::size_t>(py) * kWidth + n * (2 * kRadius + kGap) + px) * 3];
                    out[0] = static_cast<std::uint8_t>((std::min)(c.r, 255.0f));
                    out[1] = static_cast<std::uint8_t>((std::min)(c.g, 255.0f));
                    out[2] = static_cast<std::uint8_t>((std::min)(c.b, 255.0f));
                }
        }
        std::ofstream file(path, std::ios::binary);
        file << "P6\n" << kWidth << ' ' << kHeight << "\n255\n";
        file.write(reinterpret_cast<const char*>(image.data()), static_cast<std::streamsize>(image.size()));
        std::printf("  %s: the player on one level, half way and %.0f m %s\n", path.c_str(), std::fabs(best.other - best.y), best.other > best.y ? "higher" : "lower");
        Check(static_cast<bool>(file), "picture: written");
    }
}

int main(int argc, char** argv)
{
    if (argc < 3)
    {
        std::printf("usage: cave_levels_test.exe <repo root> <output folder> [folder with trail files]\n");
        return 2;
    }
    std::filesystem::create_directories(argv[2]);
    g_planFile = ReadFile(std::filesystem::path(argv[1]) / "assets" / "embervale_caves.bin");
    const char* error = nullptr;
    std::string adoptError;
    g_provider = std::make_unique<CL::Provider>();
    Check(g_plan.Open(g_planFile.data(), g_planFile.size(), &error) && g_provider->AdoptForTest(g_planFile, adoptError), "plan: opened");
    if (g_failures != 0)
        return 1;
    g_provider->SetMode(CL::Mode::Full);
    FindPlaces();
    TestWeight();
    TestPlanLevels();
    TestNoJumps();
    TestTime();
    TestTrail();
    TestNear();
    TestSprites();
    TestHeight();
    TestRuntime();
    DrawPicture(std::string(argv[2]) + "\\levels.ppm", argc > 3 ? argv[3] : "");
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
