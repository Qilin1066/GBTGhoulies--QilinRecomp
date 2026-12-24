// Texture packs, as the other Qilin recomps have them (Ridge Racer 7's
// texture_packs.hpp, Toy Commander's design): each of the game's textures is
// known by its size and a hash of what the game gave Direct3D for it (its
// texels, its Format and Size words and, for a palettized one, its palette:
// not its address), named "<width>x<height>_<hash>.png". With dumping on,
// each texture decoded is saved once a run to the dump folder under that name
// (a file already there is kept); PNG and DDS files so named in the load
// folder, or in folders in it, are drawn in their textures' place, at any size
// (mipmapped where the original is). A label may follow the hash
// ("64x32_0123456789abcdef_door.png"), and a folder whose name ends in ".off"
// is passed over with all that's in it.
// Files are read, decoded and given their levels, and dumps written, on
// threads of their own: a frame never waits for the disk or a PNG coder; a
// texture is drawn as the game has it until its replacement is ready. A file
// that can't be read is said in the log and the game's own texture drawn.
#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "../gfx/texture.hpp"

namespace qilin::host {

// "<width>x<height>_<16 hex digits>.png", and back (false for a
// name that isn't one). Back also from ".dds", and with a label after the hash
// (from a space, '_', '-' or '.').
std::string pack_name(uint32_t width, uint32_t height, uint64_t hash);
bool pack_hash(const std::string& name, uint32_t& width, uint32_t& height, uint64_t& hash);
// The hash of a texture's bytes (its texels, or its palette) that names are
// made of: a file format, the same on every system and in every version, and
// apart from the texture cache's own change check, which may change.
uint64_t pack_bytes_hash(const uint8_t* p, size_t n);
// The hash a texture is named by: its texels' hash, with its Format and Size
// words and its palette's hash (0 for none).
uint64_t pack_key(uint64_t bytes_hash, uint32_t format, uint32_t size, uint64_t palette_hash);

// A replacement ready to upload, every level one after the other, from the
// largest: RGBA8 (bytes R, G, B, A) in `pixels`, or a DDS file's BC1-3 or BC7
// blocks as they are in `block_data`, where the GPU takes them.
struct PackImage {
    uint32_t width = 0, height = 0, levels = 1;
    std::vector<uint32_t> pixels;
    gfx::Blocks blocks = gfx::Blocks::None;
    std::vector<uint8_t> block_data;
    size_t bytes() const { return pixels.size() * sizeof(uint32_t) + block_data.size(); }
};
// The levels below the largest, each the average of 2x2 of the one above (a side of 1 stays 1), after it in `px`.
bool mip_chain(std::vector<uint32_t>& px, uint32_t width, uint32_t height, uint32_t levels);
// How a replacement is made ready.
struct PackOptions {
    uint32_t max_size = 0;  // a larger one is halved until neither side is longer (0: any size)
    bool blocks = false;    // the GPU takes BC1-3 blocks (else a DDS file's are decoded)
    bool bc7 = false;       // and BC7 blocks
    uint32_t sharpen = 0;   // percent: the game's own textures may be made larger, with so much more detail (TexturePacks::sharpen)
    bool operator==(const PackOptions&) const = default;
};
// A DDS file's picture: DXT1, DXT3, DXT5 or BC7 blocks, or 32-bit RGBA or BGRA, with
// the levels it has (all of them made where it has one only and `mipmapped`
// asks for them). False, with the reason, for any other.
bool load_dds(const std::string& bytes, bool mipmapped, const PackOptions& options, PackImage& out, std::string& error);

// The most memory a picture takes while it is read and made ready, by its
// file's first bytes (kPackHead of them) and size: the decoder's two copies,
// then one of them beside the texels with their levels. 0 for what isn't one.
inline constexpr size_t kPackHead = 148;  // (a DDS file's header with its second part; a shorter file's rest is 0)
uint64_t pack_needs(const uint8_t (&head)[kPackHead], uint64_t file_bytes, bool mipmapped, const PackOptions& options);
// What the pictures being read may take, in bytes: all of them together (one
// that needs more is read alone), and one of them, which isn't read past it.
struct PackReading {
    uint64_t together, one;
};
// By the computer's memory: a sixteenth of it, 256 to 768 MB (four 4096x4096
// PNGs at once need some 650), and half. Of a phone's too: its system lends
// more than it has and then ends the app, so no allocation fails first.
PackReading pack_reading(uint64_t computer_mb);
// Lets readers in, in the order they came, while there is room for what they need.
class ReadingRoom {
public:
    explicit ReadingRoom(uint64_t most) : most_(most) {}
    bool enter(uint64_t needs);  // waits; false once closed, and then not entered
    void leave(uint64_t needs);
    void close();

private:
    std::mutex m_;
    std::condition_variable changed_;
    const uint64_t most_;
    uint64_t taken_ = 0, came_ = 0, next_ = 0;
    bool closed_ = false;
};

class TexturePacks {
public:
    // The replacements kept once drawn (decoded, for a texture that shows the
    // same picture elsewhere), in bytes: past it the ones drawn longest ago
    // are let go, and read again if they're asked for again.
    static constexpr size_t kKeepBytes = size_t{256} << 20;
    explicit TexturePacks(size_t keep_bytes = kKeepBytes);  // (reading by this computer's memory)
    TexturePacks(size_t keep_bytes, PackReading reading);
    ~TexturePacks();
    TexturePacks(const TexturePacks&) = delete;
    TexturePacks& operator=(const TexturePacks&) = delete;

