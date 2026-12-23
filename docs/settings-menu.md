# The settings menu

`recomp/runtime/ui/`: Dear ImGui over the game's window, the game standing still under it. Its settings are `platform/settings.*` (`ghoulies.ini`).

## Adding a setting

1. `settings.hpp`: the field and its default. `settings.cpp`: its line in `settings_text`, with a comment saying what it takes, and in `parse_settings`, with `expect` for the warning. A case in `settings_tests.cpp`.
2. `menu.cpp`: its line on a page, in English, as for ImGui.

That is enough: the page's defaults, *Undo this visit's changes*, the profiles and Find take it up by themselves. `ImGui::` in `menu.cpp` is the menu's own layer (`menu_widgets.hpp`), which looks each label up in the table, lets only what matches through while the player searches, and remembers which setting is chosen, with its value, for its explanation and for reading aloud (`Menu::read_aloud`; an item drawn with ImGui's own functions says its words with `menu_imgui::aloud` after it).

3. Its translations: `menu_phrases.inc`, the English exactly as in `menu.cpp`, then German, French, Spanish and Italian (with the game's own word where it has one: Ghul, goule, guli, mostro; Mutprobe, défi, desafío, sfida; Energie, énergie, energía, energia); and in `menu_help.inc` the line said at the menu's foot (what the setting changes, and what it costs), whose translations are phrases too. Without them the label is shown in English, and `settings_tests` fails: it names each word of the menu's source that has no translation and each setting without an explanation. What needs none is listed there. 4. Which of the file's settings it is: a line in `menu_settings.inc` (`{"Gamma (the dark parts' light)", "display.gamma"}`). The dot before a changed setting, going back to its default, and Find's *Only what I have changed* work from it. `settings_tests` names a setting of the menu's without one, and one of the file's that no label stands for. Words a player would look for it by that neither its label nor its explanation has go into `menu_finds.inc`, in each language.

A setting that is only on its page with another one goes through `ImGui::offered(shown now, its label, the other's label)`, so Find can name it and say what it needs. What few players need goes in a folded section, `ImGui::Fold(name, its settings)`: Find looks in it all the same, and it says beside its name how many of its settings are changed. A setting that does nothing as the others are set says so beside it (`aside`), and is never greyed out: a controller's place would be lost with it.

Sentences with something filled in use `fill(T("... {0} ..."), {...})`, so each language can put it where it belongs.

`settings_tests` checks the table: the same places to fill in, only letters the menu's font has (Latin-1) (French has `\u00a0`, a space no line breaks at, before `: ; ! ?`), and each phrase still in the source as written, so a label can't lose its translations by being reworded.

The keys' names are in `menu_keys.inc`. Messages put together elsewhere (`d3d.cpp`, `texture_packs.cpp`, `saves.cpp`) reach the menu in English and are matched with a phrase that has `{0}` where their values are (`translated_message`).

A label wider than its room is broken at its spaces (`fitted`). `qilin_menu_words_test` lays the words out in the menu's own font without a window, in each language at 640x480 and 1280x720 with text at 200%, and fails when one runs past the side; `--list` prints what a list's closed box can't show whole at its usual width. The same test works three settings with keys (left and right, Delete, a list opened, Find's *Go there*).

To look at the pages: `qilin_menu_preview --pictures FOLDER --size 640x480 --data-dir DATA` writes each page as PNG files of that size, scrolled a window at a time, without a window on the desktop; `--find WORDS` the Find page alone; `--marks LOG` instead the sounds' arrows of a sound log, as see-through pictures to lay over the frames of the same names; a line of it may also have the scene's clock, a medal in reach, photo mode's words, the skip prompt or a message (`clock 1:02.3 0:58.1`, `medal 3 2 1:25 1:47`, `photo`, `skip`, `said WORDS`, after a `;`) and where the game's numbers are in a corner (`hud LEFT RIGHT TOP BOTTOM`, 0-1 of the window, which the log has too). The language and the text size are those of `DATA/ghoulies.ini`.

## What it does

- **What is changed** has a yellow dot before it. Delete, a controller's Y, a right click or a tap on the dot puts that setting alone back at its default; the menu's foot says so, and what the default is.
- **Left and right** (the arrow keys, the D-pad) change the slider or list chosen, a slider to the next round number. *Quality*, the sound device and the lists of buttons are opened first: one press there would lose what was set.
- **Find** takes several words in any order, with or without hyphens, in the menu's language or English, and the words of `menu_finds.inc` (*fps*, *lag*, *Ruckeln*). Each result has its page and section, and *Go there* opens that place. *Only what I have changed* lists every setting that isn't at its default.
- **As on the console**, **For a handheld** (`apply_setup`): several settings at once, kept. *Original* only shows the console's picture for comparing, and is off again at the next start.
- **Language.** `menu_language = auto` follows the game's; a disc's Japanese, Korean and Chinese show the menu in English, as its font has Latin letters only. Names the system gives (sound devices, screens, folders) in other letters are drawn with one of the system's fonts, read when a name first needs it (`ui/system_letters.cpp`).
- **This page's defaults** resets the page's sections of the file (`default_display`, `default_controls`, `default_sound`, `default_comfort`, the last with the fighting button, which the file has under [controls]). The menu's own text size, language and contrast (on the Game page), full screen and the game's language are left.
- **The picture shows through** while a colour, sharpness or CRT slider is being moved (`picture_setting`, called after the slider). On a window more than twice as wide as high the menu keeps to a 16:9 part in the middle.
- **The game's last messages** (Comfort, under *While playing*) are the last twelve since the game started, from `host::last_messages`; they aren't saved.
- **Bonus books found** (the same place) lists the save's bonus books by chapter, with the scenes where one is missing (`host::bonus_books`, read as the menu opens).
- **Left alone** for a second and a half, the menu is drawn ten times a second, not sixty (`Menu::idle_ms`); any event draws it at once.
- **With a controller**, Find has letters to choose, as nothing can be typed.
- **Quality** (`apply_preset`) sets the settings that cost or save speed together; the shape, the frame rate and the HUD aren't among them.
- **Profiles** are whole settings files, `ghoulies-1.ini` to `ghoulies-3.ini` beside `ghoulies.ini`. Loading one leaves full screen as it is.
- **The file.** Nothing is written when nothing changed. A file edited by hand while the game runs is taken up as the game's window comes to the front or the menu opens; one edited with the menu open is kept as `ghoulies.ini.edited` before the menu writes over it; one with lines that couldn't be read as `ghoulies.ini.bak`, and the game says so on screen. One that is empty or full of zeros (a power cut before it reached the disk) is kept as `ghoulies.ini.damaged`, the settings of the last good start (`ghoulies.ini.last`) are used, and the game says so on screen.
