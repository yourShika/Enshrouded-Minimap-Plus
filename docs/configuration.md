# Settings

[Documentation](README.md) · [Project page](../README.md)

- [Where the settings are](#where-the-settings-are)
- [Place, size and look](#place-size-and-look)
- [Keys](#keys)
- [Markers](#markers)
- [Cave map](#cave-map)
- [Classic look](#classic-look)
- [Advanced and troubleshooting](#advanced-and-troubleshooting)

## Where the settings are

**Shroudtopia.** In `<Enshrouded folder>\shroudtopia.json`, under `mods` › `minimap_mod`:

```json
{
  "mods": {
    "minimap_mod": {
      "active": true,
      "position": "bottom-right",
      "toggle_key": "F10",
      "map_style": "pergament",
      "minimap_size": 100,
      "flame_level": 0,
      "cave_map": true,
      "cave_view_key": "F7",
      "cave_layout": "full",
      "cave_levels": "all"
    }
  }
}
```

The file holds the settings of your other mods, too: change only the block of the minimap. `mods\minimap_mod\mod.json` lists
all defaults under `shroudtopia` › `default`.

**ESL Loader.** Press "Einstellungen" (settings) next to the minimap (labels in German). They are kept per profile in
`esl\config\<profile>\minimap_mod\settings.json`, as one object without the `mods` and `minimap_mod` around it. `active` and
`legacy_render_hooks` are not on that page: you turn a mod on and off with the switch next to it.

**For both:** the mod reads the file again every second, so changes apply while you play. Only `live_hooks` needs a restart of the
game, and `cave_world_profiles` counts from the next time you enter a world. A setting you leave out has its default. The mod
itself never writes the file.

## Place, size and look

| Setting | Default | What it does |
| --- | --- | --- |
| `active` | `true` | Shroudtopia's switch for the whole mod. |
| `position` | `"bottom-right"` | `"top-right"`, `"middle-right"` or `"bottom-right"`. |
| `minimap_size` | `100` | Size in percent, 70 to 160. 100 is a radius of 125 px at 1080p. Pergament only. |
| `map_style` | `"pergament"` | `"pergament"` is the parchment map. `"classic"` is the look of the original minimap, without the cave view. |
| `flame_level` | `0` | 1 to 10: shroud above this level is purple. 0: all shroud is blue. |
| `hdr_white_nits` | `250` | Brightness of white in HDR10, 80 to 400. 250 is the brightness of the game's own menus. No effect in SDR. |
| `animate_fog` | `true` | Smoke and clouds drift slowly. |
| `heading_smoothing_ms` | `55` | Smooths the rotation of the map, 0 to 250 ms. |
| `max_icons` | `64` | How many location icons are drawn at most, 8 to 128. The nearest ones win. |

## Keys

| Setting | Default | What it does |
| --- | --- | --- |
| `toggle_key` | `"F10"` | Shows or hides the minimap. Numpad `*` always works, too. |
| `cave_view_key` | `"F7"` | Switches the cave view: automatic, always surface, always cave. |

**Names you can use:** `F1` to `F24`, `Insert`, `Delete`, `Home`, `End`, `PageUp`, `PageDown`, `Backspace` and
`NumpadMultiply`. Upper and lower case do not matter. An unknown name means the default.

`cave_view_key` cannot be `F1`, `F12`, `NumpadMultiply` or the key that hides the minimap. The mod then uses `F7`, or `F6` when
`F7` hides the minimap, and writes a line into the log.

Zoom is always on `+` and `-`, on the main keys and on the numpad. The cave view has its own zoom. All keys only count while the
game is in front.

**The badge.** While `F7` forces a view, a small badge sits on the rim opposite the N: light with a chevron up for the surface,
dark with a chevron down for the cave. Fast travel, a portal, a respawn or leaving the world goes back to automatic.

<p align="center"><img src="images/forced_view_badge.png" width="70%" alt="Left: surface forced, light badge with a chevron up. Right: cave forced, dark badge with a chevron down"></p>
<p align="center"><sub>Drawn by the mod's own renderer outside the game, version 1.0.0.</sub></p>

## Markers

| Setting | Default | What it does |
| --- | --- | --- |
| `show_world_markers` | `true` | Locations, altars, NPCs and your own pins from the world map. |
| `show_hint_markers` | `true` | Hints to places you have not found, drawn faintly. |
| `show_death_markers` | `true` | Tombstones. |
| `show_waypoints` | `true` | Your marked point. |
| `show_pin_highlight` | `true` | The marked point pulses. `false`: a plain gold diamond. |
| `pin_rim_clamp` | `true` | Keeps the marked point on the rim when it is farther away. |
| `pin_rim_ticks` | `3` | How many distant pins show as ticks on the rim, 0 to 8. |
| `show_altar_zones` | `true` | Dashed build area around your flame altars. Pergament only. |
| `altar_zone_fallback` | `0` | Edge in metres (40, 80, 120 or 160) for an altar whose level cannot be read. 0: no outline. |
| `show_other_players` | `true` | Other players, see below. |
| `show_pings` | `true` | Pings, see below. |

**Other players and pings are not drawn on current game builds.** They worked on the older client 1076226. How the game keeps them in
memory since build 27054636 is not known yet.

## Cave map

The cave map needs `map_style: "pergament"`.

| Setting | Default | What it does |
| --- | --- | --- |
| `cave_map` | `true` | The cave view and the recording of your paths. |
| `cave_layout` | `"full"` | The floor plan under your paths: `"full"`, `"near"` (only about 24 m around the paths you walked, it grows as you explore) or `"off"`. |
| `cave_levels` | `"all"` | `"all"`: every level at once, yours bright and the others darker. `"current"`: only your level, as in 1.0.0. |
| `cave_map_save` | `true` | Saves your paths per world. `false`: they are gone when the game closes. |
| `cave_world` | `""` | Name of the file with your paths. Empty: automatic, `local-<slot>` for a local world and `online` on a server. Letters, digits, `_` and `-`, up to 32. |
| `cave_world_profiles` | `false` | Being tested. Its own cave map for every server, and a fresh one when a save slot gets a new world. The mod knows a world again by a salted hash of the server id or by your flame altars. Counts from the next time you enter a world. [Details](cave-map.md#28-world-profiles-cave_world_profiles-off-by-default). |

<p align="center"><img src="images/cave_layout_modes.png" width="60%" alt="cave_layout full shows the whole plan, near only the part around the walked path"></p>
<p align="center"><sub>Drawn by the mod's own renderer outside the game, version 1.0.0 (only your own level).</sub></p>

**Where the paths are:** `mods\minimap_mod\cave_trails\<world>.bin` with Shroudtopia, `esl\data\minimap_mod\cave_trails\<world>.bin`
with ESL Loader. To reset the cave map of a world, close the game and delete its file. Do not rename the files: each
one belongs to its name.

## Classic look

These only do something with `map_style: "classic"`.

| Setting | Default | What it does |
| --- | --- | --- |
| `icon_style` | `"original"` | `"original"` icons or `"world-map"` with gold frames. |
| `map_light` | `55` | Light on the terrain, 0 to 100. |
| `map_sample_step` | `2` | Detail of the map, 1 (fine) to 4 (coarse). |
| `allow_static_poi_fallback` | `false` | Uses a fixed list of places when the list of the world map cannot be read. **This shows places you have not found.** |

## Advanced and troubleshooting

| Setting | Default | What it does |
| --- | --- | --- |
| `render_camera_fallback` | `true` | Takes your position from render data when the normal way stops after a game update. |
| `live_hooks` | `true` | Read when the game starts. `false` turns off the reading of fog and world map: only smoke, no markers. For finding the cause of stutter. |
| `cave_detect_log` | `true` | Log lines of the cave detector and the cave map. |
| `cave_trace` | `false` | For reports about a wrong switch: writes `cave_trace-<n>.csv` next to the folder `cave_trails`, at most 20 minutes per session, without real places, names or ids. |
| `debug_logging` | `false` | More lines in the log, every 15 seconds. |
| `debug_reveal_map` | `false` | For tests only: shows the whole map as explored. |
| `legacy_render_hooks` | `false` | No effect on current builds. |

What the log lines mean: [troubleshooting.md](troubleshooting.md).
