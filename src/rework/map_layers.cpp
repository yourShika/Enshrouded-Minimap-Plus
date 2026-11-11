#include "pch.h"

#include "map_layers.h"

#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <utility>

#include "map_coords.h"

namespace MinimapLayers
{
    namespace
    {
        // Largest accepted file: 2560^2 texels * 2 bytes + header. Checked before allocating.
        constexpr std::uint64_t kMaxFileBytes = kHeaderSize + 2ull * 2560ull * 2560ull;

        const std::array<std::uint32_t, 256>& CrcTable()
        {
            static const std::array<std::uint32_t, 256> table = [] {
                std::array<std::uint32_t, 256> t{};
                for (std::uint32_t n = 0; n < 256; ++n)
                {
                    std::uint32_t c = n;
                    for (int k = 0; k < 8; ++k)
                        c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
                    t[n] = c;
                }
                return t;
            }();
            return table;
        }

        // Explicit little-endian decoding, so the format does not depend on the host.
        std::uint16_t ReadU16(const std::uint8_t* p)
        {
            return static_cast<std::uint16_t>(p[0] | (p[1] << 8));
        }

        std::uint32_t ReadU32(const std::uint8_t* p)
        {
            return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) |
                (static_cast<std::uint32_t>(p[2]) << 16) | (static_cast<std::uint32_t>(p[3]) << 24);
        }

        float ReadF32(const std::uint8_t* p)
        {
            const std::uint32_t bits = ReadU32(p);
            float value = 0.0f;
            std::memcpy(&value, &bits, sizeof(value));
            return value;
        }

        std::string Hex32(std::uint32_t value)
        {
            char text[16] = {};
            std::snprintf(text, sizeof(text), "0x%08X", value);
            return text;
        }

        // Header fields shared by both formats: magic, square size, world size, flags.
        bool ValidateCommonHeader(const std::uint8_t* data, std::size_t size, const char (&magic)[8],
            std::uint32_t& layerSize, float& worldSize, std::string& error)
        {
            if (data == nullptr || size < kHeaderSize)
            {
                error = "file too small (" + std::to_string(size) + " bytes)";
                return false;
            }
            if (std::memcmp(data, magic, sizeof(magic)) != 0)
            {
                error = "bad magic (expected " + std::string(magic, sizeof(magic)) + ")";
                return false;
            }
            const std::uint32_t width = ReadU32(data + 8);
            const std::uint32_t height = ReadU32(data + 12);
            if (width != height || !IsSupportedLayerSize(width))
            {
                error = "unsupported size " + std::to_string(width) + "x" + std::to_string(height);
                return false;
            }
            worldSize = ReadF32(data + 16);
            if (!(worldSize == kExpectedWorldSize))
            {
                error = "world size is not 10240";
                return false;
            }
            const std::uint32_t flags = ReadU32(data + 24);
            if ((flags & kFlagRowZeroIsNorth) == 0)
            {
                error = "rows are not north-up (flags " + Hex32(flags) + ")";
                return false;
            }
            layerSize = width;
            return true;
        }

        bool ValidatePayloadCrc(const std::uint8_t* data, std::size_t size, std::string& error)
        {
            const std::uint32_t stored = ReadU32(data + 28);
            const std::uint32_t computed = Crc32(data + kHeaderSize, size - kHeaderSize);
            if (stored != computed)
            {
                error = "crc mismatch (stored " + Hex32(stored) + ", computed " + Hex32(computed) + ")";
                return false;
            }
            return true;
        }

