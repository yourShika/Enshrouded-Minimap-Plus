// CPU tests for the loot menu (docs/loot-menu.md 4.6): key filter (swallow policy, edges,
// auto-repeat, raw input), menu state machine against an in-memory shared block (toggle
// requests, locked rows, pending state, heartbeat, validation), layout, labels (GDI bake,
// glyph check, sizes) and key-name parsing. No game, no GPU, no window subclassing.
//
// Build (developer prompt, repo root):
//   cl /nologo /O2 /EHsc /W4 /std:c++17 /I src /I include tests\loot_menu_test.cpp src\rework\loot_menu.cpp
//      src\rework\menu_labels.cpp src\rework\game_input.cpp user32.lib gdi32.lib
//      /Fe:build\tests\loot_menu_test.exe
// The toggle stress test needs the loot mod's own publish code (src\loot\loot_settings.cpp of the
// Enshrouded-Loot-Magnet repository): add /DLOOT_MENU_TEST_WITH_LOOT_SETTINGS, /I <that repo>\src
// and <that repo>\src\loot\loot_settings.cpp to the command line. Without it that test is skipped.
// Run: build\tests\loot_menu_test.exe (exit code 0 = pass).

#include "pch.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <thread>

#include "embervale_loot_shared.h"
#ifdef LOOT_MENU_TEST_WITH_LOOT_SETTINGS
#include "loot/loot_settings.h"
#endif
#include "rework/game_input.h"
#include "rework/loot_menu.h"
#include "rework/menu_labels.h"

namespace
{
    int g_failures = 0;
    int g_checks = 0;

    void Check(bool condition, const char* what)
    {
        ++g_checks;
        if (!condition)
        {
            ++g_failures;
            std::printf("  [FAIL] %s\n", what);
        }
    }

    // lParam for WM_KEYDOWN/WM_KEYUP/WM_CHAR: scan code in bits 16-23, repeat flag bit 30.
    LPARAM KeyParam(std::uint32_t scan, bool repeat = false, bool extended = false)
    {
        return static_cast<LPARAM>((scan & 0xFF) << 16) | (extended ? (1 << 24) : 0) | (repeat ? (1 << 30) : 0) | 1;
    }

    constexpr std::uint32_t kScanSpace = 0x39, kScanW = 0x11, kScanEsc = 0x01, kScanF9 = 0x43, kScanUp = 0x48, kScan1 = 0x02, kScanEnter = 0x1C;

