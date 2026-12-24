# Enshrouded Minimap Plus v2.0.0

An update of the in-game minimap. It runs with the
[Shroudtopia mod loader](https://github.com/s0t7x/shroudtopia/releases) 0.1.1 as before, and now also
with the Enshrouded Modloader.

**Not tested in the game yet.** The offline tests pass; the points marked "live test open" still need
a session in the game.

## What is new

- **No more blinking in the background** (live test open). While you type in another window, the map
  stays as it was. Before, it followed the mouse pointer of the other program.
- **Hotkeys only count while the game is in front** (live test open). Typing `+`, `-`, `*`, F7 or F10
  elsewhere no longer changes the minimap.
- **Enshrouded Modloader** (live test open): own package `-esl.zip` with a settings page. Settings and
  cave trails are taken over from Shroudtopia.
- **Four times larger cave maps**: up to 16384 chunks per world instead of 4096. Larger trails are
  saved in file version 2. Before the first such save, the old file is kept in `cave_trails\v1`.
- Only one copy of the minimap runs in a game, whatever loader started it.
- The F9 menu is no longer part of this mod. The old setting for its key is ignored.

## Going back to 1.0.0

1.0.0 leaves trail files of version 2 alone and starts with an empty cave map. To get the old map
back, copy the file from `cave_trails\v1` one folder up.

## Known limits

- Other players and pings (`show_other_players`, `show_pings`) are not drawn on current game
  builds; their memory layout is only known for the old client 1076226.
- As a client in another player's world, several features are unverified and fail closed
  (smoke, no markers).
- The cave floor plan is generated from build 27093864's world data. Buildings, water and your
  own terraforming are not in it; overhangs (giant trees, arches) can appear in it; caves reached
  only by a long drop or the grappling hook can be missing. A basement or overhang can switch the
  view to "cave" (use F7).
- Game updates can switch features off until the mod is updated; the game keeps running and the log
  names the reason.
- Only SDR and HDR10 swapchains are drawn on; other HDR modes show no minimap.

## Files

| File | For |
|---|---|
| `Enshrouded-Minimap-Plus-v2.0.0-shroudtopia.zip` | extract into the game folder |
| `Enshrouded-Minimap-Plus-v2.0.0-esl.zip` | install with the launcher of the Enshrouded Modloader |

The SHA-256 of each zip is in the `.sha256.txt` file next to it. The map data in the zips is derived
from Enshrouded's game files and belongs to Keen Games; it is included only for interoperability (see
`THIRD-PARTY-NOTICES.md`). Not affiliated with Keen Games.
