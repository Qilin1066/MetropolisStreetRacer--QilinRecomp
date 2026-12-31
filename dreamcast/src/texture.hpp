// The PowerVR2's textures, decoded for the renderer: from the bytes in video
// memory (as the texture hardware addresses them, the 64-bit view) and the
// texture control word to RGBA8. Plain code, without Vulkan, so the tests
// run it anywhere.
//
// The formats are the hardware's: 16-bit texels (ARGB1555, RGB565, ARGB4444,
// YUV422), 4- and 8-bit palette indices, in raster or twiddled (Morton) order,
// vector quantised (a 256-entry codebook of 2x2 blocks), with or without
// mip-maps (every level the texture stores), and bump maps (their S and R
// angles kept for the shader to light). Anything else stops.
#pragma once

#include <cstdint>

namespace dreamcast::texture {

// 7 is reserved: the texture hardware reads it as ARGB1555.
enum Format : uint32_t { kArgb1555 = 0, kRgb565 = 1, kArgb4444 = 2, kYuv422 = 3, kBump = 4, kPalette4 = 5, kPalette8 = 6, kReserved1555 = 7 };

struct Params {
    uint32_t tcw = 0;             // the texture control word
    uint32_t width = 8, height = 8;  // from the TSP word's sizes
    uint32_t stride = 0;          // TEXT_CONTROL's stride (texels / 32), for stride textures
    uint32_t palette_format = 0;  // PAL_RAM_CTRL: 0 ARGB1555, 1 RGB565, 2 ARGB4444, 3 ARGB8888
    const uint32_t* palette = nullptr;  // the palette RAM's 1,024 entries (paletted formats)
};

constexpr uint32_t format(uint32_t tcw) { return (tcw >> 27) & 7u; }
constexpr bool paletted(uint32_t tcw) { return format(tcw) == kPalette4 || format(tcw) == kPalette8; }
constexpr bool vq(uint32_t tcw) { return (tcw >> 30) & 1u; }
// Paletted textures are always twiddled (the bit is part of their palette selector).
constexpr bool twiddled(uint32_t tcw) { return paletted(tcw) || !((tcw >> 26) & 1u); }
// The mip-map bit counts only for a twiddled texture: a raster (scan-order)
// one has a single level, whatever the bit says (strided ones included).
constexpr bool mipmapped(uint32_t tcw) { return (tcw >> 31) && twiddled(tcw); }
constexpr bool stride_select(uint32_t tcw) { return !paletted(tcw) && ((tcw >> 25) & 1u) && ((tcw >> 26) & 1u); }
// The TCW has 21 address bits, but the Dreamcast has 8 MiB of VRAM in
// the 64-bit view. The top address bit mirrors the same physical memory.
inline constexpr uint32_t kMirroredAddressBit = 1u << 20;
constexpr uint32_t address(uint32_t tcw) { return (tcw & (kMirroredAddressBit - 1u)) << 3; }
// The palette entries a paletted texture uses: the first, and how many.
constexpr uint32_t palette_base(uint32_t tcw) {
    return format(tcw) == kPalette4 ? ((tcw >> 21) & 0x3Fu) << 4 : ((tcw >> 25) & 3u) << 8;
}
constexpr uint32_t palette_count(uint32_t tcw) { return format(tcw) == kPalette4 ? 16u : 256u; }

// The bytes of video memory the texture occupies, from its address, as far as
// the decoded level's end. Stops on a format the decoder doesn't know.
uint32_t bytes(const Params& p);

// The levels the texture has: 1, or down to 1x1 for a mip-mapped one.
uint32_t levels(const Params& p);

// Decodes `bytes(p)` bytes at `data` into width x height pixels, each
// R, G, B, A in memory order.
void decode(const Params& p, const uint8_t* data, uint32_t* out);
// The same for a level (0 the largest; level n is max(width >> n, 1)
// square).
void decode_level(const Params& p, const uint8_t* data, uint32_t level, uint32_t* out);

// What names a texture by its picture alone (texture packs): zeroes in the
// `bytes(p)` bytes at `data` everything no level of it reads, which holds
// whatever video memory had there before: the three texels a mip-mapped one
// starts with (6 bytes, 3 for 8-bit palette indices, one and a half for 4-bit
// ones), the codebook entries no index names (a small codebook lies over the
// end of what is stored before it), and a strided row's end past the width.
// The decoded picture stays the same.
void blank_unread(const Params& p, uint8_t* data);
// A paletted texture's colours as its texels name them: out's palette_count
// entries, zero for those no texel names (other textures use them).
void palette_read(const Params& p, const uint8_t* data, uint32_t* out);

// The place of texel (x, y) in a twiddled w x h texture.
uint32_t twiddle(uint32_t x, uint32_t y, uint32_t w, uint32_t h);
// The same as a column's part and a row's: twiddle(x, y, w, h) is
// cols[x] + rows[y] (y's bits go to the even places, x's to the odd ones,
// and a rectangle's squares along its longer side), for w and h up to
// kMaxSide. The decoder's way: two tables a level instead of a loop a texel.
inline constexpr uint32_t kMaxSide = 1024;
void twiddle_tables(uint32_t w, uint32_t h, uint32_t* cols, uint32_t* rows);

}  // namespace dreamcast::texture
