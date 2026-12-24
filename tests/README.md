# Regression tests

`run-tests.ps1` builds and runs every offline test below, one compiler process at a time:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File tests\run-tests.ps1 -LowPriority
powershell -NoProfile -ExecutionPolicy Bypass -File tests\run-tests.ps1 -LowPriority -Only cave_map_test,tracking_test
```

Without `-Exe <copies of enshrouded.exe>` the fog, markers and marks tests run with `--no-exe`.
The GPU tests are only built, and only when `-Only` names them.

`entry_test` loads the built `minimap_mod.dll` the way both loaders do: exports, version, layer path,
settings file, claim, second copies and pin. `build-release.ps1` runs it, too.

## Pergament rework modules (no game needed)

From a Visual Studio x64 Native Tools prompt at the repository root:

```powershell
cl /nologo /O2 /EHsc /W4 /std:c++17 /I src /I tools tests\rework_fog_test.cpp src\rework\live_fog.cpp /Fe:build\tests\rework_fog_test.exe
cl /nologo /O2 /EHsc /W4 /std:c++17 /I src /I tools tests\rework_markers_test.cpp src\rework\live_map_markers.cpp /Fe:build\tests\rework_markers_test.exe
cl /nologo /O2 /EHsc /W4 /std:c++17 /I src /I tools tests\rework_layers_test.cpp src\rework\map_layers.cpp /Fe:build\tests\rework_layers_test.exe
.\build\tests\rework_fog_test.exe <exe copy of build 27410447> <exe copy of build 27093864> <exe copy of build 27063612> <exe copy of build 27054636> <exe copy of build 26430625>
.\build\tests\rework_markers_test.exe <exe copy of build 27410447> <exe copy of build 27093864> <exe copy of build 27063612> <exe copy of build 27054636> <exe copy of build 26430625>
.\build\tests\rework_layers_test.exe .
cl /nologo /O2 /EHsc /W4 /std:c++17 /I src /I tools tests\rework_marks_test.cpp src\rework\live_waypoint.cpp src\rework\live_altars.cpp src\rework\live_map_markers.cpp /Fe:build\tests\rework_marks_test.exe
.\build\tests\rework_marks_test.exe <exe copy of build 27410447> <exe copy of build 27093864> <exe copy of build 27063612> <exe copy of build 27054636> <exe copy of build 26430625>
cl /nologo /O2 /EHsc /W4 /std:c++17 /I src /I tools tests\cave_detect_test.cpp src\rework\cave_detect.cpp src\rework\map_layers.cpp /Fe:build\tests\cave_detect_test.exe
.\build\tests\cave_detect_test.exe .
cl /nologo /O2 /EHsc /W4 /std:c++17 /I src /I tools tests\cave_map_test.cpp src\rework\cave_map.cpp src\rework\cave_levels.cpp src\rework\cave_detect.cpp src\rework\map_layers.cpp /Fe:build\tests\cave_map_test.exe
.\build\tests\cave_map_test.exe . build\cave_map_test
cl /nologo /O2 /EHsc /W4 /std:c++17 /I src tests\cave_layout_test.cpp src\rework\cave_layout.cpp src\rework\cave_map.cpp src\rework\cave_levels.cpp src\rework\cave_detect.cpp src\rework\map_layers.cpp /Fe:build\tests\cave_layout_test.exe
.\build\tests\cave_layout_test.exe .
cl /nologo /O2 /EHsc /W4 /std:c++17 /I src tests\cave_worlds_test.cpp src\rework\cave_worlds.cpp src\rework\cave_map.cpp src\rework\cave_levels.cpp src\rework\cave_detect.cpp src\rework\map_layers.cpp /Fe:build\tests\cave_worlds_test.exe
.\build\tests\cave_worlds_test.exe build\cave_worlds_test
node tools\mapdata\verify_mapdata.js --assets assets --out build\mapdata_preview
```

`cave_detect_test` covers the log-only cave detector (`docs/cave-detect.md`): the terrain
sample on a synthetic grid and on the real height layer, the timers and the hysteresis, a
wrapping clock, gaps, jumps, the Hollow Halls boxes and their naming, the rate limits (also
the lost line of a feed with gaps of 2.5 s), the `game_flag` inference, the fields taken from
the sample itself (id, age, the y range, the corner terrain), the longest possible lines, no
allocation in 100,000 steps, and the example lines byte for byte.
It prints the lines of a short walk on the real layer and fails if it can't find
`assets\embervale_height_1280.u16` and `assets\embervale_shroud_1280.bin` under the folder
it is given. It takes under a second.

`cave_map_test` covers the cave map (`docs/cave-map.md`): the auto view rules on made-up traces (open exit,
pauses, shallow caves, lit gaps, gorges, teleports; a table prints the times of the 1.0.0 rule next to
the new ones, a proven exit must be drawn within 2 s, also each of 400 short visits), a replay of the in-game log of 2026-12-05
(22 switches), the trace file, the key rules, the trail store (cells, bands,
chunk keys, the fixed index, eviction, merge), recording and polyline breaks, floors, stairs
and entrances, the raster (texel layout, dilation, floors, border, underlay hook), sprites,
the file format (round trip, every invalid case, `.bad`/`.bak`, a newer version), the world
key from log lines, memory, no allocation in 100,000 `OnPosition` calls, the update time
(median of 21 rounds < 3 ms on a full store; the maximum is printed), the runtime with the
I/O worker (trail files go to the folder given as the second argument) and every example
line byte for byte. Since the review of 2026-12-06 it also replays the core over the whole log
(exits only when the view enters, none at the false alarm or the surface spell), checks the
entrance candidate (pending until the view enters, dropped on a jump or a short spell), the
save fallbacks (`ReplaceFileW` error 1177, `.bak` restored), `cave_map_save` / `cave_map` /
`cave_world` changed during a session, the read retry and the session-end lines, the world
key fallback after 60 s, the time to copy a full store for a save (median < 1.5 ms) and
`bad_alloc` inside `Update`, `Serialize` and the I/O worker (no deadlock, cave map off, the
process lives on). It takes about 10 s. It also covers both
file versions with the frozen 1.0.0 parser (`trail_parser_1_0_0.h`): 4096, 4097 and 16384 chunks, and
the copy in `cave_trails\v1`. `run-tests.ps1 -Trails <folder>` adds real trail files (only read).
Since the floor plan it also checks that
`FillWithTrail` gets the raster's current floor (R) and the ready line's `layout=` field.
Since the F7 report of 2026-12-06 it checks the forced view: a replay of 08:56 to 09:17:30Z
(forced Cave in the Hollow Hall, the jump home) ends in Auto with the surface view and no cells
recorded at home, a forced mode ends at a jump, a world change, a detector reset and the session
end (one `mode=auto` line each, none in Auto), forced Cave records only below 2 m depth or with
an unknown state, and the floor stays put during a fall and changes on landing.

`cave_layout_test` covers the floor plan (`docs/cave-map.md` 3.1, format
`tools/cavegen/FORMAT.md`): the EMCAVL01 reader on synthetic files written by a small encoder in
the test (bad magic, crc, truncated files, version, grid, world size, row table, strands, counts,
a wrong build or data version), `Fill` (empty window, world edges and extreme window corners,
band selection with inclusive edges, a ramp of 4-bit deltas, walls around edge floors, cell
entries), the continuation (ramps up and down out of the band, the 2 m limits on both sides, a
diagonal neighbour, priority over walls, refused values), `Fill` against a per-cell reference
(240 random windows of sizes 1..256 in 6 random worlds, every value combination), the near mask
(the chamfer octagon of 24 m, its distance bounds and 108 random planes of sizes 1..256 against
the plain two-pass chamfer), the `cave_layout` values, the load lines, the provider (adopt,
modes, `Changed`, a background load of a missing file), its kept plan (read once per window and
band, copied when only the trail changed, also in `near`; a moved window, another band, a new
file after `Shutdown` read again; windows larger than the raster uncached) and the shipped
`assets\embervale_caves.bin` (header, size and counts, floors at four known places, more than 6
floors per cell kept, `Fill` against the reference at 15 windows). Timing at the densest
windows (a scan of the 100 densest windows at every floor height, one run each; a preempted run
makes even an empty window look slow, so the 50 slowest runs are timed again with 21 runs, and the
3 slowest of those medians and the known worst windows are timed with 21 runs): `Reader::Fill`
must take under 0.5 ms, the whole raster
(`Rasterize`) under 0.6 ms when the trail grew and under 1 ms when the window moved (medians),
and nothing may allocate. A median over its limit is measured again up to 7 times within 2 s and the
best one counts, because other programs can only slow it down. It fails if it can't find `assets\embervale_caves.bin` under the
folder it is given. It takes about 3 seconds on a quiet PC.

`cave_levels_test` covers the levels (`docs/cave-map.md` 3.2) on the real plan: the brightness curve and
its steepest step, the two layers of the raster against a plain reference, stairs and rings of other
levels, the height follower (stairs, falls), and at the 24 densest windows that every floor of the
current level has full weight, that all others are darker, that climbing 240 steps of 0.1 m changes no
texel by more than 0.05, and the median time of a rebuild (at most 2 ms; a median over it is
measured again as in `cave_layout_test`, `best_time.h`). It writes the picture
`build\cave_levels_test\levels.ppm` with a CPU copy of the shader (`cave_shade.h`). `-Trails` adds a
real trail to it.

`cave_worlds_test` covers the world profiles (2.8): the list file and damaged ones, the altar matching,
the server id in a game log (made-up ids), whole sessions of every case in the table of 2.8 with the
files they leave, that no id is in `worlds.json` or in a log line, and a merge through the runtime of
`cave_map`.

`rework_marks_test` covers the marked-point feed and the altar zones
and takes about 12 s.

`rework_fog_test` also covers the fog worker: the row
ranges a reader gets, also when it missed versions, a session change before, during
and after a read (200 rounds, with a third thread copying the mask), a stuck worker,
and starting and stopping it. It takes a few seconds.

The markers test takes about 14 s (it waits out 100 rate-limit windows) and a few seconds
for each exe. The fog, markers and marks tests check the plans and changed images (drift)
for every exe copy on the command line. **For the full check give them a copy of every build in
`tools\common\exe_builds.h`** (26430625, 27054636, 27063612, 27093864 and
27410447; your own copies of `enshrouded.exe`, they are not in the repository): each value must match its
build, an unknown build fails, and so does a run without a copy of each build. Only
`--no-exe` (alone) runs them without any copy; that run prints `SKIP (--no-exe)` and is not
enough for a release. Their runtime checks fail (instead of being skipped) if the fake
iterator of the test has no `.pdata` entry. `rework_layers_test` fails if it can't find
`assets\embervale_shroud_1280.bin` and `assets\embervale_height_1280.u16` under the folder
it is given. The fog test starts reads during 10,000 session changes, which takes a few
seconds.

The four MSBuild tests below include `src\dllmain.cpp` and link the rework
modules (`src\rework\*.cpp`). `map_features_test` drives the world-map adapters
and the Pergament marker mapping with a substitute snapshot source;
`renderer_test` checks that a fake device fails the Pergament renderer cleanly and
the classic widget keeps submitting. `map_features_test` also checks the custom-pin
flags, the `altar_zone_fallback` rounding, the hook timing slots, the minimap frames
line, the single read of the config file per poll, an even map rotation at 40..144 fps
and that the marked-point and altar feeds draw nothing without a decoded layout. The real
Pergament renderer runs there on a device that draws nothing: the cave view without a raster is an
empty disc, never the surface map. It also checks the cave map keys (`cave_map`, `cave_view_key`,
`cave_world`, `cave_map_save`,
`cave_layout`, `cave_levels`, `cave_world_profiles`, `cave_trace`: defaults, file values, the config
line), the world key with the profiles off (as in 1.0.0, one line per session) and on, the floor plan service (`off` loads
nothing, a missing file logs one `cave layout unavailable` line, the shipped file copied to a
temporary mod folder logs `cave layout ready` and switches to `near`), that `cave_detect_log=false` keeps the detector stepping for
the cave map, the view key cycle and the cave zoom.
The fake device fails the whole Pergament renderer, so a failure of only the cave pipeline is
covered on the GPU by `gpu_offscreen_test --cave-fail`, `--cave-fail-late` and
`--cave-fail-helper`.

Read-only validators against the running game (they open it with
`PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_VM_READ` only):

```powershell
cl /nologo /O2 /EHsc /W4 /std:c++17 /I src /I tools tools\validate_fog.cpp src\rework\live_fog.cpp /Fe:build\tools\validate_fog.exe
cl /nologo /O2 /EHsc /W4 /std:c++17 /I src /I tools tools\validate_markers.cpp src\rework\live_map_markers.cpp /Fe:build\tools\validate_markers.exe
cl /nologo /O2 /EHsc /W4 /std:c++17 /I src /I tools tools\validate_marks.cpp src\rework\live_waypoint.cpp src\rework\live_altars.cpp src\rework\live_map_markers.cpp /Fe:build\tools\validate_marks.exe
cl /nologo /O2 /EHsc /W4 /std:c++17 /I src /I tools /I include tools\gpu_offscreen_test.cpp src\rework\gpu_minimap.cpp src\rework\map_layers.cpp src\rework\cave_map.cpp src\rework\cave_levels.cpp src\rework\cave_detect.cpp src\rework\cave_layout.cpp /Fe:build\tools\gpu_offscreen_test.exe
```

`--exe <enshrouded.exe>` checks the file only; the comment at the top of each tool lists its options.

`validate_marks.exe --exe <enshrouded.exe> [--state 0x...] [--samples 20] [--interval-ms 100]`
decodes the marker, waypoint and altar layouts from the file. With `--state` (the
UI state address found by an earlier read-only session) it verifies that state's
header, then makes only targeted reads of the player array and the altar list; it
never scans memory. Exit codes: 0 ok, 2 no game, 3 decode failed, 4 state invalid
(game restarted), 5 read failed.

`--target <mode>` renders into another output (HDR10: `a2b10-hdr`). The HDR modes also compare every case with SDR and
check colours, backdrops and the white level. `present_gpu_test` runs the mod's own
renderer build and submit on a real GPU, with offscreen images. `layer_test` checks what
the layer passes to the mod, and that it forgets a destroyed swapchain and device:

```powershell
cl /nologo /O2 /EHa /W3 /std:c++17 /DUNICODE /D_UNICODE /I src /I tools /I include tests\present_gpu_test.cpp src\rework\live_fog.cpp src\rework\live_map_markers.cpp src\rework\live_waypoint.cpp src\rework\live_altars.cpp src\rework\cave_worlds.cpp src\rework\map_layers.cpp src\rework\gpu_minimap.cpp src\rework\cave_detect.cpp src\rework\cave_map.cpp src\rework\cave_layout.cpp user32.lib /Fe:build\tests\present_gpu_test.exe
.\build\tests\present_gpu_test.exe assets build\present_gpu
cl /nologo /EHsc /W4 /std:c++17 /LD /DLAYER_TEST_MOD tests\layer_test.cpp /Fe:build\layer_test\minimap_mod.dll
cl /nologo /EHsc /W4 /std:c++17 tests\layer_test.cpp /Fe:build\layer_test\layer_test.exe
.\build\layer_test\layer_test.exe
```

`gpu_offscreen_test` writes the marked-point and altar cases to
`<outdir>\pins_altars` (`--pins-outdir` changes it; `--no-extra` skips them). Run
it once with and once without `--trial-memory`. Both GPU tests use the first discrete GPU;
`--gpu <part of the name>` picks another one (without a match the test stops). On a machine
with two GPUs, pick the one the game is not using if the game is running.

The cave view cases (`docs/cave-map.md`) come after every other case, in `<outdir>\cave`
(`--cave-outdir` changes it; `--no-extra` skips them): `cave_basic_1x`, `cave_basic_3x`,
`cave_lower_floor_1x`, `cave_hall_1x`, `cave_markers_1x`, `cave_empty_1x`, `cave_underlay_1x`,
`cave_zoom5_1x`, `cave_zoom9_1x`, `cave_tail_1x`, `cave_sequence_1x` and with the rgba8 target
`cave_basic_srgb_1x`, then `cave_forced_cave_1x`/`_3x` (forced Cave: the badge opposite N, every
other pixel equal to the Auto frame) and in `cave\surface` `cave_forced_surface_1x`/`_3x`. Each has a surface twin in `cave\surface`; the checks cover rock,
path and lower-floor brightness, the disc outside, the sprite count, `LastCaveDrawn()` and
surface -> cave -> surface on one renderer (the last surface frame equals the first). With
`--target a2b10-hdr` every cave case is also compared with SDR. `--cave-fail` makes the cave
resources fail: every surface image must stay identical, one `cave view unavailable` line per
renderer, and a cave frame draws the surface. `--cave-fail-late` fails at the cave pipeline
after every other cave object was created (they must be freed), `--cave-fail-helper` fails the
staging buffer helper: its detail must appear in the `unavailable` line's reason and no
`Pergament renderer:` line about the cave may be written. `present_gpu_test` ends with the cave view
through the mod's present path (images in `<outdir>\cave`). Every image outside `cave\` must
stay byte-identical to the build before the cave map.

The floor plan cases follow (`docs/cave-map.md` 3.1): `cave_layout_synth_1x` and `_3x` draw a
synthetic room, corridor and walls in B and check that a plan floor lies between rock and a
path (luma 60..150), a wall is darker than 30, rock without plan stays darker than 48 and a path
on the plan stays lighter than 150. With `--caves <file>` (default
`assets\embervale_caves.bin`) the real plan is drawn: `cave_layout_nomad_1x` (zoom 6),
`cave_layout_nomad_zoom5_1x`, `cave_layout_nomad_zoom9_1x`, `cave_layout_nomad_cross_3x`,
`cave_layout_scavenger_1x`, `cave_layout_scavenger_near_1x` and `cave_layout_temple_1x`, each
with a trail walked over the plan's floors; `near` must keep fewer texels than `full` and none
farther than 25 m from the trail. `cave_layout_nomad_ramp_1x` and `_3x` (zoom 9, at
1540.5/380.5/9934.5) check the ramp that climbs out of the band: B is 255 on its last in-band
step (1547/9934), 40 on the next (1548) and 0 after it; that step is drawn as a fade (luma
30..75, no ink) while the hall wall at 1539/9945 stays darker than 30. The plan drawing changed `cave_underlay_1x` (the only older
image with an underlay); every other image stays byte-identical. Every floor plan case also counts
its isolated outlier pixels (a pixel whose luma lies more than 12 outside the range of its 8
neighbours, inside 0.85 R, away from the player arrow and the cave sprites): a gather footprint
that does not match the bilinear weights draws such dots along the plan edges, and they flicker as
the map turns. Where a 1 m texel covers at least 3 px (`_3x`, zoom 9) none are allowed; at zoom
5 and 6 in `_1x` a one-texel island of the real plan and the trail's ink edge are single pixels
themselves, so the count is only printed.

The MSBuild tests (`map_features_test`, `markers_test`, `renderer_test`, `tracking_test`) include
`src\dllmain.cpp`. `map_features_test` also checks the key names and that the `loot_menu_key` of an
old 1.0.0 config changes nothing. MSBuild's incremental check does not always see changes in
`src\dllmain.cpp` through the test's `#include`; use `/t:Rebuild` after editing it.

