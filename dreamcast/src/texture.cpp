// The PowerVR2's texture formats (texture.hpp).
#include "texture.hpp"

#include <algorithm>
#include <cstring>

#if defined(__x86_64__) || defined(_M_X64)
#include <emmintrin.h>
#endif

#include "guest.hpp"

namespace dreamcast::texture {

namespace rt = qilin::rt;

namespace {

[[noreturn]] void unsupported(const Params& p) { throw rt::Stop{rt::Stop::Unsupported, 0, p.tcw}; }

constexpr uint32_t rgba(uint32_t r, uint32_t g, uint32_t b, uint32_t a) { return r | g << 8 | b << 16 | a << 24; }

// Twiddled colours replicate the top bits. Raster colours leave the low
// bits zero so repeated render-to-texture passes do not accumulate dither.
// Alpha always replicates: a raster ARGB4444 texel at full alpha (15) is
// opaque (255), not 240 (seen through at 6%, and dropped by the
// punch-through test at PT_ALPHA_REF's reset value, 255).
template <unsigned Bits, bool Replicate>
constexpr uint32_t expand(uint32_t value) {
    return value << (8 - Bits) | (Replicate ? value >> (2 * Bits - 8) : 0);
}

template <bool Replicate = true>
constexpr uint32_t argb1555(uint32_t t) {
    return rgba(expand<5, Replicate>((t >> 10) & 31u), expand<5, Replicate>((t >> 5) & 31u),
                expand<5, Replicate>(t & 31u), t & 0x8000u ? 255u : 0u);
}
template <bool Replicate = true>
constexpr uint32_t rgb565(uint32_t t) {
    return rgba(expand<5, Replicate>(t >> 11), expand<6, Replicate>((t >> 5) & 63u), expand<5, Replicate>(t & 31u), 255u);
}
template <bool Replicate = true>
constexpr uint32_t argb4444(uint32_t t) {
    return rgba(expand<4, Replicate>((t >> 8) & 15u), expand<4, Replicate>((t >> 4) & 15u),
                expand<4, Replicate>(t & 15u), expand<4, true>(t >> 12));
}
constexpr uint32_t argb8888(uint32_t t) { return rgba((t >> 16) & 255u, (t >> 8) & 255u, t & 255u, t >> 24); }

// A bump map's texel: S (the elevation angle, high byte) and R (the rotation,
// low byte), kept as they are for pvr.frag to light (R in red, S in green).
constexpr uint32_t bump(uint32_t t) { return rgba(t & 255u, (t >> 8) & 255u, 0u, 255u); }

template <uint32_t Format, bool Replicate = true>
constexpr uint32_t texel16(uint32_t t) {
    if constexpr (Format == kBump) return bump(t);
    else if constexpr (Format == kArgb1555) return argb1555<Replicate>(t);
    else if constexpr (Format == kRgb565) return rgb565<Replicate>(t);
    else return argb4444<Replicate>(t);
}

// Choose the format outside the pixel loop for both scalar and SIMD decoding.
// Pixel format 7 is reserved, and the hardware reads it as ARGB1555.
template <class F>
void with_texel16(uint32_t fmt, F&& f) {
    switch (fmt) {
    case kArgb1555:
    case kReserved1555: return f.template operator()<kArgb1555>();
    case kRgb565: return f.template operator()<kRgb565>();
    case kBump: return f.template operator()<kBump>();
    default: return f.template operator()<kArgb4444>();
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

// A channel in 32nds, clamped to 0-255 and its fraction dropped.
uint32_t clamp8(int32_t thirty_seconds) { return static_cast<uint32_t>(std::clamp(thirty_seconds, 0, 255 * 32)) >> 5; }

// YUV422: texel pairs share U and V. The conversion is the hardware manual's,
// whose factors (1.375, 0.34375, 0.6875, 1.71875) are all in 32nds: in whole
// numbers it's the same to the bit as in floats, and cheaper (movies are
// YUV textures, converted a frame at a time).
void yuv_pair(uint32_t w0, uint32_t w1, uint32_t* out) {
    const int32_t u = int32_t(w0 & 255u) - 128, v = int32_t(w1 & 255u) - 128;
    const int32_t red = 44 * v, green = -11 * u - 22 * v, blue = 55 * u;
    const int32_t ys[2] = {int32_t(w0 >> 8) * 32, int32_t(w1 >> 8) * 32};
    for (int k = 0; k < 2; ++k) out[k] = rgba(clamp8(ys[k] + red), clamp8(ys[k] + green), clamp8(ys[k] + blue), 255u);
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
    if (m && !(m & (m - 1)) && m <= 0x10000u) {
        const uint32_t mask = m - 1;
        for (uint32_t x = 0; x < w; ++x) cols[x] = (spread(x & mask) << 1) + (x & ~mask) * m;
        for (uint32_t y = 0; y < h; ++y) rows[y] = spread(y & mask) + (y & ~mask) * m;
        return;
    }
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

#if defined(__x86_64__) || defined(_M_X64)
template <unsigned Bits, bool Replicate>
__m128i expand(__m128i value) {
    const auto high = _mm_slli_epi16(value, 8 - Bits);
    if constexpr (Replicate) return _mm_or_si128(high, _mm_srli_epi16(value, 2 * Bits - 8));
    else return high;
}

// Eight packed pixels to two vectors of RGBA8. All lanes are little-endian.
template <uint32_t Format, bool Replicate = true>
void decode8(__m128i packed, uint32_t* first, uint32_t* second) {
    constexpr int shift_r = Format == kRgb565 ? 11 : Format == kArgb1555 ? 10 : 8;
    constexpr int shift_g = Format == kArgb4444 ? 4 : 5;
    const auto field = [&](int mask, __m128i v) { return _mm_and_si128(v, _mm_set1_epi16(static_cast<short>(mask))); };
    __m128i r, g, b, a;
    if constexpr (Format == kBump) {
        r = field(255, packed);
        g = _mm_srli_epi16(packed, 8);
        b = _mm_setzero_si128();
        a = _mm_set1_epi16(255);
    } else if constexpr (Format == kArgb4444) {
        r = expand<4, Replicate>(field(15, _mm_srli_epi16(packed, shift_r)));
        g = expand<4, Replicate>(field(15, _mm_srli_epi16(packed, shift_g)));
        b = expand<4, Replicate>(field(15, packed));
        a = expand<4, true>(_mm_srli_epi16(packed, 12));
    } else {
        r = expand<5, Replicate>(field(31, _mm_srli_epi16(packed, shift_r)));
        b = expand<5, Replicate>(field(31, packed));
        if constexpr (Format == kRgb565) {
            g = expand<6, Replicate>(field(63, _mm_srli_epi16(packed, shift_g)));
            a = _mm_set1_epi16(255);
        } else {
            g = expand<5, Replicate>(field(31, _mm_srli_epi16(packed, shift_g)));
            a = field(255, _mm_srai_epi16(packed, 15));
        }
    }
    const __m128i zero = _mm_setzero_si128();
    const __m128i rg = _mm_unpacklo_epi8(_mm_packus_epi16(r, zero), _mm_packus_epi16(g, zero));
    const __m128i ba = _mm_unpacklo_epi8(_mm_packus_epi16(b, zero), _mm_packus_epi16(a, zero));
    _mm_storeu_si128(reinterpret_cast<__m128i*>(first), _mm_unpacklo_epi16(rg, ba));
    _mm_storeu_si128(reinterpret_cast<__m128i*>(second), _mm_unpackhi_epi16(rg, ba));
}

// Morton order has two adjacent columns of each 2x2 block together. Put
// their first row before the second so each 32-bit lane is a pair of pixels.
__m128i morton_pairs(const uint8_t* src) {
    const __m128i packed = _mm_loadu_si128(reinterpret_cast<const __m128i*>(src));
    constexpr int raster = _MM_SHUFFLE(3, 1, 2, 0);
    return _mm_shufflehi_epi16(_mm_shufflelo_epi16(packed, raster), raster);
}
#endif

template <uint32_t Format>
void decode_raster16(const uint8_t* src, uint32_t* dst, uint32_t width) {
    uint32_t x = 0;
#if defined(__x86_64__) || defined(_M_X64)
    for (; width - x >= 8; x += 8) {
        const auto packed = _mm_loadu_si128(reinterpret_cast<const __m128i*>(src + 2 * x));
        decode8<Format, false>(packed, dst + x, dst + x + 4);
    }
#endif
    for (; x < width; ++x) dst[x] = texel16<Format, false>(rd16(src, x));
}

template <uint32_t Format>
void decode_twiddled16(uint32_t w, uint32_t h, const uint8_t* src, uint32_t* out) {
#if defined(__x86_64__) || defined(_M_X64)
    if (!(w & 3u) && !(h & 3u)) {
        uint32_t cols[kMaxSide], rows[kMaxSide];
        twiddle_tables(w, h, cols, rows);
        for (uint32_t y = 0; y < h; y += 4)
            for (uint32_t x = 0; x < w; x += 4) {
                const uint8_t* tile = src + 2 * (cols[x] + rows[y]);
                const auto left = morton_pairs(tile), right = morton_pairs(tile + 16);
                uint32_t* dst = out + y * w + x;
                decode8<Format>(_mm_unpacklo_epi32(left, right), dst, dst + w);
                decode8<Format>(_mm_unpackhi_epi32(left, right), dst + 2 * w, dst + 3 * w);
            }
        return;
    }
#endif
    decode_twiddled(w, h, out, [&](uint32_t i) { return texel16<Format>(rd16(src, i)); });
}

}  // namespace

uint32_t bytes(const Params& p) {
    const uint32_t fmt = format(p.tcw);
    if (vq(p.tcw)) {
        if (paletted(p.tcw) || fmt == kYuv422 || !twiddled(p.tcw)) unsupported(p);
        return level_offset(p, p.width) + p.width * p.height / 4;
    }
    if (stride_select(p.tcw)) {
        if (p.stride == 0) unsupported(p);
        return p.stride * 32u * p.height * 2u;
    }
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
    if (level >= levels(p)) unsupported(p);
    const uint32_t fmt = format(p.tcw), w = std::max(p.width >> level, 1u), h = std::max(p.height >> level, 1u);
    const uint8_t* d = data + level_offset(p, w);
    if (vq(p.tcw)) {
        // The codebook: 256 blocks of four 16-bit texels, in twiddled order
        // ((0,0), (0,1), (1,0), (1,1) as x, y).
        if (w == 1) {  // The 1x1 mip uses the codebook block's texel 3 (1,1).
            with_texel16(fmt, [&]<uint32_t Format> { out[0] = texel16<Format>(rd16(data, d[0] * 4u + 3u)); });
            return;
        }
        if (w > 2 * kMaxSide || h > 2 * kMaxSide) unsupported(p);
        uint32_t book[256][4];  // two complete raster rows per entry
        with_texel16(fmt, [&]<uint32_t Format> {
#if defined(__x86_64__) || defined(_M_X64)
            for (uint32_t e = 0; e < 256; e += 2)
                decode8<Format>(morton_pairs(data + e * 8), book[e], book[e + 1]);
#else
            for (uint32_t e = 0; e < 256; ++e) {
                const uint32_t i = e * 4;
                book[e][0] = texel16<Format>(rd16(data, i));
                book[e][1] = texel16<Format>(rd16(data, i + 2));
                book[e][2] = texel16<Format>(rd16(data, i + 1));
                book[e][3] = texel16<Format>(rd16(data, i + 3));
            }
#endif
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
        if (twiddled(p.tcw)) {
            if (w == 1 && h == 1 && mipmapped(p.tcw)) {
                out[0] = rgb565(rd16(d, 0));  // the last mip has no chroma-sharing neighbour
                return;
            }
            if ((w & 1u) || w > kMaxSide || h > kMaxSide) unsupported(p);
            uint32_t cols[kMaxSide], rows[kMaxSide];
            twiddle_tables(w, h, cols, rows);
            for (uint32_t y = 0; y < h; ++y)
                for (uint32_t x = 0; x < w; x += 2)
                    yuv_pair(rd16(d, cols[x] + rows[y]), rd16(d, cols[x + 1] + rows[y]), out + y * w + x);
            return;
        }
        if (w & 1u) unsupported(p);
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
        with_texel16(fmt, [&]<uint32_t Format> { decode_twiddled16<Format>(w, h, d, out); });
        return;
    }
    const uint32_t visible = std::min(w, row);
    with_texel16(fmt, [&]<uint32_t Format> {
        for (uint32_t y = 0; y < h; ++y) {
            const uint8_t* src = d + y * row * 2;
            uint32_t* dst = out + y * w;
            decode_raster16<Format>(src, dst, visible);
            if (visible < w) std::fill(dst + visible, dst + w, 0u);
        }
    });
}

void blank_unread(const Params& p, uint8_t* data) {
    const uint32_t fmt = format(p.tcw), size = bytes(p);
    if (vq(p.tcw)) {
        // Entries of four texels. The 1x1 level, the first index of a mip-mapped texture, reads only its entry's last.
        bool named[256]{};
        const uint32_t largest = 2048u + (mipmapped(p.tcw) ? 1u : 0u);
        for (uint32_t k = largest; k < size; ++k) named[data[k]] = true;
        for (uint32_t e = 0; e < 256; ++e)
            if (!named[e]) std::memset(data + e * 8, 0, largest != 2048u && data[2048] == e ? 6u : 8u);
        return;
    }
    if (mipmapped(p.tcw)) {
        if (fmt == kPalette8) std::memset(data, 0, 3);
        else if (fmt == kPalette4) data[0] = 0, data[1] &= 0xF0u;
        else std::memset(data, 0, 6);
    }
    if (const uint32_t row = p.stride * 32u; stride_select(p.tcw) && row > p.width)
        for (uint32_t y = 0; y < p.height; ++y) std::memset(data + (y * row + p.width) * 2u, 0, (row - p.width) * 2u);
}

void palette_read(const Params& p, const uint8_t* data, uint32_t* out) {
    if (!paletted(p.tcw) || !p.palette) unsupported(p);
    const uint32_t size = bytes(p), base = palette_base(p.tcw), count = palette_count(p.tcw), first = mipmapped(p.tcw) ? 3u : 0u;
    const uint32_t mask = (p.palette_format & 3u) == 3u ? 0xFFFFFFFFu : 0xFFFFu;
    std::fill_n(out, count, 0u);
    const auto name = [&](uint32_t e) { out[e] = p.palette[(base + e) & 1023u] & mask; };
    if (count == 256)
        for (uint32_t k = first; k < size; ++k) name(data[k]);
    else
        for (uint32_t n = first; n < size * 2; ++n) name((data[n / 2] >> ((n & 1u) * 4)) & 15u);
}

}  // namespace dreamcast::texture
