// Production readers and drawing commands, without hooking or modifying a game.
#include "../src/dllmain.cpp"
#include <filesystem>
#include <iostream>
#include <map>

namespace
{
    void Check(bool ok, const char* message)
    {
        if (!ok) { std::cerr << "FAIL: " << message << '\n'; std::exit(1); }
        std::cout << "PASS: " << message << '\n';
    }
    std::int64_t Fixed(int value) { return static_cast<std::int64_t>(value) * 4294967296LL; }

    // Stand-in for MinimapMarkers::CopySnapshot (the capture itself is covered by
    // tests/rework_markers_test.cpp); exercises the classic and Pergament adapters.
    MinimapMarkers::Snapshot fakeSnapshot;
    bool __cdecl FakeSnapshotSource(MinimapMarkers::Snapshot& out, DWORD now)
    {
        if (!fakeSnapshot.valid || now - fakeSnapshot.captureTick > MinimapMarkers::kSnapshotMaxAgeMs)
            return false;
        out = fakeSnapshot;
        return true;
    }
    MinimapMarkers::MapMarker Marker(MinimapMarkers::Category category, int x, int z, std::uint32_t key, std::uint8_t visibility = 2)
    {
        MinimapMarkers::MapMarker marker{};
        marker.category = category; marker.x = static_cast<float>(x); marker.y = 200.0f;
        marker.z = static_cast<float>(z); marker.key = key; marker.visibility = visibility;
        return marker;
    }
    void Publish(std::vector<MinimapMarkers::MapMarker> markers, DWORD tick, bool valid = true)
    {
        fakeSnapshot.markers = std::move(markers);
        fakeSnapshot.captureTick = tick;
        fakeSnapshot.valid = valid;
        ++fakeSnapshot.sequence;
    }
    constexpr std::uint32_t TOMBSTONE = 0x1AD8F96E;
    using Category = MinimapMarkers::Category;

    // A steady 120 degrees/s turn through SmoothMapHeading. Returns the spread (max - min) of
    // the per-frame turn speed in degrees/s after the filter has settled, and the number of
    // frames in which the map did not turn. clockStepMs > 0 rounds the clock like GetTickCount.
    double HeadingSpeedSpread(double frameMs, double clockStepMs, int& frozen)
    {
        VulkanMinimapRenderer renderer{};
        constexpr double degrees = 180.0 / 3.14159265358979;
        double slowest = 1e9, fastest = -1e9;
        float last = 0.0f;
        frozen = 0;
        for (int frame = 0; frame < 600; ++frame)
        {
            const double t = 1000.0 + frame * frameMs;
            const double clock = clockStepMs > 0.0 ? std::floor(t / clockStepMs) * clockStepMs : t;
            const float camera = static_cast<float>(std::remainder((t - 1000.0) * 0.12 / degrees, 6.28318530718));
            const float shown = SmoothMapHeading(renderer, camera, true, clock);
            const double speed = std::remainder(static_cast<double>(shown) - last, 6.28318530718) * degrees / (frameMs / 1000.0);
            last = shown;
            if (frame < 100)
                continue;
            slowest = (std::min)(slowest, speed);
            fastest = (std::max)(fastest, speed);
            frozen += std::fabs(speed) < 1.0 ? 1 : 0;
        }
        return fastest - slowest;
    }

    void CheckHeadingMotion()
    {
        bool smooth = true;
        for (const double fps : { 40.0, 60.0, 75.0, 90.0, 120.0, 144.0 })
        {
            int frozen = 0, frozenCoarse = 0;
            const double spread = HeadingSpeedSpread(1000.0 / fps, 0.0, frozen);
            const double coarse = HeadingSpeedSpread(1000.0 / fps, 15.625, frozenCoarse);
            std::cout << "  " << fps << " fps: turn speed spread " << spread << " deg/s, frozen " << frozen
                << "; with a 15.625 ms clock " << coarse << " deg/s, frozen " << frozenCoarse << " of 500\n";
            smooth = smooth && spread < 3.0 && frozen == 0 && coarse > 10.0 * spread;
        }
        Check(smooth, "a steady camera turn rotates the map evenly at 40..144 fps");
    }

    // The config file is read once per refresh; keys it does not have go to the host API.
    int hostConfigCalls = 0;
    int hostCaveLogCalls = 0;
    std::vector<std::string> configLogLines;
    void CheckConfigFile()
    {
        char folder[MAX_PATH] = {}, path[MAX_PATH] = {};
        if (GetTempPathA(MAX_PATH, folder) == 0 || GetTempFileNameA(folder, "emc", 0, path) == 0)
            Check(false, "temporary config file");
        const auto write = [&](const char* text) { std::ofstream(path, std::ios::binary | std::ios::trunc) << text; };
        ModContext config{};
        config.shroudtopia.config_file = path;
        config.config.GetString = [](const char*, const char* key, std::string fallback) {
            ++hostConfigCalls;
            hostCaveLogCalls += std::strcmp(key, "cave_detect_log") == 0 ? 1 : 0;
            return std::strcmp(key, "flame_level") == 0 ? std::string("9") : fallback;
        };
        const std::string previousPath = g_shroudtopiaConfigPath;
        g_shroudtopiaConfigPath.clear();
        write("{ \"mods\": { \"other\": { \"map_light\": 1 }, \"minimap_mod\": { \"map_light\": 33, \"show_pings\": false, "
            "\"position\": \"top-right\" } } }");
        RefreshMinimapConfig(&config);
        Check(g_minimapMapLight == 33 && !g_showPings && g_minimapPlacement == static_cast<int>(MinimapPlacement::TopRight) &&
            g_flameLevel == 9 && hostConfigCalls > 10, "one read serves every key of the file; missing keys use the host API");

        // Update polls at most once per second; the hotkeys (present and Update) never read the file.
        write("{ \"mods\": { \"minimap_mod\": { \"map_light\": 44 } } }");
        g_lastConfigPollTick = GetTickCount();
        PollMinimapConfig(&config);
        UpdateMinimapHotkeys();
        const bool waited = g_minimapMapLight == 33;
        g_lastConfigPollTick = GetTickCount() - MINIMAP_CONFIG_POLL_MS;
        PollMinimapConfig(&config);
        Check(waited && g_minimapMapLight == 44 && g_showPings, "the Update poll picks up a changed file once its interval is over");

        // cave_detect_log (docs/cave-detect.md): on unless the file says false, read with the other keys.
        ModContext logContext{};
        logContext.Log = [](const char* message) { configLogLines.emplace_back(message); };
        ModContext* const previousContext = g_modContext;
        g_modContext = &logContext;
        const auto configLine = [](const char* text) {
            for (const std::string& line : configLogLines)
                if (line.find("[Minimap] config") == 0 && line.find(text) != std::string::npos)
                    return true;
            return false;
        };
        Check(g_caveDetectLog && MinimapCave::IsEnabled() && hostCaveLogCalls > 0,
            "cave_detect_log: a file without the key asks the host and the log is on");
        hostCaveLogCalls = 0;
        configLogLines.clear();
        write("{ \"mods\": { \"minimap_mod\": { \"map_light\": 44, \"cave_detect_log\": false } } }");
        RefreshMinimapConfig(&config);
        Check(!g_caveDetectLog && !MinimapCave::IsEnabled() && hostCaveLogCalls == 0 && g_minimapMapLight == 44 &&
            configLine(" | cave_detect_log=off"), "cave_detect_log false: off, from the same file read, in the config line");
        configLogLines.clear();
        write("{ \"mods\": { \"minimap_mod\": { \"map_light\": 44 } } }");
        RefreshMinimapConfig(&config);
        Check(g_caveDetectLog && MinimapCave::IsEnabled() && hostCaveLogCalls == 1 && configLine(" | cave_detect_log=on"),
            "cave_detect_log missing again: on, and the config line says so");
        g_modContext = previousContext;
        DeleteFileA(path);
        g_shroudtopiaConfigPath = previousPath;
        RefreshMinimapConfig(nullptr);
    }

