#include "touch_controls.hpp"

#include <algorithm>
#include <cfloat>

#include "imgui.h"

namespace qilin::ui {

void TouchControls::draw(ImDrawList* list, uint32_t opacity, const char* menu_word) const {
    // `alpha` as at the usual opacity of 50 percent (TouchControls.java's).
    const auto shade = [&](uint32_t rgb, uint32_t alpha) {
        return IM_COL32((rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255, std::min(255u, alpha * opacity / 50));
    };
    for (size_t i = 0; i < kSpots.size(); ++i) {
        const Spot& s = kSpots[i];
        const Control& c = controls_[i];
        const bool held = c.finger != 0;
        const float r = c.radius, thick = std::max(1.5f, r / 16);
        const ImVec2 middle(c.x, c.y);
        const ImU32 line = shade(s.colour, held ? 0xD0 : 0x80);
        list->AddCircleFilled(middle, r, held ? shade(0xFFFFFF, 0x60) : shade(0, 0x28));
        list->AddCircle(middle, r, line, 0, thick);
        if (s.kind == Stick) {
            list->AddCircle(ImVec2(c.x + c.dx * r * 0.6f, c.y + c.dy * r * 0.6f), r * 0.42f, line, 0, thick);
        } else if (s.kind == Cross) {
            for (int side = 0; side < 4; ++side) {
                const float x = side == 0 ? -1.0f : side == 1 ? 1.0f : 0.0f, y = side == 2 ? -1.0f : side == 3 ? 1.0f : 0.0f;
                const bool pressed = held && ((x != 0 && x == c.dx) || (y != 0 && y == c.dy));
                list->AddCircleFilled(ImVec2(c.x + x * r * 0.62f, c.y + y * r * 0.62f), r * 0.2f, shade(0xFFFFFF, pressed ? 0xD0 : 0x80));
            }
        } else {
            const char* const word = s.kind == Menu ? menu_word : s.label;
            ImFont* const font = ImGui::GetFont();
            float size = r;
            ImVec2 room = font->CalcTextSizeA(size, FLT_MAX, 0, word);
            if (room.x > r * 1.6f) size *= r * 1.6f / room.x, room = font->CalcTextSizeA(size, FLT_MAX, 0, word);
            list->AddText(font, size, ImVec2(c.x - room.x / 2, c.y - room.y / 2), line, word);
        }
    }
}

}  // namespace qilin::ui