    void TestKeyFilter()
    {
        std::printf("key filter\n");
        using GameInput::KeyFilter;
        KeyFilter f;
        f.SetOpenKey(VK_F9);

        // Closed: only the open key is taken.
        GameInput::FilterResult r = f.OnKeyDown('W', KeyParam(kScanW), false);
        Check(!r.swallow && r.edgeVk == 0, "closed: W passes, no edge");
        Check(!f.OnKeyUp('W', KeyParam(kScanW)), "closed: W up passes");
        r = f.OnKeyDown(VK_SPACE, KeyParam(kScanSpace), false);
        Check(!r.swallow, "closed: Space passes");
        Check(!f.OnChar(KeyParam(kScanSpace)), "closed: Space char passes");
        Check(!f.OnKeyUp(VK_SPACE, KeyParam(kScanSpace)), "closed: Space up passes");
        r = f.OnKeyDown(VK_F9, KeyParam(kScanF9), false);
        Check(r.swallow && r.edgeVk == VK_F9, "closed: F9 swallowed with an edge");
        r = f.OnKeyDown(VK_F9, KeyParam(kScanF9, true), false);
        Check(r.swallow && r.edgeVk == 0, "F9 auto-repeat swallowed without an edge");
        Check(f.OnKeyUp(VK_F9, KeyParam(kScanF9)), "F9 up swallowed (its down was)");

        // Open: menu keys swallowed, WASD always passes.
        r = f.OnKeyDown(VK_UP, KeyParam(kScanUp, false, true), true);
        Check(r.swallow && r.edgeVk == VK_UP, "open: Up swallowed with an edge");
        r = f.OnKeyDown(VK_UP, KeyParam(kScanUp, true, true), true);
        Check(r.swallow && r.edgeVk == VK_UP, "open: Up auto-repeat gives edges");
        Check(f.OnKeyUp(VK_UP, KeyParam(kScanUp, false, true)), "open: Up up swallowed");
        r = f.OnKeyDown(VK_SPACE, KeyParam(kScanSpace), true);
        Check(r.swallow && r.edgeVk == VK_SPACE, "open: Space swallowed with an edge");
        Check(f.OnChar(KeyParam(kScanSpace)), "open: the Space WM_CHAR is swallowed too");
        r = f.OnKeyDown(VK_SPACE, KeyParam(kScanSpace, true), true);
        Check(r.swallow && r.edgeVk == 0, "open: Space auto-repeat gives no edge");
        Check(f.OnKeyUp(VK_SPACE, KeyParam(kScanSpace)), "open: Space up swallowed");
        r = f.OnKeyDown('W', KeyParam(kScanW), true);
        Check(!r.swallow && r.edgeVk == 0, "open: W passes (walking stays possible)");
        Check(!f.OnChar(KeyParam(kScanW)), "open: W char passes");
        Check(!f.OnKeyUp('W', KeyParam(kScanW)), "open: W up passes");
        for (std::uint32_t vk : { static_cast<std::uint32_t>(VK_ESCAPE), static_cast<std::uint32_t>(VK_RETURN), static_cast<std::uint32_t>('1'),
                 static_cast<std::uint32_t>('4'), static_cast<std::uint32_t>(VK_NUMPAD8), static_cast<std::uint32_t>(VK_NUMPAD2),
                 static_cast<std::uint32_t>(VK_NUMPAD5), static_cast<std::uint32_t>(VK_F9) })
            Check(GameInput::IsMenuKey(vk, VK_F9), "menu key set");
        for (std::uint32_t vk : { static_cast<std::uint32_t>('W'), static_cast<std::uint32_t>('5'), static_cast<std::uint32_t>(VK_NUMPAD1),
                 static_cast<std::uint32_t>(VK_NUMPAD3), static_cast<std::uint32_t>(VK_TAB), static_cast<std::uint32_t>(VK_F10) })
            Check(!GameInput::IsMenuKey(vk, VK_F9), "not a menu key");
        Check(GameInput::IsRepeatKey(VK_DOWN) && GameInput::IsRepeatKey(VK_NUMPAD2) && !GameInput::IsRepeatKey(VK_SPACE) && !GameInput::IsRepeatKey('1'),
            "auto-repeat only for Up/Down and Numpad 8/2");

        // A key held before the menu opened stays with the game (no stuck key).
        f.Clear();
        r = f.OnKeyDown(VK_SPACE, KeyParam(kScanSpace), false);
        Check(!r.swallow, "held Space: first down went to the game");
        r = f.OnKeyDown(VK_SPACE, KeyParam(kScanSpace, true), true);
        Check(!r.swallow && r.edgeVk == 0, "held Space: repeats after opening still go to the game");
        Check(!f.OnRawKey(VK_SPACE, false, true), "held Space: raw repeats go to the game");
        Check(!f.OnKeyUp(VK_SPACE, KeyParam(kScanSpace)), "held Space: its up goes to the game");
        Check(!f.OnRawKey(VK_SPACE, true, true), "held Space: raw up goes to the game");

        // A key swallowed while open keeps being swallowed after closing until its up.
        r = f.OnKeyDown(VK_ESCAPE, KeyParam(kScanEsc), true);
        Check(r.swallow && r.edgeVk == VK_ESCAPE, "open: Esc swallowed with an edge");
        r = f.OnKeyDown(VK_ESCAPE, KeyParam(kScanEsc, true), false);
        Check(r.swallow && r.edgeVk == 0, "closed meanwhile: Esc repeat still swallowed, no edge");
        Check(f.OnKeyUp(VK_ESCAPE, KeyParam(kScanEsc)), "closed meanwhile: Esc up swallowed");
        Check(!f.OnKeyUp(VK_ESCAPE, KeyParam(kScanEsc)), "a second Esc up passes");

        // Enter: the chat must not open while the menu is open.
        r = f.OnKeyDown(VK_RETURN, KeyParam(kScanEnter), true);
        Check(r.swallow, "open: Enter swallowed");
        Check(f.OnChar(KeyParam(kScanEnter)), "open: Enter char swallowed");
        Check(f.OnKeyUp(VK_RETURN, KeyParam(kScanEnter)), "open: Enter up swallowed");
        // A later unswallowed key with the same char path is not affected.
        r = f.OnKeyDown('1', KeyParam(kScan1), false);
        Check(!r.swallow && !f.OnChar(KeyParam(kScan1)), "closed: digit and its char pass");
        f.OnKeyUp('1', KeyParam(kScan1));

        // Raw input.
        f.Clear();
        Check(f.OnRawKey(VK_SPACE, false, true), "raw: Space down swallowed while open");
        Check(f.RawHeldAny(), "raw: held state tracked");
        Check(f.OnRawKey(VK_SPACE, false, true), "raw: typematic repeat swallowed");
        Check(f.OnRawKey(VK_SPACE, true, false), "raw: its up swallowed even after closing");
        Check(!f.RawHeldAny(), "raw: nothing held afterwards");
        Check(!f.OnRawKey(VK_SPACE, true, true), "raw: an up without a swallowed down passes");
        Check(!f.OnRawKey('W', false, true), "raw: W passes while open");
        Check(!f.OnRawKey(VK_SPACE, false, false), "raw: Space passes while closed");
        Check(f.OnRawKey(VK_F9, false, false), "raw: the open key is taken while closed");
        Check(f.OnRawKey(VK_F9, true, true), "raw: and its up");
        Check(!f.OnRawKey(255, false, true), "raw: fake key 255 passes");

        // Focus loss forgets held keys.
        f.OnKeyDown(VK_DOWN, KeyParam(0x50, false, true), true);
        f.OnRawKey(VK_DOWN, false, true);
        f.Clear();
        Check(!f.OnKeyUp(VK_DOWN, KeyParam(0x50, false, true)) && !f.RawHeldAny(), "Clear: no held key remains");

        // Configured open key.
        f.SetOpenKey(VK_F7);
        r = f.OnKeyDown(VK_F9, KeyParam(kScanF9), false);
        Check(!r.swallow, "open key F7: F9 passes while closed");
        r = f.OnKeyDown(VK_F7, KeyParam(0x41), false);
        Check(r.swallow && r.edgeVk == VK_F7, "open key F7: F7 swallowed with an edge");
        f.OnKeyUp(VK_F7, KeyParam(0x41));
    }

    struct alignas(64) SharedBlock
    {
        EmbervaleLoot::LootShared s;
    };

    void InitShared(EmbervaleLoot::LootShared& s, std::uint32_t now)
    {
        std::memset(&s, 0, sizeof(s));
        s.magic = EmbervaleLoot::kMagic;
        s.layout = EmbervaleLoot::kLayout;
        s.size = static_cast<LONG>(sizeof(EmbervaleLoot::LootShared));
        s.lootHeartbeat = static_cast<LONG>(now);
        s.enabledMask = 0x6;
        s.availableMask = 0xF;
        s.effectiveMask = 0x6;
        s.mode = EmbervaleLoot::kModeSolo;
    }

    void Edge(std::uint64_t (&e)[4], std::uint32_t vk)
    {
        for (auto& x : e)
            x = 0;
        GameInput::EdgeSet(e, vk);
    }

    // The loot mod's worker side of the toggle protocol (docs/loot-menu.md 1.4).
    void WorkerAck(EmbervaleLoot::LootShared& s)
    {
        for (int r = 0; r < EmbervaleLoot::kRowCount; ++r)
        {
            const std::uint32_t delta = static_cast<std::uint32_t>(s.toggleRequests[r] - s.ackedRequests[r]);
            if (delta >= 1 && delta <= 16 && (delta & 1) &&
                EmbervaleLoot::ReasonAllowsEdit(EmbervaleLoot::RowReason(s.reasons, r)))
                s.enabledMask ^= (1 << r);
            s.ackedRequests[r] = s.toggleRequests[r];
        }
        ++s.stateSeq;
    }

