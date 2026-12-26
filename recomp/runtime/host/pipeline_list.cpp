// A developer's tool: the list of the game's pipelines that comes with the
// runtime (ready_pipelines.inc), gathered from what runs have drawn with.
//
//   qilin_pipeline_list DISC OUT INPUT...
//
// DISC: the extracted disc's folder. INPUT: a run's pipeline_library.bin, a
// folder to look for them in, or an earlier list (OUT itself, to add to it).
// OUT holds no more than ready_pipelines.hpp says: hashes, and the renderer's
// own state. The same inputs in any order give the same file. Which of the
// scenes' files a player's first start looks in is chosen here: as few bytes
// as hold every part that can be found. docs/graphics.md says how to gather.
//
//   qilin_pipeline_list --order DISC LIST LIBRARY...
//
// LIST again, with only the order changed in which its files are looked in:
// first those with what the LIBRARYs (of runs of the game's beginning, whose
// pipelines are in the order first drawn with) want, the soonest first; the
// others after them as they were.
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "file_store.hpp"
#include "inflate.hpp"
#include "path.hpp"
#include "ready_pipelines.hpp"

namespace fs = std::filesystem;
using namespace qilin;
using namespace qilin::host;

namespace {

std::string read_whole(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// A list out of the C++ it is kept as: each line in quotes, with a comma.
std::string unquoted(std::string_view text) {
    if (!text.contains('"')) return std::string(text);
    std::string out;
    while (!text.empty()) {
        std::string_view line = text.substr(0, text.find('\n'));
        text.remove_prefix(std::min(text.size(), line.size() + 1));
        const size_t from = line.find('"'), to = line.rfind('"');
        if (line.starts_with("//") || from == to) continue;
        out += line.substr(from + 1, to - from - 1);
        out += '\n';
    }
    return out;
}

int write_inc(const fs::path& out, const ready::List& list) {
    const std::string text = ready::write_list(list);
    std::string inc =
        "// The game's pipelines, as hashes and the renderer's state (ready_pipelines.hpp).\n"
        "// Made by qilin_pipeline_list; docs/graphics.md says how. Not to be edited.\n";
    for (std::string_view rest = text; !rest.empty();) {
        const std::string_view line = rest.substr(0, rest.find('\n'));
        rest.remove_prefix(line.size() + 1);
        inc += '"', inc += line, inc += "\",\n";
    }
    if (platform::atomic_write(out, inc)) return 0;
    std::fprintf(stderr, "%s can't be written\n", utf8_path(out).c_str());
    return 1;
}

std::span<const uint8_t> bytes_of(const std::string& s) { return std::span(reinterpret_cast<const uint8_t*>(s.data()), s.size()); }

int order(int argc, char** argv) {
    const fs::path disc = native_path(argv[2]), out = native_path(argv[3]);
    std::string why;
    auto list = ready::read_list(unquoted(read_whole(out)), &why);
    if (!list) {
        std::fprintf(stderr, "%s: %s\n", argv[3], why.c_str());
        return 1;
    }
    std::vector<uint64_t> soonest;  // the parts, as they are wanted
    for (int k = 4; k < argc; ++k)
        for (const gfx::PipelineRecipe& r : gfx::read_recipes(read_whole(native_path(argv[k]))).recipes) {
            const ready::Wanted w = ready::describe(r);
            soonest.push_back(w.program), soonest.push_back(w.combiners);
        }
    ready::Finder first(*list);
    const std::string xbe = read_whole(existing_any_case(disc / "default.xbe"));
    if (xbe.empty() || soonest.empty()) {
        std::fprintf(stderr, "no executable on the disc, or no pipelines in the libraries\n");
        return 1;
    }
    first.look_in(bytes_of(xbe), true);
    const auto from_xbe = first.news();
    std::set<uint64_t> known(from_xbe.begin(), from_xbe.end());
    struct Held {
        uintmax_t bytes = 0;
        std::string shown;
        std::set<uint64_t> holds;
    };
    std::map<uint64_t, Held> files;
    const fs::path root = existing_any_case(disc / "bundles");
    std::error_code ec;
    std::vector<uint8_t> unpacked;
    for (fs::recursive_directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
        const std::string shown = utf8_path(it->path().lexically_relative(root));
        const uint64_t name = ready::file_hash(shown);
        if (!std::ranges::contains(list->files, name)) continue;
        const std::string data = read_whole(it->path());
        if (data.size() <= 0x28 || !Inflater().run(bytes_of(data).subspan(0x28), unpacked, size_t(64) << 20)) continue;
        ready::Finder finder = first;
        finder.look_in(unpacked, false);
        const auto news = finder.news();
        files[name] = {data.size(), shown, {news.begin(), news.end()}};
    }
    std::vector<uint64_t> ordered;
    const auto take = [&](uint64_t name) {
        const Held& f = files[name];
        known.insert(f.holds.begin(), f.holds.end());
        ordered.push_back(name);
        std::printf("looks in %s (%.1f MB)\n", f.shown.c_str(), double(f.bytes) / 1e6);
    };
    for (const uint64_t part : soonest) {
        if (known.contains(part)) continue;
        const std::pair<const uint64_t, Held>* best = nullptr;  // the smallest that has it
        for (const auto& f : files)
            if (f.second.holds.contains(part) && (!best || f.second.bytes < best->second.bytes)) best = &f;
        if (best) take(best->first);
    }
    std::printf("the beginning is in the %zu so far\n", ordered.size());
    for (const uint64_t name : list->files)
        if (!std::ranges::contains(ordered, name)) take(name);
    list->files = std::move(ordered);
    return write_inc(out, *list);
}

struct File {
    uint64_t name = 0;
    uintmax_t bytes = 0;
    std::string shown;
    std::set<uint64_t> holds;
};

}  // namespace

int main(int argc, char** argv) {
    if (argc > 4 && std::string_view(argv[1]) == "--order") return order(argc, argv);
    if (argc < 4) {
        std::fprintf(stderr, "usage: qilin_pipeline_list DISC OUT INPUT...\n       qilin_pipeline_list --order DISC LIST LIBRARY...\n");
        return 2;
    }
    const fs::path disc = native_path(argv[1]), out = native_path(argv[2]);
    ready::List list;
    std::map<uint64_t, uint32_t> runs;  // how many of them drew with each part
    for (int k = 3; k < argc; ++k) {
        std::vector<fs::path> files;
        const fs::path given = native_path(argv[k]);
        std::error_code ec;
        if (fs::is_directory(given, ec)) {
            for (fs::recursive_directory_iterator it(given, ec), end; !ec && it != end; it.increment(ec))
                if (it->path().filename() == "pipeline_library.bin") files.push_back(it->path());
        } else {
            files.push_back(given);
        }
        for (const fs::path& f : files) {
            const std::string data = read_whole(f);
            if (f.extension() == ".bin") {
                const gfx::RecipesRead read = gfx::read_recipes(data);
                if (read.recipes.empty()) std::fprintf(stderr, "%s: no pipelines in it, left out\n", utf8_path(f).c_str());
                std::set<uint64_t> parts;
                for (const gfx::PipelineRecipe& r : read.recipes) {
                    const ready::Wanted& w = list.wanted.emplace_back(ready::describe(r));
                    parts.insert(w.program), parts.insert(w.combiners);
                }
                for (const uint64_t h : parts) ++runs[h];
                continue;
            }
            std::string why;
            const auto earlier = ready::read_list(unquoted(data), &why);
            if (!earlier) {
                std::fprintf(stderr, "%s: %s\n", utf8_path(f).c_str(), why.c_str());
                return 1;
            }
            list.wanted.insert(list.wanted.end(), earlier->wanted.begin(), earlier->wanted.end());
        }
    }
    std::ranges::sort(list.wanted);
    list.wanted.erase(std::ranges::unique(list.wanted).begin(), list.wanted.end());

    const std::string xbe = read_whole(existing_any_case(disc / "default.xbe"));
    const fs::path root = existing_any_case(disc / "bundles");
    std::vector<fs::path> paths;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec))
        if (it->path().extension() == ".bnl") paths.push_back(it->path());
    std::ranges::sort(paths);
    if (xbe.empty() || paths.empty()) {
        std::fprintf(stderr, "%s: not the folder of an extracted disc\n", argv[1]);
        return 1;
    }
    ready::Finder first(list);
    first.look_in(bytes_of(xbe), true);
    const auto from_xbe = first.news();
    const std::set<uint64_t> everywhere(from_xbe.begin(), from_xbe.end());

    // What each file holds that isn't in the executable.
    std::vector<File> files(paths.size());
    std::atomic<size_t> next{0};
    std::vector<std::thread> workers;
    for (int t = 0; t < 4; ++t)
        workers.emplace_back([&] {
            std::vector<uint8_t> unpacked;
            for (size_t k; (k = next++) < paths.size();) {
                const std::string data = read_whole(paths[k]);
                File& f = files[k];
                f.shown = utf8_path(paths[k].lexically_relative(root)), f.name = ready::file_hash(f.shown), f.bytes = data.size();
                if (data.size() <= 0x28 || !Inflater().run(bytes_of(data).subspan(0x28), unpacked, size_t(64) << 20)) {
                    std::fprintf(stderr, "%s: can't be unpacked, left out\n", f.shown.c_str());
                    continue;
                }
                ready::Finder finder = first;
                finder.look_in(unpacked, false);
                for (const uint64_t h : finder.news())
                    if (!everywhere.contains(h)) f.holds.insert(h);
            }
        });
    for (std::thread& t : workers) t.join();

    std::set<uint64_t> missing;
    for (const File& f : files) missing.insert(f.holds.begin(), f.holds.end());
    uintmax_t total = 0;
    std::vector<const File*> chosen;
    while (!missing.empty()) {
        const auto gain = [&](const File& f) { return double(std::ranges::count_if(f.holds, [&](uint64_t h) { return missing.contains(h); })) / double(f.bytes + 300'000); };
        const File& best = *std::ranges::max_element(files, {}, gain);  // (the first of equals, by name)
        for (const uint64_t h : best.holds) missing.erase(h);
        chosen.push_back(&best), total += best.bytes;
    }
    // Those with what most runs drew with first: the menus', and what every
    // room has, are wanted soonest.
    std::set<uint64_t> known;
    while (!chosen.empty()) {
        const auto use = [&](const File* f) {
            double n = 0;
            for (const uint64_t h : f->holds)
                if (!known.contains(h)) n += 1 + (runs.contains(h) ? runs.at(h) : 0);
            return n / double(f->bytes + 300'000);
        };
        const auto best = std::ranges::max_element(chosen, {}, use);
        const File& f = **best;
        known.insert(f.holds.begin(), f.holds.end());
        list.files.push_back(f.name);
        std::printf("looks in %s (%.1f MB)\n", f.shown.c_str(), double(f.bytes) / 1e6);
        chosen.erase(best);
    }

    ready::Finder all(list);
    all.look_in(bytes_of(xbe), true);
    {
        std::vector<uint8_t> unpacked;
        for (const uint64_t name : list.files) {
            const size_t k = size_t(std::ranges::find(files, name, &File::name) - files.begin());
            const std::string data = read_whole(paths[k]);
            if (Inflater().run(bytes_of(data).subspan(0x28), unpacked, size_t(64) << 20)) all.look_in(unpacked, false);
        }
    }
    const size_t found = all.take().size();
    std::printf("%zu pipelines; %zu found in %zu files of %.0f MB, %zu not (those of shaders the game assembles are found as it starts)\n",
                list.wanted.size(), found, list.files.size(), double(total) / 1e6, list.wanted.size() - found);

    return write_inc(out, list);
}
