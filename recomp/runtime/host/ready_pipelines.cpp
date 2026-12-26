#include "ready_pipelines.hpp"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <system_error>
#include <thread>
#include <utility>

#include "disc_image.hpp"
#include "file_store.hpp"
#include "fixed_function.hpp"
#include "hash_bytes.hpp"
#include "host.hpp"
#include "inflate.hpp"
#include "path.hpp"
#include "strf.hpp"
#include "threads.hpp"

namespace qilin::host::ready {
namespace {

using gfx::nv2a::CombinerSetup;

constexpr std::string_view kFirstLine = "qilin-pipelines 1";
constexpr uint64_t kPassthroughKey = 0xF2F0000000000000ull;
constexpr uint32_t kProgramType = 0x2078;
constexpr size_t kMostInstructions = 136;

// The final combiner D3D sets where a definition has none (d3d.cpp, default_final_combiner).
constexpr uint32_t kFinalAlpha = 0x1C80;
constexpr uint32_t default_final(bool fog, bool specular) {
    return fog ? 0x130C0300u | (specular ? 0x20000u : 0u) : (specular ? 0x0Eu : 0x0Cu);
}

// The registers a definition gives, the constants apart.
uint64_t combiners_hash(const CombinerSetup& cs) {
    uint32_t w[39];
    for (int i = 0; i < 8; ++i) w[i] = cs.alpha_inputs[i], w[8 + i] = cs.alpha_outputs[i], w[16 + i] = cs.rgb_inputs[i], w[24 + i] = cs.rgb_outputs[i];
    w[32] = cs.final_abcd, w[33] = cs.final_efgh, w[34] = cs.combiner_count, w[35] = cs.texture_modes;
    w[36] = cs.input_texture, w[37] = cs.dot_mapping, w[38] = cs.compare_mode;
    return hash_bytes(reinterpret_cast<const uint8_t*>(w), sizeof w);
}

CombinerSetup setup_of(std::span<const uint32_t, kDefWords> def) {
    CombinerSetup cs{};
    for (int i = 0; i < 8; ++i) cs.alpha_inputs[i] = def[i], cs.alpha_outputs[i] = def[26 + i], cs.rgb_inputs[i] = def[34 + i], cs.rgb_outputs[i] = def[45 + i];
    cs.final_abcd = def[8], cs.final_efgh = def[9], cs.combiner_count = def[53], cs.texture_modes = def[54];
    cs.dot_mapping = def[55], cs.input_texture = def[56], cs.compare_mode = def[42];
    return cs;
}

CombinerSetup with_state(CombinerSetup cs, const PixelState& p) {
    if (!cs.final_abcd && !cs.final_efgh) cs.final_abcd = default_final(p.fog_mode != 0, p.specular != 0), cs.final_efgh = kFinalAlpha;
    cs.alpha_func = p.alpha_func, cs.fog_mode = p.fog_mode;
    std::ranges::copy(p.dims, cs.texture_dims);
    cs.alpha_kill = p.alpha_kill, cs.point_sprite = p.point_sprite, cs.two_sided = p.two_sided;
    return cs;
}

// The key of a fixed-function vertex program that fixed_function_code can make.
bool fixed_key_sound(uint64_t key) {
    const uint32_t fvf = uint32_t(key);
    return !(fvf & 1) && (fvf & 0xE) == 2 && !(fvf & ~0xFFFF0FE2u) && (fvf >> 8 & 0xF) <= 4 && !(key & 0x0000FFC000000000ull) && !(key >> 34 & 3);
}

bool hex(std::string_view& line, uint64_t most, uint64_t& v) {
    while (line.starts_with(' ')) line.remove_prefix(1);
    const auto r = std::from_chars(line.data(), line.data() + line.size(), v, 16);
    if (r.ec != std::errc() || v > most) return false;
    line.remove_prefix(size_t(r.ptr - line.data()));
    return line.empty() || line.front() == ' ';
}

const char* const kShipped[] = {
#include "ready_pipelines.inc"
};

}  // namespace

std::string write_list(const List& list) {
    std::string out(kFirstLine);
    out += '\n';
    for (const uint64_t f : list.files) out += strf("f %016llx\n", static_cast<unsigned long long>(f));
    std::vector<Wanted> sorted = list.wanted;
    std::ranges::sort(sorted);
    sorted.erase(std::ranges::unique(sorted).begin(), sorted.end());
    for (const Wanted& w : sorted) {
        const PixelState& p = w.pixels;
        const gfx::PipelineKey& s = w.state;
        out += strf("p %016llx %016llx %x %x %x%x%x%x %x %x %x %x %x %x %x %x %x %x %x %x %x %x %x %x\n", static_cast<unsigned long long>(w.program),
                    static_cast<unsigned long long>(w.combiners), p.alpha_func, p.fog_mode, p.dims[0], p.dims[1], p.dims[2], p.dims[3], p.alpha_kill,
                    p.point_sprite, p.two_sided, p.specular, s.inputs, s.constant_inputs, s.primitive, s.blend, s.write_mask, s.factors[0], s.factors[1],
                    s.factors[2], s.factors[3], s.ops[0], s.ops[1], s.depth);
    }
    return out + strf("end %zu\n", list.files.size() + sorted.size());
}

std::optional<List> read_list(std::string_view text, std::string* why) {
    List list;
    size_t number = 0, lines = 0;
    bool ended = false;
    while (!text.empty()) {
        const size_t n = text.find('\n');
        if (n == std::string_view::npos) break;  // cut short
        std::string_view line = text.substr(0, n);
        text.remove_prefix(n + 1);
        if (line.ends_with('\r')) line.remove_suffix(1);
        const auto bad = [&](const char* what) {
            *why = strf("line %zu: %s", number, what);
            return std::nullopt;
        };
        if (++number == 1) {
            if (line != kFirstLine) return bad("not a list of this version's");
            continue;
        }
        if (ended) return bad("more after the end");
        uint64_t v[25] = {};
        if (line.starts_with("f ")) {
            line.remove_prefix(1);
            if (!hex(line, UINT64_MAX, v[0]) || !line.empty()) return bad("not a file");
            list.files.push_back(v[0]);
            ++lines;
        } else if (line.starts_with("p ")) {
            line.remove_prefix(1);
            Wanted w;
            PixelState& p = w.pixels;
            gfx::PipelineKey& s = w.state;
            constexpr uint64_t kMost[] = {UINT64_MAX, UINT64_MAX, 0xFFFF, 0xFFFF, 0xFFFF, 0xF, 0xF, 1, 1, 0xFFFF, 0xFFFF, 0xFF, 1, 0xF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 1};
            for (size_t k = 0; k < std::size(kMost); ++k)
                if (!hex(line, kMost[k], v[k])) return bad("not a pipeline");
            if (!line.empty()) return bad("not a pipeline");
            w.program = v[0], w.combiners = v[1];
            p.alpha_func = uint16_t(v[2]), p.fog_mode = uint16_t(v[3]);
            for (int k = 0; k < 4; ++k) {
                p.dims[size_t(k)] = uint8_t(v[4] >> (12 - 4 * k) & 15);
                if (const uint8_t d = p.dims[size_t(k)]; d != 0 && d != 2 && d != 3 && d != 6) return bad("a texture that can't be");
            }
            p.alpha_kill = uint8_t(v[5]), p.point_sprite = uint8_t(v[6]), p.two_sided = uint8_t(v[7]), p.specular = uint8_t(v[8]);
            s.inputs = uint32_t(v[9]), s.constant_inputs = uint32_t(v[10]), s.primitive = uint8_t(v[11]), s.blend = uint8_t(v[12]), s.write_mask = uint8_t(v[13]);
            for (int k = 0; k < 4; ++k) s.factors[k] = uint8_t(v[14 + k]);
            s.ops[0] = uint8_t(v[18]), s.ops[1] = uint8_t(v[19]), s.depth = uint8_t(v[20]);
            if (!gfx::key_sound(s)) return bad("a state no pipeline can have");
            if (w.program >> 48 == kFixedFunctionKey >> 48 && !fixed_key_sound(w.program)) return bad("a vertex format that can't be");
            list.wanted.push_back(w);
            ++lines;
        } else if (line.starts_with("end ")) {
            size_t count = 0;
            const char* const last = line.data() + line.size();
            const auto r = std::from_chars(line.data() + 4, last, count);
            if (r.ec != std::errc() || r.ptr != last || count != lines) return bad("lines are missing");
            ended = true;
        } else {
            return bad("not of the list");
        }
    }
    if (!ended) {
        *why = "cut short";
        return std::nullopt;
    }
    std::ranges::sort(list.wanted);
    list.wanted.erase(std::ranges::unique(list.wanted).begin(), list.wanted.end());
    return list;
}

std::string shipped_list() {
    std::string text;
    for (const char* line : kShipped) text += line, text += '\n';
    return text;
}

uint64_t file_hash(std::string_view path) {
    std::string name;
    for (const char ch : path) name += ch == '\\' ? '/' : ch >= 'A' && ch <= 'Z' ? char(ch + 32) : ch;
    return hash_bytes(reinterpret_cast<const uint8_t*>(name.data()), name.size());
}

uint64_t program_hash(std::span<const uint32_t> words) {
    std::vector<uint32_t> named(words.begin(), words.end());
    if (!named.empty()) named[0] = (named[0] & 0xFFFF0000u) | kProgramType;
    return hash_bytes(reinterpret_cast<const uint8_t*>(named.data()), named.size() * 4);
}

Wanted describe(const gfx::PipelineRecipe& r) {
    Wanted w;
    w.program = r.key.vs ^ uint64_t(r.key.inputs) << 40;
    if (const uint64_t kind = w.program >> 48; kind != kFixedFunctionKey >> 48 && kind != kPassthroughKey >> 48) w.program ^= 1;  // (as the renderer's key has a hash)
    w.state = r.key;
    w.state.vs = w.state.fs = 0;
    CombinerSetup cs = r.setup;
    PixelState& p = w.pixels;
    p.alpha_func = uint16_t(cs.alpha_func), p.fog_mode = uint16_t(cs.fog_mode);
    std::ranges::copy(cs.texture_dims, p.dims.begin());
    p.alpha_kill = uint8_t(cs.alpha_kill), p.point_sprite = uint8_t(cs.point_sprite), p.two_sided = uint8_t(cs.two_sided);
    // A final combiner that is D3D's own: the definition is taken to have none
    // (Finder::add_setup knows one that does under both names).
    if (cs.final_efgh == kFinalAlpha)
        for (const bool specular : {false, true})
            if (cs.final_abcd == default_final(p.fog_mode != 0, specular)) {
                cs.final_abcd = cs.final_efgh = 0, p.specular = specular;
                break;
            }
    w.combiners = combiners_hash(cs);
    return w;
}

std::vector<gfx::PipelineRecipe> with_shadow_look(std::vector<gfx::PipelineRecipe> recipes, uint32_t softness, uint32_t strength) {
    if (!softness && strength == 100) return recipes;
    // (The colour that says whether a silhouette is lightened too is the
    // draw's, and what else is drawn so isn't known here: the game's own
    // shader stays beside the settings'.)
    const uint16_t look = softness ? gfx::nv2a::kShadowSoft : gfx::nv2a::kShadowStrength;
    for (size_t k = 0, n = recipes.size(); k < n; ++k) {
        const CombinerSetup& cs = recipes[k].setup;
        // (d3d.cpp, is_floor_projection and is_character_shadow.)
        if (!recipes[k].key.blend || cs.texture_modes != 1 || cs.texture_dims[0] != 2 || cs.rgb_inputs[0] != 0xC8C40000 || cs.alpha_inputs[0] != 0xD8D41010) continue;
        gfx::PipelineRecipe r = recipes[k];
        r.setup.shadow = look;
        r.key.fs = r.setup.hash() ^ 2;
        recipes.push_back(std::move(r));
    }
    return recipes;
}

Finder::Finder(const List& list) : left_(list.wanted) {
    for (const Wanted& w : left_) {
        combiners_wanted_.insert(w.combiners);
        if (w.program >> 48 == kFixedFunctionKey >> 48 && fixed_key_sound(w.program)) programs_[w.program] = fixed_function_code(w.program);
        else programs_wanted_.insert(w.program);
    }
    // The texture stages without a pixel shader, as the game uses them (d3d.cpp,
    // fixed_function_combiners): one stage of two arguments multiplied, each
    // the vertex colour, the texture, the texture factor, the specular colour
    // or one; with the texture sampled or not.
    constexpr uint32_t kArguments[] = {0x20, 4, 8, 1, 5};
    const auto alpha = [](uint32_t a) { return a == 0x20 ? a : a | 0x10; };
    for (const uint32_t a : kArguments)
        for (const uint32_t b : kArguments)
            for (const uint32_t c : kArguments)
                for (const uint32_t d : kArguments)
                    for (const uint32_t mode : {0u, 1u}) {
                        CombinerSetup cs{};
                        cs.rgb_inputs[0] = a << 24 | b << 16, cs.alpha_inputs[0] = alpha(c) << 24 | alpha(d) << 16;
                        cs.rgb_outputs[0] = cs.alpha_outputs[0] = 12u << 4;
                        cs.combiner_count = 0x1001, cs.texture_modes = mode;
                        add_setup(cs);
                    }
}

void Finder::found_program(uint64_t key, gfx::vsh::Program program) {
    if (programs_.emplace(key, std::move(program)).second) news_.push_back(key);
}

void Finder::add_setup(const CombinerSetup& cs) {
    const auto add = [&](const CombinerSetup& s) {
        const uint64_t h = combiners_hash(s);
        if (combiners_wanted_.contains(h) && setups_.emplace(h, s).second) news_.push_back(h);
    };
    add(cs);
    if (cs.final_efgh != kFinalAlpha) return;
    for (const bool fog : {false, true})
        for (const bool specular : {false, true})
            if (cs.final_abcd == default_final(fog, specular)) {
                CombinerSetup none = cs;
                none.final_abcd = none.final_efgh = 0;
                add(none);
            }
}

void Finder::add_found(const Finder& other) {
    for (const auto& [key, program] : other.programs_)
        if (!programs_.contains(key)) found_program(key, program);
    for (const auto& [key, setup] : other.setups_)
        if (setups_.emplace(key, setup).second) news_.push_back(key);
}

void Finder::add_definition(std::span<const uint32_t, kDefWords> def) {
    CombinerSetup cs = setup_of(def);
    add_setup(cs);
    // The game draws some of its materials with a stage more: what the others
    // made, mixed towards the first constant by the second.
    const uint32_t stages = cs.combiner_count & 0xFF;
    if (!stages || stages >= 8) return;
    cs.alpha_inputs[stages] = 0xDC111010, cs.alpha_outputs[stages] = 0xC0;
    cs.rgb_inputs[stages] = 0xCC22C1C2, cs.rgb_outputs[stages] = 0xC00;
    ++cs.combiner_count;
    add_setup(cs);
}

void Finder::add_passthrough(uint64_t key, std::span<const uint32_t> words) {
    if (auto p = gfx::vsh::decode(words.data(), words.size(), nullptr); p && programs_wanted_.contains(key)) found_program(key, std::move(*p));
}

void Finder::add_program(std::span<const uint32_t> words) {
    if (words.size() < 5 || !seen_.insert(program_hash(words)).second) return;
    std::vector<uint32_t> named(words.begin(), words.end());
    named[0] = (named[0] & 0xFFFF0000u) | kProgramType;
    const uint64_t key = program_hash(named);
    if (auto p = gfx::vsh::decode(named.data(), named.size(), nullptr); p && programs_wanted_.contains(key)) found_program(key, std::move(*p));
}

void Finder::look_in(std::span<const uint8_t> bytes, bool executable, const std::atomic<bool>* stop) {
    const uint8_t* const b = bytes.data();
    const size_t size = bytes.size();
    const auto word = [&](size_t at) {
        uint32_t v;
        std::memcpy(&v, b + at, 4);
        return v;
    };
    // At every byte: a bundle's parts lie as they come.
    for (size_t at = 0; at + 4 <= size; ++at) {
        if (stop && !(at & 0xFFFFF) && *stop) return;
        if (b[at] == (kProgramType & 0xFF) && b[at + 1] == kProgramType >> 8) {
            const size_t n = b[at + 2] | size_t(b[at + 3]) << 8, end = at + 4 + 16 * n;
            if (!n || n > kMostInstructions || end > size) continue;
            size_t last = 0;  // the first instruction that says it's the last
            while (last < n && !(b[at + 4 + 16 * last + 12] & 1)) ++last;
            if (last != n - 1) continue;
            std::vector<uint32_t> words(1 + 4 * n);
            std::memcpy(words.data(), b + at, words.size() * 4);
            if (seen_.contains(program_hash(words))) continue;
            add_program(words);
            words.erase(words.begin());
            (executable ? parts_ : bases_).push_back(std::move(words));
            if (!executable) join(bases_.back());
        } else if (b[at] >= 1 && b[at] <= 8 && !(b[at + 1] & 0xEE) && !(b[at + 2] & 0xFE) && !b[at + 3] && at >= 53 * 4 && at + 16 <= size && word(at + 4) < 1u << 20) {
            // Perhaps a definition's combiner count and flags, its texture modes after it.
            uint32_t def[kDefWords];
            std::memcpy(def, b + at - 53 * 4, sizeof def);
            if (def[34]) add_definition(def);
        }
    }
}

// Every program the game could make of a material's part: with an end (one
// of the parts of three instructions), and before it a part for the lights
// or none. (Rare's library, 0x159530: XGraphics puts them one after another,
// only the last instruction marked as the last.)
void Finder::join(std::span<const uint32_t> base) {
    std::vector<uint32_t> words;
    const auto add = [&](std::span<const uint32_t> part) {
        words[words.size() - 1] &= ~1u;
        words.insert(words.end(), part.begin(), part.end());
    };
    for (size_t light = 0; light <= parts_.size(); ++light)
        for (const std::vector<uint32_t>& end : parts_) {
            if (end.size() != 3 * 4) continue;
            const size_t n = (base.size() + end.size() + (light ? parts_[light - 1].size() : 0)) / 4;
            if (n > kMostInstructions) continue;
            words.assign(1, kProgramType | uint32_t(n) << 16);
            words.insert(words.end(), base.begin(), base.end());
            if (light) add(parts_[light - 1]);
            add(end);
            const uint64_t key = hash_bytes(reinterpret_cast<const uint8_t*>(words.data()), words.size() * 4);
            if (!programs_wanted_.contains(key)) continue;
            if (auto p = gfx::vsh::decode(words.data(), words.size(), nullptr)) found_program(key, std::move(*p));
        }
}

std::vector<gfx::PipelineRecipe> Finder::take() {
    std::vector<gfx::PipelineRecipe> out;
    std::erase_if(left_, [&](const Wanted& w) {
        const auto program = programs_.find(w.program);
        const auto setup = setups_.find(w.combiners);
        if (program == programs_.end() || setup == setups_.end()) return false;
        gfx::PipelineRecipe r{w.state, program->second, with_state(setup->second, w.pixels)};
        const uint64_t kind = w.program >> 48;
        const bool hashed = kind != kFixedFunctionKey >> 48 && kind != kPassthroughKey >> 48;
        r.key.vs = w.program ^ uint64_t(w.state.inputs) << 40 ^ uint64_t(hashed);
        r.key.fs = r.setup.hash() ^ 2;
        out.push_back(std::move(r));
        return true;
    });
    return out;
}

// ---------------------------------------------------------------- in a run
namespace {

struct Looking {
    Run run;
    std::thread thread;
    std::atomic<bool> stop{false};
    std::mutex lock;
    std::condition_variable news;
    bool all = false;  // (under the lock, as the rest)
    std::vector<std::vector<uint32_t>> programs;
    std::vector<std::pair<uint64_t, std::vector<uint32_t>>> passthrough;
    std::vector<std::array<uint32_t, kDefWords>> definitions;
};
Looking g_looking;
std::atomic<bool> g_waiting{false}, g_looking_on{false};
std::filesystem::path g_disc, g_cache;
bool g_alone = false;

constexpr size_t kMostBundle = size_t(64) << 20;  // unpacked: the largest is 27 MB
constexpr size_t kBundleHeader = 0x28;

bool read_file(const std::filesystem::path& path, std::vector<uint8_t>& out, size_t most, const std::atomic<bool>& stop, bool alone) {
    std::unique_ptr<std::istream> in = disc_image::open(path);
    if (!in) in = std::make_unique<std::ifstream>(path, std::ios::binary);
    out.clear();
    while (*in && out.size() < most) {
        // The game's own reads first (kernel_io.cpp, warm_disc).
        while (!alone && !stop && game_reading()) std::this_thread::sleep_for(std::chrono::milliseconds(2));
        if (stop) return false;
        const size_t at = out.size(), n = std::min(most - at, size_t(1) << 18);
        out.resize(at + n);
        in->read(reinterpret_cast<char*>(out.data() + at), std::streamsize(n));
        out.resize(at + size_t(in->gcount()));
    }
    return !out.empty();
}

// The scenes' files by the hash of their names.
std::unordered_map<uint64_t, std::filesystem::path> bundles(const std::filesystem::path& disc) {
    std::unordered_map<uint64_t, std::filesystem::path> found;
    const auto add = [&](const std::filesystem::path& file, const std::filesystem::path& root) {
        found.emplace(file_hash(utf8_path(file.lexically_relative(root))), file);
    };
    if (disc_image::covers(disc)) {
        const std::filesystem::path root = disc_image::child(disc, "bundles");
        for (const std::filesystem::path& f : disc_image::files()) add(f, root);
        return found;
    }
    const std::filesystem::path root = existing_any_case(disc / "bundles");
    std::error_code ec;
    for (std::filesystem::recursive_directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec))
        if (std::error_code entry; it->is_regular_file(entry)) add(it->path(), root);
    return found;
}

// What an earlier start found: recipes_header's file, after a line's worth
// of numbers that say for which list and which game, and that it is whole.
struct Kept {
    char magic[8];
    uint64_t of, check;
};
constexpr char kKeptMagic[8] = {'Q', 'I', 'L', 'I', 'N', 'R', 'P', '1'};

uint64_t hash_text(std::string_view s, uint64_t h = 0x9E3779B97F4A7C15ull) { return hash_bytes(reinterpret_cast<const uint8_t*>(s.data()), s.size(), h); }

bool read_kept(const std::filesystem::path& path, uint64_t of, std::vector<gfx::PipelineRecipe>& out) {
    std::ifstream in(path, std::ios::binary);
    const std::string data{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    Kept head;
    if (data.size() < sizeof head) return false;
    std::memcpy(&head, data.data(), sizeof head);
    const std::string_view rest = std::string_view(data).substr(sizeof head);
    if (std::memcmp(head.magic, kKeptMagic, 8) || head.of != of || head.check != hash_text(rest)) return false;
    gfx::RecipesRead read = gfx::read_recipes(rest);
    if (!read.whole || read.damaged) return false;
    out = std::move(read.recipes);
    return true;
}

void write_kept(const std::filesystem::path& path, uint64_t of, const std::vector<std::string>& entries) {
    std::string rest = gfx::recipes_header();
    for (const std::string& e : entries) rest += e;
    Kept head;
    std::memcpy(head.magic, kKeptMagic, 8);
    head.of = of, head.check = hash_text(rest);
    platform::atomic_write(path, std::string(reinterpret_cast<const char*>(&head), sizeof head) + rest);  // (it fails: looked for again)
}

void look() {
    Looking& g = g_looking;
    name_thread("ready pipelines");
    if (!g.run.alone) helper_thread();  // (a scene that is there before it's through waits as it did without)
    const bool trace = std::getenv("QILIN_TRACE_PIPELINES") != nullptr;
    const auto t0 = std::chrono::steady_clock::now();
    const auto seconds = [&] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(); };
    std::string why;
    const std::optional<List> list = read_list(g.run.list, &why);
    if (!list) {
        std::fprintf(stderr, "qilin: the list of the game's pipelines isn't used (%s): they are made as they are drawn with\n", why.c_str());
        return;
    }
    if (list->wanted.empty()) return;
    std::vector<uint8_t> file, unpacked;
    const std::filesystem::path xbe = disc_image::covers(g.run.disc) ? disc_image::child(g.run.disc, "default.xbe") : existing_any_case(g.run.disc / "default.xbe");
    if (!read_file(xbe, file, size_t(32) << 20, g.stop, g.run.alone)) return;
    uint64_t of = hash_bytes(file.data(), std::min<size_t>(file.size(), 4096), hash_text(g.run.list));
    std::vector<gfx::PipelineRecipe> kept;
    bool known = read_kept(g.run.cache, of, kept);
    std::unordered_map<uint64_t, std::filesystem::path> at;
    if (!known) {
        // What was found without some of the files (another edition's, or a
        // copy that lacks them) is good only for as long as they are missing.
        at = bundles(g.run.disc);
        const uint64_t whole = of;
        for (const uint64_t name : list->files)
            if (!at.contains(name)) of = hash_bytes(reinterpret_cast<const uint8_t*>(&name), sizeof name, of);
        known = of != whole && read_kept(g.run.cache, of, kept);
    }
    if (known) {
        if (trace) std::fprintf(stderr, "qilin: %zu of the game's pipelines known from an earlier start\n", kept.size());
        if (!kept.empty() && !g.stop) g.run.give(std::move(kept));
        return;
    }
    Finder finder(*list);
    std::vector<std::string> entries;
    const auto give = [&] {
        std::vector<gfx::PipelineRecipe> found = finder.take();
        if (trace && !found.empty()) std::fprintf(stderr, "qilin: %zu of the game's pipelines found at %.2f s\n", found.size(), seconds());
        for (const gfx::PipelineRecipe& r : found) gfx::append_recipe(entries.emplace_back(), r.key, gfx::recipe_sources(r.program, r.setup));
        if (!found.empty() && !g.stop) g.run.give(std::move(found));
    };
    // What the game assembled so far; true once that is all.
    const auto assembled = [&](bool wait) {
        std::unique_lock<std::mutex> hold(g.lock);
        if (wait) g.news.wait(hold, [&] { return g.stop || g.all; });
        const auto programs = std::exchange(g.programs, {});
        const auto passthrough = std::exchange(g.passthrough, {});
        const auto definitions = std::exchange(g.definitions, {});
        const bool all = g.all;
        hold.unlock();
        for (const auto& words : programs) finder.add_program(words);
        for (const auto& [key, words] : passthrough) finder.add_passthrough(key, words);
        for (const auto& def : definitions) finder.add_definition(def);
        return all;
    };
    finder.look_in(file, true, &g.stop);
    assembled(false);
    give();
    size_t looked = 0;
    bool readable = true;
    const auto look_in_file = [&](const std::filesystem::path& path, Finder& into, std::vector<uint8_t>& packed, std::vector<uint8_t>& plain) {
        if (!read_file(path, packed, kMostBundle, g.stop, g.run.alone) || packed.size() <= kBundleHeader ||
            !Inflater().run(std::span(packed).subspan(kBundleHeader), plain, kMostBundle, &g.stop))
            return false;
        into.look_in(plain, false, &g.stop);
        return true;
    };
    std::vector<std::filesystem::path> files;
    for (const uint64_t name : list->files)
        if (const auto it = at.find(name); it != at.end()) files.push_back(it->second);  // (else another edition's)
    if (g.run.alone) {
        std::mutex lock;
        std::atomic<size_t> next{0};
        const Finder start = finder;
        const auto work = [&] {
            try {
                Finder own = start;
                std::vector<uint8_t> packed, plain;
                for (size_t k; !g.stop && (k = next++) < files.size();) {
                    const bool good = look_in_file(files[k], own, packed, plain);
                    const std::lock_guard<std::mutex> hold(lock);
                    if (!good) {
                        readable = false;
                        continue;
                    }
                    finder.add_found(own);
                    give();
                    ++looked;
                }
            } catch (const std::exception&) {  // no memory left: what is missing is looked for in play
                const std::lock_guard<std::mutex> hold(lock);
                readable = false;
            }
        };
        std::vector<std::thread> others;
        try {
            for (uint32_t k = std::clamp(std::thread::hardware_concurrency() / 2, 1u, 6u); k > 1; --k) others.emplace_back(work);
        } catch (const std::system_error&) {  // no more threads to be had: those there are do it
        }
        work();
        for (std::thread& t : others) t.join();
    } else {
        for (const std::filesystem::path& path : files) {
            if (g.stop) return;
            if (!finder.left()) break;
            if (!look_in_file(path, finder, file, unpacked)) {
                readable = false;
                continue;
            }
            assembled(false);
            give();
            ++looked;
        }
    }
    std::vector<uint8_t>().swap(file), std::vector<uint8_t>().swap(unpacked);
    const double searched = seconds();
    const bool all = assembled(true);
    give();
    if (g.stop) return;
    if (trace)
        std::fprintf(stderr, "qilin: %zu of the game's %zu pipelines found on the disc, in %zu files and %.2f s\n", entries.size(), list->wanted.size(), looked, searched);
    if (all && readable) write_kept(g.run.cache, of, entries);
}

// Nothing here is needed to play: whatever goes wrong (a drive that fails, no
// memory left), the pipelines are made as they are drawn with.
void look_or_leave() {
    try {
        look();
    } catch (const std::exception& e) {
        std::fprintf(stderr, "qilin: the search for the game's pipelines ended early (%s): the rest are made as they are drawn with\n", e.what());
    }
    g_looking_on = false;
}

}  // namespace

