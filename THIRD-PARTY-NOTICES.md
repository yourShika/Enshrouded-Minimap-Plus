# Third-party notices

Enshrouded Minimap Plus is released under the MIT License (see `LICENSE`). This file lists the
work it builds on and the data it ships that is not covered by that license.

## Enshrouded Minimap (original project)

Minimap Plus is based on Enshrouded Minimap by elxokker,
https://github.com/elxokker/Enshrouded-minimap, released under the MIT License:

```text
MIT License

Copyright (c) 2024 Miguel Oppermann

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

The repository keeps the original project's commit history. The classic style and the first
hooks come from that project, as do the textures `embervale_minimap_frame.rgba` and
`embervale_player_arrow.rgba` (and the frame shaders `embervale_minimap_frame.vert.spv` /
`.frag.spv`). The original project does not document where the two textures come from; they are
shipped unchanged, as in the original project. If they are derived from the game's files, the
Keen Games notice below applies to them as well.

## Contributors

The live markers, world-map mirroring, death markers, the camera tracking fix and the renderer
robustness work were contributed by Nick Herks (GitHub: Aerox912) under the same MIT License.

## Shroudtopia mod interface headers

`include/shroudtopia.h` (the mod interface: `Mod`, `ModContext`, `ModMetaData`) and
`include/memory_utils.h` (memory and detour helpers) are the headers a Shroudtopia mod builds
against. They came with the original project (commit `49b7fc1`, "Initial clean minimap project")
and are kept unchanged; they are distributed here under the original project's MIT notice above,
as they were there. Neither file carries its own copyright or license header, and the interface
they describe belongs to the Shroudtopia mod loader, whose own license and authors could not be
confirmed from the files available to this project. If you are an author of these files and want
a different attribution or notice, please open an issue and it will be added.

The Shroudtopia loader itself is not included and must be installed separately.

## Game data from Enshrouded (Keen Games)

The following files are derived from the game files of *Enshrouded* by Keen Games:

- `embervale_realmap_512.rgba`, `embervale_realmap_1024.rgba`, `embervale_realmap_1280.rgba`
  (map textures rendered from the game's height data)
- `embervale_minimap_icons.bin` (marker icons from the game's map UI)
- `embervale_pois.bin` (static point-of-interest table)
- `embervale_shroud_1280.bin`, `embervale_height_1280.u16` (shroud zones and terrain height)
- `embervale_caves.bin` (cave floor plans computed from the game's voxel world)
- `embervale_mapdata.json` (provenance of the files above)
- in the source: `src/rework/cave_halls_table.h` and `tools/cavedata/halls_27093864.json`
  (Hollow Halls boxes)

They are the property of Keen Games. They are **not** licensed under the MIT License and are
included only so that the mod can interoperate with the game and draw the game's own map. They
will be removed on request of the rights holder. Enshrouded is a trademark of its owners; this
project is not affiliated with or endorsed by Keen Games.

## No other third-party code

The layer in `src/vk_layer/` is written for this project. `src/rework/vk_min.h` (and the few
Vulkan types inside `src/dllmain.cpp`) declare the Vulkan structs and entry points the mod uses,
with the same names, values and layouts as the Khronos header `vulkan_core.h`
(Copyright The Khronos Group Inc., Apache-2.0 OR MIT); they are written for API
interoperability and contain no other code from the Vulkan SDK. The loot menu draws its text with fonts installed in Windows; no font is shipped.
The F9 menu only exchanges state with the separate Enshrouded Loot Magnet mod through shared
memory; no code of that mod (or of AutolootCoop or Auto Loot Plus) is part of Minimap Plus.
