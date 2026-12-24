// Sharper textures (sharp_textures.hpp): a cubic enlargement, warped. Where
// the graphics card blends two texels, an outline is a ramp as wide as a texel
// is on the screen. Each new texel here takes its colour from a little further
// away from the nearest outline (warp sharpening), so the ramp gets narrow, its
// place stays, and nothing gets brighter or darker by it: no halos.
#include "sharp_textures.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

namespace qilin::host {
namespace {

using Plane = std::vector<float>;

struct Kernel {  // Mitchell and Netravali's cubics
    float b, c;
    float operator()(float x) const {
        x = std::fabs(x);
        if (x < 1) return ((12 - 9 * b - 6 * c) * x * x * x + (-18 + 12 * b + 6 * c) * x * x + 6 - 2 * b) / 6;
        if (x < 2) return ((-b - 6 * c) * x * x * x + (6 * b + 30 * c) * x * x + (-12 * b - 48 * c) * x + 8 * b + 24 * c) / 6;
        return 0;
    }
};
constexpr Kernel kSmooth{1, 0}, kEven{1.0f / 3, 0};  // (neither goes past the colours it is between)

size_t beside(ptrdiff_t at, size_t n, bool wrap) {
    const auto size = ptrdiff_t(n);
    return size_t(wrap ? (at % size + size) % size : std::clamp<ptrdiff_t>(at, 0, size - 1));
}

// `parts` values a texel, `scale` times as many texels each way.
template <size_t parts>
Plane enlarge(const Plane& from, size_t w, size_t h, size_t scale, const Kernel& kernel, bool wrap_x, bool wrap_y) {
    std::array<std::array<float, 4>, 4> weights{};
    std::array<ptrdiff_t, 4> first{};
    for (size_t p = 0; p < scale; ++p) {
        const float at = (float(p) + 0.5f) / float(scale) - 0.5f, base = std::floor(at);
        first[p] = ptrdiff_t(base) - 1;
        for (size_t k = 0; k < 4; ++k) weights[p][k] = kernel(at - base + 1 - float(k));
    }
    const size_t wide = w * scale;
    Plane across(wide * h * parts), out(wide * h * scale * parts), row((w + 6) * parts);
    for (size_t y = 0; y < h; ++y) {
        for (size_t x = 0; x < w + 6; ++x) std::copy_n(&from[(y * w + beside(ptrdiff_t(x) - 3, w, wrap_x)) * parts], parts, &row[x * parts]);
        float* to = &across[y * wide * parts];
        for (size_t x = 0; x < w; ++x)
            for (size_t p = 0; p < scale; ++p) {
                const float* a = &row[size_t(ptrdiff_t(x) + 3 + first[p]) * parts];
                const std::array<float, 4>& k = weights[p];
                for (size_t i = 0; i < parts; ++i) *to++ = a[i] * k[0] + a[parts + i] * k[1] + a[2 * parts + i] * k[2] + a[3 * parts + i] * k[3];
            }
    }
    const size_t length = wide * parts;
    for (size_t y = 0; y < h; ++y)
        for (size_t p = 0; p < scale; ++p) {
            const auto line = [&](ptrdiff_t k) { return &across[beside(ptrdiff_t(y) + first[p] + k, h, wrap_y) * length]; };
            const float *a = line(0), *b = line(1), *c = line(2), *d = line(3);
            const std::array<float, 4>& k = weights[p];
            float* to = &out[(y * scale + p) * length];
            for (size_t i = 0; i < length; ++i) to[i] = a[i] * k[0] + b[i] * k[1] + c[i] * k[2] + d[i] * k[3];
        }
    return out;
}

// Each value with its two neighbours each way (middle, side), then with the two beyond them (far).
template <size_t parts>
Plane blur(const Plane& from, size_t w, size_t h, float middle, float side, float far, bool wrap_x, bool wrap_y) {
    Plane across(from.size()), out(from.size()), row((w + 4) * parts);
    for (size_t y = 0; y < h; ++y) {
        for (size_t x = 0; x < w + 4; ++x) std::copy_n(&from[(y * w + beside(ptrdiff_t(x) - 2, w, wrap_x)) * parts], parts, &row[x * parts]);
        const float *a = row.data(), *b = a + parts, *c = b + parts, *d = c + parts, *e = d + parts;
        float* to = &across[y * w * parts];
        for (size_t i = 0; i < w * parts; ++i) to[i] = c[i] * middle + (b[i] + d[i]) * side + (a[i] + e[i]) * far;
    }
    const size_t length = w * parts;
    for (size_t y = 0; y < h; ++y) {
        const auto line = [&](ptrdiff_t k) { return &across[beside(ptrdiff_t(y) + k, h, wrap_y) * length]; };
        const float *a = line(-2), *b = line(-1), *c = line(0), *d = line(1), *e = line(2);
        float* to = &out[y * length];
        for (size_t i = 0; i < length; ++i) to[i] = c[i] * middle + (b[i] + d[i]) * side + (a[i] + e[i]) * far;
    }
    return out;
}

// How far each place of `from` rises to the right and downwards, between its neighbours.
void slopes(const Plane& from, size_t w, size_t h, bool wrap_x, bool wrap_y, Plane& right, Plane& down) {
    right.resize(from.size()), down.resize(from.size());
    for (size_t y = 0; y < h; ++y) {
        const float *row = &from[y * w], *above = &from[beside(ptrdiff_t(y) - 1, h, wrap_y) * w], *below = &from[beside(ptrdiff_t(y) + 1, h, wrap_y) * w];
        float *r = &right[y * w], *d = &down[y * w];
        for (size_t x = 1; x + 1 < w; ++x) r[x] = row[x + 1] - row[x - 1];
        r[0] = row[beside(1, w, wrap_x)] - row[beside(-1, w, wrap_x)];
        r[w - 1] = row[beside(ptrdiff_t(w), w, wrap_x)] - row[beside(ptrdiff_t(w) - 2, w, wrap_x)];
        for (size_t x = 0; x < w; ++x) d[x] = below[x] - above[x];
    }
}

// The enlargement alone blurs: its fine detail first made clearer by this
// much, held between the darkest and the lightest of a texel's neighbours.
constexpr float kClearer = 0.6f;
Plane clearer(const Plane& from, size_t w, size_t h, bool wrap_x, bool wrap_y) {
    Plane soft = blur<4>(from, w, h, 0.5f, 0.25f, 0, wrap_x, wrap_y);
    for (size_t y = 0; y < h; ++y)
        for (size_t x = 0; x < w; ++x) {
            std::array<const float*, 9> near{};
            for (size_t k = 0; k < 9; ++k) near[k] = &from[(beside(ptrdiff_t(y + k / 3) - 1, h, wrap_y) * w + beside(ptrdiff_t(x + k % 3) - 1, w, wrap_x)) * 4];
            for (size_t i = 0; i < 4; ++i) {
                float least = near[0][i], most = least;
                for (size_t k = 1; k < 9; ++k) least = std::min(least, near[k][i]), most = std::max(most, near[k][i]);
                float& v = soft[(y * w + x) * 4 + i];
                v = std::clamp(near[4][i] + kClearer * (near[4][i] - v), least, most);
            }
        }
    return soft;
}

constexpr float kEdge = 0.08f;     // a slope of so much brightness a texel counts as half an outline: weaker ones, a surface's grain, are moved less
constexpr float kPull = 1.3f;      // how strongly the picture is drawn in to its outlines
constexpr float kFarthest = 0.6f;  // and at most so far, in the game's texels

uint16_t to_565(const std::array<float, 3>& c) {
    const auto level = [](float v, float most) { return uint32_t(std::clamp(v / 255 * most + 0.5f, 0.0f, most)); };
    return uint16_t(level(c[0], 31) << 11 | level(c[1], 63) << 5 | level(c[2], 31));
}
std::array<float, 3> from_565(uint32_t c) {
    const uint32_t r = c >> 11, g = c >> 5 & 63, b = c & 31;
    return {float(r << 3 | r >> 2), float(g << 2 | g >> 4), float(b << 3 | b >> 2)};
}

using Block = std::array<std::array<float, 4>, 16>;

// Each texel's nearest of the four colours on the line between two, and how far off they are in all.
float choose(const Block& t, uint16_t c0, uint16_t c1, uint32_t& bits) {
    const auto a = from_565(c0), b = from_565(c1);
    const float dr = b[0] - a[0], dg = b[1] - a[1], db = b[2] - a[2], length = dr * dr + dg * dg + db * db;
    const float third = length > 0 ? 3 / length : 0;
    float off = 0;
    bits = 0;
    for (size_t i = 0; i < 16; ++i) {
        const float along = ((t[i][0] - a[0]) * dr + (t[i][1] - a[1]) * dg + (t[i][2] - a[2]) * db) * third;
        const auto step = size_t(int32_t(std::clamp(along + 0.5f, 0.0f, 3.0f)));
        constexpr uint32_t kCode[4] = {0, 2, 3, 1};
        bits |= kCode[step] << (2 * i);
        const float f = float(step) / 3, r = a[0] + dr * f - t[i][0], g = a[1] + dg * f - t[i][1], u = a[2] + db * f - t[i][2];
        off += r * r + g * g + u * u;
    }
    return off;
}

void colour_block(const Block& t, uint8_t* out) {
    // The line along which the colours differ most, by the box round them,
    // red and blue each rising or falling with green.
    std::array<float, 3> least{255, 255, 255}, most{}, mean{};
    for (const auto& c : t)
        for (size_t i = 0; i < 3; ++i) least[i] = std::min(least[i], c[i]), most[i] = std::max(most[i], c[i]), mean[i] += c[i] / 16;
    const size_t widest = size_t(std::max_element(most.begin(), most.end(), [&](const float& a, const float& b) {
                                     return a - least[size_t(&a - most.data())] < b - least[size_t(&b - most.data())];
                                 }) - most.begin());
    std::array<float, 3> a{}, b{};
    for (size_t i = 0; i < 3; ++i) {
        float with = 0;
        for (const auto& c : t) with += (c[i] - mean[i]) * (c[widest] - mean[widest]);
        const float in = (most[i] - least[i]) / 16;
        a[i] = with < 0 ? least[i] + in : most[i] - in, b[i] = with < 0 ? most[i] - in : least[i] + in;
    }
    uint16_t c0 = to_565(a), c1 = to_565(b);
    uint32_t bits = 0;
    float off = choose(t, c0, c1, bits);
    // Once more with the ends that fit these choices best (least squares).
    float aa = 0, ab = 0, bb = 0;
    std::array<float, 3> at{}, bt{};
    for (size_t i = 0; i < 16; ++i) {
        constexpr float kFirst[4] = {1, 0, 2.0f / 3, 1.0f / 3};
        const float f = kFirst[bits >> (2 * i) & 3], g = 1 - f;
        aa += f * f, ab += f * g, bb += g * g;
        for (size_t k = 0; k < 3; ++k) at[k] += f * t[i][k], bt[k] += g * t[i][k];
    }
    if (const float whole = aa * bb - ab * ab; whole > 0.01f) {
        for (size_t k = 0; k < 3; ++k) a[k] = (at[k] * bb - bt[k] * ab) / whole, b[k] = (bt[k] * aa - at[k] * ab) / whole;
        const uint16_t d0 = to_565(a), d1 = to_565(b);
        uint32_t other = 0;
        if (choose(t, d0, d1, other) < off) c0 = d0, c1 = d1, bits = other;
    }
    // (The first the larger: the other way round BC1 has three colours and a hole.)
    if (c0 < c1) std::swap(c0, c1), bits ^= 0x55555555u;
    if (c0 == c1) bits = 0;
    const std::array<uint8_t, 8> bytes{uint8_t(c0), uint8_t(c0 >> 8), uint8_t(c1), uint8_t(c1 >> 8), uint8_t(bits), uint8_t(bits >> 8), uint8_t(bits >> 16), uint8_t(bits >> 24)};
    std::memcpy(out, bytes.data(), 8);
}

void alpha_block(const Block& t, uint8_t* out) {
    float least = 255, most = 0;
    for (const auto& c : t) least = std::min(least, c[3]), most = std::max(most, c[3]);
    const auto a0 = uint32_t(most + 0.5f), a1 = uint32_t(least + 0.5f);
    uint64_t bits = 0;
    if (a0 > a1)
        for (size_t i = 0; i < 16; ++i) {
            const auto step = uint32_t(std::clamp((float(a0) - t[i][3]) / float(a0 - a1) * 7 + 0.5f, 0.0f, 7.0f));
            bits |= uint64_t(step == 0 ? 0 : step == 7 ? 1 : step + 1) << (3 * i);
        }
    out[0] = uint8_t(a0), out[1] = uint8_t(a1);
    for (size_t i = 0; i < 6; ++i) out[2 + i] = uint8_t(bits >> (8 * i));
}

}  // namespace

void bring_out(std::vector<uint32_t>& px, uint32_t width, uint32_t height, float detail, bool wrap_x, bool wrap_y) {
    const size_t w = width, h = height;
    if (!(detail > 0) || !w || !h || px.size() < w * h) return;
    constexpr float kFine = 2, kBroad = 0.8f, kMost = 0.12f, kDark = 0.08f;
    Plane light(w * h);
    for (size_t i = 0; i < w * h; ++i) light[i] = (float(px[i] & 255) * 0.299f + float(px[i] >> 8 & 255) * 0.587f + float(px[i] >> 16 & 255) * 0.114f) / 255;
    // Two sizes of it: next to each texel, and some three texels round it.
    const Plane near = blur<1>(light, w, h, 0.5f, 0.25f, 0, wrap_x, wrap_y);
    Plane far = near;
    for (int k = 0; k < 8; ++k) far = blur<1>(far, w, h, 6.0f / 16, 4.0f / 16, 1.0f / 16, wrap_x, wrap_y);
    for (size_t i = 0; i < w * h; ++i) {
        const float more = detail * ((light[i] - near[i]) * kFine + (near[i] - far[i]) * kBroad);
        const float gain = 1 + kMost * std::tanh(more / kMost) / std::max(light[i], kDark);
        uint32_t texel = px[i] & 0xFF000000u;
        for (uint32_t k = 0; k < 24; k += 8) texel |= uint32_t(int32_t(std::clamp(float(px[i] >> k & 255) * gain + 0.5f, 0.0f, 255.0f))) << k;
        px[i] = texel;
    }
}

uint32_t sharp_scale(uint32_t width, uint32_t height) {
    const uint32_t longest = std::max(width, height), shortest = std::min(width, height);
    return shortest < 16 || longest > 512 ? 1 : longest > 256 ? 2 : 4;
}

std::vector<uint32_t> enlarge_sharply(const std::vector<uint32_t>& px, uint32_t width, uint32_t height, uint32_t scale, bool wrap_x, bool wrap_y) {
    const size_t w = width, h = height, s = scale;
    if (!w || !h || px.size() < w * h || (s != 2 && s != 4)) return px;
    Plane colours(w * h * 4), light(w * h);
    for (size_t i = 0; i < w * h; ++i) {
        for (size_t k = 0; k < 4; ++k) colours[i * 4 + k] = float(px[i] >> (8 * k) & 255);
        // (What shows through has outlines too.)
        light[i] = (colours[i * 4] * 0.299f + colours[i * 4 + 1] * 0.587f + colours[i * 4 + 2] * 0.114f + colours[i * 4 + 3]) / 255;
    }
    const Plane large = enlarge<4>(clearer(colours, w, h, wrap_x, wrap_y), w, h, s, kEven, wrap_x, wrap_y);

    // Where the outlines are, at twice the size whatever the scale: 0 on a
    // plain surface, towards 1 on one. Away from there is down that slope.
    const size_t gw = w * 2, gh = h * 2;
    Plane right, down;
    Plane edge = blur<1>(enlarge<1>(light, w, h, 2, kSmooth, wrap_x, wrap_y), gw, gh, 0.5f, 0.25f, 0, wrap_x, wrap_y);
    slopes(edge, gw, gh, wrap_x, wrap_y, right, down);
    for (size_t i = 0; i < edge.size(); ++i) {
        const float slope = std::sqrt(right[i] * right[i] + down[i] * down[i]);
        edge[i] = slope / (slope + kEdge);
    }
    edge = blur<1>(edge, gw, gh, 6.0f / 16, 4.0f / 16, 1.0f / 16, wrap_x, wrap_y);
    slopes(edge, gw, gh, wrap_x, wrap_y, right, down);
    for (Plane* p : {&right, &down})
        for (float& v : *p) v = std::clamp(-v * kPull, -kFarthest, kFarthest) * float(s);
    if (s == 4) right = enlarge<1>(right, gw, gh, 2, kSmooth, wrap_x, wrap_y), down = enlarge<1>(down, gw, gh, 2, kSmooth, wrap_x, wrap_y);

    const size_t lw = w * s, lh = h * s;
    std::vector<uint32_t> out(lw * lh);
    for (size_t y = 0; y < lh; ++y)
        for (size_t x = 0; x < lw; ++x) {
            const float ax = float(x) + right[y * lw + x], ay = float(y) + down[y * lw + x];
            // (Never more than 3 texels off: cut down like this, below 0 too.)
            const int32_t left = int32_t(ax + 8) - 8, top = int32_t(ay + 8) - 8;
            const float fx = ax - float(left), fy = ay - float(top);
            const ptrdiff_t ix = left, iy = top;
            size_t x0 = size_t(ix), x1 = x0 + 1, y0 = size_t(iy), y1 = y0 + 1;
            if (ix < 0 || x1 >= lw) x0 = beside(ix, lw, wrap_x), x1 = beside(ix + 1, lw, wrap_x);
            if (iy < 0 || y1 >= lh) y0 = beside(iy, lh, wrap_y), y1 = beside(iy + 1, lh, wrap_y);
            const float *a = &large[(y0 * lw + x0) * 4], *b = &large[(y0 * lw + x1) * 4], *c = &large[(y1 * lw + x0) * 4], *d = &large[(y1 * lw + x1) * 4];
            const float wa = (1 - fx) * (1 - fy), wb = fx * (1 - fy), wc = (1 - fx) * fy, wd = fx * fy;
            uint32_t texel = 0;
            for (size_t k = 0; k < 4; ++k)
                texel |= uint32_t(int32_t(a[k] * wa + b[k] * wb + c[k] * wc + d[k] * wd + 0.5f)) << (8 * k);  // (between those four, 0 to 255)
            out[y * lw + x] = texel;
        }
    return out;
}

void make_blocks(const uint32_t* px, uint32_t width, uint32_t height, bool alpha, std::vector<uint8_t>& out) {
    const size_t across = (size_t(width) + 3) / 4, down = (size_t(height) + 3) / 4, each = alpha ? 16 : 8;
    size_t at = out.size();
    out.resize(at + across * down * each);
    for (size_t by = 0; by < down; ++by)
        for (size_t bx = 0; bx < across; ++bx, at += each) {
            Block t{};
            for (size_t i = 0; i < 16; ++i) {
                const uint32_t c = px[std::min<size_t>(by * 4 + i / 4, height - 1) * width + std::min<size_t>(bx * 4 + i % 4, width - 1)];
                for (size_t k = 0; k < 4; ++k) t[i][k] = float(c >> (8 * k) & 255);
            }
            if (alpha) alpha_block(t, &out[at]);
            colour_block(t, &out[at + each - 8]);
        }
}

bool sharper_texture(const gfx::TextureShape& shape, const uint8_t* texels, bool wrap_x, bool wrap_y, float detail, PackImage& out) {
    const uint32_t scale = sharp_scale(shape.width, shape.height);
    if (scale == 1 || shape.palettized || shape.cube || shape.linear || shape.depth != 1 || shape.levels < 2) return false;
    const gfx::TextureData own = gfx::decode_texture(shape, texels);
    if (!own.has_complete_data() || own.blocks != gfx::Blocks::None) return false;
    const auto detail_at = [&](uint32_t l) { return l < 3 ? detail / float(1u << l) : 0.0f; };
    const auto level = [&](uint32_t l) {
        std::vector<uint32_t> px(size_t(own.level_width(l)) * own.level_height(l));
        std::memcpy(px.data(), own.rgba.data() + own.level_offset(0, l), px.size() * 4);
        bring_out(px, own.level_width(l), own.level_height(l), detail_at(l), wrap_x, wrap_y);
        return px;
    };
    const std::vector<uint32_t> first = level(0);
    const bool alpha = std::ranges::any_of(first, [](uint32_t p) { return p >> 24 != 255; });
    const uint32_t more = scale == 4 ? 2 : 1, wide = own.width * scale, high = own.height * scale;
    std::vector<uint32_t> px = enlarge_sharply(first, own.width, own.height, scale, wrap_x, wrap_y);
    if (!mip_chain(px, wide, high, more)) return false;
    out = PackImage{};
    out.width = wide, out.height = high, out.levels = own.levels + more;
    out.blocks = alpha ? gfx::Blocks::Bc3 : gfx::Blocks::Bc1;
    size_t from = 0;
    for (uint32_t l = 0; l < more; ++l) {
        make_blocks(px.data() + from, wide >> l, high >> l, alpha, out.block_data);
        from += size_t(wide >> l) * (high >> l);
    }
    // The game's levels: those that stay keep their blocks, where they are of the same kind.
    const gfx::TextureData kept = shape.compressed ? gfx::texture_blocks(shape, texels) : gfx::TextureData{};
    for (uint32_t l = 0; l < own.levels; ++l)
        if (kept.blocks == out.blocks && !(detail_at(l) > 0)) {
            const auto at = kept.rgba.begin() + ptrdiff_t(kept.level_offset(0, l));
            out.block_data.insert(out.block_data.end(), at, at + ptrdiff_t(kept.level_bytes(l)));
        } else make_blocks(level(l).data(), own.level_width(l), own.level_height(l), alpha, out.block_data);
    return true;
}

}  // namespace qilin::host
