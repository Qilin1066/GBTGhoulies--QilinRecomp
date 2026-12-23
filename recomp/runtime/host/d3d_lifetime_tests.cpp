// Exercise the host Direct3D device lifetime with real Vulkan, synthetic guest
// RAM and three no-op lifted startup helpers. No disc, drawing or game code.
#include "../../tests/temp_folder.hpp"
#include "host.hpp"
#include "gfx.hpp"
#include "path.hpp"
#include <array>
#include <bit>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <memory>
#include <string>
namespace {
void fvf(qilin::rt::Context& c) { qilin::host::ret(c, 0, 4); }
void targets(qilin::rt::Context& c) { qilin::host::ret(c, 0, 8); }
void defaults(qilin::rt::Context& c) { qilin::host::ret(c, 0, 0); }
void one_argument(qilin::rt::Context& c) { qilin::host::ret(c, 0, 4); }
}
int main() {
    using namespace qilin;
    host::use_test_build_tables();  // no lifted build: made-up addresses for what the replacements look up
    gfx::Config probe;
    probe.width = 64; probe.height = 48; probe.validation = true;
    std::string error;
    auto renderer = gfx::Renderer::create(probe, &error);
    if (!renderer) {
        std::printf("Direct3D lifecycle test skipped: %s\n", error.c_str());
        const char* required = std::getenv("QILIN_REQUIRE_VULKAN");
        return required && std::string(required) == "1" ? 1 : 77;
    }
    renderer.reset();
    auto ram = std::make_unique<uint8_t[]>(16 * 1024 * 1024);
    rt::Context context{};
    context.mem = ram.get(); context.mem_size = 16 * 1024 * 1024; context.esp = 0x10000;
    rt::g_ram_aliases = false;
    host::vm().init(ram.get(), 0x600000, 0xe00000);
    host::virtual_memory().init(nullptr, 0, 0);
    host::set_memory_map({16 * 1024 * 1024});
    const auto dir = qilin::test::temp_place("qilin-d3d-lifetime");
    std::filesystem::remove_all(dir); std::filesystem::create_directories(dir);
    host::D3dConfig config;
    config.pipeline_cache = utf8_path(dir / "cache.bin");
    host::register_d3d(config);
    host::register_hle(0x1739f0, "fixture FVF initialisation", fvf);
    host::register_hle(0x174170, "fixture target initialisation", targets);
    host::register_hle(0x179fe0, "fixture state initialisation", defaults);
    // What SetRenderTarget calls of D3D's own: the surfaces' internal
    // references, the depth format, the multisample scale, the viewport.
    for (const uint32_t helper : {0x175970u, 0x175B90u, 0x174080u, 0x1715E0u}) host::register_hle(helper, "fixture D3D helper", one_argument);
    for (const uint32_t helper : {0x17B080u, 0x17AF60u}) host::register_hle(helper, "fixture D3D helper", targets);
    host::register_hle(0x171F40, "fixture viewport", defaults);
    const auto* create = host::xdk_symbol("Direct3D_CreateDevice");
    if (!create) return 1;
    std::array<uint32_t, 17> presentation{};
    presentation[0] = 64; presentation[1] = 48;
    presentation[2] = 0x12; presentation[3] = 1; // linear A8R8G8B8
    presentation[12] = 1;
    for (int attempt = 0; attempt < 2; ++attempt) {
        // The second device 70 wide: 280 bytes a row, not a whole number of
        // the Size word's 64-byte pitch units.
        presentation[0] = attempt ? 70 : 64;
        std::memcpy(ram.get() + 0x2000, presentation.data(), sizeof(presentation));
        host::call_guest(context, create->address, {0, 0, 0, 0, 0x2000, 0x3000});
        if (context.eax) return 1;
        {
            // Each frame buffer's Size word: its sides, and a pitch that
            // holds a row (rounded up to 64 bytes, as D3D lays them out).
            uint32_t buffer = 0, size = 0;
            for (uint32_t i = 0; i < 2; ++i) {
                std::memcpy(&buffer, ram.get() + 0x181E10 + 0x1A04 + 4 * i, 4);
                if (!buffer || buffer + 20 > 16u * 1024 * 1024) return 1;
                std::memcpy(&size, ram.get() + buffer + 16, 4);
                const uint32_t width = (size & 0xFFF) + 1, height = (size >> 12 & 0xFFF) + 1, pitch = ((size >> 24) + 1) * 64;
                if (width != presentation[0] || height != presentation[1] || pitch < width * 4 || pitch % 64 || pitch >= width * 4 + 64) {
                    std::printf("frame buffer %u: %ux%u, pitch %u, for a %ux%u device\n", i, width, height, pitch, presentation[0], presentation[1]);
                    return 1;
                }
            }
        }
        // Exercise the native viewport setter against a synthetic surface.
        // Origins outside a temporary target and overflowing extents must
        // yield an empty/clipped viewport, never enormous unsigned sizes.
        const auto* viewport = host::xdk_symbol("D3DDevice_SetViewport");
        if (!viewport) return 1;
        const auto read32 = [&](uint32_t a) { uint32_t v; std::memcpy(&v, ram.get() + a, 4); return v; };
        const auto write32 = [&](uint32_t a, uint32_t v) { std::memcpy(ram.get() + a, &v, 4); };
        constexpr uint32_t dev = 0x181E10, surface = 0x4000, vp = 0x5000;
        const uint32_t saved = read32(dev + 0x19F4);
        write32(surface + 12, 0x12u << 8);
        write32(surface + 16, 63u | 47u << 12);
        write32(dev + 0x19F4, surface);
        struct ViewCase { uint32_t x, y, w, h, cx, cy, cw, ch; };
        for (const auto& v : {ViewCase{0, 0, 64, 48, 0, 0, 64, 48},
                              {60, 45, 20, 20, 60, 45, 4, 3},
                              {100, 100, 8, 8, 64, 48, 0, 0},
                              {1, 1, UINT32_MAX, UINT32_MAX, 1, 1, 63, 47},
                              {UINT32_MAX, UINT32_MAX, 2, 2, 64, 48, 0, 0},
                              {32, 24, 0, 0, 32, 24, 0, 0}}) {
            const std::array<uint32_t, 6> values{v.x, v.y, v.w, v.h, 0, 0x3F800000};
            std::memcpy(ram.get() + vp, values.data(), sizeof(values));
            host::call_guest(context, viewport->address, {vp});
            if (read32(dev + 0xED0) != v.cx || read32(dev + 0xED4) != v.cy ||
                read32(dev + 0xED8) != v.cw || read32(dev + 0xEDC) != v.ch ||
                read32(dev + 0xEE0) != 0 || read32(dev + 0xEE4) != 0x3F800000) return 1;
        }
        // CopyRects through guest memory: a rectangle of a swizzled 4x4
        // A8R8G8B8 surface to a point in a linear 8x4 one (pitch 64), nothing
        // else written; then that linear surface whole into another linear
        // one (the row-by-row way).
        {
            const auto* copy = host::xdk_symbol("D3DDevice_CopyRects");
            if (!copy) return 1;
            constexpr uint32_t from = 0x5400, to = 0x5420, whole = 0x5440, rect = 0x5480, point = 0x5490;
            constexpr uint32_t from_data = 0x6000, to_data = 0x7000, whole_data = 0x7800;
            std::memset(ram.get() + 0x5400, 0, 0x100);
            std::memset(ram.get() + 0x6000, 0, 0x2000);
            const auto swizzled = [](uint32_t x, uint32_t y) { return (x & 1) | (y & 1) << 1 | (x & 2) << 1 | (y & 2) << 2; };
            write32(from + 4, from_data), write32(from + 12, 0x06u << 8 | 2u << 4 | 2u << 20 | 2u << 24);
            for (uint32_t y = 0; y < 4; ++y)
                for (uint32_t x = 0; x < 4; ++x) write32(from_data + 4 * swizzled(x, y), 0xA0000000u | y << 8 | x);
            for (const uint32_t s : {to, whole}) {
                write32(s + 4, s == to ? to_data : whole_data), write32(s + 12, 0x12u << 8 | 2u << 4), write32(s + 16, 7u | 3u << 12);
            }
            write32(rect, 1), write32(rect + 4, 1), write32(rect + 8, 3), write32(rect + 12, 3);
            write32(point, 4), write32(point + 4, 1);
            host::call_guest(context, copy->address, {from, rect, 1, to, point});
            if (context.eax) return 1;
            for (uint32_t y = 0; y < 4; ++y)
                for (uint32_t x = 0; x < 8; ++x) {
                    const bool inside = x >= 4 && x < 6 && y >= 1 && y < 3;
                    const uint32_t want = inside ? 0xA0000000u | y << 8 | (x - 3) : 0;
                    if (read32(to_data + 64 * y + 4 * x) != want) {
                        std::printf("CopyRects: (%u, %u) is %08X, not %08X\n", x, y, read32(to_data + 64 * y + 4 * x), want);
                        return 1;
                    }
                }
            host::call_guest(context, copy->address, {to, 0, 0, whole, 0});
            if (context.eax || std::memcmp(ram.get() + to_data, ram.get() + whole_data, 256) != 0) return 1;
        }
        // Projection × Viewport uses the clipped viewport size, D3D's
        // supersampling scale and depth range, with translation in row four.
        const auto* get_matrix = host::xdk_symbol("D3DDevice_GetProjectionViewportMatrix");
        const auto* set_transform = host::xdk_symbol("D3DDevice_SetTransform");
        if (!get_matrix || !set_transform) return 1;
        constexpr uint32_t matrix = 0x5100;
        const std::array<float, 16> projection{2, 0, 0, 0, 0, 3, 0, 0, 0, 0, 2, 1, 0, 0, -4, 0};
        std::memcpy(ram.get() + matrix, projection.data(), sizeof(projection));
        host::call_guest(context, set_transform->address, {1, matrix});
        const std::array<uint32_t, 6> view{8, 4, 32, 24, 0x3E800000, 0x3F400000};
        std::memcpy(ram.get() + vp, view.data(), sizeof(view));
        host::call_guest(context, viewport->address, {vp});
        write32(dev + 0x958, std::bit_cast<uint32_t>(2.0f));
        write32(dev + 0x95C, std::bit_cast<uint32_t>(1.0f));
        write32(dev + 0x944, std::bit_cast<uint32_t>(16.0f));
        write32(0x181DAC, 1);
        auto check_projection = [&](const std::array<float, 16>& expected) {
            host::call_guest(context, get_matrix->address, {matrix});
            for (uint32_t i = 0; i < expected.size(); ++i)
                if (std::bit_cast<float>(read32(matrix + 4 * i)) != expected[i]) return false;
            return true;
        };
        if (!check_projection({64, 0, 0, 0, 0, -36, 0, 0, 32, 12, 20, 1, 0, 0, -32, 0})) return 1;
        write32(0x181DAC, 2);  // The projection has far w = 4, so w scale is 16 / 4.
        if (!check_projection({256, 0, 0, 0, 0, -144, 0, 0, 128, 48, 80, 4, 0, 0, -128, 0})) return 1;
        // GetRenderTarget2 and GetDepthStencilSurface2 give what
        // SetRenderTarget last set, with a reference added: the game takes
        // them before each character's silhouette and sets them back after,
        // so the back buffer given in place of a texture sent the shadow, and
        // the rest of the scene, to the back buffer.
        {
            const auto* set = host::xdk_symbol("D3DDevice_SetRenderTarget");
            const auto* get_target = host::xdk_symbol("D3DDevice_GetRenderTarget2");
            const auto* get_depth = host::xdk_symbol("D3DDevice_GetDepthStencilSurface2");
            if (!set || !get_target || !get_depth) return 1;
            constexpr uint32_t scene = 0x5500, scene_depth = 0x5520, silhouette = 0x5540, kSurface = 0x00050001;
            std::memset(ram.get() + scene, 0, 0x60);
            for (const uint32_t s : {scene, scene_depth, silhouette}) write32(s, kSurface);
            const uint32_t saved_depth = read32(dev + 0x19F8);
            const auto answers = [&](uint32_t target, uint32_t depth) {
                const uint32_t refs = read32(target), depth_refs = depth ? read32(depth) : 0;
                host::call_guest(context, get_target->address, {});
                if (context.eax != target || read32(target) != refs + 1) return false;
                host::call_guest(context, get_depth->address, {});
                return context.eax == depth && (!depth || read32(depth) == depth_refs + 1);
            };
            write32(dev + 0x19F4, 0), write32(dev + 0x19F8, 0);
            host::call_guest(context, set->address, {scene, scene_depth});
            if (!answers(scene, scene_depth)) return 1;
            host::call_guest(context, set->address, {silhouette, 0});  // no depth buffer: none given
            if (!answers(silhouette, 0)) return 1;
            host::call_guest(context, set->address, {scene, scene_depth});
            if (!answers(scene, scene_depth)) return 1;
            host::call_guest(context, set->address, {0, 0});  // the target kept, its depth buffer taken off
            if (!answers(scene, 0)) return 1;
            write32(dev + 0x19F8, saved_depth);
        }
        write32(dev + 0x19F4, saved);
        host::shutdown_d3d();
        host::shutdown_d3d(); // idempotent; a subsequent device can be created
        // Cache streams are closed by renderer teardown, not left alive until
        // the OS kills the process (rename would fail for the open file on Windows).
        const auto library = dir / "pipeline_library.bin";
        if (!std::filesystem::exists(library)) return 1;
        const auto moved = dir / "closed.bin";
        std::filesystem::rename(library, moved);
        std::filesystem::remove(moved);
    }
    std::filesystem::remove_all(dir);
    host::vm().init(nullptr, 0, 0);
    std::puts("Direct3D device teardown, cache closure and repeated shutdown passed");
    return 0;
}
