# embervale_caves.bin: format EMCAVL01 (version 2)

Cave floor plan of the whole Enshrouded world (Embervale plus the Hollow Halls corner), at 1 m. It is
generated offline by `cavegen.cpp` from the user's own local game files (game build 27410447, kfc data
1326332, `keen::VoxelWorldResource` 509feadb level 6). It contains no third-party data.
The reference reader is `MinimapCaveLayout::Reader` in `src/rework/cave_layout.h/.cpp` (zero-copy,
no allocation in `Open` or `Fill`); the generator uses the same code. How to regenerate the file:
`README.md` in this folder.

All integers are little-endian. Coordinates are world metres. x grows east, z grows north, y is height.
Cell (x, z) covers [x, x+1) × [z, z+1), for x and z from 0 to 10239.

## Header (64 bytes)

| off | type | field | value |
|---|---|---|---|
| 0 | char[8] | magic | `EMCAVL01` |
| 8 | u32 | version | 2 (1 had no inside strands) |
| 12 | u32 | headerBytes | 64 |
| 16 | u32 | gameBuild | 27410447 |
| 20 | u32 | dataVersion | 1326332 (the kfc version number) |
| 24 | u32 | worldSize | 10240 (m) |
| 28 | u16 | chunkSize | 32 (m, one cell = 1 m) |
| 30 | u16 | chunksPerAxis | 320 |
| 32 | u16 | unitsPerMetre | 2 (heights are stored in 0.5 m units) |
| 34 | u16 | flags | 0 |
| 36 | u32 | indexOffset | 64 |
| 40 | u32 | chunkCount | non-empty chunks |
| 44 | u32 | strandCount | total strands |
| 48 | u32 | floorCount | total floor cells (cell × floor) |
| 52 | u32 | fileSize | file size in bytes |
| 56 | u32 | crc32 | standard CRC-32 (zlib/PNG polynomial) of the whole file, with these 4 bytes counted as zero |
| 60 | u32 | reserved | 0 |

## Chunk index

`u32 offset[320*320]` at `indexOffset`, in row-major order `cz*320 + cx`. Chunk (cx, cz) covers
x in [32cx, 32cx+32) and z in [32cz, 32cz+32). `offset` is the byte offset of the chunk record from
the start of the file. 0 means the chunk is empty. Offsets are 4-byte aligned. Lookup takes O(1).

## Chunk record

| off | type | field |
|---|---|---|
| 0 | u16 | minH: lowest floor height in the chunk (0.5 m units) |
| 2 | u16 | maxH: highest floor height in the chunk |
| 4 | u16 | strandCount |
| 6 | u16 | dataBytes: size of the strand data |
| 8 | u16[33] | rowStart: byte offset of row r's strands in the strand data (r = 0 is the south row z = 32cz). rowStart[0] = 0 and rowStart[32] = dataBytes |
| 74 | u16 | pad |
| 76 | u8[dataBytes] | strand data, padded with zeros to a multiple of 4 |

`minH` and `maxH` let `Fill` skip a whole chunk when the height band misses it.

## Strand

A strand is a horizontal run of consecutive floor cells in one row. Each cell's height is stored
as a 4-bit delta from the previous cell, so slopes stay in a single strand. One cell can hold
several floors at different heights (up to 13 in the current file), and each of those floors
belongs to a different strand. Within a row, strands are sorted by (x0, h0).

| off | size | field |
|---|---|---|
| 0 | u8 | bits 0..4: x0 (0..31, inside the chunk); bit 5: an edge mask follows; bit 6: the floors are *inside*; bit 7: 0 |
| 1 | u8 | len (1..32, with x0 + len <= 32) |
| 2 | u16 | bits 0..12: h0, the height of the first cell in 0.5 m units; bits 13..15: kind = 1 (floor) |
| 4 | ceil((len-1)/2) bytes | deltas: nibble k (low nibble first) is a signed 4-bit value, -7..7, with h[k+1] = h[k] + nibble k |
| … | ceil(len/8) bytes, only when bit 5 is set | edge mask: bit k (LSB first) = 1 when cell x0+k is an *edge* floor |

**Floor height.** h × 0.5 m is the top of the floor voxel, which is where the feet are. Heights are
13 bits wide, so the maximum is 4095.5 m.

**Inside floor.** The way to the open sky is long (below). A strand is either inside or not, so a run of floors is
cut where that changes.

**Edge floor.** An 8-neighbour cell is rock between h and h+2 m, and that neighbour has no kept floor
within 1.5 m of h. To draw walls, dilate the edge floors into the empty neighbouring texels. That
outline is what `Fill(..., wallValue)` draws.

## What counts as a floor (cavegen rules)

