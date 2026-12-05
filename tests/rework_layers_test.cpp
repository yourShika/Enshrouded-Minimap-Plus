// Map layer loader tests (no game needed). From the repository root:
//   cl /nologo /O2 /EHsc /W4 /std:c++17 /I src tests\rework_layers_test.cpp src\rework\map_layers.cpp /Fe:build\tests\rework_layers_test.exe
//   build\tests\rework_layers_test.exe [repo root]
// Round-trips synthetic EMSHRD02/EMHGT001 files through the loader, checks every rejection
// path, and, when the shipped assets exist, loads them and checks the known texels.

#include "rework/map_layers.h"
#include "rework/map_coords.h"

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string>
#include <vector>

namespace
{
    int g_failures = 0;

#define CHECK(condition) \
    do { if (!(condition)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); ++g_failures; } } while (0)

    void PutU16(std::vector<std::uint8_t>& b, std::size_t at, std::uint16_t v)
    {
        b[at] = static_cast<std::uint8_t>(v);
        b[at + 1] = static_cast<std::uint8_t>(v >> 8);
    }

    void PutU32(std::vector<std::uint8_t>& b, std::size_t at, std::uint32_t v)
    {
        for (int i = 0; i < 4; ++i)
            b[at + i] = static_cast<std::uint8_t>(v >> (8 * i));
    }

    void PutF32(std::vector<std::uint8_t>& b, std::size_t at, float f)
    {
        std::uint32_t v = 0;
        std::memcpy(&v, &f, sizeof(v));
        PutU32(b, at, v);
    }

    void Reseal(std::vector<std::uint8_t>& b)
    {
        PutU32(b, 28, MinimapLayers::Crc32(b.data() + 32, b.size() - 32));
    }

    // Level plane: a deterministic pattern over 0..10 and 15; edge plane: low byte of the index.
    std::vector<std::uint8_t> MakeShroudFile(std::uint32_t n)
    {
        std::vector<std::uint8_t> b(32 + 2 * static_cast<std::size_t>(n) * n);
        std::memcpy(b.data(), MinimapLayers::kShroudMagic, 8);
        PutU32(b, 8, n);
        PutU32(b, 12, n);
        PutF32(b, 16, 10240.0f);
        PutU32(b, 20, 2);
        PutU32(b, 24, 1);
        const std::size_t texels = static_cast<std::size_t>(n) * n;
        for (std::size_t i = 0; i < texels; ++i)
        {
            const std::uint8_t lv = static_cast<std::uint8_t>(i % 12);
            b[32 + i] = lv == 11 ? 15 : lv;
            b[32 + texels + i] = static_cast<std::uint8_t>(i * 7);
        }
        Reseal(b);
        return b;
    }

    std::vector<std::uint8_t> MakeHeightFile(std::uint32_t n, std::uint16_t lo, std::uint16_t hi)
    {
        std::vector<std::uint8_t> b(32 + 2 * static_cast<std::size_t>(n) * n);
        std::memcpy(b.data(), MinimapLayers::kHeightMagic, 8);
        PutU32(b, 8, n);
        PutU32(b, 12, n);
        PutF32(b, 16, 10240.0f);
        PutU16(b, 20, lo);
        PutU16(b, 22, hi);
        PutU32(b, 24, 1);
        const std::size_t texels = static_cast<std::size_t>(n) * n;
        for (std::size_t i = 0; i < texels; ++i)
            PutU16(b, 32 + i * 2, static_cast<std::uint16_t>(lo + (i * 131) % (static_cast<std::size_t>(hi - lo) + 1)));
        PutU16(b, 32, lo);
        PutU16(b, 34, hi);
        Reseal(b);
        return b;
    }

    std::string WriteTemp(const std::string& name, const std::vector<std::uint8_t>& bytes)
    {
        const auto path = std::filesystem::temp_directory_path() / ("minimap_layers_test_" + name);
        std::ofstream file(path, std::ios::binary | std::ios::trunc);
        file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        return path.string();
    }

    bool ShroudRejects(const std::vector<std::uint8_t>& bytes, const char* expectedReasonPrefix)
    {
        MinimapLayers::ShroudLayer layer;
        layer.size = 77;                                   // sentinel: must survive a failed parse
        std::string error;
        const bool ok = MinimapLayers::ParseShroudLayer(bytes.data(), bytes.size(), layer, error);
        const bool reasonOk = error.rfind(expectedReasonPrefix, 0) == 0;
        if (ok || !reasonOk || layer.size != 77)
            std::printf("  shroud rejection: ok=%d error='%s' expected '%s'\n", ok ? 1 : 0, error.c_str(), expectedReasonPrefix);
        return !ok && reasonOk && layer.size == 77;
    }

    bool HeightRejects(const std::vector<std::uint8_t>& bytes, const char* expectedReasonPrefix)
    {
        MinimapLayers::HeightLayer layer;
        layer.size = 77;
        std::string error;
        const bool ok = MinimapLayers::ParseHeightLayer(bytes.data(), bytes.size(), layer, error);
        const bool reasonOk = error.rfind(expectedReasonPrefix, 0) == 0;
        if (ok || !reasonOk || layer.size != 77)
            std::printf("  height rejection: ok=%d error='%s' expected '%s'\n", ok ? 1 : 0, error.c_str(), expectedReasonPrefix);
        return !ok && reasonOk && layer.size == 77;
    }

    void TestCrc()
    {
        const char* text = "123456789";
        CHECK(MinimapLayers::Crc32(text, 9) == 0xCBF43926u);
        // Chaining equals one pass.
        CHECK(MinimapLayers::Crc32(text + 4, 5, MinimapLayers::Crc32(text, 4)) == 0xCBF43926u);
        CHECK(MinimapLayers::Crc32(text, 0) == 0u);
    }

    void TestShroudRoundTrip()
    {
        const std::vector<std::uint8_t> file = MakeShroudFile(640);
        const std::string path = WriteTemp("shroud.bin", file);
        MinimapLayers::ShroudLayer layer;
        std::string error;
        CHECK(MinimapLayers::LoadShroudLayer(path, layer, error));
        CHECK(error.empty());
        CHECK(layer.size == 640 && layer.worldSize == 10240.0f);
        CHECK(layer.level.size() == 640u * 640u && layer.edge.size() == 640u * 640u);
        CHECK(std::memcmp(layer.level.data(), file.data() + 32, layer.level.size()) == 0);
        CHECK(std::memcmp(layer.edge.data(), file.data() + 32 + layer.level.size(), layer.edge.size()) == 0);

        // Point sampling: texel (col, row) covers world x [col*16, +16), z (10240 - (row+1)*16, 10240 - row*16].
        const float texelWorld = 10240.0f / 640.0f;
        for (const auto& t : { std::pair<std::uint32_t, std::uint32_t>{ 0, 0 }, { 639, 0 }, { 0, 639 }, { 639, 639 }, { 123, 456 } })
        {
            const float x = (t.first + 0.5f) * texelWorld;
            const float z = 10240.0f - (t.second + 0.5f) * texelWorld;
            CHECK(MinimapLayers::ShroudLevelAt(layer, x, z) == layer.level[t.second * 640 + t.first]);
        }
        CHECK(MinimapLayers::ShroudLevelAt(layer, -1.0f, 100.0f) == MinimapLayers::kLevelOutside);
        CHECK(MinimapLayers::ShroudLevelAt(layer, 100.0f, 10241.0f) == MinimapLayers::kLevelOutside);  // z = 10240 is row 0
        CHECK(MinimapLayers::ShroudLevelAt(layer, 10240.0f, 100.0f) == MinimapLayers::kLevelOutside);
        CHECK(MinimapLayers::ShroudLevelAt(layer, std::numeric_limits<float>::quiet_NaN(), 100.0f) == MinimapLayers::kLevelOutside);
        CHECK(MinimapLayers::ShroudLevelAt(MinimapLayers::ShroudLayer{}, 100.0f, 100.0f) == MinimapLayers::kLevelOutside);

        // Missing file.
        MinimapLayers::ShroudLayer untouched;
        CHECK(!MinimapLayers::LoadShroudLayer(path + ".missing", untouched, error) && error == "cannot open file");
        std::filesystem::remove(path);
    }

    void TestShroudRejections()
    {
        const std::vector<std::uint8_t> good = MakeShroudFile(640);

        auto badCrc = good;
        badCrc[32 + 1000] ^= 1;                            // payload changed, CRC not updated
        CHECK(ShroudRejects(badCrc, "crc mismatch"));

        auto badLevel = good;
        badLevel[32 + 5] = 12;
        Reseal(badLevel);
        CHECK(ShroudRejects(badLevel, "invalid level 12"));

        auto truncated = good;
        truncated.pop_back();
        CHECK(ShroudRejects(truncated, "file size"));

        auto magic = good;
        magic[7] = '1';                                    // EMSHRD01 is the old scratch format
        CHECK(ShroudRejects(magic, "bad magic"));

        auto oddSize = MakeShroudFile(640);
        PutU32(oddSize, 8, 512);
        PutU32(oddSize, 12, 512);
        CHECK(ShroudRejects(oddSize, "unsupported size"));

        auto notSquare = good;
        PutU32(notSquare, 12, 1280);
        CHECK(ShroudRejects(notSquare, "unsupported size"));

        auto world = good;
        PutF32(world, 16, 10000.0f);
        CHECK(ShroudRejects(world, "world size"));

        auto planes = good;
        PutU32(planes, 20, 1);
        CHECK(ShroudRejects(planes, "plane count"));

        auto flags = good;
        PutU32(flags, 24, 0);
        CHECK(ShroudRejects(flags, "rows are not north-up"));

        CHECK(ShroudRejects(std::vector<std::uint8_t>(16, 0), "file too small"));
        CHECK(ShroudRejects(MakeHeightFile(640, 100, 200), "bad magic"));
    }

    void TestHeight()
    {
        const std::vector<std::uint8_t> good = MakeHeightFile(640, 8415, 38692);
        const std::string path = WriteTemp("height.u16", good);
        MinimapLayers::HeightLayer layer;
        std::string error;
        CHECK(MinimapLayers::LoadHeightLayer(path, layer, error));
        CHECK(layer.size == 640 && layer.minValue == 8415 && layer.maxValue == 38692);
        CHECK(layer.values.size() == 640u * 640u);
        CHECK(layer.values[0] == 8415 && layer.values[1] == 38692);
        CHECK(layer.values[640 * 3 + 7] == static_cast<std::uint16_t>(good[32 + (640 * 3 + 7) * 2] | (good[33 + (640 * 3 + 7) * 2] << 8)));
        std::filesystem::remove(path);

        auto badCrc = good;
        badCrc[40] ^= 0x10;
        CHECK(HeightRejects(badCrc, "crc mismatch"));

        auto minMax = good;
        PutU16(minMax, 20, 8000);
        CHECK(HeightRejects(minMax, "min/max mismatch"));

        auto truncated = good;
        truncated.resize(truncated.size() - 2);
        CHECK(HeightRejects(truncated, "file size"));

        auto flat = MakeHeightFile(640, 500, 500);
        CHECK(HeightRejects(flat, "flat height layer"));

        auto flags = good;
        PutU32(flags, 24, 2);
        CHECK(HeightRejects(flags, "rows are not north-up"));
    }

    // CRC of the payload as stored in the file header; the loader has compared it with the payload.
    std::uint32_t StoredCrc(const std::filesystem::path& path)
    {
        std::uint32_t crc = 0;
        std::ifstream file(path, std::ios::binary);
        file.seekg(28);
        file.read(reinterpret_cast<char*>(&crc), sizeof(crc));
        return crc;
    }

    // Shipped assets: required (missing files fail the shroud and height checks). The CRCs are the ones of the
    // game data 1313305 (build 27054636); tools/mapdata/verify_mapdata.js checks the realmaps.
    void TestShippedAssets(const std::filesystem::path& root)
    {
        const auto shroudPath = root / "assets" / "embervale_shroud_1280.bin";
        const auto heightPath = root / "assets" / "embervale_height_1280.u16";
        if (!std::filesystem::exists(shroudPath) || !std::filesystem::exists(heightPath))
            std::printf("shipped assets: not found under %s (give the repository root)\n", (root / "assets").string().c_str());

        MinimapLayers::ShroudLayer shroud;
        std::string error;
        const bool shroudOk = MinimapLayers::LoadShroudLayer(shroudPath.string(), shroud, error);
        if (!shroudOk)
            std::printf("  shroud asset: %s\n", error.c_str());
        CHECK(shroudOk);
        if (shroudOk)
        {
            CHECK(shroud.size == MinimapCoords::kLayerSize);
            CHECK(StoredCrc(shroudPath) == 0x848C2B11u);
            std::size_t histogram[16] = {};
            for (std::uint8_t v : shroud.level)
                ++histogram[v];
            std::size_t zones = 0;
            for (int lv = 1; lv <= 10; ++lv)
                zones += histogram[lv];
            std::printf("shipped shroud: L0=%zu zones(1..10)=%zu L15=%zu\n", histogram[0], zones, histogram[15]);
            CHECK(zones > 0 && histogram[15] > 0);
            // Player test pixel from the fog investigation: world (3746, 1430) -> texel (468, 1101).
            const std::uint8_t atTexel = shroud.level[1101 * 1280 + 468];
            CHECK(atTexel != MinimapLayers::kLevelOutside);
            CHECK(MinimapLayers::ShroudLevelAt(shroud, 3746.0f, 1430.0f) == atTexel);
        }

        MinimapLayers::HeightLayer height;
        const bool heightOk = MinimapLayers::LoadHeightLayer(heightPath.string(), height, error);
        if (!heightOk)
            std::printf("  height asset: %s\n", error.c_str());
        CHECK(heightOk);
        if (heightOk)
        {
            std::printf("shipped height: %u^2 min %u max %u\n", height.size, height.minValue, height.maxValue);
            CHECK(height.size == MinimapCoords::kLayerSize);
            CHECK(StoredCrc(heightPath) == 0xA625D85Bu);
            CHECK(height.minValue == 8415 && height.maxValue == 38692);
        }
    }
}

int main(int argc, char** argv)
{
    TestCrc();
    TestShroudRoundTrip();
    TestShroudRejections();
    TestHeight();
    TestShippedAssets(argc > 1 ? std::filesystem::path(argv[1]) : std::filesystem::current_path());

    if (g_failures != 0)
    {
        std::printf("rework_layers_test: %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("rework_layers_test: all checks passed\n");
    return 0;
}
