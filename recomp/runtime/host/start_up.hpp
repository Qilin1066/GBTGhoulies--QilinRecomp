// What qilin_run does around the game itself: its command line's help, the
// saves' commands and backups (platform/saves.hpp), the checks of the data
// and disc folders, and the log's lines about the computer and the run.
#pragma once

#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>

#include "settings.hpp"

namespace qilin::host {

// The option of `known` that `given` is a slip of ("--fulscreen"), or "".
std::string_view nearest_option(std::string_view given, std::span<const char* const> known);

// --list-saves, --export-saves, --import-saves and --restore-saves: done
// without the game, which isn't started. Returns the exit code.
struct SavesCommand {
    enum class What { None, List, Export, Import, Restore } what = What::None;
    std::string value;  // the file or folder; for Restore a backup's number in the list or its file
};
int run_saves_command(const SavesCommand& command, const std::filesystem::path& data);

// The game is running already and its data folder in use: that game's window
// comes forward (another copy of this very program; false if there's none, or
// it can't be told). And the other side of it: this game's window comes
// forward when another copy asks (Linux; Windows needs nothing for it).
bool bring_running_game_forward();
void come_forward_when_asked();

// The language of the boxes shown before the game's window: the menu's by the
// settings, or the computer's where there are none yet. The log stays English.
void set_box_language(const platform::Settings& settings, bool first_start);
// The first language the computer prefers that the disc has (XC_LANGUAGE's number); 0: none.
uint32_t computers_language(const platform::Settings& settings);
// A start that ends before the first picture, which a player who starts the
// game by a double click saw nothing of: a box says why (the log has its line
// already). None where somebody else says it: a run nobody watches (`box`
// false), a log kept in a file (the launcher shows its end), Android and iOS.
// watch_start: from now on, the stops of report_fatal (fatal.hpp) too, those
// while the game is played as well (its window went without a word).
enum class NoStart {
    NoGame,   // no disc was given: the program itself was double-clicked
    Disc,     // the disc, moved, unplugged or damaged
    Release,  // another release's disc
    Picture,  // no window, or no Vulkan
    Stopped,  // anything else
    InPlay,   // not a start: the game was being played
};
void watch_start(const std::filesystem::path& data, bool box);
void say_no_start(NoStart what, std::string_view why);
// The last run crashed, or stood still and was ended by force, without the
// launcher: its report (kept_report.hpp, crash-new.txt in the data folder) is
// looked for as the game starts, and take_last_end gives the sentence for the
// player, once: the report is crash-report.txt from then on, in the place of
// an earlier one. "" where there is nothing to say.
void look_for_last_end(const std::filesystem::path& data);
std::string take_last_end();
// The data folder is in use by another copy, whose window can't be brought
// forward. (Its settings are only read, for the language.)
void say_running_already(const std::filesystem::path& data, bool box);

// As the game starts, the data folder this run's alone (lock_folder) and the
// disk not yet the game's: a save cut off as it was written gets its last
// state back, a restore asked for in the menu is done, and the saves are
// copied if they changed. `box`: what a player must know is shown too.
void look_after_saves(const std::filesystem::path& data, const platform::Settings& settings, bool box);

// A data folder that can't be written to, or a disk nearly full: said before
// the game is played, not when it first can't save.
void check_data_folder(const std::filesystem::path& data, bool box);
// The disc's folders the game can't do without, missing from `disc`.
void check_disc_folder(const std::filesystem::path& disc, bool box);

// ghoulies.ini and the pipeline cache put aside (as ...-before-reset), so
// the start makes them anew. False if the settings couldn't be.
bool reset_settings(const std::filesystem::path& data);
// Two starts in a row that ended before a frame was shown (a crash, or
// ended by force): the player is asked whether to start with the defaults.
// True: they were reset. Counts this start until its first frames or its
// orderly end.
bool note_start(const std::filesystem::path& data, bool ask);

// The log's lines about the computer, the settings changed from the
// defaults, and, as the run ends in order, how long it was.
void log_computer();
void log_settings(const platform::Settings& settings);  // (again later only if they differ from the last time)
std::string run_facts();  // those two lines, for a capture's trace
void log_run();
// A path for the log, the home folder (and with it the account's name) left
// out: players paste the log as it is.
std::string log_path(const std::filesystem::path& path);
std::string log_text(std::string text);  // the same for a text with paths in it

}  // namespace qilin::host