    // Cave map (docs/cave-map.md 5.1, 1.1, 3.5): the new keys from the same file read, the config
    // line, the detector stepping for the map alone, the view key cycle and the cave zoom.
    std::vector<std::string> caveLogLines;
    void CheckCaveMapConfig()
    {
        char folder[MAX_PATH] = {}, path[MAX_PATH] = {};
        if (GetTempPathA(MAX_PATH, folder) == 0 || GetTempFileNameA(folder, "emc", 0, path) == 0)
            Check(false, "temporary config file");
        const auto write = [&](const char* text) { std::ofstream(path, std::ios::binary | std::ios::trunc) << text; };
        ModContext config{};
        config.shroudtopia.config_file = path;
        config.config.GetString = [](const char*, const char*, std::string fallback) { return fallback; };
        ModContext logContext{};
        logContext.Log = [](const char* message) { caveLogLines.emplace_back(message); };
        ModContext* const previousContext = g_modContext;
        g_modContext = &logContext;
        const std::string previousPath = g_shroudtopiaConfigPath;
        g_shroudtopiaConfigPath.clear();
        const auto logged = [](const char* prefix, const char* text) {
            for (const std::string& line : caveLogLines)
                if (line.find(prefix) == 0 && line.find(text) != std::string::npos)
                    return true;
            return false;
        };

        caveLogLines.clear();
        write("{ \"mods\": { \"minimap_mod\": { \"map_light\": 40 } } }");
        RefreshMinimapConfig(&config);
        Check(g_caveMapEnabled && g_caveMapSave && g_caveViewKey == VK_F7 && MinimapCaveMap::IsActive() && MinimapCave::IsMapEnabled() &&
            logged("[Minimap] config", " | cave_map=on | cave_view_key=F7 | cave_world=auto | cave_map_save=on"),
            "cave map defaults: on, F7, automatic world, saving; in the config line");

        caveLogLines.clear();
        write("{ \"mods\": { \"minimap_mod\": { \"cave_map\": false, \"cave_view_key\": \"F6\", \"cave_world\": \"My Server\", "
            "\"cave_map_save\": false } } }");
        RefreshMinimapConfig(&config);
        Check(!g_caveMapEnabled && !g_caveMapSave && g_caveViewKey == VK_F6 && !MinimapCaveMap::IsActive() && !MinimapCave::IsMapEnabled() &&
            logged("[Minimap] config", " | cave_map=off | cave_view_key=F6 | cave_world=my_server | cave_map_save=off"),
            "cave map keys from the file: off, F6, sanitised world, no saving; in the config line");

        // cave_layout (docs/cave-map.md, floor plan): full by default, near, off; unknown values are full.
        caveLogLines.clear();
        write("{ \"mods\": { \"minimap_mod\": { \"map_light\": 41 } } }");
        RefreshMinimapConfig(&config);
        Check(g_caveLayoutMode == static_cast<int>(MinimapCaveLayout::Mode::Full) &&
            logged("[Minimap] config", " | cave_map_save=on | cave_layout=full"), "cave_layout defaults to full; in the config line");
        caveLogLines.clear();
        write("{ \"mods\": { \"minimap_mod\": { \"map_light\": 41, \"cave_layout\": \" Near \" } } }");
        RefreshMinimapConfig(&config);
        Check(g_caveLayoutMode == static_cast<int>(MinimapCaveLayout::Mode::Near) && logged("[Minimap] config", " | cave_layout=near"),
            "cave_layout near (case and spaces ignored); a change alone logs the config line");
        caveLogLines.clear();
        write("{ \"mods\": { \"minimap_mod\": { \"map_light\": 41, \"cave_layout\": \"off\" } } }");
        RefreshMinimapConfig(&config);
        Check(g_caveLayoutMode == static_cast<int>(MinimapCaveLayout::Mode::Off) && logged("[Minimap] config", " | cave_layout=off"),
            "cave_layout off");
        caveLogLines.clear();
        write("{ \"mods\": { \"minimap_mod\": { \"map_light\": 41, \"cave_layout\": \"everything\" } } }");
        RefreshMinimapConfig(&config);
        Check(g_caveLayoutMode == static_cast<int>(MinimapCaveLayout::Mode::Full) &&
            logged("[Minimap] config", " | cave_layout=full (unknown value, full used)"), "an unknown cave_layout is full, and the line says so");

        // cave_levels: all by default, current; unknown values are all.
        Check(g_caveLevelsAll && logged("[Minimap] config", " | cave_levels=all"), "cave_levels defaults to all; in the config line");
        caveLogLines.clear();
        write("{ \"mods\": { \"minimap_mod\": { \"map_light\": 41, \"cave_levels\": \"current\" } } }");
        RefreshMinimapConfig(&config);
        Check(!g_caveLevelsAll && logged("[Minimap] config", " | cave_levels=current"), "cave_levels current; a change alone logs the config line");
        caveLogLines.clear();
        write("{ \"mods\": { \"minimap_mod\": { \"map_light\": 41, \"cave_levels\": \"both\" } } }");
        RefreshMinimapConfig(&config);
        Check(g_caveLevelsAll && logged("[Minimap] config", " | cave_levels=all (unknown value, all used)"), "an unknown cave_levels is all, and the line says so");

        caveLogLines.clear();
        write("{ \"mods\": { \"minimap_mod\": { \"cave_view_key\": \"F1\" } } }");
        RefreshMinimapConfig(&config);
        Check(g_caveViewKey == VK_F7 && logged("[Minimap] cave view key", "cave_view_key \"F1\" rejected") &&
            logged("[Minimap] config", " | cave_view_key=F7"), "cave_view_key F1 is rejected with one line (F7)");

        caveLogLines.clear();
        write("{ \"mods\": { \"minimap_mod\": { \"cave_detect_log\": false } } }");
        RefreshMinimapConfig(&config);
        Check(!g_caveDetectLog && !MinimapCave::IsEnabled() && MinimapCave::IsMapEnabled() && MinimapCaveMap::IsActive() &&
            logged("[Minimap] config", " | cave_detect_log=off") && logged("[Minimap] config", " | cave_map=on"),
            "cave_detect_log=false with cave_map=true: no detector lines, the detector still steps for the map");

        caveLogLines.clear();
        write("{ \"mods\": { \"minimap_mod\": { \"map_style\": \"classic\" } } }");
        RefreshMinimapConfig(&config);
        Check(!MinimapCaveMap::IsActive() && logged("[Minimap] config", " | cave_map=on (pergament only)"),
            "map_style=classic: the cave map is inactive and the config line says why");

        // The view key: Auto -> Surface -> Cave -> Auto.
        caveLogLines.clear();
        write("{ \"mods\": { \"minimap_mod\": { \"map_light\": 40 } } }");
        RefreshMinimapConfig(&config);
        MinimapCaveMap::SetViewModeForTest(MinimapCaveMap::ViewMode::Auto);
        g_caveRendererState.store(1);
        OnCaveViewKeyPressed();
        const bool surface = MinimapCaveMap::Mode() == MinimapCaveMap::ViewMode::Surface && !g_caveViewShown;
        OnCaveViewKeyPressed();
        const bool cave = MinimapCaveMap::Mode() == MinimapCaveMap::ViewMode::Cave && g_caveViewShown;
        Check(surface && cave && logged("[Minimap] cave view mode=surface", "key=F7") && logged("[Minimap] cave view mode=cave", "key=F7"),
            "the view key cycles Auto -> Surface -> Cave");

        // +/- change the cave zoom (5..9) while the cave view is shown, the surface zoom otherwise.
        const int surfaceStep = g_minimapZoomStep.load();
        g_caveZoomStep.store(MinimapCaveMap::kDefaultZoom);
        for (int i = 0; i < 5; ++i)
            ApplyMinimapZoomKeys(true, false);
        const bool caveMax = g_caveZoomStep.load() == MinimapCaveMap::kMaxZoom && g_minimapZoomStep.load() == surfaceStep;
        for (int i = 0; i < 8; ++i)
            ApplyMinimapZoomKeys(false, true);
        const bool caveMin = g_caveZoomStep.load() == MinimapCaveMap::kMinZoom && g_minimapZoomStep.load() == surfaceStep;
        Check(caveMax && caveMin && logged("[Minimap] cave zoom step=", "9") && logged("[Minimap] cave zoom step=", "5"),
            "+/- change the cave zoom 5..9 while the cave view is shown");
        OnCaveViewKeyPressed();
        Check(MinimapCaveMap::Mode() == MinimapCaveMap::ViewMode::Auto && !g_caveViewShown, "the third press returns to Auto");
        ApplyMinimapZoomKeys(false, true);
        Check(g_caveZoomStep.load() == MinimapCaveMap::kMinZoom &&
            g_minimapZoomStep.load() == ClampValue(surfaceStep - 1, MINIMAP_MIN_ZOOM, MINIMAP_MAX_ZOOM),
            "+/- change the surface zoom again once the cave view is hidden");
        g_minimapZoomStep.store(surfaceStep);
        g_caveZoomStep.store(MinimapCaveMap::kDefaultZoom);
        g_caveRendererState.store(0);

        g_modContext = previousContext;
        DeleteFileA(path);
        g_shroudtopiaConfigPath = previousPath;
        RefreshMinimapConfig(nullptr);
    }

