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
#include <type_traits>
#include <set>
#include <mutex>
#include <condition_variable>
#include <deque>
#include <memory>
#include <atomic>
#include <thread>
#include <span>
#include <unordered_map>

#include "fsr/fsr_constants.hpp"
#include "fsr3/fsr3_inputs.hpp"
#include "fsr3/fsr3_upscale.hpp"
#include "fsr3/fsr3_fg.hpp"
#include "gfx.hpp"
#include "nv2a_shaders.hpp"
#include "fatal.hpp"
#include "build_line.hpp"
#include "file_store.hpp"
#include "path.hpp"
#include "spirv.hpp"
#include "state_guard.hpp"
#include "texture.hpp"
#include "vsh.hpp"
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
            hint = "the graphics card ran out of memory: lower the render resolution in the settings menu";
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

[[noreturn]] void stop_run(const std::string& text) {
    std::fflush(stdout);
    qilin::say_build_line(stderr);
    std::fprintf(stderr, "qilin: %s\n", text.c_str());
    qilin::report_fatal(text.c_str());  // shown on iPadOS (fatal.hpp)
    std::fflush(stderr);
    // At once, without exit's destructors: they wait on the render thread
    // and the GPU, which after a lost device never answer (the window hung).
    std::_Exit(3);
}
[[noreturn]] void fatal(const char* what, VkResult r) {
    stop_run(std::string("Vulkan: ") + what + " failed: " + vk_result_text(r));
}
void check(VkResult r, const char* what) {
    if (r != VK_SUCCESS) fatal(what, r);
}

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
    VkFormat format = VK_FORMAT_UNDEFINED;
    VkImageUsageFlags usage = 0;
};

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

class VulkanRenderer final : public Renderer {
public:
    ~VulkanRenderer() override { destroy(); }
    bool init(const Config& config, std::string* error);

    const std::string& device_name() const override { return device_name_; }
    const Config& config() const override { return config_; }
    void clear(const Rect* rects, uint32_t count, uint32_t flags, const float rgba[4], float depth, uint32_t stencil) override;
    void present() override;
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
    Counts counts() const override { return counts_; }
    void draw(const DrawCmd& cmd) override;
    void prepare(const DrawCmd& cmd) override;
    uint32_t create_render_target(uint32_t width, uint32_t height, uint32_t scale) override;
    void set_target_scale(uint32_t id, uint32_t scale) override;
    void copy_frame_to_target(uint32_t frame_index, uint32_t target_id, const std::vector<CopyRegion>& regions) override;
    uint32_t create_depth_target(uint32_t width, uint32_t height) override;
    void set_render_target(uint32_t id, uint32_t depth) override;
    bool pack_depth(uint32_t depth_target, uint32_t render_target) override;
    bool packs_depth() const override { return depth_sampled_; }
    void prepare_threads() override {
        for (uint32_t a = 0; a < 16; ++a) plane(a);
    }
    Image read_front_buffer() override { return read(color_[front_]); }
    Image read_front_buffer_full() override { return read(color_[front_], true); }
    void present_again() override;
    bool acquire_early() override;
    void set_picture(const Picture& p) override {
        if (p.vsync != picture_.vsync || p.low_latency != picture_.low_latency) swap_stale_ = true;  // a new swapchain
        picture_ = p;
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
        // The overlay's buffers are a ring of `images`, rewritten (or grown,
        // the old ones destroyed) as each comes round again: as many as the
        // submissions that can be in flight and one more, or a menu drawn
        // with a short swapchain (vsync off, the GPU behind) rewrote buffers
        // the GPU was still reading (a garbled menu, or a fault).
        out.images = std::max<uint32_t>(uint32_t(swap_images_.size()), slot_count_ + 1);
        out.min_images = std::max<uint32_t>(2, uint32_t(swap_images_.size()) - 1);
        return true;
    }
    void set_overlay(std::function<void(void*)> draw) override { overlay_ = std::move(draw); }
    const Picture& picture() const override { return picture_; }
    Picture picture_;
    uint32_t anisotropy_ = 1, max_anisotropy_ = 1;
    std::function<void(void*)> overlay_;
    Image read_back_buffer() override { return read(color_[back_]); }
    Image read_shown(uint32_t width, uint32_t height) override;
    Image read_presented(uint32_t width, uint32_t height) override;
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
        show(color_[front_]);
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

private:
    bool create_instance(std::string* error);
    bool pick_device(std::string* error);
    void create_device();
    // An image of the game's width × height (0: the frame buffers'), made at the render resolution.
    Target create_target(VkFormat format, VkImageUsageFlags usage, VkImageAspectFlags aspect, uint32_t width = 0, uint32_t height = 0,
                         uint32_t scale = 0);
    Target rescaled(Target& t, uint32_t scale);  // an image of its shape at another scale, its picture scaled into it
    Target create_image(VkFormat format, VkImageUsageFlags usage, VkImageAspectFlags aspect, uint32_t width, uint32_t height);
    uint32_t present_scale_[2] = {0, 0};  // the render resolution the present pass's shaders were made for
    // FSR 1 (fsr/): EASU scales the frame to the size it's shown at, RCAS
    // sharpens that, both compute passes into images of that size, which
    // the present pass then samples one to one.
    VkDescriptorSetLayout fsr_set_layout_ = VK_NULL_HANDLE;
    VkPipelineLayout fsr_layout_ = VK_NULL_HANDLE;
    VkPipeline fsr_pipelines_[2] = {};  // EASU, RCAS
    Target fsr_images_[2];              // their outputs
    void fsr_objects(uint32_t width, uint32_t height);  // made, at this size, before the frame's commands
    Target& run_fsr(Target& frame);
    // SMAA 1x (smaa/): edge detection, blending weights and neighbourhood
    // blending, three full-screen passes over the frame at its own size,
    // before FSR and the present pass.
    VkDescriptorSetLayout smaa_set_layout_ = VK_NULL_HANDLE;
    VkPipelineLayout smaa_layout_ = VK_NULL_HANDLE;
    VkPipeline smaa_pipelines_[3] = {};
    Target smaa_images_[3];  // the edges, the blending weights, the result
    uint32_t smaa_area_ = 0, smaa_search_ = 0;  // SMAA's lookup textures
    void smaa_objects(const Target& frame);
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
    bool storage_without_format_ = false;  // the device was made with format-less storage images (FSR 3)
    struct Scene {
        bool active = false;  // this frame's back-buffer draws are FSR 3's scene
        bool ended = false;   // finish_scene ran this frame: draws are as they are
        bool asked = false;   // the game's side ended a scene this frame
        bool reset = true;    // the next run starts its history afresh
        uint32_t width = 0, height = 0;  // the render size, in the back buffer's top left
        float scale_x = 1, scale_y = 1;  // the render size over the back buffer's
        float jitter_x = 0, jitter_y = 0;  // this frame's, render pixels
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
    uint64_t fg_frame_ = 0;
    uint64_t fg_made_ = 0;  // frames made and shown (QILIN_GPU_STATS)
    Target fg_hudless_{}, fg_with_hud_{}, fg_out_{};  // RGBA8, the back buffer's size
    Fsr3UpscaleInput fg_last_{};  // what the scene was upscaled with
    void make_frame_between();  // at the present, before the frame is shown
    Target* scene_depth();      // the depth the scene's draws used
    bool in_scene() const { return scene_.active && !scene_.ended && current_rt_ == 0; }
    void start_scene();                       // at a present, for the next frame
    void finish_scene(const SceneEnd* s);     // FSR 3 over the scene (no camera, nothing known: s null)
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
        if (d == Renderer::kDeviceDepth) return depth_.image ? &depth_ : nullptr;
        auto it = depth_targets_.find(d);
        return it == depth_targets_.end() ? nullptr : &it->second;
    }
    bool target_has_depth() { return depth_target() != nullptr; }
    uint32_t memory_type(uint32_t allowed, VkMemoryPropertyFlags wanted) const;
    VkDeviceMemory image_memory(const VkMemoryRequirements& req);
    void destroy();

    void record();                                   // makes sure the frame's command buffer is recording
    void transition(Target& t, VkImageLayout to, bool discard = false);  // discard: what it holds isn't wanted any more
    void begin_pass();                               // makes sure the render pass is open, applying pending clears
    // What ends a pass (for QILIN_GPU_STATS): each pass on a tile-based GPU
    // stores its attachments, and the one after loads them again.
    enum class EndWhy : uint8_t {
        Other, Present, Show, Flush, Write, Read, Submission, Upload, Destroy, Copy, Scale, CreateTarget, PackDepth, SetTarget, SampleTarget, Count
    };
    void end_pass(EndWhy why = EndWhy::Other);
    bool pass_part_ = false;  // the open pass covers only FSR 3's scene, not the whole back buffer
    // QILIN_GPU_STATS=1: the GPU's work for the frames, printed every 300
    // frames: render passes, what their attachments load and store (the
    // memory traffic a tile-based GPU has for them), why each ended, clears
    // inside passes, texture uploads, the gamma ramp.
    struct GpuStats {
        bool on = false;
        uint64_t frames = 0, passes = 0, target_passes = 0;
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
        double gpu_ms = 0, present_ms = 0;
    } stats_;
    // QILIN_GPU_STATS's timestamps: four a slot (its submission's start and
    // end, the present pass's start and end), and a tick's nanoseconds.
    VkQueryPool times_ = VK_NULL_HANDLE;
    double tick_ns_ = 0;
    void print_stats();
    // Ends the command buffer and submits it, moving to the next slot (which
    // waits for that slot's last submission); the submission can wait for a
    // semaphore before its transfers and signal one when done.
    void submit(VkSemaphore wait = VK_NULL_HANDLE, VkSemaphore signal = VK_NULL_HANDLE);
    void show(Target& frame);                        // to the window: scaled into the swapchain, then presented
    bool make_swapchain(uint32_t width, uint32_t height);
    void recreate_surface();                         // after VK_ERROR_SURFACE_LOST_KHR
    void presented(VkResult shown);                  // what vkQueuePresentKHR's answer asks for
    void suboptimal();                               // the swapchain still works but no longer matches the surface
    void create_draw_objects();
    VkDeviceSize ring_alloc(VkDeviceSize bytes, VkDeviceSize align, const void* data);  // into this submission's ring
    void next_submission();                 // what's recorded submitted, the recording carried on in the next slot
    uint32_t own_vertices(uint32_t count);  // vertex indices for a draw's own vertices
    VkShaderModule shader(uint64_t key, const std::vector<uint32_t>* code);
    struct Build;
    VkPipeline pipeline(const DrawCmd& cmd, std::shared_ptr<Build>* pending);
    VkSampler sampler(const SamplerDesc& d);
    Image read(Target& t, bool full = false);
    void write(Target& t, const Image& image);
    void write(Target& t, const Image& image, uint32_t x, uint32_t y);  // a rectangle of it, in the game's pixels

    Config config_;
    std::string device_name_;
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
    VkExtent2D swap_extent_{};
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
    // the next frame, five times in a row at most. A swapchain that stays
    // suboptimal is made again three times, then used as it is: each remake
    // waits for the device to idle, a stall every frame on a compositor
    // that always says so.
    bool surface_lost_ = false;
    VkResult lost_as_ = VK_ERROR_SURFACE_LOST_KHR;  // what said so (make_swapchain)
    uint32_t surface_losses_ = 0;        // in a row
    uint32_t suboptimal_remakes_ = 0;    // in a row
    bool acquired_suboptimal_ = false;   // the image to present came with VK_SUBOPTIMAL_KHR

    std::vector<Target> color_;  // the flip chain: back_ is drawn to, front_ was presented last
    uint32_t back_ = 0, front_ = 0;
    Target depth_;
    VkFormat depth_format_ = VK_FORMAT_UNDEFINED;
    VkBuffer readback_ = VK_NULL_HANDLE;
    VkDeviceMemory readback_memory_ = VK_NULL_HANDLE;
    VkDeviceSize readback_size_ = 0;

    bool recording_ = false, pass_open_ = false;
    // Vulkan's pipeline cache, loaded from config_.pipeline_cache and saved
    // there a few seconds after the last new pipeline (and at the end).
    VkPipelineCache pipeline_cache_ = VK_NULL_HANDLE;
    bool takes_blocks_ = false;  // BC1-3 textures sampled as they are
public:
    bool takes_blocks() const override { return takes_blocks_; }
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
        std::atomic<bool> failed{false};  // the last save didn't happen: the next present asks again
    } saver_;
    void start_saver();
    void stop_saver();
