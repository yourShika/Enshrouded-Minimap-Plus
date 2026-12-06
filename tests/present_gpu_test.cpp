// Runs the production swapchain records, renderer build and submit on a real GPU with offscreen
// "swapchain" images: HDR10 switched on and off on a reused handle, unsupported outputs, a
// changed white level, the classic style (textured and raster frame), the menu renderer and the
// cave view (docs/cave-map.md; images in <outdir>\cave).
//
//   present_gpu_test.exe <assets folder> <output folder for PNGs> [--gpu <name>]
//
// The test stops without a matching GPU. It opens no window, no shared memory and no game.
#include "common/vk_offscreen.h"      // before dllmain.cpp, which has Vulkan types of its own
#include "common/png_write.h"
#include "../src/dllmain.cpp"

namespace
{
    using GpuTest::Check;
    using GpuTest::DecodedImage;
    using GpuTest::OutputMode;

    constexpr std::uint32_t kWidth = 800, kHeight = 600;
    constexpr std::uint32_t kHdr10 = 1000104008, kDolbyVision = 1000104009, kScRgb = 1000104002, kHlg = 1000104010;
    const OutputMode& kRgba8 = GpuTest::kOutputModes[0];
    const OutputMode& kRgba8Srgb = GpuTest::kOutputModes[2];
    const OutputMode& kSdr10 = GpuTest::kOutputModes[4];
    const OutputMode& kHdr = GpuTest::kOutputModes[6];

    GpuTest::Vk vk;
    std::vector<GpuTest::Target> targets;        // all of them live until the end, like late-destroyed swapchains
    std::vector<std::string> logLines;
    std::string outDir;
    void* const kHandle = reinterpret_cast<void*>(0x7000);   // never passed to Vulkan

    std::int32_t __fastcall NoSwapchainImages(void*, void*, std::uint32_t*, void*) { return -1; }

    std::size_t CountLog(const char* text)
    {
        return static_cast<std::size_t>(std::count_if(logLines.begin(), logLines.end(),
            [text](const std::string& line) { return line.find(text) != std::string::npos; }));
    }

    // A new "swapchain" image, reported through the exports the layer calls.
    void Recreate(const OutputMode& mode, std::uint32_t colorSpace, void* handle = kHandle, bool withCreateInfo = true)
    {
        GpuTest::Target target;
        if (!GpuTest::CreateTarget(vk, target, kWidth, kHeight, mode.format))
        {
            std::printf("target creation failed\n");
            std::exit(3);
        }
        targets.push_back(target);
        VkSwapchainCreateInfoKHR info{};
        info.sType = 1000001000;
        info.imageFormat = mode.format;
        info.imageColorSpace = colorSpace;
        info.imageExtent = { kWidth, kHeight };
        info.minImageCount = 1;
        if (withCreateInfo)
            EmbervaleMinimap_OnSwapchain(vk.device, &info, handle);
        std::uint32_t count = 1;
        EmbervaleMinimap_OnSwapchainImages(vk.device, handle, &count, &targets.back().image, 0);
    }

    // Clear (the game's frame), production build and submit, then read the image back.
    bool Frame(const OutputMode& mode, DecodedImage& image, double white = 250.0, void* handle = kHandle)
    {
        const GpuTest::Target& target = targets.back();
        const float backdrop[3] = { 74.0f / 255.0f, 74.0f / 255.0f, 76.0f / 255.0f };
        if (!GpuTest::BeginCommands(vk))
            std::exit(3);
        GpuTest::RecordClear(vk, target, GpuTest::ClearValue(mode, backdrop, white));
        if (vk.endCommandBuffer(vk.commandBuffer) != 0 || !GpuTest::SubmitAndWait(vk))
            std::exit(3);

        SwapchainRuntimeInfo snapshot{};
        if (!TryGetSwapchainSnapshot(reinterpret_cast<uintptr_t>(handle), snapshot))
        {
            snapshot.handle = reinterpret_cast<uintptr_t>(handle);
            snapshot.device = reinterpret_cast<uintptr_t>(vk.device);
        }
        g_playerPosition.lastUpdateTick = GetTickCount();
        VkPresentInfoKHR present{}, adjusted{};
        const void* semaphore = nullptr;
        const bool submitted = BuildVulkanMinimapRendererLocked(snapshot) &&
            SubmitVulkanMinimapFrameLocked(vk.queue, present, 0, adjusted, &semaphore);

        if (!GpuTest::BeginCommands(vk))
            std::exit(3);
        GpuTest::RecordReadback(vk, target);
        if (vk.endCommandBuffer(vk.commandBuffer) != 0 || !GpuTest::SubmitAndWait(vk, semaphore))
            std::exit(3);
        image = GpuTest::Decode(mode, target.mapped, static_cast<std::size_t>(kWidth) * kHeight, white);
        return submitted;
    }

