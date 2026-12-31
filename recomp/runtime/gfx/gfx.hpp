// The renderer: Vulkan 1.3, and only Vulkan (docs/graphics.md).
//
// The D3D replacements (recomp/runtime/host/d3d) draw through this interface
// and nothing else in the runtime touches Vulkan. Frames are rendered into
// the renderer's own images, the D3D back buffers, so a frame can be read
// back, saved or scaled whether or not there's a window; presenting to a
// window copies the finished frame to it.
#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace qilin::gfx {

namespace vsh { struct Program; }
namespace nv2a { struct CombinerSetup; }
struct PipelineRecipe;

struct Config {
    uint32_t width = 640, height = 480;  // the frame buffers' size in pixels
    uint32_t back_buffers = 1;           // D3DPRESENT_PARAMETERS.BackBufferCount; with the front buffer, one more image
    // The render resolution: every frame buffer and render target drawn at
    // these multiples of its size across and down (1-8), the game seeing
    // its own sizes (set_resolution_scale changes them).
    uint32_t scale_x = 1, scale_y = 1;
    bool depth_stencil = true;           // a 24-bit depth, 8-bit stencil buffer
    int gpu = -1;                        // index among the Vulkan devices; -1 picks the best one
    std::string card;                    // with gpu -1: the one of this name (card_choice.hpp), where it can draw; empty: the best one
    bool validation = false;             // Vulkan validation layers, if installed (also QILIN_VK_VALIDATION=1)
    // Where compiled pipelines are kept between runs (Vulkan's pipeline
    // cache, saved as the driver gives it); empty for none.
    std::string pipeline_cache;
    // Called on each thread whose work can wait (make_ahead's, the cache's
    // writer), with a name for it, to have it run behind the others; null: as
    // any other.
    void (*background_thread)(const char* name) = nullptr;
    // The texture descriptor sets: kept for up to half this many combinations
    // of textures and samplers, made in pools of an eighth of it (16 to
    // 1024); small for the tests, so the map is emptied and its sets reused.
    uint32_t descriptor_sets = 8192;

    // A window to show frames in; without one (create empty) frames are
    // only kept, to read back. The renderer stays free of any windowing
    // library: the window's side gives these.
    struct Surface {
        std::vector<const char*> instance_extensions;  // what the surface needs
        void* loader = nullptr;                        // PFN_vkGetInstanceProcAddr to load Vulkan through, or null
        std::function<uint64_t(void* instance, std::string* error)> create;  // a VkSurfaceKHR, 0 on failure
        std::function<void(uint32_t* width, uint32_t* height)> size;        // the drawable size in pixels now
        std::function<bool()> renewed;                 // true once after the window got another surface (may be null)
    } surface;

    // A renderer made in a lost one's place (Renderer::renew): only on the
    // card of this name (Renderer::device_name; empty: any), and none that
    // draws on the processor.
    std::string only_card;
    bool no_software = false;
};

// What the graphics card can't do or had no memory for, and the run goes on
// without: set by the renderer, from whichever thread; the host tells the
// player each once and takes it off.
enum Refused : uint32_t {
    kRefusedCard = 1,      // the best card couldn't be started: another draws
    kRefusedScale = 2,     // the render resolution: a lower one is drawn
    kRefusedSmaa = 4,
    kRefusedFsr1 = 8,
    kRefusedFsr3 = 16,
    kRefusedBetween = 32,  // FSR 3's frame generation
    kRefusedEffects = 64,  // ambient occlusion and glow
    kRefusedChosen = 128,  // the card asked for (Config::card) isn't there or couldn't be started: the best one draws
    // Never in g_refused, as the picture lacks little or nothing (g_left_out):
    kRefusedTextures = 256,  // some textures are smaller than the game's, or in the computer's memory
    kRefusedNear = 512,      // some images are in the computer's memory, slower
};
inline std::atomic<uint32_t> g_refused{0};
// The same bits, of what there was no memory for while replacement pictures
// (TextureData::replaces) were on the GPU: the player isn't told, the host lets
// go of some and has it tried again (Renderer::try_refused). And the largest
// piece of memory the GPU's own had no room for meanwhile, in bytes.
inline std::atomic<uint32_t> g_short{0};
inline std::atomic<uint64_t> g_short_bytes{0};
// What the renderer goes on without for want of memory alone, from then until
// the host has it tried again (try_again.hpp); what the card can't do isn't in it.
inline std::atomic<uint32_t> g_left_out{0};
// The card asked for (Config::card) isn't the one that draws, for the whole run: the menu says so beside the choice.
inline std::atomic<bool> g_other_card{false};
// The computer's own memory refused something: the host lets go of what it only keeps.
inline std::atomic<bool> g_short_main{false};
// The log's line of the graphics devices with their drivers, and which one draws, for a crash's report.
inline std::string g_devices_line;

