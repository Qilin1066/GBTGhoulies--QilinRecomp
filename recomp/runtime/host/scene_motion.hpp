// FSR 3's motion vectors (docs/graphics.md, "FSR 3"), from the vertex
// constants the game's 3D draws place their vertices by.
//
// The game's 3D programs (rigid and skinned alike) take a vertex to the
// eye by the object's own rows first (its model and the camera's view in
// one: rows the game makes again for every object each frame), then to
// clip space by four more shared by the scene, the projection: the first
// four instructions to write oPos, dp4 or dph of the eye position with
// constants in a row (camera_matrix_of in d3d.cpp). The frame's projection
// is the one most of its 3D draws use since the depth was last cleared
// (camera_of_picture; the sky's or a close-up's can differ): it gives the lens (the field of view and the planes), and, with
// the screen added (D3D's viewport, c-38 and c-37, and the depth's scale),
// last frame's times the inverse of this frame's carries a point of this
// frame's screen to last frame's, the reprojection of the depth buffer
// that is the motion where nothing better is known (a zoom; at rest,
// none). Doubles throughout: the product of a matrix and its neighbour's
// inverse loses half a float's digits.
//
// Everything else moves by its own rows, the camera's turns and steps
// included: a draw whose rows differ from last frame's at the same draw
// (position_constants: those its position depends on) is drawn again
// into the motion image with both (renderer.cpp, draw_object_motion).
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <utility>

#include "vsh.hpp"

namespace qilin::host::scene_motion {

using Mat = std::array<double, 16>;  // row major

inline Mat mul(const Mat& a, const Mat& b) {
    Mat r{};
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j)
            for (int k = 0; k < 4; ++k) r[size_t(i * 4 + j)] += a[size_t(i * 4 + k)] * b[size_t(k * 4 + j)];
    return r;
}

// The inverse by cofactors; false for a singular matrix.
inline bool invert(const Mat& m, Mat* out) {
    Mat inv{};
    inv[0] = m[5] * m[10] * m[15] - m[5] * m[11] * m[14] - m[9] * m[6] * m[15] + m[9] * m[7] * m[14] + m[13] * m[6] * m[11] - m[13] * m[7] * m[10];
    inv[4] = -m[4] * m[10] * m[15] + m[4] * m[11] * m[14] + m[8] * m[6] * m[15] - m[8] * m[7] * m[14] - m[12] * m[6] * m[11] + m[12] * m[7] * m[10];
    inv[8] = m[4] * m[9] * m[15] - m[4] * m[11] * m[13] - m[8] * m[5] * m[15] + m[8] * m[7] * m[13] + m[12] * m[5] * m[11] - m[12] * m[7] * m[9];
    inv[12] = -m[4] * m[9] * m[14] + m[4] * m[10] * m[13] + m[8] * m[5] * m[14] - m[8] * m[6] * m[13] - m[12] * m[5] * m[10] + m[12] * m[6] * m[9];
    inv[1] = -m[1] * m[10] * m[15] + m[1] * m[11] * m[14] + m[9] * m[2] * m[15] - m[9] * m[3] * m[14] - m[13] * m[2] * m[11] + m[13] * m[3] * m[10];
    inv[5] = m[0] * m[10] * m[15] - m[0] * m[11] * m[14] - m[8] * m[2] * m[15] + m[8] * m[3] * m[14] + m[12] * m[2] * m[11] - m[12] * m[3] * m[10];
    inv[9] = -m[0] * m[9] * m[15] + m[0] * m[11] * m[13] + m[8] * m[1] * m[15] - m[8] * m[3] * m[13] - m[12] * m[1] * m[11] + m[12] * m[3] * m[9];
    inv[13] = m[0] * m[9] * m[14] - m[0] * m[10] * m[13] - m[8] * m[1] * m[14] + m[8] * m[2] * m[13] + m[12] * m[1] * m[10] - m[12] * m[2] * m[9];
    inv[2] = m[1] * m[6] * m[15] - m[1] * m[7] * m[14] - m[5] * m[2] * m[15] + m[5] * m[3] * m[14] + m[13] * m[2] * m[7] - m[13] * m[3] * m[6];
    inv[6] = -m[0] * m[6] * m[15] + m[0] * m[7] * m[14] + m[4] * m[2] * m[15] - m[4] * m[3] * m[14] - m[12] * m[2] * m[7] + m[12] * m[3] * m[6];
    inv[10] = m[0] * m[5] * m[15] - m[0] * m[7] * m[13] - m[4] * m[1] * m[15] + m[4] * m[3] * m[13] + m[12] * m[1] * m[7] - m[12] * m[3] * m[5];
    inv[14] = -m[0] * m[5] * m[14] + m[0] * m[6] * m[13] + m[4] * m[1] * m[14] - m[4] * m[2] * m[13] - m[12] * m[1] * m[6] + m[12] * m[2] * m[5];
    inv[3] = -m[1] * m[6] * m[11] + m[1] * m[7] * m[10] + m[5] * m[2] * m[11] - m[5] * m[3] * m[10] - m[9] * m[2] * m[7] + m[9] * m[3] * m[6];
    inv[7] = m[0] * m[6] * m[11] - m[0] * m[7] * m[10] - m[4] * m[2] * m[11] + m[4] * m[3] * m[10] + m[8] * m[2] * m[7] - m[8] * m[3] * m[6];
    inv[11] = -m[0] * m[5] * m[11] + m[0] * m[7] * m[9] + m[4] * m[1] * m[11] - m[4] * m[3] * m[9] - m[8] * m[1] * m[7] + m[8] * m[3] * m[5];
    inv[15] = m[0] * m[5] * m[10] - m[0] * m[6] * m[9] - m[4] * m[1] * m[10] + m[4] * m[2] * m[9] + m[8] * m[1] * m[6] - m[8] * m[2] * m[5];
    const double det = m[0] * inv[0] + m[1] * inv[4] + m[2] * inv[8] + m[3] * inv[12];
    if (!std::isfinite(det) || std::abs(det) < 1e-300) return false;
    for (double& x : inv) {
        x /= det;
        if (!std::isfinite(x)) return false;
    }
    *out = inv;
    return true;
}