# Camera tracking regression tests

From a Visual Studio x64 Native Tools prompt at the repository root:

```powershell
MSBuild tests\tracking_test.vcxproj /p:Configuration=Release /p:Platform=x64
.\build\tests\tracking_test.exe
```

The projects use the v143 toolset (Visual Studio 2022), like the mod. Build output
can be redirected with the usual `OutDir` and `IntDir` MSBuild properties.

The executable includes the production reader and supplies synthetic ECS records.
It exits with a nonzero status on failure, including in Release builds. It checks:

- Named system identity and the registry's string length convention.
- Advancing the copied iterator, filtering the local entity, and preserving the
  original cursor.
- Updating player position and camera heading independently.
- Rejecting stale fallback samples, invalid transforms, and unavailable iterators.
- Preserving legacy publication when the named camera path is unavailable.

These tests do not load or hook the game and do not validate Vulkan rendering.

## Client 1076226 layout

The new path is limited to the observed Steam client layout. It requires matching
registry names and function pointers for `player_camera_transform` and
`player_waypoints_ui`, the expected iterator targets, and the camera entry bytes.
All addresses in the implementation are image-relative RVAs.

The camera iterator's 80-byte record provides `RenderTransform` at +0x10,
`LocalPlayerData` at +0x18, and `LocalPlayerCameraTransform` at +0x30. Position uses
the player's 32.32 fixed-point coordinates; heading uses the camera quaternion.
The local entity is selected by comparing the iterator's current entity ID with
`LocalPlayerData` at +4, matching the game's camera system. The iterator advances
its context at +8, so the hook operates on a private 16-byte context copy.