    void Save(const char* name, const DecodedImage& image)
    {
        const std::string path = outDir + "\\" + name;
        MinimapTools::WritePng(std::wstring(path.begin(), path.end()), kWidth, kHeight, 3, image.rgb8.data());
    }

    GpuTest::ImageError Compare(const DecodedImage& expected, const DecodedImage& actual)
    {
        std::vector<std::uint8_t> drawn(expected.rgb.size() / 3);
        for (std::size_t i = 0; i < drawn.size(); ++i)
            drawn[i] = std::fabs(expected.rgb[i * 3] - 74.0f) > 0.75f || std::fabs(expected.rgb[i * 3 + 1] - 74.0f) > 0.75f ||
                std::fabs(expected.rgb[i * 3 + 2] - 76.0f) > 0.75f ? 1 : 0;
        return GpuTest::CompareImages(expected.rgb, actual.rgb, drawn);
    }

    bool OnlyBackdrop(const DecodedImage& image)
    {
        for (std::size_t i = 0; i < image.rgb8.size(); i += 3)
            if (image.rgb8[i] != 74 || image.rgb8[i + 1] != 74 || image.rgb8[i + 2] != 76)
                return false;
        return true;
    }

    // HDR on and off on one handle. `sdr` returns the rgba8 image.
    void RunSwitches(const char* style, DecodedImage& sdr)
    {
        std::printf("%s: output switches on one handle\n", style);
        DecodedImage image;
        Recreate(kRgba8, 0);
        Check(Frame(kRgba8, sdr) && !OnlyBackdrop(sdr), "SDR draws");
        Save((std::string(style) + "_sdr.png").c_str(), sdr);

        Recreate(kHdr, kHdr10);
        Check(Frame(kHdr, image), "HDR10 on the reused handle draws");
        Save((std::string(style) + "_hdr.png").c_str(), image);
        std::printf("  max %.1f nits\n", image.maxNits);
        Check(image.maxNits > 100.0 && image.maxNits <= 255.0, "nothing is brighter than the white level");
        const GpuTest::ImageError e = Compare(sdr, image);
        GpuTest::PrintError("HDR vs SDR", e);
        Check(e.pixels > 1000 && e.mean <= 1.5 && e.p99 <= 9.0, "HDR10 looks like SDR");
        Check(image.opaque, "the swapchain alpha is kept");
        Check(!logLines.empty() && CountLog("| format=64 | color_space=1000104008 | output=hdr10-pq | hdr_white=250 | images=1") > 0,
            "the log names format, color space, output and white level");

        Recreate(kSdr10, 0);
        Check(Frame(kSdr10, image), "format 64 with the sRGB color space draws as SDR");
        const GpuTest::ImageError ten = Compare(sdr, image);
        GpuTest::PrintError("10-bit SDR vs SDR", ten);
        Check(ten.worst <= 2.0, "format 64 with the sRGB color space is the SDR image");

        for (const std::uint32_t colorSpace : { kDolbyVision, kScRgb, kHlg })
        {
            const std::size_t before = CountLog("overlay off");
            Recreate(kSdr10, colorSpace);
            bool drawn = false;
            for (int i = 0; i < 3; ++i)
                drawn = Frame(kSdr10, image) || drawn;
            Check(!drawn && OnlyBackdrop(image) && !g_renderer.ready && g_renderer.device == 0 && CountLog("overlay off") == before + 1,
                ("color space " + std::to_string(colorSpace) + ": nothing drawn, one log line").c_str());
        }
        Recreate(kRgba8Srgb, 0);
        Check(Frame(kRgba8Srgb, image) && !OnlyBackdrop(image) && CountLog("| format=43 | color_space=0 | output=sdr-linear | images=1") > 0,
            "an _SRGB format draws as before");
        Recreate(kRgba8, kHdr10);
        Check(!Frame(kRgba8, image) && OnlyBackdrop(image), "8-bit format with the HDR10 color space: nothing drawn");

        Recreate(kHdr, kHdr10);
        Check(Frame(kHdr, image) && image.maxNits <= 255.0 && Compare(sdr, image).p99 <= 9.0, "HDR10 works again after unsupported outputs");
        Recreate(kRgba8, 0);
        Check(Frame(kRgba8, image) && image.hash == sdr.hash, "SDR after HDR10 is pixel-identical to the first SDR frame");
    }

#if __has_include("../src/rework/output_color.h")
    void RunWhiteChange(const char* style)
    {
        std::printf("%s: hdr_white_nits\n", style);
        DecodedImage normal, dim;
        Recreate(kHdr, kHdr10);
        Check(Frame(kHdr, normal), "HDR10 draws with 250 nits");
        const double created = g_renderer.createdMs;
        const std::size_t builds = CountLog("renderer ready");
        g_hdrWhiteNits = 100;
        Check(Frame(kHdr, dim, 100.0), "HDR10 draws with 100 nits");
        std::printf("  max %.1f -> %.1f nits\n", normal.maxNits, dim.maxNits);
        GpuTest::PrintError("100 vs 250 nits, each relative to its white", Compare(normal, dim));
        Check(dim.maxNits <= 102.0 && Compare(normal, dim).p99 <= 6.0, "the next frame uses the new white level everywhere");
        Check(g_renderer.createdMs == created && CountLog("renderer ready") == builds, "a new white level rebuilds nothing");
        g_hdrWhiteNits = MinimapColor::kHdrWhiteDefault;
    }

