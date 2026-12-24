#pragma once
// Small helpers for the entry points of minimap_mod.dll. Everything here may run in DllMain except
// PinModule.
#include <windows.h>
#include <string>

namespace ModuleEntry
{
    inline HMODULE OwnModule()
    {
        HMODULE module = nullptr;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(&OwnModule), &module);
        return module;
    }

    // The full path of a module, "" on failure. No length limit below the system's 32767.
    inline std::wstring ModulePath(HMODULE module)
    {
        for (std::wstring path(MAX_PATH, L'\0'); path.size() <= 0x8000; path.resize(path.size() * 2))
        {
            const DWORD length = GetModuleFileNameW(module, &path[0], static_cast<DWORD>(path.size()));
            if (length == 0)
                return {};
            if (length < path.size())
            {
                path.resize(length);
                return path;
            }
        }
        return {};
    }

    // The value of a list variable after `folder` was added. The entries that are there stay as
    // they are; a folder that is already listed is not added again.
    inline std::wstring WithFolder(const std::wstring& list, const std::wstring& folder)
    {
        for (std::size_t start = 0; start <= list.size();)
        {
            std::size_t end = list.find(L';', start);
            if (end == std::wstring::npos)
                end = list.size();
            std::size_t length = end - start;
            if (length != 0 && list[end - 1] == L'\\')
                --length;
            if (length == folder.size() && _wcsnicmp(list.c_str() + start, folder.c_str(), length) == 0)
                return list;
            start = end + 1;
        }
        return list.empty() ? folder : list + L";" + folder;
    }

    // Adds the folder to an environment variable of this process. false: the variable is unchanged.
    inline bool AppendFolderVariable(const wchar_t* name, const std::wstring& folder)
    {
        if (folder.empty())
            return false;
        std::wstring list;
        for (DWORD needed = GetEnvironmentVariableW(name, nullptr, 0); needed != 0;)
        {
            list.resize(needed);
            const DWORD length = GetEnvironmentVariableW(name, &list[0], needed);
            const bool fits = length < needed;
            list.resize(fits ? length : 0);
            if (fits)
                break;
            needed = length;                                  // it grew between the two calls
        }
        const std::wstring value = WithFolder(list, folder);
        return value == list || SetEnvironmentVariableW(name, value.c_str()) != FALSE;
    }

    // Windows gives the name to the copy that was loaded first, and so does minimap_layer.dll.
    inline bool IsFirstModuleOfItsName(HMODULE module)
    {
        const std::wstring path = ModulePath(module);
        const std::size_t slash = path.find_last_of(L'\\');
        return !path.empty() && GetModuleHandleW(path.c_str() + (slash == std::wstring::npos ? 0 : slash + 1)) == module;
    }

    // The Vulkan layer keeps function pointers into the module for ever, so it must never leave the
    // process, whatever loader calls FreeLibrary.
    inline bool PinModule()
    {
        HMODULE module = nullptr;
        return GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
            reinterpret_cast<LPCWSTR>(&PinModule), &module) != FALSE;
    }
}
