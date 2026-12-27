// png_read.cpp against SDL's reader: the same pixels for every filter, in RGB and RGBA, stored and packed; and damaged
// files, whatever comes of them, do no harm.
#include "png_read.hpp"

#include <SDL3/SDL.h>

#include <cstdio>
#include <cstring>
#include <random>
#include <string>
#include <vector>

namespace {
int failures = 0;
void check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "ok" : "FAIL", what);
    if (!ok) ++failures;
}
std::vector<uint32_t> by_sdl(const std::vector<uint8_t>& file) {
    std::vector<uint32_t> all;
    SDL_IOStream* const in = SDL_IOFromConstMem(file.data(), file.size());
    SDL_Surface* const read = in ? SDL_LoadPNG_IO(in, true) : nullptr;
    SDL_Surface* const as = read ? SDL_ConvertSurface(read, SDL_PIXELFORMAT_RGBA32) : nullptr;
    if (as) {
        all.resize(size_t(as->w) * size_t(as->h));
        for (int y = 0; y < as->h; ++y)
            std::memcpy(all.data() + size_t(y) * size_t(as->w), static_cast<const uint8_t*>(as->pixels) + size_t(y) * size_t(as->pitch), size_t(as->w) * 4);
    }
    SDL_DestroySurface(as);
    SDL_DestroySurface(read);
    return all;
}
bool by_ours(std::vector<uint8_t> file, uint32_t w, uint32_t h, std::vector<uint32_t>& got) {
    const size_t size = file.size();
    file.resize(size + qilin::host::kPngPadding);
    return qilin::host::png_pixels(std::span<const uint8_t>(file).first(size), w, h, got);
}
}  // namespace

int main() {
    std::minstd_rand noise(5);
    for (const size_t channels : {size_t{3}, size_t{4}}) {
        constexpr uint32_t kW = 37, kH = 23;
        std::vector<uint8_t> raw;
        for (uint32_t y = 0; y < kH; ++y) {
            raw.push_back(uint8_t((y + 4) % 5));  // (the first row's is Paeth's)
            for (size_t i = 0; i < kW * channels; ++i) raw.push_back(uint8_t(noise() >> 8));
        }
        std::vector<uint8_t> made{137, 80, 78, 71, 13, 10, 26, 10};
        const auto put32 = [&](uint32_t v) {
            for (int i = 24; i >= 0; i -= 8) made.push_back(uint8_t(v >> i));
        };
        const auto chunk = [&](const char* type, const std::vector<uint8_t>& data) {
            put32(uint32_t(data.size()));
            const size_t from = made.size();
            made.insert(made.end(), type, type + 4);
            made.insert(made.end(), data.begin(), data.end());
            put32(SDL_crc32(0, made.data() + from, made.size() - from));
        };
        chunk("IHDR", {0, 0, 0, uint8_t(kW), 0, 0, 0, uint8_t(kH), 8, uint8_t(channels == 4 ? 6 : 2), 0, 0, 0});
        std::vector<uint8_t> z{0x78, 0x01, 1, uint8_t(raw.size()), uint8_t(raw.size() >> 8), uint8_t(~raw.size()), uint8_t(~raw.size() >> 8)};
        z.insert(z.end(), raw.begin(), raw.end());
        uint32_t a = 1, b = 0;
        for (const uint8_t v : raw) a = (a + v) % 65521, b = (b + a) % 65521;
        for (const uint32_t v : {b >> 8, b, a >> 8, a}) z.push_back(uint8_t(v));
        const auto half = z.begin() + 400;
        chunk("IDAT", {z.begin(), half});
        chunk("IDAT", {half, z.end()});
        chunk("IEND", {});
        std::vector<uint32_t> got;
        check(by_ours(made, kW, kH, got) && got.size() == size_t{kW} * kH && got == by_sdl(made),
              channels == 4 ? "every filter, RGBA, as SDL reads it" : "every filter, RGB, as SDL reads it");
        check(!by_ours(made, kW + 1, kH, got), "another size than the header's");
    }
    // Packed by SDL: long and short copies, noise and flat parts.
    constexpr uint32_t kW = 301, kH = 211;
    std::vector<uint32_t> picture(size_t{kW} * kH);
    for (size_t i = 0; i < picture.size(); ++i)
        picture[i] = i < 15000 ? uint32_t(noise()) * 5u : i < 30000 ? uint32_t(i % 7) * 0x01010101u : i < 45000 ? uint32_t(i >> 7) * 0x00010203u : 0x09090909u;
    SDL_Surface* const from = SDL_CreateSurfaceFrom(int(kW), int(kH), SDL_PIXELFORMAT_RGBA32, picture.data(), int(kW * 4));
    SDL_IOStream* const out = SDL_IOFromDynamicMem();
    check(from && out && SDL_SavePNG_IO(from, out, false), "a picture to read");
    std::vector<uint8_t> whole;
    if (out) {
        const Sint64 size = SDL_GetIOSize(out);
        whole.resize(size > 0 ? size_t(size) : 0);
        SDL_SeekIO(out, 0, SDL_IO_SEEK_SET);
        if (SDL_ReadIO(out, whole.data(), whole.size()) != whole.size()) whole.clear();
        SDL_CloseIO(out);
    }
    SDL_DestroySurface(from);
    std::vector<uint32_t> got;
    check(by_ours(whole, kW, kH, got) && got == picture, "a packed picture");
    check(whole.size() > 300, "its file");
    if (whole.size() <= 300) return 1;
    bool sane = true;
    for (int round = 0; round < 120; ++round) {  // (whatever comes of it: no crash, and never pixels of another size)
        auto damaged = whole;
        if (round % 3 == 0) damaged.resize(33 + noise() % (damaged.size() - 33));
        else
            for (int n = 0; n < 1 + round % 4; ++n) damaged[33 + noise() % (round < 60 ? 200 : damaged.size() - 33)] = uint8_t(noise() >> 7);
        got.clear();
        if (by_ours(damaged, kW, kH, got)) sane = sane && got.size() == picture.size();
    }
    check(sane, "damaged pictures do no harm");
    return failures != 0;
}
