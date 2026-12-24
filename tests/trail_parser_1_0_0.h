// The trail file parser of release 1.0.0 (tag v1.0.0, src/rework/cave_map.cpp), copied unchanged with
// the limits it had. The tests use it to prove what a user who goes back to 1.0.0 gets. Do not edit.
#pragma once

#include "../src/rework/cave_map.h"
#include "../src/rework/map_layers.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>

namespace Trails100
{
    using MinimapCaveMap::Chunk;
    using MinimapCaveMap::Exit;
    using MinimapCaveMap::ExitPortal;
    using MinimapCaveMap::ParseStatus;
    using MinimapCaveMap::Stair;

    constexpr std::size_t kMaxChunks = 4096, kMaxStairs = 512, kMaxExits = 256;
    constexpr std::uint32_t kFileVersion = 1, kHeaderSize = 64, kChunkRecord = 136, kStairRecord = 16, kExitRecord = 16;
    constexpr int kChunkLimit = 700, kBandLimit = 2000;

    // Takes the records as they are in the file.
    struct TrailStore
    {
        std::vector<Chunk> chunks;
        std::vector<Stair> stairs;
        std::vector<Exit> exits;
        void Clear() { chunks.clear(); stairs.clear(); exits.clear(); }
        void AddLoadedChunk(const Chunk& c) { chunks.push_back(c); }
        void AddLoadedStair(const Stair& s) { stairs.push_back(s); }
        void AddLoadedExit(const Exit& e) { exits.push_back(e); }
        void SetDirty(bool) {}
    };

    inline std::uint16_t GetU16(const std::uint8_t* p) { return static_cast<std::uint16_t>(p[0] | (p[1] << 8)); }
    inline std::uint32_t GetU32(const std::uint8_t* p) { return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) | (static_cast<std::uint32_t>(p[2]) << 16) | (static_cast<std::uint32_t>(p[3]) << 24); }
    inline std::uint64_t GetU64(const std::uint8_t* p) { return static_cast<std::uint64_t>(GetU32(p)) | (static_cast<std::uint64_t>(GetU32(p + 4)) << 32); }
    inline float GetF32(const std::uint8_t* p) { const std::uint32_t v = GetU32(p); float f; std::memcpy(&f, &v, 4); return f; }
    inline bool Finite(float v) { return std::isfinite(v); }
    inline std::string Hex32(std::uint32_t v)
    {
        char text[16];
        std::snprintf(text, sizeof(text), "0x%08X", v);
        return text;
    }
    inline std::size_t FileSize(std::size_t chunks, std::size_t stairs, std::size_t exits)
    {
        return kHeaderSize + chunks * kChunkRecord + stairs * kStairRecord + exits * kExitRecord;
    }

    inline ParseStatus Parse(const std::uint8_t* data, std::size_t size, const std::string& key, TrailStore& out, std::string& error)
    {
        out.Clear();
        char text[160];
        if (data == nullptr || size < kHeaderSize)
        {
            std::snprintf(text, sizeof(text), "size %zu (want at least %u)", size, kHeaderSize);
            error = text;
            return ParseStatus::Invalid;
        }
        if (std::memcmp(data, "EMCAVE01", 8) != 0)
        {
            error = "bad magic";
            return ParseStatus::Invalid;
        }
        const std::uint32_t version = GetU32(data + 8);
        if (version > kFileVersion)
        {
            std::snprintf(text, sizeof(text), "version %u (newer mod)", version);
            error = text;
            return ParseStatus::Newer;
        }
        if (version != kFileVersion)
        {
            std::snprintf(text, sizeof(text), "version %u", version);
            error = text;
            return ParseStatus::Invalid;
        }
        if (GetU32(data + 12) != kHeaderSize)
        {
            std::snprintf(text, sizeof(text), "header size %u (want %u)", GetU32(data + 12), kHeaderSize);
            error = text;
            return ParseStatus::Invalid;
        }
        char stored[33] = {};
        std::memcpy(stored, data + 16, 32);
        bool padded = true;
        for (std::size_t i = std::strlen(stored); i < 32; ++i)
            padded = padded && data[16 + i] == 0;
        if (!padded || key.size() > 32 || key != stored)
        {
            error = "world key mismatch";
            return ParseStatus::Invalid;
        }
        const std::uint32_t chunks = GetU32(data + 48), stairs = GetU32(data + 52);
        const std::uint32_t exits = GetU16(data + 56);
        if (chunks > kMaxChunks || stairs > kMaxStairs || exits > kMaxExits || GetU16(data + 58) != 0)
        {
            std::snprintf(text, sizeof(text), "counts %u/%u/%u over the limits", chunks, stairs, exits);
            error = text;
            return ParseStatus::Invalid;
        }
        const std::size_t want = FileSize(chunks, stairs, exits);
        if (size != want)
        {
            std::snprintf(text, sizeof(text), "size %zu (want %zu)", size, want);
            error = text;
            return ParseStatus::Invalid;
        }
        const std::uint32_t storedCrc = GetU32(data + 60);
        std::uint32_t crc = MinimapLayers::Crc32(data, 60);
        crc = MinimapLayers::Crc32(data + kHeaderSize, size - kHeaderSize, crc);
        if (crc != storedCrc)
        {
            error = "crc mismatch (stored " + Hex32(storedCrc) + ", computed " + Hex32(crc) + ")";
            return ParseStatus::Invalid;
        }
        const std::uint8_t* p = data + kHeaderSize;
        for (std::uint32_t i = 0; i < chunks; ++i, p += kChunkRecord)
        {
            Chunk c;
            c.cx = static_cast<std::int16_t>(GetU16(p));
            c.cz = static_cast<std::int16_t>(GetU16(p + 2));
            c.band = static_cast<std::int16_t>(GetU16(p + 4));
            c.flags = GetU16(p + 6);
            if (c.cx < -kChunkLimit || c.cx > kChunkLimit || c.cz < -kChunkLimit || c.cz > kChunkLimit || c.band < -kBandLimit || c.band > kBandLimit)
            {
                std::snprintf(text, sizeof(text), "chunk %u out of range (%d/%d/%d)", i, c.cx, c.cz, c.band);
                error = text;
                out.Clear();
                return ParseStatus::Invalid;
            }
            for (int w = 0; w < 16; ++w)
                c.bits[w] = GetU64(p + 8 + 8 * w);
            out.AddLoadedChunk(c);
        }
        for (std::uint32_t i = 0; i < stairs; ++i, p += kStairRecord)
        {
            Stair s;
            s.x = GetF32(p); s.z = GetF32(p + 4); s.yLow = GetF32(p + 8); s.yHigh = GetF32(p + 12);
            if (!Finite(s.x) || !Finite(s.z) || !Finite(s.yLow) || !Finite(s.yHigh) || s.yLow > s.yHigh)
            {
                std::snprintf(text, sizeof(text), "stair %u invalid", i);
                error = text;
                out.Clear();
                return ParseStatus::Invalid;
            }
            out.AddLoadedStair(s);
        }
        for (std::uint32_t i = 0; i < exits; ++i, p += kExitRecord)
        {
            Exit e;
            e.x = GetF32(p); e.y = GetF32(p + 4); e.z = GetF32(p + 8); e.kind = p[12];
            if (!Finite(e.x) || !Finite(e.y) || !Finite(e.z) || e.kind > ExitPortal)
            {
                std::snprintf(text, sizeof(text), "exit %u invalid", i);
                error = text;
                out.Clear();
                return ParseStatus::Invalid;
            }
            out.AddLoadedExit(e);
        }
        out.SetDirty(false);
        error.clear();
        return ParseStatus::Ok;
    }
}
