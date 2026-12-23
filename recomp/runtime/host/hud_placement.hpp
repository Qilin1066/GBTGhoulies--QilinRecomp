// Corner HUD placement in guest framebuffer pixels; independent of the GPU.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <initializer_list>
#include <span>

namespace qilin::host::hud {

using Rect = std::array<float, 4>;  // left, right, top, bottom
struct Offset { float x = 0, y = 0; };
struct Vertex { float x, y, u, v; };

// Clip a sprite quad to its texture's visible alpha rectangle. Transparent
// tile padding must not become an anchor for the assembled HUD group.
inline Rect alpha_extent(const std::array<Vertex, 4>& quad, const Rect& alpha) {
    std::array<Vertex, 12> polygon{}, next{};
    std::copy(quad.begin(), quad.end(), polygon.begin());
    std::size_t count = 4;
    for (unsigned edge = 0; edge < 4 && count; ++edge) {
        const bool u = edge < 2, lower = (edge % 2) == 0;
        const float bound = alpha[edge];
        const auto distance = [&](const Vertex& p) { return ((u ? p.u : p.v) - bound) * (lower ? 1.0f : -1.0f); };
        std::size_t used = 0;
        for (std::size_t i = 0; i < count; ++i) {
            const Vertex a = polygon[i], b = polygon[(i + 1) % count];
            const float da = distance(a), db = distance(b);
            if (used + 2 > next.size()) return {};  // malformed/non-convex input
            if (da >= 0) next[used++] = a;
            if ((da < 0) != (db < 0)) {
                const float t = da / (da - db);
                next[used++] = {a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t,
                                a.u + (b.u - a.u) * t, a.v + (b.v - a.v) * t};
            }
        }
        polygon = next;
        count = used;
    }
    if (!count) return {};
    Rect bounds = {INFINITY, -INFINITY, INFINITY, -INFINITY};
    for (std::size_t i = 0; i < count; ++i) {
        bounds[0] = std::min(bounds[0], polygon[i].x), bounds[1] = std::max(bounds[1], polygon[i].x);
        bounds[2] = std::min(bounds[2], polygon[i].y), bounds[3] = std::max(bounds[3], polygon[i].y);
    }
    return bounds;
}

// A flat picture over the whole frame (a fade, a screen transition, a page's
// background) can stop part of a game pixel short of its viewport's edge: at
// the game's 640x480 no pixel's centre is in that part, at a higher render
// resolution several of the picture's rows and columns are. An edge that
// ends less than a pixel inside [from, to) goes out to it: x becomes
// x * scale + offset. Nothing for a piece too small to be such a picture.
struct Cover {
    float scale = 1, offset = 0;
};
inline bool spans(float lo, float hi, float from, float to) { return lo < from + 1 && hi > to - 1; }
inline Cover cover_edges(float lo, float hi, float from, float to) {
    if (!(hi - lo >= 16)) return {};
    const float left = lo > from && lo < from + 1 ? from : lo, right = hi < to && hi > to - 1 ? to : hi;
    if (left == lo && right == hi) return {};
    const float scale = (right - left) / (hi - lo);
    return {scale, left - lo * scale};
}

// The rounded panels under messages and the button scenes: their top and
// bottom are lines across, one a row of the game's pixels, over and under a
// quad. A line's middle is on its row's middle, a quad's edge on a row's too
// (their coordinates end in .5), which is the same at the game's own size;
// larger, half a row stayed bare between the two, and a GPU without wide
// lines drew one row in several. There each line is drawn as the quad of its row.
// lines_across: whether vertices (four floats each) are such lines, a list.
inline bool lines_across(const float* at, std::size_t count) {
    if (count < 2 || count % 2) return false;
    for (std::size_t i = 0; i < count; i += 2)
        if (at[i * 4 + 1] != at[i * 4 + 5] || at[i * 4 + 2] != at[i * 4 + 6] || at[i * 4 + 3] != 1 || at[i * 4 + 7] != 1) return false;
    return true;
}
// An attribute of those lines' vertices as their quads' (twice as many):
// `down`, for the positions, a row's height.
inline void rows_of_lines(const float* from, std::size_t count, float down, float* to) {
    for (std::size_t i = 0; i < count; i += 2, to += 16) {
        std::copy_n(from + i * 4, 8, to);            // the line, from left to right
        std::copy_n(from + i * 4 + 4, 4, to + 8);    // and a row down, back
        std::copy_n(from + i * 4, 4, to + 12);
        to[9] += down, to[13] += down;
    }
}

// Those lines where they are a rounded panel's (0x61360): from the quad
// outwards by turns one row on its one side and one on the other, their ends
// on a circle whose radius is as many rows as there are on a side. As whole
// rows its corners went in steps of a pixel of the game's, so there each row
// is drawn in kRoundSteps slices whose ends follow the circle.
inline constexpr std::size_t kRoundSteps = 4;
inline float round_end(float out, float radius) {
    out = std::clamp(out, 0.0f, radius);
    return radius - std::sqrt(radius * radius - out * out);
}
inline bool rounded_ends(const float* at, std::size_t count) {
    if (count < 12 || count % 4 || at[4] == at[0]) return false;
    const std::size_t rows = count / 4;
    const float radius = float(rows), in = at[4] > at[0] ? 1.0f : -1.0f;  // from the first end to the second
    const float way = at[17] > at[1] ? 1.0f : -1.0f;                      // the first side: down or up
    for (std::size_t i = 0; i < rows; ++i) {
        const float end = round_end(float(i), radius) * in;
        for (std::size_t side = 0; side < 2; ++side) {
            const float* line = at + i * 16 + side * 8;
            const float* first = at + side * 8;
            if (std::fabs(line[0] - at[0] - end) > 0.02f || std::fabs(line[4] - at[4] + end) > 0.02f ||
                std::fabs(line[1] - first[1] - (side ? -way : way) * float(i)) > 0.02f) return false;
        }
    }
    return true;
}
// An attribute of those lines' vertices as their slices' (2 * kRoundSteps
// times as many); the positions a row high, down from the line.
inline void round_rows(const float* from, std::size_t count, bool positions, float* to) {
    const std::size_t rows = count / 4;
    const float radius = float(rows), in = positions && from[4] < from[0] ? -1.0f : 1.0f;
    for (std::size_t i = 0; i < rows * 2; ++i) {
        const float* const line = from + i * 8;
        const float* const first = from + i % 2 * 8;
        const bool first_goes_down = positions && from[17] > from[1];
        const float out = first_goes_down == (i % 2 == 0) ? 1.0f : -1.0f;  // this side's way from the quad
        for (std::size_t step = 0; step < kRoundSteps; ++step, to += 16) {
            std::copy_n(line, 8, to);  // the slice's upper edge, then its lower one, back
            std::copy_n(line + 4, 4, to + 8);
            std::copy_n(line, 4, to + 12);
            if (!positions) continue;
            for (std::size_t edge = 0; edge < 2; ++edge) {
                const float down = float(step + edge) / float(kRoundSteps);
                const float end = round_end((line[1] + down - first[1] - 0.5f) * out, radius) * in;
                float* const left = to + (edge ? 12 : 0);
                float* const right = to + (edge ? 8 : 4);
                left[0] = from[0] + end, right[0] = from[4] - end, left[1] = right[1] = line[1] + down;
            }
        }
    }
}

// The frame's corners (left, right; the lower two after the upper) as far as
// flat pieces reach in each: a piece whose middle is in the outer third
// across and in the upper or lower two fifths down makes its corner's
// rectangle larger. 0-1 of the frame; no width: nothing there.
inline void add_to_corner(const Rect& piece, std::array<Rect, 4>* corners) {
    if (!std::ranges::all_of(piece, [](float v) { return std::isfinite(v); })) return;
    const float x = (piece[0] + piece[1]) * 0.5f, y = (piece[2] + piece[3]) * 0.5f;
    if ((x > 1.0f / 3 && x < 2.0f / 3) || (y > 0.4f && y < 0.6f)) return;
    Rect& r = (*corners)[(x > 0.5f ? 1u : 0u) + (y > 0.5f ? 2u : 0u)];
    r = r[1] > r[0] ? Rect{std::min(r[0], piece[0]), std::max(r[1], piece[1]), std::min(r[2], piece[2]), std::max(r[3], piece[3])} : piece;
}

// The part of a window, 0-1 of each side, that a picture of this aspect has
// when its shape is kept, in the middle; `lines` not 0: at whole multiples of
// that many lines (as the renderer's fit).
struct Share {
    float x = 1, y = 1;
};
inline Share picture_share(float width, float height, float aspect, float lines = 0) {
    if (!(width > 0 && height > 0 && aspect > 0)) return {};
    float w = std::min(width, height * aspect), h = std::min(height, width / aspect);
    if (lines > 0 && h >= lines) h = lines * std::floor(h / lines), w = std::min(width, h * aspect);
    return {w / width, h / height};
}

inline bool gui_projection(float cotangent, float aspect, bool depth_test, bool alpha_blend) {
    // Scrooby's native 90-degree 4:3 overlay, including in native 16:9 mode.
    return !depth_test && alpha_blend && std::fabs(cotangent - 1) < 1e-3f && std::fabs(aspect - 4.0f / 3.0f) < 1e-3f;
}

// A piece the layout can anchor on: finite, and not a backdrop across most
// of the frame.
inline bool usable(const Rect& r, float width, float height) {
    return std::ranges::all_of(r, [](float v) { return std::isfinite(v); }) &&
           r[1] > r[0] && r[3] > r[2] && r[1] - r[0] < 0.8f * width && r[3] - r[2] < 0.8f * height;
}

// Nearby pieces form one rigid group: `group` grown by every piece of the
// layout within 2% of the frame of it, until none is.
inline Rect grown(Rect group, std::span<const Rect> layout, float width, float height) {
    const float gap_x = 0.02f * width, gap_y = 0.02f * height;
    for (bool grew = true; grew;) {
        grew = false;
        for (const Rect& r : layout) {
            if (!usable(r, width, height) || r[0] > group[1] + gap_x || r[1] < group[0] - gap_x ||
                r[2] > group[3] + gap_y || r[3] < group[2] - gap_y) continue;
            const Rect joined = {std::min(group[0], r[0]), std::max(group[1], r[1]),
                                 std::min(group[2], r[2]), std::max(group[3], r[3])};
            if (joined != group) group = joined, grew = true;
        }
    }
    return group;
}

// Nearby pieces form one rigid group. Native inset viewports are included in
// the layout so the minimap, its frame, icons and clipping share an anchor.
inline Offset corner_inset(Rect group, std::span<const Rect> layout, float width, float height,
                           float squeeze, unsigned inset_x, unsigned inset_y) {
    if (!(width > 0 && height > 0 && squeeze > 0) || !usable(group, width, height)) return {};
    group = grown(group, layout, width, height);
    const float centre_x = (group[0] + group[1]) * 0.5f, centre_y = (group[2] + group[3]) * 0.5f;
    const bool left = centre_x < width / 3, right = centre_x > width * 2 / 3;
    const bool top = centre_y < height / 3, bottom = centre_y > height * 2 / 3;
    if ((!left && !right) || (!top && !bottom)) return {};  // central messages stay centred
    const float margin_x = std::max(2.0f, width * float(std::min(inset_x, 25u)) / 100);
    const float margin_y = std::max(2.0f, height * float(std::min(inset_y, 25u)) / 100);
    const auto screen_x = [&](float x) { return width * 0.5f + (x - width * 0.5f) * squeeze; };
    return {left ? margin_x - screen_x(group[0]) : width - margin_x - screen_x(group[1]),
            top ? margin_y - group[2] : height - margin_y - group[3]};
}

// The line a piece is on, from its left end to its right (the piece grown
// across by those of the lists that share most of its height and sit within
// 3% of the frame's width of it): the game draws a line of text in pieces.
inline Rect line_of(const Rect& piece, std::initializer_list<std::span<const Rect>> lists, float width) {
    float lo = piece[0], hi = piece[1];
    const float gap = 0.03f * width, h = piece[3] - piece[2];
    for (bool grew = true; grew;) {
        grew = false;
        for (const std::span<const Rect> list : lists)
            for (const Rect& r : list) {
                const float shared = std::min(r[3], piece[3]) - std::max(r[2], piece[2]);
                if (shared <= 0.5f * std::min(h, r[3] - r[2]) || r[0] > hi + gap || r[1] < lo - gap) continue;
                if (r[0] < lo || r[1] > hi) lo = std::min(lo, r[0]), hi = std::max(hi, r[1]), grew = true;
            }
    }
    return {lo, hi, piece[2], piece[3]};
}

// Whether a piece is one of the list's, which may have grown or shrunk a
// little since (a clock's digit as it changes).
inline bool one_of(const Rect& piece, std::span<const Rect> list, float width) {
    const float slack = 0.0125f * width;
    return std::ranges::any_of(list, [&](const Rect& r) {
        const float w = piece[1] - piece[0], was = r[1] - r[0];
        return std::fabs(piece[0] + piece[1] - r[0] - r[1]) <= 2 * slack && std::fabs(piece[2] + piece[3] - r[2] - r[3]) <= 2 * slack &&
               w <= 1.6f * was && was <= 1.6f * w;
    });
}

// The side of the frame a piece belongs to: -1 the left, 1 the right, 0 the
// middle. The third its middle is in; and a long line that begins at a side
// and ends well short of the other is that side's too: "Volver a empezar el
// desafio", beside its button in the lower left, reaches past the first third,
// and went to the middle while the shorter line over it stayed.
inline int side_of(float lo, float hi, float width) {
    const float centre = (lo + hi) * 0.5f;
    if (centre < width / 3 || (lo < 0.1f * width && hi < 0.75f * width)) return -1;
    return centre > width * 2 / 3 || (hi > 0.9f * width && lo > 0.25f * width) ? 1 : 0;
}

// The HUD setting's "custom" placement for a game whose 2D is squeezed back
// to its shape about the screen's edges (the HUD at the edges, d3d.cpp): a
// piece in the left or right third of the frame moves with its corner (every
// piece on the same side within 10% of the frame's height of it, as a timer
// and the score under it, or a column of button prompts), squeezed by
// `squeeze` about its own side of the screen (`about`: 0 or `width`) and
// moved so that the corner sits `inset_x` and `inset_y` percent of the frame
// (0-25) from its edges (0: against them). `offset` is in the frame's pixels
// after the squeeze. At `size` times the game's size (its width comes in with
// `squeeze`), the frame's top is what it grows from, which `offset` makes up
// for. Nothing for a piece in the middle third across, or a
// corner whose middle is in the middle third down: messages, and pieces
// halfway down a side, keep their place.
struct Placement {
    float about = 0;
    Offset offset;
};
inline bool corner_placement(Rect group, std::span<const Rect> layout, float width, float height, float squeeze,
                             unsigned inset_x, unsigned inset_y, Placement* out, float size = 1) {
    if (!(width > 0 && height > 0 && squeeze > 0 && size > 0) || !usable(group, width, height)) return false;
    const int side_x = side_of(group[0], group[1], width);
    if (side_x == 0) return false;
    const bool left = side_x < 0;
    const auto same_side = [&](const Rect& r) { return side_of(r[0], r[1], width) == side_x; };
    const float gap_y = 0.1f * height;
    for (bool grew = true; grew;) {
        grew = false;
        for (const Rect& r : layout) {
            if (!usable(r, width, height) || !same_side(r) || r[2] > group[3] + gap_y || r[3] < group[2] - gap_y) continue;
            const Rect joined = {std::min(group[0], r[0]), std::max(group[1], r[1]), std::min(group[2], r[2]), std::max(group[3], r[3])};
            if (joined != group) group = joined, grew = true;
        }
    }
    // The game's HUD slides in and out over the screen's edges: a piece half out
    // of the frame is no edge to keep an inset from, or it is at its inset at
    // once and pushes the others in its corner toward the middle.
    group = {std::clamp(group[0], 0.0f, width), std::clamp(group[1], 0.0f, width),
             std::clamp(group[2], 0.0f, height), std::clamp(group[3], 0.0f, height)};
    const float centre_y = (group[2] + group[3]) * 0.5f;
    const bool top = centre_y < height / 3, bottom = centre_y > height * 2 / 3;
    if (!top && !bottom) return false;
    const float margin_x = std::max(2.0f, width * float(std::min(inset_x, 25u)) / 100);
    const float margin_y = std::max(2.0f, height * float(std::min(inset_y, 25u)) / 100);
    out->about = left ? 0.0f : width;
    const float side = out->about + ((left ? group[0] : group[1]) - out->about) * squeeze;  // on screen
    out->offset = {left ? margin_x - side : width - margin_x - side, top ? margin_y - group[2] * size : height - margin_y - group[3] * size};
    return true;
}

}  // namespace qilin::host::hud
