// Where a room is open, by the game's own map of it: what its camera asks of
// the place it wants (0x78840). A level has up to four grids (pointers at
// 0x50E240, how many at 0x50E250), one above the other: +0 how many cells
// across x, +4 across z, +8 a cell's side, +0x10 the cells, 0x12 bytes each,
// with the floor's height at +2, the ceiling's at +0xE and, at +7, bit 4 for a
// cell of the room itself (0x12CBD0). The first cell's corner is at 0x50E264
// (x) and 0x50E26C (z). Read only.
#pragma once
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>

#include "guest.hpp"

namespace qilin::host {

struct RoomCells {
    static constexpr uint32_t kGrids = 0x50E240, kCount = 0x50E250, kFirstX = 0x50E264, kFirstZ = 0x50E26C, kCell = 0x12;
    static constexpr float kOff = 1.5f;  // units kept from a wall, the floor and the ceiling

    // The cell of grid `grid` at this place; 0 outside it.
    static uint32_t cell(const rt::Mem& m, uint32_t grid, float x, float z) {
        const uint32_t g = rt::ld32(m, kGrids + 4 * grid, 0);
        const float side = g ? float(int32_t(rt::ld32(m, g + 8, 0))) : 0;
        if (!(side > 0)) return 0;
        const float across = std::floor((x - float(int32_t(rt::ld32(m, kFirstX, 0)))) / side);
        const float along = std::floor((z - float(int32_t(rt::ld32(m, kFirstZ, 0)))) / side);
        const uint32_t wide = rt::ld32(m, g, 0), deep = rt::ld32(m, g + 4, 0);
        if (!(across >= 0 && along >= 0 && across < float(wide) && along < float(deep))) return 0;
        return rt::ld32(m, g + 0x10, 0) + kCell * (uint32_t(along) * wide + uint32_t(across));
    }
    // Whether this place and what is just beside it are in the room, between floor and ceiling.
    static bool open(const rt::Mem& m, const std::array<float, 3>& at) {
        const uint32_t grids = rt::ld32(m, kCount, 0);
        for (uint32_t grid = 0; grid < grids && grid < 4; ++grid) {
            bool all = true;
            for (int k = 0; k < 4 && all; ++k) {
                const uint32_t c = cell(m, grid, at[0] + (k & 1 ? kOff : -kOff), at[2] + (k & 2 ? kOff : -kOff));
                all = c && (rt::ld8(m, c + 7, 0) & 4);
                if (!all) break;
                const auto floor = float(int16_t(rt::ld16(m, c + 2, 0))), ceiling = float(int16_t(rt::ld16(m, c + 0xE, 0)));
                // (A ceiling that isn't over the floor is none: the open air.)
                all = at[1] >= floor + kOff && (ceiling <= floor || at[1] <= ceiling - kOff);
            }
            if (all) return true;
        }
        return false;
    }
};

}  // namespace qilin::host