// How the window shows the frame (the settings' [display] section).
struct Picture {
    // Whole multiples of the frame (the sharpest), the largest that keeps
    // its shape, or the whole window.
    enum class Scaling : uint8_t { Integer, Fit, Stretch } scaling = Scaling::Fit;
    bool smooth = false;     // bilinear; off: sharp (whole texels as solid blocks, only the edges between them blended)
    enum class Look : uint8_t { Plain, Crt } look = Look::Plain;
    float scanlines = 0.6f;  // CRT: how dark the gaps between raster lines are, 0..1
    float mask = 0.3f;       // CRT: the phosphor stripes' strength, 0..1
    bool vsync = true;       // at the display's refresh, no tearing; off: the lowest latency
    bool low_latency = true; // with vsync, the fewest swapchain images: at most one frame queued
    // With vsync, a frame that missed its refresh is shown at once (it may
    // tear) instead of at the next one, where the display can (FIFO_RELAXED).
    bool adaptive_vsync = false;
    // A shorter time from the controls to the picture, for a little less slack:
    // where frames pile up before the display or the graphics card, the game
    // waits until its last one is on its way (short_queue.hpp).
    bool shortest = false;
    // A phone or tablet held another way than its screen is built: the
    // window's images made the way the screen is, the picture and the menu
    // turned as they are drawn into them. Off, the system turns each finished
    // image, a copy of its own on many. Nothing where the screen isn't turned.
    bool own_rotation = false;
    // Windows: a window that covers its screen may be given the screen by the
    // driver, past the desktop ("exclusive"). Off: never, where the driver can
    // be told so (VK_EXT_full_screen_exclusive). window_anew: counted up, the
    // window's swapchain is made again.
    bool exclusive = true;
    uint32_t window_anew = 0;
    // The picture's colours on their way to the window, after the game's
    // gamma ramp; 1 leaves each as the game has it. Contrast is about the
    // middle grey; gamma above 1 lightens the dark parts; saturation 0 is
    // black and white.
    float brightness = 1.0f, contrast = 1.0f, gamma = 1.0f, saturation = 1.0f;
    // Colours that a kind of colour blindness confuses, moved apart: what of
    // the picture that eye can't see goes into the colours it can.
    enum class ColourAid : uint8_t { Off, Protanopia, Deuteranopia, Tritanopia } colour_aid = ColourAid::Off;
    // The shape the frame is shown at, width over height: 4:3, or 16:9 for a
    // game drawing for a widescreen TV (squeezed into the same frame).
    float aspect = 4.0f / 3.0f;
    // AMD FidelityFX Super Resolution 1 where the frame is shown larger than
    // it's drawn (not at whole multiples): edge-aware upscaling, then
    // sharpening by `sharpness`, 0 (least) to 1 (most).
    bool fsr = false;
    float sharpness = 0.8f;
    bool smaa = false;  // SMAA 1x anti-aliasing on the frame first
    // AMD FidelityFX Super Resolution 3's temporal upscaler on the 3D scene
    // (docs/graphics.md, "FSR 3"): its draws jittered, and drawn at the
    // render resolution over fsr3_ratio (1: native anti-aliasing, 1.5, 1.7,
    // 2), then made whole by FSR 3 before the HUD (Renderer::end_scene),
    // sharpened by `sharpness`.
    bool fsr3 = false;
    float fsr3_ratio = 1.0f;
    // With fsr3, FSR 3's frame generation: a frame made halfway between each
    // two of the game's and shown between them (twice the frames shown; with
    // vsync, each one refresh).
    bool fsr3_fg = false;
    // The optional effects on the 3D scene (docs/graphics.md, "Effects on the
    // scene"; Renderer::scene_effects), 0 (none) to 1: the light that doesn't
    // reach corners and the feet of things, and the glow around lights.
    float occlusion = 0.0f, glow = 0.0f;
    // The picture's own colours, soft and darker, at the window's sides where
    // the picture is narrower (Renderer::narrow too), 0 (black) to 1.
    float beside = 0.0f;
    bool operator==(const Picture&) const = default;
};

// What a UI drawn over the window (the settings menu) needs to draw with
// Vulkan, as plain handles so this header stays free of Vulkan's.
struct Overlay {
    void* instance = nullptr;         // VkInstance
    void* physical_device = nullptr;  // VkPhysicalDevice
    void* device = nullptr;           // VkDevice
    uint32_t queue_family = 0;
    void* queue = nullptr;            // VkQueue
    uint32_t format = 0;              // the window images' VkFormat
    uint32_t min_images = 2, images = 2;
    void* pipeline_cache = nullptr;   // VkPipelineCache: what is drawn over the window keeps its shaders with the game's
    bool software = false;            // drawn by the processor (llvmpipe): there is no graphics card, or no driver for it
};

