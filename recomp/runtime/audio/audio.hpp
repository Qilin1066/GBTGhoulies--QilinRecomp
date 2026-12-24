// The audio engine: voices playing PCM or Xbox ADPCM sample data from guest
// memory, mixed to 48 kHz stereo (docs/audio.md). The DirectSound
// replacement (recomp/runtime/host/dsound.cpp) drives it; nothing here knows
// about DirectSound's objects or the guest's calling conventions.
//
// Units are the Xbox's: volumes in hundredths of a decibel (0 is full,
// -10000 silence), pitch in 1/4096 of an octave relative to 48 kHz.
#pragma once

#include <array>
#include <deque>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace qilin::audio {

inline constexpr uint32_t kOutputRate = 48000;  // the APU's mixing rate
inline constexpr int32_t kVolumeMin = -10000;

struct Format {
    enum class Codec { Pcm, XboxAdpcm } codec = Codec::Pcm;
    uint32_t channels = 1;  // 1 or 2
    uint32_t rate = 48000;  // samples per second, per channel
    uint32_t bits = 16;     // PCM: 8 (unsigned) or 16 (signed); ADPCM: 4
    // Bytes per frame (PCM) or per block of 64 frames (ADPCM: 36 per channel).
    uint32_t block_bytes() const;
    uint32_t frames_per_block() const { return codec == Codec::XboxAdpcm ? 64 : 1; }
    uint64_t bytes_to_frames(uint64_t bytes) const;
    uint64_t frames_to_bytes(uint64_t frames) const;
};

// The Xbox's mix bins: the five speakers and LFE, the crosstalk
// canceller's four inputs (3D voices' binaural signal), the I3DL2 reverb's
// input, then the other effect sends.
enum MixBin : uint32_t {
    kFrontLeft = 0, kFrontRight = 1, kFrontCenter = 2, kLowFrequency = 3, kBackLeft = 4, kBackRight = 5,
    kXtlkFrontLeft = 6, kXtlkFrontRight = 7, kXtlkBackLeft = 8, kXtlkBackRight = 9, kI3dl2 = 10, kFxSend0 = 11,
};
inline constexpr uint32_t kMixBinCount = 32;
struct MixBinVolume {
    uint32_t bin;
    int32_t volume;
};

// One block of the mix: kMixBinCount rows of `frames` floats.
struct Bins {
    std::vector<float> data;
    uint32_t frames = 0;
    uint32_t used = 0;  // bit b: a voice has been mixed into bin b since clear (the others are zeros)
    void clear(uint32_t n) { frames = n, used = 0, data.assign(size_t(kMixBinCount) * n, 0.0f); }
    float* bin(uint32_t b) { return data.data() + size_t(b) * frames; }
};

// dB/100 (millibels) to a linear gain; kVolumeMin and below is silence.
float gain(int32_t millibels);

// The APU's attenuation (1/64 dB units, 12 bits) as the gain it applies,
// in 1/16384 (measured on a retail console, xemu pull request 3105):
// straight lines between whole decibels through a table of
// round(4095 · 10^(−k/20)) rounded down (in 1/4096), and from 48 dB a
// straight line to 0 at 63 dB, 0xFC0 and above silent; 0 is unity.
uint32_t attenuation_gain(uint32_t attenuation);
// A route's attenuation from millibels, as DirectSound converts them.
uint32_t attenuation_for(int64_t millibels);

// A head-related filter tap as the hardware reads it: sign and magnitude,
// a 3-bit exponent and a 4-bit mantissa, (16 + m) · 2^(e − 1) / 2048, or
// m / 2048 with exponent 0 (0x40 is 1/16, 0x7F 31/32). Applied as written.
float hrtf_tap(uint8_t t);

// The amplitude envelope (DSENVELOPEDESC with DSEG_AMPLITUDE): delay,
// attack, hold, decay and release in units of 512 frames (the APU's
// envelope counter: 16 ticks of its 1500 Hz clock), sustain as 0-255. The
// attack rises linearly; the decay falls exponentially to the sustain level,
// the release from where it is to silence, both as measured on a retail
// console (Voice::envelope_step). mode is where a voice starts it: 0 off, 1
// the delay, 2 the attack, 3 the hold.
struct Envelope {
    uint32_t mode = 0, delay = 0, attack = 0, hold = 0, decay = 0, release = 0, sustain = 255;
};

