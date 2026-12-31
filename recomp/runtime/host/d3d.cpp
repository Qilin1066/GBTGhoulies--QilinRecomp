#include "start_steps.hpp"
#include "path.hpp"
#include "../gfx/capture_archive.hpp"
#include "../../../tools/player-kit/launcher/profile_redaction.hpp"
#include "fatal.hpp"
// Direct3D 8 (the XDK's D3D8 library), replaced natively over the Vulkan
// renderer (recomp/runtime/gfx). docs/graphics.md describes the design.
//
// What stays in guest memory, in the original layout:
// - D3D's state tables and dirty flags (D3D__RenderState, found by name, and the
//   tables around it): the game's inline SetRenderState / SetTextureStageState
//   write them directly, so the renderer reads them from there when it draws.
// - Resources (surfaces, textures, buffers): the game passes their headers
//   around and may read them. Each header the runtime makes is in contiguous
//   guest memory; its pixels live in the renderer.
// The device object itself is the runtime's: the game never reads it. The
// lifted D3D resource code (recomp/src/main.cpp, kLiftedD3d) reads a few of
// its fields, which mirror_device keeps current in the original layout.
//
// Anything not modelled yet (a Swap flag, a partial colour clear, a call
// that isn't registered) stops the runtime with its name.
#include <sstream>
#include <fstream>
#include <filesystem>
#include <ctime>
#include <bit>
#include <cmath>
#include <algorithm>
#include <array>
#include <atomic>
#include <string_view>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <unordered_map>
#include <memory>
#include <numeric>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

#include "device_lost.hpp"
#include "driver_ahead.hpp"
#include "flash_watch.hpp"
#include "gfx.hpp"
#include "nv2a_shaders.hpp"
#include "spirv.hpp"
#include "texture.hpp"
#include "vsh.hpp"
#include "clock.hpp"
#include "host.hpp"
#include "kept_report.hpp"
#include "fixed_function.hpp"
#include "floor_cut.hpp"
#include "hash_bytes.hpp"
#include "ready_bytes.hpp"
#include "ready_pipelines.hpp"
#include "threads.hpp"
#include "build_line.hpp"
#include "hud_placement.hpp"
#include "long_frames.hpp"
#include "mods.hpp"
#include "start_up.hpp"
#include "trouble.hpp"
#include "scene_motion.hpp"
#include "screen_place.hpp"
#include "profiler.hpp"
#include "qilin/host/thread_priority.hpp"
#include "sched.hpp"
#include "session_end.hpp"
#include "spoken_text.hpp"
#include "window.hpp"
#include "input.hpp"
#include "phone.hpp"
#include "held_back.hpp"
#include "menu.hpp"
#include "menu_text.hpp"
#include "settings.hpp"
#include "short_memory.hpp"
#include "strf.hpp"
#include "surface_memory.hpp"
#include "sharp_textures.hpp"
#include "texture_packs.hpp"
#include "try_again.hpp"
#include "button_pictures.hpp"

#if defined(_MSC_VER) && !defined(__clang__) && defined(_M_X64)
#include <xmmintrin.h>
#endif

namespace qilin::host {
namespace {

// The cache line at p asked for ahead of its use. Any address will do, null
// or freed memory's too: a prefetch reads nothing and never faults.
inline void prefetch([[maybe_unused]] const void* p) {
#if defined(__GNUC__) || defined(__clang__)
    __builtin_prefetch(p);
#elif defined(_M_X64)
    _mm_prefetch(static_cast<const char*>(p), _MM_HINT_T0);
#endif
}

// ---------------------------------------------------------------- guest layout
// D3D's globals, found in this build's XDK symbols by register_d3d
// (find_d3d_globals). Those the symbol database doesn't name are where XDK
// 5659's D3D8 lays its data out beside the ones it does: the dirty flags
// just before the texture-stage table, the static device object just after
// the device pointer (checked: the pinned build has them so).
uint32_t g_device_pointer = 0;  // D3D_g_pDevice (D3D__pDevice)
uint32_t g_device_storage = 0;  // the static device object it points to: D3D_g_pDevice + 8
uint32_t g_dirty_flags = 0;     // D3D__DirtyFlags: D3D_g_DeferredTextureState - 8
uint32_t g_render_state = 0;    // D3D_g_RenderState (D3D__RenderState: the pixel shader's registers first)
uint32_t g_texture_state = 0;   // D3D_g_DeferredTextureState (D3D__TextureState): 32 dwords per stage
uint32_t g_stream_table = 0;    // D3D_g_Stream: {stride, offset, vertex buffer} per stream
constexpr uint32_t kPushBufferSize = 0x1845B0, kKickOffSize = 0x1845AC;  // Direct3D_SetPushBufferSize's globals

// D3DResource.Common
constexpr uint32_t kRefMask = 0xFFFF, kTypeMask = 0x70000, kTypeSurface = 0x50000, kTypePushBuffer = 0x20000;
// The write tracking's pages (Device::Tracking): 4 KB, the console's.
constexpr uint32_t kTrackPageBits = 12;
constexpr uint32_t kIntRef1 = 0x80000, kIntRefMask = 0x780000, kD3DCreated = 0x01000000;

// D3DFORMAT values (D3DPixelContainer.Format bits 8-15)
constexpr uint32_t kMultisampleNone = 0x11;  // D3DMULTISAMPLE_NONE on the Xbox (1x1 samples)
// Device fields the lifted resource code reads (offsets in the original device object).
constexpr uint32_t kDevMultisample = 0x195C, kDevRenderTarget = 0x19F4, kDevDepth = 0x19F8, kDevFrameBuffers = 0x1A04;
constexpr uint32_t kDevFence = 0x2C;  // the device's current fence
constexpr uint32_t kDevViewport = 0xED0;
constexpr uint32_t kDevRefs = 0x934;  // the device object's reference count
constexpr uint32_t kDevVertexShader = 0x790, kFixedFunctionShader = 0x184478;
constexpr uint32_t kFmtA8R8G8B8 = 0x06, kFmtX8R8G8B8 = 0x07, kFmtLinA8R8G8B8 = 0x12, kFmtLinX8R8G8B8 = 0x1E,
                   kFmtD24S8 = 0x2A, kFmtLinD24S8 = 0x2E;

// D3DCLEAR
constexpr uint32_t kClearTarget = 0xF0, kClearZBuffer = 0x01, kClearStencil = 0x02;

rt::Mem mem(const rt::Context& c) { return rt::Mem{c.mem, c.mem_size}; }
uint32_t ld(const rt::Context& c, uint32_t a) { return rt::ld32(mem(c), a, 0); }
void st(const rt::Context& c, uint32_t a, uint32_t v) { rt::st32(mem(c), a, v, 0); }

[[noreturn]] void unmodelled(const char* fn, const std::string& what) {
    static std::string why;
    why = strf("%s: %s isn't modelled yet", fn, what.c_str());
    rt::trap(0, why.c_str());
}

// An allocator whose resize leaves new floats as they are: every caller
// writes them all at once (convert_attribute_run), and zeroing them first
// was a frame's worth of memset for a large mesh drawn once (the save).
template <class T>
struct UninitAllocator : std::allocator<T> {
    template <class U>
    struct rebind {
        using other = UninitAllocator<U>;
    };
    UninitAllocator() = default;
    template <class U>
    UninitAllocator(const UninitAllocator<U>&) {}
    template <class U, class... Args>
    void construct(U* p, Args&&... args) {
        if constexpr (sizeof...(Args) == 0) ::new (static_cast<void*>(p)) U;
        else ::new (static_cast<void*>(p)) U(std::forward<Args>(args)...);
    }
};
using Floats = std::vector<float, UninitAllocator<float>>;

// Vertices given one attribute at a time (Begin, SetVertexData*, End). An
// attribute's floats are written up to the vertex it changes at, and to the
// end at End: a vertex costs what changed since the one before, not its 16
// registers (which were a tenth of the game's thread in a furnished room).
struct ImmediateVertices {
    uint32_t count = 0;
    std::array<uint32_t, 16> filled{};  // the vertices attribute n has its floats for
    std::array<Floats, 16> values;

    void clear() { count = 0, filled.fill(0); }
    // Attribute n's floats up to the last vertex, `value` for those it lacks.
    void fill(uint32_t n, const float value[4]) {
        Floats& v = values[n];
        if (v.size() < size_t(count) * 4) v.resize(std::max(size_t(count) * 8, size_t(256)));
        for (uint32_t& k = filled[n]; k < count; ++k) std::memcpy(v.data() + size_t(k) * 4, value, 16);
    }
};

// ---------------------------------------------------------------- device state
struct Device {
    std::unique_ptr<gfx::Renderer> renderer;
    rt::Mem guest{};                 // the game's memory, for what has no context (pump_window)
    std::unique_ptr<ui::Menu> menu;  // the settings menu, once the window has shown a frame
    gfx::Picture picture;            // how frames are shown (the settings)
    gfx::LossWatch losses;           // of the graphics device (graphics_anew)
    enum class CardBack : uint8_t { No, Same, Another } card_back = CardBack::No;  // one made up for, to be told: from this swap on
    uint32_t card_back_from = 0;
    bool settings_changed = false;   // by the menu, since the last frame
    bool on_battery = false;         // and there is a limit for it (pump_window)
    struct Sound {
        uint32_t channels = 0;
        std::string device;
    };
    std::optional<Sound> sound;      // the sound settings in effect (apply_settings)
    host::SoundPulses sound_pulses;  // rumble_sounds
    host::SoundsShown sounds;        // show_sounds, and this frame's marks, and what the sound log was last told of them
    std::vector<SoundHeard> sounds_shown;
    std::string sounds_said;
    float aspect = 0;                // the shape the game draws for and frames are shown at (0: not yet set)
    D3dConfig config;
    uint32_t width = 0, height = 0, interval = 1;
    // The frame rate (the settings'): original (the game's interval) and 60
    // keep the console's vblank clock; display and unlimited give the game
    // its time step from the host's clock (frame_clock) and pace frames by
    // the display (frame_pacing).
    platform::Settings::FrameRate frame_rate = platform::Settings::FrameRate::Original;
    std::chrono::steady_clock::time_point clock_last{};  // the frame clock's last call (unlocked rates)
    std::chrono::steady_clock::time_point next_frame{};  // the next frame's time, pacing without vsync
    std::chrono::steady_clock::time_point last_refresh{};
    std::chrono::steady_clock::time_point last_shown{};
    std::chrono::steady_clock::time_point rate_from{};  // measure_swap_rate: since when, at which swap, and what it found
    uint32_t rate_from_swap = 0;
    float swaps_a_second = 30;
    std::chrono::nanoseconds slept{0};  // of the computer's sleep, what these clocks have left out (leave_out_sleep)
    uint32_t sleeps = 0;                // times_slept, as the menu was last told
    uint32_t still = 0;                 // how many reasons the game stands still for (stand_still)
    std::chrono::steady_clock::time_point still_from{};
    bool fast = false;                  // a cutscene runs fast (fast_scene.cpp): since the last frame,
    std::chrono::steady_clock::time_point fast_next{}, fast_seen{};  // ... when the next frame is due, and the last one shown was (the host's clock)
    uint32_t quiet = 0;                 // ... and the sound and the motors rest for (quiet)
    bool photo = false;                 // photo mode (play_tools.cpp)
    // The flat draws' extents in the frame buffer (x0, x1, y0, y1, the
    // game's pixels), this frame's and the last's: a line of text the game
    // draws in pieces moves as one when the HUD is re-anchored.
    uint32_t floor_projections = 0;  // traced since the last Swap: a "draw" line's number, and its "recorded" line's
    std::array<hud::Rect, 4> hud_corners{};  // where the frame's flat pieces are in each corner (hud::add_to_corner), for the sounds' names
    std::vector<hud::Rect> flat_in_play;  // the HUD's pieces as the pause menu came up (while hud_paused)
    bool flat_of_page = false;            // some of these are the pause menu's page's, which nothing went by
    bool hud_paused = false;
    uint32_t hud_closing = 0;  // the Swap at which the menu was closed
    std::vector<std::array<float, 4>> flat_now, flat_before;  // the last Swap's present (the frame rate counter)  // when the last early acquire returned (the display's refresh)
    std::vector<uint32_t> frame_buffers;  // guest surfaces; frame_buffers[i] is the renderer's buffer i
    // How much of the frame has a picture, across (Picture::beside): the
    // game's pages and menus are drawn in a 4:3 viewport in the middle.
    struct Across {
        float from = 1, to = 0;      // of this frame's draws so far, 0-1
        float left = 0, right = 1;   // of the last frame that drew anything
        float strength = 0;          // comes with a narrow one, over a third of a second
        std::chrono::steady_clock::time_point at;
    } across;
    ui::ButtonFaces button_faces;    // the pictures given for the game's buttons (own_buttons)
    std::vector<std::pair<ui::ButtonFace, std::shared_ptr<const PackImage>>> button_pictures;  // those drawn so far
    uint32_t button_size = 0;
    // Frame buffers the CPU locked (cpu_frames.cpp below): the renderer's
    // buffer index and the hash of guest memory as the image was copied there.
    struct CpuFrame {
        uint32_t index;
        uint64_t hash;
    };
    std::vector<CpuFrame> cpu_frames;
    std::chrono::steady_clock::time_point cpu_frames_checked;
    uint32_t depth = 0;                   // guest surface, or 0
    uint32_t vblank_callback = 0, vblank_data = 0;
    uint32_t vblanks = 0, swaps = 0;
    // FSR 3 (Picture::fsr3, docs/graphics.md "FSR 3"): this frame's 3D draws
    // into the back buffer, each projection to the screen, and last frame's,
    // for the lens and the reprojection (scene_motion.hpp); whether a 3D draw
    // came yet, and whether the scene was ended (the HUD's first draw).
    struct Scene {
        struct Seen {
            uint32_t draws = 0, earlier = 0;  // earlier: of them, before the depth was last cleared
            scene_motion::Mat clip{}, screen{}, eye{};  // eye: the room to the eye, by the game's camera (none: all 0)
            gfx::Rect view;  // the viewport of the first of them
        };
        std::unordered_map<uint64_t, Seen> cameras;  // this frame's camera matrices (with the screen's), by their floats
        scene_motion::Mat before{}, eye_before{};    // last frame's camera's screen matrix, and its eye
        bool had = false;                            // last frame had one
        float width = 640, height = 480;             // the back buffer's, the game's pixels
        bool drawn = false, ended = false;
        bool fsr3 = false;           // the renderer began this frame with FSR 3 on, whatever was set since (fsr3_here)
        bool occluded = false;       // the ambient occlusion is over this frame's solid things (new_depth)
        bool smoke = false;          // a see-through draw came
        uint32_t solid[2] = {};      // draws that write depth, before the first of those and after
        bool mixed = false, mixed_now = false;  // many came after, last frame or in this one
        bool book = false;           // the storybook or a message's page is up, or no room: its white paper isn't a lamp (no effects)
        struct Copy {
            uint32_t target;
            std::vector<gfx::Renderer::CopyRegion> regions;
        };
        std::vector<Copy> copies;    // pictures the game took of the frame since its last draw into it, the scene not ended (copy_again)
        // Things that move on their own (DrawCmd::vs_uniforms_before): each
        // 3D draw's vertex uniforms, this frame's and last frame's, by the
        // draw (its program, primitive, vertices, indices and first texture,
        // and how many such came before it this frame).
        struct Object {
            std::vector<float> now, before;
            uint32_t swap = ~0u;  // d.swaps when `now` was written
        };
        std::unordered_map<uint64_t, Object> objects;
        std::unordered_map<uint64_t, uint32_t> occurrences;               // this frame's, by the draw
        struct Masks {
            std::array<uint64_t, 4> compared{}, read{};  // the vec4s compared (its position's), and kept (all it reads)
        };
        std::unordered_map<uint64_t, Masks> masks;  // by program
        uint32_t late = 0;           // 3D draws into the frame after the scene's end (counted for the traces alone)
        uint32_t swept = 0;                                              // d.swaps at the last sweep of objects
        uint32_t moved = 0, moved_earlier = 0;  // this frame's draws that moved on their own; of them, before the depth was last cleared
    } scene;
    // Bumped whenever the CPU may have changed a resource's memory: a lock
    // or a destroy (both reach D3D_BlockOnResource), or a CopyRects. A
    // render target's memory is compared again only after one of these,
    // or once a frame (as textures are).
    uint32_t memory_epoch = 0;
    // Vertex buffer locks: a count of them, and for each buffer locked (by
    // its data's address) the count at its last lock. A settled vertex run
    // is compared again after a lock of the buffer it lies in, not after
    // any lock: a fight locks its particle and HUD buffers dozens of times
    // a frame, and each lock had every run compared again (12% of the game
    // thread, with the textures hashed again for the same reason).
    // 64 bits, as Tracking's: compared by size, and a run of days counts past 32.
    uint64_t vertex_epoch = 0;
    // By buffer only with QILIN_QUICK_COMPARE, which alone asks (vertex_lock_of):
    // it held every address ever locked. By 4 KB page for the rest.
    std::map<uint32_t, uint64_t> vertex_locked;
    std::vector<uint64_t> page_locked;
    void vertex_buffer_locked(uint32_t data) {
        static const bool by_buffer = std::getenv("QILIN_QUICK_COMPARE") != nullptr;
        ++vertex_epoch;
        data &= 0x0FFFFFFFu;
        if (page_locked.empty()) page_locked.resize(0x10000000u >> 12);
        page_locked[data >> 12] = vertex_epoch;
        if (by_buffer) vertex_locked[data] = vertex_epoch;
    }
    // The count at the last lock of the buffer `at` lies in: the locked buffer with the nearest address at or below it.
    uint64_t vertex_lock_of(uint32_t at) const {
        auto it = vertex_locked.upper_bound(at & 0x0FFFFFFFu);
        return it == vertex_locked.begin() ? 0 : std::prev(it)->second;
    }
    // The count at the last lock of anything whose data starts in the pages of [at, at + bytes): a texture's levels.
    uint64_t locked_within(uint32_t at, uint64_t bytes) const {
        const uint32_t lo = at & 0x0FFFFFFFu;
        uint64_t latest = 0;
        if (!bytes) return latest;
        const uint64_t end = std::min<uint64_t>(((lo + bytes - 1) >> 12) + 1, page_locked.size());
        for (uint64_t p = lo >> 12; p < end; ++p) latest = std::max(latest, page_locked[size_t(p)]);
        return latest;
    }
    std::chrono::steady_clock::time_point frame_began{};  // for the long-frame log
    std::chrono::steady_clock::time_point epoch;  // vblank 0
    uint8_t gamma[3][256];
    uint32_t heap = 0, heap_used = 0, heap_size = 0;  // guest memory for resource headers
    uint32_t push_sink = 0;  // where D3D's own code (lifted helpers) writes GPU methods; never read
    // The vertex program constants as the GPU holds them (D3D's registers
    // -96..95, biased by 96), four floats each: what the push buffer would
    // have loaded. The renderer's own vec4s follow them (kVsScreen,
    // kVsPixels): issue_draw gives the renderer the block as it stands here.
    float vs_constants[size_t(gfx::nv2a::kVsUniformVec4s) * 4] = {};
    // `count` floats at the guest's `from` into the constants from float
    // `at`. What is there already, bit for bit, isn't a change.
    void load_constants(uint32_t at, const void* from, uint32_t count) {
        if (std::memcmp(&vs_constants[at], from, size_t(count) * 4) == 0) return;
        std::memcpy(&vs_constants[at], from, size_t(count) * 4);
        vs_changed = true;
    }
    // The block's number (gfx::DrawCmd::vs_uniforms_id) at the last draw, the
    // renderer's own values in it then (name_vertex_uniforms), and whether a
    // constant has changed since.
    bool vs_changed = true;
    uint64_t vs_uniforms_id = 0;
    float vs_own[4][4] = {};
    std::vector<float> vs_checked;  // QILIN_CHECK_UNIFORMS: the block that number was given to
    uint32_t vs_program[136][4] = {};  // the GPU's vertex program memory, as Load(Vertex)Shader fills it
    uint32_t vs_program_writes = 0;     // counts the loads that changed it
    // A program's words hashed, by its start slot, as of vs_program_writes
    // (issue_draw: every draw copied and hashed up to 136 instructions).
    struct ProgramHash {
        uint64_t hash = 0;
        uint32_t writes = UINT32_MAX;
    } vs_program_hash[136];
    // The programs hashed last, by a word of each instruction: the game goes back
    // and forth between some, loading each over the last, and one
    // seen before is compared, not gathered and hashed again.
    struct KnownProgram {
        std::vector<uint32_t> words;
        uint64_t hash = 0;
    };
    std::array<KnownProgram, 64> known_programs;
    // Pixel shader constant 0 as given (the GPU's fog/specular factor input
    // the original also loads from it).
    uint32_t ps_constant0[3] = {};
    // The game's own push-buffer writes (BeginPush/EndPush): a guest buffer.
    uint32_t push = 0, push_dwords = 0, push_begun = 0;
    // Immediate mode (Begin, SetVertexData*, End): the GPU's attribute
    // registers, which ones were ever written, and the vertices since Begin.
    uint32_t immediate = 0;  // the primitive between Begin and End, 0 outside
    float attribute_values[16][4] = {};
    uint32_t attributes_written = 0;
    uint32_t attribute_writes = 0;  // counts the writes
    // The last draw, where a fan like it can go into it (join_fan): what it
    // was drawn with that neither the state cache's inputs nor the vertices say.
    struct Joinable {
        bool on = false;
        uint32_t swap = 0, memory_epoch = 0, attribute_writes = 0;
        uint64_t gen = 0, vertex_epoch = 0;
        uint32_t constant = 0;  // the attributes that are one value for every vertex
        std::array<uint32_t, 13> words{};  // joinable_words
        uint32_t* camera_draws = nullptr;  // its camera's count in the scene (Scene::cameras), and the solid or see-through draws': null outside a scene
        uint32_t* solid = nullptr;
    } joinable;
    // The transforms SetModelView gives the GPU (D3D's matrix layout, row
    // vectors), which the fixed-function pipeline uses in place of
    // World × View × Projection while D3D's dirty flag 0x80000000 is set.
    float model_view[16] = {}, inverse_model_view[12] = {}, composite[16] = {};
    ImmediateVertices immediate_vertices;
    // Draws decoded since the last Swap, until the renderer draws them.
    // Shaders made so far, by key, and textures uploaded, by their header and address.
    std::unordered_map<uint64_t, std::vector<uint32_t>> shaders;
    // This device among every one made (shader_code's cache tells them apart).
    const uint64_t serial = [] { static std::atomic<uint64_t> n{0}; return ++n; }();
    // What each was made from, for the renderer's pipeline library (gfx::DrawCmd::vs_program).
    std::unordered_map<uint64_t, gfx::vsh::Program> vs_programs;
    std::unordered_map<uint64_t, gfx::nv2a::CombinerSetup> fs_setups;
    // The characters' shadow draws seen, one for each kind of pipeline they
    // take, with the game's own combiners: what a change of the settings has
    // made ahead (prepare_shadow_shaders).
    struct ShadowDraw {
        gfx::DrawCmd cmd;  // its state: none of its vertices or uniforms
        gfx::nv2a::CombinerSetup cs;
    };
    std::vector<ShadowDraw> shadow_draws;
    // Programs that place vertices by one matrix, oPos = (v0·c[n], …, v0·c[n+3])
    // as the first four instructions: n (0-191), or -1 (flat_overlay).
    std::unordered_map<uint64_t, int> position_matrix;
    // Programs that take the eye position to clip space by four constants
    // in a row (the projection: camera_matrix_of): the first, or -1.
    std::unordered_map<uint64_t, int> camera_matrix;
    std::unordered_map<uint64_t, int> picture_matrix;  // and its projected picture's (picture_matrix_of)
    // Each stage's palette as last read, with its hash (stage_texture).
    struct StagePalette {
        std::array<uint8_t, 256 * 4> bytes{};
        uint32_t entries = 0;
        uint64_t hash = 0;
    };
    std::array<StagePalette, 4> stage_palettes;
    // Bytes the render thread may be reading still: written over only when it isn't.
    struct SharedBytes {
        std::shared_ptr<uint8_t[]> bytes;
        size_t count = 0;
        // `ready`: where a first copy may go. (A later one gets memory of its
        // own: use_count is the block's there, all of its textures'.)
        void assign(const uint8_t* from, const uint8_t* to, ReadyBytes* ready = nullptr) {
            const size_t n = size_t(to - from);
            if (!bytes && ready && (bytes = ready->take(n))) count = n;
            else if (n != count || !bytes || bytes.use_count() != 1) bytes.reset(new uint8_t[n]), count = n;
            else std::atomic_thread_fence(std::memory_order_acquire);  // (after the last read of them there)
            std::memcpy(bytes.get(), from, n);
        }
        const uint8_t* data() const { return bytes.get(); }
        size_t size() const { return count; }
    };
    struct CachedTexture {
        uint32_t id = 0;
        SharedBytes texels;  // the guest's texels when uploaded, compared byte for byte
        uint32_t checked_epoch = ~0u;
        uint32_t checked = ~0u;  // the frame the texels were last compared
        uint64_t sample = 0;     // sample_bytes of them
        uint32_t changed = 0;    // the frame they last changed in
        uint64_t checked_lock = 0;  // the lock count when they were last compared
        uint64_t seen = 0;          // track.gen when they were last found the same (0: compare)
        uint32_t dims = 2;
        bool linear = false;
        bool empty_edges = false;  // a target's: its outermost texels are known to hold 0 (stays_inside)
        uint32_t width = 0, height = 0, depth = 1;
        uint32_t used = 0;  // the swap it was last drawn in (stage_texture's)
        uint32_t data = 0;  // its texels' guest address (stage_texture's)
        bool palettized = false;
        // Texture packs (texture_packs.hpp): the packs' generation it was last
        // decoded at, its name while its replacement is being read, and
        // whether a replacement is what the GPU has.
        uint64_t pack_generation = 0;
        std::string pack_waiting;
        std::string pack_name;       // the replacement drawn (pack_replaced)
        uint64_t pack_pictures = 0;  // and the packs' pictures() it came from
        uint64_t pack_own = 0;       // the packs' own_generation() it was decoded at, for a button's picture (0: it isn't one)
        bool pack_replaced = false;
        std::string sharp_name;  // it may be made sharper (sharp_textures.hpp), once a surface of the scene is seen to show it
        uint32_t sharp_format = 0, sharp_size = 0;  // its header's words, for that
        uint64_t pack_needs = 0;     // the replacement waits for so much of the GPU's memory (replacement_room; 0: only to be read)
        // On the GPU: its replacement's bytes there, how many of the picture's
        // largest levels were left out for want of room, how many could be,
        // and what the smallest that is still larger than the game's own takes.
        // (The last two of the picture pack_name, also while it waits.)
        uint64_t pack_held = 0, pack_least = 0;
        uint32_t pack_cut = 0, pack_most_cut = 0;
        bool pack_undumped = false;  // not saved yet: too many waited to be written (TexturePacks::dump)
        int32_t level_shift = 0;  // how many levels more than the game's texture its replacement has above the same size
        // Its texels' changes within half a second of the one before, in a
        // row (a movie's frames): from three, not dumped until it rests
        // (Billy Hatcher's rule).
        uint32_t pack_churn = 0, pack_changed = 0;
    };
    ReadyBytes ready_texels;  // for the next scene's textures' copies, made while the storybook is up
    std::unordered_map<uint64_t, CachedTexture> textures;
    size_t texture_bucket = 0;       // where sweep_textures goes on
    uint64_t textures_dropped = 0;   // by sweep_textures: a pointer to one kept from before may be to nothing
    // A vertex buffer as the write tracking (Tracking, below) knows it.
    struct TrackedBuffer {
        uint64_t gen = 0;  // its last lock or registration
        uint32_t locked = ~0u;  // the swap that came in (buffer_vouched)
        bool freed = false, foreign = false;
        bool loaded = false;  // registered (read from the disc), and not locked or destroyed since
    };
    // Vertex streams converted once and kept in the renderer's vertex arena
    // (vertex_arrays): one stream's attributes for one run of vertices, with
    // the guest bytes they came from, compared at every draw that uses them.
    // (What a draw of an unchanged run reads and writes is in its first 64
    // bytes, the run after it in the last frame's order in the next.)
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4324)  // (padded to its alignment, as meant)
#endif
    // A buffer read from the disc and never locked, one stream's attributes
    // of it from its first vertex on, converted once for all the runs drawn
    // of it (whole_buffer). The game draws a room from a handful of buffers
    // of up to 55,000 vertices in hundreds of runs, many over the same ones
    // and some over nearly all: with room for each a room took three to
    // seven times its vertices, and the largest found the arena full.
    // Buffers drawn side by side, a stream each, have their room at the same
    // indices: each fills its own attributes there.
    struct WholeRoom {
        uint32_t first = 0, vertices = 0;
        uint32_t attributes = 0;  // those filled since it was made (draws may be reading them still)
    };
    struct WholeBuffer {
        uint32_t at = 0, stride = 0, count = 0;  // the first vertex; those converted
        std::shared_ptr<WholeRoom> room;         // in the arena; null for none
        uint64_t layout = 0, seen = 0;           // track.gen when they were converted
        uint32_t used = 0;           // the swap a run of it was last drawn in
        uint32_t refused_until = 0;  // no room for it: not asked again until this swap
        uint32_t runs = 0;           // how many of vertex_runs point here
        std::vector<uint8_t> src;    // the bytes they came from, for QILIN_CHECK_TRACKING alone
    };
    struct alignas(64) VertexRun {
        uint32_t at = 0, stride = 0, count = 0;
        uint32_t base = 0;               // the vertex buffer's data: its locks are what can change the bytes
        uint64_t layout = 0;
        const TrackedBuffer* buffer = nullptr;  // its tracking
        uint64_t seen = 0;               // track.gen when they were last found the same (0: compare)
        uint32_t first = 0, vertices = 0;  // in the arena (each attribute in its plane); vertices 0 for none
                                           // (of a whole buffer: how far into it, and 0)
        uint32_t used = 0;               // the swap it was last drawn in
        uint32_t changes = 0;            // its bytes changed this many draws in a row
        uint32_t unstable_until = 0;     // a stream that keeps changing goes the old way until this swap
        uint32_t changed = 0;            // the swap its bytes last changed in
        // The run drawn after it last time. Only ever prefetched, never read
        // through: it may be gone.
        struct Next {
            uint64_t key = 0;
            const void *run = nullptr, *buffer = nullptr;
        } next;
        WholeBuffer* whole = nullptr;    // what it is a run of, where that is
        std::vector<uint8_t> src;
        uint32_t checked_swap = UINT32_MAX;  // when they were last found the same: the swap, and vertex_epoch then
        uint64_t checked_epoch = 0;
        uint64_t sample = 0;             // sample_bytes of src
        // Its triangles, once a picture is projected onto them (cut_floor),
        // and the whole buffer's `seen` they were taken at.
        std::unique_ptr<floor_cut::Floor> floor;
        uint64_t floor_seen = 0;
    };
#if defined(_MSC_VER)
#pragma warning(pop)
#endif
    // (Keys already mixed: hashed as they are, not byte by byte as std::hash does.)
    // Where a key goes in a table whose size is a power of two. A key is a
    // product, so what an address differs in from another shows only in the
    // bits above: with addresses a page apart the lower 44 of all keys are the
    // same, and taking them (k ^ k >> 29) put every such run in one place.
    static size_t place_of(uint64_t k) noexcept {
        k = (k ^ k >> 32) * 0xFF51AFD7ED558CCDull;
        return size_t(k ^ k >> 32);
    }
    struct MixedKey {
        size_t operator()(uint64_t k) const noexcept { return place_of(k); }
    };
    std::unordered_map<uint64_t, VertexRun, MixedKey> vertex_runs;
    std::unordered_map<uint64_t, WholeBuffer, MixedKey> whole_buffers;
    // The runs by key in one flat table (open addressing, linear probing,
    // half full at most): a look-up is a cache line or so, found or not,
    // where the map's was a cache miss or two (its buckets, its nodes): a
    // twelfth of the runtime's time. The map's entries stay where they are,
    // so the table points at them.
    struct RunIndex {
        struct Entry {
            uint64_t key = 0;
            VertexRun* run = nullptr;  // null: empty
        };
        std::vector<Entry> table;
        size_t used = 0;
        VertexRun* find(uint64_t key) const {
            if (table.empty()) return nullptr;
            const size_t mask = table.size() - 1;
            for (size_t i = place_of(key) & mask;; i = (i + 1) & mask) {
                const Entry& e = table[i];
                if (!e.run) return nullptr;
                if (e.key == key) return e.run;
            }
        }
        void prefetch(uint64_t key) const { host::prefetch(&table[place_of(key) & (table.size() - 1)]); }
        void add(uint64_t key, VertexRun* run) {
            if ((used + 1) * 2 > table.size()) grow(std::max<size_t>(1024, table.size() * 2));
            put(key, run);
        }
        // The entries after it that it kept from their place move back, so a look-up still ends at the first empty one.
        void erase(uint64_t key) {
            if (table.empty()) return;
            const size_t mask = table.size() - 1;
            size_t hole = place_of(key) & mask;
            while (table[hole].run && table[hole].key != key) hole = (hole + 1) & mask;
            if (!table[hole].run) return;
            for (size_t i = (hole + 1) & mask; table[i].run; i = (i + 1) & mask) {
                const size_t home = place_of(table[i].key) & mask;
                if (((i - home) & mask) >= ((i - hole) & mask)) table[hole] = table[i], hole = i;
            }
            table[hole] = {}, --used;
        }
        template <class Map> void rebuild(Map& runs) {
            size_t size = 1024;
            while (runs.size() * 2 >= size) size *= 2;
            table.assign(size, Entry{});
            used = 0;
            for (auto& [key, run] : runs) put(key, &run);
        }

    private:
        void put(uint64_t key, VertexRun* run) {
            const size_t mask = table.size() - 1;
            size_t i = place_of(key) & mask;
            while (table[i].run) i = (i + 1) & mask;
            table[i] = {key, run}, ++used;
        }
        void grow(size_t size) {
            std::vector<Entry> old = std::move(table);
            table.assign(size, Entry{});
            used = 0;
            for (const Entry& e : old)
                if (e.run) put(e.key, e.run);
        }
    } run_index;
    VertexRun* last_run = nullptr;  // the last draw's (stream_from_arena); null once any run has been dropped
    size_t run_bucket = 0;  // where age_vertex_runs goes on
    bool between_scenes = false;  // one asked for and not running yet, at the last Swap
    uint32_t scene_from = 0;      // the swap it began to run at, until what it left of ready_texels is given back
    // Runs seen in one frame only so far, by key: the swap they were first
    // drawn in. A run takes room in the vertex arena once it's drawn again
    // in a later frame (stream_from_arena), within 16; after that it starts
    // over as new. A table of a fixed size, eight places to a key, the oldest
    // of them given up when they're full: some 3,700 runs come and go every
    // frame in the mansion, each an allocation while this was a map, and all
    // of them walked every sixteenth frame.
    struct RunCandidates {
        static constexpr size_t kPlaces = 8, kSets = 8192;
        static constexpr uint32_t kFrames = 16;
        struct Set {
            uint64_t key[kPlaces] = {};  // 0: empty
            uint32_t seen[kPlaces] = {};
        };
        std::vector<Set> sets;  // made with the first run
        // Whether the run was drawn in an earlier frame (then it's a candidate no more); noted as seen now if not.
        bool again(uint64_t key, uint32_t swap) {
            if (sets.empty()) sets.resize(kSets);
            Set& s = sets[place_of(key) & (kSets - 1)];
            size_t place = 0;
            uint32_t oldest = 0;
            for (size_t k = 0; k < kPlaces; ++k) {
                const uint32_t age = swap - s.seen[k];
                if (s.key[k] == key) {
                    if (!age) return false;
                    if (age > kFrames) {
                        s.seen[k] = swap;
                        return false;
                    }
                    s.key[k] = 0;
                    return true;
                }
                const uint32_t rank = s.key[k] ? age : UINT32_MAX;
                if (rank >= oldest) oldest = rank, place = k;
            }
            s.key[place] = key, s.seen[place] = swap;
            return false;
        }
        size_t waiting(uint32_t swap) const {
            size_t n = 0;
            for (const Set& s : sets)
                for (size_t k = 0; k < kPlaces; ++k) n += s.key[k] && swap - s.seen[k] <= kFrames;
            return n;
        }
    } run_candidates;
    uint64_t runs_admitted = 0, runs_turned_away = 0;
    bool muted = false;  // the sound off while the window lacks the focus (apply_volume)
    ui::HeldBackWatch held_back;  // what holds the frame rate back, for the counter (note_long_frame)
    double paced_ms = 0, rate_wanted = 0;  // the last frame's wait for its time, and the frames a second asked for, 0: all there can be (frame_pacing)
    uint32_t arena_full = 0;  // runs converted for their draw only, for want of room in the arena
    uint32_t vertex_pressure_sweep = UINT32_MAX;  // the last swap swept for lack of arena space
    uint64_t vertex_pressure_sweeps = 0;
    // Textures the game renders into: the renderer's image for each, by the
    // guest address of its texels. Their texels live on the GPU; guest
    // memory keeps what the CPU last put there, hashed, so a CPU write (the
    // memory reused for another resource) takes over from the GPU's image.
    struct TargetTexture {
        bool guest_current = false;  // the GPU image has no unmirrored writes
        CachedTexture texture;  // the renderer's id, the shape
        uint32_t format = 0;
        uint64_t guest = 0;     // hash of the guest bytes when last rendered
        uint32_t pitch = 0;     // bytes a row, for a linear one
        uint32_t scale = 0;     // the image's own scale (silhouette_scale), 0: the render resolution's
        uint32_t checked_swap = ~0u, checked_epoch = ~0u;  // when guest was last compared with the memory
        uint64_t seen = 0;  // the write-tracking generation that comparison vouches for (texture_since; 0 for none)
    };
    std::map<uint32_t, TargetTexture> targets;
    uint32_t target_scale = 0;  // the scale of what's drawn into now (apply_target), 0: the render resolution's
    // Depth surfaces other than the device's, as the renderer's depth
    // targets, by the guest address of their data.
    struct DepthTarget {
        uint32_t id = 0, width = 0, height = 0;
        uint32_t pitch = 0;  // bytes a row, for a linear one
        bool linear = false;
        uint64_t drawn = 0;   // bumped each time it's bound: what it holds may have changed
        uint64_t guest = 0;   // hash of its guest memory, which the GPU never writes
        uint32_t checked_swap = ~0u, checked_epoch = ~0u;
        uint64_t seen = 0;  // as TargetTexture's
        // Its depth and stencil as the console's memory holds them, for draws
        // that read the surface as an A8R8G8B8 texture (depth_texture).
        CachedTexture packed;
        uint64_t packed_drawn = ~0ull;
    };
    std::map<uint32_t, DepthTarget> depth_targets;
    std::vector<std::string> said;  // notices given once
    // Which resources' memory the CPU may have written, from the game's own
    // use of Direct3D (track_*, "What the CPU writes" below).
    struct Tracking {
        // Every lock counts, dozens in a frame: 32 bits were used up after
        // three days at a few hundred frames a second (two weeks at 60),
        // and with the count back at 0 whatever had been compared before
        // it stood as unchanged for good.
        uint64_t gen = 1;                   // bumped by each write event
        std::vector<uint64_t> page_gen;     // each 4 KB page's last write event
        uint64_t paged = 0;                 // the last event over pages (or everything)
        uint64_t everything = 0;            // a write event whose extent isn't known: everything before it is stale
        std::map<uint32_t, uint32_t> freed;    // [lo, hi): a destroyed resource's memory, anyone's until locked again
        std::map<uint32_t, uint32_t> foreign;  // [lo, hi): locked by a thread that doesn't draw
        std::set<uint32_t> loaded;  // where the vertex buffers registered since the last scene lie: where one may end
        std::unordered_map<uint32_t, TrackedBuffer> buffers;  // vertex buffers, by their data's address (never erased: runs point into it)
        uint32_t draw_thread = 0;           // the guest thread (its TIB) that made the device and draws
        bool exact = true;                  // false once another thread draws: every resource compared each frame
    } track;
    TexturePacks packs;  // replacements and dumps (texture_packs.hpp; the settings' texture_packs and dump_textures)
    size_t pack_bytes = 0;  // of replacements given to the GPU since the last Swap (stage_texture)
    // What the GPU's memory has left for more of them, and the swap it was
    // last asked in (replacement_room); and the packs' generation that a
    // replacement was left out of for it, and that was said.
    uint64_t pack_room = 0, pack_full = 0, pack_full_said = 0;
    std::pair<uint32_t, uint32_t> scale_asked{1, 1};  // the render resolution last asked of the renderer
    std::optional<uint32_t> pack_looked;
    // The card short of memory (keep_room): replacements on it, in bytes, and
    // the most there may be since it refused some, where the driver tells no
    // budget (0: not yet); the largest that waits for room, and whether one of a
    // pack's does and that is still to be said.
    uint64_t pack_held = 0, pack_most = 0, pack_wanted = 0;
    bool pack_left = false;
    // No more of them until this swap (0: never yet), and how long that is.
    uint32_t pack_open = 0, pack_rest = 0;
    float pack_share = 1;  // the swaps to one of the console's that they are counted in (swap_share)
    // What the renderer had no memory for (gfx::g_short), and how often in a row pictures gave way for it.
    uint32_t pack_short = 0, pack_round = 0, pack_round_at = 0;
    bool pack_low = false;     // the system said that it is short of memory
    std::optional<uint32_t> short_noted;  // the swap an allocation refused was last noted for a report in
    bool scale_again = false;  // the render resolution is asked for again
    TryAgain again;            // what the renderer goes on without, and when that is tried again (try_left_out)
};
Device* g_device = nullptr;
#if defined(QILIN_IOS)
// iPadOS: the drawing parked (what was submitted finished on the GPU) or
// going on again, said to the window, whose "did enter background" waits
// for it (window.hpp).
bool g_drawing_parked = false;
bool g_pumping = false;  // in pump_window's w->pump: where SDL's app callbacks come
void park_drawing(Device& d, bool parked) {
    if (parked == g_drawing_parked || !d.renderer) return;
    g_drawing_parked = parked;
    d.renderer->park(parked);
    if (d.config.window) d.config.window->set_parked(parked);
}
// The window's wait in "did enter background": it comes on the main thread
// inside the events' pump, which is where this runtime parks (pump_window),
// so the drawing parks there and then, before UIKit's callback returns.
// Anywhere else (a message box's own loop) it only waits.
void park_from_pump() {
    if (g_pumping && g_device) park_drawing(*g_device, true);
    else std::this_thread::sleep_for(std::chrono::milliseconds(1));
}
#endif
void apply_settings(Device& d, const platform::Settings& s);
void stand_still(Device& d, bool on);
#if defined(__ANDROID__) || defined(QILIN_IOS)
// A phone's app that isn't in front may be ended without a word, by the system or with a swipe: what is written as the
// game quits or its menu closes is written as it is left.
void keep_all(Device& d) {
    if (d.menu) d.menu->keep();
    host::keep_goals();
    host::keep_runs();
}
#endif
// A trace of what the game draws, for finding rendering bugs (docs/graphics.md):
// QILIN_TRACE_DRAWS=N[,M] logs every clear, draw and copy of frames N to M
// (default N) on stderr, with the state that matters; QILIN_TRACE_MATCH=a|b
// keeps only the lines with one of them in; QILIN_TRACE_DUMP=dir also writes
// those frames there (frame_NNNNN.png) and what each render target a logged
// draw samples holds (swap_n_address.pam).
bool trace_draws(const Device& d);
// QILIN_DUMP_SHOWN's window size for the dumped frames; 0 without it.
std::pair<uint32_t, uint32_t> dump_shown() {
    static const std::pair<uint32_t, uint32_t> shown = [] {
        std::pair<uint32_t, uint32_t> size{};
        if (const char* v = std::getenv("QILIN_DUMP_SHOWN"); v && std::sscanf(v, "%ux%u", &size.first, &size.second) != 2) size = {};
        return size;
    }();
    return shown;
}
bool trace_wanted(const std::string& line);
void trace_line(const std::string& line);
bool g_trace_matched = false;  // a line was logged this frame: QILIN_TRACE_DUMP keeps it

// A capture (F9): the next kCaptureFrames frames as the draw trace gives
// them, with every detail, the frames themselves and what each render
// target a draw samples holds, in one .tar in the data folder's captures/.
// It's how a picture fault on a GPU this was never run on is seen: the
// player presses F9 while it shows and sends the file.
constexpr uint32_t kCaptureFrames = 12;
// The first of them are drawn as they are without a capture, their render
// targets not read: reading one submits the frame drawn so far, and what's
// drawn next begins a command buffer. Every shadow did then, its target read
// just before it was drawn, which set all of its state anew and hid the
// very fault the capture was made for (the depth bias not set, v0.53.2).
constexpr uint32_t kQuietFrames = 4;
struct Capture {
    std::filesystem::path dir;
    FILE* log = nullptr;  // open while capturing
    uint32_t until = 0;   // the last swap captured
    std::unordered_map<uint32_t, uint32_t> version, dumped;  // a render target's draws so far, and at its last dump
    uint32_t files = 0;
    uint64_t image_failures = 0;  // gfx::png_failures as it began
    bool incomplete = false;      // a render target couldn't be written
    // Whether the frame drawn at this swap is one of the first (kQuietFrames).
    bool quiet(uint32_t swap) const { return log && swap + kCaptureFrames < until + kQuietFrames; }
} g_capture;
uint64_t g_images_failed = 0;     // gfx::png_failures, as last told the player
bool g_recorded_watched = false;  // the renderer keeps the draws it recorded for the trace (deliver_frame)
void update_aspect(rt::Context& c, Device& d, bool settings_changed);

Device& device(const char* fn) {
    if (!g_device) unmodelled(fn, "a call before Direct3D_CreateDevice");
    return *g_device;
}

// Guest memory for the runtime's resource headers: a contiguous block, bump-allocated.
uint32_t guest_alloc(Device& d, uint32_t bytes) {
    bytes = (bytes + 15) & ~15u;
    if (!d.heap || d.heap_used + bytes > d.heap_size) {
        d.heap_size = 0x10000;
        d.heap = contiguous(d.heap_size, 0, kPhysicalLimit - 1, 0x1000, 4);
        d.heap_used = 0;
        if (!d.heap) rt::trap(0, "D3D: out of guest memory for resource headers");
    }
    const uint32_t at = d.heap + d.heap_used;
    d.heap_used += bytes;
    return at;
}

// A D3DSurface header: Common, Data, Lock, Format, Size, Parent (24 bytes).
// Frame buffers are linear, so the size goes in Size: width - 1, height - 1
// and the pitch in 64-byte units, less one. The rows are that pitch apart
// (a width whose row isn't a whole number of units is padded, as D3D pads
// it), so the pitch the Size word says is the one the pixels have.
uint32_t make_surface(rt::Context& c, Device& d, uint32_t format, uint32_t width, uint32_t height, uint32_t bytes_per_pixel) {
    const uint32_t s = guest_alloc(d, 24), pitch = (width * bytes_per_pixel + 63) & ~63u;
    // The pixels: contiguous memory, as the original allocates frame
    // buffers, so a CPU lock (the disc-error screen draws into the front
    // buffer) writes guest memory. The renderer's image is what's drawn and shown.
    const uint32_t data = contiguous(pitch * height, 0, kPhysicalLimit - 1, 0x10000, 4);
    if (!data) rt::trap(0, "D3D: out of contiguous memory for a frame buffer");
    st(c, s, kTypeSurface | kIntRef1 | kD3DCreated);  // held by the device; no outside reference yet
    st(c, s + 4, data);                                // Data: the physical address
    st(c, s + 8, 0);
    st(c, s + 12, (format << 8) | (2u << 4) | 1u);     // 2 dimensions, DMA context A
    st(c, s + 16, (width - 1) | ((height - 1) << 12) | ((pitch / 64 - 1) << 24));
    st(c, s + 20, 0);
    return s;
}

// The device fields the lifted resource code reads: the frame buffers (the
// one being drawn, the front buffer, the next), the render target, the
// depth buffer and the multisample type.
void mirror_device(rt::Context& c, const Device& d) {
    const uint32_t n = uint32_t(d.frame_buffers.size()), back = d.renderer->back_index();
    st(c, g_device_storage + host::device_offset(kDevFrameBuffers), d.frame_buffers[back]);
    st(c, g_device_storage + host::device_offset(kDevFrameBuffers) + 4, d.frame_buffers[d.renderer->front_index()]);
    st(c, g_device_storage + host::device_offset(kDevFrameBuffers) + 8, n > 2 ? d.frame_buffers[(back + 1) % n] : 0);
    st(c, g_device_storage + host::device_offset(kDevMultisample), kMultisampleNone);
    // The multisample type's horizontal and vertical sample factors as
    // floats (+0x968, +0x96C), as the original's frame-buffer set-up keeps
    // them: D3D_CommonSetMultiSampleModeAndScale derives the scale from them.
    st(c, g_device_storage + host::device_offset(0x968), std::bit_cast<uint32_t>(float(kMultisampleNone >> 4 & 0xF)));
    st(c, g_device_storage + host::device_offset(0x96C), std::bit_cast<uint32_t>(float(kMultisampleNone & 0xF)));
}

uint32_t add_ref(rt::Context& c, uint32_t r) {  // D3DResource_AddRef, as the original
    const uint32_t common = ld(c, r);
    if ((common & kRefMask) == 0 && (common & kTypeMask) == kTypeSurface && ld(c, r + 20)) add_ref(c, ld(c, r + 20));
    st(c, r, common + 1);
    return (common + 1) & kRefMask;
}

// ---------------------------------------------------------------- vblanks
// The display's vertical blank: 60/1.001 Hz for NTSC, which the console's
// settings select (ExQueryNonVolatileSetting). Swap waits for the vblank
// after the presentation interval, then the game's vblank callback runs for
// each vblank that went by, the last one flagged D3DVBLANK_SWAPDONE: the game
// takes its time step from that count.
constexpr double kVblankHz = 60000.0 / 1001.0;

// Time the game stood still, taken off the clocks kept here: the vblanks', the
// unlocked frame clock's, and the frame times shown and logged.
void leave_out(Device& d, std::chrono::steady_clock::duration away) {
    d.epoch += away;
    if (d.clock_last.time_since_epoch().count()) d.clock_last += away;
    d.rate_from += away;  // (after an hour under the menu no swap a second had been shown: a second long all counted in them was over at once)
    d.last_shown = {};
    if (d.menu) d.menu->restart_frame_times();
    d.held_back.restart();
    d.frame_began = {};
}

// The computer's sleep, taken off as the game's other clocks have it
// (tsc.cpp): before these clocks are read.
void leave_out_sleep(Device& d, std::chrono::steady_clock::time_point now) {
    const auto slept = host::game_clock_slept(now);
    if (slept == d.slept) return;
    leave_out(d, std::chrono::duration_cast<std::chrono::steady_clock::duration>(slept - std::exchange(d.slept, slept)));
}

uint32_t vblanks_elapsed(Device& d) {
    const auto now = host::clock::now();
    leave_out_sleep(d, now);
    const double s = std::chrono::duration<double>(now - d.epoch).count();
    return uint32_t(s * kVblankHz);
}

void run_vblanks(rt::Context& c, Device& d, uint32_t until, bool swap_done) {
    while (d.vblanks < until) {
        ++d.vblanks;
        if (!d.vblank_callback) continue;
        // D3DVBLANKDATA: VBlank (the count), Swap (swaps so far), Flags.
        st(c, d.vblank_data, d.vblanks);
        st(c, d.vblank_data + 4, d.swaps);
        st(c, d.vblank_data + 8, swap_done && d.vblanks == until ? 1u : 0u);
        call_guest(c, d.vblank_callback, {d.vblank_data});
    }
}

bool g_capture_holds_step = false;  // a capture is being made, or its last frame has just been

// The game's frame clock at 0xFC030 (its per-frame function's first call):
// the time step in seconds (0x5096C0) and the 300 Hz ticks it makes (count
// 0x5096C4, carry 0x5096C8), as the original computes them: the vblanks
// since the last present (0x5096D0, the vblank callback's) over the rate
// (50 for PAL, else 60), the unclamped value at 0x5096B8, clamped to five
// vblanks (5.0 at 0x32B184 over the rate), times 300 (0x32B180) plus the
// carry, truncated; and the performance counter since start-up's low word
// at 0x5096BC. With the frame rate unlocked (60, display, unlimited) the
// time since its last call stands in for the vblanks, so the game moves by
// the time that passed at any frame rate (it was written for a varying step;
// the console never gave it less than 1/30 s, and the few places that
// assumed so are fixed in game_fixes.cpp). Its ticks then run as they would:
// whatever is done per tick happens as often as before.
void frame_clock(rt::Context& c) {
    Device* dp = g_device;
    const rt::Mem m = mem(c);
    auto f32 = [&](uint32_t a) { return std::bit_cast<float>(rt::ld32(m, a, 0)); };
    auto put = [&](uint32_t a, float v) { rt::st32(m, a, std::bit_cast<uint32_t>(v), 0); };
    const int rate = rt::ld32(m, host::layout_address(0x5096E0), 0) && !rt::ld32(m, host::layout_address(0x5096E4), 0) ? 50 : 60;
    const float most = f32(host::layout_address(0x32B184)) / float(rate);
    rt::st32(m, host::layout_address(0x5096BC), uint32_t(tsc_now()) - rt::ld32(m, host::layout_address(0x50E0D8), 0), 0);
    float step;
    const bool unlocked = dp && dp->frame_rate != platform::Settings::FrameRate::Original;
    if (unlocked) {
        const auto now = host::clock::now();
        leave_out_sleep(*dp, now);
        const auto last = std::exchange(dp->clock_last, now);
        // The first frame: two vblanks, as the console's first.
        step = last.time_since_epoch().count() ? std::chrono::duration<float>(now - last).count() : 2.0f / float(rate);
        // QILIN_FIXED_STEP=seconds[,after]: that step every frame whatever the
        // time, from `after` seconds in (to try a high refresh rate's step on
        // a slower machine).
        static const auto fixed = [] {
            std::pair<float, float> f{0.0f, 0.0f};
            if (const char* v = std::getenv("QILIN_FIXED_STEP")) {
                f.first = std::strtof(v, nullptr);
                if (const char* comma = std::strchr(v, ',')) f.second = std::strtof(comma + 1, nullptr);
            }
            return f;
        }();
        static const auto started = now;
        if (fixed.first > 0 && std::chrono::duration<float>(now - started).count() >= fixed.second) step = fixed.first;
        // A capture's frames take far longer than the game's (each is read
        // back and written out): they get the step the game had before it, so
        // the capture shows what the game draws at the player's frame rate.
        static float before_capture = 0.0f;
        if (g_capture_holds_step && before_capture > 0) step = before_capture;
        else before_capture = step;
    } else {
        // fild of the count (unsigned: 2^32 added to a negative one, 0x32B144), over the rate.
        const uint32_t vblanks = rt::ld32(m, host::layout_address(0x5096D0), 0);
        step = float(double(vblanks) / double(rate));
    }
    put(host::layout_address(0x5096B8), step);
    const float dt = step > most ? most : step;
    put(host::layout_address(0x5096C0), dt);
    const float x = dt * f32(host::layout_address(0x32B180)) + f32(host::layout_address(0x5096C8));
    const int32_t ticks = int32_t(x);  // cvttss2si
    rt::st32(m, host::layout_address(0x5096C4), uint32_t(ticks), 0);
    put(host::layout_address(0x5096C8), x - float(ticks));
    ret(c, c.eax, 0);
}

// Waiting for the next frame, at the end of Swap. Original: the console's
// vblank after the game's presentation interval, by the clock, as the
// console's Swap waits. 60: sixty frames a second by the clock (fewer on a
// slower display). Display and unlimited, with vsync and a window: the
// window's next image is taken here
// (acquire_early), which waits for the display's refresh when it has no
// free one, so the game reads its input for the next frame just after the
// refresh. Without vsync, the display's refresh rate is kept by the clock
// (display), or there's no wait (unlimited). The vblank callback then runs
// for each vblank that went by.
//
// The guest's other threads run only while this one waits (one processor:
// the game's loader has a lower priority than its main thread, and on the
// console ran in Swap's wait for the vblank), so a frame always gives up the
// processor for kYield at least, and the wait for the display is a sleep
// until just before the refresh (from when the last acquire returned), then
// the acquire: the processor is held a millisecond or so at most.
constexpr auto kYield = std::chrono::milliseconds(2);
// A frame's wait ends at its time: asleep until kFinish before it (the
// guest's other threads running), then precisely (a spin, holding the
// processor: the others have the rest of the frame). The scheduler's sleep
// wakes on the clock thread's next look, a millisecond or two late, which
// made frames at 60 fps 16.7 ms and 17.7 ms by turns (the self test's 90th
// percentile was 17.6 ms) and, catching up, shorter ones after. With virtual
// time (--virtual-time) the wait is the scheduler's plain sleep: the clock
// moves only as the guest does, and a run goes the same way every time.
constexpr auto kFinish = std::chrono::microseconds(2500);  // the scheduler gave the thread back up to 2.1 ms late
void pace_to(std::chrono::steady_clock::time_point t) {
    using Clock = std::chrono::steady_clock;
    using host::clock::now;  // (`t` is its time)
    if (host::clock::is_virtual()) return host::sched::sleep_until(t);
    auto ms = [](Clock::duration x) { return std::chrono::duration<double, std::milli>(x).count(); };
    double sched_late = 0;
    if (t - now() > kFinish) {
        host::sched::pace_until(t - kFinish);
        sched_late = std::max(0.0, ms(now() - (t - kFinish)));
    }
    host::sched::precise_wait_until(t);
    profiler::wait_ended(sched_late, std::max(0.0, ms(now() - t)));
}
// The rate the clock keeps frames to, or 0 where it keeps none (the display's
// refresh does, or nothing). `by_display`: with vsync and a window, where a
// limit at the refresh rate or above changes nothing.
float clock_rate(platform::Settings::FrameRate rate, bool by_display, float hz, uint32_t limit) {
    using Rate = platform::Settings::FrameRate;
    float kept = 0;
    if (rate == Rate::Sixty) kept = std::min(hz, float(kVblankHz));
    else if (rate == Rate::Display && !by_display) kept = hz;
    const float most = kept > 0 ? kept : by_display ? hz - 0.5f : INFINITY;
    return limit && float(limit) < most ? float(limit) : kept;
}
// The settings' limit on frames a second now, the smallest that holds; 0: none.
// Paused, 60 whatever is set: the game draws the whole room behind its pause
// menu, at 144 for nearly twice the processor's work, and little moves there.
constexpr uint32_t kPausedLimit = 60;
uint32_t limit_now(const platform::Settings& s, bool focused, bool on_battery, bool paused) {
    using Rate = platform::Settings::FrameRate;
    uint32_t limit = 0;
    const auto hold = [&](uint32_t most) { limit = limit && most ? std::min(limit, most) : std::max(limit, most); };
    if (s.frame_rate == Rate::Original) return 0;  // the console's, whatever else is set
    if (s.frame_rate != Rate::Sixty) hold(s.frame_limit);
    if (!focused) hold(s.unfocused_limit);
    if (on_battery) hold(s.battery_limit);
    if (paused) hold(kPausedLimit);
    return limit;
}
// A cutscene that runs fast (fast_scene.cpp): the next frame at once, eight
// times as many as on the console at most, each two vblanks after the last by
// the runtime's clock, which is moved on to there. In steps, the game's other
// threads and the sound having their turn at each: what one of them does every
// few milliseconds isn't left undone for a whole frame. A computer that takes
// longer than a console's frame for one has nothing to move on. (In virtual
// time, where nothing waits for a display, only the step is the console's.)
constexpr uint32_t kFastFrames = 8;
void fast_pacing(rt::Context& c, Device& d) {
    using Clock = std::chrono::steady_clock;
    const auto real = [](double seconds) { return std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(seconds)); };
    const uint32_t target = std::max(d.vblanks + 2, vblanks_elapsed(d));
    const auto at = d.epoch + real((double(target) + 0.001) / kVblankHz);
    if (host::clock::is_virtual()) {
        host::sched::sleep_until(at);
    } else {
        const auto now = Clock::now();
        d.fast_next = std::max(d.fast_next + real(2 / kVblankHz / kFastFrames), now);
        if (d.fast_next > now) pace_to(host::clock::now() + (d.fast_next - now));
        host::sched::yield_until(host::clock::now() + std::chrono::milliseconds(1));
        for (auto t = host::clock::now(); t < at; t = host::clock::now()) {
            host::sched::leap_to(std::min(at, t + std::chrono::milliseconds(8)));
            pump_audio(c);
            host::sched::yield_until(host::clock::now() + std::chrono::milliseconds(1));
        }
    }
    mirror_device(c, d);
    run_vblanks(c, d, target, true);
}

void frame_pacing(rt::Context& c, Device& d) {
    if (d.fast) return fast_pacing(c, d);
    using Rate = platform::Settings::FrameRate;
    using Clock = std::chrono::steady_clock;
    if (d.frame_rate == Rate::Original) {
        host::sched::spare_processor(false);
        d.rate_wanted = double(kVblankHz) / std::max(d.interval, 1u);
        const uint32_t target = std::max(d.vblanks + d.interval, vblanks_elapsed(d) + 1);
        host::report_game_work(int64_t(1e9 * std::max(d.interval, 1u) / kVblankHz));
        // The thread blocks until then, as on the console: other guest threads run.
        pace_to(d.epoch + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(double(target) / kVblankHz)));
        mirror_device(c, d);
        run_vblanks(c, d, target, true);
        return;
    }
    host::sched::spare_processor(true);
    float hz = d.config.window ? d.config.window->refresh_rate() : 0.0f;
    if (hz < 24.0f || hz > 1000.0f) hz = float(kVblankHz);
    uint32_t limit = 0;
    if (const platform::Settings* s = d.config.settings; s && !host::clock::is_virtual()) {
        const bool focused = !d.config.window || !d.config.input || d.config.input->focused();
        const bool minimized = d.config.window && d.config.window->minimized();
        limit = limit_now(*s, focused, d.on_battery, on_pause_page(c) && !photo_mode_on());
        // Minimised nothing is shown, so no display holds the frames back:
        // unlimited, they came as fast as the computer could draw them.
        if (minimized) limit = limit ? std::min(limit, 30u) : 30;
        if (s->cool_when_hot && platform::phone_hot()) limit = limit ? std::min(limit, 30u) : 30u;
    }
    const bool display_paces = d.picture.vsync && d.config.window && d.frame_rate != Rate::Sixty;
    const float kept = host::clock::is_virtual() ? float(host::clock::virtual_rate()) : clock_rate(d.frame_rate, display_paces, hz, limit);
    d.rate_wanted = kept > 0 ? double(kept) : display_paces ? double(hz) : 0.0;
    if (kept > 0) hz = kept;
    const auto period = std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(1.0 / hz));
    host::report_game_work(std::chrono::nanoseconds(period).count());  // (Android: what this frame took of its time)
    const auto now = host::clock::now();
    bool by_display = false;
    // A frame with time to spare waits for its time, the guest's other
    // threads running meanwhile. One that's late gives way for up to kYield
    // only while they have something to do: a mansion frame of 15 ms of work
    // then made 18 with an idle processor and missed its time (the self
    // test's 99th percentile, at 60 fps, was 18.1 ms). In virtual time, a
    // sleep for kYield at least.
    auto give_way = [&](Clock::time_point wake) {
        if (host::clock::is_virtual()) return host::sched::sleep_until(std::max(now + kYield, wake));
        if (wake >= now + kYield) return pace_to(wake);
        if (wake > now) pace_to(wake);
        host::sched::yield_until(now + kYield);
    };
    if (display_paces && !(kept > 0)) {
        const auto before_refresh = d.last_refresh + period - std::chrono::microseconds(1500);
        give_way(before_refresh);
        by_display = d.renderer->acquire_early();
        if (by_display) d.last_refresh = host::clock::now();
    }
    if (!by_display) {
        auto wake = now + kYield;
        if (d.frame_rate == Rate::Display || d.frame_rate == Rate::Sixty || kept > 0) {
            d.next_frame += period;
            if (d.next_frame < now - period || d.next_frame > now + 2 * period) d.next_frame = now;  // fell behind, or a new start
            wake = std::max(wake, d.next_frame);
            give_way(d.next_frame);
        } else if (host::clock::is_virtual()) {
            host::sched::sleep_until(wake);
        } else {
            // Unlimited: the others have up to kYield, but only while one of
            // them is ready. A sleep of kYield, ending on the clock thread's
            // next look, was three quarters of a frame in the self test (a
            // median frame of 4.5 ms, 3.2 of them waiting).
            host::sched::yield_until(wake);
        }
    }
    mirror_device(c, d);
    run_vblanks(c, d, std::max(d.vblanks, vblanks_elapsed(d)), true);
}

// ---------------------------------------------------------------- frames out
// A run's own end (--frames, a test run's quit), asked for from the game's
// thread. With a window it ends on the host's first thread, which owns the
// window (pump_window): torn down from the game's thread, the swapchain's
// and the window's destruction wait for that thread, parked for the guest's
// processor, and the run hung there (with vsync, not responding).
std::atomic<bool> g_stop_asked{false};
void stop_run(const Device& d) {
    if (d.config.window && !host::sched::on_main_thread()) {
        g_stop_asked = true;
        return;
    }
    host::shutdown_player();
    std::exit(0);
}

// --prepare-shaders, at each frame: whether the game's pipelines are all
// found on the disc and made, or the time is up. The run's end keeps them
// (the search's own file, and the driver's cache).
void prepared(const Device& d, uint64_t n) {
    const bool found = !host::ready::looking(), late = std::chrono::steady_clock::now() >= *d.config.prepare_until;
    const auto ahead = d.renderer->ahead_count();
    if ((!found || ahead.busy) && !late) {
        // (Once the game has given its part, the processor is the search's.)
        if (!host::ready::waiting()) std::this_thread::sleep_for(std::chrono::milliseconds(5));
        return;
    }
    std::printf("qilin_run: %u of the game's pipelines made ahead of the first start, after %llu frames (%s)\n", ahead.made, (unsigned long long)n,
                found && !ahead.busy ? "all that were found" : "the time is up");
    std::fflush(stdout);
    stop_run(d);
}

// QILIN_FIND_FLASHES=DIR: each frame that is unlike the one before it and the
// one after where those are alike is named, with what was up, and the three
// written to DIR; a cut's first and last picture too (flash_watch.hpp).
const char* flash_dir() {
    static const char* const dir = std::getenv("QILIN_FIND_FLASHES");
    return dir && *dir ? dir : nullptr;
}
void watch_for_flashes(Device& d, uint64_t n) {
    const char* const dir = flash_dir();
    if (!dir) return;
    static gfx::FlashWatch watch;
    static uint32_t found = 0;
    static bool book[3] = {};  // the last three frames' (Scene::book)
    book[0] = book[1], book[1] = book[2], book[2] = d.scene.book;
    if (!watch.see(d.renderer->read_front_buffer())) return;
    const gfx::Flash& f = watch.found();
    using Kind = gfx::FlashWatch::Kind;
    std::fprintf(stderr, "qilin: flash: frame %llu, %u squares within %u,%u to %u,%u (two frames before the scene's frame %lld)%s%s\n", (unsigned long long)(n - 2),
                 f.squares, f.x, f.y, f.right, f.bottom, (long long)host::scene_tour_frame_number(),
                 watch.kind() == Kind::AfterCut ? ", the first after a cut" : watch.kind() == Kind::BeforeCut ? ", the last before a cut" : "",
                 book[0] ? ", the storybook up" : "");
    if (++found > 100) return;  // (named all the same)
    for (uint32_t k = 1; k < 4; ++k)
        gfx::write_png_later(strf("%s/flash_%05llu_%05llu.png", dir, (unsigned long long)(n - 2), (unsigned long long)(n - 4 + k)), watch.frames[k]);
}

// What reading pictures back took since the last long-frame look: part of the
// next frame's time, and no player's run has it. (Counted as the game's own
// work, every 60th frame of a tour with --dump-every 60 looked like a stop.)
double g_pictures_ms = 0;
struct KeepsPictures {
    std::chrono::steady_clock::time_point from = std::chrono::steady_clock::now();
    KeepsPictures() = default;
    KeepsPictures(const KeepsPictures&) = delete;
    KeepsPictures& operator=(const KeepsPictures&) = delete;
    ~KeepsPictures() { g_pictures_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - from).count(); }
};

void deliver_frame(rt::Context& c, Device& d) {
    host::frame_shown();  // (--press counts them)
    const uint64_t n = d.renderer->frames_presented();
    if (qilin::start_steps()) {  // (each picture read back until one isn't black: this start is that much slower)
        static bool seen = false, presented = false;
        if (!std::exchange(presented, true)) qilin::start_step("the first picture handed over");
        if (!seen) {
            const gfx::Image im = d.renderer->read_front_buffer();
            for (size_t k = 0; !seen && k + 4 <= im.rgba.size(); k += 4) seen = im.rgba[k] > 16 || im.rgba[k + 1] > 16 || im.rgba[k + 2] > 16;
            if (seen) qilin::start_step(strf("the first picture that isn't black, picture %llu", (unsigned long long)n).c_str());
        }
    }
    if (flash_dir()) {
        const KeepsPictures timed;
        watch_for_flashes(d, n);
    }
    // The frame's biased and projected draws as the command buffers have
    // them, for the trace: in the order of their "draw" lines.
    if (g_recorded_watched) {
        uint32_t projections = 0;
        for (const gfx::Renderer::RecordedDraw& r : d.renderer->take_recorded()) {
            std::string line = strf("recorded %u submission=%llu draw=%u", d.swaps - 1, (unsigned long long)r.submission, r.draw);
            if (r.floor_projection) line += strf(" floor-projection=%u", projections++);
            line += strf(" ztest=%d bias=%d", int(r.depth_test), int(r.bias_on));
            if (r.bias_on) line += r.bias_held ? strf(" %g/%g", double(r.bias), double(r.slope)) : std::string(" UNSET");
            if (r.bias_on && (!r.bias_held || r.bias != r.asked_bias || r.slope != r.asked_slope))
                line += strf(" (asked for %g/%g)", double(r.asked_bias), double(r.asked_slope));
            if (!r.wrong.empty()) line += " WRONG: " + r.wrong;
            trace_line(line + "\n");
        }
    }
    static const char* trace_dir = std::getenv("QILIN_TRACE_DUMP");
    const uint64_t at = host::scene_tour_frame_number();
    const bool in_dump = !d.config.dump_scene_frames ||
                         (at != UINT64_MAX && at >= d.config.dump_scene_from && at - d.config.dump_scene_from < d.config.dump_scene_frames);
    if ((!d.config.dump_dir.empty() && in_dump && n % d.config.dump_every == 0) || g_capture.log || (trace_dir && trace_draws(d) && std::exchange(g_trace_matched, false))) {
        const KeepsPictures timed;
        // QILIN_DUMP_SHOWN=1920x1080: as a window of that size shows them, with the picture's own settings
        // (anti-aliasing, FSR, colours, the CRT), which the game's 640x480 leaves out and averages away.
        const std::pair<uint32_t, uint32_t> shown = dump_shown();
        const bool as_shown = shown.first && shown.second && !g_capture.log;
        gfx::Image im = as_shown ? d.renderer->read_presented(shown.first, shown.second) : d.renderer->read_front_buffer();
        for (size_t i = 0; i < im.rgba.size(); i += 4) {  // as the TV gets it: through the gamma ramp, alpha unused
            for (int k = 0; k < 3 && !as_shown; ++k) im.rgba[i + k] = d.gamma[k][im.rgba[i + k]];
            im.rgba[i + 3] = 255;
        }
        const std::string path = (g_capture.log ? qilin::utf8_path(g_capture.dir) : d.config.dump_dir.empty() ? std::string(trace_dir) : d.config.dump_dir) +
                                 strf("/frame_%05llu.png", (unsigned long long)n);
        // Without a window there's no menu to draw mark_ghouls' marks: where they would be, for a look at a scene (--visit).
        if (!d.menu && host::scene_tour_frame_number() != UINT64_MAX)
            for (const GhoulMark& mark : take_ghoul_marks())
                std::printf("qilin_run: visit: frame %llu has a mark at %.3f %.3f%s%s\n", (unsigned long long)n, double(mark.x), double(mark.y),
                            mark.reaper ? " (the Reaper)" : "", mark.health < 0 ? "" : strf(" (health %.2f)", double(mark.health)).c_str());
        if (!d.menu && host::scene_tour_frame_number() != UINT64_MAX)
            if (const auto way = take_way_mark())
                std::printf("qilin_run: visit: frame %llu shows the way at %.3f %.3f%s\n", (unsigned long long)n, double(way->x), double(way->y), way->outside ? " (outside)" : "");
        if (!d.menu && host::scene_tour_frame_number() != UINT64_MAX)
            if (const auto book = take_book_mark())
                std::printf("qilin_run: visit: frame %llu shows the book at %.3f %.3f%s\n", (unsigned long long)n, double(book->x), double(book->y), book->outside ? " (outside)" : "");
        if (!d.menu && host::scene_tour_frame_number() != UINT64_MAX && !take_room_rules().empty())
            std::printf("qilin_run: visit: frame %llu, the room asks %s\n", (unsigned long long)n, room_rules_log(mem(c)).c_str());
        // ... and the sounds' (qilin_menu_preview --marks draws them).
        if (!d.menu && !d.sounds_shown.empty()) {
            std::string line = strf("picture frame_%05llu.png", (unsigned long long)n);
            for (const SoundHeard& m : d.sounds_shown) line += strf(";%.0f:%.2f:%s%s", double(m.azimuth), double(m.strength), m.of.foe ? "!" : "", m.of.name);
            for (const hud::Rect& r : d.hud_corners)
                if (r[1] > r[0]) line += strf(";hud %.3f %.3f %.3f %.3f", double(r[0]), double(r[1]), double(r[2]), double(r[3]));
            note_sound_log(line);
        }
        gfx::write_png_later(path, std::move(im));  // compressing takes longer than a frame at high resolutions
        // A capture's first four frames at the render resolution too (full_NNNNN.png): what the
        // reduction to the game's size averages away (thin stripes, edges) shows there.
        if (g_capture.quiet(d.swaps - 1)) {
            gfx::Image full = d.renderer->read_front_buffer_full();
            for (size_t i = 0; i < full.rgba.size(); i += 4) {
                for (int k = 0; k < 3; ++k) full.rgba[i + k] = d.gamma[k][full.rgba[i + k]];
                full.rgba[i + 3] = 255;
            }
            gfx::write_png_later(qilin::utf8_path(g_capture.dir) + strf("/full_%05llu.png", (unsigned long long)n), std::move(full));
        }
    }
    if (d.config.prepare_until) prepared(d, n);
    if (d.config.max_frames && n >= d.config.max_frames && !g_stop_asked) {
        std::fflush(stderr);
        std::printf("qilin_run: %llu frames presented; stopping as asked (--frames)\n", (unsigned long long)n);
        std::fflush(stdout);
        stop_run(d);
    }
}

// ---------------------------------------------------------------- the API
// VOID Direct3D_SetPushBufferSize(DWORD PushBufferSize, DWORD KickOffSize):
// sizes of the GPU command buffer, which the original keeps for CreateDevice.
// The runtime has no push buffer; the values are kept where the original keeps them.
void set_push_buffer_size(rt::Context& c) {
    st(c, host::layout_address(kPushBufferSize), arg(c, 0));
    st(c, host::layout_address(kKickOffSize), arg(c, 1));
    ret(c, c.eax, 8);
}

void make_pipelines_ready(const rt::Context& c, Device& d);  // (with the fixed-function pipeline)

// HRESULT Direct3D_CreateDevice(UINT Adapter, D3DDEVTYPE, HWND, DWORD BehaviorFlags,
//     D3DPRESENT_PARAMETERS*, IDirect3DDevice8** ppReturnedDeviceInterface)
void init_push_sink(rt::Context& c, Device& d);
void absent_colour_registers(rt::Context& c, uint32_t vs);

// The guest-visible part of the original's device initialisation, after the
// frame buffers (0x17AB79 on): the fixed-function vertex shader for
// XYZRHW and then XYZ, the passthrough shader object at 0x184360 cleared
// (flags 0x10), then the default state (the lifted 0x179FE0: identity
// transforms, the render and texture-stage state defaults, no textures).
// The render target the original sets here is mirror_device's.
void init_device_state(rt::Context& c) {
    st(c, g_device_storage + host::device_offset(0x790), host::layout_address(0x184478));
    host::call_guest(c, host::layout_address(0x1739F0), {4});  // D3DFVF_XYZRHW
    host::call_guest(c, host::layout_address(0x1739F0), {2});  // D3DFVF_XYZ
    absent_colour_registers(c, host::layout_address(kFixedFunctionShader));  // what that call pushed of them
    for (uint32_t k = 0; k < 0x46; ++k) st(c, host::layout_address(0x184360) + 4 * k, 0);
    st(c, host::layout_address(0x184364), 0x10);
    // SetRenderTarget(back buffer, depth buffer), which also sets the
    // multisample scale and the viewport the vertex programs depend on.
    st(c, g_device_storage + host::device_offset(kDevRenderTarget), 0);
    st(c, g_device_storage + host::device_offset(kDevDepth), 0);
    host::call_guest(c, host::layout_address(0x174170), {ld(c, g_device_storage + host::device_offset(kDevFrameBuffers)), g_device->depth});
    host::call_guest(c, host::layout_address(0x179FE0), {});
}

void create_device(rt::Context& c) {
    const uint32_t pp = arg(c, 4), out = arg(c, 5);
    if (g_device) unmodelled("Direct3D_CreateDevice", "creating a second device");
    // D3DPRESENT_PARAMETERS: BackBufferWidth, BackBufferHeight, BackBufferFormat,
    // BackBufferCount, MultiSampleType, SwapEffect, hDeviceWindow, Windowed,
    // EnableAutoDepthStencil, AutoDepthStencilFormat, Flags,
    // FullScreen_RefreshRateInHz, FullScreen_PresentationInterval, BufferSurfaces[3],
    // DepthStencilSurface.
    const uint32_t width = ld(c, pp), height = ld(c, pp + 4), format = ld(c, pp + 8), count = std::max<uint32_t>(ld(c, pp + 12), 1);
    const uint32_t multisample = ld(c, pp + 16), auto_depth = ld(c, pp + 32), depth_format = ld(c, pp + 36);
    const uint32_t interval = ld(c, pp + 48);
    // A frame buffer's Size word has 12 bits for each side: 1 to 4096.
    if (width == 0 || height == 0 || width > 4096 || height > 4096)
        unmodelled("Direct3D_CreateDevice", strf("a %ux%u back buffer", width, height));
    if (ld(c, pp + 52) || ld(c, pp + 56) || ld(c, pp + 60) || ld(c, pp + 64))
        unmodelled("Direct3D_CreateDevice", "frame buffers the title allocates itself (BufferSurfaces)");
    if (format != kFmtA8R8G8B8 && format != kFmtX8R8G8B8 && format != kFmtLinA8R8G8B8 && format != kFmtLinX8R8G8B8)
        unmodelled("Direct3D_CreateDevice", strf("back buffer format %#x", format));
    if (auto_depth && depth_format != kFmtD24S8 && depth_format != kFmtLinD24S8)
        unmodelled("Direct3D_CreateDevice", strf("depth buffer format %#x", depth_format));
    if (count > 2) unmodelled("Direct3D_CreateDevice", strf("%u back buffers", count));
    if (interval & 0x80000000u) unmodelled("Direct3D_CreateDevice", "D3DPRESENT_INTERVAL_IMMEDIATE");

    auto d = std::make_unique<Device>();
    d->config = d3d_config();
    d->width = width;
    d->height = height;
    d->interval = interval == 0 ? 1 : interval == 4 ? 3 : interval == 8 ? 4 : interval;  // ONE, TWO, THREE (4), FOUR (8)
    gfx::Config gc;
    gc.width = width;
    gc.height = height;
    gc.back_buffers = count;
    gc.depth_stencil = auto_depth != 0;
    gc.gpu = d->config.gpu;
    if (d->config.settings) gc.card = d->config.settings->graphics_card;
    gc.pipeline_cache = d->config.pipeline_cache;
    gc.background_thread = [](const char* name) {
        host::name_thread(name);
        if (!host::d3d_config().prepare_until) host::helper_thread();  // (nobody plays then)
    };
    if (platform::Window* w = d->config.window) {
        gc.surface.instance_extensions = w->vulkan_instance_extensions();
        gc.surface.loader = w->vulkan_loader();
        gc.surface.create = [w](void* instance, std::string* error) { return w->create_surface(instance, error); };
        gc.surface.size = [w](uint32_t* pw, uint32_t* ph) {
            if (w->minimized()) *pw = *ph = 0;
            else w->pixel_size(pw, ph);
        };
        (void)platform::take_new_surface();  // (the one it is made on)
        gc.surface.renewed = platform::take_new_surface;
    }
    std::string error;
    gfx::DriverAhead::wait();  // (both at the loader at once would wait for each other)
    qilin::start_step("the game asks for its picture");
    d->renderer = gfx::Renderer::create(gc, &error);
    qilin::start_step("the graphics card");
    if (!d->renderer) {
        std::fflush(stdout);
        qilin::say_build_line(stderr);
        std::fprintf(stderr, "qilin: can't start the renderer: %s\n", error.c_str());
        qilin::report_fatal(("Can't start the renderer: " + error).c_str());  // shown on iPadOS (fatal.hpp)
        host::shutdown_player(3);
        std::exit(3);
    }
    host::kept_report::fact(host::kept_report::Fact::Card, gfx::g_devices_line);
    // Its work on a thread of its own (gfx::make_threaded): this thread
    // translates the game's calls and goes on with the game. Off on Apple's
    // systems for now (the window's calls belong on the main thread there),
    // and with QILIN_RENDER_THREAD=0; QILIN_RENDER_THREAD=1 turns it on.
    {
        const char* e = std::getenv("QILIN_RENDER_THREAD");
#if defined(__APPLE__)
        const bool threaded = e && *e == '1';
#else
        const bool threaded = !e || *e != '0';
#endif
        if (threaded) d->renderer = gfx::make_threaded(std::move(d->renderer));
    }
#if defined(QILIN_IOS)
    // From here the app's going to the background waits for the drawing to park.
    if (platform::Window* w = d->config.window) w->set_park_pause(park_from_pump);
#endif
    // The window dragged by its frame (Windows) or the app sent away
    // (Android) holds this thread in the window's events while the game's
    // clocks and the mixer run on: the game stands still for it.
    if (platform::Window* w = d->config.window) w->set_on_held([dp = d.get()](bool on) {
#if defined(__ANDROID__)
        host::game_left(on);
        // (SDL's events don't come until the app is back, the system's call for memory neither.)
        if (on) keep_all(*dp), dp->packs.rest();
#endif
        stand_still(*dp, on);
    });
    for (int k = 0; k < 3; ++k)
        for (int i = 0; i < 256; ++i) d->gamma[k][i] = uint8_t(i);
    if (d->config.settings) apply_settings(*d, *d->config.settings);
    update_aspect(c, *d, true);

    // The frame buffers as guest surfaces (linear A8R8G8B8 / X8R8G8B8, as the
    // original makes them), and the depth buffer (linear D24S8).
    const uint32_t linear = format == kFmtX8R8G8B8 || format == kFmtLinX8R8G8B8 ? kFmtLinX8R8G8B8 : kFmtLinA8R8G8B8;
    for (uint32_t i = 0; i < count + 1; ++i) d->frame_buffers.push_back(make_surface(c, *d, linear, width, height, 4));
    if (auto_depth) d->depth = make_surface(c, *d, kFmtLinD24S8, width, height, 4);
    d->vblank_data = guest_alloc(*d, 12);
    d->epoch = host::clock::now();

    std::printf("qilin_run: D3D device %ux%u, %u back buffer%s, %s, presentation interval %u, multisample type %#x; Vulkan on %s\n",
                width, height, count, count == 1 ? "" : "s", auto_depth ? "D24S8 depth" : "no depth buffer", d->interval,
                multisample, d->renderer->device_name().c_str());
    if (multisample != kMultisampleNone && multisample != 0)
        unmodelled("Direct3D_CreateDevice", strf("multisample type %#x", multisample));
    st(c, g_device_storage + host::device_offset(kDevRefs), 1);  // the device's reference count, which Release reads
    g_device = d.release();
    g_device->guest = mem(c);
    g_device->track.page_gen.assign(size_t(c.mem_size >> kTrackPageBits), 0);
    g_device->track.draw_thread = c.fs_base;
    st(c, g_device_pointer, g_device_storage);
    mirror_device(c, *g_device);
    init_push_sink(c, *g_device);
    init_device_state(c);
    if (host::ready::wanted()) make_pipelines_ready(c, *g_device);
    if (out) st(c, out, g_device_storage);
    ret(c, 0, 24);  // D3D_OK
}

// D3DSurface* D3DDevice_GetBackBuffer2(INT BackBuffer): -1 is the front
// buffer, 0 the buffer being drawn, 1 the next one. Adds a reference.
void get_back_buffer2(rt::Context& c) {
    Device& d = device("D3DDevice_GetBackBuffer2");
    const int32_t i = int32_t(arg(c, 0));
    const uint32_t n = uint32_t(d.frame_buffers.size());
    uint32_t index = 0;
    if (i == -1) index = d.renderer->front_index();
    else if (i >= 0 && uint32_t(i) < n - 1) index = (d.renderer->back_index() + uint32_t(i)) % n;
    else unmodelled("D3DDevice_GetBackBuffer2", strf("back buffer %d", i));
    const uint32_t s = d.frame_buffers[index];
    add_ref(c, s);
    ret(c, s, 4);
}

// D3DSurface* D3DDevice_GetDepthStencilSurface2(): the depth surface
// SetRenderTarget last set, with a reference added; null without one.
void get_depth_stencil_surface2(rt::Context& c) {
    device("D3DDevice_GetDepthStencilSurface2");
    const uint32_t s = ld(c, g_device_storage + host::device_offset(kDevDepth));
    if (s) add_ref(c, s);
    ret(c, s, 0);
}

// D3DSurface* D3DDevice_GetRenderTarget2(): the surface being drawn into,
// with a reference added: the back buffer, or a texture's. The game takes it
// (and the depth surface) before each character's silhouette goes into the
// shadow texture, sets it back after, and projects the shadow into it: with
// the back buffer always given, a scene drawn into a texture lost its
// shadows, and all it drew after the first, to the back buffer.
void get_render_target2(rt::Context& c) {
    device("D3DDevice_GetRenderTarget2");
    const uint32_t s = ld(c, g_device_storage + host::device_offset(kDevRenderTarget));
    add_ref(c, s);
    ret(c, s, 0);
}

// ---------------------------------------------------------------- what the CPU writes
// Textures and vertex streams are uploaded once and used again while their
// guest memory is unchanged. Rather than comparing that memory every frame,
// the game's own use of Direct3D says when it can change (docs/graphics.md,
// "What the CPU writes", has the reading of this game's code behind it):
// - every lock of a texture or surface reaches D3D_BlockOnResource (the
//   game's lock sites never pass the flag that skips it), as do destroys;
//   vertex buffer locks are native;
// - a resource loaded from a file (an XPR bundle) is registered
//   (D3DResource_Register, native) after its data is read;
// - the runtime's own writes (CopyRects' CPU copy, a render target's or a
//   frame buffer's image handed back to guest memory) are seen here.
// A write event stamps the memory it covers with a new generation; a
// texture or vertex run is compared again only when its memory carries a
// stamp newer than its last comparison. Where that can't be relied on, it
// is compared once a frame, as it always was: memory a destroyed resource
// had (anything may write it until a resource there is locked or
// registered again), memory locked by a thread that doesn't draw, and
// everything once a second thread draws. QILIN_CHECK_TRACKING=1 compares
// everything as well and stops at the first change the tracking missed;
// QILIN_TRACE_LOCKS=1 logs each write event with the game's return
// addresses on the stack. From SimpsonsRoadRage--QilinRecomp (its 5f60b09),
// with this game's events.
// D3D_BlockOnResource's callers in this build: D3D_DestroyResource and
// Lock2DSurface, by the return address their call leaves.
constexpr uint32_t kReturnFromDestroy = 0x1758B2, kReturnFromLock2D = 0x17B546;
constexpr uint32_t kTypeVertexBuffer = 0, kTypeTexture = 0x40000;

bool check_tracking() {
    static const bool on = [] { const char* e = std::getenv("QILIN_CHECK_TRACKING"); return e && *e == '1'; }();
    return on;
}
bool trace_locks() {
    static const bool on = [] { const char* e = std::getenv("QILIN_TRACE_LOCKS"); return e && *e == '1'; }();
    return on;
}

// Interval sets of guest memory, [lo, hi) by lo, kept disjoint.
void ranges_add(std::map<uint32_t, uint32_t>& set, uint32_t lo, uint32_t hi) {
    auto it = set.upper_bound(lo);
    if (it != set.begin() && std::prev(it)->second >= lo) --it;
    while (it != set.end() && it->first <= hi) {
        lo = std::min(lo, it->first), hi = std::max(hi, it->second);
        it = set.erase(it);
    }
    set.emplace(lo, hi);
}
void ranges_remove(std::map<uint32_t, uint32_t>& set, uint32_t lo, uint32_t hi) {
    auto it = set.upper_bound(lo);
    if (it != set.begin()) --it;
    while (it != set.end() && it->first < hi) {
        const uint32_t a = it->first, b = it->second;
        if (b <= lo) {
            ++it;
            continue;
        }
        it = set.erase(it);
        if (a < lo) set.emplace(a, lo);
        if (b > hi) it = std::next(set.emplace(hi, b).first);
    }
}
bool ranges_overlap(const std::map<uint32_t, uint32_t>& set, uint32_t lo, uint32_t hi) {
    if (set.empty()) return false;
    auto it = set.upper_bound(lo);
    if (it != set.end() && it->first < hi) return true;
    return it != set.begin() && std::prev(it)->second > lo;
}

uint64_t track_changed_pages(Device::Tracking& t, uint32_t lo, uint64_t bytes) {
    const uint64_t gen = t.paged = ++t.gen;
    const uint64_t hi = std::min<uint64_t>(uint64_t(lo) + bytes, uint64_t(t.page_gen.size()) << kTrackPageBits);
    if (lo < hi)
        for (uint64_t p = lo >> kTrackPageBits; p <= (hi - 1) >> kTrackPageBits; ++p) t.page_gen[size_t(p)] = gen;
    return hi;
}

// Guest memory [lo, lo + bytes) written, or about to be, by the CPU.
// `freed`: a destroy, after which anything may write it; `foreign`: by a
// thread that doesn't draw, whose writes may come at any time.
void track_write(Device& d, uint32_t lo, uint64_t bytes, bool freed, bool foreign) {
    Device::Tracking& t = d.track;
    lo &= 0x0FFFFFFFu;  // contiguous aliases share the same physical pages
    const uint64_t hi = track_changed_pages(t, lo, bytes);
    if (lo >= hi) return;
    if (foreign) ranges_add(t.foreign, lo, uint32_t(hi));
    else if (freed) ranges_add(t.freed, lo, uint32_t(hi));
    else ranges_remove(t.freed, lo, uint32_t(hi));
}
void track_everything(Device& d) { d.track.everything = d.track.paged = ++d.track.gen; }

// How a resource's memory stands against its last comparison (`seen`, a
// generation; 0 for none): unchanged, to compare, or to compare once a
// frame (the old way, where the tracking can't vouch for it).
enum class Since { Same, Compare, EachFrame };
Since texture_since(const Device& d, uint32_t lo, uint64_t bytes, uint64_t seen) {
    const Device::Tracking& t = d.track;
    if (!t.exact) return Since::EachFrame;
    // Nothing paged since (the open ranges change only with pages): as it was.
    if (seen && seen >= t.paged) return Since::Same;
    lo &= 0x0FFFFFFFu;
    const uint64_t hi = std::min<uint64_t>(uint64_t(lo) + bytes, uint64_t(t.page_gen.size()) << kTrackPageBits);
    if (lo >= hi || ranges_overlap(t.freed, lo, uint32_t(hi)) || ranges_overlap(t.foreign, lo, uint32_t(hi))) return Since::EachFrame;
    if (!seen || t.everything > seen) return Since::Compare;
    for (uint64_t p = lo >> kTrackPageBits; p <= (hi - 1) >> kTrackPageBits; ++p)
        if (t.page_gen[size_t(p)] > seen) return Since::Compare;
    return Since::Same;
}
Since buffer_since(const Device& d, const Device::TrackedBuffer& b, uint64_t seen) {
    const Device::Tracking& t = d.track;
    if (!t.exact || b.freed || b.foreign) return Since::EachFrame;
    if (!seen || t.everything > seen) return Since::Compare;
    return b.gen > seen ? Since::Compare : Since::Same;
}
// The generation a comparison made now vouches for (0 where the tracking doesn't).
uint64_t seen_now(const Device& d, Since s) { return s == Since::EachFrame ? 0 : d.track.gen; }
// The same for a vertex buffer: nothing in the frame it was locked in, as
// the pointer the lock gave may be written through until the frame's end. A
// character drawn into its shadow's texture, and its vertices written on
// through the same pointer, would be drawn itself as it was then, and in
// every frame until the next lock. Compared again at each draw of that frame
// and once in the next.
uint64_t buffer_vouched(const Device& d, const Device::TrackedBuffer& b, Since s) { return b.locked == d.swaps ? 0 : seen_now(d, s); }

[[noreturn]] void tracking_missed(const Device& d, const char* what, uint32_t at) {
    unmodelled("QILIN_CHECK_TRACKING",
               strf("%s at %08X changed by swap %u with no lock, registration, destroy or copy seen since it was last compared", what, at, d.swaps));
}

// The game's return addresses on the guest stack (its code section's), for QILIN_TRACE_LOCKS.
std::string stack_trail(const rt::Context& c) {
    std::string out;
    int n = 0;
    for (uint32_t a = c.esp; a < c.esp + 0x600 && n < 8; a += 4) {
        const uint32_t v = ld(c, a);
        if (v >= 0x11000 && v < 0x1EF000) out += strf(" %X", v), ++n;
    }
    return out;
}

// A lock, registration or destroy of a resource (D3D_BlockOnResource, the
// vertex buffer lock, D3DResource_Register) as a write event over its memory.
void track_resource(rt::Context& c, Device& d, uint32_t resource, bool destroy, const char* why) {
    Device::Tracking& t = d.track;
    const bool foreign = c.fs_base != t.draw_thread;
    const uint32_t common = ld(c, resource), type = common & kTypeMask, data = ld(c, resource + 4);
    uint64_t bytes = 0;
    if (type == kTypeVertexBuffer) {
        Device::TrackedBuffer& b = t.buffers[data];
        b.gen = ++t.gen;
        b.locked = d.swaps;
        b.loaded = false;  // (resource_register's to say)
        if (foreign) b.foreign = true;
        else b.freed = destroy;
    } else if (type == kTypeTexture || type == kTypeSurface) {
        gfx::TextureShape shape;
        std::string error;
        if (gfx::texture_shape(ld(c, resource + 12), ld(c, resource + 16), &shape, &error)) {
            bytes = shape.bytes;
            track_write(d, data, bytes, destroy, foreign);
        } else {
            track_everything(d);
        }
    }
    // Index buffers and push buffers aren't kept (indices are read at each
    // draw), nor palettes (a palettized texture's key has its entries).
    if (trace_locks())
        std::fprintf(stderr, "qilin: lock %u %s thread=%08X res=%08X common=%08X data=%08X bytes=%llu%s\n", d.swaps, why, c.fs_base,
                     resource, common, data, static_cast<unsigned long long>(bytes), stack_trail(c).c_str());
}

// VOID D3D_BlockOnResource(D3DResource*): waits until the GPU is done with
// the resource, before the CPU writes it. The renderer copies what it draws
// from guest memory when it draws, so the GPU never holds guest memory.
// A frame buffer is the exception: the CPU locks it to read or write
// pixels (the disc-error screen draws its message into the front buffer),
// so its image is copied into guest memory first (cpu_frame_to_guest).
void cpu_frame_to_guest(rt::Context& c, Device& d, uint32_t index);
void sweep_vertex_runs(Device& d, uint32_t idle);
constexpr uint32_t kLoaderState = 0x510F5C;  // the scene loader's (host::script_there)
void age_vertex_runs(Device& d, uint32_t idle, uint32_t parts);
uint32_t swaps_for(const Device& d, uint32_t console_swaps);
void measure_swap_rate(Device& d);
void sweep_textures(const uint8_t* guest, Device& d);
void keep_room(Device& d);
void flush_cpu_frames(rt::Context& c, Device& d);
void hand_back_target(rt::Context& c, Device& d, uint32_t data);
void drop_freed_target(Device& d, uint32_t data);
Device::TargetTexture& texture_target(rt::Context& c, Device& d, uint32_t data, uint32_t w, uint32_t h, uint32_t fmt, uint32_t pitch,
                                      uint32_t scale = 0, bool overwritten = false);

void block_on_resource(rt::Context& c) {
    const uint32_t from = ld(c, c.esp);
    const bool destroy = from == host::layout_address(kReturnFromDestroy);
    // A surface that is a level of a texture (GetSurfaceLevel's) released:
    // D3D_DestroyResource frees its header only, and its pixels stay the
    // texture's, as the GPU drew them. A dying imp's shadow (0x116530) is
    // drawn once and its surface let go at once: read back here, it waited
    // for the GPU, and was projected from then on from 64x64 texels.
    if (destroy && !destroy_frees_data(ld(c, arg(c, 0)))) return ret(c, c.eax, 4);
    if (from != host::layout_address(kReturnFromDestroy) && from != host::layout_address(kReturnFromLock2D) && trace_locks())
        std::fprintf(stderr, "qilin: D3D_BlockOnResource from %08X\n", from);
    if (g_device) ++g_device->memory_epoch;
    if (g_device) g_device->vertex_buffer_locked(ld(c, arg(c, 0) + 4));  // should it be a vertex buffer
    // A texture the GPU drew or copied into: its texels come back to guest
    // memory before the CPU touches them (a lock reaches here), or go with
    // the memory when it's freed.
    if (g_device && destroy) drop_freed_target(*g_device, ld(c, arg(c, 0) + 4));
    else if (g_device) hand_back_target(c, *g_device, ld(c, arg(c, 0) + 4));
    if (g_device)
        for (uint32_t i = 0; i < g_device->frame_buffers.size(); ++i)
            if (g_device->frame_buffers[i] == arg(c, 0)) cpu_frame_to_guest(c, *g_device, i);
    if (g_device) track_resource(c, *g_device, arg(c, 0), from == host::layout_address(kReturnFromDestroy), from == host::layout_address(kReturnFromDestroy) ? "destroy" : "lock");
    ret(c, c.eax, 4);
}

// BYTE* D3DVertexBuffer_Lock2(D3DVertexBuffer*, DWORD Flags): the data's
// address in the contiguous-memory window, as the original returns it. (The
// original also puts a wait for the GPU in the command buffer; see BlockOnResource.)
void vertex_buffer_lock2(rt::Context& c) {
    if (g_device) g_device->vertex_buffer_locked(ld(c, arg(c, 0) + 4));  // its vertices may change: compared again at their next draw
    if (g_device) track_resource(c, *g_device, arg(c, 0), false, "lock");
    ret(c, ld(c, arg(c, 0) + 4) | rt::kRamCachedAlias, 8);
}

// ULONG D3DResource_Release(D3DResource*): as the original. A surface's
// parent texture is released with it, and a resource the device still holds
// (internal references) stays. One with neither is destroyed by D3D's own
// D3D_DestroyResource (lifted), which frees it to the game's allocator.
uint32_t release(rt::Context& c, uint32_t r) {
    const uint32_t common = ld(c, r);
    if ((common & kRefMask) == 0) unmodelled("D3DResource_Release", strf("releasing %08X, which has no references", r));
    if ((common & kRefMask) == 1) {
        // The last reference: a surface of a texture releases its texture,
        // and a resource the device no longer holds either is destroyed.
        if ((common & kTypeMask) == kTypeSurface && ld(c, r + 20)) release(c, ld(c, r + 20));
        if (!(ld(c, r) & kIntRefMask)) {
            host::call_guest(c, host::layout_address(0x175890), {r});  // D3D_DestroyResource, lifted
            return 0;
        }
    }
    const uint32_t now = ld(c, r) - 1;
    st(c, r, now);
    return now & kRefMask;
}

void resource_release(rt::Context& c) {
    const uint32_t refs = release(c, arg(c, 0));
    ret(c, refs, 4);
}

// VOID D3DResource_Register(D3DResource*, PVOID pBase): a resource loaded
// from a file (an XPR bundle) has its data offset made an address. As the
// original: Data += pBase, masked to a physical address except for push buffers.
void resource_register(rt::Context& c) {
    const uint32_t r = arg(c, 0);
    uint32_t data = ld(c, r + 4) + arg(c, 1);
    if ((ld(c, r) & kTypeMask) != kTypePushBuffer) data &= 0x0FFFFFFF;
    st(c, r + 4, data);
    // Its data was just read into memory: a write event over it (what the
    // CPU writes, above), which also ends a destroyed resource's claim there.
    if (g_device) track_resource(c, *g_device, r, false, "register");
    if (g_device && (ld(c, r) & kTypeMask) == kTypeVertexBuffer) g_device->track.buffers[data].loaded = true, g_device->track.loaded.insert(data);
    ret(c, c.eax, 8);
}

// ULONG D3DDevice_Release(): as the original (0x173EF0), the device's count
// down by one, returning it; the last reference tears the device down
// (frees its resources, zeroes it), which the game does only when it
// shuts down, and stops the runtime here.
void device_release(rt::Context& c) {
    device("D3DDevice_Release");
    const uint32_t refs = ld(c, g_device_storage + host::device_offset(kDevRefs));
    if (refs <= 1) unmodelled("D3DDevice_Release", "releasing the device's last reference (tearing it down)");
    st(c, g_device_storage + host::device_offset(kDevRefs), refs - 1);
    ret(c, refs - 1, 0);
}

// BOOL D3DResource_IsBusy(D3DResource*): as the original (0x175AD0), busy
// while the device holds it (an internal reference on it, or for a surface
// on its texture); else the GPU is done with it (draws copy what they
// read, so it never runs behind the CPU here), and its lock fence is cleared.
void resource_is_busy(rt::Context& c) {
    uint32_t r = arg(c, 0);
    auto held = [&](uint32_t x) { return (ld(c, x) & kIntRefMask) != 0; };
    if ((ld(c, r) & kTypeMask) == kTypeSurface && ld(c, r + 20)) {
        if (held(r) || held(ld(c, r + 20))) return ret(c, 1, 4);
        r = ld(c, r + 20);
    }
    if (held(r)) return ret(c, 1, 4);
    st(c, r + 8, 0);
    ret(c, 0, 4);
}

// VOID D3DDevice_SetVerticalBlankCallback(D3DVBLANKCALLBACK)
void set_vertical_blank_callback(rt::Context& c) {
    device("D3DDevice_SetVerticalBlankCallback").vblank_callback = arg(c, 0);
    ret(c, c.eax, 4);
}

// VOID D3DDevice_SetGammaRamp(DWORD Flags, CONST D3DGAMMARAMP*): the
// display's ramp, 256 entries per channel (red, green, blue, a byte each).
// It applies to what's shown from the next frame (or at once with
// D3DSGR_IMMEDIATE, the same thing here): frames written with --dump-frames
// go through it.
void set_gamma_ramp(rt::Context& c) {
    Device& d = device("D3DDevice_SetGammaRamp");
    const uint32_t ramp = arg(c, 1);
    for (uint32_t k = 0; k < 3; ++k)
        for (uint32_t i = 0; i < 256; ++i) d.gamma[k][i] = rt::ld8(mem(c), ramp + k * 256 + i, 0);
    d.renderer->set_gamma_ramp(d.gamma);  // the window shows frames through it too
    ret(c, c.eax, 8);
}

// VOID D3DDevice_BlockUntilIdle(): waits for the GPU.
void block_until_idle(rt::Context& c) {
    device("D3DDevice_BlockUntilIdle").renderer->flush();
    ret(c, c.eax, 0);
}

// HRESULT D3DDevice_Clear(DWORD Count, CONST D3DRECT*, DWORD Flags, D3DCOLOR,
//     float Z, DWORD Stencil): the render target and depth buffer within the
//     viewport, as the original (0x176970) clears them: each rectangle given
//     (D3DRECT: x1, y1, x2, y2) clipped to the viewport, or with none, the
//     viewport itself. (The game draws every character's silhouette into
//     one 256×256 texture, cleared whole before each.)
std::pair<uint32_t, uint32_t> surface_size(const rt::Context& c, uint32_t surf);
std::pair<uint32_t, uint32_t> apply_target(rt::Context& c, Device& d, const char* fn, bool overwritten = false);
void hand_back_target(rt::Context& c, Device& d, uint32_t data);
bool trace_draws(const Device& d) {
    static const std::pair<uint32_t, uint32_t> range = [] {
        const char* e = std::getenv("QILIN_TRACE_DRAWS");
        if (!e || !*e) return std::pair<uint32_t, uint32_t>{1, 0};
        char* end = nullptr;
        const uint32_t a = uint32_t(std::strtoul(e, &end, 10));
        return std::pair<uint32_t, uint32_t>{a, *end == ',' ? uint32_t(std::strtoul(end + 1, nullptr, 10)) : a};
    }();
    return g_capture.log || (d.swaps >= range.first && d.swaps <= range.second);
}

// QILIN_TRACE_MATCH=a|b: only the lines with one of them in.
bool trace_wanted(const std::string& line) {
    static const char* match = std::getenv("QILIN_TRACE_MATCH");
    if (!match) return true;
    for (std::string_view m = match; !m.empty();) {
        const size_t bar = m.find('|');
        if (line.find(m.substr(0, bar)) != std::string::npos) return true;
        m = bar == std::string_view::npos ? std::string_view() : m.substr(bar + 1);
    }
    return false;
}
void trace_line(const std::string& line) {
    if (g_capture.log) {
        static const qilin::ProfileRedaction privacy;
        std::string safe_line = line;
        privacy.redact(safe_line);
        std::fputs(safe_line.c_str(), g_capture.log);
        g_trace_matched = true;
        // What a render target holds changes with each draw and clear into it.
        if (line.starts_with("draw ") || line.starts_with("clear "))
            if (const size_t at = line.find(" rt="); at != std::string::npos) ++g_capture.version[uint32_t(std::strtoul(line.c_str() + at + 4, nullptr, 16))];
        return;
    }
    if (trace_wanted(line)) std::fputs(line.c_str(), stderr), g_trace_matched = true;
}

// Vulkan's attachment clears write all four channels: a partial clear is a
// triangle drawn over each rectangle through the channels' write mask.
void clear_color_channels(gfx::Renderer& renderer, std::span<const gfx::Rect> rects, uint8_t mask, const float rgba[4]) {
    static const auto vertex = [] {
        gfx::spv::Builder shader(gfx::spv::Stage::Vertex);
        const auto vec4 = shader.t_vec(4);
        const auto position = shader.input(vec4, 0), color = shader.input(vec4, 1);
        const auto dst = shader.builtin_var(gfx::spv::Storage::Output, vec4, gfx::spv::builtin::Position);
        const auto varying = shader.output(vec4, 0);
        shader.store(dst, shader.load(vec4, position));
        shader.store(varying, shader.load(vec4, color));
        return shader.finish({position, color, dst, varying});
    }();
    static const auto fragment = [] {
        gfx::spv::Builder shader(gfx::spv::Stage::Fragment);
        const auto vec4 = shader.t_vec(4);
        const auto color = shader.input(vec4, 0), dst = shader.output(vec4, 0);
        shader.store(dst, shader.load(vec4, color));
        return shader.finish({color, dst});
    }();
    static constexpr float triangle[] = {-1, -1, 0, 1, 3, -1, 0, 1, -1, 3, 0, 1};
    static constexpr float vs_uniforms[gfx::nv2a::kVsUniformVec4s * 4]{};
    static constexpr float fs_uniforms[gfx::nv2a::kFsUniformVec4s * 4]{};
    gfx::DrawCmd cmd;
    cmd.vs_key = 0x436C6561725F5653ull;  // "Clear_VS"
    cmd.fs_key = 0x436C6561725F4653ull;  // "Clear_FS"
    cmd.vs_code = &vertex;
    cmd.fs_code = &fragment;
    cmd.vs_uniforms = vs_uniforms;
    cmd.fs_uniforms = fs_uniforms;
    cmd.inputs = 3;
    cmd.constant_inputs = 2;
    cmd.attributes[0] = triangle;
    cmd.attributes[1] = rgba;
    cmd.vertex_count = 3;
    cmd.write_mask = mask;
    for (const gfx::Rect& rect : rects) {
        cmd.scissor = rect;
        renderer.draw(cmd);
    }
}

void new_depth(rt::Context& c, Device& d, bool wiped);  // within the 3D scene (with issue_draw)

// How much narrower the flat pieces are drawn, for their own shape on a
// picture wider than 4:3 (issue_draw): 1 for not at all.
float hud_squeeze(const Device& d) {
    const platform::Settings* s = d.config.settings;
    return s && s->hud != platform::Settings::Hud::Stretched && d.aspect > 4.0f / 3.0f + 1e-3f ? (4.0f / 3.0f) / d.aspect : 1.0f;
}

// The same for the button scenes' bat. On the butler's page, which has one
// too, the game draws in a 4:3 part of the frame: there it has its shape.
float bat_squeeze(rt::Context& c, const Device& d) {
    if (!drawing_screen_model()) return 1.0f;
    const uint32_t view = g_device_storage + host::device_offset(kDevViewport);
    const auto size = surface_size(c, ld(c, g_device_storage + host::device_offset(kDevRenderTarget)));
    return ld(c, view) == 0 && ld(c, view + 8) == size.first ? hud_squeeze(d) : 1.0f;
}

void clear(rt::Context& c) {
    Device& d = device("D3DDevice_Clear");
    const uint32_t count = arg(c, 0), rects = arg(c, 1), color = arg(c, 3), stencil = arg(c, 5);
    uint32_t flags = arg(c, 2);
    const uint32_t zbits = arg(c, 4);
    float z;
    std::memcpy(&z, &zbits, 4);
    if (flags & ~(kClearTarget | kClearZBuffer | kClearStencil)) unmodelled("D3DDevice_Clear", strf("flags %#x", flags));
    // No depth surface set: nothing for the depth and stencil flags to clear
    // (the renderer's device depth stays as a later SetRenderTarget finds it).
    if (!ld(c, g_device_storage + host::device_offset(kDevDepth))) flags &= ~(kClearZBuffer | kClearStencil);
    if (!flags) {
        ret(c, 0, 24);
        return;
    }
    const int32_t vx1 = int32_t(ld(c, g_device_storage + host::device_offset(kDevViewport))), vy1 = int32_t(ld(c, g_device_storage + host::device_offset(kDevViewport) + 4));
    const int32_t vx2 = vx1 + int32_t(ld(c, g_device_storage + host::device_offset(kDevViewport) + 8)), vy2 = vy1 + int32_t(ld(c, g_device_storage + host::device_offset(kDevViewport) + 12));
    std::vector<gfx::Rect> list;
    const uint32_t n = rects && count ? count : 1;
    // (The depth under the button scenes' bat, where the bat is: issue_draw.)
    const float squeeze = bat_squeeze(c, d), middle = float(vx1 + vx2) * 0.5f;
    for (uint32_t i = 0; i < n; ++i) {
        int32_t x1 = vx1, y1 = vy1, x2 = vx2, y2 = vy2;
        if (rects && count) {
            int32_t left = int32_t(ld(c, rects + 16 * i)), right = int32_t(ld(c, rects + 16 * i + 8));
            if (squeeze != 1) left = int32_t(std::floor(middle + (float(left) - middle) * squeeze)), right = int32_t(std::ceil(middle + (float(right) - middle) * squeeze));
            x1 = std::max(vx1, left), y1 = std::max(vy1, int32_t(ld(c, rects + 16 * i + 4)));
            x2 = std::min(vx2, right), y2 = std::min(vy2, int32_t(ld(c, rects + 16 * i + 12)));
        }
        if (x2 > x1 && y2 > y1) list.push_back({x1, y1, uint32_t(x2 - x1), uint32_t(y2 - y1)});
    }
    if (list.empty()) {  // nothing inside the viewport: nothing to do
        ret(c, 0, 24);
        return;
    }
    uint32_t f = 0;
    // D3DCLEAR_TARGET's bits are the channels, R (0x10), G, B, A (0x80): the write mask's order.
    const uint8_t mask = uint8_t((flags & kClearTarget) >> 4);
    if (mask == 0xF) f |= gfx::kClearColor;
    if (flags & kClearZBuffer) f |= gfx::kClearDepth;
    if (flags & kClearStencil) f |= gfx::kClearStencil;
    const float rgba[4] = {float((color >> 16) & 0xFF) / 255.0f, float((color >> 8) & 0xFF) / 255.0f, float(color & 0xFF) / 255.0f,
                           float(color >> 24) / 255.0f};
    // All of the target in every channel (each silhouette begins so): what
    // it held before, on the GPU or in guest memory, isn't wanted.
    const auto [tw, th] = surface_size(c, ld(c, g_device_storage + host::device_offset(kDevRenderTarget)));
    const bool whole = mask == 0xF && std::ranges::any_of(list, [w = tw, h = th](const gfx::Rect& r) {
        return r.x <= 0 && r.y <= 0 && int64_t(r.x) + r.w >= w && int64_t(r.y) + r.h >= h;
    });
    apply_target(c, d, "D3DDevice_Clear", whole);
    if (trace_draws(d))
        trace_line(strf("clear %u rt=%08X flags=%x color=%08X z=%g s=%u rects=%zu first=%d,%d %ux%u\n", d.swaps,
                     ld(c, ld(c, g_device_storage + host::device_offset(kDevRenderTarget)) + 4), flags, color, double(z), stencil & 0xFF, list.size(), list[0].x, list[0].y,
                     list[0].w, list[0].h));
    if (whole && std::ranges::find(d.frame_buffers, ld(c, g_device_storage + host::device_offset(kDevRenderTarget))) != d.frame_buffers.end())
        d.across.from = 1, d.across.to = 0;  // (what was there is gone)
    if (f & gfx::kClearDepth) new_depth(c, d, whole);
    if (f) d.renderer->clear(list.data(), uint32_t(list.size()), f, rgba, z, stencil & 0xFF);
    if (mask && mask != 0xF) clear_color_channels(*d.renderer, list, mask, rgba);
    if ((flags & kClearTarget) && !d.targets.empty()) {
        const uint32_t data = ld(c, ld(c, g_device_storage + host::device_offset(kDevRenderTarget)) + 4);
        if (auto target = d.targets.find(data); target != d.targets.end()) {
            target->second.guest_current = false;
            bool& empty = target->second.texture.empty_edges;
            empty = color == 0 && (whole || empty);
        }
    }
    ret(c, 0, 24);
}

// The volume as set, or none while another window has the focus with
// mute_unfocused on (followed at each Swap: mute_follows_focus).
void apply_volume(Device& d, const platform::Settings& s) {
    d.muted = s.mute_unfocused && d.config.window && d.config.input && !d.config.input->focused();
    set_output_volume(d.muted || s.muted ? 0.0f : float(s.volume) / 100.0f);
}
void mute_follows_focus(Device& d) {
    const platform::Settings* s = d.config.settings;
    if (s && d.config.window && d.config.input && (s->mute_unfocused || d.muted) && d.muted == d.config.input->focused()) apply_volume(d, *s);
}

void prepare_shadow_shaders(Device& d);

// The part of the frame with a picture in it, for what is shown beside it.
void give_across(Device& d) {
    if (d.picture.beside <= 0) return;
    Device::Across& a = d.across;
    const auto now = std::chrono::steady_clock::now();
    const float gone = std::min(std::chrono::duration<float>(now - std::exchange(a.at, now)).count(), 0.1f);
    if (a.to > a.from) a.left = std::max(a.from, 0.0f), a.right = std::min(a.to, 1.0f);
    a.from = 1, a.to = 0;
    const bool narrow = a.left > 0.01f || a.right < 0.99f;
    a.strength = narrow ? std::min(a.strength + gone * 3, 1.0f) : 0;
    if (narrow) d.renderer->narrow(a.left, a.right, a.strength);
    else d.renderer->narrow(0, 1, 1);  // (the window's own bars, where it has any: always)
}

// The game's pictures of the controller's buttons as the player's own
// (own_buttons): looked at a few times a second, for a setting changed or
// another thing played with.
void give_buttons(Device& d) {
    const platform::Settings* s = d.config.settings;
    if (!s || !s->own_buttons) {
        if (d.packs.own_generation()) d.packs.set_own({}), d.button_faces = {}, d.button_pictures.clear();
        return;
    }
    const uint32_t size = 64 * std::clamp(d.renderer->resolution_scale_y(), 2u, 4u);
    if (d.packs.own_generation() && d.swaps % 12 && size == d.button_size) return;
    ui::ButtonFaces faces = d.menu ? d.menu->button_faces()
                                   : ui::button_faces(*s, s->pad, ui::PlayedWith::Keyboard, {}, ui::menu_lang(s->menu_language, s->language));
    if (d.packs.own_generation() && faces == d.button_faces && size == d.button_size) return;
    if (std::exchange(d.button_size, size) != size || d.button_pictures.size() > 64) d.button_pictures.clear();
    std::unordered_map<std::string, std::shared_ptr<const PackImage>> pictures;
    for (size_t k = 0; k < faces.size(); ++k) {
        std::shared_ptr<const PackImage>& picture = pictures[ui::kButtonPictures[k].texture];
        if (faces[k].kind == ui::ButtonFace::Original) continue;
        const auto drawn = std::ranges::find(d.button_pictures, faces[k], [](const auto& p) -> const ui::ButtonFace& { return p.first; });
        if (drawn != d.button_pictures.end()) {
            picture = drawn->second;
            continue;
        }
        auto image = std::make_shared<PackImage>();
        image->width = image->height = size;
        image->pixels = ui::draw_button(faces[k], size);
        picture = image;
        d.button_pictures.emplace_back(faces[k], picture);
    }
    d.button_faces = std::move(faces);
    d.packs.set_own(std::move(pictures));
}

// What the graphics card couldn't do and the renderer goes on without: the
// player's settings stay as they are, and what to change is said, one at a time.
// (The last run's end before that, once.)
void note_left_out(Device& d) {
    if (gfx::g_left_out.load(std::memory_order_relaxed))
        d.again.left_out(gfx::g_left_out.exchange(0), std::chrono::duration<double>(host::clock::now().time_since_epoch()).count());
}
void tell_refused(Device& d) {
    if (d.menu && !d.menu->banner_up())
        if (std::string ended = host::take_last_end(); !ended.empty()) return d.menu->banner(std::move(ended));
    const uint32_t refused = gfx::g_refused.load();  // (before the next: the renderer sets that one first)
    note_left_out(d);
    if (!refused || !d.menu || d.menu->banner_up()) return;
    const uint32_t one = refused & (~refused + 1);
    if (d.again.trying() & one) return;  // (its answer first: it may be back)
    gfx::g_refused &= ~one;
    if ((d.again.out() & one) && !d.again.to_tell(one)) return;  // (tried again and refused again: said already)
    switch (one) {
        case gfx::kRefusedCard: d.menu->banner("The best graphics card couldn't be started, so another one draws the game. Update the first one's driver, then restart the computer."); break;
        case gfx::kRefusedChosen: d.menu->banner("The graphics card chosen on the menu's Display page isn't there or couldn't be started, so the best one draws the game."); break;
        case gfx::kRefusedScale: d.menu->banner("The graphics card has no memory for this render resolution, so a lower one is drawn. Choose a lower one on the menu's Display page."); break;
        case gfx::kRefusedSmaa: d.menu->turned_off("SMAA"); break;
        case gfx::kRefusedFsr1: d.menu->turned_off("AMD FSR 1 upscaling"); break;
        case gfx::kRefusedFsr3: d.menu->turned_off("AMD FSR 3"); break;
        case gfx::kRefusedBetween: d.menu->turned_off("FSR 3 frame generation"); break;
        case gfx::kRefusedEffects: d.menu->turned_off(d.picture.occlusion > 0 ? "Shade in corners (ambient occlusion)" : "Glow around lights"); break;
        default: break;
    }
}

// What went wrong outside the picture since the last frame, said over it:
// the game shows a save it couldn't write or a disc it can't read in its own
// words at best, and an image that couldn't be written not at all. And the
// window's focus, for a report's events.
void tell_troubles(Device& d) {
    if (d.config.input) {
        static bool focused = true;
        if (const bool now = d.config.input->focused(); now != focused) focused = now, host::note_event(now ? "the window has the focus" : "another window has the focus");
    }
    if (!d.menu) return;  // (kept until there is one)
    if (const uint64_t failed = gfx::png_failures(); failed != g_images_failed && !g_capture.log) {
        host::Notice none = host::Notice::None;  // (a save that failed is said first, this at the next frame)
        if (host::g_notice.compare_exchange_strong(none, host::Notice::ImageFailed)) g_images_failed = failed;
    }
    switch (host::g_notice.exchange(host::Notice::None)) {
        case host::Notice::None: break;
        case host::Notice::SaveFailed: d.menu->banner("The game couldn't write its save: is the disk full or write-protected?"); break;
        case host::Notice::SaveWaits: d.menu->banner("The disk doesn't take the save (full, locked, or its drive gone?). It is kept, and tried again until it's written."); break;
        case host::Notice::SaveWritten: d.menu->banner("The save that had to wait is on the disk now."); break;
        case host::Notice::DiscGone: d.menu->banner("The game's files can't be read: is the drive they are on still connected?"); break;
        case host::Notice::ImageFailed: d.menu->banner("A picture couldn't be saved: is the disk full?"); break;
        case host::Notice::Mods:
            if (std::string said = host::mods::notice(); !said.empty()) d.menu->banner(std::move(said));
            break;
    }
}

// The settings in effect: the picture and texture filtering, the volume,
// the keyboard's keys and rumble (the settings menu calls it as they change).
void apply_settings(Device& d, const platform::Settings& s) {
    gfx::Picture& p = d.picture;
    p.scaling = gfx::Picture::Scaling(uint8_t(s.scaling));
    p.smooth = s.smooth;
    p.fsr = s.fsr;
    p.sharpness = float(s.sharpness) / 100.0f;
    p.smaa = s.smaa;
    p.fsr3 = s.fsr3 != platform::Settings::Fsr3::Off;
    p.fsr3_ratio = platform::fsr3_ratio(s.fsr3);
    p.fsr3_fg = p.fsr3 && s.fsr3_fg;
    p.occlusion = float(s.ambient_occlusion) / 100.0f, p.glow = float(s.glow) / 100.0f;
    // Off, the pages aren't followed: turned on again in a room, the menu
    // showed it with the sides of the last page over it.
    if (std::exchange(p.beside, float(s.beside) / 100.0f) > 0 && p.beside <= 0) d.across = {}, d.renderer->narrow(0, 1, 1);
    p.look = gfx::Picture::Look(uint8_t(s.look));
    p.scanlines = float(s.scanlines) / 100.0f;
    p.mask = float(s.mask) / 100.0f;
    p.vsync = s.vsync;
    p.adaptive_vsync = s.adaptive_vsync;
    p.own_rotation = s.own_rotation;
    p.exclusive = s.exclusive_fullscreen && !p.window_anew;  // (once the picture didn't reach the screen: no more in this run)
    p.brightness = float(s.brightness) / 100.0f, p.contrast = float(s.contrast) / 100.0f, p.gamma = float(s.gamma) / 100.0f;
    p.saturation = float(s.saturation) / 100.0f;
    p.colour_aid = gfx::Picture::ColourAid(uint8_t(s.colour_aid));
    p.low_latency = s.low_latency;
    // Virtual time paces frames by the console's vblanks, or at --virtual-rate.
    d.frame_rate = !host::clock::is_virtual()     ? s.frame_rate
                   : host::clock::virtual_rate() ? platform::Settings::FrameRate::Unlimited
                                                 : platform::Settings::FrameRate::Original;
    // Not with the console's 30, which has a refresh to spare, nor in virtual time.
    p.shortest = s.shortest_delay && d.frame_rate != platform::Settings::FrameRate::Original && !host::clock::is_virtual();
    p.low_latency |= p.shortest;
    // (At the display's own rate and above, each refresh has its frame.)
    if (d.config.window)
        d.config.window->set_even_refresh(s.match_refresh && s.vsync && d.frame_rate <= platform::Settings::FrameRate::Sixty && !host::clock::is_virtual());
    p.aspect = d.aspect ? d.aspect : 16.0f / 9.0f;  // a new shape comes with the game's next frame (update_aspect)
    d.renderer->set_picture(p);
    d.renderer->set_anisotropy(s.anisotropy);
    // Texture packs: textures/load and textures/dump in the data folder (none
    // without one: a test program), taken up at the next frame's end.
    if (!d.config.settings_folder.empty()) {
        const std::filesystem::path textures = qilin::native_path(d.config.settings_folder) / "textures";
        d.packs.configure(s.texture_packs ? textures / "load" : std::filesystem::path{}, s.dump_textures ? textures / "dump" : std::filesystem::path{},
                          {.max_size = s.texture_pack_size, .blocks = d.renderer->takes_blocks(), .bc7 = d.renderer->takes_bc7(), .sharpen = s.sharp_textures});
    }
    prepare_shadow_shaders(d);
    apply_volume(d, s);
    set_sound_options({float(s.music_volume) / 100.0f, float(s.effects_volume) / 100.0f, float(s.movie_volume) / 100.0f,
                       float(s.speech_volume) / 100.0f, float(s.balance) / 100.0f, s.mono, s.night_mode, s.headphones, s.sound_delay, s.show_sounds || s.rumble_sounds,
                       s.frame_rate == platform::Settings::FrameRate::Original || host::clock::is_virtual_console()});
    // The sound's device and layout as they change. The first call only
    // notes them: the runtime has opened the sound by then, with
    // --audio-channels where it was given.
    if (const auto was = std::exchange(d.sound, Device::Sound{s.channels, s.sound_device})) {
        if (was->channels != s.channels) set_audio_channels(s.channels);
        if (was->device != s.sound_device) set_audio_device(s.sound_device);
    }
    if (platform::Input* in = d.config.input) {
        in->set_keys(s.keys);
        in->set_pad(s.pad);
        in->set_rumble(s.rumble);
        in->set_rumble_strength(s.rumble_strength);
        in->set_stick_deadzone(s.stick_deadzone);
    }
}

// The shape the settings ask for (auto: the screen the window is on, looked
// at every 64 frames, so moving the window to another screen follows it),
// given to the game between frames: the frame it draws next is the first
// at the new shape, and is shown at it.
//
// The render resolution with it (auto: the size the picture is shown at,
// looked at as often), the renderer's images made again at it when it changes.
void update_aspect(rt::Context& c, Device& d, bool settings_changed) {
    const platform::Settings* s = d.config.settings;
    if (!s || (!settings_changed && d.aspect && d.swaps % 64)) return;
    const auto [shown_w, shown_h] = dump_shown();  // (without a window, QILIN_DUMP_SHOWN's is the screen)
    const float screen = d.config.window ? d.config.window->screen_aspect() : shown_w && shown_h ? float(shown_w) / float(shown_h) : 0.0f;
    const float aspect = game_aspect_ratio(platform::aspect_ratio(*s, screen));
    set_game_aspect(mem(c), aspect, true, float(s->view_width) / 100.0f);  // (nothing, if both are as they were)
    if (aspect != d.aspect) {
        d.aspect = aspect;
        d.picture.aspect = aspect;
        d.renderer->set_picture(d.picture);
    }
    uint32_t shown = 480;
    if (d.config.window) {
        uint32_t ww = 0, wh = 0;
        d.config.window->pixel_size(&ww, &wh);
        if (ww && wh) shown = platform::lines_shown(*s, aspect, ww, wh);
    }
    uint32_t sx = 1, sy = 1;
    platform::resolution_scale(*s, aspect, shown, &sx, &sy);
    // (Compared with what was asked for last: one the graphics card has no
    // room for is drawn lower, and isn't tried again until it changes.)
    if (const std::pair<uint32_t, uint32_t> asked{sx, sy}; std::exchange(d.scale_asked, asked) != asked) {
        d.renderer->set_resolution_scale(sx, sy);
        for (auto& [data, target] : d.targets) target.guest_current = false;
    }
}

// The motors and the sound alone: under the settings menu, and in photo mode (play_frame), in which the game's clocks go on.
void quiet(Device& d, bool on) {
    if (on ? d.quiet++ > 0 : !d.quiet || --d.quiet > 0) return;
    pause_audio(on);
    if (d.config.input) d.config.input->pause_rumble(on);
}

// The game standing still: under the settings menu, and while the system
// keeps the window's thread or the app away. The motors rest and take up the
// game's rumble after (stopped, it stayed off until the game set it again),
// the sound waits, and the time is taken off every clock the game reads, so
// nothing jumps. One reason can come within another (the menu open, then the
// app sent away): the game goes on when the last is over.
void stand_still(Device& d, bool on) {
    if (on) {
        if (d.still++) return;
        quiet(d, true);
        host::game_clock_pause(true);  // the time-stamp counter and KeTickCount
        d.still_from = host::clock::now();
        leave_out_sleep(d, d.still_from);  // (one before this: a sleep from here on is in the time away)
        return;
    }
    if (!d.still || --d.still) return;
    host::game_clock_pause(false);
    quiet(d, false);
    leave_out(d, host::clock::now() - d.still_from);
}

#if defined(QILIN_IOS)
void park_in_background(Device& d);
#endif

// The window's events (the settings menu's first); closing the window, or
// the menu's Quit, stops the runtime.
void pump_window(Device& d) {
    platform::Window* w = d.config.window;
    if (!w && d.config.input && host::sched::on_main_thread()) host::device_script_frame(*d.config.input);
    if (!w || !host::sched::on_main_thread()) return;  // SDL's events belong to the first thread (macOS)
#if defined(QILIN_IOS)
    g_pumping = true;
#endif
#if !defined(QILIN_IOS) && !defined(__ANDROID__)
    // Awake again (or the screen gone dark, which on many laptops comes long before the sleep): nobody plays just now.
    if (d.menu) {
        const bool dark = w->take_screen_dark();
        const uint32_t sleeps = host::times_slept(host::clock::now());
        if (std::exchange(d.sleeps, sleeps) != sleeps || dark) d.menu->computer_slept();
    }
#endif
    if (ui::Menu* m = d.menu.get()) w->pump(d.config.input, [m](const SDL_Event& e) { return m->handle(e); });
    else w->pump(d.config.input);
    // (Here, so that it is heard under the menu and in the background too; what the GPU has is let go at the next Swap.)
    if (w->take_low_memory()) {
        d.packs.low_memory(), d.pack_low = true;
        host::note_event("the system is short of memory");
    }
    if (const platform::Settings* s = d.config.settings) {
        const bool battery = s->battery_limit && platform::Window::on_battery();
        if (battery != std::exchange(d.on_battery, battery) && s->battery_limit)
            std::printf("qilin_run: %s\n", battery ? strf("on battery: at most %u frames a second", s->battery_limit).c_str() : "on mains power: no battery limit");
    }
#if defined(QILIN_IOS)
    g_pumping = false;
#endif
    // Whether the player was told that quitting loses a save that waits for the
    // disk. Once that one is written, a later one that waits is told of anew.
    static bool told = false;
    if (told && !host::save_waits_for_disk()) told = false;
    if (g_stop_asked || w->quit_requested() || (d.menu && d.menu->quit_requested())) {
        // In the middle of a save, or with one that waits (a book found just
        // after another save was lost): the game goes on until the file is
        // closed, two seconds at most (a file it keeps open). The menu, under
        // which it stands still, closes for it.
        static std::optional<std::chrono::steady_clock::time_point> asked;
        if (!asked) asked = std::chrono::steady_clock::now();
        if (std::chrono::steady_clock::now() - *asked < std::chrono::seconds(2) && (host::save_unfinished(d.guest) || host::save_waits_for_disk())) {
            if (d.menu && d.menu->open()) d.menu->close_and_save();
            return;
        }
        // Progress the disk still doesn't take would be lost: said, once,
        // and the window stays. Asked for again, it closes.
        // (Not as the session ends: nobody is there to read it, and the system ends the process.)
        if (!g_stop_asked && !host::session_ending() && d.menu && host::save_waits_for_disk() && !std::exchange(told, true)) {
            asked.reset();
            w->stay_open();
            d.menu->stay_open();
            d.menu->banner("Your last save isn't on the disk yet. Make room or connect its drive, or quit once more to leave without it.");
            std::printf("qilin_run: asked to quit with a save the disk doesn't take: the window stays once\n");
            return;
        }
        // The window closed with the menu open: its changes are saved as
        // its own close saves them (they were lost).
        if (d.menu && d.menu->open()) d.menu->close_and_save();
        w->hide();  // (gone at once: what is still to be saved or written follows)
        std::fflush(stderr);
        host::keep_goals();
        host::keep_runs();
        if (!g_stop_asked) std::printf("qilin_run: the window was closed after %u frames\n", d.swaps);
        std::fflush(stdout);
        host::shutdown_player();
        std::exit(0);
    }
#if defined(QILIN_IOS)
    if (w->background()) park_in_background(d);
#endif
}

#if defined(QILIN_IOS)
// iPadOS: the app out of the front (the home screen, the app switcher, a
// call: window.hpp's background), where no GPU work is allowed. At once,
// wherever the events were pumped (in a frame too), the game parks until
// it's back, as it stands still under the settings menu: what's drawn so far
// finished on the GPU and nothing more drawn, the sound paused, and the time
// away taken off the game's clock (its vblanks) and the sound's. Under the
// menu, which keeps its own pause, only the drawing stops. On return the
// window's swapchain is made again at the next present.
void park_in_background(Device& d) {
    static bool parked = false;  // pump_window below comes back here
    platform::Window* w = d.config.window;
    if (parked || !w || !d.renderer) return;
    parked = true;
    const auto from = host::clock::now();
    park_drawing(d, true);
    host::game_left(true);
    keep_all(d);
    stand_still(d, true);
    std::printf("qilin_run: parked in the background after %u frames\n", d.swaps);
    std::fflush(stdout);
    while (w->background()) {
        pump_window(d);
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    park_drawing(d, false);
    host::game_left(false);
    stand_still(d, false);
    std::printf("qilin_run: back from the background after %.1f s\n", std::chrono::duration<double>(host::clock::now() - from).count());
    std::fflush(stdout);
    parked = false;
}
#endif

// Long frames are logged (stderr, which the player kit keeps in
// run-errors.log), with what most of the time over a usual frame went on
// (long_frames.hpp) and all its parts: the game's own work up to Swap, the
// files it read, pipelines the GPU's compiler made for its draws, textures
// made or written, the waits for the GPU and the display, and presenting
// and pacing. A stutter report then says which it was. Which are long:
// long_frames::is_long.
long_frames::Tally g_long_frames;  // the run's, said as it ends
void note_long_frame(Device& d, std::chrono::steady_clock::time_point present_from) {
    const auto now = std::chrono::steady_clock::now();
    const gfx::Renderer::Costs costs = d.renderer->take_costs();
    const double read_ms = double(take_file_read_ns()) / 1e6, pictures_ms = std::exchange(g_pictures_ms, 0.0);
    static long_frames::Usual usual;
    static long_frames::Budget budget;
    static double worked_before = 0;
    const double worked = host::thread_cpu_ms();
    if (d.frame_began != std::chrono::steady_clock::time_point{}) {
        auto ms = [](auto t) { return std::chrono::duration<double, std::milli>(t).count(); };
        const double total = ms(now - d.frame_began);
        const long_frames::Frame frame{total,           ms(present_from - d.frame_began), read_ms, pictures_ms, costs.pipeline_ms, costs.texture_ms,
                                       costs.gpu_wait_ms, costs.display_wait_ms,           worked - worked_before};
        const double usually = usual.frame().total;
        // What held the frames back, for the frame rate counter.
        if (d.config.window) d.held_back.frame(total, costs.gpu_wait_ms + costs.display_wait_ms, d.paced_ms, d.rate_wanted);
        if (long_frames::is_long(total, usually)) {
            const long_frames::Cause cause = long_frames::cause(frame, usual);
            const char* const mostly = long_frames::kNames[size_t(cause)];
            const double at = std::chrono::duration<double>(now.time_since_epoch()).count();
            g_long_frames.add(cause, total);
            if (total > 100) host::note_event(strf("a frame of %.0f ms, mostly over", total), mostly);
            if (budget.take(at)) {
                if (const uint64_t more = budget.take_left_out())
                    std::fprintf(stderr, "qilin: %llu long frames before this one weren't logged\n", static_cast<unsigned long long>(more));
                std::fprintf(stderr,
                             "qilin: frame %u took %.1f ms (usually %.1f), mostly over %s: the game %.1f ms (files %.1f ms, pictures kept %.1f ms; its thread worked %.1f ms), "
                             "presenting %.1f ms; %u pipelines made for draws, %.1f ms; %u textures made or written, %.1f ms; waited %.1f ms for the GPU, "
                             "%.1f ms for the display; ended at %.3f s on the steady clock\n",
                             d.swaps, total, usually, mostly, frame.game, read_ms, pictures_ms, frame.worked, ms(now - present_from), costs.pipelines, costs.pipeline_ms,
                             costs.textures, costs.texture_ms, costs.gpu_wait_ms, costs.display_wait_ms, at);
            }
        }
        usual.add(frame);
        // A capture's frames (the one that opened it on) are the capture's
        // cost, not the game's: the profile keeps them apart.
        static bool capture_was_open = false;
        profiler::frame(total, ms(present_from - d.frame_began), capture_was_open || g_capture.log != nullptr);
        capture_was_open = g_capture.log != nullptr;
    }
    worked_before = worked;
    d.frame_began = now;
}

bool g_capture_wanted = false;  // a test run asks for a capture

// A test run: if the data folder has selftest.txt when the game starts, its
// lines are played, each "SECONDS what": `key NAME [held SECONDS]` holds a
// key (SDL's name, as in the settings file; a quarter of a second unless
// said), `capture` is F9, `set SECTION NAME = VALUE` changes a setting as the
// menu does (a line of the settings file; the file stays as it was), `quit`
// ends the run. Seconds count from the first
// frame, leaving out the time captures take. The file is renamed
// selftest.ran first, so it runs once. It lets a build be tried on a
// player's machine, on their GPU, without them playing it: the log and the
// captures say what happened.
struct TestStep {
    double at = 0;
    enum What : uint8_t { Down, Up, Capture, Set, Quit } what = Down;
    std::string key;  // or the setting's section and line
};
void test_run(Device& d) {
    static std::vector<TestStep> steps;
    static size_t next = 0;
    static const auto began = host::clock::now();  // (with virtual time, the run's own clock: the same steps every run)
    static const bool loaded = [&] {
        const std::filesystem::path file = qilin::native_path(d.config.settings_folder) / "selftest.txt";
        std::ifstream in(file);
        if (!in) return false;
        const auto unread = [](const std::string& line) { std::printf("qilin_run: selftest.txt: not a step, passed over: %s\n", line.c_str()); };
        for (std::string line; std::getline(in, line);) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            std::istringstream words(line);
            TestStep s;
            std::string what;
            if (!(words >> s.at >> what)) {
                if (const size_t first = line.find_first_not_of(" \t"); first != std::string::npos && line[first] != '#') unread(line);
                continue;
            }
            if (what == "key") {
                double held = 0.25;
                std::string name, more;
                if (!(words >> name)) {
                    unread(line);
                    continue;
                }
                // A name of two words ("Keypad 4", "Left Shift"), then perhaps the time held.
                while (words >> more) {
                    if (more == "held") words >> held;
                    else name += " " + more;
                }
                steps.push_back({s.at, TestStep::Down, name});
                steps.push_back({s.at + held, TestStep::Up, name});
            } else if (what == "capture") {
                steps.push_back({s.at, TestStep::Capture, {}});
            } else if (std::string section, setting; what == "set" && words >> section && std::getline(words, setting)) {
                steps.push_back({s.at, TestStep::Set, "[" + section + "]\n" + setting});
            } else if (what == "quit") {
                steps.push_back({s.at, TestStep::Quit, {}});
            } else {
                unread(line);
            }
        }
        in.close();
        std::ranges::stable_sort(steps, {}, &TestStep::at);
        std::error_code ec;
        std::filesystem::rename(file, std::filesystem::path(file).replace_extension(".ran"), ec);
        std::printf("qilin_run: a test run from %s: %zu steps\n", host::log_path(file).c_str(), steps.size());
        std::fflush(stdout);
        return true;
    }();
    if (!loaded) return;
    // The script's clock stands still through a capture, as the game's step
    // does: a captured frame takes from hundreds of milliseconds to seconds
    // (more at high render resolutions and on slow disks), and on the wall
    // clock the steps after it would land while the game had barely moved.
    // The frame after a capture's last spans its packing and is held too:
    // capture_step, which runs after this, clears g_capture_holds_step then.
    static auto last = began;
    static double now = 0;
    const auto tick = host::clock::now();
    if (!g_capture_holds_step) now += std::chrono::duration<double>(tick - last).count();
    last = tick;
    for (; next < steps.size() && steps[next].at <= now; ++next) {
        const TestStep& s = steps[next];
        switch (s.what) {
            case TestStep::Down:
            case TestStep::Up:
                if (!platform::hold_key(s.key, s.what == TestStep::Down)) std::printf("qilin_run: the test run names a key SDL doesn't know: %s\n", s.key.c_str());
                break;
            case TestStep::Capture: g_capture_wanted = true; break;
            case TestStep::Set: {
                std::vector<std::string> warnings;
                platform::Settings& now_set = *d.config.settings;
                now_set = platform::parse_settings(platform::settings_text(now_set) + "\n" + s.key + "\n", warnings);
                for (const std::string& w : warnings) std::printf("qilin_run: the test run's setting: %s\n", w.c_str());
                apply_settings(d, now_set);
                d.settings_changed = true;
                std::printf("qilin_run: swap %u: the test run set %s\n", d.swaps, s.key.substr(s.key.find('\n') + 1).c_str());
                break;
            }
            case TestStep::Quit:
                std::fflush(stderr);
                std::printf("qilin_run: the test run ended after %u frames\n", d.swaps);
                std::fflush(stdout);
                stop_run(d);
                break;
        }
    }
}

// A capture begins at the Swap after F9 and ends kCaptureFrames later.
void capture_step(rt::Context& c, Device& d) {
    // The frame after a capture's last still spans the time it took to pack.
    static bool g_capture_ended = false;
    if (std::exchange(g_capture_ended, false)) g_capture_holds_step = false;
    if (g_capture.log && d.swaps >= g_capture.until) {
        {   // What had just happened: the trace is often sent without the log.
            char events[8192];
            std::fwrite(events, 1, host::describe_events(events, sizeof events), g_capture.log);
        }
        bool whole = !std::ferror(g_capture.log) && !g_capture.incomplete;
        if (std::fclose(g_capture.log) != 0) whole = false;
        g_capture.log = nullptr;
        gfx::finish_png_writes();  // its frames, still being compressed
        whole = whole && gfx::png_failures() == g_capture.image_failures;
        g_images_failed = gfx::png_failures();  // (said here)
        std::string why;
        const bool packed = gfx::capture::pack_flat_capture(g_capture.dir, &why);
        const auto path = packed ? gfx::capture::archive_for(g_capture.dir) : g_capture.dir;
        const std::string message = "Captured " + std::to_string(kCaptureFrames) + " frames to " + qilin::utf8_path(path) +
                                    (packed ? "" : " (not packed: " + why + ")") +
                                    (whole ? "" : ". Parts of it couldn't be written: is the disk full?");
        std::printf("qilin_run: %s\n", host::log_text(message).c_str());
        std::fflush(stdout);
        if (d.menu) d.menu->banner(message);
        d.frame_began = {};  // its frames aren't long frames
        g_capture_ended = true;
    } else if (g_capture.log) {
        std::fprintf(g_capture.log, "swap %u: time step %.5f s\n", d.swaps, double(std::bit_cast<float>(ld(c, host::layout_address(0x5096C0)))));
    } else if ((d.menu && d.menu->take_capture()) || std::exchange(g_capture_wanted, false)) {
        const auto parent = qilin::native_path(d.config.settings_folder) / "captures";
        // The pictures and render targets of a scene, and the .tar beside
        // them until they're packed: refused before the frames are held up,
        // not found out after.
        std::error_code space_ec;
        const auto space = std::filesystem::space(qilin::native_path(d.config.settings_folder), space_ec);
        if (!space_ec && space.available < gfx::capture::kRoom) {
            const std::string message = strf("No capture was made: %llu MB are free on the disk, and one needs %llu.",
                                             static_cast<unsigned long long>(space.available >> 20), static_cast<unsigned long long>(gfx::capture::kRoom >> 20));
            std::printf("qilin_run: %s\n", message.c_str());
            if (d.menu) d.menu->banner(message);
            return;
        }
        g_capture.dir = gfx::capture::reserve_folder(parent);
        if (!g_capture.dir.empty()) g_capture.log = qilin::open_file(g_capture.dir / "trace.txt", "w");
        if (!g_capture.log) {
            const std::string message = "No capture was made: " + qilin::utf8_path(g_capture.dir.empty() ? parent : g_capture.dir) + " can't be written to.";
            std::printf("qilin_run: %s\n", host::log_text(message).c_str());
            if (d.menu) d.menu->banner(message);
            return;
        }
        g_capture.until = d.swaps + kCaptureFrames;
        g_capture_holds_step = true;
        g_capture.version.clear(), g_capture.dumped.clear(), g_capture.files = 0;
        g_capture.image_failures = gfx::png_failures(), g_capture.incomplete = false;
        host::note_event("F9 capture");
        const platform::Settings& s = *d.config.settings;
        std::fprintf(g_capture.log,
                     "GBTGhoulies--QilinRecomp " QILIN_VERSION ", %s; render scale %ux%u, aspect %u:%u, frame rate setting %d, vsync %d, "
                     "smaa %d, fsr %d; draws numbered %u to %u, each shown in the frame numbered one more\n"
                     "limits %u, %u and %u on battery (%s); hud %d, placement %d (%u, %u, size %u); look %d, scaling %d, smooth %d; brightness %u, contrast %u, "
                     "gamma %u; draw distance %u; texture packs %d, dumping %d, largest %u\n",
                     d.renderer->device_name().c_str(), d.renderer->resolution_scale_x(), d.renderer->resolution_scale_y(), s.aspect_w, s.aspect_h,
                     int(s.frame_rate), int(s.vsync), int(s.smaa), int(s.fsr), d.swaps,
                     g_capture.until - 1, s.frame_limit, s.unfocused_limit, s.battery_limit, d.on_battery ? "now" : "not now", int(s.hud), int(s.hud_placement), s.hud_inset_x, s.hud_inset_y,
                     s.hud_size, int(s.look), int(s.scaling), int(s.smooth), s.brightness, s.contrast, s.gamma, s.draw_distance,
                     int(s.texture_packs), int(s.dump_textures), s.texture_pack_size);
        std::fputs(host::run_facts().c_str(), g_capture.log);
        for (const std::string& line : d.packs.status()) std::fprintf(g_capture.log, "%s\n", line.c_str());
        const char* view = std::getenv("QILIN_FLOOR_PROJECTIONS");
        std::fprintf(g_capture.log,
                     "shadows: resolution %u, softness %u, strength %u, distance %u, fade %d, limit %u, waver %d; anisotropy %u, fsr3 %d%s%s\n"
                     "draws %u to %u are as without a capture: their render targets aren't read, and their frames are kept at the render "
                     "resolution too (full_)\n",
                     s.shadow_resolution, s.shadow_softness, s.shadow_strength, s.shadow_distance, int(s.shadow_fade), s.shadow_limit,
                     int(s.shadow_waver), s.anisotropy, int(s.fsr3), view ? "; QILIN_FLOOR_PROJECTIONS=" : "", view ? view : "", d.swaps,
                     d.swaps + kQuietFrames - 1);
    }
}

std::string g_screenshot;                  // the last one's file
std::atomic<int> g_screenshot_done{0};    // from the thread that writes it: 1 written, -1 not
// F10: the frame just shown, as the window has it (without the menu and the
// counters), into screenshots in the data folder; at the window's size (less
// the bars beside it, where the picture is fitted to it).
void screenshot(Device& d) {
    uint32_t w = 0, h = 0;
    if (!d.config.window || !d.config.settings || d.config.settings_folder.empty()) return;
    d.config.window->pixel_size(&w, &h);
    if (!w || !h) return;
    if (d.config.settings->scaling == platform::Settings::Scaling::Fit && d.aspect > 0) {
        if (float(w) > float(h) * d.aspect) w = std::max(1u, uint32_t(std::lround(float(h) * d.aspect)));
        else h = std::max(1u, uint32_t(std::lround(float(w) / d.aspect)));
    } else if (d.config.settings->scaling == platform::Settings::Scaling::Integer && d.aspect > 0) {
        // Whole multiples have bars all round: the largest that fits (the renderer's fit).
        const uint32_t times = std::min(h, uint32_t(std::lround(float(w) / d.aspect))) / 480;
        if (times) h = 480 * times, w = std::min(w, uint32_t(std::lround(double(h) * double(d.aspect))));
    }
    const std::filesystem::path folder = qilin::native_path(d.config.settings_folder) / "screenshots";
    std::error_code ec;
    std::filesystem::create_directories(folder, ec);
    const auto at = std::chrono::system_clock::now();
    const std::time_t seconds = std::chrono::system_clock::to_time_t(at);
    std::tm local{};
#ifdef _WIN32
    const bool dated = localtime_s(&local, &seconds) == 0;
#else
    const bool dated = localtime_r(&seconds, &local) != nullptr;
#endif
    char name[32] = "screenshot";
    if (dated) std::strftime(name, sizeof name, "%Y%m%d-%H%M%S", &local);
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(at.time_since_epoch()).count() % 1000;
    const std::filesystem::path file = folder / (std::string(name) + strf("-%03d.png", int(ms)));  // (two within a second)
    gfx::Image im = ec ? gfx::Image{} : d.renderer->read_presented(w, h);
    if (im.rgba.empty()) {
        d.menu->banner("The screenshot couldn't be made" + (ec ? ": " + qilin::utf8_path(folder) + ": " + ec.message() : std::string()) + ".");
        return;
    }
    for (size_t i = 3; i < im.rgba.size(); i += 4) im.rgba[i] = 255;
    // Said once it is written (screenshot_said): on a full disk the player was told of a file that isn't there.
    g_screenshot = qilin::utf8_path(file);
    gfx::write_png_later(g_screenshot, std::move(im), [](bool written) {
        int none = 0;
        if (!written) g_screenshot_done = -1;
        else g_screenshot_done.compare_exchange_strong(none, 1);
    });
}
// What the player asked for of the scene they are in (play_tools.cpp), and what is shown of it; true: this frame is wanted as a picture.
bool play_tools(rt::Context& c, Device& d) {
    PlayAsk ask;
    if (d.menu) ask = {d.menu->take_again(), d.menu->take_again_key(), d.menu->take_photo()};
    PlayNow now = play_frame(c, ask);
    if (now.photo != d.photo) {
        quiet(d, d.photo = now.photo);
        if (!now.photo && d.config.input) d.config.input->hold_until_released();  // the press that ended it isn't also the game's
    }
    RunNow run = run_frame(mem(c), now.scene);
    GoalSaid goal;
    if (!now.photo) goal = goals_frame(mem(c), d.menu && !now.said && !run.said && !d.menu->banner_up());  // (the clocks' line is read first: a goal's took its place a frame later)
    if (!d.menu) return false;
    const std::string of_run = run.said ? ui::fill(run.said, {run.values[0], run.values[1], run.values[2]}) : std::string();
    if (now.said) d.menu->banner(ui::fill(now.said, {now.values[0], now.values[1]}), of_run);
    else if (run.said) d.menu->banner(of_run);
    if (goal.known) d.menu->goals_known(goal.known);
    else if (goal.name) d.menu->goal_reached(goal.name);
    d.menu->photo_mode(now.photo, now.words);
    d.menu->scene_clock(std::move(now.clock), std::move(now.best), now.part_only);
    d.menu->medal_in_reach(std::move(now.medal));
    d.menu->run_clock(std::move(run.shown));
    return now.take_picture;
}
// The part of the window the game's picture has.
hud::Share window_share(const Device& d) {
    using Scaling = platform::Settings::Scaling;
    const platform::Settings* const s = d.config.settings;
    if (!s || s->scaling == Scaling::Stretch) return {};
    uint32_t w = 0, h = 0;
    if (d.config.window) d.config.window->pixel_size(&w, &h);
    return hud::picture_share(float(w), float(h), d.aspect, s->scaling == Scaling::Integer ? 480.0f : 0.0f);
}
// The sounds in the world for whoever can't hear them (show_sounds,
// name_sounds) and the loudest foe's pulse (rumble_sounds). A run without a
// window has no menu to draw the marks: the sound log says what they are.
void see_sounds(const rt::Context& c, Device& d) {
    const platform::Settings* const s = d.config.settings;
    std::vector<SoundHeard> now;
    if (s && (s->show_sounds || s->rumble_sounds) && !d.photo) now = sounds_heard();
    else if (d.sounds_shown.empty()) return;
    const PlayerView view = host::player_view(c);
    const auto ms = uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(host::clock::now().time_since_epoch()).count());
    if (s && s->rumble_sounds && view.in_play) {
        SoundHeard foe;
        for (const SoundHeard& m : now)
            if (m.of.foe && std::fabs(m.azimuth) > host::SoundsShown::kInView && m.strength > foe.strength) foe = m;
        if (const auto p = d.sound_pulses.next(foe.strength, foe.azimuth, ms); p.left || p.right) {
            if (d.config.input) d.config.input->pulse(p.left, p.right, 160);
            note_sound_log(strf("pulse: left %u right %u, for %s at %.0f", unsigned(p.left), unsigned(p.right), foe.of.name, double(foe.azimuth)));
        }
    }
    if (!s || !s->show_sounds || d.photo || !view.in_room) d.sounds.clear(), d.sounds_shown.clear();
    else d.sounds_shown = d.sounds.next(now, view.turned, view.goes_on, ms);
    std::vector<ui::Menu::SoundMark> marks;
    std::string said = "shown:";
    for (SoundHeard& m : d.sounds_shown) {
        if (!s->name_sounds) m.of = {};
        marks.push_back({m.azimuth, m.strength, m.of.name, m.of.foe});
        said += strf(" %s%s@%d", *m.of.name ? m.of.name : "-", m.of.foe ? "!" : "", int(std::lround(m.azimuth / 45.0f)) * 45);
    }
    if (said != d.sounds_said) note_sound_log(d.sounds_said = said);
    if (d.menu) {
        // Where the game's own numbers are in the window: the names keep off them.
        const hud::Share share = window_share(d);
        std::array<std::array<float, 4>, 4> corners{};
        for (size_t k = 0; k < corners.size(); ++k) {
            const hud::Rect& r = d.hud_corners[k];
            if (r[1] > r[0]) corners[k] = {0.5f + (r[0] - 0.5f) * share.x, 0.5f + (r[1] - 0.5f) * share.x, 0.5f + (r[2] - 0.5f) * share.y, 0.5f + (r[3] - 0.5f) * share.y};
        }
        d.menu->hud_corners(corners);
        d.menu->sound_marks(std::move(marks));
    }
}

void screenshot_said(Device& d) {
    if (const int done = g_screenshot_done.exchange(0); done && d.menu) d.menu->screenshot_done(g_screenshot, done > 0);
}

// DWORD D3DDevice_Swap(DWORD Flags): shows the frame at the vblank the
// presentation interval asks for and returns the swap count. Flags 0
// (D3DSWAP_DEFAULT) is D3DSWAP_COPY | D3DSWAP_FINISH (5); with a flipping
// device (the only kind CreateDevice makes here) COPY and BYPASSCOPY do
// nothing (the copy is for a copy-swap device's separate front buffer) and
// FINISH flips, so a swap without FINISH only returns the count.
void next_scene(Device& d);  // the 3D scene's end, at a Swap (with issue_draw)
void note_assembled_shaders(const rt::Context& c, Device& d);

// Whether the storybook or a message's page is up (Scene::book). Asked at a Swap, and again before
// a frame's first draw of the scene: the game puts the page away as the frame
// begins, and by the Swap before it a room's first frame had no effects.
void look_for_book(const rt::Context& c, Device& d) {
    if (host::japan_layout()) return;
    constexpr uint32_t kLevelOn = 0x5493E0, kErrorDialog = 0x4DE9AC;  // (as in comfort.cpp)
    d.scene.book = !ld(c, kLevelOn) || ld(c, kErrorDialog) || host::message_page_up(mem(c));
}

// ------------------------------------------------- the graphics device lost
// Its driver updated or reset under the game, or the card pulled out
// (docs/graphics.md, "A lost device"): the game stands still, here between two
// frames, until there is a renderer again. What the lost one had of the
// game's is made from the console's memory as it's drawn next: its textures
// and vertices are forgotten here. What the game drew into textures is gone;
// those keep their places, black, until it draws them again.
void forget_vertex_run(Device& d, Device::VertexRun& r);  // (with vertex_arrays)
void forget_whole_buffer(Device& d, Device::WholeBuffer& w);
void forget_graphics(Device& d) {
    for (auto& [key, r] : d.vertex_runs) forget_vertex_run(d, r);
    d.vertex_runs.clear();
    for (auto& [key, w] : d.whole_buffers) forget_whole_buffer(d, w);
    d.whole_buffers.clear();
    d.last_run = nullptr, d.run_index.rebuild(d.vertex_runs);
    d.joinable = {};
    for (auto& [key, t] : d.textures)
        if (t.pack_held = 0; t.id) d.renderer->destroy_texture(std::exchange(t.id, 0));
    ++d.textures_dropped;  // (the draws translated with their ids)
    for (auto it = d.targets.begin(); it != d.targets.end();) {
        // One whose texels the memory has too starts from those.
        if (it->second.guest_current) d.renderer->destroy_texture(it->second.texture.id), it = d.targets.erase(it);
        else it->second.texture.empty_edges = false, ++it;
    }
    for (auto& [data, t] : d.depth_targets) t.packed_drawn = ~0ull;
    d.pack_looked.reset();
    d.pack_held = d.pack_most = 0, d.pack_open = d.pack_short = d.pack_round = 0;
    d.again.anew();
}
void graphics_anew(rt::Context& c, Device& d) {
    if (!d.renderer->lost()) return;
    const std::string why = d.renderer->lost_why(), card = d.renderer->device_name();
    std::fprintf(stderr, "qilin: %s\n", why.c_str());
    if (!d.losses.goes_on(std::chrono::steady_clock::now())) {
        std::fprintf(stderr, "qilin: the third time in ten minutes: the run ends\n");
        gfx::stop_run(why);
    }
    std::fprintf(stderr, "qilin: the graphics device was lost: the game stands still until there is one again\n");
    host::note_event("the graphics device was lost");
    stand_still(d, true);
    const auto from = std::chrono::steady_clock::now();
    if (d.menu) d.menu->let_go();
    forget_graphics(d);
    // A driver being installed takes its card away for up to a minute, and
    // another one is there meanwhile: the same one is waited for first.
    constexpr int kSameCard = 10, kTries = 90;
    std::string error;
    int tries = 1;
    while (!d.renderer->renew(tries > kSameCard, &error)) {
        if (tries == 1 || tries == kSameCard) std::fprintf(stderr, "qilin: not yet: %s\n", error.c_str());
        if (++tries > kTries) {
            std::fprintf(stderr, "qilin: no graphics device for %d tries: %s\n", kTries, error.c_str());
            gfx::stop_run(why);
        }
        for (int k = 0; k < 20; ++k) {  // (the window answers meanwhile, and can be closed)
            pump_window(d);
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
    }
    const bool another = d.renderer->device_name() != card;
    std::fprintf(stderr, "qilin: drawing goes on with %s after %.1f s (tries: %d)\n", d.renderer->device_name().c_str(),
                 std::chrono::duration<double>(std::chrono::steady_clock::now() - from).count(), tries);
    host::kept_report::fact(host::kept_report::Fact::Card, gfx::g_devices_line);
    // What another card takes may differ (texture packs), and what was set meanwhile.
    if (d.config.settings) apply_settings(d, *d.config.settings);
    d.scene.fsr3 = false;  // (this frame is begun without it, as after a change in the menu)
    d.scene.copies.clear();
    mirror_device(c, d);
    // Told once a whole frame is there again to show it over.
    d.card_back = another ? Device::CardBack::Another : Device::CardBack::Same, d.card_back_from = d.swaps + 2;
    stand_still(d, false);
}
// The menu's own part, once the window has images again.
void menu_anew(Device& d) {
    if (d.menu && d.menu->let_go_of()) (void)d.menu->take_up();
    if (d.card_back == Device::CardBack::No || !d.menu || d.menu->let_go_of() || (d.swaps < d.card_back_from && !d.menu->open())) return;
    d.menu->card_back(std::exchange(d.card_back, Device::CardBack::No) == Device::CardBack::Another);
}

void swap(rt::Context& c) {
    Device& d = device("D3DDevice_Swap");
    const uint32_t flags = arg(c, 0) ? arg(c, 0) : 5u;
    if (flags & ~7u) unmodelled("D3DDevice_Swap", strf("flags %#x", flags));
    if (!(flags & 4u)) {
        ret(c, d.swaps, 4);
        return;
    }
    if (!host::scene_tour_frame(c) && !g_stop_asked) stop_run(d);  // (--visit's scenes are done)
    note_assembled_shaders(c, d);
    const uint32_t old_back = d.frame_buffers[d.renderer->back_index()];
    if (!d.cpu_frames.empty()) flush_cpu_frames(c, d);
    d.cpu_frames.clear();  // a lock lasts until the next Swap
    const bool picture = play_tools(c, d);
    // The storybook's skip (story_skip.cpp): not while the settings menu is up (the game's paused under it).
    if (!d.menu || !d.menu->open()) {
        const bool prompt = host::story_skip_frame(c, host::a_held_anywhere());
        if (d.menu) {
            d.menu->skip_prompt(prompt);
            std::vector<ui::Menu::GhoulMark> ghouls;
            const hud::Share share = window_share(d);
            for (const GhoulMark& m : take_ghoul_marks()) ghouls.push_back({0.5f + (m.x - 0.5f) * share.x, 0.5f + (m.y - 0.5f) * share.y, m.reaper, m.arrow, m.health});
            d.menu->ghoul_marks(std::move(ghouls));
            std::optional<ui::Menu::WayMark> way;
            if (const auto m = take_way_mark()) way = {0.5f + (m->x - 0.5f) * share.x, 0.5f + (m->y - 0.5f) * share.y, m->outside};
            d.menu->way_mark(way);
            std::optional<ui::Menu::WayMark> book;
            if (const auto m = take_book_mark()) book = {0.5f + (m->x - 0.5f) * share.x, 0.5f + (m->y - 0.5f) * share.y, m->outside};
            d.menu->book_mark(book);
            d.menu->room_rules(take_room_rules());
            d.menu->message_up(d.config.settings && d.config.settings->own_buttons ? host::message_shown(mem(c)) : std::string());
        }
        see_sounds(c, d);
    }
    // A cutscene that runs fast: its frames come faster than a display takes them, so fifty a second are shown.
    if (const bool fast = host::fast_scene_frame(mem(c), d.menu && d.menu->open()); fast != d.fast) {
        d.fast = fast;
        host::unheard_audio(fast);
        if (d.config.input) d.config.input->pause_rumble(fast);
        if (d.menu) d.menu->goes_fast(fast);
        std::printf("qilin_run: swap %u: %s\n", d.swaps, fast ? "a cutscene runs fast (Start held)" : "... and at its own speed again");
    }
    const auto present_from = std::chrono::steady_clock::now();
    const bool seen = !d.fast || present_from - d.fast_seen >= std::chrono::milliseconds(20);
    if (seen) d.fast_seen = present_from;
    if (d.menu && seen) d.menu->tick();  // what's drawn over this frame (the hint, the frame rate counter, the skip prompt)
    next_scene(d);
    look_for_book(c, d);
    give_across(d);
    if (seen) d.renderer->present();
    else d.renderer->present_unseen();
    d.scene.fsr3 = d.picture.fsr3;
    graphics_anew(c, d);
    menu_anew(d);
    leave_out_sleep(d, host::clock::now());  // (one in this frame's work: the counter showed the night as its worst frame)
    if (d.menu && d.config.settings && d.config.settings->performance_overlay) {
        const auto now = std::chrono::steady_clock::now();
        if (d.last_shown.time_since_epoch().count()) {
            using Rate = platform::Settings::FrameRate;
            const platform::Settings& s = *d.config.settings;
            const char* rate = d.frame_rate == Rate::Original ? "30, as the console"
                               : d.frame_rate == Rate::Sixty  ? "60"
                               : d.frame_rate == Rate::Display ? "the display's"
                                                               : "unlimited";
            const float hz = d.config.window ? d.config.window->refresh_rate() : 0.0f;
            std::vector<std::string> details;
            if (const auto held = d.held_back.answer(); held != ui::HeldBack::Nothing) details.push_back(ui::held_back_text(held));
            details.push_back(hz > 0 ? strf("target: %s  (display %.0f Hz)", rate, double(hz)) : strf("target: %s", rate));
            if (s.frame_limit && (d.frame_rate == Rate::Display || d.frame_rate == Rate::Unlimited))
                details.push_back(strf("limited to %u", s.frame_limit));
            if (s.battery_limit && d.on_battery && d.frame_rate != Rate::Original) details.push_back(strf("on battery: limited to %u", s.battery_limit));
            details.push_back(strf("vsync %s%s", d.picture.vsync ? "on" : "off", d.picture.shortest ? ", shortest delay" : d.picture.vsync && d.picture.low_latency ? ", low latency" : ""));
            details.push_back(strf("game time step %.2f ms", double(std::bit_cast<float>(ld(c, host::layout_address(0x5096C0)))) * 1000.0));
            if (uint32_t used = 0, allowed = 0; d.renderer->gpu_memory(&used, &allowed)) details.push_back(strf("GPU memory: %u of %u MB", used, allowed));
            for (std::string& line : d.packs.status()) details.push_back(std::move(line));
            d.menu->frame_shown(std::chrono::duration<double, std::milli>(now - d.last_shown).count(), std::move(details));
        }
        d.last_shown = now;
    } else {
        d.last_shown = {};
    }
    ++d.swaps;
    measure_swap_rate(d);
    if (d.menu && (d.menu->take_screenshot() || picture)) screenshot(d);
    screenshot_said(d);
    // The picture in the window but not on the screen: its images made anew, the desktop's for certain.
    if (d.config.window && d.config.window->take_unseen()) {
        ++d.picture.window_anew, d.picture.exclusive = false;
        d.renderer->set_picture(d.picture);
        std::printf("qilin_run: the window's images are made again, borderless; if the picture is there now, set exclusive_fullscreen = off\n");
    }
    const bool reload_packs = d.menu && d.menu->take_reload_textures();
    if (reload_packs) d.packs.reload();
    give_buttons(d);
    host::comfort_by_keys(!d.menu ? host::device_script_by_keys() : d.menu->played_with() == ui::PlayedWith::Keyboard);
    // (Texture packs: the settings' changes, and the replacements read since. A change, smaller ones say, is tried at once.)
    if (d.packs.update()) d.pack_open = 0, d.pack_most = 0;
    if (reload_packs) d.menu->banner(d.packs.found());
    keep_room(d);
    // Pictures of a pack left out, once each time its folder is read (after what else is being said).
    if (d.menu && !d.menu->banner_up()) {
        if (d.packs.take_left_out()) {
            d.menu->banner("Texture packs: a picture can't be used, and the game's own is drawn. The log says which and why.");
        } else if (d.packs.take_unsaved()) {
            d.menu->banner("A picture couldn't be saved: is the disk full?");
        } else if (d.pack_full != d.pack_full_said) {
            d.pack_full_said = d.pack_full;
            d.menu->banner("Texture packs: the graphics card's memory is full, so some pictures are drawn smaller or as the game has them. For more room, lower Largest replacement on the menu's Display page.");
        }
    }
    d.pack_bytes = 0;
    mute_follows_focus(d);
    tell_troubles(d);
    tell_refused(d);
    if (d.config.input) d.config.input->keep_rumbling();  // (SDL ends a rumble after 65 s; the game's lasts until changed)
    // The settings menu, once the window has shown a frame (it draws with the window's images).
    if (!d.menu && d.config.window && d.config.settings) {
        auto m = std::make_unique<ui::Menu>(*d.config.window, *d.renderer, *d.config.settings, d.config.settings_folder,
                                            [&d](const platform::Settings& s) {
                                                apply_settings(d, s);
                                                d.settings_changed = true;
                                            },
                                            d.config.input);
        m->test_sound = test_speakers;
        m->sound_now = [] {
            const SoundStatus s = sound_status();
            return ui::Menu::SoundNow{s.device, s.rate, s.channels, s.kept_ms, s.ran_dry};
        };
        m->play_tools = !japan_layout();
        m->scene_times = best_scene_times;
        if (!japan_layout()) m->last_messages = [] { return host::last_messages(); };
        m->forget_times = forget_scene_times;
        m->goals = goals_shown;
        m->mods = host::mods::shown;
        m->runs = {runs_shown, give_up_run, forget_runs, write_livesplit};
        if (m->ok()) d.menu = std::move(m);
    }
    // The menu open: the game stands still under it. Its frame is shown again
    // with the menu over it until it closes; the time it was open is taken off
    // the game's clock (its vblanks) and the sound's, so nothing jumps.
    if (d.menu && d.menu->open()) {
        stand_still(d, true);
        d.menu->bonus_books(host::bonus_books(mem(c)));
        d.menu->room_rules(host::room_rules(mem(c)));  // (for its list, whatever the setting)
        while (d.menu->open()) {
            pump_window(d);
            d.menu->tick();
            d.renderer->present_again();
            graphics_anew(c, d);
            menu_anew(d);
            if (d.menu->take_screenshot()) screenshot(d);
            screenshot_said(d);
            // (Paused behind another window, a few pictures a second are enough.)
            const uint32_t idle = d.config.input && !d.config.input->focused() ? std::max(d.menu->idle_ms(), 100u) : d.menu->idle_ms();
            if (idle) d.config.window->wait_events(idle);
            else std::this_thread::sleep_for(std::chrono::milliseconds(15));
        }
        stand_still(d, false);
        if (d.settings_changed) host::log_settings(*d.config.settings);  // the log's line from the start isn't true any more
        if (d.config.input) d.config.input->hold_until_released();  // the press that closed the menu isn't also the game's
    }
    const bool scale_again = std::exchange(d.scale_again, false);
    update_aspect(c, d, std::exchange(d.settings_changed, false) || scale_again);
    // The HUD keeps to the lines it had in play until the pause menu's words,
    // which fly off over it for eight of the game's frames once the menu is
    // closed, are gone (a second at the most: the HUD may have changed).
    if (on_pause_page(c)) {
        if (!d.hud_paused) d.flat_in_play = d.flat_before;
        d.hud_paused = true, d.hud_closing = 0;
    } else if (d.hud_paused && !d.hud_closing) {
        d.hud_closing = d.swaps;
    }
    if (d.hud_closing && (d.swaps - d.hud_closing > 60 || std::ranges::all_of(d.flat_now, [&](const hud::Rect& r) { return hud::one_of(r, d.flat_in_play, 640); })))
        d.hud_paused = false, d.hud_closing = 0;
    d.flat_before.swap(d.flat_now);
    d.flat_now.clear();
    d.floor_projections = 0;
    sweep_textures(c.mem, d);
    // Runs not drawn for 4 seconds leave the vertex arena; a third of one
    // while the game goes from one scene to the next, whose first frames would
    // find the arena full of the last one's, or fill pieces of it not made yet.
    const bool between = !host::script_there(ld(c, host::layout_address(kLoaderState)));
    if (between && !d.between_scenes) d.track.loaded.clear(), d.ready_texels.ask();
    if (!between && d.between_scenes) d.scene_from = d.swaps;
    // (A scene's first second has what it needs of it.)
    if (!between && d.scene_from && d.swaps - d.scene_from >= swaps_for(d, 30) && !d.ready_texels.drop()) d.scene_from = 0;
    d.between_scenes = between;
    age_vertex_runs(d, swaps_for(d, between ? 10 : 120), between ? 16 : 64);
    // A render target that was the back buffer becomes the new one (the
    // device's internal reference moves with it).
    if (ld(c, g_device_storage + host::device_offset(kDevRenderTarget)) == old_back) {
        const uint32_t now = d.frame_buffers[d.renderer->back_index()];
        host::call_guest(c, host::layout_address(0x175970), {now});
        st(c, old_back + 8, ld(c, g_device_storage + kDevFence));
        host::call_guest(c, host::layout_address(0x175B90), {old_back});
        st(c, g_device_storage + host::device_offset(kDevRenderTarget), now);
    }
    const auto pacing_from = std::chrono::steady_clock::now();
    frame_pacing(c, d);
    d.paced_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - pacing_from).count();
    note_long_frame(d, present_from);
    // QILIN_FPS=1: frames per second, and the game's time step, once a second.
    static const bool fps = std::getenv("QILIN_FPS") != nullptr;
    if (fps) {
        static auto since = std::chrono::steady_clock::now();
        static uint32_t from = d.swaps;
        const auto now = std::chrono::steady_clock::now();
        static float lo = 1e9f, hi = 0.0f;
        const float step = std::bit_cast<float>(ld(c, host::layout_address(0x5096C0)));
        lo = std::min(lo, step), hi = std::max(hi, step);
        if (now - since >= std::chrono::seconds(1)) {
            const double s = std::chrono::duration<double>(now - since).count();
            std::fprintf(stderr, "qilin: %.1f frames a second, time step %.4f s (%.5f to %.5f)\n", (d.swaps - from) / s, double(step),
                         double(lo), double(hi));
            since = now, from = d.swaps, lo = 1e9f, hi = 0.0f;
        }
    }
    // QILIN_DRAW_STATS=1: what the draws have bound so far, every 300 frames
    // (gfx::Renderer::Counts; docs/graphics.md, "Binding").
    static const bool draw_stats = std::getenv("QILIN_DRAW_STATS") != nullptr;
    if (draw_stats && d.swaps % 300 == 0) {
        static double cpu_from = 0;  // the game thread's CPU time per frame, its waits left out
        const double cpu = host::thread_cpu_ms();
        std::fprintf(stderr, "qilin: the game thread worked %.2f ms a frame over the last 300\n", (cpu - cpu_from) / 300);
        cpu_from = cpu;
        const gfx::Renderer::Counts k = d.renderer->counts();
        const double per = k.draws ? 100.0 / double(k.draws) : 0.0;
        std::fprintf(stderr,
                     "qilin: frame %u: %llu draws; pipeline binds %.1f%%, descriptor-set binds %.1f%%, vertex-buffer binds in %.1f%% (%llu calls); "
                     "arena at most %u vertices (full %u times, %llu pressure sweeps), %u pieces of the attributes' planes; draws' own vertices in the arena %u times; "
                     "submissions for room %u; runs admitted to the arena %llu, drawn in one frame only %llu (%zu waiting)\n",
                     d.swaps, static_cast<unsigned long long>(k.draws), double(k.pipeline_binds) * per, double(k.set_binds) * per,
                     double(k.vertex_bind_draws) * per, static_cast<unsigned long long>(k.vertex_binds), k.arena_peak, d.arena_full,
                     static_cast<unsigned long long>(d.vertex_pressure_sweeps), k.planes,
                     k.own_in_arena, k.room_submissions, static_cast<unsigned long long>(d.runs_admitted),
                     static_cast<unsigned long long>(d.runs_turned_away), d.run_candidates.waiting(d.swaps));
    }
    if (g_recorded_watched) trace_line(strf("casters %u ", d.swaps - 1) + host::shadow_report(c));
    deliver_frame(c, d);
    d.hud_corners = {};
    test_run(d);
    capture_step(c, d);
    if (const bool traced = trace_draws(d); traced != g_recorded_watched) d.renderer->watch_recorded(g_recorded_watched = traced);
    pump_audio(c);
    pump_window(d);
    ret(c, d.swaps, 4);
}

// ------------------------------------------------- copies between surfaces
std::pair<uint32_t, uint32_t> surface_size(const rt::Context& c, uint32_t surf);

// A 32-bit surface's pixels as A8R8G8B8 words, row by row, with its shape.
// Frame buffers are the renderer's images (read back from the GPU); any
// other surface is read from guest memory, swizzled or linear as its format says.
struct SurfacePixels {
    uint32_t width = 0, height = 0;
    bool linear = false;
    uint32_t pitch = 0;  // bytes per row, linear surfaces
    uint32_t data = 0;   // guest address of the pixels
    int frame_buffer = -1;
};
bool is_32bit(uint32_t fmt) { return fmt == kFmtA8R8G8B8 || fmt == kFmtX8R8G8B8 || fmt == kFmtLinA8R8G8B8 || fmt == kFmtLinX8R8G8B8; }

SurfacePixels surface_pixels(const rt::Context& c, const Device& d, const char* fn, uint32_t surf) {
    SurfacePixels p;
    const uint32_t format = ld(c, surf + 12), fmt = (format >> 8) & 0xFF, size = ld(c, surf + 16);
    if (!is_32bit(fmt)) unmodelled(fn, strf("a surface of format %#x (only 32-bit A8R8G8B8 and X8R8G8B8 are)", fmt));
    std::tie(p.width, p.height) = surface_size(c, surf);
    p.linear = fmt == kFmtLinA8R8G8B8 || fmt == kFmtLinX8R8G8B8;
    if (p.linear != (size != 0)) unmodelled(fn, "a surface whose Size word doesn't match its format");
    p.pitch = p.linear ? ((size >> 24) + 1) * 64 : p.width * 4;
    p.data = ld(c, surf + 4);
    for (size_t i = 0; i < d.frame_buffers.size(); ++i)
        if (d.frame_buffers[i] == surf) p.frame_buffer = int(i);
    return p;
}

// Where a 32-bit surface's texels are, in bytes from its first: texel (x, y)
// at column[x] + row[y], swizzled or linear (a swizzled offset's x and y bits
// don't overlap). Worked out bit by bit for every texel, a copy of a screen's
// size took milliseconds.
struct TexelOffsets {
    std::vector<uint32_t> column, row;
    TexelOffsets(uint32_t w, uint32_t h, bool linear, uint32_t pitch) : column(w), row(h) {
        for (uint32_t x = 0; x < w; ++x) column[x] = (linear ? x : gfx::swizzle_offset(x, 0, 0, w, h, 1)) * 4;
        for (uint32_t y = 0; y < h; ++y) row[y] = linear ? y * pitch : gfx::swizzle_offset(0, y, 0, w, h, 1) * 4;
    }
};

uint32_t pixel_offset(const SurfacePixels& p, uint32_t x, uint32_t y) {
    return p.linear ? y * p.pitch + x * 4 : gfx::swizzle_offset(x, y, 0, p.width, p.height, 1) * 4;
}

// HRESULT D3DDevice_CopyRects(IDirect3DSurface8* pSourceSurface, CONST RECT*
//     pSourceRectsArray, UINT cRects, IDirect3DSurface8* pDestinationSurface,
//     CONST POINT* pDestPointsArray): copies rectangles of pixels, unscaled,
// between surfaces of one format (no rectangles: the whole source at 0, 0;
// no points: each rectangle to the same place). The game copies the frame
// it has drawn into textures this way (the book's pages show the screen
// they turn from). A frame buffer as the source is read back from the GPU,
// and a texture the GPU drew into is handed back to guest memory first;
// the destination is written in guest memory, where the texture is decoded
// from when it's next drawn (or a render target's image starts from when
// it's next drawn into). A frame buffer as the destination stops the runtime.
void copy_rects(rt::Context& c) {
    static constexpr const char* fn = "D3DDevice_CopyRects";
    Device& d = device(fn);
    const uint32_t src = arg(c, 0), rects = arg(c, 1), count = arg(c, 2), dst = arg(c, 3), points = arg(c, 4);
    const SurfacePixels from = surface_pixels(c, d, fn, src), to = surface_pixels(c, d, fn, dst);
    if (trace_draws(d))
        trace_line(strf("copy %u from=%08X %ux%u fb=%d to=%08X %ux%u count=%u\n", d.swaps, from.data, from.width, from.height, from.frame_buffer, to.data,
                        to.width, to.height, count));
    if (to.frame_buffer >= 0) unmodelled(fn, "a copy into a frame buffer");
    if (count == 0 && rects) unmodelled(fn, "a rectangle list with no rectangles");
    // (Before the list is sized by it: more rectangles than guest memory holds.)
    if (rects && uint64_t(count) * 16 > c.mem_size) unmodelled(fn, strf("%u rectangles", count));
    // The rectangles: source (left, top, right, bottom) and where each goes.
    struct Move {
        int32_t l, t, r, b, x, y;
    };
    // (One rectangle, the usual call, without an allocation.)
    const uint32_t move_count = rects ? count : 1;
    std::array<Move, 1> single;
    std::vector<Move> multiple;
    if (move_count > 1) multiple.resize(move_count);
    const std::span<Move> moves = move_count == 1 ? std::span<Move>{single} : std::span<Move>{multiple};
    for (uint32_t k = 0; k < move_count; ++k) {
        Move mv{0, 0, int32_t(from.width), int32_t(from.height), 0, 0};
        if (rects) {
            mv.l = int32_t(ld(c, rects + 16 * k)), mv.t = int32_t(ld(c, rects + 16 * k + 4));
            mv.r = int32_t(ld(c, rects + 16 * k + 8)), mv.b = int32_t(ld(c, rects + 16 * k + 12));
        }
        mv.x = mv.l, mv.y = mv.t;
        if (points) mv.x = int32_t(ld(c, points + 8 * k)), mv.y = int32_t(ld(c, points + 8 * k + 4));
        // (The destination's far edge in 64 bits: a point near INT32_MAX
        // overflowed the sum, which then passed and the copy wrote past the surface.)
        if (mv.l < 0 || mv.t < 0 || mv.r > int32_t(from.width) || mv.b > int32_t(from.height) || mv.l > mv.r || mv.t > mv.b || mv.x < 0 ||
            mv.y < 0 || int64_t(mv.x) + (mv.r - mv.l) > int64_t(to.width) || int64_t(mv.y) + (mv.b - mv.t) > int64_t(to.height))
            unmodelled(fn, strf("a rectangle (%d,%d)-(%d,%d) to (%d,%d) outside a surface (%ux%u to %ux%u)", mv.l, mv.t, mv.r, mv.b, mv.x, mv.y,
                                from.width, from.height, to.width, to.height));
        moves[k] = mv;
    }
    // The frame into a texture (the page turns and the pause screen, every
    // frame they run): on the GPU, from the frame buffer's image into the
    // texture's, which is then sampled as a texture the GPU drew into. No
    // waiting for the GPU and nothing through guest memory; a CPU lock of
    // the texture hands it back (block_on_resource). A texture of more than
    // one level goes the CPU's way: only its first level would be the image.
    const uint32_t parent = ld(c, dst + 0x14);
    const uint32_t parent_levels = parent ? std::max(1u, ld(c, parent + 12) >> 16 & 0xF) : 1;
    const uint32_t frame = uint32_t(from.frame_buffer);
    // Frames the CPU wrote (cpu_frame_to_guest's) reach the renderer's image
    // before it's read, on the GPU's way or the CPU's.
    if (from.frame_buffer >= 0 && !d.cpu_frames.empty()) flush_cpu_frames(c, d);
    if (from.frame_buffer >= 0 && parent_levels == 1 && (frame == d.renderer->back_index() || frame == d.renderer->front_index())) {
        const uint32_t dst_fmt = (ld(c, dst + 12) >> 8) & 0xFF;
        Device::TargetTexture& t = texture_target(c, d, to.data, to.width, to.height, dst_fmt, to.pitch);
        std::vector<gfx::Renderer::CopyRegion> regions;
        regions.reserve(moves.size());
        for (const Move& mv : moves)
            regions.push_back({uint32_t(mv.l), uint32_t(mv.t), uint32_t(mv.r - mv.l), uint32_t(mv.b - mv.t), uint32_t(mv.x), uint32_t(mv.y)});
        d.renderer->copy_frame_to_target(frame, t.texture.id, regions);
        if (d.scene.drawn && !d.scene.ended && frame == d.renderer->back_index()) d.scene.copies.push_back({t.texture.id, std::move(regions)});
        t.guest_current = t.texture.empty_edges = false;
        ret(c, 0, 20);
        return;
    }
    ++d.memory_epoch;  // the destination's memory changes
    track_write(d, to.data, to.linear ? uint64_t(to.pitch) * to.height : uint64_t(to.width) * to.height * 4, false, false);
    // Textures the GPU drew into come back to guest memory first, so the
    // copy reads and writes what the console's memory would hold.
    hand_back_target(c, d, from.data);
    hand_back_target(c, d, to.data);

    const rt::Mem m = mem(c);
    // Linear surfaces to linear ones copy whole rows; swizzled layouts and
    // overlapping memory pixel by pixel.
    if (from.frame_buffer < 0 && from.linear && to.linear) {
        const uint64_t from_end = uint64_t(from.data) + uint64_t(from.pitch) * from.height;
        const uint64_t to_end = uint64_t(to.data) + uint64_t(to.pitch) * to.height;
        const bool disjoint = from_end <= to.data || to_end <= from.data;
        if (disjoint && from_end <= c.mem_size && to_end <= c.mem_size && from.pitch >= from.width * 4 && to.pitch >= to.width * 4) {
            for (const Move& mv : moves) {
                const uint32_t bytes = uint32_t(mv.r - mv.l) * 4;
                if (!bytes) continue;
                uint32_t src_row = from.data + pixel_offset(from, uint32_t(mv.l), uint32_t(mv.t));
                uint32_t dst_row = to.data + pixel_offset(to, uint32_t(mv.x), uint32_t(mv.y));
                for (int32_t y = mv.t; y < mv.b; ++y) {
                    rt::traced(dst_row, bytes);
                    std::memcpy(m.base + dst_row, m.base + src_row, bytes);
                    src_row += from.pitch;
                    dst_row += to.pitch;
                }
            }
            ret(c, 0, 20);
            return;
        }
    }
    std::vector<uint32_t> source;  // only for a frame buffer
    if (from.frame_buffer >= 0) {
        const uint32_t i = uint32_t(from.frame_buffer);
        gfx::Image im;
        if (i == d.renderer->back_index()) im = d.renderer->read_back_buffer();
        else if (i == d.renderer->front_index()) im = d.renderer->read_front_buffer();
        else unmodelled(fn, "a copy from a frame buffer that's neither the front nor the back buffer");
        source.resize(size_t(im.width) * im.height);
        for (size_t k = 0; k < source.size(); ++k)
            source[k] = uint32_t(im.rgba[4 * k + 2]) | uint32_t(im.rgba[4 * k + 1]) << 8 | uint32_t(im.rgba[4 * k]) << 16 |
                        uint32_t(im.rgba[4 * k + 3]) << 24;
    }
    const TexelOffsets from_at(from.width, from.height, from.linear, from.pitch), to_at(to.width, to.height, to.linear, to.pitch);
    auto read = [&](uint32_t x, uint32_t y) {
        return from.frame_buffer >= 0 ? source[size_t(y) * from.width + x] : rt::ld32(m, from.data + from_at.row[y] + from_at.column[x], 0);
    };
    for (const Move& mv : moves)
        for (int32_t y = mv.t; y < mv.b; ++y)
            for (int32_t x = mv.l; x < mv.r; ++x)
                rt::st32(m, to.data + to_at.row[size_t(mv.y + y - mv.t)] + to_at.column[size_t(mv.x + x - mv.l)], read(uint32_t(x), uint32_t(y)), 0);
    ret(c, 0, 20);
}

// ------------------------------------------------- the push-buffer sink
// D3D's internal helpers the runtime runs lifted write GPU methods through
// the device's push pointer (+0) and limit (+4) as they go. Nothing reads
// them: the renderer takes its state from D3D's when it draws. So the
// device's push buffer is a sink, and MakeSpace and BeginStateBig (where
// the original waits for the GPU to make room) rewind it.
constexpr uint32_t kPushSinkBytes = 0x100000, kPushSinkLimit = 0x40000;
void init_push_sink(rt::Context& c, Device& d) {
    d.push_sink = contiguous(kPushSinkBytes, 0, kPhysicalLimit - 1, 0x1000, 4);
    if (!d.push_sink) rt::trap(0, "D3D: out of guest memory for the push-buffer sink");
    st(c, g_device_storage, d.push_sink);
    st(c, g_device_storage + 4, d.push_sink + kPushSinkLimit);
}
void make_space(rt::Context& c) {
    const Device& d = device("D3DDevice_MakeSpace");
    st(c, g_device_storage, d.push_sink);
    ret(c, d.push_sink, 0);
}
void begin_state_big(rt::Context& c) {
    const Device& d = device("D3DDevice_BeginStateBig");
    const uint32_t dwords = arg(c, 0);
    // (Divided, not 4 * dwords: a count of 2^30 or more wrapped past the check,
    // and the game wrote that many dwords from the sink on.)
    if (dwords > (kPushSinkBytes - kPushSinkLimit - 0x200) / 4) unmodelled("D3DDevice_BeginStateBig", strf("%u dwords", dwords));
    uint32_t at = ld(c, g_device_storage);
    if (at + 4 * dwords >= ld(c, g_device_storage + 4) + 0x200) st(c, g_device_storage, at = d.push_sink);
    ret(c, at, 4);
}

// VOID D3DDevice_SetRenderTarget(D3DSurface* pRenderTarget, D3DSurface* pNewZStencil):
// as the original: a null target keeps the current one; the device holds
// internal references on both (the ones it drops get its fence as their
// last use, their texture's when they are a level of one); the depth
// buffer's largest depth (+0x944) and format bits (+0x948), the device's
// "drawing to the frame buffer" flag (0x100 at +8, cleared when the target
// is the back buffer), the anti-aliasing mode (+0x19FC), the multisample
// scale and viewport (D3D_CommonSetMultiSampleModeAndScale, which resets
// the viewport to the whole target), and the DXT1 noise state re-applied,
// all with D3D's own helpers. The renderer draws to whatever +0x19F4 and
// +0x19F8 name when it draws.
void set_render_target(rt::Context& c) {
    const uint32_t dev = g_device_storage;
    uint32_t target = arg(c, 0);
    const uint32_t depth = arg(c, 1);
    if (!target) target = ld(c, dev + host::device_offset(kDevRenderTarget));
    host::call_guest(c, host::layout_address(0x175970), {target});
    auto drop = [&](uint32_t surface) {
        const uint32_t parent = ld(c, surface + 0x14);
        st(c, (parent ? parent : surface) + 8, ld(c, dev + kDevFence));
        host::call_guest(c, host::layout_address(0x175B90), {surface});
    };
    if (const uint32_t old = ld(c, dev + host::device_offset(kDevRenderTarget))) drop(old);
    const uint32_t old_depth = ld(c, dev + host::device_offset(kDevDepth));
    st(c, dev + host::device_offset(kDevRenderTarget), target);
    if (old_depth) drop(old_depth);
    st(c, dev + host::device_offset(kDevDepth), depth);
    if (depth) {
        host::call_guest(c, host::layout_address(0x175970), {depth});
        host::call_guest(c, host::layout_address(0x17B080), {depth, dev + host::device_offset(0x944)});
        host::call_guest(c, host::layout_address(0x174080), {depth});
        st(c, dev + host::device_offset(0x948), c.eax);
    }
    const uint32_t flags = ld(c, dev + 8);
    if ((flags & 0x100u) && target == ld(c, dev + host::device_offset(kDevFrameBuffers))) st(c, dev + 8, flags & ~0x100u);
    host::call_guest(c, host::layout_address(0x17AF60), {target, depth});
    st(c, dev + host::device_offset(0x19FC), c.eax);
    c.ecx = dev;
    c.edx = host::layout_address(0x17FCF8);  // D3D's "whole target" viewport
    host::call_guest(c, host::layout_address(0x171F40), {});
    host::call_guest(c, host::layout_address(0x1715E0), {ld(c, g_render_state + 4 * 159)});  // D3DRS_DXT1NOISEENABLE
    ret(c, c.eax, 8);
}

// ------------------------------------------------- fences

// The device's fence counter (+0x2C) steps by 2 for each fence, as the
// original's D3D_SetFence (which also clears +0x3C). The renderer finishes
// a frame's work before Swap returns and copies what a draw reads when it is
// recorded, so every fence the game can name has passed: blocking on one
// returns at once.
void insert_fence(rt::Context& c) {
    const uint32_t fence = ld(c, g_device_storage + kDevFence);
    st(c, g_device_storage + 0x3C, 0);
    st(c, g_device_storage + kDevFence, fence + 2);
    ret(c, fence, 0);
}
void block_on_fence(rt::Context& c) {
    const uint32_t fence = arg(c, 0);
    if (fence > ld(c, g_device_storage + kDevFence))
        unmodelled("D3DDevice_BlockOnFence", strf("fence %u not yet inserted", fence));
    ret(c, c.eax, 4);
}

// ------------------------------------------------- draws
// A draw does what the original's state flush (0x179A20) does to D3D's own
// bookkeeping (the dirty flags it consumes: all but 0xC0000020; the base
// vertex index it last used at +0x20; the device's has-drawn flag 0x800 at
// +8), and records the draw for the renderer with a copy of the vertices it
// reads, so the game may reuse its buffers as soon as the call returns.
// The vertex arrays come from the shader object's attribute slots ({stream,
// offset, format} at +0x14 + 16 * slot; format 2 is disabled) and D3D's
// stream table (D3D_g_Stream: {stride, offset, vertex buffer} each).
uint32_t attribute_bytes(uint32_t format) {
    const uint32_t type = format & 0xF, size = (format >> 4) & 0xF;
    switch (type) {
        case 0: case 4: return size;        // UB_D3D, UB_OGL
        case 1: case 5: return 2 * size;    // S1, S32K
        case 2: return size == 7 ? 12 : 4 * size;  // F; size 7 is "3W" (D3DVSDT_FLOAT2H): three floats
        case 6: return 4 * size;            // CMP (11:11:10)
        default: return 0;
    }
}

void consume_dirty_state(rt::Context& c, uint32_t base_vertex) {
    const uint32_t dirty = ld(c, g_dirty_flags);
    st(c, g_dirty_flags, dirty & 0xC0000020u);
    if (!(dirty & 0x40000000u) && ((dirty & 0x40u) || ld(c, g_device_storage + 0x20) != base_vertex))
        st(c, g_device_storage + 0x20, base_vertex);
}

void notice_once(Device& d, const std::string& what) {
    if (std::ranges::find(d.said, what) != d.said.end()) return;
    d.said.push_back(what);
    std::printf("qilin_run: D3D: %s isn't drawn yet\n", what.c_str());
}


// ---- Vertices: each hardware attribute as vec4 floats, NV2A formats
// converted as the hardware reads them; missing components (0, 0, 0, 1).
struct Vertices {
    uint32_t count = 0, mask = 0;
    // The attributes' floats, in one block of their own: a draw's Vertices
    // move several times (and back to the spare), each move then a pointer's.
    std::unique_ptr<Floats[]> store = std::make_unique<Floats[]>(16);
    Floats* attr = store.get();
    uint32_t arena[16];  // an attribute in the vertex arena instead of `attr`: its first vertex (gfx::DrawCmd::arena)
    uint32_t constant = 0;  // bit n: attr[n] is one vec4 for every vertex (gfx::DrawCmd::constant_inputs)
    // The positions' guest bytes where they're in the arena (issue_draw's
    // flat draws need where they are on screen).
    const uint8_t* positions = nullptr;
    uint32_t position_stride = 0, position_format = 0;
    Device::VertexRun* run = nullptr;  // and the run they are
    Vertices() { std::fill_n(arena, 16, gfx::DrawCmd::kNoArena); }
};

// The constant the projection starts at in a program whose first four
// writes of oPos are dp4 (or dph) oPos.x … oPos.w of one temporary (the
// eye position) with four constants in a row; else -1. (The writes after
// them are D3D's screen-space step, from r12, which oPos is.)
int camera_matrix_of(const gfx::vsh::Program& p) {
    int n = -1, seen = 0, temp = -1;
    gfx::vsh::Mac mac = gfx::vsh::Mac::Nop;
    for (const gfx::vsh::Instruction& in : p.code) {
        if (in.out_is_const || in.out_address != gfx::vsh::kPos || !in.out_mask) continue;
        if (seen == 15) break;
        const int i = std::countl_zero(uint8_t(in.out_mask << 4));  // x 0 … w 3
        const gfx::vsh::Operand& a = in.a;
        if (in.out_from_ilu || (in.mac != gfx::vsh::Mac::Dp4 && in.mac != gfx::vsh::Mac::Dph) || std::popcount(in.out_mask) != 1 || in.relative ||
            a.kind != gfx::vsh::Src::Temp || a.negate || a.swizzle[0] != 0 || a.swizzle[1] != 1 || a.swizzle[2] != 2 || a.swizzle[3] != 3 ||
            in.b.kind != gfx::vsh::Src::Const || in.b.negate)
            return -1;
        if (i == 0) n = in.constant, seen = 0, temp = a.index, mac = in.mac;
        if (n < 0 || in.constant != n + i || a.index != temp || in.mac != mac || (seen & (1 << i))) return -1;
        seen |= 1 << i;
    }
    return seen == 15 && n + 4 <= 192 ? n : -1;
}

// The constant the matrix of a program's projected picture starts at (stage
// 0's s, t and q: the first, second and fourth of its rows): its only writes
// of oT0 dp4 of v0 with four constants in a row, none of which it writes
// itself; else -1.
int picture_matrix_of(const gfx::vsh::Program& p) {
    int n = -1, seen = 0;
    for (const gfx::vsh::Instruction& in : p.code) {
        if (!in.out_mask) continue;
        if (in.out_is_const) return -1;
        if (in.out_address != gfx::vsh::kT0) continue;
        const int i = std::countl_zero(uint8_t(in.out_mask << 4));  // x 0 … w 3
        const gfx::vsh::Operand& a = in.a;
        if (in.out_from_ilu || in.mac != gfx::vsh::Mac::Dp4 || std::popcount(in.out_mask) != 1 || in.relative || a.kind != gfx::vsh::Src::Input ||
            a.index != 0 || a.negate || a.swizzle[0] != 0 || a.swizzle[1] != 1 || a.swizzle[2] != 2 || a.swizzle[3] != 3 ||
            in.b.kind != gfx::vsh::Src::Const || in.b.negate || in.b.swizzle[0] != 0 || in.b.swizzle[1] != 1 || in.b.swizzle[2] != 2 || in.b.swizzle[3] != 3)
            return -1;
        if (!seen) n = in.constant - i;
        if (n < 0 || in.constant != n + i || (seen & (1 << i))) return -1;
        seen |= 1 << i;
    }
    return seen == 15 && n + 4 <= 192 ? n : -1;
}

// The constant a program's position matrix starts at, if its first four
// instructions are dp4 oPos.x … oPos.w of v0 with four constants in a row;
// else -1.
int position_matrix_of(const gfx::vsh::Program& p) {
    if (p.code.size() < 4) return -1;
    const int n = p.code[0].constant;
    for (int i = 0; i < 4; ++i) {
        const gfx::vsh::Instruction& in = p.code[size_t(i)];
        const gfx::vsh::Operand& a = in.a;
        if (in.mac != gfx::vsh::Mac::Dp4 || in.out_is_const || in.out_from_ilu || in.out_address != gfx::vsh::kPos ||
            in.out_mask != (8 >> i) || in.relative || in.constant != n + i || a.kind != gfx::vsh::Src::Input || a.index != 0 ||
            a.negate || a.swizzle[0] != 0 || a.swizzle[1] != 1 || a.swizzle[2] != 2 || a.swizzle[3] != 3 || in.b.kind != gfx::vsh::Src::Const)
            return -1;
    }
    return n;
}

void convert_attribute(const uint8_t* p, uint32_t format, float* out) {
    const uint32_t type = format & 0xF, size = (format >> 4) & 0xF;
    out[0] = out[1] = out[2] = 0, out[3] = 1;
    switch (type) {
        case 0:  // UB_D3D: a D3DCOLOR (B, G, R, A in memory) reads as R, G, B, A
            if (size == 4) {
                out[0] = p[2] / 255.0f, out[1] = p[1] / 255.0f, out[2] = p[0] / 255.0f, out[3] = p[3] / 255.0f;
                break;
            }
            [[fallthrough]];
        case 4:  // UB_OGL
            for (uint32_t k = 0; k < size && k < 4; ++k) out[k] = p[k] / 255.0f;
            break;
        case 1:  // S1: signed normalized, (2s + 1) / 65535
            for (uint32_t k = 0; k < size && k < 4; ++k) {
                int16_t v;
                std::memcpy(&v, p + 2 * k, 2);
                out[k] = (2.0f * v + 1.0f) / 65535.0f;
            }
            break;
        case 5:  // S32K: signed, not normalized
            for (uint32_t k = 0; k < size && k < 4; ++k) {
                int16_t v;
                std::memcpy(&v, p + 2 * k, 2);
                out[k] = float(v);
            }
            break;
        case 2:  // F
            if (size == 7) {  // 3W, D3DVSDT_FLOAT2H: (x, y, 0, w) from three floats
                std::memcpy(&out[0], p, 8);
                std::memcpy(&out[3], p + 8, 4);
                break;
            }
            for (uint32_t k = 0; k < size && k < 4; ++k) std::memcpy(&out[k], p + 4 * k, 4);
            break;
        case 6: {  // CMP: 11, 11 and 10 signed bits, normalized
            uint32_t v;
            std::memcpy(&v, p, 4);
            auto sn = [](uint32_t bits, uint32_t n) {
                const int32_t s = int32_t(bits << (32 - n)) >> (32 - n);
                return (2.0f * float(s) + 1.0f) / float((1u << n) - 1);
            };
            out[0] = sn(v & 0x7FF, 11), out[1] = sn(v >> 11 & 0x7FF, 11), out[2] = sn(v >> 22, 10);
            break;
        }
        default: break;
    }
}

// A run of `count` attributes `stride` bytes apart, as convert_attribute
// converts each, with the format chosen once for the run.
// A byte over 255 as a float, each the same quotient as the division.
const std::array<float, 256> kUnorm8 = [] {
    std::array<float, 256> t{};
    for (uint32_t k = 0; k < 256; ++k) t[k] = float(k) / 255.0f;
    return t;
}();

// The float formats' runs, a copy of a fixed size per vertex (one of a size
// known only at run time was a call into the C runtime for every vertex:
// a tenth of the mansion's heaviest frames).
template <uint32_t N>
void copy_float_run(const uint8_t* p, uint32_t stride, uint32_t count, float* out) {
    for (uint32_t i = 0; i < count; ++i, p += stride, out += 4) {
        if constexpr (N < 4) out[3] = 1;
        if constexpr (N < 3) out[2] = 0;
        if constexpr (N < 2) out[1] = 0;
        std::memcpy(out, p, 4 * N);
    }
}

// The signed 16-bit formats' runs, normalized or not.
template <uint32_t N>
void convert_short_run(const uint8_t* p, uint32_t stride, uint32_t count, bool normalized, float* out) {
    for (uint32_t i = 0; i < count; ++i, p += stride, out += 4) {
        int16_t v[N];
        std::memcpy(v, p, sizeof v);
        out[0] = out[1] = out[2] = 0, out[3] = 1;
        for (uint32_t k = 0; k < N; ++k) out[k] = normalized ? (2.0f * v[k] + 1.0f) / 65535.0f : float(v[k]);
    }
}

void convert_attribute_run(const uint8_t* p, uint32_t stride, uint32_t count, uint32_t format, float* out) {
    const uint32_t type = format & 0xF, size = (format >> 4) & 0xF;
    if (type == 2 && size >= 1 && size <= 4) {  // F: the common case, floats copied
        switch (size) {
            case 1: copy_float_run<1>(p, stride, count, out); break;
            case 2: copy_float_run<2>(p, stride, count, out); break;
            case 3: copy_float_run<3>(p, stride, count, out); break;
            default: copy_float_run<4>(p, stride, count, out); break;
        }
    } else if (type == 0 && size == 4) {  // UB_D3D colour
        for (uint32_t i = 0; i < count; ++i, p += stride, out += 4)
            out[0] = kUnorm8[p[2]], out[1] = kUnorm8[p[1]], out[2] = kUnorm8[p[0]], out[3] = kUnorm8[p[3]];
    } else if ((type == 1 || type == 5) && size >= 1 && size <= 4) {  // S1, S32K
        const bool normalized = type == 1;
        switch (size) {
            case 1: convert_short_run<1>(p, stride, count, normalized, out); break;
            case 2: convert_short_run<2>(p, stride, count, normalized, out); break;
            case 3: convert_short_run<3>(p, stride, count, normalized, out); break;
            default: convert_short_run<4>(p, stride, count, normalized, out); break;
        }
    } else if (type == 6) {  // CMP: packed normals
        for (uint32_t i = 0; i < count; ++i, p += stride, out += 4) {
            uint32_t v;
            std::memcpy(&v, p, 4);
            out[0] = (2.0f * float(int32_t(v << 21) >> 21) + 1.0f) / 2047.0f;
            out[1] = (2.0f * float(int32_t(v << 10) >> 21) + 1.0f) / 2047.0f;
            out[2] = (2.0f * float(int32_t(v) >> 22) + 1.0f) / 1023.0f;
            out[3] = 1;
        }
    } else {
        for (uint32_t i = 0; i < count; ++i, p += stride, out += 4) convert_attribute(p, format, out);
    }
}

// Vertices' buffers are kept for the next draw rather than freed (a draw
// is several of them, many times a frame). One spare set per host thread.
thread_local Vertices t_spare_vertices;
thread_local std::vector<uint32_t> t_spare_sequence;
Vertices take_vertices() {
    Vertices v = std::move(t_spare_vertices);
    if (!v.store) v.store = std::make_unique<Floats[]>(16), v.attr = v.store.get();  // (the spare is out: a draw within a draw)
    v.count = v.mask = v.constant = 0;
    v.positions = nullptr, v.run = nullptr;
    std::fill_n(v.arena, 16, gfx::DrawCmd::kNoArena);
    return v;
}
std::vector<uint32_t> take_sequence(uint32_t n) {
    std::vector<uint32_t> s = std::move(t_spare_sequence);
    s.resize(n);
    return s;
}

// The shader object's hardware attributes in order: slot n's {stream, offset, format}.
struct Slot {
    uint32_t stream, offset, format, bytes;
};
// And by stream: which slots it feeds, the bytes of a vertex they read
// ([lo, hi)), and a hash of the lot (a vertex run's `layout`).
struct StreamLayout {
    uint32_t slots = 0, lo = UINT32_MAX, hi = 0;
    uint64_t hash = 0x9E3779B97F4A7C15ull;
};
struct VertexLayout {
    uint32_t shader = 0;  // the object it is from; 0 for none
    uint8_t words[16 * 16];  // as they were in it
    std::array<Slot, 16> slots;
    std::array<StreamLayout, 16> streams;
    uint32_t used = 0;  // bit s: stream s feeds a slot
};
// Kept for the shader objects used last, and made again when an object's
// words aren't what they were (D3D writes one object over for every FVF).
// The reference lasts until the next call.
const VertexLayout& vertex_layout(rt::Context& c, const char* fn) {
    const uint32_t vs = ld(c, g_device_storage + host::device_offset(kDevVertexShader));
    thread_local std::array<VertexLayout, 32> cache;
    VertexLayout& l = cache[(vs * 0x9E3779B1u) >> 27];
    rt::check(mem(c), vs + 0x14, sizeof l.words, 0);
    const uint8_t* const words = mem(c).base + vs + 0x14;
    if (l.shader == vs && vs && std::memcmp(l.words, words, sizeof l.words) == 0) return l;
    l.shader = 0;  // (none, should a slot stop below)
    l.streams.fill({}), l.used = 0;
    for (uint32_t n = 0; n < 16; ++n) {
        Slot& s = l.slots[n];
        const uint32_t a = vs + 0x14 + 16 * n;
        s = {ld(c, a), ld(c, a + 4), ld(c, a + 8), 0};
        if (s.format == 2) continue;
        s.bytes = attribute_bytes(s.format);
        if (!s.bytes || s.stream > 15) unmodelled(fn, strf("vertex attribute %u: format %#x, stream %u", n, s.format, s.stream));
        StreamLayout& t = l.streams[s.stream];
        t.slots |= 1u << n;
        t.hash = (t.hash ^ (uint64_t(n) << 56 | uint64_t(s.offset) << 24 | s.format)) * 0xFF51AFD7ED558CCDull;
        t.lo = std::min(t.lo, s.offset), t.hi = std::max(t.hi, s.offset + s.bytes);
        l.used |= 1u << s.stream;
    }
    std::memcpy(l.words, words, sizeof l.words);
    l.shader = vs;
    return l;
}
const std::array<Slot, 16>& slots(rt::Context& c, const char* fn) { return vertex_layout(c, fn).slots; }

// Draws of this many vertices or more keep their converted streams in the
// vertex arena; smaller ones cost less to convert than to look up.
constexpr uint32_t kArenaMinVertices = 16;
// A stream whose bytes change this many draws in a row is drawn the old
// way (converted into the ring each time, no comparison) for a while.
constexpr uint32_t kUnstableChanges = 3, kUnstableSwaps = 300;
void forget_vertex_run(Device& d, Device::VertexRun& r) {
    if (r.vertices) d.renderer->arena_free(r.first, r.vertices);
    r.vertices = 0;
    r.floor.reset();
    if (r.whole) --r.whole->runs, r.whole = nullptr;
}
void forget_whole_buffer(Device& d, Device::WholeBuffer& w) {
    if (w.room && w.room.use_count() == 1) d.renderer->arena_free(w.room->first, w.room->vertices);
    w.room.reset(), w.count = 0;
}
void age_whole_buffers(Device& d, uint32_t idle) {
    for (auto it = d.whole_buffers.begin(); it != d.whole_buffers.end();) {
        Device::WholeBuffer& w = it->second;
        if (d.swaps - w.used > idle) forget_whole_buffer(d, w);
        if (!w.room && !w.runs) it = d.whole_buffers.erase(it);
        else ++it;
    }
}

// Frames for a time given in the console's (30 a second): as many more as are
// shown now. Counted in frames alone, at 240 a second what was out of sight
// for half a second left the arena, and looking back converted it all again.
float swap_share(const Device& d) {
    return d.frame_rate == platform::Settings::FrameRate::Original ? 1.0f : std::clamp(d.swaps_a_second / 30.0f, 1.0f, 40.0f);
}
uint32_t swaps_for(const Device& d, uint32_t console_swaps) { return uint32_t(float(console_swaps) * swap_share(d)); }
void measure_swap_rate(Device& d) {
    const auto now = std::chrono::steady_clock::now();
    const float seconds = std::chrono::duration<float>(now - d.rate_from).count();
    if (seconds < 1) return;
    if (d.rate_from_swap) d.swaps_a_second = float(d.swaps - d.rate_from_swap) / seconds;
    d.rate_from = now, d.rate_from_swap = d.swaps;
    // The replacements' rest goes on for as long as it was meant to: five
    // minutes begun at 240 a second were twenty on the pause page, at 60.
    const float share = swap_share(d), by = share / std::exchange(d.pack_share, share);
    if (by == 1) return;
    const auto at_this_rate = [by](uint32_t swaps) { return uint32_t(std::lround(double(swaps) * double(by))); };
    d.pack_rest = at_this_rate(d.pack_rest);
    if (d.pack_open && int32_t(d.pack_open - d.swaps) > 0) d.pack_open = std::max(d.swaps + at_this_rate(d.pack_open - d.swaps), 1u);
}

// Runs not drawn lately leave the arena: all of them looked at under
// pressure, and a 64th at each Swap (the whole map and the index made again
// every 64th frame took a few milliseconds of that frame).
// (`parts`: 64, or fewer to have looked at all of them sooner.)
void age_vertex_runs(Device& d, uint32_t idle, uint32_t parts) {
    if (d.swaps % 8 == 0) age_whole_buffers(d, idle);
    if (d.vertex_runs.empty()) return;
    const size_t buckets = d.vertex_runs.bucket_count();
    thread_local std::vector<uint64_t> going;
    going.clear();
    for (size_t n = buckets / parts + 1; n; --n) {
        d.run_bucket = (d.run_bucket + 1) % buckets;
        for (auto it = d.vertex_runs.begin(d.run_bucket); it != d.vertex_runs.end(d.run_bucket); ++it) {
            if (d.swaps - it->second.used <= idle) continue;
            forget_vertex_run(d, it->second);
            going.push_back(it->first);
        }
    }
    if (!going.empty()) d.last_run = nullptr;
    for (const uint64_t key : going) d.run_index.erase(key), d.vertex_runs.erase(key);
}
void sweep_vertex_runs(Device& d, uint32_t idle) {
    bool erased = false;
    for (auto it = d.vertex_runs.begin(); it != d.vertex_runs.end();) {
        if (d.swaps - it->second.used > idle) {
            forget_vertex_run(d, it->second);
            it = d.vertex_runs.erase(it);
            erased = true;
        } else {
            ++it;
        }
    }
    if (erased) d.last_run = nullptr, d.run_index.rebuild(d.vertex_runs);
    age_whole_buffers(d, idle);
}
// Room in the arena for `count` vertices, or none now.
bool arena_room(Device& d, uint32_t count, uint32_t* first) {
    if (d.renderer->arena_alloc(count, first)) return true;
    // Dynamic meshes fill the arena in the mansion. Scanning every
    // cached run for every failed allocation then makes a frame
    // quadratic in its draws. Runs age only at Swap, so one pressure
    // sweep per frame finds everything this frame can evict. Frees
    // are GPU-deferred: retrying immediately cannot use their space.
    if (d.vertex_pressure_sweep != d.swaps) {
        d.vertex_pressure_sweep = d.swaps;
        ++d.vertex_pressure_sweeps;
        sweep_vertex_runs(d, 2);
    }
    ++d.arena_full;
    return false;
}

// One stream's attributes for a run of vertices from the vertex arena:
// as converted before if the guest's bytes are the same, else converted
// into it now. False to convert them for this draw only (a small draw, a
// stream that keeps changing, or no room).
constexpr uint32_t kSettledSwaps = 60;

// Guest memory that hasn't changed for kSettledSwaps frames (a vertex run,
// a texture's texels) isn't compared whole with its copy every frame:
//   - after a lock of the resource it lies in, it is (the count of locks);
//   - one frame in sixteen it is, each on its own frame (quick_look);
//   - otherwise eight words spread over it are (sample_bytes), which a
//     scene loaded over the same memory fails at once.
// So a write the game makes without a lock, to memory still for a second,
// that misses all eight words, shows up to fifteen frames late; everything
// else is seen in the frame it happens, as before. A fight compared 12 MB
// of vertices and its textures whole every frame, an eighth of the game
// thread. QILIN_CHECK_SETTLED=1 compares whole as well, and reports what
// the quick look missed (none, in the story and the first fight).
uint64_t sample_bytes(const uint8_t* p, uint64_t bytes) {
    uint64_t h = bytes * 0x9E3779B97F4A7C15ull;
    if (bytes < 64) {
        for (uint64_t k = 0; k < bytes; ++k) h = (h ^ p[k]) * 0xFF51AFD7ED558CCDull;
        return h;
    }
    const uint64_t step = (bytes - 8) / 7;
    for (uint64_t k = 0; k < 8; ++k) {
        uint64_t word;
        std::memcpy(&word, p + k * step, 8);
        h = (h ^ word) * 0xFF51AFD7ED558CCDull;
        h ^= h >> 29;
    }
    return h;
}
// Off unless QILIN_QUICK_COMPARE=1 (v0.43.2): with it on, a player saw a
// fault when picking items up that wasn't there before, so everything is
// compared whole again until that's understood.
bool quick_look(const Device& d, uint64_t key) {
    static const bool on = std::getenv("QILIN_QUICK_COMPARE") != nullptr;
    return on && ((d.swaps + uint32_t(key >> 24)) & 15) != 0;
}
bool check_settled() {
    static const bool on = std::getenv("QILIN_CHECK_SETTLED") != nullptr;
    return on;
}

// How many vertices from `at` on there can be before the next buffer read
// with this one, of `bytes` each, `stride` apart; `none` where nothing says.
uint64_t vertices_to_next(const Device& d, uint32_t base, uint32_t at, uint32_t stride, uint32_t bytes, uint64_t none) {
    const auto next = d.track.loaded.upper_bound(base);
    return next == d.track.loaded.end() || *next < uint64_t(at) + bytes ? none : (*next - at - bytes) / stride + 1;
}
uint64_t whole_key(uint32_t at, uint32_t stride, uint64_t layout) { return (uint64_t(at) << 32 | stride) * 0x9E3779B97F4A7C15ull ^ layout; }
// The whole buffer a run is drawn of (Device::WholeBuffer), converted as far
// as the run goes at least: to the end of the shortest of the buffers this
// draw reads side by side (each ends where the next one begins, or before),
// if that is within a piece of the arena, else twice as far as before. Null
// where the run needs room of its own.
constexpr uint32_t kMostWhole = 1u << 17;  // (a piece of the arena)
Device::WholeBuffer* whole_buffer(rt::Context& c, Device& d, const VertexLayout& vl, uint32_t stream, Device::VertexRun& r) {
    if (!r.whole) {
        if (r.at < r.base) return nullptr;
        const uint32_t at = r.base + (r.at - r.base) % r.stride, from = (r.at - at) / r.stride;
        if (uint64_t(from) + r.count > kMostWhole) return nullptr;
        Device::WholeBuffer& w = d.whole_buffers[whole_key(at, r.stride, r.layout)];
        if (!w.stride) w.at = at, w.stride = r.stride, w.layout = r.layout;
        if (w.at != at || w.stride != r.stride || w.layout != r.layout || w.refused_until > d.swaps) return nullptr;
        forget_vertex_run(d, r);  // (room of its own, from before)
        r.first = from;
        r.whole = &w, ++w.runs;
    }
    Device::WholeBuffer& w = *r.whole;
    const uint32_t end = r.first + r.count;
    const bool same = w.room && buffer_since(d, *r.buffer, w.seen) == Since::Same;
    if (same && end <= w.count) {
        w.used = d.swaps;
        return &w;
    }
    if (w.refused_until > d.swaps) return nullptr;
    const uint32_t fed = vl.streams[stream].slots, hi = vl.streams[stream].hi;
    // What the draw's other streams say: where they end, and whether one has
    // room at these very indices, whose attributes aren't this one's.
    constexpr uint64_t kNone = UINT64_MAX;
    const uint32_t index = (r.at - r.base - ld(c, g_stream_table + 12 * stream + 4)) / r.stride;  // the run's first, as the draw counts them
    uint64_t fit = vertices_to_next(d, r.base, r.at, r.stride, hi, kNone);
    std::array<std::shared_ptr<Device::WholeRoom>, 16> beside;
    for (uint32_t bits = vl.used & ~(1u << stream); bits; bits &= bits - 1) {
        const uint32_t s = uint32_t(std::countr_zero(bits)), entry = g_stream_table + 12 * s;
        const uint32_t stride = ld(c, entry), vb = ld(c, entry + 8), data = vb ? ld(c, vb + 4) : 0;
        const auto other = d.track.buffers.find(data);
        if (!stride || !vb || other == d.track.buffers.end() || !other->second.loaded) continue;
        const uint32_t at = data + ld(c, entry + 4) + stride * index;
        if (const uint64_t its = vertices_to_next(d, data, at, stride, vl.streams[s].hi, kNone); its >= r.count) fit = std::min(fit, its);
        const uint32_t from = (at - data) / stride;
        const auto w2 = d.whole_buffers.find(whole_key(at - from * stride, stride, vl.streams[s].hash));
        if (from == r.first && w2 != d.whole_buffers.end()) beside[s] = w2->second.room;
    }
    uint32_t count = std::max(end, same ? std::min(w.count * 2, kMostWhole) : 0u);
    if (fit != kNone && r.first + fit >= end && r.first + fit <= kMostWhole) count = std::max(uint32_t(r.first + fit), same ? w.count : 0u);
    if (uint64_t(w.at) + uint64_t(w.stride) * (count - 1) + hi > std::min<uint64_t>(c.mem_size, rt::g_ram_size)) count = end;  // (RAM's end; past it only what is committed can be read)
    forget_whole_buffer(d, w);
    for (const auto& room : beside)
        if (room && !(room->attributes & fed) && room->vertices >= end) {
            w.room = room, count = std::min(count, room->vertices);
            break;
        }
    if (!w.room) {
        beside = {};  // (arena_room may give rooms back: held here as well, one would be lost)
        uint32_t first = 0;
        if (!arena_room(d, count, &first)) {
            w.refused_until = d.swaps + kUnstableSwaps;
            return nullptr;
        }
        w.room = std::make_shared<Device::WholeRoom>(Device::WholeRoom{first, count, 0});
    }
    for (uint32_t bits = fed; bits; bits &= bits - 1)  // (room, but no memory for these: as without room)
        if (!d.renderer->arena_attribute(uint32_t(std::countr_zero(bits)), w.room->first)) {
            forget_whole_buffer(d, w);
            w.refused_until = d.swaps + kUnstableSwaps;
            return nullptr;
        }
    w.room->attributes |= fed;
    w.count = count, w.used = d.swaps, w.seen = d.track.gen;
    const std::array<Slot, 16>& sl = vl.slots;
    const uint8_t* const from = mem(c).base + w.at;
    for (uint32_t bits = fed; bits; bits &= bits - 1) {
        const uint32_t n = uint32_t(std::countr_zero(bits));
        convert_attribute_run(from + sl[n].offset, w.stride, count, sl[n].format, d.renderer->arena_attribute(n, w.room->first));
    }
    if (check_tracking()) w.src.assign(from, from + size_t(w.stride) * (count - 1) + hi);
    return &w;
}

bool stream_from_arena(rt::Context& c, Device& d, const VertexLayout& vl, uint32_t stream, uint32_t base, uint32_t stream_at,
                       uint32_t stride, uint32_t count, Vertices& v) {
    static const bool off = [] { const char* e = std::getenv("QILIN_NO_VERTEX_CACHE"); return e && *e == '1'; }();
    if (off || count < kArenaMinVertices) return false;
    // The attributes it feeds, and the bytes they read.
    const std::array<Slot, 16>& sl = vl.slots;
    const uint32_t fed = vl.streams[stream].slots, lo = vl.streams[stream].lo, hi = vl.streams[stream].hi;
    const uint64_t layout = vl.streams[stream].hash;
    const uint32_t src_at = stream_at + lo;
    const uint64_t span = uint64_t(stride) * (count - 1) + (hi - lo);
    if (uint64_t(src_at) + span > 0x100000000ull) return false;
    rt::check(mem(c), src_at, span, 0);
    const uint8_t* src = mem(c).base + src_at;
    const uint64_t key = (uint64_t(stream_at) << 32 | stride) * 0x9E3779B97F4A7C15ull ^ uint64_t(count) * 0xC2B2AE3D27D4EB4Full ^ layout;
    // Admission: a run gets room in the arena only when it is drawn again in
    // a later frame than its first. In the mansion the imps' meshes are made
    // at a new address every frame (about 3,700 runs a frame); kept on first
    // sight they filled the arena with runs never drawn again, and half the
    // frame's draws (about 1,500), the scenery's included, were converted
    // for their draw only, every frame. Its first frame a run is converted
    // for each draw, as a run without room is.
    // A run of a buffer read from the disc and never locked is a scene's own,
    // drawn in every frame it is in sight: it is kept at once, in the whole
    // buffer's room (whole_buffer). A large room's first frame converted all
    // of them for their draws alone, 25 ms of copying them to the render
    // thread, and its second once more.
    // (The run through the flat index: Device::RunIndex.)
    Device::VertexRun* run = d.run_index.find(key);
    if (!run) {
        const auto buffer = d.track.buffers.find(base);
        const bool loaded = buffer != d.track.buffers.end() && buffer->second.loaded && buffer->second.locked != d.swaps;
        if (!loaded && !d.run_candidates.again(key, d.swaps)) return ++d.runs_turned_away, false;
        ++d.runs_admitted;
        run = &d.vertex_runs.try_emplace(key).first->second;
        d.run_index.add(key, run);
    }
    Device::VertexRun& r = *run;
    // A frame's runs come in the last one's order, near enough: the run that
    // followed this one is fetched while this draw is made (its memory was
    // out of the cache by its turn, where most of this function's time went).
    if (d.last_run && d.last_run != run) d.last_run->next = {key, run, r.buffer};
    d.last_run = run;
    if (r.next.run) d.run_index.prefetch(r.next.key), prefetch(r.next.run), prefetch(r.next.buffer);
    auto from_arena = [&](uint32_t first) {
        v.mask |= fed;
        for (uint32_t bits = fed; bits; bits &= bits - 1) v.arena[std::countr_zero(bits)] = first;
        if (fed & 1) v.positions = mem(c).base + stream_at + sl[0].offset, v.position_stride = stride, v.position_format = sl[0].format, v.run = &r;
        return true;
    };
    const bool same_run = r.at == stream_at && r.stride == stride && r.count == count && r.layout == layout && r.base == base;
    if (!same_run) {  // new, or another run under the same key: start over
        forget_vertex_run(d, r);
        r = Device::VertexRun{};
        r.at = stream_at, r.stride = stride, r.count = count, r.layout = layout, r.base = base;
    }
    if (!r.buffer) r.buffer = &d.track.buffers[base];
    r.used = d.swaps;
    if (r.buffer->loaded && r.buffer->locked != d.swaps && stride && d.track.exact && !r.buffer->foreign) {
        if (const Device::WholeBuffer* w = whole_buffer(c, d, vl, stream, r)) {
            if (check_tracking() && std::memcmp(w->src.data() + (src_at - w->at), src, size_t(span)) != 0) tracking_missed(d, "a whole vertex buffer", stream_at);
            return from_arena(w->room->first + r.first);
        }
    }
    if (r.whole) forget_vertex_run(d, r);  // (locked since, or no room for all of it)
    if (r.unstable_until > d.swaps) return false;
    // Compared again only after a lock or registration of its vertex buffer
    // (what the CPU writes, above). Where the tracking can't say, as below.
    const Since since = buffer_since(d, *r.buffer, r.vertices ? r.seen : 0);
    static const bool stats = std::getenv("QILIN_VERTEX_STATS") != nullptr;
    // (Nearly every draw: nothing further to look at.)
    if (since == Since::Same && r.vertices && !stats && !check_tracking() && !check_settled()) {
        r.changes = 0;
        return from_arena(r.first);
    }
    if (since == Since::Same && check_tracking() && (r.src.size() != span || std::memcmp(r.src.data(), src, size_t(span)) != 0))
        tracking_missed(d, "a vertex run", stream_at);
    // A run that hasn't changed for kSettledSwaps is looked at once a frame,
    // at its first draw (the game draws the same floor once more for each
    // character's shadow: comparing every draw was 30 MB a frame in a
    // fight), and that look is the quick one above unless its buffer was
    // locked since or it's the run's frame for a whole comparison.
    // Any lock has a run compared again, as before v0.43.1 (only its own buffer's with QILIN_QUICK_COMPARE).
    static const bool per_buffer = std::getenv("QILIN_QUICK_COMPARE") != nullptr;
    const uint64_t locked = per_buffer ? d.vertex_lock_of(stream_at) : d.vertex_epoch;
    const bool kept = r.vertices && r.src.size() == span;
    const bool still = kept && d.swaps - r.changed >= kSettledSwaps && r.checked_epoch >= locked;
    const bool seen = (since == Since::Same && r.src.size() == span) || (since == Since::EachFrame && still && r.checked_swap == d.swaps);
    // (Whole where the tracking asks for it: buffer_vouched's frames too.)
    const bool quick = still && !seen && since != Since::Compare && quick_look(d, key);
    const bool same = seen || (quick ? sample_bytes(src, span) == r.sample : kept && std::memcmp(r.src.data(), src, size_t(span)) == 0);
    if (check_settled() && same && (seen || quick) && std::memcmp(r.src.data(), src, size_t(span)) != 0)
        std::fprintf(stderr, "qilin: a settled vertex run changed without a lock (%s): %08X stride %u count %u, swap %u\n",
                     seen ? "between draws of one frame" : "the quick look missed it", stream_at, stride, count, d.swaps);
    if (stats) {
        static uint64_t n[4], bytes[4];
        static uint32_t at_swap = 0;
        const int why = seen ? 0 : quick ? 1 : kept ? 2 : 3;
        ++n[why], bytes[why] += span;
        if (d.swaps >= at_swap + 600) {
            std::fprintf(stderr, "qilin: vertex runs over 600 frames: seen this frame %llu, a quick look %llu (%llu MB), compared whole %llu (%llu MB), new %llu (%llu MB); %zu runs\n",
                         (unsigned long long)n[0], (unsigned long long)n[1], (unsigned long long)(bytes[1] >> 20), (unsigned long long)n[2],
                         (unsigned long long)(bytes[2] >> 20), (unsigned long long)n[3], (unsigned long long)(bytes[3] >> 20), d.vertex_runs.size());
            for (int k = 0; k < 4; ++k) n[k] = bytes[k] = 0;
            at_swap = d.swaps;
        }
    }
    if (same) {
        r.changes = 0;
        r.checked_swap = d.swaps, r.checked_epoch = d.vertex_epoch;
        r.seen = buffer_vouched(d, *r.buffer, since);
    } else {
        r.changed = d.swaps;
        if (r.vertices && ++r.changes >= kUnstableChanges) {  // changes every time: not worth keeping
            forget_vertex_run(d, r);
            r.src.clear();
            r.src.shrink_to_fit();
            r.changes = 0;
            r.unstable_until = d.swaps + kUnstableSwaps;
            return false;
        }
        // Converted afresh into new vertices (the old may still be read by
        // draws in flight), each attribute into its plane at the same index.
        forget_vertex_run(d, r);
        if (!arena_room(d, count, &r.first)) return false;
        r.vertices = count;
        for (uint32_t bits = fed; bits; bits &= bits - 1) {
            const uint32_t n = uint32_t(std::countr_zero(bits));
            float* const to = d.renderer->arena_attribute(n, r.first);
            if (!to) return forget_vertex_run(d, r), false;  // (no memory for it: for this draw alone)
            convert_attribute_run(mem(c).base + stream_at + sl[n].offset, stride, count, sl[n].format, to);
        }
        r.src.assign(src, src + span);
        r.sample = sample_bytes(src, span);
        r.seen = buffer_vouched(d, *r.buffer, since);
    }
    return from_arena(r.first);
}

Vertices vertex_arrays(rt::Context& c, const char* fn, uint32_t base, uint32_t first, uint32_t count) {
    if (ld(c, g_dirty_flags) & 0x40000000u) unmodelled(fn, "a draw from SetVertexShaderInput streams");
    Device& d = device(fn);
    if (c.fs_base != d.track.draw_thread && d.track.exact) {  // the tracking's premise: one thread draws
        d.track.exact = false;
        std::printf("qilin_run: D3D: a draw from a second thread (%08X): every texture and vertex run is compared each frame from now on\n", c.fs_base);
    }
    Vertices v = take_vertices();
    v.count = count;
    const VertexLayout& vl = vertex_layout(c, fn);
    const std::array<Slot, 16>& sl = vl.slots;
    for (uint32_t streams = vl.used; streams; streams &= streams - 1) {
        const uint32_t s = uint32_t(std::countr_zero(streams)), fed = vl.streams[s].slots;
        const uint32_t entry = g_stream_table + 12 * s;
        const uint32_t stride = ld(c, entry), vb = ld(c, entry + 8);
        if (!vb) unmodelled(fn, strf("vertex attribute %u reads stream %u, which has no buffer", uint32_t(std::countr_zero(fed)), s));
        const uint32_t data = ld(c, vb + 4), stream_at = data + ld(c, entry + 4) + stride * (base + first);
        if (stream_from_arena(c, d, vl, s, data, stream_at, stride, count, v)) continue;
        v.mask |= fed;
        for (uint32_t bits = fed; bits; bits &= bits - 1) {
            const uint32_t n = uint32_t(std::countr_zero(bits)), at = stream_at + sl[n].offset;
            if (!count) {
                v.attr[n].clear();
                continue;
            }
            // The whole run, checked once (as the byte loads it replaces were),
            // then read in place; checked before the floats are sized by the
            // count (a count past guest memory was a bad_alloc, not a guest fault).
            const uint64_t span = uint64_t(stride) * (count - 1) + sl[n].bytes;
            if (uint64_t(at) + span > 0x100000000ull) unmodelled(fn, strf("vertex attribute %u runs past 4 GB", n));
            rt::check(mem(c), at, span, 0);
            v.attr[n].resize(size_t(count) * 4);
            convert_attribute_run(mem(c).base + at, stride, count, sl[n].format, v.attr[n].data());
        }
    }
    return v;
}

// Inline vertices (INLINE_ARRAY): whole vertices, the enabled attributes in
// hardware order, each its format's size.
Vertices inline_vertices(rt::Context& c, const char* fn, const std::vector<uint32_t>& dwords) {
    const auto& sl = slots(c, fn);
    uint32_t stride = 0;
    for (const Slot& s : sl) stride += s.bytes;
    if (!stride || stride % 4) unmodelled(fn, strf("inline vertices of %u bytes", stride));
    Vertices v = take_vertices();
    v.count = uint32_t(dwords.size() * 4 / stride);
    const auto* bytes = reinterpret_cast<const uint8_t*>(dwords.data());
    for (uint32_t n = 0, off = 0; n < 16; ++n) {
        if (!sl[n].bytes) continue;
        v.mask |= 1u << n;
        v.attr[n].resize(size_t(v.count) * 4);
        convert_attribute_run(bytes + off, stride, v.count, sl[n].format, v.attr[n].data());
        off += sl[n].bytes;
    }
    return v;
}

// NV2A primitives (D3DPRIMITIVETYPE has the same numbers) as Vulkan's:
// loops, fans, quads, quad strips and polygons become indexed lists.
gfx::Primitive convert_primitive(const char* fn, uint32_t prim, std::vector<uint32_t>& seq, bool& indexed) {
    // The converted list is built in a buffer kept from the last draw, which
    // takes the old sequence's buffer in turn: no allocation per draw.
    thread_local std::vector<uint32_t> t_converted;
    std::vector<uint32_t> out = std::move(t_converted);
    out.clear();
    const size_t n = seq.size();
    auto done = [&] {
        t_converted = std::move(seq);
        seq = std::move(out);
        indexed = true;
    };
    // Kinds Vulkan draws as they are hand the buffer back unused (before,
    // it went with `out`, and the next fan or quad list allocated anew).
    auto as_is = [&](gfx::Primitive p) {
        t_converted = std::move(out);
        return p;
    };
    switch (prim) {
        case 1: return as_is(gfx::Primitive::Points);
        case 2: return as_is(gfx::Primitive::Lines);
        case 4: return as_is(gfx::Primitive::LineStrip);
        case 5: return as_is(gfx::Primitive::Triangles);
        case 6: return as_is(gfx::Primitive::TriangleStrip);
        case 3:
            for (size_t i = 0; i < n && n >= 2; ++i) out.push_back(seq[i]), out.push_back(seq[(i + 1) % n]);
            done();
            return gfx::Primitive::Lines;
        case 7: case 10:
            for (size_t i = 1; i + 1 < n; ++i) out.insert(out.end(), {seq[0], seq[i], seq[i + 1]});
            break;
        case 8:
            for (size_t i = 0; i + 3 < n; i += 4) out.insert(out.end(), {seq[i], seq[i + 1], seq[i + 2], seq[i], seq[i + 2], seq[i + 3]});
            break;
        case 9:
            for (size_t i = 0; i + 3 < n; i += 2)
                out.insert(out.end(), {seq[i], seq[i + 1], seq[i + 3], seq[i], seq[i + 3], seq[i + 2]});
            break;
        default: unmodelled(fn, strf("primitive type %u", prim));
    }
    done();
    return gfx::Primitive::Triangles;
}

// A byte over 255 as a float, from a table (the same values: 19 colours a
// draw, four divisions each, were 1.6% of the game's thread).
const std::array<float, 256> kByteFloat = [] {
    std::array<float, 256> t{};
    for (uint32_t i = 0; i < 256; ++i) t[i] = float(i) / 255.0f;
    return t;
}();
void color_to_float(uint32_t argb, float* out) {
    out[0] = kByteFloat[argb >> 16 & 0xFF], out[1] = kByteFloat[argb >> 8 & 0xFF], out[2] = kByteFloat[argb & 0xFF];
    out[3] = kByteFloat[argb >> 24];
}

gfx::BlendFactor blend_factor(const char* fn, uint32_t v) {
    switch (v) {
        case 0: return gfx::BlendFactor::Zero;
        case 1: return gfx::BlendFactor::One;
        case 0x300: return gfx::BlendFactor::SrcColor;
        case 0x301: return gfx::BlendFactor::OneMinusSrcColor;
        case 0x302: return gfx::BlendFactor::SrcAlpha;
        case 0x303: return gfx::BlendFactor::OneMinusSrcAlpha;
        case 0x304: return gfx::BlendFactor::DstAlpha;
        case 0x305: return gfx::BlendFactor::OneMinusDstAlpha;
        case 0x306: return gfx::BlendFactor::DstColor;
        case 0x307: return gfx::BlendFactor::OneMinusDstColor;
        case 0x308: return gfx::BlendFactor::SrcAlphaSaturate;
        case 0x8001: return gfx::BlendFactor::ConstantColor;
        case 0x8002: return gfx::BlendFactor::OneMinusConstantColor;
        case 0x8003: return gfx::BlendFactor::ConstantAlpha;
        case 0x8004: return gfx::BlendFactor::OneMinusConstantAlpha;
        default: unmodelled(fn, strf("blend factor %#x", v));
    }
}
gfx::BlendOp blend_op(const char* fn, uint32_t v) {
    switch (v) {
        case 0x8006: return gfx::BlendOp::Add;
        case 0x800A: return gfx::BlendOp::Subtract;
        case 0x800B: return gfx::BlendOp::ReverseSubtract;
        case 0x8007: return gfx::BlendOp::Min;
        case 0x8008: return gfx::BlendOp::Max;
        default: unmodelled(fn, strf("blend operation %#x", v));
    }
}
gfx::Compare compare(const char* fn, uint32_t v) {
    if (v < 0x200 || v > 0x207) unmodelled(fn, strf("compare function %#x", v));
    return gfx::Compare(v - 0x200);
}
gfx::StencilOp stencil_op(const char* fn, uint32_t v) {
    switch (v) {
        case 0x1E00: return gfx::StencilOp::Keep;
        case 0: return gfx::StencilOp::Zero;
        case 0x1E01: return gfx::StencilOp::Replace;
        case 0x1E02: return gfx::StencilOp::IncrementClamp;
        case 0x1E03: return gfx::StencilOp::DecrementClamp;
        case 0x150A: return gfx::StencilOp::Invert;
        case 0x8507: return gfx::StencilOp::IncrementWrap;
        case 0x8508: return gfx::StencilOp::DecrementWrap;
        default: unmodelled(fn, strf("stencil operation %#x", v));
    }
}

constexpr float kOverlayBias = 8.0f;  // see D3DRS_ZBIAS below
constexpr float kOverlayBiasLimit = 1.0f / 4096;
// D3D's render states this needs (XDK 5659 numbering).
enum Rs : uint32_t {
    kRsPsConstant0 = 10, kRsPsConstant1 = 18, kRsPsAlphaOutputs = 26, kRsPsRgbInputs = 34, kRsPsCompareMode = 42,
    kRsPsFinalC0 = 43, kRsPsFinalC1 = 44, kRsPsRgbOutputs = 45, kRsPsCombinerCount = 53, kRsPsDotMapping = 55, kRsPsInputTexture = 56,
    kRsZFunc = 57, kRsAlphaFunc = 58, kRsAlphaBlendEnable = 59, kRsAlphaTestEnable = 60, kRsAlphaRef = 61, kRsSrcBlend = 62,
    kRsDestBlend = 63, kRsZWriteEnable = 64, kRsColorWriteEnable = 67, kRsStencilZFail = 68, kRsStencilPass = 69, kRsStencilFunc = 70,
    kRsStencilRef = 71, kRsStencilMask = 72, kRsStencilWriteMask = 73, kRsBlendOp = 74, kRsBlendColor = 75,
    kRsPsTextureModes = 136, kRsFogColor = 138, kRsFillMode = 139, kRsBackFillMode = 140, kRsTwoSidedLighting = 141, kRsZEnable = 143, kRsStencilEnable = 144, kRsStencilFail = 145, kRsCullMode = 147,
    kRsZBias = 149, kRsLogicOp = 150, kRsMultiSampleAntiAlias = 152, kRsLineWidth = 157,
};

// A texture stage's texture, decoded and uploaded once (and again when its
// texels change; they're compared once a frame, and after a lock).
const Device::CachedTexture* target_texture(rt::Context& c, Device& d, uint32_t tex);
const Device::CachedTexture* depth_texture(rt::Context& c, Device& d, uint32_t tex);
// A palettized (P8) texture reads the stage's palette, which the device
// keeps at +0xF88 (SetPalette is inline: the game stores it there): 256
// A8R8G8B8 entries at most (D3DPalette's size code: 256 >> code), part of
// what the cached texture is made from. Kept per stage with its hash, made
// again only when its bytes differ (1 KB hashed at every draw before).
// A texture's shape by its format and size words, through a small cache of
// the pairs seen last (a draw's textures are nearly always the last draw's).
const gfx::TextureShape& texture_shape_of(const char* fn, uint32_t format, uint32_t size) {
    struct Entry {
        uint32_t format = 0, size = 0;
        bool valid = false;
        gfx::TextureShape shape;
    };
    thread_local std::array<Entry, 32> cache;
    Entry& e = cache[(format * 0x9E3779B1u ^ size * 0x85EBCA6Bu) >> 27];
    if (!e.valid || e.format != format || e.size != size) {
        std::string why;
        gfx::TextureShape shape;
        if (!gfx::texture_shape(format, size, &shape, &why)) unmodelled(fn, why);
        e = {format, size, true, shape};
    }
    return e.shape;
}

// d.textures[key] through a small cache of the keys looked up last: its
// references last until sweep_textures drops any.
Device::CachedTexture& cached_texture(Device& d, uint64_t key) {
    struct Entry {
        uint64_t device = 0, key = 0, dropped = 0;
        Device::CachedTexture* texture = nullptr;
    };
    // (A room draws a few hundred: of 64 places so many were shared that the
    // map's own look-up was a hundredth of the game's thread.)
    thread_local std::array<Entry, 1024> cache;
    Entry& e = cache[Device::place_of(key) & 1023];
    if (e.device != d.serial || e.key != key || e.dropped != d.textures_dropped) e = {d.serial, key, d.textures_dropped, &d.textures[key]};
    return *e.texture;
}

// Textures nothing draws any more, dropped: at each Swap a 64th of the map is
// looked at, and those not drawn for kTextureIdleSwaps (a minute) go whose memory holds
// something else now (drawn again they'd be uploaded again anyway), and those
// decoded through a palette (one for each palette the game gave them). The
// map kept every texture ever drawn, its image and a copy of its texels, so
// each scene loaded over the last one's memory at other addresses added to
// both for as long as the game ran.
constexpr uint32_t kTextureIdleSwaps = 1800, kTextureDropsPerSwap = 16;
void sweep_textures(const uint8_t* guest, Device& d) {
    if (d.textures.empty()) return;
    const size_t buckets = d.textures.bucket_count();
    const uint32_t idle = swaps_for(d, kTextureIdleSwaps);
    std::vector<uint64_t> going;
    for (size_t n = buckets / 64 + 1; n && going.size() < kTextureDropsPerSwap; --n) {
        d.texture_bucket = (d.texture_bucket + 1) % buckets;
        for (auto it = d.textures.cbegin(d.texture_bucket); it != d.textures.cend(d.texture_bucket); ++it) {
            const Device::CachedTexture& e = it->second;
            if (d.swaps - e.used < idle) continue;
            if (e.palettized || sample_bytes(guest + e.data, e.texels.size()) != e.sample) going.push_back(it->first);
        }
    }
    for (const uint64_t key : going) {
        const auto it = d.textures.find(key);
        if (it->second.id) d.renderer->destroy_texture(it->second.id);
        d.pack_held -= it->second.pack_held;
        d.textures.erase(it);
    }
    if (!going.empty()) ++d.textures_dropped;
}

// Replacements given to the GPU between two Swaps, in bytes: past it the rest
// wait a frame, the game's own textures drawn meanwhile. A scene entered
// again has all of its replacements ready at once, and hundreds of megabytes
// copied within its first frame held that frame up.
constexpr size_t kPackBytesPerSwap = size_t{64} << 20;

// The bytes replacements may still take of the GPU's memory, by what the
// driver allows this program and it uses, in MB: an eighth is left for the
// frame's own images. Nothing bounded them before: a hundred pictures of
// 4096x4096 (85 MB each with their levels) went past an 8 GB card, into the
// computer's memory, and with that full the run ended.
uint64_t room_for_replacements(uint32_t used, uint32_t allowed) {
    const uint32_t keep = used + std::clamp(allowed / 8, 128u, 512u);
    return allowed > keep ? uint64_t(allowed - keep) << 20 : 0;
}
// Where the driver doesn't say, a share of the card's memory
// (Renderer::picture_memory), and less once it has refused some.
bool packs_shut(const Device& d) { return d.pack_open && int32_t(d.swaps - d.pack_open) < 0; }
uint64_t replacement_room(Device& d) {
    if (packs_shut(d) || d.again.pictures_wait()) return 0;
    if (!d.pack_looked || d.swaps - *d.pack_looked >= 16) {
        uint32_t used = 0, allowed = 0;
        if (d.renderer->gpu_memory(&used, &allowed)) {
            d.pack_room = room_for_replacements(used, allowed);
        } else {
            uint64_t most = uint64_t(d.renderer->picture_memory()) << 20;
            if (d.pack_most) most = most ? std::min(most, d.pack_most) : d.pack_most;
            d.pack_room = !most ? UINT64_MAX : most > d.pack_held ? most - d.pack_held : 0;
        }
        d.pack_looked = d.swaps;
    }
    return d.pack_room;
}
void hold_replacement(Device& d, Device::CachedTexture& e, uint64_t bytes) { d.pack_held += bytes - std::exchange(e.pack_held, bytes); }

// The bytes of a replacement without its `cut` largest levels.
uint64_t replacement_bytes(const PackImage& p, uint32_t cut) {
    gfx::TextureData t;
    t.width = p.width, t.height = p.height, t.levels = p.levels, t.blocks = p.blocks;
    return p.bytes() - t.level_offset(0, cut);
}

// After replacements that were being drawn had to give way no others come for
// ten seconds, and twice as long each time it happens again soon after: they
// would be read, take the room and give way again.
void rest_replacements(Device& d) {
    if (!packs_shut(d)) {
        const bool again = d.pack_open && d.swaps - d.pack_open < 2 * d.pack_rest;
        d.pack_rest = again ? std::min(d.pack_rest * 2, swaps_for(d, 9000)) : swaps_for(d, 300);
    }
    d.pack_open = std::max(d.swaps + d.pack_rest, 1u);
}

// Replacements let go of on the GPU until `wanted` bytes of them are: those not
// drawn for ten seconds first, the largest and longest unseen before the
// others; then of those being drawn the largest, a size smaller each time
// (from the picture in memory, where it still is; else the game's own is drawn
// until there is room). Unseen: only the first, and none if that isn't enough.
// All: every one. The bytes let go.
enum class GiveWay : uint8_t { Unseen, Smaller, All };
uint64_t give_way(Device& d, uint64_t wanted, GiveWay how) {
    struct One {
        Device::CachedTexture* texture;
        uint64_t bytes, unseen;
        uint32_t cut;
    };
    std::vector<One> unseen, seen;
    uint64_t idle_bytes = 0;
    const uint32_t idle = swaps_for(d, 300);
    for (auto& [key, e] : d.textures) {
        if (!e.pack_held) continue;
        const uint32_t since = d.swaps - e.used;
        if (since >= idle) idle_bytes += e.pack_held;
        (since >= idle ? unseen : seen).push_back({&e, e.pack_held, since, e.pack_cut});
    }
    if (how == GiveWay::Unseen && idle_bytes < wanted) return 0;
    uint64_t freed = 0;
    const uint64_t held = d.pack_held;
    // (Made again when it is next drawn: smaller by `cut` levels, or none, and then once there is room.)
    const auto drop = [&](Device::CachedTexture& e, uint32_t cut) {
        d.renderer->destroy_texture(std::exchange(e.id, 0));
        hold_replacement(d, e, 0);
        e.pack_replaced = false, e.pack_cut = cut, e.pack_needs = cut ? UINT64_MAX : e.pack_least;
    };
    std::ranges::sort(unseen, [](const One& a, const One& b) { return a.bytes * a.unseen > b.bytes * b.unseen; });
    for (const One& o : unseen) {
        if (how != GiveWay::All && freed >= wanted) break;
        freed += o.bytes, drop(*o.texture, 0);
    }
    if (how != GiveWay::Unseen && (how == GiveWay::All || freed < wanted) && !seen.empty()) {
        const auto smaller = [](const One& a, const One& b) { return a.bytes < b.bytes; };
        const auto touched = [&](const One& o) {
            if (d.packs.from_pack(o.texture->pack_name)) d.pack_full = d.packs.generation();  // (to be said)
        };
        std::ranges::make_heap(seen, smaller);
        while (!seen.empty() && (how == GiveWay::All || freed < wanted)) {
            std::ranges::pop_heap(seen, smaller);
            One& o = seen.back();
            if (how == GiveWay::All || o.cut >= o.texture->pack_most_cut) {
                freed += o.bytes, touched(o), drop(*o.texture, 0);
                seen.pop_back();
                continue;
            }
            freed += o.bytes - o.bytes / 4, o.bytes /= 4, ++o.cut;
            std::ranges::push_heap(seen, smaller);
        }
        for (const One& o : seen)
            if (o.cut > o.texture->pack_cut) touched(o), drop(*o.texture, o.cut);
        rest_replacements(d);
        std::fprintf(stderr, "qilin: the graphics card is short of memory (swap %u): of %llu MB of replacement pictures %llu MB are left on it\n", d.swaps,
                     static_cast<unsigned long long>(held >> 20), static_cast<unsigned long long>(d.pack_held >> 20));
    }
    if (freed) ++d.textures_dropped, d.pack_looked.reset();  // (the draws translated with their ids)
    return freed;
}

// All textures made again as they are drawn next.
void textures_anew(Device& d) {
    for (auto& [key, t] : d.textures) {
        hold_replacement(d, t, 0);
        if (t.id) d.renderer->destroy_texture(std::exchange(t.id, 0));
    }
    ++d.textures_dropped, d.pack_looked.reset();
}

// What the renderer turned off, lowered or moved to the computer's memory for
// want of the card's own is tried again (TryAgain): where the driver tells
// what is free, once that holds it and the eighth kept for the frame. What
// replacement pictures hold counts as free, and they give way for it: they
// take all there is within a few frames, and it was never tried again.
void try_left_out(Device& d) {
    note_left_out(d);
    TryAgain& again = d.again;
    if (!again.out() && !again.trying()) return;
    const uint32_t now_x = d.renderer->resolution_scale_x(), now_y = d.renderer->resolution_scale_y();
    const gfx::Picture& p = d.picture;
    again.unwanted((p.smaa ? 0u : gfx::kRefusedSmaa) | (p.fsr ? 0u : gfx::kRefusedFsr1) | (p.fsr3 ? 0u : gfx::kRefusedFsr3) |
                   (p.fsr3 && p.fsr3_fg ? 0u : gfx::kRefusedBetween) | (p.occlusion > 0 || p.glow > 0 ? 0u : gfx::kRefusedEffects) |
                   (d.scale_asked.first > now_x || d.scale_asked.second > now_y || (again.trying() & gfx::kRefusedScale) ? 0u : gfx::kRefusedScale));
    const auto missing = [&](uint32_t bit) -> uint64_t {
        uint32_t used = 0, allowed = 0;
        if (!d.renderer->gpu_memory(&used, &allowed)) return 0;
        const uint64_t game = uint64_t(d.renderer->config().width) * d.renderer->config().height * 4, frame = game * now_x * now_y;
        const uint64_t needs = bit == gfx::kRefusedScale      ? game * std::max(d.scale_asked.first * d.scale_asked.second, now_x * now_y) * 8
                               : bit == gfx::kRefusedTextures ? uint64_t(64) << 20
                               : bit == gfx::kRefusedFsr3 || bit == gfx::kRefusedNear ? frame * 8
                                                                                      : frame * 4;
        const uint64_t all = needs + (uint64_t(used + std::clamp(allowed / 8, 128u, 512u)) << 20), has = uint64_t(allowed) << 20;
        return all > has ? all - has : 0;
    };
    const double now = std::chrono::duration<double>(host::clock::now().time_since_epoch()).count();
    const uint32_t bit = again.due(now, d.swaps, [&](uint32_t b) { return missing(b) <= d.pack_held; });
    if (const uint32_t back = again.take_back() & ~uint32_t{gfx::kRefusedNear}; back) {
        gfx::g_refused &= ~back;  // (still waiting behind another message: it isn't off any more)
        std::fprintf(stderr, "qilin: the graphics card has room again: what was left out is drawn again (%s%s, swap %u)\n",
                     back & gfx::kRefusedScale ? "the render resolution" : back & gfx::kRefusedTextures ? "textures" : "an effect, number ",
                     back & (gfx::kRefusedScale | gfx::kRefusedTextures) ? "" : std::to_string(back).c_str(), d.swaps);
    }
    if (bit && bit != gfx::kRefusedTextures)
        if (const uint64_t bytes = missing(bit); bytes) give_way(d, bytes, GiveWay::Smaller);
    if (bit == gfx::kRefusedScale) d.scale_asked = {0, 0}, d.scale_again = true;
    else if (bit == gfx::kRefusedTextures) textures_anew(d);
    else if (bit) d.renderer->try_refused(bit);
}

// The card's memory running short: replacements give way before an effect is
// turned off or the render resolution lowered, and before the driver moves
// images to the computer's memory because another program took the card's.
// Nothing here but two looks at a flag while there is room.
void keep_room(Device& d) {
    if (std::exchange(d.pack_low, false) && d.pack_held) give_way(d, d.pack_held / 2, GiveWay::Smaller);
    // The computer's own memory: what is only kept to be at hand goes.
    if (const bool main = gfx::g_short_main.exchange(false); host::take_short() || main) {
        d.packs.low_memory(), d.ready_texels.drop();
        // (Not at each Swap for as long as it lasts: a report keeps the last few events.)
        if (!d.short_noted || d.swaps - *d.short_noted >= swaps_for(d, 1800)) d.short_noted = d.swaps, host::note_event("the computer is short of memory");
    }
    try_left_out(d);
    if (gfx::g_short.load(std::memory_order_relaxed)) d.pack_short |= gfx::g_short.exchange(0);
    // (Refused as it was tried again, with pictures there: they don't give way
    // for it once more. It is off as before, and tried later.)
    if (const uint32_t tried = d.pack_short & d.again.trying(); tried) {
        d.again.left_out(tried, std::chrono::duration<double>(host::clock::now().time_since_epoch()).count());
        if (!(d.pack_short &= ~tried)) gfx::g_short_bytes = 0;
    }
    if (d.again.trying()) return;  // (its answer first)
    // Refused by the driver: a quarter of them, then half of what is left, then
    // all, and each time what was refused is tried again; with none left the
    // renderer turns it off and that is said (went_short). Eight frames apart:
    // the ones before have to be through first.
    const bool refused = d.pack_short || gfx::g_short_bytes.load(std::memory_order_relaxed);
    if (refused && (!d.pack_round || d.swaps - d.pack_round_at >= 8)) {
        if (d.swaps - d.pack_round_at > swaps_for(d, 300)) d.pack_round = 0;
        ++d.pack_round, d.pack_round_at = d.swaps;
        const uint64_t bytes = gfx::g_short_bytes.exchange(0), held = d.pack_held;
        const uint32_t what = std::exchange(d.pack_short, 0);
        if (held) {
            give_way(d, std::max(bytes * 2, held / (d.pack_round == 1 ? 4 : 2)), d.pack_round >= 3 ? GiveWay::All : GiveWay::Smaller);
            rest_replacements(d);
            if (uint32_t used = 0, allowed = 0; !d.renderer->gpu_memory(&used, &allowed)) d.pack_most = std::max(d.pack_held, held / 8);
        }
        if (what & ~uint32_t{gfx::kRefusedScale}) d.renderer->try_refused(what & ~uint32_t{gfx::kRefusedScale});
        if (what & gfx::kRefusedScale) d.scale_asked = {0, 0}, d.scale_again = true;
        return;
    }
    if (d.swaps % 32 || (!d.pack_held && !d.pack_left)) return;
    // The driver allows less than before, or the game has come to need more:
    // down to the eighth kept free (room_for_replacements), but not before
    // half of that is gone, so that what has just come doesn't go again.
    if (uint32_t used = 0, allowed = 0; d.pack_held && d.renderer->gpu_memory(&used, &allowed) && used + std::clamp(allowed / 16, 64u, 256u) > allowed) {
        give_way(d, uint64_t(used + std::clamp(allowed / 8, 128u, 512u) - allowed) << 20, GiveWay::Smaller);
        return;
    }
    // One that is drawn waits for room: those not seen for long make it.
    const uint64_t wanted = std::exchange(d.pack_wanted, 0), room = replacement_room(d);
    if (packs_shut(d) || d.again.pictures_wait()) return;
    const bool made = wanted <= room || give_way(d, wanted - room, GiveWay::Unseen);
    if (std::exchange(d.pack_left, false) && !made) d.pack_full = d.packs.generation();
}

const Device::CachedTexture* stage_texture(rt::Context& c, Device& d, const char* fn, uint32_t tex, uint32_t stage) {
    if (const Device::CachedTexture* t = target_texture(c, d, tex)) return t;
    if (const Device::CachedTexture* t = depth_texture(c, d, tex)) return t;
    const uint32_t format = ld(c, tex + 12), size = ld(c, tex + 16), data = ld(c, tex + 4);
    const gfx::TextureShape& shape = texture_shape_of(fn, format, size);
    if (size_t(data) + shape.bytes > c.mem_size) unmodelled(fn, strf("a texture past the end of memory (%08X)", data));
    const uint8_t* palette = nullptr;  // for a palettized texture, the only kind that reads one
    uint64_t palette_hash = 0;
    if (shape.palettized) {
        const uint32_t pal = ld(c, g_device_storage + host::device_offset(0xF88) + 4 * stage);
        if (!pal) unmodelled(fn, strf("a palettized texture on stage %u with no palette", stage));
        const uint32_t entries = 256u >> ((ld(c, pal) >> 30) & 3), pdata = ld(c, pal + 4);
        const size_t bytes = size_t(entries) * 4;
        if (uint64_t(pdata) + bytes > c.mem_size) unmodelled(fn, "a palette outside guest memory");
        Device::StagePalette& cached = d.stage_palettes[stage & 3];
        if (cached.entries != entries || std::memcmp(cached.bytes.data(), c.mem + pdata, bytes) != 0) {
            std::memcpy(cached.bytes.data(), c.mem + pdata, bytes);
            std::memset(cached.bytes.data() + bytes, 0, cached.bytes.size() - bytes);
            cached.entries = entries;
            cached.hash = hash_bytes(cached.bytes.data(), cached.bytes.size()) | 1;
        }
        palette = cached.bytes.data();
        palette_hash = cached.hash;
    }
    constexpr size_t kPaletteBytes = 256 * 4;
    const uint64_t key = (uint64_t(data) << 32 ^ uint64_t(format) * 0x9E3779B1u ^ size) + palette_hash * 31;
    Device::CachedTexture& e = cached_texture(d, key);
    e.used = d.swaps;
    const uint8_t* texels = c.mem + data;
    // Compared again only after a write event over its memory (what the CPU
    // writes, above). Where the tracking can't say, once a frame, and again
    // within it after a lock of its memory: the CPU's new texels are for the
    // draws after the lock (D3D's Lock waits for the GPU), and the
    // renderer's upload lands between them in order.
    const Since since = texture_since(d, data, shape.bytes, e.id ? e.seen : 0);
    const bool pack_room = d.pack_bytes < kPackBytesPerSwap;
    // A replacement drawn stays, its texels the same, while the packs' change
    // doesn't touch it (dumping switched) or until its file has been read
    // again: Reload, or another largest size, showed the game's own textures
    // for as long as the whole pack took to read.
    if (e.id && e.pack_replaced && e.pack_generation != d.packs.generation() && !e.pack_own && !d.packs.own(e.pack_name) && d.packs.has(e.pack_name)) {
        const bool current = e.pack_pictures == d.packs.pictures(e.pack_name);
        if ((current || !pack_room || !d.packs.ready(e.pack_name)) && e.texels.size() == shape.bytes && std::memcmp(e.texels.data(), texels, shape.bytes) == 0) {
            if (!current && !d.packs.ready(e.pack_name)) (void)d.packs.replacement(e.pack_name, shape.levels > 1);  // (asked for)
            e.pack_generation = d.packs.generation();
            if (!current) e.pack_waiting = e.pack_name, e.pack_needs = 0;
            else if (!e.pack_needs) e.pack_waiting.clear();  // (else a smaller one than it could be: it still waits)
            if (d.packs.made_sharper(e.pack_name) && d.packs.want_dump(e.pack_name)) e.pack_undumped = true;  // (saving switched on since)
        }
    }
    // Texture packs: decoded again when the packs have changed since it was
    // last (or it is a replacement and they're off now), its replacement has
    // been read since (or can't be, the last one still drawn), or there's room
    // now to save it (texture_packs.hpp).
    const auto has_room = [&] {
        if (!e.pack_needs || e.pack_needs <= replacement_room(d)) return true;
        d.pack_wanted = std::max(d.pack_wanted, e.pack_needs);
        return false;
    };
    const bool packs_again = e.id && ((e.pack_generation != d.packs.generation() && (d.packs.active() || e.pack_replaced)) ||
                                      (!e.pack_waiting.empty() && pack_room && has_room() && d.packs.ready(e.pack_waiting)) ||
                                      (e.pack_cut && !e.pack_replaced && pack_room) ||  // (its smaller size waits for the next swap's bytes alone)
                                      (e.pack_replaced && !e.pack_waiting.empty() && !e.pack_needs && d.packs.failed(e.pack_waiting)) ||  // (a smaller one that can't grow stays)
                                      (e.pack_own && e.pack_own != d.packs.own_generation()) ||
                                      (e.pack_undumped && (pack_room || !e.pack_replaced) && d.packs.dump_room(size_t(e.width) * e.height * 4)));
    if (!packs_again && since == Since::Same) {
        if (check_tracking() && std::memcmp(e.texels.data(), texels, shape.bytes) != 0) tracking_missed(d, "a texture", data);
        // (As it stands now: its later draws, until the next write event, needn't look at its pages again.)
        e.seen = d.track.gen;
        return &e;
    }
    if (!packs_again && since == Since::EachFrame && e.id && e.checked == d.swaps && e.checked_epoch == d.memory_epoch && e.checked_lock >= d.locked_within(data, shape.bytes)) return &e;
    // Texels still for kSettledSwaps frames get the quick look (above), unless one of the texture's levels was locked since.
    const bool kept = e.id && e.texels.size() == shape.bytes;
    const bool quick = kept && e.checked_epoch == d.memory_epoch && d.swaps - e.changed >= kSettledSwaps && quick_look(d, key) && e.checked_lock >= d.locked_within(data, shape.bytes);
    const bool same = !packs_again && (quick ? sample_bytes(texels, shape.bytes) == e.sample : kept && std::memcmp(e.texels.data(), texels, shape.bytes) == 0);
    if (check_settled() && quick && same && std::memcmp(e.texels.data(), texels, shape.bytes) != 0)
        std::fprintf(stderr, "qilin: a settled texture changed without a lock (the quick look missed it): %08X, %zu bytes, swap %u\n", data, size_t(shape.bytes), d.swaps);
    e.checked_lock = d.vertex_epoch;
    if (!same) {
        e.changed = d.swaps;
        // DXT blocks go to the GPU as they are where it samples BC1-3 (a
        // quarter or an eighth of the memory, and no decoding here), from
        // the copy kept to compare with: a scene's first frame has 6 to 10 MB
        // of them, each in new memory.
        e.texels.assign(texels, texels + shape.bytes, &d.ready_texels);
        gfx::TextureData t = shape.compressed && shape.depth == 1 && d.renderer->takes_blocks()
                                 ? gfx::texture_blocks(shape, e.texels.data(), e.texels.bytes)
                                 : gfx::decode_texture(shape, texels, palette);
        // Texture packs: a 2D texture the hardware addresses by normalised
        // coordinates (not a cube, volume or linear one), by the hash of its
        // texels, header words and palette: drawn as its replacement once
        // that is ready, else dumped (once) if dumping is on.
        const uint64_t waits = std::exchange(e.pack_needs, 0);  // (for room, the picture pack_name)
        const uint32_t cut_to = std::exchange(e.pack_cut, 0);
        const uint64_t had = e.pack_held;  // (its place on the GPU is free for the next)
        hold_replacement(d, e, 0);
        e.pack_generation = d.packs.generation(), e.pack_waiting.clear(), e.pack_replaced = e.pack_undumped = false, e.level_shift = 0, e.pack_own = 0;
        e.sharp_name.clear();
        if (e.id && !packs_again) e.pack_churn = d.swaps - e.pack_changed <= 30 ? e.pack_churn + 1 : 0, e.pack_changed = d.swaps;
        if (d.packs.active() && t.faces == 1 && t.depth == 1 && !t.linear) {
            const std::string name =
                pack_name(t.width, t.height, pack_key(pack_bytes_hash(texels, shape.bytes), format, size, palette ? pack_bytes_hash(palette, kPaletteBytes) : 0));
            if (d.packs.own(name)) e.pack_own = d.packs.own_generation();
            // (Not one that changes as it is shown, a movie or a page being written.)
            if (d.packs.sharpens(name) && !shape.palettized && shape.levels > 1 && !e.pack_churn && sharp_scale(t.width, t.height) > 1) e.sharp_name = name, e.sharp_format = format, e.sharp_size = size;
            // The game's own is saved, also where it is drawn sharper: a file of the pack's is none to save.
            if (e.pack_churn < 3 && d.packs.want_dump(name) && (!d.packs.has(name) || d.packs.made_sharper(name))) {
                const gfx::TextureData im = t.blocks == gfx::Blocks::None ? gfx::TextureData{} : gfx::decode_texture(shape, texels);
                const std::vector<uint8_t>& rgba = t.blocks == gfx::Blocks::None ? t.rgba : im.rgba;
                std::vector<uint32_t> first(size_t(t.width) * t.height);
                std::memcpy(first.data(), rgba.data(), first.size() * 4);
                e.pack_undumped = !d.packs.dump(name, t.width, t.height, std::move(first));
            }
            // One known to have no room on the GPU isn't read to find that out:
            // it waits, smaller meanwhile if it is in memory (give_way).
            const bool no_room = waits && e.pack_name == name && e.pack_pictures == d.packs.pictures(name) && !e.pack_own && waits > replacement_room(d);
            const bool at_hand = no_room && cut_to && d.packs.at_hand(name), smaller = at_hand && pack_room;
            if (no_room && !smaller && (d.packs.has(name) || d.packs.sharpens(name))) {
                e.pack_waiting = name, e.pack_needs = e.pack_least;
                if (at_hand) e.pack_cut = cut_to;  // (too many bytes for this swap: at the next)
            } else if (d.packs.has(name)) {
                // (No room this frame: asked for all the same, so it's read meanwhile.)
                const auto p = pack_room || !d.packs.ready(name) ? d.packs.replacement(name, t.levels > 1) : nullptr;
                // Without room for it on the GPU as many of its largest levels
                // are left out as it takes, while it stays larger than the
                // game's own; without room for that the game's own is drawn, until there is.
                uint32_t cut = 0, most_cut = 0;
                bool fits = true;
                if (p && !e.pack_own) {
                    const uint64_t left = replacement_room(d), room = left > UINT64_MAX - had ? left : left + had;
                    while (t.levels > 1 && most_cut + 1 < p->levels && p->width >> (most_cut + 1) > t.width && p->height >> (most_cut + 1) > t.height) ++most_cut;
                    if (smaller) cut = std::min(cut_to, most_cut);
                    else
                        while (!(fits = replacement_bytes(*p, cut) <= room) && cut < most_cut) ++cut;
                    e.pack_name = name, e.pack_pictures = d.packs.pictures(name), e.pack_most_cut = most_cut, e.pack_least = replacement_bytes(*p, most_cut);
                    if (!fits || cut) d.pack_wanted = std::max(d.pack_wanted, fits ? replacement_bytes(*p, cut - 1) : e.pack_least);
                    if ((!fits || cut) && d.packs.from_pack(name)) {
                        // (Said at once only where nothing could make room for it: keep_room.)
                        if (d.pack_held) d.pack_left = true;
                        else d.pack_full = d.packs.generation();
                    }
                }
                if (!fits) {
                    e.pack_waiting = name, e.pack_needs = e.pack_least;
                } else if (p) {
                    // (Read ahead with its levels, where the original has none: the largest alone.)
                    const uint32_t levels = t.levels > 1 ? p->levels - cut : 1;
                    const uint32_t width = std::max(p->width >> cut, 1u), height = std::max(p->height >> cut, 1u);
                    // (Every level, one after the other, as TextureData lays them out.)
                    if (levels > 1) e.level_shift = int32_t(std::bit_width(std::max(width, height))) - int32_t(std::bit_width(std::max(t.width, t.height)));
                    t = gfx::TextureData{};
                    t.width = width, t.height = height, t.levels = levels;
                    t.blocks = p->blocks;
                    t.replaces = !e.pack_own;
                    // (Its owner's, not a copy: up to 64 MB of them were copied within one frame.)
                    if (p->blocks != gfx::Blocks::None) t.borrowed = p->block_data;
                    else t.borrowed = {reinterpret_cast<const uint8_t*>(p->pixels.data()), p->pixels.size() * 4};
                    if (cut) {
                        // (Until there is room for the next larger size.)
                        t.borrowed = t.borrowed.last(size_t(replacement_bytes(*p, cut)));
                        e.pack_waiting = name, e.pack_needs = replacement_bytes(*p, cut - 1), e.pack_cut = cut;
                    } else if (levels < p->levels) {
                        const size_t across = (p->width + 3) / 4, down = (p->height + 3) / 4;
                        t.borrowed = t.borrowed.first(p->blocks == gfx::Blocks::None ? size_t(p->width) * p->height * 4
                                                                                     : across * down * (p->blocks == gfx::Blocks::Bc1 ? 8 : 16));
                    }
                    t.owner = p;
                    d.pack_bytes += t.borrowed.size();
                    if (d.pack_room != UINT64_MAX) d.pack_room -= std::min<uint64_t>(d.pack_room, t.borrowed.size());  // (the driver counts it once it's made)
                    if (t.replaces) hold_replacement(d, e, t.borrowed.size());
                    e.pack_replaced = true, e.pack_name = name, e.pack_pictures = d.packs.pictures(name);
                } else {
                    e.pack_waiting = name;
                }
            }
        }
        e.sample = sample_bytes(texels, shape.bytes);
        e.data = data, e.palettized = shape.palettized;
        e.dims = t.dims(), e.linear = t.linear, e.width = t.width, e.height = t.height, e.depth = t.depth;
        // Changed texels (a video frame, say) go into the image it has.
        e.id = d.renderer->give_texture(e.id, std::move(t));
    }
    e.checked = d.swaps;
    e.checked_epoch = d.memory_epoch;
    e.seen = seen_now(d, since);
    return &e;
}

gfx::SamplerDesc stage_sampler(rt::Context& c, const char* fn, uint32_t stage, const Device::CachedTexture& t, uint32_t levels) {
    auto ts = [&](uint32_t i) { return ld(c, g_texture_state + 4 * (32 * stage + i)); };
    auto address = [&](uint32_t v) {
        switch (v) {
            case 1: return gfx::Address::Wrap;
            case 2: return gfx::Address::Mirror;
            case 3: case 5: return gfx::Address::Clamp;
            case 4: return gfx::Address::Border;
            default: unmodelled(fn, strf("texture address mode %u", v));
        }
    };
    auto filter = [](uint32_t v) { return v >= 2 ? gfx::Filter::Linear : gfx::Filter::Nearest; };
    gfx::SamplerDesc s;
    s.u = address(ts(0)), s.v = address(ts(1)), s.w = address(ts(2));
    if (t.linear) s.u = s.v = s.w = gfx::Address::Clamp;  // the hardware only clamps linear textures
    s.mag = filter(ts(3)), s.min = filter(ts(4));
    s.mipmaps = ts(5) != 0 && levels > 1;
    s.mip = ts(5) >= 2 ? gfx::Filter::Linear : gfx::Filter::Nearest;
    s.max_level = levels ? levels - 1 : 0;
    // A texture pack's replacement, larger: down to the size the game's own
    // levels end at, not as many levels down from its own size (a 256x256
    // texture of three levels ends at 64x64; its 2048x2048 replacement ended
    // at 512x512 and shimmered in the distance).
    if (t.level_shift) s.max_level = uint32_t(std::clamp(int32_t(s.max_level) + t.level_shift, 0, 15));
    s.min_level = s.mipmaps ? std::min(ts(7), s.max_level) : 0;
    s.lod_bias = std::bit_cast<float>(ts(6));
    s.border = ts(29);
    return s;
}

// The derived state the original computes for the GPU, at draw time: the
// viewport's screen-space scale and offset (0x1710E0, which the vertex
// program reads as c-38 and c-37), from the viewport, the multisample
// scale, the screen-space offset and the depth scale.
//
// The NV2A cuts a vertex's screen position down to sixteenths of a pixel,
// and D3D's bias (17/32: half a pixel for its pixel centres, and half a
// sixteenth so a whole number stays one) counts on it: a picture from 0 to
// 640 covers columns 0 to 639. Taken as it is, 17/32 leaves column 0 and row
// 0 out, their centres being at 16/32. What the cut takes from it goes here.
constexpr float kPositionCut = 1.0f / 32;
void viewport_constants(rt::Context& c, float scale[4], float offset[4]) {
    const uint32_t dev = g_device_storage;
    auto f = [&](uint32_t a) { return std::bit_cast<float>(ld(c, a)); };
    auto i2f = [&](uint32_t a) { return float(ld(c, a)); };  // fild of an unsigned field
    const float sx = f(dev + host::device_offset(0x958)), sy = f(dev + host::device_offset(0x95C)), zscale = f(dev + host::device_offset(0x944));
    float ox = i2f(dev + host::device_offset(0xED0)) * sx + f(dev + host::device_offset(0xEE8)) - kPositionCut;
    float oy = i2f(dev + host::device_offset(0xED4)) * sy + f(dev + host::device_offset(0xEEC)) - kPositionCut;
    if ((ld(c, dev + 8) & 0x8000) && ld(c, g_render_state + 4 * kRsMultiSampleAntiAlias)) ox -= 0.5f, oy -= 0.5f;
    const float hw = i2f(dev + host::device_offset(0xED8)) * sx * 0.5f, hh = i2f(dev + host::device_offset(0xEDC)) * sy * -0.5f;
    const float minz = f(dev + host::device_offset(0xEE0)), maxz = f(dev + host::device_offset(0xEE4));
    scale[0] = hw, scale[1] = hh, scale[2] = (maxz - minz) * zscale, scale[3] = 0;
    offset[0] = hw + ox, offset[1] = -hh + oy, offset[2] = minz * zscale, offset[3] = 0;
}

// ---------------------------------------------------------------- render targets
std::pair<uint32_t, uint32_t> surface_size(const rt::Context& c, uint32_t surf);

// ---------------------------------------------------------------- CPU frames
// The Xbox's frame buffers are memory like any surface's: a title can lock
// one and read or write its pixels. Here the pixels are the renderer's
// images, so a lock (D3D_BlockOnResource) copies the image into guest
// memory, as the CPU would find it, and keeps a hash of it. Before the next
// draw or clear, at Swap, and while the title waits without drawing (the
// idle hook, at most every 16 ms), guest memory that changed is copied back
// into the image, and a changed front buffer is shown again. A frame buffer
// is watched until the Swap after its lock.
uint32_t surface_pitch(const rt::Context& c, uint32_t surf) { return ((ld(c, surf + 16) >> 24) + 1) * 64; }
// A frame buffer the CPU reads or writes: its memory and pitch, checked as
// the other surface paths check theirs (a pitch narrower than a row or rows
// past the end of guest memory stop, named, instead of reaching host memory).
std::pair<uint32_t, uint32_t> cpu_frame_memory(const rt::Context& c, const Device& d, uint32_t index, uint32_t width, uint32_t height) {
    const uint32_t surf = d.frame_buffers[index], data = ld(c, surf + 4), pitch = surface_pitch(c, surf);
    if (pitch < uint64_t(width) * 4 || uint64_t(data) + uint64_t(pitch) * height > c.mem_size)
        unmodelled("the frame buffer", strf("%ux%u at %08X, pitch %u, outside guest memory", width, height, data, pitch));
    return {data, pitch};
}
uint64_t cpu_frame_hash(const rt::Context& c, const Device& d, uint32_t index) {
    const auto [data, pitch] = cpu_frame_memory(c, d, index, d.width, d.height);
    return hash_bytes(c.mem + data, size_t(pitch) * d.height);
}
void cpu_frame_to_guest(rt::Context& c, Device& d, uint32_t index) {
    const gfx::Image im = d.renderer->read_frame_buffer(index);
    const auto [data, pitch] = cpu_frame_memory(c, d, index, im.width, im.height);
    for (uint32_t y = 0; y < im.height; ++y)
        for (uint32_t x = 0; x < im.width; ++x) {
            const uint8_t* p = &im.rgba[(size_t(y) * im.width + x) * 4];
            uint8_t* q = c.mem + data + size_t(y) * pitch + size_t(x) * 4;
            q[0] = p[2], q[1] = p[1], q[2] = p[0], q[3] = p[3];  // B, G, R, A in memory
        }
    track_write(d, data, uint64_t(pitch) * im.height, false, false);
    const uint64_t h = cpu_frame_hash(c, d, index);
    for (auto& f : d.cpu_frames)
        if (f.index == index) return void(f.hash = h);
    d.cpu_frames.push_back({index, h});
}
void flush_cpu_frames(rt::Context& c, Device& d) {
    for (auto& f : d.cpu_frames) {
        const uint64_t h = cpu_frame_hash(c, d, f.index);
        if (h == f.hash) continue;
        f.hash = h;
        const auto [data, pitch] = cpu_frame_memory(c, d, f.index, d.width, d.height);
        gfx::Image im{d.width, d.height, std::vector<uint8_t>(size_t(d.width) * d.height * 4)};
        for (uint32_t y = 0; y < d.height; ++y)
            for (uint32_t x = 0; x < d.width; ++x) {
                const uint8_t* q = c.mem + data + size_t(y) * pitch + size_t(x) * 4;
                uint8_t* p = &im.rgba[(size_t(y) * d.width + x) * 4];
                p[0] = q[2], p[1] = q[1], p[2] = q[0], p[3] = q[3];
            }
        d.renderer->write_frame_buffer(f.index, im);
        if (f.index == d.renderer->front_index()) d.renderer->show_front();
    }
}

// Points the renderer at the device's render target before a draw or clear,
// and returns its size: the back buffer, or a texture's surface (made a
// render target the first time). Drawing into the front buffer and other
// formats stop the runtime.
// A 32-bit texture's texels (A8R8G8B8 or X8R8G8B8, swizzled or linear)
// as an image, and back.
gfx::Image guest_image(const rt::Context& c, uint32_t data, uint32_t w, uint32_t h, bool linear, uint32_t pitch) {
    gfx::Image im;
    im.width = w, im.height = h;
    im.rgba.resize(size_t(w) * h * 4);
    const TexelOffsets at(w, h, linear, pitch);
    uint8_t* o = im.rgba.data();
    for (uint32_t y = 0; y < h; ++y)
        for (uint32_t x = 0; x < w; ++x, o += 4) {
            const uint8_t* p = c.mem + data + at.row[y] + at.column[x];
            o[0] = p[2], o[1] = p[1], o[2] = p[0], o[3] = p[3];
        }
    return im;
}
void image_to_guest(rt::Context& c, uint32_t data, bool linear, uint32_t pitch, const gfx::Image& im) {
    const TexelOffsets at(im.width, im.height, linear, pitch);
    const uint8_t* i = im.rgba.data();
    for (uint32_t y = 0; y < im.height; ++y)
        for (uint32_t x = 0; x < im.width; ++x, i += 4) {
            uint8_t* p = c.mem + data + at.row[y] + at.column[x];
            p[0] = i[2], p[1] = i[1], p[2] = i[0], p[3] = i[3];
        }
}

uint64_t surface_hash(const rt::Context& c, uint32_t data, uint32_t w, uint32_t h, bool linear, uint32_t pitch) {
    const SurfaceMemory layout{w, h, pitch, linear};
    if (!layout.fits(data, c.mem_size)) unmodelled("D3D surface tracking", "a surface layout outside guest memory");
    uint64_t hash = 0x9E3779B97F4A7C15ull;
    layout.rows(c.mem + data, [&](const uint8_t* row, size_t bytes) { hash = hash_bytes(row, bytes, hash); });
    return hash;
}

uint64_t target_guest_hash(const rt::Context& c, uint32_t data, const Device::TargetTexture& t) {
    return surface_hash(c, data, t.texture.width, t.texture.height, t.texture.linear, t.pitch);
}

void read_target_to_guest(rt::Context& c, Device& d, uint32_t data, const Device::TargetTexture& t) {
    const gfx::Image pixels = d.renderer->read_render_target(t.texture.id);
    const SurfaceMemory layout{pixels.width, pixels.height, t.pitch, t.texture.linear};
    if (!layout.fits(data, c.mem_size)) unmodelled("D3D surface readback", "a surface layout outside guest memory");
    image_to_guest(c, data, t.texture.linear, t.pitch, pixels);
    track_changed_pages(d.track, data & 0x0FFFFFFFu, layout.bytes());
    ++d.memory_epoch;
}

// Return a GPU-written target to guest memory before the CPU accesses it.
void hand_back_target(rt::Context& c, Device& d, uint32_t data) {
    auto it = d.targets.find(data);
    if (it == d.targets.end()) return;
    const Device::TargetTexture& t = it->second;
    if (trace_draws(d)) trace_line(strf("handback %u rt=%08X\n", d.swaps, data));
    if (!t.guest_current) read_target_to_guest(c, d, data, t);  // (else the memory has these texels already: no wait for the GPU)
    d.renderer->destroy_texture(t.texture.id);
    d.targets.erase(it);
}

// The image of a texture whose memory is being freed: nothing reads its
// texels any more, so they aren't read back (a wait for the GPU).
void drop_freed_target(Device& d, uint32_t data) {
    // (A depth surface's stayed until its address was a target's again: an
    // image the size of the picture for each address levels had one at.)
    if (auto depth = d.depth_targets.find(data); depth != d.depth_targets.end()) {
        if (trace_draws(d)) trace_line(strf("dropped %u depth=%08X freed\n", d.swaps, data));
        d.renderer->destroy_texture(depth->second.id);
        if (depth->second.packed.id) d.renderer->destroy_texture(depth->second.packed.id);
        d.depth_targets.erase(depth);
    }
    auto it = d.targets.find(data);
    if (it == d.targets.end()) return;
    if (trace_draws(d)) trace_line(strf("dropped %u rt=%08X freed\n", d.swaps, data));
    d.renderer->destroy_texture(it->second.texture.id);
    d.targets.erase(it);
}

// The scale of a silhouette's image, or 0 for any other target, drawn at the
// render resolution's. The silhouettes (0xFE5A0's 256x256 texture, 0x116530's
// 64x64 one for each dying imp) are the only square, swizzled A8R8G8B8
// textures the game draws into, and it draws them with no depth buffer. They
// are drawn at the setting's scale, or the render resolution's down, and the
// same across: on a wide picture its scale across is more (7 to 4 at 64:27),
// which is for the screen's wider pixels and only stretched a silhouette's.
uint32_t silhouette_scale(const Device& d, uint32_t w, uint32_t h, uint32_t fmt, uint32_t depth) {
    if (depth || fmt != kFmtA8R8G8B8 || w != h || (w != 256 && w != 64)) return 0;
    const platform::Settings* s = d.config.settings;
    return s && s->shadow_resolution ? std::min(s->shadow_resolution, 8u) : d.renderer->resolution_scale_y();
}

// The renderer's image for a texture's texels at `data` that the GPU draws
// or copies into (by the guest address of its texels), made the first
// time, and starting from (or taking again) what the guest's memory holds
// when the CPU has written it since: on the Xbox the GPU writes over the
// texture's memory. `overwritten`: a clear of all of it comes next, so what
// it held is neither uploaded nor read back.
Device::TargetTexture& texture_target(rt::Context& c, Device& d, uint32_t data, uint32_t w, uint32_t h, uint32_t fmt, uint32_t pitch,
                                      uint32_t scale, bool overwritten) {
    Device::TargetTexture& t = d.targets[data];
    const bool linear = fmt == kFmtLinA8R8G8B8 || fmt == kFmtLinX8R8G8B8;
    const bool recreate = !t.texture.id || t.texture.width != w || t.texture.height != h || t.format != fmt || (linear && t.pitch != pitch);
    if (recreate && t.texture.id) {
        const SurfaceMemory was{t.texture.width, t.texture.height, t.pitch, t.texture.linear};
        const bool covered = overwritten && was.bytes() <= SurfaceMemory{w, h, pitch, linear}.bytes();
        if (!covered && !t.guest_current && target_guest_hash(c, data, t) == t.guest) read_target_to_guest(c, d, data, t);
        d.renderer->destroy_texture(t.texture.id);
    }
    // Compared once a frame, or not even that while no write event has come
    // over its memory since (the tracking, as for textures).
    const Since since = texture_since(d, data, SurfaceMemory{w, h, pitch, linear}.bytes(), recreate ? 0 : t.seen);
    const bool compare = recreate || (since != Since::Same && (t.checked_epoch != d.memory_epoch || t.checked_swap != d.swaps));
    if (!compare && since == Since::Same && (t.checked_swap != d.swaps || t.checked_epoch != d.memory_epoch) && check_tracking() && surface_hash(c, data, w, h, linear, pitch) != t.guest)
        tracking_missed(d, "a drawn texture", data);
    const uint64_t guest = compare ? surface_hash(c, data, w, h, linear, pitch) : t.guest;
    if (recreate) {
        // Its memory was a depth surface: that's over (as apply_target, the other way round).
        if (auto old = d.depth_targets.find(data); old != d.depth_targets.end()) {
            if (trace_draws(d)) trace_line(strf("dropped %u depth=%08X now colour\n", d.swaps, data));
            d.renderer->destroy_texture(old->second.id);
            if (old->second.packed.id) d.renderer->destroy_texture(old->second.packed.id);
            d.depth_targets.erase(old);
        }
        t.texture = {};
        t.texture.id = d.renderer->create_render_target(w, h, scale);
        t.scale = scale;
        t.texture.width = w, t.texture.height = h, t.texture.dims = 2;
        t.texture.linear = linear;
        t.format = fmt;
        t.pitch = pitch;
        t.guest = ~guest;  // so its image starts as the memory's texels (below)
    } else if (t.scale != scale) {  // the settings or the render resolution changed
        d.renderer->set_target_scale(t.texture.id, scale);
        t.scale = scale;
        if (trace_draws(d)) trace_line(strf("scaled %u rt=%08X %ux%u scale=%u\n", d.swaps, data, w, h, scale));
    }
    // The texels the image starts from, or that the CPU wrote since the GPU
    // last drew: on the Xbox the GPU draws over the texture's memory.
    if (t.guest != guest && !overwritten) {
        if (trace_draws(d)) trace_line(strf("upload %u rt=%08X id=%u\n", d.swaps, data, t.texture.id));
        d.renderer->write_render_target(t.texture.id, guest_image(c, data, w, h, linear, pitch));
        t.guest_current = true, t.texture.empty_edges = false;
    }
    t.guest = guest;
    if (compare || since == Since::Same) t.seen = seen_now(d, since);
    t.checked_swap = d.swaps, t.checked_epoch = d.memory_epoch;
    return t;
}

uint32_t resolve_depth(rt::Context& c, Device& d, const char* fn, uint32_t depth, uint32_t w, uint32_t h) {
    uint32_t depth_id = 0;
    if (depth) {
        const auto [dw, dh] = surface_size(c, depth);
        const uint32_t dfmt = (ld(c, depth + 12) >> 8) & 0xFF;
        if (dw < w || dh < h || (dfmt != kFmtD24S8 && dfmt != kFmtLinD24S8))
            unmodelled(fn, strf("a depth buffer (%08X, %ux%u, format %#x) with a texture as the render target (%ux%u)", depth, dw, dh,
                                dfmt, w, h));
        if (depth == d.depth) {
            depth_id = gfx::Renderer::kDeviceDepth;
        } else {
            const uint32_t ddata = ld(c, depth + 4);
            // Its memory was a texture the GPU drew into, or a frame copied
            // into one: that image isn't what it holds any more (the game
            // reuses memory a page turn's copy had for a depth surface).
            if (auto old = d.targets.find(ddata); old != d.targets.end()) {
                if (trace_draws(d)) trace_line(strf("dropped %u rt=%08X now depth\n", d.swaps, ddata));
                d.renderer->destroy_texture(old->second.texture.id);
                d.targets.erase(old);
            }
            Device::DepthTarget& dt = d.depth_targets[ddata];
            if (!dt.id || dt.width != dw || dt.height != dh) {
                if (dt.id) d.renderer->destroy_texture(dt.id);
                if (dt.packed.id) d.renderer->destroy_texture(dt.packed.id);
                dt = {};
                dt.id = d.renderer->create_depth_target(dw, dh), dt.width = dw, dt.height = dh;
                dt.checked_swap = ~0u;
            }
            // Its memory hashed as it's laid out: a linear one's rows at its pitch.
            const bool linear_depth = dfmt == kFmtLinD24S8;
            const uint32_t depth_pitch = linear_depth ? ((ld(c, depth + 16) >> 24) + 1) * 64 : dw * 4;
            if (dt.linear != linear_depth || dt.pitch != depth_pitch) dt.checked_swap = ~0u, dt.seen = 0;
            dt.linear = linear_depth;
            dt.pitch = depth_pitch;
            ++dt.drawn;
            // Once a frame, or not even that while no write event has come
            // over its memory (the tracking, as for texture_target).
            const SurfaceMemory memory{dw, dh, dt.pitch, dt.linear};
            const Since since = texture_since(d, ddata, memory.bytes(), dt.seen);
            if (since != Since::Same && (dt.checked_epoch != d.memory_epoch || dt.checked_swap != d.swaps)) {
                if (memory.fits(ddata, c.mem_size)) dt.guest = surface_hash(c, ddata, dw, dh, dt.linear, dt.pitch);
                dt.checked_epoch = d.memory_epoch, dt.seen = seen_now(d, since);
            } else if ((dt.checked_swap != d.swaps || dt.checked_epoch != d.memory_epoch) && check_tracking() && surface_hash(c, ddata, dw, dh, dt.linear, dt.pitch) != dt.guest) {
                tracking_missed(d, "a depth surface", ddata);
            }
            if (since == Since::Same) dt.seen = d.track.gen;
            dt.checked_swap = d.swaps;
            depth_id = dt.id;
        }
    }
    return depth_id;
}

std::pair<uint32_t, uint32_t> apply_target(rt::Context& c, Device& d, const char* fn, bool overwritten) {
    if (!d.cpu_frames.empty()) flush_cpu_frames(c, d);
    const uint32_t target = ld(c, g_device_storage + host::device_offset(kDevRenderTarget)), depth = ld(c, g_device_storage + host::device_offset(kDevDepth));
    if (target == d.frame_buffers[d.renderer->back_index()]) {
        d.renderer->set_render_target(0, resolve_depth(c, d, fn, depth, d.width, d.height));
        d.target_scale = 0;
        return {d.width, d.height};
    }
    for (uint32_t fb : d.frame_buffers)
        if (fb == target) unmodelled(fn, "drawing into the front buffer");
    const uint32_t format = ld(c, target + 12), fmt = (format >> 8) & 0xFF;
    if (fmt != kFmtA8R8G8B8 && fmt != kFmtX8R8G8B8 && fmt != kFmtLinA8R8G8B8 && fmt != kFmtLinX8R8G8B8)
        unmodelled(fn, strf("rendering into a surface of format %#x", fmt));
    const auto [w, h] = surface_size(c, target);
    // The depth buffer with it, at least its size (as D3D requires): the
    // device's is the renderer's own; another D24S8 surface gets a depth
    // target of its own, made the first time, by the guest address of its
    // data. What a depth surface holds isn't in guest memory: a title that
    // reads or writes one with the CPU isn't modelled.
    const uint32_t depth_id = resolve_depth(c, d, fn, depth, w, h);
    const uint32_t data = ld(c, target + 4);
    if (size_t(data) + size_t(w) * h * 4 > c.mem_size) unmodelled(fn, strf("a render target past the end of memory (%08X)", data));
    const bool linear = fmt == kFmtLinA8R8G8B8 || fmt == kFmtLinX8R8G8B8;
    const uint32_t pitch = linear ? ((ld(c, target + 16) >> 24) + 1) * 64 : w * 4;
    Device::TargetTexture& t = texture_target(c, d, data, w, h, fmt, pitch, silhouette_scale(d, w, h, fmt, depth), overwritten);
    d.renderer->set_render_target(t.texture.id, depth_id);
    d.target_scale = t.scale;
    return {w, h};
}

// A depth surface read as a 32-bit colour texture, or null. The renderer
// keeps a texture target's depth surface on the GPU (apply_target), not in
// guest memory; a draw that samples that memory as A8R8G8B8 (the game reads
// the depth of the scenes it renders into textures this way, through
// DOT_ZW, to write it into the depth and stencil buffer) gets the depth
// and stencil packed as the console's memory holds them, made again after
// the surface is drawn into. Memory the CPU wrote since (the surface freed
// and the memory reused) ends it.
const Device::CachedTexture* depth_texture(rt::Context& c, Device& d, uint32_t tex) {
    const uint32_t data = ld(c, tex + 4);
    auto it = d.depth_targets.find(data);
    if (it == d.depth_targets.end()) return nullptr;
    Device::DepthTarget& dt = it->second;
    const uint32_t format = ld(c, tex + 12), fmt = (format >> 8) & 0xFF;
    const bool linear = fmt == kFmtLinA8R8G8B8 || fmt == kFmtLinX8R8G8B8;
    if (!(linear || fmt == kFmtA8R8G8B8 || fmt == kFmtX8R8G8B8) || linear != dt.linear || ((format >> 16) & 0xF) > 1) return nullptr;
    const auto [w, h] = surface_size(c, tex);
    if (w > dt.width || h > dt.height) return nullptr;
    const SurfaceMemory memory{dt.width, dt.height, dt.pitch, dt.linear};
    const Since since = texture_since(d, data, memory.bytes(), dt.seen);
    if (since != Since::Same && (dt.checked_epoch != d.memory_epoch || dt.checked_swap != d.swaps)) {
        const bool cpu_wrote = !memory.fits(data, c.mem_size) ||
                               surface_hash(c, data, dt.width, dt.height, dt.linear, dt.pitch) != dt.guest;
        if (cpu_wrote) {  // the memory holds something else now
            if (trace_draws(d)) trace_line(strf("dropped %u depth=%08X\n", d.swaps, data));
            d.renderer->destroy_texture(dt.id);
            if (dt.packed.id) d.renderer->destroy_texture(dt.packed.id);
            d.depth_targets.erase(it);
            return nullptr;
        }
        dt.checked_swap = d.swaps, dt.checked_epoch = d.memory_epoch, dt.seen = seen_now(d, since);
    }
    if (!dt.packed.id || dt.packed.width != w || dt.packed.height != h) {
        if (dt.packed.id) d.renderer->destroy_texture(dt.packed.id);
        dt.packed = {};
        dt.packed.id = d.renderer->create_render_target(w, h);
        dt.packed.width = w, dt.packed.height = h, dt.packed.dims = 2;
        dt.packed_drawn = ~0ull;
    }
    dt.packed.linear = linear;
    if (dt.packed_drawn != dt.drawn) {
        if (!d.renderer->pack_depth(dt.id, dt.packed.id)) return nullptr;  // the device can't sample depth: the memory, as before
        if (trace_draws(d)) trace_line(strf("packed %u depth=%08X %ux%u\n", d.swaps, data, w, h));
        dt.packed_drawn = dt.drawn;
    }
    return &dt.packed;
}

// The renderer's image for a texture whose texels were last drawn by the
// GPU, or null (the guest memory is the texture).
const Device::CachedTexture* target_texture(rt::Context& c, Device& d, uint32_t tex) {
    const uint32_t data = ld(c, tex + 4);
    auto it = d.targets.find(data);
    if (it == d.targets.end()) return nullptr;
    Device::TargetTexture& t = it->second;
    const uint32_t format = ld(c, tex + 12), fmt = (format >> 8) & 0xFF;
    const auto [w, h] = surface_size(c, tex);
    const uint32_t pitch = ((ld(c, tex + 16) >> 24) + 1) * 64;
    const bool same_shape = fmt == t.format && w == t.texture.width && h == t.texture.height &&
                            (!t.texture.linear || pitch == t.pitch) && ((format >> 16) & 0xF) <= 1;
    const Since since = texture_since(d, data, SurfaceMemory{t.texture.width, t.texture.height, t.pitch, t.texture.linear}.bytes(), t.seen);
    const bool compare = !same_shape || (since != Since::Same && (t.checked_epoch != d.memory_epoch || t.checked_swap != d.swaps));
    if (!compare && since == Since::Same && (t.checked_swap != d.swaps || t.checked_epoch != d.memory_epoch) && check_tracking() && target_guest_hash(c, data, t) != t.guest)
        tracking_missed(d, "a drawn texture", data);
    if (compare && target_guest_hash(c, data, t) != t.guest) {
        if (trace_draws(d)) trace_line(strf("dropped %u rt=%08X after guest write\n", d.swaps, data));
        d.renderer->destroy_texture(t.texture.id);
        d.targets.erase(it);
        return nullptr;
    }
    if (!same_shape && !t.guest_current) {
        // Decode the alias through guest memory while keeping the attachment bound.
        read_target_to_guest(c, d, data, t);
        t.guest = target_guest_hash(c, data, t);
        t.guest_current = true;
    }
    if (compare) t.seen = same_shape ? seen_now(d, since) : 0;  // (read back above: written since)
    else if (since == Since::Same) t.seen = d.track.gen;
    t.checked_swap = d.swaps, t.checked_epoch = d.memory_epoch;
    return same_shape ? &t.texture : nullptr;
}

// ---------------------------------------------------------------- the fixed-function vertex pipeline
// The NV2A's fixed-function transform, for what the game uses of it, as an
// NV2A vertex program the renderer translates like any other: the position
// through the composite of the world, view and projection transforms (in
// c0-c3 here, columns of World × View × Projection), then to screen space
// as D3D does for programs (c-38, c-37), and the colours and texture
// coordinates passed through. Lighting, vertex blending, fog, texture
// coordinate generation and texture transforms stop the runtime until
// they're modelled. Pre-transformed (XYZRHW) vertices take the original's
// own passthrough program instead (passthrough_constants).
constexpr uint32_t kDevTransforms = 0xC50;          // the device's matrices, 64 bytes each
constexpr uint32_t kRsFogEnable = 92, kRsFogTableMode = 93, kRsFogStart = 94, kRsFogEnd = 95, kRsFogDensity = 96, kRsRangeFogEnable = 97,
                   kRsLighting = 102, kRsVertexBlend = 137;
// The point states (D3DRS_POINTSIZE on, from state 116): size, minimum,
// sprites, scaling, the attenuation's A, B and C, maximum.
constexpr uint32_t kRsPointSize = 116, kRsPointSizeMin = 117, kRsPointSpriteEnable = 118, kRsPointScaleEnable = 119,
                   kRsPointScaleA = 120, kRsPointScaleB = 121, kRsPointScaleC = 122, kRsPointSizeMax = 123;
constexpr uint32_t kTsTextureTransformFlags = 21, kTsTexCoordIndex = 28;
// The bump-environment states, in the order D3D pushes them to the GPU's
// matrix (method 0x1B28 on: entry k from state 22 + k), then the luminance
// scale and offset (0x1B38, 0x1B3C).
constexpr uint32_t kTsBumpEnvMat00 = 22, kTsBumpEnvLScale = 26, kTsBumpEnvLOffset = 27;
constexpr uint32_t kTsView = 0, kTsProjection = 1, kTsWorld = 6;

struct FixedFunction {
    gfx::vsh::Program program;
    uint64_t key = 0;
};

// `mask_bits`: the vertex inputs' part of the shader key. Where the device
// has a program of the key made already, only the key is returned: the
// program was built afresh for every draw and thrown away (7% of the game
// thread in SimpsonsRoadRage--QilinRecomp's race, which this is from).
FixedFunction fixed_function_program(rt::Context& c, const Device& dv, const char* fn, bool points, uint64_t mask_bits) {
    using namespace gfx::vsh;
    const uint32_t fvf = ld(c, g_device_storage + host::device_offset(kDevVertexShader) + 4);
    auto rs = [&](uint32_t i) { return ld(c, g_render_state + 4 * i); };
    auto ts = [&](uint32_t stage, uint32_t i) { return ld(c, g_texture_state + 4 * (32 * stage + i)); };
    const uint32_t position = fvf & 0xE, texcount = (fvf >> 8) & 0xF;
    if (fvf & 1u) unmodelled(fn, strf("FVF %#x: a vertex shader handle where an FVF was expected", fvf));
    if (position != 0x2) unmodelled(fn, strf("the fixed-function pipeline with FVF %#x (positions other than D3DFVF_XYZ)", fvf));
    if (fvf & ~0xFFFF0FE2u) unmodelled(fn, strf("FVF %#x", fvf));
    if (rs(kRsLighting)) unmodelled(fn, "fixed-function lighting (D3DRS_LIGHTING)");
    if (rs(kRsVertexBlend)) unmodelled(fn, "vertex blending (D3DRS_VERTEXBLEND)");
    for (uint32_t n = 0; n < texcount; ++n) {
        if (ts(n, kTsTexCoordIndex) != n) unmodelled(fn, strf("stage %u's texture coordinates from set %#x", n, ts(n, kTsTexCoordIndex)));
        if (ts(n, kTsTextureTransformFlags)) unmodelled(fn, strf("a texture transform on stage %u", n));
        if (((fvf >> (16 + 2 * n)) & 3) == 3) unmodelled(fn, strf("FVF %#x: one-component texture coordinates", fvf));
    }

    // The fog coordinate, as the original sets the fog unit's source: the
    // specular alpha without a table mode, else eye-space z (planar), or the
    // distance to the eye with D3DRS_RANGEFOGENABLE (radial); the model-view
    // transform's columns in c4-c7 (fixed_function_constants).
    const uint32_t fog_gen = rs(kRsFogEnable) ? (rs(kRsFogTableMode) == 0 ? 0u : rs(kRsRangeFogEnable) ? 1u : 2u) : 3u;

    FixedFunction f;
    const bool point_scale = points && rs(kRsPointScaleEnable);
    f.key = fixed_function_key(fvf, fog_gen, points, point_scale);
    if (const auto it = dv.shaders.find(f.key ^ mask_bits); it != dv.shaders.end() && !it->second.empty()) return f;
    f.program = fixed_function_code(f.key);
    return f;
}

// The original's passthrough programs (translate_state): each one's key, less
// the vertex inputs' part, and its words, a header before them.
constexpr uint32_t kPassthroughPrograms[] = {0x17FC28, 0x17FB78, 0x17FAB8};
constexpr uint64_t passthrough_key(uint32_t start) { return 0xF2F0000000000000ull ^ uint64_t(start); }
std::vector<uint32_t> passthrough_words(const rt::Context& c, uint32_t start) {
    const uint32_t dwords = start == 0x17FB78u ? 0x2Cu : 0x30u, program = host::layout_address(start);
    std::vector<uint32_t> words{0x2078u | (dwords / 4) << 16};
    for (uint32_t i = 0; i < dwords; ++i) words.push_back(ld(c, program + 4 * i));
    return words;
}

// The pipelines this game is known to draw with (ready_pipelines.hpp), looked
// for on a thread of their own from the device's making on.
void make_pipelines_ready(const rt::Context& c, Device& d) {
    const platform::Settings* const set = d.config.settings;
    const uint32_t softness = set ? std::min(set->shadow_softness, 100u) : 0, strength = set ? std::min(set->shadow_strength, 100u) : 100;
    host::ready::start([renderer = d.renderer.get(), softness, strength](std::vector<gfx::PipelineRecipe> found) {
        renderer->make_ahead(host::ready::with_shadow_look(std::move(found), softness, strength));
    });
    for (const uint32_t start : kPassthroughPrograms) host::ready::note_passthrough(passthrough_key(start), passthrough_words(c, start));
}

// At each Swap until the game has assembled its own pixel shaders, all in one
// go (0x63FB0): a table of 20, each entry's shader 12 bytes into it. The
// vertex shaders come by themselves (create_vertex_shader).
void note_assembled_shaders(const rt::Context& c, Device& d) {
    if (!host::ready::waiting()) return;
    constexpr uint32_t kTable = 0x425DE0, kEntries = 20, kEntryBytes = 16;
    if (host::g_japan_layout) return host::ready::made_all();  // (its table's place isn't known: these are made as they're drawn with)
    bool any = false;
    for (uint32_t i = 0; i < kEntries; ++i) {
        const uint32_t shader = ld(c, host::layout_address(kTable + kEntryBytes * i + 12));
        if (!shader || uint64_t(shader) + 12 > c.mem_size) continue;
        const uint32_t def = ld(c, shader + 8);
        uint32_t words[host::ready::kDefWords];
        if (uint64_t(def) + sizeof words > c.mem_size) continue;
        std::memcpy(words, c.mem + def, sizeof words);
        host::ready::note_definition(words);
        any = true;
    }
    if (any || d.swaps > 1800) host::ready::made_all();
}

// The constants the original loads with its passthrough program (0x173900),
// into the GPU's c-96 and c-95, where they stay as they do on the hardware:
// the multisample scale, the depth scale and the w scale (the depth scale
// times the device's 0x940 for w-buffering, else 1); the screen-space
// offset, less half a pixel where the device's flag 0x8000 and render state
// 152 ask for it.
void passthrough_constants(rt::Context& c, Device& d) {
    const uint32_t dev = g_device_storage;
    auto f = [&](uint32_t a) { return std::bit_cast<float>(ld(c, a)); };
    const float wscale = ld(c, g_render_state + 4 * kRsZEnable) == 2 ? f(dev + host::device_offset(0x944)) * f(dev + host::device_offset(0x940)) : 1.0f;
    const float half = (ld(c, dev + 8) & 0x8000) && ld(c, g_render_state + 4 * 152) ? 0.5f : 0.0f;
    const float c96[4] = {f(dev + host::device_offset(0x958)), f(dev + host::device_offset(0x95C)), f(dev + host::device_offset(0x944)), wscale};
    const float cut = half + kPositionCut;  // (as viewport_constants)
    const float c95[4] = {f(dev + host::device_offset(0xEE8)) - cut, f(dev + host::device_offset(0xEEC)) - cut, 0.0f, 0.0f};
    d.load_constants(0, c96, 4);
    d.load_constants(4, c95, 4);
}

// The composite the fixed-function program reads in c0-c3: the columns of
// World × View × Projection (D3D's row vectors: clip = v · W · V · P).
void composite_constants(const rt::Context& c, float* out) {
    auto matrix = [&](uint32_t state, float m[4][4]) {
        for (int k = 0; k < 16; ++k) m[k / 4][k % 4] = std::bit_cast<float>(ld(c, g_device_storage + host::device_offset(kDevTransforms) + 64 * state + 4 * k));
    };
    float w[4][4], v[4][4], p[4][4], wv[4][4] = {}, wvp[4][4] = {};
    matrix(kTsWorld, w), matrix(kTsView, v), matrix(kTsProjection, p);
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j)
            for (int k = 0; k < 4; ++k) wv[i][j] += w[i][k] * v[k][j];
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j)
            for (int k = 0; k < 4; ++k) wvp[i][j] += wv[i][k] * p[k][j];
    for (int col = 0; col < 4; ++col)
        for (int row = 0; row < 4; ++row) out[col * 4 + row] = wvp[row][col], out[16 + col * 4 + row] = wv[row][col];
}

// The fog unit, as the original's flush (0x178AC0) sets it from the render
// states: the mode (0 when fog is off) and the two parameters, linear with
// (1, 1) on the vertices' own fog value without a table mode; linear from
// D3DRS_FOGSTART and FOGEND (1 / (end − start), 8192 when they're equal);
// exp and exp2 from D3DRS_FOGDENSITY times the constants in the image.
struct FogUnit {
    uint32_t mode = 0;
    float p0 = 0, p1 = 0;
};
FogUnit fog_unit(const rt::Context& c) {
    auto rs = [&](uint32_t i) { return ld(c, g_render_state + 4 * i); };
    auto rf = [&](uint32_t i) { return std::bit_cast<float>(rs(i)); };
    auto img = [&](uint32_t a) { return std::bit_cast<float>(ld(c, a)); };
    if (!rs(kRsFogEnable)) return {};
    switch (rs(kRsFogTableMode)) {
        case 0: return {0x2601, 1.0f, 1.0f};
        case 3: {
            const float start = rf(kRsFogStart), end = rf(kRsFogEnd);
            const float scale = start == end ? img(host::layout_address(0x180144)) : 1.0f / (end - start);
            return {0x2601, end * scale + 1.0f, -scale};
        }
        case 1: return {0x800, 1.5f, rf(kRsFogDensity) * img(host::layout_address(0x203734))};
        default: return {0x801, 1.5f, rf(kRsFogDensity) * img(host::layout_address(0x203730))};
    }
}

// ---------------------------------------------------------------- the fixed-function pixel pipeline
// D3D's texture-stage operations, as register-combiner settings: a general
// combiner stage for each texture stage up to the first one disabled,
// "current" in r0 (the diffuse colour at stage 0), "temp" in r1, the
// texture factor in each stage's C0; the final combiner passes r0 through.
// Operations and arguments beyond these stop the runtime until they're
// modelled. (The original does this conversion in its state flush.)
constexpr uint32_t kRsSpecularEnable = 103, kRsTextureFactor = 148;
constexpr uint32_t kTsColorOp = 12, kTsAlphaOp = 16, kTsResultArg = 20;
constexpr uint32_t kOne = 0x20;  // the zero register, inverted: 1

// The final combiner the original's fog flush (0x178AC0) sets when the
// texture stages run without a pixel shader, and when a pixel shader has no
// final combiner of its own (its +0x784 flag 0): with fog, rgb = fog.a × r0
// + (1 − fog.a) × fog colour; without, r0; r0 + the specular colour
// (V1R0_SUM) in place of r0 with D3DRS_SPECULARENABLE; alpha r0's, the sum
// clamped.
void default_final_combiner(const rt::Context& c, gfx::nv2a::CombinerSetup& cs) {
    auto rs = [&](uint32_t i) { return ld(c, g_render_state + 4 * i); };
    const bool specular = rs(kRsSpecularEnable) != 0;
    cs.final_abcd = rs(kRsFogEnable) ? 0x130C0300u | (specular ? 0x20000u : 0u) : (specular ? 0x0Eu : 0x0Cu);
    cs.final_efgh = 0x1C80u;
}

void fixed_function_combiners(rt::Context& c, const char* fn, gfx::nv2a::CombinerSetup& cs, std::vector<float>& fsu) {
    auto rs = [&](uint32_t i) { return ld(c, g_render_state + 4 * i); };
    auto ts = [&](uint32_t stage, uint32_t i) { return ld(c, g_texture_state + 4 * (32 * stage + i)); };
    cs = {};
    uint32_t stages = 0, modes = 0;
    for (uint32_t stage = 0; stage < 4; ++stage) {
        if (ts(stage, kTsColorOp) == 1) break;  // D3DTOP_DISABLE: this stage and all after it
        const uint32_t tex = ld(c, g_device_storage + host::device_offset(0xF78) + 4 * stage);
        bool missing = false;  // an argument is the stage's texture, and it has none
        // An argument as a combiner input: the register, alpha replicated
        // (D3DTA_ALPHAREPLICATE, or the alpha portion), complemented.
        auto arg = [&](uint32_t a, bool alpha) -> uint32_t {
            uint32_t reg = 0;
            switch (a & 0xF) {
                case 0: reg = 4; break;                    // D3DTA_DIFFUSE
                case 1: reg = stage ? 12 : 4; break;      // D3DTA_CURRENT: the diffuse colour at stage 0
                case 2:  // D3DTA_TEXTURE (with none set: below)
                    reg = 8 + stage;
                    missing |= !tex;
                    break;
                case 3: reg = 1; break;                    // D3DTA_TFACTOR: C0
                case 4: reg = 5; break;                    // D3DTA_SPECULAR
                case 5: reg = 13; break;                   // D3DTA_TEMP: r1
                default: unmodelled(fn, strf("texture-stage argument %#x", a));
            }
            if (a & ~0x3Fu) unmodelled(fn, strf("texture-stage argument %#x", a));
            return reg | ((alpha || (a & 0x20)) ? 0x10u : 0u) | ((a & 0x10) ? 0x20u : 0u);
        };
        auto operation = [&](bool alpha, uint32_t& inputs, uint32_t& outputs) {
            missing = false;
            const uint32_t base = alpha ? kTsAlphaOp : kTsColorOp;
            uint32_t op = ts(stage, base);
            const uint32_t a1 = ts(stage, base + 2), a2 = ts(stage, base + 3);
            if (alpha && op == 1) op = 2, inputs = 0;  // alpha disabled with colour on: current's alpha
            // D3DTA_TEMP is r1, else current (r0), an unset (zero) result
            // argument included, as the XDK's flush selects them.
            const uint32_t result_arg = ts(stage, kTsResultArg);
            const uint32_t result = result_arg == 5 ? 13u : 12u;
            if (result_arg != 0 && result_arg != 1 && result_arg != 5)
                unmodelled(fn, strf("stage %u's result argument %#x", stage, result_arg));
            auto ab = [&](uint32_t a, uint32_t b) { return a << 24 | b << 16; };
            switch (op) {
                case 2: inputs = ab(alpha && ts(stage, base) == 1 ? (stage ? 0x1Cu : 0x14u) : arg(a1, alpha), kOne); outputs = result << 4; break;  // SELECTARG1
                case 3: inputs = ab(arg(a2, alpha), kOne); outputs = result << 4; break;                      // SELECTARG2
                case 4: inputs = ab(arg(a1, alpha), arg(a2, alpha)); outputs = result << 4; break;           // MODULATE
                case 5: inputs = ab(arg(a1, alpha), arg(a2, alpha)); outputs = result << 4 | 2u << 15; break; // MODULATE2X
                case 6: inputs = ab(arg(a1, alpha), arg(a2, alpha)); outputs = result << 4 | 4u << 15; break; // MODULATE4X
                case 7: inputs = ab(arg(a1, alpha), kOne) | arg(a2, alpha) << 8 | kOne; outputs = result << 8; break;  // ADD
                default: unmodelled(fn, strf("stage %u's %s operation %u", stage, alpha ? "alpha" : "colour", op));
            }
            // A stage that reads a texture it hasn't got passes the current
            // colour (the diffuse at stage 0) through, its operation's
            // output kept, as the XDK's flush makes it (such an argument's
            // register becomes -1 there, and the inputs current × 1). The
            // texture unit itself would read (0, 0, 0, 1): black.
            if (missing) inputs = ab((stage ? 12u : 4u) | (alpha ? 0x10u : 0u), kOne);
        };
        operation(false, cs.rgb_inputs[stage], cs.rgb_outputs[stage]);
        operation(true, cs.alpha_inputs[stage], cs.alpha_outputs[stage]);
        if (tex) {
            const uint32_t dims = (ld(c, tex + 12) >> 4) & 0xF, cube = ld(c, tex + 12) & 4;
            modes |= (cube ? 3u : dims == 3 ? 2u : 1u) << (5 * stage);  // CUBEMAP, PROJECT3D, PROJECT2D
        }
        ++stages;
    }
    if (!stages) {  // stage 0 disabled: the diffuse colour
        cs.rgb_inputs[0] = 4u << 24 | kOne << 16, cs.rgb_outputs[0] = 12u << 4;
        cs.alpha_inputs[0] = 0x14u << 24 | kOne << 16, cs.alpha_outputs[0] = 12u << 4;
        stages = 1;
    }
    cs.combiner_count = stages | 0x1000u;  // each stage its own C0 (all the texture factor)
    cs.texture_modes = modes;
    default_final_combiner(c, cs);
    for (uint32_t i = 0; i < 8; ++i) color_to_float(rs(kRsTextureFactor), &fsu[(gfx::nv2a::kFsC0 + i) * 4]);
}

// A draw, as the original's state flush leaves the GPU, into the renderer.
// `raw`: an indexed draw's 16-bit indices where they are in guest memory,
// for primitives Vulkan draws as they are (seq is then unused).
struct RawIndices {
    const uint8_t* at = nullptr;
    uint32_t count = 0;
    int32_t base_vertex = 0;  // added to each
};
// A shader's code by its key (empty until made), through a small cache of
// the keys looked up last: a draw looks up two, nearly always the ones the
// draw before did. d.shaders never loses an entry, so its references last.
std::vector<uint32_t>& shader_code(Device& d, uint64_t key) {
    struct Entry {
        uint64_t device = 0, key = 0;
        std::vector<uint32_t>* code = nullptr;
    };
    thread_local std::array<Entry, 64> cache;
    Entry& e = cache[(key ^ key >> 29 ^ key >> 47) & 63];
    if (e.device != d.serial || e.key != key) e = {d.serial, key, &d.shaders[key]};
    return *e.code;
}

// m.find(key)'s value, or null, through a small cache of the entries found
// last: for the device's maps that never lose an entry (vs_programs,
// fs_setups, position_matrix), looked up by the same keys draw after draw.
// Misses aren't kept, so an entry added later is found.
template <class Map>
typename Map::mapped_type* find_kept(const Device& d, Map& m, uint64_t key) {
    struct Entry {
        const Map* map = nullptr;
        uint64_t device = 0, key = 0;
        typename Map::mapped_type* value = nullptr;
    };
    thread_local std::array<Entry, 64> cache;
    Entry& e = cache[(key ^ key >> 29 ^ key >> 47) & 63];
    if (e.map == &m && e.device == d.serial && e.key == key) return e.value;
    const auto it = m.find(key);
    if (it == m.end()) return nullptr;
    e = {&m, d.serial, key, &it->second};
    return e.value;
}

// A draw's state translated (translate_state): the vertex program chosen,
// the combiners and their uniforms, the fixed-function state, the textures
// bound. Not the vertex uniforms (made at every draw: the game sets an
// object's matrices between most draws), nor anything of the vertices.
struct StageBinding {
    const Device::CachedTexture* t[4] = {};
    uint32_t levels[4] = {};
    int32_t shift[4] = {};  // CachedTexture::level_shift
    uint32_t textures[4] = {};
    gfx::SamplerDesc samplers[4];
    uint8_t dims[4] = {};
    float scale[4][3] = {{1, 1, 1}, {1, 1, 1}, {1, 1, 1}, {1, 1, 1}};  // 1/size for linear textures, else 1
    // What the translation took from the textures: the same for another
    // draw's textures means the same translation.
    bool same_shape(const StageBinding& o) const {
        return std::memcmp(dims, o.dims, sizeof dims) == 0 && std::memcmp(scale, o.scale, sizeof scale) == 0;
    }
};
struct Translated {
    gfx::DrawCmd cmd;  // the state's fields (not the vertices, indices or uniforms)
    gfx::nv2a::CombinerSetup cs;
    std::vector<float> fsu;
    bool passthrough = false, fixed_function = false;
    const int* position_at = nullptr;  // the program's position matrix (flat draws), where known
    const int* camera_at = nullptr;    // the program's camera matrix (FSR 3), where known
    const int* picture_at = nullptr;   // the program's projected picture's matrix (cut_floor), where known
    StageBinding binding;
};

// The textures the stages sample, at every draw: each one's texture (made or
// updated as its memory has changed, stage_texture) and sampler. `last`:
// the draw before's, whose samplers are kept for the same texture (the
// stage's states then being the same).
StageBinding bind_stage_textures(rt::Context& c, Device& d, const char* fn, uint32_t modes, const StageBinding* last) {
    StageBinding b;
    // Every mode that samples its stage's texture: the projected ones,
    // the bump maps, the dependent reads and the dot-product lookups.
    constexpr uint32_t kSamples = 1u << 1 | 1u << 2 | 1u << 3 | 1u << 6 | 1u << 7 | 1u << 9 | 1u << 11 | 1u << 12 | 1u << 13 | 1u << 14 | 1u << 15 | 1u << 16;
    for (uint32_t stage = 0; stage < 4; ++stage) {
        const uint32_t mode = modes >> (5 * stage) & 0x1F;
        const uint32_t tex = ld(c, g_device_storage + host::device_offset(0xF78) + 4 * stage);
        if (!tex || !(kSamples >> mode & 1)) continue;
        const Device::CachedTexture* t = stage_texture(c, d, fn, tex, stage);
        const uint32_t levels = std::max(1u, ld(c, tex + 12) >> 16 & 0xF);
        b.t[stage] = t, b.levels[stage] = levels, b.shift[stage] = t->level_shift;
        b.dims[stage] = uint8_t(t->dims);
        b.textures[stage] = t->id;
        b.samplers[stage] = last && last->t[stage] == t && last->levels[stage] == levels && last->shift[stage] == t->level_shift
                                ? last->samplers[stage]
                                : stage_sampler(c, fn, stage, *t, levels);
        if (t->linear) {  // the hardware addresses linear textures in texels
            b.scale[stage][0] = 1.0f / float(t->width);
            b.scale[stage][1] = 1.0f / float(t->height);
            b.scale[stage][2] = 1.0f / float(t->depth);
        }
    }
    return b;
}

// Whether a draw projects a picture onto the floor by drawing the floor's
// receiver mesh again. One game function draws them all (0x64820, after the
// state set at 0x644F0): ZBias 4, less-or-equal, no depth writes, blended,
// stage 0 PROJECT2D times the vertex colour. By the flag at 0x504940 it has
// one of two pixel shaders: "tex t0; mul r0, t0, v0" (0x425E6C, the
// characters' shadows) or the same with "texkill t1" (0x425E7C, the coloured
// pools of light from 0x11AF90), whose stage 1 is CLIPPLANE.
bool is_floor_projection(int32_t zbias, const gfx::DrawCmd& cmd, const gfx::nv2a::CombinerSetup& cs) {
    constexpr uint32_t kProject2d = 1, kClipPlane = 5;
    const bool modes = cs.texture_modes == kProject2d || cs.texture_modes == (kProject2d | kClipPlane << 5);
    return zbias == 4 && cmd.depth_test && !cmd.depth_write && cmd.blend && cmd.depth_compare == gfx::Compare::LessEqual && modes &&
           cs.rgb_inputs[0] == 0xC8C40000 && cs.alpha_inputs[0] == 0xD8D41010;  // t0 * v0
}

// How the settings have a projected silhouette drawn: softened by
// shadow_softness, and lightened to shadow_strength where it's a shadow. A
// silhouette in another colour is an effect (the green a dying imp leaves on
// the floor, 0x116530) and keeps its strength; the colour is the vertex
// constant c4 (0x64AC7). The pools of light are neither (their setup has
// CLIPPLANE at stage 1).
struct ShadowSettings {
    uint32_t softness = 0, strength = 100;
};
ShadowSettings shadow_settings(const Device& d) {
    ShadowSettings s;
    const platform::Settings* set = d.config.settings;
    if (!set) return s;
    s.softness = std::min(set->shadow_softness, 100u);
    uint32_t tint[3];
    std::memcpy(tint, &d.vs_constants[(96 + 4) * 4], sizeof tint);
    if (!tint[0] && !tint[1] && !tint[2]) s.strength = std::min(set->shadow_strength, 100u);
    return s;
}
bool is_character_shadow(const gfx::DrawCmd& cmd, const gfx::nv2a::CombinerSetup& cs) {
    return cmd.floor_projection && cs.texture_modes == 1 && cs.texture_dims[0] == 2;
}

// Sharper textures (sharp_textures.hpp): what a draw's textures are used for.
// Only the picture on a surface of the 3D scene (drawn with depth) is made
// sharper. With it goes the light that falls on it, with the room's painted
// shadows: a texture of one level, where a surface's picture has several
// (sharp_name is only of those). The picture is the first of a draw's
// textures, or the second after such a light; any other is kept. What is
// thrown on the floor or drawn into a silhouette makes the characters' shadows
// and the pools of light: a texture seen there once stays the game's own for
// good, wherever else it is used.
void note_texture_uses(Device& d, const StageBinding& b, const gfx::DrawCmd& cmd, bool surface, bool lights) {
    for (size_t stage = 0; stage < 4; ++stage) {
        if (!b.t[stage] || b.t[stage]->sharp_name.empty()) continue;
        auto& e = const_cast<Device::CachedTexture&>(*b.t[stage]);  // (the cache's own, which only lends them as const)
        const bool picture = stage == 0 || (stage == 1 && b.t[0] && b.levels[0] == 1);
        if (!picture || lights) {
            d.packs.keep_plain(e.sharp_name, lights ? "for shadows" : "over another");
            e.sharp_name.clear();
            if (e.pack_replaced || !e.pack_waiting.empty()) e.pack_generation = ~uint64_t{0};  // (made again from the game's at its next draw)
        } else if (surface && (!e.pack_replaced || e.pack_cut) && (e.pack_waiting.empty() || !d.packs.has(e.pack_waiting)) &&
                   (!e.pack_needs || e.pack_needs <= replacement_room(d))) {  // (not made again while the GPU has no room for it; a smaller one is, to grow)
            gfx::TextureShape shape;
            std::string why;
            if (gfx::texture_shape(e.sharp_format, e.sharp_size, &shape, &why) && shape.bytes == e.texels.size() &&
                d.packs.sharpen(e.sharp_name, shape, e.texels.data(), cmd.samplers[stage].u == gfx::Address::Wrap, cmd.samplers[stage].v == gfx::Address::Wrap))
                e.pack_waiting = e.sharp_name;
            else e.sharp_name.clear();
        }
    }
}

// The draw's pixel shader set to the setup's with a look (nv2a::ShadowLook).
void set_shadow_shader(Device& d, gfx::nv2a::ShadowLook look, gfx::DrawCmd& cmd, gfx::nv2a::CombinerSetup& cs) {
    cs.shadow = look;
    const uint64_t key = cs.hash() ^ 2;  // as every setup's
    auto& code = shader_code(d, key);
    if (code.empty()) code = gfx::fragment_code(key, cs), d.fs_setups[key] = cs;
    cmd.fs_key = key, cmd.fs_code = &code, cmd.fs_setup = find_kept(d, d.fs_setups, key);
}
// A flat draw whose picture smooth_hud's filter can enlarge: one 2D texture,
// filtered (what the game wants in blocks stays so).
bool enlarges_softly(const gfx::DrawCmd& cmd, const gfx::nv2a::CombinerSetup& cs) {
    return cs.texture_modes == 1 && cs.texture_dims[0] == 2 && cs.shadow == gfx::nv2a::kShadowPlain && !cmd.floor_projection &&
           cmd.samplers[0].mag == gfx::Filter::Linear;
}
gfx::nv2a::ShadowLook shadow_look(const ShadowSettings& s) {
    return s.softness ? gfx::nv2a::kShadowSoft : s.strength != 100 ? gfx::nv2a::kShadowStrength : gfx::nv2a::kShadowPlain;
}

// A shadow draw's pipeline noted, once for each kind.
void note_shadow_draw(Device& d, const gfx::DrawCmd& cmd, const gfx::nv2a::CombinerSetup& cs) {
    for (const Device::ShadowDraw& s : d.shadow_draws)
        if (s.cmd.vs_key == cmd.vs_key && s.cmd.inputs == cmd.inputs && s.cmd.constant_inputs == cmd.constant_inputs) return;
    if (d.shadow_draws.size() >= 8) return;
    Device::ShadowDraw& s = d.shadow_draws.emplace_back(Device::ShadowDraw{cmd, cs});
    s.cs.shadow = gfx::nv2a::kShadowPlain;
    std::ranges::fill(s.cmd.attributes, nullptr);
    s.cmd.indices = nullptr, s.cmd.indices_u16 = nullptr;
    s.cmd.vs_uniforms = s.cmd.vs_uniforms_before = s.cmd.fs_uniforms = nullptr;
}

// The settings changed (in the menu, the game paused under it): the pipeline
// the shadows will be drawn with made now, in the background, not while the
// first frame after the menu waits for it.
void prepare_shadow_shaders(Device& d) {
    const platform::Settings* set = d.config.settings;
    if (!set) return;
    const gfx::nv2a::ShadowLook look = shadow_look({set->shadow_softness, set->shadow_strength});
    for (const Device::ShadowDraw& s : d.shadow_draws) {
        gfx::DrawCmd cmd = s.cmd;
        gfx::nv2a::CombinerSetup cs = s.cs;
        set_shadow_shader(d, look, cmd, cs);
        d.renderer->prepare(cmd);
    }
}

// How far past the picture's edges, in its widths, a floor projection's
// shader can still draw something; negative where that isn't known. A softened
// shadow's drops every pixel past its blur and half its footprint (soft_shadow:
// at most 0.1). The others take the texture's empty border there, and the
// alpha test drops what has none; the filter takes in half a texel of the
// picture, but may reach further into a smaller level, or along a slope with
// anisotropic filtering. A clamped picture goes on past its edges with its
// outermost texels: the same as the border where those are known to be empty
// (stays_inside; the 640x480 pictures of webs and curtains, 0x5DA50).
float picture_reach(const gfx::DrawCmd& cmd, const gfx::nv2a::CombinerSetup& cs, const StageBinding& b, uint32_t anisotropy) {
    if (!cmd.floor_projection || cs.texture_dims[0] != 2) return -1;
    if (cs.shadow == gfx::nv2a::kShadowSoft) return cmd.fs_uniforms[gfx::nv2a::kFsAlphaRef * 4 + 2] + 0.11f;
    const gfx::SamplerDesc& s = cmd.samplers[0];
    // The colour is r0's, t0 * v0 from the only combiner; its alpha the alpha of both.
    const bool plain = (cs.combiner_count & 0xFF) == 1 && cs.alpha_outputs[0] == 0xC0 && cs.final_abcd == 0xC && cs.final_efgh == 0x1C80 && cs.alpha_func == 0x204;
    const bool bordered = s.u == gfx::Address::Border && s.v == gfx::Address::Border && s.border == 0;
    const bool clamped = s.u == gfx::Address::Clamp && s.v == gfx::Address::Clamp && b.t[0] && b.t[0]->empty_edges;
    return plain && (bordered || clamped) && !s.mipmaps && anisotropy <= 1 && b.t[0] && std::min(b.t[0]->width, b.t[0]->height) >= 16 ? 0.05f : -1;
}

// Whether triangles with these positions (four floats each) stay two texels
// and more within a target of this size, before the eye: what is inside a
// triangle lies between its corners, and the GPU's rounding is far less.
// `m`: the program's position matrix, x, y, z and w its rows; `scale` and
// `offset`: the viewport's, which take x / w and y / w to the target's texels.
// `covers`: where they do, all that they cover, a texel to spare on each side.
bool stays_inside(const float* m, const float* scale, const float* offset, const Floats& positions, uint32_t count, uint32_t width, uint32_t height, gfx::Rect& covers) {
    if (!count || positions.size() < size_t(count) * 4) return false;
    float x0 = float(width), y0 = float(height), x1 = 0, y1 = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const float* p = &positions[size_t(i) * 4];
        const auto row = [&](size_t r) { return p[0] * m[r] + p[1] * m[r + 1] + p[2] * m[r + 2] + p[3] * m[r + 3]; };
        const float w = row(12), x = row(0) / w * scale[0] + offset[0], y = row(4) / w * scale[1] + offset[1];
        if (!(w > 1e-3f && x >= 2 && y >= 2 && x <= float(width) - 2 && y <= float(height) - 2)) return false;
        x0 = std::min(x0, x), y0 = std::min(y0, y), x1 = std::max(x1, x), y1 = std::max(y1, y);
    }
    covers.x = int32_t(x0) - 1, covers.y = int32_t(y0) - 1;
    covers.w = uint32_t(int32_t(x1) + 2 - covers.x), covers.h = uint32_t(int32_t(y1) + 2 - covers.y);
    return true;
}

// A floor projection's triangles that its picture can't touch, left out
// (floor_cut.hpp): `cmd` gets the others' indices, which are good until the
// next. False: none are left.
bool cut_floor(const Device& d, gfx::DrawCmd& cmd, const Vertices& v, const Translated& tr) {
    constexpr uint32_t kFloat3 = 0x32;
    if (cmd.primitive != gfx::Primitive::Triangles || cmd.indices || cmd.indices_u16 || !v.run || !v.positions || v.position_format != kFloat3 ||
        v.count < 3 || v.count > 0xFFFF || !tr.picture_at || *tr.picture_at < 0 || cmd.vs_uniforms_before)
        return true;
    const float reach = picture_reach(cmd, tr.cs, tr.binding, d.config.settings ? d.config.settings->anisotropy : 1);
    if (reach < 0) return true;
    Device::VertexRun& r = *v.run;
    const uint64_t seen = r.whole ? r.whole->seen : 0;
    if (!r.floor || r.floor_seen != seen) {
        if (!r.floor) r.floor = std::make_unique<floor_cut::Floor>();
        floor_cut::take_floor(v.positions, v.position_stride, v.count, *r.floor);
        r.floor_seen = seen;
    }
    // (A linear texture's coordinates are in texels, which the shader scales.)
    float matrix[16];
    std::copy_n(cmd.vs_uniforms + size_t(*tr.picture_at) * 4, 16, matrix);
    for (size_t k = 0; k < 4; ++k) matrix[k] *= tr.binding.scale[0][0], matrix[4 + k] *= tr.binding.scale[0][1];
    thread_local std::vector<uint16_t> t_left;
    floor_cut::touched(*r.floor, matrix, reach, t_left);
    if (t_left.size() == size_t(r.floor->count) * 3) return true;
    cmd.indices_u16 = t_left.data(), cmd.index_count = uint32_t(t_left.size()), cmd.base_vertex = 0;
    return !t_left.empty();
}

// QILIN_FLOOR_PROJECTIONS=solid, nodepth, off, or some of them with commas:
// how those draws are shown, to tell a fault of theirs from another's
// (docs/graphics.md, "Tracing draws"). solid: the whole receiver mesh red,
// whatever its texture holds, so holes in it are the depth test's; nodepth:
// without the depth test, so what still flickers is the texture's or its
// coordinates'; off: not drawn. False for not drawn.
std::string_view floor_projections_shown() {
    static const std::string_view how = [] { const char* e = std::getenv("QILIN_FLOOR_PROJECTIONS"); return e ? e : ""; }();
    return how;
}
bool floor_projections_off() { return floor_projections_shown().contains("off"); }
bool show_floor_projection(gfx::DrawCmd& cmd) {
    const std::string_view how = floor_projections_shown();
    if (how.empty()) return true;
    static const bool solid = how.contains("solid"), nodepth = how.contains("nodepth"), off = how.contains("off");
    if (off) return false;
    if (nodepth) cmd.depth_test = false;
    if (solid) {
        // White, into the red channel only: the floor stays seen under it.
        static const gfx::nv2a::CombinerSetup white = [] {
            gfx::nv2a::CombinerSetup s{};
            s.final_abcd = 0x20, s.final_efgh = 0x1E00;  // D = 1 - 0
            return s;
        }();
        static const std::vector<uint32_t> code = gfx::nv2a::combiners(white);
        cmd.fs_key = white.hash(), cmd.fs_code = &code, cmd.fs_setup = nullptr;
        cmd.blend = false, cmd.write_mask = 1;
    }
    return true;
}

// The vertex program at a slot of the GPU's program memory, as D3D's shader
// functions have it: the header, then its instructions up to the final one.
void program_words(const Device& d, uint32_t start, uint32_t count, std::vector<uint32_t>& words) {
    words.assign(1, 0x2078u | count << 16);  // the instruction count, as the header has it
    words.insert(words.end(), d.vs_program[start], d.vs_program[start] + size_t(count) * 4);
}
uint32_t program_length(const Device& d, uint32_t start) {
    for (uint32_t i = start; i < 136; ++i)
        if (d.vs_program[i][3] & 1) return i + 1 - start;  // FINAL
    return 136 - start;
}
// Its words' hash, looked for again only after a load into program memory.
uint64_t program_hash(Device& d, uint32_t start) {
    Device::ProgramHash& at = d.vs_program_hash[start];
    if (at.writes == d.vs_program_writes) return at.hash;
    const uint32_t count = program_length(d, start), dwords = count * 4;
    const uint32_t* const words = d.vs_program[start];
    uint32_t place = count;
    for (uint32_t i = 1; i < dwords; i += 4) place = (place ^ words[i]) * 0x9E3779B1u;  // (the operations and constants)
    Device::KnownProgram& known = d.known_programs[place >> 26];
    if (known.words.size() != size_t(dwords) + 1 || std::memcmp(known.words.data() + 1, words, size_t(dwords) * 4) != 0) {
        program_words(d, start, count, known.words);
        known.hash = hash_bytes(reinterpret_cast<const uint8_t*>(known.words.data()), known.words.size() * 4);
    }
    at.hash = known.hash, at.writes = d.vs_program_writes;
    return at.hash;
}

// The next number for a uniform block's contents (gfx::DrawCmd::
// vs_uniforms_id): never one given before, whichever the device or thread.
uint64_t next_uniforms_id() {
    static std::atomic<uint64_t> last{0};
    return last.fetch_add(1, std::memory_order_relaxed) + 1;
}

void translate_state(rt::Context& c, Device& d, const char* fn, uint32_t prim, const Vertices& v, Translated& o) {
    const uint32_t dev = g_device_storage;
    auto rs = [&](uint32_t i) { return ld(c, g_render_state + 4 * i); };
    gfx::DrawCmd& cmd = o.cmd;
    cmd = gfx::DrawCmd{};
    // The vertex program at the selected slot of the GPU's program memory,
    // or the fixed-function pipeline as one.
    const uint32_t vs_flags = ld(c, ld(c, dev + host::device_offset(kDevVertexShader)) + 4);
    const bool passthrough = vs_flags & 0x2;  // pre-transformed (XYZRHW) vertices
    const bool fixed_function = !(vs_flags & 0x10) && !passthrough;
    uint64_t vs_key = 0;
    std::optional<gfx::vsh::Program> prog;
    if (passthrough) {
        // The original's own program for these (0x173900, in its state flush):
        // one of three in its image by the fog table mode, scaling by c-96 and
        // offsetting by c-95, which it loads with it (passthrough_constants).
        const uint32_t start = rs(kRsFogTableMode) == 0 ? 0x17FC28u : (ld(c, dev + 8) & 0x2) ? 0x17FB78u : 0x17FAB8u;
        vs_key = passthrough_key(start) ^ (uint64_t(v.mask) << 40);
        if (shader_code(d, vs_key).empty()) {
            const std::vector<uint32_t> words = passthrough_words(c, start);
            std::string error;
            prog = gfx::vsh::decode(words.data(), words.size(), &error);
            if (!prog) unmodelled(fn, "the passthrough program doesn't decode (" + error + ")");
        }
    } else if (fixed_function) {
        FixedFunction f = fixed_function_program(c, d, fn, prim == 1, uint64_t(v.mask) << 40);
        vs_key = f.key ^ (uint64_t(v.mask) << 40);
        if (shader_code(d, vs_key).empty()) prog = std::move(f.program);
    } else {
        const uint32_t start = ld(c, dev + host::device_offset(kDevVertexShader) + 8);
        if (start >= 136) unmodelled(fn, strf("a vertex program at slot %u", start));
        vs_key = program_hash(d, start) ^ (uint64_t(v.mask) << 40) ^ 1;
        if (shader_code(d, vs_key).empty()) {
            std::vector<uint32_t> words;
            program_words(d, start, program_length(d, start), words);
            std::string error;
            prog = gfx::vsh::decode(words.data(), words.size(), &error);
            if (!prog) unmodelled(fn, "a vertex program that doesn't decode (" + error + ")");
        }
    }
    if (prog && !passthrough) d.position_matrix[vs_key] = position_matrix_of(*prog), d.camera_matrix[vs_key] = camera_matrix_of(*prog),
                                 d.picture_matrix[vs_key] = picture_matrix_of(*prog);
    auto& vs_code = shader_code(d, vs_key);
    if (vs_code.empty()) {
        try {
            vs_code = gfx::vertex_code(vs_key, *prog, v.mask);
        } catch (const std::exception& e) {
            unmodelled(fn, e.what());
        }
        d.vs_programs[vs_key] = *prog;
    }

    // The register combiners as the render states hold them.
    gfx::nv2a::CombinerSetup& cs = o.cs;
    cs = {};
    for (uint32_t i = 0; i < 8; ++i) {
        cs.alpha_inputs[i] = rs(i);
        cs.alpha_outputs[i] = rs(kRsPsAlphaOutputs + i);
        cs.rgb_inputs[i] = rs(kRsPsRgbInputs + i);
        cs.rgb_outputs[i] = rs(kRsPsRgbOutputs + i);
    }
    cs.final_abcd = rs(8), cs.final_efgh = rs(9);
    cs.combiner_count = rs(kRsPsCombinerCount);
    cs.texture_modes = rs(kRsPsTextureModes);
    cs.input_texture = rs(kRsPsInputTexture), cs.dot_mapping = rs(kRsPsDotMapping), cs.compare_mode = rs(kRsPsCompareMode);
    cs.alpha_func = rs(kRsAlphaTestEnable) ? rs(kRsAlphaFunc) : 0;

    std::vector<float>& fsu = o.fsu;
    fsu.assign(gfx::nv2a::kFsUniformVec4s * 4, 0.0f);
    const bool fixed_pixels = !ld(c, dev + host::device_offset(0x780));  // no pixel shader: the texture-stage operations
    if (fixed_pixels) {
        fixed_function_combiners(c, fn, cs, fsu);
        cs.alpha_func = rs(kRsAlphaTestEnable) ? rs(kRsAlphaFunc) : 0;
    } else if (!ld(c, dev + host::device_offset(0x784))) {
        default_final_combiner(c, cs);  // as the original's flush: fog and specular for shaders without one
    }
    const FogUnit fog = fog_unit(c);
    cs.fog_mode = fog.mode;
    cs.two_sided = ld(c, g_render_state + 4 * kRsTwoSidedLighting) != 0;
    cs.point_sprite = prim == 1 && rs(kRsPointSpriteEnable);
    // D3DTSS_ALPHAKILL (0xB; the game sets D3DTALPHAKILL_ENABLE, 4, on stage 0 at 0x61F2C).
    for (uint32_t stage = 0; stage < 4; ++stage)
        if (ld(c, g_texture_state + 4 * (32 * stage + 0xB))) cs.alpha_kill |= 1u << stage;
    fsu[gfx::nv2a::kFsFogParams * 4 + 0] = fog.p0;
    fsu[gfx::nv2a::kFsFogParams * 4 + 1] = fog.p1;
    for (uint32_t stage = 0; stage < 4; ++stage) {
        const uint32_t mode = cs.texture_modes >> (5 * stage) & 0x1F;
        // The bump-environment matrix and luminance terms, from the table
        // entries of the stage D3D pushed them for: the stage itself under a
        // pixel shader, else the one before (SetTextureState_BumpEnv, 0x1719D0).
        if (stage && (mode == 6 || mode == 7)) {
            const uint32_t from = fixed_pixels ? stage - 1 : stage;
            auto tsf = [&](uint32_t i) { return std::bit_cast<float>(ld(c, g_texture_state + 4 * (32 * from + i))); };
            // The XDK numbers them MAT00, MAT01, MAT11, MAT10 (22-25: the game's own
            // setter, 0x15AE49, stores its matrix's M10 to 25 and M11 to 24); the
            // shader takes M00, M01, M10, M11.
            constexpr uint32_t kOrder[4] = {0, 1, 3, 2};
            for (uint32_t k = 0; k < 4; ++k) fsu[(gfx::nv2a::kFsBumpMat + stage) * 4 + k] = tsf(kTsBumpEnvMat00 + kOrder[k]);
            fsu[(gfx::nv2a::kFsBumpLum + stage) * 4 + 0] = tsf(kTsBumpEnvLScale);
            fsu[(gfx::nv2a::kFsBumpLum + stage) * 4 + 1] = tsf(kTsBumpEnvLOffset);
        }
    }
    // The stages' textures (bind_stage_textures): their dimensions in the
    // setup, the texel scales of linear ones in the uniforms.
    o.binding = bind_stage_textures(c, d, fn, cs.texture_modes, nullptr);
    for (uint32_t stage = 0; stage < 4; ++stage) {
        cs.texture_dims[stage] = o.binding.dims[stage];
        for (uint32_t k = 0; k < 3; ++k) fsu[(gfx::nv2a::kFsTexScale + stage) * 4 + k] = o.binding.scale[stage][k];
    }
    if (const char* why = gfx::nv2a::combiners_unsupported(cs)) {
        std::string formats;
        for (uint32_t stage = 0; stage < 4; ++stage)
            if (const uint32_t tex = ld(c, dev + host::device_offset(0xF78) + 4 * stage))
                formats += strf(" t%u format %#x size %08X data %08X;", stage, ld(c, tex + 12), ld(c, tex + 16), ld(c, tex + 4));
        unmodelled(fn, std::string(why) + formats);
    }
    // The setup's key: the one before's when it's the same setup (most draws; the hash is a byte at a time).
    thread_local gfx::nv2a::CombinerSetup last_setup;
    thread_local uint64_t last_key = 0;
    if (!last_key || !(cs == last_setup)) last_setup = cs, last_key = cs.hash() ^ 2;
    const uint64_t fs_key = last_key;
    auto& fs_code = shader_code(d, fs_key);
    if (fs_code.empty()) fs_code = gfx::fragment_code(fs_key, cs), d.fs_setups[fs_key] = cs;
    if (!fixed_pixels) {
        for (uint32_t i = 0; i < 8; ++i) {
            color_to_float(rs(kRsPsConstant0 + i), &fsu[(gfx::nv2a::kFsC0 + i) * 4]);
            color_to_float(rs(kRsPsConstant1 + i), &fsu[(gfx::nv2a::kFsC1 + i) * 4]);
        }
        color_to_float(rs(kRsPsFinalC0), &fsu[gfx::nv2a::kFsFinalC0 * 4]);
        color_to_float(rs(kRsPsFinalC1), &fsu[gfx::nv2a::kFsFinalC1 * 4]);
    }
    color_to_float(rs(kRsFogColor), &fsu[gfx::nv2a::kFsFogColor * 4]);
    fsu[gfx::nv2a::kFsAlphaRef * 4] = float(rs(kRsAlphaRef) & 0xFF);

    // Fixed-function state.
    cmd.blend = rs(kRsAlphaBlendEnable);
    if (cmd.blend) {
        cmd.src_color = cmd.src_alpha = blend_factor(fn, rs(kRsSrcBlend));
        cmd.dst_color = cmd.dst_alpha = blend_factor(fn, rs(kRsDestBlend));
        cmd.color_op = cmd.alpha_op = blend_op(fn, rs(kRsBlendOp));
    }
    color_to_float(rs(kRsBlendColor), cmd.blend_constant);
    const uint32_t cw = rs(kRsColorWriteEnable);
    cmd.write_mask = uint8_t((cw >> 16 & 1) | (cw >> 8 & 1) << 1 | (cw & 1) << 2 | (cw >> 24 & 1) << 3);
    const uint32_t zenable = rs(kRsZEnable);
    if (zenable == 2) notice_once(d, "w-buffering (D3DZB_USEW, drawn as z)");
    // States still unmodelled are reported when a draw uses them.
    for (const uint32_t fill : {ld(c, g_render_state + 4 * kRsFillMode), ld(c, g_render_state + 4 * kRsBackFillMode)})
        if (fill && fill != 0x1B02u) notice_once(d, "point or wireframe fill (D3DRS_FILLMODE, D3DRS_BACKFILLMODE: drawn solid)");
    if (ld(c, g_render_state + 4 * kRsLogicOp)) notice_once(d, "a logic op (D3DRS_LOGICOP: blended as without)");
    for (uint32_t stage = 0; stage < 4; ++stage) {
        if (!(cs.texture_modes >> (5 * stage) & 0x1F)) continue;
        if (ld(c, g_texture_state + 4 * (32 * stage + 0x9))) notice_once(d, "colour keys (D3DTSS_COLORKEYOP: texels kept)");
        if (ld(c, g_texture_state + 4 * (32 * stage + 0xA))) notice_once(d, "signed texture channels (D3DTSS_COLORSIGN: read unsigned)");
    }
    cmd.depth_test = zenable != 0;
    cmd.depth_write = zenable != 0 && rs(kRsZWriteEnable);
    cmd.depth_compare = compare(fn, rs(kRsZFunc));
    cmd.stencil_test = rs(kRsStencilEnable);
    if (cmd.stencil_test) {
        cmd.stencil_compare = compare(fn, rs(kRsStencilFunc));
        cmd.stencil_fail = stencil_op(fn, rs(kRsStencilFail));
        cmd.stencil_depth_fail = stencil_op(fn, rs(kRsStencilZFail));
        cmd.stencil_pass = stencil_op(fn, rs(kRsStencilPass));
        cmd.stencil_ref = uint8_t(rs(kRsStencilRef));
        cmd.stencil_read_mask = uint8_t(rs(kRsStencilMask));
        cmd.stencil_write_mask = uint8_t(rs(kRsStencilWriteMask));
    }
    const uint32_t cull = rs(kRsCullMode);
    // D3D's cull modes name the winding culled as it appears on screen:
    // D3DCULL_CW culls clockwise triangles, D3DCULL_CCW counter-clockwise
    // ones. (Checked on the attract sequence's books: the other way round,
    // pages read mirrored and the desk behind them vanishes.)
    // D3DRS_ZBIAS, as SetRenderState_ZBias (0x171660) gives the GPU: a
    // polygon offset of factor -ZBias/4 and units -ZBias (toward the eye
    // for a positive bias), for points, lines and fills alike.
    if (const int32_t zbias = int32_t(ld(c, g_render_state + 4 * kRsZBias))) {
        cmd.depth_bias = -float(zbias);
        cmd.depth_slope = -float(zbias) * 0.25f;
        // A biased draw that doesn't write depth lays something on a surface
        // already drawn (the projected shadows: the floor again, by another
        // vertex program). Its depth and the surface's are computed by
        // different programs, and on NVIDIA (GTX 1080 Ti) they still differ
        // by more than the console's 4 units in bands across the floor: the
        // shadows striped and flickered at every resolution and frame rate.
        // Eight times the console's constant offset (32 steps of 24-bit
        // depth: under 2 micro-units, nothing in front comes that close).
        // The slope's part grows without end on a receiver seen nearly edge
        // on (its depth change over a pixel, a pixel it hardly covers): a
        // shadow or a light on it could be drawn over what stood in front, a
        // wall or a character, in lines that come and go as the camera
        // moves. The offset stops at 4096 steps. By the rooms' own receiver
        // meshes (cut from the visible ones, vertex for vertex), the two
        // programs' depths differ by up to 400 steps and by 1/256 pixel of
        // slope, so all but slivers seen edge on (a 200,000th of the area)
        // still pass, and the offset is under 4 units within 120 of the eye.
        if (!cmd.depth_write) cmd.depth_bias *= kOverlayBias, cmd.depth_bias_limit = kOverlayBiasLimit;
        // Ghoulies projects character silhouettes by drawing the receivers
        // again. On a moving camera the floor and projection can disagree
        // by more than 32 depth steps. Keep the depth test and give only
        // this blended PROJECT2D pass more room for the difference.
        cmd.floor_projection = is_floor_projection(zbias, cmd, cs);
        if (cmd.floor_projection) cmd.depth_bias = -128.0f;
    }
    // D3DRS_LINEWIDTH, as SetRenderState_LineWidth (0x171570) gives the
    // GPU: the width times the supersampling scale, in eighths of a pixel
    // up to 63.875. The renderer draws at the guest's resolution, so the
    // width as set.
    if (prim >= 2 && prim <= 4) {
        cmd.line_width = std::clamp(std::bit_cast<float>(ld(c, g_render_state + 4 * kRsLineWidth)), 0.0f, 63.875f);
        if (cmd.line_width > 1 && !d.renderer->wide_lines()) notice_once(d, "lines wider than a pixel (this GPU draws only thin lines)");
    }
    cmd.cull = cull == 0x900 ? gfx::Cull::Clockwise : cull == 0x901 ? gfx::Cull::CounterClockwise : gfx::Cull::None;
    // The viewport's rectangle bounds what's drawn.
    cmd.scissor.x = int32_t(ld(c, dev + host::device_offset(kDevViewport)));
    cmd.scissor.y = int32_t(ld(c, dev + host::device_offset(kDevViewport) + 4));
    cmd.scissor.w = ld(c, dev + host::device_offset(kDevViewport) + 8);
    cmd.scissor.h = ld(c, dev + host::device_offset(kDevViewport) + 12);

    cmd.vs_key = vs_key, cmd.fs_key = fs_key, cmd.vs_code = &vs_code, cmd.fs_code = &fs_code;
    if (const auto* p = find_kept(d, d.vs_programs, vs_key)) cmd.vs_program = p;
    if (const auto* p = find_kept(d, d.fs_setups, fs_key)) cmd.fs_setup = p;
    // The player's own softness and strength; at 0 and 100, the game's shader.
    if (is_character_shadow(cmd, cs)) {
        const ShadowSettings s = shadow_settings(d);
        if (const gfx::nv2a::ShadowLook look = shadow_look(s)) {
            set_shadow_shader(d, look, cmd, cs);
            fsu[gfx::nv2a::kFsAlphaRef * 4 + 1] = float(s.strength) / 100.0f;
            fsu[gfx::nv2a::kFsAlphaRef * 4 + 2] = float(s.softness) / 100.0f * gfx::nv2a::kShadowBlur;
        }
    }
    for (uint32_t stage = 0; stage < 4; ++stage) cmd.textures[stage] = o.binding.textures[stage], cmd.samplers[stage] = o.binding.samplers[stage];
    o.passthrough = passthrough, o.fixed_function = fixed_function;
    o.position_at = passthrough ? nullptr : find_kept(d, d.position_matrix, vs_key);
    o.camera_at = passthrough ? nullptr : find_kept(d, d.camera_matrix, vs_key);
    o.picture_at = passthrough ? nullptr : find_kept(d, d.picture_matrix, vs_key);
    cmd.fs_uniforms_id = next_uniforms_id();
}

// Everything translate_state reads, compared whole: the dirty flags, the
// texture-stage and render-state tables (guest memory from the dirty flags
// to the device object), the device's shader and viewport words, the
// vertex program's flags, each stage's texture format and size (not which
// texture: those are bound at every draw), the primitive, the vertex
// inputs, and the program at the selected slot of program memory. A
// translation made before is this draw's when they're the same.
// The tables run up to the device object: from the dirty flags, 0x4A8 bytes
// of D3D's data in XDK 5659 (register_d3d checks this build has it so).
constexpr uint32_t kStateTablesBytes = 0x4A8;
// (The tables are compared where they are, and copied only when they differ.)
struct StateWords {
    uint32_t flags, shader[8], viewport[8], vs_flags, textures[4][3];
    uint32_t prim, mask, program[2];  // program: program_hash's, for draws with a program of the game's
    uint32_t shadow_softness, shadow_strength;  // shadow_settings, for draws with the shadows' ZBias
};
struct StateInputs {
    uint8_t tables[kStateTablesBytes];
    StateWords words;
};
static_assert(std::is_trivially_copyable_v<StateWords> && sizeof(StateWords) % 4 == 0);
void state_words(rt::Context& c, Device& d, uint32_t prim, uint32_t mask, StateWords& in) {
    std::memset(&in, 0, sizeof in);
    const uint32_t dev = g_device_storage;
    in.flags = ld(c, dev + 8);  // the device's flags word
    std::memcpy(in.shader, c.mem + dev + host::device_offset(0x780), sizeof in.shader);  // the pixel shader, its final-combiner flag, the vertex shader, its handle and start
    std::memcpy(in.viewport, c.mem + dev + host::device_offset(kDevViewport), sizeof in.viewport);
    in.vs_flags = ld(c, ld(c, dev + host::device_offset(kDevVertexShader)) + 4);
    for (uint32_t stage = 0; stage < 4; ++stage)
        if (const uint32_t tex = ld(c, dev + host::device_offset(0xF78) + 4 * stage)) in.textures[stage][0] = 1, in.textures[stage][1] = ld(c, tex + 12), in.textures[stage][2] = ld(c, tex + 16);
    in.prim = prim, in.mask = mask;
    // (As translate_state takes it: neither the fixed-function pipeline nor
    // pre-transformed vertices read program memory. A start past its end stops there.)
    if (const uint32_t start = ld(c, dev + host::device_offset(kDevVertexShader) + 8); (in.vs_flags & 0x12) == 0x10 && start < 136) {
        const uint64_t hash = program_hash(d, start);
        in.program[0] = uint32_t(hash), in.program[1] = uint32_t(hash >> 32);
    }
    if (ld(c, g_render_state + 4 * kRsZBias) == 4) {
        const ShadowSettings s = shadow_settings(d);
        in.shadow_softness = s.softness, in.shadow_strength = s.strength;
    }
}
// QILIN_CHECK_STATE_CACHE=1: each draw whose translation is the draw
// before's translated again too, any difference reported.
bool check_state_cache() {
    static const bool on = std::getenv("QILIN_CHECK_STATE_CACHE") != nullptr;
    return on;
}
// The last few translations, not the last alone: the game goes from one
// material to another and back (a character's parts, its shadow's receivers).
struct StateCache {
    struct Entry {
        bool valid = false;
        uint64_t used = 0;  // the draw it was last this draw's (hits + misses then)
        StateInputs in;
        Translated tr;
    };
    uint64_t device = 0;  // the Device's serial it is for
    uint64_t dropped = 0;  // its textures_dropped when made (it points at textures)
    std::array<Entry, 8> entries;
    size_t last = 0;  // the draw before's
    uint64_t hits = 0, misses = 0, earlier = 0, checked = 0, differed = 0;  // earlier: of the hits, those not the draw before's
    // The one made from these inputs, the draw before's looked at first; null for none.
    Entry* find(const StateWords& words, const uint8_t* tables) {
        for (size_t k = 0; k < entries.size(); ++k) {
            Entry& e = entries[(last + k) % entries.size()];
            if (e.valid && std::memcmp(&e.in.words, &words, sizeof words) == 0 && std::memcmp(e.in.tables, tables, sizeof e.in.tables) == 0) return &e;
        }
        return nullptr;
    }
    // Where a new one goes: the one unused longest.
    Entry& oldest() { return *std::ranges::min_element(entries, {}, [](const Entry& e) { return e.valid ? e.used + 1 : 0; }); }
};
StateCache& state_cache(const Device& d) {
    thread_local StateCache cache;
    if (cache.device != d.serial || cache.dropped != d.textures_dropped) {
        for (StateCache::Entry& e : cache.entries) e.valid = false;
        cache.device = d.serial, cache.dropped = d.textures_dropped;
    }
    return cache;
}
void compare_translations(const Device& d, const char* fn, StateCache& sc, const Translated& a, const Translated& fresh) {
    const gfx::DrawCmd &x = a.cmd, &y = fresh.cmd;
    std::string what;
    auto differs = [&](bool same, const char* name) { if (!same) what += std::string(what.empty() ? "" : ", ") + name; };
    differs(x.vs_key == y.vs_key && x.fs_key == y.fs_key && x.vs_code == y.vs_code && x.fs_code == y.fs_code && x.vs_program == y.vs_program &&
                x.fs_setup == y.fs_setup, "shaders");
    differs(a.cs == fresh.cs, "combiners");
    differs(a.fsu.size() == fresh.fsu.size() && std::memcmp(a.fsu.data(), fresh.fsu.data(), a.fsu.size() * 4) == 0, "pixel uniforms");
    differs(a.passthrough == fresh.passthrough && a.fixed_function == fresh.fixed_function && a.position_at == fresh.position_at && a.camera_at == fresh.camera_at, "vertex program kind");
    differs(x.blend == y.blend && x.src_color == y.src_color && x.dst_color == y.dst_color && x.src_alpha == y.src_alpha && x.dst_alpha == y.dst_alpha &&
                x.color_op == y.color_op && x.alpha_op == y.alpha_op && x.write_mask == y.write_mask &&
                std::memcmp(x.blend_constant, y.blend_constant, sizeof x.blend_constant) == 0, "blending");
    differs(std::bit_cast<uint32_t>(x.depth_bias) == std::bit_cast<uint32_t>(y.depth_bias) &&
                std::bit_cast<uint32_t>(x.depth_slope) == std::bit_cast<uint32_t>(y.depth_slope) &&
                std::bit_cast<uint32_t>(x.depth_bias_limit) == std::bit_cast<uint32_t>(y.depth_bias_limit) &&
                std::bit_cast<uint32_t>(x.line_width) == std::bit_cast<uint32_t>(y.line_width) && x.floor_projection == y.floor_projection,
            "bias or line width");
    differs(x.depth_test == y.depth_test && x.depth_write == y.depth_write && x.depth_compare == y.depth_compare && x.stencil_test == y.stencil_test &&
                x.stencil_compare == y.stencil_compare && x.stencil_fail == y.stencil_fail && x.stencil_depth_fail == y.stencil_depth_fail &&
                x.stencil_pass == y.stencil_pass && x.stencil_ref == y.stencil_ref && x.stencil_read_mask == y.stencil_read_mask &&
                x.stencil_write_mask == y.stencil_write_mask, "depth or stencil");
    differs(x.cull == y.cull && x.scissor.x == y.scissor.x && x.scissor.y == y.scissor.y && x.scissor.w == y.scissor.w && x.scissor.h == y.scissor.h,
            "cull or scissor");
    bool textures = true;
    for (uint32_t s = 0; s < 4; ++s) textures = textures && a.binding.textures[s] == fresh.binding.textures[s] && a.binding.samplers[s] == fresh.binding.samplers[s];
    differs(textures, "textures or samplers");
    ++sc.checked;
    if (what.empty()) return;
    if (++sc.differed <= 20)
        std::fprintf(stderr, "qilin: state cache: draw %llu of frame %u (%s) kept a translation that differs in %s\n",
                     (unsigned long long)(sc.hits + sc.misses), d.swaps, fn, what.c_str());
}

// Whether QILIN_FSR3_TRACE or QILIN_EFFECTS_TRACE asks for the scene's lines.
bool scene_trace() {
    static const bool on = std::getenv("QILIN_FSR3_TRACE") || std::getenv("QILIN_EFFECTS_TRACE");
    return on;
}

// The projection most of this frame's 3D draws used so far, or null.
const Device::Scene::Seen* scene_camera(const Device& d) {
    const Device::Scene::Seen* most = nullptr;
    for (const auto& [key, seen] : d.scene.cameras)
        if (!most || seen.draws > most->draws) most = &seen;
    return most;
}

// This frame's scene is FSR 3's: it is on, or was as the frame began and the
// renderer draws it small. Without its end told, the HUD of the frame after
// FSR 3 was turned off went into the small picture and was enlarged with it.
bool fsr3_here(const Device& d) { return d.picture.fsr3 || d.scene.fsr3; }

// The picture's effects on the 3D scene (Renderer::scene_effects) are on.
bool effects_on(const Device& d) { return !d.scene.book && (d.picture.occlusion > 0 || d.picture.glow > 0); }

// Much that's solid is drawn after something see-through: the occlusion then
// waits for the scene's end (as last frame says; each frame counts anew).
void count_mixed(Device& d) {
    d.scene.mixed_now |= d.scene.solid[1] * 4 > d.scene.solid[0] + d.scene.solid[1];
    d.scene.solid[0] = d.scene.solid[1] = 0;
    d.scene.smoke = false;
}

// They are drawn over what there is of the scene: the occlusion once its
// solid things are drawn, the glow at its end (and the occlusion, where
// nothing see-through came before that).
void draw_scene_effects(Device& d, bool ended) {
    if (d.scene.book) return;
    // The lens is that of what the depth is of: a mirror's room, turned over,
    // has as many draws as the room after it and another depth, and the two
    // took turns by a draw or two (the freezer, darker for single frames).
    const Device::Scene::Seen* camera = scene_motion::most_since_clear(d.scene.cameras);
    if (!camera) camera = scene_camera(d);
    if (!camera) return;
    // A page that look_for_book doesn't know: in a wide frame its 4:3
    // viewport tells it from a room.
    if (!scene_motion::shows_room(float(camera->view.w) / d.scene.width, float(camera->view.h) / d.scene.height, d.aspect)) return;
    gfx::Renderer::SceneEffects e;
    e.occlusion = !d.scene.occluded && scene_motion::pinhole(camera->screen, &e.across, &e.down, &e.middle_x, &e.middle_y, &e.a, &e.b);
    e.glow = ended;
    e.view = camera->view;
    d.scene.occluded = true;
    // The projection the lens is from, and the frame's others.
    static const bool trace = std::getenv("QILIN_EFFECTS_TRACE") != nullptr;
    if (trace) {
        std::string line = strf("qilin: effects frame %u:%s%s", d.swaps, e.occlusion ? " occlusion" : "", e.glow ? " glow" : "");
        for (const auto& [key, seen] : d.scene.cameras) {
            float across = 0, down = 0, x = 0, y = 0, a = 0, b = 0;
            const bool lens = scene_motion::pinhole(seen.screen, &across, &down, &x, &y, &a, &b);
            line += strf("; %s%u draws, %u since the depth was cleared, view %d,%d %ux%u", &seen == camera ? "used: " : "", seen.draws, seen.draws - seen.earlier, seen.view.x, seen.view.y, seen.view.w, seen.view.h);
            if (lens) line += strf(", lens %.2f %.2f, depth %.7g / (z - %.9g)", double(across), double(down), double(b), double(a));
        }
        std::fprintf(stderr, "%s\n", line.c_str());
    }
    d.renderer->scene_effects(e);
}

void end_scene(Device& d);
// The game's pictures of the frame taken as the scene ended, taken again once
// the effects and FSR 3 are done with it. The book that opens on a room has
// each frame's on its page, and the slime and the closing book the last
// frame's: without the glow, and with FSR 3 the smaller scene stretched, the
// room changed as they came and went.
void copy_again(Device& d) {
    for (const Device::Scene::Copy& k : std::exchange(d.scene.copies, {})) d.renderer->copy_frame_to_target(d.renderer->back_index(), k.target, k.regions);
}

// The depth is cleared within the scene: a room with a mirror (a floor of
// ice, a wet one) is drawn turned over first, then, after a clear, as it is,
// and each has an occlusion of its own. Where the colour goes too (`wiped`) a
// page is put over the room: the scene ended there if the page has its
// picture, else nothing of what was drawn is in the frame. The page has no
// effects: the glow made the paper of the book white all over.
void new_depth(rt::Context& c, Device& d, bool wiped) {
    if (!d.scene.drawn || d.scene.ended || (!fsr3_here(d) && d.picture.occlusion <= 0 && !(wiped && d.picture.glow > 0))) return;
    const uint32_t target = ld(c, g_device_storage + host::device_offset(kDevRenderTarget));
    if (std::find(d.frame_buffers.begin(), d.frame_buffers.end(), target) == d.frame_buffers.end()) return;
    if (wiped && !d.scene.copies.empty()) {
        end_scene(d);
        copy_again(d);
        d.joinable = {};
        return;
    }
    if (wiped) d.scene.cameras.clear(), d.joinable = {}, d.scene.book = true;  // (joinable points into them)
    else if (d.picture.occlusion > 0 && !d.scene.occluded) draw_scene_effects(d, false);
    d.scene.occluded = false;
    for (auto& [key, seen] : d.scene.cameras) seen.earlier = seen.draws;
    d.scene.moved_earlier = d.scene.moved;
    count_mixed(d);
}

// FSR 3's scene ends (Renderer::end_scene): with the reprojection and the
// lens, from the projection most of this frame's 3D draws used and last frame's.
void end_fsr3_scene(Device& d) {
    const Device::Scene::Seen* now = scene_motion::camera_of_picture(d.scene.cameras);
    scene_motion::Camera cam;
    if (now && d.scene.had) cam = scene_motion::find_camera(d.scene.before, now->screen, now->clip, d.scene.width, d.scene.height);
    // The projections have the lens alone: a cut from one view to another
    // with the same lens is the game's camera's, which the draws' rows hold.
    if (now && cam.found && now->eye[15] != 0 && d.scene.eye_before[15] != 0) {
        float across = 0, down = 0, x = 0, y = 0, a = 0, b = 0;
        cam.cut = cam.cut || (scene_motion::pinhole(now->screen, &across, &down, &x, &y, &a, &b) &&
                              scene_motion::view_cut(d.scene.eye_before, now->eye, double(across), double(down), double(d.scene.width)));
    }
    d.scene.had = now != nullptr;
    if (now) d.scene.before = now->screen, d.scene.eye_before = now->eye;
    gfx::Renderer::SceneEnd e;
    e.camera = cam.found;
    e.cut = cam.cut;
    std::copy(cam.reproject.begin(), cam.reproject.end(), e.reproject);
    e.fov_y = cam.fov_y, e.near_plane = cam.near_plane, e.far_plane = cam.far_plane;
    e.after_clear = now && (now->draws - now->earlier) * 4 >= now->draws;
    static const bool trace = std::getenv("QILIN_FSR3_TRACE") != nullptr;
    if (trace) {
        std::string line = strf("qilin: FSR 3 frame %u: %zu camera matrices, the most drawn %u times%s%s; fov %.1f, planes %.2f to %.0f; %u draws moved on their own, %u of them before the depth was cleared",
                                d.swaps, d.scene.cameras.size(), now ? now->draws : 0u, cam.found ? "" : ", no motion", cam.cut ? ", a cut" : "",
                                double(cam.fov_y) * 57.29578, double(cam.near_plane), double(cam.far_plane), d.scene.moved, d.scene.moved_earlier);
        for (const auto& [key, seen] : d.scene.cameras) {
            float across = 0, down = 0, x = 0, y = 0, a = 0, b = 0;
            line += strf("; %s%u draws, %u since the depth was cleared", &seen == now ? "used: " : "", seen.draws, seen.draws - seen.earlier);
            if (scene_motion::pinhole(seen.screen, &across, &down, &x, &y, &a, &b)) line += strf(", lens %.2f %.2f, depth %.7g / (z - %.9g)", double(across), double(down), double(b), double(a));
        }
        std::fprintf(stderr, "%s\n", line.c_str());
    }
    d.renderer->end_scene(e);
}

// The 3D scene is all drawn: the effects over it, then FSR 3's work.
void end_scene(Device& d) {
    d.scene.ended = true;
    if (effects_on(d)) {
        static const bool trace = std::getenv("QILIN_EFFECTS_TRACE") != nullptr;
        if (trace)
            std::fprintf(stderr, "qilin: effects frame %u: %u solid draws, %u more after the first see-through one\n", d.swaps, d.scene.solid[0], d.scene.solid[1]);
        draw_scene_effects(d, true);
    }
    if (fsr3_here(d)) end_fsr3_scene(d);
}

// At a Swap: the scene ended if the HUD didn't end it.
void next_scene(Device& d) {
    if ((fsr3_here(d) || effects_on(d)) && d.scene.drawn && !d.scene.ended) end_scene(d);
    if (!d.scene.drawn || !fsr3_here(d)) d.scene.had = false;
    d.scene.cameras.clear();
    d.scene.occurrences.clear();
    d.scene.moved = d.scene.moved_earlier = 0;
    if (const uint32_t late = std::exchange(d.scene.late, 0))  // (what a scene ended too early leaves out)
        std::fprintf(stderr, "qilin: scene of frame %u: %u 3D draws after its end\n", d.swaps, late);
    if (d.swaps >= d.scene.swept + 600) {  // the draws not seen lately forgotten
        d.scene.swept = d.swaps;
        std::erase_if(d.scene.objects, [&](const auto& e) { return e.second.swap + 2 < d.swaps; });
    }
    d.scene.drawn = d.scene.ended = d.scene.occluded = d.scene.book = false;  // (look_for_book says the last again)
    d.scene.copies.clear();
    count_mixed(d);
    d.scene.mixed = std::exchange(d.scene.mixed_now, false);
}

// The vec4s of the vertex constants a draw writes its own values over, put
// back as the game's when it's done, however it ends: the screen's scale and
// offset (c-38, c-37), and for the fixed-function pipeline c0-c9 too.
class BorrowedConstants {
public:
    BorrowedConstants(Device& d, bool fixed_function) : at_(d.vs_constants), first_(fixed_function ? 10 : 0) {
        std::memcpy(screen_, at_ + 58 * 4, sizeof screen_);
        std::memcpy(first_ten_, at_, first_ * 16);
    }
    ~BorrowedConstants() {
        std::memcpy(at_ + 58 * 4, screen_, sizeof screen_);
        std::memcpy(at_, first_ten_, first_ * 16);
    }
    BorrowedConstants(const BorrowedConstants&) = delete;
    BorrowedConstants& operator=(const BorrowedConstants&) = delete;

private:
    float* at_;
    size_t first_;
    float screen_[2 * 4], first_ten_[10 * 4];
};
// The vertex uniforms' number, the draw's own values in them: the last
// draw's where the game changed no constant since and those are the same.
// (A fixed-function draw's c0-c9 are its own: it and the next have new ones.)
uint64_t name_vertex_uniforms(Device& d, bool fixed_function) {
    float own[4][4];
    std::memcpy(own[0], &d.vs_constants[58 * 4], 2 * 16);
    std::memcpy(own[2], &d.vs_constants[size_t(gfx::nv2a::kVsConstants) * 4], 2 * 16);
    const bool same = !d.vs_changed && !fixed_function && std::memcmp(own, d.vs_own, sizeof own) == 0;
    if (!same) d.vs_uniforms_id = next_uniforms_id(), std::memcpy(d.vs_own, own, sizeof own);
    d.vs_changed = fixed_function;
    if (gfx::check_uniforms()) {
        if (!same) d.vs_checked.assign(std::begin(d.vs_constants), std::end(d.vs_constants));
        else if (std::memcmp(d.vs_checked.data(), d.vs_constants, sizeof d.vs_constants) != 0)
            unmodelled("QILIN_CHECK_UNIFORMS", strf("the vertex constants of a draw in frame %u changed with no write seen", d.swaps));
    }
    return d.vs_uniforms_id;
}

// The device's words a draw takes that the state cache leaves to be read at
// every draw: the targets, the screen's scales and each stage's texture with
// its data.
std::array<uint32_t, 13> joinable_words(const rt::Context& c) {
    const uint32_t dev = g_device_storage;
    std::array<uint32_t, 13> w{ld(c, dev + host::device_offset(kDevRenderTarget)), ld(c, dev + host::device_offset(kDevDepth)),
                               ld(c, dev + host::device_offset(0x944)), ld(c, dev + host::device_offset(0x958)), ld(c, dev + host::device_offset(0x95C))};
    for (uint32_t stage = 0; stage < 4; ++stage) {
        const uint32_t tex = w[5 + 2 * stage] = ld(c, dev + host::device_offset(0xF78) + 4 * stage);
        if (tex) w[6 + 2 * stage] = ld(c, tex + 4);
    }
    return w;
}
// Fans of up to this many vertices go into the draw before.
constexpr uint32_t kJoinedMost = 64;

// QILIN_NO_DRAW=1, and scenes that play themselves (--play) with no frames
// dumped: nothing is drawn (clears and presents stay), nor made ready for it,
// so a slow test machine reaches the frame rates a fast one does. What the
// game reads back of a draw, the device's flags, is as after any.
bool draws_nothing(const Device& d) {
    static const bool asked = std::getenv("QILIN_NO_DRAW") != nullptr;
    return asked || (host::self_playing() && d.config.dump_dir.empty() && !flash_dir());
}
// A draw left out: true, and the device's flags as issue_draw leaves them.
bool left_out(rt::Context& c, Device& d) {
    if (!draws_nothing(d)) return false;
    d.joinable.on = false;
    st(c, g_device_storage + 8, ld(c, g_device_storage + 8) | 0x800u);
    return true;
}

void issue_draw(rt::Context& c, Device& d, const char* fn, uint32_t prim, Vertices&& v, std::vector<uint32_t> seq, bool indexed,
                const RawIndices& raw = {}) {
    d.joinable.on = false;
    st(c, g_device_storage + 8, ld(c, g_device_storage + 8) | 0x800u);
    if (!v.count || draws_nothing(d)) {
        t_spare_vertices = std::move(v), t_spare_sequence = std::move(seq);
        return;
    }
    // An attribute the vertices don't have reads the GPU's register for it:
    // the last value SetVertexData* wrote there (0, 0, 0, 1 if never written).
    for (uint32_t missing = d.attributes_written & ~v.mask & 0xFFFFu; missing; missing &= missing - 1) {
        const uint32_t n = uint32_t(std::countr_zero(missing));
        v.mask |= 1u << n;
        static const bool off = [] { const char* e = std::getenv("QILIN_NO_VERTEX_CACHE"); return e && *e == '1'; }();
        if (off) {
            v.attr[n].resize(size_t(v.count) * 4);
            for (uint32_t i = 0; i < v.count; ++i) std::copy_n(d.attribute_values[n], 4, &v.attr[n][size_t(i) * 4]);
            continue;
        }
        v.attr[n].assign(d.attribute_values[n], d.attribute_values[n] + 4);  // one value, for every vertex
        v.constant |= 1u << n;
    }
    const uint32_t dev = g_device_storage;
    auto rs = [&](uint32_t i) { return ld(c, g_render_state + 4 * i); };

    // The back buffer, or a texture the game renders into.
    const auto [target_w, target_h] = apply_target(c, d, fn);

    // The draw's state, translated (translate_state): one of the last
    // draws' translations when all it is made from is as it was then
    // (StateInputs; a run of draws of one material, one character's parts),
    // else made again. The textures are bound at every draw: they are the same kind
    // as before, but not necessarily the same, and their memory is tracked
    // on its own.
    StateCache& sc = state_cache(d);
    StateWords words;
    state_words(c, d, prim, v.mask, words);
    rt::check(mem(c), g_dirty_flags, kStateTablesBytes, 0);
    const uint8_t* tables = c.mem + g_dirty_flags;
    StateCache::Entry* kept = sc.find(words, tables);
    bool hit = kept != nullptr;
    if (hit) {
        const StageBinding b = bind_stage_textures(c, d, fn, kept->tr.cs.texture_modes, &kept->tr.binding);
        hit = b.same_shape(kept->tr.binding);
        if (hit) kept->tr.binding = b;
    }
    StateCache::Entry& state = kept ? *kept : sc.oldest();
    if (hit) {
        ++sc.hits;
        if (&state != &sc.entries[sc.last]) ++sc.earlier;
        if (check_state_cache()) {
            Translated fresh;
            translate_state(c, d, fn, prim, v, fresh);
            compare_translations(d, fn, sc, state.tr, fresh);
        }
    } else {
        ++sc.misses;
        state.valid = false;  // (none, should the translation stop)
        translate_state(c, d, fn, prim, v, state.tr);
        std::memcpy(state.in.tables, tables, sizeof state.in.tables);
        std::memcpy(&state.in.words, &words, sizeof words);
        state.valid = true;
    }
    state.used = sc.hits + sc.misses;
    sc.last = size_t(&state - sc.entries.data());
    static const bool stats = std::getenv("QILIN_DRAW_STATS") != nullptr;
    if (stats && (sc.hits + sc.misses) % 100000 == 0)
        std::fprintf(stderr, "qilin: state cache: %llu draws, %.1f%% translated as the one before, %.1f%% as one a little earlier%s\n", (unsigned long long)(sc.hits + sc.misses),
                     100.0 * double(sc.hits - sc.earlier) / double(sc.hits + sc.misses), 100.0 * double(sc.earlier) / double(sc.hits + sc.misses),
                     check_state_cache() ? strf(" (%llu checked, %llu differed)", (unsigned long long)sc.checked, (unsigned long long)sc.differed).c_str() : "");
    // The command is the translation's own, what's the draw's filled in
    // below: all of it, as the last draw's is still there.
    const Translated& tr = state.tr;
    gfx::DrawCmd& cmd = state.tr.cmd;
    for (uint32_t stage = 0; stage < 4; ++stage) cmd.textures[stage] = tr.binding.textures[stage], cmd.samplers[stage] = tr.binding.samplers[stage];
    const bool passthrough = tr.passthrough, fixed_function = tr.fixed_function;
    const gfx::nv2a::CombinerSetup& cs = tr.cs;

    // Vertex constants, with the viewport's and the renderer's own, where
    // the game's are kept: the renderer copies from there what the program
    // reads, and the game's values are put back after the draw.
    if (passthrough) passthrough_constants(c, d);
    static_assert(gfx::nv2a::kVsUniformVec4s == gfx::nv2a::kVsConstants + 2);
    const BorrowedConstants borrowed(d, fixed_function);
    float* const vsu = d.vs_constants;
    constexpr size_t kVsFloats = sizeof d.vs_constants / sizeof(float);
    std::fill_n(&vsu[size_t(gfx::nv2a::kVsConstants) * 4], 8, 0.0f);
    viewport_constants(c, &vsu[58 * 4], &vsu[59 * 4]);  // c-38, c-37
    if (fixed_function && (ld(c, g_dirty_flags) & 0x80000000u)) {
        // The title's composite (SetModelView), already to the screen: the
        // program's screen-space step only divides by w.
        for (int col = 0; col < 4; ++col)
            for (int row = 0; row < 4; ++row) vsu[size_t(col) * 4 + size_t(row)] = d.composite[row * 4 + col];
        for (int col = 0; col < 4; ++col)
            for (int row = 0; row < 4; ++row) vsu[16 + size_t(col) * 4 + size_t(row)] = d.model_view[row * 4 + col];
        const float one[4] = {1, 1, 1, 0}, zero[4] = {};
        std::copy_n(one, 4, &vsu[58 * 4]);
        std::copy_n(zero, 4, &vsu[59 * 4]);
    } else if (fixed_function) {
        composite_constants(c, vsu);  // c0-c3, and the model view in c4-c7 (the program's own constants aren't used)
    }
    if (prim == 1) {
        // The point size's constants (fixed_function_program): c8 the
        // attenuation (C, B, 0, A), c9 (viewport height × size, or the size,
        // minimum, maximum, 0); the screen uniform's w the size for programs
        // that don't write oPts.
        auto rf = [&](uint32_t i) { return std::bit_cast<float>(rs(i)); };
        const float vh = float(ld(c, dev + host::device_offset(kDevViewport) + 12));
        const float scale = rs(kRsPointScaleEnable) ? vh : 1.0f;
        const float c8[4] = {rf(kRsPointScaleC), rf(kRsPointScaleB), 0.0f, rf(kRsPointScaleA)};
        const float c9[4] = {scale * rf(kRsPointSize), rf(kRsPointSizeMin), std::min(rf(kRsPointSizeMax), 63.875f), 0.0f};
        if (fixed_function) std::copy_n(c8, 4, &vsu[8 * 4]), std::copy_n(c9, 4, &vsu[9 * 4]);
        vsu[gfx::nv2a::kVsScreen * 4 + 3] = rf(kRsPointSize);
    }
    const float zscale = std::bit_cast<float>(ld(c, dev + host::device_offset(0x944)));
    vsu[gfx::nv2a::kVsScreen * 4 + 0] = 2.0f / float(target_w);
    vsu[gfx::nv2a::kVsScreen * 4 + 1] = 2.0f / float(target_h);
    vsu[gfx::nv2a::kVsScreen * 4 + 2] = zscale > 0 ? 1.0f / zscale : 1.0f;
    vsu[gfx::nv2a::kVsPixels * 4] = float(d.target_scale ? d.target_scale : d.renderer->resolution_scale_y());
    vsu[gfx::nv2a::kVsPixels * 4 + 1] = 1.0f;  // the HUD's squeeze across, and the x it's about (flat_overlay)
    vsu[gfx::nv2a::kVsPixels * 4 + 2] = 0.0f;

    // Flat: placed by a position matrix with no perspective (the HUD, the
    // menus' and pages' pictures and text), and where on screen across.
    bool flat = false;
    float flat_x0 = 0, flat_x1 = 0, flat_y0 = 0, flat_y1 = 0;
    float flat_row = 0;  // a row of the target's pixels in the positions' own y; 0: not known
    // (Positions in the vertex arena are converted again for it: attr[0] is
    // then what an earlier draw left there, whose place, or memory past its
    // end, was taken for this one's.)
    const bool in_arena = v.arena[0] != gfx::DrawCmd::kNoArena;
    const bool placed = in_arena ? v.positions != nullptr : (v.mask & 1) && !v.attr[0].empty();
    if (const int* at = placed ? tr.position_at : nullptr; at && *at >= 0) {
        const float* m = &vsu[size_t(*at) * 4];  // the x row at m[0], the w row at m[12]
        if (m[12] == 0 && m[13] == 0 && m[14] == 0 && m[15] != 0) {
            const float sx = vsu[(96 - 38) * 4], ox = vsu[(96 - 37) * 4], sy = vsu[(96 - 38) * 4 + 1], oy = vsu[(96 - 37) * 4 + 1];
            thread_local Floats converted;
            if (in_arena) {
                converted.resize(size_t(v.count) * 4);
                convert_attribute_run(v.positions, v.position_stride, v.count, v.position_format, converted.data());
            }
            const Floats& positions = in_arena ? converted : v.attr[0];
            flat_x0 = flat_y0 = INFINITY, flat_x1 = flat_y1 = -INFINITY;
            for (uint32_t i = 0; i < v.count; ++i) {
                const float* p = &positions[(v.constant & 1) ? 0 : size_t(i) * 4];
                const float x = (p[0] * m[0] + p[1] * m[1] + p[2] * m[2] + p[3] * m[3]) * sx / (p[3] * m[15]) + ox;
                const float y = (p[0] * m[4] + p[1] * m[5] + p[2] * m[6] + p[3] * m[7]) * sy / (p[3] * m[15]) + oy;
                flat_x0 = std::min(flat_x0, x), flat_x1 = std::max(flat_x1, x);
                flat_y0 = std::min(flat_y0, y), flat_y1 = std::max(flat_y1, y);
            }
            flat = v.count > 0;
            if (m[1] == 0 && m[5] * sy != 0) flat_row = m[15] / (m[5] * sy);
        }
    }
    // Where across the frame there is a picture (Picture::beside).
    if (d.picture.beside > 0 && target_w && std::ranges::find(d.frame_buffers, ld(c, dev + host::device_offset(kDevRenderTarget))) != d.frame_buffers.end()) {
        const auto x = float(ld(c, dev + host::device_offset(kDevViewport))), w = float(ld(c, dev + host::device_offset(kDevViewport) + 8)), whole = float(target_w);
        // What is over a page has the whole frame to be in: a message's
        // letters, the face of who speaks. (The slime between scenes covers
        // it, flat; in a room its walls come first.) And a page's own
        // picture, taken to be turned, is drawn past both sides.
        const bool page = d.across.to > d.across.from && d.across.to - d.across.from < 0.99f;
        const bool over = w >= whole && (flat ? flat_x1 - flat_x0 < 0.9f * whole || (flat_x0 < -10 && flat_x1 > whole + 10) : page);
        if (!over) d.across.from = std::min(d.across.from, x / whole), d.across.to = std::max(d.across.to, (x + w) / whole);
    }
    // The HUD at its own shape on pictures wider than 4:3. The game lays its
    // 2D out in 640×480 and, for 16:9, lets the TV stretch it with the 3D;
    // what it draws flat across the whole frame (its menus and pages draw in
    // a 4:3 viewport of their own, already their shape) is squeezed back by
    // 4:3 over the picture's shape, about the screen's edge it's nearest (a
    // part within the left or right third, or one that begins there and is
    // long: hud::side_of) or its middle. Pictures across
    // the whole frame (videos, fades) stay as they are. A part is the line
    // it's on: the flat draws of this frame and the last that share its
    // height and sit within 3% of the frame's width of it, as the game draws
    // a line of text in pieces (the pause menu's "Chapter 1, Scene 9:
    // Basement" in three), which would otherwise each go their own way.
    const platform::Settings* hs = d.config.settings;
    //
    // Custom placement (the settings' hud_placement and hud_size): the HUD's corners (the
    // heart and the count) are moved, each corner's pieces together, to the
    // insets asked for from the screen's edges, squeezed about their own
    // side (hud::corner_placement), at any HUD setting but "stretched",
    // which only moves them.
    //
    // The pause menu's picture is grabbed for a page of the book, which is 4:3
    // whatever the screen's shape: there the game's own layout has its shape
    // already, and squeezed for the screen its words were half as wide.
    const bool on_page = flat && on_pause_page(c);
    const bool squeeze_hud = hud_squeeze(d) != 1 && !on_page;
    const bool custom_hud = hs && hs->hud_placement == platform::Settings::HudPlacement::Custom;
    hud::Offset hud_offset;
    float corner_size = 1;  // hud_size, for a corner's piece
    // The pieces are noted where nothing is moved too (4:3, stretched, the
    // pause menu's page): the first frame after a change of the settings had
    // none to go by, and each letter and each part of a corner went its own way.
    // Once the page is gone its own are no guide to the HUD's.
    if (squeeze_hud && !custom_hud && std::exchange(d.flat_of_page, false)) d.flat_before.clear(), d.flat_now.clear();
    if (flat && hs) {
        const uint32_t target = ld(c, dev + host::device_offset(kDevRenderTarget));
        const bool frame_buffer = std::find(d.frame_buffers.begin(), d.frame_buffers.end(), target) != d.frame_buffers.end();
        const float w = float(target_w);
        if (frame_buffer && ld(c, dev + host::device_offset(kDevViewport)) == 0 && ld(c, dev + host::device_offset(kDevViewport) + 8) == target_w && flat_x1 - flat_x0 < 0.9f * w) {
            const hud::Rect piece = {flat_x0, flat_x1, flat_y0, flat_y1};
            d.flat_now.push_back(piece);
            d.flat_of_page |= on_page && !custom_hud;
            if (squeeze_hud || custom_hud) {
                // (The pause menu's title reaches the clock beside it, which went to the middle with it as it flew off.)
                const bool in_play = d.hud_paused && hud::one_of(piece, d.flat_in_play, w);
                const hud::Rect line = in_play ? hud::line_of(piece, {d.flat_in_play}, w) : hud::line_of(piece, {d.flat_before, d.flat_now}, w);
                const int side = hs->hud == platform::Settings::Hud::Middle ? 0 : hud::side_of(line[0], line[1], w);
                const float k = squeeze_hud ? hud_squeeze(d) : 1.0f;
                float about = side < 0 ? 0.0f : side > 0 ? w : w * 0.5f;
                hud::Placement p;
                const float size = float(hs->hud_size) / 100.0f;
                if (custom_hud && hud::corner_placement(line, in_play ? d.flat_in_play : d.flat_before, w, float(target_h), k * size, hs->hud_inset_x,
                                                        hs->hud_inset_y, &p, size))
                    about = p.about, hud_offset = p.offset, corner_size = size;
                vsu[gfx::nv2a::kVsPixels * 4 + 1] = k * corner_size;
                vsu[gfx::nv2a::kVsPixels * 4 + 2] = about;
            }
        }
    }
    // The bat over the button to press is a model at a place in the frame's
    // pixels: left where it was it was beside its button, and as wide as the
    // picture. The buttons are a line across the middle and so go about it.
    if (!flat && drawing_screen_model()) {
        vsu[gfx::nv2a::kVsPixels * 4 + 1] = bat_squeeze(c, d);
        vsu[gfx::nv2a::kVsPixels * 4 + 2] = float(target_w) * 0.5f;
    }
    if (flat && hs && hs->show_sounds && ld(c, dev + host::device_offset(kDevViewport)) == 0 && ld(c, dev + host::device_offset(kDevViewport) + 8) == target_w &&
        flat_x1 - flat_x0 < 0.9f * float(target_w) && std::ranges::find(d.frame_buffers, ld(c, dev + host::device_offset(kDevRenderTarget))) != d.frame_buffers.end()) {
        const float k = vsu[gfx::nv2a::kVsPixels * 4 + 1], about = vsu[gfx::nv2a::kVsPixels * 4 + 2], w = float(target_w), h = float(target_h);
        const auto x = [&](float at) { return (about + (at - about) * k + hud_offset.x) / w; };
        const auto y = [&](float at) { return (at * corner_size + hud_offset.y) / h; };
        hud::add_to_corner({x(flat_x0), x(flat_x1), y(flat_y0), y(flat_y1)}, &d.hud_corners);
    }
    // A picture over the whole viewport reaches its edges at any render
    // resolution (hud::cover_edges); at the game's own it's the console's.
    if (flat && (d.renderer->resolution_scale_x() > 1 || d.renderer->resolution_scale_y() > 1)) {
        const auto side = [&](uint32_t at) { return float(ld(c, dev + host::device_offset(kDevViewport) + at)); };
        const float left = side(0), top = side(4), right = left + side(8), bottom = top + side(12);
        const bool shown = std::ranges::find(d.frame_buffers, ld(c, dev + host::device_offset(kDevRenderTarget))) != d.frame_buffers.end();
        if (shown && (hud::spans(flat_x0, flat_x1, left, right) || hud::spans(flat_y0, flat_y1, top, bottom))) {
            const hud::Cover across = vsu[gfx::nv2a::kVsPixels * 4 + 1] == 1 ? hud::cover_edges(flat_x0, flat_x1, left, right) : hud::Cover{};
            const hud::Cover down = corner_size == 1 ? hud::cover_edges(flat_y0, flat_y1, top, bottom) : hud::Cover{};
            vsu[58 * 4] *= across.scale, vsu[59 * 4] = vsu[59 * 4] * across.scale + across.offset;
            vsu[58 * 4 + 1] *= down.scale, vsu[59 * 4 + 1] = vsu[59 * 4 + 1] * down.scale + down.offset;
        }
    }
    if (corner_size != 1) {  // down: the screen's scale and offset (c-38, c-37); across: with the squeeze
        vsu[58 * 4 + 1] *= corner_size;
        vsu[59 * 4 + 1] *= corner_size;
    }
    if (hud_offset.x != 0 || hud_offset.y != 0) {
        // Programs apply c-37 after projection (a passthrough draw never gets
        // here: it has no projection to be flat by): moved there, before the
        // squeeze across, so the size is kept.
        float* offset = &vsu[59 * 4];
        offset[0] += hud_offset.x / vsu[gfx::nv2a::kVsPixels * 4 + 1];
        offset[1] += hud_offset.y;
    }

    // A panel's lines at a higher render resolution (hud::lines_across).
    if (prim == 2 && flat_row != 0 && vsu[gfx::nv2a::kVsPixels * 4] > 1 && !indexed && !raw.at && !(v.constant & 1) && cmd.cull == gfx::Cull::None &&
        cmd.line_width <= 1 && std::ranges::all_of(v.arena, [](uint32_t a) { return a == gfx::DrawCmd::kNoArena; }) &&
        hud::lines_across(v.attr[0].data(), v.count)) {
        const bool rounded = std::fabs(flat_row - 1) < 1e-3f && hud::rounded_ends(v.attr[0].data(), v.count);
        thread_local Floats rows;
        for (uint32_t bits = v.mask & ~v.constant & 0xFFFFu; bits; bits &= bits - 1) {
            const uint32_t n = uint32_t(std::countr_zero(bits));
            rows.resize(size_t(v.count) * (rounded ? 8 * hud::kRoundSteps : 8));
            if (rounded) hud::round_rows(v.attr[n].data(), v.count, n == 0, rows.data());
            else hud::rows_of_lines(v.attr[n].data(), v.count, n ? 0.0f : flat_row, rows.data());
            std::swap(v.attr[n], rows);
        }
        v.count *= rounded ? 2 * hud::kRoundSteps : 2, prim = 8;
        seq.resize(v.count);
        std::iota(seq.begin(), seq.end(), 0u);
    }
    cmd.primitive = convert_primitive(fn, prim, seq, indexed);
    for (uint32_t gone = cmd.inputs & ~v.mask; gone; gone &= gone - 1) {
        const uint32_t n = uint32_t(std::countr_zero(gone));
        cmd.attributes[n] = nullptr, cmd.arena[n] = gfx::DrawCmd::kNoArena;
    }
    cmd.inputs = v.mask;
    cmd.vertex_count = v.count;
    for (uint32_t bits = v.mask & 0xFFFFu; bits; bits &= bits - 1) {
        const uint32_t n = uint32_t(std::countr_zero(bits));
        cmd.attributes[n] = v.attr[n].data();
        cmd.arena[n] = v.arena[n];
    }
    cmd.constant_inputs = v.constant & v.mask;
    cmd.indices = nullptr, cmd.indices_u16 = nullptr, cmd.index_count = 0, cmd.base_vertex = 0;
    if (raw.at) cmd.indices_u16 = raw.at, cmd.index_count = raw.count, cmd.base_vertex = raw.base_vertex;
    else if (indexed) cmd.indices = seq.data(), cmd.index_count = uint32_t(seq.size());
    cmd.vs_uniforms = vsu, cmd.vs_uniforms_before = nullptr, cmd.after_scene = false;
    cmd.vs_uniforms_id = name_vertex_uniforms(d, fixed_function);
    cmd.fs_uniforms = tr.fsu.data();
    if (trace_draws(d)) {
        const uint32_t zenable = rs(kRsZEnable), cw = rs(kRsColorWriteEnable), cull = rs(kRsCullMode);
        std::string t;
        for (uint32_t stage = 0; stage < 4; ++stage)
            if (const uint32_t tex = ld(c, dev + host::device_offset(0xF78) + 4 * stage); tex && cmd.textures[stage])
                t += strf(" t%u=%08X/%x", stage, ld(c, tex + 4), (ld(c, tex + 12) >> 8) & 0xFF);
        const uint32_t target = ld(c, dev + host::device_offset(kDevRenderTarget)), depth = ld(c, dev + host::device_offset(kDevDepth));
        const std::string line =
            strf("draw %u %s rt=%08X zs=%08X %ux%u vp=%d,%d %ux%u prim=%u n=%u %s%s blend=%u %x/%x/%x z=%u/%u/%x st=%u zb=%u cw=%08X a=%u/%u "
                 "cull=%x modes=%x c0=%08X/%08X vs=%08X%s\n",
                 d.swaps, fn, ld(c, target + 4), depth ? ld(c, depth + 4) : 0u, target_w, target_h, cmd.scissor.x, cmd.scissor.y,
                 cmd.scissor.w, cmd.scissor.h, prim, v.count, passthrough ? "xyzrhw" : fixed_function ? "ff" : "prog", t.c_str(),
                 rs(kRsAlphaBlendEnable), rs(kRsSrcBlend), rs(kRsDestBlend), rs(kRsBlendOp), zenable, rs(kRsZWriteEnable), rs(kRsZFunc),
                 rs(kRsStencilEnable), ld(c, g_render_state + 4 * kRsZBias), cw, rs(kRsAlphaTestEnable), rs(kRsAlphaRef), cull, cs.texture_modes,
                 rs(kRsPsRgbInputs), rs(kRsPsRgbOutputs), ld(c, dev + host::device_offset(kDevVertexShader)),
                 ((flat ? strf(" flat=%.6g..%.6g,%.6g..%.6g", double(flat_x0), double(flat_x1), double(flat_y0), double(flat_y1)) : std::string()) +
                  (cmd.depth_bias != 0 || cmd.depth_slope != 0 ? strf(" bias=%g/%g", double(cmd.depth_bias), double(cmd.depth_slope)) : "") +
                  (cmd.floor_projection ? strf(" floor-projection=%u", d.floor_projections) : ""))
                     .c_str());
        const bool shown = !(is_character_shadow(cmd, cs) && words.shadow_strength == 0) && !floor_projections_off();
        if (cmd.floor_projection && shown) ++d.floor_projections;  // (only what the renderer gets has a "recorded" line)
        // A capture has every draw of its first frame, and of the others
        // those that draw into a texture, sample one the game draws into, or
        // have a depth bias (the shadows, the effects), with their details:
        // a whole frame's details are 4 MB.
        bool noteworthy = true;
        if (g_capture.log) {
            noteworthy = ld(c, g_render_state + 4 * kRsZBias) != 0 || std::ranges::find(d.frame_buffers, target) == d.frame_buffers.end();
            for (uint32_t stage = 0; stage < 4 && !noteworthy; ++stage)
                for (const auto& [addr, tt] : d.targets)
                    if (cmd.textures[stage] && tt.texture.id == cmd.textures[stage]) noteworthy = true;
        }
        if (noteworthy || d.swaps + kCaptureFrames == g_capture.until) trace_line(line);
        // QILIN_TRACE_DETAIL=1: each logged draw's stencil, alpha test, combiners and positions too.
        static const bool detail = std::getenv("QILIN_TRACE_DETAIL") != nullptr;
        if (g_capture.log ? noteworthy : (detail && trace_wanted(line))) {
            std::string x = strf("  stencil f=%u ref=%u mask=%x/%x ops=%u/%u/%u alpha f=%u ref=%u combiners=%u final=%08X/%08X modes=%x in=%x dot=%x\n",
                                 rs(kRsStencilFunc), rs(kRsStencilRef), rs(kRsStencilMask), rs(kRsStencilWriteMask), rs(kRsStencilFail),
                                 rs(kRsStencilZFail), rs(kRsStencilPass), rs(kRsAlphaFunc), rs(kRsAlphaRef), cs.combiner_count, cs.final_abcd,
                                 cs.final_efgh, cs.texture_modes, cs.input_texture, cs.dot_mapping);
            for (uint32_t i = 0; i < 8 && i < (cs.combiner_count & 0xFF); ++i)
                x += strf("  stage %u rgb %08X>%08X alpha %08X>%08X c0=%08X c1=%08X\n", i, cs.rgb_inputs[i], cs.rgb_outputs[i], cs.alpha_inputs[i],
                          cs.alpha_outputs[i], rs(kRsPsConstant0 + i), rs(kRsPsConstant1 + i));
            if (g_capture.log) {  // the program's first constants and the viewport's (c-38, c-37)
                for (int k : {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, -38, -37}) {
                    const float* q = cmd.vs_uniforms + size_t(96 + k) * 4;
                    x += strf("%sc%d=(%.9g %.9g %.9g %.9g)", k % 4 == 0 || k == -38 ? "\n  " : " ", k, double(q[0]), double(q[1]), double(q[2]), double(q[3]));
                }
                x += "\n";
            }
            for (uint32_t i = 0; i < v.count && i < 4; ++i) {
                x += strf("  v%u", i);
                for (uint32_t n = 0; n < 16; ++n)
                    if ((v.mask & (1u << n)) && v.attr[n].size() >= ((v.constant & (1u << n)) ? 0 : i * 4) + 4) {  // not those in the arena
                        const float* a = v.attr[n].data() + ((v.constant & (1u << n)) ? 0 : i * 4);
                        x += strf(" a%u=(%.7g %.7g %.7g %.7g)", n, a[0], a[1], a[2], a[3]);
                    }
                x += "\n";
            }
            std::fputs(x.c_str(), g_capture.log ? g_capture.log : stderr);
        }
        const std::string capture_dir = g_capture.log ? qilin::utf8_path(g_capture.dir) : std::string();
        if (const char* dir = g_capture.log ? capture_dir.c_str() : std::getenv("QILIN_TRACE_DUMP");
            dir && *dir && !g_capture.quiet(d.swaps) && (g_capture.log || trace_wanted(line))) {
            static uint32_t n = 0;
            for (uint32_t stage = 0; stage < 4; ++stage)
                for (const auto& [addr, tt] : d.targets)
                    if (cmd.textures[stage] && tt.texture.id == cmd.textures[stage]) {
                        if (g_capture.log) {  // once for each state of the target, and not without end
                            if (g_capture.dumped[addr] == g_capture.version[addr] + 1 || g_capture.files >= 400) continue;
                            g_capture.dumped[addr] = g_capture.version[addr] + 1, ++g_capture.files;
                            std::fprintf(g_capture.log, "  target %08X as %u_%04u_%08X.pam\n", addr, d.swaps, n, addr);
                        }
                        const gfx::Image im = d.renderer->read_render_target(tt.texture.id);
                        const std::string pam = strf("%s/%u_%04u_%08X.pam", dir, d.swaps, n++, addr);  // UTF-8
                        bool written = false;
                        if (FILE* f = qilin::open_file(qilin::native_path(pam), "wb")) {
                            std::fprintf(f, "P7\nWIDTH %u\nHEIGHT %u\nDEPTH 4\nMAXVAL 255\nTUPLTYPE RGB_ALPHA\nENDHDR\n", im.width, im.height);
                            written = std::fwrite(im.rgba.data(), 1, im.rgba.size(), f) == im.rgba.size();
                            if (std::fclose(f) != 0) written = false;
                        }
                        if (!written) g_capture.incomplete = true;
                    }
        }
    }
    uint32_t *camera_draws = nullptr, *solid_draws = nullptr;  // the scene's counts this draw is in, for the fans that join it
    // The 3D scene (FSR 3's, and the optional effects'): the 3D draws into
    // the back buffer (depth tested, not flat), each program's camera matrix
    // counted (with the screen's), until the HUD's first draw after them
    // ends it (scene_motion::ends_scene).
    if (!d.scene.drawn && !d.scene.ended && (d.picture.occlusion > 0 || d.picture.glow > 0)) look_for_book(c, d);
    if ((fsr3_here(d) || effects_on(d)) && !d.scene.ended &&
        std::find(d.frame_buffers.begin(), d.frame_buffers.end(), ld(c, dev + host::device_offset(kDevRenderTarget))) != d.frame_buffers.end()) {
        if (!flat && !passthrough && cmd.depth_test) {
            if (const int* at = tr.camera_at; at && *at >= 0) {
                const float* m = &vsu[size_t(*at) * 4];
                const float depth_scale = zscale > 0 ? 1.0f / zscale : 1.0f;
                uint64_t key = 0xcbf29ce484222325ull;
                auto mix = [&](const float* f, int n) {
                    for (int k = 0; k < n; ++k) key = (key ^ std::bit_cast<uint32_t>(f[k])) * 0x100000001b3ull;
                };
                mix(m, 16), mix(&vsu[58 * 4], 3), mix(&vsu[59 * 4], 3), mix(&depth_scale, 1);
                Device::Scene::Seen& seen = d.scene.cameras[key];
                camera_draws = &seen.draws;
                if (!seen.draws++) {
                    for (int k = 0; k < 16; ++k) seen.clip[size_t(k)] = m[k];
                    seen.screen = scene_motion::screen_matrix(m, &vsu[58 * 4], &vsu[59 * 4], depth_scale);
                    seen.view = cmd.scissor;
                    if (fsr3_here(d) && !host::japan_layout()) {
                        const rt::Mem memory = mem(c);
                        if (const host::ScreenPlaces places(memory); places.known()) seen.eye = places.view();
                    }
                }
            }
            if (const int* at = tr.camera_at; at && *at >= 0 && fsr3_here(d)) {
                // Moved on its own: a uniform it reads differs from last
                // frame's at the same draw, other than the camera's and the screen's.
                uint64_t id = 0xcbf29ce484222325ull;
                for (const uint64_t part : {cmd.vs_key, uint64_t(cmd.primitive), uint64_t(cmd.vertex_count), uint64_t(cmd.index_count),
                                         uint64_t(uintptr_t(cmd.indices_u16)), uint64_t(cmd.arena[0]), uint64_t(cmd.textures[0])})
                    id = (id ^ part) * 0x100000001b3ull;
                id = (id ^ d.scene.occurrences[id]++) * 0x100000001b3ull;
                auto [mk, fresh] = d.scene.masks.try_emplace(cmd.vs_key);
                if (fresh) {
                    mk->second.read = gfx::vs_uniforms_read(cmd.vs_program);
                    std::array<uint64_t, 4>& cmp = mk->second.compared;
                    cmp = cmd.vs_program ? scene_motion::position_constants(*cmd.vs_program) : mk->second.read;
                    for (const int row : {*at, *at + 1, *at + 2, *at + 3, 58, 59, int(gfx::nv2a::kVsScreen), int(gfx::nv2a::kVsPixels)})
                        cmp[size_t(row) / 64] &= ~(uint64_t(1) << (row % 64));
                }
                const Device::Scene::Masks& masks = mk->second;
                // Runs of a mask's vec4s, as float offsets into the uniforms.
                auto runs = [&](const std::array<uint64_t, 4>& mask, auto&& each) {
                    for (uint32_t w = 0; w < 4; ++w)
                        for (uint64_t bits = mask[w]; bits;) {
                            const uint32_t lo = uint32_t(std::countr_zero(bits)), n = uint32_t(std::countr_one(bits >> lo));
                            bits = lo + n >= 64 ? 0 : bits & ~((uint64_t(1) << (lo + n)) - 1);
                            const size_t from = (size_t(w) * 64 + lo) * 4, to = std::min(kVsFloats, from + size_t(n) * 4);
                            if (from < to && !each(from, to)) return;
                        }
                };
                Device::Scene::Object& o = d.scene.objects[id];
                if (o.swap != d.swaps) {
                    if (o.swap + 1 == d.swaps) std::swap(o.now, o.before);
                    else o.before.clear();
                    // Only what the program reads (the renderer looks at no more).
                    o.now.resize(kVsFloats);
                    runs(masks.read, [&](size_t from, size_t to) {
                        std::memcpy(&o.now[from], &vsu[from], (to - from) * sizeof(float));
                        return true;
                    });
                    o.swap = d.swaps;
                    // By runs of the vec4s compared, the bytes first (most are
                    // the same), then each float's change against its size
                    // (rows the game builds again each frame differ in the last bits).
                    bool moved = false;
                    if (o.before.size() == kVsFloats)
                        runs(masks.compared, [&](size_t from, size_t to) {
                            if (std::memcmp(&o.before[from], &vsu[from], (to - from) * sizeof(float)) == 0) return true;
                            for (size_t k = from; k < to; ++k) {
                                const float was = o.before[k], is = vsu[k], change = std::fabs(was - is);
                                if (change > 1e-5f && change > 1e-5f * std::max(std::fabs(was), std::fabs(is))) return !(moved = true);
                            }
                            return true;
                        });
                    if (moved) cmd.vs_uniforms_before = o.before.data(), ++d.scene.moved;
                }
            }
            d.scene.width = float(target_w), d.scene.height = float(target_h);
            // Smoke, flames and glints, which write no depth, come after all
            // that's solid: the occlusion is drawn before the first of them.
            if (cmd.blend && !cmd.depth_write && !cmd.floor_projection && !std::exchange(d.scene.smoke, true) && d.picture.occlusion > 0 && !d.scene.mixed)
                draw_scene_effects(d, false);
            d.scene.solid[d.scene.smoke] += cmd.depth_write;
            if (cmd.depth_write) solid_draws = &d.scene.solid[d.scene.smoke];
            d.scene.drawn = true;
        } else if (const auto darkens = [&] {  // (nothing of its own, what is there times a picture drawn by the game)
                       return cmd.blend && cmd.src_color == gfx::BlendFactor::Zero && cmd.dst_color == gfx::BlendFactor::SrcColor && !cmd.depth_test && cmd.textures[0] &&
                              std::ranges::any_of(d.targets, [&](const auto& t) { return t.second.texture.id == cmd.textures[0]; });
                   };
                   d.scene.drawn && scene_motion::ends_scene(flat, passthrough, cmd.depth_test, cmd.stencil_test, cs.texture_modes, darkens())) {
            if (scene_trace())  // (what ends it too early is found by this)
                std::fprintf(stderr, "qilin: scene of frame %u: ended after %u solid draws by one of type %u with %u vertices: flat %d, on the screen %d, depth tested %d written %d, blended %d, colour mask %X, modes %X\n",
                             d.swaps, d.scene.solid[0] + d.scene.solid[1], prim, v.count, flat, passthrough, cmd.depth_test, cmd.depth_write, cmd.blend, cmd.write_mask, cs.texture_modes);
            end_scene(d);
            copy_again(d);
        }
        d.scene.copies.clear();  // (one with more of the room drawn after it is of the room so far: a thing seen through)
    } else if ((fsr3_here(d) || scene_trace()) && d.scene.ended && !flat && !passthrough && cmd.depth_test &&
               std::find(d.frame_buffers.begin(), d.frame_buffers.end(), ld(c, dev + host::device_offset(kDevRenderTarget))) != d.frame_buffers.end()) {
        // Upscaling, it's tested against the scene's depth enlarged.
        cmd.after_scene = fsr3_here(d);
        d.scene.late += scene_trace();
        // (A floor drawn again lies on one drawn at the render size and jittered.)
        if (static bool said = false; fsr3_here(d) && cmd.floor_projection && !std::exchange(said, true))
            std::fprintf(stderr, "qilin: FSR 3: a shadow drawn after the scene ended (swap %u): it can flicker or be cut off with FSR 3 on\n", d.swaps);
    }
    if (d.packs.sharpening()) {
        // (target_scale: into a silhouette's image. A room drawn into a page's picture shows its surfaces as ever.)
        note_texture_uses(d, tr.binding, cmd, !flat && !passthrough && cmd.depth_test && cmd.depth_write, cmd.floor_projection || d.target_scale != 0);
    }
    const bool character_shadow = is_character_shadow(cmd, cs);
    if (character_shadow) note_shadow_draw(d, cmd, cs);
    // Into a texture whose edges hold 0 so far: whether they still will, and
    // where in it the draw is. (Only the fixed-function draws the pictures of
    // webs and curtains are made of: no fan joins those.)
    cmd.covers = {};
    Device::TargetTexture* into = nullptr;
    bool still_empty = false;
    if (!d.targets.empty()) {
        if (auto target = d.targets.find(ld(c, ld(c, dev + host::device_offset(kDevRenderTarget)) + 4)); target != d.targets.end()) into = &target->second;
        still_empty = into && into->texture.empty_edges && fixed_function && !flat && prim >= 5 && tr.position_at && *tr.position_at >= 0 && !in_arena &&
                      !(v.constant & 1) &&
                      stays_inside(&vsu[size_t(*tr.position_at) * 4], &vsu[58 * 4], &vsu[59 * 4], v.attr[0], v.count, target_w, target_h, cmd.covers);
    }
    // At strength 0 nothing of it would be seen, and it writes no depth.
    if (!(character_shadow && words.shadow_strength == 0)) {
        if (flat && d.config.settings && d.config.settings->smooth_hud && enlarges_softly(cmd, cs)) {
            gfx::DrawCmd smooth = cmd;  // (the translation's stay as they are)
            gfx::nv2a::CombinerSetup setup = cs;
            set_shadow_shader(d, gfx::nv2a::kFlatSmooth, smooth, setup);
            d.renderer->draw(smooth);
        } else if (!cmd.floor_projection || floor_projections_shown().empty()) {
            // (Whole in a trace, whose lines count them.)
            if (!cmd.floor_projection || trace_draws(d) || cut_floor(d, cmd, v, tr)) d.renderer->draw(cmd);
        } else {
            gfx::DrawCmd shown = cmd;  // (the translation's stays as it is)
            if (show_floor_projection(shown)) d.renderer->draw(shown);
        }
        // Whether the next fan may go into it (join_fan): a fan of the 3D
        // scene, nothing of which is worked out from the draw's own vertices
        // or logged by draws (a capture), or followed from frame to frame by
        // them (FSR 3: small spots of its picture differed). What the effects
        // count, a fan that joins counts too.
        static const bool apart = std::getenv("QILIN_NO_JOINED_DRAWS") != nullptr || std::getenv("QILIN_NO_VERTEX_CACHE") != nullptr;
        if (prim == 7 && !apart && d.renderer->extends() && !flat && !passthrough && !fixed_function && !character_shadow && !cmd.floor_projection && !fsr3_here(d) &&
            !trace_draws(d) && !check_state_cache() && std::ranges::none_of(tr.binding.t, [](const auto* t) { return t && t->palettized; }))
            d.joinable = {true, d.swaps, d.memory_epoch, d.attribute_writes, d.track.gen, d.vertex_epoch, v.constant, joinable_words(c), camera_draws, solid_draws};
        if (cmd.write_mask && into) {
            into->guest_current = false;
            if (!d.scene.copies.empty()) std::erase_if(d.scene.copies, [&](const auto& k) { return k.target == into->texture.id; });
            into->texture.empty_edges = still_empty;
        }
    }
    t_spare_vertices = std::move(v);
    t_spare_sequence = std::move(seq);
}

std::vector<uint32_t> identity_sequence(uint32_t n) {
    std::vector<uint32_t> s = take_sequence(n);
    for (uint32_t i = 0; i < n; ++i) s[i] = i;
    return s;
}

// VOID D3DDevice_DrawVertices(D3DPRIMITIVETYPE, UINT StartVertex, UINT VertexCount)
void draw_vertices(rt::Context& c) {
    const char* fn = "D3DDevice_DrawVertices";
    Device& d = device(fn);
    const uint32_t primitive = arg(c, 0), start = arg(c, 1), count = arg(c, 2);
    consume_dirty_state(c, 0);
    if (left_out(c, d)) return ret(c, c.eax, 12);
    // (The sequence only for the primitives convert_primitive makes lists of.)
    const bool as_they_are = primitive == 1 || primitive == 2 || primitive == 4 || primitive == 5 || primitive == 6;
    issue_draw(c, d, fn, primitive, vertex_arrays(c, fn, 0, start, count), identity_sequence(as_they_are ? 0 : count), false);
    ret(c, c.eax, 12);
}

// VOID D3DDevice_DrawVerticesUP(D3DPRIMITIVETYPE, UINT VertexCount,
//     CONST void* pVertexStreamZeroData, UINT VertexStreamZeroStride): vertices
// from the caller's memory, which the original (0x1727B0) copies into the
// push buffer as inline vertices, each attribute from its slot's offset in
// the caller's vertex (the stream isn't read). Its state flush (0x179BC0)
// is the ordinary one (dirty flags left & 0xC0000070), then the inline
// layout: 0x20 off, 0x10 and 0x40 on, so the next ordinary draw sends the
// stream layout and base vertex again. The device's own copy of that layout
// (+0xBB8 on) only serves the original's copying, which this replaces.
void draw_vertices_up(rt::Context& c) {
    const char* fn = "D3DDevice_DrawVerticesUP";
    Device& d = device(fn);
    const uint32_t primitive = arg(c, 0), count = arg(c, 1), data = arg(c, 2), stride = arg(c, 3);
    uint32_t dirty = ld(c, g_dirty_flags);
    if (dirty & 0x3FFFFF8Fu) dirty &= 0xC0000070u;
    if (dirty & 0x20u) dirty = (dirty & ~0x20u) | 0x50u;
    st(c, g_dirty_flags, dirty);
    Vertices v = take_vertices();
    v.count = count;
    const auto& sl = slots(c, fn);
    for (uint32_t n = 0; n < 16; ++n) {
        if (!sl[n].bytes) continue;
        v.mask |= 1u << n;
        if (!count) {
            v.attr[n].clear();
            continue;
        }
        // Checked whole, then read in place (as vertex_arrays).
        const uint32_t at = data + sl[n].offset;
        const uint64_t span = uint64_t(stride) * (count - 1) + sl[n].bytes;
        if (uint64_t(at) + span > 0x100000000ull) unmodelled(fn, strf("vertex attribute %u runs past 4 GB", n));
        rt::check(mem(c), at, span, 0);
        v.attr[n].resize(size_t(count) * 4);
        convert_attribute_run(mem(c).base + at, stride, count, sl[n].format, v.attr[n].data());
    }
    issue_draw(c, d, fn, primitive, std::move(v), identity_sequence(count), false);
    const uint32_t flags = ld(c, g_device_storage + 8);
    st(c, g_device_storage + 8, flags & ~0x1800u);
    if (flags & 0x1000u) unmodelled(fn, "the device's flag 0x1000 (a kick-off the original makes after the draw)");
    ret(c, c.eax, 16);
}

// VOID D3DDevice_DrawIndexedVertices(D3DPRIMITIVETYPE, UINT VertexCount, CONST WORD* pIndexData):
// relative to the base vertex index SetIndices left at +0x1C.
// The lowest and highest of n 16-bit indices (unaligned) into lo and hi,
// eight at a time where the host has vectors (the compiler left the plain
// loop scalar: a fiftieth of the runtime's time).
void index_bounds(const uint8_t* src, uint32_t n, uint32_t& lo, uint32_t& hi) {
    uint32_t k = 0;
#if defined(QILIN_MMX_SSE2)
    if (n >= 8) {
        // Unsigned through signed: the top bit flipped.
        const __m128i flip = _mm_set1_epi16(INT16_MIN);
        __m128i vlo = _mm_set1_epi16(0x7FFF), vhi = _mm_set1_epi16(INT16_MIN);
        for (; k + 8 <= n; k += 8) {
            const __m128i x = _mm_xor_si128(_mm_loadu_si128(reinterpret_cast<const __m128i*>(src + 2 * size_t(k))), flip);
            vlo = _mm_min_epi16(vlo, x), vhi = _mm_max_epi16(vhi, x);
        }
        alignas(16) uint16_t l[8], h[8];
        _mm_store_si128(reinterpret_cast<__m128i*>(l), _mm_xor_si128(vlo, flip));
        _mm_store_si128(reinterpret_cast<__m128i*>(h), _mm_xor_si128(vhi, flip));
        for (int i = 0; i < 8; ++i) lo = std::min<uint32_t>(lo, l[i]), hi = std::max<uint32_t>(hi, h[i]);
    }
#elif defined(QILIN_MMX_NEON)
    if (n >= 8) {
        uint16x8_t vlo = vdupq_n_u16(0xFFFF), vhi = vdupq_n_u16(0);
        for (; k + 8 <= n; k += 8) {
            uint16_t w[8];
            std::memcpy(w, src + 2 * size_t(k), 16);
            const uint16x8_t x = vld1q_u16(w);
            vlo = vminq_u16(vlo, x), vhi = vmaxq_u16(vhi, x);
        }
        lo = std::min<uint32_t>(lo, vminvq_u16(vlo)), hi = std::max<uint32_t>(hi, vmaxvq_u16(vhi));
    }
#endif
    for (; k < n; ++k) {
        uint16_t i;
        std::memcpy(&i, src + 2 * size_t(k), 2);
        lo = std::min<uint32_t>(lo, i), hi = std::max<uint32_t>(hi, i);
    }
}

// A fan drawn with all that the draw before it was, added to that draw
// (Renderer::extend). The game draws much of a room as fans of about five
// vertices, one call each and hundreds in a row with nothing changed between
// them: half of a fight's draws. All that issue_draw reads is compared here,
// or what counts its changes, and the vertices are converted straight into
// the draw. False for a fan to be drawn on its own.
bool join_fan(rt::Context& c, Device& d, const char* fn, uint32_t first, uint32_t vertices, const uint8_t* indices, uint32_t lo, uint32_t count) {
    const Device::Joinable& j = d.joinable;
    if (!j.on || count < 3 || vertices > kJoinedMost || j.swap != d.swaps || j.memory_epoch != d.memory_epoch || j.gen != d.track.gen ||
        j.vertex_epoch != d.vertex_epoch || j.attribute_writes != d.attribute_writes || d.vs_changed || !d.cpu_frames.empty() ||
        c.fs_base != d.track.draw_thread || (ld(c, g_dirty_flags) & 0x40000000u) || joinable_words(c) != j.words)
        return false;
    const VertexLayout& vl = vertex_layout(c, fn);
    uint32_t fed = 0;
    for (uint32_t streams = vl.used; streams; streams &= streams - 1) fed |= vl.streams[size_t(std::countr_zero(streams))].slots;
    const uint32_t constant = d.attributes_written & ~fed & 0xFFFFu;
    if (constant != j.constant) return false;
    const StateCache& sc = state_cache(d);
    const StateCache::Entry& last = sc.entries[sc.last];
    StateWords words;
    state_words(c, d, 7, fed | constant, words);
    rt::check(mem(c), g_dirty_flags, kStateTablesBytes, 0);
    if (!last.valid || std::memcmp(&last.in.words, &words, sizeof words) != 0 || std::memcmp(last.in.tables, c.mem + g_dirty_flags, sizeof last.in.tables) != 0)
        return false;
    // Where each attribute is read, all of it checked before any is taken.
    uint32_t at[16], strides[16];
    for (uint32_t bits = fed; bits; bits &= bits - 1) {
        const uint32_t n = uint32_t(std::countr_zero(bits)), entry = g_stream_table + 12 * vl.slots[n].stream;
        const uint32_t vb = ld(c, entry + 8);
        if (!vb) return false;  // (vertex_arrays says what is wrong)
        strides[n] = ld(c, entry);
        at[n] = ld(c, vb + 4) + ld(c, entry + 4) + strides[n] * first + vl.slots[n].offset;
        const uint64_t span = uint64_t(strides[n]) * (vertices - 1) + vl.slots[n].bytes;
        if (uint64_t(at[n]) + span > 0x100000000ull) return false;
        rt::check(mem(c), at[n], span, 0);
    }
    gfx::Renderer::Room room;
    if (!d.renderer->extend(vertices, 3 * (count - 2), room)) return false;
    for (uint32_t bits = fed; bits; bits &= bits - 1) {
        const uint32_t n = uint32_t(std::countr_zero(bits));
        convert_attribute_run(mem(c).base + at[n], strides[n], vertices, vl.slots[n].format, room.attributes[n]);
    }
    // The fan's triangles as convert_primitive makes them.
    const auto index = [&](uint32_t k) {
        uint16_t i;
        std::memcpy(&i, indices + 2 * size_t(k), 2);
        return room.first + i - lo;
    };
    uint32_t* out = room.indices;
    const uint32_t hub = index(0);
    for (uint32_t k = 1; k + 1 < count; ++k) *out++ = hub, *out++ = index(k), *out++ = index(k + 1);
    if (j.camera_draws) ++*j.camera_draws;
    if (j.solid) ++*j.solid;
    st(c, g_device_storage + 8, ld(c, g_device_storage + 8) | 0x800u);
    return true;
}

void draw_indexed_vertices(rt::Context& c) {
    const char* fn = "D3DDevice_DrawIndexedVertices";
    Device& d = device(fn);
    const uint32_t primitive = arg(c, 0), count = arg(c, 1), index_data = arg(c, 2);
    const uint32_t base = ld(c, g_device_storage + 0x1C);
    consume_dirty_state(c, base);
    if (left_out(c, d)) return ret(c, c.eax, 12);
    // The whole list checked once, then read in place for its bounds (a
    // plain loop the compiler vectorises).
    rt::check(mem(c), index_data, uint64_t(count) * 2, 0);
    const uint8_t* src = mem(c).base + index_data;
    uint32_t lo = 0xFFFF, hi = 0;
    index_bounds(src, count, lo, hi);
    if (!count) lo = hi = 0;
    if (primitive == 7 && join_fan(c, d, fn, base + lo, hi - lo + 1, src, lo, count)) return ret(c, c.eax, 12);
    // The vertices from the lowest index on. Points, lines, line strips,
    // triangle lists and strips take the game's indices as they are, the
    // lowest taken off by the draw's base vertex (half the bytes into the
    // renderer's ring, and no pass over them here); the rest are made lists
    // (convert_primitive) from the indices less the lowest.
    const bool as_they_are = primitive == 1 || primitive == 2 || primitive == 4 || primitive == 5 || primitive == 6;
    std::vector<uint32_t> indices = take_sequence(as_they_are ? 0 : count);
    if (!as_they_are) {
        for (uint32_t k = 0; k < count; ++k) {
            uint16_t i;
            std::memcpy(&i, src + 2 * k, 2);
            indices[k] = uint32_t(i) - lo;
        }
    }
    RawIndices raw;
    if (as_they_are && count) raw = {src, count, -int32_t(lo)};
    issue_draw(c, d, fn, primitive, vertex_arrays(c, fn, base, lo, count ? hi - lo + 1 : 0), std::move(indices), true, raw);
    ret(c, c.eax, 12);
}

// ------------------------------------------------- the game's push-buffer writes
// D3DDevice_BeginPush(Count) returns room for Count dwords of raw NV2A
// methods, which the game fills and hands back with EndPush(pPush). The
// original first writes the dirty state out (0x179A20); here the renderer
// reads D3D's state when it draws. EndPush decodes what the game wrote:
// only the methods the game uses (SET_BEGIN_END, INLINE_ARRAY); anything
// else stops the run.
constexpr uint32_t kNv097SetBeginEnd = 0x17FC, kNv097InlineArray = 0x1818;
void begin_push(rt::Context& c) {
    Device& d = device("D3DDevice_BeginPush_4");
    const uint32_t count = arg(c, 0);
    if (d.push_begun) unmodelled("D3DDevice_BeginPush_4", "a BeginPush inside another");
    if (count > 0x40000) unmodelled("D3DDevice_BeginPush_4", strf("%u dwords", count));
    if (count + 1 > d.push_dwords) {
        d.push_dwords = std::max<uint32_t>(0x4000, (count + 1 + 0xFFF) & ~0xFFFu);
        d.push = contiguous(4 * d.push_dwords, 0, kPhysicalLimit - 1, 0x1000, 4);
        if (!d.push) rt::trap(0, "D3D: out of guest memory for the push buffer");
    }
    d.push_begun = count + 1;
    consume_dirty_state(c, 0);  // the original's BeginPush flushes the state (0x179A20 with base 0)
    ret(c, d.push, 4);
}

void decode_push(rt::Context& c, Device& d, uint32_t from, uint32_t to) {
    const char* fn = "D3DDevice_EndPush";
    uint32_t open = 0;  // the primitive between SET_BEGIN_END's
    thread_local std::vector<uint32_t> inline_data;  // kept from push to push: no allocation each time
    inline_data.clear();
    for (uint32_t at = from; at < to;) {
        const uint32_t header = ld(c, at);
        at += 4;
        if (header & 0xA0000003u) unmodelled(fn, strf("push-buffer jump or call %08X at %08X", header, at - 4));
        const uint32_t method = header & 0x1FFCu, count = (header >> 18) & 0x7FFu, subchannel = (header >> 13) & 7u;
        const bool same_method = header & 0x40000000u;
        if (subchannel) unmodelled(fn, strf("subchannel %u (method %04X)", subchannel, method));
        if (at + 4 * count > to) unmodelled(fn, strf("method %04X runs past the end", method));
        if (method == kNv097SetBeginEnd && count == 1) {
            const uint32_t primitive = ld(c, at);
            if (primitive) {
                if (open) unmodelled(fn, "SET_BEGIN_END inside another");
                open = primitive;
                inline_data.clear();
            } else {
                if (!open) unmodelled(fn, "SET_BEGIN_END(END) without a begin");
                Vertices v = inline_vertices(c, fn, inline_data);
                const uint32_t n = v.count;
                issue_draw(c, d, fn, open, std::move(v), identity_sequence(n), false);
                open = 0;
            }
        } else if (method == kNv097InlineArray && (same_method || count == 1)) {
            if (!open) unmodelled(fn, "INLINE_ARRAY outside SET_BEGIN_END");
            rt::check(mem(c), at, uint64_t(count) * 4, 0);
            const size_t had = inline_data.size();
            inline_data.resize(had + count);
            if (count) std::memcpy(inline_data.data() + had, mem(c).base + at, size_t(count) * 4);
        } else {
            unmodelled(fn, strf("NV2A method %04X x%u%s", method, count, same_method ? " (non-incrementing)" : ""));
        }
        at += 4 * count;
    }
    if (open) unmodelled(fn, "a push that leaves SET_BEGIN_END open");
}

void end_push(rt::Context& c) {
    Device& d = device("D3DDevice_EndPush");
    const uint32_t end = arg(c, 0);
    if (!d.push_begun) unmodelled("D3DDevice_EndPush", "an EndPush without BeginPush");
    if (end < d.push || end > d.push + 4 * d.push_begun || (end & 3))
        unmodelled("D3DDevice_EndPush", strf("end %08X outside the %u dwords at %08X", end, d.push_begun, d.push));
    d.push_begun = 0;
    decode_push(c, d, d.push, end);
    ret(c, c.eax, 4);
}

// ---------------------------------------------------------------- immediate mode
// D3DDevice_Begin, SetVertexData2f/4f/Color and End write NV2A methods
// themselves in the original: SET_BEGIN_END, then the GPU's attribute
// registers (VERTEX_DATA2F_M, 4F_M, 4UB, and SET_VERTEX4F for
// D3DVSDE_VERTEX). Writing attribute 0 emits a vertex with every
// register's current value. Here the registers are the device's, and End
// draws the vertices collected, with every attribute ever written.
constexpr uint32_t kDevStateFlags = 8;  // the device's flags word: 0x800 between Begin and End

// A register's new value, for the vertices from here on.
void set_attribute(Device& d, uint32_t reg, const float v[4]) {
    if (d.immediate) d.immediate_vertices.fill(reg, d.attribute_values[reg]);
    std::memcpy(d.attribute_values[reg], v, 16);
    d.attributes_written |= 1u << reg;
    ++d.attribute_writes;
}

void immediate_attribute(const char* fn, uint32_t reg, const float v[4]) {
    Device& d = device(fn);
    const bool provoke = reg == 0xFFFFFFFFu || reg == 0;  // D3DVSDE_VERTEX, or the position register
    // Outside Begin/End a register is a constant: draws whose vertices lack
    // that attribute read it (issue_draw).
    if (reg == 0xFFFFFFFFu) reg = 0;
    if (reg >= 16) unmodelled(fn, strf("attribute register %u", reg));
    if (provoke && !d.immediate) unmodelled(fn, "a vertex outside Begin/End");
    set_attribute(d, reg, v);
    if (provoke) ++d.immediate_vertices.count;
}

float arg_float(const rt::Context& c, int i) { return std::bit_cast<float>(arg(c, i)); }

// VOID D3DDevice_SetVertexData2f(INT Register, FLOAT a, FLOAT b): (a, b, 0, 1).
void set_vertex_data_2f(rt::Context& c) {
    const float v[4] = {arg_float(c, 1), arg_float(c, 2), 0.0f, 1.0f};
    immediate_attribute("D3DDevice_SetVertexData2f", arg(c, 0), v);
    ret(c, c.eax, 12);
}

// VOID D3DDevice_SetVertexData4f(INT Register, FLOAT a, FLOAT b, FLOAT c, FLOAT d).
void set_vertex_data_4f(rt::Context& c) {
    const float v[4] = {arg_float(c, 1), arg_float(c, 2), arg_float(c, 3), arg_float(c, 4)};
    immediate_attribute("D3DDevice_SetVertexData4f", arg(c, 0), v);
    ret(c, c.eax, 20);
}

// VOID D3DDevice_SetVertexDataColor(INT Register, D3DCOLOR Color): the
// original swaps red and blue into the 4UB method's byte order, so the
// register reads (R, G, B, A), as a D3DCOLOR vertex attribute does.
void set_vertex_data_color(rt::Context& c) {
    const uint32_t argb = arg(c, 1);
    const float v[4] = {float((argb >> 16) & 0xFF) / 255.0f, float((argb >> 8) & 0xFF) / 255.0f, float(argb & 0xFF) / 255.0f,
                        float(argb >> 24) / 255.0f};
    immediate_attribute("D3DDevice_SetVertexDataColor", arg(c, 0), v);
    ret(c, c.eax, 8);
}

// VOID D3DDevice_Begin(D3DPRIMITIVETYPE PrimitiveType): flushes the dirty
// state as the original's 0x1799A0 does (keeping 0xC0000070) and sets the
// device's flag 0x800, as the original (draws set it too; End clears it).
void begin(rt::Context& c) {
    static constexpr const char* fn = "D3DDevice_Begin";
    Device& d = device(fn);
    const uint32_t prim = arg(c, 0);
    if (d.immediate) unmodelled(fn, "a Begin inside another");
    if (prim < 1 || prim > 10) unmodelled(fn, strf("primitive type %u", prim));
    st(c, g_dirty_flags, ld(c, g_dirty_flags) & 0xC0000070u);
    st(c, g_device_storage + kDevStateFlags, ld(c, g_device_storage + kDevStateFlags) | 0x800u);
    d.immediate = prim;
    d.immediate_vertices.clear();
    ret(c, c.eax, 4);
}

// VOID D3DDevice_End(): draws what was given since Begin.
void end(rt::Context& c) {
    static constexpr const char* fn = "D3DDevice_End";
    Device& d = device(fn);
    if (!d.immediate) unmodelled(fn, "an End without Begin");
    const uint32_t prim = d.immediate;
    d.immediate = 0;
    Vertices v = take_vertices();
    v.count = d.immediate_vertices.count;
    v.mask = d.attributes_written;
    for (uint32_t bits = v.mask; bits; bits &= bits - 1) {
        const uint32_t n = uint32_t(std::countr_zero(bits));
        d.immediate_vertices.fill(n, d.attribute_values[n]);
        v.attr[n].swap(d.immediate_vertices.values[n]);
        v.attr[n].resize(size_t(v.count) * 4);
    }
    if (v.count) {
        const uint32_t n = v.count;
        issue_draw(c, d, fn, prim, std::move(v), identity_sequence(n), false);
    }
    const uint32_t flags = ld(c, g_device_storage + kDevStateFlags);
    st(c, g_device_storage + kDevStateFlags, flags & ~0x1800u);
    if (flags & 0x1000u) unmodelled(fn, "the device's flag 0x1000 (a kick-off the original makes after End)");
    ret(c, c.eax, 0);
}

// ---------------------------------------------------------------- vertex shaders
struct VertexShader {
    std::vector<uint32_t> declaration;          // D3DVSD tokens, up to D3DVSD_END
    std::optional<gfx::vsh::Program> program;   // none: a declaration for the fixed-function pipeline
};
std::map<uint32_t, VertexShader>& vertex_shaders() {  // by handle
    static std::map<uint32_t, VertexShader> v;
    return v;
}

// HRESULT D3DDevice_CreateVertexShader(CONST DWORD* pDeclaration, CONST DWORD* pFunction,
//     DWORD* pHandle, DWORD Usage): the handle is the shader object's address
// with bit 0 set, as the original's (SetVertexShader tells programmable
// shaders from FVF codes by that bit). QILIN_DUMP_VSH=1 prints each one's
// declaration and disassembly, =2 its raw words too.
void create_vertex_shader(rt::Context& c) {
    device("D3DDevice_CreateVertexShader");
    const uint32_t decl = arg(c, 0), fn = arg(c, 1), out = arg(c, 2);
    VertexShader vs;
    for (uint32_t k = 0; decl && k < 256; ++k) {
        const uint32_t t = ld(c, decl + 4 * k);
        if (t == 0xFFFFFFFFu) break;  // D3DVSD_END
        vs.declaration.push_back(t);
    }
    if (fn) {
        const uint32_t n = std::min<uint32_t>(ld(c, fn) >> 16, 136);
        std::vector<uint32_t> words(1 + 4 * size_t(n));
        for (size_t k = 0; k < words.size(); ++k) words[k] = ld(c, fn + 4 * uint32_t(k));
        std::string error;
        vs.program = gfx::vsh::decode(words.data(), words.size(), &error);
        if (const char* v = std::getenv("QILIN_DUMP_VSH"); v && *v == '2') {
            std::fprintf(stderr, "vertex shader words:");
            for (uint32_t w : words) std::fprintf(stderr, " %08X", w);
            std::fprintf(stderr, "\n");
        }
        if (!vs.program) unmodelled("D3DDevice_CreateVertexShader", "a function that isn't a vertex program (" + error + ")");
        host::ready::note_program(words);
    }
    // The shader object, as the original builds it (0x1732A0) with D3D's
    // own helpers: {refs 1, flags (Usage; 0x10 a program, 1 unless a plain
    // vertex program, 8 read/write), instructions, size in dwords, 16
    // attribute slots {stream, offset, format; 2 disabled} from the
    // declaration, then the program and the declaration's constant loads
    // in push-buffer form at +0x114}, from the game's allocator (0xF7270).
    const uint32_t usage = arg(c, 3);
    const uint32_t header = fn ? rt::ld16(mem(c), fn, 0) : 0, count = fn ? rt::ld16(mem(c), fn + 2, 0) : 0;
    const uint32_t program_bytes = fn ? count * 16 + 4 * ((count * 16 + 0x7F) >> 7) : 0;
    uint32_t decl_bytes = 0;
    if (decl) {
        host::call_guest(c, host::layout_address(0x1731A0), {decl, 0});
        decl_bytes = 4 * c.eax;
    }
    const uint32_t bytes = decl_bytes + program_bytes;
    host::call_guest(c, host::layout_address(0xF7270), {bytes + 0x118, 0x24800000});
    const uint32_t obj = c.eax;
    if (!obj) {
        ret(c, 0x8007000Eu, 16);  // E_OUTOFMEMORY
        return;
    }
    for (uint32_t k = 0; k < 0x46; ++k) st(c, obj + 4 * k, 0);
    st(c, obj + 4, usage);
    st(c, obj, 1);
    for (uint32_t k = 0; k < 16; ++k) st(c, obj + 0x1C + 16 * k, 2);
    if (decl) host::call_guest(c, host::layout_address(0x173000), {obj, decl, fn ? 0u : 1u});
    uint32_t program_dwords = 0;
    if (fn) {
        uint32_t flags = ld(c, obj + 4) | 0x10u;
        if (header != 0x2078) flags |= 1u;
        if (header == 0x7378) flags |= 8u;
        st(c, obj + 4, flags);
        st(c, obj + 8, count);
        host::call_guest(c, host::layout_address(0x172F90), {obj + 0x114, fn + 4, count * 4});
        program_dwords = (c.eax - (obj + 0x114)) >> 2;
    }
    if (decl) host::call_guest(c, host::layout_address(0x1731A0), {decl, obj + 0x114 + 4 * program_dwords});
    st(c, obj + 0xC, bytes >> 2);
    st(c, obj + 0x114 + 4 * (bytes >> 2), 0);
    const uint32_t handle = obj | 1u;
    if (const char* v = std::getenv("QILIN_DUMP_VSH"); v && *v && *v != '0') {
        std::fprintf(stderr, "vertex shader %08X: %zu declaration tokens", handle, vs.declaration.size());
        for (uint32_t t : vs.declaration) std::fprintf(stderr, " %08X", t);
        std::fprintf(stderr, "\n%s", vs.program ? gfx::vsh::disassemble(*vs.program).c_str() : "(no function)\n");
    }
    vertex_shaders()[handle] = std::move(vs);
    if (out) st(c, out, handle);
    ret(c, 0, 16);
}

// ---------------------------------------------------------------- state
// Setters store state where the original keeps it when the game (or
// lifted D3D code) reads it back; state only the GPU saw goes to the
// renderer's own copy (gfx state, filled in with drawing). None of them
// writes GPU commands: the draw calls turn the state into Vulkan.
constexpr uint32_t kTransformDirty = 0x17FD90;  // the dirty bits each transform sets (a table in D3D's data)

// F9 captures include every camera/model-view change, including normal
// back-buffer draws omitted by the detailed draw filter. This separates a
// wrong guest camera from stale viewport/render-target state in a capture.
void trace_view(rt::Context& c, const char* source, uint32_t matrix = 0) {
    if (!g_capture.log) return;
    const uint32_t dev = g_device_storage;
    std::string line = strf("view %s frame=%u film=%u wide=%u aspect=%.9g dt=%.9g rt=%08X zs=%08X vp=%u,%u %ux%u matrix=%08X\n",
        source, g_device->swaps, ld(c, host::layout_address(0x5077F8)), uint32_t(rt::ld8({c.mem, c.mem_size}, host::layout_address(0x509703), 0)),
        double(g_device->aspect), double(std::bit_cast<float>(ld(c, host::layout_address(0x5096C0)))),
        ld(c, dev + host::device_offset(kDevRenderTarget)), ld(c, dev + host::device_offset(kDevDepth)), ld(c, dev + host::device_offset(kDevViewport)),
        ld(c, dev + host::device_offset(kDevViewport) + 4), ld(c, dev + host::device_offset(kDevViewport) + 8), ld(c, dev + host::device_offset(kDevViewport) + 12), matrix);
    if (matrix)
        for (uint32_t row = 0; row < 4; ++row) {
            line += "  matrix";
            for (uint32_t col = 0; col < 4; ++col) line += strf(" %.9g", double(std::bit_cast<float>(ld(c, matrix + 16 * row + 4 * col))));
            line += "\n";
        }
    trace_line(line);
}

// VOID D3DDevice_SetTransform(D3DTRANSFORMSTATETYPE, CONST D3DMATRIX*): as the
// original, the matrix into the device (GetTransform, lifted, reads it
// there) and the transform's dirty bits. The values the original derives
// from the projection for fog and depth are the renderer's to compute.
void set_transform(rt::Context& c) {
    const uint32_t state = arg(c, 0), m = arg(c, 1);
    if (state > 21) unmodelled("D3DDevice_SetTransform", strf("transform state %u", state));
    for (uint32_t k = 0; k < 16; ++k) st(c, g_device_storage + host::device_offset(kDevTransforms) + 64 * state + 4 * k, ld(c, m + 4 * k));
    st(c, g_dirty_flags, ld(c, g_dirty_flags) | ld(c, host::layout_address(kTransformDirty) + 4 * state));
    if (state == 1) trace_view(c, "projection", m);
    ret(c, c.eax, 8);
}

// VOID D3DDevice_SetViewport(CONST D3DVIEWPORT8*): X, Y, Width, Height,
// MinZ, MaxZ. As the original: the right and bottom edges are clipped to the
// render target, the result stored in the device (+0xED0 …) and the
// viewport's dirty bit set. Derived values are computed as needed by the
// renderer and by GetProjectionViewportMatrix.
// A surface's width and height: from Size for linear surfaces, else from
// the log2 sizes in Format (swizzled), as D3D reads them.
std::pair<uint32_t, uint32_t> surface_size(const rt::Context& c, uint32_t surf) {
    const uint32_t size = ld(c, surf + 16), format = ld(c, surf + 12);
    if (size) return {(size & 0xFFF) + 1, ((size >> 12) & 0xFFF) + 1};
    return {1u << ((format >> 20) & 0xF), 1u << ((format >> 24) & 0xF)};
}
void set_viewport(rt::Context& c) {
    Device& d = device("D3DDevice_SetViewport");
    const uint32_t vp = arg(c, 0);
    if (!vp) unmodelled("D3DDevice_SetViewport", "a null viewport");
    // The original measures the front buffer when the target is the back buffer (they're the same size).
    uint32_t target = ld(c, g_device_storage + host::device_offset(kDevRenderTarget));
    if (target == ld(c, g_device_storage + host::device_offset(kDevFrameBuffers))) target = ld(c, g_device_storage + host::device_offset(kDevFrameBuffers) + 4);
    const auto [tw, th] = surface_size(c, target);
    const uint32_t x = std::min(ld(c, vp), tw), y = std::min(ld(c, vp + 4), th);
    const uint32_t width = std::min(ld(c, vp + 8), tw - x), height = std::min(ld(c, vp + 12), th - y);
    st(c, g_device_storage + host::device_offset(kDevViewport), x);
    st(c, g_device_storage + host::device_offset(kDevViewport) + 4, y);
    st(c, g_device_storage + host::device_offset(kDevViewport) + 8, width);
    st(c, g_device_storage + host::device_offset(kDevViewport) + 12, height);
    st(c, g_device_storage + host::device_offset(kDevViewport) + 16, ld(c, vp + 16));  // MinZ
    st(c, g_device_storage + host::device_offset(kDevViewport) + 20, ld(c, vp + 20));  // MaxZ
    st(c, g_dirty_flags, ld(c, g_dirty_flags) | 0x100u);
    (void)d;
    trace_view(c, "viewport");
    ret(c, c.eax, 4);
}

// D3D's derived matrix (0x171210) is Projection × Viewport for row
// vectors. Its translation uses the scaled half extents. The viewport
// origin and screen-space offsets are applied separately when drawing.
void get_projection_viewport_matrix(rt::Context& c) {
    const uint32_t dev = g_device_storage;
    const uint32_t out = arg(c, 0);
    auto f = [&](uint32_t offset) { return std::bit_cast<float>(ld(c, dev + offset)); };
    std::array<float, 16> projection;
    for (uint32_t i = 0; i < projection.size(); ++i)
        projection[i] = f(host::device_offset(kDevTransforms) + 64 * kTsProjection + 4 * i);

    const float half_width = float(double(ld(c, dev + host::device_offset(kDevViewport) + 8)) * f(0x958) * 0.5);
    const float half_height = float(double(ld(c, dev + host::device_offset(kDevViewport) + 12)) * f(0x95C) * 0.5);
    const float depth_max = f(host::device_offset(0x944));
    const float min_z = f(host::device_offset(kDevViewport) + 16);
    const float max_z = f(host::device_offset(kDevViewport) + 20);
    const float depth_scale = float((double(max_z) - min_z) * depth_max);
    const float depth_offset = float(double(min_z) * depth_max);

    float w_scale = 1.0f;
    if (ld(c, g_render_state + 4 * kRsZEnable) == 2) {
        const double z = projection[10], w = projection[11];
        const float far_w = z != 0.0 && z != w
            ? float(projection[15] + (double(projection[15]) - projection[14]) / (z - w) * w)
            : 1.0f;
        w_scale = float(double(depth_max) / far_w);
    }
    const float sx = half_width * w_scale;
    const float sy = -half_height * w_scale;
    const float sz = depth_scale * w_scale;
    const float tz = depth_offset * w_scale;
    for (uint32_t i = 0; i < projection.size(); i += 4) {
        const float w = projection[i + 3];
        const float row[] = {
            projection[i] * sx + w * sx,
            projection[i + 1] * sy - w * sy,
            projection[i + 2] * sz + w * tz,
            w * w_scale
        };
        for (uint32_t col = 0; col < 4; ++col)
            st(c, out + 4 * (i + col), std::bit_cast<uint32_t>(row[col]));
    }
    ret(c, c.eax, 4);
}

// VOID FASTCALL D3DDevice_SetRenderState_Simple(DWORD Method, DWORD Value):
// the GPU method and value for a render state that maps straight onto one.
// The game's inline SetRenderState has already stored the D3D value in
// D3D__RenderState, which the renderer reads: nothing is left to do.
void set_render_state_simple(rt::Context& c) {
    ret(c, c.eax, 0);
}

// Drops the device's internal reference on a resource, as the original:
// Lock takes the current fence, and one with no references left is
// destroyed (D3D_DestroyResource, lifted).
void drop_internal_ref(rt::Context& c, uint32_t r, const char*) {
    st(c, r + 8, ld(c, g_device_storage + kDevFence));
    const uint32_t common = ld(c, r) - kIntRef1;
    st(c, r, common);
    if ((common & (kIntRefMask | kRefMask)) == 0) host::call_guest(c, host::layout_address(0x175890), {r});  // D3D_DestroyResource, lifted
}

// VOID D3DDevice_SetTexture(DWORD Stage, D3DBaseTexture*): as the original.
// The device holds the stage's texture (+0xF78) with an internal reference
// (Common + 0x80000), dropped from the one it replaces; the stage's format
// key (+0x0C: the format's swizzle/cube/linear bits, with bit 30 for the
// compressed and YUV formats 0x2A-0x31, or 0x80000000 for no texture)
// changes only when the format kind does, setting dirty bit 0x4000; the
// first texture on a stage also sets 0x800, no texture 0x4800.
constexpr uint32_t kDevTextures = 0xF78, kDevTextureKeys = 0x0C;
void set_texture(rt::Context& c) {
    const uint32_t stage = arg(c, 0), tex = arg(c, 1);
    if (stage > 3) unmodelled("D3DDevice_SetTexture", strf("texture stage %u", stage));
    const uint32_t slot = g_device_storage + host::device_offset(kDevTextures) + 4 * stage, key_slot = g_device_storage + kDevTextureKeys + 4 * stage;
    const uint32_t old = ld(c, slot);
    if (old) drop_internal_ref(c, old, "D3DDevice_SetTexture");
    st(c, slot, tex);
    if (!tex) {
        st(c, key_slot, 0x80000000u);
        st(c, g_dirty_flags, ld(c, g_dirty_flags) | 0x4800u);
        ret(c, c.eax, 8);
        return;
    }
    st(c, tex, ld(c, tex) + kIntRef1);
    const uint32_t format = ld(c, tex + 12);
    uint32_t key = format & 0x20F4u;
    if (ld(c, key_slot) != key) {
        if (key & 0x2000u) {
            const uint32_t code = format & 0xFF00u;
            key &= ~0x2000u;
            if (code >= 0x2A00u && code <= 0x3100u) key |= 0x40000000u;
        }
        st(c, key_slot, key);
        uint32_t dirty = ld(c, g_dirty_flags) | 0x4000u;
        if (!old) dirty |= 0x800u;
        st(c, g_dirty_flags, dirty);
    }
    ret(c, c.eax, 8);
}

// ------------------------------------------------- texture-stage state
// D3D__TextureState (g_texture_state): 32 dwords per stage. As the original, each
// setter stores the value there and marks the dirty bits the original does;
// the GPU methods it would push are left to the renderer.
uint32_t texture_state_slot(uint32_t stage, uint32_t state) { return g_texture_state + 4 * (32 * stage + state); }

void texture_stage_check(const char* fn, uint32_t stage) {
    if (stage > 3) unmodelled(fn, strf("texture stage %u", stage));
}

// VOID D3DDevice_SetTextureState_TexCoordIndex(DWORD Stage, DWORD Value):
// also, as the original, the texgen byte of the stage's push-buffer
// template (0x32CF41 + stage) and the device's mask of stages that generate
// normals or reflection vectors (+0x94C), dirty bit 0x200 when the first one
// appears, and 0x47F.
void tex_coord_index_impl(rt::Context& c, uint32_t stage, uint32_t value) {
    texture_stage_check("D3DDevice_SetTextureState_TexCoordIndex", stage);
    st(c, texture_state_slot(stage, 0x1C), value);
    const uint32_t mode = value & 0xFFFF0000u;
    const uint32_t needs_normals = mode == 0x10000u || mode == 0x30000u ? 1 : 0;  // CAMERASPACENORMAL, CAMERASPACEREFLECTIONVECTOR
    rt::st8(mem(c), host::layout_address(0x32CF41) + stage, uint8_t((mode ? stage : value) + 9), 0);
    const uint32_t mask = ld(c, g_device_storage + host::device_offset(0x94C));
    uint32_t dirty = ld(c, g_dirty_flags);
    if (!mask && needs_normals) dirty |= 0x200u;
    st(c, g_device_storage + host::device_offset(0x94C), (mask & ~(1u << stage)) | (needs_normals << stage));
    st(c, g_dirty_flags, dirty | 0x47Fu);
}
void set_tex_coord_index(rt::Context& c) {
    tex_coord_index_impl(c, arg(c, 0), arg(c, 1));
    ret(c, c.eax, 8);
}

// The bump-environment states (0x16-0x1B) and the border and colour-key
// colours only reach the GPU besides their table entries.
void set_bump_env(rt::Context& c) {
    const uint32_t stage = arg(c, 0), state = arg(c, 1);
    texture_stage_check("D3DDevice_SetTextureState_BumpEnv", stage);
    // BUMPENVMAT00 to BUMPENVLOFFSET only: another number would land in
    // another state's slot (or past the stage's row, in the next stage's).
    if (state < 0x16 || state > 0x1B) unmodelled("D3DDevice_SetTextureState_BumpEnv", strf("texture state %#x", state));
    st(c, texture_state_slot(stage, state), arg(c, 2));
    ret(c, c.eax, 12);
}
void set_border_color(rt::Context& c) {
    texture_stage_check("D3DDevice_SetTextureState_BorderColor", arg(c, 0));
    st(c, texture_state_slot(arg(c, 0), 0x1D), arg(c, 1));
    ret(c, c.eax, 8);
}
void set_color_key_color(rt::Context& c) {
    texture_stage_check("D3DDevice_SetTextureState_ColorKeyColor", arg(c, 0));
    st(c, texture_state_slot(arg(c, 0), 0x1E), arg(c, 1));
    ret(c, c.eax, 8);
}

// VOID D3DDevice_SetTextureStageStateNotInline(DWORD Stage, D3DTEXTURESTAGESTATETYPE, DWORD):
// as the original, by state (the Xbox numbering): the sampler states
// (ADDRESSU to ALPHAKILL, 0-0xB) mark the stage's own dirty bit; COLOROP
// (0xC) marks 0x800, or 0x480F for the ops from 0x19 up (the bump-map ones,
// which change the texture modes); 0xD-0x15 mark their table entry's bits
// (0x20A260); BUMPENV*, TEXCOORDINDEX, BORDERCOLOR and COLORKEYCOLOR go to
// their own setters. Unknown states do nothing.
void set_texture_stage_state_not_inline(rt::Context& c) {
    const uint32_t stage = arg(c, 0), state = arg(c, 1), value = arg(c, 2);
    texture_stage_check("D3DDevice_SetTextureStageStateNotInline", stage);
    if (state == 0x1C) tex_coord_index_impl(c, stage, value);
    else if (state == 0x1D || state == 0x1E || (state >= 0x16 && state <= 0x1B)) st(c, texture_state_slot(stage, state), value);
    else if (state < 0x16) {
        uint32_t bits = 0;
        if (state < 0xC) bits = 1u << stage;
        else if (state == 0xC) bits = value < 0x19 ? 0x800u : 0x480Fu;
        else bits = ld(c, host::layout_address(0x20A260) + 4 * state);
        st(c, g_dirty_flags, ld(c, g_dirty_flags) | bits);
        st(c, texture_state_slot(stage, state), value);
    }
    ret(c, c.eax, 12);
}

// VOID D3DDevice_SetScreenSpaceOffset(FLOAT x, FLOAT y): as the original,
// the device keeps each plus D3D's pixel-centre bias (the float at 0x17FD10)
// at +0xEE8/+0xEEC; the viewport constants derived from them are the
// renderer's. (Single precision, as the x87 stores them: a float sum taken in
// double and rounded once is the correctly rounded float sum.)
void set_screen_space_offset(rt::Context& c) {
    const float bias = std::bit_cast<float>(ld(c, host::layout_address(0x17FD10)));
    for (uint32_t k = 0; k < 2; ++k) {
        const float v = std::bit_cast<float>(arg(c, k));
        st(c, g_device_storage + host::device_offset(0xEE8) + 4 * k, std::bit_cast<uint32_t>(float(double(v) + double(bias))));
    }
    ret(c, c.eax, 8);
}

// ------------------------------------------------- vertex shader constants
// D3D's register numbers arrive biased by 96 (0-191). Every setter loads
// the GPU's constants (the renderer's copy here); all but the Fast one also
// update D3D's shadow (0x180D50, 16 bytes a register) as the original does,
// NotInline only when the device isn't recording (flag 0x10).
constexpr uint32_t kVsConstantShadow = 0x180D50;
void load_vs_constants(rt::Context& c, const char* fn, uint32_t reg, uint32_t data, uint32_t dwords, bool shadow) {
    Device& d = device(fn);
    if (reg >= 192 || dwords > 4 * (192 - reg)) unmodelled(fn, strf("%u dwords at constant register %u", dwords, reg));
    // (One run of words each side: copied whole.)
    const uint64_t bytes = uint64_t(dwords) * 4;
    rt::check(mem(c), data, bytes, 0);
    d.load_constants(reg * 4, mem(c).base + data, dwords);
    if (shadow) {
        rt::check(mem(c), host::layout_address(kVsConstantShadow) + 16 * reg, bytes, 0);
        rt::traced(host::layout_address(kVsConstantShadow) + 16 * reg, bytes);
        std::memmove(mem(c).base + host::layout_address(kVsConstantShadow) + 16 * reg, mem(c).base + data, size_t(bytes));
    }
}
// Fastcall: ecx the register, edx the data.
void set_vs_constant1(rt::Context& c) {
    load_vs_constants(c, "D3DDevice_SetVertexShaderConstant1", c.ecx, c.edx, 4, true);
    ret(c, c.eax, 0);
}
void set_vs_constant4(rt::Context& c) {
    load_vs_constants(c, "D3DDevice_SetVertexShaderConstant4", c.ecx, c.edx, 16, true);
    ret(c, c.eax, 0);
}
// ... and the number of dwords (4 a register) on the stack.
void set_vs_constant_not_inline(rt::Context& c) {
    const bool recording = rt::ld8(mem(c), g_device_storage + 8, 0) & 0x10;
    load_vs_constants(c, "D3DDevice_SetVertexShaderConstantNotInline", c.ecx, c.edx, arg(c, 0), !recording);
    ret(c, c.eax, 4);
}
void set_vs_constant_not_inline_fast(rt::Context& c) {
    load_vs_constants(c, "D3DDevice_SetVertexShaderConstantNotInlineFast", c.ecx, c.edx, arg(c, 0), false);
    ret(c, c.eax, 4);
}

// VOID D3DDevice_SetRenderStateNotInline(D3DRENDERSTATETYPE, DWORD): as the
// original, by range: the pixel-shader states (below 0x5C) go straight to the
// GPU and are stored; the simple ones (to 0x88) are stored and mark the dirty
// bits of their table entry (0x20A148); the rest go to their own setter
// through D3D's table (0x17F798), which the runtime replaces natively.
void set_render_state_not_inline(rt::Context& c) {
    const uint32_t state = arg(c, 0), value = arg(c, 1);
    if (state >= 0xA6) unmodelled("D3DDevice_SetRenderStateNotInline", strf("render state %#x", state));
    if (state >= 0x88) {
        host::call_guest(c, ld(c, host::layout_address(0x17F798) + 4 * state), {value});
    } else {
        if (state >= 0x5C) st(c, g_dirty_flags, ld(c, g_dirty_flags) | ld(c, host::layout_address(0x20A148) + 4 * state));
        st(c, g_render_state + 4 * state, value);
    }
    ret(c, c.eax, 8);
}

// VOID D3DDevice_SetPixelShader(DWORD Handle): a pixel shader (a D3DPixelShader
// whose +8 is its D3DPIXELSHADERDEF), or 0 for the fixed function. As the
// original: the device keeps the handle (+0x780) and from the definition its
// final-combiner flag (+0x784), the texture-mode bit (+0x788) and the stage
// modes (+0x78C); unless the device is recording (flag 0x10 at +8) the
// definition's 0x39 registers are copied into D3D__RenderState, which the
// game can read back. The push-buffer writes are left to the renderer.
// Handle 0 also re-issues the texture factor, which only reaches the GPU.
void set_pixel_shader(rt::Context& c) {
    const uint32_t handle = arg(c, 0), dev = g_device_storage;
    st(c, dev + host::device_offset(0x780), handle);
    uint32_t dirty = ld(c, g_dirty_flags);
    if (!handle) {
        dirty |= 0x4800u;
        if (ld(c, dev + host::device_offset(0x784))) dirty |= 0x2000u;
        st(c, g_dirty_flags, dirty);
        ret(c, c.eax, 4);
        return;
    }
    const uint32_t def = ld(c, handle + 8);
    const uint32_t final_combiner = ld(c, def + 0x24) | ld(c, def + 0x20);
    if (!final_combiner && ld(c, dev + host::device_offset(0x784))) dirty |= 0x2000u;
    st(c, dev + host::device_offset(0x784), final_combiner);
    st(c, dev + host::device_offset(0x788), ld(c, def + 0xEC) & 0x100u);
    st(c, dev + host::device_offset(0x78C), ld(c, def + 0xD8));
    st(c, g_dirty_flags, dirty | 0x4000u);
    if (!(rt::ld8(mem(c), dev + 8, 0) & 0x10)) {
        rt::check(mem(c), def, 4 * 0x39, 0), rt::check(mem(c), g_render_state, 4 * 0x39, 0);
        rt::traced(g_render_state, 4 * 0x39);
        std::memmove(mem(c).base + g_render_state, mem(c).base + def, 4 * 0x39);
        st(c, g_render_state + 4 * 0x88, ld(c, def + 0xD8));  // D3DRS_PSTEXTUREMODES
    }
    ret(c, c.eax, 4);
}

// VOID D3DDevice_SetPixelShaderConstant(DWORD Register, CONST void*, DWORD Count):
// as the original, each register's float4 becomes a D3DCOLOR (clamped to
// [0,1], times 255, rounded as cvtss2si does: to nearest even), kept at
// device +0x8E0, and copied into each combiner constant the current pixel
// shader maps to that register (the definition's PSC0Mapping, PSC1Mapping
// and final-combiner mapping against D3D's per-register pattern at
// 0x32CF80): D3DRS_PSCONSTANT0_0.., PSCONSTANT1_0.. and the two
// final-combiner constants in D3D__RenderState. Register 0's first three
// floats also reach the GPU as given.
void set_pixel_shader_constant(rt::Context& c) {
    const char* fn = "D3DDevice_SetPixelShaderConstant";
    Device& d = device(fn);
    const uint32_t first = arg(c, 0), data = arg(c, 1), count = arg(c, 2);
    const uint32_t shader = ld(c, g_device_storage + host::device_offset(0x780));
    if (count && !shader) unmodelled(fn, "constants with no pixel shader set");
    // (Not first + count > 16: a huge count wrapped the sum, and the loop wrote far past the 16 registers.)
    if (first > 16 || count > 16 - first) unmodelled(fn, strf("%u registers from %u", count, first));
    const uint32_t def = count ? ld(c, shader + 8) : 0;
    auto f = [&](uint32_t a) { return std::bit_cast<float>(ld(c, a)); };
    const uint32_t hi_at = host::layout_address(0x32CF60), lo_at = host::layout_address(0x434240), scale_at = host::layout_address(0x32CF70);
    for (uint32_t k = 0; k < count; ++k) {
        const uint32_t reg = first + k, src = data + 16 * k;
        uint32_t packed = 0;
        static constexpr int kShift[4] = {16, 8, 0, 24};  // x red, y green, z blue, w alpha
        for (int i = 0; i < 4; ++i) {
            float v = f(src + 4 * i);
            const float hi = f(hi_at + 4 * i), lo = f(lo_at + 4 * i), scale = f(scale_at + 4 * i);
            v = v < hi ? v : hi;  // minps: the second operand unless the first is less
            v = v > lo ? v : lo;  // maxps
            v = v * scale;
            packed |= (rt::cvt_f32_i32(v) & 0xFFu) << kShift[i];
        }
        st(c, g_device_storage + host::device_offset(0x8E0) + 4 * reg, packed);
        const uint32_t pattern = ld(c, host::layout_address(0x32CF80) + 4 * reg);
        const uint32_t c0 = pattern ^ ld(c, def + 0xE4), c1 = pattern ^ ld(c, def + 0xE8), fc = pattern ^ ld(c, def + 0xEC);
        // Bit 4i set where hex digit i is 0: a stage whose constant is this register.
        const auto stages = [](uint32_t digits) { return ~(digits | digits >> 1 | digits >> 2 | digits >> 3) & 0x11111111u; };
        for (uint32_t bits = stages(c0); bits; bits &= bits - 1) st(c, g_render_state + 0x28 + uint32_t(std::countr_zero(bits)), packed);  // D3DRS_PSCONSTANT0_i
        for (uint32_t bits = stages(c1); bits; bits &= bits - 1) st(c, g_render_state + 0x48 + uint32_t(std::countr_zero(bits)), packed);  // D3DRS_PSCONSTANT1_i
        if (!(fc & 0xF)) st(c, g_render_state + 4 * kRsPsFinalC0, packed);
        if (!((fc >> 4) & 0xF)) st(c, g_render_state + 4 * kRsPsFinalC1, packed);
        if (k == 0 && first == 0)
            for (int i = 0; i < 3; ++i) d.ps_constant0[i] = ld(c, src + 4 * i);
    }
    ret(c, c.eax, 12);
}

// LoadVertexShader(Handle, Address): as the original, unless the device is
// recording (flag 0x10), D3D's shadows of the program (device +0x1098, 16
// bytes a slot) and of the declaration's constants (0x180D50) (the lifted
// 0x172EE0); the GPU's program memory and constants get what the shader
// object's push-buffer form at +0x114 loads: program words (method 0x0B00)
// from Address on, and constants (0x0B80) from the register 0x1EA4 names.
void load_vertex_shader_impl(rt::Context& c, const char* fn, uint32_t handle, uint32_t address) {
    Device& d = device(fn);
    const uint32_t obj = handle - 1;
    if (!(rt::ld8(mem(c), g_device_storage + 8, 0) & 0x10)) host::call_guest(c, host::layout_address(0x172EE0), {obj, address});
    const uint32_t dwords = ld(c, obj + 0xC);
    // Address is a program slot (16 bytes, four words), as SelectVertexShader's
    // start is and as draws read d.vs_program; the loads below run in words.
    uint64_t program_word = uint64_t(address) * 4;
    uint32_t constant = 0;
    for (uint32_t at = obj + 0x114, end = at + 4 * dwords; at < end;) {
        const uint32_t header = ld(c, at);
        const uint32_t count = header >> 18, method = header & 0xFFFFu;
        at += 4;
        if (method == 0x0B00) {
            // Counted only when a word changes: the game loads the same
            // program again before many of its draws, and a count makes
            // issue_draw gather and hash the program's words again.
            // (Compared and copied whole: the GPU's slots are one run of words.)
            // (In 64 bits: an Address near 2^32 wrapped the sum past the
            // check, and the copy wrote outside the device's slots.)
            if (count && program_word + count > 136 * 4) unmodelled(fn, strf("a program past the GPU's 136 slots (from slot %u)", address));
            static_assert(sizeof d.vs_program == 136 * 4 * 4);
            rt::check(mem(c), at, uint64_t(count) * 4, 0);
            uint32_t* words = &d.vs_program[0][0] + program_word;
            const uint8_t* from = mem(c).base + at;
            if (std::memcmp(words, from, size_t(count) * 4) != 0) {
                std::memcpy(words, from, size_t(count) * 4);
                ++d.vs_program_writes;
            }
            program_word += count;
        } else if (method == 0x1EA4 && count == 1) {
            // (In 64 bits: a register of 2^30 or more times 4 wrapped to a
            // valid slot. Past 191, a load into it stops below.)
            constant = uint32_t(std::min<uint64_t>(uint64_t(ld(c, at)) * 4, 192 * 4));
        } else if (method == 0x0B80) {
            for (uint32_t k = 0; k < count; ++k, ++constant) {
                if (constant >= 192 * 4) unmodelled(fn, "constants past the GPU's 192");
                const uint32_t word = ld(c, at + 4 * k);
                d.load_constants(constant, &word, 1);
            }
        } else {
            unmodelled(fn, strf("shader object method %04X x%u", method, count));
        }
        at += 4 * count;
    }
}

// SelectVertexShader(Handle, Address): as the original, with a handle the
// device takes the object (+0x790) and handle (+0x794), dirty bits 0x70
// and 0x1000 when the flags that matter (0x13) change; then the program
// start (+0x798) in either case.
void select_vertex_shader_impl(rt::Context& c, uint32_t handle, uint32_t address) {
    const uint32_t dev = g_device_storage;
    if (handle) {
        const uint32_t old_flags = ld(c, ld(c, dev + host::device_offset(kDevVertexShader)) + 4), obj = handle - 1;
        st(c, dev + host::device_offset(kDevVertexShader), obj);
        st(c, dev + host::device_offset(kDevVertexShader) + 4, handle);
        uint32_t dirty = ld(c, g_dirty_flags) | 0x70u;
        if ((ld(c, obj + 4) ^ old_flags) & 0x13u) dirty |= 0x1000u;
        st(c, g_dirty_flags, dirty);
    }
    st(c, dev + host::device_offset(kDevVertexShader) + 8, address);
}

void load_vertex_shader(rt::Context& c) {
    load_vertex_shader_impl(c, "D3DDevice_LoadVertexShader", arg(c, 0), arg(c, 1));
    ret(c, c.eax, 8);
}
void select_vertex_shader(rt::Context& c) {
    select_vertex_shader_impl(c, arg(c, 0), arg(c, 1));
    ret(c, c.eax, 8);
}

// VOID D3DDevice_SetVertexShader(DWORD Handle): a vertex shader (object | 1)
// or an FVF, which the original turns into its fixed-function shader object
// at 0x184478 (the lifted 0x172DA0). As the original: the device keeps the
// object (+0x790), the handle (+0x794) and clears +0x798; dirty bits 0x70,
// 0x400 when the attribute layout (+0x10) changes and 0x1600 when the
// shader's flags (+4) do. The program upload and the viewport constants it
// pushes are left to the renderer, which reads these at draw time.
// VOID D3DDevice_SetModelView(CONST D3DMATRIX* pModelView,
//     CONST D3DMATRIX* pInverseModelView, CONST D3DMATRIX* pComposite):
// the title's own transforms for the fixed-function pipeline, the composite
// as D3D's own is, through the viewport to the screen (its
// GetProjectionViewportMatrix). As the original (0x174BC0): with a
// composite, dirty flag 0x80000000 on and 0x200 off, the composite kept at
// the device's +0x9B0 unless its flag 0x10 is set, and the three pushed to
// the GPU (the inverse's 4×3 only if given), which the runtime keeps for
// draws; with none, 0x80000000 off and 0x200 on (D3D's own again).
void set_model_view(rt::Context& c) {
    const char* fn = "D3DDevice_SetModelView";
    Device& d = device(fn);
    const uint32_t mv = arg(c, 0), inv = arg(c, 1), comp = arg(c, 2);
    const uint32_t dirty = ld(c, g_dirty_flags);
    trace_view(c, "model-view", mv);
    if (comp) trace_view(c, "composite", comp);
    if (!comp) {
        st(c, g_dirty_flags, (dirty & 0x7FFFFDFFu) | 0x200u);
        ret(c, c.eax, 12);
        return;
    }
    st(c, g_dirty_flags, (dirty & ~0x200u) | 0x80000000u);
    if (!(ld(c, g_device_storage + 8) & 0x10))
        for (uint32_t k = 0; k < 16; ++k) st(c, g_device_storage + host::device_offset(0x9B0) + 4 * k, ld(c, comp + 4 * k));
    auto f = [&](uint32_t a) { return std::bit_cast<float>(ld(c, a)); };
    for (uint32_t k = 0; k < 16; ++k) d.model_view[k] = f(mv + 4 * k), d.composite[k] = f(comp + 4 * k);
    if (inv)
        for (uint32_t k = 0; k < 12; ++k) d.inverse_model_view[k] = f(inv + 4 * k);
    ret(c, c.eax, 12);
}

// What the original's SetVertexShader (0x1739F0) pushes for a fixed-function
// shader object, besides its program: the GPU's attribute registers for
// the colours its vertices lack (the object's flags at +4: 0x400 diffuse,
// 0x800 specular, 0x1000 back diffuse, 0x2000 back specular), diffuse ones
// white and specular ones zero (SET_VERTEX_DATA4UB). Draws without that
// attribute read the register (issue_draw), so a vertex with no colour is white.
void absent_colour_registers(rt::Context& c, uint32_t vs) {
    Device& d = device("D3DDevice_SetVertexShader");
    const uint32_t flags = ld(c, vs + 4);
    constexpr struct { uint32_t flag, reg; float value; } kColours[] = {{0x400, 3, 1}, {0x800, 4, 0}, {0x1000, 7, 1}, {0x2000, 8, 0}};
    for (const auto& k : kColours) {
        if (flags & k.flag) continue;
        const float value[4] = {k.value, k.value, k.value, k.value};
        set_attribute(d, k.reg, value);
    }
}

void set_vertex_shader(rt::Context& c) {
    const char* fn = "D3DDevice_SetVertexShader";
    const uint32_t handle = arg(c, 0), dev = g_device_storage;
    const uint32_t old = ld(c, dev + host::device_offset(kDevVertexShader));
    if (!old) unmodelled(fn, "no current vertex shader (the device's init sets the fixed-function one)");
    const uint32_t old_flags = ld(c, old + 4), old_layout = ld(c, old + 0x10);
    uint32_t vs = 0;
    if (handle & 1) {
        if (rt::ld8(mem(c), handle + 3, 0) & 0x10) {  // the object's flags: a vertex program
            load_vertex_shader_impl(c, fn, handle, 0);
            select_vertex_shader_impl(c, handle, 0);
            ret(c, c.eax, 4);
            return;
        }
        vs = handle - 1;
    } else {
        vs = host::layout_address(kFixedFunctionShader);
        host::call_guest(c, host::layout_address(0x172DA0), {vs, handle});
    }
    uint32_t dirty = ld(c, g_dirty_flags) | 0x70u;
    if (old_layout != ld(c, vs + 0x10)) dirty |= 0x400u;
    if (old_flags != ld(c, vs + 4)) dirty |= 0x1600u;
    st(c, g_dirty_flags, dirty);
    st(c, dev + host::device_offset(kDevVertexShader), vs);
    st(c, dev + host::device_offset(kDevVertexShader) + 4, handle);
    st(c, dev + host::device_offset(kDevVertexShader) + 8, 0);
    absent_colour_registers(c, vs);
    ret(c, c.eax, 4);
}

// VOID D3DDevice_SetVertexShaderInput(DWORD Handle, DWORD StreamCount,
//     CONST D3DSTREAM_INPUT*): a shader with its own streams ({VertexBuffer,
// Stride, Offset} each), or with Handle 0 back to the device's streams. As
// the original: the device holds the buffers (internal references), keeps
// the handle (+0xAF0), the count (+0xAF4) and a copy of the inputs (+0xAF8),
// and swaps dirty bits 0x70 and 0x40000000.
constexpr uint32_t kDevInputHandle = 0xAF0, kDevInputCount = 0xAF4, kDevInputs = 0xAF8;
void set_vertex_shader_input(rt::Context& c) {
    const char* fn = "D3DDevice_SetVertexShaderInput";
    const uint32_t handle = arg(c, 0), count = arg(c, 1), inputs = arg(c, 2);
    if (handle && count > 16) unmodelled(fn, strf("%u streams", count));
    for (uint32_t k = 0; handle && k < count; ++k) {
        const uint32_t vb = ld(c, inputs + 12 * k);
        st(c, vb, ld(c, vb) + kIntRef1);
    }
    const uint32_t held = ld(c, g_device_storage + host::device_offset(kDevInputCount));
    for (uint32_t k = 0; k < held; ++k) drop_internal_ref(c, ld(c, g_device_storage + host::device_offset(kDevInputs) + 12 * k), fn);
    const uint32_t dirty = ld(c, g_dirty_flags);
    if (!handle) {
        st(c, g_dirty_flags, (dirty & ~0x40000000u) | 0x70u);
        st(c, g_device_storage + host::device_offset(kDevInputCount), 0);
        ret(c, c.eax, 12);
        return;
    }
    st(c, g_dirty_flags, (dirty & ~0x70u) | 0x40000000u);
    st(c, g_device_storage + host::device_offset(kDevInputHandle), handle);
    st(c, g_device_storage + host::device_offset(kDevInputCount), count);
    for (uint32_t k = 0; k < 3 * count; ++k) st(c, g_device_storage + host::device_offset(kDevInputs) + 4 * k, ld(c, inputs + 4 * k));
    ret(c, c.eax, 12);
}

// The render states D3D sets through functions (the "complex" ones, whose
// GPU encoding depends on other state): VOID D3DDevice_SetRenderState_X(DWORD
// Value). As the originals: the value into its slot of D3D's render-state
// table, and the dirty bits the original sets (TwoSidedLighting's only when
// enabled). The GPU state they derive is the renderer's to compute.
struct ComplexRenderState {
    const char* name;
    uint32_t state;  // its D3D render state (XDK 5659 numbering): the slot is D3D__RenderState + 4 * state
    uint32_t dirty;  // dirty bits set
};
constexpr ComplexRenderState kComplexRenderStates[] = {
    {"D3DDevice_SetRenderState_PSTextureModes", 136, 0x0},
    {"D3DDevice_SetRenderState_EdgeAntiAlias", 151, 0x0},
    {"D3DDevice_SetRenderState_ShadowFunc", 156, 0x0},
    {"D3DDevice_SetRenderState_FogColor", 138, 0x0},
    {"D3DDevice_SetRenderState_CullMode", 147, 0x0},
    {"D3DDevice_SetRenderState_FrontFace", 146, 0x0},
    {"D3DDevice_SetRenderState_NormalizeNormals", 142, 0x0},
    {"D3DDevice_SetRenderState_TextureFactor", 148, 0x0},
    {"D3DDevice_SetRenderState_LineWidth", 157, 0x0},
    {"D3DDevice_SetRenderState_Dxt1NoiseEnable", 159, 0x0},
    {"D3DDevice_SetRenderState_ZBias", 149, 0x0},
    {"D3DDevice_SetRenderState_LogicOp", 150, 0x0},
    {"D3DDevice_SetRenderState_FillMode", 139, 0x0},
    {"D3DDevice_SetRenderState_BackFillMode", 140, 0x0},
    {"D3DDevice_SetRenderState_TwoSidedLighting", 141, 0x9000},
    {"D3DDevice_SetRenderState_VertexBlend", 137, 0x200},
    {"D3DDevice_SetRenderState_ZEnable", 143, 0x0},
    {"D3DDevice_SetRenderState_StencilEnable", 144, 0x0},
    {"D3DDevice_SetRenderState_StencilFail", 145, 0x0},
    {"D3DDevice_SetRenderState_YuvEnable", 160, 0x0},
    {"D3DDevice_SetRenderState_OcclusionCullEnable", 161, 0x0},
    {"D3DDevice_SetRenderState_StencilCullEnable", 162, 0x0},
    {"D3DDevice_SetRenderState_RopZCmpAlwaysRead", 163, 0x0},
    {"D3DDevice_SetRenderState_RopZRead", 164, 0x0},
    {"D3DDevice_SetRenderState_DoNotCullUncompressed", 165, 0x0},
    {"D3DDevice_SetRenderState_MultiSampleMode", 154, 0x0},
    {"D3DDevice_SetRenderState_MultiSampleRenderTargetMode", 155, 0x0},
    {"D3DDevice_SetRenderState_MultiSampleAntiAlias", 152, 0x0},
    {"D3DDevice_SetRenderState_MultiSampleMask", 153, 0x0},
    {"D3DDevice_SetRenderState_SampleAlpha", 158, 0x0},
};
void set_complex_render_state(rt::Context& c, const ComplexRenderState& r) {
    const uint32_t v = arg(c, 0);
    st(c, g_render_state + 4 * r.state, v);
    const bool sets_dirty = r.dirty && (std::string_view(r.name) != "D3DDevice_SetRenderState_TwoSidedLighting" || v != 0);
    if (sets_dirty) st(c, g_dirty_flags, ld(c, g_dirty_flags) | r.dirty);
    ret(c, c.eax, 4);
}
template <size_t N> void complex_render_state(rt::Context& c) { set_complex_render_state(c, kComplexRenderStates[N]); }
template <size_t... I> constexpr std::array<HleFn, sizeof...(I)> complex_render_state_fns(std::index_sequence<I...>) {
    return {complex_render_state<I>...};
}
constexpr auto kComplexRenderStateFns = complex_render_state_fns(std::make_index_sequence<std::size(kComplexRenderStates)>());

struct D3dFn {
    const char* name;
    uint32_t arg_bytes;  // the original's stdcall argument bytes, as its ret n pops them (checked when written)
    HleFn fn;
};
constexpr D3dFn kD3d[] = {
    {"Direct3D_SetPushBufferSize", 8, set_push_buffer_size},
    {"Direct3D_CreateDevice", 24, create_device},
    {"D3DDevice_GetBackBuffer2", 4, get_back_buffer2},
    {"D3DDevice_GetDepthStencilSurface2", 0, get_depth_stencil_surface2},
    {"D3DDevice_GetRenderTarget2", 0, get_render_target2},
    {"D3D_BlockOnResource", 4, block_on_resource},
    {"D3DVertexBuffer_Lock2", 8, vertex_buffer_lock2},
    {"D3DResource_Release", 4, resource_release},
    {"D3DDevice_Release", 0, device_release},
    {"D3DResource_IsBusy", 4, resource_is_busy},
    {"D3DResource_Register", 8, resource_register},
    {"D3DDevice_SetVerticalBlankCallback", 4, set_vertical_blank_callback},
    {"D3DDevice_SetGammaRamp", 8, set_gamma_ramp},
    {"D3DDevice_BlockUntilIdle", 0, block_until_idle},
    {"D3DDevice_Clear", 24, clear},
    {"D3DDevice_CreateVertexShader", 16, create_vertex_shader},
    {"D3DDevice_SetTransform", 8, set_transform},
    {"D3DDevice_SetRenderState_Simple", 0, set_render_state_simple},
    {"D3DDevice_SetViewport", 4, set_viewport},
    {"D3DDevice_SetTexture", 8, set_texture},
    {"D3DDevice_SetVertexShaderInput", 12, set_vertex_shader_input},
    {"D3DDevice_SetPixelShader", 4, set_pixel_shader},
    {"D3DDevice_SetPixelShaderConstant", 12, set_pixel_shader_constant},
    {"D3DDevice_SetVertexShader", 4, set_vertex_shader},
    {"D3DDevice_SetModelView", 12, set_model_view},
    {"D3DDevice_LoadVertexShader", 8, load_vertex_shader},
    {"D3DDevice_SelectVertexShader", 8, select_vertex_shader},
    {"D3DDevice_SetRenderStateNotInline", 8, set_render_state_not_inline},
    {"D3DDevice_SetScreenSpaceOffset", 8, set_screen_space_offset},
    {"D3DDevice_SetVertexShaderConstant1", 0, set_vs_constant1},
    {"D3DDevice_BeginPush_4", 4, begin_push},
    {"D3DDevice_MakeSpace", 0, make_space},
    {"D3DDevice_BeginStateBig", 4, begin_state_big},
    {"D3DDevice_SetRenderTarget", 8, set_render_target},
    {"D3DDevice_DrawVertices", 12, draw_vertices},
    {"D3DDevice_DrawVerticesUP", 16, draw_vertices_up},
    {"D3DDevice_DrawIndexedVertices", 12, draw_indexed_vertices},
    {"D3DDevice_InsertFence", 0, insert_fence},
    {"D3DDevice_BlockOnFence", 4, block_on_fence},
    {"D3DDevice_EndPush", 4, end_push},
    {"D3DDevice_SetVertexShaderConstant4", 0, set_vs_constant4},
    {"D3DDevice_SetVertexShaderConstantNotInline", 4, set_vs_constant_not_inline},
    {"D3DDevice_SetVertexShaderConstantNotInlineFast", 4, set_vs_constant_not_inline_fast},
    {"D3DDevice_SetTextureStageStateNotInline", 12, set_texture_stage_state_not_inline},
    {"D3DDevice_SetTextureState_TexCoordIndex", 8, set_tex_coord_index},
    {"D3DDevice_SetTextureState_BumpEnv", 12, set_bump_env},
    {"D3DDevice_SetTextureState_BorderColor", 8, set_border_color},
    {"D3DDevice_SetTextureState_ColorKeyColor", 8, set_color_key_color},
    {"D3DDevice_GetProjectionViewportMatrix", 4, get_projection_viewport_matrix},
    {"D3DDevice_Swap", 4, swap},
    {"D3DDevice_CopyRects", 20, copy_rects},
    {"D3DDevice_Begin", 4, begin},
    {"D3DDevice_End", 0, end},
    {"D3DDevice_SetVertexData2f", 12, set_vertex_data_2f},
    {"D3DDevice_SetVertexData4f", 20, set_vertex_data_4f},
    {"D3DDevice_SetVertexDataColor", 8, set_vertex_data_color},
};

D3dConfig& config_storage() {
    static D3dConfig cfg;
    return cfg;
}

}  // namespace

const D3dConfig& d3d_config() { return config_storage(); }

void shutdown_d3d() {
    host::ready::stop();  // (its thread gives the renderer pipelines)
    // Device was process-owned via a raw pointer. Explicit destruction is
    // needed: std::exit bypasses the player's automatic platform objects.
    std::unique_ptr<Device> owned(std::exchange(g_device, nullptr));
    if (owned && owned->config.input) owned->config.input->stop_rumble();
    // What the render thread still has queued, done while the shader code and
    // programs its draws point to are here (the device's members go first).
    if (owned && owned->renderer) owned->renderer->flush();
    gfx::finish_png_writes();  // dumped and captured frames still queued
    platform::finish_settings_writes();
    if (g_capture.log) {
        std::fclose(g_capture.log);
        g_capture.log = nullptr;
        std::fprintf(stderr, "qilin: unfinished capture files remain in %s\n", host::log_path(g_capture.dir).c_str());
    }
    if (const std::string long_ones = std::exchange(g_long_frames, {}).text(); !long_ones.empty())
        std::printf("qilin_run: %s%s\n", long_ones.c_str(),
                    host::clock::is_virtual() ? " (in virtual time, where files are read and unpacked on the game's thread as on the console: a player's run has other ones)" : "");
    // Menu is destroyed before its renderer; the renderer joins its worker,
    // waits for the GPU, then finalises caches and releases GPU resources.
}

void shutdown_player(int exit_code) {
    host::sched::run_ends();
    if (platform::Input* input = config_storage().input) input->stop_rumble();
    shutdown_dsound();  // the mixer joined and a --dump-audio file finished, before the sound device goes
    // The files the game wrote, closed (kernel_io.cpp's Closer): before the
    // graphics driver's tear-down, which can take the process with it.
    finish_file_work();
    // (Dumped frames still to be written may take longer than the watch.)
    if (g_device) begin_leaving(exit_code, config_storage().dump_dir.empty() && !flash_dir());
    shutdown_d3d();     // before the window and the controllers
}

namespace {

// D3D's globals in this build (the guest layout at the top), by name, with
// a stop naming one that is missing or laid out otherwise than XDK 5659's
// D3D8 has it.
void find_d3d_globals() {
    const auto fail = [](const std::string& why) {
        std::fprintf(stderr, "qilin: %s\n", why.c_str());
        std::abort();
    };
    const auto symbol = [&](const char* name) {
        const XdkSymbol* s = xdk_symbol(name);
        if (!s) fail(strf("D3D's %s isn't among this build's XDK symbols", name));
        return s ? s->address : 0u;
    };
    const auto check = [&](const std::string& what, uint32_t found, uint32_t expected) {
        if (found != expected) fail(strf("D3D's %s is at %08X, not at %08X where XDK 5659's layout puts it", what.c_str(), found, expected));
    };
    g_device_pointer = symbol("D3D_g_pDevice");
    g_device_storage = g_device_pointer + 8;
    g_render_state = symbol("D3D_g_RenderState");
    g_texture_state = symbol("D3D_g_DeferredTextureState");
    g_dirty_flags = g_texture_state - 8;
    g_stream_table = symbol("D3D_g_Stream");
    check("D3D_g_ComplexRenderState", symbol("D3D_g_ComplexRenderState"), g_render_state + 4 * kRsPsTextureModes);
    check("device object", g_device_storage, g_dirty_flags + kStateTablesBytes);
    // Each complex render state's slot, where the database names it too.
    for (const ComplexRenderState& r : kComplexRenderStates) {
        const std::string name = "D3DRS_" + std::string(std::string_view(r.name).substr(std::string_view("D3DDevice_SetRenderState_").size()));
        if (const XdkSymbol* s = xdk_symbol(name, false)) check(name, s->address, g_render_state + 4 * r.state);
    }
}

}  // namespace

void register_d3d(const D3dConfig& config) {
    config_storage() = config;
    find_d3d_globals();
    add_idle_hook([](rt::Context& c) {
        if (!g_device) return;
        Device& d = *g_device;
        pump_window(d);
        // Pixels the title writes into a frame buffer while it waits (no draws, no Swap).
        const auto now = host::clock::now();
        if (!d.cpu_frames.empty() && now - d.cpu_frames_checked >= std::chrono::milliseconds(16)) {
            d.cpu_frames_checked = now;
            flush_cpu_frames(c, d);
        }
    });
    register_hle(build_address("frame clock"), "the game's frame clock", frame_clock);
    // By name, at this build's addresses. One whose arguments differ from
    // what the replacement pops (xdk_ret_bytes, read from this build's code)
    // would unbalance the stack, so that stops here, as a missing one does.
    const auto place = [](const char* name, uint32_t arg_bytes, HleFn fn) {
        const XdkSymbol* s = xdk_symbol(name);
        if (!s) {
            std::fprintf(stderr, "qilin: D3D replacement %s has no address in this XBE\n", name);
            std::abort();
        }
        const int pops = xdk_ret_bytes(name);
        if (pops >= 0 && uint32_t(pops) != arg_bytes) {
            std::fprintf(stderr, "qilin: D3D replacement %s pops %u argument bytes, this build's function %d\n", name, arg_bytes, pops);
            std::abort();
        }
        register_hle(s->address, name, fn);
    };
    for (const D3dFn& f : kD3d) place(f.name, f.arg_bytes, f.fn);
    for (size_t k = 0; k < std::size(kComplexRenderStates); ++k) place(kComplexRenderStates[k].name, 4, kComplexRenderStateFns[k]);
}

}  // namespace qilin::host

