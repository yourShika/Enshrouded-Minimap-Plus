// validate_fog: read-only check of the live fog-of-war path (docs/pergament-rework.md, 5.5).
//
//   validate_fog.exe [--exe <enshrouded.exe>] [--out fog.png] [--raw fog.raw]
//                    [--overlay assets\embervale_realmap_1280.rgba] [--compare old.raw]
//                    [--player x,z] [--object 0xADDR]
//
// 1. Resolves the reveal hook plan with MinimapFog::ResolveHookPlan (exe file or live image copy).
// 2. Finds the FogOfWar object by its 16-byte signature in private RW memory, validates it with
//    MinimapFog::ValidateHeader and de-tiles it with MinimapFog::DetileMask (the mod's own code).
// 3. Prints statistics and writes the mask as PNG/raw plus an optional overlay on the realmap.
// The game is opened with PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_VM_READ only.
//
// Exit codes: 0 ok, 2 game not running, 3 resolve failed, 4 no valid object.

#include "common/game_process.h"
#include "common/png_write.h"
#include "rework/live_fog.h"
#include "rework/map_coords.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <set>
#include <string>
#include <vector>

namespace
{
    constexpr std::uint32_t kSize = MinimapFog::kMaskSize;
    constexpr std::size_t kMaskBytes = static_cast<std::size_t>(kSize) * kSize;
    constexpr std::size_t kTileBytes = static_cast<std::size_t>(MinimapFog::kTilesPerAxis) * MinimapFog::kTilesPerAxis *
        MinimapFog::kTileSize * MinimapFog::kTileSize;

    struct Options
    {
        std::wstring exe, out, raw, overlay, compare;
        bool hasPlayer = false;
        float playerX = 0.0f, playerZ = 0.0f;
        std::uint64_t object = 0;
    };

    struct FoundObject
    {
        std::uint64_t address = 0;
        MinimapFog::FogObjectHeader header{};
        std::vector<std::uint8_t> mask;
    };

    std::string Narrow(const std::wstring& text)
    {
        std::string result;
        for (wchar_t c : text)
            result.push_back(c < 128 ? static_cast<char>(c) : '?');
        return result;
    }

    bool ParseOptions(int argc, wchar_t** argv, Options& options)
    {
        for (int i = 1; i < argc; ++i)
        {
            const std::wstring arg = argv[i];
            const bool hasValue = i + 1 < argc;
            if (arg == L"--exe" && hasValue) options.exe = argv[++i];
            else if (arg == L"--out" && hasValue) options.out = argv[++i];
            else if (arg == L"--raw" && hasValue) options.raw = argv[++i];
            else if (arg == L"--overlay" && hasValue) options.overlay = argv[++i];
            else if (arg == L"--compare" && hasValue) options.compare = argv[++i];
            else if (arg == L"--player" && hasValue)
            {
                if (swscanf_s(argv[++i], L"%f,%f", &options.playerX, &options.playerZ) != 2)
                    return false;
                options.hasPlayer = true;
            }
            else if (arg == L"--object" && hasValue)
                options.object = std::wcstoull(argv[++i], nullptr, 16);
            else
                return false;
        }
        return true;
    }

    bool ReadFile(const std::wstring& path, std::vector<std::uint8_t>& data)
    {
        data.clear();
        FILE* file = nullptr;
        if (_wfopen_s(&file, path.c_str(), L"rb") != 0 || file == nullptr)
            return false;
        std::uint8_t buffer[1 << 16];
        for (std::size_t got; (got = std::fread(buffer, 1, sizeof(buffer), file)) != 0;)
            data.insert(data.end(), buffer, buffer + got);
        std::fclose(file);
        return true;
    }

    bool WriteFile(const std::wstring& path, const std::uint8_t* data, std::size_t size)
    {
        FILE* file = nullptr;
        if (_wfopen_s(&file, path.c_str(), L"wb") != 0 || file == nullptr)
            return false;
        const bool ok = std::fwrite(data, 1, size, file) == size;
        return std::fclose(file) == 0 && ok;
    }

    std::string HexBytes(const std::uint8_t* bytes, std::size_t count)
    {
        std::string text;
        char part[4];
        for (std::size_t i = 0; i < count; ++i)
        {
            std::snprintf(part, sizeof(part), i + 1 < count ? "%02X " : "%02X", bytes[i]);
            text += part;
        }
        return text;
    }

