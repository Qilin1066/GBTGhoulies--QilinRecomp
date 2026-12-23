// The hash the renderer's host side names things by: textures and vertices as
// their bytes were, and the game's vertex programs. The last is written down
// (ready_pipelines.inc, the pipeline library's keys), so it stays as it is.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace qilin::host {

// Four independent lanes over 32-byte blocks (a serial chain of multiplies
// is bound by their latency; the lanes overlap), folded into h, then the
// rest 8 bytes at a time.
inline uint64_t hash_bytes(const uint8_t* p, size_t n, uint64_t h = 0x9E3779B97F4A7C15ull) {
    size_t i = 0;
    if (n >= 64) {
        uint64_t lane[4] = {h, h ^ 0x632BE59BD9B4E019ull, h ^ 0x85EBCA77C2B2AE63ull, h ^ 0x27D4EB2F165667C5ull};
        for (; i + 32 <= n; i += 32)
            for (int k = 0; k < 4; ++k) {
                uint64_t w;
                std::memcpy(&w, p + i + 8 * k, 8);
                lane[k] = (lane[k] ^ w) * 0xFF51AFD7ED558CCDull;
                lane[k] ^= lane[k] >> 32;
            }
        for (int k = 0; k < 4; ++k) h = (h ^ lane[k]) * 0xC4CEB9FE1A85EC53ull, h ^= h >> 29;
    }
    for (; i + 8 <= n; i += 8) {
        uint64_t w;
        std::memcpy(&w, p + i, 8);
        h = (h ^ w) * 0xFF51AFD7ED558CCDull;
        h ^= h >> 32;
    }
    for (; i < n; ++i) h = (h ^ p[i]) * 0x100000001B3ull;
    return h ^ n;
}

}  // namespace qilin::host
