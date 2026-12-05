#pragma once

// Loot menu keys (docs/loot-menu.md 4.1). A window-procedure subclass on the game window
// ("localWindowClass") sees every key the game sees, only while the game has focus, and
// swallows the menu keys while the menu is open. The game registers raw keyboard input
// without RIDEV_NOLEGACY, so it gets WM_KEYDOWN/WM_CHAR and WM_INPUT for every key: both
// are filtered. Key edges go into an atomic 256-bit set that the present thread consumes
// (single consumer). Without the subclass the menu falls back to GetAsyncKeyState polling
// (loot_menu.cpp), which swallows nothing.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <atomic>
#include <cstdint>

namespace GameInput
{
    // Keys the open menu owns. Numpad 1/3/4 are deliberately not menu keys: Numpad 2 is
    // "down", so a Numpad 1-4 direct toggle would be ambiguous.
    bool IsMenuKey(std::uint32_t vk, std::uint32_t openVk);
    // Auto-repeat (lParam bit 30) produces edges only for these keys (Up/Down, Numpad 8/2).
    bool IsRepeatKey(std::uint32_t vk);

    struct FilterResult
    {
        bool swallow = false;
        std::uint32_t edgeVk = 0;                    // 0 = no edge
    };

    // Swallow policy. Owned by the window thread (the subclass); pure and testable.
    class KeyFilter
    {
    public:
        void SetOpenKey(std::uint32_t vk) { m_openVk.store(vk); }
        std::uint32_t OpenKey() const { return m_openVk.load(); }

        // WM_KEYDOWN / WM_SYSKEYDOWN. A key that went down while the game still got it (held
        // before the menu opened) keeps going to the game, repeats included, so it cannot stick.
        FilterResult OnKeyDown(std::uint32_t vk, LPARAM lParam, bool menuOpen);
        // WM_KEYUP / WM_SYSKEYUP: swallowed exactly when its key-down was swallowed.
        bool OnKeyUp(std::uint32_t vk, LPARAM lParam);
        // WM_CHAR: swallowed when it comes from a swallowed key-down (same scan code).
        bool OnChar(LPARAM lParam);
        // WM_INPUT keyboard record (RAWKEYBOARD.VKey, RI_KEY_BREAK): same policy as legacy keys,
        // tracked separately. Never produces an edge (the legacy message does).
        bool OnRawKey(std::uint32_t vk, bool keyUp, bool menuOpen);
        // True while a swallowed raw key-down still waits for its key-up.
        bool RawHeldAny() const;
        // Focus lost: forget held keys (no key-up will be swallowed afterwards).
        void Clear();

    private:
        static bool Test(const std::uint64_t (&set)[4], std::uint32_t vk) { return (set[(vk >> 6) & 3] >> (vk & 63)) & 1u; }
        static void Set(std::uint64_t (&set)[4], std::uint32_t vk, bool on)
        {
            const std::uint64_t bit = 1ull << (vk & 63);
            set[(vk >> 6) & 3] = on ? (set[(vk >> 6) & 3] | bit) : (set[(vk >> 6) & 3] & ~bit);
        }

        std::atomic<std::uint32_t> m_openVk{ VK_F9 };
        std::uint64_t m_held[4] = {};                // legacy key-downs swallowed, by VK
        std::uint64_t m_rawHeld[4] = {};             // raw key-downs swallowed, by VK
        std::uint64_t m_passed[4] = {};              // legacy key-downs the game received and still holds
        std::uint64_t m_heldScan[4] = {};            // scan codes (+0x80 extended) of swallowed key-downs
        std::uint32_t m_lastSwallowedScan = 0xFFFFFFFFu;
    };

    enum class InstallResult { Installed, NoWindow, Failed };

    // Loader thread. Finds the game window of this process and subclasses it (retry at 1 Hz
    // while it returns NoWindow). Pins this module first, so the procedure outlives FreeLibrary.
    InstallResult TryInstall(std::uint32_t openVk);
    bool Installed();
    HWND Window();
    // Restores the original procedure only if ours is still installed.
    void Uninstall();
    void SetOpenKey(std::uint32_t vk);

    // Present thread: the menu state the swallow policy uses.
    void SetMenuOpen(bool open);
    // Present thread (single consumer): key edges since the last call.
    void ConsumeEdges(std::uint64_t (&out)[4]);
    // Present thread: the game lost focus since the last call (WM_KILLFOCUS / WM_ACTIVATEAPP).
    bool ConsumeFocusLost();

    // Edge set helpers (also used by the fallback poller and the tests).
    inline bool EdgeTest(const std::uint64_t (&set)[4], std::uint32_t vk) { return vk < 256 && ((set[vk >> 6] >> (vk & 63)) & 1u) != 0; }
    inline void EdgeSet(std::uint64_t (&set)[4], std::uint32_t vk) { if (vk < 256) set[vk >> 6] |= 1ull << (vk & 63); }
}
