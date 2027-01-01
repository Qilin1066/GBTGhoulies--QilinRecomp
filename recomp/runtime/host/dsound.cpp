// DirectSound (the XDK's DSOUND library), replaced natively over the audio
// engine (recomp/runtime/audio). docs/audio.md describes the design.
//
// XACT, lifted, calls these; so does the game, once. DirectSound on the Xbox
// programs the APU's voice processor and runs effects on its DSP; here the
// voices are the audio engine's, mixed in software, with the DSP's effects
// (the I3DL2 reverb) native. The audio clock is the runtime's (host::clock):
// the mixer runs on its own thread, a few milliseconds behind it, and on
// every DirectSound call it catches up to the time since the device was
// created, so a sound plays for as long as it does on the console and
// GetStatus reports its end when it comes. Under virtual time there's no
// mixer thread: the game's own threads bring the mix up to the clock, so a
// run hears the same every time. One lock covers the mixer's state; guest
// code (a stream's callback) never runs under it.
//
// Functions are found by name in this build's symbols; one the build
// doesn't have isn't registered, and each one's argument bytes are checked
// against what this build's function pops (xdk_ret_bytes.inc).
//
// Settings that change a voice's sound but aren't applied (LFOs, the
// multi envelope, mix bin headroom) are named once at run time if the game
// uses them. Anything not modelled at all stops the runtime with its name.
#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <optional>
#include <thread>
#include <cstdlib>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "audio.hpp"
#include "audio_out.hpp"
#include "clock.hpp"
#include "host.hpp"
#include "sched.hpp"
#include "short_memory.hpp"
#include "sound_log.hpp"
#include "spoken_text.hpp"
#include "strf.hpp"

