// Corner HUD placement in guest framebuffer pixels; independent of the GPU.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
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
    const float centre_x = (group[0] + group[1]) * 0.5f;
    const bool left = centre_x < width / 3, right = centre_x > width * 2 / 3;
    if (!left && !right) return false;
    const auto same_side = [&](const Rect& r) {
        const float x = (r[0] + r[1]) * 0.5f;
        return left ? x < width / 3 : x > width * 2 / 3;
    };
    const float gap_y = 0.1f * height;
    for (bool grew = true; grew;) {
        grew = false;
        for (const Rect& r : layout) {
            if (!usable(r, width, height) || !same_side(r) || r[2] > group[3] + gap_y || r[3] < group[2] - gap_y) continue;
            const Rect joined = {std::min(group[0], r[0]), std::max(group[1], r[1]), std::min(group[2], r[2]), std::max(group[3], r[3])};
            if (joined != group) group = joined, grew = true;
        }
    }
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
