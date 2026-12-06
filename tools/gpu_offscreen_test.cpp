// Offscreen Vulkan test for the Pergament renderer.
// Creates its own instance/device on the real GPU, renders the minimap into an offscreen
// image through exactly the call order integration uses, and writes PNGs. With --reference
// it compares against the CPU mockup (mean abs diff <= 8, >= 90 % of pixels within 16).
//
// Build (developer prompt, repo root):
//   cl /nologo /O2 /EHsc /W4 /std:c++17 /I src /I tools /I include tools\gpu_offscreen_test.cpp src\rework\gpu_minimap.cpp
//      src\rework\map_layers.cpp src\rework\gpu_menu.cpp src\rework\loot_menu.cpp src\rework\menu_labels.cpp
//      src\rework\game_input.cpp user32.lib gdi32.lib /Fe:build\tools\gpu_offscreen_test.exe
// map_layers.cpp is picked up automatically (EMSHRD02/EMHGT001 through MinimapLayers) when
// src\rework\map_layers.h exists; otherwise the test parses those files itself.
//
// The pins and altar-zone cases go to --pins-outdir (default
// <outdir>\pins_altars); --no-extra skips them with the other extra cases.
//
// --menu renders the loot menu cases at 1920x1080, 2560x1440 and
// 3840x2160 into --menu-outdir (default <outdir>\menu): crops around the panel, full frames
// for menu_only and menu_with_minimap. --menu-only skips every minimap case before them.
//
// --target <mode> renders everything into another output (kOutputModes in common/vk_offscreen.h,
// default rgba8) and decodes it to sRGB8 for the PNGs and checks. The *-hdr modes use the HDR10
// shaders with --hdr-white nits (default 250). They also render each case in rgba8 (PNGs in
// <outdir>\sdr), compare the two, and check colour patches and backdrops. --bench <n> renders
// menu_with_minimap at 1440p n times and prints the GPU time of the render pass.
//
// The cave view cases (docs/cave-map.md 6.2) go to --cave-outdir (default <outdir>\cave), after
// every other case; --no-extra skips them. --cave-fail makes the renderer's cave resources fail
// (test switch) and checks that every cave frame then draws the surface: before any cave object
// (--cave-fail), at the cave pipeline with every other cave object created (--cave-fail-late), or
// as a failing staging buffer helper whose detail must go into the unavailable line
// (--cave-fail-helper).
// Build line for them: add src\rework\cave_map.cpp src\rework\cave_detect.cpp src\rework\cave_layout.cpp.
// The floor-plan cases (cave_layout_*) draw a synthetic underlay with floors and walls and the real
// plan of --caves (default <assets>\embervale_caves.bin): the Nomad Highlands Hollow Halls, the
// scavenger camp cave (full and near) and the night temple, at cave zooms 5, 6 and 9, and the Nomad
// ramp (cave_layout_nomad_ramp_*), where the passage climbs out of the floor band: it fades out
// (B = 40) instead of being inked like a wall. Every floor-plan case counts its isolated outlier
// pixels (CheckSpeckles); where a plan texel covers at least 3 px there must be none.
// The forced-view cases (cave_forced_cave_*, surface\cave_forced_surface_*) draw the cave view key's
// badge opposite the N badge (FrameParams::forcedView): they must equal cave_basic_* and its surface
// twin everywhere except around that badge (CheckBadge); every Auto case draws no badge.
//
// --gpu <name> picks the GPU by a part of its name; without a match the test stops. Without
// --gpu the first discrete GPU is used. Only this process's Vulkan objects are touched; the
// game is never opened.

#include "pch.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <limits>
#include <memory>
#include <regex>
#include <string>
#include <vector>

#include "common/png_write.h"
#include "common/vk_offscreen.h"
#include "rework/cave_layout.h"
#include "rework/cave_map.h"
#include "rework/gpu_menu.h"
#include "rework/gpu_minimap.h"
#include "rework/loot_menu.h"
#include "rework/map_coords.h"
#include "rework/menu_labels.h"

#if __has_include("rework/map_layers.h")
#include "rework/map_layers.h"
#define GPU_TEST_HAVE_MAP_LAYERS 1
#endif

using namespace MinimapVk;
using namespace GpuTest;

namespace
{
    // ------------------------------------------------------------------ small utilities

    OutputMode g_output = kOutputModes[0];
    float g_hdrWhite = static_cast<float>(MinimapColor::kHdrWhiteDefault);
    std::vector<ImageError> g_hdrErrors;        // one per compared case

    int g_caveUnavailableLines = 0;              // "[Minimap] Pergament cave view unavailable" lines
    int g_caveRendererLines = 0;                 // "[Minimap] Pergament renderer: ..." lines about the cave (must stay 0)
    std::string g_lastCaveUnavailable;
    void TestLog(const char* message)
    {
        std::printf("  log: %s\n", message);
        if (std::strstr(message, "[Minimap] Pergament cave view unavailable") != nullptr)
        {
            ++g_caveUnavailableLines;
            g_lastCaveUnavailable = message;
        }
        if (std::strstr(message, "[Minimap] Pergament renderer: ") != nullptr && std::strstr(message, "cave") != nullptr)
            ++g_caveRendererLines;
    }
    const char* g_caveFailReason = "reason=test (cave fail)";   // the unavailable line of the chosen --cave-fail* stage
    std::string g_cavesPath;                                    // --caves: embervale_caves.bin for the floor-plan cases

    bool ReadFileBytes(const std::string& path, std::vector<std::uint8_t>& out)
    {
        std::ifstream file(path, std::ios::binary | std::ios::ate);
        if (!file)
            return false;
        const std::streamoff size = file.tellg();
        if (size < 0)
            return false;
        out.resize(static_cast<std::size_t>(size));
        file.seekg(0);
        return size == 0 || static_cast<bool>(file.read(reinterpret_cast<char*>(out.data()), size));
    }

    std::wstring Widen(const std::string& s) { return std::wstring(s.begin(), s.end()); }

    // ------------------------------------------------------------------ input data

    struct Inputs
    {
        std::vector<std::uint8_t> map;            // 1280^2 RGBA
        std::uint32_t mapSize = 0;
        std::vector<std::uint8_t> fog;            // 1280^2
        std::vector<std::uint8_t> shroudLevel;    // 1280^2
        std::vector<std::uint8_t> shroudLevel2560;// 2560^2 (for FindDeadlyDemo; upsampled when only 1280 exists)
        std::vector<std::uint16_t> height;        // 1280^2
        std::uint16_t heightMin = 0, heightMax = 0;
        std::vector<std::vector<std::uint8_t>> iconPixels;
        std::vector<MinimapGpu::IconInput> icons;
        std::vector<std::uint8_t> arrow;          // 512^2
        std::vector<MinimapGpu::MarkerInput> markers;
    };

    bool LoadIcons(const std::string& path, Inputs& in)
    {
        std::vector<std::uint8_t> b;
        if (!ReadFileBytes(path, b) || b.size() < 12 || std::memcmp(b.data(), "EMICO001", 8) != 0)
            return false;
        std::uint32_t count = 0;
        std::memcpy(&count, b.data() + 8, 4);
        std::size_t p = 12;
        in.iconPixels.clear();
        std::vector<std::uint32_t> keys, sizes;
        for (std::uint32_t i = 0; i < count; ++i)
        {
            if (p + 12 > b.size())
                return false;
            std::uint32_t key, w, h;
            std::memcpy(&key, b.data() + p, 4);
            std::memcpy(&w, b.data() + p + 4, 4);
            std::memcpy(&h, b.data() + p + 8, 4);
            p += 12;
            const std::size_t bytes = static_cast<std::size_t>(w) * h * 4u;
            if (w == 0 || h == 0 || w > 64 || h > 64 || p + bytes > b.size())
                return false;
            in.iconPixels.emplace_back(b.begin() + p, b.begin() + p + bytes);
            keys.push_back(key);
            sizes.push_back(w | (h << 16));
            p += bytes;
        }
        in.icons.clear();
        for (std::size_t i = 0; i < in.iconPixels.size(); ++i)
        {
            MinimapGpu::IconInput icon;
            icon.key = keys[i];
            icon.width = sizes[i] & 0xFFFF;
            icon.height = sizes[i] >> 16;
            icon.rgba = in.iconPixels[i].data();
            in.icons.push_back(icon);
        }
        return p == b.size();
    }

    std::uint8_t ModeOf(const std::uint8_t* values, int count)
    {
        int hist[16] = {};
        for (int i = 0; i < count; ++i)
            ++hist[values[i] & 15];
        int best = 0;
        for (int v = 1; v < 16; ++v)
            if (hist[v] >= hist[best])                  // ties go to the higher level
                best = v;
        return static_cast<std::uint8_t>(best);
    }

    bool LoadShroud(const std::string& path, Inputs& in, std::string& error)
    {
        std::vector<std::uint8_t> b;
        if (!ReadFileBytes(path, b) || b.size() < 32)
        {
            error = "cannot read " + path;
            return false;
        }
        const std::size_t n1 = 1280, n2 = 2560;
        if (std::memcmp(b.data(), "EMSHRD01", 8) == 0)
        {
            // 20-byte header, 2560^2 bytes, level = byte >> 4
            if (b.size() != 20 + n2 * n2)
            {
                error = "EMSHRD01 size mismatch";
                return false;
            }
            in.shroudLevel2560.resize(n2 * n2);
            for (std::size_t i = 0; i < n2 * n2; ++i)
                in.shroudLevel2560[i] = b[20 + i] >> 4;
            in.shroudLevel.resize(n1 * n1);
            for (std::size_t y = 0; y < n1; ++y)
                for (std::size_t x = 0; x < n1; ++x)
                {
                    const std::uint8_t q[4] = {
                        in.shroudLevel2560[(y * 2) * n2 + x * 2], in.shroudLevel2560[(y * 2) * n2 + x * 2 + 1],
                        in.shroudLevel2560[(y * 2 + 1) * n2 + x * 2], in.shroudLevel2560[(y * 2 + 1) * n2 + x * 2 + 1] };
                    in.shroudLevel[y * n1 + x] = ModeOf(q, 4);
                }
            return true;
        }
        if (std::memcmp(b.data(), "EMSHRD02", 8) == 0)
        {
#ifdef GPU_TEST_HAVE_MAP_LAYERS
            MinimapLayers::ShroudLayer layer;
            if (!MinimapLayers::LoadShroudLayer(path, layer, error))
                return false;
            if (layer.size != n1)
            {
                error = "EMSHRD02 size is not 1280";
                return false;
            }
            in.shroudLevel = layer.level;
#else
            std::uint32_t w = 0, h = 0, planes = 0;
            std::memcpy(&w, b.data() + 8, 4);
            std::memcpy(&h, b.data() + 12, 4);
            std::memcpy(&planes, b.data() + 20, 4);
            if (w != n1 || h != n1 || planes < 1 || b.size() < 32 + n1 * n1 * planes)
            {
                error = "EMSHRD02 header mismatch";
                return false;
            }
            in.shroudLevel.assign(b.begin() + 32, b.begin() + 32 + n1 * n1);
#endif
            in.shroudLevel2560.resize(n2 * n2);
            for (std::size_t y = 0; y < n2; ++y)
                for (std::size_t x = 0; x < n2; ++x)
                    in.shroudLevel2560[y * n2 + x] = in.shroudLevel[(y / 2) * n1 + x / 2];
            return true;
        }
        error = "unknown shroud format (expected EMSHRD01 or EMSHRD02)";
        return false;
    }

    bool LoadHeight(const std::string& path, Inputs& in, std::string& error)
    {
        std::vector<std::uint8_t> b;
        if (!ReadFileBytes(path, b))
        {
            error = "cannot read " + path;
            return false;
        }
        const std::size_t n = 1280;
        if (b.size() >= 8 && std::memcmp(b.data(), "EMHGT001", 8) == 0)
        {
#ifdef GPU_TEST_HAVE_MAP_LAYERS
            MinimapLayers::HeightLayer layer;
            if (!MinimapLayers::LoadHeightLayer(path, layer, error))
                return false;
            if (layer.size != n)
            {
                error = "EMHGT001 size is not 1280";
                return false;
            }
            in.height = layer.values;
            in.heightMin = layer.minValue;
            in.heightMax = layer.maxValue;
            return true;
#else
            if (b.size() != 32 + n * n * 2)
            {
                error = "EMHGT001 size mismatch";
                return false;
            }
            in.height.resize(n * n);
            std::memcpy(in.height.data(), b.data() + 32, n * n * 2);
#endif
        }
        else if (b.size() == n * n * 2)
        {
            in.height.resize(n * n);
            std::memcpy(in.height.data(), b.data(), n * n * 2);
        }
        else
        {
            error = "height file is neither EMHGT001 nor headerless 1280^2 u16";
            return false;
        }
        in.heightMin = 0xFFFF;
        in.heightMax = 0;
        for (std::uint16_t v : in.height)
        {
            in.heightMin = (std::min)(in.heightMin, v);
            in.heightMax = (std::max)(in.heightMax, v);
        }
        return true;
    }

    bool LoadMarkers(const std::string& path, Inputs& in)
    {
        std::ifstream file(path);
        if (!file)
            return false;
        const std::regex re(R"(pos=\(\s*(-?\d+),(\d+),\s*(-?\d+),(\d+),\s*(-?\d+),(\d+)\)\s+key=0x([0-9A-F]{8})\s+vis=(\d))");
        std::string line;
        while (std::getline(file, line))
        {
            std::smatch m;
            if (!std::regex_search(line, m, re))
                continue;
            const auto number = [&](int group)
            {
                return std::stof(m[group].str() + "." + m[group + 1].str());
            };
            MinimapGpu::MarkerInput marker;
            marker.x = number(1);
            marker.z = number(5);
            marker.key = static_cast<std::uint32_t>(std::stoul(m[7].str(), nullptr, 16));
            marker.visibility = static_cast<std::uint8_t>(std::stoi(m[8].str()));
            marker.kind = line.rfind("list3BEA50", 0) == 0 ? MinimapGpu::MarkerKind::BigDungeon : MinimapGpu::MarkerKind::MapMarker;
            in.markers.push_back(marker);
        }
        return !in.markers.empty();
    }

    // render.cs BoxBlur (clamped sliding window) for FindDeadlyDemo.
    void BoxBlur(std::vector<float>& a, int n, int radius, int passes)
    {
        std::vector<float> b(a.size());
        const auto cl = [n](int v) { return v < 0 ? 0 : (v > n - 1 ? n - 1 : v); };
        for (int p = 0; p < passes; ++p)
        {
            for (int y = 0; y < n; ++y)
            {
                float s = 0;
                const std::size_t row = static_cast<std::size_t>(y) * n;
                for (int x = -radius; x <= radius; ++x) s += a[row + cl(x)];
                for (int x = 0; x < n; ++x) { b[row + x] = s / (2 * radius + 1); s += a[row + cl(x + radius + 1)] - a[row + cl(x - radius)]; }
            }
            for (int x = 0; x < n; ++x)
            {
                float s = 0;
                for (int y = -radius; y <= radius; ++y) s += b[static_cast<std::size_t>(cl(y)) * n + x];
                for (int y = 0; y < n; ++y) { a[static_cast<std::size_t>(y) * n + x] = s / (2 * radius + 1); s += b[static_cast<std::size_t>(cl(y + radius + 1)) * n + x] - b[static_cast<std::size_t>(cl(y - radius)) * n + x]; }
            }
        }
    }

    // Port of render.cs FindDeadlyDemo: the point nearest the player whose neighbourhood mixes
    // deadly, normal and clear ground (split lv 1..5 / 6..10).
    bool FindDeadlyDemo(const Inputs& in, float px, float pz, float& outX, float& outZ)
    {
        const int sw = 2560;
        if (in.shroudLevel2560.size() != static_cast<std::size_t>(sw) * sw)
            return false;
        std::vector<float> n(in.shroudLevel2560.size(), 0.0f), d(in.shroudLevel2560.size(), 0.0f);
        for (std::size_t i = 0; i < n.size(); ++i)
        {
            const int lv = in.shroudLevel2560[i];
            if (lv >= 1 && lv <= 5) n[i] = 1.0f;
            else if (lv >= 6 && lv <= 10) d[i] = 1.0f;
        }
        BoxBlur(n, sw, 4, 3);
        BoxBlur(d, sw, 4, 3);
        float best = 1e9f;
        bool found = false;
        for (int y = 50; y < sw - 50; y += 10)
            for (int x = 50; x < sw - 50; x += 10)
            {
                int nd = 0, nn = 0, nc = 0;
                for (int dy = -90; dy <= 90; dy += 15)
                    for (int dx = -90; dx <= 90; dx += 15)
                    {
                        const int yy = y + dy, xx = x + dx;
                        if (yy < 0 || xx < 0 || yy >= sw || xx >= sw) continue;
                        const std::size_t i = static_cast<std::size_t>(yy) * sw + xx;
                        if (d[i] > 0.5f) ++nd; else if (n[i] > 0.5f) ++nn; else ++nc;
                    }
                if (nd > 25 && nn > 25 && nc > 25)
                {
                    const float wx = x * 4.0f, wz = (sw - y) * 4.0f;
                    const float dist = std::sqrt((wx - px) * (wx - px) + (wz - pz) * (wz - pz));
                    if (dist < best) { best = dist; outX = wx; outZ = wz; found = true; }
                }
            }
        return found;
    }

    // ------------------------------------------------------------------ one rendered case

    struct Case
    {
        std::string name;                       // output file name (png)
        float radiusPx = 125.0f;
        int pad = 0;
        std::uint32_t frameWidth = 0, frameHeight = 0; // 0 = square around the disc
        float centerX = -1.0f, centerY = -1.0f;        // < 0 = image centre
        float playerX = 3746.0f, playerZ = 1429.0f, heading = -2.10f;
        int zoomStep = 0;
        int flameLevel = 5;
        float timeSeconds = 0.0f;
        std::uint32_t flags = MinimapGpu::FrameShowHintMarkers;
        bool zeroFog = false;
        int rowFog = 0;                         // 1: start from another mask, then update rows; 2: the same, one update missing
        bool noMarkers = false;
        bool srgbTarget = false;                // R8G8B8A8_SRGB swapchain format (43), only with --target rgba8
        float background[3] = { 74.0f / 255.0f, 74.0f / 255.0f, 76.0f / 255.0f };   // sRGB
        std::vector<MinimapGpu::MarkerInput> extraMarkers; // appended to the dump markers
        std::vector<MinimapGpu::AltarZoneInput> zones;     // altar build areas
        std::uint32_t maxRimTicks = 3;
        std::string reference;                  // .rgba to compare with (optional)
        bool expectPass = false;                // apply the 8.8.7 thresholds
        // Cave view (docs/cave-map.md 6.2): the raster given to SetCaveRaster and the frame's cave part.
        const std::uint8_t* caveRaster = nullptr;
        bool useCave = false;
        MinimapGpu::CaveFrame cave;             // sprites: caveSprites
        std::vector<MinimapGpu::CaveSprite> caveSprites;
        bool caveSequence = false;              // three frames on one renderer: surface, cave, surface
        std::uint8_t forcedView = 0;            // FrameParams::forcedView (the cave view key's badge)
    };

    struct RenderStats
    {
        std::uint32_t width = 0, height = 0;
        float centerX = 0, centerY = 0, unitsPerPixel = 0;
        std::uint32_t sprites = 0, altars = 0;
        bool hasCave = false, caveDrawn = false;
        std::uint64_t sequenceHash[3] = {};     // caveSequence: raw-pixel hash after each frame
    };

