// Texture packs (texture_packs.hpp): Ridge Racer 7's class, with its PNG
// files read and written by SDL 3.4's own coder (as Ridge Racer 7's
// host/image.cpp does).
#include "texture_packs.hpp"

#include <SDL3/SDL.h>

#include <algorithm>
#include <bit>
#include <charconv>
#include <cstdio>
#include <cstring>
#include <limits>
#include <memory>
#include <optional>
#include <new>
#include <string_view>
#include <system_error>

#include "../platform/file_store.hpp"
#include "path.hpp"

namespace qilin::host {

static_assert(std::endian::native == std::endian::little, "pack_bytes_hash reads little-endian words: the names must be the same everywhere");

namespace {

struct PngOutput {
    std::FILE* file;
    bool complete = true;
};

size_t SDLCALL write_png(void* context, const void* data, size_t size, SDL_IOStatus* status) {
    auto& output = *static_cast<PngOutput*>(context);
    const auto written = std::fwrite(data, 1, size, output.file);
    if (written != size) {
        output.complete = false;
        *status = SDL_IO_STATUS_ERROR;
        SDL_SetError("Could not write complete PNG data");
    }
    return written;
}

enum class NewPng { written, kept, failed };

NewPng save_new_png(const std::filesystem::path& file, uint32_t width, uint32_t height, const uint32_t* rgba, std::string& error) {
    const auto existing = [&]() -> std::optional<NewPng> {
        std::error_code ec;
        const auto status = std::filesystem::symlink_status(file, ec);
        if (status.type() == std::filesystem::file_type::not_found) return std::nullopt;
        if (std::filesystem::is_regular_file(status) ||
            (std::filesystem::is_symlink(status) && std::filesystem::is_regular_file(file, ec))) {
            error.clear();
            return NewPng::kept;
        }
        error = "PNG destination is not a regular file: " + qilin::utf8_path(file);
        return NewPng::failed;
    };
    error.clear();
    if (const auto result = existing()) return *result;
    if (!width || !height || width > 16384 || height > 16384) {
        error = "an empty or too large picture";
        return NewPng::failed;
    }
    if (!rgba) {
        error = "missing picture pixels";
        return NewPng::failed;
    }
    const std::unique_ptr<SDL_Surface, decltype(&SDL_DestroySurface)> surface(
        SDL_CreateSurfaceFrom(static_cast<int>(width), static_cast<int>(height), SDL_PIXELFORMAT_RGBA32,
                              const_cast<uint32_t*>(rgba), static_cast<int>(width * 4)), SDL_DestroySurface);
    if (!surface) {
        error = SDL_GetError();
        return NewPng::failed;
    }
    const bool saved = qilin::platform::atomic_create(file, [&](std::FILE* staged) {
        SDL_IOStreamInterface writer;
        SDL_INIT_INTERFACE(&writer);
        writer.write = write_png;
        PngOutput output{staged};
        auto* stream = SDL_OpenIO(&writer, &output);
        const bool encoded = stream && SDL_SavePNG_IO(surface.get(), stream, true) && output.complete;
        if (!encoded) error = SDL_GetError();
        return encoded;
    });
    if (saved) return NewPng::written;
    if (const auto result = existing()) return *result;
    if (error.empty()) error = "Could not publish PNG: " + qilin::utf8_path(file);
    return NewPng::failed;
}
bool load_png(const std::filesystem::path& file, uint32_t& width, uint32_t& height, std::vector<uint32_t>& rgba,
              std::string& error) {
    std::error_code file_error;
    if (!std::filesystem::is_regular_file(file, file_error))
        return error = "Cannot read PNG file: " + qilin::utf8_path(file), false;
    const std::unique_ptr<SDL_IOStream, decltype(&SDL_CloseIO)> stream(SDL_IOFromFile(qilin::utf8_path(file).c_str(), "rb"), SDL_CloseIO);
    if (!stream) return error = SDL_GetError(), false;
    // (What's wrong said so a pack's author can mend it: the file's size, a
    // picture of another kind saved under a .png name, the picture's size.)
    const auto size = SDL_GetIOSize(stream.get());
    if (size < 24) return error = "it's too short to be a PNG (" + std::to_string(std::max<Sint64>(size, 0)) + " bytes)", false;
    uint8_t header[24];
    constexpr uint8_t signature[] = {137, 80, 78, 71, 13, 10, 26, 10, 0, 0, 0, 13, 'I', 'H', 'D', 'R'};
    if (SDL_ReadIO(stream.get(), header, sizeof header) != sizeof header || std::memcmp(header, signature, sizeof signature))
        return error = "it isn't a PNG (another kind of picture with a .png name?)", false;
    const auto be32 = [&](size_t i) {
        return uint32_t{header[i]} << 24 | uint32_t{header[i + 1]} << 16 | uint32_t{header[i + 2]} << 8 | header[i + 3];
    };
    const auto w = be32(16), h = be32(20);
    if (!w || !h || w > 16384 || h > 16384)
        return error = "the picture is " + std::to_string(w) + "x" + std::to_string(h) + " (each side must be 1 to 16384 pixels)", false;
    if (w > static_cast<uint32_t>(std::numeric_limits<int>::max() / 4) ||
        h > static_cast<uint32_t>(std::numeric_limits<int>::max()) || uint64_t{w} * h > rgba.max_size())
        return error = "PNG dimensions exceed the pixel buffer limits", false;
    if (SDL_SeekIO(stream.get(), 0, SDL_IO_SEEK_SET) != 0) return error = SDL_GetError(), false;
    using Surface = std::unique_ptr<SDL_Surface, decltype(&SDL_DestroySurface)>;
    Surface loaded(SDL_LoadPNG_IO(stream.get(), false), SDL_DestroySurface);
    if (!loaded) return error = std::string("it can't be decoded (damaged or cut short?): ") + SDL_GetError(), false;
    if (loaded->w != static_cast<int>(w) || loaded->h != static_cast<int>(h))
        return error = "PNG dimensions differ from header", false;
    // SDL_ConvertSurface makes a copy even if the format already matches.
    if (loaded->format != SDL_PIXELFORMAT_RGBA32 || SDL_SurfaceHasColorKey(loaded.get())) {
        Surface converted(SDL_ConvertSurface(loaded.get(), SDL_PIXELFORMAT_RGBA32), SDL_DestroySurface);
        if (!converted) return error = SDL_GetError(), false;
        loaded = std::move(converted);
    }
    if (!SDL_LockSurface(loaded.get())) return error = SDL_GetError(), false;
    const std::unique_ptr<SDL_Surface, decltype(&SDL_UnlockSurface)> locked(loaded.get(), SDL_UnlockSurface);
    const size_t row_bytes = size_t{w} * sizeof(uint32_t);
    if (!loaded->pixels || loaded->pitch < static_cast<int>(row_bytes))
        return error = "PNG decoder returned an invalid pixel buffer", false;
    try {
        rgba.resize(size_t{w} * h);
    } catch (const std::bad_alloc&) {
        return error = "Cannot allocate PNG pixels", false;
    }
    const auto* row = static_cast<const uint8_t*>(loaded->pixels);
    for (uint32_t y = 0; y < h; ++y)
        std::memcpy(rgba.data() + size_t{y} * w, row + size_t{y} * static_cast<size_t>(loaded->pitch), row_bytes);
    width = w;
    height = h;
    error.clear();
    return true;
}

}  // namespace

std::string pack_name(uint32_t width, uint32_t height, uint64_t hash) {
    char name[64];
    std::snprintf(name, sizeof name, "%ux%u_%016llx.png", width, height, static_cast<unsigned long long>(hash));
    return name;
}

bool pack_hash(const std::string& name, uint32_t& width, uint32_t& height, uint64_t& hash) {
    const auto x = name.find('x'), underscore = name.find('_');
    if (x == 0 || x > 5 || underscore <= x + 1 || underscore > x + 6 ||
        name.size() - underscore != 21 || (!name.ends_with(".png") && !name.ends_with(".PNG")))
        return false;
    const auto parse = [](std::string_view text, auto& value, int base) {
        const auto end = text.data() + text.size();
        const auto result = std::from_chars(text.data(), end, value, base);
        return result.ec == std::errc{} && result.ptr == end;
    };
    const std::string_view text = name;
    uint32_t w = 0, h = 0;
    uint64_t key = 0;
    if (!parse(text.substr(0, x), w, 10) || !parse(text.substr(x + 1, underscore - x - 1), h, 10) ||
        !parse(text.substr(underscore + 1, 16), key, 16) || !w || !h)
        return false;
    width = w, height = h, hash = key;
    return true;
}

// Four lanes of 8 bytes, then a full avalanche (Billy Hatcher's pack hash).
uint64_t pack_bytes_hash(const uint8_t* p, size_t n) {
    constexpr uint64_t m = 0x9FB21C651E98DF25ull, seed = 0;
    uint64_t a = seed ^ 0x243F6A8885A308D3ull, b = seed + 0x13198A2E03707344ull, c = ~seed ^ 0xA4093822299F31D0ull, d = seed * m + n;
    size_t i = 0;
    for (; i + 32 <= n; i += 32) {
        uint64_t v[4];
        std::memcpy(v, p + i, 32);
        a = (a ^ v[0]) * m, a ^= a >> 29;
        b = (b ^ v[1]) * m, b ^= b >> 29;
        c = (c ^ v[2]) * m, c ^= c >> 29;
        d = (d ^ v[3]) * m, d ^= d >> 29;
    }
    uint64_t h = a ^ std::rotl(b, 16) ^ std::rotl(c, 32) ^ std::rotl(d, 48) ^ n;
    for (; i < n; ++i) h = (h ^ p[i]) * 0x100000001B3ull;
    h ^= h >> 33, h *= 0xFF51AFD7ED558CCDull, h ^= h >> 33, h *= 0xC4CEB9FE1A85EC53ull, h ^= h >> 33;  // (MurmurHash3's finaliser)
    return h;
}

uint64_t pack_key(uint64_t bytes_hash, uint32_t format, uint32_t size, uint64_t palette_hash) {
    uint64_t h = bytes_hash ^ (uint64_t{format} * 0x9e3779b97f4a7c15ull);
    h = (h ^ (h >> 31)) * 0xff51afd7ed558ccdull;
    h ^= uint64_t{size} * 0xc4ceb9fe1a85ec53ull;
    h = (h ^ (h >> 29)) * 0x9fb21c651e98df25ull;
    h ^= palette_hash;
    return h ^ (h >> 29);
}

bool mip_chain(std::vector<uint32_t>& px, uint32_t width, uint32_t height, uint32_t levels) {
    size_t total = size_t{width} * height;
    for (uint32_t l = 1; l < levels; ++l)
        total += size_t{std::max(width >> l, 1u)} * std::max(height >> l, 1u);
    try {
        px.resize(total);
    } catch (const std::bad_alloc&) {
        return false;
    }
    size_t from = 0;
    for (uint32_t l = 1; l < levels; ++l) {
        const uint32_t w = std::max(width >> (l - 1), 1u), h = std::max(height >> (l - 1), 1u);
        const uint32_t nw = std::max(w / 2, 1u), nh = std::max(h / 2, 1u);
        const size_t to = from + size_t{w} * h;
        for (uint32_t y = 0; y < nh; ++y)
            for (uint32_t x = 0; x < nw; ++x) {
                uint32_t sum[4] = {};
                for (uint32_t dy = 0; dy < 2; ++dy)
                    for (uint32_t dx = 0; dx < 2; ++dx) {
                        const uint32_t v = px[from + size_t{std::min(2 * y + dy, h - 1)} * w + std::min(2 * x + dx, w - 1)];
                        for (unsigned k = 0; k < 4; ++k) sum[k] += v >> (8 * k) & 0xffu;
                    }
                uint32_t v = 0;
                for (unsigned k = 0; k < 4; ++k) v |= ((sum[k] + 2) / 4) << (8 * k);
                px[to + size_t{y} * nw + x] = v;
            }
        from = to;
    }
    return true;
}

TexturePacks::TexturePacks(size_t keep_bytes) : keep_bytes_(keep_bytes), thread_([this] { run(); }) {}

TexturePacks::~TexturePacks() {
    {
        const std::lock_guard lock(m_);
        // Finish requested dumps before joining; obsolete loads need no shutdown I/O.
        std::erase_if(queue_, [](const Job& job) { return !job.save; });
        stop_ = true;
    }
    work_.notify_all();
    thread_.join();
}

void TexturePacks::configure(const std::filesystem::path& load, const std::filesystem::path& dump) {
    const std::lock_guard lock(asked_m_);
    if (load == asked_load_ && dump == asked_dump_) return;  // (the same as asked before: nothing to do)
    if (dump != asked_dump_) {
        const std::lock_guard jobs(m_);
        ++dump_generation_;
        failed_dumps_.clear();
        std::erase_if(queue_, [this](const Job& job) {
            if (!job.save) return false;
            dump_bytes_ -= job.pixels.capacity() * sizeof(uint32_t);
            return true;
        });
        dump_config_changed_ = true;
        idle_.notify_all();
    }
    asked_load_ = load, asked_dump_ = dump, asked_ = true;
}

void TexturePacks::reload() {
    const std::lock_guard lock(asked_m_);
    asked_ = true;
    retry_failed_dumps_ = true;
}

bool TexturePacks::update() {
    {
        const std::lock_guard lock(asked_m_);
        if (asked_) {
            asked_ = false;
            if (dump_config_changed_) {
                dumped_.clear();
                dump_config_changed_ = false;
            }
            load_ = asked_load_, dump_ = asked_dump_;
            ++generation_;
            // A reload makes pending replacements obsolete. Keep queued saves for the current dump folder.
            // Stop spending I/O and decode time on the old load generation.
            {
                const std::lock_guard jobs(m_);
                if (retry_failed_dumps_) {
                    for (const auto& name : failed_dumps_) dumped_.erase(name);
                    failed_dumps_.clear();
                    retry_failed_dumps_ = false;
                }
                std::erase_if(queue_, [generation = generation_](const Job& job) { return !job.save && job.generation != generation; });
                if (queue_.empty() && !busy_) idle_.notify_all();
            }

            index_.clear(), ready_.clear(), requested_.clear(), gone_.clear(), ready_bytes_ = 0;
            // Index regular files recursively. For duplicate names, use a
            // stable relative-path order independent of directory enumeration.
            std::error_code ec;
            if (!load_.empty() && std::filesystem::is_directory(load_, ec)) {
                for (auto it = std::filesystem::recursive_directory_iterator(load_, std::filesystem::directory_options::skip_permission_denied, ec);
                     !ec && it != std::filesystem::recursive_directory_iterator(); it.increment(ec)) {
                    std::error_code entry_error;
                    if (!it->is_regular_file(entry_error)) continue;
                    uint32_t w = 0, h = 0;
                    uint64_t hash = 0;
                    const std::string file = qilin::utf8_path(it->path().filename());
                    if (!pack_hash(file, w, h, hash)) continue;
                    const std::string name = pack_name(w, h, hash);
                    if (const auto [at, fresh] = index_.emplace(name, it->path()); !fresh) {
                        auto ignored = it->path();
                        if (ignored.lexically_relative(load_).generic_u8string() < at->second.lexically_relative(load_).generic_u8string())
                            std::swap(at->second, ignored);
                        std::fprintf(stderr, "qilin: texture packs: using %s for %s; ignoring %s\n",
                                     qilin::utf8_path(at->second).c_str(), name.c_str(), qilin::utf8_path(ignored).c_str());
                    }
                }
                if (ec) std::fprintf(stderr, "qilin: texture packs: can't read all of %s: %s\n", qilin::utf8_path(load_).c_str(), ec.message().c_str());
                std::fprintf(stderr, "qilin: texture packs: %zu replacements in %s\n", index_.size(), qilin::utf8_path(load_).c_str());
            }
            if (!dump_.empty()) {
                ec.clear();
                std::filesystem::create_directories(dump_, ec);
                if (ec) {
                    std::fprintf(stderr, "qilin: texture packs: can't make %s: %s; not dumping\n", qilin::utf8_path(dump_).c_str(), ec.message().c_str());
                    dump_.clear();
                } else {
                    std::fprintf(stderr, "qilin: texture packs: dumping the textures drawn to %s\n", qilin::utf8_path(dump_).c_str());
                }
            }
            return true;
        }
    }
    // Replacements read since: kept for their names (those read for an earlier generation dropped).
    std::vector<std::pair<std::string, std::unique_ptr<PackImage>>> done;
    std::vector<uint64_t> generations;
    {
        const std::lock_guard lock(m_);
        done.swap(done_), generations.swap(done_generation_);
    }
    for (size_t i = 0; i < done.size(); ++i)
        if (generations[i] == generation_ && done[i].second) {
            ready_bytes_ += done[i].second->pixels.size() * sizeof(uint32_t);
            ready_[done[i].first] = Ready{std::move(done[i].second)};
        }
    let_go();
    return false;
}

// Past keep_bytes_: the replacements drawn longest ago dropped (the GPU has
// them; those not drawn yet stay). Every one drawn was kept before, 85 MB for
// each 4096x4096 one with its levels, until the program ended.
void TexturePacks::let_go() {
    while (ready_bytes_ > keep_bytes_) {
        auto oldest = ready_.end();
        for (auto it = ready_.begin(); it != ready_.end(); ++it)
            if (it->second.drawn && (oldest == ready_.end() || it->second.drawn < oldest->second.drawn)) oldest = it;
        if (oldest == ready_.end()) return;
        ready_bytes_ -= oldest->second.image->pixels.size() * sizeof(uint32_t);
        gone_.insert(requested_.extract(oldest->first));
        ready_.erase(oldest);
    }
}

bool TexturePacks::ready(const std::string& name) {
    if (ready_.contains(name)) return true;
    if (const auto it = gone_.find(name); it != gone_.end()) ask(name, it->second);
    return false;
}

const PackImage* TexturePacks::replacement(const std::string& name, bool mipmapped) {
    if (const auto it = ready_.find(name); it != ready_.end()) {
        it->second.drawn = ++replaced_;
        return it->second.image.get();
    }
    ask(name, mipmapped);
    return nullptr;
}

// Read on the worker, once (until it's let go, or a reload).
void TexturePacks::ask(const std::string& name, bool mipmapped) {
    const auto file = index_.find(name);
    if (file == index_.end() || !requested_.emplace(name, mipmapped).second) return;
    {
        const std::lock_guard lock(m_);
        queue_.push_back(Job{generation_, name, file->second, mipmapped, false, 0, 0, {}});
    }
    work_.notify_one();
    gone_.erase(name);  // (last: `name` stays valid as the caller's, not the map's)
}

void TexturePacks::dump(const std::string& name, uint32_t width, uint32_t height, std::vector<uint32_t> rgba) {
    const std::lock_guard asked(asked_m_);
    if (dump_config_changed_) return;
    if (!want_dump(name) || !width || !height || rgba.size() != uint64_t(width) * height) return;

    static constexpr size_t kDumpBacklog = size_t{64} << 20;
    const size_t bytes = rgba.capacity() * sizeof(uint32_t);
    {
        const std::lock_guard lock(m_);
        // A single large snapshot can still be written when the queue is empty.
        if (dump_bytes_ && (dump_bytes_ >= kDumpBacklog || bytes > kDumpBacklog - dump_bytes_)) return;
        dumped_.insert(name);
        queue_.push_back(Job{dump_generation_, name, dump_ / name, false, true, width, height, std::move(rgba)});
        dump_bytes_ += bytes;
    }
    work_.notify_one();
}

void TexturePacks::wait_idle() {
    std::unique_lock lock(m_);
    idle_.wait(lock, [&] { return queue_.empty() && !busy_; });
}

void TexturePacks::run() {
    for (;;) {
        Job job;
        {
            std::unique_lock lock(m_);
            busy_ = false;
            if (queue_.empty()) idle_.notify_all();
            work_.wait(lock, [&] { return stop_ || !queue_.empty(); });
            if (stop_ && queue_.empty()) return;
            job = std::move(queue_.front());
            queue_.pop_front();
            busy_ = true;
        }
        std::string error;
        if (job.save) {
            // (A file already there is kept: a pack's author may have edited it in place.)
            const bool failed = save_new_png(job.file, job.width, job.height, job.pixels.data(), error) == NewPng::failed;
            if (failed)
                std::fprintf(stderr, "qilin: texture packs: %s can't be written: %s\n", qilin::utf8_path(job.file).c_str(), error.c_str());
            const size_t bytes = job.pixels.capacity() * sizeof(uint32_t);
            std::vector<uint32_t>().swap(job.pixels);
            const std::lock_guard lock(m_);
            dump_bytes_ -= bytes;
            // An in-flight failure from an old folder must not reopen a dump in the new one.
            if (failed && job.generation == dump_generation_) failed_dumps_.push_back(std::move(job.name));
            continue;
        }
        auto image = std::make_unique<PackImage>();
        if (load_png(job.file, image->width, image->height, image->pixels, error)) {
            const bool halves = !(image->width & (image->width - 1)) && !(image->height & (image->height - 1));
            image->levels = job.mipmapped && halves ? static_cast<uint32_t>(std::bit_width(std::max(image->width, image->height))) : 1u;
            if (!mip_chain(image->pixels, image->width, image->height, image->levels)) image->levels = 1;
        } else {
            // (Null: the game's own texture stays.)
            std::fprintf(stderr, "qilin: texture packs: %s can't be read: %s; the game's own texture is drawn\n", qilin::utf8_path(job.file).c_str(),
                         error.c_str());
            image.reset();
        }
        const std::lock_guard lock(m_);
        done_.emplace_back(std::move(job.name), std::move(image));
        done_generation_.push_back(job.generation);
    }
}

}  // namespace qilin::host
