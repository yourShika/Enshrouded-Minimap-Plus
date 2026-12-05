#pragma once

// In-game loot menu (docs/loot-menu.md section 4): state machine, shared-memory client,
// layout. The minimap DLL owns this; loot_mod.dll owns the loot itself and talks to us
// through include/embervale_loot_shared.h.
//
// Threads:
//   Initialize, OnUpdate, SetOpenKey, NoteRenderer, Shutdown  - loader thread (Load/Update/Unload)
//   Pump, BuildMenuFrame                                       - present thread, once per frame
//   PublishWorld                                               - either (rate-limited, try-lock)
//   IsOpen                                                     - any
// All time arguments are GetTickCount() values (the loot mod's heartbeat uses the same clock).
// While the menu is closed, Pump does nothing but read key edges, and BuildMenuFrame
// returns false without any work.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <array>
#include <cstdint>

#include "embervale_loot_shared.h"
#include "menu_labels.h"

namespace LootMenu
{
    using LogSink = void (*)(const char* message);   // same shape as MinimapImage::LogSink

    // ------------------------------------------------------------------ frame description

    struct MenuViewport
    {
        std::uint32_t width = 0, height = 0;          // swapchain extent (px)
        bool minimapVisible = false;                  // minimap drawn this frame
        float mapX0 = 0, mapY0 = 0, mapX1 = 0, mapY1 = 0; // minimap rectangle incl. frame and shadow (px)
        bool placeRight = true;                       // minimap `position` side (left/right)
        bool placeBottom = true;                      // bottom-* (true) or top-*/middle-* (false)
        const MenuLabels::LabelSet* labels = nullptr; // what the MenuRenderer's atlas holds (nullptr = no text)
        std::uint32_t nowMs = 0;                      // animation clock (GetTickCount)
    };

    constexpr std::uint32_t kMaxMenuSprites = 64;
    enum MenuSpriteMode : std::uint32_t { kModeText = 1, kModeChevron = 7, kModePanel = 8, kModePill = 9 };

    // One sprite of shaders/pergament_sprite.hlsl minus the per-target fields (2/width,
    // 2/height, sRGB), which MenuRenderer fills in.
    struct MenuSprite
    {
        std::uint32_t mode = 0;
        float rect[4] = {};                           // centre x, y, half width, half height (px)
        float uv[4] = {};                             // atlas uv (text) or mode parameters
        float color[4] = {};
        float color2[4] = {};
        float rotation = 0.0f;
        float misc2x = 0.0f, misc2z = 0.0f, misc2w = 0.0f;
        bool text = false;                            // samples the label atlas
    };

    struct MenuFrame
    {
        std::uint32_t count = 0;
        std::array<MenuSprite, kMaxMenuSprites> sprites;
        std::uint32_t labelVersion = 0;               // LabelSet version the text sprites refer to (0 = none)
        float scale = 1.0f;                           // s = height / 1080 (clamped)
        float panelX0 = 0, panelY0 = 0, panelX1 = 0, panelY1 = 0;    // panel incl. border
        float boundsX0 = 0, boundsY0 = 0, boundsX1 = 0, boundsY1 = 0; // everything drawn (shadow included)
        std::uint32_t textSprites = 0;
        bool truncated = false;                       // a sprite did not fit (never expected)
    };

    // ------------------------------------------------------------------ state machine (pure)

    enum class InputKind : std::uint8_t { Subclass = 0, Fallback = 1 };

    struct RowView
    {
        bool locked = true;                           // hard failure or no loot mod: drawn at 45 %, toggles refused (flash)
        bool showPill = false;
        bool on = false;                              // displayed state (pending press included)
        bool pending = false;                         // press sent, not acknowledged yet
        bool flash = false;                           // refused toggle in the last 300 ms
        float knob = 0.0f;                            // 0 = left (off) .. 1 = right (on), animated
        std::uint16_t stateLabel = MenuLabels::kNoLabel;  // next to the pill: An / Aus / inbegriffen
        std::uint16_t reasonLabel = MenuLabels::kNoLabel; // replaces the subtitle: why locked, or (not locked) why
                                                          // the switch has no effect right now
    };

    class MenuCore
    {
    public:
        static constexpr std::uint32_t kHeartbeatStaleMs = 3000;
        static constexpr std::uint32_t kPendingTimeoutMs = 1500;
        static constexpr std::uint32_t kKnobSlideMs = 120;
        static constexpr std::uint32_t kFlashMs = 300;
        static constexpr std::uint32_t kSharedReadIntervalMs = 100;

        void Reset();
        bool IsOpen() const { return m_open; }
        void Open(std::uint32_t now);
        void Close() { m_open = false; }
        int Selected() const { return m_selected; }
        void Select(int row) { m_selected = row < 0 ? 0 : (row > 3 ? 3 : row); }
        void SetInputKind(InputKind kind) { m_input = kind; }
        InputKind Input() const { return m_input; }

