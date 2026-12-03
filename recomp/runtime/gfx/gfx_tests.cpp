// Renderer tests: clears and presents on whatever Vulkan device there is,
// checked by reading the frames back. Exits 77 (skipped) without Vulkan.
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <utility>

#include "gfx.hpp"
#include "nv2a_shaders.hpp"
#include "texture.hpp"
#include "vsh.hpp"

using namespace qilin;

namespace {
int failures = 0;
#define CHECK(cond)                                                                      \
    do {                                                                                 \
        if (!(cond)) {                                                                   \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                  \
        }                                                                                \
    } while (0)

bool pixel_is(const gfx::Image& im, uint32_t x, uint32_t y, uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    const uint8_t* p = &im.rgba[(size_t(y) * im.width + x) * 4];
    return p[0] == r && p[1] == g && p[2] == b && p[3] == a;
}
// Synthetic readback regressions: lighting, transparent effects, temporary
// depth attachments, texture detail and submission rollover, without a disc.
void graphics_regressions(gfx::Renderer& r, const gfx::Config& cfg) {
    gfx::vsh::Program prog;
    for (const auto& [input, output] : {std::pair{0u, gfx::vsh::kPos}, {3u, gfx::vsh::kD0}, {4u, gfx::vsh::kD1},
                                      {5u, gfx::vsh::kB0}, {6u, gfx::vsh::kB1}, {9u, gfx::vsh::kT0}}) {
        gfx::vsh::Instruction mov{};
        mov.mac = gfx::vsh::Mac::Mov; mov.a.kind = gfx::vsh::Src::Input; mov.a.index = uint8_t(input);
        mov.out_mask = 0xF; mov.out_address = uint8_t(output);
        prog.code.push_back(mov);
    }
    prog.code.back().final = true;
    constexpr uint32_t inputs = 1u | 1u << 3 | 1u << 4 | 1u << 5 | 1u << 6 | 1u << 9;
    const auto vs = gfx::nv2a::vertex_program(prog, inputs);
    std::vector<float> vsu(gfx::nv2a::kVsUniformVec4s * 4, 0), fsu(gfx::nv2a::kFsUniformVec4s * 4, 0);
    vsu[gfx::nv2a::kVsPixels * 4] = vsu[gfx::nv2a::kVsPixels * 4 + 1] = 1;
    vsu[gfx::nv2a::kVsScreen * 4] = 2.0f / cfg.width;
    vsu[gfx::nv2a::kVsScreen * 4 + 1] = 2.0f / cfg.height;
    vsu[gfx::nv2a::kVsScreen * 4 + 2] = 1;
    for (int i = 0; i < 4; ++i) fsu[gfx::nv2a::kFsTexScale * 4 + i] = 1;
    const float positions[3][4] = {{0, 0, .5f, 1}, {128, 0, .5f, 1}, {0, 96, .5f, 1}};
    float front0[4] = {1, 1, 1, 1}, front1[4] = {.75f, .75f, .75f, 1};
    const float back0[4] = {0, 1, 0, .25f}, back1[4] = {0, 0, 1, .5f}, uv[4] = {.5f, .5f, 0, 1};
    const uint32_t reverse[3] = {0, 2, 1};
    const float black[4] = {};
    gfx::DrawCmd d;
    d.vs_key = 10000; d.vs_code = &vs;
    d.inputs = inputs; d.constant_inputs = inputs & ~1u; d.vertex_count = 3;
    d.attributes[0] = &positions[0][0]; d.attributes[3] = front0; d.attributes[4] = front1;
    d.attributes[5] = back0; d.attributes[6] = back1; d.attributes[9] = uv;
    d.vs_uniforms = vsu.data(); d.fs_uniforms = fsu.data(); d.scissor = {0, 0, cfg.width, cfg.height};
    uint64_t key = 10001;
    auto draw = [&](const gfx::nv2a::CombinerSetup& cs) {
        const auto fs = gfx::nv2a::combiners(cs);
        d.fs_key = key++; d.fs_code = &fs;
        if (const char* dir = std::getenv("QILIN_SPV_DIR"))
            if (std::FILE* f = std::fopen((std::string(dir) + "/regression_ps_" + std::to_string(d.fs_key) + ".spv").c_str(), "wb")) {
                std::fwrite(fs.data(), 4, fs.size(), f); std::fclose(f);
            }
        r.draw(d);
    };
    auto check = [&](const gfx::nv2a::CombinerSetup& cs, int wr, int wg, int wb, int wa) {
        r.clear(nullptr, 0, gfx::kClearColor, black, 1, 0); draw(cs);
        const auto im = r.read_back_buffer(); const auto* p = &im.rgba[(5 * im.width + 5) * 4];
        const int want[] = {wr, wg, wb, wa};
        for (int i = 0; i < 4; ++i) {
            if (std::abs(int(p[i]) - want[i]) > 1)
                std::fprintf(stderr, "graphics case %llu channel %d got %u expected %d\n",
                             static_cast<unsigned long long>(d.fs_key), i, p[i], want[i]);
            CHECK(std::abs(int(p[i]) - want[i]) <= 1);
        }
    };
    gfx::nv2a::CombinerSetup cs{};
    cs.combiner_count = 1; cs.rgb_inputs[0] = 0x01200000; cs.rgb_outputs[0] = 0xC00;
    cs.final_abcd = 0x020E0000; cs.final_efgh = 0x1C00;
    for (int i = 0; i < 4; ++i) fsu[gfx::nv2a::kFsC0 * 4 + i] = .75f;
    for (int i = 0; i < 4; ++i) fsu[gfx::nv2a::kFsFinalC1 * 4 + i] = .5f;
    check(cs, 191, 191, 191, 255);
    cs.final_efgh |= 0x80; check(cs, 128, 128, 128, 255);
    cs.rgb_inputs[0] = 0x01E40000; cs.final_abcd = 0xE; cs.final_efgh = 0x1C00;
    for (float& v : front1) v = .25f;
    check(cs, 0, 0, 0, 255);
    cs.final_abcd = 0x020E0000; cs.final_efgh |= 0x20; check(cs, 255, 255, 255, 255);
    cs.final_abcd = 0x20; cs.final_efgh = 0x1E00; check(cs, 255, 255, 255, 0);
    // Transparent effect rectangles must leave the background untouched.
    d.blend = true; d.src_color = gfx::BlendFactor::SrcAlpha; d.dst_color = gfx::BlendFactor::OneMinusSrcAlpha;
    check(cs, 0, 0, 0, 0); d.blend = false;
    cs.final_efgh = 0x20201F00; check(cs, 255, 255, 255, 0);
    cs = {}; cs.two_sided = 1; cs.final_abcd = 4; cs.final_efgh = 0x1400;
    front0[1] = front0[2] = 0;
    check(cs, 255, 0, 0, 255);
    d.indices = reverse; d.index_count = 3; check(cs, 0, 255, 0, 64);
    d.cull = gfx::Cull::Clockwise; check(cs, 0, 255, 0, 64);
    cs.final_abcd = 5; cs.final_efgh = 0x1500; check(cs, 0, 0, 255, 128);
    d.cull = gfx::Cull::CounterClockwise; check(cs, 0, 0, 0, 0);
    d.cull = gfx::Cull::None; cs.two_sided = 0; cs.final_abcd = 4; cs.final_efgh = 0x1400;
    check(cs, 255, 0, 0, 255);

    // A default depth buffer must not reappear when the game unbinds it.
    r.set_render_target(0, gfx::Renderer::kDeviceDepth);
    r.clear(nullptr, 0, gfx::kClearDepth | gfx::kClearStencil, black, .1f, 1);
    d.depth_test = true; check(cs, 0, 0, 0, 0);
    r.set_render_target(0, 0); check(cs, 255, 0, 0, 255);
    const auto depth = r.create_depth_target(cfg.width, cfg.height);
    r.set_render_target(0, depth);
    r.clear(nullptr, 0, gfx::kClearDepth | gfx::kClearStencil, black, .9f, 2);
    check(cs, 255, 0, 0, 255);
    r.set_render_target(0, gfx::Renderer::kDeviceDepth); check(cs, 0, 0, 0, 0);
    d.depth_test = false; d.stencil_test = true; d.stencil_compare = gfx::Compare::Equal; d.stencil_ref = 2;
    r.set_render_target(0, depth); check(cs, 255, 0, 0, 255);
    r.set_render_target(0, gfx::Renderer::kDeviceDepth); check(cs, 0, 0, 0, 0);
    r.set_render_target(0, 0); check(cs, 255, 0, 0, 255);
    d.stencil_test = false;
    // Destroy a currently attached custom depth buffer: subsequent draws
    // must neither retain it nor silently substitute the default buffer.
    r.set_render_target(0, depth); r.destroy_texture(depth);
    d.depth_test = true; check(cs, 255, 0, 0, 255); d.depth_test = false;
    r.set_render_target(0, gfx::Renderer::kDeviceDepth);

    // End and restart attachment passes without changing their layouts.
    // Synchronization validation checks the dependency between the passes.
    const auto scratch = r.create_render_target(cfg.width, cfg.height);
    cs.final_abcd = 1; cs.final_efgh = 0x20001400;
    for (int i = 0; i < 4; ++i) fsu[gfx::nv2a::kFsFinalC0 * 4 + i] = .25f;
    r.clear(nullptr, 0, gfx::kClearColor, black, 1, 0); draw(cs);
    r.set_render_target(scratch, 0); r.clear(nullptr, 0, gfx::kClearColor, black, 1, 0); draw(cs);
    r.set_render_target(0, gfx::Renderer::kDeviceDepth);
    d.blend = true; d.src_color = d.dst_color = gfx::BlendFactor::One;
    d.src_alpha = gfx::BlendFactor::One; d.dst_alpha = gfx::BlendFactor::Zero;
    draw(cs);
    const auto combined = r.read_back_buffer();
    CHECK(std::abs(int(combined.rgba[(5 * combined.width + 5) * 4]) - 128) <= 1);
    d.blend = false; r.destroy_texture(scratch);

    // Texture sets exceed the deliberately small test pool. Uniforms and
    // indexed vertex data must all live in the new slot after a rollover.
    cs = {}; cs.combiner_count = 1; cs.rgb_inputs[0] = 0x01040000; cs.rgb_outputs[0] = 0xC00;
    cs.final_abcd = 0xC; cs.final_efgh = 0x1C00;
    const auto fs = gfx::nv2a::combiners(cs); d.fs_code = &fs; d.fs_key = key++;
    std::vector<uint32_t> textures;
    r.clear(nullptr, 0, gfx::kClearColor, black, 1, 0);
    for (uint32_t i = 0; i < 2 * cfg.descriptor_sets; ++i) {
        gfx::TextureData tex; tex.width = tex.height = 1; tex.rgba = {255, 255, 255, 255};
        textures.push_back(r.create_texture(tex)); d.textures[0] = textures.back();
        d.scissor = {int32_t(i % cfg.width), 5, 1, 1};
        front0[1] = float(i & 1);
        for (int k = 0; k < 4; ++k) fsu[gfx::nv2a::kFsC0 * 4 + k] = (i & 1) ? .75f : .5f;
        r.draw(d);
    }
    const auto im = r.read_back_buffer();
    for (uint32_t x = 0; x < cfg.width; ++x) {
        const auto* p = &im.rgba[(5 * im.width + x) * 4]; const int want = (x & 1) ? 191 : 128;
        CHECK(std::abs(int(p[0]) - want) <= 1);
        CHECK(std::abs(int(p[1]) - ((x & 1) ? want : 0)) <= 1);
        CHECK(p[2] == 0 && p[3] == 255);
    }
    for (const auto tex : textures) r.destroy_texture(tex);
    d.scissor = {0, 0, cfg.width, cfg.height};

    // Each mip is a different solid colour, so sampling the wrong one is
    // observable even with magnification and constant texture coordinates.
    gfx::TextureData tex; tex.width = tex.height = 4; tex.levels = 3;
    for (uint32_t l = 0; l < 3; ++l)
        for (uint32_t i = 0; i < tex.level_width(l) * tex.level_height(l); ++i)
            for (uint32_t ch = 0; ch < 4; ++ch) tex.rgba.push_back(ch == l || ch == 3 ? 255 : 0);
    const auto id = r.create_texture(tex); d.textures[0] = id;
    cs = {}; cs.texture_modes = 1; cs.texture_dims[0] = 2; cs.final_abcd = 8; cs.final_efgh = 0x1800;
    auto& smp = d.samplers[0]; smp.mipmaps = true; smp.max_level = 2; smp.anisotropy = 0;
    for (const uint32_t minimum : {0u, 1u, 2u, 99u}) {
        smp.min_level = minimum;
        check(cs, minimum == 0 ? 255 : 0, minimum == 1 ? 255 : 0, minimum >= 2 ? 255 : 0, 255);
    }
    smp.mipmaps = false; check(cs, 255, 0, 0, 255); r.destroy_texture(id);
    CHECK(r.validation_errors() == 0);
    std::puts("graphics regressions: combiners, back faces, depth/stencil, pass ordering, descriptor rollover and mip limits passed");
}
}  // namespace

