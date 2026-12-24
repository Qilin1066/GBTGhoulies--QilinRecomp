// The optional effects on the 3D scene (docs/graphics.md, "Effects on the
// scene"): ambient occlusion and the glow of lights, drawn over the frame
// between the game's own draws. Off by default, and nothing of them is made until one is on.
#pragma once

#include <cstdint>
#include <string>

#include "volk.h"

namespace qilin::gfx::effects {

// The scene in the frame's pixels, and its lens (Renderer::SceneEffects, scaled).
struct View {
    int32_t x = 0, y = 0;
    uint32_t w = 0, h = 0;
    float across = 1, down = 1;       // the pixels a unit covers at depth 1
    float middle_x = 0, middle_y = 0; // where the lens looks
    float a = 1, b = 1;               // the view's depth: b / (depth - a)
};

// The frame both are drawn over: its view (with the format all frames have),
// and the size the scene in it is drawn at (FSR 3's: a part of the frame).
struct Frame {
    VkImage image = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    uint32_t width = 0, height = 0;
};

class SceneEffects {
public:
    // False (with the reason) where the device can't blend half floats.
    bool init(VkPhysicalDevice gpu, VkDevice device, VkPipelineCache cache, VkFormat frame, std::string* why);
    void destroy();

    // What an effect's images are made for. The caller has the device idle
    // when they must be made (again), or dropped; where making them throws, it drops them.
    bool needs_occlusion_images(const Frame& f) const;
    bool needs_glow_images(const View& v, float shape) const;
    void make_occlusion_images(const Frame& f);
    void make_glow_images(const View& v, float shape);
    bool has_occlusion_images() const { return near_.image != VK_NULL_HANDLE; }
    bool has_glow_images() const { return light_[0].image != VK_NULL_HANDLE; }
    void drop_occlusion_images();
    void drop_glow_images();

    // Each records its passes into cmd, outside any pass, with sets from
    // `pool`. The frame is in COLOR_ATTACHMENT_OPTIMAL for occlusion, its
    // depth in DEPTH_STENCIL_READ_ONLY_OPTIMAL; for glow the frame is in
    // SHADER_READ_ONLY_OPTIMAL and is left in COLOR_ATTACHMENT_OPTIMAL.
    // strength 0 to 1; reach in the view's units.
    void occlusion(VkCommandBuffer cmd, VkDescriptorPool pool, const Frame& f, VkImageView depth, const View& v, float strength, float reach);
    void glow(VkCommandBuffer cmd, VkDescriptorPool pool, const Frame& f, const View& v, float strength);

private:
    struct Image {
        VkImage image = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
        VkFormat format = VK_FORMAT_UNDEFINED;
        uint32_t width = 0, height = 0;
        VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
    };
    struct Push {
        float area[4], lens[4], depths[4], own[4];
    };
    enum Pass : uint32_t { Depth, Occlusion, Blur, Shade, Bright, Down, Up, Glow, kPasses };
    void make(Image& im, VkFormat format, uint32_t w, uint32_t h);
    void drop(Image& im);
    VkPipeline pipeline(Pass p);
    void to(VkCommandBuffer cmd, Image& im, VkImageLayout layout);
    void run(VkCommandBuffer cmd, VkDescriptorPool pool, Pass p, Image& target, const VkImageView (&from)[3], const Push& push);
    void run(VkCommandBuffer cmd, VkDescriptorPool pool, Pass p, VkImageView target, VkRect2D area, bool keep, const VkImageView (&from)[3],
             const Push& push);

    static constexpr uint32_t kLevels = 6;
    VkDevice device_ = VK_NULL_HANDLE;
    VkPipelineCache cache_ = VK_NULL_HANDLE;
    VkPhysicalDeviceMemoryProperties memory_{};
    VkFormat frame_ = VK_FORMAT_UNDEFINED;
    VkSampler linear_ = VK_NULL_HANDLE, nearest_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout set_layout_ = VK_NULL_HANDLE;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkPipeline pipelines_[kPasses] = {};
    Image near_, open_[2];     // the depth, and the occlusion with the depth beside it, blurred between its two
    Image light_[kLevels];     // the glow, each half the one before
    uint32_t levels_ = 0;
};

}  // namespace qilin::gfx::effects
