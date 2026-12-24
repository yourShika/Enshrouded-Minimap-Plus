#include "pch.h"
#include "cave_levels.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>

#include <emmintrin.h>                                   // SSE2, part of every x64 CPU
#include <intrin.h>                                      // _BitScanForward64

namespace MinimapCaveMap
{
    namespace
    {
        constexpr float kFull = 2.5f, kDim = 6.0f;         // LevelWeight: full brightness up to, dim from (m)
        constexpr float kAirSpeed = 6.0f;                  // m/s up or down: falling or jumping
        constexpr double kSpeedStepMs = 100.0;             // the speed is measured over at least this long
        constexpr double kSmoothMs = 350.0;
        constexpr std::uint32_t kMaxLevelSize = 1024;      // texels per side of a raster
        constexpr double kPauseMs = 1000.0;                // no frame for this long: start at the new height

        // The trail's cover around a walked cell, the products of Rasterize's {90, 217, 255, 217, 90}.
        constexpr std::uint8_t kCover[3][3] = { { 255, 217, 90 }, { 217, 185, 77 }, { 90, 77, 32 } };

        std::uint8_t Code(int half, int refHalf)
        {
            return static_cast<std::uint8_t>((std::min)((std::max)(128 + half - refHalf, 1), 255));
        }

        // Of two heights on the same side of the reference the nearer one counts.
        bool Nearer(int layer, std::uint8_t a, std::uint8_t b) { return layer == 0 ? a > b : a < b; }

        // Calls f(texel, code) for every walked cell of the chunk inside the window.
        template <class F> void ForCells(const Chunk& chunk, const RasterWindow& window, F&& f)
        {
            const std::int64_t size = window.size;
            const std::int64_t x0 = static_cast<std::int64_t>(chunk.cx) * 32 - window.westX, z0 = static_cast<std::int64_t>(chunk.cz) * 32;
            for (int word = 0; word < 16; ++word)
                for (std::uint64_t bits = chunk.bits[word]; bits != 0; bits &= bits - 1)
                {
                    unsigned long bit = 0;
                    _BitScanForward64(&bit, bits);
                    const int i = word * 64 + static_cast<int>(bit);
                    const std::int64_t col = x0 + (i & 31), row = static_cast<std::int64_t>(window.northZ) - 1 - (z0 + (i >> 5));
                    if (col >= 0 && col < size && row >= 0 && row < size)
                        f(static_cast<int>(col), static_cast<int>(row));
                }
        }

        bool InWindow(const Chunk& chunk, const RasterWindow& window)
        {
            const std::int64_t x0 = static_cast<std::int64_t>(chunk.cx) * 32, z0 = static_cast<std::int64_t>(chunk.cz) * 32, size = window.size;
            return x0 + 32 > window.westX && x0 < window.westX + size && z0 + 32 > window.northZ - size && z0 < window.northZ;
        }

        void DrawTrail(const TrailStore& store, const RasterWindow& window, int refHalf, std::uint8_t* rgba)
        {
            const int size = static_cast<int>(window.size);
            const std::size_t layerBytes = static_cast<std::size_t>(size) * size * 4;
            // 1. the walked cells; the nearer level wins
            for (const Chunk& chunk : store.chunks())
            {
                if (!InWindow(chunk, window))
                    continue;
                const int half = chunk.band * 4 + 2;        // the middle of the 2 m band
                const int layer = half <= refHalf ? 0 : 1;
                const std::uint8_t code = Code(half, refHalf);
                std::uint8_t* out = rgba + layer * layerBytes;
                ForCells(chunk, window, [&](int col, int row) {
                    std::uint8_t* t = out + (static_cast<std::size_t>(row) * size + col) * 4;
                    if (t[0] == 0 || Nearer(layer, code, t[3]))
                    {
                        t[0] = 255;
                        t[3] = code;
                    }
                });
            }
            // 2. the soft rim around them
            for (const Chunk& chunk : store.chunks())
            {
                if (!InWindow(chunk, window))
                    continue;
                const int half = chunk.band * 4 + 2;
                const int layer = half <= refHalf ? 0 : 1;
                const std::uint8_t code = Code(half, refHalf);
                std::uint8_t* out = rgba + layer * layerBytes;
                ForCells(chunk, window, [&](int col, int row) {
                    std::uint8_t* t = out + (static_cast<std::size_t>(row) * size + col) * 4;
                    if (t[3] != code)
                        return;                             // hidden by a nearer level
                    if (col >= 1 && row >= 1 && col + 1 < size && row + 1 < size)
                    {
                        // inside a walked area the neighbours reach at least as far
                        const std::uint8_t* up = t - size * 4;
                        const std::uint8_t* down = t + size * 4;
                        if ((up[-4] & up[0] & up[4] & t[-4] & t[4] & down[-4] & down[0] & down[4]) == 255)
                            return;
                    }
                    for (int dz = -2; dz <= 2; ++dz)
                        for (int dx = -2; dx <= 2; ++dx)
                        {
                            const int c = col + dx, r = row + dz;
                            if (c < 0 || r < 0 || c >= size || r >= size)
                                continue;
                            std::uint8_t* n = t + (dz * size + dx) * 4;
                            const std::uint8_t cover = kCover[std::abs(dz)][std::abs(dx)];
                            if (n[0] < cover || (n[0] == cover && Nearer(layer, code, n[3])))
                            {
                                n[0] = cover;
                                n[3] = code;
                            }
                        }
                });
            }
        }

