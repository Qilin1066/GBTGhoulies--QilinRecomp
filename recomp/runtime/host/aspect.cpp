// The game's picture shape. Ghoulies draws for a 4:3 or a 16:9 TV (the
// console's widescreen flag), always into its 640×480 frame: a 16:9 TV
// stretches the frame back out. Its cameras take their shape from a table of
// three "film" formats at 0x42A460, each {aspect, film width, default focal
// length}: 4:3, 16:9 and 2.35:1 (the letterboxed cut scenes). 2·atan(film
// width / 2·focal length) (0xF57F0) is a camera's field of view from top to
// bottom, whatever the width's name says: the projection (0xF5FD0) takes it
// for the height and divides by the aspect for the width. Its viewport is the display format's frame cut to its own
// format (0xF56C0, 0xF5760: the 4:3 comic pages are pillarboxed that way),
// and the format in use is [0x5077F8], 0 or 1 from the widescreen flag
// [0x509703] (0x3321D, 0x58252).
//
// Any other shape is the 16:9 format made wider or narrower: its aspect set
// to the new one and nothing else, so every camera keeps 16:9's vertical
// view and sees more (or less) at the sides; the film widths, the focal
// lengths, and the cut scenes' 2.35:1 framing, stay as they are, but for
// screens a little wider than the cut scenes (the ones sold as 21:9: 2.37,
// 2.39, 2.4), whose shape the cut scenes take too, for they'd have a thin
// black strip down each side. 4:3 is the console's own 4:3 setting.
#include <algorithm>
#include <bit>
#include <cmath>
#include "settings.hpp"
#include <vector>
#include <cstring>

#include "host.hpp"

