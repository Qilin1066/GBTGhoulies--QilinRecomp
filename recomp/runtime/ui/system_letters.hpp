// Letters the settings menu's own font lacks, from the system's fonts: that
// font has Latin's only, and a sound device, a screen or a folder named in
// Russian, Greek or Japanese was a row of "?", each like the next.
//
// A font is read as a name first needs it (most never do) and stays, behind
// the menu's own: everything that one can write looks as before.
//
// Runtime code: no std::format.
#pragma once

#include <cstddef>
#include <string_view>

struct ImFont;

namespace qilin::ui {

class SystemLetters {
public:
    // Before ImGui's frame: `font` can write `name` from here on, if one of the system's fonts can.
    void need(ImFont* font, std::string_view name);

private:
    size_t next_ = 0;  // of the system's fonts, the first not tried yet
};

}  // namespace qilin::ui
