#pragma once

// Read-only helpers over the game's PE image, shared by the rework modules and
// the external validators. FROZEN CONTRACT (docs/pergament-rework.md, section 3):
// implementers must not edit this file; request changes through integration.
//
// An ImageView is the image in its loaded (RVA-indexed) layout. In-process it is
// the game's main module; a tool fills it from a ReadProcessMemory copy or from
// the exe file mapped by section. Pointers stored inside the image are relocated
// against runtimeBase, so named-system descriptors resolve in both cases.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace MinimapImage
{
    // Modules report through the host's logger (dllmain passes a function that
    // forwards to Log(); tools pass one that prints). Never call it under a lock.
    using LogSink = void (*)(const char* message);

    struct ImageView
    {
        const std::uint8_t* bytes = nullptr; // image in loaded layout, index = RVA
        std::size_t size = 0;                // SizeOfImage
        std::uint64_t runtimeBase = 0;       // address the pointers inside are relocated to

        bool Valid() const { return bytes != nullptr && size >= 0x1000; }

        bool Contains(std::uint64_t rva, std::size_t length) const
        {
            return Valid() && rva < size && length <= size - static_cast<std::size_t>(rva);
        }

        const std::uint8_t* At(std::uint64_t rva, std::size_t length) const
        {
            return Contains(rva, length) ? bytes + rva : nullptr;
        }

        template <typename T>
        bool ReadRva(std::uint64_t rva, T& out) const
        {
            const std::uint8_t* source = At(rva, sizeof(T));
            if (source == nullptr)
                return false;
            std::memcpy(&out, source, sizeof(T));
            return true;
        }
    };

    // SEH-guarded copy from an arbitrary in-process address. Never throws.
    inline bool SafeRead(std::uintptr_t address, void* buffer, std::size_t size)
    {
        if (address == 0 || buffer == nullptr)
            return false;
        __try
        {
            std::memcpy(buffer, reinterpret_cast<const void*>(address), size);
            return true;
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return false;
        }
    }

    template <typename T>
    bool SafeReadValue(std::uintptr_t address, T& outValue)
    {
        return SafeRead(address, &outValue, sizeof(T));
    }

    // Canonical user-mode pointer test used by every module before dereferencing
    // game data (aligned, above the null page, below the user-mode limit).
    inline bool IsPlausibleUserPointer(std::uint64_t value, std::uint64_t alignment = 8)
    {
        return value >= 0x10000 && value < 0x00007FFFFFFF0000ull &&
            alignment != 0 && (value % alignment) == 0;
    }

    inline std::size_t ImageSizeFromHeaders(const std::uint8_t* imageStart)
    {
        if (imageStart == nullptr)
            return 0;
        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(imageStart);
        if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0 || dos->e_lfanew > 0x1000)
            return 0;
        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(imageStart + dos->e_lfanew);
        if (nt->Signature != IMAGE_NT_SIGNATURE || nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC)
            return 0;
        return static_cast<std::size_t>(nt->OptionalHeader.SizeOfImage);
    }

    // In-process view of the game executable (GetModuleHandle(nullptr)).
    inline ImageView CurrentProcessImage()
    {
        ImageView view{};
        const auto base = reinterpret_cast<const std::uint8_t*>(GetModuleHandleW(nullptr));
        const std::size_t size = ImageSizeFromHeaders(base);
        if (size == 0)
            return view;
        view.bytes = base;
        view.size = size;
        view.runtimeBase = reinterpret_cast<std::uint64_t>(base);
        return view;
    }

    inline bool ReadDataDirectory(const ImageView& image, unsigned index, std::uint32_t& rva, std::uint32_t& size)
    {
        rva = 0;
        size = 0;
        IMAGE_DOS_HEADER dos{};
        if (!image.ReadRva(0, dos) || dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew <= 0)
            return false;
        IMAGE_NT_HEADERS64 nt{};
        if (!image.ReadRva(static_cast<std::uint64_t>(dos.e_lfanew), nt) || nt.Signature != IMAGE_NT_SIGNATURE ||
            nt.OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC || index >= nt.OptionalHeader.NumberOfRvaAndSizes)
            return false;
        rva = nt.OptionalHeader.DataDirectory[index].VirtualAddress;
        size = nt.OptionalHeader.DataDirectory[index].Size;
        return rva != 0 && size != 0 && image.Contains(rva, size);
    }

    // ---- named ECS systems ------------------------------------------------------

    namespace Detail
    {
        inline std::uint64_t FindNamedSystemFunctionRvaUnguarded(const ImageView& image, const char* name, std::size_t length)
        {
            const std::uint8_t* bytes = image.bytes;
            for (std::size_t stringRva = 1; stringRva + length + 1 <= image.size; ++stringRva)
            {
                if (bytes[stringRva] != static_cast<std::uint8_t>(name[0]) || bytes[stringRva - 1] != 0 ||
                    bytes[stringRva + length] != 0 || std::memcmp(bytes + stringRva, name, length) != 0)
                    continue;

                const std::uint64_t stringAddress = image.runtimeBase + stringRva;
                for (std::size_t rva = 0; rva + 3 * sizeof(std::uint64_t) <= image.size; rva += sizeof(std::uint64_t))
                {
                    std::uint64_t descriptor[3];
                    std::memcpy(descriptor, bytes + rva, sizeof(descriptor));
                    if (descriptor[0] != stringAddress || descriptor[1] != length)
                        continue;
                    if (descriptor[2] > image.runtimeBase && descriptor[2] - image.runtimeBase < image.size)
                        return descriptor[2] - image.runtimeBase;
                }
            }
            return 0;
        }
    }

    // Static ECS registry descriptors are {char* name, size_t length, void* fn}.
    // Returns the function RVA or 0. Same algorithm as dllmain's FindNamedSystemFunctionRva.
    inline std::uint64_t FindNamedSystemFunctionRva(const ImageView& image, const char* name)
    {
        if (!image.Valid() || name == nullptr || name[0] == 0)
            return 0;
        const std::size_t length = std::strlen(name);
        __try
        {
            return Detail::FindNamedSystemFunctionRvaUnguarded(image, name, length);
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return 0;
        }
    }

    // ---- code decoding ----------------------------------------------------------

    // E8 rel32 at callRva -> target RVA (must lie inside the image).
    inline bool DecodeRel32Call(const ImageView& image, std::uint64_t callRva, std::uint64_t& targetRva)
    {
        targetRva = 0;
        const std::uint8_t* code = image.At(callRva, 5);
        if (code == nullptr || code[0] != 0xE8)
            return false;
        std::int32_t rel = 0;
        std::memcpy(&rel, code + 1, sizeof(rel));
        const std::int64_t target = static_cast<std::int64_t>(callRva) + 5 + rel;
        if (target <= 0 || target >= static_cast<std::int64_t>(image.size))
            return false;
        targetRva = static_cast<std::uint64_t>(target);
        return true;
    }

    // Pattern text: hex bytes separated by spaces, "??" = wildcard, e.g. "F3 0F 10 10 E8 ?? ?? ?? ??".
    struct BytePattern
    {
        std::vector<std::uint8_t> bytes;
        std::vector<std::uint8_t> mask; // 1 = must match
    };

    inline bool ParsePattern(const char* text, BytePattern& out)
    {
        out.bytes.clear();
        out.mask.clear();
        if (text == nullptr)
            return false;
        const auto nibble = [](char c) -> int
        {
            if (c >= '0' && c <= '9') return c - '0';
            if (c >= 'a' && c <= 'f') return c - 'a' + 10;
            if (c >= 'A' && c <= 'F') return c - 'A' + 10;
            return -1;
        };
        for (const char* p = text; *p != 0;)
        {
            if (*p == ' ')
            {
                ++p;
                continue;
            }
            if (p[1] == 0)
                return false;
            if (p[0] == '?' && p[1] == '?')
            {
                out.bytes.push_back(0);
                out.mask.push_back(0);
            }
            else
            {
                const int high = nibble(p[0]);
                const int low = nibble(p[1]);
                if (high < 0 || low < 0)
                    return false;
                out.bytes.push_back(static_cast<std::uint8_t>(high * 16 + low));
                out.mask.push_back(1);
            }
            p += 2;
        }
        return !out.bytes.empty();
    }

    inline bool MatchPatternAt(const ImageView& image, std::uint64_t rva, const BytePattern& pattern)
    {
        const std::uint8_t* code = image.At(rva, pattern.bytes.size());
        if (code == nullptr)
            return false;
        for (std::size_t i = 0; i < pattern.bytes.size(); ++i)
        {
            if (pattern.mask[i] != 0 && code[i] != pattern.bytes[i])
                return false;
        }
        return true;
    }

    // All matches in [startRva, startRva + length). Returns the match count and
    // fills up to maxResults RVAs (gates normally require an exact count).
    inline std::size_t FindPatternRvas(const ImageView& image, std::uint64_t startRva, std::size_t length,
        const char* patternText, std::uint64_t* results, std::size_t maxResults)
    {
        BytePattern pattern;
        if (!ParsePattern(patternText, pattern) || !image.Contains(startRva, 1))
            return 0;
        const std::size_t available = image.size - static_cast<std::size_t>(startRva);
        const std::size_t limit = length < available ? length : available;
        if (limit < pattern.bytes.size())
            return 0;
        std::size_t count = 0;
        for (std::size_t offset = 0; offset + pattern.bytes.size() <= limit; ++offset)
        {
            if (!MatchPatternAt(image, startRva + offset, pattern))
                continue;
            if (results != nullptr && count < maxResults)
                results[count] = startRva + offset;
            ++count;
        }
        return count;
    }

    // ---- function boundaries (.pdata) --------------------------------------------

    struct RuntimeFunction
    {
        std::uint32_t begin = 0;
        std::uint32_t end = 0;
        std::uint32_t unwindInfo = 0;
    };

    constexpr std::uint8_t UNWIND_FLAG_CHAININFO_BIT = 0x4;

    inline bool LookupRuntimeFunction(const ImageView& image, std::uint64_t rva, RuntimeFunction& out)
    {
        std::uint32_t directoryRva = 0, directorySize = 0;
        if (!ReadDataDirectory(image, IMAGE_DIRECTORY_ENTRY_EXCEPTION, directoryRva, directorySize))
            return false;
        std::size_t low = 0;
        std::size_t high = directorySize / sizeof(RuntimeFunction);
        while (low < high)
        {
            const std::size_t middle = low + (high - low) / 2;
            RuntimeFunction entry{};
            if (!image.ReadRva(directoryRva + middle * sizeof(RuntimeFunction), entry))
                return false;
            if (rva < entry.begin)
                high = middle;
            else if (rva >= entry.end)
                low = middle + 1;
            else
            {
                out = entry;
                return true;
            }
        }
        return false;
    }

    inline bool IsChainedUnwind(const ImageView& image, const RuntimeFunction& entry)
    {
        std::uint8_t versionAndFlags = 0;
        return image.ReadRva(entry.unwindInfo, versionAndFlags) &&
            ((versionAndFlags >> 3) & UNWIND_FLAG_CHAININFO_BIT) != 0;
    }

    // Root (primary) function of the code at rva, following chained unwind info.
    // Fragments of one system function (hot/cold split) share this root. 0 = unknown.
    inline std::uint64_t FunctionRootRva(const ImageView& image, std::uint64_t rva)
    {
        RuntimeFunction entry{};
        if (!LookupRuntimeFunction(image, rva, entry))
            return 0;
        for (int depth = 0; depth < 32; ++depth)
        {
            std::uint8_t header[4] = {};
            if (!image.ReadRva(entry.unwindInfo, header))
                return 0;
            if (((header[0] >> 3) & UNWIND_FLAG_CHAININFO_BIT) == 0)
                return entry.begin;
            const std::uint64_t parentRva = static_cast<std::uint64_t>(entry.unwindInfo) + 4 +
                static_cast<std::uint64_t>((header[2] + 1) & ~1) * 2;
            if (!image.ReadRva(parentRva, entry))
                return 0;
        }
        return 0;
    }

    // True when rva is the first byte of a primary (non-chained) function.
    inline bool IsFunctionStartRva(const ImageView& image, std::uint64_t rva)
    {
        RuntimeFunction entry{};
        return LookupRuntimeFunction(image, rva, entry) && entry.begin == rva && !IsChainedUnwind(image, entry);
    }

    // In-process confirmation through the OS unwinder (required before any hook):
    // RtlLookupFunctionEntry must return a primary entry whose BeginAddress == rva.
    inline bool IsFunctionStartInProcess(std::uint64_t rva)
    {
        const auto exeBase = reinterpret_cast<std::uint64_t>(GetModuleHandleW(nullptr));
        if (exeBase == 0 || rva == 0)
            return false;
        DWORD64 imageBase = 0;
        PRUNTIME_FUNCTION entry = RtlLookupFunctionEntry(static_cast<DWORD64>(exeBase + rva), &imageBase, nullptr);
        if (entry == nullptr || imageBase != exeBase || entry->BeginAddress != rva)
            return false;
        std::uint8_t versionAndFlags = 0;
        if (!SafeReadValue(static_cast<std::uintptr_t>(imageBase + entry->UnwindData), versionAndFlags))
            return false;
        return ((versionAndFlags >> 3) & UNWIND_FLAG_CHAININFO_BIT) == 0;
    }

    // ---- hook shellcode -------------------------------------------------------------

    // Entry-hook stub that, unlike dllmain's BuildEntryHookShellcode, also preserves
    // xmm0-xmm3 (float arguments such as the reveal function's discoveryRange in xmm2):
    //   sub rsp,88h; save rcx,rdx,r8,r9 at [rsp+20h..38h]; movups xmm0-3 to [rsp+40h..70h]
    //   mov rax,imm64 (handler, patched at kSaveXmmHandlerImmOffset); call rax
    //   restore all; add rsp,88h; <stolen bytes>; jmp rel32 (patched, last 4 bytes)
    // rsp is 16-byte aligned at the call (entry rsp = 8 mod 16, minus 0x88).
    constexpr std::size_t kSaveXmmHandlerImmOffset = 49;

    inline std::vector<std::uint8_t> BuildEntryHookShellcodeSaveXmm(const std::uint8_t* stolenBytes, std::size_t stolenSize)
    {
        static const std::uint8_t prefix[] = {
            0x48, 0x81, 0xEC, 0x88, 0x00, 0x00, 0x00, // sub rsp, 88h
            0x48, 0x89, 0x4C, 0x24, 0x20,             // mov [rsp+20h], rcx
            0x48, 0x89, 0x54, 0x24, 0x28,             // mov [rsp+28h], rdx
            0x4C, 0x89, 0x44, 0x24, 0x30,             // mov [rsp+30h], r8
            0x4C, 0x89, 0x4C, 0x24, 0x38,             // mov [rsp+38h], r9
            0x0F, 0x11, 0x44, 0x24, 0x40,             // movups [rsp+40h], xmm0
            0x0F, 0x11, 0x4C, 0x24, 0x50,             // movups [rsp+50h], xmm1
            0x0F, 0x11, 0x54, 0x24, 0x60,             // movups [rsp+60h], xmm2
            0x0F, 0x11, 0x5C, 0x24, 0x70,             // movups [rsp+70h], xmm3
            0x48, 0xB8                                // mov rax, imm64
        };
        static const std::uint8_t suffix[] = {
            0xFF, 0xD0,                               // call rax
            0x48, 0x8B, 0x4C, 0x24, 0x20,             // mov rcx, [rsp+20h]
            0x48, 0x8B, 0x54, 0x24, 0x28,             // mov rdx, [rsp+28h]
            0x4C, 0x8B, 0x44, 0x24, 0x30,             // mov r8, [rsp+30h]
            0x4C, 0x8B, 0x4C, 0x24, 0x38,             // mov r9, [rsp+38h]
            0x0F, 0x10, 0x44, 0x24, 0x40,             // movups xmm0, [rsp+40h]
            0x0F, 0x10, 0x4C, 0x24, 0x50,             // movups xmm1, [rsp+50h]
            0x0F, 0x10, 0x54, 0x24, 0x60,             // movups xmm2, [rsp+60h]
            0x0F, 0x10, 0x5C, 0x24, 0x70,             // movups xmm3, [rsp+70h]
            0x48, 0x81, 0xC4, 0x88, 0x00, 0x00, 0x00  // add rsp, 88h
        };
        static_assert(sizeof(prefix) == kSaveXmmHandlerImmOffset, "handler immediate offset");

        std::vector<std::uint8_t> code(prefix, prefix + sizeof(prefix));
        code.insert(code.end(), 8, 0x00);
        code.insert(code.end(), suffix, suffix + sizeof(suffix));
        if (stolenBytes != nullptr && stolenSize != 0)
            code.insert(code.end(), stolenBytes, stolenBytes + stolenSize);
        const std::uint8_t jump[] = { 0xE9, 0x00, 0x00, 0x00, 0x00 }; // jmp back (rel32 = last 4 bytes)
        code.insert(code.end(), jump, jump + sizeof(jump));
        return code;
    }
}