public:
    void save_caches() {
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
    } last_uniforms_[2];
    uint32_t put_uniforms(uint32_t block, const float* data, VkDeviceSize bytes);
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
    struct PipelineKey {
        uint64_t vs = 0, fs = 0;
        uint32_t inputs = 0, constant_inputs = 0;
        uint8_t primitive = 0, blend = 0, write_mask = 0, factors[4] = {}, ops[2] = {};
        uint8_t depth = 0;  // the target has a depth-stencil attachment
        auto operator<=>(const PipelineKey&) const = default;
    };
    static PipelineKey pipeline_key(const DrawCmd& cmd, bool depth);
    std::map<PipelineKey, VkPipeline> pipelines_;
    // The last pipeline found made, with its key: about two draws in three
    // have the same as the draw before (the map's search was 1.3% of the
    // game thread).
    PipelineKey found_key_{};
    VkPipeline found_ = VK_NULL_HANDLE;
    Costs costs_;
    // marks: for FSR 3's shadow mask (draw_shadow_marks) instead of a frame, the most of each channel kept.
    VkPipeline make_pipeline(const PipelineKey& k, VkShaderModule vs, VkShaderModule fs, bool marks = false) const;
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
    } builder_;
    std::map<PipelineKey, std::shared_ptr<Build>> building_;  // asked for, not yet in pipelines_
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
    uint64_t submissions_ = 0;
    VkDescriptorSetLayout motion_set_layout_ = VK_NULL_HANDLE;
    VkPipelineLayout motion_layout_ = VK_NULL_HANDLE;
    VkDescriptorPool motion_pool_ = VK_NULL_HANDLE;
    std::vector<VkDescriptorSet> motion_sets_;  // one a slot
    VkShaderModule motion_fs_ = VK_NULL_HANDLE;
    std::unordered_map<uint64_t, VkPipeline> motion_pipelines_;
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
    std::map<PipelineKey, VkPipeline> shadow_mark_pipelines_;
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
        std::ofstream out;  // new entries, appended
        // Each pipeline's shaders' sources (library_sources), by key, in
        // the order first seen; stale: one changed, so the file is
        // written again whole at the end.
        std::map<PipelineKey, std::string> sources;
        std::vector<PipelineKey> order;
        bool stale = false;
        std::thread worker;
        std::mutex lock;
        std::condition_variable done;
        std::map<PipelineKey, VkPipeline> made;  // by the worker, not yet taken
        std::set<PipelineKey> claimed;           // made, or being made, by the draws
        bool busy = false;                       // the worker is making `current`
        PipelineKey current{};
        std::atomic<bool> stop{false};
    } library_;
    void write_library_entry(std::ostream& out, const PipelineKey& k, const std::string& sources);
    void write_library();
    void start_library();
    void record_in_library(const PipelineKey& k, const DrawCmd& c);
    void stop_library();
    std::vector<std::pair<SamplerDesc, VkSampler>> samplers_;
    // Each stage's last sampler, as the draw asked for it and at the
    // anisotropy then: most draws ask for the same as the last, and the
    // search through samplers_ was half a percent of the game thread.
    struct SamplerPick {
        SamplerDesc wanted;
        uint32_t anisotropy = 0;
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
    };
    // A packed texture's texels as packed, and (made the first time a draw
    // samples it with a border) the same as RGBA8: a sampler's border colour
    // through a view's swizzle is undefined in core Vulkan.
    struct Unpacked {
        std::vector<uint8_t> packed;
        Texture rgba;
    };
    std::unordered_map<uint32_t, Unpacked> unpacked_;
    VkImageView unpacked_view(uint32_t id);
    // The image, its memory (a piece of a block where one has room) and its view.
    Texture make_texture(const TextureData& t, Packing packing);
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
    void upload_texels(VkImage image, const TextureData& t, bool fresh, const std::vector<uint8_t>& texels, uint32_t texel_bytes);
    std::unordered_map<uint32_t, Texture> textures_;
    // Textures' views by id, a direct-mapped table in front of textures_ for
    // the draws (ids aren't used again; destroy_texture forgets one).
    struct ViewSlot {
        uint32_t id = 0;
        VkImageView view = VK_NULL_HANDLE;
        bool packed = false;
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
    static constexpr size_t kSpareTargets = 8;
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
        VkCommandBuffer cmd = VK_NULL_HANDLE;
        VkFence fence = VK_NULL_HANDLE;
        VkDescriptorPool pool = VK_NULL_HANDLE;  // the presentation passes' sets, this submission
        VkDescriptorSet uniform_set = VK_NULL_HANDLE;  // set 0 over this slot's ring
        VkBuffer ring = VK_NULL_HANDLE;
        VkDeviceMemory ring_memory = VK_NULL_HANDLE;
        uint8_t* ring_mapped = nullptr;
        VkSemaphore acquired = VK_NULL_HANDLE;
        std::vector<Texture> dead;
        std::vector<Target> dead_targets;  // render and depth targets given back, to spare_targets_ once it's done
        std::vector<std::pair<VkBuffer, VkDeviceMemory>> staging;
        std::vector<VkDescriptorSet> released;  // texture sets this submission may read, written again once it's done
        std::vector<std::pair<uint32_t, uint32_t>> arena_freed;  // arena vertices given back while this submission was recorded
        bool pending = false;
        bool timed = false, timed_present = false;  // its timestamps written (QILIN_GPU_STATS)
        // Acquire semaphores this submission waits on: free again once it's done.
        std::vector<VkSemaphore> acquire_waited;
    };
    Slot slots_[kSlots];
    // Semaphores for vkAcquireNextImageKHR, each used again only when the
    // submission that waited on it has finished. (Before, an acquire used the
    // recording slot's own, and an image taken early with one slot's and
    // presented from the other, after a flush in between, left that
    // semaphore's wait still queued when its slot acquired again: Vulkan's
    // VUID-vkAcquireNextImageKHR-semaphore-01779.)
    std::vector<VkSemaphore> acquire_free_;
    VkSemaphore take_acquire_semaphore();
    // The vertex planes (docs/graphics.md, "Vertex planes"): a buffer for
    // each attribute, made when one is first written, holding a vec4 for
    // every vertex index. Indices below arena_vertices_ are the arena's, kept
    // from frame to frame (first-fit over the free ranges); each slot has
    // kSlotVertices after them for the draws' own vertices, taken in order
    // as the ring is (slot_vertices_ of them so far). A draw's attributes
    // all at one index are bound at their planes' starts, the index its
    // first vertex: the bindings stay as they are from draw to draw.
    struct Plane {
        VkBuffer buffer = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        uint8_t* mapped = nullptr;
    } planes_[16];
    Plane& plane(uint32_t attribute) { return planes_[attribute].buffer ? planes_[attribute] : make_plane(attribute); }
    Plane& make_plane(uint32_t attribute);
    uint32_t arena_vertices_ = 0;  // the arena's size, by the GPU's memory (create_draw_objects)
    std::map<uint32_t, uint32_t> arena_free_;  // first vertex → vertices, merged with neighbours
    // Vertices given back while this submission is recorded: its slot's at
    // the submission (as dead_textures_), so that a wait_idle while
    // recording, which retires the recording slot too, keeps them.
    std::vector<std::pair<uint32_t, uint32_t>> arena_freed_;
    uint32_t arena_used_ = 0;
    // arena_free_, arena_used_ and the arena's peak: arena_alloc may come from
    // another thread than the rest (prepare_threads).
    std::mutex arena_lock_;
    uint32_t slot_vertices_ = 0;
    void arena_release(uint32_t first, uint32_t vertices);
    Counts counts_;
    uint32_t slot_ = 0;
    void use_slot(uint32_t i);
    void retire(uint32_t i);  // waits for the slot's submission and frees what it used
    void wait_idle();         // every submission done (before reading results back)

    // Presenting: the frame through the gamma ramp into the window's image,
    // a pass of its own (two samplers: the frame, the ramp as a 256×1 texture).
    VkDescriptorSetLayout present_set_layout_ = VK_NULL_HANDLE;
    VkPipelineLayout present_layout_ = VK_NULL_HANDLE;
    VkPipeline present_pipeline_ = VK_NULL_HANDLE;
    VkFormat present_format_ = VK_FORMAT_UNDEFINED;
    VkShaderModule present_shaders_[2] = {};
    uint32_t present_variant_ = UINT32_MAX;  // what the fragment shader was made for (present_fs's smooth and crt)
    uint32_t gamma_texture_ = 0;
    uint8_t gamma_[3][256] = {};
    bool gamma_set_ = false;
    // Where the frame goes in a window of sw × sh: its shape kept (bars at
    // the sides or above and below) as the picture's scaling says.
    void fit(uint64_t sw, uint64_t sh, int32_t* dx, int32_t* dy, uint64_t* dw, uint64_t* dh) const;
    void present_through_pass(Target& frame, uint32_t index, int32_t dx, int32_t dy, uint64_t dw, uint64_t dh);
    // The present pass's commands: the frame (through SMAA and FSR as the
    // picture says) into `view` at (dx, dy, dw × dh), black around it, the
    // menu over it; the image from nothing to `final_layout`.
    void record_present(Target& frame, VkImage image, VkImageView view, VkFormat format, VkExtent2D extent, int32_t dx, int32_t dy, uint64_t dw,
                        uint64_t dh, VkImageLayout final_layout);
    void drop_early_image();
    VkPipeline present_pipeline(VkFormat format, bool smooth, bool crt);
    // A staging buffer of `bytes`, freed with this submission, `fill` writing its bytes straight into it mapped.
    VkBuffer staging_buffer(VkDeviceSize bytes, const std::function<void(uint8_t*)>& fill);
};

// The renderer whose pipeline cache is saved when the process exits without
// destroying it. The player's ways out destroy it first (host::shutdown_d3d:
// destroy() saves the cache and takes it off here, so this has nothing left
// to do and nothing is saved twice); this covers a std::exit that doesn't
// go through them.
std::atomic<VulkanRenderer*> g_save_at_exit{nullptr};
void save_at_exit() {
    if (VulkanRenderer* r = g_save_at_exit.exchange(nullptr)) r->save_caches();
}

bool VulkanRenderer::create_instance(std::string* error) {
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
    validate = validate && has(available, VK_EXT_DEBUG_UTILS_EXTENSION_NAME) &&
               std::ranges::any_of(layers, [](const VkLayerProperties& l) { return std::strcmp(l.layerName, kValidation) == 0; });
    if (validate) {
        enabled_layers.push_back(kValidation);
        extensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
    }
    for (const char* e : config_.surface.instance_extensions) {
        if (!has(available, e)) {
            *error = std::string("the Vulkan library has no ") + e + ", which the window needs";
            return false;
        }
        if (std::ranges::none_of(extensions, [&](const char* x) { return std::strcmp(x, e) == 0; })) extensions.push_back(e);
    }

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
// A discrete GPU beats an integrated one, which beats a software renderer.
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
    int best_score = -1;
    // Every device by its index (what --gpu takes), its kind and Vulkan
    // version, and why it can't be used: said once on stderr, so a log
    // shows what there was to choose from.
    std::string listing;
    bool old_driver = false;
    uint32_t chosen = 0;
    for (uint32_t i = 0; i < devices.size(); ++i) {
        VkPhysicalDeviceProperties props{};
        vkGetPhysicalDeviceProperties(devices[i], &props);
        const char* kind = props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU     ? "discrete"
                           : props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? "integrated"
                           : props.deviceType == VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU    ? "virtual"
                           : props.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU            ? "software"
                                                                                        : "other";
        listing += (listing.empty() ? "" : "; ") + std::to_string(i) + " " + props.deviceName + " (" + kind + ", Vulkan " +
                   std::to_string(VK_API_VERSION_MAJOR(props.apiVersion)) + "." + std::to_string(VK_API_VERSION_MINOR(props.apiVersion)) +
                   "." + std::to_string(VK_API_VERSION_PATCH(props.apiVersion)) + ")";
        if (config_.gpu >= 0 && uint32_t(config_.gpu) != i) continue;
        std::string why;
        uint32_t family = UINT32_MAX;
        if (props.apiVersion < VK_API_VERSION_1_3) {
            old_driver = true;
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
            std::vector<VkQueueFamilyProperties> families(q);
            vkGetPhysicalDeviceQueueFamilyProperties(devices[i], &q, families.data());
            // A family with compute as well is preferred (FSR 1 and SMAA
            // dispatch on this queue; Vulkan only promises that some family
            // has both).
            for (uint32_t k = 0, compute = 0; k < q && !compute; ++k) {
                VkBool32 presents = VK_TRUE;
                if (surface_) vkGetPhysicalDeviceSurfaceSupportKHR(devices[i], k, surface_, &presents);
                if (!(families[k].queueFlags & VK_QUEUE_GRAPHICS_BIT) || !presents) continue;
                compute = (families[k].queueFlags & VK_QUEUE_COMPUTE_BIT) != 0;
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
        if (!why.empty()) {
            rejected += std::string(rejected.empty() ? "" : "; ") + props.deviceName + ": " + why;
            listing += " can't be used: " + why;
            continue;
        }
        int score = 1;
        if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) score = 4;
        else if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU) score = 3;
        else if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU) score = 2;
        if (score > best_score) {
            best_score = score;
            gpu_ = devices[i];
            queue_family_ = family;
            device_name_ = props.deviceName;
            chosen = i;
        }
    }
    if (gpu_ == VK_NULL_HANDLE) {
        *error = config_.gpu >= 0 && uint32_t(config_.gpu) >= devices.size()
                     ? "there is no Vulkan device number " + std::to_string(config_.gpu) + " (there are: " + listing + ")"
                     : "no graphics device can run the renderer (" + rejected + ")" +
                           (old_driver ? ": update the graphics driver to one with Vulkan 1.3" : "");
        return false;
    }
    static std::atomic<bool> listed{false};
    if (!listed.exchange(true))
        std::fprintf(stderr, "qilin: Vulkan devices: %s; drawing with %u%s\n", listing.c_str(), chosen,
                     devices.size() > 1 && config_.gpu < 0 ? " (--gpu N picks another)" : "");
    vkGetPhysicalDeviceMemoryProperties(gpu_, &memory_);
    uint32_t e = 0;
    vkEnumerateDeviceExtensionProperties(gpu_, nullptr, &e, nullptr);
    std::vector<VkExtensionProperties> extensions(e);
    vkEnumerateDeviceExtensionProperties(gpu_, nullptr, &e, extensions.data());
    extensions.resize(e);
    portability_subset_ = has(extensions, "VK_KHR_portability_subset");  // must be enabled where it's offered (MoltenVK)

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