    bool ResolveAndPrint(const char* source, const MinimapImage::ImageView& image, MinimapFog::HookPlan& plan)
    {
        std::string failure;
        const bool ok = MinimapFog::ResolveHookPlan(image, plan, failure);
        if (!ok)
        {
            std::printf("[%s] resolve FAILED: %s\n", source, failure.c_str());
            return false;
        }
        std::printf("[%s] fog_of_war=0x%llX  reveal call pattern=0x%llX (E8 at 0x%llX)  reveal=0x%llX\n", source,
            static_cast<unsigned long long>(plan.systemRva), static_cast<unsigned long long>(plan.callRva - 4),
            static_cast<unsigned long long>(plan.callRva), static_cast<unsigned long long>(plan.revealRva));
        std::printf("[%s] prologue (%zu bytes): %s\n", source, MinimapFog::kPrologueSize,
            HexBytes(plan.prologue, MinimapFog::kPrologueSize).c_str());
        const bool expected = plan.systemRva == 0x30C670 && plan.callRva == 0x30C734 && plan.revealRva == 0x3A2780;
        std::printf("[%s] matches build 26404966 values: %s\n", source, expected ? "yes" : "no (different build?)");
        const auto shellcode = MinimapImage::BuildEntryHookShellcodeSaveXmm(plan.prologue, MinimapFog::kPrologueSize);
        std::printf("[%s] save-xmm entry stub: %zu bytes, handler imm at %zu, jmp at %zu\n", source, shellcode.size(),
            MinimapImage::kSaveXmmHandlerImmOffset, shellcode.size() - 5);
        return true;
    }

    std::vector<std::uint64_t> ScanForSignature(const MinimapTools::GameProcess& process)
    {
        const auto regions = MinimapTools::EnumerateRegions(process, true);
        std::uint64_t totalBytes = 0;
        for (const auto& region : regions)
            totalBytes += region.size;
        std::printf("scanning %zu private RW regions, %.2f GiB ...\n", regions.size(),
            static_cast<double>(totalBytes) / (1024.0 * 1024.0 * 1024.0));

        std::uint64_t signatureLow = 0, signatureHigh = 0;
        std::memcpy(&signatureLow, MinimapFog::kObjectSignature, 8);
        std::memcpy(&signatureHigh, MinimapFog::kObjectSignature + 8, 8);
        std::set<std::uint64_t> hits;
        const auto started = std::chrono::steady_clock::now();
        MinimapTools::ForEachRegionChunk(process, regions, [&](std::uint64_t address, const std::uint8_t* bytes, std::size_t count)
        {
            for (std::size_t offset = 0; offset + 16 <= count; offset += 8)
            {
                std::uint64_t low = 0;
                std::memcpy(&low, bytes + offset, 8);
                if (low != signatureLow)
                    continue;
                std::uint64_t high = 0;
                std::memcpy(&high, bytes + offset + 8, 8);
                if (high == signatureHigh)
                    hits.insert(address + offset);
            }
        });
        const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
        std::printf("signature hits: %zu in %.1f s\n", hits.size(), seconds);
        return std::vector<std::uint64_t>(hits.begin(), hits.end());
    }

    bool ReadObject(const MinimapTools::GameProcess& process, std::uint64_t address, FoundObject& found, std::string& failure)
    {
        found = FoundObject{};
        found.address = address;
        if (!MinimapTools::ReadRemote(process, address, &found.header, sizeof(found.header)))
        {
            failure = "header unreadable";
            return false;
        }
        if (!MinimapFog::ValidateHeader(found.header, failure))
            return false;
        std::vector<std::uint8_t> tiles(kTileBytes);
        if (!MinimapTools::ReadRemote(process, found.header.tiles, tiles.data(), tiles.size()))
        {
            failure = "tiles unreadable";
            return false;
        }
        MinimapFog::FogObjectHeader again{};
        if (!MinimapTools::ReadRemote(process, address, &again, sizeof(again)) || again.tiles != found.header.tiles ||
            again.tilesX != found.header.tilesX || again.tilesY != found.header.tilesY)
        {
            failure = "object changed during the read";
            return false;
        }
        found.mask.assign(kMaskBytes, 0);
        MinimapFog::DetileMask(tiles.data(), found.header.tilesX, found.header.tilesY, found.mask.data());
        return true;
    }

