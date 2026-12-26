# Cave map ("Höhlenmodus"), step 2

Underground and in Hollow Halls the Pergament minimap switches to a cave view: a dark disc
with the paths the player has walked, drawn as light parchment trails. All levels show at once:
the current one is bright, the others are darker (section 3.2), gold chevrons mark steep ways up
or down and a ring marks where the player came in. The trail is recorded by the mod itself from the player position it
already has; it is saved per world next to the DLL. Under the trail a **floor plan** (section
3.1, config `cave_layout`) shows the floors and walls of the caves around the player. It comes
from `assets/embervale_caves.bin`, which `tools/cavegen` generates offline from the local game
files; no game memory is read for it and none is written.

- Code: `src/rework/cave_map.h/.cpp` (namespace `MinimapCaveMap`), the cave pipeline in
  `src/rework/gpu_minimap.h/.cpp`, the shader `shaders/pergament_cave.hlsl` (four SPIR-V arrays
  in `src/rework/minimap_shaders_spv.h`), the integration in `src/dllmain.cpp`
  (`ServiceCaveMap`, `RecordPergamentUploadsLocked`, `DrawMinimapWidgetPergament`,
  `UpdateCaveViewHotkey`, `ApplyMinimapZoomKeys`).
- Floor plan: `src/rework/cave_layout.h/.cpp` (namespace `MinimapCaveLayout`: reader, near
  mask, the underlay provider), `ServiceCaveLayout` in `src/dllmain.cpp`, the generator and the
  format in `tools/cavegen/` (`README.md`, `FORMAT.md`), the data in `assets/embervale_caves.bin`.
- Levels: `src/rework/cave_levels.h/.cpp` (the raster of all levels, pure). World profiles:
  `src/rework/cave_worlds.h/.cpp` (section 2.8). Trace: `src/rework/cave_trace.h` (section 5.3).
- Signal: the step-1 detector (`docs/cave-detect.md`), unchanged, plus a 64-entry sample ring
  it fills for the map.
- Tests: `tests/cave_map_test.cpp`, `cave_layout_test.cpp`, `cave_levels_test.cpp` and
  `cave_worlds_test.cpp` (no game, no GPU), the cave cases of
  `tools/gpu_offscreen_test.cpp` and `tests/present_gpu_test.cpp`, the config checks of
  `tests/map_features_test.cpp` (see `tests/README.md`).
- Pergament only. `map_style=classic` keeps the surface widget and records nothing.

## 1. Behaviour

### 1.1 View modes and the key

`cave_view_key` (default **F7**) cycles **Auto -> Surface -> Cave -> Auto**. The mode starts
as Auto in every process and is not saved (the mod never writes `shroudtopia.json`). The key
is polled with the other minimap keys (`GetAsyncKeyState(vk) & 1`), only while the game is in front,
and ignored while `cave_map=false` and with `map_style=classic` (then one line per session
says why).

A forced mode (Surface or Cave) holds while walking, also into and out of caves, but falls back
to **Auto by itself** at:
- the next jump of the detector (`cave jump`: fast travel, a portal into or out of a Hollow
  Hall, a respawn) - the auto view decides from that sample on (`Core::Feed`, a `Mode` note;
  `Update` publishes Auto unless the key was pressed again meanwhile);
- every session end: `ResetSession` (world change, Deactivate, Unload), a new world key
  without a session end, the detector's session reset.
Each fall-back writes one line (`cave view mode=auto (was cave) | reason=jump | view=surface`,
reasons `jump`, `session end`, `world change`, `detector reset`). Before this, forced Cave
pressed in a hall (where it looks exactly like Auto) stayed on after the fast travel home and
showed the cave view there (log of 2026-12-06, 08:56 -> 09:17:30Z).

While a mode is forced the Pergament minimap shows a small badge on the rim opposite the N
badge (it orbits with the map like the N badge): forced Cave = dark disc with a light chevron
pointing down, forced Surface = parchment disc with a dark chevron pointing up, both with the
gold rim of the N badge (`FrameParams::forcedView`, drawn from the dot and chevron sprite
modes, no new shader or font). Rim pins keep clear of it as of the N badge. In Auto nothing is
drawn and every frame is byte-identical to before.

Key rules (`ResolveViewKey`): 0, F1, F12, Numpad * and `toggle_key` are
rejected; the fallback is F7, or F6 when F7 is the toggle key. A rejected
value writes one `cave view key` line.

+/- change the cave view's own zoom step (5..9, default 6; disc radius about 101/77/58/44/33 m)
while it is shown, the surface zoom otherwise. The surface zoom step is never touched by the
cave view.

### 1.2 Auto view

`MinimapCaveMap::ViewController` (pure) takes every detector sample as evidence for open sky, for
rock or for neither. The time adds up, and the view switches when there is enough of it. Two
sources count: the depth under the lowest terrain around (detector) and whether the player stands
on a mapped cave floor (`Reader::Probe`, the floor plan). The plan is not complete, so "not in the
plan" is never evidence for the surface.

| Evidence | Condition |
|---|---|
| sky | depth <= 1 m, and not on a mapped cave floor or at terrain height (not more than 1 m under it) without being inside |
| rock | on a mapped cave floor under the terrain, or on one that is "inside" at any height (below), or deeper than 8 m, or in a Hollow Hall |
| neither | the rest: a cave at -2 m that is not in the plan, a gorge floor, an overhang |

**Inside.** A cellar in a slope is as high as the terrain around it, so height alone does not tell it from the ground under a
rock arch. The plan marks the floors that are at least 4 m from the open sky, walked over covered floors, in a place that
reaches 10 m or more from it and has 200 m² or more below the terrain (`tools/cavegen/FORMAT.md`). On those, terrain
height counts for nothing. A smaller cellar at terrain height still counts as the surface.