    // The menu renderer the mod creates for this swapchain, with a white box instead of the menu.
    void RunMenu()
    {
        std::printf("menu renderer\n");
        const struct { const OutputMode* mode; std::uint32_t colorSpace; int white; std::uint32_t code; } cases[] = {
            { &kHdr, kHdr10, 250, 616 }, { &kHdr, kHdr10, 100, 520 }, { &kSdr10, 0, 100, 1023 } };
        for (const auto& c : cases)
        {
            DecodedImage image;
            g_hdrWhiteNits = c.white;
            Recreate(*c.mode, c.colorSpace);
            bool ok = Frame(*c.mode, image) && EnsureLootMenuRendererLocked(g_renderer);
            LootMenu::MenuFrame frame;
            frame.count = 1;
            frame.sprites[0].mode = 8;
            const float rect[4] = { 100.0f, 100.0f, 50.0f, 50.0f };
            std::copy(rect, rect + 4, frame.sprites[0].rect);
            frame.sprites[0].uv[0] = frame.sprites[0].uv[1] = 40.0f;
            std::fill(frame.sprites[0].color, frame.sprites[0].color + 4, 1.0f);
            const float black[3] = {};
            ok = ok && GpuTest::BeginCommands(vk);
            if (ok)
            {
                GpuTest::RecordClear(vk, targets.back(), GpuTest::ClearValue(*c.mode, black, 250.0));
                ok = RecordLootMenuUploadsLocked(g_renderer, vk.commandBuffer, 0);
                MinimapVk::VkRenderPassBeginInfo rp{};
                rp.renderPass = reinterpret_cast<void*>(g_renderer.renderPass);
                rp.framebuffer = reinterpret_cast<void*>(g_renderer.framebuffers[0]);
                rp.renderArea.extent.width = kWidth;
                rp.renderArea.extent.height = kHeight;
                vk.cmdBeginRenderPass(vk.commandBuffer, &rp, 0);
                ok = ok && g_renderer.menu->RecordDraw(vk.commandBuffer, 0, frame);
                vk.cmdEndRenderPass(vk.commandBuffer);
                GpuTest::RecordReadback(vk, targets.back());
                ok = vk.endCommandBuffer(vk.commandBuffer) == 0 && GpuTest::SubmitAndWait(vk) && ok;
            }
            const std::uint32_t pixel = static_cast<const std::uint32_t*>(targets.back().mapped)[100 * kWidth + 100];
            std::printf("  %s, %d nits: white box has code %u\n", c.mode->name, c.white, pixel & 1023u);
            Check(ok && (pixel & 1023u) == c.code && ((pixel >> 10) & 1023u) == c.code, "the menu renderer uses the output and white level of its frame");
        }
        g_hdrWhiteNits = MinimapColor::kHdrWhiteDefault;
    }
#endif

