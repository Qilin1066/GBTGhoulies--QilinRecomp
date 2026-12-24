// Start held during a room's cutscene (comfort.fast_cutscenes): when the
// scene is to run fast, and what the game is given of the button. No game
// memory in here; fast_scene.cpp has that.
//
// A press that begins in such a scene is kept from the game until it is known
// what it is. Held for kHold, it is this setting's, and the game never hears
// of it, whatever comes before it is let go. Let go sooner, it is the game's
// own short press, handed on then for a few frames (it opens the pause menu
// where the game lets it). One that began before the scene stays the game's,
// which had it already, until the scene runs fast by it.
#pragma once

#include <chrono>
#include <cstdint>

namespace qilin::host {

class FastHold {
public:
    using Time = std::chrono::steady_clock::time_point;
    static constexpr auto kHold = std::chrono::milliseconds(400);
    static constexpr uint64_t kPassedOn = 3;  // frames a short press is handed on for

    // The game reads the controller: whether it finds Start down. `scene`: a cutscene that may run fast is on.
    bool look(Time now, uint64_t frame, bool held, bool scene) {
        if (held) {
            if (!held_) since_ = now, kept_ = scene, ran_ = false, passed_until_ = 0;
            seen_ = frame, held_at_ = now;
            if (scene && now - since_ >= kHold) ran_ = kept_ = true;
        } else if (held_) {
            // (By when it was last seen down: in a frame of half a second a tap was neither.)
            if (kept_ && !ran_ && held_at_ - since_ < kHold) passed_until_ = frame + kPassedOn;
            kept_ = ran_ = false;
        }
        held_ = held;
        return held ? !kept_ : frame < passed_until_;
    }
    // Whether it is held for this (a controller the game no longer reads holds nothing).
    bool wanted(uint64_t frame) const { return held_ && ran_ && frame - seen_ <= 2; }

private:
    Time since_{}, held_at_{};
    uint64_t seen_ = 0, passed_until_ = 0;
    bool held_ = false;
    bool kept_ = false;  // from the game, until it is let go
    bool ran_ = false;   // held long enough in a scene
};

}  // namespace qilin::host
