#pragma once

// Read-only access to the running game (or its exe file) for the standalone
// validators. FROZEN CONTRACT (docs/pergament-rework.md, section 3.3).
//
// Safety: the process is opened with PROCESS_QUERY_LIMITED_INFORMATION |
// PROCESS_VM_READ only. Nothing here writes, injects, suspends or terminates.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <tlhelp32.h>

#include <cstdint>
#include <cstdio>
#include <cwchar>
#include <string>
#include <vector>

#include "../../src/rework/exe_image.h"

namespace MinimapTools
{
    struct GameProcess
    {
        DWORD pid = 0;
        HANDLE handle = nullptr;
        std::uint64_t imageBase = 0;
        std::size_t imageSize = 0;
        std::vector<std::uint8_t> image; // main module copy in loaded layout
    };

    struct MemoryRegion
    {
        std::uint64_t base = 0;
        std::uint64_t size = 0;
        DWORD protect = 0;
        DWORD type = 0;
    };

    inline bool ReadRemote(const GameProcess& process, std::uint64_t address, void* buffer, std::size_t size)
    {
        SIZE_T done = 0;
        return process.handle != nullptr &&
            ReadProcessMemory(process.handle, reinterpret_cast<LPCVOID>(address), buffer, size, &done) != FALSE &&
            done == size;
    }

    inline void CloseGameProcess(GameProcess& process)
    {
        if (process.handle != nullptr)
            CloseHandle(process.handle);
        process = GameProcess{};
    }

    // Finds exeName (e.g. L"enshrouded.exe"), opens it read-only and records the main module.
    inline bool OpenGameProcess(const wchar_t* exeName, GameProcess& out, std::string& error)
    {
        CloseGameProcess(out);
        HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (snapshot == INVALID_HANDLE_VALUE)
        {
            error = "process snapshot failed";
            return false;
        }
        PROCESSENTRY32W entry{};
        entry.dwSize = sizeof(entry);
        for (BOOL ok = Process32FirstW(snapshot, &entry); ok; ok = Process32NextW(snapshot, &entry))
        {
            if (_wcsicmp(entry.szExeFile, exeName) == 0)
            {
                out.pid = entry.th32ProcessID;
                break;
            }
        }
        CloseHandle(snapshot);
        if (out.pid == 0)
        {
            error = "game process not running";
            return false;
        }

        out.handle = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_VM_READ, FALSE, out.pid);
        if (out.handle == nullptr)
        {
            error = "OpenProcess(read-only) failed";
            return false;
        }