// The pass a UI is drawn over the window in, as set_overlay's callback gets it.
struct OverlayPass {
    void* command_buffer = nullptr;  // VkCommandBuffer
    // The window images' VkFormat now: another than Overlay's once the
    // window's surface was lost and made again on another display.
    uint32_t format = 0;
    uint32_t turn = 0;  // quarter turns clockwise what is drawn must be given (Picture::own_rotation)
};

struct Rect {
    int32_t x = 0, y = 0;
    uint32_t w = 0, h = 0;
};

enum ClearFlags : uint32_t { kClearColor = 1, kClearDepth = 2, kClearStencil = 4 };

struct TextureData;

// ---- Drawing. The enums are in Vulkan's order.
enum class Primitive : uint8_t { Points, Lines, LineStrip, Triangles, TriangleStrip };
enum class Compare : uint8_t { Never, Less, Equal, LessEqual, Greater, NotEqual, GreaterEqual, Always };
enum class BlendFactor : uint8_t {
    Zero, One, SrcColor, OneMinusSrcColor, DstColor, OneMinusDstColor, SrcAlpha, OneMinusSrcAlpha, DstAlpha,
    OneMinusDstAlpha, ConstantColor, OneMinusConstantColor, ConstantAlpha, OneMinusConstantAlpha, SrcAlphaSaturate
};
enum class BlendOp : uint8_t { Add, Subtract, ReverseSubtract, Min, Max };
enum class StencilOp : uint8_t { Keep, Zero, Replace, IncrementClamp, DecrementClamp, Invert, IncrementWrap, DecrementWrap };
enum class Cull : uint8_t { None, Clockwise, CounterClockwise };  // which screen-space winding is culled
enum class Filter : uint8_t { Nearest, Linear };
enum class Address : uint8_t { Wrap, Mirror, Clamp, Border };

struct SamplerDesc {
    Filter mag = Filter::Linear, min = Filter::Linear, mip = Filter::Nearest;
    bool mipmaps = false;
    Address u = Address::Wrap, v = Address::Wrap, w = Address::Wrap;
    uint32_t border = 0;  // A8R8G8B8
    float lod_bias = 0;
    uint32_t min_level = 0, max_level = 0, anisotropy = 1;  // min_level: D3DTSS_MAXMIPLEVEL, the most detailed level sampled
    bool operator==(const SamplerDesc&) const = default;
};

// One draw: shaders (SPIR-V, made once per key; code is read only the
// first time a key is seen), fixed-function state, and its data: up to 16
// vertex attributes as vec4 floats, optional 32-bit indices, the shader
// uniforms (nv2a::kVsUniformVec4s and kFsUniformVec4s vec4s), textures.
struct DrawCmd {
    uint64_t vs_key = 0, fs_key = 0;
    const std::vector<uint32_t>* vs_code = nullptr;
    const std::vector<uint32_t>* fs_code = nullptr;
    // What the two were made from (the vertex program, for the inputs
    // below, and the combiners), if known: the renderer keeps them with each
    // pipeline it makes, and makes those again early in the next run.
    const vsh::Program* vs_program = nullptr;
    const nv2a::CombinerSetup* fs_setup = nullptr;
    uint32_t inputs = 0;  // attribute n present: bit n
    Primitive primitive = Primitive::Triangles;

    bool blend = false;
    BlendFactor src_color = BlendFactor::One, dst_color = BlendFactor::Zero, src_alpha = BlendFactor::One, dst_alpha = BlendFactor::Zero;
    BlendOp color_op = BlendOp::Add, alpha_op = BlendOp::Add;
    uint8_t write_mask = 0xF;  // R G B A: bits 0-3
    float blend_constant[4] = {};
    // Polygon offset, as glPolygonOffset has it: the depth moves by
    // depth_slope times the polygon's depth slope plus depth_bias times the
    // depth buffer's smallest step (both 0: none).
    float depth_bias = 0, depth_slope = 0;
    // The most that offset may come to, as a depth (0: no limit). Devices
    // without depthBiasClamp have none.
    float depth_bias_limit = 0;
    // The floor drawn again with a picture projected onto it: a character's
    // shadow, or a pool of light (host/d3d.cpp, is_floor_projection).
    bool floor_projection = false;
    // FSR 3: something of the room drawn after its scene ended (a lamp's
    // halo, behind a button scene's panel), to be hidden by what's before it:
    // tested against the scene's depth made as large as the frame.
    bool after_scene = false;
    // Lines' width in pixels of the target (1 where the device draws only
    // thin lines: wide_lines()).
    float line_width = 1;