    void TestMenuCore()
    {
        std::printf("menu state machine\n");
        using LootMenu::MenuCore;
        SharedBlock block;
        EmbervaleLoot::LootShared& s = block.s;
        std::uint32_t now = 50000;
        InitShared(s, now);
        MenuCore m;
        std::uint64_t e[4];

        // Opening.
        Edge(e, VK_F9);
        m.HandleEdges(e, VK_F9, now, false, &s);
        Check(!m.IsOpen(), "F9 does not open while a cursor UI is up / no player");
        m.HandleEdges(e, VK_F9, now, true, &s);
        Check(m.IsOpen(), "F9 opens");
        m.ReadShared(&s, now);
        Check(!m.LootMissing(now), "fresh heartbeat: loot mod present");
        Check(m.ModeLabel(now) == MenuLabels::kModeSolo, "mode line Solo");

        // Selection wraps; Numpad 2 is "down", not a row toggle.
        Check(m.Selected() == 0, "row 1 selected first");
        Edge(e, VK_UP);
        m.HandleEdges(e, VK_F9, now, true, &s);
        Check(m.Selected() == 3, "Up wraps to row 4");
        Edge(e, VK_NUMPAD2);
        m.HandleEdges(e, VK_F9, now, true, &s);
        Check(m.Selected() == 0 && s.toggleRequests[1] == 0, "Numpad 2 moves down and toggles nothing");
        Edge(e, VK_DOWN);
        m.HandleEdges(e, VK_F9, now, true, &s);
        Check(m.Selected() == 1, "Down selects row 2");

        // Space toggles the selected row: one request, pending display, then the ack.
        LootMenu::RowView v = m.Row(1, now);
        Check(!v.locked && v.on && v.stateLabel == MenuLabels::kStateOn, "row 2 on by default");
        Edge(e, VK_SPACE);
        m.HandleEdges(e, VK_F9, now, true, &s);
        Check(s.toggleRequests[1] == 1, "Space sent one toggle request for row 2");
        v = m.Row(1, now + 10);
        Check(v.pending && !v.on && v.stateLabel == MenuLabels::kStateOff, "pending: row 2 shows the flipped state");
        m.ReadShared(&s, now + 50);
        Check(m.Row(1, now + 60).pending, "still pending before the ack");
        WorkerAck(s);
        m.ReadShared(&s, now + 100);
        v = m.Row(1, now + 100);
        Check(!v.pending && !v.on && ((s.enabledMask >> 1) & 1) == 0, "after the ack: row 2 off from the shared state");

        // Knob slides over 120 ms after a change.
        m.Tick(now + 100, false, true, false);
        const float k0 = m.Row(1, now + 100).knob;
        m.Tick(now + 160, false, true, false);
        const float k1 = m.Row(1, now + 160).knob;
        const float k2 = m.Row(1, now + 400).knob;
        Check(k2 <= 0.001f && k1 <= k0 + 1e-6f, "knob slides to the left and stops");

        // Pending times out after 1.5 s without an ack.
        now += 1000;
        Edge(e, '1');
        m.HandleEdges(e, VK_F9, now, true, &s);
        Check(s.toggleRequests[0] == 1, "key 1 toggles row 1 directly");
        Check(m.Row(0, now + 100).on, "row 1 shows on while pending");
        Check(m.Row(1, now + 100).stateLabel == MenuLabels::kStateIncluded, "row 2 shows 'inbegriffen' while row 1 is on");
        Check(!m.Row(0, now + 1600).on, "no ack within 1.5 s: back to the shared state");
        WorkerAck(s);
        m.ReadShared(&s, now + 1700);
        m.Tick(now + 1700, false, true, false);
        Check(m.Row(0, now + 1700).on, "late ack: row 1 on from the shared state");
        Check(m.Row(1, now + 1700).stateLabel == MenuLabels::kStateIncluded, "row 2 'inbegriffen' from the shared state");

        // Two presses before an ack: two requests, display back to the original.
        now += 2000;
        s.lootHeartbeat = static_cast<LONG>(now);
        m.ReadShared(&s, now);
        Edge(e, '3');
        m.HandleEdges(e, VK_F9, now, true, &s);
        m.HandleEdges(e, VK_F9, now + 20, true, &s);
        Check(s.toggleRequests[2] == 2 && m.Row(2, now + 30).on, "double press: 2 requests, row 3 shows on again");
        WorkerAck(s);
        m.ReadShared(&s, now + 50);
        Check(((s.enabledMask >> 2) & 1) == 1 && m.Row(2, now + 60).on, "even delta: row 3 unchanged");

        // Locked rows: selectable, not toggleable, flash.
        s.reasons = EmbervaleLoot::kReasonUnsafe << 12;
        s.availableMask = 0x7;
        m.ReadShared(&s, now + 100);
        v = m.Row(3, now + 100);
        Check(v.locked && v.reasonLabel == MenuLabels::kStateUnsafe && v.showPill, "row 4 locked: 'Nicht sicher - deaktiviert'");
        const LONG before = s.toggleRequests[3];
        Edge(e, '4');
        m.HandleEdges(e, VK_F9, now + 100, true, &s);
        Check(s.toggleRequests[3] == before, "locked row sends no request");
        Check(m.Row(3, now + 200).flash && !m.Row(3, now + 500).flash, "locked row flashes for 300 ms");
        s.reasons = 0;
        s.availableMask = 0x7;                           // not available, no reason: still arming
        m.ReadShared(&s, now + 600);
        Check(!m.Row(3, now + 600).locked && m.Row(3, now + 600).reasonLabel == MenuLabels::kStateStarting,
            "unavailable without reason: can be switched, with the starting hint");
        // G4: only hard failures lock a row. Every other reason is a hint and the choice is saved.
        const struct { LONG reason; std::uint16_t label; bool locked; } reasons[] = {
            { EmbervaleLoot::kReasonClient, MenuLabels::kStateClient, false }, { EmbervaleLoot::kReasonSiteFailed, MenuLabels::kStateError, true },
            { EmbervaleLoot::kReasonConflict, MenuLabels::kStateConflict, true }, { EmbervaleLoot::kReasonStarting, MenuLabels::kStateStarting, false },
            { EmbervaleLoot::kReasonUnsafe, MenuLabels::kStateUnsafe, true }, { EmbervaleLoot::kReasonNoLocalPlayer, MenuLabels::kStateNoPlayer, false },
            { EmbervaleLoot::kReasonWaiting, MenuLabels::kStateWaiting, false },
            { EmbervaleLoot::kReasonRestart, MenuLabels::kStateRestart, false } };
        static_assert(sizeof(reasons) / sizeof(reasons[0]) == EmbervaleLoot::kReasonLast, "every reason but kReasonOk is listed");
        now += 100000;
        for (const auto& rr : reasons)
        {
            now += 5000;
            s.lootHeartbeat = static_cast<LONG>(now);
            s.reasons = rr.reason * 0x1111;
            s.availableMask = rr.reason == EmbervaleLoot::kReasonWaiting ? 0xF : 0;
            s.effectiveMask = 0;
            m.ReadShared(&s, now);
            bool all = true;
            for (int r = 0; r < 4; ++r)
            {
                const LootMenu::RowView row = m.Row(r, now);
                all &= row.locked == rr.locked && row.reasonLabel == rr.label && row.showPill && row.on == (((s.enabledMask >> r) & 1) != 0);
            }
            Check(all, "reason code: its German text, the saved state, locked only for hard failures (every row)");
            const LONG mask = s.enabledMask;
            LONG requests[4];
            for (int r = 0; r < 4; ++r)
                requests[r] = s.toggleRequests[r];
            bool sent = true;
            for (int r = 0; r < 4; ++r)
            {
                const bool wasOn = m.Row(r, now).on;
                const bool accepted = m.Toggle(r, now, &s);
                sent &= accepted == !rr.locked && s.toggleRequests[r] == requests[r] + (accepted ? 1 : 0) &&
                    m.Row(r, now).on == (accepted ? !wasOn : wasOn);
            }
            Check(sent, "every row: one request when it may change, none when locked");
            WorkerAck(s);
            m.ReadShared(&s, now + 100);
            bool kept = s.enabledMask == (rr.locked ? mask : (mask ^ 0xF));
            for (int r = 0; r < 4; ++r)
                kept &= !m.Row(r, now + 100).pending && m.Row(r, now + 100).on == (((s.enabledMask >> r) & 1) != 0) &&
                    m.Row(r, now + 100).reasonLabel == rr.label;
            Check(kept && s.effectiveMask == 0, "after the ack: the choice is saved, the hint stays, nothing became effective");
            s.enabledMask = mask;
        }
        now += 1000;
        s.lootHeartbeat = static_cast<LONG>(now);
        m.Tick(now, false, true, false);
        s.enabledMask = 0x7;
        s.reasons = EmbervaleLoot::kReasonClient * 0x1111;
        s.availableMask = 0;
        m.ReadShared(&s, now);
        Check(m.Row(1, now).stateLabel == MenuLabels::kStateIncluded, "row 2 stays 'inbegriffen' while row 1 is on, also without effect");
        s.reasons = 0;
        s.availableMask = 0xF;
        s.mode = EmbervaleLoot::kModeClient;
        m.ReadShared(&s, now + 800);
        Check(m.ModeLabel(now + 800) == MenuLabels::kModeClient, "mode line Gast");
        s.mode = EmbervaleLoot::kModeHost;
        m.ReadShared(&s, now + 800);
        Check(m.ModeLabel(now + 800) == MenuLabels::kModeHost, "mode line Host");

        // Validation: garbage blocks read as "not loaded"; extra mask bits are ignored.
        s.reasons = EmbervaleLoot::kReasonLast + 1;      // does not exist
        m.ReadShared(&s, now + 900);
        Check(m.LootMissing(now + 900) && m.Row(0, now + 900).reasonLabel == MenuLabels::kStateMissing, "unknown reason: block rejected");
        s.reasons = 0;
        s.layout = EmbervaleLoot::kLayout - 1;
        m.ReadShared(&s, now + 900);
        Check(m.LootMissing(now + 900), "a block of the previous layout: block rejected");
        s.layout = EmbervaleLoot::kLayout;
        s.reasons = 0x10000;
        m.ReadShared(&s, now + 900);
        Check(m.LootMissing(now + 900), "reason bits above row 4: block rejected");
        s.reasons = 0;
        s.mode = 9;
        m.ReadShared(&s, now + 900);
        Check(m.LootMissing(now + 900), "mode > 3: block rejected");
        s.mode = EmbervaleLoot::kModeSolo;
        s.enabledMask = static_cast<LONG>(0xFFFFFFF0u);
        m.ReadShared(&s, now + 900);
        Check(!m.LootMissing(now + 900) && !m.Row(0, now + 900).on, "enabledMask high bits ignored");
        s.enabledMask = 0x6;
        s.magic = 0;
        m.ReadShared(&s, now + 900);
        Check(m.LootMissing(now + 900), "bad magic: not loaded");
        const LONG reqBefore = s.toggleRequests[0];
        Edge(e, '1');
        m.HandleEdges(e, VK_F9, now + 900, true, &s);
        Check(s.toggleRequests[0] == reqBefore, "no requests while the loot mod is not loaded");
        s.magic = EmbervaleLoot::kMagic;

        // Heartbeat timeout 3 s.
        s.lootHeartbeat = static_cast<LONG>(now + 1000);
        m.ReadShared(&s, now + 1000);
        Check(!m.LootMissing(now + 3900), "heartbeat 2.9 s old: present");
        Check(m.LootMissing(now + 4100), "heartbeat 3.1 s old: 'Beute-Mod nicht geladen'");
        Check(!m.Row(0, now + 4100).showPill, "not loaded: no pill");
        m.ReadShared(nullptr, now + 4200);
        Check(m.LootMissing(now + 4200), "no block: not loaded");

        // Shared read throttle (<= 10 Hz).
        m.ReadShared(&s, now + 5000);
        Check(!m.NeedsSharedRead(now + 5050) && m.NeedsSharedRead(now + 5100), "shared block read at most every 100 ms");

        // Auto-close.
        Check(m.IsOpen(), "still open");
        m.Tick(now + 5200, true, true, false);
        Check(!m.IsOpen(), "cursor visible closes the menu");
        m.Open(now + 5300);
        m.Tick(now + 5300, false, false, false);
        Check(!m.IsOpen(), "no player position closes the menu");
        m.Open(now + 5400);
        m.Tick(now + 5400, false, true, true);
        Check(!m.IsOpen(), "focus loss closes the menu");
        m.Open(now + 5500);
        Edge(e, VK_ESCAPE);
        m.HandleEdges(e, VK_F9, now + 5500, true, &s);
        Check(!m.IsOpen(), "Esc closes");
        Edge(e, VK_F9);
        m.HandleEdges(e, VK_F9, now + 5600, true, &s);
        m.HandleEdges(e, VK_F9, now + 5700, true, &s);
        Check(!m.IsOpen(), "F9 closes again");
        Check(m.Selected() == 1, "selection kept across openings");
        // Keys while closed do nothing.
        const LONG r2 = s.toggleRequests[1];
        Edge(e, VK_SPACE);
        m.HandleEdges(e, VK_F9, now + 5800, true, &s);
        Check(s.toggleRequests[1] == r2, "Space while closed sends nothing");
    }

#ifdef LOOT_MENU_TEST_WITH_LOOT_SETTINGS
    // F-ack-before-enabled: the loot mod's worker on a second thread answers every toggle with
    // its real publish (LootSettings::PublishState: masks, then acks, then stateSeq) while the menu
    // reads as fast as it can. Once the ack arrives the row must show the new state, never the old
    // one for a frame. legacyOrder publishes the acks first (the round-1 order) for comparison.
    int ToggleStress(int presses, bool legacyOrder)
    {
        using LootMenu::MenuCore;
        static SharedBlock block;
        EmbervaleLoot::LootShared& s = block.s;
        const std::uint32_t now = 90000;
        InitShared(s, now);
        s.enabledMask = 0;
        s.effectiveMask = 0;
        MenuCore m;
        m.Open(now);
        m.ReadShared(&s, now);
        std::atomic<bool> stop{ false };
        std::thread worker([&] {
            LONG acks[EmbervaleLoot::kRowCount] = {};
            std::uint32_t enabled = 0;
            while (!stop.load(std::memory_order_relaxed))
            {
                LONG requests[EmbervaleLoot::kRowCount];
                for (int r = 0; r < EmbervaleLoot::kRowCount; ++r)
                    requests[r] = s.toggleRequests[r];
                const LootSettings::ToggleOutcome out = LootSettings::ApplyToggleRequests(enabled, 0xF, requests, acks);
                if (!out.anyAck)
                {
                    YieldProcessor();
                    continue;
                }
                enabled = out.enabled;
                if (legacyOrder)
                {
                    for (int r = 0; r < EmbervaleLoot::kRowCount; ++r)
                        InterlockedExchange(&s.ackedRequests[r], acks[r]);
                    InterlockedIncrement(&s.stateSeq);
                    for (int spin = 0; spin < 64; ++spin)
                        YieldProcessor();            // the rest of the round-1 worker tick
                    InterlockedExchange(&s.enabledMask, static_cast<LONG>(enabled));
                    InterlockedExchange(&s.effectiveMask, static_cast<LONG>(enabled));
                    InterlockedIncrement(&s.stateSeq);
                }
                else
                {
                    LootSettings::PublishedState state;
                    state.enabled = static_cast<LONG>(enabled);
                    state.available = 0xF;
                    state.effective = static_cast<LONG>(enabled);
                    state.reasons = 0;
                    state.mode = EmbervaleLoot::kModeSolo;
                    LootSettings::PublishState(&s, state, acks);
                }
            }
        });
        int wrong = 0;
        std::uint64_t e[4];
        for (int i = 0; i < presses; ++i)
        {
            const bool intended = !m.Row(0, now).on;
            Edge(e, '1');
            m.HandleEdges(e, VK_F9, now, true, &s);
            for (;;)
            {
                m.ReadShared(&s, now);
                const LootMenu::RowView v = m.Row(0, now);
                if (v.on != intended)
                {
                    ++wrong;
                    break;
                }
                if (!v.pending)
                    break;
            }
            // Let a legacy publish finish before the next press.
            while (static_cast<std::uint32_t>(s.enabledMask & 1) != (intended ? 1u : 0u))
                YieldProcessor();
            m.ReadShared(&s, now);
        }
        stop.store(true);
        worker.join();
        return wrong;
    }

