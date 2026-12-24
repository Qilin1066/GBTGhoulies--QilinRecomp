// Mods (mods.hpp) with made-up discs and mods: which file stands in for which,
// what is refused, and the game's own calls reading them (kernel_io.cpp).
#include "mods.hpp"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <memory>
#include <random>
#include <string>
#include <system_error>
#include <vector>

#include "guest.hpp"
#include "host.hpp"
#include "path.hpp"
#include "strf.hpp"
#include "trouble.hpp"

namespace {
using namespace qilin;
namespace fs = std::filesystem;
namespace mods = host::mods;
int failures = 0;
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #x); ++failures; } } while (0)

void write_text(const fs::path& file, const std::string& text) {
    fs::create_directories(file.parent_path());
    std::ofstream(file, std::ios::binary) << text;
}
std::string text_of(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}
std::string words(std::initializer_list<uint32_t> list) {
    std::string s;
    for (const uint32_t w : list)
        for (int k = 0; k < 4; ++k) s += char(w >> (8 * k));
    return s;
}
// A resource of `kind` with `body` as its one part.
std::string resource(uint32_t kind, const std::string& body) { return words({kind, 1, 0x48E58836, 2, 0x20, uint32_t(body.size()), 0, 0}) + body; }
// Texts laid out as in loctext.
std::string texts(const std::vector<std::string>& list) {
    std::string entries, letters;
    const auto entry = [&](uint32_t key) { entries += char(key), entries += char(key >> 8), entries += words({uint32_t(letters.size() / 2)}); };
    for (size_t k = 0; k < list.size(); ++k) {
        entry(uint32_t(k));
        for (const char c : list[k]) letters += c, letters += '\0';
        letters += std::string(2, '\0');
    }
    entry(0xFFFF);
    const uint32_t end = uint32_t(0x24 + entries.size() + letters.size());
    return resource(0x10, "LSBL" + words({28, 4, 28, end, 0, 0, end - 0x1C, uint32_t(list.size())}) + entries + letters);
}
// A bundle of one resource, packed without being made smaller.
std::string bundle(const std::string& name, const std::string& body) {
    std::string entry = name;
    entry.resize(0x80);
    entry += words({14, 1, 0x48E58836, 2, 0, uint32_t(body.size()), 0, 0});
    const std::string plain = entry + body;
    const uint32_t size = uint32_t(body.size()), n = uint32_t(plain.size());
    uint32_t one = 1, two = 0;
    for (const char c : plain) one = (one + uint8_t(c)) % 65521, two = (two + one) % 65521;
    std::string packed = "\x78\x01\x01";
    packed += char(n), packed += char(n >> 8), packed += char(~n), packed += char(~n >> 8);
    packed += plain;
    for (const uint32_t v : {two, one}) packed += char(v >> 8), packed += char(v);
    return words({1u << 16 | 1u, 0, 0x28, 0xA0, 0xC8, 0, 0xC8, 0, 0xC8, size}) + packed;
}
// The last sound with `length` bytes of the 4 there are, in the form `form`.
std::string bank(uint32_t sounds, uint32_t length = 4, uint32_t form = 22050 << 5 | 1 << 2) {
    std::string b = words({0x444E4257, 3, 0x28, 0x28, 0x50, sounds * 24, 0, 0, 0x50 + sounds * 24, 4, 1, sounds, 0}) + std::string(0x50 - 0x34, 'b');
    for (uint32_t k = 0; k < sounds; ++k) b += k + 1 < sounds ? words({0, 22050 << 5 | 1 << 2, 0, 4, 0, 0}) : words({0, form, 0, length, 0, 0});
    return b + "wave";
}
// A texture as in demand: a table of one piece, the piece, and its own bytes.
std::string picture_of(uint32_t table, uint32_t many, uint32_t from, uint32_t length) {
    return words({1, 1, 0x48E58836, 2, 0x40, 8, 0x20, 0x20, table, many, from, length}) + std::string(16, 'p') + "its own.";
}

void faults(const fs::path& root) {
    const fs::path disc = root / "disc", file = root / "one";
    write_text(disc / "Demand" / "00000001", resource(1, "picture"));
    write_text(disc / "loctext" / "english" / "00000002", texts({"yes", "no"}));
    write_text(disc / "xwavebank" / "00000003", bank(4));
    const auto fault = [&](const std::string& name, const std::string& bytes) {
        write_text(file, bytes);
        return mods::fault(file, name, disc);
    };
    const std::string picture = "demand/00000001", text = "loctext/english/00000002", sounds = "xwavebank/00000003", hall = "bundles/hall.bnl";
    CHECK(fault(picture, resource(1, "a larger picture")).empty());
    CHECK(!fault(picture, "").empty() && !fault(picture, "a picture's file, as PNG has it, is no resource").empty());
    CHECK(!fault(picture, resource(4, "a model")).empty());
    std::string cut = resource(1, "a larger picture");
    cut.pop_back();
    CHECK(!fault(picture, cut).empty());
    CHECK(fault(text, texts({"certainly", "no", "more"})).empty());
    CHECK(!fault(text, texts({"one alone"})).empty() && !fault(text, resource(0x10, "no texts")).empty());
    CHECK(fault(sounds, bank(4)).empty() && fault(sounds, bank(5)).empty() && !fault(sounds, bank(3)).empty());
    CHECK(!fault(sounds, bank(4).substr(0, 0x52)).empty());
    CHECK(!fault(sounds, bank(4, 5)).empty() && !fault(sounds, bank(4, 4, 22050 << 5)).empty() && !fault(sounds, bank(4, 4, 1 << 2)).empty());  // past the end, no channel, no rate
    // The table before a texture's or model's large part.
    CHECK(fault(picture, picture_of(16, 1, 16, 16)).empty());
    CHECK(!fault(picture, picture_of(24, 1, 16, 16)).empty() && !fault(picture, picture_of(16, 0, 16, 16)).empty() && !fault(picture, picture_of(16, 0x20000001, 16, 16)).empty());
    CHECK(!fault(picture, picture_of(16, 1, 16, 32)).empty() && !fault(picture, picture_of(16, 1, 8, 16)).empty() && !fault(picture, picture_of(16, 1, 0xFFFFFFF0, 32)).empty());
    // More than the console's memory takes (a file with a hole, which is quickly made).
    write_text(file, resource(1, "picture"));
    fs::resize_file(file, (uint64_t(16) << 20) + 1);
    CHECK(mods::fault(file, picture, disc).find("too large") != std::string::npos);
    CHECK(fault("movie/x", "BIKi" + words({4}) + "film").empty() && !fault("movie/x", "BIKi" + words({5}) + "film").empty() && !fault("movie/x", "RIFF" + words({4}) + "film").empty());
    const std::string good = bundle("aid_misc_test", "stats");
    CHECK(fault(hall, good).empty());
    for (const size_t at : {size_t(2), size_t(0x0C), size_t(0x24), size_t(0x28), size_t(0x40), good.size() - 1}) {
        std::string bad = good;
        bad[at] = char(bad[at] ^ 0x15);
        CHECK(!fault(hall, bad).empty());
    }
    CHECK(!fault(hall, good.substr(0, good.size() - 6)).empty() && !fault(hall, good.substr(0, 20)).empty());
}

// ---- The game's calls

constexpr uint32_t kRam = 0x200000, kHandle = 0x9000, kIosb = 0x9010, kInfo = 0x9100, kBuffer = 0x100000;
std::unique_ptr<uint8_t[]> g_ram;
rt::Context g_c{};
uint32_t g_next = 0x10000;

uint32_t word(uint32_t a) {
    uint32_t v = 0;
    std::memcpy(&v, g_ram.get() + a, 4);
    return v;
}
void set(uint32_t a, uint32_t v) { std::memcpy(g_ram.get() + a, &v, 4); }
uint32_t put(const void* bytes, size_t n) {
    const uint32_t at = g_next;
    std::memcpy(g_ram.get() + at, bytes, n);
    g_next += uint32_t(n + 15) & ~15u;
    return at;
}
uint32_t named(const std::string& name) {  // OBJECT_ATTRIBUTES
    const uint32_t text = put(name.c_str(), name.size() + 1);
    const uint32_t string[2] = {uint32_t(name.size()) | uint32_t(name.size() + 1) << 16, text};
    const uint32_t attributes[3] = {0, put(string, sizeof string), 0x40};
    return put(attributes, sizeof attributes);
}
uint32_t nt(const char* fn, std::initializer_list<uint32_t> args) {
    g_c.esp = 0x8000 - 4 * uint32_t(args.size() + 1);
    uint32_t at = g_c.esp;
    set(at, 0x5555);
    for (const uint32_t a : args) set(at += 4, a);
    rt::call_unlifted(g_c, host::kernel_addr(host::kernel_export(std::string_view(fn))->ordinal));
    return g_c.eax;
}
// A file as the game reads it: its size asked for by name, then opened and read.
std::string read_whole(const std::string& name) {
    if (nt("NtQueryFullAttributesFile", {named(name), kInfo})) return "(not there)";
    const uint32_t size = word(kInfo + 40);
    if (nt("NtOpenFile", {kHandle, 0x80100000, named(name), kIosb, 1, 0x60})) return "(not opened)";
    const uint32_t handle = word(kHandle);
    std::string read = "(not read)";
    if (!nt("NtReadFile", {handle, 0, 0, 0, kIosb, kBuffer, 0x10000, 0})) read.assign(reinterpret_cast<const char*>(g_ram.get() + kBuffer), word(kIosb + 4));
    nt("NtClose", {handle});
    return read.size() == size ? read : "(another size)";
}

void in_the_game(const fs::path& root) {
    const fs::path disc = root / "disc", hdd = root / "hdd", folder = root / "mods";
    const std::string d = "\\Device\\CdRom0\\", own = resource(1, "own"), first = resource(1, "the first mod's"), second = resource(1, "second's");
    fs::remove_all(disc);
    for (const char* name : {"a", "b", "c"}) write_text(disc / "Demand" / name, own);
    write_text(folder / "First" / "demand" / "A", first);
    write_text(folder / "First" / "demand" / "b", "damaged");
    write_text(folder / "First" / "readme.txt", "hello");
    write_text(folder / "First" / "default.xbe", "never used");
    write_text(folder / "Second" / "DEMAND" / "a", second);
    write_text(folder / "Second" / "demand" / "b", second);
    write_text(folder / "Second" / "demand" / "misspelt", second);
    write_text(folder / "Notes" / "readme.txt", "no mod");
    const auto play = [&](const std::vector<std::string>& wanted) {
        host::g_notice = host::Notice::None;
        mods::start(folder, wanted, disc, false);
        host::register_kernel_io({disc, hdd});
        host::finish_file_work();
        g_next = 0x10000;
    };
    // None on: the disc's own, and nothing said.
    play({});
    CHECK(!mods::active() && !mods::has("demand/a") && !mods::stand_in("demand/a") && !*host::g_mods_in_use && host::g_notice == host::Notice::None);
    CHECK(read_whole(d + "demand\\a") == own);

    // The first goes first, but for its damaged file; the disc has the rest.
    play({"first", "Second", "Second"});
    CHECK(mods::active() && std::string(host::g_mods_in_use) == "First, Second");
    CHECK(read_whole(d + "demand\\a") == first && read_whole(d + "Demand\\B") == second && read_whole(d + "demand\\c") == own);
    CHECK(mods::whose("demand/a") == "First" && mods::whose("demand/b") == "Second" && mods::whose("demand/c").empty());
    CHECK(mods::has("demand/a") && !mods::has("demand/misspelt") && !mods::has("default.xbe") && !mods::has("readme.txt"));
    CHECK(host::g_notice == host::Notice::Mods && mods::notice().find("demand/b") != std::string::npos && mods::notice().empty());
    // The way out of the disc's folder and of the mod's is no name of a file.
    CHECK(nt("NtOpenFile", {kHandle, 0x80100000, named(d + "demand\\..\\demand\\a"), kIosb, 1, 0x60}) != 0);
    // Never written to.
    CHECK(nt("NtOpenFile", {kHandle, 0xC0100000, named(d + "demand\\a"), kIosb, 1, 0x60}) != 0);
    CHECK(text_of(folder / "First" / "demand" / "A") == first && text_of(disc / "Demand" / "a") == own);
    // Changed while the game runs: read as it is then, and left out once damaged or gone.
    write_text(folder / "First" / "demand" / "A", resource(1, "made better by its maker"));
    CHECK(read_whole(d + "demand\\a") == resource(1, "made better by its maker"));
    write_text(folder / "First" / "demand" / "A", "saved by half");
    CHECK(read_whole(d + "demand\\a") == second);
    fs::remove(folder / "Second" / "demand" / "b");
    CHECK(read_whole(d + "demand\\b") == own);
    // The menu's count follows: a file that is whole again isn't counted any more.
    const auto left_out = [&](size_t which) { return mods::shown({"First", "Second"}, false)[which].left_out; };
    CHECK(left_out(0) == 2 && left_out(2) == 1);
    host::g_notice = host::Notice::None;
    static_cast<void>(mods::notice());
    write_text(folder / "First" / "demand" / "b", first);
    CHECK(read_whole(d + "demand\\b") == first && left_out(0) == 1 && host::g_notice == host::Notice::None);
    fs::remove(folder / "First" / "demand" / "b");
    CHECK(read_whole(d + "demand\\b") == own && left_out(0) == 2 && mods::notice().find("is gone") != std::string::npos);
    write_text(folder / "First" / "demand" / "b", "damaged");
    host::g_notice = host::Notice::None;
    static_cast<void>(mods::notice());
    mods::disc_error("demand/c");
    CHECK(host::g_notice == host::Notice::None);  // (the disc's own)
    mods::disc_error("demand/a");
    CHECK(host::g_notice == host::Notice::Mods && mods::notice().find("Second") != std::string::npos);

    // The other way round.
    write_text(folder / "First" / "demand" / "A", first);
    play({"Second", "First"});
    CHECK(read_whole(d + "demand\\a") == second);

    // One that isn't there, or has nothing for the game, is said and changes nothing.
    play({"Gone", "Notes", "..", "../disc", ""});
    CHECK(!mods::active() && host::g_notice == host::Notice::Mods && read_whole(d + "demand\\a") == own);

    // What the menu lists.
    const std::vector<ModShown> list = mods::shown({"Second", "Gone"}, false);
    CHECK(list.size() == 4 && list[0].name == "First" && list[0].files == 2 && list[1].name == "Notes" && !list[1].files && list[2].files == 1 && list[3].name == "Gone" && !list[3].there);

    // One dropped in as it was downloaded is listed, as what has to be unpacked.
    write_text(folder / "Better.ZIP", "PK");
    const std::vector<ModShown> packed = mods::shown({}, false);
    CHECK(packed.size() == 4 && packed[3].name == "Better.ZIP" && packed[3].archive && !packed[0].archive);
    fs::remove(folder / "Better.ZIP");

    // Links to other places aren't followed (where the system lets one be made).
    write_text(root / "elsewhere" / "c", second);
    std::error_code ec, ec2, ec3;
    fs::create_directories(folder / "Links" / "loctext");
    write_text(folder / "Links" / "demand" / "b", second);
    fs::create_symlink(root / "elsewhere" / "c", folder / "Links" / "demand" / "c", ec);
    fs::create_directory_symlink(root / "elsewhere", folder / "Links" / "bundles", ec2);
    fs::create_directory_symlink(root / "elsewhere", folder / "Linked", ec3);
    if (ec || ec2 || ec3) std::puts("(links can't be made here: not tested)");
    write_text(disc / "bundles" / "c", own);
    play({"Links", "Linked"});
    CHECK(mods::has("demand/b") && !mods::has("demand/c") && !mods::has("bundles/c") && std::string(host::g_mods_in_use) == "Links");

    // No memory for the file: refused, and nothing written over address 0.
    CHECK(!nt("NtOpenFile", {kHandle, 0x80100000, named(d + "demand\\a"), kIosb, 1, 0x60}));
    const uint32_t handle = word(kHandle), before = word(0);
    CHECK(nt("NtReadFile", {handle, 0, 0, 0, kIosb, 0, 32, 0}) == 0xC0000005 && word(0) == before);
    nt("NtClose", {handle});

    // A mod in a folder whose path is longer than Windows has it without its mark.
    fs::path deep = fs::absolute(root);
    while (utf8_path(deep).size() < 270) deep /= "a folder with a long name, as a player's may be";
#if defined(_WIN32)
    const fs::path mark(L"\\\\?\\");
#else
    const fs::path mark;
#endif
    write_text(fs::path(mark).concat(deep.native()) / "Deep" / "demand" / "a", second);
#if defined(_WIN32)
    // A name no text can be made of, a file's and a mod's: it ended the program.
    write_text(fs::path(mark).concat(deep.native()) / (std::wstring(L"Odd") + wchar_t(0xD800)) / "demand" / "c", "x");
    write_text(fs::path(mark).concat(deep.native()) / "Deep" / "demand" / (std::wstring(L"c") + wchar_t(0xDC00)), "x");
#endif
    mods::start(deep, {"Deep"}, disc, false);
    CHECK(mods::active() && read_whole(d + "demand\\a") == second);
    std::error_code gone;
    fs::remove_all(fs::path(mark).concat((fs::absolute(root) / "a folder with a long name, as a player's may be").native()), gone);

    // Names too long for a report's line are cut at a letter's end.
    std::string longest;
    for (int k = 0; k < 90; ++k) longest += "\u00e9";
    write_text(folder / fs::path(std::u8string(longest.begin(), longest.end())) / "demand" / "b", second);
    play({longest});
    const std::string said = host::g_mods_in_use;
    CHECK(mods::active() && said.size() < sizeof host::g_mods_in_use && said.ends_with("\u00e9..."));
    play({});
}
}  // namespace

int main() {
    host::use_test_build_tables();
    g_ram = std::make_unique<uint8_t[]>(kRam);
    g_c.mem = g_ram.get();
    g_c.mem_size = kRam;
    std::random_device random;
    const fs::path root = fs::temp_directory_path() / strf("qilin_mods_tests-%08x%08x", unsigned(random()), unsigned(random()));
    fs::create_directories(root);
    faults(root);
    in_the_game(root);
    host::finish_file_work();
    std::error_code ec;
    fs::remove_all(root, ec);
    if (failures) std::fprintf(stderr, "%d check(s) failed\n", failures);
    else std::puts("all mods tests passed");
    return failures != 0;
}
