#include "button_pictures.hpp"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <initializer_list>
#include <string_view>

#include "imgui.h"

namespace qilin::ui {
namespace {

using namespace platform;

// Arrows, which the font hasn't: letters that no key has.
constexpr const char* kArrows[] = {"\x01", "\x02", "\x03", "\x04"};  // up, down, left, right
// ... and the signs that keyboards have on the keys whose names are too long
// for the scary scenes' row, where the next picture covers a third of each.
enum KeySign : char { kSpaceSign = 5, kEnterSign, kShiftSign, kBackspaceSign, kTabSign, kCapsSign, kSigns };
bool is_sign(const std::string& words) { return words.size() == 1 && words[0] >= kSpaceSign && words[0] < kSigns; }

// A key's name short enough for a small picture: the sign on it for "Left
// Shift", "8" for the number pad's, an arrow for an arrow key.
std::string short_key(const std::string& scancode_name, Lang lang) {
    const SDL_Scancode code = SDL_GetScancodeFromName(scancode_name.c_str());
    switch (code) {
        case SDL_SCANCODE_UP: return kArrows[0];
        case SDL_SCANCODE_DOWN: return kArrows[1];
        case SDL_SCANCODE_LEFT: return kArrows[2];
        case SDL_SCANCODE_RIGHT: return kArrows[3];
        case SDL_SCANCODE_SPACE: return {kSpaceSign};
        case SDL_SCANCODE_RETURN: case SDL_SCANCODE_KP_ENTER: return {kEnterSign};
        case SDL_SCANCODE_LSHIFT: case SDL_SCANCODE_RSHIFT: return {kShiftSign};
        case SDL_SCANCODE_BACKSPACE: return {kBackspaceSign};
        case SDL_SCANCODE_TAB: return {kTabSign};
        case SDL_SCANCODE_CAPSLOCK: return {kCapsSign};
        case SDL_SCANCODE_LALT: return "Alt";
        case SDL_SCANCODE_RALT: return lang == Lang::English ? "Alt" : "Alt Gr";
        case SDL_SCANCODE_LCTRL: case SDL_SCANCODE_RCTRL: return lang == Lang::German ? "Strg" : "Ctrl";
        case SDL_SCANCODE_ESCAPE: return "Esc";
        default: break;
    }
    // (The layout's own name, as in the menu; one the font can't write is the US keyboard's.)
    const char* own = code == SDL_SCANCODE_UNKNOWN ? nullptr : SDL_GetKeyName(SDL_GetKeyFromScancode(code, SDL_KMOD_NONE, false));
    std::string name = own && *own ? own : scancode_name;
    for (const char* p = name.c_str(); *p;)
        if (SDL_StepUTF8(&p, nullptr) > 0xFF) {
            name = scancode_name;
            break;
        }
    if (constexpr std::string_view kKeypad = "Keypad "; name.starts_with(kKeypad)) name.erase(0, kKeypad.size());
    return key_words(lang, name);
}

ButtonFace key_face(const std::vector<std::string>& keys, Lang lang) {
    ButtonFace f;
    if (keys.empty()) return f;  // (no key: the game's own)
    if (const uint32_t button = mouse_button_from_name(keys.front()); button >= 1 && button <= 3) f.kind = ButtonFace::Mouse, f.words[0] = std::to_string(button);
    else if (button) f.kind = ButtonFace::Key, f.words[0] = button == kWheelUp ? "M+" : button == kWheelDown ? "M-" : "M" + std::to_string(button);
    else f.kind = ButtonFace::Key, f.words[0] = short_key(keys.front(), lang);
    return f;
}

// The controller's input `in`, by what is written on it.
ButtonFace pad_face(Control in, const PadNames& names) {
    ButtonFace f;
    const auto written = [&](ButtonFace::Kind kind, const char* words, uint32_t colour = 0x33333A) { f.kind = kind, f.words[0] = words, f.colour = colour; };
    switch (uint32_t(in)) {
        case kCtlA: case kCtlB: case kCtlX: case kCtlY: {
            const char sign = names.faces[in - kCtlA];
            const uint32_t colour = !names.xbox ? 0x33333A : sign == 'A' ? 0x4C9A2A : sign == 'B' ? 0xB02A2A : sign == 'X' ? 0x3A3FC4 : 0xC98A1E;
            written(ButtonFace::Round, "", colour);
            f.words[0] = sign;
            break;
        }
        case kCtlBlack: written(ButtonFace::Shoulder, names.shoulders[0]); break;
        case kCtlWhite: written(ButtonFace::Shoulder, names.shoulders[1]); break;
        case kCtlLeftTrigger: written(ButtonFace::Shoulder, names.shoulders[2]); break;
        case kCtlRightTrigger: written(ButtonFace::Shoulder, names.shoulders[3]); break;
        case kCtlStart: written(ButtonFace::Shoulder, "Start"); break;
        case kCtlBack: written(ButtonFace::Shoulder, "Back"); break;
        case kCtlUp: case kCtlDown: case kCtlLeft: case kCtlRight: written(ButtonFace::Round, kArrows[in - kCtlUp]); break;
        case kCtlLeftThumb: written(ButtonFace::Round, names.sticks[0]); break;
        case kCtlRightThumb: written(ButtonFace::Round, names.sticks[1]); break;
        default: break;  // (a stick's direction, or none: the game's own)
    }
    return f;
}

// The menu's own font at one size, drawn once into memory (Latin 1): neither
// an ImGui context nor a graphics card is needed for it.
class Letters {
public:
    static constexpr float kSize = 64;
    struct Glyph {
        float x0 = 0, y0 = 0, x1 = 0, y1 = 0, advance = 0;
        int width = 0, height = 0;
        std::vector<uint8_t> inked;
        // How much of the place (u, v), 0-1 each, is ink, between its four texels.
        float ink(float u, float v) const {
            const float x = u * float(width) - 0.5f, y = v * float(height) - 0.5f, left = std::floor(x), top = std::floor(y);
            const auto at = [&](int px, int py) {
                return px < 0 || py < 0 || px >= width || py >= height ? 0.0f : float(inked[size_t(py) * size_t(width) + size_t(px)]) / 255.0f;
            };
            const float a = x - left, b = y - top;
            const int ix = int(left), iy = int(top);
            return (at(ix, iy) * (1 - a) + at(ix + 1, iy) * a) * (1 - b) + (at(ix, iy + 1) * (1 - a) + at(ix + 1, iy + 1) * a) * b;
        }
    };
    Letters() {
        ImFontAtlas atlas;
        atlas.RendererHasTextures = true;  // (each letter drawn as it is asked for)
        ImFont* font = atlas.AddFontDefaultVector();
        ImFontBaked* baked = font ? font->GetFontBaked(kSize) : nullptr;
        for (uint32_t c = 0x20; baked && c < glyphs_.size(); ++c) {
            const ImFontGlyph* g = baked->FindGlyph(ImWchar(c));
            const ImTextureData* t = atlas.TexData;  // (another one once the first is full)
            if (!g || !t || !t->Pixels) continue;
            Glyph& to = glyphs_[c];
            to.x0 = g->X0, to.y0 = g->Y0, to.x1 = g->X1, to.y1 = g->Y1, to.advance = g->AdvanceX;
            const auto texel = [](float at, int size) { return std::clamp(int(std::lround(at * float(size))), 0, size); };
            const int x0 = texel(g->U0, t->Width), x1 = texel(g->U1, t->Width), y0 = texel(g->V0, t->Height), y1 = texel(g->V1, t->Height);
            if (x1 <= x0 || y1 <= y0) continue;
            to.width = x1 - x0, to.height = y1 - y0;
            for (int y = y0; y < y1; ++y)
                for (int x = x0; x < x1; ++x) to.inked.push_back(t->Pixels[(size_t(y) * size_t(t->Width) + size_t(x) + 1) * size_t(t->BytesPerPixel) - 1]);  // (the last byte: the alpha)
        }
    }
    const Glyph& glyph(uint32_t letter) const { return glyphs_[letter < glyphs_.size() ? letter : '?']; }

private:
    std::array<Glyph, 256> glyphs_;
};
const Letters& letters() {
    static const Letters l;
    return l;
}

// (The words of the game's menus begin right beside a picture, from 50 of its
// 64 units on, the next line's picture is 33 below, and the scary scenes' row
// has one every 24 or so, over the one before: each keeps to the place of the game's own, 13 to 50, its sign a little left.)
// A picture in units of the game's 64, drawn at any size: shapes by their
// distance (below 0: inside), their edges smooth over a pixel.
class Canvas {
public:
    explicit Canvas(uint32_t size) : size_(size), unit_(64.0f / float(size)), rgba_(size_t(size) * size * 4) {}
    template <class Distance>
    void fill(uint32_t rgb, Distance&& distance, float strength = 1) {
        for (uint32_t y = 0; y < size_; ++y)
            for (uint32_t x = 0; x < size_; ++x)
                blend(x, y, rgb, strength * std::clamp(0.5f - distance((float(x) + 0.5f) * unit_, (float(y) + 0.5f) * unit_) / unit_, 0.0f, 1.0f));
    }
    void box(float x0, float y0, float x1, float y1, float r, uint32_t rgb, float strength = 1) {
        fill(rgb, [=](float x, float y) {
            const float dx = std::abs(x - (x0 + x1) / 2) - (x1 - x0) / 2 + r, dy = std::abs(y - (y0 + y1) / 2) - (y1 - y0) / 2 + r;
            return std::hypot(std::max(dx, 0.0f), std::max(dy, 0.0f)) + std::min(std::max(dx, dy), 0.0f) - r;
        }, strength);
    }
    void disc(float cx, float cy, float r, uint32_t rgb) {
        fill(rgb, [=](float x, float y) { return std::hypot(x - cx, y - cy) - r; });
    }
    // A line of the thickness 2 * r between two places.
    void line(float ax, float ay, float bx, float by, float r, uint32_t rgb) {
        fill(rgb, [=](float x, float y) { return to_line(x, y, ax, ay, bx, by) - r; });
    }
    void triangle(const float (&p)[3][2], uint32_t rgb) {
        fill(rgb, [&](float x, float y) {
            bool all = true, none = true;
            float far = 1e9f;
            for (int k = 0; k < 3; ++k) {
                const float *a = p[k], *b = p[(k + 1) % 3];
                const bool left = (b[0] - a[0]) * (y - a[1]) - (b[1] - a[1]) * (x - a[0]) >= 0;
                all = all && left, none = none && !left;
                far = std::min(far, to_line(x, y, a[0], a[1], b[0], b[1]));
            }
            return all || none ? -far : far;
        });
    }
    // Words within a box, as large as they fit up to `most` high, over two
    // lines where they have a space and one line would be smaller.
    void words(const std::string& text, float x0, float y0, float x1, float y1, float most, uint32_t rgb) {
        if (is_sign(text)) return sign(text[0], (x0 + x1) / 2, (y0 + y1) / 2, std::min(x1 - x0, (y1 - y0) * 1.1f) * 0.5f, rgb);
        if (text.size() == 1 && text[0] >= 1 && text[0] <= 4) return arrow(text[0] - 1, (x0 + x1) / 2, (y0 + y1) / 2, std::min({x1 - x0, y1 - y0, most}) * 0.4f, rgb);
        std::vector<std::string> lines{text};
        float size = fits(lines, x1 - x0, y1 - y0, most);
        if (const size_t space = text.find(' '); space != std::string::npos) {
            std::vector<std::string> two{text.substr(0, space), text.substr(space + 1)};
            if (const float other = fits(two, x1 - x0, y1 - y0, most); other > size) lines = std::move(two), size = other;
        }
        float y = (y0 + y1) / 2 - size * float(lines.size()) / 2;
        for (const std::string& l : lines) write(l, (x0 + x1) / 2 - width(l) * size / 2, y, size, rgb), y += size;
    }
    std::vector<uint32_t> take() const {
        std::vector<uint32_t> out(size_t(size_) * size_);
        for (size_t i = 0; i < out.size(); ++i) {
            const float* p = &rgba_[i * 4];
            const auto byte = [](float v) { return uint32_t(std::lround(std::clamp(v, 0.0f, 1.0f) * 255)); };
            out[i] = byte(p[0]) | byte(p[1]) << 8 | byte(p[2]) << 16 | byte(p[3]) << 24;
        }
        return out;
    }

private:
    static float to_line(float x, float y, float ax, float ay, float bx, float by) {
        const float dx = bx - ax, dy = by - ay, t = std::clamp(((x - ax) * dx + (y - ay) * dy) / (dx * dx + dy * dy), 0.0f, 1.0f);
        return std::hypot(x - ax - t * dx, y - ay - t * dy);
    }
    void blend(uint32_t x, uint32_t y, uint32_t rgb, float a) {
        if (a <= 0) return;
        float* p = &rgba_[(size_t(y) * size_ + x) * 4];
        const float whole = a + p[3] * (1 - a);
        for (int k = 0; k < 3; ++k) p[k] = (float(rgb >> (16 - 8 * k) & 255) / 255.0f * a + p[k] * p[3] * (1 - a)) / whole;
        p[3] = whole;
    }
    void arrow(int way, float cx, float cy, float r, uint32_t rgb) {
        const float dx = way == 2 ? -1.0f : way == 3 ? 1.0f : 0.0f, dy = way == 0 ? -1.0f : way == 1 ? 1.0f : 0.0f;
        const float p[3][2] = {{cx + dx * r, cy + dy * r}, {cx - dx * r * 0.7f - dy * r, cy - dy * r * 0.7f - dx * r}, {cx - dx * r * 0.7f + dy * r, cy - dy * r * 0.7f + dx * r}};
        triangle(p, rgb);
    }
    // A key's sign, `r` from its middle to either side.
    void sign(char which, float cx, float cy, float r, uint32_t rgb) {
        const float thick = r * 0.12f;
        const auto path = [&](std::initializer_list<std::array<float, 2>> at) {
            for (auto to = at.begin() + 1; to != at.end(); ++to)
                line(cx + r * to[-1][0], cy + r * to[-1][1], cx + r * to[0][0], cy + r * to[0][1], thick, rgb);
        };
        const auto head = [&](float from, float to, float y) {  // an arrow's, pointing along the line
            const float p[3][2] = {{cx + r * to, cy + r * y}, {cx + r * from, cy + r * (y - 0.42f)}, {cx + r * from, cy + r * (y + 0.42f)}};
            triangle(p, rgb);
        };
        switch (which) {
            case kSpaceSign: path({{-0.88f, -0.1f}, {-0.88f, 0.4f}, {0.88f, 0.4f}, {0.88f, -0.1f}}); break;
            case kEnterSign: path({{0.8f, -0.65f}, {0.8f, 0.25f}, {-0.4f, 0.25f}}), head(-0.35f, -0.95f, 0.25f); break;
            case kShiftSign: path({{0, -0.85f}, {0.85f, 0}, {0.4f, 0}, {0.4f, 0.75f}, {-0.4f, 0.75f}, {-0.4f, 0}, {-0.85f, 0}, {0, -0.85f}}); break;
            case kCapsSign:
                path({{0, -0.88f}, {0.8f, -0.1f}, {0.38f, -0.1f}, {0.38f, 0.35f}, {-0.38f, 0.35f}, {-0.38f, -0.1f}, {-0.8f, -0.1f}, {0, -0.88f}});
                path({{-0.38f, 0.75f}, {0.38f, 0.75f}});
                break;
            case kBackspaceSign:
                path({{-0.92f, 0}, {-0.35f, -0.6f}, {0.88f, -0.6f}, {0.88f, 0.6f}, {-0.35f, 0.6f}, {-0.92f, 0}});
                path({{0, -0.27f}, {0.5f, 0.27f}}), path({{0.5f, -0.27f}, {0, 0.27f}});
                break;
            case kTabSign: path({{-0.9f, 0}, {0.2f, 0}}), head(0.1f, 0.7f, 0), path({{0.86f, -0.5f}, {0.86f, 0.5f}}); break;
            default: break;
        }
    }
    // (In lines a unit high.)
    static float width(const std::string& s) {
        float w = 0;
        for (const char* p = s.c_str(); *p;) w += letters().glyph(SDL_StepUTF8(&p, nullptr)).advance;
        return w / Letters::kSize;
    }
    static float fits(const std::vector<std::string>& lines, float wide, float high, float most) {
        float widest = 0.01f;
        for (const std::string& l : lines) widest = std::max(widest, width(l));
        return std::min({most, high / float(lines.size()), wide / widest});
    }
    void write(const std::string& s, float x, float y, float size, uint32_t rgb) {
        const float scale = size / Letters::kSize;
        for (const char* p = s.c_str(); *p;) {
            const Letters::Glyph& g = letters().glyph(SDL_StepUTF8(&p, nullptr));
            const float x0 = x + g.x0 * scale, y0 = y + g.y0 * scale, x1 = x + g.x1 * scale, y1 = y + g.y1 * scale;
            x += g.advance * scale;
            if (!(x1 > x0 && y1 > y0) || g.inked.empty()) continue;
            constexpr int kTimes = 4;  // (looked at in 4 x 4 places a pixel: the letters are drawn larger than most are shown)
            for (uint32_t py = uint32_t(std::max(y0 / unit_, 0.0f)); py < size_ && float(py) * unit_ < y1; ++py)
                for (uint32_t px = uint32_t(std::max(x0 / unit_, 0.0f)); px < size_ && float(px) * unit_ < x1; ++px) {
                    float ink = 0;
                    for (int k = 0; k < kTimes * kTimes; ++k) {
                        const float at_x = (float(px) + (float(k % kTimes) + 0.5f) / kTimes) * unit_, at_y = (float(py) + (float(k / kTimes) + 0.5f) / kTimes) * unit_;
                        if (at_x < x0 || at_x >= x1 || at_y < y0 || at_y >= y1) continue;
                        ink += g.ink((at_x - x0) / (x1 - x0), (at_y - y0) / (y1 - y0));
                    }
                    blend(px, py, rgb, ink / float(kTimes * kTimes));
                }
        }
    }
    uint32_t size_;
    float unit_;
    std::vector<float> rgba_;  // (the colour of what is clear stays black, as in the game's own)
};

constexpr uint32_t kEdge = 0x141218, kKeySide = 0xA9A59C, kKeyTop = 0xF1EEE6, kInk = 0x1C1A20, kWhite = 0xFFFFFF;

// A key seen from the front: its side below its top. `free`: how much is left
// clear of its name at the right, where the next one of a row covers it.
void key(Canvas& c, float x0, float y0, float x1, float y1, const std::string& words, float most, float free = 0) {
    const float r = std::min(6.0f, (y1 - y0) * 0.22f), side = (y1 - y0) * 0.13f;
    c.box(x0, y0, x1, y1, r, kEdge);
    c.box(x0 + 1.5f, y0 + 1.5f, x1 - 1.5f, y1 - 1.5f, r - 1.5f, kKeySide);
    c.box(x0 + 1.5f, y0 + 1.5f, x1 - 1.5f, y1 - 1.5f - side, r - 1.5f, kKeyTop);
    c.words(words, x0 + 2.5f, y0 + 2.5f, x1 - 2.5f - free, y1 - 2.5f - side, most, kInk);
}
void shoulder(Canvas& c, float y0, float y1, const std::string& words, uint32_t colour) {
    c.box(13, y0, 50, y1, 7, kEdge);
    c.box(14.5f, y0 + 1.5f, 48.5f, y1 - 1.5f, 5.5f, colour);
    c.words(words, 16, y0 + 1.5f, 43, y1 - 1.5f, 24, kWhite);
}

}  // namespace

// (SDL has a type for each since 3.4; the vendor and product numbers are its own list's.)
bool steam_pad(SDL_Gamepad* pad) {
#if SDL_VERSION_ATLEAST(3, 4, 0)
    if (SDL_GetGamepadType(pad) == SDL_GAMEPAD_TYPE_STEAM) return true;
#endif
    const uint32_t product = SDL_GetGamepadProduct(pad);  // (0x11ff is Steam Input's, which has the Xbox's names)
    return SDL_GetGamepadVendor(pad) == 0x28de && (product == 0x1205 || (product >= 0x1302 && product <= 0x1305));
}
bool gamecube_pad(SDL_Gamepad* pad) {
#if SDL_VERSION_ATLEAST(3, 4, 0)
    if (SDL_GetGamepadType(pad) == SDL_GAMEPAD_TYPE_GAMECUBE) return true;
#endif
    return SDL_GetGamepadVendor(pad) == 0x057e && (SDL_GetGamepadProduct(pad) == 0x0337 || SDL_GetGamepadProduct(pad) == 0x2073);
}

PadNames pad_names(SDL_Gamepad* pad) {
    PadNames n;
    if (!pad) return n;
    const SDL_GamepadType type = SDL_GetGamepadType(pad);
    const bool sony = type == SDL_GAMEPAD_TYPE_PS3 || type == SDL_GAMEPAD_TYPE_PS4 || type == SDL_GAMEPAD_TYPE_PS5;
    // (A Joy-Con by itself is held sideways: its shoulder buttons are SL and SR.)
    const bool half = type == SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_LEFT || type == SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT;
    const bool nintendo = half || type == SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO || type == SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_PAIR;
    const bool valve = steam_pad(pad), cube = gamecube_pad(pad);
    n.xbox = !sony && !nintendo && !valve && !cube;
    if (sony || valve) n.shoulders = {"R1", "L1", "L2", "R2"}, n.sticks = {"L3", "R3"};
    else if (half) n.shoulders = {"SR", "SL", "ZL", "ZR"};
    else if (nintendo) n.shoulders = {"R", "L", "ZL", "ZR"};
    else if (cube) n.shoulders = {"Z", "LB", "L", "R"};
    static constexpr SDL_GamepadButton kFaces[] = {SDL_GAMEPAD_BUTTON_SOUTH, SDL_GAMEPAD_BUTTON_EAST, SDL_GAMEPAD_BUTTON_WEST, SDL_GAMEPAD_BUTTON_NORTH};
    for (size_t k = 0; k < 4; ++k) switch (SDL_GetGamepadButtonLabel(pad, kFaces[k])) {
            case SDL_GAMEPAD_BUTTON_LABEL_A: n.faces[k] = 'A'; break;
            case SDL_GAMEPAD_BUTTON_LABEL_B: n.faces[k] = 'B'; break;
            case SDL_GAMEPAD_BUTTON_LABEL_X: n.faces[k] = 'X'; break;
            case SDL_GAMEPAD_BUTTON_LABEL_Y: n.faces[k] = 'Y'; break;
            case SDL_GAMEPAD_BUTTON_LABEL_CROSS: n.faces[k] = PadNames::kCross; break;
            case SDL_GAMEPAD_BUTTON_LABEL_CIRCLE: n.faces[k] = PadNames::kCircle; break;
            case SDL_GAMEPAD_BUTTON_LABEL_SQUARE: n.faces[k] = PadNames::kSquare; break;
            case SDL_GAMEPAD_BUTTON_LABEL_TRIANGLE: n.faces[k] = PadNames::kTriangle; break;
            default: break;
        }
    return n;
}

ButtonFaces button_faces(const Settings& s, const PadMap& pad, PlayedWith with, const PadNames& pads, Lang lang) {
    ButtonFaces faces;
    // The controls on the screen have the Xbox's letters and names: only what the layout exchanges is another's.
    static constexpr PadNames kScreen{.shoulders = {"Black", "White", "L", "R"}};
    const bool touch = with == PlayedWith::Touch;
    const PadNames& names = touch ? kScreen : pads;
    for (size_t k = 0; k < faces.size(); ++k) {
        const Control c = kButtonPictures[k].control;
        ButtonFace& f = faces[k];
        if (with == PlayedWith::Keyboard) {
            if (c == kCtlUp) {
                // (Where the direction pad has no keys, the left stick's do the same in the game's menus.)
                const uint32_t from = s.keys[kCtlUp].empty() ? kCtlLeftStickUp : kCtlUp;
                f.kind = ButtonFace::Keys;
                for (uint32_t d = 0; d < 4; ++d) {
                    if (s.keys[from + d].empty()) {
                        f = {};
                        break;
                    }
                    f.words[d] = short_key(s.keys[from + d].front(), lang);
                }
            } else if (c == kCtlLeftTrigger) {
                const ButtonFace left = key_face(s.keys[kCtlLeftTrigger], lang), right = key_face(s.keys[kCtlRightTrigger], lang);
                if (left.kind == ButtonFace::Original || right.kind == ButtonFace::Original) continue;
                // (A mouse button here: by its letter and number, there is no room for a mouse.)
                f.kind = ButtonFace::Key;
                f.words[0] = left.kind == ButtonFace::Mouse ? "M" + left.words[0] : left.words[0];
                f.words[1] = right.kind == ButtonFace::Mouse ? "M" + right.words[0] : right.words[0];
            } else {
                f = key_face(s.keys[c], lang);
            }
            continue;
        }
        if (c == kCtlUp) continue;  // (a direction pad looks alike everywhere)
        if (c == kCtlLeftTrigger) {
            const ButtonFace left = pad_face(pad[kCtlLeftTrigger], names), right = pad_face(pad[kCtlRightTrigger], names);
            const bool own = names.xbox && pad[kCtlLeftTrigger] == kCtlLeftTrigger && pad[kCtlRightTrigger] == kCtlRightTrigger;
            if (own || left.words[0].empty() || right.words[0].empty()) continue;
            f.kind = ButtonFace::Shoulders, f.colour = 0x33333A, f.words[0] = left.words[0], f.words[1] = right.words[0];
            continue;
        }
        if (pad[c] == c && (touch || (c <= kCtlY && names.faces[c] == "ABXY"[c]))) continue;  // as the game has it
        f = pad_face(pad[c], names);
    }
    return faces;
}

std::vector<uint32_t> draw_button(const ButtonFace& f, uint32_t size) {
    if (f.kind == ButtonFace::Original || !size) return {};
    Canvas c(size);
    switch (f.kind) {
        case ButtonFace::Original: break;
        case ButtonFace::Key:
            if (!f.words[1].empty()) key(c, 6, 14, 56, 31.5f, f.words[0], 15), key(c, 6, 32.5f, 56, 50, f.words[1], 15);  // (the two triggers')
            else if (is_sign(f.words[0])) key(c, 13, 14, 44, 50, f.words[0], 28, 7);  // (narrower: the sign is clear of the next one, and near its own middle)
            else key(c, 13, 14, 50, 50, f.words[0], 28, 11.5f);
            break;
        case ButtonFace::Keys:
            key(c, 18, 14, 34, 31.5f, f.words[0], 14);
            for (int k = 0; k < 3; ++k) key(c, 1.5f + 16.5f * float(k), 32, 17.5f + 16.5f * float(k), 49.5f, f.words[k == 0 ? 2 : k == 1 ? 1 : 3], 14);
            break;
        case ButtonFace::Round: {
            c.disc(32, 32, 18, kEdge);
            c.disc(32, 32, 16.5f, f.colour);
            const char sign = f.words[0].size() == 1 ? f.words[0][0] : ' ';
            if (sign == PadNames::kCross) c.line(22.5f, 25, 36.5f, 39, 1.7f, 0x8CB4FF), c.line(36.5f, 25, 22.5f, 39, 1.7f, 0x8CB4FF);
            else if (sign == PadNames::kCircle) c.disc(29.5f, 32, 9.4f, 0xFF7A70), c.disc(29.5f, 32, 6.3f, f.colour);
            else if (sign == PadNames::kSquare) c.box(21, 23.5f, 38, 40.5f, 1, 0xF09AE0), c.box(24, 26.5f, 35, 37.5f, 0.5f, f.colour);
            else if (sign == PadNames::kTriangle)
                c.line(29.5f, 22.5f, 38, 38, 1.6f, 0x5FE0B0), c.line(38, 38, 21, 38, 1.6f, 0x5FE0B0), c.line(21, 38, 29.5f, 22.5f, 1.6f, 0x5FE0B0);
            else c.words(f.words[0], 17, 17, 42, 47, 29, kWhite);
            break;
        }
        case ButtonFace::Shoulder: shoulder(c, 18, 46, f.words[0], f.colour); break;
        case ButtonFace::Shoulders: shoulder(c, 13, 31.5f, f.words[0], f.colour), shoulder(c, 32.5f, 51, f.words[1], f.colour); break;
        case ButtonFace::Mouse: {
            const int button = f.words[0] == "1" ? 0 : f.words[0] == "3" ? 1 : 2;  // left, right, the wheel (SDL's 2)
            constexpr uint32_t kLit = 0x3F8CFF;
            c.box(22, 13, 48, 51, 12.5f, kEdge);
            c.box(23.5f, 14.5f, 46.5f, 49.5f, 11, kKeyTop);
            const auto half = [&](float from, float to) {  // the upper part of the shape, left or right of its middle
                c.fill(kLit, [=](float x, float y) {
                    const float dx = std::abs(x - 35) - 0.5f, dy = std::abs(y - 32) - 6.5f;
                    const float body = std::hypot(std::max(dx, 0.0f), std::max(dy, 0.0f)) + std::min(std::max(dx, dy), 0.0f) - 11;
                    return std::max({body, from - x, x - to, y - 29});
                });
            };
            if (button == 0) half(0, 35);
            if (button == 1) half(35, 64);
            c.line(35, 15, 35, 29, 0.6f, kEdge), c.line(24, 29, 46, 29, 0.6f, kEdge);
            c.box(32, 17, 38, 27, 3, kEdge);
            c.box(33.2f, 18.2f, 36.8f, 25.8f, 1.8f, button == 2 ? kLit : kKeySide);
            break;
        }
    }
    return c.take();
}

}  // namespace qilin::ui
