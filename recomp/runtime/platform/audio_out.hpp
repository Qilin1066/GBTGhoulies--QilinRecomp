// Sound output, through SDL3: the mixer's 48 kHz float frames to the
// default playback device (docs/audio.md, "Output").
//
// The mixer runs on the audio clock (the host's steady clock), catching up
// whenever the game reaches DirectSound; what it mixes is queued here. The
// queue starts with a cushion of silence, so the device never runs dry
// between catch-ups, and its length is held there by trimming the
// playback rate a little (at most 0.5%, inaudible), which absorbs the
// drift between the device's clock and the host's.
#pragma once

#include "../audio_band_limit.hpp"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

struct SDL_AudioStream;

namespace qilin::platform {

// Where frames were left out (the device fell behind and its queue is full),
// the wave would go on from another height: the difference is taken back over
// the next 5 ms instead.
class Splice {
public:
    void cut() { cut_ = true; }
    void forget() { cut_ = false, left_ = 0; }
    bool working() const { return cut_ || left_; }
    // In place; `last` is the last frame that went out before these (empty: silence).
    void apply(float* frames, uint32_t count, uint32_t channels, const std::vector<float>& last);

private:
    static constexpr uint32_t kFrames = 240;
    bool cut_ = false;
    uint32_t left_ = 0;
    std::vector<float> off_;  // how far the wave was off, each channel
};

// How much longer than the settings' the cushion is kept, by how often the
// device runs dry: kDryTimes within kDryWindowMs, and it grows by kGrowMs. It
// only ever grew, so a few bad moments in a day (a virus scan, an update)
// left the sound a tenth of a second later until the game was closed: after
// ten minutes of sound without a gap a step is taken back. Where it has to
// grow again after that, twice as long the next time, to kMostCalmMs.
class GrownCushion {
public:
    static constexpr uint32_t kDryTimes = 3, kDryWindowMs = 10000, kGrowMs = 20, kMostGrownMs = 160;
    static constexpr uint64_t kCalmMs = 600'000, kMostCalmMs = 16 * kCalmMs;
    uint32_t ms() const { return steps_ * kGrowMs; }  // more than the settings' `base_ms`
    // The device ran dry at `now` (ms): whether the cushion grows.
    bool dry(uint64_t now, uint32_t base_ms);
    // So much was played since without a gap: whether it gets shorter.
    bool played(uint32_t frames, uint32_t rate);
    void restart() { *this = {}; }

private:
    uint32_t steps_ = 0, lately_ = 0;
    uint64_t since_ = 0, frames_ = 0, calm_ms_ = kCalmMs;
    bool taken_back_ = false;
};

class AudioOut {
public:
    AudioOut();
    AudioOut(const AudioOut&) = delete;
    AudioOut& operator=(const AudioOut&) = delete;
    // Opens a playback device for `channels` channels at `rate`:
    // 2 (stereo), or 0 or 6 for as many as the device has (channels()). False
    // (with a message printed) where there's no sound device; the game then
    // runs silent and retries during mixing.
    // `device` names a playback device (as playback_devices lists them).
    // An empty or unavailable selection uses the system's default. SDL
    // follows changes to that default, and the layout follows the device.
    // An active stream accepts repeated requests only for the same configuration.
    bool start(uint32_t rate, uint32_t channels, const std::string& device = {});
    // Another device or layout (as start's) from now on, for the settings
    // menu: opened at once, the old one playing until it has; retried during
    // mixing if it can't be. Not while a push is under way on another thread.
    void select_device(const std::string& device);
    void select_channels(uint32_t channels);
    // The playback devices' names, for the settings menu.
    static std::vector<std::string> playback_devices();
    ~AudioOut();

    // Interleaved float frames of channels() channels.
    void push(const float* frames, uint32_t count);

    // The device lost, back, changed or slow to open is dealt with here, so
    // before each mix; channels() may be another after it. Opening one never
    // holds the caller up.
    void look_after();
    // Before a mixer catch-up of so many frames: looks after the device, and
    // after a long stall discards stale output and plays only the last
    // cushion of newly mixed frames. Captures are separate.
    void prepare_catch_up(uint64_t frames);
    // The sound stops here for a while (the menu opens): the last frame
    // brought down to silence behind what's queued. Cut off where the wave
    // happened to be, it was a click.
    void settle();
    // How long a cushion is held queued, 20-200 ms: less is a shorter delay,
    // more rides out a busy computer.
    void select_cushion(uint32_t ms);
    // The calling thread ahead of ordinary ones: the mixer's, which misses
    // its turn otherwise when every processor is busy.
    static void raise_thread_priority();
    // Silence up to the cushion, where the queue has run short of it: when
    // the mix starts (DirectSoundCreate, seconds after the device opened)
    // and resumes after a pause, so the first blocks after don't arrive at
    // an empty queue and crackle while the slow trim rebuilds it.
    void prime();