The same client moves the waypoint array to +0x305550. Its named registry entry
avoids a different system with an identical short prologue that the nearest-pattern
search can otherwise select.

## Vulkan command completion regression tests

```powershell
MSBuild tests\renderer_test.vcxproj /p:Configuration=Release /p:Platform=x64
.\build\tests\renderer_test.exe
```

The renderer test includes the production submission code with simulated Vulkan
callbacks. It checks delayed GPU completion across four frame slots and two
swapchain images (an overlay up to three frames late costs no frame, more work than
slots is skipped), unchanged
presentation waits when a draw is skipped, 100,000 submit/skip cycles, recording
and synchronization failures, and fence cleanup after waiting for idle. It does
not use a real GPU or establish long-session game stability.

The renderer checks the submission fence of the next frame slot before resetting its
command buffer and skips the overlay frame while that fence is unsignaled. Since
2026-11-29 the slots are separate from the swapchain images (image count + 2, used in
turn). The fence is
reset only after recording succeeds and is passed to the overlay's queue submit.
An API error stops overlay submissions until the renderer is rebuilt. Presentation
continues using the original wait semaphores when no overlay was submitted.

This protects the command-buffer lifetime required by
[vkResetCommandBuffer](https://docs.vulkan.org/refpages/latest/refpages/source/vkResetCommandBuffer.html).
The existing per-image presentation semaphores are retained; a submission fence
does not itself prove that presentation has consumed a semaphore, as described in
[the Vulkan semaphore reuse guide](https://docs.vulkan.org/guide/latest/swapchain_semaphore_reuse.html).

The earlier runtime acceptance above applies to camera tracking only. The
combined-build gameplay acceptance is recorded below; extended-session results
have not been separately recorded.

## Swapchain recreation and driver faults

The 2026-10-04 extension covers the recreated-swapchain issue identified in
[PR #4](https://github.com/elxokker/Enshrouded-minimap/pull/4). Renderer reuse now
requires matching image handles when available and the same tracked creation
generation, even when the swapchain handle and dimensions are reused. A missing
image list alone does not trigger continuous rebuilding.

Access violations while recording or submitting stop overlay submissions until
the renderer is rebuilt, preserving the game's original presentation waits.
The code does not retry a faulting driver every frame. The production code,
precompiled header and tests use `/EHa` so C++ scopes, including mutex guards, unwind before
the narrow access-violation handler runs. Other exceptions are not swallowed.

Release/x64 validation with MSVC v143 passed all 27 renderer and 17 tracking
checks. These include handle reuse, creation generations, delayed completion,
access-violation containment and scope unwinding.

On 2026-10-04, the user confirmed that the combined PR #5/#6 build from
`0ab0ffd2a5a28a044b8cbcc5ca76c461979e429f` was working and requested that both PRs
be marked ready for review. The confirmation followed deployment of the new
DLL and selection of `icon_style: "original"`.

Tested DLL SHA256:
`A20012F47AE3C3D082C9760186BC78578DC40820503A21C6DD95B6A9C5C0A8CA`.

This is user-reported gameplay acceptance. Individual scene-change,
resolution-change, display-sleep and extended-session results were not
separately recorded. Synthetic renderer checks do not prove live fault recovery
or an FPS improvement, and other executable variants remain unverified.
