# Building and how it works

[Documentation](README.md) · [Project page](../README.md)

- [Build](#build)
- [Tests](#tests)
- [Map of the repository](#map-of-the-repository)
- [How it works](#how-it-works)
- [New game data after an update](#new-game-data-after-an-update)

## Build

You need Windows and **Visual Studio 2022** (Community or Build Tools) with *Desktop development with C++* (MSVC v143, a Windows 10
or 11 SDK). There are no other dependencies, and the game is not needed: its data in `assets\` is part of the repository
([whose it is](../THIRD-PARTY-NOTICES.md)).

```powershell
git clone https://github.com/yourShika/Enshrouded-Minimap-Plus.git
cd Enshrouded-Minimap-Plus
powershell -ExecutionPolicy Bypass -File .\build-release.ps1
```

| Option | What it does |
| --- | --- |
| none | builds and checks `minimap_mod.dll` and `minimap_layer.dll` (Release, x64) |
| `-Package` | also writes both zips, `-shroudtopia` and `-esl`, with their SHA-256 to `dist\` |
| `-LowPriority` | one compiler process at idle priority, for building while a game runs |

The DLLs are then in `build\x64\Release\mods\minimap_mod.dll` and `build\layer\minimap_layer.dll`.

- **Version:** it is written only in `assets/mod.json`. The build takes it from there and checks both DLLs.
- **Shaders:** the compiled SPIR-V is in `src/rework/minimap_shaders_spv.h`. Only when you change a shader, make it again with
  `tools/build_shaders.ps1 -DxCompiler <dxcompiler.dll with SPIR-V>`.

## Tests

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File tests\run-tests.ps1
```

This builds and runs all offline tests, without the game and without a graphics card. `-Only <names>` runs a part. Three tests also
check copies of `enshrouded.exe`: pass the paths of your own copies with `-Exe`; without it they skip that part.

The two GPU tests draw offscreen on the first discrete graphics card and are only built when `-Only` names them;
`--gpu <part of the name>` picks another card. Everything else: [tests/README.md](../tests/README.md).

## Map of the repository

| Path | What |
| --- | --- |
| `src/dllmain.cpp` | mod entry, hooks, settings, drawing into the frame |
| `src/rework/` | renderer, fog, markers, marked point, altars, cave detector, cave map, floor plan |
| `src/vk_layer/` | the Vulkan layer |
| `shaders/` | HLSL sources of the shaders |
| `include/` | Shroudtopia headers |
| `sdk/` | interface of the Enshrouded Modloader (frozen copy, checked by hash) |
| `packaging/` | manifest, settings page and German guides of the zips |
| `assets/` | data that is copied next to the DLL |
| `tools/` | data generators, validators and the offscreen GPU test |
| `tests/` | unit and integration tests |

## How it works

- **Loading.** The loader loads `minimap_mod.dll` before the game creates its Vulkan instance. The mod adds its own folder to
  `VK_ADD_IMPLICIT_LAYER_PATH`, for the game process only, so the Vulkan loader finds `minimap_layer.json`. Nothing is registered
  system-wide. The environment variable `DISABLE_EMBERVALE_MINIMAP_LAYER=1` turns the layer off.
- **Drawing.** The layer hands the game's device, queue, swapchain and present calls to the mod. The mod records the minimap into the
  game's swapchain image right before it is presented. SDR and HDR10 are supported; unknown formats are left alone.
- **Reading the game.** At the start the mod finds the game systems it needs by name and checks their code bytes. Then it reads your
  position, the direction of the camera, the fog of war and the world map's own list of markers. Every read is guarded and checked. A
  check that fails turns only that part off and writes one log line.
- **Cave map.** A detector compares your height with the terrain (`embervale_height_1280.u16`) and with the boxes of the Hollow Halls,
  and so decides between surface, underground and hall. Your paths come from your own position. The floor plan comes from
  `embervale_caves.bin`, which `tools/cavegen` computes from the game's voxel world beforehand. More:
  [cave-map.md](cave-map.md) and [cave-detect.md](cave-detect.md).
- **Files it writes.** Log lines, the files in `cave_trails` and, with `cave_trace`, the trace files next to that folder. No saves, no
  game files and no settings file.

## New game data after an update

The generators only read the game files and never write into the game folder. They need Node.js 22.15 or newer. `<scratch>` is a
folder of your own outside the repository.

| Data | Tool |
| --- | --- |
| Shroud and height layers | `node tools/mapdata/extract_mapdata.js --game "<Enshrouded folder>" --out assets --cache <scratch>/mapdata-cache` |
| Map textures `embervale_realmap_*.rgba` | `node tools/mapdata/render_realmap.js --assets assets`, after the step above |
| Check of the map data | `node tools/mapdata/verify_mapdata.js --assets assets --out build/mapdata_preview` |
| Cave floor plans `embervale_caves.bin` | `tools/cavegen`, steps in [tools/cavegen/README.md](../tools/cavegen/README.md); then update `kExpectedBuild` and `kExpectedData` in `src/rework/cave_layout.h` |
| Boxes of the Hollow Halls | `node tools/cavedata/gen_halls.js` makes `src/rework/cave_halls_table.h` ([how](cave-detect.md#4-the-hollow-halls-table)) |

<p align="center"><img src="images/cave_data_overview.png" width="70%" alt="The whole world from above: cave floors in orange, the Hollow Halls in cyan at the top left"></p>
<p align="center"><sub>Everything in <code>embervale_caves.bin</code>, made from the game files: cave floors in orange, the Hollow Halls in cyan.</sub></p>
