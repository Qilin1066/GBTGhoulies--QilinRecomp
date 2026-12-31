#include "audio_out.hpp"
#include "../playing_device.hpp"
#include "qilin/host/thread_priority.hpp"

#include <SDL3/SDL.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <mutex>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#if defined(__ANDROID__)
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace qilin::platform {

namespace {
constexpr uint32_t kFade = 240;         // frames the sound comes in over from silence, and goes out over: 5 ms
constexpr float kMaxTrim = 0.005f;      // the most the playback rate is trimmed by, either way
constexpr uint64_t kDeviceCheckMs = 1000;
// A device that stops taking sound this soon after it opened never really
// played: the waits between tries double, to at most kMostRetryMs.
constexpr uint64_t kPlayedMs = 5000, kMostRetryMs = 8000;
// SDL's subsystem reference counts are shared with the game menu.
std::mutex audio_subsystem_mutex;

// Two devices of one name (two of the same headset) are listed apart as
// "Name", "Name (2)", ...: the k-th of that name in the system's order.
std::string numbered_name(const std::string& name, int k) { return k == 1 ? name : name + " (" + std::to_string(k) + ")"; }

SDL_AudioDeviceID find_playback_device(const std::string& device) {
    int count = 0;
    SDL_AudioDeviceID* ids = SDL_GetAudioPlaybackDevices(&count);
    SDL_AudioDeviceID found = 0;
    std::vector<std::string> seen;
    for (int i = 0; ids && i < count; ++i) {
        const char* name = SDL_GetAudioDeviceName(ids[i]);
        if (!name) continue;
        seen.emplace_back(name);
        if (numbered_name(name, int(std::count(seen.begin(), seen.end(), seen.back()))) == device) {
            found = ids[i];
            break;
        }
    }
    SDL_free(ids);
    return found;
}

bool still_connected(SDL_AudioDeviceID id) {
    int count = 0;
    SDL_AudioDeviceID* ids = SDL_GetAudioPlaybackDevices(&count);
    if (!ids) return true;  // Enumeration failed. Let the stream report any interruption.
    const bool found = std::find(ids, ids + count, id) != ids + count;
    SDL_free(ids);
    return found;
}

// The layout to mix for a device of so many channels: its own where the
// mixer has it. SDL would convert 5.1 for any device, but makes it 10 dB
// quieter for stereo and 5 dB for four speakers, to be sure nothing clips;
// the mixer's own folds hold the peaks instead. Stereo on a device of four or
// more speakers comes from the front pair alone.
uint32_t layout_for(uint32_t asked, int device_channels) {
    if (asked == 2 || device_channels < 4) return 2;
    return device_channels < 6 ? 4 : device_channels == 8 ? 8 : 6;
}
}  // namespace

// Opening a device: what's asked, and what came of it. It can take the
// system half a second and more (a Bluetooth headset, a driver waking up),
// so while the game plays a thread of its own does it: under the mixer's
// lock, the game stood still for as long.
struct AudioOut::Opening {
    enum class Order { NamedThenDefault, DefaultThenNamed, NamedOnly } order = Order::NamedThenDefault;
    std::string device;
    uint32_t rate = 0, asked = 0;
    bool initialized = false, quiet = false;

    SDL_AudioStream* stream = nullptr;  // open, with nothing in it and not yet started
    uint32_t id = 0;                    // the device's, 0 for the system's default
    uint32_t rejected = 0;              // the named one's, if it couldn't be opened
    uint32_t channels = 2;
    std::atomic<bool> done{false};
    std::thread thread;

    ~Opening() {
        if (thread.joinable()) thread.join();
        if (stream) SDL_DestroyAudioStream(stream);
    }
    bool open(SDL_AudioDeviceID which);
    void run();
};

std::vector<std::string> AudioOut::playback_devices() {
    std::vector<std::string> names;
    const std::lock_guard lock(audio_subsystem_mutex);
    if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) return names;
    int n = 0;
    if (SDL_AudioDeviceID* ids = SDL_GetAudioPlaybackDevices(&n)) {
        std::vector<std::string> seen;
        for (int i = 0; i < n; ++i)
            if (const char* name = SDL_GetAudioDeviceName(ids[i]); name && *name) {
                seen.emplace_back(name);
                names.push_back(numbered_name(name, int(std::count(seen.begin(), seen.end(), seen.back()))));
            }
        SDL_free(ids);
    }
    SDL_QuitSubSystem(SDL_INIT_AUDIO);
    return names;
}

