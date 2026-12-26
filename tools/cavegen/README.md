# cavegen: the cave floor plan (`assets/embervale_caves.bin`)

`cavegen` makes the floor plan that the cave view draws under the trail (`docs/cave-map.md`,
"Floor plan", config key `cave_layout`). It reads the game's own voxel world from the local game
files, read-only, and writes `embervale_caves.bin` (format `EMCAVL01`, [FORMAT.md](FORMAT.md)).
The file is game-derived like the other `embervale_*` assets: it holds no third-party data (no
wiki, map site or other mod's data), only what the generator computes from the user's installed
game.

| File | What |
|---|---|
| `cavegen.cpp` | the generator: KFC4 directory and `.dat` reader (read-only), port of the voxel codec of `keen::VoxelWorldResource` 509feadb (level 6, 0.5 m voxels), floor rules, writer, self-test, report |
| `FORMAT.md` | the file format and the floor rules |
| `make_cache.js` | decompresses `enshrouded.kfc_resources` once (Node's zlib zstd) into a cache folder for `cavegen` |
| `../../src/rework/cave_layout.h/.cpp` | the reader (`MinimapCaveLayout::Reader`), shared by the generator and the minimap |
| `../../src/rework/cave_halls_table.h` | the Hollow Halls boxes (floors there need a ceiling but not the terrain rule) |

The current file: game build 27410447, kfc data 1326332, 16,610,432 bytes,
SHA-256 `7af5ce54ff1f03334db008c4d5703b9f8c73a5a00112f576a0c81bfc6111c0db`, 39,129 chunks,
1,572,830 strands, 10,905,845 floor cells (up to 13 per cell). Regenerating it from the same game
files gives the same bytes. The voxel world of data 1317040 (build 27093864) is the same: with the rules of
then, both give the same floors (checked on 2026-12-26).

## Regenerate (after a game update)

Nothing is ever written under the game folder or a Steam folder (both tools refuse). `cavegen`
checks every output path twice, as given and in canonical form (full path; `\\?\` prefixes, 8.3
short names, `..`, junctions and links resolved; case ignored), and refuses UNC,
network and device paths, Steam folders and anything inside the `<kfc dir>` and `<game dir>`
given on its command line; `cavegen guardtest <scratch>` checks that rule (28 cases, in a
folder it makes under `<scratch>`). Use a scratch folder outside the repo for the cache (about
490 MB) and the output.

1. Resource cache, once per game version (Node 22.15 or newer):

   ```
   node tools\cavegen\make_cache.js --game "<Enshrouded folder>" --cache <scratch>\cache
   ```

2. Build (x64 Native Tools prompt, repo root):

   ```
   cl /nologo /O2 /EHsc /W4 /std:c++17 /I src tools\cavegen\cavegen.cpp src\rework\cave_layout.cpp src\rework\cave_map.cpp src\rework\cave_levels.cpp src\rework\cave_detect.cpp src\rework\map_layers.cpp /Fe:build\tools\cavegen.exe
   ```

3. Generate (about a minute with 4 threads; `--places` lists the parts and places the rules looked at; the run ends with `self-test: PASS`):

   ```
   start /low /wait /b build\tools\cavegen.exe gen "<Enshrouded folder>" "<Enshrouded folder>" <scratch>\cache assets\embervale_height_1280.u16 <scratch>\embervale_caves.bin --threads 4
   ```

   The first two arguments are the folder with `enshrouded.kfc` and the folder with the
   `enshrouded_NNN.dat` files (the same folder in a Steam install). The heightmap is the shipped
   `embervale_height_1280.u16`: regenerate it first if the update changed it
   (`tools/mapdata/extract_mapdata.js`).

4. Check, then copy `<scratch>\embervale_caves.bin` to `assets\`:
   - optional: `cavegen report <scratch>\embervale_caves.bin assets\embervale_height_1280.u16 <pois.tsv> <positions.txt> <png folder>`
     prints the hall areas, the cave regions and the floors at logged positions, and draws PNGs;
   - the minimap accepts the file only when its header names the game build and data version the
     mod is made for (`MinimapCaveLayout::kExpectedBuild` / `kExpectedData` in
     `src/rework/cave_layout.h`). It compares
     the file with these constants only; it does not see the build the game runs. After a game
     update that changes the voxel world, regenerate the file, update both constants with it, and
     check the Hollow Halls table (`docs/cave-detect.md`);
   - `tests/cave_layout_test.cpp` reads `assets\embervale_caves.bin` and checks it (see
     `tests/README.md`).

Other modes: `cavegen verify` (developer check: the C++ decoder block by block against tile dumps of
the Python reference decoder, which is not in the repo),
`cavegen column <kfc dir> <game dir> <cache> <x> <z>` (one voxel column, for debugging),
`cavegen guardtest <scratch>` (the output path guard, see above).

## Limits (also in `docs/cave-map.md`)

- "Under rock" includes surface overhangs: giant voxel trees and mushrooms, mesas and arches.
- Mesh props and buildings, water and the player's own terraforming (save game) are not in the
  voxel world, so they are not in the plan. After a game update the plan may differ from the game
  until the file is regenerated and the mod updated for the new build. The minimap cannot notice
  this: it checks only that the file was made for the build the mod names, so it keeps drawing
  the old plan (a file made for another build than the mod's is refused: trail only).
- The plan shows the floors within 3.5 m of the player's floor (the trail's band): a floor 2.5 to
  3.5 m above or below is drawn as the same level.
- A cave that only a drop of more than 4 m leads to is dropped when it is small, thin or low (FORMAT.md):
  most of those are gaps in the rock. The Hollow Halls are exempt.
