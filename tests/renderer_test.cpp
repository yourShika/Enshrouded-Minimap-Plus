// Exercise the production submission path with delayed GPU completion.
#include "../src/pch.h"
// The real cursor depends on the desktop. Here it is always hidden, as in the world.
static BOOL WINAPI HiddenCursor(CURSORINFO* info) { info->flags = 0; return TRUE; }
#define GetCursorInfo HiddenCursor
#include "../src/dllmain.cpp"
#undef GetCursorInfo
#include "../src/rework/game_input.h"
#include <iostream>

namespace
{
    constexpr std::int32_t TEST_ERROR = -4;
    constexpr std::size_t SLOTS = 4;                     // 2 images: command buffers and fences per slot
    struct FakeGpu
    {
        bool pending[SLOTS] = {};
        bool signaled[SLOTS] = { true, true, true, true };
        std::uint32_t image = 0;                         // image of the Submit call under test
        bool invalidReset = false, invalidSubmit = false, idle = false, destroyedBeforeIdle = false;
        int commandResets = 0, fenceResets = 0, submissions = 0, destroyedFences = 0, fenceWaits = 0;
        bool invalidWait = false;
        std::int32_t waitResult = 0;
        bool recordFault = false, submitFault = false, faultScopeUnwound = false;
        std::int32_t statusResult = 0, commandResetResult = 0, beginResult = 0, endResult = 0, fenceResetResult = 0, submitResult = 0;
    } gpu;
    struct FaultScope { ~FaultScope() { gpu.faultScopeUnwound = true; } };
    const void* gameSemaphore = reinterpret_cast<void*>(0x500);
    VkPresentInfoKHR present{}, adjusted{};
    const void* adjustedSemaphore = nullptr;

    void Check(bool ok, const char* description)
    {
        if (!ok)
        {
            std::cerr << "FAIL: " << description << '\n';
            std::exit(1);
        }
        std::cout << "PASS: " << description << '\n';
    }

    void Complete(std::size_t index)
    {
        gpu.pending[index] = false;
        gpu.signaled[index] = true;
    }

    void CompleteAll()
    {
        for (std::size_t slot = 0; slot < SLOTS; ++slot)
            Complete(slot);
    }

    void Setup()
    {
        gpu = {};
        g_renderer = {};
        g_renderer.ready = true;
        g_renderer.device = 0x1;
        g_renderer.commandBuffers = { 0x100, 0x101, 0x102, 0x103 };
        g_renderer.framebuffers = { 0x200, 0x201 };
        g_renderer.submissionFences = { 0x300, 0x301, 0x302, 0x303 };
        g_renderer.renderCompleteSemaphores = { 0x400, 0x401 };
        g_renderer.fns.getFenceStatus = [](void*, void* fence) -> std::int32_t {
            if (gpu.statusResult != VK_SUCCESS) return gpu.statusResult;
            return gpu.signaled[reinterpret_cast<uintptr_t>(fence) - 0x300] ? VK_SUCCESS : VK_NOT_READY;
        };
        g_renderer.fns.resetCommandBuffer = [](void* command, std::uint32_t) -> std::int32_t {
            ++gpu.commandResets;
            gpu.invalidReset |= gpu.pending[reinterpret_cast<uintptr_t>(command) - 0x100];
            return gpu.commandResetResult;
        };
        g_renderer.fns.beginCommandBuffer = [](void*, const VkCommandBufferBeginInfo*) -> std::int32_t { return gpu.beginResult; };
        g_renderer.fns.endCommandBuffer = [](void*) -> std::int32_t { return gpu.endResult; };
        g_renderer.fns.cmdBeginRenderPass = [](void*, const VkRenderPassBeginInfo* begin, std::uint32_t) {
            gpu.invalidSubmit |= reinterpret_cast<uintptr_t>(begin->framebuffer) != 0x200 + gpu.image;
            if (gpu.recordFault) { FaultScope scope; RaiseException(EXCEPTION_ACCESS_VIOLATION, 0, 0, nullptr); }
        };
        g_renderer.fns.cmdEndRenderPass = [](void*) {};
        g_renderer.fns.resetFences = [](void*, std::uint32_t count, void* const* fences) -> std::int32_t {
            ++gpu.fenceResets;
            const auto index = reinterpret_cast<uintptr_t>(fences[0]) - 0x300;
            gpu.invalidReset |= count != 1 || gpu.pending[index];
            if (gpu.fenceResetResult == VK_SUCCESS) gpu.signaled[index] = false;
            return gpu.fenceResetResult;
        };
        g_renderer.fns.queueSubmit = [](void*, std::uint32_t count, const VkSubmitInfo* info, void* fence) -> std::int32_t {
            ++gpu.submissions;
            if (gpu.submitFault) { FaultScope scope; RaiseException(EXCEPTION_ACCESS_VIOLATION, 0, 0, nullptr); }
            const auto index = reinterpret_cast<uintptr_t>(fence) - 0x300;
            if (index >= SLOTS) { gpu.invalidSubmit = true; return TEST_ERROR; }
            gpu.invalidSubmit |= count != 1 || gpu.signaled[index] || gpu.pending[index] ||
                info->commandBufferCount != 1 || info->signalSemaphoreCount != 1 ||
                reinterpret_cast<uintptr_t>(info->pCommandBuffers[0]) != 0x100 + index ||
                reinterpret_cast<uintptr_t>(info->pSignalSemaphores[0]) != 0x400 + gpu.image ||
                info->waitSemaphoreCount != present.waitSemaphoreCount || info->pWaitSemaphores != present.pWaitSemaphores ||
                (info->waitSemaphoreCount != 0 && (info->pWaitDstStageMask == nullptr ||
                    info->pWaitDstStageMask[0] != VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT));
            if (gpu.submitResult == VK_SUCCESS) gpu.pending[index] = true;
            return gpu.submitResult;
        };
        g_renderer.fns.deviceWaitIdle = [](void*) -> std::int32_t {
            gpu.idle = true;
            CompleteAll();
            return VK_SUCCESS;
        };
        g_renderer.fns.destroyFence = [](void*, void*, const void*) {
            ++gpu.destroyedFences;
            gpu.destroyedBeforeIdle |= !gpu.idle;
        };
        present = {};
        present.waitSemaphoreCount = 1;
        present.pWaitSemaphores = &gameSemaphore;
        adjusted = {};
        adjusted.waitSemaphoreCount = 7; // Untouched unless an overlay was submitted.
        adjustedSemaphore = nullptr;
    }