bool AudioOut::Opening::open(SDL_AudioDeviceID which) {
    SDL_AudioSpec dev{};
    const bool known = SDL_GetAudioDeviceFormat(which, &dev, nullptr);
    // A small device buffer, about 10 ms: the cushion queued here already
    // covers the time between catch-ups, so a big one only adds delay. Counted
    // in the device's own frames: 512 were under 3 ms of a 192 kHz device.
    const int buffer = 512 * (known ? std::clamp(dev.freq / 48000, 1, 8) : 1);
    SDL_SetHint(SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES, std::to_string(buffer).c_str());
    SDL_AudioSpec spec{};
    spec.format = SDL_AUDIO_F32;
    spec.channels = asked ? int(asked) : known ? int(layout_for(0, dev.channels)) : 2;
    spec.freq = int(rate);
    stream = SDL_OpenAudioDeviceStream(which, &spec, nullptr, nullptr);
    if (!stream) {
        if (!quiet) std::printf("qilin_run: can't open the playback device (%s)\n", SDL_GetError());
        return false;
    }
    id = which == SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK ? 0 : which;
    // As it is now that it's open: that's what SDL converts to.
    channels = uint32_t(spec.channels);
    if (SDL_GetAudioDeviceFormat(SDL_GetAudioStreamDevice(stream), &dev, nullptr)) channels = layout_for(asked, dev.channels);
    spec.channels = int(channels);
    if (!SDL_SetAudioStreamFormat(stream, &spec, nullptr)) {
        if (!quiet) std::printf("qilin_run: can't set up the playback device (%s)\n", SDL_GetError());
        SDL_DestroyAudioStream(std::exchange(stream, nullptr));
        return false;
    }
    return true;
}

void AudioOut::Opening::run() {
    if (!initialized) {
        const std::lock_guard lock(audio_subsystem_mutex);
        if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) {
            if (!quiet) std::printf("qilin_run: no sound (SDL: %s); still trying\n", SDL_GetError());
            return;
        }
        initialized = true;
    }
    const SDL_AudioDeviceID system_default = SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK;
    if (order == Order::DefaultThenNamed && open(system_default)) return;
    if (!device.empty()) {
        if (const SDL_AudioDeviceID named = find_playback_device(device)) {
            if (open(named)) return;
            rejected = named;
        }
        if (order == Order::NamedThenDefault && !quiet)
            std::printf("qilin_run: the selected sound device (%s) is unavailable; trying the system's default\n", device.c_str());
    }
    if (order == Order::NamedThenDefault && open(system_default)) return;
    // With no device to play on (unplugged, or the sound service stopped),
    // the retries would log the same failure each time.
    if (order != Order::NamedOnly && !quiet) std::printf("qilin_run: no sound device yet; still trying\n");
}

void Splice::apply(float* frames, uint32_t count, uint32_t channels, const std::vector<float>& last) {
    if (!count || !channels) return;
    if (cut_) {
        cut_ = false;
        left_ = last.size() == channels ? kFrames : 0;
        off_.assign(channels, 0.0f);
        for (uint32_t c = 0; left_ && c < channels; ++c) off_[c] = last[c] - frames[c];
    }
    if (off_.size() != channels) left_ = 0;
    for (uint32_t i = 0; left_ && i < count; ++i, --left_)
        for (uint32_t c = 0; c < channels; ++c) frames[size_t(i) * channels + c] += off_[c] * (float(left_) / float(kFrames));
}

AudioOut::AudioOut() = default;

