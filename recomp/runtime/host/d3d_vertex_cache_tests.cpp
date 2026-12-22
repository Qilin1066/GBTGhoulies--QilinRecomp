// Exercise the actual internal stream cache, including GPU-deferred frees,
// without a disc or a test-only API in the runtime. This translation unit
// supplies d3d.cpp's symbols in place of the library's copy.
#include "d3d.cpp"

#include <chrono>
#include <fstream>
#include <iterator>

#define REQUIRE(condition)                                                                        \
    do {                                                                                          \
        if (!(condition)) {                                                                       \
            std::fprintf(stderr, "vertex cache line %d: %s\n", __LINE__, #condition);                \
            return 1;                                                                             \
        }                                                                                         \
    } while (0)

int main() {
    using namespace qilin;
    // Texture packs (no GPU needed): damaged and refused PNG files in the
    // load folder are said in the log and leave the game's texture, without
    // stopping the worker; a good one beside them is still read, its
    // pixels as written.
    {
        namespace fs = std::filesystem;
        const fs::path dir = fs::temp_directory_path() /
                             ("qilin-pack-robustness-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        fs::create_directories(dir);
        gfx::Image good{4, 2, {}};
        for (uint8_t i = 0; i < 32; ++i) good.rgba.push_back(uint8_t(i * 7 + 1));
        const std::string name_good = host::pack_name(4, 2, 1), name_cut = host::pack_name(4, 2, 2), name_empty = host::pack_name(4, 2, 3),
                          name_huge = host::pack_name(4, 2, 4), name_zero = host::pack_name(4, 2, 5);
        REQUIRE(gfx::write_png(utf8_path(dir / name_good), good));
        std::string bytes;
        {
            std::ifstream in(dir / name_good, std::ios::binary);
            bytes.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        }
        REQUIRE(bytes.size() > 40);
        std::ofstream(dir / name_cut, std::ios::binary) << bytes.substr(0, bytes.size() - 20);  // its pixels cut short
        std::ofstream(dir / name_empty, std::ios::binary).flush();
        std::string huge = bytes, zero = bytes;  // the header's width: 16385, then 0
        huge[16] = 0, huge[17] = 0, huge[18] = 0x40, huge[19] = 0x01;
        zero[16] = zero[17] = zero[18] = zero[19] = 0;
        std::ofstream(dir / name_huge, std::ios::binary) << huge;
        std::ofstream(dir / name_zero, std::ios::binary) << zero;
        {
            host::TexturePacks packs;
            packs.configure(dir, {});
            REQUIRE(packs.update());
            for (const std::string* name : {&name_cut, &name_empty, &name_huge, &name_zero, &name_good}) {
                REQUIRE(packs.has(*name));
                REQUIRE(packs.replacement(*name, false) == nullptr);  // asked for
            }
            packs.wait_idle();
            REQUIRE(!packs.update());
            for (const std::string* name : {&name_cut, &name_empty, &name_huge, &name_zero}) REQUIRE(!packs.ready(*name));
            const host::PackImage* p = packs.replacement(name_good, false);
            REQUIRE(p && p->width == 4 && p->height == 2 && p->levels == 1 && p->pixels.size() == 8);
            REQUIRE(std::memcmp(p->pixels.data(), good.rgba.data(), good.rgba.size()) == 0);
        }
        // Past the bytes kept, a replacement drawn is let go at the next
        // update, and read again for a texture that still waits for it; one
        // read but not drawn yet stays.
        {
            host::TexturePacks packs(0);
            packs.configure(dir, {});
            REQUIRE(packs.update());
            REQUIRE(!packs.replacement(name_good, false));
            packs.wait_idle();
            REQUIRE(!packs.update() && packs.ready(name_good));
            REQUIRE(!packs.update() && packs.ready(name_good));  // not drawn yet
            REQUIRE(packs.replacement(name_good, false));
            REQUIRE(!packs.update() && !packs.ready(name_good));  // let go, and asked for again
            packs.wait_idle();
            REQUIRE(!packs.update() && packs.ready(name_good));
            const host::PackImage* again = packs.replacement(name_good, false);
            REQUIRE(again && std::memcmp(again->pixels.data(), good.rgba.data(), good.rgba.size()) == 0);
        }
        std::error_code ec;
        fs::remove_all(dir, ec);
    }
    // A run converted at once is bit for bit each vertex converted alone:
    // floats of every size, both colour orders, the signed and packed kinds.
    {
        std::vector<uint8_t> bytes(64 * 7);
        for (size_t i = 0; i < bytes.size(); ++i) bytes[i] = uint8_t(i * 37 + 11);
        for (uint32_t format : {0x12u, 0x22u, 0x32u, 0x42u, 0x72u, 0x40u, 0x30u, 0x44u, 0x21u, 0x31u, 0x25u, 0x16u}) {
            const uint32_t stride = 28, count = 13;
            std::vector<float> run(count * 4, -7.0f), one(4);
            host::convert_attribute_run(bytes.data() + 3, stride, count, format, run.data());
            for (uint32_t i = 0; i < count; ++i) {
                host::convert_attribute(bytes.data() + 3 + i * stride, format, one.data());
                REQUIRE(std::memcmp(one.data(), &run[i * 4], 16) == 0);
            }
        }
    }
    // The draws taken for projections on the floor (no GPU needed): the
    // state 0x644F0 sets with either of 0x64820's pixel shaders, and
    // nothing that differs from it in one thing.
    {
        gfx::DrawCmd cmd;
        cmd.depth_test = cmd.blend = true, cmd.depth_compare = gfx::Compare::LessEqual;
        gfx::nv2a::CombinerSetup cs{};
        cs.texture_modes = 1, cs.rgb_inputs[0] = 0xC8C40000, cs.alpha_inputs[0] = 0xD8D41010;
        REQUIRE(host::is_floor_projection(4, cmd, cs));
        auto pool = cs;
        pool.texture_modes = 1 | 5 << 5;  // texkill t1
        REQUIRE(host::is_floor_projection(4, cmd, pool));
        for (const int32_t zbias : {0, 1, 8, -4}) REQUIRE(!host::is_floor_projection(zbias, cmd, cs));
        for (int k = 0; k < 7; ++k) {
            auto other = cmd;
            auto ocs = cs;
            if (k == 0) other.depth_test = false;
            if (k == 1) other.depth_write = true;
            if (k == 2) other.blend = false;
            if (k == 3) other.depth_compare = gfx::Compare::Equal;
            if (k == 4) ocs.texture_modes = 1 | 1 << 5;
            if (k == 5) ocs.rgb_inputs[0] = 0xC4C80000;
            if (k == 6) ocs.alpha_inputs[0] = 0;
            REQUIRE(!host::is_floor_projection(4, other, ocs));
        }
        // Without QILIN_FLOOR_PROJECTIONS one is drawn as it is.
        if (!std::getenv("QILIN_FLOOR_PROJECTIONS")) {
            gfx::DrawCmd shown = cmd;
            REQUIRE(host::show_floor_projection(shown) && shown.depth_test && shown.blend && shown.write_mask == 0xF && !shown.fs_code);
        }
    }
    // A capture's first frames are left alone, the others' targets read.
    {
        host::Capture capture;
        REQUIRE(!capture.quiet(100));  // none being made
        capture.log = stderr, capture.until = 100 + host::kCaptureFrames;
        for (uint32_t k = 0; k < host::kCaptureFrames; ++k) REQUIRE(capture.quiet(100 + k) == (k < host::kQuietFrames));
        capture.log = nullptr;
    }
    host::Device d;
    gfx::Config config;
    config.width = 64; config.height = 48; config.validation = true;
    std::string error;
    d.renderer = gfx::Renderer::create(config, &error);
    if (!d.renderer) {
        std::printf("Vertex cache test skipped: %s\n", error.c_str());
        const char* required = std::getenv("QILIN_REQUIRE_VULKAN");
        return required && std::string(required) == "1" ? 1 : 77;
    }
    auto ram = std::make_unique<uint8_t[]>(16u << 20);
    rt::Context c{};
    c.mem = ram.get(); c.mem_size = 16u << 20;
    rt::g_ram_aliases = false;
    std::array<host::Slot, 16> slots{};
    slots[0] = {0, 0, 0x42, 16};  // FLOAT4 positions
    auto stream = [&](uint32_t at, uint32_t count) {
        host::Vertices vertices;
        return host::stream_from_arena(c, d, slots, 0, at, at, 16, count, vertices);
    };
    // A run takes room in the arena only when it's drawn again in a later
    // frame than its first: before that it's converted for its draw alone.
    const uint32_t live_at = 0x1000;
    d.swaps = 0;
    REQUIRE(!stream(live_at, 256));
    REQUIRE(!stream(live_at, 256));  // again in the same frame: still not kept
    d.swaps = 1;
    {
        // From the arena, the guest's positions come with it (issue_draw
        // places flat draws by them: the floats left in `attr` are another draw's).
        host::Vertices vertices;
        REQUIRE(host::stream_from_arena(c, d, slots, 0, live_at, live_at, 16, 256, vertices));
        REQUIRE(vertices.arena[0] != gfx::DrawCmd::kNoArena && vertices.positions == ram.get() + live_at);
        REQUIRE(vertices.position_stride == 16 && vertices.position_format == 0x42);
    }
    REQUIRE(d.runs_admitted == 1 && d.runs_turned_away == 2);
    // Fill the real arena with distinct cached runs, as dynamic meshes do,
    // each seen once in an earlier frame; and small runs, seen once too.
    // 1,024 vertices each, overlapping in guest memory: more than the
    // largest arena (1,048,576 vertices) holds.
    const uint32_t small_at = 12u << 20;
    for (uint32_t a = 0x2000; a < (12u << 20); a += 4096) {
        REQUIRE(!stream(a, 1024));
        REQUIRE(!stream(a, 16));
    }
    for (uint32_t draw = 0; draw < 1024; ++draw) REQUIRE(!stream(small_at + draw * 256, 16));
    d.swaps = 2;
    uint32_t at = 0x2000;
    for (; at < (12u << 20) && stream(at, 1024); at += 4096) {}
    REQUIRE(at < (12u << 20) && d.vertex_runs.size() >= 100);
    // What the large runs leave, filled with small ones.
    for (uint32_t a = 0x2000; a < (12u << 20) && stream(a, 16); a += 4096) {}
    for (uint32_t frame = 3; frame < 7; ++frame) {
        d.swaps = frame;
        // A live cached run still works when the arena has no free space.
        REQUIRE(stream(live_at, 256));
        const auto before = d.vertex_pressure_sweeps;
        for (uint32_t draw = 0; draw < 1024; ++draw) {
            REQUIRE(!stream(small_at + draw * 256, 16));
        }
        const auto sweeps = d.vertex_pressure_sweeps - before;
        if (sweeps > 1) {
            std::fprintf(stderr, "vertex cache: %llu full-cache sweeps in one frame\n", static_cast<unsigned long long>(sweeps));
            return 1;
        }
    }
    // By now the idle runs have been freed, but their space must remain
    // unavailable until the GPU submission retires. It is reusable afterwards.
    (void)d.renderer->read_back_buffer();  // submit and wait for its fence
    ++d.swaps;
    REQUIRE(stream(small_at, 16));
    REQUIRE(stream(live_at, 256));
    // Textures not drawn for long are dropped once their memory holds
    // something else, or were read through a palette; the others stay.
    {
        const auto add = [&](uint64_t key, uint32_t data, uint32_t used, bool palettized) {
            host::Device::CachedTexture& e = host::cached_texture(d, key);
            gfx::TextureData t;
            t.width = t.height = 4, t.rgba.assign(64, 0x80);
            e.id = d.renderer->give_texture(0, std::move(t));
            e.texels.assign(ram.get() + data, ram.get() + data + 64);
            e.sample = host::sample_bytes(e.texels.data(), 64);
            e.data = data, e.used = used, e.palettized = palettized;
            return e.id != 0;
        };
        d.swaps = 5000;
        REQUIRE(add(1, 0xD00000, 0, false) && add(2, 0xD10000, 0, false) && add(3, 0xD20000, 4000, false) && add(4, 0xD30000, 0, true));
        std::memset(ram.get() + 0xD10000, 0x55, 64);  // 2's and 3's memory used for something else
        std::memset(ram.get() + 0xD20000, 0x55, 64);
        for (int swap = 0; swap < 64; ++swap) host::sweep_textures(ram.get(), d);
        REQUIRE(d.textures.contains(1) && !d.textures.contains(2) && d.textures.contains(3) && !d.textures.contains(4));
        REQUIRE(d.textures_dropped > 0 && host::cached_texture(d, 2).id == 0);  // made anew, not found through the small cache
    }
    // A replacement larger than its texture ends at the same size as it.
    {
        const uint32_t was = host::g_texture_state;
        host::g_texture_state = 0x800;
        std::memset(ram.get() + 0x800, 0, 128);
        for (const uint32_t state : {0u, 1u, 2u}) ram[0x800 + 4 * state] = 1;
        for (const uint32_t state : {3u, 4u, 5u}) ram[0x800 + 4 * state] = 2;
        host::Device::CachedTexture t;
        REQUIRE(host::stage_sampler(c, "test", 0, t, 3).max_level == 2);
        t.level_shift = 3;
        REQUIRE(host::stage_sampler(c, "test", 0, t, 3).max_level == 5);
        t.level_shift = -4;
        REQUIRE(host::stage_sampler(c, "test", 0, t, 3).max_level == 0);
        host::g_texture_state = was;
    }
    REQUIRE(d.renderer->validation_errors() == 0);
    std::puts("Vertex arena: runs admitted on a later frame; full: bounded sweeps, live runs retained, deferred space reused");
    return 0;
}