    // Any thread: the folders (empty: none), or the load folder read again
    // (`reload`). Direct3D's thread takes it up at its next update().
    void configure(const std::filesystem::path& load, const std::filesystem::path& dump, PackOptions options = {});
    // (Makes the load folder where there is none, and looks at the dump folder
    // again: a texture whose file was deleted there is saved again.)
    void reload();

    // ---- Direct3D's thread ----
    // Takes up a change: the load folder indexed again, what was read dropped
    // (kept where only the dump folder changed).
    // True when anything changed (every texture is then looked at again:
    // generation()).
    bool update();
    uint64_t generation() const { return generation_; }
    // The generation the replacements are of: one drawn since needs no other look.
    // (A pack's files stay as they were read while only the sharper textures change.)
    uint64_t pictures() const { return pictures_; }
    uint64_t pictures(const std::string& name) const { return index_.contains(name) ? files_ : pictures_; }
    bool active() const { return !index_.empty() || !dump_.empty() || !own_.empty() || sharpening(); }
    bool dumping() const { return !dump_.empty(); }
    // Whether the load folder has a replacement for this name; the
    // replacement, once it has been read (else null, and it is asked for, once).
    bool has(const std::string& name) const { return own_picture(name) || index_.contains(name) || sharp_.contains(name); }
    // (Read, drawn and let go before this was asked: read again.)
    bool ready(const std::string& name);
    // Decoded and in memory now: replacement() gives it without a file read.
    bool at_hand(const std::string& name) const { return ready_.contains(name); }
    // (Shared: its texels go to the renderer as they are, and may be let go here meanwhile.)
    std::shared_ptr<const PackImage> replacement(const std::string& name, bool mipmapped);
    // Asked for, and its file can't be read.
    bool failed(const std::string& name) const { return unreadable_.contains(name); }
    // A texture as decoded (RGBA8 rows), saved to the dump folder under `name`,
    // unless it's there already. False when it has to be given again later: too
    // many wait to be written (dump_room says when there's room).
    bool want_dump(const std::string& name) const { return !dump_.empty() && !dumped_.contains(name); }
    bool dump_room(size_t bytes);
    bool dump(const std::string& name, uint32_t width, uint32_t height, std::vector<uint32_t> rgba);
    uint32_t replaced() const { return replaced_; }
    // Pictures made here for some textures (the player's own buttons:
    // ui/button_pictures.hpp), before any in the load folder: every name of
    // theirs, with no picture where the texture stays as it is. None: no more.
    // Later changes are told by own_generation(), for these names alone.
    void set_own(std::unordered_map<std::string, std::shared_ptr<const PackImage>> pictures);
    bool own(const std::string& name) const { return own_.contains(name); }
    uint64_t own_generation() const { return own_generation_; }  // (0: none)
    // Sharper textures (sharp_textures.hpp; the setting sharp_textures): one of
    // the game's own, as the guest has it, made larger on a worker and from
    // then on its own replacement. Only where the GPU takes BC1-3 blocks (four
    // times as large they'd be too much memory without), and only for
    // what neither a pack nor the player's buttons replace. False: it can't be.
    bool sharpening() const { return options_.sharpen > 0 && options_.blocks; }
    bool sharpens(const std::string& name) const { return sharpening() && !own_.contains(name) && !index_.contains(name) && !plain_.contains(name); }
    bool sharpen(const std::string& name, const gfx::TextureShape& shape, const uint8_t* texels, bool wrap_x, bool wrap_y);
    bool from_pack(const std::string& name) const { return index_.contains(name); }  // (a file of the load folder's)
    bool made_sharper(const std::string& name) const { return sharp_.contains(name); }  // (or being made so: the game's own may still be to save)
    // Never this one, nor what was made of it: it holds light or shadow, not a surface's picture.
    void keep_plain(const std::string& name, const char* why);
    // True once for each look at the load folder, after a file of it that can't be used.
    bool take_left_out() { return left_out_ == LeftOut::ToSay && (left_out_ = LeftOut::Said, true); }
    // True once for each look at the dump folder, after a texture that couldn't be saved to it.
    bool take_unsaved() {
        int to_say = kToSay;
        return unsaved_.compare_exchange_strong(to_say, kSaid);
    }
    // The system is short of memory: the replacements already drawn are let go
    // (the GPU has them), and no more are read before they're drawn.
    void low_memory() { ahead_.clear(), let_go(0); }
    // The app is out of the front: those drawn are let go, as another app may want the room.
    void rest() { let_go(0); }
    // Lines for the frame time counter's details: none while neither packs nor dumping are on.
    std::vector<std::string> status();
    // What the last look at the load folder found, in a sentence for the screen.
    const std::string& found() const { return found_; }
    // Until the worker has nothing left to do (tests).
    void wait_idle();

private:
    struct Job;
    const std::shared_ptr<const PackImage>* own_picture(const std::string& name) const {
        const auto at = own_.find(name);
        return at != own_.end() && at->second ? &at->second : nullptr;
    }
    void run();
    void index_load();
    void index_dump();
    void start_worker();
    void ask(const std::string& name, bool mipmapped);
    void let_go(size_t most);
    bool read(const Job& job, PackImage& image, std::string& error);
    void read_ahead();