    void TestToggleStress()
    {
        std::printf("toggle publish order\n");
        const int wrong = ToggleStress(20000, false);
        Check(wrong == 0, "masks before acks: the row never shows the old state after the ack (20000 presses)");
        const int legacy = ToggleStress(2000, true);
        std::printf("  info: acks-before-masks order showed the old state on %d of 2000 presses\n", legacy);
    }
#else
    void TestToggleStress()
    {
        std::printf("toggle publish order: SKIP (built without LOOT_MENU_TEST_WITH_LOOT_SETTINGS)\n");
    }
#endif

    void TestLayout()
    {
        std::printf("layout\n");
        using namespace LootMenu;
        MenuViewport vp;
        vp.width = 1920;
        vp.height = 1080;
        float s = 0, x0 = 0, y0 = 0, x1 = 0, y1 = 0;
        PanelPlacement(vp, s, x0, y0, x1, y1);
        Check(std::fabs(s - 1.0f) < 1e-6f && x1 - x0 == 560.0f && y1 - y0 == 330.0f, "1080p: 560 x 330");
        Check(x1 == 1920.0f - 32.0f && y0 == 375.0f, "right side, 32 px margin, vertically centred");
        vp.width = 2560;
        vp.height = 1440;
        PanelPlacement(vp, s, x0, y0, x1, y1);
        Check(x1 - x0 == 747.0f && y1 - y0 == 440.0f, "1440p: 747 x 440");
        vp.width = 3840;
        vp.height = 2160;
        PanelPlacement(vp, s, x0, y0, x1, y1);
        Check(x1 - x0 == 1120.0f && y1 - y0 == 660.0f, "2160p: 1120 x 660");

        // A big minimap in the middle of the right side: bottom-* moves the panel above it,
        // top-* below it.
        vp.width = 1920;
        vp.height = 1080;
        vp.minimapVisible = true;
        vp.mapX0 = 1500; vp.mapX1 = 1900; vp.mapY0 = 600; vp.mapY1 = 1000;
        vp.placeBottom = true;
        PanelPlacement(vp, s, x0, y0, x1, y1);
        Check(y1 <= 600.0f - 16.0f + 0.5f && y0 >= 32.0f, "bottom minimap: panel 16 px above it");
        vp.mapY0 = 80; vp.mapY1 = 480;
        vp.placeBottom = false;
        PanelPlacement(vp, s, x0, y0, x1, y1);
        Check(y0 >= 480.0f + 16.0f - 0.5f && y1 <= 1080.0f - 32.0f, "top minimap: panel 16 px below it");
        vp.mapY0 = 40; vp.mapY1 = 1040;                  // no room above or below: other side
        PanelPlacement(vp, s, x0, y0, x1, y1);
        Check(x0 == 32.0f, "no room on the minimap side: panel moves to the other side");
        vp.placeRight = false;
        vp.minimapVisible = false;
        PanelPlacement(vp, s, x0, y0, x1, y1);
        Check(x0 == 32.0f, "left placement: 32 px from the left edge");
        vp.width = 640;
        vp.height = 360;
        vp.placeRight = true;
        PanelPlacement(vp, s, x0, y0, x1, y1);
        Check(x0 >= 0.0f && y0 >= 0.0f && x1 <= 640.0f && y1 <= 360.0f, "tiny window: panel shrinks to fit");

        // Frame contents: within 64 sprites in every state, no text without labels.
        SharedBlock block;
        const std::uint32_t now = 10000;
        InitShared(block.s, now);
        MenuCore core;
        core.ReadShared(&block.s, now);
        core.Open(now);
        MenuFrame frame;
        vp = MenuViewport{};
        vp.width = 1920;
        vp.height = 1080;
        vp.nowMs = now;
        Check(BuildFrame(core, vp, frame) && frame.count <= kMaxMenuSprites && !frame.truncated && frame.textSprites == 0,
            "no labels: panel, pills and badges only");
        std::string error;
        std::shared_ptr<MenuLabels::LabelSet> labels = MenuLabels::Bake(1080, VK_F9, &error);
        Check(labels != nullptr, "labels baked for the layout test");
        if (labels == nullptr)
            return;
        labels->version = 7;
        vp.labels = labels.get();
        Check(BuildFrame(core, vp, frame) && frame.count <= kMaxMenuSprites && !frame.truncated && frame.labelVersion == 7, "with labels: within 64 sprites");
        Check(frame.textSprites >= 14, "with labels: title, mode, 4 x (digit, label, subtitle, state) and footer");
        bool inside = true;
        for (std::uint32_t i = 0; i < frame.count; ++i)
        {
            const MenuSprite& sp = frame.sprites[i];
            if (sp.mode == kModePanel && i == 0)
                continue;                                // the panel itself (with its shadow margin)
            inside &= sp.rect[0] - sp.rect[2] >= frame.panelX0 - 2.0f && sp.rect[0] + sp.rect[2] <= frame.panelX1 + 2.0f &&
                sp.rect[1] - sp.rect[3] >= frame.panelY0 - 2.0f && sp.rect[1] + sp.rect[3] <= frame.panelY1 + 2.0f;
        }
        Check(inside, "every sprite lies inside the panel (no clipping)");
        bool pixelExact = true;
        for (std::uint32_t i = 0; i < frame.count; ++i)
            if (frame.sprites[i].text)
            {
                const float left = frame.sprites[i].rect[0] - frame.sprites[i].rect[2];
                const float top = frame.sprites[i].rect[1] - frame.sprites[i].rect[3];
                pixelExact &= std::fabs(left - std::floor(left + 0.5f)) < 1e-3f && std::fabs(top - std::floor(top + 0.5f)) < 1e-3f;
            }
        Check(pixelExact, "text strips sit on whole pixels (crisp sampling)");
        // Fallback input: Numpad footer, no digit badges.
        core.SetInputKind(InputKind::Fallback);
        BuildFrame(core, vp, frame);
        bool hasDigit = false;
        for (std::uint32_t i = 0; i < frame.count; ++i)
            hasDigit |= frame.sprites[i].text && frame.sprites[i].uv[0] == labels->rects[MenuLabels::kDigit1].x / static_cast<float>(labels->atlasWidth) &&
                frame.sprites[i].uv[1] == labels->rects[MenuLabels::kDigit1].y / static_cast<float>(labels->atlasHeight);
        Check(!hasDigit, "fallback: no digit badges (keys 1-4 are not read)");
        // Closed: the global API builds nothing.
        Check(!BuildMenuFrame(vp, frame) && frame.count == 0, "closed (not initialised): BuildMenuFrame returns false");
    }

