// The game's saves as a whole: copies of all of them in one file (a .zip,
// which any computer opens), made at each start and on request, and put
// back from one: an older state, or another computer's.
//
// The saves are the title's folders on the console's E: drive,
// partition1/UDATA/4d530053 (a folder for each save, with its SaveMeta.xbx
// naming it) and partition1/TDATA/4d530053. They are signed with a key that
// is the same in every copy of the runtime (docs/runtime.md, XcHMAC), so one
// computer's load on another. Beside this, the runtime keeps the last five
// states of each single file (save-history, host/kernel_io.cpp).
//
// Runtime code: no std::format.
#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace qilin::platform::saves {

struct File {
    std::string name;   // "UDATA/4d530053/<save>/progress.xsv", UTF-8
    std::string bytes;
    int64_t time = 0;   // last written, seconds since 1970
};

// One save of the player's, from its folder's files.
struct Save {
    std::string folder, name;  // "0000006D0065"; the name given in the game, UTF-8 ("" if it can't be read)
    uint64_t bytes = 0;
    int64_t time = 0;
    std::string trouble;  // why the game won't load it, if that shows from outside ("" if nothing does)
};

// The title's files under `partition` (the folder UDATA and TDATA are in),
// sorted by name. False, with why, if one is there but can't be read: a copy
// without it would pass for whole.
bool collect(const std::filesystem::path& partition, std::vector<File>& files, std::string* error);
std::vector<Save> list(const std::vector<File>& files);

// The files as a .zip (stored, not compressed: a few dozen kilobytes) and
// back. Only names of the title's own folders are taken, whatever else and
// whatever folder above them the archive holds; nothing for one that holds
// none, is damaged (every file's checksum is tested), or is compressed.
std::string pack(const std::vector<File>& files);
std::optional<std::vector<File>> unpack(std::string_view archive, std::string* error);
// The saves in a file pack made, or in a folder: another data folder, or a
// partition1, UDATA or 4d530053 folder copied from one.
std::optional<std::vector<File>> open(const std::filesystem::path& source, std::string* error);

// The files put in place under `partition`, over the ones of the same names;
// saves it doesn't hold stay as they are. All or none: if one can't be
// written, those already written go back to what they were.
bool restore(const std::filesystem::path& partition, const std::vector<File>& files, std::string* error);

// The note of a change to a save under way, in the save's folder of the
// history: a whole state of it, for mend_cut_off to go back to if the run ends
// before the change is on the disk itself. `written` false: as it was before
// (the game empties a save, then writes it). True: as the game has written it
// and closed it, the disk not having it for certain yet. False if it can't be
// written; none is kept of a file past 1 MB (a save's largest is far smaller).
bool note_change(const std::filesystem::path& history, std::string_view bytes, bool written);
void forget_change(const std::filesystem::path& history);
// A change begins with `now` in the save. True if that is only a piece, cut off
// in an earlier run and not put back since: the note there is stays, as the one
// from before.
bool keep_change(const std::filesystem::path& history, std::string_view now);
// The save's bytes from before the change under way, if its note holds them.
std::optional<std::string> noted_before(const std::filesystem::path& history);

// A save the last run was stopped in the middle of writing (the task
// manager, a power cut), empty or with only a part in it, which the game shows
// as a damaged save. One with a note (note_change) goes back to the state in
// it if it is cut off, and is left alone if it is whole, shorter than before
// or not; what there was of it is kept as cut-off.bin in its history. A note
// or a save that can't be read now is left for the next start. One without a
// note that is empty, or nothing but zeros, gets its newest state in the save
// history (save-history in `data`). The names of those mended.
std::vector<std::string> mend_cut_off(const std::filesystem::path& data);

// The unfinished temporary files (file_store.cpp) a stopped run left among
// the saves, where the game would find them and every backup keep them, and
// in the backups' folder, where only old ones go: another computer that
// shares the folder can be writing one. How many.
size_t remove_unfinished(const std::filesystem::path& data, const std::filesystem::path& backup_folder);

// ---- The backups: "ghoulies-saves-<date>-<time>.zip" in a folder.
std::filesystem::path backup_folder(const std::filesystem::path& data, const std::string& setting);  // the setting's, or save-backups in `data`
struct Backup {
    std::filesystem::path file;
    std::string when;  // "2026-12-22 14:25"
};
std::vector<Backup> backups(const std::filesystem::path& folder);  // newest first
// A backup of `files` unless there are no saves in them or the newest one
// holds the same (then *made is empty and it is true). Past `keep` some go,
// never `spare`: of the days before the newest two thirds of `keep`, all but
// each day's last, then the oldest. (An evening of many starts pushed out
// every state from before it.)
bool back_up(const std::filesystem::path& folder, const std::vector<File>& files, size_t keep, std::filesystem::path* made, std::string* error,
             const std::filesystem::path& spare = {});
inline constexpr size_t kKeepBackups = 30;

// ---- A restore asked for in the settings menu, done as the game next
// starts: under the running game a save would be half one state, half another.
bool ask_restore(const std::filesystem::path& data, const std::filesystem::path& backup);
void cancel_restore(const std::filesystem::path& data);
std::optional<std::filesystem::path> restore_asked(const std::filesystem::path& data);
// The start's side: what was asked for, noted as begun until end_restore, so
// that a run ended half way through (one save old, one new) does it again at
// the next start; once, and not a third time, in case it's the copy that
// ends it.
std::optional<std::filesystem::path> begin_restore(const std::filesystem::path& data);
void end_restore(const std::filesystem::path& data);

}  // namespace qilin::platform::saves
