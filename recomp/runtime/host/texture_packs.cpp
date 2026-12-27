// Texture packs (texture_packs.hpp): Ridge Racer 7's class, with its PNG
// files read and written by SDL 3.4's own coder (as Ridge Racer 7's
// host/image.cpp does).
#include "texture_packs.hpp"

#include "png_read.hpp"
#include "sharp_textures.hpp"

#include <SDL3/SDL.h>

#include <algorithm>
#include <bit>
#include <charconv>
#include <chrono>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <initializer_list>
#include <limits>
#include <memory>
#include <optional>
#include <new>
#include <span>
#include <string_view>
#include <system_error>

#include "../platform/file_store.hpp"
#include "inflate.hpp"
#include "path.hpp"

namespace qilin::host {

static_assert(std::endian::native == std::endian::little, "pack_bytes_hash reads little-endian words: the names must be the same everywhere");

namespace {

bool valid_png_path(const std::filesystem::path& file) {
    return !file.empty() && file.native().find(std::filesystem::path::value_type{}) == std::filesystem::path::string_type::npos;
}

std::filesystem::path png_path(const std::filesystem::path& file) {
#if defined(_WIN32)
    const auto& name = file.native();
    if (name.starts_with(L"\\\\?\\") || name.starts_with(L"\\\\.\\")) return file;
    std::error_code ec;
    auto absolute = std::filesystem::absolute(file, ec).lexically_normal().make_preferred();
    if (ec || absolute.native().size() < 248) return file;
    const auto& full = absolute.native();
    if (full.starts_with(L"\\\\")) return L"\\\\?\\UNC\\" + full.substr(2);
    return L"\\\\?\\" + full;
#else
    return file;
#endif
}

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
// The texels of a picture's first `levels` levels.
size_t chain_texels(uint32_t w, uint32_t h, uint32_t levels) {
    size_t total = 0;
    for (uint32_t l = 0; l < levels; ++l) total += size_t{std::max(w >> l, 1u)} * std::max(h >> l, 1u);
    return total;
}

// Whether a PNG's pixels unpack to about as many bytes as its header's picture
// has (`raw`). The decoder unpacks all there are before it looks, up to 4 GB: a
// 16x16 picture's file of a few MB could take that. Small ones can't hold much.
bool png_unpacks(SDL_IOStream* in, uint64_t file, uint64_t raw) {
    constexpr size_t kSmall = size_t{64} << 10;
    std::vector<uint8_t> packed, plain;
    for (uint64_t at = 8; at + 12 <= file;) {
        uint8_t head[8];
        if (SDL_SeekIO(in, static_cast<Sint64>(at), SDL_IO_SEEK_SET) < 0 || SDL_ReadIO(in, head, sizeof head) != sizeof head) return false;
        const uint64_t length = uint32_t{head[0]} << 24 | uint32_t{head[1]} << 16 | uint32_t{head[2]} << 8 | head[3];
        if (!std::memcmp(head + 4, "CgBI", 4)) return false;  // (Apple's own kind: unpacked another way, its colours in another order)
        if (!std::memcmp(head + 4, "IEND", 4)) break;
        if (!std::memcmp(head + 4, "IDAT", 4)) {
            const size_t from = packed.size(), more = static_cast<size_t>(std::min(length, file - at - 8));
            packed.resize(from + more);
            if (more && SDL_ReadIO(in, packed.data() + from, more) != more) return false;
        }
        at += 12 + length;
    }
    if (packed.size() <= kSmall) return true;
    // (Some files have a few zeros too many: twice as much is let through.)
    plain.reserve(static_cast<size_t>(raw) + 2 * kSmall);
    return Inflater().run(packed, plain, static_cast<size_t>(raw) * 2 + 2 * kSmall);
}

// `levels`: how many finish_rgba makes, whose room is taken with the texels'.
bool load_png(const std::filesystem::path& requested, bool levels, uint32_t& width, uint32_t& height, std::vector<uint32_t>& rgba,
              std::string& error) {
    if (!valid_png_path(requested)) return error = "Invalid PNG source path", false;
    const auto file = png_path(requested);
    std::error_code file_error;
    if (!std::filesystem::is_regular_file(file, file_error))
        return error = "Cannot read PNG file: " + qilin::utf8_path(file), false;
    const std::unique_ptr<SDL_IOStream, decltype(&SDL_CloseIO)> stream(SDL_IOFromFile(qilin::utf8_path(file).c_str(), "rb"), SDL_CloseIO);
    if (!stream) return error = SDL_GetError(), false;
    // (What's wrong said so a pack's author can mend it: the file's size, a
    // picture of another kind saved under a .png name, the picture's size.)
    const auto size = SDL_GetIOSize(stream.get());
    if (size > std::numeric_limits<int32_t>::max()) return error = "PNG file is larger than 2 GB", false;
    if (size < 26) return error = "it's too short to be a PNG (" + std::to_string(std::max<Sint64>(size, 0)) + " bytes)", false;
    uint8_t header[26];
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
    // The usual kinds, read whole and unpacked at once, faster than by SDL.
    try {
        std::vector<uint8_t> whole(static_cast<size_t>(size) + kPngPadding);
        if (SDL_SeekIO(stream.get(), 0, SDL_IO_SEEK_SET) == 0 && SDL_ReadIO(stream.get(), whole.data(), static_cast<size_t>(size)) == static_cast<size_t>(size) &&
            png_pixels(std::span<const uint8_t>(whole).first(static_cast<size_t>(size)), w, h, rgba,
                       levels ? chain_texels(w, h, static_cast<uint32_t>(std::bit_width(std::max(w, h)))) : 0)) {
            width = w;
            height = h;
            error.clear();
            return true;
        }
    } catch (const std::bad_alloc&) {
        return error = "Cannot allocate PNG pixels", false;
    }
    // (A row's bytes, by the bits of a channel and the channels of the picture's kind, and one before each.)
    const uint32_t channels = header[25] == 2 ? 3 : header[25] == 4 ? 2 : header[25] == 6 ? 4 : 1;
    if (!png_unpacks(stream.get(), static_cast<uint64_t>(size), h * ((uint64_t{w} * channels * std::min<uint32_t>(header[24], 16) + 7) / 8 + 1)))
        return error = "it can't be decoded (damaged, cut short, or not the picture its first bytes say)", false;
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
        if (levels) rgba.reserve(chain_texels(w, h, static_cast<uint32_t>(std::bit_width(std::max(w, h)))));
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

std::string lower_ascii(std::string s) {
    for (char& ch : s)
        if (ch >= 'A' && ch <= 'Z') ch = char(ch - 'A' + 'a');
    return s;
}

// Every file under `folder` that may be of a pack, and what stopped the look, if
// anything did. A link isn't followed: a pack's could name any file, on another computer too.
std::vector<std::filesystem::path> pack_files(const std::filesystem::path& folder, std::error_code& ec, std::vector<std::filesystem::path>& links) {
    std::vector<std::filesystem::path> files;
    ec.clear(), links.clear();
    for (auto it = std::filesystem::recursive_directory_iterator(folder, std::filesystem::directory_options::skip_permission_denied, ec);
         !ec && it != std::filesystem::recursive_directory_iterator(); it.increment(ec)) {
        std::error_code entry_error;
        const std::string lower = lower_ascii(qilin::utf8_path(it->path().filename()));
        if (it->is_symlink(entry_error)) {
            it.disable_recursion_pending();
            if (!lower.starts_with('.')) links.push_back(it->path());
        } else if (it->is_directory(entry_error)) {
            // (".git", "__MACOSX" and the like hold no pictures.)
            if (lower.ends_with(".off") || lower.starts_with('.') || lower == "__macosx") it.disable_recursion_pending();
        } else if (it->is_regular_file(entry_error) && !lower.starts_with('.')) {
            files.push_back(it->path());
        }
    }
    return files;
}

// A decoded picture made ready: no larger than asked, with its levels.
bool finish_rgba(PackImage& image, bool mipmapped, uint32_t max_size, std::string& error) {
    const uint32_t longest = std::max(image.width, image.height);
    uint32_t drop = 0;
    while (max_size && longest >> drop > max_size) ++drop;
    const uint32_t levels = mipmapped ? static_cast<uint32_t>(std::bit_width(longest)) : drop + 1;
    image.levels = 1;
    if (levels == 1) return true;
    if (!mip_chain(image.pixels, image.width, image.height, levels)) {
        if (drop) return error = "there isn't the memory to make it smaller", false;
        return true;  // (its largest level alone)
    }
    size_t above = 0;
    for (uint32_t l = 0; l < drop; ++l) above += size_t{std::max(image.width >> l, 1u)} * std::max(image.height >> l, 1u);
    image.pixels.erase(image.pixels.begin(), image.pixels.begin() + static_cast<std::ptrdiff_t>(above));
    image.width = std::max(image.width >> drop, 1u), image.height = std::max(image.height >> drop, 1u);
    image.levels = levels - drop;
    return true;
}

// One level of blocks as RGBA8 (decode_texture takes whole blocks: cut to the level's size after).
void append_decoded(gfx::Blocks blocks, const uint8_t* data, uint32_t w, uint32_t h, std::vector<uint32_t>& out) {
    if (blocks == gfx::Blocks::Bc7) {
        const size_t start = out.size();
        out.resize(start + size_t{w} * h);
        gfx::decode_bc7(data, w, h, reinterpret_cast<uint8_t*>(out.data() + start));
        return;
    }
    gfx::TextureShape shape;
    shape.color_format = blocks == gfx::Blocks::Bc1 ? 0x0C : blocks == gfx::Blocks::Bc2 ? 0x0E : 0x0F;
    shape.width = (w + 3) & ~3u, shape.height = (h + 3) & ~3u;
    shape.compressed = true;
    const gfx::TextureData t = gfx::decode_texture(shape, data);
    const size_t from = out.size();
    out.resize(from + size_t{w} * h);
    for (uint32_t y = 0; y < h; ++y)
        std::memcpy(out.data() + from + size_t{y} * w, t.rgba.data() + size_t{y} * shape.width * 4, size_t{w} * 4);
}

constexpr uint32_t kMostBlocks = 8192;

}  // namespace

bool load_dds(const std::string& bytes, bool mipmapped, const PackOptions& options, PackImage& out, std::string& error) {
    const auto* p = reinterpret_cast<const uint8_t*>(bytes.data());
    const auto le32 = [&](size_t at) {
        uint32_t v;
        std::memcpy(&v, p + at, 4);
        return v;
    };
    if (bytes.size() < 128 || bytes.compare(0, 4, "DDS ") != 0 || le32(4) != 124)
        return error = "it isn't a DDS file (another kind of picture with a .dds name?)", false;
    const uint32_t h = le32(12), w = le32(16), flags = le32(80), fourcc = le32(84);
    if (!w || !h || w > 16384 || h > 16384)
        return error = "the picture is " + std::to_string(w) + "x" + std::to_string(h) + " (each side must be 1 to 16384 pixels)", false;
    if (le32(112) & 0x200200u) return error = "it's a cube map or a volume, not a flat picture", false;
    constexpr const char* kKinds = " (save it as DXT1, DXT3, DXT5, BC7 or 32-bit RGBA, or as a PNG)";
    gfx::Blocks blocks = gfx::Blocks::None;
    bool bgra = false, opaque = false;
    size_t at = 128;
    if (flags & 4) {
        const auto code = [](const char (&c)[5]) {
            return uint32_t{uint8_t(c[0])} | uint32_t{uint8_t(c[1])} << 8 | uint32_t{uint8_t(c[2])} << 16 | uint32_t{uint8_t(c[3])} << 24;
        };
        if (fourcc == code("DXT1")) blocks = gfx::Blocks::Bc1;
        else if (fourcc == code("DXT3")) blocks = gfx::Blocks::Bc2;
        else if (fourcc == code("DXT5")) blocks = gfx::Blocks::Bc3;
        else if (fourcc == code("DX10")) {
            if (bytes.size() < 148) return error = "it's cut short", false;
            at = 148;
            if (le32(132) != 3 || le32(140) > 1 || (le32(136) & 4)) return error = "it isn't one flat picture", false;
            switch (const uint32_t format = le32(128)) {  // DXGI_FORMAT, plain or sRGB (the game's colours are never converted)
                case 28: case 29: break;
                case 87: case 91: bgra = true; break;
                case 88: case 93: bgra = opaque = true; break;
                case 71: case 72: blocks = gfx::Blocks::Bc1; break;
                case 74: case 75: blocks = gfx::Blocks::Bc2; break;
                case 77: case 78: blocks = gfx::Blocks::Bc3; break;
                case 98: case 99: blocks = gfx::Blocks::Bc7; break;
                default: return error = "its format, DXGI " + std::to_string(format) + ", isn't read" + kKinds, false;
            }
        } else {
            std::string name;
            for (size_t i = 84; i < 88; ++i) name += p[i] >= 32 && p[i] < 127 ? char(p[i]) : '?';
            return error = "its format, " + name + ", isn't read" + kKinds, false;
        }
    } else if ((flags & 0x40) && le32(88) == 32 && le32(96) == 0xFF00u &&
               ((le32(92) == 0xFFu && le32(100) == 0xFF0000u) || (le32(92) == 0xFF0000u && le32(100) == 0xFFu))) {
        bgra = le32(92) == 0xFF0000u;
        opaque = !(flags & 1);
        if (!opaque && le32(104) != 0xFF000000u) return error = std::string("its alpha isn't where it's read") + kKinds, false;
    } else {
        return error = std::string("its pixels aren't 32-bit RGBA") + kKinds, false;
    }
    const uint32_t all = static_cast<uint32_t>(std::bit_width(std::max(w, h)));
    uint32_t levels = std::clamp(le32(28), 1u, all);
    const auto side = [](uint32_t of, uint32_t level) { return std::max(of >> level, 1u); };
    const auto level_bytes = [&](uint32_t level) {
        const size_t lw = side(w, level), lh = side(h, level);
        return blocks == gfx::Blocks::None ? lw * lh * 4 : (lw + 3) / 4 * ((lh + 3) / 4) * (blocks == gfx::Blocks::Bc1 ? 8 : 16);
    };
    std::vector<size_t> starts;
    for (uint32_t l = 0; l < levels; ++l) {
        if (level_bytes(l) > bytes.size() - at) {
            if (!l) return error = "it's cut short", false;
            levels = l;  // (the smaller levels its header promises aren't there: those that are do)
            break;
        }
        starts.push_back(at);
        at += level_bytes(l);
    }
    const bool make_levels = mipmapped && levels == 1 && all > 1;
    // The levels past the size asked for are left out; blocks go to the GPU
    // as they are, up to a size every GPU that takes them has images of (kMostBlocks).
    uint32_t first = 0;
    while (first + 1 < levels && options.max_size && side(std::max(w, h), first) > options.max_size) ++first;
    const uint32_t top = side(std::max(w, h), first);
    const uint32_t last = mipmapped ? levels : first + 1;
    out = {};
    out.width = side(w, first), out.height = side(h, first), out.levels = last - first;
    const bool too_large = options.max_size && top > options.max_size;
    const bool taken = blocks == gfx::Blocks::Bc7 ? options.bc7 : options.blocks;
    if (blocks != gfx::Blocks::None && taken && !make_levels && !too_large && top <= kMostBlocks) {
        out.blocks = blocks;
        const size_t end = starts[last - 1] + level_bytes(last - 1);
        out.block_data.assign(p + starts[first], p + end);
        return true;
    }
    out.pixels.reserve(chain_texels(out.width, out.height, make_levels || too_large ? static_cast<uint32_t>(std::bit_width(top)) : out.levels));
    for (uint32_t l = first; l < (too_large ? first + 1 : last); ++l) {
        if (blocks != gfx::Blocks::None) {
            append_decoded(blocks, p + starts[l], side(w, l), side(h, l), out.pixels);
            continue;
        }
        const size_t from = out.pixels.size(), count = size_t{side(w, l)} * side(h, l);
        out.pixels.resize(from + count);
        std::memcpy(out.pixels.data() + from, p + starts[l], count * 4);
        for (size_t i = from; i < from + count && (bgra || opaque); ++i) {
            uint32_t v = out.pixels[i];
            if (bgra) v = (v & 0xFF00FF00u) | (v >> 16 & 0xFFu) | (v & 0xFFu) << 16;
            out.pixels[i] = opaque ? v | 0xFF000000u : v;
        }
    }
    return make_levels || too_large ? finish_rgba(out, mipmapped, options.max_size, error) : true;
}

namespace {

// A replacement's file, made ready to upload (on a worker).
bool read_picture(const std::filesystem::path& file, bool mipmapped, const PackOptions& options, PackImage& image, std::string& error) try {
    if (lower_ascii(qilin::utf8_path(file.extension())) == ".dds") {
        std::string bytes;
        std::error_code ec;
        if (!std::filesystem::is_regular_file(file, ec) || !qilin::platform::read_file(file, bytes))
            return error = "the file can't be opened or read", false;
        return load_dds(bytes, mipmapped, options, image, error);
    }
    return load_png(file, mipmapped, image.width, image.height, image.pixels, error) && finish_rgba(image, mipmapped, options.max_size, error);
} catch (const std::bad_alloc&) {
    return error = "there isn't the memory for it", false;
}

// With no more memory than its texels take: one made smaller ("Largest
// replacement") kept its file's whole picture's, 340 MB for an 8192x8192 one
// counted as the 5 MB it has at 1024, for as long as it was kept.
bool load_picture(const std::filesystem::path& file, bool mipmapped, const PackOptions& options, PackImage& image, std::string& error) {
    if (!read_picture(file, mipmapped, options, image, error)) return false;
    try {
        if (image.pixels.capacity() > image.pixels.size() + image.pixels.size() / 16) std::vector<uint32_t>(image.pixels.begin(), image.pixels.end()).swap(image.pixels);
    } catch (const std::bad_alloc&) {  // (as it is, then)
    }
    return true;
}

}  // namespace

uint64_t pack_needs(const uint8_t (&head)[kPackHead], uint64_t file_bytes, bool mipmapped, const PackOptions& options) {
    // (Two copies as it is decoded; then one, and the texels with a third more for their levels.)
    const auto decoded = [](uint64_t w, uint64_t h) { return w > 16384 || h > 16384 ? 0 : w * h * 4 * 7 / 3; };
    const auto big = [&](size_t i) { return uint32_t{head[i]} << 24 | uint32_t{head[i + 1]} << 16 | uint32_t{head[i + 2]} << 8 | head[i + 3]; };
    const auto little = [&](size_t i) { return uint32_t{head[i + 3]} << 24 | uint32_t{head[i + 2]} << 16 | uint32_t{head[i + 1]} << 8 | head[i]; };
    if (!std::memcmp(head + 1, "PNG", 3)) {
        const uint64_t needs = decoded(big(16), big(20));
        return needs ? file_bytes + (head[24] == 16 ? needs * 12 / 7 : needs) : 0;  // (16 bits a channel: twice as large until the end)
    }
    if (std::memcmp(head, "DDS ", 4)) return 0;
    const uint32_t h = little(12), w = little(16);
    const uint64_t needs = decoded(w, h);
    if (!needs) return 0;
    // Blocks taken as they are (load_dds): the file and a copy. Of the levels
    // its header promises those that are there count: with the largest alone
    // the others are made, from its texels.
    const uint32_t kind = little(84), format = little(128);
    const bool more = kind == 0x30315844u;  // "DX10": the format after the header
    const bool bc7 = more && (format == 98 || format == 99), bc1 = more ? format == 71 || format == 72 : kind == 0x31545844u;
    const bool blocks = (little(80) & 4) && (!more || bc7 || (format >= 71 && format <= 78));
    const auto level = [&](uint32_t l) { return uint64_t{(std::max(w >> l, 1u) + 3) / 4} * ((std::max(h >> l, 1u) + 3) / 4) * (bc1 ? 8 : 16); };
    const uint32_t most = options.max_size ? std::min(options.max_size, kMostBlocks) : kMostBlocks;
    const uint32_t all = static_cast<uint32_t>(std::bit_width(std::max(w, h))), promised = std::clamp(little(28), 1u, all);
    uint64_t end = more ? 148 : 128;
    uint32_t levels = 0, first = 0;
    while (levels < promised && end + level(levels) <= file_bytes) end += level(levels++);
    while (options.max_size && first + 1 < levels && std::max(w, h) >> first > options.max_size) ++first;
    if (blocks && (bc7 ? options.bc7 : options.blocks) && (levels > 1 || !mipmapped || all == 1) && std::max(w, h) >> first <= most) return file_bytes * 2;
    return file_bytes + needs;
}

PackReading pack_reading(uint64_t computer_mb) {
    if (!computer_mb) return {uint64_t{512} << 20, UINT64_MAX};  // (not known)
    return {std::clamp<uint64_t>(computer_mb / 16, 256, 768) << 20, computer_mb / 2 << 20};
}

bool ReadingRoom::enter(uint64_t needs) {
    std::unique_lock lock(m_);
    const uint64_t mine = came_++;
    changed_.wait(lock, [&] { return closed_ || (mine == next_ && (!taken_ || taken_ + needs <= most_)); });
    if (closed_) return false;
    ++next_, taken_ += needs;
    lock.unlock();
    changed_.notify_all();  // (there may be room for the next one too)
    return true;
}

void ReadingRoom::leave(uint64_t needs) {
    {
        const std::lock_guard lock(m_);
        taken_ -= needs;
    }
    changed_.notify_all();
}

void ReadingRoom::close() {
    {
        const std::lock_guard lock(m_);
        closed_ = true;
    }
    changed_.notify_all();
}

std::string pack_name(uint32_t width, uint32_t height, uint64_t hash) {
    char name[64];
    std::snprintf(name, sizeof name, "%ux%u_%016llx.png", width, height, static_cast<unsigned long long>(hash));
    return name;
}

bool pack_hash(const std::string& name, uint32_t& width, uint32_t& height, uint64_t& hash) {
    const auto x = name.find('x'), underscore = name.find('_');
    if (x == 0 || x > 5 || underscore <= x + 1 || underscore > x + 6 || name.size() < underscore + 21) return false;
    const std::string kind = lower_ascii(name.substr(name.size() - 4));
    if (kind != ".png" && kind != ".dds") return false;
    if (std::string_view(" _-.").find(name[underscore + 17]) == std::string_view::npos) return false;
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
    try {
        px.resize(chain_texels(width, height, levels));
    } catch (const std::bad_alloc&) {
        return false;
    }
    size_t from = 0;
    for (uint32_t l = 1; l < levels; ++l) {
        const uint32_t w = std::max(width >> (l - 1), 1u), h = std::max(height >> (l - 1), 1u);
        const uint32_t nw = std::max(w / 2, 1u), nh = std::max(h / 2, 1u);
        const size_t to = from + size_t{w} * h;
        // (Two channels to a sum, 16 bits each; a side of 1 takes its one row or column twice.)
        const size_t right = w > 1, below = h > 1 ? w : 0;
        for (uint32_t y = 0; y < nh; ++y) {
            const uint32_t* row = px.data() + from + size_t{2 * y} * w;
            uint32_t* out = px.data() + to + size_t{y} * nw;
            for (uint32_t x = 0; x < nw; ++x, row += 2) {
                const uint32_t a = row[0], b = row[right], c = row[below], d = row[below + right];
                constexpr uint32_t kTwo = 0x00FF00FFu, kHalf = 0x00020002u;
                const uint32_t low = (a & kTwo) + (b & kTwo) + (c & kTwo) + (d & kTwo) + kHalf;
                const uint32_t high = (a >> 8 & kTwo) + (b >> 8 & kTwo) + (c >> 8 & kTwo) + (d >> 8 & kTwo) + kHalf;
                out[x] = (low >> 2 & kTwo) | (high >> 2 & kTwo) << 8;
            }
        }
        from = to;
    }
    return true;
}

TexturePacks::TexturePacks(size_t keep_bytes) : TexturePacks(keep_bytes, pack_reading(static_cast<uint64_t>(std::max(SDL_GetSystemRAM(), 0)))) {}
TexturePacks::TexturePacks(size_t keep_bytes, PackReading reading) : keep_bytes_(keep_bytes), reading_(reading), room_(reading.together) {}

TexturePacks::~TexturePacks() {
    {
        const std::lock_guard lock(m_);
        // Finish requested dumps before joining; obsolete loads need no shutdown I/O.
        std::erase_if(queue_, [](const Job& job) { return !job.save; });
        stop_ = true;
    }
    room_.close();
    work_.notify_all();
    for (std::thread& thread : threads_) thread.join();
}

void TexturePacks::configure(const std::filesystem::path& load, const std::filesystem::path& dump, PackOptions options) {
    const std::lock_guard lock(asked_m_);
    if (load == asked_load_ && dump == asked_dump_ && options == asked_options_) return;  // (the same as asked before: nothing to do)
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
    PackOptions other = options;
    other.sharpen = asked_options_.sharpen;
    const bool slider = options.sharpen && load == asked_load_ && dump == asked_dump_ && other == asked_options_;
    rests_ = slider ? std::chrono::steady_clock::now() + std::chrono::milliseconds(300) : std::chrono::steady_clock::time_point{};
    asked_load_ = load, asked_dump_ = dump, asked_options_ = options, asked_ = true;
}

void TexturePacks::reload() {
    const std::lock_guard lock(asked_m_);
    asked_ = true;
    reloaded_ = true;
    rests_ = {};
}

// The load folder's files by the textures they're for. What's there and
// can't be used is said, the first few of each kind by name: a pack whose
// files were renamed, or never extracted, did nothing and said nothing.
void TexturePacks::index_load() {
    found_ = "Texture packs are off.";
    if (load_.empty()) return;
    std::error_code ec;
    if (reloaded_) std::filesystem::create_directories(load_, ec);  // (somewhere to put them)
    ec.clear();
    found_ = "Texture packs: no replacements in " + qilin::utf8_path(load_) + ".";
    if (!std::filesystem::is_directory(load_, ec)) return;
    constexpr size_t kNamed = 8;
    size_t misnamed = 0, linked = 0, archives = 0, other_kinds = 0, twice = 0;
    const auto say = [&](size_t& count, const std::filesystem::path& file, const char* what) {
        if (++count <= kNamed) std::fprintf(stderr, "qilin: texture packs: %s %s\n", qilin::utf8_path(file).c_str(), what);
        else if (count == kNamed + 1) std::fprintf(stderr, "qilin: texture packs: (more like it aren't named)\n");
    };
    std::filesystem::path top = load_;
    std::vector<std::filesystem::path> links, files = pack_files(top, ec, links);
#if defined(_WIN32)
    // A folder whose path has 248 letters or more ends the look there, and the
    // files after it are missed: with the system's mark for long paths it goes on.
    // A file of 260 or more in a shorter folder is found, but opens only with it.
    if (std::error_code whole_error, again; ec || std::ranges::any_of(files, [](const std::filesystem::path& file) { return file.native().size() >= 260; })) {
        const std::filesystem::path whole = std::filesystem::absolute(load_, whole_error).make_preferred();
        if (const std::wstring& name = whole.native(); !whole_error && !name.starts_with(L"\\\\")) {
            std::filesystem::path marked(L"\\\\?\\" + name);
            if (auto more = pack_files(marked, again, links); more.size() >= files.size()) files = std::move(more), top = std::move(marked), ec = again;
        }
    }
#endif
    for (const std::filesystem::path& link : links) say(linked, link, "is a link to another place: not followed");
    // For duplicate names, use a stable relative-path order independent of
    // directory enumeration.
    const auto place = [&](const std::filesystem::path& file) {
        std::string name = qilin::utf8_path(file.lexically_relative(top));
        std::ranges::replace(name, '\\', '/');
        return name;
    };
    for (const std::filesystem::path& path : files) {
        const std::string file = qilin::utf8_path(path.filename()), lower = lower_ascii(file);
        uint32_t w = 0, h = 0;
        uint64_t hash = 0;
        if (!pack_hash(file, w, h, hash)) {
            const auto is = [&](std::initializer_list<std::string_view> kinds) {
                return std::ranges::any_of(kinds, [&](std::string_view kind) { return lower.ends_with(kind); });
            };
            if (is({".png", ".dds"})) say(misnamed, path, "isn't named as a texture (<width>x<height>_<16 digits>): not used");
            else if (is({".zip", ".7z", ".rar"})) say(archives, path, "is an archive: extract it here for its pictures to be used");
            else if (is({".jpg", ".jpeg", ".bmp", ".tga", ".webp", ".gif", ".tif", ".tiff"}))
                say(other_kinds, path, "isn't a PNG or a DDS picture: not used");
            continue;
        }
        const std::string name = pack_name(w, h, hash);
        if (const auto [at, fresh] = index_.emplace(name, path); !fresh) {
            auto ignored = path;
            if (place(ignored) < place(at->second))
                std::swap(at->second, ignored);
            if (++twice <= kNamed)
                std::fprintf(stderr, "qilin: texture packs: using %s for %s; ignoring %s\n",
                             qilin::utf8_path(at->second).c_str(), name.c_str(), qilin::utf8_path(ignored).c_str());
        }
    }
    if (twice > kNamed) std::fprintf(stderr, "qilin: texture packs: %zu files in all are for textures that have one already\n", twice);
    // Read ahead where the whole pack would fit in half of what is kept: a
    // file's size is the least its picture takes.
    uintmax_t on_disk = 0;
    for (const auto& [name, file] : index_) {
        std::error_code size_error;
        if (const auto size = std::filesystem::file_size(file, size_error); !size_error) on_disk += size;
        if (on_disk > keep_bytes_ / 2) break;
    }
    if (on_disk <= keep_bytes_ / 2)
        for (const auto& [name, file] : index_) ahead_.push_back(name);
    if (ec) std::fprintf(stderr, "qilin: texture packs: can't read all of %s: %s\n", qilin::utf8_path(load_).c_str(), ec.message().c_str());
    std::fprintf(stderr, "qilin: texture packs: %zu replacements in %s\n", index_.size(), qilin::utf8_path(load_).c_str());
    if (!index_.empty()) found_ = "Texture packs: " + std::to_string(index_.size()) + (index_.size() == 1 ? " replacement." : " replacements.");
    if (const size_t unused = misnamed + other_kinds)
        found_ += " " + std::to_string(unused) + (unused == 1 ? " picture isn't" : " pictures aren't") + " named or saved as one (the log says which).";
    if (archives) found_ += " Archives have to be extracted.";
}

// What the dump folder has already, from earlier runs: those textures aren't
// decoded, copied and queued again only for the writer to find them there.
void TexturePacks::index_dump() {
    dumped_.clear();
    if (dump_.empty()) return;
    std::error_code ec;
    for (auto it = std::filesystem::directory_iterator(dump_, ec); !ec && it != std::filesystem::directory_iterator(); it.increment(ec)) {
        std::error_code entry_error;
        const std::string file = qilin::utf8_path(it->path().filename());
        uint32_t w = 0, h = 0;
        uint64_t hash = 0;
        if (it->is_regular_file(entry_error) && pack_hash(file, w, h, hash)) dumped_.insert(pack_name(w, h, hash));
    }
    const std::lock_guard jobs(m_);
    for (const Job& job : queue_)
        if (job.save) dumped_.insert(job.name);
}

bool TexturePacks::update() {
    {
        const std::lock_guard lock(asked_m_);
        if (asked_ && (!pictures_ || std::chrono::steady_clock::now() >= rests_)) {
            asked_ = false;
            // Dumping switched on or off only: the replacements stay as they
            // are (all were read again, the game's own textures shown meanwhile).
            const bool pictures = reloaded_ || load_ != asked_load_ || !(options_ == asked_options_) || !pictures_;
            // Only the sharper textures' slider moved: the pack's files are as
            // they were (all were found, read and decoded again).
            PackOptions sharper = options_;
            sharper.sharpen = asked_options_.sharpen;
            const bool files = reloaded_ || load_ != asked_load_ || !(sharper == asked_options_) || !pictures_;
            load_ = asked_load_, dump_ = asked_dump_, options_ = asked_options_;
            ++generation_;
            if (pictures) pictures_ = generation_;
            if (files) files_ = generation_;
            // A reload makes pending replacements obsolete. Keep queued saves for the current dump folder.
            // Stop spending I/O and decode time on the old load generation.
            {
                const std::lock_guard jobs(m_);
                if (reloaded_) {
                    for (const auto& name : failed_dumps_) dumped_.erase(name);
                    failed_dumps_.clear();
                }
                std::erase_if(queue_, [&](const Job& job) { return !job.save && job.generation != (job.texels.empty() ? files_ : pictures_); });
                if (queue_.empty() && !busy_) idle_.notify_all();
            }

            if (pictures && !files) {
                for (const std::string& name : sharp_)
                    if (const auto it = ready_.find(name); it != ready_.end()) ready_bytes_ -= it->second.image->bytes(), ready_.erase(it);
                sharp_.clear();
                std::erase_if(unreadable_, [this](const std::string& name) { return !index_.contains(name); });
            } else if (pictures) {
                index_.clear(), shown_.clear(), ready_.clear(), requested_.clear(), gone_.clear(), unreadable_.clear(), ahead_.clear(), sharp_.clear(), ready_bytes_ = 0;
                left_out_ = LeftOut::No;
                index_load();
            }
            if (dump_config_changed_ || reloaded_) unsaved_ = kNone;
            if (!dump_.empty()) {
                std::error_code ec;
                std::filesystem::create_directories(dump_, ec);
                if (ec) {
                    std::fprintf(stderr, "qilin: texture packs: can't make %s: %s; not dumping\n", qilin::utf8_path(dump_).c_str(), ec.message().c_str());
                    dump_.clear();
                    unsaved_ = kToSay;
                } else {
                    std::fprintf(stderr, "qilin: texture packs: dumping the textures drawn to %s\n", qilin::utf8_path(dump_).c_str());
                }
            }
            if (dump_config_changed_ || reloaded_) index_dump();
            dump_config_changed_ = reloaded_ = false;
            return true;
        }
    }
    ++looks_;
    // Replacements read since: kept for their names (those read for an earlier generation dropped).
    std::vector<std::pair<std::string, std::unique_ptr<PackImage>>> done;
    std::vector<uint64_t> generations;
    {
        const std::lock_guard lock(m_);
        done.swap(done_), generations.swap(done_generation_);
    }
    for (size_t i = 0; i < done.size(); ++i) {
        // (One kept as it is may have a file of its own since: that was dropped too, and never read again.)
        if (generations[i] != pictures(done[i].first) || (plain_.contains(done[i].first) && !index_.contains(done[i].first))) continue;
        if (!done[i].second) {
            unreadable_.insert(done[i].first);
            if (left_out_ == LeftOut::No && index_.contains(done[i].first)) left_out_ = LeftOut::ToSay;
            continue;
        }
        ready_bytes_ += done[i].second->bytes();
        ready_[done[i].first] = Ready{std::move(done[i].second), 0, looks_};
    }
    let_go(keep_bytes_);
    read_ahead();
    return false;
}

// A pack small enough is read before its textures are drawn, one file at a
// time while the workers have nothing else to do: each was asked for by its
// first draw, so every room showed the game's own textures for a moment.
void TexturePacks::read_ahead() {
    if (ahead_.empty()) return;
    if (ready_bytes_ >= keep_bytes_ / 2) return ahead_.clear();  // (the rest as they're drawn)
    {
        const std::lock_guard lock(m_);
        if (busy_ || !queue_.empty()) return;
    }
    while (!ahead_.empty()) {
        const std::string name = std::move(ahead_.back());
        ahead_.pop_back();
        if (requested_.contains(name) || gone_.contains(name)) continue;
        return ask(name, true);
    }
}

// Past `most` bytes (keep_bytes_): the replacements drawn longest ago dropped (the GPU has
// them; those not drawn yet stay). Every one drawn was kept before, 85 MB for
// each 4096x4096 one with its levels, until the program ended. First of all go
// those that came kUndrawnLooks frames ago and still weren't drawn, as their
// room was left meanwhile: kept, a few of a large pack's took all the room, and
// every other one was dropped as it was drawn and read again for each new use.
constexpr uint64_t kUndrawnLooks = 600;
void TexturePacks::let_go(size_t most) {
    while (ready_bytes_ > most) {
        auto oldest = ready_.end();
        for (auto it = ready_.begin(); it != ready_.end(); ++it)
            if ((it->second.drawn || looks_ - it->second.came >= kUndrawnLooks) && (oldest == ready_.end() || it->second.drawn < oldest->second.drawn)) oldest = it;
        if (oldest == ready_.end()) return;
        ready_bytes_ -= oldest->second.image->bytes();
        sharp_.erase(oldest->first);  // (made again if it's asked for again)
        gone_.insert(requested_.extract(oldest->first));
        ready_.erase(oldest);
    }
}

bool TexturePacks::ready(const std::string& name) {
    if (own_picture(name)) return true;
    if (ready_.contains(name)) return true;
    if (const auto it = gone_.find(name); it != gone_.end()) ask(name, it->second);
    return false;
}

std::shared_ptr<const PackImage> TexturePacks::replacement(const std::string& name, bool mipmapped) {
    if (const auto* mine = own_picture(name)) return *mine;
    if (const auto it = ready_.find(name); it != ready_.end()) {
        it->second.drawn = ++replaced_;
        if (index_.contains(name)) shown_.insert(name);
        return it->second.image;
    }
    ask(name, mipmapped);
    return nullptr;
}

void TexturePacks::set_own(std::unordered_map<std::string, std::shared_ptr<const PackImage>> pictures) {
    // (Every texture is looked at again as they come or go: their names aren't known until then.)
    if (own_.empty() != pictures.empty()) ++generation_;
    own_ = std::move(pictures);
    static uint64_t given = 0;
    own_generation_ = own_.empty() ? 0 : ++given;
}

std::vector<std::string> TexturePacks::status() {
    std::vector<std::string> lines;
    if (!index_.empty()) {
        const auto made = size_t(std::ranges::count_if(ready_, [&](const auto& r) { return sharp_.contains(r.first); }));
        const size_t known = ready_.size() - made + unreadable_.size();
        const size_t reading = requested_.size() > known ? requested_.size() - known : 0;
        std::string line = "texture packs: " + std::to_string(index_.size()) + " replacements, " + std::to_string(ready_.size() - made + gone_.size()) + " read, " + std::to_string(shown_.size()) + " drawn";
        if (reading) line += ", " + std::to_string(reading) + " being read";
        if (!unreadable_.empty()) line += ", " + std::to_string(unreadable_.size()) + " can't be read";
        lines.push_back(std::move(line));
    }
    if (sharpening()) lines.push_back("textures made sharper: " + std::to_string(sharp_.size()));
    if (dumping()) {
        const std::lock_guard lock(m_);
        std::string line = "textures saved: " + std::to_string(saved_);
        if (!failed_dumps_.empty()) line += ", " + std::to_string(failed_dumps_.size()) + " failed";
        lines.push_back(std::move(line));
    }
    return lines;
}

// One more worker, with m_ held and a job just queued, where those there are
// all busy: up to four (a pack's pictures take a good part of a second each
// to decode at 4096 x 4096), and half the processor's threads at most.
void TexturePacks::start_worker() {
    const size_t most = std::clamp(std::thread::hardware_concurrency() / 2, 1u, 4u);
    if (threads_.size() >= most || threads_.size() >= queue_.size() + busy_) return;
    try {
        threads_.emplace_back([this] { run(); });
    } catch (const std::system_error& e) {
        if (threads_.empty()) std::fprintf(stderr, "qilin: texture packs: can't start a thread to read them: %s\n", e.what());
    }
}

// Read on a worker, once (until it's let go, or a reload).
void TexturePacks::ask(const std::string& name, bool mipmapped) {
    const auto file = index_.find(name);
    if (file == index_.end() || !requested_.emplace(name, mipmapped).second) return;
    {
        const std::lock_guard lock(m_);
        // Before the dumps: those can wait, a texture on the screen shouldn't.
        const auto dumps = std::find_if(queue_.begin(), queue_.end(), [](const Job& job) { return job.save; });
        queue_.insert(dumps, Job{pictures_, name, file->second, mipmapped, false, 0, 0, {}, options_});
        start_worker();
    }
    work_.notify_one();
    gone_.erase(name);  // (last: `name` stays valid as the caller's, not the map's)
}

// QILIN_SHARP_TRACE=1: which textures are made sharper, how long each took, and which are kept as they are.
static bool trace_sharp() {
    static const bool on = std::getenv("QILIN_SHARP_TRACE") != nullptr;
    return on;
}

bool TexturePacks::sharpen(const std::string& name, const gfx::TextureShape& shape, const uint8_t* texels, bool wrap_x, bool wrap_y) {
    if (!sharpens(name) || unreadable_.contains(name)) return false;
    if (sharp_.contains(name)) return true;
    Job job{pictures_, name, {}, true, false, 0, 0, {}, options_, shape, {texels, texels + shape.bytes}, wrap_x, wrap_y};
    {
        const std::lock_guard lock(m_);
        const auto dumps = std::find_if(queue_.begin(), queue_.end(), [](const Job& j) { return j.save; });
        queue_.insert(dumps, std::move(job));
        start_worker();
    }
    work_.notify_one();
    sharp_.insert(name);
    return true;
}

void TexturePacks::keep_plain(const std::string& name, const char* why) {
    if (plain_.insert(name).second && trace_sharp()) std::fprintf(stderr, "qilin: sharper textures: %s kept as it is: drawn %s\n", name.c_str(), why);
    if (!sharp_.erase(name)) return;
    if (const auto it = ready_.find(name); it != ready_.end()) ready_bytes_ -= it->second.image->bytes(), ready_.erase(it);
}

namespace {
constexpr size_t kDumpBacklog = size_t{64} << 20;
// A single large snapshot can still be written when the queue is empty.
bool backlog_takes(size_t waiting, size_t bytes) { return !waiting || (waiting < kDumpBacklog && bytes <= kDumpBacklog - waiting); }
}  // namespace

bool TexturePacks::dump_room(size_t bytes) {
    const std::lock_guard lock(m_);
    return backlog_takes(dump_bytes_, bytes);
}

bool TexturePacks::dump(const std::string& name, uint32_t width, uint32_t height, std::vector<uint32_t> rgba) {
    const std::lock_guard asked(asked_m_);
    if (dump_config_changed_) return true;  // (every texture is looked at again once the change is taken up)
    if (!want_dump(name) || !width || !height || rgba.size() != uint64_t(width) * height) return true;

    const size_t bytes = rgba.capacity() * sizeof(uint32_t);
    {
        const std::lock_guard lock(m_);
        if (!backlog_takes(dump_bytes_, bytes)) return false;
        dumped_.insert(name);
        queue_.push_back(Job{dump_generation_, name, dump_ / name, false, true, width, height, std::move(rgba), {}});
        dump_bytes_ += bytes;
        start_worker();
    }
    work_.notify_one();
    return true;
}

void TexturePacks::wait_idle() {
    std::unique_lock lock(m_);
    idle_.wait(lock, [&] { return queue_.empty() && !busy_; });
}

// A replacement's file, once there is room to read it beside the others: up
// to four were read at once whatever their size, 10 GB for four of 16384x16384.
bool TexturePacks::read(const Job& job, PackImage& image, std::string& error) {
    uint64_t needs = 0;
    bool looked = false;
    {
        std::error_code ec;
        const auto bytes = std::filesystem::file_size(job.file, ec);
        uint8_t head[kPackHead]{};
        std::ifstream in(job.file, std::ios::binary);
        in.read(reinterpret_cast<char*>(head), sizeof head);
        looked = !ec && in.gcount() >= 32;
        if (looked) needs = pack_needs(head, bytes, job.mipmapped, job.options);
    }
    // Something else under a .dds name is told by its first bytes: it was read whole, however large, to say so.
    if (looked && !needs && lower_ascii(qilin::utf8_path(job.file.extension())) == ".dds") {
        std::string start(128, '\0');
        std::ifstream in(job.file, std::ios::binary);
        in.read(start.data(), static_cast<std::streamsize>(start.size()));
        start.resize(static_cast<size_t>(in.gcount()));
        return load_dds(start, job.mipmapped, job.options, image, error);
    }
    if (needs > reading_.one) {
        char text[200];
        std::snprintf(text, sizeof text, "reading it takes %" PRIu64 " MB of memory, more than half of what this computer has (make it smaller, or a DDS with its mipmaps)", needs >> 20);
        return error = text, false;
    }
    if (!room_.enter(needs)) return false;  // (closing: nothing to say)
    const bool read = load_picture(job.file, job.mipmapped, job.options, image, error);  // (throws nothing)
    room_.leave(needs);
    return read;
}

// One of the game's own made larger; false also without the memory for it (the game's own stays).
static bool made_larger(const gfx::TextureShape& shape, const uint8_t* texels, bool wrap_x, bool wrap_y, float strength, PackImage& out) try {
    return sharper_texture(shape, texels, wrap_x, wrap_y, strength, out);
} catch (const std::bad_alloc&) {
    return false;
}

void TexturePacks::run() {
    std::unique_lock lock(m_);
    for (;;) {
        work_.wait(lock, [&] { return stop_ || !queue_.empty(); });
        if (queue_.empty()) return;
        Job job = std::move(queue_.front());
        queue_.pop_front();
        ++busy_;
        lock.unlock();
        std::string error;
        if (job.save) {
            // (A file already there is kept: a pack's author may have edited it in place.)
            const NewPng result = save_new_png(job.file, job.width, job.height, job.pixels.data(), error);
            const size_t bytes = job.pixels.capacity() * sizeof(uint32_t);
            std::vector<uint32_t>().swap(job.pixels);
            lock.lock();
            dump_bytes_ -= bytes;
            saved_ += result == NewPng::written;
            // An in-flight failure from an old folder must not reopen a dump in the new one.
            if (result == NewPng::failed && job.generation == dump_generation_) {
                // (The first few: with a full disk it's every texture.)
                if (failed_dumps_.size() < 8) std::fprintf(stderr, "qilin: texture packs: %s can't be written: %s\n", qilin::utf8_path(job.file).c_str(), error.c_str());
                else if (failed_dumps_.size() == 8) std::fprintf(stderr, "qilin: texture packs: (more that can't be written aren't named)\n");
                failed_dumps_.push_back(std::move(job.name));
                int none = kNone;
                unsaved_.compare_exchange_strong(none, kToSay);
            }
        } else if (!job.texels.empty()) {
            auto image = std::make_unique<PackImage>();
            const auto began = std::chrono::steady_clock::now();
            if (!made_larger(job.shape, job.texels.data(), job.wrap_x, job.wrap_y, float(job.options.sharpen) / 100, *image)) image.reset();
            if (trace_sharp())
                std::fprintf(stderr, "qilin: sharper textures: %s made in %.1f ms, %zu KB\n", job.name.c_str(),
                             std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count(), image ? image->bytes() >> 10 : size_t{0});
            lock.lock();
            done_.emplace_back(std::move(job.name), std::move(image));
            done_generation_.push_back(job.generation);
        } else {
            auto image = std::make_unique<PackImage>();
            uint64_t hash = 0;
            if (!read(job, *image, error)) {
                // (Null: the game's own texture stays.)
                if (!error.empty())
                    std::fprintf(stderr, "qilin: texture packs: %s can't be read: %s; the game's own texture is drawn\n", qilin::utf8_path(job.file).c_str(),
                                 error.c_str());
                image.reset();
            } else if (uint32_t w = 0, h = 0; pack_hash(job.name, w, h, hash)) {
                // (Drawn all the same: over the whole of the original. By the
                // sides' cross products, a rounded pixel of either allowed.)
                const uint64_t across = uint64_t{image->width} * h, down = uint64_t{image->height} * w;
                if (std::max(across, down) - std::min(across, down) > std::max(w, h))
                    std::fprintf(stderr, "qilin: texture packs: %s is %ux%u, another shape than the game's %ux%u: it's drawn stretched\n",
                                 qilin::utf8_path(job.file).c_str(), image->width, image->height, w, h);
            }
            lock.lock();
            done_.emplace_back(std::move(job.name), std::move(image));
            done_generation_.push_back(job.generation);
        }
        --busy_;
        if (queue_.empty() && !busy_) idle_.notify_all();
    }
}

}  // namespace qilin::host