// The screen matrix: the program's rows (x, y, z, w: a vertex's clip
// position is each row dotted with it), then D3D's viewport, scale s and
// offset o (c-38, c-37) of the position over w, and the depth's scale.
inline Mat screen_matrix(const float rows[16], const float s[3], const float o[3], float depth_scale) {
    Mat m{};
    for (int j = 0; j < 4; ++j) {
        const double w = rows[12 + j];
        m[size_t(j)] = double(rows[j]) * s[0] + w * o[0];
        m[size_t(4 + j)] = double(rows[4 + j]) * s[1] + w * o[1];
        m[size_t(8 + j)] = (double(rows[8 + j]) * s[2] + w * o[2]) * depth_scale;
        m[size_t(12 + j)] = w;
    }
    return m;
}

// Where a reprojection takes a point of the screen, the game's pixels.
inline bool carry(const Mat& r, double x, double y, double z, double* px, double* py) {
    const double w = r[12] * x + r[13] * y + r[14] * z + r[15];
    if (!(w > 1e-9) || !std::isfinite(w)) return false;
    const double projected_x = (r[0] * x + r[1] * y + r[2] * z + r[3]) / w;
    const double projected_y = (r[4] * x + r[5] * y + r[6] * z + r[7]) / w;
    if (!std::isfinite(projected_x) || !std::isfinite(projected_y)) return false;
    *px = projected_x;
    *py = projected_y;
    return true;
}

// The screen matrix as a pinhole's: the screen's pixels a unit covers at
// depth 1, across and down, the pixel the lens looks at, and what gives the
// view's depth (in the scene's units) from the depth buffer's, b / (depth - a).
// False where it isn't a perspective.
inline bool pinhole(const Mat& screen, float* across, float* down, float* middle_x, float* middle_y, float* a, float* b) {
    const double w2 = screen[12] * screen[12] + screen[13] * screen[13] + screen[14] * screen[14], w = std::sqrt(w2);
    if (!(w2 > 0) || !std::isfinite(w2)) return false;
    // Each row as so many times the w row, and what is left: the lens' own.
    const auto split = [&](size_t row, double* along) {
        *along = (screen[row] * screen[12] + screen[row + 1] * screen[13] + screen[row + 2] * screen[14]) / w2;
        double left = 0;
        for (size_t k = 0; k < 3; ++k) left += (screen[row + k] - *along * screen[12 + k]) * (screen[row + k] - *along * screen[12 + k]);
        return std::sqrt(left);
    };
    double mx = 0, my = 0, q = 0;
    const double fx = split(0, &mx) / w, fy = split(4, &my) / w;
    split(8, &q);
    const double under = (screen[11] - q * screen[15]) / w;
    if (!(fx > 0) || !(fy > 0) || !(under < 0) || !std::isfinite(fx * fy * under * mx * my * q)) return false;
    *across = float(fx), *down = float(fy), *middle_x = float(mx), *middle_y = float(my), *a = float(q), *b = float(under);
    return true;
}

struct Camera {
    bool found = false;
    bool cut = false;  // the camera jumped (find_camera)
    Mat reproject{};
    float fov_y = 1.0f, near_plane = 0.1f, far_plane = 1000.0f;
};