// The voice filter (DSFILTERDESC: dwMode, dwQCoefficient, adwCoefficients),
// which DirectSound (CMcpxVoiceClient's SetFilter, 0x1CC93A) packs into
// the voice's registers: FCA = coefficient 1 << 16 | coefficient 0, FCB =
// 3 << 16 | 2, the mode into MISC bits 17:16 and Q (& 7) into 20:18. The
// hardware's filters are a state-variable filter used as the DLS2
// low-pass (FC0 its frequency, FC1 its damping) or as a peaking EQ (bits
// 15:0 the frequency, 31:16 the signed gain), and for 3D voices a pair of
// one-pole I3DL2 filters (Voice::process says which, by mode and voice).
struct Filter {
    uint32_t mode = 0, q = 0;
    uint32_t coefficients[4] = {};
    uint32_t fca() const { return coefficients[1] << 16 | (coefficients[0] & 0xFFFF); }
    uint32_t fcb() const { return coefficients[3] << 16 | (coefficients[2] & 0xFFFF); }
};

// The filters' state-variable core as the hardware runs it, at 48 kHz:
// each step (low, high, band) rounded to 1/16 of a 24-bit sample, halves up.
struct Svf {
    double low = 0, band = 0;
    // The frequency coefficient from a 16-bit FC: 2^(FC/4096) to a 1024th
    // of an octave, then to 1/65536, at most 0xFFFF/65536.
    static double frequency(uint32_t fc);
    double step(double x, double f, double damping);  // returns the high-pass; low and band updated
};

// A 3D voice's processing (DirectSound's 3D voice data, as the original
// programs it): a volume offset per mix bin, a pitch offset (Doppler),
// and the head-related filter, 31 taps a ear and the interaural delay.
struct Voice3d {
    bool active = false;
    int32_t bin_offset[kMixBinCount] = {};  // millibels, added to each bin's volume
    int32_t base = 0;  // the same for a submix it feeds: the distance and the cone
    int32_t pitch_offset = 0;
    bool hrtf = false;
    uint8_t taps[2][31] = {};  // left, right: the hardware's minifloats (hrtf_tap)
    int32_t itd = 0;           // frames the far ear lags: positive the left, negative the right
    // The I3DL2 filters' coefficients (DS3DVOICEDATA's, bit 7), the voice's
    // FCB in place of SetFilter's: the direct path's in bits 15:0, the
    // room's in 31:16.
    bool fcb_set = false;
    uint32_t fcb = 0;
};

// Bink puts a movie's stereo in all six speakers unless it's told where
// (0x1A9930): the left in the front left, centre and back left, the right in
// the front right, LFE and back right. Folded into fewer speakers, the
// centre's copy of the left was heard on the right too, and the copies added up
// (left 8.6 dB, right 6 dB) into the limiter. These are the bins to play for 4
// or 2 speakers: each side in its own.
std::vector<MixBinVolume> movie_bins(const std::vector<MixBinVolume>& bins, uint32_t speakers);

// The pitch value that plays a sample rate at its own speed.
int32_t pitch_for_rate(uint32_t rate);

class Voice {
public:
    // Sample data in guest memory: the mixer reads it as it plays.
    void set_data(uint32_t guest_addr, uint32_t bytes);
    void set_format(const Format& f);
    void set_play_region(uint32_t start_bytes, uint32_t length_bytes);  // length 0: to the end
    void set_loop_region(uint32_t start_bytes, uint32_t length_bytes);  // length 0: the whole play region
    void set_position(uint32_t bytes);                                  // from the buffer's start
    uint32_t position_bytes() const;
    uint32_t data_address() const { return data_; }
    uint32_t data_bytes() const { return bytes_; }
    void play(bool looping);
    void stop();
    bool playing() const { return playing_; }
    bool looping() const { return looping_; }

    // headroom: millibels taken off the volume (SetHeadroom). DirectSound
    // starts a voice with 600, or 0 for a 3D or submix voice (dsound.cpp).
    int32_t volume = 0, pitch = 0, headroom = 0;
    // The player's own volume for this kind of sound (music, effects, movies:
    // dsound.cpp), on top of the game's; 1 leaves the mix as the console's.
    float listener_gain = 1.0f;
    // For showing sounds (dsound.cpp): while `measured`, the loudest sample mix
    // has put into any bin since it was last taken. The samples are the same.
    bool measured = false;
    float take_peak() { return std::exchange(peak_, 0.0f); }
    // For the sound log: while `followed`, how loud the last block was where
    // it went (the bins or a submix), and its last sample. The samples are the same.
    bool followed = false;
    struct Level {
        float loudest = 0.0f, last = 0.0f;
    };
    Level take_level() { return std::exchange(level_now_, {}); }
    std::vector<MixBinVolume> mix_bins;  // which bins each channel feeds, in channel order
    bool mix_bins_explicit = false;  // an explicitly empty list routes to no outputs
    Voice3d three_d;

