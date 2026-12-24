// Include the implementation so these tests exercise the production reader.
#include "../src/dllmain.cpp"
#include <iostream>
#include <limits>
#include <set>

namespace
{
    struct TestTransform
    {
        std::int64_t position[3];
        float quaternion[4];
    } playerTransform, cameraTransform;

    std::array<unsigned char, 0x800> testDescriptor{};
    std::uint32_t localPlayerData[2] = { 0, 9 };
    std::uint32_t entityIds[8] = { 7, 0, 0, 0, 9, 0, 0, 0 };
    int nextCalls = 0;

    void __fastcall TestInit(void* ctx, void* buffer, std::uint32_t)
    {
        auto* record = static_cast<uintptr_t*>(buffer);
        record[0] = reinterpret_cast<uintptr_t>(ctx);
        // Initialization can leave non-null placeholders before the first entity.
        record[2] = 1;
        record[6] = 1;
    }

    bool __fastcall TestNext(void* ctx, void* buffer, std::uint32_t)
    {
        ++nextCalls;
        auto& index = *reinterpret_cast<std::uint32_t*>(static_cast<unsigned char*>(ctx) + 8);
        if (index >= 2)
            return false;
        ++index;
        auto* record = static_cast<uintptr_t*>(buffer);
        record[2] = reinterpret_cast<uintptr_t>(&playerTransform);
        record[3] = reinterpret_cast<uintptr_t>(localPlayerData);
        record[6] = reinterpret_cast<uintptr_t>(&cameraTransform);
        return true;
    }

    void Check(bool ok, const char* description)
    {
        if (!ok)
        {
            std::cerr << "FAIL: " << description << '\n';
            std::exit(1);
        }
        std::cout << "PASS: " << description << '\n';
    }

    // The player types in another window from t = 5 s to 45 s. The pointer vanishes on a key
    // press and returns on a mouse move. World paused: no new position. 60 frames per second.
    int OverlayChanges(bool worldPaused, bool oldRule)
    {
        MinimapFocus::OverlayState state;
        int changes = 0;
        bool before = false;
        for (int i = 0; i < 50 * 60; ++i)
        {
            const double t = i / 60.0;
            const bool focused = t < 5.0 || t >= 45.0;
            const bool cursor = !focused && static_cast<int>((t - 5.0) / 1.7) % 2 == 0;
            const std::uint32_t age = focused || !worldPaused ? 0u : static_cast<std::uint32_t>((t - 5.0) * 1000.0);
            state.nowMs = 0xFFFFE000u + static_cast<std::uint32_t>(t * 1000.0);   // GetTickCount wraps on the way
            const bool draw = MinimapFocus::DecideOverlay(oldRule || focused, cursor, age, state) == MinimapFocus::Overlay::Draw;
            changes += i != 0 && draw != before ? 1 : 0;
            before = draw;
        }
        return changes;
    }

