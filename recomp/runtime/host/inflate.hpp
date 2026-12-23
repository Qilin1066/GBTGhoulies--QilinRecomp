// zlib's compressed data unpacked (RFC 1950 and 1951): the game's bundles,
// read by the runtime itself (ready_pipelines.cpp). The check at the end
// (Adler-32) isn't made: what is taken from a bundle has a hash of its own.
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <vector>

namespace qilin::host {

class Inflater {
public:
    // `in` unpacked into `out`, which holds no more than `most` bytes. False:
    // damaged, cut short, too large, or stopped (`stop`, looked at every block
    // and 64 KB). What came before the fault is in `out`.
    bool run(std::span<const uint8_t> in, std::vector<uint8_t>& out, size_t most, const std::atomic<bool>* stop = nullptr) {
        p_ = in.data(), end_ = p_ + in.size(), buffer_ = 0, count_ = 0, over_ = 0, most_ = most, stop_ = stop;
        out.clear();
        if (in.size() < 2 || (p_[0] & 15) != 8 || (p_[0] << 8 | p_[1]) % 31 || (p_[1] & 32)) return false;
        p_ += 2;
        for (bool last = false; !last;) {
            if (stopped()) return false;
            last = take(1);
            switch (take(2)) {
                case 0:
                    if (!stored(out)) return false;
                    break;
                case 1: {
                    uint8_t l[320];
                    for (int s = 0; s < 288; ++s) l[s] = s < 144 ? 8 : s < 256 ? 9 : s < 280 ? 7 : 8;
                    std::memset(l + 288, 5, 32);
                    if (!literals_.build(l, 288) || !distances_.build(l + 288, 32) || !codes(out)) return false;
                    break;
                }
                case 2:
                    if (!tables() || !codes(out)) return false;
                    break;
                default: return false;
            }
        }
        return !over_;
    }

private:
    static constexpr int kQuick = 10;  // codes up to this long are found at once
    struct Codes {
        std::array<uint16_t, 1 << kQuick> quick;  // symbol << 4 | length, 0 for a longer code (or none)
        std::array<uint16_t, 16> count;
        std::array<uint16_t, 320> symbol;  // in the order of their codes
        bool build(const uint8_t* lengths, int n) {
            quick.fill(0), count.fill(0);
            for (int s = 0; s < n; ++s) ++count[lengths[s]];
            count[0] = 0;
            int left = 1;
            std::array<uint16_t, 16> next{}, at{};
            for (int l = 1, code = 0, place = 0; l < 16; ++l) {
                left = left * 2 - count[l];
                if (left < 0) return false;  // more codes than there are
                code = (code + count[l - 1]) << 1, next[l] = uint16_t(code), at[l] = uint16_t(place), place += count[l];
            }
            for (int s = 0; s < n; ++s) {
                const int l = lengths[s];
                if (!l) continue;
                symbol[at[l]++] = uint16_t(s);
                uint32_t code = next[l]++, turned = 0;
                if (l > kQuick) continue;
                for (int k = 0; k < l; ++k) turned |= (code >> k & 1) << (l - 1 - k);
                for (uint32_t k = turned; k < (1u << kQuick); k += 1u << l) quick[k] = uint16_t(s << 4 | l);
            }
            return true;
        }
    };

