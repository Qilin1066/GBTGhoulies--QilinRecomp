// The pipelines this game is known to draw with, made before it does: the
// first visit to a room waited for every one it brought (docs/graphics.md,
// "Pipelines made before they are drawn with").
//
// The list that comes with the runtime (ready_pipelines.inc) holds nothing of
// the game's: for each pipeline a hash of its vertex program, one of its
// register combiners, and the renderer's own state. The programs and the
// combiners themselves are looked for on the player's disc by those hashes:
// in the executable, in the scenes' files, and among what the game assembles
// as it starts. A vertex program is mostly not on the disc whole: the game
// puts a material's own part, one for the lights and one that ends it one
// after another when it first draws them so, and the same is done here.
#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "pipeline_recipe.hpp"

namespace qilin::host::ready {

// A pixel shader definition's registers (D3DPIXELSHADERDEF, 0x39 dwords).
inline constexpr size_t kDefWords = 0x39;

// What decides a draw's pixel shader besides its definition.
struct PixelState {
    uint16_t alpha_func = 0, fog_mode = 0;
    std::array<uint8_t, 4> dims{};
    uint8_t alpha_kill = 0, point_sprite = 0, two_sided = 0;
    uint8_t specular = 0;  // added by the final combiner D3D sets where the definition has none
    auto operator<=>(const PixelState&) const = default;
};
struct Wanted {
    // The vertex program: the renderer's key without the vertex inputs' part.
    // The hash of its words, or for D3D's own programs which of them it is.
    uint64_t program = 0;
    uint64_t combiners = 0;  // combiners_hash
    PixelState pixels;
    gfx::PipelineKey state;  // (vs and fs left 0: they follow from the rest)
    auto operator<=>(const Wanted&) const = default;
};
struct List {
    std::vector<uint64_t> files;  // the scenes' files worth looking in, the most useful first (file_hash)
    std::vector<Wanted> wanted;   // sorted, each once
};

// The list as text, and back: a line each, the number of lines last. Null
// for anything not written so (cut short, damaged, another version's), and
// why. Written the same way whatever order it was gathered in.
std::string write_list(const List& list);
std::optional<List> read_list(std::string_view text, std::string* why);
// The one that comes with the runtime.
std::string shipped_list();

uint64_t file_hash(std::string_view path_in_bundles);  // "aid_script/….bnl", in any case
uint64_t program_hash(std::span<const uint32_t> words);  // with their header, whatever its type

// A recipe as the list has it (the shadows' softness and strength left out:
// those are settings), and what the settings make of one: a character's
// shadow drawn with another shader than the game's.
Wanted describe(const gfx::PipelineRecipe& r);
std::vector<gfx::PipelineRecipe> with_shadow_look(std::vector<gfx::PipelineRecipe> recipes, uint32_t softness, uint32_t strength);

class Finder {
public:
    explicit Finder(const List& list);
    // Everything in some bytes of the disc's that could be a program, a part
    // of one, or a definition. `executable`: the game's, whose programs
    // are the parts for the lights and the ends.
    void look_in(std::span<const uint8_t> bytes, bool executable, const std::atomic<bool>* stop = nullptr);
    void add_program(std::span<const uint32_t> words);                     // one the game assembled
    void add_passthrough(uint64_t key, std::span<const uint32_t> words);  // D3D's own, by the renderer's key
    void add_definition(std::span<const uint32_t, kDefWords> def);
    // The recipes found whole since the last call, in the list's order.
    std::vector<gfx::PipelineRecipe> take();
    size_t left() const { return left_.size(); }
    // What another found, a copy of this one that looked in another file at the same time.
    void add_found(const Finder& other);
    size_t programs_found() const { return programs_.size(); }
    size_t combiners_found() const { return setups_.size(); }
    // (For the tool that chooses the files.) What was found since the last call, by its hash.
    std::vector<uint64_t> news() { return std::exchange(news_, {}); }

private:
    void found_program(uint64_t key, gfx::vsh::Program program);
    void add_setup(const gfx::nv2a::CombinerSetup& cs);
    void join(std::span<const uint32_t> base);
    std::vector<Wanted> left_;
    std::unordered_set<uint64_t> programs_wanted_, combiners_wanted_;
    std::unordered_map<uint64_t, gfx::vsh::Program> programs_;
    std::unordered_map<uint64_t, gfx::nv2a::CombinerSetup> setups_;  // the definitions' part
    std::unordered_set<uint64_t> seen_;               // the parts, by hash
    std::vector<std::vector<uint32_t>> bases_, parts_;  // without headers
    std::vector<uint64_t> news_;
};

// ---- In a run.
struct Run {
    std::filesystem::path disc;   // the game's folder
    std::filesystem::path cache;  // where what was found is kept: later starts needn't look again
    std::string list;
    std::function<void(std::vector<gfx::PipelineRecipe>)> give;  // called on the thread that looks
    bool alone = false;  // nobody plays meanwhile (--prepare-shaders): several files at once, and nothing stood aside for
};
// Where to look and keep, before the device is made; empty: nothing is done.
void set_folders(std::filesystem::path disc, std::filesystem::path cache, bool alone = false);
bool wanted();  // set_folders was called, and QILIN_NO_READY_PIPELINES isn't 1
void start(std::function<void(std::vector<gfx::PipelineRecipe>)> give);
void start(Run run);
// What the game made as it started, from its own thread; `made_all` once
// there is no more to come.
void note_program(std::span<const uint32_t> words);
void note_passthrough(uint64_t key, std::span<const uint32_t> words);
void note_definition(std::span<const uint32_t, kDefWords> def);
void made_all();
bool waiting();  // made_all is still to come
bool looking();  // the thread is still at it
void stop();     // and waits for the thread

}  // namespace qilin::host::ready