int main(int argc, char** argv) {
    // The PNG writer (no GPU needed): a picture with flat, smooth and noisy
    // parts compresses; noise alone is stored at little more than its size;
    // the worker thread writes the same bytes as the direct call, every file
    // done once finish_png_writes returns. (CI decodes nothing; the encoder
    // was checked against zlib's inflate on captured frames.)
    {
        const auto file = [](const std::filesystem::path& p) {
            std::ifstream in(p, std::ios::binary);
            return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        };
        gfx::Image scene{300, 200, {}}, noise{97, 61, {}};
        uint32_t seed = 1;
        const auto next = [&] { return seed = seed * 1664525u + 1013904223u, uint8_t(seed >> 24); };
        for (uint32_t y = 0; y < scene.height; ++y)
            for (uint32_t x = 0; x < scene.width; ++x)
                for (uint8_t v : {uint8_t(y < 50 ? 0 : x), uint8_t(y), uint8_t(y > 150 ? next() : x + y), uint8_t(255)}) scene.rgba.push_back(v);
        for (size_t i = 0; i < size_t(noise.width) * noise.height * 4; ++i) noise.rgba.push_back(next());
        const std::filesystem::path dir = std::filesystem::temp_directory_path() / ("qilin_png_" + std::to_string(seed));
        std::filesystem::create_directories(dir);
        CHECK(gfx::write_png((dir / "scene.png").string(), scene) && gfx::write_png((dir / "noise.png").string(), noise));
        for (int i = 0; i < 4; ++i) gfx::write_png_later((dir / ("later" + std::to_string(i) + ".png")).string(), i % 2 ? noise : scene);
        gfx::finish_png_writes();
        const std::string a = file(dir / "scene.png"), b = file(dir / "noise.png");
        CHECK(a.size() > 8 && a.compare(0, 8, "\x89PNG\r\n\x1A\n") == 0 && a.size() < scene.rgba.size() / 3);
        CHECK(b.size() > noise.rgba.size() && b.size() < noise.rgba.size() + noise.height + 200);
        for (int i = 0; i < 4; ++i) CHECK(file(dir / ("later" + std::to_string(i) + ".png")) == (i % 2 ? b : a));
        CHECK(!gfx::write_png((dir / "none" / "x.png").string(), scene));  // no such folder
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }
    // Vertex programs, before the renderer (no GPU needed): one of the game's
    // shaders as the lifted XGAssembleShader assembles it. Its source:
    //   dp4 r0, v0, c5 / m4x4 oPos, v0, c0 / sge r1.w, r0, c10 / m4x4 oT0, v0, c6 / mul oD0, r1.w, c4
    // The assembler renames r1 (keeping it for the screen-space 1/w), narrows
    // masks and appends the screen-space transform with c-38 and c-37.
    {
        const uint32_t words[] = {
        0x000D2078u, 0x00000000u, 0x00ECA01Bu, 0x0836B800u, 0x28000000u,
        0x00000000u, 0x00EC001Bu, 0x08361800u, 0x20B08800u, 0x00000000u,
        0x00EC201Bu, 0x08363800u, 0x20B04800u, 0x00000000u, 0x00EC401Bu,
        0x08365800u, 0x20902800u, 0x00000000u, 0x00EC601Bu, 0x08367800u,
        0x20901800u, 0x00000000u, 0x018D4000u, 0x05FF5800u, 0x21B00000u,
        0x00000000u, 0x0647401Au, 0xC4355BFFu, 0x10B8E800u, 0x00000000u,
        0x00ECC01Bu, 0x0836D800u, 0x20B08848u, 0x00000000u, 0x00ECE01Bu,
        0x0836F800u, 0x20B04848u, 0x00000000u, 0x00ED001Bu, 0x08371800u,
        0x20A02848u, 0x00000000u, 0x00ED201Bu, 0x08373800u, 0x20A01848u,
        0x00000000u, 0x004C80FFu, 0xB4369800u, 0x20A0F818u, 0x00000000u,
        0x0087601Au, 0xC400286Au, 0xF0B0E801u};
        std::string error;
        const auto p = gfx::vsh::decode(words, sizeof words / 4, &error);
        CHECK(p.has_value() && p->code.size() == 13 && p->code.back().final);
        if (p) {
            const std::string text = gfx::vsh::disassemble(*p);
            CHECK(text == R"(dp4 r0.x, v0, c5
dp4 oPos.x, v0, c0
dp4 oPos.y, v0, c1
dp4 oPos.z, v0, c2
dp4 oPos.w, v0, c3
sge r11.w, r0.x, c10.w
mul oPos.xyz, oPos.xyzz, c-38.xyzz
  + rcc r1.x, oPos.w
dp4 oT0.x, v0, c6
dp4 oT0.y, v0, c7
dp4 oT0.z, v0, c8
dp4 oT0.w, v0, c9
mul oD0, r11.w, c4
mad oPos.xyz, oPos.xyzz, r1.x, c-37.xyzz
)");
            if (text != R"(dp4 r0.x, v0, c5
dp4 oPos.x, v0, c0
dp4 oPos.y, v0, c1
dp4 oPos.z, v0, c2
dp4 oPos.w, v0, c3
sge r11.w, r0.x, c10.w
mul oPos.xyz, oPos.xyzz, c-38.xyzz
  + rcc r1.x, oPos.w
dp4 oT0.x, v0, c6
dp4 oT0.y, v0, c7
dp4 oT0.z, v0, c8
dp4 oT0.w, v0, c9
mul oD0, r11.w, c4
mad oPos.xyz, oPos.xyzz, r1.x, c-37.xyzz
)") std::fprintf(stderr, "%s", text.c_str());
            CHECK(p->code[6].ilu == gfx::vsh::Ilu::Rcc && p->code[6].ilu_temp() == 1);  // the ILU writes r1 beside a MAC
            // The program as SPIR-V; QILIN_SPV_DIR writes it out (for spirv-val).
            const auto spv = gfx::nv2a::vertex_program(*p, 1);
            CHECK(spv.size() > 5 && spv[0] == 0x07230203u);
            if (const char* dir = std::getenv("QILIN_SPV_DIR"))
                if (std::FILE* f = std::fopen((std::string(dir) + "/test_vs.spv").c_str(), "wb")) {
                    std::fwrite(spv.data(), 4, spv.size(), f);
                    std::fclose(f);
                }
        }
        const uint32_t not_vsh[] = {0x12345678u};
        CHECK(!gfx::vsh::decode(not_vsh, 1, &error).has_value());
    }

    // A combiner setup (one stage: r0 = t0 * v0, final r0 with alpha test), as SPIR-V.
    {
        gfx::nv2a::CombinerSetup cs{};
        cs.combiner_count = 1;
        cs.rgb_inputs[0] = 0x08040000u;    // A = t0, B = v0, C = D = 0
        cs.alpha_inputs[0] = 0x18140000u;  // t0.a * v0.a
        cs.rgb_outputs[0] = 0x00C00u;      // sum to r0
        cs.alpha_outputs[0] = 0x00C00u;
        cs.final_abcd = 0x0000000Cu;       // D = r0
        cs.final_efgh = 0x00001C00u;       // G = r0.a
        cs.texture_modes = 1;              // stage 0 PROJECT2D
        cs.texture_dims[0] = 2;
        cs.alpha_func = 0x204;
        CHECK(gfx::nv2a::combiners_unsupported(cs) == nullptr);
        const auto spv = gfx::nv2a::combiners(cs);
        CHECK(spv.size() > 5 && spv[0] == 0x07230203u);
        // D3DTSS_ALPHAKILL: one more OpKill (the alpha test has one) for a stage
        // that samples, none for a stage without a texture mode.
        {
            const auto kills = [](const std::vector<uint32_t>& code) { return std::ranges::count(code, (1u << 16) | 252u); };
            gfx::nv2a::CombinerSetup k = cs;
            k.alpha_kill = 1;
            const auto killing = gfx::nv2a::combiners(k);
            CHECK(kills(killing) == kills(spv) + 1 && k.hash() != cs.hash());
            k.alpha_kill = 2;  // stage 1: no texture mode
            CHECK(kills(gfx::nv2a::combiners(k)) == kills(spv));
        }
        if (const char* dir = std::getenv("QILIN_SPV_DIR"))
            if (std::FILE* f = std::fopen((std::string(dir) + "/test_ps.spv").c_str(), "wb")) {
                std::fwrite(spv.data(), 4, spv.size(), f);
                std::fclose(f);
            }
        // Every texture mode the runtime models, in the arrangements the NV2A
        // allows: bump maps and dependent reads, the dot-product lookups with
        // each dot mapping, and DOT_ZW's depth.
        {
            auto modes = [](std::initializer_list<uint32_t> m) {
                uint32_t v = 0, i = 0;
                for (uint32_t x : m) v |= x << (5 * i++);
                return v;
            };
            struct Case { uint32_t modes, inputs, dims[4]; };
            const Case cases[] = {
                {modes({1, 7, 15, 16}), 1u << 16 | 2u << 20, {2, 2, 2, 2}},   // PROJECT2D, BUMPENVMAP_LUM, DPNDNT_AR, DPNDNT_GB
                {modes({1, 6, 0, 0}), 0, {2, 2, 0, 0}},                       // BUMPENVMAP
                {modes({1, 17, 9, 0}), 0, {2, 0, 2, 0}},                      // DOTPRODUCT, DOT_ST
                {modes({1, 17, 17, 14}), 0, {2, 0, 0, 6}},                    // ... DOT_STR_CUBE
                {modes({1, 17, 17, 13}), 0, {2, 0, 0, 3}},                    // ... DOT_STR_3D
                {modes({1, 17, 11, 12}), 0, {2, 0, 6, 6}},                    // DOT_RFLCT_DIFF, DOT_RFLCT_SPEC
                {modes({1, 17, 10, 0}), 0, {2, 0, 0, 0}},                     // DOT_ZW at stage 2
            };
            int n = 0;
            for (const Case& k : cases) {
                for (uint32_t map = 0; map < 8; ++map) {
                    gfx::nv2a::CombinerSetup m = cs;
                    m.texture_modes = k.modes, m.input_texture = k.inputs, m.dot_mapping = map | map << 4 | map << 8;
                    for (int d = 0; d < 4; ++d) m.texture_dims[d] = uint8_t(k.dims[d]);
                    const char* why = gfx::nv2a::combiners_unsupported(m);
                    if (why) std::fprintf(stderr, "case %d: %s\n", n, why);
                    CHECK(why == nullptr);
                    const auto code = gfx::nv2a::combiners(m);
                    CHECK(code.size() > 5);
                    if (const char* dir = std::getenv("QILIN_SPV_DIR"))
                        if (std::FILE* f = std::fopen((std::string(dir) + "/test_ps_mode" + std::to_string(n) + "_" + std::to_string(map) + ".spv").c_str(), "wb")) {
                            std::fwrite(code.data(), 4, code.size(), f);
                            std::fclose(f);
                        }
                }
                ++n;
            }
            // And what the hardware can't do is named.
            gfx::nv2a::CombinerSetup bad = cs;
            bad.texture_modes = modes({6, 0, 0, 0});  // a bump map at stage 0
            CHECK(gfx::nv2a::combiners_unsupported(bad) != nullptr);
            bad.texture_modes = modes({1, 9, 0, 0});  // DOT_ST without DOTPRODUCT before it
            CHECK(gfx::nv2a::combiners_unsupported(bad) != nullptr);
        }
        // The same as a point sprite, with linear fog: other code, the same checks.
        cs.point_sprite = 1;
        cs.fog_mode = 0x2601;
        const auto sprite = gfx::nv2a::combiners(cs);
        CHECK(sprite.size() > 5 && sprite != spv && cs.hash() != gfx::nv2a::CombinerSetup{}.hash());
        if (const char* dir = std::getenv("QILIN_SPV_DIR"))
            if (std::FILE* f = std::fopen((std::string(dir) + "/test_ps_sprite.spv").c_str(), "wb")) {
                std::fwrite(sprite.data(), 4, sprite.size(), f);
                std::fclose(f);
            }
    }
    // Swizzling: a 4x4 texture interleaves x and y bits, x first.
    CHECK(gfx::swizzle_offset(1, 0, 0, 4, 4, 1) == 1 && gfx::swizzle_offset(0, 1, 0, 4, 4, 1) == 2 &&
          gfx::swizzle_offset(3, 3, 0, 4, 4, 1) == 15 && gfx::swizzle_offset(0, 1, 0, 8, 2, 1) == 2 &&
          gfx::swizzle_offset(4, 0, 0, 8, 2, 1) == 8);

    gfx::Config cfg;
    cfg.width = 64;
    cfg.height = 48;
    cfg.descriptor_sets = 32;
    cfg.validation = true;  // if the layers are installed
    std::string error;
    auto r = gfx::Renderer::create(cfg, &error);
    if (!r) {
        if (failures) {  // the GPU-free checks above still count
            std::fprintf(stderr, "%d check(s) failed\n", failures);
            return 1;
        }
        std::printf("renderer tests skipped: %s\n", error.c_str());
        const char* required = std::getenv("QILIN_REQUIRE_VULKAN");
        return required && std::string(required) == "1" ? 1 : 77;
    }
    std::printf("device: %s\n", r->device_name().c_str());

    // Buffers start black.
    CHECK(pixel_is(r->read_back_buffer(), 0, 0, 0, 0, 0, 0));

    // A whole-buffer clear, then a rectangle (clipped at the edge) over it.
    const float blue[4] = {0, 0, 1, 1}, red[4] = {1, 0, 0, 1};
    r->clear(nullptr, 0, gfx::kClearColor | gfx::kClearDepth | gfx::kClearStencil, blue, 1.0f, 0);
    const gfx::Rect rect{48, 40, 100, 100};
    r->clear(&rect, 1, gfx::kClearColor, red, 1.0f, 0);
    gfx::Image back = r->read_back_buffer();
    CHECK(pixel_is(back, 0, 0, 0, 0, 255, 255));
    CHECK(pixel_is(back, 47, 39, 0, 0, 255, 255));
    CHECK(pixel_is(back, 48, 40, 255, 0, 0, 255));
    CHECK(pixel_is(back, 63, 47, 255, 0, 0, 255));

    // Present flips: the frame becomes the front buffer; the next back buffer is the other one.
    CHECK(r->back_index() == 0 && r->front_index() == 1);
    r->present();
    CHECK(r->frames_presented() == 1 && r->back_index() == 1 && r->front_index() == 0);
    gfx::Image front = r->read_front_buffer();
    CHECK(pixel_is(front, 0, 0, 0, 0, 255, 255) && pixel_is(front, 50, 45, 255, 0, 0, 255));
    CHECK(pixel_is(r->read_back_buffer(), 0, 0, 0, 0, 0, 0));
    const float grey[4] = {0.5f, 0.5f, 0.5f, 1};
    r->clear(nullptr, 0, gfx::kClearColor, grey, 0, 0);
    r->present();
    front = r->read_front_buffer();
    CHECK(pixel_is(front, 10, 10, 128, 128, 128, 255) || pixel_is(front, 10, 10, 127, 127, 127, 255));

    if (argc > 1) CHECK(gfx::write_png(argv[1], front));
    CHECK(r->validation_errors() == 0);
    // A draw: a vertex program (oPos = v0, oD0 = v3) and the final combiner
    // passing v0 through, a triangle over the top-left of the buffer.
    {
        gfx::vsh::Program prog;
        gfx::vsh::Instruction mov_pos;
        mov_pos.mac = gfx::vsh::Mac::Mov;
        mov_pos.a.kind = gfx::vsh::Src::Input;
        mov_pos.a.index = 0;
        mov_pos.out_mask = 0xF;
        mov_pos.out_address = gfx::vsh::kPos;
        gfx::vsh::Instruction mov_d0 = mov_pos;
        mov_d0.a.index = 3;
        mov_d0.out_address = gfx::vsh::kD0;
        mov_d0.final = true;
        prog.code = {mov_pos, mov_d0};
        const auto vs = gfx::nv2a::vertex_program(prog, 0b1001);
        gfx::nv2a::CombinerSetup cs{};
        cs.final_abcd = 0x00000004u;  // D = v0
        cs.final_efgh = 0x00001400u;  // G = v0.a
        const auto fs = gfx::nv2a::combiners(cs);
        const float pos[3][4] = {{0, 0, 0.5f, 1}, {40, 0, 0.5f, 1}, {0, 40, 0.5f, 1}};
        const float col[3][4] = {{0, 1, 0, 1}, {0, 1, 0, 1}, {0, 1, 0, 1}};
        std::vector<float> vsu(gfx::nv2a::kVsUniformVec4s * 4, 0.0f), fsu(gfx::nv2a::kFsUniformVec4s * 4, 0.0f);
        vsu[gfx::nv2a::kVsPixels * 4] = vsu[gfx::nv2a::kVsPixels * 4 + 1] = 1.0f;  // no render-resolution scale, no squeeze
        vsu[gfx::nv2a::kVsScreen * 4 + 0] = 2.0f / float(cfg.width);
        vsu[gfx::nv2a::kVsScreen * 4 + 1] = 2.0f / float(cfg.height);
        vsu[gfx::nv2a::kVsScreen * 4 + 2] = 1.0f;
        gfx::DrawCmd d;
        d.vs_key = 1, d.fs_key = 2, d.vs_code = &vs, d.fs_code = &fs;
        d.inputs = 0b1001;
        d.vertex_count = 3;
        d.attributes[0] = &pos[0][0];
        d.attributes[3] = &col[0][0];
        d.vs_uniforms = vsu.data();
        d.fs_uniforms = fsu.data();
        d.scissor = {0, 0, cfg.width, cfg.height};
        const float black[4] = {0, 0, 0, 1};
        r->clear(nullptr, 0, gfx::kClearColor, black, 1, 0);
        r->draw(d);
        const gfx::Image im = r->read_back_buffer();
        CHECK(pixel_is(im, 5, 5, 0, 255, 0, 255));      // inside the triangle
        CHECK(pixel_is(im, 60, 40, 0, 0, 0, 255));      // outside
        // The vertex unit's 0 × rsq(0) is 0, not NaN: oD0 = v3.x × rsq(v3.x)
        // + v3.y with v3 = (0, 0.5, 0, 0) is 0.5 (IEEE's NaN is no grey).
        {
            gfx::vsh::Instruction rsq{};
            rsq.ilu = gfx::vsh::Ilu::Rsq;
            rsq.c.kind = gfx::vsh::Src::Input;
            rsq.c.index = 3;
            rsq.temp = 1;
            rsq.ilu_temp_mask = 0x8;
            gfx::vsh::Instruction mad = mov_d0;
            mad.mac = gfx::vsh::Mac::Mad;
            for (uint8_t& lane : mad.a.swizzle) lane = 0;
            mad.b.kind = gfx::vsh::Src::Temp;
            mad.b.index = 1;
            for (uint8_t& lane : mad.b.swizzle) lane = 0;
            mad.c = mov_d0.a;
            for (uint8_t& lane : mad.c.swizzle) lane = 1;
            gfx::vsh::Program zero;
            zero.code = {mov_pos, rsq, mad};
            const auto zvs = gfx::nv2a::vertex_program(zero, 0b1001);
            const float zcol[3][4] = {{0, 0.5f, 0, 0}, {0, 0.5f, 0, 0}, {0, 0.5f, 0, 0}};
            gfx::DrawCmd z = d;
            z.vs_key = 0x7A01, z.vs_code = &zvs;
            z.attributes[3] = &zcol[0][0];
            r->clear(nullptr, 0, gfx::kClearColor, black, 1, 0);
            r->draw(z);
            const gfx::Image zi = r->read_back_buffer();
            CHECK(pixel_is(zi, 5, 5, 128, 128, 128, 128) || pixel_is(zi, 5, 5, 127, 127, 127, 127));
        }
        // A texture: a 2x2 checker sampled by PASSTHRU-free PROJECT2D at texel centres.
        gfx::TextureData t;
        t.width = t.height = 2;
        t.rgba = {255, 0, 0, 255, 0, 0, 255, 255, 0, 0, 255, 255, 255, 0, 0, 255};
        const uint32_t tex = r->create_texture(t);
        CHECK(tex != 0);
        r->destroy_texture(tex);
    }

    graphics_regressions(*r, cfg);

    // DXT1, 3 and 5 sampled from their blocks on the GPU (BC1-3) against the
    // CPU decoder: an 8×8 texture of pseudo-random blocks (both DXT1 modes,
    // both DXT5 alpha modes) on an 8×8 square, one pixel a texel.
    if (r && r->takes_blocks()) {
        gfx::vsh::Program prog;
        gfx::vsh::Instruction pos{};
        pos.mac = gfx::vsh::Mac::Mov;
        pos.a.kind = gfx::vsh::Src::Input;
        pos.a.index = 0;
        pos.out_mask = 0xF;
        pos.out_address = gfx::vsh::kPos;
        gfx::vsh::Instruction uv = pos;
        uv.a.index = 9;
        uv.out_address = gfx::vsh::kT0;
        uv.final = true;
        prog.code = {pos, uv};
        const auto vs = gfx::nv2a::vertex_program(prog, 1u | 1u << 9);
        gfx::nv2a::CombinerSetup cs{};
        cs.texture_modes = 1;          // stage 0 PROJECT2D
        cs.texture_dims[0] = 2;
        cs.final_abcd = 0x00000008u;   // D = t0
        cs.final_efgh = 0x00001800u;   // G = t0.a
        const auto fs = gfx::nv2a::combiners(cs);
        const float pos_v[4][4] = {{0, 0, 0.5f, 1}, {8, 0, 0.5f, 1}, {0, 8, 0.5f, 1}, {8, 8, 0.5f, 1}};
        const float uv_v[4][4] = {{0, 0, 0, 1}, {1, 0, 0, 1}, {0, 1, 0, 1}, {1, 1, 0, 1}};
        std::vector<float> vsu(gfx::nv2a::kVsUniformVec4s * 4, 0.0f), fsu(gfx::nv2a::kFsUniformVec4s * 4, 0.0f);
        vsu[gfx::nv2a::kVsPixels * 4] = vsu[gfx::nv2a::kVsPixels * 4 + 1] = 1.0f;  // no render-resolution scale, no squeeze
        vsu[gfx::nv2a::kVsScreen * 4 + 0] = 2.0f / float(cfg.width);
        vsu[gfx::nv2a::kVsScreen * 4 + 1] = 2.0f / float(cfg.height);
        vsu[gfx::nv2a::kVsScreen * 4 + 2] = 1.0f;
        for (uint32_t k = 0; k < 4; ++k) fsu[(gfx::nv2a::kFsTexScale) * 4 + k] = 1;
        uint32_t seed = 12345;
        auto rnd = [&] { seed = seed * 1664525u + 1013904223u; return uint8_t(seed >> 24); };
        const struct { uint32_t code, block; } kinds[] = {{0x0C, 8}, {0x0E, 16}, {0x0F, 16}};
        for (const auto& kd : kinds) {
            gfx::TextureShape shape;
            std::string why;
            CHECK(gfx::texture_shape(kd.code << 8 | 0x20u | 1u << 16 | 3u << 20 | 3u << 24, 0, &shape, &why));
            std::vector<uint8_t> blocks(4 * kd.block);
            for (auto& b : blocks) b = rnd();
            // Both colour orders and, for DXT5, both alpha orders.
            for (uint32_t b = 0; b < 4; ++b) {
                uint8_t* c = &blocks[b * kd.block + (kd.block == 16 ? 8 : 0)];
                const bool c0_first = c[1] > c[3] || (c[1] == c[3] && c[0] > c[2]);
                if (((b & 1) != 0) != c0_first) std::swap(c[0], c[2]), std::swap(c[1], c[3]);
                if (kd.code != 0x0F) continue;  // only DXT5 has the two alpha orders
                const bool a0_first = blocks[b * 16] > blocks[b * 16 + 1];
                if ((((b >> 1) & 1) != 0) != a0_first) std::swap(blocks[b * 16], blocks[b * 16 + 1]);
            }
            // Draws the texture over the square and returns how far its pixels are from `want`.
            auto drawn = [&](uint32_t tex, const gfx::TextureData& want) {
                gfx::DrawCmd d;
                d.vs_key = 900, d.fs_key = 901, d.vs_code = &vs, d.fs_code = &fs;
                d.inputs = 1u | 1u << 9;
                d.vertex_count = 4;
                d.primitive = gfx::Primitive::TriangleStrip;
                d.attributes[0] = &pos_v[0][0];
                d.attributes[9] = &uv_v[0][0];
                d.vs_uniforms = vsu.data();
                d.fs_uniforms = fsu.data();
                d.scissor = {0, 0, cfg.width, cfg.height};
                d.textures[0] = tex;
                d.samplers[0].mag = d.samplers[0].min = gfx::Filter::Nearest;
                const float clear[4] = {0, 0, 0, 0};
                r->clear(nullptr, 0, gfx::kClearColor, clear, 1, 0);
                r->draw(d);
                const gfx::Image im = r->read_back_buffer();
                int worst = 0;
                for (uint32_t y = 0; y < 8; ++y)
                    for (uint32_t x = 0; x < 8; ++x)
                        for (uint32_t ch = 0; ch < 4; ++ch)
                            worst = std::max(worst, std::abs(int(im.rgba[(size_t(y) * im.width + x) * 4 + ch]) - int(want.rgba[(size_t(y) * 8 + x) * 4 + ch])));
                return worst;
            };
            const gfx::TextureData cpu = gfx::decode_texture(shape, blocks.data());
            const uint32_t tex = r->create_texture(gfx::texture_blocks(shape, blocks.data()));
            // The GPU's interpolation may round the thirds, fifths and sevenths
            // differently: BC decoding leaves its precision to the hardware.
            // Mesa's lavapipe is within 2 of the decoder; a GTX 1080 Ti within
            // 4 (DXT1 and DXT3 colours) and 3 (DXT5).
            constexpr int kBcTolerance = 4;
            const int worst = drawn(tex, cpu);
            if (worst > kBcTolerance) std::fprintf(stderr, "DXT format %#x: the GPU's texels differ from the decoder's by up to %d\n", kd.code, worst);
            CHECK(worst <= kBcTolerance);
            // New blocks into the same image (update_texture), then the decoded
            // texels as RGBA, made and updated: exact.
            std::vector<uint8_t> next(blocks.size());
            for (auto& v : next) v = rnd();
            const gfx::TextureData cpu2 = gfx::decode_texture(shape, next.data());
            CHECK(r->update_texture(tex, gfx::texture_blocks(shape, next.data())));
            CHECK(drawn(tex, cpu2) <= kBcTolerance);
            CHECK(!r->update_texture(tex, cpu2));  // another shape (RGBA): refused
            r->destroy_texture(tex);
            const uint32_t plain = r->create_texture(cpu);
            CHECK(drawn(plain, cpu) == 0);
            CHECK(r->update_texture(plain, cpu2));
            CHECK(drawn(plain, cpu2) == 0);
            r->destroy_texture(plain);
            std::printf("DXT format %#x as BC on the GPU: within %d of the decoder\n", kd.code, worst);
        }
    }

    // A depth target packed as the console's D24S8 words (pack_depth): depth
    // 0.25 and stencil 0x5A over it all, then 1.0 and 3 over its left half.
    // 0.25 is 0x400000 in 24 bits: alpha 0x40, red and green 0, blue the
    // stencil; 1.0 is 0xFFFFFF.
    {
        const uint32_t target = r->create_render_target(16, 8), depth = r->create_depth_target(16, 8);
        const uint32_t packed = r->create_render_target(16, 8);
        r->set_render_target(target, depth);
        const float none[4] = {0, 0, 0, 0};
        r->clear(nullptr, 0, gfx::kClearDepth | gfx::kClearStencil, none, 0.25f, 0x5A);
        const gfx::Rect left{0, 0, 8, 8};
        r->clear(&left, 1, gfx::kClearDepth | gfx::kClearStencil, none, 1.0f, 3);
        if (r->pack_depth(depth, packed)) {
            const gfx::Image im = r->read_render_target(packed);
            CHECK(pixel_is(im, 0, 0, 0xFF, 0xFF, 3, 0xFF) && pixel_is(im, 7, 7, 0xFF, 0xFF, 3, 0xFF));
            CHECK(pixel_is(im, 8, 0, 0, 0, 0x5A, 0x40) && pixel_is(im, 15, 7, 0, 0, 0x5A, 0x40));
            // Drawn into again after: packed again, it follows.
            r->set_render_target(target, depth);
            r->clear(nullptr, 0, gfx::kClearDepth | gfx::kClearStencil, none, 1.0f, 0);
            CHECK(r->pack_depth(depth, packed));
            CHECK(pixel_is(r->read_render_target(packed), 12, 4, 0xFF, 0xFF, 0, 0xFF));
            std::printf("depth target packed as D24S8 words\n");
        } else {
            std::printf("depth targets can't be sampled on this device: packing skipped\n");
        }
        r->set_render_target(0, gfx::Renderer::kDeviceDepth);
        r->destroy_texture(packed);
        r->destroy_texture(depth);
        r->destroy_texture(target);
        CHECK(r->validation_errors() == 0);
    }

    if (failures) std::fprintf(stderr, "%d check(s) failed\n", failures);
    else std::printf("all renderer tests passed\n");
    return failures != 0;
}
