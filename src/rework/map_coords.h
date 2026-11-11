#pragma once

// World, map-texture and minimap-screen conventions shared by every rework module.
// FROZEN CONTRACT (docs/pergament-rework.md, section 2): do not edit; the formulas
// must stay identical to ProjectWorldToMinimap / DrawRealMap in dllmain.cpp.

#include <cmath>
#include <cstdint>

namespace MinimapCoords
{
    // World: x grows east, z grows north, y is height. Embervale spans [0, 10240) on x and z.
    constexpr float kWorldSize = 10240.0f;

    // Map rasters (realmap, fog, shroud, height) are north-up: row 0 = z 10240, column 0 = x 0.
    constexpr std::uint32_t kLayerSize = 1280;           // texels per axis of all 1280 layers
    constexpr float kWorldUnitsPerTexel = kWorldSize / kLayerSize; // 8

    // Pergament design geometry is authored for a 125 px disc; uiScale = radiusPx / 125.
    constexpr float kDesignRadiusPx = 125.0f;
    constexpr float kBaseUnitsPerDesignPx = 3.25f;       // MINIMAP_BASE_UNITS_PER_PIXEL
    constexpr float kZoomFactorPerStep = 1.32f;

    // Game positions are signed 32.32 fixed point.
    inline float FixedToWorld(std::int64_t value)
    {
        return static_cast<float>(static_cast<double>(value) * (1.0 / 4294967296.0));
    }

    // Normalised map UV (bilinear sampling convention: texel centres at (i + 0.5) / N).
    inline void WorldToMapUv(float worldX, float worldZ, float& u, float& v)
    {
        u = worldX / kWorldSize;
        v = 1.0f - worldZ / kWorldSize;
    }

    // Integer texel of an N x N north-up raster; false when outside the world.
    inline bool WorldToTexel(float worldX, float worldZ, std::uint32_t size, std::uint32_t& column, std::uint32_t& row)
    {
        const float fx = worldX / kWorldSize * static_cast<float>(size);
        const float fy = (kWorldSize - worldZ) / kWorldSize * static_cast<float>(size);
        if (!(fx >= 0.0f) || !(fy >= 0.0f) || fx >= static_cast<float>(size) || fy >= static_cast<float>(size))
            return false;
        column = static_cast<std::uint32_t>(fx);
        row = static_cast<std::uint32_t>(fy);
        return true;
    }

    // World units per screen pixel for a disc of radiusPx at zoom step (as DrawMinimapWidget,
    // but keeping the world radius constant when the disc is scaled with the resolution).
    inline float UnitsPerScreenPixel(float radiusPx, int zoomStep)
    {
        const float zoom = std::pow(kZoomFactorPerStep, static_cast<float>(zoomStep));
        return kBaseUnitsPerDesignPx * (kDesignRadiusPx / radiusPx) / zoom;
    }

    // World -> screen offset from the disc centre (pixels, y down). Identical to
    // ProjectWorldToMinimap without its integer rounding and rim clamping.
    // headingRadians = smoothed camera yaw; 0 = north up; the map rotates so the player faces up.
    inline void WorldToScreenOffset(float worldX, float worldZ, float playerX, float playerZ,
        float unitsPerPixel, float headingRadians, float& screenX, float& screenY)
    {
        const float c = std::cos(headingRadians);
        const float s = std::sin(headingRadians);
        const float northUpX = (worldX - playerX) / unitsPerPixel;
        const float northUpY = -(worldZ - playerZ) / unitsPerPixel;
        screenX = c * northUpX + s * northUpY;
        screenY = -s * northUpX + c * northUpY;
    }

    // Exact inverse (what the map fragment shader evaluates per pixel).
    inline void ScreenOffsetToWorld(float screenX, float screenY, float playerX, float playerZ,
        float unitsPerPixel, float headingRadians, float& worldX, float& worldZ)
    {
        const float c = std::cos(headingRadians);
        const float s = std::sin(headingRadians);
        const float northUpX = c * screenX - s * screenY;
        const float northUpY = s * screenX + c * screenY;
        worldX = playerX + northUpX * unitsPerPixel;
        worldZ = playerZ - northUpY * unitsPerPixel;
    }

    // Unit vector from the disc centre to world north on screen: (-sin h, -cos h).
    inline void NorthDirectionOnScreen(float headingRadians, float& dx, float& dy)
    {
        dx = -std::sin(headingRadians);
        dy = -std::cos(headingRadians);
    }
}
