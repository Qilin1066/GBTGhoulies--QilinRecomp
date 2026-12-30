// The saves as a whole (saves.hpp): packed and read back, only the game's
// own names taken, damage noticed, put in place or not at all, the backups
// kept and dropped, and a save cut off as it was written mended.
#include "../../tests/temp_folder.hpp"
#include "saves.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <string>
#include <system_error>
#include <thread>
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include "file_store.hpp"
#include "path.hpp"

namespace {
int failures = 0;
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #x); ++failures; } } while (0)

namespace fs = std::filesystem;
using namespace qilin::platform;

void write(const fs::path& p, const std::string& bytes) {
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    CHECK(atomic_write(p, bytes));
}
std::string read(const fs::path& p) {
    std::string bytes;
    return read_file(p, bytes) ? bytes : "(none)";
}
// `then` while `file` can't be read. False where that can't be had (root reads everything).
template <class Then>
bool while_unreadable(const fs::path& file, Then then) {
#if defined(_WIN32)
    const HANDLE hold = CreateFileW(file.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    CHECK(hold != INVALID_HANDLE_VALUE);
    then();
    CloseHandle(hold);
    return true;
#else
    std::string bytes;
    fs::permissions(file, fs::perms::none);
    const bool unreadable = !read_file(file, bytes);
    if (unreadable) then();
    fs::permissions(file, fs::perms::owner_read | fs::perms::owner_write);
    return unreadable;
#endif
}
std::string utf8(const fs::path& p) { return qilin::utf8_path(p); }
std::string utf16(std::u16string_view text) {
    std::string out = "\xFF\xFE";
    for (const char16_t ch : text) out += char(ch & 0xFF), out += char(ch >> 8);
    return out;
}
}  // namespace

int main() {
    std::error_code ec;
    const fs::path root = qilin::test::temp_place("qilin-saves-tests");
    fs::remove_all(root, ec);
    const fs::path data = root / "data", disk = data / "partition1", title = disk / "UDATA" / "4d530053", save = title / "0000006D0065";
    const std::string progress(1024, 'p');
    write(title / "TitleMeta.xbx", "title");
    write(save / "SaveMeta.xbx", utf16(u"Name=Zo\u00EB\r\nX=1\r\n"));
    write(save / "progress.xsv", progress);
    write(disk / "UDATA" / "4d530001" / "0000" / "other.xsv", "another game's");
    std::string why;
    std::vector<saves::File> files;
    CHECK(saves::collect(disk, files, &why) && files.size() == 3);
    {
        const auto listed = saves::list(files);
        CHECK(listed.size() == 1 && listed[0].folder == "0000006D0065" && listed[0].name == "Zo\xC3\xAB" && listed[0].trouble.empty() && listed[0].time > 0);
    }
    // Packed and back: every name and byte; the times to a .zip's two seconds.
    const std::string archive = saves::pack(files);
    {
        const auto back = saves::unpack(archive, &why);
        CHECK(back && back->size() == files.size());
        for (size_t k = 0; back && k < files.size(); ++k) {
            CHECK((*back)[k].name == files[k].name && (*back)[k].bytes == files[k].bytes);
            CHECK((*back)[k].time <= files[k].time && files[k].time - (*back)[k].time < 2);
        }
    }
    // A file's time is the same whenever it is looked at, and the same again once put back (it was a second off by turns).
    {
        bool same = true;
        for (const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(1100); std::chrono::steady_clock::now() < until;) {
            std::vector<saves::File> again;
            same = same && saves::collect(disk, again, &why) && again.size() == files.size() && saves::restore(root / "again", files, &why);
            std::vector<saves::File> restored;
            same = same && saves::collect(root / "again", restored, &why) && restored.size() == files.size();
            for (size_t k = 0; same && k < files.size(); ++k) same = again[k].time == files[k].time && restored[k].time == files[k].time;
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        CHECK(same);
    }
    // Damage anywhere is refused, never read as saves or past the end.
    {
        std::string bad = archive;
        bad[archive.find(progress) + 100] ^= 1;
        CHECK(!saves::unpack(bad, &why) && why.contains("checksum"));
        for (size_t n = 0; n < archive.size(); n += 7) CHECK(!saves::unpack(std::string_view(archive).substr(0, n), &why));
        for (size_t k = archive.rfind("PK\1\2"); k < archive.size(); ++k) {  // (any answer, without a fault)
            bad = archive;
            bad[k] = '\xFF';
            (void)saves::unpack(bad, &why);
        }
        bad = archive;
        for (size_t at = 0; (at = bad.find("PK\1\2", at)) != std::string::npos; ++at) bad[at + 10] = 8;
        CHECK(!saves::unpack(bad, &why) && why.contains("compressed"));
    }
    // Only the game's own files, whatever folders are above them, and no name that leads elsewhere.
    {
        std::vector<saves::File> odd = files;
        for (saves::File& f : odd) f.name = "My saves/partition1/" + f.name;
        for (const char* name : {"UDATA/4d530053/../../../evil", "UDATA/4d530053/a/..\\..\\evil", "UDATA/4d530053/C:evil", "UDATA/4d530001/x/y", "evil",
                                 "UDATA/4d530053/a/con.txt"})
            odd.push_back({name, "evil", 0});
        const auto back = saves::unpack(saves::pack(odd), &why);
        CHECK(back && back->size() == files.size());
        CHECK(!saves::unpack(saves::pack({{"readme.txt", "x", 0}}), &why) && why.contains("no saves"));
    }
    // Another data folder, its partition1 or one of its folders is read as well as a file.
    write(root / "copy.zip", archive);
    for (const fs::path& from : {data, disk, disk / "UDATA", title, root / "copy.zip"}) {
        const auto read_back = saves::open(from, &why);
        CHECK(read_back && read_back->size() == 3);
    }
    CHECK(!saves::open(root, &why) && !saves::open(root / "missing", &why));
    // Put in place over a changed save; one made since stays.
    write(save / "progress.xsv", "changed");
    write(title / "00000000FFFF" / "progress.xsv", "later");
    CHECK(saves::restore(disk, files, &why));
    CHECK(read(save / "progress.xsv") == progress && read(title / "00000000FFFF" / "progress.xsv") == "later");
    // All or none: a file that can't be written (a folder has its name) leaves the others as they were.
    write(save / "SaveMeta.xbx", "mine");
    fs::remove(save / "progress.xsv", ec);
    fs::create_directories(save / "progress.xsv" / "in the way", ec);
    CHECK(!saves::restore(disk, files, &why) && read(save / "SaveMeta.xbx") == "mine");
    {   // Nor is a folder made for a save before it left behind, empty.
        std::vector<saves::File> two(1, files[0]);
        const std::string under = two[0].name.substr(0, two[0].name.find('/', two[0].name.find('/') + 1));  // UDATA/<title>
        two[0].name = under + "/0000AAAA0000/deeper/progress.xsv";
        for (const saves::File& f : files)
            if (f.name.ends_with("progress.xsv")) two.push_back(f);
        CHECK(two.size() > 1 && !saves::restore(disk, two, &why) && !fs::exists(title / "0000AAAA0000") && fs::exists(title / "00000000FFFF"));
    }
    fs::remove_all(save / "progress.xsv", ec);
    CHECK(saves::restore(disk, files, &why));

    // Backups: one for each change, none for the same saves again, the oldest gone past the number kept.
    const fs::path folder = saves::backup_folder(data, "");
    CHECK(folder == data / "save-backups" && saves::backup_folder(data, "elsewhere") == data / "elsewhere" &&
          saves::backup_folder(data, qilin::utf8_path(root / "cloud")) == root / "cloud");
    CHECK(saves::backup_folder(data, '"' + qilin::utf8_path(root / "cloud") + '"') == root / "cloud");  // ("Copy as path")
    fs::path made;
    CHECK(saves::back_up(folder, {}, 3, &made, &why) && made.empty());  // no saves: no empty backup pushing a real one out
    for (int k = 0; k < 5; ++k) {
        files.back().bytes = "state " + std::to_string(k);
        CHECK(saves::back_up(folder, files, 3, &made, &why) && !made.empty());
        CHECK(saves::back_up(folder, files, 3, &made, &why) && made.empty());
    }
    write(folder / "ghoulies-saves-my own copy of them.zip", "not ours");
    const auto kept = saves::backups(folder);
    CHECK(kept.size() == 3);
    if (!kept.empty()) {
        const auto newest = saves::open(kept[0].file, &why);
        CHECK(newest && newest->back().bytes == "state 4" && kept[0].when.size() == 16);
        // The menu's choice for the next start, and taken back.
        CHECK(!saves::restore_asked(data) && saves::ask_restore(data, kept[0].file));
        CHECK(saves::restore_asked(data) == kept[0].file);
        saves::cancel_restore(data);
        CHECK(!saves::restore_asked(data));
    }
    // A crowded evening goes before the days before it, and the backup being put back never goes.
    {
        const fs::path crowd = root / "crowd";
        const auto name = [](int day, int hour) {
            char text[48];
            std::snprintf(text, sizeof text, "ghoulies-saves-202001%02d-%02d0000.zip", day, hour);
            return std::string(text);
        };
        for (int day = 1; day <= 4; ++day) write(crowd / name(day, 20), archive);
        for (int hour = 10; hour < 19; ++hour) write(crowd / name(5, hour), archive);
        files.back().bytes = "newest";
        CHECK(saves::back_up(crowd, files, 13, &made, &why) && !made.empty() && saves::backups(crowd).size() == 13);
        CHECK(fs::exists(crowd / name(1, 20)) && !fs::exists(crowd / name(5, 10)) && fs::exists(crowd / name(5, 11)));  // the evening's first one went
        files.back().bytes = "newer still";
        CHECK(saves::back_up(crowd, files, 3, &made, &why, crowd / name(1, 20)) && fs::exists(crowd / name(1, 20)) && saves::backups(crowd).size() == 3);
    }
    // One the player renamed or copied to keep it is listed, but is neither deleted nor counted.
    {
        const fs::path named = root / "named";
        const char* const theirs[] = {"ghoulies-saves-20200101-200000 before the boss.zip", "ghoulies-saves-20200101-200000 - Copy.zip", "ghoulies-saves-20200101-200000_02 (1).zip"};
        for (const char* name : theirs) write(named / name, archive);
        for (const char* name : {"ghoulies-saves-20200102-200000.zip", "ghoulies-saves-20200102-200000_02.zip", "ghoulies-saves-20200103-200000.zip"}) write(named / name, archive);
        files.back().bytes = "after the boss";
        CHECK(saves::back_up(named, files, 2, &made, &why) && !made.empty() && saves::backups(named).size() == 5);
        for (const char* name : theirs) CHECK(fs::exists(named / name));
        CHECK(fs::exists(named / "ghoulies-saves-20200103-200000.zip") && !fs::exists(named / "ghoulies-saves-20200102-200000_02.zip"));
    }
    // One made while the clock was ahead is the first by name from then on: the same saves still aren't kept twice.
    {
        const fs::path ahead = root / "ahead";
        write(ahead / "ghoulies-saves-29990101-120000.zip", archive);
        files.back().bytes = "after the clock was set back";
        CHECK(saves::back_up(ahead, files, 5, &made, &why) && !made.empty());
        CHECK(saves::back_up(ahead, files, 5, &made, &why) && made.empty() && saves::backups(ahead).size() == 2);
    }
    // The clock set back after several backups: a new one is the first in the list, under its own date, and stays;
    // an older one with the same saves as now doesn't stand in for it.
    {
        const fs::path back = root / "back";
        for (const char* day : {"01", "02", "03"}) {
            const fs::path file = back / ("ghoulies-saves-299901" + std::string(day) + "-235959.zip");
            write(file, archive);
        }
        files.back().bytes = "newest by a clock set back";
        CHECK(saves::back_up(back, files, 3, &made, &why) && made.filename() == "ghoulies-saves-29990104-000000.zip");
        const auto clocked = saves::backups(back);
        CHECK(clocked.size() == 3 && clocked.front().file == made && !clocked.front().when.starts_with("2999"));
        CHECK(!fs::exists(back / "ghoulies-saves-29990101-235959.zip"));
        write(back / "ghoulies-saves-20200101-120000.zip", read(made));
        files.back().bytes = "and another";
        CHECK(saves::back_up(back, files, 5, &made, &why) && !made.empty());
        files.back().bytes = "newest by a clock set back";
        CHECK(saves::back_up(back, files, 5, &made, &why) && !made.empty() && saves::backups(back).front().file == made);
    }
    // A restore begun and not ended is done again at the next start, and not a third time.
    CHECK(saves::ask_restore(data, folder / "one.zip"));
    CHECK(saves::begin_restore(data) == folder / "one.zip" && !saves::restore_asked(data));
    CHECK(saves::begin_restore(data) == folder / "one.zip" && !saves::begin_restore(data));
    CHECK(saves::ask_restore(data, folder / "one.zip") && saves::begin_restore(data));
    saves::end_restore(data);
    CHECK(!saves::begin_restore(data));
    // What a stopped write leaves among the saves isn't a save: not backed up, and removed.
    CHECK(saves::collect(disk, files, &why));
    {
        const size_t before = files.size();
        write(save / ".qilin.tmp.write.123.4", "half a sa");
        write(folder / ".qilin.tmp.write.123.5", "another computer's, now");
        CHECK(saves::collect(disk, files, &why) && files.size() == before);
        CHECK(saves::remove_unfinished(data, folder) == 1 && !fs::exists(save / ".qilin.tmp.write.123.4") && fs::exists(folder / ".qilin.tmp.write.123.5"));
    }
    // A save cut off: empty, with its history: the newest state that isn't empty; without one, left alone.
    write(save / "progress.xsv", "");
    write(title / "00000000FFFF" / "progress.xsv", "");
    write(data / "save-history" / "partition1" / "UDATA" / "4d530053" / "0000006D0065" / "progress.xsv" / "1.bin", "");
    write(data / "save-history" / "partition1" / "UDATA" / "4d530053" / "0000006D0065" / "progress.xsv" / "2.bin", "before");
    CHECK(saves::mend_cut_off(data).size() == 1 && read(save / "progress.xsv") == "before");
    CHECK(read(title / "00000000FFFF" / "progress.xsv").empty() && saves::mend_cut_off(data).empty());
    // After a power cut: the right size, all zeros. A file of the game's own that may be so is left.
    write(save / "progress.xsv", std::string(1024, '\0'));
    write(save / "other.bin", std::string(16, '\0'));
    write(data / "save-history" / "partition1" / "UDATA" / "4d530053" / "0000006D0065" / "other.bin" / "1.bin", "old");
    CHECK(saves::mend_cut_off(data).size() == 1 && read(save / "progress.xsv") == "before" && read(save / "other.bin") == std::string(16, '\0'));
    // The newest one still on its way into the history as the run was stopped.
    write(save / "progress.xsv", "");
    write(data / "save-history" / "partition1" / "UDATA" / "4d530053" / "0000006D0065" / "progress.xsv" / ".history-5-0" / "incoming.bin", "newest");
    CHECK(saves::mend_cut_off(data).size() == 1 && read(save / "progress.xsv") == "newest");
    // With the note of a change under way, as the last run left it.
    {
        const fs::path file = save / "progress.xsv", history = data / "save-history" / "partition1" / "UDATA" / "4d530053" / "0000006D0065" / "progress.xsv";
        const fs::path note = history / ".changing";
        const std::string before(1024, 'b'), after = std::string(600, 'n') + std::string(300, 'e');  // (shorter than before, and whole)
        const auto left = [&](const std::string& now, const std::string& noted, bool written) {
            write(file, now);
            CHECK(saves::note_change(history, noted, written) && fs::exists(note));
        };
        const auto mended = [&](const std::string& to) { return saves::mend_cut_off(data).size() == 1 && read(file) == to && !fs::exists(note); };
        const auto left_alone = [&](const std::string& as) { return saves::mend_cut_off(data).empty() && read(file) == as && !fs::exists(note); };
        // Being written: cut in its middle, at its start, and with its size but none of its bytes.
        left(after.substr(0, 512), before, false);
        CHECK(mended(before) && read(history / "cut-off.bin") == after.substr(0, 512));
        left("", before, false);
        CHECK(mended(before));
        left(std::string(1024, '\0'), before, false);
        CHECK(mended(before));
        // All of it written, or nothing yet.
        left(std::string(1024, 'n'), before, false);
        CHECK(left_alone(std::string(1024, 'n')));
        left(before, before, false);
        CHECK(left_alone(before));
        // Closed by the game, shorter than the one before: whole, so it stays.
        left(after, after, true);
        CHECK(left_alone(after));
        // Closed, and the power cut before the disk had it: the new one is back, from any part of it.
        for (const std::string& part : {after.substr(0, 512), std::string(), std::string(900, '\0'), after.substr(0, 512) + std::string(388, '\0')}) {
            left(part, after, true);
            CHECK(mended(after));
        }
        // Another save there by now (the one before, or put there by hand): not touched.
        for (const std::string& other : {before, std::string("another")}) {
            left(other, after, true);
            CHECK(left_alone(other));
        }
        // The note, then the save, can't be read just now: all stays for the next start.
        left(after.substr(0, 512), before, false);
        const auto nothing_done = [&] { CHECK(saves::mend_cut_off(data).empty()); };
        (void)while_unreadable(note, nothing_done);
        CHECK(fs::exists(note) && read(file) == after.substr(0, 512));
        (void)while_unreadable(file, nothing_done);
        CHECK(fs::exists(note) && mended(before));
        // A damaged note: nothing is put back from it.
        left(after.substr(0, 512), before, false);
        std::string damaged = read(note);
        damaged.back() = 'x';
        write(note, damaged);
        CHECK(left_alone(after.substr(0, 512)));
        // Deleted since: not brought back. What a stop left of a note goes.
        left("", before, false);
        fs::remove(file, ec);
        write(history / ".qilin.tmp.write.123.6", "half a no");
        CHECK(saves::mend_cut_off(data).empty() && !fs::exists(file) && !fs::exists(note) && !fs::exists(history / ".qilin.tmp.write.123.6"));
        write(file, before);
    }
    // In a folder so long that the saves' files pass Windows' 260 characters: put in place, read and mended.
    {
        const fs::path deep = root / std::string(90, 'a') / std::string(90, 'b'), there = deep / "partition1";
        const std::string name = "UDATA/4d530053/0000006D0065/progress.xsv";
        fs::create_directories(qilin::long_folder(fs::absolute(there)), ec);
        CHECK(!ec && saves::restore(there, {{name, "whole", 0}}, &why) && saves::collect(there, files, &why) && files.size() == 1 && files[0].bytes == "whole");
        const fs::path history = qilin::long_folder(fs::absolute(deep)) / "save-history" / "partition1" / "UDATA" / "4d530053" / "0000006D0065" / "progress.xsv";
        fs::create_directories(history, ec);
        CHECK(saves::note_change(history, "the whole one", false) && saves::noted_before(history) == "the whole one");
        CHECK(saves::mend_cut_off(deep).size() == 1 && saves::collect(there, files, &why) && files.size() == 1 && files[0].bytes == "the whole one");
        // The backups too, in the data folder and in a folder the player chose, by the names they were given.
        const auto shown = [](const fs::path& p) { return utf8(p).find("\\\\?\\") == std::string::npos; };
        for (const std::string& setting : {std::string(), utf8(deep) + "/my copies"}) {
            const fs::path to = saves::backup_folder(deep, setting), real = qilin::long_folder(fs::absolute(to));
            for (const char* state : {"one", "two", "three", "four"}) {
                files[0].bytes = state;
                CHECK(saves::back_up(to, files, 3, &made, &why) && made.parent_path() == to && shown(made));
            }
            CHECK(saves::back_up(to, files, 3, &made, &why) && made.empty());  // (the newest has these)
            const auto there_now = saves::backups(to);
            CHECK(there_now.size() == 3 && there_now.front().file.parent_path() == to && shown(there_now.front().file));
            if (there_now.size() != 3) continue;
            const auto oldest = saves::open(there_now.back().file, &why);
            CHECK(oldest && oldest->size() == 1 && oldest->front().bytes == "two");
            CHECK(saves::ask_restore(deep, there_now.back().file) && saves::restore_asked(deep) == there_now.back().file);
            CHECK(saves::begin_restore(deep) == there_now.back().file && saves::restore(there, *oldest, &why));
            saves::end_restore(deep);
            CHECK(!saves::begin_restore(deep));
            const auto folder_of = saves::open(deep, &why);
            CHECK(folder_of && folder_of->front().bytes == "two");
            const fs::path stale = real / ".qilin.tmp.write.123.7";
            write(stale, "half");
            fs::last_write_time(stale, fs::file_time_type::clock::now() - std::chrono::hours(48), ec);
            CHECK(!ec && saves::remove_unfinished(deep, to) == 1 && !fs::exists(stale));
        }
        fs::remove_all(qilin::long_folder(fs::absolute(deep)).parent_path(), ec);
    }
    CHECK(saves::collect(disk, files, &why));
    CHECK(std::ranges::count_if(saves::list(files), [](const saves::Save& s) { return !s.trouble.empty(); }) == 1);
    fs::remove_all(root, ec);
    return failures ? 1 : 0;
}