    // Cave layout wiring (docs/cave-map.md, floor plan): ServiceCaveLayout creates the provider once,
    // registers it as the underlay, loads embervale_caves.bin from the mod folder on the provider's own
    // thread and logs one line; Unload's order (SetUnderlay(nullptr), Shutdown, delete) frees it.
    void CheckCaveLayoutService()
    {
        char temp[MAX_PATH] = {};
        GetTempPathA(MAX_PATH, temp);
        const std::string root = std::string(temp) + "emc_layout_" + std::to_string(GetCurrentProcessId());
        const std::string modDir = root + "\\minimap_mod";
        CreateDirectoryA(root.c_str(), nullptr);
        CreateDirectoryA(modDir.c_str(), nullptr);
        ModContext logContext{};
        logContext.Log = [](const char* message) { caveLogLines.emplace_back(message); };
        logContext.shroudtopia.mod_folder = root;
        ModContext* const previousContext = g_modContext;
        g_modContext = &logContext;
        const auto logged = [](const char* text) {
            for (const std::string& line : caveLogLines)
                if (line.find(text) != std::string::npos)
                    return true;
            return false;
        };
        const auto serviceUntilLine = [&]() {
            for (int i = 0; i < 400 && (g_caveLayout == nullptr || g_caveLayout->GetState() != MinimapCaveLayout::Provider::State::Ready) &&
                (g_caveLayout == nullptr || g_caveLayout->GetState() != MinimapCaveLayout::Provider::State::Failed); ++i)
            {
                ServiceCaveLayout();
                Sleep(10);
            }
            ServiceCaveLayout();                            // takes the line
        };
        const auto release = [&]() {
            MinimapCaveMap::SetUnderlay(nullptr);
            const bool done = g_caveLayout == nullptr || g_caveLayout->Shutdown(5000);
            delete g_caveLayout;
            g_caveLayout = nullptr;
            return done;
        };
        release();
        g_caveLayoutMode.store(static_cast<int>(MinimapCaveLayout::Mode::Off));
        caveLogLines.clear();
        ServiceCaveLayout();
        Check(g_caveLayout != nullptr && g_caveLayout->GetState() == MinimapCaveLayout::Provider::State::Idle &&
            std::strcmp(g_caveLayout->Status(), "off") == 0 && caveLogLines.empty(), "cave_layout off: the provider exists but loads nothing");

        g_caveLayoutMode.store(static_cast<int>(MinimapCaveLayout::Mode::Full));
        serviceUntilLine();
        Check(g_caveLayout->GetState() == MinimapCaveLayout::Provider::State::Failed &&
            logged("[Minimap] cave layout unavailable | reason=missing (embervale_caves.bin) | mode=full | the cave view shows the trail only") &&
            std::strcmp(g_caveLayout->Status(), "unavailable") == 0, "no embervale_caves.bin: one unavailable line, status unavailable");
        const std::size_t lines = caveLogLines.size();
        ServiceCaveLayout();
        Check(caveLogLines.size() == lines, "the unavailable line is logged once");
        Check(release(), "the provider is freed after its loader ended");

        const bool copied = CopyFileA("assets\\embervale_caves.bin", (modDir + "\\embervale_caves.bin").c_str(), FALSE) != 0;
        Check(copied, "copied assets\\embervale_caves.bin to a temporary mod folder");
        caveLogLines.clear();
        serviceUntilLine();
        Check(g_caveLayout != nullptr && g_caveLayout->GetState() == MinimapCaveLayout::Provider::State::Ready &&
            logged("[Minimap] cave layout ready | mode=full | file=embervale_caves.bin (14.8 MB, 38897 chunks, 10288769 floor cells) | "
                "build=27093864 data=1317040 | load=") && std::strcmp(g_caveLayout->Status(), "full") == 0 && g_caveLayout->Changed(),
            "the mod folder's embervale_caves.bin is loaded in the background: one ready line, status full, Changed once");
        Check(!g_caveLayout->Changed(), "Changed is reported once");
        g_caveLayoutMode.store(static_cast<int>(MinimapCaveLayout::Mode::Near));
        ServiceCaveLayout();
        Check(std::strcmp(g_caveLayout->Status(), "near") == 0 && g_caveLayout->Changed(), "a mode change reaches the provider and asks for a rebuild");
        Check(release(), "Unload order: the loaded provider is freed");
        g_caveLayoutMode.store(static_cast<int>(MinimapCaveLayout::Mode::Full));

        DeleteFileA((modDir + "\\embervale_caves.bin").c_str());
        RemoveDirectoryA(modDir.c_str());
        RemoveDirectoryA(root.c_str());
        g_modContext = previousContext;
    }

    // cave_world_profiles: off, a server is "online" as in 1.0.0 and one line per session counts the
    // altars; on, the trail gets its key from cave_worlds (cave_worlds_test).
    void CheckCaveWorldKey()
    {
        static std::vector<std::string> lines;
        ModContext config{};
        config.Log = [](const char* message) { lines.emplace_back(message); };
        ModContext* const previousContext = g_modContext;
        g_modContext = &config;
        const std::filesystem::path folder = std::filesystem::temp_directory_path() / ("cave_worlds_" + std::to_string(GetCurrentProcessId()));
        std::filesystem::remove_all(folder);
        MinimapCaveMap::SetStorageDirectory(folder.wstring());
        std::string tail = "[online] Added peer 0(1) (12345)\n[Session] finished transition from 'Lobby' to 'Client_Online' (current='Client_Online')!\n";
        // One session of 195 s, a poll per second. drawn(now): the map is drawn, so the altars are read.
        std::size_t linesBeforeEnd = 0;
        MinimapAltars::Snapshot altars;
        const auto session = [&](bool profiles, const auto& drawn) {
            g_caveWorldProfiles.store(profiles);
            lines.clear();
            int polls = 0;
            for (DWORD now = 5000; now <= 200000; now += 1000)
            {
                if (drawn(now))
                {
                    altars.tick = now;
                    MinimapAltars::PublishForTest(&altars);
                }
                ServiceCaveWorldKey(tail, now);
                polls += MinimapCaveMap::HasWorldKey() ? 1 : 0;
            }
            linesBeforeEnd = lines.size();
            ClearLiveMarkers();
            return polls;
        };
        const auto never = [](DWORD) { return false; };
        const auto always = [](DWORD) { return true; };
        ClearLiveMarkers();
        const auto count = [&](const char* text) {
            return std::count_if(lines.begin(), lines.end(), [&](const std::string& line) { return line.find(text) != std::string::npos; });
        };
        const char* const unread = "[Minimap] cave worlds | profiles=off | flame altars seen=not read";
        Check(session(false, never) == 196 && lines.size() == 1 && linesBeforeEnd == 0 && count(unread) == 1 && !std::filesystem::exists(folder),
            "cave_world_profiles off: the key at the first poll, no file; altars that were never read are no zero, one line at the session end");
        altars.valid = true;
        Check(session(false, always) == 196 && lines.size() == 1 && linesBeforeEnd == 1 && count("flame altars seen=0") == 1, "a list without altars is a real zero");
        altars.zones.resize(3);
        for (std::size_t i = 0; i < altars.zones.size(); ++i)
            altars.zones[i].x = 100.0f * static_cast<float>(i + 1);
        Check(session(false, [](DWORD now) { return now <= 40000 || now >= 90000; }) == 196 && lines.size() == 1 && linesBeforeEnd == 1 &&
            count("flame altars seen=3") == 1, "the map hidden after 60 s: the altars are counted when it is drawn again");
        Check(session(false, [](DWORD now) { return now <= 40000; }) == 196 && lines.size() == 1 && count(unread) == 1,
            "and not at all when it stays hidden");
        MinimapAltars::PublishForTest(nullptr);
        Check(session(true, never) == 136 && lines.size() == 1 && count("profile=online-1 | reason=new, no altars yet") == 1 && count("12345") == 0,
            "cave_world_profiles on: a server without altars gets its profile after 60 s, the id is not in the log");
        Check(session(true, never) == 196 && count("profile=online-1 | reason=known server") == 1, "and is known at once in the next session");
        // another server: its altars were read at the start, then the map was hidden
        tail.replace(tail.find("12345"), 5, "67890");
        session(true, [](DWORD now) { return now <= 10000; });
        Check(count("profile=online-2 | reason=new, other altars | altars=3") == 1, "altars read earlier in the session still tell the world");
        MinimapAltars::PublishForTest(nullptr);
        g_caveWorldProfiles.store(false);
        MinimapCaveMap::Shutdown(1000);
        std::filesystem::remove_all(folder);
        g_modContext = previousContext;
    }

    // A device for the Pergament renderer that draws nothing: its memory is plain memory, every other
    // object only a number.
    namespace FakeVulkan
    {
        void* NewHandle()
        {
            static std::uintptr_t next = 0x1000;
            return reinterpret_cast<void*>(++next);
        }
        std::vector<std::unique_ptr<std::uint8_t[]>> memory;
        std::map<void*, std::uint64_t> bufferSizes;
        std::int32_t __fastcall Create(void*, const void*, const void*, void** out) { *out = NewHandle(); return 0; }
        std::int32_t __fastcall CreateBuffer(void*, const MinimapVk::VkBufferCreateInfo* info, const void*, void** out)
        {
            *out = NewHandle();
            bufferSizes[*out] = info->size;
            return 0;
        }
        std::int32_t __fastcall CreatePipelines(void*, void*, std::uint32_t, const void*, const void*, void** out) { *out = NewHandle(); return 0; }
        std::int32_t __fastcall AllocateSets(void*, const MinimapVk::VkDescriptorSetAllocateInfo* info, void** out)
        {
            for (std::uint32_t i = 0; i < info->descriptorSetCount; ++i)
                out[i] = NewHandle();
            return 0;
        }
        void __fastcall BufferRequirements(void*, void* buffer, MinimapVk::VkMemoryRequirements* out)
        {
            *out = {};
            out->size = bufferSizes[buffer];
            out->alignment = 16;
            out->memoryTypeBits = 1;
        }
        void __fastcall ImageRequirements(void*, void*, MinimapVk::VkMemoryRequirements* out)
        {
            *out = {};
            out->size = out->alignment = 16;
            out->memoryTypeBits = 1;
        }
        std::int32_t __fastcall Allocate(void*, const MinimapVk::VkMemoryAllocateInfo* info, const void*, void** out)
        {
            memory.push_back(std::make_unique<std::uint8_t[]>(static_cast<std::size_t>(info->allocationSize)));
            *out = memory.back().get();
            return 0;
        }
        std::int32_t __fastcall Map(void*, void* block, std::uint64_t offset, std::uint64_t, std::uint32_t, void** out)
        {
            *out = static_cast<std::uint8_t*>(block) + offset;
            return 0;
        }
        std::int64_t __fastcall Nothing() { return 0; }
        void* __fastcall Get(void*, const char* name)
        {
            const std::string fn = name;
            if (fn == "vkCreateBuffer") return reinterpret_cast<void*>(&CreateBuffer);
            if (fn == "vkCreateGraphicsPipelines") return reinterpret_cast<void*>(&CreatePipelines);
            if (fn.rfind("vkCreate", 0) == 0) return reinterpret_cast<void*>(&Create);
            if (fn == "vkAllocateDescriptorSets") return reinterpret_cast<void*>(&AllocateSets);
            if (fn == "vkAllocateMemory") return reinterpret_cast<void*>(&Allocate);
            if (fn == "vkGetBufferMemoryRequirements") return reinterpret_cast<void*>(&BufferRequirements);
            if (fn == "vkGetImageMemoryRequirements") return reinterpret_cast<void*>(&ImageRequirements);
            if (fn == "vkMapMemory") return reinterpret_cast<void*>(&Map);
            return reinterpret_cast<void*>(&Nothing);
        }
    }