    const Format& format() const { return format_; }

    // The envelope, applied from the next Play (or now, if one is playing
    // and has none running); release() starts its release phase, after which
    // the voice stops (at once without an envelope).
    void set_envelope(const Envelope& e);
    void release();
    void set_filter(const Filter& f);

    // Mixes `frames` frames into the mix bins, reading guest memory
    // mem[0, mem_size): each channel through the envelope and filter, into
    // the bins it feeds at their volumes (a 3D voice's left- and right-side
    // bins through its head-related filter). Stops the voice at the end of a
    // non-looping play region. A submix voice plays its input instead.
    // A voice with an output buffer (SetOutputBuffer) also feeds that
    // submix's input, channel for channel, at its volume: its own bins
    // carry its effect sends (the reverb), the submix its dry signal.
    void mix(const uint8_t* mem, size_t mem_size, Bins& out, uint32_t frames, Voice* submix = nullptr);
    // A submix with sound in it whose routes are others from this block on (a
    // sound given a place: five speakers' bins become seven of a 3D voice,
    // through its head-related filter). `was` is the submix as it stood: that
    // goes out as this one comes in, over the first 32 frames.
    void mix_changed(Voice& was, Bins& out, uint32_t frames);
    // Whether both play into the same bins, both through the head-related filter or neither.
    bool same_routes(const Voice& other) const;
    // A submix with something still in it or its filters.
    bool resounding() const { return submix_ && rest_ < kHrtfReach; }

    // Submixing (DirectSound's DSBCAPS_MIXIN): a submix voice has no sample
    // data; other voices mix into its input, one float per channel and
    // frame at the output rate, and it plays that like a voice's data, with
    // its own volume and mix bins (its pitch doesn't apply). The input is
    // cleared before each block is mixed. It plays from the start: XACT
    // never calls Play on its submixes (its 3D sounds' voices), and they
    // sound on the console.
    void make_submix(uint32_t channels);
    bool submix() const { return submix_; }
    // ... but for what endings left for it (Endings).
    void clear_input(uint32_t frames);
    // Mixes `frames` frames of this voice into a submix voice's input: channel
    // k into the submix's channel k (a mono submix takes the sum), at this
    // voice's volume.
    void mix_into(const uint8_t* mem, size_t mem_size, Voice& submix, uint32_t frames);

    // Streaming (DirectSound streams): the data comes as packets in guest
    // memory, played one after another as one continuous signal (the
    // interpolation runs across their edges). With none left the voice is
    // starved: it plays silence and waits, and the next packet carries on.
    // After a discontinuity it stops instead, when the packets run out,
    // until more come. Each packet is a whole number of the format's blocks.
    void make_stream();
    bool stream() const { return stream_; }
    // `start`: a stopped voice starts again at the packet (a stream held
    // after its envelope's release doesn't: it waits for a flush).
    void queue_packet(uint32_t guest_addr, uint32_t bytes, uint32_t id, bool start = true);
    struct Done {
        uint32_t id, bytes;  // the packet, and how much of it played
    };
    std::vector<Done> take_completed();  // packets played to their end since the last call, oldest first
    std::vector<Done> flush();           // drops every packet not yet played (stopping the voice), oldest first
    void discontinuity() { discontinuity_ = true; }
    void pause(bool paused) { paused_ = paused; }
    bool paused() const { return paused_; }
    // Something of it was in the last block: cut off now, it ends in a step.
    bool sounding() const { return playing_ && !submix_ && !fresh_ && !paused_ && !starved(); }
    // Whether release() has an envelope to play out, or stops it at once.
    bool enveloped() const { return stage_ != Stage::Off; }
    // Going on after a pause: in from silence, as at a start.
    void come_in() { fresh_ = true; }
    bool starved() const { return stream_ && playing_ && packets_.empty(); }
    size_t packets_queued() const { return packets_.size(); }

private:
    // Renders frames into out (`dst` channels interleaved), channel c of the
    // voice scaled by to[c][d] into channel d.
    void render(const uint8_t* mem, size_t mem_size, float* out, uint32_t dst, const float to[2][2], uint32_t frames);
    // The voice's own signal for the block, one row a channel, through the
    // envelope and the filter, in scratch_; false if it's silent.
    bool process(const uint8_t* mem, size_t mem_size, uint32_t frames);
    void filter_source(const uint8_t* mem, size_t mem_size, uint32_t frames, bool hrtf3d);  // its parts
    void head_filter(uint32_t frames);
    void keep_past(uint32_t frames);
    bool settle_filters(uint32_t frames, uint32_t ch);
    void feed(Voice* submix, uint32_t frames);  // the processed signal into a submix's input
    float envelope_step();  // the envelope's level for one frame, advancing it
    void start_envelope();
    void begin();  // a voice starting: the envelope, the fade-in, clean filters
    void clear_filters();