    bool depth_test = false, depth_write = false;
    Compare depth_compare = Compare::LessEqual;
    bool stencil_test = false;
    Compare stencil_compare = Compare::Always;
    StencilOp stencil_fail = StencilOp::Keep, stencil_depth_fail = StencilOp::Keep, stencil_pass = StencilOp::Keep;
    uint8_t stencil_ref = 0, stencil_read_mask = 0xFF, stencil_write_mask = 0xFF;
    Cull cull = Cull::None;
    Rect scissor;
    // Into a texture: all that the draw can touch, in the texture's pixels at
    // the game's size (w 0: not known). The render pass is kept to it.
    Rect covers;

    uint32_t vertex_count = 0;
    const float* attributes[16] = {};
    // An attribute already in the vertex arena (arena_alloc), its first
    // vertex at this vertex index, instead of `attributes`: kNoArena for none.
    static constexpr uint32_t kNoArena = ~0u;
    // Attributes the same for every vertex (bit n: attributes[n] is one
    // vec4, not one per vertex): read once per draw, not copied per vertex.
    uint32_t constant_inputs = 0;
    uint32_t arena[16] = {kNoArena, kNoArena, kNoArena, kNoArena, kNoArena, kNoArena, kNoArena, kNoArena,
                          kNoArena, kNoArena, kNoArena, kNoArena, kNoArena, kNoArena, kNoArena, kNoArena};
    const uint32_t* indices = nullptr;
    uint32_t index_count = 0;
    // Or 16-bit indices as they are in guest memory (no alignment assumed),
    // index_count of them, each naming vertex index + base_vertex.
    const void* indices_u16 = nullptr;
    int32_t base_vertex = 0;
    const float* vs_uniforms = nullptr;
    // FSR 3's scene: a thing that moves on its own, its vertex uniforms at
    // the same draw last frame (Renderer::end_scene; its motion is drawn).
    const float* vs_uniforms_before = nullptr;
    const float* fs_uniforms = nullptr;
    // What the two uniform blocks hold, named by whoever fills them: draws
    // with one number have the same bytes in all of the block, and nobody
    // compares them to find that out. 0: not known, compared.
    // QILIN_CHECK_UNIFORMS=1 compares them all the same, and stops at a
    // number that names two things.
    uint64_t vs_uniforms_id = 0, fs_uniforms_id = 0;
    uint32_t textures[4] = {};  // from create_texture; 0 none
    SamplerDesc samplers[4];
};

struct Image {  // 8-bit RGBA, rows top to bottom
    uint32_t width = 0, height = 0;
    std::vector<uint8_t> rgba;
};

class Renderer {
public:
    // Creates the renderer on a Vulkan 1.3 device, or returns null with the
    // reason in *error: no Vulkan library, no device, or a missing feature.
    static std::unique_ptr<Renderer> create(const Config& config, std::string* error);
    virtual ~Renderer() = default;

    virtual const std::string& device_name() const = 0;  // "NVIDIA GeForce …", "llvmpipe (LLVM …)"
    // The graphics cards that can draw the game, by the names Config::card takes (none for one that draws on the processor).
    virtual const std::vector<std::string>& cards() const = 0;
    virtual const Config& config() const = 0;

    // Clears the back buffer and/or the depth and stencil buffers: all of
    // them (count 0) or the given rectangles. rgba is 0..1 per channel.
    virtual void clear(const Rect* rects, uint32_t count, uint32_t flags, const float rgba[4], float depth,
                       uint32_t stencil) = 0;

    // Ends the frame: the back buffer becomes the front buffer (a flip, as
    // D3D's Swap), and the oldest buffer becomes the new back buffer.
    virtual void present() = 0;
    // The same for a frame that no one is to see (a cutscene that runs fast
    // has more than the display could show): the window keeps its picture.
    virtual void present_unseen() { present(); }
    // Shows the front buffer again, with the overlay (a paused game's
    // frame under the menu); no flip.
    virtual void present_again() = 0;
    // The app going to the background (iPadOS: no GPU work is allowed
    // there), parked true: what's drawn so far submitted, and the GPU's work
    // finished; and back, parked false: the window's swapchain made again at
    // the next present. Nothing is drawn or presented in between.
    virtual void park(bool parked) { (void)parked; }
    // Takes the window's next image now, for the next present: with vsync
    // that waits until the display has a free one (its refresh), so the game
    // reads its input for the next frame just after it. False where there's
    // no window or nothing was waited for.
    virtual bool acquire_early() = 0;
    // Whether the caller is to wait, before its next frame, until its last
    // present is done (Picture::shortest; short_queue.hpp says when). Asked by
    // the render thread's caller (make_threaded): elsewhere it always has.
    virtual bool keeps_short() const { return false; }
    virtual uint64_t frames_presented() const = 0;
    // How the window shows frames, from the next one shown.
    virtual void set_picture(const Picture& p) = 0;
    virtual const Picture& picture() const = 0;
    // Anisotropic filtering for the game's textures: 1 (the console's: none)
    // to max_anisotropy().
    virtual void set_anisotropy(uint32_t level) = 0;
    virtual uint32_t max_anisotropy() const = 0;
    // The window's Vulkan objects for a UI drawn over it; false without a
    // window (or before the first frame shown).
    virtual bool overlay(Overlay& out) const = 0;
    // Called inside the pass that draws the frame into the window, after the
    // frame; empty for none.
    virtual void set_overlay(std::function<void(const OverlayPass& pass)> draw) = 0;