        // Key edges of one frame. The open key wins over everything else in the same frame.
        // canOpen = no cursor UI and a fresh player position. `shared` may be nullptr.
        void HandleEdges(const std::uint64_t (&edges)[4], std::uint32_t openVk, std::uint32_t now, bool canOpen,
            EmbervaleLoot::LootShared* shared);
        // Auto-close (cursor, no player, focus lost), pending timeouts, knob animation targets.
        void Tick(std::uint32_t now, bool cursorVisible, bool hasPlayer, bool focusLost);
        // Snapshot of the loot mod's fields; validates layout, masks and reasons.
        void ReadShared(const EmbervaleLoot::LootShared* shared, std::uint32_t now);
        bool NeedsSharedRead(std::uint32_t now) const { return !m_snap.everRead || now - m_snap.readAt >= kSharedReadIntervalMs; }
        // One press on `row`: sends a toggle request unless the row is locked.
        bool Toggle(int row, std::uint32_t now, EmbervaleLoot::LootShared* shared);

        RowView Row(int row, std::uint32_t now) const;
        bool LootMissing(std::uint32_t now) const;
        std::uint16_t ModeLabel(std::uint32_t now) const;

    private:
        struct Snapshot
        {
            bool everRead = false, ready = false;
            std::uint32_t readAt = 0;
            LONG heartbeat = 0, enabled = 0, available = 0, effective = 0, reasons = 0, mode = 0;
            LONG acked[EmbervaleLoot::kRowCount] = {};
        };
        struct Pending { bool active = false; LONG target = 0; bool state = false; std::uint32_t start = 0; };

        bool DisplayedOn(int row, std::uint32_t now) const;
        // True only for hard failures (ReasonAllowsEdit) and without a loot mod. reason is the row's
        // state either way; a row that cannot run without a reason counts as starting.
        bool RowLocked(int row, std::uint32_t now, LONG* reason) const;
        float KnobAt(int row, std::uint32_t now) const;

        bool m_open = false;
        int m_selected = 0;
        InputKind m_input = InputKind::Subclass;
        Snapshot m_snap;
        Pending m_pending[EmbervaleLoot::kRowCount];
        std::uint32_t m_flashAt[EmbervaleLoot::kRowCount] = {};
        bool m_flashSet[EmbervaleLoot::kRowCount] = {};
        float m_knobFrom[EmbervaleLoot::kRowCount] = {};
        float m_knobTo[EmbervaleLoot::kRowCount] = {};
        std::uint32_t m_knobStart[EmbervaleLoot::kRowCount] = {};
    };

    // Layout (docs/loot-menu.md 4.3): fills `out` for `core` at `vp`. Pure.
    bool BuildFrame(const MenuCore& core, const MenuViewport& vp, MenuFrame& out);
    // Panel placement and scale for a viewport (panel incl. border, without the shadow).
    void PanelPlacement(const MenuViewport& vp, float& scale, float& x0, float& y0, float& x1, float& y1);

    // ------------------------------------------------------------------ keys

    // Config key name -> VK, parsed like the minimap's toggle_key: F1-F24, Insert, Delete,
    // Home, End, PageUp, PageDown, Backspace, NumpadMultiply. 0 when unknown.
    std::uint32_t ParseKeyName(const char* name);
    // loot_menu_key: F1, F12, the minimap toggle key and Numpad * (the minimap's legacy toggle)
    // are rejected, unknown names too; the result is then F9 (F8 when F9 is the minimap toggle
    // key) and `fellBack` is set. The result never equals minimapToggleVk.
    std::uint32_t ResolveMenuKey(const char* name, std::uint32_t minimapToggleVk, bool* fellBack);

    // ------------------------------------------------------------------ integration API (4.5)

    void Initialize(LogSink log, UINT openVk);            // Load: first label bake, input install attempt
    void SetOpenKey(UINT openVk);                         // config change (re-bakes the footer)
    void OnUpdate(std::uint32_t nowMs);                   // Mod::Update: input retry, label bake, shared open
    void Pump(std::uint32_t nowMs, bool cursorVisible, bool hasPlayer); // present thread, once per frame
    bool IsOpen();
    // One camera sample of our own player. playerId is the entity id LocalPlayerData names and the
    // sample's record belongs to it; 0 = not verified (it may be another player's). sampleTick is
    // when the game produced it: an old sample must never look fresh because it is published again.
    struct LocalSample
    {
        std::uint32_t playerId = 0;
        std::uint32_t sampleTick = 0;
        std::int64_t pos[3] = {};                         // raw int64 fixed point as captured
    };
    // Minimap -> loot mod: heartbeat, world-map/cursor flag, whether any player position is known
    // (latches minimapWorldSeen), and our own player's sample (nullptr or unverified = none; only
    // samples newer than the last one are written). <= 10 Hz internally; a flag change goes out at
    // once.
    void PublishWorld(std::uint32_t nowMs, bool worldMapOrCursorUi, bool anyPosition, const LocalSample* sample);
    // Present thread. False (and no work) while closed.
    bool BuildMenuFrame(const MenuViewport& vp, MenuFrame& out);
    void NoteRenderer(bool ok);                           // MenuRenderer::Create result, for the status line
    void Shutdown();                                      // Unload: restore the window procedure, close shared

    // Diagnostics / tests.
    const MenuCore& Core();
}
