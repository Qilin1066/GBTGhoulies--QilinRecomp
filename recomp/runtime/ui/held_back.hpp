// What holds the frame rate back, for the frame rate counter (F3): said in
// words, so a player knows whether a lower resolution would help. Judged on a
// second at a time.
#pragma once

#include <cstdint>

namespace qilin::ui {

enum class HeldBack : uint8_t { Nothing, Card, Processor };

struct FramesSeen {
    uint32_t frames = 0;
    double ms = 0;       // how long they took together
    double card_ms = 0;  // of it: waiting for the graphics card to finish a frame, or to give a picture back
    double idle_ms = 0;  // of it: the game waiting for its frame's time
};

// `target`: the frames a second asked for, 0 for as many as there can be. One
// frame in twenty missed is nothing yet; and a rate the game itself keeps
// lower (neither waited for) isn't put on the computer.
constexpr HeldBack held_back(const FramesSeen& s, double target) {
    if (s.frames < 2 || s.ms <= 0) return HeldBack::Nothing;
    if (target > 0 && double(s.frames) * 1000.0 >= 0.95 * target * s.ms) return HeldBack::Nothing;
    if (s.card_ms >= 0.15 * s.ms) return HeldBack::Card;
    return s.idle_ms <= 0.15 * s.ms ? HeldBack::Processor : HeldBack::Nothing;
}

constexpr const char* held_back_text(HeldBack h) {
    return h == HeldBack::Card        ? "The graphics card is the limit: a lower render resolution helps"
           : h == HeldBack::Processor ? "The processor is the limit: a lower resolution won't help"
                                      : "";
}

// Frame by frame, the answer of the last whole second.
class HeldBackWatch {
public:
    void frame(double ms, double card_ms, double idle_ms, double target) {
        ++now_.frames, now_.ms += ms, now_.card_ms += card_ms, now_.idle_ms += idle_ms;
        if (now_.ms < 1000) return;
        answer_ = held_back(now_, target);
        now_ = {};
    }
    void restart() { now_ = {}, answer_ = HeldBack::Nothing; }
    HeldBack answer() const { return answer_; }

private:
    FramesSeen now_;
    HeldBack answer_ = HeldBack::Nothing;
};

}  // namespace qilin::ui
