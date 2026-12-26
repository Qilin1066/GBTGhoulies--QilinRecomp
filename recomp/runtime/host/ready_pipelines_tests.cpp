// Pipelines made before they are drawn with (ready_pipelines.hpp): the list's
// text and its damaged forms, the search on a made-up disc, and unpacking.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <span>
#include <string>
#include <thread>
#include <vector>

#include "fixed_function.hpp"
#include "inflate.hpp"
#include "ready_pipelines.hpp"

using namespace qilin;
using namespace qilin::host;

namespace {
int failures = 0;
void check(bool ok, const char* what) {
    if (!ok) std::fprintf(stderr, "FAIL: %s\n", what), ++failures;
}

// Byte n of what these hold is n * n / 8 % 32 + 65, or 65 for 300 of every 700.
constexpr uint8_t kDynamic[] = {
    0x78, 0xda, 0xed, 0x92, 0x41, 0x16, 0x44, 0x30, 0x10, 0x05, 0xcf, 0xd6, 0x5a, 0xf0, 0x11, 0x44, 0x0b, 0x82, 0xe0, 0xfe, 0xa7, 0x98, 0x99, 0xdd,
    0x2c, 0xcd, 0x2e, 0x6f, 0x5e, 0xd7, 0x3f, 0x40, 0x2d, 0x7e, 0x11, 0x51, 0xc6, 0xb9, 0x29, 0xd1, 0xd8, 0x41, 0xe6, 0x10, 0xc9, 0xa0, 0x93, 0x35,
    0x32, 0x7a, 0x7f, 0x70, 0xed, 0x02, 0xc1, 0x6d, 0xdc, 0xfa, 0x0b, 0x12, 0x2b, 0x39, 0xe1, 0xc9, 0x86, 0x42, 0x6e, 0xbb, 0x63, 0x31, 0x13, 0x8f,
    0xe4, 0xde, 0x1b, 0x79, 0x32, 0x0b, 0x76, 0x7b, 0x4b, 0x11, 0x2c, 0x79, 0x9c, 0x52, 0x45, 0xc1, 0xe5, 0x5b, 0xde, 0x1c, 0x28, 0xb8, 0x9a, 0x0f,
    0xdf, 0x83, 0xe3, 0x2a, 0x1d, 0x0c, 0xc5, 0x30, 0xcb, 0x60, 0x1b, 0x94, 0x26, 0xe7, 0x8c, 0x3e, 0xa8, 0xff, 0xdb, 0xaf, 0x3c, 0x46, 0xfb, 0x4b,
    0xcb, 0xaf, 0x45, 0x3e, 0x47, 0xfb, 0x4b, 0xcb, 0xaf, 0x45, 0x3e, 0x47, 0xfb, 0x4b, 0xcb, 0xaf, 0x45, 0xfe, 0xc0, 0x9f, 0xfc, 0xff, 0x02, 0xd1,
    0x5e, 0x54, 0x36,
};
constexpr uint8_t kFixed[] = {
    0x78, 0x01, 0x73, 0x74, 0x74, 0x74, 0x72, 0x76, 0x71, 0x75, 0xf7, 0xf4, 0xf6, 0x0d, 0x08, 0x0e, 0x8b, 0x8c, 0x75, 0x74, 0xf5, 0xf4, 0x0b, 0x8e,
    0x88, 0x75, 0xf6, 0xf4, 0x0f, 0x8d, 0x71, 0xf6, 0x0a, 0x8c, 0x74, 0xf4, 0x0c, 0x8c, 0x72, 0xf6, 0x09, 0x8d, 0xf7, 0x0c, 0x8e, 0xf5, 0x08, 0x8e,
    0xf3, 0x0c, 0x75, 0xf4, 0x8d, 0x74, 0x0b, 0x4e, 0xf0, 0x8d, 0xf6, 0x0c, 0x77, 0x0d, 0x71, 0x0e, 0x72, 0x0c, 0x04, 0xc2, 0x20, 0xe7, 0x10, 0xd7,
    0x70, 0xcf, 0x68, 0xdf, 0x84, 0x60, 0xb7, 0x48, 0x5f, 0xc7, 0x50, 0xcf, 0xb8, 0x60, 0x8f, 0xd8, 0x60, 0xcf, 0xf8, 0x50, 0x1f, 0xe7, 0xa8, 0x40,
    0x4f, 0xc7, 0xc8, 0x40, 0x2f, 0xe7, 0x98, 0x50, 0x7f, 0x4f, 0xe7, 0xd8, 0x88, 0x60, 0x3f, 0x4f, 0x57, 0xc7, 0xd8, 0xc8, 0xb0, 0xe0, 0x00, 0x5f,
    0x6f, 0x00, 0xa0, 0x70, 0x24, 0xe1,
};
constexpr uint8_t kStored[] = {
    0x78, 0x01, 0x01, 0x14, 0x00, 0xeb, 0xff, 0x41, 0x41, 0x41, 0x42, 0x43, 0x44, 0x45, 0x47, 0x49, 0x4b, 0x4d, 0x50, 0x53, 0x56, 0x59, 0x5d, 0x41,
    0x45, 0x49, 0x4e, 0x3a, 0x7f, 0x05, 0xc6,
};
std::vector<uint8_t> plain(size_t n) {
    std::vector<uint8_t> v(n);
    for (size_t i = 0; i < n; ++i) v[i] = i % 700 < 400 ? uint8_t((i * i >> 3 & 31) + 65) : uint8_t(65);
    return v;
}

void unpacking() {
    std::vector<uint8_t> out;
    check(Inflater().run(kDynamic, out, 3000) && out == plain(3000), "a block with its own codes");
    check(Inflater().run(kFixed, out, 3000) && out == plain(120), "a block with the fixed codes");
    check(Inflater().run(kStored, out, 3000) && out == plain(20), "a stored block");
    check(!Inflater().run(kDynamic, out, 2999), "more than may be unpacked is refused");
    const std::atomic<bool> stop{true};
    check(!Inflater().run(kDynamic, out, 3000, &stop), "stopped");
    for (size_t n = 0; n + 5 < sizeof kDynamic; ++n)
        check(!Inflater().run(std::span(kDynamic).first(n), out, 3000), "cut short");
    // Every byte damaged, in turn: any answer, but nothing read or written
    // outside, and never more than asked for.
    for (size_t at = 0; at < sizeof kDynamic; ++at)
        for (const uint8_t flip : {uint8_t(1), uint8_t(0x80), uint8_t(0xFF)}) {
            std::vector<uint8_t> bad(std::begin(kDynamic), std::end(kDynamic));
            bad[at] ^= flip;
            (void)Inflater().run(bad, out, 3000);
            check(out.size() <= 3000, "a damaged file unpacks to no more than asked for");
        }
}

// `count` instructions (mov oD0, v<n>), the last marked.
std::vector<uint32_t> program(uint32_t count, uint32_t input) {
    std::vector<uint32_t> w{0x2078u | count << 16};
    for (uint32_t k = 0; k < count; ++k) {
        w.push_back(0);
        w.push_back(0x00200000u | (input + k) % 16 << 9 | 0x1Bu);
        w.push_back(0x0836106Cu);
        w.push_back(0x2070F818u | (k + 1 == count ? 1u : 0u));
    }
    return w;
}
std::vector<uint32_t> joined(std::initializer_list<std::vector<uint32_t>> parts) {
    std::vector<uint32_t> w{0};
    for (const auto& p : parts) {
        if (w.size() > 1) w.back() &= ~1u;
        w.insert(w.end(), p.begin() + 1, p.end());
    }
    w[0] = 0x2078u | uint32_t(w.size() / 4) << 16;
    return w;
}
std::vector<uint32_t> definition(uint32_t rgb) {
    std::vector<uint32_t> d(ready::kDefWords);
    d[0] = 0xD8D41010, d[34] = rgb, d[26] = d[45] = 0xC0, d[53] = 0x11001, d[54] = 1, d[56] = 0;
    return d;
}
gfx::PipelineRecipe recipe(uint64_t vs, const std::vector<uint32_t>& def) {
    gfx::PipelineRecipe r;
    r.key.inputs = 0x209, r.key.constant_inputs = 8, r.key.primitive = 3, r.key.blend = 1, r.key.write_mask = 7, r.key.depth = 1;
    r.key.factors[0] = 6, r.key.factors[1] = 7;
    r.key.vs = vs ^ uint64_t(r.key.inputs) << 40;
    r.setup.alpha_inputs[0] = def[0], r.setup.rgb_inputs[0] = def[34], r.setup.alpha_outputs[0] = def[26], r.setup.rgb_outputs[0] = def[45];
    r.setup.combiner_count = def[53], r.setup.texture_modes = def[54];
    r.setup.final_abcd = 0x130C0300, r.setup.final_efgh = 0x1C80, r.setup.fog_mode = 1;
    r.setup.texture_dims[0] = 2;
    r.key.fs = r.setup.hash() ^ 2;
    return r;
}
bool same(const gfx::PipelineRecipe& a, const gfx::PipelineRecipe& b) {
    return a.key == b.key && gfx::recipe_sources(a.program, a.setup) == gfx::recipe_sources(b.program, b.setup);
}

void lists() {
    std::string why;
    const auto shipped = ready::read_list(ready::shipped_list(), &why);
    check(shipped.has_value(), "the list that comes with the runtime can be read");
    check(shipped && ready::write_list(*shipped) == ready::shipped_list(), "and is as the tool writes it");

    ready::List list;
    list.files = {3, 1};
    for (uint64_t k = 0; k < 6; ++k) list.wanted.push_back(ready::describe(recipe(0x1234567890ABCDEFull * (k + 1), definition(0xC8C40000 + uint32_t(k)))));
    const std::string text = ready::write_list(list);
    std::ranges::reverse(list.wanted);
    list.wanted.push_back(list.wanted[2]);
    check(ready::write_list(list) == text, "the same whatever the order, and each once");
    const auto back = ready::read_list(text, &why);
    check(back && back->files == list.files && back->wanted.size() == 6 && ready::write_list(*back) == text, "read back as it was");
    std::string windows;
    for (const char ch : text) windows += ch == '\n' ? "\r\n" : std::string(1, ch);
    check(ready::read_list(windows, &why).has_value(), "line ends of a checkout on Windows");

    check(!ready::read_list("", &why) && why == "cut short", "an empty list");
    for (size_t n = 0; n < text.size(); ++n) check(!ready::read_list(std::string_view(text).substr(0, n), &why), "cut short anywhere");
    std::string other = text;
    other[other.find('1')] = '2';
    check(!ready::read_list(other, &why) && why.contains("version"), "another version's");
    const size_t line = text.find("\np ") + 1, next = text.find('\n', line) + 1;
    check(!ready::read_list(text.substr(0, line) + text.substr(next), &why), "a line missing");
    check(!ready::read_list(text + "f 1\n", &why), "more after the end");
    for (size_t at = 0; at < text.size(); ++at) {  // any answer, but one the renderer can take
        std::string bad = text;
        bad[at] = char(bad[at] ^ 0x15);
        if (const auto read = ready::read_list(bad, &why))
            for (const ready::Wanted& w : read->wanted) check(gfx::key_sound(w.state), "a damaged line gives no unsound state");
    }
    check(ready::file_hash("AID_Script\\X.bnl") == ready::file_hash("aid_script/x.BNL"), "a file's name in any case");
}

void put(std::string& out, const std::vector<uint32_t>& w) { out.append(reinterpret_cast<const char*>(w.data()), w.size() * 4); }
// A bundle: its header, then zlib's stream (stored blocks, 60,000 bytes at the most).
std::string bundle(const std::string& data) {
    std::string out(0x28, '\0');
    out += "\x78\x01\x01";
    const uint32_t n = uint32_t(data.size());
    for (const uint32_t v : {n & 0xFF, n >> 8, ~n & 0xFF, ~n >> 8 & 0xFF}) out += char(v);
    return out + data;
}
void write(const std::filesystem::path& path, const std::string& data) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary).write(data.data(), std::streamsize(data.size()));
}

