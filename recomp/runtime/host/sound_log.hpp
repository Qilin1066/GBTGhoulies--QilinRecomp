// What the game asked of the sound, beside what was heard (--log-sounds): a
// line for each time a voice played, in a file of tab-separated columns.
// dsound.cpp says when voices start, change and end; here they become lines.
// Times are the mix's own, 48,000 frames a second, so a line's `from` is the
// place in --dump-audio's file.
#pragma once

#include <cstdint>
#include <cstdio>
#include <map>
#include <string>

namespace qilin::host {

class SoundLog {
public:
    // How a voice stands: at its start, and after each block it plays.
    struct State {
        int32_t volume = 0;        // millibels, less the headroom
        int32_t pitch = 0;         // 1/4096 octave from 48 kHz, the Doppler's in it
        bool placed = false;       // a sound in the world: `away` and `azimuth` count
        int32_t away = 0;          // millibels its place and its source's volume take where it's loudest
        float azimuth = 0;         // degrees from straight ahead, positive to the right
        bool looping = false;
        float loudest = 0;         // the block's loudest sample, as it went into the mix
        float last = 0;            // ... and its last sample
        bool waiting = false;      // a stream out of data
        bool paused = false;
    };
    struct Start {
        uint32_t voice = 0;        // the DirectSound object
        std::string kind, name;    // "stream", "buffer"; bank:cue/sound, "" while not known
        int category = -1;
        uint32_t channels = 1, rate = 0;
        uint32_t wave = 0, bytes = 0;  // a hash of its data and how much that is (a stream's first packet): the same wave, the same hash
        std::string bins;          // the mix bins it feeds
    };

    explicit SoundLog(const std::string& path);
    ~SoundLog();
    SoundLog(const SoundLog&) = delete;
    SoundLog& operator=(const SoundLog&) = delete;
    bool ok() const { return file_ != nullptr; }

    void start(uint64_t at, const Start& s, const State& now);
    void name(uint32_t voice, const std::string& name, int category);  // found later than its start
    void block(uint32_t voice, uint32_t frames, const State& now);
    // `why`: "played out", "stopped", ... A voice that isn't playing is no line.
    void end(uint64_t at, uint32_t voice, const char* why);
    bool playing(uint32_t voice) const { return sounds_.contains(voice); }
    // Anything else worth a time: a scene, a message, the reverb.
    void note(uint64_t at, const std::string& what);
    void close(uint64_t at);  // the sounds still playing too

private:
    struct Sound {
        Start s;
        State first, now;
        uint64_t from = 0, played = 0, waited = 0, stood = 0;  // frames
        uint32_t waits = 0;
        std::string stands;        // when it stood, paused or out of data: "1.5000-1.7000,...", the first eight times
        uint32_t stood_times = 0;
        int32_t volume[2] = {}, pitch[2] = {}, away[2] = {};
        float loudest = 0;
    };
    std::FILE* file_ = nullptr;
    std::map<uint32_t, Sound> sounds_;
};

}  // namespace qilin::host
