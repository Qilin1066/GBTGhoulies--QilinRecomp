// A render pass's image whose old contents aren't wanted
// (VK_ATTACHMENT_LOAD_OP_DONT_CARE): a desktop card mostly leaves them there,
// so a draw that doesn't cover all of it looks right on one and wrong on a
// tile-based card. QILIN_LOUD_DISCARD=1 fills it instead: colour with
// magenta, depth with 0, in front of everything.
#pragma once

#include <cstdlib>

#include "volk.h"

namespace qilin::gfx {

inline void load_nothing(VkRenderingAttachmentInfo& a, bool depth = false) {
    static const bool loud = [] { const char* e = std::getenv("QILIN_LOUD_DISCARD"); return e && *e == '1'; }();
    a.loadOp = loud ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    if (depth) a.clearValue.depthStencil = {0, 0};
    else a.clearValue.color = VkClearColorValue{{1, 0, 1, 1}};
}

}  // namespace qilin::gfx
