#include <array>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <source_location>
#include <stdexcept>
#include <string>
#include <thread>
#include "disc_image.hpp"
#include "extras.hpp"
#include "kit.hpp"
#include "platform.hpp"
#include "process.hpp"
#include "tidy.hpp"
#include "update.hpp"

using namespace qilin::launcher;
namespace fs = std::filesystem;
int main(int argc, char** argv) {
#if defined(_WIN32)
    if (argc == 2 && std::string_view(argv[1]) == "--write-both") {
        std::cout << "stdout" << std::endl;
        std::cerr << "stderr" << std::endl;
        return 0;
    }
#endif
    // Its folder, which is removed first and last: a new one here, or the one
    // named, which must be called cleanup... and lie directly in the current
    // folder (by whatever path that is named: a link, another case).
    if (argc > 3) return 2;
    const auto root = argc > 1 ? fs::absolute(argv[1]).lexically_normal()
                               : fs::current_path() / ("cleanup-check-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    if (std::error_code other; !fs::equivalent(root.parent_path(), fs::current_path(), other) || !root.filename().string().starts_with("cleanup")) {
        std::cerr << "usage: qilin_launcher_cleanup_test [cleanup<name>], a folder to make and remove in the current one\n";
        return 2;
    }
    if (argc == 3) {
        if (std::string_view(argv[2]) != "--existing-junction") return 2;
        Kit kit; kit.top = root / "download"; kit.kit = kit.top / "kit"; kit.work = kit.top / "work";
        kit.user = root / "data"; kit.old_files = {"legacy/keep.txt"};
        const auto sentinel = root / "outside" / "keep.txt";
        if (!fs::is_regular_file(sentinel)) return 2;
        (void)tidy_folder(kit);
        return fs::is_regular_file(sentinel) ? 0 : 1;
    }
    std::error_code ec;
    fs::remove_all(root, ec);
    struct Cleanup { fs::path path; ~Cleanup() { std::error_code e; fs::remove_all(path, e); } } cleanup{root};
    Kit kit;
    kit.top = root / "download"; kit.kit = kit.top / "kit"; kit.work = kit.top / "work";
    kit.user = kit.top / "data"; kit.game = "test"; kit.exe = "Test.exe";
    fs::create_directories(kit.work); fs::create_directories(kit.kit);
    int failures = 0;
    const auto check = [&](bool ok, const char* message, std::source_location at = std::source_location::current()) {
        if (!ok) { ++failures; std::cerr << at.file_name() << ':' << at.line() << ": CHECK failed: " << message << '\n'; }
    };
    const auto write = [](const fs::path& p, const char* value) { std::ofstream(p) << value; };
    const auto sample = kit.top / "sample.txt";
    write(sample, "first\r\nsecond\r\nthird\r\n");
    try {
        check(tail(sample, 0).empty(), "zero-line tail should be empty");
        check(tail(sample, -1).empty(), "negative-line tail should be empty");
    } catch (const std::out_of_range&) {
        check(false, "a nonpositive line count threw an exception");
    }
    check(tail(sample, 2) == "second\nthird", "tail changed the requested lines");
    check(!read_file(sample, 3), "small metadata size limits are enforced");
    check(write_file(sample, std::string(512 * 1024, 'x') + "\n  detail\n  error \n").has_value(), "large log fixture");
    check(tail(sample, 2) == "  detail\n  error ", "log tail keeps meaningful whitespace and reads from the end");
    check(!read_file(kit.top), "a directory is not a readable text file");
    check(!sha256_file(kit.top), "a directory is not a hashable file");
#if defined(_WIN32)
    const auto output = kit.top / "combined.txt";
    Command child;
    child.exe = fs::path(argv[0]);
    child.out = output;
    child.err = output;
    child.build_tool = false;
    child.args = {"--write-both"};
    const auto ran = run(child);
    check(ran && *ran == 0, "child writing both streams failed");
    const auto combined = read_file(output);
    check(combined && *combined == "stdout\r\nstderr\r\n", "concurrent stream offsets overwrote output");
    child.args = {std::string("abc\0def", 7)};
    check(!run(child), "an embedded NUL truncated a child argument");
    check(read_file(output) == combined, "invalid child command truncated an existing log");
#endif
    const auto record = kit.top / "concurrent.txt";
    const auto legacy_temp = kit.top / "concurrent.txt.tmp";
    write(legacy_temp, "separate file");
    const std::string first(32768, 'a'), second(32768, 'b');
    std::atomic<unsigned> bad_writes{0};
    std::array<std::thread, 4> writers;
    for (std::size_t i = 0; i < writers.size(); ++i) {
        writers[i] = std::thread([&, i] {
            for (int attempt = 0; attempt < 4; ++attempt) {
                if (!write_file(record, i % 2 ? first : second)) ++bad_writes;
            }
        });
    }
    for (auto& writer : writers) writer.join();
    const auto published = read_file(record);
    check(bad_writes == 0 && published && (*published == first || *published == second),
          "concurrent writes should publish one complete record");
    check(read_file(legacy_temp).value_or("") == "separate file", "write clobbered an existing sibling file");

    // Package manifests are literal paths, with an optional BOM and CRLF.
    const auto manifest = kit.kit / "files.txt";
    const auto current = kit.kit / " shipped.txt";
    const auto obsolete = kit.kit / "obsolete.txt";
    write(kit.kit / "game.txt", "");
    const auto recompiler = from_utf8("qilin" + std::string(executable_suffix()));
    write(kit.kit / recompiler, "");
    const std::string entries = "\xEF\xBB\xBF" "kit/game.txt\r\nkit/files.txt\r\nkit/" +
                                show(recompiler) + "\r\nkit/ shipped.txt\r\n";
    write(current, "keep");
    write(obsolete, "remove");
    check(write_file(manifest, entries + "../outside.txt\n").has_value(), "invalid manifest fixture");
    (void)tidy_folder(kit);
    check(fs::exists(obsolete), "malformed manifest allowed partial cleanup");
    check(write_file(manifest, entries).has_value(), "manifest fixture");
    (void)tidy_folder(kit);
    check(fs::exists(current) && !fs::exists(obsolete), "cleanup changed a literal manifest path or ignored its BOM");
    fs::remove(manifest);

    // A blocked destination must not destroy the only remembered disc path.
    write(kit.user, "not a directory");
    write(kit.work / "disc.txt", "D:/disc.iso\ntrailing text\n");
    write(kit.top / "old.txt", "D:/disc.iso\n"); kit.old_input_files = {"old.txt"};
    const auto blocked = tidy_folder(kit);
#if defined(_WIN32)
    check(fs::exists(kit.work / "disc.txt"), "lost built-in remembered path after failed migration");
#endif
    check(fs::exists(kit.top / "old.txt"), "lost configured remembered path after failed migration");
    check(!blocked.problems.empty(), "failed migration was not reported");
    fs::remove(kit.user); fs::create_directories(kit.user);
    (void)tidy_folder(kit);
    const auto remembered = read_file(kit.disc_file());
    check(remembered && *remembered == "D:/disc.iso", "remembered path includes trailing lines");
    // An empty destination contains no remembered path; recover the old one.
    write(kit.disc_file(), ""); write(kit.top / "old.txt", "D:/recovered.iso");
    (void)tidy_folder(kit);
    const auto recovered = read_file(kit.disc_file());
    check(recovered && *recovered == "D:/recovered.iso", "empty destination discarded the legacy record");
    check(write_file(kit.disc_file(), "\xEF\xBB\xBF\r\n").has_value(), "BOM-only fixture");
    write(kit.top / "old.txt", "D:/from-bom.iso");
    (void)tidy_folder(kit);
    check(read_file(kit.disc_file()).value_or("") == "D:/from-bom.iso", "BOM-only destination discarded the legacy record");

    kit.old_input_files.clear();
    kit.old_files = {fs::relative(kit.disc_file(), kit.top).generic_string()};
    (void)tidy_folder(kit);
    check(fs::exists(kit.disc_file()), "legacy cleanup removed the current disc record");
    kit.old_files.clear();

    const auto shipped = kit.top / "shipped.txt";
    write(shipped, "current release");
    write(kit.kit / "game.txt", "");
    const auto tool = from_utf8("qilin" + std::string(executable_suffix()));
    write(kit.kit / tool, "");
    check(write_file(kit.kit / "files.txt", "kit/game.txt\nkit/files.txt\nkit/" + show(tool) + "\nshipped.txt\n").has_value(),
          "current release manifest fixture");
    kit.old_files = {"shipped.txt"};
    (void)tidy_folder(kit);
    check(fs::exists(shipped), "a legacy rule removed a file listed in the current release");
    kit.old_files.clear();
    fs::remove(kit.kit / "files.txt");
    kit.old_input_files = {"old.txt"};

#if defined(_WIN32)
    const auto deep_root = kit.top / "long legacy fixture";
    auto deep = deep_root;
    while (deep.native().size() < 280) deep /= "subdirectory of a download";
    fs::create_directories(long_path(deep));
    const auto old_deep = deep / "obsolete.txt";
    write(long_path(old_deep), "old");
    kit.old_files = {show(old_deep.lexically_relative(kit.top))};
    (void)tidy_folder(kit);
    check(!fs::exists(long_path(old_deep)), "cleanup missed an obsolete file on a long Windows path");
    fs::remove_all(long_path(deep_root));
    kit.old_files.clear();
#endif

    // A destination directory is not a valid remembered path.
    fs::remove(kit.disc_file()); fs::create_directory(kit.disc_file());
    write(kit.top / "old.txt", "D:/other.iso");
    (void)tidy_folder(kit);
    check(fs::exists(kit.top / "old.txt"), "directory mistaken for migrated record");
    fs::remove(kit.disc_file()); write(kit.disc_file(), "D:/disc.iso");
    kit.old_input_files = {fs::relative(kit.disc_file(), kit.top).generic_string()};
    (void)tidy_folder(kit);
    check(fs::exists(kit.disc_file()), "cleanup removed its current remembered path");
    // Configured cleanup never leaves the download, including parent links.
    fs::create_directories(root / "outside"); write(root / "outside" / "keep.txt", "keep");
    kit.old_input_files.clear(); kit.old_files = {"../outside/keep.txt"};
    (void)tidy_folder(kit);
    check(fs::exists(root / "outside" / "keep.txt"), "cleanup escaped download root");
    fs::create_directory_symlink(root / "outside", kit.top / "legacy", ec);
    if (!ec) {
        kit.old_files = {"legacy/keep.txt"};
        (void)tidy_folder(kit);
        check(fs::exists(root / "outside" / "keep.txt"), "cleanup followed a parent directory link");
    } else std::cout << "Directory-link case unavailable: " << ec.message() << '\n';

    // What updates left behind is removed at the next start: an earlier launcher's
    // kit.old, LICENSES.old, staged launcher and download folder, and this one's
    // download folders without a kept-file. A kept one stays.
    {
        kit.launcher = kit.top / from_utf8("Play Test" + std::string(executable_suffix()));
        write(kit.launcher, "launcher");
        const auto staging = [&](const char* name) {
            const fs::path p = root / (show(kit.top.filename()) + name);
            fs::create_directories(p / "previous-kit");
            write(p / "previous-kit" / "game.txt", "old");
            return p;
        };
        const fs::path stale = staging(".qilin-update-1-0"), legacy = staging(".qilin-update"), kept = staging(".qilin-update-2-0");
        write(kept / "KEPT.txt", "the only copy");
        const fs::path other = root / "other download.qilin-update-3-0";
        fs::create_directories(other);
        fs::create_directories(kit.top / "kit.old" / "lib");
        fs::create_directories(kit.top / "LICENSES.old");
        const fs::path staged_launcher = kit.top / from_utf8(show(kit.launcher.filename()) + ".qilin-new");
        write(staged_launcher, "new");
        clean_after_update(kit);
        const auto gone = [&] {
            return !fs::exists(stale) && !fs::exists(legacy) && !fs::exists(kit.top / "kit.old") && !fs::exists(kit.top / "LICENSES.old") &&
                   !fs::exists(staged_launcher);
        };
        for (int wait = 0; wait < 100 && !gone(); ++wait) std::this_thread::sleep_for(std::chrono::milliseconds(50));
        check(gone(), "an update's leftovers were not removed at start-up");
        check(fs::exists(kept / "previous-kit" / "game.txt") && fs::exists(other) && fs::exists(kit.launcher) && fs::exists(kit.kit),
              "start-up cleanup removed a kept download, another download's folder or the live files");
        fs::remove_all(kept, ec);
        fs::remove_all(other, ec);
    }
    // Freeing room and removing a game take the build and unpacked discs no
    // game uses, never saves, settings or a folder the launcher didn't make.
    {
        Kit game = kit;
        game.user = root / "game data";
        game.work = game.top / "built";
        game.title = "Test Game";
        game.input = InputKind::Either;
        game.input_inside = {"default.xbe"};
        game.input_extensions = {"iso"};
        game.extract_disc_images = true;
        const auto disc = [&](const char* name) {
            fs::create_directories(game.discs() / name / "disc");
            write(game.discs() / name / "disc" / "default.xbe", "xbe");
            write(game.discs() / (std::string(name) + ".source.txt"), "source");
            return game.discs() / name;
        };
        const fs::path used = disc("used"), unused = disc("unused"), mine = game.discs() / "my own folder";
        fs::create_directories(mine);
        fs::create_directories(game.cache());
        fs::create_directories(game.work);
        write(game.cache() / "a.o", "object");
        write(game.work / "game", "exe");
        write(game.user / "settings.ini", "mine");
        fs::create_directories(game.user / "saves");
        write(game.user / "saves" / "one.bin", "saved");
        check(remember_disc(game, used / "disc").has_value() && find_remembered_disc(game) == used / "disc", "the disc isn't remembered");
#if defined(_WIN32)
        {   // One with a file open stays whole and known, never half gone without its notes.
            write(unused / "a.bin", "a");
            const std::ifstream held(unused / "disc" / "default.xbe");
            check(!remove_unused_discs({game}).empty() && fs::exists(unused / "a.bin") && fs::exists(game.discs() / "unused.source.txt"),
                  "a disc with a file open was half removed");
        }
        fs::remove(unused / "a.bin");
#endif
        const Storage storage = measure_storage({game});
        check(storage.cache == 6 && storage.unused_discs == 3, "the disk use is wrong");
        check(remove_unused_discs({game}).empty() && fs::exists(used) && !fs::exists(unused) && fs::exists(mine), "the wrong unpacked discs went");
        const auto copy = back_up_saves(game, root);
        check(copy && fs::file_size(*copy) > 0 && copy->filename().string().starts_with("Test Game saves "), "the saves weren't copied");
        check(remove_build(game, {game}).empty() && !fs::exists(game.work) && !fs::exists(game.cache()) && !fs::exists(used), "the build stayed");
        check(read_file(game.user / "settings.ini") == std::string("mine") && fs::exists(game.user / "saves" / "one.bin") && fs::exists(mine),
              "removing the game touched the player's files");
        check(!read_remembered_disc(game), "the disc is still remembered");

        // A disc in use by another name for its folder isn't unused; nor is any while a game's record can't be read.
        {
            const fs::path linked = disc("linked"), other_name = root / "other name for discs";
            std::error_code link_error;
            fs::create_directory_symlink(game.discs(), other_name, link_error);
            if (!link_error) {
                check(remember_disc(game, other_name / "linked" / "disc").has_value() && remove_unused_discs({game}).empty() && fs::exists(linked),
                      "a disc in use by another name was removed as unused");
                fs::remove(other_name);
            }
            fs::remove(game.disc_file());
            fs::create_directory(game.disc_file());  // (can't be read, as a file an antivirus has open)
            check(remove_unused_discs({game}).empty() && fs::exists(linked), "a disc was removed though which one is in use isn't known");
            check(!remove_build(game, {game}).empty() && fs::exists(linked), "a build was removed though which disc is in use isn't known");
            fs::remove(game.disc_file());
            check(remove_unused_discs({game}).empty() && !fs::exists(linked), "the unused disc stayed");
        }
        // A file gone from an unpacked disc, or cut short, is noticed; a whole one, a changed longer file and a folder without the note aren't.
        {
            const fs::path held = root / "held disc";
            fs::create_directories(held / "bundles");
            write(held / "default.xbe", "xbe");
            write(held / "bundles" / "a.bdl", "12345");
            check(disc_damage(held).empty(), "a folder without a note is called damaged");
            check(write_file(root / "held disc.files.txt", "3\tdefault.xbe\n5\tbundles/a.bdl\n").has_value(), "the note can't be written");
            check(disc_damage(held).empty(), "a whole disc is called damaged");
            write(held / "bundles" / "a.bdl", "123456789");
            check(disc_damage(held).empty(), "a longer file is called damaged");
            write(held / "bundles" / "a.bdl", "12");
            check(disc_damage(held) == std::vector<std::string>{"bundles/a.bdl"}, "a file cut short isn't noticed");
            fs::remove(held / "bundles" / "a.bdl");
            check(disc_damage(held) == std::vector<std::string>{"bundles/a.bdl"}, "a missing file isn't noticed");
        }
        // The disc itself in the computer's drive, which shows a film.
        {
            const fs::path drive = root / "drive";
            fs::create_directories(drive / "VIDEO_TS");
            const auto film = prepare_input(game, drive);
            check(!film.ok && film.message.starts_with("A computer's drive can't read an Xbox disc"), "a disc in the drive isn't explained");
        }
        // The built game's program taken: only once it was built.
        {
            fs::create_directories(game.work);
            check(!game_taken(game), "a game never built was taken");
            write(game.work / "built-with.txt", "x");
            check(game_taken(game), "a program that is gone isn't noticed");
            write(game.game_exe(), "exe");
            check(!game_taken(game), "a program that is there is called gone");
            fs::remove(game.work / "built-with.txt");
            fs::remove(game.game_exe());
        }
#if !defined(__APPLE__)
        // An update cut off between the old kit's going and the new one's coming.
        {
            const fs::path top = root / "cut off", launcher = top / "Play Test";
            const fs::path kept = root / "cut off.qilin-update-7-0" / "previous-kit";
            fs::create_directories(top);
            fs::create_directories(kept);
            write(launcher, "launcher");
            write(kept / "game.txt", "old");
            check(restore_cut_off_update(launcher) && fs::exists(top / "kit" / "game.txt") && !fs::exists(kept), "the kit an update moved aside isn't put back");
            check(!restore_cut_off_update(launcher), "a kit that is there is replaced");
        }
#endif
        // The player's own disc in the work folder: nothing goes until it is moved.
        {
            const fs::path mine_there = game.work / "My Disc";
            fs::create_directories(mine_there);
            write(mine_there / "default.xbe", "xbe");
            fs::create_directories(game.cache());
            check(remember_disc(game, mine_there).has_value() && !remove_build(game, {game}).empty() && fs::exists(mine_there / "default.xbe") &&
                      fs::exists(game.cache()) && read_remembered_disc(game),
                  "removing the build took the player's own disc");
            fs::remove_all(game.work);
            check(remove_build(game, {game}).empty() && !read_remembered_disc(game), "a build whose disc is gone can't be removed");
        }

        // A disc unpacked beside its image goes with the game too; one that isn't the launcher's doesn't.
        const fs::path beside = root / "images" / "QilinRecomp discs", there = beside / "Test Game";
        fs::create_directories(there / "disc");
        write(there / "disc" / "default.xbe", "xbe");
        write(beside / "Test Game.source.txt", "source");
        check(remember_disc(game, there / "disc").has_value() && remove_build(game, {game}).empty() && !fs::exists(beside) && fs::exists(root / "images"),
              "the disc beside its image stayed");
        fs::create_directories(there / "disc");
        check(remember_disc(game, there / "disc").has_value() && remove_build(game, {game}).empty() && fs::exists(there / "disc"), "a folder of the player's went");

        // A disc beside the download, both moved.
        fs::create_directories(game.top / "My Disc");
        write(game.top / "My Disc" / "default.xbe", "xbe");
        check(remember_disc(game, game.top / "My Disc").has_value(), "the disc beside the download isn't remembered");
        Kit moved = game;
        moved.top = root / "moved";
        fs::create_directories(moved.top);
        fs::rename(game.top / "My Disc", moved.top / "My Disc");
        check(find_remembered_disc(moved) == moved.top / "My Disc", "a disc moved with the download isn't found");

        // The same inside the work folder, which goes with the build: not with the player's disc in it.
        {
            fs::create_directories(game.work / "Mine");
            write(game.work / "Mine" / "default.xbe", "xbe");
            check(remember_disc(game, game.work / "Mine").has_value(), "the disc in the work folder isn't remembered");
            Kit away = moved;
            away.work = moved.top / "built";
            fs::rename(game.work, away.work);
            check(!remove_build(away, {away}).empty() && fs::exists(away.work / "Mine" / "default.xbe"), "a disc moved with the download went with the build");
            fs::remove_all(away.work);
            check(remember_disc(game, moved.top / "My Disc").has_value(), "the disc isn't remembered");
        }

        // The folder around the game stands for it; an archive says to unpack it; two images ask which.
        check(prepare_input(moved, moved.top).input == moved.top / "My Disc", "the game one folder down isn't taken");
        write(moved.top / "disc.zip", "PK");
        const auto archive = prepare_input(moved, moved.top / "disc.zip");
        check(!archive.ok && archive.message.find("Unpack it first") != std::string::npos, "an archive isn't explained");
        const fs::path images = root / "images";
        fs::create_directories(images);
        write(images / "a.iso", "a");
        write(images / "b.iso", "b");
        const auto two = prepare_input(moved, images);
        check(!two.ok && two.message.find("a.iso, b.iso") != std::string::npos, "two images in a folder aren't said");

        // A split image is one disc: any part stands for the first, and a folder of its parts holds one image.
        write(images / "c.1.iso", "first");
        write(images / "c.2.iso", "second");
        check(first_part(images / "c.2.iso") == images / "c.1.iso" && first_part(images / "a.iso") == images / "a.iso" &&
                  first_part(images / "d.2.iso") == images / "d.2.iso",
              "a split image's first part isn't found");
        check(image_parts(images / "c.1.iso") == std::vector<fs::path>{images / "c.1.iso", images / "c.2.iso"} && image_parts(images / "a.iso").size() == 1,
              "a split image's parts aren't found");
        fs::remove(images / "a.iso");
        const auto one_and_split = prepare_input(moved, images);
        check(!one_and_split.ok && one_and_split.message.starts_with("There are 2 disc images") && one_and_split.message.find("b.iso, c.1.iso") != std::string::npos,
              "a split image counts as two");

        // How long a build took: only a time that can be one.
        check(!last_build_time(game), "a build time from nowhere");
        write(game.user / "launcher-build-time.txt", "372\n");
        check(last_build_time(game) == 372, "the build time isn't read");
        write(game.user / "launcher-build-time.txt", "soon");
        check(!last_build_time(game), "a damaged build time is believed");

        // The folder and its room.
        check(folder_note(game).empty(), "a good folder is warned about");
        Kit clouded = game;
        clouded.top = root / "Dropbox (Work)" / "game";
        clouded.work = clouded.top / "work";
        check(folder_note(clouded).find("Dropbox") != std::string::npos, "a folder a cloud service keeps isn't noticed");
        Kit small = game;
        small.build_space_mb = 1;
        check(room_note(small).empty(), "there isn't room for a build of a megabyte");
        Kit huge = game;
        huge.build_space_mb = std::uint64_t{1} << 40;
        fs::create_directories(huge.work);
        check(room_note(huge).starts_with("Building the game needs about "), "no room isn't said");
        const auto copy_name = saves_copy_path(game, root, ".zip");
        write(copy_name, "taken");
        check(!copy_name.empty() && saves_copy_path(game, root, ".zip") != copy_name, "a copy of the saves would go over another");

        // Settings come back as they were saved.
        LauncherSettings settings;
        settings.text_percent = 150;
        settings.high_contrast = true;
        settings.look_for_updates = true;
        settings.read_aloud = true;
        settings.skip_update = "1.2.3";
        settings.run_options["test"] = "--mute --name=\"a = b\"";
        settings.language = "fr";
        check(save_settings(game, settings).has_value(), "the window's settings aren't saved");
        const LauncherSettings back = load_settings(game);
        check(back.text_percent == 150 && back.high_contrast && !back.start_game && back.look_for_updates && back.read_aloud && back.language == "fr" && back.skip_update == "1.2.3" &&
                  back.run_options == settings.run_options,
              "the window's settings didn't come back");

        write(kit.kit / "files.txt", "kit/files.txt\nkit/gone.dll\nLICENSES/x.txt\n");
        check(missing_files(kit) == std::vector<std::string>{"kit/gone.dll"}, "a missing file of the download isn't noticed");
    }
#if defined(_WIN32)
    // A launcher started by a \\?\ path works with plain paths (RidgeRacer7 #13).
    check(plain_path(L"\\\\?\\C:\\Games\\kit") == fs::path(L"C:\\Games\\kit"), "plain_path kept a drive path's prefix");
    check(plain_path(L"\\\\?\\UNC\\server\\share\\kit") == fs::path(L"\\\\server\\share\\kit"), "plain_path kept a UNC prefix");
    check(plain_path(L"\\\\?\\Volume{1}\\kit") == fs::path(L"\\\\?\\Volume{1}\\kit"), "plain_path changed a volume path");
    check(plain_path(L"C:\\Games") == fs::path(L"C:\\Games"), "plain_path changed a plain path");
#endif
    std::cerr << (failures ? std::to_string(failures) + " check(s) failed\n" : std::string("all tests passed\n"));
    return failures ? 1 : 0;
}
