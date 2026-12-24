// A crash's or a freeze's report kept beside the saves, where nobody keeps the
// log: a game started without the launcher took its window, and its console
// with all it had said, away without a word. The next start says so once
// (start_up.cpp's take_last_end). The launcher's run has its log in a file,
// Android the system's own word, iPadOS platform/ios.cpp's last-stop.txt.
// A stop that shows a box keeps its report too, and the box names the file.
//
// One file, written over by the next, of some 20 KB at most.
//
// Runtime code: no std::format.
#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string_view>

namespace qilin::host::kept_report {

// Reports go to `file` from now on (never called: nowhere).
void keep_in(const std::filesystem::path& file);

// What a report begins with, after the build's line: said in the log at the
// start, which is gone with the console. A later one takes the earlier's place.
enum class Fact { Computer, Card, Settings, Count };
void fact(Fact which, std::string_view line);

// ---- From a fault handler too: no locks, no allocation.
// A new report, over the file's earlier one. Nothing once the game is closing
// (fatal.hpp's g_leaving), as nothing is lost then; and a second thread's
// crash goes on in the first one's.
void begin();
void add(std::string_view text);

// ---- A freeze: the file is there while the game stands still, and stays if it
// is ended by force. Not over a crash's. (iPadOS, which has no `file`: a word
// through fatal.hpp's keep_stop, taken back as the freeze ends.)
void begin_freeze();
void end_freeze();  // it draws again, or ends in order

// ---- A stop the player is told of at once, in a box: its whole report into
// `to`, over an earlier one there, and nothing for the next start to say (nor
// of a freeze while the box is read). False where it can't be written, or
// another end is being reported, or the game is closing.
bool stopped(const std::filesystem::path& to, std::string_view report);

// ---- The next start.
// The report left in `file` moved to `to`, over an earlier one there: when it
// was made, in seconds since 1970. Nothing if there is none, or if it can't be
// moved (a folder that can't be written to: it would be said at every start).
std::optional<int64_t> take(const std::filesystem::path& file, const std::filesystem::path& to);

}  // namespace qilin::host::kept_report
