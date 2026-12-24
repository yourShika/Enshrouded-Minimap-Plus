#pragma once

// Decoded values of the game builds whose exe copies were checked by hand.
// Tests and validators compare against them; product code
// decodes every value from the image and never uses this table.

#include "game_process.h"

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

namespace ExeBuilds
{
    struct Build
    {
        const char* name;                                         // Steam build
        std::uint32_t timestamp;                                  // PE header, identifies the file
        std::uint64_t clear, replicate, custom, iterInit, iterNext, allocator;
        std::uint32_t mainList, customList, extraList, deathList; // offsets in the UI state
        std::uint64_t waypoints;
        std::uint32_t playerArray;
        std::uint64_t uiBaseName, updateBases;
        std::uint32_t baseList;
        std::uint64_t camera;
        std::uint32_t entityList;
        std::uint64_t entityIdHelper;
        std::uint64_t fogSystem, fogCall, reveal;
        std::uint64_t fogGate;                                    // dungeon gate (MinimapFog::DecodeRevealGate)
    };

    constexpr Build kBuilds[] = {
        // 26404966 has the same values.
        { "26430625", 0x6AEB144C, 0x304470, 0x3161B0, 0x3087F0, 0x9C7B80, 0x9C2780, 0x302970, 0x36EA00, 0x396A28, 0x3BEA50,
            0x3E6A78, 0x314000, 0x4642C0, 0x31A240, 0x31CF20, 0x44B810, 0x2B7900, 0x830, 0x9BF9E0, 0x30C670, 0x30C734, 0x3A2780,
            0x30C6E0 },
        { "27054636", 0x6B0E8475, 0x3077C0, 0x319680, 0x30BB60, 0x9CE2E0, 0x9C8EC0, 0x305CC0, 0x371FD0, 0x399FF8, 0x3C2020,
            0x3EA048, 0x3174D0, 0x467890, 0x31D6B0, 0x320C10, 0x44EDE0, 0x2BA6C0, 0x838, 0x9C6120, 0x30F9E0, 0x30FAA4, 0x3A7080,
            0x30FA50 },
        // Hotfix of 27054636: only the iterators and the id helper moved (by -0x90).
        { "27063612", 0x6B0EDFC6, 0x3077C0, 0x319680, 0x30BB60, 0x9CE250, 0x9C8E30, 0x305CC0, 0x371FD0, 0x399FF8, 0x3C2020,
            0x3EA048, 0x3174D0, 0x467890, 0x31D6B0, 0x320C10, 0x44EDE0, 0x2BA6C0, 0x838, 0x9C6090, 0x30F9E0, 0x30FAA4, 0x3A7080,
            0x30FA50 },
        // Update of 2026-12-03: the code from 0x1EA730 to 0x84C1B0 moved by +0x130, the
        // iterators and the id helper by +0x340. Every list and field offset is the same.
        { "27093864", 0x6B10442D, 0x3078F0, 0x3197B0, 0x30BC90, 0x9CE590, 0x9C9170, 0x305DF0, 0x371FD0, 0x399FF8, 0x3C2020,
            0x3EA048, 0x317600, 0x467890, 0x31D7E0, 0x320D40, 0x44EDE0, 0x2BA7F0, 0x838, 0x9C63D0, 0x30FB10, 0x30FBD4, 0x3A71B0,
            0x30FB80 },
        // Update of 2026-12-15: that code moved by +0xF0, the iterators and the id helper by +0x340.
        { "27410447", 0x6B2124EF, 0x3079E0, 0x3198A0, 0x30BD80, 0x9CE8D0, 0x9C94B0, 0x305EE0, 0x371FD0, 0x399FF8, 0x3C2020,
            0x3EA048, 0x3176F0, 0x467890, 0x31D8D0, 0x320E30, 0x44EDE0, 0x2BA8E0, 0x838, 0x9C6710, 0x30FC00, 0x30FCC4, 0x3A72A0,
            0x30FC70 },
    };

