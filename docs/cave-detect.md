# Cave detection, step 1: log only

Since 2026-12-05 the minimap writes a few log lines when the player goes underground or into
a Hollow Hall ("Hallen der Erloschenen"). **Nothing is drawn and nothing changes in the game.**
The lines go to `shroudtopia.log` like every other `[Minimap]` line. They are the evidence
for step 2 (what the disc should show in caves), collected in the real game first.

> **Step 2 is the cave map, see `docs/cave-map.md`.** The detector now also fills a small sample
> ring for it, and it keeps stepping for the cave map when `cave_detect_log=false` (then only
> its log lines are off). The lines below are unchanged.

- Code: `src/rework/cave_detect.h/.cpp` (namespace `MinimapCave`), the Hollow Halls table
  `src/rework/cave_halls_table.h` (generated, see below), the integration in `src/dllmain.cpp`
  (`ServiceCaveDetect`, `PublishPlayerPosition`).
- Test: `tests/cave_detect_test.cpp` (no game needed, see `tests/README.md`).
- Switch: `cave_detect_log` in the `minimap_mod` block of `shroudtopia.json`, default `true`.
  `false` turns the lines off; with `cave_map=false` too nothing is computed. Missing key = on.
  The mod never writes the file.

## 1. What it uses

| Signal | Source | Cost |
|---|---|---|
| Player position | the position the minimap already gets (`PublishPlayerPosition`, camera hook) | one relaxed load per frame; at most one step per 100 ms |
| Terrain height | `assets/embervale_height_1280.u16` (already shipped), lowest of the 3x3 cells around the player | 9 reads per step |
| Hollow Halls | the game's 14 BigDungeon boxes (int64 32.32, compare `min <= p < max` like the game) | 14 box tests per step |
| `game_flag` | inferred: the fog system skips its reveal call while the player's dungeon flag is set, so the reveal hook goes silent | the fog module's own timestamps |
| `markers=` | the world-map marker capture's own ticks | none |

No new hook, no new game read and no write. The dungeon flag itself (`PlayerState+0x34`,
bit 18) is not read: there is no safe path to it. The mod only decodes the fog system's
test of that flag at load, to know the signal exists on this build:

```
[Minimap] fog-of-war hook plan | system=0x30fb10 | call=0x30fbd4 | reveal=0x3a71b0 | dungeon_gate=0x30fb80 (+0x34 bit 18)
```

The gate is found by pattern (`48 8B 44 24 ?? F7 40 ?? ?? ?? ?? ?? 75 ??` between the start
of `fog_of_war` and the reveal call, exactly one match, a single-bit mask, the jump landing
right after the call). It is unique on all five builds in `tools/common/exe_builds.h`
(26430625 0x30C6E0, 27054636 and 27063612 0x30FA50, 27093864 0x30FB80, 27410447 0x30FC70). If it is not found
the line says `dungeon_gate=missing (<reason>)` and every cave line says `game_flag=n/a`;
the box and depth signals still work.

## 2. States and thresholds

| State | Meaning |
|---|---|
| `unknown` | no sample yet; no terrain (no height layer, off the map) outside every box; or the first sample (or the first with terrain) is 2 to 20 m deep and the timers have not decided yet (see below) |
| `surface` | depth below 2 m |
| `underground` | depth above 8 m |
| `hall` | inside one of the 14 Hollow Halls boxes (wins over the depth) |

`depth` = lowest terrain of the 3x3 height cells around the player minus the player's height
(positive = below the ground). Timers and hysteresis:

- underground after depth > 8 m for 2 s; back to surface after depth < 2 m for 3 s; between
  2 and 8 m nothing changes.
- On a fresh sample (the first one, after a gap > 1 s, or after a jump) the state is set at
  once when depth < 2 m (surface) or > 20 m (underground).
- From `unknown`, a depth between 2 and 8 m decides nothing: the state stays `unknown`, and no
  line is written, for as long as the depth stays in that band (for example when the game
  loads you in your own cellar or under an overhang). Between 8 and 20 m it turns
  `underground` after the usual 2 s.
- hall after 0.5 s inside a box, out of it after 1 s outside every box. The hall name stays
  while any box of that hall still holds the player (boxes overlap).
- jump: more than 100 m + 50 m/s between two samples (teleport, loading).
- Samples closer than 100 ms to the last one are skipped. Every tick compare is wrap-safe.

## 3. Log lines

All lines start with `[Minimap] cave`. Metres have one decimal; positions are x/y/z (y up).
Every example below is produced byte for byte by `cave_detect_test` (fixed inputs, or the
short walk on the real layers it prints at the end). In the fixed-input examples, `depth`,
`terrain_y`, `cell` and `zone` are what the real layers give at that position; ages,
counters and the min/max ranges are made-up inputs.

Ready, once per session (first position):
```
[Minimap] cave detector ready | height=ok 1280 | halls=6 (+1 other) ids, 14 boxes, table 1317040 | dungeon_gate=ok 0x30fb80 +0x34 bit 18 | log=on
```
`height=missing (<reason>)` without the layer, `dungeon_gate=missing` without the gate,
`(fog hook off)` when the fog capture is off (`live_hooks=false`). `table` is the game data
version the boxes were taken from.

