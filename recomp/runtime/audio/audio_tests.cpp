// Audio engine tests: voices over a fake guest memory, no device needed.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <limits>
#include <random>
#include <vector>

#include "audio.hpp"
#include "audio_math.hpp"
#include "../path.hpp"

using namespace qilin;

namespace {
int failures = 0;
#define CHECK(cond)                                                                      \
    do {                                                                                 \
        if (!(cond)) {                                                                   \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                  \
        }                                                                                \
    } while (0)
bool near(float a, float b, float eps = 1e-4f) { return std::fabs(a - b) <= eps; }
}  // namespace

int main() {
    std::vector<uint8_t> mem(0x10000, 0);
    // A voice's front left and right bins for n frames, interleaved. Its
    // gains settled first (an empty block), so a new voice's fade-in and a
    // changed volume's ramp (tested on their own below) don't show.
    auto stereo = [&](audio::Voice& v, uint32_t n) {
        audio::Bins b;
        b.clear(n);
        v.mix(mem.data(), mem.size(), b, 0);
        v.mix(mem.data(), mem.size(), b, n);
        std::vector<float> o(std::max<size_t>(16, 2 * size_t(n)), 0.0f);
        for (uint32_t i = 0; i < n; ++i) o[2 * i] = b.bin(audio::kFrontLeft)[i], o[2 * i + 1] = b.bin(audio::kFrontRight)[i];
        return o;
    };

    // Empty submix blocks do not form references into empty sample storage.
    {
        audio::Voice source, target;
        source.set_format(audio::Format{});
        const int16_t sample = 123;
        std::memcpy(mem.data() + 0x100, &sample, sizeof sample);
        source.set_data(0x100, sizeof sample);
        source.play(true);
        target.make_submix(2);
        source.mix_into(mem.data(), mem.size(), target, 0);
    }

    {
        // An empty loop cannot wrap interpolation's lookahead. The enclosing
        // play region still ends normally, with the position at its end.
        audio::Voice boundary;
        boundary.set_data(0, 8);
        boundary.pitch = 2048;
        boundary.set_loop_region(8, 0);
        boundary.play(true);
        (void)stereo(boundary, 4);
        CHECK(!boundary.playing() && boundary.position_bytes() == 8);

        boundary.set_data(0, 8);
        boundary.pitch = 0;
        boundary.set_loop_region(2, 4);
        boundary.play(true);
        (void)stereo(boundary, 3);
        CHECK(boundary.playing() && boundary.position_bytes() == 2);

        boundary.stop();
        boundary.set_play_region(0, 1);
        boundary.play(false);
        (void)stereo(boundary, 1);
        CHECK(!boundary.playing() && boundary.position_bytes() == 0);
    }

    // Sample data the guest points past the end of its memory: what is in
    // memory plays, the rest is silence (never a read past the end), and
    // the voice still ends where its data does.
    {
        audio::Voice tail;
        tail.set_format(audio::Format{});
        const int16_t last = 16384;
        std::memcpy(mem.data() + mem.size() - 2, &last, sizeof last);
        tail.set_data(uint32_t(mem.size() - 2), 8);  // four frames, three past the end
        tail.play(false);
        const auto o = stereo(tail, 6);
        CHECK(near(o[0], 0.5f) && o[2] == 0.0f && o[4] == 0.0f && o[6] == 0.0f && !tail.playing());
        mem[mem.size() - 2] = mem[mem.size() - 1] = 0;

        audio::Voice adpcm;
        adpcm.set_format(audio::Format{audio::Format::Codec::XboxAdpcm, 1, 48000, 4});
        adpcm.set_data(uint32_t(mem.size() - 20), 36);  // one block, 16 bytes of it past the end
        adpcm.play(false);
        const auto a = stereo(adpcm, 70);
        CHECK(std::all_of(a.begin(), a.end(), [](float x) { return x == 0.0f; }) && !adpcm.playing());
    }
    // A buffer with no data doesn't start; a play region starting past the
    // data's end stops at once at the end; a loop region past the end
    // doesn't loop: the voice plays to the end and stops.
    {
        const int16_t ramp[4] = {8192, 16384, -8192, -16384};
        std::memcpy(mem.data() + 0x200, ramp, sizeof ramp);
        audio::Voice edge;
        edge.set_format(audio::Format{});
        edge.set_data(0x200, 0);
        edge.play(true);
        CHECK(!edge.playing());
        edge.set_data(0x200, sizeof ramp);
        edge.set_play_region(100, 0);
        edge.play(false);
        (void)stereo(edge, 2);
        CHECK(!edge.playing() && edge.position_bytes() == sizeof ramp);
        edge.set_play_region(0, 0);
        edge.set_loop_region(100, 8);
        edge.play(true);
        const auto o = stereo(edge, 6);
        CHECK(near(o[0], 0.25f) && near(o[6], -0.5f) && o[8] == 0.0f && !edge.playing());
    }
    // 8-bit PCM is unsigned: 0x80 is silence, 0x00 full scale down, 0xFF a step short of up.
    {
        const uint8_t bytes[3] = {0x80, 0x00, 0xFF};
        std::memcpy(mem.data() + 0x300, bytes, sizeof bytes);
        audio::Voice eight;
        eight.set_format(audio::Format{audio::Format::Codec::Pcm, 1, 48000, 8});
        eight.set_data(0x300, sizeof bytes);
        eight.play(false);
        const auto o = stereo(eight, 3);
        CHECK(o[0] == 0.0f && o[2] == -1.0f && o[4] == 127.0f / 128.0f && o[5] == o[4]);
    }

    // A 16-bit mono PCM voice at 48 kHz: plays sample for sample to both
    // sides (default mix bins), then stops at the end of its data.
    const int16_t pcm[4] = {16384, -16384, 8192, 0};
    std::memcpy(mem.data() + 0x100, pcm, sizeof pcm);
    audio::Voice v;
    audio::Format f;
    v.set_format(f);
    CHECK(v.pitch == 0);
    v.set_data(0x100, sizeof pcm);
    v.play(false);
    std::vector<float> out(16, 0.0f);
    out = stereo(v, 8);
    CHECK(near(out[0], 0.5f) && near(out[1], 0.5f) && near(out[2], -0.5f) && near(out[4], 0.25f));
    CHECK(!v.playing() && near(out[8], 0.0f));

    // Volume in hundredths of a decibel: -600 is half amplitude (6.02 dB, near enough).
    out.assign(16, 0.0f);
    v.volume = -602;
    v.play(false);
    v.set_position(0);
    v.play(false);
    out = stereo(v, 1);
    CHECK(near(out[0], 0.25f, 1e-3f));
    v.volume = 0;
    // Headroom comes off the volume: 602 of it is the same half amplitude.
    v.headroom = 602;
    v.set_position(0);
    v.play(false);
    out = stereo(v, 1);
    CHECK(near(out[0], 0.25f, 1e-3f));
    v.headroom = 0;

    // A loop keeps it playing past the end; a 24 kHz voice plays at half speed.
    out.assign(16, 0.0f);
    v.set_position(0);
    v.play(true);
    out = stereo(v, 8);
    CHECK(v.playing() && v.looping() && near(out[8], 0.5f));
    v.stop();
    f.rate = 24000;
    v.set_format(f);
    CHECK(v.pitch == -4096);
    v.set_data(0x100, sizeof pcm);
    out.assign(16, 0.0f);
    v.play(false);
    out = stereo(v, 3);
    // Halfway between samples 0 and 1: the 8-point Lagrange weights at ½,
    // (−5, 49, −245, 1225, 1225, −245, 49, −5) / 2048, over 0, 0, 0, ½, −½, ¼, 0, 0.
    CHECK(near(out[0], 0.5f) && near(out[2], -245.0f / 2048 * 0.25f, 1e-6f) && near(out[4], -0.5f));

    // Mix bins: a voice sent only to the front right is silent on the left.
    f.rate = 48000;
    v.set_format(f);
    v.set_data(0x100, sizeof pcm);
    v.mix_bins = {{audio::kFrontRight, 0}};
    out.assign(16, 0.0f);
    v.play(false);
    out = stereo(v, 1);
    CHECK(near(out[0], 0.0f) && near(out[1], 0.5f));

    // An explicit empty route list leaves the voice playing silently.
    v.mix_bins.clear();
    v.mix_bins_explicit = true;
    v.set_position(0);
    v.play(false);
    out = stereo(v, 1);
    CHECK(near(out[0], 0.0f) && near(out[1], 0.0f) && v.position_bytes() > 0);

    // Xbox ADPCM: the header seeds the predictor; nibble 4 adds the step and
    // moves the index up 2 (steps 7, 9, 11 …).
    uint8_t block[36] = {};
    block[2] = 0;  // predictor 0, index 0
    std::memset(block + 4, 0x44, 32);
    int16_t dec[2][64];
    audio::decode_xbox_adpcm_block(block, 1, dec);
    CHECK(dec[0][0] == 7 && dec[0][1] == 17 && dec[0][2] == 29);
    CHECK((audio::Format{audio::Format::Codec::XboxAdpcm, 2, 44100, 4}.block_bytes() == 72));
    CHECK((audio::Format{audio::Format::Codec::XboxAdpcm, 1, 44100, 4}.bytes_to_frames(72) == 128));

    // A caller can refill a buffer in place while the cursor stays in one block.
    {
        constexpr uint32_t data = 0x700;
        const audio::Format format{audio::Format::Codec::XboxAdpcm, 2, 48000, 4};
        std::fill_n(mem.data() + data, format.block_bytes(), uint8_t{0});
        mem[data + 1] = mem[data + 5] = 0x40;
        audio::Voice voice;
        voice.set_format(format);
        voice.set_data(data, format.block_bytes());
        voice.play(true);
        auto o = stereo(voice, 1);
        CHECK(o[0] == 0.5f && o[1] == 0.5f);
        mem[data + 5] = 0xc0;
        o = stereo(voice, 1);
        CHECK(o[0] == 0.5f && o[1] == -0.5f);
        // A changed nibble must be noticed even if the header is unchanged.
        mem[data + 13] = 0x04;
        o = stereo(voice, 1);
        CHECK(o[0] == 0.5f && o[1] == float(-16384 + 7) / 32768.0f);
    }

    // Submixing: a mono voice into a stereo submix at -6.02 dB (half), and the
    // submix to the speakers at full volume, its channels to left and right.
    {
        audio::Voice src, sub;
        src.set_format(audio::Format{});
        src.set_data(0x100, sizeof pcm);
        src.volume = -602;
        src.play(false);
        sub.make_submix(2);
        sub.mix_bins = {{audio::kFrontLeft, 0}, {audio::kFrontRight, 0}};
        sub.play(true);
        CHECK(sub.submix() && sub.playing());
        sub.clear_input(4);
        src.mix_into(mem.data(), mem.size(), sub, 0);  // its gain settled: no fade-in
        src.mix_into(mem.data(), mem.size(), sub, 4);
        std::vector<float> o(8, 0.0f);
        o = stereo(sub, 4);
        CHECK(near(o[0], 0.25f, 1e-3f) && near(o[1], 0.25f, 1e-3f) && near(o[2], -0.25f, 1e-3f) && near(o[4], 0.125f, 1e-3f));
        sub.clear_input(4);  // nothing fed: silence
        std::vector<float> o2(8, 0.0f);
        o2 = stereo(sub, 4);
        CHECK(near(o2[0], 0.0f) && sub.playing());
    }

    // A stream: packets play back to back as one signal, complete in order,
    // starve (silence, still playing) when they run out and carry on with the
    // next; a discontinuity stops it at the end; a flush drops what's queued.
    {
        const int16_t a[3] = {16384, 16384, 16384}, b[2] = {-16384, -16384};
        std::memcpy(mem.data() + 0x400, a, sizeof a);
        std::memcpy(mem.data() + 0x500, b, sizeof b);
        audio::Voice s;
        s.set_format(audio::Format{});
        s.make_stream();
        CHECK(!s.playing());
        s.queue_packet(0x400, sizeof a, 1);
        s.queue_packet(0x500, sizeof b, 2);
        std::vector<float> o(16, 0.0f);
        o = stereo(s, 4);
        CHECK(near(o[0], 0.5f) && near(o[4], 0.5f) && near(o[6], -0.5f));  // the second packet follows at once
        auto done = s.take_completed();
        CHECK(done.size() == 1 && done[0].id == 1 && done[0].bytes == sizeof a);
        o.assign(16, 0.0f);
        o = stereo(s, 4);  // one frame left, then starved
        done = s.take_completed();
        CHECK(near(o[0], -0.5f) && near(o[2], 0.0f) && done.size() == 1 && done[0].id == 2);
        CHECK(s.playing() && s.starved());
        s.queue_packet(0x400, sizeof a, 3);  // carries on
        o.assign(16, 0.0f);
        o = stereo(s, 2);
        CHECK(near(o[0], 0.5f) && !s.starved());
        s.discontinuity();
        o.assign(16, 0.0f);
        o = stereo(s, 4);
        CHECK(!s.playing() && s.take_completed().size() == 1);
        s.queue_packet(0x400, sizeof a, 4);
        s.queue_packet(0x500, sizeof b, 5);
        o.assign(16, 0.0f);
        o = stereo(s, 1);
        const auto flushed = s.flush();
        CHECK(flushed.size() == 2 && flushed[0].id == 4 && flushed[0].bytes == 2 && flushed[1].bytes == 0 && !s.playing());
    }

    // A high-pitch stream waits at the packet boundary when it starves.
    {
        const int16_t a[] = {16384, 16384, 16384}, b[] = {-16384, 0};
        std::memcpy(mem.data() + 0x400, a, sizeof a);
        std::memcpy(mem.data() + 0x500, b, sizeof b);
        audio::Voice stream;
        stream.make_stream();
        stream.pitch = 4096;
        stream.queue_packet(0x400, sizeof a, 1);
        const auto first = stereo(stream, 4);
        const auto done = stream.take_completed();
        CHECK(first[0] == 0.5f && first[2] == 0.5f && first[4] == 0 && stream.starved());
        CHECK(done.size() == 1 && done[0].id == 1 && done[0].bytes == sizeof a);
        stream.queue_packet(0x500, sizeof b, 2);
        CHECK(stereo(stream, 1)[0] == -0.5f);
    }

    // A drained PCM stream can change to ADPCM on a non-block-aligned
    // cursor. Predictor changes at the packet-local boundary.
    {
        constexpr uint32_t data = 0x680;
        const audio::Format adpcm{audio::Format::Codec::XboxAdpcm, 1, 48000, 4};
        const uint32_t bytes = adpcm.block_bytes();
        std::fill_n(mem.data() + data, 2 * bytes, uint8_t{0});
        mem[data + 1] = 0x40;
        mem[data + bytes + 1] = 0xc0;
        audio::Voice stream;
        stream.make_stream();
        stream.queue_packet(0x400, 2, 1);
        stereo(stream, 1);
        CHECK(stream.take_completed().size() == 1);
        stream.set_format(adpcm);
        stream.queue_packet(data, 2 * bytes, 2);
        const auto mixed = stereo(stream, 128);
        CHECK(mixed[0] == 0.5f && mixed[2 * 63] == 0.5f);
        CHECK(mixed[2 * 64] == -0.5f && mixed[2 * 127] == -0.5f);
        const auto done = stream.take_completed();
        CHECK(done.size() == 1 && done[0].id == 2 && done[0].bytes == 2 * bytes);
    }

    // A flush drops interpolation history, and reinitializing the stream at
    // logical block zero must not reuse the previous packet's ADPCM decode.
    {
        constexpr uint32_t data = 0x780;
        const audio::Format format{audio::Format::Codec::XboxAdpcm, 1, 24000, 4};
        std::fill_n(mem.data() + data, format.block_bytes(), uint8_t{0});
        mem[data + 1] = 0x40;
        audio::Voice stream;
        stream.set_format(format);
        stream.make_stream();
        stream.queue_packet(data, format.block_bytes(), 1);
        CHECK(stereo(stream, 126)[124] == 0.5f);
        CHECK(stream.flush().size() == 1);
        mem[data + 1] = 0xc0;
        stream.queue_packet(data, format.block_bytes(), 2);
        audio::Voice fresh;
        fresh.set_format(format);
        fresh.make_stream();
        fresh.queue_packet(data, format.block_bytes(), 2);
        CHECK(stereo(stream, 12) == stereo(fresh, 12));

        mem[data + 1] = 0x40;
        fresh.make_stream();
        fresh.queue_packet(data, format.block_bytes(), 3);
        CHECK(stereo(fresh, 1)[0] == 0.5f);
    }

    // Extreme guest pitch and Doppler values stay in the APU's pitch range.
    {
        constexpr uint32_t data = 0x2000;
        const std::vector<int16_t> samples(4096, 16384);
        std::memcpy(mem.data() + data, samples.data(), samples.size() * sizeof(samples[0]));
        auto run_pitch = [&](int32_t pitch, int32_t doppler) {
            audio::Voice voice;
            voice.set_data(data, uint32_t(samples.size() * sizeof(samples[0])));
            voice.pitch = pitch;
            voice.three_d.active = true;
            voice.three_d.pitch_offset = doppler;
            voice.play(false);
            const auto mixed = stereo(voice, 12);
            return std::pair(mixed, voice.position_bytes());
        };
        const auto high = run_pitch(INT16_MAX, 0);
        const auto low = run_pitch(INT16_MIN, 0);
        CHECK(high.first[0] == 0.5f && high.second > 6000 && high.second < 6144);
        CHECK(low.first[0] == 0.5f && low.second == 0);
        CHECK(run_pitch(INT32_MAX, INT32_MAX) == high);
        CHECK(run_pitch(INT32_MIN, INT32_MIN) == low);
    }

    // The envelope: attack rises linearly from the start; the release, in
    // units of 512 frames, falls as measured on a retail console, then the
    // voice stops.
    {
        std::vector<int16_t> dc(4096, 16384);
        std::memcpy(mem.data() + 0x1000, dc.data(), dc.size() * 2);
        audio::Voice e;
        e.set_format(audio::Format{});
        e.set_data(0x1000, uint32_t(dc.size() * 2));
        audio::Envelope env;
        env.mode = 1, env.attack = 1, env.release = 1, env.sustain = 255;
        e.set_envelope(env);
        e.play(true);
        auto o = stereo(e, 512);
        CHECK(near(o[0], 0.5f / 512.0f, 1e-4f) && near(o[2 * 255], 0.25f, 1e-3f) && near(o[2 * 511], 0.5f, 1e-3f));
        o = stereo(e, 8);
        CHECK(near(o[0], 0.5f, 1e-3f));  // hold, decay to the full sustain
        e.release();
        // From full (2040 of 2048) by e^(-1/2) every 32 frames, the gain moving
        // over them, then from 11 of them a line to nothing at 15.
        o = stereo(e, 256);
        CHECK(e.playing() && o[0] == 0.5f && o[2 * 32] == 0.5f * 2040 / 2048 && o[2 * 64] == 0.5f * 1237 / 2048);
        CHECK(o[2 * 48] == 0.25f * (2040 + 1237) / 2048 && o[2 * 128] == 0.5f * 455 / 2048);
        o = stereo(e, 300);
        CHECK(o[2 * (384 - 256)] == 0.5f * 8 / 2048 && o[2 * (478 - 256)] > 0.0f && o[2 * (480 - 256)] == 0.0f);
        CHECK(!e.playing() && near(o[2 * 299], 0.0f));
        // The decay the same way: e^(-1/2R) every 32 frames.
        audio::Voice fall;
        fall.set_format(audio::Format{});
        fall.set_data(0x1000, uint32_t(dc.size() * 2));
        audio::Envelope decay;
        decay.mode = 3, decay.decay = 2, decay.sustain = 0;
        fall.set_envelope(decay);
        fall.play(true);
        o = stereo(fall, 640);
        CHECK(near(o[2 * 127], 0.5f * std::exp(-1.0f), 1e-5f) && near(o[2 * 511], 0.5f * std::exp(-4.0f), 1e-5f));
        // Without an envelope a release is a stop.
        audio::Voice q;
        q.set_format(audio::Format{});
        q.set_data(0x1000, uint32_t(dc.size() * 2));
        q.play(true);
        q.release();
        CHECK(!q.playing());

        audio::Voice stream;
        stream.set_envelope(env);
        stream.make_stream();
        stream.queue_packet(0x1000, 4096 * 2, 1);
        stereo(stream, 600);
        stream.release();
        stereo(stream, 1000);
        CHECK(!stream.playing() && stream.take_completed().empty());
        const auto remainder = stream.flush();
        CHECK(remainder.size() == 1 && remainder[0].id == 1 && remainder[0].bytes == (600 + 480) * 2);

        // A paused stream's envelope waits with it (Pause(2) until
        // SynchPlayback): the attack starts when it's resumed (it ran on in
        // silence, and the stream came in at full level). A release still
        // runs out while paused, so a stop with the envelope ends.
        audio::Voice held;
        held.set_envelope(env);
        held.make_stream();
        held.queue_packet(0x1000, 4096 * 2, 1);
        held.pause(true);
        stereo(held, 1000);
        CHECK(held.playing() && held.position_bytes() == 0);
        held.pause(false);
        o = stereo(held, 4);
        CHECK(near(o[0], 0.5f / 512.0f, 1e-4f));
        stereo(held, 600);
        held.release();
        held.pause(true);
        stereo(held, 1000);
        CHECK(!held.playing());
    }

    // Only the delay's bounded magnitude goes into the HRTF history index.
    {
        auto delayed = [&](int32_t delay) {
            audio::Voice voice;
            voice.set_data(0x1000, 4096 * 2);
            voice.three_d.active = voice.three_d.hrtf = true;
            voice.three_d.itd = delay;
            voice.three_d.taps[0][0] = voice.three_d.taps[1][0] = 0x70;
            voice.play(false);
            return stereo(voice, 100);
        };
        CHECK(delayed(INT32_MIN) == delayed(-63));
        CHECK(delayed(INT32_MAX) == delayed(63));
    }

    // The DLS2 filter: a low cutoff passes DC (unity) and stops a tone at
    // the Nyquist frequency; a cutoff code of 0 (8 kHz) less so.
    {
        std::vector<int16_t> alt(2048);
        for (size_t i = 0; i < alt.size(); ++i) alt[i] = i & 1 ? -16384 : 16384;
        std::memcpy(mem.data() + 0x3000, alt.data(), alt.size() * 2);
        audio::Voice lp;
        lp.set_format(audio::Format{});
        lp.set_data(0x3000, uint32_t(alt.size() * 2));
        audio::Filter flt;
        flt.mode = 1;
        flt.coefficients[0] = uint32_t(uint16_t(int16_t(std::lround(4096.0 * std::log2(2.0 * std::sin(3.14159265 * 500.0 / 48000.0))))));
        flt.coefficients[1] = 0xFFFF;  // no resonance
        lp.set_filter(flt);
        lp.play(true);
        auto o = stereo(lp, 1024);
        float peak = 0;
        for (uint32_t i = 512; i < 1024; ++i) peak = std::max(peak, std::fabs(o[2 * i]));
        CHECK(peak < 0.005f);
    }

    // A 3D voice as DirectSound routes one (bins XtlkFL, XtlkBL, XtlkFR,
    // XtlkBR, centre, I3DL2, LFE): the left ear on routes 0-1, the right on
    // 2-3, each through its taps as written (0x40 is 1/16, 0x7F 31/32);
    // the I3DL2 filters' direct path on the others but 5, the room path on 5;
    // per-bin offsets (the back left 20 dB down here). An impulse through
    // a = 0x2000 (direct) gives 0.875, then × 0.125 a sample; a = 0xC000
    // (room) 0.25, then × 0.75 (the console's own figures).
    {
        const int16_t imp[4] = {16384, 0, 0, 0};
        std::memcpy(mem.data() + 0x200, imp, sizeof imp);
        audio::Voice d;
        d.set_format(audio::Format{});
        d.set_data(0x200, sizeof imp);
        d.mix_bins = {{audio::kXtlkFrontLeft, 0}, {audio::kXtlkBackLeft, 0}, {audio::kXtlkFrontRight, 0}, {audio::kXtlkBackRight, 0},
                      {audio::kFrontCenter, 0}, {audio::kI3dl2, 0}, {audio::kLowFrequency, 0}};
        d.three_d.active = true;
        d.three_d.hrtf = true;
        d.three_d.taps[0][0] = 0x40;  // left: 1/16, at once
        d.three_d.taps[1][2] = 0x7F;  // right: 31/32, two samples later
        d.three_d.fcb_set = true;
        d.three_d.fcb = 0xC000u << 16 | 0x2000u;
        d.three_d.bin_offset[audio::kXtlkBackLeft] = -2000;
        d.play(false);
        audio::Bins b;
        b.clear(4);
        d.mix(mem.data(), mem.size(), b, 0);  // settled: no fade-in
        d.mix(mem.data(), mem.size(), b, 4);
        const float direct0 = 0.5f * 0.875f, direct1 = direct0 * 0.125f;
        CHECK(near(b.bin(audio::kFrontCenter)[0], direct0, 1e-5f) && near(b.bin(audio::kFrontCenter)[1], direct1, 1e-5f));
        CHECK(near(b.bin(audio::kI3dl2)[0], 0.125f, 1e-5f) && near(b.bin(audio::kI3dl2)[1], 0.09375f, 1e-5f));
        CHECK(near(b.bin(audio::kLowFrequency)[0], direct0, 1e-5f));  // route 6: the direct path
        CHECK(near(b.bin(audio::kXtlkFrontLeft)[0], direct0 / 16, 1e-5f) && near(b.bin(audio::kXtlkFrontLeft)[1], direct1 / 16, 1e-5f));
        CHECK(near(b.bin(audio::kXtlkBackLeft)[0], direct0 / 16 * 0.1f, 2e-4f));
        CHECK(near(b.bin(audio::kXtlkFrontRight)[0], 0.0f) && near(b.bin(audio::kXtlkFrontRight)[2], direct0 * 31 / 32, 1e-5f));
        CHECK(near(b.bin(audio::kXtlkBackRight)[2], direct0 * 31 / 32, 1e-5f));
    }

    // The hardware's own numbers. Taps: sign and magnitude, 3-bit exponent,
    // 4-bit mantissa. Attenuation: 0 unity; past 48 dB a straight line to
    // silence at 63 dB (0xF00 12/16384, 0xF80 4, 0xFB0 1, 0xFC0 0).
    CHECK(audio::hrtf_tap(0x01) == 1.0f / 2048 && audio::hrtf_tap(0x20) == 1.0f / 64 && audio::hrtf_tap(0x40) == 1.0f / 16);
    CHECK(audio::hrtf_tap(0x7F) == 31.0f / 32 && audio::hrtf_tap(0x81) == -1.0f / 2048 && audio::hrtf_tap(0xC0) == -1.0f / 16);
    CHECK(audio::attenuation_gain(0) == 16384 && audio::attenuation_gain(0xF00) == 12 && audio::attenuation_gain(0xF80) == 4);
    CHECK(audio::attenuation_gain(0xFB0) == 1 && audio::attenuation_gain(0xFC0) == 0 && audio::attenuation_gain(0xFFF) == 0);
    CHECK(audio::attenuation_gain(6 * 64) == 2052 * 4);  // 6 dB: floor(4095 · 10^(−6/20)) = 2052

    // A new voice fades in from silence over its first 32 samples (the
    // console: 0, ¼, ½, ¾ and 31/32 of the way at samples 0, 8, 16, 24, 31);
    // a changed volume moves the same way, from the last block's gain.
    {
        std::vector<int16_t> dc(256, 16384);
        std::memcpy(mem.data() + 0x5000, dc.data(), dc.size() * 2);
        audio::Voice r;
        r.set_format(audio::Format{});
        r.set_data(0x5000, uint32_t(dc.size() * 2));
        r.play(true);
        audio::Bins b;
        b.clear(40);
        r.mix(mem.data(), mem.size(), b, 40);
        const float* l = b.bin(audio::kFrontLeft);
        CHECK(l[0] == 0.0f && near(l[8], 0.125f) && near(l[16], 0.25f) && near(l[24], 0.375f) && near(l[31], 0.5f * 31 / 32) && near(l[32], 0.5f));
        r.volume = -10000;
        b.clear(40);
        r.mix(mem.data(), mem.size(), b, 40);
        CHECK(near(l[0], 0.5f) && near(b.bin(audio::kFrontLeft)[16], 0.25f) && b.bin(audio::kFrontLeft)[32] == 0.0f);

        // A gain ramp spans short mix blocks and is retargeted from its current gain.
        const auto voice = [&] {
            audio::Voice new_voice;
            new_voice.set_format(audio::Format{});
            new_voice.set_data(0x5000, uint32_t(dc.size() * 2));
            new_voice.play(true);
            return new_voice;
        };
        const auto append = [&](audio::Voice& mix_voice, std::vector<float>& output, uint32_t frames) {
            audio::Bins mixed_bins;
            mixed_bins.clear(frames);
            mix_voice.mix(mem.data(), mem.size(), mixed_bins, frames);
            const float* left = mixed_bins.bin(audio::kFrontLeft);
            output.insert(output.end(), left, left + frames);
        };
        audio::Voice full = voice(), split = voice(), retarget = voice();
        std::vector<float> full_output, split_output, retarget_output;
        append(full, full_output, 40);
        append(split, split_output, 1);
        append(split, split_output, 9);
        append(split, split_output, 30);
        full.volume = split.volume = -10000;
        append(full, full_output, 40);
        append(split, split_output, 11);
        append(split, split_output, 29);
        CHECK(split_output == full_output);

        append(retarget, retarget_output, 11);
        retarget.volume = -10000;
        append(retarget, retarget_output, 40);
        CHECK(retarget_output[11] == 0.5f * 11 / 32);
        CHECK(retarget_output[27] == 0.5f * retarget_output[11]);
        CHECK(retarget_output[43] == 0.0f);
    }

    // The same into a submix: a new voice fades in, and a changed volume
    // moves over 32 samples (each was a step, on every 3D sound).
    {
        std::vector<int16_t> dc(256, 16384);
        std::memcpy(mem.data() + 0x5000, dc.data(), dc.size() * 2);
        audio::Voice src, sub;
        src.set_format(audio::Format{});
        src.set_data(0x5000, uint32_t(dc.size() * 2));
        src.play(true);
        sub.make_submix(1);
        sub.mix_bins = {{audio::kFrontLeft, 0}};
        audio::Bins b;
        const auto mixed_block = [&](uint32_t n) {
            b.clear(n);
            sub.mix(mem.data(), mem.size(), b, 0);  // the submix's own gain settled
            sub.clear_input(n);
            src.mix(mem.data(), mem.size(), b, n, &sub);
            b.clear(n);
            sub.mix(mem.data(), mem.size(), b, n);
            return b.bin(audio::kFrontLeft);
        };
        const float* l = mixed_block(40);
        CHECK(l[0] == 0.0f && near(l[16], 0.25f) && near(l[32], 0.5f));
        src.volume = -10000;
        l = mixed_block(40);
        CHECK(near(l[0], 0.5f) && near(l[16], 0.25f) && l[32] == 0.0f);
        // Its distance (its own 3D data's) counts as its volume does: 6 dB
        // off, then out of earshot, then without 3D data as before.
        src.volume = 0;
        src.three_d.active = true;
        src.three_d.base = -602;
        CHECK(near(mixed_block(40)[39], 0.25f));
        src.three_d.base = audio::kVolumeMin;
        CHECK(mixed_block(40)[39] == 0.0f);
        src.three_d.active = false;
        CHECK(near(mixed_block(40)[39], 0.5f));
    }

    // A movie's stereo in Bink's six speakers, played on two and on four: the
    // left on the left alone, once, with nothing in the centre.
    {
        std::vector<int16_t> left(512);
        for (size_t i = 0; i < left.size(); i += 2) left[i] = 16384;
        std::memcpy(mem.data() + 0x5000, left.data(), left.size() * 2);
        const std::vector<audio::MixBinVolume> six = {{0, 0}, {1, 0}, {2, 0}, {3, 0}, {4, 0}, {5, 0}};
        CHECK(audio::movie_bins(six, 6).size() == 6);
        for (const uint32_t speakers : {2u, 4u}) {
            audio::Format both;
            both.channels = 2;
            audio::Voice movie;
            movie.set_format(both);
            movie.set_data(0x5000, uint32_t(left.size() * 2));
            movie.mix_bins = audio::movie_bins(six, speakers);
            movie.play(true);
            audio::Bins b;
            b.clear(64);
            movie.mix(mem.data(), mem.size(), b, 64);
            CHECK(near(b.bin(audio::kFrontLeft)[63], 0.5f) && b.bin(audio::kFrontRight)[63] == 0.0f);
            CHECK(b.bin(audio::kFrontCenter)[63] == 0.0f && b.bin(audio::kLowFrequency)[63] == 0.0f);
            CHECK(near(b.bin(audio::kBackLeft)[63], speakers == 4 ? 0.5f : 0.0f) && b.bin(audio::kBackRight)[63] == 0.0f);
        }
    }

    // ... and in mono on six: the front pair is all that plays there, so a
    // movie's bins are those of two speakers (dsound.cpp's movie_speakers).
    // With all six the left came out 4.6 dB louder than the right.
    {
        const std::vector<audio::MixBinVolume> six = {{0, 0}, {1, 0}, {2, 0}, {3, 0}, {4, 0}, {5, 0}};
        const auto heard = [&](uint32_t bins_for, uint32_t side) {
            std::vector<int16_t> one(1024);
            for (size_t i = side; i < one.size(); i += 2) one[i] = 8192;
            std::memcpy(mem.data() + 0x5000, one.data(), one.size() * 2);
            audio::Format both;
            both.channels = 2;
            audio::Voice movie;
            movie.set_format(both);
            movie.set_data(0x5000, uint32_t(one.size() * 2));
            movie.mix_bins = audio::movie_bins(six, bins_for);
            movie.play(true);
            audio::Bins b;
            b.clear(512);
            movie.mix(mem.data(), mem.size(), b, 512);
            std::vector<float> played(512 * 6);
            for (uint32_t i = 0; i < 512; ++i)
                for (uint32_t k = 0; k < 6; ++k) played[i * 6 + k] = b.bin(k)[i];
            audio::FinishOptions o;
            o.mono = true;
            audio::Finish finish;
            finish.set(o);
            finish.process(played.data(), 6, 512);
            CHECK(played[511 * 6] == played[511 * 6 + 1]);
            return played[511 * 6];
        };
        CHECK(near(heard(2, 0), 0.125f) && near(heard(2, 1), 0.125f));
        CHECK(heard(6, 0) > 1.6f * heard(6, 1));
    }

    // A 3D voice's filter moves from the last one over 32 samples when its
    // angles change, whatever the block sizes, and a voice started again
    // plays nothing of the sound before.
    {
        std::vector<int16_t> dc(512, 16384);
        std::memcpy(mem.data() + 0x5000, dc.data(), dc.size() * 2);
        std::memset(mem.data() + 0x5800, 0, 512);
        const auto start = [&] {
            audio::Voice voice;
            voice.set_format(audio::Format{});
            voice.set_data(0x5000, uint32_t(dc.size() * 2));
            voice.mix_bins = {{audio::kFrontLeft, 0}};
            voice.three_d.active = voice.three_d.hrtf = true;
            voice.three_d.taps[0][0] = voice.three_d.taps[1][0] = 0x70;  // 1/2
            voice.play(true);
            return voice;
        };
        const auto left = [&](audio::Voice& voice, std::initializer_list<uint32_t> sizes) {
            std::vector<float> o;
            for (const uint32_t n : sizes) {
                audio::Bins b;
                b.clear(n);
                voice.mix(mem.data(), mem.size(), b, n);
                o.insert(o.end(), b.bin(audio::kFrontLeft), b.bin(audio::kFrontLeft) + n);
            }
            return o;
        };
        audio::Voice whole = start(), pieces = start();
        (void)left(whole, {128});
        (void)left(pieces, {128});
        for (audio::Voice* voice : {&whole, &pieces}) voice->three_d.taps[0][0] = 0x60;  // 1/4
        const auto a = left(whole, {64}), p = left(pieces, {5, 20, 39});
        const float before = a[0], after = a[63];
        CHECK(before > 0 && near(after, before / 2, 1e-5f) && near(a[16], before * 0.75f, 1e-5f) && near(a[31], after, before / 32));
        CHECK(std::equal(a.begin(), a.end(), p.begin(), [](float x, float y) { return near(x, y, 1e-6f); }));

        whole.stop();
        whole.set_data(0x5800, 512);  // silence
        whole.three_d.taps[0][0] = 0, whole.three_d.taps[0][30] = 0x70;
        whole.play(true);
        const auto quiet = left(whole, {128});
        CHECK(std::all_of(quiet.begin(), quiet.end(), [](float x) { return x == 0.0f; }));
    }

    // The parametric EQ (mode 2, mono: FCB): the state-variable filter as a
    // peaking EQ, y = x + G·q·band. DC passes as it is; a tone at the
    // centre frequency comes out (1 + G) times as loud (G = gain / 8192: 1 here).
    {
        std::vector<int16_t> tone(4800);
        for (size_t i = 0; i < tone.size(); ++i) tone[i] = int16_t(std::lround(8192.0 * std::sin(2.0 * 3.14159265358979 * 1000.0 * double(i) / 48000.0)));
        std::memcpy(mem.data() + 0x6000, tone.data(), tone.size() * 2);
        std::vector<int16_t> dc(1024, 8192);
        std::memcpy(mem.data() + 0x9000, dc.data(), dc.size() * 2);
        audio::Filter flt;
        flt.mode = 2;
        flt.q = 2;  // q = 1/4
        flt.coefficients[2] = uint32_t(uint16_t(int16_t(std::lround(4096.0 * std::log2(2.0 * std::sin(3.14159265358979 * 1000.0 / 48000.0))))));
        flt.coefficients[3] = 8192;
        audio::Voice t;
        t.set_format(audio::Format{});
        t.set_data(0x6000, uint32_t(tone.size() * 2));
        t.set_filter(flt);
        t.play(true);
        auto o = stereo(t, 4800);
        float peak = 0;
        for (uint32_t i = 2400; i < 4800; ++i) peak = std::max(peak, std::fabs(o[2 * i]));
        CHECK(near(peak, 0.5f, 0.03f));  // 0.25 doubled
        audio::Voice z;
        z.set_format(audio::Format{});
        z.set_data(0x9000, uint32_t(dc.size() * 2));
        z.set_filter(flt);
        z.play(true);
        o = stereo(z, 1024);
        CHECK(near(o[2 * 1023], 0.25f, 1e-3f));
    }

    // Repeated and changed filter frequencies retain the same state and
    // samples as direct coefficient conversion, including gain/Q changes.
    {
        constexpr uint32_t address = 0x9000;
        const int16_t dc = 8192;
        for (uint32_t i = 0; i < 64; ++i) std::memcpy(mem.data() + address + i * 2, &dc, sizeof dc);
        for (uint32_t mode : {1u, 2u}) {
            audio::Voice voice;
            voice.set_format(audio::Format{});
            voice.set_data(address, 128);
            voice.play(true);
            audio::Svf reference;
            uint32_t pass = 0;
            for (int16_t fc : {int16_t(-16000), int16_t(-12000), int16_t(-12000), int16_t(-16000)}) {
                audio::Filter filter;
                filter.mode = mode;
                filter.q = pass & 1;
                const uint32_t first = mode == 1 ? 0 : 2;
                filter.coefficients[first] = uint16_t(fc);
                filter.coefficients[first + 1] = pass & 1 ? 8192 : 16384;
                voice.set_filter(filter);
                const auto samples = stereo(voice, 64);
                const double frequency = audio::Svf::frequency(uint16_t(fc));
                const double q = std::ldexp(1.0, -int(filter.q));
                for (uint32_t i = 0; i < 64; ++i) {
                    float expected;
                    if (mode == 1) {
                        reference.step(0.25, frequency, double(filter.coefficients[1]) / 32768.0);
                        expected = float(reference.low);
                    } else {
                        reference.step(0.25, frequency, q);
                        const double value = 0.25 + double(filter.coefficients[3]) / 8192.0 * q * reference.band;
                        expected = float(std::floor(value * 134217728.0 + 0.5) / 134217728.0);
                    }
                    CHECK(samples[2 * i] == expected && samples[2 * i + 1] == expected);
                }
                ++pass;
            }
        }
    }

    // The reverb: off at the room's minimum; on, an impulse into the I3DL2
    // bin comes out of all four speaker bins after the reflections delay,
    // and decays.
    {
        audio::I3dl2Reverb r;
        audio::I3dl2Params p;
        r.set(p);
        CHECK(!r.on());
        p.room = -1000, p.room_hf = -100, p.decay_time = 1.49f, p.decay_hf_ratio = 0.83f, p.reflections = -2602;
        p.reflections_delay = 0.007f, p.reverb = 200, p.reverb_delay = 0.011f;
        r.set(p);
        CHECK(r.on());
        audio::Bins b;
        b.clear(48000);
        b.bin(audio::kI3dl2)[0] = 1.0f;
        r.process(b);
        float early = 0, tail = 0, late_tail = 0;
        for (uint32_t i = 0; i < 300; ++i) early += std::fabs(b.bin(audio::kFrontLeft)[i]);
        for (uint32_t i = 2400; i < 9600; ++i) tail += std::fabs(b.bin(audio::kBackRight)[i]);
        for (uint32_t i = 40000; i < 47200; ++i) late_tail += std::fabs(b.bin(audio::kBackRight)[i]);
        CHECK(early == 0.0f);  // nothing before 7 ms
        CHECK(tail > 0.01f && late_tail < tail * 0.1f);
        bool finite = true;
        for (uint32_t k = 0; k < audio::kMixBinCount; ++k)
            for (uint32_t i = 0; i < 48000; ++i) finite &= std::isfinite(b.bin(k)[i]);
        CHECK(finite);
    }

    // Saturation at the mix bins' 24-bit full scale; the stereo fold's
    // limiter: below full scale, the signal sample for sample, 72 frames
    // (1.5 ms) late; above, nothing out of [−1, 1], and full gain again after.
    {
        audio::Bins b;
        b.clear(4);
        b.bin(0)[0] = 1.5f, b.bin(0)[1] = -2.0f, b.bin(0)[2] = 0.25f, b.bin(5)[3] = 1.0f;
        audio::saturate(b, 0, audio::kMixBinCount);
        CHECK(b.bin(0)[0] == 1.0f - 1.0f / 8388608.0f && b.bin(0)[1] == -1.0f && b.bin(0)[2] == 0.25f && b.bin(5)[3] < 1.0f);

        audio::Limiter lim;
        std::vector<float> x(2 * 48000);
        for (size_t i = 0; i < 48000; ++i) x[2 * i] = 0.9f * float(std::sin(0.01 * double(i))), x[2 * i + 1] = -x[2 * i];
        std::vector<float> y = x;
        lim.process(y.data(), 48000);
        bool same = true;
        for (size_t i = 72; i < 48000; ++i) same &= y[2 * i] == x[2 * (i - 72)] && y[2 * i + 1] == x[2 * (i - 72) + 1];
        CHECK(same);
        // A burst to 1.6 among quiet: held to full scale, and back to unity after it.
        std::vector<float> z(2 * 48000, 0.0f);
        for (size_t i = 0; i < 48000; ++i) z[2 * i] = z[2 * i + 1] = (i >= 2000 && i < 2400 ? 1.6f : 0.5f) * float(std::sin(0.05 * double(i)));
        std::vector<float> zin = z;
        audio::Limiter lim2;
        lim2.process(z.data(), 48000);
        float most = 0;
        for (float s : z) most = std::max(most, std::fabs(s));
        CHECK(most <= 1.0f && most > 0.99f);
        CHECK(z[2 * 47999] == zin[2 * (47999 - 72)]);  // recovered (the release: 50 ms, unity within 10^-5 after about 0.5 s)
        audio::Limiter clean;
        std::vector<float> invalid(200, 0);
        invalid[0] = std::numeric_limits<float>::quiet_NaN();
        invalid[1] = std::numeric_limits<float>::infinity();
        invalid[2] = 0.75f;
        clean.process(invalid.data(), 100);
        CHECK(invalid[144] == 0 && invalid[145] == 0 && invalid[146] == 0.75f);
    }

    // The filter at its unstable corner (the top of its range, damping
    // 2): bounded, never infinite; and a NaN in a bin comes out as silence.
    {
        audio::Svf svf;
        const double top = audio::Svf::frequency(0);
        bool finite = true;
        for (int i = 0; i < 48000; ++i) svf.step(i % 2 ? 0.5 : -0.5, top, 65535.0 / 32768.0), finite &= std::isfinite(svf.low) && std::fabs(svf.low) <= 16.0;
        CHECK(finite);
        audio::Bins b;
        b.clear(2);
        b.bin(0)[0] = std::nanf(""), b.bin(0)[1] = INFINITY;
        audio::saturate(b, 0, 1);
        CHECK(b.bin(0)[0] == 0.0f && b.bin(0)[1] < 1.0f);
    }

    // WAV captures: sizes stay valid while open; failures latch; conversion
    // handles non-finite samples without passing NaN to lround().
    {
        namespace fs = std::filesystem;
        const auto temp = fs::temp_directory_path();
        std::random_device random;
        fs::path dir;
        for (int attempt = 0; attempt < 16 && dir.empty(); ++attempt) {
            auto candidate = temp / fs::path(u8"qilin-wav-é-保存-");
            candidate += std::to_string(random());
            if (fs::create_directory(candidate)) dir = candidate;
        }
        CHECK(!dir.empty());
        if (dir.empty()) return 1;
        auto u32 = [](const fs::path& path, size_t at) {
            std::ifstream file(path, std::ios::binary);
            file.seekg(std::streamoff(at));
            uint8_t bytes[4]{}; file.read(reinterpret_cast<char*>(bytes), 4);
            return uint32_t(bytes[0]) | (uint32_t(bytes[1]) << 8) | (uint32_t(bytes[2]) << 16) | (uint32_t(bytes[3]) << 24);
        };
        const auto path = dir / "capture.wav";
        audio::WavWriter wav(utf8_path(path));
        CHECK(wav.ok() && fs::file_size(path) == 44 && u32(path, 4) == 36 && u32(path, 40) == 0);
        const float special[] = {1, -1, std::nanf(""), INFINITY, -INFINITY, 0.5f, 0, 0};
        CHECK(wav.write(special, 4));
        std::vector<float> silence(audio::kOutputRate, 0.0f);
        CHECK(wav.write(silence.data(), audio::kOutputRate / 2));
        CHECK(u32(path, 40) == (4 + audio::kOutputRate / 2) * 4);
        CHECK(wav.close() && wav.close() && !wav.ok());
        CHECK(fs::file_size(path) == 44 + (4 + audio::kOutputRate / 2) * 4);
        CHECK(u32(path, 44) == 0x80017fffu); // +1, -1
        CHECK(u32(path, 48) == 0x7fff0000u); // NaN -> silence, +infinity -> maximum
        CHECK(u32(path, 52) == 0x40008001u); // -infinity -> minimum, +0.5
        CHECK(!wav.write(special, 1));
        audio::WavWriter limit(utf8_path(dir / "limit.wav"));
        CHECK(!limit.write(nullptr, UINT32_MAX)); // reject before reading/allocating samples
        CHECK(!limit.close() && !limit.error().empty());
        CHECK(fs::file_size(dir / "limit.wav") == 44 && u32(dir / "limit.wav", 40) == 0);
        audio::WavWriter missing(utf8_path(dir / "missing" / "file.wav"));
        CHECK(!missing.ok() && !missing.close());
#ifndef _WIN32
        if (fs::exists("/dev/full")) {
            audio::WavWriter full("/dev/full");
            CHECK(!full.ok() && !full.write(special, 4) && !full.close());
        }
#endif
        fs::remove_all(dir);
    }

    // The maths (audio_math.hpp), the same bits on every platform: exact
    // values (mpmath's, correctly rounded) and, loosely, the C library's.
    {
        namespace am = audio::math;
        CHECK(am::exp2(0.5) == 0x1.6a09e667f3bcdp+0 && am::exp2(-3.0) == 0.125 && am::exp2(10.0) == 1024.0 && am::exp2(0.0) == 1.0);
        CHECK(std::isinf(am::exp2(1024.0)) && am::exp2(-2000.0) == 0.0 && std::isnan(am::exp2(std::nan(""))));
        const double largest_finite_input = std::nextafter(1024.0, 0.0);
        CHECK(std::isfinite(am::exp2(largest_finite_input)));
        CHECK(am::exp2(1024.0, largest_finite_input - 1024.0) == am::exp2(largest_finite_input));
        CHECK(std::abs(am::exp2(largest_finite_input) / std::exp2(largest_finite_input) - 1.0) <= 1e-15);
        CHECK(audio::attenuation_for(INT64_MIN) == 0xFFF && audio::attenuation_for(INT64_MAX) == 0 &&
              audio::attenuation_for(-6398) == 4094 && audio::attenuation_for(-6399) == 4095);
        CHECK(am::exp(-1.0f) == 0x1.78b564p-2f && am::exp(-7.34f) == 0x1.544a12p-11f && am::exp(0.0f) == 1.0f);
        CHECK(am::pow10(-0.5f) == 0x1.43d136p-2f && am::pow10(1.0f) == 10.0f);
        CHECK(am::pow10_millibels(-1000) == 0x1.43d136248490fp-2 && am::pow10_millibels(2000) == 10.0 && am::pow10_millibels(-6000) == 0.001);
        CHECK(am::cos(1.0) == 0x1.14a280fb5068cp-1 && am::cos(3.0) == -0x1.fae04be85e5d2p-1 && am::cos(0.0) == 1.0);
        CHECK(am::ylog2(4096.0, 0.5) == -4096.0 && am::ylog2(4096.0, 1.0) == 0.0);
        // 4096 log2(rate / 48000): -4596.76, -500.76, -8692.76.
        CHECK(audio::pitch_for_rate(22050) == -4597 && audio::pitch_for_rate(44100) == -501 && audio::pitch_for_rate(11025) == -8693);
        // 2^(−1907/1024) · 65536 = 18024.80; the top of the range is 0xFFFF/65536.
        CHECK(audio::Svf::frequency(0xE234) == 18025.0 / 65536.0 && audio::Svf::frequency(0x1234) == 65535.0 / 65536.0);
        // The attenuation table is floor(4095 · 10^(−k/20)).
        bool table = true;
        for (uint32_t k = 1; k <= 48; ++k)
            table &= audio::attenuation_gain(64 * k) == 4 * uint32_t(std::floor(4095.0 * am::pow10_millibels(-100 * int32_t(k))));
        CHECK(table);
        // Within a few ulp of the C library's (which are within one of the true values).
        double worst = 0;
        for (int i = -4000; i <= 4000; ++i) {
            const double x = double(i) / 97.0;
            worst = std::max(worst, std::fabs(am::exp2(x) / std::exp2(x) - 1.0));
            worst = std::max(worst, std::fabs(double(am::exp(float(x) / 4.0f)) / std::exp(double(float(x) / 4.0f)) - 1.0) * 0x1p-29);
            worst = std::max(worst, std::fabs(am::cos(x) - std::cos(x)));
            if (i > 0) worst = std::max(worst, std::fabs(am::ylog2(1.0, x) - std::log2(x)));
        }
        CHECK(worst < 1e-15);
    }

    {
        // Disabling an environment must not pause and revive a stale echo.
        audio::I3dl2Reverb reverb;
        audio::I3dl2Params settings;
        settings.room = 0;
        reverb.set(settings);
        audio::Bins impulse;
        impulse.clear(64);
        impulse.bin(audio::kI3dl2)[0] = 1.0f;
        reverb.process(impulse);
        settings.room = audio::kVolumeMin;
        reverb.set(settings);
        settings.room = 0;
        reverb.set(settings);
        audio::Bins silence;
        silence.clear(audio::kOutputRate / 10);
        reverb.process(silence);
        CHECK(std::ranges::all_of(silence.data, [](float x) { return x == 0.0f; }));
    }

    {
        // Changed while it sounds, the reverb moves over to the new delays and
        // levels, and off it fades out: no jump between two samples beyond
        // what a steady tone makes by itself (it switched in one sample).
        audio::I3dl2Reverb rv;
        audio::I3dl2Params p;
        p.room = 0, p.reflections = 0, p.reverb = 0;
        rv.set(p);
        float last = 0, steady = 0, changed = 0;
        uint32_t at = 0;
        const auto run = [&](uint32_t frames, float& most) {
            audio::Bins b;
            b.clear(frames);
            for (uint32_t i = 0; i < frames; ++i) b.bin(audio::kI3dl2)[i] = float(std::sin(double(at++) * 2 * 3.14159265358979 * 100 / 48000));
            rv.process(b);
            for (uint32_t i = 0; i < frames; ++i) most = std::max(most, std::fabs(b.bin(audio::kFrontLeft)[i] - last)), last = b.bin(audio::kFrontLeft)[i];
        };
        run(96000, steady);
        p.reflections_delay = 0.012f, p.reverb_delay = 0.03f, p.reflections = -1500, p.decay_time = 3.0f;
        rv.set(p);
        run(2000, changed);
        p.room = audio::kVolumeMin;
        rv.set(p);
        CHECK(!rv.on());
        run(500, changed);
        CHECK(last != 0.0f);
        run(1500, changed);
        CHECK(last == 0.0f);
        if (changed > steady * 1.5f) std::printf("reverb steps: %g steady, %g changed\n", double(steady), double(changed));
        CHECK(changed <= steady * 1.5f);
    }

    // The reverb, bit for bit on every platform: a second of noise into the
    // I3DL2 bin and four of silence (the tail decays to exactly zero: the
    // feedback is flushed below 2^-48, so no subnormal is ever kept), hashed.
    {
        audio::I3dl2Reverb rv;
        audio::I3dl2Params rp;
        rp.room = -1000, rp.room_hf = -300, rp.decay_time = 0.5f, rp.decay_hf_ratio = 0.6f, rp.reflections = -1500;
        rp.reflections_delay = 0.02f, rp.reverb = 500, rp.reverb_delay = 0.03f, rp.diffusion = 80, rp.density = 60, rp.hf_reference = 4000;
        rv.set(rp);
        uint64_t rhash = 0xCBF29CE484222325ull;
        uint32_t seed = 777;
        bool silent_end = true;
        for (uint32_t blk = 0; blk < 5 * 48000 / 480; ++blk) {
            audio::Bins rb;
            rb.clear(480);
            if (blk < 100)
                for (uint32_t i = 0; i < 480; ++i) seed = seed * 1103515245u + 12345u, rb.bin(audio::kI3dl2)[i] = float(int32_t(seed >> 8) - (1 << 23)) / 8388608.0f;
            rv.process(rb);
            for (uint32_t k : {audio::kFrontLeft, audio::kFrontRight, audio::kBackLeft, audio::kBackRight})
                for (uint32_t i = 0; i < 480; ++i) {
                    uint32_t u;
                    std::memcpy(&u, &rb.bin(k)[i], 4);
                    for (int byte = 0; byte < 4; ++byte) rhash = (rhash ^ (u >> (8 * byte) & 0xFF)) * 0x100000001B3ull;
                    if (blk + 1 == 5 * 48000 / 480) silent_end &= u == 0;
                }
        }
        CHECK(silent_end);
        const uint64_t expected = 0x7cea62d3c0cd5482ull;
        if (rhash != expected) std::printf("reverb hash %016llx\n", (unsigned long long)rhash);
        CHECK(rhash == expected);
    }

    // And while its parameters change: delays, levels and decay in blocks of
    // odd lengths, turned off and on again, a change during a change; each
    // frame that isn't in a change worked out four at a time.
    {
        audio::I3dl2Reverb rv;
        audio::I3dl2Params p;
        p.room = -800, p.room_hf = -200, p.reverb_delay = 0.02f, p.diffusion = 70;
        rv.set(p);
        uint64_t hash = 0xCBF29CE484222325ull;
        uint32_t seed = 4242;
        const auto next = [&] { return seed = seed * 1103515245u + 12345u; };
        for (uint32_t b = 0; b < 300; ++b) {
            const uint32_t n = 1 + (next() >> 9) % 700;
            audio::Bins bins;
            bins.clear(n);
            if (b % 60 < 35)
                for (uint32_t i = 0; i < n; ++i) bins.bin(audio::kI3dl2)[i] = float(int32_t(next() >> 8) - (1 << 23)) / 16777216.0f;
            if (b % 13 == 5 || b % 26 == 6) {
                p.reflections_delay = float(next() >> 8 & 255) / 1000, p.reverb_delay = float(next() >> 9 & 63) / 1000;
                p.density = float(next() >> 16 & 63), p.decay_time = 0.1f + float(next() >> 20 & 31) * 0.125f;
                p.decay_hf_ratio = 0.125f + float(next() >> 12 & 15) * 0.125f;
                p.room = b % 39 == 5 ? audio::kVolumeMin : -500, p.room_hf = -int32_t(next() >> 18 & 1023);
                rv.set(p);
            }
            rv.process(bins);
            for (uint32_t k : {audio::kFrontLeft, audio::kFrontRight, audio::kBackLeft, audio::kBackRight})
                for (uint32_t i = 0; i < n; ++i) {
                    uint32_t u;
                    std::memcpy(&u, &bins.bin(k)[i], 4);
                    for (int byte = 0; byte < 4; ++byte) hash = (hash ^ (u >> (8 * byte) & 0xFF)) * 0x100000001B3ull;
                }
        }
        const uint64_t expected = 0xf40a1e23c45f2d1dull;
        if (hash != expected) std::printf("changing reverb hash %016llx\n", (unsigned long long)hash);
        CHECK(hash == expected);
    }

    // Round a loop, the resampler's eight frames reach back over its end: a
    // tone that fits its loop sounds as one that never loops, at any pitch,
    // whether the loop is the whole buffer or begins inside it. (The frames
    // before the loop's start were taken: a tick each time round.)
    {
        constexpr uint32_t kPeriod = 50, kLoop = 10 * kPeriod, kLead = 77, kLong = 16 * kLoop;
        const auto put = [&](uint32_t at, uint32_t i, double phase) {
            const auto x = int16_t(std::lround(20000 * std::sin(6.283185307179586 * phase / kPeriod)));
            std::memcpy(mem.data() + at + 2 * i, &x, 2);
        };
        for (uint32_t lead : {0u, kLead}) {
            for (uint32_t i = 0; i < kLong; ++i) put(0x1000, i, double(i));
            for (uint32_t i = 0; i < lead; ++i) put(0x8000, i, double(i * 7));  // another sound before the loop
            for (uint32_t i = 0; i < kLoop; ++i) put(0x8000, lead + i, double(i));
            for (const uint32_t rate : {22050u, 44100u, 47999u}) {
                audio::Voice looped, straight;
                audio::Format f16;
                f16.rate = rate;
                looped.set_format(f16), straight.set_format(f16);
                looped.set_data(0x8000, 2 * (lead + kLoop)), straight.set_data(0x1000, 2 * kLong);
                looped.set_loop_region(2 * lead, 0);
                looped.set_position(2 * lead + 2 * 8), straight.set_position(2 * 8);  // (clear of either's beginning)
                looped.play(true), straight.play(false);
                float worst = 0;
                for (uint32_t done = 0; done < 5000; done += 250) {
                    const std::vector<float> a = stereo(looped, 250), b = stereo(straight, 250);
                    for (size_t i = 0; i < 500; ++i) worst = std::max(worst, std::fabs(a[i] - b[i]));
                }
                CHECK(worst < 1e-6f);
                // Begun again from the start, nothing of the loop's end is heard.
                looped.set_position(0), straight.set_data(0x8000, 2 * (lead + kLoop));
                straight.play(false);
                const std::vector<float> a = stereo(looped, 100), b = stereo(straight, 100);
                CHECK(std::equal(a.begin(), a.end(), b.begin()));
            }
        }
    }

    // The voices' output, bit for bit across platforms (macOS's maths
    // library gave other bits until audio_math.hpp replaced it): every
    // bin of every block of a battery of
    // voices (ADPCM and PCM, mono and stereo, pitches down and up, looping
    // regions that wrap inside a block, play regions, odd block sizes, an
    // envelope, the filters and a 3D voice's head-related filter), hashed.
    {
        std::vector<uint8_t> noise(0x8000);
        uint32_t seed = 12345;
        for (uint8_t& x : noise) seed = seed * 1103515245u + 12345u, x = uint8_t(seed >> 16);
        uint64_t hash = 0xCBF29CE484222325ull;
        auto add = [&](const audio::Bins& bins) {
            for (float x : bins.data) {
                uint32_t u;
                std::memcpy(&u, &x, 4);
                for (int k = 0; k < 4; ++k) hash = (hash ^ (u >> (8 * k) & 0xFF)) * 0x100000001B3ull;
            }
        };
        struct Kind {
            audio::Format::Codec codec;
            uint32_t channels, bits;
        };
        const Kind kinds[] = {{audio::Format::Codec::XboxAdpcm, 1, 4}, {audio::Format::Codec::XboxAdpcm, 2, 4}, {audio::Format::Codec::Pcm, 1, 16},
                              {audio::Format::Codec::Pcm, 2, 16},       {audio::Format::Codec::Pcm, 1, 8}};
        const int32_t pitches[] = {audio::pitch_for_rate(22050), 0, -8000, 8191, 1000, -1};
        const uint32_t sizes[] = {256, 37, 1, 100, 255, 3};
        uint32_t config = 0;
        for (const Kind& kind : kinds)
            for (int32_t pitch : pitches)
                for (int loop = 0; loop < 4; ++loop, ++config) {
                    audio::Voice voice;
                    audio::Format fmt;
                    fmt.codec = kind.codec, fmt.channels = kind.channels, fmt.bits = kind.bits;
                    voice.set_format(fmt);
                    const uint32_t bytes = fmt.codec == audio::Format::Codec::XboxAdpcm ? 40 * fmt.block_bytes() : 2600 * fmt.block_bytes();
                    std::memcpy(mem.data() + 0x1000, noise.data() + 64 * (config % 32), bytes);
                    voice.set_data(0x1000, bytes);
                    voice.pitch = pitch;
                    const uint64_t frames = fmt.bytes_to_frames(bytes);
                    if (loop >= 2) voice.set_loop_region(uint32_t(fmt.frames_to_bytes(frames / 3)), uint32_t(fmt.frames_to_bytes(loop == 2 ? 640 : 64)));
                    if (loop == 3) voice.set_play_region(uint32_t(fmt.frames_to_bytes(64)), 0);
                    voice.set_position(uint32_t(fmt.frames_to_bytes(loop == 1 ? 1000 : 64)));
                    if (config % 7 == 3) {
                        audio::Envelope e;
                        e.mode = 2, e.attack = 3, e.hold = 1, e.decay = 4, e.release = 2, e.sustain = 100;
                        voice.set_envelope(e);
                    }
                    if (config % 5 == 1) {
                        audio::Filter flt;
                        flt.mode = 1 + config % 3, flt.q = config % 8;
                        flt.coefficients[0] = 0x1234, flt.coefficients[1] = 0x2345, flt.coefficients[2] = 0xF000, flt.coefficients[3] = 0x1800;
                        voice.set_filter(flt);
                    }
                    if (config % 11 == 4 && kind.channels == 1) {
                        voice.three_d.active = voice.three_d.hrtf = true;
                        voice.three_d.itd = config % 2 ? 9 : -40;
                        for (uint32_t e = 0; e < 2; ++e)
                            for (uint32_t t = 0; t < 31; ++t) voice.three_d.taps[e][t] = noise[e * 31 + t + config];
                        voice.mix_bins = {{6, 0}, {7, -300}, {8, 0}, {9, -600}, {10, -100}};
                    }
                    voice.volume = -100 * int32_t(config % 4);
                    voice.play(loop != 0);
                    for (uint32_t b = 0, done = 0; done < 9000 && voice.playing(); ++b) {
                        const uint32_t n = sizes[(b + config) % 6];
                        audio::Bins bins;
                        bins.clear(n);
                        voice.mix(mem.data(), mem.size(), bins, n);
                        add(bins);
                        done += n;
                    }
                    hash = (hash ^ voice.position_bytes()) * 0x100000001B3ull;
                }
        // The cursor is wrapped or stopped at the end of the mix block.
        const uint64_t expected = 0xf6f33ce971af7b04ull;
        if (hash != expected) std::printf("voice battery hash %016llx\n", (unsigned long long)hash);
        CHECK(hash == expected);
    }

    // Streams and submixes bit for bit too, as they were before their work
    // was cut down (the resampler's window, a silent submix left alone):
    // packets of odd lengths at pitches down and up, starving and fed again;
    // and a 3D submix that sounds, falls silent, is turned while silent and
    // sounds again.
    {
        std::vector<uint8_t> noise(0x4000);
        uint32_t seed = 54321;
        for (uint8_t& x : noise) seed = seed * 1103515245u + 12345u, x = uint8_t(seed >> 16);
        std::memcpy(mem.data() + 0x1000, noise.data(), noise.size());
        uint64_t hash = 0xCBF29CE484222325ull;
        auto add = [&](const audio::Bins& bins) {
            for (float x : bins.data) {
                uint32_t u;
                std::memcpy(&u, &x, 4);
                for (int k = 0; k < 4; ++k) hash = (hash ^ (u >> (8 * k) & 0xFF)) * 0x100000001B3ull;
            }
        };
        const uint32_t sizes[] = {256, 37, 1, 100, 255, 3};
        for (const auto codec : {audio::Format::Codec::Pcm, audio::Format::Codec::XboxAdpcm})
            for (uint32_t channels = 1; channels <= 2; ++channels)
                for (int32_t pitch : {audio::pitch_for_rate(22050), 0, 1000, 4096, -8000}) {
                    audio::Voice s;
                    s.set_format({codec, channels, 48000, codec == audio::Format::Codec::Pcm ? 16u : 4u});
                    s.make_stream();
                    s.pitch = pitch;
                    const uint32_t unit = s.format().block_bytes();
                    uint32_t id = 0;
                    for (uint32_t b = 0; b < 40; ++b) {
                        if (b % 9 == 0)  // (starved for a while before most of these)
                            for (uint32_t k = 0; k < 3; ++k) s.queue_packet(0x1000 + 0x400 * ((b + k) % 8), unit * (3 + (b + k) % 5), ++id);
                        const uint32_t n = sizes[b % 6];
                        audio::Bins bins;
                        bins.clear(n);
                        s.mix(mem.data(), mem.size(), bins, n);
                        add(bins);
                        for (const auto& done : s.take_completed()) hash = (hash ^ done.id) * 0x100000001B3ull;
                    }
                }
        audio::Voice sub;
        sub.make_submix(1);
        sub.mix_bins = {{6, 0}, {7, -300}, {10, -100}};
        sub.three_d.active = sub.three_d.hrtf = true;
        for (uint32_t b = 0; b < 120; ++b) {
            const uint32_t n = sizes[b % 6];
            if (b % 17 == 0) {
                sub.three_d.itd = int32_t(b % 60) - 30;
                for (uint32_t e = 0; e < 2; ++e)
                    for (uint32_t t = 0; t < 31; ++t) sub.three_d.taps[e][t] = noise[e * 31 + t + b];
            }
            if (b % 23 == 0) sub.mix_bins[1].volume = -100 * int32_t(b);
            sub.clear_input(n);
            if (b % 40 < 10) {
                audio::Voice src;
                src.set_format(audio::Format{});
                src.set_data(0x1000 + 2 * b, 2 * n);
                src.play(false);
                src.mix_into(mem.data(), mem.size(), sub, n);
            }
            audio::Bins bins;
            bins.clear(n);
            sub.mix(mem.data(), mem.size(), bins, n);
            add(bins);
        }
        const uint64_t expected = 0x10ccbd1d85e6d6eeull;
        if (hash != expected) std::printf("stream battery hash %016llx\n", (unsigned long long)hash);
        CHECK(hash == expected);
    }

    // The player's options (output.cpp). As they start, not a bit changes.
    {
        std::vector<float> x(2 * 9600);
        for (size_t i = 0; i < 9600; ++i) x[2 * i] = 0.8f * float(std::sin(0.03 * double(i))), x[2 * i + 1] = 0.3f * float(std::sin(0.05 * double(i)));
        const auto run = [&](const audio::FinishOptions& o, std::vector<float> y, uint32_t channels) {
            audio::Finish finish;
            finish.set(o);
            const uint32_t frames = uint32_t(y.size() / channels);
            for (uint32_t at = 0; at < frames; at += 256) finish.process(&y[size_t(at) * channels], channels, std::min(256u, frames - at));
            return y;
        };
        CHECK(run({}, x, 2) == x);
        audio::FinishOptions o;
        o.mono = true;
        auto y = run(o, x, 2);
        bool ok = true;
        for (size_t i = 0; i < 9600; ++i) ok &= y[2 * i] == y[2 * i + 1] && y[2 * i] == 0.5f * (x[2 * i] + x[2 * i + 1]);
        CHECK(ok);
        o = {}, o.balance = -1.0f;
        y = run(o, x, 2), ok = true;
        for (size_t i = 0; i < 9600; ++i) ok &= y[2 * i] == x[2 * i] && y[2 * i + 1] == 0.0f;
        CHECK(ok);
        // Twice as loud: the peaks held, in stereo and 5.1, the quiet channel doubled where nothing is held.
        o = {}, o.boost = 2.0f;
        for (uint32_t channels : {2u, 6u}) {
            std::vector<float> loud(size_t(channels) * 9600, 0.0f);
            for (size_t i = 0; i < 9600; ++i) loud[i * channels + channels - 1] = (i < 4800 ? 0.2f : 0.9f) * float(std::sin(0.03 * double(i)));
            y = run(o, loud, channels);
            float most = 0;
            for (float s : y) most = std::max(most, std::fabs(s));
            CHECK(most <= 1.0f && most > 0.98f);
            CHECK(y[3000 * channels + channels - 1] == 2.0f * loud[(3000 - 72) * channels + channels - 1]);
        }
        // A new volume is reached by degrees: no step bigger than the wave's own and the ramp's.
        audio::Finish finish;
        std::vector<float> flat(2 * 1024, 0.5f);
        finish.process(flat.data(), 2, 256);
        audio::FinishOptions off;
        off.volume = 0;
        finish.set(off);
        finish.process(flat.data() + 512, 2, 768);
        float step = 0;
        for (size_t i = 1; i < 1024; ++i) step = std::max(step, std::fabs(flat[2 * i] - flat[2 * i - 2]));
        CHECK(step < 0.002f && flat[2 * 1023] == 0.0f);
        // What puts a delay in the way (night mode, a limiter) while a tone goes
        // on, and a tone cut and going on from elsewhere behind one: with the
        // queue's own 5 ms from silence over it there is no step (0.05 to 0.3 of
        // them before), and nothing of before the cut is heard. With nothing in the way a cut changes nothing.
        {
            audio::FinishOptions night, loud, mono;
            night.night = true, loud.boost = 2.0f, mono.mono = true;
            const auto play_tone = [](audio::Finish& way, uint32_t channels, size_t from, size_t frames, float amplitude) {
                std::vector<float> all(frames * channels), left(frames);
                for (size_t i = 0; i < all.size(); ++i) all[i] = amplitude * float(std::cos(0.02 * double(from + i / channels)));
                for (size_t at = 0; at < frames; at += 256) way.process(&all[at * channels], channels, uint32_t(std::min<size_t>(256, frames - at)));
                for (size_t i = 0; i < frames; ++i) left[i] = all[i * channels];
                return left;
            };
            const auto worst = [](const std::vector<float>& played) {
                float last = 0, largest = 0;
                for (size_t i = 0; i < played.size(); ++i) {
                    const float now = played[i] * std::min(float(i) / 240.0f, 1.0f);
                    largest = std::max(largest, std::fabs(now - last)), last = now;
                }
                return largest;
            };
            for (const auto& [options, channels] : {std::pair{night, 2u}, {loud, 2u}, {mono, 6u}}) {
                audio::Finish way;
                (void)play_tone(way, channels, 0, 4800, 0.2f);
                way.set(options);
                CHECK(worst(play_tone(way, channels, 4800, 4800, 0.2f)) < 0.03f);
                way.cut();
                const auto after = play_tone(way, channels, 9600, 480, 0.0f);
                CHECK(std::ranges::all_of(after, [](float s) { return s == 0.0f; }));
            }
            audio::Finish plain;
            (void)play_tone(plain, 2, 0, 480, 0.2f);
            plain.cut();
            CHECK(play_tone(plain, 2, 480, 1, 0.2f)[0] == 0.2f * float(std::cos(0.02 * 480.0)));
            plain.cut(72);  // (a limiter's before it)
            const auto late = play_tone(plain, 2, 480, 480, 0.2f);
            CHECK(late[71] == 0.0f && late[100] != 0.0f && late[400] == 0.2f * float(std::cos(0.02 * 880.0)));
        }
        // Night mode: a quiet tone up by about 12 dB, a full one down by as much, the quiet of the quiet left quiet.
        o = {}, o.night = true;
        const auto level = [&](float amplitude) {
            std::vector<float> tone(2 * 48000);
            for (size_t i = 0; i < 48000; ++i) tone[2 * i] = tone[2 * i + 1] = amplitude * float(std::sin(0.1 * double(i)));
            tone = run(o, tone, 2);
            float most = 0;
            for (size_t i = 40000; i < 48000; ++i) most = std::max(most, std::fabs(tone[2 * i]));
            return most / amplitude;
        };
        CHECK(near(level(0.01f), 3.98f, 0.1f) && near(level(1.0f), 0.25f, 0.02f));
        // A bang out of the quiet is met by its own gain, not the quiet's: it went out 12 dB up, cut off at full scale.
        std::vector<float> bang(2 * 9600);
        for (size_t i = 0; i < 9600; ++i) bang[2 * i] = bang[2 * i + 1] = (i < 4811 ? 0.01f : 0.9f) * float(std::cos(0.1 * double(i)));
        bang = run(o, bang, 2);
        float most = 0;
        for (float s : bang) most = std::max(most, std::fabs(s));
        CHECK(most < 0.6f);
        // Four speakers: balance on both pairs; mono from the front pair, with the back one in it.
        std::vector<float> four(4 * 512);
        for (size_t i = 0; i < 512; ++i) four[4 * i] = 0.1f, four[4 * i + 1] = 0.2f, four[4 * i + 2] = 0.3f, four[4 * i + 3] = 0.4f;
        CHECK(run({}, four, 4) == four);
        o = {}, o.balance = 1.0f;
        y = run(o, four, 4);
        CHECK(y[0] == 0.0f && y[1] == 0.2f && y[2] == 0.0f && y[3] == 0.4f);
        o = {}, o.mono = true;
        y = run(o, four, 4);
        CHECK(near(y[4 * 500], 0.5f, 1e-5f) && y[4 * 500] == y[4 * 500 + 1] && y[4 * 500 + 2] == 0.0f && y[4 * 500 + 3] == 0.0f);
        // Headphones: a sound on the front left is louder and earlier in the left ear, and there in the right.
        std::vector<float> click(512, 0.0f), none(512, 0.0f), ears(1024, 0.0f);
        click[0] = 1.0f;
        audio::HeadphoneRoom room;
        const float* const speakers[5] = {click.data(), none.data(), none.data(), none.data(), none.data()};
        room.process(speakers, ears.data(), 512);
        size_t right = 0;
        while (right < 512 && ears[2 * right + 1] == 0.0f) ++right;
        CHECK(ears[0] == 0.8f && right == 13 && ears[2 * right + 1] < 0.1f);
    }

    // The player's volume for a kind of sound is on its voices alone, once,
    // through a submix as straight to the bins.
    {
        audio::Voice src, sub;
        src.set_format(audio::Format{});
        const int16_t wave[8] = {16384, 16384, 16384, 16384, 16384, 16384, 16384, 16384};
        std::memcpy(mem.data() + 0x100, wave, sizeof wave);
        src.set_data(0x100, sizeof wave);
        src.listener_gain = 0.5f;
        src.play(true);
        sub.make_submix(1);
        sub.mix_bins = {{audio::kFrontLeft, 0}, {audio::kFrontRight, 0}};
        sub.clear_input(256);
        src.mix_into(mem.data(), mem.size(), sub, 256);
        (void)stereo(sub, 256);
        sub.clear_input(256);
        src.mix_into(mem.data(), mem.size(), sub, 256);
        CHECK(near(stereo(sub, 256)[400], 0.25f, 1e-3f));
        // How loud a voice was, for showing sounds: only while asked, and taken once.
        CHECK(sub.take_peak() == 0.0f);
        sub.measured = true;
        sub.clear_input(256);
        src.mix_into(mem.data(), mem.size(), sub, 256);
        (void)stereo(sub, 256);
        CHECK(near(sub.take_peak(), 0.25f, 1e-3f) && sub.take_peak() == 0.0f);
    }

    // A voice stopped in the middle of its wave: its next 5 ms go on, down to
    // silence, straight to the bins and through a submix. Without Endings the
    // wave ended in a step of its whole height.
    {
        std::vector<int16_t> wave(4096);
        for (size_t i = 0; i < wave.size(); ++i) wave[i] = int16_t(std::lround(16384.0 * std::cos(double(i) * 0.02)));
        std::memcpy(mem.data() + 0x100, wave.data(), wave.size() * 2);
        const uint32_t bytes = uint32_t(wave.size() * 2);
        for (const bool through : {false, true}) {
            audio::Voice sub;
            sub.make_submix(1);
            sub.mix_bins = {{audio::kFrontLeft, 0}};
            audio::Endings endings;
            std::vector<float> heard;
            const auto play = [&](std::vector<audio::Voice*> voices) {
                audio::Bins bins;
                bins.clear(32);
                sub.clear_input(32);
                for (audio::Voice* each : voices) each->mix(mem.data(), mem.size(), bins, 32, through ? &sub : nullptr);
                sub.mix(mem.data(), mem.size(), bins, 32);
                endings.mix(bins);
                heard.insert(heard.end(), bins.bin(audio::kFrontLeft), bins.bin(audio::kFrontLeft) + 32);
            };
            audio::Voice a, b;
            for (audio::Voice* each : {&a, &b}) {
                each->set_format(audio::Format{});
                each->set_data(0x100, bytes);
                each->mix_bins = {{audio::kFrontLeft, 0}};
                each->mix_bins_explicit = true;
                if (through) each->mix_bins.clear();
                each->play(false);
            }
            // Not a voice that hasn't sounded yet.
            CHECK(!b.sounding());
            endings.add(b, mem.data(), mem.size(), through ? &sub : nullptr);
            play({});
            CHECK(std::all_of(heard.begin(), heard.end(), [](float x) { return x == 0.0f; }));
            heard.clear();
            for (int k = 0; k < 10; ++k) play({&a, &b});
            const uint32_t at = a.position_bytes();
            endings.add(a, mem.data(), mem.size(), through ? &sub : nullptr);
            CHECK(a.playing() && a.position_bytes() == at);
            a.stop();
            for (int k = 0; k < 3; ++k) play({&b});
            endings.add(b, mem.data(), mem.size(), through ? &sub : nullptr);  // while the first one's is still going
            b.stop();
            for (int k = 0; k < 10; ++k) play({});
            float most = 0;
            for (size_t i = 33; i < heard.size(); ++i) most = std::max(most, std::fabs(heard[i] - heard[i - 1]));
            CHECK(most < 0.026f);  // (the two waves' own steepest, 0.02, and the way down; a cut was 0.5)
            CHECK(heard[320] == 2.0f * float(wave[320]) / 32768.0f);  // the first frame after the stop, as it would have been
            CHECK(heard[416 + 239] != 0.0f && std::all_of(heard.begin() + 416 + 240, heard.end(), [](float x) { return x == 0.0f; }));
        }
        // A paused stream comes in again from silence.
        audio::Voice s;
        s.set_format(audio::Format{});
        s.make_stream();
        s.queue_packet(0x100, bytes, 1);
        (void)stereo(s, 64);
        s.pause(true);
        CHECK(!s.sounding());
        s.come_in(), s.pause(false);
        audio::Bins again;
        again.clear(64);
        s.mix(mem.data(), mem.size(), again, 64);
        const float* x = again.bin(audio::kFrontLeft);
        CHECK(x[0] == 0.0f && std::fabs(x[1]) < 0.02f && x[40] == float(wave[104]) / 32768.0f);
    }

    // A source given its place while its sound plays (five bins become a 3D
    // voice's seven, through the head-related filter): from the one to the
    // other over 32 frames, not in one, and the ear it reaches later (by more
    // than those 32) with it: its filter hears what sounded before.
    for (const int32_t itd : {0, 9, 40, 63, -40}) {
        audio::Voice src, sub;
        src.set_format(audio::Format{});
        const int16_t level[4] = {16384, 16384, 16384, 16384};
        std::memcpy(mem.data() + 0x100, level, sizeof level);
        src.set_data(0x100, sizeof level);
        src.play(true);
        sub.make_submix(1);
        sub.mix_bins = {{0, 0}, {1, 0}, {2, -300}, {4, -600}, {5, -600}};
        sub.mix_bins_explicit = true;
        CHECK(!sub.resounding());
        std::vector<float> heard;  // the speakers' and the ears' bins of the left side
        audio::Voice was;
        for (int k = 0; k < 8; ++k) {
            sub.clear_input(64);
            src.mix_into(mem.data(), mem.size(), sub, 64);
            audio::Bins bins;
            bins.clear(64);
            if (k == 4) {
                CHECK(sub.resounding() && sub.same_routes(sub));
                was = sub;
                sub.mix_bins = {{6, 0}, {8, -600}, {7, 0}, {9, -600}, {2, -300}, {10, 0}, {3, 0}};
                sub.three_d.active = true;
                CHECK(!sub.same_routes(was));
                sub.three_d.hrtf = true;
                sub.three_d.itd = itd;
                sub.three_d.taps[0][0] = sub.three_d.taps[1][0] = 0x60;  // 1/4
                for (uint32_t b : {6u, 7u, 8u, 9u}) sub.three_d.bin_offset[b] = -869;
                sub.mix_changed(was, bins, 64);
            } else {
                sub.mix(mem.data(), mem.size(), bins, 64);
            }
            for (uint32_t i = 0; i < 64; ++i) heard.push_back(bins.bin(audio::kFrontLeft)[i] + bins.bin(audio::kXtlkFrontLeft)[i]);
        }
        float most = 0;
        for (size_t i = 65; i < heard.size(); ++i) most = std::max(most, std::fabs(heard[i] - heard[i - 1]));
        CHECK(most < 0.02f);  // (0.45 in one frame)
        CHECK(heard[4 * 64] == 0.5f && heard.back() > 0.0f && heard.back() < 0.06f);
    }

    // A submix with a room filter on it falls all the way silent once nothing
    // feeds it (its one-pole filters held a last step for good), without a
    // step anyone could hear.
    {
        audio::Voice src, sub;
        src.set_format(audio::Format{});
        const int16_t wave[8] = {16384, 16384, 16384, 16384, 16384, 16384, 16384, 16384};
        std::memcpy(mem.data() + 0x100, wave, sizeof wave);
        src.set_data(0x100, sizeof wave);
        src.play(true);
        sub.make_submix(1);
        sub.mix_bins = {{audio::kFrontLeft, 0}, {audio::kI3dl2, 0}};
        sub.three_d.active = sub.three_d.hrtf = true;
        sub.three_d.fcb = 0xF000F000, sub.three_d.fcb_set = true;
        sub.three_d.taps[0][0] = sub.three_d.taps[1][0] = 0x40;
        float before = 0, jump = 0;
        bool silent = false;
        for (uint32_t b = 0; b < 60; ++b) {
            sub.clear_input(256);
            if (b < 4) src.mix_into(mem.data(), mem.size(), sub, 256);
            audio::Bins bins;
            bins.clear(256);
            sub.mix(mem.data(), mem.size(), bins, 256);
            const float* room = bins.bin(audio::kI3dl2);
            if (b > 4) jump = std::max(jump, std::fabs(room[0] - before) - std::fabs(room[1] - room[0]));
            before = room[255];
            silent = std::all_of(bins.data.begin(), bins.data.end(), [](float x) { return x == 0.0f; });
            if (b == 3) CHECK(room[255] > 0.1f);
        }
        CHECK(silent && jump < 0.004f);
    }

    if (failures) std::fprintf(stderr, "%d check(s) failed\n", failures);
    else std::printf("all audio tests passed\n");
    return failures != 0;
}