namespace qilin::host {
namespace {

constexpr uint32_t kFormats = 0x42A460;          // {aspect, film width, focal length} × 3
constexpr uint32_t kWide = 12;                   // the 16:9 format, from the table's start
constexpr uint32_t kWidescreenFlag = 0x509703;   // byte: the console's widescreen setting, as the game read it
constexpr uint32_t kFormatInUse = 0x5077F8;      // 0 (4:3) or 1 (16:9); 0 for a moment around the comic pages
constexpr uint32_t kCinema = 24;                 // the cut scenes' format, from the table's start
// How much wider the game draws a comic page it has just grabbed from the
// frame (0x48550): on a wide TV the page is in a 4:3 viewport in the middle,
// and drawn again this much wider it fills the frame, which is grabbed again
// as the page's picture for the turning of the book. 4/3 in the image, right
// for 16:9 alone. (Not known in the Japan/Asia executable.)
constexpr uint32_t kPageWidening = 0x4231BC;
constexpr float k43 = 4.0f / 3.0f;

float ldf(const rt::Mem& m, uint32_t a) {
    const uint32_t v = rt::ld32(m, a, 0);
    float f;
    std::memcpy(&f, &v, 4);
    return f;
}
void stf(const rt::Mem& m, uint32_t a, float f) {
    uint32_t v;
    std::memcpy(&v, &f, 4);
    rt::st32(m, a, v, 0);
}

float g_wide_aspect = 0, g_wide_film = 0;  // the image's 16:9 format, read once
float g_cinema_aspect = 0;                 // and its cut scenes' format's
float g_page_widening = 0;                 // and the comic pages' widening for it (0: not in this build)
float g_applied = 0, g_applied_view = 0;    // the shape and the view the game was last given

}  // namespace

float game_aspect_ratio(float requested) {
    if (!(requested > 0)) return 16.0f / 9.0f;
    return std::clamp(requested, k43, kMaxGameAspect);
}

float cinema_aspect(float aspect, float cinema) {
    return aspect > cinema && aspect <= cinema * 1.04f ? aspect : cinema;
}

float page_widening(float aspect, float wide_aspect, float widening) {
    return aspect == wide_aspect ? widening : aspect / k43;
}

// `view`: how much more than the game's own is seen, all ways (the settings'
// view_width): the wide format's film width made that much larger. Shots with
// an angle of their own keep it, and 4:3, whose format the pages have too.
void set_game_aspect(const rt::Mem& m, float aspect, bool running, float view) {
    aspect = game_aspect_ratio(aspect);
    const uint32_t wide_format = host::layout_address(kFormats) + kWide;
    const uint32_t cinema_format = host::layout_address(kFormats) + kCinema;
    if (!g_wide_aspect) {
        g_wide_aspect = ldf(m, wide_format);
        g_wide_film = ldf(m, wide_format + 4);
        g_cinema_aspect = ldf(m, cinema_format);
        if (!japan_layout()) g_page_widening = ldf(m, kPageWidening);
    }
    const bool wide = std::fabs(aspect - k43) > 1e-3f;
    if (running && g_applied == aspect && g_applied_view == view) return;
    const bool was_wide = running && rt::ld8(m, host::layout_address(kWidescreenFlag), 0) != 0;
    stf(m, wide_format, wide ? aspect : g_wide_aspect);
    stf(m, wide_format + 4, wide ? g_wide_film * view : g_wide_film);
    stf(m, cinema_format, cinema_aspect(aspect, g_cinema_aspect));
    if (g_page_widening > 0) stf(m, kPageWidening, wide ? page_widening(aspect, g_wide_aspect, g_page_widening) : g_page_widening);
    set_console_widescreen(wide);
    if (running) {
        // The game read the flag at start; tell it again, and switch the
        // format in use unless the comic pages hold it at 4:3 this moment
        // (they set it back from the flag when they're done).
        rt::st8(m, host::layout_address(kWidescreenFlag), wide ? 1 : 0, 0);
        if (rt::ld32(m, host::layout_address(kFormatInUse), 0) == (was_wide ? 1u : 0u)) rt::st32(m, host::layout_address(kFormatInUse), wide ? 1 : 0, 0);
    }
    g_applied = aspect, g_applied_view = view;
}

// The game draws its pause menu, and the room behind it, over the whole
// frame, and grabs that for a page of its book (0x48550), which is 4:3 at any
// shape: drawn for the screen, the room was 1.8 times narrower there at 21:9
// than it had been in play. So its camera takes the page's shape for as long
// as the page is up, and the page has the middle of the room, as large and in
// the same place as it was. (Not looked for in the Japan/Asia executable.)
bool on_pause_page(const rt::Context& c) {
    constexpr uint32_t kUp = 0x510CE8, kBook = 0x510E24, kDrawn = 0x24;
    const rt::Mem m{c.mem, c.mem_size};
    if (japan_layout() || !rt::ld32(m, kUp, 0)) return false;
    const uint32_t book = rt::ld32(m, kBook, 0);
    return book && rt::ld32(m, book + kDrawn, 0);
}

float pause_page_aspect(float camera, float screen) {
    return screen > k43 ? camera * k43 / screen : camera;
}

namespace {
struct PageShape {
    uint32_t entry = 0;     // the format's aspect in the table; 0: left alone
    uint32_t original = 0;
};
thread_local std::vector<PageShape> g_page_shapes;  // one for each call of the function, nested or not

// The format of the camera being set up, for that alone: what else reads the
// table (the viewports) goes by the frame's own shape.
void page_shape_begin(rt::Context& c) {
    g_page_shapes.emplace_back();
    const rt::Mem m{c.mem, c.mem_size};
    const uint32_t in_use = rt::ld32(m, layout_address(kFormatInUse), 0);
    if (in_use != 1 || !on_pause_page(c)) return;
    // At 16:9 with the console's frame rate the page stays the console's too, which had the room narrower.
    const auto* settings = d3d_config().settings;
    if (settings && settings->frame_rate == platform::Settings::FrameRate::Original && std::fabs(g_applied - g_wide_aspect) < 1e-3f) return;
    const uint32_t camera = rt::ld32(m, build_address("active camera"), 0);
    if (!camera) return;
    uint32_t format = rt::ld32(m, camera + 0x3C, 0);
    if (format == 3) format = in_use;  // the one in use
    if (format != 1 && format != 2) return;  // (a 4:3 camera draws the pages themselves)
    const uint32_t entry = layout_address(kFormats) + 12 * format;
    g_page_shapes.back() = {entry, rt::ld32(m, entry, 0)};
    stf(m, entry, pause_page_aspect(ldf(m, entry), ldf(m, layout_address(kFormats) + kWide)));
}

void page_shape_end(rt::Context& c) {
    if (g_page_shapes.empty()) return;
    const PageShape was = g_page_shapes.back();
    g_page_shapes.pop_back();
    if (was.entry) rt::st32(rt::Mem{c.mem, c.mem_size}, was.entry, was.original, 0);
}

struct CameraDistance {
    uint32_t camera = 0, original = 0, scaled = 0;
};
thread_local std::vector<CameraDistance> g_draw_distance;
}

// The button scenes' bat (0x6D6C0): a model drawn at a place in the frame's
// pixels, over the button to press. Its draws, and the clear of the depth
// under it, are squeezed across with the buttons, which are flat (d3d.cpp).
namespace {
constexpr uint32_t kButtonBat = 0x6D6C0;
thread_local bool g_screen_model = false;
}  // namespace

bool screen_model_begin(rt::Context& c, uint32_t fn) {
    if (fn != kButtonBat) return false;
    g_screen_model = !on_pause_page(c);  // (that page has its own shape already)
    return true;
}

bool screen_model_end(rt::Context& c, uint32_t fn) {
    (void)c;
    if (fn != kButtonBat) return false;
    g_screen_model = false;
    return true;
}

bool drawing_screen_model() { return g_screen_model; }

void camera_distance_begin(rt::Context& c, unsigned multiplier) {
    if (multiplier <= 1) {
        if (!g_draw_distance.empty()) g_draw_distance.emplace_back();
        return;
    }

    const rt::Mem m{c.mem, c.mem_size};
    const uint32_t camera = rt::ld32(m, build_address("active camera"), 0);
    if (!camera || !g_draw_distance.empty()) {
        g_draw_distance.emplace_back();
        return;
    }
    const uint32_t original = rt::ld32(m, camera + 0x30, 0);
    const uint32_t limit = rt::ld32(m, build_address("projection depth cap"), 0);
    const float stock = std::min(std::bit_cast<float>(original), std::bit_cast<float>(limit));
    const float extended = stock * float(multiplier);
    const float near_clip = std::bit_cast<float>(rt::ld32(m, camera + 0x2C, 0));
    if (!(stock > near_clip && near_clip > 0 && std::isfinite(extended))) {
        g_draw_distance.emplace_back();
        return;
    }
    const uint32_t scaled = std::bit_cast<uint32_t>(extended);
    g_draw_distance.push_back({camera, std::bit_cast<uint32_t>(stock), scaled});
    // The stock builder clamps the camera's far plane before making both
    // its projection and its frustum. Lift the clamp only for this rebuild.
    rt::st32(m, camera + 0x30, scaled, 0);
}

void camera_distance_end(rt::Context& c) {
    if (g_draw_distance.empty()) return;
    const CameraDistance saved = g_draw_distance.back();
    g_draw_distance.pop_back();
    if (!saved.camera) return;
    const rt::Mem m{c.mem, c.mem_size};
    if (rt::ld32(m, saved.camera + 0x30, 0) == saved.scaled)
        rt::st32(m, saved.camera + 0x30, saved.original, 0);
}

}  // namespace qilin::host