bool AudioOut::start(uint32_t rate, uint32_t channels, const std::string& device) {
    if (!rate || rate > 384000 || (channels != 0 && channels != 2 && channels != 6)) return false;
    if (stream_) return rate == rate_ && channels == asked_channels_ && device == device_;
    rate_ = rate;
    asked_channels_ = channels;
    channels_ = channels ? channels : 2;
    device_ = device;
    grown_.restart(), set_target();
    fallback_on_retry_ = false;
    rejected_device_id_ = 0;
    discard_ = 0;
    return reopen();
}

void AudioOut::select_device(const std::string& device) {
    if (!rate_ || device == device_) return;
    device_ = device;
    (void)reopen();
}
void AudioOut::select_channels(uint32_t channels) {
    if (!rate_ || channels == asked_channels_ || (channels != 0 && channels != 2 && channels != 6)) return;
    asked_channels_ = channels;
    (void)reopen();
}
bool AudioOut::reopen() {
    // What earlier failures led to is no guide to what was chosen now.
    drop_opening();
    fallback_on_retry_ = false;
    rejected_device_id_ = 0;
    retrying_quietly_ = false;
    stalls_ = 0;
    discard_ = 0;
    ask(false);
    opening_->run();
    return take_opening();
}

void AudioOut::ask(bool named_only) {
    opening_ = std::make_unique<Opening>();
    Opening& o = *opening_;
    // After an active named device fails, give the default one recovery attempt
    // before trying the selected one again. An open failure also tries the default.
    const bool default_first = std::exchange(fallback_on_retry_, false);
    o.order = named_only ? Opening::Order::NamedOnly : default_first ? Opening::Order::DefaultThenNamed : Opening::Order::NamedThenDefault;
    o.device = device_;
    o.rate = rate_, o.asked = asked_channels_;
    o.initialized = audio_initialized_, o.quiet = retrying_quietly_ || stalls_;
}

void AudioOut::ask_aside(bool named_only) {
    ask(named_only);
    Opening* o = opening_.get();
    try {
        o->thread = std::thread([o] {
            o->run();
            o->done = true;
        });
    } catch (const std::system_error&) {  // no thread to be had: here, then
        o->run();
        o->done = true;
    }
}

// An attempt given up: the subsystem it may have started stays ours to stop.
void AudioOut::drop_opening() {
    if (!opening_) return;
    if (opening_->thread.joinable()) opening_->thread.join();
    audio_initialized_ = opening_->initialized;
    opening_.reset();
}

bool AudioOut::take_opening() {
    const std::unique_ptr<Opening> o = std::move(opening_);
    if (o->thread.joinable()) o->thread.join();
    audio_initialized_ = o->initialized;
    if (o->rejected) rejected_device_id_ = o->rejected;
    const uint64_t now = SDL_GetTicks();
    retry_at_ = now + kDeviceCheckMs;
    if (!o->stream) {
        if (o->order != Opening::Order::NamedOnly) retrying_quietly_ = true;
        return false;
    }
    const std::vector<float> silence(size_t(target_frames_) * o->channels, 0.0f);
    if (!SDL_PutAudioStreamData(o->stream, silence.data(), int(silence.size() * sizeof(float))) || !SDL_ResumeAudioStreamDevice(o->stream)) {
        if (!o->quiet) std::printf("qilin_run: can't start the playback device (%s)\n", SDL_GetError());
        if (o->id) rejected_device_id_ = o->id;
        return false;
    }
    // The stream there was plays until its replacement has opened and started, and then what it still has.
    leave_device();
    stream_ = std::exchange(o->stream, nullptr);
    retrying_quietly_ = false;
    channels_ = o->channels;
    ratio_ = 1.0f;
    pushed_at_ = 0;
    flowing_ = false;
    fade_in_ = kFade;
    last_.clear(), splice_.forget();
    selected_device_id_ = o->id;
    if (o->id) rejected_device_id_ = 0;
    opened_at_ = now;
    next_device_check_ = now + kDeviceCheckMs;
    note_device();
    if (!stalls_)
        std::printf("qilin_run: sound: %u Hz, %u channels, to %s%s\n", rate_, channels_, device_name_.c_str(),
                    o->id ? " (as the settings say)" : " (the system's default: followed if it changes)");
    return true;
}

