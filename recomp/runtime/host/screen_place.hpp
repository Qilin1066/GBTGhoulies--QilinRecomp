// Where a place in the room is in the game's picture, by the camera in use.
#pragma once

#include <array>
#include <bit>
#include <cmath>
#include <cstdint>

#include "guest.hpp"

namespace qilin::host {

struct ScreenPlace {
    float x = 0, y = 0;  // 0-1 across and down the picture, if `ahead`; else far out in the direction to turn to
    bool ahead = false;
};

class ScreenPlaces {
public:
    // The camera in use (0x5077A8): its picture's size (+0x60, +0x64), how
    // much wider than high a unit is on it (+0x40), its focal length (+0x44)
    // and its view matrix (+0x68: three rows of four, z below 0 in front), as
    // 0x13C0B0 reads them.
    explicit ScreenPlaces(const rt::Mem& m) : m_(m), camera_(rt::ld32(m, 0x5077A8, 0)) {
        if (!camera_) return;
        wide_ = float(int32_t(rt::ld32(m, camera_ + 0x60, 0))), high_ = float(int32_t(rt::ld32(m, camera_ + 0x64, 0)));
        shape_ = value(0x40), focal_ = value(0x44);
    }
    bool known() const { return camera_ && wide_ > 0 && high_ > 0; }
    // The view matrix whole, by rows: a place in the room to the eye's.
    std::array<double, 16> view() const {
        std::array<double, 16> v{};
        for (uint32_t k = 0; k < 12; ++k) v[k] = double(value(0x68 + 4 * k));
        v[15] = 1;
        return v;
    }
    ScreenPlace of(const std::array<float, 3>& at) const {
        std::array<float, 3> seen{};
        for (uint32_t k = 0; k < 3; ++k) {
            const uint32_t row = 0x68 + 0x10 * k;
            seen[k] = value(row) * at[0] + value(row + 4) * at[1] + value(row + 8) * at[2] + value(row + 12);
        }
        const float across = seen[0] * shape_ * focal_ / wide_, up = seen[1] * focal_ / high_;
        if (seen[2] < -1) return {0.5f - across / seen[2], 0.5f + up / seen[2], true};
        const float length = std::hypot(across, up);  // behind the camera, or in it
        if (!(length > 1e-6f)) return {0.5f, 10.0f, false};
        return {0.5f + 10 * across / length, 0.5f - 10 * up / length, false};
    }

private:
    float value(uint32_t offset) const { return std::bit_cast<float>(rt::ld32(m_, camera_ + offset, 0)); }
    const rt::Mem& m_;
    uint32_t camera_;
    float wide_ = 0, high_ = 0, shape_ = 0, focal_ = 0;
};

}  // namespace qilin::host