        // The floors of one layer into G and B; where there is no floor, the wall of the nearest edge floor
        // among the texel and its eight neighbours. Eight texels at a time; heights are below 2^13.
        // size is a multiple of 8 and at most kMaxLevelSize (RasterizeLevels).
        void EncodeFloors(const std::uint16_t* floors, const std::uint16_t* walls, int size, int layer, int refHalf, std::uint8_t* rgba)
        {
            const std::uint16_t none = LevelPlanes::kNone[layer];
            const auto load = [](const std::uint16_t* p) { return _mm_loadu_si128(reinterpret_cast<const __m128i*>(p)); };
            const auto nearest = [layer](__m128i a, __m128i b) { return layer == 0 ? _mm_max_epi16(a, b) : _mm_min_epi16(a, b); };
            const auto select = [](__m128i mask, __m128i yes, __m128i no) { return _mm_or_si128(_mm_and_si128(mask, yes), _mm_andnot_si128(mask, no)); };
            const __m128i empty = _mm_set1_epi16(static_cast<short>(none)), offset = _mm_set1_epi16(static_cast<short>(127 - refHalf));
            const __m128i low = _mm_set1_epi16(1), high = _mm_set1_epi16(255);
            const __m128i floorClass = _mm_set1_epi16(static_cast<short>(kLevelFloor << 8)), wallClass = _mm_set1_epi16(static_cast<short>(kLevelWall << 8));
            // The nearest wall of three rows, with a texel without a wall on both sides.
            std::uint16_t column[kMaxLevelSize + 2];
            column[0] = column[size + 1] = none;
            for (int row = 0; row < size; ++row)
            {
                const std::uint16_t* const floor = floors + static_cast<std::size_t>(row) * size;
                const std::uint16_t* const wall = walls + static_cast<std::size_t>(row) * size;
                const std::uint16_t* const above = row > 0 ? wall - size : wall;
                const std::uint16_t* const below = row + 1 < size ? wall + size : wall;
                for (int col = 0; col < size; col += 8)
                    _mm_storeu_si128(reinterpret_cast<__m128i*>(column + 1 + col), nearest(load(wall + col), nearest(load(above + col), load(below + col))));
                std::uint8_t* const line = rgba + static_cast<std::size_t>(row) * size * 4;
                for (int col = 0; col < size; col += 8)
                {
                    const __m128i f = load(floor + col), w = nearest(load(column + 1 + col), nearest(load(column + col), load(column + 2 + col)));
                    const __m128i noFloor = _mm_cmpeq_epi16(f, empty), height = select(noFloor, w, f);
                    const __m128i nothing = _mm_cmpeq_epi16(height, empty);
                    // G in the upper byte, B = Code(height - 1)
                    const __m128i g = _mm_andnot_si128(nothing, select(noFloor, wallClass, floorClass));
                    const __m128i b = _mm_andnot_si128(nothing, _mm_min_epi16(_mm_max_epi16(_mm_adds_epi16(height, offset), low), high));
                    __m128i* const out = reinterpret_cast<__m128i*>(line + static_cast<std::size_t>(col) * 4);
                    _mm_storeu_si128(out, _mm_or_si128(_mm_loadu_si128(out), _mm_unpacklo_epi16(g, b)));
                    _mm_storeu_si128(out + 1, _mm_or_si128(_mm_loadu_si128(out + 1), _mm_unpackhi_epi16(g, b)));
                }
            }
        }

        // 0 when y lies between the ends, else the distance to the nearer one.
        float DistanceToSpan(float y, float low, float high)
        {
            return y < low ? low - y : y > high ? y - high : 0.0f;
        }
    }

    bool ParseLevels(const std::string& value, bool* valid)
    {
        std::string text;
        for (const char c : value)
            if (std::isspace(static_cast<unsigned char>(c)) == 0)
                text += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        *valid = text.empty() || text == "all" || text == "current";
        return text != "current";
    }