    static constexpr uint64_t kEnvelopeUnit = 512;  // frames per envelope time unit
    Envelope eg_;
    enum class Stage : uint8_t { Off, Delay, Attack, Hold, Decay, Sustain, Release } stage_ = Stage::Off;
    uint64_t stage_frames_ = 0;  // frames into the stage
    uint64_t release_frames() const { return eg_.release * (kEnvelopeUnit - 32); }  // 15/16 of its time: it's silent by then
    float release_level(uint64_t block) const;
    float level_ = 1.0f;
    // The release: the level it began at and the one held first (in 2048ths),
    // and where the gain goes from and to over these 32 frames.
    uint32_t release_start_ = 0;
    float release_from_ = 1.0f, release_to_ = 1.0f;
    Filter filter_;
    Svf dls2_[2], peq_[2];          // per channel
    // Frequency conversion is pure and expensive; retain it while FC is
    // unchanged, independently for each filter and channel.
    struct FilterFrequency { uint32_t fc = UINT32_MAX; double value = 0; };
    std::array<FilterFrequency, 4> filter_frequencies_;
    double i3dl2_[2] = {};          // a 3D voice's direct and room one-pole states
    std::vector<float> room_;       // process(): a 3D voice's room path (routes 5 and 7)
    static constexpr uint32_t kGainRampFrames = 32;
    struct RouteGain {
        float start = 0.0f, target = -1.0f;  // -1 marks a route with no previous gain
        uint32_t elapsed = kGainRampFrames;
        float at(uint32_t frame) const {
            return start + (target - start) * float(frame) / float(kGainRampFrames);
        }
        // The gain for a level in millibels, worked out again only when the
        // level changes: it seldom does, and there are some 340 routes a block.
        float level(int64_t millibels, float listener) {
            if (millibels != level_for) level_for = millibels, level_gain = float(attenuation_gain(attenuation_for(millibels))) / 16384.0f;
            return level_gain * listener;
        }
        int64_t level_for = INT64_MIN;
        float level_gain = 0.0f;
        // Towards g from where it is, or from silence for a voice just started.
        void aim(float g, bool fresh) {
            if (!fresh && target == g) return;
            const float from = fresh ? 0.0f : target < 0.0f ? g : elapsed < kGainRampFrames ? at(elapsed) : target;
            start = from, target = g, elapsed = from == g ? kGainRampFrames : 0;
        }
    };
    std::vector<RouteGain> route_gain_;
    RouteGain feed_gain_;           // into its output buffer (feed)
    bool fresh_ = true;             // a new voice fades in over its first frame
    std::vector<float> scratch_;     // process(): channel rows
    // A 3D voice's filter reaches 31 taps back, past a delay of up to 63 frames.
    static constexpr uint32_t kHrtfReach = 31 + 63;
    std::vector<float> hrtf_history_;  // the last kHrtfReach - 1 frames of a 3D voice's signal, for its filter (and of a mono submix's: keep_past)
    bool past_kept_ = false;           // the filter comes on with that history (mix_changed), not with silence before it
    // The filter last applied (none: not live), and while it fades from the
    // one before (hrtf_faded_ of kGainRampFrames), that one, its delay in it.
    bool hrtf_live_ = false;
    uint8_t hrtf_taps_[2][31] = {};
    int32_t hrtf_itd_ = 0;
    uint32_t hrtf_faded_ = kGainRampFrames;
    float hrtf_from_[2][kHrtfReach] = {};
    // process() found the block all zeros without working it out: mix only
    // moves the gains on. And for how many frames the filters have rested.
    bool quiet_ = false;
    float peak_ = 0.0f;
    Level level_now_;
    void follow(const float* row, float g, uint32_t frames);
    uint32_t rest_ = kHrtfReach;
    std::vector<float> hrtf_out_;      // process(): the left and right ears' rows
    std::vector<float> hrtf_ext_;      // process(): the history and the block, in a row
    std::vector<float> inter_;         // process(): the resampled source, interleaved
    std::vector<float> window_;        // render(): the source frames around the cursor, left and right