void AudioOut::note_device() {
    const SDL_AudioDeviceID id = SDL_GetAudioStreamDevice(stream_);
    const char* name = SDL_GetAudioDeviceName(id);
    device_name_ = name && *name ? name : "the default device";
    SDL_AudioSpec dev{};
    const bool known = SDL_GetAudioStreamFormat(stream_, nullptr, &dev);  // (as follow_device)
    device_rate_ = known ? uint32_t(dev.freq) : 0;
    device_channels_ = known ? uint32_t(dev.channels) : 0;
}

// SDL carries the stream over to a new default device by itself; the
// speakers there may be others (5.1 unplugged for headphones), so the layout
// follows here.
void AudioOut::follow_device() {
    SDL_AudioSpec dev{};
    // (What SDL turns the stream into is the device's own format; the device itself can't be asked while SDL opens a new
    // default one, and the game would wait for it.)
    if (!SDL_GetAudioStreamFormat(stream_, nullptr, &dev)) return;
    if (uint32_t(dev.channels) == device_channels_ && uint32_t(dev.freq) == device_rate_) return;
    note_device();
    const uint32_t layout = layout_for(asked_channels_, dev.channels);
    std::printf("qilin_run: sound: the device is now %s, %d Hz, %d channels\n", device_name_.c_str(), dev.freq, dev.channels);
    if (layout == channels_) return;
    settle();  // (in the old layout, behind what's queued in it)
    if (!stream_) return;
    SDL_AudioSpec spec{};
    spec.format = SDL_AUDIO_F32;
    spec.channels = int(layout);
    spec.freq = int(rate_);
    if (!SDL_SetAudioStreamFormat(stream_, &spec, nullptr)) return failed();
    channels_ = layout;
}

// The device looked after, between mixes: only here does the layout change
// while the game plays, so a block is mixed whole for one.
void AudioOut::look_after() {
    if (!rate_) return;
    const uint64_t now = SDL_GetTicks();
    if (leaving_ && now >= leaving_until_) let_leaving_go();
    if (opening_) {
        if (!opening_->done) return;
        (void)take_opening();
        return;
    }
    if (!stream_) {
        if (now >= retry_at_) ask_aside(false);
        return;
    }
    if (now < next_device_check_) return;
    next_device_check_ = now + kDeviceCheckMs;
    if (stalls_ && now - opened_at_ >= kPlayedMs) {
        stalls_ = 0;
        std::printf("qilin_run: sound: %s plays again\n", device_name_.c_str());
    }
    if (selected_device_id_) {
        // SDL can retain a removed device's logical stream and accept samples.
        if (!still_connected(selected_device_id_)) {
            SDL_SetError("the selected playback device was disconnected");
            failed();
            rejected_device_id_ = 0;
            return;
        }
    } else if (!device_.empty()) {
        // Recover the explicit selection after a device reappears. A device
        // that is still present after a failure waits for a fresh connection.
        const auto id = find_playback_device(device_);
        if (!id) rejected_device_id_ = 0;
        else if (id != rejected_device_id_) return ask_aside(true);
    }
    follow_device();
}

AudioOut::Status AudioOut::status() const {
    return {stream_ ? device_name_ : std::string(), device_rate_, device_channels_, rate_ ? uint32_t(uint64_t(target_frames_) * 1000 / rate_) : 0, dry_};
}

AudioOut::~AudioOut() {
    drop_opening();
    let_leaving_go();
    close_device();
    if (audio_initialized_) {
        const std::lock_guard lock(audio_subsystem_mutex);
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
    }
}