struct Given {
    std::mutex lock;
    std::vector<gfx::PipelineRecipe> all;
    size_t count() {
        std::lock_guard<std::mutex> hold(lock);
        return all.size();
    }
};
bool until(const auto& done) {
    for (int k = 0; k < 1000 && !done(); ++k) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    return done();
}

void searching() {
    const auto light = program(5, 1), end = program(3, 2), base = program(4, 3), assembled = program(2, 4), pass = program(3, 7);
    const auto on_disc = definition(0xC8C40000), made = definition(0xC8C50000);
    const uint64_t passthrough = 0xF2F000000017FC28ull, fixed = fixed_function_key(0x142, 3, false, false);
    const auto hashed = [](const std::vector<uint32_t>& w) { return ready::program_hash(w) ^ 1; };
    std::vector<gfx::PipelineRecipe> want = {
        recipe(hashed(joined({base, light, end})), on_disc), recipe(hashed(joined({base, end})), on_disc), recipe(hashed(assembled), made),
        recipe(passthrough, on_disc), recipe(fixed, on_disc), recipe(hashed(program(6, 9)), on_disc),  // (the last is nowhere)
        recipe(hashed(joined({base, end})), on_disc),  // with the stage the game adds
    };
    {
        gfx::nv2a::CombinerSetup& cs = want[6].setup;
        cs.alpha_inputs[1] = 0xDC111010, cs.alpha_outputs[1] = 0xC0, cs.rgb_inputs[1] = 0xCC22C1C2, cs.rgb_outputs[1] = 0xC00, cs.combiner_count = 0x11002;
        want[6].key.fs = cs.hash() ^ 2;
    }
    const auto decoded = [](const std::vector<uint32_t>& w) { return gfx::vsh::decode(w.data(), w.size(), nullptr).value(); };
    want[0].program = decoded(joined({base, light, end})), want[1].program = want[6].program = decoded(joined({base, end}));
    want[2].program = decoded(assembled), want[3].program = decoded(pass), want[4].program = fixed_function_code(fixed);
    ready::List list;
    list.files = {ready::file_hash("nowhere.bnl"), ready::file_hash("damaged.bnl"), ready::file_hash("aid_script/one.bnl")};
    for (const auto& r : want) list.wanted.push_back(ready::describe(r));

    const std::filesystem::path dir =
        std::filesystem::temp_directory_path() / ("qilin_ready_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::string xbe(4099, 'x'), data = "abc";  // (a bundle's parts lie anywhere)
    put(xbe, light), put(xbe, end);
    put(data, base), data += "d", put(data, on_disc), data += "the end";
    write(dir / "disc/default.xbe", xbe);
    write(dir / "disc/bundles/aid_script/ONE.bnl", bundle(data));
    write(dir / "disc/bundles/damaged.bnl", std::string(100, 'z'));

    const auto run = [&](Given& given, const std::string& text, bool alone = false) {
        ready::start({dir / "disc", dir / "kept.bin", text, [&given](std::vector<gfx::PipelineRecipe> r) {
                          std::lock_guard<std::mutex> hold(given.lock);
                          given.all.insert(given.all.end(), r.begin(), r.end());
                      }, alone});
    };
    const auto finish = [&] {
        ready::note_program(assembled);
        ready::note_passthrough(passthrough, pass);
        ready::note_definition(std::span<const uint32_t, ready::kDefWords>(made));
        ready::made_all();
    };
    const std::string text = ready::write_list(list);
    Given first;
    run(first, text);
    check(until([&] { return first.count() >= 4; }), "what the disc holds is given before the game has started");
    finish();
    check(until([&] { return first.count() >= 6; }), "what the game assembled is found");
    ready::stop();
    check(first.count() == 6, "and nothing that isn't there");
    for (const size_t k : {0, 1, 2, 3, 4, 6})
        check(std::ranges::any_of(first.all, [&](const auto& r) { return same(r, want[k]); }), "each just as the draw would have it");
    check(!std::filesystem::exists(dir / "kept.bin"), "not kept while a file of the disc's can't be read");

    std::filesystem::remove(dir / "disc/bundles/damaged.bnl");
    Given lacking, second, third, fourth, fifth;
    std::filesystem::rename(dir / "disc/bundles/aid_script/ONE.bnl", dir / "ONE.bnl");
    run(lacking, text), finish();
    check(until([&] { return std::filesystem::exists(dir / "kept.bin"); }), "kept without a file the disc doesn't have");
    ready::stop();
    std::filesystem::rename(dir / "ONE.bnl", dir / "disc/bundles/aid_script/ONE.bnl");
    std::error_code size_ec;
    const auto short_size = std::filesystem::file_size(dir / "kept.bin", size_ec);
    run(second, text), finish();
    check(until([&] { return second.count() == 6; }), "looked for again once that file is there");
    check(until([&] { return std::filesystem::file_size(dir / "kept.bin", size_ec) > short_size && !size_ec; }), "kept once whole");
    ready::stop();
    {
        // With nobody playing, on several threads: the same, and kept the same.
        std::filesystem::rename(dir / "kept.bin", dir / "kept.one");
        Given alone;
        run(alone, text, true), finish();
        check(until([&] { return !ready::looking(); }) && alone.count() == 6, "several files at once: found as one after another");
        ready::stop();
        check(std::filesystem::file_size(dir / "kept.bin", size_ec) == std::filesystem::file_size(dir / "kept.one", size_ec) && !size_ec, "and as much kept");
    }
    // From here nothing can be found in the disc's files.
    write(dir / "disc/bundles/aid_script/ONE.bnl", std::string(100, 'z'));
    run(third, text);
    check(until([&] { return third.count() == 6; }), "a later start has them from the file");
    ready::stop();
    {
        std::fstream damage(dir / "kept.bin", std::ios::binary | std::ios::in | std::ios::out);
        damage.seekp(200);
        damage.put('\x77');
    }
    run(fourth, text), finish();
    check(until([&] { return fourth.count() == 1; }), "a damaged file is not used (only the one with neither part on the disc's bundles is found)");
    ready::stop();
    run(fifth, text.substr(0, text.size() / 2)), finish();
    ready::stop();
    check(fifth.count() == 0, "nor a damaged list");
    run(fifth, text);
    ready::stop();  // (while it waits for the game: must not hang)
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}

void shadow_look() {
    std::vector<gfx::PipelineRecipe> r = {recipe(5, definition(0xC8C40000)), recipe(5, definition(0xC8C50000))};
    check(ready::with_shadow_look(r, 0, 100).size() == 2, "the game's own shadows: as they are");
    const auto soft = ready::with_shadow_look(r, 40, 100);
    check(soft.size() == 3 && soft[2].setup.shadow == gfx::nv2a::kShadowSoft && soft[2].key.fs == (soft[2].setup.hash() ^ 2) && soft[2].key.vs == r[0].key.vs,
          "softened: a character's shadow's shader besides");
    const auto light = ready::with_shadow_look(r, 0, 50);
    check(light.size() == 3 && light[2].setup.shadow == gfx::nv2a::kShadowStrength, "lightened: likewise");
    check(ready::describe(soft[2]) == ready::describe(r[0]), "the list has one for all of them");
}
}  // namespace

int main() {
    unpacking();
    lists();
    searching();
    shadow_look();
    if (!failures) std::puts("pipelines made ahead: the list, the search and unpacking passed");
    return failures != 0;
}
