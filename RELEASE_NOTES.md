# Enshrouded Minimap Plus v2.0.0

An update of the in-game minimap. It runs with the
[Shroudtopia mod loader](https://github.com/s0t7x/shroudtopia/releases) 0.1.1 as before, and now also
with ESL Loader.

**How far it is tested:** all offline tests pass, and it was played for several hours alone in a world of its own, with
ESL Loader. Only checked without the game: the newest changes to the cave view (in a cellar and in caves without a floor
plan), the hotkeys and the map while another window is in front, the cave map per server, and the package for Shroudtopia.

**New license:** from 2.0.0 on, free for non-commercial use only. Selling it or any other commercial use needs the prior
written permission of yourShika, see `LICENSE`. The original project, the work of Nick Herks and version 1.0.0 stay under
the MIT License.

## What is new

- **No more blinking in the background**. While you type in another window, the map
  stays as it was. Before, it followed the mouse pointer of the other program.
- **Hotkeys only count while the game is in front**. Typing `+`, `-`, `*`, F7 or F10
  elsewhere no longer changes the minimap.
- **ESL Loader**: own package `-esl.zip` with a settings page. Settings and
  cave trails are taken over from Shroudtopia.
- **The cave view follows you faster**. Back on open ground the surface map
  returns within 2 seconds instead of about 13 (exceptions: see "Known limits"), and a menu or a lost
  position no longer starts the wait again. A mapped cave shows after about 2 seconds instead of 8. A
  shallow cave stays a cave.
- **Cellars and deep caves**: a cellar in a slope no longer shows the surface map, and large caves that
  you reach only by a long drop are now in the floor plan. Before, the map around you stayed black there.
- **All cave levels at once**: your level is bright, the others are darker the farther
  they are above or below you, and it changes smoothly on stairs. `cave_levels: "current"` brings back
  the old picture.
- **A cave map per server** (`cave_world_profiles`, off): the mod knows a server again
  and gives each its own trail; a new world in an old save slot starts a fresh one. Nothing is deleted.
- **`cave_trace`** (off): a small file for bug reports about a wrong switch, without real places or
  names.
- **Four times larger cave maps**: up to 16384 chunks per world instead of 4096. Larger trails are
  saved in file version 2. Before the first such save, the old file is kept in `cave_trails\v1`.
- Only one copy of the minimap runs in a game, whatever loader started it.
- The F9 menu is no longer part of this mod, and the old setting for its key is ignored. The mod that
  used this menu needs its own version 2.0.0: update it together with the minimap.

## Going back to 1.0.0

Extract the zip of 1.0.0 into the game folder and replace the files; `cave_trails` stays. 1.0.0
leaves trail files of version 2 alone and starts with an empty cave map. To get the old map back,
copy the file from `cave_trails\v1` one folder up. It replaces the newer map there: copy the
`cave_trails` folder first if you want to keep that one.

## Known limits

- Other players and pings (`show_other_players`, `show_pings`) are not drawn on current game
  builds; their memory layout is only known for the old client 1076226.
- As a client in another player's world, several features are unverified and fail closed
  (smoke, no markers).
- The cave floor plan is generated from build 27410447's world data. Buildings, water and your
  own terraforming are not in it; overhangs (giant trees, arches) can appear in it; small or
  low caves reached only by a long drop can be missing. A basement or overhang can switch the
  view to "cave" (use F7). Standing under a hole in a cave roof for more than about 4 seconds can show
  the surface map for a moment, and running in and out of a mouth every two seconds switches the view
  every time.
- Three places need longer than 2 seconds for the way back to the surface map. On a slope right next to
  a cave mouth it takes about 4 seconds, or 5 after a quick in and out. In gorges and in ruins without
  a roof whose floor lies 1 to 8 m below the terrain around it takes about 10 seconds and 15 m of
  walking; while you stand still the cave view stays. Under a roof at the height of the land around it
  (an arch, a big tree) it takes about 10 seconds. So the high hall in the middle of a tower shows the
  surface map when you stay in it longer than that. F7 switches at once.
- Game updates can switch features off until the mod is updated; the game keeps running and the log
  names the reason.
- Only SDR and HDR10 swapchains are drawn on; other HDR modes show no minimap.

## Files

| File | For |
|---|---|
| `Enshrouded-Minimap-Plus-v2.0.0-shroudtopia.zip` | extract into the game folder |
| `Enshrouded-Minimap-Plus-v2.0.0-esl.zip` | drag it into the window of ESL Loader (0.11.0 or newer) |

The SHA-256 of each zip is in the `.sha256.txt` file next to it. The map data in the zips is derived
from Enshrouded's game files and belongs to Keen Games; it is included only for interoperability (see
`THIRD-PARTY-NOTICES.md`). Not affiliated with Keen Games.