void AudioOut::close_device() {
    if (!stream_) return;
    SDL_DestroyAudioStream(stream_);
    stream_ = nullptr;
}
// The new device begins with a cushion of silence, about as long as what the
// one before it has queued: that plays to its end there, brought down to
// silence. Closed at once, its last 60 ms were cut off with a click.
void AudioOut::leave_device() {
    let_leaving_go();
    if (!stream_) return;
    if (last_.size() == channels_) {
        std::vector<float> tail(size_t(kFade) * channels_);
        for (uint32_t i = 0; i < kFade; ++i)
            for (uint32_t c = 0; c < channels_; ++c) tail[size_t(i) * channels_ + c] = last_[c] * (1.0f - float(i + 1) / float(kFade));
        band_limit_.process(tail.data(), kFade, channels_);
        (void)SDL_PutAudioStreamData(stream_, tail.data(), int(tail.size() * sizeof(float)));
    }
    (void)SDL_FlushAudioStream(stream_);
    // (What is queued, and time enough for what the device has taken and not played yet.)
    leaving_until_ = SDL_GetTicks() + uint64_t(std::max(queued_frames(), 0)) * 1000 / rate_ + 200;
    leaving_ = std::exchange(stream_, nullptr);
}
void AudioOut::let_leaving_go() {
    if (leaving_) SDL_DestroyAudioStream(std::exchange(leaving_, nullptr));
}
void AudioOut::failed() {
    // One that opens and never plays (a screen asleep, a remote session left)
    // would be opened and given up every other second for as long as it lasts.
    const uint64_t now = SDL_GetTicks();
    const uint64_t wait = std::min(kDeviceCheckMs << std::min(stalls_, 8u), kMostRetryMs);
    if (!stalls_) std::printf("qilin_run: sound output interrupted (%s); trying again\n", SDL_GetError());
    stalls_ = now - opened_at_ < kPlayedMs ? stalls_ + 1 : 0;
    fallback_on_retry_ = selected_device_id_ != 0;
    if (selected_device_id_) rejected_device_id_ = selected_device_id_;
    close_device();
    retry_at_ = now + wait;
}

void AudioOut::prime() {
    const int queued = queued_frames();
    if (queued < 0 || uint32_t(queued) >= target_frames_) return;
    const std::vector<float> silence(size_t(target_frames_ - uint32_t(queued)) * channels_, 0.0f);
    if (!SDL_PutAudioStreamData(stream_, silence.data(), int(silence.size() * sizeof(float)))) return failed();
    flowing_ = false;
    fade_in_ = kFade;
}

void AudioOut::settle() {
    splice_.forget();
    flowing_ = false;
    fade_in_ = kFade;
    if (!stream_ || last_.size() != channels_ || std::all_of(last_.begin(), last_.end(), [](float x) { return x == 0.0f; })) return;
    std::vector<float> tail(size_t(kFade) * channels_);
    for (uint32_t i = 0; i < kFade; ++i)
        for (uint32_t c = 0; c < channels_; ++c) tail[size_t(i) * channels_ + c] = last_[c] * (1.0f - float(i + 1) / float(kFade));
    last_.clear();
    band_limit_.process(tail.data(), kFade, channels_);
    if (!SDL_PutAudioStreamData(stream_, tail.data(), int(tail.size() * sizeof(float)))) failed();
}

void AudioOut::select_cushion(uint32_t ms) {
    ms = std::clamp(ms, 20u, 200u);
    if (ms == cushion_ms_) return;
    cushion_ms_ = ms;
    grown_.restart();
    if (rate_) set_target();
}
void AudioOut::set_target() { target_frames_ = std::max(uint32_t(uint64_t(rate_) * (cushion_ms_ + grown_.ms()) / 1000), 1u); }

void AudioOut::raise_thread_priority() {
#if defined(__ANDROID__)
    // SDL leaves the priority alone here: above the game's own threads (thread_priority.hpp), as the system's sound is.
    if (host::priorities_raised()) setpriority(PRIO_PROCESS, static_cast<id_t>(syscall(SYS_gettid)), -16);
#else
    SDL_SetCurrentThreadPriority(SDL_THREAD_PRIORITY_HIGH);
#endif
}