    // HDR10 case against the same case in SDR. The limits are the ones of the analysis prototype.
    void CompareWithSdr(const std::string& name, const DecodedImage& sdr, const DecodedImage& hdr, const float background[3])
    {
        if (sdr.rgb.size() != hdr.rgb.size())
        {
            Check(false, ("SDR twin of " + name + " rendered").c_str());
            return;
        }
        std::vector<std::uint8_t> drawn(sdr.rgb.size() / 3), untouched(drawn.size());
        for (std::size_t i = 0; i < drawn.size(); ++i)
        {
            for (int k = 0; k < 3; ++k)
                drawn[i] |= std::fabs(sdr.rgb[i * 3 + k] - background[k] * 255.0f) > 0.75f ? 1 : 0;
        }
        for (std::size_t i = 1; i + 1 < drawn.size(); ++i)   // a single map pixel can have the backdrop's colour by chance
            untouched[i] = drawn[i - 1] == 0 && drawn[i] == 0 && drawn[i + 1] == 0 ? 1 : 0;
        const ImageError rest = CompareImages(sdr.rgb, hdr.rgb, untouched);
        Check(rest.worst <= 1.5, ("pixels without overlay stay the backdrop in " + name).c_str());
        Check(hdr.maxNits <= g_hdrWhite * 1.02, ("nothing is brighter than the white level in " + name).c_str());
        const ImageError e = CompareImages(sdr.rgb, hdr.rgb, drawn);
        std::printf("  max %.1f nits\n", hdr.maxNits);
        if (e.pixels == 0)
            return;                                          // the closed menu
        PrintError("HDR vs SDR", e);
        Check(e.p99 <= 9.0 && e.over24 <= 0.1, ("HDR looks like SDR in " + name).c_str());
        g_hdrErrors.push_back(e);
    }