    // nullptr: a build that is not in the table.
    inline const Build* Find(const MinimapImage::ImageView& image)
    {
        IMAGE_DOS_HEADER dos{};
        IMAGE_NT_HEADERS64 nt{};
        if (!image.ReadRva(0, dos) || !image.ReadRva(static_cast<std::uint64_t>(dos.e_lfanew), nt))
            return nullptr;
        for (const Build& build : kBuilds)
        {
            if (build.timestamp == nt.FileHeader.TimeDateStamp)
                return &build;
        }
        return nullptr;
    }

    inline const char* Name(const Build* build)
    {
        return build != nullptr ? build->name : "unknown (add it to exe_builds.h)";
    }

    // The builds of the table that no exe copy in `seen` was (comma-separated), "" if none. The
    // tests fail unless every build is covered, so leaving out a copy is never a silent skip.
    inline std::string Missing(const std::vector<const Build*>& seen)
    {
        std::string missing;
        for (const Build& build : kBuilds)
        {
            if (std::find(seen.begin(), seen.end(), &build) == seen.end())
                missing += (missing.empty() ? "" : ", ") + std::string(build.name);
        }
        return missing;
    }

    // Release runs give every exe copy; "--no-exe" alone is the explicit run without them.
    inline bool NoExe(int argc, wchar_t** argv)
    {
        return argc == 2 && std::wstring(argv[1]) == L"--no-exe";
    }

    // The template parameters are the modules' layouts, so a tool only needs the modules it uses.
    template <class Layout> bool MarkersMatch(const Build* b, const Layout& l)
    {
        return b != nullptr && l.clearRva == b->clear && l.replicateRva == b->replicate && l.customRva == b->custom &&
            l.iterInitRva == b->iterInit && l.allocatorRva == b->allocator && l.mainHeader == b->mainList &&
            l.customHeader == b->customList && l.extraHeader == b->extraList && l.deathHeader == b->deathList &&
            l.customAvailable && l.stride == 0xA0 && l.positionOffset == 0x10 && l.keyOffset == 0x30 && l.visibilityOffset == 0x34;
    }

    template <class Layout> bool WaypointMatches(const Build* b, const Layout& l)
    {
        return b != nullptr && l.systemRva == b->waypoints && l.iterInitRva == b->iterInit && l.arrayOffset == b->playerArray &&
            l.stride == 0x240 && l.positionOffset == 0x50 && l.flagOffset == 0x68;
    }

    template <class Layout> bool AltarsMatch(const Build* b, const Layout& l)
    {
        return b != nullptr && l.uiBaseNameRva == b->uiBaseName && l.updateRva == b->updateBases && l.listOffset == b->baseList &&
            l.baseStride == 0xBC8 && l.subData == 0x28 && l.subCount == 0x30 && l.subCap == 0x38 && l.elementStride == 0x48 &&
            l.levelOffset == 0x20 && l.positionOffset == 0x28;
    }

    template <class Plan> bool FogMatches(const Build* b, const Plan& p)
    {
        return b != nullptr && p.systemRva == b->fogSystem && p.callRva == b->fogCall && p.revealRva == b->reveal;
    }

    // Bytes of a loaded exe copy (storage of LoadImageFromFile), restored at the end of the scope.
    class Patch
    {
    public:
        Patch(std::vector<std::uint8_t>& image, std::uint64_t rva, const std::vector<std::uint8_t>& bytes)
            : m_image(image), m_rva(static_cast<std::size_t>(rva)),
              m_saved(image.begin() + m_rva, image.begin() + m_rva + bytes.size())
        {
            std::copy(bytes.begin(), bytes.end(), m_image.begin() + m_rva);
        }
        ~Patch() { std::copy(m_saved.begin(), m_saved.end(), m_image.begin() + m_rva); }
        Patch(const Patch&) = delete;
        Patch& operator=(const Patch&) = delete;

    private:
        std::vector<std::uint8_t>& m_image;
        std::size_t m_rva;
        std::vector<std::uint8_t> m_saved;
    };

    inline std::vector<std::uint8_t> U32(std::uint32_t value)
    {
        return { static_cast<std::uint8_t>(value), static_cast<std::uint8_t>(value >> 8),
            static_cast<std::uint8_t>(value >> 16), static_cast<std::uint8_t>(value >> 24) };
    }
}
