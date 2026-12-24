# Goals
The Xbox original has no achievements. With `goals = on` in `[comfort]` (the menu's Extras page, "Goals to reach"; off by default) this version has 40 of its own: a line bottom left says when one is reached, and "The goals" below the setting lists them all, with the day each was reached or how far the player is. There is no account and no network: they are kept in one file on this device.

The list and the rules are in `recomp/runtime/ui/goals.hpp`, with no game memory in them; `recomp/runtime/host/goals.cpp` reads the game, once a frame from `D3DDevice_Swap`, and writes nothing into it. Game files and saves are only read.

## The goals
| | |
| --- | --- |
| The story | chapters 1, 2, 3 and 4 finished; the story finished; 10, 50 and all 100 bonus books |
| Challenges | a medal; a gold one; a platinum one; a medal in all 20; gold in all 20; a medal for the run of them all |
| Skill | a scene unhurt with five ghouls beaten in it, and ten such; a scene with ten ghouls in less than two minutes; five ghouls within ten seconds; a scary scene with every button right, and ten such; a scene finished with the Grim Reaper after the player; a scene finished that beat the player three times |
| Things of the house | ghouls hit with 10 and 40 different things, 5 pieces of furniture, 5 kinds of food, a toilet brush, a French stick, a swordfish; things worth 5,000 broken in one scene, 25,000 in all |
| Ghouls | 100 and 1,000 beaten; 100 imps, 50 skeletons, 50 zombies, 25 mummies, 25 pieces of haunted furniture, 10 vampire chickens; eight different kinds |

## What counts
- **Help.** A goal that asks for skill doesn't count while a setting does its work, and its line says so. The scenes without being hurt, the quick scene and the five at once: not with `damage_taken` under 100, `defeat_help` after a defeat in that part, `damage_dealt` over 100, `fight_auto` or `game_speed` under 100, at any time in the scene, nor in a room with other ghouls (`other_ghouls`). The scary scenes: not with `button_scene_time` over 100, `button_scene_auto`, `button_scene_penalty` or `button_scene_fail` off, or a slower game, nor while the game's own Shocker Blocker presses the buttons. The Reaper: not with a slower game. Every other goal counts whatever is set, and no other setting matters (`show_way`, `mark_ghouls`, the Reaper's countdown).
- **A scene** goes from its first part to its last, as the scene's clock has it. A part begun again goes back to how things stood as it began, so the attempt that went well is the one that counts. Scenes entered in their middle don't count for the goals about whole scenes.
- **What adds up** (ghouls, things, what is broken) does so in the story and the challenges, in attempts that fail too. It begins as the goals are turned on.
- **Runs that play themselves** (`--press`, `--visit`, `--play`) reach nothing, unless `QILIN_GOALS` is set in the environment, which is for trying the goals; the log has a line for each.
- **Which disc.** The USA's and Europe's. Japan's keeps these numbers elsewhere: the goals do nothing there and the menu doesn't offer them. With `frame_rate = original` they work the same, as nothing in the game is changed.

## What the save has already
Chapters, books and medals are read from the save that is played, twice a second at 60 frames. What it has as it is chosen (or as the goals are turned on) is taken in without a line for each: one line says how many there were, and the list has them as "Reached before", without a day. The silence ends as the player first walks about.

## The file
`goals.txt` in the data folder, for all its saves and whoever plays them: a goal reached stays reached, chapters, books and medals are the best any one save had, and the rest adds up over all of them. To keep two players apart, give each a data folder (`--data-dir`). To begin anew, close the game and delete the file.

A line each: `reached.ID` (seconds since 1970, 0 for "before"), `count.NAME`, `thing.KIND` for each thing ghouls were hit with. It is written as the settings are (a new file put in place of the old one) when a goal is reached, while the game loads, as the player stops for a message, a cutscene or a menu (every 20 s at most) and as the game is left. Lines it doesn't know, a newer version's, are written back as they were. A file that is empty or holds zeros is kept as `goals.txt.damaged`, and `goals.txt.last`, as it was at the last start, is taken instead. A file that is there and can't be read isn't written over.

## Where the game has it
| What | Where |
| --- | --- |
| Who beat and hit whom in this scene | `0x52C274`: eight groups (`0x3A24` bytes) of 61 by 61 numbers, the row (`0xF4` bytes) who did it, the column to whom, by the kind of actor (`+6`), 0 for all; cleared as a script starts (`0x116EFC`), counted by `0x12AF80`. Group 0: beaten; 1 and 2: who was hurt, as the rule "Don't get hit" asks (`0xD0110`); 3: hits with a thing (`0xD00C0`). The copy at `0x512B78` is the running event's |
| The thing in the hand | the player's body (`+0x95C`), `+0x48`; its kind at `+6`. A hit counts for the thing held then, or in the three seconds before (thrown) |
| What the things broken are worth | `0x54597C`, as the challenges count it |
| Defeats in this scene | `0x506C8C` |
| The Reaper | an actor (`0x511B38`) of side 5 (`+0xCDC`) that is drawn |
| A scary scene | its update `0x84960`, hooked for the comfort settings already: state `+0x34` (8: it went well), buttons pressed `+0x20C` and needed `+0x210`, and `+0xB0`, set as a wrong one is pressed |
| Medals | `0x4E194C`, one for each challenge, then the run of them all (3 bronze to 6 platinum) |
| Books | `0x506C54` (`host/books.cpp`) |
| Chapters | the save's record (the list at `0x5462E4`, found by the name at `0x506C90`), `+0x102`: the script it goes on from |