    // The frame buffers are numbered 0 … back_buffers; these say which is which now.
    virtual uint32_t back_index() const = 0;
    virtual uint32_t front_index() const = 0;
    // Submits what's recorded and waits for the GPU to finish it.
    virtual void flush() = 0;

    // Reads a frame buffer back: the front buffer (the last frame presented)
    // or the back buffer as drawn so far.
    virtual Image read_front_buffer() = 0;
    virtual Image read_back_buffer() = 0;
    // The front buffer as rendered, at the render resolution (read_front_buffer gives it at the game's size).
    virtual Image read_front_buffer_full() { return read_front_buffer(); }
    // The front buffer as it would be shown at width × height pixels, with
    // the picture's SMAA and FSR (no window needed): the frame dumps' check
    // of them (QILIN_DUMP_SHOWN).
    virtual Image read_shown(uint32_t width, uint32_t height) = 0;
    // The front buffer as the present pass shows it in a window of width ×
    // height, without one: read_shown's SMAA and FSR, then the scaling, the
    // CRT look and the gamma ramp, with the bars around it. `turn`: as it is
    // drawn for a screen that many quarter turns round (Picture::own_rotation),
    // the image then height × width for one or three.
    virtual Image read_presented(uint32_t width, uint32_t height, uint32_t turn = 0) = 0;
    // Frame buffer `index` (0 … back_buffers, as back_index and front_index
    // number them), read back or written from the CPU: on the Xbox they're
    // memory the title can lock and write. show_front shows the front
    // buffer again after such a write.
    virtual Image read_frame_buffer(uint32_t index) = 0;
    virtual void write_frame_buffer(uint32_t index, const Image& image) = 0;
    // Part of one written: `image` (in the game's pixels, as
    // write_frame_buffer's) at x, y of the game's pixels, each pixel the
    // render scale's block; the rest of the frame stays as it was drawn, at
    // the render resolution. Nothing for a rectangle not inside the frame.
    virtual void write_frame_buffer_rect(uint32_t index, uint32_t x, uint32_t y, const Image& image) = 0;
    virtual void show_front() = 0;
    // The display's gamma ramp (D3D's SetGammaRamp): red, green and blue
    // tables every frame shown goes through on its way to the window.
    virtual void set_gamma_ramp(const uint8_t ramp[3][256]) = 0;

    // Textures: made from decoded texels (texture.hpp), named by a non-zero id.
    virtual uint32_t create_texture(const TextureData& data) = 0;
    // Whether create_texture takes BC1-3 blocks (TextureData::blocks): the
    // GPU samples them (desktop GPUs, Apple's); else they're decoded first.
    virtual bool takes_blocks() const = 0;
    // The same for BC7 blocks.
    virtual bool takes_bc7() const { return false; }
    // How much of the GPU's own memory this program uses and the driver
    // allows it at the moment, in megabytes; false where it doesn't say. Any thread.
    virtual bool gpu_memory(uint32_t* used, uint32_t* allowed) const {
        (void)used, (void)allowed;
        return false;
    }
    // What pictures in the textures' place may take of the GPU's memory
    // where gpu_memory doesn't say, in megabytes: half of a graphics card's,
    // an eighth of a computer's or a phone's that the GPU shares (0: not known).
    virtual uint32_t picture_memory() const { return 0; }
    // What there was no memory for (Refused's bits) is tried again from the
    // next frame on: some has been given back.
    virtual void try_refused(uint32_t what) { (void)what; }
    // Whether lines wider than a pixel are drawn (Vulkan's wideLines).
    virtual bool wide_lines() const = 0;
    // New texels for a texture made by create_texture, of the same shape,
    // into its image (draws recorded before see the old ones); false, and
    // nothing done, for another shape. Through make_threaded always true:
    // one of another shape is made again under the same id (what the caller
    // does with a refusal: destroy it, make a new one).
    virtual bool update_texture(uint32_t id, const TextureData& data) = 0;
    // The two together, the texels given away: into texture `id` where it
    // takes them, else (another shape, or `id` 0) a new texture in its
    // place, `id` destroyed. The texture's id now, 0 where it can't be made.
    // Through make_threaded they are handed over without a copy.
    virtual uint32_t give_texture(uint32_t id, TextureData&& data) {
        if (id && update_texture(id, data)) return id;
        if (id) destroy_texture(id);
        return create_texture(data);
    }
    virtual void destroy_texture(uint32_t id) = 0;