    float LevelWeight(float distance)
    {
        const float d = std::fabs(distance);
        const float t = (std::min)((std::max)((d - kFull) / (kDim - kFull), 0.0f), 1.0f);
        const float dim = 0.25f + 0.20f * std::exp(-(std::max)(d - kFull, 0.0f) / 12.0f);
        return dim + (1.0f - dim) * (1.0f - t * t * (3.0f - 2.0f * t));
    }

    float LevelReference(float y)
    {
        return std::floor(y * 2.0f + 0.5f) * 0.5f;
    }

    int RasterizeLevels(const TrailStore& store, const RasterWindow& window, CaveUnderlay* underlay, std::uint8_t* rgba,
        std::uint16_t* planes)
    {
        const std::uint32_t size = window.size;
        if (rgba == nullptr || planes == nullptr || size < 8 || size > kMaxLevelSize || size % 8 != 0)
            return 0;
        const std::size_t texels = static_cast<std::size_t>(size) * size;
        std::memset(rgba, 0, texels * 4 * kLevelLayers);
        const int refHalf = static_cast<int>((std::min)((std::max)(std::floor(window.floorY * 2.0f + 0.5f), -1000.0f), 9000.0f));
        DrawTrail(store, window, refHalf, rgba);
        if (underlay == nullptr)
            return 0;
        const LevelPlanes levels{ { planes, planes + texels }, { planes + 2 * texels, planes + 3 * texels } };
        try
        {
            if (!underlay->FillLevels(window, store, levels))
                return 0;
        }
        catch (...) { return -1; }
        for (int layer = 0; layer < static_cast<int>(kLevelLayers); ++layer)
            EncodeFloors(levels.floor[layer], levels.wall[layer], static_cast<int>(size), layer, refHalf, rgba + layer * texels * 4);
        return 1;
    }

    std::uint32_t BuildLevelSprites(const TrailStore& store, const RasterWindow& window, float px, float py, float pz, Sprite* out,
        std::uint32_t max)
    {
        struct Candidate { float d; Sprite s; };
        Candidate candidates[kMaxStairs + kMaxExits];
        std::size_t n = 0;
        const float west = static_cast<float>(window.westX), north = static_cast<float>(window.northZ), size = static_cast<float>(window.size);
        const auto add = [&](const Sprite& s) {
            if (n >= kMaxStairs + kMaxExits || !(s.x >= west && s.x < west + size && s.z > north - size && s.z <= north))
                return;
            candidates[n++] = { std::hypot(s.x - px, s.z - pz) / LevelWeight(DistanceToSpan(py, s.yLow, s.yHigh)), s };
        };
        for (const Stair& s : store.stairs())
            add({ s.x, s.z, SpriteUp, s.yLow, s.yHigh });
        for (const Exit& e : store.exits())
            add({ e.x, e.z, static_cast<std::uint8_t>(e.kind == ExitPortal ? SpritePortal : SpriteExit), e.y, e.y });
        if (n > max)
        {
            std::nth_element(candidates, candidates + max, candidates + n, [](const Candidate& a, const Candidate& b) { return a.d < b.d; });
            n = max;
        }
        for (std::size_t i = 0; i < n; ++i)
            out[i] = candidates[i].s;
        return static_cast<std::uint32_t>(n);
    }

    float SpriteLook(const Sprite& sprite, float y, std::uint8_t* kind)
    {
        *kind = sprite.kind;
        if (sprite.kind == SpriteUp || sprite.kind == SpriteDown)
            *kind = sprite.yHigh - y > y - sprite.yLow ? SpriteUp : SpriteDown;
        return LevelWeight(DistanceToSpan(y, sprite.yLow, sprite.yHigh));
    }

    float HeightFollower::Feed(double nowMs, float y)
    {
        const double dt = nowMs - m_lastMs;
        if (!m_have || dt > kPauseMs || dt < 0.0)
        {
            m_have = true;
            m_air = false;
            m_lastMs = m_speedMs = nowMs;
            m_value = m_target = m_speedY = y;
            return y;
        }
        m_lastMs = nowMs;
        const double span = nowMs - m_speedMs;
        if (span >= kSpeedStepMs)
        {
            m_air = std::fabs(y - m_speedY) * 1000.0 > kAirSpeed * span;
            m_speedMs = nowMs;
            m_speedY = y;
        }
        if (!m_air)
            m_target = y;
        m_value += (m_target - m_value) * static_cast<float>(1.0 - std::exp(-dt / kSmoothMs));
        return m_value;
    }
}