| Current | Enough evidence | Result | reason= |
|---|---|---|---|
| surface view | in a Hollow Hall | cave at once | `hall` |
| surface view | 6 s deeper than 8 m or inside; on a mapped cave floor each second counts fourfold (1.5 s). Sky takes it away twice as fast | cave | `deep`, `mapped` |
| cave view | 1.3 s of sky. Rock takes it away twice as fast | surface | `sky` |
| cave view | 4 s of sky under terrain height with a mapped cave floor within 3 m (or without a plan): maybe a lit gap in a cave. 5 s after two switches in the last 30 s | surface | `sky near rock` |
| cave view | 10 s of sky at terrain height on a mapped floor that is not inside: the hall of a tower, near a door, or under an arch. Off the plan the first line counts | surface | `sky under roof` |
| cave view | 10 s of "neither" and 15 m walked, no rock in between | surface | `walked out` |
| any | a jump (teleport), or more than 15 m moved between two samples: judged by the landing place alone | at once: from the surface view to the cave when it is deeper than 20 m, inside, on a mapped floor or a hall; from the cave view to the surface when it is sky, or neither sky nor rock and not within 3 m of a mapped cave floor (a dug base) | `jump` |
| any | samples that are neither sky nor rock | take a fifth of their time off the collected evidence, so short spells minutes apart never add up | - |
| any | a pause (menu, position lost), no terrain | adds nothing and restarts nothing | - |
| any | session end (world change, Deactivate, Unload) | surface, evidence cleared | - |
| forced Surface/Cave | a jump; a session end | mode Auto (the auto view is shown) | `mode=auto` line |

A sample counts at most 250 ms. The constants are at the top of `cave_map.cpp`. An exit onto open ground is drawn
at most 1.9 s after the last step in the cave: 1.3 s of evidence, one sample (0.1 s) and one Update
(0.5 s). That holds for every exit, also the second one within seconds. Before 2.0.0 two timers ran
on top of the detector's own delays, and every pause started them again. `cave_map_test` runs both
rules over the same traces (seconds until the view follows):

| Trace | 1.0.0 | 2.0.0 |
|---|---|---|
| out into the open | 13.0 | 1.2 |
| out through a mouth that is in the plan (3 s of walking) | 13.0 | 4.2 |
| out, with a menu of 60 s in between | 71.0 | 61.1 |
| out, with three short pauses | 37.0 | 9.1 |
| into a cave of the plan | 8.0 | 1.4 |
| into a dug cellar, not in the plan | 8.0 | 5.9 |
| teleport in or out | 0 | 0 |
| teleport out to a dug base, 5 m deep | never | 0 |
| a cave 2 m under the terrain | flips to the surface | stays |
| a gorge floor after a cave | never | 9.9 |
| a lit gap in a cave, 3 s | stays | stays |
| standing in a lit gap in a cave, 8 s | stays | flips after 3.9 |
| 2 s in the open, 2 s deep, again and again | stays | flips every time |

The last two lines are the price of the short exit: 1.3 s in the open and 1.5 s on a mapped floor
always switch. Only next to mapped rock, where the sky proves less, two switches within 30 s raise the
4 s to 5 s.

**Limit.** The depth comes from terrain cells of 8 m, and the lowest cell around counts. A gorge or a
ruin without a roof whose floor is 1 to 8 m lower looks the same as a shallow cave that is not in the
plan. There only `walked out` ends the cave view: 10 s and 15 m of walking, never while standing. F7
switches at once.

A replay of the in-game log of 2026-12-05 is a unit test too: 22 switches instead of 14, as short visits
to a cave now show, two of them for only 2 to 3 s.

### 1.3 What the cave view shows

<p align="center"><img src="images/surface_vs_cave.png" width="70%" alt="Left: the surface map. Right: the cave view with floor plan and walked path"></p>
<p align="center"><sub>Drawn by the mod's own renderer outside the game, version 1.0.0 (as <code>cave_levels: "current"</code>). The picture with all
levels is on the <a href="../README.md">project page</a>.</sub></p>

Inside the same disc, rim, shadow, vignette, view cone and N badge as the surface map:
- dark rock with low-contrast noise;
- the floor plan (`cave_layout`, section 3.1): floors as a dim parchment, walls as a dark ink edge;
- the trail as light parchment paths (about 3 m wide) with a thin ink edge;
- both on every level: full brightness on the player's level, darker the farther a level is above
  or below (section 3.2; `cave_levels=current` shows only the current one);
