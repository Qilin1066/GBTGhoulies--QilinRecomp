#include "texture.hpp"

#include <algorithm>
#include <bit>
#include <cstring>

#include "bc7.hpp"
#include "strf.hpp"

namespace qilin::gfx {

namespace {

enum class Kind : uint8_t { Unsupported, Argb8, Xrgb8, Rgb565, Argb1555, Xrgb1555, Argb4444, L8, Al8, A8, A8l8, Abgr8, Bgra8, Rgba8, Rgba5551, Rgba4444, L16, Dxt1, Dxt3, Dxt5, P8, G8b8, R8b8, R6g5b5 };

struct FormatInfo {
    Kind kind;
    uint8_t bits;
    bool linear;
};

// The X_D3DFMT codes (XDK 5659), swizzled and linear.
FormatInfo format_info(uint32_t code) {
    switch (code) {
        case 0x00: return {Kind::L8, 8, false};
        case 0x01: return {Kind::Al8, 8, false};
        case 0x02: return {Kind::Argb1555, 16, false};
        case 0x03: return {Kind::Xrgb1555, 16, false};
        case 0x04: return {Kind::Argb4444, 16, false};
        case 0x05: return {Kind::Rgb565, 16, false};
        case 0x06: return {Kind::Argb8, 32, false};
        case 0x07: return {Kind::Xrgb8, 32, false};
        case 0x0B: return {Kind::P8, 8, false};  // palettized: an index into the stage's palette
        case 0x0C: return {Kind::Dxt1, 4, false};
        case 0x0E: return {Kind::Dxt3, 8, false};
        case 0x0F: return {Kind::Dxt5, 8, false};
        case 0x10: return {Kind::Argb1555, 16, true};
        case 0x11: return {Kind::Rgb565, 16, true};
        case 0x12: return {Kind::Argb8, 32, true};
        case 0x13: return {Kind::L8, 8, true};
        case 0x19: return {Kind::A8, 8, false};
        case 0x1A: return {Kind::A8l8, 16, false};
        case 0x1B: return {Kind::Al8, 8, true};
        case 0x1C: return {Kind::Xrgb1555, 16, true};
        case 0x1D: return {Kind::Argb4444, 16, true};
        case 0x1E: return {Kind::Xrgb8, 32, true};
        case 0x1F: return {Kind::A8, 8, true};
        case 0x20: return {Kind::A8l8, 16, true};
        // The bump-map formats (V8U8, L6V5U5), read as the GPU's G8B8 and
        // R6G5B5, and R8B8.
        case 0x16: return {Kind::R8b8, 16, true};
        case 0x17: return {Kind::G8b8, 16, true};
        case 0x27: return {Kind::R6g5b5, 16, false};
        case 0x28: return {Kind::G8b8, 16, false};
        case 0x29: return {Kind::R8b8, 16, false};
        case 0x37: return {Kind::R6g5b5, 16, true};
        case 0x32: return {Kind::L16, 16, false};
        case 0x35: return {Kind::L16, 16, true};
        case 0x38: return {Kind::Rgba5551, 16, false};
        case 0x39: return {Kind::Rgba4444, 16, false};
        case 0x3A: return {Kind::Abgr8, 32, false};
        case 0x3B: return {Kind::Bgra8, 32, false};
        case 0x3C: return {Kind::Rgba8, 32, false};
        case 0x3D: return {Kind::Rgba5551, 16, true};
        case 0x3E: return {Kind::Rgba4444, 16, true};
        case 0x3F: return {Kind::Abgr8, 32, true};
        case 0x40: return {Kind::Bgra8, 32, true};
        case 0x41: return {Kind::Rgba8, 32, true};
        default: return {Kind::Unsupported, 0, false};
    }
}

// A channel of 4, 5 or 6 bits as 8, rounded to the nearest: looked up rather
// than divided for each texel (or each colour of a DXT block).
template <uint32_t Bits>
struct Expanded {
    uint8_t v[1u << Bits];
    constexpr Expanded() : v{} {
        for (uint32_t i = 0; i < (1u << Bits); ++i) v[i] = uint8_t((i * 255 + ((1u << Bits) - 1) / 2) / ((1u << Bits) - 1));
    }
};
constexpr Expanded<4> k4;
constexpr Expanded<5> k5;
constexpr Expanded<6> k6;

// Swap the red and blue bytes in two little-endian ARGB words at once.
uint64_t argb_pair(uint64_t bytes) {
    static_assert(std::endian::native == std::endian::little);
    return (bytes & 0xFF00FF00FF00FF00ull) |
           ((bytes & 0x000000FF000000FFull) << 16) |
           ((bytes & 0x00FF000000FF0000ull) >> 16);
}

// One texel of kind K at p as RGBA8 at o: a template, so that the loops
// over a level (decode_texels) have no switch inside them.
template <Kind K>
inline void texel(const uint8_t* p, uint8_t* o) {
    const uint32_t h = uint32_t(p[0]) | uint32_t(K == Kind::L8 || K == Kind::Al8 || K == Kind::A8 ? 0 : p[1]) << 8;
    if constexpr (K == Kind::Argb8) o[0] = p[2], o[1] = p[1], o[2] = p[0], o[3] = p[3];
    else if constexpr (K == Kind::Xrgb8) o[0] = p[2], o[1] = p[1], o[2] = p[0], o[3] = 255;
    else if constexpr (K == Kind::Abgr8) o[0] = p[0], o[1] = p[1], o[2] = p[2], o[3] = p[3];
    else if constexpr (K == Kind::Bgra8) o[0] = p[1], o[1] = p[2], o[2] = p[3], o[3] = p[0];
    else if constexpr (K == Kind::Rgba8) o[0] = p[3], o[1] = p[2], o[2] = p[1], o[3] = p[0];
    else if constexpr (K == Kind::Rgb565) o[0] = k5.v[h >> 11], o[1] = k6.v[h >> 5 & 63], o[2] = k5.v[h & 31], o[3] = 255;
    else if constexpr (K == Kind::Argb1555) o[0] = k5.v[h >> 10 & 31], o[1] = k5.v[h >> 5 & 31], o[2] = k5.v[h & 31], o[3] = h >> 15 ? 255 : 0;
    else if constexpr (K == Kind::Xrgb1555) o[0] = k5.v[h >> 10 & 31], o[1] = k5.v[h >> 5 & 31], o[2] = k5.v[h & 31], o[3] = 255;
    else if constexpr (K == Kind::Argb4444) o[0] = k4.v[h >> 8 & 15], o[1] = k4.v[h >> 4 & 15], o[2] = k4.v[h & 15], o[3] = k4.v[h >> 12];
    else if constexpr (K == Kind::Rgba5551) o[0] = k5.v[h >> 11], o[1] = k5.v[h >> 6 & 31], o[2] = k5.v[h >> 1 & 31], o[3] = h & 1 ? 255 : 0;
    else if constexpr (K == Kind::Rgba4444) o[0] = k4.v[h >> 12], o[1] = k4.v[h >> 8 & 15], o[2] = k4.v[h >> 4 & 15], o[3] = k4.v[h & 15];
    else if constexpr (K == Kind::L8) o[0] = o[1] = o[2] = p[0], o[3] = 255;
    else if constexpr (K == Kind::Al8) o[0] = o[1] = o[2] = o[3] = p[0];
    else if constexpr (K == Kind::A8) o[0] = o[1] = o[2] = 0, o[3] = p[0];
    else if constexpr (K == Kind::A8l8) o[0] = o[1] = o[2] = p[0], o[3] = p[1];
    else if constexpr (K == Kind::L16) o[0] = o[1] = o[2] = p[1], o[3] = 255;
    // Two channels in a 16-bit texel, the high byte first by name; the
    // channels a format lacks read 1 (the bump maps' signed bytes stay
    // as they are, for the texture modes to read as two's complement).
    else if constexpr (K == Kind::G8b8) o[0] = 255, o[1] = p[1], o[2] = p[0], o[3] = 255;
    else if constexpr (K == Kind::R8b8) o[0] = p[1], o[1] = 255, o[2] = p[0], o[3] = 255;
    else if constexpr (K == Kind::R6g5b5) {
        // L6V5U5: an unsigned 6-bit luminance; V and U signed 5-bit, as
        // signed bytes of the same value.
        auto s5 = [](uint32_t v) { const int x = int(v & 31) - (v & 16 ? 32 : 0); return uint8_t(int8_t(std::clamp(x * 127 / 15, -128, 127))); };
        o[0] = k6.v[h >> 10 & 63], o[1] = s5(h >> 5), o[2] = s5(h), o[3] = 255;
    } else o[0] = o[1] = o[2] = o[3] = 0;
}

// A level's texels of kind K, row by row: source texel x of row y at
// src + (at_x[x] + at_y[y]) · bpp (a swizzled level: the x and y bits
// interleave into places of their own, so a texel's offset is its x part
// or'd with its y part, added here as they share no bits), or at
// src + y · pitch + x · bpp (a linear one, at_x null).
template <Kind K, bool ExpandedPalette = false>
void decode_texels(const uint8_t* src, uint8_t* dst, uint32_t w, uint32_t h, uint32_t bpp, size_t pitch,
                   const uint32_t* at_x, const uint32_t* at_y, const uint8_t* palette) {
    const auto decode = [&](const uint8_t* p, uint8_t* o) {  // ([&]: clang warns of a named capture that a kind without a palette leaves unused)
        // P8 indices address A8R8G8B8 palette entries directly.
        if constexpr (ExpandedPalette) std::memcpy(o, palette + size_t(*p) * 4, 4);
        else if constexpr (K == Kind::P8) texel<Kind::Argb8>(palette + size_t(*p) * 4, o);
        else texel<K>(p, o);
    };
    for (uint32_t y = 0; y < h; ++y, dst += size_t(w) * 4) {
        if constexpr (K == Kind::Argb8 || K == Kind::Xrgb8) {
            // Bit zero of a swizzled row belongs to X, so even/odd
            // pairs are adjacent in the source as well as the output.
            const auto row_pairs = [&](const uint8_t* row, auto offset) {
                uint32_t x = 0;
                for (; x + 1 < w; x += 2) {
                    uint64_t bytes;
                    std::memcpy(&bytes, row + size_t(offset(x)) * 4, sizeof(bytes));
                    bytes = argb_pair(bytes);
                    if constexpr (K == Kind::Xrgb8) bytes |= 0xFF000000FF000000ull;
                    std::memcpy(dst + size_t(x) * 4, &bytes, sizeof(bytes));
                }
                if (x < w) decode(row + size_t(offset(x)) * 4, dst + size_t(x) * 4);
            };
            if (at_x) row_pairs(src + size_t(at_y[y]) * 4, [at_x](uint32_t x) { return at_x[x]; });
            else row_pairs(src + size_t(y) * pitch, [](uint32_t x) { return x; });
        } else {
            if constexpr (K == Kind::Abgr8) {
                if (!at_x) {
                    std::memcpy(dst, src + size_t(y) * pitch, size_t(w) * 4);
                    continue;
                }
            }
            if (at_x) {
                const uint8_t* row = src + size_t(at_y[y]) * bpp;
                for (uint32_t x = 0; x < w; ++x) decode(row + size_t(at_x[x]) * bpp, dst + size_t(x) * 4);
            } else {
                const uint8_t* row = src + size_t(y) * pitch;
                for (uint32_t x = 0; x < w; ++x) decode(row + size_t(x) * bpp, dst + size_t(x) * 4);
            }
        }
    }
}

using DecodeTexels = decltype(&decode_texels<Kind::Argb8>);

// Subtracting the mask increments its interleaved bits while leaving the
// bits for the other coordinates clear after masking.
void fill_swizzle_offsets(std::vector<uint32_t>& offsets, uint32_t size, uint32_t mask) {
    offsets.resize(size);
    uint32_t offset = 0;
    for (uint32_t& value : offsets) {
        value = offset;
        offset = (offset - mask) & mask;
    }
}

DecodeTexels decoder(Kind k) {
    switch (k) {
#define QILIN_KIND(name) \
    case Kind::name: return decode_texels<Kind::name>;
        QILIN_KIND(Argb8) QILIN_KIND(Xrgb8) QILIN_KIND(Rgb565) QILIN_KIND(Argb1555) QILIN_KIND(Xrgb1555) QILIN_KIND(Argb4444)
        QILIN_KIND(L8) QILIN_KIND(Al8) QILIN_KIND(A8) QILIN_KIND(A8l8) QILIN_KIND(Abgr8) QILIN_KIND(Bgra8) QILIN_KIND(Rgba8)
        QILIN_KIND(Rgba5551) QILIN_KIND(Rgba4444) QILIN_KIND(L16) QILIN_KIND(P8) QILIN_KIND(G8b8) QILIN_KIND(R8b8) QILIN_KIND(R6g5b5)
#undef QILIN_KIND
        default: return decode_texels<Kind::Unsupported>;
    }
}

// One 4x4 block of DXT1 colours (and the 1-bit alpha DXT1 gives, or opaque).
void dxt_colors(const uint8_t* b, uint8_t out[16][4], bool dxt1) {
    const uint32_t c0 = uint32_t(b[0]) | uint32_t(b[1]) << 8, c1 = uint32_t(b[2]) | uint32_t(b[3]) << 8;
    uint8_t pal[4][4];
    auto rgb = [](uint32_t c, uint8_t* o) { o[0] = k5.v[c >> 11], o[1] = k6.v[c >> 5 & 63], o[2] = k5.v[c & 31], o[3] = 255; };
    rgb(c0, pal[0]);
    rgb(c1, pal[1]);
    if (c0 > c1 || !dxt1) {
        for (int k = 0; k < 3; ++k) {
            pal[2][k] = uint8_t((2 * pal[0][k] + pal[1][k] + 1) / 3);
            pal[3][k] = uint8_t((pal[0][k] + 2 * pal[1][k] + 1) / 3);
        }
        pal[2][3] = pal[3][3] = 255;
    } else {
        for (int k = 0; k < 3; ++k) pal[2][k] = uint8_t((pal[0][k] + pal[1][k]) / 2), pal[3][k] = 0;
        pal[2][3] = 255;
        pal[3][3] = 0;
    }
    const uint32_t bits = uint32_t(b[4]) | uint32_t(b[5]) << 8 | uint32_t(b[6]) << 16 | uint32_t(b[7]) << 24;
    for (int i = 0; i < 16; ++i) std::memcpy(out[i], pal[bits >> (2 * i) & 3], 4);
}

void dxt_block(Kind k, const uint8_t* b, uint8_t out[16][4]) {
    if (k == Kind::Dxt1) return dxt_colors(b, out, true);
    dxt_colors(b + 8, out, false);
    if (k == Kind::Dxt3) {
        for (int i = 0; i < 16; ++i) out[i][3] = k4.v[b[i / 2] >> (4 * (i & 1)) & 15];
    } else {
        const uint32_t a0 = b[0], a1 = b[1];
        uint8_t a[8] = {uint8_t(a0), uint8_t(a1)};
        if (a0 > a1) {
            for (int i = 1; i < 7; ++i) a[i + 1] = uint8_t(((7 - i) * a0 + i * a1 + 3) / 7);
        } else {
            for (int i = 1; i < 5; ++i) a[i + 1] = uint8_t(((5 - i) * a0 + i * a1 + 2) / 5);
            a[6] = 0, a[7] = 255;
        }
        uint64_t bits = 0;
        for (int i = 0; i < 6; ++i) bits |= uint64_t(b[2 + i]) << (8 * i);
        for (int i = 0; i < 16; ++i) out[i][3] = a[bits >> (3 * i) & 7];
    }
}


}  // namespace

uint32_t swizzle_offset(uint32_t x, uint32_t y, uint32_t z, uint32_t width, uint32_t height, uint32_t depth) {
    uint32_t r = 0, bit = 0;
    for (uint64_t m = 1; (m < width || m < height || m < depth) && bit < 32; m <<= 1) {
        if (bit < 32 && m < width) r |= (x & m ? 1u : 0u) << bit++;
        if (bit < 32 && m < height) r |= (y & m ? 1u : 0u) << bit++;
        if (bit < 32 && m < depth) r |= (z & m ? 1u : 0u) << bit++;
    }
    return r;
}

size_t TextureData::level_bytes(uint32_t l) const {
    if (blocks == Blocks::None) return size_t(level_width(l)) * level_height(l) * level_depth(l) * 4;
    const size_t block = blocks == Blocks::Bc1 ? 8 : 16;
    return ((size_t(level_width(l)) + 3) / 4) * ((size_t(level_height(l)) + 3) / 4) * level_depth(l) * block;
}

bool TextureData::has_complete_data() const {
    if (!width || !height || !depth || !levels || levels > uint32_t(std::bit_width(std::max({width, height, depth}))) ||
        (faces != 1 && faces != 6) || (faces == 6 && (depth != 1 || width != height)) ||
        blocks > Blocks::Bc7 || texels().size() % faces != 0)
        return false;

    size_t remaining = texels().size() / faces;
    const size_t bytes_per_unit = blocks == Blocks::None ? 4 : blocks == Blocks::Bc1 ? 8 : 16;
    for (uint32_t l = 0; l < levels; ++l) {
        const size_t w = level_width(l), h = level_height(l), d = level_depth(l);
        const size_t units_x = blocks == Blocks::None ? w : (w + 3) / 4;
        const size_t units_y = blocks == Blocks::None ? h : (h + 3) / 4;
        // Check against the available bytes before multiplying dimensions.
        if (units_x > remaining / bytes_per_unit / units_y / d) return false;
        remaining -= units_x * units_y * d * bytes_per_unit;
    }
    return remaining == 0;
}

size_t TextureData::level_offset(uint32_t face, uint32_t level) const {
    size_t off = 0, face_bytes = 0;
    for (uint32_t l = 0; l < levels; ++l) face_bytes += level_bytes(l);
    off = face_bytes * face;
    for (uint32_t l = 0; l < level; ++l) off += level_bytes(l);
    return off;
}

bool shrink_to_fit(TextureData& t, uint32_t max_size) {
    if (!max_size || (t.width <= max_size && t.height <= max_size) || t.faces != 1 || t.depth != 1 || t.blocks != Blocks::None ||
        !t.has_complete_data())
        return false;
    if (t.owner) t.rgba.assign(t.borrowed.begin(), t.borrowed.end()), t.borrowed = {}, t.owner.reset();
    while (t.levels > 1 && (t.width > max_size || t.height > max_size)) {
        t.rgba.erase(t.rgba.begin(), t.rgba.begin() + std::ptrdiff_t(t.level_bytes(0)));
        t.width = t.level_width(1), t.height = t.level_height(1);
        --t.levels;
    }
    while (t.width > max_size || t.height > max_size) {
        const uint32_t w = std::max(1u, t.width / 2), h = std::max(1u, t.height / 2);
        const uint32_t sx = t.width > 1 ? 2 : 1, sy = t.height > 1 ? 2 : 1;
        std::vector<uint8_t> out(size_t(w) * h * 4);
        for (uint32_t y = 0; y < h; ++y)
            for (uint32_t x = 0; x < w; ++x)
                for (uint32_t c = 0; c < 4; ++c) {
                    uint32_t sum = 0;
                    for (uint32_t j = 0; j < sy; ++j)
                        for (uint32_t i = 0; i < sx; ++i) sum += t.rgba[((size_t(y) * sy + j) * t.width + size_t(x) * sx + i) * 4 + c];
                    out[(size_t(y) * w + x) * 4 + c] = uint8_t((sum + sx * sy / 2) / (sx * sy));
                }
        t.rgba = std::move(out);
        t.width = w, t.height = h;
    }
    return true;
}

bool texture_shape(uint32_t format, uint32_t size, TextureShape* out, std::string* why) {
    const auto reject = [why](const std::string& message) {
        if (why) *why = message;
        return false;
    };
    TextureShape s;
    s.color_format = format >> 8 & 0xFF;
    const FormatInfo info = format_info(s.color_format);
    if (info.kind == Kind::Unsupported) return reject(strf("texture format %#x", s.color_format));
    s.cube = format & 4;
    const uint32_t dims = format >> 4 & 0xF;
    if (dims != 2 && dims != 3) return reject(strf("a texture with %u dimensions", dims));
    s.linear = info.linear;
    s.compressed = info.kind == Kind::Dxt1 || info.kind == Kind::Dxt3 || info.kind == Kind::Dxt5;
    s.bits_per_texel = info.bits;
    s.palettized = info.kind == Kind::P8;
    if (s.linear) {
        if (dims != 2) return reject("a linear texture without two dimensions");
        s.width = (size & 0xFFF) + 1;
        s.height = (size >> 12 & 0xFFF) + 1;
        s.pitch = ((size >> 24 & 0xFF) + 1) * 64;
        if (s.pitch < s.width * info.bits / 8) return reject("a linear texture pitch shorter than its row");
        s.levels = 1;
        s.bytes = size_t(s.pitch) * s.height;
    } else {
        s.width = 1u << (format >> 20 & 0xF);
        s.height = 1u << (format >> 24 & 0xF);
        s.depth = dims == 3 ? 1u << (format >> 28 & 0xF) : 1;
        // A header asking for more levels than the largest dimension halves
        // to 1 has as many as it does, as xemu's pgraph clamps them (no level
        // smaller than 1x1); it is drawn, not refused.
        s.levels = std::clamp(format >> 16 & 0xF, 1u, uint32_t(std::bit_width(std::max({s.width, s.height, s.depth}))));
        if (!s.compressed && uint64_t(s.width) * s.height * s.depth > uint64_t(UINT32_MAX) + 1)
            return reject("a texture exceeding the swizzled address range");
        size_t face = 0;
        for (uint32_t l = 0; l < s.levels; ++l) {
            const uint32_t w = std::max(1u, s.width >> l), h = std::max(1u, s.height >> l), d = std::max(1u, s.depth >> l);
            face += s.compressed ? size_t(std::max(1u, w / 4)) * std::max(1u, h / 4) * (info.bits * 2) * d
                                 : size_t(w) * h * d * info.bits / 8;
        }
        if (s.cube) face = (face + 127) & ~size_t(127);  // cube faces start on 128-byte boundaries
        s.bytes = face * (s.cube ? 6 : 1);
    }
    if (s.cube && (s.linear || s.width != s.height || dims != 2))
        return reject("a cube texture without square two-dimensional faces in a supported layout");
    if (s.bytes > uint64_t(UINT32_MAX) + 1) return reject("a texture exceeding guest address space");
    if (out) *out = s;
    if (why) why->clear();
    return true;
}

TextureData texture_blocks(const TextureShape& s, const uint8_t* data) { return texture_blocks(s, data, nullptr); }

TextureData texture_blocks(const TextureShape& s, const uint8_t* data, std::shared_ptr<const void> owner) {
    const FormatInfo info = format_info(s.color_format);
    if (!data || (info.kind != Kind::Dxt1 && info.kind != Kind::Dxt3 && info.kind != Kind::Dxt5)) return {};
    TextureData t;
    t.width = s.width, t.height = s.height, t.depth = s.depth, t.levels = s.levels, t.faces = s.cube ? 6 : 1;
    t.blocks = info.kind == Kind::Dxt1 ? Blocks::Bc1 : info.kind == Kind::Dxt3 ? Blocks::Bc2 : Blocks::Bc3;
    // The guest's face: its levels' blocks back to back (the same sizes as
    // here: a level under 4×4 is one block), padded to 128 bytes in a cube.
    size_t face_bytes = 0;
    for (uint32_t l = 0; l < t.levels; ++l) face_bytes += t.level_bytes(l);
    if (owner && !s.cube) {
        t.owner = std::move(owner), t.borrowed = {data, face_bytes};
        return t;
    }
    t.rgba.resize(face_bytes * t.faces);
    const size_t guest_face = s.cube ? (face_bytes + 127) & ~size_t(127) : face_bytes;
    for (uint32_t f = 0; f < t.faces; ++f) std::memcpy(t.rgba.data() + face_bytes * f, data + guest_face * f, face_bytes);
    return t;
}

void decode_bc7(const uint8_t* blocks, uint32_t w, uint32_t h, uint8_t* rgba) {
    for (uint32_t y = 0; y < h; y += 4)
        for (uint32_t x = 0; x < w; x += 4, blocks += 16) {
            uint8_t px[16][4];
            bc7::decode(blocks, px);
            for (uint32_t r = 0; r < 4 && y + r < h; ++r)
                std::memcpy(rgba + (size_t(y + r) * w + x) * 4, px[r * 4], size_t(std::min(4u, w - x)) * 4);
        }
}

TextureData decode_texture(const TextureShape& s, const uint8_t* data, const uint8_t* palette) {
    const FormatInfo info = format_info(s.color_format);
    if (!data || info.kind == Kind::Unsupported) return {};
    TextureData t;
    t.width = s.width, t.height = s.height, t.depth = s.depth, t.levels = s.levels, t.faces = s.cube ? 6 : 1, t.linear = s.linear;
    t.rgba.resize(t.level_offset(t.faces, 0));
    if (info.kind == Kind::P8 && !palette) return t;
    const uint32_t bpp = info.bits / 8;
    size_t face_bytes = 0;
    for (uint32_t l = 0; l < s.levels; ++l) {
        const uint32_t w = t.level_width(l), h = t.level_height(l), d = t.level_depth(l);
        face_bytes += s.compressed ? size_t(std::max(1u, w / 4)) * std::max(1u, h / 4) * (info.bits * 2) * d : size_t(w) * h * d * bpp;
    }
    if (s.cube) face_bytes = (face_bytes + 127) & ~size_t(127);
    DecodeTexels decode = decoder(info.kind);
    uint8_t expanded_palette[256 * 4];
    if (info.kind == Kind::P8 && size_t(s.width) * s.height * s.depth >= 4096) {
        // Convert each entry once when the level is large enough to reuse it.
        for (size_t i = 0; i < sizeof(expanded_palette); i += 4)
            texel<Kind::Argb8>(palette + i, expanded_palette + i);
        palette = expanded_palette;
        decode = decode_texels<Kind::P8, true>;
    }
    std::vector<uint32_t> at_x, at_y;
    for (uint32_t f = 0; f < t.faces; ++f) {
        const uint8_t* src = data + face_bytes * f;
        for (uint32_t l = 0; l < s.levels; ++l) {
            const uint32_t w = t.level_width(l), h = t.level_height(l), d = t.level_depth(l);
            uint8_t* dst = t.rgba.data() + t.level_offset(f, l);
            if (s.compressed) {
                const uint32_t bw = std::max(1u, w / 4), bh = std::max(1u, h / 4), block = info.bits * 2;
                const size_t src_slice = size_t(bw) * bh * block, dst_slice = size_t(w) * h * 4;
                for (uint32_t z = 0; z < d; ++z) {
                    for (uint32_t by = 0; by < bh; ++by)
                        for (uint32_t bx = 0; bx < bw; ++bx) {
                            uint8_t px[16][4];
                            dxt_block(info.kind, src + (size_t(by) * bw + bx) * block, px);
                            if (w >= 4 && h >= 4) {  // the block's four rows of four
                                for (uint32_t r = 0; r < 4; ++r)
                                    std::memcpy(dst + (size_t(by * 4 + r) * w + bx * 4) * 4, px[r * 4], 16);
                                continue;
                            }
                            for (uint32_t i = 0; i < 16; ++i) {
                                const uint32_t x = bx * 4 + i % 4, y = by * 4 + i / 4;
                                if (x < w && y < h) std::memcpy(dst + (size_t(y) * w + x) * 4, px[i], 4);
                            }
                        }
                    src += src_slice;
                    dst += dst_slice;
                }
            } else if (s.linear) {
                decode(src, dst, w, h, bpp, s.pitch, nullptr, nullptr, palette);
            } else {
                constexpr uint32_t all_bits = UINT32_MAX;
                fill_swizzle_offsets(at_x, w, swizzle_offset(all_bits, 0, 0, w, h, d));
                fill_swizzle_offsets(at_y, h, swizzle_offset(0, all_bits, 0, w, h, d));
                const uint32_t mask_z = swizzle_offset(0, 0, all_bits, w, h, d);
                uint32_t offset_z = 0;
                for (uint32_t z = 0; z < d; ++z) {
                    decode(src + size_t(offset_z) * bpp, dst + size_t(z) * h * w * 4,
                           w, h, bpp, 0, at_x.data(), at_y.data(), palette);
                    offset_z = (offset_z - mask_z) & mask_z;
                }
                src += size_t(w) * h * d * bpp;
            }
        }
    }
    return t;
}

}  // namespace qilin::gfx