    // The vertex arena: GPU-visible memory for vertex data that stays the
    // same from frame to frame, written once by the CPU and drawn from as
    // often as wanted (DrawCmd::arena), instead of copied in with every
    // draw. It is counted in vertices: each attribute has a plane of its
    // own, a vec4 of floats for every vertex index, so the draws of
    // different runs differ only in their first vertex (docs/graphics.md,
    // "Vertex planes"). arena_alloc gives `vertices` indices in a row, from
    // *first, or false when there's no room; arena_attribute is where
    // attribute n (0-15) of vertex `first` is written, the run's others
    // after it, or null where there is no memory for them (the run is given
    // back then, and its draws bring their own); arena_free gives them back once the GPU is done with what
    // was submitted so far. Vertices just allocated aren't in use by the GPU.
    // arena_alloc and arena_attribute may be called on one thread while
    // everything else runs on another (make_threaded): their bookkeeping is
    // under locks.
    virtual bool arena_alloc(uint32_t vertices, uint32_t* first) = 0;
    virtual float* arena_attribute(uint32_t attribute, uint32_t first) = 0;
    virtual void arena_free(uint32_t first, uint32_t vertices) = 0;

    // Draws into the back buffer.
    virtual void draw(const DrawCmd& cmd) = 0;
    // Room for more triangles at the end of the last draw, for the caller to
    // fill before its next call: `vertices` more of each attribute that isn't
    // constant, the first of them vertex `first`, and `indices` more indices.
    // For what would be drawn next with everything else the same: one draw
    // instead of two, the picture the same (a draw's triangles are drawn in
    // their order). False, and nothing done, where that isn't possible: the
    // last thing queued wasn't a draw of triangles by 32-bit indices with
    // vertices of its own, or it is on its way already. `extends`: whether it
    // ever is possible (only through make_threaded).
    struct Room {
        float* attributes[16] = {};
        uint32_t* indices = nullptr;
        uint32_t first = 0;
    };
    virtual bool extends() const { return false; }
    virtual bool extend(uint32_t vertices, uint32_t indices, Room& room) {
        (void)vertices, (void)indices, (void)room;
        return false;
    }
    // Makes ready what a later draw of this shader pair, blending and inputs
    // into a target with depth would wait for (its pipeline), in the
    // background; nothing is drawn, and its vertices, uniforms and textures
    // aren't read.
    virtual void prepare(const DrawCmd& cmd) { (void)cmd; }
    // Pipelines that draws may want later, made in the background behind all
    // else (pipeline_recipe.hpp). From any thread. One already known, or that
    // can't be made, is left out.
    virtual void make_ahead(std::vector<PipelineRecipe> recipes);
    struct AheadCount {
        uint32_t given = 0, made = 0, taken = 0;  // (taken: by a draw)
        bool busy = false;  // some are still to be made
    };
    virtual AheadCount ahead_count() { return {}; }

