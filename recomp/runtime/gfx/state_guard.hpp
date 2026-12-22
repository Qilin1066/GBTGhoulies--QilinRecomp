// What a command buffer really holds of the state the draws set, for
// checking and tracing (docs/graphics.md, "The recorded state").
//
// The renderer sets only what changed since the draw before
// (VulkanRenderer::record_draw), so a mistake there leaves a draw with state
// this command buffer never set, or another draw's. Nothing says so: most
// drivers go on with whatever the GPU's registers held, which is right until
// something else ran in between (the projected shadows flickered so for
// many versions, their depth bias set in the last command buffer only).
//
// While it's in place, volk's pointers to the commands below go through this
// file, which keeps what each command buffer was told, whoever told it. The
// renderer then compares that with what a draw needs. One thread records.
#pragma once

#include <array>
#include <cstdint>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

#include "volk.h"

namespace qilin::gfx::state_guard {

// The dynamic state of the game's pipelines (make_pipeline).
struct DynamicState {
    VkViewport viewport{};
    VkRect2D scissor{};
    VkCullModeFlags cull = 0;
    VkFrontFace front = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    VkBool32 depth_test = 0, depth_write = 0, stencil_test = 0, bias_on = 0;
    VkCompareOp depth_compare = VK_COMPARE_OP_NEVER, stencil_compare = VK_COMPARE_OP_NEVER;
    VkStencilOp stencil_fail = VK_STENCIL_OP_KEEP, stencil_pass = VK_STENCIL_OP_KEEP, stencil_depth_fail = VK_STENCIL_OP_KEEP;
    uint32_t stencil_read = 0, stencil_write = 0, stencil_ref = 0;
    std::array<float, 4> blend{};
    float bias = 0, clamp = 0, slope = 0, line = 0;
    VkPrimitiveTopology topology = VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
};

class CommandState {
public:
    enum Piece : uint32_t {
        kViewport, kScissor, kCull, kFront, kDepthTest, kDepthWrite, kDepthCompare, kStencilTest, kStencilOps, kStencilRead,
        kStencilWrite, kStencilRef, kBlend, kBiasOn, kBias, kLine, kTopology, kPieces
    };

    // The command buffer begun: nothing set in it.
    void begin() { *this = CommandState(), begun_ = true; }
    // A piece about to be set (in the DynamicState given).
    DynamicState& set(Piece p) {
        set_at_[p] = ++step_;
        return held_;
    }
    // A graphics pipeline bound: one with that state fixed in it (every
    // pipeline but the game's own) leaves the dynamic state undefined.
    void bind(VkPipeline pipeline) { bound_.push_back({pipeline, ++step_}); }

    // A draw about to be made, or just made, with `pipeline`, one of the
    // game's: which pieces of `want` the command buffer doesn't hold, in
    // words; empty when it holds them all (or wasn't seen from its start).
    std::string draw(VkPipeline pipeline, const DynamicState& want) {
        ++draws_;
        for (const Bind& b : bound_)
            if (b.pipeline != pipeline) lost_ = b.at;
        const bool bound = !bound_.empty() ? bound_.back().pipeline == pipeline : pipeline == pipeline_;
        bound_.clear();
        std::string wrong;
        if (!begun_) return wrong;
        auto say = [&](const char* name, const char* how) { wrong += std::string(wrong.empty() ? "" : ", ") + name + " " + how; };
        if (!bound) say("pipeline", "not bound");
        pipeline_ = pipeline;
        auto piece = [&](Piece p, const char* name, bool same) {
            if (!set_at_[p]) say(name, "never set in this command buffer");
            else if (set_at_[p] < lost_) say(name, "not set since another pass's pipeline");
            else if (!same) say(name, "another draw's");
        };
        auto same = [](const auto& a, const auto& b) { return std::memcmp(&a, &b, sizeof a) == 0; };
        const DynamicState &h = held_, &w = want;
        piece(kViewport, "viewport", same(h.viewport, w.viewport));
        piece(kScissor, "scissor", same(h.scissor, w.scissor));
        piece(kCull, "cull mode", h.cull == w.cull);
        piece(kFront, "front face", h.front == w.front);
        piece(kDepthTest, "depth test", h.depth_test == w.depth_test);
        piece(kDepthWrite, "depth write", h.depth_write == w.depth_write);
        piece(kDepthCompare, "depth compare", h.depth_compare == w.depth_compare);
        piece(kStencilTest, "stencil test", h.stencil_test == w.stencil_test);
        if (w.stencil_test) {
            piece(kStencilOps, "stencil operations", h.stencil_fail == w.stencil_fail && h.stencil_pass == w.stencil_pass &&
                                                         h.stencil_depth_fail == w.stencil_depth_fail && h.stencil_compare == w.stencil_compare);
            piece(kStencilRead, "stencil read mask", h.stencil_read == w.stencil_read);
            piece(kStencilWrite, "stencil write mask", h.stencil_write == w.stencil_write);
            piece(kStencilRef, "stencil reference", h.stencil_ref == w.stencil_ref);
        }
        piece(kBlend, "blend constants", same(h.blend, w.blend));
        piece(kBiasOn, "depth bias switch", h.bias_on == w.bias_on);
        if (w.bias_on) piece(kBias, "depth bias", same(h.bias, w.bias) && same(h.slope, w.slope) && same(h.clamp, w.clamp));
        piece(kLine, "line width", same(h.line, w.line));
        piece(kTopology, "topology", h.topology == w.topology);
        return wrong;
    }

