# Enshrouded Minimap Plus

**An in-game minimap for Enshrouded with a parchment map, live fog of war, world-map markers and a cave map that draws the floor plan of the cave you are in.**

[![License: MIT](https://img.shields.io/badge/license-MIT-blue.svg)](LICENSE)
[![Enshrouded build](https://img.shields.io/badge/Enshrouded-build%2027410447-c49a5a.svg)](#requirements)
[![Platform](https://img.shields.io/badge/platform-Windows%20x64-0078d6.svg)](#requirements)
[![Loader](https://img.shields.io/badge/loader-Shroudtopia%200.1.1%20or%20Enshrouded%20Modloader-6b8e23.svg)](#requirements)
[![Release](https://img.shields.io/badge/release-v2.0.0-informational.svg)](RELEASE_NOTES.md)

![Minimap Plus in the game](docs/images/ingame.png)

Minimap Plus draws a round minimap straight into the game's own frame (no extra window and no
overlay program). It is a native mod for Shroudtopia or the Enshrouded Modloader and grew out of
[Enshrouded Minimap by elxokker](https://github.com/elxokker/Enshrouded-minimap). This edition
adds the "Pergament" map style, live markers, HDR10 support and a full cave map.

> Not affiliated with or endorsed by Keen Games. Use at your own risk; see the
> [disclaimer](#disclaimer).

---

## Contents

- [Features](#features)
- [Requirements](#requirements)
- [Installation](#installation)
- [Controls](#controls)
- [Configuration](#configuration)
- [How it works](#how-it-works)
- [Compatibility and game updates](#compatibility-and-game-updates)
- [Building from source](#building-from-source)
- [FAQ and troubleshooting](#faq-and-troubleshooting)
- [Credits](#credits)
- [License and game data](#license-and-game-data)
- [Disclaimer](#disclaimer)
- [Deutsch](#deutsch)

## Features

![Surface and cave view](docs/images/surface_vs_cave.png)

**On the surface (Pergament style, default)**

- Parchment map for the land you have explored, drifting dark smoke for the land you have not,
  read live from the game's own fog of war.
- Blue shroud clouds; zones above your `flame_level` can be drawn purple (deadly).
- Terrain contour lines, a north badge, a view cone and your player arrow.
- Only the markers the game's own world map lists: locations, altars, NPCs, your custom pins and
  tombstones (death markers). Hint markers are drawn faintly.
- Your marked point (the waypoint you set on the world map) pulses gently and sticks to the rim
  when it is far away; distant custom pins become small ticks on the rim.
- A dashed outline shows the build area of each of your flame altars (40 to 160 m, by level).
- Correct colours and brightness when the game runs in HDR10.
- The original "classic" look is still available (`map_style: "classic"`).

**Underground (cave map)**

- In a cave (after about 2 s) and in the Hollow Halls (at once) the minimap switches to a cave
  view: dark rock, the floor plan as dim parchment with ink walls, and the paths you have walked. Back
  on open ground the surface map returns within 2 s; next to a cave mouth and in gorges it takes
  longer (see [docs/cave-map.md](docs/cave-map.md) 1.2).
- All levels show at once: yours is bright, the others get darker the farther they are above or below
  you. Gold chevrons mark stairs, ladders and shafts; a ring marks where you came in.
- The trail is saved per world, so the map grows each time you explore.
- `F7` forces the surface or the cave view; a small badge on the rim shows that a view is forced.

![Cave floor plans](docs/images/cave_floor_plans.png)

| `cave_layout: "full"` vs `"near"` | `F7` forced views |
|---|---|
| ![cave_layout modes](docs/images/cave_layout_modes.png) | ![Forced view badge](docs/images/forced_view_badge.png) |

The minimap pictures above are offscreen renders from the project's GPU test (the same renderer
and shaders as in the game, with test positions); the first picture is a screenshot from the game.

## Requirements

- Windows 10 or 11, 64-bit, and the Steam version of **Enshrouded**.
- Made for Steam build **27410447**: the offline tests pass, the test in the game is still open for
  2.0.0. Version 1.0.0 was tested in the game on 27234833 and 27093864. The hooks are checked
  against the game's code when the game starts; features that do not match a build switch themselves
  off instead of crashing (see [Compatibility](#compatibility-and-game-updates)).
- One mod loader: the **Enshrouded Modloader** (the `-esl.zip` package, installed with its
  launcher), or the **Shroudtopia mod loader** installed in the game folder, from
  [github.com/s0t7x/shroudtopia/releases](https://github.com/s0t7x/shroudtopia/releases); tested
  with Shroudtopia 0.1.1. It loads `mods\<name>\<name>.dll`; a Shroudtopia setup has `winmm.dll`
  and `shroudtopia.dll` next to `enshrouded.exe`.
- The **Microsoft Visual C++ 2015-2022 Redistributable (x64)**, current version (`minimap_mod.dll` uses
  `MSVCP140.dll` and `VCRUNTIME140.dll`). Most Windows PCs with Steam games already have it; if
  not, install it from Microsoft (search for "Latest supported Visual C++ Redistributable").
- A GPU and driver with Vulkan (the game itself needs it).

## Installation

**Enshrouded Modloader:** open its launcher, choose "Paket installieren" and pick
`Enshrouded-Minimap-Plus-v2.0.0-esl.zip` (do not extract it). Settings and cave trails of a
Shroudtopia installation are taken over; the old files stay where they are. Only one copy of the
minimap runs at a time, whatever loader starts it. While Shroudtopia still loads the old copy, the new
one does not start: open "Andere Loader" in the launcher and choose "Shroudtopia ausschalten" (this
turns off every Shroudtopia mod and can be undone there).

**Shroudtopia:**

1. Install [Shroudtopia](https://github.com/s0t7x/shroudtopia/releases) if you do not have it yet
   (tested with Shroudtopia 0.1.1), and start the game once with it.
2. Close Enshrouded.
3. Download `Enshrouded-Minimap-Plus-v2.0.0-shroudtopia.zip` from the
   [Releases page](https://github.com/yourShika/Enshrouded-Minimap-Plus/releases).
4. Extract the zip **into the Enshrouded game folder** (`<Enshrouded folder>`, for example
   `C:\Program Files (x86)\Steam\steamapps\common\Enshrouded`; in Steam: right-click Enshrouded >
   Manage > Browse local files). The zip already contains the `mods\minimap_mod` folder.
   The files `Enshrouded-Minimap-Plus-*` from the zip (license, notices, install guides) are not
   needed by the game; keep or delete them (their names do not collide with the files of other mods).
5. If you had an older version of the minimap, replace the whole `mods\minimap_mod` folder
   (delete the old one first, or let the zip overwrite every file). Your cave trails in
   `mods\minimap_mod\cave_trails` can stay.
6. Start Enshrouded with Shroudtopia. The minimap appears at the bottom right once you are in a
   world.

The finished layout:

```text
<Enshrouded folder>
├── enshrouded.exe
├── shroudtopia.json            (Shroudtopia's config, see Configuration)
├── shroudtopia.log             (log file, see Troubleshooting)
└── mods
    └── minimap_mod
        ├── minimap_mod.dll     the mod
        ├── mod.json            mod info and default settings
        ├── minimap_layer.dll   Vulkan layer (required)
        ├── minimap_layer.json  its manifest (required)
        ├── embervale_realmap_512.rgba / _1024.rgba / _1280.rgba   map textures
        ├── embervale_minimap_icons.bin    marker icons
        ├── embervale_player_arrow.rgba    player arrow
        ├── embervale_minimap_frame.rgba, .vert.spv, .frag.spv   classic frame
        ├── embervale_pois.bin             static POI table (classic fallback only)
        ├── embervale_shroud_1280.bin      shroud zones
        ├── embervale_height_1280.u16      terrain height (contours, cave detection)
        ├── embervale_caves.bin            cave floor plans
        ├── embervale_mapdata.json         data provenance (not read by the mod)
        ├── src\mod.lua                    no-op file for EML setups
        └── cave_trails\                   created by the mod: your cave trails per world
```

To uninstall, delete `mods\minimap_mod`. It also holds `cave_trails`, your cave trails: copy that folder
first if you want to keep them. The mod never touches your save games.

## Controls

| Key | Action |
|---|---|
| `F10` | Show or hide the minimap (`toggle_key`; Numpad `*` also works) |
| `+` / `-` | Zoom in / out (main and numpad keys). In the cave view the zoom has its own steps. |
| `F7` | Cave view: **Auto** -> always **Surface** -> always **Cave** -> Auto (`cave_view_key`) |

The keys only count while the game is in front. If you switch to another window, the minimap stays
as it was: it does not blink when the mouse pointer appears or disappears there.

**Forced view badge.** While `F7` forces a view, a small badge sits on the rim opposite the
`N`: a light badge with a chevron up means "Surface forced", a dark badge with a chevron down
means "Cave forced". A forced view goes back to Auto by itself after fast travel, a portal, a
respawn or when you leave the world.

## Configuration

All settings live in Shroudtopia's config file `<Enshrouded folder>\shroudtopia.json` under
`mods.minimap_mod`. The mod reads the file again every second, so most changes apply while you
play. Keys you leave out use the defaults below (`mods\minimap_mod\mod.json` lists them under
`shroudtopia.default`). The mod itself never writes `shroudtopia.json`.

With the Enshrouded Modloader the same keys are on the settings page of the launcher; they are kept
per profile in `esl\config\<profile>\minimap_mod\settings.json`, as one object without the
`mods.minimap_mod` around it. The cave trails are then in `esl\data\minimap_mod\cave_trails`.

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

**General**

| Key | Default | What it does |
|---|---|---|
| `active` | `true` | Shroudtopia's on/off switch for the mod. |
| `position` | `"bottom-right"` | `"top-right"`, `"middle-right"` or `"bottom-right"`. |
| `toggle_key` | `"F10"` | Key that shows or hides the minimap (`F1`-`F24`, `insert`, `delete`, `home`, `end`, `pageup`, `pagedown`, `backspace`, `numpad-*` ...). |
| `map_style` | `"pergament"` | `"pergament"` (GPU parchment renderer) or `"classic"` (the original look). |
| `minimap_size` | `100` | Disc size in percent, 70-160 (100 = 125 px radius at 1080p). Pergament only. |
| `flame_level` | `0` | 0 = all shroud blue. 1-10 = shroud zones above this level are drawn purple. |
| `hdr_white_nits` | `250` | Brightness of white in HDR10, 80-400 (250 = the game's own UI). No effect in SDR. |
| `animate_fog` | `true` | Slow drift of smoke and clouds. |
| `heading_smoothing_ms` | `55` | Smoothing of the map rotation. |
| `max_icons` | `64` | Maximum number of location icons (8-128); the nearest are drawn. |
| `render_camera_fallback` | `true` | Recover the player position from render data if the normal feed stops after a game update. |
| `debug_logging` | `false` | Extra status lines in `shroudtopia.log` every 15 s. |

**Markers**

| Key | Default | What it does |
|---|---|---|
| `show_world_markers` | `true` | Locations, altars, NPCs and custom pins from the world map. |
| `show_hint_markers` | `true` | Hint markers, drawn faintly. |
| `show_death_markers` | `true` | Tombstones. |
| `show_waypoints` | `true` | Your marked point. |
| `show_pin_highlight` | `true` | The marked point pulses; `false` = plain gold diamond. |
| `pin_rim_clamp` | `true` | Keep the marked point at the rim when it is outside the disc. |
| `pin_rim_ticks` | `3` | Number of distant custom pins shown as ticks on the rim (0-8). |
| `show_altar_zones` | `true` | Dashed build area around your flame altars (Pergament only). |
| `altar_zone_fallback` | `0` | Edge in m (40/80/120/160) for an altar whose level cannot be read; 0 = no outline. |
| `show_other_players` | `true` | Other players (see the note below). |
| `show_pings` | `true` | Pings (see the note below). |
| `icon_style` | `"original"` | Classic style: `"original"` icons or `"world-map"` (gold frames). |
| `map_light` | `55` | Classic style: terrain lighting. |
| `map_sample_step` | `2` | Classic style: map sampling step. |
| `allow_static_poi_fallback` | `false` | Classic style only: show the static POI table when the world-map list cannot be read (this reveals places you have not found). |

Note: other players and pings worked on the older client 1076226. Their memory layout is not
known for the current builds, so on 27054636 and later they are not drawn.

**Cave map**

| Key | Default | What it does |
|---|---|---|
| `cave_map` | `true` | The cave view and its trail recording (Pergament only). |
| `cave_view_key` | `"F7"` | Key for Auto / Surface / Cave. |
| `cave_layout` | `"full"` | Floor plan under the trail: `"full"` (whole plan), `"near"` (only about 24 m around the paths you walked, grows as you explore) or `"off"`. |
| `cave_levels` | `"all"` | `"all"`: every level at once, yours bright and the others darker. `"current"`: only your level, as in 1.0.0. |
| `cave_map_save` | `true` | Save the trail per world in `mods\minimap_mod\cave_trails\<world>.bin`. `false` = memory only. |
| `cave_world` | `""` | Name of the trail file. Empty = automatic (`local-<slot>` for a local world, `online` on a server). Letters, digits, `_`, `-`, up to 32. |
| `cave_world_profiles` | `false` | Being tested. A trail of its own for every server, and a fresh one when a save slot gets a new world. The mod knows a world again by a salted hash of the server id or by your flame altars. See [docs/cave-map.md](docs/cave-map.md) 2.8. |
| `cave_detect_log` | `true` | Log lines of the cave detector and the cave map. |
| `cave_trace` | `false` | For bug reports about a wrong switch: writes `cave_trace-<n>.csv` next to the `cave_trails` folder, at most 20 minutes per session, without real places, names or ids. |

**Advanced**

| Key | Default | What it does |
|---|---|---|
| `live_hooks` | `true` | Read at game start. `false` disables the fog and world-map hooks (smoke only, no markers); for troubleshooting stutter. |
| `debug_reveal_map` | `false` | Debug only: shows the whole map as explored. |
| `legacy_render_hooks` | `false` | No effect on current builds. |

## How it works

- **Loading.** The mod loader loads `minimap_mod.dll` before the game creates its Vulkan instance.
  The mod adds its own folder to `VK_ADD_IMPLICIT_LAYER_PATH` for the game process only, so the
  Vulkan loader picks up `minimap_layer.json`. Nothing is registered system-wide. Setting the
  environment variable `DISABLE_EMBERVALE_MINIMAP_LAYER=1` turns the layer off.
- **Drawing.** The layer hands the game's device, queue, swapchain and present calls to the mod,
  which records the minimap into the game's swapchain image right before it is presented (SDR
  and HDR10 swapchains; unknown formats are left alone).
- **Reading the game.** At start the mod finds the game systems it needs by name and checks their
  code bytes. It then reads the player position and camera heading, the fog-of-war reveal and the
  world map's own marker list. Every read is guarded and validated; a check that fails turns only
  that feature off and writes one log line.
- **Cave map.** A detector compares your height with the terrain (`embervale_height_1280.u16`)
  and the Hollow Halls boxes to decide surface, underground or hall. The trail is recorded from
  your position. The floor plan comes from `embervale_caves.bin`, which `tools/cavegen` computes
  offline from the game's voxel world. Details: [docs/cave-map.md](docs/cave-map.md) and
  [docs/cave-detect.md](docs/cave-detect.md).
- **Files the mod writes.** Only log lines, the files in `cave_trails` and, with `cave_trace`, the trace files next to that folder. It does not write saves, game files or `shroudtopia.json`.

![Cave data of the whole world](docs/images/cave_data_overview.png)

*The cave floors of the whole world in `embervale_caves.bin` (orange), generated from the game files.*

## Compatibility and game updates

- **Game updates.** Hook targets and memory layouts are verified at every start. After an update
  that changes them, the affected features switch off (for example: smoke only and no markers)
  and the log names the reason; the game keeps running. Check the
  [Releases](https://github.com/yourShika/Enshrouded-Minimap-Plus/releases) for an updated build.
- **Map data.** The map textures, shroud and height layers come from the game data of the
  December 2026 builds (27054636 and later); the cave floor plans from build 27093864 (data
  1317040). The mod cannot see which build the game runs, so after an update that changes the
  world the plan may differ from the game until the data is regenerated (see below).
- **Multiplayer.** The minimap is client-side and only shows what your own client knows. As a
  client in someone else's world some features are unverified and fail closed (smoke, no markers).
- **Other mods.** Works next to other Shroudtopia mods. With EML installed as well, keep
  Shroudtopia for this mod (EML does not load `minimap_mod.dll`); if EML with `dbghelp.dll` crashes
  on start, try EML's `dinput8.dll` proxy instead.

### Regenerating the game data after an update

The generators read the game files read-only and never write into the game folder.

| Data | Tool |
|---|---|
| Shroud and height layers | `node tools/mapdata/extract_mapdata.js --game "<Enshrouded folder>" --out assets --cache <scratch>/mapdata-cache` |
| Map textures `embervale_realmap_*.rgba` | `node tools/mapdata/render_realmap.js --assets assets` (after the step above) |
| Check the map data | `node tools/mapdata/verify_mapdata.js --assets assets --out build/mapdata_preview` |
| Cave floor plans `embervale_caves.bin` | `tools/cavegen` (steps in [tools/cavegen/README.md](tools/cavegen/README.md)); then update `kExpectedBuild` / `kExpectedData` in `src/rework/cave_layout.h` |
| Hollow Halls boxes | `node tools/cavedata/gen_halls.js` -> `src/rework/cave_halls_table.h` |

Node.js 22.15 or newer is needed for the zstd decompression.

## Building from source

Requirements: Windows, **Visual Studio 2022** (Community or Build Tools) with the *Desktop
development with C++* workload (MSVC **v143**, Windows 10/11 SDK). No other dependencies; the
SPIR-V shaders are compiled into `src/rework/minimap_shaders_spv.h` (regenerate them with
`tools/build_shaders.ps1 -DxCompiler <dxcompiler.dll with SPIR-V>` only if you change a shader).

```powershell
git clone https://github.com/yourShika/Enshrouded-Minimap-Plus.git
cd Enshrouded-Minimap-Plus
# builds minimap_mod.dll and minimap_layer.dll (Release|x64)
powershell -ExecutionPolicy Bypass -File .\build-release.ps1
# ... and writes both zips (-shroudtopia, -esl) to dist\
powershell -ExecutionPolicy Bypass -File .\build-release.ps1 -Package
# one compiler process at idle priority, while a game runs
powershell -ExecutionPolicy Bypass -File .\build-release.ps1 -LowPriority
```

Outputs: `build\x64\Release\mods\minimap_mod.dll` and `build\layer\minimap_layer.dll`. The game
data in `assets\` is part of the repository (see [License and game data](#license-and-game-data)),
so a fresh clone builds, tests and packages without the game installed.

The version is written only in `assets/mod.json`; the build takes it from there and checks both DLLs.

Tests: `tests\run-tests.ps1` builds and runs all offline tests; [tests/README.md](tests/README.md)
explains them. Most run without the game. Three tests also check copies of `enshrouded.exe`: pass the path of your own copy, or
`--no-exe` to skip that part. The GPU tests render offscreen on the first discrete GPU (`--gpu <part of the name>` picks
another one).

Repository layout:

| Path | What |
|---|---|
| `src/dllmain.cpp` | mod entry, hooks, config, present path |
| `src/rework/` | renderer, fog, markers, waypoints, altars, cave detector, cave map, floor plan |
| `src/vk_layer/` | the implicit Vulkan layer |
| `shaders/` | HLSL sources of the shaders |
| `include/` | Shroudtopia headers |
| `sdk/` | interface of the Enshrouded Modloader (frozen copy, checked by hash) |
| `packaging/` | manifest, settings page and German guides of the release packages |
| `assets/` | runtime data copied next to the DLL |
| `tools/` | data generators, validators and the offscreen GPU test |
| `tests/` | unit and integration tests |

## FAQ and troubleshooting

**Where is the log?** With the Enshrouded Modloader `<Enshrouded folder>\esl\logs\esl-client.log`,
with Shroudtopia `<Enshrouded folder>\shroudtopia.log`. All lines of this mod start with
`[Minimap]`. A healthy start contains `load complete`, `loaded map layers | shroud=ok | height=ok`
and `Vulkan minimap renderer ready`.

**The minimap does not show up.**
- Is Shroudtopia installed and does the log contain `[Minimap]` lines at all? If Shroudtopia
  reports that `minimap_mod.dll` could not be loaded, install or repair the
  Microsoft Visual C++ 2015-2022 Redistributable (x64).
- Are `minimap_layer.dll` and `minimap_layer.json` next to `minimap_mod.dll`? Without the layer
  the mod cannot draw.
- Did you hide it with `F10` (or Numpad `*`)? Press it again.
- `overlay off: unsupported swapchain output` means the game uses an output format the mod does
  not know (only SDR and HDR10 are supported).

**The whole disc is smoke and there are no markers.** The log will say `fog-of-war hook
unavailable`, `live fog unavailable` or `world-map marker layout unavailable`. That usually means a
game update changed the code; wait for an update of the mod.

**No shroud clouds or contour lines.** `map layer unavailable` means `embervale_shroud_1280.bin`
or `embervale_height_1280.u16` is missing next to the DLL.

**The cave view switches in my basement.** A basement or a rock overhang can count as a cave.
Press `F7` to force the surface view.

**The view switches at a wrong place.** Set `cave_trace` to `true`, walk there again and attach the
`cave_trace-<n>.csv` to your report.

**All servers share one cave map.** That is the default. `cave_world` gives a server its own name by
hand; `cave_world_profiles` does it by itself but has not been tested in the game yet.

**There is no floor plan in the cave view.** `cave layout unavailable` in the log means
`embervale_caves.bin` is missing or was made for another build. The trail still works.

**How do I reset the cave map of a world?** Delete its file in `mods\minimap_mod\cave_trails`
while the game is closed.

More log lines and what they mean: [docs/troubleshooting.md](docs/troubleshooting.md).

**Reporting a problem.** Open an issue with the game build (Steam > Enshrouded > Properties >
Updates shows the build ID), the mod version, what you did and the `[Minimap]` lines of
the log. Remove anything personal from the log before you post it.

## Credits

- **[elxokker](https://github.com/elxokker)** - the original
  [Enshrouded Minimap](https://github.com/elxokker/Enshrouded-minimap): the in-game minimap, the
  hooks, the map and icon assets and the classic style. This repository keeps its history.
- **Nick Herks** ([Aerox912](https://github.com/Aerox912)) - live player markers, pings and
  waypoints, world-map mirroring, death markers, the camera tracking fix and the renderer
  robustness work with its tests.
- **[yourShika](https://github.com/yourShika)** - Pergament renderer, Vulkan layer bridge, ports to
  the 2026 game builds, HDR10 and the cave map.
- **Keen Games** - Enshrouded and the game data the map is drawn from.
- The **[Shroudtopia](https://github.com/s0t7x/shroudtopia)** mod loader (MIT License); its
  interface headers are in `include/`.
- Parts of the code and the documentation were written with the help of Claude (Anthropic).

## License and game data

The source code is released under the [MIT License](LICENSE): Copyright (c) 2024 Miguel
Oppermann (the original project) and Copyright (c) 2026 yourShika and contributors.
See [THIRD-PARTY-NOTICES.md](THIRD-PARTY-NOTICES.md).

**Game data notice.** The data files in `assets/` and in the release zip that come from the game
(the map textures, the marker icon atlas, the POI table, the shroud and height layers, the cave
floor plans `embervale_caves.bin`), as well as the Hollow Halls table in
`src/rework/cave_halls_table.h` and `tools/cavedata/halls_27093864.json`, are derived from the
game files of *Enshrouded* by Keen Games. They are the property of Keen Games, are **not** covered
by the MIT license and are included only so that the mod can interoperate with the game and draw
the game's own map. They will be removed on request of the rights holder.

## Disclaimer

This is an unofficial fan project. It is not affiliated with, endorsed by or supported by
Keen Games. Enshrouded is a trademark of its owners. The mod hooks into the running game; use it
at your own risk, keep backups of your saves, and use it in single player or on your own server
with players who agree. Do not report problems that happen with mods installed to Keen Games.

---

## Deutsch

**Enshrouded Minimap Plus** ist eine Minimap direkt im Spielbild: Pergament-Karte für erkundetes
Land, Rauch für Unerkundetes (live aus dem Nebel des Spiels), die Marker der Weltkarte, dein
markierter Punkt, die Baubereiche deiner Flammenaltäre und eine Höhlenkarte mit Grundriss.

**Installation mit dem Enshrouded Modloader**

Im Launcher "Paket installieren" wählen und `Enshrouded-Minimap-Plus-v2.0.0-esl.zip` auswählen (nicht
entpacken). Einstellungen und Höhlenwege aus Shroudtopia werden übernommen, die alten Dateien bleiben.

**Installation mit Shroudtopia**

1. [Shroudtopia](https://github.com/s0t7x/shroudtopia/releases) installieren (falls noch nicht
   vorhanden; getestet mit Shroudtopia 0.1.1) und das Spiel einmal damit starten.
   Außerdem wird die aktuelle Version der Microsoft Visual C++ 2015-2022 Redistributable (x64)
   benötigt (auf den meisten Spiele-PCs schon vorhanden).
2. Spiel schließen und `Enshrouded-Minimap-Plus-v2.0.0-shroudtopia.zip` von der
   [Releases-Seite](https://github.com/yourShika/Enshrouded-Minimap-Plus/releases) laden.
3. Das Zip **in den Spielordner** entpacken (Steam: Rechtsklick auf Enshrouded > Verwalten >
   Lokale Dateien durchsuchen). Danach gibt es `mods\minimap_mod` mit `minimap_mod.dll`,
   `minimap_layer.dll`, `minimap_layer.json` und den Datendateien.
4. Eine ältere Version vorher löschen oder komplett überschreiben. Der Ordner `cave_trails` mit
   deinen Höhlenspuren darf bleiben.
5. Spiel mit Shroudtopia starten.

**Tasten**

- `F10`: Minimap ein/aus.
- `+` / `-`: Zoom (im Höhlenmodus mit eigener Zoomstufe).
- Die Tasten zählen nur, solange das Spiel im Vordergrund ist. In einem anderen Fenster bleibt die
  Minimap so stehen, wie sie war.
- `F7`: Höhlenansicht Auto / immer Oberfläche / immer Höhle. Ist eine Ansicht erzwungen, zeigt
  der Rand gegenüber dem N ein kleines Abzeichen (hell mit Pfeil nach oben = Oberfläche, dunkel
  mit Pfeil nach unten = Höhle). Nach Schnellreise, Portal oder beim Verlassen der Welt springt
  es von selbst auf Auto zurück.

**Höhlenmodus.** In einer Höhle (nach etwa 2 Sekunden) und in den Hallen der Erloschenen (sofort)
zeigt die Minimap den Grundriss der Höhle und die Wege, die du gelaufen bist. Alle Etagen sind
gleichzeitig zu sehen: deine hell, die anderen dunkler (`cave_levels`: `"all"` oder `"current"`).
Draußen auf offenem Gelände kommt die normale Karte nach höchstens 2 Sekunden zurück. Am Hang direkt
neben dem Höhleneingang dauert es etwa 4 bis 5 Sekunden, in Schluchten und offenen Ruinen unter der
Höhe des Geländes etwa 10 Sekunden, und nur, wenn du läufst. `F7` wechselt sofort zur Oberfläche.
Goldene Pfeile zeigen Treppen und Schächte, ein Ring den Eingang. Die Spur wird pro Welt in
`mods\minimap_mod\cave_trails` gespeichert; Datei löschen = Höhlenkarte dieser Welt zurücksetzen.
`cave_layout` in `shroudtopia.json`: `"full"` (ganzer Grundriss), `"near"` (nur etwa 24 m um
deine Wege) oder `"off"`. `cave_world_profiles` führt für jeden Server eine eigene Höhlenkarte; das
ist implementiert, der Test im Spiel ist aber noch offen, deshalb ist es normalerweise aus.

**Einstellungen** stehen in `<Spielordner>\shroudtopia.json` unter `mods.minimap_mod` (Tabellen
oben unter [Configuration](#configuration)). Die Datei wird jede Sekunde neu gelesen.

**Probleme?** Das Protokoll ist mit dem Enshrouded Modloader `<Spielordner>\esl\logs\esl-client.log`,
mit Shroudtopia `<Spielordner>\shroudtopia.log` (Zeilen mit `[Minimap]`). Nach
einem Spiel-Update schalten sich nicht passende Teile selbst ab, das Spiel läuft weiter.

**Hinweis.** Inoffizielles Fanprojekt, nicht mit Keen Games verbunden. Die Kartendaten stammen aus
den Spieldateien von Enshrouded und gehören Keen Games. Nutzung auf eigene Gefahr.