    // Rendering into textures: a texture (an id like create_texture's, which
    // draws can sample and destroy_texture frees) that draws and clears go to
    // while it's the render target. 0 is the back buffer. `depth` selects
    // the attachment for either a back buffer or texture target: 0 none, kDeviceDepth
    // the depth buffer, or a depth target (create_depth_target), any of them
    // at least the target's size. A draw can't sample the texture it draws into.
    static constexpr uint32_t kDeviceDepth = 0xFFFFFFFFu;
    // `scale`: drawn at this multiple of its size, the same across and down,
    // whatever the render resolution is or becomes (the characters'
    // silhouettes); 0: at the render resolution's, as every other target.
    // One past what the device's images take is lowered to the most they do.
    virtual uint32_t create_render_target(uint32_t width, uint32_t height, uint32_t scale = 0) = 0;
    // A render target's scale changed, its picture scaled into the new image.
    virtual void set_target_scale(uint32_t id, uint32_t scale) = 0;
    // A depth and stencil buffer of the depth buffer's format, cleared to zero;
    // destroy_texture frees it.
    virtual uint32_t create_depth_target(uint32_t width, uint32_t height) = 0;
    virtual void set_render_target(uint32_t id, uint32_t depth) = 0;
    // A depth target's depth and stencil written into a render target (of
    // the same size or smaller) as the console's memory holds a D24S8
    // surface, each texel one 32-bit word: alpha, red and green the depth's
    // bytes from the top (the range 0 to 1 as 0 to 0xFFFFFF), blue the
    // stencil. For a draw that reads a depth surface as a colour texture.
    // False where the device can't sample its depth format.
    virtual bool pack_depth(uint32_t depth_target, uint32_t render_target) = 0;
    // Whether pack_depth can work here at all (the device samples its depth format).
    virtual bool packs_depth() const = 0;
    // A render target's pixels read back, or written from the CPU (an image
    // of its size): its texels as the guest's memory has them.
    virtual Image read_render_target(uint32_t id) = 0;
    virtual void write_render_target(uint32_t id, const Image& image) = 0;
    // Rectangles of a frame buffer (by index, as back_index and front_index
    // number them) copied into a render target, unscaled, on the GPU: after
    // what was drawn into the frame buffer, before what's drawn after. Each
    // rectangle must lie inside both.
    struct CopyRegion {
        uint32_t sx = 0, sy = 0, width = 0, height = 0, dx = 0, dy = 0;
    };
    virtual void copy_frame_to_target(uint32_t frame_index, uint32_t target_id, const std::vector<CopyRegion>& regions) = 0;

    // What the draws have bound so far, for measuring (QILIN_DRAW_STATS=1
    // prints them): the draws recorded, the pipeline and descriptor-set
    // binds among them, the vertex-buffer bind calls and the draws that made
    // any, the most arena vertices in use at once and the pieces of the
    // attributes' planes made (each 131,072 vertices of one attribute), and the render passes.
    struct Counts {
        uint64_t draws = 0, pipeline_binds = 0, set_binds = 0, vertex_binds = 0, vertex_bind_draws = 0;
        uint32_t arena_peak = 0, planes = 0;
        uint64_t arena_searches = 0;  // times arena_alloc looked through the free pieces (not for a run it knows has no room)
        uint32_t own_in_arena = 0, room_submissions = 0;
        uint64_t passes = 0, early_passes = 0;  // render passes, and those of them run before the frame's others
        uint64_t arena_copies = 0;  // stretches of an attribute's vertices copied into the GPU's own memory (none where the arena is there itself)
        uint64_t part_passes = 0;  // and those into a part of a texture (DrawCmd::covers)
    };
    virtual Counts counts() const = 0;
    // Validation messages of error severity so far (0 without the layers),
    // and with Config::validation, or QILIN_CHECK_DRAW_STATE=1, the draws
    // recorded with state their command buffer didn't hold (state_guard.hpp,
    // which needs no layers).
    virtual uint32_t validation_errors() const = 0;
    // The draws with a depth bias or a picture projected on the floor, as
    // they were recorded: what the command buffer held at the draw, not what
    // was asked for (the draw trace and the captures show them), and any
    // draw whose state was wrong. Kept from the next command buffer on while
    // watched; taking them forgets them.
    struct RecordedDraw {
        uint64_t submission = 0;       // the command buffer it's in
        uint32_t draw = 0;             // the how manieth of its draws, from 1
        bool floor_projection = false;
        bool depth_test = false, bias_on = false, bias_held = false;  // bias_held: this command buffer set the bias below
        float bias = 0, slope = 0;
        float asked_bias = 0, asked_slope = 0;
        std::string wrong;  // the state the command buffer didn't hold, named
    };
    virtual void watch_recorded(bool on) { (void)on; }
    virtual std::vector<RecordedDraw> take_recorded() { return {}; }
    // What the renderer spent since the last call on work a frame can't
    // count on: pipelines made for draws (the GPU's compiler) and textures
    // made or written; and how long it waited, for the GPU to finish an
    // earlier frame and for the display to give an image back. For the
    // long-frame log.
    struct Costs {
        uint32_t pipelines = 0, textures = 0;
        double pipeline_ms = 0, texture_ms = 0;
        double gpu_wait_ms = 0, display_wait_ms = 0;
    };
    virtual Costs take_costs() = 0;
    // The render resolution (Config's scale_x, scale_y): every frame buffer
    // and render target made again at the new size, their pictures scaled
    // into it (depth starts cleared). Clears, scissors, copies, line widths
    // and points are in the game's pixels and scaled here; reading a target
    // back gives it at the game's size (each pixel the average of the ones it
    // became), and writing one scales it up.
    virtual void set_resolution_scale(uint32_t x, uint32_t y) = 0;
    virtual uint32_t resolution_scale_x() const = 0;
    virtual uint32_t resolution_scale_y() const = 0;

