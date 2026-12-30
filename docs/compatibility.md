# Compatibility

[Documentation](README.md) · [Project page](../README.md)

## Game builds

| Build | State |
| --- | --- |
| 27410447 | 2.0.0 is made for it. The offline tests pass, and it was played for several hours alone with ESL Loader. |
| 27234833, 27093864 | 1.0.0 was tested in the game. |

The build is in Steam under Enshrouded › Properties › Updates.

**After a game update.** The mod finds the places it needs in the game and checks them at every start. What no longer fits stays
off, for example only smoke and no markers, and the log names the reason. The game keeps running. Then look at
[Releases](https://github.com/yourShika/Enshrouded-Minimap-Plus/releases) for a newer version.

**Map data.** The map textures, the shroud and the terrain heights come from the game data of the December 2026 builds (27054636 and
later), the cave floor plans from build 27410447. The mod does not see which build you play. When an update changes the world, the
plan may differ from the game until the data is made again ([how](building.md#new-game-data-after-an-update)).

## System

- Windows 10 or 11, 64-bit, and the Steam version of Enshrouded.
- A graphics card and driver with Vulkan. The game needs that itself.
- Microsoft Visual C++ 2015-2022 Redistributable (x64), current version. You get it from Microsoft: search for
  "Latest supported Visual C++ Redistributable".
- SDR and HDR10. In other HDR modes no minimap is drawn.
- **Not tested:** Linux, Wine and Proton.

## Loaders

One of the two is enough.

| Loader | State |
| --- | --- |
| [Shroudtopia](https://github.com/s0t7x/shroudtopia/releases) 0.1.1 | 1.0.0 was tested in the game with it. Loads `mods\minimap_mod\minimap_mod.dll`. |
| [ESL Loader](https://github.com/yourShika/Enshrouded-Modloader) 0.11.0 or newer (called Enshrouded Modloader before) | For 2.0.0 and newer, with the `-esl.zip`. |

Only one copy of the minimap runs in a game, whatever loader starts it.

### Moving from Shroudtopia to ESL Loader

ESL Loader takes over your settings and cave paths. The old files stay where they are. While Shroudtopia still loads the old
copy, the new one does not start, and ESL Loader says so:

1. Close the game and open the page "Andere Loader" (other loaders) in ESL Loader.
2. Find the old minimap in the list of Shroudtopia and switch it off.

The other mods of Shroudtopia stay on. You can also switch Shroudtopia off as a whole. "Zurücknehmen" (take back) on the same page
undoes the last change. This was checked with copies of the real files, not in the game yet.

### EML

EML does not load `minimap_mod.dll`; `src\mod.lua` in the mod folder is there only so that EML finds a file that does nothing. With EML
installed as well, keep a loader from the table for the minimap. If the game crashes at the start with EML's `dbghelp.dll`, try its
`dinput8.dll` instead. That works only next to Shroudtopia: ESL Loader uses the name `dinput8.dll` itself.

## Other mods

- **[Enshrouded Loot Magnet](https://github.com/yourShika/Enshrouded-Loot-Magnet):** update both mods to 2.0.0 or later together.
  Loot Magnet 1.x needs the menu on `F9` that was in the minimap 1.x and is gone since 2.0.0.
- **Other versions of this minimap,** such as the original one by elxokker, use the same folder `mods\minimap_mod`. Install only one,
  and replace the whole folder.
- **Other Shroudtopia mods** run next to it. When another mod uses `F10` or `F7`, change the key
  ([how](configuration.md#keys)). `+`, `-` and numpad `*` are fixed.
- More about mods and loaders: the [documentation of ESL Loader](https://github.com/yourShika/Enshrouded-Modloader/tree/main/docs).

## Multiplayer

- The minimap runs only on your PC. Other players and the server need nothing.
- It shows only what your own game knows.
- As a guest in another player's world some parts are not verified. What cannot be checked stays off (smoke, no markers).
- Other players and pings are not drawn on current builds.
- All servers share one cave map unless you use `cave_world` or `cave_world_profiles`
  ([settings](configuration.md#cave-map)).

## Going back to 1.0.0

1. Close Enshrouded.
2. Extract the zip of [1.0.0](https://github.com/yourShika/Enshrouded-Minimap-Plus/releases/tag/v1.0.0) into the game folder and
   replace the files. `cave_trails` stays.

2.0.0 saves very large cave maps in a new format. 1.0.0 leaves such a file alone and starts with an empty cave map. The file from
before is in `cave_trails\v1`: copy it one folder up. It replaces the newer map there, so copy the whole folder `cave_trails` first
if you want to keep that one.