    bool Submit(std::uint32_t index = 0)
    {
        gpu.image = index;
        return SubmitVulkanMinimapFrameLocked(reinterpret_cast<void*>(0x2), present, index, adjusted, &adjustedSemaphore);
    }

    // Two images in turn. At the present of frame k every overlay up to frame k - 1 - late has
    // finished. Returns how many of the frames were skipped.
    int CountSkips(std::size_t slots, int late, int frames)
    {
        Setup();
        g_renderer.commandBuffers.resize(slots);
        g_renderer.submissionFences.resize(slots);
        std::vector<int> slotFrame(slots, -1000);
        int skips = 0;
        for (int frame = 0; frame < frames; ++frame)
        {
            for (std::size_t slot = 0; slot < slots; ++slot)
                if (slotFrame[slot] <= frame - 1 - late)
                    Complete(slot);
            const std::uint32_t slot = g_renderer.nextFrameSlot;
            if (Submit(static_cast<std::uint32_t>(frame % 2)))
                slotFrame[slot] = frame;
            else
                ++skips;
            if (gpu.invalidReset || gpu.invalidSubmit)
                return -1;
        }
        return skips;
    }

    int outputLogs = 0;

    // What the overlay writes for each format and color space, and the records behind it
    // (docs/minimap-build-27054636.md 8). present_gpu_test draws the same cases on a GPU.
    void CheckSwapchainOutput()
    {
        using MinimapColor::Output;
        constexpr std::uint32_t srgb = 0, hdr10 = 1000104008;
        bool ok = true;
        for (const std::uint32_t format : { 37u, 44u, 51u, 58u, 64u })
            ok = ok && MinimapColor::Classify(true, format, srgb) == Output::Sdr;
        for (const std::uint32_t format : { 43u, 50u })
            ok = ok && MinimapColor::Classify(true, format, srgb) == Output::SdrLinear;
        Check(ok, "the sRGB color space is SDR, also with 10-bit formats");
        for (const std::uint32_t format : { 0u, 4u, 37u, 43u, 44u, 50u, 51u, 57u, 58u, 64u, 91u, 97u, 122u })
        {
            ok = ok && MinimapColor::Classify(true, format, hdr10) == (format == 58 || format == 64 ? Output::Hdr10 : Output::Off);
            ok = ok && MinimapColor::Classify(false, format, srgb) == Output::Off && MinimapColor::Classify(false, format, hdr10) == Output::Off;
            // Display P3, extended sRGB, BT.709, BT.2020 linear, Dolby Vision, HLG, Adobe RGB, pass-through, AMD, unknown
            for (const std::uint32_t space : { 1000104001u, 1000104002u, 1000104003u, 1000104004u, 1000104005u, 1000104006u, 1000104007u, 1000104009u,
                1000104010u, 1000104011u, 1000104012u, 1000104013u, 1000104014u, 1000213000u, 1u, 0xFFFFFFFFu })
                ok = ok && MinimapColor::Classify(true, format, space) == Output::Off;
        }
        for (const std::uint32_t format : { 0u, 4u, 57u, 91u, 97u, 122u, 0xFFFFFFFFu })
            ok = ok && MinimapColor::Classify(true, format, srgb) == Output::Off;
        Check(ok, "HDR10 needs a 10-bit format; other formats and color spaces, or no create info, are off");

        // ST 2084 reference codes (10 bit), then sRGB colours at 250 nits: white, black, red, green, blue, parchment, gold, ink.
        const int pq[][2] = { { 0, 0 }, { 1, 153 }, { 10, 307 }, { 80, 497 }, { 100, 520 }, { 200, 592 }, { 203, 594 }, { 250, 616 }, { 276, 627 },
            { 1000, 769 }, { 4000, 923 }, { 10000, 1023 } };
        for (const auto& p : pq)
            ok = ok && std::lround(MinimapColor::PqEncode(static_cast<float>(p[0]) / 10000.0f) * 1023.0f) == p[1];
        const int colors[][6] = { { 255, 255, 255, 616, 616, 616 }, { 0, 0, 0, 0, 0, 0 }, { 255, 0, 0, 567, 352, 239 }, { 0, 255, 0, 500, 607, 374 },
            { 0, 0, 255, 313, 215, 605 }, { 236, 218, 176, 589, 579, 535 }, { 178, 140, 88, 512, 481, 400 }, { 46, 26, 12, 256, 215, 161 } };
        MinimapColor::Hdr10ColorCache cache;
        for (const auto& c : colors)
        {
            const float in[3] = { c[0] / 255.0f, c[1] / 255.0f, c[2] / 255.0f };
            float out[3] = {};
            MinimapColor::EncodeHdr10(in, 250.0f, out);
            for (int pass = 0; pass < 2; ++pass)
                for (int i = 0; i < 3; ++i)
                    ok = ok && std::lround(out[i] * 1023.0f) == c[3 + i] && cache.Get(in[0], in[1], in[2], 250.0f)[i] == out[i];
        }
        Check(ok, "CPU colours have the HDR10 reference codes, also from the cache");
        const float bad[3] = { -1.0f, std::nanf(""), 9.0f };
        float out[3] = {};
        MinimapColor::EncodeHdr10(bad, 250.0f, out);
        ok = std::isfinite(out[0]) && std::isfinite(out[1]) && std::isfinite(out[2]) && (std::max)({ out[0], out[1], out[2] }) < 0.61f;
        Check(ok && std::lround(cache.Get(1.0f, 1.0f, 1.0f, 100.0f)[0] * 1023.0f) == 520 && std::lround(cache.Get(1.0f, 1.0f, 1.0f, 250.0f)[0] * 1023.0f) == 616,
            "colours outside 0..1 stay within the white level, and a new white level is not served from the cache");
        Check(MinimapColor::ClampHdrWhite(250.0f) == 250.0f && MinimapColor::ClampHdrWhite(0.0f) == 80.0f && MinimapColor::ClampHdrWhite(-INFINITY) == 80.0f &&
            MinimapColor::ClampHdrWhite(INFINITY) == 400.0f && MinimapColor::ClampHdrWhite(std::nanf("")) == 250.0f, "the white level stays between 80 and 400 nits");

        // Records: the color space belongs to the same creation as the format and generation.
        void* const handle = reinterpret_cast<void*>(0xA00);
        VkSwapchainCreateInfoKHR info{};
        info.imageFormat = 64;
        info.imageColorSpace = hdr10;
        info.imageExtent = { 2560, 1440 };
        EmbervaleMinimap_OnSwapchain(reinterpret_cast<void*>(1), &info, handle);
        SwapchainRuntimeInfo hdr{}, record{};
        Check(TryGetSwapchainSnapshot(0xA00, hdr) && hdr.createInfoKnown && hdr.format == 64 && hdr.colorSpace == hdr10,
            "the layer's create info reaches the record with its color space");
        std::uint32_t count = 2;
        void* images[2] = { reinterpret_cast<void*>(0xB0), reinterpret_cast<void*>(0xB1) };
        EmbervaleMinimap_OnSwapchainImages(reinterpret_cast<void*>(1), handle, &count, images, 0);
        Check(TryGetSwapchainSnapshot(0xA00, record) && record.createInfoKnown && record.format == 64 && record.colorSpace == hdr10 &&
            record.generation == hdr.generation && record.images.size() == 2, "the image list does not change the format or color space");
        RememberSwapchainCreate(reinterpret_cast<void*>(1), &info, handle, TEST_ERROR);
        Check(TryGetSwapchainSnapshot(0xA00, record) && record.generation == hdr.generation, "a failed creation changes nothing");
        info.imageColorSpace = srgb;
        EmbervaleMinimap_OnSwapchain(reinterpret_cast<void*>(1), &info, handle);
        Check(TryGetSwapchainSnapshot(0xA00, record) && record.colorSpace == srgb && record.generation > hdr.generation && record.images.empty(),
            "a reused handle gets the new color space and generation");
        EmbervaleMinimap_OnSwapchainImages(reinterpret_cast<void*>(1), reinterpret_cast<void*>(0xA10), &count, images, 0);
        Check(TryGetSwapchainSnapshot(0xA10, record) && !record.createInfoKnown, "an image list alone is not a create info");
        EmbervaleMinimap_OnSwapchain(reinterpret_cast<void*>(1), reinterpret_cast<const void*>(0x10), handle);
        Check(!TryGetSwapchainSnapshot(0xA00, record), "an unreadable create info drops the older record of that handle");

        // A color-space change alone invalidates the renderer. An unsupported output tears the old
        // renderer down once, builds and submits nothing, and is logged once per creation.
        Setup();
        g_renderer.swapchain = 0x900; g_renderer.swapchainGeneration = 7;
        g_renderer.images = { 0x910, 0x911 };
        g_renderer.width = 2560; g_renderer.height = 1440; g_renderer.format = 64;
        g_renderer.colorSpace = hdr10; g_renderer.output = Output::Hdr10;
        SwapchainRuntimeInfo live{};
        live.device = g_renderer.device; live.handle = 0x900; live.generation = 7; live.createInfoKnown = true;
        live.width = 2560; live.height = 1440; live.format = 64; live.colorSpace = hdr10; live.images = g_renderer.images;
        Check(RendererMatchesSwapchain(g_renderer, live, 2560, 1440, 64), "the same output keeps the renderer");
        live.colorSpace = srgb;
        Check(!RendererMatchesSwapchain(g_renderer, live, 2560, 1440, 64), "a changed color space alone invalidates the renderer");
        ModContext context{};
        context.Log = [](const char* message) { outputLogs += std::strstr(message, "overlay off: unsupported swapchain output") != nullptr ? 1 : 0; };
        g_modContext = &context;
        Check(Submit(), "overlay work is in flight before the output changes");
        live.colorSpace = 1000104009;
        live.generation = 8;
        Check(!BuildVulkanMinimapRendererLocked(live) && gpu.idle && gpu.destroyedFences == 4 && !gpu.destroyedBeforeIdle &&
            !g_renderer.ready && g_renderer.device == 0 && outputLogs == 1, "an unsupported output tears the old renderer down after an idle wait");
        gpu.idle = false;
        adjusted = {};
        adjusted.waitSemaphoreCount = 7;
        for (int frame = 0; frame < 1000; ++frame)
            ok = ok && !BuildVulkanMinimapRendererLocked(live) && !Submit();
        Check(ok && !gpu.idle && gpu.submissions == 1 && adjusted.waitSemaphoreCount == 7 && outputLogs == 1,
            "then nothing waits, submits or logs again, and the game's presentation wait is unchanged");
        ++live.generation;
        Check(!BuildVulkanMinimapRendererLocked(live) && outputLogs == 2, "the next creation is logged again");
        live.createInfoKnown = false;
        live.format = 0; live.colorSpace = 0; live.generation = 0;
        Check(!BuildVulkanMinimapRendererLocked(live) && !BuildVulkanMinimapRendererLocked(live) && outputLogs == 3 && g_renderer.device == 0,
            "a swapchain without create info is not guessed to be format 37");
        g_modContext = nullptr;

        // Unload must not lose the records: the layer reports each creation only once.
        info.imageColorSpace = hdr10;
        EmbervaleMinimap_OnSwapchain(reinterpret_cast<void*>(1), &info, handle);
        context.Log = [](const char*) {};
        MinimapMod mod;
        mod.Unload(&context);
        Check(TryGetSwapchainSnapshot(0xA00, record) && record.createInfoKnown && record.colorSpace == hdr10,
            "the swapchain records survive an unload");
    }