// The camera's lens from its clip matrix (D3D's perspective: w is the
// view's depth, z = q · depth - q · near): the field of view from the y
// row's length over the w row's, the planes from how the z row follows the
// w row. The defaults where it isn't one.
inline void lens(const Mat& clip, Camera* cam) {
    const double w2 = clip[12] * clip[12] + clip[13] * clip[13] + clip[14] * clip[14];
    const double y = std::sqrt(clip[4] * clip[4] + clip[5] * clip[5] + clip[6] * clip[6]);
    if (!(w2 > 0) || !(y > 0) || !std::isfinite(w2) || !std::isfinite(y)) return;
    const double cot = y / std::sqrt(w2);
    const double q = (clip[8] * clip[12] + clip[9] * clip[13] + clip[10] * clip[14]) / w2;
    const double near_plane = (q * clip[15] - clip[11]) / q;
    const double far_plane = q * near_plane / (q - 1);
    const double fov_y = 2 * std::atan(1 / cot);
    if (fov_y >= std::numeric_limits<float>::denorm_min()) cam->fov_y = float(fov_y);
    if (q > 1 && near_plane >= std::numeric_limits<float>::denorm_min() &&
        far_plane > near_plane && far_plane <= std::numeric_limits<float>::max()) {
        cam->near_plane = float(near_plane);
        cam->far_plane = float(far_plane);
    }
}

// The camera's motion from last frame's screen matrix to this one's (clip:
// this frame's camera matrix, for its lens): none where this one has no
// inverse, a cut where the screen's middle moved a quarter of its width, or
// where what is around it grew or shrank by half or was turned by 45 degrees: a
// cut straight in on what the camera already looked at, as from a room to a
// face, leaves the middle where it was.
inline Camera find_camera(const Mat& before, const Mat& now, const Mat& clip, double width, double height) {
    Camera cam;
    if (!(width > 0) || !(height > 0) || !std::isfinite(width) || !std::isfinite(height)) return cam;
    Mat inv;
    if (!invert(now, &inv)) return cam;
    cam.reproject = mul(before, inv);
    double cx = 0, cy = 0;
    if (!carry(cam.reproject, 0.5 * width, 0.5 * height, 0.95, &cx, &cy)) {
        cam.cut = true;
        return cam;
    }
    cam.found = true;
    cam.cut = std::hypot(cx - 0.5 * width, cy - 0.5 * height) > 0.25 * width;
    const double side = 0.25 * height;  // the points this far right of and above the middle
    for (const auto& [dx, dy] : {std::pair{side, 0.0}, std::pair{0.0, -side}}) {
        double px = 0, py = 0;
        if (cam.cut) break;
        if (!carry(cam.reproject, 0.5 * width + dx, 0.5 * height + dy, 0.95, &px, &py)) {
            cam.cut = true;
            break;
        }
        const double x = px - cx, y = py - cy, size = std::hypot(x, y) / side;
        cam.cut = size > 1.5 || size < 1 / 1.5 || x * dx + y * dy < 0.7 * std::hypot(x, y) * side;  // (0.7: 45 degrees)
    }
    lens(clip, &cam);
    return cam;
}

// Whether the picture cut to another view: from the eye's place and turn in
// the room (a world to eye matrix, z below 0 in front), last frame's and this
// one's, which the projections above don't have. What lies ahead has jumped a
// quarter of the picture's width, or was behind, or grew or shrank by half, or
// was turned over by 45 degrees (find_camera's measures): at the distance
// something is looked at from (the game's units), or as far as a room's wall,
// for a cut to the same thing from another side leaves it in the middle.
inline bool view_cut(const Mat& before, const Mat& now, double across, double down, double width) {
    Mat inv;
    if (!(across > 0) || !(down > 0) || !(width > 0) || !invert(now, &inv)) return false;
    const Mat m = mul(before, inv);
    for (const double ahead : {50.0, 200.0}) {
        // Over the depth: `across` and `down` make pixels of it.
        const auto seen = [&](double x, double* px, double* py) {
            const double z = m[8] * x - m[10] * ahead + m[11];
            *px = (m[0] * x - m[2] * ahead + m[3]) / -z, *py = (m[4] * x - m[6] * ahead + m[7]) / -z;
            return z < -1;
        };
        constexpr double kSide = 0.25;
        double cx = 0, cy = 0, sx = 0, sy = 0;
        if (!seen(0, &cx, &cy) || !seen(kSide * ahead, &sx, &sy)) return true;
        const double x = sx - cx, y = sy - cy, size = std::hypot(x, y);
        if (std::hypot(cx * across, cy * down) > 0.25 * width || size > 1.5 * kSide || size < kSide / 1.5 || x < 0.7 * size) return true;  // (0.7: 45 degrees)
    }
    return false;
}