    bool begun() const { return begun_; }
    // Whether the command buffer holds a piece a draw can use now.
    bool holds(Piece p) const { return set_at_[p] && set_at_[p] >= lost_; }
    const DynamicState& held() const { return held_; }
    uint32_t draws() const { return draws_; }  // checked so far in this command buffer

private:
    struct Bind {
        VkPipeline pipeline;
        uint64_t at;
    };
    DynamicState held_;
    std::array<uint64_t, kPieces> set_at_{};  // the step each was last set at; 0: not in this command buffer
    uint64_t step_ = 0, lost_ = 0;            // set before lost_: undefined since
    std::vector<Bind> bound_;                 // since the last draw
    VkPipeline pipeline_ = VK_NULL_HANDLE;    // the last draw's
    uint32_t draws_ = 0;
    bool begun_ = false;
};

inline CommandState& state_of(VkCommandBuffer cmd) {
    static std::unordered_map<VkCommandBuffer, CommandState> all;
    return all[cmd];
}

// ---- volk's pointers, through here

struct Real {
    PFN_vkBeginCommandBuffer begin = nullptr;
    PFN_vkCmdBindPipeline bind_pipeline = nullptr;
    PFN_vkCmdSetViewport viewport = nullptr;
    PFN_vkCmdSetScissor scissor = nullptr;
    PFN_vkCmdSetCullMode cull = nullptr;
    PFN_vkCmdSetFrontFace front = nullptr;
    PFN_vkCmdSetDepthTestEnable depth_test = nullptr;
    PFN_vkCmdSetDepthWriteEnable depth_write = nullptr;
    PFN_vkCmdSetDepthCompareOp depth_compare = nullptr;
    PFN_vkCmdSetStencilTestEnable stencil_test = nullptr;
    PFN_vkCmdSetStencilOp stencil_ops = nullptr;
    PFN_vkCmdSetStencilCompareMask stencil_read = nullptr;
    PFN_vkCmdSetStencilWriteMask stencil_write = nullptr;
    PFN_vkCmdSetStencilReference stencil_ref = nullptr;
    PFN_vkCmdSetBlendConstants blend = nullptr;
    PFN_vkCmdSetDepthBiasEnable bias_on = nullptr;
    PFN_vkCmdSetDepthBias bias = nullptr;
    PFN_vkCmdSetLineWidth line = nullptr;
    PFN_vkCmdSetPrimitiveTopology topology = nullptr;
};
inline Real& real() {
    static Real r;
    return r;
}

using S = CommandState;
inline VKAPI_ATTR VkResult VKAPI_CALL on_begin(VkCommandBuffer c, const VkCommandBufferBeginInfo* info) {
    state_of(c).begin();
    return real().begin(c, info);
}
inline VKAPI_ATTR void VKAPI_CALL on_bind_pipeline(VkCommandBuffer c, VkPipelineBindPoint point, VkPipeline p) {
    if (point == VK_PIPELINE_BIND_POINT_GRAPHICS) state_of(c).bind(p);
    real().bind_pipeline(c, point, p);
}
inline VKAPI_ATTR void VKAPI_CALL on_viewport(VkCommandBuffer c, uint32_t first, uint32_t count, const VkViewport* v) {
    if (first == 0 && count) state_of(c).set(S::kViewport).viewport = v[0];
    real().viewport(c, first, count, v);
}
inline VKAPI_ATTR void VKAPI_CALL on_scissor(VkCommandBuffer c, uint32_t first, uint32_t count, const VkRect2D* r) {
    if (first == 0 && count) state_of(c).set(S::kScissor).scissor = r[0];
    real().scissor(c, first, count, r);
}
inline VKAPI_ATTR void VKAPI_CALL on_cull(VkCommandBuffer c, VkCullModeFlags v) {
    state_of(c).set(S::kCull).cull = v;
    real().cull(c, v);
}
inline VKAPI_ATTR void VKAPI_CALL on_front(VkCommandBuffer c, VkFrontFace v) {
    state_of(c).set(S::kFront).front = v;
    real().front(c, v);
}
inline VKAPI_ATTR void VKAPI_CALL on_depth_test(VkCommandBuffer c, VkBool32 v) {
    state_of(c).set(S::kDepthTest).depth_test = v;
    real().depth_test(c, v);
}
inline VKAPI_ATTR void VKAPI_CALL on_depth_write(VkCommandBuffer c, VkBool32 v) {
    state_of(c).set(S::kDepthWrite).depth_write = v;
    real().depth_write(c, v);
}
inline VKAPI_ATTR void VKAPI_CALL on_depth_compare(VkCommandBuffer c, VkCompareOp v) {
    state_of(c).set(S::kDepthCompare).depth_compare = v;
    real().depth_compare(c, v);
}
inline VKAPI_ATTR void VKAPI_CALL on_stencil_test(VkCommandBuffer c, VkBool32 v) {
    state_of(c).set(S::kStencilTest).stencil_test = v;
    real().stencil_test(c, v);
}
// (The renderer always gives both faces the same.)
inline VKAPI_ATTR void VKAPI_CALL on_stencil_ops(VkCommandBuffer c, VkStencilFaceFlags faces, VkStencilOp fail, VkStencilOp pass,
                                                 VkStencilOp depth_fail, VkCompareOp compare) {
    DynamicState& s = state_of(c).set(S::kStencilOps);
    s.stencil_fail = fail, s.stencil_pass = pass, s.stencil_depth_fail = depth_fail, s.stencil_compare = compare;
    real().stencil_ops(c, faces, fail, pass, depth_fail, compare);
}
inline VKAPI_ATTR void VKAPI_CALL on_stencil_read(VkCommandBuffer c, VkStencilFaceFlags faces, uint32_t v) {
    state_of(c).set(S::kStencilRead).stencil_read = v;
    real().stencil_read(c, faces, v);
}
inline VKAPI_ATTR void VKAPI_CALL on_stencil_write(VkCommandBuffer c, VkStencilFaceFlags faces, uint32_t v) {
    state_of(c).set(S::kStencilWrite).stencil_write = v;
    real().stencil_write(c, faces, v);
}
inline VKAPI_ATTR void VKAPI_CALL on_stencil_ref(VkCommandBuffer c, VkStencilFaceFlags faces, uint32_t v) {
    state_of(c).set(S::kStencilRef).stencil_ref = v;
    real().stencil_ref(c, faces, v);
}
inline VKAPI_ATTR void VKAPI_CALL on_blend(VkCommandBuffer c, const float v[4]) {
    std::memcpy(state_of(c).set(S::kBlend).blend.data(), v, 4 * sizeof(float));
    real().blend(c, v);
}
inline VKAPI_ATTR void VKAPI_CALL on_bias_on(VkCommandBuffer c, VkBool32 v) {
    state_of(c).set(S::kBiasOn).bias_on = v;
    real().bias_on(c, v);
}
inline VKAPI_ATTR void VKAPI_CALL on_bias(VkCommandBuffer c, float bias, float clamp, float slope) {
    DynamicState& s = state_of(c).set(S::kBias);
    s.bias = bias, s.clamp = clamp, s.slope = slope;
    real().bias(c, bias, clamp, slope);
}
inline VKAPI_ATTR void VKAPI_CALL on_line(VkCommandBuffer c, float v) {
    state_of(c).set(S::kLine).line = v;
    real().line(c, v);
}
inline VKAPI_ATTR void VKAPI_CALL on_topology(VkCommandBuffer c, VkPrimitiveTopology v) {
    state_of(c).set(S::kTopology).topology = v;
    real().topology(c, v);
}

// Calls each(volk's pointer, the place its own value is kept, the one here) for every command.
template <class F>
void for_commands(F&& each) {
    Real& r = real();
    each(vkBeginCommandBuffer, r.begin, on_begin);
    each(vkCmdBindPipeline, r.bind_pipeline, on_bind_pipeline);
    each(vkCmdSetViewport, r.viewport, on_viewport);
    each(vkCmdSetScissor, r.scissor, on_scissor);
    each(vkCmdSetCullMode, r.cull, on_cull);
    each(vkCmdSetFrontFace, r.front, on_front);
    each(vkCmdSetDepthTestEnable, r.depth_test, on_depth_test);
    each(vkCmdSetDepthWriteEnable, r.depth_write, on_depth_write);
    each(vkCmdSetDepthCompareOp, r.depth_compare, on_depth_compare);
    each(vkCmdSetStencilTestEnable, r.stencil_test, on_stencil_test);
    each(vkCmdSetStencilOp, r.stencil_ops, on_stencil_ops);
    each(vkCmdSetStencilCompareMask, r.stencil_read, on_stencil_read);
    each(vkCmdSetStencilWriteMask, r.stencil_write, on_stencil_write);
    each(vkCmdSetStencilReference, r.stencil_ref, on_stencil_ref);
    each(vkCmdSetBlendConstants, r.blend, on_blend);
    each(vkCmdSetDepthBiasEnable, r.bias_on, on_bias_on);
    each(vkCmdSetDepthBias, r.bias, on_bias);
    each(vkCmdSetLineWidth, r.line, on_line);
    each(vkCmdSetPrimitiveTopology, r.topology, on_topology);
}
// Put in volk's pointers' place (after volkLoadDevice, which sets them), and
// taken out again. Command buffers begun before aren't checked.
inline void install() {
    for_commands([](auto& volk, auto& kept, auto mine) {
        if (volk && volk != mine) kept = volk, volk = mine;
    });
}
inline void remove() {
    for_commands([](auto& volk, auto& kept, auto mine) {
        if (volk == mine) volk = kept;
    });
}

}  // namespace qilin::gfx::state_guard
