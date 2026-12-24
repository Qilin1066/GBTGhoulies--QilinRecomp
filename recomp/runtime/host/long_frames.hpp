// What a long frame waited for, and how many of them the log takes (the
// long-frame log: d3d.cpp's note_long_frame). Plain sums, apart from the game
// and the renderer, so they can be tested.
//
// Runtime code: no std::format.
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

#include "strf.hpp"

namespace qilin::host::long_frames {

// One frame's times, in ms.
struct Frame {
    double total = 0;         // from Swap to Swap
    double game = 0;          // the part of it up to Swap
    double files = 0;         // reading, writing and opening files (in the game's part)
    double pictures = 0;      // read back for --dump-frames, a capture or the search for flashes (in the game's part)
    double pipelines = 0;     // made by the GPU's compiler as draws needed them
    double textures = 0;      // made or written
    double gpu_wait = 0;      // for the GPU to be done with an earlier frame
    double display_wait = 0;  // for the display to give an image back
    double worked = -1;       // the game's thread's own processor time; -1: not known

    // What of the presenting none of these explains: the drawing itself, and
    // the wait for the next frame's time.
    double presenting() const { return std::max(0.0, total - game - pipelines - textures - gpu_wait - display_wait); }
};

enum class Cause { Files, Pictures, Pipelines, Textures, Gpu, Display, Game, Presenting, HeldUp };
inline constexpr size_t kCauses = 9;
inline constexpr const char* kNames[kCauses] = {
    "files", "pictures kept (--dump-frames, a capture)", "pipelines made", "textures", "the GPU", "the display", "the game's own work", "drawing and presenting", "the game's thread not running (other programs, or the system)"};

// Whether the log takes a frame of `total` ms where frames have been taking
// `usual` (0: not known yet): over 25 ms and one and a half times that, a
// picture missed at 60 a second (only from 42 ms on, one of 33 was seen as a
// jerk and never named), or over 10 ms and two and a half times that, one
// missed at a high refresh rate. At the console's 30 it stays over 50 ms.
inline bool is_long(double total, double usual) {
    if (usual <= 0) return total > 50;
    return (total > 25 && total > usual * 1.5) || (total > 10 && total > usual * 2.5);
}

// What frames have been taking: a running average, a long one counted as at
// most four usual ones.
class Usual {
public:
    void add(const Frame& f) {
        const double share = seen_ ? 0.05 : 1.0, most = seen_ ? usual_.total * 4 : f.total;
        const auto mix = [&](double& to, double now) { to += (std::min(now, most) - to) * share; };
        mix(usual_.total, f.total), mix(usual_.game, f.game), mix(usual_.gpu_wait, f.gpu_wait), mix(usual_.display_wait, f.display_wait);
        mix(presenting_, f.presenting());
        seen_ = true;
    }
    const Frame& frame() const { return usual_; }  // (all 0 before the first)
    double presenting() const { return presenting_; }

private:
    Frame usual_;
    double presenting_ = 0;
    bool seen_ = false;
};

// The largest part of what the frame took over a usual one. The waits for
// the GPU and the display are part of every frame, so only what is over the
// usual counts; so for the game's part, less the files read and the pictures
// kept in it, and for
// what is left of the presenting (40 ms of it with 2 ms over textures was put
// down to the textures). A long
// part of the game's in which its thread had the processor less than half
// the time was spent waiting for it (`worked` is known to about 16 ms on
// Windows: said only of 40 ms and more), unless the renderer, which it may
// have waited for, was at something else for most of that: 37 ms of 45 were
// pipelines, and other programs were blamed.
inline Cause cause(const Frame& f, const Usual& usually) {
    const Frame& usual = usually.frame();
    const double own = f.game - f.files - f.pictures, game = own - usual.game;
    const std::array<double, 8> over = {f.files, f.pictures, f.pipelines, f.textures, f.gpu_wait - usual.gpu_wait, f.display_wait - usual.display_wait, game,
                                        f.presenting() - usually.presenting()};
    const auto most = Cause(std::ranges::max_element(over) - over.begin());
    if (most != Cause::Game || f.worked < 0 || own <= 40 || f.worked >= own / 2) return most;
    const auto drawing = std::ranges::max_element(over.begin() + size_t(Cause::Pipelines), over.begin() + size_t(Cause::Game));
    return *drawing * 2 > own - f.worked ? Cause(drawing - over.begin()) : Cause::HeldUp;
}

// How many lines the log takes: 40 a second and 2000 at first, 200 more each
// ten minutes. (2000 for a run, a long session's last hours, the ones a
// player has just seen, left nothing; frames over 50 ms weren't counted at
// all, and a computer too slow for its settings filled the log.)
class Budget {
public:
    // `now`: seconds. False: not logged, counted in left_out.
    bool take(double now) {
        if (now - second_ >= 1) second_ = now, this_second_ = 0;
        if (more_at_ < 0) more_at_ = now + 600;
        for (; now >= more_at_; more_at_ += 600) left_ = std::min(left_ + 200, 2000u);
        if (!left_ || this_second_ >= 40) return ++left_out_, false;
        --left_, ++this_second_;
        return true;
    }
    uint64_t take_left_out() {
        const uint64_t n = left_out_;
        left_out_ = 0;
        return n;
    }

private:
    double second_ = -10, more_at_ = -1;
    uint32_t left_ = 2000, this_second_ = 0;
    uint64_t left_out_ = 0;
};

// The run's long frames by cause, for its last lines.
class Tally {
public:
    void add(Cause c, double total) {
        Sum& s = sums_[size_t(c)];
        ++s.count, s.worst = std::max(s.worst, total);
    }
    std::string text() const {  // "" without any
        uint64_t all = 0;
        std::string by;
        for (size_t k = 0; k < kCauses; ++k) {
            if (!sums_[k].count) continue;
            all += sums_[k].count;
            by += strf("%s%s %llu (the longest %.0f ms)", by.empty() ? "" : ", ", kNames[k], static_cast<unsigned long long>(sums_[k].count), sums_[k].worst);
        }
        return all ? strf("%llu long frames, mostly over: ", static_cast<unsigned long long>(all)) + by : std::string();
    }

private:
    struct Sum {
        uint64_t count = 0;
        double worst = 0;
    };
    std::array<Sum, kCauses> sums_{};
};

}  // namespace qilin::host::long_frames