    // The cave view is on, but this session has no raster yet: an empty dark disc, never the surface map.
    // Also with a renderer that was made while a raster was there already.
    void CheckCaveDiscWithoutRaster()
    {
        const auto quiet = [](const char*) {};
        MinimapCaveMap::Config cave;
        cave.save = false;
        cave.pergament = true;
        MinimapCaveMap::SetConfig(cave);
        MinimapCaveMap::UpdateContext context;
        context.renderer = "cave";
        std::uint32_t tick = 1000;
        const auto walk = [&](bool levels) {
            context.levels = levels;
            for (int i = 0; i < 80; ++i, tick += 100)
            {
                MinimapCave::Sample sample;
                sample.x = 1000.0f + static_cast<float>(i % 2);
                sample.y = 500.0f;
                sample.z = 1000.0f;
                sample.tick = tick;
                sample.state = MinimapCave::State::Underground;
                sample.depth = 30.0f;
                sample.ground = 530.0f;
                sample.flags = MinimapCave::SampleFresh;
                MinimapCaveMap::InjectForTest(&sample, 1);
                MinimapCaveMap::Update(tick, context, quiet);
            }
        };
        const auto nextSession = [&] {
            MinimapCaveMap::ResetSession(0, quiet);
            MinimapCaveMap::SetViewModeForTest(MinimapCaveMap::ViewMode::Cave);
            MinimapCaveMap::Update(tick += 500, context, quiet);
        };

        const std::vector<std::uint8_t> map(64 * 64 * 4, 200);
        MinimapGpu::StaticData data;
        data.mapRgba = map.data();
        data.mapSize = 64;
        MinimapGpu::TargetInfo target;
        target.device = target.renderPass = reinterpret_cast<void*>(0x1);
        target.width = 1920;
        target.height = 1080;
        target.imageCount = 2;
        MinimapGpu::DeviceApi api;
        Check(MinimapGpu::LoadDeviceApi(api, target.device, &FakeVulkan::Get), "a renderer on a device that draws nothing");
        g_playerPosition = {};
        g_playerPosition.valid = true;
        g_playerPosition.lastUpdateTick = DisplayTick();
        const auto make = [&](VulkanMinimapRenderer& renderer, bool levels) {
            renderer.width = target.width;
            renderer.height = target.height;
            renderer.pergament = std::make_unique<MinimapGpu::Renderer>();
            MinimapGpu::Renderer::SetCaveFailForTest(levels ? MinimapGpu::Renderer::kCaveFailOff : MinimapGpu::Renderer::kCaveFailLevels);
            renderer.pergamentReady = renderer.pergament->Create(api, target, data, quiet);
            MinimapGpu::Renderer::SetCaveFailForTest(MinimapGpu::Renderer::kCaveFailOff);
            return renderer.pergamentReady && renderer.pergament->HasCave() && renderer.pergament->HasCaveLevels() == levels;
        };
        const auto drawsCave = [&](VulkanMinimapRenderer& renderer) {
            void* const commands = reinterpret_cast<void*>(0x2);
            return RecordPergamentUploadsLocked(renderer, commands, 0) && DrawMinimapWidgetPergament(renderer, commands, 0) &&
                renderer.pergament->LastCaveDrawn();
        };

        MinimapCaveMap::ResetSession(0, quiet);
        MinimapCaveMap::SetViewModeForTest(MinimapCaveMap::ViewMode::Cave);
        walk(true);
        {
            VulkanMinimapRenderer renderer;
            Check(make(renderer, true) && drawsCave(renderer) && renderer.caveLevels, "a renderer made while a raster is there draws all levels");
            nextSession();
            Check(drawsCave(renderer), "and in the next session an empty dark disc before the first raster");
            walk(false);
            Check(drawsCave(renderer) && !renderer.caveLevels, "the current level only");
            nextSession();
            Check(drawsCave(renderer), "an empty disc after that too");
            renderer.pergament->Destroy();
        }
        walk(true);
        {
            VulkanMinimapRenderer renderer;
            Check(make(renderer, false) && drawsCave(renderer), "a renderer that cannot draw the levels: an empty disc until the raster of the current level comes");
            renderer.pergament->Destroy();
        }
        g_playerPosition = {};
        g_caveViewShown.store(false);
        MinimapCaveMap::ResetSession(0, quiet);
        MinimapCaveMap::Shutdown(1000);
        FakeVulkan::memory.clear();
    }

    // shroudtopia.json with the block and the own loader's flat settings.json give the same settings.
    // The config line lists every one of them; only the names of the sources differ.
    void CheckFlatSettings()
    {
        static std::vector<std::string> lines;
        const std::string settings = "{ \"position\": \"top-right\", \"toggle_key\": \"insert\", \"render_camera_fallback\": false, \"debug_logging\": true, "
            "\"map_sample_step\": 3, \"max_icons\": 77, \"show_other_players\": false, \"show_pings\": false, \"show_waypoints\": false, "
            "\"show_death_markers\": false, \"show_world_markers\": false, \"map_light\": 12, \"icon_style\": \"world-map\", \"heading_smoothing_ms\": 99, "
            "\"map_style\": \"classic\", \"flame_level\": 6, \"allow_static_poi_fallback\": true, \"show_hint_markers\": false, \"animate_fog\": false, "
            "\"minimap_size\": 130, \"hdr_white_nits\": 300, \"legacy_render_hooks\": true, \"show_pin_highlight\": false, \"pin_rim_clamp\": false, "
            "\"pin_rim_ticks\": 7, \"show_altar_zones\": false, \"altar_zone_fallback\": 80, \"live_hooks\": false, \"debug_reveal_map\": true, "
            "\"cave_detect_log\": false, \"cave_map\": false, \"cave_view_key\": \"home\", \"cave_world\": \"test-1\", \"cave_map_save\": false, "
            "\"cave_layout\": \"near\", \"cave_levels\": \"current\", \"cave_trace\": true, \"cave_world_profiles\": true, \"loot_menu_key\": \"F7\" }";
        char folder[MAX_PATH] = {}, path[MAX_PATH] = {};
        if (GetTempPathA(MAX_PATH, folder) == 0 || GetTempFileNameA(folder, "emc", 0, path) == 0)
            Check(false, "temporary config file");
        ModContext config{};
        config.shroudtopia.config_file = path;
        config.Log = [](const char* message) { lines.emplace_back(message); };
        ModContext* const previousContext = g_modContext;
        const std::string previousPath = g_shroudtopiaConfigPath;
        g_modContext = &config;
        g_shroudtopiaConfigPath.clear();
        static EslHost host{};
        const auto read = [&](const std::string& text, bool ownLoader) {
            std::ofstream(path, std::ios::binary | std::ios::trunc) << text;
            lines.clear();
            EslShim::GetState().host = ownLoader ? &host : nullptr;
            RefreshMinimapConfig(&config, true);
            EslShim::GetState().host = nullptr;
            std::string line = lines.empty() ? "" : lines.back();
            for (const char* source : { "=shroudtopia.json", "=settings.json" })
                for (std::size_t at = line.find(source); at != std::string::npos; at = line.find(source, at))
                    line.replace(at, std::strlen(source), "=file");
            return line;
        };
        const std::string block = read("{ \"active\": true, \"mods\": { \"other\": { \"map_light\": 1 }, \"minimap_mod\": " + settings + " } }", false);
        const std::string flat = read(settings, true);
        const std::string withBom = read("\xEF\xBB\xBF" + settings, true);
        std::string withoutOld = settings;
        withoutOld.erase(withoutOld.find(", \"loot_menu_key\": \"F7\""), std::strlen(", \"loot_menu_key\": \"F7\""));
        const std::string clean = read(withoutOld, true);
        const std::string defaults = read("{}", true);
        std::remove(path);
        const std::string missing = [&]() {
            lines.clear();
            EslShim::GetState().host = &host;
            RefreshMinimapConfig(&config, true);
            EslShim::GetState().host = nullptr;
            return lines.empty() ? std::string() : lines.back();
        }();
        std::cout << flat << '\n';
        Check(flat.find("[Minimap] config | position=top-right") == 0 && flat.find("position_source=file") != std::string::npos &&
            flat.find("cave_layout=near") != std::string::npos &&
            flat.find("cave_levels=current | cave_trace=on | cave_world_profiles=on") != std::string::npos && block == flat && withBom == flat, "shroudtopia.json and the flat settings.json give the same settings");
        Check(clean == flat, "without the old loot_menu_key the settings are the same");
        Check(!defaults.empty() && defaults != flat && missing == defaults && defaults.find("position_source=default") != std::string::npos,
            "an empty and a missing settings.json give the defaults");
        g_shroudtopiaConfigPath = previousPath;
        g_modContext = nullptr;
        RefreshMinimapConfig(nullptr);                                            // back to the defaults
        g_modContext = previousContext;
    }

    void CheckKeyNames()
    {
        const std::pair<const char*, std::uint32_t> names[] = { { "F1", VK_F1 }, { " f7 ", VK_F7 }, { "F24", VK_F24 }, { "F0", 0 }, { "F25", 0 },
            { "F1x", 0 }, { "Numpad *", 0 }, { "Numpad_Multiply", VK_MULTIPLY }, { "star", VK_MULTIPLY }, { "Page Up", VK_PRIOR }, { "pgdn", VK_NEXT },
            { "Ins", VK_INSERT }, { "delete", VK_DELETE }, { "Home", VK_HOME }, { "End", VK_END }, { "Backspace", VK_BACK }, { "nonsense", 0 }, { "", 0 } };
        bool ok = KeyNames::Parse(nullptr) == 0;
        for (const auto& name : names)
            ok = ok && KeyNames::Parse(name.first) == name.second;
        Check(ok, "key names: F1..F24, the named keys with their short forms, anything else is unknown");
    }

