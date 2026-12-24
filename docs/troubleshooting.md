# Troubleshooting: log lines

The mod writes to the log of the loader that started it. Every line of this mod starts with
`[Minimap]`.

- Enshrouded Modloader: `<Enshrouded folder>\esl\logs\esl-client.log`, or the page *Protokoll* in the
  launcher.
- Shroudtopia: `<Enshrouded folder>\shroudtopia.log`

The addresses in the lines depend on the game build.

## A healthy start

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

Please include the game build (Steam > Enshrouded > Properties > Updates), the mod version
(`mod.json`), what you did, and the `[Minimap]` lines of the log. Check the log for
personal data (user names in paths, server names) and remove it before posting.
