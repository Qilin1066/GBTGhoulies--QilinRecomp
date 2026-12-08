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
    // Fill the real arena with distinct cached runs, as dynamic meshes do.
    uint32_t at = 0x1000;
    for (; at < (12u << 20) && stream(at, 256); at += 4096) {}
    REQUIRE(at < (12u << 20) && d.vertex_runs.size() >= 100);
    const uint32_t live_at = 0x1000;
    for (uint32_t frame = 0; frame < 4; ++frame) {
        d.swaps = frame;
        // A live cached run still works when the arena has no free space.
        REQUIRE(stream(live_at, 256));
        const auto before = d.vertex_pressure_sweeps;
        for (uint32_t draw = 0; draw < 1024; ++draw) {
            REQUIRE(!stream(at + draw * 256, 16));
        }
        const auto sweeps = d.vertex_pressure_sweeps - before;
        if (sweeps > 1) {
            std::fprintf(stderr, "vertex cache: %llu full-cache sweeps in one frame\n", static_cast<unsigned long long>(sweeps));
            return 1;
        }
    }
    // At frame 3 the idle runs have been freed, but their space must remain
    // unavailable until the GPU submission retires. It is reusable afterwards.
    (void)d.renderer->read_back_buffer();  // submit and wait for its fence
    ++d.swaps;
    REQUIRE(stream(at, 16));
    REQUIRE(stream(live_at, 256));
    std::puts("Full vertex arena: bounded sweeps, live runs retained, deferred space reused");
    return 0;
}