    // PublishWorld through this test process's own shared block (9.9): the sample keeps its own
    // time, and only a verified sample of our player is ever written.
    void TestPublishWorld()
    {
        std::printf("world publish\n");
        using namespace LootMenu;
        Initialize(nullptr, VK_F9);
        OnUpdate(GetTickCount());
        HANDLE mapping = nullptr;
        EmbervaleLoot::LootShared* s = EmbervaleLoot::OpenShared(mapping);
        Check(EmbervaleLoot::IsReady(s), "shared block open");
        if (!EmbervaleLoot::IsReady(s))
            return;
        std::uint32_t now = 1000000;
        PublishWorld(now, false, false, nullptr);
        Check(s->minimapHeartbeat == static_cast<LONG>(now) && s->minimapWorldSeen == 0 && s->localPosTick == 0 && s->localPlayerId == 0,
            "main menu: heartbeat only");
        LocalSample sample;
        sample.playerId = 0;
        sample.sampleTick = now + 190;
        sample.pos[0] = 11;
        PublishWorld(now += 200, false, true, &sample);
        Check(s->minimapWorldSeen == 1 && s->localPosTick == 0 && s->localPlayerId == 0 && s->localPos[0] == 0,
            "an unverified position latches the world but is never published");
        sample.playerId = 1;
        PublishWorld(now += 200, false, true, &sample);
        Check(s->localPosTick == static_cast<LONG>(sample.sampleTick) && s->localPlayerId == 1 && s->localPos[0] == 11 && (s->localPosSeq & 1) == 0,
            "a verified sample: id, position and the time of the sample, not of the publish");
        // The feed stops; the minimap goes on publishing its cached position for 15 s.
        const LONG tick = s->localPosTick, seq = s->localPosSeq;
        for (int i = 0; i < 50; ++i)
            PublishWorld(now += 100, false, true, &sample);
        Check(s->minimapHeartbeat == static_cast<LONG>(now) && s->localPosTick == tick && s->localPosSeq == seq &&
                now - static_cast<std::uint32_t>(s->localPosTick) >= 5000,
            "5 s of cached position: heartbeat fresh, the sample stays 5 s old");
        sample.sampleTick -= 50;
        sample.pos[0] = 12;
        PublishWorld(now += 100, false, true, &sample);
        Check(s->localPos[0] == 11, "an older sample never replaces a newer one");
        sample.sampleTick = now;
        sample.playerId = 2;
        PublishWorld(now += 100, true, true, &sample);
        Check(s->localPos[0] == 12 && s->localPlayerId == 2 && s->worldMapOrCursorUi == 1 && s->minimapWorldSeen == 1, "the next sample is written");
        EmbervaleLoot::CloseShared(s, mapping);
        Shutdown();
    }

