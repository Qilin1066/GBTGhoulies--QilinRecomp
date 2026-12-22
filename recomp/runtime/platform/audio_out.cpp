#include "audio_out.hpp"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cstdio>
#include <mutex>
#include <vector>

namespace qilin::platform {

namespace {
constexpr uint32_t kCushionMs = 60;     // queued ahead of the device: two of the game's 30 Hz frames, with room
constexpr float kMaxTrim = 0.005f;      // the most the playback rate is trimmed by, either way
constexpr uint64_t kDeviceCheckMs = 1000;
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
}  // namespace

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

bool AudioOut::start(uint32_t rate, uint32_t channels, const std::string& device) {
    if (!rate || rate > 384000 || (channels != 0 && channels != 2 && channels != 6)) return false;
    if (stream_) return rate == rate_ && (!channels || channels == channels_) && device == device_;
    rate_ = rate;
    asked_channels_ = channels;
    channels_ = channels ? channels : 2;
    device_ = device;
    target_frames_ = std::max(rate * kCushionMs / 1000, 1u);
    fallback_on_retry_ = false;
    rejected_device_id_ = 0;
    discard_ = 0;
    return open(channels == 0);
}

void AudioOut::select_device(const std::string& device) {
    if (!rate_ || device == device_) return;
    device_ = device;
    reopen();
}
void AudioOut::select_channels(uint32_t channels) {
    if (!rate_ || channels == asked_channels_ || (channels != 0 && channels != 2 && channels != 6)) return;
    asked_channels_ = channels;
    reopen();
}
void AudioOut::reopen() {
    // What earlier failures led to is no guide to what was chosen now.
    fallback_on_retry_ = false;
    rejected_device_id_ = 0;
    retrying_quietly_ = false;
    discard_ = 0;
    const uint32_t playing = channels_;
    if (asked_channels_) channels_ = asked_channels_;
    if (open(asked_channels_ == 0)) return;
    // Nothing opened: the old stream takes only the old layout's frames.
    if (channels_ != playing) close_device();
}

bool AudioOut::open(bool auto_layout) {
    retry_at_ = SDL_GetTicks() + kDeviceCheckMs;
    if (!audio_initialized_) {
        const std::lock_guard lock(audio_subsystem_mutex);
        if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) {
            if (!retrying_quietly_) std::printf("qilin_run: no sound (SDL: %s); still trying every second\n", SDL_GetError());
            retrying_quietly_ = true;
            return false;
        }
        audio_initialized_ = true;
    }
    const SDL_AudioDeviceID system_default = SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK;
    // After an active named device fails, give the default one recovery attempt
    // before trying the selected one again. An open failure also tries the default.
    const bool try_default_first = fallback_on_retry_;
    fallback_on_retry_ = false;
    if (try_default_first && open_device(system_default, auto_layout)) return true;
    if (!device_.empty()) {
        const SDL_AudioDeviceID id = find_playback_device(device_);
        if (id) {
            if (open_device(id, auto_layout)) return true;
            rejected_device_id_ = id;
        }
        if (!try_default_first && !retrying_quietly_)
            std::printf("qilin_run: the selected sound device (%s) is unavailable; trying the system's default\n",
                        device_.c_str());
    }
    if (!try_default_first && open_device(system_default, auto_layout)) return true;
    // With no device to play on (unplugged, or the sound service stopped),
    // the retries every second would log the same failure each time.
    if (!retrying_quietly_) std::printf("qilin_run: no sound device yet; still trying every second\n");
    retrying_quietly_ = true;
    return false;
}

bool AudioOut::open_device(uint32_t id, bool auto_layout) {
    // Once the mixer has produced frames, a reopened device must accept the
    // same layout, even when the new physical device has a different layout.
    uint32_t channels = channels_;
    SDL_AudioSpec dev{};
    const bool known = SDL_GetAudioDeviceFormat(id, &dev, nullptr);
    if (auto_layout) channels = known && dev.channels >= 6 ? 6 : 2;
    // A small device buffer, about 10 ms: the cushion queued here already
    // covers the time between catch-ups, so a big one only adds delay. Counted
    // in the device's own frames: 512 were under 3 ms of a 192 kHz device.
    const int buffer = 512 * (known ? std::clamp(dev.freq / 48000, 1, 8) : 1);
    SDL_SetHint(SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES, std::to_string(buffer).c_str());
    SDL_AudioSpec spec{};
    spec.format = SDL_AUDIO_F32;
    spec.channels = int(channels);
    spec.freq = int(rate_);
    SDL_AudioStream* stream = SDL_OpenAudioDeviceStream(id, &spec, nullptr, nullptr);
    if (!stream) {
        if (!retrying_quietly_) std::printf("qilin_run: can't open the playback device (%s)\n", SDL_GetError());
        return false;
    }
    const std::vector<float> silence(size_t(target_frames_) * channels, 0.0f);
    if (!SDL_PutAudioStreamData(stream, silence.data(), int(silence.size() * sizeof(float))) ||
        !SDL_ResumeAudioStreamDevice(stream)) {
        if (!retrying_quietly_) std::printf("qilin_run: can't start the playback device (%s)\n", SDL_GetError());
        SDL_DestroyAudioStream(stream);
        return false;
    }
    // Keep the existing stream until its replacement has opened and started.
    close_device();
    stream_ = stream;
    retrying_quietly_ = false;
    channels_ = channels;
    ratio_ = 1.0f;
    full_since_ = 0;
    const bool uses_default = id == SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK;
    selected_device_id_ = uses_default ? 0 : id;
    if (!uses_default) rejected_device_id_ = 0;
    next_device_check_ = SDL_GetTicks() + kDeviceCheckMs;
    const char* name = SDL_GetAudioDeviceName(SDL_GetAudioStreamDevice(stream_));
    std::printf("qilin_run: sound: %u Hz, %u channels, to %s%s\n", rate_, channels, name ? name : "the default device",
                uses_default ? " (the system's default: followed if it changes)" : " (as the settings say)");
    return true;
}

