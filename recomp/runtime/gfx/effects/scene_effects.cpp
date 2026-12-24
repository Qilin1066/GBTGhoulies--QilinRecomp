// The optional effects on the 3D scene (scene_effects.hpp): full-screen
// passes of effects.glsl, compiled to SPIR-V by tools/gen/effects_spirv.sh.
#include "effects/scene_effects.hpp"

#include <algorithm>
#include <cmath>
#include <span>
#include <stdexcept>
#include <string>

#include "loud.hpp"

#if defined(__GNUC__)
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"  // (as in renderer.cpp)
#endif

namespace qilin::gfx::effects {
namespace {
#include "effects/effects_spirv.inc"

void check(VkResult r, const char* what) {
    if (r != VK_SUCCESS) throw std::runtime_error(std::string("Vulkan: ") + what + " failed (VkResult " + std::to_string(int(r)) + ")");
}

constexpr VkFormat kDepthFormat = VK_FORMAT_R32_SFLOAT, kOpenFormat = VK_FORMAT_R16G16_SFLOAT, kLightFormat = VK_FORMAT_R16G16B16A16_SFLOAT;
// How many of the scene's pixels one of the occlusion's is across: it is
// smooth, and found at 480 lines (to 959) whatever the render resolution.
uint32_t occlusion_step(uint32_t lines) { return std::max(lines / 480, 1u); }
// The glow's largest image's lines, whatever the frame's, so a light glows as far at each render resolution.
constexpr uint32_t kLightLines = 480;
VkExtent2D light_size(const View& v, float shape) {
    const uint32_t h = std::clamp(v.h, 1u, kLightLines);
    return {std::clamp(uint32_t(std::lround(float(h) * shape)), 1u, 4096u), h};
}
}  // namespace

bool SceneEffects::init(VkPhysicalDevice gpu, VkDevice device, VkPipelineCache cache, VkFormat frame, std::string* why) {
    device_ = device, cache_ = cache, frame_ = frame;
    vkGetPhysicalDeviceMemoryProperties(gpu, &memory_);
    const auto can = [&](VkFormat f, VkFormatFeatureFlags want) {
        VkFormatProperties p{};
        vkGetPhysicalDeviceFormatProperties(gpu, f, &p);
        return (p.optimalTilingFeatures & want) == want;
    };
    constexpr VkFormatFeatureFlags draw = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT;
    if (!can(kDepthFormat, draw) || !can(kOpenFormat, draw) ||
        !can(kLightFormat, draw | VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT)) {
        *why = "can't draw into their formats";
        return false;
    }
    VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    check(vkCreateSampler(device_, &si, nullptr, &nearest_), "vkCreateSampler");
    si.magFilter = si.minFilter = VK_FILTER_LINEAR;
    check(vkCreateSampler(device_, &si, nullptr, &linear_), "vkCreateSampler");
    VkDescriptorSetLayoutBinding b[3]{};
    for (uint32_t i = 0; i < 3; ++i)
        b[i].binding = i, b[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, b[i].descriptorCount = 1, b[i].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    VkDescriptorSetLayoutCreateInfo sl{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    sl.bindingCount = 3;
    sl.pBindings = b;
    check(vkCreateDescriptorSetLayout(device_, &sl, nullptr, &set_layout_), "vkCreateDescriptorSetLayout");
    const VkPushConstantRange range{VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(Push)};
    VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pl.setLayoutCount = 1;
    pl.pSetLayouts = &set_layout_;
    pl.pushConstantRangeCount = 1;
    pl.pPushConstantRanges = &range;
    check(vkCreatePipelineLayout(device_, &pl, nullptr, &layout_), "vkCreatePipelineLayout");
    return true;
}

void SceneEffects::destroy() {
    if (!device_) return;
    drop_occlusion_images(), drop_glow_images();
    for (VkPipeline& p : pipelines_)
        if (p) vkDestroyPipeline(device_, p, nullptr), p = VK_NULL_HANDLE;
    if (layout_) vkDestroyPipelineLayout(device_, layout_, nullptr);
    if (set_layout_) vkDestroyDescriptorSetLayout(device_, set_layout_, nullptr);
    if (linear_) vkDestroySampler(device_, linear_, nullptr);
    if (nearest_) vkDestroySampler(device_, nearest_, nullptr);
    layout_ = VK_NULL_HANDLE, set_layout_ = VK_NULL_HANDLE, linear_ = nearest_ = VK_NULL_HANDLE, device_ = VK_NULL_HANDLE;
}

// Into `im`, which is empty: what is made before a step fails is its owner's to drop.
void SceneEffects::make(Image& im, VkFormat format, uint32_t w, uint32_t h) {
    im.format = format, im.width = w, im.height = h;
    VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = format;
    info.extent = {w, h, 1};
    info.mipLevels = info.arrayLayers = 1;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.tiling = VK_IMAGE_TILING_OPTIMAL;
    info.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    check(vkCreateImage(device_, &info, nullptr, &im.image), "vkCreateImage");
    VkMemoryRequirements req{};
    vkGetImageMemoryRequirements(device_, im.image, &req);
    VkMemoryAllocateInfo alloc{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    alloc.allocationSize = req.size;
    alloc.memoryTypeIndex = UINT32_MAX;
    for (uint32_t i = 0; i < memory_.memoryTypeCount; ++i) {
        if (!(req.memoryTypeBits >> i & 1)) continue;
        const bool own = memory_.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
        if (alloc.memoryTypeIndex == UINT32_MAX || own) alloc.memoryTypeIndex = i;
        if (own) break;
    }
    check(vkAllocateMemory(device_, &alloc, nullptr, &im.memory), "vkAllocateMemory");
    check(vkBindImageMemory(device_, im.image, im.memory, 0), "vkBindImageMemory");
    VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    view.image = im.image;
    view.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view.format = format;
    view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    check(vkCreateImageView(device_, &view, nullptr, &im.view), "vkCreateImageView");
}

void SceneEffects::drop(Image& im) {
    if (im.view) vkDestroyImageView(device_, im.view, nullptr);
    if (im.image) vkDestroyImage(device_, im.image, nullptr);
    if (im.memory) vkFreeMemory(device_, im.memory, nullptr);
    im = {};
}

bool SceneEffects::needs_occlusion_images(const Frame& f) const {
    const uint32_t step = occlusion_step(f.height);
    return near_.width != (f.width + step - 1) / step || near_.height != (f.height + step - 1) / step;
}
void SceneEffects::make_occlusion_images(const Frame& f) {
    drop_occlusion_images();
    const uint32_t step = occlusion_step(f.height), w = (f.width + step - 1) / step, h = (f.height + step - 1) / step;
    make(near_, kDepthFormat, w, h);
    for (Image& im : open_) make(im, kOpenFormat, w, h);
}
void SceneEffects::drop_occlusion_images() { drop(near_), drop(open_[0]), drop(open_[1]); }

bool SceneEffects::needs_glow_images(const View& v, float shape) const {
    const VkExtent2D size = light_size(v, shape);
    return light_[0].width != size.width || light_[0].height != size.height;
}
void SceneEffects::make_glow_images(const View& v, float shape) {
    drop_glow_images();
    VkExtent2D size = light_size(v, shape);
    for (levels_ = 0; levels_ < kLevels && (!levels_ || size.height >= kLightLines >> (kLevels - 1)); ++levels_) {
        make(light_[levels_], kLightFormat, size.width, size.height);
        size = {std::max(size.width / 2, 1u), std::max(size.height / 2, 1u)};
    }
}
void SceneEffects::drop_glow_images() {
    for (Image& im : light_) drop(im);
    levels_ = 0;
}

// A pass's pipeline, made at its first use.
VkPipeline SceneEffects::pipeline(Pass p) {
    if (pipelines_[p]) return pipelines_[p];
    struct Kind {
        std::span<const uint32_t> code;
        VkFormat format;
        enum : uint8_t { Over, Times, Add, Screen } blend;
    };
    const Kind kinds[kPasses] = {{kDepth, kDepthFormat, Kind::Over}, {kOcclusion, kOpenFormat, Kind::Over}, {kBlur, kOpenFormat, Kind::Over},
                                 {kShade, frame_, Kind::Times},      {kBright, kLightFormat, Kind::Over},   {kDown, kLightFormat, Kind::Over},
                                 {kUp, kLightFormat, Kind::Add},     {kGlow, frame_, Kind::Screen}};
    const Kind& kind = kinds[p];
    const std::span<const uint32_t> code[2] = {kTriangle, kind.code};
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
    // The frame's alpha is the game's own (it can read it back): left alone.
    att.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT;
    if (kind.format != frame_) att.colorWriteMask |= VK_COLOR_COMPONENT_A_BIT;
    att.blendEnable = kind.blend != Kind::Over;
    att.srcColorBlendFactor = kind.blend == Kind::Times ? VK_BLEND_FACTOR_ZERO : kind.blend == Kind::Screen ? VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR : VK_BLEND_FACTOR_ONE;
    att.dstColorBlendFactor = kind.blend == Kind::Times ? VK_BLEND_FACTOR_SRC_COLOR : VK_BLEND_FACTOR_ONE;
    att.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    cb.attachmentCount = 1;
    cb.pAttachments = &att;
    const VkDynamicState dynamic[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dyn{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dyn.dynamicStateCount = 2;
    dyn.pDynamicStates = dynamic;
    VkPipelineRenderingCreateInfo ri{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    ri.colorAttachmentCount = 1;
    ri.pColorAttachmentFormats = &kind.format;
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
    info.layout = layout_;
    check(vkCreateGraphicsPipelines(device_, cache_, 1, &info, nullptr, &pipelines_[p]), "vkCreateGraphicsPipelines");
    for (VkShaderModule m : modules) vkDestroyShaderModule(device_, m, nullptr);
    return pipelines_[p];
}

// One of the effects' own images to be drawn into, or read: after what was
// last done with it, the frame before this one's included.
void SceneEffects::to(VkCommandBuffer cmd, Image& im, VkImageLayout layout) {
    const auto use = [](VkImageLayout l, VkPipelineStageFlags2& stage, VkAccessFlags2& access) {
        if (l == VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL)
            stage = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, access = VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
        else if (l == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)
            stage = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, access = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
    };
    if (im.layout == layout && layout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) return;
    VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    use(im.layout, b.srcStageMask, b.srcAccessMask);
    use(layout, b.dstStageMask, b.dstAccessMask);
    b.oldLayout = im.layout, b.newLayout = layout;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = im.image;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dep.imageMemoryBarrierCount = 1;
    dep.pImageMemoryBarriers = &b;
    vkCmdPipelineBarrier2(cmd, &dep);
    im.layout = layout;
}

void SceneEffects::run(VkCommandBuffer cmd, VkDescriptorPool pool, Pass p, Image& target, const VkImageView (&from)[3], const Push& push) {
    to(cmd, target, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    run(cmd, pool, p, target.view, {{0, 0}, {target.width, target.height}}, p == Up, from, push);
    to(cmd, target, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
}

// A full-screen triangle over `area` of the target. A texture a pass doesn't
// read is the first again (a set has to be whole).
void SceneEffects::run(VkCommandBuffer cmd, VkDescriptorPool pool, Pass p, VkImageView target, VkRect2D area, bool keep,
                       const VkImageView (&from)[3], const Push& push) {
    const VkPipeline pl = pipeline(p);
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool = pool;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &set_layout_;
    VkDescriptorSet set = VK_NULL_HANDLE;
    check(vkAllocateDescriptorSets(device_, &ai, &set), "vkAllocateDescriptorSets");
    VkDescriptorImageInfo images[3];
    VkWriteDescriptorSet w[3]{};
    const bool depth = (p == Depth || p == Shade);
    for (uint32_t i = 0; i < 3; ++i) {
        const bool frame_depth = depth && (i == 0 || !from[i]);
        images[i] = {p >= Bright ? linear_ : nearest_, from[i] ? from[i] : from[0],
                     frame_depth ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        w[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        w[i].dstSet = set;
        w[i].dstBinding = i;
        w[i].descriptorCount = 1;
        w[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        w[i].pImageInfo = &images[i];
    }
    vkUpdateDescriptorSets(device_, 3, w, 0, nullptr);
    VkRenderingAttachmentInfo color{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    color.imageView = target;
    color.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    if (keep) color.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    else load_nothing(color);
    color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    VkRenderingInfo info{VK_STRUCTURE_TYPE_RENDERING_INFO};
    info.renderArea = area;
    info.layerCount = 1;
    info.colorAttachmentCount = 1;
    info.pColorAttachments = &color;
    vkCmdBeginRendering(cmd, &info);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pl);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 1, &set, 0, nullptr);
    vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof push, &push);
    const VkViewport vp{float(area.offset.x), float(area.offset.y), float(area.extent.width), float(area.extent.height), 0, 1};
    vkCmdSetViewport(cmd, 0, 1, &vp);
    vkCmdSetScissor(cmd, 0, 1, &area);
    vkCmdDraw(cmd, 3, 1, 0, 0);
    vkCmdEndRendering(cmd);
}

namespace {
VkRect2D area_of(const View& v) { return {{v.x, v.y}, {v.w, v.h}}; }
}  // namespace

void SceneEffects::occlusion(VkCommandBuffer cmd, VkDescriptorPool pool, const Frame& f, VkImageView depth, const View& v, float strength,
                             float reach) {
    const uint32_t step = occlusion_step(f.height);
    Push push{{float(v.x), float(v.y), float(v.w), float(v.h)}, {v.across, v.down, v.middle_x, v.middle_y}, {v.a, v.b, float(step), 0}, {}};
    run(cmd, pool, Depth, near_, {depth}, push);
    push.own[0] = reach;
    push.own[1] = float(v.h) / float(step) * 0.18f;  // no farther than this over the picture, however near the thing
    run(cmd, pool, Occlusion, open_[0], {near_.view}, push);
    push.own[0] = 1, push.own[1] = 0;
    run(cmd, pool, Blur, open_[1], {open_[0].view}, push);
    push.own[0] = 0, push.own[1] = 1;
    run(cmd, pool, Blur, open_[0], {open_[1].view}, push);
    push.own[0] = std::min(strength, 1.0f), push.own[1] = 1.3f;
    run(cmd, pool, Shade, f.view, area_of(v), true, {depth, open_[0].view}, push);
}

void SceneEffects::glow(VkCommandBuffer cmd, VkDescriptorPool pool, const Frame& f, const View& v, float strength) {
    Push push{{float(v.x), float(v.y), float(v.w), float(v.h)}, {}, {}, {}};
    push.own[0] = float(v.w) / float(light_[0].width), push.own[1] = float(v.h) / float(light_[0].height);
    push.own[2] = 0.65f;  // how bright a thing must be to glow
    run(cmd, pool, Bright, light_[0], {f.view}, push);
    const auto each_of = [&](const Image& im) { push.own[0] = 1.0f / float(im.width), push.own[1] = 1.0f / float(im.height); };
    for (uint32_t i = 1; i < levels_; ++i) {
        each_of(light_[i]);
        run(cmd, pool, Down, light_[i], {light_[i - 1].view}, push);
    }
    for (uint32_t i = levels_ - 1; i-- > 0;) {
        each_of(light_[i]);
        run(cmd, pool, Up, light_[i], {light_[i + 1].view}, push);
    }
    VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    b.srcStageMask = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, b.srcAccessMask = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
    b.dstStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
    b.dstAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
    b.oldLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, b.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = f.image;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dep.imageMemoryBarrierCount = 1;
    dep.pImageMemoryBarriers = &b;
    vkCmdPipelineBarrier2(cmd, &dep);
    push.own[0] = 1.0f / float(v.w), push.own[1] = 1.0f / float(v.h);
    push.own[2] = std::min(strength, 1.0f) * 5.0f;
    run(cmd, pool, Glow, f.view, area_of(v), true, {light_[0].view, light_[levels_ - 1].view}, push);
}

}  // namespace qilin::gfx::effects