    void decode_frame(const uint8_t* mem, size_t mem_size, uint64_t frame, float* lr);
    // The same, the data of the frame's buffer or packet (at `base`) and its index there known.
    void decode_at(const uint8_t* mem, size_t mem_size, uint64_t base, uint64_t local, uint64_t frame, float* lr);
    // The last frames decoded, by index (direct-mapped): the resampler
    // reads 8 around each position, and a stream's are still wanted after
    // their packet has been retired. The history is cleared at a restart.
    struct RecentFrame {
        uint64_t frame = UINT64_MAX;
        float lr[2] = {};
    };
    std::array<RecentFrame, 16> recent_;
    void reset_stream_cache();
    uint64_t region_end() const;
    double resample_step();
    int32_t resample_pitch_ = 0;
    double resample_step_ = 1.0;

    Format format_;
    uint32_t data_ = 0, bytes_ = 0;
    uint64_t play_start_ = 0, loop_start_ = 0;  // in frames
    std::optional<uint64_t> play_len_, loop_len_;  // unset: use the end of the enclosing region
    double pos_ = 0;  // in frames from the buffer's start
    bool wrapped_ = false;  // it came there round a loop: the loop's end is what sounded before its start
    bool playing_ = false, looping_ = false;
    bool submix_ = false;
    std::vector<float> input_;
    friend class Endings;
    std::vector<float> ending_;  // what voices cut off have yet to play into it, from the next block on
    // The ADPCM block last decoded, per channel.
    uint64_t cached_block_ = UINT64_MAX;
    std::array<std::array<int16_t, 64>, 2> block_{};
    // Ordinary buffers can be rewritten by the guest between mix calls.
    uint64_t cached_block_addr_ = 0;
    uint32_t cached_block_bytes_ = 0;
    std::array<uint8_t, 72> cached_block_source_{};  // 36 bytes per channel
    // Streaming: the packets queued, each covering frames [first, first + frames).
    struct Packet {
        uint32_t addr, bytes, id;
        uint64_t first, frames;
    };
    bool stream_ = false, discontinuity_ = false, paused_ = false;
    std::deque<Packet> packets_;
    uint64_t queued_end_ = 0;  // the frame after the last one queued
    std::vector<Done> completed_;
    void render_stream(const uint8_t* mem, size_t mem_size, float* out, uint32_t dst, const float to[2][2], uint32_t frames);
    void retire_played();
};

// The last of voices that are cut off. Stopped in the middle of its wave, a
// voice without an envelope ended in a step, a click as high as the wave stood
// there (0.16 of full scale where a message cuts a ditty off). What it would
// have played in the next 5 ms is worked out as it is stopped, while its data
// is still there, brought down to silence, and mixed into the blocks after.
class Endings {
public:
    static constexpr uint32_t kFrames = 240;
    // `v` is about to stop: with a submix it feeds, into that one's input too, as Voice::mix.
    void add(const Voice& v, const uint8_t* mem, size_t mem_size, Voice* submix = nullptr);
    // The next block's part of them, into its bins.
    void mix(Bins& out);

private:
    Bins rest_, last_;
    uint32_t at_ = kFrames;  // how much of rest_ has been mixed
};