namespace qilin::host {
namespace {

rt::Mem mem(const rt::Context& c) { return rt::Mem{c.mem, c.mem_size}; }
uint32_t ld(const rt::Context& c, uint32_t a) { return rt::ld32(mem(c), a, 0); }
uint16_t ld16(const rt::Context& c, uint32_t a) { return rt::ld16(mem(c), a, 0); }
void st(const rt::Context& c, uint32_t a, uint32_t v) { rt::st32(mem(c), a, v, 0); }

[[noreturn]] void unmodelled(const char* fn, const std::string& what) {
    static std::string why;
    why = strf("%s: %s isn't modelled yet", fn, what.c_str());
    rt::trap(0, why.c_str());
}

void notice_once(const std::string& what) {
    static std::set<std::string> said;
    if (said.insert(what).second) std::printf("qilin_run: audio: %s isn't applied yet\n", what.c_str());
}

constexpr uint32_t kDsOk = 0;
// E_OUTOFMEMORY, DSERR_FXUNAVAILABLE, E_INVALIDARG: what the library returns
// when its memory runs out, a hardware limit is reached, or a parameter is bad.
constexpr uint32_t kDsOutOfMemory = 0x8007000E, kDsFxUnavailable = 0x88780032, kDsInvalidParam = 0x80070057;
constexpr uint32_t kDsInvalidCall = 0x88780032;  // DSERR_INVALIDCALL, MAKE_DSHRESULT(50)
constexpr uint32_t kNotifyStop = 0xFFFFFFFFu;  // DSBPN_OFFSETSTOP
// XMEDIAPACKET status values (the XDK's: S_OK, E_PENDING, E_ABORT).
constexpr uint32_t kPacketSuccess = 0, kPacketPending = 0x8000000Au, kPacketFlushed = 0x80004004u;

// ---------------------------------------------------------------- objects
struct Buffer {
    uint32_t own = 0, own_bytes = 0;  // the memory DirectSound gave a buffer created with dwBufferBytes (0: the game's own)
    uint32_t refs = 1;
    uint32_t flags = 0;
    uint32_t output = 0;  // the submix buffer it feeds (SetOutputBuffer), or 0 for the mix bins
    audio::Voice voice;
    // A stream (CreateSoundStream): its callback and context, how many packets
    // it takes at once, and the packets submitted and not yet completed, by id.
    bool stream = false;
    bool resume_on_start = false;  // Pause(3) on a voice not yet running: resume when it starts
    bool synch_paused = false;     // Pause(2): until IDirectSound_SynchPlayback
    // Play with DSBPLAY_SYNCHPLAYBACK: armed, holding its looping flag, until
    // SynchPlayback starts it with the streams paused with Pause(2).
    std::optional<bool> synchronized_loop;
    uint32_t callback = 0, context = 0, max_packets = 0;
    struct Packet {
        uint32_t completed_size = 0, status = 0, event = 0, context = 0;  // XMEDIAPACKET's pointers and context
    };
    std::map<uint32_t, Packet> packets;
    bool flush_after_release = false;  // FlushEx with the envelope (flag 2): flush once the release has played
    // FlushEx with flag 4, as the original's voice flags 0x1000 and 0x2000:
    // the envelope released, then the stream held (reporting
    // DSSTREAMSTATUS_ENVELOPE, new packets queued but not started) until a
    // flush. XACT stops a cue's stream this way and waits for that status
    // before it flushes; without it the stream went on playing.
    bool hold_after_release = false, held = false;
    // DirectSound's 3D voice data (Set3DVoiceData): the DS3DVOICEDATA
    // dwords after its flags, as the original keeps them, and whether the
    // voice uses them (Use3DVoiceData).
    uint32_t d3[14] = {};
    bool has_3d = false, use_3d = false;
    // Play-cursor notifications (SetNotificationPositions): byte offsets in
    // the buffer, or kNotifyStop for when it stops, each with the event
    // object to signal; and where the cursor was when last looked at.
    struct Notify {
        uint32_t offset, event;
    };
    std::vector<Notify> notifies;
    uint32_t notify_pos = 0;
    bool notify_playing = false;
    // A submix (DSBCAPS_MIXIN) buffer's status: it mixes whatever feeds it
    // from the moment it's made, but GetStatus reports it playing only
    // between a Play and a Stop of its own, as the original's does (the
    // buffer's voice state, 0x1CDAFC, which nothing sets for a buffer never
    // played). XACT's sound sources are such buffers, never played, and a
    // source counts as free again once its status is 0 and no cue holds it.
    bool submix_played = false;
    int category = -1;       // XACT's, of the cue it plays (find_categories), or -1 while not known
    bool starving = false;   // a stream whose next packet is late (counted for the sound log)
    std::unique_ptr<audio::Voice> before;  // a source as it stood before its routes changed (routes_change)
    float shown = 0.0f;      // how loud it was lately (sounds_heard)
    SoundOf of;              // ... and who makes it, by its sound bank (find_categories)
    bool logged = false;     // the sound log has it playing
};

// A packet the mixer finished (or a flush dropped), waiting to be reported
// where the console would report it: in a DPC, so not while the processor's
// level is raised to DISPATCH_LEVEL or above.
struct Completion {
    uint32_t stream, id, bytes, status;
};

struct DirectSound {
    std::mutex m;  // everything below; never held while guest code runs
    uint32_t object = 0, refs = 0;
    std::map<uint32_t, std::unique_ptr<Buffer>> buffers;  // by guest address
    std::vector<uint32_t> spare_objects;                  // guest slots for object headers, free
    std::multimap<uint32_t, uint32_t> spare_memory;       // buffers' own memory, free: bytes -> address
    std::chrono::steady_clock::time_point epoch;
    platform::AudioOut* out = nullptr;  // the speakers, if there's a sound device
    uint64_t mixed = 0;  // output frames mixed so far
    uint32_t next_packet = 1;
    std::vector<Completion> completions;
    std::vector<uint32_t> notify_events;  // events of notification positions passed, to signal from a guest thread
    std::unique_ptr<audio::WavWriter> wav;
    std::string dump_path, log_path, heard_path;
    std::unique_ptr<audio::WavWriter> heard;  // what the speakers get (--dump-heard), with no device
    uint32_t heard_channels = 2;
    std::unique_ptr<SoundLog> log;            // --log-sounds
    float bins_peak = 0;                      // for the log: the loudest a speaker's bin was before it saturated
    uint8_t* mem = nullptr;  // guest RAM, for the mixer thread
    size_t mem_size = 0;
    bool over = false;       // stopped for good (stop): `mem` may be gone, and nothing is mixed any more
    audio::Bins bins;
    audio::Endings endings;  // of voices cut off (let_go)
    audio::I3dl2Reverb reverb;
    // SetI3DL2Listener with DS3D_DEFERRED: applied at the next commit.
    std::optional<audio::I3dl2Params> pending_i3dl2;
    audio::Limiter limiter;  // the stereo fold's
    audio::Limiter quad_limiter{4};  // the four speakers'
    SoundOptions options;    // the player's, with the volume in finish
    audio::HeadphoneRoom room;
    audio::Finish finish;
    std::vector<float> speakers, stereo, eight;
    uint32_t speakers_before = 0;  // the last block's
    // The speaker test (test_speakers): frames of it made, of how many.
    uint64_t test_at = 0, test_frames = 0;
    std::chrono::steady_clock::time_point test_started;
    std::thread mixer;
    std::atomic<bool> quit{false};
    float volume = 1.0f;                                 // the settings' volume (0-2), on what goes to the device
    uint64_t starved = 0;                                // times a stream had to wait for its next packet
    float peak = 0;                                      // the mix's loudest sample since the sound log last looked
    bool unheard = false;                                // a cutscene runs fast: mixed, and nothing of it played
    uint32_t comes_back = 0;                             // frames left of the sound's way back after one
    bool paused = false;                                 // the settings menu is up: nothing mixed, the clock stopped
    std::chrono::steady_clock::time_point paused_at;
    std::condition_variable wake;
    void stop() {
        if (mixer.joinable()) {
            quit = true;
            wake.notify_all();
            mixer.join();
        }
        const std::lock_guard lock(m);  // (a guest thread may be in a call)
        over = true;
        // (What is queued plays while the rest of the run is put away: the
        // window closed in play, it ended in a click.)
        if (out) out->settle();
        if (wav && !wav->close()) std::fprintf(stderr, "qilin: %s: %s\n", dump_path.c_str(), wav->error().c_str());
        wav.reset();
        if (heard && !heard->close()) std::fprintf(stderr, "qilin: %s: %s\n", heard_path.c_str(), heard->error().c_str());
        heard.reset();
        if (log) log->close(mixed);
        log.reset();
        out = nullptr;
    }
    // After a stop, for another run in this process (register_dsound): the
    // device, its buffers and the guest memory they play from were the last
    // one's. Kept, they were mixed on from memory that had been freed. So were
    // its captures' names (follow_sounds: this run's wrote over them) and what
    // the limiters and filters held of its sound. The player's options stay
    // (true: the finish has to be given them again).
    bool forget() {
        if (!over) return false;
        object = refs = 0;
        buffers.clear();
        spare_objects.clear();
        spare_memory.clear();
        completions.clear();
        notify_events.clear();
        mem = nullptr, mem_size = 0;
        endings = {};
        reverb = {};
        pending_i3dl2.reset();
        mixed = test_at = test_frames = 0;
        unheard = paused = false;
        comes_back = 0;
        log_path.clear(), heard_path.clear();
        heard_channels = 2;
        limiter = audio::Limiter();
        quad_limiter = audio::Limiter(4);
        room = {};
        finish = {};
        speakers_before = 0;
        starved = 0;
        peak = bins_peak = 0;
        quit = over = false;
        return true;
    }
    ~DirectSound() { stop(); }
};
DirectSound& ds() {
    static DirectSound d;
    return d;
}
using Lock = std::unique_lock<std::mutex>;

// Buffers' own memory kept for reuse (spare_memory) given back to the
// guest's contiguous memory: when an allocation fails, the cache goes first.
void free_spare_samples(DirectSound& d) {
    for (const auto& entry : d.spare_memory) vm().release(entry.second);
    d.spare_memory.clear();
}

// A buffer's own sample memory (CreateSoundBuffer's dwBufferBytes,
// SetBufferData's null data): a spare block of the same page footprint
// reused, else new contiguous memory, the cache freed and the allocation
// tried again if there's no room (a tiny sound mustn't keep a large freed
// block alive, and cached blocks mustn't stop a larger one). Cleared to
// silence when asked. Capacity 0 and address 0 when there's no room.
// (From SimpsonsRoadRage--QilinRecomp's.)
struct SampleStorage {
    uint32_t address = 0, capacity = 0;
};
SampleStorage allocate_samples(rt::Context& c, uint32_t bytes, bool clear) {
    if (!bytes || bytes > c.mem_size) return {};
    auto& spare = ds().spare_memory;
    SampleStorage storage;
    const auto pages = [](uint32_t size) { return (uint64_t(size) + VirtualMemory::kPage - 1) / VirtualMemory::kPage; };
    if (const auto it = spare.lower_bound(bytes); it != spare.end() && pages(it->first) == pages(bytes)) {
        storage = {it->second, it->first};
        spare.erase(it);
    } else {
        // As MmAllocateContiguousMemory: PAGE_READWRITE.
        storage = {contiguous(bytes, 0, 0xFFFFFFFFu, 0, 4, spare.empty()), bytes};
        if (!storage.address && !spare.empty()) {
            free_spare_samples(ds());
            storage.address = contiguous(bytes, 0, 0xFFFFFFFFu, 0, 4);
        }
    }
    if (!storage.address) return {};
    rt::check(mem(c), storage.address, bytes, 0);
    if (clear) {
        rt::traced(storage.address, bytes);
        std::memset(c.mem + storage.address, 0, bytes);  // a reused block's trailing bytes too
    }
    return storage;
}

// Guest memory for object headers, so the game and XACT hold real
// pointers: 64-byte slots carved from pages of contiguous memory, a
// released object's slot used again (the lock held). XACT makes and
// releases a buffer and a stream or two for every sound it plays. With no
// room for a new page, the buffers' memory cache is given back first.
constexpr uint32_t kObjectBytes = 64;
uint32_t guest_object(rt::Context& c) {
    DirectSound& d = ds();
    std::vector<uint32_t>& spare = d.spare_objects;
    if (spare.empty()) {
        uint32_t page = contiguous(0x1000, 0, kPhysicalLimit - 1, 0x1000, 4, d.spare_memory.empty());
        if (!page && !d.spare_memory.empty()) {
            free_spare_samples(d);
            page = contiguous(0x1000, 0, kPhysicalLimit - 1, 0x1000, 4);
        }
        if (!page) rt::trap(0, "DirectSound: out of guest memory for objects");
        for (uint32_t at = 0x1000; at >= kObjectBytes; at -= kObjectBytes) spare.push_back(page + at - kObjectBytes);
    }
    const uint32_t a = spare.back();
    spare.pop_back();
    std::memset(c.mem + a, 0, kObjectBytes);
    return a;
}
void free_guest_object(uint32_t a) { ds().spare_objects.push_back(a); }

Buffer& buffer(rt::Context& c, uint32_t a, const char* fn) {
    auto it = ds().buffers.find(a);
    if (it == ds().buffers.end()) unmodelled(fn, strf("a buffer the runtime didn't create (%08X)", a));
    (void)c;
    return *it->second;
}

// The audio clock: 48 kHz frames since DirectSoundCreate, on the runtime's clock.
uint64_t audio_now() {
    const DirectSound& d = ds();
    if (!d.object) return 0;
    if (d.paused) return uint64_t(std::chrono::duration<double>(d.paused_at - d.epoch).count() * audio::kOutputRate);
    return uint64_t(std::chrono::duration<double>(host::clock::now() - d.epoch).count() * audio::kOutputRate);
}

// The computer slept (or the whole process was held): the audio clock takes
// up where the mix stopped, as after a pause. Windows' steady clock runs on
// through a sleep, and the mixer, which is never seconds behind otherwise,
// mixed the whole of it on waking, the lock held: minutes with the game
// standing still for a night's sleep. (The lock held.)
void skip_sleep_locked() {
    DirectSound& d = ds();
    if (!d.object || d.over || d.paused || host::clock::is_virtual()) return;  // (over: the mix stays where it ended, and is no measure)
    constexpr uint64_t kSlept = 5 * audio::kOutputRate;
    const uint64_t now = audio_now();
    if (now <= d.mixed + kSlept) return;
    const std::chrono::duration<double> gap(double(now - d.mixed) / audio::kOutputRate);
    d.epoch += std::chrono::duration_cast<std::chrono::steady_clock::duration>(gap);
    if (d.out) d.out->prime();
    std::printf("qilin_run: sound: the computer slept or stood still for %.0f s; the sound goes on from where it was\n", gap.count());
}

// The APU's global sample counter (NV_PAPU_XGSCNT): 48 kHz frames since the
// APU started, which XACT reads directly as its clock. Here it's the mixer's
// clock, so XACT's timing and the sound it hears stay in step. (Under the
// lock: a sleep's gap must be out of it before XACT sees it, or XACT's clock
// would leap forward and then back.)
uint32_t apu_global_sample_count() {
    Lock lock_(ds().m);
    skip_sleep_locked();
    return uint32_t(audio_now());
}

// The categories of the game's sound banks (a byte of each sound's entry, as
// XACT keeps it), by what the disc's 78 banks have in each; 2, 8 and none
// (0xFF) are the effects.
enum Category : int {
    kRoomMusic = 0,  // the music while walking about, and a room's ambience in the world
    kFightMusic = 1,
    kCutscene = 3,   // a cutscene's whole sound, streamed
    kTextTune = 4,
    kDitty = 5, kJingle = 6, kScore = 7,
    kSpeech = 9,
};

// The player's volume for a voice, by what it plays. Movies: Bink makes its
// buffer with flags 0xA0 and nothing else does (XACT's have 0x400000 or
// 0x2000 in them). The rest by XACT's category; where that isn't known
// (Japan's build), a stream in stereo without 3D is music, since XACT streams
// its long waves from the disc and an effect in the world is mono, and
// everything else an effect. A submix keeps 1, since what feeds it has its own.
float listener_gain(const SoundOptions& o, const Buffer& b) {
    if (b.voice.submix()) return 1.0f;
    if (!b.stream && b.flags == 0xA0) return o.movies;
    const bool flat = b.stream && b.voice.format().channels == 2 && !(b.flags & 0x10) && !b.use_3d;
    switch (b.category) {
    case -1: case kRoomMusic: return flat ? o.music : o.effects;
    case kFightMusic: case kTextTune: case kDitty: case kJingle: case kScore: return o.music;
    case kCutscene: return o.movies;
    case kSpeech: return o.speech;
    default: return o.effects;
    }
}

// Finds the category of every sound XACT is playing, from its own lists: the
// engine's cues (a ring of nodes from the engine's +0x5C), each cue's sound
// entry (+0x10) with the category, and its tracks (+0x34, 0x88 bytes each),
// whose voices hold the DirectSound buffer or stream. A cue is in the list
// before it starts its voices. Read on the game's threads, the lock held;
// nothing is written, an address out of memory ends the search, and with the
// volumes as they start and no sounds shown nothing is looked for.
//
// A cue also says whose sound it is: its sound bank (+0x44, then +0x14 and
// +4, as 0x1C0A66 reads it to find the entry) is the file as it was loaded,
// "SDBK" at its start and its name at +0x28.
void find_categories(rt::Context& c) {
    DirectSound& d = ds();
    const SoundOptions& o = d.options;
    if (host::japan_layout() || (!o.show && !d.log && o.music == 1 && o.effects == 1 && o.movies == 1 && o.speech == 1)) return;
    const auto word = [&](uint32_t a) { return a >= 0x10000 && a % 4 == 0 && uint64_t(a) + 4 <= c.mem_size ? ld(c, a) : 0u; };
    constexpr uint32_t kEngine = 0x1C54F0, kMostCues = 512, kMostTracks = 32;
    const uint32_t engine = word(kEngine), head = engine + 0x5C;
    if (!engine) return;
    uint32_t cue = word(head);
    for (uint32_t k = 0; k < kMostCues && cue && cue != head; ++k, cue = word(cue)) {
        const uint32_t sound = word(cue + 0x10), tracks = word(cue + 0x34);
        if (!sound || !tracks) continue;
        const uint32_t about = word((sound + 8) & ~3u), after = word(((sound + 8) & ~3u) + 4);
        const uint64_t bytes = (uint64_t(after) << 32 | about) >> (8 * (sound & 3));
        const uint32_t count = uint32_t(bytes & 0xFF), category = uint32_t(bytes >> 16 & 0xFF);
        if (category > kSpeech && category != 0xFF) continue;
        SoundOf of;
        std::string which;  // for the log: the bank, the cue and the sound of it
        if (o.show || d.log) {
            const uint32_t in = word(cue + 0x44), held = in ? word(in + 0x14) : 0, bank = held ? word(held + 4) : 0;
            if (const std::string name = sound_bank_name(c.mem, c.mem_size, bank); !name.empty()) {
                of = sound_of(name, word(in + 0x18) & 0xFFFF);
                if (d.log) which = strf("%s:%u/%u", name.c_str(), word(in + 0x18) & 0xFFFF, word(cue + 0x24) & 0xFFFF);
            }
        }
        for (uint32_t t = 0; t < std::min(count, kMostTracks); ++t) {
            const uint32_t voice = word(tracks + t * 0x88 + 4);
            if (!voice) continue;
            for (const uint32_t at : {voice + 0x1C, voice + 0x20})
                if (const uint32_t object = word(at))
                    if (const auto it = d.buffers.find(object); it != d.buffers.end()) {
                        it->second->category = int(category), it->second->of = of;
                        if (d.log && !which.empty()) d.log->name(object, which, int(category));
                    }
        }
    }
}

void finish_options(DirectSound& d) {
    d.finish.set({std::min(d.volume, 1.0f), std::max(d.volume, 1.0f), d.options.balance, d.options.mono, d.options.night});
}

// A block for the speakers (2, 4 or 6 of them), with the player's options on it, to the device.
constexpr uint32_t kComesBack = audio::kOutputRate / 10;
void play_out(DirectSound& d, std::vector<float>& block, uint32_t speakers, uint32_t n) {
    for (uint32_t i = 0; i < n && d.comes_back; ++i, --d.comes_back)
        for (uint32_t k = 0; k < speakers; ++k) block[size_t(i) * speakers + k] *= 1.0f - float(d.comes_back) / float(kComesBack);
    d.finish.process(block.data(), speakers, n);
    if (!d.out) {
        if (!d.heard->write(block.data(), n)) {
            std::fprintf(stderr, "qilin: %s: %s; capture stopped\n", d.heard_path.c_str(), d.heard->error().c_str());
            d.heard.reset();
        }
        return;
    }
    if (d.out->channels() != 8) return d.out->push(block.data(), n);
    // 7.1: the back pair from the sides and the back together, at -3 dB each.
    d.eight.resize(size_t(n) * 8);
    for (uint32_t i = 0; i < n; ++i) {
        const float* f = &block[size_t(i) * 6];
        float* o = &d.eight[size_t(i) * 8];
        for (uint32_t k = 0; k < 4; ++k) o[k] = f[k];
        o[4] = o[6] = f[4] * 0.70710678f, o[5] = o[7] = f[5] * 0.70710678f;
    }
    d.out->push(d.eight.data(), n);
}
// The speakers a block is made for: 7.1 is 5.1 as far as play_out.
uint32_t speakers_of(const DirectSound& d) { return d.out ? std::min(d.out->channels(), 6u) : d.heard ? d.heard_channels : 2; }
// ... and a movie's bins: in mono it's the front pair that plays, whatever is
// there, so it's as on two speakers. All six of Bink's added up there: the left
// 4.6 dB louder than the right on 5.1, and all of it 6 dB up on four speakers.
uint32_t movie_speakers(const DirectSound& d) { return d.options.mono ? 2 : speakers_of(d); }

// mix() with the voice's bins as they are; a movie's, those the speakers have use for.
template <class Mix>
void with_bins(Buffer& b, uint32_t speakers, const Mix& mix) {
    std::vector<audio::MixBinVolume>& bins = b.voice.mix_bins;
    if (speakers == 6 || b.stream || b.flags != 0xA0 || b.voice.format().channels != 2 || bins.size() != 6) return mix();
    const std::vector<audio::MixBinVolume> all = std::exchange(bins, audio::movie_bins(bins, speakers));
    mix();
    bins = all;
}

// The voice is about to be cut off (stopped without an envelope, flushed, let
// go of, paused): its next 5 ms, brought down to silence, are kept to be mixed,
// so that it doesn't end in a click. The original tells the voice to be off
// (0x1CD122) or to be released with a release of no length (0x1CC34C) and
// leaves it at that: so do we with frame_rate = original. (The lock held, the
// mix up to now.)
void let_go(Buffer& b) {
    DirectSound& d = ds();
    if (d.over || d.options.console || !b.voice.sounding()) return;
    if (const auto to = d.buffers.find(b.output); b.output && to != d.buffers.end()) return d.endings.add(b.voice, d.mem, d.mem_size, &to->second->voice);
    with_bins(b, movie_speakers(d), [&] { d.endings.add(b.voice, d.mem, d.mem_size); });
}

// The bins or the 3D processing of a source (a submix) may be about to change
// while a sound plays into it: XACT gives a sound its place some time after
// it began, with a camera's cut or a scene's start. How the source stood is
// kept, so that the next block goes from the one to the other over 32 frames:
// the new bins had their full gains and the head-related filter its place in
// one sample. (The lock held.)
void routes_change(Buffer& b) {
    if (!ds().options.console && !b.before && b.voice.resounding()) b.before = std::make_unique<audio::Voice>(b.voice);
}

// One block of the mix: every voice into the bins (submixes' sources
// first, into their inputs too), the reverb on its bin, the crosstalk canceller's
// inputs to their speakers (the binaural signal as it is: the canceller,
// for speakers, isn't applied), then the speakers to the device: 5.1 as
// they are (front left, right, centre, LFE, back left, right: SDL's
// order too), or folded to stereo (the centre at -3 dB into both, the
// back bins into their sides, the LFE left out) through a peak limiter; four
// speakers have the centre folded so and the back pair their own.
// The bins saturate where the console's do: 24-bit, after the voices and
// after the DSP's effects. The game's mix passes full scale at times (its
// front bins alone reach 1.33 in the attract sequence) and saturates there
// on the console too; the fold, ours, would add to it, and the limiter
// takes that out without changing anything below full scale.
void mix_block(DirectSound& d, uint32_t n) {
    d.bins.clear(n);
    for (auto& [addr, b] : d.buffers) {
        b->voice.listener_gain = listener_gain(d.options, *b);
        b->voice.measured = d.options.show && b->use_3d && b->voice.three_d.hrtf;
        b->voice.followed = d.log != nullptr;
        if (b->voice.submix()) b->voice.clear_input(n);
    }
    for (auto& [addr, b] : d.buffers)
        if (b->output) b->voice.mix(d.mem, d.mem_size, d.bins, n, &d.buffers.at(b->output)->voice);
    const uint32_t speakers = speakers_of(d);
    for (auto& [addr, b] : d.buffers)
        if (!b->output) {
            if (const auto before = std::exchange(b->before, nullptr); before && !b->voice.same_routes(*before)) b->voice.mix_changed(*before, d.bins, n);
            else with_bins(*b, movie_speakers(d), [&] { b->voice.mix(d.mem, d.mem_size, d.bins, n); });
        }
    d.endings.mix(d.bins);
    for (uint32_t used = d.bins.used; used; used &= used - 1)
        audio::saturate(d.bins, uint32_t(std::countr_zero(used)), 1);  // the voice processor's 24-bit mix buffer (zeros stay as they are)
    d.reverb.process(d.bins);
    // More speakers take the bins as they are: the fold is for stereo, and
    // for the capture, which is always in it.
    const bool fold = speakers == 2 || d.wav;
    // For headphones, the speakers' bins are heard as from a room, before the
    // binaural ones, made for the ears, are added to them.
    const bool room = d.options.headphones && speakers == 2;
    if (fold) d.stereo.assign(size_t(n) * 2, 0.0f);
    if (room) {
        const float* const bins[5] = {d.bins.bin(audio::kFrontLeft), d.bins.bin(audio::kFrontRight), d.bins.bin(audio::kFrontCenter),
                                          d.bins.bin(audio::kBackLeft), d.bins.bin(audio::kBackRight)};
        d.room.process(bins, d.stereo.data(), n);
        for (uint32_t k = 0; k < 4; ++k) {
            const float* from = d.bins.bin(audio::kXtlkFrontLeft + k);
            for (uint32_t i = 0; i < n; ++i) d.stereo[2 * i + (k & 1)] += from[i];
        }
    }
    static constexpr uint32_t kXtlkTo[4] = {audio::kFrontLeft, audio::kFrontRight, audio::kBackLeft, audio::kBackRight};
    for (uint32_t k = 0; k < 4; ++k) {
        const float* from = d.bins.bin(audio::kXtlkFrontLeft + k);
        float* to = d.bins.bin(kXtlkTo[k]);
        for (uint32_t i = 0; i < n; ++i) to[i] += from[i];
    }
    if (d.log)
        for (uint32_t i = 0; i < 6 * n; ++i) d.bins_peak = std::max(d.bins_peak, std::fabs(d.bins.data[i]));
    audio::saturate(d.bins, 0, 6);  // the DSP's 24-bit outputs
    const float* fl = d.bins.bin(audio::kFrontLeft);
    const float* fr = d.bins.bin(audio::kFrontRight);
    const float* fc = d.bins.bin(audio::kFrontCenter);
    const float* lfe = d.bins.bin(audio::kLowFrequency);
    const float* bl = d.bins.bin(audio::kBackLeft);
    const float* br = d.bins.bin(audio::kBackRight);
    if (fold) {
        if (!room)
            for (uint32_t i = 0; i < n; ++i) {
                d.stereo[2 * i] = fl[i] + fc[i] * 0.70710678f + bl[i];
                d.stereo[2 * i + 1] = fr[i] + fc[i] * 0.70710678f + br[i];
            }
        d.limiter.process(d.stereo.data(), n);
        if (d.wav && !d.wav->write(d.stereo.data(), n)) {
            std::fprintf(stderr, "qilin: %s: %s; capture stopped, playback continues\n", d.dump_path.c_str(), d.wav->error().c_str());
            d.wav.reset();
        }
    }
    if (speakers == 4) {
        d.speakers.resize(size_t(n) * 4);
        for (uint32_t i = 0; i < n; ++i) {
            float* o = &d.speakers[size_t(i) * 4];
            o[0] = fl[i] + fc[i] * 0.70710678f, o[1] = fr[i] + fc[i] * 0.70710678f, o[2] = bl[i], o[3] = br[i];
        }
        d.quad_limiter.process(d.speakers.data(), n);
    } else if (speakers == 6) {
        d.speakers.resize(size_t(n) * 6);
        for (uint32_t i = 0; i < n; ++i) {
            float* o = &d.speakers[size_t(i) * 6];
            o[0] = fl[i], o[1] = fr[i], o[2] = fc[i], o[3] = lfe[i], o[4] = bl[i], o[5] = br[i];
        }
    }
    // (Another device's speakers: this layout's limiter has held its last frames since it was last used.)
    if (const uint32_t before = std::exchange(d.speakers_before, speakers); before && before != speakers) d.finish.cut(speakers < 6 ? audio::Limiter::kLookahead : 0);
    std::vector<float>& played = speakers > 2 ? d.speakers : d.stereo;
    for (float x : played) d.peak = std::max(d.peak, std::fabs(x));
    if ((d.out || d.heard) && !d.unheard) play_out(d, played, speakers, n);
}

// The speaker test, while the sound is paused: a tone of 0.4 s from each
// speaker, round the room, with the player's volume, balance and mono on it
// (the lock held).
void test_block(DirectSound& d) {
    if (d.test_at >= d.test_frames) return;
    constexpr uint32_t kTone = audio::kOutputRate * 2 / 5, kGap = audio::kOutputRate / 5, kEdge = 960;
    const uint32_t channels = d.out ? speakers_of(d) : 0;
    if (!d.paused || !channels) {
        d.test_at = d.test_frames;
        return;
    }
    static constexpr uint32_t kRound[5] = {0, 2, 1, 5, 4};  // front left, centre, front right, back right, back left
    static constexpr uint32_t kFour[4] = {0, 1, 3, 2};
    const uint64_t due = uint64_t(std::chrono::duration<double>(host::clock::now() - d.test_started).count() * audio::kOutputRate);
    if (due > d.test_at + audio::kOutputRate / 2) {  // the mixer was held up: not all at once
        d.test_at = d.test_frames;
        d.out->settle();
        return;
    }
    const uint32_t n = uint32_t(std::min(due, d.test_frames) - d.test_at);
    if (!n) return;
    std::vector<float> block(size_t(n) * channels, 0.0f);
    for (uint32_t i = 0; i < n; ++i) {
        const uint64_t at = d.test_at + i;
        const uint32_t step = uint32_t(at / (kTone + kGap)), within = uint32_t(at % (kTone + kGap));
        if (within >= kTone) continue;
        const uint32_t speaker = channels == 6 ? kRound[step % 5] : channels == 4 ? kFour[step % 4] : step % 2;
        const double edge = std::min(1.0, double(std::min(within, kTone - within)) / kEdge);
        block[size_t(i) * channels + speaker] = float(0.2 * edge * std::sin(double(within) * 440.0 * 6.283185307179586 / audio::kOutputRate));
    }
    play_out(d, block, channels, n);
    d.test_at += n;
    if (d.test_at >= d.test_frames) d.out->settle();
}

// The cursor moved, or the voice started or stopped, between mix blocks
// (Play, Stop, SetCurrentPosition, SetBufferData; the lock held): the next
// block judges its notifications from here. Without it a Stop fired every
// offset past the stop point, a jump every offset between the old and the
// new cursor, and the block after a Play none at all. A stop signals
// DSBPN_OFFSETSTOP, as the original's does, and no offset on the way.
void notify_moved(Buffer& b) {
    if (b.notifies.empty()) return;
    const bool on = b.voice.playing();
    if (b.notify_playing && !on)
        for (const Buffer::Notify& note : b.notifies)
            if (note.offset == kNotifyStop) ds().notify_events.push_back(note.event);
    b.notify_pos = b.voice.position_bytes();
    b.notify_playing = on;
}

// ---- the sound log (--log-sounds; every call with the lock held)
SoundLog::State log_state(const DirectSound& d, const Buffer& b) {
    SoundLog::State s;
    s.volume = b.voice.volume - b.voice.headroom;
    s.pitch = b.voice.pitch + (b.voice.three_d.active ? b.voice.three_d.pitch_offset : 0);
    s.looping = b.voice.looping(), s.waiting = b.voice.starved(), s.paused = b.voice.paused();
    // XACT's sounds in the world play into a submix that has the place.
    const Buffer* at = &b;
    if (const auto it = d.buffers.find(b.output); b.output && it != d.buffers.end()) at = it->second.get();
    if (at->use_3d && at->has_3d) {
        s.placed = true;
        int32_t loudest = audio::kVolumeMin;
        for (const audio::MixBinVolume& m : at->voice.mix_bins) loudest = std::max(loudest, m.volume + at->voice.three_d.bin_offset[m.bin]);
        const audio::Voice3d& own = b.voice.three_d;
        s.away = loudest + (at != &b ? at->voice.volume - at->voice.headroom + (own.active ? own.base : 0) : 0);
        s.azimuth = std::bit_cast<float>(at->d3[10]);
        if (!std::isfinite(s.azimuth)) s.azimuth = 0;
    }
    return s;
}
void log_start(rt::Context& c, uint32_t address, Buffer& b, uint32_t data, uint32_t bytes) {
    DirectSound& d = ds();
    if (!d.log || b.voice.submix() || !b.voice.playing()) return;
    SoundLog::Start s;
    s.voice = address, s.kind = b.stream ? "stream" : b.flags == 0xA0 ? "movie" : "buffer";
    s.channels = b.voice.format().channels, s.rate = b.voice.format().rate, s.bytes = bytes;
    if (data < c.mem_size && bytes <= c.mem_size - data) {
        s.wave = 0x811C9DC5u;  // (FNV-1a)
        for (uint32_t i = 0; i < bytes; ++i) s.wave = (s.wave ^ c.mem[data + i]) * 0x01000193u;
    }
    for (const audio::MixBinVolume& m : b.voice.mix_bins) s.bins += strf("%s%u:%d", s.bins.empty() ? "" : " ", m.bin, m.volume);
    if (s.bins.empty()) s.bins = b.voice.mix_bins_explicit ? "none" : "0:0 1:0";
    if (b.output) s.bins += " source";
    d.log->start(d.mixed, s, log_state(d, b));
    b.logged = true;
    find_categories(c);  // (its name)
}
void log_end(uint32_t address, Buffer& b, const char* why) {
    if (std::exchange(b.logged, false) && ds().log) ds().log->end(ds().mixed, address, why);
}
void log_reverb(const audio::I3dl2Params& p) {
    if (DirectSound& d = ds(); d.log)
        d.log->note(d.mixed, strf("reverb: room %d (high %d), decay %.2f s, reflections %d, late %d", p.room, p.room_hf, double(p.decay_time), p.reflections, p.reverb));
}
// After a block: how each sound stands, and those that ended in it.
void log_block(DirectSound& d, uint32_t n) {
    if ((d.mixed + n) / audio::kOutputRate != d.mixed / audio::kOutputRate) {
        if (d.bins_peak > 1.0f) d.log->note(d.mixed, strf("the mix was past full scale in this second: %.2f", double(d.bins_peak)));
        d.bins_peak = 0;
    }
    std::map<uint32_t, audio::Voice::Level> submixes;
    for (auto& [address, b] : d.buffers)
        if (b->voice.submix()) submixes[address] = b->voice.take_level();
    for (auto& [address, b] : d.buffers) {
        if (b->voice.submix()) continue;
        const audio::Voice::Level level = b->voice.take_level();
        if (!b->logged) continue;
        SoundLog::State s = log_state(d, *b);
        s.loudest = level.loudest, s.last = level.last;
        if (const auto it = submixes.find(b->output); it != submixes.end()) s.loudest = it->second.loudest, s.last = it->second.last;
        d.log->block(address, n, s);
        if (!b->voice.playing()) log_end(address, *b, b->flush_after_release || b->hold_after_release ? "released" : "played out");
    }
}

// Brings the mix up to now (the lock held), in the APU's own steps of 32
// frames (0.67 ms): what a call changes is heard from the next one. Each of the
// game's calls mixed the frame or two since the last, a block at nearly the
// cost of 32 frames, on the game's own thread.
void catch_up_locked() {
    DirectSound& d = ds();
    if (!d.object || d.over) return;
    skip_sleep_locked();
    const uint64_t target = audio_now() & ~uint64_t(31);
    if (d.out && !d.unheard && target > d.mixed) d.out->prepare_catch_up(target - d.mixed);
    while (d.mixed < target) {
        const uint32_t n = uint32_t(std::min<uint64_t>(target - d.mixed, 256));
        mix_block(d, n);
        if (d.log) log_block(d, n);
        const float fall = 1.0f - float(n) / (0.3f * audio::kOutputRate);  // (a sound shown fades in 300 ms)
        for (auto& [addr, b] : d.buffers) {
            if (!b->notifies.empty()) {
                // The cursor's travel over this block: from notify_pos to
                // where it is now, around the buffer's end if it wrapped,
                // or to the end if the voice stopped.
                const bool on = b->voice.playing();
                const uint32_t prev = b->notify_pos, pos = b->voice.position_bytes();
                if (b->notify_playing) {
                    for (const Buffer::Notify& note : b->notifies) {
                        bool passed;
                        if (note.offset == kNotifyStop) passed = !on;
                        else if (!on) passed = note.offset >= prev;
                        else if (pos >= prev) passed = note.offset >= prev && note.offset < pos;
                        else passed = note.offset >= prev || note.offset < pos;
                        if (passed) d.notify_events.push_back(note.event);
                    }
                }
                b->notify_pos = pos;
                b->notify_playing = on;
            }
            if (b->voice.measured) {
                b->shown = std::max(b->voice.take_peak(), b->shown * fall);
                if (b->shown < 1e-4f) b->shown = 0.0f;
            } else {
                b->shown = 0.0f;
            }
            if (!b->stream) continue;
            if (const bool starving = b->voice.starved(); std::exchange(b->starving, starving) != starving && starving) ++d.starved;
            for (const audio::Voice::Done& done : b->voice.take_completed()) d.completions.push_back({addr, done.id, done.bytes, kPacketSuccess});
            if (b->hold_after_release && !b->voice.playing()) b->hold_after_release = false, b->held = true;
            if (b->flush_after_release && !b->voice.playing()) {
                b->flush_after_release = false;
                for (const audio::Voice::Done& done : b->voice.flush()) d.completions.push_back({addr, done.id, done.bytes, kPacketFlushed});
            }
        }
        d.mixed += n;
    }
}
void catch_up(rt::Context&) { catch_up_locked(); }

// The mixer's own thread: it keeps the mix (and the device's queue) up to
// the clock between the game's DirectSound calls. (Not under virtual time.)
void mixer_thread() {
    DirectSound& d = ds();
    platform::AudioOut::raise_thread_priority();
    Lock l(d.m);
    while (!d.quit) {
        catch_up_locked();
        if ((d.paused || d.unheard) && d.out) d.out->look_after();  // (nothing's mixed meanwhile)
        test_block(d);
        d.wake.wait_for(l, std::chrono::milliseconds(4));
    }
}

// Reports finished packets, as the console's DPC does: the completed size
// and status into the packet's words, its event signalled, the stream's
// callback called (pStreamContext, pPacketContext, dwStatus); and the
// events of notification positions the play cursors passed. Only below
// DISPATCH_LEVEL, as a DPC would wait for the level to drop.
void feed(Buffer& b, uint32_t to);
void drop_buffer(uint32_t a);
void deliver(rt::Context& c) {
    struct Call {
        uint32_t event, callback, context, packet_context, status;
    };
    std::vector<Call> calls;
    std::vector<uint32_t> events;
    {
        Lock l(ds().m);
        DirectSound& d = ds();
        if (d.completions.empty() && d.notify_events.empty()) return;
        if (rt::ld8(mem(c), c.fs_base + 0x24, 0) >= 2) return;  // the KPCR's Irql
        events.swap(d.notify_events);
        std::vector<Completion> now;
        now.swap(d.completions);
        for (const Completion& k : now) {
            auto it = d.buffers.find(k.stream);
            if (it == d.buffers.end()) continue;
            Buffer& b = *it->second;
            auto p = b.packets.find(k.id);
            if (p == b.packets.end()) continue;
            const Buffer::Packet pk = p->second;
            b.packets.erase(p);
            if (pk.completed_size) st(c, pk.completed_size, k.bytes);
            if (pk.status) st(c, pk.status, k.status);
            calls.push_back({pk.event, b.callback, b.context, pk.context, k.status});
            if (!b.refs && b.packets.empty()) {
                feed(b, 0);
                d.buffers.erase(it);
                free_guest_object(k.stream);
            }
        }
    }
    // Outside the lock: the event can switch threads, the callback is guest code.
    for (uint32_t e : events) sched::set_event(e, 0);  // (unboosted, as the packets' events)
    for (const Call& k : calls) {
        if (k.event) sched::set_event(k.event, 0);  // as KeSetEvent: what waits on it wakes (unboosted)
        if (k.callback) call_guest(c, k.callback, {k.context, k.packet_context, k.status});
    }
}

// ---------------------------------------------------------------- formats
// WAVEFORMATEX: wFormatTag, nChannels, nSamplesPerSec, nAvgBytesPerSec,
// nBlockAlign, wBitsPerSample, cbSize. The original (0x1C8D05) validates
// nothing and returns no error: it copies the channels, the rate and the
// block size (nBlockAlign, 0x1C8C8B) for PCM, the same with 4 bits for
// Xbox ADPCM whatever wBitsPerSample says (0x1C8C95), and leaves any other
// tag unset. What the runtime's voices can't play as the console would (more
// channels, other tags or sizes, a block size other than the one the mixer
// steps by) stops the runtime. The game's formats all come from DirectSound's
// own builders (XAudioCreatePcmFormat 0x1C8BDF, XAudioCreateAdpcmFormat
// 0x1C8C29) or, for Bink, as channels x bits / 8 (0x1AA2AF), so all pass.
audio::Format read_format(rt::Context& c, uint32_t wfx, const char* fn) {
    if (!wfx) unmodelled(fn, "no format (a null WAVEFORMATEX)");
    audio::Format f;
    const uint32_t tag = ld16(c, wfx), bits = ld16(c, wfx + 14);
    f.channels = ld16(c, wfx + 2);
    f.rate = ld(c, wfx + 4);
    if (f.channels < 1 || f.channels > 2) unmodelled(fn, strf("%u channels", unsigned(f.channels)));
    if (!f.rate) unmodelled(fn, "a format of 0 samples a second");
    if (tag == 1 && (bits == 8 || bits == 16)) {
        f.codec = audio::Format::Codec::Pcm;
        f.bits = bits;
    } else if (tag == 0x69) {
        f.codec = audio::Format::Codec::XboxAdpcm;
        f.bits = 4;
    } else {
        unmodelled(fn, strf("wave format tag %#x with %u bits", tag, bits));
    }
    const uint32_t block = ld16(c, wfx + 12);
    if (block != f.block_bytes()) unmodelled(fn, strf("a block size (nBlockAlign) of %u bytes, not %u", block, f.block_bytes()));
    return f;
}

// A new voice's headroom, as the original's settings start it (0x1C8249):
// none for a submix or effects-input buffer (flags 0x182000) or a 3D
// voice (0x200010), else 6 dB.
int32_t default_headroom(uint32_t flags) { return (flags & 0x182000) || (flags & 0x200010) ? 0 : 600; }

// DSMIXBINS: dwMixBinCount, lpMixBinVolumePairs ({dwMixBin, lVolume} each).
std::vector<audio::MixBinVolume> read_mix_bins(rt::Context& c, uint32_t p) {
    std::vector<audio::MixBinVolume> v;
    if (!p) return v;
    const uint32_t n = ld(c, p), pairs = ld(c, p + 4);
    for (uint32_t i = 0; i < n && i < 32; ++i) {
        const uint32_t bin = ld(c, pairs + 8 * i);
        v.push_back({bin, int32_t(ld(c, pairs + 8 * i + 4))});
        if (bin >= audio::kFxSend0) notice_once(strf("effect send %u (the effects image has only the I3DL2 reverb and the crosstalk canceller)", bin));
        if (bin >= audio::kMixBinCount) unmodelled("DirectSound", strf("mix bin %u", bin));
    }
    return v;
}

// ---------------------------------------------------------------- DirectSound
// HRESULT DirectSoundCreate(LPGUID, LPDIRECTSOUND*, LPUNKNOWN): the one
// device; a second create returns it with another reference, as on the Xbox.
void direct_sound_create(rt::Context& c) {
    Lock lock_(ds().m);
    DirectSound& d = ds();
    if (!d.object) {
        d.object = guest_object(c);
        d.epoch = host::clock::now();
        if (d.out) d.out->prime();
        d.mem = c.mem, d.mem_size = c.mem_size;
        // With virtual time the mix is brought up to the clock only from the
        // game's own threads (pump_audio, the calls), so completions come at
        // the same points every run.
        if (!host::clock::is_virtual()) d.mixer = needed_thread(mixer_thread);
        if (!d.log_path.empty()) {
            d.log = std::make_unique<SoundLog>(d.log_path);
            if (!d.log->ok()) std::fprintf(stderr, "qilin: %s: cannot open the sound log\n", d.log_path.c_str()), d.log.reset();
        }
        if (!d.heard_path.empty() && !d.out) {
            d.heard = std::make_unique<audio::WavWriter>(d.heard_path, d.heard_channels);
            if (!d.heard->ok()) std::fprintf(stderr, "qilin: %s: %s\n", d.heard_path.c_str(), d.heard->error().c_str()), d.heard.reset();
        }
        if (!d.dump_path.empty()) {
            d.wav = std::make_unique<audio::WavWriter>(d.dump_path);
            if (!d.wav->ok()) {
                std::fprintf(stderr, "qilin: %s: %s\n", d.dump_path.c_str(), d.wav->error().c_str());
                d.wav.reset();
            }
        }
        std::printf("qilin_run: DirectSound: %u Hz software mix %s, to %s%s%s\n", audio::kOutputRate,
                    host::clock::is_virtual() ? "on guest threads" : "on its own thread",
                    // (No device, muted or headless: "to stereo" read as if it played.)
                    !d.out ? "no sound device (muted)" : d.out->channels() == 2 ? "stereo" : d.out->channels() == 4 ? "four speakers" : d.out->channels() == 8 ? "7.1" : "5.1",
                    d.wav ? ", written to " : "", d.wav ? (d.dump_path + " (stereo)").c_str() : "");
    }
    ++d.refs;
    st(c, arg(c, 1), d.object);
    ret(c, kDsOk, 12);
}

// ULONG IDirectSound_AddRef(LPDIRECTSOUND): another reference to the one device.
void ds_add_ref(rt::Context& c) {
    Lock lock_(ds().m);
    DirectSound& d = ds();
    if (!d.object || arg(c, 0) != d.object) unmodelled("IDirectSound_AddRef", strf("an object that isn't the device (%08X)", arg(c, 0)));
    ret(c, ++d.refs, 4);
}

void ds_release(rt::Context& c) {
    Lock lock_(ds().m);
    DirectSound& d = ds();
    if (arg(c, 0) != d.object || d.refs == 0) unmodelled("IDirectSound_Release", "releasing an object that isn't the device");
    --d.refs;  // the device stays: freeing it isn't modelled, and a title creates it once
    ret(c, d.refs, 4);
}

// HRESULT IDirectSound_SetMixBinHeadroom(LPDIRECTSOUND, DWORD dwMixBin, DWORD dwHeadroom):
// the bin's headroom (its attenuation before the speakers), recorded.
void set_mix_bin_headroom(rt::Context& c) {
    Lock lock_(ds().m);
    if (arg(c, 2)) notice_once(strf("mix bin headroom (%u on bin %u)", arg(c, 2), arg(c, 1)));
    ret(c, kDsOk, 12);
}

// HRESULT IDirectSound_CreateSoundBuffer(LPDIRECTSOUND, LPCDSBUFFERDESC, LPDIRECTSOUNDBUFFER*, LPUNKNOWN)
// DSBUFFERDESC: dwSize, dwFlags, dwBufferBytes, lpwfxFormat, lpMixBins, dwInputMixBin.
void create_sound_buffer(rt::Context& c) {
    Lock lock_(ds().m);
    const uint32_t desc = arg(c, 1), out = arg(c, 2);
    const uint32_t flags = ld(c, desc + 4), bytes = ld(c, desc + 8), wfx = ld(c, desc + 12), bins = ld(c, desc + 16);
    if (flags & 0x80000) unmodelled("IDirectSound_CreateSoundBuffer", "an effects input buffer (DSBCAPS_FXIN)");
    auto b = std::make_unique<Buffer>();
    b->flags = flags;
    // (A buffer may have no format: a submix destination without one is mono.)
    const auto format = wfx ? std::optional(read_format(c, wfx, "IDirectSound_CreateSoundBuffer")) : std::nullopt;
    if (flags & 0x2000) {  // DSBCAPS_MIXIN: a submix destination, with the format's channels
        b->voice.make_submix(format ? format->channels : 1);
    } else if (format) {
        b->voice.set_format(*format);
    }
    b->voice.mix_bins = read_mix_bins(c, bins);
    b->voice.mix_bins_explicit = bins != 0;
    b->voice.headroom = default_headroom(flags);
    if (bytes) {
        // A buffer with its own memory: DirectSound allocates it (silence,
        // as the library's zeroed pool), and Lock hands out pointers into it.
        if (flags & 0x2000) unmodelled("IDirectSound_CreateSoundBuffer", "a submix buffer with its own memory");
        if (!wfx) unmodelled("IDirectSound_CreateSoundBuffer", "a buffer with its own memory and no format");
        // With no room, E_OUTOFMEMORY and no buffer, as the library's.
        const SampleStorage storage = allocate_samples(c, bytes, true);
        if (!storage.address) {
            st(c, out, 0);
            return ret(c, kDsOutOfMemory, 16);
        }
        b->own = storage.address, b->own_bytes = storage.capacity;
        b->voice.set_data(storage.address, bytes);
    }
    const uint32_t obj = guest_object(c);
    ds().buffers[obj] = std::move(b);
    st(c, out, obj);
    ret(c, kDsOk, 16);
}

// A voice holds a reference to the submix buffer it feeds, as the library's does (0x1C755E: AddRef on the new one, Release
// of the one before; its destructor, 0x1C7B6C, sends the voice back to the mix bins). So a submix the game has let go of
// lives on until the last voice that feeds it is gone or feeds another. (The lock held.)
void feed(Buffer& b, uint32_t to) {
    const uint32_t before = std::exchange(b.output, to);
    if (to) ++ds().buffers.at(to)->refs;
    if (before && --ds().buffers.at(before)->refs == 0) drop_buffer(before);
}

// The last reference is gone. (The lock held, and the mix up to now.)
void drop_buffer(uint32_t a) {
    Buffer& b = *ds().buffers.at(a);
    let_go(b);
    feed(b, 0);
    if (b.own) ds().spare_memory.emplace(b.own_bytes, b.own);
    log_end(a, b, "let go of");
    ds().buffers.erase(a);
    free_guest_object(a);
}

void buffer_release(rt::Context& c) {
    Lock lock_(ds().m);
    const uint32_t a = arg(c, 0);
    Buffer& b = buffer(c, a, "IDirectSoundBuffer_Release");
    const uint32_t refs = --b.refs;
    if (refs == 0) {
        catch_up(c);
        drop_buffer(a);
    }
    ret(c, refs, 4);
}

// ULONG IDirectSoundBuffer_AddRef(LPDIRECTSOUNDBUFFER)
void buffer_add_ref(rt::Context& c) {
    Lock lock_(ds().m);
    Buffer& b = buffer(c, arg(c, 0), "IDirectSoundBuffer_AddRef");
    ret(c, ++b.refs, 4);
}

// HRESULT IDirectSoundBuffer_SetBufferData(LPDIRECTSOUNDBUFFER, LPVOID pvBufferData, DWORD dwBufferBytes):
// the voice stopped and given the data. Null data with a size is memory
// DirectSound allocates (cleared here: newer libraries leave it
// uninitialised, so silence is as good as anything); E_OUTOFMEMORY and no
// data if there's no room. The buffer's own memory, from CreateSoundBuffer
// or an earlier null SetBufferData, goes back to the cache once other data
// replaces it.
void set_buffer_data(rt::Context& c) {
    Lock lock_(ds().m);
    catch_up(c);
    Buffer& b = buffer(c, arg(c, 0), "IDirectSoundBuffer_SetBufferData");
    if (b.voice.submix()) unmodelled("IDirectSoundBuffer_SetBufferData", "sample data for a submix buffer");
    let_go(b);
    b.voice.stop();
    log_end(arg(c, 0), b, "given other data");
    notify_moved(b);
    b.synchronized_loop.reset();
    uint32_t data = arg(c, 1);
    const uint32_t bytes = arg(c, 2);
    if (b.own && (data != b.own || bytes > b.own_bytes)) {
        ds().spare_memory.emplace(b.own_bytes, b.own);
        b.own = b.own_bytes = 0;
    }
    if (!data && bytes) {
        const SampleStorage storage = allocate_samples(c, bytes, true);
        if (!storage.address) {
            b.voice.set_data(0, 0);
            return ret(c, kDsOutOfMemory, 12);
        }
        data = b.own = storage.address;
        b.own_bytes = storage.capacity;
    }
    b.voice.set_data(data, bytes);
    ret(c, kDsOk, 12);
}

// HRESULT IDirectSoundBuffer_SetFormat(LPDIRECTSOUNDBUFFER, LPCWAVEFORMATEX)
void set_format(rt::Context& c) {
    Lock lock_(ds().m);
    catch_up(c);
    Buffer& b = buffer(c, arg(c, 0), "IDirectSoundBuffer_SetFormat");
    if (b.voice.submix()) unmodelled("IDirectSoundBuffer_SetFormat", "a submix buffer's format");
    b.voice.set_format(read_format(c, arg(c, 1), "IDirectSoundBuffer_SetFormat"));
    ret(c, kDsOk, 8);
}

// A 3D voice's volumes and pitch, as the original computes them from its
// 3D voice data (CMcpxVoiceClient's volume calculation, 0x1CBDC1): with
// d[k] the dword at 4·k, a base of d1 + d2; the crosstalk front bins
// d7 + d5 + d3 more, the crosstalk back bins d7 + d4, the centre d7 + d6 +
// d3, the I3DL2 send d8; each sum held to -10000..0 and added to the bin's
// volume. The pitch takes d9 (Doppler).
void apply_3d(Buffer& b) {
    audio::Voice3d& v = b.voice.three_d;
    v.active = b.use_3d && b.has_3d;
    const auto& d = b.d3;
    auto clamp = [](int64_t x) { return int32_t(std::clamp<int64_t>(x, audio::kVolumeMin, 0)); };
    auto s = [&](uint32_t k) { return int64_t(int32_t(d[k])); };
    const int32_t base = clamp(s(1) + s(2));
    for (uint32_t bin = 0; bin < audio::kMixBinCount; ++bin) v.bin_offset[bin] = base;
    v.base = base;  // (a submix's bin is one of these: 0x1CBF40)
    v.bin_offset[audio::kXtlkFrontLeft] = v.bin_offset[audio::kXtlkFrontRight] = clamp(s(7) + s(5) + s(3) + base);
    v.bin_offset[audio::kXtlkBackLeft] = v.bin_offset[audio::kXtlkBackRight] = clamp(s(7) + s(4) + base);
    v.bin_offset[audio::kFrontCenter] = clamp(s(7) + s(6) + s(3) + base);
    v.bin_offset[audio::kI3dl2] = clamp(s(8) + base);
    v.pitch_offset = int32_t(d[9]);
}

#define BUFFER_SETTER(name, bytes, ...)                 \
    void name(rt::Context& c) {                         \
        Lock lock_(ds().m);                             \
        catch_up(c);                                    \
        Buffer& b = buffer(c, arg(c, 0), #name);        \
        (void)b;                                        \
        __VA_ARGS__;                                    \
        ret(c, kDsOk, bytes);                           \
    }

BUFFER_SETTER(set_volume, 8, b.voice.volume = std::clamp(int32_t(arg(c, 1)), audio::kVolumeMin, 0))
BUFFER_SETTER(set_pitch, 8, b.voice.pitch = int32_t(arg(c, 1)))
BUFFER_SETTER(set_headroom, 8, b.voice.headroom = std::clamp(int32_t(arg(c, 1)), 0, 10000))
BUFFER_SETTER(set_mix_bins, 8, {
    const uint32_t bins = arg(c, 1);
    routes_change(b);
    b.voice.mix_bins = read_mix_bins(c, bins);
    b.voice.mix_bins_explicit = bins != 0;
})
// SetMixBinVolumes changes the volumes of bins the voice already feeds.
BUFFER_SETTER(set_mix_bin_volumes, 8, {
    for (const audio::MixBinVolume& v : read_mix_bins(c, arg(c, 1)))
        for (audio::MixBinVolume& m : b.voice.mix_bins)
            if (m.bin == v.bin) m.volume = v.volume;
})
BUFFER_SETTER(set_lfo, 8, notice_once("LFOs (pitch and amplitude modulation)"))
// DSENVELOPEDESC: dwEG (1 amplitude, 2 the multi envelope: pitch and
// filter), dwMode, dwDelay, dwAttack, dwHold, dwDecay, dwRelease,
// dwSustain, lPitchScale, lFilterCutOff.
BUFFER_SETTER(set_eg, 8, {
    const uint32_t p = arg(c, 1);
    if (ld(c, p) != 1) {
        notice_once("the multi envelope (pitch and filter modulation)");
    } else {
        audio::Envelope e;
        e.mode = ld(c, p + 4), e.delay = ld(c, p + 8) & 0xFFF, e.attack = ld(c, p + 12) & 0xFFF, e.hold = ld(c, p + 16) & 0xFFF;
        e.decay = ld(c, p + 20) & 0xFFF, e.release = ld(c, p + 24) & 0xFFF, e.sustain = ld(c, p + 28) & 0xFF;
        if (e.mode > 3) unmodelled("SetEG", strf("envelope mode %u", e.mode));
        b.voice.set_envelope(e);
    }
})
// DSFILTERDESC: dwMode, dwQCoefficient, adwCoefficients[4].
BUFFER_SETTER(set_filter, 8, {
    const uint32_t p = arg(c, 1);
    audio::Filter f;
    f.mode = ld(c, p), f.q = ld(c, p + 4);
    for (uint32_t k = 0; k < 4; ++k) f.coefficients[k] = ld(c, p + 8 + 4 * k);
    if (f.mode > 3) unmodelled("SetFilter", strf("filter mode %u", f.mode));
    b.voice.set_filter(f);
})
BUFFER_SETTER(use_3d_voice_data, 8, {
    routes_change(b);
    b.use_3d = arg(c, 1) != 0;
    apply_3d(b);
})
BUFFER_SETTER(set_loop_region, 12, b.voice.set_loop_region(arg(c, 1), arg(c, 2)))
BUFFER_SETTER(set_play_region, 12, b.voice.set_play_region(arg(c, 1), arg(c, 2)))
BUFFER_SETTER(set_current_position, 8, {
    b.voice.set_position(arg(c, 1));
    notify_moved(b);
})
BUFFER_SETTER(stop, 4, {
    b.synchronized_loop.reset();
    if (b.voice.submix()) b.submix_played = false;
    else let_go(b), b.voice.stop();
    log_end(arg(c, 0), b, "stopped");
    notify_moved(b);
})

// HRESULT Set3DVoiceData(LPDIRECTSOUNDBUFFER, LPCDS3DVOICEDATA): the 3D
// calculator's results (the game runs DirectSound's own, lifted), as the
// original (CDirectSoundVoice_Set3DVoiceData, 0x1C5E64) takes them: the
// flags, then each field the flags name (bit 0 d1; 1 d2; 2 d3, d4; 3 d5,
// d6; 4 d7, d8; 5 d9; 6 the head-related filter's two angles; 7 the 3D
// filter's coefficients). The head-related filter's taps and interaural
// delay come from the HRTF table the game selected (DirectSoundUseFullHRTF),
// through the original's own lookup (the function at 0x1E3B88, lifted),
// called before the mixer's lock is taken.
constexpr uint32_t kHrtfLookup = 0x1E3B88, kHrtfMode = 0x1E34AC, kHrtfAzimuthSplit = 0x32B100;
void set_3d_voice_data(rt::Context& c) {
    const char* fn = "Set3DVoiceData";
    const uint32_t a = arg(c, 0), p = arg(c, 1);
    const uint32_t flags = ld(c, p);
    // The head-related filter, when the angles change.
    bool hrtf = false;
    uint8_t taps[2][31] = {};
    int32_t itd = 0;
    if (flags & 0x40) {
        const uint32_t lookup = ld(c, host::layout_address(kHrtfLookup));
        if (!lookup) unmodelled(fn, "a 3D voice's angles before the game has chosen an HRTF table");
        const uint32_t mode = ld(c, host::layout_address(kHrtfMode));
        const uint32_t full = ((mode & 0xFFFF) == 2 || (mode & 0x10000)) ? 1 : 0;
        const uint32_t azimuth = ld(c, p + 0x28), elevation = ld(c, p + 0x2C);
        const uint32_t esp = c.esp;
        c.esp -= 16;  // the two coefficient pointers it returns, on the guest's stack
        const uint32_t out = c.esp;
        const uint32_t saved[4] = {c.eax, c.ecx, c.edx, c.ebx};
        call_guest(c, lookup, {azimuth, elevation, full, out});
        c.eax = saved[0], c.ecx = saved[1], c.edx = saved[2], c.ebx = saved[3];
        const uint32_t left = ld(c, out), right = ld(c, out + 4);
        c.esp = esp;
        for (uint32_t k = 0; k < 31; ++k) {
            taps[0][k] = rt::ld8(mem(c), left + k, 0);
            taps[1][k] = rt::ld8(mem(c), right + k, 0);
        }
        // The delay: the first table's when the azimuth is past the split, else the second's, negated.
        const float split = std::bit_cast<float>(ld(c, host::layout_address(kHrtfAzimuthSplit)));
        itd = std::bit_cast<float>(azimuth) >= split ? int32_t(rt::ld8(mem(c), left + 31, 0)) : -int32_t(rt::ld8(mem(c), right + 31, 0));
        hrtf = true;
    }
    Lock lock_(ds().m);
    catch_up(c);
    Buffer& b = buffer(c, a, fn);
    if (flags & 0xFF) {
        static constexpr uint8_t kFirst[8] = {1, 2, 3, 5, 7, 9, 10, 12}, kCount[8] = {1, 1, 2, 2, 2, 1, 2, 2};
        for (uint32_t bit = 0; bit < 8; ++bit)
            if (flags & (1u << bit))
                for (uint32_t k = 0; k < kCount[bit]; ++k) b.d3[kFirst[bit] + k] = ld(c, p + 4 * (kFirst[bit] + k));
        b.d3[0] = flags;
        b.has_3d = true;
    }
    // The I3DL2 filters' coefficients: the voice's FCB from here on, as the
    // original's SetFilter takes them from the 3D data (+0x30 bits 15:0,
    // +0x34 bits 31:16).
    if (flags & 0x80) {
        b.voice.three_d.fcb = b.d3[13] << 16 | (b.d3[12] & 0xFFFF);
        b.voice.three_d.fcb_set = true;
    }
    if (hrtf) {
        audio::Voice3d& v = b.voice.three_d;
        if (!v.hrtf || !v.active) routes_change(b);
        std::memcpy(v.taps, taps, sizeof taps);
        v.itd = itd;
        v.hrtf = true;
    }
    apply_3d(b);
    ret(c, kDsOk, 8);
}

// HRESULT IDirectSoundBuffer_SetFrequency(LPDIRECTSOUNDBUFFER, DWORD dwFrequency):
// the pitch for that rate (XAudioCalculatePitch), 0 the format's own.
BUFFER_SETTER(set_frequency, 8, {
    const uint32_t f = arg(c, 1);
    b.voice.pitch = audio::pitch_for_rate(f ? f : b.voice.format().rate);
})

// HRESULT IDirectSoundBuffer_GetCurrentPosition(LPDIRECTSOUNDBUFFER, LPDWORD pdwPlayCursor, LPDWORD pdwWriteCursor):
// the play cursor where the voice is; the write cursor with it (the APU
// reads the data as it plays, so writing is safe anywhere after it).
void get_current_position(rt::Context& c) {
    Lock lock_(ds().m);
    catch_up(c);
    Buffer& b = buffer(c, arg(c, 0), "IDirectSoundBuffer_GetCurrentPosition");
    const uint32_t pos = b.voice.position_bytes();
    if (arg(c, 1)) st(c, arg(c, 1), pos);
    if (arg(c, 2)) st(c, arg(c, 2), pos);
    ret(c, kDsOk, 12);
}

// HRESULT IDirectSoundBuffer_Lock(LPDIRECTSOUNDBUFFER, DWORD dwOffset, DWORD dwBytes,
//     LPVOID* ppvAudioPtr1, LPDWORD pdwAudioBytes1, LPVOID* ppvAudioPtr2, LPDWORD pdwAudioBytes2, DWORD dwFlags):
// the buffer's data is the game's own memory (SetBufferData), so a lock is
// pointers into it, wrapping at its end: DSBLOCK_FROMWRITECURSOR (1) from
// the play position, DSBLOCK_ENTIREBUFFER (2) all of it.
void lock_buffer(rt::Context& c) {
    const char* fn = "IDirectSoundBuffer_Lock";
    Lock lock_(ds().m);
    catch_up(c);
    Buffer& b = buffer(c, arg(c, 0), fn);
    const uint32_t size = b.voice.data_bytes(), flags = arg(c, 7);
    if (!size) unmodelled(fn, "locking a buffer without data");
    uint32_t offset = arg(c, 1), bytes = arg(c, 2);
    if (flags & 1) offset = b.voice.position_bytes();
    if (flags & 2) offset = 0, bytes = size;
    offset %= size;
    bytes = std::min(bytes, size);
    const uint32_t first = std::min(bytes, size - offset);
    st(c, arg(c, 3), b.voice.data_address() + offset);
    st(c, arg(c, 4), first);
    if (arg(c, 5)) st(c, arg(c, 5), bytes > first ? b.voice.data_address() : 0);
    if (arg(c, 6)) st(c, arg(c, 6), bytes - first);
    ret(c, kDsOk, 32);
}

// HRESULT IDirectSoundBuffer_Unlock(LPDIRECTSOUNDBUFFER, LPVOID, DWORD, LPVOID, DWORD):
// nothing to do: the mixer reads the memory as it plays.
void unlock_buffer(rt::Context& c) { ret(c, kDsOk, 20); }

// HRESULT IDirectSoundBuffer_SetOutputBuffer(LPDIRECTSOUNDBUFFER, LPDIRECTSOUNDBUFFER pOutputBuffer):
// the voice feeds a submix buffer (DSBCAPS_MIXIN) instead of the mix bins;
// null sends it back to the mix bins (the default).
void set_output_buffer(rt::Context& c) {
    Lock lock_(ds().m);
    const char* fn = "IDirectSoundBuffer_SetOutputBuffer";
    catch_up(c);
    Buffer& b = buffer(c, arg(c, 0), fn);
    const uint32_t to = arg(c, 1);
    if (to) {
        const Buffer& target = buffer(c, to, fn);
        if (!target.voice.submix()) unmodelled(fn, "an output buffer that isn't a submix (DSBCAPS_MIXIN) buffer");
        if (b.voice.submix()) unmodelled(fn, "a submix feeding another submix");
    }
    feed(b, to);
    ret(c, kDsOk, 8);
}

// HRESULT IDirectSoundBuffer_Play(LPDIRECTSOUNDBUFFER, DWORD, DWORD, DWORD dwFlags):
// DSBPLAY_LOOPING (1), DSBPLAY_FROMSTART (2), DSBPLAY_SYNCHPLAYBACK (4).
void play(rt::Context& c) {
    Lock lock_(ds().m);
    catch_up(c);
    Buffer& b = buffer(c, arg(c, 0), "IDirectSoundBuffer_Play");
    const uint32_t flags = arg(c, 3);
    if (flags & ~7u) unmodelled("IDirectSoundBuffer_Play", strf("play flags %#x", flags));
    if (b.voice.submix()) {
        if (flags & 4) unmodelled("IDirectSoundBuffer_Play", "DSBPLAY_SYNCHPLAYBACK on a submix buffer");
        b.submix_played = true;  // its input plays whether it's started or not
    } else {
        // DSBPLAY_SYNCHPLAYBACK arms a voice that isn't playing: it waits,
        // as the original's does, for SynchPlayback to start it with the
        // others. Once armed, another Play changes only its looping. The
        // hardware queues at most 29 such voices' channel pairs, streams
        // paused with Pause(2) counted too: past that, DSERR_FXUNAVAILABLE.
        const bool arm = (flags & 4) && !b.voice.playing() && !b.synchronized_loop;
        if (arm) {
            const auto slots = [](const Buffer& v) { return (v.voice.format().channels + 1) / 2; };
            uint32_t pending = slots(b);
            for (const auto& [addr, other] : ds().buffers)
                if (other->synchronized_loop || other->synch_paused) pending += slots(*other);
            if (pending > 29) return ret(c, kDsFxUnavailable, 16);
        }
        if (flags & 2) b.voice.set_position(0);
        if (arm || b.synchronized_loop) b.synchronized_loop = (flags & 1) != 0;
        else b.voice.play((flags & 1) != 0);
        if (!b.synchronized_loop && (!b.logged || (flags & 2))) log_start(c, arg(c, 0), b, b.voice.data_address(), b.voice.data_bytes());
        if (b.category < 0) find_categories(c);  // (before its first block)
        notify_moved(b);
    }
    ret(c, kDsOk, 16);
}

// HRESULT IDirectSoundBuffer_StopEx(LPDIRECTSOUNDBUFFER, REFERENCE_TIME rtTimeStamp, DWORD dwFlags):
// DSBSTOPEX_IMMEDIATE (0), DSBSTOPEX_ENVELOPE (1: the release phase; without
// an envelope, at once), DSBSTOPEX_RELEASEWAVEFORM (2: play on past the loop to the end).
void stop_ex(rt::Context& c) {
    Lock lock_(ds().m);
    catch_up(c);
    Buffer& b = buffer(c, arg(c, 0), "IDirectSoundBuffer_StopEx");
    if (arg(c, 1) || arg(c, 2)) unmodelled("IDirectSoundBuffer_StopEx", "stopping at a time stamp");
    const uint32_t flags = arg(c, 3);
    b.synchronized_loop.reset();
    if (b.voice.submix()) {
        b.submix_played = false;
    } else if (flags & 2) {
        if (b.voice.playing()) b.voice.play(false);  // leave the loop, finish the region
    } else if (flags & 1) {
        if (!b.voice.enveloped()) let_go(b);
        b.voice.release();  // the envelope's release, then it stops
        if (!b.voice.playing()) log_end(arg(c, 0), b, "stopped (no envelope)");
    } else {
        let_go(b);
        b.voice.stop();
        log_end(arg(c, 0), b, "stopped");
    }
    notify_moved(b);
    ret(c, kDsOk, 16);
}

// HRESULT IDirectSoundBuffer_GetStatus(LPDIRECTSOUNDBUFFER, LPDWORD pdwStatus):
// DSBSTATUS_PLAYING (1), DSBSTATUS_LOOPING (4); armed for SynchPlayback,
// DSBSTATUS_PAUSED (2) with its looping. A submix buffer's is its own Play
// and Stop (Buffer::submix_played), not whether it's mixing.
void get_status(rt::Context& c) {
    Lock lock_(ds().m);
    catch_up(c);
    Buffer& b = buffer(c, arg(c, 0), "IDirectSoundBuffer_GetStatus");
    const bool on = b.voice.submix() ? b.submix_played : b.voice.playing();
    if (b.synchronized_loop) st(c, arg(c, 1), *b.synchronized_loop ? 6u : 2u);
    else st(c, arg(c, 1), on ? (b.voice.looping() ? 5u : 1u) : 0u);
    ret(c, kDsOk, 8);
}

// HRESULT IDirectSound_CommitDeferredSettings(LPDIRECTSOUND): the I3DL2
// listener deferred so far (SetI3DL2Listener); the rest take effect at
// once here.
void commit_deferred_settings(rt::Context& c) {
    Lock lock_(ds().m);
    catch_up(c);
    DirectSound& d = ds();
    if (d.pending_i3dl2) {
        log_reverb(*d.pending_i3dl2);
        d.reverb.set(*d.pending_i3dl2);
        d.pending_i3dl2.reset();
    }
    ret(c, kDsOk, 4);
}

// VOID DirectSoundDoWork(): DirectSound's periodic work; here, mixing up to now.
void do_work(rt::Context& c) {
    {
        Lock lock_(ds().m);
        catch_up(c);
    }
    deliver(c);
    ret(c, c.eax, 0);
}

// HRESULT IDirectSound_DownloadEffectsImage(LPDIRECTSOUND, LPCVOID pvImageBuffer,
//     DWORD dwImageSize, LPCDSEFFECTIMAGELOC pImageLoc, LPDSEFFECTIMAGEDESC* ppImageDesc):
// loads a program for the APU's DSP. The game's image holds the standard
// effects; DSEFFECTIMAGELOC says where the I3DL2 reverb and the crosstalk
// canceller are in it. The DSP isn't emulated: the reverb is native, driven
// by the same settings (SetI3DL2Listener, the I3DL2 mix bin); the crosstalk
// canceller's inputs go to their speakers as they are (mix_block).
void download_effects_image(rt::Context& c) {
    Lock lock_(ds().m);
    const uint32_t size = arg(c, 2), loc = arg(c, 3), desc_out = arg(c, 4);
    // ppImageDesc: the original points it at its description of the image's
    // effects. That description isn't built here: the pointer is given as
    // null (a title that read it would stop on the null pointer in the
    // checked build).
    if (desc_out) st(c, desc_out, 0);
    std::printf("qilin_run: DirectSound: effects image of %u bytes (I3DL2 reverb at effect %d, crosstalk at %d), run natively\n", size,
                loc ? int32_t(ld(c, loc)) : -1, loc ? int32_t(ld(c, loc + 4)) : -1);
    ret(c, kDsOk, 20);
}

// HRESULT IDirectSound_SetI3DL2Listener(LPDIRECTSOUND, LPCDSI3DL2LISTENER, DWORD dwApply):
// the environmental reverb's parameters, for the native reverb. With
// DS3D_DEFERRED (bit 0 of dwApply) they take effect at the next
// CommitDeferredSettings; parameters that aren't finite, or a reference
// frequency that isn't positive, are E_INVALIDARG.
void set_i3dl2_listener(rt::Context& c) {
    Lock lock_(ds().m);
    catch_up(c);
    // DSI3DL2LISTENER: lRoom, lRoomHF, flRoomRolloffFactor, flDecayTime,
    // flDecayHFRatio, lReflections, flReflectionsDelay, lReverb,
    // flReverbDelay, flDiffusion, flDensity, flHFReference.
    if (const uint32_t p = arg(c, 1)) {
        auto i = [&](uint32_t k) { return int32_t(ld(c, p + 4 * k)); };
        auto f = [&](uint32_t k) { return std::bit_cast<float>(ld(c, p + 4 * k)); };
        audio::I3dl2Params r;
        r.room = i(0), r.room_hf = i(1), r.room_rolloff = f(2), r.decay_time = f(3), r.decay_hf_ratio = f(4);
        r.reflections = i(5), r.reflections_delay = f(6), r.reverb = i(7), r.reverb_delay = f(8);
        r.diffusion = f(9), r.density = f(10), r.hf_reference = f(11);
        for (float v : {r.room_rolloff, r.decay_time, r.decay_hf_ratio, r.reflections_delay, r.reverb_delay, r.diffusion, r.density, r.hf_reference})
            if (!std::isfinite(v)) return ret(c, kDsInvalidParam, 12);
        if (!(r.hf_reference > 0)) return ret(c, kDsInvalidParam, 12);
        if (arg(c, 2) & 1) {
            ds().pending_i3dl2 = r;
        } else {
            ds().pending_i3dl2.reset();
            log_reverb(r);
            ds().reverb.set(r);
        }
    }
    ret(c, kDsOk, 12);
}

// ---------------------------------------------------------------- streams
// The stream object is the original's shape where callers look: its first
// word is CDirectSoundStream's vtable (0x20A038: AddRef, Release, GetInfo,
// GetStatus, Process, Discontinuity, Flush), the second its inner
// interface's (0x20A028), so XACT's calls through the vtable reach the
// replacements registered at those methods' addresses.
constexpr uint32_t kStreamVtable = 0x20A038, kStreamInnerVtable = 0x20A028;

// HRESULT IDirectSound_CreateSoundStream(LPDIRECTSOUND, LPCDSSTREAMDESC, LPDIRECTSOUNDSTREAM*, LPUNKNOWN)
// DSSTREAMDESC: dwFlags, dwMaxAttachedPackets, lpwfxFormat, lpfnCallback, lpvContext, lpMixBins.
// (The lock held.)
void create_stream(rt::Context& c, const char* fn, uint32_t desc, uint32_t out) {
    catch_up(c);
    const uint32_t flags = ld(c, desc), max_packets = ld(c, desc + 4), wfx = ld(c, desc + 8);
    // 0x10 is DSSTREAMCAPS_CTRL3D. XACT also sets 0x20000000 and 0x00400000,
    // which emulator sources name DSSTREAMCAPS_ACCURATENOTIFY and NOMERGE (not
    // confirmed against the XDK): how the APU reports and joins packets in
    // hardware. A software mixer reporting each packet as it finishes
    // playing hears the same either way. Any other flag stops the runtime.
    if (flags & ~0x20400010u) unmodelled(fn, strf("stream flags %#x", flags));
    const audio::Format format = read_format(c, wfx, fn);
    auto b = std::make_unique<Buffer>();
    b->stream = true;
    b->flags = flags;
    b->max_packets = max_packets;
    b->callback = ld(c, desc + 12);
    b->context = ld(c, desc + 16);
    b->voice.set_format(format);
    b->voice.make_stream();
    const uint32_t bins = ld(c, desc + 20);
    b->voice.mix_bins = read_mix_bins(c, bins);
    b->voice.mix_bins_explicit = bins != 0;
    b->voice.headroom = default_headroom(flags);
    const uint32_t obj = guest_object(c);
    st(c, obj, host::layout_address(kStreamVtable));
    st(c, obj + 4, host::layout_address(kStreamInnerVtable));
    ds().buffers[obj] = std::move(b);
    st(c, out, obj);
}
void create_sound_stream(rt::Context& c) {
    Lock lock_(ds().m);
    create_stream(c, "IDirectSound_CreateSoundStream", arg(c, 1), arg(c, 2));
    ret(c, kDsOk, 16);
}
// HRESULT DirectSoundCreateStream(LPCDSSTREAMDESC, LPDIRECTSOUNDSTREAM*): a
// stream on the one DirectSound object, which the title has made already
// (the original makes it if need be: that stops here).
void direct_sound_create_stream(rt::Context& c) {
    Lock lock_(ds().m);
    if (!ds().object) unmodelled("DirectSoundCreateStream", "a stream before DirectSoundCreate");
    create_stream(c, "DirectSoundCreateStream", arg(c, 0), arg(c, 1));
    ret(c, kDsOk, 8);
}

Buffer& stream(rt::Context& c, uint32_t a, const char* fn) {
    Buffer& b = buffer(c, a, fn);
    if (!b.stream) unmodelled(fn, strf("a stream call on a buffer (%08X)", a));
    return b;
}

void stream_add_ref(rt::Context& c) {
    Lock lock_(ds().m); ret(c, ++stream(c, arg(c, 0), "CDirectSoundStream_AddRef").refs, 4); }

void flush_stream(uint32_t address, Buffer& buffer);

void stream_release(rt::Context& c) {
    uint32_t refs;
    {
        Lock lock_(ds().m);
        const uint32_t address = arg(c, 0);
        Buffer& b = stream(c, address, "CDirectSoundStream_Release");
        refs = --b.refs;
        if (refs == 0) {
            catch_up(c);
            flush_stream(address, b);
            if (b.packets.empty()) {
                feed(b, 0);
                ds().buffers.erase(address);
                free_guest_object(address);
            }
            // Pending completions retain the stream until deliver() can run.
        }
    }
    if (!refs) deliver(c);
    ret(c, refs, 4);
}

// HRESULT GetStatus(LPDWORD pdwStatus), as the original's (0x1CA7AD): READY
// (1) while it takes another packet; a running voice is PAUSED (0x20000)
// when paused or starved, STARVED (0x40000) too when starved, else PLAYING
// (0x10000).
void stream_get_status(rt::Context& c) {
    Lock lock_(ds().m);
    catch_up(c);
    Buffer& b = stream(c, arg(c, 0), "CDirectSoundStream_GetStatus");
    uint32_t status = 0;
    size_t held = b.packets.size();
    for (const Completion& k : ds().completions) held -= k.stream == arg(c, 0) && b.packets.count(k.id) ? 1 : 0;
    if (held < b.max_packets) status |= 1;
    if (b.held) status |= 0x80000;  // DSSTREAMSTATUS_ENVELOPE: released, waiting for a flush
    if (b.voice.playing()) {
        if (b.voice.paused() || b.voice.starved()) status |= 0x20000;
        if (b.voice.starved()) status |= 0x40000;
        if (!(status & 0x20000)) status |= 0x10000;
    }
    st(c, arg(c, 1), status);
    ret(c, kDsOk, 8);
}

// HRESULT Process(LPCXMEDIAPACKET pInputPacket, LPXMEDIAPACKET pOutputPacket):
// XMEDIAPACKET { pvBuffer, dwMaxSize, pdwCompletedSize, pdwStatus,
// union { hCompletionEvent, pContext }, prtTimestamp }: six words, as the
// XDK has it (the word after them is the caller's, not the packet's). The
// union is the packet's context for a stream with a callback, else the
// event handle to set. The packet is queued behind the others, its status
// pending until it has played.
void stream_process(rt::Context& c) {
    Lock lock_(ds().m);
    const char* fn = "CDirectSoundStream_Process";
    catch_up(c);
    DirectSound& d = ds();
    Buffer& b = stream(c, arg(c, 0), fn);
    const uint32_t pkt = arg(c, 1);
    // What the runtime doesn't model stops it (audio.md); the original
    // returns no error for any of these, so an error code would be invented.
    if (!pkt) unmodelled(fn, "no packet");
    if (arg(c, 2)) unmodelled(fn, "an output packet");
    if (ld(c, pkt + 20)) unmodelled(fn, "a packet with a time stamp");
    const uint32_t data = ld(c, pkt), bytes = ld(c, pkt + 4);
    if (bytes && !data) unmodelled(fn, strf("a packet of %u bytes at address 0", bytes));
    const uint32_t block = b.voice.format().block_bytes();
    if (bytes % block) unmodelled(fn, strf("a packet of %u bytes (not whole %u-byte blocks)", bytes, block));
    const uint32_t either = ld(c, pkt + 16);
    Buffer::Packet p{ld(c, pkt + 8), ld(c, pkt + 12), 0, 0};
    if (b.callback) {
        p.context = either;
    } else if (either) {
        p.event = sched::event_object(either);
        if (!p.event) unmodelled(fn, strf("a packet whose completion event handle %08X isn't an event", either));
    }

    // A valid new packet cuts off a pending release and starts the new sound.
    if (b.flush_after_release) {
        b.flush_after_release = false;
        let_go(b);
        for (const audio::Voice::Done& done : b.voice.flush()) d.completions.push_back({arg(c, 0), done.id, done.bytes, kPacketFlushed});
        log_end(arg(c, 0), b, "cut off by the next");
    }
    size_t held = b.packets.size();
    for (const Completion& k : d.completions) held -= k.stream == arg(c, 0) && b.packets.count(k.id) ? 1 : 0;
    if (held >= b.max_packets) unmodelled(fn, strf("more than the %u packets the stream takes", b.max_packets));

    if (p.completed_size) st(c, p.completed_size, 0);
    if (p.status) st(c, p.status, kPacketPending);
    if (p.event) st(c, p.event + 4, 0);
    const uint32_t id = d.next_packet++;
    b.packets[id] = p;
    if (b.category < 0) find_categories(c);  // (before its first block)
    b.voice.queue_packet(data, bytes, id, !b.held);
    if (b.resume_on_start) b.voice.pause(false), b.resume_on_start = false;
    if (!b.logged) log_start(c, arg(c, 0), b, data, bytes);
    ret(c, kDsOk, 12);
}

// HRESULT SetFormat(LPCWAVEFORMATEX): a new format for the packets to come.
void stream_set_format(rt::Context& c) {
    Lock lock_(ds().m);
    const char* fn = "IDirectSoundStream_SetFormat";
    catch_up(c);
    Buffer& b = stream(c, arg(c, 0), fn);
    if (!b.packets.empty()) unmodelled(fn, "changing the format with packets attached");
    b.voice.set_format(read_format(c, arg(c, 1), fn));
    ret(c, kDsOk, 8);
}

// HRESULT Discontinuity(): the data so far is all there is; the stream stops
// when it runs out, instead of starving.
void stream_discontinuity(rt::Context& c) {
    Lock lock_(ds().m);
    catch_up(c);
    stream(c, arg(c, 0), "CDirectSoundStream_Discontinuity").voice.discontinuity();
    ret(c, kDsOk, 4);
}

// Drops the packets not yet played: each reported flushed, with how much
// of it played (the lock held; the caller delivers after).
void flush_stream(uint32_t a, Buffer& b) {
    b.flush_after_release = b.hold_after_release = b.held = false;
    let_go(b);
    for (const audio::Voice::Done& done : b.voice.flush()) ds().completions.push_back({a, done.id, done.bytes, kPacketFlushed});
    log_end(a, b, "flushed");
}

// HRESULT Flush()
void stream_flush(rt::Context& c) {
    {
        Lock lock_(ds().m);
        catch_up(c);
        const uint32_t a = arg(c, 0);
        flush_stream(a, stream(c, a, "CDirectSoundStream_Flush"));
    }
    deliver(c);
    ret(c, kDsOk, 4);
}

// HRESULT FlushEx(REFERENCE_TIME rtTimeStamp, DWORD dwFlags): as the
// original (0x1C678D; with flags, CMcpxStream_Stop at 0x1CA73B), flags 2
// and 4 let the envelope's release play out
// first, and 1 returns without waiting. With 2 the packets are flushed once
// the release has played; with 4 the stream is held instead (its voice flag
// 0x2000: GetStatus reports DSSTREAMSTATUS_ENVELOPE, and packets the game
// gives it wait) until it's flushed, which is how XACT stops a cue. Without
// an envelope the release is instant. A time stamp stops the runtime.
void stream_flush_ex(rt::Context& c) {
    const char* fn = "CDirectSoundStream_FlushEx";
    {
        Lock lock_(ds().m);
        catch_up(c);
        const uint32_t a = arg(c, 0), flags = arg(c, 3);
        if (arg(c, 1) || arg(c, 2)) unmodelled(fn, "a flush at a time stamp");
        if (flags & ~7u) unmodelled(fn, strf("flags %#x", flags));
        Buffer& b = stream(c, a, fn);
        if ((flags & 6) && b.voice.playing()) {
            if (!b.voice.enveloped()) let_go(b);
            b.voice.release();
            if (flags & 4) b.hold_after_release = true;
            else b.flush_after_release = true;
            if (!b.voice.playing()) {  // no envelope: released at once
                if (flags & 4) b.hold_after_release = false, b.held = true;
                else flush_stream(a, b);
                log_end(a, b, "stopped (no envelope)");
            }
        } else if (!flags || b.voice.playing()) {
            flush_stream(a, b);
        }
        // With flags, a stream whose voice isn't running (never started, or
        // stopped) is left as it is, as the original (0x1CA751: nothing
        // unless the voice's state is 3); without, the original flushes it
        // whatever its state (0x1C67D9 calls CMcpxStream_Flush, 0x1CAE1A,
        // with no state test). Before v0.42.0 flag 4 held such a stream, and
        // one XACT then didn't flush stayed silent for good.
    }
    deliver(c);
    ret(c, kDsOk, 16);
}

// HRESULT Pause(DWORD dwPause): 0 resumes, 1 pauses. 3, as the original's
// voice code (0x1CB290) does it: resume now if the voice is running, else
// when it starts (its first packet). 2 pauses until SynchPlayback starts
// every voice so paused at once (the voice's other pause flag, counted
// against the hardware's limit of 29, which the software mixer doesn't
// have); 0, 1 and 3 clear it.
void stream_pause(rt::Context& c) {
    Lock lock_(ds().m);
    const char* fn = "CDirectSoundStream_Pause";
    catch_up(c);
    Buffer& b = stream(c, arg(c, 0), fn);
    const uint32_t how = arg(c, 1);
    if (how > 3) unmodelled(fn, strf("pause mode %u", how));
    b.resume_on_start = false;
    b.synch_paused = how == 2;
    if (how == 3 && !b.voice.playing()) {
        b.resume_on_start = true;
    } else {
        // (The room's music stands still for a ditty: out and in again without a step.)
        const bool pause = how == 1 || how == 2;
        if (pause) let_go(b);
        else if (b.voice.paused() && !ds().options.console) b.voice.come_in();
        b.voice.pause(pause);
    }
    ret(c, kDsOk, 8);
}

// HRESULT IDirectSound_SynchPlayback(LPDIRECTSOUND), and
// IDirectSound_SynchronizePlayback, its name in other XDKs: every stream
// paused with Pause(2) and every buffer armed with DSBPLAY_SYNCHPLAYBACK
// starts, all in the same mix.
void synch_playback(rt::Context& c) {
    Lock lock_(ds().m);
    catch_up(c);
    for (auto& [a, b] : ds().buffers) {
        if (b->synch_paused) b->synch_paused = false, b->voice.pause(false);
        if (b->synchronized_loop) {
            b->voice.play(*b->synchronized_loop);
            b->synchronized_loop.reset();
            log_start(c, a, *b, b->voice.data_address(), b->voice.data_bytes());
            notify_moved(*b);
        }
    }
    ret(c, kDsOk, 4);
}

// HRESULT GetVoiceProperties(LPDSVOICEPROPS): what the APU's voice holds, as
// the original reads it back (CMcpxVoiceClient_GetVoiceProperties,
// 0x1CCB0F): the mix bins in the voice's order, each with the attenuation
// DirectSound programmed for it, the bin's volume plus the voice's volume
// less its headroom, in the hardware's 12-bit 1/64 dB steps (so rounded as
// the hardware holds it), unused entries bin -1 at -10000; the pitch
// register; and five values from a 3D voice's data, zero without 3D.
void voice_properties(rt::Context& c) {
    Lock lock_(ds().m);
    const char* fn = "GetVoiceProperties";
    catch_up(c);
    Buffer& b = buffer(c, arg(c, 0), fn);
    if (b.flags & 0x10) unmodelled(fn, "the properties of a 3D voice");
    const uint32_t out = arg(c, 1);
    const audio::Voice& v = b.voice;
    std::vector<audio::MixBinVolume> bins = v.mix_bins;
    if (bins.empty()) bins = {{audio::kFrontLeft, 0}, {audio::kFrontRight, 0}};
    if (bins.size() > 8) unmodelled(fn, strf("%zu mix bins", bins.size()));
    st(c, out, uint32_t(bins.size()));
    for (uint32_t i = 0; i < 8; ++i) {
        uint32_t bin = 0xFFFFFFFFu;
        int32_t volume = -10000;
        if (i < bins.size()) {
            // The route's level in millibels, through the same conversion the
            // mixer uses: above full scale (a bin's positive volume) is no
            // attenuation, not the wrapped-around maximum (silence) it read as.
            const uint32_t hw = audio::attenuation_for(int64_t(bins[i].volume) + v.volume - v.headroom);
            bin = bins[i].bin;
            volume = -int32_t((hw * 100u) >> 6);
        }
        st(c, out + 4 + 8 * i, bin);
        st(c, out + 8 + 8 * i, uint32_t(volume));
    }
    st(c, out + 0x44, uint32_t(std::clamp<int32_t>(v.pitch, -32768, 32767)));  // as the mixer has it (wrapped, SetPitch(40000) read back as a low pitch)
    for (uint32_t k = 0; k < 5; ++k) st(c, out + 0x48 + 4 * k, 0);
    ret(c, kDsOk, 8);
}

// HRESULT IDirectSound_GetCaps(LPDIRECTSOUND, LPDSCAPS): dwFree2DBuffers,
// dwFree3DBuffers, dwFreeBufferSGEs, dwMemoryAllocated. The APU has 256
// voices, 64 of them 3D, and 2,047 scatter-gather entries for buffer pages;
// the runtime's buffers use none of the latter and no APU memory.
void get_caps(rt::Context& c) {
    Lock lock_(ds().m);
    uint32_t used2 = 0, used3 = 0;
    for (const auto& [addr, b] : ds().buffers) ((b->flags & 0x10) ? used3 : used2) += 1;  // DSBCAPS_CTRL3D
    const uint32_t caps = arg(c, 1);
    st(c, caps, used2 < 192 ? 192 - used2 : 0);
    st(c, caps + 4, used3 < 64 ? 64 - used3 : 0);
    st(c, caps + 8, 2047);
    st(c, caps + 12, 0);
    ret(c, kDsOk, 8);
}

// HRESULT IDirectSound_GetSpeakerConfig(LPDIRECTSOUND, LPDWORD): the
// console's audio setting: DSSPEAKER_STEREO (0), or DSSPEAKER_SURROUND (2)
// with DSSPEAKER_ENABLE_AC3 (0x10000) when the sound device takes 5.1, the
// same value ExQueryNonVolatileSetting gives.
void get_speaker_config(rt::Context& c) {
    st(c, arg(c, 1), audio_surround() ? 0x00010002u : 0u);
    ret(c, kDsOk, 8);
}

// HRESULT IDirectSoundBuffer_SetNotificationPositions(LPDIRECTSOUNDBUFFER,
//     DWORD dwNotifyCount, LPCDSBPOSITIONNOTIFY paNotifies): each
// { dwOffset, hEventNotify }; the event is signalled when the play cursor
// passes the offset (DSBPN_OFFSETSTOP: when the buffer stops). The events'
// objects are taken now, as the original references them.
void set_notification_positions(rt::Context& c) {
    const char* fn = "IDirectSoundBuffer_SetNotificationPositions";
    const uint32_t count = arg(c, 1), list = arg(c, 2);
    std::vector<Buffer::Notify> notifies;
    for (uint32_t k = 0; k < count; ++k) {
        const uint32_t offset = ld(c, list + 8 * k), handle = ld(c, list + 8 * k + 4);
        const uint32_t event = sched::handle_object(handle);
        if (!event) unmodelled(fn, strf("a notification whose event handle (%08X) isn't an open kernel object", handle));
        notifies.push_back({offset, event});
    }
    Lock lock_(ds().m);
    catch_up(c);
    Buffer& b = buffer(c, arg(c, 0), fn);
    if (b.voice.playing()) return ret(c, kDsInvalidCall, 12);  // the original refuses a playing buffer's
    b.notifies = std::move(notifies);
    b.notify_pos = b.voice.position_bytes();
    b.notify_playing = false;
    ret(c, kDsOk, 12);
}

struct DsFn {
    const char* name;
    uint32_t arg_bytes;  // what the replacement pops, checked against this build's function
    HleFn fn;
};
constexpr DsFn kDs[] = {
    {"DirectSoundCreate", 12, direct_sound_create},
    {"IDirectSound_GetCaps", 8, get_caps},
    {"IDirectSound_GetSpeakerConfig", 8, get_speaker_config},
    {"IDirectSoundBuffer_SetNotificationPositions", 12, set_notification_positions},
    {"IDirectSound_AddRef", 4, ds_add_ref},
    {"IDirectSound_Release", 4, ds_release},
    {"IDirectSound_SetMixBinHeadroom", 12, set_mix_bin_headroom},
    {"IDirectSound_CreateSoundBuffer", 16, create_sound_buffer},
    {"IDirectSound_CommitDeferredSettings", 4, commit_deferred_settings},
    {"IDirectSound_DownloadEffectsImage", 20, download_effects_image},
    {"IDirectSound_SetI3DL2Listener", 12, set_i3dl2_listener},
    {"DirectSoundDoWork", 0, do_work},
    {"IDirectSoundBuffer_AddRef", 4, buffer_add_ref},
    {"IDirectSoundBuffer_Release", 4, buffer_release},
    {"IDirectSoundBuffer_SetBufferData", 12, set_buffer_data},
    {"IDirectSoundBuffer_SetFormat", 8, set_format},
    {"IDirectSoundBuffer_SetVolume", 8, set_volume},
    {"IDirectSoundBuffer_SetPitch", 8, set_pitch},
    {"IDirectSoundBuffer_SetHeadroom", 8, set_headroom},
    {"IDirectSoundBuffer_SetMixBins", 8, set_mix_bins},
    {"IDirectSoundBuffer_SetMixBinVolumes_8", 8, set_mix_bin_volumes},
    {"IDirectSoundBuffer_SetLFO", 8, set_lfo},
    {"IDirectSoundBuffer_SetEG", 8, set_eg},
    {"IDirectSoundBuffer_SetFilter", 8, set_filter},
    {"IDirectSoundBuffer_Set3DVoiceData", 8, set_3d_voice_data},
    {"IDirectSoundBuffer_Use3DVoiceData", 8, use_3d_voice_data},
    {"IDirectSoundBuffer_SetLoopRegion", 12, set_loop_region},
    {"IDirectSoundBuffer_SetPlayRegion", 12, set_play_region},
    {"IDirectSoundBuffer_SetCurrentPosition", 8, set_current_position},
    {"IDirectSoundBuffer_SetOutputBuffer", 8, set_output_buffer},
    {"IDirectSoundBuffer_Play", 16, play},
    {"IDirectSoundBuffer_Stop", 4, stop},
    {"IDirectSoundBuffer_StopEx", 16, stop_ex},
    {"IDirectSoundBuffer_GetStatus", 8, get_status},
    {"IDirectSoundBuffer_SetFrequency", 8, set_frequency},
    {"IDirectSoundBuffer_GetCurrentPosition", 12, get_current_position},
    {"IDirectSoundBuffer_Lock", 32, lock_buffer},
    {"IDirectSoundBuffer_Unlock", 20, unlock_buffer},
    {"IDirectSound_CreateSoundStream", 16, create_sound_stream},
    {"DirectSoundCreateStream", 8, direct_sound_create_stream},
    {"IDirectSound_SynchPlayback", 4, synch_playback},
    {"CDirectSound_SynchPlayback", 4, synch_playback},
    {"IDirectSound_SynchronizePlayback", 4, synch_playback},
    {"CDirectSoundStream_AddRef", 4, stream_add_ref},
    {"CDirectSoundStream_Release", 4, stream_release},
    {"CDirectSoundStream_GetStatus__r2", 8, stream_get_status},
    {"CDirectSoundStream_Process", 12, stream_process},
    {"CDirectSoundStream_Discontinuity", 4, stream_discontinuity},
    {"CDirectSoundStream_Flush", 4, stream_flush},
    // The stream's setters take the same arguments as the buffer's: the
    // C++ methods, and the C interface's thunks that jump to them.
    {"CDirectSoundStream_SetVolume", 8, set_volume},
    {"IDirectSoundStream_SetVolume", 8, set_volume},
    {"CDirectSoundStream_SetPitch", 8, set_pitch},
    {"IDirectSoundStream_SetPitch", 8, set_pitch},
    {"CDirectSoundStream_SetHeadroom", 8, set_headroom},
    {"IDirectSoundStream_SetHeadroom", 8, set_headroom},
    {"CDirectSoundStream_SetMixBins", 8, set_mix_bins},
    {"IDirectSoundStream_SetMixBins", 8, set_mix_bins},
    {"CDirectSoundStream_SetMixBinVolumes_8", 8, set_mix_bin_volumes},
    {"IDirectSoundStream_SetMixBinVolumes_8", 8, set_mix_bin_volumes},
    {"CDirectSoundStream_SetLFO", 8, set_lfo},
    {"IDirectSoundStream_SetLFO", 8, set_lfo},
    {"CDirectSoundStream_SetEG", 8, set_eg},
    {"IDirectSoundStream_SetEG", 8, set_eg},
    {"CDirectSoundStream_SetFilter", 8, set_filter},
    {"IDirectSoundStream_SetFilter", 8, set_filter},
    {"CDirectSoundStream_Set3DVoiceData", 8, set_3d_voice_data},
    {"IDirectSoundStream_Set3DVoiceData", 8, set_3d_voice_data},
    {"CDirectSoundStream_Use3DVoiceData", 8, use_3d_voice_data},
    {"IDirectSoundStream_Use3DVoiceData", 8, use_3d_voice_data},
    {"CDirectSoundStream_SetOutputBuffer", 8, set_output_buffer},
    {"IDirectSoundStream_SetOutputBuffer", 8, set_output_buffer},
    {"CDirectSoundStream_Pause", 8, stream_pause},
    {"IDirectSoundStream_Pause", 8, stream_pause},
    {"CDirectSoundStream_FlushEx", 16, stream_flush_ex},
    {"CDirectSoundStream_GetVoiceProperties", 8, voice_properties},
    {"CDirectSoundBuffer_GetVoiceProperties", 8, voice_properties},
    {"IDirectSoundBuffer_GetVoiceProperties", 8, voice_properties},
    {"IDirectSoundStream_GetVoiceProperties", 8, voice_properties},
    {"CDirectSoundStream_SetFormat", 8, stream_set_format},
    {"IDirectSoundStream_SetFormat", 8, stream_set_format},
    {"IDirectSoundStream_FlushEx", 16, stream_flush_ex},
};

}  // namespace

void set_output_volume(float volume) {
    Lock lock_(ds().m);
    ds().volume = std::clamp(volume, 0.0f, 2.0f);
    finish_options(ds());
}

void set_sound_options(const SoundOptions& options) {
    Lock lock_(ds().m);
    DirectSound& d = ds();
    d.options = options;
    finish_options(d);
    if (d.out) d.out->select_cushion(options.cushion_ms);
}

void test_speakers() {
    Lock lock_(ds().m);
    DirectSound& d = ds();
    if (!d.paused || !d.out || !d.mixer.joinable()) return;
    d.out->prime();
    d.finish.cut();  // (the game's last frames aren't the test's first)
    d.test_started = host::clock::now();
    d.test_at = 0;
    d.test_frames = uint64_t(std::min(speakers_of(d), 5u)) * (audio::kOutputRate * 3 / 5);
}

SoundStatus sound_status() {
    Lock lock_(ds().m);
    if (!ds().out) return {};
    const platform::AudioOut::Status s = ds().out->status();
    return {s.device, s.rate, s.channels, s.kept_ms, s.ran_dry};
}

// From -40 dB, hardly there, to -14, as loud as a sound in the world gets.
std::vector<SoundHeard> sounds_heard() {
    Lock lock_(ds().m);
    const DirectSound& d = ds();
    std::vector<SoundHeard> marks;
    if (!d.options.show || d.paused) return marks;
    for (const auto& [addr, b] : d.buffers) {
        if (!(b->shown > 0.01f)) continue;
        const float azimuth = std::bit_cast<float>(b->d3[10]);
        if (!std::isfinite(azimuth)) continue;
        // (XACT's sounds in the world play through a submix that has the
        // place; whose they are is known of the voices playing into it. What
        // XACT's lists haven't told yet, they will by the next frame.)
        const auto known = [](const Buffer& v) { return v.category >= 0 || host::japan_layout(); };
        const Buffer* maker = b->voice.submix() || !known(*b) ? nullptr : b.get();
        if (b->voice.submix())
            for (const auto& [from, v] : d.buffers)
                if (v->output == addr && v->voice.playing() && known(*v) && (!maker || !*maker->of.name || v->of.foe)) maker = v.get();
        if (!maker) continue;
        const SoundOf of = maker->of;
        marks.push_back({addr, azimuth, std::min((20.0f * std::log10(b->shown) + 40.0f) / 26.0f, 1.0f), of});
    }
    return marks;
}

// The game paused (the settings menu): the mix brought up to now, then
// nothing more until it resumes, when the audio clock takes up where it
// stopped, as if no time had passed.
void pause_audio(bool paused) {
    Lock lock_(ds().m);
    DirectSound& d = ds();
    if (paused == d.paused || !d.object) return;
    if (paused) {
        catch_up_locked();
        if (d.out) d.out->settle();
        d.paused_at = host::clock::now();
        d.paused = true;
    } else {
        d.epoch += host::clock::now() - d.paused_at;
        d.paused = false;
        if (d.test_at < d.test_frames) {
            d.test_at = d.test_frames;
            if (d.out) d.out->settle();
        }
        if (std::exchange(d.test_frames, 0)) d.test_at = 0, d.finish.cut();  // (nor the test's last the game's)
        if (d.out) d.out->prime();
    }
}

// A cutscene runs fast (fast_scene.cpp): the clock runs ahead of the speakers,
// so what is mixed isn't played. The sounds go on and end as they would; after
// it the speakers have what the scene has by then, brought up over a tenth of
// a second.
void unheard_audio(bool on) {
    Lock lock_(ds().m);
    DirectSound& d = ds();
    if (on == d.unheard || !d.object) return;
    if (!d.paused) catch_up_locked();
    d.unheard = on;
    if (!on) d.comes_back = kComesBack, d.finish.cut();
    if (d.out && on) d.out->settle();
    else if (d.out && !d.paused) d.out->prime();
}

// A film that has sound plays: Bink's buffer.
bool film_heard() {
    Lock lock_(ds().m);
    return std::ranges::any_of(ds().buffers, [](const auto& b) { return !b.second->stream && b.second->flags == 0xA0 && b.second->voice.playing(); });
}

// (Under the mixer's lock: a block is mixed whole for one layout.)
void set_audio_device(const std::string& device) {
    Lock lock_(ds().m);
    if (ds().out) ds().out->select_device(device);
}
void set_audio_channels(uint32_t channels) {
    Lock lock_(ds().m);
    if (ds().out) ds().out->select_channels(channels);
}

void pump_audio(rt::Context& c) {
    std::string said;  // the log's lines: printed once the sound's lock is free
    {
        Lock lock_(ds().m);
        catch_up(c);
        find_categories(c);  // (a voice used again for another cue, or the volumes just changed)
        // QILIN_AUDIO_STATS=1: the streams and buffers playing, once a second.
        static const bool stats = std::getenv("QILIN_AUDIO_STATS") != nullptr;
        static auto last = std::chrono::steady_clock::now();
        if (stats && std::chrono::steady_clock::now() - last >= std::chrono::seconds(1)) {
            last = std::chrono::steady_clock::now();
            int streams = 0, buffers = 0, looping = 0;
            std::string list;
            for (auto& [addr, b] : ds().buffers) {
                if (b->voice.submix() || !b->voice.playing()) continue;
                (b->stream ? streams : buffers)++;
                if (b->stream) list += strf(" %08X(%uch %uHz vol %d)", addr, b->voice.format().channels, b->voice.format().rate, b->voice.volume);
            }
            (void)looping;
            said = strf("qilin_run: audio: %d streams, %d buffers playing;%s\n", streams, buffers, list.c_str());
        }
        // The sound log: for the first five minutes, every 10 s, what's
        // playing, how loud the mix was, and whether the device is taking
        // it (frames queued for it, the rate trim), in run.log. After that,
        // once a minute at most, only where the sound broke up since: the
        // device ran out (a slow computer) or a stream did (a slow disc).
        static const auto started = std::chrono::steady_clock::now();
        static auto logged = started;
        const auto now = std::chrono::steady_clock::now();
        static uint64_t troubles = 0;
        const uint64_t trouble = ds().starved + (ds().out ? ds().out->ran_dry() : 0);
        if (now - started <= std::chrono::minutes(5) ? now - logged >= std::chrono::seconds(10)
                                                     : trouble != troubles && now - logged >= std::chrono::minutes(1)) {
            logged = now;
            troubles = trouble;
            DirectSound& d = ds();
            int playing = 0;
            for (auto& [addr, b] : d.buffers)
                if (!b->voice.submix() && b->voice.playing()) ++playing;
            int held = 0;
            for (auto& [addr, b] : d.buffers)
                if (b->held || b->hold_after_release) ++held;
            said += strf("qilin_run: sound at %.0f s: %d voices playing (%d streams held), %llu frames mixed, peak %.3f; the device: %llu frames "
                        "taken, %llu dropped, %d queued, trim %.4f, ran dry %llu times; streams waited for the disc %llu times\n",
                        std::chrono::duration<double>(now - started).count(), playing, held, (unsigned long long)d.mixed, double(d.peak),
                        (unsigned long long)(d.out ? d.out->pushed() : 0), (unsigned long long)(d.out ? d.out->dropped() : 0),
                        d.out ? d.out->queued_frames() : -1, d.out ? double(d.out->trim()) : 0.0, (unsigned long long)(d.out ? d.out->ran_dry() : 0),
                        (unsigned long long)d.starved);
            d.peak = 0;
        }
    }
    if (!said.empty()) std::fputs(said.c_str(), stdout), std::fflush(stdout);
    deliver(c);
}

void shutdown_dsound() { ds().stop(); }

void follow_sounds(const std::string& log, const std::string& heard, uint32_t channels) {
    Lock lock_(ds().m);
    ds().log_path = log, ds().heard_path = heard, ds().heard_channels = channels;
}

void note_sound_log(const std::string& what) {
    Lock lock_(ds().m);
    DirectSound& d = ds();
    if (!d.log) return;
    catch_up_locked();
    d.log->note(d.mixed, what);
}

void register_dsound(const std::string& dump_wav, platform::AudioOut* out) {
    {
        Lock lock_(ds().m);
        if (ds().forget()) finish_options(ds());
        ds().dump_path = dump_wav;
        ds().out = out;
    }
    add_idle_hook(pump_audio);
    register_mmio_read(0xFE80200C, "APU global sample counter", apu_global_sample_count);
    for (const DsFn& f : kDs) {
        // A function this build doesn't have (or the symbol database doesn't
        // find) isn't registered: if the game calls it after all, the call
        // stops the runtime by address. A replacement whose argument size
        // differs from what this build's function pops (xdk_ret_bytes.inc)
        // would unbalance the guest's stack, so that stops here.
        const XdkSymbol* s = xdk_symbol(f.name);
        if (!s) continue;
        const int pops = xdk_ret_bytes(f.name);
        if (pops >= 0 && uint32_t(pops) != f.arg_bytes) {
            std::fprintf(stderr, "qilin: DirectSound replacement %s pops %u argument bytes, this build's function %d\n", f.name, f.arg_bytes, pops);
            std::abort();
        }
        register_hle(s->address, f.name, f.fn);
    }
}

}  // namespace qilin::host
