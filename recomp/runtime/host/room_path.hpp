// The way through a room, over the game's own map of it (room_cells.hpp), as
// its ghouls look for theirs (0x36EB0): a cell of 0x12 bytes has its place at
// +0, +2 and +4, flags at +6 (0x1F things standing there, 0x200 a wall), a
// door's number at +0xC with bit 0x1000 while it is shut, at +0x10 the ways to
// its eight neighbours, in the order of kWays, and at +0x11 bit 0x40 where the
// grid above or below goes on. For --play (self_play.cpp). Read only.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <queue>
#include <unordered_map>
#include <utility>
#include <vector>

#include "room_cells.hpp"

namespace qilin::host {

struct RoomPath {
    static constexpr std::array<std::array<int, 2>, 8> kWays = {{{-1, 0}, {1, 0}, {0, 1}, {0, -1}, {-1, 1}, {1, 1}, {-1, -1}, {1, -1}}};  // 0x2FD000
    static constexpr uint32_t kMost = 1u << 18;  // cells of a grid
    using Point = std::array<float, 3>;
    using Shunned = std::unordered_map<uint32_t, float>;  // a cell's address: how much further it counts

    std::vector<Point> way;  // from beside the start to the cell nearest to the goal
    float left = 0;          // from there to the goal, across the floor
    uint32_t reached = 0;    // cells that can be got to

    struct Grid {
        uint32_t cells = 0, wide = 0, deep = 0, first = 0;
    };

    static bool wall(const rt::Mem& m, uint32_t cell) {
        const uint32_t door = rt::ld16(m, cell + 0xC, 0);
        return (rt::ld8(m, cell + 7, 0) & 2) || ((door & 0xFFF) && (door & 0x1000));
    }
    static bool taken(const rt::Mem& m, uint32_t cell) { return (rt::ld8(m, cell + 6, 0) & 0x1F) && !(rt::ld8(m, cell + 0xD, 0) & 0x80); }
    static Point place(const rt::Mem& m, uint32_t cell) {
        return {float(int16_t(rt::ld16(m, cell, 0))), float(int16_t(rt::ld16(m, cell + 2, 0))), float(int16_t(rt::ld16(m, cell + 4, 0)))};
    }

    // The cell a thing at this height stands on; one beside it if that is a wall.
    static uint32_t under(const rt::Mem& m, const Point& at) {
        const uint32_t grids = std::min(rt::ld32(m, RoomCells::kCount, 0), 4u);
        uint32_t best = 0;
        float best_far = 1e9f;
        for (uint32_t grid = 0; grid < grids; ++grid) {
            const uint32_t g = rt::ld32(m, RoomCells::kGrids + 4 * grid, 0);
            const float side = g ? float(int32_t(rt::ld32(m, g + 8, 0))) : 0;
            for (int x = -2; x <= 2 && side > 0; ++x)
                for (int z = -2; z <= 2; ++z) {
                    const uint32_t c = RoomCells::cell(m, grid, at[0] + float(x) * side, at[2] + float(z) * side);
                    if (!c || wall(m, c)) continue;
                    const float far = side * std::hypot(float(x), float(z)) + 2 * std::abs(place(m, c)[1] - at[1]);
                    if (far < best_far) best_far = far, best = c;
                }
        }
        return best;
    }