    void TimeClassicRecording()
    {
        for (const OutputMode* mode : { &kRgba8, &kHdr })
        {
            Recreate(*mode, mode->hdr10 ? kHdr10 : 0u);
            DecodedImage image;
            std::vector<double> ms;
            Frame(*mode, image);
            for (int i = 0; i < 60; ++i)
            {
                g_renderer.fns.deviceWaitIdle(vk.device);
                g_playerPosition.lastUpdateTick = GetTickCount();
                const double start = MonotonicMs();
                RecordVulkanMinimapCommandLocked(0, 0, true, false);
                ms.push_back(MonotonicMs() - start);
            }
            std::sort(ms.begin(), ms.end());
            std::printf("  classic recording on the CPU, %s: median %.3f ms\n", mode->name, ms[ms.size() / 2]);
        }
    }

    // Cave view (docs/cave-map.md 3.5) through the production present path: samples injected into
    // the cave map, the Update step of the mod (ServiceCaveMap), the view key's module call, and
    // the renderer's own raster upload. Images go to <outdir>\cave.
    MinimapCave::Sample CaveSample(std::uint32_t tick, float x, float y, float z, MinimapCave::State state, std::uint8_t flags = 0)
    {
        MinimapCave::Sample s;
        s.tick = tick; s.x = x; s.y = y; s.z = z; s.state = state; s.flags = flags; s.depth = 40.0f;
        return s;
    }

    // UpdateCaveViewHotkey's handler once GetAsyncKeyState reported the key (no key is sent to
    // the desktop here).
    void PressCaveViewKey()
    {
        OnCaveViewKeyPressed();
    }

    bool CaveDrawn()
    {
        return g_renderer.pergament != nullptr && g_renderer.pergament->LastCaveDrawn();
    }

