// From PunchOutWii--QilinRecomp (the same project family); the summary's kLongest is this project's.
// Frame times: the intervals between frames shown, over a rolling window,
// and what players compare (average fps, 1% and 0.1% lows, the worst frame).
//
// A "low" here is the frame rate of the average of the slowest 1% (or 0.1%)
// of frame times in the window: stricter than the 99th percentile, so one
// bad frame in a thousand shows. Header-only, no locks: one thread adds,
// the same thread asks (the main loop).
#pragma once

#include <algorithm>
#include <limits>
#include <cmath>
#include <span>
#include <array>
#include <cstddef>
#include <functional>
#include <vector>

namespace qilin::ui {

class FrameTimes {
public:
    static constexpr size_t kWindow = 1200;  // 20 s at 60 fps
    // ... and no more than this: at 15 fps the window is 80 s, and what a
    // setting gained showed whole only after that.
    static constexpr double kLongest = 25000;  // ms

    struct Summary {
        size_t frames = 0;      // counted here
        double average_ms = 0;  // mean frame time
        double fps = 0;         // 1000 / average_ms
        double low1_fps = 0;    // 1000 / mean of the slowest 1% of frame times
        double low01_fps = 0;   // the same for the slowest 0.1% (at least one frame)
        double worst_ms = 0;    // the slowest frame
    };

    void add(double ms) {
        if (!std::isfinite(ms) || ms <= 0 || ms > std::numeric_limits<float>::max()) return;
        // (min: already in range, but MSVC folds a constant past the guard and warns, C4756)
        const auto sample = static_cast<float>(std::min(ms, double(std::numeric_limits<float>::max())));
        if (sample == 0) return;  // A positive double can underflow the stored float.
        ring_[next_] = sample;
        next_ = (next_ + 1) % kWindow;
        if (count_ < kWindow) ++count_;
    }
    void clear() { count_ = next_ = 0; }
    size_t size() const { return count_; }

    // Fill caller-owned storage with the most recent frame times, oldest first.
    std::span<const float> recent(std::span<float> out) const {
        const size_t n = std::min(out.size(), count_);
        size_t first = (next_ + kWindow - n) % kWindow;
        for (size_t i = 0; i < n; ++i) {
            out[i] = ring_[first];
            first = (first + 1) % kWindow;
        }
        return out.first(n);
    }

    std::vector<float> recent(size_t n) const {
        std::vector<float> out(std::min(n, count_));
        recent(std::span<float>(out));
        return out;
    }

    Summary summary() const {
        Summary s;
        s.frames = count_;
        if (count_ == 0) return s;
        // (Asked every frame the counter shows: only the slowest 1% are put
        // in order, the rest left where nth_element puts them.)
        std::vector<float>& t = scratch_;
        t.clear();
        double sum = 0;
        for (size_t back = 1; back <= count_ && (t.empty() || sum < kLongest); ++back) {
            t.push_back(ring_[(next_ + kWindow - back) % kWindow]);
            sum += t.back();
        }
        const size_t count = t.size();
        s.frames = count;
        s.average_ms = sum / double(count);
        s.fps = s.average_ms > 0 ? 1000.0 / s.average_ms : 0;
        const size_t slowest = std::min(count, std::max<size_t>(1, count * 10 / 1000));
        std::nth_element(t.begin(), t.begin() + (slowest - 1), t.end(), std::greater<float>());
        std::sort(t.begin(), t.begin() + slowest, std::greater<float>());
        s.worst_ms = t[0];
        const auto low = [&](size_t per_thousand) {
            const size_t n = std::max<size_t>(1, count * per_thousand / 1000);
            double w = 0;
            for (size_t i = 0; i < n; ++i) w += t[i];
            w /= double(n);
            return w > 0 ? 1000.0 / w : 0.0;
        };
        s.low1_fps = low(10);
        s.low01_fps = low(1);
        return s;
    }

private:
    std::array<float, kWindow> ring_{};
    mutable std::vector<float> scratch_;  // summary's copy, kept
    size_t next_ = 0, count_ = 0;
};

}  // namespace qilin::ui
