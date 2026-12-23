// The photo mode's camera (play_tools.cpp): moved with a controller round the
// player, by time rather than by the frame, and kept within a ball round them
// and above the floor, and out of what the caller says isn't open (walls). No
// game memory here.
//
// The game's own camera has a place, a turn (a quaternion x, y, z, w that
// takes its right, up and back onto the world's x, y and z; y is up) and a
// focal length in millimetres, or -1 for its lens's own. The turn is kept as how far round, how far up and the lean.
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <numbers>

#include "input.hpp"

namespace qilin {

struct PhotoCamera {
    using Point = std::array<float, 3>;
    using Turn = std::array<float, 4>;
    struct Pose {
        Point at{};
        Turn turn{0, 0, 0, 1};
        float focal = 1;
        bool operator==(const Pose&) const = default;
    };

    static constexpr float kMove = 45, kLook = 1.6f, kZoom = 0.9f;    // units, radians and doublings a second
    static constexpr float kFocalLeast = 0.6f, kFocalMost = 4;        // of the scene's own
    static constexpr float kSteepest = 1.45f;                         // radians up or down
    static constexpr float kOffFloor = 2;                             // units over the floor the player stands on

    // Starts at the game's own camera, `centre` the player (their feet),
    // `lens` the focal length it has where its own is -1.
    void start(const Pose& own, const Point& centre, float lens) {
        own_ = own, centre_ = centre, focal_ = own.focal > 0 ? own.focal : lens;
        float d = 0;
        for (size_t k = 0; k < 3; ++k) d += (own.at[k] - centre[k]) * (own.at[k] - centre[k]);
        reach_ = std::max(std::clamp(std::sqrt(d) * 1.5f, 60.0f, 160.0f), std::sqrt(d) + 1);
        lowest_ = std::min(centre[1] + kOffFloor, own.at[1]);
        start_over();
    }
    // The game has gone on: its camera and the player are here now. One that hasn't been moved goes along.
    void go_on(const Pose& own, const Point& centre) {
        for (size_t k = 0; k < 3; ++k) at_[k] += centre[k] - centre_[k];
        lowest_ += centre[1] - centre_[1];
        own_ = own, centre_ = centre;
        float d = 0;
        for (size_t k = 0; k < 3; ++k) d += (own.at[k] - centre[k]) * (own.at[k] - centre[k]);
        reach_ = std::max(reach_, std::sqrt(d) + 1);
        if (!moved_) start_over();
    }
    // Back to the game's own view.
    void start_over() {
        at_ = own_.at, zoom_ = 1, moved_ = false;
        const auto [x, y, z, w] = own_.turn;
        const Point ahead{-2 * (x * z + w * y), -2 * (y * z - w * x), -(1 - 2 * (x * x + y * y))};
        up_ = std::asin(std::clamp(ahead[1], -1.0f, 1.0f));
        round_ = std::atan2(-ahead[0], -ahead[2]);
        const Turn level = made(round_, up_, 0);
        // What is left of the turn is about the line of sight.
        const float lz = level[3] * z - level[2] * w - level[0] * y + level[1] * x;
        const float lw = level[3] * w + level[0] * x + level[1] * y + level[2] * z;
        lean_ = 2 * std::atan2(lz, lw);
    }
    // `seconds` of what the controller holds. open(place): whether the camera may
    // be there; from a place that isn't (the game's own can stand outside the
    // room) it goes where it likes until it is in.
    void move(const platform::PadState& pad, float seconds) {
        move(pad, seconds, [](const Point&) { return true; });
    }
    template <typename Open>
    void move(const platform::PadState& pad, float seconds, const Open& open) {
        using namespace platform;
        const auto stick = [&](int k) {
            const float v = float(pad.thumbs[k]) / 32767;
            const float past = std::max(std::fabs(v) - 0.15f, 0.0f) / 0.85f;
            return std::copysign(std::min(past, 1.0f) * std::min(past, 1.0f), v);  // (finer near the middle)
        };
        const auto pressed = [&](PadAnalog k) { return float(pad.analog[k] > 0x20 ? pad.analog[k] : 0) / 255; };
        const float side = stick(0), ahead = stick(1), round = stick(2), up = stick(3);
        const float rise = pressed(kPadRightTrigger) - pressed(kPadLeftTrigger), zoom = pressed(kPadBlack) - pressed(kPadWhite);
        if (!(seconds > 0) || (!side && !ahead && !round && !up && !rise && !zoom)) return;
        moved_ = true;
        zoom_ = std::clamp(zoom_ * std::exp2(zoom * kZoom * seconds), kFocalLeast, kFocalMost);
        // (Nearer things go by faster: looking round slows as the picture is zoomed in.)
        const float look = kLook * seconds / std::max(zoom_, 1.0f);
        round_ = std::remainder(round_ - round * look, 2 * std::numbers::pi_v<float>);
        up_ = std::clamp(up_ + up * look, -kSteepest, kSteepest);
        const float far = kMove * seconds, s = std::sin(round_), c = std::cos(round_);
        const Point way{(side * c - ahead * s) * far, rise * far, (-side * s - ahead * c) * far};
        // By steps shorter than a wall is thick, each axis by itself: along a wall it slides.
        const int steps = std::clamp(int(std::ceil(std::max({std::fabs(way[0]), std::fabs(way[1]), std::fabs(way[2])}))), 1, 64);
        for (int step = 0; step < steps; ++step)
            for (size_t k = 0; k < 3; ++k) {
                if (!way[k]) continue;
                const Point before = at_;
                at_[k] += way[k] / float(steps);
                keep_in();
                if (!open(at_) && open(before)) at_ = before;
            }
    }
    // The turn as the game's cameras with angles have it (0x104EB0): up, round, leaning; and the same as a quaternion.
    Point angles() const { return {up_, round_, lean_}; }
    static Turn turn_of(const Point& angles) { return made(angles[1], angles[0], angles[2]); }
    bool moved() const { return moved_; }
    float reach() const { return reach_; }
    // As the game's own camera has it, to the bit, until it is moved.
    Pose pose() const { return moved_ ? Pose{at_, made(round_, up_, lean_), focal_ * zoom_} : own_; }

private:
    // Round the world's y, then up, then leaning about the line of sight.
    static Turn made(float round, float up, float lean) {
        const float sr = std::sin(round / 2), cr = std::cos(round / 2), su = std::sin(up / 2), cu = std::cos(up / 2);
        const float sl = std::sin(lean / 2), cl = std::cos(lean / 2);
        const Turn a{cr * su, sr * cu, -sr * su, cr * cu};
        return {a[0] * cl + a[1] * sl, a[1] * cl - a[0] * sl, a[2] * cl + a[3] * sl, a[3] * cl - a[2] * sl};
    }
    void keep_in() {
        at_[1] = std::max(at_[1], lowest_);
        float d = 0;
        for (size_t k = 0; k < 3; ++k) d += (at_[k] - centre_[k]) * (at_[k] - centre_[k]);
        if (d = std::sqrt(d); d > reach_)
            for (size_t k = 0; k < 3; ++k) at_[k] = centre_[k] + (at_[k] - centre_[k]) * reach_ / d;
        at_[1] = std::max(at_[1], lowest_);
    }

    Pose own_{};
    Point centre_{}, at_{};
    float reach_ = 0, lowest_ = 0, focal_ = 1;
    float round_ = 0, up_ = 0, lean_ = 0, zoom_ = 1;
    bool moved_ = false;
};
}  // namespace qilin
