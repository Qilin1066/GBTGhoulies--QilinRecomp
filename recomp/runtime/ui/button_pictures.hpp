// The game's pictures of the Xbox controller's buttons as the player's own
// keys or buttons (the settings' own_buttons): what each shows, and the
// picture drawn for it, in place of the game's texture (host/texture_packs.hpp).
// Nothing of the game's art is here: only its textures' names.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "menu_text.hpp"
#include "settings.hpp"

struct SDL_Gamepad;

namespace qilin::ui {

// What the player used last.
enum class PlayedWith : uint8_t { Keyboard, Controller, Touch };
// That, or what there is where nothing was used yet or the controller is gone:
// `pad`, a controller is connected; `screen`, there are controls on the screen.
constexpr PlayedWith played_with(std::optional<PlayedWith> last, bool pad, bool screen) {
    if (last && (*last != PlayedWith::Controller || pad)) return *last;
    return pad ? PlayedWith::Controller : screen ? PlayedWith::Touch : PlayedWith::Keyboard;
}

// What a controller has written on its buttons: the four faces by place
// (bottom, right, left, top) and the shoulders.
struct PadNames {
    enum Sign : char { kCross = 'x', kCircle = 'o', kSquare = 's', kTriangle = 't' };  // (a letter: itself)
    std::array<char, 4> faces{'A', 'B', 'X', 'Y'};
    std::array<const char*, 4> shoulders{"RB", "LB", "LT", "RT"};  // in the game's order: Black, White, the triggers
    std::array<const char*, 2> sticks{"LS", "RS"};
    bool xbox = true;
};
bool steam_pad(::SDL_Gamepad* pad);     // Valve's own (L1, R4, View): not Steam Input's, which is an Xbox controller
bool gamecube_pad(::SDL_Gamepad* pad);  // Nintendo's GameCube controller (L, R, Z)
PadNames pad_names(SDL_Gamepad* pad);  // null: an Xbox controller's

struct ButtonFace {
    enum Kind : uint8_t {
        Original,  // the game's own picture
        Key, Keys, // one key, or four as an arrow cross (up, down, left, right)
        Round, Shoulder, Shoulders, Mouse  // (words[0] "1", "2" or "3": which of its buttons)
    } kind = Original;
    std::array<std::string, 4> words;
    uint32_t colour = 0;  // 0xRRGGBB, of a round one
    bool operator==(const ButtonFace&) const = default;
};

// The game's eight pictures (all 64x64): their names as textures, and the
// control each is of (kCtlLeftTrigger: both triggers; kCtlUp: the direction pad).
struct ButtonPicture {
    const char* texture;
    platform::Control control;
};
inline constexpr std::array<ButtonPicture, 8> kButtonPictures{{
    {"64x64_56038d746cc6a885.png", platform::kCtlA},
    {"64x64_a81c16606ff8af3e.png", platform::kCtlB},
    {"64x64_20e9d283ff06c8c1.png", platform::kCtlX},
    {"64x64_428ae553a90769c7.png", platform::kCtlY},
    {"64x64_9319da338fad82a3.png", platform::kCtlBlack},
    {"64x64_2beb08416c2399b1.png", platform::kCtlWhite},
    {"64x64_dbe0ef0ee90ce6c6.png", platform::kCtlLeftTrigger},
    {"64x64_28315ba22dbd9918.png", platform::kCtlUp},
}};
using ButtonFaces = std::array<ButtonFace, kButtonPictures.size()>;
ButtonFaces button_faces(const platform::Settings& s, const platform::PadMap& pad, PlayedWith with, const PadNames& names, Lang lang);

// The picture, `size` x `size`, R G B A bytes; in the menu's own font.
// Empty for the game's own.
std::vector<uint32_t> draw_button(const ButtonFace& face, uint32_t size);

}  // namespace qilin::ui
