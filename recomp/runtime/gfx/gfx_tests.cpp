// Renderer tests: clears and presents on whatever Vulkan device there is,
// checked by reading the frames back. Exits 77 (skipped) without Vulkan.
#include <thread>
#include <chrono>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#if defined(_WIN32)
#include <process.h>
#else
#include <unistd.h>
#endif

#include "device_lost.hpp"
#include "device_rules.hpp"
#include "sealed.hpp"
#include "vulkan_layers.hpp"
#include "flash_watch.hpp"
#include "fsr3/fsr3_upscale.hpp"
#include "gfx.hpp"
#include "nv2a_shaders.hpp"
#include "pipeline_recipe.hpp"
#include "save_moment.hpp"
#include "short_queue.hpp"
#include "spare_batches.hpp"
#include "spirv.hpp"
#include "state_guard.hpp"
#include "texture.hpp"
#include "volk.h"
#include "vsh.hpp"

using namespace qilin;

namespace {
int failures = 0;
#define CHECK(cond)                                                                      \
    do {                                                                                 \
        if (!(cond)) {                                                                   \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                  \
        }                                                                                \
    } while (0)

bool pixel_is(const gfx::Image& im, uint32_t x, uint32_t y, uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    const uint8_t* p = &im.rgba[(size_t(y) * im.width + x) * 4];
    return p[0] == r && p[1] == g && p[2] == b && p[3] == a;
}

// A reader for what write_png writes, independent of it: chunks and their
// CRCs, zlib's header and Adler-32, inflate (RFC 1951: stored, fixed and
// dynamic blocks, as zlib's puff reads them) and the five row filters.
// False for anything a PNG decoder would refuse.
class Inflater {
public:
    Inflater(const uint8_t* p, size_t n) : p_(p), n_(n) {}
    size_t at() const { return at_; }
    std::array<uint32_t, 3> kinds{};  // the blocks read: stored, fixed, dynamic
    bool run(std::vector<uint8_t>& out) {
        for (bool last = false; !last;) {
            last = bits(1) != 0;
            const uint32_t type = bits(2);
            if (bad_) return false;
            if (type < 3) ++kinds[type];
            if (type == 0) {  // stored: the rest of this byte dropped, then LEN, NLEN
                bitbuf_ = 0, bitcnt_ = 0;
                if (n_ - at_ < 4) return false;
                const uint32_t len = p_[at_] | uint32_t(p_[at_ + 1]) << 8, nlen = p_[at_ + 2] | uint32_t(p_[at_ + 3]) << 8;
                at_ += 4;
                if (len != (~nlen & 0xFFFFu) || n_ - at_ < len) return false;
                out.insert(out.end(), p_ + at_, p_ + at_ + len);
                at_ += len;
            } else if (type == 1) {
                uint8_t l[288 + 30];
                for (int s = 0; s < 288; ++s) l[s] = s < 144 ? 8 : s < 256 ? 9 : s < 280 ? 7 : 8;
                std::fill(l + 288, l + 318, uint8_t(5));
                Huff lit, dist;
                build(lit, l, 288);
                build(dist, l + 288, 30);
                if (!codes(lit, dist, out)) return false;
            } else if (type == 2) {
                const int nlit = int(bits(5)) + 257, ndist = int(bits(5)) + 1, ncode = int(bits(4)) + 4;
                if (bad_ || nlit > 286 || ndist > 30) return false;
                static constexpr uint8_t kOrder[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
                uint8_t lengths[320] = {};
                for (int i = 0; i < ncode; ++i) lengths[kOrder[i]] = uint8_t(bits(3));
                Huff lencode;
                if (build(lencode, lengths, 19) < 0) return false;
                for (int index = 0; index < nlit + ndist;) {
                    const int sym = decode(lencode);
                    if (bad_ || sym < 0) return false;
                    if (sym < 16) {
                        lengths[index++] = uint8_t(sym);
                        continue;
                    }
                    uint8_t len = 0;
                    int rep = 0;
                    if (sym == 16) {
                        if (!index) return false;
                        len = lengths[index - 1], rep = 3 + int(bits(2));
                    } else {
                        rep = sym == 17 ? 3 + int(bits(3)) : 11 + int(bits(7));
                    }
                    if (index + rep > nlit + ndist) return false;
                    while (rep--) lengths[index++] = len;
                }
                Huff lit, dist;
                if (build(lit, lengths, nlit) < 0 || build(dist, lengths + nlit, ndist) < 0 || !codes(lit, dist, out)) return false;
            } else {
                return false;
            }
        }
        return !bad_;
    }

private:
    struct Huff {
        std::array<uint16_t, 16> count{};
        std::vector<uint16_t> symbol;
    };
    uint32_t bits(int need) {
        uint32_t v = bitbuf_;
        while (bitcnt_ < need) {
            if (at_ >= n_) return bad_ = true, 0;
            v |= uint32_t(p_[at_++]) << bitcnt_;
            bitcnt_ += 8;
        }
        bitbuf_ = v >> need, bitcnt_ -= need;
        return v & ((1u << need) - 1);
    }
    static int build(Huff& h, const uint8_t* lengths, int n) {
        h.count.fill(0), h.symbol.assign(size_t(n), 0);
        for (int s = 0; s < n; ++s) ++h.count[lengths[s]];
        if (h.count[0] == n) return 0;
        int left = 1;
        for (int len = 1; len < 16; ++len)
            if ((left = 2 * left - h.count[size_t(len)]) < 0) return -1;  // over-subscribed
        std::array<uint16_t, 16> offs{};
        for (int len = 1; len < 15; ++len) offs[size_t(len + 1)] = uint16_t(offs[size_t(len)] + h.count[size_t(len)]);
        for (int s = 0; s < n; ++s)
            if (lengths[s]) h.symbol[offs[lengths[s]]++] = uint16_t(s);
        return left;
    }
    int decode(const Huff& h) {
        int code = 0, first = 0, index = 0;
        for (int len = 1; len < 16; ++len) {
            code |= int(bits(1));
            const int count = h.count[size_t(len)];
            if (code - count < first) return h.symbol[size_t(index + (code - first))];
            index += count, first = (first + count) << 1, code <<= 1;
        }
        return bad_ = true, -1;
    }
    bool codes(const Huff& lit, const Huff& dist, std::vector<uint8_t>& out) {
        static constexpr uint16_t kLenBase[29] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
        static constexpr uint8_t kLenExtra[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
        static constexpr uint16_t kDistBase[30] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
        static constexpr uint8_t kDistExtra[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
        for (;;) {
            int sym = decode(lit);
            if (bad_ || sym < 0) return false;
            if (sym < 256) {
                out.push_back(uint8_t(sym));
                continue;
            }
            if (sym == 256) return true;
            if ((sym -= 257) >= 29) return false;
            const size_t len = kLenBase[sym] + bits(kLenExtra[sym]);
            const int ds = decode(dist);
            if (bad_ || ds < 0 || ds >= 30) return false;
            const size_t distance = kDistBase[ds] + bits(kDistExtra[ds]);
            if (bad_ || distance > out.size() || distance > 32768) return false;
            for (size_t k = 0; k < len; ++k) {
                const uint8_t byte = out[out.size() - distance];
                out.push_back(byte);
            }
        }
    }
    const uint8_t* p_;
    size_t n_, at_ = 0;
    uint32_t bitbuf_ = 0;
    int bitcnt_ = 0;
    bool bad_ = false;
};

uint32_t test_crc32(const uint8_t* p, size_t n) {
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; ++i) {
        crc ^= p[i];
        for (int k = 0; k < 8; ++k) crc = crc & 1 ? 0xEDB88320u ^ (crc >> 1) : crc >> 1;
    }
    return ~crc;
}

bool read_png_back(const std::string& file, gfx::Image& out, std::array<uint32_t, 3>* kinds = nullptr) {
    const auto* p = reinterpret_cast<const uint8_t*>(file.data());
    const auto be32 = [&](size_t at) { return uint32_t(p[at]) << 24 | uint32_t(p[at + 1]) << 16 | uint32_t(p[at + 2]) << 8 | p[at + 3]; };
    if (file.size() < 8 || file.compare(0, 8, "\x89PNG\r\n\x1A\n") != 0) return false;
    std::vector<uint8_t> zdata;
    uint32_t width = 0, height = 0;
    size_t channels = 4;  // RGB or RGBA
    bool ended = false;
    for (size_t at = 8; !ended;) {
        if (file.size() - at < 12) return false;
        const uint32_t length = be32(at);
        if (length > file.size() - at - 12) return false;
        const std::string type = file.substr(at + 4, 4);
        if (test_crc32(p + at + 4, size_t(length) + 4) != be32(at + 8 + length)) return false;
        const uint8_t* data = p + at + 8;
        if (type == "IHDR") {
            if (length != 13 || data[8] != 8 || (data[9] != 2 && data[9] != 6) || data[10] || data[11] || data[12]) return false;
            width = be32(at + 8), height = be32(at + 12), channels = data[9] == 2 ? 3 : 4;
        } else if (type == "sRGB") {
            if (length != 1 || data[0] != 0 || !width || !zdata.empty()) return false;
        } else if (type == "IDAT") {
            zdata.insert(zdata.end(), data, data + length);
        } else if (type == "IEND") {
            ended = at + 12 + length == file.size();
            if (!ended) return false;
        } else {
            return false;  // (write_png writes no others)
        }
        at += 12 + size_t(length);
    }
    if (!width || !height || zdata.size() < 6 || (zdata[0] & 0x0F) != 8 || (zdata[0] * 256u + zdata[1]) % 31 != 0) return false;
    Inflater inflate(zdata.data() + 2, zdata.size() - 2);
    std::vector<uint8_t> raw;
    if (!inflate.run(raw) || zdata.size() - 2 - inflate.at() != 4) return false;
    if (kinds)
        for (size_t k = 0; k < 3; ++k) (*kinds)[k] += inflate.kinds[k];
    uint32_t a = 1, b = 0;
    for (uint8_t byte : raw) a = (a + byte) % 65521, b = (b + a) % 65521;
    const size_t end = 2 + inflate.at();
    if ((b << 16 | a) != (uint32_t(zdata[end]) << 24 | uint32_t(zdata[end + 1]) << 16 | uint32_t(zdata[end + 2]) << 8 | zdata[end + 3])) return false;
    const size_t row = size_t(width) * channels;
    if (raw.size() != (row + 1) * height) return false;
    std::vector<uint8_t> pixels(row * height, 0);
    for (uint32_t y = 0; y < height; ++y) {
        const uint8_t filter = raw[y * (row + 1)];
        const uint8_t* in = &raw[y * (row + 1) + 1];
        uint8_t* cur = &pixels[y * row];
        const uint8_t* up = y ? cur - row : nullptr;
        for (size_t i = 0; i < row; ++i) {
            const int left = i >= channels ? cur[i - channels] : 0, above = up ? up[i] : 0, corner = up && i >= channels ? up[i - channels] : 0;
            int pred = 0;
            switch (filter) {
                case 0: break;
                case 1: pred = left; break;
                case 2: pred = above; break;
                case 3: pred = (left + above) / 2; break;
                case 4: {
                    const int pp = left + above - corner, pa = std::abs(pp - left), pb = std::abs(pp - above), pc = std::abs(pp - corner);
                    pred = pa <= pb && pa <= pc ? left : pb <= pc ? above : corner;
                    break;
                }
                default: return false;
            }
            cur[i] = uint8_t(in[i] + pred);
        }
    }
    out.width = width, out.height = height;
    out.rgba.assign(size_t(width) * height * 4, 255);
    for (size_t i = 0; i < size_t(width) * height; ++i) std::copy_n(&pixels[i * channels], channels, &out.rgba[i * 4]);
    return true;
}

// New images hold whatever their memory was used for before, which differs from
// run to run and from card to card: here something none of them should show.
// (Those the graphics card also computes into, FSR 3's, filled as they are first used.)
struct LeftOvers {
    LeftOvers() : create(vkCreateImage), barrier(vkCmdPipelineBarrier2) {
        now = this;
        vkCreateImage = [](VkDevice device, const VkImageCreateInfo* info, const VkAllocationCallbacks* with, VkImage* image) {
            const VkResult made = now->create(device, info, with, image);
            constexpr VkImageUsageFlags kFilled = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
            const std::lock_guard hold(now->lock);
            std::erase_if(now->images, [&](const auto& known) { return known.first == *image; });
            if (made == VK_SUCCESS && (info->usage & kFilled) == kFilled) now->images.emplace_back(*image, info->mipLevels);
            return made;
        };
        vkCmdPipelineBarrier2 = [](VkCommandBuffer cmd, const VkDependencyInfo* info) {
            now->barrier(cmd, info);
            const std::lock_guard hold(now->lock);
            bool any = false;
            for (uint32_t i = 0; i < info->imageMemoryBarrierCount; ++i) {
                const VkImageMemoryBarrier2& b = info->pImageMemoryBarriers[i];
                const auto known = std::ranges::find(now->images, b.image, &std::pair<VkImage, uint32_t>::first);
                if (known == now->images.end() || b.oldLayout != VK_IMAGE_LAYOUT_UNDEFINED || b.newLayout != VK_IMAGE_LAYOUT_GENERAL) continue;
                VkClearColorValue left{};
                std::ranges::fill(left.float32, 7.5f);
                const VkImageSubresourceRange whole{VK_IMAGE_ASPECT_COLOR_BIT, 0, known->second, 0, 1};
                vkCmdClearColorImage(cmd, b.image, VK_IMAGE_LAYOUT_GENERAL, &left, 1, &whole);
                any = true, ++now->filled;
            }
            if (!any) return;
            VkMemoryBarrier2 after{};
            after.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
            after.srcStageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, after.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
            after.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, after.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
            VkDependencyInfo all{};
            all.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
            all.memoryBarrierCount = 1, all.pMemoryBarriers = &after;
            now->barrier(cmd, &all);
        };
    }
    LeftOvers(const LeftOvers&) = delete;
    LeftOvers& operator=(const LeftOvers&) = delete;
    ~LeftOvers() { vkCreateImage = create, vkCmdPipelineBarrier2 = barrier, now = nullptr; }
    static inline LeftOvers* now = nullptr;
    PFN_vkCreateImage create;
    PFN_vkCmdPipelineBarrier2 barrier;
    std::mutex lock;
    std::vector<std::pair<VkImage, uint32_t>> images;  // and their levels
    uint32_t filled = 0;
};

// Kept vertices are drawn from a copy in the graphics card's own memory: the
// same pictures, to the byte, as from the computer's (QILIN_CARD_MEMORY=0), or
// with no memory for the copies. Runs are drawn again for several frames, drawn
// in part first, given back and their places taken by others while earlier
// frames are in flight. Some draws are of a part from its middle, as the
// parts of a whole vertex buffer are, and some have a floor shadow's state.
void kept_on_the_card(bool threaded) {
    enum class Card { Used, Off, Full, LeftOver };  // LeftOver: used, and new images hold what their memory did before
    const auto use_card = [](bool on) {
#if defined(_WIN32)
        _putenv_s("QILIN_CARD_MEMORY", on ? "" : "0");
#else
        if (on) unsetenv("QILIN_CARD_MEMORY");
        else setenv("QILIN_CARD_MEMORY", "0", 1);
#endif
    };
    uint64_t copies = 0;
    static PFN_vkAllocateMemory allocate;
    static uint32_t local;
    const auto pictures = [&](Card card) {
        std::vector<gfx::Image> seen;
        gfx::Config cfg;
        cfg.validation = true;
        std::string error;
        use_card(card != Card::Off);
        auto r = gfx::Renderer::create(cfg, &error);
        use_card(true);
        CHECK(r != nullptr);
        if (!r) return seen;
        allocate = vkAllocateMemory;
        local = UINT32_MAX;
        uint32_t devices = 1;
        VkPhysicalDevice device = VK_NULL_HANDLE;
        vkEnumeratePhysicalDevices(volkGetLoadedInstance(), &devices, &device);
        VkPhysicalDeviceMemoryProperties memory{};
        if (device) vkGetPhysicalDeviceMemoryProperties(device, &memory);
        for (uint32_t i = 0; i < memory.memoryTypeCount; ++i)
            if (memory.memoryTypes[i].propertyFlags == VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) local = std::min(local, i);
        if (card == Card::Full)  // (the copies' memory: four segments of 2 MB)
            vkAllocateMemory = [](VkDevice on, const VkMemoryAllocateInfo* info, const VkAllocationCallbacks* with, VkDeviceMemory* made) {
                return info->memoryTypeIndex == local && info->allocationSize == VkDeviceSize(8) << 20 ? VK_ERROR_OUT_OF_DEVICE_MEMORY : allocate(on, info, with, made);
            };
        // Past the arena's segments made with the renderer: those the runs are in are made as they are filled.
        for (uint32_t at = 0, k = 0; k < 2; ++k) CHECK(r->arena_alloc(1u << 17, &at));
        if (threaded) r = gfx::make_threaded(std::move(r));
        gfx::vsh::Program program;
        for (const auto& [input, output] : {std::pair{0u, gfx::vsh::kPos}, {3u, gfx::vsh::kD0}}) {
            gfx::vsh::Instruction add{};  // the input and constant 90 or 93, which each draw has of its own
            add.mac = gfx::vsh::Mac::Add, add.a.kind = gfx::vsh::Src::Input, add.a.index = uint8_t(input);
            add.c.kind = gfx::vsh::Src::Const, add.constant = uint8_t(90 + input);
            add.out_mask = 0xF, add.out_address = uint8_t(output);
            program.code.push_back(add);
        }
        program.code.back().final = true;
        constexpr uint32_t inputs = 1u | 1u << 3;
        const auto vs = gfx::nv2a::vertex_program(program, inputs);
        gfx::nv2a::CombinerSetup setup{};
        setup.combiner_count = 1, setup.final_abcd = 4, setup.final_efgh = 0x1400;  // the diffuse colour
        const auto fs = gfx::nv2a::combiners(setup);
        std::vector<float> vsu(gfx::nv2a::kVsUniformVec4s * 4, 0), fsu(gfx::nv2a::kFsUniformVec4s * 4, 0);
        vsu[gfx::nv2a::kVsPixels * 4] = vsu[gfx::nv2a::kVsPixels * 4 + 1] = 1;
        vsu[gfx::nv2a::kVsScreen * 4] = 2.0f / float(cfg.width), vsu[gfx::nv2a::kVsScreen * 4 + 1] = 2.0f / float(cfg.height);
        vsu[gfx::nv2a::kVsScreen * 4 + 2] = 1;
        gfx::DrawCmd d;
        d.vs_key = 20000, d.vs_code = &vs, d.vs_program = &program, d.fs_key = 20001, d.fs_code = &fs;
        d.inputs = inputs, d.vs_uniforms = vsu.data(), d.fs_uniforms = fsu.data(), d.scissor = {0, 0, cfg.width, cfg.height};
        // A texture in a shared block, then a target made and drawn into with all buffers there: it has memory of its own.
        gfx::TextureData t;
        t.width = t.height = 2, t.rgba.assign(16, 200);
        const uint32_t texture = r->create_texture(t);
        uint32_t target = 0;
        uint32_t seed = 1;
        const auto random = [&](uint32_t below) { return (seed = seed * 1664525 + 1013904223) / 65536 % below; };
        struct Run { uint32_t at = 0, vertices = 0; };
        std::vector<Run> runs(60);
        const auto fill = [&](Run& run) {
            run.vertices = 3 * (6 + random(40));
            CHECK(r->arena_alloc(run.vertices, &run.at));
            float* const position = r->arena_attribute(0, run.at);
            float* const colour = r->arena_attribute(3, run.at);
            for (uint32_t v = 0; v < run.vertices; ++v) {
                const float at[4] = {float(random(200)), float(random(150)), .5f, 1};
                const float in[4] = {float(random(256)) / 255, float(random(256)) / 255, float(random(256)) / 255, 1};
                std::copy_n(at, 4, position + 4 * v), std::copy_n(in, 4, colour + 4 * v);
            }
        };
        for (Run& run : runs) fill(run);
        vkAllocateMemory = allocate;
        const float black[4] = {};
        for (uint32_t frame = 0; frame < 8; ++frame) {
            if (frame == 2) target = r->create_render_target(256, 256);
            if (frame >= 2 && frame & 1) r->set_render_target(target, 0);
            r->clear(nullptr, 0, gfx::kClearColor, black, 1, 0);
            for (uint32_t k = 0; k < (frame == 6 ? 3000u : 200u); ++k) {
                const Run& run = runs[k % runs.size()];
                const uint32_t from = k % 4 == 1 ? run.vertices / 9 * 3 : 0;  // a part
                d.arena[0] = d.arena[3] = run.at + from;
                d.vertex_count = frame == 0 && k % 3 == 0 ? (run.vertices - from) / 6 * 3 : run.vertices - from;
                const bool shadow = k % 5 == 2;
                d.floor_projection = d.depth_test = d.blend = shadow, d.depth_bias = shadow ? -8.0f : 0.0f, d.depth_slope = shadow ? -1.0f : 0.0f;
                d.src_color = shadow ? gfx::BlendFactor::Zero : gfx::BlendFactor::One, d.dst_color = shadow ? gfx::BlendFactor::SrcColor : gfx::BlendFactor::Zero;
                vsu[90 * 4] = float(random(440)), vsu[90 * 4 + 1] = float(random(330));
                vsu[93 * 4] = -float(random(4)) / 8, vsu[93 * 4 + 2] = float(random(4)) / 8;
                r->draw(d);
            }
            seen.push_back(frame >= 2 && frame & 1 ? r->read_render_target(target) : r->read_back_buffer());
            if (frame >= 2 && frame & 1) r->set_render_target(0, gfx::Renderer::kDeviceDepth);
            for (uint32_t k = 0; k < 12; ++k) {  // some change: into new vertices
                Run& run = runs[random(uint32_t(runs.size()))];
                r->arena_free(run.at, run.vertices), fill(run);
            }
            r->present();
        }
        std::optional<LeftOvers> left_overs;
        if (card == Card::LeftOver) r->flush(), left_overs.emplace();  // (the render thread at rest)
        // FSR 3 with things that moved on their own: their uniforms of now and of the frame before.
        gfx::Picture upscaled;
        upscaled.fsr3 = true, upscaled.fsr3_ratio = 1.5f;
        r->set_picture(upscaled);
        std::vector<float> before = vsu;
        gfx::Renderer::SceneEnd end;
        end.elapsed_ms = 1000.0f / 60.0f;  // Compare the same temporal history even when draws take longer.
        end.camera = true, end.reproject[0] = end.reproject[5] = end.reproject[10] = end.reproject[15] = 1;
        d.depth_test = d.depth_write = true, d.floor_projection = d.blend = false, d.depth_bias = d.depth_slope = 0;
        d.vs_uniforms_before = before.data();
        for (uint32_t frame = 0; frame < 8; ++frame) {
            r->clear(nullptr, 0, gfx::kClearColor | gfx::kClearDepth, black, 1, 0);
            for (uint32_t k = 0; k < (frame == 5 ? 1800u : 200u); ++k) {
                const Run& run = runs[k % runs.size()];
                d.arena[0] = d.arena[3] = run.at, d.vertex_count = run.vertices;
                vsu[90 * 4] = float(random(440)), vsu[90 * 4 + 1] = float(random(330));
                before[90 * 4] = vsu[90 * 4] - float(random(9)), before[90 * 4 + 1] = vsu[90 * 4 + 1] + float(random(9));
                r->draw(d);
            }
            r->end_scene(end);
            r->present();
            seen.push_back(r->read_front_buffer());
        }
        // A frame whose end nobody told (a menu, a film): shown without its motion.
        r->clear(nullptr, 0, gfx::kClearColor | gfx::kClearDepth, black, 1, 0);
        r->draw(d);
        r->present();
        CHECK(r->read_front_buffer().rgba.size() == size_t(cfg.width) * cfg.height * 4);
        if (left_overs) {
            r->flush();
            if (gfx::fsr3_upscale_available()) CHECK(left_overs->filled > 0);
            left_overs.reset();
        }
        CHECK(r->validation_errors() == 0);
        if (card == Card::Used) copies = r->counts().arena_copies;
        else if (card != Card::LeftOver) CHECK(r->counts().arena_copies == 0);
        r->destroy_texture(texture);
        return seen;
    };
    const auto here = pictures(Card::Used), there = pictures(Card::Off), full = pictures(Card::Full), left_over = pictures(Card::LeftOver);
    CHECK(here.size() == 16 && there.size() == 16 && full.size() == 16 && left_over.size() == 16);
    for (size_t i = 0; i < std::min({here.size(), there.size(), full.size(), left_over.size()}); ++i) {
        const bool same = here[i].rgba == there[i].rgba && here[i].rgba == full[i].rgba;
        if (!same) std::fprintf(stderr, "kept vertices: frame %zu differs (copies off: %d, copies full: %d)\n",
                                i, int(here[i].rgba != there[i].rgba), int(here[i].rgba != full[i].rgba));
        CHECK(same);
        const bool clean = here[i].rgba == left_over[i].rgba;
        if (!clean) std::fprintf(stderr, "kept vertices: frame %zu shows what the memory of new images held before\n", i);
        CHECK(clean);
        CHECK(std::ranges::count_if(here[i].rgba, [](uint8_t v) { return v != 0 && v != 255; }) > 10000);  // (something is drawn)
    }
    if (copies) std::printf("kept vertices in the graphics card's own memory, %llu stretches of them copied: the same pictures as without\n", static_cast<unsigned long long>(copies));
    else std::puts("the kept vertices are in the graphics card's own memory already: no copies to check");
}

// Synthetic readback regressions: lighting, transparent effects, temporary
// depth attachments, texture detail and submission rollover, without a disc.
void graphics_regressions(gfx::Renderer& r, const gfx::Config& cfg) {
    gfx::vsh::Program prog;
    for (const auto& [input, output] : {std::pair{0u, gfx::vsh::kPos}, {3u, gfx::vsh::kD0}, {4u, gfx::vsh::kD1},
                                      {5u, gfx::vsh::kB0}, {6u, gfx::vsh::kB1}, {9u, gfx::vsh::kT0}}) {
        gfx::vsh::Instruction mov{};
        mov.mac = gfx::vsh::Mac::Mov; mov.a.kind = gfx::vsh::Src::Input; mov.a.index = uint8_t(input);
        mov.out_mask = 0xF; mov.out_address = uint8_t(output);
        prog.code.push_back(mov);
    }
    prog.code.back().final = true;
    constexpr uint32_t inputs = 1u | 1u << 3 | 1u << 4 | 1u << 5 | 1u << 6 | 1u << 9;
    const auto vs = gfx::nv2a::vertex_program(prog, inputs);
    std::vector<float> vsu(gfx::nv2a::kVsUniformVec4s * 4, 0), fsu(gfx::nv2a::kFsUniformVec4s * 4, 0);
    vsu[gfx::nv2a::kVsPixels * 4] = vsu[gfx::nv2a::kVsPixels * 4 + 1] = 1;
    vsu[gfx::nv2a::kVsScreen * 4] = 2.0f / cfg.width;
    vsu[gfx::nv2a::kVsScreen * 4 + 1] = 2.0f / cfg.height;
    vsu[gfx::nv2a::kVsScreen * 4 + 2] = 1;
    for (int i = 0; i < 4; ++i) fsu[gfx::nv2a::kFsTexScale * 4 + i] = 1;
    const float positions[3][4] = {{0, 0, .5f, 1}, {128, 0, .5f, 1}, {0, 96, .5f, 1}};
    float front0[4] = {1, 1, 1, 1}, front1[4] = {.75f, .75f, .75f, 1};
    const float back0[4] = {0, 1, 0, .25f}, back1[4] = {0, 0, 1, .5f}, uv[4] = {.5f, .5f, 0, 1};
    const uint32_t reverse[3] = {0, 2, 1};
    const float black[4] = {};
    gfx::DrawCmd d;
    d.vs_key = 10000; d.vs_code = &vs;
    d.inputs = inputs; d.constant_inputs = inputs & ~1u; d.vertex_count = 3;
    d.attributes[0] = &positions[0][0]; d.attributes[3] = front0; d.attributes[4] = front1;
    d.attributes[5] = back0; d.attributes[6] = back1; d.attributes[9] = uv;
    d.vs_uniforms = vsu.data(); d.fs_uniforms = fsu.data(); d.scissor = {0, 0, cfg.width, cfg.height};
    uint64_t key = 10001;
    auto draw = [&](const gfx::nv2a::CombinerSetup& cs) {
        const auto fs = gfx::nv2a::combiners(cs);
        d.fs_key = key++; d.fs_code = &fs;
        if (const char* dir = std::getenv("QILIN_SPV_DIR"))
            if (std::FILE* f = std::fopen((std::string(dir) + "/regression_ps_" + std::to_string(d.fs_key) + ".spv").c_str(), "wb")) {
                std::fwrite(fs.data(), 4, fs.size(), f); std::fclose(f);
            }
        r.draw(d);
    };
    auto check = [&](const gfx::nv2a::CombinerSetup& cs, int wr, int wg, int wb, int wa) {
        r.clear(nullptr, 0, gfx::kClearColor, black, 1, 0); draw(cs);
        const auto im = r.read_back_buffer(); const auto* p = &im.rgba[(5 * im.width + 5) * 4];
        const int want[] = {wr, wg, wb, wa};
        for (int i = 0; i < 4; ++i) {
            if (std::abs(int(p[i]) - want[i]) > 1)
                std::fprintf(stderr, "graphics case %llu channel %d got %u expected %d\n",
                             static_cast<unsigned long long>(d.fs_key), i, p[i], want[i]);
            CHECK(std::abs(int(p[i]) - want[i]) <= 1);
        }
    };
    gfx::nv2a::CombinerSetup cs{};
    cs.combiner_count = 1; cs.rgb_inputs[0] = 0x01200000; cs.rgb_outputs[0] = 0xC00;
    cs.final_abcd = 0x020E0000; cs.final_efgh = 0x1C00;
    for (int i = 0; i < 4; ++i) fsu[gfx::nv2a::kFsC0 * 4 + i] = .75f;
    for (int i = 0; i < 4; ++i) fsu[gfx::nv2a::kFsFinalC1 * 4 + i] = .5f;
    check(cs, 191, 191, 191, 255);
    cs.final_efgh |= 0x80; check(cs, 128, 128, 128, 255);
    cs.rgb_inputs[0] = 0x01E40000; cs.final_abcd = 0xE; cs.final_efgh = 0x1C00;
    for (float& v : front1) v = .25f;
    check(cs, 0, 0, 0, 255);
    cs.final_abcd = 0x020E0000; cs.final_efgh |= 0x20; check(cs, 255, 255, 255, 255);
    cs.final_abcd = 0x20; cs.final_efgh = 0x1E00; check(cs, 255, 255, 255, 0);
    // Transparent effect rectangles must leave the background untouched.
    d.blend = true; d.src_color = gfx::BlendFactor::SrcAlpha; d.dst_color = gfx::BlendFactor::OneMinusSrcAlpha;
    check(cs, 0, 0, 0, 0); d.blend = false;
    cs.final_efgh = 0x20201F00; check(cs, 255, 255, 255, 0);
    // A pixel shader's fog mux still selects its original colour with fog disabled.
    cs = {}; cs.final_abcd = 0x13040300; cs.final_efgh = 0x1400;
    fsu[gfx::nv2a::kFsFogColor * 4] = 1;
    front0[0] = 0; check(cs, 0, 255, 255, 255); front0[0] = 1;
    fsu[gfx::nv2a::kFsFogColor * 4] = 0;
    cs = {}; cs.two_sided = 1; cs.final_abcd = 4; cs.final_efgh = 0x1400;
    front0[1] = front0[2] = 0;
    check(cs, 255, 0, 0, 255);
    d.indices = reverse; d.index_count = 3; check(cs, 0, 255, 0, 64);
    d.cull = gfx::Cull::Clockwise; check(cs, 0, 255, 0, 64);
    cs.final_abcd = 5; cs.final_efgh = 0x1500; check(cs, 0, 0, 255, 128);
    d.cull = gfx::Cull::CounterClockwise; check(cs, 0, 0, 0, 0);
    d.cull = gfx::Cull::None; cs.two_sided = 0; cs.final_abcd = 4; cs.final_efgh = 0x1400;
    check(cs, 255, 0, 0, 255);

    // A default depth buffer must not reappear when the game unbinds it.
    r.set_render_target(0, gfx::Renderer::kDeviceDepth);
    r.clear(nullptr, 0, gfx::kClearDepth | gfx::kClearStencil, black, .1f, 1);
    d.depth_test = true; check(cs, 0, 0, 0, 0);
    r.set_render_target(0, 0); check(cs, 255, 0, 0, 255);
    const auto depth = r.create_depth_target(cfg.width, cfg.height);
    r.set_render_target(0, depth);
    r.clear(nullptr, 0, gfx::kClearDepth | gfx::kClearStencil, black, .9f, 2);
    check(cs, 255, 0, 0, 255);
    r.set_render_target(0, gfx::Renderer::kDeviceDepth); check(cs, 0, 0, 0, 0);
    d.depth_test = false; d.stencil_test = true; d.stencil_compare = gfx::Compare::Equal; d.stencil_ref = 2;
    r.set_render_target(0, depth); check(cs, 255, 0, 0, 255);
    r.set_render_target(0, gfx::Renderer::kDeviceDepth); check(cs, 0, 0, 0, 0);
    r.set_render_target(0, 0); check(cs, 255, 0, 0, 255);
    d.stencil_test = false;
    // Destroy a currently attached custom depth buffer: subsequent draws
    // must neither retain it nor silently substitute the default buffer.
    r.set_render_target(0, depth); r.destroy_texture(depth);
    d.depth_test = true; check(cs, 255, 0, 0, 255); d.depth_test = false;
    r.set_render_target(0, gfx::Renderer::kDeviceDepth);

    // End and restart attachment passes without changing their layouts.
    // Synchronization validation checks the dependency between the passes.
    const auto scratch = r.create_render_target(cfg.width, cfg.height);
    cs.final_abcd = 1; cs.final_efgh = 0x20001400;
    for (int i = 0; i < 4; ++i) fsu[gfx::nv2a::kFsFinalC0 * 4 + i] = .25f;
    r.clear(nullptr, 0, gfx::kClearColor, black, 1, 0); draw(cs);
    r.set_render_target(scratch, 0); r.clear(nullptr, 0, gfx::kClearColor, black, 1, 0); draw(cs);
    r.set_render_target(0, gfx::Renderer::kDeviceDepth);
    d.blend = true; d.src_color = d.dst_color = gfx::BlendFactor::One;
    d.src_alpha = gfx::BlendFactor::One; d.dst_alpha = gfx::BlendFactor::Zero;
    draw(cs);
    const auto combined = r.read_back_buffer();
    CHECK(std::abs(int(combined.rgba[(5 * combined.width + 5) * 4]) - 128) <= 1);
    d.blend = false;
    {
        // A target given back is kept for the next of its shape once the GPU
        // is done with it (a read back waits for that): the next starts as
        // zeros all the same, not with what was drawn into the last.
        const auto before = r.read_render_target(scratch);
        CHECK(before.rgba[(5 * before.width + 5) * 4] > 0);
        r.destroy_texture(scratch);
        (void)r.read_back_buffer();
        const auto again = r.create_render_target(cfg.width, cfg.height);
        const auto fresh = r.read_render_target(again);
        bool zeros = !fresh.rgba.empty();
        for (const uint8_t v : fresh.rgba) zeros = zeros && v == 0;
        CHECK(zeros);
        r.destroy_texture(again);
    }

    // More texture combinations than the deliberately small test map keeps
    // (Config::descriptor_sets): it is emptied, more pools are made, and the
    // uniforms alternate, each draw's block used where it is in the ring.
    cs = {}; cs.combiner_count = 1; cs.rgb_inputs[0] = 0x01040000; cs.rgb_outputs[0] = 0xC00;
    cs.final_abcd = 0xC; cs.final_efgh = 0x1C00;
    const auto fs = gfx::nv2a::combiners(cs); d.fs_code = &fs; d.fs_key = key++;
    std::vector<uint32_t> textures;
    r.clear(nullptr, 0, gfx::kClearColor, black, 1, 0);
    for (uint32_t i = 0; i < 2 * cfg.descriptor_sets; ++i) {
        gfx::TextureData tex; tex.width = tex.height = 1; tex.rgba = {255, 255, 255, 255};
        textures.push_back(r.create_texture(tex)); d.textures[0] = textures.back();
        d.scissor = {int32_t(i % cfg.width), 5, 1, 1};
        front0[1] = float(i & 1);
        for (int k = 0; k < 4; ++k) fsu[gfx::nv2a::kFsC0 * 4 + k] = (i & 1) ? .75f : .5f;
        r.draw(d);
    }
    const auto im = r.read_back_buffer();
    for (uint32_t x = 0; x < cfg.width; ++x) {
        const auto* p = &im.rgba[(5 * im.width + x) * 4]; const int want = (x & 1) ? 191 : 128;
        CHECK(std::abs(int(p[0]) - want) <= 1);
        CHECK(std::abs(int(p[1]) - ((x & 1) ? want : 0)) <= 1);
        CHECK(p[2] == 0 && p[3] == 255);
    }
    for (const auto tex : textures) r.destroy_texture(tex);
    d.scissor = {0, 0, cfg.width, cfg.height};

    // Each mip is a different solid colour, so sampling the wrong one is
    // observable even with magnification and constant texture coordinates.
    gfx::TextureData tex; tex.width = tex.height = 4; tex.levels = 3;
    for (uint32_t l = 0; l < 3; ++l)
        for (uint32_t i = 0; i < tex.level_width(l) * tex.level_height(l); ++i)
            for (uint32_t ch = 0; ch < 4; ++ch) tex.rgba.push_back(ch == l || ch == 3 ? 255 : 0);
    const auto id = r.create_texture(tex); d.textures[0] = id;
    cs = {}; cs.texture_modes = 1; cs.texture_dims[0] = 2; cs.final_abcd = 8; cs.final_efgh = 0x1800;
    auto& smp = d.samplers[0]; smp.mipmaps = true; smp.max_level = 2; smp.anisotropy = 0;
    for (const uint32_t minimum : {0u, 1u, 2u, 99u}) {
        smp.min_level = minimum;
        check(cs, minimum == 0 ? 255 : 0, minimum == 1 ? 255 : 0, minimum >= 2 ? 255 : 0, 255);
    }
    smp.mipmaps = false; check(cs, 255, 0, 0, 255); r.destroy_texture(id);

    // Texture sets are kept from frame to frame: one whose view is gone must
    // never be found for a new texture (a driver may give the new view the
    // old one's handle), and a set written again must hold the new texture.
    for (uint32_t round = 0; round < 6; ++round) {
        gfx::TextureData one; one.width = one.height = 1;
        one.rgba = {uint8_t(round & 1 ? 255 : 0), uint8_t(round & 2 ? 255 : 0), uint8_t(round & 4 ? 255 : 0), 255};
        const auto t = r.create_texture(one); d.textures[0] = t;
        check(cs, one.rgba[0], one.rgba[1], one.rgba[2], 255);
        check(cs, one.rgba[0], one.rgba[1], one.rgba[2], 255);  // the same set again
        r.destroy_texture(t);
    }
    // Textures drawn into between two parts of the frame's picture (the
    // characters' silhouettes) take one pass each and leave the back
    // buffer's open, one texture drawn again and again too, each draw that
    // samples it seeing what was in it then. What can't run before the
    // frame's draws (a texture that keeps what it held) still comes in order.
    {
        const auto pixel = [&](const gfx::Image& shot, uint32_t x) {
            const auto* p = &shot.rgba[(5 * shot.width + x) * 4];
            return std::array<int, 3>{p[0], p[1], p[2]};
        };
        const float red[4] = {1, 0, 0, 1}, green[4] = {0, 1, 0, 1}, blue[4] = {0, 0, 1, 1};
        const auto target = r.create_render_target(32, 32);
        d.textures[0] = target;
        const auto into = [&](const float* colour, const gfx::Rect* part) {
            r.set_render_target(target, 0);
            r.clear(part, part ? 1 : 0, gfx::kClearColor, colour, 1, 0);
            r.set_render_target(0, gfx::Renderer::kDeviceDepth);
        };
        const auto column = [&](int32_t x) { d.scissor = {x, 5, 1, 1}, draw(cs); };
        r.clear(nullptr, 0, gfx::kClearColor, black, 1, 0);
        d.textures[0] = 0, column(0), d.textures[0] = target;  // (the back buffer's pass begun)
        const auto before = r.counts();
        into(red, nullptr), column(1);
        into(green, nullptr), column(2);
        into(blue, nullptr), column(3);
        const auto after = r.counts();
        if (std::getenv("QILIN_TEST_THREADED") == nullptr) CHECK(after.passes - before.passes == 3 && after.early_passes - before.early_passes == 3);
        const gfx::Rect all_but_uv{0, 0, 32, 8};
        into(red, &all_but_uv), column(4);  // (blue where it's sampled, kept)
        for (int k = 0; k < 6; ++k) into(k & 1 ? green : red, nullptr), column(5 + k);  // more than run ahead in one submission
        const auto shot = r.read_back_buffer();
        const std::array<int, 3> R{255, 0, 0}, G{0, 255, 0}, B{0, 0, 255};
        CHECK(pixel(shot, 1) == R && pixel(shot, 2) == G && pixel(shot, 3) == B && pixel(shot, 4) == B);
        for (uint32_t k = 0; k < 6; ++k) CHECK(pixel(shot, 5 + k) == (k & 1 ? G : R));

        // More of them than there are images for: the images go round, the
        // back buffer's pass ended once a round, and each draw still sees
        // what its texture held then.
        r.clear(nullptr, 0, gfx::kClearColor, black, 1, 0);
        d.textures[0] = 0, column(0), d.textures[0] = target;
        const auto one_by_one = r.counts();
        const float* const three[3] = {red, green, blue};
        const auto place = [](int k) { return gfx::Rect{1 + k % 30, 5 + k / 30, 1, 1}; };
        for (int k = 0; k < 70; ++k) into(three[k % 3], nullptr), d.scissor = place(k), draw(cs);
        const auto rounds = r.counts();
        if (std::getenv("QILIN_TEST_THREADED") == nullptr)
            CHECK(rounds.passes - one_by_one.passes == 72 && rounds.early_passes - one_by_one.early_passes == 68);
        const auto round = r.read_back_buffer();
        for (int k = 0; k < 70; ++k) {
            const auto* p = &round.rgba[(size_t(place(k).y) * round.width + size_t(place(k).x)) * 4];
            CHECK((std::array<int, 3>{p[0], p[1], p[2]}) == (k % 3 == 0 ? R : k % 3 == 1 ? G : B));
        }

        // New texels for a texture no draw has sampled in this submission
        // leave the pass open; after a draw that has, they come after it.
        gfx::TextureData one;
        one.width = one.height = 1, one.rgba = {255, 0, 0, 255};
        const auto film = r.create_texture(one);
        d.textures[0] = film;
        r.clear(nullptr, 0, gfx::kClearColor, black, 1, 0), column(0);
        (void)r.read_back_buffer();
        r.clear(nullptr, 0, gfx::kClearColor, black, 1, 0);
        d.textures[0] = 0, column(0), d.textures[0] = film;
        const auto open = r.counts();
        one.rgba = {0, 255, 0, 255};
        CHECK(r.update_texture(film, one));
        column(1);
        if (std::getenv("QILIN_TEST_THREADED") == nullptr) CHECK(r.counts().passes == open.passes);
        one.rgba = {0, 0, 255, 255};
        CHECK(r.update_texture(film, one));
        column(2);
        // Sampled by a texture's pass, its texels written by the frame's commands just before.
        r.set_render_target(target, 0), r.clear(nullptr, 0, gfx::kClearColor, black, 1, 0);
        d.scissor = {0, 0, 32, 32}, draw(cs);
        r.set_render_target(0, gfx::Renderer::kDeviceDepth);
        d.textures[0] = target, column(3);
        const auto filmed = r.read_back_buffer();
        CHECK(pixel(filmed, 1) == G && pixel(filmed, 2) == B && pixel(filmed, 3) == B);

        // What a draw covers, told (DrawCmd::covers): the pass is that part
        // of the texture alone, and the rest holds the clear's 0 all the same,
        // in images that go round from draw to draw and frame to frame, where
        // a later draw needs more, and after one that didn't say.
        const auto wide = r.create_render_target(256, 128);
        const auto parts_before = r.counts().part_passes;
        for (int k = 0; k < 32; ++k) {
            const gfx::Rect at{k / 8 * 60 + (k * 37) % 50, k / 8 * 20 + (k * 23) % 50, 5, 6}, more{k / 8 * 60 + (k * 53) % 50, k / 8 * 20 + (k * 11) % 50, 7, 3};
            r.set_render_target(wide, 0), r.clear(nullptr, 0, gfx::kClearColor, black, 1, 0);
            d.textures[0] = film;  // (blue)
            d.scissor = d.covers = at, draw(cs);
            if (k % 3) d.scissor = d.covers = more, draw(cs);
            if (k == 3) d.covers = {}, draw(cs);
            d.covers = {};
            r.set_render_target(0, gfx::Renderer::kDeviceDepth);
            d.textures[0] = wide, column(3);
            if (k % 4 != 3) continue;
            const auto held = r.read_render_target(wide);
            const auto in = [](const gfx::Rect& p, int x, int y) { return x >= p.x && y >= p.y && x < p.x + int(p.w) && y < p.y + int(p.h); };
            int wrong = 0;
            for (int y = 0; y < 128; ++y)
                for (int x = 0; x < 256; ++x)
                    wrong += (held.rgba[(size_t(y) * 256 + size_t(x)) * 4 + 2] == 255) != (in(at, x, y) || (k % 3 && in(more, x, y)));
            CHECK(wrong == 0);
            if (k % 8 == 7) r.present();
        }
        if (std::getenv("QILIN_TEST_THREADED") == nullptr && !r.device_name().contains("Apple"))  // (Metal has no such passes)
            CHECK(r.counts().part_passes - parts_before >= 12);
        r.destroy_texture(wide);
        r.destroy_texture(film), r.destroy_texture(target);
        d.scissor = {0, 0, cfg.width, cfg.height};
    }
    d.textures[0] = 0;

    // The vertex block is put in the ring again only when a constant the
    // program reads changes: the colour comes from c4 (vec4 100); c0 (96),
    // which it doesn't read, changes between the draws too.
    {
        gfx::vsh::Program cp;
        gfx::vsh::Instruction pos{}, col{};
        pos.mac = gfx::vsh::Mac::Mov; pos.a.kind = gfx::vsh::Src::Input; pos.a.index = 0;
        pos.out_mask = 0xF; pos.out_address = gfx::vsh::kPos;
        col.mac = gfx::vsh::Mac::Mov; col.a.kind = gfx::vsh::Src::Const; col.constant = 100;
        col.out_mask = 0xF; col.out_address = gfx::vsh::kD0; col.final = true;
        cp.code = {pos, col};
        const auto cvs = gfx::nv2a::vertex_program(cp, inputs);
        const gfx::DrawCmd saved = d;
        d.vs_key = 10000 - 1; d.vs_code = &cvs; d.vs_program = &cp;
        cs = {}; cs.final_abcd = 4; cs.final_efgh = 0x1400;  // the diffuse colour, out
        const float colours[4][4] = {{1, 0, 0, 1}, {1, 0, 0, 1}, {0, 0, 1, 1}, {0, 0, 1, 1}};
        for (uint32_t i = 0; i < 4; ++i) {
            std::copy_n(colours[i], 4, &vsu[100 * 4]);
            vsu[96 * 4] = float(i);  // unread
            check(cs, int(colours[i][0] * 255), 0, int(colours[i][2] * 255), 255);
        }
        std::fill_n(&vsu[96 * 4], 8, 0.0f);
        // By their numbers (DrawCmd::vs_uniforms_id), in one frame, a column
        // each: another program with the same number that reads what the
        // first didn't; a new number for a change the program doesn't read,
        // then one that reads it; and none.
        auto cp2 = cp;
        cp2.code[1].constant = 101;
        const auto cvs2 = gfx::nv2a::vertex_program(cp2, inputs);
        cs = {}; cs.final_abcd = 4; cs.final_efgh = 0x1400;
        struct Step {
            uint64_t id;
            bool second;  // reads c5 (vec4 101), not c4
            float c4[4], c5[4];
        };
        const Step steps[] = {{1, false, {1, 0, 0, 1}, {0, 1, 0, 1}}, {1, true, {1, 0, 0, 1}, {0, 1, 0, 1}}, {2, false, {1, 0, 0, 1}, {0, 0, 1, 1}},
                              {3, false, {0, 0, 1, 1}, {0, 0, 1, 1}}, {4, false, {0, 0, 1, 1}, {1, 1, 0, 1}}, {4, true, {0, 0, 1, 1}, {1, 1, 0, 1}},
                              {4, false, {0, 0, 1, 1}, {1, 1, 0, 1}}, {0, false, {0, 1, 0, 1}, {1, 1, 0, 1}}};
        r.clear(nullptr, 0, gfx::kClearColor, black, 1, 0);
        for (uint32_t i = 0; i < std::size(steps); ++i) {
            const Step& s = steps[i];
            std::copy_n(s.c4, 4, &vsu[100 * 4]), std::copy_n(s.c5, 4, &vsu[101 * 4]);
            d.vs_uniforms_id = s.id;
            d.vs_key = s.second ? 10000 - 2 : 10000 - 1, d.vs_code = s.second ? &cvs2 : &cvs, d.vs_program = s.second ? &cp2 : &cp;
            d.scissor = {int32_t(i * 4), 0, 4, 8};
            draw(cs);
        }
        const auto columns = r.read_back_buffer();
        for (uint32_t i = 0; i < std::size(steps); ++i)
            for (uint32_t k = 0; k < 3; ++k) CHECK(columns.rgba[(5 * columns.width + i * 4 + 2) * 4 + k] == (steps[i].second ? steps[i].c5 : steps[i].c4)[k] * 255);
        std::fill_n(&vsu[100 * 4], 8, 0.0f);
        d = saved;
    }

    // Vertex planes: arena runs at vertex indices of their own, drawn by
    // their first vertex with the bindings as they were; with the draw's own
    // vertices or 16-bit indices; and a draw of more vertices than a slot has.
    {
        const gfx::DrawCmd saved = d;
        cs = {}; cs.final_abcd = 4; cs.final_efgh = 0x1400;  // the diffuse colour, out
        const auto diffuse_fs = gfx::nv2a::combiners(cs);
        d.fs_key = key++; d.fs_code = &diffuse_fs;
        d.constant_inputs = inputs & ~1u & ~(1u << 3);  // positions and diffuse per vertex
        d.indices = nullptr, d.index_count = 0;
        auto expect = [&](int wr, int wg, int wb) {
            const auto shot = r.read_back_buffer(); const auto* p = &shot.rgba[(5 * shot.width + 5) * 4];
            const int want[] = {wr, wg, wb, 255};
            for (int i = 0; i < 4; ++i) CHECK(std::abs(int(p[i]) - want[i]) <= 1);
            if (std::abs(int(p[0]) - wr) > 1 || std::abs(int(p[1]) - wg) > 1 || std::abs(int(p[2]) - wb) > 1)
                std::fprintf(stderr, "vertex planes: got %u %u %u %u, expected %d %d %d 255\n", p[0], p[1], p[2], p[3], wr, wg, wb);
        };
        auto draw_one = [&] { r.clear(nullptr, 0, gfx::kClearColor, black, 1, 0); r.draw(d); };
        uint32_t runs[2] = {};
        const float colours[3][4] = {{1, 0, 0, 1}, {0, 0, 1, 1}, {0, 1, 0, 1}};
        for (uint32_t i = 0; i < 2; ++i) {
            CHECK(r.arena_alloc(i ? 10 : 3, &runs[i]));
            float* pos = r.arena_attribute(0, runs[i]);
            float* col = r.arena_attribute(3, runs[i]);
            for (uint32_t v = 0; v < (i ? 10u : 3u); ++v) {
                std::copy_n(positions[v % 3], 4, pos + 4 * v);
                std::copy_n(colours[i], 4, col + 4 * v);
            }
        }
        d.arena[0] = d.arena[3] = runs[1]; draw_one(); expect(0, 0, 255);
        d.arena[0] = d.arena[3] = runs[0]; draw_one(); expect(255, 0, 0);
        // Four draws of the two runs: the first binds the planes, the others nothing.
        const auto before = r.counts();
        r.clear(nullptr, 0, gfx::kClearColor, black, 1, 0);
        for (uint32_t k = 0; k < 4; ++k) d.arena[0] = d.arena[3] = runs[k & 1], r.draw(d);
        expect(0, 0, 255);
        const auto after = r.counts();
        CHECK(after.draws - before.draws == 4 && after.vertex_bind_draws - before.vertex_bind_draws <= 1);
        // Positions in the arena, the colours the draw's own, and the reverse.
        const float green[3][4] = {{0, 1, 0, 1}, {0, 1, 0, 1}, {0, 1, 0, 1}};
        d.arena[0] = runs[1], d.arena[3] = gfx::DrawCmd::kNoArena, d.attributes[3] = &green[0][0];
        draw_one(); expect(0, 255, 0);
        d.arena[0] = gfx::DrawCmd::kNoArena, d.arena[3] = runs[0];
        draw_one(); expect(255, 0, 0);
        // 16-bit indices naming vertices 7-9 of the run, the base vertex taking 7 off.
        const uint16_t idx[3] = {7, 8, 9};
        d.arena[0] = d.arena[3] = runs[1], d.indices_u16 = idx, d.index_count = 3, d.base_vertex = -7;
        draw_one(); expect(0, 0, 255);
        // A command buffer whose first draw isn't indexed, in the slot of one
        // that bound the indices: its indexed draws bind them again (the
        // validation layer names a draw that doesn't).
        for (int k = 0; k < 4; ++k) {  // (each slot in turn)
            (void)r.read_back_buffer();
            d.indices_u16 = nullptr, d.index_count = 0, d.base_vertex = 0, d.arena[0] = d.arena[3] = runs[0];
            draw_one();
            d.indices_u16 = idx, d.index_count = 3, d.base_vertex = -7, d.arena[0] = d.arena[3] = runs[1];
            r.draw(d); expect(0, 0, 255);
        }
        d.indices_u16 = nullptr, d.index_count = 0, d.base_vertex = 0;
        // 280,000 vertices of the draw's own (the first three the triangle):
        // more than a piece of the planes holds, so in buffers of their own.
        std::vector<float> many_pos(280000 * 4, 0.0f), many_col(280000 * 4, 0.0f);
        for (size_t v = 0; v < 280000; ++v) std::copy_n(positions[v < 3 ? v : 0], 4, &many_pos[v * 4]), std::copy_n(colours[2], 4, &many_col[v * 4]);
        d.arena[0] = d.arena[3] = gfx::DrawCmd::kNoArena, d.attributes[0] = many_pos.data(), d.attributes[3] = many_col.data();
        d.vertex_count = 280000;
        for (int k = 0; k < 2; ++k) draw_one(), expect(0, 255, 0);
        // The planes a room's start fills, made on a builder's thread since the
        // first run was kept: with the largest arena eight pieces of it and two
        // for each slot, for 14 attributes.
        uint32_t made = r.counts().planes;
        for (int still = 0; still < 25; ++still) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            if (const uint32_t now = r.counts().planes; now != made) made = now, still = 0;
        }
        // With the arena full, draws of 120,000 vertices: the third finds the
        // slot's vertices used and no room in the arena, so the next
        // submission's slot takes it.
        std::vector<std::pair<uint32_t, uint32_t>> taken;
        for (uint32_t size = 1u << 16, at = 0; size; size /= 2)
            while (r.arena_alloc(size, &at)) taken.push_back({at, size});
        CHECK(r.counts().arena_peak >= 1u << 19);  // (all of it, within its pieces)
        // Each later draw without room is told so at once, a run given back and not yet free among them.
        if (!taken.empty()) {
            const auto [back_at, back_size] = taken.back();
            taken.pop_back();
            r.arena_free(back_at, back_size);
            const uint64_t searches = r.counts().arena_searches;
            uint32_t none = 0;
            for (uint32_t k = 0; k < 1000; ++k) CHECK(!r.arena_alloc(1 + k, &none));
            CHECK(r.counts().arena_searches == searches);
        }
        if (r.counts().arena_peak > 1u << 20 && !std::getenv("QILIN_SYNC_PIPELINES")) CHECK(made >= 14 * (8 + 2 * 2));
        d.vertex_count = 120000;
        r.clear(nullptr, 0, gfx::kClearColor, black, 1, 0);
        for (int k = 0; k < 3; ++k) r.draw(d);
        expect(0, 255, 0);
        for (auto [at, size] : taken) r.arena_free(at, size);
        r.arena_free(runs[0], 3), r.arena_free(runs[1], 10);
        (void)r.read_back_buffer();  // (the arena's vertices back once that's done)
        // A full arena that said no has room again for as much as it had.
        uint32_t again = 0;
        const bool room = r.arena_alloc(1u << 16, &again);
        CHECK(room);
        if (room) r.arena_free(again, 1u << 16);
        (void)r.read_back_buffer();
        // 192 draws of 3,000 vertices in one submission, each a triangle in a
        // cell of its own in its own colour: the draw's own vertices (more
        // than a slot has, the rest in the arena), or an arena run given back
        // as soon as it's drawn (as Direct3D does with a run that changed).
        r.clear(nullptr, 0, gfx::kClearColor, black, 1, 0);
        d.vertex_count = 3000;
        std::vector<float> cell_pos(3000 * 4), cell_col(3000 * 4);
        auto cell_colour = [](uint32_t i, uint32_t j) { return std::array<int, 3>{int(i * 16), int(j * 20), int((i + j) & 1 ? 200 : 60)}; };
        for (uint32_t k = 0; k < 192; ++k) {  // 4-pixel cells, 16 across and 12 down
            const uint32_t i = k % 16, j = k / 16;
            const float x = float(i * 4), y = float(j * 4);
            const auto rgb = cell_colour(i, j);
            const float tri[3][4] = {{x, y, .5f, 1}, {x + 4, y, .5f, 1}, {x, y + 4, .5f, 1}};
            for (size_t v = 0; v < 3000; ++v) {
                std::copy_n(tri[v < 3 ? v : 0], 4, &cell_pos[v * 4]);
                for (int ch = 0; ch < 3; ++ch) cell_col[v * 4 + size_t(ch)] = float(rgb[size_t(ch)]) / 255.0f;
                cell_col[v * 4 + 3] = 1;
            }
            if (k & 1) {
                uint32_t at = 0;
                CHECK(r.arena_alloc(3000, &at));
                std::copy(cell_pos.begin(), cell_pos.end(), r.arena_attribute(0, at));
                std::copy(cell_col.begin(), cell_col.end(), r.arena_attribute(3, at));
                d.arena[0] = d.arena[3] = at;
                r.draw(d);
                r.arena_free(at, 3000);
            } else {
                d.arena[0] = d.arena[3] = gfx::DrawCmd::kNoArena, d.attributes[0] = cell_pos.data(), d.attributes[3] = cell_col.data();
                r.draw(d);
            }
        }
        {
            const auto grid = r.read_back_buffer();
            uint32_t wrong = 0;
            for (uint32_t k = 0; k < 192 && grid.width >= 64 && grid.height >= 48; ++k) {
                const uint32_t i = k % 16, j = k / 16;
                const auto rgb = cell_colour(i, j);
                const uint8_t* p = &grid.rgba[((j * 4 + 1) * size_t(grid.width) + i * 4 + 1) * 4];
                for (int ch = 0; ch < 3; ++ch) wrong += std::abs(int(p[ch]) - rgb[size_t(ch)]) > 1;
            }
            CHECK(wrong == 0);
        }
        d = saved;
    }
    CHECK(r.validation_errors() == 0);
    std::puts("graphics regressions: combiners, back faces, depth/stencil, pass ordering, texture sets, mip limits and vertex planes passed");
}
}  // namespace

// The check of the recorded state itself (state_guard.hpp), no GPU needed:
// a command buffer that never set the depth bias a draw wants is named, as is
// state another pass's pipeline undid and state left from another draw.
void state_guard_checks() {
    using gfx::state_guard::CommandState;
    using gfx::state_guard::DynamicState;
    const VkPipeline game = VkPipeline(uintptr_t(1)), other_game = VkPipeline(uintptr_t(2)), pass = VkPipeline(uintptr_t(3));
    DynamicState plain, biased;
    biased.bias_on = VK_TRUE, biased.bias = -128, biased.slope = -1;
    auto set_all = [](CommandState& s) {
        for (uint32_t p = 0; p < CommandState::kPieces; ++p)
            if (p != CommandState::kBias) (void)s.set(CommandState::Piece(p));
    };
    CommandState s;
    CHECK(s.draw(game, plain).empty());  // not seen from its start: nothing is known, nothing said
    s.begin();
    s.bind(game), set_all(s);
    CHECK(s.draw(game, plain).empty());
    s.set(CommandState::kBiasOn).bias_on = VK_TRUE;
    CHECK(s.draw(game, biased) == "depth bias never set in this command buffer");
    CHECK(!s.holds(CommandState::kBias));
    DynamicState& held = s.set(CommandState::kBias);
    held.bias = -128, held.slope = -1;
    CHECK(s.draw(game, biased).empty() && s.holds(CommandState::kBias));
    s.bind(other_game);  // the game's own pipelines keep the dynamic state
    CHECK(s.draw(other_game, biased).empty());
    biased.slope = -2;
    CHECK(s.draw(other_game, biased) == "depth bias another draw's");
    biased.slope = -1;
    s.bind(pass), s.bind(game);  // one that has it fixed doesn't
    CHECK(s.draw(game, biased).contains("depth bias not set since another pass's pipeline"));
    s.begin();  // nor does the next command buffer
    s.bind(game), set_all(s);
    s.set(CommandState::kBiasOn).bias_on = VK_TRUE;
    CHECK(s.draw(game, biased) == "depth bias never set in this command buffer");
}

// What the projected shadows ask of the renderer (host/d3d.cpp,
// is_floor_projection): the floor drawn again by another vertex program and
// from another mesh passes the depth test everywhere, with the depth bias
// they get, at every render resolution and in every command buffer; and one
// target cleared, drawn and sampled for one character after another within a
// frame gives each its own silhouette.
void shadow_regressions(gfx::Renderer& r, const gfx::Config& cfg) {
    namespace vsh = gfx::vsh;
    namespace nv2a = gfx::nv2a;
    using Row = std::array<double, 4>;
    using Matrix = std::array<Row, 4>;  // rows, on column vectors
    const uint32_t was_x = r.resolution_scale_x(), was_y = r.resolution_scale_y(), errors = r.validation_errors();
    const float black[4] = {0, 0, 0, 1};

    // ---- The two programs: v0 through one matrix (c0-c3), or first into
    // the world (c10-c13) and then through the camera's (c0-c3), each with
    // the screen-space end XGAssembleShader gives every program.
    auto dp4 = [](vsh::Src from, uint8_t index, uint8_t constant, uint32_t column, bool to_position) {
        vsh::Instruction in{};
        in.mac = vsh::Mac::Dp4;
        in.a.kind = from, in.a.index = index, in.b.kind = vsh::Src::Const, in.constant = uint8_t(constant + column);
        const uint8_t mask = uint8_t(8u >> column);
        if (to_position) in.out_mask = mask, in.out_address = vsh::kPos;
        else in.temp = 0, in.mac_temp_mask = mask;
        return in;
    };
    vsh::Instruction divide{}, place{};  // mul oPos.xyz, r12, c-38 + rcc r1.x, r12.w; mad oPos.xyz, r12, r1.x, c-37
    divide.mac = vsh::Mac::Mul, divide.ilu = vsh::Ilu::Rcc;
    divide.a.index = 12, divide.b.kind = vsh::Src::Const, divide.constant = 58, divide.c.index = 12;
    for (uint8_t& lane : divide.c.swizzle) lane = 3;
    divide.out_mask = 0xE, divide.out_address = vsh::kPos, divide.ilu_temp_mask = 8;
    place.mac = vsh::Mac::Mad;
    place.a.index = 12, place.b.index = 1, place.c.kind = vsh::Src::Const, place.constant = 59;
    for (uint8_t& lane : place.b.swizzle) lane = 0;
    place.out_mask = 0xE, place.out_address = vsh::kPos, place.final = true;
    vsh::Program direct, by_world;
    for (uint32_t k = 0; k < 4; ++k) direct.code.push_back(dp4(vsh::Src::Input, 0, 0, k, true));
    for (uint32_t k = 0; k < 4; ++k) by_world.code.push_back(dp4(vsh::Src::Input, 0, 10, k, false));
    for (uint32_t k = 0; k < 4; ++k) by_world.code.push_back(dp4(vsh::Src::Temp, 0, 0, k, true));
    for (vsh::Program* p : {&direct, &by_world}) p->code.push_back(divide), p->code.push_back(place);
    const auto direct_vs = nv2a::vertex_program(direct, 1), by_world_vs = nv2a::vertex_program(by_world, 1);
    nv2a::CombinerSetup flat{};
    flat.final_abcd = 1, flat.final_efgh = 0x1400;  // the final combiner's C0
    const auto flat_fs = nv2a::combiners(flat);

    // The camera 6 above the floor, 20 back, looking down at it; planes 1 and 500.
    const double pitch = 0.3, focal = 1.8, near_z = 1, far_z = 500;
    const double cp = std::cos(pitch), sp = std::sin(pitch), q = far_z / (far_z - near_z);
    const double eye_y = 6, eye_z = -20;
    const Row up{0, cp, sp, -(cp * eye_y + sp * eye_z)}, ahead{0, -sp, cp, sp * eye_y - cp * eye_z};
    Matrix camera{};
    camera[0][0] = focal * cfg.height / cfg.width;
    for (size_t k = 0; k < 4; ++k) camera[1][k] = up[k] * focal, camera[2][k] = ahead[k] * q, camera[3][k] = ahead[k];
    camera[2][3] -= near_z * q;
    // The receivers' own space: turned, scaled and moved, the floor not at its zero.
    const double turn = 0.7, size = 1.37, ct = std::cos(turn), st = std::sin(turn);
    const Matrix world{Row{size * ct, 0, size * st, 5.3}, Row{0, size, 0, 2.7}, Row{-size * st, 0, size * ct, -7.1}, Row{0, 0, 0, 1}};

    std::vector<float> vsu(nv2a::kVsUniformVec4s * 4, 0), fsu(nv2a::kFsUniformVec4s * 4, 0);
    vsu[nv2a::kVsPixels * 4] = vsu[nv2a::kVsPixels * 4 + 1] = 1;
    auto screen = [&](uint32_t w, uint32_t h) {
        vsu[nv2a::kVsScreen * 4] = 2.0f / float(w), vsu[nv2a::kVsScreen * 4 + 1] = 2.0f / float(h), vsu[nv2a::kVsScreen * 4 + 2] = 1;
    };
    screen(cfg.width, cfg.height);
    for (size_t k = 0; k < 4; ++k)
        for (size_t n = 0; n < 4; ++n) vsu[k * 4 + n] = float(camera[k][n]), vsu[(10 + k) * 4 + n] = float(world[k][n]);
    const float half_w = float(cfg.width) / 2, half_h = float(cfg.height) / 2;
    const float to_screen[8] = {half_w, -half_h, 1, 1, half_w, half_h, 0, 0};
    std::copy(std::begin(to_screen), std::end(to_screen), vsu.begin() + 58 * 4);
    for (int k = 0; k < 4; ++k) fsu[nv2a::kFsTexScale * 4 + k] = 1;

    using Vertices = std::vector<std::array<float, 4>>;
    auto put = [](Vertices& to, double x, double y, double z) { to.push_back({float(x), float(y), float(z), 1}); };
    auto put_local = [&](Vertices& to, double x, double z) {  // a point of the floor, in the receivers' space
        const double dx = x - 5.3, dz = z + 7.1;
        put(to, (ct * dx - st * dz) / size, -2.7 / size, (st * dx + ct * dz) / size);
    };
    Vertices floor, wall, cells;
    for (const auto& [x, z] : {std::pair{-60.0, -15.0}, {-60.0, 90.0}, {60.0, 90.0}, {-60.0, -15.0}, {60.0, 90.0}, {60.0, -15.0}}) put(floor, x, 0, z);
    // Something in front of the floor, off the ground: no shadow falls on it.
    for (const auto& [x, y] : {std::pair{-3.0, 1.5}, {-3.0, 4.0}, {-1.0, 4.0}, {-3.0, 1.5}, {-1.0, 4.0}, {-1.0, 1.5}}) put(wall, x, y, -4);
    constexpr int kCells = 7;
    for (int i = 0; i < kCells; ++i)
        for (int j = 0; j < kCells; ++j) {
            const double x0 = -7 + 2.0 * i, x1 = x0 + 2, z0 = -9 + 3.0 * j, z1 = z0 + 3;
            // Each cell cut along the other diagonal than the last.
            const std::array<std::pair<double, double>, 4> at = {{{x0, z0}, {x0, z1}, {x1, z1}, {x1, z0}}};
            for (const int k : (i + j) % 2 ? std::array{0, 1, 2, 0, 2, 3} : std::array{1, 2, 3, 1, 3, 0})
                put_local(cells, at[size_t(k)].first, at[size_t(k)].second);
        }

    gfx::DrawCmd base;
    base.fs_key = 20001, base.fs_code = &flat_fs;
    base.inputs = 1;
    base.vs_uniforms = vsu.data(), base.fs_uniforms = fsu.data();
    base.scissor = {0, 0, cfg.width, cfg.height};
    base.depth_compare = gfx::Compare::LessEqual;
    auto draw = [&](gfx::DrawCmd d, const Vertices& v, float red, float green, float blue) {
        d.attributes[0] = v[0].data(), d.vertex_count = uint32_t(v.size());
        const float colour[4] = {red, green, blue, 1};
        std::copy(std::begin(colour), std::end(colour), fsu.begin() + nv2a::kFsFinalC0 * 4);
        r.draw(d);
    };
    auto draw_scene = [&] {
        gfx::DrawCmd d = base;
        d.vs_key = 20002, d.vs_code = &direct_vs;
        d.depth_test = d.depth_write = true;
        draw(d, floor, 1, 0, 0);
        draw(d, wall, 0, 0, 1);
    };
    auto draw_projection = [&](bool tested) {  // with the state and the bias translate_state gives one
        gfx::DrawCmd d = base;
        d.vs_key = 20003, d.vs_code = &by_world_vs;
        d.depth_test = tested, d.floor_projection = true;
        d.depth_bias = -128, d.depth_slope = -1;
        draw(d, cells, 0, 1, 0);
    };
    auto clear = [&] { r.clear(nullptr, 0, gfx::kClearColor | gfx::kClearDepth | gfx::kClearStencil, black, 1, 0); };
    r.set_render_target(0, gfx::Renderer::kDeviceDepth);
    // Everywhere the projection falls, but for what stands in front of it:
    // the scene without it, and with it and no depth test, say where.
    auto check_projection = [&](const gfx::Image& bare, const gfx::Image& untested, const gfx::Image& im, const char* what) {
        uint32_t covered = 0, missing = 0, in_front = 0, over = 0;
        for (uint32_t y = 0; y < cfg.height; ++y)
            for (uint32_t x = 0; x < cfg.width; ++x) {
                if (pixel_is(bare, x, y, 255, 0, 0, 255) && pixel_is(untested, x, y, 0, 255, 0, 255)) ++covered, missing += !pixel_is(im, x, y, 0, 255, 0, 255);
                if (pixel_is(bare, x, y, 0, 0, 255, 255) && pixel_is(untested, x, y, 0, 255, 0, 255)) ++in_front, over += !pixel_is(im, x, y, 0, 0, 255, 255);
            }
        if (missing || over || covered < 200 || in_front < 10)
            std::fprintf(stderr, "projected on the floor, %s: %u of %u pixels missing, %u of %u over what's in front\n", what, missing, covered, over, in_front);
        CHECK(covered >= 200 && missing == 0);
        CHECK(in_front >= 10 && over == 0);
    };
    for (const auto& [sx, sy] : {std::pair{1u, 1u}, {2u, 2u}, {3u, 2u}, {4u, 4u}}) {
        r.set_resolution_scale(sx, sy);
        clear(), draw_scene();
        const gfx::Image bare = r.read_back_buffer();
        clear(), draw_scene(), draw_projection(false);
        const gfx::Image untested = r.read_back_buffer();
        clear(), draw_scene(), draw_projection(true);
        check_projection(bare, untested, r.read_back_buffer(), (std::to_string(sx) + "x" + std::to_string(sy)).c_str());
        // Command buffers that start with draws without a bias and then draw
        // one with the last command buffer's: each sets it for itself. (With
        // the bias left as it was, a GPU may still get it right; the check of
        // the recorded state, counted in validation_errors, doesn't.)
        r.watch_recorded(true);
        for (int buffer = 0; buffer < 3; ++buffer) {
            r.flush();
            clear(), draw_scene(), draw_projection(true);
            r.flush();
            const auto recorded = r.take_recorded();
            CHECK(recorded.size() == 1);
            for (const auto& d : recorded) {
                CHECK(d.floor_projection && d.depth_test && d.draw == 3 && d.wrong.empty());
                CHECK(d.bias_on && d.bias_held && d.bias == -128 && d.slope == -float(std::max(sx, sy)));
            }
        }
        r.watch_recorded(false);
        CHECK(r.take_recorded().empty());
        check_projection(bare, untested, r.read_back_buffer(), "in a later command buffer");
        CHECK(r.validation_errors() == errors);
    }

    // ---- One target for every character: cleared whole, a silhouette drawn
    // (column k of 8, in its own colour), then sampled PROJECT2D onto the
    // back buffer, eight times in a frame, over two frames.
    vsh::Program pass;
    for (const auto& [input, output] : {std::pair{0u, vsh::kPos}, {3u, vsh::kD0}, {9u, vsh::kT0}}) {
        vsh::Instruction mov{};
        mov.mac = vsh::Mac::Mov, mov.a.kind = vsh::Src::Input, mov.a.index = uint8_t(input);
        mov.out_mask = 0xF, mov.out_address = uint8_t(output);
        pass.code.push_back(mov);
    }
    pass.code.back().final = true;
    const auto pass_vs = nv2a::vertex_program(pass, 1u | 1u << 3 | 1u << 9);
    nv2a::CombinerSetup coloured{}, sampled{};
    coloured.final_abcd = 4, coloured.final_efgh = 0x1400;  // v0
    sampled.combiner_count = 1, sampled.texture_modes = 1, sampled.texture_dims[0] = 2;
    sampled.rgb_inputs[0] = 0x08040000, sampled.alpha_inputs[0] = 0x18140000;  // t0 * v0
    sampled.rgb_outputs[0] = sampled.alpha_outputs[0] = 0xC00;
    sampled.final_abcd = 0xC, sampled.final_efgh = 0x1C00;
    const auto coloured_fs = nv2a::combiners(coloured), sampled_fs = nv2a::combiners(sampled);
    constexpr uint32_t kSide = 8;  // the target's, and a character's place on the back buffer
    auto quad = [&](gfx::DrawCmd d, float x0, float y0, float x1, float y1, const float colour[4]) {
        const float at[6][4] = {{x0, y0, 0.5f, 1}, {x1, y0, 0.5f, 1}, {x1, y1, 0.5f, 1}, {x0, y0, 0.5f, 1}, {x1, y1, 0.5f, 1}, {x0, y1, 0.5f, 1}};
        const float uv[6][4] = {{0, 0, 0, 2}, {2, 0, 0, 2}, {2, 2, 0, 2}, {0, 0, 0, 2}, {2, 2, 0, 2}, {0, 2, 0, 2}};  // (0 to 1, over q = 2)
        d.vs_key = 20004, d.vs_code = &pass_vs;
        d.inputs = 1u | 1u << 3 | 1u << 9, d.constant_inputs = 1u << 3;
        d.vertex_count = 6, d.attributes[0] = &at[0][0], d.attributes[3] = colour, d.attributes[9] = &uv[0][0];
        r.draw(d);
    };
    const float nothing[4] = {0, 0, 0, 0}, white[4] = {1, 1, 1, 1};
    for (const uint32_t scale : {1u, 2u}) {
        r.set_resolution_scale(scale, scale);
        const uint32_t target = r.create_render_target(kSide, kSide);
        for (int frame = 0; frame < 2; ++frame) {
            if (frame) r.present();
            r.set_render_target(0, gfx::Renderer::kDeviceDepth);
            clear();
            const uint32_t places = std::min(8u, cfg.width / kSide);
            for (uint32_t k = 0; k < places; ++k) {
                const float colour[4] = {float(k & 1), float(k >> 1 & 1), 1, 1};
                gfx::DrawCmd d = base;
                r.set_render_target(target, 0);
                r.clear(nullptr, 0, gfx::kClearColor, nothing, 1, 0);
                screen(kSide, kSide);
                d.fs_key = 20005, d.fs_code = &coloured_fs, d.scissor = {0, 0, kSide, kSide};
                quad(d, float(k), 0, float(k + 1), float(kSide), colour);
                r.set_render_target(0, gfx::Renderer::kDeviceDepth);
                screen(cfg.width, cfg.height);
                d.fs_key = 20006, d.fs_code = &sampled_fs, d.scissor = base.scissor;
                d.textures[0] = target;
                d.samplers[0].mag = d.samplers[0].min = gfx::Filter::Nearest;
                d.samplers[0].u = d.samplers[0].v = gfx::Address::Clamp;
                quad(d, float(k * kSide), 8, float((k + 1) * kSide), float(8 + kSide), white);
            }
            const gfx::Image im = r.read_back_buffer();
            uint32_t wrong = 0;
            for (uint32_t k = 0; k < places; ++k)
                for (uint32_t y = 0; y < kSide; ++y)
                    for (uint32_t x = 0; x < kSide; ++x) {
                        const uint8_t* p = &im.rgba[(size_t(8 + y) * im.width + k * kSide + x) * 4];
                        const bool in = x == k;
                        wrong += p[0] != (in && (k & 1) ? 255 : 0) || p[1] != (in && (k >> 1 & 1) ? 255 : 0) || p[2] != (in ? 255 : 0);
                    }
            if (wrong) std::fprintf(stderr, "one target for every silhouette, %ux, frame %d: %u pixels wrong\n", scale, frame, wrong);
            CHECK(places == 8 && wrong == 0);
        }
        r.destroy_texture(target);
    }
    r.set_resolution_scale(was_x, was_y);
    CHECK(r.validation_errors() == errors);
    std::puts("projected shadows: on the floor whole at every scale and in every command buffer, each with its own silhouette");
}

// FSR 3 with a room drawn twice, turned over for the mirror of its floor and,
// after a clear of the depth, as it is: what moves in the mirror, nearer by
// its own depth than the room, leaves no motion on the room's still stripes.
void mirror_moves(gfx::Renderer& r, const gfx::Config& cfg) {
    namespace vsh = gfx::vsh;
    namespace nv2a = gfx::nv2a;
    const uint32_t errors = r.validation_errors();
    vsh::Program program;  // v0 through c0-c3
    for (uint32_t k = 0; k < 4; ++k) {
        vsh::Instruction in{};
        in.mac = vsh::Mac::Dp4;
        in.a.kind = vsh::Src::Input, in.b.kind = vsh::Src::Const, in.constant = uint8_t(k);
        in.out_mask = uint8_t(8u >> k), in.out_address = vsh::kPos;
        program.code.push_back(in);
    }
    vsh::Instruction divide{}, place{};
    divide.mac = vsh::Mac::Mul, divide.ilu = vsh::Ilu::Rcc;
    divide.a.index = 12, divide.b.kind = vsh::Src::Const, divide.constant = 58, divide.c.index = 12;
    for (uint8_t& lane : divide.c.swizzle) lane = 3;
    divide.out_mask = 0xE, divide.out_address = vsh::kPos, divide.ilu_temp_mask = 8;
    place.mac = vsh::Mac::Mad;
    place.a.index = 12, place.b.index = 1, place.c.kind = vsh::Src::Const, place.constant = 59;
    for (uint8_t& lane : place.b.swizzle) lane = 0;
    place.out_mask = 0xE, place.out_address = vsh::kPos, place.final = true;
    program.code.push_back(divide), program.code.push_back(place);
    const auto vs = nv2a::vertex_program(program, 1);
    nv2a::CombinerSetup flat{};
    flat.final_abcd = 1, flat.final_efgh = 0x1400;  // the final combiner's C0
    const auto fs = nv2a::combiners(flat);

    std::vector<float> vsu(nv2a::kVsUniformVec4s * 4, 0), fsu(nv2a::kFsUniformVec4s * 4, 0);
    vsu[nv2a::kVsPixels * 4] = vsu[nv2a::kVsPixels * 4 + 1] = 1;
    vsu[nv2a::kVsScreen * 4] = 2.0f / float(cfg.width), vsu[nv2a::kVsScreen * 4 + 1] = 2.0f / float(cfg.height), vsu[nv2a::kVsScreen * 4 + 2] = 1;
    vsu[0] = vsu[5] = vsu[10] = vsu[15] = 1;
    const float half_w = float(cfg.width) / 2, half_h = float(cfg.height) / 2;
    const float to_screen[8] = {half_w, -half_h, 1, 1, half_w, half_h, 0, 0};
    std::copy(std::begin(to_screen), std::end(to_screen), vsu.begin() + 58 * 4);
    for (int k = 0; k < 4; ++k) fsu[nv2a::kFsTexScale * 4 + k] = 1;
    std::vector<float> before = vsu;
    before[3] = 14 / half_w;  // 14 pixels beside where it is now

    using Vertices = std::vector<std::array<float, 4>>;
    const auto box = [&](Vertices& to, float x0, float x1, float z) {
        for (const auto& [x, y] : {std::pair{x0, -1.0f}, {x0, 1.0f}, {x1, 1.0f}, {x0, -1.0f}, {x1, 1.0f}, {x1, -1.0f}}) to.push_back({x, y, z, 1});
    };
    Vertices mirror, wall, stripes;
    box(mirror, -1, 1, 0.3f), box(wall, -1, 1, 0.6f);
    for (uint32_t x = 0; x + 5 < cfg.width; x += 11) box(stripes, float(x) / half_w - 1, float(x + 5) / half_w - 1, 0.5f);
    const auto draw = [&](const Vertices& v, float light, bool moves) {
        gfx::DrawCmd d;
        d.vs_key = 20009, d.vs_code = &vs, d.vs_program = &program, d.fs_key = 20001, d.fs_code = &fs;
        d.inputs = 1, d.attributes[0] = v[0].data(), d.vertex_count = uint32_t(v.size());
        for (size_t k = 0; k < 4; ++k) fsu[nv2a::kFsFinalC0 * 4 + k] = k < 3 ? light : 1;
        d.vs_uniforms = vsu.data(), d.fs_uniforms = fsu.data();
        if (moves) d.vs_uniforms_before = before.data();
        d.depth_test = d.depth_write = true;
        d.scissor = {0, 0, cfg.width, cfg.height};
        r.draw(d);
    };
    const gfx::Picture was = r.picture();
    const float black[4] = {0, 0, 0, 1};
    r.set_render_target(0, gfx::Renderer::kDeviceDepth);
    // A frame without a scene, then sixteen begun with one (twice the jitter's
    // cycle, so that each picture is of the same offset), and the last drawn.
    const auto picture = [&](bool mirrored, bool after_clear) {
        gfx::Picture p = was;
        p.fsr3 = true, p.fsr3_ratio = 1.0f;
        r.set_picture(p);
        gfx::Image last;
        for (int frame = 0; frame <= 15; ++frame) {
            r.clear(nullptr, 0, gfx::kClearColor | gfx::kClearDepth, black, 1, 0);
            if (mirrored) draw(mirror, 0.5f, frame > 0);
            r.clear(nullptr, 0, gfx::kClearDepth, black, 1, 0);
            draw(wall, 0.1f, false), draw(stripes, 0.9f, false);
            gfx::Renderer::SceneEnd e;
            e.camera = true, e.after_clear = after_clear;
            for (int k = 0; k < 4; ++k) e.reproject[k * 5] = 1;
            r.end_scene(e);
            if (frame == 15) last = r.read_back_buffer();
            r.present();
        }
        r.set_picture(was);
        r.present();
        return last;
    };
    const gfx::Image plain = picture(false, true);
    const auto apart = [&](const gfx::Image& a) {
        uint32_t n = 0;
        for (size_t k = 0; k < plain.rgba.size(); k += 4) n += std::abs(int(a.rgba[k]) - int(plain.rgba[k])) > 12;
        return n;
    };
    // Left in, it shows (once its pipeline is made, on a thread of its own), or this tests nothing.
    uint32_t left_in = 0;
    for (int k = 0; k < 50 && left_in <= 200; ++k) left_in = apart(picture(true, false));
    const uint32_t differ = apart(picture(true, true)), again = apart(picture(false, true));
    std::printf("FSR 3 after a mirror's room: %u pixels differ from the room alone, %u with the mirror's motion left in\n", differ, left_in);
    if (gfx::fsr3_upscale_available()) CHECK(again == 0 && differ == 0 && left_in > 200);

    // Upscaling twice, what's drawn after the scene's end (a light sheet
    // between a post and the wall) is hidden by the post and nothing else:
    // tested against the scene's depth enlarged, or, where a part of the
    // depth was cleared since (the lower half), against nothing there.
    Vertices post, sheet;
    box(post, -0.75f, -0.25f, 0.3f), box(sheet, -1, 1, 0.45f);
    const auto wrong_pixels = [&](bool after_scene, bool cleared) {
        gfx::Picture p = was;
        p.fsr3 = true, p.fsr3_ratio = 2.0f;
        r.set_picture(p);
        gfx::Image last;
        for (int frame = 0; frame < 3; ++frame) {
            r.clear(nullptr, 0, gfx::kClearColor | gfx::kClearDepth, black, 1, 0);
            draw(wall, 0.1f, false), draw(post, 0.1f, false);
            gfx::Renderer::SceneEnd e;
            e.camera = true;
            for (int k = 0; k < 4; ++k) e.reproject[k * 5] = 1;
            r.end_scene(e);
            const gfx::Rect lower{0, int32_t(cfg.height / 2), cfg.width, cfg.height - cfg.height / 2};
            if (cleared) r.clear(&lower, 1, gfx::kClearDepth, black, 1, 0);
            for (size_t k = 0; k < 4; ++k) fsu[nv2a::kFsFinalC0 * 4 + k] = 1;
            gfx::DrawCmd d;
            d.vs_key = 20009, d.vs_code = &vs, d.vs_program = &program, d.fs_key = 20001, d.fs_code = &fs;
            d.inputs = 1, d.attributes[0] = sheet[0].data(), d.vertex_count = uint32_t(sheet.size());
            d.vs_uniforms = vsu.data(), d.fs_uniforms = fsu.data();
            d.depth_test = true, d.after_scene = after_scene;
            d.scissor = {0, 0, cfg.width, cfg.height};
            r.draw(d);
            last = r.read_back_buffer();
            r.present();
        }
        r.set_picture(was);
        r.present();
        uint32_t n = 0;
        for (uint32_t y = 0; y < last.height; ++y)
            for (uint32_t x = 0; x < last.width; ++x) {
                const float at = (float(x) + 0.5f) / float(last.width) * 2 - 1;
                if (std::fabs(at + 0.75f) < 6.0f / float(last.width) || std::fabs(at + 0.25f) < 6.0f / float(last.width)) continue;  // (its edges)
                const bool hidden = at > -0.75f && at < -0.25f && !(cleared && y >= last.height / 2);
                n += (last.rgba[(size_t(y) * last.width + x) * 4] < 128) != hidden;
            }
        return n;
    };
    const uint32_t before_end = wrong_pixels(false, false), after_end = wrong_pixels(true, false), after_part = wrong_pixels(false, true);
    std::printf("FSR 3 upscaling, drawn after the scene's end: %u pixels wrong, %u with part of the depth cleared, %u against the small depth\n", after_end, after_part,
                before_end);
    if (gfx::fsr3_upscale_available()) CHECK(after_end == 0 && after_part == 0 && before_end > 200);
    CHECK(r.validation_errors() == errors);
}

// A corner exactly level with the camera (w of 0), as a curtain beside it has
// for a frame now and then: the triangle is drawn as it is with the corner a
// hair to either side, not as a spike to the middle of the screen.
void level_with_camera(gfx::Renderer& r, const gfx::Config& cfg) {
    namespace vsh = gfx::vsh;
    namespace nv2a = gfx::nv2a;
    const uint32_t errors = r.validation_errors();
    vsh::Program program;  // v0 through c0-c3, then the end every program has: rcc, c-38 and c-37
    for (uint32_t k = 0; k < 4; ++k) {
        vsh::Instruction in{};
        in.mac = vsh::Mac::Dp4;
        in.a.kind = vsh::Src::Input, in.b.kind = vsh::Src::Const, in.constant = uint8_t(k);
        in.out_mask = uint8_t(8u >> k), in.out_address = vsh::kPos;
        program.code.push_back(in);
    }
    vsh::Instruction divide{}, place{};
    divide.mac = vsh::Mac::Mul, divide.ilu = vsh::Ilu::Rcc;
    divide.a.index = 12, divide.b.kind = vsh::Src::Const, divide.constant = 58, divide.c.index = 12;
    for (uint8_t& lane : divide.c.swizzle) lane = 3;
    divide.out_mask = 0xE, divide.out_address = vsh::kPos, divide.ilu_temp_mask = 8;
    place.mac = vsh::Mac::Mad;
    place.a.index = 12, place.b.index = 1, place.c.kind = vsh::Src::Const, place.constant = 59;
    for (uint8_t& lane : place.b.swizzle) lane = 0;
    place.out_mask = 0xE, place.out_address = vsh::kPos, place.final = true;
    program.code.push_back(divide), program.code.push_back(place);
    const auto vs = nv2a::vertex_program(program, 1);
    nv2a::CombinerSetup flat{};
    flat.final_abcd = 1, flat.final_efgh = 0x1400;  // the final combiner's C0
    const auto fs = nv2a::combiners(flat);

    std::vector<float> vsu(nv2a::kVsUniformVec4s * 4, 0), fsu(nv2a::kFsUniformVec4s * 4, 0);
    vsu[nv2a::kVsPixels * 4] = vsu[nv2a::kVsPixels * 4 + 1] = 1;
    vsu[nv2a::kVsScreen * 4] = 2.0f / float(cfg.width), vsu[nv2a::kVsScreen * 4 + 1] = 2.0f / float(cfg.height), vsu[nv2a::kVsScreen * 4 + 2] = 1;
    vsu[0] = vsu[5] = vsu[10] = vsu[14] = 1, vsu[11] = -0.1f;  // x, y, z - 0.1 and w = z: a camera at 0 looking along z
    const float half_w = float(cfg.width) / 2, half_h = float(cfg.height) / 2;
    const float to_screen[8] = {half_w, -half_h, 1, 1, half_w, half_h, 0, 0};
    std::copy(std::begin(to_screen), std::end(to_screen), vsu.begin() + 58 * 4);
    for (int k = 0; k < 4; ++k) fsu[nv2a::kFsTexScale * 4 + k] = fsu[nv2a::kFsFinalC0 * 4 + k] = 1;

    const float black[4] = {0, 0, 0, 1};
    r.set_render_target(0, gfx::Renderer::kDeviceDepth);
    // Two corners on the screen's lower half, the third `z` before the camera, first, second or last.
    const auto picture = [&](float z, uint32_t turn) {
        const float corners[3][4] = {{0.3f, -1.0f, z, 1}, {0.1f, -0.5f, 1, 1}, {0.6f, -0.5f, 1, 1}};
        float at[3][4];
        for (uint32_t k = 0; k < 3; ++k) std::copy_n(corners[(k + turn) % 3], 4, at[k]);
        gfx::DrawCmd d;
        d.vs_key = 20007, d.vs_code = &vs, d.fs_key = 20001, d.fs_code = &fs;
        d.inputs = 1, d.attributes[0] = &at[0][0], d.vertex_count = 3;
        d.vs_uniforms = vsu.data(), d.fs_uniforms = fsu.data();
        d.scissor = {0, 0, cfg.width, cfg.height};
        r.clear(nullptr, 0, gfx::kClearColor | gfx::kClearDepth | gfx::kClearStencil, black, 1, 0);
        r.draw(d);
        return r.read_back_buffer();
    };
    for (uint32_t turn = 0; turn < 3; ++turn) {
        const gfx::Image before = picture(1e-6f, turn), behind = picture(-1e-6f, turn);
        const gfx::Image im = picture(0, turn);
        uint32_t covered = 0, wrong = 0, above = 0;
        for (uint32_t y = 0; y < cfg.height; ++y)
            for (uint32_t x = 0; x < cfg.width; ++x) {
                const bool drawn = pixel_is(im, x, y, 255, 255, 255, 255);
                covered += pixel_is(before, x, y, 255, 255, 255, 255);
                wrong += drawn != pixel_is(before, x, y, 255, 255, 255, 255) && drawn != pixel_is(behind, x, y, 255, 255, 255, 255);
                above += drawn && y + 1 < cfg.height * 3 / 4;  // (nothing of it is higher than its two corners)
            }
        if (wrong || above || covered < 20)
            std::fprintf(stderr, "a corner level with the camera, turn %u: %u pixels wrong, %u above the triangle, of %u\n", turn, wrong, above, covered);
        CHECK(covered >= 20 && wrong == 0 && above == 0);
    }
    CHECK(r.validation_errors() == errors);
}

// QILIN_FIND_FLASHES: a wedge there for one frame is found, where it is; one
// that stays, one that flies past and a cut are not.
void flash_checks() {
    const auto picture = [](uint32_t wedge_at, uint8_t ground) {  // 0: no wedge
        gfx::Image im;
        im.width = 160, im.height = 120;
        im.rgba.assign(size_t(160) * 120 * 4, ground);
        for (uint32_t y = 40; wedge_at && y < 80; ++y)
            for (uint32_t x = wedge_at; x < wedge_at + 24; ++x) std::fill_n(&im.rgba[(size_t(y) * 160 + x) * 4], 3, uint8_t(200));
        return im;
    };
    const auto flashes = [&](std::initializer_list<gfx::Image> frames) {
        gfx::FlashWatch watch;
        uint32_t n = 0;
        for (const gfx::Image& im : frames)
            if (watch.see(im)) {
                ++n;
                CHECK(watch.found().squares == 15 && watch.found().x == 48 && watch.found().y == 40 && watch.found().right == 72 && watch.found().bottom == 80);
            }
        return n;
    };
    const gfx::Image none = picture(0, 60), there = picture(48, 60), other = picture(0, 160);
    CHECK(flashes({none, none, there, none, none, none}) == 1);
    CHECK(flashes({none, none, there, there, there, there}) == 0);
    CHECK(flashes({picture(8, 60), picture(40, 60), picture(72, 60), picture(104, 60), picture(136, 60), none}) == 0);
    CHECK(flashes({none, none, none, other, other, other}) == 0);
    // A cut whose first picture lacks something, or has too much, is found, and so is the last before one.
    const gfx::Image odd = picture(48, 160);
    const auto kinds = [](std::initializer_list<gfx::Image> frames) {
        gfx::FlashWatch watch;
        std::string s;
        for (const gfx::Image& im : frames)
            if (watch.see(im)) s += watch.kind() == gfx::FlashWatch::Kind::AfterCut ? 'a' : watch.kind() == gfx::FlashWatch::Kind::BeforeCut ? 'b' : 'x';
        return s;
    };
    const gfx::Image dark = picture(0, 10), dark_wedge = picture(48, 10);
    CHECK(kinds({other, other, other, dark_wedge, dark, dark, dark}) == "a");
    CHECK(kinds({dark, dark, dark, dark_wedge, other, other, other}) == "b");
    CHECK(kinds({other, other, other, dark_wedge, dark_wedge, dark_wedge, dark}) == "");
    CHECK(kinds({other, dark, other, dark, other}) == "");
    CHECK(kinds({none, none, none, odd, odd, odd}) == "");
}

// Everything that needs no GPU: the file writers, the shader translators, the texture decoders.
// The render thread's batches kept for the next ones: the last used first, and
// no more bytes than it may, whichever of them were large.
void spare_batches_checks() {
    struct Batch {
        size_t bytes = 1;
        size_t held() const { return bytes; }
    };
    gfx::SpareBatches<Batch> spare(100);
    std::vector<std::unique_ptr<Batch>> gone;
    const auto give = [&](size_t bytes) { spare.give(std::make_unique<Batch>(Batch{bytes}), gone); };
    CHECK(!spare.take());
    give(40), give(30), give(20);
    CHECK(spare.held() == 90 && spare.size() == 3 && gone.empty());
    CHECK(spare.take()->bytes == 20 && spare.held() == 70);
    give(50);  // the one unused longest goes
    CHECK(spare.held() == 80 && spare.size() == 2 && gone.size() == 1 && gone[0]->bytes == 40);
    give(500);  // larger than all may be: the others go, and it stays until another comes
    CHECK(spare.size() == 1 && spare.held() == 500 && gone.size() == 3);
    give(10);
    CHECK(spare.size() == 1 && spare.held() == 10 && gone.size() == 4);
    CHECK(spare.take()->bytes == 10 && !spare.take() && spare.held() == 0);
}

// A shader's code is translated once for a key, whoever asks; the same key
// with other sources gets its own.
void shader_code_checks() {
    gfx::nv2a::CombinerSetup one{}, other{};
    other.shadow = gfx::nv2a::ShadowLook(1);
    const auto before = gfx::shader_code_count();
    const uint64_t key = 0x5EED;
    CHECK(gfx::fragment_code(key, one) == gfx::nv2a::combiners(one));
    CHECK(gfx::fragment_code(key, one) == gfx::nv2a::combiners(one));
    const auto after = gfx::shader_code_count();
    CHECK(after.translated == before.translated + 1 && after.given == before.given + 1 && after.kept == before.kept + 1);
    CHECK(gfx::fragment_code(key, other) == gfx::nv2a::combiners(other));
    CHECK(gfx::shader_code_count().translated == after.translated + 1 && gfx::shader_code_count().kept == after.kept);
}

// When the game waits for its own frames (Picture::shortest), by the waits of
// frames given in: with time to spare, not without, and one late frame changes nothing.
void loss_watch_checks() {
    using namespace std::chrono_literals;
    gfx::LossWatch watch;
    const auto t = std::chrono::steady_clock::time_point{} + 100h;
    CHECK(watch.goes_on(t) && watch.goes_on(t + 1min));
    CHECK(!watch.goes_on(t + 5min));  // the third in ten minutes
    CHECK(watch.goes_on(t + 10min + 1s));  // (the first is long ago by now)
    CHECK(!watch.goes_on(t + 10min + 2s));
}

// A lost device, met by the render thread at a submission: nothing reaches
// the renderer from then on, reads are black in their size, and one made anew
// has the targets under their ids, the frame buffers' numbers and the
// settings of before. What main checks after this, it checks on that one.
void lost_device(gfx::Renderer& r, const gfx::Config& cfg) {
    const float red[4] = {1, 0, 0, 1}, blue[4] = {0, 0, 1, 1};
    const auto black = [](const gfx::Image& im, uint32_t w, uint32_t h) {
        return im.width == w && im.height == h && im.rgba.size() == size_t(w) * h * 4 && std::ranges::all_of(im.rgba, [](uint8_t v) { return v == 0; });
    };
    gfx::TextureData two;
    two.width = two.height = 2, two.rgba.assign(16, 255);
    const uint32_t texture = r.create_texture(two), target = r.create_render_target(32, 16);
    const uint32_t depth = r.create_depth_target(32, 16);
    r.set_render_target(target, depth);
    r.clear(nullptr, 0, gfx::kClearColor, red, 1, 0);
    r.set_render_target(0, gfx::Renderer::kDeviceDepth);
    if (r.back_index() == 0) r.present();  // (a new renderer's begins as 0)
    CHECK(pixel_is(r.read_render_target(target), 3, 3, 255, 0, 0, 255));
    gfx::Picture picture = r.picture();
    picture.brightness = 0.75f;
    r.set_picture(picture);
    r.flush();
    vkQueueSubmit2 = [](VkQueue, uint32_t, const VkSubmitInfo2*, VkFence) -> VkResult { return VK_ERROR_DEVICE_LOST; };  // (volk's own again as a device is made)
    CHECK(!r.lost());
    r.clear(nullptr, 0, gfx::kClearColor, red, 1, 0);
    r.present(), r.present();
    r.finish_overlay();
    CHECK(r.lost() && r.lost_why().find("VK_ERROR_DEVICE_LOST") != std::string::npos);
    const uint32_t back = r.back_index(), front = r.front_index();
    const uint64_t frames = r.frames_presented();
    const std::string card = r.device_name();
    CHECK(black(r.read_back_buffer(), cfg.width, cfg.height) && black(r.read_render_target(target), 32, 16));
    uint32_t first = 0;
    CHECK(!r.arena_alloc(8, &first) && r.arena_attribute(0, 0) != nullptr);
    const uint32_t meanwhile = r.create_texture(two), late = r.create_render_target(8, 8, 2);
    CHECK(meanwhile && late);
    r.destroy_texture(texture), r.destroy_texture(meanwhile);
    std::string why;
    gfx::Config other = cfg;
    other.only_card = "a card that isn't there";
    CHECK(!gfx::Renderer::create(other, &why) && why.find("not the one there was") != std::string::npos);
    const bool again = r.renew(false, &why);
    CHECK(again);
    if (!again) {
        std::fprintf(stderr, "no renderer again: %s\n", why.c_str());
        std::exit(1);
    }
    CHECK(!r.lost() && r.back_index() == back && r.front_index() == front && r.frames_presented() == frames && r.device_name() == card);
    CHECK(r.picture() == picture && r.config().scale_x == cfg.scale_x);
    CHECK(black(r.read_render_target(target), 32, 16) && black(r.read_render_target(late), 8, 8));
    r.set_render_target(target, depth);
    r.clear(nullptr, 0, gfx::kClearColor | gfx::kClearDepth, blue, 1, 0);
    r.set_render_target(0, gfx::Renderer::kDeviceDepth);
    r.clear(nullptr, 0, gfx::kClearColor, red, 1, 0);
    r.present();
    CHECK(pixel_is(r.read_render_target(target), 3, 3, 0, 0, 255, 255) && pixel_is(r.read_front_buffer(), 3, 3, 255, 0, 0, 255));
    CHECK(r.arena_alloc(8, &first));
    r.arena_free(first, 8);
    r.destroy_texture(target), r.destroy_texture(late), r.destroy_texture(depth);
    picture.brightness = 1.0f;
    r.set_picture(picture);
    CHECK(r.validation_errors() == 0);
    std::puts("a lost device: a renderer made anew goes on");
}

// A cyan triangle over the top left corner, its positions and colours the
// draw's own, through a vertex program and the combiners.
struct CyanTriangle {
    gfx::vsh::Program prog;
    gfx::nv2a::CombinerSetup setup{};
    std::vector<uint32_t> vs, fs;
    float pos[3][4] = {{0, 0, 0.5f, 1}, {40, 0, 0.5f, 1}, {0, 40, 0.5f, 1}}, col[3][4] = {{0, 1, 1, 1}, {0, 1, 1, 1}, {0, 1, 1, 1}};
    std::vector<float> vsu = std::vector<float>(gfx::nv2a::kVsUniformVec4s * 4, 0.0f), fsu = std::vector<float>(gfx::nv2a::kFsUniformVec4s * 4, 0.0f);
    gfx::DrawCmd d;
    CyanTriangle(const gfx::Config& cfg, uint64_t vs_key, uint64_t fs_key) {
        gfx::vsh::Instruction to_pos;
        to_pos.mac = gfx::vsh::Mac::Mov;
        to_pos.a.kind = gfx::vsh::Src::Input;
        to_pos.out_mask = 0xF;
        to_pos.out_address = gfx::vsh::kPos;
        gfx::vsh::Instruction to_d0 = to_pos;
        to_d0.a.index = 3;
        to_d0.out_address = gfx::vsh::kD0;
        to_d0.final = true;
        prog.code = {to_pos, to_d0};
        setup.final_abcd = 0x00000004u, setup.final_efgh = 0x00001400u;
        vs = gfx::nv2a::vertex_program(prog, 0b1001), fs = gfx::nv2a::combiners(setup);
        vsu[gfx::nv2a::kVsPixels * 4] = vsu[gfx::nv2a::kVsPixels * 4 + 1] = 1.0f;
        vsu[gfx::nv2a::kVsScreen * 4] = 2.0f / float(cfg.width), vsu[gfx::nv2a::kVsScreen * 4 + 1] = 2.0f / float(cfg.height);
        vsu[gfx::nv2a::kVsScreen * 4 + 2] = 1.0f;
        d.vs_key = vs_key, d.fs_key = fs_key, d.vs_code = &vs, d.fs_code = &fs, d.vs_program = &prog, d.fs_setup = &setup;
        d.inputs = 0b1001, d.vertex_count = 3;
        d.attributes[0] = &pos[0][0], d.attributes[3] = &col[0][0];
        d.vs_uniforms = vsu.data(), d.fs_uniforms = fsu.data();
        d.scissor = {0, 0, cfg.width, cfg.height};
    }
    CyanTriangle(const CyanTriangle&) = delete;
    CyanTriangle& operator=(const CyanTriangle&) = delete;
};

// From here on every one of Vulkan's calls that can fail does, as on a card
// that is gone: the few that may say so say the device is lost, the others
// what they have for a failure. (`submits`: work is still taken and done, so
// that something else meets the loss.) volk's own again as a device is made.
template <VkResult R, typename... A>
void answers(VkResult(VKAPI_PTR*& call)(A...)) {
    call = [](A...) -> VkResult { return R; };
}
void card_gone(bool submits) {
    answers<VK_ERROR_DEVICE_LOST>(vkGetFenceStatus);
    if (!submits) {
        answers<VK_ERROR_DEVICE_LOST>(vkQueueSubmit2);
        answers<VK_ERROR_DEVICE_LOST>(vkWaitForFences);
        answers<VK_ERROR_DEVICE_LOST>(vkDeviceWaitIdle);
        answers<VK_ERROR_DEVICE_LOST>(vkQueueWaitIdle);
        answers<VK_ERROR_OUT_OF_DEVICE_MEMORY>(vkResetFences);
        answers<VK_ERROR_OUT_OF_HOST_MEMORY>(vkBeginCommandBuffer);
        answers<VK_ERROR_OUT_OF_HOST_MEMORY>(vkEndCommandBuffer);
    }
    answers<VK_ERROR_DEVICE_LOST>(vkCreateGraphicsPipelines);
    answers<VK_ERROR_DEVICE_LOST>(vkCreateComputePipelines);
    answers<VK_ERROR_MEMORY_MAP_FAILED>(vkMapMemory);
    answers<VK_ERROR_OUT_OF_DEVICE_MEMORY>(vkAllocateMemory);
    answers<VK_ERROR_OUT_OF_DEVICE_MEMORY>(vkCreateBuffer);
    answers<VK_ERROR_OUT_OF_DEVICE_MEMORY>(vkCreateImage);
    answers<VK_ERROR_OUT_OF_HOST_MEMORY>(vkCreateImageView);
    answers<VK_ERROR_OUT_OF_HOST_MEMORY>(vkCreateSampler);
    answers<VK_ERROR_OUT_OF_HOST_MEMORY>(vkCreateShaderModule);
    answers<VK_ERROR_OUT_OF_HOST_MEMORY>(vkCreateDescriptorPool);
    answers<VK_ERROR_OUT_OF_HOST_MEMORY>(vkAllocateDescriptorSets);
    answers<VK_ERROR_OUT_OF_HOST_MEMORY>(vkCreateFence);
    answers<VK_ERROR_OUT_OF_HOST_MEMORY>(vkCreateSemaphore);
    answers<VK_ERROR_OUT_OF_HOST_MEMORY>(vkGetPipelineCacheData);
}

// The card gone for good in the middle of the work, first met by something
// else each time: the run goes on, nothing is given up for want of memory,
// and the renderer made anew draws.
void card_gone_checks(gfx::Renderer& r, const gfx::Config& cfg) {
    enum class Met { Texture, Pipeline, Vertices, Scale };
    CyanTriangle triangle(cfg, 0x51A0, 0x51A1);
    const float black[4] = {0, 0, 0, 1};
    const auto draws = [&](uint8_t mask) {
        r.clear(nullptr, 0, gfx::kClearColor, black, 1, 0);
        triangle.d.write_mask = mask;
        r.draw(triangle.d);
        return pixel_is(r.read_back_buffer(), 5, 5, 0, 255, mask == 0xF ? 255 : 0, 255);
    };
    gfx::TextureData two;
    two.width = two.height = 2, two.rgba.assign(16, 255);
    const auto menu_throws = [] {
        const gfx::Catching with(gfx::Catches::Loss);
        try {
            gfx::overlay_failed(VK_ERROR_MEMORY_MAP_FAILED);
        } catch (const gfx::DeviceLost&) {
            return true;
        }
        return false;
    };
    for (const Met met : {Met::Texture, Met::Pipeline, Met::Vertices, Met::Scale}) {
        CHECK(draws(0xF) && !r.lost() && !menu_throws());  // (read back: nothing is under way)
        uint32_t first = 0;
        CHECK(r.arena_alloc(8, &first));
        card_gone(met == Met::Scale);
        CHECK(menu_throws());
        switch (met) {
            case Met::Texture: r.destroy_texture(r.create_texture(two)); break;
            case Met::Pipeline: triangle.d.write_mask = 0xB, r.draw(triangle.d); break;
            case Met::Vertices: CHECK(r.arena_attribute(15, first) != nullptr); break;  // (on this thread, the game's)
            case Met::Scale: r.set_resolution_scale(2, 2); break;
        }
        r.present();
        const gfx::Image none = r.read_back_buffer();
        CHECK(none.width == cfg.width && none.height == cfg.height && std::ranges::all_of(none.rgba, [](uint8_t v) { return v == 0; }));
        CHECK(r.lost());
        std::string why;
        if (!r.renew(false, &why)) {
            std::fprintf(stderr, "no renderer again: %s\n", why.c_str());
            std::exit(1);
        }
        const uint32_t scale = met == Met::Scale ? 2 : 1;
        CHECK(!r.lost() && r.resolution_scale_x() == scale && r.resolution_scale_y() == scale);
        CHECK(draws(0xF) && draws(0xB));
    }
    r.set_resolution_scale(1, 1);
    CHECK(r.validation_errors() == 0);
    std::puts("a card gone for good, met by a texture, a pipeline, vertices and a new resolution: each time a renderer made anew goes on");
}

void short_queue_checks() {
    gfx::ShortQueue q;
    const auto frames = [&](int n, double display, double card) {
        for (int k = 0; k < n; ++k) q.frame(display, card);
        return q.on();
    };
    CHECK(!frames(500, 0.5, 1.5));  // nothing piles up (a rate under the display's, a card with time left)
    CHECK(!frames(7, 9, 0) && !frames(1, 0, 0) && !frames(7, 9, 0) && frames(1, 9, 0));  // eight in a row, at the display
    CHECK(frames(1, 0, 0) && frames(1, 9, 0) && frames(2, 0, 0) && frames(1, 9, 0));     // a late frame, then two
    CHECK(!frames(3, 0, 0));                         // a heavy room: the game runs ahead again
    CHECK(!frames(15, 9, 0) && frames(1, 9, 0));     // it lasted for a moment only: twice as many now
    CHECK(frames(200, 0, 5) && !frames(3, 0, 1.5));  // the card's waits hold it too
    CHECK(!frames(7, 0, 5) && frames(1, 0, 5));      // it lasted: eight again
    for (const int n : {16, 32, 64, 128, 256, 256}) {  // on for a moment again and again: ever more rarely
        CHECK(!frames(3, 0, 0));
        CHECK(!frames(n - 1, 9, 0) && frames(1, 9, 0));
    }
}

// What needs no device: a compute pass against its limits, other programs' layers, and the seal of the pipeline cache.
void device_rule_checks() {
    // A compute pass against a device's limits: at Vulkan 1.3's least, one of
    // FSR 3's shape has too many storage images or too large a workgroup.
    {
        const auto pass = [](uint32_t x, uint32_t y, uint32_t z, uint32_t capability) {
            return std::vector<uint32_t>{0x07230203, 0x10300, 0, 9, 0, 2u << 16 | 17, 1, 2u << 16 | 17, capability, 6u << 16 | 16, 1, 17, x, y, z};
        };
        VkPhysicalDeviceLimits least{};
        least.maxPerStageDescriptorStorageImages = 4, least.maxComputeWorkGroupInvocations = 128;
        least.maxComputeWorkGroupSize[0] = least.maxComputeWorkGroupSize[1] = 128, least.maxComputeWorkGroupSize[2] = 64;
        CHECK(gfx::compute_lacks(pass(8, 8, 1, 1), 4, least, 0).empty());
        CHECK(!gfx::compute_lacks(pass(8, 8, 1, 1), 5, least, 0).empty());
        CHECK(!gfx::compute_lacks(pass(256, 1, 1, 1), 1, least, 0).empty());
        CHECK(!gfx::compute_lacks(pass(16, 16, 1, 1), 1, least, 0).empty());  // 256 in all
        CHECK(!gfx::compute_lacks(pass(8, 8, 1, 63), 1, least, VK_SUBGROUP_FEATURE_BASIC_BIT).empty());
        CHECK(gfx::compute_lacks(pass(8, 8, 1, 63), 1, least, VK_SUBGROUP_FEATURE_ARITHMETIC_BIT).empty());
        least.maxPerStageDescriptorStorageImages = 12, least.maxComputeWorkGroupInvocations = least.maxComputeWorkGroupSize[0] = 256;
        CHECK(gfx::compute_lacks(pass(256, 1, 1, 1), 12, least, 0).empty());
    }
    CHECK(gfx::overlay_layer("VK_LAYER_VALVE_steam_overlay_64") && gfx::overlay_layer("VK_LAYER_RTSS") && gfx::overlay_layer("vk_layer_obs_hook"));
    CHECK(!gfx::overlay_layer("VK_LAYER_KHRONOS_validation") && !gfx::overlay_layer("VK_LAYER_NV_optimus") && !gfx::overlay_layer(""));
    CHECK(gfx::without_overlays("").starts_with("VK_LAYER_VALVE_steam_overlay*,") && gfx::without_overlays("~x~").starts_with("~x~,VK_LAYER_"));
    for (const size_t size : {size_t(0), size_t(1), size_t(8), size_t(1003)}) {
        std::string bytes(size, 'a');
        for (size_t i = 0; i < size; ++i) bytes[i] = char(i * 7);
        const std::string file = gfx::sealed(bytes);
        CHECK(file.size() == size + gfx::kSealBytes && gfx::unsealed(file) == bytes);
        for (size_t i = gfx::kSeal.size(); i < file.size(); i += 5) {
            if (i >= 24 && i < gfx::kSealBytes) continue;  // (the zeros)
            std::string damaged = file;
            damaged[i] = char(damaged[i] ^ 1);
            CHECK(!gfx::unsealed(damaged));
        }
        CHECK(!gfx::unsealed(file + "x") && !gfx::unsealed(std::string_view(file).substr(0, file.size() - 1)));
    }
    CHECK(gfx::unsealed("an earlier version's") == "an earlier version's" && gfx::unsealed("") == "");
}
void format_checks(const std::string& fixture_id) {
    device_rule_checks();
    flash_checks();
    state_guard_checks();
    spare_batches_checks();
    short_queue_checks();
    loss_watch_checks();
    shader_code_checks();

    // The PNG writer (no GPU needed): a picture with flat, smooth and noisy
    // parts compresses; noise alone is stored at little more than its size;
    // the worker thread writes the same bytes as the direct call, every file
    // done once finish_png_writes returns. (CI decodes nothing; the encoder
    // was checked against zlib's inflate on captured frames.)
    {
        const auto file = [](const std::filesystem::path& p) {
            std::ifstream in(p, std::ios::binary);
            return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        };
        gfx::Image scene{300, 200, {}}, noise{97, 61, {}};
        uint32_t seed = 1;
        const auto next = [&] { return seed = seed * 1664525u + 1013904223u, uint8_t(seed >> 24); };
        for (uint32_t y = 0; y < scene.height; ++y)
            for (uint32_t x = 0; x < scene.width; ++x)
                for (uint8_t v : {uint8_t(y < 50 ? 0 : x), uint8_t(y), uint8_t(y > 150 ? next() : x + y), uint8_t(255)}) scene.rgba.push_back(v);
        for (size_t i = 0; i < size_t(noise.width) * noise.height * 4; ++i) noise.rgba.push_back(next());
        const std::filesystem::path dir = std::filesystem::temp_directory_path() / ("qilin_png_" + fixture_id);
        std::filesystem::create_directories(dir);
        CHECK(gfx::write_png((dir / "scene.png").string(), scene) && gfx::write_png((dir / "noise.png").string(), noise));
        for (int i = 0; i < 4; ++i) gfx::write_png_later((dir / ("later" + std::to_string(i) + ".png")).string(), i % 2 ? noise : scene);
        gfx::finish_png_writes();
        const std::string a = file(dir / "scene.png"), b = file(dir / "noise.png");
        CHECK(a.size() > 8 && a.compare(0, 8, "\x89PNG\r\n\x1A\n") == 0 && a.size() < scene.rgba.size() / 3);
        CHECK(a[25] == 2 && b[25] == 6);  // an opaque picture has no alpha channel, one with any transparency keeps it
        CHECK(b.size() > noise.rgba.size() && b.size() < noise.rgba.size() + noise.height + 200);
        for (int i = 0; i < 4; ++i) CHECK(file(dir / ("later" + std::to_string(i) + ".png")) == (i % 2 ? b : a));
        CHECK(!gfx::write_png((dir / "none" / "x.png").string(), scene));  // no such folder
        const gfx::Image invalid{0x80000000u, 0x80000000u, {}};
        CHECK(!gfx::write_png((dir / "invalid.png").string(), invalid));
        CHECK(!std::filesystem::exists(dir / "invalid.png"));
        // Written under another name and renamed: a write that can't finish
        // (here: a folder where the file would go) leaves nothing behind,
        // and one over an older picture leaves no part file either.
        std::filesystem::create_directories(dir / "taken.png");
        CHECK(!gfx::write_png((dir / "taken.png").string(), scene));
        CHECK(!std::filesystem::exists(dir / "taken.png.part") && std::filesystem::is_directory(dir / "taken.png"));
        CHECK(gfx::write_png((dir / "scene.png").string(), noise) && file(dir / "scene.png") == b);
        CHECK(gfx::write_png((dir / "scene.png").string(), scene) && file(dir / "scene.png") == a);
        CHECK(!std::filesystem::exists(dir / "scene.png.part"));
        gfx::Image multi{520, 520, {}};
        multi.rgba.resize(size_t(multi.width) * multi.height * 4);
        for (uint8_t& channel : multi.rgba) channel = next();
        CHECK(gfx::write_png((dir / "multi.png").string(), multi));
        const std::string segmented = file(dir / "multi.png");
        size_t chunks = 0;
        for (size_t at = 8; at <= segmented.size() && segmented.size() - at >= 12;) {
            uint32_t length = 0;
            for (size_t n = 0; n < 4; ++n) length = (length << 8) | uint8_t(segmented[at + n]);
            if (length > segmented.size() - at - 12) break;
            if (segmented.compare(at + 4, 4, "IDAT") == 0) {
                CHECK(length <= (1u << 20));
                ++chunks;
            }
            at += 12 + length;
        }
        CHECK(chunks == 2);
        // Read back by an inflate of the test's own, each file is the
        // picture it was made from, byte for byte: stored blocks (the noise,
        // several of them in multi), dynamic and fixed codes, long runs
        // (flat), every row filter, a picture of one pixel and one row
        // wider than a stored block.
        {
            gfx::Image flat{640, 90, std::vector<uint8_t>(size_t(640) * 90 * 4, 0)}, dot{1, 1, {9, 200, 30, 77}}, wide{20000, 1, {}};
            for (size_t i = 0; i < flat.rgba.size(); i += 4) flat.rgba[i] = 40, flat.rgba[i + 3] = 255;
            for (uint32_t x = 0; x < wide.width; ++x)
                for (uint8_t v : {uint8_t(x), uint8_t(x >> 8), uint8_t(x % 7 ? 0 : next()), uint8_t(255)}) wide.rgba.push_back(v);
            gfx::Image mixed{700, 400, {}};  // more tokens than one block takes, few of them matches
            for (uint32_t y = 0; y < mixed.height; ++y)
                for (uint32_t x = 0; x < mixed.width; ++x)
                    for (uint8_t v : {uint8_t((x ^ y) & 0xF0), uint8_t(x * y >> 5), uint8_t(next() & 3), uint8_t(255)}) mixed.rgba.push_back(v);
            const std::pair<const char*, const gfx::Image*> pictures[] = {{"scene.png", &scene}, {"noise.png", &noise}, {"multi.png", &multi},
                                                                          {"flat.png", &flat},   {"dot.png", &dot},     {"wide.png", &wide},
                                                                          {"mixed.png", &mixed}};
            std::array<uint32_t, 3> kinds{};
            for (const auto& [name, picture] : pictures) {
                if (!std::filesystem::exists(dir / name)) CHECK(gfx::write_png((dir / name).string(), *picture));
                gfx::Image back;
                const bool read = read_png_back(file(dir / name), back, &kinds);
                if (!read || back.width != picture->width || back.height != picture->height || back.rgba != picture->rgba)
                    std::fprintf(stderr, "PNG %s doesn't read back as written\n", name);
                CHECK(read && back.width == picture->width && back.height == picture->height && back.rgba == picture->rgba);
            }
            CHECK(kinds[0] && kinds[1] && kinds[2]);  // each kind of block written somewhere
            const std::string written = file(dir / "flat.png");
            CHECK(written.size() < 1000);  // (57,600 pixels of one colour)
            std::string broken = file(dir / "scene.png");
            broken[broken.size() / 2] ^= 0x20;
            gfx::Image back;
            CHECK(!read_png_back(broken, back));  // (the reader does refuse a damaged file)
        }
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }

    // A texture larger than the device's images (a texture pack's
    // replacement): its largest levels dropped while smaller ones remain,
    // then halved with each texel the average of the 2 x 2 it covered;
    // what fits already, a cube or blocks are left alone.
    {
        gfx::TextureData t;
        t.width = 8, t.height = 4, t.levels = 3;  // 8x4, 4x2, 2x1
        for (uint32_t l = 0; l < 3; ++l)
            for (size_t i = 0; i < size_t(t.level_width(l)) * t.level_height(l); ++i)
                for (uint8_t v : {uint8_t(10 * l), uint8_t(i), uint8_t(0), uint8_t(255)}) t.rgba.push_back(v);
        gfx::TextureData fits = t;
        CHECK(!gfx::shrink_to_fit(fits, 8) && fits.width == 8 && fits.rgba == t.rgba);
        gfx::TextureData dropped = t;
        CHECK(gfx::shrink_to_fit(dropped, 4) && dropped.width == 4 && dropped.height == 2 && dropped.levels == 2 &&
              dropped.has_complete_data() && dropped.rgba[0] == 10 && dropped.rgba.size() == (8 + 2) * 4u);
        gfx::TextureData one;
        one.width = 4, one.height = 3;  // odd height: the last row is left out
        for (uint32_t y = 0; y < 3; ++y)
            for (uint32_t x = 0; x < 4; ++x)
                for (uint8_t v : {uint8_t(x < 2 ? 10 * (x + 2 * y) : 200), uint8_t(255), uint8_t(0), uint8_t(255)}) one.rgba.push_back(v);
        CHECK(gfx::shrink_to_fit(one, 2) && one.width == 2 && one.height == 1 && one.has_complete_data());
        CHECK(one.rgba[0] == 15 && one.rgba[1] == 255 && one.rgba[4] == 200);  // (0 + 10 + 20 + 30) / 4, rounded
        gfx::TextureData tall;
        tall.width = 1, tall.height = 9;
        tall.rgba.assign(9 * 4, 7);
        CHECK(gfx::shrink_to_fit(tall, 4) && tall.width == 1 && tall.height == 4 && tall.has_complete_data() && tall.rgba[0] == 7);
        gfx::TextureData cube;
        cube.width = cube.height = 8, cube.faces = 6;
        cube.rgba.assign(8 * 8 * 4 * 6, 1);
        CHECK(!gfx::shrink_to_fit(cube, 4) && cube.width == 8);
    }

    // Vertex programs, before the renderer (no GPU needed): one of the game's
    // shaders as the lifted XGAssembleShader assembles it. Its source:
    //   dp4 r0, v0, c5 / m4x4 oPos, v0, c0 / sge r1.w, r0, c10 / m4x4 oT0, v0, c6 / mul oD0, r1.w, c4
    // The assembler renames r1 (keeping it for the screen-space 1/w), narrows
    // masks and appends the screen-space transform with c-38 and c-37.
    {
        const uint32_t words[] = {
        0x000D2078u, 0x00000000u, 0x00ECA01Bu, 0x0836B800u, 0x28000000u,
        0x00000000u, 0x00EC001Bu, 0x08361800u, 0x20B08800u, 0x00000000u,
        0x00EC201Bu, 0x08363800u, 0x20B04800u, 0x00000000u, 0x00EC401Bu,
        0x08365800u, 0x20902800u, 0x00000000u, 0x00EC601Bu, 0x08367800u,
        0x20901800u, 0x00000000u, 0x018D4000u, 0x05FF5800u, 0x21B00000u,
        0x00000000u, 0x0647401Au, 0xC4355BFFu, 0x10B8E800u, 0x00000000u,
        0x00ECC01Bu, 0x0836D800u, 0x20B08848u, 0x00000000u, 0x00ECE01Bu,
        0x0836F800u, 0x20B04848u, 0x00000000u, 0x00ED001Bu, 0x08371800u,
        0x20A02848u, 0x00000000u, 0x00ED201Bu, 0x08373800u, 0x20A01848u,
        0x00000000u, 0x004C80FFu, 0xB4369800u, 0x20A0F818u, 0x00000000u,
        0x0087601Au, 0xC400286Au, 0xF0B0E801u};
        std::string error;
        const auto p = gfx::vsh::decode(words, sizeof words / 4, &error);
        CHECK(p.has_value() && p->code.size() == 13 && p->code.back().final);
        if (p) {
            const std::string text = gfx::vsh::disassemble(*p);
            CHECK(text == R"(dp4 r0.x, v0, c5
dp4 oPos.x, v0, c0
dp4 oPos.y, v0, c1
dp4 oPos.z, v0, c2
dp4 oPos.w, v0, c3
sge r11.w, r0.x, c10.w
mul oPos.xyz, oPos.xyzz, c-38.xyzz
  + rcc r1.x, oPos.w
dp4 oT0.x, v0, c6
dp4 oT0.y, v0, c7
dp4 oT0.z, v0, c8
dp4 oT0.w, v0, c9
mul oD0, r11.w, c4
mad oPos.xyz, oPos.xyzz, r1.x, c-37.xyzz
)");
            if (text != R"(dp4 r0.x, v0, c5
dp4 oPos.x, v0, c0
dp4 oPos.y, v0, c1
dp4 oPos.z, v0, c2
dp4 oPos.w, v0, c3
sge r11.w, r0.x, c10.w
mul oPos.xyz, oPos.xyzz, c-38.xyzz
  + rcc r1.x, oPos.w
dp4 oT0.x, v0, c6
dp4 oT0.y, v0, c7
dp4 oT0.z, v0, c8
dp4 oT0.w, v0, c9
mul oD0, r11.w, c4
mad oPos.xyz, oPos.xyzz, r1.x, c-37.xyzz
)") std::fprintf(stderr, "%s", text.c_str());
            CHECK(p->code[6].ilu == gfx::vsh::Ilu::Rcc && p->code[6].ilu_temp() == 1);  // the ILU writes r1 beside a MAC
            // The program as SPIR-V; QILIN_SPV_DIR writes it out (for spirv-val).
            const auto spv = gfx::nv2a::vertex_program(*p, 1);
            CHECK(spv.size() > 5 && spv[0] == 0x07230203u);
            if (const char* dir = std::getenv("QILIN_SPV_DIR"))
                if (std::FILE* f = std::fopen((std::string(dir) + "/test_vs.spv").c_str(), "wb")) {
                    std::fwrite(spv.data(), 4, spv.size(), f);
                    std::fclose(f);
                }
        }
        const uint32_t not_vsh[] = {0x12345678u};
        CHECK(!gfx::vsh::decode(not_vsh, 1, &error).has_value());
    }

    {
        namespace vsh = gfx::vsh;
        const uint32_t mov[] = {0x00012078u, 0, 0x0020001bu, 0x08000000u, 0x0000f801u};
        CHECK(!vsh::decode(nullptr, 1, nullptr));
        CHECK(!vsh::decode(mov, 4, nullptr));
        std::string stale = "old error";
        const auto decoded = vsh::decode(mov, std::size(mov), &stale);
        CHECK(decoded && stale.empty());
        if (decoded) {
            const auto compile = [&](const vsh::Program& p) { return gfx::nv2a::vertex_program(p, 1); };
            const auto original = compile(*decoded);
            auto p = *decoded;
            p.code.front().b.index = 255;
            p.code.front().b.kind = vsh::Src::Temp;
            CHECK(compile(p) == original);  // An unused selector has no effect.

            auto move = p.code.front();
            move.a.kind = vsh::Src::Const;
            move.constant = 93;
            move.relative = true;
            CHECK(vsh::disassemble(vsh::Program{0, {move}}) == "mov oPos, c[a0.x-3]\n");
            move.a.swizzle[0] = 7;
            move.ilu = static_cast<vsh::Ilu>(8);
            move.ilu_temp_mask = 8;
            const auto listing = vsh::disassemble(vsh::Program{0, {move}});
            CHECK(listing.find(".?yzw") != std::string::npos && listing.find("ilu?") != std::string::npos);

            move = p.code.front();
            move.out_address = vsh::kPts;
            move.out_mask = 8;
            p.code.push_back(move);
            p.code.front().b.kind = vsh::Src::Const;
            p.code.front().relative = true;
            p.code.back().a.kind = vsh::Src::Const;
            p.code.back().constant = 0;
            CHECK((gfx::vs_uniforms_read(&p) == std::array<uint64_t, 4>{0, 0, 0, 3}));
            p.code.front().relative = false;
            p.code.back().a.kind = vsh::Src::Input;
            CHECK(compile(p) == original);
            CHECK(vsh::disassemble(p) == vsh::disassemble(*decoded));
            p.code.front().final = false;
            CHECK(compile(p) != original);
            p.code.back().out_mask = 4;
            CHECK(compile(p) == original);  // oPts.y doesn't replace the render-state size.

            p.code.back().out_address = vsh::kFog;
            p.code.back().out_mask = 2;
            const auto fog_code = compile(p);
            bool reads_z = false;
            for (size_t offset = 5; offset < fog_code.size(); offset += fog_code[offset] >> 16) {
                if ((fog_code[offset] & 0xffff) == gfx::spv::op::CompositeExtract && fog_code[offset + 4] == 2)
                    reads_z = true;
            }
            CHECK(reads_z);  // The fog factor must use the selected z component.

            const auto rejects = [&](const vsh::Instruction& in) {
                try {
                    (void)compile(vsh::Program{0, {in}});
                    return false;
                } catch (const std::runtime_error&) {
                    return true;
                }
            };
            move = decoded->code.front();
            move.a.kind = vsh::Src::Temp;
            move.a.index = 13;
            CHECK(rejects(move));
            move.a.index = 12;
            CHECK(!rejects(move));  // r12 mirrors oPos.
            move.temp = 13;
            move.mac_temp_mask = 8;
            CHECK(rejects(move));
            move.mac_temp_mask = 0;
            move.a.kind = vsh::Src::Const;
            move.constant = 192;
            CHECK(rejects(move));  // The next uniform is renderer-owned.
            move.constant = 191;
            CHECK(!rejects(move));
        }
    }

    // A combiner setup (one stage: r0 = t0 * v0, final r0 with alpha test), as SPIR-V.
    {
        gfx::nv2a::CombinerSetup cs{};
        cs.combiner_count = 1;
        cs.rgb_inputs[0] = 0x08040000u;    // A = t0, B = v0, C = D = 0
        cs.alpha_inputs[0] = 0x18140000u;  // t0.a * v0.a
        cs.rgb_outputs[0] = 0x00C00u;      // sum to r0
        cs.alpha_outputs[0] = 0x00C00u;
        cs.final_abcd = 0x0000000Cu;       // D = r0
        cs.final_efgh = 0x00001C00u;       // G = r0.a
        cs.texture_modes = 1;              // stage 0 PROJECT2D
        cs.texture_dims[0] = 2;
        cs.alpha_func = 0x204;
        CHECK(gfx::nv2a::combiners_unsupported(cs) == nullptr);
        {
            // Output mappings 5 and 7 and an alpha function outside D3DCMP_*:
            // named here, not thrown out of combiners() through the game's code.
            gfx::nv2a::CombinerSetup bad = cs;
            bad.rgb_outputs[0] |= 5u << 15;
            CHECK(gfx::nv2a::combiners_unsupported(bad) != nullptr);
            bad = cs;
            bad.alpha_outputs[0] |= 7u << 15;
            CHECK(gfx::nv2a::combiners_unsupported(bad) != nullptr);
            bad = cs;
            bad.rgb_outputs[1] = 5u << 15 | 0xC00u;  // past the stages in use: not looked at
            CHECK(gfx::nv2a::combiners_unsupported(bad) == nullptr);
            bad = cs;
            bad.alpha_func = 0x208;
            CHECK(gfx::nv2a::combiners_unsupported(bad) != nullptr);
            bad.alpha_func = 0x207;  // ALWAYS
            CHECK(gfx::nv2a::combiners_unsupported(bad) == nullptr);
        }
        const auto spv = gfx::nv2a::combiners(cs);
        CHECK(spv.size() > 5 && spv[0] == 0x07230203u);
        // D3DTSS_ALPHAKILL: one more OpKill (the alpha test has one) for a stage
        // that samples, none for a stage without a texture mode.
        {
            const auto kills = [](const std::vector<uint32_t>& code) { return std::ranges::count(code, (1u << 16) | 252u); };
            gfx::nv2a::CombinerSetup k = cs;
            k.alpha_kill = 1;
            const auto killing = gfx::nv2a::combiners(k);
            CHECK(kills(killing) == kills(spv) + 1 && k.hash() != cs.hash());
            k.alpha_kill = 2;  // stage 1: no texture mode
            CHECK(kills(gfx::nv2a::combiners(k)) == kills(spv));
        }
        // A character's shadow with a softness or strength of the player's:
        // shaders of their own under keys of their own. two_sided's bytes
        // are as they were before `shadow` was put beside it (32 bits), so
        // the pipeline libraries players have still match.
        {
            gfx::nv2a::CombinerSetup soft = cs, light = cs;
            soft.shadow = gfx::nv2a::kShadowSoft, light.shadow = gfx::nv2a::kShadowStrength;
            CHECK(soft.hash() != cs.hash() && light.hash() != cs.hash() && soft.hash() != light.hash());
            const auto samples = [](const std::vector<uint32_t>& code) { return std::ranges::count(code, (7u << 16) | 88u); };  // OpImageSampleExplicitLod
            CHECK(samples(spv) == 0 && samples(gfx::nv2a::combiners(light)) == 0 && samples(gfx::nv2a::combiners(soft)) == 32);
            // The setting smooth_hud's: sixteen texels, by a key of its own.
            gfx::nv2a::CombinerSetup picture = cs;
            picture.shadow = gfx::nv2a::kFlatSmooth;
            CHECK(samples(gfx::nv2a::combiners(picture)) == 16 && picture.hash() != cs.hash() && picture.hash() != soft.hash());
            gfx::nv2a::CombinerSetup two = cs;
            two.two_sided = 1;
            uint32_t word = 0;
            std::memcpy(&word, &two.two_sided, 4);
            CHECK(word == 1 && offsetof(gfx::nv2a::CombinerSetup, two_sided) + 4 == sizeof(gfx::nv2a::CombinerSetup));
        }
        if (const char* dir = std::getenv("QILIN_SPV_DIR"))
            if (std::FILE* f = std::fopen((std::string(dir) + "/test_ps.spv").c_str(), "wb")) {
                std::fwrite(spv.data(), 4, spv.size(), f);
                std::fclose(f);
            }
        // Every texture mode the runtime models, in the arrangements the NV2A
        // allows: bump maps and dependent reads, the dot-product lookups with
        // each dot mapping, and DOT_ZW's depth.
        {
            auto modes = [](std::initializer_list<uint32_t> m) {
                uint32_t v = 0, i = 0;
                for (uint32_t x : m) v |= x << (5 * i++);
                return v;
            };
            struct Case { uint32_t modes, inputs, dims[4]; };
            const Case cases[] = {
                {modes({1, 7, 15, 16}), 1u << 16 | 2u << 20, {2, 2, 2, 2}},   // PROJECT2D, BUMPENVMAP_LUM, DPNDNT_AR, DPNDNT_GB
                {modes({1, 6, 0, 0}), 0, {2, 2, 0, 0}},                       // BUMPENVMAP
                {modes({1, 17, 9, 0}), 0, {2, 0, 2, 0}},                      // DOTPRODUCT, DOT_ST
                {modes({1, 17, 17, 14}), 0, {2, 0, 0, 6}},                    // ... DOT_STR_CUBE
                {modes({1, 17, 17, 13}), 0, {2, 0, 0, 3}},                    // ... DOT_STR_3D
                {modes({1, 17, 11, 12}), 0, {2, 0, 6, 6}},                    // DOT_RFLCT_DIFF, DOT_RFLCT_SPEC
                {modes({1, 17, 10, 0}), 0, {2, 0, 0, 0}},                     // DOT_ZW at stage 2
            };
            int n = 0;
            for (const Case& k : cases) {
                for (uint32_t map = 0; map < 8; ++map) {
                    gfx::nv2a::CombinerSetup m = cs;
                    m.texture_modes = k.modes, m.input_texture = k.inputs, m.dot_mapping = map | map << 4 | map << 8;
                    for (int d = 0; d < 4; ++d) m.texture_dims[d] = uint8_t(k.dims[d]);
                    const char* why = gfx::nv2a::combiners_unsupported(m);
                    if (why) std::fprintf(stderr, "case %d: %s\n", n, why);
                    CHECK(why == nullptr);
                    const auto code = gfx::nv2a::combiners(m);
                    CHECK(code.size() > 5);
                    if (const char* dir = std::getenv("QILIN_SPV_DIR"))
                        if (std::FILE* f = std::fopen((std::string(dir) + "/test_ps_mode" + std::to_string(n) + "_" + std::to_string(map) + ".spv").c_str(), "wb")) {
                            std::fwrite(code.data(), 4, code.size(), f);
                            std::fclose(f);
                        }
                }
                ++n;
            }
            // And what the hardware can't do is named.
            gfx::nv2a::CombinerSetup bad = cs;
            bad.texture_modes = modes({6, 0, 0, 0});  // a bump map at stage 0
            CHECK(gfx::nv2a::combiners_unsupported(bad) != nullptr);
            bad.texture_modes = modes({1, 9, 0, 0});  // DOT_ST without DOTPRODUCT before it
            CHECK(gfx::nv2a::combiners_unsupported(bad) != nullptr);
        }
        // The same as a point sprite, with linear fog: other code, the same checks.
        cs.point_sprite = 1;
        cs.fog_mode = 0x2601;
        const auto sprite = gfx::nv2a::combiners(cs);
        CHECK(sprite.size() > 5 && sprite != spv && cs.hash() != gfx::nv2a::CombinerSetup{}.hash());
        if (const char* dir = std::getenv("QILIN_SPV_DIR"))
            if (std::FILE* f = std::fopen((std::string(dir) + "/test_ps_sprite.spv").c_str(), "wb")) {
                std::fwrite(sprite.data(), 4, sprite.size(), f);
                std::fclose(f);
            }
    }
    // Reject headers whose layout cannot be decoded or uploaded.
    {
        gfx::TextureShape shape;
        std::string why;
        CHECK(!gfx::texture_shape(0xff20, 0, &shape, nullptr));
        CHECK(!gfx::texture_shape(0x0600, 0, &shape, &why) && !why.empty());
        CHECK(!gfx::texture_shape(0x1220, 16, &shape, nullptr));  // 17 ARGB texels, pitch 64
        CHECK(!gfx::texture_shape(0x0624 | (2u << 20) | (1u << 24), 0, &shape, nullptr));  // 4x2 cube
        CHECK(!gfx::texture_shape(0x0634 | (2u << 28), 0, &shape, nullptr));  // volume cube
        CHECK(!gfx::texture_shape(0x1224, 0, &shape, nullptr));  // linear cube
        // Four mips of 4x1 are the three it has: 4x1, 2x1 and 1x1.
        CHECK(gfx::texture_shape(0x0620 | (4u << 16) | (2u << 20), 0, &shape, nullptr) && shape.levels == 3 && shape.bytes == 28);
        CHECK(!gfx::texture_shape(0x0630 | (15u << 20) | (15u << 24) | (3u << 28), 0, &shape, nullptr));
        CHECK(gfx::texture_shape(0x0624 | (2u << 20) | (2u << 24), 0, &shape, nullptr) && shape.cube);
    }

    // A compressed volume stores independent blocks in each depth slice.
    {
        gfx::TextureShape shape;
        CHECK(gfx::texture_shape(0x0c30 | (2u << 16) | (2u << 20) | (2u << 24) | (1u << 28), 0, &shape, nullptr));
        std::array<uint8_t, 24> blocks{};
        blocks[1] = 0xf8;  // red in mip 0, slice 0
        blocks[8] = 0xe0; blocks[9] = 0x07;  // green in mip 0, slice 1
        blocks[16] = 0x1f;  // blue in mip 1
        const auto decoded = gfx::decode_texture(shape, blocks.data());
        CHECK(shape.bytes == blocks.size() && decoded.rgba.size() == 144);
        for (size_t i = 0; i < 16; ++i) {
            CHECK(decoded.rgba[4 * i] == 255 && decoded.rgba[4 * i + 1] == 0 && decoded.rgba[4 * i + 3] == 255);
            CHECK(decoded.rgba[64 + 4 * i] == 0 && decoded.rgba[64 + 4 * i + 1] == 255 && decoded.rgba[64 + 4 * i + 3] == 255);
        }
        for (size_t i = 128; i < 144; i += 4)
            CHECK(decoded.rgba[i] == 0 && decoded.rgba[i + 2] == 255 && decoded.rgba[i + 3] == 255);
    }

    // Upload payloads must match every face and mip, including a partial BC block.
    {
        gfx::TextureData t;
        t.width = t.height = 2;
        t.levels = 2;
        t.faces = 6;
        t.blocks = gfx::Blocks::Bc1;
        t.rgba.resize(96);
        CHECK(t.has_complete_data());
        t.rgba.pop_back();
        CHECK(!t.has_complete_data());
        t.rgba.resize(97);
        CHECK(!t.has_complete_data());
        t.rgba.resize(96);
        t.levels = 3;
        CHECK(!t.has_complete_data());
        t.levels = 2;
        t.faces = 0;
        CHECK(!t.has_complete_data());
    }

    // Swizzling: a 4x4 texture interleaves x and y bits, x first.
    CHECK(gfx::swizzle_offset(1, 0, 0, 4, 4, 1) == 1 && gfx::swizzle_offset(0, 1, 0, 4, 4, 1) == 2 &&
          gfx::swizzle_offset(3, 3, 0, 4, 4, 1) == 15 && gfx::swizzle_offset(0, 1, 0, 8, 2, 1) == 2 &&
          gfx::swizzle_offset(4, 0, 0, 8, 2, 1) == 8);

    // Swizzled levels decoded a row at a time (each coordinate's part of the
    // offset found once): every texel where swizzle_offset puts it, for an
    // A8R8G8B8 volume (8×4×2) and an R5G6B5 square (16×16), with their
    // channels widened as expand rounds (v · 255 / 31 to the nearest).
    {
        uint32_t seed = 4242;
        auto rnd = [&] { seed = seed * 1664525u + 1013904223u; return uint8_t(seed >> 24); };
        for (const uint32_t format : {0x0632u | 3u << 20 | 2u << 24 | 1u << 28 | 1u << 16, 0x0522u | 4u << 20 | 4u << 24 | 1u << 16}) {
            gfx::TextureShape shape;
            std::string why;
            CHECK(gfx::texture_shape(format, 0, &shape, &why));
            std::vector<uint8_t> data(shape.bytes);
            for (auto& b : data) b = rnd();
            const gfx::TextureData t = gfx::decode_texture(shape, data.data());
            const bool argb = (format >> 8 & 0xFF) == 0x06;
            bool right = t.rgba.size() == size_t(shape.width) * shape.height * shape.depth * 4;
            for (uint32_t z = 0; z < shape.depth && right; ++z)
                for (uint32_t y = 0; y < shape.height; ++y)
                    for (uint32_t x = 0; x < shape.width; ++x) {
                        const uint8_t* p = &data[size_t(gfx::swizzle_offset(x, y, z, shape.width, shape.height, shape.depth)) * (argb ? 4 : 2)];
                        const uint8_t* o = &t.rgba[((size_t(z) * shape.height + y) * shape.width + x) * 4];
                        const uint32_t v = uint32_t(p[0]) | uint32_t(p[1]) << 8;
                        const uint8_t want[4] = {argb ? p[2] : uint8_t(((v >> 11) * 255 + 15) / 31), argb ? p[1] : uint8_t(((v >> 5 & 63) * 255 + 31) / 63),
                                                 argb ? p[0] : uint8_t(((v & 31) * 255 + 15) / 31), argb ? p[3] : uint8_t(255)};
                        right = right && std::equal(want, want + 4, o);
                    }
            CHECK(right);
        }
    }

    // Linear conversions start a new row at the guest pitch and handle a
    // final odd texel without reading the padding into the output.
    for (const uint32_t code : {0x12u, 0x1Eu, 0x3Fu}) {
        gfx::TextureShape shape;
        constexpr uint32_t size = (5u - 1) | (3u - 1) << 12 | (128u / 64 - 1) << 24;
        CHECK(gfx::texture_shape(code << 8 | 0x20, size, &shape, nullptr));
        std::vector<uint8_t> data(shape.bytes + 1, 0xBD);
        for (uint32_t y = 0; y < shape.height; ++y) {
            for (uint32_t x = 0; x < shape.width; ++x) {
                uint8_t* p = data.data() + 1 + y * shape.pitch + x * 4;
                for (uint32_t c = 0; c < 4; ++c) p[c] = uint8_t(y * 61 + x * 11 + c * 7);
            }
        }
        const auto texture = gfx::decode_texture(shape, data.data() + 1);
        for (uint32_t y = 0; y < shape.height; ++y) {
            for (uint32_t x = 0; x < shape.width; ++x) {
                const uint8_t* p = data.data() + 1 + y * shape.pitch + x * 4;
                const uint8_t* o = texture.rgba.data() + (y * shape.width + x) * 4;
                const bool abgr = code == 0x3F;
                CHECK(o[0] == p[abgr ? 0 : 2] && o[1] == p[1] && o[2] == p[abgr ? 2 : 0] &&
                      o[3] == (code == 0x1E ? 255 : p[3]));
            }
        }
    }

    // Every texel format's channels, from one texel (bytes 12 34 56 78):
    // where each channel's bits are and how they widen to 8 bits (v · 255 /
    // max, to the nearest), and each linear format read as its swizzled twin.
    {
        const uint8_t texel[4] = {0x12, 0x34, 0x56, 0x78};
        const auto wide = [](uint32_t v, uint32_t bits) {
            const uint32_t most = (1u << bits) - 1;
            return uint8_t((v * 255 + most / 2) / most);
        };
        const auto decode_one = [&](uint32_t code, std::array<uint8_t, 4>& rgba) {
            gfx::TextureShape shape;  // 1x1 (a linear one: Size 0, a pitch of 64)
            if (!gfx::texture_shape(code << 8 | 0x20, 0, &shape, nullptr) || shape.width != 1 || shape.height != 1 || shape.bytes > 64) return false;
            std::array<uint8_t, 64> data{};
            std::copy(texel, texel + 4, data.begin());
            const gfx::TextureData t = gfx::decode_texture(shape, data.data());
            if (t.rgba.size() != 4) return false;
            std::copy(t.rgba.begin(), t.rgba.end(), rgba.begin());
            return true;
        };
        // The 16-bit word is 0x3412: 0011 0100 0001 0010.
        const std::pair<uint32_t, std::array<uint8_t, 4>> swizzled[] = {
            {0x00, {0x12, 0x12, 0x12, 255}},                                     // L8
            {0x01, {0x12, 0x12, 0x12, 0x12}},                                    // AL8
            {0x02, {wide(13, 5), 0, wide(18, 5), 0}},                            // A1R5G5B5
            {0x03, {wide(13, 5), 0, wide(18, 5), 255}},                          // X1R5G5B5
            {0x04, {wide(4, 4), wide(1, 4), wide(2, 4), wide(3, 4)}},            // A4R4G4B4
            {0x05, {wide(6, 5), wide(32, 6), wide(18, 5), 255}},                 // R5G6B5
            {0x06, {0x56, 0x34, 0x12, 0x78}},                                    // A8R8G8B8
            {0x07, {0x56, 0x34, 0x12, 255}},                                     // X8R8G8B8
            {0x19, {0, 0, 0, 0x12}},                                             // A8
            {0x1A, {0x12, 0x12, 0x12, 0x34}},                                    // A8L8
            {0x27, {wide(13, 6), 0, uint8_t(-14 * 127 / 15), 255}},             // L6V5U5: V 0, U -14 (signed)
            {0x28, {255, 0x34, 0x12, 255}},                                      // G8B8 (V8U8)
            {0x29, {0x34, 255, 0x12, 255}},                                      // R8B8
            {0x32, {0x34, 0x34, 0x34, 255}},                                     // L16: its high byte
            {0x38, {wide(6, 5), wide(16, 5), wide(9, 5), 0}},                    // R5G5B5A1
            {0x39, {wide(3, 4), wide(4, 4), wide(1, 4), wide(2, 4)}},            // R4G4B4A4
            {0x3A, {0x12, 0x34, 0x56, 0x78}},                                    // A8B8G8R8
            {0x3B, {0x34, 0x56, 0x78, 0x12}},                                    // B8G8R8A8
            {0x3C, {0x78, 0x56, 0x34, 0x12}},                                    // R8G8B8A8
        };
        for (const auto& [code, want] : swizzled) {
            std::array<uint8_t, 4> got{};
            const bool ok = decode_one(code, got) && got == want;
            if (!ok) std::fprintf(stderr, "texel format %#x: %u %u %u %u, not %u %u %u %u\n", code, got[0], got[1], got[2], got[3], want[0], want[1], want[2], want[3]);
            CHECK(ok);
        }
        const std::pair<uint32_t, uint32_t> linear[] = {{0x10, 0x02}, {0x11, 0x05}, {0x12, 0x06}, {0x13, 0x00}, {0x16, 0x29}, {0x17, 0x28}, {0x1B, 0x01},
                                                        {0x1C, 0x03}, {0x1D, 0x04}, {0x1E, 0x07}, {0x1F, 0x19}, {0x20, 0x1A}, {0x35, 0x32}, {0x37, 0x27},
                                                        {0x3D, 0x38}, {0x3E, 0x39}, {0x3F, 0x3A}, {0x40, 0x3B}, {0x41, 0x3C}};
        for (const auto& [lin, swz] : linear) {
            std::array<uint8_t, 4> a{}, b{};
            const bool ok = decode_one(lin, a) && decode_one(swz, b) && a == b;
            if (!ok) std::fprintf(stderr, "linear texel format %#x doesn't read as %#x\n", lin, swz);
            CHECK(ok);
        }
    }

    // Large palettes follow the swizzled index through every mip and slice.
    {
        gfx::TextureShape shape;
        CHECK(gfx::texture_shape(0x0B32u | 6u << 20 | 5u << 24 | 2u << 28 | 3u << 16, 0, &shape, nullptr));
        std::array<uint8_t, 1024> palette{};
        for (uint32_t i = 0; i < 256; ++i) {
            palette[i * 4] = uint8_t(i);
            palette[i * 4 + 1] = uint8_t(i ^ 0x31u);
            palette[i * 4 + 2] = uint8_t(i ^ 0x72u);
            palette[i * 4 + 3] = uint8_t(255 - i);
        }
        std::vector<uint8_t> indices(shape.bytes);
        for (size_t i = 0; i < indices.size(); ++i) indices[i] = uint8_t(i * 17);
        const auto texture = gfx::decode_texture(shape, indices.data(), palette.data());
        size_t source = 0;
        for (uint32_t level = 0; level < texture.levels; ++level) {
            const uint32_t w = texture.level_width(level), h = texture.level_height(level), d = texture.level_depth(level);
            size_t output = texture.level_offset(0, level);
            for (uint32_t z = 0; z < d; ++z)
                for (uint32_t y = 0; y < h; ++y)
                    for (uint32_t x = 0; x < w; ++x) {
                        const auto index = indices[source + gfx::swizzle_offset(x, y, z, w, h, d)];
                        const uint8_t* entry = palette.data() + size_t(index) * 4;
                        CHECK(texture.rgba[output] == entry[2] && texture.rgba[output + 1] == entry[1] &&
                              texture.rgba[output + 2] == entry[0] && texture.rgba[output + 3] == entry[3]);
                        output += 4;
                    }
            source += size_t(w) * h * d;
        }
        const auto missing = gfx::decode_texture(shape, indices.data());
        CHECK(missing.rgba.size() == texture.rgba.size());
        CHECK(std::all_of(missing.rgba.begin(), missing.rgba.end(), [](uint8_t byte) { return byte == 0; }));
    }
}

// `--no-gpu`: only the checks that need none; `--gpu`: only the others, which
// are skipped (exit 77) where there is no Vulkan device; neither: all. Another
// argument: a file the front buffer is written to as a PNG.
// When the compiled shaders are saved: at rest a second after the last, in play only once they have waited long.
static_assert(qilin::gfx::shaders_due(true, std::chrono::seconds(2), std::chrono::seconds(3)));
static_assert(!qilin::gfx::shaders_due(true, std::chrono::milliseconds(500), std::chrono::hours(1)));
static_assert(!qilin::gfx::shaders_due(false, std::chrono::seconds(6), qilin::gfx::kMostUnsaved));
static_assert(qilin::gfx::shaders_due(false, std::chrono::seconds(6), qilin::gfx::kMostUnsaved + std::chrono::seconds(1)));
static_assert(!qilin::gfx::shaders_due(false, std::chrono::seconds(4), std::chrono::hours(1)));

int main(int argc, char** argv) {
    // The direct and threaded test processes run at the same time in CTest.
#if defined(_WIN32)
    const std::string fixture_id = std::to_string(_getpid());
#else
    const std::string fixture_id = std::to_string(getpid());
#endif
    const std::string_view part = argc > 1 ? argv[1] : "";
    if (part != "--gpu") format_checks(fixture_id);
    if (part == "--no-gpu") {
        if (failures) std::fprintf(stderr, "%d check(s) failed\n", failures);
        else std::printf("all checks without a GPU passed\n");
        return failures != 0;
    }

    gfx::Config cfg;
    cfg.width = 64;
    cfg.height = 48;
    cfg.validation = true;  // if the layers are installed
    cfg.descriptor_sets = 32;  // a small pool, so the regressions roll over
    std::string error;
    auto r = gfx::Renderer::create(cfg, &error);
    // QILIN_TEST_THREADED=1: every check again through the render thread (make_threaded).
    const char* threaded_env = std::getenv("QILIN_TEST_THREADED");
    const bool threaded = threaded_env && *threaded_env == '1';
    if (r && threaded) {
        r = gfx::make_threaded(std::move(r));
        std::printf("through the render thread\n");
    }
    if (!r) {
        if (failures) {  // the GPU-free checks above still count
            std::fprintf(stderr, "%d check(s) failed\n", failures);
            return 1;
        }
        std::printf("renderer tests skipped: %s\n", error.c_str());
        const char* required = std::getenv("QILIN_REQUIRE_VULKAN");
        return required && std::string(required) == "1" ? 1 : 77;
    }
    std::printf("device: %s\n", r->device_name().c_str());

    // Refuse incomplete uploads without affecting an existing GPU texture.
    {
        gfx::TextureData tex;
        tex.width = tex.height = 2;
        tex.rgba.resize(15, 0xff);
        CHECK(!r->create_texture(tex));
        tex.rgba.push_back(0xff);
        CHECK(!r->update_texture(0, tex));
        CHECK(!r->update_texture(0x7fffffffu, tex));
        const uint32_t id = r->create_texture(tex);
        CHECK(id);
        tex.rgba.pop_back();
        CHECK(!r->update_texture(id, tex));
        tex.rgba.push_back(0xff);
        CHECK(r->update_texture(id, tex));
        gfx::TextureData volume;
        volume.width = volume.height = 4;
        volume.depth = 2;
        volume.blocks = gfx::Blocks::Bc1;
        volume.rgba.resize(16);
        CHECK(volume.has_complete_data());
        CHECK(!r->create_texture(volume));
        CHECK(!r->update_texture(id, volume));
        const uint32_t target = r->create_render_target(2, 2);
        CHECK(target && !r->update_texture(target, tex));
        r->destroy_texture(target);
        r->destroy_texture(id);
        CHECK(!r->update_texture(id, tex));
    }

    // A texture wider than any device's images (a texture pack's
    // replacement past maxImageDimension2D): made, shrunk to fit, not the
    // end of the run as vkCreateImage failing was.
    {
        gfx::TextureData wide;
        wide.width = 65536, wide.height = 1;
        wide.rgba.assign(size_t(wide.width) * 4, 0x80);
        const uint32_t id = r->create_texture(wide);
        CHECK(id);
        if (id) r->destroy_texture(id);
    }

    // A short render-target image must not read beyond its CPU pixels.
    {
        const uint32_t id = r->create_render_target(2, 1);
        gfx::Image red;
        red.width = 2, red.height = 1;
        red.rgba = {255, 0, 0, 255, 255, 0, 0, 255};
        r->write_render_target(id, red);
        gfx::Image truncated = red;
        truncated.rgba.assign(7, 0);
        r->write_render_target(id, truncated);
        const auto read = r->read_render_target(id);
        CHECK(read.rgba == red.rgba);
        r->destroy_texture(id);
    }

    // Buffers start black.
    CHECK(pixel_is(r->read_back_buffer(), 0, 0, 0, 0, 0, 0));

    // A whole-buffer clear, then a rectangle (clipped at the edge) over it.
    const float blue[4] = {0, 0, 1, 1}, red[4] = {1, 0, 0, 1};
    r->clear(nullptr, 0, gfx::kClearColor | gfx::kClearDepth | gfx::kClearStencil, blue, 1.0f, 0);
    const gfx::Rect rect{48, 40, 100, 100};
    r->clear(&rect, 1, gfx::kClearColor, red, 1.0f, 0);
    gfx::Image back = r->read_back_buffer();
    CHECK(pixel_is(back, 0, 0, 0, 0, 255, 255));
    CHECK(pixel_is(back, 47, 39, 0, 0, 255, 255));
    CHECK(pixel_is(back, 48, 40, 255, 0, 0, 255));
    CHECK(pixel_is(back, 63, 47, 255, 0, 0, 255));

    // Invalid or released handles are harmless in both renderer modes.
    {
        const uint32_t target = r->create_render_target(2, 2);
        r->destroy_texture(target);
        const gfx::Image patch{1, 1, {0, 255, 0, 255}};
        r->write_frame_buffer(UINT32_MAX, patch);
        r->write_frame_buffer_rect(UINT32_MAX, 0, 0, patch);
        CHECK(r->read_frame_buffer(UINT32_MAX).rgba.empty());
        r->write_render_target(target, patch);
        CHECK(r->read_render_target(target).rgba.empty());
        CHECK(r->read_render_target(UINT32_MAX).rgba.empty());
        CHECK(pixel_is(r->read_back_buffer(), 0, 0, 0, 0, 255, 255));
    }

    // CopyRects applies overlapping destination rectangles in list order.
    {
        const uint32_t target = r->create_render_target(4, 1);
        const std::vector<gfx::Renderer::CopyRegion> regions{{0, 0, 3, 1, 0, 0}, {48, 40, 2, 1, 2, 0}};
        r->copy_frame_to_target(r->back_index(), target, regions);
        const gfx::Image pixels = r->read_render_target(target);
        CHECK(pixel_is(pixels, 0, 0, 0, 0, 255, 255) && pixel_is(pixels, 1, 0, 0, 0, 255, 255));
        CHECK(pixel_is(pixels, 2, 0, 255, 0, 0, 255) && pixel_is(pixels, 3, 0, 255, 0, 0, 255));
        r->destroy_texture(target);
    }

    // Invalid copy regions leave the selected render target bound.
    for (const uint32_t scale : {1u, 2u}) {
        r->set_resolution_scale(scale, scale);
        const uint32_t target = r->create_render_target(4, 2);
        const gfx::Image patch{4, 2, std::vector<uint8_t>(4 * 2 * 4, 255)};
        r->write_render_target(target, patch);
        r->set_render_target(target, 0);
        const std::vector<gfx::Renderer::CopyRegion> bad{{UINT32_MAX, 0, 2, 1, 0, 0}, {0, 0, 2, 1, UINT32_MAX, 0},
                                                         {0, 0, 0x80000001u, 1, 0, 0}, {0, 0, 0, 1, 0, 0}};
        r->copy_frame_to_target(r->back_index(), target, bad);
        r->clear(nullptr, 0, gfx::kClearColor, red, 1.0f, 0);
        CHECK(pixel_is(r->read_render_target(target), 0, 0, 255, 0, 0, 255));
        r->set_render_target(0, gfx::Renderer::kDeviceDepth);
        r->destroy_texture(target);
        CHECK(pixel_is(r->read_back_buffer(), 0, 0, 0, 0, 255, 255));
    }
    // A target with a scale of its own (the characters' silhouettes) keeps
    // its picture through a new render resolution and a new scale, bound or
    // not, and takes clears in the game's pixels after either.
    {
        r->set_resolution_scale(2, 1);
        const uint32_t target = r->create_render_target(4, 4, 4);
        const gfx::Rect middle{1, 1, 2, 2}, corner{3, 3, 1, 1};
        r->set_render_target(target, 0);
        r->clear(nullptr, 0, gfx::kClearColor, blue, 1.0f, 0);
        r->clear(&middle, 1, gfx::kClearColor, red, 1.0f, 0);
        auto intact = [&](uint8_t corner_red, uint8_t corner_blue) {
            const gfx::Image p = r->read_render_target(target);
            return p.width == 4 && p.height == 4 && pixel_is(p, 0, 0, 0, 0, 255, 255) && pixel_is(p, 1, 1, 255, 0, 0, 255) &&
                   pixel_is(p, 2, 2, 255, 0, 0, 255) && pixel_is(p, 3, 1, 0, 0, 255, 255) &&
                   pixel_is(p, 3, 3, corner_red, 0, corner_blue, 255);
        };
        CHECK(intact(0, 255));
        r->set_resolution_scale(1, 1);
        CHECK(intact(0, 255));
        r->set_target_scale(target, 2);
        CHECK(intact(0, 255));
        r->clear(&corner, 1, gfx::kClearColor, red, 1.0f, 0);
        CHECK(intact(255, 0));
        r->set_render_target(0, gfx::Renderer::kDeviceDepth);
        r->set_target_scale(target, 0);  // the render resolution's again
        CHECK(intact(255, 0));
        r->destroy_texture(target);
        r->set_target_scale(target, 2);  // released: harmless
    }
    r->set_resolution_scale(1, 1);

    // Present flips: the frame becomes the front buffer; the next back buffer is the other one.
    CHECK(r->back_index() == 0 && r->front_index() == 1);
    r->present();
    CHECK(r->frames_presented() == 1 && r->back_index() == 1 && r->front_index() == 0);
    gfx::Image front = r->read_front_buffer();
    CHECK(pixel_is(front, 0, 0, 0, 0, 255, 255) && pixel_is(front, 50, 45, 255, 0, 0, 255));
    CHECK(pixel_is(r->read_back_buffer(), 0, 0, 0, 0, 0, 0));
    const float grey[4] = {128 / 255.0f, 128 / 255.0f, 128 / 255.0f, 1};
    r->clear(nullptr, 0, gfx::kClearColor, grey, 0, 0);
    r->present();
    front = r->read_front_buffer();
    CHECK(pixel_is(front, 10, 10, 128, 128, 128, 255) || pixel_is(front, 10, 10, 127, 127, 127, 255));

    // Part of a frame buffer written from the CPU (CopyRects into the back
    // buffer): the rectangle only, the rest left as drawn, at 1x and at the
    // render scale 2x (the rectangle's pixels each 2x2 of the image's).
    for (uint32_t scale : {1u, 2u}) {
        r->set_resolution_scale(scale, scale);
        r->clear(nullptr, 0, gfx::kClearColor, blue, 1.0f, 0);
        gfx::Image patch{3, 2, std::vector<uint8_t>(3 * 2 * 4, 0)};
        for (size_t i = 0; i < patch.rgba.size(); i += 4) patch.rgba[i + 1] = 255, patch.rgba[i + 3] = 255;  // green
        r->write_frame_buffer_rect(r->back_index(), 10, 20, patch);
        r->write_frame_buffer_rect(r->back_index(), cfg.width - 2, 0, patch);  // past the edge: nothing
        r->write_frame_buffer_rect(r->back_index(), UINT32_MAX, 0, patch);
        const gfx::Image truncated{3, 2, {255, 0, 0, 255}};
        r->write_frame_buffer_rect(r->back_index(), 0, 0, truncated);
        gfx::Image oversized{UINT32_MAX, UINT32_MAX, {255, 0, 0, 255}};
        r->write_frame_buffer(r->back_index(), oversized);
        CHECK(r->read_shown(UINT32_MAX, 1).rgba.empty());
        CHECK(r->read_shown(0, 1).rgba.empty());
        r->present();
        const gfx::Image im = r->read_front_buffer_full();
        CHECK(im.width == cfg.width * scale && im.height == cfg.height * scale);
        const uint32_t s = scale;
        CHECK(pixel_is(im, 10 * s, 20 * s, 0, 255, 0, 255) && pixel_is(im, 13 * s - 1, 22 * s - 1, 0, 255, 0, 255));
        CHECK(pixel_is(im, 10 * s - 1, 20 * s, 0, 0, 255, 255) && pixel_is(im, 13 * s, 21 * s, 0, 0, 255, 255));
        CHECK(pixel_is(im, 10 * s, 20 * s - 1, 0, 0, 255, 255) && pixel_is(im, 12 * s, 22 * s, 0, 0, 255, 255));
        CHECK(pixel_is(im, cfg.width * s - 1, 0, 0, 0, 255, 255));
    }
    // Every pixel of a patch in its place at uneven scales: each of the
    // game's pixels sx wide and sy tall, the rows repeated whole.
    for (const auto& [sx, sy] : {std::pair{3u, 2u}, std::pair{1u, 3u}}) {
        r->set_resolution_scale(sx, sy);
        r->clear(nullptr, 0, gfx::kClearColor, blue, 1.0f, 0);
        gfx::Image patch{5, 3, std::vector<uint8_t>(5 * 3 * 4, 255)};
        for (uint32_t i = 0; i < 15; ++i) patch.rgba[i * 4] = uint8_t(i * 16), patch.rgba[i * 4 + 1] = uint8_t(255 - i * 8), patch.rgba[i * 4 + 2] = uint8_t(i * 3);
        r->write_frame_buffer_rect(r->back_index(), 7, 4, patch);
        r->present();
        const gfx::Image im = r->read_front_buffer_full();
        bool all = im.width == cfg.width * sx && im.height == cfg.height * sy;
        for (uint32_t y = 4 * sy; all && y < 7 * sy; ++y)
            for (uint32_t x = 7 * sx; all && x < 12 * sx; ++x) {
                const uint8_t* want = &patch.rgba[((y / sy - 4) * 5 + (x / sx - 7)) * 4];
                all = pixel_is(im, x, y, want[0], want[1], want[2], 255);
            }
        CHECK(all);
        // And nothing around it (the enlarging blit's edges).
        CHECK(pixel_is(im, 7 * sx - 1, 4 * sy, 0, 0, 255, 255) && pixel_is(im, 12 * sx, 6 * sy, 0, 0, 255, 255));
        CHECK(pixel_is(im, 7 * sx, 4 * sy - 1, 0, 0, 255, 255) && pixel_is(im, 11 * sx, 7 * sy, 0, 0, 255, 255));
    }
    r->set_resolution_scale(1, 1);

    if (argc > 1 && !part.starts_with("--")) CHECK(gfx::write_png(argv[1], front));
    CHECK(r->validation_errors() == 0);
    // A draw: a vertex program (oPos = v0, oD0 = v3) and the final combiner
    // passing v0 through, a triangle over the top-left of the buffer.
    {
        gfx::vsh::Program prog;
        gfx::vsh::Instruction mov_pos;
        mov_pos.mac = gfx::vsh::Mac::Mov;
        mov_pos.a.kind = gfx::vsh::Src::Input;
        mov_pos.a.index = 0;
        mov_pos.out_mask = 0xF;
        mov_pos.out_address = gfx::vsh::kPos;
        gfx::vsh::Instruction mov_d0 = mov_pos;
        mov_d0.a.index = 3;
        mov_d0.out_address = gfx::vsh::kD0;
        mov_d0.final = true;
        prog.code = {mov_pos, mov_d0};
        const auto vs = gfx::nv2a::vertex_program(prog, 0b1001);
        gfx::nv2a::CombinerSetup cs{};
        cs.final_abcd = 0x00000004u;  // D = v0
        cs.final_efgh = 0x00001400u;  // G = v0.a
        const auto fs = gfx::nv2a::combiners(cs);
        const float pos[3][4] = {{0, 0, 0.5f, 1}, {40, 0, 0.5f, 1}, {0, 40, 0.5f, 1}};
        const float col[3][4] = {{0, 1, 0, 1}, {0, 1, 0, 1}, {0, 1, 0, 1}};
        std::vector<float> vsu(gfx::nv2a::kVsUniformVec4s * 4, 0.0f), fsu(gfx::nv2a::kFsUniformVec4s * 4, 0.0f);
        vsu[gfx::nv2a::kVsPixels * 4] = vsu[gfx::nv2a::kVsPixels * 4 + 1] = 1.0f;  // no render-resolution scale, no squeeze
        vsu[gfx::nv2a::kVsScreen * 4 + 0] = 2.0f / float(cfg.width);
        vsu[gfx::nv2a::kVsScreen * 4 + 1] = 2.0f / float(cfg.height);
        vsu[gfx::nv2a::kVsScreen * 4 + 2] = 1.0f;
        gfx::DrawCmd d;
        d.vs_key = 1, d.fs_key = 2, d.vs_code = &vs, d.fs_code = &fs;
        d.inputs = 0b1001;
        d.vertex_count = 3;
        d.attributes[0] = &pos[0][0];
        d.attributes[3] = &col[0][0];
        d.vs_uniforms = vsu.data();
        d.fs_uniforms = fsu.data();
        d.scissor = {0, 0, cfg.width, cfg.height};
        const float black[4] = {0, 0, 0, 1};
        r->clear(nullptr, 0, gfx::kClearColor, black, 1, 0);
        r->draw(d);
        const gfx::Image im = r->read_back_buffer();
        CHECK(pixel_is(im, 5, 5, 0, 255, 0, 255));      // inside the triangle
        CHECK(pixel_is(im, 60, 40, 0, 0, 0, 255));      // outside
        // The vertex unit's 0 × rsq(0) is 0, not NaN: oD0 = v3.x × rsq(v3.x)
        // + v3.y with v3 = (0, 0.5, 0, 0) is 0.5 (IEEE's NaN is no grey).
        {
            gfx::vsh::Instruction rsq{};
            rsq.ilu = gfx::vsh::Ilu::Rsq;
            rsq.c.kind = gfx::vsh::Src::Input;
            rsq.c.index = 3;
            rsq.temp = 1;
            rsq.ilu_temp_mask = 0x8;
            gfx::vsh::Instruction mad = mov_d0;
            mad.mac = gfx::vsh::Mac::Mad;
            for (uint8_t& lane : mad.a.swizzle) lane = 0;
            mad.b.kind = gfx::vsh::Src::Temp;
            mad.b.index = 1;
            for (uint8_t& lane : mad.b.swizzle) lane = 0;
            mad.c = mov_d0.a;
            for (uint8_t& lane : mad.c.swizzle) lane = 1;
            gfx::vsh::Program zero;
            zero.code = {mov_pos, rsq, mad};
            const auto zvs = gfx::nv2a::vertex_program(zero, 0b1001);
            const float zcol[3][4] = {{0, 0.5f, 0, 0}, {0, 0.5f, 0, 0}, {0, 0.5f, 0, 0}};
            gfx::DrawCmd z = d;
            z.vs_key = 3, z.vs_code = &zvs;
            z.attributes[3] = &zcol[0][0];
            r->clear(nullptr, 0, gfx::kClearColor, black, 1, 0);
            r->draw(z);
            const gfx::Image zi = r->read_back_buffer();
            CHECK(pixel_is(zi, 5, 5, 128, 128, 128, 128) || pixel_is(zi, 5, 5, 127, 127, 127, 127));
        }
        // Two-sided lighting: oD0 = v3 (red) on the front, oB0 = v4 (green)
        // on the back. The triangle above is clockwise on screen, the
        // pipeline's front (which stays clockwise, whatever is culled).
        {
            gfx::vsh::Instruction mov_b0 = mov_d0;
            mov_b0.a.index = 4;
            mov_b0.out_address = gfx::vsh::kB0;
            gfx::vsh::Instruction d0 = mov_d0;
            d0.final = false;
            gfx::vsh::Program two;
            two.code = {mov_pos, d0, mov_b0};
            const auto tvs = gfx::nv2a::vertex_program(two, 0b11001);
            const float front_col[3][4] = {{1, 0, 0, 1}, {1, 0, 0, 1}, {1, 0, 0, 1}}, back_col[3][4] = {{0, 1, 0, 1}, {0, 1, 0, 1}, {0, 1, 0, 1}};
            const float reversed[3][4] = {{0, 0, 0.5f, 1}, {0, 40, 0.5f, 1}, {40, 0, 0.5f, 1}};
            for (uint32_t mode = 1; mode <= 1; ++mode) {
                gfx::nv2a::CombinerSetup tcs = cs;
                tcs.two_sided = uint16_t(mode);
                const auto tfs = gfx::nv2a::combiners(tcs);
                for (int flip = 0; flip < 2; ++flip) {
                    gfx::DrawCmd t = d;
                    t.vs_key = 4, t.vs_code = &tvs, t.fs_key = 10 + mode, t.fs_code = &tfs;
                    t.inputs = 0b11001;
                    t.attributes[0] = flip ? &reversed[0][0] : &pos[0][0];
                    t.attributes[3] = &front_col[0][0];
                    t.attributes[4] = &back_col[0][0];
                    r->clear(nullptr, 0, gfx::kClearColor, black, 1, 0);
                    r->draw(t);
                    const bool facing = (flip == 0) == (mode == 1);
                    CHECK(pixel_is(r->read_back_buffer(), 5, 5, facing ? 255 : 0, facing ? 0 : 255, 0, 255));
                }
            }
            // Unwritten back outputs retain (0,0,0,1); a masked write must
            // retain the defaults of the other components, including alpha.
            for (uint32_t partial = 0; partial < 2; ++partial) {
                gfx::vsh::Program defaults;
                gfx::vsh::Instruction last = mov_d0;
                defaults.code = {mov_pos, last};
                if (partial) {
                    defaults.code.back().final = false;
                    last = mov_b0;
                    last.out_mask = 4;  // green only
                    defaults.code.push_back(last);
                }
                const auto defaults_vs = gfx::nv2a::vertex_program(defaults, 0b11001);
                gfx::nv2a::CombinerSetup defaults_cs = cs;
                defaults_cs.two_sided = 1;
                const auto defaults_fs = gfx::nv2a::combiners(defaults_cs);
                gfx::DrawCmd defaults_draw = d;
                defaults_draw.vs_key = 0xC001 + partial;
                defaults_draw.vs_code = &defaults_vs;
                defaults_draw.fs_key = 11;
                defaults_draw.fs_code = &defaults_fs;
                defaults_draw.inputs = 0b11001;
                defaults_draw.attributes[0] = &reversed[0][0];  // the back face
                defaults_draw.attributes[3] = &front_col[0][0];
                defaults_draw.attributes[4] = &back_col[0][0];
                r->clear(nullptr, 0, gfx::kClearColor, black, 1, 0);
                r->draw(defaults_draw);
                CHECK(pixel_is(r->read_back_buffer(), 5, 5, 0, partial ? 255 : 0, 0, 255));
            }
        }
        // Depth bias, as the projected shadows have it. A red triangle behind
        // a green one (0.5), sloping away 0.01 a pixel: 32 slopes toward the
        // eye bring it in front, in one submission after another (each begins
        // with a draw without an offset, and must set the same offset again),
        // and not once the offset is limited to 1/4096 (a shadow on a floor
        // seen edge on, which would otherwise show through a wall).
        {
            const float slope[3][4] = {{0, 0, 0.55f, 1}, {40, 0, 0.95f, 1}, {0, 40, 0.55f, 1}};
            const float sloped[3][4] = {{1, 0, 0, 1}, {1, 0, 0, 1}, {1, 0, 0, 1}};
            gfx::DrawCmd near_one = d;
            near_one.depth_test = near_one.depth_write = true;
            near_one.depth_compare = gfx::Compare::LessEqual;
            gfx::DrawCmd biased = near_one;
            biased.attributes[0] = &slope[0][0];
            biased.attributes[3] = &sloped[0][0];
            biased.depth_write = false;
            biased.depth_bias = -128, biased.depth_slope = -32;
            for (const float limit : {0.0f, 0.0f, 1.0f / 4096}) {
                biased.depth_bias_limit = limit;
                r->clear(nullptr, 0, gfx::kClearColor | gfx::kClearDepth, black, 1, 0);
                r->draw(near_one);
                r->draw(biased);
                CHECK(pixel_is(r->read_back_buffer(), 5, 5, limit ? 0 : 255, limit ? 255 : 0, 0, 255));
            }
        }

        // A character's shadow (0x64820's state and pixel shader): a
        // silhouette, the left half of a picture, projected over the whole
        // frame in black at the game's 80/255. Its own shader has a hard
        // edge down the middle; the strength changes only how dark it is;
        // softened, the edge is a ramp about the same line, as dark as
        // before inside and clean outside. Then behind the light (q < 0)
        // the soft one draws nothing.
        {
            gfx::vsh::Program project;
            gfx::vsh::Instruction mov_t0 = mov_d0, to_d0 = mov_d0;
            to_d0.final = false;
            mov_t0.a.index = 9;
            mov_t0.out_address = gfx::vsh::kT0;
            project.code = {mov_pos, to_d0, mov_t0};
            const auto pvs = gfx::nv2a::vertex_program(project, 0b1000001001);
            gfx::nv2a::CombinerSetup game{};
            game.rgb_inputs[0] = 0xC8C40000u, game.rgb_outputs[0] = 0xC0u;
            game.alpha_inputs[0] = 0xD8D41010u, game.alpha_outputs[0] = 0xC0u;
            game.combiner_count = 1;
            game.final_abcd = 0x0000000Cu, game.final_efgh = 0x00001C00u;
            game.texture_modes = 1, game.texture_dims[0] = 2;
            game.alpha_func = 0x204;
            gfx::TextureData half;
            half.width = half.height = 64;
            for (uint32_t i = 0; i < 64 * 64; ++i)
                for (int k = 0; k < 4; ++k) half.rgba.push_back(i % 64 < 32 ? 255 : 0);
            const uint32_t silhouette = r->create_texture(half);
            const float w = float(cfg.width), h = float(cfg.height), a = 80.0f / 255.0f;
            const float at[3][4] = {{0, 0, 0.5f, 1}, {2 * w, 0, 0.5f, 1}, {0, 2 * h, 0.5f, 1}};
            const float tint[3][4] = {{0, 0, 0, a}, {0, 0, 0, a}, {0, 0, 0, a}};
            const float st[3][4] = {{0, 0, 0, 2}, {4, 0, 0, 2}, {0, 4, 0, 2}};
            const float behind[3][4] = {{0, 0, 0, -2}, {-4, 0, 0, -2}, {0, -4, 0, -2}};
            const float white[4] = {1, 1, 1, 1};
            auto row = [&](gfx::nv2a::ShadowLook look, float strength, const float (&coordinates)[3][4]) {
                gfx::nv2a::CombinerSetup setup = game;
                setup.shadow = look;
                const auto code = gfx::nv2a::combiners(setup);
                std::vector<float> uniforms(gfx::nv2a::kFsUniformVec4s * 4, 0.0f);
                uniforms[gfx::nv2a::kFsAlphaRef * 4] = 5;
                uniforms[gfx::nv2a::kFsAlphaRef * 4 + 1] = strength;
                uniforms[gfx::nv2a::kFsAlphaRef * 4 + 2] = 0.1f;
                for (uint32_t k = 0; k < 3; ++k) uniforms[gfx::nv2a::kFsTexScale * 4 + k] = 1;
                gfx::DrawCmd p = d;
                p.vs_key = 0x5AD0, p.vs_code = &pvs, p.fs_key = 0x5AD1 + look, p.fs_code = &code;
                p.inputs = 0b1000001001;
                p.attributes[0] = &at[0][0], p.attributes[3] = &tint[0][0], p.attributes[9] = &coordinates[0][0];
                p.blend = true;
                p.src_color = p.src_alpha = gfx::BlendFactor::SrcAlpha, p.dst_color = p.dst_alpha = gfx::BlendFactor::OneMinusSrcAlpha;
                p.textures[0] = silhouette;
                p.samplers[0].u = p.samplers[0].v = gfx::Address::Border;
                p.fs_uniforms = uniforms.data();
                r->clear(nullptr, 0, gfx::kClearColor, white, 1, 0);
                r->prepare(p);
                r->draw(p);
                const gfx::Image drawn = r->read_back_buffer();
                std::vector<int> across;
                for (uint32_t x = 0; x < cfg.width; ++x) across.push_back(drawn.rgba[(size_t(cfg.height / 2) * drawn.width + x) * 4]);
                return across;
            };
            auto close_to = [](int value, int wanted) { return std::abs(value - wanted) <= 2; };
            const size_t middle = cfg.width / 2, inside = cfg.width / 4, outside = cfg.width * 3 / 4;
            const auto plain = row(gfx::nv2a::kShadowPlain, 0, st);
            CHECK(close_to(plain[inside], 175) && close_to(plain[middle - 2], 175) && close_to(plain[middle + 2], 255) && close_to(plain[outside], 255));
            const auto lighter = row(gfx::nv2a::kShadowStrength, 0.5f, st);
            CHECK(close_to(lighter[inside], 215) && close_to(lighter[middle - 2], 215) && close_to(lighter[middle + 2], 255));
            const auto softer = row(gfx::nv2a::kShadowSoft, 1, st);
            CHECK(close_to(softer[inside], 175) && close_to(softer[outside], 255));
            CHECK(softer[middle - 2] > plain[middle - 2] + 4 && softer[middle + 2] < plain[middle + 2] - 4);
            CHECK(std::is_sorted(softer.begin() + std::ptrdiff_t(inside), softer.begin() + std::ptrdiff_t(outside)));
            const auto nothing = row(gfx::nv2a::kShadowSoft, 1, behind);
            CHECK(std::ranges::all_of(nothing, [](int v) { return v == 255; }));
            r->destroy_texture(silhouette);
        }
        // A texture: a 2x2 checker sampled by PASSTHRU-free PROJECT2D at texel centres.
        gfx::TextureData t;
        t.width = t.height = 2;
        t.rgba = {255, 0, 0, 255, 0, 0, 255, 255, 0, 0, 255, 255, 255, 0, 0, 255};
        const uint32_t tex = r->create_texture(t);
        CHECK(tex != 0);
        r->destroy_texture(tex);
    }

    graphics_regressions(*r, cfg);

    // The present pass without a window (read_presented): the frame
    // stretched to twice its size, sharp, is each texel as a 2×2 block,
    // through the identity gamma ramp; fitted into a wider window (4:3, a
    // width of 96 × 4/3 = 128), black bars at the sides; the CRT look and
    // smooth scaling change it.
    {
        gfx::Image frame{cfg.width, cfg.height, {}};
        for (uint32_t y = 0; y < cfg.height; ++y)
            for (uint32_t x = 0; x < cfg.width; ++x)
                for (uint8_t v : {uint8_t(x * 4), uint8_t(y * 5), uint8_t((x * 7 + y * 3) & 255), uint8_t(255)}) frame.rgba.push_back(v);
        r->write_frame_buffer(r->front_index(), frame);
        const gfx::Image shown_frame = r->read_front_buffer();
        gfx::Picture pic;
        pic.scaling = gfx::Picture::Scaling::Stretch;
        r->set_picture(pic);
        const gfx::Image two = r->read_presented(cfg.width * 2, cfg.height * 2);
        CHECK(two.width == cfg.width * 2 && two.height == cfg.height * 2);
        bool blocks = two.width == cfg.width * 2;
        for (uint32_t y = 0; y < two.height && blocks; ++y)
            for (uint32_t x = 0; x < two.width; ++x)
                blocks = blocks && std::equal(&two.rgba[(size_t(y) * two.width + x) * 4], &two.rgba[(size_t(y) * two.width + x) * 4 + 3],
                                              &shown_frame.rgba[(size_t(y / 2) * shown_frame.width + x / 2) * 4]);
        CHECK(blocks);
        pic.scaling = gfx::Picture::Scaling::Fit;
        r->set_picture(pic);
        const gfx::Image wide = r->read_presented(cfg.width * 2 + 40, cfg.height * 2);
        CHECK(wide.width == cfg.width * 2 + 40 && pixel_is(wide, 19, 10, 0, 0, 0, 0) && pixel_is(wide, 148, 10, 0, 0, 0, 0) &&
              pixel_is(wide, 20, 10, 0, 25, 15, 255) && pixel_is(wide, 147, 10, 252, 25, 200, 255));
        // The picture's own colours beside it (Picture::beside): none at 0,
        // and none asked for; else the edge's, darker outwards, the picture
        // itself as it was. A frame with a page in its middle half only gets
        // them over its own black sides too, as strong as is asked.
        {
            gfx::Picture beside = pic;
            beside.beside = 1;
            r->set_picture(beside);
            const gfx::Image lit = r->read_presented(cfg.width * 2 + 40, cfg.height * 2);
            const auto at = [](const gfx::Image& im, uint32_t x, uint32_t y, uint32_t k) { return int(im.rgba[(size_t(y) * im.width + x) * 4 + k]); };
            // (Red grows from left to right in the frame: from 0 to 252.)
            CHECK(at(lit, 149, 80, 0) > 150 && at(lit, 149, 80, 0) > at(lit, 166, 80, 0) && at(lit, 166, 80, 0) > 60 && at(lit, 18, 80, 0) < 60);
            CHECK(at(lit, 18, 80, 1) > at(lit, 1, 80, 1) && at(lit, 1, 80, 1) > 40);
            bool same = true;
            for (uint32_t y = 0; y < wide.height; ++y)
                for (uint32_t x = 20; x < 148; ++x)
                    for (uint32_t k = 0; k < 3; ++k) same = same && at(lit, x, y, k) == at(wide, x, y, k);
            CHECK(same);
            r->narrow(0.25f, 0.75f, 1);
            const gfx::Image page = r->read_presented(cfg.width * 2 + 40, cfg.height * 2);
            CHECK(at(page, 21, 80, 1) != at(wide, 21, 80, 1) && at(page, 84, 80, 1) == at(wide, 84, 80, 1) && at(page, 84, 80, 0) == at(wide, 84, 80, 0));
            r->narrow(0.25f, 0.75f, 0);
            CHECK(r->read_presented(cfg.width * 2 + 40, cfg.height * 2).rgba == wide.rgba);
            r->narrow(0, 1, 1);
            r->set_picture(pic);
            CHECK(r->read_presented(cfg.width * 2 + 40, cfg.height * 2).rgba == wide.rgba);
        }
        // A 16:9 window's every line is the picture's, and whole multiples
        // reach the last that fits (three times 48 lines in 256 x 144, as 480
        // in 2560 x 1440).
        pic.aspect = 16.0f / 9.0f;
        for (const auto scaling : {gfx::Picture::Scaling::Fit, gfx::Picture::Scaling::Integer}) {
            pic.scaling = scaling;
            r->set_picture(pic);
            const gfx::Image full = r->read_presented(cfg.height * 3 * 16 / 9, cfg.height * 3);
            CHECK(pixel_is(full, 128, 0, 128, 0, 224, 255) && pixel_is(full, 128, cfg.height * 3 - 1, 128, 235, 109, 255) &&
                  pixel_is(full, 0, 1, 0, 0, 0, 255) && pixel_is(full, full.width - 1, 1, 252, 0, 185, 255));
        }
        pic.aspect = 4.0f / 3.0f;
        pic.scaling = gfx::Picture::Scaling::Fit;
        r->set_picture(pic);
        // Drawn for a screen turned one to three quarters round: the same
        // picture, bars and all, turned clockwise as often; larger, and
        // shrunk to a quarter of its width (samples averaged along the frame's own x).
        // (And with its colours beside it, but for the steps strewn by the window's own pixels.)
        for (const uint32_t width : {cfg.width * 2 + 40, cfg.width / 4, cfg.width * 2 + 41}) {
            gfx::Picture beside = pic;
            beside.beside = width == cfg.width * 2 + 41 ? 0.8f : 0.0f;
            r->set_picture(beside);
            const gfx::Image upright = r->read_presented(width, cfg.height * 2);
            for (uint32_t turn = 1; turn < 4; ++turn) {
                const gfx::Image turned = r->read_presented(width, cfg.height * 2, turn);
                const uint32_t w = upright.width, h = upright.height;
                CHECK(turned.width == (turn & 1 ? h : w) && turned.height == (turn & 1 ? w : h));
                int most = 0;
                for (uint32_t y = 0; y < h && turned.rgba.size() == upright.rgba.size(); ++y)
                    for (uint32_t x = 0; x < w; ++x) {
                        const uint32_t tx = turn == 1 ? h - 1 - y : turn == 2 ? w - 1 - x : y, ty = turn == 1 ? x : turn == 2 ? h - 1 - y : w - 1 - x;
                        for (uint32_t k = 0; k < 3; ++k)
                            most = std::max(most, std::abs(int(upright.rgba[(size_t(y) * w + x) * 4 + k]) - int(turned.rgba[(size_t(ty) * turned.width + tx) * 4 + k])));
                    }
                CHECK(turned.rgba.size() == upright.rgba.size() && most <= (beside.beside > 0 ? 2 : 1));
            }
        }
        r->set_picture(pic);
        pic.scaling = gfx::Picture::Scaling::Stretch;
        for (int change = 0; change < 2; ++change) {
            gfx::Picture other = pic;
            if (change) other.smooth = true;
            else other.look = gfx::Picture::Look::Crt;
            r->set_picture(other);
            const gfx::Image im = r->read_presented(cfg.width * 2 + 7, cfg.height * 2);
            r->set_picture(pic);
            CHECK(im.rgba.size() == r->read_presented(cfg.width * 2 + 7, cfg.height * 2).rgba.size() &&
                  im.rgba != r->read_presented(cfg.width * 2 + 7, cfg.height * 2).rgba);
        }

        // Smooth the frame first, then apply the gamma ramp. A nonlinear ramp
        // distinguishes that order from interpolating gamma-corrected endpoints.
        uint8_t gamma[3][256]{};
        for (auto& channel : gamma) {
            channel[4] = 20;
            channel[12] = 200;
            channel[16] = 240;
        }
        for (size_t i = 0; i < frame.rgba.size(); i += 4)
            frame.rgba[i] = frame.rgba[i + 1] = frame.rgba[i + 2] = uint8_t(i / 4 % cfg.width == 0 ? 0 : 16);
        r->write_frame_buffer(r->front_index(), frame);
        r->set_gamma_ramp(gamma);
        pic.smooth = true;
        r->set_picture(pic);
        const gfx::Image gradient = r->read_presented(cfg.width * 2, cfg.height * 2);
        CHECK(pixel_is(gradient, 0, 10, 0, 0, 0, 255) && pixel_is(gradient, 1, 10, 20, 20, 20, 255) &&
              pixel_is(gradient, 2, 10, 200, 200, 200, 255) && pixel_is(gradient, 3, 10, 240, 240, 240, 255));
        for (auto& channel : gamma)
            for (unsigned i = 0; i < 256; ++i) channel[i] = uint8_t(i);
        r->set_gamma_ramp(gamma);

        // Shown at a quarter of its width: each window pixel is the average
        // of the four it covers, so one white column in four is an even
        // quarter grey (a single sample between the middle two saw none).
        for (size_t i = 0; i < frame.rgba.size(); i += 4) frame.rgba[i] = frame.rgba[i + 1] = frame.rgba[i + 2] = uint8_t(i / 4 % cfg.width % 4 ? 0 : 255);
        r->write_frame_buffer(r->front_index(), frame);
        for (const bool smooth : {false, true}) {
            pic.smooth = smooth;
            r->set_picture(pic);
            const gfx::Image quarter = r->read_presented(cfg.width / 4, cfg.height);
            for (uint32_t x = 0; x < quarter.width; ++x) CHECK(std::abs(int(quarter.rgba[(size_t(10) * quarter.width + x) * 4]) - 64) <= 2);
        }

        // The colour settings, on a frame of one colour: brightness halves
        // it, gamma lightens the middle, no saturation leaves its lightness,
        // a colour aid changes red but no grey; and all of them back at 1
        // give the frame's own bytes.
        auto shown = [&](const gfx::Picture& p, uint8_t cr, uint8_t cg, uint8_t cb) {
            for (size_t i = 0; i < frame.rgba.size(); i += 4) frame.rgba[i] = cr, frame.rgba[i + 1] = cg, frame.rgba[i + 2] = cb;
            r->write_frame_buffer(r->front_index(), frame);
            r->set_picture(p);
            const gfx::Image im = r->read_presented(cfg.width, cfg.height);
            return std::array<int, 3>{im.rgba.at(400), im.rgba.at(401), im.rgba.at(402)};
        };
        auto near = [](const std::array<int, 3>& a, int x, int y, int z) { return std::abs(a[0] - x) <= 2 && std::abs(a[1] - y) <= 2 && std::abs(a[2] - z) <= 2; };
        pic.smooth = false;
        gfx::Picture p = pic;
        p.brightness = 0.5f;
        CHECK(near(shown(p, 200, 100, 0), 100, 50, 0));
        p = pic, p.contrast = 0.5f;
        CHECK(near(shown(p, 255, 0, 128), 191, 64, 128));
        p = pic, p.gamma = 2.0f;
        CHECK(near(shown(p, 64, 255, 0), 128, 255, 0));
        p = pic, p.saturation = 0;
        CHECK(near(shown(p, 255, 0, 0), 76, 76, 76));
        for (const auto aid : {gfx::Picture::ColourAid::Protanopia, gfx::Picture::ColourAid::Deuteranopia, gfx::Picture::ColourAid::Tritanopia}) {
            p = pic, p.colour_aid = aid;
            CHECK(near(shown(p, 90, 90, 90), 90, 90, 90));
            const auto rose = shown(p, 180, 60, 60);
            CHECK(aid == gfx::Picture::ColourAid::Tritanopia || rose[1] > 70 || rose[2] > 70);
        }
        CHECK((shown(pic, 200, 100, 3) == std::array<int, 3>{200, 100, 3}));
        // SMAA's and FSR's images go at the present after they are turned off;
        // turned on again, they give the same picture.
        gfx::Picture smoothed = pic;
        smoothed.smaa = smoothed.fsr = true;
        gfx::Image with[2];
        for (gfx::Image& image : with) {
            r->write_frame_buffer(r->front_index(), frame);
            r->set_picture(smoothed);
            image = r->read_shown(cfg.width * 2, cfg.height * 2);
            r->set_picture(pic);
            for (int k = 0; k < 2; ++k) r->present();
        }
        CHECK(with[0].width == cfg.width * 2 && !with[0].rgba.empty() && with[0].rgba == with[1].rgba);
        // Stripes down the whole picture are sharpened as much in its top and
        // bottom rows as in the middle: nothing is read from beyond its edge.
        gfx::Image stripes{cfg.width, cfg.height, {}};
        for (uint32_t y = 0; y < cfg.height; ++y)
            for (uint32_t x = 0; x < cfg.width; ++x)
                for (const uint8_t v : {uint8_t(x % 8 < 4 ? 77 : 128), uint8_t(x % 8 < 4 ? 77 : 128), uint8_t(x % 8 < 4 ? 77 : 128), uint8_t(255)}) stripes.rgba.push_back(v);
        r->write_frame_buffer(r->front_index(), stripes);
        gfx::Picture sharpened;
        sharpened.fsr = true, sharpened.sharpness = 1.0f, sharpened.aspect = float(cfg.width) / float(cfg.height);
        r->set_picture(sharpened);
        const gfx::Image striped = r->read_shown(cfg.width * 2, cfg.height * 2);
        const auto row = [&](uint32_t y) {
            const auto at = striped.rgba.begin() + std::ptrdiff_t(size_t(y) * striped.width * 4);
            return std::vector<uint8_t>(at, at + std::ptrdiff_t(size_t(striped.width) * 4));
        };
        CHECK(striped.height == cfg.height * 2 && row(0) == row(striped.height / 2) && row(striped.height - 1) == row(striped.height / 2));
        r->set_picture({});
        std::puts("present pass drawn without a window: blocks at twice the size, bars, the CRT look and smooth scaling");
        CHECK(r->validation_errors() == 0);
    }

    // The optional effects on the 3D scene. The occlusion, over a grey frame
    // whose right half is nearer than its left: the left is shaded by the
    // step and no farther, the nearer side and a sky (depth 1) aren't at all.
    // The glow, over a black frame with a white square: it spreads around the
    // square, less and less, and nothing of a frame without a bright part
    // changes. Off, neither changes a pixel.
    if (r) {
        const float half_grey[4] = {128 / 255.0f, 128 / 255.0f, 128 / 255.0f, 1}, white[4] = {1, 1, 1, 1}, dark[4] = {0, 0, 0, 1};
        const int32_t half = int32_t(cfg.width / 2), high = int32_t(cfg.height);
        gfx::Renderer::SceneEffects e;
        e.view = {0, 0, cfg.width, cfg.height};
        e.across = e.down = float(cfg.width), e.middle_x = float(cfg.width) / 2, e.middle_y = float(cfg.height) / 2;
        e.a = 1, e.b = -30;  // depth 0.5 is 60 units away, 0.25 is 40
        const auto level = [&](const gfx::Image& im, int32_t x) { return int(im.rgba[(size_t(high / 2) * im.width + size_t(x)) * 4]); };
        const auto stepped = [&](float strength, float behind) {
            gfx::Picture pic;
            pic.occlusion = strength;
            r->set_picture(pic);
            r->clear(nullptr, 0, gfx::kClearColor | gfx::kClearDepth | gfx::kClearStencil, half_grey, behind, 0);
            const gfx::Rect right{half, 0, uint32_t(half), cfg.height};
            r->clear(&right, 1, gfx::kClearDepth, half_grey, 0.25f, 0);
            e.occlusion = true, e.glow = false;
            r->scene_effects(e);
            return r->read_back_buffer();
        };
        if (r->packs_depth()) {
            const gfx::Image off = stepped(0, 0.5f), on = stepped(1, 0.5f), sky = stepped(1, 1);
            CHECK(level(off, half - 1) == 128 && level(off, 2) == 128 && level(off, half + 4) == 128);
            CHECK(level(on, half - 1) < 120 && level(on, 2) > level(on, half - 1) && level(on, half + 8) >= 126);
            CHECK(level(sky, half - 1) == 128 && level(sky, 2) == 128);
            // A plain wall has none, its pixels at the frame's edges included.
            gfx::Picture shade;
            shade.occlusion = 1;
            r->set_picture(shade);
            r->clear(nullptr, 0, gfx::kClearColor | gfx::kClearDepth | gfx::kClearStencil, half_grey, 0.5f, 0);
            e.occlusion = true, e.glow = false;
            r->scene_effects(e);
            const gfx::Image wall = r->read_back_buffer();
            uint32_t shaded = 0;
            for (size_t i = 0; i < wall.rgba.size(); i += 4) shaded += wall.rgba[i] < 124;
            if (shaded) std::fprintf(stderr, "occlusion: %u pixels of a plain wall shaded, the corner's %d\n", shaded, wall.rgba[0]);
            CHECK(shaded == 0);
            // Of 1,920 lines it is found at a quarter of the size: shade up to the edge, none over it.
            gfx::Config tall = cfg;
            tall.width = 320, tall.height = 240, tall.scale_x = tall.scale_y = 8;
            std::string why;
            const auto large = gfx::Renderer::create(tall, &why);
            CHECK(large != nullptr);
            if (large) {
                gfx::Picture pic;
                pic.occlusion = 1;
                large->set_picture(pic);
                large->clear(nullptr, 0, gfx::kClearColor | gfx::kClearDepth | gfx::kClearStencil, half_grey, 0.5f, 0);
                const gfx::Rect right{160, 0, 160, 240};
                large->clear(&right, 1, gfx::kClearDepth, half_grey, 0.25f, 0);
                gfx::Renderer::SceneEffects whole = e;
                whole.view = {0, 0, 320, 240}, whole.across = whole.down = 320, whole.middle_x = 160, whole.middle_y = 120;
                whole.occlusion = true, whole.glow = false;
                large->scene_effects(whole);
                const gfx::Image im = large->read_back_buffer();
                const auto at = [&](size_t x) { return int(im.rgba[(120 * size_t(im.width) + x) * 4]); };
                CHECK(im.width == 320 && at(159) < 120 && at(20) >= 126 && at(159) < at(130) && at(161) >= 124 && at(200) >= 126);
                CHECK(large->validation_errors() == 0);
            }
        }
        const auto lit = [&](float strength, const float* square) {
            gfx::Picture pic;
            pic.glow = strength;
            r->set_picture(pic);
            r->clear(nullptr, 0, gfx::kClearColor, dark, 1, 0);
            const gfx::Rect lamp{half - 2, high / 2 - 2, 4, 4};
            r->clear(&lamp, 1, gfx::kClearColor, square, 1, 0);
            e.occlusion = false, e.glow = true;
            r->scene_effects(e);
            return r->read_back_buffer();
        };
        const gfx::Image off = lit(0, white), on = lit(1, white), dull = lit(1, half_grey);
        CHECK(level(off, half - 4) == 0 && level(off, half) == 255);
        CHECK(level(on, half) == 255 && level(on, half - 4) > 8 && level(on, half - 4) > level(on, half - 12));
        CHECK(level(dull, half) == 128 && level(dull, half - 4) == 0);
        r->set_picture({});
        for (int k = 0; k < 2; ++k) r->present();  // (their images go)
        CHECK(r->validation_errors() == 0);
        std::puts("effects on the scene: shade by a step in depth, a glow around a bright square, nothing with both off");

        // No memory for an effect's images: the frame stays as it was, and the
        // run goes on (it ended). Glow's second image fails, so one is half made.
        lit(0, white);  // (what a read-back needs is there)
        static PFN_vkAllocateMemory allocate = nullptr;
        static int left = 0;
        allocate = vkAllocateMemory, left = 1;
        vkAllocateMemory = [](VkDevice device, const VkMemoryAllocateInfo* info, const VkAllocationCallbacks* with, VkDeviceMemory* memory) -> VkResult {
            return left-- > 0 ? allocate(device, info, with, memory) : VK_ERROR_OUT_OF_DEVICE_MEMORY;
        };
        gfx::Image without;
        bool went_on = true;
        try {
            without = lit(1, white);
        } catch (const std::exception&) {
            went_on = false;
        }
        vkAllocateMemory = allocate;
        CHECK(went_on && left < 0 && without.rgba == off.rgba);
        CHECK(lit(1, white).rgba == off.rgba);  // (off until it is turned off and on again)
        lit(0, white), r->present();
        CHECK(lit(1, white).rgba == on.rgba);
        r->set_picture({});
        for (int k = 0; k < 2; ++k) r->clear(nullptr, 0, gfx::kClearColor, dark, 1, 0), r->present();  // (both frame buffers plain, as the render resolution's test compares them)

        // Memory refused once, by either name for it, for a target and for a
        // large texture's staging buffer: what is given back is waited for,
        // and the run goes on (it ended at a buffer, or at the other name).
        static VkResult refusal = VK_SUCCESS;
        for (const VkResult name : {VK_ERROR_OUT_OF_DEVICE_MEMORY, VK_ERROR_OUT_OF_HOST_MEMORY})
            for (const int before : {0, 1}) {  // (the image's own memory, then its texels')
                refusal = name, left = before;
                vkAllocateMemory = [](VkDevice device, const VkMemoryAllocateInfo* info, const VkAllocationCallbacks* with, VkDeviceMemory* memory) -> VkResult {
                    return left-- != 0 ? allocate(device, info, with, memory) : refusal;
                };
                gfx::TextureData big;
                big.width = big.height = 3072, big.rgba.assign(size_t(3072) * 3072 * 4, 0x5A), big.rgba[1] = 0x11, big.rgba[2] = 0x22, big.rgba[3] = 0x33;
                uint32_t id = 0;
                try {
                    id = r->create_texture(big);
                    r->read_back_buffer();
                } catch (const std::exception&) {
                }
                vkAllocateMemory = allocate;
                CHECK(id != 0 && left < 0);
                if (id) r->destroy_texture(id);
            }
        r->set_picture({});
        for (int k = 0; k < 2; ++k) r->present();
        CHECK(r->validation_errors() == 0);

        // No memory for a render resolution: from 1x half as much until it
        // fits, else back to the one before. None for SMAA's images: without it.
        static VkDeviceSize most = 0;
        const auto short_of = [&](VkDeviceSize bytes) {
            most = bytes;
            vkAllocateMemory = [](VkDevice device, const VkMemoryAllocateInfo* info, const VkAllocationCallbacks* with, VkDeviceMemory* memory) -> VkResult {
                return info->allocationSize <= most ? allocate(device, info, with, memory) : VK_ERROR_OUT_OF_DEVICE_MEMORY;
            };
        };
        const VkDeviceSize one = VkDeviceSize(r->config().width) * r->config().height * 4;
        const gfx::Image plain = r->read_front_buffer();
        gfx::g_refused = 0;
        CHECK(r->resolution_scale_x() == 1);
        short_of(one * 24);  // (4x: 16, and what the driver rounds up)
        r->set_resolution_scale(8, 8);
        const uint32_t fits = r->resolution_scale_x();
        CHECK(fits > 1 && fits < 8 && fits == r->resolution_scale_y() && gfx::g_refused.exchange(0) == gfx::kRefusedScale);
        CHECK(r->read_front_buffer().rgba == plain.rgba);
        if (fits > 1) {
            r->set_resolution_scale(8, 7);
            CHECK(r->resolution_scale_x() == fits && r->resolution_scale_y() == fits && gfx::g_refused.exchange(0) == gfx::kRefusedScale);
        }
        short_of(0);
        gfx::Picture smoothed;
        smoothed.smaa = true;
        r->set_picture(smoothed);
        const gfx::Image off_again = r->read_shown(r->config().width * fits, r->config().height * fits);
        CHECK(!off_again.rgba.empty() && gfx::g_refused.exchange(0) == gfx::kRefusedSmaa);
        r->present();
        CHECK(gfx::g_refused == 0);  // (said once)
        for (int k = 0; k < 2; ++k) r->set_picture({}), r->present(), r->set_picture(smoothed);
        r->read_shown(r->config().width * fits, r->config().height * fits);
        CHECK(gfx::g_refused.exchange(0) == gfx::kRefusedSmaa);  // (turned off and on: tried again)
        // With replacement pictures on the GPU those give way first: neither
        // told nor lowered for good, but asked of the host (g_short); without
        // them, or once they are gone, as above.
        {
            r->set_picture({});
            r->present();
            gfx::TextureData picture;
            picture.width = picture.height = 8, picture.rgba.assign(8 * 8 * 4, 0x66), picture.replaces = true;
            vkAllocateMemory = allocate;
            const uint32_t held = r->create_texture(picture);
            r->read_back_buffer();  // (made)
            short_of(0), gfx::g_short_bytes = 0;
            r->set_picture(smoothed);
            r->read_shown(r->config().width * fits, r->config().height * fits);
            CHECK(gfx::g_refused == 0 && gfx::g_short.exchange(0) == gfx::kRefusedSmaa && gfx::g_short_bytes.exchange(0) > 0);
            r->set_resolution_scale(8, 7);
            CHECK(r->resolution_scale_x() == fits && gfx::g_refused == 0 && gfx::g_short.exchange(0) == gfx::kRefusedScale);
            r->destroy_texture(held);
            r->try_refused(gfx::kRefusedSmaa);
            r->present();
            r->read_shown(r->config().width * fits, r->config().height * fits);
            CHECK(gfx::g_short == 0 && gfx::g_refused.exchange(0) == gfx::kRefusedSmaa);
            // (Room again: it is drawn with, without the player's doing.)
            vkAllocateMemory = allocate;
            r->try_refused(gfx::kRefusedSmaa);
            r->present();
            r->read_shown(r->config().width * fits, r->config().height * fits);
            r->set_picture({});
            r->set_resolution_scale(fits, fits);
            CHECK(gfx::g_short == 0 && gfx::g_refused == 0 && r->resolution_scale_x() == fits);
            r->present();
            gfx::g_short_bytes = 0;
        }
        // The game's next target there is no memory for: a lower render
        // resolution (or, for a target of its own scale, that), and it's made.
        // A screenshot there is none for is an empty image.
        r->set_picture({});
        if (fits > 1) {
            // (1x, and what the driver rounds up: to 16 KB pages, and more beside, on Apple's processors.)
#if defined(__APPLE__)
            const VkDeviceSize least = std::max<VkDeviceSize>(one * 3, 64 << 10);
#else
            const VkDeviceSize least = one * 3;
#endif
            short_of(least);
            CHECK(r->read_presented(r->config().width * 4, r->config().height * 4).rgba.empty());
            // (And where only its way back is refused, FSR 1's images just made for it.)
            left = 3;
            vkAllocateMemory = [](VkDevice device, const VkMemoryAllocateInfo* info, const VkAllocationCallbacks* with, VkDeviceMemory* memory) -> VkResult {
                return left-- > 0 ? allocate(device, info, with, memory) : VK_ERROR_OUT_OF_DEVICE_MEMORY;
            };
            gfx::Picture larger;
            larger.fsr = true;
            r->set_picture(larger);
            CHECK(r->read_presented(r->config().width * 5, r->config().height * 5).rgba.empty() && left < 0 && gfx::g_refused == 0);
            r->set_picture({});
            short_of(least);
            const uint32_t own = r->create_render_target(r->config().width, r->config().height, 4);
            CHECK(r->validation_errors() == 0);  // (asked of the render thread: it has made it)
            CHECK(own && r->resolution_scale_x() == fits && gfx::g_refused == 0);
            const uint32_t next = r->create_render_target(r->config().width, r->config().height);
            const uint32_t depth = r->create_depth_target(r->config().width, r->config().height);
            CHECK(r->read_front_buffer().rgba.size() == plain.rgba.size());
            CHECK(next && depth && r->resolution_scale_x() == 1 && r->resolution_scale_y() == 1 && gfx::g_refused.exchange(0) == gfx::kRefusedScale);
            CHECK(r->read_render_target(next).rgba.size() == size_t(one));
            for (const uint32_t id : {own, next, depth}) r->destroy_texture(id);
        }
        vkAllocateMemory = allocate;
        r->set_picture({});
        r->set_resolution_scale(1, 1);
        CHECK(r->resolution_scale_x() == 1 && gfx::g_refused == 0);
        for (int k = 0; k < 2; ++k) r->present();
        CHECK(r->validation_errors() == 0);
    }

    // DXT1, 3 and 5 sampled from their blocks on the GPU (BC1-3) against the
    // CPU decoder: an 8×8 texture of pseudo-random blocks (both DXT1 modes,
    // both DXT5 alpha modes) on an 8×8 square, one pixel a texel.
    if (r && r->takes_blocks()) {
        gfx::vsh::Program prog;
        gfx::vsh::Instruction pos{};
        pos.mac = gfx::vsh::Mac::Mov;
        pos.a.kind = gfx::vsh::Src::Input;
        pos.a.index = 0;
        pos.out_mask = 0xF;
        pos.out_address = gfx::vsh::kPos;
        gfx::vsh::Instruction uv = pos;
        uv.a.index = 9;
        uv.out_address = gfx::vsh::kT0;
        uv.final = true;
        prog.code = {pos, uv};
        const auto vs = gfx::nv2a::vertex_program(prog, 1u | 1u << 9);
        gfx::nv2a::CombinerSetup cs{};
        cs.texture_modes = 1;          // stage 0 PROJECT2D
        cs.texture_dims[0] = 2;
        cs.final_abcd = 0x00000008u;   // D = t0
        cs.final_efgh = 0x00001800u;   // G = t0.a
        const auto fs = gfx::nv2a::combiners(cs);
        const float pos_v[4][4] = {{0, 0, 0.5f, 1}, {8, 0, 0.5f, 1}, {0, 8, 0.5f, 1}, {8, 8, 0.5f, 1}};
        const float uv_v[4][4] = {{0, 0, 0, 1}, {1, 0, 0, 1}, {0, 1, 0, 1}, {1, 1, 0, 1}};
        std::vector<float> vsu(gfx::nv2a::kVsUniformVec4s * 4, 0.0f), fsu(gfx::nv2a::kFsUniformVec4s * 4, 0.0f);
        vsu[gfx::nv2a::kVsPixels * 4] = vsu[gfx::nv2a::kVsPixels * 4 + 1] = 1.0f;  // no render-resolution scale, no squeeze
        vsu[gfx::nv2a::kVsScreen * 4 + 0] = 2.0f / float(cfg.width);
        vsu[gfx::nv2a::kVsScreen * 4 + 1] = 2.0f / float(cfg.height);
        vsu[gfx::nv2a::kVsScreen * 4 + 2] = 1.0f;
        for (uint32_t k = 0; k < 4; ++k) fsu[(gfx::nv2a::kFsTexScale) * 4 + k] = 1;
        uint32_t seed = 12345;
        auto rnd = [&] { seed = seed * 1664525u + 1013904223u; return uint8_t(seed >> 24); };
        const struct { uint32_t code, block; } kinds[] = {{0x0C, 8}, {0x0E, 16}, {0x0F, 16}};
        for (const auto& kd : kinds) {
            gfx::TextureShape shape;
            std::string why;
            CHECK(gfx::texture_shape(kd.code << 8 | 0x20u | 1u << 16 | 3u << 20 | 3u << 24, 0, &shape, &why));
            std::vector<uint8_t> blocks(4 * kd.block);
            for (auto& b : blocks) b = rnd();
            // Both colour orders and, for DXT5, both alpha orders.
            for (uint32_t b = 0; b < 4; ++b) {
                uint8_t* c = &blocks[b * kd.block + (kd.block == 16 ? 8 : 0)];
                const bool c0_first = c[1] > c[3] || (c[1] == c[3] && c[0] > c[2]);
                if (((b & 1) != 0) != c0_first) std::swap(c[0], c[2]), std::swap(c[1], c[3]);
                if (kd.code != 0x0F) continue;  // only DXT5 has the two alpha orders
                const bool a0_first = blocks[b * 16] > blocks[b * 16 + 1];
                if ((((b >> 1) & 1) != 0) != a0_first) std::swap(blocks[b * 16], blocks[b * 16 + 1]);
            }
            // Draws the texture over the square and returns how far its pixels are from `want`.
            auto drawn = [&](uint32_t tex, const gfx::TextureData& want) {
                gfx::DrawCmd d;
                d.vs_key = 900, d.fs_key = 901, d.vs_code = &vs, d.fs_code = &fs;
                d.inputs = 1u | 1u << 9;
                d.vertex_count = 4;
                d.primitive = gfx::Primitive::TriangleStrip;
                d.attributes[0] = &pos_v[0][0];
                d.attributes[9] = &uv_v[0][0];
                d.vs_uniforms = vsu.data();
                d.fs_uniforms = fsu.data();
                d.scissor = {0, 0, cfg.width, cfg.height};
                d.textures[0] = tex;
                d.samplers[0].mag = d.samplers[0].min = gfx::Filter::Nearest;
                const float clear[4] = {0, 0, 0, 0};
                r->clear(nullptr, 0, gfx::kClearColor, clear, 1, 0);
                r->draw(d);
                const gfx::Image im = r->read_back_buffer();
                int worst = 0;
                for (uint32_t y = 0; y < 8; ++y)
                    for (uint32_t x = 0; x < 8; ++x)
                        for (uint32_t ch = 0; ch < 4; ++ch)
                            worst = std::max(worst, std::abs(int(im.rgba[(size_t(y) * im.width + x) * 4 + ch]) - int(want.rgba[(size_t(y) * 8 + x) * 4 + ch])));
                return worst;
            };
            const gfx::TextureData cpu = gfx::decode_texture(shape, blocks.data());
            const uint32_t tex = r->create_texture(gfx::texture_blocks(shape, blocks.data()));
            // The GPU's interpolation may round the thirds, fifths and sevenths
            // differently: BC decoding leaves its precision to the hardware.
            // Mesa's lavapipe is within 2 of the decoder; a GTX 1080 Ti within
            // 4 (DXT1 and DXT3 colours) and 3 (DXT5), as GBTGhoulies found.
            constexpr int kBcTolerance = 4;
            const int worst = drawn(tex, cpu);
            if (worst > kBcTolerance) std::fprintf(stderr, "DXT format %#x: the GPU's texels differ from the decoder's by up to %d\n", kd.code, worst);
            CHECK(worst <= kBcTolerance);
            // New blocks into the same image (update_texture), then the decoded
            // texels as RGBA, made and updated: exact.
            std::vector<uint8_t> next(blocks.size());
            for (auto& v : next) v = rnd();
            const gfx::TextureData cpu2 = gfx::decode_texture(shape, next.data());
            CHECK(r->update_texture(tex, gfx::texture_blocks(shape, next.data())));
            CHECK(drawn(tex, cpu2) <= kBcTolerance);
            if (!threaded) CHECK(!r->update_texture(tex, cpu2));  // another shape (RGBA): refused
            else CHECK(r->update_texture(tex, cpu2) && drawn(tex, cpu2) == 0);  // made again, as RGBA
            r->destroy_texture(tex);
            const uint32_t plain = r->create_texture(cpu);
            CHECK(drawn(plain, cpu) == 0);
            CHECK(r->update_texture(plain, cpu2));
            CHECK(drawn(plain, cpu2) == 0);
            r->destroy_texture(plain);
            std::printf("DXT format %#x as BC on the GPU: within %d of the decoder\n", kd.code, worst);
        }
        // Memory refused, by its kind: the same pictures by other ways, and back again.
        {
            static VkPhysicalDeviceMemoryProperties types{};
            static PFN_vkGetPhysicalDeviceMemoryProperties2 told = nullptr;
            static PFN_vkAllocateMemory allocate = nullptr;
            static VkMemoryPropertyFlags refused = 0;
            static VkDeviceSize most = 0;
            static std::atomic<int> refusals{0};
            told = vkGetPhysicalDeviceMemoryProperties2;
            vkGetPhysicalDeviceMemoryProperties2 = [](VkPhysicalDevice gpu, VkPhysicalDeviceMemoryProperties2* all) { told(gpu, all), types = all->memoryProperties; };
            uint32_t used = 0, allowed = 0;
            const bool tells = r->gpu_memory(&used, &allowed);
            vkGetPhysicalDeviceMemoryProperties2 = told;
            bool apart = tells;  // whether what the CPU writes and the GPU's own are two memories
            for (uint32_t i = 0; i < types.memoryTypeCount && apart; ++i) {
                const VkMemoryPropertyFlags f = types.memoryTypes[i].propertyFlags;
                apart = !(f & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) || !(f & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) || types.memoryHeaps[types.memoryTypes[i].heapIndex].size < (VkDeviceSize(1) << 30);
            }
            allocate = vkAllocateMemory;
            const auto refuse = [&](VkMemoryPropertyFlags kind, VkDeviceSize over) {
                r->read_back_buffer();  // (what was asked for is done)
                refused = kind, most = over, refusals = 0;
                vkAllocateMemory = !kind ? allocate : [](VkDevice device, const VkMemoryAllocateInfo* info, const VkAllocationCallbacks* with, VkDeviceMemory* memory) -> VkResult {
                    if (info->allocationSize <= most || !(types.memoryTypes[info->memoryTypeIndex].propertyFlags & refused)) return allocate(device, info, with, memory);
                    ++refusals;
                    return VK_ERROR_OUT_OF_DEVICE_MEMORY;
                };
            };
            gfx::vsh::Program other = prog;
            other.code[1].a.index = 14;  // an attribute nothing has used yet
            const auto vs14 = gfx::nv2a::vertex_program(other, 1u | 1u << 14);
            const auto shown = [&](uint32_t tex, uint32_t uv_at) {
                const float at[4][4] = {{0, 0, 0.5f, 1}, {256, 0, 0.5f, 1}, {0, 256, 0.5f, 1}, {256, 256, 0.5f, 1}};
                gfx::DrawCmd c;
                c.vs_key = uv_at == 14 ? 914 : 900, c.fs_key = 901, c.vs_code = uv_at == 14 ? &vs14 : &vs, c.fs_code = &fs;
                c.inputs = 1u | 1u << uv_at, c.vertex_count = 4, c.primitive = gfx::Primitive::TriangleStrip;
                c.attributes[0] = &at[0][0], c.attributes[uv_at] = &uv_v[0][0];
                c.vs_uniforms = vsu.data(), c.fs_uniforms = fsu.data(), c.scissor = {0, 0, cfg.width, cfg.height};
                c.textures[0] = tex, c.samplers[0].mag = c.samplers[0].min = gfx::Filter::Nearest;
                const float clear[4] = {0, 0, 0, 0};
                r->clear(nullptr, 0, gfx::kClearColor, clear, 1, 0);
                r->draw(c);
                return r->read_back_buffer().rgba;
            };
            if (apart) {
                // Large textures (colour, grey, blocks) without a buffer to go through; first with one.
                std::array<gfx::TextureData, 3> large;
                for (uint32_t k = 0; k < 3; ++k) {
                    gfx::TextureData& t = large[k];
                    t.width = t.height = k == 2 ? 4096 : 2560;
                    t.blocks = k == 2 ? gfx::Blocks::Bc1 : gfx::Blocks::None;
                    t.rgba.resize(k == 2 ? size_t(4096) * 4096 / 2 : size_t(2560) * 2560 * 4);
                    for (size_t i = 0; i < t.rgba.size(); ++i) t.rgba[i] = k == 1 ? uint8_t(i % 4 == 3 ? 255 : i / 4 / 2560 / 7 + i / 4 % 2560 / 5) : rnd();
                }
                for (const gfx::TextureData& t : large) {
                    const uint32_t with = r->create_texture(t);
                    const auto want = shown(with, 9);
                    refuse(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT, 65536);
                    const uint32_t without = r->create_texture(t);
                    const auto got = shown(without, 9);
                    CHECK(refusals > 0 && got == want);
                    CHECK(r->update_texture(without, t) && shown(without, 9) == want);
                    refuse(0, 0);
                    r->destroy_texture(with), r->destroy_texture(without);
                }
                // Vertices of an attribute there is no segment for.
                const uint32_t tex = r->create_texture(large[0]);
                const auto want = shown(tex, 9);
                refuse(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT, 65536);
                CHECK(shown(tex, 14) == want && refusals > 0);
                uint32_t first = 0;
                CHECK(r->arena_alloc(8, &first) && !r->arena_attribute(14, first));
                refuse(0, 0);
                float* there = nullptr;
                for (int k = 0; k < 100 && !(there = r->arena_attribute(14, first)); ++k) std::this_thread::sleep_for(std::chrono::milliseconds(50));  // (asked again a second later)
                CHECK(there && shown(tex, 14) == want);
                r->arena_free(first, 8);
                // A texture none has room for: smaller, and the host told.
                gfx::TextureData plain;
                plain.width = plain.height = 2560, plain.rgba.resize(size_t(2560) * 2560 * 4);
                for (size_t i = 0; i < plain.rgba.size(); ++i) plain.rgba[i] = uint8_t(0x11 * (i % 4 + 1));
                const uint32_t whole = r->create_texture(plain);
                const auto one_colour = shown(whole, 9);
                gfx::g_left_out = 0;
                refuse(~0u, VkDeviceSize(4) << 20);
                const uint32_t less = r->create_texture(plain);
                CHECK(shown(less, 9) == one_colour && refusals > 0 && (gfx::g_left_out.exchange(0) & gfx::kRefusedTextures));
                refuse(0, 0);
                for (const uint32_t id : {tex, whole, less}) r->destroy_texture(id);
                // A target written and read back a part at a time; made in the computer's memory, and back in the GPU's own.
                gfx::Image drawn;
                drawn.width = drawn.height = 512, drawn.rgba.resize(size_t(512) * 512 * 4);
                for (auto& b : drawn.rgba) b = rnd();
                refuse(VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0);
                const uint32_t target = r->create_render_target(512, 512, 4);
                r->write_render_target(target, drawn);
                CHECK(r->read_render_target(target).rgba == drawn.rgba && (gfx::g_left_out.exchange(0) & gfx::kRefusedNear));
                r->try_refused(gfx::kRefusedNear), r->present();
                r->read_back_buffer();
                CHECK(gfx::g_left_out.exchange(0) & gfx::kRefusedNear);  // (no room yet)
                refuse(0, 0);
                r->try_refused(gfx::kRefusedNear), r->present();
                CHECK(r->read_render_target(target).rgba == drawn.rgba && gfx::g_left_out == 0);
                // The images behind the bars' colours there: gone too, and made anew by the next picture.
                {
                    const gfx::Picture plain_picture = r->picture();
                    gfx::Picture beside = plain_picture;
                    beside.beside = 1;
                    r->set_picture(beside), r->narrow(0.125f, 0.875f, 1);
                    refuse(VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0);
                    (void)r->read_presented(cfg.width * 2, cfg.height);
                    const int first_time = refusals;
                    CHECK(first_time > 0 && (gfx::g_left_out.exchange(0) & gfx::kRefusedNear));
                    refuse(0, 0);
                    r->try_refused(gfx::kRefusedNear), r->present();
                    refuse(VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0);
                    (void)r->read_presented(cfg.width * 2, cfg.height);
                    CHECK(refusals > first_time / 2);  // (not the shown picture alone)
                    refuse(0, 0);
                    r->try_refused(gfx::kRefusedNear), r->present();
                    r->narrow(0, 1, 1), r->set_picture(plain_picture);
                    gfx::g_left_out = 0;
                }
                for (int k = 0; k < 700; ++k) r->present_unseen();  // (the read-back buffer goes)
                refuse(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT, VkDeviceSize(2) << 20);
                r->write_render_target(target, drawn);
                CHECK(r->read_render_target(target).rgba == drawn.rgba && refusals > 0);
                refuse(0, 0);
                r->destroy_texture(target);
            }
            // A submission refused twice goes through the third time.
            static PFN_vkQueueSubmit2 submit = nullptr;
            static std::atomic<int> times{0};
            const auto before = r->read_back_buffer();
            submit = vkQueueSubmit2, times = 2;
            vkQueueSubmit2 = [](VkQueue queue, uint32_t n, const VkSubmitInfo2* what, VkFence fence) -> VkResult {
                return times.fetch_sub(1) > 0 ? VK_ERROR_OUT_OF_DEVICE_MEMORY : submit(queue, n, what, fence);
            };
            CHECK(r->read_back_buffer().rgba == before.rgba && times < 0);
            vkQueueSubmit2 = submit;
            gfx::g_short_bytes = 0, gfx::g_short_main = false, gfx::g_left_out = 0;
            CHECK(r->validation_errors() == 0);
            std::printf("memory refused%s: the same pictures by other ways\n", apart ? "" : " (a submission's alone: this device has one memory)");
        }
        // BC7 (texture packs'): pseudo-random blocks of each of its eight
        // modes, sixteen a picture, and the reserved one: the GPU's texels
        // are the decoder's to the bit, as the format has it.
        const auto square = [&](uint32_t tex, float side, bool mipmaps) {
            const float at[4][4] = {{0, 0, 0.5f, 1}, {side, 0, 0.5f, 1}, {0, side, 0.5f, 1}, {side, side, 0.5f, 1}};
            gfx::DrawCmd d;
            d.vs_key = 900, d.fs_key = 901, d.vs_code = &vs, d.fs_code = &fs;
            d.inputs = 1u | 1u << 9, d.vertex_count = 4;
            d.primitive = gfx::Primitive::TriangleStrip;
            d.attributes[0] = &at[0][0], d.attributes[9] = &uv_v[0][0];
            d.vs_uniforms = vsu.data(), d.fs_uniforms = fsu.data();
            d.scissor = {0, 0, cfg.width, cfg.height};
            d.textures[0] = tex;
            d.samplers[0].mag = d.samplers[0].min = gfx::Filter::Nearest;
            d.samplers[0].mipmaps = mipmaps, d.samplers[0].max_level = mipmaps ? 8 : 0;
            const float clear[4] = {0, 0, 0, 0};
            r->clear(nullptr, 0, gfx::kClearColor | gfx::kClearDepth, clear, 1, 0);
            r->draw(d);
        };
        if (r->takes_bc7()) {
            int wrong = 0;
#if defined(__APPLE__)  // (Apple's GPUs don't make the reserved mode black; no encoder writes it)
            constexpr uint32_t kModes = 7;
#else
            constexpr uint32_t kModes = 8;
#endif
            for (uint32_t mode = 0; mode <= kModes; ++mode)
                for (int picture = 0; picture < 6; ++picture) {
                    gfx::TextureData t;
                    t.width = t.height = 16, t.blocks = gfx::Blocks::Bc7;
                    t.rgba.resize(256);
                    for (auto& b : t.rgba) b = rnd();
                    for (size_t b = 0; b < 256; b += 16) t.rgba[b] = uint8_t((t.rgba[b] << 1 | 1) << mode);
                    std::vector<uint8_t> want(16 * 16 * 4);
                    gfx::decode_bc7(t.rgba.data(), 16, 16, want.data());
                    const uint32_t tex = r->create_texture(t);
                    CHECK(tex != 0);
                    square(tex, 16, false);
                    const gfx::Image im = r->read_back_buffer();
                    int off = 0;
                    for (size_t y = 0; y < 16; ++y) off += std::memcmp(&im.rgba[y * im.width * 4], &want[y * 64], 64) != 0;
                    if (off) std::fprintf(stderr, "BC7 mode %u, picture %d: %d rows differ from the decoder's\n", mode, picture, off);
                    wrong += off;
                    r->destroy_texture(tex);
                }
            CHECK(wrong == 0);
            std::printf("BC7 on the GPU: the decoder's texels, %d rows apart\n", wrong);
        }
        // FSR 3's scene samples sharper levels: a 256x256 texture with a
        // colour to each level on 64 pixels shows its third; in a scene FSR 3
        // makes whole, at its own size, the second (the formula's -1). (Through
        // the render thread only: FSR 3's shaders take seconds to be made.)
        if (threaded) {
            gfx::TextureData t;
            t.width = t.height = 256, t.levels = 9;
            for (uint32_t l = 0; l < 9; ++l)
                for (uint32_t n = (256u >> l) * (256u >> l); n; --n)
                    for (const uint8_t v : {uint8_t(l == 0 || l > 2 ? 255 : 0), uint8_t(l == 1 || l > 2 ? 255 : 0), uint8_t(l >= 2 ? 255 : 0), uint8_t(255)})
                        t.rgba.push_back(v);
            const uint32_t tex = r->create_texture(t);
            square(tex, 64, true);
            CHECK(pixel_is(r->read_back_buffer(), 32, 32, 0, 0, 255, 255));
            const gfx::Picture was = r->picture();
            gfx::Picture p = was;
            p.fsr3 = true, p.fsr3_ratio = 1.0f;
            r->set_picture(p);
            r->end_scene({});
            r->present();
            square(tex, 64, true);
            r->end_scene({});
            const gfx::Image im = r->read_back_buffer();
            const uint8_t* at = &im.rgba[(size_t(32) * im.width + 32) * 4];
            std::printf("FSR 3's scene: the texel shown is %d %d %d\n", at[0], at[1], at[2]);
            if (qilin::gfx::fsr3_upscale_available()) CHECK(at[1] > 200 && at[2] < 50);
            r->set_picture(was);
            r->present();
            r->destroy_texture(tex);
            mirror_moves(*r, cfg);
        }
    }

    // Textures of grey, grey with alpha, alpha alone, and red and green
    // alone are kept packed (R8, R8G8, R8, R8G8, spread back by the view):
    // drawn exactly as the same texels as RGBA8, nearest and bilinear, and
    // with a border (where the renderer samples them as RGBA8). The RGBA8
    // one is the same texels with a coloured second level, never sampled,
    // which keeps it RGBA8.
    if (r) {
        gfx::vsh::Program prog;
        gfx::vsh::Instruction pos{};
        pos.mac = gfx::vsh::Mac::Mov;
        pos.a.kind = gfx::vsh::Src::Input;
        pos.a.index = 0;
        pos.out_mask = 0xF;
        pos.out_address = gfx::vsh::kPos;
        gfx::vsh::Instruction uv = pos;
        uv.a.index = 9;
        uv.out_address = gfx::vsh::kT0;
        uv.final = true;
        prog.code = {pos, uv};
        const auto vs = gfx::nv2a::vertex_program(prog, 1u | 1u << 9);
        gfx::nv2a::CombinerSetup cs{};
        cs.texture_modes = 1;          // stage 0 PROJECT2D
        cs.texture_dims[0] = 2;
        cs.final_abcd = 0x00000008u;   // D = t0
        cs.final_efgh = 0x00001800u;   // G = t0.a
        const auto fs = gfx::nv2a::combiners(cs);
        const float pos_v[4][4] = {{0, 0, 0.5f, 1}, {8, 0, 0.5f, 1}, {0, 8, 0.5f, 1}, {8, 8, 0.5f, 1}};
        std::vector<float> vsu(gfx::nv2a::kVsUniformVec4s * 4, 0.0f), fsu(gfx::nv2a::kFsUniformVec4s * 4, 0.0f);
        vsu[gfx::nv2a::kVsPixels * 4] = vsu[gfx::nv2a::kVsPixels * 4 + 1] = 1.0f;
        vsu[gfx::nv2a::kVsScreen * 4 + 0] = 2.0f / float(cfg.width);
        vsu[gfx::nv2a::kVsScreen * 4 + 1] = 2.0f / float(cfg.height);
        vsu[gfx::nv2a::kVsScreen * 4 + 2] = 1.0f;
        for (uint32_t k = 0; k < 4; ++k) fsu[(gfx::nv2a::kFsTexScale) * 4 + k] = 1;
        // The 8×8 square's pixels: texel centres (nearest), a quarter texel
        // across (bilinear), or half the square past each edge (a border).
        auto drawn = [&](uint32_t tex, int how) {
            const float lo = how == 2 ? -0.5f : how == 1 ? 0.25f / 8 : 0, hi = how == 2 ? 1.5f : how == 1 ? 8.25f / 8 : 1;
            const float uv_v[4][4] = {{lo, lo, 0, 1}, {hi, lo, 0, 1}, {lo, hi, 0, 1}, {hi, hi, 0, 1}};
            gfx::DrawCmd d;
            d.vs_key = 910, d.fs_key = 911, d.vs_code = &vs, d.fs_code = &fs;
            d.inputs = 1u | 1u << 9;
            d.vertex_count = 4;
            d.primitive = gfx::Primitive::TriangleStrip;
            d.attributes[0] = &pos_v[0][0];
            d.attributes[9] = &uv_v[0][0];
            d.vs_uniforms = vsu.data();
            d.fs_uniforms = fsu.data();
            d.scissor = {0, 0, cfg.width, cfg.height};
            d.textures[0] = tex;
            d.samplers[0].mag = d.samplers[0].min = how == 0 ? gfx::Filter::Nearest : gfx::Filter::Linear;
            d.samplers[0].anisotropy = 0;
            if (how == 2) d.samplers[0].u = d.samplers[0].v = gfx::Address::Border;
            const float clear[4] = {0.5f, 0.5f, 0.5f, 0.5f};
            r->clear(nullptr, 0, gfx::kClearColor, clear, 1, 0);
            r->draw(d);
            const gfx::Image im = r->read_back_buffer();
            std::vector<uint8_t> out;
            for (uint32_t y = 0; y < 8; ++y) out.insert(out.end(), &im.rgba[size_t(y) * im.width * 4], &im.rgba[(size_t(y) * im.width + 8) * 4]);
            return out;
        };
        uint32_t seed = 777;
        auto rnd = [&] { seed = seed * 1664525u + 1013904223u; return uint8_t(seed >> 24); };
        for (int kind = 0; kind < 4; ++kind) {  // grey, grey with alpha, alpha alone, red and green
            auto texels = [&] {
                gfx::TextureData t;
                t.width = t.height = 8;
                for (int i = 0; i < 64; ++i) {
                    const uint8_t v = kind == 2 ? 0 : rnd(), a = kind == 0 ? 255 : kind == 3 ? 0 : rnd();
                    t.rgba.insert(t.rgba.end(), {v, kind == 3 ? rnd() : v, kind == 3 ? uint8_t(0) : v, a});
                }
                return t;
            };
            const gfx::TextureData packed_texels = texels();
            gfx::TextureData rgba_texels = packed_texels;
            rgba_texels.levels = 2;
            for (int i = 0; i < 16; ++i) rgba_texels.rgba.insert(rgba_texels.rgba.end(), {255, 0, 0, 255});
            const uint32_t packed = r->create_texture(packed_texels), rgba = r->create_texture(rgba_texels);
            for (int how = 0; how < 3; ++how) {
                const std::vector<uint8_t> a = drawn(packed, how), b = drawn(rgba, how);
                CHECK(a == b);
                if (how == 0) {  // and the texels themselves
                    std::vector<uint8_t> want;
                    for (uint32_t y = 0; y < 8; ++y)
                        want.insert(want.end(), &packed_texels.rgba[y * 32], &packed_texels.rgba[y * 32 + 32]);
                    CHECK(a == want);
                }
            }
            // New texels of the same kind into it; colour ones are refused
            // (the caller makes a texture of them).
            const gfx::TextureData next = texels();
            CHECK(r->update_texture(packed, next));
            gfx::TextureData next_rgba = next;
            next_rgba.levels = 2;
            for (int i = 0; i < 16; ++i) next_rgba.rgba.insert(next_rgba.rgba.end(), {255, 0, 0, 255});
            CHECK(r->update_texture(rgba, next_rgba));
            for (int how = 0; how < 3; ++how) CHECK(drawn(packed, how) == drawn(rgba, how));
            gfx::TextureData colour = next;
            colour.rgba[kind == 3 ? 2 : 1] ^= 1;
            CHECK(r->update_texture(packed, colour) == threaded);  // (through the render thread made again instead)
            // Given with its texels (give_texture): into the image where it
            // takes them, else made again; the picture the same either way.
            gfx::TextureData given = next_rgba;
            CHECK(r->give_texture(rgba, std::move(given)) == rgba);
            std::vector<uint8_t> want[3];
            for (int how = 0; how < 3; ++how) want[how] = drawn(rgba, how);
            gfx::TextureData smaller = next;
            const uint32_t remade = r->give_texture(rgba, std::move(smaller));
            CHECK(remade != 0 && (remade == rgba) == threaded);
            for (int how = 0; how < 3; ++how) CHECK(drawn(remade, how) == want[how]);
            CHECK(r->give_texture(remade, gfx::TextureData{}) == 0);  // no texels: gone
            r->destroy_texture(packed);
        }
        std::puts("grey, grey and alpha, alpha, and red and green textures kept packed: drawn exactly as RGBA8");
    }

    // A depth target packed as the console's D24S8 words (pack_depth): depth
    // 0.25 and stencil 0x5A over it all, then 1.0 and 3 over its left half.
    // 0.25 is 0x400000 in 24 bits: alpha 0x40, red and green 0, blue the
    // stencil; 1.0 is 0xFFFFFF.
    {
        const uint32_t target = r->create_render_target(16, 8), depth = r->create_depth_target(16, 8);
        const uint32_t packed = r->create_render_target(16, 8);
        r->set_render_target(target, depth);
        const float none[4] = {0, 0, 0, 0};
        r->clear(nullptr, 0, gfx::kClearDepth | gfx::kClearStencil, none, 0.25f, 0x5A);
        const gfx::Rect left{0, 0, 8, 8};
        r->clear(&left, 1, gfx::kClearDepth | gfx::kClearStencil, none, 1.0f, 3);
        if (r->pack_depth(depth, packed)) {
            const gfx::Image im = r->read_render_target(packed);
            CHECK(pixel_is(im, 0, 0, 0xFF, 0xFF, 3, 0xFF) && pixel_is(im, 7, 7, 0xFF, 0xFF, 3, 0xFF));
            CHECK(pixel_is(im, 8, 0, 0, 0, 0x5A, 0x40) && pixel_is(im, 15, 7, 0, 0, 0x5A, 0x40));
            // Drawn into again after: packed again, it follows.
            r->set_render_target(target, depth);
            r->clear(nullptr, 0, gfx::kClearDepth | gfx::kClearStencil, none, 1.0f, 0);
            CHECK(r->pack_depth(depth, packed));
            CHECK(pixel_is(r->read_render_target(packed), 12, 4, 0xFF, 0xFF, 0, 0xFF));
            std::printf("depth target packed as D24S8 words\n");
        } else {
            std::printf("depth targets can't be sampled on this device: packing skipped\n");
        }
        r->set_render_target(0, gfx::Renderer::kDeviceDepth);
        r->destroy_texture(packed);
        r->destroy_texture(depth);
        r->destroy_texture(target);
        CHECK(r->validation_errors() == 0);
    }

    // Fans added to the draw before (Renderer::extend): the same picture as
    // each drawn on its own, overlapping and blended, in one draw. Refused
    // after anything else was queued, and by the renderer itself.
    {
        gfx::vsh::Program prog;
        gfx::vsh::Instruction to_pos;
        to_pos.mac = gfx::vsh::Mac::Mov;
        to_pos.a.kind = gfx::vsh::Src::Input;
        to_pos.out_mask = 0xF;
        to_pos.out_address = gfx::vsh::kPos;
        gfx::vsh::Instruction to_d0 = to_pos;
        to_d0.a.index = 3;
        to_d0.out_address = gfx::vsh::kD0;
        to_d0.final = true;
        prog.code = {to_pos, to_d0};
        gfx::nv2a::CombinerSetup setup{};
        setup.final_abcd = 0x00000004u, setup.final_efgh = 0x00001400u;
        const auto vs = gfx::nv2a::vertex_program(prog, 0b10001001), fs = gfx::nv2a::combiners(setup);
        std::vector<float> vsu(gfx::nv2a::kVsUniformVec4s * 4, 0.0f), fsu(gfx::nv2a::kFsUniformVec4s * 4, 0.0f);
        vsu[gfx::nv2a::kVsPixels * 4] = vsu[gfx::nv2a::kVsPixels * 4 + 1] = 1.0f;
        vsu[gfx::nv2a::kVsScreen * 4] = 2.0f / float(cfg.width), vsu[gfx::nv2a::kVsScreen * 4 + 1] = 2.0f / float(cfg.height);
        vsu[gfx::nv2a::kVsScreen * 4 + 2] = 1.0f;
        const uint32_t square[6] = {0, 1, 2, 0, 2, 3};
        const float one[4] = {1, 1, 1, 1};
        gfx::DrawCmd d;
        d.vs_key = 0xE7001, d.fs_key = 0xE7002, d.vs_code = &vs, d.fs_code = &fs, d.vs_program = &prog, d.fs_setup = &setup;
        d.inputs = 0b10001001, d.constant_inputs = 1u << 7, d.vertex_count = 4, d.indices = square, d.index_count = 6;
        d.attributes[7] = one;
        d.vs_uniforms = vsu.data(), d.fs_uniforms = fsu.data();
        d.scissor = {0, 0, cfg.width, cfg.height};
        d.blend = true, d.src_color = d.src_alpha = gfx::BlendFactor::SrcAlpha, d.dst_color = d.dst_alpha = gfx::BlendFactor::OneMinusSrcAlpha;
        const float black[4] = {0, 0, 0, 1};
        gfx::Image shots[2];
        uint64_t draws[2] = {};
        for (const bool joined : {false, true}) {
            r->clear(nullptr, 0, gfx::kClearColor, black, 1, 0);
            const uint64_t before = r->counts().draws;
            uint32_t refused = 0;
            for (uint32_t k = 0; k < 400; ++k) {
                const float x = float(k * 7 % 50), y = float(k * 11 % 40);
                const float pos[4][4] = {{x, y, 0.5f, 1}, {x + 9, y, 0.5f, 1}, {x + 9, y + 7, 0.5f, 1}, {x, y + 7, 0.5f, 1}};
                float col[4][4];
                for (auto& c : col) c[0] = float(k % 3) / 2, c[1] = float(k % 5) / 4, c[2] = float(k % 7) / 6, c[3] = 0.6f;
                gfx::Renderer::Room room;
                if (joined && k && r->extend(4, 6, room)) {
                    std::memcpy(room.attributes[0], pos, sizeof pos), std::memcpy(room.attributes[3], col, sizeof col);
                    for (uint32_t i = 0; i < 6; ++i) room.indices[i] = room.first + square[i];
                    CHECK(!room.attributes[7]);
                    continue;
                }
                refused += joined && k;
                d.attributes[0] = &pos[0][0], d.attributes[3] = &col[0][0];
                r->draw(d);
            }
            CHECK(refused == (joined && !r->extends() ? 399u : 0u));
            shots[joined] = r->read_back_buffer();
            draws[joined] = r->counts().draws - before;
        }
        CHECK(shots[0].rgba == shots[1].rgba && draws[0] == 400 && draws[1] == (r->extends() ? 1u : 400u));
        gfx::Renderer::Room room;
        CHECK(!r->extend(4, 6, room));  // (read back: it is on its way)
        const float pos[4][4] = {{0, 0, 0.5f, 1}, {9, 0, 0.5f, 1}, {9, 7, 0.5f, 1}, {0, 7, 0.5f, 1}};
        d.attributes[0] = d.attributes[3] = &pos[0][0];
        r->draw(d);
        r->clear(nullptr, 0, gfx::kClearColor, black, 1, 0);
        CHECK(!r->extend(4, 6, room));
        CHECK(r->validation_errors() == 0);
    }

    if (threaded) lost_device(*r, cfg), card_gone_checks(*r, cfg);
    shadow_regressions(*r, cfg);
    level_with_camera(*r, cfg);

    // The pipeline library: two pipelines drawn with are kept in it; one's
    // blend factor damaged in the file, the next run leaves that one out
    // (it went to the driver as it was) and draws both the same. (Not again
    // through the render thread: it's the renderer's own, and each device
    // made and destroyed is a second on some drivers.)
    if (!threaded) {
        r.reset();
        const std::filesystem::path dir = std::filesystem::temp_directory_path() / ("qilin_library_" + fixture_id);
        std::filesystem::create_directories(dir);
        gfx::Config kept = cfg;
        kept.pipeline_cache = (dir / "cache.bin").string();
        const auto library = dir / "pipeline_library.bin";
        CyanTriangle triangle(cfg, 1, 2);
        gfx::DrawCmd& d = triangle.d;
        std::uintmax_t sizes[2] = {};
        // The cache file is another card's: it stays, and this card has its own beside it.
        const uint32_t foreign[10] = {32, 1, 0xFFFF1234, 0x5678};
        std::ofstream(dir / "cache.bin", std::ios::binary).write(reinterpret_cast<const char*>(foreign), sizeof foreign);
        for (int run = 0; run < 2; ++run) {
            std::string why;
            auto again = gfx::Renderer::create(kept, &why);
            CHECK(again != nullptr);
            if (!again) break;
            CHECK(again->config().pipeline_cache == kept.pipeline_cache);  // (as given: another card may take over with it)
            const std::uintmax_t at_start = std::filesystem::file_size(library);
            CHECK(at_start == (run ? 16 + (sizes[0] - 16) / 2 : 16));
            const float black[4] = {0, 0, 0, 1};
            for (const uint8_t mask : {uint8_t(0xF), uint8_t(0xB)}) {  // all of it, then without blue
                again->clear(nullptr, 0, gfx::kClearColor, black, 1, 0);
                d.write_mask = mask;
                again->draw(d);
                CHECK(pixel_is(again->read_back_buffer(), 5, 5, 0, 255, mask == 0xF ? 255 : 0, 255));
            }
            CHECK(again->validation_errors() == 0);
            again.reset();
            sizes[run] = std::filesystem::file_size(library);
            if (run) continue;
            std::fstream damage(library, std::ios::binary | std::ios::in | std::ios::out);
            damage.seekp(16 + 27);  // the first entry's source factor
            damage.put('\xFA');
        }
        CHECK(sizes[0] > 16 && sizes[1] == sizes[0]);
        CHECK(std::filesystem::file_size(dir / "cache.bin") == sizeof foreign);
        CHECK(std::ranges::any_of(std::filesystem::directory_iterator(dir), [](const auto& e) { return e.path().filename().string().starts_with("cache-"); }));
        // Given ahead of the draws, to a renderer that never made them: drawn
        // the same, with the pipelines made ahead. One given with another
        // shader's sources under its key isn't used, nor kept.
        const auto whole_file = [](const std::filesystem::path& path) {
            std::ifstream in(path, std::ios::binary);
            return std::string{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
        };
        const std::string first = whole_file(library);
        for (const bool wrong : {false, true}) {
            gfx::RecipesRead read = gfx::read_recipes(first);
            CHECK(read.whole && !read.damaged && read.recipes.size() == 2);
            if (read.recipes.size() != 2) break;
            if (wrong) read.recipes[0].setup.final_abcd = 0;
            read.recipes.push_back(read.recipes[1]);       // twice: made once
            read.recipes.push_back(read.recipes[1]);
            read.recipes.back().key.factors[0] = 0xFA;  // no such factor: left out
            std::filesystem::remove(library);
            std::string why;
            auto again = gfx::Renderer::create(kept, &why);
            CHECK(again != nullptr);
            if (!again) break;
            again->make_ahead(std::move(read.recipes));
            for (int k = 0; k < 1000 && again->ahead_count().made < 2; ++k) std::this_thread::sleep_for(std::chrono::milliseconds(5));
            CHECK(again->ahead_count().given == 2 && again->ahead_count().made == 2 && again->ahead_count().taken == 0);
            const float black[4] = {0, 0, 0, 1};
            for (const uint8_t mask : {uint8_t(0xF), uint8_t(0xB)}) {
                again->clear(nullptr, 0, gfx::kClearColor, black, 1, 0);
                d.write_mask = mask;
                again->draw(d);
                CHECK(pixel_is(again->read_back_buffer(), 5, 5, 0, 255, mask == 0xF ? 255 : 0, 255));
            }
            CHECK(again->ahead_count().taken == (wrong ? 1u : 2u));
            CHECK(again->validation_errors() == 0);
            again.reset();
            CHECK(whole_file(library).size() == first.size());
        }
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
        std::puts("pipeline library: a damaged entry is left out and made again");
    }

    kept_on_the_card(threaded);

    if (failures) std::fprintf(stderr, "%d check(s) failed\n", failures);
    else std::printf("all renderer tests passed\n");
    return failures != 0;
}
