<p align="center">
  <img src="docs/images/icon.png" width="112" height="112" alt="Enshrouded Minimap Plus icon">
</p>

<h1 align="center">Enshrouded Minimap Plus</h1>

<p align="center">
A round minimap in the game's own picture: a parchment map with live fog of war and the markers of your world map.<br> In caves it
switches to the floor plan of the cave and the paths you have walked.
</p>

<p align="center">
  <a href="https://github.com/yourShika/Enshrouded-Minimap-Plus/releases"><b>Download</b></a> ·
  <a href="docs/README.md"><b>Documentation</b></a> ·
  <a href="README.de.md"><b>Deutsch</b></a>
</p>

<p align="center">
  <a href="https://github.com/yourShika/Enshrouded-Minimap-Plus/releases"><img alt="Latest release" src="https://img.shields.io/github/v/release/yourShika/Enshrouded-Minimap-Plus?label=release&color=D09C4E"></a>
  <img alt="Windows x64" src="https://img.shields.io/badge/platform-Windows%20x64-3F8579">
  <img alt="Loader: ESL Loader or Shroudtopia 0.1.1" src="https://img.shields.io/badge/loader-ESL%20Loader%20%7C%20Shroudtopia%200.1.1-3F8579">
  <a href="docs/compatibility.md"><img alt="Enshrouded build 27410447" src="https://img.shields.io/badge/Enshrouded%20build-27410447-3F8579"></a>
  <a href="LICENSE"><img alt="Non-commercial license" src="https://img.shields.io/badge/license-non--commercial-15211F"></a>
</p>

> [!NOTE]
> **How far 2.0.0 is tested:** played for several hours alone in a world of its own, with ESL Loader. The newest changes to the
> cave view, in a cellar and in caves without a floor plan, were only checked without the game, and so was the package for
> Shroudtopia. If the view is wrong, F7 switches it.

---

<p align="center">
  <img src="docs/images/ingame.png" width="98%" alt="The game with the minimap at the bottom right and the build area of a flame altar as a dashed outline">
</p>
<p align="center">
  <img src="docs/images/map-surface.png" width="32%" alt="Surface: explored land as parchment, smoke, blue shroud, markers and altar build areas">
  <img src="docs/images/map-markers.png" width="32%" alt="Markers around the player: marked point, custom pin, tombstone, location, ping and another player">
  <img src="docs/images/map-cave-levels.png" width="32%" alt="Cave: your own level bright, the levels above and below darker, with the path you walked">
</p>
<p align="center"><sub>Top: a real screenshot of version 1.0.0. Round pictures: drawn by the mod's own renderer outside the game, at test
positions.<br>The middle one shows the small markers around the player; other players and pings are not drawn on current game
builds.</sub></p>

## What it does

**On the surface**

- **Parchment map with live fog.** Land you have explored is parchment, the rest is drifting dark smoke, read from the game's own
  fog of war. With contour lines, a north badge, a view cone and your arrow.
- **Shroud.** Blue clouds show where it is. Set your `flame_level`, and zones above it turn purple.
- **The markers of your world map**, and only those: locations, altars, NPCs, your pins and tombstones. Hints are faint.
- **Your marked point** pulses gently and stays on the rim when it is far away. Distant pins become small ticks there.
- **Flame altars.** A dashed outline shows the build area of each of your altars, 40 to 160 m by level.

**In caves**

- **It switches by itself:** after about 2 seconds in a cave, at once in the Hollow Halls, and back within 2 seconds on open ground.
- **The floor plan** of caves, mines, night temples and the Hollow Halls, with ink walls. On top of it the paths you walked.
- **All levels at once.** Yours is bright, the others get darker the farther they are above or below you. Gold chevrons mark stairs,
  ladders and shafts, a ring marks where you came in.
- **It remembers.** Your paths are saved per world, so the map grows each time you explore.

**The picture**

