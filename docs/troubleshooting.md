# Troubleshooting

[Documentation](README.md) · [Project page](../README.md)

- [Where the log is](#where-the-log-is)
- [Questions and answers](#questions-and-answers)
- [Which files must be there](#which-files-must-be-there)
- [A healthy start](#a-healthy-start)
- [Lines that mean a feature switched itself off](#lines-that-mean-a-feature-switched-itself-off)
- [Debug lines](#debug-lines)
- [The cave view switches wrongly](#the-cave-view-switches-wrongly)
- [Reporting a problem](#reporting-a-problem)

## Where the log is

The mod writes to the log of the loader that started it. Every line of this mod starts with
`[Minimap]`.

- Shroudtopia: `<Enshrouded folder>\shroudtopia.log`
- ESL Loader: `<Enshrouded folder>\esl\logs\esl-client.log`, or *Hilfe › Protokoll* (help, log) in its
  window.

The game folder: in Steam, right-click Enshrouded › Manage › Browse local files.

## Questions and answers

**The minimap does not show up.**

- Did you hide it? Press `F10` or numpad `*`.
- Are you in a world? In the main menu there is no minimap.
- Are there `[Minimap]` lines in the log at all? If not, the loader did not load the mod. If Shroudtopia
  says that `minimap_mod.dll` could not be loaded, install or repair the Microsoft Visual C++ 2015-2022
  Redistributable (x64). You get it from Microsoft: search for "Latest supported Visual C++
  Redistributable".
- Are `minimap_layer.dll` and `minimap_layer.json` next to `minimap_mod.dll`? Without them the mod
  cannot draw.
- Does the log say `overlay off: unsupported swapchain output`? Then the game uses an HDR mode the mod
  does not know. Only SDR and HDR10 work.
- With both loaders installed, only one copy of the minimap runs
  ([moving from Shroudtopia](compatibility.md#moving-from-shroudtopia-to-esl-loader)).

**The whole map is smoke and there are no markers.** The log says `fog-of-war hook unavailable`,
`live fog unavailable` or `world-map marker layout unavailable`. Usually a game update changed the code:
wait for a new version of the mod. If it says `live hooks disabled by config`, set `live_hooks` back to
`true` and restart the game.

**There are no shroud clouds or contour lines.** `map layer unavailable` means that
`embervale_shroud_1280.bin` or `embervale_height_1280.u16` is missing next to the DLL.

**I do not see other players or pings.** They are not drawn on current game builds
([why](configuration.md#markers)).

**The cave view comes on in my basement.** A basement or a rock overhang can count as a cave. Press `F7`
for the surface.

**The cave view stays on outside.** Next to a cave mouth it takes about 4 to 5 seconds. In gorges and in
ruins without a roof that lie lower than the land around them it takes about 10 seconds and 15 m of
walking. Under an arch or a big tree it takes about 10 seconds, and the high hall in the middle of a tower
changes to the surface map after that time too. `F7` switches at once.

**The view switches at a wrong place.** See [below](#the-cave-view-switches-wrongly).

**There is no floor plan in the cave view.** `cave layout unavailable` in the log means that
`embervale_caves.bin` is missing or was made for another build. Your paths still work. Some caves are
not in the plan, for example those you reach only by a long drop or with the grappling hook.

**All servers share one cave map.** That is the default. Give a server a name of its own with
`cave_world`. `cave_world_profiles` does it by itself but has not been tested in the game yet
([settings](configuration.md#cave-map)).

**How do I reset the cave map of a world?** Close the game and delete the file of the world in
`mods\minimap_mod\cave_trails`, or in `esl\data\minimap_mod\cave_trails` with ESL Loader.

**The game stutters.** Set `live_hooks` to `false`, restart the game and compare. The minimap then shows
only smoke and no markers, so set it back afterwards. `debug_logging` writes the frame times with and
without the minimap into the log ([debug lines](#debug-lines)).

**How do I turn the drawing off without removing the mod?** Hide the minimap with `F10`, or start the game with
the environment variable `DISABLE_EMBERVALE_MINIMAP_LAYER=1`.

**How do I go back to 1.0.0?** [Like this](compatibility.md#going-back-to-100).

## Which files must be there

With Shroudtopia:

```text
<Enshrouded folder>
├── enshrouded.exe
├── winmm.dll, shroudtopia.dll      Shroudtopia
├── shroudtopia.json                its settings, also those of the minimap
├── shroudtopia.log                 the log
└── mods
    └── minimap_mod
        ├── minimap_mod.dll         the mod
        ├── mod.json                mod info and default settings
        ├── minimap_layer.dll       Vulkan layer (required)
        ├── minimap_layer.json      its manifest (required)
        ├── embervale_realmap_512.rgba / _1024.rgba / _1280.rgba   map textures
        ├── embervale_minimap_icons.bin    marker icons
        ├── embervale_player_arrow.rgba    player arrow
        ├── embervale_minimap_frame.rgba, .vert.spv, .frag.spv   classic frame
        ├── embervale_pois.bin             fixed list of places (classic look only)
        ├── embervale_shroud_1280.bin      shroud zones
        ├── embervale_height_1280.u16      terrain height (contours, cave detection)
        ├── embervale_caves.bin            cave floor plans
        ├── embervale_mapdata.json         where the data comes from (not read by the mod)
        ├── src\mod.lua                    does nothing, for setups with EML
        └── cave_trails\                   made by the mod: your cave paths per world
```

The files `Enshrouded-Minimap-Plus-*` from the zip (license, notices, guides) are not needed by the game.
Keep or delete them.

With ESL Loader the mod is in `esl\mods`, its settings in `esl\config` and your cave paths
in `esl\data\minimap_mod\cave_trails`. To check the files, open *Hilfe › Bericht* (help, report)
in ESL Loader and press *Jetzt prüfen* (check now).

## A healthy start

The addresses in the lines depend on the game build.

- `[Minimap] named camera lookup | function=0x... | ... | tracking=enabled`
- `[Minimap] world-map marker layout | clear=0x... | ... | custom_available=1`
- `[Minimap] fog-of-war hook plan | system=0x... | call=0x... | reveal=0x...`
- `[Minimap] waypoint feed layout | ...` and `[Minimap] altar zone layout | ...`
- `[Minimap] load complete | ... | camera_hook=ready | fog_hook=ready | marker_hook=ready | ...`
- `[Minimap] loaded map layers | shroud=ok | height=ok`
- `[Minimap] Vulkan layer bridge active | ...`
- `[Minimap] Vulkan minimap renderer ready | ... | output=sdr | ... | draw=pergament-gpu` (in HDR10:
  `output=hdr10-pq | hdr_white=250`)
- with the cave map: `[Minimap] cave layout ready | ...` and `[Minimap] cave map ready | world=... `

## Lines that mean a feature switched itself off

The game keeps running in every case.

| Log line | Effect |
|---|---|
| `refusing hook <label>: rva 0x... is not a function start` | That hook is not installed (usually after a game update). |
| `fog-of-war hook unavailable: <reason>` or `live fog unavailable: <reason>; showing unexplored` | The whole disc shows smoke; world-map markers other than hints, custom pins and tombstones are hidden. |
| `live fog ambiguous: <n> FogOfWar objects; showing unexplored` | Several fog objects and none matched the local player; the disc shows smoke. |
| `iterator calls of player_camera_transform not verified; camera hook not installed` | No player position from the camera hook; no markers, marked point or altar zones either. |
| `world-map marker layout unavailable: <reason>` or `world-map marker capture disabled: <reason>` | No markers, marked point or altar zones. |
| `Pergament renderer unavailable; using classic widget \| reason=...` | The classic look is drawn instead. |
| `exception on the present path; frame presented unchanged \| stage=...` | An exception on the render thread was caught; that frame has no minimap. |
| `overlay off: unsupported swapchain output \| ...` | The game's output format is not SDR or HDR10; nothing is drawn. |
| `map layer unavailable \| file=... \| reason=...` | No shroud clouds or no contour lines (file missing next to the DLL). |
| `live hooks disabled by config (live_hooks=false)` | `live_hooks` is off: smoke only, no markers. |
| `waypoint feed unavailable: <reason>` / `waypoint feed disabled: <reason>` | No marked point (the rest works). |
| `waypoint feed ambiguous: <n> player entries, none at the camera; not drawn` | Multiplayer: the local player's entry could not be told apart; no marked point. |
| `altar zones unavailable: <reason>` / `altar zones disabled: <reason>` | No altar outlines; altar icons still show. |
| `Pergament renderer: no device memory properties from minimap_layer.dll; trying memory types in order` | An old `minimap_layer.dll` is installed; replace it with the one from the zip. |
| `cave layout unavailable \| ...` | `embervale_caves.bin` is missing or made for another build: the cave view shows the trail only. |
| `cave view unavailable \| ...` | The cave view could not be created on this GPU; the surface map stays. |
| `Pergament cave levels unavailable \| ...` | Only the current cave level is drawn, as with `cave_levels: "current"`. |
| `cave worlds \| worlds.json was damaged ...` | The list of worlds starts again (`cave_world_profiles`). The old list is kept as `worlds.json.bad`, the trail files stay. |
| `cave worlds \| ... \| worlds.json could not be written` | The mod may not find a world's trail again next time. Is the folder `cave_trails` write-protected? |
| `cave trace off \| reason=no file in the data folder` | `cave_trace` could not create its file, or there are 99 already. |

## Debug lines

With `debug_logging: true` (applies live) the mod adds status lines every 15 s:

- `[Minimap] waypoint | valid=1 | entries=1 | ... | set=1 | pos=(x, z)`: `set=1` while a point is
  marked.
- `[Minimap] altar zones | bases=.. | altars=.. | zones=.. | levels=..`: the altar levels it sees.
- `[Minimap] hook timing | window_s=15.0 | camera=... | present=...`: calls, total time and the
  slowest call of each hook.
- `[Minimap] minimap frames | window_s=15.0 | ...`: frame times with and without the minimap.

The cave detector and the cave map write their own lines (`[Minimap] cave ...`) unless
`cave_detect_log` is `false`; [cave-detect.md](cave-detect.md) and [cave-map.md](cave-map.md)
explain them.

## The cave view switches wrongly

The line `[Minimap] cave view=... | reason=...` says why it switched: `sky` or `sky near rock` (open
sky), `walked out` (neither rock nor sky for a while), `mapped` (a cave of the floor plan), `deep` (deep
under the terrain), `hall`, `jump` (fast travel, portal). For a report set `cave_trace` to `true`,
go there again and attach `cave_trace-<n>.csv` (next to the folder `cave_trails`). It holds no real places,
names or ids.

## Reporting a problem

[Open an issue](https://github.com/yourShika/Enshrouded-Minimap-Plus/issues/new/choose), in English or
German. Please include:

- the game build (Steam › Enshrouded › Properties › Updates),
- the version of the mod (`mod.json`) and the loader with its version,
- whether you played alone, as host or on a server,
- what you did and what happened,
- the `[Minimap]` lines of the log.

**Remove personal data from the log first:** your Windows user name in paths, names of servers and
players, addresses. Please do not report problems that happen with mods to Keen Games.
