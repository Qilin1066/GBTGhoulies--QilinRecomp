// BC7 blocks decoded on the CPU, for a texture pack's DDS files where the GPU
// has no BC textures (phones), or where a file's picture has to be made
// smaller or given its levels. After the BPTC section of the Khronos Data
// Format Specification; checked against a GPU's own decoding (gfx_tests.cpp).
#pragma once

#include <cstdint>
#include <cstring>
#include <utility>

namespace qilin::gfx::bc7 {

// Which subset each texel of a block is in, row by row, for each of the 64
// partitions of two subsets and of three.
inline constexpr char kTwo[64][17] = {
    "0011001100110011", "0001000100010001", "0111011101110111", "0001001100110111", "0000000100010011", "0011011101111111", "0001001101111111",
    "0000000100110111", "0000000000010011", "0011011111111111", "0000000101111111", "0000000000010111", "0001011111111111", "0000000011111111",
    "0000111111111111", "0000000000001111", "0000100011101111", "0111000100000000", "0000000010001110", "0111001100010000", "0011000100000000",
    "0000100011001110", "0000000010001100", "0111001100110001", "0011000100010000", "0000100010001100", "0110011001100110", "0011011001101100",
    "0001011111101000", "0000111111110000", "0111000110001110", "0011100110011100", "0101010101010101", "0000111100001111", "0101101001011010",
    "0011001111001100", "0011110000111100", "0101010110101010", "0110100101101001", "0101101010100101", "0111001111001110", "0001001111001000",
    "0011001001001100", "0011101111011100", "0110100110010110", "0011110011000011", "0110011010011001", "0000011001100000", "0100111001000000",
    "0010011100100000", "0000001001110010", "0000010011100100", "0110110010010011", "0011011011001001", "0110001110011100", "0011100111000110",
    "0110110011001001", "0110001100111001", "0111111010000001", "0001100011100111", "0000111100110011", "0011001111110000", "0010001011101110",
    "0100010001110111"};
inline constexpr char kThree[64][17] = {
    "0011001102212222", "0001001122112221", "0000200122112211", "0222002200110111", "0000000011221122", "0011001100220022", "0022002211111111",
    "0011001122112211", "0000000011112222", "0000111111112222", "0000111122222222", "0012001200120012", "0112011201120112", "0122012201220122",
    "0011011211221222", "0011200122002220", "0001001101121122", "0111001120012200", "0000112211221122", "0022002200221111", "0111011102220222",
    "0001000122212221", "0000001101220122", "0000110022102210", "0122012200110000", "0012001211222222", "0110122112210110", "0000011012211221",
    "0022110211020022", "0110011020022222", "0011012201220011", "0000200022112221", "0000000211221222", "0222002200120011", "0011001200220222",
    "0120012001200120", "0000111122220000", "0120120120120120", "0120201212010120", "0011220011220011", "0011112222000011", "0101010122222222",
    "0000000021212121", "0022112200221122", "0022001100220011", "0220122102201221", "0101222222220101", "0000212121212121", "0101010101012222",
    "0222011102220111", "0002111200021112", "0000211221122112", "0222011101110222", "0002111211120002", "0110011001102222", "0000000021122112",
    "0110011022222222", "0022001100110022", "0022112211220022", "0000000000002112", "0002000100020001", "0222122202221222", "0101222222222222",
    "0111201122012220"};
// The texel of each later subset whose index is stored with a bit less.
inline constexpr uint8_t kAnchorOfTwo[64] = {15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 2, 8, 2, 2, 8,
                                             8,  15, 2,  8,  2,  2,  8,  8,  2,  2,  15, 15, 6,  8,  2,  8,  15, 15, 2, 8, 2, 2,
                                             2,  15, 15, 6,  6,  2,  6,  8,  15, 15, 2,  2,  15, 15, 15, 15, 15, 2,  2, 15};
inline constexpr uint8_t kAnchorOfThree[2][64] = {
    {3, 3, 15, 15, 8, 3, 15, 15, 8, 8, 6, 6, 6, 5, 3, 3, 3, 3, 8, 15, 3, 3, 6, 10, 5, 8, 8, 6, 8, 5, 15, 15,
     8, 15, 3, 5, 6, 10, 8, 15, 15, 3, 15, 5, 15, 15, 15, 15, 3, 15, 5, 5, 5, 8, 5, 10, 5, 10, 8, 13, 15, 12, 3, 3},
    {15, 8, 8, 3, 15, 15, 3, 8, 15, 15, 15, 15, 15, 15, 15, 8, 15, 8, 15, 3, 15, 8, 15, 8, 3, 15, 6, 10, 15, 15, 10, 8,
     15, 3, 15, 10, 10, 8, 9, 10, 6, 15, 8, 15, 3, 6, 6, 8, 15, 3, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 3, 15, 15, 8}};

struct Mode {
    uint8_t subsets, partition_bits, rotation_bits, select_bits, colour_bits, alpha_bits, own_p, shared_p, index_bits, second_bits;
};
inline constexpr Mode kModes[8] = {{3, 4, 0, 0, 4, 0, 1, 0, 3, 0}, {2, 6, 0, 0, 6, 0, 0, 1, 3, 0}, {3, 6, 0, 0, 5, 0, 0, 0, 2, 0},
                                   {2, 6, 0, 0, 7, 0, 1, 0, 2, 0}, {1, 0, 2, 1, 5, 6, 0, 0, 2, 3}, {1, 0, 2, 0, 7, 8, 0, 0, 2, 2},
                                   {1, 0, 0, 0, 7, 7, 1, 0, 4, 0}, {2, 6, 0, 0, 5, 5, 1, 0, 2, 0}};
inline constexpr uint8_t kWeights[3][16] = {{0, 21, 43, 64}, {0, 9, 18, 27, 37, 46, 55, 64}, {0, 4, 9, 13, 17, 21, 26, 30, 34, 38, 43, 47, 51, 55, 60, 64}};

// One block of 16 bytes as its 4x4 texels, RGBA8, row by row.
inline void decode(const uint8_t* block, uint8_t out[16][4]) {
    uint32_t mode = 0;
    while (mode < 8 && !(block[0] >> mode & 1)) ++mode;
    if (mode == 8) {  // reserved: transparent black
        std::memset(out, 0, 64);
        return;
    }
    const Mode& m = kModes[mode];
    uint64_t word[2];
    std::memcpy(word, block, 16);
    uint32_t at = mode + 1;
    const auto bits = [&](uint32_t n) -> uint32_t {
        if (!n) return 0;
        const uint32_t in = at & 63;
        uint64_t v = word[at >> 6] >> in;
        if (in + n > 64) v |= word[1] << (64 - in);
        at += n;
        return uint32_t(v & ((1u << n) - 1));
    };
    const uint32_t partition = bits(m.partition_bits), rotation = bits(m.rotation_bits), select = bits(m.select_bits);
    const uint32_t ends = uint32_t(m.subsets) * 2;
    uint32_t end[6][4];
    for (uint32_t k = 0; k < 3; ++k)
        for (uint32_t e = 0; e < ends; ++e) end[e][k] = bits(m.colour_bits);
    for (uint32_t e = 0; e < ends; ++e) end[e][3] = m.alpha_bits ? bits(m.alpha_bits) : 255;
    uint32_t p[6] = {};
    if (m.own_p)
        for (uint32_t e = 0; e < ends; ++e) p[e] = bits(1);
    if (m.shared_p)
        for (uint32_t s = 0; s < m.subsets; ++s) p[s * 2] = p[s * 2 + 1] = bits(1);
    const uint32_t extra = m.own_p | m.shared_p;
    for (uint32_t e = 0; e < ends; ++e)
        for (uint32_t k = 0; k < (m.alpha_bits ? 4u : 3u); ++k) {
            const uint32_t n = (k == 3 ? m.alpha_bits : m.colour_bits) + extra;
            const uint32_t v = (extra ? end[e][k] << 1 | p[e] : end[e][k]) << (8 - n);
            end[e][k] = v | v >> n;
        }
    const char* subsets = m.subsets == 3 ? kThree[partition] : m.subsets == 2 ? kTwo[partition] : nullptr;
    const auto anchor = [&](uint32_t i) {
        return i == 0 || (m.subsets == 2 && i == kAnchorOfTwo[partition]) ||
               (m.subsets == 3 && (i == kAnchorOfThree[0][partition] || i == kAnchorOfThree[1][partition]));
    };
    uint8_t first[16], second[16] = {};
    for (uint32_t i = 0; i < 16; ++i) first[i] = uint8_t(bits(m.index_bits - uint32_t(anchor(i))));
    if (m.second_bits)
        for (uint32_t i = 0; i < 16; ++i) second[i] = uint8_t(bits(m.second_bits - uint32_t(i == 0)));
    for (uint32_t i = 0; i < 16; ++i) {
        const uint32_t s = subsets ? uint32_t(subsets[i] - '0') * 2 : 0;
        const uint32_t one = kWeights[m.index_bits - 2][first[i]], two = m.second_bits ? kWeights[m.second_bits - 2][second[i]] : one;
        const uint32_t colour = select ? two : one, alpha = select ? one : two;
        for (uint32_t k = 0; k < 4; ++k) {
            const uint32_t w = k == 3 ? alpha : colour;
            out[i][k] = uint8_t(((64 - w) * end[s][k] + w * end[s + 1][k] + 32) >> 6);
        }
        if (rotation) std::swap(out[i][3], out[i][rotation - 1]);
    }
}

}  // namespace qilin::gfx::bc7