    void RunCave()
    {
        std::printf("cave view\n");
        CreateDirectoryA((outDir + "\\cave").c_str(), nullptr);
        const std::string trails = outDir + "\\cave\\trails";
        MinimapCaveMap::SetStorageDirectoryForTest(std::wstring(trails.begin(), trails.end()));
        g_mapStylePergament = true;
        g_hdrWhiteNits = 250;
        MinimapCaveMap::Config config;
        config.enabled = true;
        config.pergament = true;
        config.save = false;
        MinimapCaveMap::SetConfig(config);
        MinimapCaveMap::SetViewModeForTest(MinimapCaveMap::ViewMode::Auto);

        DecodedImage surface, cave, image;
        Recreate(kRgba8, 0);
        Check(Frame(kRgba8, surface) && !OnlyBackdrop(surface) && !CaveDrawn(), "cave: the surface frame draws (hash A)");
        Save("cave\\present_surface_sdr.png", surface);
        Check(g_renderer.pergament != nullptr && g_renderer.pergament->HasCave() && g_caveRendererState.load() == 1 &&
            CountLog("Pergament cave view ready") > 0 && CountLog("cave view unavailable") == 0, "cave: the renderer has the cave resources");

        // 3 s underground: the auto view stays on the surface, the key forces the cave view.
        std::uint32_t t = GetTickCount();
        std::vector<MinimapCave::Sample> walk;
        walk.push_back(CaveSample(t, 3746.0f, 843.0f, 1430.0f, MinimapCave::State::Surface, MinimapCave::SampleFresh));
        for (int i = 0; i < 30; ++i)
            walk.push_back(CaveSample(t += 100, 3740.0f + 1.0f * i, 800.0f, 1430.0f, MinimapCave::State::Underground));
        MinimapCaveMap::InjectForTest(walk.data(), walk.size());
        ServiceCaveMap(t);
        Check(!MinimapCaveMap::IsViewShown() && MinimapCaveMap::PublishedRasterVersion() != 0, "cave: 3 s underground builds a raster, the auto view stays");
        Check(Frame(kRgba8, image) && image.hash == surface.hash && !CaveDrawn(), "cave: auto view on the surface draws hash A");

        const std::size_t builds = CountLog("renderer ready");
        PressCaveViewKey();
        PressCaveViewKey();
        Check(MinimapCaveMap::Mode() == MinimapCaveMap::ViewMode::Cave && g_caveViewShown.load() &&
            CountLog("[Minimap] cave view mode=cave | key=F7") == 1, "cave: two key presses force the cave view");
        Check(Frame(kRgba8, cave) && CaveDrawn() && cave.hash != surface.hash, "cave: the forced cave view differs from the surface");
        Check(CountLog("renderer ready") == builds, "cave: switching the view builds no renderer");
        Save("cave\\present_cave_sdr.png", cave);

        // HDR10 on a new swapchain: the rebuilt renderer gets the raster again.
        Recreate(kHdr, kHdr10);
        Check(Frame(kHdr, image) && CaveDrawn() && CountLog("renderer ready") > builds, "cave: the rebuilt HDR10 renderer draws the cave view");
        Save("cave\\present_cave_hdr.png", image);
        const GpuTest::ImageError e = Compare(cave, image);
        GpuTest::PrintError("cave HDR vs SDR", e);
        std::printf("  max %.1f nits\n", image.maxNits);
        Check(e.pixels > 1000 && e.p99 <= 9.0 && image.maxNits <= 255.0, "cave: HDR10 looks like SDR and stays at the white level");
        Recreate(kRgba8, 0);
        Check(Frame(kRgba8, image) && CaveDrawn() && image.hash == cave.hash, "cave: a renderer rebuild re-uploads the raster (same cave image)");

        // Back to Auto (Cave -> Auto) while on the surface: the surface image A again.
        PressCaveViewKey();
        std::vector<MinimapCave::Sample> up;
        for (int i = 0; i < 5; ++i)
            up.push_back(CaveSample(t += 100, 3746.0f, 843.0f, 1429.0f, MinimapCave::State::Surface));
        MinimapCaveMap::InjectForTest(up.data(), up.size());
        ServiceCaveMap(t);
        Check(MinimapCaveMap::Mode() == MinimapCaveMap::ViewMode::Auto && !g_caveViewShown.load(), "cave: the third press returns to auto");
        Check(Frame(kRgba8, image) && !CaveDrawn() && image.hash == surface.hash, "cave: back on the surface the image is hash A");

        // map_style=classic: no cave drawing even when forced.
        g_mapStylePergament = false;
        config.pergament = false;
        MinimapCaveMap::SetConfig(config);
        DecodedImage classic;
        Recreate(kRgba8, 0);
        Check(Frame(kRgba8, classic) && !OnlyBackdrop(classic), "cave: the classic widget draws");
        MinimapCaveMap::SetViewModeForTest(MinimapCaveMap::ViewMode::Cave);
        Check(Frame(kRgba8, image) && image.hash == classic.hash && !g_renderer.pergamentReady && !MinimapCaveMap::IsViewShown() &&
            !g_caveViewShown.load(), "cave: map_style=classic draws no cave view");
        Save("cave\\present_classic_sdr.png", image);

        MinimapCaveMap::SetViewModeForTest(MinimapCaveMap::ViewMode::Auto);
        MinimapCaveMap::ResetSession(2000, &CaveMapLogSink);
        MinimapCaveMap::Shutdown(5000);
        RemoveDirectoryA(trails.c_str());
    }
}

