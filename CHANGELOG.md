# Changelog

Newest first. Versions are `major.minor.patch`.

## 2.0.0 · 2026-12-27

In full, with the known limits: [RELEASE_NOTES.md](RELEASE_NOTES.md).

**New**

- **ESL Loader:** a package of its own (`-esl.zip`) with a settings page. Settings and cave paths are taken over from
  Shroudtopia, which works as before. Only one copy of the minimap runs, whatever loader started it.
- **All cave levels at once:** yours is bright, the others are darker the farther they are above or below you.
  `cave_levels: "current"` brings back the old picture.
- **A cave map per server** (`cave_world_profiles`, off, still being tested), and a fresh one for a new world in an old save slot.
- **`cave_trace`** (off): a small file for reports about a wrong switch, without real places or names.

**Better**

- The cave view follows you faster: back on open ground the surface map returns within 2 seconds instead of about 13, and a mapped
  cave shows after about 2 seconds instead of 8. A menu no longer starts the wait again, and a shallow cave stays a cave.
- Cave maps can be four times larger. Very large ones use a new file version; the old file is kept in `cave_trails\v1`.

**Fixed**

- A cellar in a slope showed the surface map, because it is as high as the terrain around it. The floor plan now knows
  which floors are far from the open sky.
- Large caves that you reach only by a long drop were missing in the floor plan, so the map around you stayed black.
- The minimap no longer blinks while you use another window.
- Keys only count while the game is in front.

**Changed**

- New license: free for non-commercial use only, see [LICENSE](LICENSE). Version 1.0.0 stays under the MIT License.
- The menu on `F9` is no longer part of this mod, and `loot_menu_key` is ignored. Update
  [Enshrouded Loot Magnet](https://github.com/yourShika/Enshrouded-Loot-Magnet) to 2.0.0 together with the minimap.

[Going back to 1.0.0](docs/compatibility.md#going-back-to-100)

## 1.0.0 · 2026-12-09

The first release of Minimap Plus, for Shroudtopia 0.1.1. It builds on
[Enshrouded Minimap by elxokker](https://github.com/elxokker/Enshrouded-minimap) (0.4.46) and the live markers of Nick Herks. Tested in
the game on builds 27234833 and 27093864.
[Download](https://github.com/yourShika/Enshrouded-Minimap-Plus/releases/tag/v1.0.0)

- Pergament map style: parchment for explored land, smoke read live from the fog of war, blue and purple shroud, contour lines.
- The markers of the world map, the marked point with a gentle pulse, ticks on the rim for distant pins, build areas of flame altars.
- Cave map with floor plans, walked paths per level, stairs and entrances, saved per world. `F7` switches the view.
- HDR10 with the right colours and brightness.
- `F9` menu for the separate mod Enshrouded Loot Magnet.
- The minimap is drawn through a Vulkan layer (`minimap_layer.dll`) that is added for the game process only.
- The classic look of the original minimap is still available.