    // The layout to push: 2; 4 (front left, right, back left, right); 6 (front
    // left, right, centre, LFE, back left, right); or 8, 5.1 with the side
    // pair after it.
    uint32_t channels() const { return channels_; }
    // Whether the game is to place its sounds for speakers all round.
    bool surround() const { return asked_channels_ == 6 || channels_ >= 4; }
    // For the settings menu: the device playing (empty: none), its own rate
    // and channels (0: not known), and how it's going.
    struct Status {
        std::string device;
        uint32_t rate = 0, channels = 0, kept_ms = 0;
        uint64_t ran_dry = 0;
    };
    Status status() const;
    // For the sound log: frames queued for the device (-1 if unknown), and
    // the playback-rate trim.
    int queued_frames() const;
    float trim() const { return ratio_; }
    // Frames given to the device's queue so far, and frames dropped because
    // output was unavailable, its queue was full, or a catch-up was stale.
    uint64_t pushed() const { return pushed_; }
    uint64_t dropped() const { return dropped_; }
    // The device before this one still plays what was queued in it.
    bool leaving() const { return leaving_ != nullptr; }
    // Times the device ran out of sound in the middle of it.
    uint64_t ran_dry() const { return dry_; }
    static constexpr uint32_t kNormalCushionMs = 60;  // two of the game's 30 Hz frames, with room

private:
    struct Opening;
    std::unique_ptr<Opening> opening_;  // an attempt under way, or just made
    void ask(bool named_only);          // what to open, by the settings and what failed before
    void ask_aside(bool named_only);    // ... opened on a thread of its own
    void drop_opening();
    bool take_opening();
    bool reopen();
    void note_device();
    void follow_device();
    void close_device();
    void leave_device();
    void let_leaving_go();
    void failed();
    void note_dry(uint64_t now);
    void set_target();  // the cushion in frames, by the settings and what it has grown
    uint64_t retry_at_ = 0;
    // When sound was last pushed, since when the device has taken none, and the frames then queued.
    uint64_t pushed_at_ = 0, still_since_ = 0;
    uint32_t left_ = 0;
    uint64_t next_device_check_ = 0;
    uint32_t selected_device_id_ = 0;
    uint32_t rejected_device_id_ = 0;
    bool audio_initialized_ = false;
    bool fallback_on_retry_ = false;
    bool retrying_quietly_ = false;  // a retry has failed: the next ones aren't logged until one succeeds
    std::string device_;
    ::SDL_AudioStream* stream_ = nullptr;
    ::SDL_AudioStream* leaving_ = nullptr;  // the one before it, playing what it still has (leave_device)
    uint64_t leaving_until_ = 0;
    uint32_t rate_ = 0, channels_ = 0;
    std::string device_name_;
    uint32_t device_rate_ = 0, device_channels_ = 0;
    uint64_t opened_at_ = 0;
    uint32_t stalls_ = 0;  // devices in a row that failed soon after they opened
    uint32_t asked_channels_ = 0;  // 0: the device's own
    uint32_t target_frames_ = 0;  // the cushion held queued
    float ratio_ = 1.0f;
    uint64_t pushed_ = 0, dropped_ = 0;
    uint64_t discard_ = 0;
    uint64_t coming_ = 0;  // frames of this catch-up still to be pushed
    uint32_t cushion_ms_ = kNormalCushionMs;
    bool flowing_ = false;          // frames were pushed since the queue last began with silence: an empty one ran dry
    uint32_t fade_in_ = 0;          // frames still to come in from silence
    std::vector<float> last_;       // the last frame queued
    std::vector<float> faded_;      // push's working copy
    Splice splice_;
    AudioBandLimit band_limit_;     // for a device of a low rate, on the samples as they are queued (last_ is from before it)
    uint64_t dry_ = 0;
    GrownCushion grown_;
};

}  // namespace qilin::platform