    // A loot menu that cannot be drawn must not open, because it would take keys unseen. F9 goes
    // through the real window procedure and TrySubmitVulkanMinimap. The window is never shown.
    void CheckMenuOutput()
    {
        constexpr std::uint32_t srgb = 0, hdr10 = 1000104008, dolbyVision = 1000104009;
        WNDCLASSW windowClass{};
        windowClass.lpfnWndProc = DefWindowProcW;
        windowClass.hInstance = GetModuleHandleW(nullptr);
        windowClass.lpszClassName = L"localWindowClass";
        RegisterClassW(&windowClass);
        const HWND window = CreateWindowExW(0, windowClass.lpszClassName, L"", 0, 0, 0, 0, 0, nullptr, nullptr, windowClass.hInstance, nullptr);
        LootMenu::Initialize(nullptr, VK_F9);
        Check(window != nullptr && GameInput::Installed(), "the test window gets the menu's window procedure");
        g_playerPosition = {};
        g_playerPosition.valid = true;

        void* const handle = reinterpret_cast<void*>(0xC00);
        const auto create = [&](std::uint32_t format, std::uint32_t colorSpace)
        {
            VkSwapchainCreateInfoKHR info{};
            info.imageFormat = format;
            info.imageColorSpace = colorSpace;
            info.imageExtent = { 2560, 1440 };
            EmbervaleMinimap_OnSwapchain(reinterpret_cast<void*>(1), &info, handle);
        };
        // A fake renderer that matches the swapchain, so the frame of an open menu builds nothing.
        const auto matchRenderer = [&]
        {
            SwapchainRuntimeInfo record{};
            Check(TryGetSwapchainSnapshot(0xC00, record), "the swapchain is known");
            Setup();
            g_renderer.swapchain = record.handle; g_renderer.swapchainGeneration = record.generation;
            g_renderer.width = record.width; g_renderer.height = record.height;
            g_renderer.format = record.format; g_renderer.colorSpace = record.colorSpace;
            g_lootMenuRendererFailed = false;
        };
        const auto frame = [&](bool f9, uintptr_t swapchain = 0xC00)
        {
            if (f9)
            {
                SendMessageW(window, WM_KEYDOWN, VK_F9, 0x00430001);
                SendMessageW(window, WM_KEYUP, VK_F9, static_cast<LPARAM>(0xC0430001));
            }
            g_playerPosition.lastUpdateTick = GetTickCount();
            TrySubmitVulkanMinimap(reinterpret_cast<void*>(2), present, swapchain, 0, adjusted, &adjustedSemaphore);
            return LootMenu::IsOpen();
        };

        Setup();
        g_renderer = {};
        g_minimapVisible = false;
        create(64, dolbyVision);
        bool open = frame(true);
        open = frame(false) || open;
        Check(!open, "unsupported output: not even the first F9 opens the menu");
        Check(!frame(true, 0xC10), "without a create info, F9 does not open the menu");
        g_minimapVisible = true;
        for (int press = 0; press < 5; ++press)
        {
            open = frame(true) || open;
            open = frame(false) || open;
        }
        Check(!open && !g_renderer.ready, "F9 does not open it after the failed builds either");

        g_minimapVisible = false;
        create(64, hdr10);
        matchRenderer();
        Check(frame(true), "a supported swapchain on the same handle: F9 opens the menu at once, also with the map hidden");
        create(64, dolbyVision);
        g_lootMenuRendererFailed = false;                // set by the fake device; would close the menu too
        Check(!frame(false), "an open menu closes on the first frame of an unsupported swapchain");
        Check(!frame(true), "and F9 does not open it again");
        create(37, srgb);
        matchRenderer();
        open = frame(true);
        Check(open && !frame(true), "SDR output: F9 opens and closes the menu");

        LootMenu::Shutdown();
        DestroyWindow(window);
        UnregisterClassW(windowClass.lpszClassName, windowClass.hInstance);
        g_renderer = {};
        g_playerPosition = {};
        g_minimapVisible = true;
    }
}

