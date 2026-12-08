// The PowerVR2's texture formats (texture.hpp).
#include "texture.hpp"

#include <algorithm>
#include <cstring>

#include "guest.hpp"

namespace dreamcast::texture {

namespace rt = qilin::rt;

namespace {

[[noreturn]] void unsupported(const Params& p) { throw rt::Stop{rt::Stop::Unsupported, 0, p.tcw}; }

constexpr uint32_t rgba(uint32_t r, uint32_t g, uint32_t b, uint32_t a) { return r | g << 8 | b << 16 | a << 24; }
constexpr uint32_t x5(uint32_t v) { return v << 3 | v >> 2; }
constexpr uint32_t x6(uint32_t v) { return v << 2 | v >> 4; }
constexpr uint32_t x4(uint32_t v) { return v << 4 | v; }

constexpr uint32_t argb1555(uint32_t t) { return rgba(x5((t >> 10) & 31u), x5((t >> 5) & 31u), x5(t & 31u), t & 0x8000u ? 255u : 0u); }
constexpr uint32_t rgb565(uint32_t t) { return rgba(x5(t >> 11), x6((t >> 5) & 63u), x5(t & 31u), 255u); }
constexpr uint32_t argb4444(uint32_t t) { return rgba(x4((t >> 8) & 15u), x4((t >> 4) & 15u), x4(t & 15u), x4(t >> 12)); }
constexpr uint32_t argb8888(uint32_t t) { return rgba((t >> 16) & 255u, (t >> 8) & 255u, t & 255u, t >> 24); }

uint32_t texel16(uint32_t fmt, uint32_t t) {
    switch (fmt) {
    case kArgb1555: return argb1555(t);
    case kRgb565: return rgb565(t);
    default: return argb4444(t);
    }
}
// Calls f with the conversion of a 16-bit format, a type of its own each,
// so a loop in f is compiled once a format, with no choice a texel.
template <class F>
void with_texel16(uint32_t fmt, F&& f) {
    switch (fmt) {
    case kArgb1555: return f([](uint32_t t) { return argb1555(t); });
    case kRgb565: return f([](uint32_t t) { return rgb565(t); });
    default: return f([](uint32_t t) { return argb4444(t); });
    }
}

uint32_t palette_entry(const Params& p, uint32_t index) {
    const uint32_t e = p.palette[index & 1023u];
    switch (p.palette_format & 3u) {
    case 0: return argb1555(e & 0xFFFFu);
    case 1: return rgb565(e & 0xFFFFu);
    case 2: return argb4444(e & 0xFFFFu);
    default: return argb8888(e);
    }
}

uint32_t rd16(const uint8_t* d, uint32_t texel) { return uint32_t(d[texel * 2]) | uint32_t(d[texel * 2 + 1]) << 8; }

// The texels of the mip levels under a square level of side s: 1 + 4 + ... + (s/2)^2.
constexpr uint32_t below(uint32_t s) { return (s * s - 1) / 3; }

// Where the level of side s starts, from the texture's address, in texels
// (bytes for VQ's indices, nibbles for 4-bit palette indices): a mip-mapped
// texture stores its levels from the smallest, 1x1, which is three texels
// in (a VQ texture's 1x1 is one index right after the codebook, and its
// level of side s has an index for each 2x2 block).
uint32_t level_start(const Params& p, uint32_t s) {
    if (!mipmapped(p.tcw)) return vq(p.tcw) ? 2048u : 0u;
    if (p.width != p.height) unsupported(p);  // mip-maps are square
    if (vq(p.tcw)) return s == 1 ? 2048u : 2048u + 1u + below(s / 2);
    return below(s) + 3u;
}

// The same in bytes, rounded down (a 4-bit 1x1 level starts mid-byte).
uint32_t level_offset(const Params& p, uint32_t s) {
    const uint32_t fmt = format(p.tcw), t = level_start(p, s);
    if (vq(p.tcw) || fmt == kPalette8) return t;
    if (fmt == kPalette4) return t / 2;
    return t * 2;
}

uint32_t clamp8(float v) { return static_cast<uint32_t>(std::clamp(v, 0.0f, 255.0f)); }

// YUV422: texel pairs share U and V. The conversion is the hardware manual's.
void yuv_pair(uint32_t w0, uint32_t w1, uint32_t* out) {
    const float u = float(w0 & 255u) - 128.0f, v = float(w1 & 255u) - 128.0f;
    const float ys[2] = {float(w0 >> 8), float(w1 >> 8)};
    for (int k = 0; k < 2; ++k) {
        const float y = ys[k];
        out[k] = rgba(clamp8(y + 1.375f * v), clamp8(y - 0.34375f * u - 0.6875f * v), clamp8(y + 1.71875f * u), 255u);
    }
}

}  // namespace

namespace {
// v's low 16 bits moved to the even bit positions (bit k to bit 2k).
constexpr uint32_t spread(uint32_t v) {
    v &= 0xFFFFu;
    v = (v | v << 8) & 0x00FF00FFu;
    v = (v | v << 4) & 0x0F0F0F0Fu;
    v = (v | v << 2) & 0x33333333u;
    return (v | v << 1) & 0x55555555u;
}
}  // namespace

uint32_t twiddle(uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    const uint32_t m = std::min(w, h);
    uint32_t i = 0;
    // The low bits of y and x, interleaved (y in the even bits), as many as m's side has.
    if (m != 0 && !(m & (m - 1)) && m <= 0x10000u) i = spread(y & (m - 1)) | spread(x & (m - 1)) << 1;
    else
        for (uint32_t bit = 0; (1u << bit) < m; ++bit) i |= ((y >> bit) & 1u) << (2 * bit) | ((x >> bit) & 1u) << (2 * bit + 1);
    // A rectangle is a row of squares along its longer side.
    if (w > h) i += (x / m) * m * m;
    else if (h > w) i += (y / m) * m * m;
    return i;
}

void twiddle_tables(uint32_t w, uint32_t h, uint32_t* cols, uint32_t* rows) {
    const uint32_t m = std::min(w, h);
    const auto spread = [m](uint32_t v, uint32_t shift) {  // v's bits below m, every other place from `shift`
        uint32_t i = 0;
        for (uint32_t bit = 0; (1u << bit) < m; ++bit) i |= ((v >> bit) & 1u) << (2 * bit + shift);
        return i;
    };
    for (uint32_t x = 0; x < w; ++x) cols[x] = spread(x, 1) + (w > h ? (x / m) * m * m : 0u);
    for (uint32_t y = 0; y < h; ++y) rows[y] = spread(y, 0) + (h > w ? (y / m) * m * m : 0u);
}

namespace {

template <class Fetch>
void decode_twiddled(uint32_t w, uint32_t h, uint32_t* out, Fetch fetch) {
    uint32_t cols[kMaxSide], rows[kMaxSide];
    twiddle_tables(w, h, cols, rows);
    if ((w & 3u) || (h & 3u)) {
        for (uint32_t y = 0; y < h; ++y)
            for (uint32_t x = 0; x < w; ++x) out[y * w + x] = fetch(cols[x] + rows[y]);
        return;
    }

    // All 16 texels of a 4x4 Morton tile are contiguous. Decode four
    // raster rows together, with the high bits of the input address shared.
    const auto row = [&](uint32_t* dst, uint32_t i) {
        dst[0] = fetch(i);
        dst[1] = fetch(i + 2);
        dst[2] = fetch(i + 8);
        dst[3] = fetch(i + 10);
    };
    for (uint32_t y = 0; y < h; y += 4) {
        for (uint32_t x = 0; x < w; x += 4) {
            uint32_t* dst = out + y * w + x;
            const uint32_t i = cols[x] + rows[y];
            row(dst, i);
            row(dst + w, i + 1);
            row(dst + w * 2, i + 4);
            row(dst + w * 3, i + 5);
        }
    }
}

}  // namespace

uint32_t bytes(const Params& p) {
    const uint32_t fmt = format(p.tcw);
    if (fmt == kBump || fmt == 7u) unsupported(p);
    if (vq(p.tcw)) {
        if (paletted(p.tcw) || fmt == kYuv422 || !twiddled(p.tcw)) unsupported(p);
        return level_offset(p, p.width) + p.width * p.height / 4;
    }
    if (stride_select(p.tcw)) {
        if (mipmapped(p.tcw) || p.stride == 0) unsupported(p);
        return p.stride * 32u * p.height * 2u;
    }
    if (fmt == kYuv422 && twiddled(p.tcw)) unsupported(p);
    const uint32_t texels = p.width * p.height;
    return level_offset(p, p.width) + (fmt == kPalette8 ? texels : fmt == kPalette4 ? texels / 2 : texels * 2);
}

uint32_t levels(const Params& p) {
    if (!mipmapped(p.tcw)) return 1;
    uint32_t n = 1;
    while ((1u << (n - 1)) < p.width) ++n;
    return n;
}

void decode(const Params& p, const uint8_t* data, uint32_t* out) { decode_level(p, data, 0, out); }

void decode_level(const Params& p, const uint8_t* data, uint32_t level, uint32_t* out) {
    const uint32_t fmt = format(p.tcw), w = std::max(p.width >> level, 1u), h = std::max(p.height >> level, 1u);
    if (level >= levels(p)) unsupported(p);
    const uint8_t* d = data + level_offset(p, w);
    if (vq(p.tcw)) {
        // The codebook: 256 blocks of four 16-bit texels, in twiddled order
        // ((0,0), (0,1), (1,0), (1,1) as x, y).
        if (w == 1) {  // a block's first texel
            out[0] = texel16(fmt, rd16(data, d[0] * 4u));
            return;
        }
        if (w > 2 * kMaxSide || h > 2 * kMaxSide) unsupported(p);
        uint32_t book[256][4];  // two complete raster rows per entry
        with_texel16(fmt, [&](auto conv) {
            for (uint32_t e = 0; e < 256; ++e) {
                const uint32_t i = e * 4;
                book[e][0] = conv(rd16(data, i));
                book[e][1] = conv(rd16(data, i + 2));
                book[e][2] = conv(rd16(data, i + 1));
                book[e][3] = conv(rd16(data, i + 3));
            }
        });
        uint32_t cols[kMaxSide], rows[kMaxSide];
        twiddle_tables(w / 2, h / 2, cols, rows);
        for (uint32_t y = 0; y < h; y += 2)
            for (uint32_t x = 0; x < w; x += 2) {
                const uint32_t* b = book[d[cols[x / 2] + rows[y / 2]]];
                uint32_t* dst = out + y * w + x;
                std::memcpy(dst, b, 2 * sizeof(uint32_t));
                std::memcpy(dst + w, b + 2, 2 * sizeof(uint32_t));
            }
        return;
    }
    if (fmt == kPalette4 || fmt == kPalette8) {
        if (!p.palette) unsupported(p);
        const uint32_t base = palette_base(p.tcw), half = level_start(p, w) & 1u;  // a 4-bit level that starts at a high nibble
        if (w > kMaxSide || h > kMaxSide) unsupported(p);
        // The entries this texture can use, converted once.
        uint32_t lut[256];
        const uint32_t entries = fmt == kPalette8 ? 256u : 16u;
        for (uint32_t n = 0; n < entries; ++n) lut[n] = palette_entry(p, base + n);
        if (fmt == kPalette8) {
            decode_twiddled(w, h, out, [&](uint32_t i) { return lut[d[i]]; });
        } else {
            decode_twiddled(w, h, out, [&](uint32_t i) {
                i += half;
                return lut[(d[i / 2] >> ((i & 1u) * 4)) & 15u];
            });
        }
        return;
    }
    const uint32_t row = stride_select(p.tcw) ? p.stride * 32u : w;  // texels stored per row
    if (fmt == kYuv422) {
        for (uint32_t y = 0; y < h; ++y)
            for (uint32_t x = 0; x < w; x += 2) {
                uint32_t pair[2] = {rgba(0, 0, 0, 255), rgba(0, 0, 0, 255)};
                if (x + 1 < row) yuv_pair(rd16(d, y * row + x), rd16(d, y * row + x + 1), pair);
                out[y * w + x] = pair[0], out[y * w + x + 1] = pair[1];
            }
        return;
    }
    if (twiddled(p.tcw)) {
        if (w > kMaxSide || h > kMaxSide) unsupported(p);
        with_texel16(fmt, [&](auto conv) {
            decode_twiddled(w, h, out, [&](uint32_t i) { return conv(rd16(d, i)); });
        });
        return;
    }
    const uint32_t visible = std::min(w, row);
    with_texel16(fmt, [&](auto conv) {
        for (uint32_t y = 0; y < h; ++y) {
            const uint8_t* src = d + y * row * 2;
            uint32_t* dst = out + y * w;
            for (uint32_t x = 0; x < visible; ++x) dst[x] = conv(rd16(src, x));
            if (visible < w) std::fill(dst + visible, dst + w, 0u);
        }
    });
}

}  // namespace dreamcast::texture