    bool RenderCase(Vk& vk, const Inputs& in, const Case& c, bool trialMemory, const std::string& outDir, std::vector<std::uint8_t>* outPixels = nullptr,
        RenderStats* stats = nullptr, DecodedImage* outDecoded = nullptr)
    {
        const float u = c.radiusPx / MinimapCoords::kDesignRadiusPx;
        const std::uint32_t disc = static_cast<std::uint32_t>(std::ceil(2.0f * (c.radiusPx + 16.0f * u))) + 2u * static_cast<std::uint32_t>(c.pad);
        const std::uint32_t width = c.frameWidth != 0 ? c.frameWidth : disc;
        const std::uint32_t height = c.frameHeight != 0 ? c.frameHeight : disc;
        std::printf("case %s: %ux%u R=%.0f zoom=%d flame=%d heading=%.2f%s\n", c.name.c_str(), width, height, c.radiusPx, c.zoomStep,
            c.flameLevel, c.heading, trialMemory ? " [trial memory]" : "");

        Target target;
        const OutputMode output = c.srgbTarget ? kOutputModes[2] : g_output;
        if (!CreateTarget(vk, target, width, height, output.format))
        {
            DestroyTarget(vk, target);
            return false;
        }

        MinimapGpu::DeviceApi api;
        if (!MinimapGpu::LoadDeviceApi(api, vk.device, reinterpret_cast<MinimapGpu::GetDeviceProcAddrFn>(vk.getDeviceProcAddr)))
        {
            std::printf("  LoadDeviceApi failed\n");
            DestroyTarget(vk, target);
            return false;
        }
        MinimapGpu::TargetInfo info;
        info.device = vk.device;
        info.queueFamilyIndex = vk.queueFamily;
        info.renderPass = target.renderPass;
        info.colorFormat = output.format;
        info.hdr10 = output.hdr10;
        info.width = width;
        info.height = height;
        info.imageCount = 1;
        if (!trialMemory)
            info.memoryProperties = &vk.memory; // as in game: a copy forwarded by minimap_layer.dll
        MinimapGpu::StaticData data;
        data.mapRgba = in.map.data();
        data.mapSize = in.mapSize;
        if (!in.height.empty())
        {
            data.height = in.height.data();
            data.heightSize = 1280;
            data.heightMin = in.heightMin;
            data.heightMax = in.heightMax;
        }
        if (!in.shroudLevel.empty())
        {
            data.shroudLevel = in.shroudLevel.data();
            data.shroudSize = 1280;
        }
        data.icons = in.icons.data();
        data.iconCount = static_cast<std::uint32_t>(in.icons.size());
        data.removeIconBackplates = true;
        if (!in.arrow.empty())
        {
            data.arrowRgba = in.arrow.data();
            data.arrowSize = 512;
        }

        MinimapGpu::Renderer renderer;
        const auto t0 = std::chrono::steady_clock::now();
        const bool created = renderer.Create(api, info, data, &TestLog);
        const double createMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        if (!created)
        {
            std::printf("  Renderer::Create failed\n");
            ++g_failures;
            DestroyTarget(vk, target);
            return false;
        }
        renderer.SetHdrWhite(g_hdrWhite);
        std::printf("  create %.1f ms, atlas icons %u\n", createMs, renderer.AtlasIconCount());

        std::vector<std::uint8_t> zeros;
        const std::uint8_t* fog = in.fog.data();
        if (c.zeroFog)
        {
            zeros.assign(1280u * 1280u, 0);
            fog = zeros.data();
        }
        // rowFog: both row blocks (around the player's row 1101 and north of it) start inverted.
        std::vector<std::uint8_t> otherFog, halfFog;
        if (c.rowFog != 0)
        {
            const auto invert = [](std::vector<std::uint8_t>& mask, std::size_t first, std::size_t end)
            {
                for (std::size_t i = first * 1280u; i < end * 1280u; ++i)
                    mask[i] = static_cast<std::uint8_t>(255 - mask[i]);
            };
            halfFog = in.fog;
            invert(halfFog, 1024, 1056);
            otherFog = halfFog;
            invert(otherFog, 1088, 1152);
        }

        MinimapGpu::FrameParams frame;
        frame.radiusPx = c.radiusPx;
        frame.centerX = c.centerX >= 0.0f ? c.centerX : width * 0.5f;
        frame.centerY = c.centerY >= 0.0f ? c.centerY : height * 0.5f;
        frame.playerX = c.playerX;
        frame.playerZ = c.playerZ;
        frame.headingRad = c.heading;
        frame.unitsPerPixel = MinimapCoords::UnitsPerScreenPixel(c.radiusPx, c.zoomStep);
        frame.timeSeconds = c.timeSeconds;
        frame.flags = c.flags;
        std::vector<MinimapGpu::MarkerInput> markers;
        if (!c.noMarkers)
            markers = in.markers;
        markers.insert(markers.end(), c.extraMarkers.begin(), c.extraMarkers.end());
        frame.markers = markers.data();
        frame.markerCount = static_cast<std::uint32_t>(markers.size());
        frame.altarZones = c.zones.empty() ? nullptr : c.zones.data();
        frame.altarZoneCount = static_cast<std::uint32_t>(c.zones.size());
        frame.maxRimTicks = c.maxRimTicks;
        MinimapGpu::CaveFrame caveFrame = c.cave;
        caveFrame.sprites = c.caveSprites.empty() ? nullptr : c.caveSprites.data();
        caveFrame.spriteCount = static_cast<std::uint32_t>(c.caveSprites.size());
        frame.cave = c.useCave && !c.caveSequence ? &caveFrame : nullptr;
        frame.forcedView = c.forcedView;
        if (stats != nullptr)
        {
            stats->width = width;
            stats->height = height;
            stats->centerX = frame.centerX;
            stats->centerY = frame.centerY;
            stats->unitsPerPixel = frame.unitsPerPixel;
        }

        // Two frames: the first records the static uploads, the second frees their staging
        // (same image index again) and must render identically.
        bool ok = true;
        double recordMs = 0.0;
        double gpuMs[2] = {};
        const int passes = c.caveSequence ? 3 : 2;
        for (int pass = 0; pass < passes && ok; ++pass)
        {
            if (c.caveSequence)
                frame.cave = pass == 1 ? &caveFrame : nullptr;
            ok = BeginCommands(vk);
            if (!ok)
                break;

            RecordClear(vk, target, ClearValue(output, c.background, g_hdrWhite));

            // integration call order (section 8.4)
            const auto r0 = std::chrono::steady_clock::now();
            renderer.SetFlameLevel(c.flameLevel);
            if (c.rowFog == 0)
                renderer.SetFogMask(fog, 1280, 1);
            else if (pass == 0)
                renderer.SetFogMask(otherFog.data(), 1280, 1);
            else
            {
                // Two versions before one upload: the upload must cover both row blocks.
                if (c.rowFog == 1)
                    renderer.SetFogMask(halfFog.data(), 1280, 2, 1088, 1152);
                renderer.SetFogMask(fog, 1280, 3, 1024, 1056);
            }
            if (c.caveRaster != nullptr)
                renderer.SetCaveRaster(c.caveRaster, MinimapGpu::kCaveRasterSize, 1);
            if (!renderer.RecordUploads(vk.commandBuffer, 0))
            {
                std::printf("  RecordUploads failed\n");
                ++g_failures;
                ok = false;
            }
            VkRenderPassBeginInfo rp{};
            rp.renderPass = target.renderPass;
            rp.framebuffer = target.framebuffer;
            rp.renderArea.extent.width = width;
            rp.renderArea.extent.height = height;
            vk.cmdBeginRenderPass(vk.commandBuffer, &rp, VK_SUBPASS_CONTENTS_INLINE);
            if (ok && !renderer.RecordDraw(vk.commandBuffer, 0, frame))
            {
                std::printf("  RecordDraw failed\n");
                ++g_failures;
                ok = false;
            }
            vk.cmdEndRenderPass(vk.commandBuffer);
            recordMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - r0).count();

            RecordReadback(vk, target);

            ok = VkOk(vk, vk.endCommandBuffer(vk.commandBuffer), "vkEndCommandBuffer") && ok;
            if (!ok)
                break;
            const auto s0 = std::chrono::steady_clock::now();
            ok = SubmitAndWait(vk);
            gpuMs[(std::min)(pass, 1)] = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - s0).count();
            if (ok && c.caveSequence && stats != nullptr)
                stats->sequenceHash[pass] = Decode(output, target.mapped, static_cast<std::size_t>(width) * height, g_hdrWhite).hash;
        }
        std::printf("  record (uploads+draw) %.2f ms, sprites %u, submit->fence %.2f ms (first frame, uploads) / %.2f ms (steady, incl. clear+readback)\n",
            recordMs, renderer.LastSpriteCount(), gpuMs[0], gpuMs[1]);
        if (!c.zones.empty())
            std::printf("  altar outlines drawn %u of %zu\n", renderer.LastAltarCount(), c.zones.size());
        if (stats != nullptr)
        {
            stats->sprites = renderer.LastSpriteCount();
            stats->altars = renderer.LastAltarCount();
            stats->hasCave = renderer.HasCave();
            stats->caveDrawn = renderer.LastCaveDrawn();
        }
        if (c.useCave)
            std::printf("  cave: resources %s, drawn %s\n", renderer.HasCave() ? "yes" : "no", renderer.LastCaveDrawn() ? "yes" : "no");

        DecodedImage image;
        const std::vector<std::uint8_t>& rgb = image.rgb8;
        if (ok)
        {
            image = Decode(output, target.mapped, static_cast<std::size_t>(width) * height, g_hdrWhite);
            std::printf("  raw pixels %016llx\n", image.hash);
            Check(image.opaque, "swapchain alpha preserved (all 1.0)");    // blend must keep it
            const std::wstring path = Widen(outDir + "\\" + c.name);
            Check(MinimapTools::WritePng(path, width, height, 3, rgb.data()), ("wrote " + c.name).c_str());
            if (outPixels != nullptr)
                *outPixels = rgb;
        }

        if (ok && !c.reference.empty())
        {
            std::vector<std::uint8_t> ref;
            if (!ReadFileBytes(c.reference, ref) || ref.size() != static_cast<std::size_t>(width) * height * 4u)
            {
                std::printf("  reference %s missing or wrong size (%zu bytes, want %u)\n", c.reference.c_str(), ref.size(), width * height * 4u);
                ++g_failures;
            }
            else
            {
                // Compare inside the disc plus rim; the reference is composited over the clear colour.
                const float cx = frame.centerX, cy = frame.centerY;
                const float limit = c.radiusPx + 3.4f * u;
                double sum[3] = {};
                std::size_t count = 0, within = 0;
                std::vector<std::uint8_t> diff(static_cast<std::size_t>(width) * height * 3u, 0);
                for (std::uint32_t y = 0; y < height; ++y)
                    for (std::uint32_t x = 0; x < width; ++x)
                    {
                        const std::size_t i = static_cast<std::size_t>(y) * width + x;
                        const float a = ref[i * 4 + 3] / 255.0f;
                        const float bg[3] = { 74.0f, 74.0f, 76.0f };
                        int maxDiff = 0;
                        for (int ch = 0; ch < 3; ++ch)
                        {
                            const float refValue = ref[i * 4 + ch] * a + bg[ch] * (1.0f - a);
                            const int dv = static_cast<int>(std::lround(std::fabs(refValue - rgb[i * 3 + ch])));
                            maxDiff = (std::max)(maxDiff, dv);
                            diff[i * 3 + ch] = static_cast<std::uint8_t>((std::min)(255, dv * 4));
                        }
                        const float dx = x + 0.5f - cx, dy = y + 0.5f - cy;
                        if (dx * dx + dy * dy > limit * limit)
                            continue;
                        for (int ch = 0; ch < 3; ++ch)
                        {
                            const float refValue = ref[i * 4 + ch] * a + bg[ch] * (1.0f - a);
                            sum[ch] += std::fabs(refValue - rgb[i * 3 + ch]);
                        }
                        ++count;
                        within += maxDiff <= 16 ? 1 : 0;
                    }
                const double mean[3] = { sum[0] / count, sum[1] / count, sum[2] / count };
                const double meanAll = (mean[0] + mean[1] + mean[2]) / 3.0;
                const double share = 100.0 * within / count;
                std::printf("  compare vs %s: mean abs diff R %.2f G %.2f B %.2f (avg %.2f), within 16: %.1f %% of %zu px\n",
                    c.reference.c_str(), mean[0], mean[1], mean[2], meanAll, share, count);
                const std::string diffName = c.name.substr(0, c.name.size() - 4) + "_diff.png";
                MinimapTools::WritePng(Widen(outDir + "\\" + diffName), width, height, 3, diff.data());
                if (c.expectPass)
                    Check(meanAll <= 8.0 && share >= 90.0, "acceptance: mean abs diff <= 8 and >= 90 % within 16");
            }
        }

        vk.deviceWaitIdle(vk.device);
        renderer.Destroy();
        DestroyTarget(vk, target);
        if (vk.deviceLost)
        {
            std::printf("  device lost\n");
            return false;
        }
        if (outDecoded != nullptr)
            *outDecoded = std::move(image);
        else if (ok && output.hdr10)
        {
            DecodedImage sdr;
            g_output = kOutputModes[0];
            ok = RenderCase(vk, in, c, trialMemory, outDir + "\\sdr", nullptr, nullptr, &sdr);
            g_output = output;
            CompareWithSdr(c.name, sdr, image, c.background);
        }
        return ok;
    }

    // ------------------------------------------------------------------ fail-closed checks

    void* __fastcall NullProcAddr(void*, const char*) { return nullptr; }

    void RunNegativeChecks(Vk& vk, const Inputs& in)
    {
        std::printf("negative checks\n");
        MinimapGpu::DeviceApi api;
        Check(!MinimapGpu::LoadDeviceApi(api, vk.device, &NullProcAddr), "LoadDeviceApi fails with a resolver that returns null");
        Check(!MinimapGpu::LoadDeviceApi(api, nullptr, reinterpret_cast<MinimapGpu::GetDeviceProcAddrFn>(vk.getDeviceProcAddr)), "LoadDeviceApi fails without a device");
        Check(MinimapGpu::LoadDeviceApi(api, vk.device, reinterpret_cast<MinimapGpu::GetDeviceProcAddrFn>(vk.getDeviceProcAddr)), "LoadDeviceApi succeeds on the real device");

        Target target;
        if (!CreateTarget(vk, target, 300, 300))
        {
            DestroyTarget(vk, target);
            return;
        }
        MinimapGpu::TargetInfo info;
        info.device = vk.device;
        info.renderPass = target.renderPass;
        info.width = 300;
        info.height = 300;
        info.imageCount = 2;
        MinimapGpu::StaticData data;
        MinimapGpu::Renderer renderer;
        Check(!renderer.Create(api, info, data, &TestLog) && !renderer.Ready(), "Create fails cleanly without a map");
        data.mapRgba = in.map.data();
        data.mapSize = in.mapSize;
        MinimapGpu::TargetInfo badInfo = info;
        badInfo.renderPass = nullptr;
        Check(!renderer.Create(api, badInfo, data, &TestLog), "Create fails cleanly without a render pass");
        badInfo = info;
        badInfo.hdr10 = true;
        MinimapGpu::MenuRenderer badMenu;
        Check(!renderer.Create(api, badInfo, data, &TestLog) && !badMenu.Create(api, badInfo, &TestLog),
            "HDR10 output is refused for an 8-bit format");
        MinimapGpu::DeviceApi broken = api;
        broken.createGraphicsPipelines = nullptr;
        Check(!renderer.Create(broken, info, data, &TestLog), "Create fails cleanly with a missing device function");

        Check(renderer.Create(api, info, data, &TestLog), "Create succeeds without shroud, height, icons or arrow");
        std::vector<std::uint8_t> zero(1280u * 1280u, 0);
        MinimapGpu::FrameParams frame;
        frame.centerX = frame.centerY = 150.0f;
        VkCommandBufferBeginInfo begin{};
        bool ok = VkOk(vk, vk.resetCommandBuffer(vk.commandBuffer, 0), "vkResetCommandBuffer") &&
            VkOk(vk, vk.beginCommandBuffer(vk.commandBuffer, &begin), "vkBeginCommandBuffer");
        if (ok)
        {
            Check(!renderer.RecordDraw(vk.commandBuffer, 0, frame), "RecordDraw refuses before the first RecordUploads");
            Check(!renderer.RecordUploads(vk.commandBuffer, 2), "RecordUploads refuses imageIndex >= imageCount");
            renderer.SetFogMask(nullptr, 1280, 7);          // fail closed: zero mask
            Check(renderer.RecordUploads(vk.commandBuffer, 1), "RecordUploads records the static and dynamic uploads");
            MinimapGpu::FrameParams bad = frame;
            bad.radiusPx = 10.0f;
            Check(!renderer.RecordDraw(vk.commandBuffer, 1, bad), "RecordDraw refuses radius 10");
            bad = frame;
            bad.playerX = std::nanf("");
            Check(!renderer.RecordDraw(vk.commandBuffer, 1, bad), "RecordDraw refuses a NaN player position");
            bad = frame;
            bad.markerCount = 3;
            Check(!renderer.RecordDraw(vk.commandBuffer, 1, bad), "RecordDraw refuses markers == nullptr with a count");
            Check(!renderer.RecordDraw(vk.commandBuffer, 5, frame), "RecordDraw refuses imageIndex >= imageCount");
            bad = frame;
            bad.altarZoneCount = 2;
            Check(!renderer.RecordDraw(vk.commandBuffer, 1, bad), "RecordDraw refuses altarZones == nullptr with a count");
            MinimapGpu::AltarZoneInput junk[4];
            junk[0].x = std::nanf(""); junk[0].halfExtent = 60.0f;
            junk[1].x = 100.0f; junk[1].z = 100.0f; junk[1].halfExtent = 0.0f;
            junk[2].x = 100.0f; junk[2].z = 100.0f; junk[2].halfExtent = 500.0f;
            junk[3].x = 100.0f; junk[3].z = 100.0f; junk[3].halfExtent = std::numeric_limits<float>::infinity();
            bad = frame;
            bad.altarZones = junk;
            bad.altarZoneCount = 4;
            Check(renderer.RecordDraw(vk.commandBuffer, 1, bad) && renderer.LastAltarCount() == 0,
                "RecordDraw skips invalid altar zones (NaN, 0, 500, inf) without failing the frame");
            VkOk(vk, vk.endCommandBuffer(vk.commandBuffer), "vkEndCommandBuffer");   // never submitted
        }
        renderer.Destroy();
        renderer.Destroy();                                  // idempotent
        Check(!renderer.Ready(), "Destroy twice is safe");
        DestroyTarget(vk, target);
    }

    // ------------------------------------------------------------------ pins and altar zones

    const std::uint8_t* PixelAt(const std::vector<std::uint8_t>& px, const RenderStats& st, int x, int y)
    {
        if (x < 0 || y < 0 || x >= static_cast<int>(st.width) || y >= static_cast<int>(st.height))
            return nullptr;
        return &px[(static_cast<std::size_t>(y) * st.width + static_cast<std::size_t>(x)) * 3u];
    }

    void Project(const Case& c, const RenderStats& st, float x, float z, float& px, float& py)
    {
        float sx = 0.0f, sy = 0.0f;
        MinimapCoords::WorldToScreenOffset(x, z, c.playerX, c.playerZ, st.unitsPerPixel, c.heading, sx, sy);
        px = st.centerX + sx;
        py = st.centerY + sy;
    }

    MinimapGpu::MarkerInput MakeMarker(float x, float z, MinimapGpu::MarkerKind kind, std::uint8_t flags)
    {
        MinimapGpu::MarkerInput m;
        m.x = x; m.z = z; m.kind = kind; m.key = 0; m.visibility = 2; m.markerFlags = flags;
        return m;
    }

    MinimapGpu::AltarZoneInput MakeZone(float x, float z, std::uint8_t level)
    {
        static const float kEdge[6] = { 0.0f, 40.0f, 80.0f, 120.0f, 160.0f, 160.0f };
        MinimapGpu::AltarZoneInput zone;
        zone.x = x; zone.z = z; zone.level = level; zone.halfExtent = kEdge[level] * 0.5f;
        return zone;
    }

    // Altar check 1: nothing outside the disc changes when the zones are added.
    void CheckAltarClip(const std::vector<std::uint8_t>& with, const std::vector<std::uint8_t>& without, const RenderStats& st, float R)
    {
        std::size_t changed = 0, outside = 0;
        for (std::uint32_t y = 0; y < st.height; ++y)
            for (std::uint32_t x = 0; x < st.width; ++x)
            {
                const float dx = x + 0.5f - st.centerX, dy = y + 0.5f - st.centerY;
                if (dx * dx + dy * dy <= (R + 0.5f) * (R + 0.5f))
                    continue;
                ++outside;
                const std::size_t i = (static_cast<std::size_t>(y) * st.width + x) * 3u;
                changed += (with[i] != without[i] || with[i + 1] != without[i + 1] || with[i + 2] != without[i + 2]) ? 1 : 0;
            }
        std::printf("  clip: %zu of %zu pixels outside r = R + 0.5 changed\n", changed, outside);
        Check(outside > 0 && changed == 0, "altar outlines never draw outside the disc");
    }

    // Altar check 2: dash centres on the corners and a gap half a period from them, for every
    // zone fully inside the disc. Run on both move frames, this proves the dashes are anchored.
    void CheckDashAnchoring(const Case& c, const RenderStats& st, const std::vector<std::uint8_t>& with, const std::vector<std::uint8_t>& without)
    {
        const float u = c.radiusPx / MinimapCoords::kDesignRadiusPx;
        const float R = c.radiusPx;
        int zonesChecked = 0, cornerOk = 0, gapOk = 0, points = 0;
        for (const MinimapGpu::AltarZoneInput& z : c.zones)
        {
            float zx = 0.0f, zy = 0.0f;
            Project(c, st, z.x, z.z, zx, zy);
            const float hPx = z.halfExtent / st.unitsPerPixel;
            const float d = std::hypot(zx - st.centerX, zy - st.centerY);
            if (hPx < 3.0f * u || d + 1.4143f * hPx > R - 1.5f * u - 4.0f * u)
                continue;
            ++zonesChecked;
            const float period = MinimapGpu::AltarDashPeriodPx(2.0f * hPx, u);
            const float halfPeriodWorld = 0.5f * period * st.unitsPerPixel;
            const float h = z.halfExtent;
            const float corners[4][2] = { { -h, -h }, { h, -h }, { h, h }, { -h, h } };
            for (int k = 0; k < 4; ++k)
            {
                ++points;
                float px = 0.0f, py = 0.0f;
                Project(c, st, z.x + corners[k][0], z.z + corners[k][1], px, py);
                int best = -255;
                for (int oy = -1; oy <= 1; ++oy)
                    for (int ox = -1; ox <= 1; ++ox)
                        if (const std::uint8_t* p = PixelAt(with, st, static_cast<int>(std::floor(px)) + ox, static_cast<int>(std::floor(py)) + oy))
                            best = (std::max)(best, static_cast<int>(p[0]) - static_cast<int>(p[1]));
                cornerOk += best >= 40 ? 1 : 0;
                if (best < 40)
                    std::printf("  corner %d of zone (%.1f, %.1f): R-G %d\n", k, z.x, z.z, best);
                // half a period from the corner along the edge towards the next corner
                const float* next = corners[(k + 1) % 4];
                const float ex = next[0] - corners[k][0], ez = next[1] - corners[k][1];
                const float len = std::hypot(ex, ez);
                Project(c, st, z.x + corners[k][0] + ex / len * halfPeriodWorld, z.z + corners[k][1] + ez / len * halfPeriodWorld, px, py);
                const std::uint8_t* a = PixelAt(with, st, static_cast<int>(std::floor(px)), static_cast<int>(std::floor(py)));
                const std::uint8_t* b = PixelAt(without, st, static_cast<int>(std::floor(px)), static_cast<int>(std::floor(py)));
                int diff = 255;
                if (a != nullptr && b != nullptr)
                    diff = (std::max)({ std::abs(a[0] - b[0]), std::abs(a[1] - b[1]), std::abs(a[2] - b[2]) });
                gapOk += diff <= 6 ? 1 : 0;
                if (diff > 6)
                    std::printf("  gap after corner %d of zone (%.1f, %.1f): diff %d\n", k, z.x, z.z, diff);
            }
        }
        std::printf("  dashes: %d zones inside, corners on a dash %d/%d, gaps half a period on %d/%d\n", zonesChecked, cornerOk, points, gapOk, points);
        Check(zonesChecked >= 2 && cornerOk == points && gapOk == points, ("dashes anchored to the corners in " + c.name).c_str());
    }

    // Pin check 3: the gold diamond sits at R - 10u in the waypoint's direction.
    void CheckRimClamp(const Case& c, const RenderStats& st, const std::vector<std::uint8_t>& with, const std::vector<std::uint8_t>& without,
        float waypointX, float waypointZ, float extraInset = 0.0f)
    {
        const float u = c.radiusPx / MinimapCoords::kDesignRadiusPx;
        const float R = c.radiusPx;
        double sx = 0.0, sy = 0.0;
        std::size_t n = 0;
        for (std::uint32_t y = 0; y < st.height; ++y)
            for (std::uint32_t x = 0; x < st.width; ++x)
            {
                const float dx = x + 0.5f - st.centerX, dy = y + 0.5f - st.centerY;
                const float r = std::sqrt(dx * dx + dy * dy);
                if (r < 0.5f * R || r > R - 6.0f * u)          // inside the rim band, without the chevron
                    continue;
                const std::size_t i = (static_cast<std::size_t>(y) * st.width + x) * 3u;
                const bool gold = std::abs(with[i] - 226) <= 30 && std::abs(with[i + 1] - 182) <= 30 && std::abs(with[i + 2] - 82) <= 30;
                const bool changed = std::abs(with[i] - without[i]) > 24 || std::abs(with[i + 1] - without[i + 1]) > 24 || std::abs(with[i + 2] - without[i + 2]) > 24;
                if (gold && changed)
                {
                    sx += dx;
                    sy += dy;
                    ++n;
                }
            }
        float ex = 0.0f, ey = 0.0f;
        Project(c, st, waypointX, waypointZ, ex, ey);
        const float expectAngle = std::atan2(ey - st.centerY, ex - st.centerX);
        const float mx = n ? static_cast<float>(sx / n) : 0.0f, my = n ? static_cast<float>(sy / n) : 0.0f;
        const float dist = std::hypot(mx, my);
        float dAngle = std::fabs(std::atan2(my, mx) - expectAngle);
        if (dAngle > 3.14159265f)
            dAngle = 6.28318531f - dAngle;
        const float rimR = R - (MinimapGpu::kPinRimInset + extraInset) * u;
        std::printf("  rim clamp: %zu gold px, centroid at r %.1f (want %.1f +- %.1f), angle off by %.2f deg\n", n, dist, rimR, 2.0f * u,
            dAngle * 57.2958f);
        Check(n > 20 && std::fabs(dist - rimR) <= 2.0f * u && dAngle * 57.2958f <= 3.0f, ("waypoint pinned to the rim in " + c.name).c_str());
    }

    void RunPinsAltars(Vk& vk, const Inputs& in, bool trialMemory, const std::string& dir)
    {
        std::printf("pins and altar zones -> %s\n", dir.c_str());
        CreateDirectoryA(dir.c_str(), nullptr);
        using MinimapGpu::MarkerKind;
        const std::uint8_t pinFlags = MinimapGpu::MarkerRimClamp | MinimapGpu::MarkerNoCap;
        const std::uint8_t waypointFlags = MinimapGpu::MarkerPulse | MinimapGpu::MarkerRimClamp;

        // pure helpers
        Check(std::fabs(MinimapGpu::PinBreath(0.0f)) < 1e-6f && std::fabs(MinimapGpu::PinBreath(0.9f) - 1.0f) < 1e-5f &&
            std::fabs(MinimapGpu::PinBreath(1.8f)) < 1e-5f && std::fabs(MinimapGpu::PinBreath(3600.0f * 1.8f + 0.45f) - 0.5f) < 1e-3f,
            "PinBreath: 0 at the wrap, 1 at half period, periodic over an hour");
        Check(std::fabs(MinimapGpu::AltarDashPeriodPx(36.92f, 1.0f) - 36.92f / 5.0f) < 1e-4f && std::fabs(MinimapGpu::AltarDashPeriodPx(10.0f, 1.0f) - 5.0f) < 1e-5f &&
            std::fabs(MinimapGpu::AltarDashPeriodPx(221.5f, 3.0f) - 221.5f / 9.0f) < 1e-4f,
            "AltarDashPeriodPx: whole number (>= 2) of periods per edge near 8u");

        // ---- pulse ----
        const float times[4] = { 0.0f, 0.45f, 0.9f, 1.35f };
        const char* timeNames[4] = { "t000", "t045", "t090", "t135" };
        for (int i = 0; i < 4; ++i)
        {
            Case c;
            c.name = std::string("pin_pulse_") + timeNames[i] + "_3x.png";
            c.radiusPx = 375.0f; c.pad = 40; c.timeSeconds = times[i];
            c.extraMarkers.push_back(MakeMarker(c.playerX + 60.0f, c.playerZ + 40.0f, MarkerKind::Waypoint, waypointFlags));
            Check(RenderCase(vk, in, c, trialMemory, dir), ("rendered " + c.name).c_str());
        }

        // ---- rim clamp, ticks and merge ----
        // The waypoint sits 21 degrees east of north, clear of the N badge (the spec's (0, 900) lies
        // exactly under the badge at every heading; pin_rim_north_badge_3x covers that case).
        const float wpX = 350.0f, wpZ = 900.0f;
        const auto rimCase = [&](const char* name, float heading, float radius, bool pulse, bool withWaypoint, bool withPins)
        {
            Case c;
            c.name = name; c.radiusPx = radius; c.pad = radius > 200.0f ? 40 : 0; c.heading = heading; c.timeSeconds = 0.9f;
            if (withWaypoint)
                c.extraMarkers.push_back(MakeMarker(c.playerX + wpX, c.playerZ + wpZ, MarkerKind::Waypoint,
                    pulse ? waypointFlags : static_cast<std::uint8_t>(MinimapGpu::MarkerRimClamp)));
            if (withPins)
            {
                const float offsets[5][2] = { { 900.0f, 0.0f }, { 905.0f, 40.0f }, { -700.0f, -700.0f }, { -1200.0f, 300.0f }, { 0.0f, -2000.0f } };
                for (const auto& o : offsets)
                    c.extraMarkers.push_back(MakeMarker(c.playerX + o[0], c.playerZ + o[1], MarkerKind::CustomPin, pinFlags));
            }
            return c;
        };
        const float headings[4] = { 0.0f, 0.6f, -2.1f, 3.1f };
        const char* headingNames[4] = { "pin_rim_h000_3x.png", "pin_rim_h060_3x.png", "pin_rim_hm210_3x.png", "pin_rim_h310_3x.png" };
        for (int i = 0; i < 4; ++i)
        {
            const Case c = rimCase(headingNames[i], headings[i], 375.0f, true, true, true);
            std::vector<std::uint8_t> with, without;
            RenderStats st, stBase;
            bool ok = RenderCase(vk, in, c, trialMemory, dir, &with, &st);
            Case twin = rimCase((std::string("ref_nowaypoint_") + headingNames[i]).c_str(), headings[i], 375.0f, true, false, true);
            ok = RenderCase(vk, in, twin, trialMemory, dir, &without, nullptr) && ok;
            Check(ok, ("rendered " + c.name).c_str());
            if (ok)
                CheckRimClamp(c, st, with, without, c.playerX + wpX, c.playerZ + wpZ);
            if (ok && i == 0)
            {
                Case bare = rimCase("ref_nopins_pin_rim_h000_3x.png", headings[i], 375.0f, true, false, false);
                ok = RenderCase(vk, in, bare, trialMemory, dir, nullptr, &stBase);
                // waypoint at the rim with Pulse at t 0.9: halo, glow, shadow, diamond, chevron (5);
                // pins: 3 candidates after the cap, (900,0) and (905,40) merge -> 2 ticks of diamond + chevron
                const std::uint32_t expected = stBase.sprites + 5u + 2u * 2u;
                std::printf("  sprites %u, without waypoint and pins %u, expected %u\n", st.sprites, stBase.sprites, expected);
                Check(ok && st.sprites == expected, "rim tick cap (3) and merge: 2 ticks plus the 5 waypoint layers");
            }
        }
        {
            const Case c = rimCase("pin_static_1x.png", 0.0f, 125.0f, false, true, true);
            Check(RenderCase(vk, in, c, trialMemory, dir), ("rendered " + c.name).c_str());
        }
        {
            // due north: the pin slides 6.5u further in under the N badge and its chevron fades out
            Case c = rimCase("pin_rim_north_badge_3x.png", 0.6f, 375.0f, true, false, false);
            c.extraMarkers.push_back(MakeMarker(c.playerX, c.playerZ + 900.0f, MarkerKind::Waypoint, waypointFlags));
            Case twin = rimCase("ref_nowaypoint_pin_rim_north_badge_3x.png", 0.6f, 375.0f, true, false, false);
            std::vector<std::uint8_t> with, without;
            RenderStats st;
            bool ok = RenderCase(vk, in, c, trialMemory, dir, &with, &st);
            ok = RenderCase(vk, in, twin, trialMemory, dir, &without) && ok;
            Check(ok, ("rendered " + c.name).c_str());
            if (ok)
                CheckRimClamp(c, st, with, without, c.playerX, c.playerZ + 900.0f, 6.5f);
        }

        // ---- altar zones ----
        const auto altarCase = [&](const std::string& name, float radius, int zoom, float heading, bool zones)
        {
            Case c;
            c.name = name; c.radiusPx = radius; c.pad = radius > 200.0f ? 40 : 0; c.zoomStep = zoom; c.heading = heading;
            if (zones)
            {
                c.zones.push_back(MakeZone(3746.25f, 1429.25f, 3));
                c.zones.push_back(MakeZone(3309.75f, 2430.75f, 3));
                c.zones.push_back(MakeZone(3746.0f - 150.0f, 1429.0f + 60.0f, 1));
                c.zones.push_back(MakeZone(3746.0f + 130.0f, 1429.0f - 90.0f, 2));
                c.zones.push_back(MakeZone(3746.0f + 330.0f, 1429.0f + 200.0f, 4));
            }
            return c;
        };
        {
            std::vector<std::uint8_t> with, without;
            RenderStats st;
            bool ok = RenderCase(vk, in, altarCase("altars_3x.png", 375.0f, 0, -2.10f, true), trialMemory, dir, &with, &st);
            ok = RenderCase(vk, in, altarCase("ref_nozones_altars_3x.png", 375.0f, 0, -2.10f, false), trialMemory, dir, &without) && ok;
            Check(ok, "rendered altars_3x.png");
            if (ok)
                CheckAltarClip(with, without, st, 375.0f);
        }
        {
            RenderStats st;
            Check(RenderCase(vk, in, altarCase("altars_h000_1x.png", 125.0f, 0, 0.0f, true), trialMemory, dir, nullptr, &st) && st.altars == 4,
                "altars_h000_1x: 4 outlines (the far L3 is outside the disc)");
            Check(RenderCase(vk, in, altarCase("altars_zoom_in3_1x.png", 125.0f, 3, -2.10f, true), trialMemory, dir, nullptr, &st),
                "rendered altars_zoom_in3_1x.png");
            Check(RenderCase(vk, in, altarCase("altars_zoom_out3_1x.png", 125.0f, -3, -2.10f, true), trialMemory, dir, nullptr, &st) && st.altars == 3,
                "altars_zoom_out3_1x: 3 outlines (L1 below 3u is skipped)");
        }
        {
            float dx = 0.0f, dz = 0.0f;
            if (FindDeadlyDemo(in, 3746.0f, 1429.0f, dx, dz))
            {
                Case c;
                c.name = "altars_shroud_3x.png"; c.radiusPx = 375.0f; c.pad = 40;
                c.playerX = dx; c.playerZ = dz;
                c.flags |= MinimapGpu::FrameIgnoreFogForShroud;
                c.zones.push_back(MakeZone(dx, dz, 3));
                c.zones.push_back(MakeZone(dx + 150.0f, dz - 110.0f, 2));
                float px = 0.0f, pz = 0.0f;                     // over the purple shroud below the player
                MinimapCoords::ScreenOffsetToWorld(70.0f, 260.0f, dx, dz, MinimapCoords::UnitsPerScreenPixel(375.0f, 0), c.heading, px, pz);
                c.zones.push_back(MakeZone(px, pz, 2));
                Check(RenderCase(vk, in, c, trialMemory, dir), ("rendered " + c.name).c_str());
            }
        }
        {
            Case a = altarCase("altars_move_a_3x.png", 375.0f, 0, -2.10f, true);
            Case b = altarCase("altars_move_b_3x.png", 375.0f, 0, -2.10f + 0.35f, true);
            b.playerX += 3.7f; b.playerZ -= 2.9f;
            for (Case* c : { &a, &b })
            {
                Case bare = *c;
                bare.zones.clear();
                bare.name = "ref_nozones_" + c->name;
                std::vector<std::uint8_t> with, without;
                RenderStats st;
                bool ok = RenderCase(vk, in, *c, trialMemory, dir, &with, &st);
                ok = RenderCase(vk, in, bare, trialMemory, dir, &without) && ok;
                Check(ok, ("rendered " + c->name).c_str());
                if (ok)
                    CheckDashAnchoring(*c, st, with, without);
            }
        }

        // ---- everything together at the in-game size, with the dump markers (visual review) ----
        for (int scale = 1; scale <= 3; scale += 2)
        {
            Case c = altarCase(scale == 1 ? "combined_1x.png" : "combined_3x.png", 125.0f * scale, 0, -2.10f, true);
            c.timeSeconds = 0.6f;
            c.extraMarkers.push_back(MakeMarker(c.playerX + 90.0f, c.playerZ - 140.0f, MarkerKind::Waypoint, waypointFlags));
            c.extraMarkers.push_back(MakeMarker(c.playerX - 60.0f, c.playerZ - 120.0f, MarkerKind::CustomPin, pinFlags));
            c.extraMarkers.push_back(MakeMarker(c.playerX + 900.0f, c.playerZ, MarkerKind::CustomPin, pinFlags));
            c.extraMarkers.push_back(MakeMarker(c.playerX - 700.0f, c.playerZ - 700.0f, MarkerKind::CustomPin, pinFlags));
            Check(RenderCase(vk, in, c, trialMemory, dir), ("rendered " + c.name).c_str());
            Case farCase = c;
            farCase.name = scale == 1 ? "combined_far_waypoint_1x.png" : "combined_far_waypoint_3x.png";
            farCase.extraMarkers[farCase.extraMarkers.size() - 4] = MakeMarker(c.playerX - 1500.0f, c.playerZ + 2200.0f, MarkerKind::Waypoint, waypointFlags);
            Check(RenderCase(vk, in, farCase, trialMemory, dir), ("rendered " + farCase.name).c_str());
        }
    }

    // ------------------------------------------------------------------ loot menu

    struct MenuCase
    {
        std::string name;                        // file name without the _<height>p.png suffix
        LONG enabled = 0x6, available = 0xF, effective = 0x6, reasons = 0, mode = EmbervaleLoot::kModeSolo;
        bool heartbeatStale = false;
        bool open = true;
        int selected = 0;
        bool fallbackInput = false;
        bool drawMinimap = false;
        bool fullFrame = false;                  // write the whole frame (placement), else a crop around the panel
        int flashRow = -1;                       // a refused toggle on this row just now
        int pressRow = -1;                       // an accepted toggle on this row just now (not acknowledged yet)
        int passes = 2;                          // frames to render; more for --bench
        float background[3] = { 58.0f / 255.0f, 66.0f / 255.0f, 60.0f / 255.0f };   // sRGB
    };

    // Labels with a non-ASCII character (umlaut, sharp s, ellipsis, en dash).
    bool LabelHasNonAscii(std::uint16_t id)
    {
        const std::wstring text = MenuLabels::LabelText(static_cast<MenuLabels::LabelId>(id), VK_F9);
        for (wchar_t ch : text)
            if (ch > 127)
                return true;
        return false;
    }

    bool RenderMenuCase(Vk& vk, const Inputs& in, const MenuCase& mc, std::uint32_t width, std::uint32_t height, bool trialMemory, const std::string& outDir,
        DecodedImage* outDecoded = nullptr)
    {
        char suffix[32];
        std::snprintf(suffix, sizeof(suffix), "_%up.png", height);
        const std::string fileName = mc.name + suffix;
        std::printf("menu case %s: %ux%u\n", fileName.c_str(), width, height);

        // Labels as the loader thread would publish them for this height.
        std::string bakeError;
        std::shared_ptr<MenuLabels::LabelSet> baked = MenuLabels::Bake(height, VK_F9, &bakeError);
        Check(baked != nullptr, ("labels baked (" + (baked != nullptr ? std::string("ok") : bakeError) + ")").c_str());
        if (baked == nullptr)
            return false;
        std::printf("  labels: face %ls, px title %u row %u sub %u state %u small %u, atlas rows %u, %.1f ms, fallback %u, missing %u\n",
            baked->face, baked->rolePx[0], baked->rolePx[1], baked->rolePx[2], baked->rolePx[3], baked->rolePx[4], baked->usedHeight,
            baked->bakeMs, baked->fallbackLabels, baked->missingGlyphLabels);
        bool allPresent = true, nonAsciiOk = true;
        for (std::uint16_t id = 0; id < MenuLabels::kLabelCount; ++id)
        {
            const MenuLabels::LabelRect& r = baked->rects[id];
            allPresent &= r.present && r.inkRight > r.inkLeft;
            if (LabelHasNonAscii(id))
                nonAsciiOk &= r.present && r.glyphsOk;
        }
        Check(allPresent, "every label strip has ink");
        Check(nonAsciiOk, "strips with umlauts, sharp s, ellipsis or en dash have full glyph coverage");
        Check(baked->missingGlyphLabels == 0, "no label without glyph coverage");
        // Only German letters, en dash and ellipsis beyond ASCII (catches UTF-8 read as ANSI).
        bool textClean = true;
        for (std::uint16_t id = 0; id < MenuLabels::kLabelCount; ++id)
            for (wchar_t ch : MenuLabels::LabelText(static_cast<MenuLabels::LabelId>(id), VK_F9))
                textClean &= ch < 128 || ch == 0xE4 || ch == 0xF6 || ch == 0xFC || ch == 0xC4 || ch == 0xD6 || ch == 0xDC ||
                    ch == 0xDF || ch == 0x2013 || ch == 0x2026;
        Check(textClean, "label text holds only ASCII, umlauts, sharp s, en dash and ellipsis");
        MenuLabels::Publish(std::move(baked));

        // Menu state exactly as the loot mod would publish it.
        const std::uint32_t now = 100000;
        static EmbervaleLoot::LootShared shared;  // 64-byte aligned
        std::memset(&shared, 0, sizeof(shared));
        shared.magic = EmbervaleLoot::kMagic;
        shared.layout = EmbervaleLoot::kLayout;
        shared.size = static_cast<LONG>(sizeof(EmbervaleLoot::LootShared));
        shared.lootHeartbeat = static_cast<LONG>(mc.heartbeatStale ? now - 10000 : now - 120);
        shared.enabledMask = mc.enabled;
        shared.availableMask = mc.available;
        shared.effectiveMask = mc.effective;
        shared.reasons = mc.reasons;
        shared.mode = mc.mode;
        LootMenu::MenuCore core;
        core.SetInputKind(mc.fallbackInput ? LootMenu::InputKind::Fallback : LootMenu::InputKind::Subclass);
        core.ReadShared(&shared, now);
        if (mc.open)
            core.Open(now);
        core.Select(mc.selected);
        if (mc.flashRow >= 0)
            core.Toggle(mc.flashRow, now - 50, &shared);
        if (mc.pressRow >= 0)
        {
            Check(core.Toggle(mc.pressRow, now - 200, &shared) && shared.toggleRequests[mc.pressRow] == 1,
                "a row without effect accepts a press");
            core.Tick(now - 200, false, true, false); // the next frame starts the knob's slide (done by now)
        }
        core.Tick(now, false, true, false);

        Target target;
        const OutputMode output = g_output;
        if (!CreateTarget(vk, target, width, height, output.format))
        {
            DestroyTarget(vk, target);
            return false;
        }
        MinimapGpu::DeviceApi api;
        if (!MinimapGpu::LoadDeviceApi(api, vk.device, reinterpret_cast<MinimapGpu::GetDeviceProcAddrFn>(vk.getDeviceProcAddr)))
        {
            DestroyTarget(vk, target);
            return false;
        }
        MinimapGpu::TargetInfo info;
        info.device = vk.device;
        info.queueFamilyIndex = vk.queueFamily;
        info.renderPass = target.renderPass;
        info.colorFormat = output.format;
        info.hdr10 = output.hdr10;
        info.width = width;
        info.height = height;
        info.imageCount = 1;
        if (!trialMemory)
            info.memoryProperties = &vk.memory;

        // Minimap at the default bottom-right spot, scaled like the game (uiScale = height / 1080).
        const float u = static_cast<float>(height) / 1080.0f;
        MinimapGpu::Renderer minimap;
        MinimapGpu::FrameParams frame;
        float mapX0 = 0, mapY0 = 0, mapX1 = 0, mapY1 = 0;
        if (mc.drawMinimap)
        {
            MinimapGpu::StaticData data;
            data.mapRgba = in.map.data();
            data.mapSize = in.mapSize;
            if (!in.height.empty())
            {
                data.height = in.height.data();
                data.heightSize = 1280;
                data.heightMin = in.heightMin;
                data.heightMax = in.heightMax;
            }
            if (!in.shroudLevel.empty())
            {
                data.shroudLevel = in.shroudLevel.data();
                data.shroudSize = 1280;
            }
            data.icons = in.icons.data();
            data.iconCount = static_cast<std::uint32_t>(in.icons.size());
            data.removeIconBackplates = true;
            if (!in.arrow.empty())
            {
                data.arrowRgba = in.arrow.data();
                data.arrowSize = 512;
            }
            if (!minimap.Create(api, info, data, &TestLog))
            {
                Check(false, "minimap renderer created");
                DestroyTarget(vk, target);
                return false;
            }
            minimap.SetHdrWhite(g_hdrWhite);
            frame.radiusPx = 125.0f * u;
            frame.centerX = static_cast<float>(width) - (58.0f + 12.0f + 125.0f) * u;
            frame.centerY = static_cast<float>(height) - (70.0f + 12.0f + 125.0f) * u;
            frame.playerX = 3746.0f;
            frame.playerZ = 1429.0f;
            frame.headingRad = -2.10f;
            frame.unitsPerPixel = MinimapCoords::UnitsPerScreenPixel(frame.radiusPx, 0);
            frame.flags = MinimapGpu::FrameShowHintMarkers;
            frame.markers = in.markers.data();
            frame.markerCount = static_cast<std::uint32_t>(in.markers.size());
            const float extent = frame.radiusPx + 16.0f * u;   // disc + frame + shadow
            mapX0 = frame.centerX - extent; mapX1 = frame.centerX + extent;
            mapY0 = frame.centerY - extent; mapY1 = frame.centerY + extent;
        }

        MinimapGpu::MenuRenderer menu;
        const bool menuCreated = menu.Create(api, info, &TestLog);
        Check(menuCreated, "MenuRenderer created");
        if (!menuCreated)
        {
            minimap.Destroy();
            DestroyTarget(vk, target);
            return false;
        }

        menu.SetHdrWhite(g_hdrWhite);

        LootMenu::MenuFrame menuFrame;
        bool built = false;
        bool ok = true;
        double recordMs = 0.0;
        std::vector<double> passMs;
        for (int pass = 0; pass < mc.passes && ok; ++pass)
        {
            ok = BeginCommands(vk);
            if (!ok)
                break;
            RecordClear(vk, target, ClearValue(output, mc.background, g_hdrWhite));

            // Integration order: uploads outside the pass, the frame built from the uploaded
            // labels, minimap first, menu last. A closed menu records and uploads nothing.
            const auto r0 = std::chrono::steady_clock::now();
            if (mc.drawMinimap)
            {
                minimap.SetFlameLevel(5);
                minimap.SetFogMask(in.fog.data(), 1280, 1);
                ok = ok && minimap.RecordUploads(vk.commandBuffer, 0);
            }
            if (mc.open)
                ok = ok && menu.RecordUploads(vk.commandBuffer, 0);
            LootMenu::MenuViewport vp;
            vp.width = width;
            vp.height = height;
            vp.minimapVisible = mc.drawMinimap;
            vp.mapX0 = mapX0; vp.mapY0 = mapY0; vp.mapX1 = mapX1; vp.mapY1 = mapY1;
            vp.placeRight = true;
            vp.placeBottom = true;
            vp.labels = menu.UploadedLabels();
            vp.nowMs = now;
            // Closed: the integration API builds nothing (the global menu is never opened here).
            built = mc.open ? LootMenu::BuildFrame(core, vp, menuFrame) : LootMenu::BuildMenuFrame(vp, menuFrame);
            VkRenderPassBeginInfo rp{};
            rp.renderPass = target.renderPass;
            rp.framebuffer = target.framebuffer;
            rp.renderArea.extent.width = width;
            rp.renderArea.extent.height = height;
            WriteTimestamp(vk, 0);
            vk.cmdBeginRenderPass(vk.commandBuffer, &rp, VK_SUBPASS_CONTENTS_INLINE);
            if (ok && mc.drawMinimap)
                ok = minimap.RecordDraw(vk.commandBuffer, 0, frame);
            if (ok && built)
                ok = menu.RecordDraw(vk.commandBuffer, 0, menuFrame);
            vk.cmdEndRenderPass(vk.commandBuffer);
            WriteTimestamp(vk, 1);
            recordMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - r0).count();

            RecordReadback(vk, target);
            ok = VkOk(vk, vk.endCommandBuffer(vk.commandBuffer), "vkEndCommandBuffer") && ok;
            if (!ok)
                break;
            ok = SubmitAndWait(vk);
            if (ok && pass > 0)
                passMs.push_back(TimestampMs(vk));
            if (mc.open && pass == 0)
                Check(menu.UploadedLabels() != nullptr, "labels uploaded in the first frame");
        }
        if (!ok)
            Check(false, "menu frame recorded and submitted");
        std::printf("  record %.2f ms, menu sprites %u (text %u, drawn %u), scale %.3f, panel %.0f,%.0f-%.0f,%.0f\n", recordMs, menuFrame.count,
            menuFrame.textSprites, menu.LastSpriteCount(), menuFrame.scale, menuFrame.panelX0, menuFrame.panelY0, menuFrame.panelX1, menuFrame.panelY1);
        if (!passMs.empty())
        {
            std::sort(passMs.begin(), passMs.end());
            std::printf("  render pass on the GPU, median %.4f ms, 95 %% below %.4f ms (%zu frames, %s)\n", passMs[passMs.size() / 2],
                passMs[passMs.size() * 95 / 100], passMs.size(), output.name);
        }

        DecodedImage image;
        const std::vector<std::uint8_t>& rgb = image.rgb8;
        if (ok && outDecoded == nullptr)
        {
            const std::size_t count = static_cast<std::size_t>(width) * height;
            image = Decode(output, target.mapped, count, g_hdrWhite);
            std::size_t untouched = 0;
            for (std::size_t i = 0; i < count; ++i)
                untouched += (rgb[i * 3] == 58 && rgb[i * 3 + 1] == 66 && rgb[i * 3 + 2] == 60) ? 1 : 0;
            std::printf("  raw pixels %016llx\n", image.hash);
            Check(image.opaque, "swapchain alpha preserved (all 1.0)");
            if (!mc.open)
            {
                Check(!built && menuFrame.count == 0, "closed menu builds no frame");
                Check(untouched == count, "closed menu leaves every pixel untouched");
            }
            else
            {
                Check(built && !menuFrame.truncated && menuFrame.count <= LootMenu::kMaxMenuSprites, "frame built within 64 sprites");
                Check(menu.LastSpriteCount() == menuFrame.count, "every sprite drawn (text included)");
                Check(menuFrame.boundsX0 >= 0.0f && menuFrame.boundsY0 >= 0.0f && menuFrame.boundsX1 <= width && menuFrame.boundsY1 <= height,
                    "panel (with shadow) fully on screen");
                const float expectW = std::floor(560.0f * menuFrame.scale + 0.5f), expectH = std::floor(330.0f * menuFrame.scale + 0.5f);
                Check(std::fabs((menuFrame.panelX1 - menuFrame.panelX0) - expectW) < 0.5f && std::fabs((menuFrame.panelY1 - menuFrame.panelY0) - expectH) < 0.5f,
                    "panel is 560 x 330 x s");
                if (mc.drawMinimap)
                {
                    const bool intersects = menuFrame.panelX0 < mapX1 && menuFrame.panelX1 > mapX0 && menuFrame.panelY0 < mapY1 && menuFrame.panelY1 > mapY0;
                    Check(!intersects, "panel does not intersect the minimap rectangle");
                }
                // Parchment near the left edge at mid height, dark ink in the title area.
                const auto at = [&](float x, float y) { return &rgb[(static_cast<std::size_t>(y) * width + static_cast<std::size_t>(x)) * 3u]; };
                const std::uint8_t* paper = at(menuFrame.panelX0 + 10.0f * menuFrame.scale, menuFrame.panelY0 + 72.0f * menuFrame.scale);
                Check(paper[0] > 190 && paper[1] > 170 && paper[2] > 120, "parchment fill visible");
                std::size_t ink = 0;
                for (float y = menuFrame.panelY0 + 12.0f * menuFrame.scale; y < menuFrame.panelY0 + 46.0f * menuFrame.scale; y += 1.0f)
                    for (float x = menuFrame.panelX0 + 20.0f * menuFrame.scale; x < menuFrame.panelX0 + 260.0f * menuFrame.scale; x += 1.0f)
                        ink += at(x, y)[0] < 110 ? 1 : 0;
                Check(ink > static_cast<std::size_t>(200.0f * menuFrame.scale * menuFrame.scale), "title text drawn (dark ink pixels)");
            }

            // Output: the whole frame for placement cases, else a crop around the panel.
            const std::wstring path = Widen(outDir + "\\" + fileName);
            if (mc.fullFrame)
                Check(MinimapTools::WritePng(path, width, height, 3, rgb.data()), ("wrote " + fileName).c_str());
            else
            {
                float cx0 = menuFrame.boundsX0, cy0 = menuFrame.boundsY0, cx1 = menuFrame.boundsX1, cy1 = menuFrame.boundsY1;
                if (!mc.open)
                {
                    LootMenu::MenuViewport vp;
                    vp.width = width;
                    vp.height = height;
                    float s = 1.0f;
                    LootMenu::PanelPlacement(vp, s, cx0, cy0, cx1, cy1);
                }
                const std::uint32_t x0 = static_cast<std::uint32_t>((std::max)(0.0f, std::floor(cx0) - 12.0f));
                const std::uint32_t y0 = static_cast<std::uint32_t>((std::max)(0.0f, std::floor(cy0) - 12.0f));
                const std::uint32_t x1 = static_cast<std::uint32_t>((std::min)(static_cast<float>(width), std::ceil(cx1) + 12.0f));
                const std::uint32_t y1 = static_cast<std::uint32_t>((std::min)(static_cast<float>(height), std::ceil(cy1) + 12.0f));
                std::vector<std::uint8_t> crop(static_cast<std::size_t>(x1 - x0) * (y1 - y0) * 3u);
                for (std::uint32_t y = y0; y < y1; ++y)
                    std::memcpy(&crop[static_cast<std::size_t>(y - y0) * (x1 - x0) * 3u], &rgb[(static_cast<std::size_t>(y) * width + x0) * 3u], static_cast<std::size_t>(x1 - x0) * 3u);
                Check(MinimapTools::WritePng(path, x1 - x0, y1 - y0, 3, crop.data()), ("wrote " + fileName + " (crop)").c_str());
            }
        }

        if (ok && outDecoded != nullptr)
            *outDecoded = Decode(output, target.mapped, static_cast<std::size_t>(width) * height, g_hdrWhite);

        vk.deviceWaitIdle(vk.device);
        menu.Destroy();
        minimap.Destroy();
        DestroyTarget(vk, target);
        MenuLabels::ResetPublished();
        if (ok && output.hdr10 && outDecoded == nullptr && !vk.deviceLost)
        {
            DecodedImage sdr;
            g_output = kOutputModes[0];
            ok = RenderMenuCase(vk, in, mc, width, height, trialMemory, outDir, &sdr);
            g_output = output;
            CompareWithSdr(fileName, sdr, image, mc.background);
        }
        return ok && !vk.deviceLost;
    }

    // ------------------------------------------------------------------ HDR10

    // Boxes (sprite mode 8) with known colours: the 10-bit codes in the middle of each.
    bool RenderPatches(Vk& vk, const float (*colors)[4], std::uint32_t count, const float background[3], float white, std::vector<std::uint32_t>& out)
    {
        const std::uint32_t width = 32 * count, height = 32;
        Target target;
        MinimapGpu::DeviceApi api;
        MinimapGpu::MenuRenderer menu;
        bool ok = CreateTarget(vk, target, width, height, g_output.format) &&
            MinimapGpu::LoadDeviceApi(api, vk.device, reinterpret_cast<MinimapGpu::GetDeviceProcAddrFn>(vk.getDeviceProcAddr));
        MinimapGpu::TargetInfo info;
        info.device = vk.device;
        info.queueFamilyIndex = vk.queueFamily;
        info.renderPass = target.renderPass;
        info.colorFormat = g_output.format;
        info.hdr10 = g_output.hdr10;
        info.width = width;
        info.height = height;
        info.imageCount = 1;
        info.memoryProperties = &vk.memory;
        ok = ok && menu.Create(api, info, nullptr);
        menu.SetHdrWhite(white);
        LootMenu::MenuFrame frame;
        for (std::uint32_t i = 0; i < count; ++i)
        {
            LootMenu::MenuSprite& s = frame.sprites[frame.count++];
            s.mode = 8;
            s.rect[0] = 32.0f * i + 16.0f; s.rect[1] = 16.0f; s.rect[2] = s.rect[3] = 14.0f;
            s.uv[0] = s.uv[1] = 12.0f;
            std::copy(colors[i], colors[i] + 4, s.color);
        }
        ok = ok && BeginCommands(vk);
        if (ok)
        {
            RecordClear(vk, target, ClearValue(g_output, background, white));
            ok = menu.RecordUploads(vk.commandBuffer, 0);
            VkRenderPassBeginInfo rp{};
            rp.renderPass = target.renderPass;
            rp.framebuffer = target.framebuffer;
            rp.renderArea.extent.width = width;
            rp.renderArea.extent.height = height;
            vk.cmdBeginRenderPass(vk.commandBuffer, &rp, VK_SUBPASS_CONTENTS_INLINE);
            ok = menu.RecordDraw(vk.commandBuffer, 0, frame) && ok;
            vk.cmdEndRenderPass(vk.commandBuffer);
            RecordReadback(vk, target);
            ok = VkOk(vk, vk.endCommandBuffer(vk.commandBuffer), "vkEndCommandBuffer") && ok && SubmitAndWait(vk);
        }
        out.clear();
        if (ok)
            for (std::uint32_t i = 0; i < count; ++i)
                out.push_back(static_cast<const std::uint32_t*>(target.mapped)[16 * width + 32 * i + 16]);
        menu.Destroy();
        DestroyTarget(vk, target);
        return ok;
    }

    bool CodesNear(std::uint32_t pixel, int r, int g, int b)
    {
        int c[3] = { static_cast<int>(pixel & 1023), static_cast<int>((pixel >> 10) & 1023), static_cast<int>((pixel >> 20) & 1023) };
        if (g_output.format == VK_FORMAT_A2R10G10B10_UNORM_PACK32)
            std::swap(c[0], c[2]);
        const bool ok = std::abs(c[0] - r) <= 1 && std::abs(c[1] - g) <= 1 && std::abs(c[2] - b) <= 1 && (pixel >> 30) == 3;
        if (!ok)
            std::printf("  codes %d/%d/%d alpha %u, want %d/%d/%d\n", c[0], c[1], c[2], pixel >> 30, r, g, b);
        return ok;
    }

    void RunHdrPatches(Vk& vk)
    {
        std::printf("HDR10 colour patches (%s)\n", g_output.name);
        const float black[3] = {};
        const float colors[8][4] = { { 1, 1, 1, 1 }, { 0, 0, 0, 1 }, { 1, 0, 0, 1 }, { 0, 1, 0, 1 }, { 0, 0, 1, 1 },
            { 236 / 255.0f, 218 / 255.0f, 176 / 255.0f, 1 }, { 178 / 255.0f, 140 / 255.0f, 88 / 255.0f, 1 }, { 46 / 255.0f, 26 / 255.0f, 12 / 255.0f, 1 } };
        // White, black, red, green, blue, parchment, gold, ink at 250 nits.
        const int codes[8][3] = { { 616, 616, 616 }, { 0, 0, 0 }, { 567, 352, 239 }, { 500, 607, 374 }, { 313, 215, 605 },
            { 589, 579, 535 }, { 512, 481, 400 }, { 256, 215, 161 } };
        std::vector<std::uint32_t> px;
        bool ok = RenderPatches(vk, colors, 8, black, 250.0f, px);
        for (std::size_t i = 0; i < px.size(); ++i)
            ok = CodesNear(px[i], codes[i][0], codes[i][1], codes[i][2]) && ok;
        Check(ok && px.size() == 8, "opaque colours at 250 nits have the reference codes (+-1)");
        for (std::size_t i = 0; i < px.size() && i < 1; ++i)
            std::printf("  white is %.1f nits\n", NitsFromPq((px[0] & 1023) / 1023.0));

        const struct { float white; int code; } whites[] = { { 80.0f, 497 }, { 203.0f, 594 }, { 400.0f, 668 }, { 20.0f, 497 }, { 10000.0f, 668 }, { std::nanf(""), 616 } };
        ok = true;
        for (const auto& w : whites)
            ok = RenderPatches(vk, colors, 1, black, w.white, px) && px.size() == 1 && CodesNear(px[0], w.code, w.code, w.code) && ok;
        Check(ok, "white level: 80, 203 and 400 nits; 20, 10,000 and NaN are limited");

        // A colour over itself stays the same whatever the coverage; alpha 0 changes nothing.
        ok = true;
        for (int i = 0; i < 8; ++i)
        {
            float same[4][4];
            const float alphas[4] = { 0.0f, 0.02f, 0.5f, 0.998f };
            for (int k = 0; k < 4; ++k)
            {
                std::copy(colors[i], colors[i] + 3, same[k]);
                same[k][3] = alphas[k];
            }
            ok = RenderPatches(vk, same, 4, colors[i], 250.0f, px) && px.size() == 4 && ok;
            for (std::uint32_t p : px)
                ok = CodesNear(p, codes[i][0], codes[i][1], codes[i][2]) && ok;
        }
        Check(ok, "a translucent colour over itself keeps its codes (+-1)");
    }

    // SDR over black and over white gives the overlay's colour and its transparency, so the
    // gamma-space result is known over every backdrop, also over ones brighter than white.
    void RunHdrBackdrops(Vk& vk, const Inputs& in, bool trialMemory, const std::string& dir, bool withMenu)
    {
        CreateDirectoryA(dir.c_str(), nullptr);
        const OutputMode hdrMode = g_output;
        const struct { const char* name; float srgb[3]; } backdrops[] = {
            { "black", { 0, 0, 0 } }, { "night", { 0.08f, 0.09f, 0.13f } }, { "grey", { 0.5f, 0.5f, 0.5f } }, { "snow", { 0.92f, 0.94f, 0.97f } },
            { "sky", { 0.42f, 0.63f, 0.95f } }, { "fire", { 0.97f, 0.45f, 0.10f } }, { "grass", { 0.25f, 0.48f, 0.12f } },
            { "sun1000", { 1.83f, 1.83f, 1.78f } } };        // about 1000 nits at 250 nits white
        const auto render = [&](const OutputMode& mode, int scene, const float background[3], const std::string& label, DecodedImage& out)
        {
            g_output = mode;
            bool ok = false;
            if (scene < 2)
            {
                Case c;
                c.name = "backdrop_" + label;
                c.radiusPx = scene == 0 ? 125.0f : 375.0f;
                c.pad = scene == 0 ? 0 : 40;
                c.timeSeconds = 0.6f;
                c.zones.push_back(MakeZone(3746.25f, 1429.25f, 3));
                c.extraMarkers.push_back(MakeMarker(c.playerX + 900.0f, c.playerZ, MinimapGpu::MarkerKind::Waypoint,
                    MinimapGpu::MarkerPulse | MinimapGpu::MarkerRimClamp));
                std::copy(background, background + 3, c.background);
                ok = RenderCase(vk, in, c, trialMemory, dir, nullptr, nullptr, &out);
            }
            else
            {
                MenuCase mc;
                mc.name = "backdrop_" + label;
                mc.drawMinimap = true;
                std::copy(background, background + 3, mc.background);
                ok = RenderMenuCase(vk, in, mc, 2560, 1440, trialMemory, dir, &out);
            }
            g_output = hdrMode;
            return ok;
        };
        const char* sceneNames[3] = { "map_1x", "map_3x", "menu_1440p" };
        for (int scene = 0; scene < (withMenu ? 3 : 2); ++scene)
        {
            const float black[3] = {}, white[3] = { 1, 1, 1 };
            DecodedImage overBlack, overWhite;
            if (!render(kOutputModes[0], scene, black, std::string(sceneNames[scene]) + "_sdr_black.png", overBlack) ||
                !render(kOutputModes[0], scene, white, std::string(sceneNames[scene]) + "_sdr_white.png", overWhite) ||
                overBlack.rgb.size() != overWhite.rgb.size())
            {
                Check(false, "SDR renders over black and white");
                return;
            }
            std::vector<std::uint8_t> drawn(overBlack.rgb.size() / 3), edge(drawn.size());
            for (std::size_t i = 0; i < drawn.size(); ++i)
            {
                const float through = (overWhite.rgb[i * 3 + 1] - overBlack.rgb[i * 3 + 1]) / 255.0f;
                drawn[i] = through < 0.998f ? 1 : 0;
                edge[i] = drawn[i] != 0 && through > 0.002f ? 1 : 0;
            }
            for (const auto& b : backdrops)
            {
                DecodedImage hdr;
                const std::string label = std::string(sceneNames[scene]) + "_" + b.name;
                if (!render(hdrMode, scene, b.srgb, label + ".png", hdr) || hdr.rgb.size() != overBlack.rgb.size())
                {
                    Check(false, ("rendered " + label).c_str());
                    continue;
                }
                std::vector<float> expected(overBlack.rgb.size());
                for (std::size_t i = 0; i < expected.size(); ++i)
                    expected[i] = overBlack.rgb[i] + (overWhite.rgb[i] - overBlack.rgb[i]) * b.srgb[i % 3];
                PrintError((label + ", everything drawn").c_str(), CompareImages(expected, hdr.rgb, drawn));
                const ImageError e = CompareImages(expected, hdr.rgb, edge);
                PrintError((label + ", translucent only").c_str(), e);
                Check(hdr.opaque, ("alpha preserved in " + label).c_str());
                // The coverage is fitted to backdrops up to white. The brighter one is 1.83 times
                // as high in gamma space, so its limit is 12 % of that.
                const bool bright = b.srgb[0] > 1.0f;
                Check(bright ? e.p99 <= 56.0 : e.p99 <= 16.0 && e.over24 <= 0.2, ("translucent parts look like SDR over " + label).c_str());
            }
        }
    }

    void RunMenuCases(Vk& vk, const Inputs& in, bool trialMemory, const std::string& dir)
    {
        CreateDirectoryA(dir.c_str(), nullptr);
        std::vector<MenuCase> cases;
        MenuCase c;
        c = MenuCase{}; c.name = "menu_closed"; c.open = false; cases.push_back(c);
        c = MenuCase{}; c.name = "menu_all_off_sel1"; c.enabled = 0; c.effective = 0; c.selected = 0; cases.push_back(c);
        c = MenuCase{}; c.name = "menu_defaults_sel3"; c.selected = 2; cases.push_back(c);
        c = MenuCase{}; c.name = "menu_ground_on_sel2"; c.enabled = 0x7; c.effective = 0x7; c.selected = 1; cases.push_back(c);
        // mixed: rows 1/2 available, row 3 failed check (reason 2), row 4 unsafe (reason 5), a refused toggle on row 4
        c = MenuCase{}; c.name = "menu_mixed_locked_sel4"; c.enabled = 0xB; c.available = 0x3; c.effective = 0x3;
        c.reasons = (EmbervaleLoot::kReasonSiteFailed << 8) | (EmbervaleLoot::kReasonUnsafe << 12); c.mode = EmbervaleLoot::kModeHost;
        c.selected = 3; c.flashRow = 3; cases.push_back(c);
        c = MenuCase{}; c.name = "menu_client"; c.available = 0; c.effective = 0; c.reasons = 0x1111; c.mode = EmbervaleLoot::kModeClient; cases.push_back(c);
        // 9.9: no effect right now, but every row keeps its colours and can be switched
        c = MenuCase{}; c.name = "menu_client_all_on_sel4"; c.enabled = 0xF; c.available = 0; c.effective = 0; c.reasons = 0x1111;
        c.mode = EmbervaleLoot::kModeClient; c.selected = 3; cases.push_back(c);
        c = MenuCase{}; c.name = "menu_waiting"; c.reasons = 0x7777; cases.push_back(c);
        c = MenuCase{}; c.name = "menu_starting"; c.available = 0; c.effective = 0; c.reasons = 0x4444;
        c.mode = EmbervaleLoot::kModeUnknown; cases.push_back(c);
        c = MenuCase{}; c.name = "menu_restart"; c.available = 0; c.effective = 0; c.reasons = 0x8888;
        c.mode = EmbervaleLoot::kModeUnknown; cases.push_back(c);
        c = MenuCase{}; c.name = "menu_no_player_press"; c.available = 0; c.effective = 0; c.reasons = 0x6666;
        c.mode = EmbervaleLoot::kModeHost; c.selected = 1; c.pressRow = 1; cases.push_back(c);
        // row 1 failed (hard), the others are only without effect on this server
        c = MenuCase{}; c.name = "menu_client_mixed_locked"; c.enabled = 0xE; c.available = 0; c.effective = 0; c.reasons = 0x1112;
        c.mode = EmbervaleLoot::kModeClient; c.fallbackInput = true; cases.push_back(c);
        c = MenuCase{}; c.name = "menu_conflict"; c.available = 0; c.effective = 0; c.reasons = 0x3333; cases.push_back(c);
        c = MenuCase{}; c.name = "menu_missing"; c.heartbeatStale = true; cases.push_back(c);
        c = MenuCase{}; c.name = "menu_fallback_footer"; c.fallbackInput = true; c.selected = 1; cases.push_back(c);
        c = MenuCase{}; c.name = "menu_only"; c.fullFrame = true; cases.push_back(c);
        c = MenuCase{}; c.name = "menu_with_minimap"; c.drawMinimap = true; c.fullFrame = true; c.selected = 2; cases.push_back(c);

        const std::uint32_t sizes[3][2] = { { 1920, 1080 }, { 2560, 1440 }, { 3840, 2160 } };
        for (const MenuCase& mc : cases)
            for (const auto& size : sizes)
            {
                const bool ok = RenderMenuCase(vk, in, mc, size[0], size[1], trialMemory, dir);
                Check(ok, ("rendered menu case " + mc.name).c_str());
                if (vk.deviceLost)
                    return;
            }
    }

    // ------------------------------------------------------------------ cave view (docs/cave-map.md 6.2)

    namespace CaveScene
    {
        constexpr float kFloorY = 760.0f, kLowerY = 750.0f;     // current floor and the one 10 m below

        void Line(MinimapCaveMap::TrailStore& s, float x0, float z0, float x1, float z1, float y)
        {
            const float len = std::sqrt((x1 - x0) * (x1 - x0) + (z1 - z0) * (z1 - z0));
            const int steps = (std::max)(1, static_cast<int>(len * 3.0f));
            for (int i = 0; i <= steps; ++i)
            {
                const float t = static_cast<float>(i) / steps;
                s.MarkCell(static_cast<std::int32_t>(std::floor(x0 + (x1 - x0) * t)), static_cast<std::int32_t>(std::floor(z0 + (z1 - z0) * t)),
                    MinimapCaveMap::BandOf(y));
            }
        }

        // A loop with a side branch, a second floor 10 m lower, one ladder, one mouth exit, one
        // portal; the player (3746, 1429) stands on the loop.
        void Basic(MinimapCaveMap::TrailStore& s)
        {
            const float cx = 3776.0f, cz = 1429.0f, r = 30.0f;
            for (int i = 0; i < 72; ++i)
            {
                const float a0 = 6.28318531f * i / 72.0f, a1 = 6.28318531f * (i + 1) / 72.0f;
                Line(s, cx + r * std::cos(a0), cz + r * std::sin(a0), cx + r * std::cos(a1), cz + r * std::sin(a1), kFloorY);
            }
            Line(s, 3806.0f, 1429.0f, 3840.0f, 1470.0f, kFloorY);              // side branch
            Line(s, 3840.0f, 1470.0f, 3870.0f, 1475.0f, kFloorY);
            Line(s, 3730.0f, 1405.0f, 3800.0f, 1395.0f, kLowerY);              // the floor below
            Line(s, 3800.0f, 1395.0f, 3835.0f, 1420.0f, kLowerY);
            s.AddStair(3803.0f, 1396.0f, kLowerY, kFloorY);                     // ladder between the floors
            s.AddExit(3870.0f, kFloorY, 1475.0f, MinimapCaveMap::ExitMouth);    // the mouth at the branch end
            s.AddExit(3725.0f, kFloorY, 1445.0f, MinimapCaveMap::ExitPortal);
        }

        // A Hollow Hall around (700.2, 250.4, 9900.1): a room loop, a corridor 10 m below, a stair, the portal.
        void Hall(MinimapCaveMap::TrailStore& s)
        {
            Line(s, 680.0f, 9880.0f, 730.0f, 9880.0f, 250.0f);
            Line(s, 730.0f, 9880.0f, 730.0f, 9925.0f, 250.0f);
            Line(s, 730.0f, 9925.0f, 680.0f, 9925.0f, 250.0f);
            Line(s, 680.0f, 9925.0f, 680.0f, 9880.0f, 250.0f);
            Line(s, 680.0f, 9900.0f, 730.0f, 9900.0f, 250.0f);
            Line(s, 730.0f, 9880.0f, 760.0f, 9850.0f, 240.0f);
            s.AddStair(730.0f, 9880.0f, 240.0f, 250.0f);
            s.AddExit(705.0f, 250.4f, 9905.0f, MinimapCaveMap::ExitPortal);
        }

        struct BlobUnderlay : MinimapCaveMap::CaveUnderlay
        {
            const char* Name() const override { return "test blob"; }
            bool Fill(const MinimapCaveMap::RasterWindow& w, std::uint8_t* plane) override
            {
                for (std::uint32_t row = 0; row < w.size; ++row)
                    for (std::uint32_t col = 0; col < w.size; ++col)
                    {
                        const float dx = (col - 150.0f) / 70.0f, dz = (row - 110.0f) / 40.0f;
                        plane[row * w.size + col] = dx * dx + dz * dz <= 1.0f ? 255 : 0;
                    }
                return true;
            }
        };

        // Floors (255) in a room and a corridor; rock walls (96) around the north half of the room only,
        // so the image shows walled and open floor edges.
        struct RoomsUnderlay : MinimapCaveMap::CaveUnderlay
        {
            const char* Name() const override { return "test rooms"; }
            static bool Floor(int col, int row)
            {
                const float dx = (col - 150.0f) / 60.0f, dz = (row - 110.0f) / 34.0f;
                const bool room = dx * dx + dz * dz <= 1.0f;
                const bool corridor = col >= 60 && col <= 100 && std::abs(row - (110 + (100 - col))) <= 3;   // diagonal, 7 m wide
                const bool hall = col >= 96 && col <= 100 && row >= 100 && row <= 120;
                return room || corridor || hall;
            }
            bool Fill(const MinimapCaveMap::RasterWindow& w, std::uint8_t* plane) override
            {
                const int n = static_cast<int>(w.size);
                for (int row = 0; row < n; ++row)
                    for (int col = 0; col < n; ++col)
                        plane[row * n + col] = Floor(col, row) ? 255 : 0;
                for (int row = 1; row + 1 < n && row <= 110; ++row)
                    for (int col = 1; col + 1 < n; ++col)
                    {
                        if (plane[row * n + col] != 0 || col < 88)
                            continue;
                        bool next = false;
                        for (int dr = -1; dr <= 1; ++dr)
                            for (int dc = -1; dc <= 1; ++dc)
                                next = next || plane[(row + dr) * n + col + dc] == 255;
                        if (next)
                            plane[row * n + col] = 96;
                    }
                return true;
            }
        };

        // The real plan's floor height at (x, z) nearest to yHint (m), or yHint when the cell has none.
        float FloorAt(const MinimapCaveLayout::Reader& r, std::int32_t x, std::int32_t z, float yHint)
        {
            std::uint16_t e[8];
            const std::uint32_t n = r.CellEntries(x, z, e, 8);
            float best = yHint, bestD = 1e9f;
            for (std::uint32_t i = 0; i < n && i < 8; ++i)
            {
                const float y = MinimapCaveLayout::EntryHeight(e[i]) * 0.5f;
                if (std::fabs(y - yHint) < bestD)
                {
                    bestD = std::fabs(y - yHint);
                    best = y;
                }
            }
            return best;
        }

        // A walked trail on the real plan: the breadth-first path (4 neighbours, floor cells of the band
        // y +- 3.5 m in the 256 m window) from (x0, z0) to the farthest cell at most maxSteps away, marked
        // like the recorder does (1 m cells, the band of each cell's own floor height).
        std::size_t TrailFromLayout(const MinimapCaveLayout::Reader& r, MinimapCaveMap::TrailStore& s, std::int32_t x0, std::int32_t z0, float y,
            int maxSteps)
        {
            const int n = static_cast<int>(MinimapCaveMap::kRasterSize);
            const std::int32_t westX = x0 - n / 2, northZ = z0 + n / 2;
            std::vector<std::uint8_t> plane(static_cast<std::size_t>(n) * n);
            r.Fill(westX, northZ, static_cast<std::uint32_t>(n), y, 3.5f, plane.data(), 255, 0);
            std::vector<int> from(plane.size(), -2), depth(plane.size(), 0);
            const int start = (northZ - 1 - z0) * n + (x0 - westX);
            if (plane[static_cast<std::size_t>(start)] == 0)
                return 0;
            std::vector<int> queue{ start };
            from[static_cast<std::size_t>(start)] = -1;
            int farthest = start;
            for (std::size_t q = 0; q < queue.size(); ++q)
            {
                const int i = queue[q];
                if (depth[static_cast<std::size_t>(i)] > depth[static_cast<std::size_t>(farthest)])
                    farthest = i;
                if (depth[static_cast<std::size_t>(i)] >= maxSteps)
                    continue;
                const int row = i / n, col = i % n;
                const int next[4][2] = { { row, col - 1 }, { row - 1, col }, { row, col + 1 }, { row + 1, col } };
                for (const auto& nb : next)
                {
                    if (nb[0] < 2 || nb[1] < 2 || nb[0] >= n - 2 || nb[1] >= n - 2)
                        continue;
                    const int j = nb[0] * n + nb[1];
                    if (plane[static_cast<std::size_t>(j)] == 0 || from[static_cast<std::size_t>(j)] != -2)
                        continue;
                    from[static_cast<std::size_t>(j)] = i;
                    depth[static_cast<std::size_t>(j)] = depth[static_cast<std::size_t>(i)] + 1;
                    queue.push_back(j);
                }
            }
            std::size_t cells = 0;
            for (int i = farthest; i >= 0; i = from[static_cast<std::size_t>(i)])
            {
                const std::int32_t x = westX + i % n, z = northZ - 1 - i / n;
                s.MarkCell(x, z, MinimapCaveMap::BandOf(FloorAt(r, x, z, y)));
                ++cells;
            }
            return cells;
        }

        struct Built
        {
            std::vector<std::uint8_t> rgba;
            MinimapGpu::CaveFrame frame;
            std::vector<MinimapGpu::CaveSprite> sprites;
        };

        Built Build(const MinimapCaveMap::TrailStore& store, float px, float pz, float floorY, MinimapCaveMap::CaveUnderlay* underlay = nullptr)
        {
            Built b;
            MinimapCaveMap::RasterWindow w;
            w.size = MinimapCaveMap::kRasterSize;
            w.westX = static_cast<std::int32_t>(std::lround(px)) - static_cast<std::int32_t>(w.size / 2);
            w.northZ = static_cast<std::int32_t>(std::lround(pz)) + static_cast<std::int32_t>(w.size / 2);
            w.floorY = floorY;
            b.rgba.assign(static_cast<std::size_t>(w.size) * w.size * 4u, 0);
            std::vector<std::uint8_t> scratch(static_cast<std::size_t>(w.size) * w.size * 2u);
            const int underlayResult = MinimapCaveMap::Rasterize(store, w, underlay, b.rgba.data(), scratch.data());
            MinimapCaveMap::Sprite sprites[MinimapCaveMap::kMaxSprites];
            const std::uint32_t n = MinimapCaveMap::BuildSprites(store, w, px, pz, sprites, MinimapCaveMap::kMaxSprites);
            for (std::uint32_t i = 0; i < n; ++i)
            {
                MinimapGpu::CaveSprite cs;
                cs.x = sprites[i].x; cs.z = sprites[i].z; cs.kind = sprites[i].kind;
                b.sprites.push_back(cs);
            }
            b.frame.westX = static_cast<float>(w.westX);
            b.frame.northZ = static_cast<float>(w.northZ);
            b.frame.texelMetres = 1.0f;
            b.frame.size = w.size;
            b.frame.underlay = underlayResult == 1;
            return b;
        }

        float Luma(const std::vector<std::uint8_t>& px, const RenderStats& st, float x, float y)
        {
            const std::uint8_t* p = PixelAt(px, st, static_cast<int>(std::floor(x)), static_cast<int>(std::floor(y)));
            return p == nullptr ? -1.0f : 0.299f * p[0] + 0.587f * p[1] + 0.114f * p[2];
        }

        // A screen point (offset from the centre) back to the world, the inverse of WorldToScreenOffset.
        void ScreenToWorld(const Case& c, const RenderStats& st, float sx, float sy, float& x, float& z)
        {
            const float ch = std::cos(c.heading), sh = std::sin(c.heading);
            const float nx = ch * sx - sh * sy, ny = sh * sx + ch * sy;
            x = c.playerX + nx * st.unitsPerPixel;
            z = c.playerZ - ny * st.unitsPerPixel;
        }

        bool Clear(const MinimapCaveMap::TrailStore& store, const std::vector<MinimapGpu::CaveSprite>& sprites, float x, float z)
        {
            for (int band = 100; band <= 400; ++band)
                for (int dz = -5; dz <= 5; ++dz)
                    for (int dx = -5; dx <= 5; ++dx)
                        if (store.TestCell(static_cast<std::int32_t>(std::floor(x)) + dx, static_cast<std::int32_t>(std::floor(z)) + dz, band))
                            return false;
            for (const MinimapGpu::CaveSprite& s : sprites)
                if (std::fabs(s.x - x) < 10.0f && std::fabs(s.z - z) < 10.0f)
                    return false;
            return true;
        }
    }

    // One cave case and its surface twin (the same frame without the cave part). Returns false
    // when it could not render.
    bool RenderCaveCase(Vk& vk, const Inputs& in, const Case& c, bool trialMemory, const std::string& dir, bool caveFail,
        const MinimapCaveMap::TrailStore* store, std::vector<std::uint8_t>& pixels, RenderStats& st, std::vector<std::uint8_t>* surfaceOut = nullptr)
    {
        const int linesBefore = g_caveUnavailableLines;
        if (!RenderCase(vk, in, c, trialMemory, dir, &pixels, &st))
        {
            Check(false, ("rendered " + c.name).c_str());
            return false;
        }
        const int renderers = g_output.hdr10 ? 2 : 1;          // HDR renders the SDR twin as well
        Case twin = c;
        twin.useCave = false;
        twin.caveRaster = nullptr;
        twin.caveSequence = false;
        std::vector<std::uint8_t> surface;
        RenderStats twinStats;
        const bool twinOk = RenderCase(vk, in, twin, trialMemory, dir + "\\surface", &surface, &twinStats);
        Check(twinOk, ("rendered the surface twin of " + c.name).c_str());
        if (!twinOk)
            return false;
        if (surfaceOut != nullptr)
            *surfaceOut = surface;
        const float u = c.radiusPx / MinimapCoords::kDesignRadiusPx;
        if (caveFail)
        {
            Check(!st.hasCave && !st.caveDrawn, ("--cave-fail: no cave resources, nothing drawn in " + c.name).c_str());
            Check(g_caveUnavailableLines - linesBefore == 2 * renderers,
                ("--cave-fail: one unavailable line per renderer in " + c.name).c_str());
            Check(g_lastCaveUnavailable.find(g_caveFailReason) != std::string::npos && g_caveRendererLines == 0,
                ("--cave-fail: the line names the stage (" + std::string(g_caveFailReason) + "), no renderer line in " + c.name).c_str());
            if (c.caveSequence)
                Check(st.sequenceHash[0] == st.sequenceHash[1] && st.sequenceHash[1] == st.sequenceHash[2],
                    "--cave-fail: the cave frame of the sequence draws the surface");
            else
                Check(pixels == surface, ("--cave-fail: the cave frame draws exactly the surface in " + c.name).c_str());
            return true;
        }
        Check(g_caveUnavailableLines == linesBefore, ("no cave unavailable line in " + c.name).c_str());
        if (c.caveSequence)
        {
            std::printf("  sequence hashes %016llx %016llx %016llx\n", static_cast<unsigned long long>(st.sequenceHash[0]),
                static_cast<unsigned long long>(st.sequenceHash[1]), static_cast<unsigned long long>(st.sequenceHash[2]));
            Check(st.hasCave && st.sequenceHash[0] != 0 && st.sequenceHash[0] == st.sequenceHash[2] && st.sequenceHash[1] != st.sequenceHash[0],
                "surface -> cave -> surface on one renderer: the last surface frame equals the first, the cave frame differs");
            return true;
        }
        Check(st.hasCave && st.caveDrawn, ("LastCaveDrawn in " + c.name).c_str());

        // sprites: the surface frame's plus 1 per stair chevron and 3 per exit inside R - 3u
        std::uint32_t expected = 0;
        for (const MinimapGpu::CaveSprite& s : c.caveSprites)
        {
            float x = 0.0f, y = 0.0f;
            Project(c, st, s.x, s.z, x, y);
            const float d = std::sqrt((x - st.centerX) * (x - st.centerX) + (y - st.centerY) * (y - st.centerY));
            if (d <= c.radiusPx - 3.0f * u)
                expected += s.kind <= 1 ? 1u : 3u;
        }
        std::printf("  sprites %u = surface %u + cave %u\n", st.sprites, twinStats.sprites, expected);
        Check(st.sprites == twinStats.sprites + expected, ("sprites counted (surface + cave) in " + c.name).c_str());

        // outside the disc, rim, drop shadow and badge: the same pixels as the surface frame
        std::size_t outside = 0, changed = 0;
        const float limit = c.radiusPx + 13.0f * u;
        for (std::uint32_t y = 0; y < st.height; ++y)
            for (std::uint32_t x = 0; x < st.width; ++x)
            {
                const float dx = x + 0.5f - st.centerX, dy = y + 0.5f - st.centerY;
                if (dx * dx + dy * dy <= limit * limit)
                    continue;
                ++outside;
                const std::size_t i = (static_cast<std::size_t>(y) * st.width + x) * 3u;
                changed += (pixels[i] != surface[i] || pixels[i + 1] != surface[i + 1] || pixels[i + 2] != surface[i + 2]) ? 1 : 0;
            }
        Check(outside > 0 && changed == 0, ("outside the disc untouched in " + c.name).c_str());
        Check(pixels != surface, ("the cave view differs from the surface in " + c.name).c_str());

        // brightness (SDR outputs; HDR10 is covered by CompareWithSdr)
        if (store != nullptr && !g_output.hdr10)
        {
            const float R = c.radiusPx;
            const float offsets[][2] = { { -0.45f, 0.35f }, { 0.45f, 0.40f }, { -0.50f, -0.20f }, { 0.30f, 0.55f }, { -0.20f, 0.60f }, { 0.55f, -0.05f } };
            int checked = 0;
            for (const auto& o : offsets)
            {
                float x = 0.0f, z = 0.0f;
                CaveScene::ScreenToWorld(c, st, o[0] * R, o[1] * R, x, z);
                if (!CaveScene::Clear(*store, c.caveSprites, x, z))
                    continue;
                const float l = CaveScene::Luma(pixels, st, st.centerX + o[0] * R, st.centerY + o[1] * R);
                std::printf("  rock at %.0f/%.0f: luma %.1f\n", x, z, l);
                Check(l >= 0.0f && l < 48.0f, ("disc pixels away from the trail are darker than 48 in " + c.name).c_str());
                if (++checked == 2)
                    break;
            }
            Check(checked > 0, ("found a rock pixel to check in " + c.name).c_str());
        }
        return true;
    }

    void CheckLuma(const Case& c, const RenderStats& st, const std::vector<std::uint8_t>& pixels, float x, float z, float low, float high, const char* what)
    {
        if (g_output.hdr10)
            return;
        float px = 0.0f, py = 0.0f;
        Project(c, st, x, z, px, py);
        const float l = CaveScene::Luma(pixels, st, px, py);
        std::printf("  %s at %.1f/%.1f (px %.0f/%.0f): luma %.1f\n", what, x, z, px, py, l);
        Check(l > low && l < high, (std::string(what) + " in " + c.name).c_str());
    }

    // Isolated outlier pixels of a floor-plan case: a pixel whose luma (Rec. 709) lies more than 12
    // outside the range of its 8 neighbours. A GatherBlue footprint that does not match the
    // bilinear weights gives every pixel whose centre falls near a texel centre the class of a
    // neighbouring texel: dots along the plan edges (ink on the parchment floor, light dots on walls
    // and rock) that flicker as the heading changes. Counted inside 0.85 R, away from the player
    // arrow (16 u) and the cave sprites (12 u). Checked (none allowed) where a 1 m texel covers at
    // least 3 px; below that a one-texel island of the real plan (a lone floor or wall texel) and
    // the trail's ink edge are themselves single pixels, so the count is only printed.
    void CheckSpeckles(const Case& c, const RenderStats& st, const std::vector<std::uint8_t>& pixels)
    {
        const float u = c.radiusPx / MinimapCoords::kDesignRadiusPx;
        const float outer = 0.85f * c.radiusPx, arrow = 16.0f * u, sprite = 12.0f * u;
        const std::size_t w = st.width;
        std::vector<float> luma(w * st.height);
        for (std::size_t i = 0; i < luma.size(); ++i)
            luma[i] = 0.2126f * pixels[i * 3] + 0.7152f * pixels[i * 3 + 1] + 0.0722f * pixels[i * 3 + 2];
        std::vector<float> spriteXy;
        for (const MinimapGpu::CaveSprite& s : c.caveSprites)
        {
            float x = 0.0f, y = 0.0f;
            Project(c, st, s.x, s.z, x, y);
            spriteXy.push_back(x);
            spriteXy.push_back(y);
        }
        std::size_t dark = 0, light = 0;
        int firstX = -1, firstY = -1;
        for (std::uint32_t y = 1; y + 1 < st.height; ++y)
            for (std::uint32_t x = 1; x + 1 < st.width; ++x)
            {
                const float dx = x + 0.5f - st.centerX, dy = y + 0.5f - st.centerY;
                const float r2 = dx * dx + dy * dy;
                if (r2 >= outer * outer || r2 < arrow * arrow)
                    continue;
                bool nearSprite = false;
                for (std::size_t i = 0; i < spriteXy.size(); i += 2)
                {
                    const float sx = x + 0.5f - spriteXy[i], sy = y + 0.5f - spriteXy[i + 1];
                    nearSprite = nearSprite || sx * sx + sy * sy < sprite * sprite;
                }
                if (nearSprite)
                    continue;
                float lo = 1e9f, hi = -1e9f;
                for (int oy = -1; oy <= 1; ++oy)
                    for (int ox = -1; ox <= 1; ++ox)
                        if (ox != 0 || oy != 0)
                        {
                            const float l = luma[(y + oy) * w + (x + ox)];
                            lo = (std::min)(lo, l);
                            hi = (std::max)(hi, l);
                        }
                const float l = luma[y * w + x];
                const bool isDark = l < lo - 12.0f, isLight = l > hi + 12.0f;
                dark += isDark ? 1 : 0;
                light += isLight ? 1 : 0;
                if ((isDark || isLight) && firstX < 0)
                {
                    firstX = static_cast<int>(x);
                    firstY = static_cast<int>(y);
                }
            }
        const float pxPerTexel = 1.0f / st.unitsPerPixel;    // the cave raster has 1 m texels
        const bool checked = pxPerTexel >= 3.0f;
        std::printf("  speckles in %s: %zu isolated pixels (%zu dark, %zu light, first at px %d/%d), %.2f px per texel, %s\n", c.name.c_str(),
            dark + light, dark, light, firstX, firstY, pxPerTexel, checked ? "checked" : "printed only");
        if (checked)
            Check(dark + light == 0, ("no isolated outlier pixels on the floor plan in " + c.name).c_str());
    }

    // A forced-view case against its Auto twin (the same frame with forcedView 0): every changed
    // pixel lies within the badge (opposite the N badge, centre R + 1.5u, radius 6.2u, its shadow
    // and the antialiasing), and the badge is there. SDR outputs also check its look: cave = a dark
    // body with a light chevron, surface = a parchment body with a dark chevron.
    void CheckBadge(const Case& c, const RenderStats& st, const std::vector<std::uint8_t>& pixels, const std::vector<std::uint8_t>& autoPixels,
        bool caveBadge)
    {
        const float u = c.radiusPx / MinimapCoords::kDesignRadiusPx;
        float nx = 0.0f, ny = 0.0f;
        MinimapCoords::NorthDirectionOnScreen(c.heading, nx, ny);
        const float bx = st.centerX - nx * (c.radiusPx + 1.5f * u), by = st.centerY - ny * (c.radiusPx + 1.5f * u);
        const float limit = 6.2f * u + 0.8f * u + 0.8f * u + 2.0f;
        std::size_t inside = 0, outside = 0;
        float worst = 0.0f;
        const bool sameSize = pixels.size() == autoPixels.size() && pixels.size() == static_cast<std::size_t>(st.width) * st.height * 3u;
        for (std::uint32_t y = 0; sameSize && y < st.height; ++y)
            for (std::uint32_t x = 0; x < st.width; ++x)
            {
                const std::size_t i = (static_cast<std::size_t>(y) * st.width + x) * 3u;
                if (pixels[i] == autoPixels[i] && pixels[i + 1] == autoPixels[i + 1] && pixels[i + 2] == autoPixels[i + 2])
                    continue;
                const float d = std::sqrt((x + 0.5f - bx) * (x + 0.5f - bx) + (y + 0.5f - by) * (y + 0.5f - by));
                worst = (std::max)(worst, d);
                if (d <= limit)
                    ++inside;
                else
                    ++outside;
            }
        const float disc = 3.14159265f * (6.2f * u) * (6.2f * u);
        std::printf("  badge in %s: centre px %.1f/%.1f, %zu px changed within %.1f px, %zu outside (farthest %.1f px)\n", c.name.c_str(), bx, by,
            inside, limit, outside, worst);
        Check(sameSize && outside == 0, ("only the badge differs from the Auto frame in " + c.name).c_str());
        Check(static_cast<float>(inside) > 0.6f * disc, ("the badge is drawn in " + c.name).c_str());
        if (g_output.hdr10)
            return;
        // body: between the chevron and the rim, on the side the chevron does not point to
        const float bodyY = caveBadge ? by - 3.6f * u : by + 3.6f * u;
        const float body = CaveScene::Luma(pixels, st, bx, bodyY);
        float glyphMin = 1e9f, glyphMax = -1e9f;
        for (float oy = -2.0f * u; oy <= 2.0f * u; oy += 0.5f)
            for (float ox = -1.0f * u; ox <= 1.0f * u; ox += 0.5f)
            {
                const float l = CaveScene::Luma(pixels, st, bx + ox, by + oy);
                glyphMin = (std::min)(glyphMin, l);
                glyphMax = (std::max)(glyphMax, l);
            }
        std::printf("  badge look in %s: body luma %.1f, glyph luma %.1f..%.1f\n", c.name.c_str(), body, glyphMin, glyphMax);
        if (caveBadge)
            Check(body >= 0.0f && body < 60.0f && glyphMax > 150.0f, ("forced cave badge: dark body, light chevron in " + c.name).c_str());
        else
            Check(body > 150.0f && glyphMin >= 0.0f && glyphMin < 90.0f, ("forced surface badge: parchment body, dark chevron in " + c.name).c_str());
    }

    void RunCaveCases(Vk& vk, const Inputs& in, bool trialMemory, const std::string& dir, bool caveFail)
    {
        std::printf("cave view cases -> %s%s\n", dir.c_str(), caveFail ? " (--cave-fail)" : "");
        CreateDirectoryA(dir.c_str(), nullptr);
        CreateDirectoryA((dir + "\\surface").c_str(), nullptr);
        if (g_output.hdr10)
        {
            CreateDirectoryA((dir + "\\sdr").c_str(), nullptr);
            CreateDirectoryA((dir + "\\surface\\sdr").c_str(), nullptr);
        }
        using MinimapGpu::MarkerKind;
        MinimapCaveMap::TrailStore basic, hall;
        CaveScene::Basic(basic);
        CaveScene::Hall(hall);
        CaveScene::BlobUnderlay blob;
        const CaveScene::Built upper = CaveScene::Build(basic, 3746.0f, 1429.0f, CaveScene::kFloorY);
        const CaveScene::Built lower = CaveScene::Build(basic, 3765.0f, 1400.0f, CaveScene::kLowerY);
        const CaveScene::Built inHall = CaveScene::Build(hall, 700.2f, 9900.1f, 250.4f);
        const CaveScene::Built withUnderlay = CaveScene::Build(basic, 3746.0f, 1429.0f, CaveScene::kFloorY, &blob);
        const std::vector<std::uint8_t> empty(static_cast<std::size_t>(MinimapGpu::kCaveRasterSize) * MinimapGpu::kCaveRasterSize * 4u, 0);
        std::printf("  synthetic trail: %zu chunks, %zu stairs, %zu exits; sprites upper %zu, lower %zu, hall %zu\n", basic.chunks().size(),
            basic.stairs().size(), basic.exits().size(), upper.sprites.size(), lower.sprites.size(), inHall.sprites.size());
        Check(upper.sprites.size() == 3 && lower.sprites.size() == 3 && inHall.sprites.size() == 2 && withUnderlay.frame.underlay,
            "cave scene: ladder (down from the upper floor, up from the lower), mouth and portal; the underlay filled B");

        const auto make = [&](const char* name, const CaveScene::Built& b, int zoom, float radius)
        {
            Case c;
            c.name = name;
            c.zoomStep = zoom;
            c.radiusPx = radius;
            c.pad = radius > 200.0f ? 40 : 0;
            c.noMarkers = true;                             // the dllmain filter drops the world-map markers
            c.useCave = true;
            c.caveRaster = b.rgba.data();
            c.cave = b.frame;
            c.caveSprites = b.sprites;
            return c;
        };
        std::vector<std::uint8_t> px;
        RenderStats st;
        std::vector<std::uint8_t> autoCave[2], autoSurface[2];  // cave_basic_1x / 3x and their surface twins (the badge cases)

        Case c = make("cave_basic_1x.png", upper, 6, 125.0f);
        if (RenderCaveCase(vk, in, c, trialMemory, dir, caveFail, &basic, px, st, &autoSurface[0]) && !caveFail)
        {
            CheckLuma(c, st, px, 3776.5f, 1459.5f, 150.0f, 256.0f, "a current-floor path is lighter than 150");
            CheckLuma(c, st, px, 3740.5f, 1403.5f, 48.0f, 150.0f, "the lower-floor path lies between 48 and 150");
        }
        autoCave[0] = px;
        c = make("cave_basic_3x.png", upper, 6, 375.0f);
        if (RenderCaveCase(vk, in, c, trialMemory, dir, caveFail, &basic, px, st, &autoSurface[1]) && !caveFail)
        {
            CheckLuma(c, st, px, 3776.5f, 1459.5f, 150.0f, 256.0f, "a current-floor path is lighter than 150");
            CheckLuma(c, st, px, 3740.5f, 1403.5f, 48.0f, 150.0f, "the lower-floor path lies between 48 and 150");
        }
        autoCave[1] = px;
        c = make("cave_lower_floor_1x.png", lower, 6, 125.0f);
        c.playerX = 3765.0f; c.playerZ = 1400.0f;
        if (RenderCaveCase(vk, in, c, trialMemory, dir, caveFail, &basic, px, st) && !caveFail)
        {
            CheckLuma(c, st, px, 3740.5f, 1403.5f, 150.0f, 256.0f, "the lower floor is now the current one (lighter than 150)");
            CheckLuma(c, st, px, 3776.5f, 1459.5f, 48.0f, 150.0f, "the upper loop is now another floor (48..150)");
        }
        c = make("cave_hall_1x.png", inHall, 6, 125.0f);
        c.playerX = 700.2f; c.playerZ = 9900.1f;
        if (RenderCaveCase(vk, in, c, trialMemory, dir, caveFail, &hall, px, st) && !caveFail)
            CheckLuma(c, st, px, 730.5f, 9905.5f, 150.0f, 256.0f, "a hall path is lighter than 150");
        c = make("cave_markers_1x.png", upper, 6, 125.0f);
        c.extraMarkers.push_back(MakeMarker(c.playerX + 18.0f, c.playerZ - 12.0f, MarkerKind::Death, 0));
        c.extraMarkers.push_back(MakeMarker(c.playerX + 300.0f, c.playerZ + 200.0f, MarkerKind::CustomPin,
            MinimapGpu::MarkerRimClamp | MinimapGpu::MarkerNoCap));
        c.extraMarkers.push_back(MakeMarker(c.playerX - 22.0f, c.playerZ + 26.0f, MarkerKind::Waypoint, MinimapGpu::MarkerPulse | MinimapGpu::MarkerRimClamp));
        c.timeSeconds = 0.9f;
        RenderCaveCase(vk, in, c, trialMemory, dir, caveFail, &basic, px, st);
        {
            CaveScene::Built none;
            none.frame = upper.frame;
            c = make("cave_empty_1x.png", none, 6, 125.0f);
            c.caveRaster = empty.data();
            const MinimapCaveMap::TrailStore nothing;
            RenderCaveCase(vk, in, c, trialMemory, dir, caveFail, &nothing, px, st);
        }
        c = make("cave_underlay_1x.png", withUnderlay, 6, 125.0f);
        RenderCaveCase(vk, in, c, trialMemory, dir, caveFail, nullptr, px, st);
        c = make("cave_zoom5_1x.png", upper, 5, 125.0f);
        RenderCaveCase(vk, in, c, trialMemory, dir, caveFail, &basic, px, st);
        c = make("cave_zoom9_1x.png", upper, 9, 125.0f);
        RenderCaveCase(vk, in, c, trialMemory, dir, caveFail, &basic, px, st);
        c = make("cave_tail_1x.png", upper, 6, 125.0f);
        c.cave.tail = true; c.cave.tailX = 3736.0f; c.cave.tailZ = 1452.0f;
        if (RenderCaveCase(vk, in, c, trialMemory, dir, caveFail, nullptr, px, st) && !caveFail)
            CheckLuma(c, st, px, 3741.0f, 1440.5f, 150.0f, 256.0f, "the live tail is a path (lighter than 150)");
        if (g_output.format == VK_FORMAT_R8G8B8A8_UNORM)
        {
            c = make("cave_basic_srgb_1x.png", upper, 6, 125.0f);
            c.srgbTarget = true;
            if (RenderCaveCase(vk, in, c, trialMemory, dir, caveFail, &basic, px, st) && !caveFail)
                CheckLuma(c, st, px, 3776.5f, 1459.5f, 150.0f, 256.0f, "a current-floor path is lighter than 150 (sRGB target)");
        }
        c = make("cave_sequence_1x.png", upper, 6, 125.0f);
        c.caveSequence = true;
        RenderCaveCase(vk, in, c, trialMemory, dir, caveFail, nullptr, px, st);

        // ---- forced view (the cave view key, docs/cave-map.md 1.1): the badge opposite the N badge.
        //      Forced cave: the cave_basic frame plus the badge (its surface twin carries the badge too);
        //      forced surface: cave_basic's surface twin plus the badge.
        for (int k = 0; k < 2; ++k)
        {
            const float radius = k == 0 ? 125.0f : 375.0f;
            c = make(k == 0 ? "cave_forced_cave_1x.png" : "cave_forced_cave_3x.png", upper, 6, radius);
            c.forcedView = 2;
            std::vector<std::uint8_t> twinPx;
            if (RenderCaveCase(vk, in, c, trialMemory, dir, caveFail, &basic, px, st, &twinPx) && !caveFail)
            {
                CheckBadge(c, st, px, autoCave[k], true);
                CheckBadge(c, st, twinPx, autoSurface[k], true);
            }
            Case s = make(k == 0 ? "cave_forced_surface_1x.png" : "cave_forced_surface_3x.png", upper, 6, radius);
            s.useCave = false;
            s.caveRaster = nullptr;
            s.forcedView = 1;
            RenderStats sst;
            std::vector<std::uint8_t> spx;
            const bool ok = RenderCase(vk, in, s, trialMemory, dir + "\\surface", &spx, &sst);
            Check(ok, ("rendered " + s.name).c_str());
            if (ok && !caveFail)
                CheckBadge(s, sst, spx, autoSurface[k], false);
        }

        // ---- floor plan (cave_layout): the underlay drawn as walkable floor with rock walls
        CaveScene::RoomsUnderlay rooms;
        const CaveScene::Built withRooms = CaveScene::Build(basic, 3746.0f, 1429.0f, CaveScene::kFloorY, &rooms);
        Check(withRooms.frame.underlay, "cave scene: the rooms underlay filled B");
        const auto texelWorld = [](const CaveScene::Built& b, int col, int row, float& x, float& z) {
            x = b.frame.westX + col + 0.5f;
            z = b.frame.northZ - 1.0f - row + 0.5f;
        };
        for (const float radius : { 125.0f, 375.0f })
        {
            c = make(radius > 200.0f ? "cave_layout_synth_3x.png" : "cave_layout_synth_1x.png", withRooms, 6, radius);
            if (RenderCaveCase(vk, in, c, trialMemory, dir, caveFail, nullptr, px, st) && !caveFail)
            {
                float fx = 0.0f, fz = 0.0f, wx = 0.0f, wz = 0.0f, rx = 0.0f, rz = 0.0f;
                texelWorld(withRooms, 180, 95, fx, fz);     // room floor, 9 m outside the loop
                texelWorld(withRooms, 150, 75, wx, wz);     // the wall at the room's north edge
                texelWorld(withRooms, 200, 140, rx, rz);    // rock south-east of the room
                CheckLuma(c, st, px, fx, fz, 60.0f, 150.0f, "a plan floor is parchment between 60 and 150 (lighter than rock, darker than a path)");
                CheckLuma(c, st, px, wx, wz, -1.0f, 30.0f, "a plan wall is a dark edge (darker than 30)");
                CheckLuma(c, st, px, rx, rz, -1.0f, 48.0f, "rock without plan stays darker than 48");
                CheckLuma(c, st, px, 3776.5f, 1459.5f, 150.0f, 256.0f, "a current-floor path on the plan is lighter than 150");
                CheckSpeckles(c, st, px);
            }
        }

        MinimapCaveLayout::LoadResult loaded;
        MinimapCaveLayout::LoadFile({ g_cavesPath }, loaded);
        MinimapCaveLayout::Provider plan;
        std::string planError;
        const bool havePlan = loaded.kind == MinimapCaveLayout::LoadResult::Kind::Ok && plan.AdoptForTest(std::move(loaded.bytes), planError);
        std::printf("  floor plan %s: %s\n", g_cavesPath.c_str(), havePlan ? "loaded" : (loaded.reason + " " + planError).c_str());
        Check(havePlan, "the floor plan (--caves) loads and validates");
        if (havePlan)
        {
            struct Spot { const char* name; float x, y, z; int zoom; float radius; MinimapCaveLayout::Mode mode; int steps; };
            const Spot spots[] = {
                { "cave_layout_nomad_1x.png", 1700.5f, 412.5f, 9934.5f, 6, 125.0f, MinimapCaveLayout::Mode::Full, 60 },
                { "cave_layout_nomad_zoom5_1x.png", 1700.5f, 412.5f, 9934.5f, 5, 125.0f, MinimapCaveLayout::Mode::Full, 60 },
                { "cave_layout_nomad_zoom9_1x.png", 1700.5f, 412.5f, 9934.5f, 9, 125.0f, MinimapCaveLayout::Mode::Full, 60 },
                { "cave_layout_nomad_cross_3x.png", 1500.5f, 380.5f, 9934.5f, 6, 375.0f, MinimapCaveLayout::Mode::Full, 80 },
                { "cave_layout_scavenger_1x.png", 5900.5f, 760.5f, 1495.5f, 6, 125.0f, MinimapCaveLayout::Mode::Full, 70 },
                { "cave_layout_scavenger_near_1x.png", 5900.5f, 760.5f, 1495.5f, 6, 125.0f, MinimapCaveLayout::Mode::Near, 70 },
                { "cave_layout_temple_1x.png", 5449.5f, 920.5f, 2421.5f, 6, 125.0f, MinimapCaveLayout::Mode::Full, 70 },
            };
            for (const Spot& spot : spots)
            {
                plan.SetMode(spot.mode);
                MinimapCaveMap::TrailStore walked;
                const std::size_t cells = CaveScene::TrailFromLayout(plan.GetReader(), walked, static_cast<std::int32_t>(std::floor(spot.x)),
                    static_cast<std::int32_t>(std::floor(spot.z)), spot.y, spot.steps);
                const CaveScene::Built b = CaveScene::Build(walked, spot.x, spot.z, spot.y, &plan);
                std::printf("  %s: trail %zu cells, underlay %s\n", spot.name, cells, b.frame.underlay ? "on" : "off");
                Check(cells > 20 && b.frame.underlay, (std::string("a walked trail and the plan in ") + spot.name).c_str());
                c = make(spot.name, b, spot.zoom, spot.radius);
                c.playerX = spot.x;
                c.playerZ = spot.z;
                if (!RenderCaveCase(vk, in, c, trialMemory, dir, caveFail, nullptr, px, st) || caveFail)
                    continue;
                // the raster holds floors of the plan
                std::size_t planTexels = 0;
                for (std::size_t i = 0; i < b.rgba.size() / 4; ++i)
                    planTexels += b.rgba[i * 4 + 2] == 255 ? 1 : 0;
                std::printf("  plan texels in the raster: %zu\n", planTexels);
                Check(planTexels > 300, (std::string("the plan has floor texels in ") + spot.name).c_str());
                CheckSpeckles(c, st, px);
            }
            // the Nomad ramp: west of x 1548 the passage at z 9934 lies in the band 377..384 m of a
            // player at 380.5 m, the cell 1548 (384.5 m) is the next step of the ramp above the band:
            // a continuation texel (B 40, drawn as a fade), not a wall (B 96, the dark ink line). The
            // hall's real wall at 1539/9945 stays a wall.
            {
                plan.SetMode(MinimapCaveLayout::Mode::Full);
                MinimapCaveMap::TrailStore walked;
                const std::size_t cells = CaveScene::TrailFromLayout(plan.GetReader(), walked, 1520, 9934, 380.5f, 12);
                const CaveScene::Built b = CaveScene::Build(walked, 1540.5f, 9934.5f, 380.5f, &plan);
                const auto planB = [&](std::int32_t x, std::int32_t z) {
                    const std::int32_t col = x - static_cast<std::int32_t>(b.frame.westX), row = static_cast<std::int32_t>(b.frame.northZ) - 1 - z;
                    return b.rgba[(static_cast<std::size_t>(row) * MinimapCaveMap::kRasterSize + static_cast<std::size_t>(col)) * 4 + 2];
                };
                std::size_t cont = 0;
                for (std::size_t i = 0; i < b.rgba.size() / 4; ++i)
                    cont += b.rgba[i * 4 + 2] == MinimapCaveLayout::kContinueValue ? 1 : 0;
                std::printf("  cave_layout_nomad_ramp: trail %zu cells, B 1547/9934 %d, 1548/9934 %d, 1549/9934 %d, 1539/9945 %d, %zu continuation texels\n",
                    cells, planB(1547, 9934), planB(1548, 9934), planB(1549, 9934), planB(1539, 9945), cont);
                Check(b.frame.underlay && planB(1547, 9934) == 255 && planB(1548, 9934) == MinimapCaveLayout::kContinueValue && planB(1549, 9934) == 0,
                    "the Nomad ramp: the last in-band step is floor, the next one up a continuation, then rock");
                Check(planB(1539, 9945) == MinimapCaveLayout::kWallValue, "the Nomad ramp: the hall wall at 1539/9945 is still a wall");
                for (const float radius : { 125.0f, 375.0f })
                {
                    c = make(radius > 200.0f ? "cave_layout_nomad_ramp_3x.png" : "cave_layout_nomad_ramp_1x.png", b, 9, radius);
                    c.playerX = 1540.5f;
                    c.playerZ = 9934.5f;
                    if (!RenderCaveCase(vk, in, c, trialMemory, dir, caveFail, nullptr, px, st) || caveFail)
                        continue;
                    CheckLuma(c, st, px, 1544.5f, 9934.5f, 60.0f, 150.0f, "the ramp's in-band floor is plan parchment (60..150)");
                    CheckLuma(c, st, px, 1548.5f, 9934.5f, 30.0f, 75.0f, "the ramp above the band fades out (30..75, not inked like a wall)");
                    CheckLuma(c, st, px, 1548.5f, 9930.5f, 30.0f, 75.0f, "the ramp above the band fades out at 1548/9930 too");
                    CheckLuma(c, st, px, 1539.5f, 9945.5f, -1.0f, 30.0f, "the hall wall at 1539/9945 is a dark ink line (darker than 30)");
                    CheckSpeckles(c, st, px);
                }
            }
            // near: a floor of the plan farther than 24 m from the walked cells is not drawn
            MinimapCaveMap::TrailStore walked;
            CaveScene::TrailFromLayout(plan.GetReader(), walked, 5900, 1495, 760.5f, 70);
            plan.SetMode(MinimapCaveLayout::Mode::Full);
            const CaveScene::Built full = CaveScene::Build(walked, 5900.5f, 1495.5f, 760.5f, &plan);
            plan.SetMode(MinimapCaveLayout::Mode::Near);
            const CaveScene::Built nearOnly = CaveScene::Build(walked, 5900.5f, 1495.5f, 760.5f, &plan);
            std::size_t fullTexels = 0, nearTexels = 0, nearFar = 0;
            const int n = static_cast<int>(MinimapCaveMap::kRasterSize);
            std::vector<int> trail;
            for (int j = 0; j < n * n; ++j)
                if (nearOnly.rgba[static_cast<std::size_t>(j) * 4] == 255)
                    trail.push_back(j);
            for (int i = 0; i < n * n; ++i)
            {
                fullTexels += full.rgba[static_cast<std::size_t>(i) * 4 + 2] != 0 ? 1 : 0;
                if (nearOnly.rgba[static_cast<std::size_t>(i) * 4 + 2] == 0)
                    continue;
                ++nearTexels;
                int best = 1 << 30;
                for (const int j : trail)
                {
                    const int dx = j % n - i % n, dz = j / n - i / n;
                    best = (std::min)(best, dx * dx + dz * dz);
                }
                nearFar += best > 25 * 25 ? 1 : 0;
            }
            std::printf("  near: %zu of %zu plan texels kept, %zu farther than 25 m from the trail\n", nearTexels, fullTexels, nearFar);
            Check(nearTexels > 0 && nearTexels < fullTexels && nearFar == 0, "cave_layout near keeps only the plan within 24 m of the walked trail");
            plan.Shutdown(1000);
        }
        Check(g_caveRendererLines == 0, "no \"Pergament renderer:\" line about the cave resources");
        std::printf("cave view cases done (%d unavailable line%s)\n", g_caveUnavailableLines, g_caveUnavailableLines == 1 ? "" : "s");
    }

    std::string ArgValue(int argc, char** argv, const char* name, const std::string& fallback)
    {
        for (int i = 1; i + 1 < argc; ++i)
            if (std::strcmp(argv[i], name) == 0)
                return argv[i + 1];
        return fallback;
    }

    bool HasFlag(int argc, char** argv, const char* name)
    {
        for (int i = 1; i < argc; ++i)
            if (std::strcmp(argv[i], name) == 0)
                return true;
        return false;
    }
}