// The I3DL2 environmental reverb (the APU's DSP runs it from the game's
// effects image; here natively, with the same parameters): DSI3DL2LISTENER's
// room and high-frequency room levels, decay time and its HF ratio,
// reflections and their delay, reverb and its delay, diffusion, density
// and the HF reference. Its input is the I3DL2 mix bin; its output four
// decorrelated channels into the front and back speaker bins.
struct I3dl2Params {
    int32_t room = -10000, room_hf = 0;
    float room_rolloff = 0, decay_time = 1.49f, decay_hf_ratio = 0.83f;
    int32_t reflections = -2602;
    float reflections_delay = 0.007f;
    int32_t reverb = 200;
    float reverb_delay = 0.011f, diffusion = 100, density = 100, hf_reference = 5000;
    bool operator==(const I3dl2Params&) const = default;
};
class I3dl2Reverb {
public:
    I3dl2Reverb();
    // New parameters while it runs come in over kFade frames, the old delays
    // and levels fading out under them (set again meanwhile: once that's
    // done); turned off, what still sounds fades out as long.
    void set(const I3dl2Params& p);
    bool on() const { return on_ && !closing_ && !(next_ && next_->room <= kVolumeMin); }
    // Reads bins.bin(kI3dl2), adds into the four speaker bins.
    void process(Bins& bins);

private:
    // process with no change of parameters coming in: frames i to n.
    void steady(const float* in, float* const out[4], uint32_t i, uint32_t n);
    static constexpr uint32_t kLines = 8, kFade = 1024;  // (21 ms)
    void apply(const I3dl2Params& p);
    void clear();
    I3dl2Params p_;
    bool on_ = false;
    float in_lp_ = 0, in_lp_state_ = 0;
    std::vector<float> pre_;  // the input's delay line (reflections and the late reverb read it)
    uint32_t pre_pos_ = 0;
    // Frames in a row with nothing in or out of any delay line: once as many
    // as the longest (pre_) holds, they're all zeros.
    uint32_t silent_ = 0;
    // What a change of parameters would switch in one sample. from_: as they
    // were, while fade_ frames of the change are left.
    struct Shape {
        float in_gain = 0, reflections_gain = 0, late_gain = 0, diffusion = 0;
        uint32_t reflection_taps[4] = {}, late_delay = 0;
        float line_gain[kLines] = {};
    };
    Shape now_, from_;
    uint32_t fade_ = 0;
    bool closing_ = false;              // turned off, fading out
    std::optional<I3dl2Params> next_;   // set during a fade: taken up at its end
    struct Allpass { std::vector<float> buf; uint32_t pos = 0; float run(float x, float g); };
    Allpass diffusers_[2];
    struct Line { std::vector<float> buf; uint32_t pos = 0; float lp = 0, state = 0; };
    Line lines_[kLines];
};

// The mix bins are the APU's 24-bit fixed point: a sample past full scale
// saturates there (the game sets no headroom on any bin). Holds every
// speaker and effect bin of a block to [−1, 1 − 2^−23].
void saturate(Bins& bins, uint32_t first_bin, uint32_t count);

// A peak limiter for the stereo fold of the speakers (ours: the console's
// stereo downmix isn't known), which adds the centre and back bins into
// the front pair and can pass full scale where no speaker does. Below full
// scale it changes nothing, sample for sample (after its 1.5 ms delay);
// above, the gain comes down to hold the peak at full scale, reached in
// the delay's time so nothing clips, and recovers over about 50 ms.
// With more channels than two (Finish) one gain holds them all.
class Limiter {
public:
    static constexpr uint32_t kLookahead = 72;  // 1.5 ms
    explicit Limiter(uint32_t channels = 2) : channels_(channels), delay_(size_t(channels) * kLookahead, 0.0f) {}
    void process(float* io, uint32_t frames);  // interleaved, in place

private:
    uint32_t channels_;
    std::vector<float> delay_;
    std::vector<float> need_ = std::vector<float>(kLookahead, 1.0f);  // the gain each delayed frame needs
    uint32_t below_ = 0;  // how many of need_ are under 1: none, at unity gain, and the frame passes as it is
    uint32_t pos_ = 0;
    double gain_ = 1.0;  // double: the release's last steps are smaller than a float's near 1
};

// Night mode: quiet sounds brought up and loud ones down, for playing low.
// Over -36 dB the level rises a third as fast as the game's, everything 12 dB
// up with it: -40 dB comes out at -28, -20 at about -19, full scale at -12.
// The level is the loudest channel's over 32 frames, falling back over about
// 400 ms so the gain doesn't follow a single wave, and one gain serves every
// channel, so sounds stay where they are. The sound waits 64 frames (1.3 ms):
// a bang after a quiet moment would otherwise be out, 12 dB up and past full
// scale, before its level was known.
class NightMode {
public:
    static constexpr uint32_t kHop = 32, kWait = 2 * kHop;
    void process(float* io, uint32_t channels, uint32_t frames);  // interleaved, in place

private:
    std::vector<float> waiting_;  // kWait frames, interleaved
    uint32_t wait_at_ = 0;
    float peak_ = 0, level_ = 0;
    float from_ = 1, to_ = 1;  // the gain over this hop
    uint32_t at_ = 0;
    bool first_ = true;
};