bool GrownCushion::dry(uint64_t now, uint32_t base_ms) {
    frames_ = 0;
    if (!lately_ || now - since_ > kDryWindowMs) since_ = now, lately_ = 0;
    if (++lately_ < kDryTimes) return false;
    lately_ = 0;
    if (base_ms + ms() + kGrowMs > kMostGrownMs) return false;
    ++steps_;
    if (std::exchange(taken_back_, false)) calm_ms_ = std::min(calm_ms_ * 2, kMostCalmMs);
    return true;
}
bool GrownCushion::played(uint32_t frames, uint32_t rate) {
    if (!steps_ || (frames_ += frames) < calm_ms_ * rate / 1000) return false;
    frames_ = 0;
    --steps_, taken_back_ = true;
    return true;
}

// The queue ran out while sound was playing: what comes next comes in from
// silence, and if it keeps happening the cushion grows. The cushion is put
// back here, where the sound is broken already, as far as what's about to be
// mixed doesn't make it up: left to the trim, 5 ms a second, the queue ran
// at its last frames for 10 s, dry again at every hitch.
void AudioOut::note_dry(uint64_t now) {
    ++dry_;
    fade_in_ = kFade;
    last_.clear(), splice_.forget();
    if (!grown_.dry(now, cushion_ms_)) return;
    set_target();
    std::printf("qilin_run: sound: the device ran out of sound %u times in %u s; it's kept %u ms ahead from here\n", GrownCushion::kDryTimes,
                GrownCushion::kDryWindowMs / 1000, cushion_ms_ + grown_.ms());
}

int AudioOut::queued_frames() const {
    if (!stream_) return -1;
    const int bytes = SDL_GetAudioStreamQueued(stream_);
    return bytes < 0 ? -1 : bytes / int(channels_ * sizeof(float));
}

void AudioOut::prepare_catch_up(uint64_t frames) {
    look_after();
    discard_ = 0;
    coming_ = frames;
    const uint32_t cushion = target_frames_;
    if (!cushion || frames <= uint64_t(cushion) * 4) return;
    discard_ = frames - cushion;
    coming_ = cushion;
    if (flowing_) ++dry_;  // (the queue, a cushion long, ended while the mixer stood still)
    if (!stream_) return;
    const int queued = SDL_GetAudioStreamQueued(stream_);
    if (queued < 0) { failed(); return; }
    flowing_ = false;
    fade_in_ = kFade;
    last_.clear(), splice_.forget();
    if (!SDL_ClearAudioStream(stream_) || !SDL_SetAudioStreamFrequencyRatio(stream_, 1.0f)) { failed(); return; }
    dropped_ += uint32_t(queued) / (channels_ * uint32_t(sizeof(float)));
    ratio_ = 1.0f;
    pushed_at_ = 0;
}

