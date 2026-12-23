#include "pipeline_recipe.hpp"

#include <algorithm>
#include <cstring>
#include <mutex>
#include <set>
#include <type_traits>
#include <unordered_map>
#include <utility>

#include "gfx.hpp"

namespace qilin::gfx {
namespace {

constexpr char kMagic[8] = {'Q', 'I', 'L', 'I', 'N', 'P', 'L', '1'};
constexpr uint32_t kLayout[2] = {34, uint32_t(sizeof(nv2a::CombinerSetup))};  // the key's and the combiners' bytes

void put(std::string& out, const void* v, size_t n) { out.append(static_cast<const char*>(v), n); }

bool read_sources(std::string_view& in, vsh::Program& p, nv2a::CombinerSetup& cs) {
    auto take = [&](void* to, size_t n) {
        if (in.size() < n) return false;
        std::memcpy(to, in.data(), n);
        in.remove_prefix(n);
        return true;
    };
    uint32_t count = 0;
    if (!take(&p.header, 4) || !take(&count, 4) || count > 136) return false;
    p.code.assign(count, {});
    for (vsh::Instruction& i : p.code) {
        uint8_t b[2 + 3 * 7 + 10];
        if (!take(b, sizeof b)) return false;
        const uint8_t* q = b;
        i.mac = vsh::Mac(*q++), i.ilu = vsh::Ilu(*q++);
        for (vsh::Operand* o : {&i.a, &i.b, &i.c}) {
            o->kind = vsh::Src(*q++), o->index = *q++;
            for (uint8_t& k : o->swizzle) k = *q++;
            o->negate = *q++ != 0;
            for (uint8_t k : o->swizzle)
                if (k > 3) return false;
        }
        if (i.mac > vsh::Mac::Arl || i.ilu > vsh::Ilu::Lit) return false;
        i.constant = *q++, i.relative = *q++ != 0, i.temp = *q++, i.mac_temp_mask = *q++, i.ilu_temp_mask = *q++, i.out_mask = *q++;
        i.out_is_const = *q++ != 0, i.out_address = *q++, i.out_from_ilu = *q++ != 0, i.final = *q++ != 0;
    }
    if (!take(&cs, sizeof cs)) return false;
    for (uint8_t d : cs.texture_dims)
        if (d != 0 && d != 2 && d != 3 && d != 6) return false;
    return nv2a::combiners_unsupported(cs) == nullptr;
}

}  // namespace

bool key_sound(const PipelineKey& k) {
    const bool blend = std::ranges::all_of(k.factors, [](uint8_t v) { return v <= uint8_t(BlendFactor::SrcAlphaSaturate); }) &&
                       std::ranges::all_of(k.ops, [](uint8_t v) { return v <= uint8_t(BlendOp::Max); });
    return k.primitive <= uint8_t(Primitive::TriangleStrip) && k.blend <= 1 && k.depth <= 1 && k.write_mask <= 0xF && blend && k.inputs <= 0xFFFF &&
           !(k.constant_inputs & ~k.inputs);
}

std::string recipe_sources(const vsh::Program& p, const nv2a::CombinerSetup& cs) {
    std::string out;
    const uint32_t count = uint32_t(p.code.size());
    put(out, &p.header, 4), put(out, &count, 4);
    for (const vsh::Instruction& in : p.code) {
        out += char(in.mac), out += char(in.ilu);
        for (const vsh::Operand* o : {&in.a, &in.b, &in.c}) {
            out += char(o->kind), out += char(o->index);
            for (uint8_t k : o->swizzle) out += char(k);
            out += char(o->negate);
        }
        for (uint8_t v : {in.constant, uint8_t(in.relative), in.temp, in.mac_temp_mask, in.ilu_temp_mask, in.out_mask, uint8_t(in.out_is_const),
                          in.out_address, uint8_t(in.out_from_ilu), uint8_t(in.final)})
            out += char(v);
    }
    static_assert(std::is_trivially_copyable_v<nv2a::CombinerSetup>);
    put(out, &cs, sizeof cs);
    return out;
}

void Renderer::make_ahead(std::vector<PipelineRecipe>) {}

namespace {

// (The game has some 600 of both kinds, 4 MB; past the most, which only other
// settings and texture kinds without end could reach, none is added.)
struct ShaderCodes {
    struct Kept {
        std::string sources;
        std::vector<uint32_t> code;
    };
    static constexpr size_t kMost = 4096;
    std::mutex lock;
    std::unordered_map<uint64_t, Kept> kept;
    uint64_t translated = 0, given = 0;

