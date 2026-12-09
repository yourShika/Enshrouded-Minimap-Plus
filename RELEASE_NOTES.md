# Enshrouded Minimap Plus v1.0.0

First release of Minimap Plus, an in-game minimap for Enshrouded that builds on
[Enshrouded Minimap by elxokker](https://github.com/elxokker/Enshrouded-minimap) (v0.4.46) and the
live-marker work of Nick Herks.

**Tested in game on Steam build 27234833** (earlier also on 27093864) with Shroudtopia 0.1.1.
Needs the [Shroudtopia mod loader](https://github.com/s0t7x/shroudtopia/releases), Windows 10/11
x64 and the Microsoft Visual C++ 2015-2022 Redistributable (x64) (most PCs with Steam games already
have it).

## What is in it

- **Pergament map style** (default): parchment for explored land, drifting smoke for unexplored
  land read live from the game's fog of war, blue/purple shroud clouds and contour lines.
- **World-map markers**: only what the game's own world map lists (locations, altars, NPCs,
  custom pins, tombstones, hints).
- **Marked point** with a gentle pulse that sticks to the rim, rim ticks for distant custom pins,
  **flame-altar build areas** as dashed outlines.
- **Cave map**: automatic cave view underground and in the Hollow Halls, with the cave's **floor
  plan** (`cave_layout` full / near / off), your walked trail per floor, stairs and entrances,
  saved per world. **F7** cycles Auto / Surface / Cave; a rim badge shows a forced view, which
  ends by itself after fast travel, a portal or leaving the world.
- **HDR10** output with correct colours and brightness (`hdr_white_nits`).
- **F9 loot menu** for the separate mod
  [Enshrouded Loot Magnet](https://github.com/yourShika/Enshrouded-Loot-Magnet) (German labels;
  without that mod the menu says "Beute-Mod nicht geladen").
- Implicit **Vulkan layer bridge** (`minimap_layer.dll`), added for the game process only.
- The classic look of the original mod is still available (`map_style: "classic"`).

## Installation

1. Install the [Shroudtopia mod loader](https://github.com/s0t7x/shroudtopia/releases) (tested with
   Shroudtopia 0.1.1) and start the game once with it.
2. Close Enshrouded.
3. Download `Enshrouded-Minimap-Plus-v1.0.0.zip` below.
4. Extract it **into the Enshrouded game folder** (Steam: right-click Enshrouded > Manage >
   Browse local files). You get `mods\minimap_mod\` with `minimap_mod.dll`, `minimap_layer.dll`,
   `minimap_layer.json`, `mod.json` and the map data. The three `Enshrouded-Minimap-Plus-*` files
   at the top of the zip (license, notices, install guide) are not needed by the game.
5. Upgrading from the original minimap: replace the whole `mods\minimap_mod` folder. The old
   `embervale_fowr.bin` is no longer used and can be deleted.
6. Start Enshrouded with Shroudtopia. Settings: `shroudtopia.json` > `mods` > `minimap_mod`
   (see the README).

## Known limits

- Other players and pings (`show_other_players`, `show_pings`) are not drawn on current game
  builds; their memory layout is only known for the old client 1076226.
- As a client in another player's world, several features are unverified and fail closed
  (smoke, no markers).
- The cave floor plan is generated from build 27093864's world data. Buildings, water and your
  own terraforming are not in it; overhangs (giant trees, arches) can appear in it; caves reached
  only by a long drop or the grappling hook can be missing. A basement or overhang can switch the
  view to "cave" (use F7).
- Game updates can switch features off until the mod is updated; the game keeps running and
  `shroudtopia.log` names the reason.
- Only SDR and HDR10 swapchains are drawn on; other HDR modes show no minimap.
- The F9 menu labels are German only.

## Files

| File | SHA256 |
|---|---|
| `Enshrouded-Minimap-Plus-v1.0.0.zip` | listed in the release text and in `Enshrouded-Minimap-Plus-v1.0.0.sha256.txt` |

The map data in the zip is derived from Enshrouded's game files and belongs to Keen Games; it is
included only for interoperability (see `THIRD-PARTY-NOTICES.md`). Not affiliated with Keen Games.
