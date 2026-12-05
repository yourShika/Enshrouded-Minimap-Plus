#include "pch.h"

#include "game_input.h"

#include <cwchar>

namespace GameInput
{
    namespace
    {
        KeyFilter g_filter;                              // touched by the window thread only (plus SetOpenKey)
        std::atomic<WNDPROC> g_original{ nullptr };
        std::atomic<HWND> g_window{ nullptr };
        std::atomic<bool> g_installed{ false };
        std::atomic<bool> g_menuOpen{ false };
        std::atomic<bool> g_focusLost{ false };
        std::atomic<std::uint64_t> g_edges[4] = {};

        std::uint32_t ScanIndex(LPARAM lParam)
        {
            // 7-bit scan code plus the extended-key bit: 256 slots.
            return static_cast<std::uint32_t>((lParam >> 16) & 0x7F) | static_cast<std::uint32_t>(((lParam >> 24) & 1) << 7);
        }

        void PushEdge(std::uint32_t vk)
        {
            if (vk == 0 || vk > 255)
                return;
            g_edges[vk >> 6].fetch_or(1ull << (vk & 63), std::memory_order_release);
        }

        // Reads one WM_INPUT record into stack buffers. Returns false for non-keyboard input or
        // on any error (the message then goes to the game unchanged).
        bool ReadRawKeyboard(LPARAM lParam, std::uint32_t& vk, bool& keyUp)
        {
            RAWINPUTHEADER header{};
            UINT headerSize = sizeof(header);
            if (GetRawInputData(reinterpret_cast<HRAWINPUT>(lParam), RID_HEADER, &header, &headerSize, sizeof(RAWINPUTHEADER)) == static_cast<UINT>(-1) ||
                header.dwType != RIM_TYPEKEYBOARD)
                return false;
            RAWINPUT raw{};
            UINT rawSize = sizeof(raw);
            if (GetRawInputData(reinterpret_cast<HRAWINPUT>(lParam), RID_INPUT, &raw, &rawSize, sizeof(RAWINPUTHEADER)) == static_cast<UINT>(-1))
                return false;
            vk = raw.data.keyboard.VKey;
            keyUp = (raw.data.keyboard.Flags & RI_KEY_BREAK) != 0;
            return true;
        }

        void OnFocusLost()
        {
            g_filter.Clear();
            g_focusLost.store(true, std::memory_order_release);
        }

        LRESULT CALLBACK SubclassProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
        {
            const WNDPROC original = g_original.load(std::memory_order_acquire);
            const bool open = g_menuOpen.load(std::memory_order_acquire);
            switch (message)
            {
            case WM_KEYDOWN:
            case WM_SYSKEYDOWN:
            {
                const FilterResult result = g_filter.OnKeyDown(static_cast<std::uint32_t>(wParam & 0xFF), lParam, open);
                if (result.edgeVk != 0)
                    PushEdge(result.edgeVk);
                if (result.swallow)
                    return 0;
                break;
            }
            case WM_KEYUP:
            case WM_SYSKEYUP:
                if (g_filter.OnKeyUp(static_cast<std::uint32_t>(wParam & 0xFF), lParam))
                    return 0;
                break;
            case WM_CHAR:
                if (g_filter.OnChar(lParam))
                    return 0;
                break;
            case WM_INPUT:
                // Raw data is read only while the menu is open, or while a swallowed raw key-down
                // still waits for its key-up (right after closing).
                if (open || g_filter.RawHeldAny())
                {
                    std::uint32_t vk = 0;
                    bool keyUp = false;
                    if (ReadRawKeyboard(lParam, vk, keyUp) && g_filter.OnRawKey(vk, keyUp, open))
                        return DefWindowProcW(hwnd, message, wParam, lParam);   // lets the system clean up
                }
                break;
            case WM_KILLFOCUS:
                OnFocusLost();
                break;
            case WM_ACTIVATEAPP:
                if (wParam == FALSE)
                    OnFocusLost();
                break;
            default:
                break;
            }
            return original != nullptr ? CallWindowProcW(original, hwnd, message, wParam, lParam) : DefWindowProcW(hwnd, message, wParam, lParam);
        }

        struct FindContext { DWORD pid = 0; HWND found = nullptr; };

        BOOL CALLBACK FindGameWindow(HWND hwnd, LPARAM parameter)
        {
            FindContext* context = reinterpret_cast<FindContext*>(parameter);
            DWORD pid = 0;
            GetWindowThreadProcessId(hwnd, &pid);
            if (pid != context->pid)
                return TRUE;
            wchar_t className[64] = {};
            if (GetClassNameW(hwnd, className, 64) > 0 && std::wcscmp(className, L"localWindowClass") == 0)
            {
                context->found = hwnd;
                return FALSE;
            }
            return TRUE;
        }
    }

    bool IsMenuKey(std::uint32_t vk, std::uint32_t openVk)
    {
        if (vk == 0)
            return false;
        if (vk == openVk)
            return true;
        switch (vk)
        {
        case VK_UP: case VK_DOWN: case VK_SPACE: case VK_RETURN: case VK_ESCAPE:
        case '1': case '2': case '3': case '4':
        case VK_NUMPAD8: case VK_NUMPAD2: case VK_NUMPAD5:
            return true;
        default:
            return false;
        }
    }

    bool IsRepeatKey(std::uint32_t vk)
    {
        return vk == VK_UP || vk == VK_DOWN || vk == VK_NUMPAD8 || vk == VK_NUMPAD2;
    }

