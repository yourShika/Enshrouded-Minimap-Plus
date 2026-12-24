#pragma once

// shaders/pergament_cave.hlsl on the CPU, the part inside the disc for CAVE_LEVELS=1 (steps 1 to 5):
// the levels raster of cave_levels.h -> one sRGB colour per map position. For the checks and the
// picture of cave_levels_test, no GPU. Keep it in step with the shader.

#include "rework/cave_levels.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace CaveShade
{
    struct Colour { float r = 0.0f, g = 0.0f, b = 0.0f; };

    inline Colour Mix(Colour a, Colour b, float t) { return { a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t }; }
    inline Colour Scale(Colour a, float s) { return { a.r * s, a.g * s, a.b * s }; }
    inline float Clamp01(float x) { return (std::min)((std::max)(x, 0.0f), 1.0f); }
    inline float Smooth(float a, float b, float x)
    {
        const float t = Clamp01((x - a) / (b - a));
        return t * t * (3.0f - 2.0f * t);
    }

    inline float Hash(int x, int y)
    {
        std::uint32_t h = static_cast<std::uint32_t>(x) * 374761393u + static_cast<std::uint32_t>(y) * 668265263u;
        h = (h ^ (h >> 13)) * 1274126177u;
        h ^= h >> 16;
        return static_cast<float>(h & 0xFFFFFFu) / 16777215.0f;
    }

    inline float Noise(float x, float y)
    {
        const float fx = std::floor(x), fy = std::floor(y);
        const int ix = static_cast<int>(fx), iy = static_cast<int>(fy);
        const float tx = Smooth(0.0f, 1.0f, x - fx), ty = Smooth(0.0f, 1.0f, y - fy);
        const float a = Hash(ix, iy) + (Hash(ix + 1, iy) - Hash(ix, iy)) * tx;
        const float b = Hash(ix, iy + 1) + (Hash(ix + 1, iy + 1) - Hash(ix, iy + 1)) * tx;
        return a + (b - a) * ty;
    }

    inline float Fbm(float x, float y, int octaves)
    {
        float sum = 0.0f, amplitude = 0.5f, norm = 0.0f;
        for (int k = 0; k < octaves; ++k)
        {
            sum += amplitude * Noise(x, y);
            norm += amplitude;
            x = x * 2.03f + 17.1f;
            y = y * 2.03f + 9.7f;
            amplitude *= 0.5f;
        }
        return sum / norm;
    }

    // rgba: the raster of RasterizeLevels(window); height: the player's height; (x, z): map position (m).
    inline Colour Shade(const std::uint8_t* rgba, const MinimapCaveMap::RasterWindow& window, float height, float x, float z)
    {
        struct Cover { float cover = 0.0f, bright = 0.0f; };
        const int size = static_cast<int>(window.size);
        const auto weight = [&](std::uint8_t code) {
            return MinimapCaveMap::LevelWeight((static_cast<float>(code) - 128.0f) * 0.5f - (height - window.floorY));
        };
        Colour col = Scale(Mix({ 20, 18, 16 }, { 38, 34, 30 }, Fbm(x * 0.06f, z * 0.06f, 3)), 0.92f + 0.16f * Fbm(x * 0.012f, z * 0.012f, 3));
        const float u = x - static_cast<float>(window.westX) - 0.5f, v = static_cast<float>(window.northZ) - z - 0.5f;
        const int col0 = static_cast<int>(std::floor(u)), row0 = static_cast<int>(std::floor(v));
        const float fx = u - std::floor(u), fy = v - std::floor(v);
        Cover floor, wall, trail[2];
        for (int n = 0; n < 4; ++n)
        {
            const int ox = n & 1, oy = n >> 1, c = col0 + ox, r = row0 + oy;
            if (c < 0 || r < 0 || c >= size || r >= size)
                continue;
            const float share = (ox != 0 ? fx : 1.0f - fx) * (oy != 0 ? fy : 1.0f - fy);
            float floorW = 0.0f, wallW = 0.0f;
            for (int k = 0; k < 2; ++k)
            {
                const std::uint8_t* t = rgba + ((static_cast<std::size_t>(r) + static_cast<std::size_t>(k) * size) * size + c) * 4;
                if (t[1] == MinimapCaveMap::kLevelFloor)
                    floorW = (std::max)(floorW, weight(t[2]));
                else if (t[1] == MinimapCaveMap::kLevelWall)
                    wallW = (std::max)(wallW, weight(t[2]));
                const float cover = share * static_cast<float>(t[0]) / 255.0f;
                trail[k].cover += cover;
                trail[k].bright += cover * weight(t[3]);
            }
            Cover& target = floorW > 0.0f ? floor : wall;
            target.cover += floorW > 0.0f || wallW > 0.0f ? share : 0.0f;
            target.bright += share * (floorW > 0.0f ? floorW : wallW);
        }
        const auto brightness = [](const Cover& c) { return c.bright / (std::max)(c.cover, 1e-4f); };
        const float floorA = Smooth(0.35f, 0.65f, floor.cover), wallA = Smooth(0.30f, 0.60f, wall.cover) * (1.0f - floorA);
        col = Mix(col, { 12, 10, 8 }, 0.85f * wallA * brightness(wall));
        const float grain = 0.94f + 0.10f * Fbm(x * 0.35f, z * 0.35f, 2);
        col = Mix(col, Scale({ 148, 133, 105 }, grain), 0.85f * floorA * brightness(floor));
        const bool swapped = trail[0].bright > trail[1].bright;
        for (int m = 0; m < 2; ++m)
        {
            const Cover& c = trail[(m == 0) == swapped ? 1 : 0];
            const float path = Smooth(0.42f, 0.58f, c.cover), rim = Clamp01(Smooth(0.25f, 0.42f, c.cover) - path);
            col = Mix(col, { 66, 58, 46 }, 0.6f * rim * brightness(c));
            col = Mix(col, Scale({ 206, 192, 158 }, grain), path * brightness(c));
        }
        return col;
    }
}