    template <class Make>
    std::vector<uint32_t> get(uint64_t key, std::string sources, Make make) {
        {
            const std::lock_guard<std::mutex> hold(lock);
            if (const auto it = kept.find(key); it != kept.end() && it->second.sources == sources) return ++given, it->second.code;
        }
        std::vector<uint32_t> code = make();  // (without the lock: two threads at one shader both make it)
        const std::lock_guard<std::mutex> hold(lock);
        ++translated;
        if (kept.size() < kMost) kept.try_emplace(key, Kept{std::move(sources), code});
        return code;
    }
};
ShaderCodes& shader_codes() {
    static ShaderCodes* const codes = new ShaderCodes;  // never destroyed: the renderer's threads may outlast the statics
    return *codes;
}

}  // namespace

std::vector<uint32_t> vertex_code(uint64_t key, const vsh::Program& p, uint32_t inputs) {
    std::string sources = recipe_sources(p, {});
    put(sources, &inputs, sizeof inputs);
    return shader_codes().get(key, std::move(sources), [&] { return nv2a::vertex_program(p, inputs); });
}

std::vector<uint32_t> fragment_code(uint64_t key, const nv2a::CombinerSetup& cs) {
    return shader_codes().get(key, recipe_sources({}, cs), [&] { return nv2a::combiners(cs); });
}

ShaderCodeCount shader_code_count() {
    ShaderCodes& codes = shader_codes();
    const std::lock_guard<std::mutex> hold(codes.lock);
    return {codes.translated, codes.given, codes.kept.size()};
}

std::string recipes_header() {
    std::string out(kMagic, sizeof kMagic);
    put(out, kLayout, sizeof kLayout);
    return out;
}

void append_recipe(std::string& out, const PipelineKey& k, std::string_view sources) {
    put(out, &k.vs, 8), put(out, &k.fs, 8), put(out, &k.inputs, 4), put(out, &k.constant_inputs, 4);
    const uint8_t bytes[10] = {k.primitive, k.blend, k.write_mask, k.factors[0], k.factors[1], k.factors[2], k.factors[3], k.ops[0], k.ops[1], k.depth};
    put(out, bytes, sizeof bytes);
    const uint32_t n = uint32_t(sources.size());
    put(out, &n, 4);
    out += sources;
}

RecipesRead read_recipes(std::string_view in) {
    RecipesRead read;
    const std::string header = recipes_header();
    if (!in.starts_with(header)) return read;
    in.remove_prefix(header.size());
    std::set<PipelineKey> seen;
    while (!in.empty()) {
        PipelineRecipe e;
        PipelineKey& k = e.key;
        uint8_t b[10];
        uint32_t n = 0;
        if (in.size() < 38) return read;
        std::memcpy(&k.vs, in.data(), 8), std::memcpy(&k.fs, in.data() + 8, 8);
        std::memcpy(&k.inputs, in.data() + 16, 4), std::memcpy(&k.constant_inputs, in.data() + 20, 4);
        std::memcpy(b, in.data() + 24, 10), std::memcpy(&n, in.data() + 34, 4);
        in.remove_prefix(38);
        k.primitive = b[0], k.blend = b[1], k.write_mask = b[2], k.factors[0] = b[3], k.factors[1] = b[4], k.factors[2] = b[5];
        k.factors[3] = b[6], k.ops[0] = b[7], k.ops[1] = b[8], k.depth = b[9];
        if (in.size() < n || k.primitive > uint8_t(Primitive::TriangleStrip)) return read;
        // Written before topology was dynamic: a strip's is its list's now.
        const Primitive p = Primitive(k.primitive);
        if (p == Primitive::LineStrip || p == Primitive::TriangleStrip)
            k.primitive = uint8_t(p == Primitive::LineStrip ? Primitive::Lines : Primitive::Triangles), read.older = true;
        std::string_view src = in.substr(0, n);
        in.remove_prefix(n);
        if (!key_sound(k) || !read_sources(src, e.program, e.setup) || !src.empty()) ++read.damaged;
        else if (seen.insert(k).second) read.recipes.push_back(std::move(e));
    }
    read.whole = true;
    return read;
}

}  // namespace qilin::gfx
