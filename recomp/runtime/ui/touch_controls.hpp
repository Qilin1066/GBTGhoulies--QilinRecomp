// The Xbox controller's sticks and buttons on the screen of an iPhone or an
// iPad without a controller: where they are, which finger holds which, and
// what the game's controller 1 reads of them (Input::touch). Android's side
// of the app draws its own (TouchControls.java), in the same places on a
// phone. Nothing of SDL's or ImGui's here, for the tests; touch_controls.cpp
// draws them.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

#include "input.hpp"

struct ImDrawList;

namespace qilin::ui {

class TouchControls {
public:
    enum Kind : uint8_t { Stick, Trigger, Button, Cross, Menu };
    struct Spot {
        Kind kind;
        platform::Control code;  // a stick's upward direction, the button or the trigger
        const char* label;
        uint32_t colour;         // 0xRRGGBB
        // In units of which a phone held sideways is 360 high: its radius,
        // and its place from the side it keeps to (-1 left, 1 right, 0 the
        // middle) and from the block's top (below 0: its bottom).
        float radius;
        int side;
        float across, down;
    };
    static constexpr std::array<Spot, 14> kSpots{{
        {Stick, platform::kCtlLeftStickUp, "", 0xFFFFFF, 62, -1, 88, -84},
        {Stick, platform::kCtlRightStickUp, "", 0xFFFFFF, 62, 1, 88, -84},
        {Trigger, platform::kCtlLeftTrigger, "L", 0xFFFFFF, 26, -1, 40, 36},
        {Trigger, platform::kCtlRightTrigger, "R", 0xFFFFFF, 26, 1, 40, 36},
        {Button, platform::kCtlWhite, "White", 0xFFFFFF, 22, -1, 104, 32},
        {Button, platform::kCtlBlack, "Black", 0xFFFFFF, 22, 1, 104, 32},
        {Cross, platform::kCtlUp, "", 0xFFFFFF, 52, -1, 88, -212},
        {Button, platform::kCtlA, "A", 0x7BE07B, 22, 1, 88, -178},
        {Button, platform::kCtlB, "B", 0xFF7A7A, 22, 1, 54, -212},
        {Button, platform::kCtlX, "X", 0x7FB2FF, 22, 1, 122, -212},
        {Button, platform::kCtlY, "Y", 0xFFE066, 22, 1, 88, -246},
        {Button, platform::kCtlBack, "Back", 0xFFFFFF, 20, 0, -50, 24},
        {Button, platform::kCtlStart, "Start", 0xFFFFFF, 20, 0, 0, 24},
        {Menu, platform::kControlCount, "Menu", 0xFFFFFF, 20, 0, 50, 24},
    }};
    struct Control {
        float x = 0, y = 0, radius = 0;
        uint64_t finger = 0;     // 0: none on it
        float dx = 0, dy = 0;    // a stick's place, -1 to 1 (y down); the cross's direction
    };
    const std::array<Control, kSpots.size()>& controls() const { return controls_; }

    // Into the part of the screen the system leaves free, in points (an
    // iPhone's screen is about 390 high, an iPad's 740 to 1030). `size` in
    // percent. An iPad's are only a little larger than a phone's, as thumbs
    // are; and where the screen is higher than they are, the two sides'
    // blocks stand `height` percent of what is left above its bottom: hands
    // hold a tablet by the middle of its sides, not by its corners.
    void place(float left, float top, float width, float height_in, uint32_t size, uint32_t height) {
        constexpr float kWide = 550, kHigh = 328, kLargest = 1.35f;
        const float wide = std::max(width, 1.0f), high = std::max(height_in, 1.0f);
        const float wanted = std::min(high / 360, kLargest) * float(size) / 100;
        const float unit = std::min({wanted, wide / kWide, high / kHigh});
        const float grown = std::min(wanted, unit * float(std::clamp(size, 100u, 125u)) / 100);
        // (On a phone the whole height is theirs.)
        const float block = std::min(high, 360 * unit), above = (high - block) * float(100 - std::min(height, 100u)) / 100;
        for (size_t i = 0; i < kSpots.size(); ++i) {
            const Spot& s = kSpots[i];
            Control& c = controls_[i];
            const float r = std::min(s.radius * grown, std::min(wide, high) / 2);
            const float x = s.side < 0 ? s.across * unit : s.side > 0 ? wide - s.across * unit : wide / 2 + s.across * unit;
            const float y = !s.side ? s.down * unit : above + (s.down < 0 ? block + s.down * unit : s.down * unit);
            c.x = left + std::clamp(x, r, wide - r), c.y = top + std::clamp(y, r, high - r), c.radius = r;
        }
    }

    // A finger put down: true when it is on a control, which it holds until
    // it is lifted. (0 is no finger's number here.) *menu: it was on Menu.
    bool down(uint64_t finger, float x, float y, bool* menu) {
        Control* best = nullptr;
        size_t which = 0;
        float nearest = 1.3f;  // a little beside one still counts, the nearest of two
        for (size_t i = 0; i < controls_.size(); ++i) {
            Control& c = controls_[i];
            if (c.finger || c.radius <= 0) continue;
            if (const float away = std::hypot(x - c.x, y - c.y) / c.radius; away < nearest) nearest = away, best = &c, which = i;
        }
        if (!best) return false;
        best->finger = finger;
        if (kSpots[which].kind == Menu) *menu = true;
        move(finger, x, y);
        return true;
    }
    bool move(uint64_t finger, float x, float y) {
        for (size_t i = 0; i < controls_.size(); ++i) {
            Control& c = controls_[i];
            if (c.finger != finger) continue;
            float dx = (x - c.x) / c.radius, dy = (y - c.y) / c.radius;
            if (kSpots[i].kind == Stick) {
                if (const float away = std::hypot(dx, dy); away > 1) dx /= away, dy /= away;
            } else if (kSpots[i].kind == Cross) {
                const auto way = [](float v) { return std::abs(v) < 0.3f ? 0.0f : v < 0 ? -1.0f : 1.0f; };
                dx = way(dx), dy = way(dy);
            } else {
                dx = dy = 0;
            }
            c.dx = dx, c.dy = dy;
            return true;
        }
        return false;
    }
    bool up(uint64_t finger) {
        for (Control& c : controls_)
            if (c.finger == finger) return c.finger = 0, c.dx = c.dy = 0, true;
        return false;
    }
    bool release_all() {  // true: one was held
        bool held = false;
        for (Control& c : controls_) held |= c.finger != 0, c.finger = 0, c.dx = c.dy = 0;
        return held;
    }

    platform::PadInputs inputs() const {
        platform::PadInputs in{};
        const auto part = [](float v) { return int32_t(std::lround(std::clamp(v, 0.0f, 1.0f) * 32767)); };
        for (size_t i = 0; i < controls_.size(); ++i) {
            const Control& c = controls_[i];
            const Spot& s = kSpots[i];
            if (!c.finger || s.kind == Menu) continue;
            if (s.kind == Stick || s.kind == Cross) {  // (Control has up, down, left, right in this order for each)
                in[s.code] = part(-c.dy), in[s.code + 1] = part(c.dy);
                in[s.code + 2] = part(-c.dx), in[s.code + 3] = part(c.dx);
            } else {
                in[s.code] = 32767;
            }
        }
        return in;
    }

    // `opacity` in percent; `menu_word`: "Menu" in the menu's language.
    void draw(ImDrawList* list, uint32_t opacity, const char* menu_word) const;

private:
    std::array<Control, kSpots.size()> controls_{};
};

}  // namespace qilin::ui
