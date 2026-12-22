// How large the settings menu's text is, from the window: header-only, so
// it's checked without one (settings_tests).
#pragma once

#include <algorithm>
#include <cstdint>

namespace qilin::ui {

// The scale of ImGui's 13-unit font for a window `width` by `height` (in the
// window's units), on a display that shows things `display` times their plain
// size (1 where the system scales the window itself), at the settings'
// menu_text_size.
//
// By the window's height, 1.25 at 720 lines, or its width where that's the
// shorter (a tall window's lines ran off its side); never smaller than the
// system's own text on that display (a small window on a 4K laptop screen,
// a phone); and never so large that fewer than about 70 characters fit
// across, which the pages need, whatever is asked.
inline float menu_scale(float width, float height, float display, uint32_t percent) {
    const float by_window = std::clamp(std::min(height / 720.0f, width / 960.0f), 0.8f, 6.0f) * 1.25f;
    const float wanted = std::max(by_window, std::clamp(display, 1.0f, 4.0f)) * float(percent) / 100.0f;
    return std::clamp(wanted, 0.75f, std::max(width / 490.0f, 0.75f));
}

}  // namespace qilin::ui