int main(int argc, char** argv)
{
    if (argc < 3)
    {
        std::printf("usage: present_gpu_test <assets> <outdir> [--gpu <name>]\n");
        return 2;
    }
    char fullOut[MAX_PATH] = {};
    GetFullPathNameA(argv[2], MAX_PATH, fullOut, nullptr);
    outDir = fullOut;
    CreateDirectoryA(outDir.c_str(), nullptr);
    if (!SetCurrentDirectoryA(argv[1]))          // the mod also looks for its assets here
    {
        std::printf("assets folder not found\n");
        return 2;
    }
    const std::string gpu = argc >= 5 && std::strcmp(argv[3], "--gpu") == 0 ? argv[4] : "";
    if (!GpuTest::CreateVulkan(vk, gpu, false))
    {
        GpuTest::DestroyVulkan(vk);
        return 3;
    }

    static ModContext context{};
    context.Log = [](const char* message) { logLines.push_back(message); std::printf("  log: %s\n", message); };
    g_modContext = &context;
    g_originalGetSwapchainImages = reinterpret_cast<uintptr_t>(&NoSwapchainImages);   // vkGetSwapchainImagesKHR needs the extension
    g_lastVulkanQueueFamilyIndex = vk.queueFamily;
    MinimapVk::VkPhysicalDeviceMemoryProperties memory = vk.memory;
    EmbervaleMinimap_OnDevice(vk.device, &memory, sizeof(memory));
    g_playerPosition.valid = true;
    g_playerPosition.hasHeading = true;
    g_playerPosition.headingRadians = -2.1f;
    g_playerPosition.x = WorldToFixed(3746.0f);
    g_playerPosition.z = WorldToFixed(1429.0f);
    g_headingSmoothingMs = 0;
    g_animateFog = false;
    g_debugRevealMap = true;                     // no fog feed here

    DecodedImage sdr, image;
    g_mapStylePergament = true;
    RunSwitches("pergament", sdr);
    Check(g_renderer.pergamentReady, "the Pergament renderer draws");

    g_mapStylePergament = false;
    RunSwitches("classic", sdr);
    Check(g_renderer.frameTextureReady && !g_renderer.pergamentReady, "the classic widget draws its textured frame");
    std::printf("classic: raster frame\n");
    Recreate(kRgba8, 0);
    Frame(kRgba8, sdr);
    g_renderer.frameTextureReady = false;        // the fallback when the texture or its pipeline fails
    Frame(kRgba8, sdr);
    Recreate(kHdr, kHdr10);
    Frame(kHdr, image);
    g_renderer.frameTextureReady = false;
    const bool drawn = Frame(kHdr, image);
    Save("classic_raster_hdr.png", image);
    const GpuTest::ImageError raster = Compare(sdr, image);
    GpuTest::PrintError("HDR vs SDR", raster);
    Check(drawn && image.maxNits <= 255.0 && raster.p99 <= 2.0, "the raster frame is converted too");

    // Build only, never submit: older code guessed format 37 and the desktop size here, and
    // drawing with a framebuffer larger than the image lost the device.
    std::printf("records without create info\n");
    void* const other = reinterpret_cast<void*>(0x7100);
    const std::size_t off = CountLog("create info missing");
    Recreate(kRgba8, 0, other, false);
    SwapchainRuntimeInfo snapshot{};
    Check(TryGetSwapchainSnapshot(0x7100, snapshot) && snapshot.images.size() == 1 && !BuildVulkanMinimapRendererLocked(snapshot) &&
        !BuildVulkanMinimapRendererLocked(snapshot) && g_renderer.device == 0 && CountLog("create info missing") == off + 1,
        "a swapchain known only by its images is not drawn to (one log line)");
    Recreate(kRgba8, 0, other);
    Check(Frame(kRgba8, image, 250.0, other) && !OnlyBackdrop(image), "it is drawn to as soon as its create info arrives");

#if __has_include("../src/rework/output_color.h")
    RunWhiteChange("classic");
    g_mapStylePergament = true;
    RunWhiteChange("pergament");
    RunMenu();
    g_mapStylePergament = false;
#endif
    TimeClassicRecording();
    RunCave();

    DestroyVulkanMinimapRendererLocked();
    for (GpuTest::Target& target : targets)
        GpuTest::DestroyTarget(vk, target);
    GpuTest::DestroyVulkan(vk);
    g_modContext = nullptr;
    std::printf("%s (%d failures)\n", GpuTest::g_failures == 0 ? "PASS" : "FAIL", GpuTest::g_failures);
    return GpuTest::g_failures == 0 ? 0 : 1;
}
