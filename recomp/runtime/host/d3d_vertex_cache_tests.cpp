// Exercise the actual internal stream cache, including GPU-deferred frees,
// without a disc or a test-only API in the runtime. This translation unit
// supplies d3d.cpp's symbols in place of the library's copy.
#include "d3d.cpp"

#define REQUIRE(condition)                                                                        \
    do {                                                                                          \
        if (!(condition)) {                                                                       \
            std::fprintf(stderr, "vertex cache line %d: %s\n", __LINE__, #condition);                \
            return 1;                                                                             \
        }                                                                                         \
    } while (0)

int main() {
    using namespace qilin;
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
    REQUIRE(stream(live_at, 256));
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
    std::puts("Vertex arena: runs admitted on a later frame; full: bounded sweeps, live runs retained, deferred space reused");
    return 0;
}