void set_folders(std::filesystem::path disc, std::filesystem::path cache, bool alone) { g_disc = std::move(disc), g_cache = std::move(cache), g_alone = alone; }

bool wanted() {
    const char* e = std::getenv("QILIN_NO_READY_PIPELINES");
    return !g_disc.empty() && !(e && *e == '1');
}

void start(std::function<void(std::vector<gfx::PipelineRecipe>)> give) {
    Run run{g_disc, g_cache, shipped_list(), std::move(give), g_alone};
    // QILIN_PIPELINE_LIST=FILE: another list, for whoever gathers one.
    if (const char* e = std::getenv("QILIN_PIPELINE_LIST"); e && *e) {
        std::ifstream in(native_path(e), std::ios::binary);
        run.list.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }
    start(std::move(run));
    // The renderer outlives the thread that gives it pipelines: its own work
    // at the exit, asked for before this, comes after.
    static const bool at_exit = std::atexit(stop) == 0;
    (void)at_exit;
}

void start(Run run) {
    stop();
    Looking& g = g_looking;
    g.run = std::move(run);
    g.stop = false, g.all = false;
    g_waiting = g_looking_on = true;
    try {
        g.thread = std::thread(look_or_leave);
    } catch (const std::system_error&) {  // no thread to be had: each made as it is drawn with
        g_waiting = g_looking_on = false;
    }
}

