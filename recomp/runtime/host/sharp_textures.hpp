// Sharper textures (the setting sharp_textures; docs/graphics.md): the game's
// own textures made four times as large (twice, from 512 texels), their
// outlines drawn in to a thin line instead of spread over the texels the
// graphics card blends between, and the grain of wood, stone and cloth brought out. Worked out on the processor, once a texture,
// by the texture packs' threads (texture_packs.hpp).
#pragma once

#include <cstdint>
#include <vector>

#include "../gfx/texture.hpp"
#include "texture_packs.hpp"

namespace qilin::host {

// How many times as large a texture is made: 4, 2, or 1 (left as it is: large
// already, or so small that it is a colour rather than a picture).
uint32_t sharp_scale(uint32_t width, uint32_t height);

// A picture's fine detail brought out, by `detail` (0: as it is, to 1): what
// is lighter or darker than its surroundings more so, by an eighth of full
// brightness at most, in the colour it has. What shows through stays.
void bring_out(std::vector<uint32_t>& px, uint32_t width, uint32_t height, float detail, bool wrap_x, bool wrap_y);

// A picture (RGBA8 rows) `scale` (2 or 4) times as large. wrap: it is repeated
// along that axis, so its last texel's neighbour is its first; else its edge goes on.
std::vector<uint32_t> enlarge_sharply(const std::vector<uint32_t>& px, uint32_t width, uint32_t height, uint32_t scale, bool wrap_x, bool wrap_y);

// A picture as BC1 blocks, or with `alpha` as BC3's, put after what `out` holds.
void make_blocks(const uint32_t* px, uint32_t width, uint32_t height, bool alpha, std::vector<uint8_t>& out);

// The whole of it: a 2D texture as the guest has it (Direct3D's, not
// palettized, with levels), larger and with its detail, as BC1 or BC3 blocks.
// The game's own levels stay below the new ones, with less and less of the
// detail and from the fourth on as they are: what is far away looks as before.
// False: it stays as it is.
bool sharper_texture(const gfx::TextureShape& shape, const uint8_t* texels, bool wrap_x, bool wrap_y, float detail, PackImage& out);

}  // namespace qilin::host