    // Returns once every overlay callback of the frames presented so far has
    // run: what it draws from (the menu's draw data) can change after that.
    // At once where presenting happens in the call itself.
    virtual void finish_overlay() {}

    // FSR 3 (Picture::fsr3): the game's side says where the frame's 3D scene
    // ends (before the HUD's first draw, or at the present), with what it
    // knows of the camera. With FSR 3 on, a frame after one that ended a
    // scene draws its scene into the back buffer jittered (and smaller,
    // upscaling); here FSR 3 makes the whole frame from it, and what's drawn
    // after is drawn as it is. Nothing otherwise.
    struct SceneEnd {
        // The camera's reprojection, row major: a point of the scene in this
        // frame's screen, (x, y in the game's pixels, the depth 0 to 1, 1),
        // to where it was in the last frame's, homogeneous. None: no motion.
        bool camera = false;
        double reproject[16] = {};
        bool cut = false;  // the camera cut away: no history
        // The camera's vertical field of view (radians) and planes.
        float fov_y = 1.0f, near_plane = 0.1f, far_plane = 1000.0f;
        float elapsed_ms = 0.0f;  // Zero lets the renderer measure the scene interval.
        // The picture is what was drawn since the depth was last cleared: what
        // moved before that (a mirror's room, turned over) isn't in the depth.
        bool after_clear = false;
    };
    virtual void end_scene(const SceneEnd& s) { (void)s; }
    // The picture's effects on the 3D scene, over what the back buffer holds
    // now: the occlusion once everything solid is drawn (before smoke and
    // flames, which it would darken), the glow once the whole scene is
    // (before the HUD, and before end_scene).
    struct SceneEffects {
        bool occlusion = false, glow = false;
        Rect view;  // where the scene is drawn, the game's pixels
        // The camera's lens, the game's pixels: those a unit covers at depth
        // 1, and the middle; the view's depth is b / (depth - a).
        float across = 1, down = 1, middle_x = 0, middle_y = 0, a = 1, b = 1;
    };
    virtual void scene_effects(const SceneEffects& e) { (void)e; }
    // The part of the frame, 0 to 1 across, that the frame presented next has
    // a picture in (a storybook page on a wide screen; 0 and 1: all of it),
    // and how much of Picture::beside its sides get (it fades in).
    virtual void narrow(float left, float right, float strength) { (void)left, (void)right, (void)strength; }

    // The graphics device was lost (docs/graphics.md, "A lost device"): from
    // then on nothing is drawn, what is read back is black and arena_alloc
    // has no room, until renew has made another renderer. Only through
    // make_threaded; without it a loss ends the run.
    virtual bool lost() const { return false; }
    // What the run would have ended with.
    virtual std::string lost_why() const { return {}; }
    // One try at it, on the card there was or on `any_card`: false, with the
    // reason, where it isn't there (yet). The ids of targets stay, black
    // (depth 0); those of textures and what lay in the arena have to be given
    // back before. The settings, the front and back buffers' numbers and the
    // count of frames stay too; the overlay has to be set again.
    virtual bool renew(bool any_card, std::string* error) {
        (void)any_card, (void)error;
        return false;
    }
};

// The renderer's work on a thread of its own (threaded_renderer.cpp): the
// same interface, its calls queued for that thread in order, those that
// answer with what the renderer holds waiting for the queue to empty.
// The caller's thread runs at most a frame ahead of it (none ahead while
// Renderer::keeps_short).
std::unique_ptr<Renderer> make_threaded(std::unique_ptr<Renderer> inner);
// The vertex uniforms' vec4s a program reads, a bit each (all of them for
// none, or one that addresses them relatively), the renderer's own two
// (nv2a::kVsScreen, kVsPixels) always: only these need be copied.
std::array<uint64_t, 4> vs_uniforms_read(const vsh::Program* program);
// QILIN_CHECK_UNIFORMS=1 (DrawCmd::vs_uniforms_id), and the end of the
// program with a message, as the renderer ends it for a lost device.
bool check_uniforms();
[[noreturn]] void stop_run(const std::string& text);
// The newest render thread's native handle (a HANDLE on Windows), or null:
// for QILIN_PROFILE_THREAD=render.
void* render_thread_handle();

// Writes an image as a PNG (deflated). False if the file can't be written.
bool write_png(const std::string& path, const Image& image);
// The same on a worker thread, in the order queued; a write that fails is
// reported on stderr. finish_png_writes returns once every queued image is
// written; whatever is still queued at exit is written then.
// `done`, if given, is told whether it was written, on the worker's thread.
void write_png_later(std::string path, Image image, std::function<void(bool written)> done = {});
void finish_png_writes();
// How many of those queued couldn't be written so far (a full disk).
uint64_t png_failures();

}  // namespace qilin::gfx