    void CheckOverlayDecision()
    {
        using MinimapFocus::Overlay;
        // The old rule is the rule for the game in front, applied all the time.
        const int oldPaused = OverlayChanges(true, true), oldRunning = OverlayChanges(false, true);
        const int newPaused = OverlayChanges(true, false), newRunning = OverlayChanges(false, false);
        std::cout << "overlay on/off changes | world paused old=" << oldPaused << " new=" << newPaused
            << " | world runs on old=" << oldRunning << " new=" << newRunning << '\n';
        Check(oldPaused == 10 && oldRunning == 24, "the trace shows the blinking of the old rule");
        Check(newPaused == 0 && newRunning == 0, "typing in another window never switches the map");

        MinimapFocus::OverlayState state;
        const auto step = [&](std::uint32_t now, bool focused, bool cursor, std::uint32_t age = 0) {
            state.nowMs = now;
            return MinimapFocus::DecideOverlay(focused, cursor, age, state);
        };
        Check(step(1000, true, false) == Overlay::Draw && step(1016, true, true) == Overlay::Cursor &&
            step(1032, true, false, 15000) == Overlay::Draw && step(1048, true, false, 15001) == Overlay::NoPosition &&
            step(1064, true, false, MinimapFocus::kNoPosition) == Overlay::NoPosition, "in front: pointer and 15 s limit as before");

        state = {};
        Check(step(1000, false, false) == Overlay::Background, "never in front: nothing is drawn");
        step(2000, true, false);
        step(4800, true, true);                                                   // the game's own menu opens
        step(5000, true, true);
        Check(step(5016, false, true) == Overlay::Draw && step(90000, false, false, 85000) == Overlay::Draw,
            "the pointer of the game menu just before the loss does not hide the map");
        state = {};
        step(2000, true, false);
        step(4600, true, true);                                                   // the world map, open for 400 ms
        step(5000, true, true);
        Check(step(5016, false, false) == Overlay::Background && step(6000, false, false) == Overlay::Background,
            "a map hidden in front stays hidden in the background");
        state = {};
        step(2000, true, false);
        step(5000, true, false);
        step(5016, false, true);
        step(9000, true, true);                                                   // back for a moment, menu still open
        Check(step(9100, false, true) == Overlay::Draw, "a short return keeps the held decision");
        Check(step(9200, true, true) == Overlay::Cursor, "in front again the pointer counts at once");
        state = {};
        for (std::uint32_t i = 0; i < 100; ++i)
            step(1000 + i, true, i % 2 != 0);
        Check(state.count == MinimapFocus::OverlayState::kMaxChanges && step(1200, false, true) == Overlay::Draw, "many changes: the history stays bounded");

        for (const bool inFront : { false, true })
        {
            state = {};
            step(2000, true, false);
            step(5000, true, false);
            Check(step(5016, false, true) == Overlay::Draw, "held");
            ++state.epoch;                                                        // session end, world change, renderer teardown
            Check(inFront ? step(5032, true, true) == Overlay::Cursor && step(5048, false, true) == Overlay::Background :
                step(5032, false, false) == Overlay::Background, inFront ? "a new epoch forgets the old decisions in front" : "a new epoch ends the held decision");
        }
    }

    bool testInFront = true, testCursor = false;
    std::set<int> testPressed;                                                    // "pressed since the last call"
    int testKeyReads = 0;

    SHORT WINAPI TestKeyState(int key)
    {
        ++testKeyReads;
        return testPressed.erase(key) != 0 ? 1 : 0;
    }

    void CheckOverlayInTheMod()
    {
        g_desktop.inFront = []() { return testInFront; };
        g_desktop.cursorVisible = []() { return testCursor; };
        g_desktop.keyState = &TestKeyState;
        const auto draws = []() { return DecideMinimapOverlay(testInFront) == MinimapFocus::Overlay::Draw; };
        const auto setPosition = [](DWORD age) {
            std::lock_guard<std::mutex> lock(g_playerPositionMutex);
            g_playerPosition.valid = true;
            g_playerPosition.lastUpdateTick = GetTickCount() - age;
        };
        g_overlayState = {};
        setPosition(WORLD_DATA_STALE_MS - 200);
        Check(draws(), "mod: in front with a position 14.8 s old: drawn");
        testInFront = false;
        testCursor = true;
        Check(draws(), "mod: still drawn after the focus loss, whatever the pointer does");
        Sleep(300);
        CapturedPlayerPosition out{};
        Check(draws() && TryGetPlayerPosition(out) && HasFreshPlayerPosition(), "mod: the position does not grow older in the background");
        MinimapLive::Marker newer{};
        newer.updated = GetTickCount() + 5;
        g_remotePlayers = { newer };
        std::vector<MinimapLive::Marker> players, pings;
        CopyLiveMarkers(players, pings, DisplayTick());
        Check(players.size() == 1, "mod: a player seen after the focus loss is not dropped");
        g_remotePlayers.clear();

        ClearLiveMarkers();
        Check(!draws(), "mod: a session end or world change ends the held map");
        testInFront = true;
        testCursor = false;
        setPosition(0);
        Check(draws(), "mod: in front again");
        testInFront = false;
        Check(draws(), "mod: held again");
        DestroyVulkanMinimapRendererLocked(false);
        Check(!draws(), "mod: a renderer teardown ends the held map");
        testInFront = true;
        draws();

        // Hotkeys: F10, F7, +, - and Num *.
        const auto poll = [](std::initializer_list<int> pressed) {
            testPressed = pressed;
            UpdateMinimapHotkeys();
        };
        g_minimapToggleKey = VK_F10;
        g_caveViewKey = VK_F7;
        g_minimapVisible = true;
        g_minimapZoomStep = 0;
        MinimapCaveMap::SetViewModeForTest(MinimapCaveMap::ViewMode::Auto);
        const auto untouched = []() {
            return g_minimapVisible.load() && g_minimapZoomStep.load() == 0 && MinimapCaveMap::Mode() == MinimapCaveMap::ViewMode::Auto;
        };
        poll({});
        poll({ VK_ADD });
        Check(g_minimapZoomStep.load() == 1, "keys: in front + zooms in");
        poll({ VK_SUBTRACT });
        Check(untouched(), "keys: in front - zooms out");
        testInFront = false;
        testKeyReads = 0;
        for (int i = 0; i < 5; ++i)
            poll({ VK_F10, VK_F7, VK_OEM_PLUS, VK_ADD, VK_OEM_MINUS, VK_MULTIPLY });
        Check(untouched() && testKeyReads == 0, "keys: nothing is read or changed while another window is in front");
        testInFront = true;
        UpdateMinimapHotkeys();                                                   // the bits of the typing are still set
        Check(untouched() && testPressed.empty(), "keys: back in front every old press is thrown away");
        poll({});
        Check(untouched(), "keys: and nothing happens afterwards");
        poll({ VK_F10 });
        Check(!g_minimapVisible.load(), "keys: the next real press counts");
        poll({ VK_MULTIPLY });
        Check(g_minimapVisible.load(), "keys: Num * too");

        const std::uint32_t drawnBefore = g_sessionDrawnFrames.load(), busyBefore = g_sessionBusyFrames.load();
        g_hookTimingEnabled = false;
        CountMapFrame(kMapBusy);
        CountMapFrame(kMapDrawn);
        Check(g_sessionBusyFrames.load() == busyBefore + 1 && g_sessionDrawnFrames.load() == drawnBefore + 1 && g_mapFrames[kMapBusy].load() == 0,
            "busy frames are counted without debug_logging");
    }