- **Drawn into the game's own frame,** without an extra window or overlay program.
- **SDR and HDR10** with matching colours and brightness.
- **Size, place and look** as you like, and the "classic" look of the original minimap is still there.

## Install

You need Windows 10 or 11 (64-bit; Linux, Wine and Proton are not tested), the Steam version of Enshrouded, the current **Microsoft
Visual C++ 2015-2022 Redistributable (x64)** (most PCs with Steam games have it) and **one** of the two loaders.

### With ESL Loader

1. Close Enshrouded and open [ESL Loader](https://github.com/yourShika/Enshrouded-Modloader) 0.11.0 or later (it was called
   Enshrouded Modloader before). The first time, press "ESL Loader einrichten" (set up) on the page "Mods".
2. Take the zip that ends in `-esl.zip` from
   [Releases](https://github.com/yourShika/Enshrouded-Minimap-Plus/releases), drag it into the window and press "Installieren"
   (install). Do not extract it.
3. Press "Spielen" (play). The minimap is on after it is installed.

### With Shroudtopia

1. Install [Shroudtopia](https://github.com/s0t7x/shroudtopia/releases) 0.1.1 and start the game once with it.
2. Close Enshrouded and take the zip that ends in `-shroudtopia.zip` from
   [Releases](https://github.com/yourShika/Enshrouded-Minimap-Plus/releases).
3. Extract it **into the game folder** (Steam: right-click Enshrouded › Manage › Browse local files) and replace existing files.
   Your cave paths in `mods\minimap_mod\cave_trails` can stay.
4. Start the game. The minimap appears at the bottom right once you are in a world.

Settings and cave paths of a Shroudtopia installation are taken over; the old files stay. Only one minimap runs at a time: [moving
from Shroudtopia](docs/compatibility.md#moving-from-shroudtopia-to-esl-loader). Not checked in the game yet.

**Remove it:** with Shroudtopia, delete `mods\minimap_mod`; copy `cave_trails` first if you want to keep your cave paths. In ESL
Loader, press "…" next to the minimap and then "Entfernen …" (remove).

## Keys

| Key | Action |
| --- | --- |
| `F10` or numpad `*` | Show or hide the minimap |
| `+` / `-` | Zoom, also on the numpad. The cave view has a zoom of its own |
| `F7` | Cave view: automatic, always surface, always cave |

They only count while the game is in front. `F10` and `F7` can be changed. While `F7` forces a view, a small badge sits on the rim
opposite the N; fast travel, a portal, a respawn or leaving the world goes back to automatic.

## Settings

With Shroudtopia they are in `shroudtopia.json` in the game folder, under `mods` › `minimap_mod`; in ESL Loader press
"Einstellungen" (settings) next to the minimap. Almost everything applies while you play. The ones you may want first:

| Setting | Values | Default |
| --- | --- | --- |
| `position` | `top-right`, `middle-right`, `bottom-right` | `bottom-right` |
| `minimap_size` | 70 to 160 percent | `100` |
| `flame_level` | 0 to 10; shroud above it is purple, 0 = all blue | `0` |
| `cave_layout` | `full`, `near` (only around your paths), `off` | `full` |
| `cave_levels` | `all`, `current` (only your level) | `all` |

**[All settings](docs/configuration.md)**, with an example, the names of the keys and the pictures.

## Good to know

- **Other players need nothing.** The minimap is only on your PC and shows only what your own game knows. As a guest in another
  player's world some parts are not verified and may stay off (smoke, no markers).
- **Other players and pings are not drawn** on current game builds, although there are settings for them.
- **After a game update** parts that no longer fit switch themselves off and the game keeps running. The log says why.
- **The floor plan** comes from game build 27410447. Buildings, water and your own digging are not in it, and overhangs such as
  giant trees can show up. A cellar can count as a cave: press `F7`.
- **Back from a cave** takes longer than 2 seconds next to a cave mouth, under an arch, in gorges and in ruins without a roof. `F7` switches at
  once.
- **Resetting a cave map:** quit the game and delete the file of that world in `cave_trails`. Normally all servers share one map.
  `cave_world_profiles` keeps one for each, but it is not checked in the game yet and therefore off.
- **Together with [Enshrouded Loot Magnet](https://github.com/yourShika/Enshrouded-Loot-Magnet):** update both to 2.0.0 or later.
  The menu on `F9` is no longer part of the minimap.
- **It never touches your saves** and writes only log lines, cave paths and, if you turn it on, a trace file.

## Documentation

| Page | What is in it |
| --- | --- |
| [Settings](docs/configuration.md) | Every setting, place, size and keys |
| [Troubleshooting](docs/troubleshooting.md) | Questions and answers, where the log is, what its lines mean |
| [Compatibility](docs/compatibility.md) | Game builds, loaders, other mods, multiplayer |
| [Building](docs/building.md) | Build, tests, how it works, new game data after an update |
| [Cave map](docs/cave-map.md) | How the cave view decides, records and draws |
| [Changelog](CHANGELOG.md) | What changed in each version |

Something does not work? Try [Troubleshooting](docs/troubleshooting.md), then [open an
issue](https://github.com/yourShika/Enshrouded-Minimap-Plus/issues/new/choose).

## Build

You need Visual Studio 2022 with *Desktop development with C++*. The game is not needed.

```powershell
git clone https://github.com/yourShika/Enshrouded-Minimap-Plus.git
cd Enshrouded-Minimap-Plus
powershell -ExecutionPolicy Bypass -File .\build-release.ps1 -Package   # both zips in dist\
```

Tests, options and the map of the repository: [docs/building.md](docs/building.md).

## Credits

- **[elxokker](https://github.com/elxokker)**: the original [Enshrouded Minimap](https://github.com/elxokker/Enshrouded-minimap):
  the in-game minimap, the hooks, the map and icon assets and the classic style. This repository keeps its history.
- **Nick Herks** ([Aerox912](https://github.com/Aerox912)): live player markers, pings and waypoints, world-map mirroring, death
  markers, the camera tracking fix and the renderer robustness work with its tests.
- **[yourShika](https://github.com/yourShika)**: Pergament renderer, Vulkan layer bridge, ports to the 2026 game builds, HDR10 and
  the cave map.
- **Keen Games**: Enshrouded and the game data the map is drawn from.
- The **[Shroudtopia](https://github.com/s0t7x/shroudtopia)** mod loader (MIT License); its interface headers are in `include/`.
- Parts of the code and the documentation were written with the help of Claude (Anthropic).

## License

Copyright (c) 2026 yourShika, [non-commercial license](LICENSE), from version 2.0.0 on:

- **Allowed:** use, copy and change it for yourself, free of charge.
- **Only with prior written permission of yourShika:** selling it, paid products or services, work for clients, SaaS and every
  other commercial use. To ask, open an issue.
- The original project, Copyright (c) 2024 Miguel Oppermann, the work of Nick Herks and the files in `sdk/` stay under the MIT
  License, and so does version 1.0.0. See [THIRD-PARTY-NOTICES.md](THIRD-PARTY-NOTICES.md).

**Game data.** The files in `assets/` and in the zips that come from the game (map textures, marker icons, the POI table, the shroud
and height layers, the cave floor plans `embervale_caves.bin`), the Hollow Halls table in `src/rework/cave_halls_table.h` and
`tools/cavedata/halls_27093864.json` are derived from the game files of *Enshrouded*. They are the property of Keen Games, are
**not** covered by these licenses and are included only so that the mod can work with the game and draw the game's own map. They
will be removed on request of the rights holder.

**An unofficial fan project,** not affiliated with, endorsed by or supported by Keen Games. Enshrouded is a trademark of its owners.
The mod hooks into the running game: use it at your own risk, back up your world and your character, and play with it alone or on
your own server with players who agree. Do not report problems that happen with mods to Keen Games.
