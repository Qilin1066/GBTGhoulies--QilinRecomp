# The clock for a whole run
For playing the story as fast as you can. With `run_clock = on` in `[comfort]` (the menu's Extras page, "Clock for a whole run"; off by default) a run through the story is timed, from a new story's first page to the ending. Nothing leaves the device.

The rules and the file are in `recomp/runtime/ui/run_clock.hpp`, with no game memory in them; `recomp/runtime/host/run_clock.cpp` reads the game, once a frame from `D3DDevice_Swap`, by way of the scene's clock (`scene_look` in `play_tools.cpp`), and writes nothing into it. There is no hook.

## Two times
- **Played**: as the scene's clock counts, the game's time step in the frames in which the player is in control. Unlike a scene's best time it goes on over defeats, "try again" and scenes begun again with F6: what was lost there was lost. Runs are held against each other by this one, as it doesn't depend on the computer.
- **Real**: all the time the run's save is played, with loading, cutscenes, pages, messages, the pause menu, this version's menu and photo mode. It stands still while the save isn't played: the game closed, or left for its first screen, the computer asleep, or on a phone another app in front. The list says in how many sittings a run was played.

Bottom left, under the scene's time if that is on, are the two times and, from the first scene's end on, how far the run was ahead of (`-`) or behind (`+`) the best one as the last scene ended. A line at each scene's end says the same.

## From where to where
- **It starts** by itself as the first page of the story (`chapter1_scene0_1book`) begins, which only a new story has. A run already under way in that save is replaced. Turned on later, the clock waits for the next new story.
- **It goes on** with its save, found by the save's name: close the game, come back tomorrow and choose *Play*. Up to eight saves can each have a run under way. Without a save it lasts until the story is left.
- **An older copy of the save** put back, or chapter 5 begun again as its clock ran out: the scenes played again are timed again, and the run's time goes on.
- **It ends** as the last part that is played (`chapter5_scene13_2playcam`, the front gate) is won, before the last pages and the credits.
- **Scenes and chapters played again** from the game's menus, and the challenges, are no part of it; while its save is played they cost real time.
- **Given up** in the menu, under "Runs through the story".

## What is noted with a run
| Noted | When, at any time in the run | The best run? |
| --- | --- | --- |
| `fight` | `damage_taken` under 100, `defeat_help` after a defeat in that part, `damage_dealt` over 100, `fight_auto` | no |
| `buttons` | `button_scene_time` over 100, `button_scene_auto`, the penalty or failing off | no |
| `slow` | `game_speed` under 100 | no |
| `reaper` | `reaper_time` over 100 | no |
| `gap` | part of the story was played with this clock off, or a scene is missing | never |
| `cutscenes` | `skip_cutscenes` is on, or pages of the book were skipped (A three times, then once more), or a room's cutscene ran fast (`fast_cutscenes`) | yes |
| `quick` | `quick_transitions` is on | yes |
| `mods` | mods were in use, whatever they change ([mods.md](mods.md)) | no |
| `ghouls` | a room was played whose ghouls `other_ghouls` had changed | no |

None of it stops a run. The best run, which the others are held against, is the one with the least played time that has none of those with "no" or "never". While there is none, it is the quickest that is whole. A part of a scene played with the clock off is only noticed if the clock was turned off and on again in the same start of the game; a whole scene always is.

Runs that play themselves (`--press`, `--visit`, `--play`) are none, unless `QILIN_RUN_CLOCK` is set in the environment, which is for trying the clock. Japan's disc keeps its numbers elsewhere: there the clock does nothing and isn't offered. With `frame_rate = original` it works the same, as nothing in the game is changed.

## The file
`runs.txt` in the data folder: the ten quickest runs that are over, the best one always among them, each with the times at every scene's end, and those under way. `[done]` or `[under way]` begins each; `time` and `split.SCENE` have the played and the real time in milliseconds. It is written as the settings are (a new file put in place of the old one) as a run begins, at each scene's end, while the player isn't in control (every 20 s at most) and as the game is left; a game that is ended by force loses what came after. Lines and parts it doesn't know, a newer version's, are written back as they were, and a note it doesn't know keeps a run from being the best. A file that is empty or holds zeros is kept as `runs.txt.damaged`, and `runs.txt.last`, as it was at the last start, is taken instead. A file that is there and can't be read isn't written over. Android's backup has it.

## LiveSplit
"Write the best run for LiveSplit" puts `ghoulies.lss` in the data folder: a splits file with a segment for each scene, the real time as LiveSplit's real time and the played one as its game time. What is noted with the run is in the category's name. One that was changed since (LiveSplit saves the player's attempts in it) isn't written over: the next is `ghoulies-2.lss`, and so on.

## Where the game has it
| What | Where |
| --- | --- |
| The scripts that go one after another | `0x511B64`: the whole story's, or another list put there for a scene or a page seen again (`0xE5680`, `0xE8520`) and for the last challenge; the clock counts only while it is the whole story's |
| The script that runs, the game goes on | as the scene's clock: `0x510E58`, `0x50E78C` ([runtime.md](runtime.md), "While playing") |
| A new save's first script | the one after the menu's in that list (`0x10E9D0`) |
| The save's name | `0x506C90`, from its choice on; emptied on the way to the first screen (`0x11EAD0`) |