        HANDLE modules = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, out.pid);
        if (modules == INVALID_HANDLE_VALUE)
        {
            error = "module snapshot failed";
            CloseGameProcess(out);
            return false;
        }
        MODULEENTRY32W module{};
        module.dwSize = sizeof(module);
        for (BOOL ok = Module32FirstW(modules, &module); ok; ok = Module32NextW(modules, &module))
        {
            if (_wcsicmp(module.szModule, exeName) == 0)
            {
                out.imageBase = reinterpret_cast<std::uint64_t>(module.modBaseAddr);
                out.imageSize = module.modBaseSize;
                break;
            }
        }
        CloseHandle(modules);
        if (out.imageBase == 0 || out.imageSize < 0x1000)
        {
            error = "main module not found";
            CloseGameProcess(out);
            return false;
        }
        return true;
    }

    // Copies the main module page by page; unreadable pages stay zero.
    inline bool CopyMainImage(GameProcess& process)
    {
        process.image.assign(process.imageSize, 0);
        std::size_t readable = 0;
        for (std::size_t offset = 0; offset < process.imageSize; offset += 0x1000)
        {
            const std::size_t chunk = process.imageSize - offset < 0x1000 ? process.imageSize - offset : 0x1000;
            if (ReadRemote(process, process.imageBase + offset, process.image.data() + offset, chunk))
                readable += chunk;
        }
        return readable >= process.imageSize / 2 &&
            MinimapImage::ImageSizeFromHeaders(process.image.data()) == process.imageSize;
    }

    inline MinimapImage::ImageView ImageViewOf(const GameProcess& process)
    {
        MinimapImage::ImageView view{};
        if (!process.image.empty())
        {
            view.bytes = process.image.data();
            view.size = process.image.size();
            view.runtimeBase = process.imageBase;
        }
        return view;
    }

    // Maps an exe file by section (no relocation applied: runtimeBase = preferred ImageBase).
    inline bool LoadImageFromFile(const wchar_t* path, std::vector<std::uint8_t>& storage, MinimapImage::ImageView& view, std::string& error)
    {
        storage.clear();
        view = MinimapImage::ImageView{};
        FILE* file = nullptr;
        if (_wfopen_s(&file, path, L"rb") != 0 || file == nullptr)
        {
            error = "cannot open exe file";
            return false;
        }
        std::vector<std::uint8_t> raw;
        std::uint8_t buffer[1 << 16];
        for (std::size_t got; (got = std::fread(buffer, 1, sizeof(buffer), file)) != 0;)
            raw.insert(raw.end(), buffer, buffer + got);
        std::fclose(file);

        if (raw.size() < 0x1000)
        {
            error = "exe file too small";
            return false;
        }
        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(raw.data());
        if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0 ||
            static_cast<std::size_t>(dos->e_lfanew) + sizeof(IMAGE_NT_HEADERS64) > raw.size())
        {
            error = "bad DOS header";
            return false;
        }
        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(raw.data() + dos->e_lfanew);
        if (nt->Signature != IMAGE_NT_SIGNATURE || nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC)
        {
            error = "bad NT header";
            return false;
        }
        storage.assign(nt->OptionalHeader.SizeOfImage, 0);
        const std::size_t headerBytes = nt->OptionalHeader.SizeOfHeaders < raw.size() ? nt->OptionalHeader.SizeOfHeaders : raw.size();
        std::memcpy(storage.data(), raw.data(), headerBytes);
        const IMAGE_SECTION_HEADER* section = IMAGE_FIRST_SECTION(nt);
        for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++section)
        {
            const std::size_t rawSize = section->SizeOfRawData;
            if (rawSize == 0 || section->PointerToRawData + rawSize > raw.size() ||
                section->VirtualAddress + rawSize > storage.size())
                continue;
            std::memcpy(storage.data() + section->VirtualAddress, raw.data() + section->PointerToRawData, rawSize);
        }
        view.bytes = storage.data();
        view.size = storage.size();
        view.runtimeBase = nt->OptionalHeader.ImageBase;
        return true;
    }

    // Committed regions; privateReadWriteOnly keeps MEM_PRIVATE + PAGE_READWRITE (heap data).
    inline std::vector<MemoryRegion> EnumerateRegions(const GameProcess& process, bool privateReadWriteOnly)
    {
        std::vector<MemoryRegion> regions;
        std::uint64_t address = 0x10000;
        MEMORY_BASIC_INFORMATION info{};
        while (address < 0x00007FFFFFFF0000ull &&
            VirtualQueryEx(process.handle, reinterpret_cast<LPCVOID>(address), &info, sizeof(info)) == sizeof(info))
        {
            const std::uint64_t base = reinterpret_cast<std::uint64_t>(info.BaseAddress);
            const std::uint64_t size = info.RegionSize;
            const bool committed = info.State == MEM_COMMIT && (info.Protect & PAGE_GUARD) == 0 &&
                (info.Protect & PAGE_NOACCESS) == 0 && info.Protect != 0;
            const bool keep = privateReadWriteOnly
                ? committed && info.Type == MEM_PRIVATE && (info.Protect & 0xFF) == PAGE_READWRITE
                : committed;
            if (keep)
                regions.push_back({ base, size, info.Protect, info.Type });
            if (base + size <= address)
                break;
            address = base + size;
        }
        return regions;
    }

    // Calls visit(address, bytes, count) for 4 MiB chunks of every region (8-byte aligned,
    // with 64 bytes of overlap so a 16..64-byte signature is never split).
    template <typename Visitor>
    void ForEachRegionChunk(const GameProcess& process, const std::vector<MemoryRegion>& regions, Visitor visit)
    {
        constexpr std::size_t kChunk = 4u << 20;
        constexpr std::size_t kOverlap = 64;
        std::vector<std::uint8_t> buffer(kChunk + kOverlap);
        for (const MemoryRegion& region : regions)
        {
            for (std::uint64_t offset = 0; offset < region.size; offset += kChunk)
            {
                const std::uint64_t remaining = region.size - offset;
                const std::size_t length = static_cast<std::size_t>(remaining < kChunk + kOverlap ? remaining : kChunk + kOverlap);
                if (!ReadRemote(process, region.base + offset, buffer.data(), length))
                    continue;
                visit(region.base + offset, buffer.data(), length);
            }
        }
    }
}