void VulkanRenderer::create_device() {
    const float priority = 1.0f;
    VkDeviceQueueCreateInfo q{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    q.queueFamilyIndex = queue_family_;
    q.queueCount = 1;
    q.pQueuePriorities = &priority;
    VkPhysicalDeviceVulkan13Features f13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    f13.dynamicRendering = VK_TRUE;
    f13.synchronization2 = VK_TRUE;
    std::vector<const char*> extensions;
    if (portability_subset_) extensions.push_back("VK_KHR_portability_subset");
    if (surface_) extensions.push_back(VK_KHR_SWAPCHAIN_EXTENSION_NAME);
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
        lod_bias_max_ = props.limits.maxSamplerLodBias;
        max_image_2d_ = std::max(4096u, props.limits.maxImageDimension2D);
    }
    // BC1-3 sampled with filtering, where the device has them; QILIN_NO_BC=1 decodes them on the CPU instead.
    if (have.textureCompressionBC && !(std::getenv("QILIN_NO_BC") && *std::getenv("QILIN_NO_BC") == '1')) {
        bool all = true;
        for (VkFormat fmt : {VK_FORMAT_BC1_RGBA_UNORM_BLOCK, VK_FORMAT_BC2_UNORM_BLOCK, VK_FORMAT_BC3_UNORM_BLOCK}) {
            VkFormatProperties fp{};
            vkGetPhysicalDeviceFormatProperties(gpu_, fmt, &fp);
            const VkFormatFeatureFlags need = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT |
                                              VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
            all = all && (fp.optimalTilingFeatures & need) == need;
        }
        takes_blocks_ = all;
        f2.features.textureCompressionBC = all;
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
    check(vkCreateDevice(gpu_, &info, nullptr, &device_), "vkCreateDevice");
    volkLoadDevice(device_);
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
    alloc.commandBufferCount = 1;
    const VkFenceCreateInfo fence{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    for (Slot& sl : slots_) {
        check(vkAllocateCommandBuffers(device_, &alloc, &sl.cmd), "vkAllocateCommandBuffers");
        check(vkCreateFence(device_, &fence, nullptr, &sl.fence), "vkCreateFence");
    }
    cmd_ = slots_[0].cmd, fence_ = slots_[0].fence;
}

uint32_t VulkanRenderer::memory_type(uint32_t allowed, VkMemoryPropertyFlags wanted) const {
    for (uint32_t i = 0; i < memory_.memoryTypeCount; ++i)
        if ((allowed & (1u << i)) && (memory_.memoryTypes[i].propertyFlags & wanted) == wanted) return i;
    fatal("finding a memory type", VK_ERROR_FEATURE_NOT_PRESENT);
}

// An image's own memory: the device's. Where that has run out (a render
// resolution or a texture pack too large for the GPU, another program holding
// most of it), what the renderer only keeps for later goes first: the
// textures and targets given back, waited for, and the spare targets. Then
// any memory the image can lie in (the computer's, slower), and only then
// does the run end.
VkDeviceMemory VulkanRenderer::image_memory(const VkMemoryRequirements& req) {
    VkMemoryAllocateInfo alloc{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    alloc.allocationSize = req.size;
    alloc.memoryTypeIndex = memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkResult made = vkAllocateMemory(device_, &alloc, nullptr, &memory);
    if (made == VK_ERROR_OUT_OF_DEVICE_MEMORY) {
        wait_idle();
        drop_spare_targets();
        made = vkAllocateMemory(device_, &alloc, nullptr, &memory);
        constexpr VkMemoryPropertyFlags kNotForThese = VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT | VK_MEMORY_PROPERTY_PROTECTED_BIT |
                                                       VK_MEMORY_PROPERTY_DEVICE_COHERENT_BIT_AMD;  // (a feature not turned on)
        for (uint32_t i = 0; i < memory_.memoryTypeCount && made == VK_ERROR_OUT_OF_DEVICE_MEMORY; ++i) {
            if (!(req.memoryTypeBits & (1u << i)) || (memory_.memoryTypes[i].propertyFlags & kNotForThese)) continue;
            alloc.memoryTypeIndex = i;
            made = vkAllocateMemory(device_, &alloc, nullptr, &memory);
        }
        if (made == VK_SUCCESS && !std::exchange(told_memory_, true))
            std::fprintf(stderr, "qilin: %s ran out of its own memory: spare images were given up for a new one, which may be slower (said once; "
                                 "a lower render resolution or smaller texture packs need less)\n", device_name_.c_str());
    }
    check(made, "vkAllocateMemory");
    return memory;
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
    check(vkCreateImage(device_, &info, nullptr, &t.image), "vkCreateImage");
    VkMemoryRequirements req{};
    vkGetImageMemoryRequirements(device_, t.image, &req);
    t.memory = image_memory(req);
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
    if (!create_instance(error) || !pick_device(error)) return false;
    create_device();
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
    start_library();
    start_builder();
    return true;
}

void VulkanRenderer::destroy() {
    VulkanRenderer* self = this;
    g_save_at_exit.compare_exchange_strong(self, nullptr);
    if (device_) {
        stop_library();
        stop_builder();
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
        for (VkPipeline p : smaa_pipelines_) if (p) vkDestroyPipeline(device_, p, nullptr);
        if (pack_pipeline_) vkDestroyPipeline(device_, pack_pipeline_, nullptr);
        if (pack_layout_) vkDestroyPipelineLayout(device_, pack_layout_, nullptr);
        if (pack_set_layout_) vkDestroyDescriptorSetLayout(device_, pack_set_layout_, nullptr);
        if (smaa_layout_) vkDestroyPipelineLayout(device_, smaa_layout_, nullptr);
        if (smaa_set_layout_) vkDestroyDescriptorSetLayout(device_, smaa_set_layout_, nullptr);
        for (VkPipeline p : fsr_pipelines_) if (p) vkDestroyPipeline(device_, p, nullptr);
        if (fsr_layout_) vkDestroyPipelineLayout(device_, fsr_layout_, nullptr);
        if (fsr_set_layout_) vkDestroyDescriptorSetLayout(device_, fsr_set_layout_, nullptr);
        fsr3_.destroy();
        for (auto& [key, p] : motion_pipelines_)
            if (p) vkDestroyPipeline(device_, p, nullptr);
        if (motion_fs_) vkDestroyShaderModule(device_, motion_fs_, nullptr);
        if (motion_layout_) vkDestroyPipelineLayout(device_, motion_layout_, nullptr);
        if (motion_set_layout_) vkDestroyDescriptorSetLayout(device_, motion_set_layout_, nullptr);
        if (motion_pool_) vkDestroyDescriptorPool(device_, motion_pool_, nullptr);
        for (auto& [key, p] : shadow_mark_pipelines_)
            if (p) vkDestroyPipeline(device_, p, nullptr);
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
        for (VkImageView v : swap_views_) vkDestroyImageView(device_, v, nullptr);
        if (present_pipeline_) vkDestroyPipeline(device_, present_pipeline_, nullptr);
        if (present_layout_) vkDestroyPipelineLayout(device_, present_layout_, nullptr);
        if (present_set_layout_) vkDestroyDescriptorSetLayout(device_, present_set_layout_, nullptr);
        for (VkShaderModule m : present_shaders_) if (m) vkDestroyShaderModule(device_, m, nullptr);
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
        stop_saver();
        save_pipeline_cache();
        if (pipeline_cache_) vkDestroyPipelineCache(device_, pipeline_cache_, nullptr);
        for (auto& [k, pl] : pipelines_) vkDestroyPipeline(device_, pl, nullptr);
        for (auto& [k, m] : shaders_) vkDestroyShaderModule(device_, m, nullptr);
        for (auto& [d, smp] : samplers_) vkDestroySampler(device_, smp, nullptr);
        for (Slot& sl : slots_) {
            if (sl.ring) vkDestroyBuffer(device_, sl.ring, nullptr);
            if (sl.ring_memory) vkFreeMemory(device_, sl.ring_memory, nullptr);
            if (sl.pool) vkDestroyDescriptorPool(device_, sl.pool, nullptr);
            if (sl.fence) vkDestroyFence(device_, sl.fence, nullptr);
            if (sl.acquired) vkDestroySemaphore(device_, sl.acquired, nullptr);
            for (VkSemaphore sem : sl.acquire_waited) vkDestroySemaphore(device_, sem, nullptr);
        }
        for (VkSemaphore sem : acquire_free_) vkDestroySemaphore(device_, sem, nullptr);
        acquire_free_.clear();
        if (early_signal_) vkDestroySemaphore(device_, early_signal_, nullptr), early_signal_ = VK_NULL_HANDLE;
        if (times_) vkDestroyQueryPool(device_, times_, nullptr), times_ = VK_NULL_HANDLE;
        for (Plane& p : planes_) {
            if (p.buffer) vkDestroyBuffer(device_, p.buffer, nullptr);
            if (p.memory) vkFreeMemory(device_, p.memory, nullptr);
        }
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
        vkDestroyDevice(device_, nullptr);
        device_ = VK_NULL_HANDLE;
    }
    if (surface_) vkDestroySurfaceKHR(instance_, surface_, nullptr);
    surface_ = VK_NULL_HANDLE;
    if (messenger_) vkDestroyDebugUtilsMessengerEXT(instance_, messenger_, nullptr);
    if (instance_) vkDestroyInstance(instance_, nullptr);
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
        vkCmdResetQueryPool(cmd_, times_, slot_ * 4, 4);
        vkCmdWriteTimestamp2(cmd_, VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, times_, slot_ * 4);
        slots_[slot_].timed = true, slots_[slot_].timed_present = false;
    }
}

void VulkanRenderer::transition(Target& t, VkImageLayout to, bool discard) {
    // Dynamic-rendering instances have no implicit external dependency: a
    // layout kept from one pass to the next still needs a barrier to order
    // the first pass's writes before the second's.
    if (t.layout == to && to != VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL &&
        to != VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL && to != VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL &&
        to != VK_IMAGE_LAYOUT_GENERAL) return;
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
    t.layout = to;
}

void VulkanRenderer::begin_pass() {
    if (pass_open_) return;
    record();
    Target& back = target();
    transition(back, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, pending_.color);  // (each silhouette starts with a whole clear)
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
    const VkExtent2D area = pass_part_ ? VkExtent2D{scene_.width, scene_.height} : VkExtent2D{back.width, back.height};
    info.renderArea = {{0, 0}, area};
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
    if (!pass_open_) return;
    vkCmdEndRendering(cmd_);
    pass_open_ = false;
    if (stats_.on) {
        ++stats_.ends[size_t(why)];
        stats_.stored += stats_.pass_color + stats_.pass_depth;
        stats_.depth_stored += stats_.pass_depth;
        if (stats_.pass_depth) stats_.depth_unread[stats_.pass_depth_image] = stats_.pass_depth;
    }
    if (!shadow_marks_.empty()) draw_shadow_marks();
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
    if (s.shadow_marks)
        std::fprintf(stderr, "qilin: gpu stats: FSR 3's shadow mask: %.2f projections drawn into it a frame, in %.2f passes\n",
                     double(s.shadow_marks) / f, double(s.shadow_mark_passes) / f);
    if (fg_made_) std::fprintf(stderr, "qilin: gpu stats: frame generation has made %llu frames\n", (unsigned long long)fg_made_);
    static const char* const kWhy[] = {"other", "present", "show", "flush", "write", "read", "submission", "upload", "destroy",
                                       "copy", "scale", "create target", "pack depth", "set target", "sample target"};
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

void VulkanRenderer::submit(VkSemaphore wait, VkSemaphore signal) {
    flush_deferred();  // (end_pass has recorded them already)
    if (!recording_) return;
    if (times_ && slots_[slot_].timed) vkCmdWriteTimestamp2(cmd_, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, times_, slot_ * 4 + 1);
    check(vkEndCommandBuffer(cmd_), "vkEndCommandBuffer");
    recording_ = false;
    ++submissions_;
    VkCommandBufferSubmitInfo cb{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO};
    cb.commandBuffer = cmd_;
    VkSubmitInfo2 info{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
    info.commandBufferInfoCount = 1;
    info.pCommandBufferInfos = &cb;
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
    check(vkQueueSubmit2(queue_, 1, &info, fence_), "vkQueueSubmit2");
    // In flight: what it uses is kept with its slot, and the next slot
    // (once its own submission is done) takes the recording.
    Slot& done = slots_[slot_];
    done.pending = true;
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
    retire(next);
    use_slot(next);
}

// The cache file is the driver's data as vkGetPipelineCacheData gives it.
// Its header names the vendor, device and driver build (the cache UUID);
// a file from another GPU or driver is left unread, as the driver would
// ignore it anyway, and some drivers don't take foreign data well.
void VulkanRenderer::load_pipeline_cache() {
    std::vector<char> data;
    if (!config_.pipeline_cache.empty()) {
        std::ifstream in(qilin::native_path(config_.pipeline_cache), std::ios::binary);
        if (in) data.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        VkPhysicalDeviceProperties props{};
        vkGetPhysicalDeviceProperties(gpu_, &props);
        uint32_t header[4] = {};
        if (data.size() >= 32) std::memcpy(header, data.data(), sizeof header);
        const bool ours = data.size() >= 32 && header[0] >= 32 && header[0] <= data.size() && header[1] == VK_PIPELINE_CACHE_HEADER_VERSION_ONE &&
                          header[2] == props.vendorID && header[3] == props.deviceID &&
                          std::memcmp(data.data() + 16, props.pipelineCacheUUID, VK_UUID_SIZE) == 0;
        if (!ours) data.clear();
    }
    VkPipelineCacheCreateInfo info{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
    info.initialDataSize = data.size();
    info.pInitialData = data.empty() ? nullptr : data.data();
    if (vkCreatePipelineCache(device_, &info, nullptr, &pipeline_cache_) == VK_SUCCESS) return;
    // The driver refused the file (damaged, say): an empty cache, saved over it.
    info.initialDataSize = 0, info.pInitialData = nullptr;
    if (vkCreatePipelineCache(device_, &info, nullptr, &pipeline_cache_) != VK_SUCCESS) pipeline_cache_ = VK_NULL_HANDLE;
    else ++unsaved_pipelines_;
}

// Replaced whole through a checked, synced temporary (platform/file_store.hpp),
// so a run stopped halfway or a full disk leaves the last whole cache.
void VulkanRenderer::save_pipeline_cache() {
    if (library_.out.is_open()) library_.out.flush();
    if (saver_.failed.exchange(false)) ++unsaved_pipelines_;
    if (!pipeline_cache_ || !unsaved_pipelines_ || config_.pipeline_cache.empty()) return;
    if (write_pipeline_cache()) unsaved_pipelines_ = 0;
}

bool VulkanRenderer::write_pipeline_cache() {
    size_t size = 0;
    if (vkGetPipelineCacheData(device_, pipeline_cache_, &size, nullptr) != VK_SUCCESS || !size) return false;
    std::vector<char> data(size);
    const VkResult result = vkGetPipelineCacheData(device_, pipeline_cache_, &size, data.data());
    if ((result != VK_SUCCESS && result != VK_INCOMPLETE) || size == 0 || size > data.size()) return false;
    const std::filesystem::path to = qilin::native_path(config_.pipeline_cache);
    std::error_code ec;
    std::filesystem::create_directories(to.parent_path(), ec);
    return !ec && platform::atomic_write(to, {data.data(), size});
}

void VulkanRenderer::start_saver() {
    if (!pipeline_cache_ || config_.pipeline_cache.empty() || saver_.worker.joinable()) return;
    saver_.stop = false;
    saver_.worker = std::thread([this] {
        std::unique_lock<std::mutex> hold(saver_.lock);
        for (;;) {
            saver_.wake.wait(hold, [&] { return saver_.stop || saver_.wanted; });
            if (saver_.stop) return;
            saver_.wanted = false;
            hold.unlock();
            if (!write_pipeline_cache()) saver_.failed = true;
            hold.lock();
        }
    });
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
    if (!surface_) return;
    end_pass(EndWhy::Show);
    show(color_[front_]);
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
    check(vkQueueSubmit2(queue_, 1, &info, VK_NULL_HANDLE), "vkQueueSubmit2");
    check(vkQueueWaitIdle(queue_), "vkQueueWaitIdle");  // the wait has run: the semaphore is free again (a swapchain made again is rare)
    acquire_free_.push_back(early_signal_);
    early_index_ = -1;
    early_signal_ = VK_NULL_HANDLE;
}

// A present's answer. Its wait on the frame's semaphore has run whatever
// the answer (the specification's rule for out of date and a lost surface
// too), so nothing is left signalled.
void VulkanRenderer::presented(VkResult shown) {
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

void VulkanRenderer::suboptimal() {
    if (suboptimal_remakes_ >= 3) return;  // it stays so: used as it is
    ++suboptimal_remakes_;
    swap_stale_ = true;
}

// The window's surface is gone: the swapchain on it is destroyed and both
// are made again from the window (make_swapchain follows). An image taken
// early is given up first; its acquire succeeded, so its semaphore is still
// signalled and waited on.
void VulkanRenderer::recreate_surface() {
    if (++surface_losses_ > 5) fatal("the window's surface (lost five times in a row)", lost_as_);
    std::fprintf(stderr, "qilin: Vulkan: the window's surface was lost (%s); making it again\n", vk_result_text(lost_as_).c_str());
    lost_as_ = VK_ERROR_SURFACE_LOST_KHR;
    drop_early_image();
    check(vkDeviceWaitIdle(device_), "vkDeviceWaitIdle");
    for (VkImageView v : swap_views_) vkDestroyImageView(device_, v, nullptr);
    swap_views_.clear();
    swap_images_.clear();
    if (swapchain_) vkDestroySwapchainKHR(device_, swapchain_, nullptr);
    swapchain_ = VK_NULL_HANDLE;
    swap_extent_ = swap_asked_ = {};
    vkDestroySurfaceKHR(instance_, surface_, nullptr);
    std::string error;
    surface_ = VkSurfaceKHR(config_.surface.create(instance_, &error));
    VkBool32 presents = VK_FALSE;
    if (surface_) vkGetPhysicalDeviceSurfaceSupportKHR(gpu_, queue_family_, surface_, &presents);
    if (!surface_ || !presents) {
        stop_run("Vulkan: the window's surface was lost and can't be made again on " + device_name_ + (error.empty() ? "" : ": ") + error);
    }
    surface_lost_ = false;
    swap_stale_ = true;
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
    const VkSemaphore sem = take_acquire_semaphore();
    const VkResult got = vkAcquireNextImageKHR(device_, swapchain_, kAcquireWaitNs, sem, VK_NULL_HANDLE, &index);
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

void VulkanRenderer::present() {
    if (saver_.failed.exchange(false)) ++unsaved_pipelines_;
    if (unsaved_pipelines_ && std::chrono::steady_clock::now() - last_pipeline_ > std::chrono::seconds(5)) {
        if (saver_.worker.joinable()) {  // on the saver's thread
            if (library_.out.is_open()) library_.out.flush();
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
    if (std::exchange(fg_due_, false) && surface_) make_frame_between();
    if (surface_) show(color_[back_]);
    else submit();
    front_ = back_;
    back_ = (back_ + 1) % uint32_t(color_.size());
    ++frames_;
    start_scene();
    if (stats_.on) ++stats_.frames, print_stats();
}

// The swapchain for a drawable of width × height pixels: images the frame is
// copied into (8-bit UNORM, as the frame buffers, so the copy changes no
// value), and the present mode with the least latency that doesn't tear:
// MAILBOX where there is one, FIFO (always there) otherwise. The game paces
// itself, as on the console (Swap waits for its vblank), so either works.
bool VulkanRenderer::make_swapchain(uint32_t width, uint32_t height) {
    if (surface_lost_) recreate_surface();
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
    if (extent.width == 0 || extent.height == 0) return false;  // minimised
    if (!(caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT))
        stop_run("Vulkan: the window's images can't be copied into on " + device_name_);

    if (swap_format_ == VK_FORMAT_UNDEFINED) {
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
        auto blits = [&](VkFormat f) {
            VkFormatProperties fp{};
            vkGetPhysicalDeviceFormatProperties(gpu_, f, &fp);
            return (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_DST_BIT) != 0;
        };
        for (const VkFormat want : {VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_A8B8G8R8_UNORM_PACK32})
            for (const VkSurfaceFormatKHR& f : formats)
                if (swap_format_ == VK_FORMAT_UNDEFINED && f.format == want && f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR && blits(want))
                    swap_format_ = want;
        if (swap_format_ == VK_FORMAT_UNDEFINED) {  // an sRGB format only: the copy would encode, so the picture is brighter
            for (const VkSurfaceFormatKHR& f : formats)
                if (swap_format_ == VK_FORMAT_UNDEFINED && blits(f.format)) swap_format_ = f.format;
            if (swap_format_ == VK_FORMAT_UNDEFINED) stop_run("Vulkan: the window has no image format the renderer can copy into");
            std::fprintf(stderr, "qilin: the window has only sRGB formats; colours will be lighter than the console's\n");
        }
    }
    uint32_t n = 0;
    vkGetPhysicalDeviceSurfacePresentModesKHR(gpu_, surface_, &n, nullptr);
    std::vector<VkPresentModeKHR> modes(n);
    vkGetPhysicalDeviceSurfacePresentModesKHR(gpu_, surface_, &n, modes.data());
    // Vsync: FIFO, at the display's refresh. Off: MAILBOX (no tearing, the
    // newest frame at each refresh), else IMMEDIATE (may tear), else FIFO.
    auto has = [&](VkPresentModeKHR m) { return std::ranges::find(modes, m) != modes.end(); };
    const VkPresentModeKHR mode = picture_.vsync                       ? VK_PRESENT_MODE_FIFO_KHR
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
    if (mode == VK_PRESENT_MODE_FIFO_KHR && picture_.low_latency) count = std::max(caps.minImageCount, 2u);
    if (caps.maxImageCount && count > caps.maxImageCount) count = caps.maxImageCount;

    drop_early_image();
    check(vkDeviceWaitIdle(device_), "vkDeviceWaitIdle");  // the old swapchain's images may still be presenting
    VkSwapchainCreateInfoKHR info{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    info.surface = surface_;
    info.minImageCount = count;
    info.imageFormat = swap_format_;
    info.imageColorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
    info.imageExtent = extent;
    info.imageArrayLayers = 1;
    info.imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    present_pass_ = (caps.supportedUsageFlags & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) != 0;
    if (present_pass_) info.imageUsage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    info.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    info.preTransform = (caps.supportedTransforms & VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR) ? VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR
                                                                                           : caps.currentTransform;
    info.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    for (const VkCompositeAlphaFlagBitsKHR a : {VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR, VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR,
                                                VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR, VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR})
        if (caps.supportedCompositeAlpha & a) {
            info.compositeAlpha = a;
            break;
        }
    info.presentMode = mode;
    info.clipped = VK_TRUE;
    info.oldSwapchain = swapchain_;
    VkSwapchainKHR made = VK_NULL_HANDLE;
    // INITIALIZATION_FAILED: what drivers say when the window changed between
    // its capabilities and here; NATIVE_WINDOW_IN_USE: the old surface's hold
    // on the window not let go yet. Both are over once the surface is made
    // again (five times in a row at most, as a lost one).
    if (const VkResult created = vkCreateSwapchainKHR(device_, &info, nullptr, &made);
        created == VK_ERROR_SURFACE_LOST_KHR || created == VK_ERROR_INITIALIZATION_FAILED || created == VK_ERROR_NATIVE_WINDOW_IN_USE_KHR) {
        surface_lost_ = true, lost_as_ = created;  // (the old swapchain is retired either way: recreate_surface destroys it)
        return false;
    } else {
        check(created, "vkCreateSwapchainKHR");
    }
    if (swapchain_) vkDestroySwapchainKHR(device_, swapchain_, nullptr);
    swapchain_ = made;
    swap_extent_ = extent;
    swap_asked_ = {width, height};
    swap_stale_ = false;

    vkGetSwapchainImagesKHR(device_, swapchain_, &n, nullptr);
    swap_images_.resize(n);
    vkGetSwapchainImagesKHR(device_, swapchain_, &n, swap_images_.data());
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
    // The frame's shape on screen: its aspect (4:3, or 16:9 for a
    // widescreen game), as a width over a height of 1000.
    const uint64_t fh = config_.height;
    const uint64_t aw = uint64_t(std::lround(std::clamp(picture_.aspect, 0.5f, 4.0f) * 1000.0f)), ah = 1000;
    uint64_t w = sw, h = sh;
    if (picture_.scaling != Picture::Scaling::Stretch) {
        if (sw * ah > sh * aw) w = std::max<uint64_t>(1, sh * aw / ah);  // wider than the picture: bars at the sides
        else h = std::max<uint64_t>(1, sw * ah / aw);
        if (picture_.scaling == Picture::Scaling::Integer && h >= fh) {  // whole multiples of the frame's lines
            h = fh * (h / fh);
            // From the aspect itself, rounded: 1333/1000 made twice 640x480
            // 1279 wide, blending one column in each run of texels.
            const double exact = double(h) * double(std::clamp(picture_.aspect, 0.5f, 4.0f));
            w = std::min<uint64_t>(sw, std::max<uint64_t>(1, uint64_t(std::llround(exact))));
        }
    }
    *dx = int32_t((sw - w) / 2), *dy = int32_t((sh - h) / 2), *dw = w, *dh = h;
}

// The frame, scaled to fit the window with its shape kept (black bars on the
// sides or above and below), filtered linearly, then presented.
void VulkanRenderer::show(Target& frame) {
    uint32_t w = 0, h = 0;
    if (config_.surface.size) config_.surface.size(&w, &h);
    if (w == 0 || h == 0) return submit();  // minimised: nothing to show
    const bool resized = w != swap_asked_.width || h != swap_asked_.height;
    if (resized) suboptimal_remakes_ = 0;  // a new size: a new count
    if (!swapchain_ || swap_stale_ || surface_lost_ || resized)
        if (!make_swapchain(w, h)) return submit();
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
        VkResult got = vkAcquireNextImageKHR(device_, swapchain_, 0, sem, VK_NULL_HANDLE, &index);
        if (got == VK_NOT_READY || got == VK_TIMEOUT) {
            submit();
            got = vkAcquireNextImageKHR(device_, swapchain_, kAcquireWaitNs, sem, VK_NULL_HANDLE, &index);
        }
        if (got == VK_ERROR_OUT_OF_DATE_KHR || got == VK_ERROR_SURFACE_LOST_KHR || got == VK_TIMEOUT || got == VK_NOT_READY) {
            acquire_free_.push_back(sem);
            if (got == VK_ERROR_SURFACE_LOST_KHR) surface_lost_ = true;
            if (got == VK_ERROR_OUT_OF_DATE_KHR || got == VK_ERROR_SURFACE_LOST_KHR) swap_stale_ = true;
            return submit();
        }
        acquired_suboptimal_ = got == VK_SUBOPTIMAL_KHR;
        if (got == VK_SUBOPTIMAL_KHR) suboptimal();
        else check(got, "vkAcquireNextImageKHR");
        present_wait_ = sem;
    }

    int32_t dx = 0, dy = 0;
    uint64_t dw0 = 0, dh0 = 0;
    fit(swap_extent_.width, swap_extent_.height, &dx, &dy, &dw0, &dh0);
    if (present_pass_) return present_through_pass(frame, index, dx, dy, dw0, dh0);

    // Without a pass (images that can only be copied into): a scaled copy, no gamma ramp.
    record();
    transition(frame, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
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

    VkPresentInfoKHR info{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
    info.waitSemaphoreCount = 1;
    info.pWaitSemaphores = &rendered_[index];
    info.swapchainCount = 1;
    info.pSwapchains = &swapchain_;
    info.pImageIndices = &index;
    presented(vkQueuePresentKHR(queue_, &info));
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
    const spv::Id v = b.load(v4, in);
    const spv::Id pos = b.builtin_var(spv::Storage::Output, v4, spv::builtin::Position);
    b.store(pos, b.vec4(b.extract(f, v, 0), b.extract(f, v, 1), b.c_float(0), b.c_float(1)));
    const spv::Id out = b.output(v4, 0), params_out = b.output(v4, 1);
    b.store(out, b.vec4(b.extract(f, v, 2), b.extract(f, v, 3), b.c_float(0), b.c_float(0)));
    b.store(params_out, b.load(v4, params_in));
    return b.finish({in, params_in, pos, out, params_out});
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
std::vector<uint32_t> present_fs(uint32_t width, uint32_t height, uint32_t lines, bool smooth, bool crt) {
    namespace op = spv::op;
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
    const spv::Id at = smooth ? b.shuffle(v2, uv, uv, {0, 1})
                              : b.op(op::CompositeConstruct, v2, {axis(0, float(width), op::DPdx), axis(1, float(height), op::DPdy)});
    spv::Id c = b.op(op::ImageSampleImplicitLod, v4, {frame, at});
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
        const spv::Id column = b.op(op::FSub, f, {b.extract(f, coord, 0), b.c_float(0.5f)});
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
    // (Without the CRT, c is the frame's texel, in 0..1 as its UNORM format
    // holds it: the clamp the CRT's sum needs has nothing to do.)
    auto through = [&](uint32_t k) {
        const spv::Id x = b.op(op::FAdd, f, {b.op(op::FMul, f, {b.extract(f, c, k), b.c_float(255.0f / 256.0f)}), b.c_float(0.5f / 256.0f)});
        const spv::Id pos = b.op(op::CompositeConstruct, v2, {x, b.c_float(0.5f)});
        return b.extract(f, b.op(op::ImageSampleImplicitLod, v4, {ramp, pos}), k);
    };
    const spv::Id out = b.output(v4, 0);
    io.push_back(out);
    b.store(out, b.vec4(through(0), through(1), through(2), b.c_float(1)));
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
    if (gamma_texture_) destroy_texture(gamma_texture_);
    TextureData t;
    t.width = 256;
    t.height = 1;
    t.rgba.resize(256 * 4);
    for (uint32_t i = 0; i < 256; ++i) {
        t.rgba[i * 4 + 0] = ramp[0][i];
        t.rgba[i * 4 + 1] = ramp[1][i];
        t.rgba[i * 4 + 2] = ramp[2][i];
        t.rgba[i * 4 + 3] = 255;
    }
    gamma_texture_ = create_texture(t);
}

VkPipeline VulkanRenderer::present_pipeline(VkFormat format, bool smooth, bool crt) {
    const bool rescaled = present_scale_[0] != config_.scale_x || present_scale_[1] != config_.scale_y;
    const uint32_t variant = uint32_t(smooth) | uint32_t(crt) << 1;
    if (present_pipeline_ && present_format_ == format && !rescaled && present_variant_ == variant) return present_pipeline_;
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
        check(vkCreateShaderModule(device_, &mi, nullptr, &present_shaders_[0]), "vkCreateShaderModule");
    }
    // The fragment shader samples the frame at its size, and is made for the settings.
    if (rescaled || present_variant_ != variant || !present_shaders_[1]) {
        if (present_shaders_[1]) vkDestroyShaderModule(device_, present_shaders_[1], nullptr);
        const std::vector<uint32_t> fs = present_fs(config_.width * config_.scale_x, config_.height * config_.scale_y, config_.height, smooth, crt);
        VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        mi.codeSize = fs.size() * 4;
        mi.pCode = fs.data();
        check(vkCreateShaderModule(device_, &mi, nullptr, &present_shaders_[1]), "vkCreateShaderModule");
    }
    present_scale_[0] = config_.scale_x, present_scale_[1] = config_.scale_y;
    present_variant_ = variant;
    if (present_pipeline_) {  // a frame on its way may still use it
        wait_idle();
        vkDestroyPipeline(device_, present_pipeline_, nullptr);
    }
    VkPipelineShaderStageCreateInfo stages[2]{};
    for (int i = 0; i < 2; ++i) {
        stages[i].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[i].stage = i ? VK_SHADER_STAGE_FRAGMENT_BIT : VK_SHADER_STAGE_VERTEX_BIT;
        stages[i].module = present_shaders_[i];
        stages[i].pName = "main";
    }
    const VkVertexInputBindingDescription binding{0, 32, VK_VERTEX_INPUT_RATE_VERTEX};
    const VkVertexInputAttributeDescription attributes[2] = {{0, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 0}, {1, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 16}};
    VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    vi.vertexBindingDescriptionCount = 1;
    vi.pVertexBindingDescriptions = &binding;
    vi.vertexAttributeDescriptionCount = 2;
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
    check(vkCreateGraphicsPipelines(device_, pipeline_cache_, 1, &info, nullptr, &present_pipeline_), "vkCreateGraphicsPipelines");
    present_format_ = format;
    return present_pipeline_;
}

// The frame into the window's image `index` at (dx, dy, dw × dh), black
// around it, through the gamma ramp (the identity until the title sets one).
void VulkanRenderer::present_through_pass(Target& frame, uint32_t index, int32_t dx, int32_t dy, uint64_t dw, uint64_t dh) {
    const bool timed = times_ && recording_ && slots_[slot_].timed;
    if (timed) vkCmdWriteTimestamp2(cmd_, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, times_, slot_ * 4 + 2);
    record_present(frame, swap_images_[index], swap_views_[index], swap_format_, swap_extent_, dx, dy, dw, dh, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
    if (timed) vkCmdWriteTimestamp2(cmd_, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, times_, slot_ * 4 + 3), slots_[slot_].timed_present = true;
    submit(present_wait_, rendered_[index]);

    VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
    pi.waitSemaphoreCount = 1;
    pi.pWaitSemaphores = &rendered_[index];
    pi.swapchainCount = 1;
    pi.pSwapchains = &swapchain_;
    pi.pImageIndices = &index;
    presented(vkQueuePresentKHR(queue_, &pi));
}

void VulkanRenderer::record_present(Target& frame, VkImage image, VkImageView view, VkFormat format, VkExtent2D extent, int32_t dx, int32_t dy,
                                    uint64_t dw, uint64_t dh, VkImageLayout final_layout) {
    if (!gamma_set_) {
        uint8_t identity[3][256];
        for (int k = 0; k < 3; ++k)
            for (int i = 0; i < 256; ++i) identity[k][i] = uint8_t(i);
        set_gamma_ramp(identity);
    }
    // FSR where the frame is shown larger than it is (not at whole multiples:
    // there it would only blur).
    const bool fsr = picture_.fsr && picture_.scaling != Picture::Scaling::Integer && (dw > frame.width || dh > frame.height);
    // Sampled as it is (smooth) where FSR made it the shown size, or with smooth pixels and no CRT.
    const bool crt = picture_.look == Picture::Look::Crt, smooth = fsr || (picture_.smooth && !crt);
    const VkPipeline pl = present_pipeline(format, smooth, crt);
    if (fsr) fsr_objects(uint32_t(dw), uint32_t(dh));
    if (picture_.smaa) smaa_objects(frame);
    // The vertices first: a full ring submits, which must come before the window's image is touched.
    const float sl = std::clamp(picture_.scanlines, 0.0f, 1.0f), mk = std::clamp(picture_.mask, 0.0f, 1.0f), on = crt ? 1.0f : 0.0f;
    const float tri[24] = {-1, -1, 0, 0, 0, on, sl, mk, 3, -1, 2, 0, 0, on, sl, mk, -1, 3, 0, 2, 0, on, sl, mk};
    const VkDeviceSize at = ring_alloc(sizeof tri, 16, tri);
    record();
    transition(frame, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    Target& smoothed = picture_.smaa ? run_smaa(frame) : frame;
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
    barrier(VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, 0,
            VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);

    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool = descriptor_pool_;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &present_set_layout_;
    VkDescriptorSet set = VK_NULL_HANDLE;
    check(vkAllocateDescriptorSets(device_, &ai, &set), "vkAllocateDescriptorSets");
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
    const VkViewport viewport{float(dx), float(dy), float(dw), float(dh), 0, 1};
    vkCmdSetViewport(cmd_, 0, 1, &viewport);
    const VkRect2D scissor{{dx, dy}, {uint32_t(dw), uint32_t(dh)}};
    vkCmdSetScissor(cmd_, 0, 1, &scissor);
    vkCmdDraw(cmd_, 3, 1, 0, 0);
    if (overlay_ && final_layout == VK_IMAGE_LAYOUT_PRESENT_SRC_KHR) {  // the menu over it, on the whole window
        const VkViewport whole{0, 0, float(extent.width), float(extent.height), 0, 1};
        vkCmdSetViewport(cmd_, 0, 1, &whole);
        const VkRect2D all{{0, 0}, extent};
        vkCmdSetScissor(cmd_, 0, 1, &all);
        overlay_(cmd_);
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
Image VulkanRenderer::read_presented(uint32_t width, uint32_t height) {
    if (width == 0 || height == 0 || width > std::min(16384u, max_image_2d_) || height > std::min(16384u, max_image_2d_)) return {};
    end_pass(EndWhy::Read);
    // (A window format that isn't 4 bytes a pixel, 10-bit or half floats, is
    // drawn as B8G8R8A8 here: read() copies 4 bytes a pixel.)
    const VkFormat format = swap_format_ != VK_FORMAT_UNDEFINED && red_byte(swap_format_) >= 0 ? swap_format_ : VK_FORMAT_B8G8R8A8_UNORM;
    Target t = create_image(format, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, VK_IMAGE_ASPECT_COLOR_BIT, width, height);
    int32_t dx = 0, dy = 0;
    uint64_t dw = 0, dh = 0;
    fit(width, height, &dx, &dy, &dw, &dh);
    record_present(color_[front_], t.image, t.view, format, {width, height}, dx, dy, dw, dh, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    t.layout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    Image im = read(t, true);  // (waits for the GPU)
    vkDestroyImageView(device_, t.view, nullptr);
    vkDestroyImage(device_, t.image, nullptr);
    vkFreeMemory(device_, t.memory, nullptr);
    return im;
}

void VulkanRenderer::fsr_objects(uint32_t width, uint32_t height) {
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
    if (fsr_images_[0].width == width && fsr_images_[0].height == height) return;
    wait_idle();  // the old ones may still be read by a frame on its way
    for (Target& t : fsr_images_) {
        if (t.image) {
            vkDestroyImageView(device_, t.view, nullptr);
            vkDestroyImage(device_, t.image, nullptr);
            vkFreeMemory(device_, t.memory, nullptr);
        }
        t = create_image(VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                         VK_IMAGE_ASPECT_COLOR_BIT, width, height);
    }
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

void VulkanRenderer::smaa_objects(const Target& frame) {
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
            // The edges in two channels (all SMAA reads of them), the weights in four, the result as the frame.
            const VkFormat format = pass == 0 ? VK_FORMAT_R8G8_UNORM : pass == 1 ? VK_FORMAT_R8G8B8A8_UNORM : frame.format;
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
    if (smaa_images_[0].width == frame.width && smaa_images_[0].height == frame.height) return;
    wait_idle();  // the old ones may still be read by a frame on its way
    for (uint32_t i = 0; i < 3; ++i) {
        Target& t = smaa_images_[i];
        if (t.image) {
            vkDestroyImageView(device_, t.view, nullptr);
            vkDestroyImage(device_, t.image, nullptr);
            vkFreeMemory(device_, t.memory, nullptr);
        }
        t = create_image(i == 0 ? VK_FORMAT_R8G8_UNORM : i == 1 ? VK_FORMAT_R8G8B8A8_UNORM : frame.format,
                         VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                         VK_IMAGE_ASPECT_COLOR_BIT, frame.width,
                         frame.height);
        t.sx = frame.sx, t.sy = frame.sy;
    }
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
        ca.loadOp = pass == 2 ? VK_ATTACHMENT_LOAD_OP_DONT_CARE : VK_ATTACHMENT_LOAD_OP_CLEAR;  // edge detection discards the rest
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
    object_motion_.clear();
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
        if (!fsr3_upscale_available()) why = "no FSR 3 upscaler (its formats or features)";
        fsr3_ready_ = why.empty() && fsr3_.init(gpu_, device_, pipeline_cache_, kSlots, &why) ? 1 : 0;
        if (!fsr3_ready_) {
            std::fprintf(stderr, "qilin: FSR 3 is off: this device has %s\n", why.c_str());
            fsr3_.destroy();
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
        if (!fg_ready_) std::fprintf(stderr, "qilin: FSR 3 frame generation is off: %s\n", why.c_str());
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
    in.reset = fg_last_.reset;
    in.frame_id = ++fg_frame_;
    if (fsr3_fg_needs_images(in)) {
        submit();
        wait_idle();
        record();
    }
    in.slot = slot_;
    if (!fsr3_fg_record(cmd_, in)) {
        std::fprintf(stderr, "qilin: FSR 3 frame generation is off: it failed\n");
        fg_ready_ = 0;
        return;
    }
    // Not after a cut or a reset: nothing to go from (the made frame is this one).
    if (!in.reset) show(fg_out_), ++fg_made_;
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
    const VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 2 * kSlots};
    VkDescriptorPoolCreateInfo dp{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    dp.maxSets = kSlots;
    dp.poolSizeCount = 1;
    dp.pPoolSizes = &size;
    if (vkCreateDescriptorPool(device_, &dp, nullptr, &motion_pool_) != VK_SUCCESS) return false;
    motion_sets_.assign(kSlots, VK_NULL_HANDLE);
    for (uint32_t i = 0; i < kSlots; ++i) {
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        ai.descriptorPool = motion_pool_;
        ai.descriptorSetCount = 1;
        ai.pSetLayouts = &motion_set_layout_;
        if (vkAllocateDescriptorSets(device_, &ai, &motion_sets_[i]) != VK_SUCCESS) return false;
        const VkDescriptorBufferInfo ub{slots_[i].ring, 0, nv2a::kVsUniformVec4s * 16};
        VkWriteDescriptorSet w[2]{};
        for (uint32_t k = 0; k < 2; ++k) {
            w[k].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            w[k].dstSet = motion_sets_[i], w[k].dstBinding = k, w[k].descriptorCount = 1;
            w[k].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
            w[k].pBufferInfo = &ub;
        }
        vkUpdateDescriptorSets(device_, 2, w, 0, nullptr);
    }
    size_t bytes = 0;
    VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    mi.pCode = fsr3::object_motion_shader(&bytes);
    mi.codeSize = bytes;
    return vkCreateShaderModule(device_, &mi, nullptr, &motion_fs_) == VK_SUCCESS;
}

// A pipeline for a program's object motion and its vertex inputs, made the
// first time it's needed (a few programs: the things that move on their own).
VkPipeline VulkanRenderer::object_motion_pipeline(const ObjectMotion& m) {
    const uint64_t key = m.vs_key * 0x9E3779B97F4A7C15ull ^ (uint64_t(m.r.inputs) << 16 | m.constant_inputs);
    if (auto it = motion_pipelines_.find(key); it != motion_pipelines_.end()) return it->second;
    VkPipeline p = VK_NULL_HANDLE;
    VkShaderModule vs = VK_NULL_HANDLE;
    try {
        const std::vector<uint32_t> code = nv2a::motion_vertex_program(*m.program, m.r.inputs);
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
            if (m.r.inputs & (1u << n)) {
                bindings.push_back({n, 16, (m.constant_inputs >> n & 1) ? VK_VERTEX_INPUT_RATE_INSTANCE : VK_VERTEX_INPUT_RATE_VERTEX});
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
    if (!p) std::fprintf(stderr, "qilin: FSR 3: no object motion for vertex program %016llx\n", (unsigned long long)m.vs_key);
    motion_pipelines_[key] = p;  // (none: not tried again)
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
    ds.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, ds.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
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
        vkCmdBindDescriptorSets(cmd_, VK_PIPELINE_BIND_POINT_GRAPHICS, motion_layout_, 0, 1, &motion_sets_[slot_], 2, offsets);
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

// The pass's projections (mark_shadow) into the mask, its depth buffer only tested against.
void VulkanRenderer::draw_shadow_marks() {
    const std::vector<DrawRecord> marks = std::exchange(shadow_marks_, {});
    Target* depth = depth_target();
    if (!depth || !scene_.width || !scene_.height) return;
    if (shadow_masks_[0].width != scene_.width || shadow_masks_[0].height != scene_.height) {
        for (Target& t : shadow_masks_) {
            if (t.image) dead_targets_.push_back(t);  // (a frame on its way may still read it)
            t = create_image(VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                             VK_IMAGE_ASPECT_COLOR_BIT, scene_.width, scene_.height);
        }
        shadow_mask_drawn_ = shadow_mask_before_ = false;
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
    auto pass = [&](Target& t, VkAttachmentLoadOp load, auto&& body) {
        transition(t, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        VkRenderingAttachmentInfo color{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        color.imageView = t.view;
        color.imageLayout = t.layout;
        color.loadOp = load, color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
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
    if (!drawn) pass(now, VK_ATTACHMENT_LOAD_OP_CLEAR, [] {});
    if (!before) pass(was, VK_ATTACHMENT_LOAD_OP_CLEAR, [] {});
    transition(now, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    transition(was, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    if (shadow_moved_.width != now.width || shadow_moved_.height != now.height) {
        if (shadow_moved_.image) dead_targets_.push_back(shadow_moved_);
        shadow_moved_ = create_image(VK_FORMAT_R8_UNORM, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                                     VK_IMAGE_ASPECT_COLOR_BIT, now.width, now.height);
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
    pass(shadow_moved_, VK_ATTACHMENT_LOAD_OP_DONT_CARE, [&] {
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
            fsr3_ready_ = 0;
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
    if (camera && !s->cut) draw_object_motion(*depth);
    object_motion_.clear();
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
        fsr3_ready_ = 0;
        return;
    }
    scene_.reset = false;
    // The output (RGBA8, GENERAL) into the frame's BGRA8, one to one.
    VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    b.srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, b.srcAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
    b.dstStageMask = VK_PIPELINE_STAGE_2_BLIT_BIT, b.dstAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT;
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
            for (Target* t : {&fg_hudless_, &fg_with_hud_, &fg_out_})
                *t = create_target(VK_FORMAT_R8G8B8A8_UNORM, use, VK_IMAGE_ASPECT_COLOR_BIT);
        }
        transition(fg_hudless_, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        VkImageCopy copy{};
        copy.srcSubresource = copy.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        copy.extent = {back.width, back.height, 1};
        vkCmdCopyImage(cmd_, fsr3_.output_image(), VK_IMAGE_LAYOUT_GENERAL, fg_hudless_.image, fg_hudless_.layout, 1, &copy);
        fg_due_ = true;
        fg_last_ = in;
    }
    // This blit's read before the next frame's upscaler writes the output again.
    VkMemoryBarrier2 m{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    m.srcStageMask = VK_PIPELINE_STAGE_2_BLIT_BIT, m.srcAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT;
    m.dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, m.dstAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
    dep = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dep.memoryBarrierCount = 1, dep.pMemoryBarriers = &m;
    vkCmdPipelineBarrier2(cmd_, &dep);
}

VkBuffer VulkanRenderer::staging_buffer(VkDeviceSize bytes, const std::function<void(uint8_t*)>& fill) {
    VkBuffer staging = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size = std::max<VkDeviceSize>(bytes, 4);
    bi.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    check(vkCreateBuffer(device_, &bi, nullptr, &staging), "vkCreateBuffer");
    VkMemoryRequirements req{};
    vkGetBufferMemoryRequirements(device_, staging, &req);
    VkMemoryAllocateInfo alloc{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    alloc.allocationSize = req.size;
    alloc.memoryTypeIndex = memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    check(vkAllocateMemory(device_, &alloc, nullptr, &memory), "vkAllocateMemory");
    check(vkBindBufferMemory(device_, staging, memory, 0), "vkBindBufferMemory");
    void* mapped = nullptr;
    check(vkMapMemory(device_, memory, 0, bi.size, 0, &mapped), "vkMapMemory");
    fill(static_cast<uint8_t*>(mapped));
    vkUnmapMemory(device_, memory);
    staging_.emplace_back(staging, memory);
    return staging;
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
    if ((t.sx > 1 || t.sy > 1) && t.format == VK_FORMAT_B8G8R8A8_UNORM && blits_) {
        if (upload_scratch_.width < im.width || upload_scratch_.height < im.height) {
            if (upload_scratch_.image) dead_targets_.push_back(upload_scratch_);
            // (SAMPLED too: create_image makes every image a view, which a transfer-only image can't have.)
            upload_scratch_ = create_image(VK_FORMAT_B8G8R8A8_UNORM,
                                           VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                                           VK_IMAGE_ASPECT_COLOR_BIT, std::max(upload_scratch_.width, im.width),
                                           std::max(upload_scratch_.height, im.height));
        }
        const VkBuffer staging = staging_buffer(VkDeviceSize(im.width) * im.height * 4, [&](uint8_t* bgra) {
            const uint8_t* p = im.rgba.data();
            for (size_t i = 0, n = size_t(im.width) * im.height; i < n; ++i, p += 4, bgra += 4) {
                const uint8_t px[4] = {p[2], p[1], p[0], p[3]};
                std::memcpy(bgra, px, 4);
            }
        });
        end_pass(EndWhy::Write);
        record();
        Target& u = upload_scratch_;
        transition(u, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);  // (after the last blit's read of it)
        VkBufferImageCopy r{};
        r.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        r.imageExtent = {im.width, im.height, 1};
        vkCmdCopyBufferToImage(cmd_, staging, u.image, u.layout, 1, &r);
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
    const VkBuffer staging = staging_buffer(VkDeviceSize(w) * h * 4, [&](uint8_t* bgra) {
        const size_t row_bytes = size_t(w) * 4;
        std::vector<uint8_t> row(row_bytes);
        for (uint32_t gy = 0; gy < im.height; ++gy) {
            const uint8_t* p = &im.rgba[size_t(gy) * im.width * 4];
            uint8_t* out = row.data();
            for (uint32_t gx = 0; gx < im.width; ++gx, p += 4) {
                const uint8_t px[4] = {p[2], p[1], p[0], p[3]};
                for (uint32_t k = 0; k < t.sx; ++k, out += 4) std::memcpy(out, px, 4);
            }
            for (uint32_t k = 0; k < t.sy; ++k) std::memcpy(bgra + (size_t(gy) * t.sy + k) * row_bytes, row.data(), row_bytes);
        }
    });
    end_pass(EndWhy::Write);
    record();
    const VkImageLayout before = t.layout;  // a render target goes back to being sampled
    transition(t, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkBufferImageCopy r{};
    r.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    r.imageOffset = {int32_t(x0 * t.sx), int32_t(y0 * t.sy), 0};
    r.imageExtent = {w, h, 1};
    vkCmdCopyBufferToImage(cmd_, staging, t.image, t.layout, 1, &r);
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
    const bool fsr = picture_.fsr && (width > frame.width || height > frame.height);
    if (fsr) fsr_objects(width, height);
    if (picture_.smaa) smaa_objects(frame);
    record();
    transition(frame, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    Target& smoothed = picture_.smaa ? run_smaa(frame) : frame;
    return read(fsr ? run_fsr(smoothed) : smoothed);
}

Image VulkanRenderer::read(Target& t, bool full) {
    // The read-back buffer, kept and grown to the largest image read.
    const VkDeviceSize bytes = VkDeviceSize(t.width) * t.height * 4;
    if (bytes > readback_size_) {
        if (readback_) {
            wait_idle();
            vkDestroyBuffer(device_, readback_, nullptr);
            vkFreeMemory(device_, readback_memory_, nullptr);
        }
        readback_size_ = std::max(bytes, VkDeviceSize(config_.width) * config_.height * 4);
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
        check(vkAllocateMemory(device_, &alloc, nullptr, &readback_memory_), "vkAllocateMemory");
        check(vkBindBufferMemory(device_, readback_, readback_memory_, 0), "vkBindBufferMemory");
    }
    end_pass(EndWhy::Read);
    record();
    const VkImageLayout before = t.layout;
    transition(t, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    VkBufferImageCopy region{};
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent = {t.width, t.height, 1};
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
    if (before == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) transition(t, before);
    submit();
    wait_idle();

    // Out of the mapping in one sequential copy, then worked on in ordinary
    // memory: if the buffer had to be uncached, strided byte reads from it
    // would each be a trip over the bus.
    std::vector<uint8_t> host(static_cast<size_t>(bytes));
    {
        void* mapped = nullptr;
        check(vkMapMemory(device_, readback_memory_, 0, bytes, 0, &mapped), "vkMapMemory");
        std::memcpy(host.data(), mapped, host.size());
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
constexpr VkDeviceSize kRingBytes = 32ull << 20;  // a slot's (kSlots of them)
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
constexpr uint32_t kArenaVerticesHuge = 1u << 21, kArenaVerticesLarge = 1u << 20, kArenaVerticesSmall = 1u << 19, kSlotVertices = 1u << 18;
constexpr VkDeviceSize kLargeArenaMemory = 4ull << 30, kHugeArenaMemory = 8ull << 30;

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
        const VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 2 * kSlots};
        VkDescriptorPoolCreateInfo dp{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        dp.maxSets = kSlots;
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
    ring_size_ = kRingBytes;
    for (Slot& slot : slots_) {
        VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bi.size = ring_size_;
        bi.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT |
                   VK_BUFFER_USAGE_TRANSFER_SRC_BIT;  // also texels on their way to an image
        bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        check(vkCreateBuffer(device_, &bi, nullptr, &slot.ring), "vkCreateBuffer");
        VkMemoryRequirements req{};
        vkGetBufferMemoryRequirements(device_, slot.ring, &req);
        VkMemoryAllocateInfo alloc{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        alloc.allocationSize = req.size;
        alloc.memoryTypeIndex = memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        check(vkAllocateMemory(device_, &alloc, nullptr, &slot.ring_memory), "vkAllocateMemory");
        check(vkBindBufferMemory(device_, slot.ring, slot.ring_memory, 0), "vkBindBufferMemory");
        void* mapped = nullptr;
        check(vkMapMemory(device_, slot.ring_memory, 0, ring_size_, 0, &mapped), "vkMapMemory");
        slot.ring_mapped = static_cast<uint8_t*>(mapped);

        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        ai.descriptorPool = uniform_pool_;
        ai.descriptorSetCount = 1;
        ai.pSetLayouts = &set_layout_;
        check(vkAllocateDescriptorSets(device_, &ai, &slot.uniform_set), "vkAllocateDescriptorSets");
        const VkDescriptorBufferInfo ub[2] = {{slot.ring, 0, nv2a::kVsUniformVec4s * 16}, {slot.ring, 0, nv2a::kFsUniformVec4s * 16}};
        VkWriteDescriptorSet writes[2]{};
        for (uint32_t i = 0; i < 2; ++i) {
            writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[i].dstSet = slot.uniform_set;
            writes[i].dstBinding = i;
            writes[i].descriptorCount = 1;
            writes[i].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
            writes[i].pBufferInfo = &ub[i];
        }
        vkUpdateDescriptorSets(device_, 2, writes, 0, nullptr);
    }
    VkDeviceSize device_memory = 0;
    for (uint32_t i = 0; i < memory_.memoryHeapCount; ++i)
        if (memory_.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) device_memory = std::max(device_memory, memory_.memoryHeaps[i].size);
    arena_vertices_ = device_memory >= kHugeArenaMemory    ? kArenaVerticesHuge
                      : device_memory >= kLargeArenaMemory ? kArenaVerticesLarge
                                                           : kArenaVerticesSmall;
    arena_free_ = {{0u, arena_vertices_}};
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
            qi.queryCount = kSlots * 4;
            check(vkCreateQueryPool(device_, &qi, nullptr, &times_), "vkCreateQueryPool");
            tick_ns_ = gp.limits.timestampPeriod;
        }
    }
    use_slot(0);
    // With memory to spare every attribute's plane is made now, not at the
    // first draw that wants it: the game's first frames made 14 of them,
    // each a GPU allocation and its pages touched (a 34 ms frame).
    if (device_memory >= kLargeArenaMemory)
        for (uint32_t a = 0; a < 16; ++a) plane(a);
}

// An attribute's plane, made when first wanted: device-local memory the
// CPU can write where the GPU has it (integrated GPUs, Apple's, the
// Raspberry Pi's, resizable BAR), else host memory, which the GPU reads as
// it reads the ring.
VulkanRenderer::Plane& VulkanRenderer::make_plane(uint32_t attribute) {
    Plane& p = planes_[attribute];
    const VkDeviceSize bytes = VkDeviceSize(arena_vertices_ + kSlots * kSlotVertices) * 16;
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size = bytes;
    bi.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
    bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    check(vkCreateBuffer(device_, &bi, nullptr, &p.buffer), "vkCreateBuffer");
    VkMemoryRequirements req{};
    vkGetBufferMemoryRequirements(device_, p.buffer, &req);
    const VkMemoryPropertyFlags visible = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    uint32_t type = UINT32_MAX;
    for (uint32_t i = 0; i < memory_.memoryTypeCount && type == UINT32_MAX; ++i) {
        const VkMemoryPropertyFlags f = memory_.memoryTypes[i].propertyFlags;
        const VkDeviceSize heap = memory_.memoryHeaps[memory_.memoryTypes[i].heapIndex].size;
        if ((req.memoryTypeBits & (1u << i)) && (f & (visible | VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) == (visible | VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) &&
            heap >= (VkDeviceSize(256) << 20))  // at least 256 MB of it, not a small window
            type = i;
    }
    VkMemoryAllocateInfo alloc{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    alloc.allocationSize = req.size;
    // (Device-local memory the CPU writes can be a small window that runs
    // out: then host memory.)
    VkResult made = VK_ERROR_OUT_OF_DEVICE_MEMORY;
    if (type != UINT32_MAX) alloc.memoryTypeIndex = type, made = vkAllocateMemory(device_, &alloc, nullptr, &p.memory);
    if (made != VK_SUCCESS) {
        alloc.memoryTypeIndex = memory_type(req.memoryTypeBits, visible);
        check(vkAllocateMemory(device_, &alloc, nullptr, &p.memory), "vkAllocateMemory");
    }
    check(vkBindBufferMemory(device_, p.buffer, p.memory, 0), "vkBindBufferMemory");
    void* mapped = nullptr;
    check(vkMapMemory(device_, p.memory, 0, bytes, 0, &mapped), "vkMapMemory");
    p.mapped = static_cast<uint8_t*>(mapped);
    // Its pages touched now, not as the vertices go in (a fault for each
    // page then, mid-frame).
    std::memset(p.mapped, 0, size_t(bytes));
    ++counts_.planes;
    return p;
}

bool VulkanRenderer::arena_alloc(uint32_t vertices, uint32_t* first) {
    if (!vertices) return false;
    std::lock_guard<std::mutex> hold(arena_lock_);
    for (auto it = arena_free_.begin(); it != arena_free_.end(); ++it) {
        if (it->second < vertices) continue;
        const uint32_t at = it->first, left = it->second - vertices;
        arena_free_.erase(it);
        if (left) arena_free_[at + vertices] = left;
        *first = at;
        arena_used_ += vertices;
        counts_.arena_peak = std::max(counts_.arena_peak, arena_used_);
        return true;
    }
    return false;
}

float* VulkanRenderer::arena_attribute(uint32_t attribute, uint32_t first) {
    if (attribute >= 16 || first >= arena_vertices_) fatal("a vertex attribute outside the arena", VK_ERROR_OUT_OF_DEVICE_MEMORY);
    return reinterpret_cast<float*>(plane(attribute).mapped + size_t(first) * 16);
}

// Given back now, but usable only once what was recorded so far has run:
// with this submission, after its fence (retire).
void VulkanRenderer::arena_free(uint32_t first, uint32_t vertices) {
    if (vertices) arena_freed_.push_back({first, vertices});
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
    ring_ = sl.ring, ring_memory_ = sl.ring_memory, ring_mapped_ = sl.ring_mapped;
    acquired_ = sl.acquired;
    ring_used_ = 0;
    slot_vertices_ = 0;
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

void VulkanRenderer::retire(uint32_t i) {
    Slot& sl = slots_[i];
    if (sl.pending) {
        check(vkWaitForFences(device_, 1, &sl.fence, VK_TRUE, UINT64_MAX), "vkWaitForFences");
        check(vkResetFences(device_, 1, &sl.fence), "vkResetFences");
        sl.pending = false;
        if (sl.timed) {
            uint64_t t[4] = {};
            if (vkGetQueryPoolResults(device_, times_, i * 4, sl.timed_present ? 4 : 2, sizeof t, t, sizeof t[0], VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) {
                stats_.gpu_ms += double(t[1] - t[0]) * tick_ns_ / 1e6;
                if (sl.timed_present) stats_.present_ms += double(t[3] - t[2]) * tick_ns_ / 1e6;
            }
            sl.timed = sl.timed_present = false;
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
        if (spare_targets_.size() > kSpareTargets) drop_target(spare_targets_.front()), spare_targets_.erase(spare_targets_.begin());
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
    if (u.valid && u.data.size() == n && !(m[0] & ~u.held[0]) && !(m[1] & ~u.held[1]) && !(m[2] & ~u.held[2]) &&
        !(m[3] & ~u.held[3]) && std::ranges::all_of(read.runs, [&](const ConstantsRead::Run& run) {
            return same_vec4s(u.data.data() + run.first * 4, c.vs_uniforms + run.first * 4, run.count);
        }))
        return u.at;
    // Only the vec4s read go in (a program reads a few dozen of the 194);
    // the shader never looks at the rest.
    const uint32_t at = uint32_t(ring_alloc(VkDeviceSize(n) * sizeof(float), uniform_align_, nullptr));
    u.data.resize(n);
    for (const auto& [first, count] : read.runs) {
        std::memcpy(ring_mapped_ + at + size_t(first) * 16, c.vs_uniforms + size_t(first) * 4, size_t(count) * 16);
        std::memcpy(u.data.data() + size_t(first) * 4, c.vs_uniforms + size_t(first) * 4, size_t(count) * 16);
    }
    u.at = at, u.valid = true, u.held = m;
    return at;
}

// A uniform block into the ring, or where the same bytes already are.
uint32_t VulkanRenderer::put_uniforms(uint32_t block, const float* data, VkDeviceSize bytes) {
    UniformCopy& u = last_uniforms_[block];
    const size_t n = size_t(bytes / sizeof(float));
    if (u.valid && u.data.size() == n && same_vec4s(u.data.data(), data, n / 4)) return u.at;
    return store_uniforms(block, data, bytes);
}

uint32_t VulkanRenderer::store_uniforms(uint32_t block, const float* data, VkDeviceSize bytes) {
    UniformCopy& u = last_uniforms_[block];
    const size_t n = size_t(bytes / sizeof(float));
    const uint32_t at = uint32_t(ring_alloc(bytes, uniform_align_, data));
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
// slot has, or a slot's run out), else the next submission's slot.
uint32_t VulkanRenderer::own_vertices(uint32_t count) {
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
    if (count > kSlotVertices) fatal("a draw with more vertices than the vertex planes have room for", VK_ERROR_OUT_OF_DEVICE_MEMORY);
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
        if (bytes > ring_size_) fatal("a draw larger than the vertex ring", VK_ERROR_OUT_OF_DEVICE_MEMORY);
        ++counts_.room_submissions;
        next_submission();
        at = 0;
    }
    if (data) std::memcpy(ring_mapped_ + at, data, size_t(bytes));
    ring_used_ = at + bytes;
    return at;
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

namespace {

// The library's record of a pipeline's shaders: the vertex program, field
// by field, and the combiners as they are.
constexpr char kLibraryMagic[8] = {'Q', 'I', 'L', 'I', 'N', 'P', 'L', '1'};
std::string library_sources(const vsh::Program& p, const nv2a::CombinerSetup& cs) {
    std::string out;
    auto put32 = [&](uint32_t v) { out.append(reinterpret_cast<const char*>(&v), 4); };
    put32(p.header);
    put32(uint32_t(p.code.size()));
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
    out.append(reinterpret_cast<const char*>(&cs), sizeof cs);
    return out;
}
bool library_read(std::string_view& in, vsh::Program& p, nv2a::CombinerSetup& cs) {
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
        }
        i.constant = *q++, i.relative = *q++ != 0, i.temp = *q++, i.mac_temp_mask = *q++, i.ilu_temp_mask = *q++, i.out_mask = *q++;
        i.out_is_const = *q++ != 0, i.out_address = *q++, i.out_from_ilu = *q++ != 0, i.final = *q++ != 0;
    }
    return take(&cs, sizeof cs);
}

}  // namespace

VulkanRenderer::PipelineKey VulkanRenderer::pipeline_key(const DrawCmd& c, bool depth) {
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
    if (library_.worker.joinable()) {
        std::unique_lock<std::mutex> hold(library_.lock);
        library_.done.wait(hold, [&] { return !library_.busy || library_.current != k; });
        if (auto it = library_.made.find(k); it != library_.made.end()) {
            const VkPipeline p = it->second;
            library_.made.erase(it);
            const auto known = library_.sources.find(k);
            if (c.vs_program && c.fs_setup && known != library_.sources.end() && known->second == library_sources(*c.vs_program, *c.fs_setup)) {
                pipelines_[k] = p;
                return p;
            }
            vkDestroyPipeline(device_, p, nullptr);  // never used
        }
        library_.claimed.insert(k);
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
    // thread run beside them.
    builder_.most = std::clamp(std::thread::hardware_concurrency() / 2, 1u, 4u);
}

// Queues one, and starts another thread only where those there are have more
// than they can take at once: a renderer that makes no pipelines has none.
void VulkanRenderer::ask_builder(const std::shared_ptr<Build>& wanted) {
    bool enough;
    {
        std::lock_guard<std::mutex> hold(builder_.lock);
        builder_.queue.push_back(wanted);
        enough = builder_.queue.size() <= builder_.idle;
    }
    builder_.wake.notify_one();
    if (enough || builder_.workers.size() >= builder_.most) return;
    builder_.workers.emplace_back([this] {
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
            const VkPipeline p = make_pipeline(b->key, b->vs, b->fs);
            {
                std::lock_guard<std::mutex> hold(builder_.lock);
                b->made = p, b->done = true;
            }
            builder_.done.notify_all();
        }
    });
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
}

// A pipeline the builder was asked for, waited for and kept with the rest.
VkPipeline VulkanRenderer::take_build(const std::shared_ptr<Build>& b) {
    if (auto it = pipelines_.find(b->key); it != pipelines_.end()) return it->second;
    const auto t0 = std::chrono::steady_clock::now();
    {
        std::unique_lock<std::mutex> hold(builder_.lock);
        builder_.done.wait(hold, [&] { return b->done.load(); });
    }
    // QILIN_TRACE_PIPELINES=1: each pipeline made for a draw, and how long the draws waited for it.
    static const bool trace = std::getenv("QILIN_TRACE_PIPELINES") != nullptr;
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    ++costs_.pipelines, costs_.pipeline_ms += ms;
    if (trace) std::fprintf(stderr, "qilin: pipeline %zu made for a draw, waited %.2f ms\n", pipelines_.size() + 1, ms);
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
VkPipeline VulkanRenderer::make_pipeline(const PipelineKey& k, VkShaderModule vs, VkShaderModule fs, bool marks) const {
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
    check(vkCreateGraphicsPipelines(device_, pipeline_cache_, 1, &info, nullptr, &p), "vkCreateGraphicsPipelines");
    return p;
}

// The library file: a header (kLibraryMagic, then the sizes of the key's
// and the combiners' records, which tell an older layout), then entries,
// each the key's fields and its shaders' sources with their length.
void VulkanRenderer::write_library_entry(std::ostream& out, const PipelineKey& k, const std::string& sources) {
    out.write(reinterpret_cast<const char*>(&k.vs), 8).write(reinterpret_cast<const char*>(&k.fs), 8);
    out.write(reinterpret_cast<const char*>(&k.inputs), 4).write(reinterpret_cast<const char*>(&k.constant_inputs), 4);
    const uint8_t bytes[10] = {k.primitive, k.blend, k.write_mask, k.factors[0], k.factors[1], k.factors[2], k.factors[3], k.ops[0], k.ops[1], k.depth};
    out.write(reinterpret_cast<const char*>(bytes), sizeof bytes);
    const uint32_t n = uint32_t(sources.size());
    out.write(reinterpret_cast<const char*>(&n), 4).write(sources.data(), std::streamsize(n));
}

constexpr uint32_t kLibraryLayout[2] = {34, uint32_t(sizeof(nv2a::CombinerSetup))};

// The whole file again, through a temporary as the driver's cache is: written
// over in place, a crash or a power cut partway lost every pipeline recorded
// so far, and the next run made each at its first draw again.
void VulkanRenderer::write_library() {
    std::ostringstream out(std::ios::binary);
    out.write(kLibraryMagic, 8).write(reinterpret_cast<const char*>(kLibraryLayout), 8);
    for (const PipelineKey& k : library_.order) write_library_entry(out, k, library_.sources[k]);
    platform::atomic_write(library_.path, out.view());  // (it fails: the old file stays, read as far as it goes)
}

void VulkanRenderer::start_library() {
    if (config_.pipeline_cache.empty()) return;
    library_.path = qilin::native_path(config_.pipeline_cache).replace_filename("pipeline_library.bin");  // a UTF-8 name
    const uint32_t* layout = kLibraryLayout;
    std::string data;
    if (std::ifstream in(library_.path, std::ios::binary); in) data.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    struct Entry {
        PipelineKey key;
        vsh::Program program;
        nv2a::CombinerSetup setup;
    };
    std::vector<Entry> entries;
    bool older = false;  // entries to write again
    bool whole = data.size() >= 16 && std::memcmp(data.data(), kLibraryMagic, 8) == 0 && std::memcmp(data.data() + 8, layout, 8) == 0;
    if (whole) {
        std::string_view in(data);
        in.remove_prefix(16);
        while (!in.empty()) {
            Entry e;
            PipelineKey& k = e.key;
            uint8_t b[10];
            uint32_t n = 0;
            if (in.size() < 38) break;
            std::memcpy(&k.vs, in.data(), 8), std::memcpy(&k.fs, in.data() + 8, 8);
            std::memcpy(&k.inputs, in.data() + 16, 4), std::memcpy(&k.constant_inputs, in.data() + 20, 4);
            std::memcpy(b, in.data() + 24, 10), std::memcpy(&n, in.data() + 34, 4);
            in.remove_prefix(38);
            k.primitive = b[0], k.blend = b[1], k.write_mask = b[2], k.factors[0] = b[3], k.factors[1] = b[4], k.factors[2] = b[5];
            k.factors[3] = b[6], k.ops[0] = b[7], k.ops[1] = b[8], k.depth = b[9];
            if (in.size() < n || k.primitive > 4) break;
            if (k.primitive != topology_class(Primitive(k.primitive))) {  // written before topology was dynamic (round 7)
                k.primitive = topology_class(Primitive(k.primitive));
                older = true;
            }
            std::string_view src = in.substr(0, n);
            in.remove_prefix(n);
            if (!library_read(src, e.program, e.setup) || !src.empty() || library_.sources.count(k)) continue;
            library_.sources[k] = library_sources(e.program, e.setup);
            library_.order.push_back(k);
            entries.push_back(std::move(e));
        }
        whole = in.empty();  // else what's after a damaged entry is dropped, and the file written again
    }
    if (!whole || older) write_library();
    library_.out.open(library_.path, std::ios::binary | std::ios::app);
    if (entries.empty()) return;
    library_.worker = std::thread([this, entries = std::move(entries)] {
        const auto t0 = std::chrono::steady_clock::now();
        uint32_t count = 0;
        for (const Entry& e : entries) {
            if (library_.stop) break;
            {
                std::lock_guard<std::mutex> hold(library_.lock);
                if (library_.claimed.count(e.key)) continue;
                library_.busy = true, library_.current = e.key;
            }
            VkPipeline p = VK_NULL_HANDLE;
            VkShaderModule modules[2] = {};
            try {
                const std::vector<uint32_t> code[2] = {nv2a::vertex_program(e.program, e.key.inputs), nv2a::combiners(e.setup)};
                for (int i = 0; i < 2; ++i) {
                    VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
                    info.codeSize = code[i].size() * 4;
                    info.pCode = code[i].data();
                    if (vkCreateShaderModule(device_, &info, nullptr, &modules[i]) != VK_SUCCESS) throw std::runtime_error("vkCreateShaderModule");
                }
                p = make_pipeline(e.key, modules[0], modules[1]);
            } catch (const std::exception&) {
                p = VK_NULL_HANDLE;  // made when a draw wants it, or reported then
            }
            for (VkShaderModule m : modules)
                if (m) vkDestroyShaderModule(device_, m, nullptr);
            {
                std::lock_guard<std::mutex> hold(library_.lock);
                library_.busy = false;
                if (p) library_.made[e.key] = p, ++count;
            }
            library_.done.notify_all();
        }
        if (std::getenv("QILIN_TRACE_PIPELINES"))
            std::fprintf(stderr, "qilin: %u of the library's %zu pipelines made ahead, in %.2f s\n", count, entries.size(),
                         std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
    });
}

void VulkanRenderer::record_in_library(const PipelineKey& k, const DrawCmd& c) {
    if (!library_.out.is_open() || !c.vs_program || !c.fs_setup) return;
    std::string src = library_sources(*c.vs_program, *c.fs_setup);
    auto it = library_.sources.find(k);
    if (it == library_.sources.end()) {
        write_library_entry(library_.out, k, src);
        library_.sources.emplace(k, std::move(src));
        library_.order.push_back(k);
    } else if (it->second != src) {
        it->second = std::move(src), library_.stale = true;
    }
}

void VulkanRenderer::stop_library() {
    library_.stop = true;
    if (library_.worker.joinable()) library_.worker.join();
    for (auto& [k, p] : library_.made) vkDestroyPipeline(device_, p, nullptr);
    library_.made.clear();
    library_.out.close();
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
Packing packing_for(const std::vector<uint8_t>& rgba) {
    bool grey = true, opaque = true, dark = true, red_green = true;
    for (size_t i = 0; i + 3 < rgba.size() && (grey || red_green); i += 4) {
        const uint8_t* p = &rgba[i];
        grey = grey && p[0] == p[1] && p[1] == p[2], opaque = opaque && p[3] == 255, dark = dark && (p[0] | p[1] | p[2]) == 0;
        red_green = red_green && (p[2] | p[3]) == 0;
    }
    if (rgba.empty()) return Packing::Rgba;
    if (grey) return dark ? Packing::Alpha : opaque ? Packing::Grey : Packing::GreyAlpha;
    return red_green ? Packing::RedGreen : Packing::Rgba;
}

uint32_t packed_bytes(Packing p) { return p == Packing::Rgba ? 4 : p == Packing::GreyAlpha || p == Packing::RedGreen ? 2 : 1; }

std::vector<uint8_t> pack_texels(const std::vector<uint8_t>& rgba, Packing p) {
    const size_t n = rgba.size() / 4;
    std::vector<uint8_t> out(n * packed_bytes(p));
    for (size_t i = 0; i < n; ++i) switch (p) {
        case Packing::Grey: out[i] = rgba[i * 4]; break;
        case Packing::GreyAlpha: out[i * 2] = rgba[i * 4], out[i * 2 + 1] = rgba[i * 4 + 3]; break;
        case Packing::Alpha: out[i] = rgba[i * 4 + 3]; break;
        case Packing::RedGreen: out[i * 2] = rgba[i * 4], out[i * 2 + 1] = rgba[i * 4 + 1]; break;
        case Packing::Rgba: std::memcpy(&out[i * 4], &rgba[i * 4], 4); break;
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
    if (!data.has_complete_data() || (data.blocks != Blocks::None && (!takes_blocks_ || data.depth > 1))) return 0;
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
    const Packing packing = t.blocks == Blocks::None ? packing_for(t.rgba) : Packing::Rgba;
    if (stats_.on && t.blocks == Blocks::None) {
        const size_t kind = size_t(packing);
        ++stats_.textures, stats_.texture_bytes += t.rgba.size();
        ++stats_.compact_textures[kind], stats_.compact_bytes[kind] += t.rgba.size();
    }
    Texture tex = make_texture(t, packing);
    if (packing == Packing::Rgba) {
        upload_texels(tex.image, t, true, t.rgba, 4);
    } else {
        std::vector<uint8_t> packed = pack_texels(t.rgba, packing);
        upload_texels(tex.image, t, true, packed, packed_bytes(packing));
        unpacked_[next_texture_].packed = std::move(packed);
    }
    const uint32_t id = next_texture_++;
    textures_[id] = tex;
    return id;
}

VulkanRenderer::Texture VulkanRenderer::make_texture(const TextureData& t, Packing packing) {
    const uint32_t layers = t.faces;
    VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    info.imageType = t.dims() == 3 ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D;
    info.flags = t.faces == 6 ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0;
    info.format = t.blocks == Blocks::Bc1   ? VK_FORMAT_BC1_RGBA_UNORM_BLOCK
                  : t.blocks == Blocks::Bc2 ? VK_FORMAT_BC2_UNORM_BLOCK
                  : t.blocks == Blocks::Bc3 ? VK_FORMAT_BC3_UNORM_BLOCK
                  : packing == Packing::GreyAlpha || packing == Packing::RedGreen ? VK_FORMAT_R8G8_UNORM
                  : packing != Packing::Rgba      ? VK_FORMAT_R8_UNORM
                                                  : VK_FORMAT_R8G8B8A8_UNORM;
    if (t.blocks != Blocks::None && (!takes_blocks_ || t.dims() == 3))
        stop_run("renderer: BC blocks for a device or shape that doesn't take them");
    info.extent = {t.width, t.height, t.depth};
    info.mipLevels = t.levels;
    info.arrayLayers = layers;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.tiling = VK_IMAGE_TILING_OPTIMAL;
    info.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    Texture tex;
    check(vkCreateImage(device_, &info, nullptr, &tex.image), "vkCreateImage");
    VkMemoryRequirements req{};
    vkGetImageMemoryRequirements(device_, tex.image, &req);
    if (pool_take(req, memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT), tex)) {
        check(vkBindImageMemory(device_, tex.image, texture_blocks_[tex.pooled - 1].memory, tex.pool_offset), "vkBindImageMemory");
    } else {
        tex.memory = image_memory(req);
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
        TextureData full;
        full.width = tex.width, full.height = tex.height, full.depth = tex.depth, full.levels = tex.levels, full.faces = tex.faces;
        full.rgba = unpack_texels(u.packed, tex.packing);
        u.rgba = make_texture(full, Packing::Rgba);
        upload_texels(u.rgba.image, full, true, full.rgba, 4);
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
    const Texture& x = it->second;
    if (x.width != t.width || x.height != t.height || x.depth != t.depth || x.levels != t.levels || x.faces != t.faces || x.blocks != t.blocks)
        return false;
    if (x.packing == Packing::Rgba) {  // takes any texels
        upload_texels(x.image, t, false, t.rgba, 4);
        return true;
    }
    if (packing_for(t.rgba) != x.packing) return false;  // a texture of its own
    Unpacked& u = unpacked_.at(id);
    u.packed = pack_texels(t.rgba, x.packing);
    upload_texels(x.image, t, false, u.packed, packed_bytes(x.packing));
    if (u.rgba.view) {  // made again if a draw needs it
        if (texture_views_[id & 255].id == id) texture_views_[id & 255] = {};
        dead_textures_.push_back(u.rgba);
        u.rgba = {};
    }
    return true;
}

void VulkanRenderer::upload_texels(VkImage image, const TextureData& t, bool fresh, const std::vector<uint8_t>& texels, uint32_t texel_bytes) {
    // The pass is left closed: the next draw opens it again, so consecutive
    // uploads need no attachment loads and stores between them.
    end_pass(EndWhy::Upload);
    record();
    if (stats_.on) ++stats_.uploads, stats_.upload_bytes += texels.size();
    // Where the texels come from: the ring, else a buffer freed after the submission.
    VkBuffer from = VK_NULL_HANDLE;
    VkDeviceSize base = 0;
    const VkDeviceSize bytes = std::max<VkDeviceSize>(texels.size(), 4);
    if (bytes <= ring_size_ / 2) {
        base = ring_alloc(bytes, 16, texels.empty() ? nullptr : texels.data());  // may submit first: then this goes in the next
        from = ring_;
    } else {
        VkDeviceMemory staging_memory = VK_NULL_HANDLE;
        VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bi.size = bytes;
        bi.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        check(vkCreateBuffer(device_, &bi, nullptr, &from), "vkCreateBuffer");
        VkMemoryRequirements req{};
        vkGetBufferMemoryRequirements(device_, from, &req);
        VkMemoryAllocateInfo alloc{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        alloc.allocationSize = req.size;
        alloc.memoryTypeIndex = memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        check(vkAllocateMemory(device_, &alloc, nullptr, &staging_memory), "vkAllocateMemory");
        check(vkBindBufferMemory(device_, from, staging_memory, 0), "vkBindBufferMemory");
        void* mapped = nullptr;
        check(vkMapMemory(device_, staging_memory, 0, bytes, 0, &mapped), "vkMapMemory");
        std::memcpy(mapped, texels.data(), texels.size());
        vkUnmapMemory(device_, staging_memory);
        staging_.emplace_back(from, staging_memory);
    }
    record();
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
    vkCmdPipelineBarrier2(cmd_, &dep);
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
    vkCmdCopyBufferToImage(cmd_, from, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, uint32_t(regions.size()), regions.data());
    b.srcStageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
    b.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    b.dstStageMask = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
    b.dstAccessMask = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
    b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    b.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    vkCmdPipelineBarrier2(cmd_, &dep);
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
    return n;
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
    const Target n = rescaled(t, scale);
    dead_targets_.push_back(t);  // draws before this may still sample it
    t = n;
}

void VulkanRenderer::set_resolution_scale(uint32_t x, uint32_t y) {
    x = std::clamp<uint32_t>(x, 1, 8), y = std::clamp<uint32_t>(y, 1, 8);
    // (No larger than the device's images take: see init.)
    x = std::clamp(max_image_2d_ / config_.width, 1u, x), y = std::clamp(max_image_2d_ / config_.height, 1u, y);
    if (x == config_.scale_x && y == config_.scale_y) return;
    end_pass(EndWhy::Scale);
    wait_idle();
    config_.scale_x = x, config_.scale_y = y;
    // Each image made again at the new size: colour scaled across (linear),
    // depth and stencil cleared (the game clears them each frame).
    std::vector<Target> old;
    record();
    auto remake = [&](Target& t) {
        const Target n = rescaled(t, 0);
        old.push_back(t);
        t = n;
    };
    for (Target& t : color_) remake(t);
    if (depth_.image) remake(depth_);
    for (auto& [id, t] : render_targets_)
        if (!t.own_scale) remake(t);  // (a dying character's silhouette, drawn once, stays as sharp as it was)
    for (auto& [id, t] : depth_targets_) remake(t);
    // The scene FSR 3 was to draw next was of the old size (and may not fit
    // the new images): this frame is drawn as it is, the next starts afresh.
    scene_.active = false;
    scene_.reset = true;
    submit();
    wait_idle();
    drop_spare_targets();  // at the old render resolution's sizes
    for (Target& t : old) {
        vkDestroyImageView(device_, t.view, nullptr);
        if (t.depth_view) vkDestroyImageView(device_, t.depth_view, nullptr);
        if (t.stencil_view) vkDestroyImageView(device_, t.stencil_view, nullptr);
        vkDestroyImage(device_, t.image, nullptr);
        vkFreeMemory(device_, t.memory, nullptr);
    }
    // The texture sets named the old images' views; nothing is in flight.
    release_texture_sets();
    for (Slot& s : slots_) free_texture_sets_.insert(free_texture_sets_.end(), s.released.begin(), s.released.end()), s.released.clear();
    free_texture_sets_.insert(free_texture_sets_.end(), released_sets_.begin(), released_sets_.end());
    released_sets_.clear();
    drawn_.valid = false;
}

uint32_t VulkanRenderer::create_render_target(uint32_t width, uint32_t height, uint32_t scale) {
    Target t = create_target(VK_FORMAT_B8G8R8A8_UNORM,
                             VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                 VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                             VK_IMAGE_ASPECT_COLOR_BIT, width, height, scale);
    end_pass(EndWhy::CreateTarget);
    record();
    transition(t, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    const VkClearColorValue zero{};
    const VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdClearColorImage(cmd_, t.image, t.layout, &zero, 1, &range);
    transition(t, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    const uint32_t id = next_texture_++;
    render_targets_[id] = t;
    return id;
}

uint32_t VulkanRenderer::create_depth_target(uint32_t width, uint32_t height) {
    Target t = create_target(depth_format_,
                             VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                                 (depth_sampled_ ? VK_IMAGE_USAGE_SAMPLED_BIT : 0),
                             VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT, width, height);
    end_pass(EndWhy::CreateTarget);
    record();
    transition(t, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    const VkClearDepthStencilValue zero{};
    const VkImageSubresourceRange range{t.aspect, 0, 1, 0, 1};
    vkCmdClearDepthStencilImage(cmd_, t.image, t.layout, &zero, 1, &range);
    const uint32_t id = next_texture_++;
    depth_targets_[id] = t;
    return id;
}

bool VulkanRenderer::pack_depth(uint32_t depth_id, uint32_t rt_id) {
    auto di = depth_targets_.find(depth_id);
    auto rti = render_targets_.find(rt_id);
    if (!depth_sampled_ || di == depth_targets_.end() || rti == render_targets_.end()) return false;
    Target& from = di->second;
    Target& to = rti->second;
    if (from.width < to.width || from.height < to.height) return false;
    if (!pack_pipeline_) {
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
    ca.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;  // every texel is written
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
    end_pass(EndWhy::SetTarget);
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
    auto [p, fresh] = shadow_mark_pipelines_.try_emplace(k);
    if (fresh) p->second = make_pipeline(k, shader(c.vs_key, c.vs_code), shader(c.fs_key, c.fs_code), true);
    DrawRecord& m = shadow_marks_.emplace_back(r);
    m.build.reset();
    m.pipeline = p->second;
    m.mark = true;
    m.depth_write = m.stencil_test = false;  // the scene's depth and stencil stay as they are
}

void VulkanRenderer::draw(const DrawCmd& c) {
    const bool indexed = c.indices || c.indices_u16;
    if (c.vertex_count == 0 || (indexed && c.index_count == 0)) return;
    // Each stage's view; a render target sampled here must be ready to
    // read: its last pass ended and the image made readable, outside any pass.
    VkImageView views[kSamplers] = {};
    for (uint32_t i = 0; i < kSamplers; ++i) {
        if (!c.textures[i]) continue;
        ViewSlot& known = texture_views_[c.textures[i] & 255];
        if (known.id != c.textures[i])
            if (auto it = textures_.find(c.textures[i]); it != textures_.end()) known = {c.textures[i], it->second.view, it->second.packing != Packing::Rgba};
        if (known.id == c.textures[i]) {
            const SamplerDesc& sd = c.samplers[i];
            views[i] = known.packed && (sd.u == Address::Border || sd.v == Address::Border || sd.w == Address::Border) ? unpacked_view(known.id) : known.view;
            continue;
        }
        auto rt = render_targets_.find(c.textures[i]);
        if (rt == render_targets_.end()) continue;
        views[i] = rt->second.view;
        if (c.textures[i] == current_rt_) stop_run("renderer: a draw samples the texture it draws into");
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
    {
        const VkDeviceSize need = VkDeviceSize(std::popcount(c.constant_inputs)) * 32 + (indexed ? VkDeviceSize(c.index_count) * 4 + 4 : 0) +
                                  3 * (nv2a::kVsUniformVec4s * 16 + uniform_align_);
        if (ring_used_ + need > ring_size_) ring_alloc(need, 16, nullptr), ring_used_ = 0;
    }
    // The vertices the draw brings (attributes neither in the arena nor
    // constant) get vertex indices of their own, before anything goes into
    // the ring (the last resort starts a new submission).
    uint32_t in_arena = 0;
    for (uint32_t n = 0; n < 16; ++n) in_arena |= uint32_t(c.arena[n] != DrawCmd::kNoArena) << n;
    const uint32_t brought = c.inputs & ~c.constant_inputs & ~in_arena;
    const uint32_t own = brought ? own_vertices(c.vertex_count) : 0;
    begin_pass();

    const VkDeviceSize fs_bytes = nv2a::kFsUniformVec4s * 16;

    // The texture set: the four views and samplers (set 1, texture_set),
    // the same set for the same ones from frame to frame.
    DescriptorKey key{};
    for (uint32_t i = 0; i < kSamplers; ++i) {
        if (!views[i]) continue;
        SamplerPick& p = picked_[i];
        if (!p.sampler || p.anisotropy != anisotropy_ || !(p.wanted == c.samplers[i]))
            p.wanted = c.samplers[i], p.anisotropy = anisotropy_, p.sampler = sampler(c.samplers[i]);
        key.views[i] = views[i], key.samplers[i] = p.sampler;
    }
    const VkDescriptorSet set = last_set_ && key == last_key_ ? last_set_ : texture_set(key);
    last_key_ = key, last_set_ = set;

    // What the draw records: now, or after the draws kept before it.
    DrawRecord r;
    // Each attribute's binding: its plane, offset by how far its index is
    // past the draw's lowest, which is the draw's first vertex (vkCmdDraw's
    // firstVertex, vkCmdDrawIndexed's vertexOffset). A draw whose
    // attributes all start at one index, as nearly all do, binds each at
    // its plane's start, as the draw before did. A constant attribute is
    // one vec4 in the ring, where it is if the last draw's was the same.
    uint32_t lowest = UINT32_MAX;
    for (uint32_t m = c.inputs & ~c.constant_inputs; m; m &= m - 1) {
        const uint32_t n = uint32_t(std::countr_zero(m));
        lowest = std::min(lowest, (brought >> n & 1) ? own : c.arena[n]);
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
        const Plane& to = plane(n);
        const uint32_t at = (brought >> n & 1) ? own : c.arena[n];
        if (brought >> n & 1) std::memcpy(to.mapped + size_t(at) * 16, c.attributes[n], size_t(c.vertex_count) * 16);
        r.buffers[n] = to.buffer, r.offsets[n] = VkDeviceSize(at - lowest) * 16;
    }
    VkDeviceSize index_at = 0;
    if (c.indices) index_at = ring_alloc(VkDeviceSize(c.index_count) * 4, 4, c.indices);
    else if (c.indices_u16) index_at = ring_alloc(VkDeviceSize(c.index_count) * 2, 2, c.indices_u16);
    // The two uniform blocks (set 0), each copied only when it differs from
    // the last draw's where it matters: the vertex block (3 KB) in a vec4
    // its program reads, the combiners' (half a kilobyte) in any byte.
    const uint32_t uniform_offsets[2] = {put_vertex_uniforms(c), put_uniforms(1, c.fs_uniforms, fs_bytes)};
    // FSR 3: last frame's uniforms of a thing that moved on its own (the vec4s its program reads).
    const bool moved = c.vs_uniforms_before && c.vs_program && in_scene() && fsr3_ready_ == 1 && !motion_off_ && c.depth_test &&
                       target_has_depth() && topology_class(c.primitive) == uint8_t(Primitive::Triangles);
    uint32_t before = 0;
    if (moved) {
        before = uint32_t(ring_alloc(VkDeviceSize(nv2a::kVsUniformVec4s) * 16, uniform_align_, nullptr));
        for (const auto& [first, count] : constants_read(c).runs)
            std::memcpy(ring_mapped_ + before + size_t(first) * 16, c.vs_uniforms_before + size_t(first) * 4, size_t(count) * 16);
    }
    // (A ring flush above may have ended the pass: make sure it's open.)
    begin_pass();

    r.pipeline = pl, r.build = std::move(pending);
    r.uniform_set = slots_[slot_].uniform_set, r.texture_set = set;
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