    // The key loot_menu_key of 1.0.0 may still be in a config: it changes nothing and no line names it.
    void CheckOldMenuKey()
    {
        static std::string oldKey;
        static std::vector<std::string> lines;
        ModContext config{};
        config.Log = [](const char* message) { lines.emplace_back(message); };
        config.config.GetString = [](const char*, const char* key, std::string fallback) {
            return !oldKey.empty() && std::strcmp(key, "loot_menu_key") == 0 ? oldKey : fallback;
        };
        ModContext* const previousContext = g_modContext;
        g_modContext = &config;
        RefreshMinimapConfig(&config, true);
        const std::vector<std::string> without = lines;
        bool same = !without.empty();
        for (const char* value : { "F9", "F7", "F10", "nonsense" })
        {
            oldKey = value;
            lines.clear();
            RefreshMinimapConfig(&config, true);
            same = same && lines == without && g_minimapToggleKey == VK_F10 && g_caveViewKey == VK_F7;
        }
        g_modContext = previousContext;
        Check(same, "an old loot_menu_key (F9, F7, F10, unknown) changes no key and no config line");
    }

    struct Pixel { float r = 0, g = 0, b = 0; } pixels[320][512];
    int clears = 0;
    void Raster(void*, std::uint32_t, const VkClearAttachment* a, std::uint32_t count, const VkClearRect* rects)
    {
        ++clears;
        for (std::uint32_t i = 0; i < count; ++i)
            for (std::uint32_t dy = 0; dy < rects[i].rect.extent.height; ++dy)
                for (std::uint32_t dx = 0; dx < rects[i].rect.extent.width; ++dx)
                {
                    int x = rects[i].rect.offset.x + dx, y = rects[i].rect.offset.y + dy;
                    if (x < 0 || x >= 512 || y < 0 || y >= 320) std::exit(3);
                    pixels[y][x] = { a->clearValue.color.float32[0], a->clearValue.color.float32[1], a->clearValue.color.float32[2] };
                }
    }
    void WritePreview(const char* path)
    {
        BITMAPFILEHEADER h{}; BITMAPINFOHEADER info{};
        h.bfType = 0x4D42; h.bfOffBits = sizeof(h) + sizeof(info); h.bfSize = h.bfOffBits + sizeof(pixels) / sizeof(Pixel) * 4;
        info.biSize = sizeof(info); info.biWidth = 512; info.biHeight = -320;
        info.biPlanes = 1; info.biBitCount = 32; info.biCompression = BI_RGB;
        std::ofstream out(path, std::ios::binary);
        out.write(reinterpret_cast<const char*>(&h), sizeof(h)); out.write(reinterpret_cast<const char*>(&info), sizeof(info));
        for (const auto& row : pixels) for (const auto& p : row)
        {
            const std::uint8_t color[] = { static_cast<std::uint8_t>(p.b * 255), static_cast<std::uint8_t>(p.g * 255), static_cast<std::uint8_t>(p.r * 255), 255 };
            out.write(reinterpret_cast<const char*>(color), 4);
        }
        Check(out.good(), "CPU preview written");
    }
    void CheckDeaths(VulkanMinimapRenderer& renderer)
    {
        const DWORD now = GetTickCount();
        g_debugRevealMap = true; // the fog gate is checked in CheckPergamentMarkers
        const auto main = Marker(Category::Main, 1200, 1000, 0x5104E8D1);
        Publish({ main, Marker(Category::Death, 1020, 1000, TOMBSTONE), Marker(Category::Death, 1000, 1040, TOMBSTONE) }, now);
        g_deathMarkerLayoutSupported = g_worldMapLayoutSupported = true;
        Check(CopyDeathMarkers(now).size() == 2, "multiple tombstones reach the death layer");
        Check(CopyWorldMapMarkers(now).size() == 1, "tombstones stay out of the POI list");
        Check(CopyDeathMarkers(now + 2001).empty(), "interrupted tombstone feed expires");
        Publish({ main, Marker(Category::Death, 1050, 1000, TOMBSTONE), Marker(Category::Death, 1000, 1040, TOMBSTONE) }, now);
        Check(CopyDeathMarkers(now)[0].x == Fixed(1050), "tombstone positions update from each snapshot");
        g_showDeathMarkers = false;
        Check(CopyDeathMarkers(now).empty(), "death visibility toggle hides existing tombstones");
        g_showDeathMarkers = true;
        Check(CopyDeathMarkers(now).size() == 2, "death visibility toggle restores the current snapshot");

        // Exercise the real draw path: ordinary POI limits and visibility cannot
        // suppress deaths; even coincident tombstones remain separate records.
        Publish({ main, Marker(Category::Death, 1050, 1000, TOMBSTONE), Marker(Category::Death, 1050, 1000, TOMBSTONE) }, GetTickCount());
        g_showWorldMarkers = false; g_minimapMaxDrawnPoints = 8;
        std::memset(pixels, 0, sizeof(pixels)); clears = 0;
        DrawLiveMarkers(renderer, nullptr, {}, 1000, 1000, 1, 0, 160, 160, 130);
        Check(clears == 4 && pixels[155][210].r > 0.9f, "death layer renders skulls independently of POI visibility, limits and deduplication");
        Check(pixels[159][207].r < 0.1f, "skull fallback keeps dark eye sockets");
        g_showDeathMarkers = false; clears = 0;
        DrawLiveMarkers(renderer, nullptr, {}, 1000, 1000, 1, 0, 160, 160, 130);
        Check(clears == 0, "disabled death layer issues no draw commands");
        g_showDeathMarkers = true; g_showWorldMarkers = true;
        g_minimapMaxDrawnPoints = MINIMAP_DEFAULT_MAX_DRAWN_POINTS;
        Publish({ Marker(Category::Death, 9000, 1000, TOMBSTONE) }, GetTickCount());
        for (float heading : {0.0f, 1.5707963f, 3.1415926f, 4.7123889f})
        {
            for (float zoom : {0.5f, 12.0f})
            {
                std::memset(pixels, 0, sizeof(pixels)); clears = 0;
                DrawLiveMarkers(renderer, nullptr, {}, 1000, 1000, zoom, heading, 160, 160, 130);
                bool outside = false;
                for (int y=0; y<320; ++y) for (int x=0; x<512; ++x)
                    if ((x-160)*(x-160)+(y-160)*(y-160)>130*130 && pixels[y][x].r != 0) outside=true;
                Check(clears == 2 && !outside, "distant skull remains inside the rim through rotation and zoom");
            }
        }
        Publish({ main }, now);
        Check(CopyDeathMarkers(now).empty() && CopyWorldMapMarkers(now).size() == 1, "recovering the final tombstone removes its marker");
        Publish({ main, Marker(Category::Death, 1000, 1040, TOMBSTONE) }, now);
        g_deathMarkerLayoutSupported = false;
        Check(CopyDeathMarkers(now).empty() && CopyWorldMapMarkers(now).size() == 1,
            "unsupported death layout leaves the POI feed working");
        g_debugRevealMap = false;
        g_deathMarkerLayoutSupported = true;
        Publish({}, now, false);
    }