void note_program(std::span<const uint32_t> words) {
    if (!g_waiting) return;
    std::lock_guard<std::mutex> hold(g_looking.lock);
    g_looking.programs.emplace_back(words.begin(), words.end());
}
void note_passthrough(uint64_t key, std::span<const uint32_t> words) {
    if (!g_waiting) return;
    std::lock_guard<std::mutex> hold(g_looking.lock);
    g_looking.passthrough.emplace_back(key, std::vector<uint32_t>(words.begin(), words.end()));
}
void note_definition(std::span<const uint32_t, kDefWords> def) {
    if (!g_waiting) return;
    std::lock_guard<std::mutex> hold(g_looking.lock);
    std::ranges::copy(def, g_looking.definitions.emplace_back().begin());
}
void made_all() {
    if (!g_waiting.exchange(false)) return;
    {
        std::lock_guard<std::mutex> hold(g_looking.lock);
        g_looking.all = true;
    }
    g_looking.news.notify_all();
}
bool waiting() { return g_waiting; }
bool looking() { return g_looking_on; }

void stop() {
    Looking& g = g_looking;
    g_waiting = false;
    {
        std::lock_guard<std::mutex> hold(g.lock);
        g.stop = true;
    }
    g.news.notify_all();
    if (g.thread.joinable()) g.thread.join();
    g.programs.clear(), g.passthrough.clear(), g.definitions.clear();
    g.run = {};
}

}  // namespace qilin::host::ready