- a live tail from the last recorded point to the player (hides the Update thread's lag);
- gold chevrons at stairs, ladders and shafts (up = goes up from here, down = goes down), those of
  other levels darker;
- a light ring with a dark centre at every recorded entrance (Hollow Hall portals: gold);
- on top, unchanged: death markers, custom pins (with rim ticks), the marked point, other
  players, pings, the player arrow. The game's world-map markers and hint markers are hidden
  (they belong to the surface).

Forced Cave on the surface shows the same view around the player (a dark disc without trail);
it records only what the detector does not call surface (section 2.1).

## 2. Data and file format

### 2.1 Recording (Update thread, every 500 ms)

The detector pushes one sample per step (at most 10 per second) into a ring; the Update thread
drains it. A sample is recorded while the detector says `underground`/`hall`, or while the auto
view is on, or while the mode is forced Cave and the sample is not clearly on the surface: the
detector says `unknown` (no terrain), or `surface` with a depth of at least 2 m under the
lowest terrain around (the detector's own leave depth: a shallow cave or an overhang it does
not count). A house, a yard or the steps to a cellar (depth -5.6 .. -0.7 m at the home of the
log of 2026-12-06) are never recorded only because the cave view was forced there. It is skipped when it moved < 1 m; the segment from the last
recorded point is marked in 0.5 m steps. The polyline breaks on a jump, a fresh position that
moved > 15 m, a step > 15 m horizontally or in height, an unrecorded previous sample or a
changed hall. Coordinates beyond +-20000 m or non-finite values are rejected.

### 2.2 Trail store

1 m cells in 2 m height bands, in sparse chunks of 32x32 cells (a 1024-bit mask each, 144
bytes), at most 16384 chunks (about 2.5 MB with the index; 4096 until 1.0.0). The chunk index is a fixed
open-addressing table (32768 slots, linear probing), so recording never allocates after the
first use. Full: the least recently touched chunk is evicted (one `cave map full` line per
session). Stairs (max 512) and exits (max 256) are deduplicated (stairs within 5 m with
overlapping height ranges merge, exits within 10 m keep the first).

### 2.3 Floors, stairs, entrances

- `floor_y` is set to the player's height when the view turns on and follows it when the
  player stays more than 3 m away for 1 s, or moves more than 8 m at once. Not while airborne:
  a sample more than 6 m/s above or below the previous recorded one (within 1 s, no jump) is a
  fall, a jump or a launch, and `floor_y` moves only with the first sample after the landing
  (the 1 s timer keeps running). A long drop (236 -> 191 m in the Springlands hall) so gives one
  change at the bottom instead of one every 8 m in the air. Current floor = bands whose centre
  is within `floor_y` +- 3.5 m.
- A stair is added when, within the last 6 s of recorded points, the height changed by >= 4 m
  over a horizontal distance <= |dy| + 1 m (steeper than about 45 degrees). Ramps of 30 degrees
  add none. Shown as "up" when its low end is on the current floor, "down" when its high end
  is.
- Entrance: on surface -> underground without a jump while the auto view is on the surface,
  the newest earlier sample with a depth below 2 m (within 25 s) becomes the mouth candidate.
  It becomes an exit (mouth) only when the auto view enters the cave, and the trail is then
  back-filled from there: the samples from the mouth on are kept with the candidate (at most
  1024, about 100 s), so a long ramp or a switch delayed by position-lost gaps is filled from the
  mouth. A jump, or the surface coming back before the view entered, drops the candidate. So a false alarm (the view never switches) and a surface spell inside a cave (the
  view is already on) add no exit. A jump into a hall adds a portal, a jump underground a mouth
  at the landing point.

### 2.4 World key

1. `cave_world` from the config (sanitised to `[a-z0-9_-]`, max 32 characters; `""` or `auto` =
   automatic).
2. From the game log the mod already reads (`PollGameSessionLog`, the last 128 KB): the newest
   `[play] Load local save Slot: '<n> ...` after the newest session end -> `local-<n>`.
3. A `Client_Online` session -> `online` (one file for all servers; section 2.8 separates them).
4. 60 s online without 1-3: one full read of the log (at most 16 MB) for 2, else `default`.

Until the key is known the trail stays in memory; then the file is loaded and merged. The log
line names only the key and its source, never a path or an id. Setting `cave_world` during a
session saves the old world's trail to its file first, then loads the new world's file;
clearing it goes back to the key from the log.

### 2.5 Files

`<folder of minimap_mod.dll>\cave_trails\<key>.bin` (with ESL Loader:
`<data folder of the mod>\cave_trails\<key>.bin`), little endian, version 1 or 2. Both have the same
layout; version 2 is written only for more than 4096 chunks, so 1.0.0 still reads every trail that
fits. 1.0.0 takes a version 2 file for the file of a newer mod: it leaves the file alone and starts
with an empty cave map in memory.

| Offset | Size | Field |
|---|---|---|
| 0 | 8 | magic `EMCAVE01` |
| 8 | 4 | version = 1 or 2 |
| 12 | 4 | header size = 64 |
| 16 | 32 | world key, ASCII, zero padded (must equal the file name's key) |
| 48 | 4 | chunk count (<= 4096 in version 1, <= 16384 in version 2) |
| 52 | 4 | stair count (<= 512) |
| 56 | 2 | exit count (<= 256) |
| 58 | 2 | reserved 0 |
| 60 | 4 | CRC-32 of bytes 0..59 followed by the payload |

Payload: chunks `{i16 cx, i16 cz, i16 band, u16 flags, u64 bits[16]}` (136 B), stairs
`{f32 x, z, yLow, yHigh}` (16 B), exits `{f32 x, y, z, u8 kind, u8 pad[3]}` (16 B). The size
must be exactly 64 + 136c + 16s + 16e; cx, cz in [-700, 700], band in [-2000, 2000], floats
finite, yLow <= yHigh, kind <= 1.

- Load (I/O worker, cap 4 MB): an invalid file is renamed to `<key>.bad`, then `<key>.bak` is
  tried, else the world starts empty. A file of a **newer** version is left alone and saving is
  off for that world.
- A read error (for example the file is locked by another program) is not treated as
  corrupt: the read is retried after 2, 4 and 8 s (4 attempts, one line at the first retry),
  and nothing is saved for that world until the file was read. After the last attempt the
  world runs from memory only (a `result=read error (...) | keeping the trail in memory` line,
  and `file=read error (memory only)` in the ready line), so the file on disk is never
  overwritten by a trail that misses it. `file=load failed (memory only)` means the I/O worker
  itself failed (for example out of memory); that world also runs from memory only.
- Before the first version 2 file of a world, its version 1 file (`<key>.bin`, or `<key>.bak` when the
  `.bin` was damaged) is copied to `cave_trails\v1\<key>.bin`. That copy is never overwritten. When it
  cannot be written, the save fails like any other and is tried again. To go back to 1.0.0, copy the
  file one folder up; it replaces the version 2 file there, so save that one first.
- Save (I/O worker, which also serialises a copy of the trail): `<key>.bin.tmp`, `FlushFileBuffers`, `ReplaceFileW` (keeps `<key>.bak`) or
  `MoveFileExW` for the first file. If `ReplaceFileW` fails and `<key>.bin` is gone (error
  1177 and similar), the temp file is moved into place (counts as saved); otherwise `<key>.bak`
  is moved back to `<key>.bin` and the error says `(previous file restored)`. On failure the
  trail stays in memory, one line per world, retry at the next 30 s tick.
- When: dirty and 30 s since the last save, on leaving the cave view (at most once per 10 s,
  so cycling the view key does not write the file every press), and at the session end (world
  change, Deactivate, Unload; waits at most 2 s for the worker). A session end that cannot save
  says so in one line (`save skipped` with the reason, `reason=exception` when the save itself
  threw, or `save not confirmed` when the worker is still writing).
- `cave_map_save=false`: no folder, no load, no save. Switched on during a session, the
  world's file is read first and merged with the trail of the session (one `saving on` line),
  then saved as usual; the earlier trail in the file is kept.
- `cave_map=false` during a session: nothing is recorded or shown. Switched on again, the
  session goes on (no second `ready` line); the detector restarts, so the view starts on the
  surface.

### 2.8 World profiles (`cave_world_profiles`, off by default)

**Status: implemented and tested offline, not tried in the game.** With the setting off, everything is as in
2.4: all servers share `online.bin`, and a new world in an old save slot keeps the slot's trail. One
line per session then says how many of the player's flame altars the mod sees after 60 s.

With the setting on, `cave_worlds.cpp` (`Tracker`) chooses the trail once per session. `cave_world`
still wins. `cave_trails\worlds.json` holds one entry per world: the file's key, up to 32 salted
hashes of server ids (the first 16 hex digits of SHA-256 over salt and id; the salt is random per
installation) and up to 64 altar places. The id comes from the game log line
`[online] Added peer 0(1) (<id>)` before the join. Neither the id nor an address or name is written
anywhere, the log included.

| Situation | Result |
|---|---|
| server, its id hash is known | that trail at once |
| server, unknown id, an altar list that matches one entry | the same world under a new id: that trail, the hash is added |
| server, unknown id, altars that match none, or two entries | after 5 s a new entry `online-<n>` |
| server, unknown id, no altars for 60 s | a new provisional entry; when altars show up later and match another entry, the two trails are merged |
| save slot, fewer than 2 altars stored, or one of them is there | `local-<slot>` as before |
| save slot, 2 or more stored, none of them there but others for 60 s | a new world in the slot: the old file becomes `local-<slot>-old-<date>.bin` and a fresh trail starts |
| save slot, no altars at all for 60 s | nothing is known: `local-<slot>` unchanged |

Two altar lists are the same world when at least one altar agrees within 0.5 m on every axis and at
least half of the shorter list does. Unsure means split: a wrong split costs a second file, a wrong
merge mixes two worlds. Until the trail is chosen it is recorded in memory.

Nothing is deleted. `online.bin` and `online.bak` are copied to `cave_trails\legacy\` and stay where
they are; the first server gets a copy of that trail as `online-<n>.bin`. Switching the setting off
goes back to `online.bin`. A damaged `worlds.json` is kept as `worlds.json.bad`.

**Not known yet, needs the game:** whether the altar list is complete no matter how far away the
player is, and whether some altar exists at the same place in every world. If either is wrong, worlds
are split too often or mixed; that is why the setting is off.

## 3. Rendering

This section describes `cave_levels=current` (as in 1.0.0); section 3.2 has the default.

The Update thread rasterises a 256x256 RGBA8 window at 1 m per texel around the player
(R current floor, G other floors, B the optional underlay, A unused; row 0 north). The cells are
dilated with a 5-tap kernel per axis (table based, about 0.5-2 ms at idle priority). The window
moves when the player is more than 12 m from its centre (ahead of the zoom-5 disc of about
101 m radius while running between two Updates); it is rebuilt on a floor change, a
trail change inside it or when the view turns on, at most once per Update, and never on the
surface while the view is off. Build into a back buffer, swap under the publish lock.

Renderer (`MinimapGpu::Renderer`): after every existing object is created and before the
renderer is ready, `CreateCaveResources` adds a 256x256 texture, a staging buffer per frame
slot, its own descriptor set and pool, a 96-byte push range and a pipeline with the map's
fixed-function state (map vertex shader reused, fragment `kPergamentCaveFragSpv` or
`kPergamentCaveHdrFragSpv`). Its failure writes one `cave view unavailable` line and the
renderer keeps drawing the surface. The existing pipelines, SPIR-V arrays and the surface path
are unchanged; every existing reference image stays byte-identical.

Present path: `RecordPergamentUploadsLocked` copies a newer raster straight from the module's
front buffer into the renderer (`CopyRasterIfNewer`, try-lock; contended = next frame); a new
renderer starts at version 0 and gets it again. `DrawMinimapWidgetPergament` takes the present
copy; if the view is shown and the renderer has the cave resources, it uses the cave zoom,
filters the markers and passes a `CaveFrame` (sprites in a fixed array, no allocation). A raster
from an earlier session is never shown (session start version check).

Option B hook: `MinimapCaveMap::CaveUnderlay` (`Fill`, `FillWithTrail`, `Changed`, `Status`)
fills the B plane; the shader draws it under the trail when `CaveFrame.underlay` is set. The
floor plan of section 3.1 is the provider.

### 3.1 Floor plan (`cave_layout`)

**What it shows.** The walkable floors under rock (caves, mines, night temples, the Hollow
Halls and other covered places) of the current level, at 1 m, inside the same 256 m window as
the trail. A floor cell is on the current level when its height is within `floor_y` +- 3.5 m
(the trail's rule). Floors get B = 255. Where a ramp or stair leaves that band, the empty texel
whose cell has a floor at most 2 m above (below) the band, next to a floor at most 2 m below
(above) the band's top (bottom), gets B = 40, the continuation: the two floors are at most 4 m
apart, a step the player can take. The other empty texels next to a floor that touches a rock
wall get B = 96. The cave shader classifies the four texels around a pixel before it
interpolates them, so only B = 96 becomes the dark ink line: B = 255 is a dim parchment
(lighter than rock, darker than a walked path), B = 40 a fainter parchment in which the passage
fades out (it does not end there, so it gets no ink), a floor next to plain rock without a wall
(a drop to a lower level) fades into the rock, and the trail of other floors on the plan is
darker ink; the walked trail, the tail, stairs, entrances and every marker stay on top. The
Hollow Halls are in the plan too (floors there need a ceiling but not the terrain rule).

<p align="center"><img src="images/cave_floor_plans.png" width="80%" alt="Floor plans of a Hollow Hall, a cave under a camp and a night temple"></p>
<p align="center"><sub>Floor plans of the current level, drawn by the mod's own renderer outside the game, version 1.0.0.</sub></p>

**Where it comes from.** `assets/embervale_caves.bin` (format EMCAVL01,
`tools/cavegen/FORMAT.md`; 16,610,432 bytes, 39,129 chunks, 10,905,845 floor cells) is generated
by `tools/cavegen` from the local game files (`enshrouded.kfc` and the `.dat` files, the voxel
world of game build 27410447, data 1326332), read-only. It contains no third-party map data.
The mod reads only this file; it reads no game memory for the plan. The file's header names the
build it was made from, and the mod uses it only when that is the build the mod itself was made
for (`kExpectedBuild` / `kExpectedData`); otherwise one `unavailable` line, the trail only. The
mod does not see which build the game runs: after a game update it keeps drawing the plan of
build 27410447, which may differ from the game, until `embervale_caves.bin` is regenerated and
the mod updated for the new build (`tools/cavegen/README.md`).

**Modes** (`cave_layout` in `shroudtopia.json`, read with the other keys):

| Value | Shows |
|---|---|
| `full` (default; also `on`, `true`, `1`) | the whole plan of the current level inside the disc |
| `near` | only the plan within 24 m of the trail cells already walked on the current level (chamfer distance: the kept area reaches 22.2 to 24.3 m); it grows while the player explores |
| `off` (also `false`, `0`, `none`) | no plan, the file is not loaded |

Any other value means `full`, and the config line says `cave_layout=full (unknown value, full
used)`. A change during a session applies at the next Update (the raster is rebuilt); `off`
-> `full`/`near` starts the load then.

**Load.** Once per process, the first time the cave map service runs with a mode other than
`off`: a thread of its own at the lowest priority (never the Update or present thread) reads
the file from the same folders as the other map layers (`mods\minimap_mod` and its `assets`),
checks the size (at most 64 MB), the header, the CRC, every chunk record and strand, and the
build and data version (`MinimapCaveLayout::kExpectedBuild` / `kExpectedData`). That takes about
60 ms; the file stays in memory (15.5 MB). The result is one line (section 5); a missing,
unreadable, invalid or wrong-build file leaves the underlay off and the view shows the trail
only. The cave map ready line names the state in `layout=` (`full`, `near`, `off`,
`full (loading)`, `unavailable`, `full (not loaded)`, or `none` without a provider).

**Cost.** `FillWithTrail` runs on the Update thread inside the raster build, which happens only
when the window moves (12 m), the floor or the trail in it changes, the view turns on, the load
finishes or the mode changes. The provider keeps the plan of the last window (key: west, north,
size and the band in 0.5 m units). When only the trail changed, the common case while
exploring, it copies the kept plan (and masks it in `near`) instead of reading the file;
`Reader::Fill` runs only when the window moved or the floor band changed. Measured at the
densest windows of the file (`cave_layout_test`, idle priority, medians): a scan of the 100
densest 256 m windows at every floor height (2 m steps), then its 3 slowest windows (its 50
slowest single runs timed again with 21 runs, as a preempted run makes even an empty window look
slow) and the worst known ones (window west/north 5744/3600 at 753.5 m, the Hollow Halls window around
896/9916 at 151.5 m, 5872/3600 at 756 m, 784/10064 at 149 m) with 21 runs:

| Work | Median |
|---|---|
| `Reader::Fill` (floors, walls, continuation) | 0.26 to 0.31 ms (single runs of the scan: mostly under 0.4 ms, preempted ones up to about 1.7 ms) |
| whole raster (`Rasterize`, a cross-shaped trail through the window), the trail grew | 0.26 to 0.33 ms `full`, 0.42 to 0.47 ms `near` |
| the same, the window moved (`Reader::Fill` runs) | 0.70 to 0.80 ms `full`, 0.83 to 0.95 ms `near` (other programs busy on the PC) |
| the trail raster alone (no plan) | 0.33 ms |

At these densest windows a moved window is over the raster's 0.6 ms target (the test allows
1 ms); it happens at most once per 12 m of travel, and in most caves it stays under it (the
scavenger cave: 0.44 ms `full`). No allocation: the kept plan and the 64 KB scratch (near mask
and `Fill`) are allocated once with the load.

**Unload.** The provider is removed from the cave map first, then its loader gets at most 5 s;
if it is still reading, one line says so and its memory is kept.

**Limits.** "Under rock" includes surface overhangs: giant voxel trees and mushrooms, mesas and
arches show as plan. Mesh props and buildings, water and the player's own terraforming are not
in the voxel world, so they are not in the plan. A cave that is reached only by a long drop or
by grappling, with no open floor next to it, may be missing (the Hollow Halls are exempt). The
band is the trail's: a floor 2.5 to 3.5 m above or below the player's (a ledge, a gallery, the
next landing of a stair) is drawn as part of the current level, so two levels closer than
3.5 m are not told apart; narrowing the band would cut ramps and stairs into pieces instead.

### 3.2 Levels (`cave_levels`)

| Value | Shows |
|---|---|
| `all` (default) | every level at once, bright on the player's height, darker above and below |
| `current` | the current level's plan and the trail; other levels only as a faint trail, as in 1.0.0 |

**Raster.** `RasterizeLevels` keeps two floors per 1 m cell: the nearest one at or below a reference
height and the nearest one above it. They are two 256x256 layers on top of each other in one 256x512
RGBA8 texture: R trail cover, G class (0 rock, 96 wall, 255 floor), B height of the floor or wall, A
height of the trail. A height code is 128 + (height - reference) in 0.5 m steps. The reference is the
player's height rounded to 0.5 m; the raster is rebuilt when the player is more than 1.5 m off, when
the window moves or when the trail in it changes.

**Brightness.** The shader turns the distance between a floor and the player's height into a
weight: 1 up to 2.5 m, 0.77 at 4 m, 0.40 at 6 m, 0.30 at 20 m, 0.25 at 60 m. The height comes per
frame, smoothed over 0.35 s and held while the player falls or jumps (`HeightFollower`), so nothing
switches at once on a stair. `cave_levels_test` measures on the real plan: every floor of the current
level at full weight, every other one between 0.25 and 0.41, and at most 0.025 change per 0.1 m of
climbing, across the rebuilds too (allowed: 0.05).

**Cost.** The median rebuild at the worst of the 24 densest windows of the plan is about 0.7 ms
(`near`: 1.0 ms), measured at idle priority with the game closed and other programs busy; it runs on
the Update thread, the limit is 2 ms. The texture is 512 KB, uploaded only when it changed. Its pipeline and texture are created next to the ones of `current`; when that fails, one
line says so and the current level is drawn alone.

**Limits.** While the player falls faster than 6 m/s the height is held, and the raster follows with the
next Update (up to 0.5 s). After a deep fall the picture therefore changes in one step: up to about 0.7
of the brightness of a cell after 24 m. Walking, stairs and climbing have no such step. With three
floors above each other the farthest one is hidden, only the nearest below and above the player are
kept. `cave_layout=near` keeps the plan near the trail of any level.

## 4. Threads and budget

| Thread | Work | Locks |
|---|---|---|
| game (PublishPlayerPosition) | detector step <= 10 Hz + one sample push | detector lock, try-lock |
| Update (500 ms) | drain, view, recording, raster, sprites, publish, world key, save scheduling, log lines | runtime lock; publish lock only for the swap |
| present | key edges, `CopyPresentFrame`, `CopyRasterIfNewer` (256 KB, only when newer) | publish lock, try-lock shared |
| I/O worker (idle priority) | load, parse, write, rename | its own lock |
| cave layout loader (once, lowest priority) | read and validate `embervale_caves.bin` | none (the state is atomic; the file is published before `Ready`) |

Measured (`cave_map_test`, idle priority): update with 64 samples + raster + sprites on a full
store about 1 ms median; 100,000 `OnPosition` calls allocate nothing; a full store uses about
0.6 MB. GPU: the cave quad replaces the map quad and is cheaper (no fog blur).

Failure, each with one line and the surface map staying: cave resources fail (no cave view for
this renderer); an exception in `Update` (`cave map off`, for the process); file errors
(memory only for that world); no height layer (only Hollow Halls switch in Auto, the key still
works).

## 5. Log lines

Always (rare):
```
[Minimap] cave map ready | world=local-0 (log) | file=loaded 312 chunks, 14 stairs, 3 exits (43.1 KB) | key=F7 | zoom=6 | view=auto | renderer=cave | layout=full
[Minimap] cave layout ready | mode=full | file=embervale_caves.bin (15.8 MB, 39129 chunks, 10905845 floor cells) | build=27410447 data=1326332 | load=56 ms
[Minimap] cave layout unavailable | reason=missing (embervale_caves.bin) | mode=full | the cave view shows the trail only
[Minimap] cave layout unavailable | reason=wrong build (file 27063612 data 1300000, mod 27410447 data 1326332) | file=embervale_caves.bin | mode=full | the cave view shows the trail only
[Minimap] cave layout unavailable | reason=invalid (crc mismatch) | file=embervale_caves.bin | mode=full | the cave view shows the trail only
[Minimap] cave layout loader still busy at unload (its memory is kept)
[Minimap] cave map underlay off | name=cave layout | reason=exception
[Minimap] cave map world | key=local-0 | source=log
[Minimap] cave view=cave (was surface) | reason=mapped 1.4s | mode=auto | floor_y=762.5 | player=5899.3/755.0/1495.0 | chunks=312
[Minimap] cave view=surface (was cave) | reason=sky 1.3s | mode=auto | player=5882.0/757.1/1467.0 | chunks=318
[Minimap] cave view mode=surface | key=F7
[Minimap] cave view mode=auto (was cave) | reason=jump | view=surface
[Minimap] cave map file | world=local-0 | result=corrupt (crc mismatch (stored 0x1234ABCD, computed 0x0BADF00D)) | kept as .bad | using .bak (300 chunks)
[Minimap] cave map saved | world=local-0 | 318 chunks, 15 stairs, 4 exits | 44.0 KB | first save this session
[Minimap] cave map save failed | world=local-0 | reason=ReplaceFileW error 5 (previous file restored) | keeping the trail in memory
[Minimap] cave map file | world=local-0 | result=read error (sharing violation) | retry 1 of 3 in 2 s | not saving until it is read
[Minimap] cave map saving on | world=local-0 | file=loaded 312 chunks, 14 stairs, 3 exits (43.1 KB)
[Minimap] cave map save skipped at session end | world=local-0 | reason=the world's file was not read yet | the trail since the last save is lost
[Minimap] cave map save not confirmed at session end | world=local-0 | waited 2000 ms | the worker is still writing
[Minimap] cave map I/O worker still busy at unload (a trail save is still being written)
[Minimap] cave map full | world=local-0 | limit 16384 chunks | oldest evicted
[Minimap] cave map off | reason=exception in update (bad_alloc)
[Minimap] Pergament cave view ready | raster=256 | slots=3 | levels=all
[Minimap] Pergament cave levels unavailable | reason=vkCreateGraphicsPipelines failed | showing the current level only
[Minimap] Pergament cave view unavailable | reason=vkCreateGraphicsPipelines failed
[Minimap] cave view key | cave_view_key "F9" rejected (F1, F12, Numpad *, the toggle key or unknown); using F7
[Minimap] cave zoom step=7
```
World profiles (section 2.8); the first line when they are off, the others when they are on. The altars
can only be read while the map is drawn: the line comes with the first read later than 60 s after joining,
or says `not read` at the session end when there was none (map hidden, `show_altar_zones=false`):
```
[Minimap] cave worlds | profiles=off | flame altars seen=3
[Minimap] cave worlds | profile=online-1 | reason=new, other altars | altars=3 | took over the trail of the older version
[Minimap] cave worlds | profile=online-1 | reason=known server | altars=3
[Minimap] cave worlds | online-3 is online-1 (same altars), trails merged
[Minimap] cave worlds | profile=local-0 | reason=save slot with a new world | altars=2 | old trail kept as local-0-old-20261224
```
Only with `cave_detect_log=true` (floor, stair and exit lines at most one per 5 s, the summary
every 60 s while the view is shown):
```
[Minimap] cave floor | floor_y=750.0 (was 762.5) | player=5995.3/749.8/1413.2
[Minimap] cave stair | dir=down | at=5901.5/1492.3 | y=762.5..748.0 | stairs=15
[Minimap] cave exit | kind=mouth | at=5882.9/762.3/1492.4 | exits=4
[Minimap] cave map summary | view=cave for 95s | samples=950 recorded=402 cells=+380 chunks=318 | raster builds=12 max=0.41ms | update max=0.62ms mean=0.08ms | uploads=12 | dropped=0
```
Later saves are silent unless `debug_logging`. The config line ends with
` | cave_map=on | cave_view_key=F7 | cave_world=auto | cave_map_save=on | cave_layout=full | cave_levels=all | cave_trace=off | cave_world_profiles=off`
(`cave_map=on (pergament only)` with `map_style=classic`). No paths, ids or names of the user
appear in any line.

### 5.3 Trace (`cave_trace`, off by default)

Writes `cave_trace-<n>.csv` into the folder above `cave_trails`, one line per detector sample (10 per
second): time, place relative to the first sample, depth, height over the terrain, detector state and
flags, what the floor plan said and which view the auto mode chose. It has no real place, name or id,
so it can go into a bug report about a wrong switch. A session writes at most 20 minutes; leaving the
world or switching the setting off closes the file. The mod keeps up to 99 files and deletes none.
```
[Minimap] cave trace started | file=cave_trace-1.csv | at most 20 minutes
[Minimap] cave trace ended | reason=20 minutes
[Minimap] cave trace off | reason=no file in the data folder
```

## 6. In-game test plan

2.0.0 was played for several hours, but not along this plan. Not seen in the game yet: the newest changes for cellars
and for caves without a floor plan, and `cave_world_profiles`. The offline tests do not replace it.

1. A normal cave: the view switches about 2 s after entering and at most 2 s after leaving
   onto open ground, also when you go in and out again at once;
   trail, floors, one exit ring at the mouth. A dug cellar: about 6 s.
2. A Hollow Hall: cave view at once instead of smoke; all floors at once, the current one bright;
   on a stair the brightness moves over smoothly; stairs and shafts get chevrons; leaving -> surface
   at once (jump).
3. The cliff foot at 6030/815/2255: standing there for a few seconds switches nothing and
   adds no ring. The cliff camp at 5900/760/1495 has several mouths close together: walking in
   and out there switches the view each time (the log of 2026-12-05 has three visits within
   2.5 minutes), with a ring at each mouth used; a short surface spell inside the cave adds none.
4. F7 cycle; +/- in the cave view; leave the world and come back: the trail is still there;
   another world: its own trail. F7 once or twice: the badge opposite N (up chevron on parchment
   = Surface, down chevron on dark = Cave); fast travel or a hall portal: the badge goes, one
   `cave view mode=auto` line, the view follows the place again (at home: the surface).
5. Floor plan: one `cave layout ready` line after the start; in a cave the rooms around the
   trail show as parchment with ink walls, also in a Hollow Hall and at zoom 5 and 9; check a
   few rooms against the game (the Nomad hall around 1700/412/9934, the cliff camp cave at
   5900/760/1495). On the Nomad ramp (from 1540/380/9934 to the east) the passage fades out
   where it leaves the level instead of ending in an ink line. `cave_layout=near`: only the plan
   around the walked trail; `off`: trail only.
6. World profiles: with the setting off and the map drawn, note `flame altars seen=` (one line per
   session) at the base and far away from it (is the list complete?) and in a second world (is any altar at the same place?). Only then switch
   it on and join two servers in turn.
7. Send the `[Minimap] cave` lines (map, detector and layout); for a wrong switch also a
   `cave_trace` file.

Open: whether the game binds F7 (any key is configurable), the world identity on a dedicated
server (section 2.8), the thresholds of the auto view (fitted to one log and to made-up traces), whether the position feed continues inside Hollow Halls, and
depth errors of up to about 25 m in a few spots of the height layer (late or early switches,
not wrong trails).

## Für Spieler: Höhlenmodus

Gehst du in eine Höhle, einen Nachttempel oder eine Halle der Erloschenen, schaltet die
Minimap nach etwa 2 Sekunden (in den Hallen sofort) in den Höhlenmodus: dunkler
Hintergrund, und die Wege, die du gelaufen bist, erscheinen als helle Pergament-Pfade. In einem
selbst gegrabenen Keller dauert es etwa 6 Sekunden. Du siehst alle Etagen gleichzeitig: Deine ist
hell, die anderen sind dunkler, je weiter sie über oder unter dir liegen. Goldene Pfeile zeigen,
wo es steil hoch (Pfeil nach oben) oder runter (Pfeil nach unten) geht, ein heller Ring
zeigt, wo du von draußen hereingekommen bist. Deine Pins, der markierte Punkt, Todesmarker
und Mitspieler bleiben sichtbar. Spätestens 2 Sekunden, nachdem du wieder unter freiem Himmel bist,
kommt die normale Karte zurück.

Grundriss: Unter deiner Spur zeigt die Karte den Grundriss der Höhle: begehbarer Boden als blasses
Pergament, Felswände als dunkle Tintenlinie. Das gilt auch in den Hallen der Erloschenen. Liegen
drei Böden übereinander, siehst du den nächsten unter und den nächsten über dir. Er wurde mit tools/cavegen aus den lokalen Dateien des Spiels
erzeugt und liegt als embervale_caves.bin im Mod-Ordner. Der Grundriss stammt aus Build 27410447; nach einem Spiel-Update kann er abweichen,
bis embervale_caves.bin neu erzeugt (und die Mod angepasst) wurde.
Einstellung cave_layout (in shroudtopia.json, in ESL Loader bei der Minimap unter „Einstellungen“):
- "full" (Standard): der ganze Grundriss im Kreis.
- "near": nur der Grundriss bis etwa 24 m um die Wege, die du schon gelaufen bist; er wächst
  beim Erkunden.
- "off": kein Grundriss, nur deine Spur (wie vorher).

Einstellung cave_levels: "all" (Standard) zeigt alle Etagen, "current" nur deine, wie in 1.0.0.

Deine Spur zeigt, wo du schon warst; im Modus "near" siehst du unerforschte Gänge nur bis etwa 24 m neben deinen Wegen, im Modus "off" gar nicht.

Tasten:
- F7: Auto / immer Oberfläche / immer Höhle (Taste über cave_view_key änderbar). Solange
  Oberfläche oder Höhle erzwungen ist, zeigt der Kartenrand gegenüber dem N ein kleines
  Abzeichen (hell mit Pfeil nach oben = Oberfläche, dunkel mit Pfeil nach unten = Höhle).
  Nach einer Schnellreise, einem Portal oder beim Verlassen der Welt springt der Modus von
  selbst auf Auto zurück. Erzwungene Höhle zeichnet auf freiem Gelände (Haus, Hof) keine Spur.
- + / -: zoomen; im Höhlenmodus hat der Zoom eine eigene Stufe.

Gespeichert wird die Spur pro Welt in mods\minimap_mod\cave_trails, mit ESL Loader in
esl\data\minimap_mod\cave_trails (lokale Welten nach
Speicherplatz, z. B. local-0.bin; auf einem Server online.bin). Löschen der Datei setzt die
Höhlenkarte dieser Welt zurück. Dateien nicht umbenennen: die Datei gehört zu ihrem Namen,
ein neuer cave_world-Name beginnt eine neue Spur. Einstellungen in shroudtopia.json unter minimap_mod
oder in ESL Loader bei der Minimap:
cave_map (an/aus), cave_view_key, cave_world (eigener Name für die Welt, z. B. "meinserver"),
cave_map_save (false = nichts speichern), cave_layout (full, near oder off), cave_levels (all oder
current), cave_detect_log (Protokollzeilen), cave_trace (Messdatei für Fehlermeldungen, ohne echte
Orte und Namen) und cave_world_profiles.

Eigene Höhlenkarte je Server (cave_world_profiles, normalerweise aus): Ohne diese Einstellung teilen
sich alle Server eine Höhlenkarte. Mit ihr erkennt die Mod einen Server wieder, auch an deinen
Flammenaltären, und führt für jeden eine eigene Karte. Beginnst du in einem Speicherplatz eine neue
Welt, fängt auch die Karte neu an; die alte Datei bleibt unter anderem Namen liegen. Implementiert,
Live-Test offen: Bitte erst einschalten, wenn das im Spiel geprüft ist.

Grenzen: Ein eigener Keller oder ein Felsüberhang kann als Höhle zählen; dafür gibt es F7.
Im Grundriss können auch Überhänge erscheinen (Riesenbäume, Pilze, Felsbögen); Gebäude, Wasser
und dein eigenes Terraforming fehlen darin.
Kleine oder niedrige Höhlen, die man nur durch einen tiefen Sprung erreicht, können im Grundriss fehlen.
Böden, die bis 2,5 m über oder unter deinem liegen (ein Absatz, eine Galerie), sind so hell wie deine
Etage.
Stehst du in einer Höhle länger als etwa 4 Sekunden unter einem offenen Loch, kann kurz die normale
Karte erscheinen. Höhlen, die waagerecht in einen Berg führen, schalten erst spät um. Nur deine eigene Spur
wird aufgezeichnet.