    void PrintStatistics(const FoundObject& found, const Options& options)
    {
        const auto& header = found.header;
        std::printf("object 0x%llX: size=%.1fx%.1f tiles=%ux%u tileCount=%llu tiles=0x%llX%s dirtyBits=0x%llX dirtyCount=%u\n",
            static_cast<unsigned long long>(found.address), header.sizeX, header.sizeZ, header.tilesX, header.tilesY,
            static_cast<unsigned long long>(header.tileCount), static_cast<unsigned long long>(header.tiles),
            header.tiles == found.address + 0x98 ? " (== obj+0x98)" : " (!= obj+0x98, info only)",
            static_cast<unsigned long long>(header.dirtyBits), header.dirtyCount);

        std::size_t nonzero = 0, full = 0;
        std::uint32_t minX = kSize, minY = kSize, maxX = 0, maxY = 0;
        for (std::uint32_t y = 0; y < kSize; ++y)
        {
            for (std::uint32_t x = 0; x < kSize; ++x)
            {
                const std::uint8_t value = found.mask[static_cast<std::size_t>(y) * kSize + x];
                if (value == 0)
                    continue;
                ++nonzero;
                full += value == 255 ? 1 : 0;
                minX = x < minX ? x : minX;
                minY = y < minY ? y : minY;
                maxX = x > maxX ? x : maxX;
                maxY = y > maxY ? y : maxY;
            }
        }
        std::printf("revealed: nonzero=%zu (%.2f%%) full(255)=%zu\n", nonzero, 100.0 * nonzero / kMaskBytes, full);
        if (nonzero != 0)
        {
            const float texel = MinimapCoords::kWorldUnitsPerTexel;
            std::printf("revealed bbox px: x %u..%u, y %u..%u (row 0 = north)\n", minX, maxX, minY, maxY);
            std::printf("revealed bbox world: x %.0f..%.0f, z %.0f..%.0f\n", minX * texel, (maxX + 1) * texel,
                MinimapCoords::kWorldSize - (maxY + 1) * texel, MinimapCoords::kWorldSize - minY * texel);
        }

        if (options.hasPlayer)
        {
            std::uint32_t column = 0, row = 0;
            if (!MinimapCoords::WorldToTexel(options.playerX, options.playerZ, kSize, column, row))
            {
                std::printf("player (%.1f, %.1f) is outside the world\n", options.playerX, options.playerZ);
                return;
            }
            const std::uint8_t value = found.mask[static_cast<std::size_t>(row) * kSize + column];
            // Orientation check: the same position with the vertical axis flipped (old wrong convention).
            const std::uint32_t flippedRow = static_cast<std::uint32_t>(options.playerZ / MinimapCoords::kWorldSize * kSize);
            const std::uint8_t flipped = flippedRow < kSize ? found.mask[static_cast<std::size_t>(flippedRow) * kSize + column] : 0;
            // Share of revealed pixels within 100 world units (12.5 px) around the player.
            std::size_t inside = 0, revealedInside = 0;
            for (int dy = -13; dy <= 13; ++dy)
            {
                for (int dx = -13; dx <= 13; ++dx)
                {
                    if (dx * dx + dy * dy > 12 * 12)
                        continue;
                    const int x = static_cast<int>(column) + dx;
                    const int y = static_cast<int>(row) + dy;
                    if (x < 0 || y < 0 || x >= static_cast<int>(kSize) || y >= static_cast<int>(kSize))
                        continue;
                    ++inside;
                    revealedInside += found.mask[static_cast<std::size_t>(y) * kSize + x] >= 128 ? 1 : 0;
                }
            }
            std::printf("player (%.1f, %.1f) -> pixel (%u, %u): value=%u | flipped-row pixel (%u, %u): value=%u | "
                "revealed(>=128) within 100 units: %zu/%zu\n", options.playerX, options.playerZ, column, row, value,
                column, flippedRow, flipped, revealedInside, inside);
        }
    }

    void DrawPlayer(std::vector<std::uint8_t>& rgb, const Options& options)
    {
        std::uint32_t column = 0, row = 0;
        if (!options.hasPlayer || !MinimapCoords::WorldToTexel(options.playerX, options.playerZ, kSize, column, row))
            return;
        for (int dy = -7; dy <= 7; ++dy)
        {
            for (int dx = -7; dx <= 7; ++dx)
            {
                const int distance2 = dx * dx + dy * dy;
                if (distance2 < 25 || distance2 > 49)
                    continue; // ring of radius 5..7 px, the centre stays visible
                const int x = static_cast<int>(column) + dx;
                const int y = static_cast<int>(row) + dy;
                if (x < 0 || y < 0 || x >= static_cast<int>(kSize) || y >= static_cast<int>(kSize))
                    continue;
                std::uint8_t* pixel = &rgb[(static_cast<std::size_t>(y) * kSize + x) * 3];
                pixel[0] = 255;
                pixel[1] = 32;
                pixel[2] = 32;
            }
        }
    }