    bool PublishTransforms()
    {
        return TryPublishLocalCameraTransform(reinterpret_cast<uintptr_t>(&playerTransform),
            reinterpret_cast<uintptr_t>(&cameraTransform));
    }
}

int main()
{
    CheckOverlayDecision();
    CheckOverlayInTheMod();
    g_playerPosition = {};
    unsigned char image[0x400] = {};
    g_exeBase = reinterpret_cast<uintptr_t>(image);
    g_exeImageSize = sizeof(image);
    const char systemName[] = "player_camera_transform";
    std::memcpy(image + 0x100, systemName, sizeof(systemName));
    uintptr_t descriptor[3] = { g_exeBase + 0x100, sizeof(systemName) - 1, g_exeBase + 0x300 };
    std::memcpy(image + 0x40, descriptor, sizeof(descriptor));
    Check(FindNamedSystemFunctionRva(systemName) == 0x300, "resolve named registry using length excluding NUL");
    Check(FindNamedSystemFunctionRva("player_waypoints_ui") == 0, "reject wrong system name");
    reinterpret_cast<uintptr_t*>(image + 0x40)[2] = g_exeBase + sizeof(image);
    Check(FindNamedSystemFunctionRva(systemName) == 0, "reject a function outside the image");

    g_directCameraTrackingSupported = true;
    g_cameraEntityList = 0x7E0;
    g_iterInit = TestInit;
    g_iterNext = TestNext;
    const auto ids = reinterpret_cast<uintptr_t>(entityIds);
    std::memcpy(testDescriptor.data() + 0x7E0, &ids, sizeof(ids));
    std::uint64_t context[2] = { reinterpret_cast<uintptr_t>(testDescriptor.data()), 0 };
    playerTransform = { { WorldToFixed(3810), WorldToFixed(825), WorldToFixed(1898) }, { 0, 0, 0, 1 } };
    cameraTransform = playerTransform;
    CapturePlayerCameraTransformHook(context, nullptr, nullptr, nullptr);
    Check(g_playerPosition.playerId == 9, "the sample carries the local player's entity id");
    Check(g_playerPosition.valid, "capture through camera hook");
    Check(context[1] == 0, "leave game iterator cursor untouched");
    Check(nextCalls == 2, "advance despite init placeholders and skip remote entity");
    Check(g_playerPosition.channel == 30 && g_playerPosition.x == playerTransform.position[0] &&
        g_playerPosition.hasHeading && std::abs(g_playerPosition.headingRadians) < 0.0001f,
        "publish local transform and heading");

    playerTransform.position[0] = WorldToFixed(3900);
    playerTransform.position[2] = WorldToFixed(1920);
    cameraTransform = playerTransform;
    cameraTransform.position[0] += WorldToFixed(5);
    cameraTransform.quaternion[1] = 0.70710678f;
    cameraTransform.quaternion[3] = 0.70710678f;
    CapturePlayerCameraTransformHook(context, nullptr, nullptr, nullptr);
    Check(g_playerPosition.x == playerTransform.position[0] &&
        g_playerPosition.z == playerTransform.position[2] &&
        std::abs(g_playerPosition.headingRadians - 1.5707963f) < 0.0001f,
        "update player center and camera heading independently");

    // The entity list moves between builds (0x830 on 26430625): the decoded offset decides.
    std::memset(testDescriptor.data() + 0x7E0, 0, sizeof(ids));
    std::memcpy(testDescriptor.data() + 0x600, &ids, sizeof(ids));
    uintptr_t movedRecord[10] = {};
    std::uint32_t verified = 77;
    Check(TryReadLocalCameraRecord(context, movedRecord, &verified) && verified == 0,
        "a stale entity list: the first record is shown but never verified as ours");
    g_cameraEntityList = 0x600;
    verified = 0;
    Check(TryReadLocalCameraRecord(context, movedRecord, &verified) && verified == 9, "the decoded entity list verifies our record");
    localPlayerData[1] = 55;
    verified = 77;
    Check(TryReadLocalCameraRecord(context, movedRecord, &verified) && verified == 0, "only other players in the list: not verified");
    localPlayerData[1] = 9;
    g_cameraEntityList = 0;
    verified = 77;
    Check(TryReadLocalCameraRecord(context, movedRecord, &verified) && verified == 0, "unknown entity list: never verified");
    CapturePlayerCameraTransformHook(context, nullptr, nullptr, nullptr);
    Check(g_playerPosition.valid && g_playerPosition.playerId == 0, "an unverified sample has no player id");
    g_cameraEntityList = 0x600;

    const auto good = g_playerPosition;
    auto stale = good;
    stale.x = WorldToFixed(100);
    stale.channel = 5;
    stale.hasHeading = false;
    PublishPlayerPosition(stale);
    stale.channel = 24;
    stale.hasHeading = true;
    PublishPlayerPosition(stale);
    Check(g_playerPosition.x == good.x && g_playerPosition.headingRadians == good.headingRadians,
        "prevent static anchor and render camera from overriding local player");

    cameraTransform.quaternion[1] = std::numeric_limits<float>::quiet_NaN();
    Check(!PublishTransforms(), "reject non-finite rotation");
    cameraTransform.quaternion[1] = 0;
    cameraTransform.quaternion[3] = 0;
    Check(!PublishTransforms(), "reject zero quaternion");
    cameraTransform.quaternion[3] = 1;
    playerTransform.position[0] = WorldToFixed(50000);
    Check(!PublishTransforms(), "reject off-map position");
    playerTransform.position[0] = WorldToFixed(3900);
    cameraTransform.position[0] = WorldToFixed(4500);
    Check(!PublishTransforms(), "reject unrelated camera far from player");
    Check(!TryPublishLocalCameraTransform(0, reinterpret_cast<uintptr_t>(&cameraTransform)),
        "reject unreadable transform");

    uintptr_t record[10] = {};
    Check(!TryReadLocalCameraRecord(nullptr, record), "reject absent iterator context");
    g_iterNext = nullptr;
    Check(!TryReadLocalCameraRecord(context, record), "reject unavailable iterator function");
    g_directCameraTrackingSupported = false;
    PublishPlayerPosition(stale);
    Check(g_playerPosition.x == stale.x && g_playerPosition.channel == stale.channel,
        "retain legacy position publishing when named camera tracking is unavailable");

    // The camera hook can stamp a sample just after the present thread read the clock.
    CapturedPlayerPosition out{};
    g_playerPosition.lastUpdateTick = GetTickCount() + 1000;
    Check(HasFreshPlayerPosition() && TryGetPlayerPosition(out), "a sample newer than the clock is fresh");
    g_playerPosition.lastUpdateTick = GetTickCount() - WORLD_DATA_STALE_MS - 1000;
    Check(!HasFreshPlayerPosition() && !TryGetPlayerPosition(out), "an old sample is stale");
    Check(TickAgeMs(5, 0xFFFFFFF0u) == 21 && TickAgeMs(0xFFFFFFF0u, 5) == 0, "the age survives the clock wrap");
    return 0;
}