        bool ReadWholeFile(const std::string& path, std::vector<std::uint8_t>& bytes, std::string& error)
        {
            std::ifstream file(path, std::ios::binary | std::ios::ate);
            if (!file)
            {
                error = "cannot open file";
                return false;
            }
            const std::streamoff length = file.tellg();
            if (length < 0)
            {
                error = "cannot determine file size";
                return false;
            }
            if (static_cast<std::uint64_t>(length) > kMaxFileBytes)
            {
                error = "file too large (" + std::to_string(static_cast<long long>(length)) + " bytes)";
                return false;
            }
            bytes.resize(static_cast<std::size_t>(length));
            file.seekg(0, std::ios::beg);
            if (!bytes.empty() && !file.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size())))
            {
                error = "read failed";
                return false;
            }
            return true;
        }
    }

    std::uint32_t Crc32(const void* data, std::size_t size, std::uint32_t seed)
    {
        const auto& table = CrcTable();
        const auto* bytes = static_cast<const std::uint8_t*>(data);
        std::uint32_t c = seed ^ 0xFFFFFFFFu;
        for (std::size_t i = 0; i < size; ++i)
            c = table[(c ^ bytes[i]) & 0xFFu] ^ (c >> 8);
        return c ^ 0xFFFFFFFFu;
    }

    bool IsSupportedLayerSize(std::uint32_t size)
    {
        return size == 640 || size == 1280 || size == 2560;
    }

    bool ParseShroudLayer(const std::uint8_t* data, std::size_t size, ShroudLayer& out, std::string& error)
    {
        std::uint32_t layerSize = 0;
        float worldSize = 0.0f;
        if (!ValidateCommonHeader(data, size, kShroudMagic, layerSize, worldSize, error))
            return false;

        const std::uint32_t planes = ReadU32(data + 20);
        if (planes != kShroudPlaneCount)
        {
            error = "plane count " + std::to_string(planes) + " (expected 2)";
            return false;
        }
        const std::size_t texels = static_cast<std::size_t>(layerSize) * layerSize;
        if (size != kHeaderSize + texels * kShroudPlaneCount)
        {
            error = "file size " + std::to_string(size) + " (expected " + std::to_string(kHeaderSize + texels * kShroudPlaneCount) + ")";
            return false;
        }
        if (!ValidatePayloadCrc(data, size, error))
            return false;

        const std::uint8_t* level = data + kHeaderSize;
        for (std::size_t i = 0; i < texels; ++i)
        {
            if (level[i] > kLevelMax && level[i] != kLevelOutside)
            {
                error = "invalid level " + std::to_string(level[i]) + " at texel " + std::to_string(i);
                return false;
            }
        }

        // Build fully before touching `out`, so a failed reload keeps the previous layer.
        ShroudLayer layer;
        layer.size = layerSize;
        layer.worldSize = worldSize;
        layer.level.assign(level, level + texels);
        layer.edge.assign(level + texels, level + 2 * texels);
        out = std::move(layer);
        error.clear();
        return true;
    }

    bool ParseHeightLayer(const std::uint8_t* data, std::size_t size, HeightLayer& out, std::string& error)
    {
        std::uint32_t layerSize = 0;
        float worldSize = 0.0f;
        if (!ValidateCommonHeader(data, size, kHeightMagic, layerSize, worldSize, error))
            return false;

        const std::size_t texels = static_cast<std::size_t>(layerSize) * layerSize;
        if (size != kHeaderSize + texels * 2)
        {
            error = "file size " + std::to_string(size) + " (expected " + std::to_string(kHeaderSize + texels * 2) + ")";
            return false;
        }
        if (!ValidatePayloadCrc(data, size, error))
            return false;

        const std::uint16_t headerMin = ReadU16(data + 20);
        const std::uint16_t headerMax = ReadU16(data + 22);
        HeightLayer layer;
        layer.size = layerSize;
        layer.worldSize = worldSize;
        layer.values.resize(texels);
        std::uint16_t minValue = 0xFFFF;
        std::uint16_t maxValue = 0;
        const std::uint8_t* payload = data + kHeaderSize;
        for (std::size_t i = 0; i < texels; ++i)
        {
            const std::uint16_t v = ReadU16(payload + i * 2);
            layer.values[i] = v;
            if (v < minValue)
                minValue = v;
            if (v > maxValue)
                maxValue = v;
        }
        if (minValue != headerMin || maxValue != headerMax)
        {
            error = "min/max mismatch (header " + std::to_string(headerMin) + "/" + std::to_string(headerMax) +
                ", data " + std::to_string(minValue) + "/" + std::to_string(maxValue) + ")";
            return false;
        }
        // The renderer normalises by (max - min); a flat layer has no contours to draw.
        if (minValue >= maxValue)
        {
            error = "flat height layer";
            return false;
        }

        layer.minValue = minValue;
        layer.maxValue = maxValue;
        out = std::move(layer);
        error.clear();
        return true;
    }

    bool LoadShroudLayer(const std::string& path, ShroudLayer& out, std::string& error)
    {
        std::vector<std::uint8_t> bytes;
        if (!ReadWholeFile(path, bytes, error))
            return false;
        return ParseShroudLayer(bytes.data(), bytes.size(), out, error);
    }

    bool LoadHeightLayer(const std::string& path, HeightLayer& out, std::string& error)
    {
        std::vector<std::uint8_t> bytes;
        if (!ReadWholeFile(path, bytes, error))
            return false;
        return ParseHeightLayer(bytes.data(), bytes.size(), out, error);
    }

    std::uint8_t ShroudLevelAt(const ShroudLayer& layer, float worldX, float worldZ)
    {
        const std::size_t texels = static_cast<std::size_t>(layer.size) * layer.size;
        if (layer.size == 0 || layer.level.size() != texels)
            return kLevelOutside;

        std::uint32_t column = 0;
        std::uint32_t row = 0;
        if (!MinimapCoords::WorldToTexel(worldX, worldZ, layer.size, column, row))
            return kLevelOutside;
        return layer.level[static_cast<std::size_t>(row) * layer.size + column];
    }
}