    // Asked from any thread (configure, reload).
    std::mutex asked_m_;
    std::filesystem::path asked_load_, asked_dump_;
    PackOptions asked_options_;
    bool asked_ = false, dump_config_changed_ = false, reloaded_ = false;
    // While the slider of the sharper textures is dragged, what it asks for waits
    // until then: each step would make them all again, and read the packs' folder.
    std::chrono::steady_clock::time_point rests_{};
    // Direct3D's thread's.
    std::filesystem::path load_, dump_;
    PackOptions options_;
    std::string found_;
    std::unordered_map<std::string, std::filesystem::path> index_;
    struct Ready {
        std::shared_ptr<const PackImage> image;
        uint64_t drawn = 0;  // replaced_ when last taken, 0: not yet
        uint64_t came = 0;   // looks_ as it was read or made
    };
    std::unordered_map<std::string, Ready> ready_;
    const size_t keep_bytes_;
    size_t ready_bytes_ = 0;
    std::unordered_map<std::string, bool> requested_, gone_;  // asked for; let go since (each: whether mipmapped)
    std::unordered_set<std::string> dumped_;  // in the dump folder, or on their way there
    std::unordered_set<std::string> sharp_, plain_;  // asked to be made sharper; never to be (keep_plain)
    std::unordered_set<std::string> unreadable_;  // asked for, and not a picture that can be read
    enum class LeftOut { No, ToSay, Said } left_out_ = LeftOut::No;  // (take_left_out)
    std::unordered_set<std::string> shown_;       // of the load folder's, drawn since it was looked at
    enum : int { kNone, kToSay, kSaid };
    std::atomic<int> unsaved_{kNone};             // (take_unsaved)
    std::vector<std::string> ahead_;              // to be read before they're asked for (read_ahead)
    uint64_t generation_ = 0, pictures_ = 0;
    uint64_t files_ = 0;  // pictures_ as the load folder was last indexed
    uint64_t looks_ = 0;  // update()s so far
    std::unordered_map<std::string, std::shared_ptr<const PackImage>> own_;
    uint64_t own_generation_ = 0;
    uint32_t replaced_ = 0;
    // The workers: jobs in, replacements out.
    struct Job {
        uint64_t generation;
        std::string name;
        std::filesystem::path file;
        bool mipmapped = false, save = false;
        uint32_t width = 0, height = 0;
        std::vector<uint32_t> pixels;
        PackOptions options;
        // To be made sharper: the texture as the guest has it.
        gfx::TextureShape shape{};
        std::vector<uint8_t> texels{};
        bool wrap_x = false, wrap_y = false;
    };
    const PackReading reading_;
    ReadingRoom room_;
    std::mutex m_;
    std::condition_variable work_, idle_;
    std::deque<Job> queue_;  // replacements to read, then dumps to write
    // Texture dump state shared with the workers (protected by m_).
    uint64_t dump_generation_ = 0;
    std::vector<std::string> failed_dumps_;
    size_t dump_bytes_ = 0; // Queued PNG snapshots and the active writes.
    size_t saved_ = 0;      // pictures written to the dump folder this run
    std::vector<std::pair<std::string, std::unique_ptr<PackImage>>> done_;
    std::vector<uint64_t> done_generation_;
    bool stop_ = false;
    size_t busy_ = 0;                   // workers at a job
    std::vector<std::thread> threads_;  // started as there's work for them: none in a run without packs
};

}  // namespace qilin::host
