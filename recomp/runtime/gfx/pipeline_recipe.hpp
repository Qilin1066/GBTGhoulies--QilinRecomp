// What a draw pipeline is made from, apart from any GPU, driver, resolution
// or setting: the state the renderer keys its pipelines by, and the sources
// its shaders are translated from. The renderer keeps those of the pipelines
// it has made in a file (the pipeline library), and takes others to make
// before a draw needs them (Renderer::make_ahead; host/ready_pipelines.hpp
// finds them). docs/graphics.md, "Pipeline library".
#pragma once

#include <compare>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "nv2a_shaders.hpp"
#include "vsh.hpp"

namespace qilin::gfx {

struct PipelineKey {
    uint64_t vs = 0, fs = 0;
    uint32_t inputs = 0, constant_inputs = 0;
    uint8_t primitive = 0, blend = 0, write_mask = 0, factors[4] = {}, ops[2] = {};
    uint8_t depth = 0;  // the target has a depth-stencil attachment
    auto operator<=>(const PipelineKey&) const = default;
};
struct PipelineRecipe {
    PipelineKey key;
    vsh::Program program;
    nv2a::CombinerSetup setup{};
};

// Whether a key read from a file is one the renderer makes: its numbers go
// to the driver as Vulkan's enums, where one out of range (a damaged file)
// can crash it, at every start again.
bool key_sound(const PipelineKey& k);

// A recipe's shaders' sources as bytes: the vertex program, field by field,
// and the combiners as they are. The same bytes, the same shaders.
std::string recipe_sources(const vsh::Program& p, const nv2a::CombinerSetup& cs);

// The SPIR-V of a recipe's shaders by the keys draws have (PipelineKey::vs and
// ::fs), translated once whoever asks first: the threads that make pipelines
// ahead have mostly been through a scene's shaders before the game draws with
// them, and the game's thread translated each again, a tenth of a scene's
// first frame. One kept for a key whose sources are others isn't used. From
// any thread; throws what nv2a::vertex_program does.
std::vector<uint32_t> vertex_code(uint64_t key, const vsh::Program& p, uint32_t inputs);
std::vector<uint32_t> fragment_code(uint64_t key, const nv2a::CombinerSetup& cs);
struct ShaderCodeCount {
    uint64_t translated = 0, given = 0;  // made anew, and out of those kept
    size_t kept = 0;
};
ShaderCodeCount shader_code_count();

// Recipes as a file: a header (which tells an older layout), then an entry
// for each, its key's fields and its sources with their length.
std::string recipes_header();
void append_recipe(std::string& out, const PipelineKey& k, std::string_view sources);
struct RecipesRead {
    std::vector<PipelineRecipe> recipes;  // in the file's order, each key once
    uint32_t damaged = 0;                 // entries left out: numbers no pipeline can have
    bool older = false;                   // some were written before topology was dynamic, and are put right
    bool whole = false;                   // the header is this layout's and the entries end where the file does
};
RecipesRead read_recipes(std::string_view file);

}  // namespace qilin::gfx
