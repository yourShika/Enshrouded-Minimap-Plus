#pragma once

// All cave levels in one picture (docs/cave-map.md, "Levels"; setting cave_levels=all).
//
// Per 1 m cell the raster keeps two floors: the nearest one at or below a reference height and the
// nearest one above it, as two size x size layers on top of each other in one RGBA8 texture:
//   R trail cover, G class (0 rock, 96 wall, 255 floor), B height of the floor or wall, A height of
//   the trail. A height code is 128 + (height - reference) in 0.5 m steps (1..255), 0 = none.
// The shader turns every height into a brightness by its distance to the player's height
// (LevelWeight), so the current level is bright, the others are darker, and nothing switches at
// once while the player climbs. The height for that comes per frame (HeightFollower); the raster
// is only rebuilt when the player is more than kLevelRebuild off its reference.
// Everything here is pure: no allocation, no Windows call, no logging.

#include <cstdint>
#include <string>

#include "cave_map.h"

namespace MinimapCaveMap
{
    constexpr std::uint32_t kLevelLayers = 2, kLevelPlanes = 4;
    constexpr float kLevelRebuild = 1.5f;                   // m between the player's height and the raster's reference
    constexpr std::uint8_t kLevelFloor = 255, kLevelWall = 96;

    // cave_levels: "all" (true, also for an unknown value with *valid = false) or "current".
    bool ParseLevels(const std::string& value, bool* valid);

    // Brightness of a floor that is `distance` m above or below the player: 1 up to 2.5 m, about 0.4
    // at 6 m, slowly towards 0.25. shaders/pergament_cave.hlsl has the same function.
    float LevelWeight(float distance);

    // The reference height of a raster for a player at y: a multiple of 0.5 m.
    float LevelReference(float y);

    // The two layers around window.floorY (a LevelReference). rgba: size * size * 4 * kLevelLayers,
    // planes: size * size * kLevelPlanes, scratch. Returns 1 when the underlay gave floors, 0 without, -1 when
    // it threw (trail only then).
    int RasterizeLevels(const TrailStore& store, const RasterWindow& window, CaveUnderlay* underlay, std::uint8_t* rgba,
        std::uint16_t* planes);

    // Stairs and exits of every level inside the window. When more than max: the nearest first, the
    // ones of other levels counting as farther away the darker they are.
    std::uint32_t BuildLevelSprites(const TrailStore& store, const RasterWindow& window, float px, float py, float pz, Sprite* out,
        std::uint32_t max);
    // How to draw such a sprite for a player at y: its brightness, and for a stair the direction
    // (*kind: up or down) that leads away from the player.
    float SpriteLook(const Sprite& sprite, float y, std::uint8_t* kind);

    // The player's height for the brightness, smoothed over about 0.35 s and held while the player
    // falls or jumps (faster than 6 m/s up or down). Present thread, once per frame.
    class HeightFollower
    {
    public:
        float Feed(double nowMs, float y);
        void Reset() { m_have = false; }

    private:
        bool m_have = false, m_air = false;
        double m_lastMs = 0.0, m_speedMs = 0.0;
        float m_value = 0.0f, m_target = 0.0f, m_speedY = 0.0f;
    };
}
