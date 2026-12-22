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

#include <cstdint>
#include <string>
#include <vector>

struct SDL_AudioStream;

namespace qilin::platform {

class AudioOut {
public:
    AudioOut() = default;
    AudioOut(const AudioOut&) = delete;
    AudioOut& operator=(const AudioOut&) = delete;
    // Opens a playback device for `channels` channels at `rate`:
    // 2 (stereo) or 6 (5.1: front left, right, centre, LFE, back left,
    // right), or 0 for the device's own (6 where it has that many). False
    // (with a message printed) where there's no sound device; the game then
    // runs silent and retries during mixing.
    // `device` names a playback device (as playback_devices lists them).
    // An empty or unavailable selection uses the system's default. SDL
    // follows changes to that default. Retries keep the mixer's layout.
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

    // Interleaved float frames, in the channel order given to start().
    void push(const float* frames, uint32_t count);

    // Before a mixer catch-up: after a long stall, discard stale output and
    // play only the last cushion of newly mixed frames. Captures are separate.
    void prepare_catch_up(uint64_t frames);
    // Silence up to the cushion, where the queue has run short of it: when
    // the mix starts (DirectSoundCreate, seconds after the device opened)
    // and resumes after a pause, so the first blocks after don't arrive at
    // an empty queue and crackle while the slow trim rebuilds it.
    void prime();

    uint32_t channels() const { return channels_; }
    // For the sound log: frames queued for the device (-1 if unknown), and
    // the playback-rate trim.
    int queued_frames() const;
    float trim() const { return ratio_; }
    // Frames given to the device's queue so far, and frames dropped because
    // output was unavailable, its queue was full, or a catch-up was stale.
    uint64_t pushed() const { return pushed_; }
    uint64_t dropped() const { return dropped_; }

private:
    bool open(bool auto_layout);
    void reopen();
    bool open_device(uint32_t id, bool auto_layout);
    void close_device();
    void failed();
    uint64_t retry_at_ = 0, full_since_ = 0;
    uint64_t next_device_check_ = 0;
    uint32_t selected_device_id_ = 0;
    uint32_t rejected_device_id_ = 0;
    bool audio_initialized_ = false;
    bool fallback_on_retry_ = false;
    bool retrying_quietly_ = false;  // a retry has failed: the next ones aren't logged until one succeeds
    std::string device_;
    ::SDL_AudioStream* stream_ = nullptr;
    uint32_t rate_ = 0, channels_ = 0;
    uint32_t asked_channels_ = 0;  // 0: the device's own
    uint32_t target_frames_ = 0;  // the cushion held queued
    float ratio_ = 1.0f;
    uint64_t pushed_ = 0, dropped_ = 0;
    uint64_t discard_ = 0;
};

}  // namespace qilin::platform
