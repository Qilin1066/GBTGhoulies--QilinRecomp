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
#include <string_view>
#include <system_error>

#include "path.hpp"

namespace qilin::host {

static_assert(std::endian::native == std::endian::little, "pack_bytes_hash reads little-endian words: the names must be the same everywhere");

namespace {

// `rgba`: width * height pixels, rows top to bottom, each pixel's bytes red,
// green, blue, alpha. False, with the reason in `error`, if it can't be
// written or read.
bool save_png(const std::filesystem::path& file, uint32_t width, uint32_t height, const uint32_t* rgba, std::string& error) {
    if (width == 0 || height == 0 || width > 16384 || height > 16384) return error = "an empty or too large picture", false;
    SDL_Surface* s = SDL_CreateSurfaceFrom(static_cast<int>(width), static_cast<int>(height), SDL_PIXELFORMAT_RGBA32, const_cast<uint32_t*>(rgba),
                                           static_cast<int>(width * 4));
    if (!s) return error = SDL_GetError(), false;
    const bool ok = SDL_SavePNG(s, qilin::utf8_path(file).c_str());
    if (!ok) error = SDL_GetError();
    SDL_DestroySurface(s);
    return ok;
}

bool load_png(const std::filesystem::path& file, uint32_t& width, uint32_t& height, std::vector<uint32_t>& rgba, std::string& error) {
    SDL_Surface* loaded = SDL_LoadPNG(qilin::utf8_path(file).c_str());
    if (!loaded) return error = SDL_GetError(), false;
    SDL_Surface* s = SDL_ConvertSurface(loaded, SDL_PIXELFORMAT_RGBA32);
    SDL_DestroySurface(loaded);
    if (!s) return error = SDL_GetError(), false;
    bool ok = s->w > 0 && s->h > 0 && s->w <= 16384 && s->h <= 16384;
    if (ok) {
        width = static_cast<uint32_t>(s->w), height = static_cast<uint32_t>(s->h);
        rgba.resize(size_t{width} * height);
        const auto* row = static_cast<const uint8_t*>(s->pixels);
        for (uint32_t y = 0; y < height; ++y) std::memcpy(rgba.data() + size_t{y} * width, row + size_t{y} * static_cast<size_t>(s->pitch), size_t{width} * 4);
    } else {
        error = "an empty or too large picture (at most 16384 pixels each way)";
    }
    SDL_DestroySurface(s);
    return ok;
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

void mip_chain(std::vector<uint32_t>& px, uint32_t width, uint32_t height, uint32_t levels) {
    size_t from = 0;
    for (uint32_t l = 1; l < levels; ++l) {
        const uint32_t w = std::max(width >> (l - 1), 1u), h = std::max(height >> (l - 1), 1u);
        const uint32_t nw = std::max(w / 2, 1u), nh = std::max(h / 2, 1u);
        const size_t to = px.size();
        px.resize(to + size_t{nw} * nh);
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
}

TexturePacks::TexturePacks() : thread_([this] { run(); }) {}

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
    asked_load_ = load, asked_dump_ = dump, asked_ = true;
}

void TexturePacks::reload() {
    const std::lock_guard lock(asked_m_);
    asked_ = true;
}

bool TexturePacks::update() {
    {
        const std::lock_guard lock(asked_m_);
        if (asked_) {
            asked_ = false;
            if (dump_ != asked_dump_) dumped_.clear();
            load_ = asked_load_, dump_ = asked_dump_;
            ++generation_;
            // A reload makes pending replacements obsolete. Keep requested saves,
            // but stop spending I/O and decode time on the old load generation.
            {
                const std::lock_guard jobs(m_);
                std::erase_if(queue_, [generation = generation_](const Job& job) { return !job.save && job.generation != generation; });
                if (queue_.empty() && !busy_) idle_.notify_all();
            }

            index_.clear(), ready_.clear(), requested_.clear();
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
        if (generations[i] == generation_ && done[i].second) ready_[done[i].first] = std::move(done[i].second);
    return false;
}

const PackImage* TexturePacks::replacement(const std::string& name, bool mipmapped) {
    if (const auto it = ready_.find(name); it != ready_.end()) return ++replaced_, it->second.get();
    const auto file = index_.find(name);
    if (file == index_.end() || !requested_.insert(name).second) return nullptr;
    {
        const std::lock_guard lock(m_);
        queue_.push_back(Job{generation_, name, file->second, mipmapped, false, 0, 0, {}});
    }
    work_.notify_one();
    return nullptr;
}

void TexturePacks::dump(const std::string& name, uint32_t width, uint32_t height, std::vector<uint32_t> rgba) {
    if (!want_dump(name) || !width || !height || rgba.size() != uint64_t(width) * height) return;
    dumped_.insert(name);
    {
        const std::lock_guard lock(m_);
        queue_.push_back(Job{generation_, name, dump_ / name, false, true, width, height, std::move(rgba)});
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
            std::error_code ec;
            if (!std::filesystem::exists(job.file, ec) && !save_png(job.file, job.width, job.height, job.pixels.data(), error))
                std::fprintf(stderr, "qilin: texture packs: %s can't be written: %s\n", qilin::utf8_path(job.file).c_str(), error.c_str());
            continue;
        }
        auto image = std::make_unique<PackImage>();
        if (load_png(job.file, image->width, image->height, image->pixels, error)) {
            const bool halves = !(image->width & (image->width - 1)) && !(image->height & (image->height - 1));
            image->levels = job.mipmapped && halves ? static_cast<uint32_t>(std::bit_width(std::max(image->width, image->height))) : 1u;
            mip_chain(image->pixels, image->width, image->height, image->levels);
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
