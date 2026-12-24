// Exercise the actual internal stream cache, including GPU-deferred frees,
// without a disc or a test-only API in the runtime. This translation unit
// supplies d3d.cpp's symbols in place of the library's copy.
#include "d3d.cpp"

#include <volk.h>

#include <chrono>
#include <fstream>
#include <iterator>

#define REQUIRE(condition)                                                                        \
    do {                                                                                          \
        if (!(condition)) {                                                                       \
            std::fprintf(stderr, "vertex cache line %d: %s\n", __LINE__, #condition);                \
            return 1;                                                                             \
        }                                                                                         \
    } while (0)

int main() {
    using namespace qilin;
    // Texture packs (no GPU needed): damaged and refused PNG files in the
    // load folder are said in the log and leave the game's texture, without
    // stopping the worker; a good one beside them is still read, its
    // pixels as written.
    {
        namespace fs = std::filesystem;
        const fs::path dir = fs::temp_directory_path() /
                             ("qilin-pack-robustness-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        fs::create_directories(dir);
        gfx::Image good{4, 2, {}};
        for (uint8_t i = 0; i < 32; ++i) good.rgba.push_back(uint8_t(i * 7 + 1));
        const std::string name_good = host::pack_name(4, 2, 1), name_cut = host::pack_name(4, 2, 2), name_empty = host::pack_name(4, 2, 3),
                          name_huge = host::pack_name(4, 2, 4), name_zero = host::pack_name(4, 2, 5);
        REQUIRE(gfx::write_png(utf8_path(dir / name_good), good));
        std::string bytes;
        {
            std::ifstream in(dir / name_good, std::ios::binary);
            bytes.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        }
        REQUIRE(bytes.size() > 40);
        std::ofstream(dir / name_cut, std::ios::binary) << bytes.substr(0, bytes.size() - 20);  // its pixels cut short
        std::ofstream(dir / name_empty, std::ios::binary).flush();
        std::string huge = bytes, zero = bytes;  // the header's width: 16385, then 0
        huge[16] = 0, huge[17] = 0, huge[18] = 0x40, huge[19] = 0x01;
        zero[16] = zero[17] = zero[18] = zero[19] = 0;
        std::ofstream(dir / name_huge, std::ios::binary) << huge;
        std::ofstream(dir / name_zero, std::ios::binary) << zero;
        {
            host::TexturePacks packs;
            packs.configure(dir, {});
            REQUIRE(packs.update());
            for (const std::string* name : {&name_cut, &name_empty, &name_huge, &name_zero, &name_good}) {
                REQUIRE(packs.has(*name));
                REQUIRE(packs.replacement(*name, false) == nullptr);  // asked for
            }
            packs.wait_idle();
            REQUIRE(!packs.update());
            for (const std::string* name : {&name_cut, &name_empty, &name_huge, &name_zero}) REQUIRE(!packs.ready(*name));
            const auto p = packs.replacement(name_good, false);
            REQUIRE(p && p->width == 4 && p->height == 2 && p->levels == 1 && p->pixels.size() == 8);
            REQUIRE(std::memcmp(p->pixels.data(), good.rgba.data(), good.rgba.size()) == 0);
        }
        // Past the bytes kept, a replacement drawn is let go at the next
        // update, and read again for a texture that still waits for it; one
        // read but not drawn yet stays.
        {
            host::TexturePacks packs(0);
            packs.configure(dir, {});
            REQUIRE(packs.update());
            REQUIRE(!packs.replacement(name_good, false));
            packs.wait_idle();
            REQUIRE(!packs.update() && packs.ready(name_good));
            REQUIRE(!packs.update() && packs.ready(name_good));  // not drawn yet
            REQUIRE(packs.replacement(name_good, false));
            REQUIRE(!packs.update() && !packs.ready(name_good));  // let go, and asked for again
            packs.wait_idle();
            REQUIRE(!packs.update() && packs.ready(name_good));
            const auto again = packs.replacement(name_good, false);
            REQUIRE(again && std::memcmp(again->pixels.data(), good.rgba.data(), good.rgba.size()) == 0);
        }
        // Labels, a folder switched off, a size's limit, and levels for sides
        // that aren't powers of two.
        std::error_code ec;
        fs::remove_all(dir, ec);
        fs::create_directories(dir / "kitchen.off");
        gfx::Image wide{6, 4, {}};
        wide.rgba.assign(6 * 4 * 4, 0x40);
        const std::string name_wide = host::pack_name(4, 2, 6);
        REQUIRE(gfx::write_png(utf8_path(dir / (name_wide.substr(0, name_wide.size() - 4) + "_stove.png")), wide));
        REQUIRE(gfx::write_png(utf8_path(dir / "kitchen.off" / name_good), good));
        {
            host::TexturePacks packs;
            for (const uint32_t most : {0u, 3u}) {
                packs.configure(dir, {}, {.max_size = most});
                REQUIRE(packs.update() && packs.has(name_wide) && !packs.has(name_good));
                REQUIRE(!packs.replacement(name_wide, true));
                packs.wait_idle();
                REQUIRE(!packs.update());
                const auto p = packs.replacement(name_wide, true);
                REQUIRE(p && p->width == (most ? 3u : 6u) && p->height == (most ? 2u : 4u) && p->levels == (most ? 2u : 3u));
                REQUIRE(p->pixels.size() == (most ? 6u + 1u : 24u + 6u + 1u) && p->pixels.back() == 0x40404040u);
            }
        }
        // One made smaller is kept in the memory it has then, not in its file's whole picture's.
        {
            gfx::Image large{256, 256, {}};
            large.rgba.assign(256 * 256 * 4, 0x20);
            const std::string name = host::pack_name(64, 64, 8);
            REQUIRE(gfx::write_png(utf8_path(dir / name), large));
            host::TexturePacks packs;
            packs.configure(dir, {}, {.max_size = 32});
            REQUIRE(packs.update() && !packs.replacement(name, true));
            packs.wait_idle();
            REQUIRE(!packs.update());
            const auto p = packs.replacement(name, true);
            REQUIRE(p && p->width == 32 && p->pixels.size() == 1365 && p->pixels.capacity() < 2000);
        }
        // What a picture needs while it is read, by its first bytes; one that
        // needs more than may be taken is left out, and that is told once.
        {
            const auto needs = [](const std::string& file, uint64_t size, bool blocks) {
                uint8_t head[host::kPackHead]{};
                std::memcpy(head, file.data(), std::min(file.size(), sizeof head));
                return host::pack_needs(head, size, true, {.blocks = blocks});
            };
            std::string large = bytes;
            large[18] = large[22] = 0x40, large[19] = large[23] = 0;  // 16384x16384
            REQUIRE(needs(large, 0, true) == uint64_t(16384) * 16384 * 4 * 7 / 3 && needs(huge, 0, true) == 0 && needs("x", 1, true) == 0);
            std::string blocks("DDS \x7C\0\0\0\0\0\0\0\0\x10\0\0\0\x10\0\0\0\0\0\0\0\0\0\0\x0D\0\0\0", 32);  // 4096x4096, 13 levels
            blocks.resize(148), blocks[80] = 4, blocks.replace(84, 4, "DXT5");
            const uint64_t file = 22369776, texels = uint64_t(4096) * 4096 * 4 * 7 / 3;
            REQUIRE(needs(blocks, file, true) == file * 2 && needs(blocks, file, false) == file + texels);
            // (With its smaller levels cut off they are made from its texels; and BC7 is another thing to take than BC1-3.)
            REQUIRE(needs(blocks, 16777216 + 128, true) == 16777216 + 128 + texels);
            blocks.replace(84, 4, "DX10"), blocks[128] = 98;
            REQUIRE(needs(blocks, file, true) == file + texels);
            const auto pc = host::pack_reading(32768), phone = host::pack_reading(4096);
            REQUIRE(pc.together == uint64_t(768) << 20 && pc.one == uint64_t(16) << 30 && phone.together == uint64_t(256) << 20 && phone.one == uint64_t(2) << 30);
            const std::string name = host::pack_name(4, 2, 11);
            fs::create_directories(dir / "few");
            REQUIRE(gfx::write_png(utf8_path(dir / "few" / name), good));
            host::TexturePacks packs(host::TexturePacks::kKeepBytes, {1, 64});  // (it needs 74 bytes and its file's)
            packs.configure(dir / "few", {});
            REQUIRE(packs.update() && !packs.replacement(name, true) && !packs.take_left_out());
            packs.wait_idle();
            REQUIRE(!packs.update() && packs.failed(name) && packs.take_left_out() && !packs.take_left_out());
        }
        // More pixels than the header's picture has: not unpacked to their end (the
        // decoder did, up to 4 GB, and drew it). One as large as it says is read.
        {
            const fs::path from = dir / "strange";
            fs::create_directories(from);
            std::string packed("\x78\x01", 2);
            uint32_t held = 0, bits = 0;
            const auto put = [&](uint32_t code, uint32_t length) {  // (a code's highest bit first)
                while (length--) {
                    held |= (code >> length & 1) << bits;
                    if (++bits == 8) packed += char(held), held = bits = 0;
                }
            };
            put(1, 1), put(2, 2), put(0x30, 8);              // the last block, with the fixed codes: a 0,
            while (packed.size() < 90'000) put(0xC5, 8), put(0, 5);  // then 258 more, and again: 14 MB of them
            put(0, 7), put(0, 7);
            packed += std::string(4, '\0');
            const auto chunk = [](const char* kind, const std::string& data) {
                std::string s;
                for (int k = 3; k >= 0; --k) s += char(data.size() >> (8 * k));
                return s + kind + data + std::string(4, '\0');  // (its check sum isn't looked at)
            };
            const std::string name_bomb = host::pack_name(16, 16, 20), name_noise = host::pack_name(16, 16, 21), name_other = host::pack_name(16, 16, 22),
                              name_link = host::pack_name(16, 16, 23);
            std::ofstream(from / name_bomb, std::ios::binary)
                << std::string("\x89PNG\r\n\x1A\n", 8) + chunk("IHDR", std::string("\0\0\0\x10\0\0\0\x10\x08\x06\0\0\0", 13)) + chunk("IDAT", packed) + chunk("IEND", "");
            gfx::Image noise{256, 256, {}};
            for (uint32_t k = 0, r = 1; k < 256 * 256 * 4; ++k) r = r * 1664525 + 1013904223, noise.rgba.push_back(uint8_t(r >> 24));
            REQUIRE(gfx::write_png(utf8_path(from / name_noise), noise) && fs::file_size(from / name_noise) > 100'000);
            std::ofstream(from / (name_other.substr(0, name_other.size() - 4) + ".dds"), std::ios::binary) << std::string(5000, 'x');
            std::error_code no_link;
            fs::create_symlink(from / name_noise, from / name_link, no_link);  // (where the system lets one be made)
            host::TexturePacks packs;
            packs.configure(from, {});
            REQUIRE(packs.update() && !packs.has(name_link));
            for (const std::string* name : {&name_bomb, &name_noise, &name_other}) REQUIRE(!packs.replacement(*name, false));
            packs.wait_idle(), packs.update();
            REQUIRE(packs.failed(name_bomb) && packs.failed(name_other) && packs.ready(name_noise));
            REQUIRE(packs.status().front().find("1 read, 0 drawn") != std::string::npos);
            const auto p = packs.replacement(name_noise, false);
            REQUIRE(p && std::memcmp(p->pixels.data(), noise.rgba.data(), noise.rgba.size()) == 0);
            REQUIRE(packs.status().front().find("1 read, 1 drawn") != std::string::npos);

            // Every kind of PNG is taken, interlaced or not, at 70 KB and more of pixels
            // (fewer aren't looked at), very wide and very high ones too. Stored, not packed.
            const fs::path kinds = dir / "kinds";
            fs::create_directories(kinds);
            std::vector<std::string> names;
            bool looked_at = true;
            const auto add = [&](uint32_t depth, uint32_t kind, uint32_t w, uint32_t h, bool interlaced) {
                const uint32_t channels = kind == 2 ? 3 : kind == 4 ? 2 : kind == 6 ? 4 : 1;
                std::string rows;
                constexpr uint32_t start[7][4] = {{0, 0, 8, 8}, {4, 0, 8, 8}, {0, 4, 4, 8}, {2, 0, 4, 4}, {0, 2, 2, 4}, {1, 0, 2, 2}, {0, 1, 1, 2}};
                for (uint32_t pass = 0; pass < (interlaced ? 7u : 1u); ++pass) {
                    const auto [x, y, across, down] = interlaced ? std::to_array(start[pass]) : std::array<uint32_t, 4>{0, 0, 1, 1};
                    if (x >= w) continue;
                    const size_t row = (size_t((w - x + across - 1) / across) * channels * depth + 7) / 8;
                    for (uint32_t at = y; at < h; at += down) {
                        rows += '\0';
                        for (size_t k = 0; k < row; ++k) rows += char(k * 37 + at * 11);
                    }
                }
                std::string stored("\x78\x01", 2);
                for (size_t at = 0; at < rows.size(); at += 65535) {
                    const size_t n = std::min<size_t>(rows.size() - at, 65535);
                    stored += char(at + n == rows.size()), stored += char(n), stored += char(n >> 8), stored += char(~n), stored += char(~n >> 8);
                    stored.append(rows, at, n);
                }
                looked_at = looked_at && stored.size() > 65536;
                std::string head;
                for (const uint32_t side : {w, h})
                    for (int k = 3; k >= 0; --k) head += char(side >> (8 * k));
                head += char(depth), head += char(kind), head += std::string(2, '\0'), head += char(interlaced);
                names.push_back(host::pack_name(16, 16, 1000 + names.size()));
                std::ofstream(kinds / names.back(), std::ios::binary)
                    << std::string("\x89PNG\r\n\x1A\n", 8) + chunk("IHDR", head) + (kind == 3 ? chunk("PLTE", std::string(size_t(3) << depth, 'p')) : std::string()) +
                           chunk("IDAT", stored + std::string(4, '\0')) + chunk("IEND", "");
            };
            for (const auto& [kind, depths] : std::vector<std::pair<uint32_t, std::vector<uint32_t>>>{{0, {1, 2, 4, 8, 16}}, {2, {8, 16}}, {3, {1, 2, 4, 8}}, {4, {8, 16}}, {6, {8, 16}}})
                for (const uint32_t depth : depths)
                    for (const bool interlaced : {false, true}) add(depth, kind, 75 * 8 / depth + 3, 1001, interlaced), add(depth, kind, 7000 * 8 / (depth * 4) + 5, 41, interlaced);
            for (const bool interlaced : {false, true}) add(16, 6, 1, 16384, interlaced), add(16, 6, 16384, 1, interlaced), add(1, 0, 16384, 33, interlaced);
            host::TexturePacks all;
            all.configure(kinds, {});
            REQUIRE(looked_at && all.update());
            for (const std::string& name : names) REQUIRE(!all.replacement(name, false));
            all.wait_idle(), all.update();
            for (const std::string& name : names) REQUIRE(all.ready(name));
        }
        // Four readers and room for two: never more in it, and one that needs more than all of it is let in alone.
        {
            host::ReadingRoom room(100);
            std::atomic<uint64_t> inside{0}, most{0}, beside{0};
            std::vector<std::thread> readers;
            for (int r = 0; r < 4; ++r)
                readers.emplace_back([&, r] {
                    for (int k = 0; k < 200; ++k) {
                        const uint64_t need = (k + r) % 50 ? 45 : 250;
                        if (!room.enter(need)) return;
                        const uint64_t now = inside += need;
                        if (need > 100 && now != need) ++beside;
                        if (need <= 100)
                            for (uint64_t was = most; was < now && !most.compare_exchange_weak(was, now);) {}
                        inside -= need;
                        room.leave(need);
                    }
                });
            for (std::thread& reader : readers) reader.join();
            REQUIRE(most <= 100 && !beside && inside == 0);
            REQUIRE(room.enter(100));
            std::thread waits([&] { most = room.enter(1) ? 1 : 0; });
            room.close();
            waits.join();
            REQUIRE(most == 0);
        }
        // The system short of memory: a replacement drawn is let go, one not drawn yet stays.
        {
            host::TexturePacks packs;
            packs.configure(dir / "few", {});
            const std::string name = host::pack_name(4, 2, 11);
            REQUIRE(packs.update() && !packs.replacement(name, false));
            packs.wait_idle();
            packs.update(), packs.low_memory();
            REQUIRE(packs.ready(name) && packs.replacement(name, false));
            packs.low_memory();
            REQUIRE(!packs.ready(name));
            packs.wait_idle();
        }
#if defined(_WIN32)
        // Names no text can be made of, and folders too deep for a plain path: the
        // first ended the program, the second hid every file after them.
        {
            const fs::path odd = dir / "odd", whole = fs::path(L"\\\\?\\" + fs::path(odd).make_preferred().native());
            fs::path deep = whole / "a";
            for (int k = 0; k < 4; ++k) deep /= std::string(60, 'b');
            fs::create_directories(deep);
            const std::string name_deep = host::pack_name(4, 2, 9), name_after = host::pack_name(4, 2, 10);
            std::ofstream(whole / (std::wstring(L"x") + wchar_t(0xD800) + L".png")) << "x";
            fs::copy_file(dir / (name_wide.substr(0, name_wide.size() - 4) + "_stove.png"), deep / name_deep);
            fs::copy_file(dir / (name_wide.substr(0, name_wide.size() - 4) + "_stove.png"), whole / name_after);
            REQUIRE(utf8_path(fs::path(std::wstring(L"\u00e9\u20ac") + wchar_t(0xD83D) + wchar_t(0xDC7B) + wchar_t(0xDC00))) == "\xC3\xA9\xE2\x82\xAC\xF0\x9F\x91\xBB\xEF\xBF\xBD");
            {
                host::TexturePacks packs;
                packs.configure(odd, {});
                REQUIRE(packs.update() && packs.has(name_after) && packs.has(name_deep) && !packs.replacement(name_deep, false));
                packs.wait_idle();
                REQUIRE(!packs.update() && packs.replacement(name_deep, false));
            }
            fs::remove_all(whole, ec);
            // A file's path of 260 letters or more, its folder's shorter: found, and couldn't be opened.
            const fs::path folder = whole / std::string(235 - fs::path(odd).native().size(), 'c');
            fs::create_directories(folder);
            fs::copy_file(dir / (name_wide.substr(0, name_wide.size() - 4) + "_stove.png"), folder / name_deep);
            {
                host::TexturePacks packs;
                packs.configure(odd, {});
                REQUIRE(packs.update() && packs.has(name_deep) && !packs.replacement(name_deep, false));
                packs.wait_idle();
                REQUIRE(!packs.update() && packs.replacement(name_deep, false));
            }
            fs::remove_all(whole, ec);
        }
#endif
        // Dumps: what the folder has isn't wanted again, a deleted file is
        // after a reload; too many waiting are refused, not lost.
        {
            const fs::path to = dir / "dump";
            fs::create_directories(to);
            std::ofstream(to / name_good, std::ios::binary) << "edited";
            host::TexturePacks packs;
            packs.configure({}, to);
            REQUIRE(packs.update() && !packs.want_dump(name_good) && packs.want_dump(name_wide));
            fs::remove(to / name_good, ec);
            packs.reload();
            REQUIRE(packs.update() && packs.want_dump(name_good));
            bool refused = false;
            for (uint64_t k = 0; k < 4 && !refused; ++k) {
                const std::string name = host::pack_name(2048, 2048, 100 + k);
                refused = !packs.dump(name, 2048, 2048, std::vector<uint32_t>(size_t{2048} * 2048, 0xFF00FF00u));
                REQUIRE(packs.want_dump(name) == refused);
            }
            packs.wait_idle();
            REQUIRE(packs.dump_room(size_t{64} << 20) && !packs.take_unsaved());
            // What can't be saved is told once for each look: a file that can't be made, then a folder.
            fs::create_directories(to / name_wide);
            REQUIRE(packs.dump(name_wide, 1, 1, {0u}));
            packs.wait_idle();
            REQUIRE(packs.take_unsaved() && !packs.take_unsaved());
            std::ofstream(dir / "taken") << "a file";
            packs.configure({}, dir / "taken" / "dump");
            REQUIRE(packs.update() && !packs.dumping() && packs.take_unsaved() && !packs.take_unsaved());
        }
        fs::remove_all(dir, ec);
    }
    // DDS replacements: blocks as they are where the GPU takes them, decoded
    // where it doesn't, their own levels kept; BGRA put in order; others refused.
    {
        const auto dds = [](uint32_t w, uint32_t h, uint32_t levels, const char* fourcc, const std::string& data) {
            std::string file(128, '\0');
            const auto put = [&](size_t at, uint32_t v) { std::memcpy(file.data() + at, &v, 4); };
            std::memcpy(file.data(), "DDS ", 4);
            put(4, 124), put(12, h), put(16, w), put(28, levels), put(76, 32);
            if (fourcc) put(80, 4), std::memcpy(file.data() + 84, fourcc, 4);
            else put(80, 0x41), put(88, 32), put(92, 0xFF0000), put(96, 0xFF00), put(100, 0xFF), put(104, 0xFF000000u);
            return file + data;
        };
        const std::string red("\x00\xF8\x00\x00\x00\x00\x00\x00", 8);  // a DXT1 block, all of its first colour
        const std::string two = dds(8, 4, 2, "DXT1", red + red + red);
        host::PackImage p;
        std::string error;
        REQUIRE(host::load_dds(two, true, {.blocks = true}, p, error) && p.blocks == gfx::Blocks::Bc1 && p.levels == 2 && p.block_data.size() == 24);
        REQUIRE(host::load_dds(two, false, {.blocks = true}, p, error) && p.levels == 1 && p.block_data.size() == 16);
        REQUIRE(host::load_dds(two, true, {}, p, error) && p.blocks == gfx::Blocks::None && p.levels == 2 && p.pixels.size() == 32 + 8);
        REQUIRE(p.pixels.front() == 0xFF0000FFu && p.pixels.back() == 0xFF0000FFu);
        REQUIRE(host::load_dds(two, true, {.max_size = 4, .blocks = true}, p, error) && p.width == 4 && p.height == 2 && p.levels == 1 && p.block_data.size() == 8);
        // One level only: the rest made. A side that isn't a multiple of four.
        REQUIRE(host::load_dds(dds(6, 3, 1, "DXT1", red + red), true, {.blocks = true}, p, error) && p.levels == 3 && p.pixels.size() == 18 + 3 + 1);
        REQUIRE(host::load_dds(dds(1, 1, 0, nullptr, std::string("\x01\x02\x03\x04", 4)), true, {}, p, error) && p.pixels.size() == 1 && p.pixels[0] == 0x04010203u);
        REQUIRE(!host::load_dds(dds(8, 4, 1, "DXT1", red), true, {}, p, error) && error.find("cut short") != std::string::npos);
        REQUIRE(!host::load_dds(dds(4, 4, 1, "ATI2", red + red), true, {}, p, error) && error.find("ATI2") != std::string::npos);
        REQUIRE(!host::load_dds("not a picture", true, {}, p, error) && !error.empty());
    }
    // BC7: a DDS file's blocks as they are where the GPU takes them (its own
    // answer, not BC1-3's), decoded where it doesn't. A block of mode 6, both
    // its ends the same: 255 with the shared bit set, one plain colour.
    {
        std::string file(148 + 16, '\0');
        const auto put = [&](size_t at, uint32_t v) { std::memcpy(file.data() + at, &v, 4); };
        std::memcpy(file.data(), "DDS ", 4);
        put(4, 124), put(12, 4), put(16, 4), put(28, 1), put(76, 32), put(80, 4);
        std::memcpy(file.data() + 84, "DX10", 4);
        put(128, 98), put(132, 3), put(140, 1);
        // Mode 6's seven bits, then red 127 127, green 0 0, blue 0 0, alpha 127 127, and the two low bits.
        const uint64_t low = uint64_t(0x40) | uint64_t(0x3FFF) << 7 | uint64_t(0x7F) << 49 | uint64_t(0x7F) << 56 | uint64_t(1) << 63;
        std::memcpy(file.data() + 148, &low, 8);
        file[156] = 1;
        host::PackImage p;
        std::string error;
        REQUIRE(host::load_dds(file, false, {.blocks = true, .bc7 = true}, p, error) && p.blocks == gfx::Blocks::Bc7 && p.block_data.size() == 16);
        REQUIRE(host::load_dds(file, false, {.blocks = true}, p, error) && p.blocks == gfx::Blocks::None && p.pixels.size() == 16);
        REQUIRE(p.pixels.front() == 0xFF0101FFu && p.pixels.back() == 0xFF0101FFu);
        REQUIRE(host::load_dds(file, true, {.bc7 = true}, p, error) && p.blocks == gfx::Blocks::None && p.levels == 3 && p.pixels.size() == 21);
        // Dumping switched on: the replacements read stay read. A small
        // pack is read before it's asked for.
        namespace fs = std::filesystem;
        const fs::path dir = fs::temp_directory_path() /
                             ("qilin-pack-bc7-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        fs::create_directories(dir / "load");
        std::string name = host::pack_name(4, 4, 9);
        std::ofstream(dir / "load" / (name.substr(0, name.size() - 4) + ".dds"), std::ios::binary) << file;
        {
            host::TexturePacks packs;
            packs.configure(dir / "load", {}, {.bc7 = true});
            REQUIRE(packs.update() && !packs.update());  // (asks for it, unasked)
            packs.wait_idle();
            REQUIRE(!packs.update() && packs.ready(name));
            const uint64_t pictures = packs.pictures(), generation = packs.generation();
            packs.configure(dir / "load", dir / "dump", {.bc7 = true});
            REQUIRE(packs.update() && packs.ready(name) && packs.pictures() == pictures && packs.generation() != generation);
            packs.reload();
            REQUIRE(packs.update() && !packs.ready(name) && packs.pictures() != pictures);
            packs.wait_idle();
        }
        std::error_code ec;
        fs::remove_all(dir, ec);
    }
    // Vertex runs seen once: a candidate until a later frame within sixteen;
    // more than the table holds only lose the oldest. The runs' index finds
    // every run left after others are erased.
    {
        host::Device::RunCandidates seen;
        REQUIRE(!seen.again(77, 5) && !seen.again(77, 5) && seen.waiting(5) == 1 && seen.again(77, 6) && seen.waiting(6) == 0);
        REQUIRE(!seen.again(77, 7) && !seen.again(77, 40) && seen.again(77, 41));
        const auto key = [](uint64_t k) { return (k + 1) * 0x9E3779B97F4A7C15ull; };
        for (uint64_t k = 0; k < 200000; ++k) (void)seen.again(key(k), 100);
        REQUIRE(seen.waiting(100) <= 65536 && !seen.again(key(200001), 101) && seen.again(key(200001), 102));
        host::Device::RunIndex index;
        std::vector<host::Device::VertexRun> runs(3000);
        for (size_t k = 0; k < runs.size(); ++k) index.add(key(k), &runs[k]);
        for (size_t k = 0; k < runs.size(); k += 3) index.erase(key(k));
        index.erase(key(5000));  // not there
        for (size_t k = 0; k < runs.size(); ++k) REQUIRE(index.find(key(k)) == (k % 3 ? &runs[k] : nullptr));
        REQUIRE(index.used == 2000);
    }
    // The rate the clock keeps, with and without a limit.
    {
        using Rate = platform::Settings::FrameRate;
        REQUIRE(host::clock_rate(Rate::Display, true, 144, 0) == 0 && host::clock_rate(Rate::Display, false, 144, 0) == 144);
        REQUIRE(host::clock_rate(Rate::Display, true, 144, 144) == 0 && host::clock_rate(Rate::Display, true, 144, 100) == 100);
        REQUIRE(host::clock_rate(Rate::Unlimited, false, 60, 0) == 0 && host::clock_rate(Rate::Unlimited, false, 60, 200) == 200);
        REQUIRE(host::clock_rate(Rate::Sixty, false, 144, 30) == 30 && host::clock_rate(Rate::Sixty, false, 50, 60) == 50);
        // Which limit holds: the smallest, the battery's only on it, and none ever at the console's rate.
        platform::Settings s;
        s.frame_rate = Rate::Display;
        REQUIRE(host::limit_now(s, false, true, false) == 0 && host::limit_now(s, true, false, true) == 60);
        s.frame_limit = 120, s.unfocused_limit = 60, s.battery_limit = 40;
        REQUIRE(host::limit_now(s, true, false, false) == 120 && host::limit_now(s, false, false, false) == 60 && host::limit_now(s, false, true, false) == 40);
        REQUIRE(host::limit_now(s, true, false, true) == 60 && host::limit_now(s, true, true, true) == 40);  // paused: 60, or a lower one
        s.frame_rate = Rate::Sixty;
        REQUIRE(host::limit_now(s, true, false, false) == 0 && host::limit_now(s, true, true, false) == 40);
        s.frame_rate = Rate::Original;
        REQUIRE(host::limit_now(s, false, true, false) == 0 && host::limit_now(s, true, false, true) == 0);
    }
    // A run converted at once is bit for bit each vertex converted alone:
    // floats of every size, both colour orders, the signed and packed kinds.
    {
        std::vector<uint8_t> bytes(64 * 7);
        for (size_t i = 0; i < bytes.size(); ++i) bytes[i] = uint8_t(i * 37 + 11);
        for (uint32_t format : {0x12u, 0x22u, 0x32u, 0x42u, 0x72u, 0x40u, 0x30u, 0x44u, 0x21u, 0x31u, 0x41u, 0x15u, 0x35u, 0x25u, 0x16u}) {
            const uint32_t stride = 28, count = 13;
            std::vector<float> run(count * 4, -7.0f), one(4);
            host::convert_attribute_run(bytes.data() + 3, stride, count, format, run.data());
            for (uint32_t i = 0; i < count; ++i) {
                host::convert_attribute(bytes.data() + 3 + i * stride, format, one.data());
                REQUIRE(std::memcmp(one.data(), &run[i * 4], 16) == 0);
            }
        }
    }
    // The draws taken for projections on the floor (no GPU needed): the
    // state 0x644F0 sets with either of 0x64820's pixel shaders, and
    // nothing that differs from it in one thing.
    {
        gfx::DrawCmd cmd;
        cmd.depth_test = cmd.blend = true, cmd.depth_compare = gfx::Compare::LessEqual;
        gfx::nv2a::CombinerSetup cs{};
        cs.texture_modes = 1, cs.rgb_inputs[0] = 0xC8C40000, cs.alpha_inputs[0] = 0xD8D41010;
        REQUIRE(host::is_floor_projection(4, cmd, cs));
        auto pool = cs;
        pool.texture_modes = 1 | 5 << 5;  // texkill t1
        REQUIRE(host::is_floor_projection(4, cmd, pool));
        for (const int32_t zbias : {0, 1, 8, -4}) REQUIRE(!host::is_floor_projection(zbias, cmd, cs));
        for (int k = 0; k < 7; ++k) {
            auto other = cmd;
            auto ocs = cs;
            if (k == 0) other.depth_test = false;
            if (k == 1) other.depth_write = true;
            if (k == 2) other.blend = false;
            if (k == 3) other.depth_compare = gfx::Compare::Equal;
            if (k == 4) ocs.texture_modes = 1 | 1 << 5;
            if (k == 5) ocs.rgb_inputs[0] = 0xC4C80000;
            if (k == 6) ocs.alpha_inputs[0] = 0;
            REQUIRE(!host::is_floor_projection(4, other, ocs));
        }
        // Without QILIN_FLOOR_PROJECTIONS one is drawn as it is.
        if (!std::getenv("QILIN_FLOOR_PROJECTIONS")) {
            gfx::DrawCmd shown = cmd;
            REQUIRE(host::show_floor_projection(shown) && shown.depth_test && shown.blend && shown.write_mask == 0xF && !shown.fs_code);
        }
    }
    // A projected picture's floor cut to the triangles it can touch
    // (floor_cut.hpp): none is left out that has a point in the picture,
    // before the light or behind it, and those left are few and in order.
    {
        uint32_t seed = 1;
        const auto random = [&](float lo, float hi) {
            seed = seed * 1664525u + 1013904223u;
            return lo + (hi - lo) * float(seed >> 8) / float(1u << 24);
        };
        constexpr uint32_t kTriangles = 1001, kStride = 28;  // (not a whole number of boxes, nor of fours of them)
        std::vector<uint8_t> bytes(size_t(kTriangles) * 3 * kStride);
        for (uint32_t n = 0; n < kTriangles; ++n) {
            const float x = float(n % 40) * 10 - 200, z = float(n / 40) * 16 - 200;
            for (uint32_t k = 0; k < 3; ++k) {
                const float p[3] = {x + random(-8, 8), random(-2, 2), z + random(-8, 8)};
                std::memcpy(&bytes[size_t(3 * n + k) * kStride], p, sizeof p);
            }
        }
        host::floor_cut::Floor floor;
        host::floor_cut::take_floor(bytes.data(), kStride, kTriangles * 3, floor);
        std::vector<uint16_t> left;
        for (uint32_t round = 0; round < 40; ++round) {
            // From above the floor, or (every fourth) with the light's plane
            // through it: q both signs, and by turns the whole matrix's sign.
            const float size = random(0.01f, 0.05f), at_x = random(-150, 150), at_z = random(-150, 150), tilt = round % 4 ? 0.0f : random(0.01f, 0.03f);
            const float sign = round % 2 ? -1.0f : 1.0f, reach = round % 3 ? 0.05f : 0.3f;
            float m[16] = {size, 0, 0, 0.5f - size * at_x, 0, 0, size, 0.5f - size * at_z, 0, 0, 0, 0, tilt, 0, 0, 1};
            for (float& f : m) f *= sign;
            host::floor_cut::touched(floor, m, reach, left);
            REQUIRE(left.size() % 3 == 0 && (tilt != 0 || (!left.empty() && left.size() < kTriangles * 3 / 2)));
            std::vector<bool> kept(kTriangles);
            for (size_t k = 0; k < left.size(); k += 3) {
                REQUIRE(left[k] % 3 == 0 && left[k + 1] == left[k] + 1 && left[k + 2] == left[k] + 2 && (!k || left[k] > left[k - 3]));
                kept[left[k] / 3] = true;
            }
            for (uint32_t n = 0; n < kTriangles; ++n) {
                if (kept[n]) continue;
                for (uint32_t i = 0; i <= 8; ++i)
                    for (uint32_t j = 0; i + j <= 8; ++j) {
                        const float w[3] = {float(i) / 8, float(j) / 8, float(8 - i - j) / 8};
                        float t[4] = {};
                        for (uint32_t k = 0; k < 3; ++k) {
                            float p[3];
                            std::memcpy(p, &bytes[size_t(3 * n + k) * kStride], sizeof p);
                            for (uint32_t row = 0; row < 4; ++row) t[row] += w[k] * (p[0] * m[4 * row] + p[1] * m[4 * row + 1] + p[2] * m[4 * row + 2] + m[4 * row + 3]);
                        }
                        const float s = t[0] / t[3], u = t[1] / t[3];
                        REQUIRE(!(s >= -reach && s <= 1 + reach && u >= -reach && u <= 1 + reach));
                    }
            }
        }
        // The matrix found in the program: 0x64820's four dp4 oT0 of v0.
        gfx::vsh::Program p;
        for (uint8_t k = 0; k < 4; ++k) {
            gfx::vsh::Instruction in;
            in.mac = gfx::vsh::Mac::Dp4, in.a.kind = gfx::vsh::Src::Input, in.b.kind = gfx::vsh::Src::Const;
            in.constant = uint8_t(102 + k), in.out_mask = uint8_t(8 >> k), in.out_address = gfx::vsh::kT0;
            p.code.push_back(in);
        }
        REQUIRE(host::picture_matrix_of(p) == 102);
        std::swap(p.code[1], p.code[3]);
        REQUIRE(host::picture_matrix_of(p) == 102);
        for (int k = 0; k < 5; ++k) {
            auto other = p;
            if (k == 0) other.code[2].constant = 110;
            if (k == 1) other.code[2].a.index = 1;
            if (k == 2) other.code[2].a.swizzle[3] = 2;
            if (k == 3) other.code.pop_back();
            if (k == 4) other.code[2].relative = true;
            REQUIRE(host::picture_matrix_of(other) == -1);
        }
        // How far past the picture a shader draws: known for the game's own
        // with its empty border, and for the softened one.
        gfx::DrawCmd cmd;
        std::vector<float> uniforms(gfx::nv2a::kFsUniformVec4s * 4);
        uniforms[gfx::nv2a::kFsAlphaRef * 4 + 2] = 0.05f;
        cmd.floor_projection = true, cmd.fs_uniforms = uniforms.data();
        cmd.samplers[0].u = cmd.samplers[0].v = gfx::Address::Border;
        gfx::nv2a::CombinerSetup cs{};
        cs.texture_dims[0] = 2, cs.combiner_count = 0x11101, cs.alpha_outputs[0] = 0xC0, cs.final_abcd = 0xC, cs.final_efgh = 0x1C80, cs.alpha_func = 0x204;
        host::Device::CachedTexture texture;
        texture.width = texture.height = 64;
        host::StageBinding binding;
        binding.t[0] = &texture;
        REQUIRE(host::picture_reach(cmd, cs, binding, 1) > 0 && host::picture_reach(cmd, cs, binding, 16) < 0);
        for (int k = 0; k < 7; ++k) {
            auto other = cmd;
            auto ocs = cs;
            auto bound = binding;
            if (k == 0) other.samplers[0].u = gfx::Address::Wrap;
            if (k == 1) other.samplers[0].border = 0xFF000000;
            if (k == 2) other.samplers[0].mipmaps = true;
            if (k == 3) ocs.alpha_func = 0;
            if (k == 4) other.floor_projection = false;
            if (k == 5) bound.t[0] = nullptr;
            if (k == 6) ocs.final_efgh = 0;
            REQUIRE(host::picture_reach(other, ocs, bound, 1) < 0);
        }
        // A clamped one only while its edges are known to be empty.
        auto clamped = cmd;
        clamped.samplers[0].u = clamped.samplers[0].v = gfx::Address::Clamp;
        REQUIRE(host::picture_reach(clamped, cs, binding, 1) < 0);
        texture.empty_edges = true;
        REQUIRE(host::picture_reach(clamped, cs, binding, 1) > 0 && host::picture_reach(clamped, cs, binding, 16) < 0);
        clamped.samplers[0].v = gfx::Address::Wrap;
        REQUIRE(host::picture_reach(clamped, cs, binding, 1) < 0);
        cs.shadow = gfx::nv2a::kShadowSoft;
        REQUIRE(host::picture_reach(cmd, cs, binding, 16) > 0.15f);
        // Which it is while what is drawn stays off them, before the eye.
        const float m[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 1, 0};  // w = z
        const float half[2] = {320, -240}, middle[2] = {320, 240};
        host::Floats at = {-1.9f, -1.9f, 2, 1, 1.9f, 0, 2, 1, 0, 1.9f, 2, 1};
        gfx::Rect covers;
        REQUIRE(host::stays_inside(m, half, middle, at, 3, 640, 480, covers) && !host::stays_inside(m, half, middle, at, 4, 640, 480, covers));
        // x from 16 to 624, y from 12 to 468 and a texel round it.
        REQUIRE(covers.x == 15 && covers.y == 11 && covers.x + int(covers.w) >= 625 && covers.x + int(covers.w) <= 626 && covers.y + int(covers.h) >= 469 && covers.y + int(covers.h) <= 470);
        for (const float x : {2.0f, -2.0f, 1.99f, 5.0f, NAN, INFINITY})
            for (const size_t axis : {0, 1}) {
                auto other = at;
                other[8 + axis] = x;
                REQUIRE(!host::stays_inside(m, half, middle, other, 3, 640, 480, covers));
            }
        for (const float z : {0.0f, -2.0f}) {
            auto other = at;
            other[6] = z;
            REQUIRE(!host::stays_inside(m, half, middle, other, 3, 640, 480, covers));
        }
    }
    // A capture's first frames are left alone, the others' targets read.
    {
        host::Capture capture;
        REQUIRE(!capture.quiet(100));  // none being made
        capture.log = stderr, capture.until = 100 + host::kCaptureFrames;
        for (uint32_t k = 0; k < host::kCaptureFrames; ++k) REQUIRE(capture.quiet(100 + k) == (k < host::kQuietFrames));
        capture.log = nullptr;
    }
    host::Device d;
    gfx::Config config;
    config.width = 64; config.height = 48; config.validation = true;
    std::string error;
    d.renderer = gfx::Renderer::create(config, &error);
    if (!d.renderer) {
        std::printf("Vertex cache test skipped: %s\n", error.c_str());
        const char* required = std::getenv("QILIN_REQUIRE_VULKAN");
        return required && std::string(required) == "1" ? 1 : 77;
    }
    auto ram = std::make_unique<uint8_t[]>(16u << 20);
    rt::Context c{};
    c.mem = ram.get(); c.mem_size = 16u << 20;
    rt::g_ram_aliases = false;
    // A shader object's slots by stream; made again when its words change
    // where it stands (D3D writes one object over for every FVF).
    host::g_device_storage = 0xE00000;
    const uint32_t shader = 0xE10000, slot_words = shader + 0x14;
    host::st(c, host::g_device_storage + host::device_offset(host::kDevVertexShader), shader);
    const auto slot = [&](uint32_t n, uint32_t from, uint32_t offset, uint32_t format) {
        host::st(c, slot_words + 16 * n, from), host::st(c, slot_words + 16 * n + 4, offset), host::st(c, slot_words + 16 * n + 8, format);
    };
    for (uint32_t n = 0; n < 16; ++n) slot(n, 0, 0, 2);
    slot(0, 0, 0, 0x32), slot(3, 1, 4, 0x40), slot(9, 0, 16, 0x22);
    {
        const host::VertexLayout& l = host::vertex_layout(c, "test");
        REQUIRE(l.used == 3 && l.streams[0].slots == (1u | 1u << 9) && l.streams[1].slots == 1u << 3);
        REQUIRE(l.streams[0].lo == 0 && l.streams[0].hi == 24 && l.streams[1].lo == 4 && l.streams[1].hi == 8);
        const uint64_t hash = l.streams[0].hash, other = l.streams[1].hash;
        slot(9, 0, 16, 0x32);
        const host::VertexLayout& again = host::vertex_layout(c, "test");
        REQUIRE(again.streams[0].hi == 28 && again.streams[0].hash != hash && again.streams[1].hash == other);
    }
    slot(3, 0, 0, 2), slot(9, 0, 0, 2);
    slot(0, 0, 0, 0x42);  // FLOAT4 positions
    const host::VertexLayout layout = host::vertex_layout(c, "test");
    REQUIRE(layout.used == 1 && layout.slots[0].bytes == 16);
    // A vertex program's hash is its words' whether hashed or found among
    // those hashed before, and follows every load that changes them.
    {
        for (uint32_t i = 0; i < 6; ++i)
            for (uint32_t k = 0; k < 4; ++k) d.vs_program[10 + i][k] = (i * 4 + k + 1) * 0x01234566u & ~1u;
        d.vs_program[15][3] |= 1;  // the final instruction
        const auto hashed = [&] {
            std::vector<uint32_t> words;
            host::program_words(d, 10, host::program_length(d, 10), words);
            return host::hash_bytes(reinterpret_cast<const uint8_t*>(words.data()), words.size() * 4);
        };
        REQUIRE(host::program_length(d, 10) == 6);
        ++d.vs_program_writes;
        const uint64_t first = host::program_hash(d, 10);
        REQUIRE(first == hashed());
        for (const uint32_t word : {0u, 5u, 23u}) {
            d.vs_program[10 + word / 4][word % 4] ^= 0x100, ++d.vs_program_writes;
            REQUIRE(host::program_hash(d, 10) == hashed() && hashed() != first);
            d.vs_program[10 + word / 4][word % 4] ^= 0x100, ++d.vs_program_writes;
            REQUIRE(host::program_hash(d, 10) == first);
        }
        d.vs_program[12][3] |= 1, ++d.vs_program_writes;  // ends sooner
        REQUIRE(host::program_length(d, 10) == 3 && host::program_hash(d, 10) == hashed());
    }
    // The translations kept: found by all they were made from, the one
    // unused longest given up.
    {
        auto cache = std::make_unique<host::StateCache>();
        host::StateWords words;
        std::memset(&words, 0, sizeof words);
        std::array<uint8_t, host::kStateTablesBytes> tables{};
        REQUIRE(!cache->find(words, tables.data()));
        for (uint32_t k = 0; k < 9; ++k) {
            words.prim = k + 1;
            host::StateCache::Entry& e = cache->oldest();
            REQUIRE(e.valid == (k == 8) && (k < 8 || e.in.words.prim == 1));
            e.valid = true, e.used = k + 1, e.in.words = words;
            std::memcpy(e.in.tables, tables.data(), tables.size());
            cache->last = size_t(&e - cache->entries.data());
            REQUIRE(cache->find(words, tables.data()) == &e);
        }
        words.prim = 3;
        REQUIRE(cache->find(words, tables.data()) && cache->find(words, tables.data())->in.words.prim == 3);
        tables.back() = 1;
        REQUIRE(!cache->find(words, tables.data()));
        tables.back() = 0, words.program[1] = 1;
        REQUIRE(!cache->find(words, tables.data()));
    }
    // Memory made ready: what is taken holds its block, none is given twice,
    // and what is left goes when it is dropped. A texture's first copy lies
    // there, a later one in memory of its own.
    {
        host::ReadyBytes ready;
        REQUIRE(!ready.take(100));
        ready.ask();
        for (int k = 0; k < 2000 && ready.ready() < host::ReadyBytes::kBlocks; ++k) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        REQUIRE(ready.ready() == host::ReadyBytes::kBlocks && !ready.take(host::ReadyBytes::kBlock));
        std::vector<uint8_t> a(700001, 0x11), b(700001, 0x22);
        host::Device::SharedBytes one, two;
        one.assign(a.data(), a.data() + a.size(), &ready), two.assign(b.data(), b.data() + b.size(), &ready);
        REQUIRE(ready.ready() == host::ReadyBytes::kBlocks - 1 && one.size() == a.size() && two.data() == one.data() + 700032);
        const auto read_still = one.bytes;
        one.assign(b.data(), b.data() + b.size(), &ready);
        REQUIRE(std::memcmp(read_still.get(), a.data(), a.size()) == 0 && std::memcmp(one.data(), b.data(), b.size()) == 0 && one.bytes.use_count() == 1);
        const uint8_t* const own = one.data();
        one.assign(a.data(), a.data() + a.size(), &ready);
        REQUIRE(one.data() == own && std::memcmp(own, a.data(), a.size()) == 0);
        for (int k = 0; k < 2000 && ready.drop(); ++k) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        REQUIRE(ready.ready() == 0 && !ready.take(100) && std::memcmp(two.data(), b.data(), b.size()) == 0);
    }
    auto stream = [&](uint32_t at, uint32_t count) {
        host::Vertices vertices;
        return host::stream_from_arena(c, d, layout, 0, at, at, 16, count, vertices);
    };
    // A run takes room in the arena only when it's drawn again in a later
    // frame than its first: before that it's converted for its draw alone.
    const uint32_t live_at = 0x1000;
    d.swaps = 0;
    REQUIRE(!stream(live_at, 256));
    REQUIRE(!stream(live_at, 256));  // again in the same frame: still not kept
    d.swaps = 1;
    {
        // From the arena, the guest's positions come with it (issue_draw
        // places flat draws by them: the floats left in `attr` are another draw's).
        host::Vertices vertices;
        REQUIRE(host::stream_from_arena(c, d, layout, 0, live_at, live_at, 16, 256, vertices));
        REQUIRE(vertices.arena[0] != gfx::DrawCmd::kNoArena && vertices.positions == ram.get() + live_at);
        REQUIRE(vertices.position_stride == 16 && vertices.position_format == 0x42);
    }
    REQUIRE(d.runs_admitted == 1 && d.runs_turned_away == 2);
    // Fill the real arena with distinct cached runs, as dynamic meshes do,
    // each seen once in an earlier frame; and small runs, seen once too.
    // 1,024 vertices each, overlapping in guest memory: more than the
    // largest arena (1,048,576 vertices) holds.
    const uint32_t small_at = 12u << 20;
    for (uint32_t a = 0x2000; a < (12u << 20); a += 4096) {
        REQUIRE(!stream(a, 1024));
        REQUIRE(!stream(a, 16));
    }
    for (uint32_t draw = 0; draw < 1024; ++draw) REQUIRE(!stream(small_at + draw * 256, 16));
    d.swaps = 2;
    uint32_t at = 0x2000;
    for (; at < (12u << 20) && stream(at, 1024); at += 4096) {}
    REQUIRE(at < (12u << 20) && d.vertex_runs.size() >= 100);
    // What the large runs leave, filled with small ones.
    for (uint32_t a = 0x2000; a < (12u << 20) && stream(a, 16); a += 4096) {}
    for (uint32_t frame = 3; frame < 7; ++frame) {
        d.swaps = frame;
        // A live cached run still works when the arena has no free space.
        REQUIRE(stream(live_at, 256));
        const auto before = d.vertex_pressure_sweeps;
        for (uint32_t draw = 0; draw < 1024; ++draw) {
            REQUIRE(!stream(small_at + draw * 256, 16));
        }
        const auto sweeps = d.vertex_pressure_sweeps - before;
        if (sweeps > 1) {
            std::fprintf(stderr, "vertex cache: %llu full-cache sweeps in one frame\n", static_cast<unsigned long long>(sweeps));
            return 1;
        }
    }
    // By now the idle runs have been freed, but their space must remain
    // unavailable until the GPU submission retires. It is reusable afterwards.
    (void)d.renderer->read_back_buffer();  // submit and wait for its fence
    ++d.swaps;
    REQUIRE(stream(small_at, 16));
    REQUIRE(stream(live_at, 256));
    // Buffers read from the disc: every run of one, from its first draw on,
    // is a part of one conversion of it, and the stream drawn beside it has
    // the same vertices in its own attribute; anew after a lock, and with
    // room of its own while it is written.
    {
        slot(3, 1, 0, 0x40);
        const uint32_t ram_size = std::exchange(rt::g_ram_size, 16u << 20);
        const host::VertexLayout two = host::vertex_layout(c, "test");
        REQUIRE(two.used == 3);
        const uint32_t a = 0x400000, b = a + 1000 * 16, end = b + 1000 * 4, table = host::g_stream_table;
        host::g_stream_table = 0xE20000;
        for (uint32_t i = 0; i < 4000; ++i) {
            const float f = float(i) * 0.5f;
            std::memcpy(ram.get() + a + i * 4, &f, 4), ram[b + i] = uint8_t(i * 7);
        }
        const auto vb = [&](uint32_t s, uint32_t header, uint32_t data, uint32_t stride) {
            host::st(c, header + 4, data);
            host::st(c, 0xE20000 + 12 * s, stride), host::st(c, 0xE20000 + 12 * s + 4, 0), host::st(c, 0xE20000 + 12 * s + 8, header);
            d.track.buffers[data].loaded = true;
        };
        vb(0, 0xE30000, a, 16), vb(1, 0xE30010, b, 4);
        d.track.loaded = {a, b, end};
        const auto draw = [&](uint32_t first, uint32_t count) {
            host::Vertices v;
            const bool kept = host::stream_from_arena(c, d, two, 0, a, a + first * 16, 16, count, v) &&
                              host::stream_from_arena(c, d, two, 1, b, b + first * 4, 4, count, v);
            for (uint32_t i = 0; kept && i < count; ++i) {
                std::array<float, 4> p, q;
                host::convert_attribute(ram.get() + a + (first + i) * 16, 0x42, p.data());
                host::convert_attribute(ram.get() + b + (first + i) * 4, 0x40, q.data());
                if (std::memcmp(d.renderer->arena_attribute(0, v.arena[0] + i), p.data(), 16) != 0 ||
                    std::memcmp(d.renderer->arena_attribute(3, v.arena[3] + i), q.data(), 16) != 0) return UINT32_MAX;
            }
            return kept ? v.arena[0] == v.arena[3] ? v.arena[0] : UINT32_MAX - 1 : UINT32_MAX - 2;
        };
        const uint32_t kept_at = draw(100, 50);
        REQUIRE(kept_at < UINT32_MAX - 2 && draw(0, 1000) == kept_at - 100 && draw(120, 300) == kept_at + 20);
        REQUIRE(d.whole_buffers.size() == 2);
        for (const auto& [k, w] : d.whole_buffers) REQUIRE(w.count == 1000 && w.runs == 3 && w.room.use_count() == 2);
        // A lock: written, registered no more, compared as any other.
        ram[a + 100 * 16 + 3] ^= 0x40;
        d.track.buffers[a].gen = ++d.track.gen, d.track.buffers[a].loaded = false;
        ++d.swaps;
        REQUIRE(draw(100, 50) == UINT32_MAX - 1);  // (the right vertices, no longer side by side)
        // Read from the disc again: converted again.
        ram[a + 100 * 16 + 7] ^= 0x40;
        d.track.buffers[a].gen = ++d.track.gen, d.track.buffers[a].loaded = true;
        REQUIRE(draw(100, 50) == UINT32_MAX - 1 && draw(0, 1000) == UINT32_MAX - 1);
        // Not drawn for long: their room is given back, and they go.
        d.swaps += 8;
        host::sweep_vertex_runs(d, 2);
        REQUIRE(d.whole_buffers.empty());
        d.track.loaded.clear(), host::g_stream_table = table, rt::g_ram_size = ram_size;
        slot(3, 0, 0, 2);
    }
    // Textures not drawn for long are dropped once their memory holds
    // something else, or were read through a palette; the others stay.
    {
        const auto add = [&](uint64_t key, uint32_t data, uint32_t used, bool palettized) {
            host::Device::CachedTexture& e = host::cached_texture(d, key);
            gfx::TextureData t;
            t.width = t.height = 4, t.rgba.assign(64, 0x80);
            e.id = d.renderer->give_texture(0, std::move(t));
            e.texels.assign(ram.get() + data, ram.get() + data + 64);
            e.sample = host::sample_bytes(e.texels.data(), 64);
            e.data = data, e.used = used, e.palettized = palettized;
            return e.id != 0;
        };
        d.swaps = 5000;
        REQUIRE(add(1, 0xD00000, 0, false) && add(2, 0xD10000, 0, false) && add(3, 0xD20000, 4000, false) && add(4, 0xD30000, 0, true));
        std::memset(ram.get() + 0xD10000, 0x55, 64);  // 2's and 3's memory used for something else
        std::memset(ram.get() + 0xD20000, 0x55, 64);
        for (int swap = 0; swap < 64; ++swap) host::sweep_textures(ram.get(), d);
        REQUIRE(d.textures.contains(1) && !d.textures.contains(2) && d.textures.contains(3) && !d.textures.contains(4));
        REQUIRE(d.textures_dropped > 0 && host::cached_texture(d, 2).id == 0);  // made anew, not found through the small cache
    }
    // A replacement the GPU has no room for: the game's own is drawn until
    // there is, without its file being read again meanwhile.
    {
        namespace fs = std::filesystem;
        const uint64_t was_full = d.pack_full;
        const auto word = [&](uint32_t where, uint32_t v) { std::memcpy(ram.get() + where, &v, 4); };
        const uint32_t texture = 0x900, data = 0xD40000;
        word(texture + 4, data), word(texture + 12, 0x06u << 8 | 0x20u | 1u << 16 | 2u << 20 | 2u << 24 | 0x9), word(texture + 16, 0);  // 4x4, A8R8G8B8
        std::memset(ram.get() + data, 0x33, 64);
        const std::string name = host::pack_name(4, 4, host::pack_key(host::pack_bytes_hash(ram.get() + data, 64), 0x02210629u | 0x9, 0, 0));
        const fs::path dir = fs::temp_directory_path() / ("qilin-pack-room-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        fs::create_directories(dir);
        gfx::Image large{16, 16, std::vector<uint8_t>(16 * 16 * 4, 0x77)};
        REQUIRE(gfx::write_png(utf8_path(dir / name), large));
        d.packs.configure(dir, {});
        REQUIRE(d.packs.update() && d.packs.has(name));
        const auto draw = [&](uint64_t room) {
            ++d.swaps, d.pack_bytes = 0, d.pack_room = room, d.pack_looked = d.swaps;
            return host::stage_texture(c, d, "test", texture, 0);
        };
        REQUIRE(draw(UINT64_MAX)->width == 4);  // (asked for)
        d.packs.wait_idle(), d.packs.update();
        REQUIRE(draw(1000)->width == 4 && d.pack_full == d.packs.generation() && d.pack_full != was_full);
        const uint32_t taken = d.packs.replaced();
        REQUIRE(draw(1000)->width == 4 && draw(0)->width == 4 && d.packs.replaced() == taken);
        REQUIRE(draw(2000)->width == 16 && d.pack_room == 2000 - 16 * 16 * 4 && draw(0)->width == 16);
        REQUIRE(host::room_for_replacements(500, 2048) == uint64_t(1292) << 20 && host::room_for_replacements(1900, 2048) == 0);
        d.packs.configure({}, {}), d.packs.update();
        std::error_code ec;
        fs::remove_all(dir, ec);
    }
    // The card short of memory: what gives way, in which order, and back again.
    {
        namespace fs = std::filesystem;
        const auto word = [&](uint32_t where, uint32_t v) { std::memcpy(ram.get() + where, &v, 4); };
        constexpr uint32_t kFormat = 0x06u << 8 | 0x20u | 5u << 16 | 4u << 20 | 4u << 24 | 0x9;  // 16x16 with its levels, A8R8G8B8
        const fs::path dir = fs::temp_directory_path() / ("qilin-pack-order-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        fs::create_directories(dir);
        const uint32_t sides[3] = {128, 64, 256};
        for (uint32_t i = 0; i < 3; ++i) {
            const uint32_t data = 0xD50000 + i * 0x1000;
            word(0x900 + i * 32 + 4, data), word(0x900 + i * 32 + 12, kFormat), word(0x900 + i * 32 + 16, 0);
            std::memset(ram.get() + data, int(0x41 + i), 0x1000);
            const std::string name = host::pack_name(16, 16, host::pack_key(host::pack_bytes_hash(ram.get() + data, 1364), kFormat, 0, 0));
            REQUIRE(gfx::write_png(utf8_path(dir / name), gfx::Image{sides[i], sides[i], std::vector<uint8_t>(size_t(sides[i]) * sides[i] * 4, uint8_t(0x90 + i))}));
        }
        // The budget the driver tells: `base` MB beside the replacements.
        static VkDeviceSize base = 0, allowed = 0;
        static const host::Device* device = nullptr;
        static PFN_vkGetPhysicalDeviceMemoryProperties2 told = nullptr;
        base = 1000, allowed = 4096, device = &d, told = vkGetPhysicalDeviceMemoryProperties2;
        vkGetPhysicalDeviceMemoryProperties2 = [](VkPhysicalDevice gpu, VkPhysicalDeviceMemoryProperties2* all) {
            told(gpu, all);
            for (auto* p = static_cast<VkBaseOutStructure*>(all->pNext); p; p = p->pNext)
                if (p->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT) {
                    auto* budget = reinterpret_cast<VkPhysicalDeviceMemoryBudgetPropertiesEXT*>(p);
                    for (uint32_t i = 0; i < all->memoryProperties.memoryHeapCount; ++i) budget->heapUsage[i] = (base << 20) + device->pack_held, budget->heapBudget[i] = allowed << 20;
                }
        };
        uint32_t used = 0, most = 0;
        const bool tells = d.renderer->gpu_memory(&used, &most);
        d.pack_held = 0, d.pack_open = 0, d.pack_looked.reset();
        for (auto& [key, e] : d.textures) e.pack_held = 0;
        d.packs.configure(dir, {}), d.packs.update();
        const auto draw = [&](uint32_t i) { return host::stage_texture(c, d, "test", 0x900 + i * 32, 0); };
        const auto frame = [&](uint32_t on) {
            d.swaps += on, d.pack_bytes = 0;
            d.packs.update(), host::keep_room(d);
        };
        const auto to_look = [&] { frame(32 - d.swaps % 32); };  // (to the next swap the budget is looked at)
        const uint32_t idle = host::swaps_for(d, 300);
        const auto all_whole = [&] {
            for (int k = 0; k < 2; ++k) {
                for (uint32_t i = 0; i < 3; ++i) draw(i);
                d.packs.wait_idle(), frame(1);
            }
            return draw(0)->width == 128 && draw(1)->width == 64 && draw(2)->width == 256;
        };
        REQUIRE(all_whole());
        const uint64_t whole = d.pack_held;
        REQUIRE(whole == draw(0)->pack_held + draw(1)->pack_held + draw(2)->pack_held && whole > 0);
        // Enough memory: nothing is touched, however long.
        const uint32_t id = draw(2)->id;
        for (int k = 0; k < 40; ++k) frame(16), draw(0), draw(1), draw(2);
        REQUIRE(d.pack_held == whole && draw(2)->id == id && !d.pack_open);
        // First what was not seen for long, though it isn't the largest; not at all where that isn't enough.
        frame(idle + 1), draw(1), draw(2);
        REQUIRE(host::give_way(d, whole, host::GiveWay::Unseen) == 0 && d.pack_held == whole);
        REQUIRE(host::give_way(d, 1, host::GiveWay::Smaller) > 0 && host::cached_texture(d, uint64_t(0xD50000) << 32 ^ uint64_t(kFormat) * 0x9E3779B1u).id == 0);
        REQUIRE(draw(1)->width == 64 && draw(2)->id == id && !d.pack_open);
        REQUIRE(all_whole());
        // Then of those in view the largest, a size smaller; none larger again while they rest, and no file read for it.
        const uint64_t was_full = d.pack_full;
        d.pack_full = 0;
        REQUIRE(host::give_way(d, 1, host::GiveWay::Smaller) > 0 && d.pack_full == d.packs.generation());
        REQUIRE(draw(2)->width == 128 && draw(2)->level_shift == 3 && draw(0)->width == 128 && draw(1)->width == 64 && d.pack_open);
        frame(1);
        REQUIRE(draw(2)->width == 128);
        // (As long by the clock at another frame rate, and the time under the menu isn't one.)
        const uint32_t rest = d.pack_rest;
        {
            const auto was = std::pair(d.frame_rate, d.swaps_a_second);
            const float share = d.pack_share;
            d.frame_rate = platform::Settings::FrameRate::Unlimited;
            const auto a_second = [&](uint32_t shown) {
                d.rate_from = std::chrono::steady_clock::now() - std::chrono::seconds(1), d.rate_from_swap = d.swaps - shown;
                host::measure_swap_rate(d);
            };
            const auto close = [](uint32_t a, uint32_t b) { return a + b / 20 >= b && a <= b + b / 20; };
            a_second(240);
            d.pack_open = d.swaps + 72000, d.pack_rest = 72000;
            a_second(60);
            REQUIRE(close(d.pack_open - d.swaps, 18000) && close(d.pack_rest, 18000));
            a_second(240);
            REQUIRE(close(d.pack_open - d.swaps, 72000) && close(host::swaps_for(d, 300), 2400));
            d.rate_from = std::chrono::steady_clock::now() - std::chrono::seconds(3601), d.rate_from_swap = d.swaps - 240;
            host::leave_out(d, std::chrono::hours(1));
            host::measure_swap_rate(d);
            REQUIRE(close(host::swaps_for(d, 300), 2400));
            std::tie(d.frame_rate, d.swaps_a_second) = was;
            d.pack_share = share, d.pack_rest = rest, d.pack_open = d.swaps + rest - 1;
        }
        frame(rest + 1);
        REQUIRE(all_whole() && draw(2)->level_shift == 4 && d.pack_held == whole);
        // Soon again: a rest twice as long.
        REQUIRE(host::give_way(d, 1, host::GiveWay::Smaller) > 0 && d.pack_rest == rest * 2);
        frame(2 * rest + 1);
        REQUIRE(all_whole());
        if (tells) {
            // Another program takes the memory: all go, the game's own are
            // drawn, and nothing is read; given back, they come again.
            frame(4 * rest), draw(0), draw(1), draw(2);
            allowed = 1050;
            to_look();
            const uint32_t taken = d.packs.replaced();
            REQUIRE(d.pack_held == 0 && draw(0)->width == 16 && draw(1)->width == 16 && draw(2)->width == 16);
            for (int k = 0; k < 8; ++k) frame(d.pack_rest / 4), draw(0), draw(1), draw(2);
            REQUIRE(d.pack_held == 0 && d.packs.replaced() == taken);
            allowed = 4096;
            d.pack_looked.reset();
            REQUIRE(all_whole());
        }
        // What the renderer has no memory for: some, more, then all, a few
        // frames apart, and nothing is said; with none left it is the renderer's to say.
        frame(10 * idle), draw(0), draw(1), draw(2);
        uint64_t held = d.pack_held;
        for (int round = 1; round <= 3; ++round) {
            gfx::g_short = gfx::kRefusedScale;
            frame(8);
            REQUIRE(d.pack_held < held && (d.pack_held == 0) == (round == 3) && std::exchange(d.scale_again, false));
            for (uint32_t i = 0; i < 3; ++i) draw(i);
            held = d.pack_held;
            gfx::g_short = gfx::kRefusedScale;
            frame(1);
            REQUIRE(d.pack_held == held && !d.scale_again);  // (the round before has to be through)
            d.pack_short = 0;
        }
        REQUIRE(gfx::g_refused == 0 && gfx::g_short == 0);
        // What was left out is tried again once there is room, before pictures
        // grow; refused then, they don't give way for it, and it is tried later.
        {
            const auto asked = std::exchange(d.scale_asked, {8, 8});
            const auto later = [&](int seconds) { host::clock::leap(std::chrono::seconds(seconds)), frame(1); };
            const auto let = [&] { d.pack_open = 0, d.pack_most = 0, d.pack_looked.reset(); };
            let();
            REQUIRE(all_whole());
            gfx::g_left_out = gfx::kRefusedScale;
            frame(1);
            REQUIRE(d.again.out() == gfx::kRefusedScale && !d.scale_again && host::replacement_room(d) == 0);
            if (tells) {
                allowed = 1050;
                later(11);
                REQUIRE(!d.scale_again);
                allowed = 4096;
            }
            const uint64_t with = d.pack_held;
            later(11);
            REQUIRE(std::exchange(d.scale_again, false) && d.again.trying() == gfx::kRefusedScale);
            d.scale_asked = {8, 8};
            gfx::g_short = gfx::kRefusedScale, gfx::g_short_bytes = 1 << 20;
            frame(1);
            REQUIRE(!d.scale_again && d.pack_held == with && d.again.out() == gfx::kRefusedScale && !d.again.pictures_wait() && !gfx::g_short_bytes);
            later(11);
            REQUIRE(!d.scale_again);
            later(11);
            REQUIRE(std::exchange(d.scale_again, false));
            d.scale_asked = asked;
            for (int k = 0; k < 13; ++k) frame(1);
            REQUIRE(!d.again.out() && !d.again.trying());
            // Room for it only with what pictures took meanwhile: they give way.
            if (tells) {
                let();
                REQUIRE(all_whole());
                const uint64_t all = d.pack_held;
                base = 4096 - 512, d.scale_asked = {2, 2};  // (nothing beside the eighth kept free, and it needs 384 KB)
                gfx::g_left_out = gfx::kRefusedScale;
                frame(1), later(400);
                REQUIRE(std::exchange(d.scale_again, false) && d.pack_held > 0 && d.pack_held + (uint64_t(3) << 17) <= all);
                d.scale_asked = asked;
                gfx::g_refused = gfx::kRefusedScale;  // (its message still waiting: not said, as it is back)
                for (int k = 0; k < 13; ++k) frame(1);
                REQUIRE(!d.again.out() && !d.again.trying() && gfx::g_refused == 0);
                base = 1000;
            }
            const auto dropped = d.textures_dropped;
            gfx::g_left_out = gfx::kRefusedTextures;
            frame(1), later(100);
            REQUIRE(d.textures_dropped == dropped + 1 && d.pack_held == 0);
            for (int k = 0; k < 13; ++k) frame(1);
            let();
            REQUIRE(all_whole() && !d.again.out() && gfx::g_refused == 0);
        }
        // A smaller size past what a swap may take comes with the next one, not after the rest.
        const auto room_again = [&] { d.pack_open = 0, d.pack_most = 0, d.pack_looked.reset(); };
        room_again();
        REQUIRE(all_whole() && host::give_way(d, 1, host::GiveWay::Smaller) > 0);
        d.pack_bytes = host::kPackBytesPerSwap;
        REQUIRE(draw(2)->width == 16);
        frame(1);
        REQUIRE(draw(2)->width == 128 && draw(2)->pack_held && host::packs_shut(d));
        // Its file gone as there is room for more: the smaller one stays.
        {
            const std::string name = draw(2)->pack_name;
            d.packs.low_memory(), fs::rename(dir / name, dir / "away"), room_again(), frame(1);
            REQUIRE(!d.packs.at_hand(name) && draw(2)->width == 128);
            d.packs.wait_idle(), frame(1);
            REQUIRE(d.packs.failed(name) && draw(2)->width == 128);
        }
        // One made sharper here, smaller for want of room and gone from memory, is made again to grow.
        if (d.renderer->takes_blocks()) {
            d.packs.configure({}, {}, {0, true, false, 50}), d.packs.update(), room_again(), draw(1), draw(2);  // (their pack's gone)
            const auto show = [&] {
                host::StageBinding b;
                b.t[0] = draw(0), b.levels[0] = 5;
                host::note_texture_uses(d, b, gfx::DrawCmd{}, true, false);
                d.packs.wait_idle(), frame(1);
                return draw(0)->width;
            };
            REQUIRE(show() == 64 && host::give_way(d, 1, host::GiveWay::Smaller) > 0 && draw(0)->width == 32);
            d.packs.low_memory(), room_again();
            REQUIRE(!d.packs.at_hand(draw(0)->pack_name) && show() == 64);
        }
        vkGetPhysicalDeviceMemoryProperties2 = told;
        d.pack_full = was_full;
        d.packs.configure({}, {}), d.packs.update();
        std::error_code ec;
        fs::remove_all(dir, ec);
    }
    // A replacement larger than its texture ends at the same size as it.
    {
        const uint32_t was = host::g_texture_state;
        host::g_texture_state = 0x800;
        std::memset(ram.get() + 0x800, 0, 128);
        for (const uint32_t state : {0u, 1u, 2u}) ram[0x800 + 4 * state] = 1;
        for (const uint32_t state : {3u, 4u, 5u}) ram[0x800 + 4 * state] = 2;
        host::Device::CachedTexture t;
        REQUIRE(host::stage_sampler(c, "test", 0, t, 3).max_level == 2);
        t.level_shift = 3;
        REQUIRE(host::stage_sampler(c, "test", 0, t, 3).max_level == 5);
        t.level_shift = -4;
        REQUIRE(host::stage_sampler(c, "test", 0, t, 3).max_level == 0);
        host::g_texture_state = was;
    }
    REQUIRE(d.renderer->validation_errors() == 0);
    std::puts("Vertex arena: runs admitted on a later frame; full: bounded sweeps, live runs retained, deferred space reused");
    return 0;
}
