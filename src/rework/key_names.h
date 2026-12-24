#pragma once

// Key names of the config file -> virtual key codes.

#include <windows.h>

#include <cstdint>
#include <string>

namespace KeyNames
{
    // "F1".."F24", "NumpadMultiply", "Insert", "Delete", "Home", "End", "PageUp", "PageDown" and
    // "Backspace", with their short forms; case, spaces and separators do not matter. 0 = unknown.
    inline std::uint32_t Parse(const char* name)
    {
        if (name == nullptr)
            return 0;
        std::string n;
        for (const char* p = name; *p != '\0' && n.size() < 32; ++p)
        {
            char ch = *p;
            if (ch >= 'A' && ch <= 'Z')
                ch = static_cast<char>('a' + (ch - 'A'));
            if ((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9'))
                n.push_back(ch);
        }
        if (n.size() >= 2 && n.size() <= 3 && n[0] == 'f')
        {
            int number = 0;
            for (std::size_t i = 1; i < n.size(); ++i)
            {
                if (n[i] < '0' || n[i] > '9')
                    return 0;
                number = number * 10 + (n[i] - '0');
            }
            return number >= 1 && number <= 24 ? static_cast<std::uint32_t>(VK_F1 + number - 1) : 0;
        }
        if (n == "numpadmultiply" || n == "numpadstar" || n == "multiply" || n == "asterisk" || n == "star") return VK_MULTIPLY;
        if (n == "insert" || n == "ins") return VK_INSERT;
        if (n == "delete" || n == "del") return VK_DELETE;
        if (n == "home") return VK_HOME;
        if (n == "end") return VK_END;
        if (n == "pageup" || n == "pgup") return VK_PRIOR;
        if (n == "pagedown" || n == "pgdn") return VK_NEXT;
        if (n == "backspace") return VK_BACK;
        return 0;
    }
}