State change, every change:
```
[Minimap] cave state=underground (was surface) | held=2.0s | depth=191.3m | terrain_y=1132.3 (cell 1133.7) | player=5368.8/941.0/2409.9 | cell=671/978 | zone=world | pos=camera age=16ms id=verified | hall=none | boxes=- | game_flag=0 (reveal 16ms) | markers=ok (valid 80ms, hook 80ms)
[Minimap] cave state=hall (was underground) | held=0.5s | hall=Nomad Highlands Hollow Halls / Hallen der Erloschenen (Nomaden-Anhöhen) 0x12F68CCF | depth=428.0m (corner terrain) | terrain_y=678.4 (cell 678.6) | player=700.2/250.4/9900.1 | cell=87/42 | zone=outside | pos=camera age=12ms id=verified | boxes=13 | game_flag=1 (reveal 4200ms) | markers=stale (valid 6100ms, hook 6100ms)
```

| Field | Meaning |
|---|---|
| `held` | how long the deciding condition held (0.0s for an immediate change) |
| `depth`, `terrain_y` | depth and the lowest terrain of the 3x3 cells; `(cell ...)` the player's own cell; `n/a` without terrain. `(corner terrain)` after the depth: the player is in a Hollow Hall or elsewhere in the hidden corner (`zone=outside`). The height layer there is the corner's own terrain and has nothing to do with the hall, so `depth` and `terrain_y` change with x/z, not with the floor. Read the floor from the `y` of `player=` and the summary's `y_range` |
| `cell` | column/row in the 1280 layer (row 0 = north), `-` off the grid |
| `zone` | `world`, `outside` (shroud level 15: the hidden corner where the halls are), `off_map`, `n/a` without the shroud layer |
| `pos` | channel (`camera` = the camera hook), age of the sample, `id=verified` when it matched the local player's entity id, else `fallback`. On a state line this is the sample that caused the change, and the age is its age when the line was written. On the summary it is the newest sample |
| `hall` | EN / DE name and marker id of the hall, `none` outside; `boxes` the box numbers (0..13) holding the player |
| `game_flag` | `1` = position fresh (<= 500 ms) and the fog reveal silent for >= 1 s; `0` = the reveal ran in the last 500 ms; `?` = both stale (pause, loading); `n/a` = no gate, no fog capture or no local fog object. `(reveal N ms)` is the raw age. It is the value when the line is written (the next Update call), not at the sample: a `state=hall` line written right after a teleport can still show `0` or `?`, because the reveal ran less than 1 s before. A following `game_flag 0->1` line or the summary confirms `1` |
| `y_range` | summary only: the lowest and highest `y` of the player since the last summary |
| `markers` | world-map marker capture: `off`, `disabled`, `ok` (a valid capture in the last 2 s) or `stale`; `valid` = age of the last valid capture, `hook` = age of the game's last call |
| `suppressed=N` | appended when state lines were dropped by the rate limit before this one |

Summary, every 30 s while `underground` or `hall` (never on the surface):
```
[Minimap] cave summary | state=underground for 95s | depth=201.6m (min 133.6, max 230.2) | terrain_y=1131.0 (cell 1141.9) | player=5469.5/929.4/2462.3 | cell=683/972 | zone=world | y_range=915.2..940.8 | pos=camera age=20ms id=verified | samples=290 gaps=1 max_gap=2400ms jumps=0 | hall=none boxes=- | game_flag=0 (reveal 18ms, flag=1 for 0.0s) | markers=ok (valid 60ms, hook 60ms) | suppressed=0 dropped=0
[Minimap] cave summary | state=hall for 30s | depth=397.4m (min 282.5, max 428.0, corner terrain) | terrain_y=678.4 (cell 678.6) | player=700.2/281.0/9900.1 | cell=87/42 | zone=outside | y_range=281.0..300.0 | pos=camera age=14ms id=verified | samples=300 gaps=0 max_gap=0ms jumps=0 | hall=Nomad Highlands Hollow Halls / Hallen der Erloschenen (Nomaden-Anhöhen) 0x12F68CCF boxes=13 | game_flag=1 (reveal 31000ms, flag=1 for 30.0s) | markers=stale (valid 31000ms, hook 31000ms) | suppressed=0 dropped=0
```
`for` is the time in the state; `samples`, `gaps` (> 1 s), `max_gap`, `jumps`, the depth range,
`y_range` and `flag=1 for` cover the time since the last summary (30 s). In a hall the depth
range only shows how the corner's terrain changes under the player; the floors are in
`y_range`. A switch between underground and hall starts a new period, so a summary never
mixes world and hall values (the jump that caused the switch is in its own `cave jump` line,
not in `jumps=`). `suppressed` counts every rate-limited line, `dropped` events lost in the
16-entry queue between two Update calls.

Jump:
```
[Minimap] cave jump | dist=8853.0m in 100ms | from=5368.8/941.0/2409.9 to=700.2/250.4/9900.1 | state=underground | boxes=13
```

