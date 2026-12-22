#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>

namespace qilin::host {

// Whether D3D_DestroyResource (0x175890) frees a resource's data with its
// header, by its Common word: a surface's only where bit 31 says the data is
// the surface's own (not a texture's level), every other kind's here.
constexpr bool destroy_frees_data(uint32_t common) { return (common & 0x70000u) != 0x50000u || (common & 0x80000000u) != 0; }

// Guest storage for a 32-bit color or depth surface. Linear row padding is
// outside the pixels: it affects the address span but not content tracking.
struct SurfaceMemory {
    uint32_t width, height, pitch;
    bool linear;

    bool valid() const {
        return width && height && width <= UINT32_MAX / 4 && (!linear || pitch >= uint64_t(width) * 4);
    }
    uint64_t bytes() const {
        if (!valid()) return std::numeric_limits<uint64_t>::max();
        return linear ? uint64_t(height - 1) * pitch + uint64_t(width) * 4 : uint64_t(width) * height * 4;
    }
    bool fits(uint32_t address, uint64_t memory_size) const {
        if (!valid()) return false;
        const uint64_t extent = bytes();
        return extent <= memory_size && address <= memory_size - extent;
    }
    template <class Visit>
    void rows(const uint8_t* data, Visit&& visit) const {
        const size_t row_bytes = size_t(width) * 4;
        if (!linear || pitch == row_bytes) {
            visit(data, row_bytes * height);
        } else {
            for (uint32_t row = 0; row < height; ++row) visit(data + size_t(row) * pitch, row_bytes);
        }
    }
};

}  // namespace qilin::host