    void CheckPergamentMarkers()
    {
        const DWORD now = GetTickCount();
        Publish({ Marker(Category::Main, 1000, 1000, 0x5104E8D1), Marker(Category::Custom, 1100, 1000, 0x5104E8D1),
            Marker(Category::Death, 1200, 1000, TOMBSTONE), Marker(Category::Extra, 1300, 1000, 0x4ECE72CC, 1),
            Marker(Category::Main, 1400, 1000, WORLD_MAP_START_FLAME) }, now);
        g_worldMapLayoutSupported = g_deathMarkerLayoutSupported = true;
        g_liveMarkerLayoutSupported = false;
        std::vector<MinimapGpu::MarkerInput> markers;
        AppendPergamentWorldMapMarkers(markers, now);
        const auto kindAt = [&](std::size_t i) { return markers[i].kind; };
        Check(markers.size() == 5 && kindAt(0) == MinimapGpu::MarkerKind::MapMarker && kindAt(1) == MinimapGpu::MarkerKind::CustomPin &&
            kindAt(2) == MinimapGpu::MarkerKind::Death && kindAt(3) == MinimapGpu::MarkerKind::BigDungeon &&
            kindAt(4) == MinimapGpu::MarkerKind::MapMarker, "Pergament maps every world-map category to its sprite kind");
        Check(markers[3].visibility == 1 && markers[0].x == 1000.0f && markers[4].key == WORLD_MAP_START_FLAME,
            "visibility, position and key are carried over (the start flame is not a ping)");
        Check(markers[1].markerFlags == (MinimapGpu::MarkerNoCap | MinimapGpu::MarkerRimClamp) && markers[0].markerFlags == 0 &&
            markers[2].markerFlags == 0 && markers[3].markerFlags == 0 && markers[4].markerFlags == 0,
            "custom pins are uncapped rim-tick candidates; other kinds keep no flags");
        g_pinRimTicks = 0; markers.clear(); AppendPergamentWorldMapMarkers(markers, now);
        Check(markers.size() == 5 && markers[1].markerFlags == MinimapGpu::MarkerNoCap, "pin_rim_ticks=0 keeps custom pins uncapped without rim ticks");
        g_pinRimTicks = 3; g_pinRimClamp = false; markers.clear(); AppendPergamentWorldMapMarkers(markers, now);
        Check(markers.size() == 5 && markers[1].markerFlags == MinimapGpu::MarkerNoCap, "pin_rim_clamp=false disables custom-pin rim ticks");
        g_pinRimClamp = true;
        g_showPings = false; markers.clear(); AppendPergamentWorldMapMarkers(markers, now);
        Check(markers.size() == 5, "show_pings=false does not hide the start flame");
        g_showPings = true;
        g_showWorldMarkers = false; markers.clear(); AppendPergamentWorldMapMarkers(markers, now);
        Check(markers.size() == 1 && markers[0].kind == MinimapGpu::MarkerKind::Death, "hidden world markers keep the death layer");
        g_showWorldMarkers = true; g_showDeathMarkers = false; markers.clear(); AppendPergamentWorldMapMarkers(markers, now);
        Check(markers.size() == 4, "hidden death markers keep the world layer");
        g_showDeathMarkers = true; markers.clear(); AppendPergamentWorldMapMarkers(markers, now + 2001);
        Check(markers.empty(), "stale world-map snapshot draws no POIs (no static fallback)");
        g_worldMapSnapshotSource = &CopyWorldMapSnapshotFromModule; markers.clear(); AppendPergamentWorldMapMarkers(markers, now);
        Check(markers.empty() && CopyWorldMapMarkers(now).empty(), "module without a decoded layout yields no POIs");
        g_worldMapSnapshotSource = &FakeSnapshotSource;

        // Fog gate: while the fog feed is down everything counts as unexplored, so discovered
        // map markers (Visible, Completed) stay hidden, also big dungeons (the Extra list). Hints
        // point into unexplored land and stay, as do custom pins and tombstones.
        // debug_reveal_map lifts the gate (used by the checks above).
        Publish({ Marker(Category::Main, 1000, 1000, 0x5104E8D1), Marker(Category::Custom, 1100, 1000, 0x5104E8D1),
            Marker(Category::Death, 1200, 1000, TOMBSTONE), Marker(Category::Extra, 1300, 1000, 0x4ECE72CC, 1),
            Marker(Category::Main, 1400, 1000, WORLD_MAP_START_FLAME), Marker(Category::Main, 1500, 1000, 0x5104E8D1, 1),
            Marker(Category::Main, 1600, 1000, 0x5104E8D1, 3), Marker(Category::Extra, 1700, 1000, 0x4ECE72CC, 2),
            Marker(Category::Extra, 1800, 1000, 0x4ECE72CC, 3) }, now);
        g_debugRevealMap = false; markers.clear(); AppendPergamentWorldMapMarkers(markers, now);
        Check(!MinimapFog::IsLive() && markers.size() == 4 && kindAt(0) == MinimapGpu::MarkerKind::CustomPin &&
            kindAt(1) == MinimapGpu::MarkerKind::Death && kindAt(2) == MinimapGpu::MarkerKind::BigDungeon &&
            markers[2].visibility == 1 && kindAt(3) == MinimapGpu::MarkerKind::MapMarker && markers[3].visibility == 1,
            "Pergament hides discovered map markers (also big dungeons and the start flame) under fog, keeps hints, pins and tombstones");
        Check(CopyWorldMapMarkers(now).size() == 3, "classic feed hides discovered map markers under fog and keeps hints");
        g_showHintMarkers = false;
        Check(CopyWorldMapMarkers(now).size() == 1, "show_hint_markers=false still drops hints that pass the fog gate");
        g_showHintMarkers = true;
        g_debugRevealMap = true; markers.clear(); AppendPergamentWorldMapMarkers(markers, now);
        Check(markers.size() == 9 && CopyWorldMapMarkers(now).size() == 8, "debug_reveal_map lifts the fog gate");
        Publish({}, now, false);

        Check(ComputePergamentRadius(1920, 1080) == 125, "1080p disc radius is the 125 px design size");
        g_minimapSizePercent = 160;
        Check(ComputePergamentRadius(1920, 1080) == 200, "minimap_size scales the disc");
        g_minimapSizePercent = 100;
        Check(ComputePergamentRadius(3840, 2160) == 240 && ComputePergamentRadius(800, 600) == 80, "disc radius is clamped to 80..240 px");
        Check(!MinimapFog::IsLive() && !IsWorldPointRevealedByFogOfWar(3746, 1430), "classic fog test is unexplored while the fog feed is down");
    }

    // The frame counters and the 15 s lines.
    std::string lastLogLines[2];
    void CheckFrameDiagnostics()
    {
        FramePacing pacing;
        bool ok = StepFramePacing(pacing, 5000, 100000).interval == 0;            // first present: no interval yet
        std::int64_t t = 5000;
        for (int i = 0; i < 20; ++i)
        {
            const FramePacingStep step = StepFramePacing(pacing, t += 1000, 100000);
            ok = ok && step.interval == 1000 && !step.isLong;
        }
        ok = ok && !StepFramePacing(pacing, t += 2000, 100000).isLong;            // exactly twice is not long
        const FramePacingStep hitch = StepFramePacing(pacing, t += 3000, 100000);
        ok = ok && hitch.isLong && hitch.interval == 3000;
        ok = ok && StepFramePacing(pacing, t += 100001, 100000).interval == 0;    // a pause above one second restarts
        const FramePacingStep after = StepFramePacing(pacing, t += 1000, 100000);
        ok = ok && after.interval == 1000 && !after.isLong;
        Check(ok, "a frame longer than twice the running average is long; pauses are not frames");

        CountMapFrame(kMapDrawn);
        NotePresentFrame();                                                       // starts the clock, no interval yet
        Sleep(1);
        CountMapFrame(kMapDrawn);
        NotePresentFrame();
        Sleep(1);
        CountMapFrame(kMapBusy);
        NotePresentFrame();
        Check(g_mapFrames[kMapDrawn].load() == 2 && g_mapFrames[kMapBusy].load() == 1 &&
            g_timingSlots[kTimingFrameMapOn].calls.load() == 1 && g_timingSlots[kTimingFrameMapOff].calls.load() == 1,
            "frames are counted by result, frame times by whether the minimap was drawn");
        ModContext context{};
        context.Log = [](const char* message) { lastLogLines[0] = lastLogLines[1]; lastLogLines[1] = message; };
        ModContext* const previous = g_modContext;
        g_modContext = &context;
        LogHookTimingIfDue(5000 + 2 * HOOK_TIMING_WINDOW_MS);
        g_modContext = previous;
        Check(lastLogLines[0].find("[Minimap] hook timing | window_s=15.0 | camera=") == 0 &&
            lastLogLines[0].find(" | config=0/0.00ms/0us") != std::string::npos,
            "the hook timing line ends with the config poll");
        Check(lastLogLines[1].find("[Minimap] minimap frames | window_s=15.0 | present_us=0/0 | frame_ms map_on=1/") == 0 &&
            lastLogLines[1].find(" | drawn=2 | hidden=0 | cursor=0 | background=0 | no_player=0 | busy=1 | not_ready=0 | stopped=0 | error=0") != std::string::npos,
            "the minimap frames line lists frame times and why frames had no minimap");
        Check(g_mapFrames[kMapDrawn].load() == 0 && g_mapFrames[kMapBusy].load() == 0 && g_timingSlots[kTimingFrameMapOn].calls.load() == 0,
            "the frame counters restart with the window");
        g_framePacing = {};
    }

    // Config rounding, hook timing and the fail-closed feeds.
    void CheckPinsAltarsIntegration()
    {
        Check(ParseAltarZoneFallback("0") == 0 && ParseAltarZoneFallback("40") == 40 && ParseAltarZoneFallback("100") == 120 &&
            ParseAltarZoneFallback("19") == 0 && ParseAltarZoneFallback("20") == 40 && ParseAltarZoneFallback("999") == 160 &&
            ParseAltarZoneFallback("-40") == 0 && ParseAltarZoneFallback("abc") == 0, "altar_zone_fallback rounds to 0/40/80/120/160");

        ResetHookTimingSlots();
        g_hookTimingEnabled = false;
        { ScopedTiming timing(kTimingMarks); }
        Check(g_timingSlots[kTimingMarks].calls.load() == 0, "hook timing measures nothing while debug_logging is off");
        g_hookTimingEnabled = true;
        { ScopedTiming timing(kTimingMarks); Sleep(2); }
        { ScopedTiming timing(kTimingMarks); }
        Check(g_timingSlots[kTimingMarks].calls.load() == 2 && g_timingSlots[kTimingMarks].total.load() >= g_timingSlots[kTimingMarks].max.load() &&
            g_timingSlots[kTimingMarks].max.load() > 0, "hook timing counts calls, total and max per slot");
        g_hookTimingWindowStart = 0;
        LogHookTimingIfDue(5000);
        Check(g_timingSlots[kTimingMarks].calls.load() == 0 && g_hookTimingWindowStart == 5000, "a new timing window starts with empty slots");
        { ScopedTiming timing(kTimingCamera); }
        LogHookTimingIfDue(5000 + HOOK_TIMING_WINDOW_MS);
        Check(g_timingSlots[kTimingCamera].calls.load() == 0 && g_hookTimingWindowStart == 5000 + HOOK_TIMING_WINDOW_MS,
            "the 15 s timing line resets the slots");
        { ScopedTiming timing(kTimingFogTick); timing.Cancel(); }
        Check(g_timingSlots[kTimingFogTick].calls.load() == 0, "a cancelled scope is not counted");
        CheckFrameDiagnostics();
        g_hookTimingEnabled = false;
        LogHookTimingIfDue(90000);
        Check(g_hookTimingWindowStart == 0, "turning debug_logging off closes the timing window");
        CountMapFrame(kMapBusy);
        NotePresentFrame();
        Check(g_mapFrames[kMapBusy].load() == 0 && g_framePacing.last == 0, "the frame counters do nothing while debug_logging is off");

        // Without a decoded layout (no game here) both feeds stay off and publish nothing.
        MinimapWaypoint::SetEnabled(true);
        MinimapAltars::SetEnabled(true);
        MinimapWaypoint::Tick(GetTickCount(), 0.0f, 0.0f, false);
        MinimapAltars::Tick(GetTickCount());
        MinimapWaypoint::Waypoint waypoint{};
        MinimapAltars::Snapshot altars;
        Check(!MinimapWaypoint::CopyWaypoint(waypoint, GetTickCount()) && !MinimapAltars::CopySnapshot(altars, GetTickCount()) &&
            altars.zones.empty() && !MinimapWaypoint::GetStatus().initialized && !MinimapAltars::GetStatus().initialized,
            "uninitialised waypoint and altar feeds draw nothing");
        ClearLiveMarkers();
        Check(!MinimapWaypoint::CopyWaypoint(waypoint, GetTickCount()), "ClearLiveMarkers resets the waypoint feed");
    }
}