- **Voxel rule.** A voxel is solid when material != 0 and density >= 128. Materials 0x80 and above
  are built voxels, for example the night-temple floors with density 119, and they count as solid
  whenever their density is not 0. A 1 m cell is solid at a 0.5 m layer when at least 2 of its 2×2
  voxel columns are solid. Everything below y = 0 is solid.
- **Floor.** A solid layer with at least 2 m of air above it (headroom), and a ceiling: the first
  solid layer above, at most 192 m higher. The 96 m limit was raised because the night-temple cavern
  is 101 m tall. The floor must also lie at least 1 m below the terrain heightmap, taking the maximum
  of the 3×3 texels at 8 m. Inside a Hollow Hall box (`cave_halls_table.h`) the floor needs a ceiling
  at any height and the heightmap rule does not apply.
- **Noise.** Floor cells whose connected area is under 4 m² are dropped. Connectivity uses
  4-neighbours with a step of at most 1.5 m.
- **Reachability.** Floors are joined across 8-neighbours with a step of at most 4 m, or a drop: the air above
  the lower floor reaches 2 m above the higher one. A component is
  kept when it touches an open-sky floor (an exit) or has a room of a hall. Sealed voids inside the rock
  are dropped. A part of it without an exit that only drops join to the rest must cover at least 50 m² and
  have at most 70 % edge cells, and outside the halls a mean headroom of 3.5 m: the others are thin cracks
  and gaps in the rock.
- **Inside.** The open is every floor without a ceiling, and at terrain height also every floor under a roof more
  than 12 m up (a big tree, an arch, a bridge). A place is inside when it is at least 4 m from the open, walked over covered floors with the
  steps above, and part of an area that reaches 10 m or more from it and has 200 m² or more below the
  terrain. The covered floors of such an area that are not below the terrain join the plan: the upper
  rooms of a cellar in a slope. So do, without the mark, the floors of the same building that are 4 m from
  the open when a high roof counts as open only where the ground under it borders on a floor without a
  ceiling: the high hall in the middle of a tower.
- At most 64 floors are kept per column; none is dropped in the current file (up to 15 per cell
  before the reachability rule, 13 after it). The limit used to be 6, keeping the lowest 6, which
  cut holes into the upper levels of the Hollow Halls (7,529 floor cells). Floors within 1.5 m of
  each other are merged.

## Runtime use (CaveUnderlay::Fill)

The minimap's `MinimapCaveLayout::Provider` (`src/rework/cave_layout.cpp`) reads the file once on a
background thread, validates it (`Reader::Open` and the build check: `gameBuild` 27410447 and
`dataVersion` 1326332 are what the mod is made for), keeps it in memory and fills the cave raster's
B channel:

```cpp
// cave_layout = full: when the window or the band changed, into the kept plan, which is then copied
reader.Fill(w.westX, w.northZ, w.size, w.floorY, w.floorHalf, plan, 255 /* floor */, 96 /* wall */,
    40 /* continuation */, scratch);
// cave_layout = near: the same, then MaskNear(trailRgba, w.size, 24.0f, plane, scratch)
```

- The texel at (col, row) is cell (westX + col, northZ - 1 - row). Row 0 is north. This matches
  `MinimapCaveMap::RasterWindow`.
- A floor whose height is within `floorY ± floorHalf` gets `floorValue`. Every other texel is 0.
  With `continueValue != 0` (2 .. `floorValue - 2`, not `wallValue`; it needs a `scratch` of
  size×size bytes), an empty texel whose cell has a floor at most `kContinueStep` (4 units, 2 m)
  above the band, next to (8 neighbours) an in-band floor at most 4 units below the band's top,
  gets `continueValue`, and the same below the band: a ramp or stair that leaves the band. Then,
  with `wallValue != 0` (2 .. `floorValue - 2`), rock outlines are added next to edge floors on
  the texels still empty. A cell is an edge cell only when all its in-band floors are edges.
- Measured at the densest windows of the file (a scratch benchmark and
  `tests/cave_layout_test.cpp`, idle priority, medians of 21 to 101 runs of 256×256):

  | mode | median |
  |---|---|
  | floors only | 0.17–0.20 ms |
  | with wall outline | 0.20–0.24 ms |
  | walls and continuation (what the provider uses) | 0.26–0.31 ms |

  Rare maximums of 1–4 ms come from the scheduler preempting the idle-priority process. The walls
  are dilated only on rows that hold an edge floor, the continuation only on rows with a floor
  just outside the band.
- `Fill` reads only the chunks the window touches, up to 9×9 = 81, and skips a chunk early when
  its minH/maxH misses the band.
- `Open` checks the magic, version, sizes and CRC, and parses every strand. It takes about 55 ms
  once at load and never allocates.
- `CellEntries(x, z, out, max)` returns the floors of one cell as `h | 0x2000 | edge << 14 | inside << 15`.
  `ForRow` iterates over one chunk row.
