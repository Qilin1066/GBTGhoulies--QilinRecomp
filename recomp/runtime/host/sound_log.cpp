#include "sound_log.hpp"

#include <algorithm>
#include <cmath>

#include "path.hpp"
#include "strf.hpp"

namespace qilin::host {
namespace {
double seconds(uint64_t frames) { return double(frames) / 48000.0; }
double decibels(float x) { return x > 1e-6f ? 20.0 * std::log10(double(x)) : -120.0; }
void widen(int32_t (&range)[2], int32_t x) { range[0] = std::min(range[0], x), range[1] = std::max(range[1], x); }
}  // namespace

SoundLog::SoundLog(const std::string& path) {
    file_ = qilin::open_file(qilin::native_path(path), "wb");
    if (file_)
        std::fputs("what\tfrom\tto\tvoice\tkind\tname\tcategory\tchannels\trate\twave\tbytes\tlooping\tvolume\tpitch\taway\tazimuth\tbins\t"
                   "loudest\tplayed\twaited\twaits\tpaused\tended\tend level\tstands\n", file_);
}
SoundLog::~SoundLog() {
    if (file_) std::fclose(file_);
}

void SoundLog::start(uint64_t at, const Start& s, const State& now) {
    end(at, s.voice, "started again");
    Sound x;
    x.s = s, x.first = x.now = now, x.from = at;
    x.volume[0] = x.volume[1] = now.volume, x.pitch[0] = x.pitch[1] = now.pitch, x.away[0] = x.away[1] = now.away;
    sounds_[s.voice] = std::move(x);
}

void SoundLog::name(uint32_t voice, const std::string& name, int category) {
    const auto it = sounds_.find(voice);
    if (it == sounds_.end() || !it->second.s.name.empty()) return;
    it->second.s.name = name, it->second.s.category = category;
}

void SoundLog::block(uint32_t voice, uint32_t frames, const State& now) {
    const auto it = sounds_.find(voice);
    if (it == sounds_.end()) return;
    Sound& x = it->second;
    // The moments it falls silent and is heard again, which are steps in the mix unless they are softened.
    const bool stands = now.paused || now.waiting, stood = x.now.paused || x.now.waiting;
    if (stands != stood || (stands && !x.stood_times)) {
        const std::string at = strf("%.4f", seconds(x.from + x.played + x.waited + x.stood));
        if (stands && ++x.stood_times <= 8) x.stands += (x.stands.empty() ? "" : ",") + at + "-";
        else if (!stands && x.stood_times <= 8) x.stands += at;
    }
    if (now.paused) x.stood += frames;
    else if (now.waiting) x.waited += frames, x.waits += !x.now.waiting;
    else x.played += frames;
    // (A sound's place is often given just after its Play.)
    if (now.placed && !x.first.placed) x.first.placed = true, x.first.azimuth = now.azimuth, x.away[0] = x.away[1] = now.away;
    x.now = now;
    widen(x.volume, now.volume), widen(x.pitch, now.pitch);
    if (now.placed) widen(x.away, now.away);
    x.loudest = std::max(x.loudest, now.loudest);
}

void SoundLog::end(uint64_t at, uint32_t voice, const char* why) {
    const auto it = sounds_.find(voice);
    if (it == sounds_.end()) return;
    const Sound& x = it->second;
    if (file_) {
        const auto range = [](const int32_t (&r)[2]) { return r[0] == r[1] ? strf("%d", r[0]) : strf("%d..%d", r[0], r[1]); };
        const bool placed = x.first.placed || x.now.placed;
        std::fprintf(file_, "sound\t%.4f\t%.4f\t%08X\t%s\t%s\t%d\t%u\t%u\t%08X\t%u\t%d\t%s\t%s\t%s\t%s\t%s\t%.1f\t%.4f\t%.4f\t%u\t%.4f\t%s\t%.1f\t%s\n",
                     seconds(x.from), seconds(at), voice, x.s.kind.c_str(), x.s.name.empty() ? "?" : x.s.name.c_str(), x.s.category,
                     unsigned(x.s.channels), unsigned(x.s.rate), x.s.wave, unsigned(x.s.bytes), int(x.now.looping || x.first.looping),
                     range(x.volume).c_str(), range(x.pitch).c_str(), placed ? range(x.away).c_str() : "-",
                     placed ? strf("%.0f..%.0f", double(x.first.azimuth), double(x.now.azimuth)).c_str() : "-", x.s.bins.c_str(),
                     decibels(x.loudest), seconds(x.played), seconds(x.waited), unsigned(x.waits), seconds(x.stood), why, decibels(std::fabs(x.now.last)), x.stands.empty() ? "-" : x.stands.c_str());
    }
    sounds_.erase(it);
}

void SoundLog::note(uint64_t at, const std::string& what) {
    if (!file_) return;
    std::fprintf(file_, "note\t%.4f\t%s\n", seconds(at), what.c_str());
    std::fflush(file_);  // (a run ended from outside keeps what it has)
}

void SoundLog::close(uint64_t at) {
    while (!sounds_.empty()) end(at, sounds_.begin()->first, "still playing");
    if (file_) std::fclose(file_), file_ = nullptr;
}

}  // namespace qilin::host