Position lost (no sample for 2 s; at most one line per 5 s) and back (only after a written lost
line):
```
[Minimap] cave position lost | age=2000ms | last=5379.9/940.1/2337.3 | state=underground (kept) | markers=stale (valid 2400ms, hook 2400ms) | game_flag=?
[Minimap] cave position back | gap=12.4s | moved=3.2m | state=underground
```

Inferred game flag change (between 0 and 1 only):
```
[Minimap] cave game_flag 0->1 | reveal_age=2000ms | pos age=16ms | state=hall | boxes=13
```

Rate limits: state lines at most 6 per 10 s, jump, `game_flag` and lost lines at most one per
5 s, a back line only after a written lost line, summary every 30 s, ready once per session.
A feed with gaps of a little over 2 s therefore gives one lost/back pair per 5 s, not one per
gap. A gap that is still open when the 5 s are over gets its lost line then (with its age at
that moment), so a long pause is never missing. The summary's `gaps` and `max_gap` still count
every gap, and `suppressed` every dropped line (a dropped lost line counts once, its back line
with it). A world change, Deactivate
and Unload reset the detector (the next session logs `ready` again).

## 4. The Hollow Halls table

`src/rework/cave_halls_table.h` holds the 14 BigDungeon boxes of SceneResource 509feadb and
the 7 marker ids with their names, generated from the game data of build 27093864 by
`tools/cavedata/gen_halls.js` (`tools/cavedata/halls_27093864.json` is the same data as JSON).
After every game update, check it against a copy of the new game data (read only):

```
node tools\cavedata\gen_halls.js --kfc-dir <folder with enshrouded.kfc and enshrouded.kfc_resources> --check tools\cavedata\halls_27093864.json --check-header src\rework\cave_halls_table.h
```

Two `CHECK OK` lines and exit 0 = unchanged. Exit 1 = a box or an id changed: regenerate with
`--out <folder>` (and `--loca-de`/`--loca-en` for the names), review the diff, commit the new
table. Checked on 27093864 and 27063612 (both unchanged).

## 5. In-game test plan

Play normally with the mod installed; nothing needs to be switched on. Afterwards send the
`[Minimap] cave` lines of `shroudtopia.log` (and say roughly what you did when). For each
spot, what to look for:

1. **A Hollow Hall, several floors down.** Enter through the hall entrance: expect a
   `cave jump` of several km to x < 2000, z > 7900, then `state=hall` with the right name,
   `zone=outside` and `game_flag=1` (the `state=hall` line itself may still say `0` or `?`;
   the `game_flag 0->1` line or the next summary confirms it). Go down several floors:
   `state` must stay `hall` (no new line per floor). Read the floors from the `y` of
   `player=` and from `y_range` in the summary every 30 s, not from `depth`: in the halls
   `depth` is marked `(corner terrain)` and follows the corner's terrain under the player.
   `boxes` shows which box holds the player. If `game_flag` stays `0` in the hall on the
   dedicated server, the dungeon flag does not reach the client. Leave the hall: a jump back and
   `state=surface` (or `underground`) directly.
2. **A normal cave.** Walk in: `state=underground` about 2 s after the ground is more than
   8 m above you; `pos age` should stay small; `game_flag` should stay `0`. Walk out:
   `state=surface` about 3 s after leaving.
3. **A night temple** (or another dungeon under the open map): as the cave. Note whether
   `game_flag` turns `1` there (it would mean the game treats it like a hall).
4. **False alarms**, each for some seconds; the wanted result is no `underground` line:
   - under a **rock arch** or overhang,
   - at the **foot of a cliff**,
   - in your **own cellar** (dug or built under your base),
   - **gliding into a gorge** (a fast drop below the surrounding terrain),
   - **diving** in deep water.
   - **Surface places that the depth rule flags on the map data** (bericht 5.3). Whether
     they are really underground is still open. Some are in the 8 to 20 m band, where the
     thresholds decide: the farm at 5756/815/5307 (x/y/z, 8.9 m), the enemy camp at
     6014/798/2383 (10.0 m), the town at 8304/951/4280 (11.8 m) and the flame shrine at
     4909/792/3053 (8.2 m). Stand there for some seconds and say what the place looks like
     (open ground, a cellar, a cave mouth).
   If a line appears, its `depth`, `terrain_y` and `cell` show why.
5. **A position jump of about 2 km.** The log of 2026-12-04 has a few spots where the
   position was about 2 km off for about 5 s (`proof=none d=2013.4m`). If the minimap's
   sample jumps like that underground, expect a `cave jump | dist=` of about 2000 m, then at
   once `state=surface (was underground) | held=0.0s`, and about 5 s later
   `state=underground (was surface) | held=0.0s`, usually without a second jump line (one
   jump line per 5 s; if the wrong position lasts longer, a second one appears). The
   surface line ends the summary period, so the next summary does not count these jumps.
   That is the position feed, not a false alarm of the depth rule.
6. Optional: open the F9 menu or the ESC menu underground for more than 5 s. `position lost`
   and `markers=stale (..., hook ...)` show whether the camera hook and the marker system
   pause.

The lines cost nothing measurable: the game thread does one atomic load per frame and a
small step 10 times per second; lines are only formatted on the Update thread.
