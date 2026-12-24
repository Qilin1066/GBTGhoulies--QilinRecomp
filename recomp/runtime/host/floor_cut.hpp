// The triangles of a floor drawn again for a picture projected onto it (a
// character's shadow, a pool of light: is_floor_projection in d3d.cpp) that
// the picture can touch. The game draws whole cells of the floor for each,
// several rooms' worth of triangles where the picture covers a few: the rest
// fetch, shade and blend pixels that stay as they are.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

#include "four_floats.hpp"

namespace qilin::host::floor_cut {

inline constexpr uint32_t kPart = 8;  // triangles to a box: two fours of them

// A list's triangles as the test below reads them, four side by side, and
// the boxes round each kPart of them: their middles and half their sizes,
// four boxes' of each side by side. Kept with the vertices, whose own memory
// has the rest of each vertex between the positions.
struct Floor {
    struct FourTriangles {
        float at[3][3][4];  // [corner][axis]
    };
    struct FourBoxes {
        float middle[3][4], half[3][4];
    };
    std::vector<FourTriangles> triangles;
    std::vector<FourBoxes> boxes;
    uint32_t count = 0;     // of triangles; the last of `triangles` repeats the last one
    float most[3] = {};     // the furthest any position is from 0 along each axis
};

// `positions`: three floats to a vertex, `stride` bytes apart (no alignment assumed).
inline void take_floor(const uint8_t* positions, uint32_t stride, uint32_t vertices, Floor& out) {
    out.count = vertices / 3;
    const uint32_t parts = (out.count + kPart - 1) / kPart;
    out.triangles.assign(size_t(parts) * (kPart / 4), {});
    out.boxes.assign((parts + 3) / 4, {});
    std::fill_n(out.most, 3, 0.0f);
    for (uint32_t part = 0; part < parts; ++part) {
        float lo[3] = {INFINITY, INFINITY, INFINITY}, hi[3] = {-INFINITY, -INFINITY, -INFINITY};
        for (uint32_t n = part * kPart; n < (part + 1) * kPart; ++n)
            for (size_t corner = 0; corner < 3; ++corner) {
                float p[3];
                std::memcpy(p, positions + (size_t(std::min(n, out.count - 1)) * 3 + corner) * stride, sizeof p);
                for (size_t k = 0; k < 3; ++k) out.triangles[n / 4].at[corner][k][n % 4] = p[k], lo[k] = std::min(lo[k], p[k]), hi[k] = std::max(hi[k], p[k]);
            }
        for (size_t k = 0; k < 3; ++k) {
            out.boxes[part / 4].middle[k][part % 4] = (lo[k] + hi[k]) * 0.5f;
            out.boxes[part / 4].half[k][part % 4] = (hi[k] - lo[k]) * 0.5f;
            out.most[k] = std::max({out.most[k], std::fabs(lo[k]), std::fabs(hi[k])});
        }
    }
}

// Writes the indices of the triangles the picture can touch, in their order.
// `matrix`: its projection's rows, 16 floats, a position's s, t, (r,) q being
// the products with them. The picture is where s/q and t/q are both within
// `reach` of 0 to 1. Left out is a triangle that lies past one and the same
// edge whole, and whole before the light or behind it: what is inside a
// triangle lies between its corners. One that rounding could have on either
// side stays.
inline void touched(const Floor& floor, const float* matrix, float reach, std::vector<uint16_t>& out) {
    out.clear();
    // The four edges as planes, above 0 inside (before the light): s + reach q,
    // (1 + reach) q - s, and the same of t; and q, whose sign says before or behind.
    float plane[5][4];
    for (size_t k = 0; k < 4; ++k) {
        const float s = matrix[k], t = matrix[4 + k], q = matrix[12 + k];
        plane[0][k] = s + reach * q, plane[1][k] = (1 + reach) * q - s;
        plane[2][k] = t + reach * q, plane[3][k] = (1 + reach) * q - t;
        plane[4][k] = q;
    }
    // Some eighty times what the sums here, and the GPU's, can be out by (by
    // the largest terms of s, t and q, before any of them cancelled).
    float size = 0;
    for (const size_t row : {size_t(0), size_t(4), size_t(12)}) {
        float sum = std::fabs(matrix[row + 3]);
        for (size_t k = 0; k < 3; ++k) sum += std::fabs(matrix[row + k]) * floor.most[k];
        size = std::max(size, sum);
    }
    const float slack = 1e-5f * (2 + reach) * size;
    const Four margin = four(slack), below = four(-slack);
    Four across[5][4], wide[5][3];
    for (size_t e = 0; e < 5; ++e) {
        for (size_t k = 0; k < 4; ++k) across[e][k] = four(plane[e][k]);
        for (size_t k = 0; k < 3; ++k) wide[e][k] = four(std::fabs(plane[e][k]));
    }
    for (uint32_t first = 0; first < floor.count; first += 4 * kPart) {
        const Floor::FourBoxes& b = floor.boxes[first / (4 * kPart)];
        const Four mx = load_four(b.middle[0]), my = load_four(b.middle[1]), mz = load_four(b.middle[2]);
        const Four hx = load_four(b.half[0]), hy = load_four(b.half[1]), hz = load_four(b.half[2]);
        uint32_t past = 0, past_behind = 0, before = 0, behind = 0;  // (a bit for each box)
        for (size_t e = 0; e < 5; ++e) {
            const Four at = mx * across[e][0] + my * across[e][1] + mz * across[e][2] + across[e][3];
            const Four most = hx * wide[e][0] + hy * wide[e][1] + hz * wide[e][2];
            const uint32_t under = bits(below > at + most), over = bits(at - most > margin);
            if (e < 4) past |= under, past_behind |= over;
            else before = over, behind = under;
        }
        const uint32_t gone = (before & past) | (behind & past_behind);
        for (uint32_t n = first, end = std::min(first + 4 * kPart, floor.count); n < end; n += 4) {
            if (gone >> ((n - first) / kPart) & 1) continue;
            const Floor::FourTriangles& t = floor.triangles[n / 4];
            uint32_t under[5], over[5];  // (a bit for each triangle)
            for (size_t e = 0; e < 5; ++e) {
                under[e] = over[e] = 15;
                for (const auto& p : t.at) {
                    const Four at = load_four(p[0]) * across[e][0] + load_four(p[1]) * across[e][1] + load_four(p[2]) * across[e][2] + across[e][3];
                    under[e] &= bits(below > at), over[e] &= bits(at > margin);
                }
            }
            const uint32_t left_out = (over[4] & (under[0] | under[1] | under[2] | under[3])) | (under[4] & (over[0] | over[1] | over[2] | over[3]));
            for (uint32_t k = 0; k < 4 && n + k < end; ++k) {
                if (left_out >> k & 1) continue;
                const auto v = uint16_t(3 * (n + k));
                out.insert(out.end(), {v, uint16_t(v + 1), uint16_t(v + 2)});
            }
        }
    }
}

}  // namespace qilin::host::floor_cut
