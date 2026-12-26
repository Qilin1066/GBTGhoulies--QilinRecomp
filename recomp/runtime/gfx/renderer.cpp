// The Vulkan 1.3 renderer (gfx.hpp). The Vulkan library is loaded at run time
// through volk, so there's nothing to link against and a machine without
// Vulkan gets a message.
//
// One command buffer records a frame. A render pass (dynamic rendering) on
// the back buffer and the depth buffer is begun when the first thing needs
// it and ended before anything else uses those images. A clear of the whole
// buffer that arrives before the pass begins becomes the pass's load
// operation, which is what tile-based GPUs (Raspberry Pi, Apple) want; a
// clear inside a pass, or of a rectangle, is a vkCmdClearAttachments.
#include <algorithm>
#include <functional>
#include <array>
#include <cmath>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <bit>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include <map>
#include <utility>
#include <stdexcept>
#include <string_view>
#include <system_error>
#include <type_traits>
#include <set>
#include <mutex>
#include <new>
#include <optional>
#include <condition_variable>
#include <deque>
#include <memory>
#include <atomic>
#include <thread>
#include <span>
#include <unordered_map>

#include "card_choice.hpp"
#include "device_lost.hpp"
#include "device_rules.hpp"
#include "effects/scene_effects.hpp"
#include "fsr/fsr_constants.hpp"
#include "fsr3/fsr3_inputs.hpp"
#include "fsr3/fsr3_upscale.hpp"
#include "fsr3/fsr3_fg.hpp"
#include "gfx.hpp"
#include "loud.hpp"
#include "nv2a_shaders.hpp"
#include "fatal.hpp"
#include "build_line.hpp"
#include "file_store.hpp"
#include "path.hpp"
#include "pipeline_recipe.hpp"
#include "sealed.hpp"
#include "short_queue.hpp"
#include "show_watch.hpp"
#include "spirv.hpp"
#include "state_guard.hpp"
#include "texture.hpp"
#include "vsh.hpp"
#include "vulkan_layers.hpp"
#include "volk.h"

// Vulkan structures are zero-initialised by naming only their sType
// (VkFoo f{VK_STRUCTURE_TYPE_FOO}), which -Wextra would flag in GCC and Clang.
#if defined(__GNUC__)
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#endif

namespace qilin::gfx {
namespace fsr_spirv {
#include "fsr/fsr_spirv.inc"
}  // namespace fsr_spirv
namespace depth_pack_spirv {
#include "depth/depth_pack_spirv.inc"
}  // namespace depth_pack_spirv
namespace smaa_spirv {
#include "smaa/smaa_spirv.inc"
}  // namespace smaa_spirv
namespace smaa_tables {
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-variable"
#elif defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
#endif
#include "../../../third_party/smaa/AreaTex.h"
#include "../../../third_party/smaa/SearchTex.h"
#if defined(__clang__)
#pragma clang diagnostic pop
#elif defined(__GNUC__)
#pragma GCC diagnostic pop
#endif
}  // namespace smaa_tables
namespace {

// How long an acquire waits for a window image before the frame goes unshown.
constexpr uint64_t kAcquireWaitNs = 250'000'000;
// And once one has run out, until an image comes again: a window that isn't
// shown gets none for as long, and the game ran at four frames a second there.
constexpr uint64_t kAcquireStuckNs = 16'000'000;
// How long a window's surface may keep being lost before the run ends: a
// monitor switched off, a driver restarted or a remote session taking over
// needs seconds, and five frames were a tenth of one.
constexpr auto kSurfaceGoneFor = std::chrono::seconds(30);
// How long a present waits for the last one to reach the display (last_shown).
constexpr uint64_t kShownWaitNs = 100'000'000;
// How long the frame before may keep the GPU before this one's end no longer waits for it (keep_short).
constexpr uint64_t kFrameBeforeWaitNs = 100'000'000;
// How long the GPU may take over a submission before the log says it's waited for.
constexpr int kGpuSilent = 5;  // seconds
// And before the run ends, with the reason.
constexpr int kGpuGone = 30;

// Where red is in a 4-byte texel of an 8-bit colour format: byte 0 (RGBA
// order: R8G8B8A8 and the packed A8B8G8R8, whose low byte is red), byte 2
// (BGRA: B8G8R8A8), or -1 for a format of another size, which read() can't
// take as it is.
int red_byte(VkFormat f) {
    switch (f) {
        case VK_FORMAT_R8G8B8A8_UNORM:
        case VK_FORMAT_R8G8B8A8_SRGB:
        case VK_FORMAT_A8B8G8R8_UNORM_PACK32:
        case VK_FORMAT_A8B8G8R8_SRGB_PACK32: return 0;
        case VK_FORMAT_B8G8R8A8_UNORM:
        case VK_FORMAT_B8G8R8A8_SRGB: return 2;
        default: return -1;
    }
}

// A VkResult by its name (a log read in a bug report said only "-4"),
// with what the player can do about the common failures (as Simpsons Road Rage).
std::string vk_result_text(VkResult r) {
    const char* name = nullptr;
    const char* hint = nullptr;
    switch (r) {
        case VK_ERROR_OUT_OF_HOST_MEMORY: name = "VK_ERROR_OUT_OF_HOST_MEMORY"; hint = "the computer ran out of memory: close other programs"; break;
        case VK_ERROR_OUT_OF_DEVICE_MEMORY:
            name = "VK_ERROR_OUT_OF_DEVICE_MEMORY";
            hint = "the graphics card ran out of memory: lower the render resolution in the settings menu, or \"Largest replacement\" with a texture pack";
            break;
        case VK_ERROR_INITIALIZATION_FAILED: name = "VK_ERROR_INITIALIZATION_FAILED"; hint = "update the graphics driver"; break;
        case VK_ERROR_DEVICE_LOST:
            name = "VK_ERROR_DEVICE_LOST";
            hint = "the graphics driver stopped or reset the GPU: update the driver; if it keeps happening, report it with this log";
            break;
        case VK_ERROR_MEMORY_MAP_FAILED: name = "VK_ERROR_MEMORY_MAP_FAILED"; break;
        case VK_ERROR_LAYER_NOT_PRESENT: name = "VK_ERROR_LAYER_NOT_PRESENT"; break;
        case VK_ERROR_EXTENSION_NOT_PRESENT: name = "VK_ERROR_EXTENSION_NOT_PRESENT"; hint = "update the graphics driver"; break;
        case VK_ERROR_FEATURE_NOT_PRESENT: name = "VK_ERROR_FEATURE_NOT_PRESENT"; hint = "update the graphics driver"; break;
        case VK_ERROR_INCOMPATIBLE_DRIVER:
            name = "VK_ERROR_INCOMPATIBLE_DRIVER";
            hint = "the graphics driver has no Vulkan 1.3: update it (on macOS, MoltenVK)";
            break;
        case VK_ERROR_TOO_MANY_OBJECTS: name = "VK_ERROR_TOO_MANY_OBJECTS"; break;
        case VK_ERROR_FORMAT_NOT_SUPPORTED: name = "VK_ERROR_FORMAT_NOT_SUPPORTED"; break;
        case VK_ERROR_FRAGMENTED_POOL: name = "VK_ERROR_FRAGMENTED_POOL"; break;
        case VK_ERROR_OUT_OF_POOL_MEMORY: name = "VK_ERROR_OUT_OF_POOL_MEMORY"; break;
        case VK_ERROR_SURFACE_LOST_KHR: name = "VK_ERROR_SURFACE_LOST_KHR"; break;
        case VK_ERROR_NATIVE_WINDOW_IN_USE_KHR: name = "VK_ERROR_NATIVE_WINDOW_IN_USE_KHR"; break;
        case VK_ERROR_OUT_OF_DATE_KHR: name = "VK_ERROR_OUT_OF_DATE_KHR"; break;
        case VK_ERROR_UNKNOWN: name = "VK_ERROR_UNKNOWN"; break;
        default: break;
    }
    std::string text = name ? std::string(name) + " (" + std::to_string(int(r)) + ")" : "VkResult " + std::to_string(int(r));
    if (hint) text += std::string("; ") + hint;
    return text;
}

// The answers a present or an acquire gives, short, for the log.
std::string present_answer(VkResult r) {
    switch (r) {
        case VK_SUCCESS: return "ok";
        case VK_SUBOPTIMAL_KHR: return "suboptimal";
        case VK_ERROR_OUT_OF_DATE_KHR: return "out of date";
        case VK_ERROR_SURFACE_LOST_KHR: return "surface lost";
        case VK_TIMEOUT:
        case VK_NOT_READY: return "none free";
        default: return "VkResult " + std::to_string(int(r));
    }
}

// VK_EXT_full_screen_exclusive's, whose header (vulkan_win32.h) wants all of
// Windows': said to the driver, it leaves the screen to the desktop.
constexpr char kFullScreenExclusive[] = "VK_EXT_full_screen_exclusive";
struct FullScreenExclusiveInfo {  // VkSurfaceFullScreenExclusiveInfoEXT
    VkStructureType type;
    void* next;
    int32_t exclusive;  // VkFullScreenExclusiveEXT
};
constexpr VkStructureType kFullScreenExclusiveInfo = VK_STRUCTURE_TYPE_SURFACE_FULL_SCREEN_EXCLUSIVE_INFO_EXT;
constexpr int32_t kFullScreenDisallowed = 2;

// VK_KHR_portability_subset's features, whose header (vulkan_beta.h) volk
// leaves out. Each is off unless it's asked for as the device is made.
struct PortabilityFeatures {  // VkPhysicalDevicePortabilitySubsetFeaturesKHR
    VkStructureType sType = VkStructureType(1000163000);  // (its name is left out with it)
    void* pNext = nullptr;
    VkBool32 constantAlphaColorBlendFactors = 0, events = 0, imageViewFormatReinterpretation = 0, imageViewFormatSwizzle = 0;
    VkBool32 imageView2DOn3DImage = 0, multisampleArrayImage = 0, mutableComparisonSamplers = 0, pointPolygons = 0;
    VkBool32 samplerMipLodBias = 0, separateStencilMaskRef = 0, shaderSampleRateInterpolationFunctions = 0;
    VkBool32 tessellationIsolines = 0, tessellationPointMode = 0, triangleFans = 0, vertexAttributeAccessBeyondStride = 0;
};

}  // namespace
void stop_run(const std::string& text) {
    if (t_catches == Catches::AnyFailure) throw DeviceLost{text};
    std::fflush(stdout);
    qilin::say_build_line(stderr);
    std::fprintf(stderr, "qilin: %s\n", text.c_str());
    if (qilin::g_before_stop) qilin::g_before_stop();  // a save under way keeps its copy: _Exit would drop it
    qilin::report_fatal(text.c_str());  // shown on iPadOS (fatal.hpp)
    std::fflush(stderr);
    // At once, without exit's destructors: they wait on the render thread
    // and the GPU, which after a lost device never answer (the window hung).
    // (A GPU lost as the game closes costs the player nothing: no error.)
    const int leaving = qilin::g_leaving.load();
    std::_Exit(leaving >= 0 ? leaving : 3);
}
bool check_uniforms() {
    static const bool on = [] { const char* e = std::getenv("QILIN_CHECK_UNIFORMS"); return e && *e == '1'; }();
    return on;
}
namespace {
std::string running_state(VkResult r);  // what the renderer was doing, for the message (below the class)
void note_lost();  // the renderer last made is on a lost device (below the class)
bool on_lost_device();  // whether it is one, asked of the device (below the class)
// (Most calls have no way to say that the device is lost: vkAllocateMemory,
// vkMapMemory, vkCreate... fail on one with another word. So it is asked.)
[[noreturn]] void fatal(const char* what, VkResult r) {
    const bool lost = r == VK_ERROR_DEVICE_LOST || on_lost_device();
    const std::string text = std::string("Vulkan: ") + what + " failed: " + vk_result_text(r) +
                             (lost && r != VK_ERROR_DEVICE_LOST ? ", as the device is lost" : "") + running_state(lost ? VK_ERROR_DEVICE_LOST : r);
    if (lost && t_catches != Catches::None) {
        note_lost();
        throw DeviceLost{text};
    }
    stop_run(text);
}
void check(VkResult r, const char* what) {
    if (r != VK_SUCCESS) fatal(what, r);
}
}  // namespace
void overlay_failed(int result) {
    if (t_catches == Catches::Loss && (result == VK_ERROR_DEVICE_LOST || on_lost_device())) fatal("a call of the settings menu's", VkResult(result));
}
namespace {

// How far off a thing takes a surface's light, for the ambient occlusion: the
// game's units.
constexpr float kOcclusionReach = 40.0f;

// A part of an image, in its pixels.
struct Part {
    int32_t x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    bool empty() const { return x1 <= x0 || y1 <= y0; }
    bool holds(const Part& o) const { return o.empty() || (o.x0 >= x0 && o.y0 >= y0 && o.x1 <= x1 && o.y1 <= y1); }
    void add(const Part& o) {
        if (o.empty()) return;
        if (empty()) *this = o;
        else x0 = std::min(x0, o.x0), y0 = std::min(y0, o.y0), x1 = std::max(x1, o.x1), y1 = std::max(y1, o.y1);
    }
    VkRect2D rect() const { return {{x0, y0}, {uint32_t(x1 - x0), uint32_t(y1 - y0)}}; }
};

struct Target {
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    // A depth target's views of each aspect alone, made by its first
    // pack_depth and kept with it (freed with the image).
    VkImageView depth_view = VK_NULL_HANDLE, stencil_view = VK_NULL_HANDLE;
    VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkImageAspectFlags aspect = 0;
    uint32_t width = 0, height = 0;    // the image's, in pixels
    uint32_t sx = 1, sy = 1;           // the render resolution's scale: the game's size is width / sx by height / sy
    bool own_scale = false;            // sx and sy are the target's own (create_render_target): a new render resolution leaves them
    bool away = false;                 // in the computer's memory, the GPU's own having had no room (bring_back)
    VkFormat format = VK_FORMAT_UNDEFINED;
    VkImageUsageFlags usage = 0;
    // The last stretch (stretch_) whose frame commands wrote it or changed its
    // layout, and the last whose frame commands used it at all (begin_early).
    uint64_t written = ~0ull, touched = ~0ull;
    // The stretch in which another image took its place (begin_early).
    uint64_t rested = ~0ull;
    // A texture drawn into: whether every texel outside `drawn` is known to
    // hold 0 (begin_pass), and all that the draws of the last frame it was
    // drawn in and of this one have covered.
    bool blank = false;
    Part drawn, drawn_before, drawn_now;
    uint64_t drawn_frame = 0;
};

bool same_shape(const Target& a, const Target& b) {
    return a.format == b.format && a.usage == b.usage && a.aspect == b.aspect && a.width == b.width && a.height == b.height;
}

// The pipeline stages and accesses that go with an image layout, for barriers.
void layout_use(VkImageLayout layout, VkPipelineStageFlags2& stage, VkAccessFlags2& access) {
    switch (layout) {
        case VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL:
            stage = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
            access = VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
            break;
        case VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL:
            stage = VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
            access = VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
            break;
        case VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL:
            stage = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
            access = VK_ACCESS_2_TRANSFER_READ_BIT;
            break;
        case VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL:
            stage = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
            access = VK_ACCESS_2_TRANSFER_WRITE_BIT;
            break;
        case VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL:  // sampled by draws, or by FSR's passes
            stage = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
            access = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
            break;
        case VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL:  // a depth target sampled (pack_depth, FSR 3's passes)
            stage = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
            access = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
            break;
        case VK_IMAGE_LAYOUT_GENERAL:  // written by FSR's passes, read and written by FSR 3's
            stage = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
            access = VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
            break;
        default:  // undefined: nothing to wait for
            stage = VK_PIPELINE_STAGE_2_NONE;
            access = VK_ACCESS_2_NONE;
            break;
    }
}

VKAPI_ATTR VkBool32 VKAPI_CALL on_debug_message(VkDebugUtilsMessageSeverityFlagBitsEXT severity, VkDebugUtilsMessageTypeFlagsEXT,
                                                const VkDebugUtilsMessengerCallbackDataEXT* data, void* user) {
    if (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) ++*static_cast<uint32_t*>(user);
    std::fprintf(stderr, "qilin: Vulkan validation: %s\n", data && data->pMessage ? data->pMessage : "(no message)");
    return VK_FALSE;
}

bool has(const std::vector<VkExtensionProperties>& list, const char* name) {
    return std::ranges::any_of(list, [&](const VkExtensionProperties& e) { return std::strcmp(e.extensionName, name) == 0; });
}

// How a texture's texels are kept (packing_for): RGBA8, or fewer channels
// spread back by the view.
enum class Packing : uint8_t { Rgba, Grey, GreyAlpha, Alpha, RedGreen };
// What the present pass's shader does (present_fs).
struct PresentShape {
    bool smooth = false, crt = false, colours = false;
    bool sideways = false;  // turned a quarter: the frame's x runs along the window image's y
    uint32_t taps_x = 1, taps_y = 1;
    bool fading = false;    // the colour matrix changes across the triangles (what is beside the picture), and the steps between two levels are strewn
};

class VulkanRenderer final : public Renderer {
public:
    ~VulkanRenderer() override { destroy(); }
    bool init(const Config& config, std::string* error);

    const std::string& device_name() const override { return device_name_; }
    const std::vector<std::string>& cards() const override { return cards_; }
    const Config& config() const override { return config_; }
    void clear(const Rect* rects, uint32_t count, uint32_t flags, const float rgba[4], float depth, uint32_t stencil) override;
    void present() override { flip(true); }
    void present_unseen() override { flip(false); }
    void flip(bool seen);  // the frame's end, shown in the window or not
    uint64_t frames_presented() const override { return frames_; }
    uint32_t back_index() const override { return back_; }
    uint32_t front_index() const override { return front_; }
    void flush() override {
        end_pass(EndWhy::Flush);
        submit();
    }
    void park(bool parked) override {
        if (!parked) {
            swap_stale_ = true;  // the layer may have changed while away
            return;
        }
        flush();
        drop_early_image();
        vkDeviceWaitIdle(device_);
    }
    uint32_t create_texture(const TextureData& data) override;
    void destroy_texture(uint32_t id) override;
    bool arena_alloc(uint32_t vertices, uint32_t* first) override;
    float* arena_attribute(uint32_t attribute, uint32_t first) override;
    void arena_free(uint32_t first, uint32_t vertices) override;
    Counts counts() const override {
        Counts k = counts_;
        k.planes = segments_made_.load();
        return k;
    }
    void draw(const DrawCmd& cmd) override;
    void prepare(const DrawCmd& cmd) override;
    void make_ahead(std::vector<PipelineRecipe> recipes) override;
    AheadCount ahead_count() override {
        std::lock_guard<std::mutex> hold(ahead_.lock);
        return {ahead_.given, ahead_.count, ahead_.taken, ahead_.running != 0};
    }
    uint32_t create_render_target(uint32_t width, uint32_t height, uint32_t scale) override;
    void set_target_scale(uint32_t id, uint32_t scale) override;
    void copy_frame_to_target(uint32_t frame_index, uint32_t target_id, const std::vector<CopyRegion>& regions) override;
    uint32_t create_depth_target(uint32_t width, uint32_t height) override;
    void set_render_target(uint32_t id, uint32_t depth) override;
    bool pack_depth(uint32_t depth_target, uint32_t render_target) override;
    void make_pack_layout();
    bool packs_depth() const override { return depth_sampled_; }
    Image read_front_buffer() override { return read(color_[front_]); }
    Image read_front_buffer_full() override { return read(color_[front_], true); }
    void present_again() override;
    bool acquire_early() override;
    bool keeps_short() const override { return keeps_short_; }
    void set_picture(const Picture& p) override {
        if (p.vsync != picture_.vsync || p.low_latency != picture_.low_latency || p.adaptive_vsync != picture_.adaptive_vsync ||
            p.own_rotation != picture_.own_rotation || p.exclusive != picture_.exclusive || p.window_anew != picture_.window_anew)
            swap_stale_ = true;  // a new swapchain
        // Turned off, or asked for less: what there was no memory for is tried again when it is next on.
        if (picture_.smaa && !p.smaa) again_ |= kRefusedSmaa;
        if (picture_.fsr && !p.fsr) again_ |= kRefusedFsr1;
        if (picture_.fsr3 && (!p.fsr3 || p.fsr3_ratio > picture_.fsr3_ratio)) again_ |= kRefusedFsr3;
        if (picture_.fsr3_fg && !p.fsr3_fg) again_ |= kRefusedBetween;
        if ((picture_.occlusion > 0 && p.occlusion <= 0) || (picture_.glow > 0 && p.glow <= 0)) again_ |= kRefusedEffects;
        const bool levels = p.brightness != picture_.brightness || p.contrast != picture_.contrast || p.gamma != picture_.gamma;
        picture_ = p;
        if (levels && gamma_set_) make_ramp();
    }
    void set_anisotropy(uint32_t level) override { anisotropy_ = std::clamp<uint32_t>(level, 1, max_anisotropy_); }
    uint32_t max_anisotropy() const override { return max_anisotropy_; }
    bool overlay(Overlay& out) const override {
        if (!surface_ || !swapchain_ || !present_pass_) return false;
        out.instance = instance_;
        out.physical_device = gpu_;
        out.device = device_;
        out.queue_family = queue_family_;
        out.queue = queue_;
        out.format = uint32_t(swap_format_);
        out.software = software_;
        // The overlay's buffers are a ring of `images`, rewritten (or grown,
        // the old ones destroyed) as each comes round again: as many as the
        // submissions that can be in flight and one more, or a menu drawn
        // with a short swapchain (vsync off, the GPU behind) rewrote buffers
        // the GPU was still reading (a garbled menu, or a fault).
        out.images = std::max<uint32_t>(uint32_t(swap_images_.size()), slot_count_ + 1);
        out.min_images = std::max<uint32_t>(2, uint32_t(swap_images_.size()) - 1);
        return true;
    }
    void set_overlay(std::function<void(const OverlayPass&)> draw) override { overlay_ = std::move(draw); }
    std::string state_text(VkResult r) const;  // running_state's
    bool device_lost() const { return ask_fence_ && vkGetFenceStatus(device_, ask_fence_) == VK_ERROR_DEVICE_LOST; }  // (from any thread)
    // Milliseconds since t0, added to a wait's sums.
    static void waited(double& cost, double& stat, std::chrono::steady_clock::time_point t0) {
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        cost += ms, stat += ms;
    }
    const Picture& picture() const override { return picture_; }
    Picture picture_;
    bool software_ = false;  // pick_device's choice draws on the processor
    uint32_t anisotropy_ = 1, max_anisotropy_ = 1;
    std::function<void(const OverlayPass&)> overlay_;
    Image read_back_buffer() override { return read(color_[back_]); }
    Image read_shown(uint32_t width, uint32_t height) override;
    Image read_presented(uint32_t width, uint32_t height, uint32_t turn) override;
    Image read_frame_buffer(uint32_t index) override {
        return index < color_.size() ? read(color_[index]) : Image{};
    }
    void write_frame_buffer(uint32_t index, const Image& image) override {
        if (index < color_.size()) write(color_[index], image);
    }
    void write_frame_buffer_rect(uint32_t index, uint32_t x, uint32_t y, const Image& image) override {
        if (index < color_.size()) write(color_[index], image, x, y);
    }
    Image read_render_target(uint32_t id) override {
        const auto it = render_targets_.find(id);
        return it != render_targets_.end() ? read(it->second) : Image{};
    }
    void write_render_target(uint32_t id, const Image& image) override {
        if (const auto it = render_targets_.find(id); it != render_targets_.end()) write(it->second, image);
    }
    void show_front() override {
        end_pass(EndWhy::Show);
        fg_pair_ = false;
        show(color_[front_]);
        keep_short(true);
    }
    void set_gamma_ramp(const uint8_t ramp[3][256]) override;
    uint32_t validation_errors() const override { return validation_errors_ + state_errors_; }
    void watch_recorded(bool on) override;
    std::vector<RecordedDraw> take_recorded() override { return std::exchange(recorded_, {}); }
    Costs take_costs() override { return std::exchange(costs_, {}); }
    void set_resolution_scale(uint32_t x, uint32_t y) override;
    uint32_t resolution_scale_x() const override { return config_.scale_x; }
    uint32_t resolution_scale_y() const override { return config_.scale_y; }
    void end_scene(const SceneEnd& s) override {
        scene_.asked = true;
        if (scene_.active && !scene_.ended) finish_scene(&s);
    }
    void scene_effects(const SceneEffects& e) override;
    void narrow(float left, float right, float strength) override {
        narrow_ = {std::clamp(left, 0.0f, 1.0f), std::clamp(right, 0.0f, 1.0f), std::clamp(strength, 0.0f, 1.0f)};
    }

private:
    bool create_instance(std::string* error);
    bool pick_device(std::string* error);
    bool create_device();  // false: the driver can't start it (cant_start_), and there may be another
    // An image of the game's width × height (0: the frame buffers'), made at the render resolution.
    Target create_target(VkFormat format, VkImageUsageFlags usage, VkImageAspectFlags aspect, uint32_t width = 0, uint32_t height = 0,
                         uint32_t scale = 0);
    Target rescaled(Target& t, uint32_t scale);  // an image of its shape at another scale, its picture scaled into it
    Target create_image(VkFormat format, VkImageUsageFlags usage, VkImageAspectFlags aspect, uint32_t width, uint32_t height);
    bool going_ = false;  // in destroy()
    // While this is on, an image there is no memory for comes back empty (no
    // image) instead of ending the run: for what the game can be shown without.
    bool may_refuse_ = false;
    struct MayRefuse {
        explicit MayRefuse(bool& flag) : on(flag), was(flag) { on = true; }
        ~MayRefuse() { on = was; }  // (one within another: a screenshot whose FSR 1 images are made for it)
        MayRefuse(const MayRefuse&) = delete;
        MayRefuse& operator=(const MayRefuse&) = delete;
        bool& on;
        const bool was;
    };
    // While this is on too, such an image comes back empty where the GPU's own
    // memory has no room for it but for the replacement pictures there
    // (Texture::replaces): those give way first (went_short), and it is tried
    // again, before it is made in the computer's memory, slower, or left out.
    bool pictures_first_ = false;
    VkDeviceSize replaced_bytes_ = 0;  // those pictures' texels
    void went_short(uint32_t what) {
        if (!replaced_bytes_) g_left_out |= what;  // (first: the host reads the other one before it)
        (replaced_bytes_ ? g_short : g_refused) |= what;
    }
    // While this is on, an image is made in the GPU's own memory or not at all.
    bool own_only_ = false;
    bool away_ = false;  // whether the last image_memory gave the computer's
    void bring_back();   // images made there, into the GPU's own where it has room by now
    bool give_up_pictures();  // the replacement pictures gone at once, for an image the game can't do without; false: there were none
    // Memory the CPU writes, mapped, for a buffer: of the type `first`, or any
    // other such type. None: null, and the host is asked to let go of some.
    // `waits` (the render thread): what is given back is waited for first.
    struct Mapped {
        VkDeviceMemory memory = VK_NULL_HANDLE;
        uint8_t* at = nullptr;
        uint32_t type = 0;
    };
    Mapped mapped_memory(const VkMemoryRequirements& req, uint32_t first, bool waits);
    // vkQueueSubmit2, tried again for some seconds while memory is short.
    void queue_submit(uint32_t batches, const VkSubmitInfo2* infos, VkFence fence);
    // A target for the game, which can't do without one: with no memory for
    // it, its own scale, then the render resolution, is lowered until it fits.
    Target create_needed_target(VkFormat format, VkImageUsageFlags usage, VkImageAspectFlags aspect, uint32_t width, uint32_t height, uint32_t scale = 0);
    bool rescale_targets();  // set_resolution_scale's work; false: no memory for one of them
    std::vector<std::pair<VkPhysicalDevice, std::string>> cant_start_;  // whose vkCreateDevice failed, and with what
    // FSR 1 (fsr/): EASU scales the frame to the size it's shown at, RCAS
    // sharpens that, both compute passes into images of that size, which
    // the present pass then samples one to one.
    VkDescriptorSetLayout fsr_set_layout_ = VK_NULL_HANDLE;
    VkPipelineLayout fsr_layout_ = VK_NULL_HANDLE;
    VkPipeline fsr_pipelines_[2] = {};  // EASU, RCAS
    Target fsr_images_[2];              // their outputs
    bool fsr_objects(uint32_t width, uint32_t height);  // made, at this size, before the frame's commands; false: no memory for them
    uint64_t fsr_refused_ = UINT64_MAX;  // the pixels there was no memory for: not tried again at as many
    Target& run_fsr(Target& frame);
    // What is beside a picture narrower than the window (Picture::beside): the
    // picture's part of the frame, made smaller and smaller and larger again
    // by linear blits, which leaves its colours without its shapes; mirrored
    // at its edges and darker outwards by record_present.
    struct Narrow {
        float left = 0, right = 1, strength = 1;
    } narrow_;
    static constexpr std::array<VkExtent2D, 6> kSoftSizes{{{256, 192}, {128, 96}, {64, 48}, {32, 24}, {16, 12}, {8, 6}}};
    Target soft_images_[kSoftSizes.size()];
    void soften(Target& frame, float left, float right);  // into soft_images_[1], to be sampled
    // SMAA 1x (smaa/): edge detection, blending weights and neighbourhood
    // blending, three full-screen passes over the frame at its own size,
    // before FSR and the present pass.
    VkDescriptorSetLayout smaa_set_layout_ = VK_NULL_HANDLE;
    VkPipelineLayout smaa_layout_ = VK_NULL_HANDLE;
    VkPipeline smaa_pipelines_[3] = {};
    Target smaa_images_[3];  // the edges, the blending weights, the result
    uint32_t smaa_area_ = 0, smaa_search_ = 0;  // SMAA's lookup textures
    bool smaa_objects(const Target& frame);  // as fsr_objects
    uint64_t smaa_refused_ = UINT64_MAX;     // as fsr_refused_
    Target& run_smaa(Target& frame);
    // FSR 3 (fsr3/): in a frame after one whose scene the game's side ended
    // (end_scene), the draws into the back buffer are the scene's until it
    // ends again: each frame offset by AMD's jitter, a fraction of a pixel,
    // and, upscaling, drawn into the top left of the back buffer at the
    // render size (its size over the picture's fsr3_ratio). At its end FSR 3
    // makes the whole frame from it into the back buffer, and what's drawn
    // after (the HUD) is drawn as it is.
    fsr3::Inputs fsr3_;  // the motion vectors and the output (fsr3_upscale.hpp: the upscaler)
    int fsr3_ready_ = -1;                  // made (1), not to be had on this device (0), not tried yet (-1)
    // Off (0) though the device can do it: it had no memory for the images, or a frame of it failed.
    bool fsr3_short_ = false, fg_short_ = false, effects_short_ = false;
    uint32_t again_ = 0;  // Refused bits: to be tried again (set_picture, try_refused; all, once less is drawn), from the next frame (try_again)
    void try_again();
    void copy_scaled(Target& from, Target& to);  // a colour image's picture into another's shape; a depth image is cleared
    void all_sets_anew();  // the texture sets named images that are gone; nothing is in flight
    bool storage_without_format_ = false;  // the device was made with format-less storage images (FSR 3)
    struct Scene {
        bool active = false;  // this frame's back-buffer draws are FSR 3's scene
        bool ended = false;   // finish_scene ran this frame: draws are as they are
        bool asked = false;   // the game's side ended a scene this frame
        bool reset = true;    // the next run starts its history afresh
        uint32_t width = 0, height = 0;  // the render size, in the back buffer's top left
        float scale_x = 1, scale_y = 1;  // the render size over the back buffer's
        float jitter_x = 0, jitter_y = 0;  // this frame's, render pixels
        float lod_bias = 0;                // added to its textures' (start_scene)
        uint32_t index = 0;  // into the jitter sequence
        uint32_t depth = Renderer::kDeviceDepth;  // the depth the scene's draws used (as rt_depth_)
        std::chrono::steady_clock::time_point last{};
    } scene_;
    // FSR 3's frame generation (Picture::fsr3_fg): after a frame FSR 3
    // upscaled, the frame halfway between it and the one before, made from
    // both (the scene's copy before the HUD, the whole frame with it), its
    // depth and motion, and shown before it.
    int fg_ready_ = -1;  // as fsr3_ready_
    bool fg_due_ = false;  // this frame's scene was upscaled (and copied): a frame can be made before it
    bool fg_missed_ = false;  // none was made for one since (a page over the room): the next has no last frame to go from
    bool fg_pair_ = false;  // the frame shown last (or now) has one made before it: two presents
    uint64_t fg_frame_ = 0;
    uint64_t fg_made_ = 0;  // frames made and shown (QILIN_GPU_STATS)
    Target fg_hudless_{}, fg_with_hud_{}, fg_out_{};  // RGBA8, the back buffer's size
    Fsr3UpscaleInput fg_last_{};  // what the scene was upscaled with
    void make_frame_between();  // at the present, before the frame is shown
    Target* scene_depth();      // the depth the scene's draws used
    bool in_scene() const { return scene_.active && !scene_.ended && current_rt_ == 0; }
    void start_scene();                       // at a present, for the next frame
    // The optional effects on the scene (effects/), made when one is first on.
    effects::SceneEffects effects_;
    int effects_ready_ = -1;  // as fsr3_ready_
    void finish_scene(const SceneEnd* s);     // FSR 3 over the scene (no camera, nothing known: s null)
    // The upscaled scene's depth at the frame's size, for the rest of a frame
    // that draws more of the room after the scene's end (DrawCmd::after_scene),
    // writes depth then, or clears a part of it: the scene's own is in the top
    // left, and hid what came after in the wrong places. Made only then, in an
    // image of its own (frame generation reads the scene's at the present).
    Target whole_depth_;
    bool whole_depth_on_ = false;     // depth_target() is that, for the scene's
    bool scene_depth_gone_ = false;   // cleared whole since the scene's end: nothing of it to enlarge
    VkPipeline whole_depth_pipeline_ = VK_NULL_HANDLE;
    void make_whole_depth_pipeline();
    void enlarge_scene_depth();
    // Depth targets packed as the console's D24S8 words (pack_depth): one
    // full-screen pass reading the depth and stencil aspects.
    VkDescriptorSetLayout pack_set_layout_ = VK_NULL_HANDLE;
    VkPipelineLayout pack_layout_ = VK_NULL_HANDLE;
    VkPipeline pack_pipeline_ = VK_NULL_HANDLE;
    bool depth_sampled_ = false;  // the depth format can be sampled
    Target& target() { return current_rt_ ? render_targets_.at(current_rt_) : color_[back_]; }  // what draws and clears go to
    // The depth buffer draws and clears use, or null.
    Target* depth_target() {
        const uint32_t d = rt_depth_;
        if (whole_depth_on_ && current_rt_ == 0 && d == scene_.depth) return &whole_depth_;
        if (d == Renderer::kDeviceDepth) return depth_.image ? &depth_ : nullptr;
        auto it = depth_targets_.find(d);
        return it == depth_targets_.end() ? nullptr : &it->second;
    }
    bool target_has_depth() { return depth_target() != nullptr; }
    uint32_t memory_type(uint32_t allowed, VkMemoryPropertyFlags wanted) const;
    // drawn: for an image the GPU draws into, which it should be the last to
    // move out of its own memory (VK_EXT_memory_priority).
    VkDeviceMemory image_memory(const VkMemoryRequirements& req, bool drawn = false);
    std::string memory_text() const;  // how much of the GPU's memory is used, for messages
    // A name for a Vulkan object in the validation layer's messages and in
    // RenderDoc: with either asked for (QILIN_VK_VALIDATION, QILIN_VK_NAMES=1).
    template <class Handle>
    void name(VkObjectType type, Handle handle, const std::string& text) const {
        if (!names_ || !handle) return;
        VkDebugUtilsObjectNameInfoEXT info{VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT};
        info.objectType = type;
        info.objectHandle = (uint64_t)handle;  // (a pointer, or on 32 bits a number)
        info.pObjectName = text.c_str();
        vkSetDebugUtilsObjectNameEXT(device_, &info);
    }
    void name(const Target& t, const std::string& text) const {
        name(VK_OBJECT_TYPE_IMAGE, t.image, text);
        name(VK_OBJECT_TYPE_IMAGE_VIEW, t.view, text);
    }
    bool names_ = false;
    // Extensions used where the device has them (create_device).
    bool memory_priority_ = false, memory_budget_ = false, device_fault_ = false, present_wait_ext_ = false;
    void destroy();

    void record();                                   // makes sure the frame's command buffer is recording
    void transition(Target& t, VkImageLayout to, bool discard = false);  // discard: what it holds isn't wanted any more
    void begin_pass();                               // makes sure the render pass is open, applying pending clears
    // What ends a pass (for QILIN_GPU_STATS): each pass on a tile-based GPU
    // stores its attachments, and the one after loads them again.
    enum class EndWhy : uint8_t {
        Other, Present, Show, Flush, Write, Read, Submission, Upload, Destroy, Copy, Scale, CreateTarget, PackDepth, SetTarget, SampleTarget, Larger, Count
    };
    void end_pass(EndWhy why = EndWhy::Other);
    bool pass_part_ = false;  // the open pass covers only FSR 3's scene, not the whole back buffer
    // QILIN_GPU_STATS=1: the GPU's work for the frames, printed every 300
    // frames: render passes, what their attachments load and store (the
    // memory traffic a tile-based GPU has for them), why each ended, clears
    // inside passes, texture uploads, the gamma ramp.
    struct GpuStats {
        bool on = false;
        uint64_t frames = 0, passes = 0, target_passes = 0, stretches = 0;
        uint64_t color_loads = 0, color_clears = 0, depth_loads = 0, depth_clears = 0, depth_passes = 0;
        uint64_t loaded = 0, stored = 0, depth_stored = 0;  // bytes
        uint64_t ends[size_t(EndWhy::Count)] = {};
        uint64_t shadow_marks = 0, shadow_mark_passes = 0;  // FSR 3's shadow mask (draw_shadow_marks)
        uint64_t clear_attachments = 0, uploads = 0, upload_bytes = 0, gamma_sets = 0, gamma_identity = 0;
        uint64_t textures = 0, texture_bytes = 0;
        uint64_t compact_textures[5] = {}, compact_bytes[5] = {};  // by Packing
        VkDeviceSize pass_color = 0, pass_depth = 0;  // the open pass's attachments' bytes
        VkImage pass_depth_image = VK_NULL_HANDLE;
        // Depth stored by a pass and next cleared whole, never read: bytes.
        uint64_t depth_stored_unread = 0;
        std::unordered_map<VkImage, VkDeviceSize> depth_unread;
        // The GPU's own time, by timestamps: each submission from its first
        // command to its last, and the present pass (SMAA, FSR, scaling, the
        // menu) within it. Milliseconds, summed.
        double gpu_ms = 0, present_ms = 0, occlusion_ms = 0, glow_ms = 0;
        double gpu_wait_ms = 0, display_wait_ms = 0;  // this thread's waits (Costs)
        uint64_t kept_short = 0;  // frames the game waited for (Picture::shortest)
        uint64_t barriers = 0, submissions = 0, pipelines = 0;
        double pipeline_ms = 0, pipeline_frame_ms = 0, pipeline_worst_ms = 0;  // draws' waits for pipelines: all, this frame's, the worst frame's
        VkDeviceSize ring_peak = 0, staging = 0, staging_peak = 0;  // bytes: of a slot's ring, of a submission's staging buffers
        uint32_t slot_vertices_peak = 0;                            // of a slot's own vertices
        uint64_t arena_drawn = 0, arena_copied = 0;  // bytes of the arena's vertices (card_vertices)
        uint32_t arena_end = 0, arena_inputs = 0, own_inputs = 0;   // the arena's highest vertex drawn and the attributes read from it, and from draws' own
    } stats_;
    // QILIN_GPU_STATS's timestamps, for each slot: its submission's start and
    // end, the present pass's, the early commands', and three times an
    // effect's (scene_effects); and a tick's nanoseconds.
    static constexpr uint32_t kTimes = 12;
    VkQueryPool times_ = VK_NULL_HANDLE;
    double tick_ns_ = 0;
    void print_stats();
    void print_memory() const;  // what the renderer holds, by kind
    // Ends the command buffer and submits it, moving to the next slot (which
    // waits for that slot's last submission); the submission can wait for a
    // semaphore before its transfers and signal one when done.
    void submit(VkSemaphore wait = VK_NULL_HANDLE, VkSemaphore signal = VK_NULL_HANDLE);
    // A submission's command buffers, in the order the GPU takes them:
    //  - the slot's `upload` (upload_commands), new textures' texels. No
    //    draw recorded so far can sample a texture made now, so its copy
    //    may go before all of them, and the open render pass goes on: on a
    //    tile-based GPU each new texture stored and loaded the frame again;
    //  - the slot's `early` (begin_early), textures' passes that run before
    //    the frame's, and the frame's own (cmd_): more than one pair of them
    //    where those textures' images have to be used twice (next_stretch);
    //  - the slot's `window` (window_commands), what is written into the
    //    window's image. It alone waits for the display to let go of that
    //    image: with the frame in one command buffer, all of its drawing
    //    stood still until then.
    VkCommandBuffer upload_commands();
    void window_commands();
    bool uploading_ = false;                 // the slot's upload buffer is recording
    VkCommandBuffer frame_cmd_ = VK_NULL_HANDLE;  // the frame's, ended, while cmd_ is the window's
    void show(Target& frame);                        // to the window: scaled into the swapchain, then presented
    bool make_swapchain(uint32_t width, uint32_t height);
    bool recreate_surface();                         // after VK_ERROR_SURFACE_LOST_KHR
    void queue_present(uint32_t index);              // swapchain image `index` to the display, its answer to presented()
    void presented(VkResult shown);                  // what vkQueuePresentKHR's answer asks for
    // With vsync and low latency on a swapchain of more than two images (the
    // least many Linux and Android drivers give): waits until the last frame
    // presented is on the display, as acquiring from two images does, so no
    // more than one finished frame ever waits for it. False: not yet.
    bool last_shown(uint64_t timeout_ns);
    // A frame's end with Picture::shortest: whether the game is to wait for the
    // next ones (short_queue.hpp), by what this one waited for; while it is, the
    // GPU has at most this one left to do when it goes on. `shown`: not one of
    // those left out while a cutscene runs fast.
    void keep_short(bool shown);
    ShortQueue short_queue_;
    std::atomic<bool> keeps_short_{false};  // (read on the game's thread)
    double held_display_ms_ = -1, held_card_ms_ = 0;  // this frame's waits; for the display its first image's alone (-1: none came yet)
    uint64_t frame_end_ = 0;                // submissions_ at the last frame's end
    uint64_t present_id_ = 0;        // the last one given to a present of this swapchain
    uint32_t present_misses_ = 0;    // waits in a row that ran out
    bool present_paced_ = false;     // this swapchain is waited on so
    bool present_ids_ = false;       // its presents carry ids: it can be (a window not shown stops the waiting for a while)
    // The wait for a window image: short once one ran out, until one comes.
    uint64_t acquire_wait_ns() const { return acquire_stuck_ ? kAcquireStuckNs : kAcquireWaitNs; }
    bool acquire_stuck_ = false;
    void choose_format(const std::vector<VkSurfaceFormatKHR>& formats);
    // Why nothing comes to the window, if nothing does (show_watch.hpp), and
    // how the first presents of a new kind of swapchain were answered.
    ShowWatch show_watch_;
    void not_shown(const std::string& why);
    std::string first_presents_;
    uint32_t first_left_ = 0;
    std::string swap_why_ = "none";  // the answer that had the swapchain made again
    bool surface_caps2_ = false, exclusive_ext_ = false;  // VK_KHR_get_surface_capabilities2, VK_EXT_full_screen_exclusive
    void suboptimal();                               // the swapchain still works but no longer matches the surface
    void create_draw_objects();
    VkDeviceSize ring_alloc(VkDeviceSize bytes, VkDeviceSize align, const void* data);  // into this submission's ring
    bool ring_room(VkDeviceSize bytes);  // so much is left in it, or in the next submission's, begun for it; false: no memory for one as large
    bool next_ring(VkDeviceSize bytes);
    bool draw_left_out();  // says it once
    bool told_left_out_ = false, told_smaller_ = false;
    void next_submission();                 // what's recorded submitted, the recording carried on in the next slot
    uint32_t own_vertices(uint32_t count);  // vertex indices for a draw's own vertices
    VkShaderModule shader(uint64_t key, const std::vector<uint32_t>* code);
    struct Build;
    VkPipeline pipeline(const DrawCmd& cmd, std::shared_ptr<Build>* pending);
    VkSampler sampler(const SamplerDesc& d);
    Image read(Target& t, bool full = false);
    void write(Target& t, const Image& image);
    void write(Target& t, const Image& image, uint32_t x, uint32_t y);  // a rectangle of it, in the game's pixels
    // Rows of a picture into an image being written (TRANSFER_DST), through
    // the ring, as many at a time as it takes: where there is no memory for a
    // staging buffer. `unit` rows go together; `fill` writes `count` from row `first` on.
    void copy_rows(const Target& to, VkOffset3D at, uint32_t width, uint32_t rows, uint32_t unit,
                   const std::function<void(uint8_t*, uint32_t first, uint32_t count)>& fill);

    Config config_;
    std::string device_name_;
    std::string card_;                // its name among cards_ (card_choice.hpp)
    std::vector<std::string> cards_;  // those that can draw the game
    bool best_failed_ = false;        // one that couldn't be started was the best, not the player's choice
    uint32_t validation_errors_ = 0;
    // Each draw's state compared with what its command buffer was told
    // (state_guard.hpp): with QILIN_CHECK_DRAW_STATE=1 or the validation
    // layers asked for, and while the recorded draws are watched.
    bool check_state_ = false, watch_recorded_ = false;
    uint32_t state_errors_ = 0;
    std::vector<RecordedDraw> recorded_;

    VkInstance instance_ = VK_NULL_HANDLE;
    VkDebugUtilsMessengerEXT messenger_ = VK_NULL_HANDLE;
    VkPhysicalDevice gpu_ = VK_NULL_HANDLE;
    VkPhysicalDeviceMemoryProperties memory_{};
    bool portability_subset_ = false;
    bool swizzled_views_ = true;  // image views may swap channels (packed textures need it)
    uint32_t queue_family_ = 0;
    VkDevice device_ = VK_NULL_HANDLE;
    VkQueue queue_ = VK_NULL_HANDLE;
    VkCommandPool pool_ = VK_NULL_HANDLE;
    VkCommandBuffer cmd_ = VK_NULL_HANDLE;
    VkFence fence_ = VK_NULL_HANDLE;

    // The window, when there is one.
    VkSurfaceKHR surface_ = VK_NULL_HANDLE;
    VkSwapchainKHR swapchain_ = VK_NULL_HANDLE;
    VkFormat swap_format_ = VK_FORMAT_UNDEFINED;
    VkColorSpaceKHR swap_space_ = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
    bool formats_asked_ = false;  // of this surface
    std::string swap_said_;       // the window's line last logged
    VkExtent2D swap_extent_{};
    uint32_t swap_turn_ = 0;  // quarter turns clockwise what's drawn into its images is given (Picture::own_rotation)
    // The window's size in pixels the swapchain was made for: what each frame
    // compares with. The surface may give an extent of its own (a window
    // past maxImageExtent, a compositor's clamp, points against pixels on a
    // HiDPI display), and comparing with that made the swapchain again,
    // with a wait for the device, every frame.
    VkExtent2D swap_asked_{};
    std::vector<VkImage> swap_images_;
    std::vector<VkImageView> swap_views_;  // when the window's images can be drawn into (present_pass_)
    bool present_pass_ = false;
    VkSemaphore acquired_ = VK_NULL_HANDLE;
    // The window image acquire_early took, with the semaphore its acquire
    // signals (the next present uses both; none: -1).
    int64_t early_index_ = -1;
    VkSemaphore early_signal_ = VK_NULL_HANDLE;
    VkSemaphore present_wait_ = VK_NULL_HANDLE;  // what the present's submission waits on
    std::vector<VkSemaphore> rendered_;  // one for each swapchain image, which its presentation waits for
    bool swap_stale_ = false;            // out of date or suboptimal: made again before the next frame
    // A lost surface (a display driver restarted, the window moved to a
    // display another adapter drives) is made again from the window before
    // the next frame, for kSurfaceGoneFor at most. A swapchain that stays
    // suboptimal is made again three times, then used as it is: each remake
    // waits for the device to idle, a stall every frame on a compositor
    // that always says so.
    bool surface_lost_ = false;
    std::chrono::steady_clock::time_point surface_gone_since_, surface_asked_;  // recreate_surface, while the window has none
    VkResult lost_as_ = VK_ERROR_SURFACE_LOST_KHR;  // what said so (make_swapchain)
    uint32_t surface_losses_ = 0;        // in a row
    std::chrono::steady_clock::time_point losing_since_{};  // the first of them
    std::chrono::steady_clock::time_point surface_made_{};  // the last time it was made again
    uint32_t suboptimal_remakes_ = 0;    // in a row
    bool acquired_suboptimal_ = false;   // the image to present came with VK_SUBOPTIMAL_KHR

    std::vector<Target> color_;  // the flip chain: back_ is drawn to, front_ was presented last
    uint32_t back_ = 0, front_ = 0;
    Target depth_;
    VkFormat depth_format_ = VK_FORMAT_UNDEFINED;
    VkBuffer readback_ = VK_NULL_HANDLE;
    VkDeviceMemory readback_memory_ = VK_NULL_HANDLE;
    VkDeviceSize readback_size_ = 0;
    uint64_t readback_frame_ = 0;  // the frame last read back in
    static constexpr uint64_t kReadbackFrames = 600;  // kept that long after it
    void drop_readback();
    void drop_pass_images();  // of the settings that are off

    bool recording_ = false, pass_open_ = false;
    // Vulkan's pipeline cache, loaded from config_.pipeline_cache and saved
    // there a few seconds after the last new pipeline (and at the end).
    VkPipelineCache pipeline_cache_ = VK_NULL_HANDLE;
    std::string cache_file_;  // that path, or this card's own beside it (load_pipeline_cache)
    bool takes_blocks_ = false;  // BC1-3 textures sampled as they are
public:
    bool takes_blocks() const override { return takes_blocks_; }
    bool takes_bc7_ = false;
    bool takes_bc7() const override { return takes_bc7_; }
    bool takes(const TextureData& t) const {
        return t.blocks == Blocks::None || ((t.blocks == Blocks::Bc7 ? takes_bc7_ : takes_blocks_) && t.depth == 1);
    }
    bool gpu_memory(uint32_t* used, uint32_t* allowed) const override;
    uint32_t picture_memory() const override;
    void try_refused(uint32_t what) override { again_ |= what; }
    bool wide_lines() const override { return wide_lines_; }
    bool wide_lines_ = false;
    bool bias_clamp_ = false;  // the device limits a depth bias (depthBiasClamp)
    float line_width_max_ = 1;
    float lod_bias_max_ = 2;  // the device's maxSamplerLodBias (Vulkan promises at least 2)
    // The device's maxImageDimension2D (Vulkan promises 4096; phones often
    // have 4096 or 8192): a larger texture is shrunk to it (shrink_to_fit).
    uint32_t max_image_2d_ = 4096;
    bool told_shrunk_ = false;
    bool update_texture(uint32_t id, const TextureData& t) override;
private:
    uint32_t unsaved_pipelines_ = 0;
    std::chrono::steady_clock::time_point last_pipeline_{};
    void load_pipeline_cache();
    void save_pipeline_cache();  // now, on this thread (at the end)
    bool write_pipeline_cache();
    // The saves while the game runs, on a thread of their own: the cache's
    // data written through a synced temporary took 5.7% of the game thread
    // in a race on a cold data folder, a hitch in the frame each came in.
    // (A pipeline cache is safe to read while pipelines are made with it.)
    struct CacheSaver {
        std::thread worker;
        std::mutex lock;
        std::condition_variable wake;
        bool stop = false, wanted = false;
        bool recipes = false;  // the library has new entries to write (write_recipes)
        std::string read;  // the file as it was read, for this thread to know it by
        std::atomic<bool> failed{false};  // the last save didn't happen: the next present asks again
    } saver_;
    void start_saver();
    void stop_saver();
public:
    void save_caches() {
        stop_ahead();
        stop_saver();
        save_pipeline_cache();
    }
private:
    // The state draw() last set in the command buffer being recorded, so a
    // draw sets only what changed. Forgotten when a command buffer begins
    // and when another pipeline (the present pass's) is bound, which sets
    // its own static state.
    struct DrawState {
        bool valid = false;
        VkPipeline pipeline = VK_NULL_HANDLE;
        VkViewport viewport{};
        VkRect2D scissor{};
        VkCullModeFlags cull = 0;
        VkFrontFace front = VK_FRONT_FACE_CLOCKWISE;
        bool depth_test = false, depth_write = false, stencil_test = false;
        VkCompareOp depth_compare = VK_COMPARE_OP_NEVER;
        VkStencilOp stencil_fail = VK_STENCIL_OP_KEEP, stencil_pass = VK_STENCIL_OP_KEEP, stencil_depth_fail = VK_STENCIL_OP_KEEP;
        VkCompareOp stencil_compare = VK_COMPARE_OP_NEVER;
        uint32_t stencil_read = 0, stencil_write = 0, stencil_ref = 0;
        float blend[4] = {};
        bool bias_on = false;
        float bias = 0, slope = 0, bias_clamp = 0, line = 0;
        VkPrimitiveTopology topology = VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
        VkBuffer index_buffer = VK_NULL_HANDLE;  // bound at 0: a draw's indices are its firstIndex on
        VkIndexType index_type = VK_INDEX_TYPE_UINT32;
        VkDescriptorSet uniform_set = VK_NULL_HANDLE, texture_set = VK_NULL_HANDLE;
        uint32_t set_offsets[2] = {};
        VkBuffer buffers[16] = {};  // the vertex buffer bindings
        VkDeviceSize offsets[16] = {};
    } drawn_;
    // The uniform blocks last put in the current slot's ring, and where: a
    // draw whose block is the same uses it where it is rather than another
    // copy (block 0 the vertex program's, the same in every vec4 the program
    // reads for about two draws in three in the race, put_vertex_uniforms;
    // block 1 the combiners', the same bytes, put_uniforms), and with the
    // same offsets as the last draw the uniform set needs no binding again.
    // Forgotten when the ring starts over (use_slot).
    struct UniformCopy {
        std::vector<float> data;
        uint32_t at = 0;
        bool valid = false;
        std::array<uint64_t, 4> held{};  // block 0: the vec4s copied in (the rest are whatever the ring held)
        uint64_t id = 0;  // DrawCmd's number for what is held, 0 if none
    } last_uniforms_[2];
    uint32_t put_uniforms(uint32_t block, const float* data, VkDeviceSize bytes, uint64_t id);
    uint32_t store_uniforms(uint32_t block, const float* data, VkDeviceSize bytes);  // copied in, whatever was there
    // Which of the vertex block's vec4s a vertex program reads (bit n: vec4
    // n): the constants its instructions name (all of them if it indexes by
    // a0.x, or isn't known) and the renderer's own two. Only those are
    // compared with the last draw's block, as only they can change what it
    // draws; comparing all 3 KB took as long as copying it. By vs_key, with
    // the mask's runs of vec4s made once, not walked bit by bit at every
    // draw.
    struct ConstantsRead {
        std::array<uint64_t, 4> mask{};
        struct Run { uint16_t first, count; };
        std::vector<Run> runs;  // within kVsUniformVec4s
    };
    std::unordered_map<uint64_t, ConstantsRead> constants_read_;
    uint64_t last_read_key_ = 0;
    const ConstantsRead* last_read_ = nullptr;
    const ConstantsRead& constants_read(const DrawCmd& c);
    uint32_t put_vertex_uniforms(const DrawCmd& c);
    // Likewise each binding's constant attribute (a vec4 for every vertex,
    // DrawCmd::constant_inputs): put in the ring again only when it changes,
    // so a mesh drawn again binds no vertex buffer.
    struct ConstantCopy {
        float value[4] = {};
        VkDeviceSize at = 0;
        bool valid = false;
    } last_constants_[16];
    struct PendingClear {  // whole-buffer clears waiting to become the pass's load operations
        bool color = false, depth = false, stencil = false;
        VkClearColorValue color_value{};
        float depth_value = 0;
        uint32_t stencil_value = 0;
    } pending_;
    uint64_t frames_ = 0;

    // Drawing: two descriptor sets, the vertex planes (below) for the
    // vertices, a ring buffer for each submission's indices, uniforms and
    // constant attributes, and caches.
    //  - set 0, the uniforms (set_layout_): the vertex and fragment blocks
    //    as dynamic uniform buffers in the ring. One set a slot, written once
    //    (its ring never changes), bound again only for new offsets.
    //  - set 1, the textures (texture_set_layout_): four combined image
    //    samplers, one set for each combination of views and samplers drawn
    //    with, kept from frame to frame (texture_sets_).
    // Only what Vulkan 1.0 guarantees everywhere (two bound sets of the
    // minimum four, four samplers a stage of the minimum sixteen, two
    // dynamic uniform buffers of the minimum eight), so every device takes
    // the same path: docs/graphics.md, "Binding".
    VkDescriptorSetLayout set_layout_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout texture_set_layout_ = VK_NULL_HANDLE;
    VkPipelineLayout pipeline_layout_ = VK_NULL_HANDLE;
    VkDescriptorPool uniform_pool_ = VK_NULL_HANDLE;  // the slots' uniform sets
    VkDescriptorPool descriptor_pool_ = VK_NULL_HANDLE;
    VkBuffer ring_ = VK_NULL_HANDLE;
    VkDeviceMemory ring_memory_ = VK_NULL_HANDLE;
    uint8_t* ring_mapped_ = nullptr;
    VkDeviceSize ring_size_ = 0, ring_used_ = 0, uniform_align_ = 256;
    std::unordered_map<uint64_t, VkShaderModule> shaders_;
    static PipelineKey pipeline_key(const DrawCmd& cmd, bool depth);
    std::map<PipelineKey, VkPipeline> pipelines_;
    // The last pipeline found made, with its key: about two draws in three
    // have the same as the draw before (the map's search was 1.3% of the
    // game thread).
    PipelineKey found_key_{};
    VkPipeline found_ = VK_NULL_HANDLE;
    Costs costs_;
    // marks: for FSR 3's shadow mask (draw_shadow_marks) instead of a frame, the most of each channel kept.
    // failed: where to say that it couldn't be made (null then), instead of ending the run.
    VkPipeline make_pipeline(const PipelineKey& k, VkShaderModule vs, VkShaderModule fs, bool marks = false, VkResult* failed = nullptr) const;
    // A pipeline no draw has needed before is made on threads of their own
    // (builder_), not on the game's: the draw that wants it, and every draw
    // after it, are kept (deferred_) and recorded in their order once it is
    // made, at the latest when anything else is recorded (flush_deferred,
    // from end_pass and clear). The command buffer holds the same commands
    // in the same order, so the pictures are the same, and the game runs on
    // meanwhile. QILIN_SYNC_PIPELINES=1 makes them on the draw, as before.
    struct Build {
        PipelineKey key;
        VkShaderModule vs = VK_NULL_HANDLE, fs = VK_NULL_HANDLE;
        VkPipeline made = VK_NULL_HANDLE;
        std::atomic<bool> done{false};  // made is set
        std::function<VkPipeline()> how;  // how it's made, where not as a draw's (made_later)
        bool ahead = false;             // no draw waits for it yet (prepare): after those one does
    };
    struct Builder {
        uint32_t most = 0;                 // threads at the most; 0: none (QILIN_SYNC_PIPELINES)
        std::vector<std::thread> workers;  // those started so far (ask_builder)
        uint32_t idle = 0;                 // of them, waiting for work (under the lock)
        std::mutex lock;
        std::condition_variable wake, done;
        std::deque<std::shared_ptr<Build>> queue;
        bool stop = false;
        std::atomic<bool> busy{false};     // it has work: the pipelines no draw waits for stand aside (run_ahead)
    } builder_;
    std::map<PipelineKey, std::shared_ptr<Build>> building_;  // asked for, not yet in pipelines_
    // A pipeline of a pass that can be left out for a frame or two (FSR 3's
    // motion and shadow mask): made behind those the draws wait for, null
    // until it is, and for good where it can't be.
    struct Later {
        std::shared_ptr<Build> build;
        VkPipeline made = VK_NULL_HANDLE;
        bool done = false;
    };
    VkPipeline made_later(Later& l, std::function<VkPipeline()> how);
    void drop_later(Later& l);  // (the builder's threads stopped)
    void start_builder();
    void stop_builder();
    void ask_builder(const std::shared_ptr<Build>& wanted);
    VkPipeline take_build(const std::shared_ptr<Build>& b);
    // A draw's commands, as draw() works them out: recorded at once, or kept
    // while a pipeline is being made.
    struct DrawRecord {
        VkPipeline pipeline = VK_NULL_HANDLE;
        std::shared_ptr<Build> build;  // the pipeline, while it's being made
        VkDescriptorSet uniform_set = VK_NULL_HANDLE, texture_set = VK_NULL_HANDLE;
        uint32_t set_offsets[2] = {};
        uint32_t inputs = 0;  // the vertex buffer bindings: binding n for bit n
        VkBuffer buffers[16] = {};
        VkDeviceSize offsets[16] = {};
        VkViewport viewport{};
        VkRect2D scissor{};
        VkCullModeFlags cull = 0;
        VkFrontFace front = VK_FRONT_FACE_CLOCKWISE;
        bool depth_test = false, depth_write = false, stencil_test = false, bias_on = false, indexed = false, index_u16 = false;
        int32_t first_vertex = 0;  // vkCmdDraw's firstVertex, vkCmdDrawIndexed's vertexOffset
        VkCompareOp depth_compare = VK_COMPARE_OP_NEVER, stencil_compare = VK_COMPARE_OP_NEVER;
        VkStencilOp stencil_fail = VK_STENCIL_OP_KEEP, stencil_pass = VK_STENCIL_OP_KEEP, stencil_depth_fail = VK_STENCIL_OP_KEEP;
        uint32_t stencil_read = 0, stencil_write = 0, stencil_ref = 0;
        float blend[4] = {};
        float bias = 0, slope = 0, bias_clamp = 0, line = 1;
        VkPrimitiveTopology topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        uint32_t count = 0, first_index = 0;  // vertices, or indices from first_index
        bool floor_projection = false;        // DrawCmd::floor_projection
        bool mark = false;                    // the same drawn again for FSR 3's shadow mask (mark_shadow)
    };
    // A texture drawn into between two parts of the frame's picture (each
    // character's silhouette, the book's pages) ended the back buffer's pass
    // and started it again: a tile-based GPU stored the whole picture, its
    // depth too, and loaded both back, for every one. Where such a texture
    // starts with a whole clear and samples nothing these commands wrote, its
    // pass goes into commands of its own that run before the frame's
    // (Slot::early), and the back buffer's stays open: held_ is what it was
    // doing. If the texture was used already in this submission it goes on
    // in another image (the draws that sampled it keep theirs).
    struct Held {
        bool on = false;
        uint32_t rt = 0, depth = 0;
        bool part = false;  // pass_part_
        DrawState drawn;
        std::vector<DrawRecord> deferred;
        VkDeviceSize pass_color = 0, pass_depth = 0;  // stats_'
        VkImage pass_depth_image = VK_NULL_HANDLE;
    } held_;
    bool early_ = false;            // cmd_ is the slot's early commands, its pass open
    bool early_recording_ = false;  // begun in this submission
    uint32_t early_images_ = 0;     // targets that went on in another image, one more in use, this submission
    VkDeviceSize early_bytes_ = 0;  // and theirs
    // So many whatever their size; up to the second number while all of them
    // are within half of spare_bytes_, where they wait to be used again.
    static constexpr uint32_t kEarlyImages = 4, kEarlyImagesMost = 32;
    // A web's shadow is drawn into a fifth of a 640x480 texture that is
    // cleared whole first, several times a frame, and a tile-based GPU stored
    // all of it each time. Where the texels outside a part are known to hold
    // the clear's 0 already (Target::blank), the pass is that part alone:
    // what was drawn since, what the next draw covers and what the last
    // frame's did. A draw that needs more has the pass go on in a larger part.
    // (Not with MoltenVK: Metal has no such part, and a clear of one becomes
    // a load and a store of the whole.)
    bool parts_ = false;
    Part pass_area_;                  // the open pass's, into a texture
    Part next_part_;                  // what the draw about to begin a pass covers; empty: not known
    Part whole_of(const Target& t) const { return {0, 0, int32_t(t.width), int32_t(t.height)}; }
    Part in_tiles(const Part& p, const Target& t) const;  // to multiples of 32 pixels
    void cover(const Part& p);        // before a draw or clear into a texture, its pass open
    void hold_pass();      // the back buffer's, a texture coming next
    void take_held();      // back to it, still open
    void release_held();   // or ended, as it would have been
    bool begin_early();
    // With all of those images in use the back buffer's pass has to end. What
    // was recorded so far is then a stretch of its own, and what follows
    // another, its early commands after the first one's frame commands: the
    // images the first drew and sampled go round again, and the pass ends
    // once for a round of them, not once for every texture that follows.
    uint64_t stretch_ = 0;     // counted over all submissions
    bool images_used_ = false;  // begin_early gave up for want of images, and some can go round
    static constexpr uint32_t kStretchesMost = 8;  // in a submission
    size_t resting(const Target& like, uint64_t before) const;  // one of dead_targets_, or its size
    void next_stretch();
    void end_early();  // the early commands, recorded no further
    std::vector<DrawRecord> deferred_;
    void record_draw(const DrawRecord& r);
    void check_recorded(const DrawRecord& r);
    // FSR 3's motion of things that move on their own (DrawCmd::
    // vs_uniforms_before): each such draw of the scene kept, with last
    // frame's uniforms in the ring beside this frame's, and drawn again at
    // the scene's end into the motion image over the camera's motion, its
    // program run on both (nv2a::motion_vertex_program), where its depth is
    // still the scene's. Only those of the submission the scene ends in
    // (their ring and vertices still this one's).
    struct ObjectMotion {
        DrawRecord r;
        uint32_t before = 0;  // last frame's uniforms, in the ring
        const vsh::Program* program = nullptr;
        uint64_t vs_key = 0;
        uint32_t constant_inputs = 0;
        uint64_t submission = 0;
    };
    std::vector<ObjectMotion> object_motion_;
    size_t motion_before_clear_ = 0;  // of them, those drawn before the scene's depth was last cleared whole
    uint64_t submissions_ = 0;
    VkDescriptorSetLayout motion_set_layout_ = VK_NULL_HANDLE;
    VkPipelineLayout motion_layout_ = VK_NULL_HANDLE;
    VkDescriptorPool motion_pool_ = VK_NULL_HANDLE;
    std::vector<VkDescriptorSet> motion_sets_;  // two a slot: over its ring, and its near_buffer
    void point_motion_set(uint32_t slot);       // at that slot's ring
    VkShaderModule motion_fs_ = VK_NULL_HANDLE;
    std::unordered_map<uint64_t, Later> motion_pipelines_;
    VkPipeline make_motion_pipeline(const vsh::Program& program, uint32_t inputs, uint32_t constant_inputs) const;
    bool motion_off_ = false;  // couldn't be made: the camera's motion only
    bool make_object_motion();
    VkPipeline object_motion_pipeline(const ObjectMotion& m);
    void draw_object_motion(Target& depth);
    // FSR 3's mask for the projected shadows (DrawCmd::floor_projection). A
    // shadow moves over a floor that has only the camera's motion, so the
    // upscaler carried last frame's shadow along with the floor and blended
    // it into this one's: ghosts behind a walking character, a shimmer about
    // one that moves its arms. Each projection of the scene is drawn again
    // into a mask of the scene's size (its program and combiners as they
    // are, the same depth test), at the end of its pass: the one shadow
    // texture still holds that character then. At the scene's end the pixels
    // whose floor had something else projected on it last frame are marked
    // (fsr3_shadows.frag), and the upscaler takes them from this frame.
    // QILIN_FSR3_NO_SHADOW_MASK=1 leaves it out, to compare.
    std::vector<DrawRecord> shadow_marks_;  // this pass's projections
    std::map<PipelineKey, Later> shadow_mark_pipelines_;
    Target shadow_masks_[2]{}, shadow_moved_{};  // this frame's projections and last frame's (by turns), and the mask
    uint32_t shadow_mask_at_ = 0;                // which of the two is this frame's
    bool shadow_mask_drawn_ = false, shadow_mask_before_ = false;  // this frame's, last frame's has something in it
    float shadow_mask_jitter_[2] = {};           // last frame's
    uint32_t shadow_mark_passes_ = 0, shadow_mark_most_ = 0;  // this frame's passes, and at most
    int shadow_mask_ready_ = -1;                 // as fsr3_ready_
    VkDescriptorSetLayout shadow_set_layout_ = VK_NULL_HANDLE;
    VkPipelineLayout shadow_layout_ = VK_NULL_HANDLE;
    VkPipeline shadow_pipeline_ = VK_NULL_HANDLE;
    bool make_shadow_mask();
    void mark_shadow(const DrawCmd& c, const DrawRecord& r);
    void no_shadow_masks();
    void draw_shadow_marks();
    VkImageView mark_moved_shadows(bool history);  // the mask, or none: nothing moved
    void flush_deferred();
    // The pipeline library: what each pipeline was made from (the vertex
    // program and the combiners, not their SPIR-V, which changes with the
    // translators), kept in a file beside the pipeline cache. A thread
    // makes them all again from it at the start, the shaders translated
    // afresh, so a draw finds its pipeline made rather than waiting for
    // the GPU's compiler (a stutter the first time each is seen).
    struct Library {
        std::filesystem::path path;
        std::ofstream out;  // new entries, appended (write_recipes)
        std::string fresh;  // those not written yet, under fresh_lock
        std::mutex fresh_lock, out_lock;  // (out_lock is taken first)
        // Each pipeline's shaders' sources (recipe_sources), by key, in
        // the order first seen; stale: one changed, so the file is
        // written again whole at the end.
        std::map<PipelineKey, std::string> sources;
        std::vector<PipelineKey> order;
        bool stale = false;
        // An entry read back from the file, and the threads that make them,
        // one after another from `next` on.
        std::vector<PipelineRecipe> entries;
        std::vector<std::thread> workers;
        std::mutex lock;
        std::condition_variable done;
        size_t next = 0;                         // (under the lock, as the rest)
        uint32_t threads = 0, working = 0, count = 0;  // workers; those not yet through; pipelines made
        std::map<PipelineKey, VkPipeline> made;  // by the workers, not yet taken
        std::set<PipelineKey> claimed;           // made, or being made, by the draws
        std::set<PipelineKey> making;            // by the workers, now
        std::atomic<bool> stop{false};
        std::atomic<bool> cache_grew{false};     // the driver compiled some of them: its cache is worth saving
    } library_;
    // Pipelines no run on this computer has drawn with yet, given to be made
    // before a draw needs them (make_ahead): made by one to four threads whose
    // work can wait, once the library's own are through. A draw takes what is
    // made; one still being made it doesn't wait for (a thread that gives way
    // to every other could keep it), but has made as if it weren't known. Only
    // those drawn with go into the library's file.
    struct Ahead {
        struct Made {
            VkPipeline pipeline = VK_NULL_HANDLE;
            size_t sources = 0;  // a hash of recipe_sources
        };
        std::mutex lock;
        std::deque<PipelineRecipe> queue;         // (under the lock, as the rest)
        std::set<PipelineKey> known;              // the library's, those given, and those the draws made or took
        std::map<PipelineKey, Made> made;         // not yet taken
        std::vector<std::thread> workers;
        uint32_t running = 0, count = 0, taken = 0, given = 0;  // workers at work; pipelines made, drawn with, and given
        std::atomic<bool> on{false}, stop{false};
    } ahead_;
    VkPipeline make_from(const PipelineRecipe& e) const;  // null where it can't be made
    void run_ahead();                                     // a worker's run
    VkPipeline take_ahead(const PipelineKey& k, const DrawCmd& c);
    void stop_ahead();
    size_t cache_written_ = 0;  // a hash of what the cache's file holds, as read or last written (one thread at a time: the saver's, or the one that stopped it)
    size_t cache_loaded_ = 0;  // the pipeline cache's bytes as it was made from the file
    void make_library(std::chrono::steady_clock::time_point t0);  // a worker's run
    void note_library_cache();
    void write_library();
    void start_library();
    void record_in_library(const PipelineKey& k, const DrawCmd& c);
    void write_recipes();  // from any thread
    void stop_library();
    std::vector<std::pair<SamplerDesc, VkSampler>> samplers_;
    // Each stage's last sampler, as the draw asked for it and at the
    // anisotropy then: most draws ask for the same as the last, and the
    // search through samplers_ was half a percent of the game thread.
    struct SamplerPick {
        SamplerDesc wanted;
        uint32_t anisotropy = 0;
        float lod_bias = 0;  // the scene's
        VkSampler sampler = VK_NULL_HANDLE;
    } picked_[4];  // (kSamplers)
    struct Texture {
        VkImage image = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
        // The shape it was made with: update_texture takes texels of the same.
        uint32_t width = 0, height = 0, depth = 1, levels = 1, faces = 1;
        Blocks blocks = Blocks::None;
        Packing packing = Packing::Rgba;
        // Its memory when that's a piece of a shared block (texture_blocks_): the block's number plus one, and where.
        uint32_t pooled = 0;
        VkDeviceSize pool_offset = 0, pool_size = 0;
        // The last submission with a draw that samples it, and the last whose
        // frame commands wrote its texels.
        uint64_t sampled = ~0ull, written = ~0ull;
        VkDeviceSize replaces = 0;  // a replacement picture's texels (TextureData::replaces; else 0)
    };
    void count_replaced(Texture& t, VkDeviceSize bytes) { replaced_bytes_ += bytes - std::exchange(t.replaces, bytes); }
    // A packed texture's texels as packed, and (made the first time a draw
    // samples it with a border) the same as RGBA8: a sampler's border colour
    // through a view's swizzle is undefined in core Vulkan.
    struct Unpacked {
        std::vector<uint8_t> packed;
        Texture rgba;
    };
    std::unordered_map<uint32_t, Unpacked> unpacked_;
    VkImageView unpacked_view(uint32_t id);
    std::optional<std::chrono::steady_clock::time_point> unpacked_refused_;  // when one had no memory
    std::optional<std::chrono::steady_clock::time_point> submit_refused_;    // when a refused submission was last said
    // The image, its memory (a piece of a block where one has room) and its view.
    // `may_refuse`: no image where there is no memory for it.
    Texture make_texture(const TextureData& t, Packing packing, bool may_refuse = false);
    uint32_t create_smaller(const TextureData& t);  // one there is no memory for, at a quarter of its sides, or one texel
    // Textures' memory comes out of blocks of kPoolBlock bytes, shared out
    // first-fit and merged back as textures go: an allocation from the
    // driver for each texture took most of the 0.3-0.4 ms a new one cost on
    // Windows, and a scene brings them in by the dozen in one frame. A
    // texture too big for a share (over a quarter block), or when the
    // device has no block left to give, gets memory of its own as before.
    static constexpr VkDeviceSize kPoolBlock = VkDeviceSize(16) << 20;
    struct PoolBlock {
        VkDeviceMemory memory = VK_NULL_HANDLE;
        uint32_t type = 0;
        std::map<VkDeviceSize, VkDeviceSize> free;  // offset -> bytes
    };
    std::vector<PoolBlock> texture_blocks_;
    bool pool_take(const VkMemoryRequirements& req, uint32_t type, Texture& t);
    void free_texture_memory(const Texture& t);
    // The texels into the image through the ring (or a staging buffer of
    // their own when larger than half of it), between barriers: from
    // nothing for a new image, else after the draws that sampled it.
    void upload_texels(Texture& to, const TextureData& t, bool fresh, std::span<const uint8_t> texels, uint32_t texel_bytes);
    std::unordered_map<uint32_t, Texture> textures_;
    // Textures' views by id, a direct-mapped table in front of textures_ for
    // the draws (ids aren't used again; destroy_texture forgets one).
    struct ViewSlot {
        uint32_t id = 0;
        VkImageView view = VK_NULL_HANDLE;
        bool packed = false;
        Texture* texture = nullptr;  // (textures_' own: it stays where it is)
    };
    std::array<ViewSlot, 256> texture_views_{};
    uint32_t next_texture_ = 1;
    // Textures drawn into (create_render_target), by the same ids as textures;
    // current_rt_ is the one draws go to, 0 for the back buffer.
    std::unordered_map<uint32_t, Target> render_targets_;
    uint32_t current_rt_ = 0;
    uint32_t rt_depth_ = Renderer::kDeviceDepth;  // what goes with the render target: 0, kDeviceDepth or a depth target
    std::unordered_map<uint32_t, Target> depth_targets_;  // by the same ids as textures
    std::vector<Texture> dead_textures_;                                  // freed once the GPU is done with them
    // Render and depth targets the game let go: kept, once the GPU is done
    // with them, for the next target of the same shape (create_image). A
    // new one at the render resolution was a driver allocation of up to
    // 15 ms on the GPU's memory, at the scene changes that make them.
    std::vector<Target> dead_targets_;
    bool told_memory_ = false;            // the device's memory ran out once (image_memory)
    std::vector<Target> spare_targets_;  // oldest first, at most kSpareTargets
    static constexpr size_t kSpareTargets = 8 + kEarlyImagesMost;  // (a submission's early images come back together)
    // And at most this many bytes of them, the newest apart: eight of a 4K
    // render resolution held 270 MB, on a 2 GB card too.
    VkDeviceSize spare_bytes_ = VkDeviceSize(256) << 20;
    void drop_target(Target& t);
    void drop_spare_targets();
    // write()'s pixels at the game's size, enlarged into the target by a
    // blit on the GPU (grown as needed; one format at a time).
    Target upload_scratch_;
    int blits_ = -1;  // B8G8R8A8 blits both ways (-1: not asked yet)
    bool can_blit(VkFormat format);
    std::vector<std::pair<VkBuffer, VkDeviceMemory>> staging_;            // likewise

    // Submissions in flight: the CPU records the next while the GPU runs
    // the last. Each slot has its own command buffer, fence, descriptor
    // pool, ring and acquire semaphore, and keeps what its submission used
    // (staging buffers, destroyed textures) until its fence says the GPU is
    // done; cmd_, fence_, descriptor_pool_, ring_* and acquired_ are the
    // current slot's.
    struct DescriptorKey {
        VkImageView views[4] = {};
        VkSampler samplers[4] = {};
        bool operator==(const DescriptorKey&) const = default;
    };
    struct DescriptorKeyHash {
        size_t operator()(const DescriptorKey& k) const {
            static_assert(sizeof(DescriptorKey) % 8 == 0);
            uint64_t w[sizeof(DescriptorKey) / 8];
            std::memcpy(w, &k, sizeof w);
            uint64_t h = 0x9E3779B97F4A7C15ull;
            for (uint64_t x : w) h = (h ^ x) * 0xFF51AFD7ED558CCDull, h ^= h >> 32;
            return size_t(h);
        }
    };
    // The texture sets (set 1), by the views and samplers they hold, kept
    // from frame to frame: a draw looks its combination up and binds the set
    // it finds, with no allocation or descriptor writes (until round 7 each
    // submission allocated and wrote its own sets, emptied with its pool).
    //  - A set holding a view that is going (dead_textures_) leaves the map
    //    when its submission is made (forget_texture_sets), so a new view
    //    given the same handle never finds it.
    //  - Past texture_set_cap_ combinations the map is emptied whole (a
    //    long session's, far more than one scene draws with).
    //  - A set leaving the map may still be read by submissions in flight:
    //    it waits with the submission being recorded (released_sets_, then
    //    its slot's `released`) and is written again only once that is
    //    done (retire), then from free_texture_sets_.
    //  - New sets come from pools of texture_pool_sets_ each, made as needed.
    //  - A stage with no texture holds blank_view_ (a 1×1 black, opaque texture's), so
    //    every descriptor in a set is valid, even in a set written again.
    std::unordered_map<DescriptorKey, VkDescriptorSet, DescriptorKeyHash> texture_sets_;
    std::vector<VkDescriptorSet> free_texture_sets_, released_sets_;
    std::vector<VkDescriptorPool> texture_pools_;
    uint32_t texture_pool_left_ = 0, texture_pool_sets_ = 0, texture_set_cap_ = 0;
    VkImageView blank_view_ = VK_NULL_HANDLE;
    VkDescriptorSet texture_set(const DescriptorKey& key);
    void forget_texture_sets();  // those holding a view in dead_textures_ or dead_targets_
    void release_texture_sets();  // the whole map
    // The last texture set's key, a quick look before the map.
    DescriptorKey last_key_{};
    VkDescriptorSet last_set_ = VK_NULL_HANDLE;
    static constexpr uint32_t kSlots = 3;  // at most
    // Submissions in flight at once: 3, or 2 with QILIN_GPU_SLOTS=2. With two,
    // the render thread waited on the GPU's last frame and the GPU then had
    // nothing until the next submit: idle gaps, its clocks dropping and
    // rising, frame times swinging (the self test uncapped: frames differing
    // from the last by 0.38 ms on average, 0.12 with three; 597 fps against
    // 645, 1% low 125 against 139). The third adds latency only while the
    // GPU is behind: a capped frame rate never fills it.
    uint32_t slot_count_ = [] { const char* e = std::getenv("QILIN_GPU_SLOTS"); return e && *e == '2' ? 2u : 3u; }();
    struct Slot {
        VkCommandBuffer cmd = VK_NULL_HANDLE, upload = VK_NULL_HANDLE, early = VK_NULL_HANDLE, window = VK_NULL_HANDLE;  // (submit)
        VkFence fence = VK_NULL_HANDLE;
        VkDescriptorPool pool = VK_NULL_HANDLE;  // the presentation passes' sets, this submission
        VkDescriptorSet uniform_set = VK_NULL_HANDLE;  // set 0 over this slot's ring
        VkBuffer ring = VK_NULL_HANDLE;
        VkDeviceMemory ring_memory = VK_NULL_HANDLE;
        uint8_t* ring_mapped = nullptr;
        VkDeviceSize ring_size = 0;
        // Uniforms again, in the GPU's own memory (make_near; null without), and set 0 over it.
        VkBuffer near_buffer = VK_NULL_HANDLE;
        VkDeviceMemory near_memory = VK_NULL_HANDLE;
        uint8_t* near_mapped = nullptr;
        VkDescriptorSet near_set = VK_NULL_HANDLE;
        VkSemaphore acquired = VK_NULL_HANDLE;
        // The submission's stretches before the one that cmd and early are recording (next_stretch).
        struct Stretch {
            VkCommandBuffer cmd = VK_NULL_HANDLE, early = VK_NULL_HANDLE;
            bool early_used = false;
        };
        std::vector<Stretch> stretches;  // kept, the first `stretched` of them in use
        uint32_t stretched = 0;
        std::vector<Texture> dead;
        std::vector<Target> dead_targets;  // render and depth targets given back, to spare_targets_ once it's done
        std::vector<std::pair<VkBuffer, VkDeviceMemory>> staging;
        std::vector<VkDescriptorSet> released;  // texture sets this submission may read, written again once it's done
        std::vector<std::pair<uint32_t, uint32_t>> arena_freed;  // arena vertices given back while this submission was recorded
        bool pending = false;
        uint64_t number = 0;  // its submission's (submissions_)
        bool timed = false, timed_present = false, timed_early = false;  // its timestamps written (QILIN_GPU_STATS)
        uint32_t timed_effects = 0, timed_glow = 0;  // how many of the effects', and which is the glow's end (0: none)
        // Acquire semaphores this submission waits on: free again once it's done.
        std::vector<VkSemaphore> acquire_waited;
    };
    Slot slots_[kSlots];
    VkFence ask_fence_ = VK_NULL_HANDLE;  // never submitted: only asked for its status (device_lost)
    // Semaphores for vkAcquireNextImageKHR, each used again only when the
    // submission that waited on it has finished. (Before, an acquire used the
    // recording slot's own, and an image taken early with one slot's and
    // presented from the other, after a flush in between, left that
    // semaphore's wait still queued when its slot acquired again: Vulkan's
    // VUID-vkAcquireNextImageKHR-semaphore-01779.)
    std::vector<VkSemaphore> acquire_free_;
    VkSemaphore take_acquire_semaphore();
    // The slot's ring, idle, made (or made again) to hold this much.
    void make_ring(Slot& slot, VkDeviceSize bytes);
    VkDeviceSize ring_wanted_ = 0;  // what every slot's ring grows to as the slot comes round
    // The vertex planes (docs/graphics.md, "Vertex planes"): each attribute's
    // is a vec4 for every vertex index, in buffers of kSegment vertices, each
    // made when one is first wanted, or a little before (segments_ahead).
    // Indices below arena_vertices_ are the arena's, kept from frame to frame
    // (first-fit over the free ranges); each slot has kSlotVertices after
    // them for the draws' own vertices, taken in order as the ring is
    // (slot_vertices_ of them so far). A run lies within one segment. A
    // draw's attributes all at one index are bound at their segments' starts,
    // the index its first vertex: the bindings stay as they are from draw to
    // draw.
    static constexpr uint32_t kSegment = 1u << 17;
    static constexpr uint32_t kSegments = (1u << 21) / kSegment + kSlots * 2;  // the largest arena's and the slots'
    struct Segment {
        VkBuffer buffer = VK_NULL_HANDLE;
        // Its vertices once more in the GPU's own memory, where the segment
        // isn't there itself (card_vertices); null without.
        VkBuffer card = VK_NULL_HANDLE;
        std::atomic<uint8_t*> mapped{nullptr};  // set last: the rest is there once this is
        // Held while it is made: the game's thread, the render thread and the
        // builder's do. Each its own: with one for all, the game's thread stood
        // up to 40 ms in a scene's second frame while the builder's threads made
        // others, a dozen in a row, for later.
        std::mutex making;
    } planes_[16][kSegments];
    // Null: there is no memory for it (asked again a second later).
    // `waits`: on the render thread, which can wait for what is given back.
    const Segment* segment(uint32_t attribute, uint32_t vertex, bool waits) {
        Segment& s = planes_[attribute][vertex / kSegment];
        return s.mapped.load(std::memory_order_acquire) ? &s : make_segment(attribute, vertex / kSegment, waits);
    }
    const Segment* make_segment(uint32_t attribute, uint32_t index, bool waits);
    std::atomic<int64_t> segments_refused_{0};  // when there was none, in steady milliseconds (0: never)
    // The segments' memory, four to an allocation: most of what making one
    // took was the driver's allocation and mapping, which cost little more
    // for four, and a scene's second frame makes dozens.
    static constexpr uint32_t kSegmentsABlock = 4;
    struct SegmentBlock {
        VkDeviceMemory memory = VK_NULL_HANDLE;
        uint8_t* mapped = nullptr;
        uint32_t segments = 0;  // those it has room for: kSegmentsABlock, or one where memory is short
        bool on_card = false;   // in the GPU's own memory, not the computer's
    };
    SegmentBlock make_segment_block(uint32_t types, VkDeviceSize apart, bool waits);  // (none: null)
    std::vector<SegmentBlock> segment_blocks_;
    uint32_t block_left_ = 0;  // segments the last block still has room for
    std::vector<VkDeviceMemory> card_blocks_;  // the same for the segments' copies
    uint32_t card_left_ = 0;
    std::mutex block_lock_;    // over these, while a segment takes its place
    // The arena's vertices are written once and drawn from for hundreds of
    // frames: read from the computer's memory they cross the bus in every one.
    // So they are copied into their segments' `card` buffers ahead of the
    // first submission that draws with them, and drawn from there. By vertex:
    // which attributes' the copy holds, and, for a draw that starts at it,
    // how many are known to be there of which attributes.
    struct CardVertex {
        uint32_t vertices = 0;
        uint16_t attributes = 0, held = 0;
    };
    std::vector<CardVertex> card_vertices_;  // the arena's lower half's
    bool card_copies_ = false;               // copies wait in the slot's `upload`, their barrier still to come (submit)
    VkBuffer card_vertices(const Segment& s, uint32_t attribute, uint32_t at, uint32_t count);
    VkBuffer make_card_segment();
    // Uniforms in the GPU's own memory, if the CPU can write some of it: every
    // draw's shaders read them several times (Slot::near_buffer).
    bool near_on_ = false;
    // QILIN_CARD_MEMORY=0: neither, everything the CPU writes stays in its own memory (to compare).
    const bool card_memory_ = [] { const char* e = std::getenv("QILIN_CARD_MEMORY"); return !(e && *e == '0'); }();
    VkDeviceSize near_used_ = 0;
    uint8_t* uniforms_mapped_ = nullptr;  // where the blocks go now: the slot's near_buffer, or its ring
    VkDeviceSize uniform_alloc(VkDeviceSize bytes, const void* data);
    void make_near(Slot& slot);
    void point_uniform_set(VkDescriptorSet set, VkBuffer buffer);
    void first_segments();  // as the renderer is made
    void segments_ahead();  // at a submission
    std::shared_ptr<Build> segments_task(std::vector<uint32_t> wanted, uint32_t inputs);
    std::atomic<uint32_t> arena_top_{0};       // the highest arena vertex given out so far, plus one
    uint32_t slot_top_ = 0;                    // the most of its own vertices a submission used
    std::atomic<uint32_t> plane_inputs_{0};    // the attributes written so far
    std::atomic<uint32_t> segments_made_{0};   // (counts_.planes)
    uint32_t arena_ahead_ = 0;                 // the arena's segments asked for ahead, and whether the slots' second ones were
    bool slots_ahead_ = false;
    uint32_t arena_vertices_ = 0;  // the arena's size, by the GPU's memory (create_draw_objects)
    std::map<uint32_t, uint32_t> arena_free_;  // first vertex → vertices, merged with neighbours
    // Vertices given back while this submission is recorded: its slot's at
    // the submission (as dead_textures_), so that a wait_idle while
    // recording, which retires the recording slot too, keeps them.
    std::vector<std::pair<uint32_t, uint32_t>> arena_freed_;
    uint32_t arena_used_ = 0;
    // arena_free_, arena_used_ and the arena's peak: arena_alloc may come from
    // another thread than the rest (the game's).
    std::mutex arena_lock_;
    uint32_t slot_vertices_ = 0;
    void arena_release(uint32_t first, uint32_t vertices);
    Counts counts_;
    uint32_t slot_ = 0;
    void use_slot(uint32_t i);
    void retire(uint32_t i);  // waits for the slot's submission and frees what it used
    VkResult wait_a_while(VkFence fence, int seconds) const;
    void wait_idle();         // every submission done (before reading results back)

    // Presenting: the frame through the gamma ramp into the window's image,
    // a pass of its own (two samplers: the frame, the ramp as a 256×1 texture).
    VkDescriptorSetLayout present_set_layout_ = VK_NULL_HANDLE;
    VkPipelineLayout present_layout_ = VK_NULL_HANDLE;
    // By the window's format, the render resolution and the shader's shape
    // (present_fs): each kept once made, so that a change in the menu, or a
    // window dragged smaller than the frame and back, neither waits for the
    // GPU nor makes one again. A few combinations are all a run meets.
    std::map<std::array<uint32_t, 4>, VkPipeline> present_pipelines_;
    VkShaderModule present_vs_ = VK_NULL_HANDLE;
    uint32_t gamma_texture_ = 0;
    uint8_t gamma_[3][256] = {};  // the game's
    bool gamma_set_ = false;
    void make_ramp();  // gamma_texture_: the game's ramp, then the picture's brightness, contrast and gamma
    // Where the frame goes in a window of sw × sh: its shape kept (bars at
    // the sides or above and below) as the picture's scaling says.
    void fit(uint64_t sw, uint64_t sh, int32_t* dx, int32_t* dy, uint64_t* dw, uint64_t* dh) const;
    void present_through_pass(Target& frame, uint32_t index, int32_t dx, int32_t dy, uint64_t dw, uint64_t dh);
    // The present pass's commands: the frame (through SMAA and FSR as the
    // picture says) into `view` at (dx, dy, dw × dh), black around it, the
    // menu over it; the image from nothing to `final_layout`. The place is in
    // the picture held upright; `turn`: quarter turns clockwise it is drawn at.
    void record_present(Target& frame, VkImage image, VkImageView view, VkFormat format, VkExtent2D extent, int32_t dx, int32_t dy, uint64_t dw,
                        uint64_t dh, uint32_t turn, VkImageLayout final_layout);
    void drop_early_image();
    VkPipeline present_pipeline(VkFormat format, const PresentShape& shape);
    // A staging buffer of `bytes`, freed with this submission, `fill` writing its bytes straight into it mapped. Null: no memory for it.
    VkBuffer staging_buffer(VkDeviceSize bytes, const std::function<void(uint8_t*)>& fill);
};

// The renderer whose pipeline cache is saved when the process exits without
// destroying it. The player's ways out destroy it first (host::shutdown_d3d:
// destroy() saves the cache and takes it off here, so this has nothing left
// to do and nothing is saved twice); this covers a std::exit that doesn't
// go through them.
std::atomic<VulkanRenderer*> g_save_at_exit{nullptr};
// The renderer last made, for fatal()'s message.
std::atomic<const VulkanRenderer*> g_running{nullptr};
// The one whose device was lost, and that was let go for it: its driver's
// cache isn't saved.
std::atomic<const VulkanRenderer*> g_lost{nullptr};
void note_lost() { g_lost = g_running.load(); }
// QILIN_LOSE_DEVICE=FRAME[,FRAME...]: a lost device pretended as these frames
// are presented, counted over the whole run.
bool pretend_loss() {
    static const std::vector<uint64_t> at = [] {
        std::vector<uint64_t> frames;
        const char* e = std::getenv("QILIN_LOSE_DEVICE");
        while (e && *e) {
            char* end = nullptr;
            const uint64_t n = std::strtoull(e, &end, 10);
            if (end == e) break;
            frames.push_back(n);
            e = *end == ',' ? end + 1 : end;
        }
        return frames;
    }();
    static uint64_t presented = 0;  // (by whichever thread draws: one)
    return !at.empty() && std::ranges::find(at, ++presented) != at.end();
}
std::string running_state(VkResult r) {
    if (r != VK_ERROR_DEVICE_LOST && r != VK_ERROR_OUT_OF_DEVICE_MEMORY && r != VK_ERROR_OUT_OF_HOST_MEMORY) return {};
    const VulkanRenderer* now = g_running.load();
    return now ? now->state_text(r) : std::string();
}
bool on_lost_device() {
    const VulkanRenderer* now = g_running.load();
    return now && now->device_lost();
}

// Where a run that lost its GPU or its memory had got to: the frame, the
// render resolution, the memory, and what the driver says of the fault
// (VK_EXT_device_fault: an address the GPU couldn't read, say).
std::string VulkanRenderer::state_text(VkResult r) const {
    std::string text = " [" + device_name_ + ", frame " + std::to_string(frames_) + ", submission " + std::to_string(submissions_) +
                       ", frames drawn at " + std::to_string(config_.width * config_.scale_x) + "x" +
                       std::to_string(config_.height * config_.scale_y);
    if (const std::string memory = memory_text(); !memory.empty()) text += ", " + memory;
    if (r == VK_ERROR_DEVICE_LOST && device_fault_ && device_) {
        VkDeviceFaultCountsEXT counts{VK_STRUCTURE_TYPE_DEVICE_FAULT_COUNTS_EXT};
        if (vkGetDeviceFaultInfoEXT(device_, &counts, nullptr) == VK_SUCCESS) {
            counts.addressInfoCount = std::min(counts.addressInfoCount, 4u), counts.vendorInfoCount = std::min(counts.vendorInfoCount, 4u);
            counts.vendorBinarySize = 0;
            std::vector<VkDeviceFaultAddressInfoEXT> addresses(counts.addressInfoCount);
            std::vector<VkDeviceFaultVendorInfoEXT> vendor(counts.vendorInfoCount);
            VkDeviceFaultInfoEXT info{VK_STRUCTURE_TYPE_DEVICE_FAULT_INFO_EXT};
            info.pAddressInfos = addresses.empty() ? nullptr : addresses.data();
            info.pVendorInfos = vendor.empty() ? nullptr : vendor.data();
            const VkResult got = vkGetDeviceFaultInfoEXT(device_, &counts, &info);
            if (got == VK_SUCCESS || got == VK_INCOMPLETE) {
                text += std::string(", the driver's fault report: ") + (info.description[0] ? info.description : "(nothing)");
                for (uint32_t i = 0; i < counts.addressInfoCount; ++i) {
                    char at[64];
                    std::snprintf(at, sizeof at, "; address %#llx, kind %d", (unsigned long long)addresses[i].reportedAddress, int(addresses[i].addressType));
                    text += at;
                }
                for (uint32_t i = 0; i < counts.vendorInfoCount; ++i)
                    text += std::string("; ") + vendor[i].description + " (" + std::to_string(vendor[i].vendorFaultCode) + ")";
            }
        }
    }
    return text + "]";
}

// The GPU's own memory: used by this process, and what the driver lets it
// have at the moment (VK_EXT_memory_budget: other programs take their part).
std::string VulkanRenderer::memory_text() const {
    if (!memory_budget_) return {};
    VkPhysicalDeviceMemoryBudgetPropertiesEXT budget{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT};
    VkPhysicalDeviceMemoryProperties2 all{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2};
    all.pNext = &budget;
    vkGetPhysicalDeviceMemoryProperties2(gpu_, &all);
    std::string text;
    for (uint32_t i = 0; i < all.memoryProperties.memoryHeapCount; ++i) {
        if (!(all.memoryProperties.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)) continue;
        text += (text.empty() ? "GPU memory: " : "; ") + std::to_string(budget.heapUsage[i] >> 20) + " MB used here of the " +
                std::to_string(budget.heapBudget[i] >> 20) + " MB the driver allows (" + std::to_string(all.memoryProperties.memoryHeaps[i].size >> 20) +
                " MB in all)";
    }
    return text;
}
bool VulkanRenderer::gpu_memory(uint32_t* used, uint32_t* allowed) const {
    if (!memory_budget_) return false;
    VkPhysicalDeviceMemoryBudgetPropertiesEXT budget{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT};
    VkPhysicalDeviceMemoryProperties2 all{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2};
    all.pNext = &budget;
    vkGetPhysicalDeviceMemoryProperties2(gpu_, &all);
    // The largest heap of its own: what images go into.
    uint32_t heap = UINT32_MAX;
    for (uint32_t i = 0; i < all.memoryProperties.memoryHeapCount; ++i) {
        const VkMemoryHeap& h = all.memoryProperties.memoryHeaps[i];
        if ((h.flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) && (heap == UINT32_MAX || h.size > all.memoryProperties.memoryHeaps[heap].size)) heap = i;
    }
    if (heap == UINT32_MAX || !budget.heapBudget[heap]) return false;
    *used = uint32_t(budget.heapUsage[heap] >> 20), *allowed = uint32_t(budget.heapBudget[heap] >> 20);
    return true;
}
uint32_t VulkanRenderer::picture_memory() const {
    VkDeviceSize own = 0;
    for (uint32_t i = 0; i < memory_.memoryHeapCount; ++i)
        if (memory_.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) own = std::max(own, memory_.memoryHeaps[i].size);
    VkPhysicalDeviceProperties props{};
    vkGetPhysicalDeviceProperties(gpu_, &props);
    return uint32_t((props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? own / 2 : own / 8) >> 20);
}
void save_at_exit() {
    if (VulkanRenderer* r = g_save_at_exit.exchange(nullptr)) r->save_caches();
}

bool VulkanRenderer::create_instance(std::string* error) {
    // QILIN_VULKAN_LAYERS=off: without other programs' overlays (start_up.cpp does the same after a start that showed no picture).
    static const bool left_out = [] {
        const char* const asked = std::getenv("QILIN_VULKAN_LAYERS");
        const bool off = asked && std::string_view(asked) == "off";
        if (off) leave_out_overlays();
        return off;
    }();
    (void)left_out;
    const VkResult loaded = config_.surface.loader
                                ? (volkInitializeCustom(reinterpret_cast<PFN_vkGetInstanceProcAddr>(config_.surface.loader)), VK_SUCCESS)
                                : volkInitialize();
    if (loaded != VK_SUCCESS) {
        *error = "no Vulkan library found: install a graphics driver with Vulkan 1.3 (on macOS, MoltenVK)";
        return false;
    }
    if (volkGetInstanceVersion() < VK_API_VERSION_1_3) {
        *error = "the Vulkan library is older than Vulkan 1.3: update the graphics driver";
        return false;
    }
    uint32_t n = 0;
    vkEnumerateInstanceExtensionProperties(nullptr, &n, nullptr);
    std::vector<VkExtensionProperties> available(n);
    vkEnumerateInstanceExtensionProperties(nullptr, &n, available.data());
    available.resize(n);
    vkEnumerateInstanceLayerProperties(&n, nullptr);
    std::vector<VkLayerProperties> layers(n);
    vkEnumerateInstanceLayerProperties(&n, layers.data());
    layers.resize(n);
    // Another program's layer comes into the game unasked, and one that misbehaves can keep the window black with nothing said.
    static std::atomic<bool> layers_said{false};
    if (std::string found; !layers_said.exchange(true)) {
        for (const VkLayerProperties& l : layers)
            if (overlay_layer(l.layerName)) found += (found.empty() ? "" : ", ") + std::string(l.layerName);
        if (!found.empty()) std::fprintf(stderr, "qilin: Vulkan: other programs' overlays or recorders are in the game: %s (QILIN_VULKAN_LAYERS=off leaves them out)\n", found.c_str());
    }

    std::vector<const char*> extensions, enabled_layers;
    VkInstanceCreateFlags flags = 0;
    // MoltenVK is a "portability" implementation, which the loader hides unless asked.
    if (has(available, VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME)) {
        extensions.push_back(VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME);
        flags |= VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR;
    }
    const char* env = std::getenv("QILIN_VK_VALIDATION");
    bool validate = config_.validation || (env && *env && *env != '0');
    static constexpr char kValidation[] = "VK_LAYER_KHRONOS_validation";
    const bool wanted = validate, utils = has(available, VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
    validate = validate && utils &&
               std::ranges::any_of(layers, [](const VkLayerProperties& l) { return std::strcmp(l.layerName, kValidation) == 0; });
    if (wanted && !validate) {
        static std::atomic<bool> said{false};
        if (!said.exchange(true))
            std::fprintf(stderr, "qilin: Vulkan validation was asked for, but %s isn't installed (it comes with the Vulkan SDK, or the "
                                 "system's validation layers package): nothing is checked\n", utils ? kValidation : VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
    }
    const char* names = std::getenv("QILIN_VK_NAMES");
    names_ = validate || (utils && names && *names == '1');
    if (validate) enabled_layers.push_back(kValidation);
    if (names_) extensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
    for (const char* e : config_.surface.instance_extensions) {
        if (!has(available, e)) {
            *error = std::string("the Vulkan library has no ") + e + ", which the window needs";
            return false;
        }
        if (std::ranges::none_of(extensions, [&](const char* x) { return std::strcmp(x, e) == 0; })) extensions.push_back(e);
    }

#if defined(_WIN32)
    // (What VK_EXT_full_screen_exclusive asks of the instance.)
    if (config_.surface.create && has(available, VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME)) {
        surface_caps2_ = true;
        if (std::ranges::none_of(extensions, [](const char* x) { return std::strcmp(x, VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME) == 0; }))
            extensions.push_back(VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME);
    }
#endif

    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = "qilin";
    app.apiVersion = VK_API_VERSION_1_3;
    VkInstanceCreateInfo info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    info.flags = flags;
    info.pApplicationInfo = &app;
    info.enabledLayerCount = uint32_t(enabled_layers.size());
    info.ppEnabledLayerNames = enabled_layers.data();
    info.enabledExtensionCount = uint32_t(extensions.size());
    info.ppEnabledExtensionNames = extensions.data();
    if (const VkResult r = vkCreateInstance(&info, nullptr, &instance_); r != VK_SUCCESS) {
        *error = "can't create a Vulkan instance: " + vk_result_text(r);
        return false;
    }
    volkLoadInstance(instance_);
    if (validate) {
        VkDebugUtilsMessengerCreateInfoEXT m{VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT};
        m.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
        m.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                        VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
        m.pfnUserCallback = on_debug_message;
        m.pUserData = &validation_errors_;
        check(vkCreateDebugUtilsMessengerEXT(instance_, &m, nullptr, &messenger_), "vkCreateDebugUtilsMessengerEXT");
    }
    if (config_.surface.create) {
        surface_ = VkSurfaceKHR(config_.surface.create(instance_, error));
        if (!surface_) return false;
    }
    return true;
}

// The best device that has what the renderer needs: Vulkan 1.3 with dynamic
// rendering and synchronization2 (both required by 1.3) and a graphics queue.
// A discrete GPU beats an integrated one, which beats a software renderer;
// the one the player chose (Config::card) beats them all.
bool VulkanRenderer::pick_device(std::string* error) {
    uint32_t n = 0;
    vkEnumeratePhysicalDevices(instance_, &n, nullptr);
    std::vector<VkPhysicalDevice> devices(n);
    vkEnumeratePhysicalDevices(instance_, &n, devices.data());
    devices.resize(n);
    if (devices.empty()) {
        *error = "Vulkan found no graphics device";
        return false;
    }
    std::string rejected;
    gpu_ = VK_NULL_HANDLE, depth_format_ = VK_FORMAT_UNDEFINED;  // (picked again: create_device)
    // Every device by its index (what --gpu takes), its kind and Vulkan
    // version, and why it can't be used: said once on stderr, so a log
    // shows what there was to choose from.
    std::string listing;
    bool old_driver = false;
    std::vector<Card> cards;         // the devices again, for choosing among them,
    std::vector<uint32_t> families;  // and the queue family each would draw with
    for (uint32_t i = 0; i < devices.size(); ++i) {
        VkPhysicalDeviceProperties props{};
        vkGetPhysicalDeviceProperties(devices[i], &props);
        Card& card = cards.emplace_back();
        card.name = props.deviceName, card.software = props.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU;
        const char* kind = props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU     ? "discrete"
                           : props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? "integrated"
                           : props.deviceType == VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU    ? "virtual"
                           : props.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU            ? "software"
                                                                                        : "other";
        listing += (listing.empty() ? "" : "; ") + std::to_string(i) + " " + props.deviceName + " (" + kind + ", Vulkan " +
                   std::to_string(VK_API_VERSION_MAJOR(props.apiVersion)) + "." + std::to_string(VK_API_VERSION_MINOR(props.apiVersion)) +
                   "." + std::to_string(VK_API_VERSION_PATCH(props.apiVersion));
        if (props.apiVersion >= VK_API_VERSION_1_2) {  // the driver by name and version, as its maker writes them
            VkPhysicalDeviceDriverProperties driver{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES};
            VkPhysicalDeviceProperties2 more{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
            VkPhysicalDeviceIDProperties id{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
            more.pNext = &driver, driver.pNext = &id;
            vkGetPhysicalDeviceProperties2(devices[i], &more);
            if (driver.driverName[0]) listing += std::string(", ") + driver.driverName + (driver.driverInfo[0] ? " " : "") + driver.driverInfo;
            std::copy_n(id.deviceUUID, card.id.size(), card.id.begin());
        }
        listing += ")";
        const bool other = config_.gpu >= 0 && uint32_t(config_.gpu) != i;  // (--gpu names another: only for cards_)
        std::string why;
        uint32_t family = UINT32_MAX;
        if (props.apiVersion < VK_API_VERSION_1_3) {
            old_driver |= !other;
            why = "its driver has Vulkan " + std::to_string(VK_API_VERSION_MAJOR(props.apiVersion)) + "." +
                  std::to_string(VK_API_VERSION_MINOR(props.apiVersion)) + ", not 1.3";
        } else {
            VkPhysicalDeviceVulkan13Features f13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
            VkPhysicalDeviceFeatures2 f2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
            f2.pNext = &f13;
            vkGetPhysicalDeviceFeatures2(devices[i], &f2);
            if (!f13.dynamicRendering) why = "no dynamic rendering";
            else if (!f13.synchronization2) why = "no synchronization2";
            uint32_t q = 0;
            vkGetPhysicalDeviceQueueFamilyProperties(devices[i], &q, nullptr);
            std::vector<VkQueueFamilyProperties> queues(q);
            vkGetPhysicalDeviceQueueFamilyProperties(devices[i], &q, queues.data());
            // A family with compute as well is preferred (FSR 1 and SMAA
            // dispatch on this queue; Vulkan only promises that some family
            // has both).
            for (uint32_t k = 0, compute = 0; k < q && !compute; ++k) {
                VkBool32 presents = VK_TRUE;
                if (surface_) vkGetPhysicalDeviceSurfaceSupportKHR(devices[i], k, surface_, &presents);
                if (!(queues[k].queueFlags & VK_QUEUE_GRAPHICS_BIT) || !presents) continue;
                compute = (queues[k].queueFlags & VK_QUEUE_COMPUTE_BIT) != 0;
                if (family == UINT32_MAX || compute) family = k;
            }
            if (why.empty() && family == UINT32_MAX) why = surface_ ? "no graphics queue that can show the window" : "no graphics queue";
            if (why.empty() && surface_) {
                uint32_t e = 0;
                vkEnumerateDeviceExtensionProperties(devices[i], nullptr, &e, nullptr);
                std::vector<VkExtensionProperties> exts(e);
                vkEnumerateDeviceExtensionProperties(devices[i], nullptr, &e, exts.data());
                exts.resize(e);
                if (!has(exts, VK_KHR_SWAPCHAIN_EXTENSION_NAME)) why = "no swapchains";
            }
        }
        for (const auto& [device, failure] : cant_start_)
            if (device == devices[i]) why = "its driver can't start it, " + failure;
        if (why.empty() && !config_.only_card.empty() && card.name != config_.only_card) why = "not the one there was";
        if (why.empty() && config_.no_software && card.software) why = "it draws on the processor";
        families.push_back(family);
        if (!why.empty()) {
            if (other) continue;
            rejected += std::string(rejected.empty() ? "" : "; ") + props.deviceName + ": " + why;
            listing += " can't be used: " + why;
            continue;
        }
        card.score = props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU     ? 4
                     : props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? 3
                     : props.deviceType == VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU    ? 2
                                                                                  : 1;
    }
    label_cards(cards);
    cards_.clear();
    for (const Card& c : cards)
        if (c.score > 0 && !c.label.empty() && std::ranges::find(cards_, c.label) == cards_.end()) cards_.push_back(c.label);
    if (config_.gpu >= 0)
        for (size_t i = 0; i < cards.size(); ++i)
            if (i != size_t(config_.gpu)) cards[i].score = 0;
    const int chosen = choose_card(cards, config_.gpu >= 0 ? std::string() : config_.card);
    if (chosen < 0) {
        *error = config_.gpu >= 0 && uint32_t(config_.gpu) >= devices.size()
                     ? "there is no Vulkan device number " + std::to_string(config_.gpu) + " (there are: " + listing + ")"
                     : "no graphics device can run the renderer (" + rejected + ")" +
                           (old_driver ? ": update the graphics driver to one with Vulkan 1.3" : "");
        return false;
    }
    const Card& card = cards[size_t(chosen)];
    gpu_ = devices[size_t(chosen)], queue_family_ = families[size_t(chosen)];
    device_name_ = card.name, card_ = card.label, software_ = card.software;
    g_devices_line = "graphics: " + listing + "; drawing with " + std::to_string(chosen);
    static std::atomic<bool> listed{false};
    if (!listed.exchange(true)) {
        std::fprintf(stderr, "qilin: Vulkan devices: %s; drawing with %d%s\n", listing.c_str(), chosen,
                     devices.size() > 1 && config_.gpu < 0 ? " (--gpu N picks another)" : "");
        if (software_ && surface_)
            std::fprintf(stderr, "qilin: %s draws on the processor, not a graphics card, which is slow: if this computer has one, install or "
                                 "update its driver\n", device_name_.c_str());
    }
    vkGetPhysicalDeviceMemoryProperties(gpu_, &memory_);
    uint32_t e = 0;
    vkEnumerateDeviceExtensionProperties(gpu_, nullptr, &e, nullptr);
    std::vector<VkExtensionProperties> extensions(e);
    vkEnumerateDeviceExtensionProperties(gpu_, nullptr, &e, extensions.data());
    extensions.resize(e);
    portability_subset_ = has(extensions, "VK_KHR_portability_subset");  // must be enabled where it's offered (MoltenVK)
    parts_ = !portability_subset_;

    // 24-bit depth with stencil, as the Xbox's D24S8; Apple GPUs only have the 32-bit float one.
    for (const VkFormat f : {VK_FORMAT_D24_UNORM_S8_UINT, VK_FORMAT_D32_SFLOAT_S8_UINT}) {
        VkFormatProperties fp{};
        vkGetPhysicalDeviceFormatProperties(gpu_, f, &fp);
        if (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT) {
            depth_format_ = f;
            depth_sampled_ = (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) != 0;
            break;
        }
    }
    if (depth_format_ == VK_FORMAT_UNDEFINED) {
        *error = device_name_ + " has no depth-stencil format the renderer can use";
        return false;
    }
    return true;
}

bool VulkanRenderer::create_device() {
    takes_blocks_ = takes_bc7_ = false, max_anisotropy_ = 1;  // (another device's, whose driver couldn't start it)
    const float priority = 1.0f;
    VkDeviceQueueCreateInfo q{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    q.queueFamilyIndex = queue_family_;
    q.queueCount = 1;
    q.pQueuePriorities = &priority;
    VkPhysicalDeviceVulkan13Features f13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    f13.dynamicRendering = VK_TRUE;
    f13.synchronization2 = VK_TRUE;
    f13.shaderTerminateInvocation = VK_TRUE;  // (what `discard` is in SMAA's shaders; every 1.3 device has it, but it has to be asked for)
    std::vector<const char*> extensions;
    if (surface_) extensions.push_back(VK_KHR_SWAPCHAIN_EXTENSION_NAME);
    // What the renderer does better with, where the device has both the
    // extension and its feature: which memory to keep on the GPU, how much
    // there is, what a lost device was doing, and when a frame was shown.
    VkPhysicalDeviceMemoryPriorityFeaturesEXT f_priority{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PRIORITY_FEATURES_EXT};
    VkPhysicalDeviceFaultFeaturesEXT f_fault{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FAULT_FEATURES_EXT};
    VkPhysicalDevicePresentIdFeaturesKHR f_id{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_ID_FEATURES_KHR};
    VkPhysicalDevicePresentWaitFeaturesKHR f_wait{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_WAIT_FEATURES_KHR};
    PortabilityFeatures f_subset;  // (all the device has: what isn't there, the renderer does without)
    {
        uint32_t e = 0;
        vkEnumerateDeviceExtensionProperties(gpu_, nullptr, &e, nullptr);
        std::vector<VkExtensionProperties> there(e);
        vkEnumerateDeviceExtensionProperties(gpu_, nullptr, &e, there.data());
        there.resize(e);
        const char* off = std::getenv("QILIN_NO_PRESENT_WAIT");
        const bool waits = surface_ && !(off && *off == '1') && has(there, VK_KHR_PRESENT_ID_EXTENSION_NAME) && has(there, VK_KHR_PRESENT_WAIT_EXTENSION_NAME);
        VkPhysicalDeviceFeatures2 asked{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
        auto ask = [&](auto& feature) { feature.pNext = asked.pNext, asked.pNext = &feature; };
        if (has(there, VK_EXT_MEMORY_PRIORITY_EXTENSION_NAME)) ask(f_priority);
        if (has(there, VK_EXT_DEVICE_FAULT_EXTENSION_NAME)) ask(f_fault);
        if (waits) ask(f_id), ask(f_wait);
        if (portability_subset_) ask(f_subset);
        if (asked.pNext) vkGetPhysicalDeviceFeatures2(gpu_, &asked);
        memory_priority_ = f_priority.memoryPriority, device_fault_ = f_fault.deviceFault;
        present_wait_ext_ = f_id.presentId && f_wait.presentWait;
        memory_budget_ = has(there, VK_EXT_MEMORY_BUDGET_EXTENSION_NAME);
        f_fault.deviceFaultVendorBinary = VK_FALSE;  // (not read)
        f13.pNext = nullptr;
        auto take = [&](bool on, auto& feature, const char* extension) {
            if (!on) return;
            feature.pNext = f13.pNext, f13.pNext = &feature;
            extensions.push_back(extension);
        };
        take(portability_subset_, f_subset, "VK_KHR_portability_subset");
        swizzled_views_ = !portability_subset_ || f_subset.imageViewFormatSwizzle;
        take(memory_priority_, f_priority, VK_EXT_MEMORY_PRIORITY_EXTENSION_NAME);
        take(device_fault_, f_fault, VK_EXT_DEVICE_FAULT_EXTENSION_NAME);
        take(present_wait_ext_, f_id, VK_KHR_PRESENT_ID_EXTENSION_NAME);
        take(present_wait_ext_, f_wait, VK_KHR_PRESENT_WAIT_EXTENSION_NAME);
        if (memory_budget_) extensions.push_back(VK_EXT_MEMORY_BUDGET_EXTENSION_NAME);
        exclusive_ext_ = surface_ && surface_caps2_ && has(there, kFullScreenExclusive);
        if (exclusive_ext_) extensions.push_back(kFullScreenExclusive);
    }
    // Points wider than a pixel (the game's sprites), where the device has them.
    VkPhysicalDeviceFeatures have{};
    vkGetPhysicalDeviceFeatures(gpu_, &have);
    VkPhysicalDeviceFeatures2 f2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    f2.pNext = &f13;
    f2.features.largePoints = have.largePoints;
    // Lines wider than a pixel (D3D's LineWidth), where the device has them.
    f2.features.wideLines = have.wideLines;
    // A limit on the depth bias (the projected shadows'), where the device has it.
    f2.features.depthBiasClamp = have.depthBiasClamp;
    bias_clamp_ = have.depthBiasClamp;
    // Anisotropic filtering (a setting), where the device has it.
    f2.features.samplerAnisotropy = have.samplerAnisotropy;
    if (have.samplerAnisotropy) {
        VkPhysicalDeviceProperties props{};
        vkGetPhysicalDeviceProperties(gpu_, &props);
        max_anisotropy_ = std::clamp<uint32_t>(uint32_t(props.limits.maxSamplerAnisotropy), 1, 16);
    }
    wide_lines_ = have.wideLines;
    {
        VkPhysicalDeviceProperties props{};
        vkGetPhysicalDeviceProperties(gpu_, &props);
        line_width_max_ = wide_lines_ ? props.limits.lineWidthRange[1] : 1.0f;
        lod_bias_max_ = !portability_subset_ || f_subset.samplerMipLodBias ? props.limits.maxSamplerLodBias : 0.0f;
        max_image_2d_ = std::max(4096u, props.limits.maxImageDimension2D);
    }
    // BC1-3 and BC7 sampled with filtering, where the device has them; QILIN_NO_BC=1 decodes them on the CPU instead.
    if (have.textureCompressionBC && !(std::getenv("QILIN_NO_BC") && *std::getenv("QILIN_NO_BC") == '1')) {
        const auto sampled = [&](VkFormat fmt) {
            VkFormatProperties fp{};
            vkGetPhysicalDeviceFormatProperties(gpu_, fmt, &fp);
            const VkFormatFeatureFlags need = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT |
                                              VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
            return (fp.optimalTilingFeatures & need) == need;
        };
        takes_blocks_ = sampled(VK_FORMAT_BC1_RGBA_UNORM_BLOCK) && sampled(VK_FORMAT_BC2_UNORM_BLOCK) && sampled(VK_FORMAT_BC3_UNORM_BLOCK);
        takes_bc7_ = sampled(VK_FORMAT_BC7_UNORM_BLOCK);  // (texture packs')
        f2.features.textureCompressionBC = takes_blocks_ || takes_bc7_;
    }
    // FSR 3's passes, where the device has what they need (fsr3::Inputs::init and the upscaler).
    f2.features.shaderStorageImageReadWithoutFormat = have.shaderStorageImageReadWithoutFormat;
    f2.features.shaderStorageImageWriteWithoutFormat = have.shaderStorageImageWriteWithoutFormat;
    storage_without_format_ = have.shaderStorageImageReadWithoutFormat && have.shaderStorageImageWriteWithoutFormat;
    f2.features.shaderStorageImageExtendedFormats = have.shaderStorageImageExtendedFormats;
    VkDeviceCreateInfo info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    info.pNext = &f2;
    info.queueCreateInfoCount = 1;
    info.pQueueCreateInfos = &q;
    info.enabledExtensionCount = uint32_t(extensions.size());
    info.ppEnabledExtensionNames = extensions.data();
    // A card whose driver was just changed, is broken or is switched off (a
    // laptop's second one) can be listed all the same: another one may do.
    if (const VkResult made = vkCreateDevice(gpu_, &info, nullptr, &device_); made != VK_SUCCESS) {
        device_ = VK_NULL_HANDLE;
        cant_start_.emplace_back(gpu_, vk_result_text(made));
        best_failed_ |= config_.card.empty() || card_ != config_.card;
        std::fprintf(stderr, "qilin: %s can't be started: %s\n", device_name_.c_str(), cant_start_.back().second.c_str());
        return false;
    }
    volkLoadDevice(device_);
    g_running = this;
    {
        const char* e = std::getenv("QILIN_CHECK_DRAW_STATE");
        check_state_ = config_.validation || (e && *e == '1');
        if (check_state_) state_guard::install();
    }
    vkGetDeviceQueue(device_, queue_family_, 0, &queue_);
    load_pipeline_cache();
    start_saver();
    static const bool at_exit = std::atexit(save_at_exit) == 0;
    if (at_exit) g_save_at_exit = this;

    VkCommandPoolCreateInfo pool{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pool.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pool.queueFamilyIndex = queue_family_;
    check(vkCreateCommandPool(device_, &pool, nullptr, &pool_), "vkCreateCommandPool");
    VkCommandBufferAllocateInfo alloc{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    alloc.commandPool = pool_;
    alloc.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    alloc.commandBufferCount = 4;
    const VkFenceCreateInfo fence{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    for (Slot& sl : slots_) {
        VkCommandBuffer made[4] = {};
        check(vkAllocateCommandBuffers(device_, &alloc, made), "vkAllocateCommandBuffers");
        sl.cmd = made[0], sl.upload = made[1], sl.window = made[2], sl.early = made[3];
        check(vkCreateFence(device_, &fence, nullptr, &sl.fence), "vkCreateFence");
        if (!ask_fence_) check(vkCreateFence(device_, &fence, nullptr, &ask_fence_), "vkCreateFence");
        const std::string n = std::to_string(&sl - slots_);
        name(VK_OBJECT_TYPE_COMMAND_BUFFER, sl.cmd, "frame commands " + n);
        name(VK_OBJECT_TYPE_COMMAND_BUFFER, sl.upload, "upload commands " + n);
        name(VK_OBJECT_TYPE_COMMAND_BUFFER, sl.window, "window commands " + n);
        name(VK_OBJECT_TYPE_COMMAND_BUFFER, sl.early, "early commands " + n);
    }
    cmd_ = slots_[0].cmd, fence_ = slots_[0].fence;
    return true;
}

uint32_t VulkanRenderer::memory_type(uint32_t allowed, VkMemoryPropertyFlags wanted) const {
    for (uint32_t i = 0; i < memory_.memoryTypeCount; ++i)
        if ((allowed & (1u << i)) && (memory_.memoryTypes[i].propertyFlags & wanted) == wanted) return i;
    fatal("finding a memory type", VK_ERROR_FEATURE_NOT_PRESENT);
}

// Both of them: which one a driver names for the same shortage differs. (On a
// lost device it is no shortage: nothing is given up for it, `fatal` says it.)
bool ran_out(VkResult r) { return (r == VK_ERROR_OUT_OF_DEVICE_MEMORY || r == VK_ERROR_OUT_OF_HOST_MEMORY) && !on_lost_device(); }

// An image's own memory: the device's. Where that has run out (a render
// resolution or a texture pack too large for the GPU, another program holding
// most of it), what the renderer only keeps for later goes first: the
// textures and targets given back, waited for, and the spare targets. Then,
// for what can wait a few frames (pictures_first_), replacement pictures. Then
// any memory the image can lie in (the computer's, slower, until there is
// room: bring_back), and only then does the run end.
VkDeviceMemory VulkanRenderer::image_memory(const VkMemoryRequirements& req, bool drawn) {
    VkMemoryAllocateInfo alloc{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    VkMemoryPriorityAllocateInfoEXT priority{VK_STRUCTURE_TYPE_MEMORY_PRIORITY_ALLOCATE_INFO_EXT};
    priority.priority = 1.0f;  // (everything else has the default, 0.5)
    if (drawn && memory_priority_) alloc.pNext = &priority;
    alloc.allocationSize = req.size;
    alloc.memoryTypeIndex = memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    VkDeviceMemory memory = VK_NULL_HANDLE;
    away_ = false;
    VkResult made = vkAllocateMemory(device_, &alloc, nullptr, &memory);
    if (ran_out(made)) {
        wait_idle();
        drop_spare_targets();
        made = vkAllocateMemory(device_, &alloc, nullptr, &memory);
        if (ran_out(made) && own_only_) return VK_NULL_HANDLE;
        if (ran_out(made) && replaced_bytes_) {
            g_short_bytes = std::max<uint64_t>(g_short_bytes.load(), req.size);
            if (may_refuse_ && pictures_first_) return VK_NULL_HANDLE;
        }
        constexpr VkMemoryPropertyFlags kNotForThese = VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT | VK_MEMORY_PROPERTY_PROTECTED_BIT |
                                                       VK_MEMORY_PROPERTY_DEVICE_COHERENT_BIT_AMD;  // (a feature not turned on)
        for (uint32_t i = 0; i < memory_.memoryTypeCount && ran_out(made); ++i) {
            if (!(req.memoryTypeBits & (1u << i)) || (memory_.memoryTypes[i].propertyFlags & kNotForThese)) continue;
            alloc.memoryTypeIndex = i;
            made = vkAllocateMemory(device_, &alloc, nullptr, &memory);
            away_ = made == VK_SUCCESS && !(memory_.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        }
        if (made == VK_SUCCESS && !std::exchange(told_memory_, true))
            std::fprintf(stderr, "qilin: %s ran out of its own memory: spare images were given up for a new one, which may be slower (said once; "
                                 "a lower render resolution or smaller texture packs need less)%s%s\n",
                         device_name_.c_str(), memory_budget_ ? "; " : "", memory_text().c_str());
    }
    if (may_refuse_ && ran_out(made)) return VK_NULL_HANDLE;
    check(made, "vkAllocateMemory");
    return memory;
}

VulkanRenderer::Mapped VulkanRenderer::mapped_memory(const VkMemoryRequirements& req, uint32_t first, bool waits) {
    constexpr VkMemoryPropertyFlags kVisible = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    constexpr VkMemoryPropertyFlags kNotForThese = VK_MEMORY_PROPERTY_PROTECTED_BIT | VK_MEMORY_PROPERTY_DEVICE_COHERENT_BIT_AMD;
    Mapped m;
    bool shared = false;  // whether the GPU's own memory was asked, too
    const auto of_type = [&](uint32_t type) {
        shared = shared || (memory_.memoryHeaps[memory_.memoryTypes[type].heapIndex].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT);
        VkMemoryAllocateInfo alloc{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        alloc.allocationSize = req.size;
        alloc.memoryTypeIndex = type;
        VkResult made = vkAllocateMemory(device_, &alloc, nullptr, &m.memory);
        if (made == VK_SUCCESS) {
            void* mapped = nullptr;
            made = vkMapMemory(device_, m.memory, 0, VK_WHOLE_SIZE, 0, &mapped);
            if (made == VK_SUCCESS) return m.at = static_cast<uint8_t*>(mapped), m.type = type, true;
            vkFreeMemory(device_, m.memory, nullptr);
            m.memory = VK_NULL_HANDLE;
            if (made == VK_ERROR_MEMORY_MAP_FAILED && !on_lost_device()) return false;
            if (!ran_out(made)) fatal("vkMapMemory", made);
            return false;
        }
        m.memory = VK_NULL_HANDLE;
        if (!ran_out(made)) fatal("vkAllocateMemory", made);
        return false;
    };
    for (int round = 0; round < (waits ? 2 : 1); ++round) {
        if (round) wait_idle(), drop_spare_targets();
        if (of_type(first)) return m;
        for (uint32_t i = 0; i < memory_.memoryTypeCount; ++i) {
            const VkMemoryPropertyFlags f = memory_.memoryTypes[i].propertyFlags;
            if (i != first && (req.memoryTypeBits & (1u << i)) && (f & kVisible) == kVisible && !(f & kNotForThese) && of_type(i)) return m;
        }
    }
    if (shared) {
        uint64_t most = g_short_bytes.load();
        while (most < req.size && !g_short_bytes.compare_exchange_weak(most, req.size)) {}
    }
    g_short_main = true;
    return m;
}

Target VulkanRenderer::create_target(VkFormat format, VkImageUsageFlags usage, VkImageAspectFlags aspect, uint32_t width,
                                     uint32_t height, uint32_t scale) {
    if (!width) width = config_.width;
    if (!height) height = config_.height;
    // A scale of its own: no larger than the device's images take.
    const uint32_t own = scale ? std::clamp(max_image_2d_ / std::max(width, height), 1u, scale) : 0;
    const uint32_t sx = own ? own : config_.scale_x, sy = own ? own : config_.scale_y;
    Target t = create_image(format, usage, aspect, width * sx, height * sy);
    t.sx = sx;
    t.sy = sy;
    t.own_scale = own != 0;
    return t;
}

void VulkanRenderer::drop_target(Target& t) {
    if (t.view) vkDestroyImageView(device_, t.view, nullptr);
    if (t.depth_view) vkDestroyImageView(device_, t.depth_view, nullptr);
    if (t.stencil_view) vkDestroyImageView(device_, t.stencil_view, nullptr);
    if (t.image) vkDestroyImage(device_, t.image, nullptr);
    if (t.memory) vkFreeMemory(device_, t.memory, nullptr);
    t = {};
}

void VulkanRenderer::drop_spare_targets() {
    for (Target& t : spare_targets_) drop_target(t);
    spare_targets_.clear();
}

Target VulkanRenderer::create_image(VkFormat format, VkImageUsageFlags usage, VkImageAspectFlags aspect, uint32_t width,
                                    uint32_t height) {
    // A target of the same shape given back earlier, the GPU done with it:
    // its contents are undefined, as a new image's (the callers clear it).
    for (size_t i = spare_targets_.size(); i-- > 0;) {
        Target& o = spare_targets_[i];
        if (o.format != format || o.usage != usage || o.aspect != aspect || o.width != width || o.height != height) continue;
        Target t = o;
        spare_targets_.erase(spare_targets_.begin() + ptrdiff_t(i));
        t.layout = VK_IMAGE_LAYOUT_UNDEFINED;
        t.sx = t.sy = 1;
        t.own_scale = false;
        t.rested = ~0ull;
        t.blank = false;
        t.drawn = t.drawn_before = t.drawn_now = {};
        return t;
    }
    Target t;
    t.aspect = aspect;
    t.format = format;
    t.usage = usage;
    t.width = width;
    t.height = height;
    VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = format;
    info.extent = {t.width, t.height, 1};
    info.mipLevels = 1;
    info.arrayLayers = 1;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.tiling = VK_IMAGE_TILING_OPTIMAL;
    info.usage = usage;
    info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    const VkResult made = vkCreateImage(device_, &info, nullptr, &t.image);
    if (may_refuse_ && ran_out(made)) return {};
    check(made, "vkCreateImage");
    VkMemoryRequirements req{};
    vkGetImageMemoryRequirements(device_, t.image, &req);
    t.memory = image_memory(req, true);
    if (!t.memory) {
        vkDestroyImage(device_, t.image, nullptr);
        return {};
    }
    t.away = away_;
    if (away_) g_left_out |= kRefusedNear;
    check(vkBindImageMemory(device_, t.image, t.memory, 0), "vkBindImageMemory");
    VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    view.image = t.image;
    view.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view.format = format;
    view.subresourceRange = {aspect, 0, 1, 0, 1};
    check(vkCreateImageView(device_, &view, nullptr, &t.view), "vkCreateImageView");
    return t;
}

bool VulkanRenderer::init(const Config& config, std::string* error) {
    config_ = config;
    stats_.on = std::getenv("QILIN_GPU_STATS") != nullptr;
    if (config_.width == 0 || config_.height == 0 || config_.width > 16384 || config_.height > 16384 || config_.back_buffers == 0 ||
        config_.back_buffers > 3 || config_.scale_x - 1 > 7 || config_.scale_y - 1 > 7) {
        *error = "bad frame buffer size or count";
        return false;
    }
    if (!create_instance(error)) return false;
    do {
        if (!pick_device(error)) return false;
    } while (!create_device());
    if (!cant_start_.empty()) std::fprintf(stderr, "qilin: drawing with %s instead\n", device_name_.c_str());
    if (best_failed_) g_refused |= kRefusedCard;
    if (config_.gpu < 0 && !config_.card.empty() && card_ != config_.card) {
        std::fprintf(stderr, "qilin: the graphics card chosen in the settings, %s, isn't there or can't draw the game: %s draws it\n",
                     config_.card.c_str(), device_name_.c_str());
        g_refused |= kRefusedChosen;
        g_other_card = true;
    }
    create_draw_objects();
    // A render scale whose frame the device's images can't hold (8x of
    // 640x480 is 5120 wide; many phones stop at 4096) is lowered to the
    // largest that fits, rather than vkCreateImage failing and ending the run.
    {
        const uint32_t want_x = config_.scale_x, want_y = config_.scale_y;
        config_.scale_x = std::clamp(max_image_2d_ / config_.width, 1u, config_.scale_x);
        config_.scale_y = std::clamp(max_image_2d_ / config_.height, 1u, config_.scale_y);
        if (config_.scale_x != want_x || config_.scale_y != want_y)
            std::fprintf(stderr, "qilin: render scale %ux%u is past %s's %u-pixel images: %ux%u instead\n", want_x, want_y,
                         device_name_.c_str(), max_image_2d_, config_.scale_x, config_.scale_y);
    }

    // B8G8R8A8: the byte order of the Xbox's A8R8G8B8 frame buffers.
    const VkImageUsageFlags color_usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                          VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    for (uint32_t i = 0; i < config_.back_buffers + 1; ++i)
        color_.push_back(create_target(VK_FORMAT_B8G8R8A8_UNORM, color_usage, VK_IMAGE_ASPECT_COLOR_BIT));
    back_ = 0;
    front_ = uint32_t(color_.size()) - 1;
    if (config_.depth_stencil)
        depth_ = create_target(depth_format_,
                               VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                                   (depth_sampled_ ? VK_IMAGE_USAGE_SAMPLED_BIT : 0),  // FSR 3 reads it
                               VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT);

    for (size_t i = 0; i < color_.size(); ++i) name(color_[i], "frame buffer " + std::to_string(i));
    name(depth_, "the frame's depth");

    // Every buffer starts as zeros, so a frame never shows what the GPU's memory held before.
    record();
    const VkClearColorValue zero_color{};
    const VkClearDepthStencilValue zero_depth{};
    for (Target& t : color_) {
        transition(t, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        const VkImageSubresourceRange range{t.aspect, 0, 1, 0, 1};
        vkCmdClearColorImage(cmd_, t.image, t.layout, &zero_color, 1, &range);
    }
    if (depth_.image) {
        transition(depth_, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        const VkImageSubresourceRange range{depth_.aspect, 0, 1, 0, 1};
        vkCmdClearDepthStencilImage(cmd_, depth_.image, depth_.layout, &zero_depth, 1, &range);
    }
    {  // what a texture set holds for a stage with no texture
        TextureData blank;
        blank.width = blank.height = 1;
        blank.rgba = {0, 0, 0, 255};
        blank_view_ = textures_.at(create_texture(blank)).view;
    }
    submit();
    start_builder();
    first_segments();
    start_library();
    return true;
}

void VulkanRenderer::destroy() {
    const Catching none(Catches::None);  // (nothing is thrown out of here)
    going_ = true;
    VulkanRenderer* self = this;
    g_save_at_exit.compare_exchange_strong(self, nullptr);
    // What is kept between runs first: the rest is the driver's work,
    // which can fail (below) or, over a lost GPU, never come back.
    if (device_) stop_ahead(), stop_library(), stop_builder(), stop_saver();
    // (Those threads ask through it whether the device is lost: only now.)
    const VulkanRenderer *running = this, *gone = this;
    g_running.compare_exchange_strong(running, nullptr);
    const bool lost = g_lost.compare_exchange_strong(gone, nullptr);
    bool keep_device = false;
    if (device_) {
        if (!lost) save_pipeline_cache();  // (the recipes are written: stop_library)
        vkDeviceWaitIdle(device_);
        auto drop = [&](Target& t) {
            if (t.view) vkDestroyImageView(device_, t.view, nullptr);
            if (t.depth_view) vkDestroyImageView(device_, t.depth_view, nullptr);
            if (t.stencil_view) vkDestroyImageView(device_, t.stencil_view, nullptr);
            if (t.image) vkDestroyImage(device_, t.image, nullptr);
            if (t.memory) vkFreeMemory(device_, t.memory, nullptr);
        };
        for (Target& t : color_) drop(t);
        for (Target& t : fsr_images_) drop(t);
        for (Target& t : smaa_images_) drop(t);
        for (Target& t : soft_images_) drop(t);
        for (VkPipeline p : smaa_pipelines_) if (p) vkDestroyPipeline(device_, p, nullptr);
        if (pack_pipeline_) vkDestroyPipeline(device_, pack_pipeline_, nullptr);
        if (whole_depth_pipeline_) vkDestroyPipeline(device_, whole_depth_pipeline_, nullptr);
        if (pack_layout_) vkDestroyPipelineLayout(device_, pack_layout_, nullptr);
        if (pack_set_layout_) vkDestroyDescriptorSetLayout(device_, pack_set_layout_, nullptr);
        if (smaa_layout_) vkDestroyPipelineLayout(device_, smaa_layout_, nullptr);
        if (smaa_set_layout_) vkDestroyDescriptorSetLayout(device_, smaa_set_layout_, nullptr);
        for (VkPipeline p : fsr_pipelines_) if (p) vkDestroyPipeline(device_, p, nullptr);
        if (fsr_layout_) vkDestroyPipelineLayout(device_, fsr_layout_, nullptr);
        if (fsr_set_layout_) vkDestroyDescriptorSetLayout(device_, fsr_set_layout_, nullptr);
        fsr3_.destroy();
        effects_.destroy();
        for (auto& [key, l] : motion_pipelines_) drop_later(l);
        if (motion_fs_) vkDestroyShaderModule(device_, motion_fs_, nullptr);
        if (motion_layout_) vkDestroyPipelineLayout(device_, motion_layout_, nullptr);
        if (motion_set_layout_) vkDestroyDescriptorSetLayout(device_, motion_set_layout_, nullptr);
        if (motion_pool_) vkDestroyDescriptorPool(device_, motion_pool_, nullptr);
        for (auto& [key, l] : shadow_mark_pipelines_) drop_later(l);
        if (shadow_pipeline_) vkDestroyPipeline(device_, shadow_pipeline_, nullptr);
        if (shadow_layout_) vkDestroyPipelineLayout(device_, shadow_layout_, nullptr);
        if (shadow_set_layout_) vkDestroyDescriptorSetLayout(device_, shadow_set_layout_, nullptr);
        for (Target* t : {&shadow_masks_[0], &shadow_masks_[1], &shadow_moved_})
            if (t->image) drop_target(*t);
        fsr3_upscale_shutdown();
        fsr3_fg_shutdown();
        for (Target* t : {&fg_hudless_, &fg_with_hud_, &fg_out_})
            if (t->image) drop_target(*t);
        for (auto& [id, t] : render_targets_) drop(t);
        for (auto& [id, t] : depth_targets_) drop(t);
        for (Target& t : dead_targets_) drop(t);
        dead_targets_.clear();
        drop(upload_scratch_);
        drop(depth_);
        drop(whole_depth_);
        for (VkImageView v : swap_views_) vkDestroyImageView(device_, v, nullptr);
        for (auto& [k, p] : present_pipelines_) vkDestroyPipeline(device_, p, nullptr);
        if (present_layout_) vkDestroyPipelineLayout(device_, present_layout_, nullptr);
        if (present_set_layout_) vkDestroyDescriptorSetLayout(device_, present_set_layout_, nullptr);
        if (present_vs_) vkDestroyShaderModule(device_, present_vs_, nullptr);
        auto drop_texture = [&](Texture& t) {
            if (t.view) vkDestroyImageView(device_, t.view, nullptr);
            if (t.image) vkDestroyImage(device_, t.image, nullptr);
            if (!t.pooled && t.memory) vkFreeMemory(device_, t.memory, nullptr);
        };
        for (auto& [id, t] : textures_) drop_texture(t);
        for (auto& [id, u] : unpacked_) drop_texture(u.rgba);
        for (Texture& t : dead_textures_) drop_texture(t);
        for (auto& [b, m] : staging_) vkDestroyBuffer(device_, b, nullptr), vkFreeMemory(device_, m, nullptr);
        for (uint32_t i = 0; i < kSlots; ++i) retire(i);
        drop_spare_targets();
        for (PoolBlock& b : texture_blocks_)
            if (b.memory) vkFreeMemory(device_, b.memory, nullptr);
        texture_blocks_.clear();
        if (pipeline_cache_) vkDestroyPipelineCache(device_, pipeline_cache_, nullptr);
        for (auto& [k, pl] : pipelines_) vkDestroyPipeline(device_, pl, nullptr);
        for (auto& [k, m] : shaders_) vkDestroyShaderModule(device_, m, nullptr);
        for (auto& [d, smp] : samplers_) vkDestroySampler(device_, smp, nullptr);
        for (Slot& sl : slots_) {
            if (sl.ring) vkDestroyBuffer(device_, sl.ring, nullptr);
            if (sl.ring_memory) vkFreeMemory(device_, sl.ring_memory, nullptr);
            if (sl.near_buffer) vkDestroyBuffer(device_, sl.near_buffer, nullptr);
            if (sl.near_memory) vkFreeMemory(device_, sl.near_memory, nullptr);
            if (sl.pool) vkDestroyDescriptorPool(device_, sl.pool, nullptr);
            if (sl.fence) vkDestroyFence(device_, sl.fence, nullptr);
            if (sl.acquired) vkDestroySemaphore(device_, sl.acquired, nullptr);
            for (VkSemaphore sem : sl.acquire_waited) vkDestroySemaphore(device_, sem, nullptr);
        }
        if (ask_fence_) vkDestroyFence(device_, ask_fence_, nullptr), ask_fence_ = VK_NULL_HANDLE;
        for (VkSemaphore sem : acquire_free_) vkDestroySemaphore(device_, sem, nullptr);
        acquire_free_.clear();
        if (early_signal_) vkDestroySemaphore(device_, early_signal_, nullptr), early_signal_ = VK_NULL_HANDLE;
        if (times_) vkDestroyQueryPool(device_, times_, nullptr), times_ = VK_NULL_HANDLE;
        for (auto& plane : planes_)
            for (Segment& p : plane) {
                if (p.buffer) vkDestroyBuffer(device_, p.buffer, nullptr);
                if (p.card) vkDestroyBuffer(device_, p.card, nullptr);
            }
        for (const SegmentBlock& b : segment_blocks_) vkFreeMemory(device_, b.memory, nullptr);
        segment_blocks_.clear();
        for (VkDeviceMemory m : card_blocks_) vkFreeMemory(device_, m, nullptr);
        card_blocks_.clear();
        if (pipeline_layout_) vkDestroyPipelineLayout(device_, pipeline_layout_, nullptr);
        if (set_layout_) vkDestroyDescriptorSetLayout(device_, set_layout_, nullptr);
        if (texture_set_layout_) vkDestroyDescriptorSetLayout(device_, texture_set_layout_, nullptr);
        if (uniform_pool_) vkDestroyDescriptorPool(device_, uniform_pool_, nullptr);
        for (VkDescriptorPool p : texture_pools_) vkDestroyDescriptorPool(device_, p, nullptr);
        texture_pools_.clear();
        if (readback_) vkDestroyBuffer(device_, readback_, nullptr);
        if (readback_memory_) vkFreeMemory(device_, readback_memory_, nullptr);
        if (swapchain_) vkDestroySwapchainKHR(device_, swapchain_, nullptr);
        for (VkSemaphore sem : rendered_) vkDestroySemaphore(device_, sem, nullptr);
        if (pool_) vkDestroyCommandPool(device_, pool_, nullptr);
#if defined(_WIN32)
        // NVIDIA's driver for Windows starts worker threads of its own for
        // some seconds after a device is made (one 2.5 s after it), and
        // starts them still while vkDestroyDevice takes the pool down: such
        // a thread calls a null pointer, and the process ends in it. Seen
        // with 581.80 in the tests and in a program of a few lines that only
        // makes and destroys devices; a second's wait before didn't stop it.
        // The device's objects are gone, and a renderer goes only as the run
        // ends or its device is lost, so the device and its instance are left
        // to the process's end.
        VkPhysicalDeviceProperties props{};
        vkGetPhysicalDeviceProperties(gpu_, &props);
        keep_device = props.vendorID == 0x10DE;
#endif
        if (!keep_device) vkDestroyDevice(device_, nullptr);
        device_ = VK_NULL_HANDLE;
    }
    if (surface_) vkDestroySurfaceKHR(instance_, surface_, nullptr);
    surface_ = VK_NULL_HANDLE;
    if (messenger_) vkDestroyDebugUtilsMessengerEXT(instance_, messenger_, nullptr);
    if (instance_ && !keep_device) vkDestroyInstance(instance_, nullptr);
    instance_ = VK_NULL_HANDLE;
}

void VulkanRenderer::record() {
    if (recording_) return;
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    check(vkBeginCommandBuffer(cmd_, &begin), "vkBeginCommandBuffer");
    recording_ = true;
    drawn_.valid = false;
    if (times_) {
        vkCmdResetQueryPool(cmd_, times_, slot_ * kTimes, 4);
        vkCmdResetQueryPool(cmd_, times_, slot_ * kTimes + 6, 6);
        vkCmdWriteTimestamp2(cmd_, VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, times_, slot_ * kTimes);
        slots_[slot_].timed = true, slots_[slot_].timed_present = false, slots_[slot_].timed_effects = slots_[slot_].timed_glow = 0;
    }
}

void VulkanRenderer::transition(Target& t, VkImageLayout to, bool discard) {
    // Dynamic-rendering instances have no implicit external dependency: a
    // layout kept from one pass to the next still needs a barrier to order
    // the first pass's writes before the second's.
    if (t.layout == to && to != VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL &&
        to != VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL && to != VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL &&
        to != VK_IMAGE_LAYOUT_GENERAL) {
        // Read as it is, but read here: not to be cleared and drawn ahead of these commands (begin_early).
        if (!early_) t.touched = stretch_;
        return;
    }
    VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    layout_use(t.layout, b.srcStageMask, b.srcAccessMask);
    layout_use(to, b.dstStageMask, b.dstAccessMask);
    // (Still after the last use of it: only its contents are let go, so a GPU
    // that keeps them compressed has nothing to carry over.)
    b.oldLayout = discard ? VK_IMAGE_LAYOUT_UNDEFINED : t.layout;
    b.newLayout = to;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = t.image;
    b.subresourceRange = {t.aspect, 0, 1, 0, 1};
    VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dep.imageMemoryBarrierCount = 1;
    dep.pImageMemoryBarriers = &b;
    vkCmdPipelineBarrier2(cmd_, &dep);
    ++stats_.barriers;
    if (!early_) t.written = t.touched = stretch_;
    t.layout = to;
    if (to != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL && to != VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL) t.blank = false;  // about to be written
}

Part VulkanRenderer::in_tiles(const Part& p, const Target& t) const {
    const Part all = whole_of(t);
    return {std::max(p.x0 & ~31, 0), std::max(p.y0 & ~31, 0), std::min((p.x1 + 31) & ~31, all.x1), std::min((p.y1 + 31) & ~31, all.y1)};
}

void VulkanRenderer::cover(const Part& p) {
    Target& t = target();
    if (t.drawn_frame != frames_) t.drawn_before = std::exchange(t.drawn_now, {}), t.drawn_frame = frames_;
    t.drawn_now.add(p);
    if (!pass_area_.holds(p)) {
        // The same pass, larger: what it drew is loaded again, and outside it the image holds what it should.
        flush_deferred();
        vkCmdEndRendering(cmd_);
        const bool blank = t.blank;
        transition(t, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        t.blank = blank;
        Part area = pass_area_;
        area.add(p);
        pass_area_ = in_tiles(area, t);
        VkRenderingAttachmentInfo color{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        color.imageView = t.view;
        color.imageLayout = t.layout;
        color.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
        color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        VkRenderingInfo info{VK_STRUCTURE_TYPE_RENDERING_INFO};
        info.renderArea = pass_area_.rect();
        info.layerCount = 1;
        info.colorAttachmentCount = 1;
        info.pColorAttachments = &color;
        vkCmdBeginRendering(cmd_, &info);
        ++counts_.passes;
        if (stats_.on) {
            ++stats_.passes, ++stats_.target_passes, ++stats_.color_loads, ++stats_.ends[size_t(EndWhy::Larger)];
            stats_.stored += stats_.pass_color;
            stats_.pass_color = VkDeviceSize(info.renderArea.extent.width) * info.renderArea.extent.height * 4;
            stats_.loaded += stats_.pass_color;
        }
    }
    t.drawn.add(p);
}

void VulkanRenderer::begin_pass() {
    if (pass_open_) return;
    record();
    if (held_.on && !begin_early()) {
        release_held();
        if (std::exchange(images_used_, false)) next_stretch();
    }
    Target& back = target();
    const Part all = whole_of(back), next = std::exchange(next_part_, {});
    const auto& to = pending_.color_value.float32;
    const bool blanks = current_rt_ && pending_.color && to[0] == 0 && to[1] == 0 && to[2] == 0 && to[3] == 0;
    const bool blank = current_rt_ && (blanks || (!pending_.color && back.blank));
    pass_area_ = all;
    if (parts_ && blanks && back.blank && !next.empty() && !depth_target()) {
        Part area = back.drawn;
        area.add(next), area.add(back.drawn_before), area.add(back.drawn_now);
        pass_area_ = in_tiles(area, back);
    }
    const bool whole_target = pass_area_.holds(all);
    counts_.part_passes += !whole_target;
    transition(back, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, pending_.color && whole_target);  // (each silhouette starts with a whole clear)
    back.blank = blank;
    if (blanks) back.drawn = {};
    VkRenderingAttachmentInfo color{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    color.imageView = back.view;
    color.imageLayout = back.layout;
    color.loadOp = pending_.color ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
    color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    color.clearValue.color = pending_.color_value;
    VkRenderingAttachmentInfo depth{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO}, stencil{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    VkRenderingInfo info{VK_STRUCTURE_TYPE_RENDERING_INFO};
    // FSR 3's scene in the back buffer's top left: a pass that clears nothing
    // loads and stores only that. Each character's shadow ends the pass and
    // starts it again (its silhouette goes into a texture between), and a
    // tile-based GPU read and wrote the whole buffer each time, four times
    // the scene in Performance mode.
    pass_part_ = in_scene() && !pending_.color && !pending_.depth && !pending_.stencil &&
                 (scene_.width < back.width || scene_.height < back.height);
    info.renderArea = pass_part_ ? VkRect2D{{0, 0}, {scene_.width, scene_.height}} : pass_area_.rect();
    const VkExtent2D area = info.renderArea.extent;
    info.layerCount = 1;
    info.colorAttachmentCount = 1;
    info.pColorAttachments = &color;
    if (Target* dt = depth_target()) {
        transition(*dt, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
                   pending_.depth && pending_.stencil && dt->width == back.width && dt->height == back.height);  // (one larger keeps the rest)
        depth.imageView = stencil.imageView = dt->view;
        depth.imageLayout = stencil.imageLayout = dt->layout;
        depth.storeOp = stencil.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        depth.loadOp = pending_.depth ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
        stencil.loadOp = pending_.stencil ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
        depth.clearValue.depthStencil = stencil.clearValue.depthStencil = {pending_.depth_value, pending_.stencil_value};
        info.pDepthAttachment = &depth;
        info.pStencilAttachment = &stencil;
    }
    vkCmdBeginRendering(cmd_, &info);
    pass_open_ = true;
    ++counts_.passes;
    if (stats_.on) {
        GpuStats& s = stats_;
        ++s.passes;
        s.target_passes += current_rt_ != 0;
        s.pass_color = VkDeviceSize(area.width) * area.height * 4;
        s.color_clears += pending_.color, s.color_loads += !pending_.color;
        if (!pending_.color) s.loaded += s.pass_color;
        s.pass_depth = 0;
        if (Target* dt = depth_target()) {
            ++s.depth_passes;
            s.pass_depth = VkDeviceSize(pass_part_ ? area.width : dt->width) * (pass_part_ ? area.height : dt->height) * (depth_format_ == VK_FORMAT_D24_UNORM_S8_UINT ? 4 : 5);
            const bool cleared = pending_.depth && pending_.stencil;  // both aspects: nothing of it read
            s.depth_clears += cleared, s.depth_loads += !cleared;
            if (!cleared) s.loaded += s.pass_depth;
            if (auto it = s.depth_unread.find(dt->image); it != s.depth_unread.end()) {
                if (cleared) s.depth_stored_unread += it->second;
                s.depth_unread.erase(it);
            }
            s.pass_depth_image = dt->image;
        }
    }
    pending_ = {};
}

void VulkanRenderer::end_pass(EndWhy why) {
    flush_deferred();
    if (pending_.color || pending_.depth || pending_.stencil) begin_pass();  // clears nothing drew after still happen
    if (!pass_open_) {
        if (held_.on && why != EndWhy::SetTarget) release_held();
        return;
    }
    vkCmdEndRendering(cmd_);
    pass_open_ = false;
    if (stats_.on) {
        ++stats_.ends[size_t(why)];
        stats_.stored += stats_.pass_color + stats_.pass_depth;
        stats_.depth_stored += stats_.pass_depth;
        if (stats_.pass_depth) stats_.depth_unread[stats_.pass_depth_image] = stats_.pass_depth;
    }
    if (early_) {  // readable for the frame's draws, which come after all of these commands
        transition(target(), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        early_ = false;
        cmd_ = slots_[slot_].cmd;
    } else if (!held_.on && !shadow_marks_.empty()) {
        draw_shadow_marks();
    }
    // What comes next (all but another target) goes into the frame's commands, outside any pass.
    if (held_.on && why != EndWhy::SetTarget) release_held();
}

void VulkanRenderer::hold_pass() {
    held_.on = true;
    held_.rt = current_rt_, held_.depth = rt_depth_, held_.part = pass_part_;
    held_.drawn = drawn_;
    std::swap(held_.deferred, deferred_);
    held_.pass_color = stats_.pass_color, held_.pass_depth = stats_.pass_depth, held_.pass_depth_image = stats_.pass_depth_image;
    pass_open_ = pass_part_ = false;
}

void VulkanRenderer::take_held() {
    held_.on = false;
    current_rt_ = held_.rt, rt_depth_ = held_.depth, pass_part_ = held_.part;
    drawn_ = held_.drawn;
    deferred_.clear();  // (empty: the texture's pass has ended)
    std::swap(held_.deferred, deferred_);
    stats_.pass_color = held_.pass_color, stats_.pass_depth = held_.pass_depth, stats_.pass_depth_image = held_.pass_depth_image;
    pass_open_ = true;
}

void VulkanRenderer::release_held() {
    const uint32_t rt = current_rt_, depth = rt_depth_;
    const PendingClear waiting = std::exchange(pending_, {});
    take_held();
    end_pass(EndWhy::SetTarget);
    current_rt_ = rt, rt_depth_ = depth;
    pending_ = waiting;
}

// The pass about to begin, into a texture with the back buffer's held, begun
// in the early commands; false where it has to be in the frame's: it starts
// from what the texture (or a depth buffer) holds, or something it would
// write is used by them already.
bool VulkanRenderer::begin_early() {
    if (!current_rt_ || !pending_.color) return false;
    const Target* dt = depth_target();
    if (dt && (!pending_.depth || !pending_.stencil || dt->width != target().width || dt->height != target().height || dt->touched == stretch_))
        return false;
    if (target().touched == stretch_) {
        Target& t = target();
        Target n;
        if (const size_t i = resting(t, stretch_); i < dead_targets_.size()) {  // an earlier stretch's, which is done with it by now
            n = dead_targets_[i];
            dead_targets_.erase(dead_targets_.begin() + ptrdiff_t(i));
        } else {
            const VkDeviceSize bytes = VkDeviceSize(t.width) * t.height * 4;
            // (FSR 3's shadow mask is drawn where the pass ends, against the depth
            // it has by then: with projections waiting for it, it ends as ever,
            // and its scene is one stretch.)
            if (early_images_ >= kEarlyImages && (!shadow_marks_.empty() || early_images_ >= kEarlyImagesMost || early_bytes_ + bytes > spare_bytes_ / 2)) {
                images_used_ = !scene_.active && slots_[slot_].stretched + 1 < kStretchesMost && resting(t, stretch_ + 1) < dead_targets_.size();
                return false;
            }
            // A spare one that is known to be blank but for a part, before any other.
            if (const auto spare = std::ranges::find_if(spare_targets_, [&](const Target& s) { return s.blank && same_shape(s, t); }); spare != spare_targets_.end()) {
                n = *spare;
                spare_targets_.erase(spare);
            } else {
                const MayRefuse may(may_refuse_);
                n = create_target(t.format, t.usage, t.aspect, t.width / t.sx, t.height / t.sy, t.own_scale ? t.sx : 0);
                if (!n.image) return false;  // (no memory for a second one)
            }
            ++early_images_, early_bytes_ += bytes;
        }
        n.sx = t.sx, n.sy = t.sy, n.own_scale = t.own_scale, n.rested = ~0ull;
        n.drawn_before = t.drawn_before, n.drawn_now = t.drawn_now, n.drawn_frame = t.drawn_frame;
        t.rested = stretch_;
        dead_targets_.push_back(t);
        t = n;
    }
    cmd_ = slots_[slot_].early;
    if (!early_recording_) {
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        check(vkBeginCommandBuffer(cmd_, &begin), "vkBeginCommandBuffer");
        early_recording_ = true;
        if (times_ && !slots_[slot_].stretched) {  // (a later stretch's are within the frame's time)
            vkCmdResetQueryPool(cmd_, times_, slot_ * kTimes + 4, 2);
            vkCmdWriteTimestamp2(cmd_, VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, times_, slot_ * kTimes + 4);
        }
    }
    drawn_.valid = false;
    early_ = true;
    ++counts_.early_passes;
    return true;
}

// An image of this shape that another took the place of in a stretch before this one.
size_t VulkanRenderer::resting(const Target& like, uint64_t before) const {
    size_t i = 0;
    for (; i < dead_targets_.size(); ++i) {
        const Target& t = dead_targets_[i];
        if (t.rested < before && same_shape(t, like)) break;
    }
    return i;
}

void VulkanRenderer::end_early() {
    const VkCommandBuffer early = slots_[slot_].early;
    if (times_ && !slots_[slot_].stretched)
        vkCmdWriteTimestamp2(early, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, times_, slot_ * kTimes + 5), slots_[slot_].timed_early = true;
    check(vkEndCommandBuffer(early), "vkEndCommandBuffer");
}

// Outside any pass, the frame's commands recording: they and the early ones
// are kept for the submission, and two more take their place.
void VulkanRenderer::next_stretch() {
    Slot& sl = slots_[slot_];
    if (sl.stretched == sl.stretches.size()) {
        VkCommandBufferAllocateInfo alloc{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        alloc.commandPool = pool_;
        alloc.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        alloc.commandBufferCount = 2;
        VkCommandBuffer made[2] = {};
        check(vkAllocateCommandBuffers(device_, &alloc, made), "vkAllocateCommandBuffers");
        sl.stretches.push_back({made[0], made[1], false});
    }
    const bool early = std::exchange(early_recording_, false);
    if (early) end_early();
    check(vkEndCommandBuffer(cmd_), "vkEndCommandBuffer");
    Slot::Stretch& s = sl.stretches[sl.stretched++];
    std::swap(s.cmd, sl.cmd), std::swap(s.early, sl.early);
    s.early_used = early;
    cmd_ = sl.cmd;
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    check(vkBeginCommandBuffer(cmd_, &begin), "vkBeginCommandBuffer");
    drawn_.valid = false;
    ++stretch_;
    ++stats_.stretches;
}

void VulkanRenderer::print_stats() {
    GpuStats& s = stats_;
    if (!s.on || s.frames % 300 != 0) return;
    const double f = double(s.frames);
    std::fprintf(stderr,
                 "qilin: gpu stats, %llu frames: %.2f passes a frame (%.2f into textures; colour %.2f loaded, %.2f cleared; "
                 "depth %.2f loaded, %.2f cleared); %.2f MB loaded, %.2f MB stored a frame (%.2f MB of it depth); "
                 "%.2f clears inside passes, %.2f texture uploads (%.1f KB) a frame; gamma ramps %llu (%llu the identity); "
                 "depth stored and never read %.2f MB a frame\n",
                 (unsigned long long)s.frames, s.passes / f, s.target_passes / f, s.color_loads / f, s.color_clears / f, s.depth_loads / f,
                 s.depth_clears / f, s.loaded / f / 1e6, s.stored / f / 1e6, s.depth_stored / f / 1e6, s.clear_attachments / f, s.uploads / f,
                 s.upload_bytes / f / 1e3, (unsigned long long)s.gamma_sets, (unsigned long long)s.gamma_identity,
                 s.depth_stored_unread / f / 1e6);
    if (times_)
        std::fprintf(stderr, "qilin: gpu stats: the GPU busy %.2f ms a frame, the present pass (SMAA, FSR, scaling, the menu) %.2f ms of it\n",
                     s.gpu_ms / f, s.present_ms / f);
    if (s.occlusion_ms > 0 || s.glow_ms > 0)
        std::fprintf(stderr, "qilin: gpu stats: of it %.3f ms a frame ambient occlusion, %.3f ms glow\n", s.occlusion_ms / f, s.glow_ms / f);
    std::fprintf(stderr, "qilin: gpu stats: waited %.2f ms a frame for the GPU, %.2f ms for the display\n", s.gpu_wait_ms / f, s.display_wait_ms / f);
    if (picture_.shortest) std::fprintf(stderr, "qilin: gpu stats: the queue kept a frame shorter in %llu frames\n", (unsigned long long)s.kept_short);
    if (s.shadow_marks)
        std::fprintf(stderr, "qilin: gpu stats: FSR 3's shadow mask: %.2f projections drawn into it a frame, in %.2f passes\n",
                     double(s.shadow_marks) / f, double(s.shadow_mark_passes) / f);
    if (fg_made_) std::fprintf(stderr, "qilin: gpu stats: frame generation has made %llu frames\n", (unsigned long long)fg_made_);
    std::fprintf(stderr, "qilin: gpu stats: %.2f barriers, %.2f submissions, %.2f rounds of their images and %.2f passes run before the frame's a frame; %llu pipelines made for draws, waited for %.1f ms in all, %.1f ms in the "
                         "worst frame; a submission took at most %.1f MB of its ring, %u vertices of its own and %.1f MB of staging buffers; "
                         "the arena drawn from up to vertex %u, attributes %04X, and %04X of draws' own\n",
                 double(s.barriers) / f, double(s.submissions) / f, double(s.stretches) / f, double(counts_.early_passes) / f, (unsigned long long)s.pipelines, s.pipeline_ms, s.pipeline_worst_ms, double(s.ring_peak) / 1e6,
                 s.slot_vertices_peak, double(s.staging_peak) / 1e6, s.arena_end, s.arena_inputs, s.own_inputs);
    std::fprintf(stderr, "qilin: gpu stats: %.1f KB of kept vertices drawn a frame, %.1f KB copied to the GPU's own memory; uniforms in %s\n", double(s.arena_drawn) / f / 1e3,
                 double(s.arena_copied) / f / 1e3, slots_[0].near_mapped ? "the GPU's own memory" : "the ring");
    print_memory();
    static const char* const kWhy[] = {"other", "present", "show", "flush", "write", "read", "submission", "upload", "destroy",
                                       "copy", "scale", "create target", "pack depth", "set target", "sample target", "a larger part"};
    std::string ends;
    for (size_t i = 0; i < size_t(EndWhy::Count); ++i)
        if (s.ends[i]) ends += std::string(ends.empty() ? "" : ", ") + kWhy[i] + " " + std::to_string(s.ends[i]);
    std::fprintf(stderr, "qilin: gpu stats: passes ended by %s; textures %llu (%.1f MB as RGBA8): colour %llu (%.1f MB), grey %llu (%.1f MB), "
                 "grey and alpha %llu (%.1f MB), alpha alone %llu (%.1f MB), red and green %llu (%.1f MB)\n",
                 ends.c_str(), (unsigned long long)s.textures, s.texture_bytes / 1e6, (unsigned long long)s.compact_textures[0],
                 s.compact_bytes[0] / 1e6, (unsigned long long)s.compact_textures[1], s.compact_bytes[1] / 1e6,
                 (unsigned long long)s.compact_textures[2], s.compact_bytes[2] / 1e6, (unsigned long long)s.compact_textures[3],
                 s.compact_bytes[3] / 1e6, (unsigned long long)s.compact_textures[4], s.compact_bytes[4] / 1e6);
}

void VulkanRenderer::clear(const Rect* rects, uint32_t count, uint32_t flags, const float rgba[4], float depth, uint32_t stencil) {
    flush_deferred();
    if (!target_has_depth()) flags &= ~uint32_t(kClearDepth | kClearStencil);
    if (!(flags & (kClearColor | kClearDepth | kClearStencil))) return;
    const uint32_t tw = target().width, th = target().height, sx = target().sx, sy = target().sy;
    // Clip the rectangles (the game's pixels) to the buffer; no rectangles
    // means all of it. In FSR 3's scene they're where the scene is drawn,
    // smaller (all of it is still all of it).
    const double kx = in_scene() ? double(scene_.scale_x) : 1.0, ky = in_scene() ? double(scene_.scale_y) : 1.0;
    std::vector<VkClearRect> clipped;
    bool whole = count == 0;
    for (uint32_t i = 0; i < count; ++i) {
        int64_t x0 = std::max<int64_t>(int64_t(rects[i].x) * sx, 0), y0 = std::max<int64_t>(int64_t(rects[i].y) * sy, 0);
        int64_t x1 = std::min<int64_t>((int64_t(rects[i].x) + rects[i].w) * sx, tw);
        int64_t y1 = std::min<int64_t>((int64_t(rects[i].y) + rects[i].h) * sy, th);
        if (x1 <= x0 || y1 <= y0) continue;
        whole = whole || (x0 == 0 && y0 == 0 && x1 == tw && y1 == th);
        x0 = std::llround(double(x0) * kx), x1 = std::llround(double(x1) * kx), y0 = std::llround(double(y0) * ky), y1 = std::llround(double(y1) * ky);
        if (x1 <= x0 || y1 <= y0) continue;
        clipped.push_back({{{int32_t(x0), int32_t(y0)}, {uint32_t(x1 - x0), uint32_t(y1 - y0)}}, 0, 1});
    }
    if (!whole && clipped.empty()) return;
    if ((flags & kClearDepth) && scene_.ended && current_rt_ == 0 && rt_depth_ == scene_.depth) {
        if (!whole) enlarge_scene_depth();
        else scene_depth_gone_ = true;
    }
    if (whole && (flags & kClearDepth) && in_scene()) motion_before_clear_ = object_motion_.size();
    if (whole && (flags & kClearColor) && scene_.ended && current_rt_ == 0 && fg_due_) fg_due_ = false, fg_missed_ = true;  // the scene isn't what is shown
    VkClearColorValue color{};
    for (int k = 0; k < 4; ++k) color.float32[k] = rgba[k];

    if (whole && pass_open_ && pass_part_) end_pass();  // (it covers the scene alone: the clear is all of the buffer)
    if (whole && !pass_open_) {  // becomes the load operation of the pass that follows
        if (flags & kClearColor) pending_.color = true, pending_.color_value = color;
        if (flags & kClearDepth) pending_.depth = true, pending_.depth_value = depth;
        if (flags & kClearStencil) pending_.stencil = true, pending_.stencil_value = stencil;
        return;
    }
    begin_pass();
    if (current_rt_) cover(whole_of(target()));
    if (whole) clipped.assign(1, {{{0, 0}, {tw, th}}, 0, 1});
    VkClearAttachment attachments[2]{};
    uint32_t n = 0;
    if (flags & kClearColor) {
        attachments[n].aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        attachments[n].colorAttachment = 0;
        attachments[n++].clearValue.color = color;
    }
    if (flags & (kClearDepth | kClearStencil)) {
        VkImageAspectFlags aspect = 0;
        if (flags & kClearDepth) aspect |= VK_IMAGE_ASPECT_DEPTH_BIT;
        if (flags & kClearStencil) aspect |= VK_IMAGE_ASPECT_STENCIL_BIT;
        attachments[n].aspectMask = aspect;
        attachments[n++].clearValue.depthStencil = {depth, stencil};
    }
    vkCmdClearAttachments(cmd_, n, attachments, uint32_t(clipped.size()), clipped.data());
    stats_.clear_attachments += stats_.on;
}

VkCommandBuffer VulkanRenderer::upload_commands() {
    const VkCommandBuffer up = slots_[slot_].upload;
    if (uploading_) return up;
    record();  // (the submission they go with)
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    check(vkBeginCommandBuffer(up, &begin), "vkBeginCommandBuffer");
    uploading_ = true;
    return up;
}

// Ends the frame's command buffer and carries the recording on in the
// window's; the submission that follows is the present's.
void VulkanRenderer::window_commands() {
    record();
    check(vkEndCommandBuffer(cmd_), "vkEndCommandBuffer");
    frame_cmd_ = cmd_;
    cmd_ = slots_[slot_].window;
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    check(vkBeginCommandBuffer(cmd_, &begin), "vkBeginCommandBuffer");
    drawn_.valid = false;
}

void VulkanRenderer::submit(VkSemaphore wait, VkSemaphore signal) {
    if (held_.on) end_pass();
    flush_deferred();  // (end_pass has recorded them already)
    if (!recording_) return;
    if (times_ && slots_[slot_].timed) vkCmdWriteTimestamp2(cmd_, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, times_, slot_ * kTimes + 1);
    check(vkEndCommandBuffer(cmd_), "vkEndCommandBuffer");
    recording_ = false;
    ++submissions_, ++stretch_;
    ++stats_.submissions;
    stats_.ring_peak = std::max(stats_.ring_peak, ring_used_), stats_.slot_vertices_peak = std::max(stats_.slot_vertices_peak, slot_vertices_);
    stats_.staging_peak = std::max(stats_.staging_peak, std::exchange(stats_.staging, 0));
    slot_top_ = std::max(slot_top_, slot_vertices_);
    early_images_ = 0, early_bytes_ = 0;
    // The uploads and the frame in one batch, the window's commands in a
    // second one, so that only they wait for its image.
    VkCommandBufferSubmitInfo cbs[2 + 2 * kStretchesMost]{};
    uint32_t count = 0;
    auto add = [&](VkCommandBuffer c) { cbs[count].sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, cbs[count++].commandBuffer = c; };
    if (std::exchange(uploading_, false)) {
        if (std::exchange(card_copies_, false)) {  // the vertices copied, before the draws read them
            VkMemoryBarrier2 b{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
            b.srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT, b.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
            b.dstStageMask = VK_PIPELINE_STAGE_2_VERTEX_ATTRIBUTE_INPUT_BIT, b.dstAccessMask = VK_ACCESS_2_VERTEX_ATTRIBUTE_READ_BIT;
            VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
            dep.memoryBarrierCount = 1, dep.pMemoryBarriers = &b;
            vkCmdPipelineBarrier2(slots_[slot_].upload, &dep);
        }
        check(vkEndCommandBuffer(slots_[slot_].upload), "vkEndCommandBuffer");
        add(slots_[slot_].upload);
    }
    if (early_recording_) end_early();
    for (uint32_t i = 0; i < slots_[slot_].stretched; ++i) {
        const Slot::Stretch& s = slots_[slot_].stretches[i];
        if (s.early_used) add(s.early);
        add(s.cmd);
    }
    slots_[slot_].stretched = 0;
    if (std::exchange(early_recording_, false)) add(slots_[slot_].early);
    const VkCommandBuffer frame = std::exchange(frame_cmd_, VK_NULL_HANDLE);
    add(frame ? frame : cmd_);
    const uint32_t first = count, batches = frame ? 2 : 1;
    if (frame) add(cmd_);
    VkSubmitInfo2 infos[2] = {{VK_STRUCTURE_TYPE_SUBMIT_INFO_2}, {VK_STRUCTURE_TYPE_SUBMIT_INFO_2}};
    infos[0].commandBufferInfoCount = first;
    infos[0].pCommandBufferInfos = cbs;
    infos[1].commandBufferInfoCount = 1;
    infos[1].pCommandBufferInfos = &cbs[first];
    VkSubmitInfo2& info = infos[batches - 1];
    VkSemaphoreSubmitInfo w{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO}, sg{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
    if (wait) {
        w.semaphore = wait;
        // The acquired image is first touched by a layout change at either of
        // these stages (the present pass's colour output, or a copy): both wait.
        w.stageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT | VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
        info.waitSemaphoreInfoCount = 1;
        info.pWaitSemaphoreInfos = &w;
    }
    if (signal) {
        sg.semaphore = signal;
        sg.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        info.signalSemaphoreInfoCount = 1;
        info.pSignalSemaphoreInfos = &sg;
    }
    queue_submit(batches, infos, fence_);
    // In flight: what it uses is kept with its slot, and the next slot
    // (once its own submission is done) takes the recording.
    Slot& done = slots_[slot_];
    done.pending = true, done.number = submissions_;
    if (wait) done.acquire_waited.push_back(wait);
    forget_texture_sets();
    for (Texture& t : dead_textures_) done.dead.push_back(t);
    dead_textures_.clear();
    done.dead_targets.insert(done.dead_targets.end(), dead_targets_.begin(), dead_targets_.end());
    dead_targets_.clear();
    done.arena_freed.insert(done.arena_freed.end(), arena_freed_.begin(), arena_freed_.end());
    arena_freed_.clear();
    done.released.insert(done.released.end(), released_sets_.begin(), released_sets_.end());
    released_sets_.clear();
    for (auto& st : staging_) done.staging.push_back(st);
    staging_.clear();
    const uint32_t next = (slot_ + 1) % slot_count_;
    const double waited_before = costs_.gpu_wait_ms;
    retire(next);
    held_card_ms_ += costs_.gpu_wait_ms - waited_before;
    if (slots_[next].ring_size < ring_wanted_) make_ring(slots_[next], ring_wanted_);
    use_slot(next);
    segments_ahead();
}

// The cache file is the driver's data as vkGetPipelineCacheData gives it.
// Its header names the vendor, device and driver build (the cache UUID);
// a file from another GPU or driver is left unread, as the driver would
// ignore it anyway, and some drivers don't take foreign data well.
void VulkanRenderer::load_pipeline_cache() {
    std::string data;
    if (!config_.pipeline_cache.empty()) {
        // (In one go: a character at a time, its megabytes took 40 ms and more of every start.)
        cache_file_ = config_.pipeline_cache;
        const auto read_whole = [&] {
            if (!platform::read_file(qilin::native_path(cache_file_), data)) return data.clear();
            const auto bytes = unsealed(data);
            if (!bytes) std::fprintf(stderr, "qilin: the pipeline cache is damaged on the disk: made anew (some stutter at first)\n");
            data.erase(0, bytes ? data.size() - bytes->size() : data.size());
        };
        read_whole();
        VkPhysicalDeviceProperties props{};
        vkGetPhysicalDeviceProperties(gpu_, &props);
        uint32_t header[4] = {};
        const auto read_header = [&] {
            if (data.size() >= 32) std::memcpy(header, data.data(), sizeof header);
        };
        read_header();
        // Another card's: it stays for that one, and this one has a file of its own (a laptop's
        // two, a card chosen in the menu: each change threw the other's away). Another driver's of
        // the same card is written over.
        if (data.size() >= 32 && header[1] == VK_PIPELINE_CACHE_HEADER_VERSION_ONE && (header[2] != props.vendorID || header[3] != props.deviceID)) {
            char card[32];
            std::snprintf(card, sizeof card, "-%04x-%04x", props.vendorID, props.deviceID);
            const size_t dot = cache_file_.find_last_of("./\\");
            cache_file_.insert(dot != std::string::npos && cache_file_[dot] == '.' ? dot : cache_file_.size(), card);
            read_whole();
            std::memset(header, 0, sizeof header);
            read_header();
        }
        const bool ours = data.size() >= 32 && header[0] >= 32 && header[0] <= data.size() && header[1] == VK_PIPELINE_CACHE_HEADER_VERSION_ONE &&
                          header[2] == props.vendorID && header[3] == props.deviceID &&
                          std::memcmp(data.data() + 16, props.pipelineCacheUUID, VK_UUID_SIZE) == 0;
        if (!ours) data.clear();
    }
    VkPipelineCacheCreateInfo info{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
    info.initialDataSize = data.size();
    info.pInitialData = data.empty() ? nullptr : data.data();
    if (vkCreatePipelineCache(device_, &info, nullptr, &pipeline_cache_) == VK_SUCCESS) {
        saver_.read = std::move(data);
        if (vkGetPipelineCacheData(device_, pipeline_cache_, &cache_loaded_, nullptr) != VK_SUCCESS) cache_loaded_ = 0;
        return;
    }
    // The driver refused the file (damaged, say): an empty cache, saved over it.
    info.initialDataSize = 0, info.pInitialData = nullptr;
    if (vkCreatePipelineCache(device_, &info, nullptr, &pipeline_cache_) != VK_SUCCESS) pipeline_cache_ = VK_NULL_HANDLE;
    else ++unsaved_pipelines_;
}

// Replaced whole through a checked, synced temporary (platform/file_store.hpp),
// so a run stopped halfway or a full disk leaves the last whole cache.
void VulkanRenderer::save_pipeline_cache() {
    write_recipes();
    if (saver_.failed.exchange(false)) ++unsaved_pipelines_;
    note_library_cache();
    if (!pipeline_cache_ || !unsaved_pipelines_ || config_.pipeline_cache.empty()) return;
    if (write_pipeline_cache()) unsaved_pipelines_ = 0;
}

bool VulkanRenderer::write_pipeline_cache() {
    size_t size = 0;
    if (vkGetPipelineCacheData(device_, pipeline_cache_, &size, nullptr) != VK_SUCCESS || !size) return false;
    std::vector<char> data(size);
    const VkResult result = vkGetPipelineCacheData(device_, pipeline_cache_, &size, data.data());
    if ((result != VK_SUCCESS && result != VK_INCOMPLETE) || size == 0 || size > data.size()) return false;
    const std::filesystem::path to = qilin::native_path(cache_file_);
    std::error_code ec;
    // As it is in the file already: a pipeline made for a draw counts as
    // unsaved, though the driver mostly has it from the file, so every run
    // wrote (and synced) the same megabytes again.
    const size_t now = std::hash<std::string_view>{}({data.data(), size});
    if (cache_written_ == now && std::filesystem::exists(to, ec)) return true;
    ec.clear();
    std::filesystem::create_directories(to.parent_path(), ec);
    if (ec || !platform::atomic_write(to, sealed({data.data(), size}))) return false;
    cache_written_ = now;
    return true;
}

void VulkanRenderer::start_saver() {
    if (!pipeline_cache_ || config_.pipeline_cache.empty() || saver_.worker.joinable()) return;
    saver_.stop = false;
    const auto know_file = [this] {
        const std::string read = std::exchange(saver_.read, {});
        if (!read.empty()) cache_written_ = std::hash<std::string_view>{}(read);
    };
    try { saver_.worker = std::thread([this, know_file] {
        if (config_.background_thread) config_.background_thread("pipelines' file");  // (megabytes hashed and written)
        know_file();
        std::unique_lock<std::mutex> hold(saver_.lock);
        for (;;) {
            saver_.wake.wait(hold, [&] { return saver_.stop || saver_.wanted || saver_.recipes; });
            if (saver_.stop) return;  // (recipes left: stop_library's, or the caller's save)
            const bool cache = std::exchange(saver_.wanted, false), recipes = std::exchange(saver_.recipes, false);
            hold.unlock();
            if (recipes) write_recipes();
            if (cache && !write_pipeline_cache()) saver_.failed = true;
            hold.lock();
        }
    }); } catch (const std::system_error&) {  // no thread to be had: saved by the thread that draws (flip)
        know_file();
    }
}

// Waits for a save under way; the caller saves what is left itself.
void VulkanRenderer::stop_saver() {
    if (!saver_.worker.joinable()) return;
    {
        std::lock_guard<std::mutex> hold(saver_.lock);
        saver_.stop = true;
        if (saver_.wanted) saver_.failed = true;  // asked for and not begun: the caller's save does it
        saver_.wanted = false;
    }
    saver_.wake.notify_all();
    saver_.worker.join();
}

void VulkanRenderer::present_again() {
    if (!surface_ && !surface_lost_) return;
    end_pass(EndWhy::Show);
    fg_pair_ = false;
    show(color_[front_]);
    keep_short(true);
}

// On Windows a submission is where a card another program has filled says so:
// what it draws with doesn't fit all at once. Nothing of it has run then, and
// it may go through once the frames before are done, or in a moment.
void VulkanRenderer::queue_submit(uint32_t batches, const VkSubmitInfo2* infos, VkFence fence) {
    constexpr int kTries = 60;
    VkResult r = vkQueueSubmit2(queue_, batches, infos, fence);
    for (int k = 0; ran_out(r) && k < kTries; ++k) {
        if (!k) {
            // (It can be so at every frame for as long as another program holds the card's memory.)
            if (const auto now = std::chrono::steady_clock::now(); !submit_refused_ || now - *submit_refused_ >= std::chrono::minutes(1)) {
                submit_refused_ = now;
                std::fprintf(stderr, "qilin: %s has no memory for a frame's work just now: trying again for %d seconds (said once a minute)%s%s\n",
                             device_name_.c_str(), kTries / 20, memory_budget_ ? "; " : "", memory_text().c_str());
            }
            g_short_bytes = std::max<uint64_t>(g_short_bytes.load(), uint64_t(64) << 20), g_short_main = true;
            wait_idle();
            drop_spare_targets();
        } else {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        r = vkQueueSubmit2(queue_, batches, infos, fence);
    }
    check(r, "vkQueueSubmit2");
}

// The image acquire_early took isn't wanted (the swapchain is made again):
// its semaphore will be signalled, and a semaphore must be waited on before
// it's signalled again, so a submission of nothing waits on it.
void VulkanRenderer::drop_early_image() {
    if (early_index_ < 0) return;
    VkSemaphoreSubmitInfo w{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
    w.semaphore = early_signal_;
    w.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    VkSubmitInfo2 info{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
    info.waitSemaphoreInfoCount = 1;
    info.pWaitSemaphoreInfos = &w;
    queue_submit(1, &info, VK_NULL_HANDLE);
    check(vkQueueWaitIdle(queue_), "vkQueueWaitIdle");  // the wait has run: the semaphore is free again (a swapchain made again is rare)
    acquire_free_.push_back(early_signal_);
    early_index_ = -1;
    early_signal_ = VK_NULL_HANDLE;
}

// A present's answer. Its wait on the frame's semaphore has run whatever
// the answer (the specification's rule for out of date and a lost surface
// too), so nothing is left signalled.
void VulkanRenderer::presented(VkResult shown) {
    if (first_left_) {
        first_presents_ += (first_presents_.empty() ? "" : ", ") + present_answer(shown);
        if (!--first_left_) std::fprintf(stderr, "qilin: window: its first presents: %s\n", first_presents_.c_str());
    }
    if (shown == VK_SUCCESS || shown == VK_SUBOPTIMAL_KHR) {
        if (const std::string said = show_watch_.shown(std::chrono::steady_clock::now()); !said.empty()) std::fprintf(stderr, "qilin: window: %s\n", said.c_str());
    } else {
        not_shown("a present was answered " + present_answer(shown));
    }
    if (shown != VK_SUCCESS) swap_why_ = present_answer(shown);
    if (shown == VK_ERROR_SURFACE_LOST_KHR) {
        surface_lost_ = swap_stale_ = true;
    } else if (shown == VK_ERROR_OUT_OF_DATE_KHR) {
        swap_stale_ = true;
    } else if (shown == VK_SUBOPTIMAL_KHR) {
        surface_losses_ = 0;
        suboptimal();
    } else {
        check(shown, "vkQueuePresentKHR");
        surface_losses_ = 0;
        if (!acquired_suboptimal_) suboptimal_remakes_ = 0;
    }
}

void VulkanRenderer::not_shown(const std::string& why) {
    if (const std::string said = show_watch_.missed(std::chrono::steady_clock::now(), why); !said.empty())
        std::fprintf(stderr, "qilin: window: %s\n", said.c_str());
}

void VulkanRenderer::suboptimal() {
    if (suboptimal_remakes_ >= 3) return;  // it stays so: used as it is
    ++suboptimal_remakes_;
    swap_stale_ = true;
}

// The window's surface is gone: the swapchain on it is destroyed and both
// are made again from the window (make_swapchain follows). An image taken
// early is given up first; its acquire succeeded, so its semaphore is still
// signalled and waited on.
// False while the window has none to give: on Android the app going to the
// background takes it away, often before this side has heard of it (SDL
// waits for that with OpenGL only), and gives another on the way back. The
// frames meanwhile aren't shown, and each asks again; ten seconds of asking
// ends the run.
bool VulkanRenderer::recreate_surface() {
    if (surface_) {
        const auto now = std::chrono::steady_clock::now();
        // Seconds since the last try: the window was minimized or the computer
        // slept in between, and that time isn't of trying (a computer put to
        // sleep as its display went stopped the run at the first loss after).
        if (now - surface_made_ > std::chrono::seconds(5)) surface_losses_ = 0;
        if (!surface_losses_++) losing_since_ = now;
        if (surface_losses_ > 5) {
            if (now - losing_since_ > kSurfaceGoneFor) fatal("the window's surface (lost again and again for half a minute)", lost_as_);
            std::this_thread::sleep_for(std::chrono::milliseconds(100));  // (not at once again: the display needs its time)
        }
        if (surface_losses_ <= 5)
            std::fprintf(stderr, "qilin: Vulkan: the window's surface was lost (%s); making it again\n", vk_result_text(lost_as_).c_str());
        if (surface_losses_ == 6) std::fprintf(stderr, "qilin: Vulkan: the window's surface keeps being lost: trying for half a minute\n");
    }
    lost_as_ = VK_ERROR_SURFACE_LOST_KHR;
    drop_early_image();
    check(vkDeviceWaitIdle(device_), "vkDeviceWaitIdle");
    for (VkImageView v : swap_views_) vkDestroyImageView(device_, v, nullptr);
    swap_views_.clear();
    swap_images_.clear();
    if (swapchain_) vkDestroySwapchainKHR(device_, swapchain_, nullptr);
    swapchain_ = VK_NULL_HANDLE;
    swap_extent_ = swap_asked_ = {};
    formats_asked_ = false;  // (the new surface may be another display's)
    if (surface_) vkDestroySurfaceKHR(instance_, surface_, nullptr);
    std::string error;
    surface_ = VkSurfaceKHR(config_.surface.create(instance_, &error));
    // (Asked again after a second's break, the time starts anew: the game
    // stood still in the background.)
    const auto asked = std::chrono::steady_clock::now();
    if (asked - surface_asked_ > std::chrono::seconds(1)) surface_gone_since_ = asked;
    surface_asked_ = asked;
    if (!surface_ && asked - surface_gone_since_ < std::chrono::seconds(10)) return false;
    VkBool32 presents = VK_FALSE;
    if (surface_) vkGetPhysicalDeviceSurfaceSupportKHR(gpu_, queue_family_, surface_, &presents);
    if (!surface_ || !presents) {
        stop_run("Vulkan: the window's surface was lost and can't be made again on " + device_name_ + (error.empty() ? "" : ": ") + error);
    }
    surface_lost_ = false;
    swap_stale_ = true;
    surface_made_ = std::chrono::steady_clock::now();
    return true;
}

VkSemaphore VulkanRenderer::take_acquire_semaphore() {
    if (!acquire_free_.empty()) {
        const VkSemaphore sem = acquire_free_.back();
        acquire_free_.pop_back();
        return sem;
    }
    VkSemaphoreCreateInfo info{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    VkSemaphore sem = VK_NULL_HANDLE;
    check(vkCreateSemaphore(device_, &info, nullptr, &sem), "vkCreateSemaphore");
    return sem;
}

bool VulkanRenderer::acquire_early() {
    if (!surface_ || !swapchain_ || swap_stale_ || surface_lost_ || early_index_ >= 0) return false;
    uint32_t w = 0, h = 0;
    if (config_.surface.size) config_.surface.size(&w, &h);
    if (w != swap_asked_.width || h != swap_asked_.height) return false;  // the next present makes the swapchain again
    uint32_t index = 0;
    const auto t0 = std::chrono::steady_clock::now();
    if (!last_shown(kShownWaitNs)) return false;
    const VkSemaphore sem = take_acquire_semaphore();
    const VkResult got = vkAcquireNextImageKHR(device_, swapchain_, acquire_wait_ns(), sem, VK_NULL_HANDLE, &index);
    acquire_stuck_ = got == VK_TIMEOUT || got == VK_NOT_READY;
    waited(costs_.display_wait_ms, stats_.display_wait_ms, t0);
    if (got == VK_ERROR_OUT_OF_DATE_KHR || got == VK_ERROR_SURFACE_LOST_KHR || got == VK_TIMEOUT || got == VK_NOT_READY) {
        acquire_free_.push_back(sem);  // nothing was acquired: it won't be signalled
        if (got == VK_ERROR_SURFACE_LOST_KHR) surface_lost_ = true;
        if (got == VK_ERROR_OUT_OF_DATE_KHR || got == VK_ERROR_SURFACE_LOST_KHR) swap_stale_ = true;
        return false;  // (no image in time: the present asks again)
    }
    acquired_suboptimal_ = got == VK_SUBOPTIMAL_KHR;
    if (got == VK_SUBOPTIMAL_KHR) suboptimal();
    else check(got, "vkAcquireNextImageKHR");
    early_index_ = index;
    early_signal_ = sem;
    return true;
}

void VulkanRenderer::flip(bool seen) {
    if (pretend_loss()) fatal("QILIN_LOSE_DEVICE", VK_ERROR_DEVICE_LOST);
    if (saver_.failed.exchange(false)) {
        // Again in a minute (or five seconds after the next new pipeline):
        // on a full disk the whole cache was written again without a pause.
        ++unsaved_pipelines_;
        last_pipeline_ = std::chrono::steady_clock::now() + std::chrono::seconds(55);
    }
    note_library_cache();
    if (unsaved_pipelines_ && std::chrono::steady_clock::now() - last_pipeline_ > std::chrono::seconds(5)) {
        if (saver_.worker.joinable()) {  // on the saver's thread
            {
                std::lock_guard<std::mutex> hold(saver_.lock);
                saver_.wanted = true;
            }
            saver_.wake.notify_one();
            unsaved_pipelines_ = 0;
        } else {
            save_pipeline_cache();
        }
    }
    if (scene_.active && !scene_.ended) finish_scene(nullptr);  // the game's side said nothing: no motion known
    end_pass(EndWhy::Present);
    fg_pair_ = false;
    if (std::exchange(fg_due_, false) && surface_ && seen) make_frame_between();
    else fg_missed_ = true;  // (turned off for a while too: its last frame is of then)
    if ((surface_ || surface_lost_) && seen) show(color_[back_]);  // (show makes a lost one again)
    else submit();
    keep_short(seen);
    front_ = back_;
    back_ = (back_ + 1) % uint32_t(color_.size());
    ++frames_;
    start_scene();
    if (readback_ && frames_ - readback_frame_ > kReadbackFrames) drop_readback();
    drop_pass_images();
    try_again();
    stats_.pipeline_worst_ms = std::max(stats_.pipeline_worst_ms, std::exchange(stats_.pipeline_frame_ms, 0.0));
    if (stats_.on) ++stats_.frames, print_stats();
}

// The window images' format, out of what its surface offers: the one there is
// if it's still offered, else 8-bit UNORM as the frame buffers, else any other
// UNORM (a 10-bit or a 16-bit desktop), else what there is. Each goes with the
// colour space it's offered in: the pair is what a swapchain takes.
void VulkanRenderer::choose_format(const std::vector<VkSurfaceFormatKHR>& formats) {
    auto srgb_format = [](VkFormat f) {
        return f == VK_FORMAT_B8G8R8A8_SRGB || f == VK_FORMAT_R8G8B8A8_SRGB || f == VK_FORMAT_A8B8G8R8_SRGB_PACK32;
    };
    for (const VkSurfaceFormatKHR& f : formats)
        if (swap_format_ != VK_FORMAT_UNDEFINED && f.format == swap_format_ && f.colorSpace == swap_space_) return;
    auto rank = [&](const VkSurfaceFormatKHR& f) {  // smallest best
        VkFormatProperties fp{};
        vkGetPhysicalDeviceFormatProperties(gpu_, f.format, &fp);
        if (!(fp.optimalTilingFeatures & (present_pass_ ? VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT : VK_FORMAT_FEATURE_BLIT_DST_BIT))) return 100;
        const int space = f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR ? 0 : 50;  // (HDR and wide ones: the picture's colours would be off)
        switch (f.format) {
            case VK_FORMAT_B8G8R8A8_UNORM: return space;
            case VK_FORMAT_R8G8B8A8_UNORM: return space + 1;
            case VK_FORMAT_A8B8G8R8_UNORM_PACK32: return space + 2;
            case VK_FORMAT_A2R10G10B10_UNORM_PACK32:
            case VK_FORMAT_A2B10G10R10_UNORM_PACK32: return space + 3;
            case VK_FORMAT_R5G6B5_UNORM_PACK16:
            case VK_FORMAT_B5G6R5_UNORM_PACK16: return space + 4;
            default: return space + (srgb_format(f.format) ? 6 : 5);
        }
    };
    const auto best = std::ranges::min_element(formats, {}, rank);
    if (best == formats.end() || rank(*best) == 100) stop_run("Vulkan: the window has no image format the renderer can draw into");
    swap_format_ = best->format, swap_space_ = best->colorSpace;
    if (srgb_format(swap_format_))  // the copy would encode, so the picture is brighter
        std::fprintf(stderr, "qilin: the window has only sRGB formats; colours will be lighter than the console's\n");
}

// The swapchain for a drawable of width × height pixels: images the frame is
// copied into (8-bit UNORM, as the frame buffers, so the copy changes no
// value), and the present mode with the least latency that doesn't tear:
// MAILBOX where there is one, FIFO (always there) otherwise. The game paces
// itself, as on the console (Swap waits for its vblank), so either works.
bool VulkanRenderer::make_swapchain(uint32_t width, uint32_t height) {
    if (surface_lost_ && !recreate_surface()) return false;
    VkSurfaceCapabilitiesKHR caps{};
    if (const VkResult asked = vkGetPhysicalDeviceSurfaceCapabilitiesKHR(gpu_, surface_, &caps); asked == VK_ERROR_SURFACE_LOST_KHR) {
        surface_lost_ = true;  // made again at the next frame; this one isn't shown
        return false;
    } else {
        check(asked, "vkGetPhysicalDeviceSurfaceCapabilitiesKHR");
    }
    VkExtent2D extent = caps.currentExtent;
    if (extent.width == UINT32_MAX) {  // the window takes its size from the swapchain (Wayland)
        extent.width = std::clamp(width, caps.minImageExtent.width, caps.maxImageExtent.width);
        extent.height = std::clamp(height, caps.minImageExtent.height, caps.maxImageExtent.height);
    }
    if (extent.width == 0 || extent.height == 0) {  // minimised
        show_watch_.idle();
        return false;
    }
    // Drawn into (every surface should take that), else copied into.
    present_pass_ = (caps.supportedUsageFlags & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) != 0;
    if (!present_pass_ && !(caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT))
        stop_run("Vulkan: the window's images can't be drawn into on " + device_name_);
    // The screen's own way round, where the picture is to be turned here and not by the system.
    uint32_t turn = 0;
    if (picture_.own_rotation && present_pass_ && (caps.supportedTransforms & caps.currentTransform))
        turn = caps.currentTransform == VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR    ? 1
               : caps.currentTransform == VK_SURFACE_TRANSFORM_ROTATE_180_BIT_KHR ? 2
               : caps.currentTransform == VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR ? 3
                                                                                  : 0;
    if (turn & 1) {  // (by the window's shape: whether the surface's extent is turned already isn't the same on every device)
        const auto [low, high] = std::minmax(extent.width, extent.height);
        extent = width > height ? VkExtent2D{low, high} : VkExtent2D{high, low};
    }

    if (!formats_asked_) {
        uint32_t n = 0;
        VkResult asked = vkGetPhysicalDeviceSurfaceFormatsKHR(gpu_, surface_, &n, nullptr);
        std::vector<VkSurfaceFormatKHR> formats(n);
        if (asked == VK_SUCCESS) asked = vkGetPhysicalDeviceSurfaceFormatsKHR(gpu_, surface_, &n, formats.data());
        if (asked == VK_ERROR_SURFACE_LOST_KHR) {  // lost since its capabilities were asked: not a window without formats
            surface_lost_ = true;
            return false;
        }
        if (asked != VK_INCOMPLETE) check(asked, "vkGetPhysicalDeviceSurfaceFormatsKHR");
        formats.resize(n);
        choose_format(formats);
        formats_asked_ = true;
    }
    uint32_t n = 0;
    vkGetPhysicalDeviceSurfacePresentModesKHR(gpu_, surface_, &n, nullptr);
    std::vector<VkPresentModeKHR> modes(n);
    vkGetPhysicalDeviceSurfacePresentModesKHR(gpu_, surface_, &n, modes.data());
    // Vsync: FIFO, at the display's refresh. Off: MAILBOX (no tearing, the
    // newest frame at each refresh), else IMMEDIATE (may tear), else FIFO.
    auto has = [&](VkPresentModeKHR m) { return std::ranges::find(modes, m) != modes.end(); };
    const bool relaxed = picture_.adaptive_vsync && has(VK_PRESENT_MODE_FIFO_RELAXED_KHR);
    const VkPresentModeKHR mode = picture_.vsync                       ? (relaxed ? VK_PRESENT_MODE_FIFO_RELAXED_KHR : VK_PRESENT_MODE_FIFO_KHR)
                                  : has(VK_PRESENT_MODE_MAILBOX_KHR)   ? VK_PRESENT_MODE_MAILBOX_KHR
                                  : has(VK_PRESENT_MODE_IMMEDIATE_KHR) ? VK_PRESENT_MODE_IMMEDIATE_KHR
                                                                       : VK_PRESENT_MODE_FIFO_KHR;
    // One more image than the least the surface takes lets the CPU run a
    // frame ahead of the display. With vsync and low latency, the least
    // (two at least): acquiring an image then waits for the display, so at
    // most one finished frame waits to be shown, and the game reads its
    // input just after a refresh. MAILBOX keeps the extra one, to have an
    // image to replace.
    uint32_t count = caps.minImageCount + 1;
    const bool in_turn = mode == VK_PRESENT_MODE_FIFO_KHR || mode == VK_PRESENT_MODE_FIFO_RELAXED_KHR;
    if (in_turn && picture_.low_latency) count = std::max(caps.minImageCount, 2u);
    if (caps.maxImageCount && count > caps.maxImageCount) count = caps.maxImageCount;

    drop_early_image();
    check(vkDeviceWaitIdle(device_), "vkDeviceWaitIdle");  // the old swapchain's images may still be presenting
    VkSwapchainCreateInfoKHR info{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    info.surface = surface_;
    info.minImageCount = count;
    info.imageFormat = swap_format_;
    info.imageColorSpace = swap_space_;
    info.imageExtent = extent;
    info.imageArrayLayers = 1;
    // (Only what is done with them: a use more can cost their compression.)
    info.imageUsage = present_pass_ ? VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT : VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    info.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    info.preTransform = !turn && (caps.supportedTransforms & VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR) ? VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR
                                                                                                    : caps.currentTransform;
    info.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    for (const VkCompositeAlphaFlagBitsKHR a : {VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR, VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR,
                                                VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR, VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR})
        if (caps.supportedCompositeAlpha & a) {
            info.compositeAlpha = a;
            break;
        }
    FullScreenExclusiveInfo borderless{kFullScreenExclusiveInfo, nullptr, kFullScreenDisallowed};
    if (exclusive_ext_ && !picture_.exclusive) info.pNext = &borderless;
    info.presentMode = mode;
    info.clipped = VK_TRUE;
    info.oldSwapchain = swapchain_;
    VkSwapchainKHR made = VK_NULL_HANDLE;
    // INITIALIZATION_FAILED: what drivers say when the window changed between
    // its capabilities and here; NATIVE_WINDOW_IN_USE: the old surface's hold
    // on the window not let go yet. Both are over once the surface is made
    // again (for as long as a lost one is tried). Out of memory: the old
    // swapchain's images are given back first that way.
    if (const VkResult created = vkCreateSwapchainKHR(device_, &info, nullptr, &made);
        created == VK_ERROR_SURFACE_LOST_KHR || created == VK_ERROR_INITIALIZATION_FAILED || created == VK_ERROR_NATIVE_WINDOW_IN_USE_KHR || ran_out(created)) {
        surface_lost_ = true, lost_as_ = created;  // (the old swapchain is retired either way: recreate_surface destroys it)
        return false;
    } else {
        check(created, "vkCreateSwapchainKHR");
    }
    if (swapchain_ && extent.width == swap_extent_.width && extent.height == swap_extent_.height)
        if (const std::string again = show_watch_.made_again(std::chrono::steady_clock::now(), swap_why_); !again.empty())
            std::fprintf(stderr, "qilin: window: %s\n", again.c_str());
    if (swapchain_) vkDestroySwapchainKHR(device_, swapchain_, nullptr);
    swapchain_ = made;
    swap_extent_ = extent;
    swap_turn_ = turn;
    acquire_stuck_ = false;
    swap_asked_ = {width, height};
    swap_stale_ = false;

    vkGetSwapchainImagesKHR(device_, swapchain_, &n, nullptr);
    swap_images_.resize(n);
    vkGetSwapchainImagesKHR(device_, swapchain_, &n, swap_images_.data());
    for (uint32_t i = 0; i < n; ++i) name(VK_OBJECT_TYPE_IMAGE, swap_images_[i], "window image " + std::to_string(i));
    present_id_ = 0, present_misses_ = 0;
    present_paced_ = present_ids_ = present_wait_ext_ && in_turn && picture_.low_latency && n > 2;
    // What the window has, when that changes (not at each step of a resize).
    {
        const char* how = mode == VK_PRESENT_MODE_FIFO_KHR           ? "vsync"
                          : mode == VK_PRESENT_MODE_FIFO_RELAXED_KHR ? "adaptive vsync"
                          : mode == VK_PRESENT_MODE_MAILBOX_KHR      ? "no vsync, the newest frame at each refresh"
                                                                     : "no vsync, may tear";
        std::string said = std::string(how) + ", " + std::to_string(n) + " images of format " + std::to_string(int(swap_format_));
        if (present_paced_) said += ", one frame waiting at most";
        if (!picture_.vsync && in_turn) said += " (vsync is off in the settings, but the display offers nothing else)";
        if (picture_.vsync && picture_.adaptive_vsync && !relaxed) said += " (adaptive vsync isn't offered by the display)";
        if (turn) said += ", turned " + std::to_string(turn * 90) + " degrees here";
        if (!present_pass_) said += "; its images can only be copied into: no gamma ramp, menu, CRT look or colour settings";
        // For a report of a window that shows nothing: what its images are made with.
        char more[160];
        std::snprintf(more, sizeof more, "; colour space %d, alpha %#x of %#x, uses %#x, at least %u images%s", int(swap_space_), unsigned(info.compositeAlpha),
                      unsigned(caps.supportedCompositeAlpha), unsigned(info.imageUsage), caps.minImageCount,
                      info.pNext ? ", borderless for certain" : exclusive_ext_ ? ", exclusive if the driver likes" : "");
        said += more;
        if (width != extent.width || height != extent.height) said += turn & 1 ? "" : ", not the window's own size";
        if (said != swap_said_) {
            std::fprintf(stderr, "qilin: window: %ux%u, %s\n", extent.width, extent.height, said.c_str());
            swap_said_ = said;
            first_left_ = 3, first_presents_.clear();
        }
    }
    for (VkImageView v : swap_views_) vkDestroyImageView(device_, v, nullptr);
    swap_views_.clear();
    if (present_pass_)
        for (VkImage im : swap_images_) {
            VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
            vi.image = im;
            vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
            vi.format = swap_format_;
            vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            VkImageView v = VK_NULL_HANDLE;
            check(vkCreateImageView(device_, &vi, nullptr, &v), "vkCreateImageView");
            swap_views_.push_back(v);
        }
    const VkSemaphoreCreateInfo sem{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    for (Slot& sl : slots_)
        if (!sl.acquired) check(vkCreateSemaphore(device_, &sem, nullptr, &sl.acquired), "vkCreateSemaphore");
    acquired_ = slots_[slot_].acquired;
    while (rendered_.size() < n) {
        VkSemaphore s = VK_NULL_HANDLE;
        check(vkCreateSemaphore(device_, &sem, nullptr, &s), "vkCreateSemaphore");
        rendered_.push_back(s);
    }
    return true;
}

void VulkanRenderer::fit(uint64_t sw, uint64_t sh, int32_t* dx, int32_t* dy, uint64_t* dw, uint64_t* dh) const {
    // The frame's shape on screen: its aspect (4:3, or 16:9 for a widescreen
    // game), to the nearest pixel. (As thousandths, 16:9 was 1.778: a line
    // was missing on every 16:9 screen, and on 2560x1440 the 1439 left had
    // room for only twice the frame's 480 lines, not three times.)
    const uint64_t fh = config_.height;
    const double aspect = double(std::clamp(picture_.aspect, 0.5f, 4.0f));
    uint64_t w = sw, h = sh;
    if (picture_.scaling != Picture::Scaling::Stretch) {
        const uint64_t whole = std::max<uint64_t>(1, uint64_t(std::llround(double(sh) * aspect)));
        if (whole <= sw) w = whole;  // wider than the picture: bars at the sides
        else h = std::clamp<uint64_t>(uint64_t(std::llround(double(sw) / aspect)), 1, sh);
        if (picture_.scaling == Picture::Scaling::Integer && h >= fh) {  // whole multiples of the frame's lines
            h = fh * (h / fh);
            w = std::min<uint64_t>(sw, std::max<uint64_t>(1, uint64_t(std::llround(double(h) * aspect))));
        }
    }
    *dx = int32_t((sw - w) / 2), *dy = int32_t((sh - h) / 2), *dw = w, *dh = h;
}

// The frame, scaled to fit the window with its shape kept (black bars on the
// sides or above and below), filtered linearly, then presented.
void VulkanRenderer::show(Target& frame) {
    uint32_t w = 0, h = 0;
    if (config_.surface.size) config_.surface.size(&w, &h);
    if (w == 0 || h == 0) return show_watch_.idle(), submit();  // minimised: nothing to show
    const bool resized = w != swap_asked_.width || h != swap_asked_.height;
    if (resized) suboptimal_remakes_ = 0;  // a new size: a new count
    if (!swapchain_ || swap_stale_ || surface_lost_ || resized)
        if (!make_swapchain(w, h)) {
            if (surface_lost_) not_shown("its surface was lost (" + present_answer(lost_as_) + ")");
            return submit();
        }
    uint32_t index = 0;
    if (early_index_ >= 0) {  // taken already (acquire_early)
        index = uint32_t(early_index_);
        present_wait_ = early_signal_;
        early_index_ = -1;
        early_signal_ = VK_NULL_HANDLE;
    } else {
        // A bounded wait: a compositor that hands no image back (a window
        // covered or on another desktop, on some) costs this frame's
        // picture, not the game. Nothing was acquired in each of these
        // cases, so the semaphore won't be signalled and goes back.
        const VkSemaphore sem = take_acquire_semaphore();
        // An image is there at once, as a rule. With none (vsync, every one
        // waiting its turn on the display) the frame so far goes to the GPU
        // before the wait: it sat here unsubmitted, the GPU idle, and was
        // begun only when the display handed an image back.
        // (Likewise where it's the last frame's turn that is waited for.)
        const auto t0 = std::chrono::steady_clock::now();
        if (!last_shown(0)) {
            submit();
            last_shown(kShownWaitNs);
        }
        VkResult got = vkAcquireNextImageKHR(device_, swapchain_, 0, sem, VK_NULL_HANDLE, &index);
        if (got == VK_NOT_READY || got == VK_TIMEOUT) {
            submit();
            got = vkAcquireNextImageKHR(device_, swapchain_, acquire_wait_ns(), sem, VK_NULL_HANDLE, &index);
        }
        acquire_stuck_ = got == VK_TIMEOUT || got == VK_NOT_READY;
        waited(costs_.display_wait_ms, stats_.display_wait_ms, t0);
        if (got == VK_ERROR_OUT_OF_DATE_KHR || got == VK_ERROR_SURFACE_LOST_KHR || got == VK_TIMEOUT || got == VK_NOT_READY) {
            acquire_free_.push_back(sem);
            if (got == VK_ERROR_SURFACE_LOST_KHR) surface_lost_ = true;
            if (got == VK_ERROR_OUT_OF_DATE_KHR || got == VK_ERROR_SURFACE_LOST_KHR) swap_stale_ = true;
            swap_why_ = present_answer(got);
            not_shown("asked for an image, the display answered " + swap_why_);
#if defined(_WIN32)
            // (Elsewhere a window on another workspace gets none for as long as it's there.)
            if (acquire_stuck_ && show_watch_.remake(std::chrono::steady_clock::now())) swap_stale_ = true;
#endif
            return submit();
        }
        acquired_suboptimal_ = got == VK_SUBOPTIMAL_KHR;
        if (got == VK_SUBOPTIMAL_KHR) suboptimal();
        else check(got, "vkAcquireNextImageKHR");
        present_wait_ = sem;
        // (The second of two always waits for the first, made between: no time to spare in that.)
        if (held_display_ms_ < 0) held_display_ms_ = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    }

    int32_t dx = 0, dy = 0;
    uint64_t dw0 = 0, dh0 = 0;
    // (As the player sees the window; record_present turns it.)
    if (swap_turn_ & 1) fit(swap_extent_.height, swap_extent_.width, &dx, &dy, &dw0, &dh0);
    else fit(swap_extent_.width, swap_extent_.height, &dx, &dy, &dw0, &dh0);
    if (present_pass_) return present_through_pass(frame, index, dx, dy, dw0, dh0);

    // Without a pass (images that can only be copied into): a scaled copy, no gamma ramp.
    record();
    transition(frame, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    window_commands();
    const VkImage image = swap_images_[index];
    auto barrier = [&](VkImageLayout from, VkImageLayout to, VkPipelineStageFlags2 src, VkAccessFlags2 src_access,
                       VkPipelineStageFlags2 dst, VkAccessFlags2 dst_access) {
        VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
        b.srcStageMask = src;
        b.srcAccessMask = src_access;
        b.dstStageMask = dst;
        b.dstAccessMask = dst_access;
        b.oldLayout = from;
        b.newLayout = to;
        b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = image;
        b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        dep.imageMemoryBarrierCount = 1;
        dep.pImageMemoryBarriers = &b;
        vkCmdPipelineBarrier2(cmd_, &dep);
    };
    // From UNDEFINED: the whole image is written, so what it held doesn't matter.
    barrier(VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, 0,
            VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
    const VkClearColorValue black{};
    const VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdClearColorImage(cmd_, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &black, 1, &range);
    barrier(VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT,
            VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);

    const uint64_t fw = frame.width, fh = frame.height, dw = dw0, dh = dh0;
    VkImageBlit blit{};
    blit.srcSubresource = blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    blit.srcOffsets[1] = {int32_t(fw), int32_t(fh), 1};
    blit.dstOffsets[0] = {dx, dy, 0};
    blit.dstOffsets[1] = {dx + int32_t(dw), dy + int32_t(dh), 1};
    vkCmdBlitImage(cmd_, frame.image, frame.layout, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit,
                   picture_.smooth ? VK_FILTER_LINEAR : VK_FILTER_NEAREST);
    barrier(VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT,
            VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, 0);  // before the semaphore present waits on
    submit(present_wait_, rendered_[index]);
    queue_present(index);
}

void VulkanRenderer::queue_present(uint32_t index) {
    VkPresentInfoKHR info{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
    info.waitSemaphoreCount = 1;
    info.pWaitSemaphores = &rendered_[index];
    info.swapchainCount = 1;
    info.pSwapchains = &swapchain_;
    info.pImageIndices = &index;
    const uint64_t id = present_id_ + 1;
    VkPresentIdKHR ids{VK_STRUCTURE_TYPE_PRESENT_ID_KHR};
    ids.swapchainCount = 1;
    ids.pPresentIds = &id;
    if (present_ids_) info.pNext = &ids;
    const VkResult shown = vkQueuePresentKHR(queue_, &info);
    if (shown == VK_SUCCESS || shown == VK_SUBOPTIMAL_KHR) present_id_ = id;
    // Unpaced since a time it wasn't shown (last_shown): looked at now and
    // then, without waiting, and paced again once its frames are.
    if (present_ids_ && !present_paced_ && present_id_ % 32 == 0 && present_id_ > 8 &&
        vkWaitForPresentKHR(device_, swapchain_, present_id_ - 8, 0) == VK_SUCCESS)
        present_paced_ = true, present_misses_ = 0;
    presented(shown);
}

void VulkanRenderer::keep_short(bool shown) {
    const uint64_t before = std::exchange(frame_end_, submissions_);
    const double display = std::max(std::exchange(held_display_ms_, -1), 0.0);
    double card = std::exchange(held_card_ms_, 0);
    if (!picture_.shortest || !shown) {
        keeps_short_ = false;
        short_queue_ = {};
        return;
    }
    // Every submission of the frame before done (as a rule one, or none that
    // isn't): only looked at here, and given back in its turn (retire).
    if (short_queue_.on()) {
        const auto t0 = std::chrono::steady_clock::now();
        std::array<VkFence, kSlots> left{};
        uint32_t n = 0;
        for (const Slot& sl : slots_)
            if (sl.pending && sl.number <= before) left[n++] = sl.fence;
        if (n) {
            const VkResult got = vkWaitForFences(device_, n, left.data(), VK_TRUE, kFrameBeforeWaitNs);
            if (got != VK_TIMEOUT) check(got, "vkWaitForFences");
            const double was = costs_.gpu_wait_ms;
            waited(costs_.gpu_wait_ms, stats_.gpu_wait_ms, t0);
            card += costs_.gpu_wait_ms - was;
        }
        ++stats_.kept_short;
    }
    // Without vsync the display holds nothing back: a wait for an image is one for the card.
    const bool in_turn = picture_.vsync;
    keeps_short_ = short_queue_.frame(in_turn ? display : 0, in_turn ? card : std::max(card, display));
}

bool VulkanRenderer::last_shown(uint64_t timeout_ns) {
    // (With a frame generated between two, both are queued at once, a
    // refresh each: the one before the last is waited for. Only then: with
    // none made, as on the pages, in the menu, after a cut or where the GPU
    // can't, two frames of the game's waited, a refresh more delay.)
    const uint64_t behind = fg_pair_ ? 1 : 0;
    if (!present_paced_ || present_id_ <= behind) return true;
    const VkResult got = vkWaitForPresentKHR(device_, swapchain_, present_id_ - behind, timeout_ns);
    if (got == VK_ERROR_DEVICE_LOST) check(got, "vkWaitForPresentKHR");
    if (got != VK_TIMEOUT) {  // shown, or the swapchain is out of date (the acquire says so)
        present_misses_ = 0;
        return true;
    }
    // A window that isn't shown (covered, on another desktop) may never
    // answer: after three waits that ran out this swapchain goes unpaced,
    // until its frames are shown again (queue_present).
    if (timeout_ns && ++present_misses_ >= 3) present_paced_ = false;
    return false;
}

// ---- Presenting through the gamma ramp
namespace {
// A triangle over the destination rectangle: position xy, texture coordinate zw.
// The CRT's settings come in as a second attribute, the same at each
// vertex: (0, 1, scanlines, mask).
std::vector<uint32_t> present_vs() {
    spv::Builder b{spv::Stage::Vertex};
    const spv::Id f = b.t_float(), v4 = b.t_vec(4);
    const spv::Id in = b.input(v4, 0), params_in = b.input(v4, 1);
    // The colour matrix's rows (colour_rows), the same at each vertex.
    const spv::Id rows_in[3] = {b.input(v4, 2), b.input(v4, 3), b.input(v4, 4)};
    const spv::Id v = b.load(v4, in);
    const spv::Id pos = b.builtin_var(spv::Storage::Output, v4, spv::builtin::Position);
    b.store(pos, b.vec4(b.extract(f, v, 0), b.extract(f, v, 1), b.c_float(0), b.c_float(1)));
    const spv::Id out = b.output(v4, 0), params_out = b.output(v4, 1);
    b.store(out, b.vec4(b.extract(f, v, 2), b.extract(f, v, 3), b.c_float(0), b.c_float(0)));
    b.store(params_out, b.load(v4, params_in));
    std::vector<spv::Id> io{in, params_in, pos, out, params_out};
    for (uint32_t i = 0; i < 3; ++i) {
        const spv::Id row_out = b.output(v4, 2 + i);
        b.store(row_out, b.load(v4, rows_in[i]));
        io.push_back(rows_in[i]), io.push_back(row_out);
    }
    return b.finish(io);
}

// The picture's saturation and colour aid as one 3x3 matrix on its colours
// (rows of vec4s, the last component unused). The aid: what a dichromat
// doesn't see of a colour (it less its simulation, Machado, Oliveira and
// Fernandes 2009 at full severity) is added to the channels that eye does
// tell apart. Greys stay grey through both.
std::array<float, 12> colour_rows(const Picture& p) {
    using M = std::array<std::array<float, 3>, 3>;
    constexpr M one{{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}};
    auto times = [](const M& a, const M& b) {
        M out{};
        for (size_t i = 0; i < 3; ++i)
            for (size_t j = 0; j < 3; ++j)
                for (size_t k = 0; k < 3; ++k) out[i][j] += a[i][k] * b[k][j];
        return out;
    };
    M m = one;
    const float s = std::isfinite(p.saturation) ? std::clamp(p.saturation, 0.0f, 4.0f) : 1.0f;
    constexpr float luma[3] = {0.299f, 0.587f, 0.114f};
    for (size_t i = 0; i < 3; ++i)
        for (size_t j = 0; j < 3; ++j) m[i][j] = one[i][j] * s + luma[j] * (1 - s);
    if (p.colour_aid != Picture::ColourAid::Off) {
        constexpr M seen[3] = {{{{0.152286f, 1.052583f, -0.204868f}, {0.114503f, 0.786281f, 0.099216f}, {-0.003882f, -0.048116f, 1.051998f}}},
                               {{{0.367322f, 0.860646f, -0.227968f}, {0.280085f, 0.672501f, 0.047413f}, {-0.011820f, 0.042940f, 0.968881f}}},
                               {{{1.255528f, -0.076749f, -0.178779f}, {-0.078411f, 0.930809f, 0.147602f}, {0.004733f, 0.691367f, 0.303900f}}}};
        constexpr M red_green{{{0, 0, 0}, {0.7f, 1, 0}, {0.7f, 0, 1}}}, blue_yellow{{{1, 0, 0.7f}, {0, 1, 0.7f}, {0, 0, 0}}};
        M lost = one;
        const M& sees = seen[size_t(p.colour_aid) - 1];
        for (size_t i = 0; i < 3; ++i)
            for (size_t j = 0; j < 3; ++j) lost[i][j] -= sees[i][j];
        M aid = times(p.colour_aid == Picture::ColourAid::Tritanopia ? blue_yellow : red_green, lost);
        for (size_t i = 0; i < 3; ++i) aid[i][i] += 1;
        m = times(aid, m);
    }
    std::array<float, 12> rows{};
    for (size_t i = 0; i < 3; ++i)
        for (size_t j = 0; j < 3; ++j) rows[i * 4 + j] = m[i][j];
    return rows;
}
// The frame, filtered, then each channel through its table (texel i at (i + 0.5) / 256).
// The frame (width × height) scaled into the window: sharp bilinear. Each
// window pixel samples the frame at its own position, moved towards the
// nearest texel centre so that whole texels come out as solid blocks and
// only the window pixels across a texel edge blend the two (by how much of
// the pixel each covers); at whole-number scales that is nearest-neighbour,
// at others no texel is wider than its neighbours by a pixel, and nothing
// is blurred. Then each channel through the gamma ramp.
// width × height: the frame image's size (sharp scaling snaps to its
// texels); lines: the game's frame lines (the CRT's scanlines).
// Made for the picture's settings: smooth (the frame sampled at the
// window pixel's own position, bilinear, as FSR's output, already the
// shown size, is) or sharp; the CRT's code only with the CRT look. Each
// window pixel then runs only what it shows: a sharp, plain picture is
// half the generic shader's instructions (63 of 129), a smooth one a fifth.
// taps_x, taps_y: how many places across and down a window pixel the frame
// is sampled at, averaged, where it is shown smaller than it's drawn (one
// bilinear sample then misses texels: thin lines came and went as things
// moved); 1 along an axis where it isn't. colours: the colour matrix (the
// vertices' last three attributes) before the ramp.
std::vector<uint32_t> present_fs(uint32_t width, uint32_t height, uint32_t lines, const PresentShape& shape) {
    const bool smooth = shape.smooth, crt = shape.crt;
    namespace op = spv::op;
    // How the frame's x and y change from one window pixel to the next: along
    // the window's x and y, or the other way about where it is drawn sideways.
    const uint16_t along_x = shape.sideways ? op::DPdy : op::DPdx, along_y = shape.sideways ? op::DPdx : op::DPdy;
    namespace glsl = spv::glsl;
    spv::Builder b{spv::Stage::Fragment};
    const spv::Id f = b.t_float(), v2 = b.t_vec(2), v4 = b.t_vec(4), s2 = b.t_sampler2d();
    const spv::Id in = b.input(v4, 0);
    std::vector<spv::Id> io{in};
    const spv::Id uv = b.load(v4, in);
    const spv::Id frame = b.load(s2, b.sampler(s2, 0, 0)), ramp = b.load(s2, b.sampler(s2, 0, 1));
    auto axis = [&](uint32_t k, float size, uint16_t deriv) {
        const spv::Id texel = b.op(op::FMul, f, {b.extract(f, uv, k), b.c_float(size)});
        // Window pixels per texel along this axis, at least 1.
        const spv::Id per_pixel = b.ext(glsl::FAbs, f, {b.op(deriv, f, {texel})});
        const spv::Id scale = b.ext(glsl::FMax, f, {b.op(op::FDiv, f, {b.c_float(1), b.ext(glsl::FMax, f, {per_pixel, b.c_float(1e-6f)})}), b.c_float(1)});
        const spv::Id base = b.ext(glsl::Floor, f, {texel});
        const spv::Id centre = b.op(op::FSub, f, {b.op(op::FSub, f, {texel, base}), b.c_float(0.5f)});
        const spv::Id range = b.op(op::FSub, f, {b.c_float(0.5f), b.op(op::FDiv, f, {b.c_float(0.5f), scale})});
        const spv::Id held = b.ext(glsl::FClamp, f, {centre, b.op(op::FNegate, f, {range}), range});
        const spv::Id moved = b.op(op::FAdd, f, {b.op(op::FMul, f, {b.op(op::FSub, f, {centre, held}), scale}), b.c_float(0.5f)});
        return b.op(op::FDiv, f, {b.op(op::FAdd, f, {base, moved}), b.c_float(size)});
    };
    spv::Id c = 0;
    if (shape.taps_x * shape.taps_y <= 1) {
        const spv::Id at = smooth ? b.shuffle(v2, uv, uv, {0, 1})
                                  : b.op(op::CompositeConstruct, v2, {axis(0, float(width), along_x), axis(1, float(height), along_y)});
        c = b.op(op::ImageSampleImplicitLod, v4, {frame, at});
    } else {
        // Along each axis, the places: evenly over the window pixel where
        // the frame is shrunk, else the one above.
        auto places = [&](uint32_t k, uint32_t taps, float size, uint16_t deriv) {
            std::vector<spv::Id> out;
            const spv::Id middle = b.extract(f, uv, k);
            if (taps <= 1) return out.push_back(smooth ? middle : axis(k, size, deriv)), out;
            const spv::Id across = b.op(deriv, f, {middle});
            for (uint32_t i = 0; i < taps; ++i)
                out.push_back(b.op(op::FAdd, f, {middle, b.op(op::FMul, f, {across, b.c_float((float(i) + 0.5f) / float(taps) - 0.5f)})}));
            return out;
        };
        const auto xs = places(0, shape.taps_x, float(width), along_x), ys = places(1, shape.taps_y, float(height), along_y);
        for (const spv::Id y : ys)
            for (const spv::Id x : xs) {
                const spv::Id one = b.op(op::ImageSampleImplicitLod, v4, {frame, b.op(op::CompositeConstruct, v2, {x, y})});
                c = c ? b.op(op::FAdd, v4, {c, one}) : one;
            }
        c = b.op(op::FMul, v4, {c, b.splat(b.c_float(1.0f / float(xs.size() * ys.size())))});
    }
    // A CRT: each of the frame's lines lit across its middle and dark at its
    // edges (by `scanlines`), and the window's columns through red, green and
    // blue phosphor stripes in turn (by `mask`), brightened back to the
    // frame's average level. Its settings come in as the vertices' second
    // attribute (crt, the mix towards it, is 1).
    if (crt) {
        const spv::Id frag_coord = b.builtin_var(spv::Storage::Input, v4, spv::builtin::FragCoord);
        const spv::Id params_in = b.input(v4, 1);
        b.decorate(params_in, spv::deco::Flat);
        io.push_back(frag_coord), io.push_back(params_in);
        const spv::Id params = b.load(v4, params_in);
        const spv::Id mix = b.extract(f, params, 1), scanlines = b.extract(f, params, 2), mask = b.extract(f, params, 3);
        const spv::Id line = b.op(op::FSub, f, {b.ext(glsl::Fract, f, {b.op(op::FMul, f, {b.extract(f, uv, 1), b.c_float(float(lines))})}), b.c_float(0.5f)});
        const spv::Id d2 = b.op(op::FMul, f, {b.c_float(4), b.op(op::FMul, f, {line, line})});
        const spv::Id scan = b.op(op::FSub, f, {b.c_float(1), b.op(op::FMul, f, {scanlines, d2})});
        const spv::Id coord = b.load(v4, frag_coord);
        const spv::Id column = b.op(op::FSub, f, {b.extract(f, coord, shape.sideways ? 1 : 0), b.c_float(0.5f)});
        const spv::Id third = b.op(op::FMul, f, {column, b.c_float(1.0f / 3.0f)});
        const spv::Id phase = b.op(op::FMul, f, {b.ext(glsl::Fract, f, {third}), b.c_float(3)});  // 0, 1, 2
        auto stripe = [&](float k) {  // 1 on its own column, 1 − mask on the others
            const spv::Id on = b.ext(glsl::FClamp, f, {b.op(op::FSub, f, {b.c_float(1), b.ext(glsl::FAbs, f, {b.op(op::FSub, f, {phase, b.c_float(k)})})}), b.c_float(0), b.c_float(1)});
            return b.op(op::FAdd, f, {b.op(op::FSub, f, {b.c_float(1), mask}), b.op(op::FMul, f, {mask, on})});
        };
        const spv::Id level = b.op(op::FMul, f, {b.op(op::FSub, f, {b.c_float(1), b.op(op::FDiv, f, {scanlines, b.c_float(3)})}),
                                                 b.op(op::FSub, f, {b.c_float(1), b.op(op::FMul, f, {mask, b.c_float(2.0f / 3.0f)})})});
        const spv::Id gain = b.op(op::FDiv, f, {scan, b.ext(glsl::FMax, f, {level, b.c_float(0.05f)})});
        const spv::Id tv = b.vec4(b.op(op::FMul, f, {b.extract(f, c, 0), b.op(op::FMul, f, {gain, stripe(0)})}),
                                  b.op(op::FMul, f, {b.extract(f, c, 1), b.op(op::FMul, f, {gain, stripe(1)})}),
                                  b.op(op::FMul, f, {b.extract(f, c, 2), b.op(op::FMul, f, {gain, stripe(2)})}), b.extract(f, c, 3));
        c = b.ext(glsl::FClamp, v4, {b.ext(glsl::FMix, v4, {c, tv, b.splat(mix)}), b.splat(b.c_float(0)), b.splat(b.c_float(1))});
    }
    if (shape.colours) {
        spv::Id out[3];
        for (uint32_t i = 0; i < 3; ++i) {
            const spv::Id row_in = b.input(v4, 2 + i);
            if (!shape.fading) b.decorate(row_in, spv::deco::Flat);
            io.push_back(row_in);
            const spv::Id row = b.load(v4, row_in);
            auto part = [&](uint32_t k) { return b.op(op::FMul, f, {b.extract(f, row, k), b.extract(f, c, k)}); };
            out[i] = b.ext(glsl::FClamp, f, {b.op(op::FAdd, f, {b.op(op::FAdd, f, {part(0), part(1)}), part(2)}), b.c_float(0), b.c_float(1)});
        }
        c = b.vec4(out[0], out[1], out[2], b.c_float(1));
    }
    // (Without the CRT, c is the frame's texel, in 0..1 as its UNORM format
    // holds it: the clamp the CRT's sum needs has nothing to do.)
    auto through = [&](uint32_t k) {
        const spv::Id x = b.op(op::FAdd, f, {b.op(op::FMul, f, {b.extract(f, c, k), b.c_float(255.0f / 256.0f)}), b.c_float(0.5f / 256.0f)});
        const spv::Id pos = b.op(op::CompositeConstruct, v2, {x, b.c_float(0.5f)});
        return b.extract(f, b.op(op::ImageSampleImplicitLod, v4, {ramp, pos}), k);
    };
    spv::Id last[3] = {through(0), through(1), through(2)};
    if (shape.fading) {
        // Soft dark colours over half a screen show the steps between their
        // levels: half a level up or down by the pixel's place hides them
        // (interleaved gradient noise, Jimenez).
        const spv::Id frag_coord = b.builtin_var(spv::Storage::Input, v4, spv::builtin::FragCoord);
        io.push_back(frag_coord);
        const spv::Id coord = b.load(v4, frag_coord);
        const spv::Id along = b.op(op::FAdd, f, {b.op(op::FMul, f, {b.extract(f, coord, 0), b.c_float(0.06711056f)}),
                                                 b.op(op::FMul, f, {b.extract(f, coord, 1), b.c_float(0.00583715f)})});
        const spv::Id noise = b.ext(glsl::Fract, f, {b.op(op::FMul, f, {b.c_float(52.9829189f), b.ext(glsl::Fract, f, {along})})});
        const spv::Id step = b.op(op::FMul, f, {b.op(op::FSub, f, {noise, b.c_float(0.5f)}), b.c_float(1.0f / 255.0f)});
        for (spv::Id& level : last) level = b.op(op::FAdd, f, {level, step});
    }
    const spv::Id out = b.output(v4, 0);
    io.push_back(out);
    b.store(out, b.vec4(last[0], last[1], last[2], b.c_float(1)));
    return b.finish(io);
}
}  // namespace

void VulkanRenderer::set_gamma_ramp(const uint8_t ramp[3][256]) {
    if (gamma_set_ && std::memcmp(gamma_, ramp, sizeof gamma_) == 0) return;
    if (stats_.on) {
        bool identity = true;
        for (int k = 0; k < 3; ++k)
            for (int i = 0; i < 256; ++i) identity = identity && ramp[k][i] == i;
        ++stats_.gamma_sets, stats_.gamma_identity += identity;
    }
    std::memcpy(gamma_, ramp, sizeof gamma_);
    gamma_set_ = true;
    make_ramp();
}

void VulkanRenderer::make_ramp() {
    // Each level the game's ramp gives, through the player's settings: the
    // same byte where they are all 1.
    uint8_t levels[256];
    const auto held = [](float v, float least, float most) { return std::isfinite(v) ? std::clamp(v, least, most) : 1.0f; };
    const float gain = held(picture_.brightness, 0.0f, 4.0f), contrast = held(picture_.contrast, 0.0f, 4.0f), power = 1.0f / held(picture_.gamma, 0.1f, 10.0f);
    for (uint32_t i = 0; i < 256; ++i) {
        const float lit = std::clamp((float(i) / 255.0f - 0.5f) * contrast + 0.5f, 0.0f, 1.0f) * gain;
        levels[i] = uint8_t(std::lround(std::pow(std::clamp(lit, 0.0f, 1.0f), power) * 255.0f));
    }
    if (gamma_texture_) destroy_texture(gamma_texture_);
    TextureData t;
    t.width = 256;
    t.height = 1;
    t.rgba.resize(256 * 4);
    for (uint32_t i = 0; i < 256; ++i) {
        t.rgba[i * 4 + 0] = levels[gamma_[0][i]];
        t.rgba[i * 4 + 1] = levels[gamma_[1][i]];
        t.rgba[i * 4 + 2] = levels[gamma_[2][i]];
        t.rgba[i * 4 + 3] = 255;
    }
    gamma_texture_ = create_texture(t);
}

VkPipeline VulkanRenderer::present_pipeline(VkFormat format, const PresentShape& shape) {
    const std::array<uint32_t, 4> key = {uint32_t(format), config_.scale_x, config_.scale_y,
                                         uint32_t(shape.smooth) | uint32_t(shape.crt) << 1 | uint32_t(shape.colours) << 2 | uint32_t(shape.sideways) << 3 |
                                             shape.taps_x << 4 | shape.taps_y << 8 | uint32_t(shape.fading) << 12};
    if (const auto it = present_pipelines_.find(key); it != present_pipelines_.end()) return it->second;
    if (!present_set_layout_) {
        VkDescriptorSetLayoutBinding b[2]{};
        for (uint32_t i = 0; i < 2; ++i) {
            b[i].binding = i;
            b[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            b[i].descriptorCount = 1;
            b[i].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
        }
        VkDescriptorSetLayoutCreateInfo sl{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        sl.bindingCount = 2;
        sl.pBindings = b;
        check(vkCreateDescriptorSetLayout(device_, &sl, nullptr, &present_set_layout_), "vkCreateDescriptorSetLayout");
        VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pl.setLayoutCount = 1;
        pl.pSetLayouts = &present_set_layout_;
        check(vkCreatePipelineLayout(device_, &pl, nullptr, &present_layout_), "vkCreatePipelineLayout");
        const std::vector<uint32_t> vs = present_vs();
        VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        mi.codeSize = vs.size() * 4;
        mi.pCode = vs.data();
        check(vkCreateShaderModule(device_, &mi, nullptr, &present_vs_), "vkCreateShaderModule");
    }
    // The fragment shader samples the frame at its size, and is made for the settings.
    VkShaderModule fragment = VK_NULL_HANDLE;
    {
        const std::vector<uint32_t> fs = present_fs(config_.width * config_.scale_x, config_.height * config_.scale_y, config_.height, shape);
        VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        mi.codeSize = fs.size() * 4;
        mi.pCode = fs.data();
        check(vkCreateShaderModule(device_, &mi, nullptr, &fragment), "vkCreateShaderModule");
    }
    VkPipelineShaderStageCreateInfo stages[2]{};
    for (int i = 0; i < 2; ++i) {
        stages[i].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[i].stage = i ? VK_SHADER_STAGE_FRAGMENT_BIT : VK_SHADER_STAGE_VERTEX_BIT;
        stages[i].module = i ? fragment : present_vs_;
        stages[i].pName = "main";
    }
    const VkVertexInputBindingDescription binding{0, 80, VK_VERTEX_INPUT_RATE_VERTEX};
    VkVertexInputAttributeDescription attributes[5];
    for (uint32_t i = 0; i < 5; ++i) attributes[i] = {i, 0, VK_FORMAT_R32G32B32A32_SFLOAT, i * 16};
    VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    vi.vertexBindingDescriptionCount = 1;
    vi.pVertexBindingDescriptions = &binding;
    vi.vertexAttributeDescriptionCount = 5;
    vi.pVertexAttributeDescriptions = attributes;
    VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vp.viewportCount = vp.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    VkPipelineColorBlendAttachmentState att{};
    att.colorWriteMask = 0xF;
    VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    cb.attachmentCount = 1;
    cb.pAttachments = &att;
    const VkDynamicState dynamic[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dyn{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dyn.dynamicStateCount = 2;
    dyn.pDynamicStates = dynamic;
    VkPipelineRenderingCreateInfo ri{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    ri.colorAttachmentCount = 1;
    ri.pColorAttachmentFormats = &format;
    VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    info.pNext = &ri;
    info.stageCount = 2;
    info.pStages = stages;
    info.pVertexInputState = &vi;
    info.pInputAssemblyState = &ia;
    info.pViewportState = &vp;
    info.pRasterizationState = &rs;
    info.pMultisampleState = &ms;
    info.pDepthStencilState = &ds;
    info.pColorBlendState = &cb;
    info.pDynamicState = &dyn;
    info.layout = present_layout_;
    VkPipeline made = VK_NULL_HANDLE;
    check(vkCreateGraphicsPipelines(device_, pipeline_cache_, 1, &info, nullptr, &made), "vkCreateGraphicsPipelines");
    vkDestroyShaderModule(device_, fragment, nullptr);
    present_pipelines_[key] = made;
    return made;
}

// The frame into the window's image `index` at (dx, dy, dw × dh), black
// around it, through the gamma ramp (the identity until the title sets one).
void VulkanRenderer::present_through_pass(Target& frame, uint32_t index, int32_t dx, int32_t dy, uint64_t dw, uint64_t dh) {
    const bool timed = times_ && recording_ && slots_[slot_].timed;
    if (timed) vkCmdWriteTimestamp2(cmd_, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, times_, slot_ * kTimes + 2);
    record_present(frame, swap_images_[index], swap_views_[index], swap_format_, swap_extent_, dx, dy, dw, dh, swap_turn_,
                   VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
    if (timed) vkCmdWriteTimestamp2(cmd_, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, times_, slot_ * kTimes + 3), slots_[slot_].timed_present = true;
    submit(present_wait_, rendered_[index]);
    queue_present(index);
}

void VulkanRenderer::soften(Target& frame, float left, float right) {
    record();
    const auto blit = [&](Target& from, VkOffset3D from_at, VkOffset3D from_end, Target& to) {
        transition(from, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        transition(to, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, true);
        VkImageBlit region{};
        region.srcSubresource = region.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.srcOffsets[0] = from_at, region.srcOffsets[1] = from_end;
        region.dstOffsets[1] = {int32_t(to.width), int32_t(to.height), 1};
        vkCmdBlitImage(cmd_, from.image, from.layout, to.image, to.layout, 1, &region, VK_FILTER_LINEAR);
    };
    const auto whole = [](const Target& t) { return VkOffset3D{int32_t(t.width), int32_t(t.height), 1}; };
    // (A pixel of the game's less at each side: a page's edge is half black there.)
    const int32_t rim = int32_t(frame.width / std::max(config_.width, 1u));
    const int32_t x0 = int32_t(left * float(frame.width)) + (left > 0 ? rim : 0);
    const int32_t x1 = std::clamp(int32_t(right * float(frame.width)) - (right < 1 ? rim : 0), x0 + 1, int32_t(frame.width));
    blit(frame, {x0, 0, 0}, {x1, int32_t(frame.height), 1}, soft_images_[0]);
    for (size_t i = 1; i < kSoftSizes.size(); ++i) blit(soft_images_[i - 1], {}, whole(soft_images_[i - 1]), soft_images_[i]);
    for (size_t i = kSoftSizes.size() - 1; i > 1; --i) blit(soft_images_[i], {}, whole(soft_images_[i]), soft_images_[i - 1]);
    transition(soft_images_[1], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
}

void VulkanRenderer::record_present(Target& frame, VkImage image, VkImageView view, VkFormat format, VkExtent2D extent, int32_t dx, int32_t dy,
                                    uint64_t dw, uint64_t dh, uint32_t turn, VkImageLayout final_layout) {
    if (!gamma_set_) {
        uint8_t identity[3][256];
        for (int k = 0; k < 3; ++k)
            for (int i = 0; i < 256; ++i) identity[k][i] = uint8_t(i);
        set_gamma_ramp(identity);
    }
    // FSR where the frame is shown larger than it is (not at whole multiples:
    // there it would only blur).
    const bool fsr = picture_.fsr && picture_.scaling != Picture::Scaling::Integer && (dw > frame.width || dh > frame.height) &&
                     fsr_objects(uint32_t(dw), uint32_t(dh));
    // Sampled as it is (smooth) where FSR made it the shown size, or with smooth pixels and no CRT.
    const bool crt = picture_.look == Picture::Look::Crt, smooth = fsr || (picture_.smooth && !crt);
    PresentShape shape{smooth, crt, picture_.saturation != 1.0f || picture_.colour_aid != Picture::ColourAid::Off};
    // Two places a window pixel cover up to four of the frame's (each
    // bilinear sample reads two), then one for every two.
    auto taps = [](uint64_t drawn, uint64_t shown) {
        return !shown || drawn <= shown ? 1u : uint32_t(std::clamp<uint64_t>((drawn + 2 * shown - 1) / (2 * shown), 2, 4));
    };
    shape.sideways = (turn & 1) != 0;
    if (!fsr) shape.taps_x = taps(frame.width, dw), shape.taps_y = taps(frame.height, dh);
    const VkPipeline pl = present_pipeline(format, shape);
    const bool smaa = picture_.smaa && smaa_objects(frame);
    // The vertices first: a full ring submits, which must come before the window's image is touched.
    const float sl = std::clamp(picture_.scanlines, 0.0f, 1.0f), mk = std::clamp(picture_.mask, 0.0f, 1.0f), on = crt ? 1.0f : 0.0f;
    const float corners[3][8] = {{-1, -1, 0, 0, 0, on, sl, mk}, {3, -1, 2, 0, 0, on, sl, mk}, {-1, 3, 0, 2, 0, on, sl, mk}};
    const std::array<float, 12> rows = colour_rows(picture_);
    float tri[3 + 12][20];  // and two triangles for each side, beside the picture
    for (int i = 0; i < 3; ++i) std::copy_n(corners[i], 8, tri[i]), std::copy_n(rows.data(), 12, tri[i] + 8);
    // Turned: the corners each a quarter clockwise (right goes to the bottom)
    // as often as asked, and the rectangle likewise in an image of its shape;
    // the places in the frame they show stay.
    VkViewport viewport{float(dx), float(dy), float(dw), float(dh), 0, 1};
    VkExtent2D upright = turn & 1 ? VkExtent2D{extent.height, extent.width} : extent;
    // Beside it, over the bars the game or the window leaves: from the
    // picture's edge outwards its colours mirrored, half as bright at the end.
    VkViewport sides[2]{};
    const float light = picture_.beside * narrow_.strength;
    if (light > 0 && narrow_.right > narrow_.left) {
        const float x0 = std::ceil(float(dx) + narrow_.left * float(dw)), x1 = std::floor(float(dx) + narrow_.right * float(dw)), wide = x1 - x0;
        const float across[2] = {x0, float(upright.width) - x1};
        for (int s = 0; s < 2; ++s) {
            if (across[s] < 2 || wide < 2) continue;
            sides[s] = {s ? x1 : 0.0f, float(dy), across[s], float(dh), 0, 1};
            for (int i = 0; i < 6; ++i) {
                constexpr float kAt[6][2] = {{0, 0}, {1, 0}, {0, 1}, {0, 1}, {1, 0}, {1, 1}};
                const float x = kAt[i][0], y = kAt[i][1], out = (s ? x : 1 - x) * std::min(across[s] / wide, 1.0f);
                float* v = tri[3 + 6 * s + i];
                const float place[8] = {2 * x - 1, 2 * y - 1, s ? 1 - out : out, y, 0, 0, 0, 0};
                std::copy_n(place, 8, v);
                const float dim = light * (1 - 0.5f * (s ? x : 1 - x));
                for (int k = 0; k < 12; ++k) v[8 + k] = rows[size_t(k)] * dim;
            }
        }
    }
    const bool beside = sides[0].width > 0 || sides[1].width > 0;
    for (uint32_t t = 0; t < turn; ++t) {
        for (auto& corner : tri) corner[1] = std::exchange(corner[0], -corner[1]);
        for (VkViewport* v : {&viewport, &sides[0], &sides[1]}) *v = {float(upright.height) - v->y - v->height, v->x, v->height, v->width, 0, 1};
        std::swap(upright.width, upright.height);
    }
    VkPipeline beside_pl = VK_NULL_HANDLE;
    if (beside) {
        beside_pl = present_pipeline(format, {.smooth = true, .colours = true, .sideways = shape.sideways, .fading = true});
        for (size_t i = 0; i < kSoftSizes.size(); ++i)
            if (!soft_images_[i].image)
                soft_images_[i] = create_image(frame.format, VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                                               VK_IMAGE_ASPECT_COLOR_BIT, kSoftSizes[i].width, kSoftSizes[i].height);
    }
    const VkDeviceSize at = ring_alloc(beside ? sizeof tri : 3 * sizeof tri[0], 16, tri);
    record();
    if (beside) soften(frame, narrow_.left, narrow_.right);
    transition(frame, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    Target& smoothed = smaa ? run_smaa(frame) : frame;
    Target& source = fsr ? run_fsr(smoothed) : smoothed;
    auto barrier = [&](VkImageLayout from, VkImageLayout to, VkPipelineStageFlags2 src, VkAccessFlags2 src_access,
                       VkPipelineStageFlags2 dst, VkAccessFlags2 dst_access) {
        VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
        b.srcStageMask = src;
        b.srcAccessMask = src_access;
        b.dstStageMask = dst;
        b.dstAccessMask = dst_access;
        b.oldLayout = from;
        b.newLayout = to;
        b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = image;
        b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        dep.imageMemoryBarrierCount = 1;
        dep.pImageMemoryBarriers = &b;
        vkCmdPipelineBarrier2(cmd_, &dep);
    };
    window_commands();  // (read_presented too, so that the tests go the window's way)
    barrier(VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, 0,
            VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);

    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool = descriptor_pool_;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &present_set_layout_;
    VkDescriptorSet set = VK_NULL_HANDLE, beside_set = VK_NULL_HANDLE;
    check(vkAllocateDescriptorSets(device_, &ai, &set), "vkAllocateDescriptorSets");
    if (beside) check(vkAllocateDescriptorSets(device_, &ai, &beside_set), "vkAllocateDescriptorSets");
    SamplerDesc linear;
    linear.u = linear.v = Address::Clamp;
    linear.anisotropy = 0;
    const VkSampler present_sampler = sampler(linear);
    // Interpolate gamma for colours between the ramp entries after scaling or CRT shading.
    const VkDescriptorImageInfo images[2] = {{present_sampler, source.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
                                             {present_sampler, textures_.at(gamma_texture_).view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}};
    VkWriteDescriptorSet writes[2]{};
    for (uint32_t i = 0; i < 2; ++i) {
        writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[i].dstSet = set;
        writes[i].dstBinding = i;
        writes[i].descriptorCount = 1;
        writes[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        writes[i].pImageInfo = &images[i];
    }
    vkUpdateDescriptorSets(device_, 2, writes, 0, nullptr);
    if (beside) {
        const VkDescriptorImageInfo soft[2] = {{present_sampler, soft_images_[1].view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}, images[1]};
        for (uint32_t i = 0; i < 2; ++i) writes[i].dstSet = beside_set, writes[i].pImageInfo = &soft[i];
        vkUpdateDescriptorSets(device_, 2, writes, 0, nullptr);
    }

    VkRenderingAttachmentInfo color{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    color.imageView = view;
    color.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    color.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    color.clearValue.color = VkClearColorValue{};
    VkRenderingInfo info{VK_STRUCTURE_TYPE_RENDERING_INFO};
    info.renderArea = {{0, 0}, extent};
    info.layerCount = 1;
    info.colorAttachmentCount = 1;
    info.pColorAttachments = &color;
    vkCmdBeginRendering(cmd_, &info);
    vkCmdBindPipeline(cmd_, VK_PIPELINE_BIND_POINT_GRAPHICS, pl);
    drawn_.valid = false;
    vkCmdBindDescriptorSets(cmd_, VK_PIPELINE_BIND_POINT_GRAPHICS, present_layout_, 0, 1, &set, 0, nullptr);
    vkCmdBindVertexBuffers(cmd_, 0, 1, &ring_, &at);
    vkCmdSetViewport(cmd_, 0, 1, &viewport);
    const VkRect2D scissor{{int32_t(viewport.x), int32_t(viewport.y)}, {uint32_t(viewport.width), uint32_t(viewport.height)}};
    vkCmdSetScissor(cmd_, 0, 1, &scissor);
    vkCmdDraw(cmd_, 3, 1, 0, 0);
    if (beside) {
        vkCmdBindPipeline(cmd_, VK_PIPELINE_BIND_POINT_GRAPHICS, beside_pl);
        vkCmdBindDescriptorSets(cmd_, VK_PIPELINE_BIND_POINT_GRAPHICS, present_layout_, 0, 1, &beside_set, 0, nullptr);
        for (uint32_t s = 0; s < 2; ++s) {
            const VkViewport& v = sides[s];
            if (v.width <= 0) continue;
            vkCmdSetViewport(cmd_, 0, 1, &v);
            const VkRect2D part{{int32_t(v.x), int32_t(v.y)}, {uint32_t(v.width), uint32_t(v.height)}};
            vkCmdSetScissor(cmd_, 0, 1, &part);
            vkCmdDraw(cmd_, 6, 1, 3 + 6 * s, 0);
        }
    }
    if (overlay_ && final_layout == VK_IMAGE_LAYOUT_PRESENT_SRC_KHR) {  // the menu over it, on the whole window
        const VkViewport whole{0, 0, float(extent.width), float(extent.height), 0, 1};
        vkCmdSetViewport(cmd_, 0, 1, &whole);
        const VkRect2D all{{0, 0}, extent};
        vkCmdSetScissor(cmd_, 0, 1, &all);
        overlay_({cmd_, uint32_t(format), turn});
    }
    vkCmdEndRendering(cmd_);
    // Before the semaphore present waits on, or the copy that reads it back.
    barrier(VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, final_layout, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
            VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
            final_layout == VK_IMAGE_LAYOUT_PRESENT_SRC_KHR ? 0 : VK_ACCESS_2_MEMORY_READ_BIT);
}

// The front buffer as the present pass shows it in a window of width ×
// height, without one: an image of the window's format (B8G8R8A8 with no
// window yet) drawn as present_through_pass draws, read back.
Image VulkanRenderer::read_presented(uint32_t width, uint32_t height, uint32_t turn) {
    if (width == 0 || height == 0 || width > std::min(16384u, max_image_2d_) || height > std::min(16384u, max_image_2d_)) return {};
    end_pass(EndWhy::Read);
    // (A window format that isn't 4 bytes a pixel, 10-bit or half floats, is
    // drawn as B8G8R8A8 here: read() copies 4 bytes a pixel.)
    const VkFormat format = swap_format_ != VK_FORMAT_UNDEFINED && red_byte(swap_format_) >= 0 ? swap_format_ : VK_FORMAT_B8G8R8A8_UNORM;
    turn &= 3;
    const VkExtent2D made = turn & 1 ? VkExtent2D{height, width} : VkExtent2D{width, height};
    const MayRefuse may(may_refuse_);  // (a picture there is no memory for is left out)
    Target t = create_image(format, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, VK_IMAGE_ASPECT_COLOR_BIT, made.width, made.height);
    if (!t.image) return {};
    int32_t dx = 0, dy = 0;
    uint64_t dw = 0, dh = 0;
    fit(width, height, &dx, &dy, &dw, &dh);
    record_present(color_[front_], t.image, t.view, format, made, dx, dy, dw, dh, turn, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    t.layout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    Image im;
    try {
        im = read(t, true);  // (waits for the GPU)
    } catch (const std::bad_alloc&) {
        im = {};
    }
    if (im.rgba.empty()) {
        dead_targets_.push_back(t);  // (the commands that draw it may not have been submitted)
        return {};
    }
    vkDestroyImageView(device_, t.view, nullptr);
    vkDestroyImage(device_, t.image, nullptr);
    vkFreeMemory(device_, t.memory, nullptr);
    return im;
}

bool VulkanRenderer::fsr_objects(uint32_t width, uint32_t height) {
    if (uint64_t(width) * height >= fsr_refused_) return false;
    if (!fsr_layout_) {
        VkDescriptorSetLayoutBinding b[2]{};
        b[0].binding = 0;
        b[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        b[1].binding = 1;
        b[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        for (auto& x : b) x.descriptorCount = 1, x.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
        VkDescriptorSetLayoutCreateInfo sl{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        sl.bindingCount = 2;
        sl.pBindings = b;
        check(vkCreateDescriptorSetLayout(device_, &sl, nullptr, &fsr_set_layout_), "vkCreateDescriptorSetLayout");
        const VkPushConstantRange push{VK_SHADER_STAGE_COMPUTE_BIT, 0, 80};
        VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pl.setLayoutCount = 1;
        pl.pSetLayouts = &fsr_set_layout_;
        pl.pushConstantRangeCount = 1;
        pl.pPushConstantRanges = &push;
        check(vkCreatePipelineLayout(device_, &pl, nullptr, &fsr_layout_), "vkCreatePipelineLayout");
        const std::span<const uint32_t> code[2] = {fsr_spirv::kFsr_easu, fsr_spirv::kFsr_rcas};
        for (int i = 0; i < 2; ++i) {
            VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
            mi.codeSize = code[i].size_bytes();
            mi.pCode = code[i].data();
            VkShaderModule module = VK_NULL_HANDLE;
            check(vkCreateShaderModule(device_, &mi, nullptr, &module), "vkCreateShaderModule");
            VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
            ci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
            ci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
            ci.stage.module = module;
            ci.stage.pName = "main";
            ci.layout = fsr_layout_;
            check(vkCreateComputePipelines(device_, pipeline_cache_, 1, &ci, nullptr, &fsr_pipelines_[i]), "vkCreateComputePipelines");
            vkDestroyShaderModule(device_, module, nullptr);
        }
    }
    if (fsr_images_[0].width == width && fsr_images_[0].height == height) return true;
    wait_idle();  // the old ones may still be read by a frame on its way
    for (Target& t : fsr_images_) drop_target(t);
    const MayRefuse may(may_refuse_), first(pictures_first_);
    for (Target& t : fsr_images_) {
        t = create_image(VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                         VK_IMAGE_ASPECT_COLOR_BIT, width, height);
        if (t.image) continue;
        for (Target& made : fsr_images_) drop_target(made);
        fsr_refused_ = uint64_t(width) * height;
        std::fprintf(stderr, "qilin: FSR 1 is off at %ux%u: no memory for its images\n", width, height);
        went_short(kRefusedFsr1);
        return false;
    }
    return true;
}

Target& VulkanRenderer::run_fsr(Target& frame) {
    SamplerDesc linear;
    linear.u = linear.v = Address::Clamp;
    linear.anisotropy = 0;
    const VkSampler smp = sampler(linear);
    Target* in = &frame;
    for (uint32_t pass = 0; pass < 2; ++pass) {
        Target& out = fsr_images_[pass];
        transition(out, VK_IMAGE_LAYOUT_GENERAL);
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        ai.descriptorPool = descriptor_pool_;
        ai.descriptorSetCount = 1;
        ai.pSetLayouts = &fsr_set_layout_;
        VkDescriptorSet set = VK_NULL_HANDLE;
        check(vkAllocateDescriptorSets(device_, &ai, &set), "vkAllocateDescriptorSets");
        const VkDescriptorImageInfo source{smp, in->view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        const VkDescriptorImageInfo target{VK_NULL_HANDLE, out.view, VK_IMAGE_LAYOUT_GENERAL};
        VkWriteDescriptorSet w[2]{};
        for (uint32_t i = 0; i < 2; ++i) {
            w[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            w[i].dstSet = set;
            w[i].dstBinding = i;
            w[i].descriptorCount = 1;
            w[i].descriptorType = i ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            w[i].pImageInfo = i ? &target : &source;
        }
        vkUpdateDescriptorSets(device_, 2, w, 0, nullptr);
        uint32_t push[20] = {};
        if (pass == 0) fsr::easu_constants(frame.width, frame.height, out.width, out.height, push);
        else fsr::rcas_constants(picture_.sharpness, push);
        push[16] = out.width, push[17] = out.height;
        vkCmdBindPipeline(cmd_, VK_PIPELINE_BIND_POINT_COMPUTE, fsr_pipelines_[pass]);
        vkCmdBindDescriptorSets(cmd_, VK_PIPELINE_BIND_POINT_COMPUTE, fsr_layout_, 0, 1, &set, 0, nullptr);
        vkCmdPushConstants(cmd_, fsr_layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof push, push);
        vkCmdDispatch(cmd_, (out.width + 15) / 16, (out.height + 15) / 16, 1);  // a 16×16 tile a group
        transition(out, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        in = &out;
    }
    return fsr_images_[1];
}

// The result's format, whatever the frame's: a frame made by frame generation
// has another than the game's, and the pipeline, made once, serves both.
constexpr VkFormat kSmaaResult = VK_FORMAT_B8G8R8A8_UNORM;

bool VulkanRenderer::smaa_objects(const Target& frame) {
    if (uint64_t(frame.width) * frame.height >= smaa_refused_) return false;
    if (!smaa_layout_) {
        VkDescriptorSetLayoutBinding b[3]{};
        for (uint32_t i = 0; i < 3; ++i) {
            b[i].binding = i;
            b[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            b[i].descriptorCount = 1;
            b[i].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
        }
        VkDescriptorSetLayoutCreateInfo sl{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        sl.bindingCount = 3;
        sl.pBindings = b;
        check(vkCreateDescriptorSetLayout(device_, &sl, nullptr, &smaa_set_layout_), "vkCreateDescriptorSetLayout");
        const VkPushConstantRange push{VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, 16};
        VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pl.setLayoutCount = 1;
        pl.pSetLayouts = &smaa_set_layout_;
        pl.pushConstantRangeCount = 1;
        pl.pPushConstantRanges = &push;
        check(vkCreatePipelineLayout(device_, &pl, nullptr, &smaa_layout_), "vkCreatePipelineLayout");
        const std::span<const uint32_t> code[3][2] = {{smaa_spirv::kSmaa1_vert, smaa_spirv::kSmaa1_frag},
                                                      {smaa_spirv::kSmaa2_vert, smaa_spirv::kSmaa2_frag},
                                                      {smaa_spirv::kSmaa3_vert, smaa_spirv::kSmaa3_frag}};
        for (uint32_t pass = 0; pass < 3; ++pass) {
            VkShaderModule modules[2] = {};
            VkPipelineShaderStageCreateInfo stages[2]{};
            for (int i = 0; i < 2; ++i) {
                VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
                mi.codeSize = code[pass][i].size_bytes();
                mi.pCode = code[pass][i].data();
                check(vkCreateShaderModule(device_, &mi, nullptr, &modules[i]), "vkCreateShaderModule");
                stages[i].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
                stages[i].stage = i ? VK_SHADER_STAGE_FRAGMENT_BIT : VK_SHADER_STAGE_VERTEX_BIT;
                stages[i].module = modules[i];
                stages[i].pName = "main";
            }
            VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
            VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
            ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
            VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
            vp.viewportCount = vp.scissorCount = 1;
            VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
            rs.polygonMode = VK_POLYGON_MODE_FILL;
            rs.lineWidth = 1.0f;
            VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
            ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
            VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
            VkPipelineColorBlendAttachmentState att{};
            att.colorWriteMask = 0xF;
            VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
            cb.attachmentCount = 1;
            cb.pAttachments = &att;
            const VkDynamicState dynamic[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
            VkPipelineDynamicStateCreateInfo dyn{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
            dyn.dynamicStateCount = 2;
            dyn.pDynamicStates = dynamic;
            // The edges in two channels (all SMAA reads of them), the weights in four, the result.
            const VkFormat format = pass == 0 ? VK_FORMAT_R8G8_UNORM : pass == 1 ? VK_FORMAT_R8G8B8A8_UNORM : kSmaaResult;
            VkPipelineRenderingCreateInfo ri{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
            ri.colorAttachmentCount = 1;
            ri.pColorAttachmentFormats = &format;
            VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
            info.pNext = &ri;
            info.stageCount = 2;
            info.pStages = stages;
            info.pVertexInputState = &vi;
            info.pInputAssemblyState = &ia;
            info.pViewportState = &vp;
            info.pRasterizationState = &rs;
            info.pMultisampleState = &ms;
            info.pDepthStencilState = &ds;
            info.pColorBlendState = &cb;
            info.pDynamicState = &dyn;
            info.layout = smaa_layout_;
            check(vkCreateGraphicsPipelines(device_, pipeline_cache_, 1, &info, nullptr, &smaa_pipelines_[pass]), "vkCreateGraphicsPipelines");
            for (VkShaderModule m : modules) vkDestroyShaderModule(device_, m, nullptr);
        }
        // SMAA's tables: the area texture (two channels) and the search texture (one).
        TextureData area;
        area.width = 160, area.height = 560;
        area.rgba.resize(size_t(160) * 560 * 4);
        for (size_t i = 0; i < size_t(160) * 560; ++i)
            area.rgba[i * 4] = smaa_tables::areaTexBytes[i * 2], area.rgba[i * 4 + 1] = smaa_tables::areaTexBytes[i * 2 + 1];
        smaa_area_ = create_texture(area);
        TextureData search;
        search.width = 64, search.height = 16;
        search.rgba.resize(size_t(64) * 16 * 4);
        for (size_t i = 0; i < size_t(64) * 16; ++i) search.rgba[i * 4] = smaa_tables::searchTexBytes[i];
        smaa_search_ = create_texture(search);
    }
    if (smaa_images_[0].width == frame.width && smaa_images_[0].height == frame.height) return true;
    wait_idle();  // the old ones may still be read by a frame on its way
    for (Target& t : smaa_images_) drop_target(t);
    const MayRefuse may(may_refuse_), first(pictures_first_);
    for (uint32_t i = 0; i < 3; ++i) {
        Target& t = smaa_images_[i];
        t = create_image(i == 0 ? VK_FORMAT_R8G8_UNORM : i == 1 ? VK_FORMAT_R8G8B8A8_UNORM : kSmaaResult,
                         VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                         VK_IMAGE_ASPECT_COLOR_BIT, frame.width,
                         frame.height);
        if (!t.image) {
            for (Target& made : smaa_images_) drop_target(made);
            smaa_refused_ = uint64_t(frame.width) * frame.height;
            std::fprintf(stderr, "qilin: SMAA is off at %ux%u: no memory for its images\n", frame.width, frame.height);
            went_short(kRefusedSmaa);
            return false;
        }
        t.sx = frame.sx, t.sy = frame.sy;
    }
    return true;
}

Target& VulkanRenderer::run_smaa(Target& frame) {
    SamplerDesc linear;
    linear.u = linear.v = Address::Clamp;
    linear.anisotropy = 0;
    SamplerDesc point = linear;
    point.mag = point.min = Filter::Nearest;
    const VkSampler lin = sampler(linear), pnt = sampler(point);
    const VkImageView area = textures_.at(smaa_area_).view, search = textures_.at(smaa_search_).view;
    // What each pass reads: the colour; the edges, the area and search tables; the colour and the weights.
    const VkDescriptorImageInfo inputs[3][3] = {
        {{lin, frame.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}, {lin, area, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
         {pnt, search, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}},
        {{lin, smaa_images_[0].view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}, {lin, area, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
         {pnt, search, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}},
        {{lin, frame.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}, {lin, smaa_images_[1].view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
         {pnt, search, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}}};
    const float metrics[4] = {1.0f / float(frame.width), 1.0f / float(frame.height), float(frame.width), float(frame.height)};
    for (uint32_t pass = 0; pass < 3; ++pass) {
        Target& out = smaa_images_[pass];
        transition(out, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        ai.descriptorPool = descriptor_pool_;
        ai.descriptorSetCount = 1;
        ai.pSetLayouts = &smaa_set_layout_;
        VkDescriptorSet set = VK_NULL_HANDLE;
        check(vkAllocateDescriptorSets(device_, &ai, &set), "vkAllocateDescriptorSets");
        VkWriteDescriptorSet w[3]{};
        for (uint32_t i = 0; i < 3; ++i) {
            w[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            w[i].dstSet = set;
            w[i].dstBinding = i;
            w[i].descriptorCount = 1;
            w[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            w[i].pImageInfo = &inputs[pass][i];
        }
        vkUpdateDescriptorSets(device_, 3, w, 0, nullptr);
        VkRenderingAttachmentInfo ca{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        ca.imageView = out.view;
        ca.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        ca.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;  // edge detection discards the rest
        if (pass == 2) load_nothing(ca);
        ca.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
        ri.renderArea = {{0, 0}, {out.width, out.height}};
        ri.layerCount = 1;
        ri.colorAttachmentCount = 1;
        ri.pColorAttachments = &ca;
        vkCmdBeginRendering(cmd_, &ri);
        const VkViewport viewport{0, 0, float(out.width), float(out.height), 0, 1};
        const VkRect2D scissor{{0, 0}, {out.width, out.height}};
        vkCmdBindPipeline(cmd_, VK_PIPELINE_BIND_POINT_GRAPHICS, smaa_pipelines_[pass]);
        vkCmdSetViewport(cmd_, 0, 1, &viewport);
        vkCmdSetScissor(cmd_, 0, 1, &scissor);
        vkCmdBindDescriptorSets(cmd_, VK_PIPELINE_BIND_POINT_GRAPHICS, smaa_layout_, 0, 1, &set, 0, nullptr);
        vkCmdPushConstants(cmd_, smaa_layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof metrics, metrics);
        vkCmdDraw(cmd_, 3, 1, 0, 0);
        vkCmdEndRendering(cmd_);
        transition(out, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    }
    drawn_.valid = false;  // its pipeline, viewport and scissor are SMAA's now
    return smaa_images_[2];
}

// A staging buffer with `data`, freed after the submission.
// ---- FSR 3 (fsr3/)

// The next frame's scene: FSR 3's when it's on and the game's side ended a
// scene in the frame just presented (a frame of menus or pages alone has
// none, and is drawn as it is). Its render size and jitter, and whether the
// history goes: the first frame of a run, a new size.
void VulkanRenderer::start_scene() {
    const bool wanted = picture_.fsr3 && scene_.asked && depth_.image && depth_sampled_;
    const bool was = scene_.active;
    scene_.asked = scene_.ended = scene_.active = false;
    whole_depth_on_ = scene_depth_gone_ = false;
    object_motion_.clear();
    motion_before_clear_ = 0;
    shadow_marks_.clear();
    shadow_mask_drawn_ = false;
    shadow_mark_passes_ = 0;
    if (!wanted) {
        scene_.reset = true;
        return;
    }
    if (fsr3_ready_ < 0) {
        std::string why;
        Fsr3UpscaleDevice dev;
        dev.gpu = gpu_, dev.device = device_, dev.cache = pipeline_cache_;
        dev.storage_without_format = storage_without_format_;
        fsr3_upscale_init(dev);
        if (!fsr3_upscale_available(&why) && why.empty()) why = "no FSR 3 upscaler (its formats or features)";
        fsr3_ready_ = why.empty() && fsr3_.init(gpu_, device_, pipeline_cache_, kSlots, &why) ? 1 : 0;
        if (!fsr3_ready_) {
            std::fprintf(stderr, "qilin: FSR 3 is off: this device has %s\n", why.c_str());
            fsr3_.destroy();
            g_refused |= kRefusedFsr3;
        }
    }
    if (fsr3_ready_ != 1) return;
    const Target& back = color_[back_];
    const float ratio = std::clamp(picture_.fsr3_ratio, 1.0f, 3.0f);
    const uint32_t w = std::max(uint32_t(float(back.width) / ratio), 1u), h = std::max(uint32_t(float(back.height) / ratio), 1u);
    if (!was || w != scene_.width || h != scene_.height) scene_.reset = true;
    scene_.width = w, scene_.height = h;
    scene_.scale_x = float(w) / float(back.width), scene_.scale_y = float(h) / float(back.height);
    fsr3_upscale_jitter(int32_t(scene_.index++), std::max(fsr3_upscale_phase_count(w, back.width), 1), &scene_.jitter_x, &scene_.jitter_y);
    // Its textures sampled from sharper levels, by AMD's formula (FSR 3's
    // documentation, "Mipmap biasing"): log2(render size / shown size) - 1.
    // The size drawn at chooses the levels, so a scene drawn at half the size
    // had every texture a level blurrier than without FSR 3, which nothing
    // after brings back; and one level more, as the frames' jitter adds up
    // what a single frame would alias. QILIN_FSR3_LOD_BIAS=0 (or another
    // number) in its place, to compare.
    static const char* const asked_bias = std::getenv("QILIN_FSR3_LOD_BIAS");
    scene_.lod_bias = asked_bias && *asked_bias ? float(std::atof(asked_bias)) : std::log2(std::max(scene_.scale_x, scene_.scale_y)) - 1.0f;
    scene_.depth = Renderer::kDeviceDepth;
    scene_.active = true;
}

// The scene upscaled into the back buffer by FSR 3, from its colour, the
// depth its draws used and the camera's motion (none, and its history
// dropped, without s or a camera).
Target* VulkanRenderer::scene_depth() {
    if (auto it = depth_targets_.find(scene_.depth); it != depth_targets_.end() && (it->second.usage & VK_IMAGE_USAGE_SAMPLED_BIT) &&
                                                     it->second.width >= scene_.width && it->second.height >= scene_.height)
        return &it->second;
    return &depth_;
}

// FSR 3's frame generation: the frame halfway between the last one shown
// and this one, into fg_out_, which is shown first. Both are shown each a
// present apart: with vsync and the game at half the display's rate (the
// console's 30 on 60 Hz), one refresh each.
void VulkanRenderer::make_frame_between() {
    if (fg_ready_ < 0) {
        std::string why;
        fg_ready_ = fsr3_fg_init(gpu_, device_, pipeline_cache_, kSlots, &why) ? 1 : 0;
        if (!fg_ready_)
            std::fprintf(stderr, "qilin: FSR 3 frame generation is off: %s\n", why.c_str()), g_refused |= kRefusedBetween;
    }
    if (fg_ready_ != 1 || !fg_hudless_.image) return;
    Target& back = color_[back_];
    Target* depth = scene_depth();
    record();
    // The whole frame, HUD and all, as RGBA8.
    transition(back, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    transition(fg_with_hud_, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkImageBlit blit{};
    blit.srcSubresource = blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    blit.srcOffsets[1] = blit.dstOffsets[1] = {int32_t(back.width), int32_t(back.height), 1};
    vkCmdBlitImage(cmd_, back.image, back.layout, fg_with_hud_.image, fg_with_hud_.layout, 1, &blit, VK_FILTER_NEAREST);
    for (Target* t : {&fg_hudless_, &fg_with_hud_, &fg_out_, depth}) transition(*t, VK_IMAGE_LAYOUT_GENERAL);
    Fsr3FgInput in{};
    in.hudless = fg_hudless_.image, in.with_hud = fg_with_hud_.image, in.out = fg_out_.image;
    in.hudless_v = fg_hudless_.view, in.with_hud_v = fg_with_hud_.view, in.out_v = fg_out_.view;
    in.fmt = VK_FORMAT_R8G8B8A8_UNORM;
    in.w = back.width, in.h = back.height;
    in.depth = depth->depth_view, in.motion = fsr3_.motion_view();
    in.render_w = fg_last_.render_w, in.render_h = fg_last_.render_h;
    in.jitter_x = fg_last_.jitter_x, in.jitter_y = fg_last_.jitter_y;
    in.near_z = fg_last_.near_z, in.far_z = fg_last_.far_z, in.fov_y = fg_last_.fov_y, in.dt_ms = fg_last_.dt_ms;
    in.reset = std::exchange(fg_missed_, false) || fg_last_.reset;
    in.frame_id = ++fg_frame_;
    if (fsr3_fg_needs_images(in)) {
        submit();
        wait_idle();
        record();
    }
    in.slot = slot_;
    if (!fsr3_fg_record(cmd_, in)) {
        std::fprintf(stderr, "qilin: FSR 3 frame generation is off: it failed\n");
        fg_ready_ = 0, fg_short_ = true;
        went_short(kRefusedBetween);
        return;
    }
    // Not after a cut or a reset: nothing to go from (the made frame is this one).
    if (!in.reset) fg_pair_ = true, show(fg_out_), ++fg_made_;
}

// A slot's object motion set at where both ends' uniforms are: the slots'
// rings, then their near_buffers (the ring again where there is none).
void VulkanRenderer::point_motion_set(uint32_t i) {
    const Slot& sl = slots_[i % kSlots];
    const VkDescriptorBufferInfo ub{i >= kSlots && sl.near_mapped ? sl.near_buffer : sl.ring, 0, nv2a::kVsUniformVec4s * 16};
    VkWriteDescriptorSet w[2]{};
    for (uint32_t k = 0; k < 2; ++k) {
        w[k].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        w[k].dstSet = motion_sets_[i], w[k].dstBinding = k, w[k].descriptorCount = 1;
        w[k].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
        w[k].pBufferInfo = &ub;
    }
    vkUpdateDescriptorSets(device_, 2, w, 0, nullptr);
}

// FSR 3's object motion: the set over each slot's ring (this frame's
// vertex uniforms and last frame's, both the vertex block's size), the
// fragment shader, the layout with its push constant (half the viewport).
bool VulkanRenderer::make_object_motion() {
    VkDescriptorSetLayoutBinding b[2]{};
    for (uint32_t i = 0; i < 2; ++i) {
        b[i].binding = i;
        b[i].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
        b[i].descriptorCount = 1;
        b[i].stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
    }
    VkDescriptorSetLayoutCreateInfo sl{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    sl.bindingCount = 2;
    sl.pBindings = b;
    if (vkCreateDescriptorSetLayout(device_, &sl, nullptr, &motion_set_layout_) != VK_SUCCESS) return false;
    const VkPushConstantRange push{VK_SHADER_STAGE_FRAGMENT_BIT, 0, 8};
    VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pl.setLayoutCount = 1;
    pl.pSetLayouts = &motion_set_layout_;
    pl.pushConstantRangeCount = 1;
    pl.pPushConstantRanges = &push;
    if (vkCreatePipelineLayout(device_, &pl, nullptr, &motion_layout_) != VK_SUCCESS) return false;
    const VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 4 * kSlots};
    VkDescriptorPoolCreateInfo dp{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    dp.maxSets = 2 * kSlots;
    dp.poolSizeCount = 1;
    dp.pPoolSizes = &size;
    if (vkCreateDescriptorPool(device_, &dp, nullptr, &motion_pool_) != VK_SUCCESS) return false;
    motion_sets_.assign(2 * kSlots, VK_NULL_HANDLE);
    for (uint32_t i = 0; i < 2 * kSlots; ++i) {
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        ai.descriptorPool = motion_pool_;
        ai.descriptorSetCount = 1;
        ai.pSetLayouts = &motion_set_layout_;
        if (vkAllocateDescriptorSets(device_, &ai, &motion_sets_[i]) != VK_SUCCESS) return false;
        point_motion_set(i);
    }
    size_t bytes = 0;
    VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    mi.pCode = fsr3::object_motion_shader(&bytes);
    mi.codeSize = bytes;
    return vkCreateShaderModule(device_, &mi, nullptr, &motion_fs_) == VK_SUCCESS;
}

// A pipeline for a program's object motion and its vertex inputs, asked for
// the first time it's needed (a few programs: the things that move on their
// own); null while it's made, the draw then having the camera's motion only,
// as one seen for the first time. Made at once, each held the frame a
// character was first seen in.
VkPipeline VulkanRenderer::object_motion_pipeline(const ObjectMotion& m) {
    const uint64_t key = m.vs_key * 0x9E3779B97F4A7C15ull ^ (uint64_t(m.r.inputs) << 16 | m.constant_inputs);
    Later& l = motion_pipelines_[key];
    if (l.done) return l.made;
    return made_later(l, [this, program = *m.program, inputs = m.r.inputs, constant = m.constant_inputs, vs_key = m.vs_key] {
        const VkPipeline p = make_motion_pipeline(program, inputs, constant);
        if (!p) std::fprintf(stderr, "qilin: FSR 3: no object motion for vertex program %016llx\n", (unsigned long long)vs_key);
        return p;
    });
}

VkPipeline VulkanRenderer::make_motion_pipeline(const vsh::Program& program, uint32_t inputs, uint32_t constant_inputs) const {
    VkPipeline p = VK_NULL_HANDLE;
    VkShaderModule vs = VK_NULL_HANDLE;
    try {
        const std::vector<uint32_t> code = nv2a::motion_vertex_program(program, inputs);
        VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        mi.codeSize = code.size() * 4;
        mi.pCode = code.data();
        if (vkCreateShaderModule(device_, &mi, nullptr, &vs) != VK_SUCCESS) vs = VK_NULL_HANDLE;
    } catch (const std::exception&) {
        vs = VK_NULL_HANDLE;
    }
    if (vs) {
        VkPipelineShaderStageCreateInfo stages[2]{};
        stages[0].sType = stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT, stages[0].module = vs, stages[0].pName = "main";
        stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT, stages[1].module = motion_fs_, stages[1].pName = "main";
        std::vector<VkVertexInputBindingDescription> bindings;
        std::vector<VkVertexInputAttributeDescription> attributes;
        for (uint32_t n = 0; n < 16; ++n)
            if (inputs & (1u << n)) {
                bindings.push_back({n, 16, (constant_inputs >> n & 1) ? VK_VERTEX_INPUT_RATE_INSTANCE : VK_VERTEX_INPUT_RATE_VERTEX});
                attributes.push_back({n, n, VK_FORMAT_R32G32B32A32_SFLOAT, 0});
            }
        VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        vi.vertexBindingDescriptionCount = uint32_t(bindings.size());
        vi.pVertexBindingDescriptions = bindings.data();
        vi.vertexAttributeDescriptionCount = uint32_t(attributes.size());
        vi.pVertexAttributeDescriptions = attributes.data();
        VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
        ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;  // the draw sets its own, of this class
        VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
        vp.viewportCount = vp.scissorCount = 1;
        VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
        rs.polygonMode = VK_POLYGON_MODE_FILL;
        rs.lineWidth = 1.0f;
        VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
        ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
        // Where the thing is still what's seen: its depth as the scene has it
        // (the same position, rounded alike), nothing written.
        VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
        ds.depthTestEnable = VK_TRUE;
        ds.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
        VkPipelineColorBlendAttachmentState att{};
        att.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT;
        VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        cb.attachmentCount = 1;
        cb.pAttachments = &att;
        const VkDynamicState dynamic[] = {VK_DYNAMIC_STATE_VIEWPORT,   VK_DYNAMIC_STATE_SCISSOR,           VK_DYNAMIC_STATE_CULL_MODE,
                                          VK_DYNAMIC_STATE_FRONT_FACE, VK_DYNAMIC_STATE_DEPTH_BIAS_ENABLE, VK_DYNAMIC_STATE_DEPTH_BIAS,
                                          VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY};
        VkPipelineDynamicStateCreateInfo dyn{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
        dyn.dynamicStateCount = uint32_t(std::size(dynamic));
        dyn.pDynamicStates = dynamic;
        const VkFormat color_format = VK_FORMAT_R16G16_SFLOAT;
        VkPipelineRenderingCreateInfo ri{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
        ri.colorAttachmentCount = 1;
        ri.pColorAttachmentFormats = &color_format;
        ri.depthAttachmentFormat = ri.stencilAttachmentFormat = depth_format_;
        VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
        info.pNext = &ri;
        info.stageCount = 2;
        info.pStages = stages;
        info.pVertexInputState = &vi;
        info.pInputAssemblyState = &ia;
        info.pViewportState = &vp;
        info.pRasterizationState = &rs;
        info.pMultisampleState = &ms;
        info.pDepthStencilState = &ds;
        info.pColorBlendState = &cb;
        info.pDynamicState = &dyn;
        info.layout = motion_layout_;
        if (vkCreateGraphicsPipelines(device_, pipeline_cache_, 1, &info, nullptr, &p) != VK_SUCCESS) p = VK_NULL_HANDLE;
        vkDestroyShaderModule(device_, vs, nullptr);
    }
    return p;
}

// The things that moved on their own drawn again into the motion image
// (the camera's motion written there already), depth tested against the
// scene's depth as their draws were: the same viewport, jitter and bias.
void VulkanRenderer::draw_object_motion(Target& depth) {
    std::erase_if(object_motion_, [&](const ObjectMotion& m) { return m.submission != submissions_; });
    if (object_motion_.empty() || motion_off_) return;
    if (!motion_layout_ && !make_object_motion()) {
        std::fprintf(stderr, "qilin: FSR 3: no object motion (its pipeline layout couldn't be made)\n");
        motion_off_ = true;
        return;
    }
    VkMemoryBarrier2 mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    mb.srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    mb.srcAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT | VK_ACCESS_2_SHADER_READ_BIT;
    mb.dstStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT |
                      VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
    mb.dstAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT;
    VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dep.memoryBarrierCount = 1;
    dep.pMemoryBarriers = &mb;
    vkCmdPipelineBarrier2(cmd_, &dep);

    VkRenderingAttachmentInfo color{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO}, ds{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    color.imageView = fsr3_.motion_view();
    color.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
    color.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    ds.imageView = depth.view;
    ds.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
    ds.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, ds.storeOp = VK_ATTACHMENT_STORE_OP_NONE;  // only tested against (object_motion_pipeline)
    VkRenderingInfo info{VK_STRUCTURE_TYPE_RENDERING_INFO};
    info.renderArea = {{0, 0}, {scene_.width, scene_.height}};
    info.layerCount = 1;
    info.colorAttachmentCount = 1;
    info.pColorAttachments = &color;
    info.pDepthAttachment = info.pStencilAttachment = &ds;
    vkCmdBeginRendering(cmd_, &info);
    VkPipeline bound = VK_NULL_HANDLE;
    for (const ObjectMotion& m : object_motion_) {
        const VkPipeline p = object_motion_pipeline(m);
        if (!p) continue;
        const DrawRecord& r = m.r;
        if (p != bound) vkCmdBindPipeline(cmd_, VK_PIPELINE_BIND_POINT_GRAPHICS, p), bound = p;
        const uint32_t offsets[2] = {r.set_offsets[0], m.before};
        vkCmdBindDescriptorSets(cmd_, VK_PIPELINE_BIND_POINT_GRAPHICS, motion_layout_, 0, 1, &motion_sets_[slot_ + (r.uniform_set == slots_[slot_].uniform_set ? 0 : kSlots)], 2, offsets);
        const float half[2] = {r.viewport.width * 0.5f, r.viewport.height * 0.5f};
        vkCmdPushConstants(cmd_, motion_layout_, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof half, half);
        for (uint32_t bits = r.inputs; bits; bits &= bits - 1) {
            const uint32_t n = uint32_t(std::countr_zero(bits));
            vkCmdBindVertexBuffers(cmd_, n, 1, &r.buffers[n], &r.offsets[n]);
        }
        vkCmdSetViewport(cmd_, 0, 1, &r.viewport);
        vkCmdSetScissor(cmd_, 0, 1, &r.scissor);
        vkCmdSetCullMode(cmd_, r.cull);
        vkCmdSetFrontFace(cmd_, r.front);
        vkCmdSetDepthBiasEnable(cmd_, r.bias_on);
        vkCmdSetDepthBias(cmd_, r.bias, r.bias_clamp, r.slope);
        vkCmdSetPrimitiveTopology(cmd_, r.topology);
        if (r.indexed) {
            vkCmdBindIndexBuffer(cmd_, ring_, 0, r.index_u16 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32);
            vkCmdDrawIndexed(cmd_, r.count, 1, r.first_index, r.first_vertex, 0);
        } else {
            vkCmdDraw(cmd_, r.count, 1, uint32_t(r.first_vertex), 0);
        }
    }
    vkCmdEndRendering(cmd_);
    mb.srcStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
    mb.srcAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
    mb.dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    mb.dstAccessMask = VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_READ_BIT;
    vkCmdPipelineBarrier2(cmd_, &dep);
    drawn_.valid = false;  // its pipeline, sets and buffers are these now
}

// FSR 3's shadow mask: the pass that marks what moved (fsr3_shadows.frag),
// from this frame's projections, last frame's and the motion.
bool VulkanRenderer::make_shadow_mask() {
    if (const char* e = std::getenv("QILIN_FSR3_NO_SHADOW_MASK"); e && *e == '1') return false;
    // Each character's projection is a pass of its own: all of them on a
    // discrete GPU, the nearest few (the game draws them nearest first)
    // where passes cost memory traffic.
    VkPhysicalDeviceProperties props{};
    vkGetPhysicalDeviceProperties(gpu_, &props);
    shadow_mark_most_ = props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? 64 : 8;
    VkDescriptorSetLayoutBinding b[3]{};
    for (uint32_t i = 0; i < 3; ++i) {
        b[i].binding = i;
        b[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        b[i].descriptorCount = 1;
        b[i].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    }
    VkDescriptorSetLayoutCreateInfo sl{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    sl.bindingCount = 3;
    sl.pBindings = b;
    if (vkCreateDescriptorSetLayout(device_, &sl, nullptr, &shadow_set_layout_) != VK_SUCCESS) return false;
    const VkPushConstantRange push{VK_SHADER_STAGE_FRAGMENT_BIT, 0, 16};
    VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pl.setLayoutCount = 1;
    pl.pSetLayouts = &shadow_set_layout_;
    pl.pushConstantRangeCount = 1;
    pl.pPushConstantRanges = &push;
    if (vkCreatePipelineLayout(device_, &pl, nullptr, &shadow_layout_) != VK_SUCCESS) return false;
    VkShaderModule modules[2] = {};
    VkPipelineShaderStageCreateInfo stages[2]{};
    bool ok = true;
    for (int i = 0; i < 2; ++i) {
        size_t bytes = 0;
        VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        mi.pCode = fsr3::shadows_shader(i == 1, &bytes);
        mi.codeSize = bytes;
        ok = ok && vkCreateShaderModule(device_, &mi, nullptr, &modules[i]) == VK_SUCCESS;
        stages[i].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[i].stage = i ? VK_SHADER_STAGE_FRAGMENT_BIT : VK_SHADER_STAGE_VERTEX_BIT;
        stages[i].module = modules[i];
        stages[i].pName = "main";
    }
    VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vp.viewportCount = vp.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    VkPipelineColorBlendAttachmentState att{};
    att.colorWriteMask = VK_COLOR_COMPONENT_R_BIT;
    VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    cb.attachmentCount = 1;
    cb.pAttachments = &att;
    const VkDynamicState dynamic[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dyn{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dyn.dynamicStateCount = 2;
    dyn.pDynamicStates = dynamic;
    const VkFormat format = VK_FORMAT_R8_UNORM;
    VkPipelineRenderingCreateInfo ri{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    ri.colorAttachmentCount = 1;
    ri.pColorAttachmentFormats = &format;
    VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    info.pNext = &ri;
    info.stageCount = 2;
    info.pStages = stages;
    info.pVertexInputState = &vi;
    info.pInputAssemblyState = &ia;
    info.pViewportState = &vp;
    info.pRasterizationState = &rs;
    info.pMultisampleState = &ms;
    info.pDepthStencilState = &ds;
    info.pColorBlendState = &cb;
    info.pDynamicState = &dyn;
    info.layout = shadow_layout_;
    ok = ok && vkCreateGraphicsPipelines(device_, pipeline_cache_, 1, &info, nullptr, &shadow_pipeline_) == VK_SUCCESS;
    for (VkShaderModule m : modules)
        if (m) vkDestroyShaderModule(device_, m, nullptr);
    if (!ok) std::fprintf(stderr, "qilin: FSR 3: no shadow mask (its pass couldn't be made)\n");
    return ok;
}

// No memory for the mask's images: FSR 3 goes on without it.
void VulkanRenderer::no_shadow_masks() {
    std::fprintf(stderr, "qilin: %s has no memory for FSR 3's mask of the moving shadows: they may leave a trace\n", device_name_.c_str());
    shadow_mask_ready_ = 0;
}

// The pass's projections (mark_shadow) into the mask, its depth buffer only tested against.
void VulkanRenderer::draw_shadow_marks() {
    const std::vector<DrawRecord> marks = std::exchange(shadow_marks_, {});
    Target* depth = depth_target();
    if (!depth || !scene_.width || !scene_.height) return;
    if (shadow_masks_[0].width != scene_.width || shadow_masks_[0].height != scene_.height) {
        const MayRefuse may(may_refuse_);
        for (Target& t : shadow_masks_) {
            if (t.image) dead_targets_.push_back(t);  // (a frame on its way may still read it)
            t = create_image(VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                             VK_IMAGE_ASPECT_COLOR_BIT, scene_.width, scene_.height);
        }
        shadow_mask_drawn_ = shadow_mask_before_ = false;
        if (!shadow_masks_[0].image || !shadow_masks_[1].image) {
            for (Target& t : shadow_masks_) drop_target(t);  // (new: nothing has used them)
            no_shadow_masks();
            return;
        }
    }
    Target& mask = shadow_masks_[shadow_mask_at_];
    transition(mask, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    transition(*depth, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
    VkRenderingAttachmentInfo color{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO}, ds{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    color.imageView = mask.view;
    color.imageLayout = mask.layout;
    color.loadOp = shadow_mask_drawn_ ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_CLEAR;
    color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    ds.imageView = depth->view;
    ds.imageLayout = depth->layout;
    ds.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, ds.storeOp = VK_ATTACHMENT_STORE_OP_NONE;  // only tested against
    VkRenderingInfo info{VK_STRUCTURE_TYPE_RENDERING_INFO};
    info.renderArea = {{0, 0}, {scene_.width, scene_.height}};
    info.layerCount = 1;
    info.colorAttachmentCount = 1;
    info.pColorAttachments = &color;
    info.pDepthAttachment = info.pStencilAttachment = &ds;
    vkCmdBeginRendering(cmd_, &info);
    for (const DrawRecord& m : marks) record_draw(m);
    vkCmdEndRendering(cmd_);
    shadow_mask_drawn_ = true;
    ++shadow_mark_passes_;
    if (stats_.on) stats_.shadow_marks += marks.size(), ++stats_.shadow_mark_passes;
}

// At the scene's end, the motion written: the mask of the pixels whose floor
// had something else projected on it last frame, in GENERAL. None without
// projections in either frame, or without a last frame to compare with.
VkImageView VulkanRenderer::mark_moved_shadows(bool history) {
    const bool drawn = std::exchange(shadow_mask_drawn_, false), before = std::exchange(shadow_mask_before_, drawn);
    const float jitter[2] = {shadow_mask_jitter_[0] - scene_.jitter_x, shadow_mask_jitter_[1] - scene_.jitter_y};
    shadow_mask_jitter_[0] = scene_.jitter_x, shadow_mask_jitter_[1] = scene_.jitter_y;
    Target &now = shadow_masks_[shadow_mask_at_], &was = shadow_masks_[shadow_mask_at_ ^ 1];
    shadow_mask_at_ ^= 1;
    if (!history || (!drawn && !before)) return VK_NULL_HANDLE;
    auto pass = [&](Target& t, bool clear, auto&& body) {
        transition(t, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        VkRenderingAttachmentInfo color{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        color.imageView = t.view;
        color.imageLayout = t.layout;
        color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        if (clear) color.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        else load_nothing(color);
        VkRenderingInfo info{VK_STRUCTURE_TYPE_RENDERING_INFO};
        info.renderArea = {{0, 0}, {t.width, t.height}};
        info.layerCount = 1;
        info.colorAttachmentCount = 1;
        info.pColorAttachments = &color;
        vkCmdBeginRendering(cmd_, &info);
        body();
        vkCmdEndRendering(cmd_);
    };
    // The frame of the two that had no projection: empty.
    if (!drawn) pass(now, true, [] {});
    if (!before) pass(was, true, [] {});
    transition(now, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    transition(was, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    if (shadow_moved_.width != now.width || shadow_moved_.height != now.height) {
        if (shadow_moved_.image) dead_targets_.push_back(shadow_moved_);
        const MayRefuse may(may_refuse_);
        shadow_moved_ = create_image(VK_FORMAT_R8_UNORM, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                                     VK_IMAGE_ASPECT_COLOR_BIT, now.width, now.height);
        if (!shadow_moved_.image) {
            no_shadow_masks();
            return VK_NULL_HANDLE;
        }
    }
    // The motion's writes (the camera's pass, then the objects' draws) before this pass reads them.
    VkMemoryBarrier2 mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    mb.srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
    mb.srcAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
    mb.dstStageMask = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
    mb.dstAccessMask = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
    VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dep.memoryBarrierCount = 1;
    dep.pMemoryBarriers = &mb;
    vkCmdPipelineBarrier2(cmd_, &dep);
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool = descriptor_pool_;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &shadow_set_layout_;
    VkDescriptorSet set = VK_NULL_HANDLE;
    check(vkAllocateDescriptorSets(device_, &ai, &set), "vkAllocateDescriptorSets");
    SamplerDesc linear;
    linear.u = linear.v = Address::Clamp;
    linear.anisotropy = 0;
    const VkSampler s = sampler(linear);
    const VkDescriptorImageInfo images[3] = {{s, now.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
                                             {s, was.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
                                             {s, fsr3_.motion_view(), VK_IMAGE_LAYOUT_GENERAL}};
    VkWriteDescriptorSet w[3]{};
    for (uint32_t i = 0; i < 3; ++i) {
        w[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        w[i].dstSet = set, w[i].dstBinding = i, w[i].descriptorCount = 1;
        w[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        w[i].pImageInfo = &images[i];
    }
    vkUpdateDescriptorSets(device_, 3, w, 0, nullptr);
    pass(shadow_moved_, false, [&] {
        const VkViewport viewport{0, 0, float(now.width), float(now.height), 0, 1};
        const VkRect2D scissor{{0, 0}, {now.width, now.height}};
        const float push[4] = {1.0f / float(now.width), 1.0f / float(now.height), jitter[0], jitter[1]};
        vkCmdBindPipeline(cmd_, VK_PIPELINE_BIND_POINT_GRAPHICS, shadow_pipeline_);
        vkCmdSetViewport(cmd_, 0, 1, &viewport);
        vkCmdSetScissor(cmd_, 0, 1, &scissor);
        vkCmdBindDescriptorSets(cmd_, VK_PIPELINE_BIND_POINT_GRAPHICS, shadow_layout_, 0, 1, &set, 0, nullptr);
        vkCmdPushConstants(cmd_, shadow_layout_, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof push, push);
        vkCmdDraw(cmd_, 3, 1, 0, 0);
    });
    transition(shadow_moved_, VK_IMAGE_LAYOUT_GENERAL);
    drawn_.valid = false;  // its pipeline and sets are this pass's now
    return shadow_moved_.view;
}

void VulkanRenderer::finish_scene(const SceneEnd* s) {
    scene_.ended = true;
    Target& back = color_[back_];
    Target* depth = scene_depth();
    end_pass(EndWhy::Other);
    if (fsr3_.needs_images(scene_.width, scene_.height, back.width, back.height)) {
        wait_idle();  // the old images may still be read by a frame on its way
        record();
        if (!fsr3_.make_images(cmd_, scene_.width, scene_.height, back.width, back.height)) {
            std::fprintf(stderr, "qilin: FSR 3 is off: its images couldn't be made\n");
            fsr3_ready_ = 0, fsr3_short_ = true;
            went_short(kRefusedFsr3);
            return;
        }
        scene_.reset = true;
    }
    record();
    if (!depth->depth_view) {
        VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        view.image = depth->image;
        view.viewType = VK_IMAGE_VIEW_TYPE_2D;
        view.format = depth->format;
        view.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1};
        check(vkCreateImageView(device_, &view, nullptr, &depth->depth_view), "vkCreateImageView");
    }
    // Every input in GENERAL, as the upscaler takes them.
    transition(back, VK_IMAGE_LAYOUT_GENERAL);
    transition(*depth, VK_IMAGE_LAYOUT_GENERAL);
    const bool camera = s && s->camera;
    float rows[16];
    if (camera) {
        // The reprojection from the game's screen into render pixels of the
        // scene, both ends: x and y scaled by the render resolution's
        // multiple and the scene's scale.
        const double to[4] = {double(back.sx) * scene_.scale_x, double(back.sy) * scene_.scale_y, 1, 1};
        for (int r = 0; r < 4; ++r)
            for (int c = 0; c < 4; ++c) rows[r * 4 + c] = float(to[r] * s->reproject[r * 4 + c] / to[c]);
    }
    fsr3_.motion(cmd_, slot_, depth->depth_view, VK_IMAGE_LAYOUT_GENERAL, camera ? rows : nullptr, scene_.jitter_x, scene_.jitter_y);
    // (What moved before the depth was cleared would be tested against a depth it isn't in.)
    if (s && s->after_clear) object_motion_.erase(object_motion_.begin(), object_motion_.begin() + ptrdiff_t(motion_before_clear_));
    if (camera && !s->cut) draw_object_motion(*depth);
    object_motion_.clear();
    motion_before_clear_ = 0;
    Fsr3UpscaleInput in{};
    in.color = back.view, in.depth = depth->depth_view, in.motion = fsr3_.motion_view(), in.output = fsr3_.output_view();
    in.render_w = scene_.width, in.render_h = scene_.height, in.out_w = back.width, in.out_h = back.height;
    in.jitter_x = scene_.jitter_x, in.jitter_y = scene_.jitter_y;
    const auto now = std::chrono::steady_clock::now();
    in.dt_ms = scene_.last.time_since_epoch().count() ? std::clamp(float(std::chrono::duration<double, std::milli>(now - scene_.last).count()), 1.0f, 100.0f)
                                                    : 16.7f;
    scene_.last = now;
    in.near_z = camera ? s->near_plane : 0.1f, in.far_z = camera ? s->far_plane : 1000.0f, in.fov_y = camera ? s->fov_y : 1.0f;
    in.reset = scene_.reset || !camera || s->cut;
    in.hdr = false;
    in.sharpness = picture_.sharpness;
    in.reactive = mark_moved_shadows(!in.reset);
    if (!fsr3_upscale_record(cmd_, in)) {
        // Off from the next frame (this one's scene stays as it was drawn).
        std::fprintf(stderr, "qilin: FSR 3 is off: the upscaler failed\n");
        fsr3_ready_ = 0, fsr3_short_ = true;
        went_short(kRefusedFsr3);
        return;
    }
    scene_.reset = false;
    // The output (RGBA8, GENERAL) into the frame's BGRA8, one to one.
    VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    b.srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, b.srcAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
    b.dstStageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, b.dstAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT;  // (the blit, and frame generation's copy)
    b.oldLayout = b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = fsr3_.output_image();
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dep.imageMemoryBarrierCount = 1;
    dep.pImageMemoryBarriers = &b;
    vkCmdPipelineBarrier2(cmd_, &dep);
    transition(back, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkImageBlit blit{};
    blit.srcSubresource = blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    blit.srcOffsets[1] = blit.dstOffsets[1] = {int32_t(back.width), int32_t(back.height), 1};
    vkCmdBlitImage(cmd_, fsr3_.output_image(), VK_IMAGE_LAYOUT_GENERAL, back.image, back.layout, 1, &blit, VK_FILTER_NEAREST);
    // Frame generation's copy of the scene before the HUD: the output as it is.
    if (picture_.fsr3_fg && fg_ready_ != 0) {
        if (!fg_hudless_.image || fg_hudless_.width != back.width || fg_hudless_.height != back.height) {
            wait_idle();
            record();
            for (Target* t : {&fg_hudless_, &fg_with_hud_, &fg_out_})
                if (t->image) drop_target(*t);
            const VkImageUsageFlags use = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                          VK_IMAGE_USAGE_TRANSFER_DST_BIT;
            const MayRefuse may(may_refuse_), first(pictures_first_);
            for (Target* t : {&fg_hudless_, &fg_with_hud_, &fg_out_})
                if (fg_ready_ != 0 && !(*t = create_target(VK_FORMAT_R8G8B8A8_UNORM, use, VK_IMAGE_ASPECT_COLOR_BIT)).image) fg_ready_ = 0, fg_short_ = true;
            if (fg_ready_ == 0) {
                for (Target* t : {&fg_hudless_, &fg_with_hud_, &fg_out_}) drop_target(*t);
                std::fprintf(stderr, "qilin: FSR 3 frame generation is off: no memory for its images\n");
                went_short(kRefusedBetween);
            }
        }
        if (fg_ready_ != 0) {
            transition(fg_hudless_, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
            VkImageCopy copy{};
            copy.srcSubresource = copy.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            copy.extent = {back.width, back.height, 1};
            vkCmdCopyImage(cmd_, fsr3_.output_image(), VK_IMAGE_LAYOUT_GENERAL, fg_hudless_.image, fg_hudless_.layout, 1, &copy);
            fg_due_ = true;
            fg_last_ = in;
        }
    }
    // These reads before the next frame's upscaler writes the output again.
    VkMemoryBarrier2 m{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    m.srcStageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, m.srcAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT;
    m.dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, m.dstAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
    dep = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dep.memoryBarrierCount = 1, dep.pMemoryBarriers = &m;
    vkCmdPipelineBarrier2(cmd_, &dep);
}

void VulkanRenderer::make_whole_depth_pipeline() {
    if (!pack_set_layout_) make_pack_layout();
    // Position xy and the scene's depth texture's uv zw at each vertex, and
    // the last of the scene's texels, which nothing is read past.
    std::vector<uint32_t> code[2];
    {
        spv::Builder b{spv::Stage::Vertex};
        const spv::Id f = b.t_float(), v4 = b.t_vec(4), in = b.input(v4, 0), last_in = b.input(v4, 1), v = b.load(v4, in);
        const spv::Id pos = b.builtin_var(spv::Storage::Output, v4, spv::builtin::Position), out = b.output(v4, 0), last_out = b.output(v4, 1);
        b.store(pos, b.vec4(b.extract(f, v, 0), b.extract(f, v, 1), b.c_float(0), b.c_float(1)));
        b.store(out, b.vec4(b.extract(f, v, 2), b.extract(f, v, 3), b.c_float(0), b.c_float(0)));
        b.store(last_out, b.load(v4, last_in));
        code[0] = b.finish({in, last_in, pos, out, last_out});
    }
    {
        spv::Builder b{spv::Stage::Fragment};
        const spv::Id f = b.t_float(), v2 = b.t_vec(2), v4 = b.t_vec(4), s2 = b.t_sampler2d();
        const spv::Id in = b.input(v4, 0), last_in = b.input(v4, 1);
        const spv::Id uv = b.load(v4, in), last = b.load(v4, last_in), scene = b.load(s2, b.sampler(s2, 0, 0));
        const auto axis = [&](uint32_t k) { return b.ext(spv::glsl::FMin, f, {b.extract(f, uv, k), b.extract(f, last, k)}); };
        const spv::Id x = axis(0), y = axis(1);
        const spv::Id texel = b.op(spv::op::ImageSampleImplicitLod, v4, {scene, b.op(spv::op::CompositeConstruct, v2, {x, y})});
        b.depth_replacing();
        const spv::Id depth = b.builtin_var(spv::Storage::Output, f, spv::builtin::FragDepth);
        b.store(depth, b.extract(f, texel, 0));
        code[1] = b.finish({in, last_in, depth});
    }
    VkShaderModule modules[2] = {};
    VkPipelineShaderStageCreateInfo stages[2]{};
    for (int i = 0; i < 2; ++i) {
        VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        mi.codeSize = code[i].size() * 4;
        mi.pCode = code[i].data();
        check(vkCreateShaderModule(device_, &mi, nullptr, &modules[i]), "vkCreateShaderModule");
        stages[i].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[i].stage = i ? VK_SHADER_STAGE_FRAGMENT_BIT : VK_SHADER_STAGE_VERTEX_BIT;
        stages[i].module = modules[i];
        stages[i].pName = "main";
    }
    const VkVertexInputBindingDescription binding{0, 32, VK_VERTEX_INPUT_RATE_VERTEX};
    const VkVertexInputAttributeDescription attributes[2] = {{0, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 0}, {1, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 16}};
    VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    vi.vertexBindingDescriptionCount = 1, vi.pVertexBindingDescriptions = &binding;
    vi.vertexAttributeDescriptionCount = 2, vi.pVertexAttributeDescriptions = attributes;
    VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vp.viewportCount = vp.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    ds.depthTestEnable = ds.depthWriteEnable = VK_TRUE;
    ds.depthCompareOp = VK_COMPARE_OP_ALWAYS;
    VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    const VkDynamicState dynamic[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dyn{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dyn.dynamicStateCount = 2;
    dyn.pDynamicStates = dynamic;
    VkPipelineRenderingCreateInfo ri{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    ri.depthAttachmentFormat = ri.stencilAttachmentFormat = depth_format_;
    VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    info.pNext = &ri;
    info.stageCount = 2;
    info.pStages = stages;
    info.pVertexInputState = &vi;
    info.pInputAssemblyState = &ia;
    info.pViewportState = &vp;
    info.pRasterizationState = &rs;
    info.pMultisampleState = &ms;
    info.pDepthStencilState = &ds;
    info.pColorBlendState = &cb;
    info.pDynamicState = &dyn;
    info.layout = pack_layout_;
    check(vkCreateGraphicsPipelines(device_, pipeline_cache_, 1, &info, nullptr, &whole_depth_pipeline_), "vkCreateGraphicsPipelines");
    for (VkShaderModule m : modules) vkDestroyShaderModule(device_, m, nullptr);
}

void VulkanRenderer::enlarge_scene_depth() {
    if (whole_depth_on_ || scene_depth_gone_ || !scene_.active || !scene_.ended || fsr3_ready_ != 1 || current_rt_ != 0 || rt_depth_ != scene_.depth) return;
    const Target& back = color_[back_];
    if (scene_.width >= back.width && scene_.height >= back.height) return;
    Target* from = scene_depth();
    if (from != depth_target()) return;
    end_pass(EndWhy::Other);
    if (!whole_depth_pipeline_) make_whole_depth_pipeline();
    if (whole_depth_.width != back.width || whole_depth_.height != back.height) {
        if (whole_depth_.image) dead_targets_.push_back(whole_depth_);  // (a frame on its way may still read it)
        const MayRefuse may(may_refuse_), first(pictures_first_);
        whole_depth_ = create_target(depth_format_, depth_.usage, VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT);
        if (!whole_depth_.image) {  // what is drawn over this frame's scene isn't hidden by it; the next frames are drawn without FSR 3
            std::fprintf(stderr, "qilin: FSR 3 is off: no memory for the scene's depth at the frame's size\n");
            fsr3_ready_ = 0, fsr3_short_ = true;
            went_short(kRefusedFsr3);
            return;
        }
        name(whole_depth_, "the scene's depth, enlarged");
    }
    // One triangle over the frame: each pixel's place in the scene, where the jitter moved it.
    const float dw = float(from->width), dh = float(from->height);
    const float u0 = scene_.jitter_x / dw, v0 = scene_.jitter_y / dh, u1 = u0 + 2 * float(scene_.width) / dw, v1 = v0 + 2 * float(scene_.height) / dh;
    const float last_u = (float(scene_.width) - 0.5f) / dw, last_v = (float(scene_.height) - 0.5f) / dh;
    const float vertices[24] = {-1, -1, u0, v0, last_u, last_v, 0, 0, 3, -1, u1, v0, last_u, last_v, 0, 0, -1, 3, u0, v1, last_u, last_v, 0, 0};
    const VkDeviceSize at = ring_alloc(sizeof vertices, 16, vertices);
    record();
    if (!from->depth_view) {
        VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        view.image = from->image;
        view.viewType = VK_IMAGE_VIEW_TYPE_2D;
        view.format = from->format;
        view.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1};
        check(vkCreateImageView(device_, &view, nullptr, &from->depth_view), "vkCreateImageView");
    }
    transition(*from, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL);
    transition(whole_depth_, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, true);
    SamplerDesc point;
    point.u = point.v = Address::Clamp;
    point.mag = point.min = Filter::Nearest;
    point.anisotropy = 0;
    const VkDescriptorImageInfo input{sampler(point), from->depth_view, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL};
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool = descriptor_pool_;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &pack_set_layout_;
    VkDescriptorSet set = VK_NULL_HANDLE;
    check(vkAllocateDescriptorSets(device_, &ai, &set), "vkAllocateDescriptorSets");
    VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    w.dstSet = set, w.dstBinding = 0, w.descriptorCount = 1;
    w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    w.pImageInfo = &input;
    vkUpdateDescriptorSets(device_, 1, &w, 0, nullptr);
    VkRenderingAttachmentInfo depth{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    depth.imageView = whole_depth_.view;
    depth.imageLayout = whole_depth_.layout;
    load_nothing(depth, true), depth.storeOp = VK_ATTACHMENT_STORE_OP_STORE;  // (every texel is written)
    VkRenderingAttachmentInfo stencil = depth;
    stencil.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    VkRenderingInfo info{VK_STRUCTURE_TYPE_RENDERING_INFO};
    info.renderArea = {{0, 0}, {back.width, back.height}};
    info.layerCount = 1;
    info.pDepthAttachment = &depth;
    info.pStencilAttachment = &stencil;
    vkCmdBeginRendering(cmd_, &info);
    const VkViewport viewport{0, 0, float(back.width), float(back.height), 0, 1};
    vkCmdBindPipeline(cmd_, VK_PIPELINE_BIND_POINT_GRAPHICS, whole_depth_pipeline_);
    vkCmdSetViewport(cmd_, 0, 1, &viewport);
    vkCmdSetScissor(cmd_, 0, 1, &info.renderArea);
    vkCmdBindDescriptorSets(cmd_, VK_PIPELINE_BIND_POINT_GRAPHICS, pack_layout_, 0, 1, &set, 0, nullptr);
    vkCmdBindVertexBuffers(cmd_, 0, 1, &ring_, &at);
    vkCmdDraw(cmd_, 3, 1, 0, 0);
    vkCmdEndRendering(cmd_);
    whole_depth_on_ = true;
    drawn_.valid = false;  // its pipeline, sets and buffers are this pass's now
}

// The optional effects over the scene as it stands (effects/).
void VulkanRenderer::scene_effects(const SceneEffects& e) {
    const bool occlusion = e.occlusion && picture_.occlusion > 0 && current_rt_ == 0, glow = e.glow && picture_.glow > 0;
    if ((!occlusion && !glow) || !effects_ready_) return;
    if (effects_ready_ < 0) {
        std::string why;
        effects_ready_ = effects_.init(gpu_, device_, pipeline_cache_, color_[back_].format, &why) ? 1 : 0;
        if (!effects_ready_) {
            std::fprintf(stderr, "qilin: ambient occlusion and glow are off: this device %s\n", why.c_str());
            g_refused |= kRefusedEffects;
            return;
        }
    }
    Target& frame = color_[back_];
    // In FSR 3's scene, the frame's top left at the render size, and the lens moved by the jitter.
    const bool part = scene_.active && !scene_.ended;
    const float sx = float(frame.sx) * (part ? scene_.scale_x : 1.0f), sy = float(frame.sy) * (part ? scene_.scale_y : 1.0f);
    const auto at = [](double x, float scale, uint32_t most) { return int32_t(std::clamp<int64_t>(std::llround(x * double(scale)), 0, int64_t(most))); };
    effects::View v;
    v.x = at(e.view.x, sx, frame.width), v.y = at(e.view.y, sy, frame.height);
    v.w = uint32_t(std::max(at(double(e.view.x) + e.view.w, sx, frame.width) - v.x, 0));
    v.h = uint32_t(std::max(at(double(e.view.y) + e.view.h, sy, frame.height) - v.y, 0));
    if (v.w < 16 || v.h < 16) return;
    v.across = e.across * sx, v.down = e.down * sy;
    v.middle_x = e.middle_x * sx + (part ? scene_.jitter_x : 0.0f), v.middle_y = e.middle_y * sy + (part ? scene_.jitter_y : 0.0f);
    v.a = e.a, v.b = e.b;
    const effects::Frame f{frame.image, frame.view, std::min(uint32_t(std::ceil(float(frame.width) * (part ? scene_.scale_x : 1.0f))), frame.width),
                           std::min(uint32_t(std::ceil(float(frame.height) * (part ? scene_.scale_y : 1.0f))), frame.height)};
    // QILIN_GPU_STATS: the GPU's time for each (three at most a submission: a mirror's occlusion, the room's, the glow).
    const auto time_of = [&](bool start) {
        uint32_t& n = slots_[slot_].timed_effects;
        if (!times_ || !slots_[slot_].timed || n >= 6 || start != !(n & 1)) return;
        vkCmdWriteTimestamp2(cmd_, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, times_, slot_ * kTimes + 6 + n++);
    };
    // Images there is no memory for: the frame goes on without the effects, as with them off.
    const auto made = [&](auto&& make) {
        wait_idle();
        try {
            make();
            return true;
        } catch (const std::exception& x) {
            std::fprintf(stderr, "qilin: ambient occlusion and glow are off: their images can't be made (%s)\n", x.what());
        }
        effects_ready_ = 0, effects_short_ = true;
        went_short(kRefusedEffects);
        return false;
    };
    if (Target* depth = occlusion && depth_sampled_ ? part ? scene_depth() : depth_target() : nullptr;
        depth && depth->width >= frame.width && depth->height >= frame.height) {
        end_pass(EndWhy::Other);
        if (effects_.needs_occlusion_images(f) && !made([&] { effects_.make_occlusion_images(f); })) return effects_.drop_occlusion_images();
        record();
        if (!depth->depth_view) {
            VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
            view.image = depth->image;
            view.viewType = VK_IMAGE_VIEW_TYPE_2D;
            view.format = depth->format;
            view.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1};
            check(vkCreateImageView(device_, &view, nullptr, &depth->depth_view), "vkCreateImageView");
        }
        transition(*depth, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL);
        transition(frame, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        time_of(true);
        effects_.occlusion(cmd_, descriptor_pool_, f, depth->depth_view, v, picture_.occlusion, kOcclusionReach);
        time_of(false);
        drawn_.valid = false;  // its pipeline and sets are these passes' now
    }
    if (glow) {
        // How wide the scene is for its height on the screen: a glow is round there.
        const float shape = picture_.aspect * (float(v.w) / (float(frame.width) * (part ? scene_.scale_x : 1.0f))) /
                            (float(v.h) / (float(frame.height) * (part ? scene_.scale_y : 1.0f)));
        end_pass(EndWhy::Other);
        if (effects_.needs_glow_images(v, shape) && !made([&] { effects_.make_glow_images(v, shape); })) return effects_.drop_glow_images();
        record();
        transition(frame, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        time_of(true);
        effects_.glow(cmd_, descriptor_pool_, f, v, picture_.glow);
        slots_[slot_].timed_glow = slots_[slot_].timed_effects;
        time_of(false);
        frame.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        drawn_.valid = false;
    }
}

// A slot's ring (kSlots of them): the size it starts at, and the most it grows
// to. Three of 32 MB were 100 MB of the computer's memory; the title, the menus
// and the book put 7.6 MB in one at most, and that while loading.
constexpr VkDeviceSize kRingBytes = 8ull << 20, kRingMost = 32ull << 20;
// At a time through a ring, of more than it holds: half of the smallest there
// is (a slot without memory for a larger one keeps its first).
constexpr VkDeviceSize kRingPiece = kRingBytes / 2;

VkBuffer VulkanRenderer::staging_buffer(VkDeviceSize bytes, const std::function<void(uint8_t*)>& fill) {
    VkBuffer staging = VK_NULL_HANDLE;
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size = std::max<VkDeviceSize>(bytes, 4);
    bi.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;  // (a vast draw's vertices)
    const VkResult buffer = vkCreateBuffer(device_, &bi, nullptr, &staging);
    if (ran_out(buffer)) return VK_NULL_HANDLE;
    check(buffer, "vkCreateBuffer");
    VkMemoryRequirements req{};
    vkGetBufferMemoryRequirements(device_, staging, &req);
    // (With none, the buffers of the submissions before go once those are done.)
    const Mapped m = mapped_memory(req, memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT), true);
    if (!m.memory) {
        vkDestroyBuffer(device_, staging, nullptr);
        return VK_NULL_HANDLE;
    }
    check(vkBindBufferMemory(device_, staging, m.memory, 0), "vkBindBufferMemory");
    fill(m.at);
    vkUnmapMemory(device_, m.memory);
    stats_.staging += bytes;
    staging_.emplace_back(staging, m.memory);
    return staging;
}

void VulkanRenderer::copy_rows(const Target& to, VkOffset3D at, uint32_t width, uint32_t rows, uint32_t unit,
                               const std::function<void(uint8_t*, uint32_t first, uint32_t count)>& fill) {
    const VkDeviceSize row = VkDeviceSize(width) * 4;
    const uint32_t most = std::max(uint32_t(kRingPiece / row) / unit, 1u) * unit;
    for (uint32_t first = 0; first < rows;) {
        const uint32_t count = std::min(most, rows - first);
        const VkDeviceSize from = ring_alloc(row * count, 16, nullptr);  // (may submit what there is so far)
        fill(ring_mapped_ + from, first, count);
        record();
        VkBufferImageCopy r{};
        r.bufferOffset = from;
        r.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        r.imageOffset = {at.x, at.y + int32_t(first), 0};
        r.imageExtent = {width, count, 1};
        vkCmdCopyBufferToImage(cmd_, ring_, to.image, to.layout, 1, &r);
        first += count;
    }
}

// The CPU's pixels into a frame buffer (RGBA in, the image's BGRA out).
void VulkanRenderer::write(Target& t, const Image& im) {
    // At the game's size: each pixel becomes sx × sy of the image's.
    if (im.width != t.width / t.sx || im.height != t.height / t.sy) return;
    write(t, im, 0, 0);
}

// The same into the rectangle at x, y of the game's pixels, leaving the rest.
bool VulkanRenderer::can_blit(VkFormat format) {
    VkFormatProperties fp{};
    vkGetPhysicalDeviceFormatProperties(gpu_, format, &fp);
    const VkFormatFeatureFlags want = VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT;
    return (fp.optimalTilingFeatures & want) == want;
}

void VulkanRenderer::write(Target& t, const Image& im, uint32_t x0, uint32_t y0) {
    if (!im.width || !im.height ||
        uint64_t{x0} + im.width > t.width / t.sx ||
        uint64_t{y0} + im.height > t.height / t.sy ||
        uint64_t{im.width} * im.height > im.rgba.size() / 4) return;
    const uint32_t right = (x0 + im.width) * t.sx, bottom = (y0 + im.height) * t.sy;
    // Enlarged: the game's pixels go up at its size (a sixteenth of the
    // bytes at 4x) and the GPU repeats each sx × sy times, a nearest blit
    // by a whole number being exact. Building and writing the enlarged
    // image on the CPU was up to 25 ms at a scene's first frames, where
    // the game's render targets start from its memory.
    if (blits_ < 0) blits_ = can_blit(VK_FORMAT_B8G8R8A8_UNORM);
    const auto small = [&]() -> bool {
        if ((t.sx <= 1 && t.sy <= 1) || t.format != VK_FORMAT_B8G8R8A8_UNORM || !blits_) return false;
        if (upload_scratch_.width < im.width || upload_scratch_.height < im.height) {
            if (upload_scratch_.image) dead_targets_.push_back(upload_scratch_);
            // (SAMPLED too: create_image makes every image a view, which a transfer-only image can't have.)
            const uint32_t w = std::max(upload_scratch_.width, im.width), h = std::max(upload_scratch_.height, im.height);
            upload_scratch_ = {};
            const MayRefuse may(may_refuse_);
            upload_scratch_ = create_image(VK_FORMAT_B8G8R8A8_UNORM,
                                           VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                                           VK_IMAGE_ASPECT_COLOR_BIT, w, h);
        }
        return upload_scratch_.image != VK_NULL_HANDLE;  // (no memory for it: enlarged here)
    };
    if (small()) {
        const auto rows = [&](uint8_t* bgra, uint32_t first, uint32_t count) {
            const uint8_t* p = &im.rgba[size_t(first) * im.width * 4];
            for (size_t i = 0, n = size_t(im.width) * count; i < n; ++i, p += 4, bgra += 4) {
                const uint8_t px[4] = {p[2], p[1], p[0], p[3]};
                std::memcpy(bgra, px, 4);
            }
        };
        const VkBuffer staging = staging_buffer(VkDeviceSize(im.width) * im.height * 4, [&](uint8_t* bgra) { rows(bgra, 0, im.height); });
        end_pass(EndWhy::Write);
        record();
        Target& u = upload_scratch_;
        transition(u, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);  // (after the last blit's read of it)
        VkBufferImageCopy r{};
        r.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        r.imageExtent = {im.width, im.height, 1};
        if (staging) vkCmdCopyBufferToImage(cmd_, staging, u.image, u.layout, 1, &r);
        else copy_rows(u, {}, im.width, im.height, 1, rows);
        transition(u, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        const VkImageLayout before = t.layout;
        transition(t, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        VkImageBlit blit{};
        blit.srcSubresource = blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        blit.srcOffsets[1] = {int32_t(im.width), int32_t(im.height), 1};
        blit.dstOffsets[0] = {int32_t(x0 * t.sx), int32_t(y0 * t.sy), 0};
        blit.dstOffsets[1] = {int32_t(right), int32_t(bottom), 1};
        vkCmdBlitImage(cmd_, u.image, u.layout, t.image, t.layout, 1, &blit, VK_FILTER_NEAREST);
        if (before == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) transition(t, before);
        // (The pass isn't opened again here, nor where a target is made: the
        // next draw or clear does, and it is usually into another target. On
        // a tile-based GPU the frame was loaded and stored whole for nothing.)
        return;
    }
    const uint32_t w = im.width * t.sx, h = im.height * t.sy;
    // Each of the game's rows made once at the image's width (each pixel
    // sx times), then put down sy times, straight into the staging buffer:
    // at 4x a whole frame was 20 MB zeroed, then built a pixel at a time
    // with two divisions each, then copied (50 ms at a scene's first frame).
    // (The row is made in ordinary memory: the staging buffer's is often
    // write-combined, where reading back is slow.)
    const auto rows = [&](uint8_t* bgra, uint32_t first, uint32_t count) {  // (of the image's, whole ones of the game's)
        const size_t row_bytes = size_t(w) * 4;
        std::vector<uint8_t> row(row_bytes);
        const uint32_t from = first / t.sy;
        for (uint32_t gy = from; gy < from + count / t.sy; ++gy) {
            const uint8_t* p = &im.rgba[size_t(gy) * im.width * 4];
            uint8_t* out = row.data();
            for (uint32_t gx = 0; gx < im.width; ++gx, p += 4) {
                const uint8_t px[4] = {p[2], p[1], p[0], p[3]};
                for (uint32_t k = 0; k < t.sx; ++k, out += 4) std::memcpy(out, px, 4);
            }
            for (uint32_t k = 0; k < t.sy; ++k) std::memcpy(bgra + (size_t(gy - from) * t.sy + k) * row_bytes, row.data(), row_bytes);
        }
    };
    const VkBuffer staging = staging_buffer(VkDeviceSize(w) * h * 4, [&](uint8_t* bgra) { rows(bgra, 0, h); });
    end_pass(EndWhy::Write);
    record();
    const VkImageLayout before = t.layout;  // a render target goes back to being sampled
    transition(t, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkBufferImageCopy r{};
    r.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    r.imageOffset = {int32_t(x0 * t.sx), int32_t(y0 * t.sy), 0};
    r.imageExtent = {w, h, 1};
    if (staging) vkCmdCopyBufferToImage(cmd_, staging, t.image, t.layout, 1, &r);
    else copy_rows(t, r.imageOffset, w, h, t.sy, rows);
    if (before == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) transition(t, before);
}

// The front buffer as present_through_pass shows it at width × height,
// without a window: SMAA, then FSR where that is larger than the frame, as
// the picture's settings say (the CRT look, the scaling and the gamma ramp
// left out). At the frame's own size with neither.
Image VulkanRenderer::read_shown(uint32_t width, uint32_t height) {
    // (Past the device's images, FSR's would fail to be made, ending the run.)
    if (width == 0 || height == 0 || width > std::min(16384u, max_image_2d_) || height > std::min(16384u, max_image_2d_)) return {};
    end_pass(EndWhy::Read);
    Target& frame = color_[front_];
    const bool fsr = picture_.fsr && (width > frame.width || height > frame.height) && fsr_objects(width, height);
    const bool smaa = picture_.smaa && smaa_objects(frame);
    record();
    transition(frame, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    Target& smoothed = smaa ? run_smaa(frame) : frame;
    return read(fsr ? run_fsr(smoothed) : smoothed);
}

// The read-back buffer given up: a screenshot at 4x left 25 MB of it (55 at
// 4K) for the rest of the run.
void VulkanRenderer::drop_readback() {
    wait_idle();
    vkDestroyBuffer(device_, readback_, nullptr);
    vkFreeMemory(device_, readback_memory_, nullptr);
    readback_ = VK_NULL_HANDLE, readback_memory_ = VK_NULL_HANDLE, readback_size_ = 0;
}

// SMAA's, FSR's and FSR 3's images go once their setting is off: they were
// kept to the end of the run, however short the player's look at each. They
// are made again when it's turned on.
void VulkanRenderer::drop_pass_images() {
    auto drop = [&](std::span<Target> images, bool wanted) {
        if (wanted || std::ranges::none_of(images, [](const Target& t) { return t.image != VK_NULL_HANDLE; })) return;
        wait_idle();  // (a frame on its way may read them)
        for (Target& t : images) drop_target(t);
    };
    drop(smaa_images_, picture_.smaa);
    drop(fsr_images_, picture_.fsr);
    drop(soft_images_, picture_.beside > 0);
    const bool between = picture_.fsr3 && picture_.fsr3_fg;
    drop({&fg_hudless_, 1}, between), drop({&fg_with_hud_, 1}, between), drop({&fg_out_, 1}, between);
    if (picture_.occlusion <= 0 && effects_.has_occlusion_images()) wait_idle(), effects_.drop_occlusion_images();
    if (picture_.glow <= 0 && effects_.has_glow_images()) wait_idle(), effects_.drop_glow_images();
    if (!picture_.fsr3 && shadow_masks_[0].image) shadow_mask_drawn_ = shadow_mask_before_ = false;
    drop(shadow_masks_, picture_.fsr3), drop({&shadow_moved_, 1}, picture_.fsr3);
    drop({&whole_depth_, 1}, whole_depth_on_ || (picture_.fsr3 && picture_.fsr3_ratio > 1));
}

// What was off for want of memory was off for the rest of the run, though the
// player gave memory back as the message says (a lower render resolution), or
// turned it off and on again. Between frames: none is half drawn with it.
void VulkanRenderer::try_again() {
    const uint32_t again = std::exchange(again_, 0);
    if (again & kRefusedSmaa) smaa_refused_ = UINT64_MAX;
    if (again & kRefusedFsr1) fsr_refused_ = UINT64_MAX;
    if ((again & kRefusedFsr3) && std::exchange(fsr3_short_, false)) fsr3_ready_ = 1;
    if ((again & kRefusedBetween) && std::exchange(fg_short_, false)) fg_ready_ = -1;  // (its images may have failed before its pipelines were tried)
    if ((again & kRefusedEffects) && std::exchange(effects_short_, false)) effects_ready_ = 1;
    if (again & kRefusedNear) bring_back();
}

// Between frames: each image that lies in the computer's memory made again
// in the GPU's own, its picture copied across (depth cleared, as the game does
// each frame), the old one gone before the next. What finds no room stays
// where it is, and is told to the host as left out again.
void VulkanRenderer::bring_back() {
    const auto away = [](const Target& t) { return t.image && t.away; };
    const MayRefuse may(may_refuse_), own(own_only_);
    end_pass(EndWhy::Scale);
    record();
    submit();
    wait_idle();
    drop_spare_targets();  // (one of them would be taken for the new one)
    // Made again by the next frame, at worst there again.
    for (const std::span<Target> images : {std::span<Target>(smaa_images_), std::span<Target>(fsr_images_)})
        if (std::ranges::any_of(images, away))
            for (Target& t : images) drop_target(t);
    for (Target& t : soft_images_)
        if (away(t)) drop_target(t);
    for (Target* t : {&upload_scratch_, &shadow_moved_, &whole_depth_})
        if (away(*t) && (t != &whole_depth_ || !whole_depth_on_)) drop_target(*t);
    bool moved = false, left = false;
    const auto back = [&](Target& t) {
        if (!away(t) || left) return;  // (one refused: so would the next be, each with a wait)
        Target n = create_image(t.format, t.usage, t.aspect, t.width, t.height);
        if (!n.image) return void(left = true);
        n.sx = t.sx, n.sy = t.sy, n.own_scale = t.own_scale;
        record();
        copy_scaled(t, n);
        submit();
        wait_idle();
        drop_target(t);
        t = n;
        moved = true;
    };
    for (Target& t : color_) back(t);
    back(depth_);
    for (auto& [id, t] : render_targets_) back(t);
    for (auto& [id, t] : depth_targets_) back(t);
    if (left) g_left_out |= kRefusedNear;
    if (!moved) return;
    std::fprintf(stderr, "qilin: %s has room again: images in the computer's memory are back in its own%s\n", device_name_.c_str(), left ? " (some)" : "");
    all_sets_anew();
}

Image VulkanRenderer::read(Target& t, bool full) {
    readback_frame_ = frames_;
    // The read-back buffer, kept and grown to the largest image read. (No
    // memory for that: a smaller one, and the image a part at a time.)
    const VkDeviceSize row = VkDeviceSize(t.width) * 4, bytes = row * t.height;
    if (bytes > readback_size_) {
        if (readback_) drop_readback();
        for (VkDeviceSize size = std::max(bytes, VkDeviceSize(config_.width) * config_.height * 4);; size = std::max(row, size / 4)) {
            readback_size_ = size;
            VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
            info.size = readback_size_;
            info.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
            info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
            check(vkCreateBuffer(device_, &info, nullptr, &readback_), "vkCreateBuffer");
            VkMemoryRequirements req{};
            vkGetBufferMemoryRequirements(device_, readback_, &req);
            VkMemoryAllocateInfo alloc{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
            // Cached memory where there is some: the CPU reads this buffer, and
            // memory that is only host-visible is write-combined on desktop GPUs,
            // where every read goes over the bus uncached. Reading a 3200x1440
            // frame from it took 2 s on a GTX 1080 Ti (in GBTGhoulies).
            const VkMemoryPropertyFlags visible = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
            uint32_t type = UINT32_MAX;
            for (uint32_t i = 0; i < memory_.memoryTypeCount && type == UINT32_MAX; ++i)
                if ((req.memoryTypeBits & (1u << i)) &&
                    (memory_.memoryTypes[i].propertyFlags & (visible | VK_MEMORY_PROPERTY_HOST_CACHED_BIT)) == (visible | VK_MEMORY_PROPERTY_HOST_CACHED_BIT))
                    type = i;
            if (type == UINT32_MAX) type = memory_type(req.memoryTypeBits, visible);
            alloc.allocationSize = req.size;
            alloc.memoryTypeIndex = type;
            VkResult got = vkAllocateMemory(device_, &alloc, nullptr, &readback_memory_);
            for (uint32_t i = 0; i < memory_.memoryTypeCount && ran_out(got); ++i) {
                if (i == type || !(req.memoryTypeBits & (1u << i)) || (memory_.memoryTypes[i].propertyFlags & (visible | VK_MEMORY_PROPERTY_PROTECTED_BIT | VK_MEMORY_PROPERTY_DEVICE_COHERENT_BIT_AMD)) != visible) continue;
                alloc.memoryTypeIndex = i;
                got = vkAllocateMemory(device_, &alloc, nullptr, &readback_memory_);
            }
            if (ran_out(got) && (may_refuse_ || size > row)) {
                vkDestroyBuffer(device_, readback_, nullptr);
                readback_ = VK_NULL_HANDLE, readback_memory_ = VK_NULL_HANDLE, readback_size_ = 0;
                if (may_refuse_) return {};
                continue;
            }
            check(got, "vkAllocateMemory");
            check(vkBindBufferMemory(device_, readback_, readback_memory_, 0), "vkBindBufferMemory");
            break;
        }
    }
    end_pass(EndWhy::Read);
    const VkImageLayout before = t.layout;
    std::vector<uint8_t> host;
    const uint32_t most = uint32_t(std::min<VkDeviceSize>(readback_size_ / row, t.height));
    for (uint32_t y = 0; y < t.height; y += most) {  // (once, but for the smaller buffer)
        const uint32_t rows = std::min(most, t.height - y);
        record();
        transition(t, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        VkBufferImageCopy region{};
        region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.imageOffset = {0, int32_t(y), 0};
        region.imageExtent = {t.width, rows, 1};
        vkCmdCopyImageToBuffer(cmd_, t.image, t.layout, readback_, 1, &region);
        // The fence says the copy is done, not that the CPU sees what it wrote.
        VkMemoryBarrier2 seen{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
        seen.srcStageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
        seen.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
        seen.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT;
        seen.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
        VkDependencyInfo to_host{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        to_host.memoryBarrierCount = 1;
        to_host.pMemoryBarriers = &seen;
        vkCmdPipelineBarrier2(cmd_, &to_host);
        if (y + rows == t.height && before == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) transition(t, before);
        submit();
        wait_idle();

        // Out of the mapping in one sequential copy, then worked on in ordinary
        // memory: if the buffer had to be uncached, strided byte reads from it
        // would each be a trip over the bus.
        if (host.empty()) host.resize(size_t(bytes));
        void* mapped = nullptr;
        check(vkMapMemory(device_, readback_memory_, 0, row * rows, 0, &mapped), "vkMapMemory");
        std::memcpy(host.data() + size_t(row) * y, mapped, size_t(row) * rows);
        vkUnmapMemory(device_, readback_memory_);
    }
    const uint8_t* bgra = host.data();
    // The frame buffers' BGRA, or RGBA (FSR's and SMAA's images, and a
    // window's R8G8B8A8 or A8B8G8R8 images read by read_presented).
    const int r = red_byte(t.format) == 0 ? 0 : 2, b = 2 - r;

    Image out;
    if (full) {  // as rendered
        out.width = t.width, out.height = t.height;
        out.rgba.resize(size_t(out.width) * out.height * 4);
        for (size_t i = 0; i < size_t(t.width) * t.height; ++i)
            out.rgba[i * 4] = bgra[i * 4 + r], out.rgba[i * 4 + 1] = bgra[i * 4 + 1], out.rgba[i * 4 + 2] = bgra[i * 4 + b], out.rgba[i * 4 + 3] = bgra[i * 4 + 3];
        return out;
    }
    // At the game's size: each pixel the average of the sx × sy it became.
    out.width = t.width / t.sx;
    out.height = t.height / t.sy;
    out.rgba.resize(size_t(out.width) * out.height * 4);
    const uint32_t n = t.sx * t.sy;
    for (uint32_t y = 0; y < out.height; ++y)
        for (uint32_t x = 0; x < out.width; ++x) {
            uint32_t sum[4] = {};
            for (uint32_t j = 0; j < t.sy; ++j) {
                const uint8_t* p = bgra + (size_t(y * t.sy + j) * t.width + size_t(x) * t.sx) * 4;
                for (uint32_t i = 0; i < t.sx; ++i, p += 4) sum[0] += p[r], sum[1] += p[1], sum[2] += p[b], sum[3] += p[3];
            }
            uint8_t* o = &out.rgba[(size_t(y) * out.width + x) * 4];
            for (int k = 0; k < 4; ++k) o[k] = uint8_t((sum[k] + n / 2) / n);
        }
    return out;
}


// ---------------------------------------------------------------- drawing
constexpr uint32_t kSamplers = 4;
// A primitive's topology, and the class a pipeline is made for: the list of
// its kind (points, lines or triangles). Vulkan 1.3 sets the topology itself
// at the draw (VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY) within the pipeline's
// class, so a strip and a list share a pipeline and switch with no pipeline
// bound again (16% of the race's pipeline changes differed only so).
constexpr VkPrimitiveTopology kTopology[] = {VK_PRIMITIVE_TOPOLOGY_POINT_LIST, VK_PRIMITIVE_TOPOLOGY_LINE_LIST, VK_PRIMITIVE_TOPOLOGY_LINE_STRIP,
                                             VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP};
constexpr uint8_t topology_class(Primitive p) {
    return p == Primitive::LineStrip ? uint8_t(Primitive::Lines) : p == Primitive::TriangleStrip ? uint8_t(Primitive::Triangles) : uint8_t(p);
}
// The vertex planes' indices: the arena's, then each slot's own. A plane
// is (arena + kSlots * kSlotVertices) vec4s, made only for the attributes
// drawn with (14 in this game). The arena was 524,288 vertices, Simpsons-
// RoadRage's, where this is from; in this game's mansion the scenery and
// the characters it keeps drawing need more, and with only runs drawn in
// more than one frame let in (d3d.cpp's stream_from_arena) 1,048,576 hold
// them: the self test's slowest 1% of frames went from 31 to 19 ms, its
// 1% low from 32 to 51 fps, with 1,500 runs a frame converted for their
// draw alone before and about 50 after. That is 24 MB a plane (336 MB, 235
// with the smaller arena), so the larger arena is for GPUs with 4 GB of
// device memory or more; the rest keep 524,288. A slot has 262,144 for
// draws' own vertices (Simpsons' 65,536 took 8,000 extra submissions in
// the self test). A run that finds no room is converted for its draw
// alone, which draws the same pixels. Every index stays far below the
// 2^24 that some GPUs' vertex fetch is limited to.
// These are how far the planes can grow, not what they take: made whole, 16
// planes with the largest arena were 738 MB from the start, of which the
// title, the book and the menus wrote a tenth (VulkanRenderer::Segment).
constexpr uint32_t kArenaVerticesHuge = 1u << 21, kArenaVerticesLarge = 1u << 20, kArenaVerticesSmall = 1u << 19, kSlotVertices = 1u << 18;
// The attributes this game draws with, and how many of the largest arena's
// segments a scene of the mansion fills in its first two frames.
constexpr uint32_t kSceneAttributes = 14, kSceneSegments = 8;
// (A card sold with 4 or 8 GB can say somewhat less: AMD's keep the 256 MB the
// CPU sees as a heap of its own, so 3.75 and 7.75.)
constexpr VkDeviceSize kLargeArenaMemory = 7ull << 29, kHugeArenaMemory = 7ull << 30;

void VulkanRenderer::create_draw_objects() {
    // Set 0: the uniforms, each block for its own stage only (V3DV writes a
    // stage's uniform stream again at the next draw for each stage a newly
    // bound set's layout names). Set 1: the textures, the fragment stage's.
    {
        VkDescriptorSetLayoutBinding b[2]{};
        for (uint32_t i = 0; i < 2; ++i) {
            b[i].binding = i;
            b[i].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
            b[i].descriptorCount = 1;
            b[i].stageFlags = i == 0 ? VK_SHADER_STAGE_VERTEX_BIT : VK_SHADER_STAGE_FRAGMENT_BIT;
        }
        VkDescriptorSetLayoutCreateInfo sl{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        sl.bindingCount = 2;
        sl.pBindings = b;
        check(vkCreateDescriptorSetLayout(device_, &sl, nullptr, &set_layout_), "vkCreateDescriptorSetLayout");
    }
    {
        VkDescriptorSetLayoutBinding b[kSamplers]{};
        for (uint32_t i = 0; i < kSamplers; ++i) {
            b[i].binding = i;
            b[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            b[i].descriptorCount = 1;
            b[i].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
        }
        VkDescriptorSetLayoutCreateInfo sl{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        sl.bindingCount = kSamplers;
        sl.pBindings = b;
        check(vkCreateDescriptorSetLayout(device_, &sl, nullptr, &texture_set_layout_), "vkCreateDescriptorSetLayout");
    }
    const VkDescriptorSetLayout layouts[2] = {set_layout_, texture_set_layout_};
    VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pl.setLayoutCount = 2;
    pl.pSetLayouts = layouts;
    check(vkCreatePipelineLayout(device_, &pl, nullptr, &pipeline_layout_), "vkCreatePipelineLayout");

    // Each slot's pool now holds only the presentation passes' sets (the
    // gamma pass, SMAA's three, FSR's two) and the depth-packing passes'.
    {
        constexpr uint32_t sets = 256;
        const VkDescriptorPoolSize sizes[2] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 3 * sets},
                                               {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 8}};  // FSR's, two a frame
        VkDescriptorPoolCreateInfo dp{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        dp.maxSets = sets;
        dp.poolSizeCount = 2;
        dp.pPoolSizes = sizes;
        for (Slot& slot : slots_) check(vkCreateDescriptorPool(device_, &dp, nullptr, &slot.pool), "vkCreateDescriptorPool");
    }
    {
        const VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 4 * kSlots};
        VkDescriptorPoolCreateInfo dp{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        dp.maxSets = 2 * kSlots;
        dp.poolSizeCount = 1;
        dp.pPoolSizes = &size;
        check(vkCreateDescriptorPool(device_, &dp, nullptr, &uniform_pool_), "vkCreateDescriptorPool");
    }
    // The texture sets' pools and how many the map keeps (Config::descriptor_sets).
    texture_pool_sets_ = std::clamp(config_.descriptor_sets / 8, 16u, 1024u);
    texture_set_cap_ = std::max(32u, config_.descriptor_sets / 2);

    VkPhysicalDeviceProperties props{};
    vkGetPhysicalDeviceProperties(gpu_, &props);
    uniform_align_ = std::max<VkDeviceSize>(16, props.limits.minUniformBufferOffsetAlignment);
    for (Slot& slot : slots_) {
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        ai.descriptorPool = uniform_pool_;
        ai.descriptorSetCount = 1;
        ai.pSetLayouts = &set_layout_;
        check(vkAllocateDescriptorSets(device_, &ai, &slot.uniform_set), "vkAllocateDescriptorSets");
        make_ring(slot, kRingBytes);
        make_near(slot);
    }
    VkPhysicalDeviceMemoryBudgetPropertiesEXT budget{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT};
    if (memory_budget_) {
        VkPhysicalDeviceMemoryProperties2 now{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2};
        now.pNext = &budget;
        vkGetPhysicalDeviceMemoryProperties2(gpu_, &now);
    }
    VkDeviceSize device_memory = 0;
    for (uint32_t i = 0; i < memory_.memoryHeapCount; ++i) {
        if (!(memory_.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)) continue;
        // Counted as what is left of it where other programs have over half.
        VkDeviceSize bytes = memory_.memoryHeaps[i].size;
        if (memory_budget_ && budget.heapBudget[i] < bytes / 2) bytes = budget.heapBudget[i];
        device_memory = std::max(device_memory, bytes);
    }
    // A target's worth of spares for each 64th of it (kSpareTargets).
    spare_bytes_ = std::clamp<VkDeviceSize>(device_memory / 64, VkDeviceSize(32) << 20, VkDeviceSize(256) << 20);
    // (An integrated GPU's "own" memory is the computer's: the largest arena
    // took 740 MB of it there, however little the game had left.)
    const bool integrated = props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU;
    arena_vertices_ = device_memory >= kHugeArenaMemory && !integrated ? kArenaVerticesHuge
                      : device_memory >= kLargeArenaMemory ? kArenaVerticesLarge
                                                           : kArenaVerticesSmall;
    arena_free_ = {{0u, arena_vertices_}};
    // (Room is taken from the lowest vertices up, and a scene of the mansion fills half the largest arena's
    // segments: those past that are drawn from the computer's memory, so no more of the card's goes on them.)
    if (card_memory_) card_vertices_.resize(arena_vertices_ / 2);
    // QILIN_GPU_STATS: the GPU's time by timestamps, where its queue has them.
    if (stats_.on) {
        uint32_t n = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(gpu_, &n, nullptr);
        std::vector<VkQueueFamilyProperties> families(n);
        vkGetPhysicalDeviceQueueFamilyProperties(gpu_, &n, families.data());
        VkPhysicalDeviceProperties gp{};
        vkGetPhysicalDeviceProperties(gpu_, &gp);
        if (queue_family_ < n && families[queue_family_].timestampValidBits >= 32 && gp.limits.timestampPeriod > 0) {
            VkQueryPoolCreateInfo qi{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
            qi.queryType = VK_QUERY_TYPE_TIMESTAMP;
            qi.queryCount = kSlots * kTimes;
            check(vkCreateQueryPool(device_, &qi, nullptr, &times_), "vkCreateQueryPool");
            tick_ns_ = gp.limits.timestampPeriod;
        }
    }
    use_slot(0);
}

// The arena's first two segments and each slot's first, made now, not at the
// first draw that wants them, for the attributes this game draws with (the
// first 14): its first frames made 14 whole planes, each a GPU allocation and
// its pages touched (a 34 ms frame). A builder's thread makes them while the
// game goes to its first frame; without one, this thread does.
void VulkanRenderer::first_segments() {
    std::vector<uint32_t> first{arena_vertices_ / kSegment, 0, 1};
    for (uint32_t i = 1; i < slot_count_; ++i) first.push_back(arena_vertices_ / kSegment + 2 * i);
    arena_ahead_ = 1;
    if (builder_.most) {
        ask_builder(segments_task(std::move(first), (1u << kSceneAttributes) - 1));
        return;
    }
    for (const uint32_t i : first)
        for (uint32_t a = 0; a < kSceneAttributes; ++a) make_segment(a, i, true);
}

void VulkanRenderer::make_ring(Slot& slot, VkDeviceSize bytes) {
    VkBuffer ring = VK_NULL_HANDLE;
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size = bytes;
    bi.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT |
               VK_BUFFER_USAGE_TRANSFER_SRC_BIT;  // also texels on their way to an image
    bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    const VkResult buffer = vkCreateBuffer(device_, &bi, nullptr, &ring);
    const bool larger = slot.ring != VK_NULL_HANDLE;
    if (!(larger && ran_out(buffer))) check(buffer, "vkCreateBuffer");
    Mapped m;
    if (buffer == VK_SUCCESS) {
        VkMemoryRequirements req{};
        vkGetBufferMemoryRequirements(device_, ring, &req);
        m = mapped_memory(req, memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT), !larger);
    }
    if (!m.memory) {
        if (!larger) fatal("the memory for a frame's vertices", VK_ERROR_OUT_OF_HOST_MEMORY);
        // No memory for a larger one: the slot keeps its own, and submits
        // more often (ring_room, which asks for the larger one again then).
        if (ring) vkDestroyBuffer(device_, ring, nullptr);
        ring_wanted_ = 0;
        return;
    }
    if (slot.ring) vkDestroyBuffer(device_, slot.ring, nullptr), vkFreeMemory(device_, slot.ring_memory, nullptr);
    slot.ring = ring, slot.ring_memory = m.memory;
    check(vkBindBufferMemory(device_, slot.ring, slot.ring_memory, 0), "vkBindBufferMemory");
    slot.ring_mapped = m.at;
    slot.ring_size = bytes;
    point_uniform_set(slot.uniform_set, slot.ring);
    // FSR 3's object motion reads the ring through a set of its own: left
    // with the old ring, its draws read freed memory once a busy scene had
    // made the ring larger, and the GPU was lost.
    if (const size_t i = size_t(&slot - &slots_[0]); i < motion_sets_.size() && motion_sets_[i]) {
        point_motion_set(uint32_t(i));
        if (!slot.near_mapped && motion_sets_[i + kSlots]) point_motion_set(uint32_t(i + kSlots));
    }
}

// Set 0 at a buffer: both blocks, by dynamic offsets.
void VulkanRenderer::point_uniform_set(VkDescriptorSet set, VkBuffer buffer) {
    const VkDescriptorBufferInfo ub[2] = {{buffer, 0, nv2a::kVsUniformVec4s * 16}, {buffer, 0, nv2a::kFsUniformVec4s * 16}};
    VkWriteDescriptorSet writes[2]{};
    for (uint32_t i = 0; i < 2; ++i) {
        writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[i].dstSet = set;
        writes[i].dstBinding = i;
        writes[i].descriptorCount = 1;
        writes[i].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
        writes[i].pBufferInfo = &ub[i];
    }
    vkUpdateDescriptorSets(device_, 2, writes, 0, nullptr);
}

// A slot's uniforms in the GPU's own memory where the CPU can write some of it
// (a window of 256 MB or so without resizable BAR, of which they take little).
// With none, or none left, they stay in the ring, as where the ring is in the
// GPU's own already. Only written by the CPU, never read (it may be
// write-combined) and never written by the GPU.
constexpr VkDeviceSize kNearBytes = 8ull << 20;  // a slot's
void VulkanRenderer::make_near(Slot& slot) {
    if (!card_memory_) return;
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size = kNearBytes;
    bi.usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
    bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    VkBuffer buffer = VK_NULL_HANDLE;
    if (vkCreateBuffer(device_, &bi, nullptr, &buffer) != VK_SUCCESS) return;
    VkMemoryRequirements req{};
    vkGetBufferMemoryRequirements(device_, buffer, &req);
    constexpr VkMemoryPropertyFlags visible = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    constexpr VkMemoryPropertyFlags own = visible | VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    VkMemoryAllocateInfo alloc{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    alloc.allocationSize = req.size, alloc.memoryTypeIndex = UINT32_MAX;
    // (Exactly these, or with the CPU's cache: not a vendor's special kinds, slower to read.)
    if (!(memory_.memoryTypes[memory_type(req.memoryTypeBits, visible)].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT))
        for (uint32_t i = 0; i < memory_.memoryTypeCount && alloc.memoryTypeIndex == UINT32_MAX; ++i)
            if ((req.memoryTypeBits >> i & 1) && (memory_.memoryTypes[i].propertyFlags & ~VkMemoryPropertyFlags(VK_MEMORY_PROPERTY_HOST_CACHED_BIT)) == own)
                alloc.memoryTypeIndex = i;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    void* mapped = nullptr;
    if (alloc.memoryTypeIndex == UINT32_MAX || vkAllocateMemory(device_, &alloc, nullptr, &memory) != VK_SUCCESS) {
        vkDestroyBuffer(device_, buffer, nullptr);
        return;
    }
    if (vkBindBufferMemory(device_, buffer, memory, 0) != VK_SUCCESS || vkMapMemory(device_, memory, 0, VK_WHOLE_SIZE, 0, &mapped) != VK_SUCCESS) {
        vkDestroyBuffer(device_, buffer, nullptr);
        vkFreeMemory(device_, memory, nullptr);
        return;
    }
    slot.near_buffer = buffer, slot.near_memory = memory;
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool = uniform_pool_;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &set_layout_;
    check(vkAllocateDescriptorSets(device_, &ai, &slot.near_set), "vkAllocateDescriptorSets");
    point_uniform_set(slot.near_set, buffer);
    slot.near_mapped = static_cast<uint8_t*>(mapped);
}

// A segment's copy in the GPU's own memory (Segment::card), four to an
// allocation as the segments are; null where there is no room. Under block_lock_.
VkBuffer VulkanRenderer::make_card_segment() {
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size = VkDeviceSize(kSegment) * 16;
    bi.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    VkBuffer buffer = VK_NULL_HANDLE;
    if (vkCreateBuffer(device_, &bi, nullptr, &buffer) != VK_SUCCESS) return VK_NULL_HANDLE;
    VkMemoryRequirements req{};
    vkGetBufferMemoryRequirements(device_, buffer, &req);
    const VkDeviceSize apart = (req.size + req.alignment - 1) / req.alignment * req.alignment;
    if (!card_left_) {
        VkMemoryAllocateInfo alloc{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        alloc.allocationSize = apart * kSegmentsABlock, alloc.memoryTypeIndex = UINT32_MAX;
        for (uint32_t i = 0; i < memory_.memoryTypeCount && alloc.memoryTypeIndex == UINT32_MAX; ++i)
            if ((req.memoryTypeBits >> i & 1) && memory_.memoryTypes[i].propertyFlags == VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) alloc.memoryTypeIndex = i;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        if (alloc.memoryTypeIndex != UINT32_MAX && vkAllocateMemory(device_, &alloc, nullptr, &memory) == VK_SUCCESS)
            card_blocks_.push_back(memory), card_left_ = kSegmentsABlock;
    }
    if (card_left_ && vkBindBufferMemory(device_, buffer, card_blocks_.back(), apart * (kSegmentsABlock - card_left_)) == VK_SUCCESS) {
        --card_left_;
        return buffer;
    }
    vkDestroyBuffer(device_, buffer, nullptr);
    return VK_NULL_HANDLE;
}

// The buffer `count` of the arena's vertices from `at` are drawn from: the
// copy, with what it doesn't hold of them yet copied now, or the segment
// itself where there is none. (Draws of parts of one mesh start at vertices of
// their own, and overlap: a vertex is copied once, as draws in flight may be
// reading it.)
VkBuffer VulkanRenderer::card_vertices(const Segment& s, uint32_t attribute, uint32_t at, uint32_t count) {
    if (!s.card || size_t(at) + count > card_vertices_.size()) return s.buffer;
    const uint16_t bit = uint16_t(1u << attribute);
    CardVertex& known = card_vertices_[at];
    if (count <= known.vertices && (known.attributes & bit)) return s.card;
    if (count > known.vertices) known.attributes = 0;
    known.vertices = count, known.attributes |= bit;
    const VkDeviceSize start = VkDeviceSize(at / kSegment) * kSegment;
    for (size_t i = at, end = size_t(at) + count; i < end;) {
        if (card_vertices_[i].held & bit) {
            ++i;
            continue;
        }
        const size_t from = i;
        for (; i < end && !(card_vertices_[i].held & bit); ++i) card_vertices_[i].held |= bit;
        const VkBufferCopy region{(from - start) * 16, (from - start) * 16, (i - from) * 16};
        vkCmdCopyBuffer(upload_commands(), s.buffer, s.card, 1, &region);
        card_copies_ = true;
        ++counts_.arena_copies;
        if (stats_.on) stats_.arena_copied += region.size;
    }
    return s.card;
}

// Memory for the next segments: device-local memory the CPU can write where
// the GPU has it (integrated GPUs, Apple's, the Raspberry Pi's, resizable
// BAR), else host memory, which the GPU reads as it reads the ring.
VulkanRenderer::SegmentBlock VulkanRenderer::make_segment_block(uint32_t types, VkDeviceSize apart, bool waits) {
    const VkMemoryPropertyFlags visible = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    uint32_t type = UINT32_MAX;
    for (uint32_t i = 0; i < memory_.memoryTypeCount && type == UINT32_MAX; ++i) {
        const VkMemoryPropertyFlags f = memory_.memoryTypes[i].propertyFlags;
        const VkDeviceSize heap = memory_.memoryHeaps[memory_.memoryTypes[i].heapIndex].size;
        if ((types & (1u << i)) && (f & (visible | VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) == (visible | VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) &&
            heap >= (VkDeviceSize(256) << 20))  // at least 256 MB of it, not a small window
            type = i;
    }
    // (Device-local memory the CPU writes can be a small window that runs
    // out: then host memory. And where that is short, room for one alone.)
    if (type == UINT32_MAX) type = memory_type(types, visible);
    SegmentBlock b;
    for (const uint32_t segments : {kSegmentsABlock, 1u}) {
        VkMemoryRequirements req{};
        req.size = apart * segments, req.memoryTypeBits = types;
        const Mapped m = mapped_memory(req, type, waits && segments == 1);
        if (!m.memory) continue;
        b.memory = m.memory, b.mapped = m.at, b.segments = segments;
        b.on_card = memory_.memoryTypes[m.type].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
        break;
    }
    return b;
}

// An attribute's vertices of one segment, made when first wanted.
const VulkanRenderer::Segment* VulkanRenderer::make_segment(uint32_t attribute, uint32_t index, bool waits) {
    // (Not at every draw again: a scene has thousands.)
    const auto now = [] { return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); };
    const auto refused = [&]() -> const Segment* {
        if (!segments_refused_.exchange(now()))
            std::fprintf(stderr, "qilin: %s has no memory for more vertices: they go to it anew with each draw, slower, until there is some (said once)\n", device_name_.c_str());
        return nullptr;
    };
    if (const int64_t last = segments_refused_.load(); last && now() - last < 1000) return nullptr;
    Segment& p = planes_[attribute][index];
    std::lock_guard<std::mutex> hold(p.making);
    if (p.mapped.load(std::memory_order_relaxed)) return &p;  // (another thread's just now)
    const VkDeviceSize bytes = VkDeviceSize(kSegment) * 16;
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size = bytes;
    bi.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    const VkResult buffer = vkCreateBuffer(device_, &bi, nullptr, &p.buffer);
    if (ran_out(buffer)) return p.buffer = VK_NULL_HANDLE, refused();
    check(buffer, "vkCreateBuffer");
    VkMemoryRequirements req{};
    vkGetBufferMemoryRequirements(device_, p.buffer, &req);
    // Its place in the last block, or in a new one. (Every segment's buffer is
    // made alike, so one's requirements are the next one's.)
    const VkDeviceSize apart = (req.size + req.alignment - 1) / req.alignment * req.alignment;
    uint8_t* mapped = nullptr;
    {
        std::lock_guard<std::mutex> place(block_lock_);
        if (!block_left_) {
            const SegmentBlock made = make_segment_block(req.memoryTypeBits, apart, waits);
            if (!made.memory) {
                vkDestroyBuffer(device_, p.buffer, nullptr);
                p.buffer = VK_NULL_HANDLE;
                return refused();
            }
            segment_blocks_.push_back(made);
            block_left_ = made.segments;
        }
        const SegmentBlock& b = segment_blocks_.back();
        const VkDeviceSize at = apart * (b.segments - block_left_--);
        check(vkBindBufferMemory(device_, p.buffer, b.memory, at), "vkBindBufferMemory");
        mapped = b.mapped + at;
        if (!b.on_card && size_t(index) * kSegment < card_vertices_.size()) p.card = make_card_segment();
    }
    // Its pages touched now, not as the vertices go in (a fault for each
    // page then, mid-frame).
    std::memset(mapped, 0, size_t(bytes));
    p.mapped.store(mapped, std::memory_order_release);
    ++segments_made_;
    return &p;
}

// The segments that will be wanted next, made on a builder's thread before
// a frame is filled with vertices that need them: the arena's after the one it
// is filling, and the slots' second ones once a submission has used most of its first.
// With the largest arena those a scene fills at once are made as soon as
// vertices are kept, while the opening is up: a scene's second frame goes
// through six of the arena's, and the game's thread made them itself, for 14
// attributes each (20 ms and more).
void VulkanRenderer::segments_ahead() {
    if (!builder_.most) return;  // (made as they're wanted)
    const uint32_t arena = arena_vertices_ / kSegment, top = arena_top_.load();
    const bool large = arena_vertices_ == kArenaVerticesHuge && top;
    const bool scene = large && arena_ahead_ < kSceneSegments - 1;
    std::vector<uint32_t> wanted;
    const uint32_t next = std::min(std::max(top / kSegment + 1, scene ? kSceneSegments - 1 : 0u), arena - 1);
    if (top && next > arena_ahead_) {
        for (uint32_t i = scene ? arena_ahead_ + 1 : std::max(arena_ahead_ + 1, next - 1); i <= next; ++i) wanted.push_back(i);
        arena_ahead_ = next;
    }
    if (!slots_ahead_ && (large || slot_top_ > kSegment / 2)) {
        slots_ahead_ = true;
        for (uint32_t i = 0; i < slot_count_; ++i) wanted.push_back(arena + 2 * i + 1);
    }
    if (!wanted.empty()) ask_builder(segments_task(std::move(wanted), plane_inputs_.load() | (scene ? (1u << kSceneAttributes) - 1 : 0u)));
}

// One of these segments, then the rest as a task behind what else is asked
// for by then: a draw's pipeline waits for one at the most, and only one
// thread is at them (several held each other up in the driver, and the
// game's thread with them).
std::shared_ptr<VulkanRenderer::Build> VulkanRenderer::segments_task(std::vector<uint32_t> wanted, uint32_t inputs) {
    auto b = std::make_shared<Build>();
    b->ahead = true;
    b->how = [this, wanted, inputs]() -> VkPipeline {
        for (uint32_t m = inputs; m; m &= m - 1) (void)segment(uint32_t(std::countr_zero(m)), wanted.front() * kSegment, false);
        if (wanted.size() > 1) {
            const auto rest = segments_task({wanted.begin() + 1, wanted.end()}, inputs);
            std::lock_guard<std::mutex> hold(builder_.lock);
            builder_.queue.push_back(rest);  // (this thread looks there next)
        }
        return VK_NULL_HANDLE;
    };
    return b;
}

void VulkanRenderer::print_memory() const {
    auto of = [](const Target& t) {  // (its texels: what the driver adds isn't in it)
        if (!t.image) return VkDeviceSize(0);
        const VkDeviceSize texel = t.format == VK_FORMAT_R8_UNORM ? 1 : t.format == VK_FORMAT_R8G8_UNORM ? 2 : t.format == VK_FORMAT_D32_SFLOAT_S8_UINT ? 5 : 4;
        return VkDeviceSize(t.width) * t.height * texel;
    };
    VkDeviceSize frames = of(depth_), targets = 0, spare = 0, passes = of(upload_scratch_), blocks = 0, blocks_free = 0, planes = 0, copies = 0, rings = 0;
    for (const Target& t : color_) frames += of(t);
    for (const auto& [id, t] : render_targets_) targets += of(t);
    for (const auto& [id, t] : depth_targets_) targets += of(t);
    for (const Target& t : spare_targets_) spare += of(t);
    for (const Target& t : fsr_images_) passes += of(t);
    for (const Target& t : smaa_images_) passes += of(t);
    for (const Target& t : soft_images_) passes += of(t);
    for (const Target* t : {&shadow_masks_[0], &shadow_masks_[1], &shadow_moved_, &fg_hudless_, &fg_with_hud_, &fg_out_, &whole_depth_}) passes += of(*t);
    for (const PoolBlock& b : texture_blocks_) {
        if (!b.memory) continue;
        blocks += kPoolBlock;
        for (const auto& [at, bytes] : b.free) blocks_free += bytes;
    }
    size_t own = 0;
    for (const auto& [id, t] : textures_) own += !t.pooled;
    for (const auto& plane : planes_)
        for (const Segment& p : plane) planes += p.mapped.load(std::memory_order_acquire) ? VkDeviceSize(kSegment) * (p.card ? 32 : 16) : 0;
    for (const Slot& sl : slots_) rings += sl.ring_size + (sl.near_mapped ? VkDeviceSize(8) << 20 : 0);
    for (const auto& [id, u] : unpacked_) copies += u.packed.size();
    const auto mb = [](VkDeviceSize bytes) { return double(bytes) / 1e6; };
    std::fprintf(stderr, "qilin: gpu stats: memory in MB: frame buffers and depth %.1f, targets %.1f, spare targets %.1f, passes' images %.1f, vertex planes %.1f, "
                         "rings %.1f, texture blocks %.1f (%.1f of them free), read-back %.1f; %zu textures, %zu with memory of their own; %.1f MB of copies in main memory%s%s\n",
                 mb(frames), mb(targets), mb(spare), mb(passes), mb(planes), mb(rings), mb(blocks), mb(blocks_free), mb(readback_size_),
                 textures_.size(), own, mb(copies), memory_budget_ ? "; " : "", memory_text().c_str());
}

bool VulkanRenderer::arena_alloc(uint32_t vertices, uint32_t* first) {
    if (!vertices || vertices > kSegment) return false;
    std::lock_guard<std::mutex> hold(arena_lock_);
    for (auto it = arena_free_.begin(); it != arena_free_.end(); ++it) {
        const uint32_t from = it->first, end = it->first + it->second;
        const uint32_t at = from % kSegment + vertices > kSegment ? (from / kSegment + 1) * kSegment : from;  // within one segment
        if (at >= end || end - at < vertices) continue;
        arena_free_.erase(it);
        if (at > from) arena_free_[from] = at - from;
        if (at + vertices < end) arena_free_[at + vertices] = end - at - vertices;
        *first = at;
        if (at + vertices > arena_top_.load()) arena_top_ = at + vertices;
        arena_used_ += vertices;
        counts_.arena_peak = std::max(counts_.arena_peak, arena_used_);
        return true;
    }
    return false;
}

float* VulkanRenderer::arena_attribute(uint32_t attribute, uint32_t first) {
    if (attribute >= 16 || first >= arena_vertices_) fatal("a vertex attribute outside the arena", VK_ERROR_OUT_OF_DEVICE_MEMORY);
    if (!(plane_inputs_.load() >> attribute & 1)) plane_inputs_ |= 1u << attribute;
    const Segment* const s = segment(attribute, first, false);
    return s ? reinterpret_cast<float*>(s->mapped.load() + size_t(first % kSegment) * 16) : nullptr;
}

// Given back now, but usable only once what was recorded so far has run:
// with this submission, after its fence (retire).
void VulkanRenderer::arena_free(uint32_t first, uint32_t vertices) {
    if (vertices) arena_freed_.push_back({first, vertices});
    for (size_t i = first, end = std::min(size_t(first) + vertices, card_vertices_.size()); i < end; ++i) card_vertices_[i] = {};
}

void VulkanRenderer::arena_release(uint32_t first, uint32_t vertices) {
    arena_used_ -= vertices;
    auto next = arena_free_.lower_bound(first);
    if (next != arena_free_.begin()) {
        auto prev = std::prev(next);
        if (prev->first + prev->second == first) {
            first = prev->first, vertices += prev->second;
            arena_free_.erase(prev);
        }
    }
    if (next != arena_free_.end() && first + vertices == next->first) {
        vertices += next->second;
        arena_free_.erase(next);
    }
    arena_free_[first] = vertices;
}

void VulkanRenderer::use_slot(uint32_t i) {
    slot_ = i;
    Slot& sl = slots_[i];
    cmd_ = sl.cmd, fence_ = sl.fence, descriptor_pool_ = sl.pool;
    ring_ = sl.ring, ring_memory_ = sl.ring_memory, ring_mapped_ = sl.ring_mapped, ring_size_ = sl.ring_size;
    acquired_ = sl.acquired;
    ring_used_ = 0;
    slot_vertices_ = 0;
    near_on_ = sl.near_mapped != nullptr, near_used_ = 0;
    uniforms_mapped_ = near_on_ ? sl.near_mapped : ring_mapped_;
    for (UniformCopy& u : last_uniforms_) u.valid = false;
    for (ConstantCopy& k : last_constants_) k.valid = false;
}

// A texture set (set 1) for these views and samplers: the one made before,
// or one written now.
VkDescriptorSet VulkanRenderer::texture_set(const DescriptorKey& key) {
    if (auto hit = texture_sets_.find(key); hit != texture_sets_.end()) return hit->second;
    if (texture_sets_.size() >= texture_set_cap_) release_texture_sets();
    VkDescriptorSet set = VK_NULL_HANDLE;
    if (!free_texture_sets_.empty()) {
        set = free_texture_sets_.back();
        free_texture_sets_.pop_back();
    } else {
        if (!texture_pool_left_) {
            const VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kSamplers * texture_pool_sets_};
            VkDescriptorPoolCreateInfo dp{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
            dp.maxSets = texture_pool_sets_;
            dp.poolSizeCount = 1;
            dp.pPoolSizes = &size;
            VkDescriptorPool pool = VK_NULL_HANDLE;
            check(vkCreateDescriptorPool(device_, &dp, nullptr, &pool), "vkCreateDescriptorPool");
            texture_pools_.push_back(pool);
            texture_pool_left_ = texture_pool_sets_;
        }
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        ai.descriptorPool = texture_pools_.back();
        ai.descriptorSetCount = 1;
        ai.pSetLayouts = &texture_set_layout_;
        check(vkAllocateDescriptorSets(device_, &ai, &set), "vkAllocateDescriptorSets");  // (within the pool's counts: never fragmented, nothing is freed)
        --texture_pool_left_;
    }
    VkDescriptorImageInfo images[kSamplers]{};
    VkWriteDescriptorSet writes[kSamplers]{};
    for (uint32_t i = 0; i < kSamplers; ++i) {
        images[i] = key.views[i] ? VkDescriptorImageInfo{key.samplers[i], key.views[i], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}
                                 : VkDescriptorImageInfo{sampler(SamplerDesc{}), blank_view_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[i].dstSet = set;
        writes[i].dstBinding = i;
        writes[i].descriptorCount = 1;
        writes[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        writes[i].pImageInfo = &images[i];
    }
    vkUpdateDescriptorSets(device_, kSamplers, writes, 0, nullptr);
    texture_sets_.emplace(key, set);
    return set;
}

// The texture sets holding a view that is going, out of the map, once the
// draws that used them are recorded (from submit).
void VulkanRenderer::forget_texture_sets() {
    if ((dead_textures_.empty() && dead_targets_.empty()) || texture_sets_.empty()) return;
    std::vector<VkImageView> dead;
    for (const Texture& t : dead_textures_)
        if (t.view) dead.push_back(t.view);
    // Render and depth targets given back too (draw() samples them through
    // their views): once a spare is dropped its view is destroyed, and a new
    // view can come back with the same handle, so a set kept for the old one
    // was found for the new and drew from the freed image.
    for (const Target& t : dead_targets_)
        for (VkImageView v : {t.view, t.depth_view, t.stencil_view})
            if (v) dead.push_back(v);
    std::ranges::sort(dead);
    for (auto it = texture_sets_.begin(); it != texture_sets_.end();) {
        bool going = false;
        for (VkImageView v : it->first.views) going = going || (v && std::ranges::binary_search(dead, v));
        if (!going) {
            ++it;
            continue;
        }
        if (it->second == last_set_) last_set_ = VK_NULL_HANDLE;
        released_sets_.push_back(it->second);
        it = texture_sets_.erase(it);
    }
}

void VulkanRenderer::release_texture_sets() {
    for (const auto& [key, set] : texture_sets_) released_sets_.push_back(set);
    texture_sets_.clear();
    last_set_ = VK_NULL_HANDLE;
}

// In one-second waits, counted: a computer asleep part way through isn't the GPU's time.
VkResult VulkanRenderer::wait_a_while(VkFence fence, int seconds) const {
    VkResult done = VK_TIMEOUT;
    for (int k = 0; k < seconds && done == VK_TIMEOUT; ++k) done = vkWaitForFences(device_, 1, &fence, VK_TRUE, 1'000'000'000);
    return done;
}

void VulkanRenderer::retire(uint32_t i) {
    Slot& sl = slots_[i];
    if (sl.pending) {
        const auto t0 = std::chrono::steady_clock::now();
        VkResult done = wait_a_while(sl.fence, kGpuSilent);
        if (done == VK_TIMEOUT) {  // the window stands still meanwhile: the log says why
            std::fprintf(stderr, "qilin: %s hasn't finished a frame's work in %d seconds (its driver hangs, or the GPU is very slow or busy "
                                 "elsewhere); still waiting%s\n", device_name_.c_str(), kGpuSilent, state_text(VK_TIMEOUT).c_str());
            done = wait_a_while(sl.fence, kGpuGone - kGpuSilent);
            // For ever, as it was, the window never changed again and only the task manager ended it.
            if (done == VK_TIMEOUT)
                stop_run("Vulkan: " + device_name_ + " hasn't finished a frame's work in " + std::to_string(kGpuGone) + " seconds: its driver has hung, or another program's "
                         "overlay or recorder (Steam's, OBS's, RivaTuner's...) holds the graphics card. Start the game again; if it happens again, close those programs or "
                         "start the game with QILIN_VULKAN_LAYERS=off, and update the graphics driver");
            if (done == VK_SUCCESS) std::fprintf(stderr, "qilin: %s answered again\n", device_name_.c_str());
        }
        if (!going_ || done != VK_ERROR_DEVICE_LOST) check(done, "vkWaitForFences");  // (on a lost device nothing runs any more)
        waited(costs_.gpu_wait_ms, stats_.gpu_wait_ms, t0);
        const VkResult reset = vkResetFences(device_, 1, &sl.fence);
        if (!going_) check(reset, "vkResetFences");  // (destroyed next)
        sl.pending = false;
        if (sl.timed) {
            uint64_t t[4] = {};
            if (vkGetQueryPoolResults(device_, times_, i * kTimes, sl.timed_present ? 4 : 2, sizeof t, t, sizeof t[0], VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) {
                stats_.gpu_ms += double(t[1] - t[0]) * tick_ns_ / 1e6;
                if (sl.timed_present) stats_.present_ms += double(t[3] - t[2]) * tick_ns_ / 1e6;
            }
            if (sl.timed_early && vkGetQueryPoolResults(device_, times_, i * kTimes + 4, 2, sizeof t, t, sizeof t[0], VK_QUERY_RESULT_64_BIT) == VK_SUCCESS)
                stats_.gpu_ms += double(t[1] - t[0]) * tick_ns_ / 1e6;
            for (uint32_t k = 0; k + 1 < sl.timed_effects; k += 2)
                if (vkGetQueryPoolResults(device_, times_, i * kTimes + 6 + k, 2, sizeof t, t, sizeof t[0], VK_QUERY_RESULT_64_BIT) == VK_SUCCESS)
                    (k + 1 == sl.timed_glow ? stats_.glow_ms : stats_.occlusion_ms) += double(t[1] - t[0]) * tick_ns_ / 1e6;
            sl.timed = sl.timed_present = sl.timed_early = false;
        }
        vkResetDescriptorPool(device_, sl.pool, 0);
    }
    free_texture_sets_.insert(free_texture_sets_.end(), sl.released.begin(), sl.released.end());
    sl.released.clear();
    acquire_free_.insert(acquire_free_.end(), sl.acquire_waited.begin(), sl.acquire_waited.end());
    sl.acquire_waited.clear();
    for (Texture& t : sl.dead) {
        vkDestroyImageView(device_, t.view, nullptr);
        vkDestroyImage(device_, t.image, nullptr);
        free_texture_memory(t);
    }
    sl.dead.clear();
    for (Target& t : sl.dead_targets) {
        spare_targets_.push_back(t);
        VkDeviceSize held = 0;
        for (const Target& spare : spare_targets_) held += VkDeviceSize(spare.width) * spare.height * 4;
        while (spare_targets_.size() > 1 && (spare_targets_.size() > kSpareTargets || held > spare_bytes_)) {
            Target& oldest = spare_targets_.front();
            held -= VkDeviceSize(oldest.width) * oldest.height * 4;
            drop_target(oldest), spare_targets_.erase(spare_targets_.begin());
        }
    }
    sl.dead_targets.clear();
    for (auto& [b, m] : sl.staging) vkDestroyBuffer(device_, b, nullptr), vkFreeMemory(device_, m, nullptr);
    sl.staging.clear();
    if (!sl.arena_freed.empty()) {
        std::lock_guard<std::mutex> hold(arena_lock_);
        for (auto [o, b] : sl.arena_freed) arena_release(o, b);
    }
    sl.arena_freed.clear();
}

void VulkanRenderer::wait_idle() {
    for (uint32_t i = 0; i < kSlots; ++i) retire(i);
}

// Whether two runs of vec4s hold the same bytes: 64-bit words, four vec4s
// at a time (which the compilers vectorise), stopping at the first group
// that differs. MSVC's memcmp over the 3 KB vertex block cost more than
// the copy it saved.
bool same_vec4s(const float* a, const float* b, size_t vec4s) {
    const auto* x = reinterpret_cast<const unsigned char*>(a);
    const auto* y = reinterpret_cast<const unsigned char*>(b);
    auto differ = [&](size_t from, size_t words) {
        uint64_t d = 0;
        for (size_t k = 0; k < words; ++k) {
            uint64_t p = 0, q = 0;
            std::memcpy(&p, x + from + 8 * k, 8), std::memcpy(&q, y + from + 8 * k, 8);
            d |= p ^ q;
        }
        return d != 0;
    };
    size_t i = 0;
    for (; i + 4 <= vec4s; i += 4)
        if (differ(i * 16, 8)) return false;
    for (; i < vec4s; ++i)
        if (differ(i * 16, 2)) return false;
    return true;
}

const VulkanRenderer::ConstantsRead& VulkanRenderer::constants_read(const DrawCmd& c) {
    if (last_read_ && last_read_key_ == c.vs_key) return *last_read_;
    auto [it, fresh] = constants_read_.try_emplace(c.vs_key);
    ConstantsRead& read = it->second;
    if (fresh) {
        read.mask = vs_uniforms_read(c.vs_program);
        const auto reads = [&](uint32_t i) { return (read.mask[i / 64] >> (i % 64) & 1) != 0; };
        for (uint32_t i = 0; i < nv2a::kVsUniformVec4s;) {
            if (!reads(i)) {
                ++i;
                continue;
            }
            const uint32_t first = i++;
            while (i < nv2a::kVsUniformVec4s && reads(i)) ++i;
            read.runs.push_back({uint16_t(first), uint16_t(i - first)});
        }
    }
    last_read_key_ = c.vs_key, last_read_ = &read;
    return read;
}

// The vertex block (block 0): where the last draw's is, if every vec4 this
// draw's program reads is the same there, else copied into the ring.
uint32_t VulkanRenderer::put_vertex_uniforms(const DrawCmd& c) {
    static_assert(nv2a::kVsUniformVec4s <= 256);
    UniformCopy& u = last_uniforms_[0];
    constexpr size_t n = size_t(nv2a::kVsUniformVec4s) * 4;
    const ConstantsRead& read = constants_read(c);
    const auto& m = read.mask;
    if (u.valid && u.data.size() == n && !(m[0] & ~u.held[0]) && !(m[1] & ~u.held[1]) && !(m[2] & ~u.held[2]) && !(m[3] & ~u.held[3])) {
        const auto same = [&] {
            return std::ranges::all_of(read.runs, [&](const ConstantsRead::Run& run) {
                return same_vec4s(u.data.data() + run.first * 4, c.vs_uniforms + run.first * 4, run.count);
            });
        };
        // (Named the same: not compared.)
        const bool named = c.vs_uniforms_id && c.vs_uniforms_id == u.id;
        if (named && check_uniforms() && !same()) stop_run("QILIN_CHECK_UNIFORMS: a draw's vertex uniforms have the number of others (the renderer)");
        if (named || same()) {
            if (m == u.held) u.id = c.vs_uniforms_id;  // (all that is held is this number's too)
            return u.at;
        }
    }
    // Only the vec4s read go in (a program reads a few dozen of the 194);
    // the shader never looks at the rest.
    const uint32_t at = uint32_t(uniform_alloc(VkDeviceSize(n) * sizeof(float), nullptr));
    u.data.resize(n);
    for (const auto& [first, count] : read.runs) {
        std::memcpy(uniforms_mapped_ + at + size_t(first) * 16, c.vs_uniforms + size_t(first) * 4, size_t(count) * 16);
        std::memcpy(u.data.data() + size_t(first) * 4, c.vs_uniforms + size_t(first) * 4, size_t(count) * 16);
    }
    u.at = at, u.valid = true, u.held = m, u.id = c.vs_uniforms_id;
    return at;
}

// A uniform block into the ring, or where the same bytes already are.
uint32_t VulkanRenderer::put_uniforms(uint32_t block, const float* data, VkDeviceSize bytes, uint64_t id) {
    UniformCopy& u = last_uniforms_[block];
    const size_t n = size_t(bytes / sizeof(float));
    const bool named = u.valid && id && id == u.id;
    if (named && !check_uniforms()) return u.at;
    const bool same = u.valid && u.data.size() == n && same_vec4s(u.data.data(), data, n / 4);
    if (named && !same) stop_run("QILIN_CHECK_UNIFORMS: a draw's pixel uniforms have the number of others (the renderer)");
    u.id = id;
    return same ? u.at : store_uniforms(block, data, bytes);
}

uint32_t VulkanRenderer::store_uniforms(uint32_t block, const float* data, VkDeviceSize bytes) {
    UniformCopy& u = last_uniforms_[block];
    const size_t n = size_t(bytes / sizeof(float));
    const uint32_t at = uint32_t(uniform_alloc(bytes, data));
    // (ring_alloc may have started the ring over, forgetting both blocks: this one is valid from here.)
    u.data.resize(n);
    std::memcpy(u.data.data(), data, size_t(bytes));
    u.at = at, u.valid = true;
    return at;
}

// The work recorded so far submitted, and the recording (and the pass, if
// one was open) carried on in the next slot, which waits for its last
// submission first.
void VulkanRenderer::next_submission() {
    const bool was_open = pass_open_;
    end_pass(EndWhy::Submission);
    submit();
    record();
    if (was_open) begin_pass();
}

// Vertex indices for a draw's own vertices: the next of this slot's, else
// arena vertices given back with this submission (a draw of more than the
// slot has, or a slot's run out), else the next submission's slot. No more
// than a segment holds (draw).
uint32_t VulkanRenderer::own_vertices(uint32_t count) {
    if (slot_vertices_ % kSegment + count > kSegment) slot_vertices_ = (slot_vertices_ / kSegment + 1) * kSegment;  // within one segment
    if (slot_vertices_ + count <= kSlotVertices) {
        const uint32_t at = arena_vertices_ + slot_ * kSlotVertices + slot_vertices_;
        slot_vertices_ += count;
        return at;
    }
    if (uint32_t at = 0; arena_alloc(count, &at)) {
        arena_free(at, count);
        ++counts_.own_in_arena;
        return at;
    }
    ++counts_.room_submissions;
    next_submission();
    slot_vertices_ = count;
    return arena_vertices_ + slot_ * kSlotVertices;
}

// Space in the ring for this submission; when it's full, the work so far is
// submitted (and waited for) and the ring starts again.
VkDeviceSize VulkanRenderer::ring_alloc(VkDeviceSize bytes, VkDeviceSize align, const void* data) {
    VkDeviceSize at = (ring_used_ + align - 1) / align * align;
    if (at + bytes > ring_size_) {
        if (!next_ring(bytes)) fatal("a larger vertex ring", VK_ERROR_OUT_OF_HOST_MEMORY);
        at = 0;
    }
    if (data) std::memcpy(ring_mapped_ + at, data, size_t(bytes));
    ring_used_ = at + bytes;
    return at;
}

// Space for a uniform block: in the slot's near_buffer, else in its ring (draw
// chooses, so that a draw's blocks are in one place).
VkDeviceSize VulkanRenderer::uniform_alloc(VkDeviceSize bytes, const void* data) {
    if (!near_on_) return ring_alloc(bytes, uniform_align_, data);
    const VkDeviceSize at = near_used_;
    near_used_ = (at + bytes + uniform_align_ - 1) / uniform_align_ * uniform_align_;
    if (data) std::memcpy(uniforms_mapped_ + at, data, size_t(bytes));
    return at;
}

bool VulkanRenderer::ring_room(VkDeviceSize bytes) { return ring_used_ + bytes <= ring_size_ || next_ring(bytes); }

// The work so far submitted, and the next slot's ring begun; false if that
// is too small for this and there is no memory for a larger one.
bool VulkanRenderer::next_ring(VkDeviceSize bytes) {
    if (bytes > kRingMost) return false;
    record();  // (with nothing recorded the submission below would be none, and this slot's ring stay as it is)
    ++counts_.room_submissions;
    // Twice the size for the slots from the next one on (as each is idle), or what this needs.
    ring_wanted_ = std::max(ring_wanted_, std::min(kRingMost, std::max(ring_size_ * 2, std::bit_ceil(bytes))));
    next_submission();
    return bytes <= ring_size_;  // (else make_ring kept the slot's)
}

bool VulkanRenderer::draw_left_out() {
    if (!std::exchange(told_left_out_, true))
        std::fprintf(stderr, "qilin: %s has no memory for a large draw's vertices: it is left out until there is some (said once)\n", device_name_.c_str());
    return false;
}

VkShaderModule VulkanRenderer::shader(uint64_t key, const std::vector<uint32_t>* code) {
    if (auto it = shaders_.find(key); it != shaders_.end()) return it->second;
    if (!code) fatal("a shader with no code", VK_ERROR_INITIALIZATION_FAILED);
    VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    info.codeSize = code->size() * 4;
    info.pCode = code->data();
    VkShaderModule m = VK_NULL_HANDLE;
    check(vkCreateShaderModule(device_, &info, nullptr, &m), "vkCreateShaderModule");
    shaders_[key] = m;
    return m;
}


PipelineKey VulkanRenderer::pipeline_key(const DrawCmd& c, bool depth) {
    PipelineKey k;
    k.vs = c.vs_key, k.fs = c.fs_key, k.inputs = c.inputs, k.constant_inputs = c.constant_inputs & c.inputs, k.primitive = topology_class(c.primitive);
    k.blend = c.blend, k.write_mask = c.write_mask, k.depth = depth;
    if (c.blend) {
        k.factors[0] = uint8_t(c.src_color), k.factors[1] = uint8_t(c.dst_color), k.factors[2] = uint8_t(c.src_alpha), k.factors[3] = uint8_t(c.dst_alpha);
        k.ops[0] = uint8_t(c.color_op), k.ops[1] = uint8_t(c.alpha_op);
    }
    return k;
}

// Queued behind the pipelines draws are waiting for. One the library knows is
// made already, or about to be; without the builder's thread
// (QILIN_SYNC_PIPELINES) the draw makes it.
void VulkanRenderer::prepare(const DrawCmd& c) {
    if (!builder_.most) return;
    const PipelineKey k = pipeline_key(c, true);
    if (pipelines_.contains(k) || building_.contains(k) || library_.sources.contains(k)) return;
    if (const VkPipeline p = take_ahead(k, c)) {
        pipelines_[k] = p;
        record_in_library(k, c);
        return;
    }
    auto b = std::make_shared<Build>();
    b->key = k, b->vs = shader(c.vs_key, c.vs_code), b->fs = shader(c.fs_key, c.fs_code), b->ahead = true;
    building_[k] = b;
    record_in_library(k, c);
    ask_builder(b);
}

VkPipeline VulkanRenderer::pipeline(const DrawCmd& c, std::shared_ptr<Build>* pending) {
    const PipelineKey k = pipeline_key(c, target_has_depth());
    if (found_ && k == found_key_) return found_;
    if (auto it = pipelines_.find(k); it != pipelines_.end()) {
        found_key_ = k, found_ = it->second;
        return found_;
    }
    if (auto it = building_.find(k); it != building_.end()) {  // asked for already
        const std::shared_ptr<Build> b = it->second;
        if (deferred_.empty() && b->done) return take_build(b);
        if (b->ahead) {  // now a draw waits for it
            std::lock_guard<std::mutex> hold(builder_.lock);
            b->ahead = false;
        }
        *pending = b;
        return VK_NULL_HANDLE;
    }
    // Made by the library's worker, or being made: taken (or waited for),
    // if it was made from what this draw's shaders are.
    if (!library_.workers.empty()) {
        std::unique_lock<std::mutex> hold(library_.lock);
        if (library_.making.contains(k)) {  // (a wait for the GPU's compiler as any: the log of long frames named the textures for it)
            const auto t0 = std::chrono::steady_clock::now();
            library_.done.wait(hold, [&] { return !library_.making.contains(k); });
            const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
            ++costs_.pipelines, costs_.pipeline_ms += ms;
            stats_.pipeline_ms += ms, stats_.pipeline_frame_ms += ms;
        }
        if (auto it = library_.made.find(k); it != library_.made.end()) {
            const VkPipeline p = it->second;
            library_.made.erase(it);
            const auto known = library_.sources.find(k);
            if (c.vs_program && c.fs_setup && known != library_.sources.end() && known->second == recipe_sources(*c.vs_program, *c.fs_setup)) {
                pipelines_[k] = p;
                return p;
            }
            vkDestroyPipeline(device_, p, nullptr);  // never used
        }
        library_.claimed.insert(k);
    }
    if (const VkPipeline p = take_ahead(k, c)) {
        pipelines_[k] = p;
        record_in_library(k, c);
        return p;
    }
    if (builder_.most) {  // made on a builder's thread; this draw waits for it, in order
        auto b = std::make_shared<Build>();
        b->key = k, b->vs = shader(c.vs_key, c.vs_code), b->fs = shader(c.fs_key, c.fs_code);
        building_[k] = b;
        record_in_library(k, c);
        ask_builder(b);
        *pending = b;
        return VK_NULL_HANDLE;
    }
    const auto t0 = std::chrono::steady_clock::now();
    const VkPipeline p = make_pipeline(k, shader(c.vs_key, c.vs_code), shader(c.fs_key, c.fs_code));
    // QILIN_TRACE_PIPELINES=1: each pipeline made as a draw needs it, and how long that took.
    static const bool trace = std::getenv("QILIN_TRACE_PIPELINES") != nullptr;
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    ++costs_.pipelines, costs_.pipeline_ms += ms;
    ++stats_.pipelines, stats_.pipeline_ms += ms, stats_.pipeline_frame_ms += ms;
    if (trace) std::fprintf(stderr, "qilin: pipeline %zu made for a draw in %.2f ms\n", pipelines_.size() + 1, ms);
    pipelines_[k] = p;
    ++unsaved_pipelines_;
    last_pipeline_ = std::chrono::steady_clock::now();
    record_in_library(k, c);
    return p;
}

void VulkanRenderer::start_builder() {
    if (const char* e = std::getenv("QILIN_SYNC_PIPELINES"); e && *e == '1') return;
    // Several at once: a room or a character seen first brings a handful of
    // new pipelines in one frame, and the frame waits for the last of them.
    // Half the processor's threads at most, as the game and the render
    // thread run beside them; up to eight, where it was four: a frame that
    // asks for all 53 of the title's and the menus' pipelines waited 0.33 s
    // and not 0.55 (medians of five each, on a busy computer: 0.28 to 0.57
    // and 0.47 to 0.86; 16 threads, the driver's cache empty).
    builder_.most = std::clamp(std::thread::hardware_concurrency() / 2, 1u, 8u);
}

// Queues one, and starts another thread only where those there are have more
// than they can take at once: a renderer that makes no pipelines has none.
void VulkanRenderer::ask_builder(const std::shared_ptr<Build>& wanted) {
    bool enough;
    {
        std::lock_guard<std::mutex> hold(builder_.lock);
        builder_.queue.push_back(wanted);
        builder_.busy = true;
        enough = builder_.queue.size() <= builder_.idle;
    }
    builder_.wake.notify_one();
    if (enough || builder_.workers.size() >= builder_.most) return;
    // (A lost device met here is thrown, or ends the run, where the pipeline
    // is taken: take_build. For what no draw waits for, the next submission meets it.)
    const auto work = [this] {
        const Catching with(Catches::Loss);
        for (;;) {
            std::shared_ptr<Build> b;
            {
                std::unique_lock<std::mutex> hold(builder_.lock);
                ++builder_.idle;
                builder_.wake.wait(hold, [&] { return builder_.stop || !builder_.queue.empty(); });
                --builder_.idle;
                if (builder_.stop) return;
                auto next = std::ranges::find_if(builder_.queue, [](const std::shared_ptr<Build>& q) { return !q->ahead; });
                if (next == builder_.queue.end()) next = builder_.queue.begin();
                b = *next;
                builder_.queue.erase(next);
            }
            VkPipeline p = VK_NULL_HANDLE;
            try {
                p = b->how ? b->how() : make_pipeline(b->key, b->vs, b->fs);
            } catch (const DeviceLost&) {
                p = VK_NULL_HANDLE;
            }
            {
                std::lock_guard<std::mutex> hold(builder_.lock);
                b->made = p, b->done = true;
                if (builder_.queue.empty()) builder_.busy = false;  // (or what's left of it is being made)
            }
            builder_.done.notify_all();
        }
    };
    try {
        builder_.workers.emplace_back(work);
        return;
    } catch (const std::system_error&) {  // no thread to be had (memory, mostly)
        if (!builder_.workers.empty()) return;  // (the others come to it)
    }
    {
        std::lock_guard<std::mutex> hold(builder_.lock);
        std::erase(builder_.queue, wanted);
        builder_.busy = !builder_.queue.empty();
    }
    const VkPipeline p = wanted->how ? wanted->how() : make_pipeline(wanted->key, wanted->vs, wanted->fs);
    std::lock_guard<std::mutex> hold(builder_.lock);
    wanted->made = p, wanted->done = true;
}

VkPipeline VulkanRenderer::made_later(Later& l, std::function<VkPipeline()> how) {
    if (l.done) return l.made;
    if (!builder_.most) {
        l.made = how();
    } else if (!l.build) {
        l.build = std::make_shared<Build>();
        l.build->how = std::move(how), l.build->ahead = true;
        ask_builder(l.build);
        return VK_NULL_HANDLE;
    } else if (!l.build->done) {
        return VK_NULL_HANDLE;
    } else {
        l.made = l.build->made;
        l.build.reset();
    }
    l.done = true;
    ++unsaved_pipelines_;
    last_pipeline_ = std::chrono::steady_clock::now();
    return l.made;
}

void VulkanRenderer::drop_later(Later& l) {
    const VkPipeline p = l.build && l.build->done ? l.build->made : l.made;
    if (p) vkDestroyPipeline(device_, p, nullptr);
    l = {};
}

void VulkanRenderer::stop_builder() {
    if (builder_.workers.empty()) return;
    {
        std::lock_guard<std::mutex> hold(builder_.lock);
        builder_.stop = true;
    }
    builder_.wake.notify_all();
    for (std::thread& t : builder_.workers) t.join();
    builder_.workers.clear();
    for (auto& [k, b] : building_)
        if (b->done && b->made) vkDestroyPipeline(device_, b->made, nullptr);
    building_.clear();
    deferred_.clear();
    held_.deferred.clear();
}

// A pipeline the builder was asked for, waited for and kept with the rest.
VkPipeline VulkanRenderer::take_build(const std::shared_ptr<Build>& b) {
    if (auto it = pipelines_.find(b->key); it != pipelines_.end()) return it->second;
    const auto t0 = std::chrono::steady_clock::now();
    {
        std::unique_lock<std::mutex> hold(builder_.lock);
        builder_.done.wait(hold, [&] { return b->done.load(); });
    }
    if (!b->made) fatal("vkCreateGraphicsPipelines", VK_ERROR_DEVICE_LOST);  // (any other failure ended the run there)
    // QILIN_TRACE_PIPELINES=1: each pipeline made for a draw, and how long the draws waited for it.
    static const bool trace = std::getenv("QILIN_TRACE_PIPELINES") != nullptr;
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    ++costs_.pipelines, costs_.pipeline_ms += ms;
    ++stats_.pipelines, stats_.pipeline_ms += ms, stats_.pipeline_frame_ms += ms;
    if (trace) std::fprintf(stderr, "qilin: pipeline %zu made for a draw, waited %.2f ms (vs %016llx, fs %016llx)\n", pipelines_.size() + 1, ms,
                            static_cast<unsigned long long>(b->key.vs), static_cast<unsigned long long>(b->key.fs));
    pipelines_[b->key] = b->made;
    building_.erase(b->key);
    ++unsaved_pipelines_;
    last_pipeline_ = std::chrono::steady_clock::now();
    return b->made;
}

// The draws kept while their pipelines were made, recorded in order.
void VulkanRenderer::flush_deferred() {
    if (deferred_.empty()) return;
    std::vector<DrawRecord> draws = std::move(deferred_);
    deferred_.clear();
    for (DrawRecord& r : draws) {
        if (r.build) r.pipeline = take_build(r.build), r.build.reset();
        record_draw(r);
    }
    draws.clear();
    deferred_ = std::move(draws);  // its storage, for the next
}

// A draw pipeline for the key's state and these shaders. Reads only what
// stays the same after init, so the library's worker makes them too.
VkPipeline VulkanRenderer::make_pipeline(const PipelineKey& k, VkShaderModule vs, VkShaderModule fs, bool marks, VkResult* failed) const {
    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0].sType = stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vs;
    stages[0].pName = "main";
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = fs;
    stages[1].pName = "main";
    std::vector<VkVertexInputBindingDescription> bindings;
    std::vector<VkVertexInputAttributeDescription> attributes;
    for (uint32_t n = 0; n < 16; ++n)
        if (k.inputs & (1u << n)) {
            // A constant attribute is one element at the instance rate: every
            // vertex of the draw's one instance reads the same vec4.
            bindings.push_back({n, 16, (k.constant_inputs >> n & 1) ? VK_VERTEX_INPUT_RATE_INSTANCE : VK_VERTEX_INPUT_RATE_VERTEX});
            attributes.push_back({n, n, VK_FORMAT_R32G32B32A32_SFLOAT, 0});
        }
    VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    vi.vertexBindingDescriptionCount = uint32_t(bindings.size());
    vi.pVertexBindingDescriptions = bindings.data();
    vi.vertexAttributeDescriptionCount = uint32_t(attributes.size());
    vi.pVertexAttributeDescriptions = attributes.data();
    VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = kTopology[k.primitive];  // its class's list: the draw sets its own (vkCmdSetPrimitiveTopology)
    VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vp.viewportCount = vp.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    VkPipelineColorBlendAttachmentState att{};
    att.blendEnable = k.blend;
    if (k.blend) {
        att.srcColorBlendFactor = VkBlendFactor(k.factors[0]);
        att.dstColorBlendFactor = VkBlendFactor(k.factors[1]);
        att.srcAlphaBlendFactor = VkBlendFactor(k.factors[2]);
        att.dstAlphaBlendFactor = VkBlendFactor(k.factors[3]);
        att.colorBlendOp = VkBlendOp(k.ops[0]);
        att.alphaBlendOp = VkBlendOp(k.ops[1]);
    }
    att.colorWriteMask = k.write_mask;
    if (marks) {
        att.blendEnable = VK_TRUE;
        att.srcColorBlendFactor = att.dstColorBlendFactor = att.srcAlphaBlendFactor = att.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        att.colorBlendOp = att.alphaBlendOp = VK_BLEND_OP_MAX;
        att.colorWriteMask = 0xF;
    }
    VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    cb.attachmentCount = 1;
    cb.pAttachments = &att;
    const VkDynamicState dynamic[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_CULL_MODE, VK_DYNAMIC_STATE_FRONT_FACE,
                                      VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE, VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE, VK_DYNAMIC_STATE_DEPTH_COMPARE_OP,
                                      VK_DYNAMIC_STATE_STENCIL_TEST_ENABLE, VK_DYNAMIC_STATE_STENCIL_OP, VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK,
                                      VK_DYNAMIC_STATE_STENCIL_WRITE_MASK, VK_DYNAMIC_STATE_STENCIL_REFERENCE, VK_DYNAMIC_STATE_BLEND_CONSTANTS,
                                      VK_DYNAMIC_STATE_DEPTH_BIAS_ENABLE, VK_DYNAMIC_STATE_DEPTH_BIAS, VK_DYNAMIC_STATE_LINE_WIDTH,
                                      VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY};
    VkPipelineDynamicStateCreateInfo dyn{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dyn.dynamicStateCount = uint32_t(std::size(dynamic));
    dyn.pDynamicStates = dynamic;
    const VkFormat color_format = marks ? VK_FORMAT_R8G8B8A8_UNORM : VK_FORMAT_B8G8R8A8_UNORM;
    VkPipelineRenderingCreateInfo ri{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    ri.colorAttachmentCount = 1;
    ri.pColorAttachmentFormats = &color_format;
    if (k.depth) ri.depthAttachmentFormat = ri.stencilAttachmentFormat = depth_format_;
    VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    info.pNext = &ri;
    info.stageCount = 2;
    info.pStages = stages;
    info.pVertexInputState = &vi;
    info.pInputAssemblyState = &ia;
    info.pViewportState = &vp;
    info.pRasterizationState = &rs;
    info.pMultisampleState = &ms;
    info.pDepthStencilState = &ds;
    info.pColorBlendState = &cb;
    info.pDynamicState = &dyn;
    info.layout = pipeline_layout_;
    VkPipeline p = VK_NULL_HANDLE;
    const VkResult made = vkCreateGraphicsPipelines(device_, pipeline_cache_, 1, &info, nullptr, &p);
    if (failed) *failed = made;
    else check(made, "vkCreateGraphicsPipelines");
    return made == VK_SUCCESS ? p : VK_NULL_HANDLE;
}

// The library file: pipeline_recipe.hpp's. The whole of it again, through a
// temporary as the driver's cache is: written over in place, a crash or a
// power cut partway lost every pipeline recorded so far, and the next run
// made each at its first draw again.
void VulkanRenderer::write_library() {
    std::string out = recipes_header();
    for (const PipelineKey& k : library_.order) append_recipe(out, k, library_.sources[k]);
    platform::atomic_write(library_.path, out);  // (it fails: the old file stays, read as far as it goes)
}

void VulkanRenderer::start_library() {
    if (config_.pipeline_cache.empty()) return;
    library_.path = qilin::native_path(config_.pipeline_cache).replace_filename("pipeline_library.bin");  // a UTF-8 name
    std::string data;
    (void)platform::read_file(library_.path, data);
    RecipesRead read = read_recipes(data);
    std::vector<PipelineRecipe>& entries = library_.entries;
    entries = std::move(read.recipes);
    for (const PipelineRecipe& e : entries) {
        library_.sources[e.key] = recipe_sources(e.program, e.setup);
        library_.order.push_back(e.key);
        ahead_.known.insert(e.key);
    }
    if (read.damaged) std::fprintf(stderr, "qilin: %u damaged entries of pipeline_library.bin left out; their pipelines are made when drawn with\n", read.damaged);
    if (!read.whole || read.older || read.damaged) write_library();  // (what's after a damaged entry's length is dropped)
    library_.out.open(library_.path, std::ios::binary | std::ios::app);
    if (entries.empty()) return;
    // Several at once, as the builder's: after an update the driver compiles
    // every one again, seconds of it on one thread, and a draw that comes
    // before its pipeline's turn waits. A thread for every 16 at the most.
    const uint32_t threads = std::min(std::clamp(std::thread::hardware_concurrency() / 2, 1u, 4u), uint32_t(entries.size() / 16) + 1);
    library_.threads = library_.working = threads;
    const auto t0 = std::chrono::steady_clock::now();
    try {
        for (uint32_t i = 0; i < threads; ++i) library_.workers.emplace_back([this, t0] { make_library(t0); });
    } catch (const std::system_error&) {  // no more threads to be had: those there are do it, or the draws
        const std::lock_guard<std::mutex> hold(library_.lock);
        const uint32_t missing = threads - uint32_t(library_.workers.size());
        library_.threads -= missing, library_.working -= missing;
    }
}

VkPipeline VulkanRenderer::make_from(const PipelineRecipe& e) const {
    VkPipeline p = VK_NULL_HANDLE;
    VkShaderModule modules[2] = {};
    try {
        const std::vector<uint32_t> code[2] = {vertex_code(e.key.vs, e.program, e.key.inputs), fragment_code(e.key.fs, e.setup)};
        for (int i = 0; i < 2; ++i) {
            VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
            info.codeSize = code[i].size() * 4;
            info.pCode = code[i].data();
            if (vkCreateShaderModule(device_, &info, nullptr, &modules[i]) != VK_SUCCESS) throw std::runtime_error("vkCreateShaderModule");
        }
        VkResult failed = VK_SUCCESS;
        p = make_pipeline(e.key, modules[0], modules[1], false, &failed);
    } catch (const std::exception&) {
        p = VK_NULL_HANDLE;  // made when a draw wants it, or reported then
    }
    for (VkShaderModule m : modules)
        if (m) vkDestroyShaderModule(device_, m, nullptr);
    return p;
}

// (From any thread, unlike the rest of the renderer.)
void VulkanRenderer::make_ahead(std::vector<PipelineRecipe> recipes) {
    std::lock_guard<std::mutex> hold(ahead_.lock);
    if (ahead_.stop) return;
    for (PipelineRecipe& e : recipes)
        if (key_sound(e.key) && !nv2a::combiners_unsupported(e.setup) && ahead_.known.insert(e.key).second) ahead_.queue.push_back(std::move(e)), ++ahead_.given;
    if (ahead_.queue.empty()) return;
    ahead_.on = true;
    // A quarter of the processor's threads (the game, its drawing and its
    // sound keep theirs), and one for every 16 at the most. One whose work
    // is done has ended: its place is taken by the next.
    const uint32_t most = std::min(std::clamp(std::thread::hardware_concurrency() / 4, 1u, 4u), uint32_t(ahead_.queue.size() / 16) + 1);
    while (ahead_.running < most) {
        ++ahead_.running;
        try {
            ahead_.workers.emplace_back([this] { run_ahead(); });
        } catch (const std::system_error&) {  // no thread to be had: those there are come to it, or the draws make them
            --ahead_.running;
            break;
        }
    }
}

void VulkanRenderer::run_ahead() {
    if (config_.background_thread) config_.background_thread("pipelines ahead");
    {  // the player's own first
        std::unique_lock<std::mutex> hold(library_.lock);
        library_.done.wait(hold, [&] { return ahead_.stop || !library_.working; });
    }
    uint32_t made = 0;
    std::unique_lock<std::mutex> hold(ahead_.lock);
    while (!ahead_.stop && !ahead_.queue.empty()) {
        const PipelineRecipe e = std::move(ahead_.queue.front());
        ahead_.queue.pop_front();
        if (ahead_.made.contains(e.key)) continue;  // (a draw was here first: take_ahead)
        hold.unlock();
        // Those a draw waits for first: drivers make one of theirs wait for
        // one of ours now and then.
        while (builder_.busy && !ahead_.stop) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        const VkPipeline p = ahead_.stop ? VK_NULL_HANDLE : make_from(e);
        const size_t sources = std::hash<std::string>{}(recipe_sources(e.program, e.setup));
        hold.lock();
        if (!p) continue;
        ++made, ++ahead_.count;
        if (const auto [it, fresh] = ahead_.made.try_emplace(e.key, Ahead::Made{p, sources}); !fresh) vkDestroyPipeline(device_, p, nullptr);  // the draw's own is in use
    }
    if (made) library_.cache_grew = true;  // (what the driver compiled is worth saving)
    --ahead_.running;
}

// The pipeline made ahead for a draw, if there is one and it was made from
// what this draw's shaders are; if not the draw makes its own, and an empty
// place in `made` says that nobody else need.
VkPipeline VulkanRenderer::take_ahead(const PipelineKey& k, const DrawCmd& c) {
    if (!ahead_.on) return VK_NULL_HANDLE;
    std::lock_guard<std::mutex> hold(ahead_.lock);
    ahead_.known.insert(k);
    Ahead::Made& m = ahead_.made[k];
    const VkPipeline p = std::exchange(m.pipeline, VK_NULL_HANDLE);
    if (!p) return VK_NULL_HANDLE;
    if (c.vs_program && c.fs_setup && m.sources == std::hash<std::string>{}(recipe_sources(*c.vs_program, *c.fs_setup))) {
        ++ahead_.taken;
        return p;
    }
    vkDestroyPipeline(device_, p, nullptr);  // never used
    return VK_NULL_HANDLE;
}

void VulkanRenderer::stop_ahead() {
    {
        std::scoped_lock hold(ahead_.lock, library_.lock);
        ahead_.stop = true;
    }
    library_.done.notify_all();
    for (std::thread& t : ahead_.workers) t.join();  // (none is added once stop is set)
    ahead_.workers.clear();
    if (ahead_.on && std::getenv("QILIN_TRACE_PIPELINES"))
        std::fprintf(stderr, "qilin: %u of the %u pipelines made ahead (%u asked for) were drawn with\n", ahead_.taken, ahead_.count, ahead_.given);
    for (auto& [k, m] : ahead_.made)
        if (m.pipeline) vkDestroyPipeline(device_, m.pipeline, nullptr);
    ahead_.made.clear(), ahead_.queue.clear();
}

void VulkanRenderer::make_library(std::chrono::steady_clock::time_point t0) {
    std::unique_lock<std::mutex> hold(library_.lock);
    while (!library_.stop && library_.next < library_.entries.size()) {
        const PipelineRecipe& e = library_.entries[library_.next++];
        if (library_.claimed.count(e.key)) continue;
        library_.making.insert(e.key);
        hold.unlock();
        const VkPipeline p = make_from(e);
        hold.lock();
        library_.making.erase(e.key);
        if (p) library_.made[e.key] = p, ++library_.count;
        library_.done.notify_all();
    }
    if (--library_.working) return;
    library_.done.notify_all();  // (run_ahead waits for it)
    // The last one through. What the driver compiled anew is in its cache:
    // that is saved, or (no draw making one itself) every start after an
    // update compiled them all again.
    size_t bytes = 0;
    if (pipeline_cache_ && vkGetPipelineCacheData(device_, pipeline_cache_, &bytes, nullptr) == VK_SUCCESS && bytes != cache_loaded_)
        library_.cache_grew = true;
    if (std::getenv("QILIN_TRACE_PIPELINES"))
        std::fprintf(stderr, "qilin: %u of the library's %zu pipelines made ahead, in %.2f s on %u threads\n", library_.count, library_.entries.size(),
                     std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(), library_.threads);
}

void VulkanRenderer::note_library_cache() {
    if (!library_.cache_grew.exchange(false)) return;
    ++unsaved_pipelines_;
    last_pipeline_ = std::chrono::steady_clock::now();
}

void VulkanRenderer::record_in_library(const PipelineKey& k, const DrawCmd& c) {
    if (!library_.out.is_open() || !c.vs_program || !c.fs_setup) return;
    std::string src = recipe_sources(*c.vs_program, *c.fs_setup);
    auto it = library_.sources.find(k);
    if (it == library_.sources.end()) {
        {
            std::lock_guard<std::mutex> hold(library_.fresh_lock);
            append_recipe(library_.fresh, k, src);
        }
        library_.sources.emplace(k, std::move(src));
        library_.order.push_back(k);
        // Written by the saver's thread: a scene's new pipelines were a write
        // to the disk each, by the thread that draws, in the frame they came in.
        if (saver_.worker.joinable()) {
            {
                std::lock_guard<std::mutex> hold(saver_.lock);
                saver_.recipes = true;
            }
            saver_.wake.notify_one();
        } else {
            write_recipes();
        }
    } else if (it->second != src) {
        it->second = std::move(src), library_.stale = true;
    }
}

void VulkanRenderer::write_recipes() {
    std::lock_guard<std::mutex> file(library_.out_lock);
    std::string fresh;
    {
        std::lock_guard<std::mutex> hold(library_.fresh_lock);
        fresh.swap(library_.fresh);
    }
    if (fresh.empty() || !library_.out.is_open()) return;
    library_.out.write(fresh.data(), std::streamsize(fresh.size()));
    library_.out.flush();
}

void VulkanRenderer::stop_library() {
    library_.stop = true;
    for (std::thread& t : library_.workers) t.join();
    library_.workers.clear();
    for (auto& [k, p] : library_.made) vkDestroyPipeline(device_, p, nullptr);
    library_.made.clear();
    write_recipes();
    {
        std::lock_guard<std::mutex> file(library_.out_lock);
        library_.out.close();
    }
    if (library_.stale) write_library();
}

VkSampler VulkanRenderer::sampler(const SamplerDesc& wanted) {
    SamplerDesc d = wanted;
    if (d.anisotropy == 0) d.anisotropy = 1;  // (the present pass's: never)
    else d.anisotropy = d.min == Filter::Linear ? anisotropy_ : 1;
    // The game's LOD bias is any float it wrote (D3DTSS_MIPMAPLODBIAS);
    // Vulkan takes only what the device allows: beyond it is undefined.
    d.lod_bias = std::isfinite(d.lod_bias) ? std::clamp(d.lod_bias, -lod_bias_max_, lod_bias_max_) : 0.0f;
    for (auto& [desc, s] : samplers_)
        if (desc == d) return s;
    static constexpr VkSamplerAddressMode kAddress[] = {VK_SAMPLER_ADDRESS_MODE_REPEAT, VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT,
                                                        VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER};
    VkSamplerCreateInfo info{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    info.magFilter = d.mag == Filter::Linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    info.minFilter = d.min == Filter::Linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    info.mipmapMode = d.mip == Filter::Linear ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
    info.addressModeU = kAddress[size_t(d.u)];
    info.addressModeV = kAddress[size_t(d.v)];
    info.addressModeW = kAddress[size_t(d.w)];
    info.mipLodBias = d.lod_bias;
    if (d.anisotropy > 1) info.anisotropyEnable = VK_TRUE, info.maxAnisotropy = float(d.anisotropy);
    info.minLod = d.mipmaps ? float(std::min(d.min_level, d.max_level)) : 0.0f;  // D3DTSS_MAXMIPLEVEL: the most detailed level sampled
    info.maxLod = d.mipmaps ? float(d.max_level) : 0.25f;
    // Core Vulkan has only black or white borders: the nearest of the two.
    const uint32_t a = d.border >> 24, l = ((d.border >> 16 & 0xFF) + (d.border >> 8 & 0xFF) + (d.border & 0xFF)) / 3;
    info.borderColor = a < 128 ? VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK : l < 128 ? VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK : VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE;
    VkSampler s = VK_NULL_HANDLE;
    check(vkCreateSampler(device_, &info, nullptr, &s), "vkCreateSampler");
    samplers_.emplace_back(d, s);
    return s;
}

// A piece of a block for a texture's image: the first free range of a block
// of its memory type that holds it at its alignment, a new block when none
// does. False: it gets memory of its own.
bool VulkanRenderer::pool_take(const VkMemoryRequirements& req, uint32_t type, Texture& t) {
    if (req.size > kPoolBlock / 4 || req.size == 0) return false;
    const VkDeviceSize align = std::max<VkDeviceSize>(req.alignment, 1);
    auto carve = [&](uint32_t index) {
        PoolBlock& b = texture_blocks_[index];
        for (auto it = b.free.begin(); it != b.free.end(); ++it) {
            const VkDeviceSize at = it->first, bytes = it->second, start = (at + align - 1) / align * align;
            if (start + req.size > at + bytes) continue;
            b.free.erase(it);
            if (start > at) b.free[at] = start - at;
            if (start + req.size < at + bytes) b.free[start + req.size] = at + bytes - (start + req.size);
            t.pooled = index + 1, t.pool_offset = start, t.pool_size = req.size;
            return true;
        }
        return false;
    };
    uint32_t spare = UINT32_MAX;
    for (uint32_t k = 0; k < texture_blocks_.size(); ++k) {
        if (!texture_blocks_[k].memory) spare = k;
        else if (texture_blocks_[k].type == type && carve(k)) return true;
    }
    VkMemoryAllocateInfo alloc{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    alloc.allocationSize = kPoolBlock;
    alloc.memoryTypeIndex = type;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    if (vkAllocateMemory(device_, &alloc, nullptr, &memory) != VK_SUCCESS) return false;
    if (spare == UINT32_MAX) spare = uint32_t(texture_blocks_.size()), texture_blocks_.emplace_back();
    texture_blocks_[spare].memory = memory, texture_blocks_[spare].type = type, texture_blocks_[spare].free = {{0, kPoolBlock}};
    return carve(spare);
}

// A dead texture's memory: its piece back to its block (merged with the
// free ranges beside it; a block left empty goes back to the device unless
// it's the last of its type), or its own allocation freed.
void VulkanRenderer::free_texture_memory(const Texture& t) {
    if (!t.pooled) {
        if (t.memory) vkFreeMemory(device_, t.memory, nullptr);
        return;
    }
    PoolBlock& b = texture_blocks_[t.pooled - 1];
    VkDeviceSize at = t.pool_offset, bytes = t.pool_size;
    if (auto after = b.free.find(at + bytes); after != b.free.end()) bytes += after->second, b.free.erase(after);
    if (auto before = b.free.lower_bound(at); before != b.free.begin()) {
        --before;
        if (before->first + before->second == at) at = before->first, bytes += before->second, b.free.erase(before);
    }
    b.free[at] = bytes;
    if (bytes != kPoolBlock) return;
    for (const PoolBlock& other : texture_blocks_)
        if (&other != &b && other.memory && other.type == b.type) {
            vkFreeMemory(device_, b.memory, nullptr);
            b.memory = VK_NULL_HANDLE, b.free.clear();
            return;
        }
}

// Textures of fewer channels where that holds the texels exactly: grey
// (R = G = B) as R8, grey with alpha as R8G8, alpha over black as R8, red
// and green alone (SMAA's tables) as R8G8, each spread back into RGBA by
// the view's swizzle, so that sampling one gives what sampling the RGBA8
// texture gives (each channel is filtered alone), from a quarter or half
// the memory and the bandwidth.
// (A colour texture says so in its first texels; a grey one is looked at
// whole, 512 texels at a time in a loop the compilers vectorise: texel by
// texel, a grey 4096x4096 picture with its levels took tens of milliseconds.)
Packing packing_for(std::span<const uint8_t> rgba) {
    static_assert(std::endian::native == std::endian::little);
    const size_t count = rgba.size() / 4;
    uint32_t any = 0, every = ~0u, coloured = 0;  // bits set in some texel, in every one; where a channel differs from the next
    bool grey = true, red_green = true;
    for (size_t i = 0; i < count && (grey || red_green);) {
        const size_t n = std::min<size_t>(count - i, 512);
        const uint8_t* p = rgba.data() + i * 4;
        for (size_t k = 0; k < n; ++k) {
            uint32_t v;
            std::memcpy(&v, p + k * 4, 4);
            any |= v, every &= v, coloured |= v ^ v >> 8;
        }
        grey = !(coloured & 0xFFFFu), red_green = !(any & 0xFFFF0000u);
        i += n;
    }
    const bool opaque = every >> 24 == 255, dark = !(any & 0xFFFFFFu);
    if (rgba.empty()) return Packing::Rgba;
    if (grey) return dark ? Packing::Alpha : opaque ? Packing::Grey : Packing::GreyAlpha;
    return red_green ? Packing::RedGreen : Packing::Rgba;
}

uint32_t packed_bytes(Packing p) { return p == Packing::Rgba ? 4 : p == Packing::GreyAlpha || p == Packing::RedGreen ? 2 : 1; }

std::vector<uint8_t> pack_texels(std::span<const uint8_t> rgba, Packing p) {
    const size_t n = rgba.size() / 4;
    std::vector<uint8_t> out(n * packed_bytes(p));
    // (A loop for each, with nothing to decide inside it.)
    const uint8_t* from = rgba.data();
    uint8_t* to = out.data();
    const auto one = [&](size_t channel) {
        for (size_t i = 0; i < n; ++i) to[i] = from[i * 4 + channel];
    };
    const auto two = [&](size_t a, size_t b) {
        for (size_t i = 0; i < n; ++i) to[i * 2] = from[i * 4 + a], to[i * 2 + 1] = from[i * 4 + b];
    };
    switch (p) {
        case Packing::Grey: one(0); break;
        case Packing::GreyAlpha: two(0, 3); break;
        case Packing::Alpha: one(3); break;
        case Packing::RedGreen: two(0, 1); break;
        case Packing::Rgba: out.assign(rgba.begin(), rgba.end()); break;
    }
    return out;
}

std::vector<uint8_t> unpack_texels(const std::vector<uint8_t>& packed, Packing p) {
    const size_t n = packed.size() / packed_bytes(p);
    std::vector<uint8_t> out(n * 4);
    for (size_t i = 0; i < n; ++i) {
        uint8_t* o = &out[i * 4];
        switch (p) {
            case Packing::Grey: o[0] = o[1] = o[2] = packed[i], o[3] = 255; break;
            case Packing::GreyAlpha: o[0] = o[1] = o[2] = packed[i * 2], o[3] = packed[i * 2 + 1]; break;
            case Packing::Alpha: o[0] = o[1] = o[2] = 0, o[3] = packed[i]; break;
            case Packing::RedGreen: o[0] = packed[i * 2], o[1] = packed[i * 2 + 1], o[2] = o[3] = 0; break;
            case Packing::Rgba: std::memcpy(o, &packed[i * 4], 4); break;
        }
    }
    return out;
}

VkComponentMapping packing_swizzle(Packing p) {
    constexpr VkComponentSwizzle R = VK_COMPONENT_SWIZZLE_R, G = VK_COMPONENT_SWIZZLE_G, Z = VK_COMPONENT_SWIZZLE_ZERO,
                                 O = VK_COMPONENT_SWIZZLE_ONE, I = VK_COMPONENT_SWIZZLE_IDENTITY;
    switch (p) {
        case Packing::Grey: return {R, R, R, O};
        case Packing::GreyAlpha: return {R, R, R, G};
        case Packing::Alpha: return {Z, Z, Z, R};
        case Packing::RedGreen: return {R, G, Z, Z};
        case Packing::Rgba: break;
    }
    return {I, I, I, I};
}

uint32_t VulkanRenderer::create_texture(const TextureData& data) {
    if (!data.has_complete_data() || !takes(data)) return 0;
    // Larger than the device's images (a texture pack's replacement):
    // shrunk to fit, rather than vkCreateImage failing and ending the run.
    TextureData shrunk;
    if (data.dims() == 2 && (data.width > max_image_2d_ || data.height > max_image_2d_)) {
        shrunk = data;
        if (!shrink_to_fit(shrunk, max_image_2d_)) return 0;  // (blocks: nothing the game makes)
        if (!std::exchange(told_shrunk_, true))
            std::fprintf(stderr, "qilin: a %ux%u texture is larger than %s's %u-texel images: drawn at %ux%u (said once)\n", data.width,
                         data.height, device_name_.c_str(), max_image_2d_, shrunk.width, shrunk.height);
    }
    const TextureData& t = shrunk.width ? shrunk : data;
    struct Timed {  // into costs_
        Costs& c;
        std::chrono::steady_clock::time_point t0 = std::chrono::steady_clock::now();
        ~Timed() { ++c.textures, c.texture_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(); }
    } timed{costs_};
    const Packing packing = t.blocks == Blocks::None && swizzled_views_ ? packing_for(t.texels()) : Packing::Rgba;
    if (stats_.on && t.blocks == Blocks::None) {
        const size_t kind = size_t(packing);
        ++stats_.textures, stats_.texture_bytes += t.texels().size();
        ++stats_.compact_textures[kind], stats_.compact_bytes[kind] += t.texels().size();
    }
    Texture tex = make_texture(t, packing, t.width > 1 || t.height > 1);
    if (!tex.image) return create_smaller(t);
    if (packing == Packing::Rgba) {
        upload_texels(tex, t, true, t.texels(), 4);
    } else {
        std::vector<uint8_t> packed = pack_texels(t.texels(), packing);
        upload_texels(tex, t, true, packed, packed_bytes(packing));
        unpacked_[next_texture_].packed = std::move(packed);
    }
    const uint32_t id = next_texture_++;
    if (t.replaces) count_replaced(tex, t.texels().size());
    textures_[id] = tex;
    if (names_) {
        const std::string text = "texture " + std::to_string(id) + " (" + std::to_string(t.width) + "x" + std::to_string(t.height) + ")";
        name(VK_OBJECT_TYPE_IMAGE, tex.image, text), name(VK_OBJECT_TYPE_IMAGE_VIEW, tex.view, text);
    }
    return id;
}

// No memory anywhere for a texture's image (each kept one given back, each
// type of memory asked): it is drawn smaller, until the host has all of them
// made again (kRefusedTextures). The run ends only where not one texel fits.
uint32_t VulkanRenderer::create_smaller(const TextureData& t) {
    g_left_out |= kRefusedTextures;
    if (!std::exchange(told_smaller_, true))
        std::fprintf(stderr, "qilin: %s has no memory for a %ux%u texture: some are drawn smaller until there is (said once)%s%s\n", device_name_.c_str(), t.width, t.height,
                     memory_budget_ ? "; " : "", memory_text().c_str());
    TextureData less;
    const uint32_t side = std::max(t.width, t.height) / 4;
    if (t.dims() == 2 && side >= 4) {
        try {
            if (t.blocks == Blocks::None) {
                less = t;
                if (!shrink_to_fit(less, side)) less = {};
            } else if (t.levels > 2) {
                const std::span<const uint8_t> rest = t.texels().subspan(t.level_offset(0, 2));
                less.width = t.level_width(2), less.height = t.level_height(2), less.levels = t.levels - 2, less.blocks = t.blocks;
                less.rgba.assign(rest.begin(), rest.end());
            }
        } catch (const std::bad_alloc&) {
            less = {};
        }
    }
    if (!less.width) {  // one texel of its kind, grey
        less = {};
        less.width = less.height = 1, less.depth = t.depth > 1 ? 2 : 1, less.faces = t.faces;
        for (uint32_t k = 0; k < less.depth * less.faces; ++k) less.rgba.insert(less.rgba.end(), {128, 128, 128, 255});
    }
    less.linear = t.linear, less.replaces = t.replaces;
    return create_texture(less);
}

VulkanRenderer::Texture VulkanRenderer::make_texture(const TextureData& t, Packing packing, bool may_refuse) {
    const uint32_t layers = t.faces;
    VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    info.imageType = t.dims() == 3 ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D;
    info.flags = t.faces == 6 ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0;
    info.format = t.blocks == Blocks::Bc1   ? VK_FORMAT_BC1_RGBA_UNORM_BLOCK
                  : t.blocks == Blocks::Bc2 ? VK_FORMAT_BC2_UNORM_BLOCK
                  : t.blocks == Blocks::Bc3 ? VK_FORMAT_BC3_UNORM_BLOCK
                  : t.blocks == Blocks::Bc7 ? VK_FORMAT_BC7_UNORM_BLOCK
                  : packing == Packing::GreyAlpha || packing == Packing::RedGreen ? VK_FORMAT_R8G8_UNORM
                  : packing != Packing::Rgba      ? VK_FORMAT_R8_UNORM
                                                  : VK_FORMAT_R8G8B8A8_UNORM;
    if (!takes(t))
        stop_run("renderer: BC blocks for a device or shape that doesn't take them");
    info.extent = {t.width, t.height, t.depth};
    info.mipLevels = t.levels;
    info.arrayLayers = layers;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.tiling = VK_IMAGE_TILING_OPTIMAL;
    info.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    Texture tex;
    const VkResult image = vkCreateImage(device_, &info, nullptr, &tex.image);
    if (may_refuse && ran_out(image)) return {};
    check(image, "vkCreateImage");
    VkMemoryRequirements req{};
    vkGetImageMemoryRequirements(device_, tex.image, &req);
    if (pool_take(req, memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT), tex)) {
        check(vkBindImageMemory(device_, tex.image, texture_blocks_[tex.pooled - 1].memory, tex.pool_offset), "vkBindImageMemory");
    } else {
        {
            const bool was = std::exchange(may_refuse_, may_refuse);
            tex.memory = image_memory(req);
            may_refuse_ = was;
        }
        if (!tex.memory) {
            vkDestroyImage(device_, tex.image, nullptr);
            return {};
        }
        if (away_) g_left_out |= kRefusedTextures;
        check(vkBindImageMemory(device_, tex.image, tex.memory, 0), "vkBindImageMemory");
    }
    VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    view.image = tex.image;
    view.viewType = t.faces == 6 ? VK_IMAGE_VIEW_TYPE_CUBE : t.dims() == 3 ? VK_IMAGE_VIEW_TYPE_3D : VK_IMAGE_VIEW_TYPE_2D;
    view.format = info.format;
    view.components = packing_swizzle(packing);
    view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, t.levels, 0, layers};
    check(vkCreateImageView(device_, &view, nullptr, &tex.view), "vkCreateImageView");
    tex.width = t.width, tex.height = t.height, tex.depth = t.depth, tex.levels = t.levels, tex.faces = t.faces, tex.blocks = t.blocks;
    tex.packing = packing;
    return tex;
}

// A packed texture as RGBA8 with no swizzle, for a draw sampling it with
// a border (made once, until its texels change).
VkImageView VulkanRenderer::unpacked_view(uint32_t id) {
    const Texture& tex = textures_.at(id);
    Unpacked& u = unpacked_.at(id);
    if (!u.rgba.view) {
        // (Not at every such draw: each unpacks it whole and waits for the GPU.)
        const auto now = std::chrono::steady_clock::now();
        if (unpacked_refused_ && now - *unpacked_refused_ < std::chrono::seconds(1)) return tex.view;
        TextureData full;
        full.width = tex.width, full.height = tex.height, full.depth = tex.depth, full.levels = tex.levels, full.faces = tex.faces;
        full.rgba = unpack_texels(u.packed, tex.packing);
        u.rgba = make_texture(full, Packing::Rgba, true);
        if (!u.rgba.image) return unpacked_refused_ = now, tex.view;  // (no memory: as it is, asked again in a second)
        unpacked_refused_.reset();
        upload_texels(u.rgba, full, true, full.rgba, 4);
    }
    return u.rgba.view;
}

bool VulkanRenderer::update_texture(uint32_t id, const TextureData& t) {
    if (!t.has_complete_data()) return false;
    struct Timed {  // into costs_
        Costs& c;
        std::chrono::steady_clock::time_point t0 = std::chrono::steady_clock::now();
        ~Timed() { ++c.textures, c.texture_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(); }
    } timed{costs_};
    auto it = textures_.find(id);
    if (it == textures_.end()) return false;
    Texture& x = it->second;
    if (x.width != t.width || x.height != t.height || x.depth != t.depth || x.levels != t.levels || x.faces != t.faces || x.blocks != t.blocks)
        return false;
    if (x.packing == Packing::Rgba) {  // takes any texels
        count_replaced(x, t.replaces ? t.texels().size() : 0);
        upload_texels(x, t, false, t.texels(), 4);
        return true;
    }
    if (packing_for(t.texels()) != x.packing) return false;  // a texture of its own
    count_replaced(x, t.replaces ? t.texels().size() : 0);
    Unpacked& u = unpacked_.at(id);
    u.packed = pack_texels(t.texels(), x.packing);
    upload_texels(x, t, false, u.packed, packed_bytes(x.packing));
    if (u.rgba.view) {  // made again if a draw needs it
        if (texture_views_[id & 255].id == id) texture_views_[id & 255] = {};
        dead_textures_.push_back(u.rgba);
        u.rgba = {};
    }
    return true;
}

void VulkanRenderer::upload_texels(Texture& to, const TextureData& t, bool fresh, std::span<const uint8_t> texels, uint32_t texel_bytes) {
    // Into a new image: in the submission's upload commands, which run
    // before the frame's (submit), the open pass left as it is; so too into
    // one no draw of this submission samples (a film's picture, given new
    // texels each frame before it's drawn, ended the pass every time). Into
    // one that draws have sampled already: here, in order. The pass is then
    // left closed: the next draw opens it again, so consecutive uploads need
    // no attachment loads and stores between them.
    const VkImage image = to.image;
    const bool before = fresh || (to.sampled != submissions_ && to.written != submissions_);
    if (!before) end_pass(EndWhy::Upload);
    record();
    if (stats_.on) ++stats_.uploads, stats_.upload_bytes += texels.size();
    // Where the texels come from: the ring, else a buffer freed after the
    // submission, else (no memory for one) the ring a piece at a time.
    VkBuffer from = VK_NULL_HANDLE;
    VkDeviceSize base = 0;
    const VkDeviceSize bytes = std::max<VkDeviceSize>(texels.size(), 4);
    if (bytes <= ring_size_ / 2) {
        base = ring_alloc(bytes, 16, texels.empty() ? nullptr : texels.data());  // may submit first: then this goes in the next
        from = ring_;
    } else {
        from = staging_buffer(bytes, [&](uint8_t* mapped) { std::memcpy(mapped, texels.data(), texels.size()); });
    }
    record();
    VkCommandBuffer cmd = before ? upload_commands() : cmd_;
    if (!before) to.written = submissions_;
    VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    if (!fresh) {  // after every earlier draw's sampling, in this submission or one before
        b.srcStageMask = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
        b.srcAccessMask = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
    }
    b.dstStageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
    b.dstAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    b.oldLayout = fresh ? VK_IMAGE_LAYOUT_UNDEFINED : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = image;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, t.levels, 0, t.faces};
    VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dep.imageMemoryBarrierCount = 1;
    dep.pImageMemoryBarriers = &b;
    vkCmdPipelineBarrier2(cmd, &dep);
    if (from) {
        // One region inline for a single-level texture; the offsets a running
        // sum (level_offset is a sum over the levels before).
        const uint32_t region_count = t.faces * t.levels;
        VkBufferImageCopy single{};
        std::vector<VkBufferImageCopy> multiple;
        if (region_count > 1) multiple.resize(region_count);
        std::span<VkBufferImageCopy> regions = region_count == 1 ? std::span(&single, 1) : std::span(multiple);
        uint32_t region = 0;
        size_t offset = 0;
        for (uint32_t f = 0; f < t.faces; ++f)
            for (uint32_t l = 0; l < t.levels; ++l) {
                VkBufferImageCopy& r = regions[region++];
                r.bufferOffset = base + offset / 4 * texel_bytes;  // (texels of 4 bytes or blocks: as they are)
                r.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, l, f, 1};
                r.imageExtent = {t.level_width(l), t.level_height(l), t.level_depth(l)};
                offset += t.level_bytes(l);
            }
        vkCmdCopyBufferToImage(cmd, from, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, uint32_t(regions.size()), regions.data());
    } else {
        size_t offset = 0;
        for (uint32_t f = 0; f < t.faces; ++f)
            for (uint32_t l = 0; l < t.levels; offset += t.level_bytes(l), ++l) {
                const uint32_t unit = t.blocks == Blocks::None ? 1 : 4;  // texels to a row of what is stored
                const uint32_t w = t.level_width(l), h = t.level_height(l), rows = (h + unit - 1) / unit;
                const size_t row = t.level_bytes(l) / 4 * texel_bytes / (size_t(rows) * t.level_depth(l));
                const uint8_t* at = texels.data() + offset / 4 * texel_bytes;
                const uint32_t most = std::max(uint32_t(kRingPiece / row), 1u);
                for (uint32_t z = 0; z < t.level_depth(l); ++z)
                    for (uint32_t y = 0; y < rows;) {
                        const uint32_t count = std::min(most, rows - y);
                        VkBufferImageCopy r{};
                        r.bufferOffset = ring_alloc(count * row, 16, at);  // (may submit the pieces before)
                        record();
                        cmd = before ? upload_commands() : cmd_;
                        r.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, l, f, 1};
                        r.imageOffset = {0, int32_t(y * unit), int32_t(z)};
                        r.imageExtent = {w, std::min(count * unit, h - y * unit), 1};
                        vkCmdCopyBufferToImage(cmd, ring_, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &r);
                        at += count * row, y += count;
                    }
            }
        if (!before) to.written = submissions_;
    }
    b.srcStageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
    b.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    b.dstStageMask = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
    b.dstAccessMask = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
    b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    b.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    vkCmdPipelineBarrier2(cmd, &dep);
    stats_.barriers += 2;
}

void VulkanRenderer::destroy_texture(uint32_t id) {
    if (auto rt = render_targets_.find(id); rt != render_targets_.end()) {
        if (id == current_rt_) end_pass(EndWhy::Destroy), current_rt_ = 0, rt_depth_ = Renderer::kDeviceDepth;
        dead_targets_.push_back(rt->second);
        render_targets_.erase(rt);
        return;
    }
    if (auto dt = depth_targets_.find(id); dt != depth_targets_.end()) {
        if (id == rt_depth_) end_pass(EndWhy::Destroy), rt_depth_ = 0;
        dead_targets_.push_back(dt->second);
        depth_targets_.erase(dt);
        return;
    }
    auto it = textures_.find(id);
    if (it == textures_.end()) return;
    if (texture_views_[id & 255].id == id) texture_views_[id & 255] = {};
    count_replaced(it->second, 0);
    dead_textures_.push_back(it->second);
    textures_.erase(it);
    if (auto u = unpacked_.find(id); u != unpacked_.end()) {
        if (u->second.rgba.view) dead_textures_.push_back(u->second.rgba);
        unpacked_.erase(u);
    }
}

// A texture to draw into: B8G8R8A8 as the frame buffers, cleared to zero,
// then readable (draws sample it) until it's drawn into.
void VulkanRenderer::copy_frame_to_target(uint32_t frame_index, uint32_t target_id, const std::vector<CopyRegion>& regions) {
    auto it = render_targets_.find(target_id);
    if (frame_index >= color_.size() || it == render_targets_.end() || regions.empty()) return;
    Target& from = color_[frame_index];
    Target& to = it->second;
    if (to.sx != from.sx || to.sy != from.sy) return;
    // FSR 3 can draw the source scene into a smaller part of the back buffer.
    const bool smaller = frame_index == back_ && in_scene() && (scene_.scale_x != 1 || scene_.scale_y != 1);
    bool copying = false;
    for (CopyRegion r : regions) {
        // Validate in game pixels before scaling. The sums also must not wrap.
        if (!r.width || !r.height ||
            uint64_t{r.sx} + r.width > from.width / from.sx ||
            uint64_t{r.sy} + r.height > from.height / from.sy ||
            uint64_t{r.dx} + r.width > to.width / to.sx ||
            uint64_t{r.dy} + r.height > to.height / to.sy) continue;
        if (!copying) {
            end_pass(EndWhy::Copy);
            if (target_id == current_rt_) {
                current_rt_ = 0;
                rt_depth_ = Renderer::kDeviceDepth;
            }
            record();
            transition(from, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
            copying = true;
        }
        r.sx *= from.sx, r.dx *= to.sx, r.width *= from.sx;
        r.sy *= from.sy, r.dy *= to.sy, r.height *= from.sy;
        VkImageCopy c{};
        c.srcSubresource = c.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        c.srcOffset = {int32_t(r.sx), int32_t(r.sy), 0};
        c.dstOffset = {int32_t(r.dx), int32_t(r.dy), 0};
        c.extent = {r.width, r.height, 1};
        // A later rectangle can overwrite an earlier destination.
        transition(to, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        if (smaller) {
            VkImageBlit b{};
            b.srcSubresource = b.dstSubresource = c.srcSubresource;
            b.srcOffsets[0] = {int32_t(std::lround(r.sx * scene_.scale_x)), int32_t(std::lround(r.sy * scene_.scale_y)), 0};
            b.srcOffsets[1] = {int32_t(std::lround((r.sx + r.width) * scene_.scale_x)), int32_t(std::lround((r.sy + r.height) * scene_.scale_y)), 1};
            b.dstOffsets[0] = {int32_t(r.dx), int32_t(r.dy), 0};
            b.dstOffsets[1] = {int32_t(r.dx + r.width), int32_t(r.dy + r.height), 1};
            vkCmdBlitImage(cmd_, from.image, from.layout, to.image, to.layout, 1, &b, VK_FILTER_LINEAR);
            continue;
        }
        vkCmdCopyImage(cmd_, from.image, from.layout, to.image, to.layout, 1, &c);
    }
    if (copying) transition(to, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
}

Target VulkanRenderer::rescaled(Target& t, uint32_t scale) {
    Target n = create_target(t.format, t.usage, t.aspect, t.width / t.sx, t.height / t.sy, scale);
    if (n.image) copy_scaled(t, n);  // (may_refuse_)
    return n;
}

void VulkanRenderer::copy_scaled(Target& t, Target& n) {
    const VkImageLayout was = t.layout;
    transition(n, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    if (t.aspect == VK_IMAGE_ASPECT_COLOR_BIT) {
        transition(t, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        VkImageBlit blit{};
        blit.srcSubresource = blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        blit.srcOffsets[1] = {int32_t(t.width), int32_t(t.height), 1};
        blit.dstOffsets[1] = {int32_t(n.width), int32_t(n.height), 1};
        vkCmdBlitImage(cmd_, t.image, t.layout, n.image, n.layout, 1, &blit, VK_FILTER_LINEAR);
        if (was == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) transition(n, was);  // sampled between passes, as it was
    } else {
        const VkClearDepthStencilValue zero{};
        const VkImageSubresourceRange range{n.aspect, 0, 1, 0, 1};
        vkCmdClearDepthStencilImage(cmd_, n.image, n.layout, &zero, 1, &range);
    }
}

void VulkanRenderer::set_target_scale(uint32_t id, uint32_t scale) {
    auto it = render_targets_.find(id);
    if (it == render_targets_.end()) return;
    Target& t = it->second;
    const uint32_t most = std::max(max_image_2d_ / std::max(t.width / t.sx, t.height / t.sy), 1u);
    const uint32_t x = scale ? std::min(scale, most) : config_.scale_x, y = scale ? std::min(scale, most) : config_.scale_y;
    if (x == t.sx && y == t.sy) {
        t.own_scale = scale != 0;
        return;
    }
    end_pass(EndWhy::Scale);
    record();
    const MayRefuse may(may_refuse_);
    const Target n = rescaled(t, scale);
    if (!n.image) {  // no memory for it: drawn into as large as it is
        t.own_scale = true;
        return;
    }
    dead_targets_.push_back(t);  // draws before this may still sample it
    t = n;
}

// Every image that isn't at the render resolution made again at it, one at a
// time, the old one gone before the next is made: colour scaled across
// (linear), depth and stencil cleared (the game clears them each frame), so
// that an old depth image can go before its new one. Nothing is in flight.
bool VulkanRenderer::rescale_targets() {
    const auto remake = [&](Target& t) {
        if (t.image && t.sx == config_.scale_x && t.sy == config_.scale_y) return true;
        if (t.aspect != VK_IMAGE_ASPECT_COLOR_BIT) {
            Target old = t;
            t.image = VK_NULL_HANDLE, t.memory = VK_NULL_HANDLE, t.view = t.depth_view = t.stencil_view = VK_NULL_HANDLE;  // (its shape stays)
            drop_target(old);
        }
        record();
        const Target n = rescaled(t, 0);
        if (!n.image) return false;
        submit();
        wait_idle();
        drop_target(t);
        t = n;
        return true;
    };
    for (Target& t : color_)
        if (!remake(t)) return false;
    if (depth_.width && !remake(depth_)) return false;
    for (auto& [id, t] : render_targets_)
        if (!t.own_scale && !remake(t)) return false;  // (a dying character's silhouette, drawn once, stays as sharp as it was)
    for (auto& [id, t] : depth_targets_)
        if (!remake(t)) return false;
    return true;
}

void VulkanRenderer::set_resolution_scale(uint32_t x, uint32_t y) {
    x = std::clamp<uint32_t>(x, 1, 8), y = std::clamp<uint32_t>(y, 1, 8);
    // (No larger than the device's images take: see init.)
    x = std::clamp(max_image_2d_ / config_.width, 1u, x), y = std::clamp(max_image_2d_ / config_.height, 1u, y);
    if (x == config_.scale_x && y == config_.scale_y) return;
    const uint32_t was_x = config_.scale_x, was_y = config_.scale_y;
    end_pass(EndWhy::Scale);
    record();  // (what waits in the upload commands goes with the frame's)
    submit();
    wait_idle();
    // What the next frame makes anew at its size, and the spares, before the new images: at 8x they are some hundreds of MB.
    drop_spare_targets();
    for (Target& t : smaa_images_) drop_target(t);
    for (Target* t : {&fg_hudless_, &fg_with_hud_, &fg_out_}) drop_target(*t);
    fg_due_ = false;
    config_.scale_x = x, config_.scale_y = y;
    // No memory for it: back to the one before, or, as the game starts (at
    // 1x) and where even that fails, half as much until it fits. At 1x there
    // is nothing left to give up, and the run ends as at any other image.
    // (But for a pack's pictures, given up there first.)
    bool before = (was_x > 1 || was_y > 1) && was_x <= x && was_y <= y, pictures = true;
    for (;;) {
        const bool least = config_.scale_x == 1 && config_.scale_y == 1;
        may_refuse_ = !least || pictures, pictures_first_ = !least;
        const bool fits = rescale_targets();
        may_refuse_ = pictures_first_ = false;
        if (fits) break;
        if (least) {
            pictures = false;
            give_up_pictures();
            continue;
        }
        if (std::exchange(before, false)) config_.scale_x = was_x, config_.scale_y = was_y;
        else config_.scale_x = std::max(config_.scale_x / 2, 1u), config_.scale_y = std::max(config_.scale_y / 2, 1u);
    }
    if (config_.scale_x != x || config_.scale_y != y) {
        std::fprintf(stderr, "qilin: %s has no memory for a render scale of %ux%u: %ux%u instead\n", device_name_.c_str(), x, y, config_.scale_x,
                     config_.scale_y);
        went_short(kRefusedScale);
    }
    if (uint64_t(config_.scale_x) * config_.scale_y < uint64_t(was_x) * was_y) again_ = ~0u;
    // The scene FSR 3 was to draw next was of the old size (and may not fit
    // the new images): this frame is drawn as it is, the next starts afresh.
    scene_.active = false;
    scene_.reset = true;
    whole_depth_on_ = false;  // (enlarged to the old size)
    all_sets_anew();
}

void VulkanRenderer::all_sets_anew() {
    release_texture_sets();
    for (Slot& s : slots_) free_texture_sets_.insert(free_texture_sets_.end(), s.released.begin(), s.released.end()), s.released.clear();
    free_texture_sets_.insert(free_texture_sets_.end(), released_sets_.begin(), released_sets_.end());
    released_sets_.clear();
    drawn_.valid = false;
}

// Lowered in the middle of a frame, the render resolution costs that frame
// its depth (rescale_targets); the game goes on.
Target VulkanRenderer::create_needed_target(VkFormat format, VkImageUsageFlags usage, VkImageAspectFlags aspect, uint32_t width, uint32_t height,
                                            uint32_t scale) {
    for (;;) {
        const uint32_t x = config_.scale_x, y = config_.scale_y;
        {
            const MayRefuse may(may_refuse_);
            if (const Target t = create_target(format, usage, aspect, width, height, scale); t.image) return t;
        }
        if (scale <= 1 && x == 1 && y == 1) {  // only a pack's pictures are left to give up
            give_up_pictures();
            return create_target(format, usage, aspect, width, height, scale);
        }
        if (scale > 1) {
            scale /= 2;
            continue;
        }
        set_resolution_scale(std::max(x / 2, 1u), std::max(y / 2, 1u));
        std::fprintf(stderr, "qilin: %s has no memory for another image at a render scale of %ux%u: %ux%u from here on\n", device_name_.c_str(), x, y,
                     config_.scale_x, config_.scale_y);
        went_short(kRefusedScale);
    }
}

bool VulkanRenderer::give_up_pictures() {
    if (!replaced_bytes_) return false;
    std::fprintf(stderr, "qilin: %s has no memory for an image the game needs: %llu MB of replacement pictures are given up for it\n", device_name_.c_str(),
                 static_cast<unsigned long long>(replaced_bytes_ >> 20));
    TextureData one;  // in their places until the host has made them again
    one.width = one.height = 1, one.rgba = {128, 128, 128, 255};
    for (auto& [id, t] : textures_) {
        if (!t.replaces || t.faces != 1 || t.depth != 1) continue;
        Texture n = make_texture(one, Packing::Rgba, true);
        if (!n.image) break;
        upload_texels(n, one, true, one.texels(), 4);
        count_replaced(t, 0);
        dead_textures_.push_back(t);
        if (const auto u = unpacked_.find(id); u != unpacked_.end()) {
            if (u->second.rgba.view) dead_textures_.push_back(u->second.rgba);
            unpacked_.erase(u);
        }
        if (texture_views_[id & 255].id == id) texture_views_[id & 255] = {};
        t = n;
    }
    // (All of them in the host's next round, not some: keep_room.)
    g_short_bytes = uint64_t(1) << 62, g_left_out |= kRefusedTextures;
    end_pass(EndWhy::Scale);
    record();
    submit();
    wait_idle();  // (they go with it)
    return true;
}

uint32_t VulkanRenderer::create_render_target(uint32_t width, uint32_t height, uint32_t scale) {
    Target t = create_needed_target(VK_FORMAT_B8G8R8A8_UNORM,
                             VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                 VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                             VK_IMAGE_ASPECT_COLOR_BIT, width, height, scale);
    // In the upload commands, before the frame's: nothing has used it yet, and the open pass stays open.
    const VkCommandBuffer frame = std::exchange(cmd_, upload_commands());
    transition(t, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    const VkClearColorValue zero{};
    const VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdClearColorImage(cmd_, t.image, t.layout, &zero, 1, &range);
    transition(t, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    cmd_ = frame;
    t.written = t.touched = ~0ull;
    t.blank = true;
    const uint32_t id = next_texture_++;
    render_targets_[id] = t;
    return id;
}

uint32_t VulkanRenderer::create_depth_target(uint32_t width, uint32_t height) {
    Target t = create_needed_target(depth_format_,
                             VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                                 (depth_sampled_ ? VK_IMAGE_USAGE_SAMPLED_BIT : 0),
                             VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT, width, height);
    const VkCommandBuffer frame = std::exchange(cmd_, upload_commands());  // (as create_render_target)
    transition(t, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    const VkClearDepthStencilValue zero{};
    const VkImageSubresourceRange range{t.aspect, 0, 1, 0, 1};
    vkCmdClearDepthStencilImage(cmd_, t.image, t.layout, &zero, 1, &range);
    cmd_ = frame;
    t.written = t.touched = ~0ull;
    const uint32_t id = next_texture_++;
    depth_targets_[id] = t;
    return id;
}

// Two textures for the fragment shader: a depth target's two aspects (or the first alone, enlarge_scene_depth).
void VulkanRenderer::make_pack_layout() {
    VkDescriptorSetLayoutBinding b[2]{};
    for (uint32_t i = 0; i < 2; ++i) {
        b[i].binding = i;
        b[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        b[i].descriptorCount = 1;
        b[i].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    }
    VkDescriptorSetLayoutCreateInfo sl{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    sl.bindingCount = 2;
    sl.pBindings = b;
    check(vkCreateDescriptorSetLayout(device_, &sl, nullptr, &pack_set_layout_), "vkCreateDescriptorSetLayout");
    VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pl.setLayoutCount = 1;
    pl.pSetLayouts = &pack_set_layout_;
    check(vkCreatePipelineLayout(device_, &pl, nullptr, &pack_layout_), "vkCreatePipelineLayout");
}

bool VulkanRenderer::pack_depth(uint32_t depth_id, uint32_t rt_id) {
    auto di = depth_targets_.find(depth_id);
    auto rti = render_targets_.find(rt_id);
    if (!depth_sampled_ || di == depth_targets_.end() || rti == render_targets_.end()) return false;
    Target& from = di->second;
    Target& to = rti->second;
    if (from.width < to.width || from.height < to.height) return false;
    if (!pack_pipeline_) {
        if (!pack_set_layout_) make_pack_layout();
        const std::span<const uint32_t> code[2] = {depth_pack_spirv::kDepthPack_vert, depth_pack_spirv::kDepthPack_frag};
        VkShaderModule modules[2] = {};
        VkPipelineShaderStageCreateInfo stages[2]{};
        for (int i = 0; i < 2; ++i) {
            VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
            mi.codeSize = code[i].size_bytes();
            mi.pCode = code[i].data();
            check(vkCreateShaderModule(device_, &mi, nullptr, &modules[i]), "vkCreateShaderModule");
            stages[i].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
            stages[i].stage = i ? VK_SHADER_STAGE_FRAGMENT_BIT : VK_SHADER_STAGE_VERTEX_BIT;
            stages[i].module = modules[i];
            stages[i].pName = "main";
        }
        VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
        ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
        vp.viewportCount = vp.scissorCount = 1;
        VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
        rs.polygonMode = VK_POLYGON_MODE_FILL;
        rs.lineWidth = 1.0f;
        VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
        ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
        VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
        VkPipelineColorBlendAttachmentState att{};
        att.colorWriteMask = 0xF;
        VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        cb.attachmentCount = 1;
        cb.pAttachments = &att;
        const VkDynamicState dynamic[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        VkPipelineDynamicStateCreateInfo dyn{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
        dyn.dynamicStateCount = 2;
        dyn.pDynamicStates = dynamic;
        const VkFormat format = to.format;
        VkPipelineRenderingCreateInfo ri{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
        ri.colorAttachmentCount = 1;
        ri.pColorAttachmentFormats = &format;
        VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
        info.pNext = &ri;
        info.stageCount = 2;
        info.pStages = stages;
        info.pVertexInputState = &vi;
        info.pInputAssemblyState = &ia;
        info.pViewportState = &vp;
        info.pRasterizationState = &rs;
        info.pMultisampleState = &ms;
        info.pDepthStencilState = &ds;
        info.pColorBlendState = &cb;
        info.pDynamicState = &dyn;
        info.layout = pack_layout_;
        check(vkCreateGraphicsPipelines(device_, pipeline_cache_, 1, &info, nullptr, &pack_pipeline_), "vkCreateGraphicsPipelines");
        for (VkShaderModule m : modules) vkDestroyShaderModule(device_, m, nullptr);
    }
    // Outside the pass: the next one takes the current target and depth back
    // into their attachment layouts.
    end_pass(EndWhy::PackDepth);
    record();
    // Views of each aspect alone (sampling reads one), made once and kept
    // with the target: two view creations at every shadow pass before.
    auto aspect_view = [&](VkImageAspectFlags aspect, VkImageView& out) {
        if (out) return;
        VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        view.image = from.image;
        view.viewType = VK_IMAGE_VIEW_TYPE_2D;
        view.format = from.format;
        view.subresourceRange = {aspect, 0, 1, 0, 1};
        check(vkCreateImageView(device_, &view, nullptr, &out), "vkCreateImageView");
    };
    aspect_view(VK_IMAGE_ASPECT_DEPTH_BIT, from.depth_view);
    aspect_view(VK_IMAGE_ASPECT_STENCIL_BIT, from.stencil_view);
    transition(from, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL);
    transition(to, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    SamplerDesc point;
    point.u = point.v = Address::Clamp;
    point.mag = point.min = Filter::Nearest;
    point.anisotropy = 0;
    const VkSampler pnt = sampler(point);
    const VkDescriptorImageInfo inputs[2] = {{pnt, from.depth_view, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL},
                                             {pnt, from.stencil_view, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL}};
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool = descriptor_pool_;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &pack_set_layout_;
    VkDescriptorSet set = VK_NULL_HANDLE;
    check(vkAllocateDescriptorSets(device_, &ai, &set), "vkAllocateDescriptorSets");
    VkWriteDescriptorSet w[2]{};
    for (uint32_t i = 0; i < 2; ++i) {
        w[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        w[i].dstSet = set;
        w[i].dstBinding = i;
        w[i].descriptorCount = 1;
        w[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        w[i].pImageInfo = &inputs[i];
    }
    vkUpdateDescriptorSets(device_, 2, w, 0, nullptr);
    VkRenderingAttachmentInfo ca{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    ca.imageView = to.view;
    ca.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    load_nothing(ca);  // every texel is written
    ca.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    VkRenderingInfo rinfo{VK_STRUCTURE_TYPE_RENDERING_INFO};
    rinfo.renderArea = {{0, 0}, {to.width, to.height}};
    rinfo.layerCount = 1;
    rinfo.colorAttachmentCount = 1;
    rinfo.pColorAttachments = &ca;
    vkCmdBeginRendering(cmd_, &rinfo);
    const VkViewport viewport{0, 0, float(to.width), float(to.height), 0, 1};
    const VkRect2D scissor{{0, 0}, {to.width, to.height}};
    vkCmdBindPipeline(cmd_, VK_PIPELINE_BIND_POINT_GRAPHICS, pack_pipeline_);
    vkCmdSetViewport(cmd_, 0, 1, &viewport);
    vkCmdSetScissor(cmd_, 0, 1, &scissor);
    vkCmdBindDescriptorSets(cmd_, VK_PIPELINE_BIND_POINT_GRAPHICS, pack_layout_, 0, 1, &set, 0, nullptr);
    vkCmdDraw(cmd_, 3, 1, 0, 0);
    vkCmdEndRendering(cmd_);
    transition(to, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    drawn_.valid = false;  // its pipeline, viewport and scissor are this pass's now
    return true;
}

void VulkanRenderer::set_render_target(uint32_t id, uint32_t depth) {
    if (id == current_rt_ && depth == rt_depth_) return;
    if (id && !render_targets_.count(id)) stop_run("renderer: no render target " + std::to_string(id));
    if (depth && !(id == 0 && depth == kDeviceDepth)) {  // (the back buffer with the device's depth buffer, or none if it has none)
        const Target& rt = id ? render_targets_.at(id) : color_[back_];
        const Target* dt = depth == kDeviceDepth ? (depth_.image ? &depth_ : nullptr)
                                                  : (depth_targets_.count(depth) ? &depth_targets_.at(depth) : nullptr);
        if (!dt || dt->width < rt.width || dt->height < rt.height)
            stop_run("renderer: depth buffer " + std::to_string(depth) + " doesn't fit render target " + std::to_string(id));
    }
    // From the back buffer to a texture and back: its pass is left open
    // where the texture's can run before it (held_).
    if (pass_open_ && !held_.on && current_rt_ == 0 && id && depth != kDeviceDepth) {
        hold_pass();
    } else {
        end_pass(EndWhy::SetTarget);
        if (held_.on && id == held_.rt && depth == held_.depth) return take_held();
        if (held_.on && (!id || depth == kDeviceDepth)) release_held();
    }
    current_rt_ = id;
    rt_depth_ = depth;
}

// A projection of the scene (as draw() worked it out) kept for the mask:
// drawn into it when the pass it's in ends (end_pass), in the same submission.
void VulkanRenderer::mark_shadow(const DrawCmd& c, const DrawRecord& r) {
    if (shadow_mask_ready_ < 0) shadow_mask_ready_ = make_shadow_mask();
    if (!shadow_mask_ready_ || shadow_mark_passes_ >= shadow_mark_most_ || !c.vs_code || !c.fs_code) return;
    PipelineKey k;
    k.vs = c.vs_key, k.fs = c.fs_key, k.inputs = c.inputs, k.constant_inputs = c.constant_inputs & c.inputs;
    k.primitive = topology_class(c.primitive), k.depth = 1;
    const VkPipeline p = [&]() -> VkPipeline {
        Later& l = shadow_mark_pipelines_[k];
        if (l.done) return l.made;
        return made_later(l, [this, k, vs = shader(c.vs_key, c.vs_code), fs = shader(c.fs_key, c.fs_code)] {
            VkResult failed = VK_SUCCESS;
            return make_pipeline(k, vs, fs, true, &failed);
        });
    }();
    if (!p) return;  // (being made: this shadow isn't marked yet)
    DrawRecord& m = shadow_marks_.emplace_back(r);
    m.build.reset();
    m.pipeline = p;
    m.mark = true;
    m.depth_write = m.stencil_test = false;  // the scene's depth and stencil stay as they are
}

void VulkanRenderer::draw(const DrawCmd& c) {
    const bool indexed = c.indices || c.indices_u16;
    if (c.vertex_count == 0 || (indexed && c.index_count == 0)) return;
    if (scene_.ended && (c.depth_write || (c.after_scene && c.depth_test))) enlarge_scene_depth();
    // Each stage's view; a render target sampled here must be ready to
    // read: its last pass ended and the image made readable, outside any pass.
    VkImageView views[kSamplers] = {};
    for (uint32_t i = 0; i < kSamplers; ++i) {
        if (!c.textures[i]) continue;
        ViewSlot& known = texture_views_[c.textures[i] & 255];
        if (known.id != c.textures[i])
            if (auto it = textures_.find(c.textures[i]); it != textures_.end()) known = {c.textures[i], it->second.view, it->second.packing != Packing::Rgba, &it->second};
        if (known.id == c.textures[i]) {
            if (held_.on && known.texture->written == submissions_) end_pass(EndWhy::SampleTarget);  // written by the frame's commands: this comes after them
            const SamplerDesc& sd = c.samplers[i];
            views[i] = known.packed && (sd.u == Address::Border || sd.v == Address::Border || sd.w == Address::Border) ? unpacked_view(known.id) : known.view;
            continue;
        }
        auto rt = render_targets_.find(c.textures[i]);
        if (rt == render_targets_.end()) continue;
        views[i] = rt->second.view;
        if (c.textures[i] == current_rt_) stop_run("renderer: a draw samples the texture it draws into");
        if (held_.on && rt->second.written == stretch_) end_pass(EndWhy::SampleTarget);
        if (rt->second.layout != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) {
            end_pass(EndWhy::SampleTarget);
            record();
            transition(rt->second, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        }
    }
    std::shared_ptr<Build> pending;
    const VkPipeline pl = pipeline(c, &pending);
    // Room for the whole draw in the ring first, so nothing below starts a
    // new submission halfway through its data.
    const VkDeviceSize need = VkDeviceSize(std::popcount(c.constant_inputs)) * 32 + (indexed ? VkDeviceSize(c.index_count) * 4 + 4 : 0) +
                              3 * (nv2a::kVsUniformVec4s * 16 + uniform_align_);
    if (!ring_room(need)) return void(draw_left_out());
    if (near_on_ && near_used_ + 3 * (nv2a::kVsUniformVec4s * 16 + uniform_align_) > kNearBytes) {  // full: the rest in the ring
        near_on_ = false, uniforms_mapped_ = ring_mapped_;
        for (UniformCopy& u : last_uniforms_) u.valid = false;
    }
    // The vertices the draw brings (attributes neither in the arena nor
    // constant) get vertex indices of their own, before anything goes into
    // the ring (the last resort starts a new submission).
    uint32_t in_arena = 0;
    for (uint32_t n = 0; n < 16; ++n) in_arena |= uint32_t(c.arena[n] != DrawCmd::kNoArena) << n;
    const uint32_t brought = c.inputs & ~c.constant_inputs & ~in_arena;
    const bool vast = brought && c.vertex_count > kSegment;  // more than a segment: buffers of the draw's own, freed after the submission
    uint32_t own = brought && !vast ? own_vertices(c.vertex_count) : 0;
    // No memory for their segment, or for a vast draw's buffers: through the
    // ring, if it holds them, or the draw is left out.
    bool by_ring = false;
    std::array<VkBuffer, 16> vast_buffers{};
    for (uint32_t m = brought; m; m &= m - 1) {
        const uint32_t n = uint32_t(std::countr_zero(m));
        if (vast) {
            const size_t bytes = size_t(c.vertex_count) * 16;
            vast_buffers[n] = staging_buffer(bytes, [&](uint8_t* to) { std::memcpy(to, c.attributes[n], bytes); });
        }
        by_ring = by_ring || !(vast ? vast_buffers[n] != VK_NULL_HANDLE : segment(n, own, true) != nullptr);
    }
    if (by_ring) {
        own = 0;
        if (!ring_room(need + VkDeviceSize(std::popcount(brought)) * (VkDeviceSize(c.vertex_count) * 16 + 16))) return void(draw_left_out());
    }
    const Part part = [&]() -> Part {
        if (!current_rt_) return {};
        const Target& t = target();
        Part all = whole_of(t);
        if (!c.covers.w || !c.covers.h) return all;
        const int32_t x = int32_t(t.sx), y = int32_t(t.sy);
        return {std::clamp(c.covers.x * x, 0, all.x1), std::clamp(c.covers.y * y, 0, all.y1), std::clamp((c.covers.x + int32_t(c.covers.w)) * x, 0, all.x1),
                std::clamp((c.covers.y + int32_t(c.covers.h)) * y, 0, all.y1)};
    }();
    next_part_ = part;
    begin_pass();

    const VkDeviceSize fs_bytes = nv2a::kFsUniformVec4s * 16;

    float shader_bias[4] = {};  // (nv2a::kShaderLodBias)
    // The texture set: the four views and samplers (set 1, texture_set),
    // the same set for the same ones from frame to frame.
    DescriptorKey key{};
    for (uint32_t i = 0; i < kSamplers; ++i) {
        if (!views[i]) continue;
        SamplerPick& p = picked_[i];
        const float bias = in_scene() && c.samplers[i].mipmaps ? scene_.lod_bias : 0.0f;
        if constexpr (nv2a::kShaderLodBias)
            if (lod_bias_max_ == 0 && c.samplers[i].mipmaps && std::isfinite(c.samplers[i].lod_bias))
                shader_bias[i] = std::clamp(c.samplers[i].lod_bias + bias, -15.0f, 15.0f);
        if (!p.sampler || p.anisotropy != anisotropy_ || p.lod_bias != bias || !(p.wanted == c.samplers[i])) {
            SamplerDesc d = p.wanted = c.samplers[i];
            d.lod_bias += bias;
            p.anisotropy = anisotropy_, p.lod_bias = bias, p.sampler = sampler(d);
        }
        key.views[i] = views[i], key.samplers[i] = p.sampler;
    }
    const VkDescriptorSet set = last_set_ && key == last_key_ ? last_set_ : texture_set(key);
    last_key_ = key, last_set_ = set;

    // What the draw records: now, or after the draws kept before it.
    DrawRecord r;
    // Each attribute's binding: its segment, offset by how far its index there
    // is past the draw's lowest, which is the draw's first vertex (vkCmdDraw's
    // firstVertex, vkCmdDrawIndexed's vertexOffset). A draw whose
    // attributes all start at one index, as nearly all do, binds each at
    // its segment's start, as the draw before did. A constant attribute is
    // one vec4 in the ring, where it is if the last draw's was the same.
    uint32_t lowest = UINT32_MAX;
    for (uint32_t m = c.inputs & ~c.constant_inputs; m; m &= m - 1) {
        const uint32_t n = uint32_t(std::countr_zero(m));
        lowest = std::min(lowest, ((brought >> n & 1) ? own : c.arena[n]) % kSegment);
    }
    if (lowest == UINT32_MAX) lowest = 0;
    r.inputs = c.inputs;
    for (uint32_t m = c.inputs; m; m &= m - 1) {
        const uint32_t n = uint32_t(std::countr_zero(m));
        if (c.constant_inputs >> n & 1) {
            ConstantCopy& k = last_constants_[n];
            if (!k.valid || !same_vec4s(k.value, c.attributes[n], 1)) {
                k.at = ring_alloc(16, 16, c.attributes[n]);
                std::memcpy(k.value, c.attributes[n], sizeof k.value);
                k.valid = true;
            }
            r.buffers[n] = ring_, r.offsets[n] = k.at;
            continue;
        }
        if (by_ring && (brought >> n & 1)) {  // (its vertices from 0)
            r.buffers[n] = ring_, r.offsets[n] = ring_alloc(VkDeviceSize(c.vertex_count) * 16, 16, c.attributes[n]);
            continue;
        }
        if (vast && (brought >> n & 1)) {  // (its vertices from 0; an arena run has no room for as many)
            r.buffers[n] = vast_buffers[n], r.offsets[n] = 0;
            continue;
        }
        const uint32_t at = (brought >> n & 1) ? own : c.arena[n];
        const Segment* const s = segment(n, at, true);
        if (!s) {  // (what lies in the arena was written there: its segment is)
            draw_left_out();
            return;
        }
        const Segment& to = *s;
        if (!(plane_inputs_.load(std::memory_order_relaxed) >> n & 1)) plane_inputs_ |= 1u << n;
        if (brought >> n & 1) stats_.own_inputs |= 1u << n;
        else stats_.arena_inputs |= 1u << n, stats_.arena_end = std::max(stats_.arena_end, at + c.vertex_count);
        if (brought >> n & 1) std::memcpy(to.mapped.load(std::memory_order_relaxed) + size_t(at % kSegment) * 16, c.attributes[n], size_t(c.vertex_count) * 16);
        if (!(brought >> n & 1) && stats_.on) stats_.arena_drawn += VkDeviceSize(c.vertex_count) * 16;
        r.buffers[n] = (brought >> n & 1) ? to.buffer : card_vertices(to, n, at, c.vertex_count), r.offsets[n] = VkDeviceSize(at % kSegment - lowest) * 16;
    }
    VkDeviceSize index_at = 0;
    if (c.indices) index_at = ring_alloc(VkDeviceSize(c.index_count) * 4, 4, c.indices);
    else if (c.indices_u16) index_at = ring_alloc(VkDeviceSize(c.index_count) * 2, 2, c.indices_u16);
    // The two uniform blocks (set 0), each copied only when it differs from
    // the last draw's where it matters: the vertex block (3 KB) in a vec4
    // its program reads, the combiners' (half a kilobyte) in any byte.
    const float* fs_uniforms = c.fs_uniforms;
    float with_bias[nv2a::kFsUniformVec4s * 4];
    if (std::any_of(std::begin(shader_bias), std::end(shader_bias), [](float v) { return v != 0; })) {
        std::memcpy(with_bias, c.fs_uniforms, sizeof with_bias);
        std::memcpy(with_bias + nv2a::kFsLodBias * 4, shader_bias, sizeof shader_bias);
        fs_uniforms = with_bias;
    }
    const uint32_t uniform_offsets[2] = {put_vertex_uniforms(c), put_uniforms(1, fs_uniforms, fs_bytes, fs_uniforms == c.fs_uniforms ? c.fs_uniforms_id : 0)};
    // FSR 3: last frame's uniforms of a thing that moved on its own (the vec4s its program reads).
    const bool moved = c.vs_uniforms_before && c.vs_program && in_scene() && fsr3_ready_ == 1 && !motion_off_ && c.depth_test &&
                       target_has_depth() && topology_class(c.primitive) == uint8_t(Primitive::Triangles);
    uint32_t before = 0;
    if (moved) {
        before = uint32_t(uniform_alloc(VkDeviceSize(nv2a::kVsUniformVec4s) * 16, nullptr));
        for (const auto& [first, count] : constants_read(c).runs)
            std::memcpy(uniforms_mapped_ + before + size_t(first) * 16, c.vs_uniforms_before + size_t(first) * 4, size_t(count) * 16);
    }
    // (A ring flush above may have ended the pass: make sure it's open.)
    next_part_ = part;
    begin_pass();
    next_part_ = {};
    if (current_rt_) cover(part);
    // What it samples is in use by this submission from here (upload_texels, begin_early).
    for (uint32_t i = 0; i < kSamplers; ++i) {
        if (!views[i]) continue;
        if (const ViewSlot& known = texture_views_[c.textures[i] & 255]; known.id == c.textures[i]) known.texture->sampled = submissions_;
        else if (auto it = textures_.find(c.textures[i]); it != textures_.end()) it->second.sampled = submissions_;
        else if (auto rt = render_targets_.find(c.textures[i]); rt != render_targets_.end() && !early_) rt->second.touched = stretch_;
    }

    r.pipeline = pl, r.build = std::move(pending);
    r.uniform_set = near_on_ ? slots_[slot_].near_set : slots_[slot_].uniform_set, r.texture_set = set;
    r.set_offsets[0] = uniform_offsets[0], r.set_offsets[1] = uniform_offsets[1];
    const int32_t tw = int32_t(target().width), th = int32_t(target().height);
    r.viewport = {0, 0, float(tw), float(th), 0, 1};
    const int64_t ssx = target().sx, ssy = target().sy;  // the scissor is in the game's pixels
    int32_t sx0 = int32_t(std::clamp<int64_t>(int64_t(c.scissor.x) * ssx, 0, tw)), sy0 = int32_t(std::clamp<int64_t>(int64_t(c.scissor.y) * ssy, 0, th));
    int32_t sx1 = int32_t(std::clamp<int64_t>((int64_t(c.scissor.x) + c.scissor.w) * ssx, sx0, tw));
    int32_t sy1 = int32_t(std::clamp<int64_t>((int64_t(c.scissor.y) + c.scissor.h) * ssy, sy0, th));
    if (in_scene()) {
        // FSR 3's scene: the whole picture at the render size in the top
        // left, moved by this frame's jitter (the scissor only scaled: it
        // cuts at the game's edges, which don't move).
        r.viewport = {scene_.jitter_x, scene_.jitter_y, float(tw) * scene_.scale_x, float(th) * scene_.scale_y, 0, 1};
        auto at = [](int32_t v, float k) { return int32_t(std::lround(double(v) * double(k))); };
        sx0 = at(sx0, scene_.scale_x), sx1 = at(sx1, scene_.scale_x), sy0 = at(sy0, scene_.scale_y), sy1 = at(sy1, scene_.scale_y);
        if (c.depth_test || c.depth_write) scene_.depth = rt_depth_;
    }
    if (current_rt_) {  // within the pass's part, as Vulkan asks (where the draw is all the same)
        sx0 = std::clamp(sx0, pass_area_.x0, pass_area_.x1), sx1 = std::clamp(sx1, sx0, pass_area_.x1);
        sy0 = std::clamp(sy0, pass_area_.y0, pass_area_.y1), sy1 = std::clamp(sy1, sy0, pass_area_.y1);
    }
    r.scissor = {{sx0, sy0}, {uint32_t(sx1 - sx0), uint32_t(sy1 - sy0)}};
    // Culling a winding: screen space runs y down as in the framebuffer, so
    // "clockwise" is the same on both.
    r.cull = c.cull == Cull::None ? VK_CULL_MODE_NONE : c.cull == Cull::Clockwise ? VK_CULL_MODE_FRONT_BIT : VK_CULL_MODE_BACK_BIT;
    r.front = VK_FRONT_FACE_CLOCKWISE;  // stable for two-sided colours
    const bool has_depth = target_has_depth();
    r.depth_test = has_depth && (c.depth_test || c.depth_write), r.depth_write = has_depth && c.depth_write;
    r.depth_compare = c.depth_test ? VkCompareOp(c.depth_compare) : VK_COMPARE_OP_ALWAYS;
    r.stencil_test = has_depth && c.stencil_test;
    r.stencil_fail = VkStencilOp(c.stencil_fail), r.stencil_pass = VkStencilOp(c.stencil_pass), r.stencil_depth_fail = VkStencilOp(c.stencil_depth_fail);
    r.stencil_compare = VkCompareOp(c.stencil_compare);
    r.stencil_read = c.stencil_read_mask, r.stencil_write = c.stencil_write_mask, r.stencil_ref = c.stencil_ref;
    std::memcpy(r.blend, c.blend_constant, sizeof r.blend);
    // ZBias (the NV2A's polygon offset): glPolygonOffset's factor and units
    // are Vulkan's slope and constant factors. The slope is the depth's
    // change per pixel, which at a render resolution s times the game's is
    // 1/s of the console's: the factor times s keeps the offset the
    // console's (or, with s across and down differing, no less), else a
    // floor's projected shadows sink into the floor in patches. FSR 3's
    // scene is drawn smaller again (scene_.scale_x, _y): its pixels are the
    // ones that count, or the offset grows by as much (twice the console's
    // in Performance mode) and decals stand off what they lie on.
    const float kx = in_scene() ? scene_.scale_x : 1.0f, ky = in_scene() ? scene_.scale_y : 1.0f;
    r.slope = c.depth_slope * std::max(float(ssx) * kx, float(ssy) * ky);
    r.bias = c.depth_bias;
    r.floor_projection = c.floor_projection;
    r.bias_on = c.depth_bias != 0 || r.slope != 0;
    // Vulkan's clamp has the offset's sign (the two factors have the same).
    r.bias_clamp = bias_clamp_ ? std::copysign(c.depth_bias_limit, r.bias + r.slope) : 0.0f;
    r.line = wide_lines_ ? std::clamp(c.line_width * float(ssy) * ky, 1.0f, line_width_max_) : 1.0f;
    r.topology = kTopology[uint8_t(c.primitive)];
    r.indexed = indexed, r.index_u16 = !c.indices && c.indices_u16;
    r.first_vertex = int32_t(lowest) + (r.index_u16 ? c.base_vertex : 0);
    r.count = indexed ? c.index_count : c.vertex_count;
    r.first_index = uint32_t(index_at / (r.index_u16 ? 2 : 4));  // the ring is the index buffer: index_at is a whole index
    if (moved) {
        ObjectMotion& m = object_motion_.emplace_back();
        m.r = r, m.r.build.reset();
        m.before = before, m.program = c.vs_program, m.vs_key = c.vs_key, m.constant_inputs = c.constant_inputs & c.inputs;
        m.submission = submissions_;
    }
    if (c.floor_projection && r.depth_test && in_scene() && fsr3_ready_ == 1) mark_shadow(c, r);
    if (r.build || !deferred_.empty()) deferred_.push_back(std::move(r));
    else record_draw(r);
}

// A draw's commands, with only the state the command buffer doesn't hold already.
void VulkanRenderer::record_draw(const DrawRecord& r) {
    DrawState& was = drawn_;
    const bool all = !was.valid;
    if (all) {  // nothing bound in this command buffer yet (its first draw needn't be indexed)
        std::fill(std::begin(was.buffers), std::end(was.buffers), VkBuffer(VK_NULL_HANDLE));
        was.index_buffer = VK_NULL_HANDLE;
    }
    ++counts_.draws;
    if (all || was.pipeline != r.pipeline)
        vkCmdBindPipeline(cmd_, VK_PIPELINE_BIND_POINT_GRAPHICS, r.pipeline), was.pipeline = r.pipeline, ++counts_.pipeline_binds;
    // The sets that differ, in one call: set 0 (the uniforms, for new
    // offsets), set 1 (the textures) or both.
    const bool uniforms = all || was.uniform_set != r.uniform_set || was.set_offsets[0] != r.set_offsets[0] || was.set_offsets[1] != r.set_offsets[1];
    const bool textures = all || was.texture_set != r.texture_set;
    if (uniforms || textures) {
        const VkDescriptorSet sets[2] = {r.uniform_set, r.texture_set};
        const uint32_t from = uniforms ? 0 : 1, to = textures ? 2 : 1;
        vkCmdBindDescriptorSets(cmd_, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_layout_, from, to - from, sets + from, uniforms ? 2 : 0,
                                uniforms ? r.set_offsets : nullptr);
        was.uniform_set = r.uniform_set, was.texture_set = r.texture_set;
        was.set_offsets[0] = r.set_offsets[0], was.set_offsets[1] = r.set_offsets[1];
        ++counts_.set_binds;
    }
    // The vertex buffers that differ from what's bound, a call for each run
    // of them: none for a mesh drawn again or another run of the arena.
    uint32_t bind = 0;
    for (uint32_t m = r.inputs; m; m &= m - 1) {
        const uint32_t n = uint32_t(std::countr_zero(m));
        if (was.buffers[n] != r.buffers[n] || was.offsets[n] != r.offsets[n]) bind |= 1u << n;
    }
    if (bind) ++counts_.vertex_bind_draws;
    while (bind) {
        const uint32_t lo = uint32_t(std::countr_zero(bind)), n = uint32_t(std::countr_one(bind >> lo));
        vkCmdBindVertexBuffers(cmd_, lo, n, r.buffers + lo, r.offsets + lo);
        std::copy(r.buffers + lo, r.buffers + lo + n, was.buffers + lo);
        std::copy(r.offsets + lo, r.offsets + lo + n, was.offsets + lo);
        bind &= ~(((1u << n) - 1) << lo);
        ++counts_.vertex_binds;
    }
    if (all || std::memcmp(&was.viewport, &r.viewport, sizeof r.viewport) != 0) vkCmdSetViewport(cmd_, 0, 1, &r.viewport), was.viewport = r.viewport;
    if (all || std::memcmp(&was.scissor, &r.scissor, sizeof r.scissor) != 0) vkCmdSetScissor(cmd_, 0, 1, &r.scissor), was.scissor = r.scissor;
    if (all || was.cull != r.cull) vkCmdSetCullMode(cmd_, r.cull), was.cull = r.cull;
    if (all || was.front != r.front) vkCmdSetFrontFace(cmd_, r.front), was.front = r.front;
    if (all || was.depth_test != r.depth_test) vkCmdSetDepthTestEnable(cmd_, r.depth_test), was.depth_test = r.depth_test;
    if (all || was.depth_write != r.depth_write) vkCmdSetDepthWriteEnable(cmd_, r.depth_write), was.depth_write = r.depth_write;
    if (all || was.depth_compare != r.depth_compare) vkCmdSetDepthCompareOp(cmd_, r.depth_compare), was.depth_compare = r.depth_compare;
    if (all || was.stencil_test != r.stencil_test) vkCmdSetStencilTestEnable(cmd_, r.stencil_test), was.stencil_test = r.stencil_test;
    if (all || was.stencil_fail != r.stencil_fail || was.stencil_pass != r.stencil_pass || was.stencil_depth_fail != r.stencil_depth_fail ||
        was.stencil_compare != r.stencil_compare) {
        vkCmdSetStencilOp(cmd_, VK_STENCIL_FACE_FRONT_AND_BACK, r.stencil_fail, r.stencil_pass, r.stencil_depth_fail, r.stencil_compare);
        was.stencil_fail = r.stencil_fail, was.stencil_pass = r.stencil_pass, was.stencil_depth_fail = r.stencil_depth_fail;
        was.stencil_compare = r.stencil_compare;
    }
    if (all || was.stencil_read != r.stencil_read)
        vkCmdSetStencilCompareMask(cmd_, VK_STENCIL_FACE_FRONT_AND_BACK, r.stencil_read), was.stencil_read = r.stencil_read;
    if (all || was.stencil_write != r.stencil_write)
        vkCmdSetStencilWriteMask(cmd_, VK_STENCIL_FACE_FRONT_AND_BACK, r.stencil_write), was.stencil_write = r.stencil_write;
    if (all || was.stencil_ref != r.stencil_ref)
        vkCmdSetStencilReference(cmd_, VK_STENCIL_FACE_FRONT_AND_BACK, r.stencil_ref), was.stencil_ref = r.stencil_ref;
    if (all || std::memcmp(was.blend, r.blend, sizeof was.blend) != 0) vkCmdSetBlendConstants(cmd_, r.blend), std::memcpy(was.blend, r.blend, sizeof was.blend);
    if (all || was.bias_on != r.bias_on) vkCmdSetDepthBiasEnable(cmd_, r.bias_on), was.bias_on = r.bias_on;
    // Set in every command buffer's first draw, biased or not: `was` keeps the
    // last command buffer's offset, and a biased draw later in this one with
    // the same offset set nothing and was drawn with an undefined one (the
    // projected shadows, often a frame's only biased draws, flickered).
    if (all || (r.bias_on && (was.bias != r.bias || was.slope != r.slope || was.bias_clamp != r.bias_clamp)))
        vkCmdSetDepthBias(cmd_, r.bias, r.bias_clamp, r.slope), was.bias = r.bias, was.slope = r.slope, was.bias_clamp = r.bias_clamp;
    if (all || was.line != r.line) vkCmdSetLineWidth(cmd_, r.line), was.line = r.line;
    if (all || was.topology != r.topology) vkCmdSetPrimitiveTopology(cmd_, r.topology), was.topology = r.topology;
    was.valid = true;
    if (r.indexed) {
        // The ring bound once as the index buffer.
        const VkIndexType type = r.index_u16 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32;
        if (all || was.index_buffer != ring_ || was.index_type != type)
            vkCmdBindIndexBuffer(cmd_, ring_, 0, type), was.index_buffer = ring_, was.index_type = type;
        vkCmdDrawIndexed(cmd_, r.count, 1, r.first_index, r.first_vertex, 0);
    } else {
        vkCmdDraw(cmd_, r.count, 1, uint32_t(r.first_vertex), 0);
    }
    if (check_state_ || watch_recorded_) check_recorded(r);
}

void VulkanRenderer::watch_recorded(bool on) {
    if (on == watch_recorded_) return;
    watch_recorded_ = on;
    recorded_.clear();
    if (check_state_) return;  // in place already
    if (on) state_guard::install();
    else state_guard::remove();
}

// The draw just recorded, against what its command buffer really holds: all
// that record_draw left as it was should be what this draw wants.
void VulkanRenderer::check_recorded(const DrawRecord& r) {
    state_guard::DynamicState want;
    want.viewport = r.viewport, want.scissor = r.scissor, want.cull = r.cull, want.front = r.front;
    want.depth_test = r.depth_test, want.depth_write = r.depth_write, want.depth_compare = r.depth_compare;
    want.stencil_test = r.stencil_test, want.stencil_fail = r.stencil_fail, want.stencil_pass = r.stencil_pass;
    want.stencil_depth_fail = r.stencil_depth_fail, want.stencil_compare = r.stencil_compare;
    want.stencil_read = r.stencil_read, want.stencil_write = r.stencil_write, want.stencil_ref = r.stencil_ref;
    std::copy(std::begin(r.blend), std::end(r.blend), want.blend.begin());
    want.bias_on = r.bias_on, want.bias = r.bias, want.clamp = r.bias_clamp, want.slope = r.slope, want.line = r.line, want.topology = r.topology;
    state_guard::CommandState& state = state_guard::state_of(cmd_);
    std::string wrong = state.draw(r.pipeline, want);
    if (!wrong.empty() && ++state_errors_ <= 20)
        std::fprintf(stderr, "qilin: renderer: draw %u of submission %llu recorded with the wrong state: %s\n", state.draws(),
                     (unsigned long long)submissions_, wrong.c_str());
    // (Not without end, should nobody take them.)
    if (!watch_recorded_ || r.mark || !state.begun() || recorded_.size() >= 4096 || (wrong.empty() && !r.bias_on && !r.floor_projection)) return;
    RecordedDraw& to = recorded_.emplace_back();
    to.submission = submissions_, to.draw = state.draws(), to.floor_projection = r.floor_projection;
    const state_guard::DynamicState& held = state.held();
    to.depth_test = held.depth_test, to.bias_on = held.bias_on, to.bias_held = state.holds(state_guard::CommandState::kBias);
    to.bias = held.bias, to.slope = held.slope, to.asked_bias = r.bias, to.asked_slope = r.slope;
    to.wrong = std::move(wrong);
}

}  // namespace

std::unique_ptr<Renderer> Renderer::create(const Config& config, std::string* error) {
    std::string local;
    auto r = std::make_unique<VulkanRenderer>();
    if (!r->init(config, error ? error : &local)) return nullptr;
    return r;
}

}  // namespace qilin::gfx