namespace qilin::rt {

uint32_t camera_far_limit(const Mem& m, uint32_t address, uint32_t pc) {
    if (!host::g_draw_distance.empty()) {
        const auto& camera = host::g_draw_distance.back();
        if (camera.camera) return camera.scaled;
    }
    return ld32(m, address, pc);
}

uint32_t shadow_cell_edge(const Mem& m, uint32_t address, uint32_t pc) {
    return std::bit_cast<uint32_t>(host::shadow_cell_edge(address, std::bit_cast<float>(ld32(m, address, pc))));
}

void before_entry(Context& c, uint32_t fn) {
    if (fn == host::build_address("camera projection and frustum")) {
        const auto* settings = host::d3d_config().settings;
        host::page_shape_begin(c);
        return host::camera_distance_begin(c, settings ? settings->draw_distance : 1);
    }
    if (host::comfort_begin(c, fn)) return;
    if (host::shadow_fix_begin(c, fn)) return;
    if (host::time_world_begin(c, fn)) return;
    if (host::time_actors_begin(c, fn)) return;
    if (host::time_ui_begin(c, fn)) return;
    if (host::time_more_begin(c, fn)) return;
    if (host::loading_begin(c, fn)) return;
    if (host::scene_start_begin(c, fn)) return;
    if (host::cloth_begin(c, fn)) return;
    if (host::unpack_begin(c, fn)) return;
    if (host::play_as_begin(c, fn)) return;
    if (host::screen_model_begin(c, fn)) return;
    trap(fn, "unknown game entry hook");
}

bool instead_of(Context& c, uint32_t fn) { return host::scene_setup_instead(c, fn); }

void after_return(Context& c, uint32_t fn) {
    if (fn == host::build_address("camera projection and frustum")) {
        host::page_shape_end(c);
        return host::camera_distance_end(c);
    }
    if (host::comfort_end(c, fn)) return;
    if (host::shadow_fix_end(c, fn)) return;
    if (host::time_world_end(c, fn)) return;
    if (host::time_actors_end(c, fn)) return;
    if (host::time_ui_end(c, fn)) return;
    if (host::time_more_end(c, fn)) return;
    if (host::loading_end(c, fn)) return;
    if (host::scene_start_end(c, fn)) return;
    if (host::cloth_end(c, fn)) return;
    if (host::unpack_end(c, fn)) return;
    if (host::play_as_end(c, fn)) return;
    if (host::screen_model_end(c, fn)) return;
    trap(fn, "unknown game return hook");
}

}  // namespace qilin::rt