    bool AllowedChar(wchar_t ch)
    {
        return ch < 128 || ch == 0xE4 || ch == 0xF6 || ch == 0xFC || ch == 0xC4 || ch == 0xD6 || ch == 0xDC || ch == 0xDF ||
            ch == 0x2013 || ch == 0x2026;
    }

    void TestLabels()
    {
        std::printf("labels\n");
        using namespace MenuLabels;
        // Exact German text (code points, independent of the source encoding).
        const std::wstring pluendern = LabelText(kRowLabel2, VK_F9);
        Check(pluendern.size() == 27 && pluendern[21] == 0xFC, "row 3 label: 'Gegner automatisch pl\\u00FCndern'");
        const std::wstring close = LabelText(kFooterClose, VK_F9);
        Check(close.size() == 12 && close.substr(0, 3) == L"F9 " && close[9] == 0xDF, "footer: 'F9 Schlie\\u00DFen'");
        Check(LabelText(kFooterClose, VK_F7).substr(0, 3) == L"F7 ", "footer names the configured key");
        Check(LabelText(kStateUnsafe, VK_F9).find(static_cast<wchar_t>(0x2013)) != std::wstring::npos, "en dash in 'Nicht sicher - deaktiviert'");
        Check(LabelText(kRowSub0, VK_F9).back() == 0x2026, "ellipsis after 'Steine'");
        Check(LabelText(kTitle, VK_F9) == L"Automatisch sammeln", "title");
        bool clean = true, nonEmpty = true;
        for (std::uint16_t id = 0; id < kLabelCount; ++id)
        {
            const std::wstring t = LabelText(static_cast<LabelId>(id), VK_F9);
            nonEmpty &= !t.empty();
            for (wchar_t ch : t)
                clean &= AllowedChar(ch);
        }
        Check(nonEmpty && clean, "every label non-empty, only ASCII/umlauts/sharp s/dash/ellipsis (no mojibake)");
        Check(KeyDisplayName(VK_F9) == L"F9" && KeyDisplayName(VK_F24) == L"F24" && KeyDisplayName(VK_INSERT) == L"Einfg", "key display names");

        std::string error;
        std::shared_ptr<LabelSet> sets[3] = { Bake(1080, VK_F9, &error), Bake(1440, VK_F9, &error), Bake(2160, VK_F9, &error) };
        Check(sets[0] && sets[1] && sets[2], "bake at 1080p, 1440p and 2160p");
        if (!(sets[0] && sets[1] && sets[2]))
        {
            std::printf("  bake error: %s\n", error.c_str());
            return;
        }
        std::printf("  face %ls, %.1f / %.1f / %.1f ms, atlas rows %u / %u / %u\n", sets[0]->face, sets[0]->bakeMs, sets[1]->bakeMs, sets[2]->bakeMs,
            sets[0]->usedHeight, sets[1]->usedHeight, sets[2]->usedHeight);
        for (const auto& set : sets)
        {
            bool ok = true;
            for (std::uint16_t id = 0; id < kLabelCount; ++id)
            {
                const LabelRect& r = set->rects[id];
                ok &= r.present && r.glyphsOk && r.inkRight > r.inkLeft && static_cast<std::uint32_t>(r.x + r.w) <= kAtlasWidth && static_cast<std::uint32_t>(r.y + r.h) <= set->usedHeight;
                // ink inside the strip and the coverage non-zero
                std::uint32_t sum = 0;
                for (std::uint32_t y = r.y; y < static_cast<std::uint32_t>(r.y + r.h); ++y)
                    for (std::uint32_t x = r.x; x < static_cast<std::uint32_t>(r.x + r.w); ++x)
                        sum += set->alpha[static_cast<std::size_t>(y) * kAtlasWidth + x];
                ok &= sum > 255u * 4u;
            }
            Check(ok, "every strip rasterised with full glyph coverage and ink");
            Check(set->missingGlyphLabels == 0, "no missing glyphs");
            Check(set->alpha.size() == static_cast<std::size_t>(kAtlasWidth) * set->usedHeight && set->usedHeight <= kAtlasHeight, "atlas size");
        }
        // Widths in 1080p units: a row's second line (hint, reason or subtitle) starts at 48 and must
        // end before the widest state text; the mode line fits between the panel margins.
        for (const auto& set : sets)
        {
            const auto width = [&](std::uint16_t id) { return (set->rects[id].inkRight + 1 - set->rects[id].inkLeft) / set->scale; };
            const float stateLeft = 560.0f - 20.0f - 44.0f - 10.0f - width(kStateIncluded);
            bool fits = true;
            float widest = 0.0f;
            for (std::uint16_t id : { kStateMissing, kStateStarting, kStateConflict, kStateClient, kStateNoPlayer, kStateWaiting, kStateRestart,
                     kStateUnsafe, kStateError, kRowSub0, kRowSub1, kRowSub2, kRowSub3 })
            {
                widest = (std::max)(widest, width(id));
                fits &= 48.0f + width(id) + 8.0f <= stateLeft;
            }
            for (std::uint16_t id : { kModeSolo, kModeHost, kModeClient, kModeUnknown })
                fits &= 22.0f + width(id) <= 560.0f - 22.0f;
            Check(fits, "every hint, reason and mode line fits the panel");
            std::printf("  info: widest second line %.0f of %.0f, client mode line %.0f of 516\n", widest, stateLeft - 56.0f, width(kModeClient));
        }
        bool monotonic = true;
        for (std::uint16_t id = 0; id < kLabelCount; ++id)
            monotonic &= sets[0]->rects[id].w < sets[1]->rects[id].w && sets[1]->rects[id].w < sets[2]->rects[id].w &&
                sets[0]->rects[id].h < sets[1]->rects[id].h && sets[1]->rects[id].h < sets[2]->rects[id].h;
        Check(monotonic, "strip sizes grow with the resolution");
        Check(sets[0]->rolePx[kFontTitle] == 26 && sets[0]->rolePx[kFontRow] == 20 && sets[0]->rolePx[kFontSub] == 15 &&
            sets[0]->rolePx[kFontState] == 16 && sets[0]->rolePx[kFontSmall] == 14, "1080p font sizes 26/20/15/16/14");
        Check(sets[1]->rolePx[kFontTitle] == 35 && sets[2]->rolePx[kFontTitle] == 52, "title 35 px at 1440p, 52 px at 2160p");

        // Publishing.
        ResetPublished();
        Check(CurrentVersion() == 0 && Current() == nullptr, "nothing published initially");
        Publish(sets[0]);
        const std::uint32_t v1 = CurrentVersion();
        Publish(sets[1]);
        Check(v1 != 0 && CurrentVersion() == v1 + 1 && Current().get() == sets[1].get(), "publish bumps the version");
        RequestHeight(1440);
        Check(RequestedHeight() == 1440, "requested height stored");
        ResetPublished();
        Check(Current() == nullptr && RequestedHeight() == 0, "reset clears");
        Check(ScaleForHeight(1080) == 1.0f && ScaleForHeight(100) == 0.5f && ScaleForHeight(10000) == 3.0f, "scale clamp");
    }

