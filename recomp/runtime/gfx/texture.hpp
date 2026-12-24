// NV2A textures as the renderer takes them: D3D's texture header (Format
// and Size words) and the texels in guest memory, decoded to RGBA8 with
// every mip level and cube face. docs/graphics.md, "Textures".
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace qilin::gfx {

// DXT1, DXT3 and DXT5 are BC1, BC2 and BC3: the same 4×4 blocks, decoded
// by the same rules (DXT1's 3-colour mode with transparent black when
// c0 <= c1, as BC1_RGBA; DXT3 and 5 always 4 colours). BC7: a texture
// pack's only.
enum class Blocks : uint8_t { None, Bc1, Bc2, Bc3, Bc7 };

struct TextureData {
    uint32_t width = 0, height = 0, depth = 1;
    uint32_t levels = 1, faces = 1;  // faces: 6 for a cube map
    bool linear = false;             // a linear (LIN_) texture: the hardware addresses it in texels
    Blocks blocks = Blocks::None;    // set: `rgba` holds the guest's blocks, for the GPU to decode
    // RGBA8 (or the blocks), face by face, each face its levels from the
    // largest, each level rows top to bottom (block rows, for blocks).
    std::vector<uint8_t> rgba;
    // Set: the texels are these instead, kept by their owner too (a texture
    // pack's picture, tens of megabytes, isn't copied to be handed over).
    std::shared_ptr<const void> owner;
    std::span<const uint8_t> borrowed;
    // A larger picture drawn in one of the game's own textures' place: what
    // gives way first where the GPU's memory runs short (g_short, gfx.hpp).
    bool replaces = false;
    std::span<const uint8_t> texels() const { return owner ? borrowed : std::span<const uint8_t>(rgba); }
    bool has_complete_data() const;
    size_t level_bytes(uint32_t level) const;
    size_t level_offset(uint32_t face, uint32_t level) const;
    uint32_t level_width(uint32_t l) const { return l < 32 && (width >> l) ? width >> l : 1; }
    uint32_t level_height(uint32_t l) const { return l < 32 && (height >> l) ? height >> l : 1; }
    uint32_t level_depth(uint32_t l) const { return l < 32 && (depth >> l) ? depth >> l : 1; }
    uint32_t dims() const { return faces == 6 ? 6 : depth > 1 ? 3 : 2; }
};

// Makes a 2D RGBA texture (one face, no blocks, complete data) no wider or
// taller than max_size, for a GPU whose images can't be as large (a texture
// pack's replacement past maxImageDimension2D, as 8192 on a 4096 phone):
// its largest levels are dropped while smaller ones remain, then the last
// one is halved, each texel the average of the 2 x 2 it covers. False (and
// unchanged) when it fits already or isn't such a texture.
bool shrink_to_fit(TextureData& t, uint32_t max_size);

// What a texture's Format and Size words describe, without the texels.
struct TextureShape {
    uint32_t color_format = 0;  // the X_D3DFMT code (Format bits 8-15)
    uint32_t width = 0, height = 0, depth = 1, levels = 1, pitch = 0;
    bool cube = false, linear = false, compressed = false;
    uint32_t bits_per_texel = 0;  // 4 for DXT1, 8 for DXT3/5
    bool palettized = false;      // P8: indices into the stage's palette
    size_t bytes = 0;             // all levels and faces, as stored in guest memory
};

// Reads the header words; false (with the reason) for a format not supported yet.
bool texture_shape(uint32_t format, uint32_t size, TextureShape* out, std::string* why);

// Decodes the texels at `data` (bytes from that address on) to RGBA8; a
// palettized texture (palettized) through `palette`, 256 A8R8G8B8 entries.
TextureData decode_texture(const TextureShape& shape, const uint8_t* data, const uint8_t* palette = nullptr);

// A DXT texture's blocks as they are, for a GPU that decodes BC1-3 (2D
// and cube textures; the guest stores the blocks in rows, unswizzled).
TextureData texture_blocks(const TextureShape& shape, const uint8_t* data);
// The same without a copy of them where they lie as they are to be handed
// over (all but a cube's): `data` is `owner`'s, which isn't written again.
TextureData texture_blocks(const TextureShape& shape, const uint8_t* data, std::shared_ptr<const void> owner);

// BC7 blocks of a w x h picture (whole blocks at its edges) as RGBA8 rows.
void decode_bc7(const uint8_t* blocks, uint32_t w, uint32_t h, uint8_t* rgba);

// The Morton (swizzled) offset of texel (x, y, z) in a power-of-two texture.
uint32_t swizzle_offset(uint32_t x, uint32_t y, uint32_t z, uint32_t width, uint32_t height, uint32_t depth);

}  // namespace qilin::gfx