int main(int argc, char** argv)
{
    const std::string assets = ArgValue(argc, argv, "--assets", "assets");
    const std::string fogPath = ArgValue(argc, argv, "--fog", "");
    const std::string shroudPath = ArgValue(argc, argv, "--shroud", assets + "\\embervale_shroud_1280.bin");
    const std::string heightPath = ArgValue(argc, argv, "--height", assets + "\\embervale_height_1280.u16");
    const std::string markersPath = ArgValue(argc, argv, "--markers", "");
    const std::string outDir = ArgValue(argc, argv, "--outdir", "build\\gpu_offscreen");
    const std::string reference3x = ArgValue(argc, argv, "--reference", "");
    const std::string reference1x = ArgValue(argc, argv, "--reference-1x", "");
    const std::string referenceDeadly = ArgValue(argc, argv, "--reference-deadly", "");
    const std::string gpu = ArgValue(argc, argv, "--gpu", "");
    const std::string targetName = ArgValue(argc, argv, "--target", kOutputModes[0].name);
    const int bench = std::atoi(ArgValue(argc, argv, "--bench", "0").c_str());
    g_hdrWhite = MinimapColor::ClampHdrWhite(static_cast<float>(std::atof(ArgValue(argc, argv, "--hdr-white", "250").c_str())));
    const OutputMode* mode = std::find_if(std::begin(kOutputModes), std::end(kOutputModes), [&](const OutputMode& m) { return targetName == m.name; });
    if (mode == std::end(kOutputModes))
    {
        std::printf("unknown --target %s\n", targetName.c_str());
        return 2;
    }
    g_output = *mode;
    const bool trialMemory = HasFlag(argc, argv, "--trial-memory");
    const bool keepLayers = HasFlag(argc, argv, "--keep-implicit-layers");
    const bool extra = !HasFlag(argc, argv, "--no-extra");
    const std::string pinsDir = ArgValue(argc, argv, "--pins-outdir", outDir + "\\pins_altars");
    const bool menuOnly = HasFlag(argc, argv, "--menu-only");
    const bool menu = menuOnly || HasFlag(argc, argv, "--menu");
    const std::string menuDir = ArgValue(argc, argv, "--menu-outdir", outDir + "\\menu");
    const std::string caveDir = ArgValue(argc, argv, "--cave-outdir", outDir + "\\cave");
    g_cavesPath = ArgValue(argc, argv, "--caves", assets + "\\embervale_caves.bin");
    const bool caveFailLate = HasFlag(argc, argv, "--cave-fail-late");
    const bool caveFailHelper = HasFlag(argc, argv, "--cave-fail-helper");
    const bool caveFail = HasFlag(argc, argv, "--cave-fail") || caveFailLate || caveFailHelper;
    if (caveFail)
    {
        MinimapGpu::Renderer::SetCaveFailForTest(caveFailLate ? MinimapGpu::Renderer::kCaveFailLate :
            caveFailHelper ? MinimapGpu::Renderer::kCaveFailHelper : MinimapGpu::Renderer::kCaveFailEarly);
        g_caveFailReason = caveFailLate ? "reason=test (late cave fail)" :
            caveFailHelper ? "reason=staging buffer (test (helper detail for cave upload))" : "reason=test (cave fail)";
    }
    CreateDirectoryA(outDir.c_str(), nullptr);
    for (const std::string& dir : { outDir, pinsDir })
        if (g_output.hdr10 && (CreateDirectoryA(dir.c_str(), nullptr) || GetLastError() == ERROR_ALREADY_EXISTS))
            CreateDirectoryA((dir + "\\sdr").c_str(), nullptr);

    std::printf("gpu_offscreen_test%s, target %s\n", trialMemory ? " (by-trial memory, as with an older layer)" : " (memory properties, as in game)", g_output.name);
    Inputs in;
    {
        if (!ReadFileBytes(assets + "\\embervale_realmap_1280.rgba", in.map) || in.map.size() != 1280u * 1280u * 4u)
        {
            std::printf("missing %s\\embervale_realmap_1280.rgba\n", assets.c_str());
            return 2;
        }
        in.mapSize = 1280;
        if (fogPath.empty() || !ReadFileBytes(fogPath, in.fog) || in.fog.size() != 1280u * 1280u)
        {
            std::printf("--fog <raw 1280^2> missing or wrong size\n");
            return 2;
        }
        std::string error;
        if (!LoadShroud(shroudPath, in, error))
            std::printf("shroud unavailable (%s): rendering without shroud\n", error.c_str());
        if (!LoadHeight(heightPath, in, error))
            std::printf("height unavailable (%s): rendering without contours\n", error.c_str());
        if (!LoadIcons(assets + "\\embervale_minimap_icons.bin", in))
            std::printf("icons unavailable: diamonds only\n");
        if (!ReadFileBytes(assets + "\\embervale_player_arrow.rgba", in.arrow) || in.arrow.size() != 512u * 512u * 4u)
        {
            in.arrow.clear();
            std::printf("arrow unavailable\n");
        }
        if (!markersPath.empty() && !LoadMarkers(markersPath, in))
            std::printf("markers unavailable\n");
        std::printf("inputs: shroud=%s height=%s (%u..%u) icons=%zu arrow=%s markers=%zu\n", in.shroudLevel.empty() ? "no" : "yes",
            in.height.empty() ? "no" : "yes", in.heightMin, in.heightMax, in.icons.size(), in.arrow.empty() ? "no" : "yes", in.markers.size());
    }

    if (!in.shroudLevel.empty())
    {
        std::vector<std::uint8_t> rg;
        const auto b0 = std::chrono::steady_clock::now();
        MinimapGpu::BuildShroudDensityRG8(in.shroudLevel.data(), 1280, 5, rg);
        std::printf("BuildShroudDensityRG8 (flame change, present thread): %.1f ms\n",
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - b0).count());
    }

    Vk vk;
    if (!CreateVulkan(vk, gpu, keepLayers))
    {
        DestroyVulkan(vk);
        std::printf("Vulkan setup failed\n");
        return 3;
    }
    if (!FormatUsable(vk, g_output.format))
    {
        DestroyVulkan(vk);
        std::printf("this GPU cannot blend into format %u: not tested\n", g_output.format);
        return 4;
    }
    if (bench > 0)
    {
        MenuCase mc;
        mc.name = "bench";
        mc.drawMinimap = true;
        mc.passes = bench + 1;
        DecodedImage ignored;
        Check(RenderMenuCase(vk, in, mc, 2560, 1440, trialMemory, outDir, &ignored), "bench rendered");
        DestroyVulkan(vk);
        return g_failures == 0 ? 0 : 1;
    }

    std::vector<Case> cases;
    {
        Case c;
        c.name = "pergament_gpu_detail_3x.png";
        c.radiusPx = 375.0f;
        c.pad = 40;
        c.reference = reference3x;
        c.expectPass = true;
        cases.push_back(c);
    }
    {
        Case c;
        c.name = "pergament_gpu_1x.png";
        c.reference = reference1x;
        cases.push_back(c);
    }
    {
        float dx = 0.0f, dz = 0.0f;
        if (FindDeadlyDemo(in, 3746.0f, 1429.0f, dx, dz))
        {
            std::printf("deadly demo at %.0f;%.0f\n", dx, dz);
            Case c;
            c.name = "pergament_gpu_deadly_3x.png";
            c.radiusPx = 375.0f;
            c.pad = 40;
            c.playerX = dx;
            c.playerZ = dz;
            c.flags |= MinimapGpu::FrameIgnoreFogForShroud;
            c.reference = referenceDeadly;
            cases.push_back(c);
        }
    }
    if (extra)
    {
        Case c;
        c.name = "case_heading_0p60_1x.png"; c.heading = 0.60f; cases.push_back(c);
        c = Case{}; c.name = "case_heading_0p60_3x.png"; c.heading = 0.60f; c.radiusPx = 375.0f; c.pad = 40; cases.push_back(c);
        c = Case{}; c.name = "case_zoom_in2_1x.png"; c.zoomStep = 2; cases.push_back(c);
        c = Case{}; c.name = "case_zoom_out2_1x.png"; c.zoomStep = -2; cases.push_back(c);
        c = Case{}; c.name = "case_flame0_all_blue_3x.png"; c.flameLevel = 0; c.radiusPx = 375.0f; c.pad = 40; cases.push_back(c);
        c = Case{}; c.name = "case_flame1_purple_3x.png"; c.flameLevel = 1; c.radiusPx = 375.0f; c.pad = 40; cases.push_back(c);
        c = Case{}; c.name = "case_fog_zero_1x.png"; c.zeroFog = true; c.noMarkers = true; cases.push_back(c);
        c = Case{}; c.name = "case_fog_zero_markers_3x.png"; c.zeroFog = true; c.radiusPx = 375.0f; c.pad = 40; cases.push_back(c);
        c = Case{}; c.name = "case_fog_rows_1x.png"; c.rowFog = 1; cases.push_back(c);
        c = Case{}; c.name = "case_fog_rows_missing_1x.png"; c.rowFog = 2; cases.push_back(c);
        c = Case{}; c.name = "case_reveal_all_1x.png"; c.flags |= MinimapGpu::FrameRevealAll; cases.push_back(c);
        c = Case{}; c.name = "case_animated_t40_1x.png"; c.flags |= MinimapGpu::FrameAnimate; c.timeSeconds = 40.0f; cases.push_back(c);
        c = Case{}; c.name = "case_r240_1x.png"; c.radiusPx = 240.0f; cases.push_back(c);
        if (g_output.format == VK_FORMAT_R8G8B8A8_UNORM)
        {
            c = Case{}; c.name = "case_srgb_target_1x.png"; c.srgbTarget = true; cases.push_back(c);
        }
        {
            // every sprite kind near the player, heading 0 (north up): remote player facing east
            // (arrow must point right), ping, waypoint, death and custom pin without atlas icons
            c = Case{}; c.name = "case_sprite_kinds_3x.png"; c.radiusPx = 375.0f; c.pad = 40; c.heading = 0.0f; c.noMarkers = true;
            const auto add = [&](float dx, float dz, MinimapGpu::MarkerKind kind, float heading)
            {
                MinimapGpu::MarkerInput m;
                m.x = c.playerX + dx; m.z = c.playerZ + dz; m.kind = kind; m.heading = heading; m.key = 0;
                c.extraMarkers.push_back(m);
            };
            add(120.0f, 0.0f, MinimapGpu::MarkerKind::RemotePlayer, 1.5708f);
            add(0.0f, 150.0f, MinimapGpu::MarkerKind::Ping, 0.0f);
            add(-150.0f, 0.0f, MinimapGpu::MarkerKind::Waypoint, 0.0f);
            add(0.0f, -150.0f, MinimapGpu::MarkerKind::Death, 0.0f);
            add(110.0f, -110.0f, MinimapGpu::MarkerKind::CustomPin, 0.0f);
            add(-110.0f, 110.0f, MinimapGpu::MarkerKind::MapMarker, 0.0f);
            cases.push_back(c);
        }
        // full 1080p frame, disc where the game puts it (top right): checks NDC and dynamic viewport
        c = Case{}; c.name = "case_frame_1920x1080.png"; c.frameWidth = 1920; c.frameHeight = 1080;
        c.centerX = 1920.0f - 58.0f - 12.0f - 125.0f; c.centerY = 70.0f + 12.0f + 125.0f; cases.push_back(c);
    }

    if (menuOnly)
        cases.clear();
    std::vector<std::uint8_t> unorm1x;
    for (const Case& c : cases)
    {
        std::vector<std::uint8_t> pixels;
        const bool ok = RenderCase(vk, in, c, trialMemory, outDir, &pixels);
        Check(ok, ("rendered " + c.name).c_str());
        if (!ok && vk.deviceLost)
            break;
        if (ok && c.name == "pergament_gpu_1x.png")
            unorm1x = pixels;
        if (ok && c.rowFog == 1)
            Check(!pixels.empty() && pixels == unorm1x, "updating fog rows gives exactly the image of a full upload");
        if (ok && c.rowFog == 2)
            Check(!pixels.empty() && pixels != unorm1x, "a missing row update is visible (the check above can fail)");
        if (ok && c.srgbTarget && unorm1x.size() == pixels.size())
        {
            // The sRGB path linearises in the shader and the hardware re-encodes: opaque pixels match
            // within rounding. Semi-transparent ones (drop shadow, AA edges) blend in linear space on
            // an sRGB attachment, so they legitimately differ (mostly the drop-shadow ring); judge
            // inside the opaque disc by mean and share within 8.
            int maxDiff = 0;
            double sum = 0.0;
            std::size_t within = 0, count = 0;
            for (std::size_t i = 0; i < pixels.size(); ++i)
            {
                const std::size_t p = i / 3;
                const float dx = static_cast<float>(p % 282) + 0.5f - 141.0f, dy = static_cast<float>(p / 282) + 0.5f - 141.0f;
                if (dx * dx + dy * dy > 123.0f * 123.0f)
                    continue;
                const int d = std::abs(static_cast<int>(pixels[i]) - static_cast<int>(unorm1x[i]));
                maxDiff = (std::max)(maxDiff, d);
                sum += d;
                within += d <= 8 ? 1 : 0;
                ++count;
            }
            const double share = 100.0 * within / count;
            std::printf("  srgb vs unorm (disc): mean %.3f, max %d, within 8: %.2f %%\n", sum / count, maxDiff, share);
            Check(sum / count < 1.0 && share >= 97.0, "sRGB target reproduces the UNORM output inside the disc");
        }
        if (ok && c.zeroFog && c.noMarkers)
        {
            // Inside the disc (excluding the arrow, cone and badge area) everything must be smoke: dark and unsaturated.
            const float cx = pixels.empty() ? 0.0f : 141.0f;
            std::size_t bright = 0, total = 0;
            for (int y = 0; y < 282; ++y)
                for (int x = 0; x < 282; ++x)
                {
                    const float dx = x + 0.5f - cx, dy = y + 0.5f - cx;
                    const float r = std::sqrt(dx * dx + dy * dy);
                    if (r > 118.0f || r < 30.0f)
                        continue;
                    const std::uint8_t* p = &pixels[(static_cast<std::size_t>(y) * 282 + x) * 3];
                    ++total;
                    bright += (p[0] > 100 || p[1] > 100 || p[2] > 100) ? 1 : 0;
                }
            std::printf("  fog zero: %zu of %zu disc pixels brighter than 100\n", bright, total);
            Check(total > 0 && bright * 1000 < total, "fog all zero renders only smoke (no parchment)");
        }
    }
    if (extra && !menuOnly && !vk.deviceLost)
        RunPinsAltars(vk, in, trialMemory, pinsDir);
    if (!menuOnly && !vk.deviceLost)
        RunNegativeChecks(vk, in);
    if (menu && !vk.deviceLost)
        RunMenuCases(vk, in, trialMemory, menuDir);
    if (g_output.hdr10 && !vk.deviceLost)
    {
        RunHdrPatches(vk);
        if (!menuOnly)
            RunHdrBackdrops(vk, in, trialMemory, outDir + "\\backdrops", menu);
        ImageError sum;
        for (const ImageError& e : g_hdrErrors)
        {
            sum.mean += e.mean / g_hdrErrors.size();
            sum.over8 += e.over8 / g_hdrErrors.size();
            sum.p99 = (std::max)(sum.p99, e.p99);
            sum.worst = (std::max)(sum.worst, e.worst);
            sum.over24 = (std::max)(sum.over24, e.over24);
        }
        std::printf("HDR vs SDR over %zu cases: mean of means %.2f, worst p99 %.1f, worst pixel %.1f, average share over 8 %.2f %%, worst share over 24 %.3f %%\n",
            g_hdrErrors.size(), sum.mean, sum.p99, sum.worst, sum.over8, sum.over24);
        Check(!g_hdrErrors.empty() && sum.mean <= 1.5 && sum.over8 <= 1.0, "HDR vs SDR: mean of means <= 1.5, average share over 8 <= 1 %");
    }
    // After every other case, so their order and output stay as they were.
    if (extra && !menuOnly && !vk.deviceLost)
        RunCaveCases(vk, in, trialMemory, caveDir, caveFail);

    DestroyVulkan(vk);
    std::printf("%s (%d failure%s)\n", g_failures == 0 ? "PASS" : "FAIL", g_failures, g_failures == 1 ? "" : "s");
    return g_failures == 0 ? 0 : 1;
}