// Headphones: the speakers' signals (not the 3D sounds' binaural ones, which
// are made for the ears already) as heard from speakers in a room, the front
// pair 30 degrees and the back pair 110 to the sides: each reaches the far
// ear a little later, quieter and duller, the back ones duller in both. As
// they are, a sound on one side is in one ear only, and the back is the same
// as the front.
class HeadphoneRoom {
public:
    // Adds the five speakers (front left, right, centre, back left, right) into stereo.
    void process(const float* const speakers[5], float* stereo, uint32_t frames);

private:
    static constexpr uint32_t kDelay = 32;  // a power of two over the longest delay (29 frames, 0.6 ms)
    float past_[4][kDelay] = {};            // front left, right, back left, right
    float far_[4] = {}, near_[2] = {};      // the low-passes: each to its far ear, the back pair to its near one
    uint32_t at_ = 0;
};

// What the player asks of the sound on its way to the speakers. As they start,
// what goes in comes out bit for bit.
struct FinishOptions {
    float volume = 1.0f;    // 0-1
    float boost = 1.0f;     // more than the console's level, the peaks held by a limiter
    float balance = 0.0f;   // -1 the left side only ... 1 the right only
    bool mono = false;      // the same in every ear: what one side has is heard on both
    bool night = false;
};
class Finish {
public:
    void set(const FinishOptions& o) { want_ = o; }
    // `channels` interleaved, in place: 2; 4 (the front pair, the back pair);
    // or 6 in the speaker bins' order.
    // The volume and balance move to new ones over 10 ms: set at once they
    // were a click, a crackle as the slider was dragged.
    void process(float* io, uint32_t channels, uint32_t frames);
    // The next frames don't go on from the last ones (they weren't played for a
    // while, or are another sound), the first `late` of them still being of before.
    void cut(uint32_t late = 0) { cut_ = true, late_ = late > late_ ? late : late_; }

private:
    static constexpr uint32_t kRamp = 480, kFade = 240;
    FinishOptions want_;
    // What a delay on the way (night mode's, a limiter's) still holds after a cut,
    // or its zeros as it is put in, isn't heard, and the sound comes in from
    // silence behind it: the queue's own way in (AudioOut::prime) begins too early for that.
    bool cut_ = false;
    uint32_t late_ = 0, hush_ = 0;  // hush_: frames of it left, kFade of them the way in
    bool first_ = true;
    float side_from_[2] = {1, 1}, side_to_[2] = {1, 1};  // the gain of the left and right sides
    uint32_t ramp_ = 0;        // frames of it left
    uint32_t channels_ = 0;    // of the limiter
    bool limiting_ = false;    // the limiter is in the way: once in, it stays (taking its delay out would skip)
    std::optional<Limiter> limiter_;
    NightMode night_;
    bool night_on_ = false;
};

// Xbox ADPCM: decodes one block (36 bytes per channel, channel headers then
// interleaved 4-byte groups) into 64 samples per channel.
void decode_xbox_adpcm_block(const uint8_t* block, uint32_t channels, int16_t out[][64]);

// Writes 16-bit PCM (stereo, or as many channels as given) at kOutputRate as a WAV file, growing as frames arrive.
class WavWriter {
public:
    explicit WavWriter(const std::string& path, uint32_t channels = 2);
    ~WavWriter();
    WavWriter(const WavWriter&) = delete;
    WavWriter& operator=(const WavWriter&) = delete;
    bool ok() const { return file_ && healthy_; }
    const std::string& error() const { return error_; }
    // False (and nothing more written) once anything fails: the error says what.
    bool write(const float* interleaved, uint32_t frames);
    bool close();  // finalise, flush and check fclose; idempotent

private:
    bool finish();
    bool fail(const char* message);
    bool healthy_ = true;
    std::string error_;
    std::FILE* file_ = nullptr;
    uint32_t channels_ = 2;
    uint64_t frames_ = 0;
};

}  // namespace qilin::audio