int main()
{
    // Same handle and extent do not establish that cached image views are valid.
    Setup();
    SwapchainRuntimeInfo snapshot{};
    snapshot.device = g_renderer.device;
    snapshot.handle = g_renderer.swapchain = 0x900;
    snapshot.width = g_renderer.width = 1920;
    snapshot.height = g_renderer.height = 1080;
    snapshot.format = g_renderer.format = 37;
    snapshot.images = g_renderer.images = { 0x910, 0x911 };
    snapshot.generation = g_renderer.swapchainGeneration = 1;
    Check(BuildVulkanMinimapRendererLocked(snapshot), "unchanged swapchain reuses the renderer");
    snapshot.images[0] = 0x912;
    Check(!RendererMatchesSwapchain(g_renderer, snapshot, 1920, 1080, 37), "changed image handles invalidate same-handle renderer");
    snapshot.images.clear();
    Check(RendererMatchesSwapchain(g_renderer, snapshot, 1920, 1080, 37), "missing image list alone does not rebuild each frame");
    ++snapshot.generation;
    Check(!RendererMatchesSwapchain(g_renderer, snapshot, 1920, 1080, 37), "known recreation invalidates renderer before image list arrives");
    VkSwapchainCreateInfoKHR create{};
    create.imageFormat = 37;
    create.imageExtent = { 1920, 1080 };
    RememberSwapchainCreate(reinterpret_cast<void*>(1), &create, reinterpret_cast<void*>(0x900), VK_SUCCESS);
    SwapchainRuntimeInfo first{}, second{};
    TryGetSwapchainSnapshot(0x900, first);
    RememberSwapchainCreate(reinterpret_cast<void*>(1), &create, reinterpret_cast<void*>(0x900), VK_SUCCESS);
    TryGetSwapchainSnapshot(0x900, second);
    Check(second.generation > first.generation && second.images.empty(), "same-handle creations have distinct generations");

    Check(FrameSlotCount(1) == 4 && FrameSlotCount(2) == 4 && FrameSlotCount(3) == 5 && FrameSlotCount(14) == 16 &&
        FrameSlotCount(16) == 16 && FrameSlotCount(0) == 4, "two more frame slots than images, between 4 and 16");
    Check(NextFrameSlot(0, 4) == 1 && NextFrameSlot(3, 4) == 0 && NextFrameSlot(7, 4) == 0 && NextFrameSlot(0, 1) == 0 &&
        NextFrameSlot(0, 0) == 0, "frame slots are used in turn and never leave the range");
    Check(CountSkips(4, 0, 1000) == 0 && CountSkips(4, 1, 1000) == 0 && CountSkips(4, 2, 1000) == 0 && CountSkips(4, 3, 1000) == 0,
        "two images: overlays that finish up to three frames late cost no minimap frame");
    Check(CountSkips(2, 1, 1000) == 0 && CountSkips(2, 2, 1000) > 0, "one slot per image (before): two frames late skips");
    Check(CountSkips(4, 4, 1000) > 0, "more work in flight than slots is skipped, not queued");

    Setup();
    Check(Submit() && !gpu.invalidSubmit && !gpu.invalidReset && gpu.pending[0], "first frame submits with its completion fence");
    Check(adjusted.waitSemaphoreCount == 1 && adjusted.pWaitSemaphores == &adjustedSemaphore &&
        adjustedSemaphore == reinterpret_cast<void*>(0x400), "successful overlay updates the presentation wait");
    Check(Submit(1) && Submit(0) && gpu.pending[1] && gpu.pending[2] && gpu.submissions == 3 && !gpu.invalidReset && !gpu.invalidSubmit &&
        adjustedSemaphore == reinterpret_cast<void*>(0x400),
        "an image can be drawn again in another slot while its last overlay is still running");
    Check(Submit(1) && gpu.submissions == 4 && g_renderer.nextFrameSlot == 0, "every slot is in flight");
    adjusted = {};
    adjusted.waitSemaphoreCount = 7;
    adjustedSemaphore = nullptr;
    Check(!Submit() && gpu.commandResets == 4 && gpu.fenceResets == 4 && gpu.submissions == 4 && g_renderer.nextFrameSlot == 0 &&
        !gpu.invalidReset && !g_renderer.submissionFailed, "busy GPU skips drawing without resetting or resubmitting pending work");
    Check(adjusted.waitSemaphoreCount == 7 && adjustedSemaphore == nullptr && present.pWaitSemaphores == &gameSemaphore,
        "skipped overlay leaves the game's presentation wait unchanged");
    Complete(2);
    Check(!Submit() && gpu.submissions == 4, "only the oldest slot is ever considered");
    Complete(0);
    Check(Submit() && gpu.submissions == 5 && g_renderer.nextFrameSlot == 1 && !gpu.invalidReset, "a completed slot can be recorded and submitted again");
    for (std::uint32_t frame = 0; frame < 100000; ++frame)
    {
        const std::uint32_t slot = g_renderer.nextFrameSlot;
        if (frame % 3 == 0) Complete(frame % SLOTS);
        if (frame % 5 == 0) Complete(slot);
        const bool expected = gpu.signaled[slot];
        if (Submit(frame % 2) != expected || gpu.invalidReset || gpu.invalidSubmit ||
            g_renderer.nextFrameSlot != (expected ? (slot + 1) % SLOTS : slot))
            Check(false, "delayed completion stress sequence");
    }
    Check(true, "100000 submissions/skips with delayed GPU completion never reset pending work");
    DestroyVulkanMinimapRendererLocked();
    Check(gpu.destroyedFences == 4 && g_renderer.nextFrameSlot == 0 && !gpu.destroyedBeforeIdle && !g_renderer.ready && g_renderer.submissionFences.empty(),
        "teardown waits before destroying fences and clearing state");

    Setup();
    Check(!Submit(2) && gpu.commandResets == 0 && gpu.submissions == 0, "invalid swapchain image is rejected");
    present.waitSemaphoreCount = 0;
    present.pWaitSemaphores = nullptr;
    Check(Submit() && !gpu.invalidSubmit, "presentation without game wait semaphores is supported");

    Setup();
    gpu.statusResult = TEST_ERROR;
    Check(!Submit() && g_renderer.submissionFailed && gpu.commandResets == 0 && gpu.submissions == 0,
        "fence query failure stops drawing before modifying resources");
    gpu.statusResult = VK_SUCCESS;
    Check(!Submit() && gpu.commandResets == 0, "drawing stays stopped after a synchronization failure");
    for (int stage = 0; stage < 3; ++stage)
    {
        Setup();
        if (stage == 0) gpu.commandResetResult = TEST_ERROR;
        if (stage == 1) gpu.beginResult = TEST_ERROR;
        if (stage == 2) gpu.endResult = TEST_ERROR;
        Check(!Submit() && g_renderer.submissionFailed && gpu.fenceResets == 0 && gpu.submissions == 0 &&
            adjusted.waitSemaphoreCount == 7, "recording failure preserves the signaled fence and original presentation");
    }
    Setup();
    gpu.fenceResetResult = TEST_ERROR;
    Check(!Submit() && g_renderer.submissionFailed && gpu.submissions == 0 && adjusted.waitSemaphoreCount == 7,
        "fence reset failure prevents queue submission");
    Setup();
    gpu.submitResult = TEST_ERROR;
    Check(!Submit() && g_renderer.submissionFailed && adjusted.waitSemaphoreCount == 7 && adjustedSemaphore == nullptr,
        "failed submission does not make presentation wait on an unsignaled overlay semaphore");
    gpu.submitResult = VK_SUCCESS;
    Check(!Submit() && gpu.submissions == 1 && gpu.commandResets == 1 && g_renderer.nextFrameSlot == 0,
        "failed submission is not retried with uncertain state");
    Setup();
    gpu.recordFault = true;
    Check(!Submit() && g_renderer.submissionFailed && gpu.faultScopeUnwound &&
        gpu.fenceResets == 0 && gpu.submissions == 0 && adjusted.waitSemaphoreCount == 7,
        "recording access violation unwinds scopes and stops drawing without changing presentation");
    Setup();
    gpu.submitFault = true;
    Check(!Submit() && g_renderer.submissionFailed && gpu.faultScopeUnwound && adjusted.waitSemaphoreCount == 7,
        "submit access violation unwinds scopes and preserves original presentation waits");
    gpu.submitFault = false;
    Check(!Submit() && gpu.submissions == 1, "driver access violation is not retried on the same renderer");
    Setup();
    g_renderer.submissionFences = { 0x300, 0 };
    g_renderer.submissionFailed = true;
    DestroyVulkanMinimapRendererLocked();
    Check(gpu.destroyedFences == 1 && !gpu.destroyedBeforeIdle && !g_renderer.submissionFailed,
        "partial fence allocation cleans up valid handles and clears failure state");

    // Pergament on a fake device: no resolver yields a complete device API, so the GPU
    // renderer is never created and the classic widget keeps drawing in the same pass.
    Setup();
    g_renderer.renderPass = 0x600;
    g_renderer.images = { 0x910, 0x911 };
    g_renderer.width = 1920; g_renderer.height = 1080; g_renderer.format = 37;
    MinimapGpu::DeviceApi fakeApi{};
    Check(!MinimapGpu::LoadDeviceApi(fakeApi, reinterpret_cast<void*>(0x1), nullptr) && !fakeApi.Ready(),
        "Pergament device API refuses a missing resolver");
    Check(!TryCreatePergamentRendererLocked(g_renderer) && !g_renderer.pergament && !g_renderer.pergamentReady,
        "fake device fails the Pergament renderer cleanly");
    Check(Submit() && gpu.submissions == 1 && !g_renderer.submissionFailed, "classic widget still submits after the Pergament failure");

    // map_style on a live swapchain: only the Pergament renderer is swapped, after our own
    // fences. No vkDeviceWaitIdle, and the classic objects and present semaphores stay.
    Setup();
    g_renderer.renderPass = 0x600;
    g_renderer.swapchain = 0x900; g_renderer.swapchainGeneration = 7;
    g_renderer.images = { 0x910, 0x911 };
    g_renderer.width = 1920; g_renderer.height = 1080; g_renderer.format = 37;
    g_renderer.mapStylePergament = true;
    Check(Submit() && gpu.pending[0], "overlay work is in flight before the style change");
    g_renderer.pergament = std::make_unique<MinimapGpu::Renderer>();
    g_renderer.pergamentReady = true;
    g_renderer.fns.waitForFences = [](void*, std::uint32_t count, void* const* fences, std::uint32_t waitAll, std::uint64_t timeout) -> std::int32_t {
        ++gpu.fenceWaits;
        gpu.invalidWait |= count != SLOTS || waitAll != 1 || timeout == 0 ||
            fences[0] != reinterpret_cast<void*>(0x300) || fences[SLOTS - 1] != reinterpret_cast<void*>(0x303);
        if (gpu.waitResult == VK_SUCCESS) CompleteAll();
        return gpu.waitResult;
    };
    SwapchainRuntimeInfo live{};
    live.device = g_renderer.device; live.handle = 0x900; live.generation = 7;
    live.width = 1920; live.height = 1080; live.format = 37; live.images = g_renderer.images;
    g_mapStylePergament = false;
    Check(BuildVulkanMinimapRendererLocked(live) && g_renderer.ready && !g_renderer.pergament && !g_renderer.pergamentReady &&
        !g_renderer.mapStylePergament && gpu.fenceWaits == 1 && !gpu.invalidWait && !gpu.idle && gpu.destroyedFences == 0 &&
        g_renderer.renderCompleteSemaphores.size() == 2 && g_renderer.commandBuffers.size() == SLOTS && g_renderer.nextFrameSlot == 1,
        "map_style=classic drops only the Pergament renderer after waiting on the overlay fences");
    Check(Submit() && gpu.submissions == 2 && !gpu.invalidSubmit, "classic widget submits right after the style change");
    g_mapStylePergament = true;
    Check(BuildVulkanMinimapRendererLocked(live) && g_renderer.ready && g_renderer.mapStylePergament && !g_renderer.pergamentReady &&
        gpu.fenceWaits == 1 && !gpu.idle && gpu.destroyedFences == 0,
        "map_style=pergament creates the GPU renderer without an idle wait (fails cleanly on the fake device)");
    Check(BuildVulkanMinimapRendererLocked(live) && gpu.fenceWaits == 1, "an unchanged style does not wait again");
    g_renderer.pergament = std::make_unique<MinimapGpu::Renderer>();
    g_renderer.pergamentReady = true;
    gpu.waitResult = 2; // VK_TIMEOUT
    g_mapStylePergament = false;
    Check(BuildVulkanMinimapRendererLocked(live) && g_renderer.pergament && !g_renderer.pergamentReady &&
        !g_renderer.mapStylePergament && gpu.fenceWaits == 2 && !gpu.idle,
        "unfinished overlay work keeps the Pergament objects alive and the classic widget draws");
    g_renderer.fns.waitForFences = nullptr;
    g_mapStylePergament = true;
    Check(BuildVulkanMinimapRendererLocked(live) && g_renderer.pergament && !g_renderer.pergamentReady && !gpu.idle,
        "without vkWaitForFences the Pergament objects are never destroyed on the present thread");
    DestroyVulkanMinimapRendererLocked();
    Check(gpu.idle && !g_renderer.pergament, "the full teardown still waits for the device");

    // A renderer that threw while being built never reached a queue: no device-wide wait.
    Setup();
    g_renderer.ready = false;
    HandleMinimapFrameExceptionLocked();
    Check(g_minimapPresentDisabled.load() && !gpu.idle && gpu.destroyedFences == 4 && g_renderer.submissionFences.empty(),
        "build exception tears the renderer down without vkDeviceWaitIdle and disables drawing");
    g_minimapPresentDisabled = false;
    Setup();
    g_renderer.ready = false;
    g_renderer.frameSubmitted = true;
    HandleMinimapFrameExceptionLocked();
    Check(g_minimapPresentDisabled.load() && !gpu.idle && gpu.destroyedFences == 0,
        "submitted objects are left for the unload teardown instead of an idle wait on the present thread");
    g_minimapPresentDisabled = false;
    CheckMenuOutput();
    CheckSwapchainOutput();
    return 0;
}