    bool WriteOverlay(const FoundObject& found, const Options& options)
    {
        std::vector<std::uint8_t> realmap;
        if (!ReadFile(options.overlay, realmap) || realmap.size() != kMaskBytes * 4)
        {
            std::printf("overlay: cannot read a 1280x1280 RGBA realmap from %s\n", Narrow(options.overlay).c_str());
            return false;
        }
        std::vector<std::uint8_t> rgb(kMaskBytes * 3);
        for (std::size_t i = 0; i < kMaskBytes; ++i)
        {
            const float factor = 0.25f + 0.75f * (found.mask[i] / 255.0f);
            for (int c = 0; c < 3; ++c)
                rgb[i * 3 + c] = static_cast<std::uint8_t>(std::lround(realmap[i * 4 + c] * factor));
        }
        DrawPlayer(rgb, options);
        std::wstring path = options.out.empty() ? L"fog_overlay.png" : options.out;
        const std::size_t dot = path.find_last_of(L'.');
        path = (dot == std::wstring::npos ? path : path.substr(0, dot)) + L"_overlay.png";
        const bool ok = MinimapTools::WritePng(path, kSize, kSize, 3, rgb.data());
        std::printf("overlay png: %s %s\n", Narrow(path).c_str(), ok ? "written" : "FAILED");

        // Crop around the explored area (+64 px) for a closer look.
        std::uint32_t minX = kSize, minY = kSize, maxX = 0, maxY = 0;
        for (std::uint32_t y = 0; y < kSize; ++y)
            for (std::uint32_t x = 0; x < kSize; ++x)
                if (found.mask[static_cast<std::size_t>(y) * kSize + x] != 0)
                {
                    minX = x < minX ? x : minX;
                    minY = y < minY ? y : minY;
                    maxX = x > maxX ? x : maxX;
                    maxY = y > maxY ? y : maxY;
                }
        if (minX > maxX)
            return ok;
        minX = minX > 64 ? minX - 64 : 0;
        minY = minY > 64 ? minY - 64 : 0;
        maxX = maxX + 64 < kSize ? maxX + 64 : kSize - 1;
        maxY = maxY + 64 < kSize ? maxY + 64 : kSize - 1;
        const std::uint32_t width = maxX - minX + 1, height = maxY - minY + 1;
        std::vector<std::uint8_t> crop(static_cast<std::size_t>(width) * height * 3);
        for (std::uint32_t y = 0; y < height; ++y)
            std::memcpy(&crop[static_cast<std::size_t>(y) * width * 3],
                &rgb[(static_cast<std::size_t>(minY + y) * kSize + minX) * 3], static_cast<std::size_t>(width) * 3);
        const std::wstring cropPath = path.substr(0, path.size() - 4) + L"_crop.png";
        const bool cropOk = MinimapTools::WritePng(cropPath, width, height, 3, crop.data());
        std::printf("overlay crop: %s (%ux%u at px %u,%u) %s\n", Narrow(cropPath).c_str(), width, height, minX, minY,
            cropOk ? "written" : "FAILED");
        return ok && cropOk;
    }

    void Compare(const FoundObject& found, const std::wstring& path)
    {
        std::vector<std::uint8_t> old;
        if (!ReadFile(path, old) || old.size() != kMaskBytes)
        {
            std::printf("compare: %s is not a raw 1280x1280 mask\n", Narrow(path).c_str());
            return;
        }
        std::size_t higher = 0, lower = 0, equal = 0;
        for (std::size_t i = 0; i < kMaskBytes; ++i)
        {
            if (found.mask[i] > old[i]) ++higher;
            else if (found.mask[i] < old[i]) ++lower;
            else ++equal;
        }
        std::printf("compare vs %s: higher=%zu lower=%zu equal=%zu -> %s\n", Narrow(path).c_str(), higher, lower, equal,
            lower == 0 ? "ok (fog only grows)" : "UNEXPECTED: live is lower somewhere");
    }
}