void AudioOut::push(const float* frames, uint32_t count) {
    if (!count) return;
    if (!frames) {
        discard_ -= std::min<uint64_t>(discard_, count);
        dropped_ += count;
        return;
    }
    if (discard_) {
        const uint32_t skip = uint32_t(std::min<uint64_t>(discard_, count));
        discard_ -= skip;
        dropped_ += skip;
        frames += size_t(skip) * channels_;
        count -= skip;
        if (!count) return;
    }
    const uint64_t now = SDL_GetTicks();
    if (!stream_) { dropped_ += count; return; }
    // Bound ordinary queue growth if the device falls behind. Long mixer
    // stalls discard obsolete frames through prepare_catch_up instead.
    const int before = SDL_GetAudioStreamQueued(stream_);
    if (before < 0) { dropped_ += count; failed(); return; }
    // (By what can still be played, not by what is queued: at a trimmed speed
    // SDL's resampler keeps the last few frames until more come, so the queue
    // itself never was empty and no running dry was ever seen.)
    if (flowing_ && SDL_GetAudioStreamAvailable(stream_) == 0) {
        note_dry(now);
        const uint64_t coming = std::max<uint64_t>(coming_, count);
        if (coming < target_frames_) {
            const std::vector<float> silence(size_t(target_frames_ - coming) * channels_, 0.0f);
            if (!SDL_PutAudioStreamData(stream_, silence.data(), int(silence.size() * sizeof(float)))) { dropped_ += count; return failed(); }
        }
    }
    coming_ -= std::min<uint64_t>(coming_, count);
    uint32_t queued_frames = before > 0 ? uint32_t(before) / (channels_ * uint32_t(sizeof(float))) : 0;
    if (now - pushed_at_ > kHeldMs || queued_frames < left_) still_since_ = now;
    pushed_at_ = now;
    if (now - still_since_ >= (selected_device_id_ ? kStoppedMs : kStoppedOnDefaultMs)) {
        dropped_ += count;
        SDL_SetError("playback device stopped consuming samples"); failed(); return;
    }
    // The device takes nothing (SDL holds it while a new default one opens). Kept as it filled, the queue had the sound
    // late by four cushions once it went on, and the trim took half a minute over it: only the newest is kept.
    if (now - still_since_ >= kHeldMs && queued_frames > target_frames_) {
        const std::vector<float> silence(size_t(target_frames_) * channels_, 0.0f);
        if (!SDL_ClearAudioStream(stream_) || !SDL_PutAudioStreamData(stream_, silence.data(), int(silence.size() * sizeof(float)))) {
            dropped_ += count; failed(); return;
        }
        dropped_ += queued_frames;
        queued_frames = target_frames_;
        fade_in_ = kFade;
    }
    const uint32_t limit = target_frames_ * 4, room = queued_frames < limit ? limit - queued_frames : 0;
    if (count > room) splice_.cut();
    if (count > room) dropped_ += count - room, frames += size_t(count - room) * channels_, count = room;
    if (!count) return;
    left_ = queued_frames + count;
    if (fade_in_ == kFade) band_limit_.restart();
    if (fade_in_ || splice_.working()) {
        faded_.assign(frames, frames + size_t(count) * channels_);
        for (uint32_t i = 0; fade_in_ && i < count; ++i, --fade_in_)
            for (uint32_t c = 0; c < channels_; ++c) faded_[size_t(i) * channels_ + c] *= 1.0f - float(fade_in_) / float(kFade);
        splice_.apply(faded_.data(), count, channels_, last_);
        frames = faded_.data();
    }
    last_.assign(frames + size_t(count - 1) * channels_, frames + size_t(count) * channels_);
    band_limit_.follow(stream_, rate_);
    if (!band_limit_.idle()) {  // (a device of a low rate)
        if (frames != faded_.data()) faded_.assign(frames, frames + size_t(count) * channels_);
        band_limit_.process(faded_.data(), count, channels_);
        frames = faded_.data();
    }
    flowing_ = true;
    if (!SDL_PutAudioStreamData(stream_, frames, int(size_t(count) * channels_ * sizeof(float)))) {
        dropped_ += count; failed(); return;
    }
    pushed_ += count;
    if (grown_.played(count, rate_)) {
        set_target();
        std::printf("qilin_run: sound: no gap for a good while; it's kept %u ms ahead again\n", cushion_ms_ + grown_.ms());
    }
    // Hold the queue at the cushion: a longer queue plays a little faster,
    // a shorter one a little slower. The trim moves slowly, so it follows the
    // clocks' drift, not each catch-up's step.
    const int queued_bytes = SDL_GetAudioStreamQueued(stream_);
    if (queued_bytes < 0) { failed(); return; }
    const float queued = float(queued_bytes) / float(channels_ * sizeof(float));
    const float error = (queued - float(target_frames_)) / float(target_frames_);
    const float want = 1.0f + std::clamp(error * 0.01f, -kMaxTrim, kMaxTrim);
    ratio_ += (want - ratio_) * 0.05f;
    if (!SDL_SetAudioStreamFrequencyRatio(stream_, ratio_)) failed();
}

}  // namespace qilin::platform