// Whether a draw into the back buffer after 3D ones is the HUD's first, and
// the 3D scene over: a flat one (the game draws the HUD depth tested, but
// flat), or one placed on the screen already and not depth tested. Not what a
// ghoul's end is made of, in the middle of the room's draws: a picture that
// tests the depth of the ghoul's own image against the room's (DOT_ZW, mode
// 10) and one cut out by the stencil that leaves, not depth tested. The scene
// ended there, and FSR 3 drew the rest of the room, Cooper with it, at
// another size than the depth it was tested against. Nor one that `darkens`
// what is there by a picture the game drew itself: the Basement's light, put
// over the first part of the room before the rest of it is drawn.
inline bool ends_scene(bool flat, bool on_screen, bool depth_test, bool stencil_test, uint32_t texture_modes, bool darkens = false) {
    constexpr uint32_t kDotZw = 10;
    if (darkens) return false;
    if (stencil_test || (texture_modes >> 10 & 31) == kDotZw || (texture_modes >> 15 & 31) == kDotZw) return false;
    return flat || (on_screen && !depth_test);
}

// Whether a viewport, `across` and `down` its shares of the frame's sides,
// shows a room and not a page, in a frame of this aspect: a room has the
// frame's whole width, or, as a cutscene (2.35:1) in a frame wider than that,
// its whole height; a page has the whole height too, but is 4:3.
inline bool shows_room(float across, float down, float aspect) {
    return across >= 0.9f || (down >= 0.9f && across * aspect > 1.05f * 4 / 3 * down);
}

// The constants (bit n of word n / 64 for c-register n, 0-191) oPos
// depends on: the program read backwards from its position, each operation
// whose result reaches it marking what it reads (a temporary written in
// part still needs what came before). All of them when it reads one by a0.
inline std::array<uint64_t, 4> position_constants(const gfx::vsh::Program& p) {
    namespace vsh = gfx::vsh;
    std::array<uint64_t, 4> used{};
    size_t end = 0;
    while (end < p.code.size() && !p.code[end++].final) {
    }
    uint32_t needed = 1u << 12;  // temporaries (r12 is oPos)
    for (size_t i = end; i-- > 0;) {
        const vsh::Instruction& in = p.code[i];
        const bool to_pos = in.out_mask && !in.out_is_const && in.out_address == vsh::kPos;
        const bool mac = in.mac != vsh::Mac::Nop && in.mac != vsh::Mac::Arl &&
                         ((in.mac_temp_mask && (needed >> in.temp & 1)) || (to_pos && !in.out_from_ilu));
        const bool ilu = in.ilu != vsh::Ilu::Nop && ((in.ilu_temp_mask && (needed >> in.ilu_temp() & 1)) || (to_pos && in.out_from_ilu));
        if (!mac && !ilu) continue;
        auto reads = [&](const vsh::Operand& o) {
            if (o.kind == vsh::Src::Temp) needed |= 1u << o.index;
            else if (o.kind == vsh::Src::Const) {
                if (in.relative) used = {~0ull, ~0ull, ~0ull, ~0ull};
                else used[in.constant / 64] |= uint64_t(1) << (in.constant % 64);
            }
        };
        if (mac) reads(in.a), reads(in.b), reads(in.c);
        if (ilu) reads(in.c);
    }
    return used;
}

// The camera most draws used since the depth was last cleared (`draws` less
// those `earlier`), the one the depth buffer is of; null: nothing came since.
template <class Cameras>
const typename Cameras::mapped_type* most_since_clear(const Cameras& cameras) {
    const typename Cameras::mapped_type* most = nullptr;
    for (const auto& [key, seen] : cameras)
        if (seen.draws > seen.earlier && (!most || seen.draws - seen.earlier > most->draws - most->earlier)) most = &seen;
    return most;
}

// The camera the whole picture's motion is taken from: the one most draws
// used since the depth was last cleared (after a mirror's room, the room),
// unless that is something small put over the picture, with less than a
// quarter of the draws of the one most used in all; then that one.
template <class Cameras>
const typename Cameras::mapped_type* camera_of_picture(const Cameras& cameras) {
    const typename Cameras::mapped_type *last = most_since_clear(cameras), *most = nullptr;
    for (const auto& [key, seen] : cameras)
        if (!most || seen.draws > most->draws) most = &seen;
    return last && (last->draws - last->earlier) * 4 >= most->draws ? last : most;
}

}  // namespace qilin::host::scene_motion
