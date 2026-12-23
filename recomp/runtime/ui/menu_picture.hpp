// The menu's last frame as an image, drawn by the processor from ImGui's own
// triangles: the preview's --pictures looks at pages with it, without a
// window on the desktop and whatever the graphics card's driver does.
// `see_through`: on nothing, to be laid over a picture of the game.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

#include "gfx.hpp"
#include "imgui.h"

namespace qilin::ui {

inline gfx::Image menu_picture(const ImDrawData& data, uint32_t width, uint32_t height, bool see_through = false) {
    gfx::Image image;
    image.width = width, image.height = height;
    image.rgba.assign(size_t(width) * height * 4, 0);
    for (size_t i = 0; i < image.rgba.size(); i += 4) image.rgba[i] = image.rgba[i + 1] = 45, image.rgba[i + 2] = 60, image.rgba[i + 3] = see_through ? 0 : 255;
    for (const ImDrawList* list : data.CmdLists)
        for (const ImDrawCmd& cmd : list->CmdBuffer) {
            if (cmd.UserCallback) continue;
            const ImTextureData* texture = cmd.TexRef._TexData;
            const auto side = [](float v, uint32_t most) { return int(std::clamp(v, 0.0f, float(most))); };
            const int left = side(cmd.ClipRect.x - data.DisplayPos.x, width), right = side(cmd.ClipRect.z - data.DisplayPos.x, width);
            const int top = side(cmd.ClipRect.y - data.DisplayPos.y, height), bottom = side(cmd.ClipRect.w - data.DisplayPos.y, height);
            for (unsigned at = 0; at + 2 < cmd.ElemCount; at += 3) {
                const ImDrawVert* v[3];
                for (unsigned k = 0; k < 3; ++k) v[k] = &list->VtxBuffer[int(cmd.VtxOffset + list->IdxBuffer[int(cmd.IdxOffset + at + k)])];
                const auto x = [&](int k) { return v[k]->pos.x - data.DisplayPos.x; };
                const auto y = [&](int k) { return v[k]->pos.y - data.DisplayPos.y; };
                const float area = (x(1) - x(0)) * (y(2) - y(0)) - (x(2) - x(0)) * (y(1) - y(0));
                if (std::fabs(area) < 1e-6f) continue;
                const int x0 = std::max(left, int(std::floor(std::min({x(0), x(1), x(2)})))), x1 = std::min(right, int(std::ceil(std::max({x(0), x(1), x(2)}))));
                const int y0 = std::max(top, int(std::floor(std::min({y(0), y(1), y(2)})))), y1 = std::min(bottom, int(std::ceil(std::max({y(0), y(1), y(2)}))));
                for (int py = y0; py < y1; ++py)
                    for (int px = x0; px < x1; ++px) {
                        const float cx = float(px) + 0.5f, cy = float(py) + 0.5f;
                        float share[3];
                        share[0] = ((x(1) - cx) * (y(2) - cy) - (x(2) - cx) * (y(1) - cy)) / area;
                        share[1] = ((x(2) - cx) * (y(0) - cy) - (x(0) - cx) * (y(2) - cy)) / area;
                        share[2] = 1.0f - share[0] - share[1];
                        // (A pixel on an edge two triangles share is the first's: ties by the side's direction.)
                        const auto inside = [&](int k) {
                            if (share[k] != 0.0f) return share[k] > 0.0f;
                            const int a = (k + 1) % 3, b = (k + 2) % 3;
                            const float dx = (x(b) - x(a)) * area, dy = (y(b) - y(a)) * area;
                            return dy < 0 || (dy == 0 && dx > 0);
                        };
                        if (!inside(0) || !inside(1) || !inside(2)) continue;
                        float colour[4] = {0, 0, 0, 0}, u = 0, w = 0;
                        for (int k = 0; k < 3; ++k) {
                            for (int c = 0; c < 4; ++c) colour[c] += share[k] * float(v[k]->col >> (8 * c) & 0xFF);
                            u += share[k] * v[k]->uv.x, w += share[k] * v[k]->uv.y;
                        }
                        float alpha = colour[3] / 255.0f;
                        if (texture && texture->Pixels) {
                            const int tx = std::clamp(int(u * float(texture->Width)), 0, texture->Width - 1), ty = std::clamp(int(w * float(texture->Height)), 0, texture->Height - 1);
                            const uint8_t* texel = texture->Pixels + size_t(tx + ty * texture->Width) * size_t(texture->BytesPerPixel);
                            alpha *= float(texel[texture->BytesPerPixel - 1]) / 255.0f;
                        }
                        uint8_t* out = &image.rgba[(size_t(py) * width + size_t(px)) * 4];
                        const float under = float(out[3]) / 255.0f, whole = alpha + under * (1.0f - alpha);
                        if (!(whole > 0.0f)) continue;
                        for (int c = 0; c < 3; ++c) out[c] = uint8_t(float(out[c]) + (colour[c] - float(out[c])) * alpha / whole + 0.5f);
                        out[3] = uint8_t(whole * 255.0f + 0.5f);
                    }
            }
        }
    return image;
}

}  // namespace qilin::ui