    bool stopped() const { return stop_ && stop_->load(std::memory_order_relaxed); }
    void fill() {
        while (count_ <= 56) {
            // (Past the end: zeros, counted, a fault once one has been used.)
            if (p_ < end_) buffer_ |= uint64_t(*p_++) << count_;
            else ++over_;
            count_ += 8;
        }
    }
    void drop(int n) { buffer_ >>= n, count_ -= n; }
    uint32_t take(int n) {
        fill();
        const uint32_t v = uint32_t(buffer_ & ((uint64_t(1) << n) - 1));
        drop(n);
        settle();
        return v;
    }
    bool short_of_input() const { return over_ * 8 > uint32_t(count_); }
    void settle() {
        // The zeros nobody used yet aren't a fault.
        if (over_ && !short_of_input() && p_ == end_) {
            const int unused = int(over_) * 8;
            count_ -= unused, over_ = 0;
            buffer_ &= count_ ? ~uint64_t(0) >> (64 - count_) : 0;
        }
    }
    int symbol(const Codes& c) {  // (at least 15 bits in the buffer)
        if (const uint16_t e = c.quick[buffer_ & ((1u << kQuick) - 1)]) {
            drop(e & 15);
            return e >> 4;
        }
        int code = 0, first = 0, index = 0;
        for (int l = 1; l < 16; ++l) {
            code |= int(buffer_ >> (l - 1) & 1);
            const int n = c.count[l];
            if (code - n < first) {
                drop(l);
                return c.symbol[index + (code - first)];
            }
            index += n, first = (first + n) << 1, code <<= 1;
        }
        return -1;
    }
    bool stored(std::vector<uint8_t>& out) {
        drop(count_ & 7);
        uint8_t h[4];
        for (uint8_t& b : h) b = uint8_t(take(8));
        const size_t n = h[0] | size_t(h[1]) << 8;
        if (over_ || (n ^ 0xFFFF) != (h[2] | size_t(h[3]) << 8)) return false;
        p_ -= count_ / 8, buffer_ = 0, count_ = 0;  // whole bytes read ahead, given back
        if (size_t(end_ - p_) < n || out.size() + n > most_) return false;
        out.insert(out.end(), p_, p_ + n);
        p_ += n;
        return true;
    }
    bool tables() {
        const int lits = int(take(5)) + 257, dists = int(take(5)) + 1, lens = int(take(4)) + 4;
        if (lits > 286 || dists > 30) return false;
        static constexpr uint8_t kOrder[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
        uint8_t l[320] = {};
        for (int k = 0; k < lens; ++k) l[kOrder[k]] = uint8_t(take(3));
        if (!literals_.build(l, 19)) return false;
        std::memset(l, 0, sizeof l);
        for (int k = 0; k < lits + dists;) {
            fill();
            const int s = symbol(literals_);
            if (s < 0 || short_of_input()) return false;
            if (s < 16) {
                l[k++] = uint8_t(s);
                continue;
            }
            if (s == 16 && !k) return false;
            const uint8_t v = s == 16 ? l[k - 1] : 0;
            int n = s == 16 ? 3 + int(take(2)) : s == 17 ? 3 + int(take(3)) : 11 + int(take(7));
            if (k + n > lits + dists) return false;
            while (n--) l[k++] = v;
        }
        return l[256] && literals_.build(l, lits) && distances_.build(l + lits, dists);
    }
    bool codes(std::vector<uint8_t>& out) {
        static constexpr uint16_t kLength[29] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
        static constexpr uint8_t kLengthBits[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
        static constexpr uint16_t kDistance[30] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769,
                                                   1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
        size_t look = out.size() + 65536;
        for (;;) {
            // Literals and matches well inside both ends: no more is asked of
            // each than that its symbol and its distance are there.
            constexpr size_t kRoom = 1024;
            if (const size_t at = out.size(); std::endian::native == std::endian::little && end_ - p_ > 16 && most_ - at > 2 * kRoom) {
                const size_t most = std::min(most_, at + 65536);
                out.resize(most);
                uint8_t *const first = out.data(), *to = first + at, *const enough = first + most - kRoom;
                bool other = false;
                while (to < enough && end_ - p_ > 16) {
                    uint64_t next;
                    std::memcpy(&next, p_, 8);
                    buffer_ |= next << count_, p_ += (63 - count_) >> 3, count_ |= 56;
                    uint16_t e = literals_.quick[buffer_ & ((1u << kQuick) - 1)];
                    while (e && e >> 4 < 256 && count_ >= 48) {
                        *to++ = uint8_t(e >> 4), drop(e & 15);
                        e = literals_.quick[buffer_ & ((1u << kQuick) - 1)];
                    }
                    if (count_ < 48) continue;
                    const uint64_t buffer = buffer_;
                    const int count = count_;
                    const int found = symbol(literals_);
                    if (found >= 0 && found < 256) {  // (a long code)
                        *to++ = uint8_t(found);
                        continue;
                    }
                    const int s = found - 257;  // under 0: the block's end, or no code
                    int d = -1;
                    size_t n = 0;
                    if (s >= 0 && s < 29) {
                        n = kLength[s] + size_t(buffer_ & ((1u << kLengthBits[s]) - 1));
                        drop(kLengthBits[s]);
                        d = symbol(distances_);
                    }
                    if (d >= 0 && d < 30) {
                        const int more = d < 4 ? 0 : d / 2 - 1;
                        const size_t back = kDistance[d] + size_t(buffer_ & ((1u << more) - 1));
                        drop(more);
                        if (back <= size_t(to - first)) {
                            const uint8_t* from = to - back;
                            if (back >= 8)
                                for (size_t k = 0; k < n; k += 8) std::memcpy(to + k, from + k, 8);
                            else
                                for (size_t k = 0; k < n; ++k) to[k] = from[k];
                            to += n;
                            continue;
                        }
                    }
                    buffer_ = buffer, count_ = count, other = true;  // the end, or refused: below
                    break;
                }
                out.resize(size_t(to - first));
                if (!other) {
                    if (stopped()) return false;
                    continue;
                }
            }
            fill();  // 57 bits: a length, a distance and the bits of both are 48 at the most
            int s = symbol(literals_);
            if (s < 256) {
                if (s < 0 || short_of_input() || out.size() >= most_) return false;
                out.push_back(uint8_t(s));
                continue;
            }
            if (s == 256) {
                const bool good = !short_of_input();
                settle();
                return good;
            }
            if ((s -= 257) >= 29) return false;
            size_t n = kLength[s] + size_t(buffer_ & ((1u << kLengthBits[s]) - 1));
            drop(kLengthBits[s]);
            const int d = symbol(distances_);
            if (d < 0 || d >= 30) return false;
            const int more = d < 4 ? 0 : d / 2 - 1;
            const size_t back = kDistance[d] + size_t(buffer_ & ((1u << more) - 1));
            drop(more);
            const size_t at = out.size();
            if (short_of_input() || back > at || n > most_ - at) return false;
            out.resize(at + n);
            uint8_t* to = out.data() + at;
            const uint8_t* from = to - back;
            if (back >= n) std::memcpy(to, from, n);
            else
                while (n--) *to++ = *from++;
            if (at > look) {
                if (stopped()) return false;
                look = at + 65536;
            }
        }
    }

    const uint8_t* p_ = nullptr;
    const uint8_t* end_ = nullptr;
    uint64_t buffer_ = 0;
    int count_ = 0;       // bits in the buffer
    uint32_t over_ = 0;   // bytes of zeros among them, from past the input's end
    size_t most_ = 0;
    const std::atomic<bool>* stop_ = nullptr;
    Codes literals_, distances_;
};

}  // namespace qilin::host