    FilterResult KeyFilter::OnKeyDown(std::uint32_t vk, LPARAM lParam, bool menuOpen)
    {
        FilterResult result;
        if (vk == 0 || vk > 255)
            return result;
        const bool repeat = (lParam & (1 << 30)) != 0;
        const std::uint32_t scan = ScanIndex(lParam);
        if (repeat)
        {
            // Repeats follow their first key-down: swallowed only if that was swallowed.
            if (Test(m_held, vk))
            {
                result.swallow = true;
                if (menuOpen && IsRepeatKey(vk))
                    result.edgeVk = vk;
                m_lastSwallowedScan = scan;
            }
            return result;
        }
        const std::uint32_t openVk = m_openVk.load();
        const bool swallow = menuOpen ? IsMenuKey(vk, openVk) : vk == openVk;
        if (swallow)
        {
            Set(m_held, vk, true);
            Set(m_heldScan, scan, true);
            m_lastSwallowedScan = scan;
            result.swallow = true;
            result.edgeVk = vk;
        }
        else
        {
            Set(m_passed, vk, true);
            m_lastSwallowedScan = 0xFFFFFFFFu;
        }
        return result;
    }

    bool KeyFilter::OnKeyUp(std::uint32_t vk, LPARAM lParam)
    {
        if (vk == 0 || vk > 255)
            return false;
        Set(m_passed, vk, false);
        if (!Test(m_held, vk))
            return false;
        Set(m_held, vk, false);
        Set(m_heldScan, ScanIndex(lParam), false);
        return true;
    }

    bool KeyFilter::OnChar(LPARAM lParam)
    {
        const std::uint32_t scan = ScanIndex(lParam);
        return Test(m_heldScan, scan) || scan == m_lastSwallowedScan;
    }

    bool KeyFilter::OnRawKey(std::uint32_t vk, bool keyUp, bool menuOpen)
    {
        if (vk == 0 || vk >= 255)                        // 255: fake key of an E0/E1 sequence
            return false;
        if (keyUp)
        {
            if (!Test(m_rawHeld, vk))
                return false;
            Set(m_rawHeld, vk, false);
            return true;
        }
        if (Test(m_rawHeld, vk))
            return true;                                 // typematic repeat of a swallowed key
        if (Test(m_passed, vk))
            return false;                                // held since before the menu opened: the game owns it
        const std::uint32_t openVk = m_openVk.load();
        if (menuOpen ? IsMenuKey(vk, openVk) : vk == openVk)
        {
            Set(m_rawHeld, vk, true);
            return true;
        }
        return false;
    }

    bool KeyFilter::RawHeldAny() const
    {
        return (m_rawHeld[0] | m_rawHeld[1] | m_rawHeld[2] | m_rawHeld[3]) != 0;
    }

    void KeyFilter::Clear()
    {
        for (int i = 0; i < 4; ++i)
            m_held[i] = m_rawHeld[i] = m_passed[i] = m_heldScan[i] = 0;
        m_lastSwallowedScan = 0xFFFFFFFFu;
    }

    InstallResult TryInstall(std::uint32_t openVk)
    {
        g_filter.SetOpenKey(openVk);
        if (g_installed.load())
            return InstallResult::Installed;

        FindContext context;
        context.pid = GetCurrentProcessId();
        EnumWindows(&FindGameWindow, reinterpret_cast<LPARAM>(&context));
        if (context.found == nullptr)
            return InstallResult::NoWindow;
        if (!IsWindowUnicode(context.found))
            return InstallResult::Failed;

        // Pin this module: once installed, our procedure may stay in the chain for good.
        HMODULE self = nullptr;
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                reinterpret_cast<LPCWSTR>(&SubclassProc), &self))
            return InstallResult::Failed;

        // Publish the current procedure before swapping, so the window thread never sees ours
        // without an original to forward to.
        const LONG_PTR current = GetWindowLongPtrW(context.found, GWLP_WNDPROC);
        if (current == 0)
            return InstallResult::Failed;
        g_original.store(reinterpret_cast<WNDPROC>(current), std::memory_order_release);
        SetLastError(0);
        const LONG_PTR previous = SetWindowLongPtrW(context.found, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&SubclassProc));
        if (previous == 0 && GetLastError() != 0)
        {
            g_original.store(nullptr);
            return InstallResult::Failed;
        }
        if (previous != current)
            g_original.store(reinterpret_cast<WNDPROC>(previous), std::memory_order_release);
        g_window.store(context.found);
        g_installed.store(true);
        return InstallResult::Installed;
    }

    bool Installed()
    {
        return g_installed.load();
    }

    HWND Window()
    {
        return g_window.load();
    }

    void Uninstall()
    {
        if (!g_installed.load())
            return;
        const HWND window = g_window.load();
        const WNDPROC original = g_original.load();
        if (window != nullptr && original != nullptr && IsWindow(window) &&
            GetWindowLongPtrW(window, GWLP_WNDPROC) == reinterpret_cast<LONG_PTR>(&SubclassProc))
        {
            SetWindowLongPtrW(window, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(original));
            g_installed.store(false);
            g_window.store(nullptr);
        }
        // Otherwise someone subclassed after us: stay in the chain (the module is pinned).
        g_menuOpen.store(false);
    }

    void SetOpenKey(std::uint32_t vk)
    {
        g_filter.SetOpenKey(vk);
    }

    void SetMenuOpen(bool open)
    {
        g_menuOpen.store(open, std::memory_order_release);
    }

    void ConsumeEdges(std::uint64_t (&out)[4])
    {
        for (int i = 0; i < 4; ++i)
            out[i] = g_edges[i].exchange(0, std::memory_order_acq_rel);
    }

    bool ConsumeFocusLost()
    {
        return g_focusLost.exchange(false, std::memory_order_acq_rel);
    }
}
