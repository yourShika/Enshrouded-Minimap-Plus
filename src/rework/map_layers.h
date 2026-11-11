#pragma once

// Static map layers baked offline from the game's own world-map resource by
// tools/mapdata/extract_mapdata.js (docs/pergament-rework.md section 7):
//   embervale_shroud_1280.bin  "EMSHRD02": level plane + soft-edge plane
//   embervale_height_1280.u16  "EMHGT001": raw baseHeight (R16)
// Both are north-up (row 0 = z 10240, column 0 = x 0) with a 32-byte little-endian
// header whose CRC32 covers the payload. The loaders validate everything and fail
// with a one-line reason; the renderer then simply runs without shroud or contours.

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace MinimapLayers
{
    constexpr std::size_t kHeaderSize = 32;
    constexpr char kShroudMagic[8] = { 'E', 'M', 'S', 'H', 'R', 'D', '0', '2' };
    constexpr char kHeightMagic[8] = { 'E', 'M', 'H', 'G', 'T', '0', '0', '1' };
    constexpr std::uint32_t kFlagRowZeroIsNorth = 1u << 0;
    constexpr std::uint32_t kShroudPlaneCount = 2;
    constexpr float kExpectedWorldSize = 10240.0f;           // == MinimapCoords::kWorldSize

    constexpr std::uint8_t kLevelNone = 0;                   // no shroud
    constexpr std::uint8_t kLevelMax = 10;                   // 1..10 = shroud level
    constexpr std::uint8_t kLevelOutside = 15;               // outside the playable world

    struct ShroudLayer
    {
        std::uint32_t size = 0;
        float worldSize = 0;
        std::vector<std::uint8_t> level;                     // size*size, 0..10 or 15
        // size*size, 0 = zone border .. 255 = deep inside. The game's field is also high in the
        // outside area (level 15), so only use it together with a level of 1..10.
        std::vector<std::uint8_t> edge;
    };

    struct HeightLayer
    {
        std::uint32_t size = 0;
        float worldSize = 0;
        std::uint16_t minValue = 0, maxValue = 0;
        std::vector<std::uint16_t> values;                   // size*size raw baseHeight
    };

    // CRC-32 (IEEE 802.3, the zlib crc32). Chain calls by passing the previous result as seed.
    std::uint32_t Crc32(const void* data, std::size_t size, std::uint32_t seed = 0);

    // Only {640, 1280, 2560} are accepted; the GPU renderer itself requires 1280.
    bool IsSupportedLayerSize(std::uint32_t size);

    // File loaders (std::ifstream, binary). On failure `out` is left unchanged and `error`
    // holds a one-line reason such as "crc mismatch (stored 0x..., computed 0x...)".
    bool LoadShroudLayer(const std::string& path, ShroudLayer& out, std::string& error);
    bool LoadHeightLayer(const std::string& path, HeightLayer& out, std::string& error);

    // The same validation on a file image already in memory (used by the loaders and tests).
    bool ParseShroudLayer(const std::uint8_t* data, std::size_t size, ShroudLayer& out, std::string& error);
    bool ParseHeightLayer(const std::uint8_t* data, std::size_t size, HeightLayer& out, std::string& error);

    // Point sample of the level plane (nearest texel). kLevelOutside outside the world or
    // when the layer is not loaded.
    std::uint8_t ShroudLevelAt(const ShroudLayer& layer, float worldX, float worldZ);
}