    void TestKeyNames()
    {
        std::printf("key names\n");
        using LootMenu::ParseKeyName;
        using LootMenu::ResolveMenuKey;
        Check(ParseKeyName("F9") == VK_F9 && ParseKeyName("f9") == VK_F9 && ParseKeyName(" F 9 ") == VK_F9, "F9 in any case/spacing");
        Check(ParseKeyName("F24") == VK_F24 && ParseKeyName("F25") == 0 && ParseKeyName("F0") == 0, "F1-F24 only");
        Check(ParseKeyName("Insert") == VK_INSERT && ParseKeyName("PgDn") == VK_NEXT && ParseKeyName("numpad_multiply") == VK_MULTIPLY, "named keys");
        Check(ParseKeyName("banana") == 0 && ParseKeyName("") == 0 && ParseKeyName(nullptr) == 0, "unknown names");
        bool fellBack = false;
        Check(ResolveMenuKey("F7", VK_F10, &fellBack) == VK_F7 && !fellBack, "F7 accepted");
        Check(ResolveMenuKey("F1", VK_F10, &fellBack) == VK_F9 && fellBack, "F1 rejected -> F9");
        Check(ResolveMenuKey("F12", VK_F10, &fellBack) == VK_F9 && fellBack, "F12 rejected -> F9");
        Check(ResolveMenuKey("F10", VK_F10, &fellBack) == VK_F9 && fellBack, "the minimap toggle key rejected -> F9");
        Check(ResolveMenuKey("F9", VK_F10, &fellBack) == VK_F9 && !fellBack, "F9 accepted");
        Check(ResolveMenuKey("nonsense", VK_F10, &fellBack) == VK_F9 && fellBack, "unknown -> F9");
        Check(ResolveMenuKey("Home", VK_HOME, &fellBack) == VK_F9 && fellBack, "Home rejected when it is the minimap key");
        Check(ResolveMenuKey("NumpadMultiply", VK_F10, &fellBack) == VK_F9 && fellBack, "Numpad * (legacy minimap toggle) rejected -> F9");
        Check(ResolveMenuKey("F9", VK_F9, &fellBack) == VK_F8 && fellBack, "toggle_key F9: loot_menu_key F9 rejected -> F8");
        Check(ResolveMenuKey("nonsense", VK_F9, &fellBack) == VK_F8 && fellBack, "toggle_key F9: unknown -> F8, never the toggle key");
        Check(ResolveMenuKey("F7", VK_F9, &fellBack) == VK_F7 && !fellBack, "toggle_key F9: F7 accepted");
    }
}

int main()
{
    TestKeyFilter();
    TestMenuCore();
    TestToggleStress();
    TestLayout();
    TestPublishWorld();
    TestLabels();
    TestKeyNames();
    std::printf("%s (%d of %d checks failed)\n", g_failures == 0 ? "PASS" : "FAIL", g_failures, g_checks);
    return g_failures == 0 ? 0 : 1;
}