int main(int argc, char** argv)
{
    Check(TryLoadMinimapIconsFromPath("assets/embervale_minimap_icons.bin", g_minimapIcons), "load actual icon atlas");
    g_minimapIcons.attempted = true;
    const auto nativeIcon = std::find_if(g_minimapIcons.icons.begin(), g_minimapIcons.icons.end(), [](const auto& icon) { return icon.key > 0xFFFFu; });
    Check(nativeIcon != g_minimapIcons.icons.end(), "atlas contains native world-map keys");
    const auto iconKey = nativeIcon->key;
    Check(std::count(nativeIcon->glyph.begin(), nativeIcon->glyph.end(), 1) > 0 &&
        std::count(nativeIcon->glyph.begin(), nativeIcon->glyph.end(), 1) < 200, "native glyph excludes its dark tile background");

    g_worldMapSnapshotSource = &FakeSnapshotSource;
    g_debugRevealMap = true; // adapter checks; the fog gate has its own checks
    const DWORD now = GetTickCount();
    const std::vector<MinimapMarkers::MapMarker> lists = {
        Marker(Category::Main, 1000, 1000, WORLD_MAP_FLAME_ALTAR), Marker(Category::Main, 1100, 1000, 0),
        Marker(Category::Main, 1200, 1000, iconKey), Marker(Category::Main, 1300, 1000, WORLD_MAP_START_FLAME),
        Marker(Category::Main, 1400, 1000, 0xDEADBEEF), Marker(Category::Custom, 1500, 1000, iconKey) };
    Publish(lists, now);
    g_worldMapLayoutSupported = true;
    Check(CopyWorldMapMarkers(now).size() == 6, "main and custom world-map lists are captured");
    Check(CopyWorldMapMarkers(now)[0].custom, "custom pins come first");
    g_liveMarkerLayoutSupported = true;
    std::vector<MinimapWorldPoint> points;
    BuildWorldPoints(points, {}, {}, {});
    Check(points.size() == 6, "every world-map marker is drawn, also next to the dedicated ping capture");
    const auto countKind = [&](std::uint32_t kind) { return std::count_if(points.begin(), points.end(), [kind](const auto& p) { return p.kind == kind; }); };
    Check(countKind(11) == 1 && countKind(12) == 1 && countKind(31) == 2 && countKind(13) == 0 && countKind(iconKey) == 1 &&
        countKind(55) == 1, "custom pin, NPC fallback, altar (with the start flame), native icon and unknown fallback remain distinct");
    auto coincident = lists; coincident[5].x = 1200.0f;
    Publish(coincident, now);
    points.clear(); BuildWorldPoints(points, {}, {}, {});
    Check(points.size() == 5 && countKind(11) == 1 && countKind(iconKey) == 0, "custom pin takes priority over coincident POI");
    Check(CopyWorldMapMarkers(now + 2001).empty(), "interrupted world-map feed expires");
    Publish({}, now);
    Check(CopyWorldMapMarkers(now).empty(), "empty snapshot removes all earlier map markers");
    Publish(lists, now, false);
    Check(CopyWorldMapMarkers(now).empty(), "invalid snapshot draws no POIs");
    Publish({ Marker(Category::Main, 1000, 1000, iconKey, 1), Marker(Category::Extra, 1100, 1000, iconKey, 2) }, now);
    Check(CopyWorldMapMarkers(now).size() == 2, "hint markers and the extra list reach the classic feed");
    g_showHintMarkers = false;
    Check(CopyWorldMapMarkers(now).size() == 1, "show_hint_markers=false drops hint markers");
    g_showHintMarkers = true;
    g_worldMapLayoutSupported = false;
    Check(CopyWorldMapMarkers(now).empty(), "unsupported layout does not read the snapshot");
    g_worldMapLayoutSupported = true;
    g_liveMarkerLayoutSupported = false;
    CheckPergamentMarkers();
    CheckPinsAltarsIntegration();
    Publish({}, now, false);

    ModContext config{};
    config.config.GetString = [](const char*, const char* key, std::string fallback) {
        if (std::strcmp(key, "map_light") == 0) return std::string("150");
        if (std::strcmp(key, "heading_smoothing_ms") == 0) return std::string("0");
        if (std::strcmp(key, "icon_style") == 0) return std::string("world-map");
        if (std::strcmp(key, "show_death_markers") == 0) return std::string("false");
        if (std::strcmp(key, "show_world_markers") == 0) return std::string("false");
        return fallback;
    };
    RefreshMinimapConfig(&config);
    Check(g_minimapMapLight == 100 && g_headingSmoothingMs == 0 && g_worldMapIconStyle && !g_showWorldMarkers,
        "runtime config enables gold icons and applies bounded display options");
    Check(!g_showDeathMarkers, "runtime config hides death markers");
    Check(g_showOtherPlayers && g_showPings && g_showWaypoints, "world-map option preserves independent live-marker settings");
    config.config.GetString = [](const char*, const char* key, std::string fallback) {
        return std::strcmp(key, "heading_smoothing_ms") == 0 ? std::string("-1") : fallback;
    };
    RefreshMinimapConfig(&config);
    Check(g_headingSmoothingMs == 55, "invalid negative smoothing restores its default");
    Check(ParseConfigInteger("1.5", 55, 0, 100) == 55 && ParseConfigInteger("150junk", 55, 0, 100) == 55,
        "numeric config rejects punctuation and trailing garbage");
    Check(ParseConfigInteger("999999999999999999999", 55, 0, 100) == 100 && ParseConfigInteger(" 0 ", 55, 0, 100) == 0,
        "numeric config handles large values and surrounding whitespace");
    RefreshMinimapConfig(nullptr);
    Check(g_minimapMapLight == 55 && g_headingSmoothingMs == 55 && !g_worldMapIconStyle && g_showWorldMarkers,
        "original icons and default display settings are restored without reinstalling");

    Check(g_showDeathMarkers, "death markers default to enabled without configuration");

    config.config.GetString = [](const char*, const char* key, std::string fallback) {
        if (std::strcmp(key, "map_style") == 0) return std::string("Classic");
        if (std::strcmp(key, "flame_level") == 0) return std::string("5");
        if (std::strcmp(key, "minimap_size") == 0) return std::string("999");
        if (std::strcmp(key, "hdr_white_nits") == 0) return std::string("203");
        if (std::strcmp(key, "allow_static_poi_fallback") == 0) return std::string("true");
        if (std::strcmp(key, "show_hint_markers") == 0) return std::string("false");
        if (std::strcmp(key, "animate_fog") == 0) return std::string("off");
        if (std::strcmp(key, "debug_reveal_map") == 0) return std::string("1");
        return fallback;
    };
    RefreshMinimapConfig(&config);
    Check(!g_mapStylePergament && g_flameLevel == 5 && g_minimapSizePercent == 160 && g_hdrWhiteNits == 203 && g_allowStaticPoiFallback &&
        !g_showHintMarkers && !g_animateFog && g_debugRevealMap && !g_legacyRenderHooks, "Pergament options are read and bounded");
    config.config.GetString = [](const char*, const char* key, std::string fallback) {
        return std::strcmp(key, "flame_level") == 0 ? std::string("-1") : fallback;
    };
    RefreshMinimapConfig(&config);
    Check(g_mapStylePergament && g_flameLevel == 0 && g_minimapSizePercent == 100 && !g_allowStaticPoiFallback &&
        g_showHintMarkers && g_animateFog && !g_debugRevealMap, "Pergament defaults: pergament style, all shroud blue, no static POIs");
    CheckKeyNames();
    CheckOldMenuKey();
    CheckFlatSettings();
    CheckCaveWorldKey();
    CheckCaveDiscWithoutRaster();
    CheckConfigFile();
    CheckCaveMapConfig();
    CheckCaveLayoutService();
    VulkanMinimapRenderer styled{};
    styled.ready = true; styled.mapStylePergament = false;
    SwapchainRuntimeInfo sameSwapchain{};
    Check(RendererMatchesSwapchain(styled, sameSwapchain, 0, 0, 0) && styled.mapStylePergament != g_mapStylePergament,
        "a map_style change keeps the swapchain resources (only the Pergament renderer is swapped)");

    static const char* hdrWhite = nullptr;       // null: an old settings file without the key
    config.config.GetString = [](const char*, const char* key, std::string fallback) {
        return hdrWhite != nullptr && std::strcmp(key, "hdr_white_nits") == 0 ? std::string(hdrWhite) : fallback;
    };
    const std::pair<const char*, int> whites[] = { { nullptr, 250 }, { "80", 80 }, { "400", 400 }, { "10", 80 }, { "10000", 400 },
        { "99999999999999999999", 400 }, { "-200", 250 }, { "250.5", 250 }, { "nan", 250 }, { "", 250 }, { " 120 ", 120 } };
    bool whitesOk = true;
    for (const auto& white : whites)
    {
        hdrWhite = white.first;
        RefreshMinimapConfig(&config);
        whitesOk = whitesOk && g_hdrWhiteNits == white.second;
    }
    Check(whitesOk, "hdr_white_nits is optional (250), limited to 80..400, and wrong values mean 250");
    RefreshMinimapConfig(nullptr);

    // Classic colours: untouched in SDR, converted in both clear commands in HDR10.
    const auto clearColor = [](MinimapColor::Output output, bool many) {
        static VkClearAttachment seen;
        VulkanMinimapRenderer target{};
        target.width = target.height = 64;
        target.output = output;
        target.fns.cmdClearAttachments = [](void*, std::uint32_t, const VkClearAttachment* a, std::uint32_t, const VkClearRect*) { seen = *a; };
        if (many)
        {
            std::vector<VkClearRect> rects(1);
            CmdClearRects(target, nullptr, 1.0f, 0.5f, 0.25f, 0.75f, rects);
        }
        else
            CmdClearRect(target, nullptr, 1.0f, 0.5f, 0.25f, 0.75f, 1, 1, 4, 4);
        return std::array<float, 4>{ seen.clearValue.color.float32[0], seen.clearValue.color.float32[1],
            seen.clearValue.color.float32[2], seen.clearValue.color.float32[3] };
    };
    const float classic[3] = { 1.0f, 0.5f, 0.25f };
    float encoded[3] = {};
    MinimapColor::EncodeHdr10(classic, 250.0f, encoded);
    for (const bool many : { false, true })
    {
        const std::array<float, 4> same = { 1.0f, 0.5f, 0.25f, 0.75f }, hdr = { encoded[0], encoded[1], encoded[2], 0.75f };
        Check(clearColor(MinimapColor::Output::Sdr, many) == same && clearColor(MinimapColor::Output::SdrLinear, many) == same &&
            clearColor(MinimapColor::Output::Hdr10, many) == hdr, many ? "CmdClearRects converts for HDR10 only" : "CmdClearRect converts for HDR10 only");
    }

    float r = 0.2f, g = 0.3f, b = 0.4f;
    ApplyMapLighting(r, g, b, 0.0f, 0);
    Check(std::fabs(r - 0.208f) < 0.0001f && std::fabs(b - 0.412f) < 0.0001f, "zero lighting retains original terrain treatment");
    float brightR = 0.2f, brightG = 0.3f, brightB = 0.4f;
    ApplyMapLighting(brightR, brightG, brightB, 0.0f, 55);
    Check(brightR > r && brightG > g && brightB > b && brightR <= 1, "default parchment lighting lifts terrain colors");
    r = g = b = 1.0f; ApplyMapLighting(r, g, b, 1.0f, 500);
    Check(r <= 1 && g <= 1 && b <= 1 && r > b, "lighting clamps input and warms the edge");
    VulkanMinimapRenderer renderer{};
    renderer.width = 512; renderer.height = 320; renderer.fns.cmdClearAttachments = Raster;
    CheckDeaths(renderer);

    // Classic fallback map: unexplored terrain is smoke, and all of it while the fog feed is down.
    g_debugRevealMap = false;
    std::memset(pixels, 0, sizeof(pixels));
    DrawRealMap(renderer, nullptr, 160, 160, 100, 3746, 1430, 1, 0);
    bool allSmoke = true;
    for (int y = 70; y <= 250; ++y) for (int x = 70; x <= 250; ++x)
        if ((x - 160) * (x - 160) + (y - 160) * (y - 160) <= 90 * 90 &&
            (std::fabs(pixels[y][x].r - 8.0f / 48.0f) > 0.001f || std::fabs(pixels[y][x].b - 8.0f / 48.0f) > 0.001f))
            allSmoke = false;
    Check(!MinimapFog::IsLive() && allSmoke, "classic map shows only smoke while the fog feed is down");
    g_debugRevealMap = true;
    std::memset(pixels, 0, sizeof(pixels));
    DrawRealMap(renderer, nullptr, 160, 160, 100, 3746, 1430, 1, 0);
    bool anyTerrain = false;
    for (int y = 70; y <= 250; ++y) for (int x = 70; x <= 250; ++x)
        if ((x - 160) * (x - 160) + (y - 160) * (y - 160) <= 90 * 90 && std::fabs(pixels[y][x].r - 8.0f / 48.0f) > 0.02f)
            anyTerrain = true;
    Check(anyTerrain, "debug_reveal_map shows the classic terrain");
    g_debugRevealMap = false;
    std::memset(pixels, 0, sizeof(pixels));
    Check(SmoothMapHeading(renderer, 3.1f, true, 100) == 3.1f, "first heading is immediate");
    Check(std::abs(SmoothMapHeading(renderer, -3.1f, true, 116)) > 3, "heading smoothing crosses the short arc at north");
    Check(SmoothMapHeading(renderer, 1, true, 2000) == 1, "stale heading resets after a pause");
    g_headingSmoothingMs = 0;
    Check(SmoothMapHeading(renderer, 2, true, 2001) == 2, "zero smoothing follows the camera immediately");
    g_headingSmoothingMs = 55; ClearLiveMarkers();
    Check(SmoothMapHeading(renderer, -1, true, 2002) == -1, "world re-entry resets smoothing");
    Check(SmoothMapHeading(renderer, 2, false, 2003) == 0, "missing heading returns to north");
    Check(SmoothMapHeading(renderer, 1, true, 2004) == 1 && SmoothMapHeading(renderer, 2, true, 2000) == 2,
        "a clock that runs backwards resets smoothing");
    CheckHeadingMotion();
    Check(MINIMAP_MAX_ZOOM == 7 && MINIMAP_MIN_ZOOM == -3, "zoom range includes four additional close-up steps");

    MinimapIcon glyph{}; glyph.width = glyph.height = 8; glyph.rgba.resize(8 * 8 * 4);
    for (int i : { 9, 10, 17, 18 }) for (int c = 0; c < 4; ++c) glyph.rgba[i * 4 + c] = 255;
    PrepareMapIconGlyph(glyph);
    Check(std::count(glyph.glyph.begin(), glyph.glyph.end(), 1) == 4, "transparent white glyph keeps its alpha shape");
    glyph.rgba.assign(8 * 8 * 4, 255); for (int c = 0; c < 3; ++c) glyph.rgba[9 * 4 + c] = 0;
    PrepareMapIconGlyph(glyph);
    Check(glyph.glyph[9] == 1 && glyph.glyph[0] == 0, "dark glyph on an opaque light tile is preserved");
    glyph.rgba.assign(8 * 8 * 4, 0); for (int i = 0; i < 64; ++i) glyph.rgba[i * 4 + 3] = 255;
    for (int c = 0; c < 3; ++c) glyph.rgba[9 * 4 + c] = 255;
    PrepareMapIconGlyph(glyph);
    Check(glyph.glyph[9] == 1 && glyph.glyph[0] == 0, "light glyph on an opaque dark tile is preserved");
    for (int y = 1; y < 7; ++y) for (int x = 1; x < 7; ++x)
        for (int c = 0; c < 3; ++c) glyph.rgba[(y * 8 + x) * 4 + c] = 255;
    PrepareMapIconGlyph(glyph);
    Check(glyph.glyph[9] == 1 && glyph.glyph[0] == 0, "large light glyph is not mistaken for the tile background");
    g_worldMapIconStyle = true;
    Check(TryDrawMinimapRasterIcon(renderer, nullptr, 64, 64, 40, 100, 64, iconKey, true), "actual atlas icon draws in the world-map style");
    bool outside = false;
    for (int y = 0; y < 128; ++y) for (int x = 0; x < 128; ++x)
        if ((x-64)*(x-64) + (y-64)*(y-64) > 40*40 && pixels[y][x].r != 0) outside = true;
    Check(!outside, "gold diamond and glyph stay clipped to the circular map");
    g_worldMapIconStyle = false;
    Check(TryDrawMinimapRasterIcon(renderer, nullptr, 64, 64, 40, 64, 64, iconKey, false), "original icon style remains available");
    (void)argv; // argv[1] used to name a 1076226 client exe; DecodeLayout is tested in rework_markers_test
    if (argc > 2)
    {
        std::memset(pixels, 0, sizeof(pixels));
        g_worldMapIconStyle = true;
        Check(TryLoadRealMapFromPath("assets/embervale_realmap_1024.rgba", g_realMap), "load real terrain for CPU preview");
        g_realMap.attempted = true;
        DrawRealMap(renderer, nullptr, 160, 160, 130, 2200, 2200, 2.0f, 0);
        for (int i = 0; i < 5; ++i)
            CmdClearPoiIcon(renderer, nullptr, 160, 160, 130, 95 + i * 33, 130, (nativeIcon + i)->key, false);
        CmdClearPoiIcon(renderer, nullptr, 160, 160, 130, 120, 195, 11, false);
        CmdClearPoiIcon(renderer, nullptr, 160, 160, 130, 195, 195, 12, false);
        DrawWaypointDiamond(renderer, nullptr, 160, 160); DrawPingDiamond(renderer, nullptr, 195, 90);
        DrawDeathMarker(renderer, nullptr, 160, 160, 130, 85, 185, 0x1AD8F96E);
        WritePreview(argv[2]);
    }
    return 0;
}