AudioOut::~AudioOut() {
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
void AudioOut::failed() {
    std::printf("qilin_run: sound output interrupted (%s); retrying in one second\n", SDL_GetError());
    fallback_on_retry_ = selected_device_id_ != 0;
    if (selected_device_id_) rejected_device_id_ = selected_device_id_;
    close_device();
    retry_at_ = SDL_GetTicks() + kDeviceCheckMs;
}

void AudioOut::prime() {
    const int queued = queued_frames();
    if (queued < 0 || uint32_t(queued) >= target_frames_) return;
    const std::vector<float> silence(size_t(target_frames_ - uint32_t(queued)) * channels_, 0.0f);
    if (!SDL_PutAudioStreamData(stream_, silence.data(), int(silence.size() * sizeof(float)))) failed();
}

int AudioOut::queued_frames() const {
    if (!stream_) return -1;
    const int bytes = SDL_GetAudioStreamQueued(stream_);
    return bytes < 0 ? -1 : bytes / int(channels_ * sizeof(float));
}

void AudioOut::prepare_catch_up(uint64_t frames) {
    discard_ = 0;
    const uint32_t cushion = target_frames_;
    if (!cushion || frames <= uint64_t(cushion) * 4) return;
    discard_ = frames - cushion;
    if (!stream_) return;
    const int queued = SDL_GetAudioStreamQueued(stream_);
    if (queued < 0) { failed(); return; }
    if (!SDL_ClearAudioStream(stream_) || !SDL_SetAudioStreamFrequencyRatio(stream_, 1.0f)) { failed(); return; }
    dropped_ += uint32_t(queued) / (channels_ * uint32_t(sizeof(float)));
    ratio_ = 1.0f;
    full_since_ = 0;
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
    if (!stream_ && rate_ && now >= retry_at_) open(false);
    if (stream_ && !device_.empty() && now >= next_device_check_) {
        next_device_check_ = now + kDeviceCheckMs;
        if (selected_device_id_) {
            // SDL can retain a removed device's logical stream and accept samples.
            if (!still_connected(selected_device_id_)) {
                SDL_SetError("the selected playback device was disconnected");
                failed();
                rejected_device_id_ = 0;
            }
        } else {
            // Recover the explicit selection after a device reappears. A device
            // that is still present after a failure waits for a fresh connection.
            const auto id = find_playback_device(device_);
            if (!id) rejected_device_id_ = 0;
            else if (id != rejected_device_id_ && !open_device(id, false)) rejected_device_id_ = id;
        }
    }
    if (!stream_) { dropped_ += count; return; }
    // Bound ordinary queue growth if the device falls behind. Long mixer
    // stalls discard obsolete frames through prepare_catch_up instead.
    const int before = SDL_GetAudioStreamQueued(stream_);
    if (before < 0) { dropped_ += count; failed(); return; }
    const uint32_t queued_frames = before > 0 ? uint32_t(before) / (channels_ * uint32_t(sizeof(float))) : 0;
    const uint32_t limit = target_frames_ * 4, room = queued_frames < limit ? limit - queued_frames : 0;
    if (!room) {
        if (!full_since_) full_since_ = now;
        else if (now - full_since_ >= 1000) {
            dropped_ += count;
            SDL_SetError("playback device stopped consuming samples"); failed(); return;
        }
    } else full_since_ = 0;
    if (count > room) dropped_ += count - room, frames += size_t(count - room) * channels_, count = room;
    if (!count) return;
    if (!SDL_PutAudioStreamData(stream_, frames, int(size_t(count) * channels_ * sizeof(float)))) {
        dropped_ += count; failed(); return;
    }
    pushed_ += count;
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