    static RoomPath find(const rt::Mem& m, const Point& from, const Point& to, const Shunned& shunned) {
        RoomPath out;
        const uint32_t grids = std::min(rt::ld32(m, RoomCells::kCount, 0), 4u);
        std::vector<Grid> all;
        uint32_t count = 0;
        for (uint32_t k = 0; k < grids; ++k) {
            const uint32_t g = rt::ld32(m, RoomCells::kGrids + 4 * k, 0);
            Grid grid;
            if (g) grid = {rt::ld32(m, g + 0x10, 0), rt::ld32(m, g, 0), rt::ld32(m, g + 4, 0), count};
            if (!grid.wide || !grid.deep || grid.wide > kMost / grid.deep) grid = {0, 0, 0, count};
            count += grid.wide * grid.deep;
            all.push_back(grid);
        }
        const uint32_t start = under(m, from);
        out.left = std::hypot(to[0] - from[0], to[2] - from[2]);
        if (!start || !count) return out;
        const auto address = [&](uint32_t n) {
            size_t k = all.size() - 1;
            while (all[k].first > n || !all[k].cells) --k;
            return std::pair(k, all[k].cells + RoomCells::kCell * (n - all[k].first));
        };
        uint32_t first = count;
        for (const Grid& g : all)
            if (g.cells && start >= g.cells && start < g.cells + RoomCells::kCell * g.wide * g.deep) first = g.first + (start - g.cells) / RoomCells::kCell;
        if (first == count) return out;
        std::vector<float> far(count, 1e9f);
        std::vector<uint32_t> before(count, count);
        using Step = std::pair<float, uint32_t>;
        std::priority_queue<Step, std::vector<Step>, std::greater<>> next;
        far[first] = 0;
        next.push({0.0f, first});
        uint32_t best = first;
        float best_far = 1e9f;
        while (!next.empty()) {
            const auto [cost, n] = next.top();
            next.pop();
            if (cost > far[n]) continue;
            const auto [k, cell] = address(n);
            const Point here = place(m, cell);
            ++out.reached;
            const float off = std::hypot(here[0] - to[0], here[2] - to[2]) + 2 * std::max(std::abs(here[1] - to[1]) - 20, 0.0f);
            if (off < best_far) best_far = off, best = n;
            const auto go = [&](uint32_t other, uint32_t to_cell) {
                if (wall(m, to_cell)) return;
                const Point there = place(m, to_cell);
                float step = std::hypot(there[0] - here[0], there[1] - here[1], there[2] - here[2]);
                if (taken(m, to_cell)) step *= 6;
                if (const auto s = shunned.find(to_cell); s != shunned.end()) step += s->second;
                if (rt::ld8(m, to_cell + 0x10, 0) != 0xFF) step *= 1.6f;  // (beside a wall or an edge)
                if (cost + step >= far[other]) return;
                far[other] = cost + step, before[other] = n;
                next.push({far[other], other});
            };
            const Grid& g = all[k];
            const uint32_t x = (n - g.first) % g.wide, z = (n - g.first) / g.wide, ways = rt::ld8(m, cell + 0x10, 0);
            for (uint32_t w = 0; w < 8; ++w) {
                const uint32_t ox = x + uint32_t(kWays[w][0]), oz = z + uint32_t(kWays[w][1]);
                if (!(ways >> w & 1) || ox >= g.wide || oz >= g.deep) continue;
                const uint32_t i = oz * g.wide + ox;
                go(g.first + i, g.cells + RoomCells::kCell * i);
            }
            if (!(rt::ld8(m, cell + 0x11, 0) & 0x40)) continue;
            for (const Grid& o : all) {
                if (!o.cells || o.cells == g.cells || x >= o.wide || z >= o.deep) continue;
                const uint32_t i = z * o.wide + x, other = o.cells + RoomCells::kCell * i;
                if ((rt::ld8(m, other + 0x11, 0) & 0x40) && std::abs(place(m, other)[1] - here[1]) < 12) go(o.first + i, other);
            }
        }
        for (uint32_t n = best; n != first && n < count; n = before[n]) out.way.push_back(place(m, address(n).second));
        std::ranges::reverse(out.way);
        const Point end = out.way.empty() ? place(m, start) : out.way.back();
        out.left = std::hypot(end[0] - to[0], end[2] - to[2]) + 2 * std::max(std::abs(end[1] - to[1]) - 20, 0.0f);
        return out;
    }
};

}  // namespace qilin::host