int wmain(int argc, wchar_t** argv)
{
    Options options;
    if (!ParseOptions(argc, argv, options))
    {
        std::printf("usage: validate_fog.exe [--exe <enshrouded.exe>] [--out fog.png] [--raw fog.raw]\n"
            "                        [--overlay embervale_realmap_1280.rgba] [--compare old.raw]\n"
            "                        [--player x,z] [--object 0xADDR]\n");
        return 1;
    }

    // ---- 1. resolve --------------------------------------------------------------
    if (!options.exe.empty())
    {
        std::vector<std::uint8_t> storage;
        MinimapImage::ImageView view;
        std::string error;
        if (!MinimapTools::LoadImageFromFile(options.exe.c_str(), storage, view, error))
        {
            std::printf("exe: %s\n", error.c_str());
            return 3;
        }
        MinimapFog::HookPlan plan;
        return ResolveAndPrint("file", view, plan) ? 0 : 3;
    }

    MinimapTools::GameProcess process;
    std::string error;
    if (!MinimapTools::OpenGameProcess(L"enshrouded.exe", process, error))
    {
        std::printf("game: %s\n", error.c_str());
        return 2;
    }
    std::printf("game pid=%lu image=0x%llX size=0x%zX (read-only handle)\n", process.pid,
        static_cast<unsigned long long>(process.imageBase), process.imageSize);

    bool resolved = false;
    MinimapFog::HookPlan plan;
    if (MinimapTools::CopyMainImage(process))
    {
        const MinimapImage::ImageView live = MinimapTools::ImageViewOf(process);
        resolved = ResolveAndPrint("live", live, plan);
        if (!resolved)
        {
            // A mod that already hooks the reveal function changes its live prologue;
            // the exe file on disk still shows whether the build itself resolves.
            wchar_t path[MAX_PATH] = {};
            DWORD length = MAX_PATH;
            std::vector<std::uint8_t> storage;
            MinimapImage::ImageView fileView;
            if (QueryFullProcessImageNameW(process.handle, 0, path, &length) &&
                MinimapTools::LoadImageFromFile(path, storage, fileView, error))
            {
                resolved = ResolveAndPrint("file", fileView, plan);
                if (resolved)
                {
                    const std::uint8_t* entry = live.At(plan.revealRva, MinimapFog::kPrologueSize);
                    std::printf("[live] reveal entry bytes now: %s (live code differs from the exe file; hook already installed?)\n",
                        entry != nullptr ? HexBytes(entry, MinimapFog::kPrologueSize).c_str() : "unreadable");
                }
            }
        }
    }
    else
        std::printf("[live] main image copy failed\n");

    // ---- 2. find the live object -------------------------------------------------
    std::vector<std::uint64_t> hits;
    if (options.object != 0)
        hits.push_back(options.object);
    else
        hits = ScanForSignature(process);

    std::vector<FoundObject> valid;
    for (std::uint64_t address : hits)
    {
        FoundObject found;
        std::string failure;
        if (ReadObject(process, address, found, failure))
            valid.push_back(std::move(found));
        else
            std::printf("rejected 0x%llX: %s\n", static_cast<unsigned long long>(address), failure.c_str());
    }
    MinimapTools::CloseGameProcess(process);
    std::printf("valid FogOfWar objects: %zu%s\n", valid.size(), valid.size() == 1 ? " (expected 1)" : "");
    if (valid.empty())
        return 4;

    // ---- 3. output ---------------------------------------------------------------
    for (const FoundObject& found : valid)
        PrintStatistics(found, options);
    const FoundObject& chosen = valid.front();
    if (valid.size() > 1)
        std::printf("note: several valid objects; files are written for the first (0x%llX)\n",
            static_cast<unsigned long long>(chosen.address));

    if (!options.out.empty())
        std::printf("mask png: %s %s\n", Narrow(options.out).c_str(),
            MinimapTools::WritePng(options.out, kSize, kSize, 1, chosen.mask.data()) ? "written" : "FAILED");
    if (!options.raw.empty())
        std::printf("mask raw: %s %s\n", Narrow(options.raw).c_str(),
            WriteFile(options.raw, chosen.mask.data(), chosen.mask.size()) ? "written" : "FAILED");
    if (!options.overlay.empty())
        WriteOverlay(chosen, options);
    if (!options.compare.empty())
        Compare(chosen, options.compare);

    return resolved ? 0 : 3;
}
