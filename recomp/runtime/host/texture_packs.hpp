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
    bool operator==(const PackOptions&) const = default;
};
// A DDS file's picture: DXT1, DXT3, DXT5 or BC7 blocks, or 32-bit RGBA or BGRA, with
// the levels it has (all of them made where it has one only and `mipmapped`
// asks for them). False, with the reason, for any other.
bool load_dds(const std::string& bytes, bool mipmapped, const PackOptions& options, PackImage& out, std::string& error);

class TexturePacks {
public:
    // The replacements kept once drawn (decoded, for a texture that shows the
    // same picture elsewhere), in bytes: past it the ones drawn longest ago
    // are let go, and read again if they're asked for again.
    static constexpr size_t kKeepBytes = size_t{256} << 20;
    explicit TexturePacks(size_t keep_bytes = kKeepBytes);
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
    uint64_t pictures() const { return pictures_; }
    bool active() const { return !index_.empty() || !dump_.empty() || !own_.empty(); }
    bool dumping() const { return !dump_.empty(); }
    // Whether the load folder has a replacement for this name; the
    // replacement, once it has been read (else null, and it is asked for, once).
    bool has(const std::string& name) const { return own_picture(name) || index_.contains(name); }
    // (Read, drawn and let go before this was asked: read again.)
    bool ready(const std::string& name);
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
    // Lines for the frame time counter's details: none while neither packs nor dumping are on.
    std::vector<std::string> status();
    // What the last look at the load folder found, in a sentence for the screen.
    const std::string& found() const { return found_; }
    // Until the worker has nothing left to do (tests).
    void wait_idle();

private:
    const std::shared_ptr<const PackImage>* own_picture(const std::string& name) const {
        const auto at = own_.find(name);
        return at != own_.end() && at->second ? &at->second : nullptr;
    }
    void run();
    void index_load();
    void index_dump();
    void start_worker();
    void ask(const std::string& name, bool mipmapped);
    void let_go();
    void read_ahead();

    // Asked from any thread (configure, reload).
    std::mutex asked_m_;
    std::filesystem::path asked_load_, asked_dump_;
    PackOptions asked_options_;
    bool asked_ = false, dump_config_changed_ = false, reloaded_ = false;
    // Direct3D's thread's.
    std::filesystem::path load_, dump_;
    PackOptions options_;
    std::string found_;
    std::unordered_map<std::string, std::filesystem::path> index_;
    struct Ready {
        std::shared_ptr<const PackImage> image;
        uint64_t drawn = 0;  // replaced_ when last taken, 0: not yet
    };
    std::unordered_map<std::string, Ready> ready_;
    const size_t keep_bytes_;
    size_t ready_bytes_ = 0;
    std::unordered_map<std::string, bool> requested_, gone_;  // asked for; let go since (each: whether mipmapped)
    std::unordered_set<std::string> dumped_;  // in the dump folder, or on their way there
    std::unordered_set<std::string> unreadable_;  // asked for, and not a picture that can be read
    std::vector<std::string> ahead_;              // to be read before they're asked for (read_ahead)
    uint64_t generation_ = 0, pictures_ = 0;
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
    };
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
