// The Xbox controller's sticks and buttons that a message of the game names
// ("Press the A Button", "use the Left Thumbstick"), in its five languages:
// for the line under it that says which of the player's own is meant.
#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "settings.hpp"

namespace qilin::ui {

struct NamedControl {
    platform::Control control;  // kCtlLeftStickUp, kCtlRightStickUp: the whole stick; kCtlLeftTrigger: both triggers
    std::string words;          // as the message has it
    bool operator==(const NamedControl&) const = default;
};

// In the order the message names them, each once.
inline std::vector<NamedControl> controls_named(std::string_view message) {
    using namespace platform;
    struct Name {
        Control control;
        std::string_view in, words;  // looked for; and what of it is said (empty: all)
    };
    static constexpr Name kNames[] = {
        {kCtlLeftStickUp, "Left Thumbstick", ""}, {kCtlLeftStickUp, "linken Ministick", "linker Ministick"}, {kCtlLeftStickUp, "stick analogique gauche", ""},
        {kCtlLeftStickUp, "stick analógico izquierdo", ""}, {kCtlLeftStickUp, "stick anal. izq.", ""}, {kCtlLeftStickUp, "levetta sinistra", ""},
        {kCtlRightStickUp, "Right Thumbstick", ""}, {kCtlRightStickUp, "rechten Ministick", "rechter Ministick"}, {kCtlRightStickUp, "stick analogique droit", ""},
        {kCtlRightStickUp, "stick analógico derecho", ""}, {kCtlRightStickUp, "stick anal. der.", ""}, {kCtlRightStickUp, "levetta destra", ""},
        {kCtlLeftTrigger, "Left & Right Triggers", ""}, {kCtlLeftTrigger, "gâchettes gauche et droite", ""}, {kCtlLeftTrigger, "grilletto destro e quello sinistro", ""},
        {kCtlA, "A Button", "A"}, {kCtlA, "Drücken Sie A", "A"}, {kCtlA, "touche A", "A"}, {kCtlA, "botón A", "A"}, {kCtlA, "pulsante A", "A"},
        {kCtlB, "B Button", "B"}, {kCtlB, "Drücken von B", "B"}, {kCtlB, "touche B", "B"}, {kCtlB, "botón B", "B"}, {kCtlB, "pulsante B", "B"},
        {kCtlStart, "START", ""}};
    // (A whole word: not the A of "touche Appuyez", nor START in STARTED.)
    const auto letter = [&](size_t at) { return at < message.size() && (uint32_t(uint8_t(message[at]) | 32) - 'a' < 26u || uint8_t(message[at]) >= 0x80); };
    std::vector<std::pair<size_t, NamedControl>> found;
    for (const Name& n : kNames)
        for (size_t at = message.find(n.in); at != std::string_view::npos; at = message.find(n.in, at + 1)) {
            if ((at && letter(at - 1)) || (letter(at + n.in.size()) && n.in.back() != '.')) continue;
            const auto same = std::ranges::find(found, n.control, [](const auto& f) { return f.second.control; });
            if (same == found.end()) found.push_back({at, {n.control, std::string(n.words.empty() ? n.in : n.words)}});
            else if (at < same->first) same->first = at;
            break;
        }
    std::ranges::stable_sort(found, {}, [](const auto& f) { return f.first; });
    std::vector<NamedControl> list;
    for (auto& f : found) list.push_back(std::move(f.second));
    return list;
}

}  // namespace qilin::ui
